#include "quic.h"
#include <errno.h>
#include <openssl/err.h>
#include <stdio.h>

#define ATTEMPT_DELAY_MS 250.0
#define HOLD_MS 1000.0
#define H3_HEAD_START_MS 300.0
#define QUIC_TIMEOUT_MS 8000.0
#define ALT_OFF_MS 300e3

enum { MAX_ROUNDS = 5, SILENT_MOST = 3, KINDS_MOST = 4096 };

static void conn_new(Group* g, Net* n, bool quic);
static bool try_h3(Net* n, Group* g);

/**
 * Find or create the pool for an exchange, keyed by origin, credentials, WebSocket and partition.
 * @param n (Net*)
 * @param x (const Xfer*)
 * @return (Group*)
 */
static Group* group_get(Net* n, const Xfer* x) {
    bool tls = str_eq(x->scheme, S("https"));
    Buf k    = {0};
    buf_printf(&k, "%d%d%d%d%d", tls, x->ws, x->wt, x->cred, x->outside);
    if (x->proxy)
        buf_printf(&k, "p%u", x->proxy->number);
    buf_printf(&k, "|%d|" STR_FMT "|" STR_FMT, x->port, STR_ARG(x->host), STR_ARG(x->partition));
    for (size_t i = 0; i < x->pins.n; i++)
        buf_printf(&k, "%s%02x", i ? "" : "|", (u8)x->pins.p[i]);
    Group* g = map_get(&n->groups, buf_str(&k));
    if (!g) {
        Buf d = {0};
        if (x->proxy)
            buf_printf(&d, "proxy|" STR_FMT, STR_ARG(x->proxy->host));
        else
            buf_printf(&d, STR_FMT "|" STR_FMT, STR_ARG(x->partition), STR_ARG(x->host));
        g  = xcalloc(1, sizeof *g);
        *g = (Group){.key     = str_own(buf_str(&k)),
                     .host    = str_own(x->host),
                     .proxy   = x->proxy,
                     .dns_key = str_own(buf_str(&d)),
                     .pins    = str_own(x->pins),
                     .port    = x->port,
                     .tls     = tls,
                     .ws      = x->ws,
                     .wt      = x->wt,
                     .h3_port = x->wt ? x->port : 0,
                     .outside = x->outside};
        map_set(&n->groups, g->key, g);
        buf_free(&d);
    }
    buf_free(&k);
    return g;
}

/**
 * Free a group that has no queue and no connections; the caller takes it out of the map.
 * @param g (Group*)
 * @return (void)
 */
static void group_free(Group* g) {
    str_free(&g->key);
    str_free(&g->host);
    str_free(&g->dns_key);
    str_free(&g->pins);
    OSSL_ECHSTORE_free(g->ech);
    issuer_forget(g);
    free(g);
}

/**
 * Queue an exchange behind equal or higher priorities and reset its progress for a new attempt.
 * @param x (Xfer*)
 * @return (void)
 */
static void enqueue(Xfer* x) {
    Xfer** p = &x->g->q;
    while (*p &&
           ((*p)->priority > x->priority || ((*p)->priority == x->priority && (*p)->seq < x->seq)))
        p = &(*p)->next;
    x->next      = *p;
    *p           = x;
    x->active    = true;
    x->got_head  = false;
    x->body_off  = 0;
    x->received  = 0;
    x->sid       = 0;
    x->c         = NULL;
    x->net->pump = true;
}

/**
 * Decide what an exchange goes through.
 * @param n (Net*)
 * @param x (Xfer*)
 * @return (bool) false: that is not known yet
 */
static bool choose_proxy(Net* n, Xfer* x) {
    const bool tls = str_eq(x->scheme, S("https"));
    if (n->server || x->kept)
        return true;
    if (proxy_waits(n, tls, x->host, x->port))
        return false;
    x->proxy = proxy_for(n, tls, x->host, x->port);
    return x->proxy || !n->wire || !netwire_dns_waits(n);
}

/**
 * Keep an exchange until it is known what it goes through.
 * @param n (Net*)
 * @param x (Xfer*)
 * @return (void)
 */
static void wait_for_proxy(Net* n, Xfer* x) {
    Xfer** p = &n->waiting;
    while (*p)
        p = &(*p)->next;
    *p        = x;
    x->next   = NULL;
    x->proxy  = NULL;
    x->c      = NULL;
    x->wire   = NULL;
    x->active = x->waits = true;
}

/**
 * Queue a filled-in exchange; groups_pump gives it a connection at the end of the loop turn.
 * @param n (Net*)
 * @param x (Xfer*)
 * @return (void)
 */
void xfer_start(Net* n, Xfer* x) {
    x->net     = n;
    x->seq     = ++n->seq;
    x->retried = x->paused = x->reached = x->got_head = false;
    x->fresh                                          = x->unused;
    if (!choose_proxy(n, x)) {
        wait_for_proxy(n, x);
        return;
    }
    if (n->wire) {
        netwire_start(n, x, false);
        return;
    }
    x->g = group_get(n, x);
    enqueue(x);
}

/**
 * Open a connection for an exchange that is to come, unless its pool has one.
 * @param n (Net*)
 * @param x (Xfer*)
 * @return (void)
 */
void xfer_connect(Net* n, Xfer* x) {
    if (!choose_proxy(n, x))
        return;
    if (n->wire) {
        netwire_start(n, x, true);
        return;
    }
    Group* g = group_get(n, x);
    if (!g->nconns && n->nconns < MAX_CONNS)
        conn_new(g, n, alt_wanted(n, g));
}

/**
 * Queue an exchange for its one retry, on a connection that no other exchange has used.
 * @param x (Xfer*)
 * @return (void)
 */
void xfer_requeue(Xfer* x) {
    x->retried = x->fresh = true;
    enqueue(x);
}

