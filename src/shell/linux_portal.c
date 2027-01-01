#include "linux_app.h"
#include "linux_bus.h"
#include "links.h"
#include "os.h"
#include <poll.h>
#include <stdio.h>

static struct {
    DBusConnection* c;
    int fd, dark;
    u32 asked[2];
    bool has_accent;
    Color accent;
    char path[256];
    bool answered, failed;
    VEC(char*) files;
    char session[256], request[256];
    bool short_done, short_ok, shortcuts;
    u32 token;
} bus = {.fd = -1, .dark = -1};

static const char* const portal_name = "org.freedesktop.portal.Desktop";
static const char* const portal_path = "/org/freedesktop/portal/desktop";
static const char* const settings    = "org.freedesktop.portal.Settings";
static const char* const looks       = "org.freedesktop.appearance";
static const char* const shortcuts   = "org.freedesktop.portal.GlobalShortcuts";

/**
 * Send a message and free it.
 * @param m (DBusMessage*)
 * @return (u32) its serial
 */
static u32 post(DBusMessage* m) {
    u32 serial = 0;
    g_dbus.connection_send(bus.c, m, &serial);
    g_dbus.connection_flush(bus.c);
    g_dbus.message_unref(m);
    return serial;
}

/**
 * Send a message, free it and wait for the answer.
 * @param m (DBusMessage*)
 * @param ms (int)
 * @return (DBusMessage*) to be freed; NULL when it failed
 */
static DBusMessage* call(DBusMessage* m, int ms) {
    DBusError e;
    g_dbus.error_init(&e);
    DBusMessage* r = g_dbus.connection_send_with_reply_and_block(bus.c, m, ms, &e);
    if (!r)
        LOGI("portal", "%s: %s", e.name ? e.name : "?", e.message ? e.message : "");
    g_dbus.error_free(&e);
    g_dbus.message_unref(m);
    return r;
}

/**
 * Take a setting of the desktop.
 * @param accent (bool) the accent color, else whether it is dark
 * @param it (DBusIter*) its value
 * @return (void)
 */
static void look(bool accent, DBusIter* it) {
    int type = bus_unwrap(it);
    if (!accent && type == T_U32) {
        u32 v = 0;
        g_dbus.message_iter_get_basic(it, &v);
        bus.dark = v == 1;
    } else if (accent && type == T_STRUCT) {
        f64 rgb[3] = {-1, -1, -1};
        DBusIter in;
        g_dbus.message_iter_recurse(it, &in);
        for (int i = 0; i < 3 && g_dbus.message_iter_get_arg_type(&in) == T_DOUBLE; i++) {
            g_dbus.message_iter_get_basic(&in, &rgb[i]);
            g_dbus.message_iter_next(&in);
        }
        bus.has_accent =
            rgb[0] >= 0 && rgb[1] >= 0 && rgb[2] >= 0 && rgb[0] <= 1 && rgb[1] <= 1 && rgb[2] <= 1;
        bus.accent = (Color){(f32)rgb[0], (f32)rgb[1], (f32)rgb[2], 1};
    }
}

/**
 * Take the answer of the panel for files.
 * @param it (DBusIter*) a number, 0 for a choice, then a table
 * @return (void)
 */
static void chosen(DBusIter* it) {
    u32 failed = 1;
    if (g_dbus.message_iter_get_arg_type(it) == T_U32)
        g_dbus.message_iter_get_basic(it, &failed);
    bus.answered = true;
    if (failed || !g_dbus.message_iter_next(it) || g_dbus.message_iter_get_arg_type(it) != T_ARRAY)
        return;
    DBusIter pairs, pair, list;
    g_dbus.message_iter_recurse(it, &pairs);
    for (; g_dbus.message_iter_get_arg_type(&pairs) == T_PAIR; g_dbus.message_iter_next(&pairs)) {
        g_dbus.message_iter_recurse(&pairs, &pair);
        if (strcmp(bus_get_text(&pair), "uris") != 0 || bus_unwrap(&pair) != T_ARRAY)
            continue;
        g_dbus.message_iter_recurse(&pair, &list);
        while (g_dbus.message_iter_get_arg_type(&list) == T_STRING && bus.files.n < 1000)
            vec_push(&bus.files, str_dupz(str_c(bus_get_text(&list))));
    }
}

