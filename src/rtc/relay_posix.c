#include "relay.h"
#include "net.h"
#include "os.h"
#include "rtc.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/uio.h>

enum {
    RELAYS_MAX   = 64,
    SOCKETS_MAX  = 256,
    PEERS_MAX    = 256,
    STUN_COOKIE  = 0x2112A442,
    STUN_HEAD    = 20,
    STUN_ANSWER  = 0x0100,
    CONNECT_MS   = 15000,
    TLS_HELLO    = 0x16,
    STREAM_PIECE = 16 << 10
};

static atomic_int g_relays, g_sockets;

#define GATE_MS 1000.

typedef struct Door {
    IpcChannel* c;
    NetGate* gate;
} Door;

/**
 * Tell whether bytes begin as a message of STUN does.
 * @param s (Str)
 * @return (bool)
 */
static bool is_stun(Str s) {
    const u8* b = (const u8*)s.p;
    return s.n >= STUN_HEAD && !(b[0] & 0xC0) && !(b[3] & 3) &&
           ((u32)b[4] << 24 | (u32)b[5] << 16 | (u32)b[6] << 8 | b[7]) == STUN_COOKIE;
}

typedef struct Pipe {
    int net, page;
    int family;
    RtcAddr peers[PEERS_MAX];
    int npeers, next;
    bool opened;
    NetGate* gate;
    RtcAddr own, server;
    char name[80];
} Pipe;

/**
 * Tell whether somebody has answered.
 * @param p (const Pipe*)
 * @param a (const RtcAddr*)
 * @return (bool)
 */
static bool has_answered(const Pipe* p, const RtcAddr* a) {
    for (int i = 0; i < p->npeers; i++)
        if (rtc_addr_same(&p->peers[i], a))
            return true;
    return false;
}

/**
 * Note who has answered; the one noted first goes when there are too many.
 * @param p (Pipe*)
 * @param a (const RtcAddr*)
 * @return (void)
 */
static void note_answer(Pipe* p, const RtcAddr* a) {
    if (has_answered(p, a))
        return;
    p->peers[p->next] = *a;
    p->next           = (p->next + 1) % PEERS_MAX;
    p->npeers         = MAX(p->npeers, p->next ? p->next : PEERS_MAX);
}

/**
 * Free a pipe that has not begun.
 * @param p (Pipe*)
 * @return (void)
 */
static void pipe_drop(Pipe* p) {
    net_gate_drop(p->gate);
    free(p);
}

/**
 * Close a pipe.
 * @param p (Pipe*) freed
 * @return (void)
 */
static void pipe_free(Pipe* p) {
    if (p->net >= 0)
        os_sock_close(p->net);
    os_sock_close(p->page);
    pipe_drop(p);
    atomic_fetch_sub(&g_sockets, 1);
}

/**
 * Pass on the datagrams that a page sends.
 * @param p (Pipe*)
 * @return (bool) false: the page has closed it
 */
static bool datagrams_out(Pipe* p) {
    char b[RELAY_PACKET];
    RelayFrame head;
    struct iovec v[] = {{&head, sizeof head}, {b, sizeof b}};
    for (int i = 0; i < 64; i++) {
        const ssize_t got = readv(p->page, v, 2);
        if (got < 0)
            return os_net_error() == EAGAIN || os_net_error() == EINTR;
        if (got < (ssize_t)sizeof head)
            return false;
        const Str s = str_n(b, (size_t)got - sizeof head);
        if (head.peer.family == p->family && head.peer.port &&
            (is_stun(s) || has_answered(p, &head.peer)))
            rtc_udp_send(p->net, &head.peer, s);
    }
    return true;
}

/**
 * Pass on the datagrams that have come.
 * @param p (Pipe*)
 * @return (bool) false: nothing will come any more
 */
