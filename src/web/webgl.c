#include "webgl.h"
#include "event.h"
#include <stdatomic.h>

enum {
    CONTEXTS_MAX  = 16,
    PROCESSES_MAX = 32,
    SAMPLES       = 4,
    MESSAGES_MAX  = 32,
    LOSSES_MAX    = 3,
    PIXELS_MAX    = 1 << 24
};

#define BYTES_MAX (3ull << 30)
#define FORMAT_BGRA8 80
#define FORMAT_DEPTH_STENCIL 260

static atomic_int g_processes;
static _Thread_local GL* g_contexts;
static _Thread_local u32 g_numbers;

/**
 * Report an error to getError() and, a few times, to the console.
 * @param gl (GL*)
 * @param code (u32)
 * @param fmt (const char*)
 * @return (void)
 */
void gl_error(GL* gl, u32 code, const char* fmt, ...) {
    char text[300];
    va_list ap;
    if (gl->lost)
        return;
    gl->errors |= 1u << (code - GL_INVALID_ENUM);
    if (gl->told++ >= MESSAGES_MAX)
        return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    Buf b = {0};
    buf_printf(&b, "WebGL: %s: %s",
               code == GL_INVALID_ENUM        ? "INVALID_ENUM"
               : code == GL_INVALID_VALUE     ? "INVALID_VALUE"
               : code == GL_INVALID_OPERATION ? "INVALID_OPERATION"
               : code == GL_OUT_OF_MEMORY     ? "OUT_OF_MEMORY"
                                              : "INVALID_FRAMEBUFFER_OPERATION",
               text);
    web_console_out(gl->c.o.w, 1, buf_str(&b), S(""), 0);
    buf_free(&b);
}

/**
 * Let go of a process; the last one ends it.
 * @param s (GLShare*)
 * @return (void)
 */
static void share_drop(GLShare* s) {
    if (--s->refs)
        return;
    gpu_close(s->gpu);
    atomic_fetch_sub(&g_processes, 1);
    free(s);
}

/**
 * See to it that a page may have one more context: the oldest one is lost if it has too many.
 * @param w (Web*)
 * @return (void)
 */
static void make_place(Web* w) {
    GL* oldest = NULL;
    int n      = 0;
    for (GL* g = g_contexts; g; g = g->next)
        if (g->c.o.w == w && !g->lost) {
            oldest = g;
            n++;
        }
    if (n < CONTEXTS_MAX)
        return;
    web_console_out(w, 1, S("WebGL: too many contexts, the oldest is lost"), S(""), 0);
    gl_lose(oldest, true);
}

/**
 * Return the process of a page, a new one if there is none that lives.
 * @param w (Web*)
 * @return (GLShare*) NULL: none can be had
 */
static GLShare* share_of(Web* w) {
    if (w->gpu_losses >= LOSSES_MAX)
        return NULL;
    make_place(w);
    for (GL* g = g_contexts; g; g = g->next)
        if (g->share->w == w && !gpu_lost(g->share->gpu)) {
            g->share->refs++;
            return g->share;
        }
    const bool room = atomic_fetch_add(&g_processes, 1) < PROCESSES_MAX;
    Gpu* gpu        = room ? gpu_open() : NULL;
    if (gpu && !gpu_wait(gpu, 0)) {
        gpu_close(gpu);
        gpu = NULL;
    }
    if (!gpu) {
        atomic_fetch_sub(&g_processes, 1);
        return NULL;
    }
    GLShare* s = xcalloc(1, sizeof *s);
    *s         = (GLShare){.refs = 1, .gpu = gpu, .w = w};
    return s;
}

/**
 * Note that the child knows nothing of the state of a context.
 * @param gl (GL*)
 * @return (void)
 */
void gl_dirty(GL* gl) {
    gl->dirty_raster = gl->dirty_textures = gl->dirty_blocks = gl->dirty_arrays = true;
    gl->dirty_target                                                            = true;
    gl->sent_program                                                            = NULL;
}

/**
 * Make a context the one whose state the child has.
 * @param gl (GL*)
 * @return (void)
 */
void gl_use(GL* gl) {
    if (gl->share->current == gl)
        return;
    gl->share->current = gl;
    gl_dirty(gl);
}

/**
 * Lose every context whose process is gone.
 * @return (void)
 */
static void lose_dead(void) {
    for (GL* g = g_contexts; g; g = g->next) {
        if (g->lost || !gpu_lost(g->share->gpu))
            continue;
        g->c.o.w->gpu_losses += !g->share->counted;
        g->share->counted = true;
        gl_lose(g, false);
    }
}

