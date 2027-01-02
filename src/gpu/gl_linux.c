#include "gl.h"
#include "budget.h"
#include <dlfcn.h>
#include <stdio.h>

Gl gl;

static Chip* g_chip;
static bool g_rough;
static u32 g_lacks;

/**
 * Load one name from a library; false when it is missing.
 * @param lib (void*)
 * @param to (void*)
 * @param name (const char*)
 * @return (bool)
 */
static bool load_one(void* lib, void* to, const char* name) {
    void* p = dlsym(lib, name);
    memcpy(to, &p, sizeof p);
    return p != NULL;
}

/**
 * Open the first library of a list that is there.
 * @param names (const char* const*)
 * @return (void*)
 */
static void* open_lib(const char* const* names) {
    for (size_t i = 0; names[i]; i++) {
        void* lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (lib)
            return lib;
    }
    return NULL;
}

/**
 * Load a call by its name, or else by the other name that it has.
 * @param lib (void*)
 * @param to (void*)
 * @param name (const char*)
 * @param other (const char*)
 * @return (void)
 */
static void load_either(void* lib, void* to, const char* name, const char* other) {
    if (!load_one(lib, to, name))
        load_one(lib, to, other);
}

typedef struct Name {
    void* to;
    const char* name;
} Name;

/**
 * Load all names of a table from a library; false when one is missing.
 * @param lib (void*)
 * @param list (const Name*)
 * @param n (size_t)
 * @return (bool)
 */
static bool load_all(void* lib, const Name* list, size_t n) {
    bool ok = true;
    for (size_t i = 0; i < n; i++)
        ok &= load_one(lib, list[i].to, list[i].name);
    return ok;
}

/**
 * Load the calls that set uniforms, which differ by size only.
 * @param gles (void*)
 * @return (bool)
 */
static bool load_uniforms(void* gles) {
    char name[32];
    bool ok = true;
    for (int i = 0; i < 4; i++) {
        snprintf(name, sizeof name, "glUniform%dfv", i + 1);
        ok &= load_one(gles, &gl.uniform_fv[i], name);
        snprintf(name, sizeof name, "glUniform%div", i + 1);
        ok &= load_one(gles, &gl.uniform_iv[i], name);
        snprintf(name, sizeof name, "glUniform%duiv", i + 1);
        ok &= load_one(gles, &gl.uniform_uiv[i], name);
    }
    for (int cols = 2; cols <= 4; cols++)
        for (int rows = 2; rows <= 4; rows++) {
            if (cols == rows)
                snprintf(name, sizeof name, "glUniformMatrix%dfv", cols);
            else
                snprintf(name, sizeof name, "glUniformMatrix%dx%dfv", cols, rows);
            ok &= load_one(gles, &gl.uniform_matrix[cols - 2][rows - 2], name);
        }
    return ok;
}

/**
 * Load the calls that mark work and wait for a mark.
 * @param gles (void*)
 * @return (bool)
 */
static bool load_marks(void* gles) {
    static const Name calls[] = {{&gl.flush, "glFlush"},
                                 {&gl.fence_sync, "glFenceSync"},
                                 {&gl.client_wait_sync, "glClientWaitSync"},
                                 {&gl.delete_sync, "glDeleteSync"}};
    return load_all(gles, calls, ARRAY_LEN(calls));
}

/**
 * Load EGL and OpenGL ES 3, or leave the table empty.
 * @return (bool)
 */
