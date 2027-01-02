#include "linux_app.h"
#include "media.h"
#include "os.h"
#include "vault.h"
#ifdef __ANDROID__
#include "java_android.h"
#endif
#include <langinfo.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>

#define FRAME_MS (1000. / 60)

const Screen* g_screen;
static bool running, ending;
static f64 pump_at, step_at;
static void (*run_step)(void);
static atomic_bool resting, squeezed;
static bool pumping, stepping;
static volatile sig_atomic_t told_to_end;

/**
 * Find a window by its number.
 * @param id (long)
 * @return (PWin*) NULL when it is gone
 */
PWin* pwin_find(long id) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++) {
            PWin* p = a->wins.p[i]->plat;
            if (p && p->id == id)
                return p;
        }
    }
    return NULL;
}

/**
 * Count the windows, ordinary and private ones.
 * @return (size_t)
 */
size_t pwin_count(void) {
    size_t n = 0;
    EACH_APP(a) n += a->wins.n;
    return n;
}

/**
 * Tell how large the picture of a window is.
 * @param p (const PWin*)
 * @param w (int*) device pixels
 * @param h (int*)
 * @return (void)
 */
void pwin_size(const PWin* p, int* w, int* h) {
    *w = MAX(1, (int)lroundf(p->w->w * p->w->dpr));
    *h = MAX(1, (int)lroundf(p->w->h * p->w->dpr));
}

/**
 * Tell whether the program is about to end.
 * @return (bool)
 */
bool app_ending(void) { return ending || told_to_end; }

/**
 * Have a part of a window shown anew.
 * @param w (Win*)
 * @param r (Rect) window points
 * @return (void)
 */
void app_damage(Win* w, Rect r) {
    PWin* p = w->plat;
    if (p && !rect_empty(r))
        p->damage = rect_empty(p->damage) ? r : rect_union(p->damage, r);
}

/**
 * Put a window together with our own title bar, menu or dialog.
 * @param w (Win*)
 * @param out (Surface*) device pixels
 * @param of (Rect) the part to bring up to date, in window points
 * @return (void)
 */
void app_picture(Win* w, Surface* out, Rect of) {
    PWin* p = w->plat;
    f32 d = w->dpr, x0 = floorf(of.x * d), y0 = floorf(of.y * d);
    Rect part = {x0, y0, ceilf((of.x + of.w) * d) - x0, ceilf((of.y + of.h) * d) - y0};
    layers_compose(w, &p->layers, out, of);
    Canvas* c = canvas_new(out);
    canvas_clip_rect(c, part);
    canvas_set_transform(c, (Mat){d, 0, 0, d, 0, 0});
    deco_paint(p, c);
    if (ask_on(w))
        ask_paint(w, c);
    canvas_free(c);
}

/**
 * Hand the picture of a window to the display server, if it has a place for it.
 * @param p (PWin*)
 * @return (void)
 */
static void present(PWin* p) {
    if (!g_screen || !p->ready || p->waits || rect_empty(p->damage))
        return;
    int pw, ph;
    pwin_size(p, &pw, &ph);
    Frame* f = g_screen->frame(p, pw, ph);
    if (!f)
        return;
    Rect all = {0, 0, p->w->w, p->w->h}, now = rect_intersect(p->damage, all);
    for (int i = 0; i < FRAMES; i++) {
        Frame* k = &p->frames[i];
        if (k->s.px)
            k->stale = rect_empty(k->stale) ? now : rect_union(k->stale, now);
    }
    app_picture(p->w, &f->s, f->stale);
    f->stale  = (Rect){0};
    p->damage = (Rect){0};
    f32 d = p->w->dpr, x0 = floorf(now.x * d), y0 = floorf(now.y * d);
    f32 x1 = MIN(ceilf((now.x + now.w) * d), (f32)pw),
        y1 = MIN(ceilf((now.y + now.h) * d), (f32)ph);
    if (x1 > x0 && y1 > y0)
        g_screen->show(p, f, (Rect){x0, y0, x1 - x0, y1 - y0});
}

/**
 * Return where the user types.
 * @param w (Win*)
 * @return (Rect) window points; empty when nothing takes text
 */
Rect typing_place(Win* w) {
    Rect r;
    Tab* t    = win_tab(w);
    bool here = win_field(w) != NULL;
    if (!here && w->focus == FOCUS_PAGE && t && t->page && !app.in_page && page_layout(t->page))
        here = page_caret_rect(t->page, &r);
    return here ? win_caret_rect(w) : (Rect){0};
}

/**
 * Draw a frame of a window.
 * @param w (Win*)
 * @return (void)
 */
