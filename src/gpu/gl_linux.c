#include "gl.h"
#include <dlfcn.h>

Gl gl;

static Chip* g_chip;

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
 * Load EGL and OpenGL ES, or leave the table empty.
 * @return (bool)
 */
static bool load_gl(void) {
    static const char* const egl_names[]  = {"libEGL.so.1", "libEGL.so", NULL};
    static const char* const gles_names[] = {"libGLESv2.so.2", "libGLESv2.so", "libGLESv3.so",
                                             NULL};
    void* egl                             = open_lib(egl_names);
    void* gles                            = open_lib(gles_names);
    bool ok                               = egl && gles;
    if (!ok)
        return false;
    ok &= load_one(egl, &gl.get_display, "eglGetDisplay");
    load_one(egl, &gl.get_platform_display, "eglGetPlatformDisplayEXT");
    if (!gl.get_platform_display)
        load_one(egl, &gl.get_platform_display, "eglGetPlatformDisplay");
    ok &= load_one(egl, &gl.initialize, "eglInitialize");
    ok &= load_one(egl, &gl.bind_api, "eglBindAPI");
    ok &= load_one(egl, &gl.choose_config, "eglChooseConfig");
    ok &= load_one(egl, &gl.create_pbuffer, "eglCreatePbufferSurface");
    ok &= load_one(egl, &gl.create_context, "eglCreateContext");
    ok &= load_one(egl, &gl.make_current, "eglMakeCurrent");
    ok &= load_one(gles, &gl.gen_textures, "glGenTextures");
    ok &= load_one(gles, &gl.delete_textures, "glDeleteTextures");
    ok &= load_one(gles, &gl.bind_texture, "glBindTexture");
    ok &= load_one(gles, &gl.tex_image_2d, "glTexImage2D");
    ok &= load_one(gles, &gl.tex_sub_image_2d, "glTexSubImage2D");
    ok &= load_one(gles, &gl.tex_parameter_i, "glTexParameteri");
    ok &= load_one(gles, &gl.gen_framebuffers, "glGenFramebuffers");
    ok &= load_one(gles, &gl.delete_framebuffers, "glDeleteFramebuffers");
    ok &= load_one(gles, &gl.bind_framebuffer, "glBindFramebuffer");
    ok &= load_one(gles, &gl.framebuffer_texture_2d, "glFramebufferTexture2D");
    ok &= load_one(gles, &gl.gen_renderbuffers, "glGenRenderbuffers");
    ok &= load_one(gles, &gl.delete_renderbuffers, "glDeleteRenderbuffers");
    ok &= load_one(gles, &gl.bind_renderbuffer, "glBindRenderbuffer");
    ok &= load_one(gles, &gl.renderbuffer_storage, "glRenderbufferStorage");
    load_one(gles, &gl.renderbuffer_storage_ms, "glRenderbufferStorageMultisample");
    ok &= load_one(gles, &gl.framebuffer_renderbuffer, "glFramebufferRenderbuffer");
    ok &= load_one(gles, &gl.check_framebuffer, "glCheckFramebufferStatus");
    ok &= load_one(gles, &gl.viewport, "glViewport");
    ok &= load_one(gles, &gl.scissor, "glScissor");
    ok &= load_one(gles, &gl.enable, "glEnable");
    ok &= load_one(gles, &gl.disable, "glDisable");
    ok &= load_one(gles, &gl.clear_color, "glClearColor");
    ok &= load_one(gles, &gl.clear_depth, "glClearDepthf");
    ok &= load_one(gles, &gl.clear_stencil, "glClearStencil");
    ok &= load_one(gles, &gl.clear, "glClear");
    ok &= load_one(gles, &gl.color_mask, "glColorMask");
    ok &= load_one(gles, &gl.depth_mask, "glDepthMask");
    ok &= load_one(gles, &gl.stencil_mask, "glStencilMask");
    ok &= load_one(gles, &gl.read_pixels, "glReadPixels");
    ok &= load_one(gles, &gl.pixel_store_i, "glPixelStorei");
    load_one(gles, &gl.blit_framebuffer, "glBlitFramebuffer");
    ok &= load_one(gles, &gl.gen_buffers, "glGenBuffers");
    ok &= load_one(gles, &gl.delete_buffers, "glDeleteBuffers");
    ok &= load_one(gles, &gl.bind_buffer, "glBindBuffer");
    ok &= load_one(gles, &gl.buffer_data, "glBufferData");
    ok &= load_one(gles, &gl.buffer_sub_data, "glBufferSubData");
    ok &= load_one(gles, &gl.create_shader, "glCreateShader");
    ok &= load_one(gles, &gl.shader_source, "glShaderSource");
    ok &= load_one(gles, &gl.compile_shader, "glCompileShader");
    ok &= load_one(gles, &gl.get_shader_iv, "glGetShaderiv");
    ok &= load_one(gles, &gl.get_shader_log, "glGetShaderInfoLog");
    ok &= load_one(gles, &gl.delete_shader, "glDeleteShader");
    ok &= load_one(gles, &gl.create_program, "glCreateProgram");
    ok &= load_one(gles, &gl.attach_shader, "glAttachShader");
    ok &= load_one(gles, &gl.bind_attrib, "glBindAttribLocation");
    ok &= load_one(gles, &gl.link_program, "glLinkProgram");
    ok &= load_one(gles, &gl.get_program_iv, "glGetProgramiv");
    ok &= load_one(gles, &gl.get_program_log, "glGetProgramInfoLog");
    ok &= load_one(gles, &gl.use_program, "glUseProgram");
    ok &= load_one(gles, &gl.delete_program, "glDeleteProgram");
    ok &= load_one(gles, &gl.uniform_location, "glGetUniformLocation");
    ok &= load_one(gles, &gl.uniform_1i, "glUniform1i");
    ok &= load_one(gles, &gl.uniform_1fv, "glUniform1fv");
    ok &= load_one(gles, &gl.uniform_2fv, "glUniform2fv");
    ok &= load_one(gles, &gl.uniform_3fv, "glUniform3fv");
    ok &= load_one(gles, &gl.uniform_4fv, "glUniform4fv");
    ok &= load_one(gles, &gl.uniform_1iv, "glUniform1iv");
    ok &= load_one(gles, &gl.uniform_2iv, "glUniform2iv");
    ok &= load_one(gles, &gl.uniform_3iv, "glUniform3iv");
    ok &= load_one(gles, &gl.uniform_4iv, "glUniform4iv");
    ok &= load_one(gles, &gl.uniform_matrix_2fv, "glUniformMatrix2fv");
    ok &= load_one(gles, &gl.uniform_matrix_3fv, "glUniformMatrix3fv");
    ok &= load_one(gles, &gl.uniform_matrix_4fv, "glUniformMatrix4fv");
    ok &= load_one(gles, &gl.enable_attrib, "glEnableVertexAttribArray");
    ok &= load_one(gles, &gl.disable_attrib, "glDisableVertexAttribArray");
    ok &= load_one(gles, &gl.attrib_pointer, "glVertexAttribPointer");
    load_one(gles, &gl.attrib_divisor, "glVertexAttribDivisor");
    ok &= load_one(gles, &gl.attrib_4fv, "glVertexAttrib4fv");
    ok &= load_one(gles, &gl.draw_arrays, "glDrawArrays");
    ok &= load_one(gles, &gl.draw_elements, "glDrawElements");
    load_one(gles, &gl.draw_arrays_inst, "glDrawArraysInstanced");
    load_one(gles, &gl.draw_elements_inst, "glDrawElementsInstanced");
    ok &= load_one(gles, &gl.finish, "glFinish");
    ok &= load_one(gles, &gl.depth_func, "glDepthFunc");
    ok &= load_one(gles, &gl.cull_face, "glCullFace");
    ok &= load_one(gles, &gl.front_face, "glFrontFace");
    ok &= load_one(gles, &gl.depth_range, "glDepthRangef");
    ok &= load_one(gles, &gl.blend_func_separate, "glBlendFuncSeparate");
    ok &= load_one(gles, &gl.blend_equation_separate, "glBlendEquationSeparate");
    ok &= load_one(gles, &gl.blend_color, "glBlendColor");
    ok &= load_one(gles, &gl.get_string, "glGetString");
    return ok;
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
 * Make a context that can draw into a buffer of its own.
 * @param c (Chip*)
 * @return (bool)
 */
static bool open_context(Chip* c) {
    const EglInt cfg[]  = {EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_,
                           EGL_RENDERABLE_,   EGL_OPENGL_ES2_BIT_,
                           EGL_RED_SIZE_,     8,
                           EGL_GREEN_SIZE_,   8,
                           EGL_BLUE_SIZE_,    8,
                           EGL_ALPHA_SIZE_,   8,
                           EGL_NONE_};
    const EglInt pb[]   = {EGL_WIDTH_, 1, EGL_HEIGHT_, 1, EGL_NONE_};
    const EglInt ctx3[] = {EGL_CONTEXT_MAJOR_, 3, EGL_NONE_};
    const EglInt ctx2[] = {EGL_CONTEXT_MAJOR_, 2, EGL_NONE_};
    EglConfig conf      = NULL;
    EglInt n            = 0;
    c->display          = open_display();
    if (!c->display || !gl.initialize(c->display, NULL, NULL) || !gl.bind_api(EGL_OPENGL_ES_API_) ||
        !gl.choose_config(c->display, cfg, &conf, 1, &n) || n < 1)
        return false;
    c->surface = gl.create_pbuffer(c->display, conf, pb);
    c->context = gl.create_context(c->display, conf, NULL, ctx3);
    c->gles3   = c->context != NULL;
    if (!c->context)
        c->context = gl.create_context(c->display, conf, NULL, ctx2);
    return c->surface && c->context &&
           gl.make_current(c->display, c->surface, c->surface, c->context);
}

/**
 * Load OpenGL ES and open the chip before the sandbox closes.
 * @return (void)
 */
void gpu_before(void) {
    g_chip = xcalloc(1, sizeof *g_chip);
    if (!load_gl() || !open_context(g_chip))
        return;
    gl.gen_framebuffers(1, &g_chip->fbo);
    gl.gen_framebuffers(1, &g_chip->read_fbo);
    gl.pixel_store_i(GL_UNPACK_ALIGNMENT_, 1);
    gl.pixel_store_i(GL_PACK_ALIGNMENT_, 1);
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
    if (t->kind == THING_PROGRAM && t->name)
        gl.delete_program(t->name);
    for (u32 i = 0; i < t->nuniform; i++)
        free(t->uniforms[i].name);
    free(t->uniforms);
    *t = (Thing){0};
}

/**
 * Lower the limits of work; they never rise.
 * @param c (Chip*)
 * @param g (const GpuLimit*)
 * @return (void)
 */
static void lower_limits(Chip* c, const GpuLimit* g) {
    c->most_draw   = MIN(c->most_draw, g->draw);
    c->most_submit = MIN(c->most_submit, g->submit);
    if (g->ms)
        c->most_ms = MIN(c->most_ms, (f64)g->ms);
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
    if (h->op == GPU_LIMIT)
        lower_limits(c, (const void*)h);
    else if (h->op == GPU_WORK)
        chip_run_commands(c, data, h->ndata, true);
    else
        chip_command(c, h, data);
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
    chip_run_commands(c, c->in.p, MIN(run->bytes, c->in.n), false);
    if (gl.finish)
        gl.finish();
    c->spent = 0;
}
