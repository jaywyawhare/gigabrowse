#include "inspect.h"
#include "access.h"
#include "kit.h"
#include "words.h"
#include "mirror.h"

#define LIGHTS_W 84.f

enum { SIDE_LEAST = 300 };

static const InspectPanel* const panels[INSPECT__N] = {
    [INSPECT_ELEMENTS] = &inspect_elements, [INSPECT_CONSOLE] = &inspect_console,
    [INSPECT_SOURCES] = &inspect_sources,   [INSPECT_NETWORK] = &inspect_network,
    [INSPECT_DEVICE] = &inspect_device,     [INSPECT_SPEED] = &inspect_speed,
    [INSPECT_STORAGE] = &inspect_storage};

static bool g_beside;

/**
 * Return a panel.
 * @param pane (int) InspectPane
 * @return (const InspectPanel*) or NULL
 */
const InspectPanel* inspect_panel(int pane) {
    return pane >= 0 && pane < INSPECT__N ? panels[pane] : NULL;
}

/**
 * Tell whether the tools are at the right of the page: not where that leaves nothing of it.
 * @param w (const Win*)
 * @return (bool)
 */
bool inspect_beside(const Win* w) { return g_beside && w->w >= 640; }

/**
 * Lay out the buttons and the field of the bar.
 * @param v (Inspect*)
 * @return (void)
 */
static void layout_bar(Inspect* v) {
    const Rect b = v->bar;
    f32 x = b.x + (v->host ? LIGHTS_W : 8), right = b.x + b.w - 8;
    const f32 y              = b.y + 5;
    const InspectPanel* here = panels[v->pane];
    f32 wide[INSPECT__N], all = 0;
    for (int i = 0; i < INSPECT__N; i++) {
        wide[i] = panels[i] ? ui_text_w(str_c(panels[i]->name), T_PANE) + 20 : -2;
        all += wide[i] + 2;
    }
    v->ctl[IN_PICK] = (Rect){x, y, 28, 26};
    x += 34;
    v->ctl[IN_CLOSE] = (Rect){right - 28, y, 28, 26};
    v->ctl[IN_PLACE] = (Rect){right - 58, y, 28, 26};
    right -= 64;
    const bool fits = all <= right - x;
    const f32 room = right - x - (fits ? 0 : 32), own = wide[v->pane] + 2;
    f32 used  = 0;
    bool full = false;
    for (int i = 0; i < INSPECT__N; i++) {
        const bool on = i == v->pane;
        full |= !on && used + wide[i] + 2 + (i < v->pane ? own : 0) > room;
        if (!panels[i] || (full && !on))
            continue;
        v->ctl[IN_PANE + i] = (Rect){x + used, y, wide[i], 26};
        used += wide[i] + 2;
    }
    x += used;
    if (!fits) {
        v->ctl[IN_MORE] = (Rect){x, y, 28, 26};
        x += 30;
    }
    if (here->clear) {
        const f32 clear = ui_text_w(S("Clear"), T_PANE) + 20;
        if (right - clear > x) {
            v->ctl[IN_CLEAR] = (Rect){right - clear, y, clear, 26};
            right -= clear + 6;
        }
    }
    const f32 left = MIN(right - x - 12, 200);
    if (here->find && left >= 90)
        v->ctl[IN_FILTER] = (Rect){right - left, y, left, 26};
    else if (here->find && v->field == IF_FILTER) {
        const f32 from = v->ctl[IN_PICK].x + 34;
        for (int i = IN_PANE; i <= IN_CLEAR; i++)
            v->ctl[i] = (Rect){0};
        v->ctl[IN_FILTER] = (Rect){from, y, v->ctl[IN_PLACE].x - from - 6, 26};
    }
}

/**
 * Lay out the buttons of the panel that are above one of its sides, on as many lines as it takes.
 * @param v (Inspect*)
 * @param left (bool) which side
 * @param r (Rect*) the side; gets what is left
 * @return (void)
 */
