#define plat_dialog answer_dialog
#include "../../src/shell/resume.c"
#undef plat_dialog
#include "../test.h"
#include "../scratch.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum { SIZE = 300000, HALF = 120000 };

static int dialogs, answer_is = 1;
static atomic_int g_posts, g_forms, g_parts;

/**
 * Stand in for plat_dialog, and say what the test wants said.
 * @param w (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int)
 */
int answer_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                  bool* suppress) {
    dialogs++;
    return answer_is;
}

typedef enum {
    SERVE,
    CUT,
    HANG,
    CUT_NO_TAG,
    CHANGED,
    AT_END,
    NO_RANGE,
    WRONG_PART,
    OTHER_PART,
    UNASKED,
    REFUSE
} Mode;

static atomic_int g_mode, g_asked, g_ranges;
static atomic_int g_cookied;
static int g_port, g_fd;
static char g_body[2][SIZE];

/**
 * Write all of a text to a socket.
 * @param fd (int)
 * @param s (Str)
 * @return (void)
 */
static void send_all(int fd, Str s) {
    for (ssize_t k; s.n && (k = write(fd, s.p, s.n)) > 0;)
        s = str_sub(s, (size_t)k, s.n);
}

/**
 * Return the header that offers parts, when the server does.
 * @return (const char*)
 */
static const char* accepts(void) { return atomic_load(&g_parts) ? "Accept-Ranges: bytes\r\n" : ""; }

/**
 * Answer one request.
 * @param fd (int)
 * @param from (long) of the range that is asked for; 0 for none
 * @return (void)
 */
static void answer(int fd, long from) {
    Mode mode = (Mode)atomic_load(&g_mode);
    Buf b     = {0};
    Str body  = str_n(g_body[mode == CHANGED], SIZE);
    if (mode == REFUSE || mode == NO_RANGE || (mode == AT_END && from)) {
        from = mode == NO_RANGE && !from ? -1 : from;
        buf_printf(&b, "HTTP/1.1 %d X\r\nConnection: close\r\nContent-Length: 0\r\n",
                   mode == REFUSE ? 403
                   : from < 0     ? 200
                                  : 416);
        if (mode == AT_END)
            buf_printf(&b, "Content-Range: bytes */%ld\r\n", from);
        buf_puts(&b, S("\r\n"));
        send_all(fd, buf_str(&b));
        buf_free(&b);
        return;
    }
    from      = mode == UNASKED ? HALF : from;
    bool part = from > 0 && (mode == SERVE || mode == WRONG_PART || mode >= OTHER_PART);
    from      = !part ? 0 : mode == WRONG_PART ? from - 1 : from;
    buf_printf(&b,
               "HTTP/1.1 %d X\r\nContent-Type: application/octet-stream\r\nConnection: close\r\n"
               "%sContent-Length: %ld\r\n%s",
               part ? 206 : 200, accepts(), SIZE - from,
               mode == CUT_NO_TAG   ? ""
               : mode == OTHER_PART ? "ETag: \"two\"\r\n"
                                    : "ETag: \"one\"\r\n");
    if (part)
        buf_printf(&b, "Content-Range: bytes %ld-%d/%d\r\n", from, SIZE - 1, SIZE);
    buf_puts(&b, S("\r\n"));
    bool half = mode == CUT || mode == HANG || mode == CUT_NO_TAG;
    buf_puts(&b, str_sub(body, (size_t)from, half ? HALF : SIZE));
    send_all(fd, buf_str(&b));
    buf_free(&b);
    while (mode == HANG && atomic_load(&g_mode) == HANG)
        os_sleep(2);
}

/**
 * Thread: answer connections, one after the other.
 * @param ud (void*) not used
 * @return (void*) NULL
 */