/**
 * Detach an exchange and run its done callback; err is NULL on success. x may be gone after it.
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
void xfer_finish(Xfer* x, const char* err) {
    x->c      = NULL;
    x->active = false;
    if (!proxy_next(x, err))
        x->ops->done(x, err);
}

/**
 * Take an exchange off the queue or wire without callbacks; HTTP/1 loses its connection.
 * @param x (Xfer*)
 * @return (void)
 */
void xfer_cancel(Xfer* x) {
    if (!x->active)
        return;
    x->active = false;
    if (x->waits) {
        Xfer** p = &x->net->waiting;
        while (*p != x)
            p = &(*p)->next;
        *p       = x->next;
        x->waits = false;
        return;
    }
    if (x->wire) {
        netwire_cancel(x);
        return;
    }
    Conn* c = x->c;
    x->c    = NULL;
    if (!c) {
        for (Xfer** p = &x->g->q; *p; p = &(*p)->next)
            if (*p == x) {
                *p = x->next;
                break;
            }
    } else if (c->proto == P_H2)
        h2_cancel(c, x);
    else if (c->proto == P_H3)
        h3_cancel(c, x);
    else {
        c->x         = NULL;
        c->dead      = true;
        x->net->pump = true;
    }
}

/**
 * Stop or resume reading a response body; resuming handles buffered input at once.
 * @param x (Xfer*)
 * @param pause (bool)
 * @return (void)
 */
void xfer_pause(Xfer* x, bool pause) {
    if (x->paused == pause)
        return;
    x->paused = pause;
    if (x->wire)
        netwire_pause(x, pause);
    if (!x->active || !x->c)
        return;
    if (x->c->proto == P_H3)
        h3_resume(x->c, x);
    if (pause)
        return;
    if (x->c->proto == P_H2)
        h2_resume(x->c, x);
    conn_run(x->c);
}

/**
 * Cancel an exchange and free its headers; the Xfer itself belongs to the caller.
 * @param x (Xfer*)
 * @return (void)
 */
void xfer_free(Xfer* x) {
    xfer_cancel(x);
    headers_free(&x->h);
}

/**
 * Close one socket still connecting; the last attempt takes its place in the array.
 * @param c (Conn*)
 * @param i (int)
 * @return (void)
 */
static void attempt_drop(Conn* c, int i) {
    os_loop_remove(c->net->loop, c->att[i]);
    os_sock_close(c->att[i]);
    c->att[i]    = c->att[--c->natt];
    c->att_v6[i] = c->att_v6[c->natt];
}

/**
 * Map an errno from connect to an error string with its class; the string is static.
 * @param e (int)
 * @return (const char*)
 */
static const char* connect_error(int e) {
    switch (e) {
    case ECONNREFUSED:
        return "connect: connection refused";
    case EHOSTUNREACH:
    case ENETUNREACH:
    case EADDRNOTAVAIL:
    case ENETDOWN:
        return "connect: address unreachable";
    case ETIMEDOUT:
        return "timeout: could not connect";
    case ECONNRESET:
        return "connect: connection reset";
    default:
        return "connect: failed";
    }
}

/**
 * Tell whether a group has a connection with HTTP/3 that is ready.
 * @param n (const Net*)
 * @param g (const Group*)
 * @return (bool)
 */
static bool open_h3(const Net* n, const Group* g) {
    for (const Conn* c = n->conns; c; c = c->next)
        if (c->g == g && c->proto == P_H3 && !c->dead && !c->retired)
            return true;
    return false;
}

/**
 * Start attempts until one is in flight; fail the connection when no address is left.
 * @param c (Conn*)
 * @return (void)
 */
static void attempt_next(Conn* c) {
    if (!c->g->q && open_h3(c->net, c->g)) {
        c->dead = c->net->pump = true;
        return;
    }
    while (c->next_addr < c->naddrs && c->natt < MAX_ATTEMPTS) {
        const OsAddr* a = &c->addrs[c->next_addr++];
        int fd          = os_connect(a, &c->last_errno);
        if (fd < 0)
            continue;
        c->att_v6[c->natt] = a->v6;
        c->att[c->natt++]  = fd;
        os_loop_add(c->net->loop, fd, c);
        c->next_attempt = now_ms() + ATTEMPT_DELAY_MS;
        return;
    }
    c->next_attempt = INFINITY;
    if (!c->natt)
        conn_fail(c, c->g->proxy ? NET_PROXY_GONE : connect_error(c->last_errno));
}

/**
 * Tell where the server of a connection is.
 * @param c (const Conn*) or NULL
 * @return (u8) one of NEAR_, or 0
 */
u8 conn_near(const Conn* c) {
    if (c && c->g->proxy)
        return net_host_near(c->net, c->g->host);
    u8 reach = c && c->naddrs ? NEAR_ALL : 0;
    for (size_t i = 0; c && i < c->naddrs; i++)
        reach = MIN(reach, addr_near(&c->addrs[i]));
    return reach;
}

static char kind_v4, kind_v6;

/**
 * Put an address of the kind that worked last with this server first (RFC 8305, 4): what a site
 * gives a visitor, such as a passed check, often holds only for the address he came from.
 * @param c (Conn*)
 * @return (void)
 */
static void kind_first(Conn* c) {
    const void* kind = map_get(&c->net->kinds, c->g->dns_key);
    for (size_t i = 0; kind && i < c->naddrs; i++)
        if (c->addrs[i].v6 == (kind == &kind_v6)) {
            const OsAddr a = c->addrs[i];
            memmove(c->addrs + 1, c->addrs, i * sizeof a);
            c->addrs[0] = a;
            return;
        }
}

/**
 * Remember which kind of address leads to the server of a connection that has just opened.
 * @param c (Conn*)
 * @return (void)
 */
