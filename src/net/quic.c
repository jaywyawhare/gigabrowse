#include "quic.h"
#include <errno.h>
#include <openssl/rand.h>

enum {
    QE_NONE        = 0,
    QE_INTERNAL    = 1,
    QE_FLOW        = 3,
    QE_STREAMS     = 4,
    QE_STATE       = 5,
    QE_FINAL_SIZE  = 6,
    QE_FRAME       = 7,
    QE_CIDS        = 9,
    QE_VIOLATION   = 10,
    QE_CRYPTO_ROOM = 13,
    MAX_PARKED     = 16,
    MAX_GOT_RANGES = 64,
    MAX_CRYPTO     = 256 * 1024,
    MAX_BATCH      = 512,
    MAX_CIDS       = 2,
    MAX_RETIRE     = 64,
    MAX_PEER_UNI   = 103,
    MAX_PEER_BIDI  = 100,
    MAX_DATAGRAMS  = 256,
    MAX_TOKEN      = 512,
    DATAGRAM       = 2048
};

#define RTT_START_MS 100.0
#define IDLE_MS 30000.0
#define EARLY_WAIT_MS 3000.0
#define PING_MS 15000.0
#define ACK_WAIT_MS 25.0
#define NO_END (VARINT_MAX + 1)

/**
 * Open a socket for datagrams to an address.
 * @param q (Quic*)
 * @param a (const OsAddr*)
 * @return (int) -1 when there is no way there
 */
static int open_socket(Quic* q, const OsAddr* a) {
    int s = os_connect_udp(a, &q->c->last_errno);
    if (s >= 0)
        os_loop_add(q->c->net->loop, s, q->c);
    return s;
}

/**
 * Close a socket of a connection.
 * @param q (Quic*)
 * @param s (int*) -1 afterwards; -1 is allowed
 * @return (void)
 */
void quic_shut(Quic* q, int* s) {
    if (*s < 0)
        return;
    os_loop_remove(q->c->net->loop, *s);
    os_sock_close(*s);
    *s = -1;
}

/**
 * Take the next address of the server for which there is a way.
 * @param q (Quic*)
 * @return (bool)
 */
static bool next_address(Quic* q) {
    Conn* c = q->c;
    quic_shut(q, &c->fd);
    while (c->fd < 0 && c->next_addr < c->naddrs)
        c->fd = open_socket(q, &c->addrs[c->next_addr++]);
    c->v6 = c->fd >= 0 && c->addrs[c->next_addr - 1].v6;
    return c->fd >= 0;
}

/**
 * Deal with a network that has no way to the server: another address, or the end.
 * @param q (Quic*)
 * @return (void)
 */
void quic_gone(Quic* q) {
    if (q->c->dead)
        return;
    if (!q->heard && next_address(q)) {
        quic_resend_all(q, false);
        return;
    }
    if (q->confirmed && q->new_fd < 0)
        quic_move(q);
    if (!q->confirmed || (q->new_fd < 0 && !h3_answered(q->c)))
        conn_fail(q->c, "connect: address unreachable");
}

/**
 * Begin to move to a new socket, which has the address that the system now uses.
 * @param q (Quic*)
 * @return (void)
 */
void quic_move(Quic* q) {
    Conn* c = q->c;
    if (!q->confirmed || !q->may_move || q->new_fd >= 0 || q->cids.n < 2 || !c->next_addr)
        return;
    q->new_fd = open_socket(q, &c->addrs[c->next_addr - 1]);
    if (q->new_fd < 0)
        return;
    RAND_bytes(q->challenge, sizeof q->challenge);
    q->challenges   = 0;
    q->challenge_at = 0;
    c->net->pump    = true;
}

/**
 * Forget an id of the server and tell it so.
 * @param q (Quic*)
 * @param i (size_t)
 * @return (void)
 */
void quic_cid_drop(Quic* q, size_t i) {
    if (q->retire.n < MAX_RETIRE)
        vec_push(&q->retire, q->cids.p[i].seq);
    str_free(&q->cids.p[i].id);
    vec_remove(&q->cids, i);
}

/**
 * Go over to the path that has just been proved to work.
 * @param q (Quic*)
 * @return (void)
 */
void quic_moved(Quic* q) {
    quic_shut(q, &q->c->fd);
    q->c->fd  = q->new_fd;
    q->new_fd = -1;
    quic_cid_drop(q, 0);
    quic_resend_all(q, false);
    q->cwnd        = 10 * QUIC_MTU;
    q->ssthresh    = UINT64_MAX;
    q->srtt        = RTT_START_MS;
    q->rttvar      = RTT_START_MS / 2;
    q->min_rtt     = 0;
    q->recovery_at = 0;
    q->ptos        = 0;
    q->ping        = true;
    LOGI("net", STR_FMT ": moved to another path", STR_ARG(q->c->g->host));
}

/**
 * Begin a connection to the first of the addresses in c.
 * @param c (Conn*)
 * @return (void)
 */
