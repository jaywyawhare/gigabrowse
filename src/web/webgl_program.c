#include "webgl.h"

#define U(k) (w->a[k].u)
#define ID_MAX 1024

/**
 * Free the texts and the tree of a shader.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void shader_finalize(JSRuntime* rt, void* p) {
    GLShader* s = p;
    glsl_free(s->s);
    free((char*)s->source.p);
    free((char*)s->log.p);
    gl_object_finalize(rt, p);
}

/**
 * Forget the names that were bound for a program.
 * @param p (GLProgram*)
 * @return (void)
 */
static void drop_feedback(GLProgram* p) {
    for (size_t i = 0; i < p->feedback.n; i++)
        free((char*)p->feedback.p[i].p);
    p->feedback.n = 0;
}

/**
 * Free a program.
 * @param rt (JSRuntime*)
 * @param v (void*)
 * @return (void)
 */
static void program_finalize(JSRuntime* rt, void* v) {
    GLProgram* p = v;
    for (size_t i = 0; i < p->binds.n; i++)
        free((char*)p->binds.p[i].name.p);
    vec_free(&p->binds);
    drop_feedback(p);
    vec_free(&p->feedback);
    glsl_program_free(p->p);
    free(p->mem[0]);
    free(p->mem[1]);
    free((char*)p->log.p);
    gl_object_finalize(rt, v);
}

/**
 * Mark the shaders of a program.
 * @param t (JSTracer*)
 * @param v (void*)
 * @return (void)
 */
static void program_trace(JSTracer* t, void* v) {
    gl_trace(t, ((GLProgram*)v)->shader[0]);
    gl_trace(t, ((GLProgram*)v)->shader[1]);
}

/**
 * Mark the program of a location.
 * @param t (JSTracer*)
 * @param v (void*)
 * @return (void)
 */
static void location_trace(JSTracer* t, void* v) { gl_trace(t, ((GLLocation*)v)->program); }

WEB_CLASS(WebGLShader, .finalize = shader_finalize);
WEB_CLASS(WebGLProgram, .trace = program_trace, .finalize = program_finalize);
WEB_CLASS(WebGLUniformLocation, .trace = location_trace);

WEB_OP(WebGLRenderingContextBase, createShader) {
    GL* gl = w->self;
    if (U(0) != GL_VERTEX_SHADER && U(0) != GL_FRAGMENT_SHADER) {
        gl_error(gl, GL_INVALID_ENUM, "invalid shader type");
        return JS_NULL;
    }
    GLShader* s  = gl_object_new(gl, WI_WebGLShader, sizeof *s);
    s->type      = U(0);
    s->h.deleted = gl->lost;
    return s->h.o.self;
}

/**
 * Return the shader in the first argument, or NULL, with an error.
 * @param w (WCall*)
 * @param gl (GL*)
 * @return (GLShader*)
 */
static GLShader* shader_arg(WCall* w, GL* gl) {
    GLShader* s = w->a[0].p;
    if (!gl_usable(gl, s))
        return NULL;
    if (!s->h.deleted || s->h.uses)
        return s;
    gl_error(gl, GL_INVALID_VALUE, "the shader was deleted");
    return NULL;
}

/**
 * Return the program in the first argument, or NULL, with an error.
 * @param w (WCall*)
 * @param gl (GL*)
 * @return (GLProgram*)
 */
static GLProgram* program_arg(WCall* w, GL* gl) {
    GLProgram* p = w->a[0].p;
    if (!gl_usable(gl, p))
        return NULL;
    if (!p->h.deleted || gl->program == p)
        return p;
    gl_error(gl, GL_INVALID_VALUE, "the program was deleted");
    return NULL;
}

WEB_OP(WebGLRenderingContextBase, deleteShader) {
    GL* gl      = w->self;
    GLShader* s = w->a[0].p;
    if (!gl->lost && s && gl_usable(gl, s))
        s->h.deleted = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, isShader) {
    const GLShader* s = w->a[0].p;
    const GL* gl      = w->self;
    return js_bool(!gl->lost && s && s->h.context == gl->number && (!s->h.deleted || s->h.uses));
}

/**
 * Keep a copy of a text in place of another.
 * @param to (Str*)
 * @param from (Str)
 * @return (void)
 */
static void keep(Str* to, Str from) {
    free((char*)to->p);
    *to = (Str){str_dupz(from), from.n};
}

WEB_OP(WebGLRenderingContextBase, shaderSource) {
    GL_BEGIN(JS_UNDEFINED);
    GLShader* s = shader_arg(w, gl);
    if (s)
        keep(&s->source, w->a[1].s);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, getShaderSource) {
    GL_BEGIN(JS_NULL);
    const GLShader* s = shader_arg(w, gl);
    return s ? web_str(w->w, s->source.p ? s->source : S("")) : JS_NULL;
}

WEB_OP(WebGLRenderingContextBase, compileShader) {
    GL_BEGIN(JS_UNDEFINED);
    GLShader* s = shader_arg(w, gl);
    if (!s)
        return JS_UNDEFINED;
    const GlslCaps caps = {.webgl2       = gl->webgl2,
                           .derivatives  = gl_has(gl, GLX_DERIVATIVES),
                           .draw_buffers = gl_has(gl, GLX_DRAW_BUFFERS),
                           .frag_depth   = gl_has(gl, GLX_FRAG_DEPTH),
                           .texture_lod  = gl_has(gl, GLX_TEXTURE_LOD),
                           .multi_draw   = gl_has(gl, GLX_MULTI_DRAW)};
    Buf log             = {0};
    glsl_free(s->s);
    s->s =
        glsl_compile(s->source.p ? s->source : S(""), s->type == GL_FRAGMENT_SHADER, &caps, &log);
    s->compiled = glsl_ok(s->s);
    keep(&s->log, buf_str(&log));
    buf_free(&log);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, getShaderInfoLog) {
    GL_BEGIN(JS_NULL);
    const GLShader* s = shader_arg(w, gl);
    return s ? web_str(w->w, s->log.p ? s->log : S("")) : JS_NULL;
}

