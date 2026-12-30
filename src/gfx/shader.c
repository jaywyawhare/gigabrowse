#include "internal.h"

typedef struct GradSeg {
    f32 lo, hi, org;
    f4 base, slope;
} GradSeg;

/**
 * Turn a shader into one premultiplied colour; always true.
 * @param s (Shader*)
 * @param c (u32)
 * @return (bool)
 */
static bool make_solid(Shader* s, u32 c) {
    s->kind   = SH_SOLID;
    s->solid  = c;
    s->opaque = c >> 24 == 255;
    return true;
}

/**
 * Build the colour segments of a gradient, or one colour when it degenerates; false without stops.
 * @param s (Shader*)
 * @param p (const Paint*)
 * @param alpha (f32)
 * @return (bool)
 */
static bool grad_init(Shader* s, const Paint* p, f32 alpha) {
    int n = p->nstops;
    if (n <= 0 || !p->stops)
        return false;
    f4* col  = xreallocarray(NULL, (size_t)n, sizeof *col);
    f32 *pos = xreallocarray(NULL, (size_t)n, sizeof *pos), last = -INFINITY;
    s->opaque = true;
    for (int i = 0; i < n; i++) {
        Color c = p->stops[i].c;
        f32 a   = (f32)clampd((f64)c.a * alpha, 0, 1) * 255;
        col[i]  = (f4){(f32)clampd(c.b, 0, 1) * a, (f32)clampd(c.g, 0, 1) * a,
                       (f32)clampd(c.r, 0, 1) * a, a};
        if (a < 254.6f)
            s->opaque = false;
        f32 q  = (f32)clampd(p->stops[i].pos, -1e9, 1e9);
        pos[i] = last = i && !(q > last) ? last : q;
    }
    s->repeat = p->repeat;
    s->t0     = pos[0];
    s->period = (f64)pos[n - 1] - pos[0];

    f64 grad = p->kind == PAINT_LINEAR   ? hypot(s->inv.a, s->inv.b)
               : p->kind == PAINT_RADIAL ? hypot(s->inv.a, s->inv.b) / MAX(fabs(s->dr), 1e-30)
                                         : 0;
    if (n == 1 || (p->repeat && !(s->period > MAX(grad, 1e-7)))) {
        f4 sum = f4_1(0);
        f32 wt = 0;
        if (n > 1 && !(s->period > 0)) {
            col[0] = col[n - 1];
            n      = 1;
        }
        for (int i = 0; i + 1 < n; i++) {
            f32 w = pos[i + 1] - pos[i];
            sum += (col[i] + col[i + 1]) * (w / 2);
            wt += w;
        }
        f4 c = n == 1 ? col[0] : sum / wt;
        free(col);
        free(pos);
        c += 0.5f;
        return make_solid(s, (u32)c[3] << 24 | (u32)c[2] << 16 | (u32)c[1] << 8 | (u32)c[0]);
    }
    s->seg            = xreallocarray(NULL, (size_t)n + 1, sizeof(GradSeg));
    s->nseg           = 0;
    s->last           = 0;
    s->seg[s->nseg++] = (GradSeg){-INFINITY, pos[0], 0, col[0] + 0.5f, f4_1(0)};
    for (int i = 0; i + 1 < n; i++) {
        if (!(pos[i + 1] > pos[i]))
            continue;
        s->seg[s->nseg++] = (GradSeg){pos[i], pos[i + 1], pos[i], col[i] + 0.5f,
                                      (col[i + 1] - col[i]) / (pos[i + 1] - pos[i])};
    }
    s->seg[s->nseg++] = (GradSeg){pos[n - 1], INFINITY, 0, col[n - 1] + 0.5f, f4_1(0)};
    free(col);
    free(pos);
    return true;
}

/**
 * Drop the slope of a linear gradient along an axis if nobody could see it between lo and hi: what
 * is meant to run straight down often leans by a rounding error.
 * @param slope (f64*)
 * @param at (f64*)
 * @param lo (i32)
 * @param hi (i32)
 * @return (void)
 */
static void level_axis(f64* slope, f64* at, i32 lo, i32 hi) {
    if (fabs(*slope) * ((f64)hi - lo) >= 1e-5)
        return;
    *at += *slope * ((f64)lo + hi) / 2;
    *slope = 0;
}

/**
 * Prepare a paint for a device area; false when it paints nothing.
 * @param s (Shader*)
 * @param p (const Paint*)
 * @param ctm (Mat)
 * @param alpha (f32)
 * @param e (Extent)
 * @return (bool)
 */
bool shader_init(Shader* s, const Paint* p, Mat ctm, f32 alpha, Extent e) {
    *s    = (Shader){.alpha = 255};
    alpha = (f32)clampd(alpha, 0, 1);
    if (p->kind == PAINT_COLOR)
        return make_solid(s, color_premul(p->color, alpha));
    if (p->kind == PAINT_IMAGE) {
        if (!p->image)
            return false;
        Rect all = {0, 0, (f32)p->image->w, (f32)p->image->h};
        return shader_init_image(s, p->image, all, mat_mul(ctm, p->xf),
                                 (ImageMode){p->tile_x, p->tile_y, false, p->smooth}, alpha, e);
    }
    DMat m;
    if (!dmat_invert(dmat_mul(dmat(ctm), dmat(p->xf)), &m))
        return false;
    m.e -= p->p0.x;
    m.f -= p->p0.y;
    f64 dx = (f64)p->p1.x - p->p0.x, dy = (f64)p->p1.y - p->p0.y;
    if (!isfinite(m.e) || !isfinite(m.f) || !isfinite(dx) || !isfinite(dy))
        return false;
    if (p->kind == PAINT_LINEAR) {
        f64 l2 = dx * dx + dy * dy;
        if (!(l2 > 0))
            return false;
        dx /= l2;
        dy /= l2;
        s->kind  = SH_LINEAR;
        s->inv   = (DMat){m.a * dx + m.b * dy, 0, 0, 0, m.e * dx + m.f * dy, 0};
        s->inv.b = m.c * dx + m.d * dy;
        level_axis(&s->inv.a, &s->inv.e, e.whole.x0, e.whole.x1);
        level_axis(&s->inv.b, &s->inv.e, e.whole.y0, e.whole.y1);
        return grad_init(s, p, alpha);
    }
    s->inv = m;
    if (p->kind == PAINT_CONIC) {
        if (!isfinite(p->r0))
            return false;
        s->kind = SH_CONIC;
        s->r0   = p->r0 / (2 * M_PI);
        return grad_init(s, p, alpha);
    }
    s->kind = SH_RADIAL;
    s->r0   = p->r0;
    s->dr   = (f64)p->r1 - p->r0;
    s->cdx  = dx;
    s->cdy  = dy;
    if (!isfinite(s->r0) || !isfinite(s->dr) || p->r0 < 0 || p->r1 < 0)
        return false;
    s->concentric = dx == 0 && dy == 0;
    if (s->concentric && s->dr == 0)
        return false;
    s->qa   = dx * dx + dy * dy - s->dr * s->dr;
    bool ok = grad_init(s, p, alpha);
    if (!s->concentric)
        s->opaque = false;
    return ok;
}

