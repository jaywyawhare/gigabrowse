#include "relay.h"
#include "os.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

enum { MDNS_PORT = 5353, MDNS_NAMES = 32, LOOK_MS = 400, PACK_MAX = 1500 };

typedef struct Known {
    char name[80];
    RtcAddr addr;
    int refs;
} Known;

struct RtcNames {
    int pipe[2];
    char name[80];
    void (*done)(void* ud, Str name, bool ok);
    void* ud;
};

static struct {
    pthread_mutex_t lock;
    pthread_t thread;
    Known all[MDNS_NAMES];
    int fd4, fd6, wake[2];
    bool run, started;
} g_mdns = {.lock = PTHREAD_MUTEX_INITIALIZER, .fd4 = -1, .fd6 = -1, .wake = {-1, -1}};

/**
 * Make a socket that never waits and that no child inherits.
 * @param family (int)
 * @return (int) -1 when that is not possible
 */
static int mdns_sock(int family) {
    const int fd = socket(family, SOCK_DGRAM, 0);
    if (fd >= 0) {
        fcntl(fd, F_SETFL, O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    return fd;
}

/**
 * Join the group of mDNS and bind its port.
 * @param fd (int)
 * @param family (int)
 * @return (bool)
 */
static bool mdns_bind(int fd, int family) {
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
    if (family == AF_INET) {
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(MDNS_PORT)};
        struct ip_mreq m     = {.imr_multiaddr.s_addr = inet_addr("224.0.0.251")};
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &on, sizeof on);
        setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m);
        return !bind(fd, (struct sockaddr*)&a, sizeof a);
    }
    struct sockaddr_in6 a = {.sin6_family = AF_INET6, .sin6_port = htons(MDNS_PORT)};
    struct ipv6_mreq m    = {.ipv6mr_interface = 0};
    inet_pton(AF_INET6, "ff02::fb", &m.ipv6mr_multiaddr);
    setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &on, sizeof on);
    setsockopt(fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, &m, sizeof m);
    return !bind(fd, (struct sockaddr*)&a, sizeof a);
}

/**
 * Write a DNS name.
 * @param b (Buf*)
 * @param name (const char*)
 * @return (void)
 */
static void put_name(Buf* b, const char* name) {
    for (const char* p = name; *p;) {
        const char* dot = strchr(p, '.');
        const size_t n  = dot ? (size_t)(dot - p) : strlen(p);
        buf_putc(b, (char)n);
        buf_put(b, p, n);
        p += n + (dot ? 1 : 0);
        if (!dot)
            break;
    }
    buf_putc(b, 0);
}

/**
 * Read a DNS name, with jumps.
 * @param p (const u8*)
 * @param n (size_t)
 * @param at (size_t*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool get_name(const u8* p, size_t n, size_t* at, char* out, size_t cap) {
    size_t i = *at, used = 0, hops = 0;
    bool jumped = false;
    out[0]      = 0;
    while (i < n && hops < 8) {
        const u8 len = p[i];
        if (!len) {
            if (!jumped)
                *at = i + 1;
            return used > 0;
        }
        if ((len & 0xc0) == 0xc0) {
            if (i + 1 >= n)
                return false;
            if (!jumped)
                *at = i + 2;
            i      = (size_t)(len & 0x3f) << 8 | p[i + 1];
            jumped = true;
            hops++;
            continue;
        }
        if (len > 63 || i + 1 + len > n || used + len + 2 > cap)
            return false;
        if (used)
            out[used++] = '.';
        memcpy(out + used, p + i + 1, len);
        used += len;
        out[used] = 0;
        i += 1 + (size_t)len;
        if (!jumped)
            *at = i;
    }
    return false;
}

/**
 * Copy addresses of a name into out.
 * @param name (const char*)
 * @param family (int)
 * @param out (RtcAddr*)
 * @param max (int)
 * @return (int)
 */
static int known_copy(const char* name, int family, RtcAddr* out, int max) {
    int n = 0;
    pthread_mutex_lock(&g_mdns.lock);
    for (int i = 0; i < MDNS_NAMES && n < max; i++)
        if (g_mdns.all[i].refs && !strcasecmp(g_mdns.all[i].name, name) &&
            (!family || g_mdns.all[i].addr.family == family))
            out[n++] = g_mdns.all[i].addr;
    pthread_mutex_unlock(&g_mdns.lock);
    return n;
}