WEB_OP(WebGLRenderingContextBase, getShaderParameter) {
    GL_BEGIN(JS_NULL);
    const GLShader* s = shader_arg(w, gl);
    if (!s)
        return JS_NULL;
    switch (U(1)) {
    case GL_SHADER_TYPE:
        return js_number(s->type);
    case GL_DELETE_STATUS:
        return js_bool(s->h.deleted);
    case GL_COMPILE_STATUS:
        return js_bool(s->compiled);
    default:
        gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
        return JS_NULL;
    }
}

typedef struct Precision {
    WebObj o;
    i32 least, most, bits;
} Precision;

WEB_CLASS(WebGLShaderPrecisionFormat, .trace = NULL);

WEB_GET(WebGLShaderPrecisionFormat, rangeMin) { return js_int(((Precision*)w->self)->least); }

WEB_GET(WebGLShaderPrecisionFormat, rangeMax) { return js_int(((Precision*)w->self)->most); }

WEB_GET(WebGLShaderPrecisionFormat, precision) { return js_int(((Precision*)w->self)->bits); }

WEB_OP(WebGLRenderingContextBase, getShaderPrecisionFormat) {
    GL_BEGIN(JS_NULL);
    const bool ints = U(1) >= GL_LOW_INT && U(1) <= GL_HIGH_INT;
    if ((U(0) != GL_VERTEX_SHADER && U(0) != GL_FRAGMENT_SHADER) || U(1) < GL_LOW_FLOAT ||
        U(1) > GL_HIGH_INT) {
        gl_error(gl, GL_INVALID_ENUM, "invalid shader or precision type");
        return JS_NULL;
    }
    Precision* p = web_obj_new(w->w, WI_WebGLShaderPrecisionFormat, sizeof *p);
    p->least     = ints ? 31 : 127;
    p->most      = ints ? 30 : 127;
    p->bits      = ints ? 0 : 23;
    return p->o.self;
}

WEB_OP(WebGLRenderingContextBase, createProgram) {
    GL* gl       = w->self;
    GLProgram* p = gl_object_new(gl, WI_WebGLProgram, sizeof *p);
    p->h.deleted = gl->lost;
    return p->h.o.self;
}

/**
 * Let the shaders of a program that is gone go.
 * @param p (GLProgram*)
 * @return (void)
 */
static void drop_shaders(GLProgram* p) {
    for (int i = 0; i < 2; i++) {
        if (p->shader[i])
            gl_release(&p->shader[i]->h);
        p->shader[i] = NULL;
    }
}

WEB_OP(WebGLRenderingContextBase, deleteProgram) {
    GL* gl       = w->self;
    GLProgram* p = w->a[0].p;
    if (gl->lost || !p || !gl_usable(gl, p) || p->h.deleted)
        return JS_UNDEFINED;
    p->h.deleted = true;
    if (gl->program != p) {
        gl_free_id(&p->h);
        drop_shaders(p);
    }
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, isProgram) {
    const GLProgram* p = w->a[0].p;
    const GL* gl       = w->self;
    return js_bool(!gl->lost && p && p->h.context == gl->number &&
                   (!p->h.deleted || gl->program == p));
}

WEB_OP(WebGLRenderingContextBase, attachShader) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = program_arg(w, gl);
    GLShader* s  = w->a[1].p;
    if (!p || !gl_owns(gl, s))
        return JS_UNDEFINED;
    GLShader** at = &p->shader[s->type == GL_FRAGMENT_SHADER];
    if (*at) {
        gl_error(gl, GL_INVALID_OPERATION, "a shader of this type is attached already");
        return JS_UNDEFINED;
    }
    *at = s;
    s->h.uses++;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, detachShader) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = program_arg(w, gl);
    GLShader* s  = w->a[1].p;
    if (!p || !gl_usable(gl, s))
        return JS_UNDEFINED;
    GLShader** at = &p->shader[s->type == GL_FRAGMENT_SHADER];
    if (*at != s) {
        gl_error(gl, GL_INVALID_OPERATION, "the shader is not attached");
        return JS_UNDEFINED;
    }
    *at = NULL;
    gl_release(&s->h);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, getAttachedShaders) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = program_arg(w, gl);
    if (!p)
        return JS_NULL;
    JSValue all[2];
    u32 n = 0;
    for (int i = 0; i < 2; i++)
        if (p->shader[i])
            all[n++] = p->shader[i]->h.o.self;
    return js_array(w->cx, all, n);
}

/**
 * Tell whether a name may not be given by script.
 * @param s (Str)
 * @return (bool)
 */
static bool reserved(Str s) {
    return str_starts(s, S("gl_")) || str_starts(s, S("webgl_")) || str_starts(s, S("_webgl_"));
}

/**
 * Check a name for what a shader could not have in one; an error if so.
 * @param gl (GL*)
 * @param s (Str)
 * @return (bool)
 */
static bool check_name(GL* gl, Str s) {
    if (s.n > (gl->webgl2 ? 1024u : 256u)) {
        gl_error(gl, GL_INVALID_VALUE, "the name is too long");
        return false;
    }
    for (size_t i = 0; i < s.n; i++)
        if ((u8)s.p[i] > 126 || strchr("\"$'@\\`", s.p[i])) {
            gl_error(gl, GL_INVALID_VALUE, "the name has a character that no name can have");
            return false;
        }
    return true;
}