void quic_connect(Conn* c) {
    Quic* q = c->q = xcalloc(1, sizeof *q);
    u8 id[8];
    const char* err = "tls: out of resources";
    f64 now         = now_ms();
    *q              = (Quic){.c         = c,
                             .new_fd    = -1,
                             .alert     = -1,
                             .may_move  = true,
                             .idle_ms   = IDLE_MS,
                             .idle_at   = now,
                             .heard_at  = now,
                             .ack_exp   = 3,
                             .ack_delay = ACK_WAIT_MS,
                             .rx_max    = QUIC_CONN_WIN,
                             .cwnd      = 10 * QUIC_MTU,
                             .ssthresh  = UINT64_MAX,
                             .srtt      = RTT_START_MS,
                             .rttvar    = RTT_START_MS / 2,
                             .next_uni  = 2,
                             .let_uni   = MAX_PEER_UNI,
                             .let_bidi  = c->g->wt ? MAX_PEER_BIDI : 0};
    for (int i = 0; i < QS_COUNT; i++) {
        QuicSpace* sp     = &q->space[i];
        sp->next_pn       = 1;
        sp->largest_acked = -1;
        sp->loss_at = sp->ack_at = INFINITY;
        sp->last_sent            = now;
    }
    RAND_bytes(id, sizeof id);
    q->first_dcid = str_own(str_n((char*)id, sizeof id));
    vec_push(&q->cids, (PeerCid){.id = str_own(q->first_dcid)});
    if (!next_address(q)) {
        conn_fail(c, "connect: address unreachable");
        return;
    }
    c->st = CS_TLS;
    if (!quic_keys_initial(&q->tx[QK_INITIAL], q->first_dcid, false, true) ||
        !quic_keys_initial(&q->rx[QK_INITIAL], q->first_dcid, true, false) ||
        !quic_tls_start(q, &err)) {
        conn_fail(c, err);
        return;
    }
    if (!quic_tls_run(q))
        return;
    if (q->early_open && q->tx[QK_EARLY].aead) {
        c->deadline = now + EARLY_WAIT_MS;
        LOGI("net", STR_FMT ": requests go out with the first packets", STR_ARG(c->g->host));
        h3_open(c);
    } else
        q->early_open = false;
    quic_send(q);
}

/**
 * Free a stream.
 * @param s (QuicStream*)
 * @return (void)
 */
static void stream_free(QuicStream* s) {
    qout_free(&s->out);
    qin_free(&s->in);
    free(s);
}

/**
 * Free the state of a connection; its sockets except the one in the Conn are closed.
 * @param q (Quic*) NULL is allowed
 * @param say_goodbye (bool)
 * @return (void)
 */
void quic_free(Quic* q, bool say_goodbye) {
    if (!q)
        return;
    if (say_goodbye)
        quic_say_close(q, 0x100, true);
    quic_shut(q, &q->new_fd);
    for (int i = 0; i < QS_COUNT; i++) {
        quic_drop_space(q, (QuicSpaceId)i);
        buf_free(&q->space[i].record);
    }
    q->rx_next.mask = q->rx_old.mask = NULL;
    quic_keys_free(&q->rx_next);
    quic_keys_free(&q->rx_old);
    for (int i = 0; i < QK_COUNT; i++) {
        quic_keys_free(&q->rx[i]);
        quic_keys_free(&q->tx[i]);
    }
    for (size_t i = 0; i < q->streams.n; i++)
        stream_free(q->streams.p[i]);
    for (size_t i = 0; i < q->cids.n; i++)
        str_free(&q->cids.p[i].id);
    for (size_t i = 0; i < q->parked.n; i++)
        str_free(&q->parked.p[i]);
    for (size_t i = 0; i < q->datagrams.n; i++)
        str_free(&q->datagrams.p[i]);
    vec_free(&q->datagrams);
    vec_free(&q->streams);
    vec_free(&q->cids);
    vec_free(&q->parked);
    vec_free(&q->retire);
    str_free(&q->first_dcid);
    str_free(&q->retry_scid);
    str_free(&q->token);
    buf_free(&q->params);
    buf_free(&q->pkt);
    free(q);
}

/**
 * Tell the server what is wrong, and fail the connection.
 * @param c (Conn*)
 * @param code (u64)
 * @param app (bool) a code of HTTP/3
 * @param why (const char*)
 * @return (void)
 */
void quic_abort(Conn* c, u64 code, bool app, const char* why) {
    if (c->dead)
        return;
    quic_say_close(c->q, code, app);
    conn_fail(c, why);
}

/**
 * Return the stream with an id, NULL when it is over.
 * @param q (Quic*)
 * @param id (u64)
 * @return (QuicStream*)
 */
QuicStream* quic_find(Quic* q, u64 id) {
    for (size_t i = q->streams.n; i-- > 0;)
        if (q->streams.p[i]->id == id)
            return q->streams.p[i];
    return NULL;
}

/**
 * Make a stream.
 * @param q (Quic*)
 * @param id (u64)
 * @return (QuicStream*)
 */
static QuicStream* stream_add(Quic* q, u64 id) {
    QuicStream* s = xcalloc(1, sizeof *s);
    *s            = (QuicStream){.id = id, .rx_max = QUIC_STREAM_WIN, .rx_final = NO_END};
    vec_push(&q->streams, s);
    return s;
}

/**
 * Tell whether the server lets us open another stream for a request.
 * @param c (const Conn*)
 * @return (bool)
 */
bool quic_can_open(const Conn* c) { return c->q->next_bidi / 4 < c->q->peer.bidi; }

/**
 * Open a stream.
 * @param c (Conn*)
 * @param uni (bool) one that only we write to
 * @return (QuicStream*) NULL when the server allows no more
 */
