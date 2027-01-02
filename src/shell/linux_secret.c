#include "linux_app.h"
#include "linux_bus.h"
#include "vault.h"
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SERVICE "org.freedesktop.secrets"
#define ROOT "/org/freedesktop/secrets"
#define FACE "org.freedesktop.Secret."
#define PATH_CAP 256
#define CALL_MS 60000
#define PROMPT_MS 180000
#define POLKIT "org.freedesktop.PolicyKit1"
#define POLKIT_PATH "/org/freedesktop/PolicyKit1/Authority"
#define POLKIT_FACE "org.freedesktop.PolicyKit1.Authority"
#define OWNER_ACTION APP_ID ".owner"
#define T_U64 't'

#ifdef __ANDROID__
#define IN_FILE(name) true
#else
#define IN_FILE(name) false
#endif

static struct {
    bool live, matched;
    u32 asked;
    DBusMessage* reply;
    char prompt[PATH_CAP];
    bool answered, agreed;
    void (*locked)(void);
    f64 uncopy_at;
    DBusConnection* sys;
    int sysfd, ready;
    u32 proving, cancel;
    DBusMessage* proved;
    bool prove_done;
} on = {.sysfd = -1, .ready = -1};

static bool proof_ready(void);

/**
 * Have secrets go to the store of the user from now on.
 * @return (void)
 */
void secrets_go_live(void) { on.live = true; }

/**
 * Tell whether secrets are those of the user, not a script's.
 * @return (bool)
 */
bool secrets_live(void) { return on.live; }

/**
 * Tell whether secret_owner proves that the owner is there.
 * @return (bool)
 */
bool secret_proves(void) { return !on.live || proof_ready(); }

/**
 * Begin a call of the service.
 * @param path (const char*)
 * @param face (const char*) the end of the interface's name
 * @param name (const char*)
 * @param it (DBusIter*) for its arguments
 * @return (DBusMessage*)
 */
static DBusMessage* method(const char* path, const char* face, const char* name, DBusIter* it) {
    char whole[80];
    snprintf(whole, sizeof whole, FACE "%s", face);
    DBusMessage* m = g_dbus.message_new_method_call(SERVICE, path, whole, name);
    g_dbus.message_iter_init_append(m, it);
    return m;
}

/**
 * Wait for something from the service.
 * @param done (const bool*) set by secret_news
 * @param ms (f64)
 * @return (void)
 */
static void await(const bool* done, f64 ms) {
    for (f64 end = now_ms() + ms; !*done && portal_bus() && now_ms() < end;)
        if (!portal_wait(100))
            break;
}

/**
 * Send a call, free it and wait for the answer.
 * @param m (DBusMessage*)
 * @param it (DBusIter*) receives what the answer holds
 * @return (DBusMessage*) to be freed; NULL when it failed
 */
static DBusMessage* call(DBusMessage* m, DBusIter* it) {
    on.answered = false;
    on.reply    = NULL;
    on.asked    = portal_send(m);
    await(&on.answered, CALL_MS);
    DBusMessage* r = on.reply;
    on.asked       = 0;
    on.reply       = NULL;
    if (r && g_dbus.message_get_type(r) == T_REPLY && g_dbus.message_iter_init(r, it))
        return r;
    if (r)
        g_dbus.message_unref(r);
    return NULL;
}

/**
 * Let the service show its window when it needs the user, and wait for the end of that.
 * @param prompt (const char*) a path; "/" when there is nothing to ask
 * @return (bool) whether the user agreed
 */
static bool agreed(const char* prompt) {
    DBusIter it;
    if (!strcmp(prompt, "/"))
        return true;
    snprintf(on.prompt, sizeof on.prompt, "%s", prompt);
    DBusMessage* m = method(on.prompt, "Prompt", "Prompt", &it);
    bus_put_text(&it, "");
    on.answered = on.agreed = false;
    portal_send(m);
    await(&on.answered, PROMPT_MS);
    if (!on.answered && portal_bus())
        portal_send(method(on.prompt, "Prompt", "Dismiss", &it));
    on.prompt[0] = 0;
    return on.agreed;
}

/**
 * Send a call whose answer is a path and a prompt.
 * @param m (DBusMessage*)
 * @return (SecretState) SECRET_OK when it was done
 */
