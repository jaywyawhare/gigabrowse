#include "../../src/shell/release.h"
#include "../test.h"
#include "objc.h"
#include <arpa/inet.h>
#include <copyfile.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <removefile.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
extern char** environ;

static char g_dir[200], g_app[260];
static u8 g_secret[32], g_open[32];

static struct {
    pthread_mutex_t lock;
    Buf notice, package;
    size_t cut;
    int status;
    Buf seen;
    int port, hits;
} g_srv = {.lock = PTHREAD_MUTEX_INITIALIZER, .status = 200};

/**
 * Answer one connection.
 * @param fd (int)
 * @return (void)
 */
static void answer_one(int fd) {
    char in[8192];
    size_t n = 0;
    while (n < sizeof in - 1) {
        ssize_t k = read(fd, in + n, sizeof in - 1 - n);
        if (k <= 0)
            break;
        n += (size_t)k;
        in[n] = 0;
        if (strstr(in, "\r\n\r\n"))
            break;
    }
    Buf out = {0};
    pthread_mutex_lock(&g_srv.lock);
    bool notice = str_starts(str_n(in, n), S("GET /up/notice ")),
         other  = str_starts(str_n(in, n), S("GET /up/next.package "));
    Str body    = notice ? buf_str(&g_srv.notice) : other ? buf_str(&g_srv.package) : S("");
    g_srv.hits++;
    buf_put(&g_srv.seen, in, n);
    buf_printf(&out,
               "HTTP/1.1 %d X\r\nContent-Type: application/octet-stream\r\nETag: \"mark-1\"\r\n"
               "Set-Cookie: who=you; Max-Age=99999\r\nCache-Control: max-age=600\r\n"
               "Connection: close\r\nContent-Length: %zu\r\n\r\n",
               notice || other ? g_srv.status : 404, body.n);
    buf_puts(&out, other && g_srv.cut ? str_sub(body, 0, g_srv.cut) : body);
    pthread_mutex_unlock(&g_srv.lock);
    for (size_t at = 0; at < out.n;) {
        ssize_t k = write(fd, out.p + at, out.n - at);
        if (k <= 0)
            break;
        at += (size_t)k;
    }
    buf_free(&out);
    close(fd);
}

/**
 * Thread: take connections.
 * @param ud (void*) the socket
 * @return (void*)
 */
static void* serve(void* ud) {
    int s = (int)(intptr_t)ud;
    for (int fd; (fd = accept(s, NULL, NULL)) >= 0;)
        answer_one(fd);
    return NULL;
}

/**
 * Start the server on a free port.
 * @return (void)
 */
static void server_start(void) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n          = sizeof a;
    pthread_t t;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(s, (struct sockaddr*)&a, n) && !listen(s, 8) &&
          !getsockname(s, (struct sockaddr*)&a, &n));
    g_srv.port = ntohs(a.sin_port);
    pthread_create(&t, NULL, serve, (void*)(intptr_t)s);
    pthread_detach(t);
}

/**
 * Run a program of the system.
 * @param args (char* const*)
 * @return (bool)
 */
static bool run(char* const* args) {
    pid_t pid;
    int st;
    return !posix_spawn(&pid, args[0], NULL, NULL, args, environ) && waitpid(pid, &st, 0) == pid &&
           !st;
}

/**
 * Make a signed bundle.
 * @param path (const char*)
 * @param version (const char*)
 * @param id (const char*)
 * @param program (const char*) of the system, to be copied
 * @return (void)
 */