QuicStream* quic_stream_new(Conn* c, bool uni) {
    Quic* q  = c->q;
    u64* id  = uni ? &q->next_uni : &q->next_bidi;
    u64 most = uni ? q->peer.uni : q->peer.bidi;
    if (*id / 4 >= most)
        return NULL;
    QuicStream* s = stream_add(q, *id);
    *id += 4;
    s->tx_max  = uni ? q->peer.uni_data : q->peer.bidi_data;
    s->rx_done = uni;
    s->urgency = 3;
    return s;
}

/**
 * Give up sending on a stream.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param code (u64)
 * @return (void)
 */
void quic_reset(Conn* c, QuicStream* s, u64 code) {
    if (s->out.fin_acked || s->reset || (s->id & 3) == 3)
        return;
    s->code  = code;
    s->reset = s->tell_reset = true;
    s->out.lost.n            = 0;
    c->net->pump             = true;
}

/**
 * Ask the server to send no more on a stream.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param code (u64)
 * @return (void)
 */
void quic_stop(Conn* c, QuicStream* s, u64 code) {
    if (s->rx_done || s->stop)
        return;
    s->stop_code = code;
    s->stop = s->tell_stop = true;
    c->net->pump           = true;
}

/**
 * Leave a stream: nothing more is sent on it, nor wanted from it.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param code (u64)
 * @return (void)
 */
void quic_abandon(Conn* c, QuicStream* s, u64 code) {
    s->ud = NULL;
    quic_reset(c, s, code);
    quic_stop(c, s, code);
    c->net->pump = true;
}

/**
 * Free the streams that are over in both directions; a session's server may then open more.
 * @param q (Quic*)
 * @return (bool) true: there is a new limit to tell
 */
static bool sweep(Quic* q) {
    bool raised = false;
    for (size_t i = q->streams.n; i-- > 0;) {
        QuicStream* s = q->streams.p[i];
        bool sent     = s->out.fin_acked || (s->id & 3) == 3;
        if (s->ud || !sent || !s->rx_done)
            continue;
        if ((s->id & 1) && q->c->g->wt) {
            bool uni = s->id & 2;
            (*(uni ? &q->let_uni : &q->let_bidi))++;
            *(uni ? &q->tell_uni : &q->tell_bidi) = raised = true;
        }
        stream_free(s);
        vec_remove(&q->streams, i);
    }
    return raised;
}

/**
 * Tell the server that it may send more, once a good part of its room is used up.
 * @param q (Quic*)
 * @param s (QuicStream*)
 * @return (void)
 */
static void credit(Quic* q, QuicStream* s) {
    if (q->rx_max - q->rx_used < QUIC_CONN_WIN * 3 / 4) {
        q->rx_max   = q->rx_used + QUIC_CONN_WIN;
        q->tell_max = true;
    }
    if (s->paused || s->rx_final != NO_END || s->stop ||
        s->rx_max - (s->in.off - s->held) >= QUIC_STREAM_WIN * 3 / 4)
        return;
    s->rx_max   = s->in.off - s->held + QUIC_STREAM_WIN;
    s->tell_max = true;
}

/**
 * Stop or resume giving a stream room.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param pause (bool)
 * @return (void)
 */
void quic_pause(Conn* c, QuicStream* s, bool pause) {
    s->paused = pause;
    credit(c->q, s);
}

/**
 * Count bytes of a stream as not yet used, though they were as they came.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param n (u64)
 * @return (void)
 */
void quic_hold(Conn* c, QuicStream* s, u64 n) {
    s->held += n;
    c->q->rx_used -= n;
}

/**
 * Give the server room for bytes of a stream that have now been used.
 * @param c (Conn*)
 * @param s (QuicStream*)
 * @param n (u64)
 * @return (void)
 */
void quic_consumed(Conn* c, QuicStream* s, u64 n) {
    n = MIN(n, s->held);
    s->held -= n;
    c->q->rx_used += n;
    credit(c->q, s);
    c->net->pump = true;
}

/**
 * Return how long a datagram may be.
 * @param c (const Conn*)
 * @return (size_t) 0: the server takes none
 */
size_t quic_datagram_room(const Conn* c) {
    const Quic* q = c->q;
    size_t head   = 1 + q->cids.p[0].id.n + 4 + QUIC_TAG + 3;
    u64 most      = q->peer_datagram > 3 ? q->peer_datagram - 3 : 0;
    return (size_t)MIN(most, (u64)(QUIC_MTU - head));
}

/**
 * Queue a datagram, which is sent once and may be lost; the oldest goes when too many wait.
 * @param c (Conn*)
 * @param data (Str)
 * @return (void)
 */
void quic_datagram(Conn* c, Str data) {
    Quic* q = c->q;
    if (data.n > quic_datagram_room(c))
        return;
    if (q->datagrams.n >= MAX_DATAGRAMS) {
        q->count.datagrams_expired++;
        str_free(&q->datagrams.p[0]);
        vec_remove(&q->datagrams, 0);
    }
    vec_push(&q->datagrams, str_own(data));
    c->net->pump = true;
}

/**
 * Tell whether the server has not finished the handshake: whatever is sent could be a repetition.
 * @param c (const Conn*)
 * @return (bool)
 */
bool quic_early(const Conn* c) { return !c->q->shook; }

