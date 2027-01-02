#include "dev.h"
#include "kit.h"
#include "mirror.h"
#include "window_priv.h"
#include <math.h>
#include <stdio.h>

#define PHONE_BAR 52.f
#define PHONE_BTN 44.f
#define DRAWER_W 340.f

/**
 * Tell how wide the sidebar is over a page.
 * @param w (const Win*)
 * @return (f32)
 */
f32 phone_side(const Win* w) { return roundf(MIN(DRAWER_W, w->w * .86f)); }

/**
 * Give the page its place, and the bar with its buttons the rest.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
void phone_layout(Win* w, Geom* g) {
    const f32 top = app.prof.incognito ? private_top(w) : 0;
    const f32 bar = w->fullscreen || w->bare.on ? 0 : PHONE_BAR;
    g->area       = (Rect){0, top, w->w, MAX(0, w->h - top - bar)};
    if (bar <= 0)
        return;
    const f32 y = w->h - bar, in_y = y + (bar - PHONE_BTN) / 2, end = w->w - 4;
    g->phone          = (Rect){0, y, w->w, bar};
    g->on[PH_BACK]    = (Rect){4, in_y, PHONE_BTN, PHONE_BTN};
    g->on[PH_MENU]    = (Rect){end - PHONE_BTN, in_y, PHONE_BTN, PHONE_BTN};
    g->on[PH_TABS]    = (Rect){end - 2 * PHONE_BTN, in_y, PHONE_BTN, PHONE_BTN};
    const f32 x       = 4 + PHONE_BTN + 2;
    g->on[PH_ADDRESS] = (Rect){x, y + 7, g->on[PH_TABS].x - 4 - x, bar - 14};
}

/**
 * Return what is at a point: the bar, or the page while the sidebar lies over it.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE for all else
 */
HitId phone_hit(Win* w, f32 x, f32 y) {
    if (!win_phone(w))
        return (HitId){0, 0};
    if (w->side_open)
        return (HitId){H_PHONE, PH_BESIDE};
    for (int i = PH_BACK; i < PH__N; i++)
        if (in(w->g.on[i], x, y))
            return (HitId){H_PHONE, i};
    return (HitId){in(w->g.phone, x, y) ? H_CHROME : 0, 0};
}

/**
 * Show the sidebar over the page, or put it away.
 * @param w (Win*)
 * @param on (bool)
 * @return (void)
 */
void phone_drawer(Win* w, bool on) {
    if (!win_phone(w) || w->side_open == on)
        return;
    w->side_open  = on;
    w->side_close = w->side_due = 0;
    w->show_active              = on;
    win_dirty(w, DIRTY_UI);
}

/**
 * Do what a part of the bar is for.
 * @param w (Win*)
 * @param i (int) a PhonePart
 * @return (void)
 */
void phone_press(Win* w, int i) {
    if (i == PH_BACK)
        win_command(w, CMD_BACK);
    else if (i == PH_ADDRESS)
        win_command(w, CMD_LOCATION);
    else if (i == PH_MENU)
        caption_menu(w);
    else
        phone_drawer(w, i == PH_TABS);
}

/**
 * Append what a part of the bar is called.
 * @param w (Win*)
 * @param i (int)
 * @param b (Buf*)
 * @return (void)
 */
void phone_name(Win* w, int i, Buf* b) {
    static const char* const names[] = {[PH_BESIDE]  = "Hide sidebar",
                                        [PH_BACK]    = "Back",
                                        [PH_ADDRESS] = "Address and search",
                                        [PH_TABS]    = "Tabs",
                                        [PH_MENU]    = "Menu"};
    buf_puts(b, tr_text(str_c(names[i])));
    if (i == PH_TABS)
        buf_printf(b, ", %d", tabs_count(w, false) + tabs_count(w, true));
}

/**
 * Draw the address, or what the field is for on a new tab.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
static void paint_address(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    const Rect r  = w->g.on[PH_ADDRESS];
    const Str url = tab_url(tab);
    ui_rrect(c, r, r.h / 2, down(w, H_PHONE, PH_ADDRESS) ? t->field_hot : t->field);
    ui_border(c, r, r.h / 2, 1 / w->dpr, t->field_edge);
    if (pages_is_new_tab(url)) {
        ui_icon(c, IC_SEARCH, r.x + 19, r.y + r.h / 2, 15, t->dim);
        ui_text(c, (Rect){r.x + 34, r.y, r.w - 46, r.h}, S("Search or enter address"), T_BODY,
                t->dim, TX_FADE);
        return;
    }
    const bool ours = str_starts(url, S("about:")), open = is_insecure(tab, url);
    ui_icon(c, ours ? IC_INFO : open ? IC_WARN : IC_LOCK, r.x + 19, r.y + r.h / 2, 14, t->dim);
    paint_url(c, t, tab, url, (Rect){r.x + 34, r.y, r.w - 46, r.h});
    if (tab->bar_a > 0)
        paint_load_bar(c, t, tab, (Rect){r.x + 12, r.y, r.w - 24, r.h});
}

/**
 * Draw a button of the bar.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int) a PhonePart
 * @param ic (Icon)
 * @param enabled (bool)
 * @return (void)
 */
static void paint_part(Win* w, Canvas* c, const Theme* t, int i, Icon ic, bool enabled) {
    const Rect r = w->g.on[i];
    if (enabled && down(w, H_PHONE, i))
        ui_rrect(c, r, 9, t->press);
    ui_icon(c, ic, r.x + r.w / 2, r.y + r.h / 2, 19, enabled ? t->text : col_a(t->text, .3f));
}

