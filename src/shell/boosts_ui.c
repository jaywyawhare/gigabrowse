#include "kit.h"
#include "paint.h"
#include "window_priv.h"
#include "motion.h"
#include "mirror.h"
#include <stdio.h>
#include <string.h>

#define PANEL_W 300.f
#define PANEL_W_LARGE 350.f
#define PAD 16.f
#define HEAD 52.f
#define ROW 40.f
#define NOTE_H 36.f
#define TEXT_STEP 10

static const TextStyle T_CTL = {12, 500, false}, T_BUTTON = {12.5f, 500, false};
static const char* const fonts[FONT__N]   = {"Site", "Sans", "Serif", "Mono"};
static const char* const widths[WIDTH__N] = {"Site", "Wide", "Medium", "Narrow"};

static const u8 rows[] = {BC_DARK, BC_SMALLER, BC_FONT, BC_WIDTH, BC_SHOW, BC_HIDE, BC_RESET};

/**
 * Tell whether a tab shows a page that can be styled.
 * @param t (const Tab*) or NULL
 * @return (bool)
 */
bool boost_can(const Tab* t) {
    return t && t->page && !t->failed && boost_site(str_c(t->url)).n > 0;
}

/**
 * Return the look of the site that the window shows, or one that changes nothing.
 * @param w (Win*)
 * @return (const Boost*)
 */
static const Boost* shown(Win* w) {
    static const Boost none = {.text = 100};
    const Boost* b          = boost_of(boost_site(str_c(win_tab(w)->url)));
    return b ? b : &none;
}

/**
 * Tell whether the picker or the panel has the keyboard.
 * @param w (const Win*)
 * @return (bool)
 */
static bool has_keys(const Win* w) {
    return w->boost.mode != BOOST_OFF && w->boost.keys && w->focus == FOCUS_PAGE;
}

/**
 * Tell whether a control stands for something that is on or chosen now.
 * @param w (Win*)
 * @param i (int) a BoostControl
 * @return (bool)
 */
bool boost_chosen(Win* w, int i) {
    const Boost* b = shown(w);
    return i == BC_DARK ? b->dark : i == BC_FONT + b->font || i == BC_WIDTH + b->width;
}

/**
 * Return the control of the panel that has the keyboard: of a row of choices the one that holds.
 * @param w (Win*)
 * @return (int) a BoostControl, or -1 when the panel does not have it
 */
int boost_at(Win* w) {
    if (!has_keys(w) || w->boost.mode != BOOST_PANEL || !win_tab(w))
        return -1;
    const int row = rows[w->boost.row];
    return row == BC_FONT ? row + shown(w)->font : row == BC_WIDTH ? row + shown(w)->width : row;
}

/**
 * Give the keyboard to a control of the open panel.
 * @param w (Win*)
 * @param i (int) a BoostControl; one without a row leaves the row as it is
 * @return (void)
 */
void boost_enter(Win* w, int i) {
    if (w->boost.mode != BOOST_PANEL)
        return;
    win_focus(w, FOCUS_PAGE);
    if (w->boost.mode != BOOST_PANEL || !win_tab(w))
        return;
    i = i == BC_LARGER                             ? BC_SMALLER
        : i >= BC_FONT && i < BC_FONT + FONT__N    ? BC_FONT
        : i >= BC_WIDTH && i < BC_WIDTH + WIDTH__N ? BC_WIDTH
                                                   : i;
    for (int k = 0; k < (int)ARRAY_LEN(rows); k++)
        if (rows[k] == i)
            w->boost.row = k;
    w->boost.keys = w->boost.ring = true;
    win_dirty(w, DIRTY(L_BOOST));
    plat_ax_changed(w);
}

/**
 * Give the keyboard to the page while the panel stays open.
 * @param w (Win*)
 * @return (void)
 */
void boost_yield(Win* w) {
    if (w->boost.ring)
        win_dirty(w, DIRTY(L_BOOST));
    w->boost.keys &= w->boost.mode == BOOST_PICK;
    w->boost.ring = false;
}

/**
 * Take the message about a change of the look away, as its Undo no longer fits.
 * @param w (Win*)
 * @return (void)
 */
static void end_toast(Win* w) {
    if (w->toast.undo == UNDO_BOOST) {
        w->toast.until = now_ms();
        win_dirty(w, DIRTY(L_TOAST));
    }
}

