#include "gl.h"
#include <math.h>

#define F(mtl, internal, format, type, bytes) {mtl, internal, format, type, bytes}
#define BLOCK(mtl, internal, bytes) {mtl, internal, 0, 0, bytes}

static const GlFormat formats[] = {
    F(10, GL_R8_, GL_RED_, GL_UNSIGNED_BYTE_, 1),
    F(12, GL_R8_SNORM_, GL_RED_, GL_BYTE_, 1),
    F(13, GL_R8UI_, GL_RED_INTEGER_, GL_UNSIGNED_BYTE_, 1),
    F(14, GL_R8I_, GL_RED_INTEGER_, GL_BYTE_, 1),
    F(23, GL_R16UI_, GL_RED_INTEGER_, GL_UNSIGNED_SHORT_, 2),
    F(24, GL_R16I_, GL_RED_INTEGER_, GL_SHORT_, 2),
    F(25, GL_R16F_, GL_RED_, GL_HALF_FLOAT_, 2),
    F(30, GL_RG8_, GL_RG_, GL_UNSIGNED_BYTE_, 2),
    F(32, GL_RG8_SNORM_, GL_RG_, GL_BYTE_, 2),
    F(33, GL_RG8UI_, GL_RG_INTEGER_, GL_UNSIGNED_BYTE_, 2),
    F(34, GL_RG8I_, GL_RG_INTEGER_, GL_BYTE_, 2),
    F(53, GL_R32UI_, GL_RED_INTEGER_, GL_UNSIGNED_INT_, 4),
    F(54, GL_R32I_, GL_RED_INTEGER_, GL_INT_, 4),
    F(55, GL_R32F_, GL_RED_, GL_FLOAT_, 4),
    F(63, GL_RG16UI_, GL_RG_INTEGER_, GL_UNSIGNED_SHORT_, 4),
    F(64, GL_RG16I_, GL_RG_INTEGER_, GL_SHORT_, 4),
    F(65, GL_RG16F_, GL_RG_, GL_HALF_FLOAT_, 4),
    F(70, GL_RGBA8_, GL_RGBA_, GL_UNSIGNED_BYTE_, 4),
    F(71, GL_SRGB8_ALPHA8_, GL_RGBA_, GL_UNSIGNED_BYTE_, 4),
    F(72, GL_RGBA8_SNORM_, GL_RGBA_, GL_BYTE_, 4),
    F(73, GL_RGBA8UI_, GL_RGBA_INTEGER_, GL_UNSIGNED_BYTE_, 4),
    F(74, GL_RGBA8I_, GL_RGBA_INTEGER_, GL_BYTE_, 4),
    F(FORMAT_BGRA8, GL_RGBA8_, GL_RGBA_, GL_UNSIGNED_BYTE_, 4),
    F(90, GL_RGB10_A2_, GL_RGBA_, GL_UNSIGNED_INT_2_10_10_10_, 4),
    F(91, GL_RGB10_A2UI_, GL_RGBA_INTEGER_, GL_UNSIGNED_INT_2_10_10_10_, 4),
    F(92, GL_R11F_G11F_B10F_, GL_RGB_, GL_UNSIGNED_INT_10F_11F_11F_, 4),
    F(93, GL_RGB9_E5_, GL_RGB_, GL_UNSIGNED_INT_5_9_9_9_, 4),
    F(103, GL_RG32UI_, GL_RG_INTEGER_, GL_UNSIGNED_INT_, 8),
    F(104, GL_RG32I_, GL_RG_INTEGER_, GL_INT_, 8),
    F(105, GL_RG32F_, GL_RG_, GL_FLOAT_, 8),
    F(113, GL_RGBA16UI_, GL_RGBA_INTEGER_, GL_UNSIGNED_SHORT_, 8),
    F(114, GL_RGBA16I_, GL_RGBA_INTEGER_, GL_SHORT_, 8),
    F(115, GL_RGBA16F_, GL_RGBA_, GL_HALF_FLOAT_, 8),
    F(123, GL_RGBA32UI_, GL_RGBA_INTEGER_, GL_UNSIGNED_INT_, 16),
    F(124, GL_RGBA32I_, GL_RGBA_INTEGER_, GL_INT_, 16),
    F(125, GL_RGBA32F_, GL_RGBA_, GL_FLOAT_, 16),
    BLOCK(130, 0x83F1, 8),
    BLOCK(131, 0x8C4D, 8),
    BLOCK(132, 0x83F2, 16),
    BLOCK(133, 0x8C4E, 16),
    BLOCK(134, 0x83F3, 16),
    BLOCK(135, 0x8C4F, 16),
    BLOCK(140, 0x8DBB, 8),
    BLOCK(141, 0x8DBC, 8),
    BLOCK(142, 0x8DBD, 16),
    BLOCK(143, 0x8DBE, 16),
    BLOCK(150, 0x8E8E, 16),
    BLOCK(151, 0x8E8F, 16),
    BLOCK(152, 0x8E8C, 16),
    BLOCK(153, 0x8E8D, 16),
    F(250, GL_DEPTH_COMPONENT16_, GL_DEPTH_COMPONENT_, GL_UNSIGNED_SHORT_, 2),
    F(252, GL_DEPTH_COMPONENT32F_, GL_DEPTH_COMPONENT_, GL_FLOAT_, 4),
    F(FORMAT_BOTH, GL_DEPTH32F_STENCIL8_, GL_DEPTH_STENCIL_, GL_FLOAT_32_UNSIGNED_24_8_, 8)};