/**
 * Make a shader that copies a borrowed image placed at the device pixel ox, oy.
 * @param s (Shader*)
 * @param img (const Surface*)
 * @param ox (int)
 * @param oy (int)
 * @param alpha (f32)
 * @return (void)
 */
void shader_init_copy(Shader* s, const Surface* img, int ox, int oy, f32 alpha) {
    *s = (Shader){.kind  = SH_COPY,
                  .img   = img,
                  .ox    = ox,
                  .oy    = oy,
                  .alpha = (int)(clampd(alpha, 0, 1) * 255 + 0.5),
                  .u1    = img->w,
                  .v1    = img->h};
}

/**
 * Tell whether a value is a whole number within a thousandth.
 * @param v (f64)
 * @return (bool)
 */
static bool near_int(f64 v) { return fabs(v - nearbyint(v)) < 1e-3 && fabs(v) < 1e8; }

/**
 * Device pixels whose centers fall in [lo, hi) on this axis; source = (X + .5 - e) / a.
 * @param a (f64)
 * @param e (f64)
 * @param lo (f64)
 * @param hi (f64)
 * @param d0 (i32*)
 * @param d1 (i32*)
 * @return (void)
 */
static void axis_range(f64 a, f64 e, f64 lo, f64 hi, i32* d0, i32* d1) {
    f64 p = a * lo + e, q = a * hi + e;
    if (p > q) {
        f64 t = p;
        p     = q;
        q     = t;
    }
    *d0 = MAX(*d0, ceil_i(p - 0.5 - 1e-4));
    *d1 = MIN(*d1, ceil_i(q - 0.5 - 1e-4));
}

typedef struct AxisFit {
    f64 scale, at;
    i32 lo, hi;
    bool snap;
} AxisFit;

/**
 * Fit an axis of an upright image so that it can be resampled once; false if it cannot.
 * @param f (AxisFit*)
 * @param size (int)
 * @param inv (f64)
 * @param at (f64)
 * @param tiled (bool)
 * @param lo (int) of all that is painted
 * @param hi (int)
 * @return (bool)
 */
static bool fit_axis(AxisFit* f, int size, f64 inv, f64 at, bool tiled, int lo, int hi) {
    const f64 len = size * fabs(f->scale);
    if (tiled) {
        const f64 k0 = floor((lo + 0.5) * inv / size + at / size),
                  k1 = floor((hi - 0.5) * inv / size + at / size);
        if (k0 == k1 && fabs(k0) < 1e6)
            f->at += k0 * size * f->scale;
        else if (near_int(len) && len >= 1 && len <= 8192 && f->scale > 0 && fabs(f->at) < 1e8) {
            f->snap  = true;
            f->at    = nearbyint(f->at);
            f->lo    = (i32)f->at;
            f->hi    = f->lo + (i32)nearbyint(len);
            f->scale = nearbyint(len) / size;
            return true;
        } else
            return false;
    }
    axis_range(f->scale, f->at, 0, size, &f->lo, &f->hi);
    return true;
}

/**
 * Return the whole number at or before a place, which counts as whole a little early.
 * @param at (f64)
 * @return (i32)
 */
static i32 whole_before(f64 at) { return floor_i(at + 1.0 / 512); }

/**
 * Get the device pixels that the part u0..u1 of an image touches along one axis.
 * @param scale (f64)
 * @param at (f64)
 * @param u0 (f64)
 * @param u1 (f64)
 * @param lo (i32*)
 * @param hi (i32*)
 * @return (void)
 */
static void reach_of(f64 scale, f64 at, f64 u0, f64 u1, i32* lo, i32* hi) {
    const f64 a = u0 * scale + at, b = u1 * scale + at;
    *lo = floor_i(MIN(a, b) + 1e-6) - 1;
    *hi = ceil_i(MAX(a, b) - 1e-6) + 1;
}

typedef struct Resampled {
    const Surface* img;
    Scaled* kept;
    Surface* own;
    IRect all;
} Resampled;

/**
 * Resample the part src of an image to the device pixels need, counted from the whole ones before
 * x->at and y->at.
 * @param img (const Surface*)
 * @param src (DRect)
 * @param x (const AxisFit*)
 * @param y (const AxisFit*)
 * @param need (IRect)
 * @param early (bool) keep it although no frame has shown it yet
 * @return (Resampled) img is NULL without memory
 */