static bool load_gl(void) {
    static const char* const egl_names[]  = {"libEGL.so.1", "libEGL.so", NULL};
    static const char* const gles_names[] = {"libGLESv2.so.2", "libGLESv2.so", "libGLESv3.so",
                                             NULL};
    static const Name egl_calls[]         = {{&gl.get_display, "eglGetDisplay"},
                                             {&gl.initialize, "eglInitialize"},
                                             {&gl.bind_api, "eglBindAPI"},
                                             {&gl.choose_config, "eglChooseConfig"},
                                             {&gl.create_pbuffer, "eglCreatePbufferSurface"},
                                             {&gl.create_context, "eglCreateContext"},
                                             {&gl.make_current, "eglMakeCurrent"}};
    static const Name calls[] = {{&gl.gen_textures, "glGenTextures"},
                                 {&gl.delete_textures, "glDeleteTextures"},
                                 {&gl.bind_texture, "glBindTexture"},
                                 {&gl.active_texture, "glActiveTexture"},
                                 {&gl.tex_storage_2d, "glTexStorage2D"},
                                 {&gl.tex_storage_3d, "glTexStorage3D"},
                                 {&gl.tex_sub_image_2d, "glTexSubImage2D"},
                                 {&gl.tex_sub_image_3d, "glTexSubImage3D"},
                                 {&gl.compressed_sub_2d, "glCompressedTexSubImage2D"},
                                 {&gl.compressed_sub_3d, "glCompressedTexSubImage3D"},
                                 {&gl.tex_parameter_i, "glTexParameteri"},
                                 {&gl.generate_mipmap, "glGenerateMipmap"},
                                 {&gl.gen_samplers, "glGenSamplers"},
                                 {&gl.bind_sampler, "glBindSampler"},
                                 {&gl.sampler_i, "glSamplerParameteri"},
                                 {&gl.sampler_f, "glSamplerParameterf"},
                                 {&gl.gen_framebuffers, "glGenFramebuffers"},
                                 {&gl.bind_framebuffer, "glBindFramebuffer"},
                                 {&gl.framebuffer_texture_2d, "glFramebufferTexture2D"},
                                 {&gl.framebuffer_layer, "glFramebufferTextureLayer"},
                                 {&gl.framebuffer_renderbuffer, "glFramebufferRenderbuffer"},
                                 {&gl.draw_buffers, "glDrawBuffers"},
                                 {&gl.read_buffer, "glReadBuffer"},
                                 {&gl.gen_renderbuffers, "glGenRenderbuffers"},
                                 {&gl.delete_renderbuffers, "glDeleteRenderbuffers"},
                                 {&gl.bind_renderbuffer, "glBindRenderbuffer"},
                                 {&gl.renderbuffer_storage_ms, "glRenderbufferStorageMultisample"},
                                 {&gl.blit_framebuffer, "glBlitFramebuffer"},
                                 {&gl.viewport, "glViewport"},
                                 {&gl.scissor, "glScissor"},
                                 {&gl.enable, "glEnable"},
                                 {&gl.disable, "glDisable"},
                                 {&gl.clear_fv, "glClearBufferfv"},
                                 {&gl.clear_iv, "glClearBufferiv"},
                                 {&gl.clear_uiv, "glClearBufferuiv"},
                                 {&gl.color_mask, "glColorMask"},
                                 {&gl.depth_mask, "glDepthMask"},
                                 {&gl.stencil_mask, "glStencilMask"},
                                 {&gl.stencil_mask_face, "glStencilMaskSeparate"},
                                 {&gl.stencil_func_face, "glStencilFuncSeparate"},
                                 {&gl.stencil_op_face, "glStencilOpSeparate"},
                                 {&gl.polygon_offset, "glPolygonOffset"},
                                 {&gl.read_pixels, "glReadPixels"},
                                 {&gl.pixel_store_i, "glPixelStorei"},
                                 {&gl.gen_buffers, "glGenBuffers"},
                                 {&gl.delete_buffers, "glDeleteBuffers"},
                                 {&gl.bind_buffer, "glBindBuffer"},
                                 {&gl.bind_buffer_range, "glBindBufferRange"},
                                 {&gl.buffer_data, "glBufferData"},
                                 {&gl.buffer_sub_data, "glBufferSubData"},
                                 {&gl.copy_buffer, "glCopyBufferSubData"},
                                 {&gl.map_buffer, "glMapBufferRange"},
                                 {&gl.unmap_buffer, "glUnmapBuffer"},
                                 {&gl.create_shader, "glCreateShader"},
                                 {&gl.shader_source, "glShaderSource"},
                                 {&gl.compile_shader, "glCompileShader"},
                                 {&gl.get_shader_iv, "glGetShaderiv"},
                                 {&gl.get_shader_log, "glGetShaderInfoLog"},
                                 {&gl.delete_shader, "glDeleteShader"},
                                 {&gl.create_program, "glCreateProgram"},
                                 {&gl.attach_shader, "glAttachShader"},
                                 {&gl.bind_attrib, "glBindAttribLocation"},
                                 {&gl.feedback_varyings, "glTransformFeedbackVaryings"},
                                 {&gl.link_program, "glLinkProgram"},
                                 {&gl.get_program_iv, "glGetProgramiv"},
                                 {&gl.get_program_log, "glGetProgramInfoLog"},
                                 {&gl.use_program, "glUseProgram"},
                                 {&gl.delete_program, "glDeleteProgram"},
                                 {&gl.block_index, "glGetUniformBlockIndex"},
                                 {&gl.block_binding, "glUniformBlockBinding"},
                                 {&gl.uniform_location, "glGetUniformLocation"},
                                 {&gl.enable_attrib, "glEnableVertexAttribArray"},
                                 {&gl.disable_attrib, "glDisableVertexAttribArray"},
                                 {&gl.attrib_pointer, "glVertexAttribPointer"},
                                 {&gl.attrib_ipointer, "glVertexAttribIPointer"},
                                 {&gl.attrib_divisor, "glVertexAttribDivisor"},
                                 {&gl.attrib_4fv, "glVertexAttrib4fv"},
                                 {&gl.attrib_i4iv, "glVertexAttribI4iv"},
                                 {&gl.attrib_i4uiv, "glVertexAttribI4uiv"},
                                 {&gl.draw_arrays, "glDrawArraysInstanced"},
                                 {&gl.draw_elements, "glDrawElementsInstanced"},
                                 {&gl.begin_feedback, "glBeginTransformFeedback"},
                                 {&gl.end_feedback, "glEndTransformFeedback"},
                                 {&gl.gen_queries, "glGenQueries"},
                                 {&gl.delete_queries, "glDeleteQueries"},
                                 {&gl.begin_query, "glBeginQuery"},
                                 {&gl.end_query, "glEndQuery"},
                                 {&gl.query_uiv, "glGetQueryObjectuiv"},
                                 {&gl.finish, "glFinish"},
                                 {&gl.get_integer, "glGetIntegerv"},
                                 {&gl.get_string, "glGetString"},
                                 {&gl.get_error, "glGetError"},
                                 {&gl.depth_func, "glDepthFunc"},
                                 {&gl.cull_face, "glCullFace"},
                                 {&gl.front_face, "glFrontFace"},
                                 {&gl.depth_range, "glDepthRangef"},
                                 {&gl.blend_func_separate, "glBlendFuncSeparate"},
                                 {&gl.blend_equation_separate, "glBlendEquationSeparate"},
                                 {&gl.blend_color, "glBlendColor"}};
    void* egl                 = open_lib(egl_names);
    void* gles                = open_lib(gles_names);
    if (!egl || !gles)
        return false;
    load_either(egl, &gl.get_platform_display, "eglGetPlatformDisplayEXT", "eglGetPlatformDisplay");
    load_either(gles, &gl.copy_image, "glCopyImageSubData", "glCopyImageSubDataEXT");
    load_either(gles, &gl.color_maski, "glColorMaski", "glColorMaskiEXT");
    return load_all(egl, egl_calls, ARRAY_LEN(egl_calls)) &&
           load_all(gles, calls, ARRAY_LEN(calls)) && load_uniforms(gles) && load_marks(gles);
}

