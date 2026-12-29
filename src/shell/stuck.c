#include "kit.h"
#include "paint.h"
#include "window_priv.h"
#include "mirror.h"
#include <stdio.h>
#include <string.h>

#define SHOW_MS 8000.0
#define SHOW_SOON_MS 4000.0
#define CARD_W 400.f
#define CARD_H 118.f
#define PAD 18.f

enum { B_WAIT, B_STOP, B__N, B_NONE = -1 };

static const char* const words[B__N] = {"Wait", "Stop Page"};

static struct {
    Win* w;
    int tab;
    int hot, down, sel;
    Rect card, button[B__N];
} g;

/**
 * Find the tab that shows a page in one of its window's page layers.
 * @param p (const Page*)
 * @return (Tab*) or NULL when nobody sees it
 */
static Tab* shown_tab(const Page* p) {
    for (size_t i = 0; i < app.wins.n; i++)
        for (int l = 0; l < L__N; l++) {
            Tab* t = chrome_opaque((LayerId)l) ? win_shown(app.wins.p[i], (LayerId)l) : NULL;
            if (t && t->page == p)
                return t;
        }
    return NULL;
}

/**
 * Return the tab that the notice is or was about.
 * @param w (const Win*)
 * @return (Tab*) or NULL when it is gone
 */
static Tab* its_tab(const Win* w) {
    for (size_t i = 0; i < w->tabs.n; i++)
        if (w->tabs.p[i]->id == g.tab)
            return w->tabs.p[i];
    return NULL;
}

/**
 * Return the name of a tab: its title, or its address.
 * @param t (const Tab*) or NULL
 * @return (Str)
 */
static Str name_of(const Tab* t) {
    return !t ? S("This page") : str_cut(str_c(t->title && *t->title ? t->title : t->url), 80);
}

/**
 * Lay the notice out over the page it is about.
 * @param w (Win*)
 * @param t (const Tab*)
 * @return (void)
 */
static void place_notice(Win* w, const Tab* t) {
    const Rect over = mirror_rect(w, chrome_layer_rect(w, win_layer(t)));
    const f32 wide  = MIN(CARD_W, over.w - 16);
    g.card =
        (Rect){roundf(over.x + (over.w - wide) / 2), over.y + MIN(40, over.h / 8), wide, CARD_H};
    f32 x = g.card.x + g.card.w - PAD;
    for (int i = 0; i < B__N; i++) {
        const f32 size = ceilf(ui_text_w(str_c(words[i]), T_TAB_ON)) + 32;
        g.button[i]    = (Rect){x - size, g.card.y + g.card.h - PAD - 30, size, 30};
        x -= size + 8;
    }
}

/**
 * Tell which button is at a point.
 * @param x (f32)
 * @param y (f32)
 * @return (int) or B_NONE
 */
static int button_at(f32 x, f32 y) {
    for (int i = 0; i < B__N; i++)
        if (in(g.button[i], x, y))
            return i;
    return B_NONE;
}

/**
 * Return all that is drawn of the notice in a window.
 * @param w (const Win*)
 * @return (Rect) empty when it is not shown there
 */
Rect stuck_drawn(const Win* w) { return g.w == w && w ? grow(g.card, 28) : (Rect){0}; }

/**
 * Tell whether the notice is on screen.
 * @return (bool)
 */
bool stuck_shown(void) { return g.w != NULL; }

/**
 * Show the notice about a tab.
 * @param t (Tab*)
 * @return (void)
 */
static void show(Tab* t) {
    Win* w = t->win;
    g.w    = w;
    g.tab  = t->id;
    g.hot = g.down = B_NONE;
    g.sel          = B_WAIT;
    place_notice(w, t);
    access_say(w, tr("%.*s is not responding. Return waits for it, Escape stops it"),
               STR_ARG(name_of(t)));
    pointer_back(w);
    plat_cursor(w, CUR_DEFAULT);
    plat_paint_layer(w, L_STUCK);
}

/**
 * Take the notice away, and let the browser see what was typed meanwhile.
 * @return (void)
 */
static void hide(void) {
    if (!g.w)
        return;
    Win* w = g.w;
    g.w    = NULL;
    plat_paint_layer(w, L_STUCK);
}

/**
 * Take the notice away when the page is through by itself, or its window is gone.
 * @return (void)
 */
void stuck_over(void) {
    if (!g.w)
        return;
    Win* w = g.w;
    g.w    = NULL;
    plat_stuck_end();
    for (size_t i = 0; i < app.wins.n; i++)
        if (app.wins.p[i] == w)
            win_dirty(w, DIRTY(L_STUCK));
}

/**
 * Load the page again that was stopped, if it is still what the tab shows.
 * @param w (Win*)
 * @return (void)
 */
static void again(Win* w) {
    Tab* t = its_tab(w);
    if (!t)
        return;
    if (t != win_tab(w))
        win_select(w, tabs_find(w, t));
    win_command(w, CMD_RELOAD);
}

