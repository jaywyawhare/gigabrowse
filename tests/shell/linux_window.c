#include "../../src/shell/linux_app.c"
#include "../../src/shell/linux_xlib.h"
#include "../../src/shell/window_priv.h"
#define FAKE_ENGINE_NO_MAIN
#include "fake_engine.c"
#include "../scratch.h"
#include "../test.h"
#include "own_bus.h"
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static struct {
    Frame last;
    int shows, raised, away, lents;
    Rect r;
    Buf primary, lent, ask_name, title;
    bool lent_uris, ask_ok;
    int ask_root, ask_n, ask_focus, ask_kind, ask_step, ask_was;
    Buf landed;
} seen;

/**
 * Lend out memory as a frame.
 * @param p (PWin*)
 * @param w (int)
 * @param h (int)
 * @return (Frame*)
 */
static Frame* lend(PWin* p, int w, int h) {
    Frame* f = &p->frames[0];
    if (f->s.w != w || f->s.h != h) {
        free(f->s.px);
        *f = (Frame){.s = {.px = xcalloc((size_t)w * (size_t)h, 4), .w = w, .h = h, .stride = w},
                     .stale = {0, 0, p->w->w, p->w->h}};
    }
    return f;
}

/**
 * Note what is shown.
 * @param p (PWin*)
 * @param f (Frame*)
 * @param r (Rect)
 * @return (void)
 */
static void shown(PWin* p, Frame* f, Rect r) {
    seen.shows++;
    seen.r    = r;
    seen.last = *f;
}

/**
 * Give the memory of a window back.
 * @param p (PWin*)
 * @return (void)
 */
static void closed(PWin* p) {
    free(p->frames[0].s.px);
    p->frames[0] = (Frame){0};
}

/**
 * Open a window at once.
 * @param p (PWin*)
 * @param r (const Rect*)
 * @return (void)
 */
static void opened(PWin* p, const Rect* r) {
    in_push((InEvent){.kind = IN_SIZE, .win = p->id, .x = p->frame.w, .y = p->frame.h, .dx = 1});
}

/**
 * Note that a window comes to the front, or goes out of the way.
 * @param p (PWin*)
 * @param s (WinState)
 * @param on (bool)
 * @return (void)
 */
static void stated(PWin* p, WinState s, bool on) {
    seen.raised += s == WS_RAISE;
    seen.away += s == WS_MINIMIZE;
}

/**
 * Keep the selection.
 * @param primary (bool)
 * @param text (Str)
 * @param secret (bool)
 * @return (void)
 */
static void owned(bool primary, Str text, bool secret) {
    seen.primary.n = 0;
    buf_puts(&seen.primary, text);
}

/**
 * Hand the selection out.
 * @param primary (bool)
 * @param out (Buf*)
 * @return (bool)
 */
static bool readout(bool primary, Buf* out) {
    buf_puts(out, buf_str(&seen.primary));
    return seen.primary.n > 0;
}

/**
 * Tell that the connection stands.
 * @return (bool)
 */
static bool pumped(void) { return true; }

/**
 * Return no descriptor.
 * @return (int)
 */
static int no_fd(void) { return -1; }

/**
 * Return when to pump.
 * @return (f64)
 */
static f64 never(void) { return INFINITY; }

/**
 * Keep the title of the window.
 * @param p (PWin*)
 * @param title (const char*)
 * @return (void)
 */
static void titled(PWin* p, const char* title) {
    seen.title.n = 0;
    buf_puts(&seen.title, str_c(title));
}

/**
 * Do nothing with a cursor.
 * @param p (PWin*)
 * @param css (int)
 * @return (void)
 */
static void pointed(PWin* p, int css) {}

/**
 * Do nothing with the caret.
 * @param p (PWin*)
 * @param r (Rect)
 * @param reset (bool)
 * @return (void)
 */
static void caret_at(PWin* p, Rect r, bool reset) {}

/**
 * Keep a drag that has left the window.
 * @param p (PWin*)
 * @param text (Str)
 * @param uris (bool)
 * @return (bool)
 */
static bool handed(PWin* p, Str text, bool uris) {
    seen.lents++;
    seen.lent_uris = uris;
    seen.lent.n    = 0;
    buf_puts(&seen.lent, text);
    return true;
}

/**
 * Name the window for the panel of the desktop.
 * @param p (PWin*)
 * @return (const char*)
 */