/**
 * Tell whether a list of names that spaces keep apart has one.
 * @param list (const char*)
 * @param name (const char*)
 * @return (bool)
 */
static bool listed(const char* list, const char* name) {
    const size_t n = strlen(name);
    for (const char* at = list; (at = strstr(at, name)) != NULL; at += n)
        if ((at == list || at[-1] == ' ') && (!at[n] || at[n] == ' '))
            return true;
    return false;
}

/**
 * Return what a chip with these extensions cannot do of what WebGL offers.
 * @param extensions (const char*) of OpenGL ES
 * @return (u32) GPU_NO_ flags
 */
u32 gl_lacks(const char* extensions) {
    static const struct {
        const char* name;
        u32 gives;
    } all[] = {{"GL_EXT_color_buffer_float", GPU_NO_FLOAT_TARGETS | GPU_NO_HALF_TARGETS},
               {"GL_EXT_color_buffer_half_float", GPU_NO_HALF_TARGETS},
               {"GL_EXT_float_blend", GPU_NO_FLOAT_BLEND},
               {"GL_OES_texture_float_linear", GPU_NO_FLOAT_LINEAR},
               {"GL_EXT_texture_filter_anisotropic", GPU_NO_ANISOTROPY},
               {"GL_EXT_texture_compression_s3tc", GPU_NO_S3TC},
               {"GL_EXT_texture_compression_s3tc_srgb", GPU_NO_S3TC_SRGB},
               {"GL_EXT_texture_compression_rgtc", GPU_NO_RGTC},
               {"GL_EXT_texture_compression_bptc", GPU_NO_BPTC}};

    u32 lacks = GPU_NO_ALL;
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (listed(extensions, all[i].name))
            lacks &= ~all[i].gives;
    return lacks;
}

/**
 * Open a display that needs no window.
 * @return (EglDisplay)
 */
static EglDisplay open_display(void) {
    EglDisplay d = NULL;
    if (gl.get_platform_display)
        d = gl.get_platform_display(EGL_PLATFORM_SURFACELESS_MESA_, NULL, NULL);
    if (!d && gl.get_display)
        d = gl.get_display(NULL);
    return d;
}

/**
 * Make a context that can draw into a buffer of its own; one that checks its bounds if it can.
 * @param c (Chip*)
 * @return (bool)
 */