static void make_app(const char* path, const char* version, const char* id, const char* program) {
    char at[400];
    removefile(path, NULL, REMOVEFILE_RECURSIVE);
    mkdir(path, 0755);
    snprintf(at, sizeof at, "%s/Contents", path);
    mkdir(at, 0755);
    snprintf(at, sizeof at, "%s/Contents/MacOS", path);
    mkdir(at, 0755);
    snprintf(at, sizeof at, "%s/Contents/MacOS/" APP_PROGRAM, path);
    CHECK(!copyfile(program, at, NULL, COPYFILE_DATA) && !chmod(at, 0755));
    CFMutableDictionaryRef d  = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                          &kCFTypeDictionaryValueCallBacks);
    const char* const kv[][2] = {{"CFBundleExecutable", APP_PROGRAM},
                                 {"CFBundleIdentifier", id},
                                 {"CFBundlePackageType", "APPL"},
                                 {"CFBundleShortVersionString", version}};
    for (size_t i = 0; i < ARRAY_LEN(kv); i++) {
        CFStringRef k = CFStringCreateWithCString(NULL, kv[i][0], kCFStringEncodingUTF8),
                    v = CFStringCreateWithCString(NULL, kv[i][1], kCFStringEncodingUTF8);
        CFDictionarySetValue(d, k, v);
        CFRelease(k);
        CFRelease(v);
    }
    CFDataRef data = CFPropertyListCreateData(NULL, d, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    snprintf(at, sizeof at, "%s/Contents/Info.plist", path);
    CHECK(
        file_write(at, str_n((const char*)CFDataGetBytePtr(data), (size_t)CFDataGetLength(data))));
    CFRelease(data);
    CFRelease(d);
    CHECK(run((char*[]){"/usr/bin/codesign", "--force", "--sign", "-", (char*)path, NULL}));
}

/**
 * Tell whether there is something at a path below the test's folder.
 * @param rel (const char*)
 * @return (bool)
 */
static bool there(const char* rel) {
    char at[400];
    snprintf(at, sizeof at, "%s/%s", g_dir, rel);
    return !access(at, F_OK);
}

/**
 * Fill in a notice about a package.
 * @param package (Str)
 * @param version (const char*)
 * @param serial (u64)
 * @return (Notice)
 */
static Notice about(Str package, const char* version, u64 serial) {
    Buf plain = {0};
    Notice n  = {.id     = APP_ID,
                 .file   = "next.package",
                 .serial = serial,
                 .size   = (i64)package.n,
                 .until  = (i64)time(NULL) + 1000};
    CHECK(package_plain(package, PACKAGE_MAX, &plain));
    n.unpacked = (i64)plain.n;
    snprintf(n.platform, sizeof n.platform, "%s", notice_platform());
    snprintf(n.version, sizeof n.version, "%s", version);
    EVP_Digest(package.p, package.n, n.sha512, NULL, EVP_sha512(), NULL);
    buf_free(&plain);
    return n;
}

/**
 * Pack a new application.
 * @param version (const char*)
 * @param id (const char*)
 * @param out (Buf*)
 * @return (void)
 */
static void pack(const char* version, const char* id, Buf* out) {
    char path[300];
    i64 size;
    const char* why;
    snprintf(path, sizeof path, "%s/build.app", g_dir);
    make_app(path, version, id, "/usr/bin/true");
    CHECK(package_make(path, out, &size, &why));
    removefile(path, NULL, REMOVEFILE_RECURSIVE);
}

/**
 * Have the server offer a notice and a package.
 * @param n (const Notice*)
 * @param key (const u8*)
 * @param package (Str)
 * @return (void)
 */
static void offer(const Notice* n, const u8* key, Str package) {
    const char* why = "";
    pthread_mutex_lock(&g_srv.lock);
    g_srv.notice.n = g_srv.package.n = g_srv.seen.n = 0;
    g_srv.hits                                      = 0;
    g_srv.cut                                       = 0;
    g_srv.status                                    = 200;
    CHECK(notice_write(n, key, &g_srv.notice, &why));
    buf_puts(&g_srv.package, package);
    pthread_mutex_unlock(&g_srv.lock);
}

/**
 * Let the browser work until an update has gone as far as it goes.
 * @param note (const char**)
 * @return (UpdateState)
 */
static UpdateState settle(const char** note) {
    f64 end = now_ms() + 30000;
    UpdateState s;
    do {
        net_poll(browser_net(app.b));
        app_pump(5);
        usleep(2000);
        s = update_state(note);
    } while (now_ms() < end &&
             (s == UPDATE_ASKING || s == UPDATE_LOADING || s == UPDATE_PREPARING));
    return s;
}

