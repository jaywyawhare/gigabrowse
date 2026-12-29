#include "../../src/shell/window_priv.h"
#include "../scratch.h"
#include "../test.h"
#include "engine.h"
#include "net.h"
#include "os.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

#define HOURS(n) ((n) * 3600e3)

enum { LISTS = 6 };

typedef enum { GIVE, SAME, BROKEN, PAGE, PROSE, TINY, HUGE_LIST } Mode;

static struct {
    int fd;
    atomic_int mode, asked, told, conditional;
    pthread_mutex_t mu;
    Buf heads;
} g_server = {.mu = PTHREAD_MUTEX_INITIALIZER};

/**
 * Write a filter list with its checksum.
 * @param out (Buf*)
 * @param rules (int) how many
 * @return (void)
 */
static void list_make(Buf* out, int rules) {
    Buf plain = {0};
    buf_puts(&plain, S("[Adblock Plus 2.0]\n! Title: T\n"));
    const size_t head = plain.n;
    for (int i = 0; i < rules; i++)
        buf_printf(&plain, "||host%d.example^\n", i);
    u8 sum[EVP_MAX_MD_SIZE], text64[EVP_MAX_MD_SIZE * 2];
    unsigned n = 0;
    CHECK(EVP_Digest(plain.p, plain.n, sum, &n, EVP_md5(), NULL) == 1);
    EVP_EncodeBlock(text64, sum, (int)n);
    buf_puts(out, str_sub(buf_str(&plain), 0, head));
    buf_printf(out, "! Checksum: %.22s\n", (const char*)text64);
    buf_puts(out, str_sub(buf_str(&plain), head, plain.n));
    buf_free(&plain);
}

/**
 * Answer one request as the mode says.
 * @param fd (int)
 * @param head (Str) of the request
 * @return (void)
 */
static void answer(int fd, Str head) {
    const Mode mode = (Mode)atomic_load(&g_server.mode);
    const bool told = str_find(head, S("if-none-match: \"v1\"\r\n")) >= 0;
    atomic_fetch_add(&g_server.conditional, told);
    Buf body = {0}, out = {0};
    if (mode == PAGE)
        buf_puts(&body, S("<!doctype html><title>Sign in</title>"));
    else if (mode == PROSE) {
        buf_puts(&body, S("! Title: T\n"));
        for (int i = 0; i < 100; i++)
            buf_puts(&body, S("please sign in to the network first\n"));
    } else if (mode != BROKEN && !(mode == SAME && told))
        list_make(&body, mode == TINY ? 1 : mode == HUGE_LIST ? 100000 : 100);
    const char* status = mode == BROKEN         ? "500 No"
                         : mode == SAME && told ? "304 Not Modified"
                                                : "200 OK";
    buf_printf(&out,
               "HTTP/1.1 %s\r\nETag: \"v1\"\r\nLast-Modified: Mon, 01 Jun 2026 00:00:00 GMT\r\n"
               "Content-Length: %zu\r\nConnection: close\r\n\r\n",
               status, body.n);
    buf_puts(&out, buf_str(&body));
    for (size_t at = 0; at < out.n;) {
        const ssize_t k = send(fd, out.p + at, out.n - at, 0);
        if (k <= 0)
            break;
        at += (size_t)k;
    }
    atomic_fetch_add(&g_server.told, mode == SAME && told);
    buf_free(&body);
    buf_free(&out);
}

/**
 * Thread: take one connection after the other and keep what was asked.
 * @param unused (void*)
 * @return (void*) NULL
 */
static void* serve(void* unused) {
    UNUSED(unused);
    for (;;) {
        const int fd = accept(g_server.fd, NULL, NULL);
        if (fd < 0)
            return NULL;
        char in[4096];
        size_t n = 0;
        for (ssize_t k; n < sizeof in && (k = recv(fd, in + n, sizeof in - n, 0)) > 0;) {
            n += (size_t)k;
            if (str_find(str_n(in, n), S("\r\n\r\n")) >= 0)
                break;
        }
        pthread_mutex_lock(&g_server.mu);
        buf_puts(&g_server.heads, str_n(in, n));
        pthread_mutex_unlock(&g_server.mu);
        atomic_fetch_add(&g_server.asked, 1);
        answer(fd, str_n(in, n));
        close(fd);
    }
}

/**
 * Listen on this computer and have the lists fetched from there.
 * @return (void)
 */
static void server_start(void) {
    static char base[64];
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n          = sizeof a;
    g_server.fd          = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(g_server.fd, (struct sockaddr*)&a, sizeof a) && !listen(g_server.fd, 16));
    CHECK(!getsockname(g_server.fd, (struct sockaddr*)&a, &n));
    snprintf(base, sizeof base, "http://127.0.0.1:%d/", ntohs(a.sin_port));
    lists_mirror(base);
    pthread_t t;
    CHECK(!pthread_create(&t, NULL, serve, NULL) && !pthread_detach(t));
}