/**
 * Mark an object of WebGL; NULL is fine.
 * @param t (JSTracer*)
 * @param object (const void*)
 * @return (void)
 */
void gl_trace(JSTracer* t, const void* object) {
    if (object)
        js_trace(t, ((const WebObj*)object)->self);
}

/**
 * Make an object that belongs to a context.
 * @param gl (GL*)
 * @param iface (WebIfaceId)
 * @param size (size_t)
 * @return (void*)
 */
void* gl_object_new(GL* gl, WebIfaceId iface, size_t size) {
    GLObject* o = web_obj_new(gl->c.o.w, iface, size);
    o->share    = gl->share;
    o->context  = gl->number;
    gl->share->refs++;
    return o;
}

/**
 * Take the number of an object back, and what it stands for.
 * @param o (GLObject*)
 * @return (void)
 */
void gl_free_id(GLObject* o) {
    if (!o->id)
        return;
    gpu_put(o->share->gpu, GPU_FREE, &(GpuFree){.id = o->id}, sizeof(GpuFree), NULL, 0);
    gpu_drop_id(o->share->gpu, o->id);
    o->id = 0;
    gl_charge(o, 0);
}

/**
 * Note how much memory an object holds from now on.
 * @param o (GLObject*)
 * @param bytes (u64)
 * @return (void)
 */
void gl_charge(GLObject* o, u64 bytes) {
    if (bytes > o->bytes)
        js_external(o->o.w->rt->rt, bytes - o->bytes);
    o->share->bytes += bytes - o->bytes;
    o->bytes = bytes;
}

/**
 * Tell whether a page may have so much more memory; one more than it can have loses nothing else.
 * @param gl (GL*)
 * @param bytes (u64)
 * @return (bool)
 */
bool gl_affordable(GL* gl, u64 bytes) {
    if (bytes <= BYTES_MAX && gl->share->bytes + bytes <= BYTES_MAX)
        return true;
    gl_error(gl, GL_OUT_OF_MEMORY, "too much memory for one page");
    return false;
}

/**
 * Note that something no longer holds an object.
 * @param o (GLObject*)
 * @return (void)
 */
void gl_release(GLObject* o) {
    if (o && --o->uses <= 0 && o->deleted)
        gl_free_id(o);
}

/**
 * Free what every object has.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
void gl_object_finalize(JSRuntime* rt, void* p) {
    GLObject* o = p;
    if (!o->share)
        return;
    gl_free_id(o);
    share_drop(o->share);
    o->share = NULL;
}

/**
 * Tell whether an object may be used with a context.
 * @param gl (GL*)
 * @param object (const void*)
 * @return (bool)
 */
bool gl_usable(GL* gl, const void* object) {
    const GLObject* o = object;
    if (!o || o->context == gl->number)
        return true;
    gl_error(gl, GL_INVALID_OPERATION, "the object belongs to another context");
    return false;
}

/**
 * The same; what was deleted may not be used either.
 * @param gl (GL*)
 * @param object (const void*)
 * @return (bool)
 */
bool gl_owns(GL* gl, const void* object) {
    const GLObject* o = object;
    if (!gl_usable(gl, object))
        return false;
    if (!o || !o->deleted)
        return true;
    gl_error(gl, GL_INVALID_OPERATION, "the object was deleted");
    return false;
}

/**
 * Free the textures of the drawing buffer.
 * @param gl (GL*)
 * @return (void)
 */
static void drop_drawing_buffer(GL* gl) {
    u32* ids[] = {&gl->fb_color, &gl->fb_samples, &gl->fb_depth};
    for (size_t i = 0; i < ARRAY_LEN(ids); i++) {
        if (!*ids[i])
            continue;
        gpu_put(gl->share->gpu, GPU_FREE, &(GpuFree){.id = *ids[i]}, sizeof(GpuFree), NULL, 0);
        gpu_drop_id(gl->share->gpu, *ids[i]);
        *ids[i] = 0;
    }
    gl->share->bytes -= gl->fb_bytes;
    gl->fb_bytes = 0;
}

/**
 * Make one texture of the drawing buffer.
 * @param gl (GL*)
 * @param format (u32)
 * @param samples (int)
 * @return (u32)
 */