/**
 * Take the answer of a request for the session or the shortcuts.
 * @param it (DBusIter*) a number, 0 for a choice, then a table
 * @return (void)
 */
static void took_shortcut(DBusIter* it) {
    u32 failed = 1;
    if (g_dbus.message_iter_get_arg_type(it) == T_U32)
        g_dbus.message_iter_get_basic(it, &failed);
    bus.short_done = true;
    bus.short_ok   = !failed;
    if (failed || !g_dbus.message_iter_next(it) || g_dbus.message_iter_get_arg_type(it) != T_ARRAY)
        return;
    DBusIter pairs, pair;
    g_dbus.message_iter_recurse(it, &pairs);
    for (; g_dbus.message_iter_get_arg_type(&pairs) == T_PAIR; g_dbus.message_iter_next(&pairs)) {
        g_dbus.message_iter_recurse(&pairs, &pair);
        if (strcmp(bus_get_text(&pair), "session_handle") != 0)
            continue;
        int type = bus_unwrap(&pair);
        if (type == T_STRING || type == T_PATH)
            snprintf(bus.session, sizeof bus.session, "%s", bus_get_text(&pair));
    }
}

/**
 * Handle a message that has come.
 * @param m (DBusMessage*)
 * @return (bool) whether the look of the desktop may have changed
 */
static bool handle(DBusMessage* m) {
    DBusIter it;
    int type   = g_dbus.message_get_type(m);
    u32 answer = type == T_REPLY || type == T_ERROR ? g_dbus.message_get_reply_serial(m) : 0;
    if (!g_dbus.message_iter_init(m, &it))
        return false;
    for (int i = 0; i < 2; i++)
        if (answer && answer == bus.asked[i]) {
            bus.asked[i] = 0;
            if (type == T_REPLY)
                look(i == 1, &it);
            return true;
        }
    if (g_dbus.message_is_signal(m, "org.freedesktop.portal.Request", "Response")) {
        const char* path = g_dbus.message_get_path(m);
        if (path && bus.path[0] && !strcmp(path, bus.path))
            chosen(&it);
        else if (path && bus.request[0] && !strcmp(path, bus.request))
            took_shortcut(&it);
    } else if (g_dbus.message_is_signal(m, settings, "SettingChanged") &&
               !strcmp(bus_get_text(&it), looks)) {
        const char* key = bus_get_text(&it);
        if (!strcmp(key, "color-scheme") || !strcmp(key, "accent-color")) {
            look(key[0] == 'a', &it);
            return true;
        }
    } else if (g_dbus.message_is_signal(m, shortcuts, "Activated")) {
        const char* session = bus_get_text(&it);
        if (session && bus.session[0] && !strcmp(session, bus.session) &&
            !strcmp(bus_get_text(&it), "quick"))
            in_push((InEvent){.kind = IN_QUICK});
    }
    return false;
}

/**
 * Handle all that has come over the bus.
 * @return (bool) whether the look of the desktop may have changed
 */
static bool take_all(void) {
    DBusMessage* m;
    bool changed = false;
    if (!g_dbus.connection_read_write(bus.c, 0)) {
        portal_stop();
        bus.answered = true;
        return false;
    }
    while (bus.c && (m = g_dbus.connection_pop_message(bus.c))) {
        changed |= handle(m);
        ax_news(m);
        secret_news(m);
        services_news(m);
        g_dbus.message_unref(m);
    }
    return changed;
}

/**
 * Handle what has come over the bus.
 * @return (void)
 */
void portal_pump(void) {
    if (bus.c && take_all())
        plat_apply_theme(app.prof.set.theme);
    services_pump();
}

/**
 * Ask for a setting; the answer comes later.
 * @param key (const char*)
 * @return (u32) the serial of the question
 */
static u32 ask_look(const char* key) {
    DBusIter it;
    DBusMessage* m = g_dbus.message_new_method_call(portal_name, portal_path, settings, "Read");
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, looks);
    bus_put_text(&it, key);
    return post(m);
}