static void* serve(void* ud) {
    UNUSED(ud);
    for (int fd; (fd = accept(g_fd, NULL, NULL)) >= 0; close(fd)) {
        char head[16384];
        size_t n = 0;
        for (ssize_t k; n < sizeof head - 1; n += (size_t)k) {
            head[n] = 0;
            if (strstr(head, "\r\n\r\n") || (k = read(fd, head + n, sizeof head - 1 - n)) <= 0)
                break;
        }
        head[n] = 0;
        atomic_fetch_add(&g_cookied, strstr(head, "\r\nCookie: ") != NULL);
        const char* range = strstr(head, "\r\nRange: bytes=");
        bool same         = strstr(head, "\r\nIf-Range: \"one\"\r\n") != NULL;
        if (!strncmp(head, "GET /form", 9)) {
            send_all(fd, S("HTTP/1.1 200 X\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                           "<form method=post action=/file.bin><input name=a></form>"
                           "<form action=/file.bin><input name=a></form>"));
            continue;
        }
        if (!strncmp(head, "GET /favicon", 12)) {
            send_all(fd, S("HTTP/1.1 404 X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"));
            continue;
        }
        atomic_fetch_add(&g_asked, 1);
        atomic_fetch_add(&g_ranges, range && same);
        if (!strncmp(head, "POST ", 5)) {
            const char* body = strstr(head, "\r\n\r\n");
            while (body && n < sizeof head - 1 && strlen(body + 4) < 2) {
                const ssize_t k = read(fd, head + n, sizeof head - 1 - n);
                if (k <= 0)
                    break;
                head[n += (size_t)k] = 0;
            }
            atomic_fetch_add(&g_posts, 1);
            atomic_fetch_add(&g_forms, body && !strcmp(body + 4, "a="));
        }
        answer(fd, range && same ? atol(range + 15) : 0);
    }
    return NULL;
}

/**
 * Let the browser work until a download is no longer active, or has a number of bytes.
 * @param d (const Download*)
 * @param bytes (i64)
 * @return (void)
 */
static void run(const Download* d, i64 bytes) {
    for (f64 end = now_ms() + 20000; now_ms() < end && d->state == DL_ACTIVE && d->got < bytes;) {
        app_pump(1);
        os_sleep(1);
    }
}

/**
 * Begin a download and let the server do something with it.
 * @param mode (Mode)
 * @param bytes (i64) wait only until so many are there
 * @return (Download*)
 */
static Download* begin(Mode mode, i64 bytes) {
    char url[100];
    atomic_store(&g_mode, mode);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/file.bin", g_port);
    app_download_from(0, str_c(url), S(""), NULL, S(""), S(""));
    Download* d = vec_last(&app.prof.dls);
    run(d, bytes);
    return d;
}

/**
 * Check that a file is one of those that the server has.
 * @param path (const char*)
 * @param which (int)
 * @return (void)
 */
static void holds(const char* path, int which) {
    Buf b = {0};
    CHECK(file_read(path, &b) && b.n == SIZE && !memcmp(b.p, g_body[which], SIZE));
    buf_free(&b);
}

/**
 * Let a download go on, and check that all of its file is there at the end.
 * @param d (Download*)
 * @param mode (Mode)
 * @param which (int) the file that it must be
 * @param asked (int) how many requests that may take
 * @return (void)
 */
static void goes_on(Download* d, Mode mode, int which, int asked) {
    int before = atomic_load(&g_asked);
    atomic_store(&g_mode, mode);
    app_download_keep(d);
    run(d, INT64_MAX);
    CHECK(d->state == DL_DONE && atomic_load(&g_asked) == before + asked);
    CHECK(d->got == SIZE && access(d->part, F_OK) != 0);
    holds(d->path, which);
    unlink(d->path);
}

/**
 * Check what happens when the connection is lost, by what the server says afterwards.
 * @return (void)
 */
