#include "metal.h"

enum {
    USAGE_READ          = 1,
    USAGE_WRITE         = 2,
    USAGE_VIEWS         = 16,
    USAGE_TARGET        = 4,
    STORAGE_PRIVATE     = 2,
    LOAD_CLEAR          = 2,
    STORE_STORE         = 1,
    FORMAT_DEPTH_FIRST  = 250,
    FORMAT_DEPTH        = 252,
    FORMAT_STENCIL      = 253,
    FORMAT_BOTH         = 260,
    FORMAT_STENCIL_VIEW = 261,
    FORMAT_RGBA8        = 70
};

/**
 * Return the MTLTextureType of a texture.
 * @param g (const GpuTexture*)
 * @return (NSUInt)
 */
static NSUInt type_of(const GpuTexture* g) {
    static const u8 types[GLSL_SHAPES] = {2, 5, 7, 3};
    return g->line ? 0 : g->samples > 1 ? 4 : types[g->shape];
}

/**
 * Return the size of a level.
 * @param g (const GpuTexture*)
 * @param level (u32)
 * @return (MtlSize)
 */
static MtlSize level_size(const GpuTexture* g, u32 level) {
    return (MtlSize){MAX(g->w >> level, 1), MAX(g->h_ >> level, 1),
                     g->shape == GLSL_3D ? MAX(g->d >> level, 1) : 1};
}

/**
 * Clear one slice of a level by drawing nothing into it.
 * @param c (Chip*)
 * @param texture (id)
 * @param g (const GpuTexture*)
 * @param level (u32)
 * @param slice (u32)
 * @param plane (u32)
 * @return (void)
 */
static void clear_slice(Chip* c, id texture, const GpuTexture* g, u32 level, u32 slice, u32 plane) {
    const bool depth   = g->format >= FORMAT_DEPTH_FIRST && g->format != FORMAT_STENCIL;
    id pass            = ASK(id, CLS("MTLRenderPassDescriptor"), "renderPassDescriptor");
    const bool stencil = g->format == FORMAT_BOTH || g->format == FORMAT_STENCIL;
    id at[2]           = {depth                         ? ASK(id, pass, "depthAttachment")
                          : g->format != FORMAT_STENCIL ? AT(ASK(id, pass, "colorAttachments"), 0)
                                                        : NULL,
                          stencil ? ASK(id, pass, "stencilAttachment") : NULL};
    for (int i = 0; i < 2; i++) {
        if (!at[i])
            continue;
        SEND(void, (id), at[i], "setTexture:", texture);
        SEND(void, (NSUInt), at[i], "setLevel:", level);
        SEND(void, (NSUInt), at[i], "setSlice:", slice);
        SEND(void, (NSUInt), at[i], "setDepthPlane:", plane);
        SEND(void, (NSUInt), at[i], "setLoadAction:", LOAD_CLEAR);
        SEND(void, (NSUInt), at[i], "setStoreAction:", STORE_STORE);
    }
    if (!at[0])
        SEND(void, (u32), at[1], "setClearStencil:", 0);
    else if (depth)
        SEND(void, (f64), at[0], "setClearDepth:", g->far ? 1.0 : 0.0);
    else
        SEND(void, (CGRect), at[0], "setClearColor:", CGRectMake(0, 0, 0, 0));
    id e = SEND(id, (id), chip_commands(c), "renderCommandEncoderWithDescriptor:", pass);
    ASK(void, e, "endEncoding");
}

/**
 * Return the bytes of a row and of all rows of a level in a format that cannot be drawn into.
 * @param format (u32)
 * @param s (MtlSize)
 * @param row (NSUInt*)
 * @param image (NSUInt*)
 * @return (void)
 */
static void raw_size(u32 format, MtlSize s, NSUInt* row, NSUInt* image) {
    const bool eight = format == 130 || format == 131 || format == 140 || format == 141 ||
                       format == 170 || format == 172 || format == 180 || format == 181 ||
                       format == 182 || format == 183;
    if (format >= 130 && format < 240) {
        *row   = (s.w + 3) / 4 * (eight ? 8 : 16);
        *image = *row * ((s.h + 3) / 4);
        return;
    }
    const NSUInt pixel = format < 20    ? 1
                         : format < 50  ? 2
                         : format < 100 ? 4
                         : format < 120 ? 8
                                        : 16;
    *row               = s.w * pixel;
    *image             = *row * s.h;
}

