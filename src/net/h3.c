#include "quic.h"
#include <openssl/rand.h>
#include <stdio.h>

enum {
    T_DATA        = 0,
    T_HEADERS     = 1,
    T_CANCEL_PUSH = 3,
    T_SETTINGS    = 4,
    T_PUSH        = 5,
    T_GOAWAY      = 7,
    T_MAX_PUSH    = 13,
    T_PRIORITY    = 0xf0700
};

enum { S_CONTROL, S_PUSH, S_ENCODER, S_DECODER, S_KINDS, S_NEW, S_UNKNOWN, S_SESSION };

enum { SESSION_UNI = 0x54, SESSION_BIDI = 0x41 };

enum { WITH_CONNECT = 1, WITH_DATAGRAM = 2, WITH_SESSIONS = 4, WITH_ALL = 7 };

enum {
    E_NONE        = 0x100,
    E_PROTOCOL    = 0x101,
    E_STREAM      = 0x103,
    E_CLOSED      = 0x104,
    E_OUT_OF_TURN = 0x105,
    E_FRAME       = 0x106,
    E_LOAD        = 0x107,
    E_ID          = 0x108,
    E_SETTINGS    = 0x109,
    E_NO_SETTINGS = 0x10a,
    E_REJECTED    = 0x10b,
    E_CANCELLED   = 0x10c,

    E_MESSAGE       = 0x10e,
    E_QPACK         = 0x200,
    E_QPACK_ENCODER = 0x201,
    E_QPACK_DECODER = 0x202
};

enum {
    OUR_TABLE    = 65536,
    MAX_BLOCKED  = 100,
    MAX_REQUESTS = 100,
    MAX_CONTROL  = 16384,
    BODY_PIECE   = 16384,
    BODY_AHEAD   = 256 * 1024,
    MAX_NOISE    = 10000,
    MAX_UNTOLD   = 65536
};

typedef struct Req {
    QuicStream* s;
    Xfer* x;
    int kind;
    Buf in;
    size_t at;
    u64 left;
    bool in_data;
    bool blocked;
    bool end, early;
    int interim;
} Req;

struct H3 {
    QpDecoder dec;
    QpEncoder enc;
    VEC(Req*) r;
    QuicStream* ours[S_KINDS];
    bool got[S_KINDS];
    bool goaway, got_settings, reused;
    bool served;
    int noise;
    u8 takes;
};

/**
 * Fail the connection for what the server did.
 * @param c (Conn*)
 * @param code (u64)
 * @param why (const char*)
 * @return (void)
 */
static void fatal(Conn* c, u64 code, const char* why) { quic_abort(c, code, true, why); }

/**
 * Return the request of a stream that somebody still waits for, or NULL.
 * @param h (H3*)
 * @param s (const QuicStream*) may be gone
 * @return (Req*)
 */
static Req* find(H3* h, const QuicStream* s) {
    for (size_t i = 0; i < h->r.n; i++)
        if (h->r.p[i]->s == s)
            return h->r.p[i];
    return NULL;
}

/**
 * Return the request that carries an exchange, or NULL.
 * @param h (H3*)
 * @param x (const Xfer*)
 * @return (Req*)
 */
static Req* of_xfer(H3* h, const Xfer* x) {
    for (size_t i = 0; h && i < h->r.n; i++)
        if (h->r.p[i]->x == x)
            return h->r.p[i];
    return NULL;
}

/**
 * Forget a stream and free what we kept for it; the stream itself stays with quic.c.
 * @param h (H3*)
 * @param r (Req*)
 * @return (void)
 */
static void forget(H3* h, Req* r) {
    for (size_t i = 0; i < h->r.n; i++)
        if (h->r.p[i] == r) {
            vec_remove(&h->r, i);
            break;
        }
    r->s->ud = NULL;
    buf_free(&r->in);
    free(r);
}

/**
 * Take an exchange off its stream.
 * @param c (Conn*)
 * @param r (Req*)
 * @param code (u64) for the server when a direction of the stream is still open
 * @return (Xfer*) detached
 */
