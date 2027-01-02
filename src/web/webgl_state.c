#include "webgl.h"

#define U(k) (w->a[k].u)
#define I(k) (w->a[k].i)
#define D(k) (w->a[k].d)

/**
 * Return where a capability is kept, or NULL.
 * @param gl (GL*)
 * @param cap (u32)
 * @return (bool*)
 */
static bool* capability(GL* gl, u32 cap) {
    switch (cap) {
    case GL_BLEND:
        return &gl->on_blend;
    case GL_CULL_FACE:
        return &gl->on_cull;
    case GL_DEPTH_TEST:
        return &gl->on_depth;
    case GL_DITHER:
        return &gl->on_dither;
    case GL_POLYGON_OFFSET_FILL:
        return &gl->on_offset;
    case GL_SAMPLE_ALPHA_TO_COVERAGE:
        return &gl->on_alpha_coverage;
    case GL_SAMPLE_COVERAGE:
        return &gl->on_coverage;
    case GL_SCISSOR_TEST:
        return &gl->on_scissor;
    case GL_STENCIL_TEST:
        return &gl->on_stencil;
    case GL_RASTERIZER_DISCARD:
        return gl->webgl2 ? &gl->on_discard : NULL;
    default:
        return NULL;
    }
}

/**
 * Switch a capability.
 * @param w (WCall*)
 * @param on (bool)
 * @return (JSValue)
 */
static JSValue enable(WCall* w, bool on) {
    GL_BEGIN(JS_UNDEFINED);
    bool* at = capability(gl, U(0));
    if (!at)
        gl_error(gl, GL_INVALID_ENUM, "invalid capability");
    else
        *at = on;
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, enable) { return enable(w, true); }

WEB_OP(WebGLRenderingContextBase, disable) { return enable(w, false); }

WEB_OP(WebGLRenderingContextBase, isEnabled) {
    GL_BEGIN(JS_FALSE);
    const bool* at = capability(gl, U(0));
    if (!at)
        gl_error(gl, GL_INVALID_ENUM, "invalid capability");
    return js_bool(at && *at);
}

/**
 * Return a number between 0 and 1; NaN is 0.
 * @param d (f64)
 * @return (f32)
 */
static f32 unit(f64 d) { return d > 0 ? (f32)MIN(d, 1) : 0; }

WEB_OP(WebGLRenderingContextBase, clearColor) {
    GL_BEGIN(JS_UNDEFINED);
    for (int i = 0; i < 4; i++)
        gl->clear_color[i] = isnan(D(i)) ? 0 : (f32)D(i);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, clearDepth) {
    GL_BEGIN(JS_UNDEFINED);
    gl->clear_depth = unit(D(0));
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, clearStencil) {
    GL_BEGIN(JS_UNDEFINED);
    gl->clear_stencil = I(0);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, colorMask) {
    GL_BEGIN(JS_UNDEFINED);
    for (int i = 0; i < 4; i++)
        gl->color_mask[i] = w->a[i].b;
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, depthMask) {
    GL_BEGIN(JS_UNDEFINED);
    gl->depth_mask   = w->a[0].b;
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, depthFunc) {
    GL_BEGIN(JS_UNDEFINED);
    if (U(0) < GL_NEVER || U(0) > GL_ALWAYS)
        gl_error(gl, GL_INVALID_ENUM, "invalid function");
    else
        gl->depth_func = U(0);
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, depthRange) {
    GL_BEGIN(JS_UNDEFINED);
    if (D(0) > D(1)) {
        gl_error(gl, GL_INVALID_OPERATION, "zNear > zFar");
        return JS_UNDEFINED;
    }
    gl->range[0]     = unit(D(0));
    gl->range[1]     = unit(D(1));
    gl->dirty_raster = true;
    gl->sent_program = NULL;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, cullFace) {
    GL_BEGIN(JS_UNDEFINED);
    if (U(0) != GL_FRONT && U(0) != GL_BACK && U(0) != GL_FRONT_AND_BACK)
        gl_error(gl, GL_INVALID_ENUM, "invalid face");
    else
        gl->cull = U(0);
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, frontFace) {
    GL_BEGIN(JS_UNDEFINED);
    if (U(0) != GL_CW && U(0) != GL_CCW)
        gl_error(gl, GL_INVALID_ENUM, "invalid direction");
    else
        gl->front = U(0);
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, lineWidth) {
    GL_BEGIN(JS_UNDEFINED);
    if (!(D(0) > 0))
        gl_error(gl, GL_INVALID_VALUE, "width is not positive");
    else
        gl->line_width = (f32)D(0);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, polygonOffset) {
    GL_BEGIN(JS_UNDEFINED);
    gl->offset[0]    = (f32)D(0);
    gl->offset[1]    = (f32)D(1);
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, sampleCoverage) {
    GL_BEGIN(JS_UNDEFINED);
    gl->coverage        = unit(D(0));
    gl->coverage_invert = w->a[1].b;
    return JS_UNDEFINED;
}