/**
 * Tell whether the server has answered at all.
 * @param c (const Conn*)
 * @return (bool)
 */
bool quic_heard(const Conn* c) { return c->q->heard; }

/**
 * Return the limits that the server set at the start.
 * @param c (const Conn*)
 * @param out (QuicLimits*)
 * @return (void)
 */
void quic_early_limits(const Conn* c, QuicLimits* out) { *out = c->q->peer; }

/**
 * Hand a piece of a stream over to HTTP/3 or its session, or drop it when nobody wants it any more.
 * @param q (Quic*)
 * @param s (QuicStream*)
 * @param data (Str)
 * @return (void)
 */
static void hand_over(Quic* q, QuicStream* s, Str data) {
    bool end = s->rx_final == s->in.off;
    if (s->wt)
        s->held += data.n;
    else
        q->rx_used += data.n;
    credit(q, s);
    if (end)
        s->rx_done = true;
    if (s->wt)
        wt_data(q->c, s, data, end);
    else if (s->ud || (s->id & 1))
        h3_data(q->c, s, data, end);
}

/**
 * Find the stream a frame of the server is about, opening one of its own when it is new.
 * @param q (Quic*)
 * @param id (u64)
 * @param to_us (bool) the frame is about data for us
 * @param s (QuicStream**) NULL when the stream is over
 * @return (bool) false when there can be no such stream: the connection has been failed
 */
static bool stream_of(Quic* q, u64 id, bool to_us, QuicStream** s) {
    bool ours = !(id & 1), uni = id & 2;
    *s = quic_find(q, id);
    if (uni && ours == to_us) {
        quic_abort(q->c, QE_STATE, false, "quic: frame for the wrong side of a stream");
        return false;
    }
    if (*s)
        return true;
    if (ours) {
        if (id < (uni ? q->next_uni : q->next_bidi))
            return true;
        quic_abort(q->c, QE_STATE, false, "quic: frame for a stream that was not opened");
        return false;
    }
    if (id / 4 >= (uni ? q->let_uni : q->let_bidi)) {
        quic_abort(q->c, uni || q->let_bidi ? QE_STREAMS : QE_STATE, false,
                   "quic: a stream too many");
        return false;
    }
    u64* seen = uni ? &q->peer_uni : &q->peer_bidi;
    for (u64 next = *seen; next <= id / 4; next++) {
        *s           = stream_add(q, next * 4 + (uni ? 3 : 1));
        (*s)->tx_max = uni ? 0 : q->peer.bidi_theirs;
    }
    *seen = MAX(*seen, id / 4 + 1);
    return true;
}

/**
 * Check where a piece of a stream ends against the limits, and count it.
 * @param q (Quic*)
 * @param s (QuicStream*)
 * @param end (u64)
 * @param fin (bool)
 * @return (bool) false when the connection has been failed
 */
static bool within(Quic* q, QuicStream* s, u64 end, bool fin) {
    if ((s->rx_final != NO_END && (end > s->rx_final || (fin && end != s->rx_final))) ||
        (fin && end < s->in.high)) {
        quic_abort(q->c, QE_FINAL_SIZE, false, "quic: a stream changed its length");
        return false;
    }
    if (end > s->in.high)
        q->rx_high += end - s->in.high;
    if (end > s->rx_max || q->rx_high > q->rx_max) {
        quic_abort(q->c, QE_FLOW, false, "quic: flow control violated");
        return false;
    }
    if (fin)
        s->rx_final = end;
    return true;
}

/**
 * Handle a STREAM frame.
 * @param q (Quic*)
 * @param type (u64)
 * @param p (Str*)
 * @return (bool) false when it is malformed
 */
static bool on_stream(Quic* q, u64 type, Str* p) {
    u64 id, off = 0, n;
    Str data;
    QuicStream* s;
    if (!wire_varint(p, &id) || ((type & 4) && !wire_varint(p, &off)))
        return false;
    n = p->n;
    if (((type & 2) && !wire_varint(p, &n)) || !wire_take(p, n, &data) || off + n > VARINT_MAX)
        return false;
    if (!stream_of(q, id, true, &s) || !s || !within(q, s, off + n, type & 1) || s->rx_done)
        return true;
    if (off == s->in.off && !s->in.segs.n) {
        s->in.high = MAX(s->in.high, off + n);
        s->in.off += n;
        if (n || s->rx_final == s->in.off)
            hand_over(q, s, data);
        return true;
    }
    if (!qin_put(&s->in, off, data)) {
        quic_abort(q->c, QE_INTERNAL, false, "quic: a stream in too many pieces");
        return true;
    }
    while (!q->c->dead && qin_next(&s->in, &data)) {
        hand_over(q, s, data);
        str_free(&data);
    }
    if (!q->c->dead && !s->rx_done && s->rx_final == s->in.off)
        hand_over(q, s, (Str){0});
    return true;
}

