#include "metal.h"
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

enum { STREAM_PIECE = 4 << 20, ORPHAN_MAX = 1 << 20 };

enum { NAP_US = 500, METAL_TIMEOUT = 2 };

static Chip* g_chip;

/**
 * Load Metal and open the chip.
 * @return (void)
 */
void gpu_before(void) {
    void* lib        = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_NOW);
    id (*open)(void) = NULL;
    if (lib)
        *(void**)&open = dlsym(lib, "MTLCreateSystemDefaultDevice");
    g_chip = xcalloc(1, sizeof *g_chip);
    if (!open)
        return;
    void* pool     = objc_autoreleasePoolPush();
    g_chip->device = open();
    if (g_chip->device)
        g_chip->queue = ASK(id, g_chip->device, "newCommandQueue");
    objc_autoreleasePoolPop(pool);
}

/**
 * Note something for the log of the browser.
 * @param c (Chip*)
 * @param fmt (const char*)
 * @return (void)
 */
void chip_say(Chip* c, const char* fmt, ...) {
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (c->say.n + strlen(text) + 1 < GPU_SAY_MAX)
        buf_printf(&c->say, "%s%s", c->say.n ? "\n" : "", text);
}

/**
 * Note an error of Metal.
 * @param c (Chip*)
 * @param what (const char*)
 * @param error (id)
 * @return (void)
 */
void chip_say_error(Chip* c, const char* what, id error) {
    char text[900] = "";
    CFStringRef s  = error ? ASK(CFStringRef, error, "localizedDescription") : NULL;
    if (s)
        CFStringGetCString(s, text, sizeof text, kCFStringEncodingUTF8);
    chip_say(c, "%s: %s", what, text);
}

/**
 * Make a string for Metal.
 * @param p (const char*)
 * @param n (size_t)
 * @return (id)
 */
id cf_text(const char* p, size_t n) {
    return (id)CFStringCreateWithBytes(NULL, (const UInt8*)p, (CFIndex)n, kCFStringEncodingUTF8,
                                       false);
}

/**
 * Return the object of a number.
 * @param c (Chip*)
 * @param number (u32)
 * @param kind (ThingKind)
 * @return (Thing*)
 */
Thing* chip_thing(Chip* c, u32 number, ThingKind kind) {
    return number && number < c->things.n && c->things.p[number].kind == kind ? &c->things.p[number]
                                                                              : NULL;
}

/**
 * Let go of an object.
 * @param t (Thing*)
 * @return (void)
 */
static void drop(Thing* t) {
    if (t->main)
        ASK(void, t->main, "release");
    if (t->depth)
        ASK(void, t->depth, "release");
    free(t->pipeline);
    chip_forget_views(t);
    for (size_t i = 0; i < t->pipelines.n; i++)
        chip_forget_pipeline(&t->pipelines.p[i]);
    vec_free(&t->views);
    vec_free(&t->pipelines);
    vec_free(&t->slots);
    *t = (Thing){0};
}

/**
 * Take a view out of the list of its texture.
 * @param c (Chip*)
 * @param t (Thing*)
 * @return (void)
 */
static void leave_views(Chip* c, Thing* t) {
    Thing* all = c->things.p;
    if (t->kind == THING_TEXTURE) {
        for (u32 i = t->next; i;) {
            Thing* v = &all[i];
            i        = v->next;
            if (v->main)
                ASK(void, v->main, "release");
            v->main = NULL;
            v->of = v->next = v->prev = 0;
        }
    } else if (t->kind == THING_VIEW && t->of) {
        all[t->prev ? t->prev : t->of].next = t->next;
        if (t->next)
            all[t->next].prev = t->prev;
    }
}

/**
 * Stop drawing into a texture that goes; who wants to go on names the target again.
 * @param c (Chip*)
 * @param number (u32)
 * @return (void)
 */
