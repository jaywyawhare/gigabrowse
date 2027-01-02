#include "webgl.h"

#define U(k) (w->a[k].u)
#define I(k) (w->a[k].i)

enum { SAMPLES_MAX = 4, MASKED_FROM = 256 };

/**
 * Mark what a framebuffer has attached.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void framebuffer_trace(JSTracer* t, void* p) {
    const GLFramebuffer* f        = p;
    const GLAttachment* const l[] = {&f->depth, &f->stencil, &f->both};
    for (int i = 0; i < GL_COLORS; i++) {
        gl_trace(t, f->color[i].t);
        gl_trace(t, f->color[i].r);
    }
    for (size_t i = 0; i < ARRAY_LEN(l); i++) {
        gl_trace(t, l[i]->t);
        gl_trace(t, l[i]->r);
    }
}

WEB_CLASS(WebGLFramebuffer, .trace = framebuffer_trace, .finalize = gl_object_finalize);
WEB_CLASS(WebGLRenderbuffer, .finalize = gl_object_finalize);

WEB_OP(WebGLRenderingContextBase, createRenderbuffer) {
    GL* gl            = w->self;
    GLRenderbuffer* r = gl_object_new(gl, WI_WebGLRenderbuffer, sizeof *r);
    r->h.deleted      = gl->lost;
    return r->h.o.self;
}

WEB_OP(WebGLRenderingContextBase, deleteRenderbuffer) {
    GL* gl            = w->self;
    GLRenderbuffer* r = w->a[0].p;
    if (gl->lost || !r || !gl_usable(gl, r) || r->h.deleted)
        return JS_UNDEFINED;
    if (gl->renderbuffer == r)
        gl->renderbuffer = NULL;
    gl_fbo_drop(gl->draw_fb, &r->h);
    gl_fbo_drop(gl->read_fb, &r->h);
    r->h.deleted     = true;
    gl->dirty_target = true;
    if (!r->h.uses)
        gl_free_id(&r->h);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, isRenderbuffer) {
    const GLRenderbuffer* r = w->a[0].p;
    const GL* gl            = w->self;
    return js_bool(!gl->lost && r && r->h.context == gl->number && r->h.bound && !r->h.deleted);
}

WEB_OP(WebGLRenderingContextBase, bindRenderbuffer) {
    GL_BEGIN(JS_UNDEFINED);
    GLRenderbuffer* r = w->a[1].p;
    if (!gl_owns(gl, r))
        return JS_UNDEFINED;
    if (U(0) != GL_RENDERBUFFER) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target");
        return JS_UNDEFINED;
    }
    if (r)
        r->h.bound = true;
    gl->renderbuffer = r;
    return JS_UNDEFINED;
}

/**
 * Return what a renderbuffer of this format is, or NULL.
 * @param gl (const GL*)
 * @param internal (u32)
 * @return (const GLFormat*)
 */
static const GLFormat* renderbuffer_format(const GL* gl, u32 internal) {
    static const u32 old[] = {GL_RGBA4,          GL_RGB565,       GL_RGB5_A1, GL_DEPTH_COMPONENT16,
                              GL_STENCIL_INDEX8, GL_DEPTH_STENCIL};
    static const GLFormat stencil = {.internal = GL_STENCIL_INDEX8,
                                     .format   = GL_STENCIL_INDEX8,
                                     .mtl      = 260,
                                     .base     = GL_BASE_FLOAT,
                                     .bytes    = 8,
                                     .flags    = GLF_RENDER,
                                     .bits     = {0, 0, 0, 0, 0, 8}};
    bool ok                       = gl->webgl2;
    for (size_t i = 0; i < ARRAY_LEN(old); i++)
        ok |= old[i] == internal;
    if (internal == GL_STENCIL_INDEX8)
        return &stencil;
    if (internal == GL_DEPTH_STENCIL)
        return gl_format_sized(gl, GL_DEPTH24_STENCIL8);
    const GLFormat* f = gl_format_sized(gl, internal);
    if (!gl->webgl2)
        ok |= (internal == GL_SRGB8_ALPHA8 && gl_has(gl, GLX_SRGB)) ||
              (internal == GL_RGBA16F && gl_has(gl, GLX_COLOR_HALF)) ||
              (internal == GL_RGBA32F && gl_has(gl, GLX_COLOR_FLOAT_1));
    if (!ok || !f || !(f->flags & GLF_RENDER))
        return NULL;
    const bool half = internal == GL_R16F || internal == GL_RG16F || internal == GL_RGBA16F;
    if (gl->webgl2 && f->flags & GLF_FLOAT && !gl_has(gl, GLX_COLOR_FLOAT) &&
        !(half && gl_has(gl, GLX_COLOR_HALF)))
        return NULL;
    return f;
}

/**
 * Give the renderbuffer that is bound a size and format.
 * @param gl (GL*)
 * @param target (u32)
 * @param samples (i32)
 * @param internal (u32)
 * @param rw (i32)
 * @param rh (i32)
 * @return (void)
 */
static void renderbuffer_storage(GL* gl, u32 target, i32 samples, u32 internal, i32 rw, i32 rh) {
    GLRenderbuffer* r = gl->renderbuffer;
    const GLFormat* f = renderbuffer_format(gl, internal);
    if (target != GL_RENDERBUFFER || !f) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target or format");
        return;
    }
    if (rw < 0 || rh < 0 || rw > GL_SIDE_MAX || rh > GL_SIDE_MAX || samples < 0) {
        gl_error(gl, GL_INVALID_VALUE, "size out of range");
        return;
    }
    if (!r || samples > SAMPLES_MAX ||
        (samples && (f->base != GL_BASE_FLOAT || internal == GL_DEPTH_STENCIL))) {
        gl_error(gl, GL_INVALID_OPERATION, "no renderbuffer, or too many samples");
        return;
    }
    const bool many = gpu_smooth(gl->share->gpu);
    const int real  = many && samples > 1 ? SAMPLES_MAX : 1;
    const u64 bytes = (u64)rw * (u64)rh * (u64)real * f->bytes;
    if (!gl_affordable(gl, bytes))
        return;
    gl_use(gl);
    if (!r->h.id)
        r->h.id = gpu_new_id(gl->share->gpu);
    gl_charge(&r->h, bytes);
    r->w       = rw;
    r->hh      = rh;
    r->f       = f;
    r->samples = many && samples ? real : 0;
    if (rw && rh)
        gpu_put(gl->share->gpu, GPU_TEXTURE_NEW,
                &(GpuTexture){.id         = r->h.id,
                              .format     = f->mtl,
                              .samples    = (u8)real,
                              .levels     = 1,
                              .w          = (u32)rw,
                              .h_         = (u32)rh,
                              .d          = 1,
                              .renderable = true,
                              .zero       = true,
                              .far        = true},
                sizeof(GpuTexture), NULL, 0);
    gl->dirty_target = true;
}

WEB_OP(WebGLRenderingContextBase, renderbufferStorage) {
    GL_BEGIN(JS_UNDEFINED);
    renderbuffer_storage(gl, U(0), 0, U(1), I(2), I(3));
    return JS_UNDEFINED;
}

