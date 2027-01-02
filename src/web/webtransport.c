#include "sock.h"
#include "fetch.h"
#include "streams.h"

enum {
    READ_WINDOW    = 64 << 10,
    WRITE_AHEAD    = 256 << 10,
    DATAGRAMS_MOST = 1000,
    INCOMING_MOST  = 1000,
    REASON_MOST    = 1024,
    PROTOCOL_MOST  = 512,
    PROTOCOLS_MOST = 100,
    OPTIONS_MOST   = 8 << 10,
    PINS_MOST      = 16
};

enum { T_CONNECTING, T_OPEN, T_OVER };

typedef struct Waiting {
    u64 until;
    JSValue promise;
} Waiting;

typedef struct Stream Stream;

typedef struct Transport {
    WebObj o;
    WebOp op;
    Sock* s;
    u8 state;
    u32 close_code, max_datagram;
    Buf close_reason;
    JSValue ready, closed, draining, datagrams, in_uni, in_bidi, answered;
    Buf offered, protocol;
    VEC(Stream*) streams;
    u64 tokens, dropped;
    u32 serial;
    u32 groups;
    VEC(Waiting) stats;
} Transport;

struct Stream {
    WebState s;
    Transport* t;
    JSValue tv, readable, writable, made;
    u64 id, token, given, told, written, sent;
    i64 order;
    JSValue group;
    bool opened, bidi, rx_over, tx_over;
    VEC(Waiting) writes;
};

typedef struct SendGroup {
    WebObj o;
    JSValue tv;
    u32 id;
} SendGroup;

typedef struct Datagrams {
    WebObj o;
    JSValue tv, readable, writable;
} Datagrams;

typedef struct Both {
    WebObj o;
    JSValue readable, writable;
} Both;

/**
 * Mark what a stream holds.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void stream_trace(JSTracer* t, void* p) {
    const Stream* s = p;
    js_trace(t, s->tv);
    js_trace(t, s->readable);
    js_trace(t, s->writable);
    js_trace(t, s->made);
    js_trace(t, s->group);
    for (size_t i = 0; i < s->writes.n; i++)
        js_trace(t, s->writes.p[i].promise);
}

/**
 * Free the list of writes of a stream.
 * @param p (void*)
 * @return (void)
 */
static void stream_done(void* p) { vec_free(&((Stream*)p)->writes); }

/**
 * Mark what a session holds.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void transport_trace(JSTracer* t, void* p) {
    const Transport* x = p;
    js_trace(t, x->ready);
    js_trace(t, x->closed);
    js_trace(t, x->draining);
    js_trace(t, x->datagrams);
    js_trace(t, x->in_uni);
    js_trace(t, x->in_bidi);
    js_trace(t, x->answered);
    for (size_t i = 0; i < x->stats.n; i++)
        js_trace(t, x->stats.p[i].promise);
    for (size_t i = 0; i < x->streams.n; i++)
        js_trace(t, x->streams.p[i]->s.self);
}

/**
 * Free the connection and the lists of a dead session.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void transport_done(JSRuntime* rt, void* p) {
    Transport* t = p;
    if (t->s)
        sock_free(t->s);
    buf_free(&t->close_reason);
    buf_free(&t->offered);
    buf_free(&t->protocol);
    vec_free(&t->stats);
    vec_free(&t->streams);
}

/**
 * Mark the two streams of a bidirectional one.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void both_trace(JSTracer* t, void* p) {
    js_trace(t, ((Both*)p)->readable);
    js_trace(t, ((Both*)p)->writable);
}

/**
 * Mark the two streams of the datagrams and their session.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void datagrams_trace(JSTracer* t, void* p) {
    const Datagrams* d = p;
    js_trace(t, d->tv);
    js_trace(t, d->readable);
    js_trace(t, d->writable);
}

/**
 * Mark the session of a WebTransportSendGroup.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void group_trace(JSTracer* t, void* p) { js_trace(t, ((SendGroup*)p)->tv); }

WEB_CLASS(WebTransportSendGroup, .trace = group_trace);
WEB_CLASS(WebTransportSendStream, .trace = web_ws_trace, .finalize = web_ws_free,
          .transfer = web_writable_transfer);
WEB_CLASS(WebTransportReceiveStream, .trace = web_rs_trace, .transfer = web_readable_transfer);
WEB_CLASS(WebTransport, .trace = transport_trace, .finalize = transport_done);
WEB_CLASS(WebTransportBidirectionalStream, .trace = both_trace);
WEB_CLASS(WebTransportDatagramDuplexStream, .trace = datagrams_trace);

#define TRANSPORT ((Transport*)w->self)

/**
 * Send a message to the session.
 * @param t (Transport*)
 * @param kind (WtKind)
 * @param id (u64)
 * @param n (u64)
 * @param data (Str)
 * @return (void)
 */
static void tell(Transport* t, WtKind kind, u64 id, u64 n, Str data) {
    Buf b = {0};
    if (!t->s || t->state != T_OPEN)
        return;
    wt_put(&b, kind, id, n, data);
    sock_send(t->s, buf_str(&b), true);
    buf_free(&b);
}

