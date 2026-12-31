#include "window_priv.h"
#include "kit.h"
#include "media.h"

#define PLAYER_H 46.f
#define SIDE_PAD 8.f
#define PIP_SHOW_MS 2400
#define PIP_SKIP 10
#define PIP_KEEP_MS 800
#define PIP_SNAP 90.f

static struct {
    Tab* tab;
    Element* el;
    MediaFrame* frame;
    f32 w, h;
    f64 moved_at;
    PipPart hot, held;
    bool inside;
    Rect place;
    f64 place_due;

} pip;

/**
 * Say what the page of a tab has to play, heard or not.
 * @param t (const Tab*)
 * @param in (AvInfo*)
 * @return (bool) false: nothing
 */
static bool page_has_media(const Tab* t, AvInfo* in) {
    bool on = false;
    if (t->page)
        PG(on = page_media_info(tab_web_page(t), in, NULL));
    return on;
}

/**
 * Say all about what a tab plays or could go on with.
 * @param t (const Tab*)
 * @param in (AvInfo*)
 * @return (bool) false: nothing
 */
bool playing_in(const Tab* t, AvInfo* in) { return t->playing && page_has_media(t, in); }

/**
 * Tell whether a tab is to be seen in its window.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool in_sight(const Tab* t) { return t->win && win_layer(t) != L__N; }

/**
 * Return the tab whose media the sidebar offers to control: what plays, else what was paused last,
 * in any window; not what is to be seen in this window anyway.
 * @param w (const Win*)
 * @return (Tab*) or NULL
 */
Tab* player_tab(const Win* w) {
    Tab* best = NULL;
    EACH_TAB(t) {
        if (!t->playing || !t->page || tab_shut(t) || (t->win == w && in_sight(t)))
            continue;
        if (!best || t->playing > best->playing ||
            (t->playing == best->playing && t->play_t > best->play_t))
            best = t;
    }
    return best;
}

/**
 * Redraw what shows the players of all windows.
 * @return (void)
 */
static void player_dirty(void) {
    for (size_t i = 0; i < app.wins.n; i++)
        win_dirty(app.wins.p[i], DIRTY(L_CHROME));
}

/**
 * PageHost.media: something began or stopped playing.
 * @param ud (void*) Tab
 * @return (void)
 */
void player_changed(void* ud) {
    Tab* t = ud;
    AvInfo in;
    if (!t->win)
        return;
    const u8 was  = t->playing;
    const bool on = page_has_media(t, &in) && av_heard(&in);
    t->playing    = !on ? 0 : in.paused ? 1 : 2;
    if (t->playing == 2 && was != 2)
        t->play_t = now_ms();
    if (t->playing || was)
        player_dirty();
    if (pip.tab == t)
        plat_pip_dirty();
    playing_report();
}

/**
 * PageHost.protected_media: say why there is no picture.
 * @param ud (void*) Tab
 * @return (void)
 */
void player_protected(void* ud) {
    const Tab* t = ud;
    if (in_sight(t))
        win_toast(t->win, "This video is protected (DRM) and cannot be played here", 0);
}

/**
 * Have the video or audio of a tab do something.
 * @param t (Tab*)
 * @param e (Element*) NULL: what plays there
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void player_do(Tab* t, Element* e, AvDo what, f64 v) {
    KEEP_APP;
    if (!t->win || !t->page)
        return;
    app_enter(t->win->owner);
    if (e)
        PG(page_player_do(tab_web_page(t), e, what, v));
    else
        PG(page_media_do(tab_web_page(t), what, v));
    plat_wake();
}

/**
 * Place the player at the lower end of the sidebar.
 * @param w (Win*)
 * @param g (Geom*)
 * @param foot (f32) where the last row of the sidebar begins
 * @return (f32) height that it takes from the list of tabs
 */