static Resampled resample(const Surface* img, DRect src, const AxisFit* x, const AxisFit* y,
                          IRect need, bool early) {
    Resampled out = {.all = need};

    const f64 px = floor((x->at - whole_before(x->at)) * 256 + 0.5) / 256,
              py = floor((y->at - whole_before(y->at)) * 256 + 0.5) / 256;
    if (!x->snap)
        reach_of(x->scale, px, src.x0, src.x1, &out.all.x0, &out.all.x1);
    if (!y->snap)
        reach_of(y->scale, py, src.y0, src.y1, &out.all.y0, &out.all.y1);
    f64 map[4]        = {1 / x->scale, -px / x->scale, 1 / y->scale, -py / y->scale};
    const f64 k       = MIN(fabs(map[0]), fabs(map[2]));
    const Surface* lv = img;
    Surface* own      = NULL;
    if (img->frozen && k >= 4) {
        lv           = image_mip(img, (int)floor(log2(k)) - 1, &own);
        const f64 kx = (f64)lv->w / img->w, ky = (f64)lv->h / img->h;
        map[0] *= kx;
        map[1] *= kx;
        map[2] *= ky;
        map[3] *= ky;
        src = (DRect){src.x0 * kx, src.y0 * ky, src.x1 * kx, src.y1 * ky};
    }
    out.kept = image_scaled(img, lv, src, map, out.all, need, early, &out.img);
    if (!out.kept) {
        out.all = need;
        out.img = out.own = early ? NULL : image_resample(lv, src, map, need);
    }
    surface_free(own);
    return out;
}

/**
 * Take a length that is whole but for the rounding of matrices as whole.
 * @param size (int)
 * @param scale (f64)
 * @return (f64) the scale
 */
static f64 whole_scale(int size, f64 scale) {
    const f64 len = size * scale;
    return near_int(len) && fabs(len) > 0.5 ? nearbyint(len) / size : scale;
}

/**
 * Resample the part in use of an upright image to device pixels, and make s copy that.
 * @param s (Shader*)
 * @param x (AxisFit*)
 * @param y (AxisFit*)
 * @return (bool)
 */
static bool resample_once(Shader* s, AxisFit* x, AxisFit* y) {
    const IRect r = {x->lo, y->lo, x->hi, y->hi};
    if (ir_empty(r)) {
        s->kind = SH_NONE;
        return true;
    }
    x->scale     = whole_scale(s->img->w, x->scale);
    y->scale     = whole_scale(s->img->h, y->scale);
    const i32 cx = whole_before(x->at), cy = whole_before(y->at);
    const IRect need  = {r.x0 - cx, r.y0 - cy, r.x1 - cx, r.y1 - cy};
    const Resampled o = resample(s->img, (DRect){s->u0, s->v0, s->u1, s->v1}, x, y, need, false);
    s->scaled         = o.kept;
    s->own            = o.own;
    s->img            = o.img;
    if (!s->img)
        return false;
    s->kind   = SH_COPY;
    s->ox     = o.all.x0 + cx;
    s->oy     = o.all.y0 + cy;
    s->u0     = need.x0 - o.all.x0;
    s->v0     = need.y0 - o.all.y0;
    s->u1     = need.x1 - o.all.x0;
    s->v1     = need.y1 - o.all.y0;
    s->tile_x = x->snap;
    s->tile_y = y->snap;
    return true;
}

/**
 * Resample a frozen image now to w x h device pixels, on any thread, so that the first frame which
 * shows all or a part of it at that size only copies.
 * @param img (const Surface*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void surface_prescale(const Surface* img, int w, int h) {
    if (!img->frozen || w < 1 || h < 1 || img->w < 1 || img->h < 1 || (w == img->w && h == img->h))
        return;
    const AxisFit x = {.scale = (f64)w / img->w}, y = {.scale = (f64)h / img->h};
    scaled_done(
        resample(img, (DRect){0, 0, img->w, img->h}, &x, &y, (IRect){0, 0, w, h}, true).kept);
}

/**
 * Make s sample a smaller level of its image where it is scaled down.
 * @param s (Shader*)
 * @return (void)
 */
static void use_mip(Shader* s) {
    const Surface* img = s->img;
    const f64 rho      = MAX(hypot(s->inv.a, s->inv.b), hypot(s->inv.c, s->inv.d));
    if (!(rho > 1.42) || (img->w <= 1 && img->h <= 1))
        return;
    const int level = (int)CLAMP(nearbyint(log2(MIN(rho, 1e6))), 0, 15);
    Surface sub     = *img;
    if (!img->frozen && s->clamp) {
        const int x0 = (int)s->u0, y0 = (int)s->v0;
        if (ceil(s->u1) - x0 <= 1 && ceil(s->v1) - y0 <= 1)
            return;
        sub = (Surface){.px     = img->px + (size_t)y0 * (size_t)img->stride + x0,
                        .w      = (int)ceil(s->u1) - x0,
                        .h      = (int)ceil(s->v1) - y0,
                        .stride = img->stride};
        s->u0 -= x0;
        s->u1 -= x0;
        s->v0 -= y0;
        s->v1 -= y0;
        s->inv.e -= x0;
        s->inv.f -= y0;
    }
    const Surface* lv = image_mip(img->frozen ? img : &sub, level, &s->own);
    const f64 kx = (f64)lv->w / sub.w, ky = (f64)lv->h / sub.h;
    s->img = lv;
    s->u0 *= kx;
    s->u1 *= kx;
    s->v0 *= ky;
    s->v1 *= ky;
    s->inv.a *= kx;
    s->inv.c *= kx;
    s->inv.e *= kx;
    s->inv.b *= ky;
    s->inv.d *= ky;
    s->inv.f *= ky;
}

/**
 * Tell whether the image lands on device pixels one to one, and all of its part in use is whole.
 * @param s (const Shader*)
 * @param m (Mat)
 * @return (bool)
 */
static bool copies_pixels(const Shader* s, Mat m) {
    const f64 w = s->img->w, h = s->img->h;
    return m.a > 0 && m.d > 0 && fabs(w * (f64)m.a - w) < 0.01 && fabs(h * (f64)m.d - h) < 0.01 &&
           near_int(m.e) && near_int(m.f) && near_int(s->u0) && near_int(s->v0) &&
           near_int(s->u1) && near_int(s->v1);
}