static void leave_target(Chip* c, u32 number) {
    bool in = c->target.depth.id == number || c->target.stencil.id == number;
    for (int i = 0; i < GPU_TARGETS; i++)
        in |= c->target.color[i].id == number;
    if (!in || !c->target_known)
        return;
    chip_flush_clear(c);
    chip_end_encoder(c);
    c->target_known = false;
}

/**
 * Make room for an object; what had the number goes.
 * @param c (Chip*)
 * @param number (u32)
 * @param kind (ThingKind)
 * @return (Thing*)
 */
Thing* chip_new_thing(Chip* c, u32 number, ThingKind kind) {
    if (!number || number > 1 << 24)
        return NULL;
    while (c->things.n <= number)
        vec_push(&c->things, (Thing){0});
    Thing* t = &c->things.p[number];
    if (t->kind == THING_TEXTURE)
        leave_target(c, number);
    leave_views(c, t);
    drop(t);
    t->kind = kind;
    return t;
}

/**
 * Collect a batch that the chip has ended, or wait for it.
 * @param c (Chip*)
 * @param i (int)
 * @param wait (bool)
 * @return (void)
 */
static void collect(Chip* c, int i, bool wait) {
    id b = c->flights[i];
    if (!b)
        return;
    if (wait)
        ASK(void, b, "waitUntilCompleted");
    const NSUInt status = ASK(NSUInt, b, "status");
    if (status < 4)
        return;
    if (status == 5) {
        id error = ASK(id, b, "error");
        chip_say_error(c, "the chip stopped", error);
        c->lost = true;
        c->slow |= error && ASK(long, error, "code") == METAL_TIMEOUT;
    }
    c->done = MAX(c->done, c->flight_batch[i]);
    ASK(void, b, "release");
    c->flights[i] = NULL;
}

/**
 * Wait until the chip has ended a batch that was given to it.
 * @param c (Chip*)
 * @param batch (u64)
 * @return (void)
 */
void chip_wait_for(Chip* c, u64 batch) {
    for (int i = 0; i < FLIGHTS; i++)
        if (c->flights[i] && c->flight_batch[i] <= batch)
            collect(c, i, true);
}

/**
 * Return the list that commands are written into.
 * @param c (Chip*)
 * @return (id)
 */
id chip_commands(Chip* c) {
    if (!c->commands) {
        c->commands = ASK(id, c->queue, "commandBuffer");
        ASK(id, c->commands, "retain");
    }
    return c->commands;
}

/**
 * End what is being encoded.
 * @param c (Chip*)
 * @return (void)
 */
void chip_end_encoder(Chip* c) {
    id e = c->render ? c->render : c->compute ? c->compute : c->blit;
    if (e) {
        ASK(void, e, "endEncoding");
        ASK(void, e, "release");
    }
    c->render = c->blit = c->compute = NULL;
    c->pass_pipeline                 = NULL;
    c->last_pipeline = c->last_depth = NULL;
    c->dirty                         = DIRTY_ALL;
    c->slot_query                    = 0;
}

/**
 * Return an encoder for copies.
 * @param c (Chip*)
 * @return (id)
 */
id chip_blit(Chip* c) {
    chip_flush_clear(c);
    if (!c->blit) {
        chip_end_encoder(c);
        c->blit = ASK(id, chip_commands(c), "blitCommandEncoder");
        ASK(id, c->blit, "retain");
    }
    return c->blit;
}

/**
 * Count the vertices or invocations of a draw or dispatch; too many end the work.
 * @param c (Chip*)
 * @param work (u64)
 * @return (bool)
 */
bool chip_spend(Chip* c, u64 work) {
    if (work > c->most_draw || c->spent + work > c->most_submit) {
        chip_say(c, "too much work: %llu", (unsigned long long)work);
        c->lost = true;
        return false;
    }
    c->spent += work;
    return true;
}

/**
 * Give the chip what was written.
 * @param c (Chip*)
 * @param wait (bool)
 * @return (void)
 */