WEB_OP(WebGL2RenderingContextBase, renderbufferStorageMultisample) {
    GL_BEGIN(JS_UNDEFINED);
    renderbuffer_storage(gl, U(0), I(1), U(2), I(3), I(4));
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, getRenderbufferParameter) {
    GL_BEGIN(JS_NULL);
    const GLRenderbuffer* r = gl->renderbuffer;
    if (U(0) != GL_RENDERBUFFER) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target");
        return JS_NULL;
    }
    if (!r) {
        gl_error(gl, GL_INVALID_OPERATION, "no renderbuffer bound");
        return JS_NULL;
    }
    switch (U(1)) {
    case GL_RENDERBUFFER_WIDTH:
        return js_int(r->w);
    case GL_RENDERBUFFER_HEIGHT:
        return js_int(r->hh);
    case GL_RENDERBUFFER_INTERNAL_FORMAT:
        return js_number(!r->f                                                  ? GL_RGBA4
                         : !gl->webgl2 && r->f->internal == GL_DEPTH24_STENCIL8 ? GL_DEPTH_STENCIL
                                                                                : r->f->internal);
    case GL_RENDERBUFFER_SAMPLES:
        if (gl->webgl2)
            return js_int(r->samples);
        break;
    default:
        if (U(1) >= GL_RENDERBUFFER_RED_SIZE && U(1) <= GL_RENDERBUFFER_STENCIL_SIZE)
            return js_int(r->f ? r->f->bits[U(1) - GL_RENDERBUFFER_RED_SIZE] : 0);
    }
    gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
    return JS_NULL;
}

WEB_OP(WebGL2RenderingContextBase, getInternalformatParameter) {
    GL_BEGIN(JS_NULL);
    const GLFormat* f       = renderbuffer_format(gl, U(1));
    static const i32 four[] = {SAMPLES_MAX};
    if (U(0) != GL_RENDERBUFFER || U(2) != GL_SAMPLES || !f) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target, format or name");
        return JS_NULL;
    }
    const size_t n = f->base == GL_BASE_FLOAT && gpu_smooth(gl->share->gpu) ? 1 : 0;
    return js_typed_array(w->cx, JS_I32, js_arraybuffer(w->cx, four, n * 4), 0, n);
}

WEB_OP(WebGLRenderingContextBase, createFramebuffer) {
    GL* gl           = w->self;
    GLFramebuffer* f = gl_object_new(gl, WI_WebGLFramebuffer, sizeof *f);
    f->h.deleted     = gl->lost;
    f->draw[0] = f->read = GL_COLOR_ATTACHMENT0;
    return f->h.o.self;
}

/**
 * Empty an attachment.
 * @param a (GLAttachment*)
 * @return (void)
 */
static void detach(GLAttachment* a) {
    if (a->t)
        gl_release(&a->t->h);
    if (a->r)
        gl_release(&a->r->h);
    *a = (GLAttachment){0};
}

/**
 * Take an object out of a framebuffer; NULL is fine.
 * @param f (GLFramebuffer*)
 * @param o (const GLObject*)
 * @return (void)
 */
void gl_fbo_drop(GLFramebuffer* f, const GLObject* o) {
    if (!f)
        return;
    GLAttachment* const l[] = {&f->depth, &f->stencil, &f->both};
    for (int i = 0; i < GL_COLORS; i++)
        if ((f->color[i].t && &f->color[i].t->h == o) || (f->color[i].r && &f->color[i].r->h == o))
            detach(&f->color[i]);
    for (size_t i = 0; i < ARRAY_LEN(l); i++)
        if ((l[i]->t && &l[i]->t->h == o) || (l[i]->r && &l[i]->r->h == o))
            detach(l[i]);
}

WEB_OP(WebGLRenderingContextBase, deleteFramebuffer) {
    GL* gl           = w->self;
    GLFramebuffer* f = w->a[0].p;
    if (gl->lost || !f || !gl_usable(gl, f) || f->h.deleted)
        return JS_UNDEFINED;
    for (int i = 0; i < GL_COLORS; i++)
        detach(&f->color[i]);
    detach(&f->depth);
    detach(&f->stencil);
    detach(&f->both);
    if (gl->draw_fb == f)
        gl->draw_fb = NULL;
    if (gl->read_fb == f)
        gl->read_fb = NULL;
    f->h.deleted     = true;
    gl->dirty_target = gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, isFramebuffer) {
    const GLFramebuffer* f = w->a[0].p;
    const GL* gl           = w->self;
    return js_bool(!gl->lost && f && f->h.context == gl->number && f->h.bound && !f->h.deleted);
}

WEB_OP(WebGLRenderingContextBase, bindFramebuffer) {
    GL_BEGIN(JS_UNDEFINED);
    GLFramebuffer* f = w->a[1].p;
    const u32 target = U(0);
    if (!gl_owns(gl, f))
        return JS_UNDEFINED;
    if (target != GL_FRAMEBUFFER &&
        !(gl->webgl2 && (target == GL_DRAW_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER))) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target");
        return JS_UNDEFINED;
    }
    if (f)
        f->h.bound = true;
    if (target != GL_READ_FRAMEBUFFER)
        gl->draw_fb = f;
    if (target != GL_DRAW_FRAMEBUFFER)
        gl->read_fb = f;
    gl->dirty_target = gl->dirty_raster = true;
    return JS_UNDEFINED;
}

/**
 * Return the framebuffer of a target; false, with an error, for a target that is none.
 * @param gl (GL*)
 * @param target (u32)
 * @param f (GLFramebuffer**)
 * @return (bool)
 */
static bool target_fbo(GL* gl, u32 target, GLFramebuffer** f) {
    const bool two = target == GL_DRAW_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER;
    if (target != GL_FRAMEBUFFER && !(gl->webgl2 && two)) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target");
        return false;
    }
    *f = target == GL_READ_FRAMEBUFFER ? gl->read_fb : gl->draw_fb;
    return true;
}

/**
 * Return the place of an attachment in a framebuffer; NULL, with an error, for a wrong name.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @param name (u32)
 * @return (GLAttachment*)
 */
static GLAttachment* slot(GL* gl, GLFramebuffer* f, u32 name) {
    const u32 i = name - GL_COLOR_ATTACHMENT0;
    if (i < GL_COLORS && (!i || gl->webgl2 || gl_has(gl, GLX_DRAW_BUFFERS)))
        return &f->color[i];
    if (name == GL_DEPTH_ATTACHMENT)
        return &f->depth;
    if (name == GL_STENCIL_ATTACHMENT)
        return &f->stencil;
    if (name == GL_DEPTH_STENCIL_ATTACHMENT)
        return &f->both;
    gl_error(gl, GL_INVALID_ENUM, "invalid attachment");
    return NULL;
}

/**
 * Put something, or nothing, into a place of a framebuffer.
 * @param gl (GL*)
 * @param target (u32)
 * @param name (u32)
 * @param what (GLAttachment)
 * @return (void)
 */
static void attach(GL* gl, u32 target, u32 name, GLAttachment what) {
    GLFramebuffer* f;
    if (!target_fbo(gl, target, &f))
        return;
    if (!f) {
        gl_error(gl, GL_INVALID_OPERATION, "no framebuffer bound");
        return;
    }
    GLAttachment* at = slot(gl, f, name);
    if (!at)
        return;
    const bool twice    = gl->webgl2 && at == &f->both;
    GLAttachment* to[2] = {twice ? &f->depth : at, twice ? &f->stencil : NULL};
    for (int i = 0; i < 2 && to[i]; i++) {
        if (what.t)
            what.t->h.uses++;
        if (what.r)
            what.r->h.uses++;
        detach(to[i]);
        *to[i] = what;
    }
    gl->dirty_target = gl->dirty_raster = true;
}