static void layout_tools(Inspect* v, bool left, Rect* r) {
    f32 x = r->x + 8, y = r->y + 4;
    bool any = false;
    for (int i = 0; i < v->ntools; i++) {
        if (v->tools[i].left != left)
            continue;
        const f32 wide = ui_text_w(str_c(v->tools[i].name), T_PANE) + 16;
        if (any && x + wide > r->x + r->w - 4) {
            x = r->x + 8;
            y += 26;
        }
        v->ctl[IN_TOOL + i] = (Rect){x, y, wide, 24};
        x += wide + 2;
        any = true;
    }
    const f32 high = any ? y + 28 - r->y : 0;
    r->y += high;
    r->h = MAX(0, r->h - high);
}

/**
 * Take the place of the tools from what pages can use.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param g (Geom*)
 * @return (void)
 */
static void tools_place(Win* w, Inspect* v, Geom* g) {
    const f32 gap = win_side(w) ? PAGE_GAP : 0;
    if (v->host) {
        v->box      = (Rect){0, 0, w->w, w->h};
        g->chrome_h = 0;
    } else if (inspect_beside(w)) {
        const f32 most = MAX(SIDE_LEAST, g->area.w - 200),
                  wide = roundf(CLAMP(v->share_w * w->w, SIDE_LEAST, most));
        v->box         = (Rect){g->area.x + g->area.w - wide, g->area.y, wide, g->area.h};
        g->area.w -= wide + gap;
        v->ctl[IN_EDGE] = (Rect){v->box.x - 3, v->box.y, 7, v->box.h};
    } else {
        const f32 h = roundf(CLAMP(v->share * w->h, 120, g->area.h - 80));
        v->box      = (Rect){g->area.x, g->area.y + g->area.h - h, g->area.w, h};
        g->area.h -= h + gap;
        v->ctl[IN_EDGE] = (Rect){v->box.x, v->box.y - 3, v->box.w, 7};
    }
}

/**
 * Take the place of the tools from what pages can use, and lay out their parts.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
void inspect_layout(Win* w, Geom* g) {
    Inspect* v = inspect_of(w);
    if (!v)
        return;
    v->box = v->bar = v->code = v->sides = v->left.r = v->right.r = (Rect){0};
    memset(v->ctl, 0, sizeof v->ctl);
    if (w->bare.on || g->area.h < 200)
        return;
    const InspectPanel* here = panels[v->pane];
    tools_place(w, v, g);
    v->bar          = (Rect){v->box.x, v->box.y, v->box.w, BAR};
    v->ctl[IN_BODY] = v->box;
    v->ntools       = here->tools ? MIN(here->tools(v, v->tools), ITOOLS_MAX) : 0;
    layout_bar(v);
    Rect r = {v->box.x, v->box.y + BAR, v->box.w, v->box.h - BAR};
    if (here->line) {
        v->ctl[IN_LINE] = (Rect){r.x, r.y + r.h - 32, r.w, 32};
        r.h -= 32;
    }
    v->sides = r;
    if (here->place)
        here->place(v, r);
    else if (inspect_tall(v)) {
        const f32 high = roundf(r.h * .5f);
        v->left.r      = (Rect){r.x, r.y, r.w, high};
        v->right.r     = (Rect){r.x, r.y + high, r.w, r.h - high};
    } else {
        const f32 left = roundf(r.w * .58f);
        v->left.r      = (Rect){r.x, r.y, left, r.h};
        v->right.r     = (Rect){r.x + left, r.y, r.w - left, r.h};
    }
    v->right_top = v->right.r.y;
    layout_tools(v, true, &v->left.r);
    if (here->heads > 0 && rect_empty(v->right.r)) {
        v->left.r.y += here->heads;
        v->left.r.h = MAX(0, v->left.r.h - here->heads);
    }
    layout_tools(v, false, &v->right.r);
    if (v->editing && *v->editing) {
        const Rect o    = v->edit_left || rect_empty(v->right.r) ? v->left.r : v->right.r;
        v->ctl[IN_EDIT] = (Rect){o.x + 8, o.y + o.h - 34, o.w - 16, 28};
    }
    ipick_layout(v);
}

/**
 * Tell whether the tools have their sides one above the other, as they are narrow.
 * @param v (const Inspect*)
 * @return (bool)
 */
bool inspect_tall(const Inspect* v) { return v->box.w < 520 && v->box.h > 360; }