void chip_commit(Chip* c, bool wait) {
    chip_flush_clear(c);
    chip_end_encoder(c);
    int at = 0;
    for (int i = 0; i < FLIGHTS; i++)
        collect(c, i, false);
    for (int i = 0; i < FLIGHTS; i++)
        if (!c->flights[i] || c->flight_batch[i] < c->flight_batch[at])
            at = i;
    if (c->commands) {
        collect(c, at, true);
        ASK(void, c->commands, "commit");
        c->flights[at]      = c->commands;
        c->flight_batch[at] = c->batch;
        c->commands         = NULL;
        c->batch++;
        c->stream_left = 0;
        c->spent       = 0;
        c->tally       = (Slice){0};
    }
    if (wait)
        chip_wait_for(c, c->batch);
}

/**
 * Make a buffer that both sides see.
 * @param c (Chip*)
 * @param n (u64)
 * @return (id)
 */
static id new_buffer(Chip* c, u64 n) {
    id b = SEND(id, (NSUInt, NSUInt), c->device, "newBufferWithLength:options:", MAX(n, 16), 0);
    if (!b) {
        chip_say(c, "no memory for a buffer of %llu bytes", n);
        c->lost = true;
    }
    return b;
}

/**
 * Return n bytes that are the chip's until the batch has ended.
 * @param c (Chip*)
 * @param n (size_t)
 * @return (Slice)
 */
Slice chip_room(Chip* c, size_t n) {
    if (n > STREAM_PIECE / 4) {
        id b = new_buffer(c, n);
        if (b)
            ASK(id, b, "autorelease");
        return (Slice){.buffer = b, .p = b ? ASK(u8*, b, "contents") : NULL};
    }
    const size_t step = (n + 255) & ~(size_t)255;
    if (c->stream_left < step) {
        id b = new_buffer(c, STREAM_PIECE);
        if (!b)
            return (Slice){0};
        ASK(id, b, "autorelease");
        c->stream      = (Slice){.buffer = b, .p = ASK(u8*, b, "contents")};
        c->stream_left = STREAM_PIECE;
    }
    const Slice s = c->stream;
    c->stream.at += step;
    c->stream.p += step;
    c->stream_left -= step;
    return s;
}

/**
 * Copy bytes to where the chip sees them.
 * @param c (Chip*)
 * @param p (const void*)
 * @param n (size_t)
 * @return (Slice)
 */
Slice chip_stream(Chip* c, const void* p, size_t n) {
    const Slice s = chip_room(c, n);
    if (s.p && n)
        memcpy(s.p, p, n);
    return s;
}

/**
 * Make a buffer with what it begins with.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
static void buffer_new(Chip* c, const GpuBuffer* g, const u8* data) {
    Thing* t = chip_new_thing(c, g->id, THING_BUFFER);
    if (!t)
        return;
    t->size = g->size;
    t->main = new_buffer(c, g->size);
    if (!t->main)
        return;
    u8* p          = ASK(u8*, t->main, "contents");
    const size_t n = MIN(g->h.ndata, g->size);
    if (n)
        memcpy(p, data, n);
    memset(p + n, 0, MAX(g->size, 16) - n);
}

/**
 * Write into a buffer.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
static void buffer_put(Chip* c, const GpuBuffer* g, const u8* data) {
    Thing* t       = chip_thing(c, g->id, THING_BUFFER);
    const u64 n    = g->h.ndata;
    const u64 busy = t ? MAX(t->used, t->written) : 0;
    if (!t || !t->main || !n || g->at > t->size || n > t->size - g->at)
        return;
    if (busy <= c->done) {
        memcpy(ASK(u8*, t->main, "contents") + g->at, data, n);
        return;
    }
    if (t->written <= c->done && (t->size <= ORPHAN_MAX || n == t->size)) {
        id fresh = new_buffer(c, t->size);
        if (!fresh)
            return;
        u8* p = ASK(u8*, fresh, "contents");
        if (n < t->size)
            memcpy(p, ASK(u8*, t->main, "contents"), t->size);
        memcpy(p + g->at, data, n);
        ASK(void, t->main, "release");
        t->main = fresh;
        t->used = 0;
        c->dirty |= DIRTY_ARRAYS | DIRTY_BLOCKS;
        return;
    }
    const Slice s = chip_stream(c, data, n);
    if (s.p)
        SEND(void, (id, NSUInt, id, NSUInt, NSUInt), chip_blit(c),
             "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", s.buffer, s.at,
             t->main, g->at, n);
    t->used = t->written = c->batch;
}

/**
 * Copy from one buffer to another, or into the room of answers.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param out (bool)
 * @return (void)
 */