static SecretState act(DBusMessage* m) {
    DBusIter it;
    char prompt[PATH_CAP];
    DBusMessage* r = call(m, &it);
    if (!r)
        return SECRET_FAILED;
    g_dbus.message_iter_next(&it);
    snprintf(prompt, sizeof prompt, "%s", bus_get_text(&it));
    g_dbus.message_unref(r);
    return !*prompt ? SECRET_FAILED : agreed(prompt) ? SECRET_OK : SECRET_DENIED;
}

/**
 * Send a call whose answer says nothing.
 * @param m (DBusMessage*)
 * @return (SecretState)
 */
static SecretState told(DBusMessage* m) {
    on.answered = false;
    on.asked    = portal_send(m);
    await(&on.answered, CALL_MS);
    const bool ok = on.reply && g_dbus.message_get_type(on.reply) == T_REPLY;
    if (on.reply)
        g_dbus.message_unref(on.reply);
    on.reply = NULL;
    on.asked = 0;
    return ok ? SECRET_OK : SECRET_FAILED;
}

/**
 * Append the marks by which an item is found.
 * @param it (DBusIter*)
 * @param marks (const char* const[2][2]) names and values
 * @return (void)
 */
static void put_pairs(DBusIter* it, const char* const marks[2][2]) {
    DBusIter list, pair;
    g_dbus.message_iter_open_container(it, T_ARRAY, "{ss}", &list);
    for (size_t i = 0; i < 2; i++) {
        g_dbus.message_iter_open_container(&list, T_PAIR, NULL, &pair);
        bus_put_text(&pair, marks[i][0]);
        bus_put_text(&pair, marks[i][1]);
        g_dbus.message_iter_close_container(&list, &pair);
    }
    g_dbus.message_iter_close_container(it, &list);
}

/**
 * Append the marks by which our item is found.
 * @param it (DBusIter*)
 * @param name (const char*) of the profile
 * @return (void)
 */
static void put_marks(DBusIter* it, const char* name) {
    const char* const marks[2][2] = {{"xdg:schema", APP_ID ".passwords"}, {"profile", name}};
    put_pairs(it, marks);
}

/**
 * Append a secret as the service takes it.
 * @param it (DBusIter*)
 * @param session (const char*)
 * @param data (Str)
 * @return (void)
 */