static void tick(Win* w) {
    PWin* p = w->plat;
    Rect damage;
    f64 now = now_ms();
    long id = p->id;
    app_enter(w->owner);
    p->ticked = now;
    in_glide(p, now);
    if (drive_file)
        drive_frame();
    if (!pwin_find(id))
        return;
    if (layers_draw(w, &p->layers, &damage))
        app_damage(w, damage);
    if (g_screen && w->key)
        g_screen->caret(p, typing_place(w), false);
    ax_follow(w);
    app_painted(w);
}

/**
 * Tell whether a window has something to draw.
 * @param w (Win*)
 * @return (bool)
 */
static bool wants(Win* w) {
    return w->plat && (win_wants_frame(w) || drive_wants_frame() || in_gliding(w->plat));
}

/**
 * Draw a frame of every window that wants one.
 * @return (void)
 */
void plat_tick(void) {
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        for (size_t i = 0; i < a->wins.n; i++)
            if (wants(a->wins.p[i]))
                tick(a->wins.p[i]);
    }
}

/**
 * Show what has changed in a window now, not with the next frame.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_flush(Win* w) {
    if (!running || !w->plat)
        return;
    KEEP_APP;
    tick(w);
    if (w->plat)
        present(w->plat);
    app_enter(kept_app);
    if (g_screen)
        g_screen->pump();
}

/**
 * Ask for a run of the event pump; frames are looked for by the loop.
 * @return (void)
 */
void plat_wake(void) { pump_at = 0; }

/**
 * Draw the windows of the App at work whose time has come and show what is drawn.
 * @param next (f64) when the loop goes on anyway
 * @return (f64) when it has to, for the next frame
 */
static f64 draw_windows(f64 next) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w  = app.wins.p[i];
        PWin* p = w->plat;
        if (!p || (g_screen && !p->ready))
            continue;
        if (wants(w) && !p->waits) {
            if (now_ms() - p->ticked >= (p->paced ? 3 : FRAME_MS - .2)) {
                p->paced = false;
                tick(w);
                p = i < app.wins.n && app.wins.p[i] == w ? w->plat : NULL;
            }
            if (p)
                next = MIN(next, p->ticked + FRAME_MS);
        } else
            p->paced = false;
        if (p)
            present(p);
    }
    return next;
}

/**
 * Draw the windows of every App.
 * @param next (f64) when the loop goes on anyway
 * @return (f64) when it has to, for the next frame
 */
static f64 draw_all(f64 next) {
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        next = draw_windows(next);
    }
    return next;
}

/**
 * Sleep until the display server, the network, the desktop or a time asks for something.
 * @param until (f64) now_ms
 * @return (void)
 */
static void rest_until(f64 until) {
    enum { SCREEN, PORTAL, OPEN, AX, PLACE, PLAYING, PADFD, NETS, BELLS = 32, ALL = NETS + BELLS };

    int bells[BELLS];

    struct pollfd f[ALL] = {[SCREEN]  = {g_screen ? g_screen->fd() : -1, POLLIN, 0},
                            [PORTAL]  = {portal_fd(), POLLIN, 0},
                            [OPEN]    = {open_fd(), POLLIN, 0},
                            [AX]      = {ax_fd(), POLLIN, 0},
                            [PLACE]   = {services_fd(), POLLIN, 0},
                            [PLAYING] = {playing_fd(), POLLIN, 0},
                            [PADFD]   = {linux_pads_fd(), POLLIN, 0}};
    const int n          = NETS + apps_bells(bells, BELLS);
    for (int i = NETS; i < n; i++)
        f[i] = (struct pollfd){bells[i - NETS], POLLIN, 0};
    f64 left = CLAMP(until - now_ms(), 0, 1000);
    poll(f, (nfds_t)n, left > 0 ? MAX(1, (int)ceil(left)) : 0);
    for (int i = NETS; i < n; i++)
        if (f[i].revents)
            plat_wake();
    if (f[PORTAL].revents)
        portal_pump();
    if (f[OPEN].revents)
        open_pump();
    if (f[AX].revents)
        ax_pump();
    if (f[PLACE].revents)
        services_pump();
    if (f[PLAYING].revents)
        playing_pump();
    if (f[PADFD].revents)
        linux_pads_pump();
}

/**
 * Note on another thread that memory gets short; the loop looks at it every second at least.
 * @param ud (void*)
 * @return (void)
 */
static void short_of_memory(void* ud) { atomic_store((atomic_bool*)ud, true); }

/**
 * Have tabs give memory back when it has got short.
 * @return (void)
 */
static void release_memory(void) {
    if (!atomic_exchange(&squeezed, false))
        return;
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        sleep_pressure(1);
    }
    plat_wake();
}