static Xfer* drop(Conn* c, Req* r, u64 code) {
    Xfer* x = r->x;
    if (!c->dead && (!r->s->rx_done || !r->s->out.fin))
        quic_abandon(c, r->s, code);
    forget(c->h3, r);
    x->c = NULL;
    if (h3_idle(c)) {
        c->idle_since = now_ms();
        if (c->h3->goaway)
            c->dead = true;
    }
    c->net->pump = true;
    return x;
}

/**
 * Give up one request with an error.
 * @param c (Conn*)
 * @param r (Req*)
 * @param code (u64)
 * @param why (const char*)
 * @return (void)
 */
static void request_error(Conn* c, Req* r, u64 code, const char* why) {
    xfer_finish(drop(c, r, code), why);
}

/**
 * Listen to a stream.
 * @param h (H3*)
 * @param s (QuicStream*)
 * @param x (Xfer*) NULL for one of the server
 * @return (Req*)
 */
static Req* listen_to(H3* h, QuicStream* s, Xfer* x) {
    Req* r = xcalloc(1, sizeof *r);
    *r     = (Req){.s = s, .x = x, .kind = S_NEW};
    s->ud  = r;
    vec_push(&h->r, r);
    return r;
}

/**
 * Append a frame to a stream of ours.
 * @param s (QuicStream*)
 * @param type (u64)
 * @param body (Str)
 * @return (void)
 */
static void put_frame(QuicStream* s, u64 type, Str body) {
    put_varint(&s->out.b, type);
    put_varint(&s->out.b, body.n);
    buf_puts(&s->out.b, body);
}

/**
 * Put what the header compression has to say on its two streams.
 * @param h (H3*)
 * @return (void)
 */
static void flush_tables(H3* h) {
    if (h->ours[S_ENCODER])
        buf_puts(&h->ours[S_ENCODER]->out.b, buf_str(&h->enc.out));
    if (h->ours[S_DECODER])
        buf_puts(&h->ours[S_DECODER]->out.b, buf_str(&h->dec.out));
    h->enc.out.n = h->dec.out.n = 0;
}

/**
 * Send what the tables say, and fail a server that lets confirmations pile up.
 * @param c (Conn*)
 * @return (bool) false when the connection is over
 */
static bool confirm(Conn* c) {
    if (c->dead)
        return false;
    flush_tables(c->h3);
    const QuicStream* s = c->h3->ours[S_DECODER];
    if (s && s->out.base + s->out.b.n - s->out.next > MAX_UNTOLD)
        fatal(c, E_LOAD, "http: the server does not take what it asks for");
    return !c->dead;
}

/**
 * Write our settings, with one that means nothing among them, as the browser in our user agent
 * string does (RFC 9114, 7.2.4.1).
 * @param out (Buf*)
 * @param sessions (bool) WebTransport is wanted
 * @return (void)
 */
static void put_settings(Buf* out, bool sessions) {
    u32 dice[2];
    RAND_bytes((u8*)dice, sizeof dice);
    const u64 v[] = {1,
                     OUR_TABLE,
                     6,
                     MAX_HEAD_BYTES,
                     7,
                     MAX_BLOCKED,
                     0x33,
                     1,
                     0x1f * (u64)(dice[0] >> 4) + 0x21,
                     dice[1]};
    for (size_t i = 0; i < ARRAY_LEN(v); i++)
        put_varint(out, v[i]);
    if (sessions) {
        put_varint(out, 0x2b603742);
        put_varint(out, 1);
    }
}

/**
 * Begin with HTTP/3 on a connection that can carry it: our settings go out first.
 * @param c (Conn*)
 * @return (void)
 */
void h3_open(Conn* c) {
    static const u8 order[] = {S_CONTROL, S_DECODER, S_ENCODER};
    H3* h = c->h3 = xcalloc(1, sizeof *h);
    Buf set       = {0};
    h->dec.limit  = OUR_TABLE;
    c->proto      = P_H3;
    for (size_t i = 0; i < ARRAY_LEN(order); i++) {
        QuicStream* s = h->ours[order[i]] = quic_stream_new(c, true);
        if (!s) {
            fatal(c, E_STREAM, "http: the server allows too few streams");
            return;
        }
        put_varint(&s->out.b, order[i]);
        s->urgency = -1;
    }
    put_settings(&set, c->g->wt);
    put_frame(h->ours[S_CONTROL], T_SETTINGS, buf_str(&set));
    buf_free(&set);
    conn_opened(c);
}