/**
 * Return how GL has a format of gpu_work.h, or NULL.
 * @param mtl (u32)
 * @return (const GlFormat*)
 */
const GlFormat* chip_format(u32 mtl) {
    for (size_t i = 0; i < ARRAY_LEN(formats); i++)
        if (formats[i].mtl == mtl)
            return &formats[i];
    return NULL;
}

/**
 * Return the GL target of a texture.
 * @param g (const GpuTexture*)
 * @return (GlEnum)
 */
GlEnum chip_texture_target(const GpuTexture* g) {
    static const GlEnum targets[GLSL_SHAPES] = {GL_TEXTURE_2D_, GL_TEXTURE_CUBE_MAP_,
                                                GL_TEXTURE_3D_, GL_TEXTURE_2D_ARRAY_};
    return targets[g->shape < GLSL_SHAPES ? g->shape : GLSL_2D];
}

/**
 * Attach a level, face or layer of a texture to the bound framebuffer; NULL detaches.
 * @param fb (GlEnum)
 * @param point (GlEnum)
 * @param t (const Thing*)
 * @param level (u32)
 * @param z (u32)
 * @return (void)
 */
void chip_attach(GlEnum fb, GlEnum point, const Thing* t, u32 level, u32 z) {
    if (!t || t->extra)
        gl.framebuffer_renderbuffer(fb, point, GL_RENDERBUFFER_, t ? t->extra : 0);
    else if (t->t.shape == GLSL_3D || t->t.shape == GLSL_2D_ARRAY)
        gl.framebuffer_layer(fb, point, t->name, (GlInt)level, (GlInt)z);
    else
        gl.framebuffer_texture_2d(
            fb, point, t->t.shape == GLSL_CUBE ? GL_TEXTURE_CUBE_FACE_ + z : GL_TEXTURE_2D_,
            t->name, (GlInt)level);
}

/**
 * Return where a format is attached.
 * @param mtl (u32)
 * @return (GlEnum)
 */
static GlEnum point_of(u32 mtl) {
    return mtl == FORMAT_BOTH          ? GL_DEPTH_STENCIL_ATTACHMENT_
           : mtl >= FORMAT_DEPTH_FIRST ? GL_DEPTH_ATTACHMENT_
                                       : GL_COLOR_ATTACHMENT0_;
}

/**
 * Bind a framebuffer of the tools with one level of one texture in it and nothing else.
 * @param fb (GlEnum) read or draw
 * @param fbo (GlUint)
 * @param t (const Thing*)
 * @param level (u32)
 * @param z (u32)
 * @return (void)
 */
