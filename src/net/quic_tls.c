#include "quic.h"
#include <openssl/core_dispatch.h>
#include <openssl/err.h>
#include <stdio.h>

/**
 * Return the space whose packets carry the messages of a level.
 * @param level (int) QK_*
 * @return (QuicSpaceId)
 */
static QuicSpaceId space_of(int level) {
    return level == QK_APP ? QS_APP : level == QK_HANDSHAKE ? QS_HANDSHAKE : QS_INITIAL;
}

/**
 * Take a message that is to go out (crypto_send of OpenSSL).
 * @param s (SSL*)
 * @param p (const unsigned char*)
 * @param n (size_t)
 * @param used (size_t*)
 * @param arg (void*) Quic
 * @return (int)
 */
static int on_send(SSL* s, const unsigned char* p, size_t n, size_t* used, void* arg) {
    Quic* q = arg;
    buf_put(&q->space[space_of(q->write_level)].out.b, p, n);
    *used = n;
    return 1;
}

/**
 * Hand over the next bytes that came in (crypto_recv_rcd).
 * @param s (SSL*)
 * @param p (const unsigned char**)
 * @param n (size_t*) 0 when there are none yet
 * @param arg (void*) Quic
 * @return (int)
 */
static int on_recv(SSL* s, const unsigned char** p, size_t* n, void* arg) {
    Quic* q       = arg;
    QuicSpace* sp = &q->space[space_of(q->read_level)];
    Str data;
    sp->record.n = 0;
    if (qin_next(&sp->in, &data)) {
        buf_puts(&sp->record, data);
        str_free(&data);
    }
    *p = (const u8*)sp->record.p;
    *n = sp->record.n;
    return 1;
}

/**
 * Let go of what on_recv gave (crypto_release_rcd); the buffer is used again.
 * @param s (SSL*)
 * @param n (size_t)
 * @param arg (void*)
 * @return (int)
 */
static int on_release(SSL* s, size_t n, void* arg) { return 1; }

/**
 * Take the secret of a level (yield_secret).
 * @param s (SSL*)
 * @param level (uint32_t)
 * @param out (int) for what we send
 * @param secret (const unsigned char*)
 * @param n (size_t)
 * @param arg (void*) Quic
 * @return (int)
 */
static int on_secret(SSL* s, uint32_t level, int out, const unsigned char* secret, size_t n,
                     void* arg) {
    Quic* q                  = arg;
    static const u8 levels[] = {QK_INITIAL, QK_EARLY, QK_HANDSHAKE, QK_APP};
    const SSL_CIPHER* c      = SSL_get_pending_cipher(s);
    const SSL_SESSION* sess  = SSL_get0_session(s);
    if (level >= ARRAY_LEN(levels))
        return 0;
    int k = levels[level];
    if (k == QK_EARLY)
        c = sess ? SSL_SESSION_get0_cipher(sess) : NULL;
    if (!c)
        c = SSL_get_current_cipher(s);
    if (!c || !quic_keys_set(out ? &q->tx[k] : &q->rx[k], SSL_CIPHER_get_protocol_id(c),
                             str_n((const char*)secret, n), out))
        return 0;
    if (out)
        q->write_level = k;
    else
        q->read_level = k;
    return 1;
}

/**
 * Take the parameters of the server (got_transport_params).
 * @param s (SSL*)
 * @param p (const unsigned char*)
 * @param n (size_t)
 * @param arg (void*) Quic
 * @return (int)
 */
static int on_params(SSL* s, const unsigned char* p, size_t n, void* arg) {
    return quic_take_params(arg, str_n((const char*)p, n));
}

/**
 * Note what TLS has to complain of (alert).
 * @param s (SSL*)
 * @param code (unsigned char)
 * @param arg (void*) Quic
 * @return (int)
 */
static int on_alert(SSL* s, unsigned char code, void* arg) {
    ((Quic*)arg)->alert = code;
    return 1;
}

/**
 * Read a parameter that is a number.
 * @param v (Str)
 * @param out (u64*)
 * @return (bool)
 */
static bool number(Str v, u64* out) { return wire_varint(&v, out) && !v.n; }

/**
 * Keep an id that a server gave with its preferred address; the address itself we do not use.
 * @param q (Quic*)
 * @param v (Str)
 * @return (bool)
 */
