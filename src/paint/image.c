#include "internal.h"

/**
 * Get the natural size and ratio of a CSS image, 0 where it has none; false: not available.
 * @param p (Painter*)
 * @param im (const CssImage*)
 * @param w (f32*)
 * @param h (f32*)
 * @param ratio (f32*)
 * @return (bool)
 */
bool pt_image_size(Painter* p, const CssImage* im, f32* w, f32* h, f32* ratio) {
    *w = *h = *ratio = 0;
    if (im->kind == IMG_NONE)
        return false;
    if (im->kind != IMG_URL)
        return true;
    if (!p->h || !p->h->image || !p->h->image(p->h->ud, im, w, h, ratio))
        return false;
    if (*ratio <= 0 && *w > 0 && *h > 0)
        *ratio = *w / *h;
    return true;
}

/**
 * Resolve the colour stops of a gradient along len, with hints and hues as extra stops.
 * @param im (const CssImage*)
 * @param len (f32)
 * @param a (Arena*)
 * @param n (int*)
 * @return (GradStop*)
 */
static GradStop* stops_of(const CssImage* im, f32 len, Arena* a, int* n) {
    int k    = im->nstops;
    f32 *pos = arena_array(a, f32, k), at = -INFINITY;
    for (int i = 0; i < k; i++) {
        pos[i] = im->stops[i].has_pos ? len > 0 ? len_resolve(im->stops[i].pos, len) / len : 0
                 : i == 0             ? 0
                 : i == k - 1         ? 1
                                      : NAN;
        if (!isnan(pos[i]))
            at = pos[i] = MAX(pos[i], at);
    }
    for (int i = 1; i < k; i++)
        if (isnan(pos[i])) {
            int j = i;
            while (isnan(pos[j]))
                j++;
            const f32 lo = pos[i - 1], hi = pos[j];
            for (int m = i; m < j; m++)
                pos[m] = lo + (hi - lo) * (f32)(m - i + 1) / (f32)(j - i + 1);
        }

    enum { PIECES = 16, FINE = 120 };

    GradStop* r = arena_array(a, GradStop, (size_t)k * (im->abs ? FINE + 1 : PIECES));
    *n          = 0;
    for (int i = 0; i < k; i++) {
        const bool hint = im->stops[i].is_hint && i && i < k - 1;
        if (im->abs) {
            const int j = i + 1 < k - 1 && im->stops[i + 1].is_hint ? i + 2 : i + 1;
            if (hint)
                continue;
            if (j >= k) {
                if (k == 1 || i == 0)
                    r[(*n)++] = (GradStop){pos[i], im->stops[i].c};
                continue;
            }
            const f32 lo = pos[i], hi = pos[j],
                      h = j == i + 2 && hi > lo
                              ? CLAMP((pos[i + 1] - lo) / (hi - lo), 0.001f, 0.999f)
                              : 0.5f;
            for (int m = 0; m <= FINE; m++) {
                if (m && m < FINE && !(hi > lo))
                    continue;
                const f32 t = (f32)m / FINE;
                r[(*n)++]   = (GradStop){
                    lo + (hi - lo) * t,
                    css_image_mix(im, i, j, h == 0.5f ? t : powf(t, logf(0.5f) / logf(h)))};
            }
            continue;
        }
        if (!hint) {
            r[(*n)++] = (GradStop){pos[i], im->stops[i].c};
            continue;
        }
        const f32 lo = pos[i - 1], hi = pos[i + 1], h = hi > lo ? (pos[i] - lo) / (hi - lo) : 0.5f;
        const Color x = im->stops[i - 1].c, y = im->stops[i + 1].c;
        if (h <= 0.001f) {
            r[(*n)++] = (GradStop){lo, y};
            continue;
        }
        if (h >= 0.999f) {
            r[(*n)++] = (GradStop){hi, x};
            continue;
        }
        for (int m = 1; m < PIECES; m++) {
            f32 t = (f32)m / PIECES, c = powf(t, logf(0.5f) / logf(h));
            const f32 al = x.a + (y.a - x.a) * c, u = al > 0 ? y.a * c / al : c;
            r[(*n)++] = (GradStop){
                lo + (hi - lo) * t,
                {x.r + (y.r - x.r) * u, x.g + (y.g - x.g) * u, x.b + (y.b - x.b) * u, al}};
        }
    }
    return r;
}

