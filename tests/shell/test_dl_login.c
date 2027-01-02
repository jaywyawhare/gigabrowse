#define plat_dialog answer_dialog
#include "../../src/shell/vault.h"
#include "../../src/shell/window_priv.h"
int answer_dialog(Win* win, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                  bool* suppress);
#include "../../src/shell/dl_login.c"
#include "../../src/shell/vault_ask.c"
#undef plat_dialog
#include "../scratch.h"
#include "../test.h"
#include "file_server.h"
#include <signal.h>

#define RIGHT "Basic YW5uOnDDpDpzcw=="
#define PASS "p\xC3\xA4:ss"

static int dialogs, answer_is = 1;
static const char* typed = "ann\n" PASS;
static char said[600], offered[80];
static Download* cancels;

/**
 * Stand in for plat_dialog, and note what it was asked.
 * @param win (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int)
 */
int answer_dialog(Win* win, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                  bool* suppress) {
    UNUSED(win);
    UNUSED(suppress);
    CHECK(kind == 4);
    dialogs++;
    snprintf(said, sizeof said, "%s|" STR_FMT, heading, STR_ARG(msg));
    snprintf(offered, sizeof offered, STR_FMT, STR_ARG(deflt));
    const int is = answer_is;
    if (cancels)
        app_download_cancel(cancels);
    cancels = NULL;
    if (is == 1)
        buf_puts(out, str_c(typed));
    if (is == DIALOG_OTHER)
        answer_is = 0;
    return is;
}

/**
 * Begin a download.
 * @param path (const char*)
 * @param rate (int)
 * @return (Download*)
 */
static Download* begin(const char* path, int rate) {
    char url[100];
    dialogs = 0;
    said[0] = 0;
    atomic_store(&g_files.rate, rate);
    atomic_store(&g_files.denied, 0);
    atomic_store(&g_files.most_open, 0);
    net_forget_site(browser_net(app.b), S("127.0.0.1"));
    snprintf(url, sizeof url, "http://127.0.0.1:%d/%s", g_files.port, path);
    app_download(0, str_c(url), S(""), NULL);
    return vec_last(&app.prof.dls);
}

/**
 * Let the browser work until a download has ended or has so many bytes.
 * @param d (const Download*)
 * @param bytes (i64)
 * @return (void)
 */
static void run(const Download* d, i64 bytes) {
    const f64 end = now_ms() + 60000;
    do {
        app_pump(1);
        os_sleep(1);
    } while (now_ms() < end && d->state == DL_ACTIVE && d->got < bytes);
}

/**
 * Check that a download has brought the whole file, and forget what was sent for it.
 * @param d (Download*)
 * @return (void)
 */
static void whole(Download* d) {
    Buf b = {0};
    run(d, INT64_MAX);
    CHECK(d->state == DL_DONE && !d->login);
    CHECK(file_read(d->path, &b) && b.n == FILE_SIZE && !memcmp(b.p, g_files.body[0], FILE_SIZE));
    buf_free(&b);
    os_remove(d->path);
}

/**
 * Logins that are typed: right, wrong at first, wrong for ever, and none.
 * @return (void)
 */
static void test_typed(void) {
    whole(begin("file.bin", 0));
    CHECK(dialogs == 1 && !offered[0] && strstr(said, "Log in to 127.0.0.1"));
    CHECK(strstr(said, "Vault 7") && !strstr(said, "without encryption"));
    typed       = "ann\nwrong";
    Download* d = begin("file.bin", 0);
    run(d, INT64_MAX);
    CHECK(d->state == DL_FAILED && dialogs == 5 && strstr(said, "did not take"));
    CHECK(!d->login && !os_exists(d->path));
    answer_is = 0;
    d         = begin("file.bin", 0);
    run(d, INT64_MAX);
    CHECK(d->state == DL_FAILED && dialogs == 1 && strstr(d->err, "name and a password"));
    answer_is = 1;
    typed     = "ann\n" PASS;
}

/**
 * The saved login of that server is taken after the proof, without a question.
 * @return (void)
 */
