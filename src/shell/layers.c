#include "layers.h"
#include "dev.h"
#include "kit.h"
#include "same.h"
#include "motion.h"
#include "mirror.h"
#include <math.h>

/**
 * Tell whether a layer of a page is covered until the page that comes is ready to be seen.
 * @param w (Win*)
 * @param l (LayerId)
 * @param ground (Color*) its color; may be NULL
 * @return (bool)
 */
bool layer_veiled(Win* w, LayerId l, Color* ground) {
    const Tab* t = chrome_opaque(l) ? win_shown(w, l) : NULL;
    return t && reader_veil(t, ground);
}

/**
 * Bring the page on a layer up to date and tell what a surface of this size would show of it.
 * @param w (Win*)
 * @param l (LayerId)
 * @param pw (int)
 * @param ph (int)
 * @return (const CanvasSum*) NULL when that is not known
 */
const CanvasSum* layer_sum(Win* w, LayerId l, int pw, int ph) {
    Tab* t = win_shown(w, l);
    if (!t || !t->page || layer_veiled(w, l, NULL))
        return NULL;
    app.in_page++;
    const CanvasSum* now = page_sum(t->page, pw, ph);
    app.in_page--;
    if (t->fit_ms < 0)
        t->fit_ms = now_ms() - t->fit_at;
    return now;
}

/**
 * Paint a layer: what has changed of the page that is on it, or a part of the interface over
 * nothing.
 * @param w (Win*)
 * @param l (LayerId)
 * @param r (Rect) its place, chrome_layer_rect
 * @param out (Surface*) of that size in device pixels
 * @param shown (CanvasSum*) what out shows of a page
 * @return (void)
 */
void layer_paint(Win* w, LayerId l, Rect r, Surface* out, CanvasSum* shown) {
    Color ground;
    if (layer_veiled(w, l, &ground)) {
        shown->w  = 0;
        Canvas* c = canvas_new(out);
        canvas_clear(c, ground);
        canvas_free(c);
        return;
    }
    if (chrome_opaque(l) && win_shown(w, l)->page) {
        app.in_page++;
        page_paint_over(win_shown(w, l)->page, out, shown);
        app.in_page--;
        w->grips.drawn = win_phone(w) && w->grips.on;
        if (w->grips.drawn) {
            Canvas* c = canvas_new(out);
            canvas_set_transform(c, (Mat){layer_dpr(w, l), 0, 0, layer_dpr(w, l), 0, 0});
            phone_grips_paint(w, c);
            canvas_free(c);
        }
        return;
    }
    shown->w = 0;
    if (chrome_opaque(l) && win_shown(w, l)->away) {
        same_paint(w, win_shown(w, l), out);
        return;
    }
    for (int y = 0; y < out->h; y++)
        memset(out->px + (size_t)y * (size_t)out->stride, 0, (size_t)out->w * 4);
    Canvas* c = canvas_new(out);
    canvas_set_transform(c, (Mat){w->dpr, 0, 0, w->dpr, -r.x * w->dpr, -r.y * w->dpr});
    mirror_canvas(w, c);
    chrome_paint(w, l, c);
    canvas_free(c);
}

/**
 * Paint what is behind all layers: the colors of the space, and the frame around the page of a view
 * that has the input.
 * @param w (Win*)
 * @param c (Canvas*) the window in device pixels
 * @return (void)
 */
void layers_ground(Win* w, Canvas* c) {
    const Theme look  = chrome_theme(w);
    Color ring        = {0};
    const Rect ringed = panes_frame(w, &ring);
    canvas_clear(c, look.bg);
    canvas_save(c);
    canvas_set_transform(c, (Mat){w->dpr, 0, 0, w->dpr, 0, 0});
    mirror_canvas(w, c);
    theme_fill(c, &look, (Rect){0, 0, w->w, w->h});
    if (!rect_empty(ringed))
        ui_border(c, ringed, FRAME_ROUND, 2, ring);
    canvas_restore(c);
}

/**
 * Return how many pixels of the window one of a page takes: another number than 1 when a tool
 * shows it as another device does.
 * @param w (const Win*)
 * @param t (const Tab*) with a page
 * @return (f32)
 */
f32 layer_scale(const Win* w, const Tab* t) {
    return t->pdpr > 0 ? w->dpr * dev_scale(t) / t->pdpr : 1;
}

/**
 * Return how many pixels a point of what a layer shows has: those of the window, or of the device
 * that a page is shown as.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (f32)
 */