/**
 * Go on when the handshake is over, or begin.
 * @param c (Conn*)
 * @param early_refused (bool) the server threw away what came ahead of it; quic.c sends it again
 * @return (void)
 */
void h3_shook(Conn* c, bool early_refused) {
    if (!c->h3)
        h3_open(c);
    if (early_refused)
        for (size_t i = 0; i < c->h3->r.n; i++)
            c->h3->r.p[i]->early = false;
    alt_worked(c->net, c->g);
    LOGI("net", STR_FMT ": speaks HTTP/3%s", STR_ARG(c->g->host),
         quic_early(c)   ? ""
         : early_refused ? ", not at once"
                         : "");
    c->net->pump = true;
}

/**
 * Free the state; the exchanges must be detached already.
 * @param h (H3*) NULL is allowed
 * @return (void)
 */
void h3_free(H3* h) {
    if (!h)
        return;
    while (h->r.n)
        forget(h, h->r.p[h->r.n - 1]);
    vec_free(&h->r);
    qpack_decoder_free(&h->dec);
    qpack_encoder_free(&h->enc);
    free(h);
}

/**
 * Tell whether the connection carries no request.
 * @param c (const Conn*)
 * @return (bool)
 */
bool h3_idle(const Conn* c) {
    for (size_t i = 0; c->h3 && i < c->h3->r.n; i++)
        if (c->h3->r.p[i]->x)
            return false;
    return c->h3 != NULL;
}

/**
 * Tell whether an answer is on its way that would be lost with the connection.
 * @param c (const Conn*)
 * @return (bool)
 */
bool h3_answered(const Conn* c) {
    for (size_t i = 0; c->h3 && i < c->h3->r.n; i++)
        if (c->h3->r.p[i]->x && c->h3->r.p[i]->x->got_head)
            return true;
    return false;
}

/**
 * Tell whether requests went out and none was ever answered: this server or the network is no good
 * for HTTP/3, whatever the handshake said.
 * @param c (const Conn*)
 * @return (bool)
 */
bool h3_useless(const Conn* c) { return c->h3 && !c->h3->served && !h3_idle(c); }

/**
 * Tell whether a request may be sent twice: it changes nothing.
 * @param x (const Xfer*)
 * @return (bool)
 */
static bool repeatable(const Xfer* x) {
    return !x->body.n && (str_eq(x->method, S("GET")) || str_eq(x->method, S("HEAD")));
}

/**
 * Tell whether the connection will never take another request.
 * @param c (const Conn*)
 * @return (bool)
 */
bool h3_draining(const Conn* c) { return c->h3->goaway; }

/**
 * Tell whether an exchange may start now.
 * @param c (Conn*)
 * @param x (const Xfer*)
 * @return (bool)
 */
bool h3_can_start(Conn* c, const Xfer* x) {
    size_t open = 0;
    for (size_t i = 0; i < c->h3->r.n; i++)
        open += c->h3->r.p[i]->x != NULL;
    if (x->wt && (!c->h3->got_settings || quic_early(c)))
        return false;
    return !c->h3->goaway && open < MAX_REQUESTS && quic_can_open(c) &&
           ((repeatable(x) && !x->retried) || !quic_early(c));
}

/**
 * Encode one header with its name in lower case.
 * @param h (H3*)
 * @param name (Str)
 * @param value (Str)
 * @param need (u64*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_header(H3* h, Str name, Str value, u64* need, Buf* out) {
    Buf low = {0};
    for (size_t i = 0; i < name.n; i++)
        buf_putc(&low, (char)ch_lower(name.p[i]));
    Str l       = buf_str(&low);
    bool secret = str_eq(l, S("authorization")) || (str_eq(l, S("cookie")) && value.n < 20);
    qpack_encode(&h->enc, l, value, secret, need, out);
    buf_free(&low);
}

/**
 * Send how urgent a request is, if that is not the usual (RFC 9218): in a header, and in a frame
 * that may get there first.
 * @param h (H3*)
 * @param s (const QuicStream*)
 * @param x (const Xfer*)
 * @param need (u64*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_urgency(H3* h, const QuicStream* s, const Xfer* x, u64* need, Buf* out) {
    char v[8] = "i";
    Buf note  = {0};
    if (x->urgency != 3)
        snprintf(v, sizeof v, "u=%d%s", x->urgency, x->incremental ? ", i" : "");
    else if (!x->incremental)
        return;
    put_header(h, S("priority"), str_c(v), need, out);
    put_varint(&note, s->id);
    buf_puts(&note, str_c(v));
    put_frame(h->ours[S_CONTROL], T_PRIORITY, buf_str(&note));
    buf_free(&note);
}

/**
 * Open a stream for an exchange and queue its headers; h3_fill sends the body. The stream of a
 * WebTransport session stays open.
 * @param c (Conn*)
 * @param x (Xfer*)
 * @return (void)
 */