f32 player_layout(Win* w, Geom* g, f32 foot) {
    memset(g->player, 0, sizeof g->player);
    const Tab* t = player_tab(w);
    if (!t)
        return 0;
    AvInfo in;
    const Rect r = {g->side.x + SIDE_PAD, foot - PLAYER_H, g->side.w - 2 * SIDE_PAD, PLAYER_H - 4};
    f32 x        = r.x + r.w - 4;
    g->player[PL_ROW] = r;
    if (!playing_in(t, &in))
        return PLAYER_H;
    if (in.may_pip && r.w > 150)
        g->player[PL_PIP] = (Rect){x -= 28, r.y + 7, 28, 28};
    g->player[PL_PLAY] = (Rect){x - 28, r.y + 7, 28, 28};
    return PLAYER_H;
}

/**
 * Return what is at a point of the player in the sidebar.
 * @param w (const Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when it is not there
 */
HitId player_hit(const Win* w, f32 x, f32 y) {
    for (int i = PL__N - 1; i >= 0; i--)
        if (in(w->g.player[i], x, y))
            return (HitId){H_PLAYER, i};
    return (HitId){0};
}

/**
 * Append what a control of the player is called.
 * @param w (Win*)
 * @param i (int) PL_
 * @param b (Buf*)
 * @return (void)
 */
void player_name(Win* w, int i, Buf* b) {
    const Tab* t = player_tab(w);
    AvInfo in;
    if (!t || !playing_in(t, &in))
        return;
    if (i == PL_PLAY)
        buf_puts(b, in.paused ? tr_text(S("Play")) : tr_text(S("Pause")));
    else if (i == PL_PIP)
        buf_puts(b, in.pip ? tr_text(S("Close small window")) : tr_text(S("Picture in picture")));
    else {
        buf_puts(b, tr_text(S("Go to the tab that plays: ")));
        buf_puts(b, str_sub(str_c(t->title), 0, 160));
    }
}

/**
 * Draw the player in the sidebar.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void player_paint(Win* w, Canvas* c, const Theme* t) {
    const Rect r = w->g.player[PL_ROW];
    Tab* tab     = rect_empty(r) ? NULL : player_tab(w);
    AvInfo in;
    if (!tab || !playing_in(tab, &in))
        return;
    ui_rrect(c, r, 8, t->hover);
    paint_hot(w, c, t, r, 8, H_PLAYER, PL_ROW);
    tab_find_icon(tab);
    site_icon(c, t, tab->icon, str_c(tab->url), r.x + 18, r.y + r.h / 2, 16);
    const f32 x    = r.x + 34;
    const Rect end = w->g.player[PL_PLAY];
    const f32 wide = (end.w > 0 ? end.x : r.x + r.w) - x - 4;
    const Str name = in.title.n ? in.title : str_c(tab->title);
    Buf from       = {0};
    if (in.artist.n)
        buf_puts(&from, str_sub(in.artist, 0, 120));
    else
        host_text(url_host_of(str_c(tab->url)), wide, &from);
    ui_text(c, (Rect){x, r.y + 5, wide, 16}, str_sub(name, 0, 120), (TextStyle){12, 500, false},
            t->text, TX_FADE);
    ui_text(c, (Rect){x, r.y + 21, wide, 15}, buf_str(&from), (TextStyle){11, 400, false}, t->dim,
            TX_FADE);
    buf_free(&from);
    for (int i = PL_PLAY; i < PL__N; i++) {
        const Rect b = w->g.player[i];
        if (rect_empty(b))
            continue;
        paint_hot(w, c, t, b, 7, H_PLAYER, i);
        ui_icon(c,
                i == PL_PIP ? IC_PIP
                : in.paused ? IC_PLAY
                            : IC_PAUSE,
                b.x + b.w / 2, b.y + b.h / 2, 15, i == PL_PIP && in.pip ? t->accent : t->text);
    }
}

/**
 * Do what a click on the player in the sidebar does.
 * @param w (Win*)
 * @param i (int) PL_
 * @return (void)
 */