/**
 * Prepare the part src of an image mapped by m, resampling it once when upright; false if empty.
 * @param s (Shader*)
 * @param img (const Surface*)
 * @param src (Rect)
 * @param m (Mat)
 * @param mode (ImageMode)
 * @param alpha (f32)
 * @param e (Extent)
 * @return (bool)
 */
bool shader_init_image(Shader* s, const Surface* img, Rect src, Mat m, ImageMode mode, f32 alpha,
                       Extent e) {
    *s = (Shader){.alpha  = (int)(clampd(alpha, 0, 1) * 255 + 0.5),
                  .tile_x = mode.tile_x,
                  .tile_y = mode.tile_y};
    if (img->w <= 0 || img->h <= 0 || !img->px || !s->alpha || ir_empty(e.area))
        return false;
    const DMat f = dmat(m);
    DMat inv;
    if (!dmat_invert(f, &inv))
        return false;
    s->clamp  = mode.clamp;
    s->smooth = mode.smooth;
    s->img    = img;
    s->inv    = inv;
    s->u0     = clampd(src.x, 0, img->w);
    s->v0     = clampd(src.y, 0, img->h);
    s->u1     = clampd((f64)src.x + src.w, 0, img->w);
    s->v1     = clampd((f64)src.y + src.h, 0, img->h);
    if (!(s->u1 > s->u0 && s->v1 > s->v0))
        return false;
    const bool upright = m.b == 0 && m.c == 0;
    if (upright && copies_pixels(s, m)) {
        s->kind = SH_COPY;
        s->ox   = (i32)lround(m.e);
        s->oy   = (i32)lround(m.f);
        return true;
    }
    s->kind = SH_IMAGE;
    if (!mode.smooth)
        return true;
    if (upright) {
        const IRect area = e.area, all = e.whole;
        AxisFit x = {f.a, f.e, area.x0, area.x1, false}, y = {f.d, f.f, area.y0, area.y1, false};
        if (mode.clamp || (fit_axis(&x, img->w, inv.a, inv.e, s->tile_x, all.x0, all.x1) &&
                           fit_axis(&y, img->h, inv.d, inv.f, s->tile_y, all.y0, all.y1)))
            return resample_once(s, &x, &y);
    }
    use_mip(s);
    return true;
}

/**
 * Free what a shader owns; safe to call twice.
 * @param s (Shader*)
 * @return (void)
 */
void shader_free(Shader* s) {
    free(s->seg);
    free(s->tmp);
    surface_free(s->own);
    scaled_done(s->scaled);
    s->scaled = NULL;
    s->seg    = NULL;
    s->tmp    = NULL;
    s->own    = NULL;
}

/**
 * Return the gradient colour at t; transparent for NaN.
 * @param s (Shader*)
 * @param t (f32)
 * @return (u32)
 */
static u32 grad_at(Shader* s, f32 t) {
    if (isnan(t))
        return 0;
    const GradSeg* g = s->seg;
    int i            = s->last;
    if (!(t >= g[i].lo && t < g[i].hi)) {
        int lo = 0, hi = s->nseg - 1;
        while (lo < hi) {
            int m = (lo + hi) / 2;
            if (t < g[m].hi)
                hi = m;
            else
                lo = m + 1;
        }
        s->last = i = lo;
    }
    f4 c = g[i].base + g[i].slope * (t - g[i].org);
    return (u32)c[3] << 24 | (u32)c[2] << 16 | (u32)c[1] << 8 | (u32)c[0];
}

/**
 * Convert n gradient positions to premultiplied pixels.
 * @param s (Shader*)
 * @param t (const f32*)
 * @param n (int)
 * @param o (u32*)
 * @return (void)
 */
static void grad_map(Shader* s, const f32* t, int n, u32* o) {
    int i = 0;
    while (i + 4 <= n) {
        const GradSeg g = s->seg[s->last];
        const f4 lo = f4_1(g.lo), hi = f4_1(g.hi), org = f4_1(g.org);
        const f4 base[4]  = {f4_1(g.base[0]), f4_1(g.base[1]), f4_1(g.base[2]), f4_1(g.base[3])},
                 slope[4] = {f4_1(g.slope[0]), f4_1(g.slope[1]), f4_1(g.slope[2]),
                             f4_1(g.slope[3])};
        for (; i + 4 <= n; i += 4) {
            f4 v;
            memcpy(&v, t + i, 16);
            if (!__builtin_reduce_and((v >= lo) & (v < hi)))
                break;
            v -= org;
#define CH(k) __builtin_convertvector(base[k] + slope[k] * v, i4)
            const i4 p = CH(0) | CH(1) << 8 | CH(2) << 16 | CH(3) << 24;
#undef CH
            memcpy(o + i, &p, 16);
        }
        if (i + 4 > n)
            break;
        for (int k = 0; k < 4; k++, i++)
            o[i] = grad_at(s, t[i]);
    }
    for (; i < n; i++)
        o[i] = grad_at(s, t[i]);
}

/**
 * Return the angle of a vector clockwise from up, in turns of -0.5 to 0.5; error below 2e-6.
 * @param x (f32)
 * @param y (f32)
 * @return (f32)
 */
static f32 atan_turns(f32 x, f32 y) {
    f32 ax = fabsf(x), ay = fabsf(y), lo = ax < ay ? ax : ay, hi = ax < ay ? ay : ax;
    f32 a = lo / (hi > 1e-30f ? hi : 1e-30f), z = a * a;
    f32 r = a *
            (0.99997726f +
             z * (-0.33262347f +
                  z * (0.19354346f + z * (-0.11643287f + z * (0.05265332f + z * -0.01191911f))))) *
            (f32)(1 / (2 * M_PI));
    r = ax > ay ? 0.25f - r : r;
    r = y > 0 ? 0.5f - r : r;
    return x < 0 ? -r : r;
}

/**
 * Positions of two-circle gradients: the largest one whose circle has a radius; NaN for none.
 * @param s (const Shader*)
 * @param u (f64)
 * @param v (f64)
 * @param i0 (int)
 * @param i1 (int)
 * @param t (f32*)
 * @return (void)
 */