/**
 * Signal handler: the desktop ends the session, or the user has pressed Control-C.
 * @param number (int)
 * @return (void)
 */
static void end_signal(int number) { told_to_end = 1; }

/**
 * End without a question, with the session saved.
 * @return (void)
 */
static void end_now(void) {
    app_enter(app_home());
    app_save_session();
    saving_again();
    EACH_APP(a) a->quitting = true;
    ending                  = true;
}

/**
 * Do one round of what is due, then sleep until the next thing is.
 * @param most (f64) ms to sleep at most
 * @return (void)
 */
static void turn(f64 most) {
    KEEP_APP;
    f64 now = now_ms(), next = now + most;
    bool steps = run_step && !atomic_load(&resting);
    if (told_to_end && !ending) {
        end_now();
        return;
    }
    if (g_screen && !g_screen->pump()) {
        fprintf(stderr, "browser: the display is gone\n");
        end_now();
        return;
    }
    if (steps && !stepping && now >= step_at) {
        stepping = true;
        step_at  = now + 4;
        run_step();
        stepping = false;
    }
    if (in_run())
        plat_wake();
    release_memory();
    if (!pumping && now >= pump_at) {
        pumping = true;
        frame_log.pumps++;
        pump_at = INFINITY;
        f64 due = apps_pump(8);
        pump_at = MIN(pump_at, due);
        pumping = false;
    }
    next = draw_all(next);
    if (g_screen) {
        g_screen->pump();
        next = MIN(next, g_screen->due());
    }
    pip_tick();
    next = MIN(next, pip_due());
    next = MIN(next, secret_pump());
    if (steps && !stepping)
        next = MIN(next, step_at);
    if (!pumping)
        next = MIN(next, pump_at);
    rest_until(in_waiting() ? 0 : next);
}

/**
 * Do one round of the loop; dialogs call it too.
 * @return (void)
 */
void app_round(void) { turn(1000); }

/**
 * Do what is due, or wait for it a little: for questions that a script answers.
 * @return (void)
 */
void plat_turn(void) { turn(10); }

/**
 * Tell what the user has done while a page keeps the browser busy: a look at the queue, in which
 * the display server may put more, but nothing of it is handled.
 * @return (int) WAITS_ of engine.h
 */
int plat_user_waits(void) {
    if (!g_screen)
        return drive_waits() ? WAITS_TO_LEAVE : WAITS_NOT;
    g_screen->pump();
    return in_presses();
}

/**
 * Hand the keys and clicks that came to the notice about a stuck page.
 * @param w (Win*)
 * @return (int) STUCK_
 */
int plat_stuck_turn(Win* w) {
    if (!g_screen)
        return STUCK_GO_ON;
    if (!g_screen->pump())
        return STUCK_STOP;
    PWin* p = w->plat;
    if (p)
        present(p);
    return in_stuck();
}

/**
 * Do nothing: what was not for the notice is still in the queue.
 * @return (void)
 */
void plat_stuck_end(void) {}

/**
 * Paint one layer of a window now and show it, also in the middle of a frame.
 * @param w (Win*)
 * @param l (LayerId) none that shows a page
 * @return (void)
 */
void plat_paint_layer(Win* w, LayerId l) {
    PWin* p = w->plat;
    Rect damage;
    if (!p)
        return;
    if (layers_draw_one(w, &p->layers, l, &damage))
        app_damage(w, damage);
    present(p);
    if (g_screen)
        g_screen->pump();
}

/**
 * Handle events until a function says that it is enough.
 * @param going (bool (*)(void))
 * @return (void)
 */
void plat_nest(bool (*going)(void)) {
    const bool was = pumping;
    pumping        = false;
    plat_wake();
    while (running && !app_ending() && going())
        turn(100);
    pumping = was;
    plat_wake();
}

/**
 * Call a function every 4 ms: the script.
 * @param step (void (*)(void))
 * @return (void)
 */
void app_script(void (*step)(void)) { run_step = step; }

/**
 * Stop calling the script, or go on with it; from any thread.
 * @param rest (bool)
 * @return (void)
 */
void app_rest(bool rest) { atomic_store(&resting, rest); }

/**
 * Tell whether a script is running.
 * @return (bool)
 */
bool app_scripted(void) { return run_step != NULL; }

/**
 * Find the display server to use: Wayland, then X11, or none for a script that wants no window.
 * @return (bool) false when there has to be one and is none
 */