WEB_OP(WebGLRenderingContextBase, bindAttribLocation) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = program_arg(w, gl);
    const Str s  = w->a[2].s;
    if (!p || !check_name(gl, s))
        return JS_UNDEFINED;
    if (U(1) >= GLSL_ATTRIBS) {
        gl_error(gl, GL_INVALID_VALUE, "index out of range");
        return JS_UNDEFINED;
    }
    if (reserved(s)) {
        gl_error(gl, GL_INVALID_OPERATION, "the name is reserved");
        return JS_UNDEFINED;
    }
    for (size_t i = 0; i < p->binds.n; i++)
        if (str_eq(p->binds.p[i].name, s)) {
            p->binds.p[i].index = U(1);
            return JS_UNDEFINED;
        }
    if (p->binds.n < ID_MAX)
        vec_push(&p->binds, (GlslBind){.name = {str_dupz(s), s.n}, .index = U(1)});
    return JS_UNDEFINED;
}

WEB_OP(WebGL2RenderingContextBase, transformFeedbackVaryings) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = program_arg(w, gl);
    if (!p)
        return JS_UNDEFINED;
    if (U(2) != GL_INTERLEAVED_ATTRIBS && U(2) != GL_SEPARATE_ATTRIBS) {
        gl_error(gl, GL_INVALID_ENUM, "invalid mode");
        return JS_UNDEFINED;
    }
    if (U(2) == GL_SEPARATE_ATTRIBS && w->a[1].seq.n > GLSL_FEEDBACKS) {
        gl_error(gl, GL_INVALID_VALUE, "too many names");
        return JS_UNDEFINED;
    }
    drop_feedback(p);
    for (u32 i = 0; i < MIN(w->a[1].seq.n, 64); i++) {
        const Str s = w->a[1].seq.v[i].s;
        vec_push(&p->feedback, (Str){str_dupz(s), s.n});
    }
    p->interleaved = U(2) == GL_INTERLEAVED_ATTRIBS;
    return JS_UNDEFINED;
}

/**
 * Set up what a program that was just linked begins with.
 * @param gl (GL*)
 * @param p (GLProgram*)
 * @return (void)
 */
static void begin_program(GL* gl, GLProgram* p) {
    for (int i = 0; i < 2; i++) {
        free(p->mem[i]);
        p->mem[i] = xcalloc(1, (size_t)p->p->uniform_bytes[i]);
    }
    memset(p->units, 0, sizeof p->units);
    memset(p->block_at, 0, sizeof p->block_at);
    p->changed = true;
    if (!p->h.id)
        p->h.id = gpu_new_id(gl->share->gpu);
    const Buf* text = glsl_chip_text(p->p);
    gpu_put(gl->share->gpu, GPU_PROGRAM_NEW,
            &(GpuProgram){.id = p->h.id, .invariant = p->p->invariant, .strict = p->p->strict},
            sizeof(GpuProgram), text->p, text->n);
    if (gl->sent_program == p)
        gl->sent_program = NULL;
    if (gl->program == p)
        gl->dirty_textures = gl->dirty_blocks = gl->dirty_arrays = true;
}

WEB_OP(WebGLRenderingContextBase, linkProgram) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = program_arg(w, gl);
    Buf log      = {0};
    if (!p)
        return JS_UNDEFINED;
    if (gl->feedback->active && gl->feedback->program == p) {
        gl_error(gl, GL_INVALID_OPERATION, "the program is in use for transform feedback");
        return JS_UNDEFINED;
    }
    gl_use(gl);
    p->links++;
    p->linked           = false;
    const GlslLinkIn in = {.attribs     = p->binds.p,
                           .nattribs    = p->binds.n,
                           .feedback    = p->feedback.p,
                           .nfeedback   = p->feedback.n,
                           .interleaved = p->interleaved};
    GlslProgram* made   = NULL;
    if (!p->shader[0] || !p->shader[1])
        buf_puts(&log, S("ERROR: a shader is missing\n"));
    else if (!p->shader[0]->compiled || !p->shader[1]->compiled)
        buf_puts(&log, S("ERROR: a shader is not compiled\n"));
    else
        made = glsl_link(p->shader[0]->s, p->shader[1]->s, &in, &log);
    keep(&p->log, buf_str(&log));
    buf_free(&log);
    if (made) {
        glsl_program_free(p->p);
        p->p      = made;
        p->linked = true;
        begin_program(gl, p);
    }
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, useProgram) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = w->a[0].p;
    if (p == gl->program || !gl_owns(gl, p))
        return JS_UNDEFINED;
    if (p && !p->linked) {
        gl_error(gl, GL_INVALID_OPERATION, "program not valid");
        return JS_UNDEFINED;
    }
    if (gl->feedback->active && !gl->feedback->paused) {
        gl_error(gl, GL_INVALID_OPERATION, "transform feedback is active");
        return JS_UNDEFINED;
    }
    GLProgram* was = gl->program;
    gl->program    = p;
    if (was && was->h.deleted) {
        gl_free_id(&was->h);
        drop_shaders(was);
    }
    gl->dirty_textures = gl->dirty_blocks = gl->dirty_arrays = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, validateProgram) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = program_arg(w, gl);
    if (p)
        p->validated = p->linked;
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, getProgramInfoLog) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = program_arg(w, gl);
    return p ? web_str(w->w, p->log.p ? p->log : S("")) : JS_NULL;
}