/**
 * Make the paint of a gradient image w by h at the origin; false when it has no stops or size.
 * @param im (const CssImage*)
 * @param w (f32)
 * @param h (f32)
 * @param a (Arena*)
 * @param out (Paint*)
 * @return (bool)
 */
bool pt_gradient(const CssImage* im, f32 w, f32 h, Arena* a, Paint* out) {
    if (im->nstops < 1 || !(w > 0) || !(h > 0))
        return false;
    Paint p = {.repeat = im->repeat, .xf = MAT_ID};
    f32 len = 1, x = len_resolve(im->px, w), y = len_resolve(im->py, h);
    switch (im->kind) {
    case IMG_LINEAR: {
        f32 t = im->angle * (f32)M_PI / 180, dx = sinf(t), dy = -cosf(t);
        if (im->to_corner) {
            dx = (f32)im->cx;
            dy = (f32)im->cy;
            if (im->cx && im->cy) {
                dx *= h;
                dy *= w;
                f32 l = hypotf(dx, dy);
                dx /= l;
                dy /= l;
            }
        }
        len    = fabsf(w * dx) + fabsf(h * dy);
        p.kind = PAINT_LINEAR;
        p.p0   = (Point){w / 2 - dx * len / 2, h / 2 - dy * len / 2};
        p.p1   = (Point){w / 2 + dx * len / 2, h / 2 + dy * len / 2};
        break;
    }
    case IMG_RADIAL: {
        f32 l = fabsf(x), r = fabsf(w - x), t = fabsf(y), b = fabsf(h - y), rx, ry;

        enum { FARTHEST_CORNER, CLOSEST_SIDE, CLOSEST_CORNER, FARTHEST_SIDE, EXPLICIT };

        bool closest = im->extent == CLOSEST_SIDE || im->extent == CLOSEST_CORNER,
             corner  = im->extent == FARTHEST_CORNER || im->extent == CLOSEST_CORNER;
        if (im->extent == EXPLICIT) {
            rx = len_resolve(im->rx, w);
            ry = im->shape ? rx : len_resolve(im->ry, h);
        } else {
            rx = closest ? MIN(l, r) : MAX(l, r);
            ry = closest ? MIN(t, b) : MAX(t, b);
            if (im->shape)
                rx = ry = corner ? hypotf(rx, ry) : closest ? MIN(rx, ry) : MAX(rx, ry);
            else if (corner) {
                rx *= sqrtf(2);
                ry *= sqrtf(2);
            }
        }
        rx     = MAX(rx, 1e-3f);
        ry     = MAX(ry, 1e-3f);
        len    = rx;
        p.kind = PAINT_RADIAL;
        p.r1   = 1;
        p.xf   = (Mat){rx, 0, 0, ry, x, y};
        break;
    }
    default:
        p.kind = PAINT_CONIC;
        p.p0   = (Point){x, y};
        p.r0   = im->angle * (f32)M_PI / 180;
    }
    int n;
    p.stops  = stops_of(im, len, a, &n);
    p.nstops = n;
    if (n == 1)
        p = paint_color(p.stops[0].c);
    *out = p;
    return true;
}

/**
 * Return the pixels of a gradient w by h, or NULL; the caller frees them.
 * @param p (Painter*)
 * @param im (const CssImage*)
 * @param w (f32)
 * @param h (f32)
 * @param read (bool) something else than the canvas of p looks at them
 * @return (Surface*)
 */
static Surface* gradient_pixels(Painter* p, const CssImage* im, f32 w, f32 h, bool read) {
    const int pw = (int)CLAMP(ceilf(w * p->snap.kx - 0.01f), 1, 8192),
              ph = (int)CLAMP(ceilf(h * p->snap.ky - 0.01f), 1, 8192);
    Surface* s   = surface_new(pw, ph);
    if (!s)
        return NULL;
    Arena ar = {0};
    Paint g;
    if (pt_gradient(im, w, h, &ar, &g) &&
        (read || !surface_stands_in(s, p->c, (Rect){0, 0, w, h}, &g))) {
        Canvas* k = canvas_new(s);
        canvas_set_tone(k, canvas_tone(p->c));
        canvas_set_transform(k, (Mat){(f32)pw / w, 0, 0, (f32)ph / h, 0, 0});
        canvas_fill_rect(k, (Rect){0, 0, w, h}, &g);
        canvas_free(k);
        surface_freeze(s);
    }
    arena_free(&ar);
    return s;
}

