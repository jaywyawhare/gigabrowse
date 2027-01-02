#include "quic.h"
#include "ws.h"

enum {
    CAPSULE_CLOSE  = 0x2843,
    CAPSULE_DRAIN  = 0x78ae,
    CAPSULE_MOST   = 16 << 10,
    REASON_MOST    = 1024,
    OPENS_MOST     = 1024,
    CLOSE_WAIT_MS  = 10000,
    SIGNAL_UNI     = 0x54,
    SIGNAL_BIDI    = 0x41,
    ERROR_GONE     = 0x170d7b68,
    ERROR_EVERY    = 0x1e,
    ERROR_GREASE   = 0x1f,
    ERROR_RESERVED = 0x21
};

#define ERROR_FIRST 0x52e4a40fa8dbULL
#define ERROR_LAST 0x52e5ac983162ULL

typedef struct WtStream {
    QuicStream* s;
    u64 head, told;
} WtStream;

typedef struct Open {
    u64 token;
    bool uni;
} Open;

struct Wt {
    Conn* c;
    WsConn* w;
    u64 session;
    VEC(WtStream*) streams;
    VEC(Open) opens;
    VEC(Buf) early;
    Buf in;
};

/**
 * Write one message between a session and whoever holds it.
 * @param out (Buf*)
 * @param kind (WtKind)
 * @param id (u64) of a stream, a request or a close
 * @param n (u64) a count, a code or a flag
 * @param data (Str)
 * @return (void)
 */
void wt_put(Buf* out, WtKind kind, u64 id, u64 n, Str data) {
    buf_putc(out, (char)kind);
    put_varint(out, id);
    put_varint(out, n);
    buf_puts(out, data);
}

/**
 * Read a message that wt_put wrote.
 * @param in (Str)
 * @param m (WtMsg*) borrows from in
 * @return (bool)
 */
bool wt_get(Str in, WtMsg* m) {
    Str kind;
    if (!wire_take(&in, 1, &kind) || (u8)kind.p[0] >= WT_KINDS || !wire_varint(&in, &m->id) ||
        !wire_varint(&in, &m->n))
        return false;
    m->kind = (WtKind)kind.p[0];
    m->data = in;
    return true;
}

/**
 * Turn an error code of script into one of HTTP/3.
 * @param n (u64) cut to 32 bits
 * @return (u64)
 */
static u64 code_out(u64 n) {
    n = (u32)n;
    return ERROR_FIRST + n + n / ERROR_EVERY;
}

/**
 * Turn an error code of HTTP/3 into one of script.
 * @param h (u64)
 * @return (u64) WT_NO_CODE: it stands for none
 */
static u64 code_in(u64 h) {
    if (h < ERROR_FIRST || h > ERROR_LAST || (h - ERROR_RESERVED) % ERROR_GREASE == 0)
        return WT_NO_CODE;
    return h - ERROR_FIRST - (h - ERROR_FIRST) / ERROR_GREASE;
}

/**
 * Make the state of the session that a request on a connection asks for.
 * @param c (Conn*)
 * @param session (u64) the stream of that request
 * @return (Wt*)
 */
Wt* wt_new(Conn* c, u64 session) {
    Wt* t = xcalloc(1, sizeof *t);
    *t    = (Wt){.c = c, .session = session};
    return t;
}

/**
 * Free a session's state; the streams themselves stay with quic.c.
 * @param t (Wt*) NULL is allowed
 * @return (void)
 */
void wt_free(Wt* t) {
    if (!t)
        return;
    for (size_t i = 0; i < t->streams.n; i++)
        free(t->streams.p[i]);
    for (size_t i = 0; i < t->early.n; i++)
        buf_free(&t->early.p[i]);
    vec_free(&t->streams);
    vec_free(&t->opens);
    vec_free(&t->early);
    buf_free(&t->in);
    free(t);
}

/**
 * Tell the holder of a session something, or keep it until there is one.
 * @param t (Wt*)
 * @param kind (WtKind)
 * @param id (u64)
 * @param n (u64)
 * @param data (Str)
 * @return (void)
 */