void h3_start(Conn* c, Xfer* x) {
    H3* h = c->h3;
    if (x->wt && h->takes != WITH_ALL) {
        c->dead = c->net->pump = true;
        x->c                   = NULL;
        xfer_finish(x, "http: no WebTransport there");
        return;
    }
    QuicStream* s = quic_stream_new(c, false);
    Req* r        = listen_to(h, s, x);
    Buf fields = {0}, block = {0};
    u64 need     = 0;
    c->reused    = h->reused;
    h->reused    = true;
    r->early     = quic_early(c);
    s->urgency   = x->urgency;
    x->expect    = LEN_NONE;
    x->received  = 0;
    x->head_only = str_eq(x->method, S("HEAD"));
    put_header(h, S(":method"), x->method, &need, &fields);
    if (x->wt) {
        put_header(h, S(":protocol"), S("webtransport"), &need, &fields);
        c->wt = wt_new(c, s->id);
    }
    put_header(h, S(":authority"), x->authority, &need, &fields);
    put_header(h, S(":scheme"), x->scheme, &need, &fields);
    put_header(h, S(":path"), x->target, &need, &fields);
    for (size_t i = 0; i < x->h.n; i++) {
        Str n = x->h.p[i].name, v = x->h.p[i].value;
        if (!str_ieq(n, S("cookie"))) {
            put_header(h, n, v, &need, &fields);
            continue;
        }
        while (v.n) {
            ptrdiff_t semi = str_find(v, S("; "));
            put_header(h, n, semi < 0 ? v : str_sub(v, 0, (size_t)semi), &need, &fields);
            v = semi < 0 ? (Str){0} : str_sub(v, (size_t)semi + 2, v.n);
        }
    }
    put_urgency(h, s, x, &need, &fields);
    qpack_prefix(&h->enc, need, &block);
    buf_puts(&block, buf_str(&fields));
    put_frame(s, T_HEADERS, buf_str(&block));
    s->out.fin = !x->body.n && !x->wt;
    buf_free(&fields);
    buf_free(&block);
    flush_tables(h);
}

/**
 * Queue what follows of the bodies of requests, some way ahead of what was sent.
 * @param c (Conn*)
 * @return (void)
 */
void h3_fill(Conn* c) {
    H3* h = c->h3;
    for (size_t i = 0; i < h->r.n && !c->dead; i++) {
        Req* r        = h->r.p[i];
        QuicStream* s = r->s;
        Xfer* x       = r->x;
        if (!x || x->wt || s->out.fin || s->reset)
            continue;
        size_t before = x->body_off;
        while (!s->out.fin && s->out.base + s->out.b.n - s->out.next < BODY_AHEAD) {
            size_t n = MIN(x->body.n - x->body_off, (size_t)BODY_PIECE);
            put_frame(s, T_DATA, str_n(x->body.p + x->body_off, n));
            x->body_off += n;
            s->out.fin = x->body_off == x->body.n;
        }
        if (x->body_off > before && x->ops->sent)
            x->ops->sent(x);
        if (find(h, s) != r)
            i--;
    }
}

/**
 * Send more on the stream of an exchange that was not ended with its headers.
 * @param c (Conn*)
 * @param x (Xfer*)
 * @param data (Str)
 * @param fin (bool) nothing follows
 * @return (void)
 */