static void kind_worked(Conn* c) {
    Map* m = &c->net->kinds;
    if (m->n >= KINDS_MOST && !map_has(m, c->g->dns_key))
        map_free(m);
    map_set(m, c->g->dns_key, c->v6 ? &kind_v6 : &kind_v4);
}

/**
 * Take the addresses of a proxy.
 * @param c (Conn*)
 * @param a (const OsAddr*)
 * @param n (size_t)
 * @return (void)
 */
static void proxy_ready(Conn* c, const OsAddr* a, size_t n) {
    const u8 reach = net_host_near(c->net, c->g->host) & c->g->outside;
    if (reach || !n) {
        conn_fail(c, reach                 ? near_error(reach)
                     : c->g->proxy->host.n ? NET_PROXY_NAMELESS
                                           : NET_PROXY_UNKNOWN);
        return;
    }
    c->addrs  = memcpy(xreallocarray(NULL, n, sizeof *a), a, n * sizeof *a);
    c->naddrs = n;
    kind_first(c);
    attempt_next(c);
}

/**
 * Take the result of a name lookup and start connecting; no addresses fails with err.
 * @param c (Conn*)
 * @param a (const OsAddr*)
 * @param n (size_t)
 * @param err (const char*)
 * @return (void)
 */
void conn_dns_ready(Conn* c, const OsAddr* a, size_t n, const char* err) {
    if (c->dead || c->st != CS_DNS)
        return;
    c->st = CS_CONNECT;
    if (c->g->proxy) {
        proxy_ready(c, a, n);
        return;
    }
    if (!n) {
        conn_fail(c, err ? err : "dns: host not found");
        return;
    }
    c->addrs   = xreallocarray(NULL, n, sizeof *a);
    u8 nearest = 0;
    bool named = false;
    for (size_t i = 0; i < n; i++) {
        u8 reach = addr_near(&a[i]);
        if (reach & c->g->outside) {
            nearest = MAX(nearest, reach);
            named |= !addr_nowhere(&a[i]);
        } else
            c->addrs[c->naddrs++] = a[i];
    }
    if (!c->naddrs) {
        conn_fail(c, named ? near_error(nearest) : "blocked: the name leads nowhere");
        return;
    }
    kind_first(c);
    if (c->moved)
        c->deadline = MIN(c->deadline, now_ms() + ALT_TIMEOUT_MS);
    if (c->quic)
        quic_connect(c);
    else if (try_h3(c->net, c->g))
        c->next_attempt = c->g->tcp_at;
    else
        attempt_next(c);
}

/**
 * Return the port that a connection goes to.
 * @param c (const Conn*)
 * @return (int)
 */
int conn_port(const Conn* c) {
    const Group* g = c->g;
    return g->proxy ? g->proxy->port : c->quic ? g->h3_port : g->port;
}

/**
 * Open a connection for a group, beginning with the name lookup.
 * @param g (Group*)
 * @param n (Net*)
 * @param quic (bool) for HTTP/3; other attempts wait a moment for this one
 * @return (void)
 */
static void conn_new(Group* g, Net* n, bool quic) {
    Conn* c  = xcalloc(1, sizeof *c);
    f64 now  = now_ms();
    *c       = (Conn){.net          = n,
                      .g            = g,
                      .next         = n->conns,
                      .fd           = -1,
                      .tls          = g->tls,
                      .quic         = quic,
                      .deadline     = now + (quic ? QUIC_TIMEOUT_MS : CONNECT_TIMEOUT_MS),
                      .next_attempt = INFINITY,
                      .last_rx      = now};
    n->conns = c;
    n->nconns++;
    g->nconns++;
    g->nconnecting++;
    if (quic)
        g->tcp_at = g->wt ? 0 : now + (n->h3_silent < SILENT_MOST ? H3_HEAD_START_MS : 0);
    dns_wait(n, c, g->proxy ? g->proxy->host : g->host, conn_port(c));
    if (g->tls)
        conn_tls_prepare(n);
}

/**
 * Mark a connection usable and let the protocol chosen by ALPN take over.
 * @param c (Conn*)
 * @return (void)
 */
void conn_opened(Conn* c) {
    c->st = CS_OPEN;
    kind_worked(c);
    c->g->hold = c->g->rounds = 0;
    c->g->nconnecting--;
    c->idle_since = c->last_rx = now_ms();
    c->net->pump               = true;
    if (c->ssl && !c->quic) {
        const u8* p;
        unsigned len;
        SSL_get0_alpn_selected(c->ssl, &p, &len);
        bool h2    = len == 2 && memcmp(p, "h2", 2) == 0;
        c->g->alpn = h2 ? ALPN_H2 : ALPN_H1;
        if (h2) {
            c->proto = P_H2;
            h2_open(c);
        }
    }
}

/**
 * Go on with a connection that has reached the server, by itself or through a proxy.
 * @param c (Conn*)
 * @return (void)
 */
static void conn_reached(Conn* c) {
    const char* err;
    c->st = c->tls ? CS_TLS : c->st;
    if (!c->tls)
        conn_opened(c);
    else if (!conn_tls_setup(c, &err))
        conn_fail(c, err);
}

/**
 * Go on once a proxy is reached, and encrypted if it is to be.
 * @param c (Conn*)
 * @return (void)
 */
static void conn_at_proxy(Conn* c) {
    if (tunnel_wanted(c->g) || (c->g->proxy && proxy_login_waits(c)))
        tunnel_begin(c);
    else
        conn_reached(c);
}

/**
 * Handle an event of a socket; while connecting, the first socket to succeed wins and closes the
 * rest.
 * @param c (Conn*)
 * @param ev (const OsEvent*)
 * @return (void)
 */