/**
 * Connect to the bus of the session and ask how the desktop looks.
 * @return (void)
 */
void portal_start(void) {
    DBusError e;
    if (!getenv("DBUS_SESSION_BUS_ADDRESS") || !bus_load())
        return;
    g_dbus.error_init(&e);
    bus.c = g_dbus.bus_get_private(0, &e);
    g_dbus.error_free(&e);
    if (!bus.c)
        return;
    g_dbus.connection_set_exit_on_disconnect(bus.c, 0);
    if (!g_dbus.connection_get_unix_fd(bus.c, &bus.fd))
        bus.fd = -1;
    g_dbus.bus_add_match(bus.c,
                         "type='signal',interface='org.freedesktop.portal.Settings',"
                         "member='SettingChanged',arg0='org.freedesktop.appearance'",
                         NULL);
    g_dbus.bus_add_match(bus.c,
                         "type='signal',interface='org.freedesktop.portal.Request',"
                         "member='Response'",
                         NULL);
    g_dbus.bus_add_match(bus.c,
                         "type='signal',interface='org.freedesktop.portal.GlobalShortcuts',"
                         "member='Activated'",
                         NULL);
    ax_start(bus.c);
    bus.asked[0] = ask_look("color-scheme");
    bus.asked[1] = ask_look("accent-color");
    for (f64 end = now_ms() + 50; bus.c && bus.asked[0] && now_ms() < end;) {
        g_dbus.connection_read_write(bus.c, 10);
        take_all();
    }
}

/**
 * Leave the bus.
 * @return (void)
 */
void portal_stop(void) {
    services_stop();
    ax_stop();
    ax_start(NULL);
    if (bus.c && bus.session[0])
        post(g_dbus.message_new_method_call(portal_name, bus.session,
                                            "org.freedesktop.portal.Session", "Close"));
    bus.session[0] = 0;
    bus.shortcuts  = false;
    if (bus.c) {
        g_dbus.connection_close(bus.c);
        g_dbus.connection_unref(bus.c);
    }
    bus.c  = NULL;
    bus.fd = -1;
}

/**
 * Return the descriptor to wait on.
 * @return (int) -1 without a bus
 */
int portal_fd(void) { return bus.fd; }

/**
 * Return the connection to the bus of the session.
 * @return (void*) a DBusConnection, or NULL
 */
void* portal_bus(void) { return bus.c; }

/**
 * Send a message of another file and free it.
 * @param message (void*) a DBusMessage
 * @return (u32) its serial
 */
u32 portal_send(void* message) { return post(message); }

/**
 * Wait shortly for the bus while pages stand still.
 * @param ms (int)
 * @return (bool) false when the display is gone or the program is to end
 */
bool portal_wait(int ms) {
    struct pollfd f[2] = {{bus.fd, POLLIN, 0}, {g_screen ? g_screen->fd() : -1, POLLIN, 0}};
    poll(f, 2, ms);
    portal_pump();
    return !app_ending() && (!g_screen || g_screen->pump());
}

/**
 * Tell whether the desktop is dark.
 * @return (int) 1 dark, 0 light, -1 unknown
 */
int portal_dark(void) { return bus.dark; }

/**
 * Tell the accent color of the desktop.
 * @param out (Color*)
 * @return (bool) false when it has none
 */
bool portal_accent(Color* out) {
    if (bus.has_accent)
        *out = bus.accent;
    return bus.has_accent;
}

/**
 * Append the types that a page asks for as the filter of the panel.
 * @param options (DBusIter*)
 * @param accept (Str) as in the attribute of that name
 * @return (void)
 */
