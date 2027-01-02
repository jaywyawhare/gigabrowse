#include "webgl.h"

typedef struct Extension {
    WebObj o;
    GL* gl;
    int slot;
} Extension;

#define EXT ((Extension*)w->self)
#define U(k) (w->a[k].u)
#define I(k) (w->a[k].i)

/**
 * Tell whether an extension can still be used: one from before the context was lost cannot.
 * @param e (const Extension*)
 * @return (bool)
 */
static bool alive(const Extension* e) { return !e->gl->lost && e->gl->ext[e->slot] == e->o.self; }

/**
 * Mark the context of an extension.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void ext_trace(JSTracer* t, void* p) { gl_trace(t, ((Extension*)p)->gl); }

WEB_CLASS(ANGLE_instanced_arrays, .trace = ext_trace);
WEB_CLASS(OES_vertex_array_object, .trace = ext_trace);
WEB_CLASS(WEBGL_draw_buffers, .trace = ext_trace);
WEB_CLASS(WEBGL_lose_context, .trace = ext_trace);
WEB_CLASS(WEBGL_multi_draw, .trace = ext_trace);
WEB_EXPOSE(EXT_blend_minmax, EXT_color_buffer_float, EXT_color_buffer_half_float, EXT_float_blend,
           EXT_frag_depth, EXT_sRGB, EXT_shader_texture_lod, EXT_texture_filter_anisotropic,
           EXT_texture_compression_bptc, EXT_texture_compression_rgtc, OES_element_index_uint,
           OES_standard_derivatives, OES_texture_float, OES_texture_float_linear,
           OES_texture_half_float, OES_texture_half_float_linear, WEBGL_color_buffer_float,
           WEBGL_compressed_texture_s3tc, WEBGL_compressed_texture_s3tc_srgb,
           WEBGL_debug_renderer_info, WEBGL_depth_texture)

typedef struct ExtensionInfo {
    const char* name;
    u16 iface;
    u8 versions;
    u16 lacks;
} ExtensionInfo;

#define ROW(slot, name, versions) [slot] = {#name, WI_##name, versions, 0}
#define NEEDS(slot, name, versions, lacks) [slot] = {#name, WI_##name, versions, lacks}

static const ExtensionInfo extensions[GLX_COUNT] = {
    ROW(GLX_INSTANCED, ANGLE_instanced_arrays, 1),
    ROW(GLX_BLEND_MINMAX, EXT_blend_minmax, 1),
    NEEDS(GLX_COLOR_FLOAT, EXT_color_buffer_float, 2, GPU_NO_FLOAT_TARGETS),
    NEEDS(GLX_COLOR_HALF, EXT_color_buffer_half_float, 3, GPU_NO_HALF_TARGETS),
    NEEDS(GLX_FLOAT_BLEND, EXT_float_blend, 3, GPU_NO_FLOAT_BLEND),
    ROW(GLX_FRAG_DEPTH, EXT_frag_depth, 1),
    ROW(GLX_SRGB, EXT_sRGB, 1),
    ROW(GLX_TEXTURE_LOD, EXT_shader_texture_lod, 1),
    NEEDS(GLX_ANISOTROPIC, EXT_texture_filter_anisotropic, 3, GPU_NO_ANISOTROPY),
    NEEDS(GLX_BPTC, EXT_texture_compression_bptc, 3, GPU_NO_BPTC),
    NEEDS(GLX_RGTC, EXT_texture_compression_rgtc, 3, GPU_NO_RGTC),
    ROW(GLX_UINT_INDEX, OES_element_index_uint, 1),
    ROW(GLX_DERIVATIVES, OES_standard_derivatives, 1),
    ROW(GLX_TEXTURE_FLOAT, OES_texture_float, 1),
    NEEDS(GLX_FLOAT_LINEAR, OES_texture_float_linear, 3, GPU_NO_FLOAT_LINEAR),
    ROW(GLX_TEXTURE_HALF, OES_texture_half_float, 1),
    ROW(GLX_HALF_LINEAR, OES_texture_half_float_linear, 1),
    ROW(GLX_VERTEX_ARRAY, OES_vertex_array_object, 1),
    NEEDS(GLX_COLOR_FLOAT_1, WEBGL_color_buffer_float, 1, GPU_NO_FLOAT_TARGETS),
    NEEDS(GLX_S3TC, WEBGL_compressed_texture_s3tc, 3, GPU_NO_S3TC),
    NEEDS(GLX_S3TC_SRGB, WEBGL_compressed_texture_s3tc_srgb, 3, GPU_NO_S3TC_SRGB),
    ROW(GLX_RENDERER, WEBGL_debug_renderer_info, 3),
    ROW(GLX_DEPTH_TEXTURE, WEBGL_depth_texture, 1),
    ROW(GLX_DRAW_BUFFERS, WEBGL_draw_buffers, 1),
    ROW(GLX_LOSE, WEBGL_lose_context, 3),
    ROW(GLX_MULTI_DRAW, WEBGL_multi_draw, 3),
};

/**
 * Tell whether script has asked for an extension.
 * @param gl (const GL*)
 * @param ext (int)
 * @return (bool)
 */
