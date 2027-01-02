#include "../../src/shell/native.h"
#include "ext_app.h"
#include <stdatomic.h>
#include <fcntl.h>
#ifdef __linux__
#include <dlfcn.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#endif
#include <signal.h>
#include <sys/stat.h>

#define ID "abcdefghijklmnopabcdefghijklmnop"
#define APP "org.example.keys"

static const Route routes[] = {{"/p", "text/html", "<!doctype html><title>One</title>", 0, 0, 0, 0},
                               {0}};

static const char* self;

/**
 * Write a message.
 * @param s (const char*)
 * @return (bool)
 */
static bool host_say(const char* s) {
    Buf b = {0};
    native_put(&b, str_c(s));
    const bool ok = os_write(1, b.p, b.n);
    buf_free(&b);
    return ok;
}

/**
 * Do what a message says.
 * @param s (Str)
 * @param origin (const char*) the argument it was started with
 * @return (bool) false: end
 */
static bool host_do(Str s, const char* origin) {
    if (str_find(s, S("\"flood\"")) >= 0)
        while (host_say("{\"n\":1}")) {
        }
    if (str_find(s, S("\"hang\"")) >= 0) {
        signal(SIGTERM, SIG_IGN);
        for (;;)
            os_sleep(1000);
    }
    if (str_find(s, S("\"huge\"")) >= 0)
        os_write(1, "\xff\xff\xff\x7f", 4);
    else if (str_find(s, S("\"junk\"")) >= 0)
        host_say("{\"n\":");
    else if (str_find(s, S("\"end\"")) >= 0)
        return false;
    else if (str_find(s, S("\"about\"")) >= 0) {
        int open = 0;
        for (int fd = 3; fd < 256; fd++)
            open += fcntl(fd, F_GETFD) >= 0;
        char out[300];
        snprintf(out, sizeof out, "{\"origin\":\"%s\",\"open\":%d,\"mark\":%s}", origin, open,
                 getenv("NATIVE_TEST_MARK") ? "true" : "false");
        host_say(out);
    } else {
        Buf b = {0};
        buf_printf(&b, "{\"echo\":" STR_FMT "}", STR_ARG(s));
        native_put(&b, S(""));
        host_say(b.p);
        buf_free(&b);
    }
    return true;
}

/**
 * Be the program that an extension talks with.
 * @param origin (const char*)
 * @return (int)
 */
static int host(const char* origin) {
    Buf b = {0};
    for (;;) {
        Str json;
        size_t used;
        buf_reserve(&b, b.n + 65536);
        const ptrdiff_t n = os_read(0, b.p + b.n, 65536);
        if (n <= 0)
            return 0;
        b.n += (size_t)n;
        while (native_frame(buf_str(&b), &json, &used) == FRAME_WHOLE) {
            if (!host_do(json, origin))
                return 3;
            memmove(b.p, b.p + used, b.n - used);
            b.n -= used;
        }
    }
}

/**
 * Put a manifest together.
 * @param b (Buf*) emptied first
 * @param name (const char*)
 * @param path (const char*)
 * @param id (const char*)
 * @return (Str)
 */
static Str manifest(Buf* b, const char* name, const char* path, const char* id) {
    b->n = 0;
    buf_printf(b,
               "{\"name\":\"%s\",\"description\":\"Keeps keys\",\"path\":\"%s\",\"type\":\"stdio\","
               "\"allowed_origins\":[\"chrome-extension://%s/\"]}",
               name, path, id);
    return buf_str(b);
}

/**
 * Read a manifest and forget what it says.
 * @param json (Str)
 * @param name (Str)
 * @param id (Str)
 * @return (NativeFind)
 */
static NativeFind reads(Str json, Str name, Str id) {
    NativeApp a        = {0};
    const NativeFind f = native_read(json, name, id, &a);
    CHECK((f == NATIVE_FOUND) == (a.program != NULL));
    native_app_free(&a);
    return f;
}

/**
 * Names and manifests, right and wrong ones.
 * @return (void)
 */
