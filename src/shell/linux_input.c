#include "links.h"
#include "linux_app.h"
#include "mirror.h"
#include "passkey_ask.h"
#include "picture.h"
#include "window_priv.h"
#include <math.h>

#define NOTCH 50.f
#define CLICK_MS 400.
#define CLICK_FAR 4.f

static VEC(InEvent) queue;
static Mods held;
static bool lending;

static struct {
    long win;
    f32 x, y;
    f32 left_x, left_y;
    f32 vx, vy;
    f64 at, moved;
    bool on;
} glide;

static struct {
    long win;
    int button, n;
    f32 x, y;
    f64 t;
} click;

static f32 pinch = 1;

/**
 * Scale the page while two fingers pinch, following how far they are apart.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void pinch_to(PWin* p, const InEvent* e) {
    if (e->kind == IN_PINCH_END) {
        pinch = 1;
        return;
    }
    if (pinch > 0 && e->dx > 0 && fabsf(e->dx / pinch - 1) > .001f)
        win_zoom_by(p->w, e->dx / pinch);
    if (e->dx > 0)
        pinch = e->dx;
}

static struct {
    bool selects;
    f32 x, y;
} hold;

/**
 * Queue an event; movements that nobody has seen yet become one.
 * @param e (InEvent) whose text now belongs to the queue
 * @return (void)
 */
void in_push(InEvent e) {
    InEvent* last = queue.n ? &vec_last(&queue) : NULL;
    if (last && last->kind == e.kind && last->win == e.win && !last->script) {
        if (e.kind == IN_MOVE || e.kind == IN_SIZE || e.kind == IN_PINCH) {
            *last = e;
            return;
        }
        if ((e.kind == IN_PAN || e.kind == IN_WHEEL) && !memcmp(&e.m, &last->m, sizeof e.m)) {
            e.dx += last->dx;
            e.dy += last->dy;
            *last = e;
            return;
        }
    }
    vec_push(&queue, e);
}

/**
 * Return the modifier keys that are held.
 * @return (Mods)
 */
Mods in_mods(void) { return held; }

/**
 * Tell whether input waits to be handled.
 * @return (bool)
 */
bool in_waiting(void) { return queue.n > 0; }

/**
 * Tell whether a key is a way to leave a page: Escape, F5, Control with W, Q, R or a bracket, or
 * Alt with an arrow. Others, such as copying, must not cost a page its script so soon.
 * @param e (const InEvent*) IN_KEY
 * @return (bool)
 */
static bool leaves(const InEvent* e) {
    enum { EV_ESC = 1, EV_F5 = 63, EV_LEFT = 105, EV_RIGHT = 106 };

    if (e->code == EV_ESC || e->code == EV_F5)
        return true;
    if (e->m.alt && (e->code == EV_LEFT || e->code == EV_RIGHT))
        return true;
    return e->m.ctrl && e->plain[0] && !e->plain[1] && strchr("wqrWQR[]", e->plain[0]);
}

/**
 * Tell whether presses of the user wait in the queue, and whether he wants to leave.
 * @return (int) WAITS_ of engine.h
 */
int in_presses(void) {
    int waits = WAITS_NOT;
    for (size_t i = 0; i < queue.n; i++) {
        const InEvent* e = &queue.p[i];
        if (e->kind == IN_CLOSE || (e->kind == IN_KEY && e->down && !e->script && leaves(e)))
            return WAITS_TO_LEAVE;
        if (e->down && !e->repeat && (e->kind == IN_KEY || e->kind == IN_BUTTON))
            waits = WAITS;
    }
    return waits;
}

/**
 * Tell what a key means for the notice about a stuck page.
 * @param e (const InEvent*) IN_KEY
 * @return (int) a StuckKey, or -1
 */
static int stuck_key_of(const InEvent* e) {
    enum { VK_RETURN = 36, VK_TAB = 48, VK_SPACE = 49, VK_ESC = 53, VK_ENTER = 76, VK_LEFT = 123 };

    const int k = keys_from_evdev(e->code);
    return e->m.ctrl || e->m.alt                              ? -1
           : k == VK_ESC                                      ? SK_STOP
           : k == VK_RETURN || k == VK_ENTER || k == VK_SPACE ? SK_PRESS
           : k == VK_TAB || k == VK_LEFT || k == VK_LEFT + 1  ? SK_NEXT
                                                              : -1;
}