/**
 * Open the picker or the panel, or close them.
 * @param w (Win*)
 * @param mode (BoostMode)
 * @return (void)
 */
void boost_open(Win* w, BoostMode mode) {
    Tab* t = win_tab(w);
    if (mode != BOOST_OFF && !boost_can(t))
        return;
    const bool ring = app.voiceover || w->focus == FOCUS_CHROME;
    if (mode == BOOST_PANEL && w->boost.mode == BOOST_PANEL)
        mode = BOOST_OFF;
    w->boost.back = mode == BOOST_PICK && w->boost.mode == BOOST_PANEL;
    w->boost.mode = (u8)mode;
    w->boost.on = w->boost.ring = false;
    w->boost.keys               = mode != BOOST_OFF;
    w->boost.row = w->boost.up = 0;
    w->boost.under             = 0;
    win_dirty(w, DIRTY_UI);
    if (mode == BOOST_OFF)
        return;
    if (!str_eq(boost_site(str_c(t->url)), str_c(w->boost.site)))
        end_toast(w);
    w->boost.tab = t->id;
    set_z(&w->boost.site, boost_site(str_c(t->url)));
    win_close_popups(w);
    win_focus(w, FOCUS_PAGE);
    if (win_tab(w) != t)
        return;
    if (mode != BOOST_PICK) {
        w->boost.ring = ring;
        plat_ax_changed(w);
        return;
    }
    access_say(w, tr("Point at what to hide. The arrows take more or less, Return hides it, Escape "
                     "ends this"));
    if (!app.in_page)
        PG(page_mouse_leave(t->page));
    plat_cursor(w, w->hover.kind == H_PAGE ? CUR_CROSSHAIR : CUR_DEFAULT);
}

/**
 * Carry out a command that opens the picker or the panel.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another command
 */
bool boost_command(Win* w, int cmd) {
    if (cmd != CMD_STYLE_SITE && cmd != CMD_HIDE_ELEMENT)
        return false;
    boost_open(w, cmd == CMD_STYLE_SITE ? BOOST_PANEL : BOOST_PICK);
    return true;
}

/**
 * End the picker: back to the panel if it was opened there.
 * @param w (Win*)
 * @return (void)
 */
static void leave(Win* w) {
    const bool back = w->boost.mode == BOOST_PICK && w->boost.back;
    boost_open(w, BOOST_OFF);
    if (back)
        boost_open(w, BOOST_PANEL);
    if (w->hover.kind == H_PAGE)
        plat_cursor(w, win_tab(w)->cursor);
}

/**
 * Tell whether two rects look the same.
 * @param a (Rect)
 * @param b (Rect)
 * @return (bool)
 */
static bool alike(Rect a, Rect b) {
    return fabsf(a.x - b.x) < 1.5f && fabsf(a.y - b.y) < 1.5f && fabsf(a.w - b.w) < 1.5f &&
           fabsf(a.h - b.h) < 1.5f;
}

/**
 * Find the element at the pointer that is chosen.
 * @param w (Win*)
 * @param k (PagePick*) at: in points of the window
 * @param selector (Buf*) or NULL
 * @return (bool) false: there is none
 */
static bool pick(Win* w, PagePick* k, Buf* selector) {
    const Tab* t = win_tab(w);
    Page* p      = t->page;
    *k           = (PagePick){0};
    if (app.in_page || !in(w->g.page, w->mx, w->my) || chrome_hit(w, w->mx, w->my).kind != H_PAGE)
        return false;
    bool found = false;

    PG(found = page_pick(p, mirror_in(w->g.page, w->mx) - w->g.page.x, w->my - w->g.page.y,
                         w->boost.up, k, selector));
    k->at = mirror_page(w->g.page, k->at);
    return found && win_tab(w) == t && t->page == p;
}

/**
 * Find what the pointer is on, once for every frame: pages move under it.
 * @param w (Win*)
 * @return (void)
 */