/**
 * Give a page that is shown as another device does its place in what is left for pages.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
void inspect_fit(Win* w, Geom* g) {
    if (dev.on && w->tabs.n && !w->bare.on)
        dev_fit(win_base(w), &g->area);
}

/**
 * Return the place of a control in the window.
 * @param w (const Win*)
 * @param i (int) IControl
 * @return (Rect) empty when it is not there
 */
Rect inspect_rect(const Win* w, int i) {
    const Inspect* v = inspect_of(w);
    if (!v || w->bare.on || i < 0 || i >= IN__N)
        return (Rect){0};
    return i == IN_EDGE || i == IN_BODY || rect_empty(v->ctl[i])
               ? v->ctl[i]
               : mirror_rect_in(v->box, v->ctl[i]);
}

/**
 * Turn a place across the window into one in the tools, which read from left to right.
 * @param w (const Win*)
 * @param x (f32)
 * @return (f32)
 */
f32 inspect_x(const Win* w, f32 x) {
    const Inspect* v = inspect_of(w);
    return v ? mirror_in(v->box, x) : x;
}

/**
 * Return what is at a point: a control, or IN_BODY for all else in the panel.
 * @param w (const Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (int) -1: the panel is not there
 */
int inspect_hit(const Win* w, f32 x, f32 y) {
    const Inspect* v = inspect_of(w);
    if (!v || w->bare.on)
        return -1;
    if (mirrored() && in(v->ctl[IN_EDGE], x, y))
        return IN_EDGE;
    x = mirror_in(v->box, x);
    for (int i = IN__N - 1; i > 0; i--)
        if ((i != IN_EDGE || !mirrored()) && in(v->ctl[i], x, y))
            return i;
    return in(v->box, x, y) ? IN_BODY : -1;
}

/**
 * Append what a control is called.
 * @param w (const Win*)
 * @param i (int)
 * @param b (Buf*)
 * @return (void)
 */
void inspect_name(const Win* w, int i, Buf* b) {
    static const char* const names[IN__N] = {[IN_PICK]   = "Choose an element of the page",
                                             [IN_MORE]   = "More",
                                             [IN_CLEAR]  = "Clear",
                                             [IN_FILTER] = "Filter",
                                             [IN_LINE]   = "Type a line of JavaScript",
                                             [IN_EDIT]   = "Edit",
                                             [IN_COLOR]  = "Color",
                                             [IN_CLOSE]  = "Close the developer tools"};

    const Inspect* v = inspect_of(w);
    if (!v || i < 0 || i >= IN__N)
        return;
    const char* name = names[i];
    if (i >= IN_PANE && i < IN_PANE + INSPECT__N)
        name = panels[i - IN_PANE] ? panels[i - IN_PANE]->name : NULL;
    else if (i >= IN_TOOL && i < IN_TOOL + v->ntools)
        name = v->tools[i - IN_TOOL].hint ? v->tools[i - IN_TOOL].hint : v->tools[i - IN_TOOL].name;
    else if (i == IN_PLACE)
        name = "Where the tools are";
    if (name)
        buf_puts(b, tr_text(str_c(name)));
}

/**
 * Keep a list within its ends, or at its end if it is to stay there.
 * @param l (IList*)
 * @return (void)
 */
static void settle(IList* l) {
    const f32 most = MAX(0, (f32)l->rows.n * LIST_ROW + 8 - l->r.h);
    if (l->ended)
        l->scroll = most;
    l->scroll = CLAMP(l->scroll, 0, most);
}

/**
 * Scroll a list so that a row can be seen.
 * @param l (IList*)
 * @param i (int)
 * @return (void)
 */
static void show_row(IList* l, int i) {
    const f32 y = (f32)i * LIST_ROW;
    if (y < l->scroll)
        l->scroll = y;
    if (y + LIST_ROW * 2 > l->scroll + l->r.h)
        l->scroll = y + LIST_ROW * 2 - l->r.h;
}