/**
 * Return pixels for an image to be shown w by h, or NULL; the caller frees them when *own is set.
 * @param p (Painter*)
 * @param im (const CssImage*)
 * @param w (f32)
 * @param h (f32)
 * @param own (bool*)
 * @return (Surface*)
 */
Surface* pt_image(Painter* p, const CssImage* im, f32 w, f32 h, bool* own) {
    f32 a, b, c;
    *own = false;
    if (im->kind == IMG_NONE)
        return NULL;
    SvgDoc* doc = im->kind == IMG_URL && p->h && p->h->vector ? p->h->vector(p->h->ud, im) : NULL;
    if (im->kind == IMG_URL && !doc)
        return p->h && p->h->image ? p->h->image(p->h->ud, im, &a, &b, &c) : NULL;
    if (doc)
        return svg_doc_raster(doc, (int)CLAMP(ceilf(w * p->snap.kx - 0.01f), 1, 8192),
                              (int)CLAMP(ceilf(h * p->snap.ky - 0.01f), 1, 8192), w, h,
                              canvas_tone(p->c), own);
    Surface* s = gradient_pixels(p, im, w, h, true);
    *own       = s != NULL;
    return s;
}

/**
 * Draw a CSS image stretched over d, a gradient as paint rather than as pixels.
 * @param p (Painter*)
 * @param im (const CssImage*)
 * @param d (Rect)
 * @param smooth (bool)
 * @return (void)
 */
void pt_draw_css_image(Painter* p, const CssImage* im, Rect d, bool smooth) {
    if (rect_empty(d))
        return;
    if (im->kind != IMG_URL && im->kind != IMG_NONE) {
        Arena a = {0};
        Paint g;
        if (pt_gradient(im, d.w, d.h, &a, &g)) {
            g.xf = mat_mul(pt_translate(d.x, d.y), g.xf);
            canvas_fill_rect(p->c, d, &g);
        }
        arena_free(&a);
        return;
    }
    bool own;
    Surface* s = pt_image(p, im, d.w, d.h, &own);
    if (s)
        canvas_draw_image(p->c, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, d, smooth);
    if (own)
        surface_free(s);
}

/**
 * css-backgrounds 3.9 and css-images "concrete object size". false: nothing to show.
 * @param l (const BgLayer*)
 * @param iw (f32)
 * @param ih (f32)
 * @param ratio (f32)
 * @param aw (f32)
 * @param ah (f32)
 * @param w (f32*)
 * @param h (f32*)
 * @return (bool)
 */
static bool tile_size(const BgLayer* l, f32 iw, f32 ih, f32 ratio, f32 aw, f32 ah, f32* w, f32* h) {
    if (l->size_kw) {
        if (ratio <= 0) {
            *w = aw;
            *h = ah;
        } else {
            bool by_w = (aw / ratio >= ah) == (l->size_kw == 1);
            if (by_w) {
                *w = aw;
                *h = aw / ratio;
            } else {
                *h = ah;
                *w = ah * ratio;
            }
        }
        return *w > 0 && *h > 0;
    }
    bool no_w = len_is_auto(l->size_w), no_h = len_is_auto(l->size_h);
    f32 sw = no_w ? 0 : MAX(0, len_resolve(l->size_w, aw)),
        sh = no_h ? 0 : MAX(0, len_resolve(l->size_h, ah));
    if (no_w && no_h) {
        if (iw > 0 && ih > 0) {
            sw = iw;
            sh = ih;
        } else if (iw > 0) {
            sw = iw;
            sh = ratio > 0 ? iw / ratio : ah;
        } else if (ih > 0) {
            sh = ih;
            sw = ratio > 0 ? ih * ratio : aw;
        } else if (ratio > 0) {
            sw = MIN(aw, ah * ratio);
            sh = sw / ratio;
        } else {
            sw = aw;
            sh = ah;
        }
    } else if (no_w)
        sw = ratio > 0 ? sh * ratio : iw > 0 ? iw : aw;
    else if (no_h)
        sh = ratio > 0 ? sw / ratio : ih > 0 ? ih : ah;
    *w = sw;
    *h = sh;
    return sw > 0 && sh > 0;
}