void boost_frame(Win* w) {
    if (w->boost.mode != BOOST_PICK || app.in_page)
        return;
    PagePick k;
    bool found = pick(w, &k, NULL);
    if (k.under != w->boost.under && w->boost.up) {
        w->boost.up = 0;
        found       = pick(w, &k, NULL);
    }
    w->boost.under = k.under;
    w->boost.up    = CLAMP(w->boost.up, 0, MAX(0, k.n - 1));
    const bool was = w->boost.on;
    w->boost.on    = found;
    if (was != w->boost.on)
        w->dirty |= DIRTY(L_BOOST);
    if (!found)
        return;
    const f32 zoom = page_zoom(win_tab(w)->page);
    Buf name       = {0};
    buf_printf(&name, "%s   %d × %d", k.name, (int)lroundf(k.at.w / zoom),
               (int)lroundf(k.at.h / zoom));
    if (!was || !alike(k.at, w->boost.to) || !str_eq(str_c(w->boost.label), buf_str(&name))) {
        set_z(&w->boost.label, buf_str(&name));
        w->dirty |= DIRTY(L_BOOST);
    }
    buf_free(&name);
    w->boost.to = k.at;
    if (!was)
        w->boost.at = k.at;
}

/**
 * Hide what is chosen, on all pages of the site from now on.
 * @param w (Win*)
 * @return (void)
 */
static void hide_choice(Win* w) {
    PagePick k;
    const Tab* t = win_tab(w);
    Buf rule     = {0};
    boost_frame(w);
    if (win_tab(w) != t || !pick(w, &k, &rule)) {
        buf_free(&rule);
        return;
    }
    bool hidden = false;
    char* s     = str_dupz(boost_site(str_c(win_tab(w)->url)));
    Boost* b    = boost_make(str_c(s));
    if (b && rule.n) {
        boost_remember(str_c(s));
        hidden = boost_hide(b, buf_str(&rule));
    }
    if (hidden) {
        Buf say = {0};
        buf_puts(&say, tr_text(S("Hidden on ")));
        buf_puts(&say, str_sub(str_c(s), 0, 60));
        buf_putc(&say, 0);
        win_toast(w, say.p, UNDO_BOOST);
        buf_free(&say);
    } else
        win_toast(w, "This element cannot be hidden", 0);
    boost_changed(str_c(s));
    w->boost.under = 0;
    w->boost.on    = false;
    free(s);
    buf_free(&rule);
}

/**
 * Take back the last change that was made here to the look of the site.
 * @param w (Win*)
 * @return (void)
 */
void boost_undo(Win* w) {
    boost_back(str_c(w->boost.site));
    end_toast(w);
}

/**
 * Tell whether the page is covered for the pointer because an element is being picked.
 * @param w (const Win*)
 * @return (bool)
 */
bool boost_covers(const Win* w) { return w->boost.mode == BOOST_PICK; }

/**
 * Handle a press of a button on the page: it hides what is chosen, or gives the page the keyboard.
 * @param w (Win*)
 * @param button (int)
 * @param clicks (int) the second of a double click is not to hide what came to its place
 * @return (bool) true when the page is not to get it
 */
bool boost_press(Win* w, int button, int clicks) {
    boost_yield(w);
    if (w->boost.mode != BOOST_PICK)
        return false;
    if (button != 0)
        leave(w);
    else if (clicks < 2)
        hide_choice(w);
    return true;
}

/**
 * Change the look of the site to that of k.
 * @param w (Win*)
 * @param k (Boost) hidden elements are left as they are
 * @return (void)
 */
static void restyle(Win* w, Boost k) {
    char* s = str_dupz(boost_site(str_c(win_tab(w)->url)));
    boost_remember(str_c(s));
    Boost* b = boost_make(str_c(s));
    end_toast(w);
    if (b) {
        b->dark  = k.dark;
        b->text  = k.text;
        b->font  = k.font;
        b->width = k.width;
        boost_changed(str_c(s));
    } else
        plat_beep();
    free(s);
}

/**
 * Do what a click on a control of the panel or the picker does.
 * @param w (Win*)
 * @param i (int) a BoostControl
 * @return (void)
 */