static void two_circles(const Shader* s, f64 u, f64 v, int i0, int i1, f32* t) {
    const f64 A = s->qa, r0 = s->r0, dr = s->dr;
    const bool lin = fabs(A) < 1e-9 * (dr * dr + 1e-30);
    for (int i = i0; i < i1; i++) {
        const f64 x = u + s->inv.a * i, y = v + s->inv.b * i, B = x * s->cdx + y * s->cdy + r0 * dr,
                  C = x * x + y * y - r0 * r0;
        f64 q;
        if (lin)
            q = B != 0 && r0 + C / (2 * B) * dr >= 0 ? C / (2 * B) : NAN;
        else {
            f64 disc = B * B - A * C, sq = sqrt(disc), t1 = (B + sq) / A, t2 = (B - sq) / A,
                hi = MAX(t1, t2), lo = MIN(t1, t2);
            q = !(disc >= 0) ? NAN : r0 + hi * dr >= 0 ? hi : r0 + lo * dr >= 0 ? lo : NAN;
        }
        t[i] = isnan(q) ? NAN : (f32)clampd(q, -1e9, 1e9);
    }
}

/**
 * Compute the gradient positions t[i0..i1] of the pixels from x on, x being the first of a chunk.
 * @param s (const Shader*)
 * @param x (int)
 * @param y (int)
 * @param i0 (int)
 * @param i1 (int)
 * @param t (f32*)
 * @return (void)
 */
static void grad_positions(const Shader* s, int x, int y, int i0, int i1, f32* t) {
    const f64 X = x + 0.5, Y = y + 0.5, a = s->inv.a, b = s->inv.b;
    const f64 px = a * X + s->inv.c * Y + s->inv.e, py = b * X + s->inv.d * Y + s->inv.f;
    const f32 fx = (f32)px, fy = (f32)py, dx = (f32)a, dy = (f32)b, r = (f32)s->r0;
    if (s->kind == SH_LINEAR) {
        f64 at = a * X + b * Y + s->inv.e;
        if (s->repeat)
            at = s->t0 + fmod(at - s->t0, s->period);
        const f32 v = (f32)clampd(at, -1e9, 1e9), k = (f32)clampd(a, -1e9, 1e9);
        for (int i = i0; i < i1; i++)
            t[i] = v + k * (f32)i;
    } else if (s->kind == SH_CONIC)
        for (int i = i0; i < i1; i++) {
            f32 v = atan_turns(fx + dx * (f32)i, fy + dy * (f32)i) - r;
            t[i]  = v - floorf(v);
        }
    else if (s->concentric) {
        const f32 k = (f32)(1 / s->dr);
        for (int i = i0; i < i1; i++) {
            f32 u = fx + dx * (f32)i, v = fy + dy * (f32)i, q = (sqrtf(u * u + v * v) - r) * k;
            t[i] = q < 1e9f ? q : 1e9f;
        }
    } else
        two_circles(s, px, py, i0, i1, t);
    if (!s->repeat)
        return;
    const f32 t0 = (f32)s->t0, p = (f32)s->period, ip = (f32)(1 / s->period), t1 = t0 + p;
    for (int i = i0; i < i1; i++) {
        f32 v = t[i] - t0;
        v     = t0 + (v - floorf(v * ip) * p);
        t[i]  = v >= t1 ? t0 : v;
    }
}

/**
 * Compute n pixels of a gradient from the device position x, y. Positions are worked out from the
 * start of chunks that lie at fixed places, so a pixel does not depend on where its span begins.
 * @param s (Shader*)
 * @param x (int)
 * @param y (int)
 * @param n (int)
 * @param o (u32*)
 * @return (void)
 */
static void grad_span(Shader* s, int x, int y, int n, u32* o) {
    f32 t[SPAN_CHUNK] __attribute__((aligned(16)));
    if (s->kind == SH_LINEAR && s->inv.a == 0) {
        grad_positions(s, 0, y, 0, 1, t);
        px_fill(o, n, grad_at(s, t[0]));
        return;
    }
    for (int end = x + n; x < end;) {
        const int i0 = x & (SPAN_CHUNK - 1), i1 = MIN(i0 + end - x, SPAN_CHUNK);
        grad_positions(s, x - i0, y, i0, i1, t);
        grad_map(s, t + i0, i1 - i0, o);
        o += i1 - i0;
        x += i1 - i0;
    }
}

/**
 * Interpolate four pixels: a, b above c, d, with fx and fy in 1/256 pixel.
 * @param a (u32)
 * @param b (u32)
 * @param c (u32)
 * @param d (u32)
 * @param fx (u32)
 * @param fy (u32)
 * @return (u32)
 */
static inline u32 bilerp(u32 a, u32 b, u32 c, u32 d, u32 fx, u32 fy) {
#ifdef GFX_NEON
    uint8x8_t t = vcreate_u8((u64)a | (u64)b << 32), m = vcreate_u8((u64)c | (u64)d << 32);
    uint16x8_t v = vmlaq_n_u16(vmulq_n_u16(vmovl_u8(t), (u16)(256 - fy)), vmovl_u8(m), (u16)fy);
    uint32x4_t h =
        vmlal_n_u16(vmull_n_u16(vget_low_u16(v), (u16)(256 - fx)), vget_high_u16(v), (u16)fx);
    uint16x4_t r = vrshrn_n_u32(h, 16);
    return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(r, r))), 0);
#else
    u32 o = 0;
    for (int k = 0; k < 32; k += 8) {
        u32 l = (a >> k & 255) * (256 - fy) + (c >> k & 255) * fy,
            r = (b >> k & 255) * (256 - fy) + (d >> k & 255) * fy;
        o |= ((l * (256 - fx) + r * fx + 0x8000) >> 16) << k;
    }
    return o;
#endif
}