/**
 * One axis. Returns the distance from tile to tile.
 * @param mode (u8)
 * @param o (f32)
 * @param area (f32)
 * @param pos (Len)
 * @param size (f32*)
 * @param at (f32*)
 * @param tiled (bool*)
 * @return (f32)
 */
static f32 repeat_axis(u8 mode, f32 o, f32 area, Len pos, f32* size, f32* at, bool* tiled) {
    *tiled = mode != 1;
    if (mode == 3)
        *size = area / MAX(roundf(area / *size), 1);
    f32 step = *size;
    *at      = o + len_resolve(pos, area - *size);
    if (mode == 2) {
        f32 k = floorf(area / *size + 1e-4f);
        if (k >= 2) {
            *at  = o;
            step = *size + (area - k * *size) / (k - 1);
        } else
            *tiled = false;
    }
    return step;
}

/**
 * Round a length to whole device pixels, k per unit; what would become 0 stays as it is.
 * @param v (f32)
 * @param k (f32)
 * @return (f32)
 */
static f32 dev_round(f32 v, f32 k) {
    f32 d = roundf(v * k);
    return d >= 1 ? d / k : v;
}

/**
 * Tell whether a contains all of b, give or take a thousandth.
 * @param a (Rect)
 * @param b (Rect)
 * @return (bool)
 */
static bool covers(Rect a, Rect b) {
    return a.x <= b.x + 1e-3f && a.y <= b.y + 1e-3f && a.x + a.w >= b.x + b.w - 1e-3f &&
           a.y + a.h >= b.y + b.h - 1e-3f;
}

/**
 * Tell whether a layer moves with what its box scrolls: background-attachment: local.
 * @param l (const BgLayer*)
 * @param b (const Box*)
 * @return (bool)
 */
bool pt_scrolls_along(const BgLayer* l, const Box* b) {
    return l->attach == 2 && box_is_scroller(b) && b->kind != BOX_VIEWPORT;
}

/**
 * Move an area of a scroller with its content, and let it reach as far as that.
 * @param b (const Box*)
 * @param r (Rect) the border, padding or content box
 * @return (Rect)
 */
Rect pt_content_box(const Box* b, Rect r) {
    const Rect in = box_scroll_area((Box*)(uintptr_t)b);
    return (Rect){r.x + in.x - b->scroll_x, r.y + in.y - b->scroll_y, r.w + in.w, r.h + in.h};
}

/**
 * Return the positioning area of a layer; box gets the box it is clipped to: 0 border, 1, 2.
 * @param p (const Painter*)
 * @param l (const BgLayer*)
 * @param b (const Box*)
 * @param g (const BoxGeom*)
 * @param mask (bool)
 * @param box (u8*)
 * @return (Rect)
 */
static Rect layer_area(const Painter* p, const BgLayer* l, const Box* b, const BoxGeom* g,
                       bool mask, u8* box) {
    BoxGeom whole = *g;
    whole.border  = g->whole;
    const u8 org  = l->origin <= 2 ? l->origin : l->origin == 4 ? 2 : 0;
    Rect area     = org == 0 ? whole.border : org == 2 ? pt_con(&whole) : pt_pad(&whole);
    *box          = l->clip <= 2 ? l->clip : l->clip == 4 ? 2 : 0;
    if (l->attach == 1 && !pt_turned(b) && !mask)
        return (Rect){p->vsx - p->m.e, p->vsy - p->m.f, p->t->vp->w, p->t->vp->h};
    if (pt_scrolls_along(l, b)) {
        area = pt_content_box(b, area);
        *box = MAX(*box, 1);
    }
    return area;
}

typedef struct Tiles {
    Rect tile;
    f32 sx, sy;
    bool tx, ty;
} Tiles;

/**
 * Compute size, position and spacing of the copies in an area; false if there is nothing to paint.
 * @param p (const Painter*)
 * @param l (const BgLayer*)
 * @param area (Rect)
 * @param iw (f32)
 * @param ih (f32)
 * @param ratio (f32)
 * @param o (Tiles*)
 * @return (bool)
 */
