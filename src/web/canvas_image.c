#include "canvas.h"
#define CTX ((CanvasCtx*)w->self)
#define N(i) (w->a[i].d)
#define HOLD(v) __asm__ volatile("" : : "r"(v))

/**
 * Copy a w by h region of s at x, y into a new surface; NULL when it cannot be made.
 * @param s (const Surface*)
 * @param x (int)
 * @param y (int)
 * @param w (int)
 * @param h (int)
 * @return (Surface*)
 */
Surface* surface_copy(const Surface* s, int x, int y, int w, int h) {
    Surface* o = surface_new(w, h);
    if (!o || !s)
        return o;
    o->inked = s->inked;
    int x0 = MAX(x, 0), y0 = MAX(y, 0), x1 = (int)MIN((i64)x + w, s->w),
        y1 = (int)MIN((i64)y + h, s->h);
    if (x0 < x1)
        for (int k = y0; k < y1; k++)
            memcpy(o->px + (size_t)(k - y) * (size_t)o->stride + (x0 - x),
                   s->px + (size_t)k * (size_t)s->stride + x0, (size_t)(x1 - x0) * 4);
    return o;
}
#if defined(__ARM_NEON) && defined(__aarch64__)
#include <arm_neon.h>

/**
 * Red and blue change places.
 * @param d (u8*)
 * @param s (const u8*)
 * @param n (size_t)
 * @return (size_t)
 */
static size_t swizzle_opaque(u8* d, const u8* s, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        uint8x16x4_t v = vld4q_u8(s + i * 4);
        if (vminvq_u8(v.val[3]) != 255)
            break;
        uint8x16_t t = v.val[0];
        v.val[0]     = v.val[2];
        v.val[2]     = t;
        vst4q_u8(d + i * 4, v);
    }
    return i;
}
#else
/**
 * Red and blue change places.
 * @param d (u8*)
 * @param s (const u8*)
 * @param n (size_t)
 * @return (size_t)
 */
static size_t swizzle_opaque(u8* d, const u8* s, size_t n) {
    typedef u8 u8x16 __attribute__((vector_size(16)));
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        u32 p[4];
        u8x16 v;
        memcpy(p, s + i * 4, 16);
        if ((p[0] & p[1] & p[2] & p[3]) >> 24 != 255)
            break;
        memcpy(&v, p, 16);
        v = __builtin_shufflevector(v, v, 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
        memcpy(d + i * 4, &v, 16);
    }
    return i;
}
#endif
/**
 * Multiply two values of 0..255 as fractions, rounded exactly.
 * @param c (u32)
 * @param a (u32)
 * @return (u32)
 */
static inline u32 mul255(u32 c, u32 a) {
    u32 v = c * a + 128;
    return (v + (v >> 8)) >> 8;
}

/**
 * Convert n straight-alpha RGBA pixels to premultiplied surface pixels.
 * @param dst (u32*)
 * @param s (const u8*)
 * @param n (size_t)
 * @return (void)
 */
void surface_from_rgba(u32* dst, const u8* s, size_t n) {
    for (size_t i = 0; i < n;) {
        i += swizzle_opaque((u8*)(dst + i), s + i * 4, n - i);
        for (size_t e = MIN(i + 16, n); i < e; i++) {
            u32 r = s[i * 4], g = s[i * 4 + 1], b = s[i * 4 + 2], a = s[i * 4 + 3];
            dst[i] = a == 255 ? 0xFF000000u | r << 16 | g << 8 | b
                              : a << 24 | mul255(r, a) << 16 | mul255(g, a) << 8 | mul255(b, a);
        }
    }
}

/**
 * Convert n premultiplied surface pixels to straight-alpha RGBA bytes.
 * @param d (u8*)
 * @param src (const u32*)
 * @param n (size_t)
 * @return (void)
 */