static u32 drawing_texture(GL* gl, u32 format, int samples) {
    const u32 number = gpu_new_id(gl->share->gpu);
    gpu_put(gl->share->gpu, GPU_TEXTURE_NEW,
            &(GpuTexture){.id         = number,
                          .format     = format,
                          .samples    = (u8)samples,
                          .levels     = 1,
                          .w          = (u32)gl->c.w,
                          .h_         = (u32)gl->c.h,
                          .d          = 1,
                          .renderable = true,
                          .zero       = true},
            sizeof(GpuTexture), NULL, 0);
    gl->fb_bytes += (u64)gl->c.w * (u64)gl->c.h * (u64)samples * (format == FORMAT_BGRA8 ? 4 : 8);
    return number;
}

/**
 * Give a context a drawing buffer of this size, or a smaller one if it would be too large.
 * @param gl (GL*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void gl_drawing_buffer(GL* gl, int w, int h) {
    f64 k = 1;
    if (w > GL_SIDE_MAX || h > GL_SIDE_MAX)
        k = (f64)GL_SIDE_MAX / MAX(w, h);
    if ((f64)w * h * k * k > PIXELS_MAX)
        k = sqrt((f64)PIXELS_MAX / ((f64)w * h));
    drop_drawing_buffer(gl);
    const int samples = gl->antialias ? SAMPLES : 1;
    const f64 each =
        4 + (samples > 1 ? 4 * samples : 0) + (gl->depth || gl->stencil ? 8 * samples : 0);
    const f64 room = (f64)BYTES_MAX - (f64)MIN(gl->share->bytes, BYTES_MAX);
    if ((f64)w * h * k * k * each > room)
        k = sqrt(room / ((f64)w * h * each));
    w            = CLAMP((int)(w * k), 1, GL_SIDE_MAX);
    h            = CLAMP((int)(h * k), 1, GL_SIDE_MAX);
    gl->c.w      = w;
    gl->c.h      = h;
    gl->samples  = samples;
    gl->fb_color = drawing_texture(gl, FORMAT_BGRA8, 1);
    if (gl->samples > 1)
        gl->fb_samples = drawing_texture(gl, FORMAT_BGRA8, gl->samples);
    if (gl->depth || gl->stencil)
        gl->fb_depth = drawing_texture(gl, FORMAT_DEPTH_STENCIL, gl->samples);
    gl->share->bytes += gl->fb_bytes;
    gl->fresh        = true;
    gl->resolved     = false;
    gl->dirty_target = true;
}

/**
 * Clear the drawing buffer if it was shown and is not to keep what it had.
 * @param gl (GL*)
 * @return (void)
 */
void gl_clear_fresh(GL* gl) {
    if (!gl->fresh)
        return;
    gl->fresh              = false;
    gl->resolved           = false;
    GLFramebuffer* was     = gl->draw_fb;
    const bool was_scissor = gl->on_scissor;
    const u32 draw         = gl->fb_draw;
    gl->draw_fb            = NULL;
    gl->fb_draw            = GL_BACK;
    gl->dirty_target       = true;
    gl_send_target(gl);
    GpuClear c    = {.base[0]      = GL_BASE_FLOAT,
                     .write[0]     = 15,
                     .depth        = gl->fb_depth != 0,
                     .stencil      = gl->fb_depth != 0,
                     .to_depth     = 1,
                     .stencil_mask = 255,
                     .scissor      = {0, 0, (u32)gl->c.w, (u32)gl->c.h}};
    const f32 one = 1;
    if (!gl->alpha)
        memcpy(&c.color[0][3], &one, 4);
    gpu_put(gl->share->gpu, GPU_CLEAR, &c, sizeof c, NULL, 0);
    gl->draw_fb      = was;
    gl->fb_draw      = draw;
    gl->on_scissor   = was_scissor;
    gl->dirty_target = true;
}

/**
 * Make one sample of those that were drawn.
 * @param gl (GL*)
 * @return (void)
 */
void gl_resolve(GL* gl) {
    if (gl->fb_samples && !gl->resolved)
        gpu_put(gl->share->gpu, GPU_RESOLVE, &(GpuCopy){.from = gl->fb_samples, .to = gl->fb_color},
                sizeof(GpuCopy), NULL, 0);
    gl->resolved = true;
}

/**
 * Note that the drawing buffer will change.
 * @param gl (GL*)
 * @return (void)
 */
void gl_touch(GL* gl) {
    gl->resolved = false;
    if (gl->drawn)
        return;
    gl->drawn = true;
    ctx_drawn(&gl->c);
}