/**
 * Look for an update and say how it ended.
 * @param note (const char**)
 * @return (UpdateState)
 */
static UpdateState look(const char** note) {
    update_check();
    return settle(note);
}

/**
 * Run a program that was built beside this test, and give its exit status.
 * @param built (Str) folder of the build
 * @param args (char**) the first is its name
 * @return (int) -1 when it did not run or end
 */
static int status_of(Str built, char** args) {
    char path[1024];
    snprintf(path, sizeof path, STR_FMT "%s", STR_ARG(built), args[0]);
    args[0] = path;
    pid_t pid;
    int st;
    return !posix_spawn(&pid, path, NULL, NULL, args, environ) && waitpid(pid, &st, 0) == pid &&
                   WIFEXITED(st)
               ? WEXITSTATUS(st)
               : -1;
}

/**
 * Sign a list with the release tool and a key made for this test, and check that bundle takes no
 * list folder without HTTPS and no key that is cut off.
 * @param built (Str) folder of the build
 * @return (void)
 */
static void list_tools(Str built) {
    char key[260], text[260], out[260], hex[65];
    snprintf(key, sizeof key, "%s/list.key", g_dir);
    snprintf(text, sizeof text, "%s/list.txt", g_dir);
    snprintf(out, sizeof out, "%s/threats", g_dir);
    CHECK(file_write(text, S("bad.example\n")));
    CHECK(!status_of(built, (char*[]){"release", "keys", key, NULL}));
    Buf b = {0}, box = {0};
    u8 secret[32], open_key[32];
    CHECK(file_read(key, &b) && hex_read(str_trim(buf_str(&b)), secret, 32));
    CHECK(update_open_key(secret, open_key));
    CHECK(!status_of(built,
                     (char*[]){"release", "list", key, "threats", text, out, "--serial=3", NULL}));
    ListHead h;
    Str list = {0};
    const char* why;
    CHECK(file_read(out, &box) && list_read(buf_str(&box), open_key, &h, &list, &why));
    CHECK(h.serial == 3 && !strcmp(h.name, "threats"));
    CHECK_STR(list, S("bad.example\n"));
    CHECK(!chmod(key, 0644));
    CHECK(status_of(built, (char*[]){"release", "list", key, "threats", text, out, "--serial=4",
                                     NULL}) == 1);

    Buf shown = {0};
    hex_put(&shown, open_key, 32);
    snprintf(hex, sizeof hex, STR_FMT, STR_ARG(buf_str(&shown)));
    char with[90], cut[90];
    snprintf(with, sizeof with, "--update-key=%s", hex);
    snprintf(cut, sizeof cut, "--update-key=%.40s", hex);
    CHECK(status_of(built, (char*[]){"bundle", "--update-url=https://a.test/n", with,
                                     "--lists-url=http://a.test/lists", "/nonexistent", NULL}) ==
          2);
    CHECK(status_of(built, (char*[]){"bundle", "--update-url=https://a.test/n", cut,
                                     "--lists-url=https://a.test/lists", "/nonexistent", NULL}) ==
          2);
    CHECK(status_of(built, (char*[]){"bundle", "--update-url=https://a.test/n", with,
                                     "--lists-url=https://a.test/lists", "/nonexistent", NULL}) ==
          1);
    buf_free(&shown);
    buf_free(&b);
    buf_free(&box);
}

/**
 * Versions, notices and their signatures.
 * @return (void)
 */