static bool place_tiles(const Painter* p, const BgLayer* l, Rect area, f32 iw, f32 ih, f32 ratio,
                        Tiles* o) {
    const bool rx = l->repeat_x == 3, ry = l->repeat_y == 3;
    f32 w, h, x, y;
    if (!tile_size(l, iw, ih, ratio, area.w, area.h, &w, &h))
        return false;
    if (!l->size_kw && rx != ry) {
        if (rx && len_is_auto(l->size_h))
            h *= area.w / MAX(roundf(area.w / w), 1) / w;
        if (ry && len_is_auto(l->size_w))
            w *= area.h / MAX(roundf(area.h / h), 1) / h;
    }
    if (!rx)
        w = dev_round(w, p->snap.kx);
    if (!ry)
        h = dev_round(h, p->snap.ky);
    o->sx = repeat_axis(l->repeat_x, area.x, area.w, l->pos_x, &w, &x, &o->tx);
    o->sy = repeat_axis(l->repeat_y, area.y, area.h, l->pos_y, &h, &y, &o->ty);
    if (!(w > 0) || !(h > 0))
        return false;
    o->tile = (Rect){pt_sx(p, x), pt_sy(p, y), w, h};
    return true;
}

/**
 * Move the first copy to where it is seen; when that one is enough, stop repeating.
 * @param see (f32)
 * @param len (f32)
 * @param size (f32)
 * @param step (f32)
 * @param at (f32*)
 * @param repeats (bool*)
 * @return (void)
 */
static void first_seen(f32 see, f32 len, f32 size, f32 step, f32* at, bool* repeats) {
    if (!*repeats)
        return;
    *at += floorf((see - *at) / step) * step;
    if (*at + size <= see + 1e-3f)
        *at += step;
    if (*at + step >= see + len - 1e-3f)
        *repeats = false;
}

/**
 * Draw an image of size w, h into a new cell cw, ch large that has the gap to the next copy in it.
 * @param p (const Painter*)
 * @param s (const Surface*)
 * @param size (Rect)
 * @param cw (f32)
 * @param ch (f32)
 * @param smooth (bool)
 * @return (Surface*)
 */
static Surface* spaced_cell(const Painter* p, const Surface* s, Rect size, f32 cw, f32 ch,
                            bool smooth) {
    Surface* cell = surface_new((int)CLAMP(roundf(cw * p->snap.kx), 1, 8192),
                                (int)CLAMP(roundf(ch * p->snap.ky), 1, 8192));
    if (!cell)
        return NULL;
    Canvas* k = canvas_new(cell);
    canvas_set_transform(k, (Mat){(f32)cell->w / cw, 0, 0, (f32)cell->h / ch, 0, 0});
    canvas_draw_image(k, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, (Rect){0, 0, size.w, size.h},
                      smooth);
    canvas_free(k);
    return cell;
}

/**
 * Tell whether a gradient paint can fill tiled copies directly without rasterizing a tile bitmap.
 * @param pt (const Paint*)
 * @param o (const Tiles*)
 * @param spaced (bool)
 * @return (bool)
 */
static bool gradient_direct(const Paint* pt, const Tiles* o, bool spaced) {
    if (!o->tx && !o->ty)
        return true;
    if (spaced || pt->repeat)
        return false;
    if (pt->kind == PAINT_COLOR)
        return true;
    if (pt->kind == PAINT_LINEAR)
        return (!o->ty && fabsf(pt->p0.x - pt->p1.x) < 1e-4f) ||
               (!o->tx && fabsf(pt->p0.y - pt->p1.y) < 1e-4f);
    return false;
}

/**
 * Fill shape, or the rectangle fill without one, with the copies of the layer's image.
 * @param p (Painter*)
 * @param img (const CssImage*)
 * @param o (const Tiles*)
 * @param shape (const Path*)
 * @param fill (Rect)
 * @param clip (Rect)
 * @param smooth (bool)
 * @return (void)
 */
