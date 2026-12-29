#include "dev_far.h"
#include "kit.h"
#include "mirror.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void hide(DevCall* c);

static struct {
    int tab, session;
    int node;
    bool pick;
    bool shown;
    DevBox at;
    Rect tag;
    char* name;
    DevBox far;
    char* label;
    Point asked;
    f32 zoom;
    bool stops;
    VEC(DevMark) all, was;
} lit;

static const TextStyle T_TAG = {12, 500, false}, T_MARK = {10, 600, false};

/**
 * Return the tab with the element that is pointed out while a window shows it.
 * @param w (const Win*)
 * @return (Tab*) or NULL
 */
static Tab* lit_tab(const Win* w) {
    Tab* t = lit.tab ? win_tab((Win*)w) : NULL;
    return t && t->id == lit.tab && t->page ? t : NULL;
}

/**
 * Tell whether the pointer chooses an element of the page.
 * @param w (const Win*)
 * @return (bool)
 */
bool dev_overlay_covers(const Win* w) { return lit.pick && lit_tab(w); }

/**
 * Return a rectangle of the page in the window.
 * @param r (Rect) CSS pixels of its view
 * @param z (f32) the zoom of the page
 * @param at (Rect) where the page is
 * @return (Rect)
 */
static Rect in_window(Rect r, f32 z, Rect at) {
    return (Rect){at.x + r.x * z, at.y + r.y * z, r.w * z, r.h * z};
}

/**
 * Place the name of the element and its size next to it.
 * @param label (Str)
 * @param b (const DevBox*) in the page
 * @param at (Rect) of the page in the window
 * @return (void)
 */
static void place_tag(Str label, const DevBox* b, Rect at) {
    Buf s = {0};
    buf_puts(&s, label);
    s.n = MIN(s.n, 80);
    buf_printf(&s, "   %d × %d", (int)lroundf(b->border.w), (int)lroundf(b->border.h));
    set_z(&lit.name, buf_str(&s));
    const f32 wide = MIN(ui_text_w(buf_str(&s), T_TAG) + 16, at.w), high = 24;
    const Rect e = lit.at.margin;
    f32 y        = e.y - high - 4;
    if (y < at.y)
        y = e.y + e.h + 4;
    y       = CLAMP(y, at.y, MAX(at.y, at.y + at.h - high));
    lit.tag = (Rect){CLAMP(e.x, at.x, MAX(at.x, at.x + at.w - wide)), y, wide, high};
    buf_free(&s);
}

/**
 * Find what else is drawn over a page that is here.
 * @param t (const Tab*)
 * @param n (Node*) the element that is pointed out, or NULL
 * @return (void)
 */
static void find_marks(const Tab* t, Node* n) {
    lit.all.n = 0;
    if (!n && !lit.stops)
        return;
    DevMark* m    = xcalloc(MARKS_MAX, sizeof *m);
    const int got = dev_marks(t, n, lit.stops, m, MARKS_MAX);
    for (int i = 0; i < got; i++)
        vec_push(&lit.all, m[i]);
    free(m);
}

/**
 * Point out what the pointer is on.
 * @param w (const Win*)
 * @param t (Tab*)
 * @param z (f32) how large a CSS pixel is in the window
 * @return (void)
 */
static void follow_pointer(const Win* w, Tab* t, f32 z) {
    const Point to = {(mirror_in(w->g.page, w->mx) - w->g.page.x) / z, (w->my - w->g.page.y) / z};
    if (!page_is_far(t->page)) {
        Node* n = dev_node_at(t, to.x, to.y);
        while (n && !is_el(n))
            n = flat_parent(n);
        lit.node = n ? dev_node_id(n) : 0;
    } else if (to.x != lit.asked.x || to.y != lit.asked.y) {
        lit.asked = to;
        dev_far_pick(t, &to);
    }
}