static void test_manifests(void) {
    static const char* const wrong[] = {"",    ".a",   "a.",  "a..b", "A.b",
                                        "a/b", "../a", "a b", "a-b",  "a\"b"};
    Buf b                            = {0};
    CHECK(native_name_ok(S(APP)) && native_name_ok(S("com.1password.1password")));
    for (size_t i = 0; i < ARRAY_LEN(wrong); i++)
        CHECK(!native_name_ok(str_c(wrong[i])));
    Str m = manifest(&b, APP, "/bin/echo", ID);
    CHECK(reads(m, S(APP), S(ID)) == NATIVE_FOUND);
    CHECK(reads(m, S("org.example.other"), S(ID)) == NATIVE_MISSING);
    CHECK(reads(m, S(APP), S("bbcdefghijklmnopabcdefghijklmnop")) == NATIVE_BARRED);
    CHECK(reads(m, S(APP), S("abcdefghijklmnopabcdefghijklmno")) == NATIVE_BARRED);
    CHECK(reads(manifest(&b, APP, "/bin/echo", "*"), S(APP), S(ID)) == NATIVE_BARRED);
    CHECK(reads(manifest(&b, APP, "echo", ID), S(APP), S(ID)) == NATIVE_MISSING);
    CHECK(reads(manifest(&b, APP, "../echo", ID), S(APP), S(ID)) == NATIVE_MISSING);
    CHECK(reads(manifest(&b, APP, "/bin/\\u0000echo", ID), S(APP), S(ID)) == NATIVE_MISSING);
    CHECK(reads(S("[]"), S(APP), S(ID)) == NATIVE_MISSING);
    CHECK(reads(S(""), S(APP), S(ID)) == NATIVE_MISSING);
    buf_free(&b);
}

/**
 * Change some bytes of a text.
 * @param b (Buf*)
 * @param r (u32*)
 * @return (void)
 */
static void damage(Buf* b, u32* r) {
    for (int n = 1 + (int)(*r >> 8 & 3); n-- > 0 && b->n;) {
        *r             = *r * 1664525 + 1013904223;
        const size_t i = (*r >> 8) % b->n;
        if (*r & 64)
            b->p[i] = (char)(*r >> 20);
        else if (*r & 32)
            b->n = i;
        else
            b->p[i] = "\"\\{}[],:0/"[(*r >> 20) % 10];
    }
}

/**
 * Damaged manifests and messages are refused or read, and nothing else happens.
 * @return (void)
 */
static void test_damaged(void) {
    u32 r = 7;
    Buf m = {0}, b = {0};
    for (int i = 0; i < 60000; i++) {
        manifest(&m, APP, "/bin/echo", ID);
        damage(&m, &r);
        char* own = str_dupz(buf_str(&m));
        reads(str_n(own, m.n), S(APP), S(ID));
        free(own);
        b.n = 0;
        native_put(&b, S("{\"a\":[1,2,{\"b\":\"\\u00e9\"}]}"));
        native_put(&b, S("true"));
        damage(&b, &r);
        own    = str_dupz(buf_str(&b));
        Str in = str_n(own, b.n), json;
        size_t used;
        while (native_frame(in, &json, &used) == FRAME_WHOLE) {
            CHECK(used <= in.n && json.p >= in.p && json.p + json.n <= in.p + in.n && used > 4);
            in = str_sub(in, used, in.n);
        }
        free(own);
    }
    buf_free(&m);
    buf_free(&b);
}

#ifdef __linux__
typedef struct FakeUsers {
    const char* group;
    char* member;
    gid_t primary;
    gid_t other;
    int failing;
    bool unlisted;
} FakeUsers;

static const FakeUsers* fake;
static atomic_int fake_at, fake_reading, fake_overlaps;

/**
 * Stand in for the account of this user while `fake` is set.
 * @param uid (uid_t)
 * @param p (struct passwd*)
 * @param room (char*)
 * @param n (size_t)
 * @param found (struct passwd**)
 * @return (int)
 */
int getpwuid_r(uid_t uid, struct passwd* p, char* room, size_t n, struct passwd** found) {
    if (!fake)
        return ((int (*)(uid_t, struct passwd*, char*, size_t, struct passwd**))dlsym(
            RTLD_NEXT, "getpwuid_r"))(uid, p, room, n, found);
    *p     = (struct passwd){.pw_name = "me", .pw_uid = uid, .pw_gid = fake->primary};
    *found = p;
    return 0;
}

/**
 * Stand in for the group of a file while `fake` is set.
 * @param gid (gid_t)
 * @param g (struct group*)
 * @param room (char*)
 * @param n (size_t)
 * @param found (struct group**)
 * @return (int)
 */
int getgrgid_r(gid_t gid, struct group* g, char* room, size_t n, struct group** found) {
    static char* members[2];
    if (!fake)
        return ((int (*)(gid_t, struct group*, char*, size_t, struct group**))dlsym(
            RTLD_NEXT, "getgrgid_r"))(gid, g, room, n, found);
    members[0] = fake->member;
    *g         = (struct group){.gr_name = (char*)fake->group, .gr_gid = gid, .gr_mem = members};
    *found     = g;
    return 0;
}