void h3_send(Conn* c, Xfer* x, Str data, bool fin) {
    Req* r = of_xfer(c->h3, x);
    if (!r || r->s->out.fin)
        return;
    if (data.n)
        put_frame(r->s, T_DATA, data);
    r->s->out.fin = fin;
    c->net->pump  = true;
}

/**
 * Reset the stream of an exchange and forget it, without callbacks.
 * @param c (Conn*)
 * @param x (Xfer*)
 * @return (void)
 */
void h3_cancel(Conn* c, Xfer* x) {
    Req* r = of_xfer(c->h3, x);
    if (r)
        drop(c, r, E_CANCELLED);
}

/**
 * Tell the stream of an exchange whether that is paused.
 * @param c (Conn*)
 * @param x (Xfer*)
 * @return (void)
 */
void h3_resume(Conn* c, Xfer* x) {
    Req* r = of_xfer(c->h3, x);
    if (r)
        quic_pause(c, r->s, x->paused || r->blocked);
}

/**
 * Fail every request of a lost connection, or queue those again that are safe to repeat.
 * @param c (Conn*)
 * @param err (const char*)
 * @return (void)
 */
void h3_close(Conn* c, const char* err) {
    H3* h = c->h3;
    for (size_t i = h->r.n; i-- > 0;) {
        if (i >= h->r.n || !h->r.p[i]->x)
            continue;
        bool early = quic_early(c);
        Xfer* x    = drop(c, h->r.p[i], E_NONE);
        if ((c->reused || early || !h->served) && repeatable(x) && !h->goaway && !x->got_head &&
            !x->retried && !x->no_retry)
            xfer_requeue(x);
        else
            xfer_finish(x, err);
    }
}

/**
 * Finish an exchange at the end of its stream, checking the length of the body first.
 * @param c (Conn*)
 * @param r (Req*)
 * @return (void)
 */
static void end_request(Conn* c, Req* r) {
    const Xfer* x = r->x;
    if (!x->got_head)
        request_error(c, r, E_MESSAGE, "http: the answer ended before its headers");
    else if (x->expect >= 0 && x->received != x->expect)
        request_error(c, r, E_MESSAGE, "http: body length does not match Content-Length");
    else
        xfer_finish(drop(c, r, E_NONE), NULL);
}

/**
 * Handle the head of an answer that is not an interim one.
 * @param c (Conn*)
 * @param r (Req*)
 * @param status (int)
 * @param hs (Headers*)
 * @return (void)
 */
static void on_answer(Conn* c, Req* r, int status, Headers* hs) {
    Xfer* x      = r->x;
    i64 len      = h1_content_length(hs);
    bool no_body = x->head_only || status == 204 || status == 205 || status == 304;
    if (status == 425 && r->early && !x->retried) {
        xfer_requeue(drop(c, r, E_CANCELLED));
        return;
    }
    if (len == LEN_BAD && !no_body) {
        request_error(c, r, E_MESSAGE, "http: conflicting Content-Length");
        return;
    }
    x->expect     = no_body ? LEN_NONE : len;
    x->got_head   = true;
    c->h3->served = true;
    alt_learn(c, hs);
    x->ops->headers(x, status, (Str){0}, hs);
}

/**
 * Decode a block of headers and pass it on as head of the answer, interim answer or trailers.
 * @param c (Conn*)
 * @param r (Req*)
 * @param block (Str)
 * @return (bool) false when it has to wait for entries of the table
 */
static bool on_headers(Conn* c, Req* r, Str block) {
    H3* h       = c->h3;
    Headers raw = {0}, hs = {0};
    bool big;
    int status, ok = qpack_decode(&h->dec, r->s->id, block, &raw, &big);
    if (ok < 0)
        fatal(c, E_QPACK, "http: header compression error");
    else if (ok && !confirm(c))
        ok = -1;
    else if (ok && big)
        request_error(c, r, E_LOAD, "http: response headers too large");
    else if (ok && !r->x->got_head) {
        if (!response_split(&raw, &status, &hs) || status == 101)
            request_error(c, r, E_MESSAGE, "http: malformed response headers");
        else if (status >= 200)
            on_answer(c, r, status, &hs);
        else if (++r->interim > 32)
            request_error(c, r, E_LOAD, "http: malformed interim response");
    }
    headers_free(&raw);
    headers_free(&hs);
    return ok != 0;
}

