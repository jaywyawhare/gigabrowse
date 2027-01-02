#ifndef WT_SERVER_H
#define WT_SERVER_H
#include "h3_server.h"
#include <openssl/core_dispatch.h>

enum {
    WTS_PEERS  = 16,
    WTS_PIECE  = 1000,
    WTS_FLIGHT = 128 << 10,
    WTS_AGAIN  = 120,
    WTS_WINDOW = 6 << 20,
    WTS_LEVELS = 3,
    WTS_BIG    = 20 << 20
};

typedef struct WtsStream {
    u64 id;
    QIn in;
    Buf got, out;
    size_t sent;
    u64 max, final;
    bool used, fin, fin_sent, done, typed;
} WtsStream;

typedef struct WtsSent {
    int level;
    u64 pn;
    f64 at;
    Buf frames;
} WtsSent;

typedef struct WtSrv WtSrv;

typedef struct WtsPeer {
    WtSrv* v;
    struct sockaddr_in from;
    SSL* ssl;
    QuicKeys rx[WTS_LEVELS], tx[WTS_LEVELS];
    int read, write;
    u8 scid[8];
    Buf params, record;
    QIn crypto[WTS_LEVELS];
    Buf hello[WTS_LEVELS];
    size_t hello_sent[WTS_LEVELS];
    u64 pn[WTS_LEVELS];
    QRanges got[WTS_LEVELS];
    bool owes[WTS_LEVELS];
    VEC(WtsSent) flight;
    size_t unacked;
    VEC(WtsStream*) streams;
    u64 data_max, data_sent, next_uni, next_bidi, uni_most;
    int many;
    bool shook, settled, gone;
} WtsPeer;

struct WtSrv {
    int fd, port;
    SSL_CTX* ctx;
    WtsPeer* peers[WTS_PEERS];
    bool no_sessions;
    atomic_int stop, conns, sessions, close_code, closed, bidi_most, held, parked;
    char heads[4096], reason[1100];
    pthread_t t;
};

/**
 * Keep what TLS wants sent at the level it writes.
 * @param s (SSL*)
 * @param d (const unsigned char*)
 * @param n (size_t)
 * @param used (size_t*)
 * @param arg (void*) WtsPeer
 * @return (int)
 */
static int wts_send(SSL* s, const unsigned char* d, size_t n, size_t* used, void* arg) {
    WtsPeer* p = arg;
    buf_put(&p->hello[p->write], d, n);
    *used = n;
    return 1;
}

/**
 * Give TLS what has arrived in order.
 * @param s (SSL*)
 * @param d (const unsigned char**)
 * @param n (size_t*)
 * @param arg (void*) WtsPeer
 * @return (int)
 */
static int wts_recv(SSL* s, const unsigned char** d, size_t* n, void* arg) {
    WtsPeer* p = arg;
    Str data;
    p->record.n = 0;
    if (qin_next(&p->crypto[p->read], &data)) {
        buf_puts(&p->record, data);
        str_free(&data);
    }
    *d = (const unsigned char*)p->record.p;
    *n = p->record.n;
    return 1;
}

/**
 * TLS is done with what it was given.
 * @param s (SSL*)
 * @param n (size_t)
 * @param arg (void*)
 * @return (int)
 */
static int wts_release(SSL* s, size_t n, void* arg) { return 1; }

/**
 * Take a secret.
 * @param s (SSL*)
 * @param level (uint32_t)
 * @param out (int)
 * @param secret (const unsigned char*)
 * @param n (size_t)
 * @param arg (void*) WtsPeer
 * @return (int)
 */
static int wts_secret(SSL* s, uint32_t level, int out, const unsigned char* secret, size_t n,
                      void* arg) {
    WtsPeer* p          = arg;
    int k               = level == 2 ? 1 : level == 3 ? 2 : -1;
    const SSL_CIPHER* c = SSL_get_current_cipher(s);
    if (!c)
        c = SSL_get_pending_cipher(s);
    if (k < 0)
        return 1;
    if (!quic_keys_set(out ? &p->tx[k] : &p->rx[k], SSL_CIPHER_get_protocol_id(c),
                       str_n((const char*)secret, n), out))
        return 0;
    *(out ? &p->write : &p->read) = k;
    return 1;
}