static bool datagrams_in(Pipe* p) {
    char b[RELAY_PACKET];
    RelayFrame head;
    for (int i = 0; i < 64; i++) {
        f64 ago;
        memset(&head, 0, sizeof head);
        const ptrdiff_t got = rtc_udp_get(p->net, b, sizeof b, &head.peer, &ago);
        if (got == RTC_BROKEN)
            return false;
        if (got < 0)
            return true;
        if (is_stun(str_n(b, (size_t)got)) && ((u8)b[0] << 8 & STUN_ANSWER))
            note_answer(p, &head.peer);
        head.at          = wall_ms() - ago;
        struct iovec v[] = {{&head, sizeof head}, {b, (size_t)got}};
        if (writev(p->page, v, 2) < 0 && os_net_error() != ENOBUFS && os_net_error() != EAGAIN)
            return false;
    }
    return true;
}

/**
 * Tell whether a pipe may stay open: calls do not go past a proxy that was set meanwhile.
 * @param p (const Pipe*)
 * @param look (f64*) when that is looked at again
 * @return (bool)
 */
static bool may_go_on(const Pipe* p, f64* look) {
    const f64 now = now_ms();
    if (now < *look)
        return true;
    *look = now + GATE_MS;
    return !net_gate_shut(p->gate);
}

/**
 * Thread: stand between a socket for datagrams and a page.
 * @param ud (void*) Pipe
 * @return (void*)
 */
static void* serve_udp(void* ud) {
    Pipe* p  = ud;
    f64 look = 0;
    for (bool ok = true; ok;) {
        RtcWait w[] = {{.fd = p->page}, {.fd = p->net}};
        rtc_wait(w, 2, GATE_MS);
        ok = may_go_on(p, &look) && (!w[0].ready || datagrams_out(p)) &&
             (!w[1].ready || datagrams_in(p));
    }
    pipe_free(p);
    return NULL;
}

/**
 * Tell whether what a page says first to a relay is what a relay is for.
 * @param s (Str)
 * @return (bool)
 */
static bool may_open(Str s) {
    return is_stun(s) || (s.n > 5 && s.p[0] == TLS_HELLO && s.p[1] == 3);
}

/**
 * Move bytes from one end to the other as far as that goes now.
 * @param p (Pipe*)
 * @param held (Buf*) what the other end had no room for
 * @param out (bool) from the page to the relay
 * @return (bool) false: one of them is over
 */
static bool move(Pipe* p, Buf* held, bool out) {
    const int from = out ? p->page : p->net, to = out ? p->net : p->page;
    char b[STREAM_PIECE];
    if (!held->n) {
        const ptrdiff_t n = os_recv(from, b, sizeof b);
        if (n <= 0)
            return n < 0 && os_net_error() == EAGAIN;
        buf_put(held, b, (size_t)n);
        if (out && !p->opened && !may_open(buf_str(held)))
            return false;
        p->opened |= out;
    }
    const ptrdiff_t sent = os_send(to, held->p, held->n);
    if (sent < 0)
        return os_net_error() == EAGAIN;
    memmove(held->p, held->p + sent, held->n - (size_t)sent);
    held->n -= (size_t)sent;
    return true;
}

/**
 * Thread: connect to a relay of the page and stand between the two.
 * @param ud (void*) Pipe
 * @return (void*)
 */
static void* serve_tcp(void* ud) {
    Pipe* p       = ud;
    const f64 end = now_ms() + CONNECT_MS;
    f64 look      = 0;
    Buf out = {0}, in = {0};
    int state = p->net < 0 ? -1 : 0;
    while (!state && now_ms() < end) {
        state = rtc_tcp_state(p->net);
        if (!state)
            rtc_wait(&(RtcWait){.fd = p->net, .write = true}, 1, 100);
    }
    for (bool ok = state > 0; ok;) {
        RtcWait w[] = {{.fd = out.n ? -1 : p->page, .write = in.n > 0},
                       {.fd = in.n ? -1 : p->net, .write = out.n > 0}};
        if (out.n)
            w[0] = (RtcWait){.fd = p->net, .write = true};
        else if (in.n)
            w[1] = (RtcWait){.fd = p->page, .write = true};
        rtc_wait(w, 2, GATE_MS);
        ok = may_go_on(p, &look);
        if (ok && (w[0].ready || w[1].ready))
            ok = move(p, &out, true) && move(p, &in, false);
    }
    buf_free(&out);
    buf_free(&in);
    pipe_free(p);
    return NULL;
}

