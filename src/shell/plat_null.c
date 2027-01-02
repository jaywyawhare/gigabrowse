#include "drive.h"
#include "keydown.h"
#include "links.h"
#include "layers.h"
#include "media.h"
#include "os.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>

typedef struct PWin {
    Layers layers;
    Rect frame;
    f64 ticked;
    long id;
} PWin;

typedef enum { EV_MOUSE, EV_KEY, EV_MODIFIER, EV_COMMAND } EventKind;

typedef struct Event {
    EventKind kind;
    Win* w;
    int code, clicks;
    f32 x, y;
    Mods m;
    char text[16];
} Event;

#define FRAME_MS (1000. / 60)
static bool running, ending;
static f64 pump_at, step_at;
static void (*run_step)(void);
static atomic_bool resting;
static bool pumping, stepping;
static VEC(Event) events;
static Buf clip;

/**
 * Draw a frame of a window when it wants one.
 * @param w (Win*)
 * @return (void)
 */
static void tick(Win* w) {
    PWin* p = w->plat;
    Rect damage;
    app_enter(w->owner);
    p->ticked = now_ms();
    if (drive_file)
        drive_frame();
    if (w->plat != p)
        return;
    layers_draw(w, &p->layers, &damage);
    app_painted(w);
}

/**
 * Draw a frame of every window that wants one and has not just had one.
 * @param next (f64) when there is something else to do
 * @param every_ms (f64) time from one frame to the next
 * @return (f64) when to call again
 */
static f64 tick_all(f64 next, f64 every_ms) {
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        for (size_t i = 0; i < a->wins.n; i++) {
            Win* w        = a->wins.p[i];
            const PWin* p = w->plat;
            if (!p || !(win_wants_frame(w) || drive_wants_frame()))
                continue;
            if (now_ms() - p->ticked >= every_ms)
                tick(w);
            else
                next = MIN(next, p->ticked + every_ms);
        }
    }
    return next;
}

/**
 * Draw a frame of every window that wants one.
 * @return (void)
 */
void plat_tick(void) { tick_all(0, 0); }

/**
 * Paint what has changed in a window now, not with the next frame.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_flush(Win* w) {
    KEEP_APP;
    if (running && w->plat)
        tick(w);
    app_enter(kept_app);
}

/**
 * Ask for a run of the event pump; frames are looked for by the loop.
 * @return (void)
 */
void plat_wake(void) { pump_at = 0; }

/**
 * Hand a mouse event of the script to its window.
 * @param e (const Event*)
 * @param at (Rect) of the window on the screen that is not there
 * @return (void)
 */
static void mouse(const Event* e, Rect at) {
    if ((e->code == DRV_DOWN || e->code == DRV_RIGHT_DOWN) && !print_takes(e->w, e->x, e->y))
        return;
    f32 sx = at.x + e->x, sy = at.y + e->y;
    int button = e->code == DRV_RIGHT_DOWN || e->code == DRV_RIGHT_UP ? 2 : 0;
    if (e->code == DRV_DOWN || e->code == DRV_RIGHT_DOWN)
        win_mouse_down(e->w, e->x, e->y, button, e->clicks, e->m, sx, sy);
    else if (e->code == DRV_UP || e->code == DRV_RIGHT_UP)
        win_mouse_up(e->w, e->x, e->y, button, e->clicks, e->m, sx, sy);
    else
        win_mouse_move(e->w, e->x, e->y, e->m, sx, sy);
}

/**
 * Do what one event of the script asks for.
 * @param e (const Event*)
 * @return (void)
 */
static void handle(const Event* e) {
    if (e->kind == EV_COMMAND) {
        app_enter(app_ahead());
        win_command(app.wins.n ? app_front() : NULL, e->code);
        return;
    }
    if (!win_alive(e->w))
        return;
    app_enter(e->w->owner);
    PWin* p = e->w->plat;
    KeyIn k = {.vk = e->code, .m = e->m, .text = str_c(e->text), .plain = str_c(e->text)};
    if (e->kind == EV_MOUSE)
        mouse(e, p->frame);
    else if (e->kind == EV_MODIFIER)
        keys_changed(e->w, e->code, e->m, e->m.ctrl);
    else {
        keys_down(e->w, &k);
        if (win_alive(e->w))
            keys_up(e->w, &k);
    }
}

/**
 * Sleep until something is due or the network of an App has something.
 * @param left (f64) ms
 * @return (void)
 */
static void rest_until(f64 left) {
    int bells[8];
    const int n = apps_bells(bells, ARRAY_LEN(bells));
    if (!n)
        os_sleep(left);
    else if (os_bells_wait(bells, n, left))
        plat_wake();
}