/**
 * Pass on a piece of the body of an answer.
 * @param c (Conn*)
 * @param r (Req*)
 * @param d (Str)
 * @return (void)
 */
static void on_body(Conn* c, Req* r, Str d) {
    Xfer* x = r->x;
    x->received += (i64)d.n;
    if (x->expect >= 0 && x->received > x->expect)
        request_error(c, r, E_MESSAGE, "http: body length does not match Content-Length");
    else
        x->ops->data(x, d);
}

/**
 * Count a frame, and fail the connection when too many came that were of no use.
 * @param c (Conn*)
 * @return (bool) false when it was one too many
 */
static bool count_frame(Conn* c) {
    if (++c->h3->noise <= MAX_NOISE)
        return true;
    fatal(c, E_LOAD, "http: too many empty frames");
    return false;
}

/**
 * Handle the next part of what came on the stream of a request.
 * @param c (Conn*)
 * @param r (Req*) may be gone afterwards
 * @param p (Str*) what was used is taken off
 * @return (bool) false when more has to come first
 */
static bool request_step(Conn* c, Req* r, Str* p) {
    Str rest = *p, body;
    u64 type, n;
    if (r->left) {
        if (!wire_take(p, MIN(r->left, p->n), &body) || !body.n)
            return false;
        r->left -= body.n;
        if (r->in_data)
            on_body(c, r, body);
        return true;
    }
    if (!wire_varint(&rest, &type) || !wire_varint(&rest, &n))
        return false;
    if (type == T_HEADERS) {
        if (n > MAX_HEAD_BYTES) {
            request_error(c, r, E_LOAD, "http: response headers too large");
            return true;
        }
        if (!wire_take(&rest, n, &body))
            return false;
        if (!on_headers(c, r, body)) {
            r->blocked = true;
            return false;
        }
        *p = rest;
        return count_frame(c);
    }
    if (!count_frame(c))
        return false;
    if (type != T_DATA && type <= T_MAX_PUSH && type != 0xa && type != 0xb && type != 0xc) {
        fatal(c, type == T_PUSH ? E_ID : E_OUT_OF_TURN, "http: a frame that may not be here");
        return false;
    }
    if (type == T_DATA && !r->x->got_head) {
        fatal(c, E_OUT_OF_TURN, "http: body before headers");
        return false;
    }
    if (n)
        c->h3->noise = 0;
    r->in_data = type == T_DATA;
    r->left    = n;
    *p         = rest;
    return true;
}

/**
 * Take the settings of the server.
 * @param c (Conn*)
 * @param p (Str)
 * @return (void)
 */
static void on_settings(Conn* c, Str p) {
    H3* h = c->h3;
    u64 id, v;
    if (h->got_settings) {
        fatal(c, E_OUT_OF_TURN, "http: settings twice");
        return;
    }
    h->got_settings = true;
    while (p.n) {
        if (!wire_varint(&p, &id) || !wire_varint(&p, &v)) {
            fatal(c, E_FRAME, "http: bad settings");
            return;
        }
        if (id >= 2 && id <= 5) {
            fatal(c, E_SETTINGS, "http: bad settings");
            return;
        }
        if (id == 1)
            qpack_limit(&h->enc, v);
        else if (id == 0x08 && v == 1)
            h->takes |= WITH_CONNECT;
        else if (id == 0x33 && v == 1)
            h->takes |= WITH_DATAGRAM;
        else if (v &&
                 (id == 0x2b603742 || id == 0xc671706a || id == 0x14e9cd29 || id == 0x2c7cf000))
            h->takes |= WITH_SESSIONS;
    }
    c->net->pump = true;
    flush_tables(h);
}

/**
 * Open no more streams, and queue the requests again that the server says it did not look at.
 * @param c (Conn*)
 * @param first (u64) the first stream it did not
 * @return (void)
 */