bool gl_has(const GL* gl, int ext) { return gl->has[ext]; }

/**
 * Mark the extensions that script has.
 * @param t (JSTracer*)
 * @param gl (GL*)
 * @return (void)
 */
void gl_ext_trace(JSTracer* t, GL* gl) {
    for (int i = 0; i < GLX_COUNT; i++)
        if (gl->ext[i])
            js_trace(t, gl->ext[i]);
}

/**
 * Switch an extension on that another one brings along.
 * @param gl (GL*)
 * @param ext (int)
 * @return (void)
 */
static void bring(GL* gl, int ext) {
    if (!gl->has[ext])
        gl_extension(gl, str_c(extensions[ext].name));
}

/**
 * Tell whether a context has an extension to give: its version has it and the chip can do it.
 * @param gl (const GL*)
 * @param x (const ExtensionInfo*)
 * @return (bool)
 */
static bool offered(const GL* gl, const ExtensionInfo* x) {
    return x->name && x->versions & (gl->webgl2 ? 2 : 1) && !(x->lacks & gpu_lacks(gl->share->gpu));
}

/**
 * Return the object of an extension, or null.
 * @param gl (GL*)
 * @param name (Str)
 * @return (JSValue)
 */
JSValue gl_extension(GL* gl, Str name) {
    for (int i = 0; i < GLX_COUNT; i++) {
        const ExtensionInfo* x = &extensions[i];
        if (!offered(gl, x) || !str_ieq(name, str_c(x->name)))
            continue;
        if (gl->has[i])
            return gl->ext[i];
        Extension* e = web_obj_new(gl->c.o.w, x->iface, sizeof *e);
        e->gl        = gl;
        e->slot      = i;
        gl->ext[i]   = e->o.self;
        gl->has[i]   = true;
        if (i == GLX_TEXTURE_FLOAT)
            bring(gl, GLX_COLOR_FLOAT_1);
        if (i == GLX_TEXTURE_HALF)
            bring(gl, GLX_COLOR_HALF);
        if (i == GLX_MULTI_DRAW && !gl->webgl2)
            bring(gl, GLX_INSTANCED);
        if (i == GLX_COLOR_FLOAT_1 || i == GLX_COLOR_FLOAT)
            bring(gl, GLX_FLOAT_BLEND);
        gl->dirty_textures = gl->dirty_raster = true;
        return gl->ext[i];
    }
    return JS_NULL;
}

/**
 * Return the names of all extensions of a context.
 * @param gl (GL*)
 * @return (JSValue)
 */
JSValue gl_extension_names(GL* gl) {
    JSValue all[GLX_COUNT];
    u32 n = 0;
    for (int i = 0; i < GLX_COUNT; i++)
        if (offered(gl, &extensions[i]))
            all[n++] = web_str(gl->c.o.w, str_c(extensions[i].name));
    return js_array(gl->c.o.w->cx, all, n);
}

/**
 * Tell whether an extension that brings a compressed format is on.
 * @param gl (const GL*)
 * @param internal (u32)
 * @return (bool)
 */
bool gl_ext_format(const GL* gl, u32 internal) {
    static const struct {
        u32 from, to;
        int ext;
    } rows[] = {{0x83F0, 0x83F3, GLX_S3TC},
                {0x8C4C, 0x8C4F, GLX_S3TC_SRGB},
                {0x8DBB, 0x8DBE, GLX_RGTC},
                {0x8E8C, 0x8E8F, GLX_BPTC}};

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        if (internal >= rows[i].from && internal <= rows[i].to)
            return gl_has(gl, rows[i].ext);
    return false;
}