/**
 * The client's transport parameters are of no interest.
 * @param s (SSL*)
 * @param d (const unsigned char*)
 * @param n (size_t)
 * @param arg (void*)
 * @return (int)
 */
static int wts_params(SSL* s, const unsigned char* d, size_t n, void* arg) { return 1; }

/**
 * Ignore an alert; the client says what is wrong.
 * @param s (SSL*)
 * @param code (unsigned char)
 * @param arg (void*)
 * @return (int)
 */
static int wts_alert(SSL* s, unsigned char code, void* arg) { return 1; }

/**
 * Append a transport parameter.
 * @param out (Buf*)
 * @param id (u64)
 * @param v (Str)
 * @return (void)
 */
static void wts_param(Buf* out, u64 id, Str v) {
    put_varint(out, id);
    put_varint(out, v.n);
    buf_puts(out, v);
}

/**
 * Append a transport parameter that is a number.
 * @param out (Buf*)
 * @param id (u64)
 * @param v (u64)
 * @return (void)
 */
static void wts_number(Buf* out, u64 id, u64 v) {
    Buf b = {0};
    put_varint(&b, v);
    wts_param(out, id, buf_str(&b));
    buf_free(&b);
}

/**
 * Begin a connection for the first packet of a client.
 * @param v (WtSrv*)
 * @param h (const QuicHead*)
 * @param from (const struct sockaddr_in*)
 * @return (WtsPeer*)
 */
static WtsPeer* wts_accept(WtSrv* v, const QuicHead* h, const struct sockaddr_in* from) {
    static const OSSL_DISPATCH calls[] = {
        {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_SEND, (void (*)(void))wts_send},
        {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RECV_RCD, (void (*)(void))wts_recv},
        {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RELEASE_RCD, (void (*)(void))wts_release},
        {OSSL_FUNC_SSL_QUIC_TLS_YIELD_SECRET, (void (*)(void))wts_secret},
        {OSSL_FUNC_SSL_QUIC_TLS_GOT_TRANSPORT_PARAMS, (void (*)(void))wts_params},
        {OSSL_FUNC_SSL_QUIC_TLS_ALERT, (void (*)(void))wts_alert},
        {0, NULL}};
    int slot = atomic_fetch_add(&v->conns, 1);
    SCHECK(slot < WTS_PEERS);
    WtsPeer* p = v->peers[slot] = xcalloc(1, sizeof *p);
    *p                          = (WtsPeer){.v         = v,
                                            .from      = *from,
                                            .data_max  = 15 << 20,
                                            .next_uni  = 7,
                                            .next_bidi = 1,
                                            .uni_most  = 103};
    memcpy(p->scid, "wtsrv000", 8);
    p->scid[7] = (u8)('0' + slot);
    SCHECK(quic_keys_initial(&p->tx[0], h->dcid, true, true));
    SCHECK(quic_keys_initial(&p->rx[0], h->dcid, false, false));
    wts_param(&p->params, 0x00, h->dcid);
    wts_param(&p->params, 0x0f, str_n((char*)p->scid, 8));
    static const u64 numbers[][2] = {{0x01, 30000},    {0x04, 64 << 20}, {0x05, 16 << 20},
                                     {0x06, 16 << 20}, {0x07, 16 << 20}, {0x08, 100},
                                     {0x09, 100},      {0x20, 65536}};
    for (size_t i = 0; i < ARRAY_LEN(numbers); i++)
        wts_number(&p->params, numbers[i][0], numbers[i][1]);
    p->ssl = SSL_new(v->ctx);
    SSL_set_accept_state(p->ssl);
    SCHECK(SSL_set_quic_tls_cbs(p->ssl, calls, p) == 1);
    SCHECK(SSL_set_quic_tls_transport_params(p->ssl, (const u8*)p->params.p, p->params.n) == 1);
    return p;
}

/**
 * Seal and send one packet.
 * @param p (WtsPeer*)
 * @param level (int)
 * @param frames (Str)
 * @return (void)
 */