/**
 * Set a rectangle.
 * @param w (WCall*)
 * @param gl (GL*)
 * @param to (i32[4])
 * @return (JSValue)
 */
static JSValue rectangle(WCall* w, GL* gl, i32 to[4]) {
    if (I(2) < 0 || I(3) < 0) {
        gl_error(gl, GL_INVALID_VALUE, "size is negative");
        return JS_UNDEFINED;
    }
    for (int i = 0; i < 4; i++)
        to[i] = I(i);
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, scissor) {
    GL_BEGIN(JS_UNDEFINED);
    return rectangle(w, gl, gl->scissor);
}

WEB_OP(WebGLRenderingContextBase, viewport) {
    GL_BEGIN(JS_UNDEFINED);
    rectangle(w, gl, gl->viewport);
    gl->viewport[2] = MIN(gl->viewport[2], GL_SIDE_MAX);
    gl->viewport[3] = MIN(gl->viewport[3], GL_SIDE_MAX);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, hint) {
    GL_BEGIN(JS_UNDEFINED);
    const bool derivative =
        U(0) == GL_FRAGMENT_SHADER_DERIVATIVE_HINT && (gl->webgl2 || gl_has(gl, GLX_DERIVATIVES));
    if ((U(0) != GL_GENERATE_MIPMAP_HINT && !derivative) ||
        (U(1) != GL_FASTEST && U(1) != GL_NICEST && U(1) != GL_DONT_CARE)) {
        gl_error(gl, GL_INVALID_ENUM, "invalid target or mode");
        return JS_UNDEFINED;
    }
    *(derivative ? &gl->hint_derivative : &gl->hint_mipmap) = U(1);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, blendColor) {
    GL_BEGIN(JS_UNDEFINED);
    const bool floats = gl->webgl2 || gl_has(gl, GLX_COLOR_HALF) || gl_has(gl, GLX_COLOR_FLOAT_1);
    for (int i = 0; i < 4; i++)
        gl->blend_color[i] = isnan(D(i)) ? 0 : floats ? (f32)D(i) : unit(D(i));
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

/**
 * Set how colours are put together.
 * @param gl (GL*)
 * @param rgb (u32)
 * @param alpha (u32)
 * @return (JSValue)
 */
static JSValue blend_equation(GL* gl, u32 rgb, u32 alpha) {
    const u32 both[2] = {rgb, alpha};
    for (int i = 0; i < 2; i++) {
        const u32 op = both[i];
        const bool most =
            (op == GL_MIN || op == GL_MAX) && (gl->webgl2 || gl_has(gl, GLX_BLEND_MINMAX));
        if (op != GL_FUNC_ADD && op != GL_FUNC_SUBTRACT && op != GL_FUNC_REVERSE_SUBTRACT &&
            !most) {
            gl_error(gl, GL_INVALID_ENUM, "invalid mode");
            return JS_UNDEFINED;
        }
    }
    gl->blend_op[0]  = rgb;
    gl->blend_op[1]  = alpha;
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, blendEquation) {
    GL_BEGIN(JS_UNDEFINED);
    return blend_equation(gl, U(0), U(0));
}

WEB_OP(WebGLRenderingContextBase, blendEquationSeparate) {
    GL_BEGIN(JS_UNDEFINED);
    return blend_equation(gl, U(0), U(1));
}

/**
 * Tell whether a factor is a constant colour, or a constant alpha.
 * @param f (u32)
 * @param alpha (bool)
 * @return (bool)
 */
static bool constant(u32 f, bool alpha) {
    return alpha ? f == GL_CONSTANT_ALPHA || f == GL_ONE_MINUS_CONSTANT_ALPHA
                 : f == GL_CONSTANT_COLOR || f == GL_ONE_MINUS_CONSTANT_COLOR;
}

/**
 * Set the factors of blending: source and target of rgb, then of alpha.
 * @param gl (GL*)
 * @param f (const u32[4])
 * @return (JSValue)
 */
static JSValue blend_func(GL* gl, const u32 f[4]) {
    static const u32 known[] = {GL_ZERO,
                                GL_ONE,
                                GL_SRC_COLOR,
                                GL_ONE_MINUS_SRC_COLOR,
                                GL_DST_COLOR,
                                GL_ONE_MINUS_DST_COLOR,
                                GL_SRC_ALPHA,
                                GL_ONE_MINUS_SRC_ALPHA,
                                GL_DST_ALPHA,
                                GL_ONE_MINUS_DST_ALPHA,
                                GL_CONSTANT_COLOR,
                                GL_ONE_MINUS_CONSTANT_COLOR,
                                GL_CONSTANT_ALPHA,
                                GL_ONE_MINUS_CONSTANT_ALPHA,
                                GL_SRC_ALPHA_SATURATE};
    for (int i = 0; i < 4; i++) {
        size_t k = 0;
        while (k < ARRAY_LEN(known) && known[k] != f[i])
            k++;
        if (k == ARRAY_LEN(known) || (i % 2 && f[i] == GL_SRC_ALPHA_SATURATE && !gl->webgl2)) {
            gl_error(gl, GL_INVALID_ENUM, "invalid factor");
            return JS_UNDEFINED;
        }
    }
    if ((constant(f[0], false) && constant(f[1], true)) ||
        (constant(f[0], true) && constant(f[1], false))) {
        gl_error(gl, GL_INVALID_OPERATION, "constant color and constant alpha cannot be mixed");
        return JS_UNDEFINED;
    }
    memcpy(gl->blend_f, f, sizeof gl->blend_f);
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, blendFunc) {
    GL_BEGIN(JS_UNDEFINED);
    return blend_func(gl, (const u32[]){U(0), U(1), U(0), U(1)});
}

WEB_OP(WebGLRenderingContextBase, blendFuncSeparate) {
    GL_BEGIN(JS_UNDEFINED);
    return blend_func(gl, (const u32[]){U(0), U(1), U(2), U(3)});
}

/**
 * Tell which faces a name means: bit 0 front, bit 1 back; 0, with an error, for none.
 * @param gl (GL*)
 * @param face (u32)
 * @return (int)
 */
static int faces(GL* gl, u32 face) {
    if (face == GL_FRONT_AND_BACK)
        return 3;
    if (face == GL_FRONT || face == GL_BACK)
        return face == GL_FRONT ? 1 : 2;
    gl_error(gl, GL_INVALID_ENUM, "invalid face");
    return 0;
}

/**
 * Set the test of a stencil.
 * @param gl (GL*)
 * @param which (int)
 * @param func (u32)
 * @param ref (i32)
 * @param mask (u32)
 * @return (JSValue)
 */
static JSValue stencil_func(GL* gl, int which, u32 func, i32 ref, u32 mask) {
    if (func < GL_NEVER || func > GL_ALWAYS) {
        gl_error(gl, GL_INVALID_ENUM, "invalid function");
        return JS_UNDEFINED;
    }
    for (int i = 0; i < 2; i++)
        if (which >> i & 1) {
            gl->st[i].func = func;
            gl->st[i].ref  = ref;
            gl->st[i].read = mask;
        }
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, stencilFunc) {
    GL_BEGIN(JS_UNDEFINED);
    return stencil_func(gl, 3, U(0), I(1), U(2));
}

WEB_OP(WebGLRenderingContextBase, stencilFuncSeparate) {
    GL_BEGIN(JS_UNDEFINED);
    const int which = faces(gl, U(0));
    return which ? stencil_func(gl, which, U(1), I(2), U(3)) : JS_UNDEFINED;
}

/**
 * Set which bits of a stencil are written.
 * @param gl (GL*)
 * @param which (int)
 * @param mask (u32)
 * @return (JSValue)
 */
static JSValue stencil_mask(GL* gl, int which, u32 mask) {
    for (int i = 0; i < 2; i++)
        if (which >> i & 1)
            gl->st[i].write = mask;
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, stencilMask) {
    GL_BEGIN(JS_UNDEFINED);
    return stencil_mask(gl, 3, U(0));
}

WEB_OP(WebGLRenderingContextBase, stencilMaskSeparate) {
    GL_BEGIN(JS_UNDEFINED);
    return stencil_mask(gl, faces(gl, U(0)), U(1));
}

/**
 * Set what is done with a stencil.
 * @param gl (GL*)
 * @param which (int)
 * @param op (const u32[3])
 * @return (JSValue)
 */
static JSValue stencil_op(GL* gl, int which, const u32 op[3]) {
    static const u32 known[] = {GL_KEEP, GL_ZERO,   GL_REPLACE,   GL_INCR,
                                GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
    for (int i = 0; i < 3; i++) {
        size_t k = 0;
        while (k < ARRAY_LEN(known) && known[k] != op[i])
            k++;
        if (k == ARRAY_LEN(known)) {
            gl_error(gl, GL_INVALID_ENUM, "invalid operation");
            return JS_UNDEFINED;
        }
    }
    for (int i = 0; i < 2; i++)
        if (which >> i & 1) {
            gl->st[i].fail  = op[0];
            gl->st[i].zfail = op[1];
            gl->st[i].pass  = op[2];
        }
    gl->dirty_raster = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, stencilOp) {
    GL_BEGIN(JS_UNDEFINED);
    return stencil_op(gl, 3, (const u32[]){U(0), U(1), U(2)});
}

WEB_OP(WebGLRenderingContextBase, stencilOpSeparate) {
    GL_BEGIN(JS_UNDEFINED);
    const int which = faces(gl, U(0));
    return which ? stencil_op(gl, which, (const u32[]){U(1), U(2), U(3)}) : JS_UNDEFINED;
}

/**
 * Return where a number of pixelStorei() is kept, or NULL.
 * @param gl (GL*)
 * @param name (u32)
 * @return (i32*)
 */
static i32* pixel_number(GL* gl, u32 name) {
    if (name == GL_UNPACK_ALIGNMENT)
        return &gl->unpack.alignment;
    if (name == GL_PACK_ALIGNMENT)
        return &gl->pack.alignment;
    if (gl->webgl2)
        switch (name) {
        case GL_UNPACK_ROW_LENGTH:
            return &gl->unpack.row_length;
        case GL_UNPACK_IMAGE_HEIGHT:
            return &gl->unpack.image_height;
        case GL_UNPACK_SKIP_PIXELS:
            return &gl->unpack.skip_pixels;
        case GL_UNPACK_SKIP_ROWS:
            return &gl->unpack.skip_rows;
        case GL_UNPACK_SKIP_IMAGES:
            return &gl->unpack.skip_images;
        case GL_PACK_ROW_LENGTH:
            return &gl->pack.row_length;
        case GL_PACK_SKIP_PIXELS:
            return &gl->pack.skip_pixels;
        case GL_PACK_SKIP_ROWS:
            return &gl->pack.skip_rows;
        default:
            break;
        }
    return NULL;
}

WEB_OP(WebGLRenderingContextBase, pixelStorei) {
    GL_BEGIN(JS_UNDEFINED);
    const u32 name  = U(0);
    const i32 v     = I(1);
    i32* at         = pixel_number(gl, name);
    const bool step = name == GL_UNPACK_ALIGNMENT || name == GL_PACK_ALIGNMENT;
    if (at) {
        if (v < 0 || (step && v != 1 && v != 2 && v != 4 && v != 8))
            gl_error(gl, GL_INVALID_VALUE, "invalid value");
        else
            *at = v;
    } else if (name == GL_UNPACK_FLIP_Y_WEBGL) {
        gl->unpack.flip = v != 0;
    } else if (name == GL_UNPACK_PREMULTIPLY_ALPHA_WEBGL) {
        gl->unpack.premultiply = v != 0;
    } else if (name == GL_UNPACK_COLORSPACE_CONVERSION_WEBGL) {
        if (v != GL_NONE && v != GL_BROWSER_DEFAULT_WEBGL)
            gl_error(gl, GL_INVALID_VALUE, "invalid value");
        else
            gl->unpack.colorspace = (u32)v;
    } else {
        gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
    }
    return JS_UNDEFINED;
}

/**
 * Return numbers as a Float32Array.
 * @param w (WCall*)
 * @param v (const f32*)
 * @param n (size_t)
 * @return (JSValue)
 */
static JSValue floats(WCall* w, const f32* v, size_t n) {
    return js_typed_array(w->cx, JS_F32, js_arraybuffer(w->cx, v, n * 4), 0, n);
}

/**
 * Return numbers as an Int32Array.
 * @param w (WCall*)
 * @param v (const i32*)
 * @param n (size_t)
 * @return (JSValue)
 */
static JSValue ints(WCall* w, const i32* v, size_t n) {
    return js_typed_array(w->cx, JS_I32, js_arraybuffer(w->cx, v, n * 4), 0, n);
}

typedef struct Limit {
    u32 name;
    bool webgl2;
    i32 value;
} Limit;

/**
 * Return a limit, or undefined.
 * @param gl (const GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue limit(const GL* gl, u32 name) {
    static const Limit limits[] = {
        {GL_MAX_VERTEX_ATTRIBS, false, GLSL_ATTRIBS},
        {GL_MAX_VERTEX_UNIFORM_VECTORS, false, GLSL_VERTEX_VECTORS},
        {GL_MAX_FRAGMENT_UNIFORM_VECTORS, false, GLSL_FRAGMENT_VECTORS},
        {GL_MAX_VARYING_VECTORS, false, GLSL_VARYING_VECTORS},
        {GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, false, GL_UNITS},
        {GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, false, GLSL_SAMPLERS},
        {GL_MAX_TEXTURE_IMAGE_UNITS, false, GLSL_SAMPLERS},
        {GL_MAX_RENDERBUFFER_SIZE, false, GL_SIDE_MAX},
        {GL_MAX_TEXTURE_SIZE, false, GL_SIDE_MAX},
        {GL_MAX_CUBE_MAP_TEXTURE_SIZE, false, GL_SIDE_MAX},
        {GL_SUBPIXEL_BITS, false, 4},
        {GL_MAX_3D_TEXTURE_SIZE, true, GL_SIDE_3D_MAX},
        {GL_MAX_ARRAY_TEXTURE_LAYERS, true, GL_SIDE_3D_MAX},
        {GL_MAX_COLOR_ATTACHMENTS, true, GL_COLORS},
        {GL_MAX_DRAW_BUFFERS, true, GL_COLORS},
        {GL_MAX_ELEMENTS_INDICES, true, 1 << 20},
        {GL_MAX_ELEMENTS_VERTICES, true, 1 << 20},
        {GL_MAX_VERTEX_UNIFORM_COMPONENTS, true, GLSL_VERTEX_VECTORS * 4},
        {GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, true, GLSL_FRAGMENT_VECTORS * 4},
        {GL_MAX_VARYING_COMPONENTS, true, GLSL_VARYING_VECTORS * 4},
        {GL_MAX_VERTEX_OUTPUT_COMPONENTS, true, 64},
        {GL_MAX_FRAGMENT_INPUT_COMPONENTS, true, GLSL_VARYING_VECTORS * 4},
        {GL_MAX_VERTEX_UNIFORM_BLOCKS, true, GLSL_BLOCKS},
        {GL_MAX_FRAGMENT_UNIFORM_BLOCKS, true, GLSL_BLOCKS},
        {GL_MAX_COMBINED_UNIFORM_BLOCKS, true, GLSL_BLOCKS * 2},
        {GL_MAX_UNIFORM_BUFFER_BINDINGS, true, GLSL_BLOCKS * 2},
        {GL_MAX_UNIFORM_BLOCK_SIZE, true, GLSL_BLOCK_BYTES},
        {GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, true, 256},
        {GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS, true,
         GLSL_VERTEX_VECTORS * 4 + GLSL_BLOCKS * GLSL_BLOCK_BYTES / 4},
        {GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS, true,
         GLSL_FRAGMENT_VECTORS * 4 + GLSL_BLOCKS * GLSL_BLOCK_BYTES / 4},
        {GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS, true, GLSL_FEEDBACK_VECTORS * 4},
        {GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS, true, GLSL_FEEDBACKS},
        {GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS, true, 4},
        {GL_MIN_PROGRAM_TEXEL_OFFSET, true, -8},
        {GL_MAX_PROGRAM_TEXEL_OFFSET, true, 7},
        {GL_MAX_SERVER_WAIT_TIMEOUT, true, 0},
        {GL_MAX_CLIENT_WAIT_TIMEOUT_WEBGL, true, 0}};
    for (size_t i = 0; i < ARRAY_LEN(limits); i++)
        if (limits[i].name == name && (gl->webgl2 || !limits[i].webgl2))
            return js_int(limits[i].value);
    if (gl_has(gl, GLX_DRAW_BUFFERS) &&
        (name == GL_MAX_COLOR_ATTACHMENTS || name == GL_MAX_DRAW_BUFFERS))
        return js_int(GL_COLORS);
    if (gl->webgl2 && name == GL_MAX_SAMPLES)
        return js_int(gpu_smooth(gl->share->gpu) ? 4 : 0);
    if (gl->webgl2 && name == GL_MAX_ELEMENT_INDEX)
        return js_number(4294967294.0);
    if (gl->webgl2 && name == GL_MAX_TEXTURE_LOD_BIAS)
        return js_int(16);
    if (name == GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT && gl_has(gl, GLX_ANISOTROPIC))
        return js_int(16);
    return JS_UNDEFINED;
}

/**
 * Return something that is bound, or undefined.
 * @param gl (GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue binding(GL* gl, u32 name) {
    const GLUnit* u = &gl->unit[gl->active];
    switch (name) {
    case GL_ARRAY_BUFFER_BINDING:
        return web_obj_js(gl->b_array);
    case GL_ELEMENT_ARRAY_BUFFER_BINDING:
        return web_obj_js(gl->vertex_array->indices);
    case GL_CURRENT_PROGRAM:
        return web_obj_js(gl->program);
    case GL_FRAMEBUFFER_BINDING:
        return web_obj_js(gl->draw_fb);
    case GL_RENDERBUFFER_BINDING:
        return web_obj_js(gl->renderbuffer);
    case GL_TEXTURE_BINDING_2D:
        return web_obj_js(u->t[GLSL_2D]);
    case GL_TEXTURE_BINDING_CUBE_MAP:
        return web_obj_js(u->t[GLSL_CUBE]);
    case GL_VERTEX_ARRAY_BINDING:
        if (gl->webgl2 || gl_has(gl, GLX_VERTEX_ARRAY))
            return gl->vertex_array == gl->own_array ? JS_NULL : gl->vertex_array->h.o.self;
        break;
    default:
        break;
    }
    if (!gl->webgl2)
        return JS_UNDEFINED;
    switch (name) {
    case GL_READ_FRAMEBUFFER_BINDING:
        return web_obj_js(gl->read_fb);
    case GL_TEXTURE_BINDING_3D:
        return web_obj_js(u->t[GLSL_3D]);
    case GL_TEXTURE_BINDING_2D_ARRAY:
        return web_obj_js(u->t[GLSL_2D_ARRAY]);
    case GL_SAMPLER_BINDING:
        return web_obj_js(u->s);
    case GL_COPY_READ_BUFFER_BINDING:
        return web_obj_js(gl->b_copy_read);
    case GL_COPY_WRITE_BUFFER_BINDING:
        return web_obj_js(gl->b_copy_write);
    case GL_PIXEL_PACK_BUFFER_BINDING:
        return web_obj_js(gl->b_pack);
    case GL_PIXEL_UNPACK_BUFFER_BINDING:
        return web_obj_js(gl->b_unpack);
    case GL_UNIFORM_BUFFER_BINDING:
        return web_obj_js(gl->b_uniform);
    case GL_TRANSFORM_FEEDBACK_BUFFER_BINDING:
        return web_obj_js(gl->b_feedback);
    case GL_TRANSFORM_FEEDBACK_BINDING:
        return gl->feedback == gl->own_feedback ? JS_NULL : gl->feedback->h.o.self;
    default:
        return JS_UNDEFINED;
    }
}

/**
 * Return a number of the state of the stencil, or undefined.
 * @param gl (const GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue stencil_number(const GL* gl, u32 name) {
    const GLStencil *f = &gl->st[0], *b = &gl->st[1];
    switch (name) {
    case GL_STENCIL_FUNC:
        return js_number(f->func);
    case GL_STENCIL_REF:
        return js_int(f->ref);
    case GL_STENCIL_VALUE_MASK:
        return js_number(f->read);
    case GL_STENCIL_WRITEMASK:
        return js_number(f->write);
    case GL_STENCIL_FAIL:
        return js_number(f->fail);
    case GL_STENCIL_PASS_DEPTH_FAIL:
        return js_number(f->zfail);
    case GL_STENCIL_PASS_DEPTH_PASS:
        return js_number(f->pass);
    case GL_STENCIL_BACK_FUNC:
        return js_number(b->func);
    case GL_STENCIL_BACK_REF:
        return js_int(b->ref);
    case GL_STENCIL_BACK_VALUE_MASK:
        return js_number(b->read);
    case GL_STENCIL_BACK_WRITEMASK:
        return js_number(b->write);
    case GL_STENCIL_BACK_FAIL:
        return js_number(b->fail);
    case GL_STENCIL_BACK_PASS_DEPTH_FAIL:
        return js_number(b->zfail);
    case GL_STENCIL_BACK_PASS_DEPTH_PASS:
        return js_number(b->pass);
    default:
        return JS_UNDEFINED;
    }
}

/**
 * Return state that is a single number, or undefined.
 * @param gl (GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue number(GL* gl, u32 name) {
    switch (name) {
    case GL_ACTIVE_TEXTURE:
        return js_number(GL_TEXTURE0 + gl->active);
    case GL_BLEND_EQUATION_RGB:
        return js_number(gl->blend_op[0]);
    case GL_BLEND_EQUATION_ALPHA:
        return js_number(gl->blend_op[1]);
    case GL_BLEND_SRC_RGB:
        return js_number(gl->blend_f[0]);
    case GL_BLEND_DST_RGB:
        return js_number(gl->blend_f[1]);
    case GL_BLEND_SRC_ALPHA:
        return js_number(gl->blend_f[2]);
    case GL_BLEND_DST_ALPHA:
        return js_number(gl->blend_f[3]);
    case GL_CULL_FACE_MODE:
        return js_number(gl->cull);
    case GL_FRONT_FACE:
        return js_number(gl->front);
    case GL_DEPTH_FUNC:
        return js_number(gl->depth_func);
    case GL_DEPTH_CLEAR_VALUE:
        return js_number((f64)gl->clear_depth);
    case GL_DEPTH_WRITEMASK:
        return js_bool(gl->depth_mask);
    case GL_GENERATE_MIPMAP_HINT:
        return js_number(gl->hint_mipmap);
    case GL_LINE_WIDTH:
        return js_number((f64)gl->line_width);
    case GL_POLYGON_OFFSET_FACTOR:
        return js_number((f64)gl->offset[0]);
    case GL_POLYGON_OFFSET_UNITS:
        return js_number((f64)gl->offset[1]);
    case GL_SAMPLE_COVERAGE_VALUE:
        return js_number((f64)gl->coverage);
    case GL_SAMPLE_COVERAGE_INVERT:
        return js_bool(gl->coverage_invert);
    case GL_STENCIL_CLEAR_VALUE:
        return js_int(gl->clear_stencil);
    case GL_UNPACK_FLIP_Y_WEBGL:
        return js_bool(gl->unpack.flip);
    case GL_UNPACK_PREMULTIPLY_ALPHA_WEBGL:
        return js_bool(gl->unpack.premultiply);
    case GL_UNPACK_COLORSPACE_CONVERSION_WEBGL:
        return js_number(gl->unpack.colorspace);
    default:
        return stencil_number(gl, name);
    }
}

/**
 * Return the format, or else the type, that is best for reading.
 * @param gl (GL*)
 * @param format (bool)
 * @return (JSValue)
 */
static JSValue read_kind(GL* gl, bool format) {
    if (gl_fbo_status(gl, gl->read_fb) != GL_FRAMEBUFFER_COMPLETE) {
        gl_error(gl, GL_INVALID_OPERATION, "the framebuffer is not complete");
        return JS_NULL;
    }
    const u32 i    = gl->read_fb ? gl->read_fb->read - GL_COLOR_ATTACHMENT0 : 0;
    const GLView v = i < GL_COLORS ? gl_view_color(gl, gl->read_fb, (int)i) : (GLView){0};
    if (!v.f) {
        gl_error(gl, GL_INVALID_OPERATION, "nothing to read from");
        return JS_NULL;
    }
    if (v.f->base == GL_BASE_FLOAT && v.f->bytes == 4 && v.f->mtl != 90 && v.f->mtl != 92 &&
        v.f->mtl != 55 && v.f->mtl != 65)
        return js_number(format ? GL_RGBA : GL_UNSIGNED_BYTE);
    return js_number(format ? v.f->format : v.f->type);
}

/**
 * Return what is asked of the framebuffer that is bound, or undefined.
 * @param gl (GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue of_framebuffer(GL* gl, u32 name) {
    if (name >= GL_RED_BITS && name <= GL_ALPHA_BITS) {
        const GLView v = gl_view_color(gl, gl->draw_fb, 0);
        return js_int(v.f ? v.f->bits[name - GL_RED_BITS] : 0);
    }
    if (name == GL_DEPTH_BITS) {
        const GLView v = gl_view_depth(gl, gl->draw_fb);
        return js_int(v.f ? v.f->bits[4] : 0);
    }
    if (name == GL_STENCIL_BITS) {
        const GLView v = gl_view_stencil(gl, gl->draw_fb);
        return js_int(v.f ? v.f->bits[5] : 0);
    }
    if (name == GL_SAMPLES || name == GL_SAMPLE_BUFFERS) {
        const GLView v = gl_view_color(gl, gl->draw_fb, 0);
        const int n    = v.f && v.samples > 1 ? v.samples : 0;
        return js_int(name == GL_SAMPLES ? n : n > 0);
    }
    if (name != GL_IMPLEMENTATION_COLOR_READ_FORMAT && name != GL_IMPLEMENTATION_COLOR_READ_TYPE)
        return JS_UNDEFINED;
    return read_kind(gl, name == GL_IMPLEMENTATION_COLOR_READ_FORMAT);
}

/**
 * Return state that is several numbers, or text, or undefined.
 * @param w (WCall*)
 * @param gl (GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue several(WCall* w, GL* gl, u32 name) {
    static const f32 one_wide[] = {1, 1}, points[] = {1, 511};
    static const i32 sides[] = {GL_SIDE_MAX, GL_SIDE_MAX};
    const f32 depths[]       = {gl->range[0], gl->range[1]};
    JSValue all[GLX_COUNT];
    switch (name) {
    case GL_ALIASED_LINE_WIDTH_RANGE:
        return floats(w, one_wide, 2);
    case GL_ALIASED_POINT_SIZE_RANGE:
        return floats(w, points, 2);
    case GL_BLEND_COLOR:
        return floats(w, gl->blend_color, 4);
    case GL_COLOR_CLEAR_VALUE:
        return floats(w, gl->clear_color, 4);
    case GL_DEPTH_RANGE:
        return floats(w, depths, 2);
    case GL_MAX_VIEWPORT_DIMS:
        return ints(w, sides, 2);
    case GL_SCISSOR_BOX:
        return ints(w, gl->scissor, 4);
    case GL_VIEWPORT:
        return ints(w, gl->viewport, 4);
    case GL_COLOR_WRITEMASK:
        for (int i = 0; i < 4; i++)
            all[i] = js_bool(gl->color_mask[i]);
        return js_array(w->cx, all, 4);
    case GL_COMPRESSED_TEXTURE_FORMATS: {
        u32 formats[64], n = 0;
        static const u32 ranges[][2] = {{0x83F0, 0x83F3}, {0x8C4C, 0x8C4F}, {0x8DBB, 0x8DBE},
                                        {0x8E8C, 0x8E8F}, {0x9270, 0x9279}, {0x93B0, 0x93B0},
                                        {0x93D0, 0x93D0}};
        for (size_t i = 0; i < ARRAY_LEN(ranges); i++)
            for (u32 f = ranges[i][0]; f <= ranges[i][1]; f++)
                if (gl_format_compressed(gl, f))
                    formats[n++] = f;
        return js_typed_array(w->cx, JS_U32, js_arraybuffer(w->cx, formats, n * 4), 0, n);
    }
    case GL_VENDOR:
        return web_str(w->w, S("WebKit"));
    case GL_RENDERER:
        return web_str(w->w, S("WebKit WebGL"));
    case GL_VERSION:
        return web_str(w->w, gl->webgl2 ? S("WebGL 2.0") : S("WebGL 1.0"));
    case GL_SHADING_LANGUAGE_VERSION:
        return web_str(w->w, gl->webgl2 ? S("WebGL GLSL ES 3.00") : S("WebGL GLSL ES 1.0 (1.0)"));
    default:
        return JS_UNDEFINED;
    }
}

/**
 * Return state that only WebGL 2 and extensions have, or undefined.
 * @param w (WCall*)
 * @param gl (GL*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue newer(WCall* w, GL* gl, u32 name) {
    const u32 i = name - GL_DRAW_BUFFER0;
    if (i < GL_COLORS && (gl->webgl2 || gl_has(gl, GLX_DRAW_BUFFERS)))
        return js_number(gl->draw_fb ? gl->draw_fb->draw[i] : i ? GL_NONE : gl->fb_draw);
    if (name == GL_FRAGMENT_SHADER_DERIVATIVE_HINT && (gl->webgl2 || gl_has(gl, GLX_DERIVATIVES)))
        return js_number(gl->hint_derivative);
    if (name == GL_UNMASKED_VENDOR_WEBGL && gl_has(gl, GLX_RENDERER))
        return web_str(w->w, S("Apple Inc."));
    if (name == GL_UNMASKED_RENDERER_WEBGL && gl_has(gl, GLX_RENDERER))
        return web_str(w->w, S("Apple GPU"));
    if (!gl->webgl2)
        return JS_UNDEFINED;
    if (name == GL_READ_BUFFER)
        return js_number(gl->read_fb ? gl->read_fb->read : gl->fb_read);
    if (name == GL_TRANSFORM_FEEDBACK_ACTIVE)
        return js_bool(gl->feedback->active);
    if (name == GL_TRANSFORM_FEEDBACK_PAUSED)
        return js_bool(gl->feedback->paused);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, getParameter) {
    GL_BEGIN(JS_NULL);
    const u32 name = U(0);
    const bool* on = capability(gl, name);
    if (on)
        return js_bool(*on);
    const i32* px = pixel_number(gl, name);
    if (px)
        return js_int(*px);
    JSValue v = limit(gl, name);
    if (js_is_undefined(v))
        v = binding(gl, name);
    if (js_is_undefined(v))
        v = number(gl, name);
    if (js_is_undefined(v))
        v = of_framebuffer(gl, name);
    if (js_is_undefined(v))
        v = several(w, gl, name);
    if (js_is_undefined(v))
        v = newer(w, gl, name);
    if (!js_is_undefined(v))
        return v;
    gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
    return JS_NULL;
}