/**
 * Hand what waits in the queue to the notice about a stuck page; what is not for it stays.
 * @return (int) STUCK_
 */
int in_stuck(void) {
    for (size_t i = 0; i < queue.n; i++) {
        const InEvent e = queue.p[i];
        const PWin* p   = pwin_find(e.win);
        int say         = STUCK_GO_ON;
        bool leave = false, mine = false;
        if (e.kind == IN_CLOSE)
            return STUCK_STOP;
        if (e.kind == IN_KEY && e.down && !e.script) {
            const int k = stuck_key_of(&e);
            if (k < 0 && leaves(&e))
                return STUCK_STOP;
            mine = k >= 0;
            say  = mine ? stuck_key(k) : say;
        } else if (p && (e.kind == IN_MOVE || (e.kind == IN_BUTTON && !e.code))) {
            say  = stuck_pointer(p->w, e.kind == IN_MOVE ? 0 : e.down ? 1 : -1, e.x, e.y, &leave);
            mine = !leave;
        }
        if (mine) {
            free(e.text);
            memmove(&queue.p[i], &queue.p[i + 1], (--queue.n - i) * sizeof e);
            i--;
        }
        if (say != STUCK_GO_ON)
            return say;
    }
    return STUCK_GO_ON;
}

/**
 * Take the first event out of the queue.
 * @param out (InEvent*) its text is to be freed
 * @return (bool) false when there is none
 */
static bool take(InEvent* out) {
    if (!queue.n)
        return false;
    *out = queue.p[0];
    memmove(queue.p, queue.p + 1, --queue.n * sizeof *out);
    return true;
}

/**
 * Stop scrolling that goes on by itself.
 * @return (void)
 */
static void glide_stop(void) { memset(&glide, 0, sizeof glide); }

/**
 * Tell whether a window still scrolls by itself.
 * @param p (const PWin*)
 * @return (bool)
 */
bool in_gliding(const PWin* p) { return glide.on && glide.win == p->id; }

/**
 * Scroll on by itself for a frame.
 * @param p (PWin*)
 * @param now (f64)
 * @return (void)
 */
void in_glide(PWin* p, f64 now) {
    if (!in_gliding(p))
        return;
    f32 dt    = (f32)CLAMP(now - glide.at, 1, 50);
    f32 share = 1 - expf(-dt / 32), dx = glide.left_x * share, dy = glide.left_y * share;
    if (fabsf(glide.left_x - dx) + fabsf(glide.left_y - dy) < 1) {
        dx = glide.left_x;
        dy = glide.left_y;
    }
    glide.left_x -= dx;
    glide.left_y -= dy;
    dx += glide.vx * dt;
    dy += glide.vy * dt;
    f32 slow = expf(-dt / 325);
    glide.vx *= slow;
    glide.vy *= slow;
    if (hypotf(glide.vx, glide.vy) < .03f)
        glide.vx = glide.vy = 0;
    glide.at = now;
    f32 x = glide.x, y = glide.y;
    if (glide.left_x == 0 && glide.left_y == 0 && glide.vx == 0 && glide.vy == 0)
        glide_stop();
    if (dx != 0 || dy != 0)
        win_wheel(p->w, x, y, dx, dy, (Mods){0});
}