static void lost_connection(void) {
    Buf b       = {0};
    Win* w      = app_front();
    w->dl_open  = false;
    Download* d = begin(CUT, INT64_MAX);
    CHECK(d->state == DL_STOPPED && d->got == HALF && d->total == SIZE && w->dl_open);
    CHECK(d->err && dl_waiting() == 1 && access(d->part, F_OK) == 0);
    CHECK(str_ends(str_c(d->part), S("/file.bin.download")));
    held_words(d, &b);
    CHECK_STR(buf_str(&b), S("120 KB of 300 KB from 127.0.0.1"));
    CHECK_STR(str_c(dl_verb(d, true)), S("Resume"));
    CHECK_STR(str_c(dl_verb(d, false)), S("Remove"));
    buf_free(&b);
    int ranges = atomic_load(&g_ranges);
    goes_on(d, SERVE, 0, 1);
    CHECK(atomic_load(&g_ranges) == ranges + 1);
    goes_on(begin(CUT, INT64_MAX), CHANGED, 1, 1);

    d = begin(CUT, INT64_MAX);
    atomic_store(&g_mode, REFUSE);
    app_download_keep(d);
    run(d, INT64_MAX);
    CHECK(d->state == DL_STOPPED && d->got == HALF && access(d->part, F_OK) == 0);
    CHECK_STR(str_c(d->err), S("server error 403"));
    atomic_store(&g_mode, WRONG_PART);
    app_download_keep(d);
    run(d, 1);
    CHECK(d->got != HALF - 1);
    app_download_cancel(d);
    CHECK(d->state == DL_CANCELED && access(d->part, F_OK) != 0);

    d = begin(CUT, INT64_MAX);
    goes_on(d, OTHER_PART, 0, 2);
    d = begin(UNASKED, INT64_MAX);
    CHECK(d->state == DL_FAILED && access(d->path, F_OK) != 0);
    d          = begin(HANG, HALF);
    char* path = str_dupz(str_c(d->path));
    CHECK(file_write(path, S("mine")));
    atomic_store(&g_mode, CUT);
    run(d, INT64_MAX);
    atomic_store(&g_mode, SERVE);
    app_download_keep(d);
    run(d, INT64_MAX);
    CHECK(d->state == DL_DONE && strcmp(d->path, path) != 0);
    holds(d->path, 0);
    CHECK(file_read(path, &b) && str_eq(buf_str(&b), S("mine")));
    buf_free(&b);
    unlink(d->path);
    unlink(path);
    free(path);

    d = begin(CUT_NO_TAG, INT64_MAX);
    CHECK(d->state == DL_FAILED && access(d->part, F_OK) != 0);
}

/**
 * Check the ends that a file on the disk can have come to: whole, longer than it should be, gone.
 * @return (void)
 */
static void odd_files(void) {
    Download* d = begin(CUT, INT64_MAX);
    CHECK(file_write(d->part, str_n(g_body[0], SIZE)));
    goes_on(d, SERVE, 0, 0);
    d = begin(CUT, INT64_MAX);
    CHECK(file_write(d->part, str_n(g_body[0], SIZE)));
    d->total = -1;
    goes_on(d, AT_END, 0, 1);
    d     = begin(CUT, INT64_MAX);
    Buf b = {0};
    buf_puts(&b, str_n(g_body[0], SIZE));
    buf_puts(&b, S("more"));
    CHECK(file_write(d->part, buf_str(&b)));
    buf_free(&b);
    goes_on(d, SERVE, 0, 1);
    d = begin(CUT, INT64_MAX);
    unlink(d->part);
    CHECK(symlink("/etc/hosts", d->part) == 0);
    app_download_keep(d);
    CHECK(d->state == DL_FAILED && access("/etc/hosts", F_OK) == 0);
    d = begin(CUT, INT64_MAX);
    atomic_store(&g_mode, NO_RANGE);
    app_download_keep(d);
    run(d, INT64_MAX);
    CHECK(d->state == DL_DONE && !d->got);
    unlink(d->path);
    d          = begin(CUT, INT64_MAX);
    size_t n   = app.prof.dls.n;
    char* part = str_dupz(str_c(d->part));
    app_download_delete(d);
    CHECK(app.prof.dls.n == n - 1 && access(part, F_OK) != 0);
    free(part);
}

/**
 * Open the profile and a window.
 * @param prof (const char*)
 * @return (void)
 */
static void open_browser(const char* prof) {
    bool busy;
    CHECK(app_init(prof, false, &busy));
    app_open_initial((const Str[]){S("about:blank")}, 1);
}

/**
 * Check that a frame's download into a file which the user chose is asked for like that, and goes
 * there, after the next start too.
 * @param prof (const char*)
 * @return (void)
 */