/**
 * Note what else is drawn over the page, and tell whether that has changed.
 * @param z (f32)
 * @return (bool)
 */
static bool marks_moved(f32 z) {
    const size_t bytes = lit.all.n * sizeof *lit.all.p;
    if (lit.all.n == lit.was.n && lit.zoom == z && (!bytes || !memcmp(lit.all.p, lit.was.p, bytes)))
        return false;
    lit.zoom  = z;
    lit.was.n = 0;
    for (size_t i = 0; i < lit.all.n; i++)
        vec_push(&lit.was, lit.all.p[i]);
    return true;
}

/**
 * Find where the element is now, once for every frame, or which one the pointer is on.
 * @param w (Win*)
 * @return (void)
 */
void dev_overlay_frame(Win* w) {
    Tab* t = app.in_page ? NULL : lit_tab(w);
    if (!t)
        return;
    const Rect at  = w->g.page;
    const f32 z    = page_zoom(t->page) * dev_scale(t);
    const bool far = page_is_far(t->page);
    if (lit.pick && w->hover.kind == H_PAGE && z > 0)
        follow_pointer(w, t, z);
    Node* n           = lit.node && !far ? dev_node(lit.node) : NULL;
    const DevBox was  = lit.at;
    const bool before = lit.shown;
    DevBox b          = lit.far;
    lit.shown         = z > 0 && (far ? lit.node != 0 : n && dev_box(t, n, &b));
    if (lit.shown) {
        Buf name = {0};
        lit.at   = (DevBox){in_window(b.content, z, at), in_window(b.padding, z, at),
                            in_window(b.border, z, at), in_window(b.margin, z, at)};
        place_tag(far ? str_c(lit.label) : dev_node_label(n, &name), &b, at);
        buf_free(&name);
    }
    if (!far)
        find_marks(t, n);
    if (marks_moved(z) || before != lit.shown || memcmp(&was, &lit.at, sizeof was))
        w->dirty |= DIRTY(L_LIT);
}

/**
 * Take what a renderer says about the element that is pointed out in its page.
 * @param t (const Tab*)
 * @param l (const DevLit*)
 * @return (void)
 */
void dev_overlay_told(const Tab* t, const DevLit* l) {
    if (lit.tab != t->id || !t->win)
        return;
    lit.node = l->node;
    lit.far  = l->at;
    set_z(&lit.label, str_cut(l->label, 200));
    lit.all.n = 0;
    for (u32 i = 0; i < l->nmarks; i++)
        if (isfinite(l->marks[i].r.x + l->marks[i].r.y + l->marks[i].r.w + l->marks[i].r.h))
            vec_push(&lit.all, l->marks[i]);
    win_dirty(t->win, DIRTY(L_LIT));
}

/**
 * Return the part of the window that is drawn on.
 * @param w (const Win*)
 * @return (Rect) empty when nothing is pointed out
 */
Rect dev_overlay_rect(const Win* w) {
    if (!lit_tab(w) || (!lit.shown && !lit.all.n))
        return (Rect){0};
    if (lit.all.n)
        return w->g.page;
    Rect r = rect_intersect(lit.at.margin, w->g.page);
    return grow(rect_empty(r) ? lit.tag : rect_union(r, lit.tag), 2);
}

/**
 * Fill what lies between two rectangles.
 * @param c (Canvas*)
 * @param o (Rect) the outer one
 * @param i (Rect)
 * @param col (Color)
 * @return (void)
 */
static void fill_band(Canvas* c, Rect o, Rect i, Color col) {
    const Paint p = paint_color(col);
    const f32 top = CLAMP(i.y, o.y, o.y + o.h), low = CLAMP(i.y + i.h, top, o.y + o.h),
              left = CLAMP(i.x, o.x, o.x + o.w), right = CLAMP(i.x + i.w, left, o.x + o.w);
    const Rect four[] = {{o.x, o.y, o.w, top - o.y},
                         {o.x, low, o.w, o.y + o.h - low},
                         {o.x, top, left - o.x, low - top},
                         {right, top, o.x + o.w - right, low - top}};
    for (size_t k = 0; k < ARRAY_LEN(four); k++)
        if (!rect_empty(four[k]))
            canvas_fill_rect(c, four[k], &p);
}

