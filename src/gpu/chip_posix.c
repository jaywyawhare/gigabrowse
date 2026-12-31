#ifdef __APPLE__
#include "metal.h"
#else
#include "gl.h"
#endif
#include <stdarg.h>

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
    chip_drop(c, number);
    c->things.p[number].kind = kind;
    return &c->things.p[number];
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
 * Find both ends of a buffer copy and tell whether it stays inside them.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param out (bool) into the room of answers
 * @param from (Thing**)
 * @param to (Thing**) NULL when out
 * @param at (u64*) where it lands
 * @return (bool)
 */
bool chip_copy_span(Chip* c, const GpuBuffer* g, bool out, Thing** from, Thing** to, u64* at) {
    *from          = chip_thing(c, g->from, THING_BUFFER);
    *to            = out ? NULL : chip_thing(c, g->id, THING_BUFFER);
    const u64 room = out ? c->out.n : *to ? (*to)->size : 0;
    *at            = out ? g->room : g->at;
    return *from && g->from_at <= (*from)->size && g->size <= (*from)->size - g->from_at &&
           *at <= room && g->size <= room - *at && g->size;
}

/**
 * Do a command that every chip does the same way.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (bool) false: it is for the chip of this system
 */
bool chip_command(Chip* c, const GpuHead* h, const u8* data) {
    switch ((GpuOp)h->op) {
    case GPU_BUFFER_NEW:
        chip_buffer_new(c, (const void*)h, data);
        break;
    case GPU_BUFFER_PUT:
        chip_buffer_put(c, (const void*)h, data);
        break;
    case GPU_BUFFER_COPY:
        chip_buffer_copy(c, (const void*)h, false);
        break;
    case GPU_BUFFER_READ:
        chip_buffer_copy(c, (const void*)h, true);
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
    case GPU_PROGRAM_NEW:
        chip_program_new(c, (const void*)h, (const char*)data);
        break;
    case GPU_TARGET:
        chip_target(c, (const void*)h);
        break;
    case GPU_RASTER:
        c->raster = *(const GpuRaster*)h;
        break;
    case GPU_TEXTURES:
        c->textures = *(const GpuTextures*)h;
        break;
    case GPU_UNIFORMS:
        if (((const GpuUniforms*)h)->stage < 2) {
            c->uniforms[((const GpuUniforms*)h)->stage].n = 0;
            buf_put(&c->uniforms[((const GpuUniforms*)h)->stage], data, h->ndata);
        }
        break;
    case GPU_ARRAYS:
        c->arrays = *(const GpuArrays*)h;
        break;
    case GPU_CLEAR:
        chip_clear(c, (const void*)h);
        break;
    case GPU_DRAW:
        chip_draw(c, (const void*)h, data);
        break;
    case GPU_RESOLVE:
        chip_resolve(c, (const void*)h);
        break;
    default:
        return false;
    }
    return true;
}

/**
 * Do commands that lie one after the other.
 * @param c (Chip*)
 * @param p (const u8*)
 * @param bytes (u64)
 * @param inside (bool) they are inside another one
 * @return (void)
 */
void chip_run_commands(Chip* c, const u8* p, u64 bytes, bool inside) {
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
        at += h->bytes;
        chip_perform(c, h, (const u8*)h + h->fixed, p + at, p + bytes);
    }
}

/**
 * Do what the browser asks until it goes away.
 * @param channel (IpcChannel*)
 * @return (void)
 */
void gpu_run(IpcChannel* channel) {
    Chip* c = chip_open();
    IpcIncoming in;
    c->most_draw   = DRAW_WORK_MAX;
    c->most_submit = SUBMIT_WORK_MAX;
    c->most_ms     = SUBMIT_MS_MAX;
    c->channel     = channel;
    c->in.peer     = IPC_NO_HANDLE;
    c->out.peer    = IPC_NO_HANDLE;
    if (c->lost)
        chip_say(c, "there is no chip");
    while (ipc_recv(channel, &in, -1) == IPC_GOT) {
        if (in.id == GPU_MSG_ROOM) {
            if (!c->lost && !chip_take_room(c, in.body)) {
                chip_say(c, "no room for %s", ((const GpuRoom*)in.body)->out ? "answers" : "work");
                c->lost = true;
            }
            continue;
        }
        const GpuRun run = *(const GpuRun*)in.body;
        c->told          = now_ms();
        chip_batch(c, &run);
        const Str say = str_cut(buf_str(&c->say), GPU_SAY_MAX - 1);
        if (!ipc_send(channel, GPU_MSG_DONE, 0,
                      &(GpuDone){.lost = c->lost, .slow = c->slow, .say = say}) ||
            !ipc_flush(channel, 1000))
            break;
        c->say.n = 0;
    }
}
