#include "webgpu.h"

enum { SOON_MS = 6, SYNC_MS = 5000, OVERLAPS_MAX = 30, MTL_BGRA8 = 80 };

typedef struct WgCanvas {
    CanvasCtx c;
    struct WgCanvas *next, **prev;
    WgDevice* device;
    WgTexture like;
    u8 alpha, space;
    WgTexture* current;
    WgTexture* picture;
    bool drawn;
    u8 overlaps;
} WgCanvas;

static _Thread_local WgCanvas* g_canvases;

/**
 * Mark what a context has.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void canvas_trace(JSTracer* t, void* p) {
    const WgCanvas* k = p;
    if (k->c.host)
        js_trace(t, k->c.host);
    if (k->c.placeholder)
        js_trace(t, k->c.placeholder);
    wg_trace(t, k->device);
    wg_trace(t, k->current);
    wg_trace(t, k->picture);
}

/**
 * Free a context.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void canvas_finalize(JSRuntime* rt, void* p) {
    WgCanvas* k = p;
    *k->prev    = k->next;
    if (k->next)
        k->next->prev = k->prev;
    vec_free(&k->like.also);
    if (k->c.s)
        surface_free(k->c.s);
}

WEB_CLASS(GPUCanvasContext, .trace = canvas_trace, .finalize = canvas_finalize);

/**
 * Make a context for a canvas.
 * @param w (WCall*)
 * @param off (OffCanvas*) or NULL
 * @param cw (u64)
 * @param ch (u64)
 * @return (JSValue)
 */
JSValue gpu_context_new(WCall* w, OffCanvas* off, u64 cw, u64 ch) {
    WgCanvas* k = web_obj_new(w->w, WI_GPUCanvasContext, sizeof *k);
    k->next     = g_canvases;
    k->prev     = &g_canvases;
    if (k->next)
        k->next->prev = &k->next;
    g_canvases       = k;
    k->c.is_gpu      = true;
    k->c.clean       = true;
    k->c.host        = w->this_val;
    k->c.off         = off;
    k->c.placeholder = off ? off->placeholder : 0;
    k->c.w           = (int)MIN(cw, INT32_MAX);
    k->c.h           = (int)MIN(ch, INT32_MAX);
    return k->c.o.self;
}

/**
 * Take the texture of this frame away from script.
 * @param k (WgCanvas*)
 * @return (void)
 */
static void expire(WgCanvas* k) {
    if (k->current)
        wg_texture_destroy(k->current);
    k->current = NULL;
    k->drawn   = false;
}

WEB_GET(GPUCanvasContext, canvas) { return ((WgCanvas*)w->self)->c.host; }

WEB_OP(GPUCanvasContext, configure) {
    WgCanvas* k       = w->self;
    const WVal* a     = w->a[0].dict;
    WgDevice* d       = a[WD_GPUCanvasConfiguration_device].p;
    const i32 format  = a[WD_GPUCanvasConfiguration_format].e;
    const WSeq views  = a[WD_GPUCanvasConfiguration_viewFormats].seq;
    const char* wrong = NULL;
    for (u32 i = 0; i < views.n; i++)
        if (!wg_format_on(d, views.v[i].e))
            return web_type_error(w, "The feature for this format is not on.");
    if (format != WE_GPUTextureFormat_bgra8unorm && format != WE_GPUTextureFormat_rgba8unorm &&
        format != WE_GPUTextureFormat_rgba16float)
        return web_type_error(w, "A canvas cannot have this format.");
    expire(k);
    k->device      = d;
    k->alpha       = (u8)a[WD_GPUCanvasConfiguration_alphaMode].e;
    k->space       = (u8)a[WD_GPUCanvasConfiguration_colorSpace].e;
    k->like.format = format;
    k->like.usage  = a[WD_GPUCanvasConfiguration_usage].u;
    k->like.also.n = 0;
    for (u32 i = 0; i < views.n; i++) {
        vec_push(&k->like.also, views.v[i].e);
        if (wg_format_plain(views.v[i].e) != wg_format_plain(format))
            wrong = "a view of the canvas cannot have this format";
    }
    if ((u64)k->c.w > d->limit[WGL_TEXTURE_2D] || (u64)k->c.h > d->limit[WGL_TEXTURE_2D])
        wrong = "the canvas is larger than the limit";
    if (k->like.usage & 0x20)
        wrong = "the texture of a canvas cannot be transient";
    if (wrong)
        wg_error(d, WG_VALIDATION, "%s", wrong);
    return JS_UNDEFINED;
}

/**
 * Show nothing.
 * @param k (WgCanvas*)
 * @return (void)
 */
static void blank(WgCanvas* k) {
    k->picture = NULL;
    if (!k->c.s)
        return;
    ctx_put(&k->c, NULL);
    ctx_drawn(&k->c);
}

WEB_OP(GPUCanvasContext, unconfigure) {
    WgCanvas* k = w->self;
    expire(k);
    k->device = NULL;
    blank(k);
    return JS_UNDEFINED;
}