static const char* parent(PWin* p) { return ""; }

/**
 * Note that a download has its name.
 * @param path (const char*)
 * @return (void)
 */
static void landed(const char* path) {
    seen.landed.n = 0;
    buf_puts(&seen.landed, str_c(path));
}

static const Screen memory = {.landed = landed,
                              .name   = "memory",
                              .fd     = no_fd,
                              .pump   = pumped,
                              .due    = never,
                              .open   = opened,
                              .close  = closed,
                              .title  = titled,
                              .cursor = pointed,
                              .state  = stated,
                              .frame  = lend,
                              .show   = shown,
                              .own    = owned,
                              .read   = readout,
                              .caret  = caret_at,
                              .lend   = handed,
                              .parent = parent};

/**
 * Let the loop run.
 * @param ms (f64)
 * @return (void)
 */
static void rounds(f64 ms) {
    for (f64 end = now_ms() + ms; now_ms() < end;)
        app_round();
}

/**
 * Return what events call a window.
 * @param w (Win*)
 * @return (long)
 */
static long number_of(Win* w) { return ((PWin*)w->plat)->id; }

/**
 * Press and release a key.
 * @param w (Win*)
 * @param evdev (int)
 * @param text (const char*) or NULL
 * @return (void)
 */
static void press(Win* w, int evdev, const char* text) {
    InEvent e = {.kind = IN_KEY, .win = number_of(w), .code = evdev, .down = true};
    e.text    = text ? str_dupz(str_c(text)) : NULL;
    snprintf(e.plain, sizeof e.plain, "%s", text ? text : "");
    in_push(e);
    in_push((InEvent){.kind = IN_KEY, .win = number_of(w), .code = evdev});
}

/**
 * Check that a window gets a picture of its size, and only what changes after that.
 * @param w (Win*)
 * @return (void)
 */
static void pictures(Win* w) {
    CHECK(seen.shows > 0);
    CHECK(seen.last.s.w == (int)w->w && seen.last.s.h == (int)w->h);
    CHECK(seen.last.s.px && seen.last.s.px[0] >> 24 == 255);
    in_push((InEvent){.kind = IN_SIZE, .win = number_of(w), .x = 900, .y = 600, .dx = 2});
    rounds(60);
    CHECK(w->w == 900 && w->h == 600 && w->dpr == 2);
    CHECK(seen.last.s.w == 1800 && seen.last.s.h == 1200);
    in_push((InEvent){.kind = IN_SIZE, .win = number_of(w), .x = 1000, .y = 700, .dx = 1});
    rounds(60);
    CHECK(seen.last.s.w == 1000);
    app_damage(w, (Rect){10, 10, 5, 5});
    rounds(30);
    CHECK(seen.r.w <= 1000);
}

/**
 * Check that AltGr reaches a page as AltGraph and holds no Alt, unlike a plain right Alt.
 * @param w (Win*)
 * @return (void)
 */
static void alt_graph(Win* w) {
    InEvent e = {.kind = IN_KEY, .win = number_of(w), .code = 100, .down = true, .level3 = true};
    w->focus  = FOCUS_PAGE;
    fake.b.n = 0, fake.n = 0;
    in_push(e);
    rounds(30);
    CHECK(!in_mods().alt);
    CHECK_STR(buf_str(&fake.b), S("key:AltGraph/AltRight/225"));
    e.down = false;
    in_push(e);
    e.down   = true;
    e.level3 = false;
    in_push(e);
    rounds(30);
    CHECK(in_mods().alt);
    e.down = false;
    in_push(e);
    rounds(30);
    CHECK(!in_mods().alt);
}

/**
 * Type into the address field, with an input method as well.
 * @param w (Win*)
 * @return (void)
 */
static void typing(Win* w) {
    win_command(w, CMD_LOCATION);
    press(w, 30, "a");
    press(w, 48, "b");
    rounds(30);
    TextField* f = win_field(w);
    CHECK(f != NULL);
    if (!f)
        return;
    CHECK_STR(buf_str(&f->text), S("ab"));
    press(w, 14, NULL);
    in_push((InEvent){
        .kind = IN_MARK, .win = number_of(w), .text = str_dupz(S("ka")), .code = 2, .clicks = 2});
    rounds(30);
    CHECK_STR(buf_str(&f->text), S("aka"));
    in_push((InEvent){.kind = IN_COMMIT, .win = number_of(w), .text = str_dupz(S("\xE3\x81\x8B"))});
    rounds(30);
    CHECK_STR(buf_str(&f->text), S("a\xE3\x81\x8B"));
    press(w, 0, "\xC3\xA9");
    rounds(30);
    CHECK_STR(buf_str(&f->text), S("a\xE3\x81\x8B\xC3\xA9"));
    press(w, 1, NULL);
    press(w, 1, NULL);
    rounds(30);
}