void conn_event(Conn* c, const OsEvent* ev) {
    int fd = ev->s;
    if (c->dead)
        return;
    if (c->quic) {
        if (ev->readable)
            quic_event(c, fd);
        return;
    }
    if (c->st == CS_CONNECT) {
        int i = 0;
        while (i < c->natt && c->att[i] != fd)
            i++;
        if (i == c->natt)
            return;
        int e = os_connect_result(ev);
        if (e == EINPROGRESS)
            return;
        if (e) {
            c->last_errno = e;
            attempt_drop(c, i);
            attempt_next(c);
            return;
        }
        c->v6     = c->att_v6[i];
        c->att[i] = c->att[--c->natt];
        c->fd     = fd;
        while (c->natt)
            attempt_drop(c, 0);
        c->rd_ready = c->wr_ready = true;
        if (!c->g->proxy || c->g->proxy->kind != OS_PROXY_HTTPS)
            conn_at_proxy(c);
        else if (conn_proxy_tls_setup(c))
            c->st = CS_PROXY_TLS;
        else
            conn_fail(c, NET_PROXY_UNTRUSTED);
    } else {
        if (fd != c->fd)
            return;
        c->rd_ready |= ev->readable || c->ssl || c->outer;
        c->wr_ready |= ev->writable;
    }
    conn_run(c);
}

/**
 * Tell whether the consumer has paused, so that nothing more may be read.
 * @param c (const Conn*)
 * @return (bool)
 */
static bool blocked(const Conn* c) {
    return c->proto == P_WS ? ws_paused(c->ws) : c->proto == P_H1 && c->x && c->x->paused;
}

/**
 * Give buffered input to the protocol parser, then compact the buffer.
 * @param c (Conn*)
 * @return (void)
 */
static void process(Conn* c) {
    if (c->proto == P_H1)
        h1_input(c);
    if (!c->dead && c->proto == P_H2)
        h2_input(c);
    if (!c->dead && c->proto == P_WS)
        ws_input(c);
    if (c->in_off == c->in.n) {
        c->in_off = c->in.n = 0;
        if (c->in.cap > 8 * RBUF)
            buf_free(&c->in);
    } else if (c->in_off > RBUF) {
        memmove(c->in.p, c->in.p + c->in_off, c->in.n - c->in_off);
        c->in.n -= c->in_off;
        c->in_off = 0;
    }
}

/**
 * Tell whether a TLS call would really block.
 * @return (bool)
 */
bool ssl_really_blocked(void) {
    int e = os_net_error();
    return e == 0 || e == EAGAIN || e == EINTR;
}

/**
 * Read from the socket or TLS: >0 bytes, 0 end of stream, -1 would block, -2 error
 * @param c (Conn*)
 * @param p (char*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t conn_recv(Conn* c, char* p, size_t n) {
    SSL* tls = c->ssl ? c->ssl : c->outer;
    if (!tls) {
        ptrdiff_t r = os_recv(c->fd, p, n);
        return r >= 0 ? r : os_net_error() == EAGAIN ? -1 : -2;
    }
    ERR_clear_error();
    int r;
    do {
        os_net_error_clear();
        r = SSL_read(tls, p, (int)n);
    } while (r <= 0 && os_net_error() == EINTR);
    if (r > 0)
        return r;
    int e = SSL_get_error(tls, r);
    return e == SSL_ERROR_ZERO_RETURN                                                        ? 0
           : (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) && ssl_really_blocked() ? -1
                                                                                             : -2;
}

/**
 * Write to the socket or TLS session: bytes written, -1 when it would block, -2 on error.
 * @param c (Conn*)
 * @param p (const char*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t conn_send(Conn* c, const char* p, size_t n) {
    SSL* tls = c->ssl ? c->ssl : c->outer;
    if (!tls) {
        ptrdiff_t r = os_send(c->fd, p, n);
        if (r >= 0)
            return r;
        if (os_net_error() == EAGAIN) {
            c->wr_ready = false;
            return -1;
        }
        return -2;
    }
    ERR_clear_error();
    os_net_error_clear();
    int r = SSL_write(tls, p, (int)MIN(n, (size_t)1 << 20));
    if (r > 0)
        return r;
    int e = SSL_get_error(tls, r);
    if (!ssl_really_blocked())
        return -2;
    if (e == SSL_ERROR_WANT_WRITE) {
        c->wr_ready = false;
        return -1;
    }
    return e == SSL_ERROR_WANT_READ ? -1 : -2;
}

/**
 * Send buffered output, refilled from request bodies, until done or the socket is full.
 * @param c (Conn*)
 * @return (void)
 */
void conn_flush(Conn* c) {
    while (!c->dead && c->st == CS_OPEN && c->wr_ready) {
        if (c->out.n - c->out_off < RBUF / 2) {
            if (c->proto == P_H1)
                h1_fill(c);
            else if (c->proto == P_H2)
                h2_fill(c);
            if (c->dead)
                return;
        }
        if (c->out_off == c->out.n) {
            c->out_off = c->out.n = 0;
            if (c->out.cap > 8 * RBUF)
                buf_free(&c->out);
            break;
        }
        ptrdiff_t r = conn_send(c, c->out.p + c->out_off, c->out.n - c->out_off);
        if (r == -2) {
            if (c->proto == P_H1 && c->x) {
                c->out.n = c->out_off = 0;
                c->wr_ready           = false;
                c->req_sent = c->keep = false;
                c->rd_ready           = true;
            } else
                conn_fail(c, "http: connection lost while sending");
            return;
        }
        if (r < 0)
            break;
        c->out_off += (size_t)r;
        c->last_rx = now_ms();
        if (c->proto == P_WS)
            ws_flushed(c);
        if (c->out_off > 4 * RBUF && c->out_off < c->out.n) {
            memmove(c->out.p, c->out.p + c->out_off, c->out.n - c->out_off);
            c->out.n -= c->out_off;
            c->out_off = 0;
        }
    }
}