static void put_secret(DBusIter* it, const char* session, Str data) {
    DBusIter in, bytes;
    const char* p = data.n ? data.p : "";
    g_dbus.message_iter_open_container(it, T_STRUCT, NULL, &in);
    g_dbus.message_iter_append_basic(&in, T_PATH, &session);
    g_dbus.message_iter_open_container(&in, T_ARRAY, "y", &bytes);
    g_dbus.message_iter_close_container(&in, &bytes);
    g_dbus.message_iter_open_container(&in, T_ARRAY, "y", &bytes);
    g_dbus.message_iter_append_fixed_array(&bytes, T_BYTE, &p, (int)data.n);
    g_dbus.message_iter_close_container(&in, &bytes);
    bus_put_text(&in, "text/plain; charset=utf8");
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Open a session with the service.
 * @param out (char*) its path, PATH_CAP
 * @return (bool) false when there is no service
 */
static bool open_session(char* out) {
    DBusIter it, v;
    if (!portal_bus())
        return false;
    if (!on.matched) {
        g_dbus.bus_add_match(portal_bus(),
                             "type='signal',interface='" FACE "Prompt',member='Completed'", NULL);
        on.matched = true;
    }
    DBusMessage* m = method(ROOT, "Service", "OpenSession", &it);
    bus_put_text(&it, "plain");
    g_dbus.message_iter_open_container(&it, T_VARIANT, "s", &v);
    bus_put_text(&v, "");
    g_dbus.message_iter_close_container(&it, &v);
    DBusMessage* r = call(m, &it);
    if (!r)
        return false;
    g_dbus.message_iter_next(&it);
    snprintf(out, PATH_CAP, "%s", bus_get_text(&it));
    g_dbus.message_unref(r);
    return out[0] == '/';
}

/**
 * Look for an item by its marks.
 * @param marks (const char* const[2][2])
 * @param out (char*) its path, PATH_CAP
 * @return (SecretState) SECRET_NONE when there is none that the service can see
 */
static SecretState search_marks(const char* const marks[2][2], char* out) {
    DBusIter it, list;
    *out           = 0;
    DBusMessage* m = method(ROOT, "Service", "SearchItems", &it);
    put_pairs(&it, marks);
    DBusMessage* r = call(m, &it);
    if (!r)
        return SECRET_FAILED;
    for (int i = 0; i < 2 && !*out && g_dbus.message_iter_get_arg_type(&it) == T_ARRAY; i++) {
        g_dbus.message_iter_recurse(&it, &list);
        snprintf(out, PATH_CAP, "%s", bus_get_text(&list));
        g_dbus.message_iter_next(&it);
    }
    g_dbus.message_unref(r);
    return *out ? SECRET_OK : SECRET_NONE;
}

/**
 * Have an item or a collection opened.
 * @param path (const char*)
 * @return (SecretState)
 */
static SecretState unlock(const char* path) {
    DBusIter it, list;
    DBusMessage* m = method(ROOT, "Service", "Unlock", &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "o", &list);
    g_dbus.message_iter_append_basic(&list, T_PATH, &path);
    g_dbus.message_iter_close_container(&it, &list);
    return act(m);
}

/**
 * Find the collection that new items go to.
 * @param out (char*) its path, PATH_CAP; "/" when there is none
 * @return (SecretState)
 */
static SecretState collection(char* out) {
    DBusIter it;
    DBusMessage* m = method(ROOT, "Service", "ReadAlias", &it);
    bus_put_text(&it, "default");
    DBusMessage* r = call(m, &it);
    if (!r)
        return SECRET_FAILED;
    snprintf(out, PATH_CAP, "%s", bus_get_text(&it));
    g_dbus.message_unref(r);
    return *out == '/' ? SECRET_OK : SECRET_FAILED;
}

/**
 * Find an item by its marks and open it. A store that hides what is locked is opened first.
 * @param marks (const char* const[2][2])
 * @param item (char*) its path, PATH_CAP
 * @param into (char*) the collection when there is no item, PATH_CAP
 * @return (SecretState)
 */
static SecretState reach_marks(const char* const marks[2][2], char* item, char* into) {
    SecretState s = search_marks(marks, item);
    if (s == SECRET_NONE) {
        s = collection(into);
        if (s != SECRET_OK || !strcmp(into, "/"))
            return s == SECRET_OK ? SECRET_NONE : s;
        s = unlock(into);
        if (s == SECRET_OK)
            s = search_marks(marks, item);
    }
    return s == SECRET_OK ? unlock(item) : s;
}

/**
 * Find our item and open it.
 * @param name (const char*)
 * @param item (char*) its path, PATH_CAP
 * @param into (char*) the collection when there is no item, PATH_CAP
 * @return (SecretState)
 */
static SecretState reach(const char* name, char* item, char* into) {
    const char* const marks[2][2] = {{"xdg:schema", APP_ID ".passwords"}, {"profile", name}};
    return reach_marks(marks, item, into);
}

/**
 * Read the value of an item.
 * @param item (const char*)
 * @param session (const char*)
 * @param out (Buf*)
 * @return (SecretState)
 */
static SecretState take(const char* item, const char* session, Buf* out) {
    DBusIter it, in, bytes;
    const char* p  = NULL;
    int n          = 0;
    DBusMessage* m = method(item, "Item", "GetSecret", &it);
    g_dbus.message_iter_append_basic(&it, T_PATH, &session);
    DBusMessage* r = call(m, &it);
    if (!r)
        return SECRET_FAILED;
    bool ok = g_dbus.message_iter_get_arg_type(&it) == T_STRUCT;
    if (ok) {
        g_dbus.message_iter_recurse(&it, &in);
        g_dbus.message_iter_next(&in);
        g_dbus.message_iter_next(&in);
        ok = g_dbus.message_iter_get_arg_type(&in) == T_ARRAY &&
             g_dbus.message_iter_get_element_type(&in) == T_BYTE;
    }
    if (ok) {
        g_dbus.message_iter_recurse(&in, &bytes);
        g_dbus.message_iter_get_fixed_array(&bytes, &p, &n);
        if (n > 0) {
            buf_reserve(out, (size_t)n + 1);
            buf_put(out, p, (size_t)n);
        }
    }
    g_dbus.message_unref(r);
    return ok ? SECRET_OK : SECRET_FAILED;
}

/**
 * Make a new item.
 * @param into (const char*) a collection
 * @param session (const char*)
 * @param name (const char*)
 * @param data (Str)
 * @return (SecretState)
 */
static SecretState create(const char* into, const char* session, const char* name, Str data) {
    static const char* const labels[SECRET__N] = {
        APP_NAME " Passwords", APP_NAME " Payment Cards", APP_NAME " Passkeys",
        APP_NAME " Sync",      APP_NAME " Locked Spaces", APP_NAME " Phones"};
    DBusIter it, table, pair, v;
    u32 yes        = 1;
    DBusMessage* m = method(into, "Collection", "CreateItem", &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &table);
    g_dbus.message_iter_open_container(&table, T_PAIR, NULL, &pair);
    bus_put_text(&pair, FACE "Item.Label");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "s", &v);
    bus_put_text(&v, labels[secret_kind(name, NULL)]);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(&table, &pair);
    g_dbus.message_iter_open_container(&table, T_PAIR, NULL, &pair);
    bus_put_text(&pair, FACE "Item.Attributes");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "a{ss}", &v);
    put_marks(&v, name);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(&table, &pair);
    g_dbus.message_iter_close_container(&it, &table);
    put_secret(&it, session, data);
    g_dbus.message_iter_append_basic(&it, T_BOOL, &yes);
    return act(m);
}