/**
 * Read what Xlib writes for a key in a UTF-8 locale and in others.
 * @return (void)
 */
static void looked_up(void) {
    Buf b = {0};
    xim_looked("\xC3\xBC", 2, &b);
    CHECK_STR(buf_str(&b), S("\xC3\xBC"));
    b.n = 0;
    xim_looked("\xFC", 1, &b);
    CHECK_STR(buf_str(&b), S("\xC3\xBC"));
    buf_free(&b);
}

/**
 * Check that the page over the window that an extension's button opens leaves the title alone.
 * @param w (Win*)
 * @return (void)
 */
static void popup_title(Win* w) {
    win_update_title(w);
    char* was = str_dupz(buf_str(&seen.title));
    peek_show(w, tab_make(w, S("https://popup.example/"), S("Popup")));
    snprintf(w->peek->popup, sizeof w->peek->popup, "x");
    win_update_title(w);
    CHECK_STR(buf_str(&seen.title), str_c(was));
    peek_close(w);
    rounds(30);
    free(was);
}

/**
 * Answer menus and dialogs with the keyboard.
 * @param w (Win*)
 * @return (void)
 */
static void questions(Win* w) {
    static const MenuItem items[] = {{.title = "One", .id = 11},
                                     {0},
                                     {.title = "Two", .id = 12, .disabled = true},
                                     {.title = "Three", .id = 13}};
    Buf out                       = {0};
    press(w, 108, NULL);
    press(w, 108, NULL);
    press(w, 28, NULL);
    CHECK(ask_menu(w, 50, 50, items, ARRAY_LEN(items)) == 13);
    press(w, 1, NULL);
    CHECK(ask_menu(w, 5000, 5000, items, ARRAY_LEN(items)) == 0);
    press(w, 28, NULL);
    CHECK(plat_dialog(w, 1, "Sure?", S("It cannot be undone."), S(""), NULL, NULL) == 1);
    press(w, 1, NULL);
    CHECK(plat_dialog(w, 1, "Sure?", S("It cannot be undone."), S(""), NULL, NULL) == 0);
    press(w, 45, "x");
    press(w, 28, NULL);
    CHECK(plat_dialog(w, 2, "Name?", S(""), S("Ada"), &out, NULL) == 1);
    CHECK_STR(buf_str(&out), S("x"));
    press(w, 45, "x");
    press(w, 15, NULL);
    CHECK(plat_user_waits() == WAITS);
    press(w, 21, "y");
    press(w, 28, NULL);
    out.n = 0;
    CHECK(plat_dialog(w, 4, "Log in", S(""), S(""), &out, NULL) == 1);
    CHECK_STR(buf_str(&out), S("x\ny"));
    CHECK(plat_user_waits() == WAITS_NOT);
    press(w, 1, NULL);
    CHECK(plat_user_waits() == WAITS_TO_LEAVE);
    CHECK(plat_dialog(w, 4, "Log in", S(""), S(""), NULL, NULL) == 0);
    in_push((InEvent){.kind = IN_CLOSE, .win = number_of(w)});
    CHECK(plat_dialog(w, 1, "Closing says no", S(""), S(""), NULL, NULL) == 0);
    CHECK(app.wins.n > 0 && !ask_open());
    buf_free(&out);
}

/**
 * Start a second time from another process and see its addresses open here.
 * @param w (Win*)
 * @return (void)
 */