void player_click(Win* w, int i) {
    Tab* t = player_tab(w);
    if (!t)
        return;
    if (i == PL_PLAY)
        player_do(t, NULL, AV_TOGGLE, 0);
    else if (i == PL_PIP)
        player_do(t, NULL, AV_PIP, -1);
    else
        player_show(t);
}

/**
 * Show a tab in its window, in front.
 * @param t (Tab*)
 * @return (void)
 */
void player_show(Tab* t) {
    Win* w      = t->win;
    const int i = w ? tabs_find(w, t) : -1;
    if (i < 0)
        return;
    if (w != app.front)
        plat_window_raise(w);
    win_select(w, i);
}

/**
 * Return the tab whose video the command for the small window is about: that in front, else what
 * plays elsewhere.
 * @param w (Win*)
 * @param in (AvInfo*)
 * @return (Tab*) NULL: there is no video for it
 */
static Tab* pip_wish(Win* w, AvInfo* in) {
    Tab* t = win_tab(w);
    if (t && page_has_media(t, in) && in->may_pip)
        return t;
    if (pip.tab && pip.tab->win && playing_in(pip.tab, in))
        return pip.tab;
    t = player_tab(w);
    return t && playing_in(t, in) && in->may_pip ? t : NULL;
}

/**
 * Tell whether there is a video for the small window.
 * @param w (Win*)
 * @return (bool)
 */
bool player_can_pip(Win* w) {
    AvInfo in;
    return pip_wish(w, &in) != NULL;
}

/**
 * Put the video at hand into the small window, or back.
 * @param w (Win*)
 * @return (void)
 */
void player_toggle_pip(Win* w) {
    AvInfo in;
    Tab* t = pip_wish(w, &in);
    if (t)
        player_do(t, NULL, AV_PIP, -1);
}

/**
 * Put a certain video into the small window, if it is still there.
 * @param t (Tab*)
 * @param e (Element*) only compared until it is found
 * @return (void)
 */
void player_pip_of(Tab* t, Element* e) {
    if (t->page && page_media_has(tab_web_page(t), e))
        player_do(t, e, AV_PIP, -1);
}

/**
 * Forget the small window and close it.
 * @return (void)
 */
static void pip_end(void) {
    MediaFrame* f = pip.frame;
    pip.tab       = NULL;
    pip.el        = NULL;
    pip.frame     = NULL;
    pip.inside    = false;
    pip.hot = pip.held = PIP_NONE;
    plat_pip_close();
    media_frame_unref(f);
}

/**
 * Say where the small window begins: where it was left, else at the lower right of the screen.
 * @param f (const MediaFrame*)
 * @return (Rect) width 0: no place is known; the height always fits the picture
 */
static Rect pip_first_place(const MediaFrame* f) {
    Rect r      = app_home()->prof.set.pip;
    const f32 k = f->w > 0 && f->h > 0 ? CLAMP((f32)f->h / (f32)f->w, .06f, 16) : .5625f;
    if (r.w < 100)
        r = (Rect){0, 0, 0, 0};
    f32 w = r.w > 0 ? CLAMP(r.w, 180, 1600) : k > 1 ? 240 : 400;
    r.h   = w * k;
    r.w   = w;
    return r;
}

/**
 * Return the size of the small window for a picture, no larger than the room on the screen.
 * @param w (f32) wanted
 * @param ratio (f32) width to height
 * @param room (Rect)
 * @return (Rect) of that size, at 0, 0
 */
Rect pip_fit(f32 w, f32 ratio, Rect room) {
    const f32 k = MIN(1, MIN(room.w / w, room.h * ratio / w));
    return (Rect){0, 0, w * k, w * k / ratio};
}

/**
 * Bring the small window into the corner that it was dropped near, and in any case onto the screen.
 * @param r (Rect) its place, the origin at a corner of the screen
 * @param screen_w (f32)
 * @param screen_h (f32)
 * @return (Rect)
 */
