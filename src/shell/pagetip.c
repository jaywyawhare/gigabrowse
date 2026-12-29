#include "kit.h"
#include "window_priv.h"
#include "mirror.h"

enum { LINES = 12, LINE = 17, PAD_X = 9, PAD_Y = 6, WIDTH = 340 };

/**
 * PageHost.tip: remember the title of what the mouse is on, and begin to wait anew.
 * @param ud (void*) Tab*
 * @param s (Str)
 * @return (void)
 */
void pagetip_host(void* ud, Str s) {
    Tab* t = ud;
    free(t->tip);
    t->tip = s.n ? str_dupz(s) : NULL;
    Win* w = t->win;
    if (!w || tab_under(w, w->hover) != t)
        return;
    if (w->tip_on)
        win_dirty(w, DIRTY(L_TIP));
    w->tip_on  = false;
    w->hover_t = now_ms();
    plat_wake();
}

/**
 * Return the title of what the mouse is on in a page.
 * @param w (Win*)
 * @return (Str) empty when there is none, or the mouse is not on a page
 */
Str pagetip_text(Win* w) {
    const Tab* t = w->page_down ? NULL : tab_under(w, w->hover);
    return t && t->tip ? str_c(t->tip) : S("");
}

/**
 * Return how wide a line may be: the same for the layout and the picture, or they break apart.
 * @param w (Win*) with the mouse on a page
 * @return (f32)
 */
static f32 room_for(Win* w) {
    return MIN(WIDTH, chrome_layer_rect(w, win_layer(tab_under(w, w->hover))).w - 12 - 2 * PAD_X);
}

/**
 * Break the title into the lines that show.
 * @param s (Str)
 * @param width (f32)
 * @param out (Str*) room for LINES
 * @return (int)
 */
static int lines_of(Str s, f32 width, Str* out) {
    int n = 0;
    while (s.n && n < LINES) {
        const ptrdiff_t end = str_find_ch(s, '\n');
        const size_t at     = end < 0 ? s.n : (size_t)end;
        const Str line      = str_trim(str_sub(s, 0, at));
        if (line.n)
            n += ui_wrap(line, T_SMALL, width, LINES - n, out + n);
        else
            out[n++] = S("");
        s = str_sub(s, at + 1, s.n);
    }
    return n;
}

/**
 * Return where the title lies: below the mouse, or above it where there is no room.
 * @param w (Win*)
 * @return (Rect) empty when it does not show
 */
Rect pagetip_rect(Win* w) {
    const Str s = w->tip_on ? pagetip_text(w) : S("");
    if (!s.n)
        return (Rect){0};
    const Rect p   = mirror_rect(w, chrome_layer_rect(w, win_layer(tab_under(w, w->hover))));
    const f32 room = room_for(w);
    Str line[LINES];
    f32 wide    = 0;
    const int n = room < 40 ? 0 : lines_of(s, room, line);
    for (int i = 0; i < n; i++)
        wide = MAX(wide, ui_text_w(line[i], T_SMALL));
    const f32 tw = ceilf(MIN(wide, room)) + 2 * PAD_X, th = (f32)n * LINE + 2 * PAD_Y;
    if (!n || th > p.h - 12)
        return (Rect){0};
    f32 y = w->tip_y + 20;
    if (y + th > p.y + p.h - 6)
        y = MAX(p.y + 6, w->tip_y - th - 8);
    return (Rect){CLAMP(w->tip_x, p.x + 6, p.x + p.w - tw - 6), y, tw, th};
}

/**
 * Draw the title where the layout has put it.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void pagetip_paint(Win* w, Canvas* c, const Theme* t) {
    const Rect r = w->g.tip;
    Str line[LINES];
    const int n = lines_of(pagetip_text(w), room_for(w), line);
    paint_bubble_box(w, c, t, r);
    for (int i = 0; i < n; i++)
        ui_text(c, (Rect){r.x + PAD_X, r.y + PAD_Y + (f32)i * LINE, r.w - 2 * PAD_X + 2, LINE},
                line[i], T_SMALL, t->text, TX_FADE);
}