/**
 * Do one round of what is due, then sleep until the next thing is; dialogs call it too.
 * @return (void)
 */
static void round_once(void) {
    KEEP_APP;
    f64 now = now_ms(), next = now + 1000;
    bool steps = run_step && !atomic_load(&resting);
    if (steps && !stepping && now >= step_at) {
        stepping = true;
        step_at  = now + 4;
        run_step();
        stepping = false;
    }
    if (events.n) {
        Event e = events.p[0];
        memmove(events.p, events.p + 1, --events.n * sizeof e);
        handle(&e);
        plat_wake();
    }
    if (!pumping && now >= pump_at) {
        pumping = true;
        frame_log.pumps++;
        pump_at = INFINITY;
        f64 due = apps_pump(8);
        pump_at = MIN(pump_at, due);
        pumping = false;
    }
    next = tick_all(next, FRAME_MS);
    if (steps)
        next = MIN(next, step_at);
    if (!pumping)
        next = MIN(next, pump_at);
    rest_until(events.n ? 0 : CLAMP(next - now_ms(), 0, 1000));
}

/**
 * Free the pictures of a window.
 * @param w (Win*)
 * @return (void)
 */
static void drop(Win* w) {
    PWin* p = w->plat;
    if (p)
        layers_free(&p->layers);
    free(p);
    w->plat = NULL;
}

/**
 * Do what is due, or wait for it a little: for dialogs and scripts that keep the loop waiting.
 * @return (void)
 */
void plat_turn(void) { round_once(); }

/**
 * Tell whether the script has more to say while a page keeps the browser busy.
 * @return (int) WAITS_ of engine.h
 */
int plat_user_waits(void) { return drive_waits() ? WAITS_TO_LEAVE : WAITS_NOT; }

/**
 * Have no keys and clicks for the notice about a stuck page: scripts answer it themselves.
 * @param w (Win*)
 * @return (int) STUCK_
 */
int plat_stuck_turn(Win* w) { return STUCK_GO_ON; }

/**
 * Do nothing: no event was kept.
 * @return (void)
 */
void plat_stuck_end(void) {}

/**
 * Paint one layer of a window now.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (void)
 */
void plat_paint_layer(Win* w, LayerId l) {
    Rect damage;
    if (w->plat)
        layers_draw_one(w, &((PWin*)w->plat)->layers, l, &damage);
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
    while (running && !ending && going())
        round_once();
    pumping = was;
    plat_wake();
}

/**
 * Run the browser until a script or a command ends it.
 * @return (int) the exit status
 */
int plat_run(void) {
    running = true;
    plat_media_init();
    media_set_silent(true);
    app_begin();
    frame_log.launched = now_ms();
    while (!ending)
        round_once();
    running = false;
    for (size_t i = 0; i < app.wins.n; i++)
        drop(app.wins.p[i]);
    app_free();
    vec_free(&events);
    buf_free(&clip);
    return 0;
}

/**
 * Do nothing: a browser without windows is not told of others.
 * @param dir (const char*)
 * @param urls (const Str*)
 * @param n (int)
 * @return (bool)
 */
bool plat_hand_over(const char* dir, const Str* urls, int n) { return false; }

/**
 * Do nothing: what was written on stderr is all there is.
 * @param busy (bool)
 * @param dir (const char*)
 * @return (void)
 */
void plat_refuse_start(bool busy, const char* dir) {}

/**
 * End the program once the user has agreed; the loop sees to the rest.
 * @return (void)
 */
void plat_quit(void) {
    if (stepping)
        drv_command(CMD_QUIT);
    else if (running && app_ask_quit())
        ending = true;
}

/**
 * Make the memory that stands for a window.
 * @param w (Win*)
 * @param frame (const Rect*) NULL for the default place
 * @return (void)
 */
void plat_window_open(Win* w, const Rect* frame) {
    static long ids;
    if (!running)
        return;
    PWin* p     = xcalloc(1, sizeof *p);
    size_t open = 0;
    EACH_APP(a) open += a->wins.n;
    f32 k = 24.f * (f32)((open - 1) % 8);
    p->frame =
        frame && frame->w >= 300 && frame->h >= 200 ? *frame : (Rect){40 + k, 40 + k, 1280, 860};
    p->id   = ++ids;
    w->plat = p;
    win_resize(w, p->frame.w, p->frame.h, w->dpr > 0 ? w->dpr : 1);
    w->key = false;
}

/**
 * Close the window of w; w is freed later.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_close(Win* w) {
    drop(w);
    win_free(w);
}

/**
 * Do nothing: there is no place for a title.
 * @param w (Win*)
 * @param title (const char*)
 * @return (void)
 */