/**
 * Scroll by notches of a wheel or by fingers on a touchpad.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void scroll(PWin* p, const InEvent* e) {
    f64 now  = now_ms();
    bool pan = e->kind == IN_PAN;
    f32 dx = e->dx, dy = e->dy;
    if (e->m.shift && dx == 0) {
        dx = dy;
        dy = 0;
    }
    if (glide.on && glide.win != p->id)
        glide_stop();
    if (e->m.ctrl || e->m.alt) {
        glide_stop();
        win_wheel(p->w, e->x, e->y, pan ? dx : dx * NOTCH, pan ? dy : dy * NOTCH, e->m);
        return;
    }
    glide.win = p->id;
    glide.x   = e->x;
    glide.y   = e->y;
    if (!pan) {
        if (!glide.on)
            glide.at = now - 8;
        glide.on = true;
        glide.vx = glide.vy = 0;
        glide.left_x += dx * NOTCH;
        glide.left_y += dy * NOTCH;
        return;
    }
    f32 dt = (f32)CLAMP(e->t - glide.moved, 4, 100), k = MIN(1, dt / 40);
    if (glide.on || e->t - glide.moved > 100)
        glide.vx = glide.vy = 0;
    glide.on = false;
    glide.vx += (dx / dt - glide.vx) * k;
    glide.vy += (dy / dt - glide.vy) * k;
    glide.moved = e->t;
    win_wheel(p->w, e->x, e->y, dx, dy, e->m);
}

/**
 * Let what the fingers moved go on when they are lifted in motion.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void scroll_on(PWin* p, const InEvent* e) {
    if (glide.on || glide.win != p->id)
        return;
    glide.on = e->t - glide.moved < 60 && hypotf(glide.vx, glide.vy) > .15f;
    glide.at = now_ms();
}

/**
 * Hand a mouse event of a script to its window.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void script_mouse(PWin* p, const InEvent* e) {
    f32 sx = p->frame.x + e->x, sy = p->frame.y + e->y;
    int button = e->code == DRV_RIGHT_DOWN || e->code == DRV_RIGHT_UP ? 2 : 0;
    if (e->code == DRV_DOWN || e->code == DRV_RIGHT_DOWN)
        win_mouse_down(p->w, e->x, e->y, button, e->clicks, e->m, sx, sy);
    else if (e->code == DRV_UP || e->code == DRV_RIGHT_UP)
        win_mouse_up(p->w, e->x, e->y, button, e->clicks, e->m, sx, sy);
    else
        win_mouse_move(p->w, e->x, e->y, e->m, sx, sy);
}

/**
 * Tell which press of how many in a row this one is.
 * @param e (const InEvent*)
 * @return (int)
 */
static int count_click(const InEvent* e) {
    bool again   = click.win == e->win && click.button == e->code && e->t - click.t < CLICK_MS &&
                   fabsf(e->x - click.x) < CLICK_FAR && fabsf(e->y - click.y) < CLICK_FAR;
    click.n      = again ? click.n + 1 : 1;
    click.win    = e->win;
    click.button = e->code;
    click.x      = e->x;
    click.y      = e->y;
    click.t      = e->t;
    return click.n;
}

/**
 * Append the selected text of a page.
 * @param pg (Page*)
 * @param out (Buf*)
 * @return (void)
 */
static void page_selected(Page* pg, Buf* out) {
    DomPoint a, b;
    page_selection(pg, &a, &b);
    if (a.node && b.node && (a.node != b.node || a.off != b.off))
        page_selection_text(pg, a, b, out);
}

/**
 * Append what is selected in a window, in a field of ours or in the page.
 * @param w (Win*)
 * @param out (Buf*)
 * @return (void)
 */
static void all_selected(Win* w, Buf* out) {
    TextField* f = win_field(w);
    Tab* t       = win_tab(w);
    if (f)
        buf_puts(out, field_selection(f));
    else if (t && t->page)
        page_selected(page_with_focus(t->page) ? page_with_focus(t->page) : t->page, out);
}

/**
 * Offer what is selected to the middle button of all applications.
 * @param w (Win*)
 * @return (void)
 */
static void own_selection(Win* w) {
    if (!g_screen || app.in_page)
        return;
    Buf b = {0};
    all_selected(w, &b);
    if (str_trim(buf_str(&b)).n && b.n < 8 << 20)
        g_screen->own(true, buf_str(&b), false);
    buf_free(&b);
}

/**
 * Put what is selected anywhere where the middle button was pressed, if one can type there.
 * @param w (Win*)
 * @return (void)
 */