static void second_start(Win* w) {
    ScratchPath dir;
    int status = -1;
    size_t n   = w->tabs.n;
    if (!scratch_new(dir, "door")) {
        CHECK(!"no scratch directory");
        return;
    }
    setenv("XDG_RUNTIME_DIR", dir, 1);
    while (w->tabs.n > 1)
        win_close_tab(w, 1);
    CHECK(str_eq(str_c(win_tab(w)->url), S("about:newtab")));
    n = w->tabs.n;
    CHECK(!plat_hand_over(dir, NULL, 0));
    links_start();
    open_start(dir);
    CHECK(open_fd() >= 0);
    pid_t child = fork();
    if (child == 0)
        _exit(plat_hand_over(dir,
                             (Str[]){S("https://second.example/"), S("https://third.example/")}, 2)
                  ? 0
                  : 9);
    for (f64 end = now_ms() + 8000; now_ms() < end && waitpid(child, &status, WNOHANG) != child;)
        rounds(20);
    CHECK(status == 0);
    rounds(50);
    CHECK((int)(w->tabs.n - n) == 1);
    CHECK_STR(str_c(w->tabs.p[0]->url), S("https://second.example/"));
    CHECK_STR(str_c(win_tab(w)->url), S("https://third.example/"));
    CHECK(seen.raised == 2);
    open_stop();
    CHECK(!plat_hand_over(dir, NULL, 0));
    scratch_free(dir);
}

/**
 * Drop an address on the list of tabs.
 * @param w (Win*)
 * @return (void)
 */
static void dropping(Win* w) {
    size_t n = w->tabs.n;
    in_push((InEvent){.kind = IN_DROP,
                      .win  = number_of(w),
                      .code = 1,
                      .x    = 60,
                      .y    = w->h - 80,
                      .text = str_dupz(S("# a comment\r\nhttps://dropped.example/\r\n"))});
    rounds(50);
    CHECK((int)(w->tabs.n - n) == 1);
    CHECK_STR(str_c(win_tab(w)->url), S("https://dropped.example/"));
}

/**
 * Rest a finger on a page and lift it.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void hold_at(Win* w, f32 x, f32 y) {
    in_push((InEvent){.kind = IN_HOLD, .win = number_of(w), .x = x, .y = y});
    in_push((InEvent){.kind = IN_HOLD_MOVE, .win = number_of(w), .x = x + 30, .y = y});
    in_push((InEvent){.kind = IN_HOLD_END, .win = number_of(w), .x = x + 30, .y = y});
}

/**
 * Check what a finger that rests does, and each step of the way back: what is over the page goes
 * first, then the browser goes out of the way.
 * @param w (Win*)
 * @return (void)
 */
static void fingers(Win* w) {
    const InEvent back = {.kind = IN_BACK, .win = number_of(w)};
    hold_at(w, w->g.page.x + 100, w->g.page.y + 100);
    press(w, 1, NULL);
    rounds(50);
    CHECK(!ask_open() && !w->buttons);
    in_push(back);
    CHECK(plat_dialog(w, 1, "Sure?", S(""), S(""), NULL, NULL) == 0);
    win_command(w, CMD_LOCATION);
    CHECK(w->focus == FOCUS_ADDR);
    for (int i = 0; i < 3 && w->focus == FOCUS_ADDR; i++) {
        in_push(back);
        rounds(30);
    }
    CHECK(w->focus != FOCUS_ADDR && !seen.away);
    win_command(w, CMD_FIND);
    CHECK(w->find_open);
    in_push(back);
    rounds(30);
    CHECK(!w->find_open && !seen.away);
    const size_t n = w->tabs.n;
    w->dl_open     = true;
    in_push(back);
    rounds(30);
    CHECK(!w->dl_open && w->tabs.n == n && !seen.away);
    in_push(back);
    rounds(30);
    CHECK(seen.away == 1 && w->tabs.n == n);
    in_push((InEvent){.kind = IN_BACK, .win = 987654});
    in_push((InEvent){.kind = IN_HOLD_END, .win = number_of(w)});
    rounds(30);
    CHECK(seen.away == 1 && !w->buttons);
}

/**
 * Drag a link out of the window.
 * @param w (Win*)
 * @return (void)
 */
static void leaving(Win* w) {
    Tab* t = win_tab(w);
    f32 x = w->g.page.x + 40, y = w->g.page.y + 40;
    CHECK(t && t->page);
    if (!t || !t->page)
        return;
    in_push(
        (InEvent){.kind = IN_BUTTON, .win = number_of(w), .x = x, .y = y, .down = true, .code = 0});
    rounds(30);
    CHECK(w->page_down);
    t->page->dragged = "https://lent.example/";
    in_push((InEvent){.kind = IN_LEAVE, .win = number_of(w)});
    rounds(30);
    CHECK(seen.lents == 1 && seen.lent_uris);
    CHECK_STR(buf_str(&seen.lent), S("https://lent.example/"));
    CHECK(!w->page_down && !t->page->dragged);
}