f32 layer_dpr(Win* w, LayerId l) {
    const Tab* t = chrome_opaque(l) && !layer_veiled(w, l, NULL) ? win_shown(w, l) : NULL;
    return t && t->page && t->pdpr > 0 ? t->pdpr : w->dpr;
}

/**
 * Return how large the page of a layer is shown, for a device that has more room than there is.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (f32) 1: as it is
 */
f32 layer_shrunk(Win* w, LayerId l) {
    const Tab* t = chrome_opaque(l) ? win_shown(w, l) : NULL;
    return t ? dev_scale(t) : 1;
}

/**
 * Tell whether a layer shows a page in another size than it is painted in.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (bool)
 */
static bool is_sized(Win* w, LayerId l) {
    const Tab* t = chrome_opaque(l) ? win_shown(w, l) : NULL;
    return t && t->page && !layer_veiled(w, l, NULL) && layer_scale(w, t) != 1;
}

/**
 * Clip to the place of a layer, with round corners where it has them, and take its opacity.
 * @param w (Win*)
 * @param l (LayerId)
 * @param s (const Surface*) its picture
 * @param c (Canvas*) the window in device pixels, saved by the caller
 * @return (Rect) where the picture goes; that of a page can be larger than its place
 */
Rect layer_cut(Win* w, LayerId l, const Surface* s, Canvas* c) {
    const LayerLook look = motion_look(w, l);
    const Rect r         = look.r;
    const f32 k = w->dpr, round = chrome_radius(w, l) * k;
    Rect at = {r.x * k, r.y * k, (f32)s->w, (f32)s->h};
    canvas_set_alpha(c, look.a);
    if (!chrome_opaque(l))
        return at;
    const bool sized = is_sized(w, l);
    at.w             = sized ? r.w * k : MIN(at.w, r.w * k);
    at.h             = sized ? r.h * k : MIN(at.h, r.h * k);
    if (round > 0) {
        Path clip = {0};
        path_rrect(&clip, at, (f32[8]){round, round, round, round, round, round, round, round});
        canvas_clip_path(c, &clip, false);
        path_free(&clip);
    }
    return at;
}

/**
 * Draw the picture of a layer; that of a page shown as on another device is made to fit.
 * @param w (Win*)
 * @param l (LayerId)
 * @param s (const Surface*)
 * @param at (Rect) from layer_cut
 * @param c (Canvas*)
 * @return (void)
 */
void layer_draw(Win* w, LayerId l, const Surface* s, Rect at, Canvas* c) {
    const bool sized = is_sized(w, l);
    const Rect all   = {0, 0, (f32)s->w, (f32)s->h};
    canvas_draw_image(c, s, sized ? all : (Rect){0, 0, at.w, at.h}, at, sized);
}

/**
 * Draw a painted layer in its place.
 * @param w (Win*)
 * @param l (LayerId)
 * @param s (const Surface*)
 * @param c (Canvas*) the window in device pixels
 * @return (void)
 */
void layer_compose(Win* w, LayerId l, const Surface* s, Canvas* c) {
    canvas_save(c);
    const Rect at = layer_cut(w, l, s, c);
    layer_draw(w, l, s, at, c);
    canvas_restore(c);
}

/**
 * Grow a rectangle to hold another; an empty one holds nothing yet.
 * @param a (Rect*)
 * @param b (Rect)
 * @return (void)
 */
static void join(Rect* a, Rect b) {
    if (!(b.w > 0 && b.h > 0))
        return;
    if (!(a->w > 0 && a->h > 0)) {
        *a = b;
        return;
    }
    f32 x = MIN(a->x, b.x), y = MIN(a->y, b.y);
    *a = (Rect){x, y, MAX(a->x + a->w, b.x + b.w) - x, MAX(a->y + a->h, b.y + b.h) - y};
}

/**
 * Note where a layer is now; what it uncovers and covers has to be shown anew when it has moved.
 * @param k (Layers*)
 * @param l (int)
 * @param look (LayerLook)
 * @param damage (Rect*)
 * @return (void)
 */
static void place(Layers* k, int l, LayerLook look, Rect* damage) {
    const Rect was = k->at[l], r = look.r;
    const bool show = !rect_empty(r);
    if (show == k->shown[l] && (!show || (look.a == k->a[l] && r.x == was.x && r.y == was.y &&
                                          r.w == was.w && r.h == was.h)))
        return;
    if (k->shown[l])
        join(damage, was);
    if (show)
        join(damage, r);
    k->shown[l] = show;
    k->at[l]    = r;
    k->a[l]     = look.a;
}