WEB_OP(WebGLRenderingContextBase, getProgramParameter) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = program_arg(w, gl);
    if (!p)
        return JS_NULL;
    const GlslProgram* m = p->linked ? p->p : NULL;
    switch (U(1)) {
    case GL_DELETE_STATUS:
        return js_bool(p->h.deleted);
    case GL_LINK_STATUS:
        return js_bool(p->linked);
    case GL_VALIDATE_STATUS:
        return js_bool(p->validated);
    case GL_ATTACHED_SHADERS:
        return js_int(!!p->shader[0] + !!p->shader[1]);
    case GL_ACTIVE_ATTRIBUTES:
        return js_int(m ? (i32)m->attribs.n + m->uses_vertex_id : 0);
    case GL_ACTIVE_UNIFORMS:
        return js_int(m ? (i32)m->uniforms.n : 0);
    default:
        break;
    }
    if (gl->webgl2)
        switch (U(1)) {
        case GL_ACTIVE_UNIFORM_BLOCKS:
            return js_int(m ? (i32)m->blocks.n : 0);
        case GL_TRANSFORM_FEEDBACK_VARYINGS:
            return js_int(m ? (i32)m->feedback.n : 0);
        case GL_TRANSFORM_FEEDBACK_BUFFER_MODE:
            return js_number(p->interleaved || !p->feedback.n ? GL_INTERLEAVED_ATTRIBS
                                                              : GL_SEPARATE_ATTRIBS);
        default:
            break;
        }
    gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
    return JS_NULL;
}

typedef struct ActiveInfo {
    WebObj o;
    i32 size;
    u32 type;
    Str name;
} ActiveInfo;

/**
 * Free the name.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void info_finalize(JSRuntime* rt, void* p) { free((char*)((ActiveInfo*)p)->name.p); }

WEB_CLASS(WebGLActiveInfo, .finalize = info_finalize);

WEB_GET(WebGLActiveInfo, size) { return js_int(((ActiveInfo*)w->self)->size); }

WEB_GET(WebGLActiveInfo, type) { return js_number(((ActiveInfo*)w->self)->type); }

WEB_GET(WebGLActiveInfo, name) { return web_str(w->w, ((ActiveInfo*)w->self)->name); }

/**
 * Make a WebGLActiveInfo.
 * @param w (Web*)
 * @param name (Str)
 * @param type (u32)
 * @param size (i32)
 * @return (JSValue)
 */
static JSValue info(Web* w, Str name, u32 type, i32 size) {
    ActiveInfo* i = web_obj_new(w, WI_WebGLActiveInfo, sizeof *i);
    i->name       = (Str){str_dupz(name), name.n};
    i->type       = type;
    i->size       = size;
    return i->o.self;
}

/**
 * Return the linked program in the first argument, or NULL, with an error.
 * @param w (WCall*)
 * @param gl (GL*)
 * @return (GLProgram*)
 */
static GLProgram* linked_arg(WCall* w, GL* gl) {
    GLProgram* p = program_arg(w, gl);
    if (p && p->linked)
        return p;
    if (p)
        gl_error(gl, GL_INVALID_OPERATION, "program not linked");
    return NULL;
}

WEB_OP(WebGLRenderingContextBase, getActiveAttrib) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = program_arg(w, gl);
    if (!p)
        return JS_NULL;
    if (p->linked && U(1) < p->p->attribs.n) {
        const GlslAttrib* a = &p->p->attribs.p[U(1)];
        return info(w->w, a->name, a->type, a->size);
    }
    if (p->linked && p->p->uses_vertex_id && U(1) == p->p->attribs.n)
        return info(w->w, S("gl_VertexID"), GL_INT, 1);
    gl_error(gl, GL_INVALID_VALUE, "index out of range");
    return JS_NULL;
}

WEB_OP(WebGLRenderingContextBase, getActiveUniform) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = program_arg(w, gl);
    if (!p)
        return JS_NULL;
    if (p->linked && U(1) < p->p->uniforms.n) {
        const GlslUniform* u = &p->p->uniforms.p[U(1)];
        return info(w->w, u->name, u->type, u->size);
    }
    gl_error(gl, GL_INVALID_VALUE, "index out of range");
    return JS_NULL;
}

WEB_OP(WebGLRenderingContextBase, getAttribLocation) {
    GL_BEGIN(js_int(-1));
    const Str s        = w->a[1].s;
    const GLProgram* p = linked_arg(w, gl);
    if (!p || !check_name(gl, s))
        return js_int(-1);
    for (size_t i = 0; i < p->p->attribs.n; i++)
        if (str_eq(p->p->attribs.p[i].name, s))
            return js_int(p->p->attribs.p[i].location);
    return js_int(-1);
}

WEB_OP(WebGL2RenderingContextBase, getFragDataLocation) {
    GL_BEGIN(js_int(-1));
    const GLProgram* p = linked_arg(w, gl);
    if (!p)
        return js_int(-1);
    for (size_t i = 0; i < p->p->outputs.n; i++)
        if (str_eq(p->p->outputs.p[i].name, w->a[1].s))
            return js_number(p->p->outputs.p[i].index);
    return js_int(-1);
}

/**
 * Find a uniform by name, which may end in [N]; *element: which of an array. -1: none.
 * @param p (const GlslProgram*)
 * @param s (Str)
 * @param element (int*)
 * @return (int)
 */