static void on_goaway(Conn* c, u64 first) {
    H3* h     = c->h3;
    h->goaway = true;
    LOGI("net", STR_FMT ": GOAWAY %llu", STR_ARG(c->g->host), (unsigned long long)first);
    for (size_t i = h->r.n; i-- > 0 && !c->dead;) {
        if (i >= h->r.n || !h->r.p[i]->x || h->r.p[i]->s->id < first)
            continue;
        Xfer* x = drop(c, h->r.p[i], E_CANCELLED);
        if (x->retried)
            xfer_finish(x, "http: refused by the server");
        else
            xfer_requeue(x);
    }
    if (h3_idle(c))
        c->dead = true;
}

/**
 * Handle the next frame of the server's control stream.
 * @param c (Conn*)
 * @param p (Str*)
 * @return (bool) false when it is not whole yet, or the connection is over
 */
static bool control_step(Conn* c, Str* p) {
    Str rest = *p, body;
    u64 type, n, id;
    if (!wire_varint(&rest, &type) || !wire_varint(&rest, &n))
        return false;
    if (!c->h3->got_settings && type != T_SETTINGS)
        fatal(c, E_NO_SETTINGS, "http: server did not start with SETTINGS");
    else if (n > MAX_CONTROL || ++c->h3->noise > MAX_NOISE)
        fatal(c, E_LOAD, "http: too many control frames");
    if (c->dead || !wire_take(&rest, n, &body))
        return false;
    *p = rest;
    if (type == T_SETTINGS)
        on_settings(c, body);
    else if (type == T_GOAWAY) {
        if (!wire_varint(&body, &id) || body.n || (id & 3))
            fatal(c, E_ID, "http: bad GOAWAY");
        else
            on_goaway(c, id);
    } else if (type == T_CANCEL_PUSH)
        fatal(c, E_ID, "http: push was not allowed");
    else if (type <= T_MAX_PUSH && type != 0xa && type != 0xb && type != 0xc)
        fatal(c, E_OUT_OF_TURN, "http: a frame that may not be here");
    return !c->dead;
}

/**
 * Learn what a stream of the server is for.
 * @param c (Conn*)
 * @param r (Req*)
 * @param p (Str*)
 * @return (bool) false when it has not said so yet, or may not be
 */
static bool stream_kind(Conn* c, Req* r, Str* p) {
    u64 kind;
    if (!wire_varint(p, &kind))
        return false;
    bool bidi = !(r->s->id & 2);
    if (c->wt && kind == (bidi ? SESSION_BIDI : SESSION_UNI)) {
        r->kind = S_SESSION;
        return true;
    }
    if (bidi) {
        fatal(c, E_STREAM, "http: a stream that may not be");
        return false;
    }
    if (kind >= S_KINDS) {
        r->kind = S_UNKNOWN;
        return true;
    }
    if (kind == S_PUSH || c->h3->got[kind]) {
        fatal(c, kind == S_PUSH ? E_ID : E_STREAM, "http: a stream that may not be");
        return false;
    }
    c->h3->got[kind] = true;
    r->kind          = (int)kind;
    return true;
}

/**
 * Handle the next part of what came on a stream of the server.
 * @param c (Conn*)
 * @param r (Req*)
 * @param p (Str*)
 * @return (bool) false when nothing more can be done now
 */
static bool uni_step(Conn* c, Req* r, Str* p) {
    H3* h = c->h3;
    if (r->kind == S_NEW)
        return stream_kind(c, r, p);
    if (r->kind == S_CONTROL)
        return control_step(c, p);
    if (r->kind == S_SESSION) {
        u64 session;
        if (!wire_varint(p, &session))
            return false;
        QuicStream* s = r->s;
        bool end      = r->end;
        forget(h, r);
        wt_adopt(c, s, session, *p, end);
        p->n = 0;
        return false;
    }
    Str all = *p;
    p->n    = 0;
    if (r->kind == S_ENCODER && !qpack_instructions(&h->dec, all))
        fatal(c, E_QPACK_ENCODER, "http: header compression error");
    else if (r->kind == S_DECODER && !qpack_told(&h->enc, all))
        fatal(c, E_QPACK_DECODER, "http: header compression error");
    confirm(c);
    return false;
}

/**
 * Keep what cannot be handled yet, and move it to the front only when that is little work.
 * @param r (Req*)
 * @param kept (Buf*) what rest is the end of, or empty; taken over
 * @param rest (Str)
 * @return (void)
 */