#ifdef GFX_NEON
/**
 * Interpolate a 2x2 neighbourhood from two contiguous row pairs using NEON.
 * @param p0 (const u32*)
 * @param p1 (const u32*)
 * @param fx (u32)
 * @param fy (u32)
 * @return (u32)
 */
static inline u32 bilerp_pair(const u32* p0, const u32* p1, u32 fx, u32 fy) {
    uint16x8_t v = vmlaq_n_u16(vmulq_n_u16(vmovl_u8(vld1_u8((const u8*)p0)), (u16)(256 - fy)),
                               vmovl_u8(vld1_u8((const u8*)p1)), (u16)fy);
    uint32x4_t h =
        vmlal_n_u16(vmull_n_u16(vget_low_u16(v), (u16)(256 - fx)), vget_high_u16(v), (u16)fx);
    uint16x4_t r = vrshrn_n_u32(h, 16);
    return vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(r, r))), 0);
}

/**
 * Interpolate two bilinear pixels in parallel and return them packed in a uint32x2_t.
 * @param p00 (const u32*)
 * @param p01 (const u32*)
 * @param fx0 (u32)
 * @param fy0 (u32)
 * @param p10 (const u32*)
 * @param p11 (const u32*)
 * @param fx1 (u32)
 * @param fy1 (u32)
 * @return (uint32x2_t)
 */
static inline uint32x2_t bilerp_2px(const u32* p00, const u32* p01, u32 fx0, u32 fy0,
                                    const u32* p10, const u32* p11, u32 fx1, u32 fy1) {
    uint16x8_t v0 = vmlaq_n_u16(vmulq_n_u16(vmovl_u8(vld1_u8((const u8*)p00)), (u16)(256 - fy0)),
                                vmovl_u8(vld1_u8((const u8*)p01)), (u16)fy0);
    uint16x8_t v1 = vmlaq_n_u16(vmulq_n_u16(vmovl_u8(vld1_u8((const u8*)p10)), (u16)(256 - fy1)),
                                vmovl_u8(vld1_u8((const u8*)p11)), (u16)fy1);
    uint32x4_t h0 = vmlal_n_u16(vmull_n_u16(vget_low_u16(v0), (u16)(256 - fx0)),
                                vget_high_u16(v0), (u16)fx0);
    uint32x4_t h1 = vmlal_n_u16(vmull_n_u16(vget_low_u16(v1), (u16)(256 - fx1)),
                                vget_high_u16(v1), (u16)fx1);
    uint16x8_t r  = vcombine_u16(vrshrn_n_u32(h0, 16), vrshrn_n_u32(h1, 16));
    return vreinterpret_u32_u8(vmovn_u16(r));
}
#endif

/**
 * Wrap an index that is less than one period outside 0..n-1.
 * @param i (int)
 * @param n (int)
 * @return (int)
 */
static inline int wrap_i(int i, int n) { return i < 0 ? i + n : i >= n ? i - n : i; }

/**
 * Narrows i0..i1 to where 0 <= u + du*i < hi.
 * @param u (f64)
 * @param du (f64)
 * @param hi (f64)
 * @param i0 (int*)
 * @param i1 (int*)
 * @return (void)
 */
static void cut(f64 u, f64 du, f64 hi, int* i0, int* i1) {
    const f64 e = 1e-6;
    if (fabs(du) < 1e-12) {
        if (u < -e || u >= hi - e)
            *i1 = *i0;
        return;
    }
    f64 a = (-e - u) / du, b = (hi - e - u) / du;
    if (du > 0) {
        *i0 = (int)clampd(ceil(a), *i0, *i1);
        *i1 = (int)clampd(ceil(b), *i0, *i1);
    } else {
        *i0 = (int)clampd(floor(b) + 1, *i0, *i1);
        *i1 = (int)clampd(floor(a) + 1, *i0, *i1);
    }
}

/**
 * Narrows j0..j1 to where lo <= u + du*i <= hi.
 * @param u (f64)
 * @param du (f64)
 * @param lo (f64)
 * @param hi (f64)
 * @param j0 (int*)
 * @param j1 (int*)
 * @return (void)
 */
static void cut_in(f64 u, f64 du, f64 lo, f64 hi, int* j0, int* j1) {
    if (fabs(du) < 1e-12) {
        if (!(u >= lo && u <= hi))
            *j1 = *j0;
        return;
    }
    f64 a = (lo - u) / du, b = (hi - u) / du;
    if (du > 0) {
        *j0 = (int)clampd(ceil(a), *j0, *j1);
        *j1 = (int)clampd(floor(b) + 1, *j0, *j1);
    } else {
        *j0 = (int)clampd(ceil(b), *j0, *j1);
        *j1 = (int)clampd(floor(a) + 1, *j0, *j1);
    }
}

/**
 * Sample interior bilinear pixels in [j0, j1) with Q31.32 fixed-point stepping and NEON batching.
 * @param g (const Surface*)
 * @param u0 (f64)
 * @param v0 (f64)
 * @param du (f64)
 * @param dv (f64)
 * @param j0 (int)
 * @param j1 (int)
 * @param o (u32*)
 * @return (void)
 */