void surface_to_rgba(u8* d, const u32* src, size_t n) {
    for (size_t i = 0; i < n;) {
        i += swizzle_opaque(d + i * 4, (const u8*)(src + i), n - i);
        for (size_t e = MIN(i + 16, n); i < e; i++) {
            u32 p = src[i], a = p >> 24, r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
            if (!a)
                r = g = b = 0;
            else if (a != 255) {
                u32 h = a / 2;
                r     = MIN((r * 255 + h) / a, 255);
                g     = MIN((g * 255 + h) / a, 255);
                b     = MIN((b * 255 + h) / a, 255);
            }
            d[i * 4]     = (u8)r;
            d[i * 4 + 1] = (u8)g;
            d[i * 4 + 2] = (u8)b;
            d[i * 4 + 3] = (u8)a;
        }
    }
}

/**
 * The bitmap is sRGB; ImageData may be in one of the other predefined spaces.
 * @param c (f32[3])
 * @param cs (u8)
 * @param to_srgb (bool)
 * @return (void)
 */
static void space_convert(f32 c[3], u8 cs, bool to_srgb) {
    static const f32 p3_srgb[9] = {1.2249401763f,  -0.2249401763f, 0,
                                   -0.0420569547f, 1.0420569547f,  0,
                                   -0.0196375546f, -0.0786360456f, 1.0982736001f};
    static const f32 srgb_p3[9] = {0.8224619687f, 0.1775380313f, 0,
                                   0.0331941989f, 0.9668058011f, 0,
                                   0.0170826307f, 0.0723974407f, 0.9105199286f};
    if (cs == WE_PredefinedColorSpace_srgb)
        return;
    bool p3 =
        cs == WE_PredefinedColorSpace_display_p3 || cs == WE_PredefinedColorSpace_display_p3_linear;
    bool in_linear  = to_srgb && (cs == WE_PredefinedColorSpace_srgb_linear ||
                                  cs == WE_PredefinedColorSpace_display_p3_linear);
    bool out_linear = !to_srgb && (cs == WE_PredefinedColorSpace_srgb_linear ||
                                   cs == WE_PredefinedColorSpace_display_p3_linear);
    f32 l[3], o[3];
    for (int i = 0; i < 3; i++)
        o[i] = l[i] = in_linear ? c[i] : srgb_to_linear(c[i]);
    const f32* m = to_srgb ? p3_srgb : srgb_p3;
    if (p3)
        for (int i = 0; i < 3; i++)
            o[i] = m[i * 3] * l[0] + m[i * 3 + 1] * l[1] + m[i * 3 + 2] * l[2];
    for (int i = 0; i < 3; i++)
        c[i] = out_linear ? o[i] : linear_to_srgb(o[i]);
}

/**
 * Convert a 16-bit float to f32.
 * @param h (u16)
 * @return (f32)
 */
f32 half_to(u16 h) {
    i32 e = h >> 10 & 31, m = h & 1023;
    f32 v = e == 31 ? (m ? NAN : INFINITY)
            : e     ? ldexpf((f32)(m + 1024), e - 25)
                    : ldexpf((f32)m, -24);
    return h >> 15 ? -v : v;
}

/**
 * Convert 0..1 to 0..255, rounded and clamped; NaN gives 0.
 * @param v (f32)
 * @return (u8)
 */
static u8 unit8(f32 v) { return v > 0 ? (u8)(MIN(v, 1) * 255 + 0.5f) : 0; }

/**
 * Free the surface of an image source when the source owns it.
 * @param i (ImgSrc*)
 * @return (void)
 */
void img_source_free(ImgSrc* i) {
    if (i->own)
        surface_free((Surface*)i->s);
    i->s = NULL;
}

/**
 * Bring the pixels of a picture to its natural size: a video may be decoded smaller than it is.
 * @param i (ImgSrc*)
 * @return (bool) false: too large
 */