static void wts_packet(WtsPeer* p, int level, Str frames) {
    Buf o     = {0};
    u64 pn    = p->pn[level]++;
    size_t at = 0;
    u8 mask[5];
    buf_putc(&o, (char)(level == 0 ? 0xc1 : level == 1 ? 0xe1 : 0x41));
    if (level < 2) {
        buf_put(&o, "\0\0\0\1\0\x08", 6);
        buf_put(&o, p->scid, 8);
        if (!level)
            buf_putc(&o, 0);
        at = o.n;
        buf_put(&o, "\x40\0", 2);
    }
    buf_putc(&o, (char)(pn >> 8));
    buf_putc(&o, (char)pn);
    size_t head = o.n;
    buf_puts(&o, frames);
    while (o.n - head < 4 || (!level && o.n < 1200 - QUIC_TAG))
        buf_putc(&o, 0);
    buf_reserve(&o, QUIC_TAG);
    u8* d = (u8*)o.p;
    if (at) {
        size_t n  = o.n + QUIC_TAG - at - 2;
        d[at]     = (u8)(0x40 | n >> 8);
        d[at + 1] = (u8)n;
    }
    SCHECK(quic_seal(&p->tx[level], pn, str_n(o.p, head), d + head, o.n - head));
    o.n += QUIC_TAG;
    SCHECK(quic_mask(&p->tx[level], d + head - 2 + 4, mask));
    d[0] ^= mask[0] & (level == 2 ? 0x1f : 0x0f);
    d[head - 2] ^= mask[1];
    d[head - 1] ^= mask[2];
    sendto(p->v->fd, o.p, o.n, 0, (const struct sockaddr*)&p->from, sizeof p->from);
    buf_free(&o);
}

/**
 * Send frames that are sent again until the client has confirmed them.
 * @param p (WtsPeer*)
 * @param level (int)
 * @param frames (Str)
 * @return (void)
 */
static void wts_reliable(WtsPeer* p, int level, Str frames) {
    WtsSent s = {.level = level, .pn = p->pn[level], .at = now_ms()};
    buf_puts(&s.frames, frames);
    p->unacked += frames.n;
    vec_push(&p->flight, s);
    wts_packet(p, level, frames);
}

/**
 * Append the numbers of a frame.
 * @param o (Buf*)
 * @param v (const u64*)
 * @param n (int)
 * @return (void)
 */
static void wts_put(Buf* o, const u64* v, int n) {
    for (int i = 0; i < n; i++)
        put_varint(o, v[i]);
}

/**
 * Send one frame made of numbers.
 * @param p (WtsPeer*)
 * @param v (const u64*)
 * @param n (int)
 * @return (void)
 */
static void wts_frame(WtsPeer* p, const u64* v, int n) {
    Buf o = {0};
    wts_put(&o, v, n);
    wts_reliable(p, 2, buf_str(&o));
    buf_free(&o);
}

/**
 * Send a datagram of the first session.
 * @param p (WtsPeer*)
 * @param data (Str)
 * @return (void)
 */
static void wts_datagram(WtsPeer* p, Str data) {
    Buf o = {0};
    wts_put(&o, (u64[]){0x31, data.n + 1, 0}, 3);
    buf_puts(&o, data);
    wts_packet(p, 2, buf_str(&o));
    buf_free(&o);
}

/**
 * Find or make a stream.
 * @param p (WtsPeer*)
 * @param id (u64)
 * @return (WtsStream*)
 */
static WtsStream* wts_stream(WtsPeer* p, u64 id) {
    for (size_t i = 0; i < p->streams.n; i++)
        if (p->streams.p[i]->id == id)
            return p->streams.p[i];
    WtsStream* s = xcalloc(1, sizeof *s);
    s->id        = id;
    s->max       = WTS_WINDOW;
    s->final     = UINT64_MAX;
    vec_push(&p->streams, s);
    return s;
}

/**
 * Open a stream of the server's for the session and queue bytes on it.
 * @param p (WtsPeer*)
 * @param bidi (bool)
 * @param data (Str)
 * @param fin (bool)
 * @return (WtsStream*)
 */
static WtsStream* wts_open(WtsPeer* p, bool bidi, Str data, bool fin) {
    u64* next    = bidi ? &p->next_bidi : &p->next_uni;
    WtsStream* s = wts_stream(p, *next);
    *next += 4;
    s->used = s->typed = true;
    put_varint(&s->out, bidi ? 0x41 : 0x54);
    put_varint(&s->out, 0);
    buf_puts(&s->out, data);
    s->fin = fin;
    return s;
}