static void put_filter(DBusIter* options, Str accept) {
    DBusIter pair, v, list, one, rules, rule;
    g_dbus.message_iter_open_container(options, T_PAIR, NULL, &pair);
    bus_put_text(&pair, "filters");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "a(sa(us))", &v);
    g_dbus.message_iter_open_container(&v, T_ARRAY, "(sa(us))", &list);
    for (int all = 0; all < 2; all++) {
        Str left = all ? S("*") : accept;
        g_dbus.message_iter_open_container(&list, T_STRUCT, NULL, &one);
        bus_put_text(&one, tr(all ? "All files" : "Files for this page"));
        g_dbus.message_iter_open_container(&one, T_ARRAY, "(us)", &rules);
        while (left.n) {
            ptrdiff_t comma = str_find_ch(left, ',');
            Str type        = str_trim(comma < 0 ? left : str_sub(left, 0, (size_t)comma));
            left            = comma < 0 ? S("") : str_sub(left, (size_t)comma + 1, left.n);
            u32 mime        = str_find_ch(type, '/') >= 0;
            char* text      = NULL;
            Buf b           = {0};
            buf_puts(&b, type.n && type.p[0] == '.' ? S("*") : S(""));
            buf_puts(&b, type);
            text = str_dupz(buf_str(&b));
            buf_free(&b);
            if (type.n && strlen(text) >= type.n && bus_clean(text)) {
                g_dbus.message_iter_open_container(&rules, T_STRUCT, NULL, &rule);
                g_dbus.message_iter_append_basic(&rule, T_U32, &mime);
                bus_put_text(&rule, text);
                g_dbus.message_iter_close_container(&rules, &rule);
            }
            free(text);
        }
        g_dbus.message_iter_close_container(&one, &rules);
        g_dbus.message_iter_close_container(&list, &one);
    }
    g_dbus.message_iter_close_container(&v, &list);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(options, &pair);
}

/**
 * Append the folder that the panel for a new file starts in; without one a desktop may offer the
 * root of the file system, where nothing can be saved.
 * @param options (DBusIter*)
 * @param folder (const char*)
 * @return (void)
 */
static void put_folder(DBusIter* options, const char* folder) {
    DBusIter pair, v, bytes;
    g_dbus.message_iter_open_container(options, T_PAIR, NULL, &pair);
    bus_put_text(&pair, "current_folder");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "ay", &v);
    g_dbus.message_iter_open_container(&v, T_ARRAY, "y", &bytes);
    g_dbus.message_iter_append_fixed_array(&bytes, T_BYTE, &folder, (int)strlen(folder) + 1);
    g_dbus.message_iter_close_container(&v, &bytes);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(options, &pair);
}

/**
 * Tell whether the panel for files has been answered.
 * @return (bool)
 */
static bool panel_done(void) {
    portal_pump();
    return bus.answered;
}

/**
 * Let the user choose files in the panel of the desktop, with pages standing still.
 * @param p (PWin*)
 * @param f (const AskFile*)
 * @param name (const char*) of a new file, as it is offered
 * @param accept (Str) what a page asks for
 * @param each (void (*)(void*, Str)) gets every path
 * @param ud (void*)
 * @return (int) how many; -1: there is no portal
 */
int portal_choose(PWin* p, const AskFile* f, const char* name, Str accept, void (*each)(void*, Str),
                  void* ud) {
    DBusIter it, options;
    if (!bus.c)
        return -1;
    DBusMessage* m = g_dbus.message_new_method_call(portal_name, portal_path,
                                                    "org.freedesktop.portal.FileChooser",
                                                    f->save ? "SaveFile" : "OpenFile");
    u32 yes        = 1;
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, g_screen->parent(p));
    bus_put_text(&it, tr(f->save ? "Save as" : f->dirs ? "Open a folder" : "Open a file"));
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &options);
    if (f->multiple)
        bus_put_option(&options, "multiple", T_BOOL, &yes);
    if (f->dirs)
        bus_put_option(&options, "directory", T_BOOL, &yes);
    if (f->save && bus_clean(name))
        bus_put_option(&options, "current_name", T_STRING, &name);
    if (f->save)
        put_folder(&options, os_folder(OS_DOWNLOADS));
    if (str_trim(accept).n && accept.n < 4096)
        put_filter(&options, accept);
    g_dbus.message_iter_close_container(&it, &options);
    bus.answered   = false;
    bus.path[0]    = 0;
    DBusMessage* r = call(m, 5000);
    if (!r)
        return -1;
    if (g_dbus.message_iter_init(r, &it))
        snprintf(bus.path, sizeof bus.path, "%s", bus_get_text(&it));
    g_dbus.message_unref(r);
    if (!bus.path[0])
        return -1;
    ask_wait(p->w, panel_done);
    if (!bus.answered && bus.c)
        post(g_dbus.message_new_method_call(portal_name, bus.path, "org.freedesktop.portal.Request",
                                            "Close"));
    bus.path[0] = 0;
    int n       = 0;
    for (size_t i = 0; i < bus.files.n; i++) {
        Str url = str_c(bus.files.p[i]);
        Buf b   = {0};
        if (str_starts(url, S("file:///")))
            url_percent_decode(str_sub(url, 7, url.n), &b);
        if (b.n && !memchr(b.p, 0, b.n)) {
            each(ud, buf_str(&b));
            n++;
        }
        buf_free(&b);
        free(bus.files.p[i]);
    }
    bus.files.n = 0;
    return n;
}