static void in_a_frame(const char* prof) {
    char url[5200], to[300];
    snprintf(to, sizeof to, "%s/chosen.bin", prof);
    int n = snprintf(url, sizeof url, "http://127.0.0.1:%d/", g_port);
    memset(url + n, 'u', 5000);
    url[n + 5000] = 0;
    CHECK(file_write(to, S("to be replaced")));
    atomic_store(&g_mode, HANG);
    app_download_from(0, str_c(url), S(""), to, S("http://ad.example"), S("http://news.example"));
    run(vec_last(&app.prof.dls), HALF);
    app_free();
    atomic_store(&g_mode, SERVE);
    open_browser(prof);
    Download* d = vec_last(&app.prof.dls);
    CHECK(d->state == DL_STOPPED && d->chosen);
    CHECK_STR(str_c(d->top), S("http://news.example"));
    CHECK_STR(str_c(d->url), str_c(url));
    goes_on(d, SERVE, 0, 1);
    CHECK(!strcmp(d->path, to));
}

/**
 * Check that a frame's download sends no cookies that only a storage access grant would allow.
 * @return (void)
 */
static void frame_grant(void) {
    char url[64];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/granted", g_port);
    Url u;
    CHECK(url_parse(str_c(url), NULL, &u));
    Net* net = browser_net(app.b);
    cookies_set(net, &u, S("n=1; SameSite=None; Secure"), true);
    net_set_storage_access(net, S("http://news.example"), &u, true);
    url_free(&u);
    atomic_store(&g_mode, SERVE);
    static const char* const tops[] = {"", "http://news.example"};
    for (int i = 0; i < 2; i++) {
        atomic_store(&g_cookied, 0);
        app_download_from(0, str_c(url), S(""), NULL, str_c(url), str_c(tops[i]));
        run(vec_last(&app.prof.dls), INT64_MAX);
        CHECK(vec_last(&app.prof.dls)->state == DL_DONE && atomic_load(&g_cookied) == !i);
        unlink(vec_last(&app.prof.dls)->path);
    }
}

/**
 * Check that a download which ran when the browser was closed, or died, can go on at the next
 * start, and that this is said once.
 * @param prof (const char*)
 * @return (void)
 */
static void next_start(const char* prof) {
    char list[300], part[1000];
    Buf was = {0}, half = {0};
    snprintf(list, sizeof list, "%s/downloads", prof);
    Download* d = begin(HANG, HALF);
    CHECK(d->state == DL_ACTIVE && d->got == HALF);
    snprintf(part, sizeof part, "%s", d->part);
    CHECK(file_read(list, &was) && file_read(part, &half) && half.n == HALF);
    app_free();
    atomic_store(&g_mode, SERVE);
    CHECK(access(part, F_OK) == 0);
    open_browser(prof);
    d = vec_last(&app.prof.dls);
    CHECK(d->state == DL_STOPPED && d->got == HALF && d->total == SIZE && app_front()->dl_open);
    Win* w = app_front();
    win_open(w, S(""), true, -1);
    w->dl_open = true;
    chrome_layout(w);
    Rect card = w->g.card, dlp = w->g.dlp, both = chrome_layer_rect(w, L_POPUP);
    CHECK(!rect_empty(card) && !rect_empty(dlp));
    CHECK(both.y <= MIN(card.y, dlp.y) && both.y + both.h >= dlp.y + dlp.h);
    CHECK(both.x <= MIN(card.x, dlp.x) && both.x + both.w >= card.x + card.w);
    CHECK(chrome_hit(w, dlp.x + 10, dlp.y + dlp.h - 3).kind == H_DLP);
    app_free();
    open_browser(prof);
    CHECK(vec_last(&app.prof.dls)->state == DL_STOPPED && !app_front()->dl_open);
    goes_on(vec_last(&app.prof.dls), SERVE, 0, 1);
    app_free();
    CHECK(file_write(list, buf_str(&was)) && file_write(part, buf_str(&half)));
    open_browser(prof);
    d = vec_last(&app.prof.dls);
    CHECK(d->state == DL_STOPPED && d->got == HALF && app_front()->dl_open);
    goes_on(d, SERVE, 0, 1);
    app_free();
    CHECK(file_write(list, buf_str(&was)));
    open_browser(prof);
    CHECK(vec_last(&app.prof.dls)->state == DL_FAILED && !dl_waiting());
    buf_free(&was);
    buf_free(&half);
}