/**
 * End an HTTP/1 response at the close of the connection; other protocols fail.
 * @param c (Conn*)
 * @return (void)
 */
static void on_eof(Conn* c) {
    if (c->proto == P_H1)
        h1_eof(c);
    else
        conn_fail(c, "http: connection closed by the server");
}

/**
 * Go on with what comes before the first request: TLS to a proxy, the talk to it, then TLS.
 * @param c (Conn*)
 * @return (bool) the connection is open
 */
static bool open_way(Conn* c) {
    if (!c->dead && c->st == CS_PROXY_TLS) {
        const char* err;
        const int r = conn_proxy_tls_handshake(c, &err);
        if (r < 0)
            conn_fail(c, err);
        if (r <= 0)
            return false;
        c->rd_ready = c->wr_ready = true;
        conn_at_proxy(c);
    }
    if (!c->dead && c->st == CS_PROXY) {
        const char* err;
        const int r = tunnel_run(c, &err);
        if (c->login.redial) {
            c->dead = c->net->pump = true;
            c->g->nconnecting--;
            return false;
        }
        if (r < 0)
            conn_fail(c, err);
        if (r <= 0)
            return false;
        conn_reached(c);
    }
    if (!c->dead && c->st == CS_TLS) {
        char err[256];
        int r = conn_tls_handshake(c, err, sizeof err);
        if (r < 0 && c->again) {
            c->dead = c->net->pump = true;
            c->g->nconnecting--;
            return false;
        }
        if (r < 0)
            conn_fail(c, err);
        if (r <= 0)
            return false;
        conn_opened(c);
        c->rd_ready = c->wr_ready = true;
    }
    return !c->dead && c->st == CS_OPEN;
}

/**
 * Drive a connection as far as it goes now: TLS handshake, bounded reading, sending, EOF.
 * @param c (Conn*)
 * @return (void)
 */
void conn_run(Conn* c) {
    if (c->quic) {
        quic_run(c);
        return;
    }
    if (!open_way(c))
        return;
    if (c->in_off < c->in.n || (c->x && c->body != B_HEAD))
        process(c);
    size_t budget = 16 * RBUF;
    while (!c->dead && c->rd_ready && !blocked(c) && budget >= RBUF) {
        ptrdiff_t r = conn_recv(c, c->net->rbuf, RBUF);
        if (r == -1) {
            c->rd_ready = false;
            break;
        }
        if (r <= 0) {
            c->eof      = true;
            c->rd_ready = false;
            break;
        }
        budget -= (size_t)r;
        c->last_rx = now_ms();
        buf_put(&c->in, c->net->rbuf, (size_t)r);
        process(c);
    }
    if (!c->dead)
        conn_flush(c);
    if (!c->dead && c->eof && !blocked(c))
        on_eof(c);
}

/**
 * Return an HTTP/1 connection to the pool after a complete exchange.
 * @param c (Conn*)
 * @return (void)
 */
void conn_h1_idle(Conn* c) {
    c->x          = NULL;
    c->reused     = true;
    c->idle_since = now_ms();
    c->net->pump  = true;
}

/**
 * Tell whether another connection can still serve the queue of a group after one could not be
 * opened.
 * @param n (const Net*)
 * @param g (Group*)
 * @return (bool)
 */
static bool others_serve(const Net* n, Group* g) {
    bool connecting = false, busy = false;
    for (const Conn* o = n->conns; o; o = o->next)
        if (o->g == g && !o->dead) {
            connecting |= o->st != CS_OPEN;
            busy |= o->st == CS_OPEN && o->proto != P_WS && !o->retired;
        }
    f64 now = now_ms();
    if (now >= g->hold)
        g->rounds++;
    g->hold = now + HOLD_MS;
    return connecting || (busy && g->rounds < MAX_ROUNDS);
}

/**
 * Let TCP take over at once from a connection for HTTP/3 that did not come about.
 * @param n (Net*)
 * @param g (Group*)
 * @return (void)
 */
static void tcp_instead(Net* n, Group* g) {
    g->nconnecting--;
    g->tcp_at = 0;
    for (Conn* o = n->conns; o; o = o->next)
        if (o->g == g && !o->dead && o->st == CS_CONNECT && !o->natt)
            o->next_attempt = 0;
}

/**
 * Leave the endpoint that the HTTPS record names for the site's own addresses; what the endpoint
 * taught about the handshake does not count there.
 * @param g (Group*)
 * @return (void)
 */
static void endpoint_failed(Group* g) {
    if (now_ms() >= g->alt_off_until) {
        offer_forget(g);
        g->ech_retried = g->small_hello = false;
    }
    g->alt_off_until = now_ms() + ALT_OFF_MS;
}

/**
 * Fail the WebTransport session that waited for a connection which never carried one.
 * @param c (Conn*)
 * @param err (const char*)
 * @return (void)
 */
static void session_refused(Conn* c, const char* err) {
    Group* g = c->g;
    if (c->st != CS_OPEN)
        g->nconnecting--;
    Xfer* x = g->q;
    if (x) {
        g->q = x->next;
        xfer_finish(x, err);
    }
}

/**
 * Fail what a lost connection that is not one of HTTP/1.1 carries.
 * @param c (Conn*)
 * @param err (const char*)
 * @return (void)
 */
static void lost_shared(Conn* c, const char* err) {
    if (c->proto == P_H2)
        h2_close(c, err);
    else if (c->proto == P_H3)
        h3_close(c, err);
    else
        ws_conn_lost(c, err);
}

/**
 * Mark a connection dead and fail what it carries, or retry it when a reused one got no answer.
 * @param c (Conn*)
 * @param err (const char*)
 * @return (void)
 */