static void buffer_copy(Chip* c, const GpuBuffer* g, bool out) {
    const Thing* from = chip_thing(c, g->from, THING_BUFFER);
    Thing* to         = out ? NULL : chip_thing(c, g->id, THING_BUFFER);
    const u64 room    = out ? c->out.n : to ? to->size : 0;
    const u64 at      = out ? g->room : g->at;
    if (!from || !from->main || g->from_at > from->size || g->size > from->size - g->from_at ||
        at > room || g->size > room - at || !g->size)
        return;
    SEND(void, (id, NSUInt, id, NSUInt, NSUInt), chip_blit(c),
         "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:", from->main, g->from_at,
         out ? c->out_buffer : to->main, at, g->size);
    ((Thing*)from)->used = c->batch;
    if (to)
        to->used = to->written = c->batch;
}

/**
 * Add up what a query has seen; its batch has ended.
 * @param c (Chip*)
 * @param g (const GpuQuery*)
 * @return (void)
 */
static void query_read(Chip* c, const GpuQuery* g) {
    Thing* t = chip_thing(c, g->id, THING_QUERY);
    u64 sum  = 0;
    chip_commit(c, true);
    const u64* seen = c->seen ? ASK(const u64*, c->seen, "contents") : NULL;
    for (size_t i = 0; t && seen && i < t->slots.n; i++)
        sum += seen[t->slots.p[i]];
    ipc_shm_write(&c->out, g->room, &sum, sizeof sum);
}

/**
 * Begin a query anew.
 * @param c (Chip*)
 * @param g (const GpuQuery*)
 * @return (void)
 */
static void query_new(Chip* c, const GpuQuery* g) {
    chip_new_thing(c, g->id, THING_QUERY);
    c->slot_query = 0;
}

/**
 * Remember data that draws use.
 * @param c (Chip*)
 * @param g (const GpuUniforms*)
 * @param data (const u8*)
 * @return (void)
 */
static void uniforms(Chip* c, const GpuUniforms* g, const u8* data) {
    if (g->stage > 1)
        return;
    c->uniforms[g->stage].n = 0;
    buf_put(&c->uniforms[g->stage], data, g->h.ndata);
    c->dirty |= DIRTY_UNIFORMS;
}

static void run_commands(Chip* c, const u8* p, u64 bytes, bool inside);

/**
 * Return the time for a budget.
 * @param ud (void*)
 * @return (f64) ms
 */
static f64 timed_now(void* ud) { return now_ms(); }

/**
 * Give the chip what a submission has written so far; what was counted stays counted.
 * @param ud (void*) Chip
 * @return (void*) the command buffer, NULL: nothing was written
 */
static void* timed_commit(void* ud) {
    Chip* c           = ud;
    const u64 spent   = c->spent;
    const Slice tally = c->tally;
    const u64 batch   = c->batch;
    chip_commit(c, false);
    c->spent = spent;
    c->tally = tally;
    for (int i = 0; i < FLIGHTS; i++)
        if (c->flights[i] && c->flight_batch[i] == batch)
            return c->flights[i];
    return NULL;
}

/**
 * Ask whether the chip has ended a command buffer.
 * @param ud (void*) Chip
 * @param piece (void*)
 * @return (GpuPiece)
 */