static bool preferred(Quic* q, Str v) {
    Str skip, n, id, token;
    if (!wire_take(&v, 24, &skip) || !wire_take(&v, 1, &n) || !wire_take(&v, (u8)n.p[0], &id) ||
        !wire_take(&v, 16, &token) || !id.n || id.n > QUIC_CID_MAX)
        return false;
    PeerCid c = {.seq = 1, .id = str_own(id), .has_token = true};
    memcpy(c.token, token.p, 16);
    vec_push(&q->cids, c);
    return true;
}

typedef struct Echo {
    Str first, own, retry;
    bool has_first, has_own, has_retry;
} Echo;

/**
 * Take one parameter of the server.
 * @param q (Quic*)
 * @param id (u64)
 * @param v (Str)
 * @param e (Echo*)
 * @return (bool) false when it is not allowed
 */
static bool take_param(Quic* q, u64 id, Str v, Echo* e) {
    u64 n;
    switch (id) {
    case 0x00:
        e->first     = v;
        e->has_first = true;
        return true;
    case 0x0f:
        e->own     = v;
        e->has_own = true;
        return true;
    case 0x10:
        e->retry     = v;
        e->has_retry = true;
        return true;
    case 0x02:
        if (v.n != 16)
            return false;
        memcpy(q->cids.p[0].token, v.p, 16);
        q->cids.p[0].has_token = true;
        return true;
    case 0x0c:
        q->may_move = false;
        return !v.n;
    case 0x0d:
        return preferred(q, v);
    default:
        break;
    }
    if (id == 0x20)
        return number(v, &q->peer_datagram);
    if (id > 0x0e || !id)
        return true;
    if (!number(v, &n))
        return false;
    switch (id) {
    case 0x01:
        q->idle_ms = n ? MIN(q->idle_ms, (f64)n) : q->idle_ms;
        break;
    case 0x03:
        return n >= 1200;
    case 0x04:
        q->said.data = n;
        break;
    case 0x05:
        q->said.bidi_theirs = n;
        break;
    case 0x06:
        q->said.bidi_data = n;
        break;
    case 0x07:
        q->said.uni_data = n;
        break;
    case 0x08:
        q->said.bidi = n;
        return n <= (u64)1 << 60;
    case 0x09:
        q->said.uni = n;
        return n <= (u64)1 << 60;
    case 0x0a:
        q->ack_exp = n;
        return n <= 20;
    case 0x0b:
        q->ack_delay = (f64)n;
        return n < 1 << 14;
    case 0x0e:
        return n >= 2;
    default:
        break;
    }
    return true;
}

/**
 * Take the transport parameters of the server (RFC 9000, 7.3 and 18).
 * @param q (Quic*)
 * @param p (Str)
 * @return (bool) false when they are malformed or those of another handshake
 */
bool quic_take_params(Quic* q, Str p) {
    Echo e   = {0};
    u64 seen = 0;
    while (p.n) {
        u64 id, n;
        Str v;
        if (!wire_varint(&p, &id) || !wire_varint(&p, &n) || !wire_take(&p, n, &v) ||
            (id < 64 && (seen >> id & 1)) || !take_param(q, id, v, &e))
            return false;
        seen |= id < 64 ? (u64)1 << id : 0;
    }
    q->peer = (QuicLimits){.data        = MAX(q->peer.data, q->said.data),
                           .bidi_data   = MAX(q->peer.bidi_data, q->said.bidi_data),
                           .uni_data    = MAX(q->peer.uni_data, q->said.uni_data),
                           .bidi        = MAX(q->peer.bidi, q->said.bidi),
                           .uni         = MAX(q->peer.uni, q->said.uni),
                           .bidi_theirs = q->said.bidi_theirs};
    for (size_t i = 0; i < q->streams.n; i++) {
        QuicStream* s = q->streams.p[i];
        s->tx_max     = MAX(s->tx_max, s->id & 2 ? q->peer.uni_data : q->peer.bidi_data);
    }
    q->params_ok = e.has_first && str_eq(e.first, q->first_dcid) && e.has_own &&
                   str_eq(e.own, q->cids.p[0].id) && e.has_retry == q->retried &&
                   (!q->retried || str_eq(e.retry, q->retry_scid));
    return q->params_ok;
}