/**
 * Handle RESET_STREAM: the server gives up an answer.
 * @param q (Quic*)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_reset(Quic* q, Str* p) {
    u64 id, code, size;
    QuicStream* s;
    if (!wire_varint(p, &id) || !wire_varint(p, &code) || !wire_varint(p, &size))
        return false;
    if (!stream_of(q, id, true, &s) || !s || !within(q, s, size, true) || s->rx_done)
        return true;
    q->rx_used += size - s->in.off;
    s->in.high = size;
    s->rx_done = true;
    credit(q, s);
    if (s->wt)
        wt_reset(q->c, s, code);
    else if (s->ud || (s->id & 1))
        h3_reset(q->c, s, code);
    return true;
}

/**
 * Handle STOP_SENDING: the server does not want the rest of a request.
 * @param q (Quic*)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_stop(Quic* q, Str* p) {
    u64 id, code;
    QuicStream* s;
    if (!wire_varint(p, &id) || !wire_varint(p, &code))
        return false;
    if (stream_of(q, id, false, &s) && s && !s->reset && !s->out.fin_acked) {
        s->reset = s->tell_reset = true;
        s->code                  = code;
        s->out.lost.n            = 0;
        if (s->wt)
            wt_stopped(q->c, s, code);
        else if (s->id & 2)
            quic_abort(q->c, 0x104, true, "http: the server closed a stream it needs");
    }
    return true;
}

/**
 * Handle an ACK frame.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @param type (u64) 3 has counters of marked packets behind it
 * @param p (Str*)
 * @return (bool)
 */
static bool on_ack(Quic* q, QuicSpaceId id, u64 type, Str* p) {
    u64 largest, delay, count, first, gap, len, skip;
    QRanges acked = {0};
    if (!wire_varint(p, &largest) || !wire_varint(p, &delay) || !wire_varint(p, &count) ||
        !wire_varint(p, &first) || first > largest || largest >= q->space[id].next_pn ||
        count > p->n)
        return false;
    u64 lo  = largest - first;
    bool ok = true;
    ranges_add(&acked, lo, largest + 1);
    for (; ok && count; count--) {
        ok = wire_varint(p, &gap) && wire_varint(p, &len) && lo >= gap + 2 && lo - gap - 2 >= len;
        if (!ok)
            break;
        u64 hi = lo - gap - 2;
        lo     = hi - len;
        ranges_add(&acked, lo, hi + 1);
    }
    for (int i = 0; ok && type == 3 && i < 3; i++)
        ok = wire_varint(p, &skip);
    if (ok)
        quic_on_ack(q, id, largest, id == QS_APP ? (f64)(delay << q->ack_exp) / 1000 : 0, &acked);
    vec_free(&acked);
    return ok;
}

/**
 * Handle NEW_CONNECTION_ID.
 * @param q (Quic*)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_new_cid(Quic* q, Str* p) {
    u64 seq, before;
    Str n, id, token;
    if (!wire_varint(p, &seq) || !wire_varint(p, &before) || !wire_take(p, 1, &n) ||
        !wire_take(p, (u8)n.p[0], &id) || !wire_take(p, 16, &token) || !id.n ||
        id.n > QUIC_CID_MAX || before > seq)
        return false;
    q->retire_before = MAX(q->retire_before, before);
    bool known       = false;
    for (size_t i = 0; i < q->cids.n; i++)
        known |= q->cids.p[i].seq == seq;
    if (!known) {
        PeerCid c = {.seq = seq, .id = str_own(id), .has_token = true};
        memcpy(c.token, token.p, 16);
        vec_push(&q->cids, c);
    }
    for (size_t i = q->cids.n; i-- > 0;)
        if (q->cids.p[i].seq < q->retire_before) {
            if (!i)
                quic_shut(q, &q->new_fd);
            quic_cid_drop(q, i);
        }
    if (!q->cids.n || q->cids.n > MAX_CIDS || q->retire.n >= MAX_RETIRE)
        quic_abort(q->c, QE_CIDS, false, "quic: too many connection ids");
    return true;
}

/**
 * Handle the frames about paths.
 * @param q (Quic*)
 * @param fd (int) where the packet came in
 * @param answer (bool)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_path(Quic* q, int fd, bool answer, Str* p) {
    Str data;
    if (!wire_take(p, 8, &data))
        return false;
    bool fresh = fd == q->new_fd;
    if (!answer)
        quic_send_path(q, fd, q->cids.p[fresh && q->cids.n > 1 ? 1 : 0].id, 0x1b,
                       (const u8*)data.p);
    else if (q->new_fd >= 0 && q->cids.n > 1 && !memcmp(data.p, q->challenge, 8))
        quic_moved(q);
    return true;
}

/**
 * Handle CONNECTION_CLOSE.
 * @param q (Quic*)
 * @param app (bool)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_close(Quic* q, bool app, Str* p) {
    u64 code, type, n;
    Str why;
    if (!wire_varint(p, &code) || (!app && !wire_varint(p, &type)) || !wire_varint(p, &n) ||
        !wire_take(p, n, &why))
        return false;
    LOGI("net", STR_FMT ": closed by the server, code 0x%llx " STR_FMT, STR_ARG(q->c->g->host),
         (unsigned long long)code, STR_ARG(why));
    q->c->eof = true;
    conn_fail(q->c, "http: connection closed by the server");
    return true;
}

/**
 * Handle a frame that raises a limit, or says that one was hit.
 * @param q (Quic*)
 * @param type (u64)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_limit(Quic* q, u64 type, Str* p) {
    u64 id = 0, v;
    QuicStream* s;
    if (((type == 0x11 || type == 0x15) && !wire_varint(p, &id)) || !wire_varint(p, &v))
        return false;
    if (type == 0x10)
        q->peer.data = MAX(q->peer.data, v);
    else if (type == 0x11 && stream_of(q, id, false, &s) && s)
        s->tx_max = MAX(s->tx_max, v);
    else if (type == 0x12 || type == 0x13) {
        if (v > (u64)1 << 60)
            return false;
        u64* most       = type == 0x12 ? &q->peer.bidi : &q->peer.uni;
        *most           = MAX(*most, v);
        q->c->net->pump = true;
    }
    return true;
}

/**
 * Handle a CRYPTO frame.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param p (Str*)
 * @return (bool)
 */