/**
 * Make the lines anew.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_rows_anew(Win* w, Inspect* v) {
    inspect_rows(v);
    if (v->left.sel <= -3) {
        v->left.sel = -3 - v->left.sel;
        show_row(&v->left, v->left.sel);
    }
    w->dirty |= DIRTY(L_INSPECT);
}

/**
 * Before a frame: ask for what is wanted now and make the lines anew if something has changed.
 * @param w (Win*)
 * @return (void)
 */
void inspect_frame(Win* w) {
    Inspect* v = inspect_of(w);
    if (!v) {
        if (w->focus == FOCUS_INSPECT && !app.in_page)
            win_focus(w, FOCUS_PAGE);
        return;
    }
    inspect_look(v);
    if (inspect_of(w) != v)
        return;
    if (v->stale) {
        chrome_layout(w);
        inspect_rows_anew(w, v);
    }
    if (!app.in_page)
        inspect_wanted_used(v);
    settle(&v->left);
    settle(&v->right);
}

/**
 * Return the field that has the keyboard.
 * @param w (Win*)
 * @return (TextField*) or NULL
 */
TextField* inspect_field(Win* w) {
    Inspect* v = w->focus == FOCUS_INSPECT ? inspect_of(w) : NULL;
    return !v                      ? NULL
           : v->field == IF_FILTER ? &v->filter
           : v->field == IF_LINE   ? &v->line
           : v->field == IF_EDIT   ? &v->edit
                                   : NULL;
}

/**
 * Return where the text of the field with the keyboard is.
 * @param w (const Win*)
 * @return (Rect)
 */
Rect inspect_field_box(const Win* w) {
    const Inspect* v = inspect_of(w);
    if (!v)
        return (Rect){0};
    const Rect r  = v->ctl[v->field == IF_FILTER ? IN_FILTER
                           : v->field == IF_LINE ? IN_LINE
                                                 : IN_EDIT];
    const f32 in_ = v->field == IF_LINE ? 20 : 8;
    return (Rect){r.x + in_, r.y, r.w - in_ - 8, r.h};
}

/**
 * Tell whether the field in the bar finds things one after the other, and does not filter lists.
 * @param v (Inspect*)
 * @param go (bool) find the next one
 * @return (bool)
 */
static bool seeks(Inspect* v, bool go) {
    const InspectPanel* here = panels[v->pane];
    return here->seek && here->seek(v, go);
}

/**
 * The text of the field with the keyboard has changed.
 * @param w (Win*)
 * @return (void)
 */
void inspect_typed(Win* w) {
    Inspect* v = inspect_of(w);
    if (v && v->field == IF_FILTER && !seeks(v, false)) {
        v->stale       = true;
        v->left.scroll = v->right.scroll = 0;
    }
    win_dirty(w, DIRTY(L_INSPECT));
}

/**
 * Give the keyboard to a field, or to the lists.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param f (IField)
 * @return (void)
 */
void inspect_enter(Win* w, Inspect* v, IField f) {
    if (v->field == IF_EDIT && f != IF_EDIT)
        set_z(&v->editing, S(""));
    v->field = (u8)f;
    win_focus(w, FOCUS_INSPECT);
    chrome_layout(w);
}

/**
 * Return what has the keyboard when no field was asked for.
 * @param v (const Inspect*)
 * @return (IField)
 */
static IField at_rest(const Inspect* v) { return panels[v->pane]->line ? IF_LINE : IF_NONE; }

/**
 * Open the field for changes, at the lower end of one of the sides.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param what (const char*) Inspect.editing
 * @param text (Str)
 * @param left (bool)
 * @return (void)
 */
void inspect_edit_text(Win* w, Inspect* v, const char* what, Str text, bool left) {
    set_z(&v->editing, str_c(what));
    v->edit_left = left;
    field_set(&v->edit, text, false);
    inspect_enter(w, v, IF_EDIT);
}

/**
 * Do what a press on a line does.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param l (IList*)
 * @param i (int)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void press_row(Win* w, Inspect* v, IList* l, int i, IPart on, int clicks) {
    const IRow r = l->rows.p[i];
    if (r.kind == IR_VALUE) {
        inspect_open_value(v, r.at);
        l->ended = false;
    } else if (r.kind != IR_NOTE && r.kind != IR_HEAD && panels[v->pane]->row)
        panels[v->pane]->row(w, v, r, on, clicks);
}

/**
 * Return the line of a list that a point is on.
 * @param l (const IList*)
 * @param x (f32)
 * @param y (f32)
 * @return (int) -1: none
 */