/**
 * Start the list of accounts anew; a second reader at once would lose its place.
 * @return (void)
 */
void setpwent(void) {
    if (!fake) {
        ((void (*)(void))dlsym(RTLD_NEXT, "setpwent"))();
        return;
    }
    atomic_fetch_add(&fake_overlaps, atomic_fetch_add(&fake_reading, 1) != 0);
    atomic_store(&fake_at, 0);
}

/**
 * Close the list of accounts.
 * @return (void)
 */
void endpwent(void) {
    if (!fake)
        ((void (*)(void))dlsym(RTLD_NEXT, "endpwent"))();
    else
        atomic_fetch_sub(&fake_reading, 1);
}

/**
 * List this account and one other while `fake` is set; the list can fail after this account.
 * @return (struct passwd*)
 */
struct passwd* getpwent(void) {
    static struct passwd p;
    if (!fake)
        return ((struct passwd * (*)(void)) dlsym(RTLD_NEXT, "getpwent"))();
    const int at = atomic_fetch_add(&fake_at, 1) + fake->unlisted;
    os_sleep(2);
    if (at == 0) {
        p = (struct passwd){.pw_name = "me", .pw_uid = getuid(), .pw_gid = fake->primary};
        return &p;
    }
    if (fake->failing) {
        errno = fake->failing;
        return NULL;
    }
    if (at > 1) {
        errno = ENOENT;
        return NULL;
    }
    p = (struct passwd){.pw_name = "you", .pw_uid = getuid() + 1, .pw_gid = fake->other};
    return &p;
}

/**
 * Ask many times whether a file is trusted.
 * @param arg (void*) its path
 * @return (void*) NULL: it always was
 */
static void* ask_often(void* arg) {
    Buf real   = {0};
    bool every = true;
    for (int i = 0; i < 20; i++)
        every &= native_sound(arg, true, &real);
    buf_free(&real);
    return every ? NULL : arg;
}

/**
 * A file that a group may write to is trusted when that group is the user's private one only.
 * @param file (const char*)
 * @return (void)
 */
static void test_group(const char* file) {
    struct stat is;
    Buf real = {0};
    CHECK(!chmod(file, 0770) && !stat(file, &is));
    const gid_t gid   = is.st_gid;
    FakeUsers private = {"me", NULL, gid, gid + 1};
    FakeUsers wrong[] = {{"users", NULL, gid, gid + 1},
                         {"me", "you", gid, gid + 1},
                         {"me", NULL, gid, gid},
                         {"me", NULL, gid + 1, gid + 2},
                         {"me", NULL, gid, gid + 1, .failing = EIO},
                         {"me", NULL, gid, gid + 1, .unlisted = true}};
    fake              = &private;
    CHECK(gid == 0 || native_sound(file, true, &real));
    private.member = "me";
    CHECK(gid == 0 || native_sound(file, true, &real));
    for (size_t i = 0; gid && i < ARRAY_LEN(wrong); i++) {
        fake = &wrong[i];
        CHECK(!native_sound(file, true, &real));
    }
    fake = &private;
    pthread_t two[2];
    void* refused[2] = {0};
    for (int i = 0; gid && i < 2; i++)
        CHECK(!pthread_create(&two[i], NULL, ask_often, (void*)file));
    for (int i = 0; gid && i < 2; i++)
        CHECK(!pthread_join(two[i], &refused[i]) && !refused[i]);
    CHECK(!atomic_load(&fake_overlaps));
    fake = NULL;
    CHECK(!chmod(file, 0700));
    buf_free(&real);
}
#endif

/**
 * Only files that others cannot change are trusted.
 * @return (void)
 */
static void test_sound(void) {
    char dir[700], file[800], link[800];
    Buf real = {0};
    snprintf(dir, sizeof dir, "%s/sound", fx_dir);
    snprintf(file, sizeof file, "%s/f", dir);
    snprintf(link, sizeof link, "%s/l", dir);
    CHECK(os_make_dir(dir) && file_write(file, S("x")) && !symlink(file, link));
    CHECK(!chmod(file, 0600) && native_sound(file, false, &real));
    CHECK(!native_sound(file, true, &real));
    CHECK(!chmod(file, 0700) && native_sound(file, true, &real));
    CHECK(native_sound(link, true, &real) && str_ends(str_c(real.p), S("/f")));
    CHECK(!chmod(file, 0722) && !native_sound(file, true, &real));
    CHECK(!chmod(file, 0702) && !native_sound(link, true, &real));
    CHECK(!chmod(file, 0700) && !chmod(dir, 0777) && !native_sound(file, true, &real));
    CHECK(!chmod(dir, 0700) && native_sound(file, true, &real));
    CHECK(!native_sound(dir, false, &real) && !native_sound("/dev/null", false, &real));
#ifdef __linux__
    test_group(file);
#endif
    buf_free(&real);
}