/**
 * Paint what has changed of a page, and nothing when it looks as before.
 * @param w (Win*)
 * @param k (Layers*)
 * @param l (LayerId)
 * @param damage (Rect*) grows by the parts that were painted
 * @return (void)
 */
static void refresh_page(Win* w, Layers* k, LayerId l, Rect* damage) {
    Surface* s           = k->s[l];
    const CanvasSum* now = layer_sum(w, l, s->w, s->h);
    Rect r = k->at[l], parts[CANVAS_SUM_RECTS] = {{0, 0, (f32)s->w, (f32)s->h}};

    if (w->grips.on || w->grips.drawn)
        k->has[l].w = 0;
    const bool still = now && now->ox == k->has[l].ox && now->oy == k->has[l].oy;
    int n            = still ? canvas_sum_diff(&k->has[l], now, parts) : 1;
    if (n)
        layer_paint(w, l, r, s, &k->has[l]);
    for (int i = 0; i < n; i++)
        join(damage, (Rect){r.x + parts[i].x / w->dpr, r.y + parts[i].y / w->dpr,
                            parts[i].w / w->dpr, parts[i].h / w->dpr});
    if (win_shown(w, l)->page)
        page_painted(win_shown(w, l)->page);
}

/**
 * Tell which page a layer shows when it is painted.
 * @param w (Win*)
 * @param l (LayerId)
 * @param t (const Tab*) on that layer, or NULL
 * @return (int) Tab.id; 0 for none, a veil, or a page that is in another window
 */
static int picture_of(Win* w, LayerId l, const Tab* t) {
    return t && !t->away && !layer_veiled(w, l, NULL) ? t->id : 0;
}

/**
 * Paint a layer again if its size or what is on it has changed.
 * @param w (Win*)
 * @param k (Layers*)
 * @param l (LayerId)
 * @param dirty (u32) what the window says
 * @param damage (Rect*) grows by what looks different now
 * @return (void)
 */
static void refresh(Win* w, Layers* k, LayerId l, u32 dirty, Rect* damage) {
    Rect r    = k->at[l];
    Tab* t    = chrome_opaque(l) ? win_shown(w, l) : NULL;
    bool want = dirty & DIRTY(l);
    f32 dpr   = w->dpr;
    if (t && t->page) {
        r.w = (f32)t->pw;
        r.h = (f32)t->ph;
        dpr = t->pdpr > 0 ? t->pdpr : dpr;
    }
    int pw = (int)lroundf(r.w * dpr), ph = (int)lroundf(r.h * dpr);
    if (chrome_opaque(l)) {
        if (!t || (!t->page && !t->away))
            return;
        if (app.in_page) {
            w->dirty |= dirty & DIRTY(l);
            return;
        }
        want = want || (t->page && tab_needs_paint(t)) || k->tab[l] != picture_of(w, l, t);
    }
    if (k->s[l] && (k->s[l]->w != pw || k->s[l]->h != ph)) {
        surface_free(k->s[l]);
        k->s[l]     = NULL;
        k->has[l].w = 0;
    }
    if (pw <= 0 || ph <= 0 || pw > 16384 || ph > 16384 || (k->s[l] && !want))
        return;
    if (!k->s[l] && !(k->s[l] = surface_new(pw, ph)))
        return;
    k->tab[l] = picture_of(w, l, t);
    if (t)
        refresh_page(w, k, l, damage);
    else {
        layer_paint(w, l, chrome_layer_rect(w, l), k->s[l], &k->has[l]);
        join(damage, r);
    }
}

/**
 * Give every page layer the picture of its page when another one has it: the input has gone to
 * another page of the view, or their places have changed.
 * @param w (Win*)
 * @param k (Layers*)
 * @return (void)
 */
static void sort_pages(Win* w, Layers* k) {
    for (int l = L_PAGE6; l <= L_PAGE; l++) {
        const Tab* t = win_shown(w, (LayerId)l);
        for (int o = L_PAGE6; t && k->tab[l] != t->id && o <= L_PAGE; o++) {
            if (!k->s[o] || k->tab[o] != t->id)
                continue;
            Surface* const s    = k->s[o];
            const int tab       = k->tab[o];
            const CanvasSum has = k->has[o];
            k->s[o]             = k->s[l];
            k->tab[o]           = k->tab[l];
            k->has[o]           = k->has[l];
            k->s[l]             = s;
            k->tab[l]           = tab;
            k->has[l]           = has;
            k->shown[l] = k->shown[o] = false;
        }
    }
}