void boost_click(Win* w, int i) {
    if (w->boost.mode == BOOST_OFF || !boost_can(win_tab(w)))
        return;
    Boost k       = *shown(w);
    char* s       = str_dupz(boost_site(str_c(win_tab(w)->url)));
    w->boost.keys = true;
    if (i == BC_CLOSE)
        leave(w);
    else if (i == BC_HIDE)
        boost_open(w, BOOST_PICK);
    else if (i == BC_RESET) {
        boost_remember(str_c(s));
        boost_forget(str_c(s));
        win_toast(w, "The look of the site is reset", UNDO_BOOST);
    } else if (i == BC_SHOW) {
        Boost* b = boost_of(str_c(s));
        boost_remember(str_c(s));
        win_toast(w, "Hidden elements are back", UNDO_BOOST);
        while (b && b->hidden.n)
            boost_show(b, b->hidden.n - 1);
        boost_changed(str_c(s));
    } else {
        if (i == BC_DARK)
            k.dark = !k.dark;
        else if (i == BC_SMALLER || i == BC_LARGER)
            k.text = CLAMP(k.text + (i == BC_LARGER ? TEXT_STEP : -TEXT_STEP), BOOST_TEXT_LOW,
                           BOOST_TEXT_HIGH);
        else if (i >= BC_FONT && i < BC_FONT + FONT__N)
            k.font = (u8)(i - BC_FONT);
        else if (i >= BC_WIDTH && i < BC_WIDTH + WIDTH__N)
            k.width = (u8)(i - BC_WIDTH);
        restyle(w, k);
    }
    free(s);
    win_dirty(w, DIRTY_UI);
}

/**
 * Change the value of the row that has the keyboard by one step.
 * @param w (Win*)
 * @param by (int) -1 or 1
 * @param around_end (bool) after the last comes the first
 * @return (void)
 */
static void turn(Win* w, int by, bool around_end) {
    const Boost* b = shown(w);
    const int row  = rows[w->boost.row];
    if (row == BC_DARK && (around_end || b->dark != (by > 0)))
        boost_click(w, BC_DARK);
    else if (row == BC_SMALLER)
        boost_click(w, by > 0 ? BC_LARGER : BC_SMALLER);
    else if (row == BC_FONT || row == BC_WIDTH) {
        const int n = row == BC_FONT ? FONT__N : WIDTH__N, v = row == BC_FONT ? b->font : b->width;
        boost_click(w, row + (around_end ? (v + by + n) % n : CLAMP(v + by, 0, n - 1)));
    } else {
        if (around_end)
            boost_click(w, row);
        return;
    }
    b = shown(w);
    if (row == BC_SMALLER)
        access_say(w, tr("Text %d%%"), b->text);
    else
        access_say(w, "%s",
                   row == BC_DARK   ? (b->dark ? tr("On") : tr("Off"))
                   : row == BC_FONT ? fonts[b->font]
                                    : widths[b->width]);
}

/**
 * Go to the next row of the panel that is there.
 * @param w (Win*)
 * @param by (int) -1 or 1
 * @return (void)
 */
static void step(Win* w, int by) {
    const int n = ARRAY_LEN(rows);
    if (!w->boost.ring) {
        w->boost.ring = true;
        plat_ax_changed(w);
        return;
    }
    for (int i = 0; i < n; i++) {
        w->boost.row = (w->boost.row + by + n) % n;
        if (!rect_empty(w->g.boost_ctl[rows[w->boost.row]]))
            break;
    }
    plat_ax_changed(w);
}

/**
 * Do what a key means in the panel.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @return (void)
 */
static void panel_key(Win* w, const KeyInfo* k) {
    const bool tab = str_eq(k->key, S("Tab")), right = str_eq(k->key, S("ArrowRight"));
    if (str_eq(k->key, S("ArrowUp")) || (tab && k->shift))
        step(w, -1);
    else if (str_eq(k->key, S("ArrowDown")) || tab)
        step(w, 1);
    else if (right || str_eq(k->key, S("ArrowLeft"))) {
        w->boost.ring = true;
        turn(w, right ? 1 : -1, false);
    } else if (w->boost.ring && (str_eq(k->key, S("Enter")) || str_eq(k->key, S(" "))))
        turn(w, 1, true);
}

/**
 * Do what a key means in the picker.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @return (void)
 */
static void pick_key(Win* w, const KeyInfo* k) {
    if (str_eq(k->key, S("ArrowUp")))
        w->boost.up++;
    else if (str_eq(k->key, S("ArrowDown")))
        w->boost.up = MAX(0, w->boost.up - 1);
    else if (str_eq(k->key, S("Enter")) && !k->repeat)
        hide_choice(w);
}

/**
 * Handle a key for the picker or the panel.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) true when the page is not to get it
 */