static bool on_crypto(Quic* q, QuicSpace* sp, Str* p) {
    u64 off, n;
    Str data;
    if (!wire_varint(p, &off) || !wire_varint(p, &n) || !wire_take(p, n, &data))
        return false;
    if (off + n > sp->in.off + MAX_CRYPTO || !qin_put(&sp->in, off, data)) {
        quic_abort(q->c, QE_CRYPTO_ROOM, false, "tls: too much at once in the handshake");
        return true;
    }
    return quic_tls_run(q) || true;
}

/**
 * Note that the server has our last message of the handshake.
 * @param q (Quic*)
 * @return (void)
 */
static void on_confirmed(Quic* q) {
    if (!q->shook || q->confirmed)
        return;
    q->confirmed = true;
    quic_drop_space(q, QS_HANDSHAKE);
}

/**
 * Handle a DATAGRAM frame, which only a session has a use for.
 * @param q (Quic*)
 * @param type (u64) 0x31 says how long it is
 * @param p (Str*)
 * @return (bool)
 */
static bool on_datagram_frame(Quic* q, u64 type, Str* p) {
    u64 n = p->n;
    Str data;
    if ((type == 0x31 && !wire_varint(p, &n)) || !wire_take(p, n, &data))
        return false;
    if (q->c->wt)
        wt_datagram(q->c, data);
    return true;
}

/**
 * Handle one frame of a packet.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @param fd (int)
 * @param type (u64)
 * @param p (Str*) what follows the type; the frame is taken off it
 * @return (bool) false when it is malformed or may not be here
 */
static bool on_frame(Quic* q, QuicSpaceId id, int fd, u64 type, Str* p) {
    u64 n;
    Str skip;
    if (type == 1)
        return true;
    if (type == 2 || type == 3)
        return on_ack(q, id, type, p);
    if (type == 6)
        return on_crypto(q, &q->space[id], p);
    if (type == 0x1c)
        return on_close(q, false, p);
    if (id != QS_APP)
        return false;
    if (type >= 8 && type <= 15)
        return on_stream(q, type, p);
    switch (type) {
    case 4:
        return on_reset(q, p);
    case 5:
        return on_stop(q, p);
    case 7:
        return wire_varint(p, &n) && n && wire_take(p, n, &skip);
    case 0x18:
        return on_new_cid(q, p);
    case 0x19:
        return false;
    case 0x1a:
    case 0x1b:
        return on_path(q, fd, type == 0x1b, p);
    case 0x1d:
        return on_close(q, true, p);
    case 0x1e:
        on_confirmed(q);
        return true;
    case 0x30:
    case 0x31:
        return on_datagram_frame(q, type, p);
    default:
        return type >= 0x10 && type <= 0x17 && on_limit(q, type, p);
    }
}

/**
 * Note the number of a packet that was opened.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @param pn (u64)
 * @param asks (bool) it wants to be confirmed
 * @return (void)
 */
static void note_number(Quic* q, QuicSpaceId id, u64 pn, bool asks) {
    QuicSpace* sp = &q->space[id];
    if (sp->dropped)
        return;
    f64 now    = now_ms();
    bool first = !sp->got.n, next = !first && pn == sp->got.p[sp->got.n - 1].hi;
    if (first || pn >= sp->got.p[sp->got.n - 1].hi)
        sp->got_at = now;
    ranges_add(&sp->got, pn, pn + 1);
    if (sp->got.n > MAX_GOT_RANGES) {
        sp->got_floor = sp->got.p[1].lo;
        vec_remove(&sp->got, 0);
    }
    if (!asks)
        return;
    sp->unacked += next || id != QS_APP ? 1 : 2;
    sp->ack_at = MIN(sp->ack_at, id == QS_APP ? now + ACK_WAIT_MS : now);
}

/**
 * Handle all frames of a packet.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @param fd (int)
 * @param pn (u64)
 * @param p (Str)
 * @return (void)
 */
static void on_frames(Quic* q, QuicSpaceId id, int fd, u64 pn, Str p) {
    bool asks = false;
    if (!p.n) {
        quic_abort(q->c, QE_VIOLATION, false, "quic: a packet without frames");
        return;
    }
    while (p.n && !q->c->dead) {
        u64 type;
        if (!p.p[0]) {
            p = str_n(p.p + 1, p.n - 1);
            continue;
        }
        bool ok = wire_varint(&p, &type);
        asks |= ok && type != 2 && type != 3 && type != 0x1c && type != 0x1d;
        if (!ok || !on_frame(q, id, fd, type, &p)) {
            quic_abort(q->c, QE_FRAME, false, "quic: malformed frame");
            return;
        }
    }
    if (!q->c->dead)
        note_number(q, id, pn, asks);
}