/**
 * Have the service make the collection that is missing; it asks the user for a password.
 * @param out (char*) its path, PATH_CAP
 * @return (SecretState)
 */
static SecretState create_collection(char* out) {
    DBusIter it, table, pair, v;
    DBusMessage* m = method(ROOT, "Service", "CreateCollection", &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &table);
    g_dbus.message_iter_open_container(&table, T_PAIR, NULL, &pair);
    bus_put_text(&pair, FACE "Collection.Label");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "s", &v);
    bus_put_text(&v, "Default");
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(&table, &pair);
    g_dbus.message_iter_close_container(&it, &table);
    bus_put_text(&it, "default");
    const SecretState s = act(m);
    if (s != SECRET_OK)
        return s;
    return collection(out) == SECRET_OK && strcmp(out, "/") != 0 ? SECRET_OK : SECRET_FAILED;
}

/**
 * End a session.
 * @param session (const char*)
 * @return (void)
 */
static void close_session(const char* session) {
    DBusIter it;
    if (portal_bus())
        portal_send(method(session, "Session", "Close", &it));
}

/**
 * Read a secret.
 * @param name (const char*)
 * @param out (Buf*) empty; free it with secret_free
 * @return (SecretState)
 */
SecretState secret_read(const char* name, Buf* out) {
    char session[PATH_CAP], item[PATH_CAP], into[PATH_CAP];
    if (!on.live)
        return secret_stand_read(name, out);
    if (IN_FILE(name))
        return secret_file_read(name, out);
    if (!bus_clean(name))
        return SECRET_FAILED;
    if (!open_session(session))
        return SECRET_NO_STORE;
    SecretState s = reach(name, item, into);
    if (s == SECRET_OK)
        s = take(item, session, out);
    close_session(session);
    return s;
}

/**
 * Read the password that a browser made from Chromium has put into the keyring. The keyring may ask
 * the user to unlock it.
 * @param application (const char*) the name that the browser files it under
 * @param out (Buf*) empty; free it with secret_free
 * @return (SecretState)
 */
SecretState secret_keyring_of(const char* application, Buf* out) {
    char session[PATH_CAP], item[PATH_CAP], into[PATH_CAP];
    const char* const marks[2][2] = {{"xdg:schema", "chrome_libsecret_os_crypt_password_v2"},
                                     {"application", application}};
    if (!open_session(session))
        return SECRET_NO_STORE;
    SecretState s = reach_marks(marks, item, into);
    if (s == SECRET_OK)
        s = take(item, session, out);
    close_session(session);
    return s;
}