static atomic_int woken;

/**
 * Note that there is something new.
 * @return (void)
 */
static void on_wake(void) { atomic_fetch_add(&woken, 1); }

/**
 * Wait until a program has said something or has ended.
 * @param r (NativeRun*)
 * @param out (Buf*) emptied first
 * @param why (const char**)
 * @return (bool) it has said something
 */
static bool wait_for(NativeRun* r, Buf* out, const char** why) {
    const f64 end = now_ms() + 20000;
    out->n        = 0;
    while (now_ms() < end) {
        if (native_hear(r, out))
            return true;
        if (native_over(r, why))
            return false;
        os_sleep(1);
    }
    CHECK(!"in time");
    return false;
}

/**
 * Programs that answer, end, hang, flood and break the rules.
 * @return (void)
 */
static void test_runs(void) {
    static const char* const bad[] = {"\"end\"", "\"huge\"", "\"junk\""};
    const char* why                = NULL;
    Buf b                          = {0};
    setenv("NATIVE_TEST_MARK", "1", 1);
    NativeRun* r = native_start(self, "chrome-extension://" ID "/", on_wake);
    CHECK(r != NULL);
    if (!r)
        return;
    CHECK(native_say(r, S("{\"do\":\"about\"}")) && wait_for(r, &b, &why));
    CHECK_STR(buf_str(&b), S("{\"origin\":\"chrome-extension://" ID "/\",\"open\":0,\"mark\":"
                             "false}"));
    Buf big = {0};
    buf_putc(&big, '"');
    for (int i = 0; i < 900000; i++)
        buf_putc(&big, 'a');
    buf_putc(&big, '"');
    CHECK(native_say(r, buf_str(&big)) && wait_for(r, &b, &why) && b.n == big.n + 9);
    native_stop(r);
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        r = native_start(self, "chrome-extension://" ID "/", on_wake);
        CHECK(r && native_say(r, str_c(bad[i])) && !wait_for(r, &b, &why) && why);
        native_stop(r);
    }
    r        = native_start(self, "chrome-extension://" ID "/", on_wake);
    size_t n = 0;
    CHECK(r && native_say(r, S("\"flood\"")));
    while (wait_for(r, &b, &why))
        n++;
    CHECK(n > 1000 && n <= 5000 && why && strstr(why, "too many"));
    native_stop(r);
    r = native_start(self, "chrome-extension://" ID "/", on_wake);
    CHECK(r && native_say(r, S("\"hang\"")));
    for (n = 0; n < 40 && native_say(r, buf_str(&big)); n++) {
    }
    CHECK(n > 10 && n < 40);
    native_stop(r);
    const f64 from = now_ms();
    native_quit();
    CHECK(now_ms() - from < 5000);
    CHECK(!native_start("/nowhere/program", "x", on_wake));
    CHECK(atomic_load(&woken) > 0);
    native_quit();
    buf_free(&b);
    buf_free(&big);
}

#define MANIFEST(perms)                                                                            \
    "{\"manifest_version\":3,\"name\":\"Keys\",\"version\":\"1\",\"permissions\":[\"storage\""     \
    "" perms "],\"background\":{\"service_worker\":\"sw.js\"}}"
#define OWN {"sw.js", "0;"}, {"o.html", "<!doctype html><title>Own</title>"}
#define LATER                                                                                      \
    "{\"manifest_version\":3,\"name\":\"Later\",\"version\":\"1\",\"optional_permissions\":["      \
    "\"nativeMessaging\"],\"background\":{\"service_worker\":\"sw.js\"}}"

static const FxFile with[]    = {{"manifest.json", MANIFEST(",\"nativeMessaging\"")}, OWN},
                    without[] = {{"manifest.json", MANIFEST("")}, OWN},
                    later[]   = {{"manifest.json", LATER}, OWN};