static void notices(void) {
    CHECK(version_order(S("0.10"), S("0.9")) > 0 && version_order(S("1"), S("1.0")) == 0);
    CHECK(version_order(S("0.1"), S("0.1.1")) < 0 && version_order(S("2.0"), S("10")) < 0);
    CHECK(version_ok(S("1.2.3")) && !version_ok(S("1..2")) && !version_ok(S(".1")));
    CHECK(!version_ok(S("1.")) && !version_ok(S("1a")) && !version_ok(S("")));
    Notice n = {.id       = "a",
                .platform = "p",
                .version  = "2",
                .file     = "f.package",
                .serial   = 7,
                .size     = 10,
                .unpacked = 20,
                .until    = 100},
           m;
    Buf b = {0};
    const char* why;
    CHECK(notice_write(&n, g_secret, &b, &why));
    CHECK(notice_read(buf_str(&b), g_open, &m, &why) && !memcmp(&n, &m, sizeof n));
    for (size_t i = 0; i < b.n; i++) {
        char c = b.p[i];
        b.p[i] = (char)(c ^ 1);
        if (notice_read(buf_str(&b), g_open, &m, &why) && ch_hex(c) != ch_hex(b.p[i]))
            CHECK(!"a changed notice was believed");
        b.p[i] = c;
    }
    for (size_t i = 0; i < b.n; i++)
        if (notice_read(str_sub(buf_str(&b), 0, i), g_open, &m, &why))
            CHECK(!"a cut notice was believed");
    u8 other[32], their[32];
    CHECK(update_keys(other, their) && !notice_read(buf_str(&b), their, &m, &why));
    static const char* const files[] = {"../f", "a/b", ".f", "", "a b"};
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        snprintf(n.file, sizeof n.file, "%s", files[i]);
        CHECK(!notice_write(&n, g_secret, &b, &why));
    }
    buf_free(&b);
}

/**
 * What is done about notices whose signature is good.
 * @return (void)
 */
static void judgement(void) {
    const char* why;
    NoticeMemory m = {.serial = 5};
    Notice n       = {.version = "0.3", .serial = 5, .until = 100};
    snprintf(n.platform, sizeof n.platform, "%s", notice_platform());
    CHECK(notice_judge(&n, &m, S("0.2"), 50, &why) == NOTICE_TAKE && !why);
    CHECK(notice_judge(&n, &m, S("0.3"), 50, &why) == NOTICE_NOTHING);
    CHECK(notice_judge(&n, &m, S("0.4"), 50, &why) == NOTICE_NOTHING);
    CHECK(notice_judge(&n, &m, S("0.2"), 101, &why) == NOTICE_REFUSE && why);
    n.serial = 4;
    CHECK(notice_judge(&n, &m, S("0.2"), 50, &why) == NOTICE_REFUSE && why);
    n.serial = 6;
    memcpy(m.bad, "0.3", 4);
    CHECK(notice_judge(&n, &m, S("0.2"), 50, &why) == NOTICE_NOTHING);
    memcpy(n.from, "0.4", 4);
    CHECK(notice_judge(&n, &m, S("0.4"), 50, &why) == NOTICE_NOTHING);
    m.bad[0] = 0;
    CHECK(notice_judge(&n, &m, S("0.4"), 50, &why) == NOTICE_TAKE);
    CHECK(notice_judge(&n, &m, S("0.2"), 50, &why) == NOTICE_NOTHING);
    CHECK(notice_judge(&n, &m, S("0.5"), 50, &why) == NOTICE_NOTHING);
    memcpy(n.platform, "amiga", 6);
    CHECK(notice_judge(&n, &m, S("0.4"), 50, &why) == NOTICE_REFUSE);
}

/**
 * Append an entry of a package.
 * @param b (Buf*)
 * @param kind (char)
 * @param path (const char*)
 * @param size (u64) as it says
 * @param data (const char*)
 * @return (void)
 */
static void raw_entry(Buf* b, char kind, const char* path, u64 size, const char* data) {
    buf_putc(b, kind);
    for (int i = 0; i < 16; i++)
        buf_putc(b, (char)((i < 8 ? (u64)strlen(path) : size) >> 8 * (i & 7)));
    buf_puts(b, str_c(path));
    buf_puts(b, str_c(data));
}

/**
 * Packages that want to write elsewhere, or that say wrong sizes.
 * @return (void)
 */