static int row_at(const IList* l, f32 x, f32 y) {
    const int i = (int)floorf((y - l->r.y - 4 + l->scroll) / LIST_ROW);
    return in(l->r, x, y) && i >= 0 && i < (int)l->rows.n ? i : -1;
}

/**
 * Do what a press in the lists or the text does.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param x (f32)
 * @param y (f32)
 * @param clicks (int)
 * @return (void)
 */
static void press_body(Win* w, Inspect* v, f32 x, f32 y, int clicks) {
    inspect_enter(w, v, at_rest(v));
    if (inspect_of(w) != v)
        return;
    if (v->host && in(v->bar, x, y)) {
        plat_drag_window(w);
        return;
    }
    if (v->stale)
        inspect_frame(w);
    if (panels[v->pane]->press && panels[v->pane]->press(w, v, x, y, clicks))
        return;
    IList* const lists[] = {&v->left, &v->right};
    for (int k = 0; k < 2; k++) {
        IList* l    = lists[k];
        const int i = row_at(l, x, y);
        if (i < 0)
            continue;
        const IRow* r = &l->rows.p[i];
        const f32 at = x - l->r.x - r->indent, end = l->r.x + l->r.w - PAD;
        const Rect q = {l->r.x, l->r.y + 4 + (f32)i * LIST_ROW - l->scroll, l->r.w, LIST_ROW};
        v->side      = (u8)k;
        v->pressed   = (Point){x, y};
        press_row(w, v, l, i,
                  r->fold >= 0 && at < PAD + 8 && at > -4             ? ION_FOLD
                  : r->box >= 0 && at < PAD + 6                       ? ION_BOX
                  : in(inspect_color_at(r, q), x, y)                  ? ION_COLOR
                  : r->link && x > end - inspect_end_width(r, l->r.w) ? ION_END
                                                                      : ION_TEXT,
                  clicks);
        return;
    }
}

/**
 * Tell whether a control is a field.
 * @param i (int) IControl
 * @return (bool)
 */
bool inspect_typing(int i) { return i == IN_FILTER || i == IN_LINE || i == IN_EDIT; }

/**
 * Offer the panels that the bar has no room for.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void more_panels(Win* w, Inspect* v) {
    MenuItem items[INSPECT__N];
    int n        = 0;
    const Rect r = v->ctl[IN_MORE];
    for (int i = 0; i < INSPECT__N; i++)
        if (panels[i] && rect_empty(v->ctl[IN_PANE + i]))
            items[n++] = (MenuItem){.title = panels[i]->name, .id = i + 1};
    const int id = plat_menu(w, mirror_in(v->box, r.x), r.y + r.h + 2, items, n);
    if (id > 0 && inspect_of(w) == v)
        inspect_pane(v, id - 1);
}

/**
 * Tell whether the pointer chooses an element of the page now.
 * @param v (const Inspect*)
 * @return (bool)
 */
static bool picks(const Inspect* v) {
    const Win* w = inspect_page_win(v);
    return w && dev_overlay_covers(w);
}

/**
 * Offer the places for the tools: below the page, beside it, in a window of their own.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void choose_place(Win* w, Inspect* v) {
    enum { BELOW = 1, BESIDE, APART };

    const bool own     = v->host != 0;
    const Rect r       = v->ctl[IN_PLACE];
    const MenuItem l[] = {{.title = "Below the Page", .id = BELOW, .checked = !own && !g_beside},
                          {.title = "Beside the Page", .id = BESIDE, .checked = !own && g_beside},
                          {.title = "In a Window of Their Own", .id = APART, .checked = own}};
    const int id       = plat_menu(w, mirror_in(v->box, r.x), r.y + r.h + 2, l, ARRAY_LEN(l));
    if (!id || inspect_of(w) != v)
        return;
    if (id != APART)
        g_beside = id == BESIDE;
    v->stale = true;
    inspect_move_out(w, v, id == APART);
    if (inspect_of(w) == v)
        chrome_layout(w);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}

/**
 * Do what a press on a control does.
 * @param w (Win*)
 * @param i (int) IControl
 * @param x (f32)
 * @param y (f32)
 * @param clicks (int)
 * @return (void)
 */
