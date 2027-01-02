#ifndef FILE_SERVER_H
#define FILE_SERVER_H
#include <openssl/evp.h>
#include "base.h"
#include "os.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

enum { FILE_SIZE = 24 << 20, FILE_CHUNK = 32 << 10 };

typedef enum {
    PARTS_GOOD,
    PARTS_IGNORED,
    PARTS_CHANGED,
    PARTS_OTHER,
    PARTS_NAMELESS,
    PARTS_SHIFTED,
    PARTS_OTHER_TOTAL,
    PARTS_NO_RANGE,
    PARTS_PACKED,
    PARTS_BACKWARDS,
    PARTS_BUSY,
    PARTS_CLOSED,
    PARTS_CUT,
    PARTS_HANG,
    PARTS_DRIBBLE,
    PARTS_MOVED,
    PARTS_CAPPED,
    PARTS__N,
    PARTS_ANY = PARTS__N
} PartsMode;

static struct {
    int fd, port;
    char* body[2];
    atomic_int mode, version;
    atomic_int rate;
    atomic_int shared;
    atomic_int asked, ranges, open, most_open, hung, bare;
    atomic_bool stop, gone;
    atomic_bool no_ranges;
    atomic_bool by_date;
    atomic_llong sent;
    pthread_mutex_t pace;
    f64 paced;
    const char* cookie;
    const char* auth;
    atomic_bool digest;
    atomic_int nonce, digested;
    atomic_int leaked;
    atomic_int denied;
} g_files = {.pace = PTHREAD_MUTEX_INITIALIZER};

/**
 * Wait until all connections together may have sent so much more.
 * @param n (size_t)
 * @return (void)
 */
static void files_pace(size_t n) {
    int rate = atomic_load(&g_files.shared);
    if (!rate)
        return;
    pthread_mutex_lock(&g_files.pace);
    f64 now       = now_ms();
    g_files.paced = MAX(g_files.paced, now - 50) + (f64)n * 1000 / rate;
    f64 until     = g_files.paced;
    pthread_mutex_unlock(&g_files.pace);
    if (until > now)
        os_sleep(until - now);
}

/**
 * Send bytes at the rate that is set.
 * @param fd (int)
 * @param s (Str)
 * @return (bool) false when the other side has gone
 */
static bool files_send(int fd, Str s) {
    f64 begun = now_ms(), sent = 0;
    while (s.n) {
        size_t n = MIN(s.n, (size_t)FILE_CHUNK);
        files_pace(n);
        for (size_t k = 0; k < n;) {
            ssize_t w = send(fd, s.p + k, n - k, 0);
            if (w <= 0 || atomic_load(&g_files.gone))
                return false;
            k += (size_t)w;
        }
        atomic_fetch_add(&g_files.sent, (long long)n);
        s = str_sub(s, n, s.n);
        sent += (f64)n;
        int rate = atomic_load(&g_files.rate);
        f64 due = rate ? begun + sent * 1000 / rate : 0, now = now_ms();
        if (due > now)
            os_sleep(due - now);
    }
    return true;
}

/**
 * Append the headers that say which version of the file it is.
 * @param b (Buf*)
 * @param version (int)
 * @return (void)
 */
static void files_version(Buf* b, int version) {
    if (atomic_load(&g_files.by_date))
        buf_printf(b,
                   "Date: Sat, 26 Dec 2026 10:00:00 GMT\r\n"
                   "Last-Modified: Fri, 25 Dec 2026 10:00:0%d GMT\r\n",
                   version);
    else
        buf_printf(b, "ETag: \"v%d\"\r\n", version);
}

/**
 * Answer with the whole file.
 * @param fd (int)
 * @param version (int)
 * @return (bool) the connection can go on
 */