/**
 * Write one answer of mDNS.
 * @param b (Buf*)
 * @param k (const Known*)
 * @return (void)
 */
static void put_answer(Buf* b, const Known* k) {
    put_name(b, k->name);
    wr(b, k->addr.family == 6 ? 28 : 1, 2);
    wr(b, 0x8001, 2);
    wr(b, 120, 4);
    wr(b, k->addr.family == 6 ? 16 : 4, 2);
    buf_put(b, k->addr.ip, k->addr.family == 6 ? 16 : 4);
}

/**
 * Answer a question for a name of ours.
 * @param fd (int)
 * @param to (const struct sockaddr*)
 * @param tolen (socklen_t)
 * @param q (Str)
 * @param name (const char*)
 * @param type (int)
 * @return (void)
 */
static void mdns_reply(int fd, const struct sockaddr* to, socklen_t tolen, Str q, const char* name,
                       int type) {
    Buf b = {0};
    int n = 0;
    Known got[2];
    pthread_mutex_lock(&g_mdns.lock);
    for (int i = 0; i < MDNS_NAMES && n < 2; i++)
        if (g_mdns.all[i].refs && !strcasecmp(g_mdns.all[i].name, name) &&
            (type == 255 || (type == 1 && g_mdns.all[i].addr.family == 4) ||
             (type == 28 && g_mdns.all[i].addr.family == 6)))
            got[n++] = g_mdns.all[i];
    pthread_mutex_unlock(&g_mdns.lock);
    if (!n)
        return;
    wr(&b, q.n >= 2 ? (u8)q.p[0] << 8 | (u8)q.p[1] : 0, 2);
    wr(&b, 0x8400, 2);
    wr(&b, 0, 2);
    wr(&b, (u64)n, 2);
    wr(&b, 0, 4);
    for (int i = 0; i < n; i++)
        put_answer(&b, &got[i]);
    sendto(fd, b.p, b.n, 0, to, tolen);
    buf_free(&b);
}

/**
 * Take one packet of mDNS.
 * @param fd (int)
 * @return (void)
 */
static void mdns_take(int fd) {
    u8 buf[PACK_MAX];
    struct sockaddr_storage from;
    socklen_t flen  = sizeof from;
    const ssize_t n = recvfrom(fd, buf, sizeof buf, 0, (struct sockaddr*)&from, &flen);
    char name[80];
    size_t at = 12;
    if (n < 12)
        return;
    const int flags = buf[2] << 8 | buf[3], qd = buf[4] << 8 | buf[5];
    if (flags & 0x8000)
        return;
    for (int i = 0; i < qd && get_name(buf, (size_t)n, &at, name, sizeof name); i++) {
        if (at + 4 > (size_t)n)
            return;
        const int type = buf[at] << 8 | buf[at + 1];
        at += 4;
        if (str_ends(str_c(name), S(".local")))
            mdns_reply(fd, (struct sockaddr*)&from, flen, str_n((const char*)buf, (size_t)n), name,
                       type);
    }
}

/**
 * Answer questions until the stack is stopped.
 * @param ud (void*)
 * @return (void*)
 */
static void* mdns_run(void* ud) {
    UNUSED(ud);
    os_thread_name("mdns");
    while (g_mdns.run) {
        struct pollfd p[3] = {
            {g_mdns.wake[0], POLLIN, 0}, {g_mdns.fd4, POLLIN, 0}, {g_mdns.fd6, POLLIN, 0}};
        const int n = poll(p, g_mdns.fd6 >= 0 ? 3 : 2, 500);
        if (n > 0 && p[0].revents) {
            char junk[8];
            while (read(g_mdns.wake[0], junk, sizeof junk) > 0) {
            }
        }
        if (g_mdns.fd4 >= 0 && p[1].revents)
            mdns_take(g_mdns.fd4);
        if (g_mdns.fd6 >= 0 && p[2].revents)
            mdns_take(g_mdns.fd6);
    }
    return NULL;
}

/**
 * Start the sockets of mDNS once.
 * @return (void)
 */
