#include "gpu_work.h"
#include "internal.h"
#include <stdio.h>

/**
 * Add a line to what a chip has to say, while there is room.
 * @param say (Buf*)
 * @param fmt (const char*)
 * @param ap (va_list)
 * @return (void)
 */
void gpu_note(Buf* say, const char* fmt, va_list ap) {
    char text[1024];
    vsnprintf(text, sizeof text, fmt, ap);
    if (say->n + strlen(text) + 1 < GPU_SAY_MAX)
        buf_printf(say, "%s%s", say->n ? "\n" : "", text);
}

/**
 * Tell the browser that this process still works, once a second.
 * @param channel (IpcChannel*)
 * @param told (f64*) when it was told last
 * @return (void)
 */
void gpu_alive(IpcChannel* channel, f64* told) {
    if (now_ms() - *told < 1000)
        return;
    *told = now_ms();
    ipc_send(channel, GPU_MSG_ALIVE, 0, &(GpuAlive){.yes = true});
    ipc_flush(channel, 100);
}

/**
 * Count the vertices or invocations of a draw or dispatch, if they are not too many.
 * @param work (u64)
 * @param most_draw (u64)
 * @param most_submit (u64)
 * @param spent (u64*) of the submission
 * @return (bool)
 */
bool gpu_fits(u64 work, u64 most_draw, u64 most_submit, u64* spent) {
    if (work > most_draw || *spent + work > most_submit)
        return false;
    *spent += work;
    return true;
}

/**
 * Return the layers or faces of a texture, or 1.
 * @param g (const GpuTexture*)
 * @return (u32)
 */
u32 chip_slices(const GpuTexture* g) {
    return g->shape == GLSL_CUBE ? 6 : g->shape == GLSL_2D_ARRAY ? g->d : 1;
}

/**
 * Tell whether a part is inside a level of a texture.
 * @param g (const GpuTexture*)
 * @param level (u32)
 * @param o (const u32[3]) where it begins; z: layer, face or plane
 * @param s (const u32[3]) its size
 * @return (bool)
 */
bool chip_inside(const GpuTexture* g, u32 level, const u32 o[3], const u32 s[3]) {
    if (level >= g->levels)
        return false;
    const u32 all[3] = {MAX(g->w >> level, 1), MAX(g->h_ >> level, 1),
                        g->shape == GLSL_3D ? MAX(g->d >> level, 1) : chip_slices(g)};
    for (int i = 0; i < 3; i++)
        if (!s[i] || o[i] > all[i] || s[i] > all[i] - o[i])
            return false;
    return true;
}

/**
 * Tell whether every byte of a command that is a bool holds 0 or 1.
 * @param h (const GpuHead*) of the size of its kind
 * @return (bool)
 */
static bool bools_sane(const GpuHead* h) {
#define AT(type, field) (u16) offsetof(type, field)
#define PASS(target) AT(GpuPass, target.load), AT(GpuPass, target.store)
#define BLEND(i) AT(GpuPipeline, color[i].on)
    static const u16 pass[]     = {PASS(color[0]),
                                   PASS(color[1]),
                                   PASS(color[2]),
                                   PASS(color[3]),
                                   PASS(color[4]),
                                   PASS(color[5]),
                                   PASS(color[6]),
                                   PASS(color[7]),
                                   PASS(depth),
                                   PASS(stencil),
                                   0};
    static const u16 pipeline[] = {BLEND(0), BLEND(1), BLEND(2),
                                   BLEND(3), BLEND(4), BLEND(5),
                                   BLEND(6), BLEND(7), AT(GpuPipeline, unclipped),
                                   0};
    static const u16 texture[]  = {AT(GpuTexture, keep),       AT(GpuTexture, zero),
                                   AT(GpuTexture, renderable), AT(GpuTexture, far),
                                   AT(GpuTexture, line),       AT(GpuTexture, writable),
                                   AT(GpuTexture, viewed),     0};
    static const u16 picture[]  = {AT(GpuPicture, out), 0};
    static const u16 program[]  = {AT(GpuProgram, invariant), AT(GpuProgram, strict), 0};
    static const u16 copy[]     = {AT(GpuCopy, smooth), 0};
    static const u16 draw[]     = {AT(GpuDraw, captures), 0};
    static const u16 clear[]    = {AT(GpuClear, depth), AT(GpuClear, stencil), 0};
#undef BLEND
#undef PASS
#undef AT
    static const u16* const all[GPU_OPS] = {
        [GPU_PASS] = pass,         [GPU_PIPELINE_NEW] = pipeline, [GPU_TEXTURE_NEW] = texture,
        [GPU_PICTURE] = picture,   [GPU_PROGRAM_NEW] = program,   [GPU_TEXTURE_COPY] = copy,
        [GPU_TEXTURE_DRAW] = copy, [GPU_RESOLVE] = copy,          [GPU_DRAW] = draw,
        [GPU_CLEAR] = clear};
    for (const u16* at = all[h->op]; at && *at; at++)
        if (((const u8*)h)[*at] > 1)
            return false;
    return true;
}

/**
 * Return the command at a place of a list, or NULL: it is damaged.
 * @param p (const u8*)
 * @param bytes (u64) of the list
 * @param at (u64) with room for a head
 * @param inside (bool) the list is inside a command
 * @return (const GpuHead*)
 */
const GpuHead* gpu_next(const u8* p, u64 bytes, u64 at, bool inside) {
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
    const GpuHead* h                = (const GpuHead*)(const void*)(p + at);
    const bool ok = h->op < GPU_OPS && h->fixed == sizes[h->op] && h->bytes <= bytes - at &&
                    (u64)h->fixed + h->ndata <= h->bytes && h->bytes && !(h->bytes % 8) &&
                    !(inside && h->op == GPU_WORK) && bools_sane(h);
    return ok ? h : NULL;
}

/**
 * Give the batches that come to a chip, and its answers back, until the other side goes away.
 * @param channel (IpcChannel*)
 * @param d (const GpuDriver*)
 * @return (void)
 */
void gpu_serve(IpcChannel* channel, const GpuDriver* d) {
    IpcIncoming in;
    while (ipc_recv(channel, &in, -1) == IPC_GOT) {
        if (in.id == GPU_MSG_ROOM) {
            d->room(d->ud, in.body);
            continue;
        }
        const GpuRun run = *(const GpuRun*)in.body;
        GpuDone done     = {0};
        d->batch(d->ud, &run, &done);
        done.say = str_cut(done.say, GPU_SAY_MAX - 1);
        if (!ipc_send(channel, GPU_MSG_DONE, 0, &done) || !ipc_flush(channel, 1000))
            break;
        d->say->n = 0;
    }
}