/**
 * Note that the page sends, for what watches for logins.
 * @param w (Web*)
 * @return (void)
 */
static void sends(Web* w) {
    if (w->page)
        page_login_sends(w->page, S(""), S(""));
}

/**
 * Return a new promise that nobody has to handle.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue quiet_promise(Web* w) {
    JSValue p = js_promise_new(w->cx);
    web_handled(w, p);
    return p;
}

/**
 * Put a chunk into a stream that still takes one.
 * @param w (Web*)
 * @param readable (JSValue)
 * @param chunk (JSValue)
 * @return (void)
 */
static void give(Web* w, JSValue readable, JSValue chunk) {
    if (rc_can_enqueue(rc_of(rs_of(readable)->ctl)) && !web_readable_enqueue(w, readable, chunk))
        web_take(w);
}

/**
 * End a stream that script reads, in peace or with an error.
 * @param w (Web*)
 * @param readable (JSValue)
 * @param error (JSValue) JS_UNDEFINED: in peace
 * @return (void)
 */
static void finish_readable(Web* w, JSValue readable, JSValue error) {
    if (!rc_can_enqueue(rc_of(rs_of(readable)->ctl)))
        return;
    if (js_is_undefined(error))
        web_readable_close(w, readable);
    else
        web_readable_error(w, readable, error);
}

/**
 * Stop taking writes on a stream, and fail those that wait.
 * @param w (Web*)
 * @param s (Stream*)
 * @param error (JSValue)
 * @return (void)
 */
static void fail_writable(Web* w, Stream* s, JSValue error) {
    if (s->tx_over)
        return;
    s->tx_over = true;
    for (size_t i = 0; i < s->writes.n; i++)
        js_reject(w->cx, s->writes.p[i].promise, error);
    s->writes.n = 0;
    wc_error_if_needed(w, ws_of(s->writable)->ctl, error);
}

/**
 * Let go of a stream that is over on both sides.
 * @param t (Transport*)
 * @param s (const Stream*) NULL is allowed
 * @return (void)
 */
static void settle_stream(Transport* t, const Stream* s) {
    for (size_t i = 0; s && s->rx_over && s->tx_over && !s->writes.n && i < t->streams.n; i++)
        if (t->streams.p[i] == s) {
            vec_remove(&t->streams, i);
            return;
        }
}

/**
 * ReadableStream pull: tell the session how much script has taken.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param ctl (JSValue)
 * @param u (JSValue)
 * @return (JSValue)
 */
static JSValue stream_pull(Web* w, JSValue sv, JSValue ctl, JSValue u) {
    Stream* s  = OP(sv);
    f64 queued = MAX(0, READ_WINDOW - rc_desired(rc_of(ctl), NULL));
    u64 taken  = s->given - MIN(s->given, (u64)queued);
    if (taken > s->told) {
        tell(s->t, WT_READ, s->id, taken - s->told, S(""));
        s->told = taken;
    }
    return JS_UNDEFINED;
}

/**
 * ReadableStream cancel: ask the server to stop.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param reason (JSValue)
 * @param u (JSValue)
 * @return (JSValue)
 */
static JSValue stream_cancel(Web* w, JSValue sv, JSValue reason, JSValue u) {
    Stream* s  = OP(sv);
    s->rx_over = true;
    tell(s->t, WT_STOP, s->id, web_transport_code(w, reason), S(""));
    settle_stream(s->t, s);
    return JS_UNDEFINED;
}

/**
 * WritableStream write: send the chunk; the promise waits while much is not yet out.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param chunk (JSValue)
 * @param ctl (JSValue)
 * @return (JSValue)
 */
static JSValue stream_write(Web* w, JSValue sv, JSValue chunk, JSValue ctl) {
    Stream* s = OP(sv);
    u8* p;
    size_t n;
    JSArrayType type;
    bool view;
    if (!js_buffer_bytes(chunk, &p, &n, &type, &view))
        return js_throw_error(w->cx, JS_TYPE_ERROR, "The chunk is not a BufferSource");
    if (s->tx_over || s->t->state != T_OPEN)
        return js_throw(w->cx, web_transport_error(w, true, WT_NO_CODE, S("The stream is over.")));
    if (n) {
        tell(s->t, WT_DATA, s->id, 0, str_n((char*)p, n));
        sends(w);
    }
    s->written += n;
    if (s->written <= s->sent + WRITE_AHEAD)
        return JS_UNDEFINED;
    JSValue done = js_promise_new(w->cx);
    vec_push(&s->writes, (Waiting){s->written - WRITE_AHEAD, done});
    return done;
}

/**
 * WritableStream close: end the sending side.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue stream_close(Web* w, JSValue sv, JSValue a, JSValue b) {
    Stream* s  = OP(sv);
    s->tx_over = true;
    tell(s->t, WT_FIN, s->id, 0, S(""));
    settle_stream(s->t, s);
    return JS_UNDEFINED;
}

/**
 * WritableStream abort: reset the sending side.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param reason (JSValue)
 * @param u (JSValue)
 * @return (JSValue)
 */