/**
 * Choose the keys for a packet of the application space by its phase, and go over to the next ones
 * when the server has (RFC 9001, 6).
 * @param q (Quic*)
 * @param packet (const u8*) with its head uncovered
 * @param pn (u64)
 * @param head (Str)
 * @param body (u8*)
 * @param n (size_t)
 * @return (bool)
 */
static bool open_app(Quic* q, const u8* packet, u64 pn, Str head, u8* body, size_t n) {
    QuicSpace* sp = &q->space[QS_APP];
    QuicKeys* now = &q->rx[QK_APP];
    bool phase    = packet[0] & 4;
    if (phase == q->phase)
        return quic_open(now, pn, head, body, n);
    if (pn < sp->phase_pn)
        return q->rx_old.aead && quic_open(&q->rx_old, pn, head, body, n);
    if (!q->rx_next.aead && !quic_keys_next(now, &q->rx_next))
        return false;
    if (!quic_open(&q->rx_next, pn, head, body, n))
        return false;
    QuicKeys tx;
    if (!quic_keys_next(&q->tx[QK_APP], &tx))
        return false;
    q->tx[QK_APP].mask = q->rx_old.mask = NULL;
    quic_keys_free(&q->tx[QK_APP]);
    quic_keys_free(&q->rx_old);
    q->tx[QK_APP] = tx;
    q->rx_old     = *now;
    *now          = q->rx_next;
    q->rx_next    = (QuicKeys){0};
    q->phase      = phase;
    sp->phase_pn  = pn;
    return true;
}

/**
 * Keep a packet whose keys are not there yet.
 * @param q (Quic*)
 * @param packet (Str)
 * @return (void)
 */
static void park(Quic* q, Str packet) {
    if (q->parked.n < MAX_PARKED)
        vec_push(&q->parked, str_own(packet));
}

/**
 * Tell whether something that cannot be read is the word of a server that has forgotten us
 * (stateless reset, RFC 9000, 10.3).
 * @param q (const Quic*)
 * @param d (Str)
 * @return (bool)
 */
static bool forgotten(const Quic* q, Str d) {
    bool found = false;
    for (size_t i = 0; d.n >= 21 && i < q->cids.n; i++)
        found |= q->cids.p[i].has_token && !CRYPTO_memcmp(q->cids.p[i].token, d.p + d.n - 16, 16);
    return found;
}

/**
 * Begin again with the token of a Retry packet.
 * @param q (Quic*)
 * @param h (const QuicHead*)
 * @param packet (Str)
 * @return (void)
 */
static void on_retry(Quic* q, const QuicHead* h, Str packet) {
    if (q->heard || q->retried || !h->token.n || !quic_retry_ok(q->first_dcid, packet))
        return;
    if (h->token.n > MAX_TOKEN) {
        conn_fail(q->c, "http: no HTTP/3 there");
        return;
    }
    q->retried    = true;
    q->retry_scid = str_own(h->scid);
    q->token      = str_own(h->token);
    str_free(&q->cids.p[0].id);
    q->cids.p[0].id = str_own(h->scid);
    quic_keys_free(&q->tx[QK_INITIAL]);
    quic_keys_free(&q->rx[QK_INITIAL]);
    if (!quic_keys_initial(&q->tx[QK_INITIAL], h->scid, false, true) ||
        !quic_keys_initial(&q->rx[QK_INITIAL], h->scid, true, false))
        conn_fail(q->c, "tls: out of resources");
    else
        quic_resend_all(q, false);
}

/**
 * Handle one packet of a datagram.
 * @param q (Quic*)
 * @param d (u8*) changed in place
 * @param h (const QuicHead*)
 * @param n (size_t) bytes of the datagram from here on
 * @param fd (int)
 * @return (void)
 */
static void on_packet(Quic* q, u8* d, const QuicHead* h, size_t n, int fd) {
    static const u8 keys[]   = {QK_INITIAL, QK_EARLY, QK_HANDSHAKE, 0, QK_APP};
    static const u8 spaces[] = {QS_INITIAL, QS_APP, QS_HANDSHAKE, 0, QS_APP};
    Str packet               = str_n((char*)d, h->end);
    if (h->type == QP_VERSIONS) {
        if (!q->heard)
            conn_fail(q->c, "http: no HTTP/3 there");
        return;
    }
    if (h->type == QP_RETRY) {
        on_retry(q, h, packet);
        return;
    }
    if (h->type == QP_EARLY || h->dcid.n)
        return;
    int k          = keys[h->type];
    QuicSpaceId id = (QuicSpaceId)spaces[h->type];
    QuicSpace* sp  = &q->space[id];
    if (sp->dropped)
        return;
    if (!q->rx[k].aead || (k == QK_APP && !q->told_shook)) {
        park(q, packet);
        return;
    }
    u64 next = sp->got.n ? sp->got.p[sp->got.n - 1].hi : 0, pn;
    size_t body;
    Str last      = str_n((char*)d + (n > 16 ? n - 16 : 0), n > 16 ? 16 : 0);
    char tail[21] = {0};
    memcpy(tail + 5, last.p, last.n);
    if (!quic_uncover(&q->rx[k], d, h, next, &pn, &body))
        return;
    Str head = str_n((char*)d, body);
    bool ok  = k == QK_APP ? open_app(q, d, pn, head, d + body, h->end - body)
                           : quic_open(&q->rx[k], pn, head, d + body, h->end - body);
    if (!ok) {
        if (k == QK_APP && n >= 21 && forgotten(q, str_n(tail, 21))) {
            q->c->eof = true;
            conn_fail(q->c, "http: connection closed by the server");
        }
        return;
    }
    if (d[0] & (k == QK_APP ? 0x18 : 0x0c)) {
        quic_abort(q->c, QE_VIOLATION, false, "quic: reserved bits are set");
        return;
    }
    q->heard_at = q->idle_at = q->c->last_rx = now_ms();
    q->count.got_bytes += h->end;
    q->count.got_packets++;
    if (!q->heard) {
        q->heard = true;
        str_free(&q->cids.p[0].id);
        q->cids.p[0].id = str_own(h->scid);
    }
    if (pn < sp->got_floor || ranges_has(&sp->got, pn))
        return;
    on_frames(q, id, fd, pn, str_n((char*)d + body, h->end - body - QUIC_TAG));
}