static bool find_screen(void) {
#ifdef __ANDROID__
    const Screen* const all[] = {&screen_android};
#else
    const Screen* const all[] = {&screen_wayland, &screen_x11};
#endif
    const char* only = getenv("BROWSER_DISPLAY");
    if (drive_file && getenv("DRIVE_HIDDEN"))
        return true;
    for (size_t i = 0; i < ARRAY_LEN(all) && !g_screen; i++)
        if ((!only || !strcmp(only, all[i]->name)) && all[i]->start())
            g_screen = all[i];
    return g_screen || drive_file;
}

/**
 * Take the window of w from the screen.
 * @param w (Win*)
 * @return (void)
 */
static void drop(Win* w) {
    PWin* p = w->plat;
    if (!p)
        return;
    if (g_screen)
        g_screen->close(p);
    layers_free(&p->layers);
    ax_forget(p);
    free(p);
    w->plat = NULL;
}

/**
 * Take a copied password back before the program ends.
 * @return (void)
 */
static void take_back(void) {
    if (!g_screen || secret_pump() == INFINITY)
        return;
    secret_uncopy();
    for (int i = 0; i < 15 && g_screen->pump(); i++)
        os_sleep(10);
}

/**
 * Run the browser until its user, a script or a command ends it.
 * @return (int) the exit status
 */
int plat_run(void) {
    if (!find_screen()) {
        fprintf(stderr, "browser: no display: neither WAYLAND_DISPLAY nor DISPLAY leads to one\n");
        app_free();
        return 1;
    }
    app.own_frame = true;
    plat_media_init();
    spell_linux_start();
    media_set_silent(drive_file != NULL);
    if (g_screen) {
        portal_start();
        open_start(app.prof.dir);
    }
#ifndef __ANDROID__
    if (!drive_file)
        services_linux();
#endif
    if (!drive_file)
        plat_playing_init();
    const struct sigaction end = {.sa_handler = end_signal, .sa_flags = SA_RESETHAND};
    sigaction(SIGTERM, &end, NULL);
    sigaction(SIGINT, &end, NULL);
    sigaction(SIGHUP, &end, NULL);
    running = true;
    mem_watch(short_of_memory, &squeezed);
    app_begin();
    quick_listen();
    frame_log.launched = now_ms();
    while (!ending && pwin_count())
        app_round();
    take_back();
    running = false;
    mem_watch(NULL, &squeezed);
    open_stop();
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            drop(a->wins.p[i]);
    }
    app_free();
    in_free();
    portal_stop();
    if (g_screen)
        g_screen->stop();
    return 0;
}

/**
 * End the program once the user has agreed; the loop sees to the rest.
 * @return (void)
 */
void plat_quit(void) {
    if (stepping)
        drv_command(CMD_QUIT);
    else if (running && !ask_open() && app_ask_quit())
        ending = true;
}

/**
 * Do nothing: what was written on stderr is all there is.
 * @param busy (bool)
 * @param dir (const char*)
 * @return (void)
 */
void plat_refuse_start(bool busy, const char* dir) {}

/**
 * Create the window of w and show it.
 * @param w (Win*)
 * @param frame (const Rect*) NULL for the default place
 * @return (void)
 */
void plat_window_open(Win* w, const Rect* frame) {
    static long ids;
    if (!running)
        return;
    PWin* p   = xcalloc(1, sizeof *p);
    f32 k     = 24.f * (f32)((pwin_count() - 1) % 8);
    bool good = frame && frame->w >= 300 && frame->h >= 200;
    p->w      = w;
    p->id     = ++ids;
    p->opened = now_ms();
    p->frame =
        good ? *frame : (Rect){40 + k, 40 + k, w->quick ? w->w : 1280, w->quick ? w->h : 860};
    w->plat = p;
    w->key  = false;
    if (g_screen)
        g_screen->open(p, good ? frame : NULL);
    win_resize(w, p->frame.w, p->frame.h, w->dpr > 0 ? w->dpr : 1);
    app_damage(w, (Rect){0, 0, w->w, w->h});
}

/**
 * Close the window of w; w is freed later.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_close(Win* w) {
    PWin* p = w->plat;
    if (p) {
        if (pwin_count() == 1 && !ending) {
            app_save_session();
            ending = true;
            take_back();
        }
        if (ask_on(w))
            ask_cancel();
        drop(w);
    }
    win_free(w);
}

/**
 * Set the title of a window; an empty one shows the application's name.
 * @param w (Win*)
 * @param title (const char*)
 * @return (void)
 */
void plat_window_title(Win* w, const char* title) {
    if (!w->plat || !g_screen)
        return;
    char* t = str_dupz(str_cut(str_c(title && *title ? title : APP_NAME), 200));
    g_screen->title(w->plat, t);
    free(t);
}

