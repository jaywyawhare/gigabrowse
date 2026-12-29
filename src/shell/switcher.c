#include "kit.h"
#include "mirror.h"
#include <string.h>

#define SHOW_MS 140
#define COLS 5
#define PAD 14.f
#define CELL 192.f
#define CELL_MIN 146.f
#define CELL_TEXT 30.f
#define THUMB_W 352
#define THUMB_H 220
#define THUMBS 24
#define PREVIEW_MS 600
#define PREVIEW_AGAIN 400
#define PREVIEW_W 248.f
#define LINES 4
#define LINE 17.f

/**
 * Return the title of a tab, or its address when it has none.
 * @param t (const Tab*)
 * @return (Str)
 */
static Str tab_name(const Tab* t) { return tab_label(t); }

/**
 * Tell apart the documents of a tab, by address without the fragment.
 * @param t (const Tab*)
 * @return (u64)
 */
static u64 thumb_key(const Tab* t) {
    Str u       = str_c(t->url ? t->url : "");
    ptrdiff_t f = str_find_ch(u, '#');
    return str_hash(f < 0 ? u : str_sub(u, 0, (size_t)f));
}

/**
 * Forget the pictures of the tabs that were seen longest ago, above the number that is kept.
 * @param but (const Tab*) keeps its own
 * @return (void)
 */
static void thumb_trim(const Tab* but) {
    for (;;) {
        int n     = 0;
        Tab* last = NULL;
        EACH_TAB(t) {
            n += t->thumb != NULL;
            if (t != but && t->thumb && (!last || t->seen < last->seen))
                last = t;
        }
        if (n <= THUMBS)
            return;
        surface_free(last->thumb);
        last->thumb = NULL;
    }
}

/**
 * Return the mean of a box of pixels, from at most four by four of them: every switch waits for it.
 * @param p (const u32*) its first pixel
 * @param stride (ptrdiff_t)
 * @param w (int)
 * @param h (int)
 * @return (u32)
 */
static u32 box_mean(const u32* p, ptrdiff_t stride, int w, int h) {
    int dx = 1 + (w - 1) / 4, dy = 1 + (h - 1) / 4;
    u32 rb = 0, ag = 0, n = 0;
    for (int y = 0; y < h; y += dy)
        for (int x = 0; x < w; x += dx, n++) {
            u32 q = p[y * stride + x];
            rb += q & 0xff00ff;
            ag += q >> 8 & 0xff00ff;
        }
    return (rb & 0xffff) / n | (rb >> 16) / n << 16 | (ag & 0xffff) / n << 8 | (ag >> 16) / n << 24;
}

/**
 * Keep a small copy of what a page looks like: its upper part, as wide as fits the shape.
 * @param t (Tab*)
 * @param s (const Surface*) the page as painted
 * @return (void)
 */
void thumb_take(Tab* t, const Surface* s) {
    int w = MIN(s->w, s->h * THUMB_W / THUMB_H), h = w * THUMB_H / THUMB_W;
    if (w < 16)
        return;
    if (!t->thumb)
        t->thumb = surface_new(THUMB_W, THUMB_H);
    if (!t->thumb)
        return;
    const u32* from = s->px + (s->w - w) / 2;
    for (int y = 0; y < THUMB_H; y++)
        for (int x = 0; x < THUMB_W; x++) {
            int x0 = x * w / THUMB_W, y0 = y * h / THUMB_H;
            t->thumb->px[y * t->thumb->stride + x] =
                box_mean(from + (ptrdiff_t)y0 * s->stride + x0, s->stride,
                         MAX(1, (x + 1) * w / THUMB_W - x0), MAX(1, (y + 1) * h / THUMB_H - y0));
        }
    t->thumb_key = thumb_key(t);
    thumb_trim(t);
}

/**
 * Take pictures of the tabs on screen, from the frames that were painted last.
 * @param w (Win*)
 * @return (void)
 */
void thumb_shown(Win* w) {
    const Tab* t = win_base(w);
    for (int i = 0; t && i < split_count(t); i++)
        if (split_tab(t, i)->page)
            plat_last_frame(split_tab(t, i), thumb_take);
}

/**
 * Return the picture of a tab, or NULL when there is none of the document it is at.
 * @param t (const Tab*)
 * @return (const Surface*)
 */
const Surface* thumb_of(const Tab* t) {
    return t->thumb && t->thumb_key == thumb_key(t) ? t->thumb : NULL;
}

/**
 * Return the mean color of an icon, a grey when there is none.
 * @param s (const Surface*) or NULL
 * @return (Color)
 */