static void mdns_start(void) {
    pthread_mutex_lock(&g_mdns.lock);
    if (g_mdns.started) {
        pthread_mutex_unlock(&g_mdns.lock);
        return;
    }
    g_mdns.started = true;
    g_mdns.fd4     = mdns_sock(AF_INET);
    g_mdns.fd6     = mdns_sock(AF_INET6);
    if (g_mdns.fd4 >= 0 && !mdns_bind(g_mdns.fd4, AF_INET)) {
        close(g_mdns.fd4);
        g_mdns.fd4 = -1;
    }
    if (g_mdns.fd6 >= 0 && !mdns_bind(g_mdns.fd6, AF_INET6)) {
        close(g_mdns.fd6);
        g_mdns.fd6 = -1;
    }
    if (pipe(g_mdns.wake))
        g_mdns.wake[0] = g_mdns.wake[1] = -1;
    else {
        fcntl(g_mdns.wake[0], F_SETFL, O_NONBLOCK);
        fcntl(g_mdns.wake[1], F_SETFL, O_NONBLOCK);
        fcntl(g_mdns.wake[0], F_SETFD, FD_CLOEXEC);
        fcntl(g_mdns.wake[1], F_SETFD, FD_CLOEXEC);
    }
    g_mdns.run = g_mdns.wake[0] >= 0;
    if (g_mdns.run && pthread_create(&g_mdns.thread, NULL, mdns_run, NULL))
        g_mdns.run = false;
    pthread_mutex_unlock(&g_mdns.lock);
}

/**
 * Remember a name, or count one more holder.
 * @param a (const RtcAddr*)
 * @param name (Str)
 * @return (bool)
 */
static bool known_add(const RtcAddr* a, Str name) {
    int empty = -1;
    if (name.n < 7 || name.n >= 80 || !str_ends(name, S(".local")))
        return false;
    pthread_mutex_lock(&g_mdns.lock);
    for (int i = 0; i < MDNS_NAMES; i++) {
        if (!g_mdns.all[i].refs && empty < 0)
            empty = i;
        if (g_mdns.all[i].refs && str_eq(str_c(g_mdns.all[i].name), name) &&
            g_mdns.all[i].addr.family == a->family) {
            g_mdns.all[i].refs++;
            pthread_mutex_unlock(&g_mdns.lock);
            return true;
        }
    }
    if (empty < 0) {
        pthread_mutex_unlock(&g_mdns.lock);
        return false;
    }
    snprintf(g_mdns.all[empty].name, sizeof g_mdns.all[empty].name, STR_FMT, STR_ARG(name));
    g_mdns.all[empty].addr = *a;
    g_mdns.all[empty].refs = 1;
    pthread_mutex_unlock(&g_mdns.lock);
    return true;
}

/**
 * Drop one holder of a name.
 * @param name (const char*)
 * @return (void)
 */
static void known_drop(const char* name) {
    pthread_mutex_lock(&g_mdns.lock);
    for (int i = 0; i < MDNS_NAMES; i++)
        if (g_mdns.all[i].refs && !strcmp(g_mdns.all[i].name, name) && !--g_mdns.all[i].refs)
            g_mdns.all[i] = (Known){0};
    pthread_mutex_unlock(&g_mdns.lock);
}

/**
 * Read answers of a lookup.
 * @param fd (int)
 * @param host (const char*)
 * @param family (int)
 * @param out (RtcAddr*)
 * @param max (int)
 * @param n (int*)
 * @return (void)
 */
static void look_take(int fd, const char* host, int family, RtcAddr* out, int max, int* n) {
    u8 buf[PACK_MAX];
    const ssize_t got = recv(fd, buf, sizeof buf, 0);
    char name[80];
    size_t at = 12;
    if (got < 12 || !(buf[2] & 0x80))
        return;
    const int qd = buf[4] << 8 | buf[5], an = buf[6] << 8 | buf[7];
    for (int i = 0; i < qd && get_name(buf, (size_t)got, &at, name, sizeof name); i++)
        at += 4;
    for (int i = 0; i < an && *n < max && get_name(buf, (size_t)got, &at, name, sizeof name); i++) {
        if (at + 10 > (size_t)got)
            return;
        const int type = buf[at] << 8 | buf[at + 1], len = buf[at + 8] << 8 | buf[at + 9];
        at += 10;
        if (at + (size_t)len > (size_t)got)
            return;
        if (!strcasecmp(name, host) &&
            ((type == 1 && len == 4 && family != 6) || (type == 28 && len == 16 && family != 4))) {
            RtcAddr a = {.family = type == 28 ? 6 : 4};
            memcpy(a.ip, buf + at, (size_t)len);
            bool twice = false;
            for (int k = 0; k < *n; k++)
                twice |= rtc_addr_same(&out[k], &a);
            if (!twice)
                out[(*n)++] = a;
        }
        at += (size_t)len;
    }
}