void conn_fail(Conn* c, const char* err) {
    if (c->dead)
        return;
    c->dead  = true;
    Net* n   = c->net;
    Group* g = c->g;
    n->pump  = true;
    LOGI("net", STR_FMT ": %s%s", STR_ARG(g->host), c->quic ? "HTTP/3: " : "", err);
    if (g->wt && !c->used) {
        session_refused(c, err);
        return;
    }
    if (c->quic && (c->st != CS_OPEN || quic_early(c) || h3_useless(c)))
        alt_failed(g, c->q != NULL);
    if (c->quic && c->st != CS_OPEN) {
        tcp_instead(n, g);
        return;
    }
    if (c->st != CS_OPEN) {
        g->nconnecting--;
        if (c->moved) {
            endpoint_failed(g);
            return;
        }
        if (others_serve(n, g))
            return;
        u64 last = n->seq;
        for (;;) {
            Xfer** p = &g->q;
            while (*p && (*p)->seq > last)
                p = &(*p)->next;
            Xfer* x = *p;
            if (!x)
                break;
            *p = x->next;
            xfer_finish(x, err);
        }
        g->ech_retried   = false;
        g->alt_off_until = 0;
        g->hold = g->rounds = 0;
        return;
    }
    if (c->proto != P_H1) {
        lost_shared(c, err);
        return;
    }
    Xfer* x = c->x;
    c->x    = NULL;
    if (!x)
        return;
    x->c = NULL;
    if (c->reused && !x->got_head && !x->retried && !x->no_retry && c->in_off == c->in.n)
        xfer_requeue(x);
    else
        xfer_finish(x, err);
}

/**
 * Close all sockets of a connection and free it; it must be out of the list already.
 * @param c (Conn*)
 * @return (void)
 */
static void conn_free(Conn* c) {
    if (c->st == CS_DNS)
        dns_forget(c->net, c);
    if (c->ssl) {
        if (c->st == CS_OPEN && !c->eof && !c->quic) {
            ERR_clear_error();
            SSL_shutdown(c->ssl);
        }
        if (c->quic)
            SSL_set_shutdown(c->ssl, SSL_SENT_SHUTDOWN | SSL_RECEIVED_SHUTDOWN);
        ERR_clear_error();
        SSL_free(c->ssl);
    }
    if (c->outer) {
        ERR_clear_error();
        SSL_free(c->outer);
    }
    h3_free(c->h3);
    quic_free(c->q, c->st == CS_OPEN && !c->eof);
    wt_free(c->wt);
    while (c->natt)
        attempt_drop(c, 0);
    if (c->fd >= 0) {
        os_loop_remove(c->net->loop, c->fd);
        os_sock_close(c->fd);
    }
    c->g->nconns--;
    c->net->nconns--;
    h2_free(c->h2);
    buf_free(&c->in);
    buf_free(&c->out);
    free(c->addrs);
    proxy_login_free(c);
    free(c);
}

/**
 * Free the connections marked dead during this loop turn and repair the connecting counts.
 * @param n (Net*)
 * @return (void)
 */
void conns_reap(Net* n) {
    for (Conn** p = &n->conns; *p;) {
        Conn* c = *p;
        if (!c->dead) {
            p = &c->next;
            continue;
        }
        *p = c->next;
        if (c->st != CS_OPEN && c->g->nconnecting > 0) {
            int k = 0;
            for (Conn* o = n->conns; o; o = o->next)
                k += o->g == c->g && o->st != CS_OPEN && !o->dead;
            c->g->nconnecting = k;
        }
        conn_free(c);
        n->pump = true;
    }
}

/**
 * Tell whether an HTTP connection is open and carries no exchange.
 * @param c (const Conn*)
 * @return (bool)
 */
static bool conn_idle(const Conn* c) {
    return !c->dead && c->st == CS_OPEN &&
           ((c->proto == P_H1 && !c->x) || (c->proto == P_H2 && h2_idle(c)) ||
            (c->proto == P_H3 && h3_idle(c)));
}

/**
 * Mark the longest idle connection dead to make room; false when none is idle.
 * @param n (Net*)
 * @param g (const Group*) only one of these, or NULL
 * @return (bool)
 */
static bool evict_idle(Net* n, const Group* g) {
    Conn* old = NULL;
    for (Conn* c = n->conns; c; c = c->next)
        if (conn_idle(c) && (!g || c->g == g) && (!old || c->idle_since < old->idle_since))
            old = c;
    if (old)
        old->dead = true;
    return old;
}

/**
 * Tell whether a connection can take an exchange now.
 * @param c (Conn*)
 * @param x (const Xfer*)
 * @param wait (bool*) set when it can later
 * @return (bool)
 */
static bool can_take(Conn* c, const Xfer* x, bool* wait) {
    bool elsewhere = x->fresh && !x->retried;
    if (x->wt)
        return c->proto == P_H3 && !c->used && h3_can_start(c, x);
    if (c->proto == P_H1)
        return !c->x && !(x->fresh && c->used);
    if ((c->proto != P_H2 && c->proto != P_H3) || (elsewhere && c->used))
        return false;
    bool h3 = c->proto == P_H3;
    if (!(h3 ? h3_draining(c) : h2_draining(c)))
        *wait = true;
    return h3 ? h3_can_start(c, x) : h2_can_start(c);
}

/**
 * Return the open connection of a group that can take x now, one with HTTP/3 before others and then
 * the latest used, or NULL.
 * @param n (Net*)
 * @param g (const Group*)
 * @param x (const Xfer*)
 * @param wait (bool*)
 * @return (Conn*)
 */