static Color icon_tint(const Surface* s) {
    u64 r = 0, g = 0, b = 0, a = 0;
    for (int y = 0; s && y < s->h; y++)
        for (int x = 0; x < s->w; x++) {
            u32 p = s->px[(size_t)y * (size_t)s->stride + (size_t)x];
            a += p >> 24;
            r += p >> 16 & 255;
            g += p >> 8 & 255;
            b += p & 255;
        }
    f32 k = a ? 1 / (f32)a : 0;
    return a ? (Color){(f32)r * k, (f32)g * k, (f32)b * k, 1} : col_hex(0x85868c);
}

/**
 * Draw the picture of a tab, as much of its upper left part as r has room for, or its icon on a
 * card tinted like it.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (Tab*)
 * @param r (Rect)
 * @param px (f32) of the edge
 * @return (void)
 */
static void paint_face(Canvas* c, const Theme* t, Tab* tab, Rect r, f32 px) {
    const Surface* s = thumb_of(tab);
    f32 rad          = 7;
    if (s) {
        Path p = {0};
        path_rrect(&p, r, (f32[8]){rad, rad, rad, rad, rad, rad, rad, rad});
        canvas_save(c);
        canvas_clip_path(c, &p, false);
        Rect from = {0, 0, MIN(THUMB_W, r.w * THUMB_H / r.h), MIN(THUMB_H, r.h * THUMB_W / r.w)};
        mirror_image(c, s, from, r, true);
        canvas_restore(c);
        path_free(&p);
    } else {
        Str url = str_c(tab->url);
        f32 x = r.x + r.w / 2, y = r.y + r.h / 2;
        tab_find_icon(tab);
        ui_rrect(c, r, rad, col_a(icon_tint(tab->icon), t->dark ? .3f : .17f));
        if (str_starts(url, S("about:")))
            ui_icon(c, pages_is_new_tab(url) ? IC_TAB : IC_INFO, x, y, 30, t->dim);
        else
            site_icon(c, t, tab->icon, url, x, y, 32);
    }
    ui_border(c, r, rad, px, col_a(t->text, .2f));
}

/**
 * Draw the pictures of all pages in the view of a tab as they are laid out there.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (Tab*)
 * @param r (Rect)
 * @param px (f32) of the edges
 * @return (void)
 */
static void paint_view(Canvas* c, const Theme* t, Tab* tab, Rect r, f32 px) {
    SplitPlaces at = {.pane = {r}};
    if (tab->split)
        split_place(&tab->split->plan, r, (SplitRoom){.gap = 3}, &at);
    for (int i = 0; i < split_count(tab); i++)
        paint_face(c, t, split_tab(tab, i), at.pane[i], px);
}

/**
 * Return the index of the tab in a place of the card, or -1.
 * @param w (const Win*)
 * @param k (int)
 * @return (int)
 */
static int tab_at(const Win* w, int k) {
    for (size_t i = 0; k >= 0 && k < w->sw.n && i < w->tabs.n; i++)
        if (w->tabs.p[i]->id == w->sw.ids[k])
            return (int)i;
    return -1;
}

/**
 * Tell whether a tab was used later than another; one opened behind and never seen comes last.
 * @param a (const Tab*)
 * @param b (const Tab*)
 * @return (bool)
 */
static bool used_later(const Tab* a, const Tab* b) {
    return a->behind != b->behind ? b->behind : a->seen > b->seen;
}

/**
 * List the tabs of the space, the active one first and the others by last use.
 * @param w (Win*)
 * @return (void)
 */
static void list_tabs(Win* w) {
    Tab* v[SWITCH_MAX + 1] = {win_base(w)};
    int n                  = 1;
    for (size_t i = 0; i < w->tabs.n; i++) {
        Tab* t = w->tabs.p[i];
        if (t == v[0] || !tab_shown(w, t))
            continue;
        int k = n;
        for (; k > 1 && used_later(t, v[k - 1]); k--)
            v[k] = v[k - 1];
        v[k] = t;
        n    = MIN(n + 1, SWITCH_MAX);
    }
    for (int i = 0; i < n; i++)
        w->sw.ids[i] = v[i]->id;
    w->sw.n = n;
}

/**
 * Put the card over the page, in one row or two, with as many tabs as fit.
 * @param w (Win*)
 * @return (void)
 */