static JSValue stream_abort(Web* w, JSValue sv, JSValue reason, JSValue u) {
    Stream* s  = OP(sv);
    s->tx_over = true;
    tell(s->t, WT_RESET, s->id, web_transport_code(w, reason), S(""));
    settle_stream(s->t, s);
    return JS_UNDEFINED;
}

/**
 * Make the state of a stream of a session.
 * @param w (Web*)
 * @param t (Transport*)
 * @param bidi (bool)
 * @return (Stream*)
 */
static Stream* stream_new(Web* w, Transport* t, bool bidi) {
    Stream* s   = web_state_new(w, sizeof *s, stream_trace, stream_done);
    s->t        = t;
    s->tv       = SELF(t);
    s->bidi     = bidi;
    s->token    = ++t->tokens;
    s->readable = s->writable = s->made = s->group = JS_UNDEFINED;
    vec_push(&t->streams, s);
    return s;
}

/**
 * Make the streams that script sees of a stream.
 * @param w (Web*)
 * @param s (Stream*)
 * @param reads (bool)
 * @param writes (bool)
 * @return (JSValue) the one, or the WebTransportBidirectionalStream of both
 */
static JSValue stream_faces(Web* w, Stream* s, bool reads, bool writes) {
    JSValue sv = s->s.self;
    if (reads) {
        s->readable = web_readable_of(w, WI_WebTransportReceiveStream, stream_pull, stream_cancel,
                                      sv, READ_WINDOW, true);
    } else
        s->rx_over = true;
    if (writes) {
        s->writable = web_writable_of(w, WI_WebTransportSendStream, stream_write, stream_close,
                                      stream_abort, sv);
        ws_of(s->writable)->of = sv;
    } else
        s->tx_over = true;
    if (!reads)
        return s->writable;
    if (!writes)
        return s->readable;
    Both* b     = web_obj_new(w, WI_WebTransportBidirectionalStream, sizeof *b);
    b->readable = s->readable;
    b->writable = s->writable;
    return b->o.self;
}

/**
 * Find a stream of a session by the id that the connection gave it.
 * @param t (const Transport*)
 * @param id (u64)
 * @return (Stream*)
 */
static Stream* stream_of(const Transport* t, u64 id) {
    for (size_t i = t->streams.n; i-- > 0;)
        if (t->streams.p[i]->opened && t->streams.p[i]->id == id)
            return t->streams.p[i];
    return NULL;
}

/**
 * Tell developer tools what becomes of a session.
 * @param t (const Transport*)
 * @param what (WebSocketPhase) NEW, OPEN, FAILED or OVER
 * @param url (Str) of a new one
 * @return (void)
 */
static void report(const Transport* t, WebSocketPhase what, Str url) {
    Web* w                = t->op.w;
    const WebSocketNews n = {.id = t->serial, .what = what, .text = url, .session = true};
    if (web_watch && w->page && !w->worker)
        web_watch->socket(web_watch->ud, w, &n);
}

/**
 * The session is over: fail or end all that waits for it.
 * @param w (Web*)
 * @param t (Transport*)
 * @param clean (bool) one of the two closed it
 * @return (void)
 */
static void session_over(Web* w, Transport* t, bool clean) {
    if (t->state == T_OVER)
        return;
    bool was = t->state == T_OPEN;
    t->state = T_OVER;
    report(t, SOCKET_OVER, S(""));
    clean           = clean && was;
    const char* why = clean ? "The session is closed."
                      : was ? "Connection lost."
                            : "Opening failed.";
    JSValue error   = web_transport_error(w, true, WT_NO_CODE, str_c(why));
    Datagrams* d    = OP(t->datagrams);
    for (size_t i = 0; i < t->streams.n; i++) {
        Stream* s = t->streams.p[i];
        if (!s->opened && !js_is_undefined(s->made))
            js_reject(w->cx, s->made, error);
        if (!js_is_undefined(s->readable) && !s->rx_over)
            finish_readable(w, s->readable, error);
        if (!js_is_undefined(s->writable))
            fail_writable(w, s, error);
    }
    t->streams.n = 0;
    for (size_t i = 0; i < t->stats.n; i++)
        js_reject(w->cx, t->stats.p[i].promise, error);
    t->stats.n = 0;
    finish_readable(w, t->in_uni, clean ? JS_UNDEFINED : error);
    finish_readable(w, t->in_bidi, clean ? JS_UNDEFINED : error);
    finish_readable(w, d->readable, clean ? JS_UNDEFINED : error);
    wc_error_if_needed(w, ws_of(d->writable)->ctl, error);
    if (!was)
        js_reject(w->cx, t->ready, error);
    if (!clean) {
        js_reject(w->cx, t->closed, error);
        return;
    }
    JSValue info = js_object(w->cx);
    js_set(w->cx, info, S("closeCode"), js_number(t->close_code));
    js_set(w->cx, info, S("reason"),
           web_str(w, t->close_reason.n ? buf_str(&t->close_reason) : S("")));
    js_resolve(w->cx, t->closed, info);
}

/**
 * Ask the connection for the stream that a create call waits for.
 * @param t (Transport*)
 * @param s (const Stream*)
 * @return (void)
 */
static void ask_stream(Transport* t, const Stream* s) {
    tell(t, WT_OPEN, s->token, !s->bidi, S(""));
}