/**
 * Copy a row of the drawing buffer as pages show it: premultiplied, and opaque without alpha.
 * @param gl (const GL*)
 * @param from (const u32*)
 * @param to (u32*)
 * @return (void)
 */
static void show_row(const GL* gl, const u32* from, u32* to) {
    if (!gl->alpha) {
        for (int x = 0; x < gl->c.w; x++)
            to[x] = from[x] | 0xFF000000u;
        return;
    }
    for (int x = 0; x < gl->c.w; x++) {
        const u32 p = from[x], a = p >> 24;
        u32 r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
        if (a == 255) {
            to[x] = p;
            continue;
        }
        if (gl->premultiplied) {
            r = MIN(r, a);
            g = MIN(g, a);
            b = MIN(b, a);
        } else {
            r = (r * a + 127) / 255;
            g = (g * a + 127) / 255;
            b = (b * a + 127) / 255;
        }
        to[x] = a << 24 | r << 16 | g << 8 | b;
    }
}

/**
 * Ask for the picture of the drawing buffer, which goes to this place in the room of answers.
 * @param gl (GL*)
 * @param room (u64)
 * @return (u64)
 */
static u64 ask_picture(GL* gl, u64 room) {
    const u32 row = (u32)gl->c.w * 4, bytes = row * (u32)gl->c.h;
    gl_use(gl);
    gl_clear_fresh(gl);
    gl_resolve(gl);
    gpu_put(gl->share->gpu, GPU_TEXTURE_READ,
            &(GpuRegion){.id          = gl->fb_color,
                         .w           = (u32)gl->c.w,
                         .h_          = (u32)gl->c.h,
                         .d           = 1,
                         .row_bytes   = row,
                         .image_bytes = bytes,
                         .room        = room},
            sizeof(GpuRegion), NULL, 0);
    gl->drawn = false;
    return ((u64)bytes + 255) & ~(u64)255;
}

/**
 * Take a picture that was asked for.
 * @param gl (GL*)
 * @param p (const u8*)
 * @return (void)
 */
static void take_picture(GL* gl, const u8* p) {
    const size_t row = (size_t)gl->c.w * 4;
    canvas_settle_fluid();
    if (!gl->c.s || gl->c.s->w != gl->c.w || gl->c.s->h != gl->c.h) {
        Surface* s = surface_new(gl->c.w, gl->c.h);
        if (!s)
            return;
        ctx_put(&gl->c, s);
    }
    for (int y = 0; y < gl->c.h; y++)
        show_row(gl, (const u32*)(const void*)(p + (size_t)y * row),
                 gl->c.s->px + (size_t)(gl->c.h - 1 - y) * (size_t)gl->c.s->stride);
    gl->c.s->inked = true;
}

/**
 * Take the pictures of a frame, if they come within so many milliseconds; false: not yet.
 * @param s (GLShare*)
 * @param ms (int)
 * @return (bool)
 */
static bool take_frame(GLShare* s, int ms) {
    if (!s->asked)
        return true;
    if (!gpu_ready(s->gpu, ms))
        return false;
    const u8* p = gpu_answer(s->gpu);
    s->asked    = false;
    s->behind   = false;
    for (GL* g = g_contexts; g; g = g->next) {
        if (g->share != s || !g->showing)
            continue;
        g->showing = false;
        if (p && !g->lost && g->shown_w == g->c.w && g->shown_h == g->c.h) {
            take_picture(g, p + g->room);
            ctx_drawn(&g->c);
        }
    }
    if (!p)
        lose_dead();
    return true;
}

/**
 * Have all that was asked for done, and return what was read.
 * @param gl (GL*)
 * @param room (size_t)
 * @return (const u8*) NULL: lost
 */
const u8* gl_wait(GL* gl, size_t room) {
    while (!take_frame(gl->share, 100))
        ;
    const u8* p = gl->lost ? NULL : gpu_wait(gl->share->gpu, room);
    if (!p)
        lose_dead();
    return p;
}

/**
 * Bring the bitmap of a context up to date before somebody looks at it.
 * @param c (CanvasCtx*)
 * @return (void)
 */
void gl_sync(CanvasCtx* c) {
    GL* gl = (GL*)c;
    if (!c || !c->is_gl || gl->lost)
        return;
    while (!take_frame(gl->share, 100))
        ;
    if (!gl->drawn || gl->lost)
        return;
    const u8* p = gl_wait(gl, ask_picture(gl, 0));
    gl->drawn   = true;
    if (p)
        take_picture(gl, p);
}