bool boost_key(Win* w, const KeyInfo* k, bool dn) {
    const bool mine = has_keys(w) || (!dn && w->boost.took);
    w->boost.took   = mine && dn;
    if (!mine || !dn || k->meta || k->ctrl || k->alt || app.in_page)
        return mine;
    if (str_eq(k->key, S("Escape")))
        leave(w);
    else if (w->boost.mode == BOOST_PICK)
        pick_key(w, k);
    else
        panel_key(w, k);
    win_dirty(w, DIRTY(L_BOOST));
    return true;
}

/**
 * Keep typed text and editing commands from the page while the keys are not for it.
 * @param w (Win*)
 * @param cmd (Str) of AppKit, empty for text
 * @return (bool) true when the page is not to get it
 */
bool boost_edit(Win* w, Str cmd) {
    if (!has_keys(w))
        return false;
    if (str_eq(cmd, S("undo")))
        boost_undo(w);
    return !str_eq(cmd, S("copy"));
}

/**
 * Place a row of n choices of equal height at the right edge of the panel.
 * @param g (Geom*)
 * @param y (f32) top of the row
 * @param first (int) BoostControl of the first
 * @param names (const char* const*)
 * @param n (int)
 * @return (void)
 */
static void layout_choices(Geom* g, f32 y, int first, const char* const* names, int n) {
    f32 x = g->boost.x + g->boost.w - PAD - 2;
    for (int i = n; i-- > 0;) {
        const f32 cw = roundf(ui_text_w(str_c(names[i]), T_CTL)) + 16;
        x -= cw;
        g->boost_ctl[first + i] = (Rect){x, y + (ROW - 24) / 2, cw, 24};
    }
}

/**
 * Place the panel at the top right of the page.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
static void layout_panel(Win* w, Geom* g) {
    const Boost* b   = shown(w);
    const bool large = app.prof.set.text == TEXT_LARGE;
    const f32 pw     = MIN(large ? PANEL_W_LARGE : PANEL_W, g->page.w - 16);
    const f32 hidden = b->hidden.n ? ROW : 0;
    const f32 top    = rect_empty(g->find) ? g->page.y + 12 : g->find.y + g->find.h + 8;
    g->boost = (Rect){g->page.x + g->page.w - pw - 16, top, pw, HEAD + 4 * ROW + hidden + 58};
    if (g->page.w - pw < 24)
        g->boost.x = g->page.x + 8;
    const Rect p           = g->boost;
    const f32 r            = p.x + p.w - PAD;
    g->boost_ctl[BC_CLOSE] = (Rect){p.x + p.w - 38, p.y + 9, 28, 28};
    f32 y                  = p.y + HEAD;
    g->boost_ctl[BC_DARK]  = (Rect){r - 36, y + 9.5f, 36, 21};
    y += ROW;
    g->boost_ctl[BC_LARGER]  = (Rect){r - 32, y + 7, 32, 26};
    g->boost_ctl[BC_SMALLER] = (Rect){r - 32 - 48 - 32, y + 7, 32, 26};
    y += ROW;
    layout_choices(g, y, BC_FONT, fonts, FONT__N);
    y += ROW;
    layout_choices(g, y, BC_WIDTH, widths, WIDTH__N);
    y += ROW;
    if (b->hidden.n) {
        const f32 bw          = ui_text_w(S("Show Again"), T_BUTTON) + 24;
        g->boost_ctl[BC_SHOW] = (Rect){r - bw, y + 6, bw, 28};
        y += ROW;
    }
    y += 16;
    g->boost_ctl[BC_HIDE] = (Rect){p.x + PAD, y, ui_text_w(S("Hide Element…"), T_BUTTON) + 24, 28};
    if (!boost_empty(b)) {
        const f32 bw           = ui_text_w(S("Reset"), T_BUTTON) + 24;
        g->boost_ctl[BC_RESET] = (Rect){r - bw, y, bw, 28};
    }
}

static const char pick_text[] = "Click what to hide", pick_keys[] = "↑ ↓  more or less of it";

/**
 * Place the note of the picker at the top of the page, with less in it when there is little room.
 * @param g (Geom*)
 * @return (void)
 */
static void layout_note(Geom* g) {
    const f32 text = ui_text_w(str_c(pick_text), T_BODY),
              keys = ui_text_w(str_c(pick_keys), T_BODY);
    const f32 done = ui_text_w(S("Done"), T_BUTTON) + 24;
    f32 nw         = roundf(16 + text + 18 + keys + 18 + done + 5);
    if (nw > g->page.w - 16)
        nw = MIN(roundf(16 + text + 16 + done + 5), g->page.w - 16);
    g->boost = (Rect){roundf(g->page.x + (g->page.w - nw) / 2), g->page.y + 12, nw, NOTE_H};
    g->boost_ctl[BC_CLOSE] = (Rect){g->boost.x + nw - done - 5, g->boost.y + 5, done, NOTE_H - 10};
}