static void packages(void) {
    const struct {
        char kind;
        const char* path;
        u64 size;
        const char* data;
        bool good;
    } tries[] = {{'f', "a", 2, "hi", true},          {'f', "../a", 2, "hi", false},
                 {'f', "/tmp/a", 2, "hi", false},    {'f', "a/../../b", 2, "hi", false},
                 {'f', "a//b", 2, "hi", false},      {'f', "", 2, "hi", false},
                 {'f', ".", 2, "hi", false},         {'f', "b", 3000, "hi", false},
                 {'f', "b", UINT64_MAX, "x", false}, {'l', "b", 2, "hi", false},
                 {0, "b", 2, "hi", false},           {'d', "b", 2, "hi", false},
                 {'d', "b/", 0, "", false}};

    char dir[300];
    const char* why;
    snprintf(dir, sizeof dir, "%s/opened", g_dir);
    for (size_t i = 0; i < ARRAY_LEN(tries); i++) {
        Buf plain = {0}, b = {0};
        raw_entry(&plain, tries[i].kind, tries[i].path, tries[i].size, tries[i].data);
        raw_entry(&plain, 'e', "", 0, "");
        buf_puts(&b, S("update-package 1\n"));
        deflate_raw(buf_str(&plain), &b);
        CHECK(package_open(buf_str(&b), dir, (i64)plain.n, &why) == tries[i].good);
        CHECK(!package_open(buf_str(&b), dir, (i64)plain.n, &why));
        removefile(dir, NULL, REMOVEFILE_RECURSIVE);
        CHECK(!package_open(buf_str(&b), dir, (i64)plain.n - 1, &why) && !there("opened"));
        buf_free(&plain);
        buf_free(&b);
    }
    snprintf(dir, sizeof dir, "%s/linked", g_dir);
    char link[320];
    mkdir(dir, 0755);
    snprintf(link, sizeof link, "%s/x", dir);
    CHECK(!symlink("/etc", link));
    Buf b = {0};
    i64 size;
    CHECK(!package_make(dir, &b, &size, &why) && why);
    buf_free(&b);
    removefile(dir, NULL, REMOVEFILE_RECURSIVE);
}

/**
 * Everything a server can do wrong, and that the version in use stays as it is.
 * @param good (Str) the package of version 0.2
 * @return (void)
 */
static void bad_servers(Str good) {
    const char* note = NULL;
    u8 other[32], their[32];
    Notice n = about(good, "0.2", 10);
    CHECK(update_keys(other, their));
    offer(&n, other, good);
    CHECK(look(&note) == UPDATE_FAILED && note && strstr(note, "not signed"));
    CHECK(g_srv.hits == 1);
    offer(&n, g_secret, good);
    g_srv.cut = good.n / 2;
    CHECK(look(&note) == UPDATE_FAILED);
    char* twisted = str_dupz(good);
    memcpy(twisted, good.p, good.n);
    twisted[good.n / 2] ^= 4;
    offer(&n, g_secret, str_n(twisted, good.n));
    CHECK(look(&note) == UPDATE_FAILED && strstr(note, "not the one that was signed"));
    free(twisted);
    Buf more = {0};
    buf_puts(&more, good);
    buf_puts(&more, S("and more"));
    offer(&n, g_secret, buf_str(&more));
    CHECK(look(&note) == UPDATE_FAILED && strstr(note, "more than it announced"));
    buf_free(&more);
    offer(&n, g_secret, good);
    g_srv.status = 500;
    CHECK(look(&note) == UPDATE_FAILED);
    offer(&n, g_secret, good);
    g_srv.notice.n = 0;
    buf_puts(&g_srv.notice, S("<html>Please sign in to this network</html>"));
    CHECK(look(&note) == UPDATE_FAILED && strstr(note, "not a notice"));
    n.until = (i64)time(NULL) - 5;
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_FAILED && strstr(note, "out of date"));
    n = about(good, "0.2", 10);
    memcpy(n.id, "org.example.other", 18);
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_FAILED && strstr(note, "another application"));
    n = about(good, "0.25", 10);
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_FAILED && !there(".Test.app.update"));
    Buf alien = {0};
    pack("0.2", "org.example.other", &alien);
    n = about(buf_str(&alien), "0.2", 10);
    offer(&n, g_secret, buf_str(&alien));
    CHECK(look(&note) == UPDATE_FAILED && !there(".Test.app.update"));
    buf_free(&alien);
    CHECK(release_good(g_app, "0.1"));
}