/**
 * Make a new texture all zero.
 * @param c (Chip*)
 * @param texture (id)
 * @param g (const GpuTexture*)
 * @return (void)
 */
static void zero(Chip* c, id texture, const GpuTexture* g) {
    chip_flush_clear(c);
    if (g->renderable)
        chip_end_encoder(c);
    for (u32 level = 0; level < g->levels; level++) {
        const MtlSize s = level_size(g, level);
        NSUInt row, image;
        raw_size(g->format, s, &row, &image);
        const Slice from = g->renderable ? (Slice){0} : chip_room(c, image);
        if (from.p)
            memset(from.p, 0, image);
        for (u32 i = 0; i < chip_slices(g) * (u32)s.d; i++) {
            const u32 slice = g->shape == GLSL_3D ? 0 : i, plane = g->shape == GLSL_3D ? i : 0;
            if (g->renderable)
                clear_slice(c, texture, g, level, slice, plane);
            else if (from.p)
                SEND(void, (id, NSUInt, NSUInt, NSUInt, MtlSize, id, NSUInt, NSUInt, MtlOrigin),
                     chip_blit(c),
                     "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:"
                     "sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:",
                     from.buffer, from.at, row, image, ((MtlSize){s.w, s.h, 1}), texture, slice,
                     level, ((MtlOrigin){0, 0, plane}));
        }
    }
}

/**
 * Make a texture as it is asked for.
 * @param c (Chip*)
 * @param g (const GpuTexture*)
 * @return (id)
 */
static id make(Chip* c, const GpuTexture* g) {
    id d = NEW("MTLTextureDescriptor");
    SEND(void, (NSUInt), d, "setTextureType:", type_of(g));
    SEND(void, (NSUInt), d, "setPixelFormat:", g->format);
    SEND(void, (NSUInt), d, "setWidth:", g->w);
    SEND(void, (NSUInt), d, "setHeight:", g->h_);
    if (g->shape == GLSL_3D)
        SEND(void, (NSUInt), d, "setDepth:", g->d);
    if (g->shape == GLSL_2D_ARRAY)
        SEND(void, (NSUInt), d, "setArrayLength:", g->d);
    SEND(void, (NSUInt), d, "setMipmapLevelCount:", MAX(g->levels, 1));
    SEND(void, (NSUInt), d, "setSampleCount:", MAX(g->samples, 1));
    SEND(void, (NSUInt), d, "setStorageMode:", STORAGE_PRIVATE);
    SEND(void, (NSUInt), d, "setUsage:",
         USAGE_READ | (g->renderable ? USAGE_TARGET : 0) | (g->writable ? USAGE_WRITE : 0) |
             (g->viewed ? USAGE_VIEWS : 0));
    id t = SEND(id, (id), c->device, "newTextureWithDescriptor:", d);
    ASK(void, d, "release");
    if (!t) {
        chip_say(c, "no memory for a texture of %u x %u x %u", g->w, g->h_, g->d);
        c->lost = true;
    }
    return t;
}

/**
 * Let go of the views of a texture.
 * @param t (Thing*)
 * @return (void)
 */
void chip_forget_views(Thing* t) {
    for (size_t i = 0; i < t->views.n; i++)
        ASK(void, t->views.p[i].texture, "release");
    t->views.n = 0;
}

/**
 * Copy from texture to texture; both parts have the same size and format.
 * @param c (Chip*)
 * @param from (id)
 * @param slice (u32)
 * @param level (u32)
 * @param o (MtlOrigin)
 * @param s (MtlSize)
 * @param to (id)
 * @param to_slice (u32)
 * @param to_level (u32)
 * @param to_o (MtlOrigin)
 * @return (void)
 */
static void copy(Chip* c, id from, u32 slice, u32 level, MtlOrigin o, MtlSize s, id to,
                 u32 to_slice, u32 to_level, MtlOrigin to_o) {
    SEND(void, (id, NSUInt, NSUInt, MtlOrigin, MtlSize, id, NSUInt, NSUInt, MtlOrigin),
         chip_blit(c),
         "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:"
         "destinationSlice:destinationLevel:destinationOrigin:",
         from, slice, level, o, s, to, to_slice, to_level, to_o);
}

/**
 * Make a texture; what one of the same number held is taken over if it is to be.
 * @param c (Chip*)
 * @param g (const GpuTexture*)
 * @return (void)
 */