WEB_OP(ANGLE_instanced_arrays, drawArraysInstancedANGLE) {
    if (alive(EXT))
        gl_draw_arrays(EXT->gl, U(0), I(1), I(2), I(3));
    return JS_UNDEFINED;
}

WEB_OP(ANGLE_instanced_arrays, drawElementsInstancedANGLE) {
    if (alive(EXT))
        gl_draw_elements(EXT->gl, U(0), I(1), U(2), w->a[3].l, I(4));
    return JS_UNDEFINED;
}

WEB_OP(ANGLE_instanced_arrays, vertexAttribDivisorANGLE) {
    if (alive(EXT))
        gl_set_divisor(EXT->gl, U(0), U(1));
    return JS_UNDEFINED;
}

WEB_OP(OES_vertex_array_object, createVertexArrayOES) {
    const JSValue v = gl_vertex_array_new(EXT->gl, WI_WebGLVertexArrayObjectOES);
    if (!alive(EXT))
        ((GLVertexArray*)web_unwrap(v, WI_WebGLVertexArrayObjectOES))->h.deleted = true;
    return v;
}

WEB_OP(OES_vertex_array_object, deleteVertexArrayOES) {
    if (alive(EXT))
        gl_vertex_array_delete(EXT->gl, w->a[0].p);
    return JS_UNDEFINED;
}

WEB_OP(OES_vertex_array_object, isVertexArrayOES) {
    return js_bool(alive(EXT) && gl_vertex_array_is(EXT->gl, w->a[0].p));
}

WEB_OP(OES_vertex_array_object, bindVertexArrayOES) {
    if (alive(EXT))
        gl_vertex_array_bind(EXT->gl, w->a[0].p);
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_draw_buffers, drawBuffersWEBGL) {
    if (alive(EXT))
        gl_draw_buffers(EXT->gl, &w->a[0]);
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_lose_context, loseContext) {
    GL* gl = EXT->gl;
    if (gl->lost)
        gl->errors |= 1u << (GL_INVALID_OPERATION - GL_INVALID_ENUM);
    else
        gl_lose(gl, true);
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_lose_context, restoreContext) {
    GL* gl = EXT->gl;
    if (!gl->lost || !gl->lost_by_script || !gl->restorable)
        gl->errors |= 1u << (GL_INVALID_OPERATION - GL_INVALID_ENUM);
    else
        gl_restore_soon(gl);
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_multi_draw, multiDrawArraysWEBGL) {
    if (alive(EXT))
        gl_draw_multi(EXT->gl, &(GLMulti){.mode = U(0),
                                          .list = {&w->a[1], &w->a[3]},
                                          .from = {w->a[2].ul, w->a[4].ul},
                                          .n    = I(5)});
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_multi_draw, multiDrawElementsWEBGL) {
    if (alive(EXT))
        gl_draw_multi(EXT->gl, &(GLMulti){.mode = U(0),
                                          .type = U(3) ? U(3) : UINT32_MAX,
                                          .list = {&w->a[4], &w->a[1]},
                                          .from = {w->a[5].ul, w->a[2].ul},
                                          .n    = I(6)});
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_multi_draw, multiDrawArraysInstancedWEBGL) {
    if (alive(EXT))
        gl_draw_multi(EXT->gl, &(GLMulti){.mode = U(0),
                                          .list = {&w->a[1], &w->a[3], &w->a[5]},
                                          .from = {w->a[2].ul, w->a[4].ul, w->a[6].ul},
                                          .n    = I(7)});
    return JS_UNDEFINED;
}

WEB_OP(WEBGL_multi_draw, multiDrawElementsInstancedWEBGL) {
    if (alive(EXT))
        gl_draw_multi(EXT->gl, &(GLMulti){.mode = U(0),
                                          .type = U(3) ? U(3) : UINT32_MAX,
                                          .list = {&w->a[4], &w->a[1], &w->a[6]},
                                          .from = {w->a[5].ul, w->a[2].ul, w->a[7].ul},
                                          .n    = I(8)});
    return JS_UNDEFINED;
}