/**
 * Tell the network in which order a stream is to be sent.
 * @param s (const Stream*) opened
 * @return (void)
 */
static void tell_order(const Stream* s) {
    const SendGroup* g = web_unwrap(s->group, WI_WebTransportSendGroup);
    const u32 group    = g ? g->id : 0;
    tell(s->t, WT_ORDER, s->id, (u64)s->order, str_n((const char*)&group, sizeof group));
}

/**
 * Take the send group of an option or attribute, which has to be one of the same session.
 * @param w (WCall*)
 * @param s (Stream*)
 * @param v (JSValue) null or a WebTransportSendGroup
 * @return (bool) false: threw
 */
static bool join_group(WCall* w, Stream* s, JSValue v) {
    const SendGroup* g = web_unwrap(v, WI_WebTransportSendGroup);
    if (g && web_unwrap(g->tv, WI_WebTransport) != s->t) {
        web_fail(w, "InvalidStateError", "The send group is of another session.");
        return false;
    }
    s->group = g ? v : JS_UNDEFINED;
    return true;
}

/**
 * The connection has opened a stream that was asked for.
 * @param w (Web*)
 * @param t (Transport*)
 * @param token (u64)
 * @param id (u64)
 * @return (void)
 */
static void stream_opened(Web* w, Transport* t, u64 token, u64 id) {
    for (size_t i = 0; i < t->streams.n; i++) {
        Stream* s = t->streams.p[i];
        if (s->opened || s->token != token || js_is_undefined(s->made))
            continue;
        s->opened = true;
        s->id     = id;
        if (s->order || !js_is_undefined(s->group))
            tell_order(s);
        js_resolve(w->cx, s->made, stream_faces(w, s, s->bidi, true));
        return;
    }
}

/**
 * Take a stream that the server has opened.
 * @param w (Web*)
 * @param t (Transport*)
 * @param id (u64)
 * @param uni (bool)
 * @return (void)
 */
static void stream_came(Web* w, Transport* t, u64 id, bool uni) {
    JSValue in = uni ? t->in_uni : t->in_bidi;
    if (web_readable_desired(in) < -INCOMING_MOST || !rc_can_enqueue(rc_of(rs_of(in)->ctl))) {
        tell(t, WT_STOP, id, 0, S(""));
        if (!uni)
            tell(t, WT_RESET, id, 0, S(""));
        return;
    }
    Stream* s = stream_new(w, t, !uni);
    s->opened = true;
    s->id     = id;
    give(w, in, stream_faces(w, s, true, !uni));
}

/**
 * Take a datagram; the oldest goes when script is far behind.
 * @param w (Web*)
 * @param t (Transport*)
 * @param data (Str)
 * @return (void)
 */
static void datagram_came(Web* w, Transport* t, Str data) {
    Datagrams* d = OP(t->datagrams);
    Queue* q     = &rc_of(rs_of(d->readable)->ctl)->q;
    if (queue_n(q) >= DATAGRAMS_MOST) {
        queue_take(q);
        t->dropped++;
    }
    give(w, d->readable, web_u8(w, data));
}

/**
 * Give the promises of getStats() that wait what the network has counted.
 * @param w (Web*)
 * @param t (Transport*)
 * @param token (u64) of the question
 * @param data (Str) WT_COUNTS varints
 * @return (void)
 */
static void stats_came(Web* w, Transport* t, u64 token, Str data) {
    static const char* const names[] = {
        "bytesSent",     "packetsSent",     "bytesAcknowledged", "bytesLost",    "packetsLost",
        "bytesReceived", "packetsReceived", "smoothedRtt",       "rttVariation", "minRtt"};
    u64 n[WT_COUNTS] = {0};
    if (!wt_counts(data, n))
        return;
    size_t at = 0;
    while (at < t->stats.n && t->stats.p[at].until != token)
        at++;
    if (at == t->stats.n)
        return;
    JSValue o = js_object(w->cx), datagrams = js_object(w->cx);
    for (int i = 0; i < (int)ARRAY_LEN(names); i++)
        js_set(w->cx, o, str_c(names[i]), js_number(i >= WT_RTT_US ? (f64)n[i] / 1000 : (f64)n[i]));
    js_set(w->cx, datagrams, S("droppedIncoming"), js_number((f64)t->dropped));
    js_set(w->cx, datagrams, S("expiredIncoming"), js_number(0));
    js_set(w->cx, datagrams, S("expiredOutgoing"), js_number((f64)n[WT_DATAGRAMS_EXPIRED]));
    js_set(w->cx, datagrams, S("lostOutgoing"), js_number((f64)n[WT_DATAGRAMS_LOST]));
    js_set(w->cx, o, S("datagrams"), datagrams);
    js_set(w->cx, o, S("estimatedSendRate"), JS_NULL);
    js_set(w->cx, o, S("atSendCapacity"), JS_FALSE);
    js_resolve(w->cx, t->stats.p[at].promise, o);
    vec_remove(&t->stats, at);
}

/**
 * The session is there: ask for the streams and numbers that were waited for.
 * @param w (Web*)
 * @param t (Transport*)
 * @param room (u32) the largest datagram
 * @return (void)
 */