static void layout_switcher(Win* w) {
    Switcher* s = &w->sw;
    int n = 0, sel = s->sel;
    for (int i = 0; i < s->n; i++) {
        if (tab_at(w, i) >= 0)
            s->ids[n++] = s->ids[i];
        else if (i < s->sel)
            sel--;
    }
    s->n   = n;
    s->sel = sel;
    if (!n)
        s->on = s->shown = false;
    Rect a    = w->g.area.w >= 420 ? w->g.area : (Rect){0, 0, w->w, w->h};
    f32 room  = a.w - 32 - 2 * PAD;
    int fit   = CLAMP((int)(room / CELL_MIN), 2, COLS);
    s->cell_w = floorf(MIN(CELL, room / (f32)fit));
    s->cell_h = roundf((s->cell_w - 16) * THUMB_H / THUMB_W) + 8 + CELL_TEXT;
    bool two  = n > fit && 2 * s->cell_h + 2 * PAD <= a.h - 24;
    s->n      = MIN(n, two ? 2 * fit : fit);
    s->cols   = MAX(1, two ? (s->n + 1) / 2 : s->n);
    s->sel    = CLAMP(s->sel, 0, MAX(0, s->n - 1));
    f32 cw = (f32)s->cols * s->cell_w + 2 * PAD, ch = (two ? 2 : 1) * s->cell_h + 2 * PAD;
    s->card = (Rect){roundf(a.x + (a.w - cw) / 2), roundf(a.y + (a.h - ch) * .45f), cw, ch};
}

/**
 * Return the place of a tab on the card.
 * @param w (const Win*)
 * @param i (int)
 * @return (Rect) empty when the card does not show it
 */
Rect switch_rect(const Win* w, int i) {
    const Switcher* s = &w->sw;
    if (!s->shown || i < 0 || i >= s->n)
        return (Rect){0};
    return (Rect){s->card.x + PAD + (f32)(i % s->cols) * s->cell_w,
                  s->card.y + PAD + (f32)(i / s->cols) * s->cell_h, s->cell_w, s->cell_h};
}

/**
 * Return the tab of the card at a point.
 * @param w (const Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (int) -1 when there is none
 */
int switch_hit(const Win* w, f32 x, f32 y) {
    for (int i = 0; w->sw.shown && i < w->sw.n; i++)
        if (in(switch_rect(w, i), x, y))
            return i;
    return -1;
}

/**
 * Append the title of a tab of the card, or those of all pages in its view.
 * @param w (const Win*)
 * @param i (int)
 * @param b (Buf*)
 * @return (void)
 */
void switch_name(const Win* w, int i, Buf* b) {
    int at = tab_at(w, i);
    if (at < 0)
        return;
    const Tab* t = w->tabs.p[at];
    buf_puts(b, str_sub(tab_name(t), 0, 160));
    for (int k = 0; k < split_count(t); k++)
        if (split_tab(t, k) != t) {
            buf_puts(b, S(", "));
            buf_puts(b, str_sub(tab_name(split_tab(t, k)), 0, 160));
        }
}

/**
 * Choose a place of the card.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
static void choose(Win* w, int i) {
    if (i == w->sw.sel)
        return;
    w->sw.sel = i;
    win_dirty(w, DIRTY(L_POPUP));
    if (w->sw.shown)
        plat_ax_changed(w);
}

/**
 * Put the card on screen, with a picture of the active tab as it is now.
 * @param w (Win*)
 * @return (void)
 */
static void show_card(Win* w) {
    thumb_shown(w);
    w->sw.x = w->mx;
    w->sw.y = w->my;
    win_mouse_leave(w);
    if (w->closing)
        return;
    plat_cursor(w, 0);
    w->sw.shown = true;
    chrome_layout(w);
    win_dirty(w, DIRTY_UI);
    plat_ax_changed(w);
}

/**
 * Go on by one for a press of Tab with Control: to the tab used last, or to the next of the list
 * when the user wants that.
 * @param w (Win*)
 * @param by (int) 1 or -1
 * @param repeat (bool) the key is held down: the end of the row stops it
 * @return (void)
 */
void switch_step(Win* w, int by, bool repeat) {
    Switcher* s = &w->sw;
    if (!app.prof.set.tab_recent) {
        win_command(w, by > 0 ? CMD_NEXT_TAB : CMD_PREV_TAB);
        return;
    }
    if (!win_base(w) || w->drag.on || w->folders.lifted)
        return;
    if (!s->on) {
        list_tabs(w);
        s->sel = 0;
        s->due = now_ms() + SHOW_MS;
        layout_switcher(w);
        s->on = s->n > 1;
    } else if (!s->shown)
        show_card(w);
    int to = s->sel + by;
    if (s->on && s->n && !(repeat && (to < 0 || to >= s->n)))
        choose(w, (to + s->n) % s->n);
    plat_wake();
}