static void frame(GlEnum fb, GlUint fbo, const Thing* t, u32 level, u32 z) {
    const GlEnum point = point_of(t->t.format);
    const GlEnum color = point == GL_COLOR_ATTACHMENT0_ ? point : 0;
    gl.bind_framebuffer(fb, fbo);
    chip_attach(fb, GL_COLOR_ATTACHMENT0_, NULL, 0, 0);
    chip_attach(fb, GL_DEPTH_STENCIL_ATTACHMENT_, NULL, 0, 0);
    chip_attach(fb, point, t, level, z);
    if (fb == GL_READ_FRAMEBUFFER_)
        gl.read_buffer(color);
    else
        gl.draw_buffers(1, &color);
}

/**
 * Let the next blit or clear write everywhere in a rectangle.
 * @param clip (const u32[4])
 * @return (void)
 */
static void open_writes(const u32 clip[4]) {
    gl.enable(GL_SCISSOR_TEST_);
    gl.scissor((GlInt)clip[0], (GlInt)clip[1], (GlSize)clip[2], (GlSize)clip[3]);
    gl.color_mask(1, 1, 1, 1);
    gl.depth_mask(1);
    gl.stencil_mask(~0u);
    gl.disable(GL_RASTERIZER_DISCARD_);
}

/**
 * Bind a texture to unit 0, to change it.
 * @param t (const Thing*)
 * @return (GlEnum) its target
 */
static GlEnum hold(const Thing* t) {
    const GlEnum target = chip_texture_target(&t->t);
    gl.active_texture(GL_TEXTURE0_);
    gl.bind_texture(target, t->name);
    return target;
}

/**
 * Write pixels, or blocks, into a part of a texture.
 * @param t (const Thing*)
 * @param f (const GlFormat*)
 * @param level (u32)
 * @param o (const u32[3])
 * @param s (const u32[3])
 * @param data (const void*)
 * @param n (size_t) bytes, for blocks
 * @return (void)
 */
static void upload(const Thing* t, const GlFormat* f, u32 level, const u32 o[3], const u32 s[3],
                   const void* data, size_t n) {
    const GlEnum target = hold(t);
    const bool deep     = t->t.shape == GLSL_3D || t->t.shape == GLSL_2D_ARRAY;
    const GlEnum face   = t->t.shape == GLSL_CUBE ? GL_TEXTURE_CUBE_FACE_ + o[2] : target;
    if (deep && f->format)
        gl.tex_sub_image_3d(target, (GlInt)level, (GlInt)o[0], (GlInt)o[1], (GlInt)o[2],
                            (GlSize)s[0], (GlSize)s[1], (GlSize)s[2], f->format, f->type, data);
    else if (deep)
        gl.compressed_sub_3d(target, (GlInt)level, (GlInt)o[0], (GlInt)o[1], (GlInt)o[2],
                             (GlSize)s[0], (GlSize)s[1], (GlSize)s[2], f->internal, (GlSize)n,
                             data);
    else if (f->format)
        gl.tex_sub_image_2d(face, (GlInt)level, (GlInt)o[0], (GlInt)o[1], (GlSize)s[0],
                            (GlSize)s[1], f->format, f->type, data);
    else
        gl.compressed_sub_2d(face, (GlInt)level, (GlInt)o[0], (GlInt)o[1], (GlSize)s[0],
                             (GlSize)s[1], f->internal, (GlSize)n, data);
}

/**
 * Return the bytes of a rectangle of a format.
 * @param f (const GlFormat*)
 * @param w (u32)
 * @param h (u32)
 * @return (u64)
 */
static u64 area_bytes(const GlFormat* f, u32 w, u32 h) {
    return f->format ? (u64)w * h * f->bytes : (u64)((w + 3) / 4) * ((h + 3) / 4) * f->bytes;
}

/**
 * Make every level of a new texture zero, depth that is to be far 1.
 * @param c (Chip*)
 * @param t (const Thing*)
 * @return (void)
 */