static void paste_selection(Win* w) {
    Tab* t     = win_tab(w);
    Page* page = t && t->page ? page_with_focus(t->page) : NULL;
    bool here  = win_field(w) || (page && page_focused(page) && w->cursor == CUR_TEXT);
    Buf b      = {0};
    if (here && g_screen && g_screen->read(true, &b) && b.n)
        win_insert_text(w, buf_str(&b));
    buf_free(&b);
}

/**
 * Handle a press or release of a mouse button.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void button(PWin* p, const InEvent* e) {
    Win* w  = p->w;
    long id = p->id;
    f32 sx = p->frame.x + e->x, sy = p->frame.y + e->y;
    glide_stop();
    if (!e->down) {
        win_mouse_up(w, e->x, e->y, e->code, click.n, e->m, sx, sy);
        if (pwin_find(id) && e->code == 0)
            own_selection(w);
        return;
    }
    int n = count_click(e), edges = deco_edge(p, e->x, e->y);
    if (e->code == 0 && edges && g_screen) {
        g_screen->resize(p, edges);
        return;
    }
    win_mouse_down(w, e->x, e->y, e->code, n, e->m, sx, sy);
    if (!pwin_find(id))
        return;
    if (e->code == 1)
        paste_selection(w);
    else if (e->code == 2 && w->hover.kind == H_TITLEBAR)
        window_menu(w, mirror_x(w, e->x), e->y);
}

/**
 * Press and release the button that opens the menu of what is there.
 * @param p (PWin*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void press_right(PWin* p, f32 x, f32 y) {
    const long id = p->id;
    win_mouse_down(p->w, x, y, 2, 1, held, p->frame.x + x, p->frame.y + y);
    if (pwin_find(id))
        win_mouse_up(p->w, x, y, 2, 1, held, p->frame.x + x, p->frame.y + y);
}

/**
 * Select the word below a finger, with the button held.
 * @param p (PWin*) hold.x is changed to where the word is
 * @return (void)
 */
static void select_word(PWin* p) {
    static const f32 beside[] = {0, 9, -9};
    const long id             = p->id;
    const f32 x = hold.x, y = hold.y, sy = p->frame.y + y;
    for (size_t i = 0; i < ARRAY_LEN(beside); i++) {
        Buf b        = {0};
        hold.x       = x + beside[i];
        const f32 sx = p->frame.x + hold.x;
        win_mouse_down(p->w, hold.x, y, 0, 1, held, sx, sy);
        win_mouse_up(p->w, hold.x, y, 0, 1, held, sx, sy);
        if (!pwin_find(id))
            return;
        win_mouse_down(p->w, hold.x, y, 0, 2, held, sx, sy);
        all_selected(p->w, &b);
        const bool some = str_trim(buf_str(&b)).n > 0 || win_field(p->w);
        buf_free(&b);
        if (some || i + 1 == ARRAY_LEN(beside))
            return;
        win_mouse_up(p->w, hold.x, y, 0, 2, held, sx, sy);
    }
}

/**
 * Do what a finger that rests is for: over text it selects a word, and more when it moves on; the
 * menu comes when it is lifted.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void held_down(PWin* p, const InEvent* e) {
    Win* w        = p->w;
    const long id = p->id;
    const f32 sx = p->frame.x + e->x, sy = p->frame.y + e->y;
    if (e->kind == IN_HOLD) {
        glide_stop();
        hold.selects = false;
        win_mouse_move(w, e->x, e->y, e->m, sx, sy);
        if (!pwin_find(id))
            return;
        Tab* under       = win_tab(w);
        const bool paged = w->hover.kind == H_PAGE && under && under->page;
        const int now    = paged ? page_cursor_now(under->page) : -1;
        if (!pwin_find(id))
            return;
        hold.selects = (now < 0 ? w->cursor : now) == CUR_TEXT;
        hold.x       = e->x;
        hold.y       = e->y;
        if (!hold.selects || phone_selected_at(w, e->x, e->y)) {
            hold.selects = false;
            press_right(p, e->x, e->y);
            return;
        }
        select_word(p);
        return;
    }
    if (!hold.selects)
        return;
    if (e->kind == IN_HOLD_MOVE) {
        win_mouse_move(w, e->x, e->y, e->m, sx, sy);
        return;
    }
    hold.selects = false;
    win_mouse_up(w, e->x, e->y, 0, 2, e->m, sx, sy);
    if (e->kind == IN_HOLD_END && pwin_find(id)) {
        Tab* t = win_tab(w);
        Rect a, f;
        if (win_phone(w) && t && t->page && page_selection_ends(t->page, &a, &f))
            win_grips_show(w, true);
        else
            press_right(p, hold.x, hold.y);
    }
}

/**
 * Tell whether something is over the page, or in its place, that Escape ends.
 * @param w (const Win*)
 * @param t (const Tab*) its tab or NULL
 * @return (bool)
 */