static void fill_tiles(Painter* p, const CssImage* img, const Tiles* o, const Path* shape,
                       Rect fill, Rect clip, bool smooth) {
    const Rect tile   = o->tile;
    const bool one    = !o->tx && !o->ty;
    const bool spaced = (o->tx && o->sx > tile.w + 1e-3f) || (o->ty && o->sy > tile.h + 1e-3f);
    bool own          = false;
    Arena ar          = {0};
    Paint pt;
    Surface *s = NULL, *cell = NULL;
    if (img->kind != IMG_URL && img->kind != IMG_NONE &&
        pt_gradient(img, tile.w, tile.h, &ar, &pt) && gradient_direct(&pt, o, spaced)) {
        pt.xf = mat_mul(pt_translate(tile.x, tile.y), pt.xf);
    } else if (one && img->kind != IMG_URL) {
        goto out;
    } else {
        own = img->kind != IMG_URL && img->kind != IMG_NONE;
        s   = own ? gradient_pixels(p, img, tile.w, tile.h, spaced)
                  : pt_image(p, img, tile.w, tile.h, &own);
        if (!s)
            goto out;
        if (one && !shape) {
            canvas_clip_rect(p->c, clip);
            canvas_draw_image(p->c, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, tile, smooth);
            goto out;
        }
        f32 w = tile.w, h = tile.h;
        if (spaced) {
            w    = o->tx ? o->sx : w;
            h    = o->ty ? o->sy : h;
            cell = spaced_cell(p, s, tile, w, h, smooth);
            if (!cell)
                goto out;
        }
        Surface* src = cell ? cell : s;
        if (own || cell)
            surface_freeze(src);
        pt = (Paint){.kind   = PAINT_IMAGE,
                     .image  = src,
                     .tile_x = o->tx,
                     .tile_y = o->ty,
                     .smooth = smooth,
                     .xf     = {w / (f32)src->w, 0, 0, h / (f32)src->h, tile.x, tile.y}};
    }
    if (shape)
        canvas_fill_path(p->c, shape, false, &pt);
    else
        canvas_fill_rect(p->c, fill, &pt);
out:
    if (own)
        surface_free(s);
    surface_free(cell);
    arena_free(&ar);
}

/**
 * Tell whether nothing of a layer is to be drawn: it is out of sight, or it is the texture of a
 * whole page that is drawn dark, with light text on it.
 * @param p (const Painter*)
 * @param l (const BgLayer*)
 * @param o (const Tiles*)
 * @param whole (bool) the layer covers the canvas
 * @param see (Rect) what is in sight
 * @return (bool)
 */
static bool left_out(const Painter* p, const BgLayer* l, const Tiles* o, bool whole, Rect see) {
    return rect_empty(see) ||
           (whole && l->img.kind == IMG_URL && (o->tx || o->ty) && canvas_tone(p->c) != TONE_NONE);
}

/**
 * Find the rectangle in which a layer shows.
 * @param l (const BgLayer*)
 * @param b (const Box*)
 * @param g (const BoxGeom*)
 * @param over (const Rect*) takes its place, or NULL
 * @param box (u8*) whose edge it follows: 0 border, 1 padding, 2 content
 * @param clip (Rect*)
 * @return (bool) true: that of a content box that scrolls, seen within the padding box
 */
static bool clip_of(const BgLayer* l, const Box* b, const BoxGeom* g, const Rect* over, u8* box,
                    Rect* clip) {
    *clip = over ? *over : *box == 2 ? pt_con(g) : *box ? pt_pad(g) : g->border;
    if (over || *box != 2 || !pt_scrolls_along(l, b))
        return false;
    *clip = rect_intersect(pt_content_box(b, *clip), pt_pad(g));
    *box  = 1;
    return true;
}

/**
 * Paint one background or mask layer: position, size, repeat and clip (css-backgrounds 3).
 * @param p (Painter*)
 * @param l (const BgLayer*)
 * @param b (const Box*)
 * @param g (const BoxGeom*)
 * @param over (const Rect*)
 * @param mask (bool)
 * @return (void)
 */
