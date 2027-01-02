#include "gl.h"

/**
 * Make a buffer with what it begins with; the rest is zero.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_buffer_new(Chip* c, const GpuBuffer* g, const u8* data) {
    Thing* t = chip_new_thing(c, g->id, THING_BUFFER);
    if (!t)
        return;
    u8* all = calloc(1, (size_t)MAX(g->size, 1));
    if (!all) {
        chip_say(c, "no memory for a buffer");
        c->lost = true;
        return;
    }
    if (g->h.ndata && data)
        memcpy(all, data, (size_t)MIN(g->h.ndata, g->size));
    t->size = g->size;
    gl.gen_buffers(1, &t->name);
    gl.bind_buffer(GL_COPY_WRITE_BUFFER_, t->name);
    gl.buffer_data(GL_COPY_WRITE_BUFFER_, (GlSizePtr)MAX(g->size, 1), all, GL_STATIC_DRAW_);
    free(all);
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
    gl.bind_buffer(GL_COPY_WRITE_BUFFER_, t->name);
    gl.buffer_sub_data(GL_COPY_WRITE_BUFFER_, (GlSizePtr)g->at, (GlSizePtr)n, data);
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
    if (!chip_copy_span(c, g, out, &from, &to, &at) || !from->name || (!out && !to->name))
        return;
    gl.bind_buffer(GL_COPY_READ_BUFFER_, from->name);
    if (!out) {
        gl.bind_buffer(GL_COPY_WRITE_BUFFER_, to->name);
        gl.copy_buffer(GL_COPY_READ_BUFFER_, GL_COPY_WRITE_BUFFER_, (GlSizePtr)g->from_at,
                       (GlSizePtr)at, (GlSizePtr)g->size);
        return;
    }
    const void* p = gl.map_buffer(GL_COPY_READ_BUFFER_, (GlSizePtr)g->from_at, (GlSizePtr)g->size,
                                  GL_MAP_READ_BIT_);
    if (p) {
        memcpy(c->out.p + at, p, (size_t)g->size);
        gl.unmap_buffer(GL_COPY_READ_BUFFER_);
    }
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
 * Attach the colours and the depth of the target.
 * @param c (Chip*)
 * @return (bool) false: there is none
 */
bool chip_bind_target(Chip* c) {
    if (!c->target_known)
        return false;
    gl.bind_framebuffer(GL_FRAMEBUFFER_, c->fbo);
    for (u32 i = 0; i < GPU_TARGETS; i++) {
        const GpuAttachment* a = &c->target.color[i];
        chip_attach(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_ + i, chip_thing(c, a->id, THING_TEXTURE),
                    a->level, a->z);
    }
    const Thing* depth = chip_thing(c, c->target.depth.id, THING_TEXTURE);
    chip_attach(GL_FRAMEBUFFER_, GL_DEPTH_STENCIL_ATTACHMENT_, NULL, 0, 0);
    if (depth)
        chip_attach(GL_FRAMEBUFFER_,
                    depth->t.format == FORMAT_BOTH ? GL_DEPTH_STENCIL_ATTACHMENT_
                                                   : GL_DEPTH_ATTACHMENT_,
                    depth, c->target.depth.level, c->target.depth.z);
    return true;
}

/**
 * Write the mask of the colours of one target, or of all where the driver has only that.
 * @param i (u32)
 * @param m (u8)
 * @return (void)
 */
static void mask_of(u32 i, u8 m) {
    if (gl.color_maski && i < (u32)gl.most_draws)
        gl.color_maski(i, m & 1, m >> 1 & 1, m >> 2 & 1, m >> 3 & 1);
    else if (!gl.color_maski)
        gl.color_mask(m & 1, m >> 1 & 1, m >> 2 & 1, m >> 3 & 1);
}

/**
 * Choose which colours of the target are written.
 * @param c (Chip*)
 * @param write (const u8*) a mask for each
 * @return (void)
 */