static void session_ready(Web* w, Transport* t, u32 room) {
    t->state        = T_OPEN;
    t->max_datagram = room;
    report(t, SOCKET_OPEN, S(""));
    js_resolve(w->cx, t->ready, JS_UNDEFINED);
    for (size_t i = 0; i < t->streams.n; i++)
        ask_stream(t, t->streams.p[i]);
    for (size_t i = 0; i < t->stats.n; i++)
        tell(t, WT_STATS, t->stats.p[i].until, 0, S(""));
}

/**
 * Do what one message of the session says.
 * @param w (Web*)
 * @param t (Transport*)
 * @param m (const WtMsg*)
 * @return (void)
 */
static void heard(Web* w, Transport* t, const WtMsg* m) {
    Stream* s = m->kind >= WT_DATA && m->kind <= WT_WRITTEN ? stream_of(t, m->id) : NULL;
    switch (m->kind) {
    case WT_READY:
        session_ready(w, t, (u32)m->n);
        break;
    case WT_STATS:
        stats_came(w, t, m->id, m->data);
        break;
    case WT_OPENED:
        stream_opened(w, t, m->id, m->n);
        break;
    case WT_INCOMING:
        stream_came(w, t, m->id, m->n != 0);
        break;
    case WT_DATA:
        if (s && !s->rx_over) {
            s->given += m->data.n;
            give(w, s->readable, web_u8(w, m->data));
        }
        break;
    case WT_FIN:
    case WT_RESET:
        if (s && !s->rx_over) {
            s->rx_over = true;
            finish_readable(w, s->readable,
                            m->kind == WT_FIN
                                ? JS_UNDEFINED
                                : web_transport_error(w, false, m->n, S("The stream was reset.")));
        }
        break;
    case WT_STOP:
        if (s)
            fail_writable(w, s,
                          web_transport_error(w, false, m->n, S("The server stopped reading.")));
        break;
    case WT_WRITTEN:
        if (!s)
            break;
        s->sent += m->n;
        while (s->writes.n && s->writes.p[0].until <= s->sent) {
            js_resolve(w->cx, s->writes.p[0].promise, JS_UNDEFINED);
            vec_remove(&s->writes, 0);
        }
        break;
    case WT_DATAGRAM:
        datagram_came(w, t, m->data);
        break;
    case WT_CLOSE:
        t->close_code     = (u32)m->id;
        t->close_reason.n = 0;
        buf_puts(&t->close_reason, m->data);
        break;
    case WT_DRAIN:
        js_resolve(w->cx, t->draining, JS_UNDEFINED);
        break;
    default:
        break;
    }
    settle_stream(t, s);
}

/**
 * Take the protocol that the server chose, if it is one that was offered.
 * @param t (Transport*)
 * @param value (Str) a string of RFC 8941
 * @return (void)
 */
static void take_protocol(Transport* t, Str value) {
    Buf name = {0};
    value    = str_trim(value);
    if (value.n < 2 || value.p[0] != '"')
        return;
    for (size_t i = 1; i < value.n && value.p[i] != '"'; i++) {
        i += value.p[i] == '\\' && i + 1 < value.n;
        buf_putc(&name, value.p[i]);
    }
    for (Str left = buf_str(&t->offered); left.n;) {
        const ptrdiff_t end = str_find_ch(left, '\n');
        if (end < 0)
            break;
        if (str_eq(str_sub(left, 0, (size_t)end), buf_str(&name))) {
            t->protocol.n = 0;
            buf_puts(&t->protocol, buf_str(&name));
        }
        left = str_sub(left, (size_t)end + 1, left.n);
    }
    buf_free(&name);
}

/**
 * WsCallbacks.open: the headers that the server answered with, a line each.
 * @param ud (void*) Transport
 * @param lines (Str)
 * @param extensions (Str)
 * @return (void)
 */
static void on_open(void* ud, Str lines, Str extensions) {
    Transport* t = ud;
    Web* w       = t->op.w;
    UNUSED(extensions);
    web_enter(w);
    WebHeaders* h = web_headers_new(w, GUARD_IMMUTABLE);
    t->answered   = h->o.self;
    for (Str left = lines; left.n;) {
        const ptrdiff_t end = str_find_ch(left, '\n');
        const Str line      = str_sub(left, 0, end < 0 ? left.n : (size_t)end);
        left                = str_sub(left, line.n + 1, left.n);
        const ptrdiff_t at  = str_find(line, S(": "));
        if (at <= 0)
            continue;
        const Str name  = str_sub(line, 0, (size_t)at),
                  value = str_sub(line, (size_t)at + 2, line.n);
        headers_add(&h->h, name, value);
        if (str_ieq(name, S("wt-protocol")))
            take_protocol(t, value);
    }
    web_leave(w);
}

/**
 * Connection callback: a message of the session.
 * @param ud (void*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_message(void* ud, Str data, bool binary) {
    Transport* t = ud;
    Web* w       = t->op.w;
    WtMsg m;
    if (t->state == T_OVER || !wt_get(data, &m))
        return;
    web_enter(w);
    heard(w, t, &m);
    web_leave(w);
}

/**
 * Connection callback: nothing to do, the close that follows says it.
 * @param ud (void*)
 * @return (void)
 */