static bool open_context(Chip* c) {
    const EglInt cfg[]    = {EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_,
                             EGL_RENDERABLE_,   EGL_OPENGL_ES3_BIT_,
                             EGL_RED_SIZE_,     8,
                             EGL_GREEN_SIZE_,   8,
                             EGL_BLUE_SIZE_,    8,
                             EGL_ALPHA_SIZE_,   8,
                             EGL_NONE_};
    const EglInt pb[]     = {EGL_WIDTH_, 1, EGL_HEIGHT_, 1, EGL_NONE_};
    const EglInt robust[] = {EGL_CONTEXT_MAJOR_, 3, EGL_CONTEXT_ROBUST_, 1, EGL_NONE_};
    const EglInt plain[]  = {EGL_CONTEXT_MAJOR_, 3, EGL_NONE_};
    EglConfig conf        = NULL;
    EglInt n              = 0;
    c->display            = open_display();
    if (!c->display || !gl.initialize(c->display, NULL, NULL) || !gl.bind_api(EGL_OPENGL_ES_API_) ||
        !gl.choose_config(c->display, cfg, &conf, 1, &n) || n < 1)
        return false;
    c->surface = gl.create_pbuffer(c->display, conf, pb);
    c->context = gl.create_context(c->display, conf, NULL, robust);
    if (!c->context)
        c->context = gl.create_context(c->display, conf, NULL, plain);
    return c->surface && c->context &&
           gl.make_current(c->display, c->surface, c->surface, c->context);
}

/**
 * Open the chip with a software driver to fall back on; llvmpipe, which the sandbox stops, is none.
 * @param driver (const char*) of Gallium
 * @return (void)
 */
void gl_open_chip(const char* driver) {
    setenv("GALLIUM_DRIVER", driver, 1);
    setenv("GALLIUM_NOSSE", "1", 1);
    g_chip = xcalloc(1, sizeof *g_chip);
    if (!load_gl() || !open_context(g_chip))
        return;
    const char* name = (const char*)gl.get_string(GL_RENDERER_);
    if (!name || strstr(name, "llvmpipe")) {
        g_chip->context = NULL;
        return;
    }
    g_rough = strstr(name, "softpipe") != NULL;
    gl.get_integer(GL_MAX_SAMPLES_, &gl.most_samples);
    gl.get_integer(GL_MAX_DRAW_BUFFERS_, &gl.most_draws);
    const char* extensions = (const char*)gl.get_string(GL_EXTENSIONS_);
    g_lacks                = gl_lacks(extensions ? extensions : "");
    gl.gen_framebuffers(1, &g_chip->fbo);
    gl.gen_framebuffers(1, &g_chip->read_fbo);
    gl.gen_framebuffers(1, &g_chip->draw_fbo);
    gl.gen_buffers(1, &g_chip->indices);
    gl.gen_samplers(2 * GLSL_SAMPLERS, g_chip->samplers);
    gl.pixel_store_i(GL_UNPACK_ALIGNMENT_, 1);
    gl.pixel_store_i(GL_PACK_ALIGNMENT_, 1);
    gl.disable(GL_DITHER_);
}

/**
 * Open the chip before the sandbox closes; Mesa is told to make no code: softpipe and no SSE.
 * @return (void)
 */
void gpu_before(void) { gl_open_chip("softpipe"); }

/**
 * Tell whether several samples are drawn where a context asks for them; softpipe draws one.
 * @return (bool)
 */
bool chip_smooth(void) { return !g_rough && gl.most_samples > 1; }

/**
 * Tell what the chip cannot do of what WebGL offers.
 * @return (u32)
 */
u32 chip_lacks(void) { return g_lacks; }

/**
 * Return the time for a budget.
 * @param ud (void*)
 * @return (f64) ms
 */
static f64 timed_now(void* ud) { return now_ms(); }

typedef struct Mark {
    Chip* chip;
    void* sync;
} Mark;

/**
 * Give the chip what was asked of it, with a mark behind it.
 * @param ud (void*) Mark
 * @return (void*) the mark
 */
static void* timed_commit(void* ud) {
    Mark* m = ud;
    m->sync = gl.fence_sync(GL_SYNC_COMMANDS_COMPLETE_, 0);
    gl.flush();
    return m->sync;
}

/**
 * Wait a millisecond for the chip to reach a mark.
 * @param ud (void*)
 * @param piece (void*) the mark
 * @return (GpuPiece)
 */