/**
 * Write the width of a margin, a border or a padding into it.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param o (Rect) the outer edge, in the window
 * @param i (Rect) the inner one
 * @return (void)
 */
static void paint_widths(Canvas* c, const Theme* t, Rect o, Rect i) {
    const f32 wide[] = {i.y - o.y, o.x + o.w - i.x - i.w, o.y + o.h - i.y - i.h, i.x - o.x};
    const Point mid  = {i.x + i.w / 2, i.y + i.h / 2};
    const Point at[] = {{mid.x, o.y + wide[0] / 2},
                        {i.x + i.w + wide[1] / 2, mid.y},
                        {mid.x, i.y + i.h + wide[2] / 2},
                        {o.x + wide[3] / 2, mid.y}};
    for (int k = 0; k < 4; k++) {
        char z[24];
        const f32 px = wide[k] / MAX(lit.zoom, .01f);
        if (wide[k] < 9)
            continue;
        snprintf(z, sizeof z, "%.4g", (f64)(roundf(px * 10) / 10));
        const f32 w  = ui_text_w(str_c(z), T_MARK) + 6;
        const Rect r = {at[k].x - w / 2, at[k].y - 6, w, 12};
        ui_rrect(c, r, 3, col_a(t->card, .85f));
        ui_text(c, r, str_c(z), T_MARK, t->text, TX_CENTER);
    }
}

/**
 * Draw the outline of a rectangle.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param col (Color)
 * @return (void)
 */
static void outline(Canvas* c, Rect r, Color col) {
    const Paint p     = paint_color(col);
    const Rect four[] = {{r.x, r.y, r.w, 1},
                         {r.x, r.y + r.h - 1, r.w, 1},
                         {r.x, r.y, 1, r.h},
                         {r.x + r.w - 1, r.y, 1, r.h}};
    for (int i = 0; i < 4; i++)
        canvas_fill_rect(c, four[i], &p);
}