static bool escapes(const Win* w, const Tab* t) {
    return w->focus == FOCUS_ADDR || w->focus == FOCUS_SITE || w->focus == FOCUS_FOLDER ||
           w->find_open || w->peek || w->permit.on || w->bare.on || w->fullscreen || w->lock ||
           (t && t->print) || picture_covers(w) || boost_covers(w) || passkey_shown(w) ||
           stuck_shown();
}

/**
 * Go one step back, as the key or the gesture of the system asks: from what lies over the page,
 * then in the history of the tab, then out of the browser.
 * @param p (PWin*)
 * @return (void)
 */
static void go_back(PWin* p) {
    enum { VK_ESCAPE = 53 };

    Win* w       = p->w;
    const Tab* t = win_tab(w);
    bool unused;
    if (escapes(w, t)) {
        const KeyIn k = {.vk = VK_ESCAPE, .text = S("\x1b"), .plain = S("\x1b")};
        const long id = p->id;
        keys_down(w, &k);
        if (pwin_find(id))
            keys_up(w, &k);
    } else if (w->side_open || w->dl_open) {
        w->side_open = w->side_held = w->dl_open = false;
        win_dirty(w, DIRTY_UI);
    } else if (t && t->page && page_drop_popup(t->page))
        plat_wake();
    else if (win_command_enabled(w, CMD_BACK, &unused))
        win_command(w, CMD_BACK);
    else if (t && t->opener && w->tabs.n > 1)
        win_command(w, CMD_CLOSE_TAB);
    else if (pwin_count() > 1 && w->owner != app_home())
        in_push((InEvent){.kind = IN_CLOSE, .win = p->id});
    else if (g_screen)
        g_screen->state(p, WS_MINIMIZE, true);
}

/**
 * Hand a drag of a link, a picture or text to other programs once it has left the window.
 * @param p (PWin*)
 * @return (bool) whether it was handed over
 */
static bool lend_page(PWin* p) {
    Tab* t   = win_tab(p->w);
    Buf text = {0};
    bool uris, ok;
    if (lending || !g_screen || !g_screen->lend || !p->w->page_down || !t || !t->page ||
        !page_drags(t->page) || !page_dragged_text(t->page, &text) || !text.n) {
        buf_free(&text);
        return false;
    }
    uris    = str_find(buf_str(&text), S("://")) >= 0;
    lending = true;
    ok      = g_screen->lend(p, buf_str(&text), uris);
    lending = false;
    buf_free(&text);
    PG(page_drag_stop(t->page));
    p->w->buttons   = 0;
    p->w->page_down = false;
    return ok;
}

/**
 * Handle a movement of the pointer.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void move(PWin* p, const InEvent* e) {
    bool drags = p->w->buttons || p->w->press.kind;
    int edges  = drags ? 0 : deco_edge(p, e->x, e->y);
    if (p->w->page_down && (e->x < 0 || e->y < 0 || e->x >= p->w->w || e->y >= p->w->h) &&
        lend_page(p))
        return;
    if (edges) {
        win_mouse_leave(p->w);
        plat_cursor(p->w, deco_cursor(edges));
        return;
    }
    win_mouse_move(p->w, e->x, e->y, e->m, p->frame.x + e->x, p->frame.y + e->y);
}

/**
 * Return the bit of a modifier key in Mods as a pointer, or NULL for another key.
 * @param vk (int)
 * @param m (Mods*)
 * @return (bool*)
 */