/**
 * Submit a form of a page and let the server do something with it.
 * @param n (int) 0: by POST, 1: by GET
 * @param mode (Mode)
 * @param bytes (i64) wait only until so many are there
 * @return (Download*) or NULL
 */
static Download* submit(int n, Mode mode, i64 bytes) {
    const size_t had = app.prof.dls.n;
    char url[100], js[60];
    Buf b = {0};
    snprintf(url, sizeof url, "http://127.0.0.1:%d/form", g_port);
    snprintf(js, sizeof js, "void document.forms[%d].submit()", n);
    atomic_store(&g_mode, mode);
    win_navigate(app_front(), str_c(url));
    page_run(win_tab(app_front())->page, 8000);
    page_eval(win_tab(app_front())->page, str_c(js), &b);
    buf_free(&b);
    for (f64 end = now_ms() + 20000; now_ms() < end && app.prof.dls.n == had; usleep(1000))
        app_pump(1);
    CHECK(app.prof.dls.n == had + 1);
    if (app.prof.dls.n == had)
        return NULL;
    run(vec_last(&app.prof.dls), bytes);
    return vec_last(&app.prof.dls);
}

/**
 * Check that the answer to a form which was cut off goes on only if the form asked by GET, and that
 * no other is offered or left on the disk, also after a crash.
 * @param prof (const char*)
 * @return (void)
 */
static void form_answers(const char* prof) {
    char list[300], part[1000];
    Buf was = {0}, half = {0};
    snprintf(list, sizeof list, "%s/downloads", prof);
    open_browser(prof);
    Download* d = submit(1, CUT, INT64_MAX);
    if (d) {
        CHECK(d->state == DL_STOPPED && d->got == HALF && !d->once);
        goes_on(d, SERVE, 0, 1);
    }
    int asked = atomic_load(&g_asked);
    d         = submit(0, CUT, INT64_MAX);
    if (d)
        CHECK(d->state == DL_FAILED && d->once && !d->part && !dl_waiting());
    CHECK(atomic_load(&g_asked) == asked + 1);
    d = submit(0, HANG, HALF);
    if (d) {
        CHECK(d->state == DL_ACTIVE && d->once && d->got == HALF);
        snprintf(part, sizeof part, "%s", d->part);
        CHECK(file_read(list, &was) && file_read(part, &half) && half.n == HALF);
        app_free();
        CHECK(access(part, F_OK) != 0);
        CHECK(file_write(list, buf_str(&was)) && file_write(part, buf_str(&half)));
        open_browser(prof);
        d = vec_last(&app.prof.dls);
        CHECK(d->state == DL_FAILED && d->once && !dl_waiting() && access(part, F_OK) != 0);
        asked = atomic_load(&g_asked);
        app_download_again(d);
        CHECK(vec_last(&app.prof.dls) == d && atomic_load(&g_asked) == asked);
    }
    buf_free(&was);
    buf_free(&half);
}

/**
 * Check that the answer to a form goes on by sending it again, when the server can send parts and
 * the user agrees.
 * @return (void)
 */
static void form_again(void) {
    atomic_store(&g_parts, 1);
    atomic_store(&g_posts, 0);
    atomic_store(&g_forms, 0);
    Download* d = submit(0, CUT, INT64_MAX);
    if (d) {
        CHECK(d->state == DL_STOPPED && d->once && d->got == HALF);
        CHECK(atomic_load(&g_posts) == 1);
        dialogs   = 0;
        answer_is = 0;
        app_download_keep(d);
        CHECK(dialogs == 1 && d->state == DL_STOPPED && atomic_load(&g_posts) == 1);
        answer_is = 1;
        atomic_store(&g_mode, SERVE);
        app_download_keep(d);
        run(d, INT64_MAX);
        CHECK(dialogs == 2 && d->state == DL_DONE && !d->post.n);
        CHECK(atomic_load(&g_posts) == 2 && atomic_load(&g_forms) == 2);
        holds(d->path, 0);
    }
    atomic_store(&g_parts, 0);
}

