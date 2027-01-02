#include "far.h"

enum { SOCKETS_MAX = 255, BACKLOG = 4 << 20, WAITING_MOST = 64 << 20, CLOSED_LOST = 1006 };

typedef struct Said {
    bool binary;
    Buf data;
} Said;

struct FarSocket {
    FarProcess* pr;
    u64 id;
    WsConn* c;
    VEC(Said) waiting;
    size_t bytes;
    bool over;
};

/**
 * Tell a renderer what has happened to a socket.
 * @param s (FarSocket*)
 * @param m (FmSocketNews) without its id
 * @return (void)
 */
static void news(FarSocket* s, FmSocketNews m) {
    m.id   = s->id;
    m.data = far_send_parts(sandbox_channel(s->pr->process), m.data);
    far_send_process(s->pr, FM_SOCKET_NEWS, 0, &m);
}

/**
 * Send on the messages that wait, while the channel has room.
 * @param s (FarSocket*)
 * @param all (bool) whether it has or not: the connection is over
 * @return (bool) true: some went
 */
static bool send_waiting(FarSocket* s, bool all) {
    size_t i = 0;
    for (; i < s->waiting.n && (all || ipc_unsent(sandbox_channel(s->pr->process)) < BACKLOG);
         i++) {
        Said* m = &s->waiting.p[i];
        s->bytes -= m->data.n;
        news(s, (FmSocketNews){
                    .what = NET_SOCKET_MESSAGE, .flag = m->binary, .data = buf_str(&m->data)});
        buf_free(&m->data);
    }
    if (i) {
        memmove(s->waiting.p, s->waiting.p + i, (s->waiting.n - i) * sizeof *s->waiting.p);
        s->waiting.n -= i;
    }
    return i > 0;
}

/**
 * WsCallbacks.open.
 * @param ud (void*)
 * @param protocol (Str)
 * @param extensions (Str)
 * @return (void)
 */
static void on_open(void* ud, Str protocol, Str extensions) {
    news(ud, (FmSocketNews){.what       = NET_SOCKET_OPENED,
                            .extensions = str_sub(extensions, 0, 4096),
                            .data       = protocol});
}

/**
 * WsCallbacks.closed.
 * @param ud (void*)
 * @param code (int)
 * @param reason (Str)
 * @param clean (bool)
 * @return (void)
 */
static void on_closed(void* ud, int code, Str reason, bool clean) {
    FarSocket* s = ud;
    if (s->over)
        return;
    s->over = true;
    send_waiting(s, true);
    news(s, (FmSocketNews){.what = NET_SOCKET_CLOSED,
                           .code = (u32)CLAMP(code, 0, 65535),
                           .flag = clean,
                           .data = reason});
}

/**
 * WsCallbacks.error.
 * @param ud (void*)
 * @return (void)
 */
static void on_error(void* ud) {
    if (!((FarSocket*)ud)->over)
        news(ud, (FmSocketNews){.what = NET_SOCKET_ERROR});
}

/**
 * WsCallbacks.message.
 * @param ud (void*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_message(void* ud, Str data, bool binary) {
    FarSocket* s = ud;
    if (s->over)
        return;
    Said m = {.binary = binary};
    buf_puts(&m.data, data);
    s->bytes += data.n;
    vec_push(&s->waiting, m);
    send_waiting(s, false);
    if (s->bytes > WAITING_MOST) {
        on_error(s);
        on_closed(s, CLOSED_LOST, S(""), false);
    }
}

/**
 * Free a socket; the connection says goodbye itself.
 * @param s (FarSocket*)
 * @return (void)
 */
static void socket_free(FarSocket* s) {
    ws_free(s->c);
    for (size_t i = 0; i < s->waiting.n; i++)
        buf_free(&s->waiting.p[i].data);
    vec_free(&s->waiting);
    free(s);
}

/**
 * Free all sockets of a renderer.
 * @param pr (FarProcess*)
 * @return (void)
 */
void far_sockets_free(FarProcess* pr) {
    for (size_t i = 0; i < pr->sockets.n; i++)
        socket_free(pr->sockets.p[i]);
    vec_free(&pr->sockets);
}

/**
 * Send on what waits for a renderer.
 * @param pr (FarProcess*)
 * @return (bool) true: some went
 */
bool far_sockets_flush(FarProcess* pr) {
    bool went = false;
    for (size_t i = 0; i < pr->sockets.n; i++)
        went |= send_waiting(pr->sockets.p[i], false);
    return went;
}

/**
 * Open a connection for a renderer.
 * @param pr (FarProcess*)
 * @param q (const FmSocket*)
 * @return (bool) false when only one that was taken over would ask for it
 */
static bool connect_to(FarProcess* pr, const FmSocket* q) {
    if (pr->sockets.n >= SOCKETS_MAX ||
        (!str_eq(q->origin, S("null")) && !far_speaks_for(pr, q->origin)) ||
        !far_has_tab(pr, q->top))
        return false;
    FarSocket* s = xcalloc(1, sizeof *s);
    *s           = (FarSocket){.pr = pr, .id = q->id};
    vec_push(&pr->sockets, s);
    const WsCallbacks cb = {
        .ud = s, .open = on_open, .message = on_message, .closed = on_closed, .error = on_error};
    const PageHost* h = pr->pages.n ? far_host(pr->pages.p[0]) : NULL;
    const Str dest    = q->transport ? S("webtransport") : S("websocket");
    if (h && h->block && h->block(h->ud, q->url, dest)) {
        on_error(s);
        on_closed(s, CLOSED_LOST, S(""), false);
        return true;
    }
    VEC(Str) protocols = {0};
    for (Str left = q->protocols; left.n;) {
        const ptrdiff_t end = str_find_ch(left, '\n');
        const size_t n      = end < 0 ? left.n : (size_t)end;
        vec_push(&protocols, str_sub(left, 0, n));
        left = str_sub(left, n + 1, left.n);
    }
    WsReach reach  = pr->pages.n ? page_reach(pr->pages.p[0]->p) : (WsReach){.outside = NEAR_ALL};
    reach.near_ask = 0;
    reach.barred   = q->barred || far_all_barred(pr);
    s->c = q->transport ? wt_connect_within(pr->b->net, q->url, protocols.p, (int)protocols.n,
                                            q->origin, q->top, &reach, &cb)
                        : ws_connect_within(pr->b->net, q->url, protocols.p, (int)protocols.n,
                                            q->origin, q->top, &reach, &cb);
    vec_free(&protocols);
    return true;
}

/**
 * Do what a renderer wants of a WebSocket.
 * @param pr (FarProcess*)
 * @param q (const FmSocket*)
 * @return (bool) false when only one that was taken over would want it
 */
bool far_socket(FarProcess* pr, const FmSocket* q) {
    size_t i = 0;
    while (i < pr->sockets.n && pr->sockets.p[i]->id != q->id)
        i++;
    if (q->what == NET_SOCKET_OPEN)
        return i == pr->sockets.n && connect_to(pr, q);
    if (i == pr->sockets.n)
        return true;
    FarSocket* s = pr->sockets.p[i];
    if (q->what == NET_SOCKET_FREE) {
        socket_free(s);
        vec_remove(&pr->sockets, i);
    } else if (s->c && q->what == NET_SOCKET_CLOSE) {
        ws_close(s->c, (int)q->code, q->data);
    } else if (s->c) {
        buf_puts(&pr->now, q->data);
        ws_send(s->c, buf_str(&pr->now), q->binary);
        news(s, (FmSocketNews){.what = NET_SOCKET_SENT, .n = pr->now.n});
    }
    return true;
}