/**
 * Draw the tracks of a grid, what is in a flexible box, and the stops of the Tab key.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_marks(Win* w, Canvas* c, const Theme* t) {
    const Color lines = col_hex(0x9b59d0);
    Point last        = {0};
    for (size_t i = 0; i < lit.all.n; i++) {
        const DevMark* m = &lit.all.p[i];
        const Rect r     = in_window(m->r, lit.zoom, w->g.page);
        char z[16];
        snprintf(z, sizeof z, "%d", m->n);
        const Paint gap = paint_color(col_a(lines, .22f));
        if (m->kind == MARK_GAP)
            canvas_fill_rect(c, r, &gap);
        else if (m->kind != MARK_STOP)
            outline(c, r, col_a(lines, .8f));
        const f32 wide = MAX(16, ui_text_w(str_c(z), T_MARK) + 8);
        if (m->kind == MARK_TRACK && r.w >= wide && r.h >= 14) {
            const Rect tag = {r.x + 1, r.y + 1, wide, 14};
            ui_rrect(c, tag, 3, lines);
            ui_text(c, tag, str_c(z), T_MARK, col_hex(0xffffff), TX_CENTER);
        }
        if (m->kind != MARK_STOP)
            continue;
        const Point at = {r.x, r.y};
        if (m->n > 1) {
            Path line     = {0};
            const Paint p = paint_color(col_a(t->accent, .6f));
            path_move(&line, last.x, last.y);
            path_line(&line, at.x, at.y);
            const Stroke s = {.width = 1.5f};
            canvas_stroke_path(c, &line, &s, &p);
            path_free(&line);
        }
        last = at;
    }
    for (size_t i = 0; i < lit.all.n; i++) {
        const DevMark* m = &lit.all.p[i];
        char z[16];
        if (m->kind != MARK_STOP)
            continue;
        snprintf(z, sizeof z, "%d", m->n);
        const Rect r   = in_window(m->r, lit.zoom, w->g.page);
        const f32 wide = MAX(18, ui_text_w(str_c(z), T_MARK) + 10);
        const Rect tag = {r.x - 9, r.y - 9, wide, 18};
        ui_rrect(c, tag, 9, t->accent);
        ui_text(c, tag, str_c(z), T_MARK, t->on_accent, TX_CENTER);
    }
}

/**
 * Draw the element that is pointed out: its contents, padding, border and margin, and its name.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void dev_overlay_paint(Win* w, Canvas* c, const Theme* t) {
    if (!lit_tab(w) || (!lit.shown && !lit.all.n))
        return;
    const Paint in_ = paint_color(col_a(t->accent, .30f));
    canvas_save(c);
    mirror_upright(c, w->g.page);
    canvas_save(c);
    canvas_clip_rect(c, w->g.page);
    if (lit.shown) {
        if (!rect_empty(lit.at.content))
            canvas_fill_rect(c, lit.at.content, &in_);
        fill_band(c, lit.at.padding, lit.at.content, col_a(t->ok, .30f));
        fill_band(c, lit.at.border, lit.at.padding, col_a(t->accent, .55f));
        fill_band(c, lit.at.margin, lit.at.border, col_a(col_hex(0xe08a2e), .30f));
    }
    paint_marks(w, c, t);
    if (lit.shown) {
        paint_widths(c, t, lit.at.padding, lit.at.content);
        paint_widths(c, t, lit.at.border, lit.at.padding);
        paint_widths(c, t, lit.at.margin, lit.at.border);
    }
    canvas_restore(c);
    if (!lit.shown) {
        canvas_restore(c);
        return;
    }
    ui_rrect(c, lit.tag, 6, t->card);
    ui_border(c, lit.tag, 6, 1 / w->dpr, t->card_edge);
    ui_text(c, (Rect){lit.tag.x + 8, lit.tag.y, lit.tag.w - 16, lit.tag.h}, str_c(lit.name), T_TAG,
            t->text, TX_FADE);
    canvas_restore(c);
}

/**
 * Point nothing out any more.
 * @return (void)
 */
static void lit_off(void) {
    Tab* t   = lit.tab ? dev_tab(lit.tab) : NULL;
    lit.node = 0;
    lit.pick = lit.shown = false;
    lit.tab              = 0;
    lit.asked            = (Point){-1, -1};
    if (t && page_is_far(t->page)) {
        dev_far_pick(t, NULL);
        if (lit.stops)
            dev_far_stops(t, false);
    }
    lit.stops = false;
    vec_free(&lit.all);
    vec_free(&lit.was);
    set_z(&lit.name, S(""));
    if (t) {
        plat_cursor(t->win, CUR_DEFAULT);
        win_dirty(t->win, DIRTY_UI);
    }
}

/**
 * A session ends: what it points out goes with it.
 * @param s (DevSession*)
 * @return (void)
 */
void dev_overlay_leave(DevSession* s) {
    if (lit.tab && lit.session == s->serial)
        lit_off();
}

/**
 * Return the session that has an element pointed out.
 * @return (DevSession*) or NULL
 */
static DevSession* owner(void) {
    EACH_SESSION(s)
    if (s->serial == lit.session)
        return s;
    return NULL;
}

/**
 * Take a press on the page while an element is chosen: that is the one.
 * @param w (Win*)
 * @param button (int)
 * @return (bool) false when none is chosen
 */