/**
 * Go by the limits of this handshake alone, as the server did not take what was sent ahead of it
 * (RFC 9000, 7.4.1).
 * @param q (Quic*)
 * @return (bool) false when what is open or was sent already goes beyond them
 */
bool quic_forget_early(Quic* q) {
    bool fits = q->next_bidi / 4 <= q->said.bidi && q->next_uni / 4 <= q->said.uni &&
                q->tx_sent <= q->said.data;
    q->peer   = q->said;
    for (size_t i = 0; i < q->streams.n; i++) {
        QuicStream* s = q->streams.p[i];
        s->tx_max     = s->id & 2 ? q->said.uni_data : q->said.bidi_data;
        fits &= s->out.next <= s->tx_max;
    }
    return fits;
}

/**
 * Begin the handshake: the ClientHello is ready to be sent afterwards.
 * @param q (Quic*)
 * @param err (const char**)
 * @return (bool)
 */
bool quic_tls_start(Quic* q, const char** err) {
    static const OSSL_DISPATCH calls[] = {
        {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_SEND, (void (*)(void))on_send},
        {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RECV_RCD, (void (*)(void))on_recv},
        {OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RELEASE_RCD, (void (*)(void))on_release},
        {OSSL_FUNC_SSL_QUIC_TLS_YIELD_SECRET, (void (*)(void))on_secret},
        {OSSL_FUNC_SSL_QUIC_TLS_GOT_TRANSPORT_PARAMS, (void (*)(void))on_params},
        {OSSL_FUNC_SSL_QUIC_TLS_ALERT, (void (*)(void))on_alert},
        {0, NULL}};
    Conn* c = q->c;
    if (!conn_tls_setup(c, err))
        return false;
    quic_params(&q->params);
    if (SSL_set_quic_tls_cbs(c->ssl, calls, q) != 1 ||
        SSL_set_quic_tls_transport_params(c->ssl, (const u8*)q->params.p, q->params.n) != 1) {
        *err = "tls: this build of OpenSSL lacks QUIC";
        return false;
    }
    SSL_SESSION* old = SSL_get0_session(c->ssl);
    if (old && SSL_SESSION_get_max_early_data(old) && c->g->h3_limits.bidi && !c->g->wt) {
        q->peer       = c->g->h3_limits;
        q->early_open = SSL_set_max_early_data(c->ssl, UINT32_MAX) == 1 &&
                        SSL_set_quic_tls_early_data_enabled(c->ssl, 1) == 1;
    }
    return true;
}

/**
 * Give TLS what has come in, and take what it says.
 * @param q (Quic*)
 * @return (bool) false when the connection is gone
 */
bool quic_tls_run(Quic* q) {
    Conn* c = q->c;
    if (q->shook) {
        ERR_clear_error();
        os_net_error_clear();
        int r = SSL_read(c->ssl, NULL, 0), e = SSL_get_error(c->ssl, r);
        ERR_clear_error();
        if (r > 0 || e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE || e == SSL_ERROR_NONE)
            return true;
        quic_abort(c, 0x100 + (u64)MAX(q->alert, 0), false, "tls: bad message after the handshake");
        return false;
    }
    int r = conn_tls_handshake(c, q->err, sizeof q->err);
    if (!r)
        return true;
    if (r < 0) {
        if (c->again) {
            quic_say_close(q, 0x100 + (u64)MAX(q->alert, 0), false);
            c->dead = c->net->pump = true;
            if (c->h3)
                h3_close(c, q->err);
        } else
            quic_abort(c, 0x100 + (u64)MAX(q->alert, 0), false, q->err);
        return false;
    }
    const u8* p;
    unsigned n;
    SSL_get0_alpn_selected(c->ssl, &p, &n);
    if (n != 2 || memcmp(p, "h3", 2) || !q->params_ok) {
        quic_abort(c, 0x100 + SSL_AD_NO_APPLICATION_PROTOCOL, false, "http: no HTTP/3 there");
        return false;
    }
    const bool taken = SSL_get_early_data_status(c->ssl) == SSL_EARLY_DATA_ACCEPTED;
    const bool fits  = taken || quic_forget_early(q);
    quic_early_limits(c, &c->g->h3_limits);
    if (!fits) {
        quic_abort(c, 0, false, "http: the server allows less than it did");
        return false;
    }
    q->shook         = true;
    q->early_refused = q->early_open && !taken;
    return true;
}