#define SEND(what)                                                                                 \
    "window.r = '-'; chrome.runtime.sendNativeMessage('" APP "', " what                            \
    ").then(v => r = JSON.stringify(v), e => r = e.message); 1"
#define PORT                                                                                       \
    "window.r = ''; window.p = chrome.runtime.connectNative('" APP "'); "                          \
    "p.onMessage.addListener(m => r += JSON.stringify(m)); p.onDisconnect.addListener(() => "      \
    "r += 'gone:' + (chrome.runtime.lastError ? chrome.runtime.lastError.message : '')); "         \
    "p.postMessage(1); 1"
#define BUTTON(text) "[...document.querySelectorAll('a')].find(a => a.textContent == '" text "')"
#define BARRED "Access to the specified native messaging host is forbidden."

/**
 * Return where this system's other browser has its manifests, below HOME.
 * @return (const char*)
 */
static const char* chrome_hosts(void) {
    static char dir[200];
    snprintf(dir, sizeof dir, "%s/NativeMessagingHosts", os_app_folder("Chrome"));
    return dir;
}

/**
 * Put a manifest with a name where the browser looks for it.
 * @param name (const char*)
 * @param id (const char*)
 * @param folder (const char*) below HOME
 * @return (void)
 */
static void put_named(const char* name, const char* id, const char* folder) {
    char path[900];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/%s", fx_dir, folder);
    CHECK(os_make_dirs(path));
    snprintf(path + strlen(path), 100, "/%s.json", name);
    CHECK(file_write(path, manifest(&b, name, self, id)));
    CHECK(!chmod(path, 0644));
    buf_free(&b);
}

/**
 * Put a manifest where the browser looks for it.
 * @param id (const char*)
 * @param folder (const char*) below HOME
 * @return (void)
 */
static void put_manifest(const char* id, const char* folder) { put_named(APP, id, folder); }

/**
 * Check that the page in front is the question, then answer it.
 * @param answer (const char*) script that finds the button
 * @return (void)
 */
static void reply(const char* answer) {
    EVAL("document.querySelector('h1').textContent", "Let this extension talk with an app?");
    EVAL("[...document.querySelectorAll('.both .name')].map(e => e.textContent).join()",
         "Keys," APP);
    press(answer);
}

/**
 * Find the tab with the page of an extension again.
 * @param id (int) Tab.id
 * @return (void)
 */
static void go_to(int id) {
    Win* w = app.wins.p[0];
    for (size_t i = 0; i < w->tabs.n; i++)
        if (w->tabs.p[i]->id == id)
            win_select(w, (int)i);
    CHECK(front()->id == id);
}

/**
 * An extension talks with the program once the user has said yes, and only then.
 * @return (void)
 */
static void test_browser(void) {
    Ext* e = install(with, ARRAY_LEN(with));
    if (!e)
        return;
    const int id = own_page(e, "o.html")->id;
    EVAL(SEND("2"), "1");
    EVAL("r", "Specified native messaging host not found.");
    EVAL("window.r = '-'; chrome.runtime.sendNativeMessage('../x', 1).catch(e => r = e.message); 1",
         "1");
    EVAL("r", "Invalid native messaging host name specified.");
    put_manifest(ID, chrome_hosts());
    EVAL(SEND("2"), "1");
    EVAL("r", BARRED);
    put_manifest(e->id, chrome_hosts());
    EVAL(SEND("2"), "1");
    rest(100);
    reply(BUTTON("Don\xE2\x80\x99t Allow"));
    go_to(id);
    EVAL("r", BARRED);
    EVAL(SEND("2"), "1");
    EVAL("r", BARRED);
    CHECK(front()->id == id && e->apps.n == 1 && !e->apps.p[0].yes);
    win_open(app.wins.p[0], S("about:extensions"), true, -1);
    rest(60);
    press(BUTTON("Allowed"));
    CHECK(e->apps.n && e->apps.p[0].yes);
    go_to(id);
    EVAL(SEND("{a: [2, '\xC3\xA9']}"), "1");
    EVAL("r", "{\"echo\":{\"a\":[2,\"\xC3\xA9\"]}}");
    EVAL(PORT, "1");
    EVAL("r", "{\"echo\":1}");
    EVAL("p.postMessage({do: 'junk'}); 1", "1");
    EVAL("r", "{\"echo\":1}gone:Error when communicating with the native messaging host.");
    EVAL(PORT, "1");
    EVAL("r", "{\"echo\":1}");
    win_open(app.wins.p[0], S("about:extensions"), true, -1);
    rest(60);
    press(BUTTON("Not Allowed"));
    go_to(id);
    EVAL("r", "{\"echo\":1}gone:" BARRED);
    apps_free(e);
    EVAL(PORT, "1");
    EVAL("p.postMessage(2); 1", "1");
    rest(60);
    reply(BUTTON("Allow"));
    go_to(id);
    EVAL("r", "{\"echo\":1}{\"echo\":2}");
    EVAL("p.disconnect(); r += '.'", "{\"echo\":1}{\"echo\":2}.");
    apps_free(e);
    EVAL(SEND("2"), "1");
    rest(60);
    CHECK(front()->id != id);
    win_close_tab(app.wins.p[0], app.wins.p[0]->active);
    go_to(id);
    EVAL("r", BARRED);
    CHECK(e->apps.n == 1 && e->apps.p[0].passing);
}