static void keep_rest(Req* r, Buf* kept, Str rest) {
    r->at = kept->n ? kept->n - rest.n : 0;
    if (!kept->n)
        buf_puts(kept, rest);
    else if (r->at >= rest.n) {
        memmove(kept->p, kept->p + r->at, rest.n);
        kept->n = rest.n;
        r->at   = 0;
    }
    r->in = *kept;
    *kept = (Buf){0};
}

/**
 * Handle all that can be of what has come on a stream, and keep the rest.
 * @param c (Conn*)
 * @param r (Req*)
 * @param data (Str)
 * @return (void)
 */
static void take(Conn* c, Req* r, Str data) {
    H3* h               = c->h3;
    const QuicStream* s = r->s;
    Buf kept            = r->in;
    r->in               = (Buf){0};
    if (kept.n)
        buf_puts(&kept, data);
    Str p = kept.n ? str_sub(buf_str(&kept), r->at, kept.n) : data;
    while (p.n && !c->dead && find(h, s) == r && (r->x ? request_step : uni_step)(c, r, &p)) {
    }
    if (!c->dead && find(h, s) == r) {
        if (p.n)
            keep_rest(r, &kept, p);
        else if (r->end && r->x) {
            if (r->left)
                request_error(c, r, E_FRAME, "http: the answer was cut off");
            else
                end_request(c, r);
        }
        if (p.n && r->end && r->x && !r->blocked)
            request_error(c, r, E_FRAME, "http: the answer was cut off");
    }
    buf_free(&kept);
}

/**
 * Go on with the answers that waited for entries of the table.
 * @param c (Conn*)
 * @return (void)
 */
static void unblock(Conn* c) {
    H3* h = c->h3;
    for (size_t i = 0; i < h->r.n && !c->dead; i++) {
        Req* r = h->r.p[i];
        if (!r->blocked)
            continue;
        QuicStream* s = r->s;
        r->blocked    = false;
        take(c, r, (Str){0});
        if (c->dead || find(h, s) != r) {
            i = (size_t)-1;
            continue;
        }
        if (!r->blocked && !r->x->paused)
            quic_pause(c, s, false);
    }
}

/**
 * Take a piece of a stream.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param data (Str)
 * @param end (bool) nothing follows
 * @return (void)
 */
void h3_data(Conn* c, QuicStream* s, Str data, bool end) {
    Req* r = s->ud;
    if (!c->h3)
        return;
    if (!r) {
        if (!(s->id & 1))
            return;
        r = listen_to(c->h3, s, NULL);
    }
    bool uni = !r->x;
    r->end   = end;
    if (r->blocked)
        buf_puts(&r->in, data);
    else
        take(c, r, data);
    if (c->dead || s->wt)
        return;
    if (uni) {
        int kind = r->kind;
        if (end && kind < S_KINDS)
            fatal(c, E_CLOSED, "http: the server closed a stream it needs");
        else if (end)
            forget(c->h3, r);
        if (kind == S_ENCODER)
            unblock(c);
        return;
    }
    if (find(c->h3, s) == r && r->blocked) {
        int n = 0;
        for (size_t i = 0; i < c->h3->r.n; i++)
            n += c->h3->r.p[i]->blocked;
        if (n > MAX_BLOCKED)
            fatal(c, E_QPACK, "http: header compression error");
        else
            quic_pause(c, s, true);
    }
}

/**
 * Handle a stream that the server has reset.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param code (u64)
 * @return (void)
 */
void h3_reset(Conn* c, QuicStream* s, u64 code) {
    Req* r = s->ud;
    if (!r)
        return;
    if (!r->x) {
        if (r->kind < S_KINDS)
            fatal(c, E_CLOSED, "http: the server closed a stream it needs");
        else
            forget(c->h3, r);
        return;
    }
    bool useless = !c->h3->served && !r->x->got_head && repeatable(r->x);
    if (useless) {
        c->h3->goaway = true;
        alt_failed(c->g, true);
    }
    Xfer* x = drop(c, r, E_CANCELLED);
    if ((useless || code == E_REJECTED) && !x->retried && !x->got_head)
        xfer_requeue(x);
    else
        xfer_finish(x, "http: stream reset by the server");
}