/**
 * Take the card away, and go to the chosen tab or stay.
 * @param w (Win*)
 * @param go (bool)
 * @return (void)
 */
void switch_end(Win* w, bool go) {
    if (!w->sw.on)
        return;
    int to   = tab_at(w, w->sw.sel);
    w->sw.on = w->sw.shown = false;
    chrome_layout(w);
    win_dirty(w, DIRTY_UI);
    if (go && to >= 0 && to != w->active)
        win_select(w, to);
    else
        plat_ax_changed(w);
}

/**
 * Handle a key while Control is held after Tab: arrows move, Return goes, Escape stays.
 * @param w (Win*)
 * @param key (Str) as the DOM names it
 * @return (bool) false when no switch is under way
 */
bool switch_key(Win* w, Str key) {
    Switcher* s = &w->sw;
    if (!s->on)
        return false;
    if (str_eq(key, S("Escape")) || str_eq(key, S("Enter"))) {
        switch_end(w, str_eq(key, S("Enter")));
        return true;
    }
    if (str_eq(key, S("ArrowRight")) || str_eq(key, S("ArrowLeft"))) {
        switch_step(w, str_eq(key, S("ArrowRight")) != mirrored() ? 1 : -1, false);
        return true;
    }
    bool down_ = str_eq(key, S("ArrowDown"));
    int to     = down_ ? MIN(s->sel + s->cols, s->n - 1) : s->sel - s->cols;
    if (down_ ? s->sel / s->cols < (s->n - 1) / s->cols : str_eq(key, S("ArrowUp")) && to >= 0)
        choose(w, to);
    return true;
}

/**
 * Handle the pointer while the card is shown: moving chooses, pressing goes or, outside, stays.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param press (bool)
 * @param held (bool) Control is
 * @return (bool) false when the card is not shown
 */
bool switch_mouse(Win* w, f32 x, f32 y, bool press, bool held) {
    Switcher* s = &w->sw;
    if (!s->on)
        return false;
    if (!held && !press) {
        switch_end(w, true);
        return true;
    }
    if (!s->shown) {
        if (press)
            switch_end(w, false);
        return false;
    }
    chrome_layout(w);
    int i = switch_hit(w, x, y);
    if (!press && fabsf(x - s->x) + fabsf(y - s->y) < 4)
        return true;
    s->x = s->y = -1e6f;
    if (i >= 0)
        choose(w, i);
    if (press)
        switch_end(w, i >= 0);
    return true;
}

/**
 * Go to a tab of the card, for assistive technology.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void switch_pick(Win* w, int i) {
    if (!w->sw.on || i < 0 || i >= w->sw.n)
        return;
    w->sw.sel = i;
    switch_end(w, true);
}

/**
 * Show the card when Control was held for long enough.
 * @param w (Win*)
 * @param now (f64)
 * @return (f64) when to look again
 */
f64 switch_due(Win* w, f64 now) {
    if (!w->sw.on || w->sw.shown)
        return INFINITY;
    if (now < w->sw.due)
        return w->sw.due + 1;
    show_card(w);
    return INFINITY;
}

/**
 * Draw one tab of the card.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int)
 * @return (void)
 */
static void paint_cell(Win* w, Canvas* c, const Theme* t, int i) {
    Rect r   = switch_rect(w, i);
    bool on  = i == w->sw.sel;
    Tab* tab = w->tabs.p[tab_at(w, i)];
    Rect f   = {r.x + 8, r.y + 8, r.w - 16, r.h - 8 - CELL_TEXT};
    if (on) {
        ui_rrect(c, r, 12, chosen_color(t, true));
        ui_border(c, r, 12, 2, t->accent);
    }
    f32 y = f.y + f.h, tx = f.x + 23, end = f.x + f.w;
    paint_view(c, t, tab, f, 1 / w->dpr);
    if (tab->split) {
        ui_icon(c, IC_SPLIT, end - 7, y + CELL_TEXT / 2, 13, on ? chosen_text(t, true) : t->dim);
        end -= 18;
    }
    paint_tab_icon(c, t, tab, f.x + 9, y + CELL_TEXT / 2, now_ms());
    ui_text(c, (Rect){tx, y, end - tx, CELL_TEXT}, tab_name(tab), on ? T_TAB_ON : T_TAB,
            on ? chosen_text(t, true) : t->rest, TX_FADE);
}