static GpuPiece timed_look(void* ud, void* piece) {
    Chip* c = ud;
    for (int i = 0; i < FLIGHTS; i++) {
        if (c->flights[i] != piece)
            continue;
        collect(c, i, false);
        if (c->flights[i])
            return GPU_PIECE_RUNS;
    }
    return c->slow ? GPU_PIECE_LATE : c->lost ? GPU_PIECE_FAILED : GPU_PIECE_DONE;
}

/**
 * Sleep a little while the chip works.
 * @param ud (void*) Chip
 * @return (void)
 */
static void timed_nap(void* ud) {
    chip_alive(ud);
    usleep(NAP_US);
}

/**
 * End a piece of a submission; a late one is the end of the work.
 * @param c (Chip*)
 * @param b (GpuBudget*)
 * @return (void)
 */
static void end_piece(Chip* c, GpuBudget* b) {
    if (gpu_budget_piece(b) || !b->late)
        return;
    chip_say(c, "a submission took too long");
    c->lost = c->slow = true;
}

/**
 * Do the commands of one submit, pass by pass, in command buffers of its own.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (void)
 */
static void run_work(Chip* c, const GpuHead* h, const u8* data) {
    const GpuTimed timed = {c, timed_now, timed_commit, timed_look, timed_nap};
    GpuBudget budget;
    chip_commit(c, true);
    gpu_budget_start(&budget, &timed, c->most_ms);
    c->budget = &budget;
    run_commands(c, data, h->ndata, true);
    c->budget = NULL;
    if (!c->lost)
        end_piece(c, &budget);
    chip_end_encoder(c);
}

/**
 * Do one command.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (void)
 */
static void perform(Chip* c, const GpuHead* h, const u8* data) {
    switch ((GpuOp)h->op) {
    case GPU_BUFFER_NEW:
        buffer_new(c, (const void*)h, data);
        break;
    case GPU_BUFFER_PUT:
        buffer_put(c, (const void*)h, data);
        break;
    case GPU_BUFFER_COPY:
        buffer_copy(c, (const void*)h, false);
        break;
    case GPU_BUFFER_READ:
        buffer_copy(c, (const void*)h, true);
        break;
    case GPU_FREE:
        chip_new_thing(c, ((const GpuFree*)h)->id, THING_NONE);
        break;
    case GPU_TEXTURE_NEW:
        chip_texture_new(c, (const void*)h);
        break;
    case GPU_TEXTURE_PUT:
        chip_texture_put(c, (const void*)h, data);
        break;
    case GPU_TEXTURE_READ:
        chip_texture_read(c, (const void*)h);
        break;
    case GPU_TEXTURE_COPY:
        chip_texture_copy(c, (const void*)h);
        break;
    case GPU_TEXTURE_DRAW:
        chip_texture_draw(c, (const void*)h);
        break;
    case GPU_MIPMAPS:
        chip_mipmaps(c, (const void*)h);
        break;
    case GPU_RESOLVE:
        chip_resolve(c, (const void*)h);
        break;
    case GPU_PROGRAM_NEW:
        chip_program_new(c, (const void*)h, (const char*)data);
        break;
    case GPU_TARGET:
        chip_target(c, (const void*)h);
        break;
    case GPU_RASTER:
        c->raster = *(const GpuRaster*)h;
        c->dirty |= DIRTY_RASTER;
        break;
    case GPU_TEXTURES:
        c->textures = *(const GpuTextures*)h;
        c->dirty |= DIRTY_TEXTURES;
        break;
    case GPU_UNIFORMS:
        uniforms(c, (const void*)h, data);
        break;
    case GPU_BLOCKS:
        c->blocks = *(const GpuBlocks*)h;
        c->dirty |= DIRTY_BLOCKS;
        break;
    case GPU_ARRAYS:
        c->arrays = *(const GpuArrays*)h;
        c->dirty |= DIRTY_ARRAYS;
        break;
    case GPU_CLEAR:
        chip_clear(c, (const void*)h);
        break;
    case GPU_DRAW:
        chip_draw(c, (const void*)h, data);
        break;
    case GPU_QUERY:
        query_new(c, (const void*)h);
        break;
    case GPU_QUERY_READ:
        query_read(c, (const void*)h);
        break;
    case GPU_WORK:
        run_work(c, h, data);
        break;
    default:
        chip_work_command(c, h, data);
        break;
    }
}