/**
 * Store the frame of a window, as large as it is when it is not maximized.
 * @param w (Win*)
 * @param out (Rect*)
 * @return (bool) false without one
 */
bool plat_window_frame(Win* w, Rect* out) {
    PWin* p = w->plat;
    if (!p || w->fullscreen)
        return false;
    *out = p->held ? p->loose : p->frame;
    return true;
}

/**
 * Follow the state that the display server gives a window.
 * @param p (PWin*)
 * @param maximized (bool)
 * @param full (bool)
 * @param tiled (bool)
 * @return (bool) true when the window is as large as it likes again: as p->loose says
 */
bool pwin_state(PWin* p, bool maximized, bool full, bool tiled) {
    const bool was = p->held;
    p->held        = maximized || full || tiled;
    if (p->held && !was)
        p->loose = p->frame;
    if (maximized != p->w->zoomed || full != p->w->fullscreen) {
        p->w->zoomed     = maximized;
        p->w->fullscreen = full;
        win_dirty(p->w, DIRTY_UI);
    }
    return was && !p->held;
}

/**
 * Bring a window to the front.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_raise(Win* w) {
    if (w->plat && g_screen)
        g_screen->state(w->plat, WS_RAISE, true);
}

/**
 * Bring a window to the front after a click on a notification.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_front(Win* w) { plat_window_raise(w); }

/**
 * Do nothing: the loop asks the network of every browser itself.
 * @param watch (void**)
 * @param b (Browser*)
 * @return (void)
 */
void plat_net_watch(void** watch, Browser* b) {}

/**
 * Go to full screen or back.
 * @param w (Win*)
 * @return (void)
 */
void plat_fullscreen(Win* w) {
    PWin* p = w->plat;
    if (p && g_screen) {
        g_screen->state(p, WS_FULLSCREEN, !w->fullscreen);
        return;
    }
    w->fullscreen = !w->fullscreen;
    win_dirty(w, DIRTY_UI);
}

/**
 * Hide the pointer and keep its motion, or let it go; a hidden run needs no display.
 * @param w (Win*)
 * @param on (bool)
 * @return (bool) false when the display cannot keep it
 */
bool plat_hold_pointer(Win* w, bool on) {
    if (drive_asks() || !g_screen)
        return true;
    if (!g_screen->hold)
        return !on;
    return g_screen->hold(w && w->plat ? w->plat : NULL, on);
}

/**
 * Let the display server move the window with the pointer.
 * @param w (Win*)
 * @return (void)
 */
void plat_drag_window(Win* w) {
    if (w->plat && g_screen && !w->fullscreen)
        g_screen->drag(w->plat);
}

/**
 * Fill the screen with a window, or give it its old size back.
 * @param w (Win*)
 * @return (void)
 */
void plat_titlebar_double_click(Win* w) { plat_caption(w, CAPTION_MAX); }

/**
 * Do what a button of the window is for.
 * @param w (Win*)
 * @param button (int) CaptionButton
 * @return (void)
 */
void plat_caption(Win* w, int button) {
    PWin* p = w->plat;
    if (p && button == CAPTION_CLOSE)
        in_push((InEvent){.kind = IN_CLOSE, .win = p->id});
    else if (p && g_screen)
        g_screen->state(p, button == CAPTION_MIN ? WS_MINIMIZE : WS_MAXIMIZE, !w->zoomed);
}

/**
 * Show a cursor given as a CUR_ value of CSS.
 * @param w (Win*)
 * @param css_cursor (int)
 * @return (void)
 */
void plat_cursor(Win* w, int css_cursor) {
    if (w->cursor == css_cursor)
        return;
    w->cursor = css_cursor;
    if (w->plat && g_screen)
        g_screen->cursor(w->plat, css_cursor);
}

/**
 * Lend out the page of a tab as it was painted last, if a layer still has it.
 * @param t (Tab*)
 * @param use (void (*)(Tab*, const Surface*))
 * @return (void)
 */
void plat_last_frame(Tab* t, void (*use)(Tab*, const Surface*)) {
    PWin* p = t->win ? t->win->plat : NULL;
    if (p)
        layers_last_frame(&p->layers, t, use);
}

/**
 * Put a window together as it is on the screen.
 * @param w (Win*)
 * @param out (Surface*) device pixels
 * @return (bool) false when there is no window
 */
bool plat_compose(Win* w, Surface* out) {
    if (!w->plat)
        return false;
    app_picture(w, out, (Rect){0, 0, w->w, w->h});
    return true;
}

static Buf own_clip;