void inspect_press(Win* w, int i, f32 x, f32 y, int clicks) {
    Inspect* v = inspect_of(w);
    if (!v)
        return;
    win_dirty(w, DIRTY(L_INSPECT));
    x = mirror_in(v->box, x);
    if (i == IN_COLOR) {
        ipick_drag(v, x, y, true);
        return;
    }
    ipick_close(v);
    if (i == IN_BODY)
        press_body(w, v, x, y, clicks);
    else if (i == IN_CLOSE)
        inspect_close(w);
    else if (i == IN_PICK)
        inspect_ask(v, "Overlay.setInspectMode", "{'mode':%z}",
                    picks(v) ? "none" : "searchForNode");
    else if (i == IN_MORE)
        more_panels(w, v);
    else if (i == IN_PLACE)
        choose_place(w, v);
    else if (i >= IN_PANE && i < IN_PANE + INSPECT__N) {
        inspect_pane(v, i - IN_PANE);
        win_focus(w, FOCUS_INSPECT);
    } else if (i >= IN_TOOL && i < IN_TOOL + v->ntools) {
        v->right.scroll = 0;
        v->stale        = true;
        panels[v->pane]->act(w, v, v->tools[i - IN_TOOL].id);
    } else if (i == IN_CLEAR && panels[v->pane]->clear)
        panels[v->pane]->clear(v);
    else if (inspect_typing(i))
        inspect_enter(w, v, i == IN_FILTER ? IF_FILTER : i == IN_LINE ? IF_LINE : IF_EDIT);
}

/**
 * Show the menu of what was pressed in the tools.
 * @param w (Win*)
 * @param i (int) IControl
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void inspect_menu(Win* w, int i, f32 x, f32 y) {
    Inspect* v = inspect_of(w);
    if (!v || i != IN_BODY || !panels[v->pane]->menu)
        return;
    x          = mirror_in(v->box, x);
    v->by_menu = true;
    press_body(w, v, x, y, 1);
    v->by_menu = false;
    if (inspect_of(w) == v)
        panels[v->pane]->menu(w, v, x, y);
}

/**
 * Tell the panel which of its lines the pointer is on.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void inspect_move(Win* w, f32 x, f32 y) {
    Inspect* v = inspect_of(w);
    if (!v)
        return;
    const bool here = w->hover.kind == H_INSPECT;
    x               = mirror_in(v->box, x);
    if (here)
        win_dirty(w, DIRTY(L_INSPECT));
    if (!panels[v->pane]->point || v->stale)
        return;
    const int a = here ? row_at(&v->left, x, y) : -1, b = here ? row_at(&v->right, x, y) : -1;
    panels[v->pane]->point(w, v, a >= 0 ? &v->left.rows.p[a] : b >= 0 ? &v->right.rows.p[b] : NULL);
}

/**
 * Move the edge of the tools that is next to the page to the pointer.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool) false when it is not dragged
 */
bool inspect_drag(Win* w, f32 x, f32 y) {
    Inspect* v = inspect_of(w);
    if (!v || w->press.kind != H_INSPECT || (w->press.i != IN_EDGE && w->press.i != IN_COLOR))
        return false;
    if (w->press.i == IN_COLOR) {
        ipick_drag(v, mirror_in(v->box, x), y, false);
        win_dirty(w, DIRTY(L_INSPECT));
        return true;
    }
    if (inspect_beside(w))
        v->share_w = CLAMP((v->box.x + v->box.w - x) / MAX(1, w->w), .1f, .9f);
    else
        v->share = CLAMP((v->box.y + v->box.h - y) / MAX(1, w->h), .1f, .9f);
    chrome_layout(w);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    return true;
}

/**
 * Scroll what the pointer is on.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param dx (f32)
 * @param dy (f32)
 * @return (bool) false when the pointer is not on the tools
 */