/**
 * Do commands that lie one after the other.
 * @param c (Chip*)
 * @param p (const u8*)
 * @param bytes (u64)
 * @param inside (bool) they are inside another one
 * @return (void)
 */
static void run_commands(Chip* c, const u8* p, u64 bytes, bool inside) {
    static const u16 sizes[GPU_OPS] = {[GPU_BUFFER_NEW]   = sizeof(GpuBuffer),
                                       [GPU_BUFFER_PUT]   = sizeof(GpuBuffer),
                                       [GPU_BUFFER_COPY]  = sizeof(GpuBuffer),
                                       [GPU_BUFFER_READ]  = sizeof(GpuBuffer),
                                       [GPU_FREE]         = sizeof(GpuFree),
                                       [GPU_TEXTURE_NEW]  = sizeof(GpuTexture),
                                       [GPU_TEXTURE_PUT]  = sizeof(GpuRegion),
                                       [GPU_TEXTURE_READ] = sizeof(GpuRegion),
                                       [GPU_TEXTURE_COPY] = sizeof(GpuCopy),
                                       [GPU_TEXTURE_DRAW] = sizeof(GpuCopy),
                                       [GPU_MIPMAPS]      = sizeof(GpuFree),
                                       [GPU_RESOLVE]      = sizeof(GpuCopy),
                                       [GPU_PROGRAM_NEW]  = sizeof(GpuProgram),
                                       [GPU_TARGET]       = sizeof(GpuTarget),
                                       [GPU_RASTER]       = sizeof(GpuRaster),
                                       [GPU_TEXTURES]     = sizeof(GpuTextures),
                                       [GPU_UNIFORMS]     = sizeof(GpuUniforms),
                                       [GPU_BLOCKS]       = sizeof(GpuBlocks),
                                       [GPU_ARRAYS]       = sizeof(GpuArrays),
                                       [GPU_CLEAR]        = sizeof(GpuClear),
                                       [GPU_DRAW]         = sizeof(GpuDraw),
                                       [GPU_QUERY]        = sizeof(GpuQuery),
                                       [GPU_QUERY_READ]   = sizeof(GpuQuery),
                                       [GPU_WORK]         = sizeof(GpuWork),
                                       [GPU_VIEW_NEW]     = sizeof(GpuView),
                                       [GPU_SAMPLER_NEW]  = sizeof(GpuSamplerNew),
                                       [GPU_PIPELINE_NEW] = sizeof(GpuPipeline),
                                       [GPU_STATUS]       = sizeof(GpuStatus),
                                       [GPU_PASS]         = sizeof(GpuPass),
                                       [GPU_COMPUTE]      = sizeof(GpuWork),
                                       [GPU_END]          = sizeof(GpuWork),
                                       [GPU_STATE]        = sizeof(GpuState),
                                       [GPU_USE]          = sizeof(GpuUse),
                                       [GPU_BIND]         = sizeof(GpuBinds),
                                       [GPU_SHAPES]       = sizeof(GpuShapes),
                                       [GPU_DISPATCH]     = sizeof(GpuDispatch),
                                       [GPU_PICTURE]      = sizeof(GpuPicture),
                                       [GPU_FILL]         = sizeof(GpuFill),
                                       [GPU_LIMIT]        = sizeof(GpuLimit)};
    for (u64 at = 0; at + sizeof(GpuHead) <= bytes && !c->lost;) {
        const GpuHead* h = (const GpuHead*)(p + at);
        if (h->op >= GPU_OPS || h->fixed != sizes[h->op] || h->bytes > bytes - at ||
            (u64)h->fixed + h->ndata > h->bytes || (inside && h->op == GPU_WORK)) {
            chip_say(c, "a damaged command: %u", h->op);
            c->lost = true;
            break;
        }
        c->ahead     = p + at + h->bytes;
        c->ahead_end = p + bytes;
        perform(c, h, (const u8*)h + h->fixed);
        at += h->bytes;
        if (c->budget && h->op == GPU_END && at < bytes && !c->lost)
            end_piece(c, c->budget);
    }
}