static int find_uniform(const GlslProgram* p, Str s, int* element) {
    *element = 0;
    Str base = s;
    if (s.n > 2 && s.p[s.n - 1] == ']') {
        size_t at = s.n - 1;
        while (at > 0 && ch_digit(s.p[at - 1]))
            at--;
        if (at == s.n - 1 || at < 2 || s.p[at - 1] != '[' || s.n - at > 7 ||
            (s.p[at] == '0' && s.n - at > 2))
            return -1;
        *element = atoi(s.p + at);
        base     = str_sub(s, 0, at - 1);
    }
    for (size_t i = 0; i < p->uniforms.n && !str_starts(s, S("gl_")); i++) {
        const GlslUniform* u = &p->uniforms.p[i];
        const Str name       = u->array ? str_sub(u->name, 0, u->name.n - 3) : u->name;
        if (u->array ? str_eq(name, base) && *element < u->size : str_eq(name, s))
            return (int)i;
    }
    return -1;
}

WEB_OP(WebGLRenderingContextBase, getUniformLocation) {
    GL_BEGIN(JS_NULL);
    int element;
    GLProgram* p = linked_arg(w, gl);
    if (!p || !check_name(gl, w->a[1].s))
        return JS_NULL;
    const int i = find_uniform(p->p, w->a[1].s, &element);
    if (i < 0 || p->p->uniforms.p[i].block >= 0)
        return JS_NULL;
    GLLocation* l = web_obj_new(w->w, WI_WebGLUniformLocation, sizeof *l);
    l->program    = p;
    l->links      = p->links;
    l->index      = i;
    l->element    = element;
    return l->o.self;
}

/**
 * Return the uniform of the program in use that a location means, or NULL.
 * @param w (WCall*)
 * @param gl (GL*)
 * @param out (GLLocation**)
 * @return (const GlslUniform*)
 */
static const GlslUniform* uniform_arg(WCall* w, GL* gl, GLLocation** out) {
    GLLocation* l = w->a[0].p;
    if (!l)
        return NULL;
    if (!gl->program || l->program != gl->program || l->links != l->program->links) {
        gl_error(gl, GL_INVALID_OPERATION, "location is not from the current program");
        return NULL;
    }
    *out = l;
    return &l->program->p->uniforms.p[l->index];
}

/**
 * Write one element of a uniform: cols vectors of rows numbers.
 * @param p (GLProgram*)
 * @param u (const GlslUniform*)
 * @param element (i32)
 * @param v (const u32*)
 * @return (void)
 */
static void store(GLProgram* p, const GlslUniform* u, i32 element, const u32* v) {
    for (int stage = 0; stage < 2; stage++) {
        if (u->at[stage] < 0)
            continue;
        const i32 stride = u->cols > 1 ? 16 * u->cols : u->array ? 16 : 0;
        u8* to           = p->mem[stage] + u->at[stage] + element * stride;
        for (int c = 0; c < u->cols; c++)
            memcpy(to + c * 16, v + c * u->rows, (size_t)u->rows * 4);
    }
    p->changed = true;
}

/**
 * Set units of samplers.
 * @param gl (GL*)
 * @param p (GLProgram*)
 * @param u (const GlslUniform*)
 * @param element (i32)
 * @param v (const u32*)
 * @param n (i32)
 * @return (void)
 */
static void store_units(GL* gl, GLProgram* p, const GlslUniform* u, i32 element, const u32* v,
                        i32 n) {
    for (i32 i = 0; i < n; i++)
        if (v[i] >= GL_UNITS) {
            gl_error(gl, GL_INVALID_VALUE, "texture unit out of range");
            return;
        }
    for (int stage = 0; stage < 2; stage++)
        for (i32 i = 0; u->at[stage] >= 0 && i < n; i++)
            p->units[stage][u->at[stage] + element + i] = (i32)v[i];
    gl->dirty_textures = true;
}

/**
 * Set a uniform to so many vectors of size numbers of a base type.
 * @param w (WCall*)
 * @param gl (GL*)
 * @param v (const u32*)
 * @param count (size_t)
 * @param size (int)
 * @param base (u8)
 * @return (void)
 */
static void set_vectors(WCall* w, GL* gl, const u32* v, size_t count, int size, u8 base) {
    GLLocation* l        = NULL;
    const GlslUniform* u = uniform_arg(w, gl, &l);
    if (!u)
        return;
    const bool sampler = u->base == GL_BASE_SAMPLER;
    const bool fits =
        sampler ? base == GL_BASE_INT && size == 1
                : u->cols == 1 && u->rows == size && (u->base == base || u->base == GL_BASE_BOOL);
    if (!fits || (count > 1 && !u->array)) {
        gl_error(gl, GL_INVALID_OPERATION, "the uniform has another type or size");
        return;
    }
    const i32 n = (i32)MIN(count, (size_t)(u->size - l->element));
    if (sampler) {
        store_units(gl, l->program, u, l->element, v, n);
        return;
    }
    for (i32 i = 0; i < n; i++, v += size) {
        u32 one[4];
        for (int k = 0; k < size; k++) {
            f32 f;
            memcpy(&f, &v[k], 4);
            one[k] = u->base != GL_BASE_BOOL ? v[k] : base == GL_BASE_FLOAT ? f != 0 : v[k] != 0;
        }
        store(l->program, u, l->element + i, one);
    }
}

/**
 * Do uniform1f to uniform4ui.
 * @param w (WCall*)
 * @param size (int)
 * @param base (u8)
 * @return (JSValue)
 */
static JSValue uniform_values(WCall* w, int size, u8 base) {
    GL_BEGIN(JS_UNDEFINED);
    u32 v[4];
    for (int i = 0; i < size; i++) {
        const f32 f = base == GL_BASE_FLOAT ? (f32)w->a[i + 1].d : 0;
        if (base == GL_BASE_FLOAT)
            memcpy(&v[i], &f, 4);
        else
            v[i] = w->a[i + 1].u;
    }
    set_vectors(w, gl, v, 1, size, base);
    return JS_UNDEFINED;
}