/**
 * Ask the network for a name of mDNS.
 * @param host (const char*)
 * @param family (int)
 * @param out (RtcAddr*)
 * @param max (int)
 * @return (int)
 */
static int look_net(const char* host, int family, RtcAddr* out, int max) {
    Buf q  = {0};
    int n  = 0;
    int fd = mdns_sock(AF_INET);
    wr(&q, 0, 2);
    wr(&q, 0, 2);
    wr(&q, 1, 2);
    wr(&q, 0, 6);
    put_name(&q, host);
    wr(&q, family == 6 ? 28 : family == 4 ? 1 : 255, 2);
    wr(&q, 1, 2);
    if (fd >= 0) {
        struct sockaddr_in to = {.sin_family      = AF_INET,
                                 .sin_port        = htons(MDNS_PORT),
                                 .sin_addr.s_addr = inet_addr("224.0.0.251")};
        sendto(fd, q.p, q.n, 0, (struct sockaddr*)&to, sizeof to);
        const f64 end = now_ms() + LOOK_MS;
        while (now_ms() < end && n < max) {
            struct pollfd p = {fd, POLLIN, 0};
            if (poll(&p, 1, 50) > 0)
                look_take(fd, host, family, out, max, &n);
            if (!n)
                n = known_copy(host, family, out, max);
            if (n)
                break;
        }
        close(fd);
    }
    buf_free(&q);
    return n;
}

/**
 * Give an address a name.
 * @param a (const RtcAddr*)
 * @param name (Str) ends in ".local"
 * @param done (void (*)(void* ud, Str name, bool ok))
 * @param ud (void*)
 * @return (RtcNames*) NULL when that is not possible
 */
RtcNames* names_new(const RtcAddr* a, Str name, void (*done)(void* ud, Str name, bool ok),
                    void* ud) {
    if (rtc_else)
        return rtc_else->name_new(a, name, done, ud);
    RtcNames* n;
    mdns_start();
    if (!known_add(a, name))
        return NULL;
    n = xcalloc(1, sizeof *n);
    snprintf(n->name, sizeof n->name, STR_FMT, STR_ARG(name));
    if (pipe(n->pipe)) {
        known_drop(n->name);
        free(n);
        return NULL;
    }
    fcntl(n->pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(n->pipe[1], F_SETFL, O_NONBLOCK);
    fcntl(n->pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(n->pipe[1], F_SETFD, FD_CLOEXEC);
    n->done = done;
    n->ud   = ud;
    if (write(n->pipe[1], "1", 1) < 0 && errno != EAGAIN) {
        names_free(n);
        return NULL;
    }
    return n;
}

/**
 * Return a descriptor to wait on.
 * @param n (const RtcNames*)
 * @return (int)
 */
int names_fd(const RtcNames* n) { return rtc_else ? rtc_else->name_fd(n) : n->pipe[0]; }

/**
 * Hear what the system has to say; the descriptor is readable.
 * @param n (RtcNames*)
 * @return (bool) false when the service has ended: the descriptor stays readable for ever
 */
bool names_run(RtcNames* n) {
    char junk[8];
    if (rtc_else)
        return rtc_else->name_run(n);
    while (read(n->pipe[0], junk, sizeof junk) > 0) {
    }
    if (n->done)
        n->done(n->ud, str_c(n->name), true);
    n->done = NULL;
    return true;
}

/**
 * Take the name back.
 * @param n (RtcNames*) NULL is allowed
 * @return (void)
 */
void names_free(RtcNames* n) {
    if (rtc_else) {
        rtc_else->name_free(n);
        return;
    }
    if (!n)
        return;
    known_drop(n->name);
    close(n->pipe[0]);
    close(n->pipe[1]);
    free(n);
}

/**
 * Look a name of mDNS up.
 * @param host (const char*)
 * @param family (int) 0: either
 * @param out (RtcAddr*) without ports
 * @param max (int)
 * @return (int) how many
 */
int names_lookup(const char* host, int family, RtcAddr* out, int max) {
    int n;
    if (!host || max < 1)
        return 0;
    mdns_start();
    n = known_copy(host, family, out, max);
    return n ? n : look_net(host, family, out, max);
}