static void test_saved(void) {
    char origin[60], other[60];
    snprintf(origin, sizeof origin, "http://127.0.0.1:%d", g_files.port);
    snprintf(other, sizeof other, "http://localhost:%d", g_files.port);
    CHECK(vault_put(str_c(other), S("eve"), S("other")));
    answer_is = 0;
    run(begin("file.bin", 0), INT64_MAX);
    CHECK(dialogs == 1 && !offered[0]);
    CHECK(vault_put(str_c(origin), S("ann"), S(PASS)));
    vault_lock();
    secret_stand_in.owner = true;
    int asked             = secret_stand_in.asked;
    whole(begin("file.bin", 0));
    CHECK(!dialogs && secret_stand_in.asked == asked + 1);
    vault_lock();
    secret_stand_in.owner = false;
    Download* d           = begin("file.bin", 0);
    run(d, INT64_MAX);
    CHECK(d->state == DL_FAILED && dialogs == 1 && !strcmp(offered, "Use Saved Password"));
    secret_stand_in.owner = true;
    CHECK(vault_put(str_c(origin), S("ann"), S("old one")));
    answer_is = 1;
    whole(begin("file.bin", 0));
    CHECK(dialogs == 1 && strstr(said, "did not take") && offered[0]);
    CHECK(vault_put(str_c(origin), S("ann"), S(PASS)));
    CHECK(vault_put(S("http://shop.test"), S("ann"), S(PASS)));
    dialogs   = 0;
    answer_is = DIALOG_OTHER;
    Buf both  = {0};
    CHECK(get_login(
        app_front(),
        &(DlLogin){.url = "http://shop.test/f", .origin = "http://shop.test", .realm = ""}, &both));
    CHECK(dialogs == 1 && strstr(said, "without encryption"));
    CHECK_STR(buf_str(&both), S("ann\n" PASS));
    secret_free(&both);
    answer_is = 1;
}

/**
 * All parts have it, it is there after a pause, and no other origin ever gets it.
 * @return (void)
 */
static void test_parts(void) {
    Download* d = begin("file.bin", 3 << 20);
    for (const f64 end = now_ms() + 20000; now_ms() < end && ranges_busy(d) < 4;) {
        app_pump(1);
        os_sleep(1);
    }
    CHECK(ranges_busy(d) == 4 && atomic_load(&g_files.denied) == 1);
    app_download_pause(d);
    CHECK(d->state == DL_STOPPED && d->login);
    app_download_keep(d);
    whole(d);
    CHECK(atomic_load(&g_files.denied) == 1 && atomic_load(&g_files.most_open) >= 4);
    const int before = atomic_load(&g_files.leaked);
    whole(begin("away", 0));
    CHECK(atomic_load(&g_files.denied) == 1 && atomic_load(&g_files.leaked) == before);
    dialogs = 0;
    vault_lock();
    secret_stand_in.owner = false;
    d                     = begin("to", 0);
    run(d, INT64_MAX);
    CHECK(dialogs == 1 && strstr(said, "Log in to localhost"));
    CHECK(d->state == DL_DONE);
    os_remove(d->path);
    secret_stand_in.owner = true;
}

/**
 * A server that wants Digest: asked once, wrong passwords refused, each part signed anew, and a
 * nonce that has run out replaced without a question.
 * @return (void)
 */
static void test_digest(void) {
    const char* basic = g_files.auth;
    g_files.auth      = NULL;
    atomic_store(&g_files.digest, true);
    vault_lock();
    secret_stand_in.owner = false;
    dialogs               = 0;
    typed                 = "ann\nwrong";
    Download* d           = begin("file.bin", 0);
    run(d, INT64_MAX);
    CHECK(d->state == DL_FAILED && dialogs == 5 && !atomic_load(&g_files.digested));
    typed   = "ann\n" PASS;
    dialogs = 0;
    d       = begin("file.bin?a=1", 3 << 20);
    for (const f64 end = now_ms() + 20000; now_ms() < end && ranges_busy(d) < 4;) {
        app_pump(1);
        os_sleep(1);
    }
    CHECK(ranges_busy(d) == 4 && dialogs == 1 && atomic_load(&g_files.digested) >= 4);
    app_download_pause(d);
    atomic_fetch_add(&g_files.nonce, 1);
    app_download_keep(d);
    whole(d);
    CHECK(dialogs == 1);
    atomic_store(&g_files.digest, false);
    g_files.auth          = basic;
    secret_stand_in.owner = true;
}

/**
 * The download is canceled while its question is open: the answer is for nobody.
 * @return (void)
 */
static void test_gone(void) {
    vault_lock();
    secret_stand_in.owner = false;
    Download* d           = begin("file.bin", 0);
    cancels               = d;
    run(d, INT64_MAX);
    CHECK(dialogs == 1 && d->state == DL_CANCELED && !d->login);
}

/**
 * Test downloads that need a login.
 * @return (int)
 */
int main(void) {
    ScratchPath home;
    char profile[700];
    bool taken;
    signal(SIGPIPE, SIG_IGN);
    CHECK(scratch_new(home, "dllogin") && files_start());
    setenv("HOME", home, 1);
    snprintf(profile, sizeof profile, "%s/Downloads", home);
    CHECK(os_make_dir(profile));
    snprintf(profile, sizeof profile, "%s/profile", home);
    CHECK(app_init(profile, false, &taken));
    app_open_initial(NULL, 0);
    g_files.auth = RIGHT;
    test_typed();
    test_saved();
    test_parts();
    test_digest();
    test_gone();
    app_free();
    CHECK(scratch_free(home));
    TEST_DONE();
}