/**
 * Say that a page was stopped, with a way to have it back.
 * @param t (Tab*)
 * @return (int) STUCK_STOP
 */
static int stop(Tab* t) {
    Buf b = {0};
    buf_printf(&b, tr("Stopped “%.*s”"), STR_ARG(str_cut(name_of(t), 48)));
    buf_putc(&b, 0);
    g.tab = t->id;
    win_toast_call(t->win, b.p, "Reload", again);
    buf_free(&b);
    return STUCK_STOP;
}

/**
 * Answer the engine about a page that has kept the thread for a while; see BrowserConfig.stuck.
 * @param p (Page*)
 * @param ms (f64)
 * @return (int) STUCK_
 */
int app_stuck(Page* p, f64 ms) {
    Tab* t = shown_tab(p);
    if (!t || (drive_file && !drive_stuck(NULL)))
        return STUCK_USUAL;
    if (!g.w) {
        const int waits = plat_user_waits();
        if (waits == WAITS_TO_LEAVE)
            return stop(t);
        if (!drive_file && ms < (waits ? SHOW_SOON_MS : SHOW_MS))
            return STUCK_GO_ON;
        show(t);
    }
    const int say = drive_file ? drive_stuck(g.w) : plat_stuck_turn(g.w);
    if (say == STUCK_GO_ON)
        return say;
    hide();
    plat_stuck_end();
    return say == STUCK_STOP ? stop(t) : say;
}

/**
 * Tell what a button stands for.
 * @param i (int)
 * @return (int) STUCK_
 */
static int answer(int i) {
    return i == B_WAIT ? STUCK_WAIT : i == B_STOP ? STUCK_STOP : STUCK_GO_ON;
}

/**
 * Handle the pointer while the notice is shown.
 * @param w (Win*) it is in
 * @param what (int) 0 when it moved, 1 when the button went down, -1 when it came up
 * @param x (f32)
 * @param y (f32)
 * @param leave (bool*) set when the press is for the window, which can only have it afterwards
 * @return (int) STUCK_
 */
int stuck_pointer(Win* w, int what, f32 x, f32 y, bool* leave) {
    const int i = w == g.w ? button_at(mirror_x(w, x), y) : B_NONE, was = g.down;
    if (i != g.hot || what) {
        g.hot  = i;
        g.down = what > 0 ? i : what < 0 ? B_NONE : g.down;
        plat_paint_layer(g.w, L_STUCK);
    }
    if (what < 0 && was == i && i != B_NONE)
        return answer(i);
    const u8 on = what > 0 && !(w == g.w && in(g.card, mirror_x(w, x), y))
                      ? chrome_hit(w, mirror_x(w, x), y).kind
                      : H_PAGE;
    *leave      = on != H_PAGE && on != H_NONE && on != H_TOAST && on != H_CHROME;
    return *leave ? STUCK_STOP : STUCK_GO_ON;
}

/**
 * Handle a key while the notice is shown.
 * @param k (int) a StuckKey
 * @return (int) STUCK_
 */
int stuck_key(int k) {
    if (k == SK_STOP)
        return STUCK_STOP;
    if (k == SK_PRESS)
        return answer(g.sel);
    g.sel = !g.sel;
    plat_paint_layer(g.w, L_STUCK);
    return STUCK_GO_ON;
}

/**
 * Draw the notice.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void stuck_paint(Win* w, Canvas* c, const Theme* t) {
    if (g.w != w)
        return;
    const Rect r = g.card;
    const f32 px = 1 / w->dpr, x = r.x + PAD, room = r.w - 2 * PAD;
    paint_card(c, t, r, 12, px);
    Buf b = {0};
    buf_puts(&b, name_of(its_tab(w)));
    f32 name =
        MIN(ui_text_w(buf_str(&b), T_BOLD), room - ui_text_w(S(" is not responding"), T_BOLD));
    ui_text(c, (Rect){x, r.y + 14, name, 20}, buf_str(&b), T_BOLD, t->text, TX_FADE);
    ui_text(c, (Rect){x + name, r.y + 14, room - name, 20}, S(" is not responding"), T_BOLD,
            t->text, TX_CLIP);
    buf_free(&b);
    ui_text(c, (Rect){x, r.y + 35, room, 18}, S("You can wait, or stop it to use other tabs."),
            T_BODY, t->dim, TX_FADE);
    for (int i = 0; i < B__N; i++) {
        const Rect k = g.button[i];
        if (i == B_WAIT)
            ui_rrect(c, k, 7, t->fill);
        else
            paint_quiet(c, t, k, px);
        if (g.hot == i)
            ui_rrect(c, k, 7, g.down == i ? t->press : t->hover);
        if (g.sel == i && (app.voiceover || app.all_keys || i != B_WAIT))
            ui_border(c, grow(k, 2.5f), 9, 2, t->accent);
        ui_text(c, k, str_c(words[i]), T_TAB_ON, i == B_WAIT ? t->on_accent : t->text, TX_CENTER);
    }
}
