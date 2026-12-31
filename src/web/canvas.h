#ifndef WEB_CANVAS_H
#define WEB_CANVAS_H
#include "internal.h"

typedef struct CMat {
    f64 a, b, c, d, e, f;
} CMat;

#define CMAT_ID ((CMat){1, 0, 0, 1, 0, 0})

/**
 * Return the matrix that applies n first, then m.
 * @param m (CMat)
 * @param n (CMat)
 * @return (CMat)
 */
static inline CMat cm_mul(CMat m, CMat n) {
    return (CMat){m.a * n.a + m.c * n.b, m.b * n.a + m.d * n.b,       m.a * n.c + m.c * n.d,
                  m.b * n.c + m.d * n.d, m.a * n.e + m.c * n.f + m.e, m.b * n.e + m.d * n.f + m.f};
}

/**
 * Convert to the single-precision matrix of gfx.
 * @param m (CMat)
 * @return (Mat)
 */
static inline Mat cm_f(CMat m) {
    return (Mat){(f32)m.a, (f32)m.b, (f32)m.c, (f32)m.d, (f32)m.e, (f32)m.f};
}

/**
 * Tell whether all six numbers are finite.
 * @param m (CMat)
 * @return (bool)
 */
static inline bool cm_finite(CMat m) {
    return isfinite(m.a) && isfinite(m.b) && isfinite(m.c) && isfinite(m.d) && isfinite(m.e) &&
           isfinite(m.f);
}

/**
 * Compare two matrices for exact equality.
 * @param a (CMat)
 * @param b (CMat)
 * @return (bool)
 */
static inline bool cm_eq(CMat a, CMat b) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d && a.e == b.e && a.f == b.f;
}

/**
 * Store the inverse of m in *o; false when m has none that is finite.
 * @param m (CMat)
 * @param o (CMat*)
 * @return (bool)
 */
static inline bool cm_invert(CMat m, CMat* o) {
    f64 s = MAX(MAX(fabs(m.a), fabs(m.b)), MAX(fabs(m.c), fabs(m.d)));
    if (!(s > 0) || !isfinite(s))
        return false;
    f64 a = m.a / s, b = m.b / s, c = m.c / s, d = m.d / s, k = 1 / (a * d - b * c);
    if (!isfinite(k))
        return false;
    *o   = (CMat){d * k / s, -b * k / s, -c * k / s, a * k / s, 0, 0};
    o->e = -(o->a * m.e + o->c * m.f);
    o->f = -(o->b * m.e + o->d * m.f);
    return cm_finite(*o);
}

typedef struct CPath {
    Path p;
    CMat pm;
    Point start, cur;
    u32 rev;
} CPath;

void cpath_sync(CPath* p);
void cpath_reset(CPath* p);

typedef struct Path2D {
    WebObj o;
    CPath path;
} Path2D;

typedef struct CGradient {
    WebObj o;
    PaintKind kind;
    Point p0, p1;
    f32 r0, r1;
    VEC(GradStop) stops, fine;
    bool perceptual, ready;
} CGradient;

typedef struct CPattern {
    WebObj o;
    Surface* s;
    f32 scale_x, scale_y;
    bool rx, ry, clean;
    CMat m;
} CPattern;

typedef struct ImageBitmap {
    WebObj o;
    Surface* s;
    Surface* blended;
    bool clean, straight;
} ImageBitmap;

typedef struct ImageData {
    WebObj o;
    JSValue data;
    u32 w, h;
    u8 cs;
    bool f16;
} ImageData;

typedef struct CPaint {
    Color color;
    JSValue obj;
    CGradient* grad;
    CPattern* pat;
    Str text;
} CPaint;

typedef struct CFont {
    int refs;
    ComputedStyle* cs;
    Str text;
} CFont;

typedef struct CFilter {
    int refs;
    ComputedStyle* cs;
    Str text;
} CFilter;

typedef struct CState {
    CMat m;
    CPaint fill, stroke;
    f64 alpha, line_width, miter, dash_off, blur, sox, soy;
    f32* dash;
    int ndash;
    Color shadow;
    CFont* font;
    CFilter* filter;
    u8 comp, cap, join, quality, align, baseline, dir, kerning, stretch, caps, rendering;
    bool smooth;
    f32 letter, word;
    Str letter_text, word_text, lang;
} CState;

typedef struct OffCanvas OffCanvas;
typedef struct CanvasLink CanvasLink;

typedef struct CanvasCtx {
    WebObj o;
    JSValue host;
    JSValue placeholder;
    OffCanvas* off;
    Surface* s;
    int w, h;
    bool clean, is2d, captured;
    bool is_gl;
    bool is_gpu;
    Document* shown;
    Canvas* cv;
    bool opaque, desync, frequent;
    u8 cspace, ctype, tone;
    CState st;
    VEC(CState) stack;
    CPath path;
    int draws, reads;
} CanvasCtx;

struct OffCanvas {
    WebTarget t;
    u64 w, h;
    JSValue ctx, placeholder;
    bool detached;
    CanvasLink* link;
    bool seat, due;
    f64 sent_at;
};