static void on_error(void* ud) {}

/**
 * Connection callback: the session is gone.
 * @param ud (void*)
 * @param code (int)
 * @param reason (Str)
 * @param clean (bool)
 * @return (void)
 */
static void on_closed(void* ud, int code, Str reason, bool clean) {
    Transport* t = ud;
    Web* w       = t->op.w;
    JSValue self = SELF(t);
    web_enter(w);
    web_op_remove(&t->op);
    session_over(w, t, clean);
    if (t->s)
        sock_free(t->s);
    t->s = NULL;
    web_leave(w);
    HOLD(self);
}

/**
 * Task: fail a session that could not be asked for.
 * @param w (Web*)
 * @param v (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void refused(Web* w, JSValue v, void* ud) {
    Transport* t = OP(v);
    if (t->op.at)
        on_closed(t, 1006, S(""), false);
}

/**
 * End the session because the global goes away; no events.
 * @param op (WebOp*)
 * @return (void)
 */
static void kill(WebOp* op) {
    Transport* t = (Transport*)((char*)op - offsetof(Transport, op));
    if (t->s)
        sock_free(t->s);
    t->s     = NULL;
    t->state = T_OVER;
}

/**
 * ReadableStream cancel of the incoming streams and datagrams: what comes is dropped.
 * @param w (Web*)
 * @param d (JSValue)
 * @param reason (JSValue)
 * @param u (JSValue)
 * @return (JSValue)
 */
static JSValue drop_incoming(Web* w, JSValue d, JSValue reason, JSValue u) { return JS_UNDEFINED; }

/**
 * WritableStream write of the datagrams: send one, unless it is too long for the path.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @param ctl (JSValue)
 * @return (JSValue)
 */
static JSValue datagram_write(Web* w, JSValue tv, JSValue chunk, JSValue ctl) {
    Transport* t = web_unwrap(tv, WI_WebTransport);
    u8* p;
    size_t n;
    JSArrayType type;
    bool view;
    if (!js_buffer_bytes(chunk, &p, &n, &type, &view))
        return js_throw_error(w->cx, JS_TYPE_ERROR, "The chunk is not a BufferSource");
    if (n <= t->max_datagram) {
        tell(t, WT_DATAGRAM, 0, 0, n ? str_n((char*)p, n) : S(""));
        sends(w);
    }
    return JS_UNDEFINED;
}

/**
 * Make a stream on which datagrams are written.
 * @param w (Web*)
 * @param tv (JSValue) the session
 * @return (JSValue)
 */
static JSValue datagram_writable(Web* w, JSValue tv) {
    return web_writable(w, datagram_write, NULL, NULL, tv);
}

/**
 * Write the protocols that a page offers, which have to be short, printable and each one once.
 * @param w (WCall*)
 * @param list (const WVal*) a sequence of DOMString
 * @param offer (Buf*) gets a line for each name
 * @param options (Buf*) gets the lines for the network
 * @return (bool) false: threw
 */
static bool offer_protocols(WCall* w, const WVal* list, Buf* offer, Buf* options) {
    for (u32 i = 0; i < list->seq.n; i++) {
        const Str name = list->seq.v[i].s;
        bool ok        = name.n && name.n <= PROTOCOL_MOST && list->seq.n <= PROTOCOLS_MOST;
        for (size_t k = 0; ok && k < name.n; k++)
            ok = (u8)name.p[k] >= ' ' && (u8)name.p[k] <= '~';
        for (u32 k = 0; ok && k < i; k++)
            ok = !str_eq(list->seq.v[k].s, name);
        if (!ok) {
            web_fail(w, "SyntaxError", "The protocol '" STR_FMT "' is invalid.", STR_ARG(name));
            return false;
        }
        buf_printf(offer, STR_FMT "\n", STR_ARG(name));
        buf_printf(options, "p " STR_FMT "\n", STR_ARG(name));
    }
    return true;
}

/**
 * Write the SHA-256 hashes of certificates that a server is known by; others are passed over.
 * @param w (WCall*)
 * @param list (const WVal*) a sequence of WebTransportHash
 * @param options (Buf*)
 * @return (bool) false: threw
 */
static bool pin_hashes(WCall* w, const WVal* list, Buf* options) {
    for (u32 i = 0; i < list->seq.n; i++) {
        const WVal* h = list->seq.v[i].dict;
        u8* p;
        size_t n;
        JSArrayType type;
        bool view;
        if (!str_ieq(h[WD_WebTransportHash_algorithm].s, S("sha-256")) ||
            !js_buffer_bytes(h[WD_WebTransportHash_value].v, &p, &n, &type, &view) || n != 32)
            continue;
        buf_puts(options, S("c "));
        for (size_t k = 0; k < n; k++)
            buf_printf(options, "%02x", p[k]);
        buf_putc(options, '\n');
    }
    if (!list->seq.n || list->seq.n <= PINS_MOST)
        return true;
    web_fail(w, "NotSupportedError", "There are too many serverCertificateHashes.");
    return false;
}