static void draw_into(Chip* c, const u8* write) {
    GlEnum bufs[GPU_TARGETS];
    u8 mask = 0;
    for (u32 i = 0; i < GPU_TARGETS; i++) {
        const bool on = write[i] && chip_thing(c, c->target.color[i].id, THING_TEXTURE);
        bufs[i]       = on ? GL_COLOR_ATTACHMENT0_ + i : 0;
        if (on && !mask)
            mask = write[i];
    }
    gl.draw_buffers(GPU_TARGETS, bufs);
    if (!gl.color_maski)
        mask_of(0, mask);
    for (u32 i = 0; gl.color_maski && i < GPU_TARGETS; i++)
        mask_of(i, write[i]);
}

/**
 * Clear the target, or the part of it that the scissor names.
 * @param c (Chip*)
 * @param g (const GpuClear*)
 * @return (void)
 */
void chip_clear(Chip* c, const GpuClear* g) {
    if (!chip_bind_target(c))
        return;
    u8 all[GPU_TARGETS];
    memset(all, 15, sizeof all);
    draw_into(c, all);
    gl.enable(GL_SCISSOR_TEST_);
    gl.disable(GL_RASTERIZER_DISCARD_);
    gl.scissor((GlInt)g->scissor[0], (GlInt)g->scissor[1], (GlSize)g->scissor[2],
               (GlSize)g->scissor[3]);
    for (int i = 0; i < GPU_TARGETS; i++) {
        const u8 w = g->write[i];
        if (!g->base[i] || !chip_thing(c, c->target.color[i].id, THING_TEXTURE))
            continue;
        gl.color_mask(w & 1, w >> 1 & 1, w >> 2 & 1, w >> 3 & 1);
        if (g->base[i] == GL_BASE_FLOAT)
            gl.clear_fv(GL_COLOR_, i, (const GlFloat*)(const void*)g->color[i]);
        else if (g->base[i] == GL_BASE_INT)
            gl.clear_iv(GL_COLOR_, i, (const GlInt*)g->color[i]);
        else
            gl.clear_uiv(GL_COLOR_, i, g->color[i]);
    }
    if (g->depth) {
        gl.depth_mask(1);
        gl.clear_fv(GL_DEPTH_, 0, &g->to_depth);
    }
    if (g->stencil) {
        const GlInt to = (GlInt)g->to_stencil;
        gl.stencil_mask(g->stencil_mask);
        gl.clear_iv(GL_STENCIL_, 0, &to);
    }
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

typedef struct Blob {
    const u8* p;
    u32 n, at;
    bool bad;
} Blob;

/**
 * Return a 32-bit number from a chip blob, low byte first.
 * @param b (Blob*)
 * @return (u32)
 */
static u32 take_u32(Blob* b) {
    if (b->bad || b->n - b->at < 4) {
        b->bad = true;
        return 0;
    }
    const u8* p = b->p + b->at;
    b->at += 4;
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/**
 * Return a name from a chip blob, to be freed; empty when the blob ends too soon.
 * @param b (Blob*)
 * @return (char*)
 */
static char* take_name(Blob* b) {
    u32 n = take_u32(b);
    if (b->bad || n > b->n - b->at) {
        b->bad = true;
        n      = 0;
    }
    char* s = str_dupz(str_n((const char*)b->p + b->at, n));
    b->at += n;
    return s;
}

/**
 * Give the attributes their places.
 * @param t (Thing*)
 * @param b (Blob*)
 * @param n (u32)
 * @return (void)
 */
static void take_attribs(Thing* t, Blob* b, u32 n) {
    for (u32 i = 0; i < n && !b->bad; i++) {
        const u32 loc = take_u32(b), kind = take_u32(b);
        char* name = take_name(b);
        for (u32 c = 0; c < MIN(kind >> 8 & 255, 4) && loc + c < GLSL_ATTRIBS; c++)
            t->attrib_base[loc + c] = (u8)kind;
        if (!b->bad)
            gl.bind_attrib(t->name, loc, name);
        free(name);
    }
}

/**
 * Take the uniforms of a program.
 * @param t (Thing*)
 * @param b (Blob*)
 * @param n (u32)
 * @return (void)
 */
static void take_uniforms(Thing* t, Blob* b, u32 n) {
    t->uniforms = xcalloc(MIN(n, b->n / 20) + 1, sizeof *t->uniforms);
    for (u32 i = 0; i < MIN(n, b->n / 20) && !b->bad; i++) {
        Uniform* u     = &t->uniforms[i];
        u->at[0]       = (i32)take_u32(b);
        u->at[1]       = (i32)take_u32(b);
        const u32 kind = take_u32(b);
        u->base        = (u8)kind;
        u->rows        = (u8)(kind >> 8);
        u->cols        = (u8)(kind >> 16);
        u->size        = (i32)take_u32(b);
        u->name        = take_name(b);
        t->nuniform    = i + 1;
    }
}

/**
 * Take the uniform blocks and what transform feedback keeps.
 * @param t (Thing*)
 * @param b (Blob*)
 * @param nblocks (u32)
 * @param nfeedback (u32)
 * @param interleaved (bool)
 * @return (char**) names of the blocks, to be freed with each of them
 */
static char** take_blocks(Thing* t, Blob* b, u32 nblocks, u32 nfeedback, bool interleaved) {
    char** names = xcalloc(GL_BINDS, sizeof *names);
    char* kept[GLSL_FEEDBACK_VECTORS * 4];
    u32 n      = 0;
    t->nblocks = MIN(nblocks, GL_BINDS);
    for (u32 i = 0; i < t->nblocks; i++) {
        t->block_slot[i][0] = (i32)take_u32(b);
        t->block_slot[i][1] = (i32)take_u32(b);
        names[i]            = take_name(b);
    }
    while (n < MIN(nfeedback, ARRAY_LEN(kept)) && !b->bad)
        kept[n++] = take_name(b);
    if (n && !b->bad)
        gl.feedback_varyings(t->name, (GlSize)n, (const GlChar* const*)kept,
                             interleaved ? GL_INTERLEAVED_ATTRIBS_ : GL_SEPARATE_ATTRIBS_);
    for (u32 i = 0; i < n; i++)
        free(kept[i]);
    return names;
}

/**
 * Link two shaders into a program.
 * @param c (Chip*)
 * @param t (Thing*)
 * @param text (const char*) vertex shader, then fragment shader
 * @param vs_n (u32)
 * @param fs_n (u32)
 * @return (bool)
 */
static bool link_shaders(Chip* c, Thing* t, const char* text, u32 vs_n, u32 fs_n) {
    const GlUint vs = compile_shader(c, GL_VERTEX_SHADER_, text, vs_n);
    const GlUint fs = compile_shader(c, GL_FRAGMENT_SHADER_, text + vs_n, fs_n);
    GlInt ok        = 0;
    if (vs && fs) {
        gl.attach_shader(t->name, vs);
        gl.attach_shader(t->name, fs);
        gl.link_program(t->name);
        gl.get_program_iv(t->name, GL_LINK_STATUS_, &ok);
        if (!ok) {
            char log[512];
            GlInt logn = 0;
            gl.get_program_log(t->name, (GlSize)sizeof log, &logn, log);
            chip_say(c, "a program does not link: %s", log);
        }
    }
    gl.delete_shader(vs);
    gl.delete_shader(fs);
    return ok;
}

/**
 * Take a program in.
 * @param c (Chip*)
 * @param g (const GpuProgram*)
 * @param text (const char*)
 * @return (void)
 */
void chip_program_new(Chip* c, const GpuProgram* g, const char* text) {
    Thing* t = chip_new_thing(c, g->id, THING_PROGRAM);
    Blob b   = {.p = (const u8*)text, .n = g->h.ndata};
    if (!t)
        return;
    t->failed = true;
    if (take_u32(&b) != 0x324C4747)
        return;
    const u32 vs_n = take_u32(&b), fs_n = take_u32(&b), na = take_u32(&b), nu = take_u32(&b);
    const u32 nb = take_u32(&b), nf = take_u32(&b), interleaved = take_u32(&b);
    t->name = gl.create_program();
    take_attribs(t, &b, na);
    take_uniforms(t, &b, nu);
    char** blocks = take_blocks(t, &b, nb, nf, interleaved);
    if (!b.bad && (u64)vs_n + fs_n <= b.n - b.at)
        t->failed = !link_shaders(c, t, text + b.at, vs_n, fs_n);
    for (u32 i = 0; !t->failed && i < t->nuniform; i++)
        t->uniforms[i].loc = gl.uniform_location(t->name, t->uniforms[i].name);
    for (u32 i = 0; i < t->nblocks; i++) {
        const GlUint at = t->failed ? ~0u : gl.block_index(t->name, blocks[i]);
        if (at != ~0u)
            gl.block_binding(t->name, at, i);
        free(blocks[i]);
    }
    t->draw_id = t->failed ? -1 : gl.uniform_location(t->name, "webgl_DrawID_");
    free(blocks);
}

/**
 * Point a sampler, or an array of them, at the texture units of its places.
 * @param u (const Uniform*)
 * @param stage (int)
 * @return (void)
 */
static void put_sampler(const Uniform* u, int stage) {
    GlInt units[GLSL_SAMPLERS];
    const i32 n = MIN(u->size, GLSL_SAMPLERS - u->at[stage]);
    for (i32 i = 0; i < n; i++)
        units[i] = stage * GLSL_SAMPLERS + u->at[stage] + i;
    if (n > 0)
        gl.uniform_iv[0](u->loc, n, units);
}

/**
 * Upload one uniform; its arrays and columns are 16 bytes apart here and close together for GL.
 * @param c (Chip*)
 * @param u (const Uniform*)
 * @return (void)
 */
static void put_uniform(Chip* c, const Uniform* u) {
    const int stage = u->at[0] >= 0 ? 0 : 1;
    const i32 at    = u->at[stage];
    if (u->loc < 0 || at < 0)
        return;
    if (u->base == GL_BASE_SAMPLER) {
        if (at < GLSL_SAMPLERS)
            put_sampler(u, stage);
        return;
    }
    const Buf* mem = &c->uniforms[stage];
    const u32 cols = MAX(u->cols, 1), rows = u->rows;
    GlSize n = 0;
    if (cols > 4 || rows < 1 || rows > 4)
        return;
    c->scratch.n = 0;
    for (; n < u->size; n++) {
        const u64 from = (u64)at + (u64)n * 16 * cols;
        if (from + 16 * (cols - 1) + rows * 4 > mem->n)
            break;
        for (u32 k = 0; k < cols; k++)
            buf_put(&c->scratch, mem->p + from + 16 * k, rows * 4);
    }
    const void* v = c->scratch.p;
    if (!n)
        return;
    if (cols > 1 && rows > 1)
        gl.uniform_matrix[cols - 2][rows - 2](u->loc, n, 0, v);
    else if (u->base == GL_BASE_FLOAT)
        gl.uniform_fv[rows - 1](u->loc, n, v);
    else if (u->base == GL_BASE_UINT)
        gl.uniform_uiv[rows - 1](u->loc, n, v);
    else
        gl.uniform_iv[rows - 1](u->loc, n, v);
}

/**
 * Bind a part of a buffer, from a byte to its end.
 * @param c (Chip*)
 * @param target (GlEnum)
 * @param slot (u32)
 * @param id (u32)
 * @param at (u64)
 * @return (bool)
 */
static bool bind_part(Chip* c, GlEnum target, u32 slot, u32 id, u64 at) {
    const Thing* b = chip_thing(c, id, THING_BUFFER);
    if (!b || !b->name || at >= b->size)
        return false;
    gl.bind_buffer_range(target, slot, b->name, (GlSizePtr)at, (GlSizePtr)((b->size - at) & ~3ull));
    return true;
}

/**
 * Give a draw its uniforms and uniform blocks.
 * @param c (Chip*)
 * @param t (const Thing*)
 * @return (bool) false: a block has no buffer
 */
static bool bind_uniforms(Chip* c, const Thing* t) {
    for (u32 i = 0; i < t->nuniform; i++)
        put_uniform(c, &t->uniforms[i]);
    for (u32 i = 0; i < t->nblocks; i++) {
        const int stage = t->block_slot[i][0] >= 0 ? 0 : 1;
        const i32 slot  = t->block_slot[i][stage];
        if (slot < 0 || slot >= GLSL_BLOCKS ||
            !bind_part(c, GL_UNIFORM_BUFFER_, i, c->blocks.b[stage][slot].buffer,
                       c->blocks.b[stage][slot].at))
            return false;
    }
    return true;
}

/**
 * Return the GL type of a fetch.
 * @param format (u32)
 * @return (GlEnum)
 */
static GlEnum fetch_type(u32 format) {
    static const GlEnum types[] = {GL_FLOAT_,
                                   GL_BYTE_,
                                   GL_UNSIGNED_BYTE_,
                                   GL_SHORT_,
                                   GL_UNSIGNED_SHORT_,
                                   GL_INT_,
                                   GL_UNSIGNED_INT_,
                                   GL_FLOAT_,
                                   GL_HALF_FLOAT_,
                                   GL_INT_2_10_10_10_,
                                   GL_UNSIGNED_INT_2_10_10_10_};
    const u32 kind              = format & 255;
    return kind < ARRAY_LEN(types) ? types[kind] : GL_FLOAT_;
}

/**
 * Give an attribute that has no array its value.
 * @param i (u32)
 * @param base (u8)
 * @param value (const u32*)
 * @return (void)
 */
static void bind_value(u32 i, u8 base, const u32* value) {
    gl.disable_attrib(i);
    if (base == GL_BASE_INT)
        gl.attrib_i4iv(i, (const GlInt*)value);
    else if (base == GL_BASE_UINT)
        gl.attrib_i4uiv(i, value);
    else
        gl.attrib_4fv(i, (const GlFloat*)(const void*)value);
}

/**
 * Give a draw its attributes.
 * @param c (Chip*)
 * @param t (const Thing*)
 * @return (void)
 */
static void bind_arrays(Chip* c, const Thing* t) {
    for (u32 i = 0; i < GLSL_ATTRIBS; i++) {
        const Thing* b     = chip_thing(c, c->arrays.buffer[i], THING_BUFFER);
        const u32 fmt      = c->arrays.format[i];
        const u8 base      = t->attrib_base[i];
        const GlSize size  = (GlSize)(fmt >> 8 & 255);
        const GlSize far_  = (GlSize)c->arrays.a[i].stride;
        const void* offset = (const void*)(uintptr_t)c->arrays.a[i].offset;
        if (!fmt || !b || !b->name) {
            bind_value(i, base, c->arrays.a[i].value);
            continue;
        }
        gl.bind_buffer(GL_ARRAY_BUFFER_, b->name);
        gl.enable_attrib(i);
        if (base == GL_BASE_INT || base == GL_BASE_UINT)
            gl.attrib_ipointer(i, size, fetch_type(fmt), far_, offset);
        else
            gl.attrib_pointer(i, size, fetch_type(fmt), (fmt & GLSL_FETCH_NORMALIZED) != 0, far_,
                              offset);
        gl.attrib_divisor(i, c->arrays.a[i].divisor);
    }
}

/**
 * Set how a texture unit reads its texture.
 * @param q (GlUint) the sampler of the unit
 * @param s (const GpuSampler*)
 * @param depth (bool) the texture has depth, which is mixed only when it is compared
 * @return (void)
 */
static void set_sampler(GlUint q, const GpuSampler* s, bool depth) {
    static const GlEnum wraps[] = {GL_CLAMP_TO_EDGE_, GL_CLAMP_TO_EDGE_, GL_REPEAT_,
                                   GL_MIRRORED_REPEAT_};
    static const GlEnum names[] = {GL_TEXTURE_WRAP_S_, GL_TEXTURE_WRAP_T_, GL_TEXTURE_WRAP_R_};
    const bool mix              = !depth || s->compare;
    const u32 min               = mix && s->min;
    const u32 far_min = !s->mip ? (min ? GL_LINEAR_ : GL_NEAREST_)
                                : GL_NEAREST_MIPMAP_NEAREST_ + min + (mix && s->mip == 2 ? 2 : 0);
    gl.sampler_i(q, GL_TEXTURE_MIN_FILTER_, (GlInt)far_min);
    gl.sampler_i(q, GL_TEXTURE_MAG_FILTER_, mix && s->mag ? GL_LINEAR_ : GL_NEAREST_);
    for (int i = 0; i < 3; i++)
        gl.sampler_i(q, names[i], (GlInt)wraps[s->wrap[i] & 3]);
    gl.sampler_i(q, GL_TEXTURE_COMPARE_MODE_, s->compare ? GL_COMPARE_REF_TO_TEXTURE_ : 0);
    if (s->compare)
        gl.sampler_i(q, GL_TEXTURE_COMPARE_FUNC_, GL_NEVER_ + s->compare - 1);
    gl.sampler_f(q, GL_TEXTURE_MIN_LOD_, MAX(s->lod_min, 0));
    gl.sampler_f(q, GL_TEXTURE_MAX_LOD_, MAX(s->lod_max, MAX(s->lod_min, 0)));
    gl.sampler_f(q, GL_TEXTURE_MAX_ANISOTROPY_, (GlFloat)MAX(s->anisotropy, 1));
}

/**
 * Give a draw its textures; a unit without one reads black, as an incomplete texture does.
 * @param c (Chip*)
 * @return (void)
 */
static void bind_textures(Chip* c) {
    for (u32 unit = 0; unit < 2 * GLSL_SAMPLERS; unit++) {
        const GpuSampler* s = &c->textures.s[unit / GLSL_SAMPLERS][unit % GLSL_SAMPLERS];
        if (!s->texture && !s->top)
            continue;
        const Thing* t          = chip_thing(c, s->texture, THING_TEXTURE);
        const GpuTexture empty_ = {.shape = s->base & 3};
        const GlEnum target     = chip_texture_target(t ? &t->t : &empty_);
        gl.active_texture(GL_TEXTURE0_ + unit);
        gl.bind_texture(target, t ? t->name : 0);
        gl.bind_sampler(unit, t ? c->samplers[unit] : 0);
        if (!t)
            continue;
        const u32 base = MIN(s->base, MAX(t->t.levels, 1) - 1u);
        gl.tex_parameter_i(target, GL_TEXTURE_BASE_LEVEL_, (GlInt)base);
        gl.tex_parameter_i(target, GL_TEXTURE_MAX_LEVEL_,
                           (GlInt)CLAMP(s->top, base, MAX(t->t.levels, 1) - 1u));
        set_sampler(c->samplers[unit], s, t->t.format >= FORMAT_DEPTH_FIRST);
    }
}

/**
 * Turn a part of the state on or off.
 * @param what (GlEnum)
 * @param on (bool)
 * @return (void)
 */
static void toggle(GlEnum what, bool on) {
    if (on)
        gl.enable(what);
    else
        gl.disable(what);
}

/**
 * Set how colours are put together.
 * @param r (const GpuRaster*)
 * @return (void)
 */
static void bind_blend(const GpuRaster* r) {
    static const GlEnum factors[]   = {0,     1,     0x300, 0x301,  0x302,  0x303,  0x306, 0x307,
                                       0x304, 0x305, 0x308, 0x8001, 0x8002, 0x8003, 0x8004};
    static const GlEnum equations[] = {0x8006, 0x800A, 0x800B, 0x8007, 0x8008};
    toggle(GL_BLEND_, r->blend);
    gl.blend_func_separate(factors[r->src_rgb % 15], factors[r->dst_rgb % 15],
                           factors[r->src_alpha % 15], factors[r->dst_alpha % 15]);
    gl.blend_equation_separate(equations[r->blend_rgb % 5], equations[r->blend_alpha % 5]);
    gl.blend_color(r->blend_color[0], r->blend_color[1], r->blend_color[2], r->blend_color[3]);
}

/**
 * Set the tests of depth and stencil.
 * @param r (const GpuRaster*)
 * @return (void)
 */
static void bind_tests(const GpuRaster* r) {
    static const GlEnum ops[]   = {0x1E00, 0, 0x1E01, 0x1E02, 0x1E03, 0x150A, 0x8507, 0x8508};
    static const GlEnum sides[] = {GL_FRONT_, GL_BACK_};
    toggle(GL_DEPTH_TEST_, r->depth_test);
    gl.depth_mask(r->depth_write);
    gl.depth_func(GL_NEVER_ + (r->depth_func & 7));
    toggle(GL_STENCIL_TEST_, r->stencil_test);
    for (int i = 0; i < 2; i++) {
        const GpuFace* f = &r->face[i];
        gl.stencil_func_face(sides[i], GL_NEVER_ + (f->func & 7),
                             (GlInt)(i ? r->ref_back : r->ref_front), f->read);
        gl.stencil_op_face(sides[i], ops[f->fail & 7], ops[f->zfail & 7], ops[f->pass & 7]);
        gl.stencil_mask_face(sides[i], f->write);
    }
}

/**
 * Set the state that rarely changes.
 * @param c (Chip*)
 * @return (void)
 */
static void bind_raster(Chip* c) {
    const GpuRaster* r = &c->raster;
    draw_into(c, r->write);
    gl.viewport((GlInt)r->viewport[0], (GlInt)r->viewport[1], (GlSize)r->viewport[2],
                (GlSize)r->viewport[3]);
    gl.depth_range((GlFloat)r->near_z, (GlFloat)r->far_z);
    gl.enable(GL_SCISSOR_TEST_);
    gl.scissor((GlInt)r->scissor[0], (GlInt)r->scissor[1], (GlSize)r->scissor[2],
               (GlSize)r->scissor[3]);
    bind_tests(r);
    bind_blend(r);
    toggle(GL_CULL_FACE_, r->cull);
    gl.cull_face(r->cull == 1 ? GL_FRONT_ : GL_BACK_);
    gl.front_face(r->clockwise ? GL_CW_ : GL_CCW_);
    toggle(GL_POLYGON_OFFSET_FILL_, r->slope != 0 || r->bias != 0);
    gl.polygon_offset(r->slope, r->bias);
    toggle(GL_RASTERIZER_DISCARD_, r->discard);
    toggle(GL_SAMPLE_ALPHA_TO_COVERAGE_, r->coverage);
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
 * Bind the indices of a draw: those of a buffer, or those that came with it.
 * @param c (Chip*)
 * @param g (const GpuDraw*)
 * @param indices (const u8*)
 * @param at (u64*) where they begin
 * @return (bool) false: they are not all there
 */
static bool bind_indices(Chip* c, const GpuDraw* g, const u8* indices, u64* at) {
    const u64 n = (u64)g->count * g->index_bytes;
    *at         = 0;
    if (g->index_buffer) {
        const Thing* b = chip_thing(c, g->index_buffer, THING_BUFFER);
        if (!b || !b->name || g->index_at > b->size || n > b->size - g->index_at)
            return false;
        *at = g->index_at;
        gl.bind_buffer(GL_ELEMENT_ARRAY_BUFFER_, b->name);
        return true;
    }
    if (n > g->h.ndata)
        return false;
    gl.bind_buffer(GL_ELEMENT_ARRAY_BUFFER_, c->indices);
    gl.buffer_data(GL_ELEMENT_ARRAY_BUFFER_, (GlSizePtr)n, indices, GL_STREAM_DRAW_);
    return true;
}

/**
 * Draw what is bound, keeping the outputs of the vertices and counting what is seen if asked.
 * @param c (Chip*)
 * @param g (const GpuDraw*)
 * @param at (u64) where the indices begin
 * @return (void)
 */
static void issue(Chip* c, const GpuDraw* g, u64 at) {
    const GlEnum kind   = primitive_of(g->primitive);
    const GlSize count  = (GlSize)g->count;
    const GlSize copies = (GlSize)g->instances;
    Thing* query        = chip_thing(c, g->query, THING_QUERY);
    GlUint q            = 0;
    for (u32 i = 0; g->captures && i < GLSL_FEEDBACKS; i++)
        bind_part(c, GL_TRANSFORM_FEEDBACK_BUFFER_, i, g->capture[i], g->capture_at[i]);
    if (query) {
        gl.gen_queries(1, &q);
        vec_push(&query->queries, q);
        gl.begin_query(GL_ANY_SAMPLES_PASSED_, q);
    }
    if (g->captures)
        gl.begin_feedback(kind);
    toggle(GL_PRIMITIVE_RESTART_, g->index_bytes != 0);
    if (g->index_bytes)
        gl.draw_elements(kind, count, g->index_bytes == 4 ? GL_UNSIGNED_INT_ : GL_UNSIGNED_SHORT_,
                         (const void*)(uintptr_t)at, copies);
    else
        gl.draw_arrays(kind, (GlInt)g->first, count, copies);
    if (g->captures) {
        gl.end_feedback();
        for (u32 i = 0; i < GLSL_FEEDBACKS; i++)
            gl.bind_buffer_range(GL_TRANSFORM_FEEDBACK_BUFFER_, i, 0, 0, 0);
    }
    if (query)
        gl.end_query(GL_ANY_SAMPLES_PASSED_);
}

/**
 * Draw.
 * @param c (Chip*)
 * @param g (const GpuDraw*)
 * @param indices (const u8*)
 * @return (void)
 */
void chip_draw(Chip* c, const GpuDraw* g, const u8* indices) {
    const Thing* t = chip_thing(c, g->program, THING_PROGRAM);
    u64 at         = 0;
    if (!t || t->failed || !t->name || !chip_spend(c, (u64)g->count * MAX(g->instances, 1)) ||
        !chip_bind_target(c))
        return;
    bind_raster(c);
    gl.use_program(t->name);
    if (t->draw_id >= 0)
        gl.uniform_iv[0](t->draw_id, 1, (const GlInt*)&g->number);
    if (!bind_uniforms(c, t) || (g->index_bytes && !bind_indices(c, g, indices, &at)))
        return;
    bind_arrays(c, t);
    bind_textures(c);
    issue(c, g, at);
}

/**
 * Begin a query anew.
 * @param c (Chip*)
 * @param g (const GpuQuery*)
 * @return (void)
 */
void chip_query_new(Chip* c, const GpuQuery* g) { chip_new_thing(c, g->id, THING_QUERY); }

/**
 * Put how many of the draws of a query were seen into the room of answers.
 * @param c (Chip*)
 * @param g (const GpuQuery*)
 * @return (void)
 */
void chip_query_read(Chip* c, const GpuQuery* g) {
    const Thing* t = chip_thing(c, g->id, THING_QUERY);
    u64 sum        = 0;
    for (size_t i = 0; t && i < t->queries.n; i++) {
        GlUint seen = 0;
        gl.query_uiv(t->queries.p[i], GL_QUERY_RESULT_, &seen);
        sum += seen;
    }
    ipc_shm_write(&c->out, g->room, &sum, sizeof sum);
}