WEB_OP(WebGLRenderingContextBase, framebufferRenderbuffer) {
    GL_BEGIN(JS_UNDEFINED);
    GLRenderbuffer* r = w->a[3].p;
    if (!gl_owns(gl, r))
        return JS_UNDEFINED;
    if (U(2) != GL_RENDERBUFFER)
        gl_error(gl, GL_INVALID_ENUM, "invalid renderbuffer target");
    else if (r && !r->h.bound)
        gl_error(gl, GL_INVALID_OPERATION, "the renderbuffer was never bound");
    else
        attach(gl, U(0), U(1), (GLAttachment){.r = r});
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, framebufferTexture2D) {
    GL_BEGIN(JS_UNDEFINED);
    GLTexture* t    = w->a[3].p;
    const u32 kind  = U(2);
    const i32 level = I(4);
    const bool side =
        kind >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && kind <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    if (!gl_owns(gl, t))
        return JS_UNDEFINED;
    if (kind != GL_TEXTURE_2D && !side) {
        gl_error(gl, GL_INVALID_ENUM, "invalid texture target");
        return JS_UNDEFINED;
    }
    if (t && t->target != (side ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D)) {
        gl_error(gl, GL_INVALID_OPERATION, "the texture has another target");
        return JS_UNDEFINED;
    }
    if (t && (level < 0 || level >= GL_LEVELS - 1 || (level && !gl->webgl2))) {
        gl_error(gl, GL_INVALID_VALUE, "level out of range");
        return JS_UNDEFINED;
    }
    attach(gl, U(0), U(1),
           t ? (GLAttachment){.t         = t,
                              .level     = level,
                              .layer     = side ? (i32)(kind - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0,
                              .textarget = kind}
             : (GLAttachment){0});
    return JS_UNDEFINED;
}

WEB_OP(WebGL2RenderingContextBase, framebufferTextureLayer) {
    GL_BEGIN(JS_UNDEFINED);
    GLTexture* t = w->a[2].p;
    if (!gl_owns(gl, t))
        return JS_UNDEFINED;
    if (t && t->shape != GLSL_3D && t->shape != GLSL_2D_ARRAY) {
        gl_error(gl, GL_INVALID_OPERATION, "the texture has no layers");
        return JS_UNDEFINED;
    }
    const i32 side = t && t->shape == GLSL_3D ? GL_SIDE_3D_MAX : GL_SIDE_MAX;
    if (t && (I(3) < 0 || I(4) < 0 || I(3) >= GL_LEVELS || side >> I(3) == 0 ||
              I(4) >= GL_SIDE_3D_MAX)) {
        gl_error(gl, GL_INVALID_VALUE, "level or layer out of range");
        return JS_UNDEFINED;
    }
    attach(gl, U(0), U(1),
           t ? (GLAttachment){.t = t, .level = I(3), .layer = I(4)} : (GLAttachment){0});
    return JS_UNDEFINED;
}

/**
 * Return what an attachment is; .f NULL: nothing that can be drawn into.
 * @param a (const GLAttachment*)
 * @return (GLView)
 */
static GLView view(const GLAttachment* a) {
    GLView v = {.samples = 1};
    if (a->r) {
        v = (GLView){.id      = a->r->h.id,
                     .w       = a->r->w,
                     .h       = a->r->hh,
                     .samples = MAX(a->r->samples, 1),
                     .f       = a->r->f};
    } else if (a->t) {
        const GLLevel* l = gl_level(a->t, a->level, a->layer);
        const i32 depth  = a->t->shape == GLSL_CUBE ? 6 : l->d;
        v                = (GLView){.id      = a->t->h.id,
                                    .level   = (u32)a->level,
                                    .z       = (u32)a->layer,
                                    .w       = l->w,
                                    .h       = l->h,
                                    .samples = 1,
                                    .f       = a->layer < depth ? l->f : NULL,
                                    .t       = a->t};
    }
    if (!v.w || !v.h)
        v.f = NULL;
    return v;
}

/**
 * Tell whether a format can be a colour of a framebuffer in this context.
 * @param gl (const GL*)
 * @param f (const GLFormat*)
 * @return (bool)
 */
static bool color_format(const GL* gl, const GLFormat* f) {
    if (!f || !(f->flags & GLF_RENDER) || f->bits[4] || f->bits[5])
        return false;
    if (!(f->flags & GLF_FLOAT))
        return !(f->flags & GLF_SRGB) || f->look != GLL_RGB;
    const bool half = f->type == GL_HALF_FLOAT || f->type == GL_HALF_FLOAT_OES;
    if (gl->webgl2)
        return gl_has(gl, GLX_COLOR_FLOAT) || (half && gl_has(gl, GLX_COLOR_HALF));
    return half ? gl_has(gl, GLX_COLOR_HALF) || gl_has(gl, GLX_TEXTURE_HALF)
                : gl_has(gl, GLX_COLOR_FLOAT_1) || gl_has(gl, GLX_TEXTURE_FLOAT);
}

/**
 * Tell whether an attachment is there at all.
 * @param a (const GLAttachment*)
 * @return (bool)
 */
static bool there(const GLAttachment* a) { return a->t || a->r; }

/**
 * Return the attachments of depth and stencil.
 * @param f (const GLFramebuffer*)
 * @param d (const GLAttachment**)
 * @param s (const GLAttachment**)
 * @return (void)
 */
static void depth_and_stencil(const GLFramebuffer* f, const GLAttachment** d,
                              const GLAttachment** s) {
    *d = there(&f->depth) ? &f->depth : &f->both;
    *s = there(&f->stencil) ? &f->stencil : &f->both;
}

/**
 * Tell whether an attached texture that is a cube has all its faces.
 * @param a (const GLAttachment*)
 * @return (bool)
 */
static bool whole_cube(const GLAttachment* a) {
    const GLLevel* one = gl_level(a->t, a->level, 0);
    for (i32 i = 1; a->t->shape == GLSL_CUBE && i < 6; i++) {
        const GLLevel* l = gl_level(a->t, a->level, i);
        if (l->f != one->f || l->w != one->w || l->h != one->h)
            return false;
    }
    return true;
}

/**
 * Tell whether the i-th colour, the depth or, last, the stencil of a framebuffer can be what is
 * there.
 * @param gl (const GL*)
 * @param f (const GLFramebuffer*)
 * @param a (const GLAttachment*)
 * @param v (const GLView*)
 * @param i (int)
 * @return (bool)
 */
static bool fits_place(const GL* gl, const GLFramebuffer* f, const GLAttachment* a, const GLView* v,
                       int i) {
    const GLTexture* t = a->t;
    if (i < GL_COLORS ? !color_format(gl, v->f) : !v->f || !v->f->bits[i == GL_COLORS ? 4 : 5])
        return false;
    if (a == &f->both && !(v->f->bits[4] && v->f->bits[5]))
        return false;
    if (!gl->webgl2 && ((a == &f->depth && v->f->bits[5]) || (a == &f->stencil && v->f->bits[4])))
        return false;
    if (!t)
        return true;
    const bool chosen = !gl->webgl2 || t->immutable ||
                        (a->level >= t->base && a->level <= t->top &&
                         (a->level == t->base || gl_levels_whole(t, a->level)));
    return chosen && whole_cube(a) && gl_level_stored(t, a->level, a->layer);
}

/**
 * Tell whether the chip can draw into a framebuffer: no part of a texture twice, and depth and
 * stencil in one texture.
 * @param f (const GLFramebuffer*)
 * @param d (const GLAttachment*)
 * @param s (const GLAttachment*)
 * @return (bool)
 */
static bool chip_can(const GLFramebuffer* f, const GLAttachment* d, const GLAttachment* s) {
    for (int i = 0; i < GL_COLORS; i++)
        for (int k = 0; k < i; k++) {
            const GLAttachment *a = &f->color[i], *b = &f->color[k];
            if (there(a) && a->t == b->t && a->r == b->r && a->level == b->level &&
                a->layer == b->layer)
                return false;
        }
    const GLView a = view(d), b = view(s);
    return !there(d) || !there(s) || (a.id == b.id && a.level == b.level && a.z == b.z);
}

/**
 * Return the status of a framebuffer as checkFramebufferStatus() gives it.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @return (u32)
 */
u32 gl_fbo_status(GL* gl, GLFramebuffer* f) {
    if (!f)
        return GL_FRAMEBUFFER_COMPLETE;
    const GLAttachment *d, *s;
    i32 aw = 0, ah = 0, samples = 0;
    int n = 0;
    if (!gl->webgl2 && there(&f->depth) + there(&f->stencil) + there(&f->both) > 1)
        return GL_FRAMEBUFFER_UNSUPPORTED;
    depth_and_stencil(f, &d, &s);
    for (int i = 0; i < GL_COLORS + 2; i++) {
        const GLAttachment* a = i < GL_COLORS ? &f->color[i] : i == GL_COLORS ? d : s;
        if (!there(a))
            continue;
        const GLView v = view(a);
        if (!fits_place(gl, f, a, &v, i))
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (n && (v.w != aw || v.h != ah))
            return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;
        if (n && v.samples != samples)
            return GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE;
        aw      = v.w;
        ah      = v.h;
        samples = v.samples;
        n++;
    }
    if (!n)
        return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    return chip_can(f, d, s) ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_UNSUPPORTED;
}

WEB_OP(WebGLRenderingContextBase, checkFramebufferStatus) {
    GL_BEGIN(js_number(GL_FRAMEBUFFER_UNSUPPORTED));
    GLFramebuffer* f;
    return js_number(target_fbo(gl, U(0), &f) ? gl_fbo_status(gl, f) : 0);
}

/**
 * Report a framebuffer that cannot be used.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @return (bool)
 */
bool gl_fbo_check(GL* gl, GLFramebuffer* f) {
    if (gl_fbo_status(gl, f) == GL_FRAMEBUFFER_COMPLETE)
        return true;
    gl_error(gl, GL_INVALID_FRAMEBUFFER_OPERATION, "the framebuffer is not complete");
    return false;
}

/**
 * Return the i-th colour that is drawn into, NULL for the drawing buffer.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @param i (int)
 * @return (GLView)
 */
GLView gl_view_color(GL* gl, GLFramebuffer* f, int i) {
    if (f)
        return view(&f->color[i]);
    return i ? (GLView){0}
             : (GLView){.id      = gl->fb_samples ? gl->fb_samples : gl->fb_color,
                        .w       = gl->c.w,
                        .h       = gl->c.h,
                        .samples = gl->samples,
                        .f       = gl->alpha ? &gl_format_drawing : &gl_format_drawing_rgb};
}

/**
 * Return one of depth and stencil of the drawing buffer; what script did not ask for is not
 * there, though the texture has it.
 * @param gl (const GL*)
 * @param wanted (bool)
 * @return (GLView)
 */
static GLView own_depth(const GL* gl, bool wanted) {
    return !wanted ? (GLView){0}
                   : (GLView){.id      = gl->fb_depth,
                              .w       = gl->c.w,
                              .h       = gl->c.h,
                              .samples = gl->samples,
                              .f       = &gl_format_drawing_depth};
}

/**
 * Return the depth that is drawn into.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @return (GLView)
 */
GLView gl_view_depth(GL* gl, GLFramebuffer* f) {
    const GLAttachment *d, *s;
    if (!f)
        return own_depth(gl, gl->depth);
    depth_and_stencil(f, &d, &s);
    const GLView v = view(d);
    return v.f && v.f->bits[4] ? v : (GLView){0};
}

/**
 * Return the stencil that is drawn into.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @return (GLView)
 */
GLView gl_view_stencil(GL* gl, GLFramebuffer* f) {
    const GLAttachment *d, *s;
    if (!f)
        return own_depth(gl, gl->stencil);
    depth_and_stencil(f, &d, &s);
    const GLView v = view(s);
    return v.f && v.f->bits[5] ? v : (GLView){0};
}

/**
 * Return the size of a framebuffer that is complete.
 * @param gl (GL*)
 * @param f (GLFramebuffer*)
 * @param fw (i32*)
 * @param fh (i32*)
 * @return (void)
 */
void gl_fbo_size(GL* gl, GLFramebuffer* f, i32* fw, i32* fh) {
    GLView v = {0};
    for (int i = 0; i < GL_COLORS && !v.f; i++)
        v = gl_view_color(gl, f, i);
    if (!v.f)
        v = gl_view_depth(gl, f);
    if (!v.f)
        v = gl_view_stencil(gl, f);
    *fw = v.w;
    *fh = v.h;
}

/**
 * Return the colour that is read.
 * @param gl (GL*)
 * @return (GLView)
 */
GLView gl_view_read(GL* gl) {
    if (gl->read_fb) {
        const u32 i = gl->read_fb->read - GL_COLOR_ATTACHMENT0;
        return i < GL_COLORS ? view(&gl->read_fb->color[i]) : (GLView){0};
    }
    if (gl->fb_read == GL_NONE)
        return (GLView){0};
    gl_clear_fresh(gl);
    gl_resolve(gl);
    GLView v  = gl_view_color(gl, NULL, 0);
    v.id      = gl->fb_color;
    v.samples = 1;
    return v;
}

/**
 * Tell whether a texture that the program reads is one that is drawn into.
 * @param gl (GL*)
 * @return (bool)
 */
bool gl_fbo_reads_itself(GL* gl) {
    const GLFramebuffer* f = gl->draw_fb;
    const GLProgram* p     = gl->program;
    if (!f || !p)
        return false;
    for (int stage = 0; stage < 2; stage++)
        for (i32 i = 0; i < p->p->nsamplers[stage]; i++) {
            const GLUnit* u     = &gl->unit[p->units[stage][i]];
            const GLTexture* t  = u->t[p->p->samplers[stage][i].shape];
            const GLSampling* s = t ? u->s ? &u->s->s : &t->s : NULL;
            if (!t || gl_texture_complete(gl, u->t[p->p->samplers[stage][i].shape], s) == 1)
                continue;
            const i32 base  = t->immutable ? MIN(t->base, t->immutable_levels - 1) : t->base;
            const bool mips = s && s->min != GL_NEAREST && s->min != GL_LINEAR;
            for (int k = 0; k < GL_COLORS + 3; k++) {
                const GLAttachment* a = k < GL_COLORS        ? &f->color[k]
                                        : k == GL_COLORS     ? &f->depth
                                        : k == GL_COLORS + 1 ? &f->stencil
                                                             : &f->both;
                const bool level =
                    a->level == base || (mips && a->level > base && a->level <= t->top);
                if (a->t == t && level)
                    return true;
            }
        }
    return false;
}

/**
 * Answer about what kind of numbers an attachment holds; undefined: that is not what was asked.
 * @param gl (GL*)
 * @param v (const GLView*)
 * @param name (u32)
 * @param what (u32)
 * @return (JSValue)
 */
static JSValue view_property(GL* gl, const GLView* v, u32 name, u32 what) {
    const GLFormat* f = v->f;
    if (what == GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING)
        return js_number(f && f->flags & GLF_SRGB ? GL_SRGB : GL_LINEAR);
    if (what == GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE) {
        if (name == GL_DEPTH_STENCIL_ATTACHMENT) {
            gl_error(gl, GL_INVALID_OPERATION, "depth and stencil have two types");
            return JS_NULL;
        }
        if (!f)
            return js_number(GL_NONE);
        if (f->base != GL_BASE_FLOAT || name == GL_STENCIL_ATTACHMENT)
            return js_number(f->base == GL_BASE_INT ? GL_INT : GL_UNSIGNED_INT);
        const bool floats = f->flags & GLF_FLOAT || f->internal == GL_DEPTH_COMPONENT32F ||
                            f->internal == GL_DEPTH32F_STENCIL8;
        return js_number(floats ? GL_FLOAT : GL_UNSIGNED_NORMALIZED);
    }
    if (gl->webgl2 && what >= GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE &&
        what <= GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE)
        return js_int(f ? f->bits[what - GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE] : 0);
    return JS_UNDEFINED;
}

/**
 * Answer about where in a texture an attachment is; undefined: that is not what was asked.
 * @param gl (const GL*)
 * @param a (const GLAttachment*)
 * @param what (u32)
 * @return (JSValue)
 */
static JSValue texture_property(const GL* gl, const GLAttachment* a, u32 what) {
    const bool cube = a->t->shape == GLSL_CUBE;
    if (what == GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL)
        return js_int(a->level);
    if (what == GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE)
        return js_number(cube ? a->textarget : 0);
    if (gl->webgl2 && what == GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LAYER)
        return js_int(cube ? 0 : a->layer);
    return JS_UNDEFINED;
}

/**
 * Give the answer to a question about an attachment, or an error when there is none.
 * @param gl (GL*)
 * @param v (const GLView*)
 * @param name (u32)
 * @param what (u32)
 * @return (JSValue)
 */
static JSValue answer(GL* gl, const GLView* v, u32 name, u32 what) {
    const bool more = gl->webgl2 || gl_has(gl, GLX_COLOR_HALF) || gl_has(gl, GLX_SRGB) ||
                      gl_has(gl, GLX_COLOR_FLOAT_1);
    const JSValue r = more ? view_property(gl, v, name, what) : JS_UNDEFINED;
    if (!js_is_undefined(r))
        return r;
    gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
    return JS_NULL;
}

/**
 * Answer about a part of the drawing buffer.
 * @param gl (GL*)
 * @param name (u32)
 * @param what (u32)
 * @return (JSValue)
 */
static JSValue own_property(GL* gl, u32 name, u32 what) {
    if (!gl->webgl2 || (name != GL_BACK && name != GL_DEPTH && name != GL_STENCIL)) {
        gl_error(gl, gl->webgl2 ? GL_INVALID_ENUM : GL_INVALID_OPERATION,
                 "no framebuffer bound, or an invalid attachment");
        return JS_NULL;
    }
    const GLView v = name == GL_BACK    ? gl_view_color(gl, NULL, 0)
                     : name == GL_DEPTH ? gl_view_depth(gl, NULL)
                                        : gl_view_stencil(gl, NULL);
    if (what == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE)
        return js_number(v.f ? GL_FRAMEBUFFER_DEFAULT : GL_NONE);
    if (!v.f) {
        gl_error(gl, GL_INVALID_OPERATION, "the drawing buffer has no such part");
        return JS_NULL;
    }
    return answer(gl, &v, name, what);
}

WEB_OP(WebGLRenderingContextBase, getFramebufferAttachmentParameter) {
    GL_BEGIN(JS_NULL);
    GLFramebuffer* f;
    const u32 name = U(1), what = U(2);
    if (!target_fbo(gl, U(0), &f))
        return JS_NULL;
    if (!f)
        return own_property(gl, name, what);
    const GLAttachment* a = slot(gl, f, name);
    if (!a)
        return JS_NULL;
    if (gl->webgl2 && a == &f->both) {
        if (f->depth.t != f->stencil.t || f->depth.r != f->stencil.r) {
            gl_error(gl, GL_INVALID_OPERATION, "depth and stencil are not the same");
            return JS_NULL;
        }
        a = &f->depth;
    }
    if (what == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE)
        return js_number(a->t ? GL_TEXTURE : a->r ? GL_RENDERBUFFER : GL_NONE);
    if (what == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME && (there(a) || gl->webgl2))
        return a->t ? a->t->h.o.self : web_obj_js(a->r);
    if (!there(a)) {
        gl_error(gl, gl->webgl2 ? GL_INVALID_OPERATION : GL_INVALID_ENUM, "nothing attached");
        return JS_NULL;
    }
    const JSValue place = a->t ? texture_property(gl, a, what) : JS_UNDEFINED;
    if (!js_is_undefined(place))
        return place;
    const GLView v = view(a);
    return answer(gl, &v, name, what);
}

/**
 * Choose which colours are drawn into.
 * @param gl (GL*)
 * @param v (const WVal*)
 * @return (void)
 */
void gl_draw_buffers(GL* gl, const WVal* v) {
    const u32 n = v->seq.n;
    if (n > GL_COLORS) {
        gl_error(gl, GL_INVALID_VALUE, "too many buffers");
        return;
    }
    if (!gl->draw_fb && n != 1) {
        gl_error(gl, GL_INVALID_OPERATION, "the drawing buffer is one");
        return;
    }
    for (u32 i = 0; i < n; i++) {
        const u32 b = v->seq.v[i].u;
        if (b == GL_NONE || b == (gl->draw_fb ? GL_COLOR_ATTACHMENT0 + i : GL_BACK))
            continue;
        const bool known = b == GL_BACK || b - GL_COLOR_ATTACHMENT0 < 32;
        gl_error(gl, known ? GL_INVALID_OPERATION : GL_INVALID_ENUM, "invalid buffer");
        return;
    }
    if (gl->draw_fb)
        for (u32 i = 0; i < GL_COLORS; i++)
            gl->draw_fb->draw[i] = i < n ? v->seq.v[i].u : GL_NONE;
    else
        gl->fb_draw = v->seq.v[0].u;
    gl->dirty_raster = gl->dirty_target = true;
}

WEB_OP(WebGL2RenderingContextBase, drawBuffers) {
    GL_BEGIN(JS_UNDEFINED);
    gl_draw_buffers(gl, &w->a[0]);
    return JS_UNDEFINED;
}

WEB_OP(WebGL2RenderingContextBase, readBuffer) {
    GL_BEGIN(JS_UNDEFINED);
    const u32 b = U(0);
    if (b != GL_NONE && b != GL_BACK && b - GL_COLOR_ATTACHMENT0 >= 32) {
        gl_error(gl, GL_INVALID_ENUM, "invalid buffer");
        return JS_UNDEFINED;
    }
    if (b != GL_NONE && (gl->read_fb ? b - GL_COLOR_ATTACHMENT0 >= GL_COLORS : b != GL_BACK)) {
        gl_error(gl, GL_INVALID_OPERATION, "the framebuffer has no such buffer");
        return JS_UNDEFINED;
    }
    if (gl->read_fb)
        gl->read_fb->read = b;
    else
        gl->fb_read = b;
    return JS_UNDEFINED;
}

/**
 * Check the names of what has not to be kept; nothing else is done with them.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue invalidate(WCall* w) {
    GL_BEGIN(JS_UNDEFINED);
    GLFramebuffer* f;
    if (!target_fbo(gl, U(0), &f))
        return JS_UNDEFINED;
    for (u32 i = 0; i < w->a[1].seq.n; i++) {
        const u32 a = w->a[1].seq.v[i].u;
        if (f && a - GL_COLOR_ATTACHMENT0 >= GL_COLORS && a - GL_COLOR_ATTACHMENT0 < 32) {
            gl_error(gl, GL_INVALID_OPERATION, "there are not so many colors");
            break;
        }
        if (f ? !slot(gl, f, a) : a != GL_COLOR && a != GL_DEPTH && a != GL_STENCIL) {
            if (!f)
                gl_error(gl, GL_INVALID_ENUM, "invalid attachment");
            break;
        }
    }
    return JS_UNDEFINED;
}

WEB_OP(WebGL2RenderingContextBase, invalidateFramebuffer) { return invalidate(w); }

WEB_OP(WebGL2RenderingContextBase, invalidateSubFramebuffer) {
    GL_BEGIN(JS_UNDEFINED);
    if (I(4) >= 0 && I(5) >= 0)
        return invalidate(w);
    gl_error(gl, GL_INVALID_VALUE, "size is negative");
    return JS_UNDEFINED;
}

typedef struct Reading {
    i32 x, y, w, h;
    u32 format, type;
    size_t start, row, need;
} Reading;

/**
 * Tell whether pixels can be asked for in a format and type at all.
 * @param format (u32)
 * @param type (u32)
 * @return (bool)
 */
static bool for_reading(u32 format, u32 type) {
    return format != GL_DEPTH_COMPONENT && format != GL_DEPTH_STENCIL && format != GL_LUMINANCE &&
           format != GL_LUMINANCE_ALPHA && type != GL_UNSIGNED_INT_24_8 &&
           type != GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
}

/**
 * Tell whether a framebuffer gives its pixels like that: always as RGBA with the type of its
 * group, and in the format's own way.
 * @param f (const GLFormat*)
 * @param format (u32)
 * @param type (u32)
 * @return (bool)
 */
static bool readable_as(const GLFormat* f, u32 format, u32 type) {
    u8 from[16]       = {0}, to[32];
    const bool floats = f->flags & GLF_FLOAT;
    const u32 main    = f->base == GL_BASE_INT    ? GL_INT
                        : f->base == GL_BASE_UINT ? GL_UNSIGNED_INT
                        : floats                  ? GL_FLOAT
                                                  : GL_UNSIGNED_BYTE;
    const bool half   = floats && (type == GL_HALF_FLOAT || type == GL_HALF_FLOAT_OES);
    const bool usual =
        format == (f->base == GL_BASE_FLOAT ? GL_RGBA : GL_RGBA_INTEGER) && (type == main || half);
    const bool own = format == f->format && type == f->type;
    return (usual || own) && gl_pack_row(f, format, type, from, to, 1);
}

/**
 * Work out where the rows go; false, with an error, when something about it is wrong.
 * @param gl (GL*)
 * @param r (Reading*)
 * @param v (const GLView*)
 * @return (bool)
 */
static bool plan(GL* gl, Reading* r, const GLView* v) {
    const size_t pixel = (size_t)gl_pixel_bytes(r->format, r->type);
    if (r->w < 0 || r->h < 0) {
        gl_error(gl, GL_INVALID_VALUE, "size is negative");
        return false;
    }
    if (!pixel || !for_reading(r->format, r->type)) {
        gl_error(gl, GL_INVALID_ENUM, "invalid format or type");
        return false;
    }
    if (!v->f) {
        gl_error(gl, GL_INVALID_OPERATION, "nothing to read from");
        return false;
    }
    if (!readable_as(v->f, r->format, r->type)) {
        gl_error(gl, GL_INVALID_OPERATION, "the framebuffer cannot be read like that");
        return false;
    }
    const GLUnpack* k  = &gl->pack;
    const size_t wide  = (size_t)(k->row_length ? k->row_length : r->w);
    const size_t align = (size_t)k->alignment;
    r->row             = (wide * pixel + align - 1) / align * align;
    r->start           = (size_t)k->skip_pixels * pixel + (size_t)k->skip_rows * r->row;
    r->need = !r->w || !r->h ? 0 : r->start + (size_t)(r->h - 1) * r->row + (size_t)r->w * pixel;
    const f64 rows = (f64)k->skip_rows + r->h;
    if ((size_t)k->skip_pixels + (size_t)r->w > wide ||
        (r->need && rows * (f64)r->row + (f64)(wide * pixel) > GL_SPAN_MAX)) {
        gl_error(gl, GL_INVALID_OPERATION, "the rows are too short, or too many");
        return false;
    }
    return true;
}

/**
 * Read what is inside of the framebuffer; the rest is left as it is.
 * @param gl (GL*)
 * @param r (const Reading*)
 * @param v (const GLView*)
 * @param out (u8*)
 * @return (bool)
 */
static bool read_part(GL* gl, const Reading* r, const GLView* v, u8* out) {
    const size_t pixel = (size_t)gl_pixel_bytes(r->format, r->type), chip = v->f->bytes;
    const i32 x0 = MAX(r->x, 0), y0 = MAX(r->y, 0);
    const i32 x1 = (i32)MIN((i64)r->x + r->w, v->w), y1 = (i32)MIN((i64)r->y + r->h, v->h);
    if (x0 >= x1 || y0 >= y1)
        return true;
    const size_t row = (size_t)(x1 - x0) * chip, all = row * (size_t)(y1 - y0);
    gpu_put(gl->share->gpu, GPU_TEXTURE_READ,
            &(GpuRegion){.id          = v->id,
                         .level       = v->level,
                         .x           = (u32)x0,
                         .y           = (u32)y0,
                         .z           = v->z,
                         .w           = (u32)(x1 - x0),
                         .h_          = (u32)(y1 - y0),
                         .d           = 1,
                         .row_bytes   = (u32)row,
                         .image_bytes = (u32)all},
            sizeof(GpuRegion), NULL, 0);
    const u8* got = gl_wait(gl, all);
    if (!got) {
        gl_check_lost();
        return false;
    }
    for (i32 y = y0; y < y1; y++)
        gl_pack_row(v->f, r->format, r->type, got + (size_t)(y - y0) * row,
                    out + r->start + (size_t)((i64)y - r->y) * r->row +
                        (size_t)((i64)x0 - r->x) * pixel,
                    x1 - x0);
    return true;
}

/**
 * Tell whether a read could tell one machine from another: pictures of the page that are large
 * enough to show how edges are drawn.
 * @param gl (const GL*)
 * @param r (const Reading*)
 * @return (bool)
 */
static bool telling(const GL* gl, const Reading* r) {
    return gl->c.o.w->mask && !gl->read_fb && r->format == GL_RGBA && r->type == GL_UNSIGNED_BYTE &&
           (i64)r->w * r->h >= MASKED_FROM;
}

/**
 * Give a part of the drawing buffer the noise that canvases have when script reads them.
 * @param gl (GL*)
 * @param r (const Reading*)
 * @param out (u8*)
 * @return (void)
 */
static void mask_pixels(GL* gl, const Reading* r, u8* out) {
    Surface* s = surface_new(r->w, r->h);
    if (!s)
        return;
    for (i32 y = 0; y < r->h; y++) {
        const u8* p = out + r->start + (size_t)y * r->row;
        for (i32 x = 0; x < r->w; x++, p += 4)
            s->px[(size_t)y * (size_t)s->stride + (size_t)x] =
                0xFF000000u | (u32)p[0] << 16 | (u32)p[1] << 8 | p[2];
    }
    s->inked     = true;
    Surface* own = surface_masked(gl->c.o.w, s, 0, 0, r->w, r->h);
    for (i32 y = 0; own && y < r->h; y++) {
        u8* p = out + r->start + (size_t)y * r->row;
        for (i32 x = 0; x < r->w; x++, p += 4) {
            const u32 v = own->px[(size_t)y * (size_t)own->stride + (size_t)x];
            p[0]        = (u8)(v >> 16);
            p[1]        = (u8)(v >> 8);
            p[2]        = (u8)v;
        }
    }
    surface_free(own);
    surface_free(s);
}

/**
 * Tell whether an array has the type that readPixels() is asked for.
 * @param type (u32)
 * @param kind (JSArrayType)
 * @return (bool)
 */
static bool array_fits(u32 type, JSArrayType kind) {
    switch (type) {
    case GL_UNSIGNED_BYTE:
        return kind == JS_U8 || kind == JS_U8C;
    case GL_BYTE:
        return kind == JS_I8;
    case GL_SHORT:
        return kind == JS_I16;
    case GL_INT:
        return kind == JS_I32;
    case GL_FLOAT:
        return kind == JS_F32;
    case GL_UNSIGNED_INT:
    case GL_UNSIGNED_INT_2_10_10_10_REV:
    case GL_UNSIGNED_INT_10F_11F_11F_REV:
        return kind == JS_U32;
    default:
        return kind == JS_U16;
    }
}

/**
 * Do readPixels() into a buffer.
 * @param gl (GL*)
 * @param r (const Reading*)
 * @param v (const GLView*)
 * @param at (i64)
 * @return (void)
 */
static void read_to_buffer(GL* gl, const Reading* r, const GLView* v, i64 at) {
    GLBuffer* b = gl->b_pack;
    if (at < 0) {
        gl_error(gl, GL_INVALID_VALUE, "the offset is negative");
        return;
    }
    if (at % gl_type_bytes(r->type) || at > b->size || r->need > (size_t)(b->size - at)) {
        gl_error(gl, GL_INVALID_OPERATION, "the buffer is too small");
        return;
    }
    if (!gl_buffer_apart(gl, b) || !r->need)
        return;
    gpu_put(gl->share->gpu, GPU_BUFFER_READ,
            &(GpuBuffer){.from = b->h.id, .from_at = (u64)at, .size = r->need}, sizeof(GpuBuffer),
            NULL, 0);
    const u8* was = gl_wait(gl, r->need);
    if (!was) {
        gl_check_lost();
        return;
    }
    u8* out = xmalloc(r->need);
    memcpy(out, was, r->need);
    if (read_part(gl, r, v, out)) {
        if (telling(gl, r))
            mask_pixels(gl, r, out);
        gpu_put(gl->share->gpu, GPU_BUFFER_PUT, &(GpuBuffer){.id = b->h.id, .at = (u64)at},
                sizeof(GpuBuffer), out, r->need);
    }
    free(out);
}

/**
 * Do readPixels(). offset: into the array, in elements; buffer: into the one that is bound.
 * @param w (WCall*)
 * @param buffer (bool)
 * @param offset (u64)
 * @return (JSValue)
 */
static JSValue read_pixels(WCall* w, bool buffer, u64 offset) {
    GL_BEGIN(JS_UNDEFINED);
    Reading r = {.x = I(0), .y = I(1), .w = I(2), .h = I(3), .format = U(4), .type = U(5)};
    u8* p     = NULL;
    size_t n  = 0;
    JSArrayType kind;
    if (!gl_fbo_check(gl, gl->read_fb))
        return JS_UNDEFINED;
    if (!!gl->b_pack != buffer) {
        gl_error(gl, GL_INVALID_OPERATION, "a buffer for packing is bound, or it is not");
        return JS_UNDEFINED;
    }
    if (!buffer && (js_is_null(w->a[6].v) || !gl_bytes(w->a[6].v, &p, &n, &kind))) {
        gl_error(gl, GL_INVALID_VALUE, "no array");
        return JS_UNDEFINED;
    }
    gl_use(gl);
    const GLView v = gl_view_read(gl);
    if (!plan(gl, &r, &v))
        return JS_UNDEFINED;
    if (v.samples > 1) {
        gl_error(gl, GL_INVALID_OPERATION, "several samples cannot be read");
        return JS_UNDEFINED;
    }
    if (buffer) {
        read_to_buffer(gl, &r, &v, w->a[6].l);
        return JS_UNDEFINED;
    }
    const size_t skip = MIN(offset, n) * gl_element_bytes(kind);
    if (offset > n || skip > n) {
        gl_error(gl, GL_INVALID_VALUE, "dstOffset is too large");
        return JS_UNDEFINED;
    }
    if (!array_fits(r.type, kind) || r.need > n - skip) {
        gl_error(gl, GL_INVALID_OPERATION, "the array has another type or is too small");
        return JS_UNDEFINED;
    }
    if (r.need && read_part(gl, &r, &v, p + skip) && telling(gl, &r))
        mask_pixels(gl, &r, p + skip);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextOverloads, readPixels) { return read_pixels(w, false, 0); }

WEB_OP(WebGL2RenderingContextOverloads, readPixels) {
    return read_pixels(w, w->overload == 1, w->overload == 2 ? w->a[7].ul : 0);
}

/**
 * Copy one kind of buffer from one framebuffer to the other.
 * @param gl (GL*)
 * @param from (const GLView*)
 * @param to (const GLView*)
 * @param r (const i32[8])
 * @param smooth (bool)
 * @param mask (u8)
 * @return (void)
 */
static void blit(GL* gl, const GLView* from, const GLView* to, const i32 r[8], bool smooth,
                 u8 mask) {
    const bool resolve = from->samples > 1;
    GLView src         = *from;
    if (resolve) {
        src.id = gpu_new_id(gl->share->gpu);
        gpu_put(gl->share->gpu, GPU_TEXTURE_NEW,
                &(GpuTexture){.id         = src.id,
                              .format     = from->f->mtl,
                              .samples    = 1,
                              .levels     = 1,
                              .w          = (u32)from->w,
                              .h_         = (u32)from->h,
                              .d          = 1,
                              .renderable = true},
                sizeof(GpuTexture), NULL, 0);
        gpu_put(gl->share->gpu, GPU_RESOLVE,
                &(GpuCopy){.from = from->id, .to = src.id, .mask = mask}, sizeof(GpuCopy), NULL, 0);
    }
    u32 clip[4];
    gl_clip(gl, to->w, to->h, clip);
    const f64 kx = (f64)(r[2] - r[0]) / (r[6] - r[4]), ky = (f64)(r[3] - r[1]) / (r[7] - r[5]);
    f64 x0 = MIN(r[4], r[6]), x1 = MAX(r[4], r[6]), y0 = MIN(r[5], r[7]), y1 = MAX(r[5], r[7]);
    const f64 a = r[4] + (0 - r[0]) / kx, b = r[4] + (from->w - r[0]) / kx;
    const f64 c = r[5] + (0 - r[1]) / ky, d = r[5] + (from->h - r[1]) / ky;
    x0            = MAX(MAX(x0, MIN(a, b)), clip[0]);
    x1            = MIN(MIN(x1, MAX(a, b)), clip[0] + (f64)clip[2]);
    y0            = MAX(MAX(y0, MIN(c, d)), clip[1]);
    y1            = MIN(MIN(y1, MAX(c, d)), clip[1] + (f64)clip[3]);
    const i32 ix0 = (i32)ceil(x0 - 0.5), ix1 = (i32)ceil(x1 - 0.5), iy0 = (i32)ceil(y0 - 0.5),
              iy1 = (i32)ceil(y1 - 0.5);
    if (ix0 < ix1 && iy0 < iy1) {
        GpuCopy g = {.from       = src.id,
                     .from_level = resolve ? 0 : src.level,
                     .from_z     = resolve ? 0 : src.z,
                     .to         = to->id,
                     .to_level   = to->level,
                     .to_z       = to->z,
                     .rect   = {(f32)r[0], (f32)r[1], (f32)r[2], (f32)r[3], (f32)r[4], (f32)r[5],
                                (f32)r[6], (f32)r[7]},
                     .clip   = {(u32)ix0, (u32)iy0, (u32)(ix1 - ix0), (u32)(iy1 - iy0)},
                     .smooth = smooth,
                     .base   = mask == 32 ? GL_BASE_UINT : from->f->base,
                     .mask   = mask,
                     .look   = from->f->look == GLL_RGB && mask < 16};

        const bool alone = mask < 16 || !from->f->bits[4] || !from->f->bits[5];
        const bool same  = alone && kx == 1 && ky == 1 && from->f->mtl == to->f->mtl &&
                           from->f->look == to->f->look && to->samples == 1;
        if (same) {
            g.sx = r[0] + ix0 - r[4];
            g.sy = r[1] + iy0 - r[5];
            g.x  = ix0;
            g.y  = iy0;
            g.w  = (u32)(ix1 - ix0);
            g.h_ = (u32)(iy1 - iy0);
        }
        gpu_put(gl->share->gpu, same ? GPU_TEXTURE_COPY : GPU_TEXTURE_DRAW, &g, sizeof g, NULL, 0);
    }
    if (resolve) {
        gpu_put(gl->share->gpu, GPU_FREE, &(GpuFree){.id = src.id}, sizeof(GpuFree), NULL, 0);
        gpu_drop_id(gl->share->gpu, src.id);
    }
}

/**
 * Tell whether two formats are the same for script; the drawing buffer has another order.
 * @param a (const GLFormat*)
 * @param b (const GLFormat*)
 * @return (bool)
 */
static bool same_kind(const GLFormat* a, const GLFormat* b) {
    enum { RGBA8 = 70, BGRA8 = 80 };

    const bool eight = (a->mtl == RGBA8 || a->mtl == BGRA8) && (b->mtl == RGBA8 || b->mtl == BGRA8);
    return a->look == b->look && (eight || a->mtl == b->mtl);
}

/**
 * Check what blitFramebuffer() wants with colours; false, with an error, if it cannot be.
 * @param gl (GL*)
 * @param from (const GLView*)
 * @param to (const GLView*)
 * @param r (const i32[8])
 * @param smooth (bool)
 * @return (bool)
 */
static bool blit_fits(GL* gl, const GLView* from, const GLView* to, const i32 r[8], bool smooth) {
    const bool moved = memcmp(r, r + 4, 4 * sizeof *r) != 0;
    if (from->f->base != to->f->base || (smooth && from->f->base != GL_BASE_FLOAT) ||
        to->samples > 1 || (from->samples > 1 && (moved || !same_kind(from->f, to->f))) ||
        (from->t && from->id == to->id && from->level == to->level && from->z == to->z)) {
        gl_error(gl, GL_INVALID_OPERATION, "one framebuffer cannot be copied to the other");
        return false;
    }
    return true;
}

/**
 * Copy the colour that is read to all that are drawn into; false: it was an error.
 * @param gl (GL*)
 * @param r (const i32[8])
 * @param smooth (bool)
 * @return (bool)
 */
static bool blit_colors(GL* gl, const i32 r[8], bool smooth) {
    GLView from = gl_view_read(gl);
    for (int i = 0; i < GL_COLORS; i++) {
        GLView to      = gl_view_color(gl, gl->draw_fb, i);
        const u32 draw = gl->draw_fb ? gl->draw_fb->draw[i] : i ? GL_NONE : gl->fb_draw;
        if (!to.f || draw == GL_NONE)
            continue;
        if (!from.f) {
            gl_error(gl, GL_INVALID_OPERATION, "there is no color to read");
            return false;
        }
        if (!blit_fits(gl, &from, &to, r, smooth))
            return false;
        blit(gl, &from, &to, r, smooth, to.f->look == GLL_RGB ? 7 : 15);
    }
    return true;
}

/**
 * Tell whether the sides of a part are numbers of 32 bits.
 * @param w (const WCall*)
 * @param k (int)
 * @return (bool)
 */
static bool side_fits(const WCall* w, int k) {
    const i64 wide = (i64)I(k + 2) - I(k), high = (i64)I(k + 3) - I(k + 1);
    return llabs(wide) <= INT32_MAX && llabs(high) <= INT32_MAX;
}

/**
 * Copy depth and stencil, as far as they are wanted and there.
 * @param gl (GL*)
 * @param r (const i32[8])
 * @param mask (u32)
 * @return (void)
 */
static void blit_deep(GL* gl, const i32 r[8], u32 mask) {
    const u32 bits[2] = {GL_DEPTH_BUFFER_BIT, GL_STENCIL_BUFFER_BIT};
    for (int i = 0; i < 2; i++) {
        const GLView from = (i ? gl_view_stencil : gl_view_depth)(gl, gl->read_fb);
        const GLView to   = (i ? gl_view_stencil : gl_view_depth)(gl, gl->draw_fb);
        if (!(mask & bits[i]) || !to.f)
            continue;
        if (!from.f) {
            gl_error(gl, GL_INVALID_OPERATION, "there is no depth or stencil to read");
            break;
        }
        if (from.f->mtl != to.f->mtl || (from.id == to.id && from.level == to.level) ||
            to.samples > 1 || (from.samples > 1 && memcmp(r, r + 4, 4 * sizeof *r) != 0)) {
            gl_error(gl, GL_INVALID_OPERATION,
                     "depth and stencil need the same format, two places, and no other size when "
                     "there are samples");
            break;
        }
        blit(gl, &from, &to, r, false, i ? 32 : 16);
    }
}

WEB_OP(WebGL2RenderingContextBase, blitFramebuffer) {
    GL_BEGIN(JS_UNDEFINED);
    i32 r[8];
    const u32 mask = U(8), filter = U(9);
    for (int i = 0; i < 8; i++)
        r[i] = CLAMP(I(i), -(1 << 24), 1 << 24);
    if (mask & ~(u32)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
        gl_error(gl, GL_INVALID_VALUE, "invalid mask");
        return JS_UNDEFINED;
    }
    if (!side_fits(w, 0) || !side_fits(w, 4)) {
        gl_error(gl, GL_INVALID_VALUE, "the parts are too large");
        return JS_UNDEFINED;
    }
    if (filter != GL_NEAREST && filter != GL_LINEAR) {
        gl_error(gl, GL_INVALID_ENUM, "invalid filter");
        return JS_UNDEFINED;
    }
    const bool deep = mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    if (!gl_fbo_check(gl, gl->read_fb) || !gl_fbo_check(gl, gl->draw_fb))
        return JS_UNDEFINED;
    if ((deep && filter == GL_LINEAR) || (gl->read_fb == gl->draw_fb) ||
        (!gl->draw_fb && gl->samples > 1 && deep)) {
        gl_error(gl, GL_INVALID_OPERATION, "this copy is not possible");
        return JS_UNDEFINED;
    }
    if (r[0] == r[2] || r[1] == r[3] || r[4] == r[6] || r[5] == r[7] || !mask)
        return JS_UNDEFINED;
    gl_use(gl);
    gl_clear_fresh(gl);
    if (mask & GL_COLOR_BUFFER_BIT && !blit_colors(gl, r, filter == GL_LINEAR))
        return JS_UNDEFINED;
    if (deep)
        blit_deep(gl, r, mask);
    if (!gl->draw_fb)
        gl_touch(gl);
    return JS_UNDEFINED;
}