/**
 * An extension takes a question back while the user reads it and has another one wait: the answer
 * to the first is none to the second.
 * @return (void)
 */
static void test_swapped(void) {
    Ext* e = ext_find(str_c(exts.p[0]->id));
    apps_free(e);
    put_named("org.example.second", e->id, chrome_hosts());
    const int id = own_page(e, "o.html")->id;
    EVAL(PORT, "1");
    EVAL("window.q = chrome.runtime.connectNative('org.example.second'); 1", "1");
    rest(60);
    const int page = front()->id;
    CHECK(page != id);
    go_to(id);
    EVAL("p.disconnect(); 1", "1");
    rest(60);
    go_to(page);
    reply(BUTTON("Allow"));
    CHECK(!e->apps.n);
    EVAL("[...document.querySelectorAll('.both .name')].map(e => e.textContent).join()",
         "Keys,org.example.second");
    press(BUTTON("Don\xE2\x80\x99t Allow"));
    CHECK(e->apps.n == 1 && !e->apps.p[0].yes);
    apps_free(e);
}

/**
 * The answer is there after a restart, one that was no answer is not; other extensions need their
 * own, and the permission.
 * @return (void)
 */
static void test_kept(void) {
    app_free();
    begin();
    CHECK(exts.n == 1 && !exts.p[0]->apps.n);
    const int id = own_page(exts.p[0], "o.html")->id;
    EVAL(PORT, "1");
    rest(60);
    reply(BUTTON("Allow"));
    go_to(id);
    EVAL("r", "{\"echo\":1}");
    app_free();
    begin();
    CHECK(exts.n == 1 && exts.p[0]->apps.n == 1 && exts.p[0]->apps.p[0].yes);
    own_page(exts.p[0], "o.html");
    EVAL(PORT, "1");
    EVAL("r", "{\"echo\":1}");
    install(with, ARRAY_LEN(with));
    CHECK(exts.n == 1 && !exts.p[0]->apps.n);
    Ext* e = install(later, ARRAY_LEN(later));
    own_page(e, "o.html");
    EVAL("typeof chrome.runtime.connectNative", "undefined");
    e->granted = EPB(NATIVE);
    ext_hosts_changed(e);
    EVAL("typeof chrome.runtime.connectNative + typeof chrome.runtime.sendNativeMessage",
         "functionfunction");
    e = install(without, ARRAY_LEN(without));
    own_page(e, "o.html");
    EVAL("'connectNative' in chrome.runtime", "false");
}

/**
 * Tell whether / is ours or root's; in a user namespace nothing below it is trusted.
 * @return (bool)
 */
static bool root_ours(void) {
    struct stat is;
    return !stat("/", &is) && (!is.st_uid || is.st_uid == getuid());
}

/**
 * Test how extensions talk with programs, or be such a program.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    Buf real = {0};
    if (argc > 1 && str_starts(str_c(argv[1]), S("chrome-extension://")))
        return host(argv[1]);
    CHECK(os_full_path(argv[0], &real));
    self = real.p;
    test_manifests();
    test_damaged();
    const bool ours = root_ours();
    fx_folder(fx_dir);
    setenv("HOME", fx_dir, 1);
    if (ours)
        test_sound();
    else
        CHECK(!native_sound(self, true, &real));
    CHECK(scratch_free(fx_dir));
    test_runs();
    if (ours) {
        fx_start(routes);
        setenv("HOME", fx_dir, 1);
        native_everywhere = true;
        test_browser();
        test_swapped();
        test_kept();
        fx_end();
    } else
        fprintf(stderr, "/ is another user's here: no program is trusted, as it must not be\n");
    buf_free(&real);
    TEST_DONE();
}