bool inspect_wheel(Win* w, f32 x, f32 y, f32 dx, f32 dy) {
    Inspect* v = inspect_of(w);
    if (!v || !in(v->box, x, y))
        return false;
    x = mirror_in(v->box, x);
    win_dirty(w, DIRTY(L_INSPECT));
    if (panels[v->pane]->wheel && panels[v->pane]->wheel(v, x, y, dx, dy))
        return true;
    IList* const lists[] = {&v->left, &v->right};
    for (int k = 0; k < 2; k++)
        if (in(lists[k]->r, x, y)) {
            lists[k]->scroll += dy;
            lists[k]->ended = false;
            settle(lists[k]);
            lists[k]->ended =
                k == 0 && v->pane == INSPECT_CONSOLE &&
                lists[k]->scroll >= (f32)lists[k]->rows.n * LIST_ROW + 7 - lists[k]->r.h;
        }
    return true;
}

/**
 * Return the cursor over the edge of the tools.
 * @param w (const Win*)
 * @param h (HitId) what the pointer is on
 * @return (int) 0: something else
 */
int inspect_edge(const Win* w, HitId h) {
    if (h.kind != H_INSPECT || h.i != IN_EDGE)
        return 0;
    return inspect_beside(w) ? CUR_COL_RESIZE : CUR_ROW_RESIZE;
}

/**
 * Do what Return, Escape or an arrow means in a field of the tools.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param cmd (Str)
 * @return (bool) false: it is for the field itself
 */
static bool field_edit(Win* w, Inspect* v, Str cmd) {
    const InspectPanel* here = panels[v->pane];
    const bool enter = str_eq(cmd, S("insertNewline")), esc = str_eq(cmd, S("cancelOperation"));
    if (v->field == IF_LINE && enter) {
        Buf line = {0};
        buf_puts(&line, buf_str(&v->line.text));
        field_set(&v->line, S(""), false);
        here->line(v, buf_str(&line));
        buf_free(&line);
    } else if (v->field == IF_LINE && here->edit && here->edit(w, v, cmd))
        return true;
    else if (v->field == IF_EDIT && enter) {
        v->stale = true;
        if (!here->done || here->done(w, v, buf_str(&v->edit.text)))
            inspect_enter(w, v, at_rest(v));
    } else if (v->field == IF_EDIT && esc)
        inspect_enter(w, v, at_rest(v));
    else if (v->field == IF_FILTER && enter && seeks(v, true))
        return true;
    else if (v->field == IF_FILTER && (enter || esc)) {
        if (esc)
            field_set(&v->filter, S(""), false);
        inspect_enter(w, v, at_rest(v));
        v->stale = true;
    } else if (esc)
        win_focus(w, FOCUS_PAGE);
    else
        return false;
    return true;
}

/**
 * Go to the next panel, or the one before.
 * @param v (Inspect*)
 * @param by (int) 1 or -1
 * @return (void)
 */
static void next_panel(Inspect* v, int by) {
    int i = v->pane;
    do
        i = (i + by + INSPECT__N) % INSPECT__N;
    while (!panels[i]);
    inspect_pane(v, i);
}

/**
 * Go through the lines of a list with the keys, whatever they are about.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param cmd (Str)
 * @return (void)
 */
static void list_edit(Win* w, Inspect* v, Str cmd) {
    IList* l       = v->side == 1 ? &v->right : &v->left;
    const int page = MAX(1, (int)(l->r.h / LIST_ROW) - 1), n = (int)l->rows.n;
    const int by = str_eq(cmd, S("moveUp"))                  ? -1
                   : str_eq(cmd, S("moveDown"))              ? 1
                   : str_find(cmd, S("ageUp")) > 0           ? -page
                   : str_find(cmd, S("ageDown")) > 0         ? page
                   : str_find(cmd, S("oBeginningOfDoc")) > 0 ? -n
                   : str_find(cmd, S("oEndOfDoc")) > 0       ? n
                                                             : 0;
    if (!n)
        return;
    if (by) {
        l->sel   = CLAMP(l->sel + by, 0, n - 1);
        l->ended = false;
        show_row(l, l->sel);
        return;
    }
    if (l->sel < 0 || l->sel >= n)
        return;
    const IRow* r   = &l->rows.p[l->sel];
    const bool open = str_eq(cmd, S("moveRight")), shut = str_eq(cmd, S("moveLeft"));
    if (str_eq(cmd, S("insertNewline")))
        press_row(w, v, l, l->sel, ION_TEXT, 2);
    else if ((open && r->fold == 0) || (shut && r->fold == 1))
        press_row(w, v, l, l->sel, ION_FOLD, 1);
}