void chip_texture_new(Chip* c, const GpuTexture* g) {
    const Thing* old = g->keep ? chip_thing(c, g->id, THING_TEXTURE) : NULL;
    GpuTexture was   = old ? old->t : (GpuTexture){0};
    id texture       = old ? ASK(id, old->main, "retain") : NULL;
    Thing* t         = chip_new_thing(c, g->id, THING_TEXTURE);
    if (!t)
        return;
    t->t    = *g;
    t->main = make(c, g);
    c->dirty |= DIRTY_TEXTURES;
    if (t->main && g->zero)
        zero(c, t->main, g);
    if (!texture)
        return;
    for (u32 level = 0; t->main && was.format == g->format && was.shape == g->shape &&
                        level < MIN(was.levels, g->levels);
         level++) {
        const MtlSize a = level_size(&was, level), b = level_size(g, level);
        for (u32 i = 0;
             a.w == b.w && a.h == b.h && a.d == b.d && i < MIN(chip_slices(&was), chip_slices(g));
             i++)
            copy(c, texture, i, level, (MtlOrigin){0}, a, t->main, i, level, (MtlOrigin){0});
    }
    ASK(void, texture, "release");
}

/**
 * Fill a part of a texture.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_texture_put(Chip* c, const GpuRegion* g, const u8* data) {
    Thing* t        = chip_thing(c, g->id, THING_TEXTURE);
    const MtlSize s = {g->w, g->h_, g->d};
    if (!t || !t->main ||
        !chip_inside(&t->t, g->level, (u32[]){g->x, g->y, g->z}, (u32[]){g->w, g->h_, g->d}) ||
        (u64)g->image_bytes * g->d > g->h.ndata)
        return;
    const Slice from = chip_stream(c, data, g->h.ndata);
    if (!from.p)
        return;
    const bool deep = t->t.shape == GLSL_3D;
    for (u32 i = 0; i < (deep ? 1 : g->d); i++)
        SEND(void, (id, NSUInt, NSUInt, NSUInt, MtlSize, id, NSUInt, NSUInt, MtlOrigin, NSUInt),
             chip_blit(c),
             "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
             "toTexture:destinationSlice:destinationLevel:destinationOrigin:options:",
             from.buffer, from.at + (u64)i * g->image_bytes, g->row_bytes, g->image_bytes,
             ((MtlSize){s.w, s.h, deep ? s.d : 1}), t->main, deep ? 0 : g->z + i, g->level,
             ((MtlOrigin){g->x, g->y, deep ? g->z : 0}), g->part);
    t->used = c->batch;
}

/**
 * Copy a part of a texture into the room for answers.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @return (void)
 */
void chip_texture_read(Chip* c, const GpuRegion* g) {
    const Thing* t = chip_read_from(c, g);
    if (!t || !t->main)
        return;
    const MtlSize s = {g->w, g->h_, 1};
    const bool deep = t->t.shape == GLSL_3D;
    SEND(void, (id, NSUInt, NSUInt, MtlOrigin, MtlSize, id, NSUInt, NSUInt, NSUInt, NSUInt),
         chip_blit(c),
         "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:"
         "destinationOffset:destinationBytesPerRow:destinationBytesPerImage:options:",
         t->main, deep ? 0 : g->z, g->level, ((MtlOrigin){g->x, g->y, deep ? g->z : 0}), s,
         c->out_buffer, g->room, g->row_bytes, g->image_bytes, g->part);
}

/**
 * Copy between textures of the same format.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_texture_copy(Chip* c, const GpuCopy* g) {
    Thing *from, *to;
    if (!chip_copy_inside(c, g, &from, &to) || !from->main || !to->main)
        return;
    const MtlOrigin a = {(NSUInt)g->sx, (NSUInt)g->sy, g->from_z},
                    b = {(NSUInt)g->x, (NSUInt)g->y, g->to_z};
    const MtlSize s   = {g->w, g->h_, 1};
    const bool d1 = from->t.shape == GLSL_3D, d2 = to->t.shape == GLSL_3D;
    copy(c, from->main, d1 ? 0 : g->from_z, g->from_level, (MtlOrigin){a.x, a.y, d1 ? a.z : 0}, s,
         to->main, d2 ? 0 : g->to_z, g->to_level, (MtlOrigin){b.x, b.y, d2 ? b.z : 0});
}

/**
 * Make the levels after the first one of a range out of it.
 * @param c (Chip*)
 * @param g (const GpuFree*)
 * @return (void)
 */