/**
 * Place the panel or the note of the picker, and end them when the window shows something else.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
void boost_layout(Win* w, Geom* g) {
    const Tab* t = win_tab(w);
    if (w->boost.mode == BOOST_OFF)
        return;
    if (!boost_can(t) || t->reader || t->id != w->boost.tab ||
        !str_eq(boost_site(str_c(t->url)), str_c(w->boost.site)) ||
        (w->boost.mode == BOOST_PICK && w->focus != FOCUS_PAGE)) {
        w->boost.mode = BOOST_OFF;
        w->boost.on   = false;
        w->dirty |= DIRTY(L_BOOST);
        return;
    }
    if (w->boost.mode == BOOST_PANEL)
        layout_panel(w, g);
    else
        layout_note(g);
}

/**
 * Return the part of the window that the panel or the picker draws on.
 * @param w (const Win*)
 * @return (Rect) empty when there is neither
 */
Rect boost_drawn(const Win* w) {
    return w->boost.mode == BOOST_PICK ? w->g.page
           : rect_empty(w->g.boost)    ? (Rect){0}
                                       : grow(w->g.boost, 28);
}

/**
 * Return what is at a point of the panel or the note.
 * @param g (const Geom*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId)
 */
HitId boost_hit(const Geom* g, f32 x, f32 y) {
    for (int i = 0; i < BC__N; i++)
        if (in(g->boost_ctl[i], x, y))
            return (HitId){H_BOOST_ACT, i};
    return (HitId){H_BOOST, 0};
}

/**
 * Append what a control is called, for VoiceOver and for tooltips.
 * @param w (Win*)
 * @param i (int) a BoostControl
 * @param b (Buf*)
 * @return (void)
 */
void boost_name(Win* w, int i, Buf* b) {
    const Boost* k = shown(w);
    if (i == BC_CLOSE)
        buf_puts(b, w->boost.mode == BOOST_PICK ? tr_text(S("Stop hiding elements"))
                                                : tr_text(S("Close")));
    else if (i == BC_DARK)
        buf_puts(b, tr_text(S("Dark page")));
    else if (i == BC_SMALLER || i == BC_LARGER)
        buf_printf(b, i == BC_LARGER ? tr("Larger text, now %d%%") : tr("Smaller text, now %d%%"),
                   k->text);
    else if (i >= BC_FONT && i < BC_FONT + FONT__N)
        buf_printf(b, tr("Font: %s"), tr(fonts[i - BC_FONT]));
    else if (i >= BC_WIDTH && i < BC_WIDTH + WIDTH__N)
        buf_printf(b, tr("Width: %s"), tr(widths[i - BC_WIDTH]));
    else if (i == BC_HIDE)
        buf_puts(b, tr_text(S("Hide an element of this site")));
    else if (i == BC_SHOW)
        buf_puts(b, tr_text(S("Show all hidden elements again")));
    else if (i == BC_RESET)
        buf_puts(b, tr_text(S("Let the site look the way it wants")));
}

/**
 * Move the outline to what is chosen.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while something moves
 */
bool boost_animate(Win* w, f32 dt) {
    if (w->boost.mode == BOOST_OFF || !w->boost.on)
        return false;
    Rect* a       = &w->boost.at;
    const Rect to = w->boost.to;
    bool moving   = motion_go(&a->x, to.x, MOTION_GLOW, dt, .5f);
    moving |= motion_go(&a->y, to.y, MOTION_GLOW, dt, .5f);
    moving |= motion_go(&a->w, to.w, MOTION_GLOW, dt, .5f);
    moving |= motion_go(&a->h, to.h, MOTION_GLOW, dt, .5f);
    if (moving)
        w->dirty |= DIRTY(L_BOOST);
    return moving;
}

/**
 * Draw a text button.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int) a BoostControl
 * @param s (Str)
 * @return (void)
 */