void plat_window_title(Win* w, const char* title) {}

/**
 * Store the frame of a window.
 * @param w (Win*)
 * @param out (Rect*)
 * @return (bool) false without one
 */
bool plat_window_frame(Win* w, Rect* out) {
    PWin* p = w->plat;
    if (!p || w->fullscreen)
        return false;
    *out = p->frame;
    return true;
}

/**
 * Do nothing: there is no other window in front.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_raise(Win* w) {}

/**
 * Do nothing: no window is behind another.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_front(Win* w) {}

/**
 * Do nothing: the loop asks the network of every browser itself.
 * @param watch (void**)
 * @param b (Browser*)
 * @return (void)
 */
void plat_net_watch(void** watch, Browser* b) {}

/**
 * Go to full screen or back: only the look of the window changes here.
 * @param w (Win*)
 * @return (void)
 */
void plat_fullscreen(Win* w) {
    w->fullscreen = !w->fullscreen;
    win_dirty(w, DIRTY_UI);
}

/**
 * Do nothing: nobody has a pointer to hide.
 * @param w (Win*)
 * @param on (bool)
 * @return (bool) true
 */
bool plat_hold_pointer(Win* w, bool on) { return true; }

/**
 * Read the game controllers: there are none here.
 * @param out (PadState*)
 * @return (u32) 0
 */
u32 plat_pads(PadState* out) { return 0; }

/**
 * Shake a controller: there are none here.
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
void plat_rumble(int pad, f32 strong, f32 weak, u32 ms) {}

/**
 * Keep the shape of the mouse cursor, which scripts can ask for.
 * @param w (Win*)
 * @param css_cursor (int)
 * @return (void)
 */
void plat_cursor(Win* w, int css_cursor) { w->cursor = css_cursor; }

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
 * Put the layers of a window together.
 * @param w (Win*)
 * @param out (Surface*) device pixels
 * @return (bool) false when there is no window
 */
bool plat_compose(Win* w, Surface* out) {
    PWin* p = w->plat;
    if (!p)
        return false;
    layers_compose(w, &p->layers, out, (Rect){0, 0, w->w, w->h});
    return true;
}

/**
 * Append what was copied last.
 * @param out (Buf*)
 * @return (bool) false when nothing was
 */
bool plat_clip_read(Buf* out) {
    buf_puts(out, buf_str(&clip));
    return clip.n > 0;
}

/**
 * Keep a text that is copied.
 * @param s (Str)
 * @return (void)
 */
void plat_clip_write(Str s) {
    char* copy = str_dupz(s);
    clip.n     = 0;
    buf_puts(&clip, str_n(copy, s.n));
    free(copy);
}

/**
 * Keep the text of a table that is copied.
 * @param s (Str)
 * @param html (Str) which nobody here takes
 * @return (void)
 */
void plat_clip_table(Str s, Str html) { plat_clip_write(s); }

/**
 * Keep a picture that a script copies.
 * @param png (Str)
 * @return (bool)
 */
bool plat_clip_picture(Str png) {
    clip.n = 0;
    buf_puts(&clip, png);
    return png.n > 0;
}

/**
 * Tell whether there is a script to ask.
 * @return (bool)
 */
static bool can_ask(void) { return running && run_step; }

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
    return can_ask() ? drive_dialog(kind, msg.n ? msg : str_c(heading), deflt, out, suppress) : 0;
}

/**
 * Let the script choose files and call each with them.
 * @param w (Win*)
 * @param multiple (bool)
 * @param dirs (bool)
 * @param accept (Str)
 * @param each (void (*)(void*, Str))
 * @param ud (void*)
 * @return (int) how many it chose
 */
int plat_open_panel(Win* w, bool multiple, bool dirs, Str accept, void (*each)(void*, Str),
                    void* ud) {
    return can_ask() ? drive_panel(false, "", each, ud) : 0;
}

/**
 * Append a path to a buffer.
 * @param ud (void*) a Buf
 * @param path (Str)
 * @return (void)
 */
static void one_path(void* ud, Str path) { buf_puts(ud, path); }

/**
 * Let the script choose where a file is saved.
 * @param w (Win*)
 * @param name (const char*)
 * @param path (Buf*)
 * @return (bool) false when it was cancelled
 */
bool plat_save_panel(Win* w, const char* name, Buf* path) {
    return can_ask() && drive_panel(true, name, one_path, path) > 0;
}

/**
 * Show a context menu to the script.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param items (const MenuItem*)
 * @param n (int)
 * @return (int) the id of the chosen item, 0 for none
 */