/**
 * Tell whether the desktop portal has global shortcuts.
 * @return (bool)
 */
static bool shortcuts_there(void) {
    DBusIter it;
    DBusMessage *m, *r;
    u32 version = 0;
    if (!bus.c)
        return false;
    m = g_dbus.message_new_method_call(portal_name, portal_path, "org.freedesktop.DBus.Properties",
                                       "Get");
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, shortcuts);
    bus_put_text(&it, "version");
    r = call(m, 2000);
    if (!r)
        return false;
    if (g_dbus.message_iter_init(r, &it) && bus_unwrap(&it) == T_U32)
        g_dbus.message_iter_get_basic(&it, &version);
    g_dbus.message_unref(r);
    return version > 0;
}

/**
 * Wait until a portal request has been answered.
 * @param ms (int)
 * @return (bool) false when it failed or did not come
 */
static bool wait_shortcut(int ms) {
    for (f64 end = now_ms() + ms; bus.c && !bus.short_done && now_ms() < end;)
        if (!portal_wait(50))
            break;
    bus.request[0] = 0;
    return bus.short_done && bus.short_ok;
}

/**
 * Write the trigger of a key as the shortcuts specification has it.
 * @param k (const QuickKey*)
 * @param out (char[40])
 * @return (void)
 */
static void trigger_of(const QuickKey* k, char out[40]) {
    char key[8];
    int f = 0;
    snprintf(key, sizeof key, "%s", k->name);
    if (k->name[0] == 'f' && sscanf(k->name, "f%d", &f) == 1 && f >= 1 && f <= 12)
        snprintf(key, sizeof key, "F%d", f);
    snprintf(out, 40, "%s%s%s%s%s", k->ctrl ? "CTRL+" : "", k->alt ? "ALT+" : "",
             k->shift ? "SHIFT+" : "", k->cmd ? "LOGO+" : "", key);
}

/**
 * Append one shortcut to bind, with its name and preferred trigger.
 * @param it (DBusIter*) an array of (sa{sv})
 * @param k (const QuickKey*)
 * @return (void)
 */
static void put_shortcut(DBusIter* it, const QuickKey* k) {
    DBusIter one, options;
    char trigger[40];
    const char *id = "quick", *about = "Quick window";
    trigger_of(k, trigger);
    g_dbus.message_iter_open_container(it, T_STRUCT, NULL, &one);
    bus_put_text(&one, id);
    g_dbus.message_iter_open_container(&one, T_ARRAY, "{sv}", &options);
    bus_put_option(&options, "description", T_STRING, &about);
    const char* pref = trigger;
    bus_put_option(&options, "preferred_trigger", T_STRING, &pref);
    g_dbus.message_iter_close_container(&one, &options);
    g_dbus.message_iter_close_container(it, &one);
}

/**
 * Close the session of the shortcuts, if there is one.
 * @return (void)
 */
static void drop_session(void) {
    if (bus.c && bus.session[0])
        post(g_dbus.message_new_method_call(portal_name, bus.session,
                                            "org.freedesktop.portal.Session", "Close"));
    bus.session[0] = 0;
    bus.shortcuts  = false;
}