static void text_button(Win* w, Canvas* c, const Theme* t, int i, Str s) {
    const Rect r = w->g.boost_ctl[i];
    if (rect_empty(r))
        return;
    paint_quiet(c, t, r, 1 / w->dpr);
    paint_hot(w, c, t, r, 7, H_BOOST_ACT, i);
    ui_text(c, r, s, T_BUTTON, t->text, TX_CENTER);
}

/**
 * Draw a row of choices with the one that holds raised.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param first (int) BoostControl of the first
 * @param names (const char* const*)
 * @param n (int)
 * @param on (int) which one holds
 * @return (void)
 */
static void paint_choices(Win* w, Canvas* c, const Theme* t, int first, const char* const* names,
                          int n, int on) {
    const Rect *r = &w->g.boost_ctl[first], end = r[n - 1];
    paint_quiet(c, t, grow((Rect){r->x, r->y, end.x + end.w - r->x, r->h}, 2), 1 / w->dpr);
    for (int i = 0; i < n; i++) {
        if (i == on) {
            ui_shadow(c, r[i], 6, 1, 1, (Color){0, 0, 0, .18f});
            ui_rrect(c, r[i], 6, raised_color(t));
            if (app.more_contrast)
                ui_border(c, r[i], 6, 2, t->text);
        } else
            paint_hot(w, c, t, r[i], 6, H_BOOST_ACT, first + i);
        ui_text(c, r[i], str_c(names[i]), T_CTL, i == on ? t->text : t->rest, TX_CENTER);
    }
}

/**
 * Draw the text size with a button on each side.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param percent (int)
 * @return (void)
 */
static void paint_stepper(Win* w, Canvas* c, const Theme* t, int percent) {
    const Rect a = w->g.boost_ctl[BC_SMALLER], z = w->g.boost_ctl[BC_LARGER];
    paint_quiet(c, t, (Rect){a.x, a.y, z.x + z.w - a.x, a.h}, 1 / w->dpr);

    const struct {
        Rect r;
        int i;
        bool can;
    } end[] = {{a, BC_SMALLER, percent > BOOST_TEXT_LOW},
               {z, BC_LARGER, percent < BOOST_TEXT_HIGH}};

    for (int i = 0; i < 2; i++) {
        const Rect r    = end[i].r;
        const Color ink = col_a(t->text, end[i].can ? 1 : .3f);
        const Paint p   = paint_color(ink);
        const f32 cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        if (end[i].can)
            paint_hot(w, c, t, r, 7, H_BOOST_ACT, end[i].i);
        canvas_fill_rect(c, (Rect){cx - 5, cy - .75f, 10, 1.5f}, &p);
        if (i)
            canvas_fill_rect(c, (Rect){cx - .75f, cy - 5, 1.5f, 10}, &p);
    }
    char s[16];
    snprintf(s, sizeof s, "%d%%", percent);
    ui_text(c, (Rect){a.x + a.w, a.y, z.x - a.x - a.w, a.h}, str_c(s), T_CTL, t->text, TX_CENTER);
}