/**
 * A good update, what the server hears, replays, and notices to go back.
 * @param good (Str) the package of version 0.2
 * @return (void)
 */
static void good_server(Str good) {
    const char* note = NULL;
    Notice n         = about(good, "0.2", 10);
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_READY && note && !strcmp(note, "0.2"));
    CHECK(there(".Test.app.update/other/Contents/Info.plist") && release_good(g_app, "0.1"));
    CHECK(stage_read().phase == STAGE_READY && update_ready());
    int hits = g_srv.hits;
    CHECK(look(&note) == UPDATE_READY && g_srv.hits == hits + 1);
    Str heard                        = buf_str(&g_srv.seen);
    static const char* const never[] = {"Cookie:", "If-None-Match", "If-Modified", "Referer",
                                        "version", APP_NAME,        "arm64",       "notice?"};
    for (size_t i = 0; i < ARRAY_LEN(never); i++)
        CHECK(str_find(heard, str_c(never[i])) < 0);
    CHECK(app.prof.set.updates == UPDATES_UNASKED);
    Notice old = about(good, "0.2", 9);
    offer(&old, g_secret, good);
    CHECK(look(&note) == UPDATE_READY);
    stage_drop();
    CHECK(look(&note) == UPDATE_FAILED && strstr(note, "older than one"));
    n = about(good, "0.2", 10);
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_READY);
    n = about(good, "0.1", 11);
    memcpy(n.from, "0.2", 4);
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_CURRENT && !there(".Test.app.update"));
    offer(&n, g_secret, good);
    g_srv.notice.n = 0;
    CHECK(look(&note) == UPDATE_FAILED);
}

/**
 * Prepare version 0.2 again, as the network has shown that it works.
 * @param good (Str)
 * @return (void)
 */
static void ready_again(Str good) {
    const char* why;
    Notice n = about(good, "0.2", 20);
    CHECK(stage_prepare(good, &n, &why));
}

/**
 * End the browser and start it again with the same profile.
 * @return (bool)
 */
static bool app_again(void) {
    bool busy;
    char profile[400];
    snprintf(profile, sizeof profile, "%s", app.prof.dir);
    profile_save_settings(&app.prof);
    app_free();
    return app_init(profile, false, &busy);
}

/**
 * What waits from an earlier run: offered once more, but not to another version, and nothing is
 * left behind by a stop at a bad moment.
 * @param good (Str) the package of version 0.2
 * @return (void)
 */
static void waiting(Str good) {
    const char* note = NULL;
    char at[400], kept[400];
    ready_again(good);
    snprintf(kept, sizeof kept, "%s/session.kept", app.prof.dir);
    CHECK(file_write(kept, S("w\t0\t0\t800\t600\t0\nt\thttps://private.example/\tMine\n")));
    CHECK(app_again() && update_ready() && update_state(&note) == UPDATE_READY);
    CHECK(!strcmp(note, "0.2") && access(kept, F_OK));
    app_open_initial(NULL, 0);
    app_pump(5);
    CHECK(app_front()->toast.undo == UNDO_RESTART);
    memcpy(release_info.version, "0.3", 4);
    CHECK(app_again() && !update_ready() && !there(".Test.app.update"));
    memcpy(release_info.version, "0.1", 4);

    static const struct {
        const char* state;
        UpdateState then;
    } stops[] = {{NULL, UPDATE_IDLE},
                 {"ready 0.1 0 0.0.9\n", UPDATE_IDLE},
                 {"trial 0.2 0 0.1\n", UPDATE_IDLE},
                 {"trial 0.2 2 0.1\n", UPDATE_FAILED}};

    for (size_t i = 0; i < ARRAY_LEN(stops); i++) {
        ready_again(good);
        snprintf(at, sizeof at, "%s/.Test.app.update/state", g_dir);
        unlink(at);
        CHECK(!stops[i].state || file_write(at, str_c(stops[i].state)));
        CHECK(app_again() && update_state(&note) == stops[i].then);
        CHECK(!there(".Test.app.update"));
    }
    snprintf(at, sizeof at, "%s/update", app.prof.dir);
    CHECK(!unlink(at) && app_again());
}