WEB_OP(GPUCanvasContext, getConfiguration) {
    const WgCanvas* k = w->self;
    JSContext* cx     = w->cx;
    if (!k->device)
        return JS_NULL;
    const JSValue o = js_object(cx), tone = js_object(cx), views = js_array(cx, NULL, 0);
    const WebEnum* f = wg_enum("GPUTextureFormat");
    for (size_t i = 0; i < k->like.also.n; i++)
        js_array_push(cx, views, js_string(cx, str_c(f->v[k->like.also.p[i]])));
    js_set(cx, tone, S("mode"), js_string(cx, S("standard")));
    js_set(cx, o, S("device"), web_obj_js(k->device));
    js_set(cx, o, S("format"), js_string(cx, str_c(f->v[k->like.format])));
    js_set(cx, o, S("usage"), js_number(k->like.usage));
    js_set(cx, o, S("viewFormats"), views);
    js_set(cx, o, S("colorSpace"),
           js_string(cx, str_c(wg_enum("PredefinedColorSpace")->v[k->space])));
    js_set(cx, o, S("toneMapping"), tone);
    js_set(cx, o, S("alphaMode"), js_string(cx, str_c(wg_enum("GPUCanvasAlphaMode")->v[k->alpha])));
    return o;
}

WEB_OP(GPUCanvasContext, getCurrentTexture) {
    WgCanvas* k = w->self;
    if (!k->device)
        return web_fail(w, "InvalidStateError", "The context is not configured.");
    if (!k->current) {
        WgTexture like = k->like;
        like.w         = (u32)k->c.w;
        like.h         = (u32)k->c.h;
        like.d = like.levels = like.samples = 1;
        like.dim                            = WE_GPUTextureDimension_2d;
        like.also                           = (__typeof__(like.also)){0};
        for (size_t i = 0; i < k->like.also.n; i++)
            vec_push(&like.also, k->like.also.p[i]);
        k->current = wg_texture_new(k->device, &like, (Str){0});
        k->drawn   = true;
        ctx_drawn(&k->c);
    }
    return web_obj_js(k->current);
}

/**
 * Ask for the picture of this frame, whose texture is no longer for script.
 * @param k (WgCanvas*)
 * @return (void)
 */
static void ask_picture(WgCanvas* k) {
    WgTexture* t = k->current;
    k->drawn     = false;
    k->current   = NULL;
    if (!t->o.id || k->device->lost) {
        t->o.destroyed = true;
        return;
    }
    t->o.destroyed = true;
    k->picture     = t;
    wg_ask(k->device, WG_ASK_PICTURE, k->c.o.self, t->o.t.o.self);
}

/**
 * Write the commands that bring a picture.
 * @param c (CanvasCtx*)
 * @param t (WgTexture*)
 * @param room (u64) where it goes
 * @return (u64) its bytes
 */
u64 wg_canvas_ask(CanvasCtx* c, WgTexture* t, u64 room) {
    WgCanvas* k = (WgCanvas*)c;
    if (k->picture != t || !t->o.id) {
        if (k->picture == t)
            k->picture = NULL;
        wg_free(t);
        return 0;
    }
    Gpu* g          = t->o.share->gpu;
    const u32 row   = t->w * 4;
    const bool wide = t->format == WE_GPUTextureFormat_rgba16float;
    u32 id          = t->o.id;
    if (wide) {
        id = gpu_new_id(g);
        gpu_put(g, GPU_TEXTURE_NEW,
                &(GpuTexture){.id         = id,
                              .format     = MTL_BGRA8,
                              .samples    = 1,
                              .levels     = 1,
                              .w          = t->w,
                              .h_         = t->h,
                              .d          = 1,
                              .renderable = true},
                sizeof(GpuTexture), NULL, 0);
        const f32 w = (f32)t->w, h = (f32)t->h;
        gpu_put(g, GPU_TEXTURE_DRAW,
                &(GpuCopy){.from = t->o.id,
                           .to   = id,
                           .rect = {0, 0, w, h, 0, 0, w, h},
                           .clip = {0, 0, t->w, t->h},
                           .base = GL_BASE_FLOAT,
                           .mask = 15},
                sizeof(GpuCopy), NULL, 0);
    }
    gpu_put(g, GPU_TEXTURE_READ,
            &(GpuRegion){.id          = id,
                         .w           = t->w,
                         .h_          = t->h,
                         .d           = 1,
                         .row_bytes   = row,
                         .image_bytes = row * t->h,
                         .room        = room},
            sizeof(GpuRegion), NULL, 0);
    if (wide) {
        gpu_put(g, GPU_FREE, &(GpuFree){.id = id}, sizeof(GpuFree), NULL, 0);
        gpu_drop_id(g, id);
    }
    wg_free(t);
    return (u64)row * t->h;
}

/**
 * Copy a row as pages show it: premultiplied, and opaque where alpha has no meaning.
 * @param k (const WgCanvas*)
 * @param from (const u32*)
 * @param to (u32*)
 * @param n (int)
 * @param red_first (bool)
 * @return (void)
 */