static bool* mod_of(int vk, Mods* m) {
    return vk == 56 || vk == 60   ? &m->shift
           : vk == 59 || vk == 62 ? &m->ctrl
           : vk == 58 || vk == 61 ? &m->alt
           : vk == 54 || vk == 55 ? &m->meta
                                  : NULL;
}

/**
 * Type what a key writes that has no place of ours, as a virtual keyboard's may have none.
 * @param p (PWin*)
 * @param e (const InEvent*) IN_KEY
 * @return (void)
 */
static void type_unplaced(PWin* p, const InEvent* e) {
    const char* t = e->text ? e->text : "";
    if (e->down && !e->m.ctrl && !e->m.meta && (u8)*t >= ' ' && *t != 127)
        in_push((InEvent){.kind = IN_COMMIT, .win = p->id, .text = str_dupz(str_c(t))});
}

/**
 * Handle a press or release of a key.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void key(PWin* p, const InEvent* e) {
    KeyIn k = {.vk     = e->script ? e->code : keys_from_evdev(e->code),
               .m      = e->m,
               .text   = str_c(e->text ? e->text : ""),
               .plain  = str_c(e->plain),
               .repeat = e->repeat};
    if (k.vk < 0) {
        type_unplaced(p, e);
        return;
    }
    if (e->level3 && k.vk == 61)
        k.vk = VK_ALT_GRAPH;
    Mods after = e->script ? e->m : held;
    bool* mod  = mod_of(k.vk, &after);
    if (mod || k.vk == VK_ALT_GRAPH) {
        if (mod)
            *mod = e->down;
        if (!e->script)
            held = after;
        keys_changed(p->w, k.vk, after, e->down);
        return;
    }
    long id = p->id;
    glide_stop();
    if (e->down && k.vk == 109 && !k.m.ctrl && !k.m.alt && !k.m.shift && !k.m.meta) {
        caption_menu(p->w);
        return;
    }
    if (e->down)
        keys_down(p->w, &k);
    if ((!e->down || e->script) && pwin_find(id))
        keys_up(p->w, &k);
    if (e->down && k.m.shift && pwin_find(id) && k.vk >= 115)
        own_selection(p->w);
}

/**
 * Take text of an input method.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void composed(PWin* p, const InEvent* e) {
    Str s = str_c(e->text ? e->text : "");
    if (e->kind == IN_COMMIT) {
        p->marked = false;
        if (s.n)
            win_insert_text(p->w, s);
    } else if (s.n || p->marked) {
        u32 n     = (u32)s.n;
        p->marked = s.n > 0;
        win_mark_text(p->w, s, MIN((u32)MAX(e->code, 0), n), MIN((u32)MAX(e->clicks, 0), n));
    }
    if (!s.n && e->kind == IN_COMMIT)
        win_mark_text(p->w, s, 0, 0);
}

typedef VEC(Str) Paths;

/**
 * Turn a list of file addresses into paths.
 * @param list (Str) one on a line, as text/uri-list
 * @param out (Paths*) malloc'd ones
 * @param other (Str*) the first address that is no file
 * @return (void)
 */
static void uri_paths(Str list, Paths* out, Str* other) {
    while (list.n && out->n < 1000) {
        ptrdiff_t end = str_find(list, S("\n"));
        Str one       = str_trim(end < 0 ? list : str_sub(list, 0, (size_t)end));
        list          = end < 0 ? S("") : str_sub(list, (size_t)end + 1, list.n);
        if (!one.n || one.p[0] == '#')
            continue;
        if (!str_starts(one, S("file://"))) {
            *other = other->n ? *other : one;
            continue;
        }
        one           = str_sub(one, 7, one.n);
        ptrdiff_t dir = str_find(one, S("/"));
        Buf b         = {0};
        url_percent_decode(dir < 0 ? S("") : str_sub(one, (size_t)dir, one.n), &b);
        size_t n = b.n;
        buf_putc(&b, 0);
        if (n && strlen(b.p) == n)
            vec_push(out, str_n(b.p, n));
        else
            buf_free(&b);
    }
}