/**
 * Send a portal request and wait for its answer.
 * @param m (DBusMessage*)
 * @param ms (int)
 * @return (bool) false when it failed
 */
static bool ask_portal(DBusMessage* m, int ms) {
    DBusIter it;
    DBusMessage* r = call(m, 5000);
    if (!r)
        return false;
    bus.request[0] = 0;
    if (g_dbus.message_iter_init(r, &it))
        snprintf(bus.request, sizeof bus.request, "%s", bus_get_text(&it));
    g_dbus.message_unref(r);
    bus.short_done = bus.short_ok = false;
    return bus.request[0] && wait_shortcut(ms);
}

/**
 * Open a session of the shortcuts portal.
 * @return (bool) false when it failed
 */
static bool open_shortcuts(void) {
    DBusIter it, options;
    DBusMessage* m;
    char token[32];
    bus.token++;
    snprintf(token, sizeof token, "quick%u", bus.token);
    m = g_dbus.message_new_method_call(portal_name, portal_path, shortcuts, "CreateSession");
    g_dbus.message_iter_init_append(m, &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &options);
    const char* handle = token;
    bus_put_option(&options, "handle_token", T_STRING, &handle);
    bus_put_option(&options, "session_handle_token", T_STRING, &handle);
    g_dbus.message_iter_close_container(&it, &options);
    return ask_portal(m, 8000) && bus.session[0];
}

/**
 * Bind the key of the quick window in the session that is open.
 * @param k (const QuickKey*)
 * @return (bool) false when it failed
 */
static bool bind_quick(const QuickKey* k) {
    DBusIter it, options, list;
    DBusMessage* m;
    char token[32], parent[80] = "";
    if (app.wins.n && app_front() && app_front()->plat && g_screen && g_screen->parent)
        snprintf(parent, sizeof parent, "%s", g_screen->parent(app_front()->plat));
    bus.token++;
    snprintf(token, sizeof token, "bind%u", bus.token);
    m = g_dbus.message_new_method_call(portal_name, portal_path, shortcuts, "BindShortcuts");
    g_dbus.message_iter_init_append(m, &it);
    const char* session = bus.session;
    g_dbus.message_iter_append_basic(&it, T_PATH, &session);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "(sa{sv})", &list);
    put_shortcut(&list, k);
    g_dbus.message_iter_close_container(&it, &list);
    bus_put_text(&it, parent);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &options);
    const char* handle = token;
    bus_put_option(&options, "handle_token", T_STRING, &handle);
    g_dbus.message_iter_close_container(&it, &options);
    return ask_portal(m, 120000);
}

/**
 * Take a key from the desktop portal for the quick window, or give it back.
 * @param k (const QuickKey*) NULL for none
 * @return (bool) false when the portal is missing or will not take it
 */
bool portal_quick_grab(const QuickKey* k) {
    if (!k) {
        drop_session();
        return true;
    }
    if (!shortcuts_there())
        return false;
    drop_session();
    if (!open_shortcuts() || !bind_quick(k)) {
        drop_session();
        return false;
    }
    bus.shortcuts = true;
    return true;
}

/**
 * Show a file in the file manager.
 * @param path (const char*)
 * @return (bool) false when there is none that can
 */
bool portal_show_file(const char* path) {
    DBusIter it, list;
    Buf url = {0};
    if (!bus.c)
        return false;
    DBusMessage* m = g_dbus.message_new_method_call("org.freedesktop.FileManager1",
                                                    "/org/freedesktop/FileManager1",
                                                    "org.freedesktop.FileManager1", "ShowItems");
    buf_puts(&url, S("file://"));
    url_percent_encode(str_c(path), "path", &url);
    buf_putc(&url, 0);
    g_dbus.message_iter_init_append(m, &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "s", &list);
    bus_put_text(&list, url.p);
    g_dbus.message_iter_close_container(&it, &list);
    bus_put_text(&it, "");
    DBusMessage* r = call(m, 3000);
    buf_free(&url);
    if (r)
        g_dbus.message_unref(r);
    return r != NULL;
}