/**
 * Run the updater until it has nothing in hand.
 * @return (int) the requests that the server got meanwhile
 */
static int run(void) {
    const int before = atomic_load(&g_server.asked);
    const f64 end    = now_ms() + 30e3;
    bool busy;
    lists_pump();
    do {
        net_poll(browser_net(app.b));
        os_sleep(2);
        lists_pump();
        lists_state(&busy);
    } while (busy && now_ms() < end);
    CHECK(!busy);
    return atomic_load(&g_server.asked) - before;
}

/**
 * Do as a start of the browser does, so many hours from now.
 * @param hours (int)
 * @return (int) requests
 */
static int start_at(int hours) {
    lists_stop();
    time_shift(HOURS(hours) - 60e3, 0);
    lists_pump();
    time_shift(HOURS(hours), 0);
    return run();
}

/**
 * Tell how large the file of a list is.
 * @param file (const char*)
 * @return (size_t)
 */
static size_t size_of(const char* file) {
    char path[1200];
    OsStat st;
    return lists_path(path, file) && os_stat(path, &st) ? (size_t)st.size : 0;
}

/**
 * Check that nothing is asked before the user agrees, and what a request says of who asks.
 * @return (void)
 */
static void first_round(void) {
    CHECK(start_at(1) == 0);
    time_shift(0, 0);
    lists_agree(true);
    CHECK(run() == LISTS);
    CHECK(size_of("easylist.txt") > 1000 && size_of("ublock-filters.txt") > 1000);
    pthread_mutex_lock(&g_server.mu);
    const Str heads = buf_str(&g_server.heads);
    CHECK(str_find(heads, S("User-Agent: Mozilla/5.0\r\n")) >= 0);
    CHECK(str_find(heads, S("Cookie:")) < 0 && str_find(heads, S("Referer:")) < 0);
    CHECK(str_find(heads, S("sec-ch-ua")) < 0 && str_find(heads, S("AppleWebKit")) < 0);
    CHECK(str_find(heads, S("if-none-match")) < 0 && str_find(heads, S("If-None-Match")) < 0);
    pthread_mutex_unlock(&g_server.mu);
}

/**
 * Check the daily limit and the answer that nothing has changed.
 * @return (void)
 */
static void daily(void) {
    atomic_store(&g_server.mode, SAME);
    const size_t size = size_of("ublock-quick-fixes.txt");
    CHECK(start_at(23) == 0);
    CHECK(start_at(25) == 1);
    CHECK(atomic_load(&g_server.conditional) == 1 && atomic_load(&g_server.told) == 1);
    CHECK(size_of("ublock-quick-fixes.txt") == size);
    bool busy;
    CHECK(!lists_state(&busy).n);
    CHECK(start_at(26) == 0);
}

/**
 * Check that a failure keeps the old lists and is not tried again the same day.
 * @return (void)
 */
static void failing(void) {
    atomic_store(&g_server.mode, BROKEN);
    const size_t size = size_of("ublock-filters.txt");
    CHECK(start_at(50) == 3);
    bool busy;
    CHECK(str_starts(lists_state(&busy), S("There is no usable list at ")));
    CHECK(size_of("ublock-filters.txt") == size);
    CHECK(start_at(51) == 0);
    CHECK(start_at(73) == 0);
    CHECK(start_at(75) == 3);
}

/**
 * Check that "Update Now" asks at once, and that what looks wrong does not replace a list.
 * @return (void)
 */
static void bad_data(void) {
    static const Mode modes[] = {PAGE, PROSE, TINY, HUGE_LIST};
    const size_t size         = size_of("easylist.txt");
    time_shift(0, 0);
    for (size_t i = 0; i < ARRAY_LEN(modes); i++) {
        atomic_store(&g_server.mode, modes[i]);
        lists_update();
        CHECK(run() == LISTS);
        bool busy;
        CHECK(str_starts(lists_state(&busy), S("The list made no sense that came from ")));
        CHECK(size_of("easylist.txt") == size && size_of("ublock-filters.txt") == size);
    }
    CHECK(!lists_plausible(NULL, S("! Title: T\n")));
    CHECK(!lists_plausible(NULL, S("! Title: T\n||a.com^\n\0\n")));
}

/**
 * Test the automatic update of the filter lists against a server on this computer.
 * @return (int)
 */
int main(void) {
    alarm(120);
    ScratchPath dir;
    bool busy;
    if (!scratch_new(dir, "cblists"))
        return 1;
    CHECK(app_init(dir, false, &busy));
    app_browse();
    server_start();
    first_round();
    daily();
    failing();
    bad_data();
    app_free();
    scratch_free(dir);
    TEST_DONE();
}