/**
 * Append the text of the clipboard.
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool plat_clip_read(Buf* out) {
    if (g_screen)
        return g_screen->read(false, out);
    buf_puts(out, buf_str(&own_clip));
    return own_clip.n > 0;
}

/**
 * Put a text on the clipboard.
 * @param s (Str)
 * @return (void)
 */
void plat_clip_write(Str s) {
    if (g_screen) {
        secret_replaced();
        g_screen->own(false, s, app.prof.incognito);
        return;
    }
    char* copy = str_dupz(s);
    own_clip.n = 0;
    buf_puts(&own_clip, str_n(copy, s.n));
    free(copy);
}

/**
 * Put a table on the clipboard.
 * @param s (Str)
 * @param html (Str) left out
 * @return (void)
 */
void plat_clip_table(Str s, Str html) { plat_clip_write(s); }

/**
 * Put a picture on the clipboard.
 * @param png (Str)
 * @return (bool) false when nobody can have it
 */
bool plat_clip_picture(Str png) {
    if (!g_screen) {
        own_clip.n = 0;
        buf_puts(&own_clip, png);
        return png.n > 0;
    }
    secret_replaced();
    return g_screen->own_picture && g_screen->own_picture(png, app.prof.incognito);
}

/**
 * Ask with one of the dialogs described at plat_dialog in shell.h.
 * @param w (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int) 1 for the first button
 */
int plat_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                bool* suppress) {
    if (!running)
        return 0;
    if (drive_asks())
        return drive_dialog(kind, msg.n ? msg : str_c(heading), deflt, out, suppress);
    return ask_dialog(w, kind, heading, msg, deflt, out, suppress);
}

/**
 * Show a context menu.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param items (const MenuItem*)
 * @param n (int)
 * @return (int) the id of the chosen item, 0 for none
 */
int plat_menu(Win* w, f32 x, f32 y, const MenuItem* items, int n) {
    if (!running || n <= 0)
        return 0;
    return drive_asks() ? drive_menu(items, n) : ask_menu(w, x, y, items, n);
}

/**
 * Show a context menu with submenus, one after another.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param items (const MenuItem*)
 * @param levels (const u8*)
 * @param n (int)
 * @return (int) the id of the chosen item, 0 for none
 */
int plat_menu_tree(Win* w, f32 x, f32 y, const MenuItem* items, const u8* levels, int n) {
    return menu_steps(w, x, y, items, levels, n);
}

/**
 * Offer to hand the address of a page on.
 * @param w (Win*)
 * @param at (Rect)
 * @param url (Str)
 * @param title (Str)
 * @return (void)
 */
void plat_share(Win* w, Rect at, Str url, Str title) {
    if (g_screen && g_screen->share)
        g_screen->share(url, title);
    else
        share_steps(w, at, url, title);
}

/**
 * Turn what was typed into an absolute path.
 * @param typed (Str)
 * @param out (Buf*) not terminated
 * @return (bool) false when it is none
 */
static bool typed_path(Str typed, Buf* out) {
    typed = str_trim(typed);
    if (str_starts(typed, S("~/")) || str_eq(typed, S("~"))) {
        buf_puts(out, str_c(os_folder(OS_HOME)));
        typed = str_sub(typed, 1, typed.n);
    }
    buf_puts(out, typed);
    return out->n && out->p[0] == '/';
}

/**
 * Let the user choose files or a folder: in the panel of the desktop, else by typing a path.
 * @param w (Win*)
 * @param multiple (bool)
 * @param dirs (bool)
 * @param accept (Str)
 * @param each (void (*)(void*, Str))
 * @param ud (void*)
 * @return (int) how many were chosen
 */
int plat_open_panel(Win* w, bool multiple, bool dirs, Str accept, void (*each)(void*, Str),
                    void* ud) {
    AskFile ask = {false, multiple, dirs};
    if (!running || !w || !w->plat || ask_open())
        return 0;
    if (drive_asks())
        return drive_panel(false, "", each, ud);
#ifdef __ANDROID__
    if (!app_scripted() && java_pick_begin(dirs ? 2 : 0, multiple, accept, NULL)) {
        ask_wait(w, java_pick_ready);
        return java_pick_take(each, ud);
    }
#endif
    int n = app_scripted() ? -1 : portal_choose(w->plat, &ask, "", accept, each, ud);
    if (n >= 0)
        return n;
    Buf typed = {0}, path = {0};
    OsStat st;
    bool ok =
        ask_dialog(w, 2, dirs ? "Open a folder" : "Open a file",
                   str_c(tr("Type its path, or drop it on the window.")), S(""), &typed, NULL) &&
        typed_path(buf_str(&typed), &path);
    if (ok) {
        buf_putc(&path, 0);
        ok = os_stat(path.p, &st) && st.dir == dirs;
        if (ok)
            each(ud, str_c(path.p));
        else
            plat_beep();
    }
    buf_free(&typed);
    buf_free(&path);
    return ok;
}