static void image_bilerp_inner(const Surface* g, f64 u0, f64 v0, f64 du, f64 dv, int j0, int j1,
                               u32* o) {
    const f64 scale  = 4294967296.0;
    const size_t st  = (size_t)g->stride;
    const u32* px    = g->px;
    i64 uf           = (i64)floor((u0 + du * j0) * scale);
    const i64 duf    = (i64)llround(du * scale);
    int i            = j0;
    if (fabs(dv) < 1e-12) {
        const i64 vf  = (i64)floor(v0 * scale);
        const u32 fy  = (u32)((u64)vf >> 24) & 255;
        const u32* r0 = px + (size_t)((u64)vf >> 32) * st;
        const u32* r1 = r0 + st;
#ifdef GFX_NEON
        for (; i + 4 <= j1; i += 4) {
            const i64 u1 = uf + duf, u2 = u1 + duf, u3 = u2 + duf;
            const size_t x0 = (size_t)((u64)uf >> 32), x1 = (size_t)((u64)u1 >> 32);
            const size_t x2 = (size_t)((u64)u2 >> 32), x3 = (size_t)((u64)u3 >> 32);
            const u32 fx0 = (u32)((u64)uf >> 24) & 255, fx1 = (u32)((u64)u1 >> 24) & 255;
            const u32 fx2 = (u32)((u64)u2 >> 24) & 255, fx3 = (u32)((u64)u3 >> 24) & 255;
            uint32x2_t lo = bilerp_2px(r0 + x0, r1 + x0, fx0, fy, r0 + x1, r1 + x1, fx1, fy);
            uint32x2_t hi = bilerp_2px(r0 + x2, r1 + x2, fx2, fy, r0 + x3, r1 + x3, fx3, fy);
            vst1q_u32(o + i, vcombine_u32(lo, hi));
            uf = u3 + duf;
        }
        for (; i < j1; i++, uf += duf) {
            const size_t ax = (size_t)((u64)uf >> 32);
            o[i]            = bilerp_pair(r0 + ax, r1 + ax, (u32)((u64)uf >> 24) & 255, fy);
        }
#else
        for (; i < j1; i++, uf += duf) {
            const size_t ax = (size_t)((u64)uf >> 32);
            o[i]            = bilerp(r0[ax], r0[ax + 1], r1[ax], r1[ax + 1],
                                     (u32)((u64)uf >> 24) & 255, fy);
        }
#endif
        return;
    }
    i64 vf        = (i64)floor((v0 + dv * j0) * scale);
    const i64 dvf = (i64)llround(dv * scale);
#ifdef GFX_NEON
    for (; i + 4 <= j1; i += 4) {
        const i64 u1 = uf + duf, u2 = u1 + duf, u3 = u2 + duf;
        const i64 v1 = vf + dvf, v2 = v1 + dvf, v3 = v2 + dvf;
        const u32* p0 = px + (size_t)((u64)vf >> 32) * st + (size_t)((u64)uf >> 32);
        const u32* p1 = px + (size_t)((u64)v1 >> 32) * st + (size_t)((u64)u1 >> 32);
        const u32* p2 = px + (size_t)((u64)v2 >> 32) * st + (size_t)((u64)u2 >> 32);
        const u32* p3 = px + (size_t)((u64)v3 >> 32) * st + (size_t)((u64)u3 >> 32);
        uint32x2_t lo = bilerp_2px(p0, p0 + st, (u32)((u64)uf >> 24) & 255,
                                   (u32)((u64)vf >> 24) & 255, p1, p1 + st,
                                   (u32)((u64)u1 >> 24) & 255, (u32)((u64)v1 >> 24) & 255);
        uint32x2_t hi = bilerp_2px(p2, p2 + st, (u32)((u64)u2 >> 24) & 255,
                                   (u32)((u64)v2 >> 24) & 255, p3, p3 + st,
                                   (u32)((u64)u3 >> 24) & 255, (u32)((u64)v3 >> 24) & 255);
        vst1q_u32(o + i, vcombine_u32(lo, hi));
        uf = u3 + duf;
        vf = v3 + dvf;
    }
    for (; i < j1; i++, uf += duf, vf += dvf) {
        const u32* p0 = px + (size_t)((u64)vf >> 32) * st + (size_t)((u64)uf >> 32);
        o[i]          = bilerp_pair(p0, p0 + st, (u32)((u64)uf >> 24) & 255,
                                    (u32)((u64)vf >> 24) & 255);
    }
#else
    for (; i < j1; i++, uf += duf, vf += dvf) {
        const u32* p0 = px + (size_t)((u64)vf >> 32) * st + (size_t)((u64)uf >> 32);
        const u32* p1 = p0 + st;
        o[i]          = bilerp(p0[0], p0[1], p1[0], p1[1], (u32)((u64)uf >> 24) & 255,
                               (u32)((u64)vf >> 24) & 255);
    }
#endif
}

/**
 * Sample n pixels of an image through the inverse transform, nearest or bilinear.
 * @param s (Shader*)
 * @param x (int)
 * @param y (int)
 * @param n (int)
 * @param o (u32*)
 * @return (void)
 */