bool img_source_resize(ImgSrc* i) {
    const int w = (int)i->w, h = (int)i->h;
    if (i->s->w == w && i->s->h == h)
        return true;
    Surface* d = surface_new(w, h);
    if (!d)
        return false;
    Canvas* c = canvas_new(d);
    canvas_draw_image(c, i->s, (Rect){0, 0, (f32)i->s->w, (f32)i->s->h},
                      (Rect){0, 0, (f32)w, (f32)h}, true);
    canvas_free(c);
    d->inked = i->s->inked;
    img_source_free(i);
    i->s   = d;
    i->own = true;
    return true;
}

/**
 * Read a CanvasImageSource: 1 usable, 0 nothing to draw yet, -1 threw.
 * @param w (WCall*)
 * @param v (const WVal*)
 * @param o (ImgSrc*)
 * @return (int)
 */
int img_source(WCall* w, const WVal* v, ImgSrc* o) {
    WebIfaceId id = web_iface_of(v->v);
    *o            = (ImgSrc){.clean = true};
    if (id == WI_ImageBitmap) {
        ImageBitmap* b = v->p;
        if (!b->s) {
            web_fail(w, "InvalidStateError", "The image source is detached.");
            return -1;
        }
        *o = (ImgSrc){.s      = image_bitmap_surface(b),
                      .w      = (f32)b->s->w,
                      .h      = (f32)b->s->h,
                      .clean  = b->clean,
                      .bitmap = true};
        return 1;
    }
    if (id == WI_HTMLCanvasElement || id == WI_OffscreenCanvas) {
        CanvasCtx* c;
        u32 cw, ch;
        if (id == WI_OffscreenCanvas) {
            OffCanvas* f = v->p;
            if (f->detached) {
                web_fail(w, "InvalidStateError", "The image source is detached.");
                return -1;
            }
            c  = off_ctx(f);
            cw = (u32)MIN(f->w, UINT32_MAX);
            ch = (u32)MIN(f->h, UINT32_MAX);
        } else {
            c = canvas_ctx(v->p);
            canvas_dims(v->p, &cw, &ch);
        }
        if (!cw || !ch) {
            web_fail(w, "InvalidStateError",
                     "The image argument is a canvas element with a width or height of 0.");
            return -1;
        }
        ctx_sync(c);
        if (c)
            o->clean = c->clean;
        ctx_sync(c);
        o->bitmap = true;
        o->w      = (f32)cw;
        o->h      = (f32)ch;
        if (c && c->s) {
            o->s = c->s;
            o->w = (f32)c->s->w;
            o->h = (f32)c->s->h;
        }
        return c && c->s ? 1 : 0;
    }
    Element* e = v->p;
    Web* ow    = web_of_node(&e->n);
    if (!ow->page)
        return 0;
    int nw = 0, nh = 0;
    bool complete, broken;
    if (id == WI_HTMLVideoElement) {
        o->s = web_av_picture(e, &nw, &nh, &o->clean);
        o->w = (f32)nw;
        o->h = (f32)nh;
        return o->s != NULL;
    }
    o->s = page_image_surface(ow->page, e, &nw, &nh, &complete, &broken);
    if (el_has(e, A_src) && !str_trim(el_get(e, A_src)).n)
        return 0;
    if (broken) {
        web_fail(w, "InvalidStateError", "The HTMLImageElement provided is in the 'broken' state.");
        return -1;
    }
    if (!o->s || !complete)
        return 0;
    o->w     = nw > 0 ? (f32)nw : (f32)o->s->w;
    o->h     = nh > 0 ? (f32)nh : (f32)o->s->h;
    o->clean = !page_image_foreign(e);
    return nw > 0 && nh > 0;
}

typedef struct ImgOp {
    const Surface* s;
    Rect src, dst;
    bool smooth;
} ImgOp;

/**
 * CDrawFn that paints an ImgOp.
 * @param c (CanvasCtx*)
 * @param base (CMat)
 * @param ud (void*)
 * @return (void)
 */
