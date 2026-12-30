#include "net.h"
#include "os.h"
#include "relay.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

enum { ASK_MS = 20000 };

static const IpcMessage messages[] = {
    [RELAY_MSG_ASK] = IPC_MESSAGE(
        RelayAsk, IPC_CHILD, IPC_NUM(RelayAsk, what, RELAY_ASKS - 1), IPC_NUM(RelayAsk, family, 6),
        IPC_BLOB(RelayAsk, a, sizeof(RtcAddr)), IPC_BLOB(RelayAsk, b, sizeof(RtcAddr)),
        IPC_STR(RelayAsk, text, 255), IPC_BLOB(RelayAsk, chain, RELAY_CHAIN)),
    [RELAY_MSG_ANSWER] = IPC_MESSAGE(RelayAnswer, IPC_BROKER, IPC_NUM(RelayAnswer, ok, 1),
                                     IPC_BLOB(RelayAnswer, addrs, RELAY_ADDRS * sizeof(RtcAddr)),
                                     IPC_MEMORY(RelayAnswer, fd, 1))};

const IpcProtocol rtc_relay_protocol = {"sockets", messages, RELAY_MSG_COUNT};

const RtcElsewhere* rtc_else;

typedef struct Asking {
    pthread_mutex_t lock;
    IpcChannel* c;
} Asking;

static Asking g_way = {.lock = PTHREAD_MUTEX_INITIALIZER};
static IpcHandle (*g_open)(void);

/**
 * Ask the browser and wait.
 * @param q (const RelayAsk*)
 * @param out (RtcAddr*) or NULL
 * @param max (int)
 * @param fd (int*) gets the descriptor, or -1; may be NULL
 * @return (int) how many addresses came; -1: it is refused; -2: there was no answer
 */
static int ask(const RelayAsk* q, RtcAddr* out, int max, int* fd) {
    Asking own = {.lock = PTHREAD_MUTEX_INITIALIZER};
    Asking* w  = q->what == RELAY_LOOKUP || q->what == RELAY_TRUST ? &own : &g_way;
    IpcIncoming in;
    int n = -2;
    pthread_mutex_lock(&w->lock);
    if (!w->c) {
        const IpcHandle h = g_open();
        w->c              = h == IPC_NO_HANDLE ? NULL : ipc_open(h, IPC_CHILD, &rtc_relay_protocol);
    }
    if (w->c && ipc_send(w->c, RELAY_MSG_ASK, 0, q) && ipc_recv(w->c, &in, ASK_MS) == IPC_GOT) {
        const RelayAnswer* a = in.body;
        const IpcHandle h    = ipc_claim(w->c);
        n                    = a->ok ? (int)(a->addrs.n / sizeof *out) : -1;
        n                    = MIN(n, max);
        if (n > 0)
            memcpy(out, a->addrs.p, (size_t)n * sizeof *out);
        if (fd)
            *fd = a->ok && h != IPC_NO_HANDLE ? (int)h : -1;
        else if (h != IPC_NO_HANDLE)
            os_sock_close((int)h);
    } else if (w->c) {
        ipc_free(w->c);
        w->c = NULL;
    }
    pthread_mutex_unlock(&w->lock);
    ipc_free(own.c);
    pthread_mutex_destroy(&own.lock);
    return n;
}

/**
 * Return an address as bytes.
 * @param a (const RtcAddr*)
 * @return (Str)
 */
static Str bytes_of(const RtcAddr* a) { return str_n((const char*)a, sizeof *a); }

/**
 * RtcElsewhere.blocked.
 * @return (RtcShut)
 */
static RtcShut blocked(void) {
    const int got = ask(&(RelayAsk){.what = RELAY_OPEN}, NULL, 0, NULL);
    return got >= 0 ? RTC_SHUT_NOT : got == -1 ? RTC_SHUT_PROXY : RTC_SHUT_SILENT;
}

/**
 * RtcElsewhere.lookup.
 * @param host (const char*)
 * @param family (int)
 * @param out (RtcAddr*)
 * @param max (int)
 * @return (int)
 */
static int lookup(const char* host, int family, RtcAddr* out, int max) {
    const RelayAsk q = {.what = RELAY_LOOKUP, .family = (u32)family, .text = str_c(host)};
    return MAX(ask(&q, out, max, NULL), 0);
}

/**
 * RtcElsewhere.route.
 * @param to (const RtcAddr*)
 * @param own (RtcAddr*)
 * @return (bool)
 */
static bool route(const RtcAddr* to, RtcAddr* own) {
    return ask(&(RelayAsk){.what = RELAY_ROUTE, .a = bytes_of(to)}, own, 1, NULL) == 1;
}

/**
 * RtcElsewhere.udp_new.
 * @param own (RtcAddr*)
 * @return (int)
 */
static int udp_new(RtcAddr* own) {
    int fd           = -1;
    const RtcAddr at = *own;
    ask(&(RelayAsk){.what = RELAY_UDP, .a = bytes_of(&at)}, own, 1, &fd);
    return fd;
}

/**
 * RtcElsewhere.udp_send.
 * @param fd (int)
 * @param to (const RtcAddr*)
 * @param packet (Str)
 * @return (bool)
 */
static bool udp_send(int fd, const RtcAddr* to, Str packet) {
    RelayFrame head  = {.peer = *to};
    struct iovec v[] = {{&head, sizeof head}, {(char*)packet.p, packet.n}};
    return packet.n <= RELAY_PACKET &&
           sendmsg(fd, &(struct msghdr){.msg_iov = v, .msg_iovlen = 2}, 0) > 0;
}