static void image_span(Shader* s, int x, int y, int n, u32* o) {
    const Surface* g = s->img;
    f64 X = x + 0.5, Y = y + 0.5, du = s->inv.a, dv = s->inv.b;
    f64 u = du * X + s->inv.c * Y + s->inv.e, v = dv * X + s->inv.d * Y + s->inv.f, W = g->w,
        H  = g->h;
    int i0 = 0, i1 = n;
    if (!s->clamp) {
        if (!s->tile_x)
            cut(u, du, W, &i0, &i1);
        if (!s->tile_y)
            cut(v, dv, H, &i0, &i1);
    }
    memset(o, 0, (size_t)i0 * 4);
    memset(o + i1, 0, (size_t)(n - i1) * 4);
    int xlo = CLAMP((int)s->u0, 0, g->w - 1), xhi = CLAMP((int)ceil(s->u1) - 1, xlo, g->w - 1);
    int ylo = CLAMP((int)s->v0, 0, g->h - 1), yhi = CLAMP((int)ceil(s->v1) - 1, ylo, g->h - 1);
    f64 iw = 1 / W, ih = 1 / H, bias = s->smooth ? 0.5 : 0;
    const f64 u0 = s->inv.c * Y + s->inv.e - bias, v0 = s->inv.d * Y + s->inv.f - bias;
    int j0 = i1, j1 = i1;
    if (s->smooth && !s->tile_x && !s->tile_y && xhi > xlo && yhi > ylo && fabs(du) < 1e6 &&
        fabs(dv) < 1e6) {
        j0 = i0;
        j1 = i1;
        cut_in(du * X + u0, du, xlo + 1e-4, xhi - 1e-4, &j0, &j1);
        cut_in(dv * X + v0, dv, ylo + 1e-4, yhi - 1e-4, &j0, &j1);
        if (j1 > j0)
            image_bilerp_inner(g, du * X + u0, dv * X + v0, du, dv, j0, j1, o);
    }
    for (int pass = 0; pass < 2; pass++) {
        const int a0 = pass == 0 ? i0 : j1, a1 = pass == 0 ? j0 : i1;
        for (int i = a0; i < a1; i++) {
            f64 a = du * (X + i) + u0, b = dv * (X + i) + v0;
            if (s->tile_x)
                a -= floor(a * iw) * W;
            if (s->tile_y)
                b -= floor(b * ih) * H;
            a      = clampd(a, -1, W);
            b      = clampd(b, -1, H);
            int ax = (int)floor(a), ay = (int)floor(b), bx, by;
            if (!s->smooth) {
                ax   = s->tile_x ? wrap_i(ax, g->w) : CLAMP(ax, xlo, xhi);
                ay   = s->tile_y ? wrap_i(ay, g->h) : CLAMP(ay, ylo, yhi);
                o[i] = g->px[(size_t)ay * (size_t)g->stride + (size_t)ax];
                continue;
            }
            u32 fx = (u32)((a - ax) * 256), fy = (u32)((b - ay) * 256);
            if (s->tile_x) {
                ax = wrap_i(ax, g->w);
                bx = wrap_i(ax + 1, g->w);
            } else {
                bx = CLAMP(ax + 1, xlo, xhi);
                ax = CLAMP(ax, xlo, xhi);
            }
            if (s->tile_y) {
                ay = wrap_i(ay, g->h);
                by = wrap_i(ay + 1, g->h);
            } else {
                by = CLAMP(ay + 1, ylo, yhi);
                ay = CLAMP(ay, ylo, yhi);
            }
            const u32 *r0 = g->px + (size_t)ay * (size_t)g->stride,
                      *r1 = g->px + (size_t)by * (size_t)g->stride;
            o[i]          = bilerp(r0[ax], r0[bx], r1[ax], r1[bx], fx, fy);
        }
    }
}

/**
 * Return the non-negative remainder of a by n.
 * @param a (i64)
 * @param n (int)
 * @return (int)
 */
static int imod(i64 a, int n) {
    i64 r = a % n;
    return (int)(r < 0 ? r + n : r);
}

/**
 * Return n unscaled image pixels, straight from the image when possible, else in tmp.
 * @param s (Shader*)
 * @param x (int)
 * @param y (int)
 * @param n (int)
 * @param tmp (u32*)
 * @return (const u32*)
 */
static const u32* copy_span(Shader* s, int x, int y, int n, u32* tmp) {
    const Surface* g = s->img;
    i64 sx = (i64)x - s->ox, sy = (i64)y - s->oy;
    int x0 = (int)s->u0, x1 = (int)s->u1, y0 = (int)s->v0, y1 = (int)s->v1;
    if (s->tile_y)
        sy = imod(sy, g->h);
    else if (s->clamp)
        sy = CLAMP(sy, y0, y1 - 1);
    else if (sy < y0 || sy >= y1) {
        memset(tmp, 0, (size_t)n * 4);
        return tmp;
    }
    const u32* row = g->px + (size_t)sy * (size_t)g->stride;
    if (s->tile_x)
        sx = imod(sx, g->w);
    if (sx >= x0 && sx + n <= x1)
        return row + sx;
    if (s->tile_x) {
        for (int i = 0; i < n;) {
            int k = MIN(g->w - (int)sx, n - i);
            memcpy(tmp + i, row + sx, (size_t)k * 4);
            i += k;
            sx = 0;
        }
        return tmp;
    }
    int a = (int)CLAMP(x0 - sx, 0, n), b = (int)CLAMP(x1 - sx, a, n);
    px_fill(tmp, a, s->clamp ? row[x0] : 0);
    if (b > a)
        memcpy(tmp + a, row + sx + a, (size_t)(b - a) * 4);
    px_fill(tmp + b, n - b, s->clamp ? row[x1 - 1] : 0);
    return tmp;
}

/**
 * Write n pixels of a gradient whose stops are all opaque straight to their place; false for other
 * shaders.
 * @param s (Shader*)
 * @param x (int)
 * @param y (int)
 * @param n (int)
 * @param d (u32*)
 * @return (bool)
 */
bool shader_store(Shader* s, int x, int y, int n, u32* d) {
    if (!s->opaque || s->kind < SH_LINEAR || s->kind > SH_CONIC)
        return false;
    if (s->kind == SH_LINEAR && s->inv.b == 0)
        memcpy(d, shader_span(s, x, y, n), (size_t)n * 4);
    else
        grad_span(s, x, y, n, d);
    return true;
}

/**
 * Return n premultiplied pixels from device x, y; valid until the next call or shader_free().
 * @param s (Shader*)
 * @param x (int)
 * @param y (int)
 * @param n (int)
 * @return (const u32*)
 */
const u32* shader_span(Shader* s, int x, int y, int n) {
    if (n > s->tmp_cap) {
        s->tmp_cap = MAX(n, 1024);
        free(s->tmp);
        s->tmp = xreallocarray(NULL, (size_t)s->tmp_cap, 4);
    }
    const u32* p = s->tmp;
    switch (s->kind) {
    case SH_SOLID:
        px_fill(s->tmp, n, s->solid);
        return p;
    case SH_COPY:
        p = copy_span(s, x, y, n, s->tmp);
        break;
    case SH_IMAGE:
        image_span(s, x, y, n, s->tmp);
        break;
    case SH_NONE:
        memset(s->tmp, 0, (size_t)n * 4);
        return p;
    default:
        if (s->kind != SH_LINEAR || s->inv.b != 0 || s->row_x != x || s->row_n != n)
            grad_span(s, x, y, n, s->tmp);
        s->row_x = x;
        s->row_n = n;
        return p;
    }
    if (s->alpha < 255) {
        span_scale(s->tmp, p, n, s->alpha);
        p = s->tmp;
    }
    return p;
}