/**
 * Read the array of a uniform call into the arena: the part from an offset on, if one is given.
 * @param w (WCall*)
 * @param gl (GL*)
 * @param arg (int)
 * @param size (size_t)
 * @param base (u8)
 * @param count (size_t*)
 * @return (const u32*) NULL, with an error, when it has not a multiple of `size` numbers
 */
static const u32* array_arg(WCall* w, GL* gl, int arg, size_t size, u8 base, size_t* count) {
    const u64 skip  = gl->webgl2 ? w->a[arg + 1].ul : 0;
    const u32 limit = gl->webgl2 ? w->a[arg + 2].u : 0;
    const size_t n  = gl_numbers(&w->a[arg], NULL, 0, base);
    if (skip > n || limit > n - skip) {
        gl_error(gl, GL_INVALID_VALUE, "srcOffset or srcLength is too large");
        return NULL;
    }
    const size_t use = limit ? limit : n - skip;
    if (use < size || use % size) {
        gl_error(gl, GL_INVALID_VALUE, "invalid size");
        return NULL;
    }
    u32* v = arena_array(&w->ar, u32, n);
    gl_numbers(&w->a[arg], v, n, base);
    *count = use / size;
    return v + skip;
}

/**
 * Do uniform1fv to uniform4uiv.
 * @param w (WCall*)
 * @param size (int)
 * @param base (u8)
 * @return (JSValue)
 */
static JSValue uniform_array(WCall* w, int size, u8 base) {
    GL_BEGIN(JS_UNDEFINED);
    size_t count;
    if (!w->a[0].p)
        return JS_UNDEFINED;
    const u32* v = array_arg(w, gl, 1, (size_t)size, base, &count);
    if (v)
        set_vectors(w, gl, v, count, size, base);
    return JS_UNDEFINED;
}

/**
 * Do uniformMatrix2fv to uniformMatrix4x3fv.
 * @param w (WCall*)
 * @param cols (int)
 * @param rows (int)
 * @return (JSValue)
 */
static JSValue uniform_matrix(WCall* w, int cols, int rows) {
    GL_BEGIN(JS_UNDEFINED);
    size_t count;
    GLLocation* l = NULL;
    if (!w->a[0].p)
        return JS_UNDEFINED;
    const bool turn      = w->a[1].b;
    const u32* v         = array_arg(w, gl, 2, (size_t)(cols * rows), GL_BASE_FLOAT, &count);
    const GlslUniform* u = v ? uniform_arg(w, gl, &l) : NULL;
    if (!u)
        return JS_UNDEFINED;
    if (turn && !gl->webgl2) {
        gl_error(gl, GL_INVALID_VALUE, "transpose must be false");
        return JS_UNDEFINED;
    }
    if (u->base != GL_BASE_FLOAT || u->cols != cols || u->rows != rows ||
        (count > 1 && !u->array)) {
        gl_error(gl, GL_INVALID_OPERATION, "the uniform has another type or size");
        return JS_UNDEFINED;
    }
    for (i32 i = 0; i < (i32)MIN(count, (size_t)(u->size - l->element)); i++, v += cols * rows) {
        u32 one[16];
        for (int c = 0; c < cols; c++)
            for (int r = 0; r < rows; r++)
                one[c * rows + r] = turn ? v[r * cols + c] : v[c * rows + r];
        store(l->program, u, l->element + i, one);
    }
    return JS_UNDEFINED;
}

/* clang-format off */
#define VALUES(iface, name, size, base) \
    WEB_OP(iface, name) { return uniform_values(w, size, base); }
#define ARRAYS(iface, name, size, base) \
    WEB_OP(iface, name) { return uniform_array(w, size, base); }
#define MATRICES(iface, name, cols, rows) \
    WEB_OP(iface, name) { return uniform_matrix(w, cols, rows); }
/* clang-format on */