/**
 * RtcNames: others can ask for a name now, or not.
 * @param ud (void*) Pipe
 * @param name (Str)
 * @param ok (bool)
 * @return (void)
 */
static void on_name(void* ud, Str name, bool ok) {
    const char said = ok;
    UNUSED(name);
    os_send(((Pipe*)ud)->page, &said, 1);
}

/**
 * Thread: keep a name of mDNS as long as the page has the other end.
 * @param ud (void*) Pipe
 * @return (void*)
 */
static void* serve_name(void* ud) {
    Pipe* p     = ud;
    RtcNames* n = names_new(&p->own, str_c(p->name), on_name, p);
    f64 look    = 0;
    for (bool ok = n != NULL; ok;) {
        RtcWait w[] = {{.fd = p->page}, {.fd = names_fd(n)}};
        rtc_wait(w, 2, GATE_MS);
        char b;
        ok = may_go_on(p, &look) && (!w[1].ready || names_run(n)) &&
             (!w[0].ready || (os_recv(p->page, &b, 1) < 0 && os_net_error() == EAGAIN));
    }
    names_free(n);
    pipe_free(p);
    return NULL;
}

/**
 * Begin with something that has a descriptor for the page.
 * @param p (Pipe*) freed when that fails
 * @param stream (bool)
 * @param run (void* (*)(void*)) the thread that serves it
 * @param out (IpcHandle*) gets the end of the page
 * @return (bool)
 */