/**
 * Draw where the keyboard is in the panel.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_ring(Win* w, Canvas* c, const Theme* t) {
    const Rect* ctl = w->g.boost_ctl;
    const int row   = rows[w->boost.row];
    Rect r          = ctl[row];
    if (!w->boost.ring || !w->boost.keys || w->focus != FOCUS_PAGE || rect_empty(r))
        return;
    if (row == BC_SMALLER)
        r = rect_union(r, ctl[BC_LARGER]);
    else if (row == BC_FONT || row == BC_WIDTH)
        r = grow(rect_union(r, ctl[row + 3]), 2);
    ui_border(c, grow(r, 3), row == BC_DARK ? r.h / 2 + 3 : 10, 2, t->accent);
}

/**
 * Draw the panel.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_panel(Win* w, Canvas* c, const Theme* t) {
    static const char* const labels[] = {"Dark page", "Text size", "Font", "Width"};
    const Rect r                      = w->g.boost;
    const Boost* b                    = shown(w);
    const f32 x = r.x + PAD, room = r.w - 2 * PAD;
    f32 y = r.y + HEAD;
    paint_card(c, t, r, 12, 1 / w->dpr);
    ui_text(c, (Rect){x, r.y + 10, room - 30, 18}, S("Style This Site"), T_BOLD, t->text, TX_FADE);
    ui_text(c, (Rect){x, r.y + 28, room - 30, 16}, str_c(w->boost.site), T_SMALL, t->dim, TX_FADE);
    const Rect x_at = w->g.boost_ctl[BC_CLOSE];
    paint_hot(w, c, t, x_at, 7, H_BOOST_ACT, BC_CLOSE);
    ui_icon(c, IC_CLOSE, x_at.x + x_at.w / 2, x_at.y + x_at.h / 2, 14.5f, t->text);
    for (size_t i = 0; i < ARRAY_LEN(labels); i++, y += ROW) {
        const f32 lw =
            ui_text(c, (Rect){x, y, room, ROW}, str_c(labels[i]), T_BODY, t->text, TX_CLIP);
        if (!i && b->dark && page_is_dark(win_tab(w)->page))
            ui_text(c, (Rect){x + lw + 8, y, room - lw - 52, ROW}, S("this page is dark already"),
                    T_SMALL, t->dim, TX_FADE);
    }
    paint_switch(c, t, w->g.boost_ctl[BC_DARK], b->dark);
    paint_stepper(w, c, t, b->text);
    paint_choices(w, c, t, BC_FONT, fonts, FONT__N, b->font);
    paint_choices(w, c, t, BC_WIDTH, widths, WIDTH__N, b->width);
    if (b->hidden.n) {
        char s[96];
        snprintf(s, sizeof s, trn(b->hidden.n, "%zu hidden element", "%zu hidden elements"),
                 b->hidden.n);
        ui_text(c, (Rect){x, y, room, ROW}, str_c(s), T_BODY, t->text, TX_CLIP);
        text_button(w, c, t, BC_SHOW, S("Show Again"));
        y += ROW;
    }
    const Paint line = paint_color(t->card_edge);
    canvas_fill_rect(c, (Rect){r.x + 1, snap(y + 4, w->dpr), r.w - 2, 1 / w->dpr}, &line);
    text_button(w, c, t, BC_HIDE, S("Hide Element…"));
    text_button(w, c, t, BC_RESET, S("Reset"));
    paint_ring(w, c, t);
}

/**
 * Draw the outline of what is chosen with its name.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_choice(Win* w, Canvas* c, const Theme* t) {
    const Rect page = w->g.page, r = w->boost.at;
    ui_rrect(c, r, 4, col_a(t->accent, .2f));
    ui_border(c, grow(r, 1), 5, 2, t->accent);
    const Str s  = str_c(w->boost.label);
    const f32 lw = MIN(ui_text_w(s, T_SMALL) + 16, page.w - 8), h = 21;
    f32 y = r.y - h - 5;
    if (y < page.y + 4)
        y = r.y + r.h + 5;
    if (y + h > page.y + page.h - 4)
        y = MAX(r.y, page.y) + 6;
    const f32 x = CLAMP(r.x, page.x + 4, MAX(page.x + 4, page.x + page.w - lw - 4));
    ui_shadow(c, (Rect){x, y, lw, h}, 6, 1, 2, (Color){0, 0, 0, .3f});
    ui_rrect(c, (Rect){x, y, lw, h}, 6, t->fill);
    ui_text(c, (Rect){x + 8, y, lw - 14, h}, s, T_SMALL, t->on_accent, TX_FADE);
}

/**
 * Draw the note that tells how to pick, with the button that ends it.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_note(Win* w, Canvas* c, const Theme* t) {
    const Rect r  = w->g.boost;
    const f32 end = w->g.boost_ctl[BC_CLOSE].x;
    paint_card(c, t, r, 11, 1 / w->dpr);
    f32 x = r.x + 16;
    x += 18 +
         ui_text(c, (Rect){x, r.y, end - x - 4, r.h}, str_c(pick_text), T_BODY, t->text, TX_FADE);
    if (end - x >= ui_text_w(str_c(pick_keys), T_BODY))
        ui_text(c, (Rect){x, r.y, end - x, r.h}, str_c(pick_keys), T_BODY, t->dim, TX_CLIP);
    text_button(w, c, t, BC_CLOSE, S("Done"));
}

/**
 * Draw the panel, or the picker over the page.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void boost_paint(Win* w, Canvas* c, const Theme* t) {
    if (w->boost.mode == BOOST_OFF || rect_empty(w->g.boost))
        return;
    if (w->boost.mode == BOOST_PICK && w->boost.on)
        paint_choice(w, c, t);
    if (w->boost.mode == BOOST_PICK)
        paint_note(w, c, t);
    else
        paint_panel(w, c, t);
}