CanvasCtx* canvas_ctx(Element* canvas);
void canvas_dims(const Element* canvas, u32* w, u32* h);
void ctx_resize(CanvasCtx* c, int w, int h);
Element* ctx_el(const CanvasCtx* c);
void ctx_drawn(CanvasCtx* c);
CanvasCtx* off_ctx(const OffCanvas* o);
void ctx_put(CanvasCtx* c, Surface* s);
Surface* ctx_take(CanvasCtx* c);
JSValue canvas_new_blob(Web* w, Str bytes, Str type);
bool canvas_blob_bytes(JSValue v, Str* bytes);
int canvas_dict(const char* name);
JSValue gl_context_new(WCall* w, bool webgl2, const WVal* d, OffCanvas* off, u64 cw, u64 ch);
void gl_resized(CanvasCtx* c, int w, int h);
void gl_taken(CanvasCtx* c);
bool gl_give(CanvasCtx* c);
void gl_sync(CanvasCtx* c);
JSValue gpu_context_new(WCall* w, OffCanvas* off, u64 cw, u64 ch);
void gpu_resized(CanvasCtx* c, int w, int h);
void gpu_sync(CanvasCtx* c);
CanvasCtx* canvas_seat_new(Web* w, OffCanvas* o);
Surface* canvas_seat_show(CanvasCtx* c, Surface* s, bool clean);
void off_drawn(OffCanvas* o);
void off_unlink(OffCanvas* o);
bool canvas_captured(Element* canvas);
void canvas_capture_soon(Element* canvas);
void ctx_sync(CanvasCtx* c);
void ctx_read(CanvasCtx* c);
void ctx_begin(CanvasCtx* c);
void ctx2d_init(CanvasCtx* c);
void ctx2d_reset(CanvasCtx* c);
void ctx2d_free(CanvasCtx* c);
void ctx2d_trace(JSTracer* t, CanvasCtx* c);

/**
 * Tell whether the first n number arguments are all finite.
 * @param a (const WVal*)
 * @param n (int)
 * @return (bool)
 */
static inline bool finite_n(const WVal* a, int n) {
    for (int i = 0; i < n; i++)
        if (!isfinite(a[i].d))
            return false;
    return true;
}

/**
 * Convert an sRGB component to linear light; negative values are mirrored.
 * @param v (f32)
 * @return (f32)
 */
static inline f32 srgb_to_linear(f32 v) {
    f32 a = fabsf(v);
    return copysignf(a <= 0.04045f ? a / 12.92f : powf((a + 0.055f) / 1.055f, 2.4f), v);
}

/**
 * Convert a linear component to sRGB; negative values are mirrored.
 * @param v (f32)
 * @return (f32)
 */
static inline f32 linear_to_srgb(f32 v) {
    f32 a = fabsf(v);
    return copysignf(a <= 0.0031308f ? a * 12.92f : 1.055f * powf(a, 1 / 2.4f) - 0.055f, v);
}

/**
 * Return the bounds of the whole bitmap in pixels.
 * @param c (const CanvasCtx*)
 * @return (Rect)
 */
static inline Rect ctx_rect(const CanvasCtx* c) { return (Rect){0, 0, (f32)c->w, (f32)c->h}; }

typedef void (*CDrawFn)(CanvasCtx* c, CMat base, void* ud);
void ctx_draw(CanvasCtx* c, Rect dev, CDrawFn fn, void* ud);
bool ctx_paint(CanvasCtx* c, const CPaint* p, Paint* out);
extern const CState cstate_default;

typedef struct ShapeOp {
    const Path* p;
    CMat pm;
    bool evenodd;
    const Stroke* stroke;
    const CPaint* style;
} ShapeOp;

void ctx_shape(CanvasCtx* c, const ShapeOp* o);
ComputedStyle* canvas_style(Web* w, Element* el);
void ctx_stroke_of(const CanvasCtx* c, Stroke* s);
bool canvas_color(Web* w, Element* el, Str s, Color* out);

typedef struct ImgSrc {
    const Surface* s;
    f32 w, h;
    bool clean, own;
    bool bitmap;
} ImgSrc;

int img_source(WCall* w, const WVal* v, ImgSrc* out);
void img_source_free(ImgSrc* i);
bool img_source_resize(ImgSrc* i);
Surface* surface_copy(const Surface* s, int x, int y, int w, int h);
ImageData* image_data_new(WCall* w, u32 sw, u32 sh, u8 cs, bool f16, JSValue data);
Surface* surface_masked(Web* w, const Surface* s, int x, int y, int cw, int ch);
f32 half_to(u16 h);
void surface_from_rgba(u32* dst, const u8* src, size_t n);
void surface_to_rgba(u8* dst, const u32* src, size_t n);
void cfont_unref(CFont* f);
Str cfont_text(const CanvasCtx* c);
CMat canvas_mat_arg(WCall* w, const WVal* dict, bool* ok);
ImageBitmap* image_bitmap_new(Web* w, Surface* s, bool clean);
Surface* image_bitmap_surface(ImageBitmap* b);
Surface* image_bitmap_take(ImageBitmap* b, bool straight);
#endif