static bool pipe_begin(Pipe* p, bool stream, void* (*run)(void*), IpcHandle* out) {
    pthread_t th;
    const int room = 1 << 20;
    int fds[2];
    if (atomic_fetch_add(&g_sockets, 1) >= SOCKETS_MAX ||
        socketpair(AF_UNIX, stream ? SOCK_STREAM : SOCK_DGRAM, 0, fds)) {
        atomic_fetch_sub(&g_sockets, 1);
        if (p->net >= 0)
            os_sock_close(p->net);
        pipe_drop(p);
        return false;
    }
    for (int i = 0; i < 2; i++) {
        fcntl(fds[i], F_SETFL, O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        setsockopt(fds[i], SOL_SOCKET, SO_RCVBUF, &room, sizeof room);
        setsockopt(fds[i], SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
#ifdef SO_NOSIGPIPE
        setsockopt(fds[i], SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
    }
    p->page = fds[0];
    if (pthread_create(&th, NULL, run, p)) {
        os_sock_close(fds[1]);
        pipe_free(p);
        return false;
    }
    pthread_detach(th);
    *out = fds[1];
    return true;
}

/**
 * Read an address of a renderer.
 * @param s (Str)
 * @param a (RtcAddr*)
 * @return (bool)
 */
static bool read_addr(Str s, RtcAddr* a) {
    if (s.n != sizeof *a)
        return false;
    memcpy(a, s.p, sizeof *a);
    return a->family == 4 || a->family == 6;
}

/**
 * Tell whether the certificates that a renderer got of a relay lead to a root that is trusted.
 * @param host (const char*)
 * @param all (Str)
 * @return (bool)
 */
static bool trusted(const char* host, Str all) {
    Str chain[10];
    size_t n = 0;
    while (all.n && n < ARRAY_LEN(chain)) {
        u32 bytes = 0;
        if (all.n < sizeof bytes)
            return false;
        memcpy(&bytes, all.p, sizeof bytes);
        all = str_sub(all, sizeof bytes, all.n);
        if (!bytes || bytes > all.n)
            return false;
        chain[n++] = str_sub(all, 0, bytes);
        all        = str_sub(all, bytes, all.n);
    }
    const bool yes = n && !all.n && *host && net_trusts(chain, n, host);
    LOGD("rtc", "a relay is %s: %s", yes ? "who it says" : "not trusted", host);
    return yes;
}

/**
 * Do what a renderer asks for.
 * @param gate (NetGate*)
 * @param q (const RelayAsk*)
 * @param found (RtcAddr*) RELAY_ADDRS of them
 * @param n (int*) how many it gives
 * @param h (IpcHandle*) a descriptor for it
 * @return (bool)
 */
static bool answer(NetGate* gate, const RelayAsk* q, RtcAddr* found, int* n, IpcHandle* h) {
    RtcAddr a = {0}, b = {0};
    char host[256];
    const bool addressed = read_addr(q->a, &a);
    snprintf(host, sizeof host, STR_FMT, STR_ARG(q->text));
    if (net_gate_shut(gate))
        return false;
    if (q->what == RELAY_OPEN)
        return true;
    if (q->what == RELAY_LOOKUP) {
        *n = rtc_lookup(host, (int)q->family, found, RELAY_ADDRS);
        return true;
    }
    if (q->what == RELAY_TRUST)
        return trusted(host, q->chain);
    if (!addressed)
        return false;
    if (q->what == RELAY_ROUTE) {
        *n = 1;
        return rtc_route(&a, &found[0]);
    }
    Pipe* p = xcalloc(1, sizeof *p);
    *p = (Pipe){.net = -1, .page = -1, .family = a.family, .own = a, .gate = net_gate_share(gate)};
    if (q->what == RELAY_NAME) {
        snprintf(p->name, sizeof p->name, "%s", host);
        const bool fits = str_ends(str_c(p->name), S(".local")) && strlen(host) < 60;
        if (!fits)
            pipe_drop(p);
        return fits && pipe_begin(p, true, serve_name, h);
    }
    if (q->what == RELAY_UDP) {
        found[0] = a;
        *n       = 1;
        p->net   = rtc_udp_new(&found[0]);
        if (p->net < 0)
            pipe_drop(p);
        return p->net >= 0 && pipe_begin(p, false, serve_udp, h);
    }
    if (!read_addr(q->b, &b)) {
        pipe_drop(p);
        return false;
    }
    p->server = b;
    p->net    = rtc_tcp_new(&a, &b);
    return pipe_begin(p, true, serve_tcp, h);
}

/**
 * Close the end of a renderer.
 * @param d (Door*) freed
 * @return (void)
 */
static void door_free(Door* d) {
    ipc_free(d->c);
    net_gate_drop(d->gate);
    free(d);
    atomic_fetch_sub(&g_relays, 1);
}

/**
 * Thread: answer a renderer until it is gone.
 * @param ud (void*) Door
 * @return (void*)
 */
static void* serve(void* ud) {
    Door* d       = ud;
    IpcChannel* c = d->c;
    IpcIncoming in;
    while (ipc_recv(c, &in, -1) == IPC_GOT) {
        RtcAddr found[RELAY_ADDRS];
        int n = 0;
        memset(found, 0, sizeof found);
        RelayAnswer a = {.fd = {.h = IPC_NO_HANDLE, .size = 1}};
        a.ok          = answer(d->gate, in.body, found, &n, &a.fd.h);
        a.addrs       = str_n((const char*)found, (size_t)(a.ok ? n : 0) * sizeof *found);
        const bool on = ipc_send(c, RELAY_MSG_ANSWER, 0, &a);
        if (a.fd.h != IPC_NO_HANDLE)
            os_sock_close((int)a.fd.h);
        if (!on)
            break;
    }
    door_free(d);
    return NULL;
}

/**
 * Open sockets for the calls of a renderer, in a thread, until that is gone.
 * @param out (IpcHandle*) gets what the renderer is to have, the caller's
 * @param gate (NetGate*) or NULL
 * @return (bool)
 */
bool rtc_relay(IpcHandle* out, NetGate* gate) {
    IpcHandle ends[2];
    pthread_t th;
    if (atomic_fetch_add(&g_relays, 1) >= RELAYS_MAX || !ipc_pair(ends)) {
        atomic_fetch_sub(&g_relays, 1);
        return false;
    }
    Door* d = xmalloc(sizeof *d);
    *d      = (Door){ipc_open(ends[0], IPC_BROKER, &rtc_relay_protocol), net_gate_share(gate)};
    if (pthread_create(&th, NULL, serve, d)) {
        door_free(d);
        os_sock_close((int)ends[1]);
        return false;
    }
    pthread_detach(th);
    *out = ends[1];
    return true;
}