/**
 * Store a secret in the place of the one that is there.
 * @param name (const char*)
 * @param data (Str)
 * @return (SecretState)
 */
SecretState secret_write(const char* name, Str data) {
    char session[PATH_CAP], item[PATH_CAP], into[PATH_CAP];
    DBusIter it;
    if (!on.live)
        return secret_stand_write(name, data);
    if (IN_FILE(name))
        return secret_file_write(name, data);
    if (!bus_clean(name) || data.n > INT32_MAX)
        return SECRET_FAILED;
    if (!open_session(session))
        return SECRET_NO_STORE;
    SecretState s = reach(name, item, into);
    if (s == SECRET_OK) {
        DBusMessage* m = method(item, "Item", "SetSecret", &it);
        put_secret(&it, session, data);
        s = told(m);
    } else if (s == SECRET_NONE) {
        s = strcmp(into, "/") ? SECRET_OK : create_collection(into);
        if (s == SECRET_OK)
            s = create(into, session, name, data);
    }
    close_session(session);
    return s;
}

/**
 * Tell that there is no store in a file.
 * @param path (const char*)
 * @param password (const char*)
 * @return (bool)
 */
bool secret_store_file(const char* path, const char* password) { return false; }

/**
 * Look at a message of the session's bus.
 * @param message (void*) a DBusMessage
 * @return (void)
 */
void secret_news(void* message) {
    DBusMessage* m = message;
    DBusIter it;
    u32 yes          = 1;
    const int type   = g_dbus.message_get_type(m);
    const char* path = g_dbus.message_get_path(m);
    const char* face = g_dbus.message_get_interface(m);
    if (type == T_REPLY || type == T_ERROR) {
        if (on.asked && g_dbus.message_get_reply_serial(m) == on.asked) {
            on.reply    = g_dbus.message_ref(m);
            on.answered = true;
        }
        return;
    }
    if (!g_dbus.message_iter_init(m, &it) || g_dbus.message_iter_get_arg_type(&it) != T_BOOL)
        return;
    if (g_dbus.message_is_signal(m, FACE "Prompt", "Completed")) {
        if (!path || !on.prompt[0] || strcmp(path, on.prompt) != 0)
            return;
        g_dbus.message_iter_get_basic(&it, &yes);
        on.agreed   = !yes;
        on.answered = true;
    } else if (on.locked && face && str_ends(str_c(face), S(".ScreenSaver")) &&
               g_dbus.message_is_signal(m, face, "ActiveChanged")) {
        g_dbus.message_iter_get_basic(&it, &yes);
        if (yes)
            on.locked();
    }
}

/**
 * Have a function called whenever the screen is locked.
 * @param locked (void (*)(void))
 * @return (void)
 */
void secret_watch_lock(void (*locked)(void)) {
    if (!on.live || !portal_bus())
        return;
    on.locked = locked;
    g_dbus.bus_add_match(portal_bus(), "type='signal',member='ActiveChanged'", NULL);
}

/**
 * Take a copied secret off the clipboard, unless something else was copied since.
 * @return (void)
 */
void secret_uncopy(void) {
    secret_free(&secret_stand_in.clip);
    if (on.uncopy_at && g_screen)
        g_screen->disown();
    on.uncopy_at = 0;
}

/**
 * Put a secret on the clipboard for a while, marked so that programs which keep what was copied
 * leave it out.
 * @param s (Str)
 * @return (bool)
 */
bool secret_copy(Str s) {
    if (!on.live) {
        secret_free(&secret_stand_in.clip);
        buf_puts(&secret_stand_in.clip, s);
        return true;
    }
    if (!g_screen)
        return false;
    g_screen->own(false, s, true);
    on.uncopy_at = now_ms() + SECRET_COPY_S * 1000;
    return true;
}

/**
 * Note that something else is on the clipboard.
 * @return (void)
 */
void secret_replaced(void) { on.uncopy_at = 0; }

/**
 * Take a copied secret away when its time is over.
 * @return (f64) now_ms when to call this again
 */
f64 secret_pump(void) {
    if (on.uncopy_at && now_ms() >= on.uncopy_at)
        secret_uncopy();
    return on.uncopy_at ? on.uncopy_at : INFINITY;
}