static void zero(Chip* c, const Thing* t) {
    const GpuTexture* g = &t->t;
    const GlFormat* f   = chip_format(g->format);
    const bool depth    = g->format >= FORMAT_DEPTH_FIRST;
    for (u32 level = 0; level < MAX(g->levels, 1); level++) {
        const u32 w = MAX(g->w >> level, 1), h = MAX(g->h_ >> level, 1);
        const u32 d    = g->shape == GLSL_3D ? MAX(g->d >> level, 1) : chip_slices(g);
        const size_t n = (size_t)area_bytes(f, w, h);
        u8* none       = depth || t->extra ? NULL : xcalloc(1, n);
        for (u32 z = 0; z < d; z++) {
            if (none) {
                upload(t, f, level, (u32[]){0, 0, z}, (u32[]){w, h, 1}, none, n);
                continue;
            }
            frame(GL_DRAW_FRAMEBUFFER_, c->draw_fbo, t, level, z);
            open_writes((u32[]){0, 0, w, h});
            const f32 to       = g->far ? 1 : 0;
            const f32 rgba[4]  = {0};
            const GlInt none_i = 0;
            if (depth)
                gl.clear_fv(GL_DEPTH_, 0, &to);
            else
                gl.clear_fv(GL_COLOR_, 0, rgba);
            if (g->format == FORMAT_BOTH)
                gl.clear_iv(GL_STENCIL_, 0, &none_i);
        }
        free(none);
    }
}

/**
 * Make the storage of a texture: several samples live in a renderbuffer, as many as the chip has.
 * @param t (Thing*)
 * @param f (const GlFormat*)
 * @return (void)
 */
static void make(Thing* t, const GlFormat* f) {
    const GpuTexture* g = &t->t;
    const GlSize w = (GlSize)MAX(g->w, 1), h = (GlSize)MAX(g->h_, 1);
    const GlSize levels = (GlSize)MAX(g->levels, 1);
    if (g->samples > 1) {
        gl.gen_renderbuffers(1, &t->extra);
        gl.bind_renderbuffer(GL_RENDERBUFFER_, t->extra);
        const GlSize samples = MIN((GlSize)g->samples, gl.most_samples);
        gl.renderbuffer_storage_ms(GL_RENDERBUFFER_, samples, f->internal, w, h);
        return;
    }
    gl.gen_textures(1, &t->name);
    const GlEnum target = hold(t);
    if (g->shape == GLSL_3D || g->shape == GLSL_2D_ARRAY)
        gl.tex_storage_3d(target, levels, f->internal, w, h, (GlSize)MAX(g->d, 1));
    else
        gl.tex_storage_2d(target, levels, f->internal, w, h);
    static const GlEnum channel[] = {0, 1, GL_RED_, GL_GREEN_, GL_BLUE_, GL_ALPHA_};
    u32 order;
    memcpy(&order, g->swizzle, 4);
    for (u32 i = 0; order && i < 4; i++)
        gl.tex_parameter_i(target, 0x8E42 + i, (GlInt)channel[MIN(g->swizzle[i], 5)]);
}

/**
 * Copy a part of one texture into another of the same format.
 * @param c (Chip*)
 * @param from (const Thing*)
 * @param a (const u32[4]) level, x, y, z
 * @param to (const Thing*)
 * @param b (const u32[4])
 * @param w (u32)
 * @param h (u32)
 * @return (void)
 */
static void copy(Chip* c, const Thing* from, const u32 a[4], const Thing* to, const u32 b[4], u32 w,
                 u32 h) {
    if (gl.copy_image && !from->extra && !to->extra) {
        gl.copy_image(from->name, chip_texture_target(&from->t), (GlInt)a[0], (GlInt)a[1],
                      (GlInt)a[2], (GlInt)a[3], to->name, chip_texture_target(&to->t), (GlInt)b[0],
                      (GlInt)b[1], (GlInt)b[2], (GlInt)b[3], (GlSize)w, (GlSize)h, 1);
        return;
    }
    const GlEnum point = point_of(from->t.format);
    frame(GL_READ_FRAMEBUFFER_, c->read_fbo, from, a[0], a[3]);
    frame(GL_DRAW_FRAMEBUFFER_, c->draw_fbo, to, b[0], b[3]);
    open_writes((u32[]){b[1], b[2], w, h});
    gl.blit_framebuffer(
        (GlInt)a[1], (GlInt)a[2], (GlInt)(a[1] + w), (GlInt)(a[2] + h), (GlInt)b[1], (GlInt)b[2],
        (GlInt)(b[1] + w), (GlInt)(b[2] + h),
        point == GL_COLOR_ATTACHMENT0_ ? GL_COLOR_BUFFER_BIT_ : GL_DEPTH_BUFFER_BIT_, GL_NEAREST_);
}