/**
 * Read the open menu or dialog as a screen reader would, then close it.
 * @return (void)
 */
static void see_ask(void) {
    Buf name = {0};
    Rect box;
    bool on, focus, enabled;
    int kind = 0;
    if (!ask_open() || seen.ask_ok)
        return;
    if (seen.ask_step) {
        seen.ask_focus = ask_ax_focused();
        seen.ask_ok    = true;
        ask_cancel();
        return;
    }
    seen.ask_root  = ask_ax_root();
    seen.ask_n     = ask_ax_count();
    seen.ask_focus = ask_ax_focused();
    if (seen.ask_n)
        ask_ax_get(0, &kind, &name, &box, &on, &focus, &enabled);
    seen.ask_kind   = kind;
    seen.ask_name.n = 0;
    buf_puts(&seen.ask_name, buf_str(&name));
    buf_free(&name);
    if (seen.ask_root == 1 && seen.ask_n) {
        ask_ax_focus(0);
        seen.ask_focus = ask_ax_focused();
        seen.ask_ok    = true;
        ask_cancel();
        return;
    }
    seen.ask_was = seen.ask_focus;
    if (seen.ask_root == 2 && app.wins.n)
        press(app.wins.p[0], 15, NULL);
    seen.ask_step = 1;
}

/**
 * Show menus and dialogs to a screen reader.
 * @param w (Win*)
 * @return (void)
 */
static void readers(Win* w) {
    static const MenuItem items[] = {{.title = "One", .id = 11},
                                     {0},
                                     {.title = "Two", .id = 12, .disabled = true},
                                     {.title = "Three", .id = 13}};
    seen.ask_ok = seen.ask_step = 0;
    app_script(see_ask);
    CHECK(ask_menu(w, 50, 50, items, ARRAY_LEN(items)) == 0);
    CHECK(seen.ask_ok && seen.ask_root == 1 && seen.ask_n == 4 && seen.ask_kind == AX_ITEM);
    CHECK_STR(buf_str(&seen.ask_name), S("One"));
    CHECK(seen.ask_focus == 0);
    seen.ask_ok = seen.ask_step = 0;
    CHECK(plat_dialog(w, 2, "Name?", S("Who?"), S("Ada"), NULL, NULL) == 0);
    app_script(NULL);
    CHECK(seen.ask_ok && seen.ask_root == 2 && seen.ask_n >= 3);
    CHECK(seen.ask_kind == AX_STATIC);
    CHECK_STR(buf_str(&seen.ask_name), S("Who?"));
    CHECK(seen.ask_was >= 0 && seen.ask_focus >= 0 && seen.ask_focus != seen.ask_was);
}

/**
 * Keep returning false for the quick window key when the portal is missing.
 * @return (void)
 */
static void shortcuts(void) {
    QuickKey k = {.alt = true};
    snprintf(k.name, sizeof k.name, "space");
    CHECK(portal_quick_grab(NULL));
    if (!portal_bus())
        CHECK(!portal_quick_grab(&k));
    CHECK(plat_quick_key(NULL));
}

/**
 * Answer a request to save with the file in the folder and of the name that were asked for.
 * @param c (DBusConnection*)
 * @param m (DBusMessage*) SaveFile
 * @return (void)
 */