static GpuPiece timed_look(void* ud, void* piece) {
    const GlEnum is = gl.client_wait_sync(piece, GL_SYNC_FLUSH_, 1000000);
    if (is == GL_TIMEOUT_EXPIRED_)
        return GPU_PIECE_RUNS;
    return is == GL_WAIT_FAILED_ ? GPU_PIECE_FAILED : GPU_PIECE_DONE;
}

/**
 * Tell the browser that this process still works; looking has already waited.
 * @param ud (void*) Mark
 * @return (void)
 */
static void timed_nap(void* ud) { chip_alive(((Mark*)ud)->chip); }

/**
 * Wait for what the chip was given, no longer than work may take; drawing on the processor gets
 * longer. A chip cannot be made to stop: what is late ends the context.
 * @param c (Chip*)
 * @return (void)
 */
void chip_gl_wait(Chip* c) {
    enum { ROUGH_TIMES = 7 };

    if (!c->unwaited || c->lost)
        return;
    c->unwaited          = 0;
    Mark mark            = {.chip = c};
    const GpuTimed timed = {&mark, timed_now, timed_commit, timed_look, timed_nap};
    GpuBudget b;
    gpu_budget_start(&b, &timed, g_rough ? c->most_ms * ROUGH_TIMES : c->most_ms);
    if (!gpu_budget_piece(&b)) {
        chip_say(c, "the chip took too long");
        c->lost = true;
        c->slow = b.late;
    }
    if (mark.sync)
        gl.delete_sync(mark.sync);
}

/**
 * Empty the object of a number before the number is taken again.
 * @param c (Chip*)
 * @param number (u32)
 * @return (void)
 */
void chip_drop(Chip* c, u32 number) {
    Thing* t = &c->things.p[number];
    if (t->kind == THING_BUFFER && t->name)
        gl.delete_buffers(1, &t->name);
    if (t->kind == THING_TEXTURE && t->name)
        gl.delete_textures(1, &t->name);
    if (t->kind == THING_TEXTURE && t->extra)
        gl.delete_renderbuffers(1, &t->extra);
    if (t->kind == THING_QUERY && t->queries.n)
        gl.delete_queries((GlSize)t->queries.n, t->queries.p);
    if (t->kind == THING_PROGRAM && t->name)
        gl.delete_program(t->name);
    for (u32 i = 0; i < t->nuniform; i++)
        free(t->uniforms[i].name);
    free(t->uniforms);
    free(t->depth);
    vec_free(&t->queries);
    *t = (Thing){0};
}

/**
 * Do one command.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @param next (const u8*)
 * @param end (const u8*)
 * @return (void)
 */
void chip_perform(Chip* c, const GpuHead* h, const u8* data, const u8* next, const u8* end) {
    enum { MOST_UNWAITED = 16 };

    const u32 op = h->op;
    if (op == GPU_BUFFER_READ || op == GPU_TEXTURE_READ || op == GPU_QUERY_READ)
        chip_gl_wait(c);
    if (c->lost)
        return;
    if (h->op == GPU_WORK)
        chip_run_commands(c, data, h->ndata, true);
    else if (h->op == GPU_QUERY)
        chip_query_new(c, (const void*)h);
    else if (h->op == GPU_QUERY_READ)
        chip_query_read(c, (const void*)h);
    else
        chip_command(c, h, data);
    if ((op == GPU_DRAW || op == GPU_CLEAR || op == GPU_TEXTURE_DRAW || op == GPU_RESOLVE ||
         op == GPU_MIPMAPS || op == GPU_TEXTURE_COPY) &&
        ++c->unwaited >= MOST_UNWAITED)
        chip_gl_wait(c);
}

/**
 * Map a room that came.
 * @param c (Chip*)
 * @param m (const GpuRoom*)
 * @return (bool)
 */
bool chip_take_room(Chip* c, const GpuRoom* m) {
    IpcShm* s = m->out ? &c->out : &c->in;
    ipc_shm_free(s);
    return ipc_shm_open(s, &m->memory, m->out);
}

/**
 * Hand out the chip that was opened before the sandbox closed.
 * @return (Chip*)
 */
Chip* chip_open(void) {
    g_chip->lost = !g_chip->context;
    return g_chip;
}

/**
 * Do a batch of commands.
 * @param c (Chip*)
 * @param run (const GpuRun*)
 * @return (void)
 */
void chip_batch(Chip* c, const GpuRun* run) {
    if (c->lost)
        return;
    const size_t n = (size_t)MIN(run->bytes, c->in.n);
    c->own.n       = 0;
    buf_put(&c->own, c->in.p, n);
    chip_run_commands(c, (const u8*)c->own.p, n, false);
    chip_gl_wait(c);
    if (!c->lost)
        gl.finish();
    c->spent = 0;
}