/**
 * Send what the windows of the client allow of the queued bytes.
 * @param p (WtsPeer*)
 * @return (void)
 */
static void wts_flush(WtsPeer* p) {
    for (size_t i = 0; i < p->streams.n; i++) {
        WtsStream* s = p->streams.p[i];
        while (p->unacked < WTS_FLIGHT && !s->fin_sent && (s->sent < s->out.n || s->fin)) {
            size_t room = MIN(s->max - s->sent, p->data_max - p->data_sent);
            size_t n    = MIN(MIN(s->out.n - s->sent, (size_t)WTS_PIECE), room);
            bool fin    = s->fin && s->sent + n == s->out.n;
            if (!n && !fin)
                break;
            Buf o = {0};
            wts_put(&o, (u64[]){0x0e | fin, s->id, s->sent, n}, 4);
            buf_put(&o, s->out.p + s->sent, n);
            wts_reliable(p, 2, buf_str(&o));
            buf_free(&o);
            s->sent += n;
            p->data_sent += n;
            s->fin_sent = fin;
        }
    }
}

/**
 * Send a capsule on the stream of the request, and end it.
 * @param p (WtsPeer*)
 * @param type (u64)
 * @param body (Str)
 * @param fin (bool)
 * @return (void)
 */
static void wts_capsule(WtsPeer* p, u64 type, Str body, bool fin) {
    Buf c        = {0};
    WtsStream* s = wts_stream(p, 0);
    put_varint(&c, type);
    put_varint(&c, body.n);
    buf_puts(&c, body);
    put_varint(&s->out, 0);
    put_varint(&s->out, c.n);
    buf_puts(&s->out, buf_str(&c));
    s->fin = fin;
    buf_free(&c);
}

/**
 * Answer the request that opens a session and do what its path asks for.
 * @param p (WtsPeer*)
 * @param s (WtsStream*)
 * @param h (const Headers*)
 * @return (void)
 */
static void wts_answer(WtsPeer* p, WtsStream* s, const Headers* h) {
    WtSrv* v    = p->v;
    Str path    = headers_get(h, S(":path"));
    bool deny   = str_eq(path, S("/deny")) || !str_eq(headers_get(h, S(":method")), S("CONNECT")) ||
                  !str_eq(headers_get(h, S(":protocol")), S("webtransport"));
    QpEncoder e = {0};
    Buf f = {0}, b = {0};
    u64 need  = 0;
    size_t at = 0;
    for (size_t i = 0; i < h->n && at + 1 < sizeof v->heads; i++)
        at += (size_t)snprintf(v->heads + at, sizeof v->heads - at, STR_FMT ": " STR_FMT "\n",
                               STR_ARG(h->p[i].name), STR_ARG(h->p[i].value));
    qpack_encode(&e, S(":status"), deny ? S("403") : S("200"), false, &need, &f);
    qpack_encode(&e, S("set-cookie"), S("transport=1"), false, &need, &f);
    qpack_encode(&e, S("x-answer"), S("here"), false, &need, &f);
    if (str_find(headers_get(h, S("wt-available-protocols")), S("\"two\"")) >= 0)
        qpack_encode(&e, S("wt-protocol"), S("\"two\""), false, &need, &f);
    qpack_prefix(&e, need, &b);
    buf_puts(&b, buf_str(&f));
    put_varint(&s->out, 1);
    put_varint(&s->out, b.n);
    buf_puts(&s->out, buf_str(&b));
    s->fin = deny;
    buf_free(&f);
    buf_free(&b);
    qpack_encoder_free(&e);
    if (deny)
        return;
    atomic_fetch_add(&v->sessions, 1);
    if (str_eq(path, S("/close")))
        wts_capsule(p, 0x2843, S("\0\0\0\7bye"), true);
    else if (str_eq(path, S("/fin")))
        s->fin = true;
    else if (str_eq(path, S("/drain")))
        wts_capsule(p, 0x78ae, S(""), false);
    else if (str_eq(path, S("/push"))) {
        wts_open(p, false, S("from the server"), true);
        wts_open(p, true, S("ping"), false);
    } else if (str_eq(path, S("/many")))
        p->many = 250;
    else if (str_eq(path, S("/big"))) {
        Buf big = {0};
        for (size_t i = 0; i < WTS_BIG; i++)
            buf_putc(&big, (char)(i * 7 + (i >> 8)));
        wts_open(p, false, buf_str(&big), true);
        buf_free(&big);
    }
}