/**
 * Show what a drag from another application would do here, or do it.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void dragged(PWin* p, const InEvent* e) {
    if (e->kind == IN_DRAG_END) {
        win_drag_over(p->w, 0, 0, NULL, 0, S(""), true);
        return;
    }
    Paths paths = {0};
    Str text = str_c(e->text ? e->text : ""), url = S("");
    if (e->code == 1) {
        uri_paths(text, &paths, &url);
        text = url;
    }
    text = str_sub(text, 0, MIN(text.n, (size_t)8192));
    if (e->kind == IN_DRAG)
        win_drag_over(p->w, e->x, e->y, paths.p, (int)paths.n, text, false);
    else if (paths.n || text.n)
        win_drop(p->w, e->x, e->y, paths.p, (int)paths.n, text);
    for (size_t i = 0; i < paths.n; i++)
        free((char*)paths.p[i].p);
    vec_free(&paths);
}

/**
 * Follow a change of a window: its size, the keyboard, or its end.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (void)
 */
static void changed(PWin* p, const InEvent* e) {
    Win* w = p->w;
    if (e->kind == IN_CLOSE) {
        if (pwin_count() == 1)
            plat_quit();
        else if (win_may_end(w))
            plat_window_close(w);
    } else if (e->kind == IN_FOCUS) {
        if (!e->down)
            held = (Mods){0};
        w->cursor = -1;
        win_set_key(w, e->down);
        plat_ax_changed(w);
    } else if (e->script && g_screen && g_screen->size)
        g_screen->size(p, e->x, e->y);
    else {
        p->serial  = e->script ? p->serial : e->code;
        p->frame.w = e->x;
        p->frame.h = e->y;
        p->ready   = true;
        if (e->x != w->w || e->y != w->h || e->dx != w->dpr)
            win_resize(w, e->x, e->y, e->dx);
        app_damage(w, (Rect){0, 0, e->x, e->y});
        if (!app.session_due)
            app.session_due = now_ms() + 1000;
    }
}

/**
 * Give an event to the menu or dialog that is open.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (bool) whether it is not for the window
 */
static bool for_popup(PWin* p, const InEvent* e) {
    if (e->kind > IN_CLOSE)
        return false;
    if (e->kind == IN_BUTTON || e->kind == IN_MOVE)
        ask_mouse(p->w, e);
    else if (e->kind == IN_WHEEL || e->kind == IN_PAN)
        ask_wheel(e->kind == IN_WHEEL ? e->dy * NOTCH : e->dy);
    else if (e->kind == IN_COMMIT)
        ask_text(str_c(e->text ? e->text : ""));
    else if (e->kind == IN_CLOSE || e->kind == IN_BACK)
        ask_cancel();
    else if (e->kind == IN_KEY) {
        KeyIn k    = {.vk     = e->script ? e->code : keys_from_evdev(e->code),
                      .m      = e->m,
                      .text   = str_c(e->text ? e->text : ""),
                      .plain  = str_c(e->plain),
                      .repeat = e->repeat};
        Mods after = held;
        bool* mod  = mod_of(k.vk, &after);
        if (mod) {
            *mod = e->down;
            held = after;
        } else if (e->down)
            ask_key(&k);
    }
    return true;
}

/**
 * Open what a later start of the browser was given.
 * @param text (Str) an address or words to search for; empty for a window
 * @param how (int) an OpenHow
 * @return (void)
 */
static void open_sent(Str text, int how) {
    if (str_starts(text, S("about:")))
        text = S("");
    if (how == OPEN_PRIVATE) {
        open_private(&text, text.n > 0);
        return;
    }
    Buf url = {0};
    Win* w  = text.n && how == OPEN_LINK ? win_main() : NULL;
    if (how == OPEN_LINK && omni_classify(text, app.prof.set.engine, &url) == OMNI_URL) {
        link_arrived(buf_str(&url), S(""));
        if (app.wins.n)
            plat_window_raise(app_front());
    } else {
        w = w ? w : win_new(NULL, !text.n);
        if (text.n)
            open_address(w, text);
        plat_window_raise(w);
    }
    buf_free(&url);
}