static void emit(Wt* t, WtKind kind, u64 id, u64 n, Str data) {
    Buf b = {0};
    if (!t->w && kind == WT_DATAGRAM)
        return;
    wt_put(&b, kind, id, n, data);
    if (t->w)
        ws_give(t->w, b, kind == WT_DATAGRAM);
    else
        vec_push(&t->early, b);
}

/**
 * Listen to a stream of a session.
 * @param t (Wt*)
 * @param s (QuicStream*)
 * @param head (u64) bytes at its start that are not for script
 * @return (void)
 */
static void adopt(Wt* t, QuicStream* s, u64 head) {
    WtStream* st = xcalloc(1, sizeof *st);
    *st          = (WtStream){.s = s, .head = head};
    s->wt        = true;
    s->ud        = st;
    s->urgency   = 3;
    vec_push(&t->streams, st);
}

/**
 * Find a stream of a session.
 * @param t (const Wt*)
 * @param id (u64)
 * @return (QuicStream*) NULL: it is over, or never was
 */
static QuicStream* find(const Wt* t, u64 id) {
    for (size_t i = 0; i < t->streams.n; i++)
        if (t->streams.p[i]->s->id == id)
            return t->streams.p[i]->s;
    return NULL;
}

/**
 * Take a stream that the server has opened for a session.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param session (u64) the one the server names
 * @param rest (Str) what followed the name
 * @param end (bool) nothing follows that
 * @return (void)
 */
void wt_adopt(Conn* c, QuicStream* s, u64 session, Str rest, bool end) {
    Wt* t = c->wt;
    if (session != t->session) {
        quic_abort(c, 0x108, true, "http: a stream of a session that there is not");
        return;
    }
    adopt(t, s, 0);
    quic_hold(c, s, rest.n);
    emit(t, WT_INCOMING, s->id, (s->id & 2) != 0, S(""));
    wt_data(c, s, rest, end);
}

/**
 * Pass on what came on a stream of a session.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param data (Str)
 * @param end (bool)
 * @return (void)
 */
void wt_data(Conn* c, QuicStream* s, Str data, bool end) {
    if (!s->ud || s->stop) {
        quic_consumed(c, s, s->held);
        return;
    }
    if (data.n)
        emit(c->wt, WT_DATA, s->id, 0, data);
    if (end)
        emit(c->wt, WT_FIN, s->id, 0, S(""));
}

/**
 * The server gave up sending on a stream of a session.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param code (u64)
 * @return (void)
 */
void wt_reset(Conn* c, QuicStream* s, u64 code) {
    if (s->ud && !s->stop)
        emit(c->wt, WT_RESET, s->id, code_in(code), S(""));
    quic_consumed(c, s, s->held);
}

/**
 * The server wants no more on a stream of a session.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param code (u64)
 * @return (void)
 */
void wt_stopped(Conn* c, QuicStream* s, u64 code) {
    if (s->ud)
        emit(c->wt, WT_STOP, s->id, code_in(code), S(""));
}

/**
 * Take a datagram, which names its session by a quarter of the id.
 * @param c (Conn*)
 * @param data (Str)
 * @return (void)
 */
void wt_datagram(Conn* c, Str data) {
    u64 quarter;
    if (wire_varint(&data, &quarter) && quarter == c->wt->session / 4)
        emit(c->wt, WT_DATAGRAM, 0, 0, data);
}

/**
 * Open the streams that were asked for and that the server now allows.
 * @param t (Wt*)
 * @return (void)
 */
static void open_waiting(Wt* t) {
    while (t->opens.n) {
        Open o        = t->opens.p[0];
        QuicStream* s = quic_stream_new(t->c, o.uni);
        if (!s)
            break;
        put_varint(&s->out.b, o.uni ? SIGNAL_UNI : SIGNAL_BIDI);
        put_varint(&s->out.b, t->session);
        adopt(t, s, s->out.b.n);
        vec_remove(&t->opens, 0);
        emit(t, WT_OPENED, o.token, s->id, S(""));
    }
}

/**
 * Open streams, say how much has gone out, and let go of streams that are over on both sides.
 * @param c (Conn*)
 * @return (void)
 */