static void one_layer(Painter* p, const BgLayer* l, const Box* b, const BoxGeom* g,
                      const Rect* over, bool mask) {
    f32 iw, ih, ratio;
    if (!pt_image_size(p, &l->img, &iw, &ih, &ratio))
        return;
    if (b->cs->zoom > 0) {
        iw *= b->cs->zoom;
        ih *= b->cs->zoom;
    }
    u8 box;
    const Rect area = layer_area(p, l, b, g, mask, &box);
    if (!(area.w >= 0) || !(area.h >= 0))
        return;
    const bool unclipped = mask && l->clip == 7;
    Rect clip;
    const bool inner = clip_of(l, b, g, over, &box, &clip);
    if (unclipped)
        clip = pt_grow(canvas_clip_whole(p->c), 1);
    Tiles o;
    if (!place_tiles(p, l, area, iw, ih, ratio, &o))
        return;
    const Rect see = rect_intersect(clip, canvas_clip_whole(p->c));
    if (left_out(p, l, &o, over != NULL, rect_intersect(see, p->cull)))
        return;
    first_seen(see.x, see.w, o.tile.w, o.sx, &o.tile.x, &o.tx);
    first_seen(see.y, see.h, o.tile.h, o.sy, &o.tile.y, &o.ty);
    const Rect cover  = {o.tx ? clip.x : o.tile.x, o.ty ? clip.y : o.tile.y,
                         o.tx ? clip.w : o.tile.w, o.ty ? clip.h : o.tile.h};
    const bool round  = g->round && !over && !unclipped,
               direct = round && !inner && covers(cover, clip);
    Path shape        = {0};
    canvas_save(p->c);
    if (round)
        pt_box_path(&shape, g, box == 1 || box == 2 ? box : 0);
    if (round && !direct)
        canvas_clip_path(p->c, &shape, false);
    const Rect fill   = rect_intersect(rect_intersect(cover, clip), p->cull);
    const bool smooth = b->cs->image_rendering <= 2;
    canvas_set_blend(p->c, mask ? BLEND_SRC_OVER : (Blend)l->blend);
    fill_tiles(p, &l->img, &o, direct ? &shape : NULL, fill, clip, smooth);
    path_free(&shape);
    canvas_restore(p->c);
}

/**
 * Paint n image layers, the last one first; a clip rectangle replaces the clips of the layers.
 * @param p (Painter*)
 * @param l (const BgLayer*)
 * @param n (int)
 * @param b (const Box*)
 * @param cs (const ComputedStyle*)
 * @param g (const BoxGeom*)
 * @param clip (const Rect*)
 * @param mask (bool)
 * @return (void)
 */
void pt_bg_layers(Painter* p, const BgLayer* l, int n, const Box* b, const ComputedStyle* cs,
                  const BoxGeom* g, const Rect* clip, bool mask) {
    for (int i = n; i-- > 0;) {
        if (l[i].img.kind == IMG_NONE)
            continue;
        if (mask)
            one_layer(p, &l[i], b, g, clip, true);
        else if (pt_masked_clip(l[i].clip) && !clip) {
            canvas_push_layer(p->c, g->border, 1, (Blend)l[i].blend, NULL, 0);
            BgLayer k = l[i];
            k.clip    = 0;
            k.blend   = 0;
            canvas_retone(p->c, l[i].clip == 3 ? TONE_INK : TONE_GROUND);
            one_layer(p, &k, b, g, clip, false);
            canvas_push_layer(p->c, g->border, 1, BLEND_DST_IN, NULL, 0);
            pt_clip_mask(p, b, cs, g, l[i].clip);
            canvas_pop_layer(p->c);
            canvas_pop_layer(p->c);
        } else
            one_layer(p, &l[i], b, g, clip, false);
    }
}

/**
 * Return the part of a w by h image that object-view-box shows, all of it without one.
 * @param cs (const ComputedStyle*)
 * @param w (f32)
 * @param h (f32)
 * @return (Rect)
 */
Rect paint_view_box(const ComputedStyle* cs, f32 w, f32 h) {
    const ClipPath* k = cs ? cs->view_box : NULL;
    if (!k || !(w > 0) || !(h > 0))
        return (Rect){0, 0, w, h};
    const f32 t = len_resolve(k->v[0], h), r = len_resolve(k->v[1], w), b = len_resolve(k->v[2], h),
              l = len_resolve(k->v[3], w);
    return w - l - r > 0 && h - t - b > 0 ? (Rect){l, t, w - l - r, h - t - b} : (Rect){0, 0, w, h};
}

/**
 * Return where the whole w by h image lies when its part is stretched over d.
 * @param part (Rect)
 * @param d (Rect)
 * @param w (f32)
 * @param h (f32)
 * @return (Rect)
 */
Rect paint_whole_of(Rect part, Rect d, f32 w, f32 h) {
    const f32 kx = d.w / part.w, ky = d.h / part.h;
    return (Rect){d.x - part.x * kx, d.y - part.y * ky, w * kx, h * ky};
}