Rect pip_snap(Rect r, f32 screen_w, f32 screen_h) {
    const f32 right = screen_w - r.w - PIP_EDGE, far = screen_h - r.h - PIP_EDGE;
    const bool nx = fabsf(r.x - PIP_EDGE) < PIP_SNAP || fabsf(r.x - right) < PIP_SNAP;
    const bool ny = fabsf(r.y - PIP_EDGE) < PIP_SNAP || fabsf(r.y - far) < PIP_SNAP;
    if (nx && ny) {
        r.x = fabsf(r.x - PIP_EDGE) < fabsf(r.x - right) ? PIP_EDGE : right;
        r.y = fabsf(r.y - PIP_EDGE) < fabsf(r.y - far) ? PIP_EDGE : far;
    }
    r.x = CLAMP(r.x, 0, MAX(0, screen_w - r.w));
    r.y = CLAMP(r.y, 0, MAX(0, screen_h - r.h));
    return r;
}

/**
 * PageHost.pip: a picture for the small window, or the end of it.
 * @param ud (void*) Tab
 * @param e (Element*)
 * @param f (MediaFrame*) NULL: e goes back into its page
 * @return (void)
 */
void player_pip(void* ud, Element* e, MediaFrame* f) {
    Tab* t = ud;
    if (!f) {
        if (pip.el == e)
            pip_end();
        return;
    }
    if (!t->win)
        return;
    if (pip.el != e) {
        Tab* old      = pip.tab;
        Element* last = pip.el;
        pip_end();
        if (old)
            player_do(old, last, AV_PIP, 0);
        pip.tab      = t;
        pip.el       = e;
        pip.moved_at = now_ms();
        const Rect r = pip_first_place(f);
        pip.w        = r.w;
        pip.h        = r.h;
        plat_pip_open(r, app_home()->prof.set.pip.w >= 100);
    } else if (pip.frame && f->w > 0 && f->h > 0 && (f->w != pip.frame->w || f->h != pip.frame->h))
        plat_pip_shape((f32)f->w / (f32)f->h);
    MediaFrame* was = pip.frame;
    pip.frame       = media_frame_ref(f);
    plat_pip_frame(f);
    media_frame_unref(was);
}

/**
 * The page of a tab goes away.
 * @param t (Tab*)
 * @return (void)
 */
void player_gone(Tab* t) {
    t->playing = 0;
    if (pip.tab == t)
        pip_end();
    playing_gone(t);
}

/**
 * Tell whether a tab has a video in the small window, or plays something that is heard.
 * @param t (Tab*)
 * @return (bool)
 */
bool player_live(Tab* t) {
    bool on = pip.tab == t;
    if (!on && t->playing && t->page)
        PG(on = page_media_live(tab_web_page(t)));
    return on;
}

/**
 * Return where a part of the small window is.
 * @param p (PipPart)
 * @return (Rect)
 */
static Rect pip_rect(PipPart p) {
    const f32 w = pip.w, h = pip.h, k = CLAMP(w / 9, 26, 46), y = (h - k) / 2;
    switch (p) {
    case PIP_CLOSE:
        return (Rect){8, 8, 28, 28};
    case PIP_BACK:
        return (Rect){w - 36, 8, 28, 28};
    case PIP_LESS:
        return (Rect){w / 2 - k * 1.9f, y, k, k};
    case PIP_PLAY:
        return (Rect){(w - k) / 2, y, k, k};
    case PIP_MORE:
        return (Rect){w / 2 + k * .9f, y, k, k};
    case PIP_SEEK:
        return (Rect){12, h - 24, w - 24, 20};
    default:
        return (Rect){0};
    }
}

/**
 * Return what is at a point of the small window.
 * @param x (f32)
 * @param y (f32)
 * @return (PipPart)
 */