/**
 * Return the handle at a window point: 1 for the start, 2 for the end, 0 for none.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (int)
 */
int phone_grip_at(Win* w, f32 x, f32 y) {
    Rect a, f;
    Tab* t = win_tab(w);
    if (!w->grips.on || !t || !t->page)
        return 0;
    bool ok;
    PG(ok = page_selection_ends(t->page, &a, &f));
    if (!ok)
        return 0;
    const Rect page = mirror_rect(w, w->g.page);
    const f32 k = dev_scale(t), r = 22;
    if (hypotf(x - (page.x + a.x * k), y - (page.y + (a.y + a.h + 10) * k)) <= r)
        return 1;
    if (hypotf(x - (page.x + f.x * k), y - (page.y + (f.y + f.h + 10) * k)) <= r)
        return 2;
    return 0;
}

/**
 * Tell whether a point is on the text that is selected, between its two ends in reading order.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
bool phone_selected_at(Win* w, f32 x, f32 y) {
    Rect a, f;
    Tab* t = win_tab(w);
    bool ok;
    if (!win_phone(w) || !t || !t->page)
        return false;
    PG(ok = page_selection_ends(t->page, &a, &f));
    if (!ok)
        return false;
    const Rect page = mirror_rect(w, w->g.page);
    const f32 k     = dev_scale(t);
    x               = (x - page.x) / k;
    y               = (y - page.y) / k;
    if (f.y < a.y || (f.y == a.y && f.x < a.x)) {
        const Rect first = f;
        f                = a;
        a                = first;
    }
    return y >= a.y && y < f.y + f.h && (y >= a.y + a.h || x >= a.x) && (y < f.y || x <= f.x);
}

/**
 * Draw the two handles of a selection on a phone, under its ends.
 * @param w (Win*)
 * @param c (Canvas*) of the page layer
 * @return (void)
 */
void phone_grips_paint(Win* w, Canvas* c) {
    Rect a, f;
    Tab* t         = win_tab(w);
    const Theme th = chrome_theme(w);
    bool ok        = false;
    if (!w->grips.on || !t || !t->page)
        return;
    PG(ok = page_selection_ends(t->page, &a, &f));
    if (!ok)
        return;
    ui_rrect(c, (Rect){a.x - 7, a.y + a.h + 3, 14, 14}, 7, th.accent);
    ui_rrect(c, (Rect){f.x - 7, f.y + f.h + 3, 14, 14}, 7, th.accent);
}

/**
 * Draw the bar.
 * @param w (Win*)
 * @param c (Canvas*)
 * @return (void)
 */
void phone_paint(Win* w, Canvas* c) {
    const Theme t  = chrome_theme(w);
    const Rect r   = w->g.phone;
    const Tab* tab = bar_tab(w);
    const Rect box = w->g.on[PH_TABS];
    Paint line     = paint_color(t.line);
    bool unused;
    char n[12];
    if (!tab)
        return;
    theme_fill(c, &t, r);
    canvas_fill_rect(c, (Rect){r.x, r.y, r.w, 1 / w->dpr}, &line);
    paint_part(w, c, &t, PH_BACK, IC_BACK, win_command_enabled(w, CMD_BACK, &unused));
    paint_address(w, c, &t, tab);
    if (down(w, H_PHONE, PH_TABS))
        ui_rrect(c, box, 9, t.press);
    const Rect mark = {box.x + 11, box.y + 11, box.w - 22, box.h - 22};
    const int tabs  = tabs_count(w, false) + tabs_count(w, true);
    ui_border(c, mark, 6, 1.6f, t.text);
    snprintf(n, sizeof n, tabs > 99 ? ":)" : "%d", tabs);
    ui_text(c, mark, str_c(n), (TextStyle){11.5f, 700, false}, t.text, TX_CLIP | TX_CENTER);
    paint_part(w, c, &t, PH_MENU, IC_MENU, true);
}

/**
 * Tell whether a text names something that is not of the web: a path, or an address of another
 * scheme.
 * @param text (Str) without spaces around it
 * @return (bool)
 */
static bool is_place(Str text) {
    size_t n = 0;
    while (n < text.n &&
           (ch_alpha((u8)text.p[n]) || ch_digit((u8)text.p[n]) || strchr("+-.", text.p[n])))
        n++;
    const bool scheme = n > 1 && n + 1 < text.n && text.p[n] == ':' && (u8)text.p[n + 1] > ' ';
    return text.p[0] == '/' || text.p[0] == '\\' || scheme;
}

/**
 * Make an address of what another program sent, which can be any program: the first one of the web
 * in it, or a search for its words.
 * @param text (Str)
 * @param url (Buf*) stays empty when there is nothing in the text
 * @return (void)
 */
void phone_sent(Str text, Buf* url) {
    enum { LONGEST = 2000 };

    for (size_t i = 0; i < text.n; i++) {
        const Str rest = str_sub(text, i, text.n);
        const bool web = str_ieq(str_sub(rest, 0, 7), S("http://")) ||
                         str_ieq(str_sub(rest, 0, 8), S("https://"));
        if (!web || (i && ch_alpha((u8)text.p[i - 1])))
            continue;
        size_t n = 0;
        while (n < rest.n && (u8)rest.p[n] > ' ' && !strchr("\"<>", rest.p[n]))
            n++;
        buf_puts(url, str_sub(rest, 0, n));
        return;
    }
    text = str_trim(str_cut(text, LONGEST));
    if (text.n && !is_place(text))
        omni_search(text, app.prof.set.engine, url);
}