static void draw_img(CanvasCtx* c, CMat base, void* ud) {
    const ImgOp* o = ud;
    canvas_set_transform(c->cv, cm_f(cm_mul(base, c->st.m)));
    canvas_draw_image(c->cv, o->s, o->src, o->dst, o->smooth);
}

WEB_OP(CanvasDrawImage, drawImage) {
    CanvasCtx* c = CTX;
    ImgSrc i;
    for (int k = 1; k < 3 + w->overload * 2 + (w->overload == 2) * 2; k++)
        if (!isfinite(N(k)))
            return JS_UNDEFINED;
    int r = img_source(w, &w->a[0], &i);
    if (r < 0)
        return JS_EXCEPTION;
    if (!r && !i.bitmap)
        return JS_UNDEFINED;
    f64 s[4] = {0, 0, i.w, i.h}, d[4] = {N(1), N(2), i.w, i.h};
    if (w->overload == 1) {
        d[2] = N(3);
        d[3] = N(4);
    }
    if (w->overload == 2)
        for (int k = 0; k < 4; k++) {
            s[k] = N(k + 1);
            d[k] = N(k + 5);
        }
    for (int k = 0; k < 2; k++) {
        if (s[k + 2] < 0) {
            s[k] += s[k + 2];
            s[k + 2] = -s[k + 2];
        }
        if (d[k + 2] < 0) {
            d[k] += d[k + 2];
            d[k + 2] = -d[k + 2];
        }
        if (s[k + 2] == 0 || d[k + 2] == 0)
            return JS_UNDEFINED;
    }
    if (!i.clean)
        c->clean = false;
    Surface* own = NULL;
    if (!r) {
        if (!(own = surface_new(1, 1)))
            return JS_UNDEFINED;
        i.s = own;
    }
    f64 kx = i.s->w / (f64)i.w, ky = i.s->h / (f64)i.h;
    ImgOp o = {i.s,
               {(f32)(s[0] * kx), (f32)(s[1] * ky), (f32)(s[2] * kx), (f32)(s[3] * ky)},
               {(f32)d[0], (f32)d[1], (f32)d[2], (f32)d[3]},
               c->st.smooth};
    if (i.s == c->s) {
        int x0 = (int)CLAMP(floorf(o.src.x) - 1, 0, i.s->w),
            y0 = (int)CLAMP(floorf(o.src.y) - 1, 0, i.s->h);
        int x1 = (int)CLAMP(ceilf(o.src.x + o.src.w) + 1, x0, i.s->w),
            y1 = (int)CLAMP(ceilf(o.src.y + o.src.h) + 1, y0, i.s->h);
        if (x1 <= x0 || y1 <= y0 || !(own = surface_copy(i.s, x0, y0, x1 - x0, y1 - y0)))
            return JS_UNDEFINED;
        o.s = own;
        o.src.x -= (f32)x0;
        o.src.y -= (f32)y0;
    }
    if (c->s)
        c->s->inked |= i.s->inked;
    ctx_draw(c, mat_rect(cm_f(c->st.m), o.dst), draw_img, &o);
    if (own)
        surface_free(own);
    return JS_UNDEFINED;
}