/**
 * Copy what an old texture of the same number held into the new one, level by level.
 * @param c (Chip*)
 * @param was (const Thing*)
 * @param t (const Thing*)
 * @return (void)
 */
static void keep_old(Chip* c, const Thing* was, const Thing* t) {
    const GpuTexture *a = &was->t, *b = &t->t;
    if (!was->name || !t->name || a->format != b->format || a->shape != b->shape)
        return;
    for (u32 level = 0; level < MIN(a->levels, b->levels); level++) {
        const u32 w = MAX(a->w >> level, 1), h = MAX(a->h_ >> level, 1);
        const bool deep = a->shape == GLSL_3D;
        const u32 d     = deep ? MAX(a->d >> level, 1) : chip_slices(a);
        if (w != MAX(b->w >> level, 1) || h != MAX(b->h_ >> level, 1) ||
            (deep && d != MAX(b->d >> level, 1)))
            continue;
        for (u32 z = 0; z < MIN(d, deep ? d : chip_slices(b)); z++)
            copy(c, was, (u32[]){level, 0, 0, z}, t, (u32[]){level, 0, 0, z}, w, h);
    }
}

/**
 * Make a texture; what one of the same number held is taken over if it is to be.
 * @param c (Chip*)
 * @param g (const GpuTexture*)
 * @return (void)
 */
void chip_texture_new(Chip* c, const GpuTexture* g) {
    const GlFormat* f = chip_format(g->format);
    Thing* old        = g->keep ? chip_thing(c, g->id, THING_TEXTURE) : NULL;
    Thing was         = old ? *old : (Thing){0};
    if (old)
        *old = (Thing){0};
    Thing* t = f && g->shape < GLSL_SHAPES ? chip_new_thing(c, g->id, THING_TEXTURE) : NULL;
    if (t) {
        t->t = *g;
        make(t, f);
        if (g->zero)
            zero(c, t);
        keep_old(c, &was, t);
    }
    if (was.name)
        gl.delete_textures(1, &was.name);
    if (was.extra)
        gl.delete_renderbuffers(1, &was.extra);
    free(was.depth);
    if (gl.get_error() == GL_OUT_OF_MEMORY_) {
        chip_say(c, "no memory for a texture of %u x %u x %u", g->w, g->h_, g->d);
        c->lost = true;
    }
}

/**
 * Keep the depth of an upload until its stencil comes, then write both: GL takes them together.
 * @param t (Thing*)
 * @param g (const GpuRegion*)
 * @param data (const u8*)
 * @return (void)
 */
static void put_both(Thing* t, const GpuRegion* g, const u8* data) {
    const size_t n = (size_t)g->w * g->h_;
    if (g->h.ndata < n * (g->part == 1 ? 4 : 1))
        return;
    if (g->part == 1) {
        free(t->depth);
        t->depth = xmalloc((n + 1) * 4);
        memcpy(t->depth, data, n * 4);
        t->size = n;
        return;
    }
    if (!t->depth || t->size != n)
        return;
    u32* both = xcalloc(n + 1, 8);
    for (size_t i = 0; i < n; i++) {
        memcpy(&both[i * 2], &t->depth[i], 4);
        both[i * 2 + 1] = data[i];
    }
    upload(t, chip_format(FORMAT_BOTH), g->level, (u32[]){g->x, g->y, g->z},
           (u32[]){g->w, g->h_, 1}, both, 0);
    free(both);
}