static void save_there(DBusConnection* c, DBusMessage* m) {
    static const char* const path = "/org/freedesktop/portal/desktop/request/test";
    const char *folder = "", *name = "";
    DBusIter in, options, pair, v, bytes, out, pairs, list;
    g_dbus.message_iter_init(m, &in);
    bus_get_text(&in);
    bus_get_text(&in);
    for (g_dbus.message_iter_recurse(&in, &options);
         g_dbus.message_iter_get_arg_type(&options) == T_PAIR; g_dbus.message_iter_next(&options)) {
        g_dbus.message_iter_recurse(&options, &pair);
        const char* key = bus_get_text(&pair);
        g_dbus.message_iter_recurse(&pair, &v);
        if (!strcmp(key, "current_name"))
            name = bus_get_text(&v);
        else if (!strcmp(key, "current_folder")) {
            int n = 0;
            g_dbus.message_iter_recurse(&v, &bytes);
            g_dbus.message_iter_get_fixed_array(&bytes, &folder, &n);
        }
    }
    DBusMessage* r = g_dbus.message_new_method_return(m);
    g_dbus.message_iter_init_append(r, &out);
    g_dbus.message_iter_append_basic(&out, T_PATH, &path);
    g_dbus.connection_send(c, r, NULL);
    g_dbus.message_unref(r);

    char url[600];
    snprintf(url, sizeof url, "file://%s/%s", folder, name);
    DBusMessage* s = g_dbus.message_new_signal(path, "org.freedesktop.portal.Request", "Response");
    const u32 ok   = 0;
    g_dbus.message_iter_init_append(s, &out);
    g_dbus.message_iter_append_basic(&out, T_U32, &ok);
    g_dbus.message_iter_open_container(&out, T_ARRAY, "{sv}", &pairs);
    g_dbus.message_iter_open_container(&pairs, T_PAIR, NULL, &pair);
    bus_put_text(&pair, "uris");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "as", &v);
    g_dbus.message_iter_open_container(&v, T_ARRAY, "s", &list);
    bus_put_text(&list, url);
    g_dbus.message_iter_close_container(&v, &list);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(&pairs, &pair);
    g_dbus.message_iter_close_container(&out, &pairs);
    g_dbus.connection_send(c, s, NULL);
    g_dbus.message_unref(s);
    g_dbus.connection_flush(c);
}

/**
 * Check that the panel of the desktop offers to save in the folder for downloads.
 * @param w (Win*)
 * @return (void)
 */
static void saving(Win* w) {
    OwnBus own;
    if (!own_bus_start(&own) || !bus_load()) {
        fprintf(stderr, "no dbus-daemon: saving through the portal was not tested\n");
        return;
    }
    bool* up = mmap(NULL, sizeof *up, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    const pid_t portal = fork();
    if (!portal) {
        DBusConnection* c = own_bus_name("org.freedesktop.portal.Desktop");
        *up               = true;
        while (g_dbus.connection_read_write(c, 1000))
            for (DBusMessage* m; (m = g_dbus.connection_pop_message(c)) != NULL;) {
                const char* call = g_dbus.message_get_member(m);
                if (g_dbus.message_get_type(m) == T_CALL && call && !strcmp(call, "SaveFile"))
                    save_there(c, m);
                g_dbus.message_unref(m);
            }
        _exit(0);
    }
    CHECK(own_bus_waits(up));
    portal_start();
    Buf path = {0}, want = {0};
    CHECK(plat_save_panel(w, "Start page.pdf", &path));
    buf_printf(&want, "%s/Start page.pdf", os_folder(OS_DOWNLOADS));
    CHECK_STR(buf_str(&path), buf_str(&want));
    buf_free(&path);
    buf_free(&want);
    portal_stop();
    kill(portal, SIGKILL);
    waitpid(portal, NULL, 0);
    own_bus_end(&own);
}

/**
 * Check that the screen hears of a download when its file has its name.
 * @return (void)
 */
static void finished(void) {
    ScratchPath dir;
    char path[600];
    CHECK(scratch_new(dir, "cblanded"));
    snprintf(path, sizeof path, "%s/x.txt", dir);
    app_download(0, S("data:text/plain,done"), S("x.txt"), path);
    rounds(1500);
    CHECK(str_eq(buf_str(&seen.landed), str_c(path)));
    scratch_free(dir);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    looked_up();
    alarm(120);
    bool busy;
    fake_with_net = true;
    CHECK(app_init(NULL, false, &busy));
    g_screen = &memory;
    running  = true;
    app_open_initial(NULL, 0);
    CHECK(app.wins.n == 1);
    Win* w = app.wins.p[0];
    in_push((InEvent){.kind = IN_FOCUS, .win = number_of(w), .down = true});
    rounds(200);
    CHECK(w->key);
    pictures(w);
    typing(w);
    alt_graph(w);
    popup_title(w);
    questions(w);
    fingers(w);
    second_start(w);
    dropping(w);
    leaving(w);
    readers(w);
    shortcuts();
    saving(w);
    finished();
    running = false;
    for (size_t i = 0; i < app.wins.n; i++)
        drop(app.wins.p[i]);
    app_free();
    in_free();
    buf_free(&seen.primary);
    buf_free(&seen.lent);
    buf_free(&seen.ask_name);
    buf_free(&seen.landed);
    TEST_DONE();
}