static bool files_whole(int fd, int version) {
    Buf b = {0};
    buf_printf(&b,
               "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
               "Content-Length: %d\r\n%s",
               FILE_SIZE, atomic_load(&g_files.no_ranges) ? "" : "Accept-Ranges: bytes\r\n");
    files_version(&b, version);
    buf_puts(&b, S("\r\n"));
    bool ok =
        files_send(fd, buf_str(&b)) && files_send(fd, str_n(g_files.body[version], FILE_SIZE));
    buf_free(&b);
    return ok;
}

/**
 * Answer without a file.
 * @param fd (int)
 * @param head (const char*) status and headers
 * @return (bool)
 */
static bool files_say(int fd, const char* head) {
    Buf b = {0};
    buf_printf(&b, "HTTP/1.1 %s\r\nContent-Length: 0\r\n\r\n", head);
    bool ok = files_send(fd, buf_str(&b));
    buf_free(&b);
    return ok;
}

/**
 * Answer with a part of the file.
 * @param fd (int)
 * @param from (long)
 * @param to (long) the last byte
 * @param mode (PartsMode)
 * @return (bool)
 */
static bool files_part(int fd, long from, long to, PartsMode mode) {
    int version = atomic_load(&g_files.version);
    bool other  = mode == PARTS_OTHER || mode == PARTS_NAMELESS;
    long total  = FILE_SIZE + (mode == PARTS_OTHER_TOTAL ? 9 : 0);
    Buf b       = {0};
    from -= mode == PARTS_SHIFTED;
    to -= mode == PARTS_SHIFTED;
    if (mode == PARTS_DRIBBLE)
        to = from;
    if (mode == PARTS_CAPPED)
        to = MIN(to, from + (2 << 20) - 1);
    buf_printf(&b,
               "HTTP/1.1 206 Partial Content\r\nContent-Type: application/octet-stream\r\n"
               "Content-Length: %ld\r\n",
               to - from + 1);
    if (mode == PARTS_BACKWARDS)
        buf_printf(&b, "Content-Range: bytes %ld-%ld/%ld\r\n", from, from - 5, total);
    else if (mode != PARTS_NO_RANGE)
        buf_printf(&b, "Content-Range: bytes %ld-%ld/%ld\r\n", from, to, total);
    if (mode == PARTS_PACKED)
        buf_puts(&b, S("Content-Encoding: gzip\r\n"));
    if (mode != PARTS_NAMELESS)
        files_version(&b, other ? !version : version);
    buf_puts(&b, S("\r\n"));
    size_t n = (size_t)(to - from + 1);
    if (mode == PARTS_CUT || mode == PARTS_HANG)
        n = MIN(n, 300000);
    bool ok = files_send(fd, buf_str(&b)) &&
              files_send(fd, str_n(g_files.body[other ? !version : version] + from, n));
    buf_free(&b);
    while (ok && mode == PARTS_HANG && !atomic_load(&g_files.stop)) {
        char c;
        if (recv(fd, &c, 1, MSG_DONTWAIT) == 0)
            break;
        os_sleep(5);
    }
    return ok && mode != PARTS_CUT && mode != PARTS_HANG;
}

/**
 * Answer a request for a part in the way that is set.
 * @param fd (int)
 * @param from (long)
 * @param to (long)
 * @param same (bool) the version is the one that If-Range names
 * @return (bool)
 */
static bool files_range(int fd, long from, long to, bool same) {
    PartsMode mode = (PartsMode)atomic_load(&g_files.mode);
    if (mode == PARTS_ANY) {
        u32 r;
        os_random(&r, sizeof r);
        mode = r % 3 ? (PartsMode)(r / 3 % PARTS__N) : PARTS_GOOD;
        mode = mode == PARTS_HANG ? PARTS_CUT : mode;
    }
    if (mode == PARTS_HANG && atomic_fetch_add(&g_files.hung, 1))
        mode = PARTS_GOOD;
    if (mode == PARTS_CHANGED || mode == PARTS_IGNORED || !same)
        return files_whole(fd, atomic_load(&g_files.version) ^ (mode == PARTS_CHANGED));
    if (mode == PARTS_BUSY)
        return files_say(fd, "429 Too Many Requests\r\nRetry-After: 1");
    if (mode == PARTS_CLOSED && atomic_load(&g_files.open) > 2)
        return files_say(fd, "503 Service Unavailable");
    if (mode == PARTS_MOVED)
        return files_say(fd, "302 Found\r\nLocation: /elsewhere.bin");
    return files_part(fd, from, to, mode);
}