static PipPart pip_at(f32 x, f32 y) {
    for (int p = PIP_CLOSE; p < PIP__N; p++)
        if (in(pip_rect((PipPart)p), x, y))
            return (PipPart)p;
    return PIP_NONE;
}

/**
 * Tell whether the buttons on the small window are to be seen; *next: when that ends, or INFINITY.
 * @param next (f64*)
 * @return (bool)
 */
static bool pip_buttons(f64* next) {
    const f64 end = pip.moved_at + PIP_SHOW_MS;
    *next         = pip.inside && !pip.held ? end : INFINITY;
    return pip.held || (pip.inside && now_ms() < end);
}

/**
 * Say what the video in the small window does.
 * @param out (AvInfo*)
 * @return (bool)
 */
static bool pip_info(AvInfo* out) {
    return pip.tab && page_player_info(tab_web_page(pip.tab), pip.el, out);
}

/**
 * Paint what lies over the video in the small window, whose corner is at 0, 0.
 * @param c (Canvas*)
 * @param next (f64*) now_ms() time at which it will look different by itself, or INFINITY
 * @return (void)
 */
void pip_paint(Canvas* c, f64* next) {
    AvInfo in;
    const Color white = {1, 1, 1, 1}, shade = {0, 0, 0, .55f};
    if (!pip.el || !pip_info(&in) || !pip_buttons(next))
        return;
    Paint veil = paint_color((Color){0, 0, 0, .35f});
    canvas_fill_rect(c, (Rect){0, 0, pip.w, pip.h}, &veil);
    static const Icon icons[PIP__N] = {[PIP_CLOSE] = IC_CLOSE, [PIP_BACK] = IC_PIP_BACK};
    for (int p = PIP_CLOSE; p < PIP_SEEK; p++) {
        const Rect r = pip_rect((PipPart)p);
        const f32 cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        if ((p == PIP_LESS || p == PIP_MORE) && in.live)
            continue;
        ui_rrect(c, r, r.w / 2, pip.hot == (PipPart)p ? (Color){.3f, .3f, .3f, .8f} : shade);
        if (p == PIP_LESS || p == PIP_MORE)
            ui_text(c, r,
                    p == PIP_LESS ? S("\xE2\x88\x92"
                                      "10")
                                  : S("+10"),
                    (TextStyle){r.w * .32f, 600, false}, white, TX_CENTER | TX_CLIP);
        else
            ui_icon(c, p == PIP_PLAY ? (in.paused ? IC_PLAY : IC_PAUSE) : icons[p], cx, cy,
                    p == PIP_PLAY ? r.w * .55f : 13, white);
    }
    if (in.live || !isfinite(in.duration) || in.duration <= 0)
        return;
    const Rect r = pip_rect(PIP_SEEK);
    const f32 y = r.y + r.h / 2 - 2, k = (f32)CLAMP(in.time / in.duration, 0, 1) * r.w;
    ui_rrect(c, (Rect){r.x, y, r.w, 4}, 2, (Color){1, 1, 1, .35f});
    ui_rrect(c, (Rect){r.x, y, MAX(k, 4), 4}, 2, white);
    if (pip.hot == PIP_SEEK || pip.held == PIP_SEEK)
        ui_rrect(c, (Rect){r.x + k - 5, y - 3, 10, 10}, 5, white);
}

/**
 * Go to the place in the video that a point of the slider stands for.
 * @param x (f32)
 * @return (void)
 */
static void pip_seek(f32 x) {
    AvInfo in;
    const Rect r = pip_rect(PIP_SEEK);
    if (pip_info(&in) && isfinite(in.duration))
        player_do(pip.tab, pip.el, AV_SEEK, CLAMP((x - r.x) / r.w, 0, 1) * in.duration);
}

/**
 * Do what a button of the small window does.
 * @param p (PipPart)
 * @return (void)
 */