/**
 * Write the lines that tell the network what a session is to be asked with.
 * @param w (WCall*)
 * @param d (const WVal*) the members of WebTransportOptions
 * @param offer (Buf*)
 * @param options (Buf*)
 * @return (bool) false: threw
 */
static bool session_options(WCall* w, const WVal* d, Buf* offer, Buf* options) {
    WebHeaders* h = web_headers_new(w->w, GUARD_REQUEST);
    if (d[WD_WebTransportOptions_headers].has &&
        !web_headers_fill(w, h, &d[WD_WebTransportOptions_headers]))
        return false;
    for (size_t i = 0; i < h->h.n; i++)
        buf_printf(options, "h " STR_FMT ": " STR_FMT "\n", STR_ARG(h->h.p[i].name),
                   STR_ARG(h->h.p[i].value));
    if (!offer_protocols(w, &d[WD_WebTransportOptions_protocols], offer, options) ||
        !pin_hashes(w, &d[WD_WebTransportOptions_serverCertificateHashes], options))
        return false;
    if (options->n <= OPTIONS_MOST)
        return true;
    web_type_error(w, "The headers and protocols are too long.");
    return false;
}

/**
 * Open the connection of a session.
 * @param t (Transport*)
 * @param url (Str)
 * @param options (Str) lines
 * @return (void)
 */
static void connect(Transport* t, Str url, Str options) {
    Web* me        = t->op.w;
    WsCallbacks cb = {t, on_open, on_message, on_closed, on_error};
    Buf o          = {0};
    VEC(Str) lines = {0};
    for (Str left = options; left.n;) {
        const ptrdiff_t end = str_find_ch(left, '\n');
        vec_push(&lines, str_sub(left, 0, (size_t)end));
        left = str_sub(left, (size_t)end + 1, left.n);
    }
    web_origin(me, &o);
    if (me->worker)
        web_worker_breaches(me, S(""), url);
    t->s = sock_open(me, me->worker ? web_worker_rules(me->worker) : NULL, url, lines.p,
                     (int)lines.n, buf_str(&o), &cb, true, false);
    if (!t->s)
        web_post_task(me, refused, SELF(t), NULL, 0);
    vec_free(&lines);
    buf_free(&o);
}

WEB_CTOR(WebTransport) {
    Web* me = w->w;
    Url u;
    if (!web_url_parse(me, w->a[0].s, &u))
        return web_fail(w, "SyntaxError", "The URL '" STR_FMT "' is invalid.", STR_ARG(w->a[0].s));
    const char* why   = !str_eq(u.scheme, S("https")) ? "The URL's scheme must be 'https'."
                        : u.has_fragment              ? "The URL contains a fragment identifier."
                                                      : NULL;
    const bool pooled = w->a[1].dict[WD_WebTransportOptions_allowPooling].b &&
                        w->a[1].dict[WD_WebTransportOptions_serverCertificateHashes].seq.n;
    Buf offer = {0}, options = {0};
    const bool asked = !why && !pooled && session_options(w, w->a[1].dict, &offer, &options);
    Transport* t     = asked ? web_obj_new_ctor(w, sizeof *t) : NULL;
    if (!t) {
        url_free(&u);
        buf_free(&offer);
        buf_free(&options);
        if (why)
            return web_fail(w, "SyntaxError", "%s", why);
        return pooled ? web_fail(w, "NotSupportedError",
                                 "serverCertificateHashes needs a connection of its own.")
                      : JS_EXCEPTION;
    }
    t->offered   = offer;
    JSValue v    = SELF(t);
    t->ready     = quiet_promise(me);
    t->closed    = quiet_promise(me);
    t->draining  = quiet_promise(me);
    t->in_uni    = web_readable(me, NULL, drop_incoming, v, 1, false);
    t->in_bidi   = web_readable(me, NULL, drop_incoming, v, 1, false);
    Datagrams* d = web_obj_new(me, WI_WebTransportDatagramDuplexStream, sizeof *d);
    t->datagrams = d->o.self;
    d->tv        = v;
    d->readable  = web_readable(me, NULL, drop_incoming, v, 1, false);
    d->writable  = datagram_writable(me, v);
    web_op_add(me, &t->op, v, kill);
    static _Atomic u32 made;
    t->serial = 0x80000000u | ++made;
    report(t, SOCKET_NEW, u.href);
    connect(t, u.href, buf_str(&options));
    url_free(&u);
    buf_free(&options);
    return v;
}

WEB_GET(WebTransport, ready) { return TRANSPORT->ready; }

WEB_GET(WebTransport, closed) { return TRANSPORT->closed; }

WEB_GET(WebTransport, draining) { return TRANSPORT->draining; }

WEB_GET(WebTransport, datagrams) { return TRANSPORT->datagrams; }

WEB_GET(WebTransport, incomingUnidirectionalStreams) { return TRANSPORT->in_uni; }

WEB_GET(WebTransport, incomingBidirectionalStreams) { return TRANSPORT->in_bidi; }

WEB_GET(WebTransport, reliability) {
    return web_str(w->w,
                   TRANSPORT->state == T_CONNECTING ? S("pending") : S("supports-unreliable"));
}

WEB_GET(WebTransport, congestionControl) { return web_str(w->w, S("default")); }