/**
 * Tell whether pictures are on their way.
 * @param w (Web*)
 * @return (bool)
 */
bool web_webgl_waiting(Web* w) {
    for (GL* g = g_contexts; g; g = g->next)
        if (g->c.o.w == w && g->share->asked)
            return true;
    return false;
}

/**
 * Show what the contexts of a page have drawn since the last frame.
 * @param w (Web*)
 * @return (void)
 */
void web_present_canvases(Web* w) {
    enum { SOON_MS = 6, OVERLAPS_MAX = 30 };

    GLShare* asked = NULL;
    u64 room       = 0;
    bool late      = false;
    web_present_gpu(w);
    for (GL* g = g_contexts; g; g = g->next) {
        if (g->c.o.w != w || !g->share->asked)
            continue;
        late              = true;
        const bool behind = g->share->behind;
        if (!take_frame(g->share, g->drawn && !behind ? SOON_MS : 0))
            g->share->behind = behind || g->drawn;
    }
    for (GL* g = g_contexts; g; g = g->next) {
        const Element* e = ctx_el(&g->c);
        if (g->c.o.w != w || !g->drawn || g->lost || !e || !e->n.in_document || g->share->asked ||
            (asked && asked != g->share))
            continue;
        asked      = g->share;
        g->room    = room;
        g->shown_w = g->c.w;
        g->shown_h = g->c.h;
        room += ask_picture(g, room);
        g->showing = true;
        g->fresh   = !g->preserve;
    }
    if (!asked)
        return;
    gpu_ask(asked->gpu, room);
    asked->asked = true;

    asked->overlaps = late && asked->overlaps < OVERLAPS_MAX ? asked->overlaps + 1 : 0;
    if (!asked->overlaps)
        take_frame(asked, SOON_MS);
}

/**
 * Have what the WebGL and WebGPU canvases of a page have drawn in their bitmaps now, for a picture
 * of the page that cannot wait for a later frame.
 * @param w (Web*)
 * @return (void)
 */
void web_settle_canvases(Web* w) {
    web_settle_gpu(w);
    for (GL* g = g_contexts; g; g = g->next)
        if (g->c.o.w == w)
            gl_sync(&g->c);
}

/**
 * Tell whether the chip is two frames of a page behind: the next one has to wait.
 * @param w (Web*)
 * @return (bool)
 */
bool web_webgl_busy(Web* w) {
    bool behind = false;
    for (GL* g = g_contexts; g; g = g->next) {
        if (g->c.o.w != w || !g->share->behind || !g->share->asked)
            continue;
        if (!gpu_ready(g->share->gpu, 0))
            return true;
        behind = true;
    }
    if (behind)
        web_present_canvases(w);
    return false;
}

/**
 * Start the drawing buffer over: the canvas got another size.
 * @param c (CanvasCtx*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void gl_resized(CanvasCtx* c, int w, int h) {
    GL* gl = (GL*)c;
    if (gl->lost) {
        c->w = MAX(w, 1);
        c->h = MAX(h, 1);
        return;
    }
    if (c->w == w && c->h == h)
        return;
    gl_use(gl);
    gl_drawing_buffer(gl, w, h);
    gl->drawn = false;
    gl_touch(gl);
}

/**
 * Begin the next picture with an empty drawing buffer.
 * @param c (CanvasCtx*)
 * @return (void)
 */
void gl_taken(CanvasCtx* c) {
    ((GL*)c)->fresh = true;
    ((GL*)c)->drawn = false;
}

/**
 * Bring the bitmap up to date for somebody who takes it along.
 * @param c (CanvasCtx*)
 * @return (bool) whether the context can do without it: the next picture begins empty
 */
bool gl_give(CanvasCtx* c) {
    GL* gl = (GL*)c;
    gl_sync(c);
    gl->drawn = false;
    gl->fresh = !gl->preserve;
    return !gl->preserve;
}

/**
 * Return the canvas element of a context, or NULL.
 * @param gl (const GL*)
 * @return (JSValue)
 */
static JSValue canvas_of(const GL* gl) { return gl->c.host; }

