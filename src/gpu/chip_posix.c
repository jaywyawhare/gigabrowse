#ifdef __APPLE__
#include "metal.h"
#else
#include "gl.h"
#endif

enum { MOST_SIDE = 16384, MOST_LAYERS = 2048, MOST_LEVELS = 15 };

/**
 * Note something for the log of the browser.
 * @param c (Chip*)
 * @param fmt (const char*)
 * @return (void)
 */
void chip_say(Chip* c, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    gpu_note(&c->say, fmt, ap);
    va_end(ap);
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
 * Make room for an object, or for none: what had the number goes, and an unused one stays unused.
 * @param c (Chip*)
 * @param number (u32)
 * @param kind (ThingKind)
 * @return (Thing*)
 */
Thing* chip_new_thing(Chip* c, u32 number, ThingKind kind) {
    if (!number || number >= GPU_IDS_MAX || (kind == THING_NONE && number >= c->things.n))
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
    if (gpu_fits(work, c->most_draw, c->most_submit, &c->spent))
        return true;
    chip_say(c, "too much work: %llu", (unsigned long long)work);
    c->lost = true;
    return false;
}

/**
 * Tell the browser that this process still works, once a second.
 * @param c (Chip*)
 * @return (void)
 */
void chip_alive(Chip* c) { gpu_alive(c->channel, &c->told); }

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
 * Tell whether a texture is of a size that a page can ask for.
 * @param g (const GpuTexture*)
 * @return (bool)
 */
static bool texture_fits(const GpuTexture* g) {
    return g->w <= MOST_SIDE && g->h_ <= MOST_SIDE && g->d <= MOST_LAYERS &&
           g->levels <= MOST_LEVELS;
}

/**
 * Lower the limits of work; they never rise.
 * @param c (Chip*)
 * @param g (const GpuLimit*)
 * @return (void)
 */
static void lower_limits(Chip* c, const GpuLimit* g) {
    c->most_draw   = MIN(c->most_draw, g->draw);
    c->most_submit = MIN(c->most_submit, g->submit);
    if (g->ms)
        c->most_ms = MIN(c->most_ms, (f64)g->ms);
}

/**
 * Tell whether both parts of a copy between textures are inside them.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @param from (Thing**)
 * @param to (Thing**)
 * @return (bool)
 */
bool chip_copy_inside(Chip* c, const GpuCopy* g, Thing** from, Thing** to) {
    const u32 a[] = {(u32)g->sx, (u32)g->sy, g->from_z}, b[] = {(u32)g->x, (u32)g->y, g->to_z};
    const u32 size[] = {g->w, g->h_, 1};
    *from            = chip_thing(c, g->from, THING_TEXTURE);
    *to              = chip_thing(c, g->to, THING_TEXTURE);
    return *from && *to && chip_inside(&(*from)->t, g->from_level, a, size) &&
           chip_inside(&(*to)->t, g->to_level, b, size);
}

/**
 * Return the texture that a read names, if the part is inside it and its answer has room.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @return (const Thing*) or NULL
 */
const Thing* chip_read_from(Chip* c, const GpuRegion* g) {
    const Thing* t = chip_thing(c, g->id, THING_TEXTURE);
    const u32 o[] = {g->x, g->y, g->z}, size[] = {g->w, g->h_, 1};
    const bool fits = t && chip_inside(&t->t, g->level, o, size) && g->room <= c->out.n &&
                      g->image_bytes <= c->out.n - g->room;
    return fits ? t : NULL;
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
    case GPU_LIMIT:
        lower_limits(c, (const void*)h);
        break;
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
        if (texture_fits((const void*)h))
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
    case GPU_TEXTURE_COPY:
        chip_texture_copy(c, (const void*)h);
        break;
    case GPU_TEXTURE_DRAW:
        chip_texture_draw(c, (const void*)h);
        break;
    case GPU_MIPMAPS:
        chip_mipmaps(c, (const void*)h);
        break;
    case GPU_BLOCKS:
        c->blocks = *(const GpuBlocks*)h;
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
    for (u64 at = 0; at + sizeof(GpuHead) <= bytes && !c->lost;) {
        const GpuHead* h = gpu_next(p, bytes, at, inside);
        if (!h) {
            chip_say(c, "a damaged command");
            c->lost = true;
            break;
        }
        at += h->bytes;
        chip_perform(c, h, (const u8*)h + h->fixed, p + at, p + bytes);
    }
}

/**
 * Take the room for work or for answers.
 * @param ud (void*) Chip
 * @param m (const GpuRoom*)
 * @return (void)
 */
static void take_room(void* ud, const GpuRoom* m) {
    Chip* c = ud;
    if (!c->lost && !chip_take_room(c, m)) {
        chip_say(c, "no room for %s", m->out ? "answers" : "work");
        c->lost = true;
    }
}

/**
 * Do a batch of commands and say how it went.
 * @param ud (void*) Chip
 * @param run (const GpuRun*)
 * @param done (GpuDone*)
 * @return (void)
 */
static void batch(void* ud, const GpuRun* run, GpuDone* done) {
    Chip* c = ud;
    c->told = now_ms();
    chip_batch(c, run);
    *done = (GpuDone){.lost  = c->lost,
                      .slow  = c->slow,
                      .rough = !chip_smooth(),
                      .lacks = chip_lacks(),
                      .say   = buf_str(&c->say)};
}

/**
 * Do what the browser asks until it goes away.
 * @param channel (IpcChannel*)
 * @return (void)
 */
void gpu_run(IpcChannel* channel) {
    Chip* c        = chip_open();
    c->most_draw   = DRAW_WORK_MAX;
    c->most_submit = SUBMIT_WORK_MAX;
    c->most_ms     = SUBMIT_MS_MAX;
    c->channel     = channel;
    c->in.peer     = IPC_NO_HANDLE;
    c->out.peer    = IPC_NO_HANDLE;
    if (c->lost)
        chip_say(c, "there is no chip");
    gpu_serve(channel, &(GpuDriver){c, take_room, batch, &c->say});
}