static void show_row(const WgCanvas* k, const u32* from, u32* to, int n, bool red_first) {
    const bool opaque = k->alpha == WE_GPUCanvasAlphaMode_opaque;
    for (int x = 0; x < n; x++) {
        u32 p = from[x];
        if (red_first)
            p = (p & 0xFF00FF00u) | (p & 255) << 16 | (p >> 16 & 255);
        const u32 a = p >> 24;
        if (opaque) {
            p |= 0xFF000000u;
        } else if (a < 255) {
            const u32 r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
            p = a << 24 | MIN(r, a) << 16 | MIN(g, a) << 8 | MIN(b, a);
        }
        to[x] = p;
    }
}

/**
 * Take a picture that has come.
 * @param c (CanvasCtx*)
 * @param t (const WgTexture*)
 * @param p (const u8*) NULL: the chip is lost
 * @return (void)
 */
void wg_canvas_taken(CanvasCtx* c, const WgTexture* t, const u8* p) {
    WgCanvas* k = (WgCanvas*)c;
    if (k->picture != t)
        return;
    k->picture = NULL;
    if (!p || (int)t->w != c->w || (int)t->h != c->h)
        return;
    canvas_settle_fluid();
    if (!c->s || c->s->w != c->w || c->s->h != c->h) {
        Surface* s = surface_new(c->w, c->h);
        if (!s)
            return;
        ctx_put(c, s);
    }
    for (int y = 0; y < c->h; y++)
        show_row(k, (const u32*)(const void*)(p + (size_t)y * t->w * 4),
                 c->s->px + (size_t)y * (size_t)c->s->stride, c->w,
                 t->format == WE_GPUTextureFormat_rgba8unorm);
    c->s->inked = true;
    ctx_drawn(c);
}

/**
 * Bring the bitmap of a context up to date before somebody looks at it.
 * @param c (CanvasCtx*)
 * @return (void)
 */
void gpu_sync(CanvasCtx* c) {
    WgCanvas* k = (WgCanvas*)c;
    if (k->drawn && k->current)
        ask_picture(k);
    const f64 until = now_ms() + SYNC_MS;
    while (k->picture && !k->picture->o.share->answering && now_ms() < until)
        wg_settle(k->picture->o.share, 100);
}

/**
 * Start over: the canvas got another size.
 * @param c (CanvasCtx*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void gpu_resized(CanvasCtx* c, int w, int h) {
    WgCanvas* k = (WgCanvas*)c;
    expire(k);
    blank(k);
    c->w = w;
    c->h = h;
}

/**
 * Tell whether a context is of a page.
 * @param k (const WgCanvas*)
 * @param w (Web*)
 * @return (bool)
 */
static bool shows_in(const WgCanvas* k, Web* w) {
    return k->c.o.w == w && js_is_live(w->rt->rt, k->c.o.self);
}

/**
 * Tell whether the frames of the page show a canvas.
 * @param k (const WgCanvas*)
 * @return (bool)
 */
static bool on_page(const WgCanvas* k) {
    const Element* e = ctx_el(&k->c);
    return e && e->n.in_document;
}

/**
 * Tell whether pictures are on their way.
 * @param w (Web*)
 * @return (bool)
 */
bool web_webgpu_waiting(Web* w) {
    for (const WgCanvas* k = g_canvases; k; k = k->next)
        if (shows_in(k, w) && (k->picture || (k->drawn && k->current && on_page(k))))
            return true;
    return false;
}

/**
 * Tell whether the chip is two frames of a page behind: the next one has to wait.
 * @param w (Web*)
 * @return (bool)
 */
bool web_webgpu_busy(Web* w) {
    for (WgCanvas* k = g_canvases; k; k = k->next) {
        if (!shows_in(k, w) || !k->picture || !k->drawn || !k->device)
            continue;
        wg_settle(k->picture->o.share, 0);
        if (k->picture)
            return true;
        ask_picture(k);
    }
    return false;
}

/**
 * Have what was drawn on the canvases of a page in their bitmaps now, for a picture of the page
 * that cannot wait for a later frame.
 * @param w (Web*)
 * @return (void)
 */
void web_settle_gpu(Web* w) {
    for (WgCanvas* k = g_canvases; k; k = k->next)
        if (shows_in(k, w) && k->device && on_page(k))
            gpu_sync(&k->c);
}

/**
 * Show what was drawn since the last frame.
 * @param w (Web*)
 * @return (void)
 */
void web_present_gpu(Web* w) {
    WgCanvas* asked = NULL;
    bool late       = false;
    for (WgCanvas* k = g_canvases; k; k = k->next) {
        if (!shows_in(k, w) || !k->device)
            continue;
        if (k->picture) {
            wg_settle(k->picture->o.share, k->drawn ? SOON_MS : 0);
            late = true;
        }
        if (k->picture || !k->drawn || !k->current || !on_page(k))
            continue;
        ask_picture(k);
        asked = k;
    }
    if (!asked || !asked->device)
        return;
    wg_settle(asked->device->o.share, 0);
    asked->overlaps = late && asked->overlaps < OVERLAPS_MAX ? asked->overlaps + 1 : 0;
    if (!asked->overlaps && asked->picture)
        wg_settle(asked->device->o.share, SOON_MS);
}