/**
 * Read the request on the first stream, or a capsule that follows it.
 * @param p (WtsPeer*)
 * @param s (WtsStream*)
 * @return (void)
 */
static void wts_request(WtsPeer* p, WtsStream* s) {
    Str in = buf_str(&s->got), body;
    u64 type, n;
    while (wire_varint(&in, &type) && wire_varint(&in, &n) && wire_take(&in, n, &body)) {
        if (type == 1) {
            QpDecoder d = {0};
            Headers h   = {0};
            bool big;
            SCHECK(qpack_decode(&d, 0, body, &h, &big) == 1);
            wts_answer(p, s, &h);
            headers_free(&h);
            qpack_decoder_free(&d);
        } else if (!type) {
            Str c = body, value;
            u64 kind, len;
            if (wire_varint(&c, &kind) && wire_varint(&c, &len) && wire_take(&c, len, &value) &&
                kind == 0x2843 && len >= 4) {
                const u8* q = (const u8*)value.p;
                snprintf(p->v->reason, sizeof p->v->reason, "%.*s", (int)(len - 4), value.p + 4);
                atomic_store(&p->v->close_code, q[0] << 24 | q[1] << 16 | q[2] << 8 | q[3]);
                atomic_fetch_add(&p->v->closed, 1);
                s->fin = true;
            }
        }
        memmove(s->got.p, in.p, in.n);
        s->got.n = in.n;
        in       = buf_str(&s->got);
    }
}

/**
 * Echo the bytes of a session's stream.
 * @param p (WtsPeer*)
 * @param s (WtsStream*)
 * @return (void)
 */
static void wts_session_data(WtsPeer* p, WtsStream* s) {
    bool end = s->final == s->in.off;
    if (!s->typed) {
        Str in = buf_str(&s->got);
        u64 kind, session;
        if (!wire_varint(&in, &kind) || !wire_varint(&in, &session))
            return;
        SCHECK(kind == (s->id & 2 ? 0x54 : 0x41) && !session);
        memmove(s->got.p, in.p, in.n);
        s->got.n = in.n;
        s->typed = true;
    }
    if (str_eq(buf_str(&s->got), S("RESET"))) {
        wts_frame(p, (u64[]){4, s->id, 0x52e4a40fa8dbULL + 42 + 42 / 0x1e, 0}, 4);
        s->got.n    = 0;
        s->fin_sent = true;
        return;
    }
    if (str_eq(buf_str(&s->got), S("STOP"))) {
        wts_frame(p, (u64[]){5, s->id, 0x52e4a40fa8dbULL + 43 + 43 / 0x1e}, 3);
        s->got.n = 0;
        s->done  = true;
        return;
    }
    if (s->id & 2) {
        if (end && !s->done) {
            wts_open(p, false, buf_str(&s->got), true);
            s->done = true;
        }
        return;
    }
    buf_puts(&s->out, buf_str(&s->got));
    s->got.n = 0;
    s->fin |= end;
}

/**
 * Take a STREAM frame.
 * @param p (WtsPeer*)
 * @param id (u64)
 * @param off (u64)
 * @param data (Str)
 * @param fin (bool)
 * @return (void)
 */
static void wts_on_stream(WtsPeer* p, u64 id, u64 off, Str data, bool fin) {
    WtsStream* s = wts_stream(p, id);
    bool fresh   = !s->used;
    Str part;
    s->used = true;
    if (fin)
        s->final = off + data.n;
    SCHECK(qin_put(&s->in, off, data));
    while (qin_next(&s->in, &part)) {
        buf_puts(&s->got, part);
        str_free(&part);
    }
    if (fresh && !(id & 3) && id / 4 >= (u64)atomic_load(&p->v->bidi_most))
        atomic_store(&p->v->bidi_most, (int)(id / 4 + 1));
    if (!id)
        wts_request(p, s);
    else if (!(id & 2) || id > 10)
        wts_session_data(p, s);
}

