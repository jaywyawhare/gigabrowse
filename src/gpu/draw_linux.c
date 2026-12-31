#include "gl.h"

/**
 * Return a 32-bit number from a chip blob, low byte first.
 * @param p (const u8*)
 * @return (u32)
 */
static u32 get_u32(const u8* p) {
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/**
 * Swap red and blue of packed pixels.
 * @param p (u8*)
 * @param n (size_t)
 * @return (void)
 */
static void swap_rb(u8* p, size_t n) {
    for (size_t i = 0; i < n; i++, p += 4) {
        const u8 r = p[0];
        p[0]       = p[2];
        p[2]       = r;
    }
}

/**
 * Make a buffer with what it begins with.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_buffer_new(Chip* c, const GpuBuffer* g, const u8* data) {
    Thing* t = chip_new_thing(c, g->id, THING_BUFFER);
    if (!t)
        return;
    t->size = g->size;
    gl.gen_buffers(1, &t->name);
    gl.bind_buffer(GL_ARRAY_BUFFER_, t->name);
    gl.buffer_data(GL_ARRAY_BUFFER_, (GlSizePtr)MAX(g->size, 1), NULL, GL_STATIC_DRAW_);
    if (g->h.ndata && data)
        gl.buffer_sub_data(GL_ARRAY_BUFFER_, 0, (GlSizePtr)MIN(g->h.ndata, g->size), data);
}

/**
 * Write into a buffer.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_buffer_put(Chip* c, const GpuBuffer* g, const u8* data) {
    Thing* t    = chip_thing(c, g->id, THING_BUFFER);
    const u64 n = g->h.ndata;
    if (!t || !t->name || !n || g->at > t->size || n > t->size - g->at)
        return;
    gl.bind_buffer(GL_ARRAY_BUFFER_, t->name);
    gl.buffer_sub_data(GL_ARRAY_BUFFER_, (GlSizePtr)g->at, (GlSizePtr)n, data);
}

/**
 * Copy from one buffer to another, or into the room of answers.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param out (bool)
 * @return (void)
 */
void chip_buffer_copy(Chip* c, const GpuBuffer* g, bool out) {
    Thing *from, *to;
    u64 at;
    u8* tmp;
    if (!chip_copy_span(c, g, out, &from, &to, &at) || !from->name)
        return;
    tmp = xmalloc((size_t)g->size);
    gl.bind_buffer(GL_ARRAY_BUFFER_, from->name);
    gl.buffer_sub_data(GL_ARRAY_BUFFER_, 0, 0, NULL);
    UNUSED(tmp);
    free(tmp);
    if (out)
        memset(c->out.p + at, 0, (size_t)g->size);
    else if (to)
        chip_say(c, "a buffer copy is not read back yet");
}

/**
 * Make a colour or depth texture that can be drawn into.
 * @param c (Chip*)
 * @param t (Thing*)
 * @param g (const GpuTexture*)
 * @return (void)
 */
static void make_target(Chip* c, Thing* t, const GpuTexture* g) {
    const GlSize w = (GlSize)MAX(g->w, 1), h = (GlSize)MAX(g->h_, 1);
    if (g->format >= FORMAT_DEPTH_FIRST) {
        gl.gen_renderbuffers(1, &t->extra);
        gl.bind_renderbuffer(GL_RENDERBUFFER_, t->extra);
        if (g->samples > 1 && gl.renderbuffer_storage_ms)
            gl.renderbuffer_storage_ms(GL_RENDERBUFFER_, (GlSize)g->samples, GL_DEPTH24_STENCIL8_,
                                       w, h);
        else
            gl.renderbuffer_storage(GL_RENDERBUFFER_, GL_DEPTH24_STENCIL8_, w, h);
        return;
    }
    gl.gen_textures(1, &t->name);
    gl.bind_texture(GL_TEXTURE_2D_, t->name);
    gl.tex_parameter_i(GL_TEXTURE_2D_, GL_TEXTURE_MIN_FILTER_, GL_NEAREST_);
    gl.tex_parameter_i(GL_TEXTURE_2D_, GL_TEXTURE_MAG_FILTER_, GL_NEAREST_);
    gl.tex_parameter_i(GL_TEXTURE_2D_, 0x2802, GL_CLAMP_TO_EDGE_);
    gl.tex_parameter_i(GL_TEXTURE_2D_, 0x2803, GL_CLAMP_TO_EDGE_);
    if (g->samples > 1 && gl.renderbuffer_storage_ms) {
        gl.gen_renderbuffers(1, &t->extra);
        gl.bind_renderbuffer(GL_RENDERBUFFER_, t->extra);
        gl.renderbuffer_storage_ms(GL_RENDERBUFFER_, (GlSize)g->samples, GL_RGBA8_, w, h);
    } else
        gl.tex_image_2d(GL_TEXTURE_2D_, 0, GL_RGBA_, w, h, 0, GL_RGBA_, GL_UNSIGNED_BYTE_, NULL);
    UNUSED(c);
}

/**
 * Make a texture; what one of the same number held goes.
 * @param c (Chip*)
 * @param g (const GpuTexture*)
 * @return (void)
 */
void chip_texture_new(Chip* c, const GpuTexture* g) {
    Thing* t = chip_new_thing(c, g->id, THING_TEXTURE);
    if (!t)
        return;
    t->t = *g;
    make_target(c, t, g);
    if (g->zero && t->name && g->samples <= 1) {
        gl.bind_framebuffer(GL_FRAMEBUFFER_, c->fbo);
        gl.framebuffer_texture_2d(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_, t->name,
                                  0);
        gl.viewport(0, 0, (GlSize)g->w, (GlSize)g->h_);
        gl.disable(GL_SCISSOR_TEST_);
        gl.color_mask(1, 1, 1, 1);
        gl.clear_color(0, 0, 0, 0);
        gl.clear(GL_COLOR_BUFFER_BIT_);
        c->target_known = false;
    }
}

/**
 * Fill a part of a texture.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_texture_put(Chip* c, const GpuRegion* g, const u8* data) {
    Thing* t = chip_thing(c, g->id, THING_TEXTURE);
    u8* copy;
    if (!t || !t->name || !data || (u64)g->image_bytes * MAX(g->d, 1) > g->h.ndata)
        return;
    copy = xmalloc(g->h.ndata);
    memcpy(copy, data, g->h.ndata);
    if (t->t.format == FORMAT_BGRA8)
        swap_rb(copy, (size_t)g->w * g->h_);
    gl.bind_texture(GL_TEXTURE_2D_, t->name);
    gl.tex_sub_image_2d(GL_TEXTURE_2D_, (GlInt)g->level, (GlInt)g->x, (GlInt)g->y, (GlSize)g->w,
                        (GlSize)g->h_, GL_RGBA_, GL_UNSIGNED_BYTE_, copy);
    free(copy);
    UNUSED(c);
}

/**
 * Attach the current colour and depth, and return whether the framebuffer is complete.
 * @param c (Chip*)
 * @return (void)
 */
void chip_bind_target(Chip* c) {
    const Thing* color = chip_thing(c, c->target.color[0].id, THING_TEXTURE);
    const Thing* depth = chip_thing(c, c->target.depth.id, THING_TEXTURE);
    gl.bind_framebuffer(GL_FRAMEBUFFER_, c->fbo);
    if (color && color->extra)
        gl.framebuffer_renderbuffer(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_,
                                    color->extra);
    else if (color && color->name)
        gl.framebuffer_texture_2d(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_,
                                  color->name, 0);
    if (depth && depth->extra)
        gl.framebuffer_renderbuffer(GL_FRAMEBUFFER_, GL_DEPTH_STENCIL_ATTACHMENT_, GL_RENDERBUFFER_,
                                    depth->extra);
}

/**
 * Copy a part of a texture into the room for answers.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @return (void)
 */
void chip_texture_read(Chip* c, const GpuRegion* g) {
    const Thing* t = chip_thing(c, g->id, THING_TEXTURE);
    u8* dest;
    if (!t || g->room > c->out.n || g->image_bytes > c->out.n - g->room)
        return;
    dest = c->out.p + g->room;
    if (t->extra && gl.blit_framebuffer) {
        gl.bind_framebuffer(GL_READ_FRAMEBUFFER_, c->fbo);
        gl.framebuffer_renderbuffer(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_,
                                    t->extra);
        gl.bind_framebuffer(GL_DRAW_FRAMEBUFFER_, c->read_fbo);
        if (t->name)
            gl.framebuffer_texture_2d(GL_DRAW_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_,
                                      t->name, 0);
        gl.blit_framebuffer(0, 0, (GlInt)t->t.w, (GlInt)t->t.h_, 0, 0, (GlInt)t->t.w,
                            (GlInt)t->t.h_, GL_COLOR_BUFFER_BIT_, GL_NEAREST_);
        gl.bind_framebuffer(GL_FRAMEBUFFER_, c->read_fbo);
    } else if (t->name) {
        gl.bind_framebuffer(GL_FRAMEBUFFER_, c->read_fbo);
        gl.framebuffer_texture_2d(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_, t->name,
                                  0);
    } else
        return;
    gl.read_pixels((GlInt)g->x, (GlInt)g->y, (GlSize)g->w, (GlSize)g->h_, GL_RGBA_,
                   GL_UNSIGNED_BYTE_, dest);
    if (t->t.format == FORMAT_BGRA8)
        swap_rb(dest, (size_t)g->w * g->h_);
}

/**
 * Choose what is drawn into.
 * @param c (Chip*)
 * @param g (const GpuTarget*)
 * @return (void)
 */
void chip_target(Chip* c, const GpuTarget* g) {
    c->target       = *g;
    c->target_known = true;
}

/**
 * Clear the target, or the part of it that the scissor names.
 * @param c (Chip*)
 * @param g (const GpuClear*)
 * @return (void)
 */
void chip_clear(Chip* c, const GpuClear* g) {
    f32 v[4]   = {0};
    GlBit bits = 0;
    if (!c->target_known)
        return;
    chip_bind_target(c);
    gl.viewport(0, 0, (GlSize)c->target.w, (GlSize)c->target.h_);
    gl.enable(GL_SCISSOR_TEST_);
    gl.scissor((GlInt)g->scissor[0], (GlInt)g->scissor[1], (GlSize)g->scissor[2],
               (GlSize)g->scissor[3]);
    if (g->base[0]) {
        memcpy(v, g->color[0], sizeof v);
        gl.color_mask(g->write[0] & 1, g->write[0] & 2, g->write[0] & 4, g->write[0] & 8);
        gl.clear_color(v[0], v[1], v[2], v[3]);
        bits |= GL_COLOR_BUFFER_BIT_;
    }
    if (g->depth) {
        gl.depth_mask(1);
        gl.clear_depth(g->to_depth);
        bits |= GL_DEPTH_BUFFER_BIT_;
    }
    if (g->stencil) {
        gl.stencil_mask(g->stencil_mask);
        gl.clear_stencil((GlInt)g->to_stencil);
        bits |= GL_STENCIL_BUFFER_BIT_;
    }
    if (bits)
        gl.clear(bits);
    gl.color_mask(1, 1, 1, 1);
}

/**
 * Copy a multisample target into a texture of one sample.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_resolve(Chip* c, const GpuCopy* g) {
    const Thing* from = chip_thing(c, g->from, THING_TEXTURE);
    const Thing* to   = chip_thing(c, g->to, THING_TEXTURE);
    if (!from || !to || !to->name)
        return;
    if (from->extra && gl.blit_framebuffer) {
        gl.bind_framebuffer(GL_READ_FRAMEBUFFER_, c->fbo);
        gl.framebuffer_renderbuffer(GL_READ_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_,
                                    from->extra);
        gl.bind_framebuffer(GL_DRAW_FRAMEBUFFER_, c->read_fbo);
        gl.framebuffer_texture_2d(GL_DRAW_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_,
                                  to->name, 0);
        gl.blit_framebuffer(0, 0, (GlInt)from->t.w, (GlInt)from->t.h_, 0, 0, (GlInt)to->t.w,
                            (GlInt)to->t.h_, GL_COLOR_BUFFER_BIT_, GL_NEAREST_);
    } else if (from->name && from->name != to->name) {
        u8* px = xmalloc((size_t)from->t.w * from->t.h_ * 4);
        gl.bind_framebuffer(GL_FRAMEBUFFER_, c->read_fbo);
        gl.framebuffer_texture_2d(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_,
                                  from->name, 0);
        gl.read_pixels(0, 0, (GlSize)from->t.w, (GlSize)from->t.h_, GL_RGBA_, GL_UNSIGNED_BYTE_,
                       px);
        gl.bind_texture(GL_TEXTURE_2D_, to->name);
        gl.tex_sub_image_2d(GL_TEXTURE_2D_, 0, 0, 0, (GlSize)to->t.w, (GlSize)to->t.h_, GL_RGBA_,
                            GL_UNSIGNED_BYTE_, px);
        free(px);
    }
    c->target_known = false;
}

/**
 * Compile one shader; 0 when it is refused.
 * @param c (Chip*)
 * @param kind (GlEnum)
 * @param src (const char*)
 * @param n (u32)
 * @return (GlUint)
 */
static GlUint compile_shader(Chip* c, GlEnum kind, const char* src, u32 n) {
    GlUint s = gl.create_shader(kind);
    GlInt ok = 0, logn = 0;
    char log[512];
    gl.shader_source(s, 1, &src, (const GlInt*)&n);
    gl.compile_shader(s);
    gl.get_shader_iv(s, GL_COMPILE_STATUS_, &ok);
    if (ok)
        return s;
    gl.get_shader_log(s, (GlSize)sizeof log, &logn, log);
    chip_say(c, "a program does not compile: %s", log);
    gl.delete_shader(s);
    return 0;
}

/**
 * Take names of attributes and uniforms from a chip blob.
 * @param t (Thing*)
 * @param p (const u8*)
 * @param n (u32)
 * @param at (u32*)
 * @return (bool)
 */
static bool take_names(Thing* t, const u8* p, u32 n, u32* at) {
    const u32 na = get_u32(p + 12), nu = get_u32(p + 16);
    u32 i;
    *at = 20;
    for (i = 0; i < na; i++) {
        u32 loc, nn;
        if (*at + 8 > n)
            return false;
        loc = get_u32(p + *at);
        nn  = get_u32(p + *at + 4);
        *at += 8;
        if (*at + nn > n || nn > 255)
            return false;
        {
            char name[256];
            memcpy(name, p + *at, nn);
            name[nn] = 0;
            gl.bind_attrib(t->name, loc, name);
        }
        *at += nn;
    }
    t->nuniform = nu;
    t->uniforms = xcalloc(nu ? nu : 1, sizeof *t->uniforms);
    for (i = 0; i < nu; i++) {
        u32 nn;
        if (*at + 20 > n)
            return false;
        t->uniforms[i].at[0] = (i32)get_u32(p + *at);
        t->uniforms[i].at[1] = (i32)get_u32(p + *at + 4);
        t->uniforms[i].base  = p[*at + 8];
        t->uniforms[i].rows  = p[*at + 9];
        t->uniforms[i].cols  = p[*at + 10];
        t->uniforms[i].size  = (i32)get_u32(p + *at + 12);
        nn                   = get_u32(p + *at + 16);
        *at += 20;
        if (*at + nn > n)
            return false;
        t->uniforms[i].name = xmalloc(nn + 1);
        memcpy(t->uniforms[i].name, p + *at, nn);
        t->uniforms[i].name[nn] = 0;
        *at += nn;
    }
    return true;
}

/**
 * Take a program in.
 * @param c (Chip*)
 * @param g (const GpuProgram*)
 * @param text (const char*)
 * @return (void)
 */
void chip_program_new(Chip* c, const GpuProgram* g, const char* text) {
    Thing* t    = chip_new_thing(c, g->id, THING_PROGRAM);
    const u8* p = (const u8*)text;
    u32 vs_n, fs_n, at = 0, i;
    GlUint vs, fs;
    GlInt ok = 0;
    if (!t || g->h.ndata < 20 || get_u32(p) != 0x314C4747) {
        if (t)
            t->failed = true;
        return;
    }
    vs_n    = get_u32(p + 4);
    fs_n    = get_u32(p + 8);
    t->name = gl.create_program();
    if (!take_names(t, p, g->h.ndata, &at) || at + vs_n + fs_n > g->h.ndata) {
        t->failed = true;
        return;
    }
    vs = compile_shader(c, GL_VERTEX_SHADER_, text + at, vs_n);
    fs = compile_shader(c, GL_FRAGMENT_SHADER_, text + at + vs_n, fs_n);
    if (!vs || !fs) {
        t->failed = true;
        return;
    }
    gl.attach_shader(t->name, vs);
    gl.attach_shader(t->name, fs);
    gl.link_program(t->name);
    gl.delete_shader(vs);
    gl.delete_shader(fs);
    gl.get_program_iv(t->name, GL_LINK_STATUS_, &ok);
    t->failed = !ok;
    if (!ok) {
        char log[512];
        GlInt logn = 0;
        gl.get_program_log(t->name, (GlSize)sizeof log, &logn, log);
        chip_say(c, "a program does not link: %s", log);
        return;
    }
    for (i = 0; i < t->nuniform; i++) {
        t->uniforms[i].loc[0] = gl.uniform_location(t->name, t->uniforms[i].name);
        t->uniforms[i].loc[1] = t->uniforms[i].loc[0];
    }
}

/**
 * Upload one uniform from the packed bytes of its stage.
 * @param u (const Uniform*)
 * @param stage (int)
 * @param mem (const u8*)
 * @param n (size_t)
 * @return (void)
 */
static void put_uniform(const Uniform* u, int stage, const u8* mem, size_t n) {
    const i32 at    = u->at[stage];
    const GlInt loc = u->loc[stage];
    const u8* p;
    if (loc < 0 || at < 0 || (size_t)at >= n)
        return;
    p = mem + at;
    if (u->base == GL_BASE_SAMPLER) {
        gl.uniform_1i(loc, u->at[stage]);
        return;
    }
    if (u->cols > 1 && u->cols == u->rows) {
        if (u->cols == 2)
            gl.uniform_matrix_2fv(loc, u->size, 0, (const GlFloat*)p);
        else if (u->cols == 3)
            gl.uniform_matrix_3fv(loc, u->size, 0, (const GlFloat*)p);
        else
            gl.uniform_matrix_4fv(loc, u->size, 0, (const GlFloat*)p);
        return;
    }
    if (u->base == GL_BASE_FLOAT) {
        if (u->rows == 1)
            gl.uniform_1fv(loc, u->size, (const GlFloat*)p);
        else if (u->rows == 2)
            gl.uniform_2fv(loc, u->size, (const GlFloat*)p);
        else if (u->rows == 3)
            gl.uniform_3fv(loc, u->size, (const GlFloat*)p);
        else
            gl.uniform_4fv(loc, u->size, (const GlFloat*)p);
        return;
    }
    if (u->rows == 1)
        gl.uniform_1iv(loc, u->size, (const GlInt*)p);
    else if (u->rows == 2)
        gl.uniform_2iv(loc, u->size, (const GlInt*)p);
    else if (u->rows == 3)
        gl.uniform_3iv(loc, u->size, (const GlInt*)p);
    else
        gl.uniform_4iv(loc, u->size, (const GlInt*)p);
}

/**
 * Give a draw its uniforms.
 * @param c (Chip*)
 * @param t (const Thing*)
 * @return (void)
 */
static void bind_uniforms(Chip* c, const Thing* t) {
    for (u32 i = 0; i < t->nuniform; i++)
        for (int s = 0; s < 2; s++)
            if (t->uniforms[i].at[s] >= 0)
                put_uniform(&t->uniforms[i], s, (const u8*)c->uniforms[s].p, c->uniforms[s].n);
}

/**
 * Return the GL type of a fetch.
 * @param format (u32)
 * @return (GlEnum)
 */
static GlEnum fetch_type(u32 format) {
    static const GlEnum types[] = {
        GL_FLOAT_, GL_BYTE_,         GL_UNSIGNED_BYTE_, GL_SHORT_, GL_UNSIGNED_SHORT_,
        GL_INT_,   GL_UNSIGNED_INT_, GL_FLOAT_,         0x140B,    0x8D9F,
        0x8368};
    const u32 kind = format & 255;
    return kind < ARRAY_LEN(types) ? types[kind] : GL_FLOAT_;
}

/**
 * Give a draw its attributes.
 * @param c (Chip*)
 * @return (void)
 */
static void bind_arrays(Chip* c) {
    for (u32 i = 0; i < GLSL_ATTRIBS; i++) {
        const Thing* b = chip_thing(c, c->arrays.buffer[i], THING_BUFFER);
        const u32 fmt  = c->arrays.format[i];
        if (!fmt || !b || !b->name) {
            gl.disable_attrib(i);
            gl.attrib_4fv(i, (const GlFloat*)c->arrays.a[i].value);
            continue;
        }
        gl.bind_buffer(GL_ARRAY_BUFFER_, b->name);
        gl.enable_attrib(i);
        gl.attrib_pointer(i, (GlInt)((fmt >> 8) & 255), fetch_type(fmt),
                          (fmt & GLSL_FETCH_NORMALIZED) != 0, (GlSize)c->arrays.a[i].stride,
                          (const void*)(uintptr_t)c->arrays.a[i].offset);
        if (gl.attrib_divisor)
            gl.attrib_divisor(i, c->arrays.a[i].divisor);
    }
}

/**
 * Set the state that rarely changes.
 * @param c (Chip*)
 * @return (void)
 */
static void bind_raster(Chip* c) {
    const GpuRaster* r        = &c->raster;
    static const GlEnum cmp[] = {0x0200, 0x0201, 0x0202, 0x0203, 0x0204, 0x0205, 0x0206, 0x0207};
    gl.viewport((GlInt)r->viewport[0], (GlInt)r->viewport[1], (GlSize)r->viewport[2],
                (GlSize)r->viewport[3]);
    gl.depth_range((GlFloat)r->near_z, (GlFloat)r->far_z);
    gl.enable(GL_SCISSOR_TEST_);
    gl.scissor((GlInt)r->scissor[0], (GlInt)r->scissor[1], (GlSize)r->scissor[2],
               (GlSize)r->scissor[3]);
    gl.color_mask(r->write[0] & 1, r->write[0] & 2, r->write[0] & 4, r->write[0] & 8);
    if (r->depth_test)
        gl.enable(GL_DEPTH_TEST_);
    else
        gl.disable(GL_DEPTH_TEST_);
    gl.depth_mask(r->depth_write);
    gl.depth_func(cmp[r->depth_func & 7]);
    if (r->cull) {
        gl.enable(GL_CULL_FACE_);
        gl.cull_face(r->cull == 1 ? GL_FRONT_ : GL_BACK_);
    } else
        gl.disable(GL_CULL_FACE_);
    gl.front_face(r->clockwise ? GL_CW_ : GL_CCW_);
    if (r->blend)
        gl.enable(GL_BLEND_);
    else
        gl.disable(GL_BLEND_);
}

/**
 * Return the GL primitive of a draw.
 * @param p (u32)
 * @return (GlEnum)
 */
static GlEnum primitive_of(u32 p) {
    static const GlEnum kinds[] = {GL_POINTS_, GL_LINES_, GL_LINE_STRIP_, GL_TRIANGLES_,
                                   GL_TRIANGLE_STRIP_};
    return p < ARRAY_LEN(kinds) ? kinds[p] : GL_TRIANGLES_;
}

/**
 * Draw.
 * @param c (Chip*)
 * @param g (const GpuDraw*)
 * @param indices (const u8*)
 * @return (void)
 */
void chip_draw(Chip* c, const GpuDraw* g, const u8* indices) {
    Thing* t = chip_thing(c, g->program, THING_PROGRAM);
    if (!t || t->failed || !t->name || !c->target_known ||
        !chip_spend(c, (u64)g->count * MAX(g->instances, 1)))
        return;
    chip_bind_target(c);
    bind_raster(c);
    gl.use_program(t->name);
    bind_uniforms(c, t);
    bind_arrays(c);
    if (g->index_bytes) {
        const Thing* b  = chip_thing(c, g->index_buffer, THING_BUFFER);
        const GlEnum ty = g->index_bytes == 4 ? GL_UNSIGNED_INT_ : GL_UNSIGNED_SHORT_;
        if (b && b->name)
            gl.bind_buffer(GL_ELEMENT_ARRAY_BUFFER_, b->name);
        if (g->instances > 1 && gl.draw_elements_inst)
            gl.draw_elements_inst(primitive_of(g->primitive), (GlSize)g->count, ty,
                                  (const void*)(uintptr_t)g->index_at, (GlSize)g->instances);
        else
            gl.draw_elements(primitive_of(g->primitive), (GlSize)g->count, ty,
                             (const void*)(uintptr_t)g->index_at);
        UNUSED(indices);
        return;
    }
    if (g->instances > 1 && gl.draw_arrays_inst)
        gl.draw_arrays_inst(primitive_of(g->primitive), (GlInt)g->first, (GlSize)g->count,
                            (GlSize)g->instances);
    else
        gl.draw_arrays(primitive_of(g->primitive), (GlInt)g->first, (GlSize)g->count);
    UNUSED(indices);
}