/**
 * Hash a text with SHA-256 and write it in hex.
 * @param text (const char*)
 * @param out (char*) room for 65
 * @return (void)
 */
static void files_hex(const char* text, char* out) {
    u8 sum[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    EVP_Digest(text, strlen(text), sum, &n, EVP_sha256(), NULL);
    for (unsigned i = 0; i < n; i++)
        snprintf(out + 2 * i, 3, "%02x", sum[i]);
}

/**
 * Find what a Digest login says under a name.
 * @param head (const char*) of the request
 * @param name (const char*) with its = and any quote
 * @param out (char*) room for 128
 * @return (void)
 */
static void files_field(const char* head, const char* name, char* out) {
    const char* at = strstr(head, name);
    at             = at ? at + strlen(name) : "";
    snprintf(out, 128, "%.*s", (int)strcspn(at, "\",\r"), at);
}

/**
 * Check a Digest login as a server does, for ann with her password.
 * @param head (const char*) of the request
 * @return (int) 1: right, -1: right but for an old nonce, 0: wrong or none
 */
static int files_digest(const char* head) {
    char nonce[128], nc[128], cnonce[128], said[128], uri[128], now[16];
    char one[65], two[65], want[65], z[700];
    if (!strstr(head, "\r\nAuthorization: Digest username=\"ann\""))
        return 0;
    files_field(head, " nonce=\"", nonce);
    files_field(head, " nc=", nc);
    files_field(head, " cnonce=\"", cnonce);
    files_field(head, " response=\"", said);
    files_field(head, " uri=\"", uri);
    const char* asked = strchr(head, ' ');
    if (!asked || strncmp(asked + 1, uri, strlen(uri)) || asked[1 + strlen(uri)] != ' ')
        return 0;
    files_hex("ann:Vault 7:p\xC3\xA4:ss", one);
    snprintf(z, sizeof z, "GET:%s", uri);
    files_hex(z, two);
    snprintf(z, sizeof z, "%s:%s:%s:%s:auth:%s", one, nonce, nc, cnonce, two);
    files_hex(z, want);
    snprintf(now, sizeof now, "n%d", atomic_load(&g_files.nonce));
    return strcmp(want, said) ? 0 : strcmp(nonce, now) ? -1 : 1;
}

/**
 * Answer one request.
 * @param fd (int)
 * @param head (const char*)
 * @return (bool) the connection can go on
 */
static bool files_answer(int fd, const char* head) {
    const char *range = strstr(head, "\r\nRange: bytes="), *when = strstr(head, "\r\nIf-Range: ");
    char tag[60];
    int version = atomic_load(&g_files.version);
    if (!strncmp(head, "GET /moved", 10))
        return files_say(fd, "302 Found\r\nLocation: /file.bin?key=1");
    if (!strncmp(head, "GET /away", 9) || !strncmp(head, "GET /to", 7)) {
        char to[100];
        snprintf(to, sizeof to, "302 Found\r\nLocation: http://localhost:%d/%s", g_files.port,
                 head[5] == 'a' ? "open.bin" : "file.bin");
        if (head[5] == 't' || !g_files.auth || strstr(head, g_files.auth))
            return files_say(fd, to);
    }
    const bool open = !strncmp(head, "GET /open.bin", 13);
    if (open && strstr(head, "\r\nAuthorization:"))
        atomic_fetch_add(&g_files.leaked, 1);
    if (atomic_load(&g_files.digest)) {
        const int right = files_digest(head);
        if (right <= 0) {
            char ask[200];
            atomic_fetch_add(&g_files.denied, 1);
            snprintf(ask, sizeof ask,
                     "401 Unauthorized\r\nWWW-Authenticate: Digest realm=\"Vault 7\", "
                     "qop=\"auth\", algorithm=SHA-256, nonce=\"n%d\"%s",
                     atomic_load(&g_files.nonce), right ? ", stale=true" : "");
            return files_say(fd, ask);
        }
        atomic_fetch_add(&g_files.digested, 1);
    }
    if (g_files.auth && !open && !strstr(head, g_files.auth)) {
        atomic_fetch_add(&g_files.denied, 1);
        return files_say(fd, "401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"Vault 7\"");
    }
    atomic_fetch_add(&g_files.asked, 1);
    if ((g_files.cookie && !strstr(head, g_files.cookie)) || (range && !when))
        atomic_fetch_add(&g_files.bare, 1);
    if (!range)
        return files_whole(fd, version);
    atomic_fetch_add(&g_files.ranges, 1);
    snprintf(tag, sizeof tag,
             atomic_load(&g_files.by_date) ? "Fri, 25 Dec 2026 10:00:0%d GMT\r\n" : "\"v%d\"\r\n",
             version);
    char* end;
    long from = strtol(range + 15, &end, 10), to = strtol(end + 1, NULL, 10);
    to = to ? to : FILE_SIZE - 1;
    return files_range(fd, from, to, when && !strncmp(when + 12, tag, strlen(tag)));
}

/**
 * Thread: answer what comes on one connection.
 * @param ud (void*) its socket
 * @return (void*) NULL
 */
static void* files_connection(void* ud) {
    int fd = (int)(intptr_t)ud, on = 1, room = 256 << 10;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
    int open = atomic_fetch_add(&g_files.open, 1) + 1, most = atomic_load(&g_files.most_open);
    while (open > most && !atomic_compare_exchange_weak(&g_files.most_open, &most, open))
        ;
    for (bool on_it = true; on_it && !atomic_load(&g_files.gone);) {
        char head[16384];
        size_t n = 0;
        for (ssize_t k; n < sizeof head - 1; n += (size_t)k) {
            head[n] = 0;
            if (strstr(head, "\r\n\r\n") || (k = read(fd, head + n, sizeof head - 1 - n)) <= 0)
                break;
        }
        head[n] = 0;
        on_it   = strstr(head, "\r\n\r\n") && files_answer(fd, head);
    }
    atomic_fetch_sub(&g_files.open, 1);
    close(fd);
    return NULL;
}

/**
 * Thread: take connections.
 * @param ud (void*) not used
 * @return (void*) NULL
 */
static void* files_run(void* ud) {
    UNUSED(ud);
    for (int fd; (fd = accept(g_files.fd, NULL, NULL)) >= 0;)
        if (!os_thread(files_connection, (void*)(intptr_t)fd, 0))
            close(fd);
    return NULL;
}

/**
 * Begin to serve on a free port.
 * @return (bool)
 */
static bool files_start(void) {
    for (int v = 0; v < 2; v++) {
        u64 x           = 88172645463325252ull + (u64)v;
        g_files.body[v] = xmalloc(FILE_SIZE);
        for (size_t i = 0; i < FILE_SIZE; i += 8) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            memcpy(g_files.body[v] + i, &x, 8);
        }
    }
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len        = sizeof a;
    g_files.fd           = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(g_files.fd, (struct sockaddr*)&a, len) || listen(g_files.fd, 64))
        return false;
    getsockname(g_files.fd, (struct sockaddr*)&a, &len);
    g_files.port = ntohs(a.sin_port);
    return os_thread(files_run, NULL, 0);
}
#endif