/**
 * Free the image of a collected pattern.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void pattern_finalize(JSRuntime* rt, void* p) {
    if (((CPattern*)p)->s)
        surface_free(((CPattern*)p)->s);
}

WEB_CLASS(CanvasPattern, .finalize = pattern_finalize);

WEB_OP(CanvasFillStrokeStyles, createPattern) {
    static const char* const names[] = {"repeat", "repeat-x", "repeat-y", "no-repeat"};
    ImgSrc i;
    int r = img_source(w, &w->a[0], &i), k = 0;
    if (r < 0)
        return JS_EXCEPTION;
    Str rep = w->a[1].s;
    if (rep.n) {
        while (k < 4 && !str_eq(rep, str_c(names[k])))
            k++;
        if (k == 4)
            return web_fail(w, "SyntaxError",
                            "The provided type ('" STR_FMT
                            "') is not one of 'repeat', 'no-repeat', 'repeat-x', or 'repeat-y'.",
                            STR_ARG(rep));
    }
    if (!r && !i.bitmap)
        return JS_NULL;
    CPattern* p = web_obj_new(w->w, WI_CanvasPattern, sizeof *p);
    p->rx       = k == 0 || k == 1;
    p->ry       = k == 0 || k == 2;
    p->clean    = i.clean;
    p->m        = CMAT_ID;
    p->scale_x = p->scale_y = 1;
    if (r) {
        p->s = surface_copy(i.s, 0, 0, i.s->w, i.s->h);
        if (p->s)
            surface_freeze(p->s);
        p->scale_x = (f32)i.s->w / i.w;
        p->scale_y = (f32)i.s->h / i.h;
    }
    return p->o.self;
}

WEB_OP(CanvasPattern, setTransform) {
    bool ok;
    CMat m = canvas_mat_arg(w, &w->a[0], &ok);
    if (!ok)
        return JS_EXCEPTION;
    if (cm_finite(m))
        ((CPattern*)w->self)->m = m;
    return JS_UNDEFINED;
}

/**
 * Mark the data array.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void image_data_trace(JSTracer* t, void* p) { js_trace(t, ((ImageData*)p)->data); }

/**
 * Copy an ImageData and its samples into another realm; throws when the buffer is detached.
 * @param to (Web*)
 * @param p (void*)
 * @return (JSValue)
 */
static JSValue image_data_clone(Web* to, void* p) {
    ImageData *d = p, *n;
    u8* b;
    size_t len;
    if (!js_buffer_bytes(d->data, &b, &len, NULL, NULL)) {
        web_throw_dom(web_of(to->cx)->cx, "DataCloneError",
                      "An ImageData object with a detached buffer could not be cloned.");
        return JS_EXCEPTION;
    }
    JSValue buf  = js_arraybuffer(to->cx, b, len);
    n            = web_obj_new(to, WI_ImageData, sizeof *n);
    JSValue self = n->o.self;
    n->w         = d->w;
    n->h         = d->h;
    n->cs        = d->cs;
    n->f16       = d->f16;
    n->data      = js_typed_array(to->cx, d->f16 ? JS_F16 : JS_U8C, buf, 0, d->f16 ? len / 2 : len);
    return self;
}

typedef struct ImageDataHead {
    u32 w, h;
    u8 cs, f16;
} ImageDataHead;

/**
 * Write an ImageDataHead and the samples; false when the buffer is detached.
 * @param w (Web*)
 * @param p (void*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool image_data_save(Web* w, void* p, Buf* out) {
    const ImageData* d = p;
    ImageDataHead h    = {0};
    h.w                = d->w;
    h.h                = d->h;
    h.cs               = d->cs;
    h.f16              = d->f16;
    u8* b;
    size_t len;
    if (!js_buffer_bytes(d->data, &b, &len, NULL, NULL))
        return false;
    buf_put(out, &h, sizeof h);
    buf_put(out, b, len);
    return true;
}

/**
 * Rebuild an ImageData from what image_data_save wrote; null when it is malformed.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @param s (Str)
 * @return (JSValue)
 */
static JSValue image_data_load(Web* w, WebIfaceId id, Str s) {
    ImageDataHead h;
    if (s.n < sizeof h)
        return JS_NULL;
    memcpy(&h, s.p, sizeof h);
    size_t len = s.n - sizeof h;
    if (h.cs > 3 || h.f16 > 1 || !h.w || !h.h || (u64)h.w * h.h > INT32_MAX ||
        len != (u64)h.w * h.h * (h.f16 ? 8 : 4))
        return JS_NULL;
    JSValue buf  = js_arraybuffer(w->cx, s.p + sizeof h, len);
    ImageData* d = web_obj_new(w, id, sizeof *d);
    JSValue self = d->o.self;
    d->w         = h.w;
    d->h         = h.h;
    d->cs        = h.cs;
    d->f16       = h.f16;
    d->data      = js_typed_array(w->cx, h.f16 ? JS_F16 : JS_U8C, buf, 0, h.f16 ? len / 2 : len);
    return self;
}