bool dev_overlay_press(Win* w, int button) {
    DevSession* s = owner();
    if (!dev_overlay_covers(w) || !s)
        return false;
    dev_overlay_frame(w);
    const int node = lit.node;
    lit_off();
    if (button == 0 && node) {
        Buf b = {0};
        dev_put(&b, "{'backendNodeId':%d}", node);
        dev_emit_to(s, "Overlay.inspectNodeRequested", buf_str(&b));
        buf_free(&b);
    } else
        dev_emit_to(s, "Overlay.inspectModeCanceled", S("{}"));
    return true;
}

/**
 * End choosing with Escape.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) whether the key was for this
 */
bool dev_overlay_key(Win* w, const KeyInfo* k, bool dn) {
    return dn && str_eq(k->key, S("Escape")) && dev_overlay_press(w, 2);
}

/**
 * Let a session point something out in place of whoever did before.
 * @param c (DevCall*)
 * @return (void)
 */
static void take_over(DevCall* c) {
    if (lit.tab && (lit.tab != c->t->id || lit.session != c->s->serial))
        lit_off();
    lit.tab     = c->t->id;
    lit.session = c->s->serial;
    win_dirty(c->t->win, DIRTY(L_LIT));
}

/**
 * Overlay.highlightNode and hideHighlight of a page in a renderer, which will say what there is.
 * @param c (DevCall*)
 * @param on (bool)
 * @return (void)
 */
void dev_overlay_take(DevCall* c, bool on) {
    if (on)
        take_over(c);
    else
        hide(c);
}

/**
 * Overlay.highlightNode.
 * @param c (DevCall*)
 * @return (void)
 */
static void highlight(DevCall* c) {
    Node* n = dev_node_of(c);
    while (n && !is_el(n))
        n = flat_parent(n);
    if (!n)
        return;
    take_over(c);
    lit.node = dev_node_id(n);
}

/**
 * Overlay.hideHighlight.
 * @param c (DevCall*)
 * @return (void)
 */
static void hide(DevCall* c) {
    if (lit.session != c->s->serial || lit.pick)
        return;
    if (!lit.stops)
        lit_off();
    else if (!page_is_far(c->t->page))
        lit.node = 0;
    win_dirty(c->t->win, DIRTY(L_LIT));
}

/**
 * Overlay.setShowTabOrder, which is ours: show the stops of the Tab key with their numbers.
 * @param c (DevCall*)
 * @return (void)
 */
static void show_stops(DevCall* c) {
    const bool on = json_true(c->p, "show"), far = page_is_far(c->t->page);
    if (!on && !(lit.stops && lit.session == c->s->serial))
        return;
    if (on)
        take_over(c);
    lit.stops = on;
    if (far)
        dev_far_stops(c->t, on);
    else if (!on && !lit.node)
        lit_off();
    win_dirty(c->t->win, DIRTY(L_LIT));
}

/**
 * Overlay.setInspectMode: the pointer chooses, or does not any more.
 * @param c (DevCall*)
 * @return (void)
 */
static void set_mode(DevCall* c) {
    Str mode = json_text(c->p, "mode");
    if (str_eq(mode, S("searchForNode")) || str_eq(mode, S("searchForUAShadowDOM"))) {
        take_over(c);
        lit.pick = true;
        if (c->t->win->hover.kind == H_PAGE)
            plat_cursor(c->t->win, CUR_CROSSHAIR);
    } else if (str_eq(mode, S("none")))
        dev_overlay_leave(c->s);
    else
        dev_fail(c, "Only elements can be chosen");
}

/**
 * Do nothing, for what is so already.
 * @param c (DevCall*)
 * @return (void)
 */
static void nothing(DevCall* c) { UNUSED(c); }

const DevMethod dev_overlay_methods[] = {{"Overlay.enable", nothing},
                                         {"Overlay.disable", hide},
                                         {"Overlay.highlightNode", highlight},
                                         {"Overlay.hideHighlight", hide},
                                         {"Overlay.setInspectMode", set_mode},
                                         {"Overlay.setShowTabOrder", show_stops},
                                         {0}};