/**
 * Tell script that a context was lost or is back.
 * @param w (Web*)
 * @param d (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void tell(Web* w, JSValue d, void* ud) {
    GL* gl = web_unwrap(d, WI_WebGLRenderingContext);
    if (!gl)
        gl = web_unwrap(d, WI_WebGL2RenderingContext);
    if (!gl || w->dead)
        return;
    const bool back = ud != NULL;
    if (back) {
        gl->restoring = false;
        if (!gl->lost || !gl->restorable)
            return;
        GLShare* s = share_of(w);
        if (!s) {
            gl_restore_soon(gl);
            return;
        }
        share_drop(gl->share);
        gl->share  = s;
        gl->lost   = false;
        gl->errors = 0;
        gl->number = ++g_numbers;
        u32 cw = (u32)gl->c.w, ch = (u32)gl->c.h;
        Element* e = ctx_el(&gl->c);
        if (e)
            canvas_dims(e, &cw, &ch);
        gl_use(gl);
        gl_drawing_buffer(gl, (int)MIN(cw, INT32_MAX), (int)MIN(ch, INT32_MAX));
        gl_reset(gl);
    }
    WebEvent* e = web_event_new(w, WI_WebGLContextEvent,
                                back ? S("webglcontextrestored") : S("webglcontextlost"),
                                (EventInit){.cancelable = !back});
    web_enter(w);
    const bool wanted = !web_dispatch(w, canvas_of(gl), e);
    web_leave(w);
    if (back)
        return;
    gl->restorable = wanted;
    if (wanted && !gl->lost_by_script)
        gl_restore_soon(gl);
}

/**
 * Have a lost context come back, if script said that it can take that.
 * @param gl (GL*)
 * @return (void)
 */
void gl_restore_soon(GL* gl) {
    if (gl->restoring)
        return;
    gl->restoring = true;
    web_post_task(gl->c.o.w, tell, gl->c.o.self, gl, 0);
}

/**
 * Lose a context: all its objects are dead, and script is told.
 * @param gl (GL*)
 * @param by_script (bool)
 * @return (void)
 */
void gl_lose(GL* gl, bool by_script) {
    if (gl->lost)
        return;
    drop_drawing_buffer(gl);
    gl->lost           = true;
    gl->lost_by_script = by_script;
    gl->restorable     = false;
    gl->errors         = 1u << 31;
    if (gl->share->current == gl)
        gl->share->current = NULL;
    web_post_task(gl->c.o.w, tell, gl->c.o.self, NULL, 0);
}

/**
 * Mark what a unit has bound.
 * @param t (JSTracer*)
 * @param gl (const GL*)
 * @return (void)
 */
static void trace_units(JSTracer* t, const GL* gl) {
    for (int i = 0; i < GL_UNITS; i++) {
        for (int k = 0; k < GLSL_SHAPES; k++)
            gl_trace(t, gl->unit[i].t[k]);
        gl_trace(t, gl->unit[i].s);
    }
}

/**
 * Mark all that a context refers to.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void context_trace(JSTracer* t, void* p) {
    GL* gl                  = p;
    const void* const all[] = {gl->b_array,   gl->b_copy_read, gl->b_copy_write, gl->b_pack,
                               gl->b_unpack,  gl->b_uniform,   gl->b_feedback,   gl->renderbuffer,
                               gl->draw_fb,   gl->read_fb,     gl->program,      gl->vertex_array,
                               gl->own_array, gl->feedback,    gl->own_feedback, gl->queries[0],
                               gl->queries[1]};
    if (gl->c.host)
        js_trace(t, gl->c.host);
    if (gl->c.placeholder)
        js_trace(t, gl->c.placeholder);
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        gl_trace(t, all[i]);
    for (size_t i = 0; i < ARRAY_LEN(gl->blocks); i++)
        gl_trace(t, gl->blocks[i].buffer);
    trace_units(t, gl);
    gl_ext_trace(t, gl);
}

/**
 * Free a context.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void context_finalize(JSRuntime* rt, void* p) {
    GL* gl = p;
    if (!gl->share)
        return;
    if (!gl->lost)
        drop_drawing_buffer(gl);
    if (gl->share->current == gl)
        gl->share->current = NULL;
    *gl->prev = gl->next;
    if (gl->next)
        gl->next->prev = gl->prev;
    share_drop(gl->share);
    if (gl->c.s)
        surface_free(gl->c.s);
}

WEB_CLASS(WebGLRenderingContext, .trace = context_trace, .finalize = context_finalize);
WEB_CLASS(WebGL2RenderingContext, .trace = context_trace, .finalize = context_finalize);
WEB_CLASS(WebGLQuery, .finalize = gl_object_finalize);
WEB_CLASS(WebGLSampler, .finalize = gl_object_finalize);
WEB_CLASS(WebGLSync, .finalize = gl_object_finalize);
WEB_EXPOSE(WebGLObject)

WEB_CTOR(WebGLContextEvent) { return web_event_constructor(w); }

/**
 * Put all state to what a new context has.
 * @param gl (GL*)
 * @return (void)
 */