/**
 * Give the keys to the next part of the panel: the left list, the text, the right list, the field.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void next_side(Win* w, Inspect* v) {
    const bool lists = v->field == IF_NONE || at_rest(v) == IF_LINE;
    if (lists && !v->side && !rect_empty(v->code))
        v->side = 2;
    else if (lists && !rect_empty(v->right.r))
        v->side = v->side != 1;
    if (v->field != IF_NONE)
        inspect_enter(w, v, v->field == IF_LINE ? IF_NONE : at_rest(v));
    else if (at_rest(v) == IF_LINE)
        inspect_enter(w, v, IF_LINE);
}

/**
 * Do what an editing command means while the tools have the keyboard.
 * @param w (Win*)
 * @param cmd (Str)
 * @return (bool) false: the field with the keyboard is to do it
 */
bool inspect_edit(Win* w, Str cmd) {
    Inspect* v = inspect_of(w);
    if (!v)
        return false;
    win_dirty(w, DIRTY(L_INSPECT));
    if (ipick_key(v, cmd))
        return true;
    if (v->stale)
        inspect_rows_anew(w, v);
    if (str_starts(cmd, S("insertTab")) || str_starts(cmd, S("insertBacktab"))) {
        next_side(w, v);
        return true;
    }
    if (v->field == IF_LINE && str_starts(cmd, S("paste")) && !inspect_may_paste(v))
        return true;
    if (v->field != IF_NONE)
        return field_edit(w, v, cmd);
    if (str_eq(cmd, S("undo")) || str_eq(cmd, S("redo"))) {
        inspect_ask(v, str_eq(cmd, S("undo")) ? "DOM.undo" : "DOM.redo", "{}");
        v->restyle = v->stale = true;
    } else if (str_eq(cmd, S("cancelOperation")))
        win_focus(w, FOCUS_PAGE);
    else if (str_eq(cmd, S("moveWordLeft")) || str_eq(cmd, S("moveWordRight")))
        next_panel(v, str_eq(cmd, S("moveWordLeft")) ? -1 : 1);
    else if (!panels[v->pane]->edit || panels[v->pane]->line || !panels[v->pane]->edit(w, v, cmd))
        list_edit(w, v, cmd);
    return true;
}

/**
 * Go to the field in the bar, for the find command while the tools have the keyboard.
 * @param w (Win*)
 * @return (bool) false: they do not have it
 */
bool inspect_seek(Win* w) {
    Inspect* v = inspect_of(w);
    if (!v || w->focus != FOCUS_INSPECT || !panels[v->pane]->find)
        return false;
    inspect_enter(w, v, IF_FILTER);
    field_select(&v->filter, 0, (u32)v->filter.text.n);
    win_dirty(w, DIRTY(L_INSPECT));
    return true;
}

/**
 * Handle a key before anything else in the window does: those of the panel, and Space, which
 * presses the box of a line.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) whether the key was for this
 */
bool inspect_key(Win* w, const KeyInfo* k, bool dn) {
    Inspect* v = inspect_of(w);
    if (!v)
        return false;
    if (panels[v->pane]->key && panels[v->pane]->key(w, v, k, dn))
        return true;
    if (w->focus != FOCUS_INSPECT || v->field != IF_NONE || !str_eq(k->key, S(" ")))
        return false;
    IList* l = v->side == 1 ? &v->right : &v->left;
    if (dn && !v->stale && l->sel >= 0 && l->sel < (int)l->rows.n) {
        const IRow* r = &l->rows.p[l->sel];
        press_row(w, v, l, l->sel, r->box >= 0 ? ION_BOX : r->fold >= 0 ? ION_FOLD : ION_TEXT, 1);
        win_dirty(w, DIRTY(L_INSPECT));
    }
    return true;
}