WEB_CLASS(ImageData, .trace = image_data_trace, .clone = image_data_clone, .save = image_data_save,
          .load = image_data_load);
#define DATA ((ImageData*)w->self)

/**
 * data: the array to use, or JS_UNDEFINED for a new one.
 * @param w (WCall*)
 * @param sw (u32)
 * @param sh (u32)
 * @param cs (u8)
 * @param f16 (bool)
 * @param data (JSValue)
 * @return (ImageData*) NULL: threw
 */
ImageData* image_data_new(WCall* w, u32 sw, u32 sh, u8 cs, bool f16, JSValue data) {
    if (js_is_undefined(data)) {
        u64 n = (u64)sw * sh * 4;
        if (sw > INT32_MAX || sh > INT32_MAX || (u64)sw * sh > INT32_MAX || n > INT32_MAX) {
            web_range_error(w, "Out of memory at ImageData creation");
            return NULL;
        }
        JSValue buf = js_arraybuffer(w->cx, NULL, (size_t)(f16 ? n * 2 : n));
        if (js_is_exception(buf))
            return NULL;
        data = js_typed_array(w->cx, f16 ? JS_F16 : JS_U8C, buf, 0, (size_t)n);
        if (js_is_exception(data))
            return NULL;
    }
    ImageData* d = web_obj_new(w->w, WI_ImageData, sizeof *d);
    JSValue self = d->o.self;
    d->data      = data;
    d->w         = sw;
    d->h         = sh;
    d->cs        = cs;
    d->f16       = f16;
    HOLD(self);
    w->keep = self;
    return d;
}

/**
 * Return the wrapper of d, or JS_EXCEPTION for NULL.
 * @param d (ImageData*)
 * @return (JSValue)
 */
static JSValue data_js(ImageData* d) { return d ? d->o.self : JS_EXCEPTION; }

WEB_GET(ImageData, width) { return js_number(DATA->w); }

WEB_GET(ImageData, height) { return js_number(DATA->h); }

WEB_GET(ImageData, data) { return DATA->data; }

/**
 * Return the IDL string of a predefined color space.
 * @param w (Web*)
 * @param cs (u8)
 * @return (JSValue)
 */
static JSValue space_name(Web* w, u8 cs) {
    static const char* const n[] = {"srgb", "srgb-linear", "display-p3", "display-p3-linear"};
    return web_str(w, str_c(n[cs]));
}

WEB_GET(ImageData, colorSpace) { return space_name(w->w, DATA->cs); }

WEB_GET(ImageData, pixelFormat) {
    return web_str(w->w, DATA->f16 ? S("rgba-float16") : S("rgba-unorm8"));
}

/**
 * Return the colorSpace member of ImageDataSettings, or dflt when absent.
 * @param s (const WVal*)
 * @param dflt (u8)
 * @return (u8)
 */
static u8 settings_space(const WVal* s, u8 dflt) {
    const WVal* c = &s->dict[WD_ImageDataSettings_colorSpace];
    return c->has ? (u8)c->e : dflt;
}

/**
 * Tell whether ImageDataSettings ask for 16-bit float samples.
 * @param s (const WVal*)
 * @return (bool)
 */
static bool settings_f16(const WVal* s) {
    return s->dict[WD_ImageDataSettings_pixelFormat].e == WE_ImageDataPixelFormat_rgba_float16;
}