/**
 * Do what an event asks for that is for no window.
 * @param e (const InEvent*)
 * @return (bool) false when it is for one
 */
static bool for_all(const InEvent* e) {
    if (e->kind == IN_COMMAND) {
        app_enter(app_ahead());
        win_command(app.wins.n ? app_front() : NULL, e->code);
    } else if (e->kind == IN_MODS)
        held = e->m;
    else if (e->kind == IN_OPEN) {
        app_enter(app_home());
        open_sent(str_c(e->text ? e->text : ""), e->code);
    } else if (e->kind == IN_QUICK) {
        if (!ask_open())
            quick_summon();
    } else
        return false;
    return true;
}

/**
 * Tell whether an event may reach its window while the preview of a printing page waits: presses
 * and scrolling beside that one do not.
 * @param p (const PWin*)
 * @param e (const InEvent*)
 * @return (bool)
 */
static bool print_allows(const PWin* p, const InEvent* e) {
    const bool press = (e->kind == IN_BUTTON && e->down) || e->kind == IN_HOLD;
    return !(press || e->kind == IN_WHEEL || e->kind == IN_PAN) || print_takes(p->w, e->x, e->y);
}

/**
 * Do what only a screen under fingers asks for.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (bool) false when it is something else
 */
static bool for_finger(PWin* p, const InEvent* e) {
    if (e->kind >= IN_HOLD && e->kind <= IN_HOLD_OFF)
        held_down(p, e);
    else if (e->kind == IN_BACK)
        go_back(p);
    else
        return false;
    return true;
}

/**
 * Hold pointer events while a drag is lent to other programs; drops still land.
 * @param p (PWin*)
 * @param e (const InEvent*)
 * @return (bool) whether the event was held
 */
static bool lend_holds(PWin* p, const InEvent* e) {
    if (!lending)
        return false;
    if (e->kind == IN_DRAG || e->kind == IN_DRAG_END || e->kind == IN_DROP)
        dragged(p, e);
    return true;
}

/**
 * Do what an event asks for.
 * @param e (const InEvent*)
 * @return (void)
 */
static void handle(const InEvent* e) {
    if (for_all(e))
        return;
    PWin* p = pwin_find(e->win);
    if (!p)
        return;
    app_enter(p->w->owner);
    if (ask_open() && for_popup(p, e))
        return;
    if (!print_allows(p, e) || for_finger(p, e) || lend_holds(p, e))
        return;
    switch (e->kind) {
    case IN_SCRIPT:
        script_mouse(p, e);
        break;
    case IN_MOVE:
        move(p, e);
        break;
    case IN_LEAVE:
        if (!lend_page(p))
            win_mouse_leave(p->w);
        break;
    case IN_BUTTON:
        button(p, e);
        break;
    case IN_WHEEL:
    case IN_PAN:
        scroll(p, e);
        break;
    case IN_PAN_END:
        scroll_on(p, e);
        break;
    case IN_PINCH:
    case IN_PINCH_END:
        pinch_to(p, e);
        break;
    case IN_KEY:
        key(p, e);
        break;
    case IN_MARK:
    case IN_COMMIT:
        composed(p, e);
        break;
    case IN_DRAG:
    case IN_DRAG_END:
    case IN_DROP:
        dragged(p, e);
        break;
    default:
        changed(p, e);
        break;
    }
}

/**
 * Handle the input that waits, for some milliseconds at most.
 * @return (bool) whether there was any
 */
bool in_run(void) {
    f64 end  = now_ms() + 8;
    bool any = false;
    KEEP_APP;
    InEvent e;
    while (now_ms() < end && take(&e)) {
        any = true;
        handle(&e);
        free(e.text);
    }
    return any;
}

/**
 * Drop what waits.
 * @return (void)
 */
void in_free(void) {
    InEvent e;
    while (take(&e))
        free(e.text);
    vec_free(&queue);
}