/**
 * Map a room that came.
 * @param c (Chip*)
 * @param m (const GpuRoom*)
 * @return (bool)
 */
static bool take_room(Chip* c, const GpuRoom* m) {
    IpcShm* s = m->out ? &c->out : &c->in;
    if (m->out && c->out_buffer) {
        ASK(void, c->out_buffer, "release");
        c->out_buffer = NULL;
    }
    ipc_shm_free(s);
    if (!ipc_shm_open(s, &m->memory, m->out))
        return false;
    if (m->out)
        c->out_buffer =
            SEND(id, (void*, NSUInt, NSUInt, id), c->device,
                 "newBufferWithBytesNoCopy:length:options:deallocator:", s->p, s->n, 0, NULL);
    return !m->out || c->out_buffer;
}

/**
 * Do a batch of commands.
 * @param c (Chip*)
 * @param bytes (u64)
 * @return (void)
 */
static void run_batch(Chip* c, u64 bytes) {
    enum { KEEP = 4 << 20 };

    bytes = MIN(bytes, c->in.n);
    buf_reserve(&c->own, (size_t)bytes + 1);
    memcpy(c->own.p, c->in.p, (size_t)bytes);
    run_commands(c, (const u8*)c->own.p, bytes, false);
    if (c->own.cap > KEEP)
        buf_free(&c->own);
}

/**
 * Tell the browser that this process still works, once a second.
 * @param c (Chip*)
 * @return (void)
 */
void chip_alive(Chip* c) {
    if (now_ms() - c->told < 1000)
        return;
    c->told = now_ms();
    ipc_send(c->channel, GPU_MSG_ALIVE, 0, &(GpuAlive){.yes = true});
    ipc_flush(c->channel, 100);
}

/**
 * Do what the browser asks until it goes away.
 * @param channel (IpcChannel*)
 * @return (void)
 */
void gpu_run(IpcChannel* channel) {
    Chip* c = g_chip;
    IpcIncoming in;
    c->batch       = 1;
    c->most_draw   = DRAW_WORK_MAX;
    c->most_submit = SUBMIT_WORK_MAX;
    c->most_ms     = SUBMIT_MS_MAX;
    c->channel     = channel;
    c->in.peer     = IPC_NO_HANDLE;
    c->out.peer    = IPC_NO_HANDLE;
    c->dirty       = DIRTY_ALL;
    c->lost        = !c->queue;
    if (c->lost)
        chip_say(c, "there is no chip");
    while (ipc_recv(channel, &in, -1) == IPC_GOT) {
        if (in.id == GPU_MSG_ROOM) {
            if (!c->lost && !take_room(c, in.body)) {
                chip_say(c, "no room for %s", ((const GpuRoom*)in.body)->out ? "answers" : "work");
                c->lost = true;
            }
            continue;
        }
        const GpuRun run = *(const GpuRun*)in.body;
        void* pool       = objc_autoreleasePoolPush();
        c->told          = now_ms();
        if (!c->lost)
            run_batch(c, run.bytes);
        if (!c->lost)
            chip_commit(c, run.wait);
        else
            chip_end_encoder(c);
        objc_autoreleasePoolPop(pool);
        c->stream_left = 0;
        const Str say  = str_cut(buf_str(&c->say), GPU_SAY_MAX - 1);
        if (!ipc_send(channel, GPU_MSG_DONE, 0,
                      &(GpuDone){.lost = c->lost, .slow = c->slow, .say = say}) ||
            !ipc_flush(channel, 1000))
            break;
        c->say.n = 0;
    }
}