/**
 * Fill a part of a texture.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_texture_put(Chip* c, const GpuRegion* g, const u8* data) {
    Thing* t       = chip_thing(c, g->id, THING_TEXTURE);
    const u32 o[3] = {g->x, g->y, g->z};
    const u32 s[3] = {g->w, g->h_, g->d};
    if (!t || !t->name || !chip_inside(&t->t, g->level, o, s))
        return;
    if (g->part) {
        if (t->t.format == FORMAT_BOTH && g->d == 1)
            put_both(t, g, data);
        return;
    }
    const GlFormat* f = chip_format(t->t.format);
    const u64 n       = area_bytes(f, g->w, g->h_) * g->d;
    if (n > g->h.ndata || t->t.format == FORMAT_BOTH)
        return;
    upload(t, f, g->level, o, s, data, (size_t)n);
}

typedef union Pixel {
    f32 f[4];
    u32 u[4];
} Pixel;

/**
 * Return the channels of a GL format.
 * @param format (u32)
 * @return (u32)
 */
static u32 channels(u32 format) {
    return format == GL_RED_ || format == GL_RED_INTEGER_ ? 1
           : format == GL_RG_ || format == GL_RG_INTEGER_ ? 2
           : format == GL_RGB_                            ? 3
                                                          : 4;
}

/**
 * Tell whether a format holds integers that are read as integers.
 * @param f (const GlFormat*)
 * @return (bool)
 */
static bool whole(const GlFormat* f) {
    return f->format == GL_RED_INTEGER_ || f->format == GL_RG_INTEGER_ ||
           f->format == GL_RGBA_INTEGER_;
}

/**
 * Write one pixel in the layout of a format of the chip; red and blue of BGRA change places.
 * @param f (const GlFormat*)
 * @param v (const Pixel*)
 * @param p (u8*)
 * @return (void)
 */
static void pack(const GlFormat* f, const Pixel* v, u8* p) {
    if (f->type == GL_UNSIGNED_INT_2_10_10_10_) {
        u32 n[4];
        for (int i = 0; i < 4; i++)
            n[i] = whole(f) ? v->u[i] : (u32)lrintf(CLAMP(v->f[i], 0, 1) * (i < 3 ? 1023 : 3));
        const u32 all = (n[0] & 1023) | (n[1] & 1023) << 10 | (n[2] & 1023) << 20 | n[3] << 30;
        memcpy(p, &all, 4);
        return;
    }
    if (f->type == GL_UNSIGNED_INT_10F_11F_11F_) {
        const u32 all = small_float_of(v->f[0], 6) | small_float_of(v->f[1], 6) << 11 |
                        small_float_of(v->f[2], 5) << 22;
        memcpy(p, &all, 4);
        return;
    }
    const u32 n = channels(f->format), each = f->bytes / n;
    for (u32 i = 0; i < n; i++, p += each) {
        const u32 k = f->mtl == FORMAT_BGRA8 && i < 3 ? 2 - i : i;
        if (whole(f)) {
            memcpy(p, &v->u[k], each);
        } else if (f->type == GL_FLOAT_) {
            memcpy(p, &v->f[k], 4);
        } else if (f->type == GL_HALF_FLOAT_) {
            const u16 h = half_of(v->f[k]);
            memcpy(p, &h, 2);
        } else if (f->type == GL_BYTE_) {
            *p = (u8)lrintf(CLAMP(v->f[k], -1, 1) * 127);
        } else {
            *p = (u8)lrintf(CLAMP(v->f[k], 0, 1) * 255);
        }
    }
}

/**
 * Return a pixel that was read, its bytes and tens as floats.
 * @param type (GlEnum) as glReadPixels gave it
 * @param p (const u8*)
 * @return (Pixel)
 */