/**
 * Nothing is asked unless the user agreed, and once a day at most.
 * @param good (Str)
 * @return (void)
 */
static void agreement(Str good) {
    const char* note;
    Notice n = about(good, "0.0.9", 12);
    offer(&n, g_secret, good);
    f64 now = now_ms();
    update_pump(now + 36e5 * 30);
    CHECK(update_state(&note) != UPDATE_ASKING && g_srv.hits == 0);
    app.prof.set.updates = UPDATES_BY_HAND;
    update_pump(now + 36e5 * 60);
    CHECK(update_state(&note) != UPDATE_ASKING);
    app.prof.set.updates = UPDATES_DAILY;
    update_pump(now + 36e5 * 90);
    CHECK(update_state(&note) != UPDATE_ASKING);
    char kept[400];
    snprintf(kept, sizeof kept, "%s/update", app.prof.dir);
    CHECK(file_write(kept, S("12 - 5\n")));
    CHECK(app_again() && app.prof.set.updates == UPDATES_DAILY);
    offer(&n, g_secret, good);
    g_srv.status = 500;
    update_pump(now + 36e5 * 90);
    CHECK(settle(&note) == UPDATE_FAILED && g_srv.hits == 1);
    update_pump(now + 36e5 * 92);
    CHECK(update_state(&note) != UPDATE_ASKING && g_srv.hits == 1);
    char url[400];
    memcpy(url, release_info.update_url, sizeof url);
    release_info.update_url[0] = 0;
    update_check();
    CHECK(!update_possible() && update_state(&note) != UPDATE_ASKING);
    memcpy(release_info.update_url, url, sizeof url);
    app.prof.set.updates = UPDATES_UNASKED;
}

/**
 * Change places, and back when the new version does not start.
 * @param good (Str)
 * @return (void)
 */
static void places(Str good) {
    const char* why;
    int st;
    char stage[300], other[340];
    snprintf(stage, sizeof stage, "%s/.Test.app.update", g_dir);
    snprintf(other, sizeof other, "%s/other", stage);
    ready_again(good);
    CHECK(release_swap(g_app, other) && release_good(g_app, "0.2") && release_swap(g_app, other));
    CHECK(file_write(strcat(strcpy(other, stage), "/state"), S("trial 0.2 0 0.1\n")));
    snprintf(other, sizeof other, "%s/other", stage);
    CHECK(release_swap(g_app, other));
    CHECK(stage_watch(g_app, (char*[]){NULL}, 0) == 0);
    CHECK(release_good(g_app, "0.1") && stage_read().phase == STAGE_FAILED);
    CHECK(!strcmp(stage_read().version, "0.2") && stage_read().starts == 2);
    ready_again(good);
    CHECK(stage_begin((char*[]){NULL}, &why));
    CHECK(release_good(g_app, "0.2") && stage_read().phase == STAGE_TRIAL);
    memcpy(release_info.version, "0.2", 4);
    stage_boot((char*[]){NULL});
    stage_boot((char*[]){NULL});
    CHECK(stage_read().starts == 2 && release_good(g_app, "0.2"));
    pid_t pid = fork();
    if (!pid) {
        stage_boot((char*[]){NULL});
        _exit(9);
    }
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && !WEXITSTATUS(st));
    CHECK(release_good(g_app, "0.1") && stage_read().phase == STAGE_FAILED);
    memcpy(release_info.version, "0.1", 4);
    ready_again(good);
    snprintf(other, sizeof other, "%s/other", stage);
    make_app(other, "0.2", APP_ID, "/bin/rm");
    CHECK(file_write(strcat(strcpy(other, stage), "/state"), S("trial 0.2 0 0.1\n")));
    snprintf(other, sizeof other, "%s/other", stage);
    CHECK(release_swap(g_app, other));
    CHECK(stage_watch(g_app, (char*[]){"-rf", stage}, 2) == 0);
    CHECK(release_good(g_app, "0.2") && !there(".Test.app.update"));
    make_app(g_app, "0.1", APP_ID, "/usr/bin/true");
    CHECK(!stage_begin((char*[]){NULL}, &why) && release_good(g_app, "0.1"));
    ready_again(good);
    snprintf(other, sizeof other, "%s/other/Contents/Info.plist", stage);
    CHECK(file_write(other, S("changed while it waited")));
    CHECK(!stage_begin((char*[]){NULL}, &why) && release_good(g_app, "0.1"));
    static const char* const states[] = {
        "", "ready", "ready 0.2", "ready 0.2 0\n", "trial ../.. 1 0.1\n", "x 0.2 1 0.1\n"};
    for (size_t i = 0; i < ARRAY_LEN(states); i++) {
        CHECK(file_write(strcat(strcpy(other, stage), "/state"), str_c(states[i])));
        CHECK(stage_read().phase == STAGE_NONE);
    }
    stage_drop();
}