WEB_CTOR(ImageData) {
    if (w->overload == 0) {
        u32 sw = w->a[0].u, sh = w->a[1].u;
        if (!sw || !sh)
            return web_fail(w, "IndexSizeError", "The source %s is zero or not a number.",
                            sw ? "height" : "width");
        return data_js(image_data_new(w, sw, sh, settings_space(&w->a[2], 0),
                                      settings_f16(&w->a[2]), JS_UNDEFINED));
    }
    u8* b;
    size_t n;
    JSArrayType t;
    bool view;
    u32 sw          = w->a[1].u;
    const WVal* set = &w->a[3];
    if (!js_buffer_bytes(w->a[0].v, &b, &n, &t, &view))
        return web_fail(w, "InvalidStateError", "The input data has been detached.");
    bool f16 = t == JS_F16;
    if (f16)
        n /= 2;
    if (f16 != settings_f16(set))
        return web_fail(w, "InvalidStateError",
                        "The pixelFormat setting does not match the type of the input data.");
    if (!n)
        return web_fail(w, "InvalidStateError", "The input data has zero elements.");
    if (n % 4)
        return web_fail(w, "InvalidStateError", "The input data length is not a multiple of 4.");
    n /= 4;
    if (!sw)
        return web_fail(w, "IndexSizeError", "The source width is zero or not a number.");
    if (n % sw)
        return web_fail(w, "IndexSizeError",
                        "The input data length is not a multiple of (4 * width).");
    if (w->argc > 2 && w->a[2].has && w->a[2].u != n / sw)
        return web_fail(w, "IndexSizeError",
                        "The input data length is not equal to (4 * width * height).");
    return data_js(image_data_new(w, sw, (u32)(n / sw), settings_space(set, 0), f16, w->a[0].v));
}

WEB_OP(CanvasImageData, createImageData) {
    u8 cs = CTX->cspace;
    if (w->overload == 1) {
        ImageData* d = w->a[0].p;
        return data_js(image_data_new(w, d->w, d->h, d->cs, d->f16, JS_UNDEFINED));
    }
    i64 sw = w->a[0].i, sh = w->a[1].i;
    if (!sw || !sh)
        return web_fail(w, "IndexSizeError", "The source %s is 0.", sw ? "height" : "width");
    return data_js(image_data_new(w, (u32)llabs(sw), (u32)llabs(sh), settings_space(&w->a[2], cs),
                                  settings_f16(&w->a[2]), JS_UNDEFINED));
}

WEB_OP(CanvasImageData, getImageData) {
    CanvasCtx* c = CTX;
    i64 x = w->a[0].i, y = w->a[1].i, sw = w->a[2].i, sh = w->a[3].i;
    if (!sw || !sh)
        return web_fail(w, "IndexSizeError", "The source %s is 0.", sw ? "height" : "width");
    if (!c->clean)
        return web_fail(w, "SecurityError", "The canvas has been tainted by cross-origin data.");
    if (sw < 0) {
        x += sw;
        sw = -sw;
    }
    if (sh < 0) {
        y += sh;
        sh = -sh;
    }
    u8 cs        = settings_space(&w->a[4], c->cspace);
    bool f16     = settings_f16(&w->a[4]);
    ImageData* d = image_data_new(w, (u32)sw, (u32)sh, cs, f16, JS_UNDEFINED);
    u8* p;
    size_t n;
    if (!d)
        return JS_EXCEPTION;
    if (!c->s || !js_buffer_bytes(d->data, &p, &n, NULL, NULL))
        return d->o.self;
    i64 x0 = MAX(x, 0), x1 = MIN(x + sw, c->w), y0 = MAX(y, 0), y1 = MIN(y + sh, c->h);
    if (x0 >= x1 || y0 >= y1)
        return d->o.self;
    ctx_read(c);
    Surface* own    = surface_masked(w->w, c->s, (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0));
    const u32* from = own ? own->px : c->s->px + (size_t)y0 * (size_t)c->s->stride + x0;
    size_t stride   = (size_t)(own ? own->stride : c->s->stride);
    bool plain      = !f16 && !cs;
    for (i64 k = y0; plain && k < y1; k++)
        surface_to_rgba(p + ((k - y) * sw + (x0 - x)) * 4, from + (size_t)(k - y0) * stride,
                        (size_t)(x1 - x0));
    for (i64 k = y0; !plain && k < y1; k++)
        for (i64 i = x0; i < x1; i++) {
            u32 px = from[(size_t)(k - y0) * stride + (size_t)(i - x0)], a = px >> 24;
            f32 v[4] = {0, 0, 0, (f32)a / 255};
            if (a) {
                v[0] = MIN((f32)(px >> 16 & 255) / (f32)a, 1);
                v[1] = MIN((f32)(px >> 8 & 255) / (f32)a, 1);
                v[2] = MIN((f32)(px & 255) / (f32)a, 1);
                space_convert(v, cs, false);
            }
            size_t at = (size_t)((k - y) * sw + (i - x)) * 4;
            for (int q = 0; q < 4; q++)
                if (f16)
                    ((u16*)(void*)p)[at + (size_t)q] = half_of(v[q]);
                else
                    p[at + (size_t)q] = unit8(v[q]);
        }
    surface_free(own);
    return d->o.self;
}