WEB_GET(WebTransport, protocol) {
    return web_str(w->w, TRANSPORT->protocol.n ? buf_str(&TRANSPORT->protocol) : S(""));
}

WEB_GET(WebTransport, responseHeaders) {
    return TRANSPORT->answered ? TRANSPORT->answered : JS_NULL;
}

WEB_OP(WebTransport, getStats) {
    Transport* t = TRANSPORT;
    if (t->state == T_OVER)
        return web_rejected(
            w->w, web_dom_exception(w->w, S("InvalidStateError"), S("The session is closed.")));
    const JSValue asked = js_promise_new(w->cx);
    vec_push(&t->stats, ((Waiting){++t->tokens, asked}));
    tell(t, WT_STATS, t->tokens, 0, S(""));
    return asked;
}

WEB_OP(WebTransport, close) {
    Transport* t = TRANSPORT;
    if (t->state == T_OVER)
        return JS_UNDEFINED;
    const WVal* info  = w->a[0].dict;
    const WVal* code  = &info[WD_WebTransportCloseInfo_closeCode];
    const WVal* why   = &info[WD_WebTransportCloseInfo_reason];
    Str reason        = why->s.n ? str_sub(why->s, 0, REASON_MOST) : S("");
    t->close_code     = code->u;
    t->close_reason.n = 0;
    buf_puts(&t->close_reason, reason);
    if (t->state == T_OPEN) {
        tell(t, WT_CLOSE, t->close_code, 0, reason);
        session_over(w->w, t, true);
        return JS_UNDEFINED;
    }
    session_over(w->w, t, false);
    if (t->s)
        sock_free(t->s);
    t->s = NULL;
    web_op_remove(&t->op);
    return JS_UNDEFINED;
}

/**
 * Return a promise of a new stream of a session.
 * @param w (WCall*)
 * @param bidi (bool)
 * @return (JSValue)
 */
static JSValue create(WCall* w, bool bidi) {
    Transport* t = TRANSPORT;
    if (t->state == T_OVER)
        return web_fail(w, "InvalidStateError", "The session is closed.");
    const WVal* d = w->a[0].dict;
    Stream* s     = stream_new(w->w, t, bidi);
    s->order      = d[WD_WebTransportSendStreamOptions_sendOrder].l;
    if (d[WD_WebTransportSendStreamOptions_sendGroup].has &&
        !join_group(w, s, d[WD_WebTransportSendStreamOptions_sendGroup].v)) {
        vec_pop(&t->streams);
        return JS_EXCEPTION;
    }
    JSValue made = js_promise_new(w->cx);
    s->made      = made;
    ask_stream(t, s);
    return made;
}

WEB_OP(WebTransport, createBidirectionalStream) { return create(w, true); }

WEB_OP(WebTransport, createUnidirectionalStream) { return create(w, false); }

#define DATAGRAMS ((Datagrams*)w->self)

WEB_GET(WebTransportDatagramDuplexStream, readable) { return DATAGRAMS->readable; }

WEB_GET(WebTransportDatagramDuplexStream, writable) { return DATAGRAMS->writable; }

WEB_GET(WebTransportDatagramDuplexStream, maxDatagramSize) {
    return js_number(((Transport*)web_unwrap(DATAGRAMS->tv, WI_WebTransport))->max_datagram);
}

WEB_OP(WebTransportDatagramDuplexStream, createWritable) {
    return datagram_writable(w->w, DATAGRAMS->tv);
}

WEB_GET(WebTransportBidirectionalStream, readable) { return ((Both*)w->self)->readable; }

WEB_GET(WebTransportBidirectionalStream, writable) { return ((Both*)w->self)->writable; }

WEB_OP(WebTransport, createSendGroup) {
    Transport* t = TRANSPORT;
    if (t->state == T_OVER)
        return web_fail(w, "InvalidStateError", "The session is closed.");
    SendGroup* g = web_obj_new(w->w, WI_WebTransportSendGroup, sizeof *g);
    g->tv        = SELF(t);
    g->id        = ++t->groups;
    return g->o.self;
}

/**
 * Return what a send stream writes to; NULL for one that was transferred here.
 * @param w (WCall*)
 * @return (Stream*)
 */
static Stream* sender(WCall* w) {
    const WS* x = w->self;
    return x->of ? OP(x->of) : NULL;
}

WEB_GET(WebTransportSendStream, sendOrder) {
    const Stream* s = sender(w);
    return js_number(s ? (f64)s->order : 0);
}

WEB_SET(WebTransportSendStream, sendOrder) {
    Stream* s = sender(w);
    if (s) {
        s->order = w->a[0].l;
        tell_order(s);
    }
    return JS_UNDEFINED;
}

WEB_GET(WebTransportSendStream, sendGroup) {
    const Stream* s = sender(w);
    return s && !js_is_undefined(s->group) ? s->group : JS_NULL;
}

WEB_SET(WebTransportSendStream, sendGroup) {
    Stream* s = sender(w);
    if (!s)
        return JS_UNDEFINED;
    if (!join_group(w, s, w->a[0].v))
        return JS_EXCEPTION;
    tell_order(s);
    return JS_UNDEFINED;
}