/**
 * After a new version that did not start: the session of before is back, and it is not offered
 * again.
 * @param profile (const char*)
 * @param good (Str)
 * @return (void)
 */
static void after_failure(const char* profile, Str good) {
    char at[400];
    const char* note;
    bool busy;
    Buf b = {0};
    app_free();
    ready_again(good);
    snprintf(at, sizeof at, "%s/.Test.app.update/state", g_dir);
    CHECK(file_write(at, S("failed 0.2 2 0.1\n")));
    snprintf(at, sizeof at, "%s/session.kept", profile);
    CHECK(file_write(at, S("w\t0\t0\t800\t600\t0\nt\thttps://kept.example/\tKept\n")));
    snprintf(at, sizeof at, "%s/session", profile);
    CHECK(file_write(at, S("spoilt by the new version")));
    snprintf(at + strlen(at) - 7, 8, "running");
    CHECK(file_write(at, S("2\n")));
    CHECK(app_init(profile, false, &busy) && !crash_careful());
    snprintf(at, sizeof at, "%s/session", profile);
    CHECK(update_state(&note) == UPDATE_FAILED && strstr(note, "did not start"));
    CHECK(file_read(at, &b) && str_find(buf_str(&b), S("kept.example")) > 0);
    CHECK(!there(".Test.app.update"));
    Notice n = about(good, "0.2", 30);
    offer(&n, g_secret, good);
    CHECK(look(&note) == UPDATE_CURRENT);
    buf_free(&b);
}

/**
 * Test updates.
 * @param argc (int)
 * @param argv (char**) the first is build/CFG/tests/shell/test_update_mac
 * @return (int)
 */
int main(int argc, char** argv) {
    alarm(240);
    bool busy;
    char profile[260];
    Buf good = {0};
    snprintf(g_dir, sizeof g_dir, "/tmp/test_update.XXXXXX");
    CHECK(mkdtemp(g_dir) && update_keys(g_secret, g_open));
    snprintf(g_app, sizeof g_app, "%s/Test.app", g_dir);
    snprintf(profile, sizeof profile, "%s/profile", g_dir);
    server_start();
    const Str self     = str_c(argv[0]);
    const ptrdiff_t at = str_find(self, S("tests/shell/"));
    CHECK(at >= 0);
    list_tools(str_sub(self, 0, (size_t)MAX(at, 0)));
    notices();
    judgement();
    packages();
    make_app(g_app, "0.1", APP_ID, "/usr/bin/true");
    CHECK(app_init(profile, false, &busy) && !update_possible());
    snprintf(release_info.bundle, sizeof release_info.bundle, "%s", g_app);
    memcpy(release_info.version, "0.1", 4);
    memcpy(release_info.key, g_open, 32);
    release_info.has_key = true;
    snprintf(release_info.update_url, sizeof release_info.update_url,
             "http://127.0.0.1:%d/up/notice", g_srv.port);
    CHECK(update_possible());
    pack("0.2", APP_ID, &good);
    bad_servers(buf_str(&good));
    good_server(buf_str(&good));
    waiting(buf_str(&good));
    agreement(buf_str(&good));
    places(buf_str(&good));
    after_failure(profile, buf_str(&good));
    app_free();
    buf_free(&good);
    removefile(g_dir, NULL, REMOVEFILE_RECURSIVE);
    TEST_DONE();
}