static Conn* pick_conn(Net* n, const Group* g, const Xfer* x, bool* wait) {
    Conn* best = NULL;
    for (Conn* c = n->conns; c; c = c->next) {
        if (c->g != g || c->dead || c->retired || c->st != CS_OPEN)
            continue;
        if (can_take(c, x, wait) && (!best || (c->quic && !best->quic) ||
                                     (c->quic == best->quic && c->idle_since > best->idle_since)))
            best = c;
    }
    return best;
}

/**
 * Take the first exchange of a group's queue and start it on a connection.
 * @param g (Group*)
 * @param c (Conn*)
 * @return (void)
 */
static void start_next(Group* g, Conn* c) {
    Xfer* x    = g->q;
    g->q       = x->next;
    x->next    = NULL;
    x->c       = c;
    c->last_rx = now_ms();
    c->used    = true;
    x->reached = true;
    x->proto   = (u8)c->proto;
    x->reach   = conn_near(c);
    if (c->proto == P_H2)
        h2_start(c, x);
    else if (c->proto == P_H3)
        h3_start(c, x);
    else {
        c->x = x;
        h1_send(c, x);
    }
    conn_run(c);
}

/**
 * Try HTTP/3 with a server that is said to speak it, beside whatever connections there are.
 * @param n (Net*)
 * @param g (Group*)
 * @return (bool) true when other new connections have to wait for how that goes
 */
static bool try_h3(Net* n, Group* g) {
    if (!alt_wanted(n, g))
        return false;
    bool any = false;
    for (const Conn* c = n->conns; c && !any; c = c->next)
        any = c->g == g && c->quic && !c->dead && !c->retired && !(c->h3 && h3_draining(c));
    if (!any && n->nconns < MAX_CONNS)
        conn_new(g, n, true);
    return now_ms() < g->tcp_at;
}

/**
 * Count the connections over TCP that a group is about to open.
 * @param n (const Net*)
 * @param g (const Group*)
 * @return (int)
 */
static int tcp_connecting(const Net* n, const Group* g) {
    int k = 0;
    for (const Conn* c = n->conns; c; c = c->next)
        k += c->g == g && !c->quic && !c->dead && c->st != CS_OPEN;
    return k;
}

/**
 * Give the next WebTransport session of a group a connection of its own.
 * @param n (Net*)
 * @param g (Group*)
 * @return (bool) true: it is off the queue
 */
static bool session_pump(Net* n, Group* g) {
    Xfer* x = g->q;
    if (g->proxy) {
        g->q = x->next;
        xfer_finish(x, "proxy: WebTransport cannot go through one");
        return true;
    }
    bool wait  = false;
    Conn* best = pick_conn(n, g, x, &wait);
    if (best) {
        start_next(g, best);
        return true;
    }
    int spare = 0, queued = 0;
    for (const Conn* c = n->conns; c; c = c->next)
        spare += c->g == g && !c->dead && !c->used && !c->retired;
    for (const Xfer* q = g->q; q; q = q->next)
        queued++;
    if (spare >= queued)
        return false;
    if (n->nconns >= MAX_CONNS)
        evict_idle(n, NULL);
    else
        conn_new(g, n, true);
    return false;
}

/**
 * Assign queued exchanges to usable connections and open new ones within the limits.
 * @param n (Net*)
 * @param g (Group*)
 * @return (void)
 */
static void group_pump(Net* n, Group* g) {
    while (g->q && !issuer_waits(g)) {
        if (g->wt) {
            if (session_pump(n, g))
                continue;
            return;
        }
        bool wait  = false;
        Conn* best = pick_conn(n, g, g->q, &wait);
        bool hold  = !(best && best->quic) && !g->q->ws && try_h3(n, g);
        if (best) {
            start_next(g, best);
            continue;
        }
        if (wait || hold)
            return;
        int queued = 0;
        for (Xfer* q = g->q; q; q = q->next)
            queued++;
        bool one = g->tls && !g->ws && g->alpn != ALPN_H1;
        if (g->nconns >= (g->ws ? 255 : CONNS_PER_GROUP) ||
            tcp_connecting(n, g) >= (one ? 1 : queued)) {
            if (g->q->fresh && g->nconns >= CONNS_PER_GROUP && !g->ws)
                n->pump |= evict_idle(n, g);
            return;
        }
        if (n->nconns >= MAX_CONNS) {
            evict_idle(n, NULL);
            return;
        }
        if (g->nconns && now_ms() < g->hold)
            return;
        conn_new(g, n, false);
    }
}

/**
 * Pump every group with a queue; past 1024 groups also forget those without connections.
 * @param n (Net*)
 * @return (void)
 */
void groups_pump(Net* n) {
    VEC(Group*) todo = {0};
    for (size_t i = 0; i < n->groups.cap; i++)
        if (n->groups.ents[i].used && ((Group*)n->groups.ents[i].val)->q)
            vec_push(&todo, n->groups.ents[i].val);
    for (size_t i = 0; i < todo.n; i++)
        group_pump(n, todo.p[i]);
    vec_free(&todo);
    if (n->groups.n > 1024) {
        for (size_t i = 0; i < n->groups.cap; i++)
            if (n->groups.ents[i].used) {
                Group* g = n->groups.ents[i].val;
                if (!g->q && !g->nconns)
                    vec_push(&todo, g);
            }
        for (size_t i = 0; i < todo.n; i++) {
            map_del(&n->groups, todo.p[i]->key);
            group_free(todo.p[i]);
        }
        vec_free(&todo);
    }
}