/**
 * Check that with one download at a time the next waits until the first is over.
 * @return (void)
 */
static void in_turn(void) {
    app_home()->prof.set.dl_at_once = 1;
    atomic_store(&g_asked, 0);
    Download* a = begin(HANG, HALF);
    char url[100];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/second.bin", g_port);
    app_download_from(0, str_c(url), S(""), NULL, S(""), S(""));
    Download* b = vec_last(&app.prof.dls);
    for (int i = 0; i < 100; i++) {
        app_pump(1);
        os_sleep(1);
    }
    CHECK(a->state == DL_ACTIVE && b->state == DL_ACTIVE && b->queued && !b->got);
    CHECK(atomic_load(&g_asked) == 1);
    atomic_store(&g_mode, SERVE);
    app_download_cancel(a);
    run(b, INT64_MAX);
    CHECK(b->state == DL_DONE && !b->queued);
    holds(b->path, 0);
    app_home()->prof.set.dl_at_once = 0;
}

/**
 * Check that a speed limit holds a download back, and that all of the file still comes.
 * @return (void)
 */
static void held_back(void) {
    app_home()->prof.set.dl_speed = 1;
    const f64 start               = now_ms();
    Download* d                   = begin(SERVE, INT64_MAX);
    CHECK(d->state == DL_DONE);
    CHECK(now_ms() - start > 2000);
    holds(d->path, 0);
    app_home()->prof.set.dl_speed = 0;
}

/**
 * Check that a download can be canceled, and the browser be closed, while its file is looked at.
 * @param prof (const char*)
 * @return (void)
 */
static void while_judged(const char* prof) {
    Download* d = begin(SERVE, 0);
    for (int i = 0; i < 5000 && !d->judging && d->state == DL_ACTIVE; i++) {
        net_poll(browser_net(app.b));
        os_sleep(1);
    }
    CHECK(d->judging && d->state == DL_ACTIVE);
    app_download_cancel(d);
    CHECK(d->state == DL_CANCELED && access(d->part, F_OK) != 0);
    judge_finish();
    CHECK(d->state == DL_CANCELED && access(d->path, F_OK) != 0);
    d = begin(SERVE, 0);
    for (int i = 0; i < 5000 && !d->judging && d->state == DL_ACTIVE; i++) {
        net_poll(browser_net(app.b));
        os_sleep(1);
    }
    CHECK(d->judging);
    app_free();
    open_browser(prof);
    d = vec_last(&app.prof.dls);
    CHECK(d->state == DL_DONE);
    holds(d->path, 0);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    alarm(240);
    signal(SIGPIPE, SIG_IGN);
    char dir[] = "/tmp/cbrsXXXXXX", home[100], prof[100], p[300];
    if (!mkdtemp(dir))
        return 1;
    snprintf(home, sizeof home, "%s/home", dir);
    snprintf(prof, sizeof prof, "%s/profile", dir);
    snprintf(p, sizeof p, "%s/Downloads", home);
    mkdir(home, 0700);
    mkdir(p, 0700);
    setenv("HOME", home, 1);
    for (int i = 0; i < SIZE; i++) {
        g_body[0][i] = (char)('a' + i * 7 / 3 % 26);
        g_body[1][i] = (char)('A' + i * 5 / 3 % 26);
    }
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len        = sizeof a;
    g_fd                 = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(g_fd, (struct sockaddr*)&a, len) && !listen(g_fd, 16));
    getsockname(g_fd, (struct sockaddr*)&a, &len);
    g_port = ntohs(a.sin_port);
    pthread_t t;
    pthread_create(&t, NULL, serve, NULL);
    open_browser(prof);
    lost_connection();
    odd_files();
    next_start(prof);
    in_a_frame(prof);
    frame_grant();
    while_judged(prof);
    app_free();
    form_answers(prof);
    form_again();
    in_turn();
    held_back();
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