void gl_reset(GL* gl) {
    static const GLStencil st = {.func  = GL_ALWAYS,
                                 .read  = UINT32_MAX,
                                 .write = UINT32_MAX,
                                 .fail  = GL_KEEP,
                                 .zfail = GL_KEEP,
                                 .pass  = GL_KEEP};
    memset(&gl->on_blend, 0, offsetof(GL, dirty_raster) - offsetof(GL, on_blend));
    for (int i = 0; i < GLX_COUNT; i++)
        if (i != GLX_LOSE) {
            gl->has[i] = false;
            gl->ext[i] = 0;
        }
    gl->on_dither   = true;
    gl->clear_depth = gl->range[1] = gl->line_width = gl->coverage = 1;
    gl->depth_mask                                                 = true;
    gl->depth_func                                                 = GL_LESS;
    gl->cull                                                       = GL_BACK;
    gl->front                                                      = GL_CCW;
    gl->fb_draw = gl->fb_read = GL_BACK;
    gl->hint_mipmap = gl->hint_derivative = GL_DONT_CARE;
    gl->unpack.alignment = gl->pack.alignment = 4;
    gl->unpack.colorspace                     = GL_BROWSER_DEFAULT_WEBGL;
    for (int i = 0; i < 2; i++) {
        gl->st[i]              = st;
        gl->blend_op[i]        = GL_FUNC_ADD;
        gl->blend_f[i * 2]     = GL_ONE;
        gl->blend_f[i * 2 + 1] = GL_ZERO;
        gl->viewport[i + 2] = gl->scissor[i + 2] = i ? gl->c.h : gl->c.w;
    }
    memset(gl->color_mask, 1, sizeof gl->color_mask);
    for (int i = 0; i < GLSL_ATTRIBS; i++) {
        gl->value[i].f[3] = 1;
        gl->value_base[i] = GL_BASE_FLOAT;
    }
    gl->own_array    = gl_object_new(gl, WI_WebGLVertexArrayObject, sizeof(GLVertexArray));
    gl->vertex_array = gl->own_array;
    for (int i = 0; i < GLSL_ATTRIBS; i++)
        gl->own_array->a[i] = (GLArray){.size = 4, .type = GL_FLOAT};
    gl->own_feedback = gl_object_new(gl, WI_WebGLTransformFeedback, sizeof(GLFeedback));
    gl->feedback     = gl->own_feedback;
    gl_dirty(gl);
}

/**
 * Say why there is no context.
 * @param w (Web*)
 * @param host (JSValue)
 * @param why (const char*)
 * @return (JSValue)
 */
static JSValue no_context(Web* w, JSValue host, const char* why) {
    WebEvent* e =
        web_event_new(w, WI_WebGLContextEvent, S("webglcontextcreationerror"), (EventInit){0});
    web_event_set(e, "statusMessage", web_str(w, str_c(why)));
    web_dispatch(w, host, e);
    return JS_NULL;
}

/**
 * Make a WebGL context for a canvas; null, and an event, when there can be none.
 * @param w (WCall*)
 * @param webgl2 (bool)
 * @param d (const WVal*)
 * @param off (OffCanvas*)
 * @param cw (u64)
 * @param ch (u64)
 * @return (JSValue)
 */
JSValue gl_context_new(WCall* w, bool webgl2, const WVal* d, OffCanvas* off, u64 cw, u64 ch) {
    GLShare* share = share_of(w->w);
    if (!share)
        return no_context(w->w, w->this_val, "WebGL is not available now.");
    GL* gl     = web_obj_new(w->w, webgl2 ? WI_WebGL2RenderingContext : WI_WebGLRenderingContext,
                             sizeof *gl);
    gl->share  = share;
    gl->number = ++g_numbers;
    gl->webgl2 = webgl2;
    gl->next   = g_contexts;
    gl->prev   = &g_contexts;
    if (gl->next)
        gl->next->prev = &gl->next;
    g_contexts        = gl;
    gl->c.is_gl       = true;
    gl->c.clean       = true;
    gl->c.host        = w->this_val;
    gl->c.off         = off;
    gl->c.placeholder = off ? off->placeholder : 0;
    gl->alpha         = d[WD_WebGLContextAttributes_alpha].b;
    gl->depth         = d[WD_WebGLContextAttributes_depth].b;
    gl->stencil       = d[WD_WebGLContextAttributes_stencil].b;
    gl->antialias     = d[WD_WebGLContextAttributes_antialias].b && gpu_smooth(share->gpu);
    gl->premultiplied = d[WD_WebGLContextAttributes_premultipliedAlpha].b;
    gl->preserve      = d[WD_WebGLContextAttributes_preserveDrawingBuffer].b;
    gl->power         = (u8)d[WD_WebGLContextAttributes_powerPreference].e;
    gl->c.desync      = d[WD_WebGLContextAttributes_desynchronized].b;
    gl_use(gl);
    gl_drawing_buffer(gl, (int)MIN(cw, INT32_MAX), (int)MIN(ch, INT32_MAX));
    gl_reset(gl);
    return gl->c.o.self;
}