/**
 * Tell which of the sent packets an ACK frame speaks of, and forget them.
 * @param p (WtsPeer*)
 * @param level (int)
 * @param f (Str*)
 * @return (void)
 */
static void wts_on_ack(WtsPeer* p, int level, Str* f) {
    u64 largest = 0, delay, count = 0, first = 0, gap = 0, len = 0;
    QRanges acked = {0};
    SCHECK(wire_varint(f, &largest) && wire_varint(f, &delay) && wire_varint(f, &count) &&
           wire_varint(f, &first));
    u64 lo = largest - first;
    ranges_add(&acked, lo, largest + 1);
    while (count--) {
        SCHECK(wire_varint(f, &gap) && wire_varint(f, &len));
        u64 hi = lo - gap - 2;
        lo     = hi - len;
        ranges_add(&acked, lo, hi + 1);
    }
    for (size_t i = p->flight.n; i-- > 0;) {
        WtsSent* s = &p->flight.p[i];
        if (s->level != level || !ranges_has(&acked, s->pn))
            continue;
        p->unacked -= MIN(p->unacked, s->frames.n);
        buf_free(&s->frames);
        vec_remove(&p->flight, i);
    }
    vec_free(&acked);
}

/**
 * Take a STREAM frame off a packet.
 * @param p (WtsPeer*)
 * @param type (u64)
 * @param f (Str*)
 * @return (void)
 */
static void wts_stream_frame(WtsPeer* p, u64 type, Str* f) {
    u64 id = 0, off = 0, n;
    Str data = {0};
    SCHECK(wire_varint(f, &id) && (!(type & 4) || wire_varint(f, &off)));
    n = f->n;
    SCHECK((!(type & 2) || wire_varint(f, &n)) && wire_take(f, n, &data));
    wts_on_stream(p, id, off, data, type & 1);
}

/**
 * Report in a datagram that the client reset or stopped a stream.
 * @param p (WtsPeer*)
 * @param stop (bool) STOP_SENDING, not RESET_STREAM
 * @param f (Str*)
 * @return (void)
 */
static void wts_gave_up(WtsPeer* p, bool stop, Str* f) {
    u64 id = 0, code = 0, size = 0;
    char say[64];
    SCHECK(wire_varint(f, &id) && wire_varint(f, &code) && (stop || wire_varint(f, &size)));
    if (!id)
        return;
    WtsStream* s = wts_stream(p, id);
    bool over    = stop ? s->fin_sent : s->done;
    snprintf(say, sizeof say, "%s:%llx", stop ? "stop" : "reset", (unsigned long long)code);
    if (!over)
        wts_datagram(p, str_c(say));
    if (!stop)
        s->done = true;
    else if (!over) {
        wts_frame(p, (u64[]){4, id, code, s->sent}, 4);
        s->fin_sent = true;
    }
}

/**
 * Take a frame about the limits, or about connection ids, off a packet.
 * @param p (WtsPeer*)
 * @param type (u64)
 * @param f (Str*)
 * @return (void)
 */
static void wts_limit(WtsPeer* p, u64 type, Str* f) {
    u64 a = 0, b = 0;
    SCHECK(wire_varint(f, &a) && ((type != 0x11 && type != 0x15) || wire_varint(f, &b)));
    if (type == 0x10)
        p->data_max = MAX(p->data_max, a);
    else if (type == 0x11) {
        WtsStream* s = wts_stream(p, a);
        s->max       = MAX(s->max, b);
    } else if (type == 0x13)
        p->uni_most = MAX(p->uni_most, a);
}

/**
 * Send a datagram of the client's session back.
 * @param p (WtsPeer*)
 * @param type (u64)
 * @param f (Str*)
 * @return (void)
 */
static void wts_echo(WtsPeer* p, u64 type, Str* f) {
    u64 n = f->n, session = 1;
    Str data = {0};
    SCHECK((type == 0x30 || wire_varint(f, &n)) && wire_take(f, n, &data));
    SCHECK(wire_varint(&data, &session) && !session);
    wts_datagram(p, data);
}

/**
 * Handle the frames of a packet.
 * @param p (WtsPeer*)
 * @param level (int)
 * @param f (Str)
 * @return (void)
 */