/**
 * Handle a datagram, which may hold several packets.
 * @param q (Quic*)
 * @param d (u8*)
 * @param n (size_t)
 * @param fd (int)
 * @return (void)
 */
static void on_datagram(Quic* q, u8* d, size_t n, int fd) {
    QuicHead h;
    while (n && !q->c->dead && quic_head(str_n((char*)d, n), 0, &h)) {
        size_t end = h.type == QP_VERSIONS || h.type == QP_RETRY ? n : h.end;
        on_packet(q, d, &h, n, fd);
        d += end;
        n -= end;
    }
}

/**
 * Read the packets that were kept back again; those whose keys still are not there are kept on.
 * @param q (Quic*)
 * @return (void)
 */
static void unpark(Quic* q) {
    VEC(Str) again = {q->parked.p, q->parked.n, q->parked.cap};
    memset(&q->parked, 0, sizeof q->parked);
    for (size_t i = 0; i < again.n; i++) {
        on_datagram(q, (u8*)again.p[i].p, again.p[i].n, q->c->fd);
        str_free(&again.p[i]);
    }
    vec_free(&again);
}

/**
 * Go on after the handshake: the connection can carry everything now.
 * @param q (Quic*)
 * @return (void)
 */
static void on_shook(Quic* q) {
    q->told_shook = true;
    quic_keys_free(&q->tx[QK_EARLY]);
    if (q->early_refused)
        quic_resend_all(q, true);
    h3_shook(q->c, q->early_refused);
    unpark(q);
}

/**
 * Read what has come in on a socket, in a batch of limited size.
 * @param c (Conn*)
 * @param fd (int)
 * @return (void)
 */
void quic_event(Conn* c, int fd) {
    Quic* q = c->q;
    if (c->dead || !q || (fd != c->fd && fd != q->new_fd))
        return;
    u8 d[DATAGRAM];
    int left = MAX_BATCH;
    q->busy  = true;
    while (left-- && !c->dead && (fd == c->fd || fd == q->new_fd)) {
        ptrdiff_t n = os_recv(fd, d, sizeof d);
        int e       = n < 0 ? os_net_error() : 0;
        if ((e == ECONNREFUSED || e == ECONNRESET) && !q->heard)
            quic_gone(q);
        if (n < 0)
            break;
        const bool blind = !q->rx[QK_HANDSHAKE].aead;
        on_datagram(q, d, (size_t)n, fd);
        if (blind && q->rx[QK_HANDSHAKE].aead)
            unpark(q);
        if (q->shook && !q->told_shook && !c->dead)
            on_shook(q);
    }
    q->more = left < 0;
    q->busy = false;
    if (!c->dead)
        quic_run(c);
}

/**
 * Send what has come up, and let go of streams that are over.
 * @param c (Conn*)
 * @return (void)
 */
void quic_run(Conn* c) {
    if (c->dead || !c->q || c->q->busy)
        return;
    if (c->h3)
        h3_fill(c);
    if (!c->dead && c->wt)
        wt_turn(c);
    if (!c->dead)
        quic_send(c->q);
    if (!c->dead && sweep(c->q))
        quic_send(c->q);
}

/**
 * Apply the time limits of a connection.
 * @param c (Conn*)
 * @param now (f64)
 * @param wake (f64*) lowered to the next one
 * @return (void)
 */
void quic_timers(Conn* c, f64 now, f64* wake) {
    Quic* q = c->q;
    if (q->more) {
        q->more = false;
        quic_event(c, c->fd);
        *wake = now;
        if (c->dead)
            return;
    }
    if (!q->shook && now >= c->deadline) {
        conn_fail(c, "timeout: could not connect");
        *wake = now;
        return;
    }
    f64 end  = q->idle_at + q->idle_ms,
        ping = c->h3 && !h3_idle(c) ? q->idle_at + PING_MS : INFINITY;
    if (now >= end) {
        c->eof = true;
        if (c->h3 && h3_idle(c))
            c->dead = c->net->pump = true;
        else
            conn_fail(c, "timeout: the connection went silent");
        *wake = now;
        return;
    }
    if (now >= ping && q->shook) {
        q->ping = true;
        quic_send(q);
        ping = q->idle_at + PING_MS;
    }
    if (!c->dead)
        quic_alarm(q, now, wake);
    *wake = MIN(*wake, MIN(end, ping));
    if (!q->shook)
        *wake = MIN(*wake, c->deadline);
}