/**
 * Keep the one path that was chosen.
 * @param ud (void*) a Buf
 * @param path (Str)
 * @return (void)
 */
static void keep_path(void* ud, Str path) {
    Buf* out = ud;
    out->n   = 0;
    buf_puts(out, path);
}

/**
 * Ask where to save a file.
 * @param w (Win*)
 * @param name (const char*) what is offered
 * @param path (Buf*)
 * @return (bool) false when it was cancelled
 */
bool plat_save_panel(Win* w, const char* name, Buf* path) {
    AskFile ask = {true, false, false};
    Buf typed = {0}, first = {0}, got = {0};
    if (!running || !w || !w->plat || ask_open())
        return false;
    if (drive_asks())
        return drive_panel(true, name, keep_path, path) > 0;
#ifdef __ANDROID__
    if (!app_scripted() && java_pick_begin(1, false, S(""), name)) {
        ask_wait(w, java_pick_ready);
        return java_pick_save(path);
    }
#endif
    int n   = app_scripted() ? -1 : portal_choose(w->plat, &ask, name, S(""), keep_path, &got);
    bool ok = n > 0;
    if (n < 0) {
        buf_printf(&first, "%s/%s", os_folder(OS_DOWNLOADS), name);
        ok = ask_dialog(w, 2, "Save as", str_c(tr("The path of the new file:")), buf_str(&first),
                        &typed, NULL) &&
             typed_path(buf_str(&typed), &got);
        buf_putc(&got, 0);
        got.n--;
        if (ok && os_exists(got.p))
            ok = ask_dialog(w, 1, "Replace the file?",
                            str_c(tr("Something with this name is there.")), S(""), NULL, NULL);
    }
    if (ok)
        buf_puts(path, buf_str(&got));
    buf_free(&typed);
    buf_free(&first);
    buf_free(&got);
    return ok;
}

/**
 * Show what can be done with a window, as the menu of a title bar does, and do what is chosen.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void window_menu(Win* w, f32 x, f32 y) {
    enum { MINIMIZE = 1, MAXIMIZE, CLOSE, COMMANDS };

    bool unused;
    const MenuItem items[] = {
        {.title = "Minimize", .id = MINIMIZE},
        {.title = w->zoomed ? "Restore" : "Maximize", .id = MAXIMIZE},
        {0},
        {.title = "New Tab", .id = COMMANDS + CMD_NEW_TAB},
        {.title    = "Reopen Closed Tab",
         .id       = COMMANDS + CMD_REOPEN,
         .disabled = !win_command_enabled(w, CMD_REOPEN, &unused)},
        {0},
        {.title = "Close", .id = CLOSE},
    };
    int id = ask_menu(w, x, y, items, ARRAY_LEN(items));
    if (id >= COMMANDS)
        in_push((InEvent){.kind = IN_COMMAND, .code = id - COMMANDS});
    else if (id)
        plat_caption(w, id == MINIMIZE ? CAPTION_MIN : id == CLOSE ? CAPTION_CLOSE : CAPTION_MAX);
}

/**
 * Wait for the end of a program that was started, so that nothing is left of it.
 * @param arg (void*) an OsChild, freed here
 * @return (void*)
 */
static void* await_child(void* arg) {
    int code;
    while (!os_child_done(arg, 60000, &code)) {
    }
    free(arg);
    return NULL;
}

/**
 * Do nothing: no desktop here asks who sent a file before it runs one.
 * @param path (const char*)
 * @param origin (Str)
 * @return (bool)
 */
bool plat_quarantine(const char* path, Str origin) { return false; }

/**
 * Tell the system that a download has its name, where it keeps a list of files.
 * @param path (const char*)
 * @return (void)
 */
void plat_downloaded(const char* path) {
    if (running && g_screen && g_screen->landed)
        g_screen->landed(path);
}

/**
 * Have the desktop open a file or an address.
 * @param what (const char*)
 * @return (void)
 */
static void open_with_desktop(const char* what) {
    const char* const argv[] = {"xdg-open", what, NULL};
    OsChild* c               = xcalloc(1, sizeof *c);
    if (!os_spawn(argv, false, c)) {
        free(c);
        return;
    }
    os_thread(await_child, c, 0);
}

/**
 * Open a file or a folder with the program that the desktop has for it.
 * @param path (const char*)
 * @return (void)
 */