static void wts_frames(WtsPeer* p, int level, Str f) {
    u64 type, a, b;
    Str data;
    while (f.n && wire_varint(&f, &type)) {
        p->owes[level] |= type != 0 && type != 2 && type != 3 && type != 0x1c && type != 0x1d;
        if (type == 2 || type == 3) {
            wts_on_ack(p, level, &f);
        } else if (type == 6) {
            SCHECK(wire_varint(&f, &a) && wire_varint(&f, &b) && wire_take(&f, b, &data));
            SCHECK(qin_put(&p->crypto[level], a, data));
        } else if (type >= 8 && type <= 15) {
            wts_stream_frame(p, type, &f);
        } else if (type == 4 || type == 5) {
            wts_gave_up(p, type == 5, &f);
        } else if (type >= 0x10 && type <= 0x19) {
            wts_limit(p, type, &f);
        } else if (type == 0x1c || type == 0x1d) {
            p->gone = true;
            return;
        } else if (type == 0x30 || type == 0x31) {
            wts_echo(p, type, &f);
        } else
            SCHECK(type == 0 || type == 1);
    }
}

/**
 * Take a datagram of a client.
 * @param p (WtsPeer*)
 * @param d (u8*)
 * @param n (size_t)
 * @return (void)
 */
static void wts_take(WtsPeer* p, u8* d, size_t n) {
    QuicHead h;
    while (n && !p->gone && quic_head(str_n((char*)d, n), 8, &h)) {
        int level = h.type == QP_INITIAL ? 0 : h.type == QP_HANDSHAKE ? 1 : 2;
        u64 pn;
        Str frames;
        size_t end = h.end;
        if ((h.type == QP_INITIAL || h.type == QP_HANDSHAKE || h.type == QP_SHORT) &&
            p->rx[level].aead) {
            u64 next = p->got[level].n ? p->got[level].p[p->got[level].n - 1].hi : 0;
            if (quic_unprotect(&p->rx[level], d, &h, next, &pn, &frames) &&
                !ranges_has(&p->got[level], pn)) {
                ranges_add(&p->got[level], pn, pn + 1);
                wts_frames(p, level, frames);
                int r = SSL_do_handshake(p->ssl);
                p->shook |= r == 1;
            }
        }
        d += end;
        n -= end;
    }
}

/**
 * Acknowledge, go on with the handshake and the streams, and send again what was lost.
 * @param p (WtsPeer*)
 * @return (void)
 */
static void wts_turn(WtsPeer* p) {
    if (p->gone)
        return;
    for (int level = 0; level < WTS_LEVELS; level++) {
        while (p->tx[level].aead && p->hello_sent[level] < p->hello[level].n) {
            size_t at = p->hello_sent[level], n = MIN(p->hello[level].n - at, (size_t)WTS_PIECE);
            Buf o = {0};
            wts_put(&o, (u64[]){6, at, n}, 3);
            buf_put(&o, p->hello[level].p + at, n);
            wts_reliable(p, level, buf_str(&o));
            buf_free(&o);
            p->hello_sent[level] += n;
        }
        if (p->owes[level] && p->tx[level].aead) {
            const QRanges* g = &p->got[level];
            QRange top       = g->p[g->n - 1];
            Buf o            = {0};
            wts_put(&o, (u64[]){2, top.hi - 1, 0, g->n - 1, top.hi - 1 - top.lo}, 5);
            for (size_t i = 1; i < g->n; i++) {
                QRange r = g->p[g->n - 1 - i];
                wts_put(&o, (u64[]){g->p[g->n - i].lo - r.hi - 1, r.hi - 1 - r.lo}, 2);
            }
            wts_packet(p, level, buf_str(&o));
            buf_free(&o);
            p->owes[level] = false;
        }
    }
    if (p->shook && !p->settled) {
        p->settled   = true;
        WtsStream* s = wts_stream(p, 3);
        Buf set      = {0};
        if (!p->v->no_sessions)
            wts_put(&set, (u64[]){0x08, 1, 0x33, 1, 0xc671706a, 4}, 6);
        put_varint(&s->out, 0);
        put_varint(&s->out, 4);
        put_varint(&s->out, set.n);
        buf_puts(&s->out, buf_str(&set));
        buf_free(&set);
        wts_reliable(p, 2, S("\x1e"));
    }
    for (; p->many && p->next_uni / 4 < p->uni_most; p->many--)
        wts_open(p, false, S("one of many"), true);
    if (p->settled)
        wts_flush(p);
    f64 now = now_ms();
    for (size_t i = 0; i < p->flight.n; i++) {
        WtsSent s = p->flight.p[i];
        if (now - s.at < WTS_AGAIN)
            continue;
        vec_remove(&p->flight, i--);
        s.at = now;
        s.pn = p->pn[s.level];
        wts_packet(p, s.level, buf_str(&s.frames));
        vec_push(&p->flight, s);
        break;
    }
}