void wt_turn(Conn* c) {
    Wt* t = c->wt;
    if (!t->w || t->w->st != W_OPEN)
        return;
    open_waiting(t);
    for (size_t i = t->streams.n; i-- > 0;) {
        WtStream* st  = t->streams.p[i];
        QuicStream* s = st->s;
        u64 sent      = s->out.next > st->head ? s->out.next - st->head : 0;
        if (sent > st->told) {
            emit(t, WT_WRITTEN, s->id, sent - st->told, S(""));
            st->told = sent;
        }
        if (s->rx_done && !s->held && ((s->id & 3) == 3 || s->out.fin_acked)) {
            s->ud = NULL;
            free(st);
            vec_remove(&t->streams, i);
        }
    }
}

/**
 * Read the numbers of a WT_STATS message.
 * @param data (Str)
 * @param out (u64[WT_COUNTS]) WT_COUNTS of them
 * @return (bool)
 */
bool wt_counts(Str data, u64 out[WT_COUNTS]) {
    for (int i = 0; i < WT_COUNTS; i++)
        if (!wire_varint(&data, &out[i]))
            return false;
    return true;
}

/**
 * Say what the connection of a session has carried.
 * @param t (Wt*)
 * @param token (u64) of the question
 * @return (void)
 */
static void counts(Wt* t, u64 token) {
    const Quic* q            = t->c->q;
    const QuicCount* c       = &q->count;
    const u64 all[WT_COUNTS] = {c->sent_bytes,           c->sent_packets,
                                c->acked_bytes,          c->lost_bytes,
                                c->lost_packets,         c->got_bytes,
                                c->got_packets,          (u64)(q->srtt * 1000),
                                (u64)(q->rttvar * 1000), (u64)(q->min_rtt * 1000),
                                c->datagrams_lost,       c->datagrams_expired};
    Buf b                    = {0};
    for (int i = 0; i < WT_COUNTS; i++)
        put_varint(&b, all[i]);
    emit(t, WT_STATS, token, 0, buf_str(&b));
    buf_free(&b);
}

/**
 * Do what the holder of an open session wants done.
 * @param w (WsConn*)
 * @param msg (Str) written by wt_put
 * @return (void)
 */
void wt_command(WsConn* w, Str msg) {
    Conn* c = w->c;
    Wt* t   = c->wt;
    WtMsg m;
    if (!wt_get(msg, &m))
        return;
    QuicStream* s = find(t, m.id);
    bool writes   = s && (s->id & 3) != 3 && !s->out.fin && !s->reset;
    switch (m.kind) {
    case WT_OPEN:
        if (t->opens.n < OPENS_MOST)
            vec_push(&t->opens, (Open){m.id, m.n != 0});
        break;
    case WT_DATA:
        if (writes)
            buf_puts(&s->out.b, m.data);
        break;
    case WT_FIN:
        if (writes)
            s->out.fin = true;
        break;
    case WT_RESET:
        if (s)
            quic_reset(c, s, code_out(m.n));
        break;
    case WT_STOP:
        if (s) {
            quic_stop(c, s, code_out(m.n));
            quic_consumed(c, s, s->held);
        }
        break;
    case WT_READ:
        if (s)
            quic_consumed(c, s, m.n);
        break;
    case WT_DATAGRAM: {
        Buf d = {0};
        put_varint(&d, t->session / 4);
        buf_puts(&d, m.data);
        quic_datagram(c, buf_str(&d));
        buf_free(&d);
        break;
    }
    case WT_ORDER:
        if (s && m.data.n == sizeof s->group) {
            s->order = (i64)m.n;
            memcpy(&s->group, m.data.p, sizeof s->group);
        }
        break;
    case WT_STATS:
        counts(t, m.id);
        return;
    case WT_CLOSE:
        wt_close(w, (u32)m.id, m.data);
        return;
    default:
        break;
    }
    conn_run(c);
}

/**
 * Close a session: say why, end the stream of the request, and wait for the server to end it.
 * @param w (WsConn*) open
 * @param code (u32)
 * @param reason (Str)
 * @return (void)
 */