void plat_open_file(const char* path) {
#ifdef __ANDROID__
    OsStat st;
    if (running && path && os_stat(path, &st) && st.dir)
        java_downloads();
    else if (running && path)
        java_open_file(path);
#else
    if (running && g_screen && g_screen->downloads)
        g_screen->downloads();
    else if (running && path[0] == '/')
        open_with_desktop(path);
#endif
}

/**
 * Get the name of the program that opens an address, as the lists of the desktop say.
 * @param url (const char*)
 * @param name (Buf*)
 * @return (bool) false when there is none
 */
bool plat_program_for(const char* url, Buf* name) {
    if (!running)
        return false;
    if (drive_asks()) {
        buf_puts(name, tr_text(S("Another Program")));
        return !strstr(url, "nobody");
    }
    if (g_screen && g_screen->visitor)
        return g_screen->visitor(url, name);
    const ptrdiff_t end = str_find_ch(str_c(url), ':');
    return end > 0 && desktop_program(str_n(url, (size_t)end), name);
}

/**
 * Open an address in the program that it is for.
 * @param url (const char*) with a scheme, so never taken for an option
 * @return (void)
 */
void plat_open_url(const char* url) {
    if (running && drive_asks())
        printf("outside: %s\n", url);
    else if (running && g_screen && g_screen->visit)
        g_screen->visit(url);
    else if (running && ch_alpha((u8)url[0]))
        open_with_desktop(url);
}

/**
 * Show a file in the file manager, or at least its folder.
 * @param path (const char*)
 * @return (void)
 */
void plat_reveal(const char* path) {
#ifdef __ANDROID__
    if (running)
        java_downloads();
    return;
#endif
    if (!running || portal_show_file(path))
        return;
    const char* end = strrchr(path, '/');
    char* dir       = end ? str_dupz(str_n(path, end > path ? (size_t)(end - path) : 1)) : NULL;
    if (dir)
        plat_open_file(dir);
    free(dir);
}

/**
 * Do nothing: Linux has no such settings, and what other programs keep can be read.
 * @return (void)
 */
void plat_privacy_settings(void) {}

/**
 * Play the alert sound of the desktop.
 * @return (void)
 */
void plat_beep(void) {
    if (g_screen)
        g_screen->beep();
}

/**
 * Tell what program this is.
 * @return (void)
 */
void plat_about(void) {
    Buf b = {0};
    buf_puts(&b, S("Version " APP_VERSION "\n"));
    os_describe(&b);
    if (g_screen && !app.touch)
        buf_printf(&b, "\n%s", !strcmp(g_screen->name, "wayland") ? "Wayland" : "X11");
    if (running && app.wins.n)
        ask_dialog(app_front(), 0, APP_NAME, buf_str(&b), S(""), NULL, NULL);
    buf_free(&b);
}

/**
 * Write the time of day as the locale of the user does.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void plat_time(char* out, size_t cap) {
    struct tm t;
    locale_t l       = newlocale(LC_TIME_MASK, "", (locale_t)0);
    const char* form = l ? nl_langinfo_l(T_FMT, l) : "";
    bool half        = strstr(form, "%r") || strstr(form, "%I") || strstr(form, "%l");
    os_local_time((time_t)(wall_ms() / 1000), &t);
    if (half)
        snprintf(out, cap, "%d:%02d %s", (t.tm_hour + 11) % 12 + 1, t.tm_min,
                 t.tm_hour < 12 ? "AM" : "PM");
    else
        snprintf(out, cap, "%02d:%02d", t.tm_hour, t.tm_min);
    if (l)
        freelocale(l);
}

/**
 * Drop the text of the input method that is not final, as when the focus moves.
 * @param w (Win*)
 * @return (void)
 */
void plat_ime_reset(Win* w) {
    PWin* p = w->plat;
    if (!p)
        return;
    p->marked = false;
    if (g_screen)
        g_screen->caret(p, typing_place(w), true);
}

/**
 * Do nothing: the color around pages is painted with every picture.
 * @param w (Win*)
 * @return (void)
 */
void plat_backdrop(Win* w) {}

/**
 * Repaint all windows after a change of the bookmarks.
 * @return (void)
 */
void plat_marks_changed(void) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            win_dirty(a->wins.p[i], DIRTY_UI);
    }
}

/**
 * Use the light or the dark colors, or those that the desktop asks for.
 * @param pref (int)
 * @return (void)
 */
void plat_apply_theme(int pref) {
    Color accent;
    int dark = portal_dark();
    if (dark < 0 && g_screen && g_screen->dark)
        dark = g_screen->dark();
    bool has = running && portal_accent(&accent);
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        if (has)
            app.accent = accent;
        app_set_dark(pref == THEME_DARK || (pref != THEME_LIGHT && dark == 1));
    }
}