static Pixel decode(GlEnum type, const u8* p) {
    Pixel v;
    if (type == GL_UNSIGNED_BYTE_) {
        for (int k = 0; k < 4; k++)
            v.f[k] = (f32)p[k] / 255;
    } else if (type == GL_UNSIGNED_INT_2_10_10_10_) {
        u32 all;
        memcpy(&all, p, 4);
        for (int k = 0; k < 4; k++)
            v.f[k] = (f32)(all >> (10 * k) & (k < 3 ? 1023 : 3)) / (k < 3 ? 1023 : 3);
    } else
        memcpy(&v, p, sizeof v);
    return v;
}

/**
 * Read a framebuffer rectangle in another layout.
 * @param from (const GlFormat*)
 * @param to (const GlFormat*)
 * @param look (u8)
 * @param r (const u32[4]) x, y, width, height
 * @param out (u8*) width * height pixels of to
 * @return (void)
 */
static void read_as(const GlFormat* from, const GlFormat* to, u8 look, const u32 r[4], u8* out) {
    const bool ints  = whole(from);
    const bool sign  = from->type == GL_BYTE_ || from->type == GL_SHORT_ || from->type == GL_INT_;
    const bool small = !ints && (from->type == GL_UNSIGNED_BYTE_);
    const bool ten   = from->type == GL_UNSIGNED_INT_2_10_10_10_ && !ints;
    const GlEnum format = ints ? GL_RGBA_INTEGER_ : GL_RGBA_;
    const GlEnum type   = ints    ? sign ? GL_INT_ : GL_UNSIGNED_INT_
                          : small ? GL_UNSIGNED_BYTE_
                          : ten   ? GL_UNSIGNED_INT_2_10_10_10_
                                  : GL_FLOAT_;
    const size_t n      = (size_t)r[2] * r[3];
    const size_t each   = small || ten ? 4 : 16;
    const bool as_is = !look && to->format == format && to->type == type && to->mtl != FORMAT_BGRA8;
    u8* got          = as_is ? out : xmalloc(n * each + 1);
    gl.read_pixels((GlInt)r[0], (GlInt)r[1], (GlSize)r[2], (GlSize)r[3], format, type, got);
    for (size_t i = 0; !as_is && i < n; i++) {
        Pixel v = decode(type, got + i * each);
        if (look == 1)
            v.f[3] = 1;
        else if (look == 2)
            v.f[0] = v.f[1] = v.f[2] = v.f[3];
        else if (look == 3)
            v.f[1] = v.f[3];
        pack(to, &v, out + i * to->bytes);
    }
    if (!as_is)
        free(got);
}

/**
 * Copy a part of a texture into the room for answers.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @return (void)
 */
void chip_texture_read(Chip* c, const GpuRegion* g) {
    const Thing* t = chip_read_from(c, g);
    if (!t || !t->name || t->t.format >= 130)
        return;
    const GlFormat* f = chip_format(t->t.format);
    if (area_bytes(f, g->w, g->h_) > g->image_bytes)
        return;
    frame(GL_READ_FRAMEBUFFER_, c->read_fbo, t, g->level, g->z);
    read_as(f, f, 0, (u32[]){g->x, g->y, g->w, g->h_}, c->out.p + g->room);
}