VALUES(WebGLRenderingContextBase, uniform1f, 1, GL_BASE_FLOAT)
VALUES(WebGLRenderingContextBase, uniform2f, 2, GL_BASE_FLOAT)
VALUES(WebGLRenderingContextBase, uniform3f, 3, GL_BASE_FLOAT)
VALUES(WebGLRenderingContextBase, uniform4f, 4, GL_BASE_FLOAT)
VALUES(WebGLRenderingContextBase, uniform1i, 1, GL_BASE_INT)
VALUES(WebGLRenderingContextBase, uniform2i, 2, GL_BASE_INT)
VALUES(WebGLRenderingContextBase, uniform3i, 3, GL_BASE_INT)
VALUES(WebGLRenderingContextBase, uniform4i, 4, GL_BASE_INT)
VALUES(WebGL2RenderingContextBase, uniform1ui, 1, GL_BASE_UINT)
VALUES(WebGL2RenderingContextBase, uniform2ui, 2, GL_BASE_UINT)
VALUES(WebGL2RenderingContextBase, uniform3ui, 3, GL_BASE_UINT)
VALUES(WebGL2RenderingContextBase, uniform4ui, 4, GL_BASE_UINT)
ARRAYS(WebGLRenderingContextOverloads, uniform1fv, 1, GL_BASE_FLOAT)
ARRAYS(WebGLRenderingContextOverloads, uniform2fv, 2, GL_BASE_FLOAT)
ARRAYS(WebGLRenderingContextOverloads, uniform3fv, 3, GL_BASE_FLOAT)
ARRAYS(WebGLRenderingContextOverloads, uniform4fv, 4, GL_BASE_FLOAT)
ARRAYS(WebGLRenderingContextOverloads, uniform1iv, 1, GL_BASE_INT)
ARRAYS(WebGLRenderingContextOverloads, uniform2iv, 2, GL_BASE_INT)
ARRAYS(WebGLRenderingContextOverloads, uniform3iv, 3, GL_BASE_INT)
ARRAYS(WebGLRenderingContextOverloads, uniform4iv, 4, GL_BASE_INT)
ARRAYS(WebGL2RenderingContextOverloads, uniform1fv, 1, GL_BASE_FLOAT)
ARRAYS(WebGL2RenderingContextOverloads, uniform2fv, 2, GL_BASE_FLOAT)
ARRAYS(WebGL2RenderingContextOverloads, uniform3fv, 3, GL_BASE_FLOAT)
ARRAYS(WebGL2RenderingContextOverloads, uniform4fv, 4, GL_BASE_FLOAT)
ARRAYS(WebGL2RenderingContextOverloads, uniform1iv, 1, GL_BASE_INT)
ARRAYS(WebGL2RenderingContextOverloads, uniform2iv, 2, GL_BASE_INT)
ARRAYS(WebGL2RenderingContextOverloads, uniform3iv, 3, GL_BASE_INT)
ARRAYS(WebGL2RenderingContextOverloads, uniform4iv, 4, GL_BASE_INT)
ARRAYS(WebGL2RenderingContextBase, uniform1uiv, 1, GL_BASE_UINT)
ARRAYS(WebGL2RenderingContextBase, uniform2uiv, 2, GL_BASE_UINT)
ARRAYS(WebGL2RenderingContextBase, uniform3uiv, 3, GL_BASE_UINT)
ARRAYS(WebGL2RenderingContextBase, uniform4uiv, 4, GL_BASE_UINT)
MATRICES(WebGLRenderingContextOverloads, uniformMatrix2fv, 2, 2)
MATRICES(WebGLRenderingContextOverloads, uniformMatrix3fv, 3, 3)
MATRICES(WebGLRenderingContextOverloads, uniformMatrix4fv, 4, 4)
MATRICES(WebGL2RenderingContextOverloads, uniformMatrix2fv, 2, 2)
MATRICES(WebGL2RenderingContextOverloads, uniformMatrix3fv, 3, 3)
MATRICES(WebGL2RenderingContextOverloads, uniformMatrix4fv, 4, 4)
MATRICES(WebGL2RenderingContextBase, uniformMatrix2x3fv, 2, 3)
MATRICES(WebGL2RenderingContextBase, uniformMatrix2x4fv, 2, 4)
MATRICES(WebGL2RenderingContextBase, uniformMatrix3x2fv, 3, 2)
MATRICES(WebGL2RenderingContextBase, uniformMatrix3x4fv, 3, 4)
MATRICES(WebGL2RenderingContextBase, uniformMatrix4x2fv, 4, 2)
MATRICES(WebGL2RenderingContextBase, uniformMatrix4x3fv, 4, 3)

WEB_OP(WebGLRenderingContextBase, getUniform) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p  = linked_arg(w, gl);
    const GLLocation* l = w->a[1].p;
    if (!p)
        return JS_NULL;
    if (l->program != p || l->links != p->links) {
        gl_error(gl, GL_INVALID_OPERATION, "location is not from this program");
        return JS_NULL;
    }
    const GlslUniform* u = &p->p->uniforms.p[l->index];
    const int stage      = u->at[0] >= 0 ? 0 : 1;
    const int n          = u->rows * u->cols;
    if (u->base == GL_BASE_SAMPLER)
        return js_int(p->units[stage][u->at[stage] + l->element]);
    const u8* from = p->mem[stage] + u->at[stage] +
                     l->element * (u->cols > 1 ? 16 * u->cols
                                   : u->array  ? 16
                                               : 0);
    u32 v[16];
    for (int c = 0; c < u->cols; c++)
        memcpy(v + c * u->rows, from + c * 16, (size_t)u->rows * 4);
    f32 f;
    memcpy(&f, v, 4);
    if (u->base == GL_BASE_BOOL) {
        JSValue all[4];
        for (int i = 0; i < n; i++)
            all[i] = js_bool(v[i]);
        return n == 1 ? all[0] : js_array(w->cx, all, (u32)n);
    }
    if (n == 1)
        return u->base == GL_BASE_FLOAT ? js_number((f64)f)
               : u->base == GL_BASE_INT ? js_int((i32)v[0])
                                        : js_number(v[0]);
    return js_typed_array(w->cx,
                          u->base == GL_BASE_FLOAT ? JS_F32
                          : u->base == GL_BASE_INT ? JS_I32
                                                   : JS_U32,
                          js_arraybuffer(w->cx, v, (size_t)n * 4), 0, (size_t)n);
}

/**
 * Tell the child what the uniforms are, if they changed.
 * @param gl (GL*)
 * @param p (GLProgram*)
 * @return (void)
 */
void gl_program_send(GL* gl, GLProgram* p) {
    f32 range[4] = {gl->range[0], gl->range[1], gl->range[1] - gl->range[0], 0};
    if (gl->sent_program == p && !p->changed)
        return;
    for (u32 i = 0; i < 2; i++) {
        memcpy(p->mem[i], range, sizeof range);
        gpu_put(gl->share->gpu, GPU_UNIFORMS, &(GpuUniforms){.stage = i}, sizeof(GpuUniforms),
                p->mem[i], (size_t)p->p->uniform_bytes[i]);
    }
    gl->sent_program = p;
    p->changed       = false;
}