WEB_OP(CanvasImageData, putImageData) {
    CanvasCtx* c = CTX;
    ImageData* d = w->a[0].p;
    i64 dx = w->a[1].i, dy = w->a[2].i, x = 0, y = 0, rw = d->w, rh = d->h;
    u8* p;
    size_t n;
    if (!js_buffer_bytes(d->data, &p, &n, NULL, NULL) || n < (u64)d->w * d->h * (d->f16 ? 8 : 4))
        return web_fail(w, "InvalidStateError", "The source data has been detached.");
    if (w->overload == 1) {
        x  = w->a[3].i;
        y  = w->a[4].i;
        rw = w->a[5].i;
        rh = w->a[6].i;
        if (rw < 0) {
            x += rw;
            rw = -rw;
        }
        if (rh < 0) {
            y += rh;
            rh = -rh;
        }
        if (x < 0) {
            rw += x;
            x = 0;
        }
        if (y < 0) {
            rh += y;
            y = 0;
        }
        rw = MIN(rw, (i64)d->w - x);
        rh = MIN(rh, (i64)d->h - y);
    }
    if (!c->s)
        return JS_UNDEFINED;
    i64 x0 = MAX(x, -dx), y0 = MAX(y, -dy), x1 = MIN(x + rw, c->w - dx),
        y1 = MIN(y + rh, c->h - dy);
    if (x0 >= x1 || y0 >= y1)
        return JS_UNDEFINED;
    ctx_sync(c);
    canvas_settle_fluid();
    if (x1 - x0 == c->w && y1 - y0 == c->h)
        c->s->inked = false;
    for (i64 k = y0; k < y1; k++) {
        u32* o    = c->s->px + (size_t)(k + dy) * (size_t)c->s->stride + (x0 + dx);
        size_t at = (size_t)(k * d->w + x0), m = (size_t)(x1 - x0);
        if (!d->f16 && !d->cs)
            surface_from_rgba(o, p + at * 4, m);
        else
            for (size_t i = 0; i < m; i++) {
                f32 v[4];
                for (size_t q = 0; q < 4; q++)
                    v[q] = d->f16 ? half_to(((u16*)(void*)p)[(at + i) * 4 + q])
                                  : (f32)p[(at + i) * 4 + q] / 255;
                space_convert(v, d->cs, true);
                u8 px[4] = {unit8(v[0]), unit8(v[1]), unit8(v[2]), unit8(v[3])};
                surface_from_rgba(o + i, px, 1);
            }
        if (c->opaque)
            for (size_t i = 0; i < m; i++)
                o[i] |= 0xFF000000u;
    }
    ctx_drawn(c);
    return JS_UNDEFINED;
}