/**
 * Copy between textures of the same format.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_texture_copy(Chip* c, const GpuCopy* g) {
    Thing *from, *to;
    if (!chip_copy_inside(c, g, &from, &to) || !from->name || !to->name ||
        from->t.format != to->t.format)
        return;
    copy(c, from, (u32[]){g->from_level, (u32)g->sx, (u32)g->sy, g->from_z}, to,
         (u32[]){g->to_level, (u32)g->x, (u32)g->y, g->to_z}, g->w, g->h_);
}

/**
 * Copy a rectangle whose channels move, which no blit does.
 * @param c (Chip*)
 * @param from (const Thing*)
 * @param to (const Thing*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
static void copy_look(Chip* c, const Thing* from, const Thing* to, const GpuCopy* g) {
    const u32* k = g->clip;
    const i64 x  = (i64)g->sx + ((i64)k[0] - (i64)g->rect[4]);
    const i64 y  = (i64)g->sy + ((i64)k[1] - (i64)g->rect[5]);
    if (x < 0 || y < 0 || whole(chip_format(to->t.format)) ||
        !chip_inside(&from->t, g->from_level, (u32[]){(u32)x, (u32)y, g->from_z},
                     (u32[]){k[2], k[3], 1}))
        return;
    const GlFormat* f = chip_format(to->t.format);
    u8* px            = xmalloc((size_t)area_bytes(f, k[2], k[3]) + 1);
    frame(GL_READ_FRAMEBUFFER_, c->read_fbo, from, g->from_level, g->from_z);
    read_as(chip_format(from->t.format), f, g->look, (u32[]){(u32)x, (u32)y, k[2], k[3]}, px);
    upload(to, f, g->to_level, (u32[]){k[0], k[1], g->to_z}, (u32[]){k[2], k[3], 1}, px, 0);
    free(px);
}

/**
 * Copy a rectangle to another size or format.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_texture_draw(Chip* c, const GpuCopy* g) {
    const Thing *from = chip_thing(c, g->from, THING_TEXTURE),
                *to   = chip_thing(c, g->to, THING_TEXTURE);
    if (!from || !to || (!from->name && !from->extra) || (!to->name && !to->extra) ||
        !chip_inside(&to->t, g->to_level, (u32[]){g->clip[0], g->clip[1], g->to_z},
                     (u32[]){g->clip[2], g->clip[3], 1}))
        return;
    if (g->look > 1) {
        copy_look(c, from, to, g);
        return;
    }
    const f32* r    = g->rect;
    const GlBit bit = g->mask == 16   ? GL_DEPTH_BUFFER_BIT_
                      : g->mask == 32 ? GL_STENCIL_BUFFER_BIT_
                                      : GL_COLOR_BUFFER_BIT_;
    frame(GL_READ_FRAMEBUFFER_, c->read_fbo, from, g->from_level, g->from_z);
    frame(GL_DRAW_FRAMEBUFFER_, c->draw_fbo, to, g->to_level, g->to_z);
    open_writes(g->clip);
    gl.blit_framebuffer((GlInt)r[0], (GlInt)r[1], (GlInt)r[2], (GlInt)r[3], (GlInt)r[4],
                        (GlInt)r[5], (GlInt)r[6], (GlInt)r[7], bit,
                        g->smooth && bit == GL_COLOR_BUFFER_BIT_ ? GL_LINEAR_ : GL_NEAREST_);
    if (g->look == 1) {
        const f32 one[4] = {0, 0, 0, 1};
        gl.color_mask(0, 0, 0, 1);
        gl.clear_fv(GL_COLOR_, 0, one);
        gl.color_mask(1, 1, 1, 1);
    }
}

/**
 * Make one sample out of several.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_resolve(Chip* c, const GpuCopy* g) {
    const Thing *from = chip_thing(c, g->from, THING_TEXTURE),
                *to   = chip_thing(c, g->to, THING_TEXTURE);
    if (!from || !to || !to->name || from->t.w != to->t.w || from->t.h_ != to->t.h_)
        return;
    const u32 all[] = {0, 0, to->t.w, to->t.h_};
    const GlBit bit = g->mask == 16   ? GL_DEPTH_BUFFER_BIT_
                      : g->mask == 32 ? GL_STENCIL_BUFFER_BIT_
                                      : GL_COLOR_BUFFER_BIT_;
    frame(GL_READ_FRAMEBUFFER_, c->read_fbo, from, 0, 0);
    frame(GL_DRAW_FRAMEBUFFER_, c->draw_fbo, to, 0, 0);
    open_writes(all);
    gl.blit_framebuffer(0, 0, (GlInt)all[2], (GlInt)all[3], 0, 0, (GlInt)all[2], (GlInt)all[3], bit,
                        GL_NEAREST_);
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
    if (!t || !t->name || top <= base || top >= t->t.levels)
        return;
    const GlEnum target = hold(t);
    gl.tex_parameter_i(target, GL_TEXTURE_BASE_LEVEL_, (GlInt)base);
    gl.tex_parameter_i(target, GL_TEXTURE_MAX_LEVEL_, (GlInt)top);
    gl.generate_mipmap(target);
}