int plat_menu(Win* w, f32 x, f32 y, const MenuItem* items, int n) {
    return can_ask() && n > 0 ? drive_menu(items, n) : 0;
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
void plat_share(Win* w, Rect at, Str url, Str title) { share_steps(w, at, url, title); }

/**
 * Tell whether a context menu is open: those of a script answer at once.
 * @return (bool)
 */
bool plat_menu_open(void) { return false; }

/**
 * Do nothing: there is no menu bar.
 * @return (void)
 */
void plat_keys_changed(void) {}

/**
 * There is no menu bar to make again.
 * @return (void)
 */
void plat_language_changed(void) {}

/**
 * Tell whether the system does something else with keys.
 * @param k (KeyCombo)
 * @return (bool)
 */
bool plat_keys_taken(KeyCombo k) { return false; }

/**
 * Accept a key for quick windows: a script opens them itself.
 * @param k (const QuickKey*) NULL: none
 * @return (bool)
 */
bool plat_quick_key(const QuickKey* k) { return true; }

/**
 * Do nothing: the bare program cannot be the browser that opens links.
 * @return (void)
 */
void plat_default_browser_ask(void) {}

/**
 * Tell whether links open here.
 * @return (int) -1: not known
 */
int plat_default_browser(void) { return -1; }

/**
 * List the programs that run: none is known.
 * @param each (void (*)(void* ud, Str id, Str name))
 * @param ud (void*)
 * @return (void)
 */
void plat_programs(void (*each)(void* ud, Str id, Str name), void* ud) {}

/**
 * Do nothing: the script moves windows.
 * @param w (Win*)
 * @return (void)
 */
void plat_drag_window(Win* w) {}

/**
 * Do nothing: there is no screen to fill.
 * @param w (Win*)
 * @return (void)
 */
void plat_titlebar_double_click(Win* w) {}

/**
 * Do nothing: there are no window buttons.
 * @param w (Win*)
 * @param button (int)
 * @return (void)
 */
void plat_caption(Win* w, int button) {}

/**
 * Do nothing: there is no file manager.
 * @param path (const char*)
 * @return (void)
 */
void plat_reveal(const char* path) {}

/**
 * Do nothing: no other program is started.
 * @param path (const char*)
 * @return (void)
 */
void plat_open_file(const char* path) {}

/**
 * Say that there is a program for every address but one of "nobody", for scripts.
 * @param url (const char*)
 * @param name (Buf*)
 * @return (bool)
 */
bool plat_program_for(const char* url, Buf* name) {
    buf_puts(name, tr_text(S("Another Program")));
    return !strstr(url, "nobody");
}

/**
 * Write down an address that another program would get.
 * @param url (const char*)
 * @return (void)
 */
void plat_open_url(const char* url) { printf("outside: %s\n", url); }

/**
 * Do nothing: there is nobody to tell who sent a file.
 * @param path (const char*)
 * @param origin (Str)
 * @return (bool)
 */
bool plat_quarantine(const char* path, Str origin) { return false; }

/**
 * Do nothing: a file with its name is seen by all at once here.
 * @param path (const char*)
 * @return (void)
 */
void plat_downloaded(const char* path) {}

/**
 * Do nothing: there are no system settings.
 * @return (void)
 */
void plat_privacy_settings(void) {}

/**
 * Make no sound.
 * @return (void)
 */
void plat_beep(void) {}

/**
 * Do nothing: there is no panel about the application.
 * @return (void)
 */
void plat_about(void) {}

/**
 * Write the time of day.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void plat_time(char* out, size_t cap) {
    struct tm t;
    os_local_time((time_t)(wall_ms() / 1000), &t);
    snprintf(out, cap, "%02d:%02d", t.tm_hour, t.tm_min);
}

/**
 * Do nothing: there are no input methods.
 * @param w (Win*)
 * @return (void)
 */
void plat_ime_reset(Win* w) {}

/**
 * Do nothing: the color around pages is painted with every picture.
 * @param w (Win*)
 * @return (void)
 */
void plat_backdrop(Win* w) {}

/**
 * Do nothing: no menu lists the bookmarks.
 * @return (void)
 */
void plat_marks_changed(void) {}

/**
 * Do nothing: scripts ask for the focus.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_changed(Win* w) {}

/**
 * Do nothing: scripts ask for the document.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_loaded(Win* w) {}

/**
 * Do nothing: what would be spoken is in app.said.
 * @param w (Win*)
 * @param text (const char*)
 * @return (void)
 */
void plat_ax_say(Win* w, const char* text) {}

/**
 * Use the light or the dark colors; without a system to follow, automatic means light.
 * @param pref (int)
 * @return (void)
 */
void plat_apply_theme(int pref) { app_set_dark(pref == THEME_DARK); }

/**
 * Call step every 4 ms; the process ends itself after some time.
 * @param step (void (*)(void))
 * @param seconds (int)
 * @return (void)
 */
void drv_start(void (*step)(void), int seconds) {
    drv_limit(seconds);
    run_step = step;
    setenv("DRIVE_HIDDEN", "1", 1);
}

/**
 * Have the process end after some time.
 * @param seconds (int)
 * @return (void)
 */
void drv_limit(int seconds) { drive_end_after(seconds); }

/**
 * Stop calling step, or go on with it.
 * @param rest (bool)
 * @return (void)
 */
void drv_rest(bool rest) {
    atomic_store(&resting, rest);
    if (!rest && app_home()->b)
        net_nudge(browser_net(app_home()->b));
}

/**
 * Queue a mouse event.
 * @param w (Win*)
 * @param type (DrvMouse)
 * @param x (f32)
 * @param y (f32)
 * @param clicks (int)
 * @param m (Mods)
 * @return (void)
 */
void drv_mouse(Win* w, DrvMouse type, f32 x, f32 y, int clicks, Mods m) {
    vec_push(&events, (Event){EV_MOUSE, w, (int)type, clicks, x, y, m, ""});
}

/**
 * Queue a key press and release, or the change of a modifier key.
 * @param w (Win*)
 * @param vk (int)
 * @param chars (const char*)
 * @param m (Mods)
 * @param changed (bool)
 * @return (void)
 */
void drv_key(Win* w, int vk, const char* chars, Mods m, bool changed) {
    if (!os_brand.meta_keys && m.meta) {
        m.alt |= m.ctrl;
        m.ctrl = true;
        m.meta = false;
    }
    Event e = {changed ? EV_MODIFIER : EV_KEY, w, vk, 0, 0, 0, m, ""};
    snprintf(e.text, sizeof e.text, "%s", chars);
    vec_push(&events, e);
}

/**
 * Queue a command.
 * @param cmd (int)
 * @return (void)
 */
void drv_command(int cmd) { vec_push(&events, (Event){.kind = EV_COMMAND, .code = cmd}); }

/**
 * Change the size of a window.
 * @param w (Win*)
 * @param width (f32)
 * @param height (f32)
 * @return (void)
 */
void drv_resize(Win* w, f32 width, f32 height) {
    PWin* p    = w->plat;
    p->frame.w = MAX(width, 420);
    p->frame.h = MAX(height, 240);
    win_resize(w, p->frame.w, p->frame.h, w->dpr);
}

/**
 * Write a picture of the window; a menu or a dialog is told of in words.
 * @param w (Win*)
 * @param what (const char*)
 * @param file (const char*)
 * @return (void)
 */
void drv_shot(Win* w, const char* what, const char* file) {
    if (strcmp(what, "shot") != 0)
        printf("%s: menus and dialogs have no picture without a window system\n", what);
    drive_compose(w, file);
}

/**
 * Tell whether events have not arrived yet; pictures are done when drv_shot returns.
 * @return (bool)
 */
bool drv_busy(void) { return events.n > 0; }

/**
 * Tell that frames come by themselves, from the loop above.
 * @return (bool)
 */
bool drv_unseen(void) { return false; }

/**
 * Do nothing: drive_ask.c has answered already.
 * @param w (Win*)
 * @param what (const char*)
 * @param text (const char*)
 * @return (void)
 */
void drv_dialog(Win* w, const char* what, const char* text) {}

/**
 * Do nothing: drive_ask.c has answered already.
 * @param title (const char*)
 * @return (void)
 */
void drv_menu(const char* title) {}

/**
 * Say that there is no menu bar: the main menu is a button of the window.
 * @param w (Win*)
 * @param item (const char*)
 * @return (void)
 */
void drv_menubar(Win* w, const char* item) { printf("menubar: none on this system\n"); }

/**
 * Print what assistive technology would see, or act as it does.
 * @param w (Win*)
 * @param what (const char*) ax, axpress or axdo
 * @param arg (const char*)
 * @return (void)
 */
void drv_ax(Win* w, const char* what, const char* arg) { drive_ax(w, what, arg); }

/**
 * Do nothing: there is no other application.
 * @return (void)
 */
void drv_activate(void) {}

/**
 * Return the number of a window, counted from 1.
 * @param w (Win*)
 * @return (long)
 */
long drv_window_id(Win* w) {
    PWin* p = w->plat;
    return p ? p->id : 0;
}