void wt_close(WsConn* w, u32 code, Str reason) {
    Wt* t    = w->c->wt;
    Buf b    = {0};
    reason.n = MIN(reason.n, (size_t)REASON_MOST);
    put_varint(&b, CAPSULE_CLOSE);
    put_varint(&b, 4 + reason.n);
    for (int i = 3; i >= 0; i--)
        buf_putc(&b, (char)(code >> (8 * i)));
    buf_puts(&b, reason);
    for (size_t i = 0; i < t->streams.n; i++) {
        quic_abandon(w->c, t->streams.p[i]->s, ERROR_GONE);
        free(t->streams.p[i]);
    }
    t->streams.n = 0;
    h3_send(w->c, w->held, buf_str(&b), true);
    buf_free(&b);
    w->st       = W_CLOSING;
    w->deadline = now_ms() + CLOSE_WAIT_MS;
    conn_run(w->c);
}

/**
 * Part a session that ends from its connection, after what is queued has gone out.
 * @param w (WsConn*) with a connection
 * @return (void)
 */
void wt_leave(WsConn* w) {
    w->c->wt->w = NULL;
    conn_run(w->c);
}

/**
 * Take one capsule of the stream of the request.
 * @param w (WsConn*)
 * @param type (u64)
 * @param body (Str)
 * @return (bool) false when the session is over
 */
static bool capsule(WsConn* w, u64 type, Str body) {
    Wt* t = w->c->wt;
    if (type == CAPSULE_DRAIN) {
        emit(t, WT_DRAIN, 0, 0, S(""));
        return true;
    }
    if (type != CAPSULE_CLOSE)
        return true;
    u32 code = 0;
    if (body.n < 4 || body.n > 4 + REASON_MOST || !utf8_valid(str_sub(body, 4, body.n))) {
        ws_end(w, 1006, false, true);
        return false;
    }
    for (int i = 0; i < 4; i++)
        code = code << 8 | (u8)body.p[i];
    if (w->st == W_OPEN) {
        emit(t, WT_CLOSE, code, 0, str_sub(body, 4, body.n));
        h3_send(w->c, w->held, S(""), true);
    }
    ws_end(w, 1000, true, false);
    return false;
}

/**
 * XferOps.data: capsules come on the stream of the request.
 * @param x (Xfer*)
 * @param d (Str)
 * @return (void)
 */
static void session_data(Xfer* x, Str d) {
    WsConn* w = x->owner;
    if (!w->c)
        return;
    Buf* in = &w->c->wt->in;
    buf_puts(in, d);
    Str p = buf_str(in);
    u64 type, n;
    Str body;
    for (Str rest = p; wire_varint(&rest, &type) && wire_varint(&rest, &n); rest = p) {
        if (n > CAPSULE_MOST) {
            ws_end(w, 1006, false, true);
            return;
        }
        if (!wire_take(&rest, n, &body))
            break;
        p = rest;
        if (!capsule(w, type, body))
            return;
    }
    memmove(in->p, p.p, p.n);
    in->n = p.n;
}

/**
 * XferOps.done: the server ended the stream of the request, or the connection is lost.
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void session_done(Xfer* x, const char* err) {
    if (err)
        LOGI("net", "webtransport: %s", err);
    ws_end(x->owner, err ? 1006 : 1000, !err, err != NULL);
}

/**
 * Take the request that the server has accepted: the session is open.
 * @param w (WsConn*)
 * @param x (Xfer*)
 * @return (void)
 */
void wt_take(WsConn* w, Xfer* x) {
    static const XferOps ops = {.data = session_data, .done = session_done};
    Conn* c                  = x->c;
    Wt* t                    = c->wt;
    x->ops                   = &ops;
    x->owner                 = w;
    w->held                  = x;
    w->c                     = c;
    w->st                    = W_OPEN;
    w->deadline              = INFINITY;
    t->w                     = w;
    emit(t, WT_READY, 0, quic_datagram_room(c) - MIN(quic_datagram_room(c), (size_t)8), S(""));
    for (size_t i = 0; i < t->early.n; i++)
        ws_give(w, t->early.p[i], false);
    t->early.n = 0;
}