/**
 * Serve until wts_stop.
 * @param arg (void*) WtSrv
 * @return (void*)
 */
static void* wts_main(void* arg) {
    WtSrv* v = arg;
    while (!atomic_load(&v->stop)) {
        atomic_store(&v->parked, atomic_load(&v->held));
        if (atomic_load(&v->parked)) {
            poll(NULL, 0, 1);
            continue;
        }
        struct pollfd pf = {v->fd, POLLIN, 0};
        poll(&pf, 1, 2);
        for (int k = 0; k < 256; k++) {
            u8 d[2048];
            struct sockaddr_in from;
            socklen_t fn = sizeof from;
            ssize_t n    = recvfrom(v->fd, d, sizeof d, 0, (struct sockaddr*)&from, &fn);
            if (n < 0)
                break;
            WtsPeer* p = NULL;
            for (int i = 0; i < WTS_PEERS && !p; i++)
                if (v->peers[i] && v->peers[i]->from.sin_port == from.sin_port)
                    p = v->peers[i];
            QuicHead h;
            if (!p && quic_head(str_n((char*)d, (size_t)n), 8, &h) && h.type == QP_INITIAL &&
                h.dcid.n >= 8 && n >= 1200)
                p = wts_accept(v, &h, &from);
            if (p)
                wts_take(p, d, (size_t)n);
        }
        for (int i = 0; i < WTS_PEERS; i++)
            if (v->peers[i])
                wts_turn(v->peers[i]);
    }
    OPENSSL_thread_stop();
    return NULL;
}

/**
 * Start a server for WebTransport on a UDP port of the loopback.
 * @param v (WtSrv*)
 * @param c (const Cert*)
 * @return (void)
 */
__attribute__((unused)) static void wts_start(WtSrv* v, const Cert* c) {
    *v     = (WtSrv){0};
    v->fd  = udp_socket(&v->port);
    v->ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_set_min_proto_version(v->ctx, TLS1_3_VERSION);
    SSL_CTX_use_certificate(v->ctx, c->x);
    SSL_CTX_use_PrivateKey(v->ctx, c->key);
    SSL_CTX_set_alpn_select_cb(v->ctx, pick_alpn, "h3");
    pthread_create(&v->t, NULL, wts_main, v);
}

/**
 * Stop the server and free its connections.
 * @param v (WtSrv*)
 * @return (void)
 */
__attribute__((unused)) static void wts_stop(WtSrv* v) {
    atomic_store(&v->stop, 1);
    pthread_join(v->t, NULL);
    for (int i = 0; i < WTS_PEERS; i++) {
        WtsPeer* p = v->peers[i];
        if (!p)
            continue;
        for (size_t k = 0; k < p->streams.n; k++) {
            WtsStream* s = p->streams.p[k];
            qin_free(&s->in);
            buf_free(&s->got);
            buf_free(&s->out);
            free(s);
        }
        for (size_t k = 0; k < p->flight.n; k++)
            buf_free(&p->flight.p[k].frames);
        for (int k = 0; k < WTS_LEVELS; k++) {
            quic_keys_free(&p->rx[k]);
            quic_keys_free(&p->tx[k]);
            qin_free(&p->crypto[k]);
            buf_free(&p->hello[k]);
            vec_free(&p->got[k]);
        }
        vec_free(&p->streams);
        vec_free(&p->flight);
        buf_free(&p->params);
        buf_free(&p->record);
        SSL_free(p->ssl);
        free(p);
    }
    SSL_CTX_free(v->ctx);
    close(v->fd);
}
#endif