/**
 * Connect to the system bus.
 * @return (bool)
 */
static bool sys_open(void) {
    DBusError e;
    if (on.sys)
        return true;
    if (!bus_load())
        return false;
    g_dbus.error_init(&e);
    on.sys = g_dbus.bus_get_private(1, &e);
    g_dbus.error_free(&e);
    if (!on.sys)
        return false;
    g_dbus.connection_set_exit_on_disconnect(on.sys, 0);
    if (!g_dbus.connection_get_unix_fd(on.sys, &on.sysfd))
        on.sysfd = -1;
    return true;
}

/**
 * Take replies of the system bus.
 * @return (void)
 */
static void sys_take(void) {
    DBusMessage* m;
    if (!on.sys)
        return;
    if (!g_dbus.connection_read_write(on.sys, 0)) {
        on.prove_done = true;
        return;
    }
    while ((m = g_dbus.connection_pop_message(on.sys))) {
        const int type = g_dbus.message_get_type(m);
        if (on.proving && (type == T_REPLY || type == T_ERROR) &&
            g_dbus.message_get_reply_serial(m) == on.proving) {
            on.proved     = g_dbus.message_ref(m);
            on.prove_done = true;
        }
        g_dbus.message_unref(m);
    }
}

/**
 * Send a call on the system bus and wait for the answer.
 * @param m (DBusMessage*)
 * @param ms (int)
 * @return (DBusMessage*) to be freed; NULL when it failed
 */
static DBusMessage* sys_call(DBusMessage* m, int ms) {
    if (!m || !sys_open()) {
        if (m)
            g_dbus.message_unref(m);
        return NULL;
    }
    on.prove_done = false;
    on.proved     = NULL;
    on.proving    = 0;
    g_dbus.connection_send(on.sys, m, &on.proving);
    g_dbus.connection_flush(on.sys);
    g_dbus.message_unref(m);
    for (f64 end = now_ms() + ms; !on.prove_done && on.sys && now_ms() < end;) {
        sys_take();
        if (on.prove_done)
            break;
        if (portal_bus()) {
            if (!portal_wait(50))
                break;
        } else {
            struct pollfd f = {on.sysfd, POLLIN, 0};
            poll(&f, 1, 50);
        }
    }
    DBusMessage* r = on.proved;
    on.proving     = 0;
    on.proved      = NULL;
    if (r && g_dbus.message_get_type(r) == T_REPLY)
        return r;
    if (r)
        g_dbus.message_unref(r);
    return NULL;
}

/**
 * Tell whether a name has an owner on the system bus.
 * @param name (const char*)
 * @return (bool)
 */
static bool sys_has(const char* name) {
    DBusIter it;
    DBusMessage* m = g_dbus.message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                    "org.freedesktop.DBus", "NameHasOwner");
    if (!m)
        return false;
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, name);
    return bus_take_bool(sys_call(m, 5000));
}

/**
 * Read the start time of this process, in ticks after boot.
 * @param out (u64*)
 * @return (bool)
 */
static bool start_ticks(u64* out) {
    char line[512];
    FILE* f = fopen("/proc/self/stat", "r");
    char* p;
    if (!f || !fgets(line, sizeof line, f)) {
        if (f)
            fclose(f);
        return false;
    }
    fclose(f);
    p = strrchr(line, ')');
    if (!p)
        return false;
    p++;
    for (int field = 3; field <= 22; field++) {
        while (*p == ' ')
            p++;
        if (field == 22) {
            *out = strtoull(p, NULL, 10);
            return *out != 0;
        }
        while (*p && *p != ' ')
            p++;
    }
    return false;
}

/**
 * Append the polkit subject of this process.
 * @param it (DBusIter*)
 * @return (bool)
 */
static bool put_subject(DBusIter* it) {
    DBusIter sub, dict;
    u32 pid     = (u32)getpid();
    u64 started = 0;
    if (!start_ticks(&started))
        return false;
    g_dbus.message_iter_open_container(it, T_STRUCT, NULL, &sub);
    bus_put_text(&sub, "unix-process");
    g_dbus.message_iter_open_container(&sub, T_ARRAY, "{sv}", &dict);
    bus_put_option(&dict, "pid", T_U32, &pid);
    bus_put_option(&dict, "start-time", T_U64, &started);
    g_dbus.message_iter_close_container(&sub, &dict);
    g_dbus.message_iter_close_container(it, &sub);
    return true;
}

