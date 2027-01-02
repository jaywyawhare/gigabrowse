#include "../../src/shell/linux_app.h"
#include "../../src/shell/linux_bus.h"
#include "../../src/shell/vault.h"
#include "../test.h"
#include "own_bus.h"
#include <dlfcn.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define MOST 400000

typedef struct Fake {
    bool up, locked, hides, agrees, collection, broken;
    int prompts, sessions, items;
    size_t n;
    char data[MOST], profile[80];
} Fake;

static Fake* fake;

/**
 * Append a path.
 * @param it (DBusIter*)
 * @param path (const char*)
 * @return (void)
 */
static void put_path(DBusIter* it, const char* path) {
    g_dbus.message_iter_append_basic(it, T_PATH, &path);
}

/**
 * Append a list with one path or none.
 * @param it (DBusIter*)
 * @param path (const char*) or NULL
 * @return (void)
 */
static void put_paths(DBusIter* it, const char* path) {
    DBusIter in;
    g_dbus.message_iter_open_container(it, T_ARRAY, "o", &in);
    if (path)
        put_path(&in, path);
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Append a variant with an empty text.
 * @param it (DBusIter*)
 * @return (void)
 */
static void put_nothing(DBusIter* it) {
    DBusIter in;
    g_dbus.message_iter_open_container(it, T_VARIANT, "s", &in);
    bus_put_text(&in, "");
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Keep the bytes of a secret.
 * @param it (DBusIter*) at the structure
 * @return (void)
 */
static void keep(DBusIter* it) {
    DBusIter in, bytes;
    const char* p = NULL;
    int n         = 0;
    g_dbus.message_iter_recurse(it, &in);
    g_dbus.message_iter_next(&in);
    g_dbus.message_iter_next(&in);
    g_dbus.message_iter_recurse(&in, &bytes);
    g_dbus.message_iter_get_fixed_array(&bytes, &p, &n);
    fake->n = (size_t)CLAMP(n, 0, MOST);
    memcpy(fake->data, p, fake->n);
}

/**
 * Append the secret.
 * @param it (DBusIter*)
 * @return (void)
 */
static void give(DBusIter* it) {
    DBusIter in, bytes;
    const char* p = fake->data;
    g_dbus.message_iter_open_container(it, T_STRUCT, NULL, &in);
    put_path(&in, "/s");
    g_dbus.message_iter_open_container(&in, T_ARRAY, "y", &bytes);
    g_dbus.message_iter_close_container(&in, &bytes);
    g_dbus.message_iter_open_container(&in, T_ARRAY, "y", &bytes);
    g_dbus.message_iter_append_fixed_array(&bytes, T_BYTE, &p, (int)fake->n);
    g_dbus.message_iter_close_container(&in, &bytes);
    bus_put_text(&in, "text/plain");
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Read which profile is looked for.
 * @param it (DBusIter*) at the table of marks
 * @return (const char*) "" when it is not said
 */
static const char* profile_in(DBusIter* it) {
    DBusIter list, pair;
    g_dbus.message_iter_recurse(it, &list);
    for (; g_dbus.message_iter_get_arg_type(&list) == T_PAIR; g_dbus.message_iter_next(&list)) {
        g_dbus.message_iter_recurse(&list, &pair);
        const char* mark = bus_get_text(&pair);
        if (!strcmp(mark, "profile") || !strcmp(mark, "application"))
            return bus_get_text(&pair);
    }
    return "";
}

/**
 * Answer a call.
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool) false: with an error
 */
static bool serve(const char* call, DBusIter* in, DBusIter* out) {
    if (!strcmp(call, "OpenSession")) {
        put_nothing(out);
        put_path(out, "/s");
        fake->sessions++;
    } else if (!strcmp(call, "Close"))
        fake->sessions--;
    else if (!strcmp(call, "SearchItems")) {
        bool there = fake->items && !strcmp(profile_in(in), fake->profile);
        if (fake->broken)
            return false;
        put_paths(out, there && !fake->locked ? "/i" : NULL);
        put_paths(out, there && fake->locked && !fake->hides ? "/i" : NULL);
    } else if (!strcmp(call, "ReadAlias"))
        put_path(out, fake->collection ? "/c" : "/");
    else if (!strcmp(call, "Unlock")) {
        put_paths(out, NULL);
        put_path(out, fake->locked ? "/p" : "/");
    } else if (!strcmp(call, "CreateCollection")) {
        put_path(out, "/");
        put_path(out, "/p");
    } else if (!strcmp(call, "CreateItem")) {
        DBusIter table, pair;
        g_dbus.message_iter_recurse(in, &table);
        g_dbus.message_iter_next(&table);
        g_dbus.message_iter_recurse(&table, &pair);
        g_dbus.message_iter_next(&pair);
        bus_unwrap(&pair);
        snprintf(fake->profile, sizeof fake->profile, "%s", profile_in(&pair));
        g_dbus.message_iter_next(in);
        keep(in);
        fake->items++;
        put_path(out, "/i");
        put_path(out, "/");
    } else if (!strcmp(call, "SetSecret"))
        keep(in);
    else if (!strcmp(call, "GetSecret")) {
        if (fake->locked)
            return false;
        give(out);
    } else if (strcmp(call, "Prompt") != 0 && strcmp(call, "Dismiss") != 0)
        return false;
    return true;
}

/**
 * Be the service until the bus is gone.
 * @return (void)
 */
static void play(void) {
    DBusConnection* c = own_bus_name("org.freedesktop.secrets");
    fake->up          = true;
    while (g_dbus.connection_read_write(c, 1000))
        for (DBusMessage* m; (m = g_dbus.connection_pop_message(c)) != NULL;) {
            DBusIter in, out;
            const char* call = g_dbus.message_get_member(m);
            if (g_dbus.message_get_type(m) == T_CALL && call) {
                DBusMessage* r = g_dbus.message_new_method_return(m);
                g_dbus.message_iter_init(m, &in);
                g_dbus.message_iter_init_append(r, &out);
                if (!serve(call, &in, &out)) {
                    g_dbus.message_unref(r);
                    r = g_dbus.message_new_error(m, "org.example.No", "no");
                }
                g_dbus.connection_send(c, r, NULL);
                g_dbus.message_unref(r);
                if (!strcmp(call, "Prompt")) {
                    u32 no = !fake->agrees;
                    fake->prompts++;
                    fake->locked &= !fake->agrees;
                    fake->collection |= fake->agrees;
                    r = g_dbus.message_new_signal("/p", "org.freedesktop.Secret.Prompt",
                                                  "Completed");
                    g_dbus.message_iter_init_append(r, &out);
                    g_dbus.message_iter_append_basic(&out, T_BOOL, &no);
                    put_nothing(&out);
                    g_dbus.connection_send(c, r, NULL);
                    g_dbus.message_unref(r);
                }
                g_dbus.connection_flush(c);
            }
            g_dbus.message_unref(m);
        }
    _exit(0);
}

/**
 * Read a secret and compare it.
 * @param name (const char*)
 * @param want (Str)
 * @return (SecretState)
 */
static SecretState read_is(const char* name, Str want) {
    Buf b               = {0};
    const SecretState s = secret_read(name, &b);
    CHECK_STR(buf_str(&b), want);
    secret_free(&b);
    return s;
}

/**
 * Go through what can happen to one item.
 * @return (void)
 */
static void test_items(void) {
    Buf big          = {0};
    fake->collection = true;
    const Str first  = S("first\0with a zero\nand lines \xC3\xA9");
    CHECK(read_is("one", S("")) == SECRET_NONE);
    CHECK(secret_write("one", first) == SECRET_OK);
    CHECK(read_is("one", first) == SECRET_OK);
    CHECK(read_is("two", S("")) == SECRET_NONE);
    for (int i = 0; i < 300000; i++)
        buf_putc(&big, (char)('a' + i % 26));
    CHECK(secret_write("one", buf_str(&big)) == SECRET_OK);
    CHECK(read_is("one", buf_str(&big)) == SECRET_OK);
    CHECK(fake->items == 1);
    CHECK(secret_write("one", S("")) == SECRET_OK);
    CHECK(read_is("one", S("")) == SECRET_OK);
    CHECK(secret_write("one", first) == SECRET_OK);
    CHECK(fake->prompts == 0);
    buf_free(&big);
}

/**
 * Try a keyring that is locked: nothing in it may be taken for missing.
 * @return (void)
 */
static void test_locked(void) {
    const Str first = S("first\0with a zero\nand lines \xC3\xA9");
    for (int hides = 0; hides < 2; hides++) {
        fake->hides   = hides;
        fake->locked  = true;
        fake->agrees  = false;
        fake->prompts = 0;
        CHECK(read_is("one", S("")) == SECRET_DENIED);
        CHECK(secret_write("one", S("lost")) == SECRET_DENIED);
        CHECK(fake->prompts == 2);
        fake->agrees = true;
        CHECK(read_is("one", first) == SECRET_OK);
        CHECK(fake->prompts == 3);
        CHECK(fake->items == 1);
    }
    fake->broken = true;
    CHECK(read_is("one", S("")) == SECRET_FAILED);
    CHECK(secret_write("one", S("lost")) == SECRET_FAILED);
    fake->broken = false;
    CHECK(read_is("one", first) == SECRET_OK);
}

/**
 * Try a user who has no keyring yet.
 * @return (void)
 */
static void test_first(void) {
    fake->items      = 0;
    fake->collection = false;
    fake->agrees     = false;
    fake->prompts    = 0;
    CHECK(read_is("one", S("")) == SECRET_NONE);
    CHECK(fake->prompts == 0);
    CHECK(secret_write("one", S("x")) == SECRET_DENIED);
    fake->agrees = true;
    CHECK(secret_write("one", S("x")) == SECRET_OK);
    CHECK(read_is("one", S("x")) == SECRET_OK);
}

/**
 * Read the key that a browser made from Chromium has put into the keyring: only under its own name,
 * and only when the keyring opens.
 * @return (void)
 */
static void test_browser_key(void) {
    static const char key[] = "made-up key of a made-up browser";
    Buf b                   = {0};
    fake->items             = 1;
    fake->locked            = false;
    fake->n                 = sizeof key - 1;
    memcpy(fake->data, key, fake->n);
    snprintf(fake->profile, sizeof fake->profile, "chrome");
    CHECK(secret_shares() && secret_cookie_rounds() == 1);
    CHECK(secret_of_app("Chrome Safe Storage", "chrome", &b) == SECRET_OK);
    CHECK_STR(buf_str(&b), str_c(key));
    secret_free(&b);
    CHECK(secret_of_app("Brave Safe Storage", "brave", &b) == SECRET_NONE && !b.n);
    fake->locked = true;
    fake->agrees = false;
    CHECK(secret_of_app("Chrome Safe Storage", "chrome", &b) == SECRET_DENIED && !b.n);
    fake->locked = false;
    secret_free(&b);
}

/**
 * Run all tests.
 * @return (int) the exit status
 */
int main(void) {
    OwnBus own;
    CHECK(secret_write("x", S("in memory")) == SECRET_OK);
    CHECK(read_is("x", S("in memory")) == SECRET_OK);
    CHECK(secret_proves());
    CHECK(secret_owner("test"));
    fake = mmap(NULL, sizeof *fake, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (own_bus_start(&own) && bus_load()) {
        secrets_go_live();
        if (!secret_proves())
            CHECK(!secret_owner("show a password"));
        CHECK(read_is("one", S("")) == SECRET_NO_STORE);
        portal_start();
        CHECK(portal_bus() != NULL);
        CHECK(read_is("one", S("")) == SECRET_NO_STORE);
        pid_t service = fork();
        if (!service)
            play();
        CHECK(own_bus_waits(&fake->up));
        test_items();
        test_locked();
        test_first();
        test_browser_key();
        CHECK(portal_wait(50));
        CHECK(fake->sessions == 0);
        kill(service, SIGKILL);
        waitpid(service, NULL, 0);
        CHECK(read_is("one", S("")) == SECRET_NO_STORE);
        portal_stop();
    } else
        fprintf(stderr, "no dbus-daemon or no libdbus: the service was not tested\n");
    own_bus_end(&own);
    TEST_DONE();
}