/**
 * Draw the card.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void switch_paint(Win* w, Canvas* c, const Theme* t) {
    paint_card(c, t, w->sw.card, 18, 1 / w->dpr);
    for (int i = 0; i < w->sw.n; i++)
        if (tab_at(w, i) >= 0)
            paint_cell(w, c, t, i);
}

/**
 * Return the tab whose row of the sidebar the pointer is on, or NULL.
 * @param w (const Win*)
 * @return (Tab*)
 */
static Tab* hovered(const Win* w) {
    size_t i = (size_t)w->hover.i;
    bool row = w->hover.kind == H_TAB || w->hover.kind == H_TAB_CLOSE;
    return row && app.prof.set.sidebar && i < w->tabs.n ? w->tabs.p[i] : NULL;
}

/**
 * Tell for how long the pointer has to rest where it is before a preview comes.
 * @param w (const Win*)
 * @return (f64) ms; negative when there is none to show
 */
f64 preview_wait(const Win* w) {
    if (w->hover.kind != H_TAB || !hovered(w))
        return -1;
    return now_ms() - w->sw.preview_t < PREVIEW_AGAIN ? 0 : PREVIEW_MS;
}

/**
 * Note that the pointer has moved to something else; a preview stays when that is another row.
 * @param w (Win*) with the new hover
 * @return (bool) true when it stays
 */
bool preview_follow(Win* w) {
    if (!w->tip_on || !w->sw.preview)
        return false;
    w->sw.preview_t = now_ms();
    return hovered(w) != NULL;
}

/**
 * Return the picture that a preview shows: none for a tab that is on screen anyway.
 * @param t (const Tab*)
 * @return (const Surface*)
 */
static const Surface* preview_face(const Tab* t) {
    return win_layer(t) == L__N ? thumb_of(t) : NULL;
}

/**
 * Put the preview beside the row that the pointer is on.
 * @param w (Win*)
 * @return (Rect) empty when there is none
 */
static Rect layout_preview(Win* w) {
    Tab* t   = w->tip_on && w->sw.preview ? hovered(w) : NULL;
    Rect row = t ? chrome_rect(w, (HitId){H_TAB, w->hover.i}) : (Rect){0};
    if (rect_empty(row))
        return (Rect){0};
    Str lines[LINES];
    f32 inner = PREVIEW_W - 24;
    f32 h     = 12 + LINE * (f32)ui_wrap(tab_name(t), T_TAB_ON, inner, LINES, lines) + 22 + 6;
    if (preview_face(t))
        h += roundf((PREVIEW_W - 12) * THUMB_H / THUMB_W);
    f32 y = CLAMP(row.y - 2, 6, MAX(6, w->h - h - 8));
    return (Rect){w->g.side.x + w->g.side.w + 4, y, PREVIEW_W, h};
}

/**
 * Lay out the card with the tabs used last and the preview.
 * @param w (Win*)
 * @return (void)
 */
void switch_layout(Win* w) {
    if (w->sw.on)
        layout_switcher(w);
    if (!w->tip_on)
        w->sw.preview = false;
    if (w->sw.preview)
        w->g.tip = layout_preview(w);
}

/**
 * Draw the preview: picture, title, host, and whether the tab is asleep.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void preview_paint(Win* w, Canvas* c, const Theme* t) {
    Tab* tab = hovered(w);
    Rect r   = w->g.tip;
    if (!tab || rect_empty(r))
        return;
    paint_card(c, t, r, 11, 1 / w->dpr);
    f32 y = r.y + 6, x = r.x + 12, inner = r.w - 24;
    if (preview_face(tab)) {
        Rect f = {r.x + 6, y, r.w - 12, roundf((r.w - 12) * THUMB_H / THUMB_W)};
        paint_view(c, t, tab, f, 1 / w->dpr);
        y += f.h;
    }
    Str lines[LINES], url = str_c(tab->url), host = url_host_of(url);
    if (str_starts(host, S("www.")))
        host = str_sub(host, 4, host.n);
    int n = ui_wrap(tab_name(tab), T_TAB_ON, inner, LINES, lines);
    y += 5;
    for (int i = 0; i < n; i++, y += LINE)
        ui_text(c, (Rect){x, y, inner, LINE}, lines[i], T_TAB_ON, t->text, TX_FADE);
    f32 state = 0;
    Str how   = !tab_awake(tab)           ? S("Asleep")
                : tab->away == AWAY_SHOWN ? S("In another window")
                                          : S("");
    if (how.n)
        state = 10 + ui_text(c, (Rect){x, y, inner, 21}, how, T_SMALL, t->dim, TX_RIGHT);
    ui_text(c, (Rect){x, y, inner - state, 21}, host.n ? host : url, T_SMALL, t->dim, TX_FADE);
}