/**
 * Append one polkit detail.
 * @param it (DBusIter*)
 * @param key (const char*)
 * @param value (const char*)
 * @return (void)
 */
static void put_detail(DBusIter* it, const char* key, const char* value) {
    DBusIter pair;
    g_dbus.message_iter_open_container(it, T_PAIR, NULL, &pair);
    bus_put_text(&pair, key);
    bus_put_text(&pair, value);
    g_dbus.message_iter_close_container(it, &pair);
}

/**
 * Stop a polkit check that is still waiting for the user.
 * @param cancel (const char*)
 * @return (void)
 */
static void cancel_auth(const char* cancel) {
    DBusIter stop;
    DBusMessage* c = g_dbus.message_new_method_call(POLKIT, POLKIT_PATH, POLKIT_FACE,
                                                    "CancelCheckAuthorization");
    DBusMessage* r;
    if (!c)
        return;
    g_dbus.message_iter_init_append(c, &stop);
    bus_put_text(&stop, cancel);
    r = sys_call(c, 5000);
    if (r)
        g_dbus.message_unref(r);
}

/**
 * Ask polkit whether this process may act, optionally with a password prompt.
 * @param flags (u32) 1 to allow the authentication agent
 * @param why (const char*) or NULL
 * @param known (bool*) set when polkit answered for our action; may be NULL
 * @return (int) 1 authorized, 0 not, -1 when polkit cannot say
 */
static int authority(u32 flags, const char* why, bool* known) {
    DBusIter it, details, result;
    u32 yes = 0;
    char cancel[32];
    if (known)
        *known = false;
    if (!sys_open() || !sys_has(POLKIT))
        return -1;
    DBusMessage* m =
        g_dbus.message_new_method_call(POLKIT, POLKIT_PATH, POLKIT_FACE, "CheckAuthorization");
    if (!m)
        return -1;
    g_dbus.message_iter_init_append(m, &it);
    if (!put_subject(&it)) {
        g_dbus.message_unref(m);
        return -1;
    }
    bus_put_text(&it, OWNER_ACTION);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{ss}", &details);
    if (why && bus_clean(why))
        put_detail(&details, "polkit.message", why);
    g_dbus.message_iter_close_container(&it, &details);
    g_dbus.message_iter_append_basic(&it, T_U32, &flags);
    snprintf(cancel, sizeof cancel, "g%u", ++on.cancel);
    bus_put_text(&it, flags ? cancel : "");
    DBusMessage* r = sys_call(m, flags ? PROMPT_MS : 5000);
    if (!r && flags)
        cancel_auth(cancel);
    if (!r || !g_dbus.message_iter_init(r, &it) ||
        g_dbus.message_iter_get_arg_type(&it) != T_STRUCT) {
        if (r)
            g_dbus.message_unref(r);
        return -1;
    }
    g_dbus.message_iter_recurse(&it, &result);
    if (g_dbus.message_iter_get_arg_type(&result) == T_BOOL)
        g_dbus.message_iter_get_basic(&result, &yes);
    g_dbus.message_unref(r);
    if (known)
        *known = true;
    return yes ? 1 : 0;
}

/**
 * Tell whether polkit knows the action that asks for the owner.
 * @return (bool)
 */
static bool proof_ready(void) {
    bool known = false;
    if (on.ready < 0) {
        authority(0, NULL, &known);
        on.ready = known;
    }
    return on.ready;
}

/**
 * Ask before a password is shown.
 * @param why (const char*) goes on after "Browser is trying to"
 * @return (bool)
 */
bool secret_owner(const char* why) {
    if (!on.live)
        return secret_stand_ask(why);
    if (secret_proves())
        return authority(1, why, NULL) > 0;
    Buf b = {0};
    buf_printf(&b, "Do you want to %s?", why);
    const bool yes =
        app.wins.n && ask_dialog(app_front(), 1, "Is this you?", buf_str(&b), S(""), NULL, NULL);
    buf_free(&b);
    return yes;
}