/**
 * Draw a frame of a window: bring its model up to date and paint every layer that has changed.
 * @param w (Win*)
 * @param k (Layers*)
 * @param damage (Rect*) what looks different now, in window points
 * @return (bool) true when anything does
 */
bool layers_draw(Win* w, Layers* k, Rect* damage) {
    *damage = (Rect){0};
    if (k->drawing || !win_tab(w))
        return false;
    k->drawing = true;
    f64 t0 = now_ms(), page_ms = 0;
    win_frame(w, t0);
    u32 dirty = w->dirty;
    w->dirty  = 0;
    if (dirty & DIRTY(L_CHROME))
        dirty |= DIRTY(L_PHONE);
    sort_pages(w, k);
    for (int l = 0; l < L__N; l++) {
        const LayerLook look = motion_look(w, (LayerId)l);
        place(k, l, look, damage);
        if (rect_empty(look.r)) {
            if (l != L_PAGE && k->s[l]) {
                surface_free(k->s[l]);
                k->s[l]     = NULL;
                k->has[l].w = 0;
            }
            continue;
        }
        if (look.going)
            continue;
        f64 a = now_ms();
        refresh(w, k, (LayerId)l, dirty, damage);
        page_ms += chrome_opaque((LayerId)l) ? now_ms() - a : 0;
    }
    Behind now;
    memset(&now, 0, sizeof now);
    now.theme = chrome_theme(w);
    now.ring  = panes_frame(w, &now.color);
    if (memcmp(&now, &k->behind, sizeof now) != 0)
        join(damage, (Rect){0, 0, w->w, w->h});
    k->behind  = now;
    k->drawing = false;
    if (frame_log.on && frame_log.n < (int)ARRAY_LEN(frame_log.p)) {
        frame_log.p[frame_log.n].t      = t0;
        frame_log.p[frame_log.n].work   = now_ms() - t0;
        frame_log.p[frame_log.n++].page = page_ms;
    }
    return damage->w > 0 && damage->h > 0;
}

/**
 * Paint one layer now, also in the middle of a frame.
 * @param w (Win*)
 * @param k (Layers*)
 * @param l (LayerId) none that shows a page
 * @param damage (Rect*) what looks different now, in window points
 * @return (bool) true when anything does
 */
bool layers_draw_one(Win* w, Layers* k, LayerId l, Rect* damage) {
    const LayerLook look = motion_look(w, l);
    *damage              = (Rect){0};
    place(k, l, look, damage);
    if (!rect_empty(look.r) && !look.going)
        refresh(w, k, l, DIRTY(l), damage);
    return !rect_empty(*damage);
}

/**
 * Put the layers of a window together.
 * @param w (Win*)
 * @param k (const Layers*)
 * @param out (Surface*) the window in device pixels
 * @param of (Rect) the part to bring up to date, in window points
 * @return (void)
 */
void layers_compose(Win* w, const Layers* k, Surface* out, Rect of) {
    f32 d = w->dpr, x0 = floorf(of.x * d), y0 = floorf(of.y * d);
    Canvas* c = canvas_new(out);
    canvas_clip_rect(c,
                     (Rect){x0, y0, ceilf((of.x + of.w) * d) - x0, ceilf((of.y + of.h) * d) - y0});
    layers_ground(w, c);
    for (int l = 0; l < L__N; l++)
        if (k->shown[l] && k->s[l])
            layer_compose(w, (LayerId)l, k->s[l], c);
    canvas_free(c);
}

/**
 * Lend out the page of a tab as it was painted last, if a layer still has it.
 * @param k (const Layers*)
 * @param t (Tab*)
 * @param use (void (*)(Tab*, const Surface*))
 * @return (void)
 */
void layers_last_frame(const Layers* k, Tab* t, void (*use)(Tab*, const Surface*)) {
    for (int l = 0; l < L__N; l++)
        if (k->s[l] && k->tab[l] == t->id && chrome_opaque((LayerId)l)) {
            use(t, k->s[l]);
            return;
        }
}

/**
 * Free the pictures of a window.
 * @param k (Layers*)
 * @return (void)
 */
void layers_free(Layers* k) {
    for (int l = 0; l < L__N; l++) {
        if (k->s[l])
            surface_free(k->s[l]);
        canvas_sum_free(&k->has[l]);
    }
    *k = (Layers){0};
}