/**
 * Let a group open connections again when its time has come.
 * @param n (Net*)
 * @param g (Group*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
static void hold_timer(Net* n, Group* g, f64 now, f64* wake) {
    if (now < g->hold) {
        *wake = MIN(*wake, g->hold);
        return;
    }
    g->hold = 0;
    n->pump = true;
}

/**
 * Apply the time limits of a connection for HTTP/3 with an address, and let TCP try its luck when
 * the head start is over.
 * @param c (Conn*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
static void quic_limits(Conn* c, f64 now, f64* wake) {
    Group* g = c->g;
    if (g->q && g->tcp_at) {
        if (now >= g->tcp_at) {
            g->tcp_at    = 0;
            c->net->pump = true;
            c->net->h3_silent += c->q && !quic_heard(c);
        } else
            *wake = MIN(*wake, g->tcp_at);
    }
    if (!c->q)
        return;
    quic_timers(c, now, wake);
    if (!c->dead && c->retired && c->st == CS_OPEN && h3_idle(c))
        c->dead = true;
    if (c->dead)
        *wake = now;
}

/**
 * Apply the time limits of a connection over TCP that is not open yet.
 * @param c (Conn*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
static void opening_limits(Conn* c, f64 now, f64* wake) {
    if (now >= c->deadline) {
        conn_fail(c, c->g->proxy && c->st != CS_TLS ? NET_PROXY_SILENT
                     : c->st == CS_DNS              ? "timeout: name lookup"
                                                    : "timeout: could not connect");
        *wake = now;
        return;
    }
    if (c->st == CS_CONNECT && now >= c->next_attempt)
        attempt_next(c);
    *wake = MIN(*wake, MIN(c->deadline, c->next_attempt));
}

/**
 * Apply connect, attempt, idle and read timeouts, lowering *wake to the next deadline.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
void conns_timers(Net* n, f64 now, f64* wake) {
    for (Conn* c = n->conns; c; c = c->next) {
        if (c->dead) {
            *wake   = now;
            n->pump = true;
            continue;
        }
        if (c->g->q && c->g->hold > 0)
            hold_timer(n, c->g, now, wake);
        if (c->quic)
            quic_limits(c, now, wake);
        if (c->q)
            continue;
        if (c->st != CS_OPEN) {
            opening_limits(c, now, wake);
            continue;
        }
        if (c->rd_ready && !blocked(c)) {
            conn_run(c);
            if (c->dead || c->rd_ready) {
                *wake = now;
                continue;
            }
        }
        f64 until = INFINITY;
        if (c->proto == P_H2) {
            h2_timers(c, now, wake);
            if (h2_idle(c))
                until = c->retired ? now : c->idle_since + H2_IDLE_MS;
        } else if (c->proto == P_H1)
            until = !c->x          ? c->retired ? now : c->idle_since + KEEPALIVE_MS
                    : c->x->paused ? INFINITY
                                   : c->last_rx + IDLE_READ_TIMEOUT_MS;
        if (!c->dead && now >= until) {
            if (conn_idle(c))
                c->dead = true;
            else
                conn_fail(c, "timeout: no answer from the server");
        }
        if (c->dead)
            *wake = now;
        else
            *wake = MIN(*wake, until);
    }
}

/**
 * Break with the past: nothing that a server could know us by is used for a new request.
 * @param n (Net*)
 * @return (void)
 */
void conns_forget(Net* n) {
    if (n->wire)
        netwire_forget(n, S(""));
    conn_tls_forget(n, S(""));
    dns_expire(n);
    map_free(&n->kinds);
    for (size_t i = 0; i < n->groups.cap; i++)
        if (n->groups.ents[i].used) {
            Group* g = n->groups.ents[i].val;
            offer_forget(g);
            alt_forget(g);
            issuer_forget(g);
            g->small_hello = g->large_hello = false;
        }
    for (Conn* c = n->conns; c; c = c->next)
        if (c->proto != P_WS)
            c->retired = true;
}

/**
 * Tell whether a group of connections goes to a site, or is there for its pages.
 * @param key (Str) of the group, see group_get; or that of a session
 * @param site (Str) registrable domain, or a host without one
 * @return (bool)
 */
bool conns_of_site(Str key, Str site) {
    for (int i = 0; i < 2; i++)
        key = str_sub(key, (size_t)(str_find_ch(key, '|') + 1), key.n);
    const size_t bar = (size_t)MAX(str_find_ch(key, '|'), 0);
    const Str host = str_sub(key, 0, bar), around = str_sub(key, bar + 1, key.n);
    const Str own = psl_registrable_domain(host);
    return str_eq(own.n ? own : host, site) || (around.n && net_key_of_site(around, site));
}

/**
 * The same for one site, closing its sockets too: a server may have tied who the user is to an
 * open connection.
 * @param n (Net*)
 * @param site (Str) registrable domain, or a host without one
 * @return (void)
 */
void conns_forget_site(Net* n, Str site) {
    if (n->wire)
        netwire_forget(n, site);
    conn_tls_forget(n, site);
    map_free(&n->kinds);
    for (size_t i = 0; i < n->groups.cap; i++)
        if (n->groups.ents[i].used && conns_of_site(n->groups.ents[i].key, site)) {
            offer_forget(n->groups.ents[i].val);
            alt_forget(n->groups.ents[i].val);
        }
    for (Conn* c = n->conns; c; c = c->next) {
        if (!conns_of_site(c->g->key, site))
            continue;
        if (c->proto == P_WS || c->wt)
            conn_fail(c, "signed out of the site");
        else
            c->retired = true;
    }
}

/**
 * Close every connection and free all groups, without failing the exchanges.
 * @param n (Net*)
 * @return (void)
 */
void conns_free_all(Net* n) {
    for (size_t i = 0; i < n->groups.cap; i++)
        if (n->groups.ents[i].used)
            issuer_forget(n->groups.ents[i].val);
    for (Conn* c = n->conns; c; c = c->next)
        c->dead = true;
    conns_reap(n);
    for (size_t i = 0; i < n->groups.cap; i++)
        if (n->groups.ents[i].used)
            group_free(n->groups.ents[i].val);
    map_free(&n->groups);
    map_free(&n->kinds);
}