void pip_press(PipPart p) {
    Tab* t = pip.tab;
    KEEP_APP;
    if (!t || !t->win)
        return;
    app_enter(t->win->owner);
    if (p == PIP_PLAY)
        player_do(t, pip.el, AV_TOGGLE, 0);
    else if (p == PIP_LESS || p == PIP_MORE)
        player_do(t, pip.el, AV_SKIP, p == PIP_LESS ? -PIP_SKIP : PIP_SKIP);
    else if (p == PIP_CLOSE) {
        player_do(t, pip.el, AV_PAUSE, 0);
        player_do(t, pip.el, AV_PIP, 0);
    } else if (p == PIP_BACK) {
        player_do(t, pip.el, AV_PIP, 0);
        player_show(t);
    }
}

/**
 * Take what the pointer does on the small window.
 * @param what (PipMouse)
 * @param x (f32)
 * @param y (f32)
 * @return (bool) false: a press on no button, so the window moves with the pointer
 */
bool pip_mouse(PipMouse what, f32 x, f32 y) {
    if (!pip.tab)
        return true;
    const PipPart p = pip_at(x, y);
    pip.inside      = what != PIP_LEAVE;
    pip.hot         = what == PIP_LEAVE ? PIP_NONE : p;
    pip.moved_at    = now_ms();
    plat_pip_dirty();
    if (what == PIP_DOWN) {
        pip.held = p;
        if (p == PIP_SEEK)
            pip_seek(x);
        return p != PIP_NONE;
    }
    if (what == PIP_DRAG && pip.held == PIP_SEEK)
        pip_seek(x);
    if (what == PIP_UP) {
        const PipPart was = pip.held;
        pip.held          = PIP_NONE;
        if (was == p && p != PIP_SEEK && p != PIP_NONE)
            pip_press(p);
    }
    return true;
}

/**
 * The small window was moved or has another size: the page is told, the place is kept.
 * @param r (Rect) in the coordinates of the screen
 * @return (void)
 */
void pip_placed(Rect r) {
    pip.w = r.w;
    pip.h = r.h;
    if (pip.el)
        page_pip_size(tab_web_page(pip.tab), pip.el, (int)r.w, (int)r.h);
    if (pip.tab && pip.tab->win && !pip.tab->win->owner->prof.incognito) {
        pip.place     = r;
        pip.place_due = now_ms() + PIP_KEEP_MS;
    }
    plat_wake();
}

/**
 * Write the place of the small window down once it rests.
 * @param now (f64)
 * @return (f64) when to call again, or INFINITY
 */
f64 player_pump(f64 now) {
    if (pip.tab && tab_shut(pip.tab))
        player_do(pip.tab, NULL, AV_PIP, 0);
    if (playing_told())
        playing_report();
    if (!pip.place_due)
        return INFINITY;
    if (now < pip.place_due)
        return pip.place_due;
    pip.place_due = 0;
    App* home     = app_home();
    if (!memcmp(&home->prof.set.pip, &pip.place, sizeof pip.place))
        return INFINITY;
    KEEP_APP;
    app_enter(home);
    home->prof.set.pip = pip.place;
    profile_save_settings(&home->prof);
    return INFINITY;
}

/**
 * Paint the small window as it is: the video and what lies over it.
 * @param out (Surface*)
 * @param dpr (f32)
 * @return (bool) false: there is none
 */
bool pip_picture(Surface* out, f32 dpr) {
    f64 next;
    if (!pip.tab || !pip.frame || !pip.frame->s)
        return false;
    Canvas* c        = canvas_new(out);
    const Surface* s = pip.frame->s;
    canvas_set_transform(c, (Mat){dpr, 0, 0, dpr, 0, 0});
    canvas_draw_image(c, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, (Rect){0, 0, pip.w, pip.h}, true);
    pip_paint(c, &next);
    canvas_free(c);
    return true;
}

/**
 * Return the size of the small window; empty when there is none.
 * @return (Rect)
 */
Rect pip_size(void) { return pip.tab ? (Rect){0, 0, pip.w, pip.h} : (Rect){0}; }