WEB_GET(WebGLRenderingContextBase, canvas) { return ((GL*)w->self)->c.host; }

WEB_GET(WebGLRenderingContextBase, drawingBufferWidth) { return js_int(((GL*)w->self)->c.w); }

WEB_GET(WebGLRenderingContextBase, drawingBufferHeight) { return js_int(((GL*)w->self)->c.h); }

WEB_OP(WebGLRenderingContextBase, getContextAttributes) {
    static const char* const powers[] = {"default", "low-power", "high-performance"};
    GL* gl                            = w->self;
    JSContext* cx                     = w->cx;
    JSValue o                         = js_object(cx);
    if (gl->lost)
        return JS_NULL;

    const struct {
        const char* name;
        bool on;
    } rows[] = {{"alpha", gl->alpha},
                {"antialias", gl->antialias},
                {"depth", gl->depth},
                {"desynchronized", gl->c.desync},
                {"failIfMajorPerformanceCaveat", false},
                {"premultipliedAlpha", gl->premultiplied},
                {"preserveDrawingBuffer", gl->preserve},
                {"stencil", gl->stencil}};

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        js_set(cx, o, str_c(rows[i].name), js_bool(rows[i].on));
    js_set(cx, o, S("powerPreference"),
           web_str(w->w, str_c(powers[MIN(gl->power, ARRAY_LEN(powers) - 1)])));
    return o;
}

WEB_OP(WebGLRenderingContextBase, isContextLost) { return js_bool(((GL*)w->self)->lost); }

WEB_OP(WebGLRenderingContextBase, getError) {
    GL* gl                   = w->self;
    static const u32 codes[] = {GL_CONTEXT_LOST_WEBGL, GL_INVALID_ENUM,
                                GL_INVALID_VALUE,      GL_INVALID_OPERATION,
                                GL_OUT_OF_MEMORY,      GL_INVALID_FRAMEBUFFER_OPERATION};
    for (size_t i = 0; i < ARRAY_LEN(codes); i++) {
        const u32 bit = i ? 1u << (codes[i] - GL_INVALID_ENUM) : 1u << 31;
        if (gl->errors & bit) {
            gl->errors &= ~bit;
            return js_number(codes[i]);
        }
    }
    return js_int(0);
}

WEB_OP(WebGLRenderingContextBase, getExtension) {
    GL_BEGIN(JS_NULL);
    return gl_extension(gl, w->a[0].s);
}

WEB_OP(WebGLRenderingContextBase, getSupportedExtensions) {
    GL_BEGIN(JS_NULL);
    return gl_extension_names(gl);
}

WEB_OP(WebGLRenderingContextBase, finish) {
    GL_BEGIN(JS_UNDEFINED);
    gl_wait(gl, 0);
    return JS_UNDEFINED;
}

WEB_OP(WebGLRenderingContextBase, flush) {
    GL_BEGIN(JS_UNDEFINED);
    gpu_flush(gl->share->gpu);
    if (gpu_lost(gl->share->gpu))
        lose_dead();
    return JS_UNDEFINED;
}

/**
 * Look whether the process still lives.
 * @return (void)
 */
void gl_check_lost(void) { lose_dead(); }

/**
 * End the process of a page that goes: its contexts can do nothing more, though script may still
 * have them.
 * @param w (Web*)
 * @return (void)
 */
void web_webgl_shutdown(Web* w) {
    for (GL* g = g_contexts; g; g = g->next) {
        if (g->c.o.w != w || g->lost)
            continue;
        g->fb_color = g->fb_samples = g->fb_depth = 0;
        g->lost                                   = true;
        g->share->asked                           = false;
        gpu_end(g->share->gpu);
    }
}