/**
 * RtcElsewhere.udp_get.
 * @param fd (int)
 * @param b (char*)
 * @param cap (size_t)
 * @param from (RtcAddr*)
 * @param ago (f64*)
 * @return (ptrdiff_t)
 */
static ptrdiff_t udp_get(int fd, char* b, size_t cap, RtcAddr* from, f64* ago) {
    RelayFrame head;
    struct iovec v[]  = {{&head, sizeof head}, {b, cap}};
    const ssize_t got = recvmsg(fd, &(struct msghdr){.msg_iov = v, .msg_iovlen = 2}, 0);
    *ago              = 0;
    if (got < 0)
        return os_net_error() == EAGAIN || os_net_error() == EINTR ? RTC_NOTHING : RTC_BROKEN;
    if (got < (ssize_t)sizeof head)
        return got ? RTC_NOTHING : RTC_BROKEN;
    *from          = head.peer;
    const f64 late = wall_ms() - head.at;
    *ago           = late > 0 && late < 1000 ? late : 0;
    return got - (ssize_t)sizeof head;
}

/**
 * RtcElsewhere.tcp_new.
 * @param own (const RtcAddr*)
 * @param server (const RtcAddr*)
 * @return (int)
 */
static int tcp_new(const RtcAddr* own, const RtcAddr* server) {
    int fd = -1;
    ask(&(RelayAsk){.what = RELAY_TCP, .a = bytes_of(own), .b = bytes_of(server)}, NULL, 0, &fd);
    return fd;
}

/**
 * RtcElsewhere.tcp_send: the sandbox knows of write and not of send.
 * @param fd (int)
 * @param b (const char*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
static ptrdiff_t tcp_send(int fd, const char* b, size_t n) { return write(fd, b, n); }

/**
 * RtcElsewhere.tcp_get.
 * @param fd (int)
 * @param b (char*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
static ptrdiff_t tcp_get(int fd, char* b, size_t n) { return read(fd, b, n); }

/**
 * Ask whether the certificates of a relay lead to a root that is trusted; for net_trust_elsewhere.
 * @param chain (const Str*)
 * @param n (size_t)
 * @param host (const char*)
 * @return (bool)
 */
static bool trusts(const Str* chain, size_t n, const char* host) {
    Buf all = {0};
    for (size_t i = 0; i < n; i++) {
        const u32 bytes = (u32)chain[i].n;
        buf_put(&all, &bytes, sizeof bytes);
        buf_puts(&all, chain[i]);
    }
    const RelayAsk q = {.what = RELAY_TRUST, .text = str_c(host), .chain = buf_str(&all)};
    const bool yes   = all.n <= RELAY_CHAIN && ask(&q, NULL, 0, NULL) >= 0;
    buf_free(&all);
    return yes;
}

typedef struct Named {
    int fd;
    char name[80];
    void (*done)(void* ud, Str name, bool ok);
    void* ud;
} Named;

/**
 * RtcElsewhere.name_new.
 * @param a (const RtcAddr*)
 * @param name (Str)
 * @param done (void (*)(void* ud, Str name, bool ok))
 * @param ud (void*)
 * @return (RtcNames*)
 */
static RtcNames* name_new(const RtcAddr* a, Str name, void (*done)(void* ud, Str name, bool ok),
                          void* ud) {
    int fd = -1;
    ask(&(RelayAsk){.what = RELAY_NAME, .a = bytes_of(a), .text = name}, NULL, 0, &fd);
    if (fd < 0)
        return NULL;
    Named* n = xcalloc(1, sizeof *n);
    *n       = (Named){.fd = fd, .done = done, .ud = ud};
    snprintf(n->name, sizeof n->name, STR_FMT, STR_ARG(name));
    return (RtcNames*)(void*)n;
}

/**
 * RtcElsewhere.name_fd.
 * @param n (const RtcNames*)
 * @return (int)
 */
static int name_fd(const RtcNames* n) { return n ? ((const Named*)(const void*)n)->fd : -1; }

/**
 * RtcElsewhere.name_run.
 * @param names (RtcNames*)
 * @return (bool)
 */
static bool name_run(RtcNames* names) {
    Named* n    = (Named*)(void*)names;
    char ok     = 0;
    const int r = (int)read(n->fd, &ok, 1);
    if (r < 0 && os_net_error() == EAGAIN)
        return true;
    if (n->done)
        n->done(n->ud, str_c(n->name), r > 0 && ok);
    n->done = NULL;
    return r > 0;
}

/**
 * RtcElsewhere.name_free.
 * @param names (RtcNames*) NULL is allowed
 * @return (void)
 */
static void name_free(RtcNames* names) {
    Named* n = (Named*)(void*)names;
    if (n)
        os_sock_close(n->fd);
    free(n);
}

/**
 * Have the browser open the sockets of calls from now on.
 * @param open (IpcHandle (*)(void)) gets the other end of an rtc_relay, from any thread;
 * IPC_NO_HANDLE: the user has not allowed that
 * @return (void)
 */
void rtc_elsewhere(IpcHandle (*open)(void)) {
    static const RtcElsewhere there = {.blocked   = blocked,
                                       .lookup    = lookup,
                                       .route     = route,
                                       .udp_new   = udp_new,
                                       .udp_send  = udp_send,
                                       .udp_get   = udp_get,
                                       .tcp_new   = tcp_new,
                                       .tcp_send  = tcp_send,
                                       .tcp_get   = tcp_get,
                                       .name_new  = name_new,
                                       .name_fd   = name_fd,
                                       .name_run  = name_run,
                                       .name_free = name_free};
    g_open                          = open;
    rtc_else                        = &there;
    net_trust_elsewhere(trusts);
}