WEB_OP(WebGL2RenderingContextBase, getUniformIndices) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = linked_arg(w, gl);
    if (!p)
        return JS_NULL;
    JSValue out = js_array(w->cx, NULL, 0);
    for (u32 i = 0; i < w->a[1].seq.n; i++) {
        int element;
        const int at = find_uniform(p->p, w->a[1].seq.v[i].s, &element);
        js_array_push(w->cx, out, js_number(at < 0 || element ? GL_INVALID_INDEX : (u32)at));
    }
    return out;
}

/**
 * Return one property of a uniform.
 * @param u (const GlslUniform*)
 * @param name (u32)
 * @return (JSValue)
 */
static JSValue uniform_property(const GlslUniform* u, u32 name) {
    switch (name) {
    case GL_UNIFORM_TYPE:
        return js_number(u->type);
    case GL_UNIFORM_SIZE:
        return js_int(u->size);
    case GL_UNIFORM_BLOCK_INDEX:
        return js_int(u->block);
    case GL_UNIFORM_OFFSET:
        return js_int(u->offset);
    case GL_UNIFORM_ARRAY_STRIDE:
        return js_int(u->array_stride);
    case GL_UNIFORM_MATRIX_STRIDE:
        return js_int(u->matrix_stride);
    case GL_UNIFORM_IS_ROW_MAJOR:
        return js_bool(u->row_major);
    default:
        return JS_UNDEFINED;
    }
}

WEB_OP(WebGL2RenderingContextBase, getActiveUniforms) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = linked_arg(w, gl);
    if (!p)
        return JS_NULL;
    JSValue out = js_array(w->cx, NULL, 0);
    for (u32 i = 0; i < w->a[1].seq.n; i++) {
        const u32 at = w->a[1].seq.v[i].u;
        if (at >= p->p->uniforms.n) {
            gl_error(gl, GL_INVALID_VALUE, "index out of range");
            return JS_NULL;
        }
        const JSValue v = uniform_property(&p->p->uniforms.p[at], U(2));
        if (js_is_undefined(v)) {
            gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
            return JS_NULL;
        }
        js_array_push(w->cx, out, v);
    }
    return out;
}

WEB_OP(WebGL2RenderingContextBase, getUniformBlockIndex) {
    GL_BEGIN(js_number(GL_INVALID_INDEX));
    const GLProgram* p = linked_arg(w, gl);
    for (size_t i = 0; p && i < p->p->blocks.n; i++)
        if (str_eq(p->p->blocks.p[i].name, w->a[1].s))
            return js_number((f64)i);
    return js_number(GL_INVALID_INDEX);
}

WEB_OP(WebGL2RenderingContextBase, getActiveUniformBlockName) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = linked_arg(w, gl);
    if (p && U(1) < p->p->blocks.n)
        return web_str(w->w, p->p->blocks.p[U(1)].name);
    if (p)
        gl_error(gl, GL_INVALID_VALUE, "index out of range");
    return JS_NULL;
}

WEB_OP(WebGL2RenderingContextBase, getActiveUniformBlockParameter) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = linked_arg(w, gl);
    if (!p)
        return JS_NULL;
    if (U(1) >= p->p->blocks.n) {
        gl_error(gl, GL_INVALID_VALUE, "index out of range");
        return JS_NULL;
    }
    const GlslBlock* b = &p->p->blocks.p[U(1)];
    VEC(u32) in        = {0};
    for (size_t i = 0; i < p->p->uniforms.n; i++)
        if (p->p->uniforms.p[i].block == (i32)U(1))
            vec_push(&in, (u32)i);
    JSValue v = JS_UNDEFINED;
    switch (U(2)) {
    case GL_UNIFORM_BLOCK_BINDING:
        v = js_number(p->block_at[U(1)]);
        break;
    case GL_UNIFORM_BLOCK_DATA_SIZE:
        v = js_int(b->size);
        break;
    case GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS:
        v = js_int((i32)in.n);
        break;
    case GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES:
        v = js_typed_array(w->cx, JS_U32, js_arraybuffer(w->cx, in.p, in.n * 4), 0, in.n);
        break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER:
        v = js_bool(b->slot[0] >= 0);
        break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER:
        v = js_bool(b->slot[1] >= 0);
        break;
    default:
        gl_error(gl, GL_INVALID_ENUM, "invalid parameter name");
        v = JS_NULL;
    }
    vec_free(&in);
    return v;
}

WEB_OP(WebGL2RenderingContextBase, uniformBlockBinding) {
    GL_BEGIN(JS_UNDEFINED);
    GLProgram* p = linked_arg(w, gl);
    if (!p)
        return JS_UNDEFINED;
    if (U(1) >= p->p->blocks.n || U(2) >= GLSL_BLOCKS * 2) {
        gl_error(gl, GL_INVALID_VALUE, "index out of range");
        return JS_UNDEFINED;
    }
    p->block_at[U(1)] = U(2);
    gl->dirty_blocks  = true;
    return JS_UNDEFINED;
}

WEB_OP(WebGL2RenderingContextBase, getTransformFeedbackVarying) {
    GL_BEGIN(JS_NULL);
    const GLProgram* p = linked_arg(w, gl);
    if (p && U(1) < p->p->feedback.n) {
        const GlslFeedback* f = &p->p->feedback.p[U(1)];
        return info(w->w, f->name, f->type, f->size);
    }
    if (p)
        gl_error(gl, GL_INVALID_VALUE, "index out of range");
    return JS_NULL;
}