void chip_mipmaps(Chip* c, const GpuFree* g) {
    const Thing* t = chip_thing(c, g->id, THING_TEXTURE);
    const u32 base = g->levels & 255, top = g->levels >> 8 & 255;
    if (!t || !t->main || top <= base || top >= t->t.levels)
        return;
    id v = !base && top == t->t.levels - 1u
               ? ASK(id, t->main, "retain")
               : SEND(id, (NSUInt, NSUInt, NSRange_, NSRange_), t->main,
                      "newTextureViewWithPixelFormat:textureType:levels:slices:", t->t.format,
                      type_of(&t->t), ((NSRange_){base, top - base + 1}),
                      ((NSRange_){0, chip_slices(&t->t)}));
    if (!v)
        return;
    SEND(void, (id), chip_blit(c), "generateMipmapsForTexture:", v);
    ASK(void, v, "release");
}

/**
 * Return a texture as a sampler sees it: some of its levels, its channels in another order, or
 * only its stencil.
 * @param c (Chip*)
 * @param t (Thing*)
 * @param base (u8)
 * @param top (u8)
 * @param stencil (bool)
 * @return (id)
 */
id chip_view(Chip* c, Thing* t, u8 base, u8 top, bool stencil) {
    u32 order;
    memcpy(&order, t->t.swizzle, 4);
    base = MIN(base, t->t.levels - 1);
    top  = CLAMP(top, base, t->t.levels - 1);
    if (!order && !stencil && !base && top == t->t.levels - 1)
        return t->main;
    for (size_t i = 0; i < t->views.n; i++)
        if (t->views.p[i].base == base && t->views.p[i].top == top &&
            t->views.p[i].stencil == stencil)
            return t->views.p[i].texture;

    typedef struct Order {
        u8 c[4];
    } Order;

    const Order as_is = {{2, 3, 4, 5}};
    Order o;
    memcpy(o.c, t->t.swizzle, 4);
    id v = SEND(id, (NSUInt, NSUInt, NSRange_, NSRange_, Order), t->main,
                "newTextureViewWithPixelFormat:textureType:levels:slices:swizzle:",
                stencil ? FORMAT_STENCIL_VIEW : t->t.format, type_of(&t->t),
                ((NSRange_){base, top - base + 1u}), ((NSRange_){0, chip_slices(&t->t)}),
                order ? o : as_is);
    if (!v)
        return t->main;
    vec_push(&t->views, (View){.base = base, .top = top, .stencil = stencil, .texture = v});
    return v;
}

/**
 * Return the texture for a sampler that has none, or one that is not complete: black.
 * @param c (Chip*)
 * @param s (GlslSampler)
 * @return (id)
 */
id chip_empty(Chip* c, GlslSampler s) {
    static const u32 formats[] = {74, 73, FORMAT_RGBA8};
    static const u8 black[4]   = {0, 0, 0, 255};
    const int gives            = CLAMP(s.gives - GL_BASE_INT, 0, 2);
    id* slot                   = s.shadow ? &c->empty_shadow[s.shape] : &c->empty[s.shape][gives];
    const GpuTexture g         = {.format     = s.shadow ? FORMAT_DEPTH : formats[gives],
                                  .shape      = s.shape,
                                  .samples    = 1,
                                  .levels     = 1,
                                  .w          = 1,
                                  .h_         = 1,
                                  .d          = 1,
                                  .renderable = s.shadow};
    if (*slot)
        return *slot;
    *slot = make(c, &g);
    if (*slot && s.shadow) {
        zero(c, *slot, &g);
        return *slot;
    }
    const Slice from = chip_stream(c, black, 4);
    for (u32 i = 0; *slot && from.p && i < chip_slices(&g); i++)
        SEND(void, (id, NSUInt, NSUInt, NSUInt, MtlSize, id, NSUInt, NSUInt, MtlOrigin),
             chip_blit(c),
             "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
             "toTexture:destinationSlice:destinationLevel:destinationOrigin:",
             from.buffer, from.at, 4, 4, ((MtlSize){1, 1, 1}), *slot, i, 0, ((MtlOrigin){0}));
    return *slot;
}
