#include "quic.h"
#include <errno.h>
#include <openssl/rand.h>

enum {
    MAX_SENT_FRAMES = 48,
    MAX_ACK_RANGES  = 32,
    WINDOW_START    = 10 * QUIC_MTU,
    MIN_WINDOW      = 2 * QUIC_MTU,
    PACKET_GAP      = 3,
    PTO_MOVE        = 3,
    PTO_GIVE_UP     = 6,
    MOVE_TRIES      = 5
};

#define ACK_DELAY_MS 25.0
#define OLD_WINDOW 2
#define GIVE_UP_MS 25000.0
#define GIVE_UP_IDLE_MS 1500.0
#define BLOCKED_MS 1000.0

typedef struct Draft {
    SentFrame f[MAX_SENT_FRAMES];
    int n;
    bool eliciting;
    size_t end;
} Draft;

/**
 * Note a frame that has to be sent again if the packet is lost.
 * @param d (Draft*)
 * @param f (SentFrame)
 * @return (void)
 */
static void record(Draft* d, SentFrame f) {
    d->f[d->n++] = f;
    d->eliciting = true;
}

/**
 * Tell whether n more bytes fit.
 * @param q (const Quic*)
 * @param d (const Draft*)
 * @param n (size_t)
 * @return (bool)
 */
static bool fits(const Quic* q, const Draft* d, size_t n) {
    return q->pkt.n + n <= d->end && d->n < MAX_SENT_FRAMES;
}

/**
 * Append a frame made of numbers.
 * @param o (Buf*)
 * @param v (const u64*) the type first
 * @param n (int)
 * @return (void)
 */
static void put_numbers(Buf* o, const u64* v, int n) {
    for (int i = 0; i < n; i++)
        put_varint(o, v[i]);
}

/**
 * Append an ACK frame for all that has come in this space.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param app (bool)
 * @return (void)
 */
static void put_ack(Quic* q, QuicSpace* sp, bool app) {
    const QRanges* g = &sp->got;
    size_t k         = MIN(g->n, (size_t)MAX_ACK_RANGES);
    QRange top       = g->p[g->n - 1];
    f64 delay        = app ? MAX(now_ms() - sp->got_at, 0) : 0;
    put_numbers(&q->pkt,
                (u64[]){2, top.hi - 1, (u64)(delay * 1000) >> 3, k - 1, top.hi - 1 - top.lo}, 5);
    for (size_t i = 1; i < k; i++) {
        QRange r = g->p[g->n - 1 - i];
        put_numbers(&q->pkt, (u64[]){g->p[g->n - i].lo - r.hi - 1, r.hi - 1 - r.lo}, 2);
    }
    sp->unacked = 0;
    sp->ack_at  = INFINITY;
}

/**
 * Append what TLS wants to say in this space.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param d (Draft*)
 * @return (void)
 */
static void put_crypto(Quic* q, QuicSpace* sp, Draft* d) {
    u64 off;
    Str data;
    bool fin;
    while (fits(q, d, 16) &&
           qout_take(&sp->out, d->end - q->pkt.n - 9, VARINT_MAX, &off, &data, &fin)) {
        put_numbers(&q->pkt, (u64[]){6, off, data.n}, 3);
        buf_puts(&q->pkt, data);
        record(d, (SentFrame){.kind = SF_CRYPTO, .off = off, .n = (u32)data.n});
    }
}

/**
 * Append the frames about a stream that are not its data.
 * @param q (Quic*)
 * @param s (QuicStream*)
 * @param d (Draft*)
 * @return (void)
 */
static void put_stream_notes(Quic* q, QuicStream* s, Draft* d) {
    if (s->tell_max && fits(q, d, 17)) {
        s->tell_max = false;
        put_numbers(&q->pkt, (u64[]){0x11, s->id, s->rx_max}, 3);
        record(d, (SentFrame){.kind = SF_MAX_STREAM_DATA, .id = s->id});
    }
    if (s->tell_reset && fits(q, d, 25)) {
        s->tell_reset = false;
        put_numbers(&q->pkt, (u64[]){4, s->id, s->code, s->out.next}, 4);
        record(d, (SentFrame){.kind = SF_RESET, .id = s->id});
    }
    if (s->tell_blocked && fits(q, d, 17)) {
        s->tell_blocked = false;
        put_numbers(&q->pkt, (u64[]){0x15, s->id, s->tx_max}, 3);
        record(d, (SentFrame){.kind = SF_BLOCKED, .id = s->id});
    }
    if (s->tell_stop && fits(q, d, 17)) {
        s->tell_stop = false;
        put_numbers(&q->pkt, (u64[]){5, s->id, s->stop_code}, 3);
        record(d, (SentFrame){.kind = SF_STOP, .id = s->id});
    }
}

/**
 * Return how far a stream may go now by its own window and that of the connection.
 * @param q (const Quic*)
 * @param s (const QuicStream*)
 * @return (u64) an offset
 */
static u64 send_limit(const Quic* q, const QuicStream* s) {
    u64 left = q->peer.data > q->tx_sent ? q->peer.data - q->tx_sent : 0;
    return MIN(s->tx_max, s->out.next + left);
}

/**
 * Choose the stream whose data goes next: our own ones first, then the most urgent requests, those
 * that are equal in turn. Among those of one send group the highest order goes first.
 * @param q (Quic*)
 * @return (QuicStream*) NULL when none has anything that may go
 */
static QuicStream* next_stream(Quic* q) {
    QuicStream* best = NULL;
    size_t at        = 0;
    for (size_t i = 0; i < q->streams.n; i++) {
        size_t k      = (q->turn + i) % q->streams.n;
        QuicStream* s = q->streams.p[k];
        if (!s->reset && qout_pending(&s->out, send_limit(q, s)) &&
            (!best || s->urgency < best->urgency ||
             (s->urgency == best->urgency && s->group == best->group && s->order > best->order))) {
            best = s;
            at   = k;
        }
    }
    if (best)
        q->turn = at + 1;
    return best;
}

/**
 * Append data of streams until the packet is full.
 * @param q (Quic*)
 * @param d (Draft*)
 * @return (void)
 */
static void put_streams(Quic* q, Draft* d) {
    u64 off;
    Str data;
    bool fin;
    QuicStream* s;
    while (fits(q, d, 32) && (s = next_stream(q))) {
        size_t head = 1 + varint_len(s->id) + 8 + 2;
        u64 before  = s->out.next;
        if (!qout_take(&s->out, d->end - q->pkt.n - head, send_limit(q, s), &off, &data, &fin))
            return;
        q->tx_sent += s->out.next - before;
        put_varint(&q->pkt, 0x0a | (off ? 4 : 0) | fin);
        put_varint(&q->pkt, s->id);
        if (off)
            put_varint(&q->pkt, off);
        put_varint(&q->pkt, data.n);
        buf_puts(&q->pkt, data);
        record(d, (SentFrame){
                      .kind = SF_STREAM, .fin = fin, .n = (u32)data.n, .id = s->id, .off = off});
    }
}

/**
 * Append what belongs into packets of the application space, except acknowledgements.
 * @param q (Quic*)
 * @param d (Draft*)
 * @return (void)
 */
static void put_app(Quic* q, Draft* d) {
    if (q->tell_max && fits(q, d, 9)) {
        q->tell_max = false;
        put_numbers(&q->pkt, (u64[]){0x10, q->rx_max}, 2);
        record(d, (SentFrame){.kind = SF_MAX_DATA});
    }
    if (q->tell_blocked && fits(q, d, 9)) {
        q->tell_blocked = false;
        put_numbers(&q->pkt, (u64[]){0x14, q->peer.data}, 2);
        record(d, (SentFrame){.kind = SF_BLOCKED});
    }
    while (q->retire.n && fits(q, d, 9)) {
        u64 seq = vec_pop(&q->retire);
        put_numbers(&q->pkt, (u64[]){0x19, seq}, 2);
        record(d, (SentFrame){.kind = SF_RETIRE, .id = seq});
    }
    for (int uni = 0; uni < 2; uni++) {
        bool* tell = uni ? &q->tell_uni : &q->tell_bidi;
        if (!*tell || !fits(q, d, 9))
            continue;
        *tell = false;
        put_numbers(&q->pkt, (u64[]){0x12 + (u64)uni, uni ? q->let_uni : q->let_bidi}, 2);
        record(d, (SentFrame){.kind = SF_MAX_STREAMS, .id = (u64)uni});
    }
    while (q->datagrams.n && fits(q, d, q->datagrams.p[0].n + 3)) {
        Str data = q->datagrams.p[0];
        put_numbers(&q->pkt, (u64[]){0x31, data.n}, 2);
        buf_puts(&q->pkt, data);
        record(d, (SentFrame){.kind = SF_DATAGRAM});
        str_free(&q->datagrams.p[0]);
        vec_remove(&q->datagrams, 0);
    }
    for (size_t i = 0; i < q->streams.n; i++)
        put_stream_notes(q, q->streams.p[i], d);
    put_streams(q, d);
}

/**
 * Start a packet: its head up to the number.
 * @param q (Quic*)
 * @param k (int) QK_*
 * @param sp (const QuicSpace*)
 * @param cid (Str)
 * @param pn_bytes (int*)
 * @return (size_t) where the length goes; 0 for a packet that has none
 */
static size_t put_head(Quic* q, int k, const QuicSpace* sp, Str cid, int* pn_bytes) {
    static const u8 types[] = {0xc0, 0xd0, 0xe0, 0x40};
    u64 open                = sp->next_pn - (u64)sp->largest_acked;
    Buf* o                  = &q->pkt;
    size_t length           = 0;
    *pn_bytes               = open < 100 ? 1 : open < 25000 ? 2 : 4;
    o->n                    = 0;
    buf_putc(o, (char)(types[k] | (k == QK_APP && q->phase ? 4 : 0) | (*pn_bytes - 1)));
    if (k != QK_APP) {
        buf_put(o, "\0\0\0\1", 4);
        buf_putc(o, (char)cid.n);
    }
    buf_puts(o, cid);
    if (k != QK_APP) {
        buf_putc(o, 0);
        if (k == QK_INITIAL) {
            put_varint(o, q->token.n);
            buf_puts(o, q->token);
        }
        length = o->n;
        buf_put(o, "\x40\0", 2);
    }
    for (int i = *pn_bytes; i-- > 0;)
        buf_putc(o, (char)(sp->next_pn >> (8 * i)));
    return length;
}

/**
 * Encrypt the packet in q->pkt.
 * @param q (Quic*)
 * @param k (int)
 * @param pn (u64)
 * @param length (size_t) as put_head returned it
 * @param head (size_t) bytes up to the end of the number
 * @param pn_bytes (int)
 * @return (bool)
 */
static bool finish(Quic* q, int k, u64 pn, size_t length, size_t head, int pn_bytes) {
    Buf* o = &q->pkt;
    u8 mask[5];
    while (o->n - head < 4)
        buf_putc(o, 0);
    buf_reserve(o, QUIC_TAG);
    u8* p = (u8*)o->p;
    if (length) {
        size_t n      = o->n + QUIC_TAG - length - 2;
        p[length]     = (u8)(0x40 | n >> 8);
        p[length + 1] = (u8)n;
    }
    if (!quic_seal(&q->tx[k], pn, str_n(o->p, head), p + head, o->n - head))
        return false;
    o->n += QUIC_TAG;
    size_t at = head - (size_t)pn_bytes;
    if (!quic_mask(&q->tx[k], p + at + 4, mask))
        return false;
    p[0] ^= mask[0] & (k == QK_APP ? 0x1f : 0x0f);
    for (int i = 0; i < pn_bytes; i++)
        p[at + (size_t)i] ^= mask[1 + i];
    return true;
}

/**
 * Send the packet in q->pkt.
 * @param q (Quic*)
 * @param fd (int)
 * @return (void)
 */
static void put_wire(Quic* q, int fd) {
    q->count.sent_bytes += q->pkt.n;
    q->count.sent_packets++;
    if (os_send(fd, q->pkt.p, q->pkt.n) >= 0 || fd != q->c->fd)
        return;
    int e = os_net_error();
    if (e == ENETUNREACH || e == EHOSTUNREACH || e == EADDRNOTAVAIL || e == ENETDOWN ||
        e == ENOTCONN || (e == ECONNREFUSED && !q->heard))
        quic_gone(q);
}

/**
 * Forget an old packet that is no longer on its way.
 * @param q (Quic*)
 * @param p (SentPacket*)
 * @return (void)
 */
static void packet_gone(Quic* q, SentPacket* p) {
    q->in_flight -= MIN(q->in_flight, (u64)p->bytes);
    free(p->frames);
    p->frames  = NULL;
    p->nframes = 0;
    p->gone    = true;
}

/**
 * Drop the packets at the front of the list that are gone; the first that stays is not.
 * @param sp (QuicSpace*)
 * @return (void)
 */
static void compact(QuicSpace* sp) {
    size_t k = 0;
    while (k < sp->sent.n && sp->sent.p[k].gone)
        k++;
    if (!k)
        return;
    memmove(sp->sent.p, sp->sent.p + k, (sp->sent.n - k) * sizeof *sp->sent.p);
    sp->sent.n -= k;
}

/**
 * Choose the keys for a space; -1 when it has none yet.
 * @param q (const Quic*)
 * @param sp (QuicSpaceId)
 * @return (int)
 */
static int keys_for(const Quic* q, QuicSpaceId sp) {
    int k = sp == QS_INITIAL ? QK_INITIAL : sp == QS_HANDSHAKE ? QK_HANDSHAKE : QK_APP;
    if (sp == QS_APP && !q->shook)
        k = QK_EARLY;
    return q->space[sp].dropped || !q->tx[k].aead ? -1 : k;
}

/**
 * Append the frames of a packet that want an answer.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @param window (bool) there is room on the way for data
 * @param probe (bool) the packet has to have something in it
 * @param d (Draft*)
 * @return (void)
 */
static void put_frames(Quic* q, QuicSpaceId id, bool window, bool probe, Draft* d) {
    if (window && id == QS_INITIAL && quic_hello_pending(q)) {
        d->n         = quic_hello_frames(q, d->end - q->pkt.n, &q->pkt, d->f, MAX_SENT_FRAMES);
        d->eliciting = true;
    } else if (window) {
        put_crypto(q, &q->space[id], d);
        if (id == QS_APP)
            put_app(q, d);
    }
    if (!d->eliciting && ((probe && !d->n) || (id == QS_APP && q->ping && q->shook))) {
        buf_putc(&q->pkt, 1);
        q->ping      = false;
        d->eliciting = true;
    }
}

/**
 * Remember a packet that wants an answer.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param d (const Draft*)
 * @param early (bool)
 * @return (void)
 */
static void note_sent(Quic* q, QuicSpace* sp, const Draft* d, bool early) {
    f64 now      = now_ms();
    SentPacket p = {.pn      = sp->next_pn,
                    .at      = now,
                    .bytes   = (u32)q->pkt.n,
                    .early   = early,
                    .nframes = d->n,
                    .frames  = xreallocarray(NULL, (size_t)MAX(d->n, 1), sizeof *d->f)};
    memcpy(p.frames, d->f, (size_t)d->n * sizeof *d->f);
    vec_push(&sp->sent, p);
    q->in_flight += p.bytes;
    sp->last_sent = q->idle_at = now;
}

/**
 * Make and send one packet of a space, if there is something to say.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @return (bool) false when there was not
 */
static bool send_packet(Quic* q, QuicSpaceId id) {
    int k = keys_for(q, id), pn_bytes;
    if (k < 0)
        return false;
    QuicSpace* sp = &q->space[id];
    Draft d       = {0};
    bool probe    = q->probes && q->probe_in == id;
    bool window   = probe || q->in_flight + QUIC_MTU <= q->cwnd;
    size_t length = put_head(q, k, sp, q->cids.p[0].id, &pn_bytes), head = q->pkt.n;
    d.end = QUIC_MTU - QUIC_TAG;
    bool due =
        sp->got.n && sp->unacked && (id != QS_APP || sp->unacked >= 2 || now_ms() >= sp->ack_at);
    bool offered = false;
    size_t plain = head;
    if (due || (sp->got.n && sp->unacked && window)) {
        offered     = !due;
        int unacked = sp->unacked;
        f64 at      = sp->ack_at;
        put_ack(q, sp, id == QS_APP);
        plain = q->pkt.n;
        if (offered) {
            sp->unacked = unacked;
            sp->ack_at  = at;
        }
    }
    put_frames(q, id, window, probe, &d);
    if (!d.eliciting && (plain == head || offered))
        return false;
    if (offered) {
        sp->unacked = 0;
        sp->ack_at  = INFINITY;
    }
    if (id == QS_INITIAL)
        while (q->pkt.n < d.end)
            buf_putc(&q->pkt, 0);
    if (!finish(q, k, sp->next_pn, length, head, pn_bytes))
        return false;
    if (d.eliciting) {
        note_sent(q, sp, &d, k == QK_EARLY);
        q->probes -= probe;
    }
    sp->next_pn++;
    put_wire(q, q->c->fd);
    if (id == QS_HANDSHAKE)
        quic_drop_space(q, QS_INITIAL);
    return true;
}

/**
 * Send all that may go now.
 * @param q (Quic*)
 * @return (void)
 */
void quic_send(Quic* q) {
    for (int id = 0; id < QS_COUNT; id++)
        for (int i = 0; i < 1024 && !q->c->dead && send_packet(q, (QuicSpaceId)id); i++) {
        }
    if (q->in_flight + QUIC_MTU <= q->cwnd)
        q->probes = 0;
}

/**
 * Send a packet with one frame about a path, on a socket and with an id that need not be those in
 * use. It has the size that the path must be able to carry.
 * @param q (Quic*)
 * @param fd (int)
 * @param cid (Str)
 * @param type (u8) PATH_CHALLENGE or PATH_RESPONSE
 * @param data (const u8[8])
 * @return (void)
 */
void quic_send_path(Quic* q, int fd, Str cid, u8 type, const u8 data[8]) {
    QuicSpace* sp = &q->space[QS_APP];
    int pn_bytes;
    if (keys_for(q, QS_APP) != QK_APP)
        return;
    put_head(q, QK_APP, sp, cid, &pn_bytes);
    size_t head = q->pkt.n;
    buf_putc(&q->pkt, (char)type);
    buf_put(&q->pkt, data, 8);
    while (q->pkt.n < QUIC_MTU - QUIC_TAG)
        buf_putc(&q->pkt, 0);
    if (finish(q, QK_APP, sp->next_pn, 0, head, pn_bytes)) {
        sp->next_pn++;
        put_wire(q, fd);
    }
}

/**
 * Tell the server that this is the end, in the newest keys that it is sure to have.
 * @param q (Quic*)
 * @param code (u64)
 * @param app (bool) a code of HTTP/3, not of QUIC
 * @return (void)
 */
void quic_say_close(Quic* q, u64 code, bool app) {
    if (q->c->fd < 0)
        return;
    for (int id = 0; id < QS_COUNT; id++) {
        int k = keys_for(q, (QuicSpaceId)id), pn_bytes;
        if (k < 0 || k == QK_EARLY || (k == QK_INITIAL && !q->heard))
            continue;
        QuicSpace* sp = &q->space[id];
        size_t length = put_head(q, k, sp, q->cids.p[0].id, &pn_bytes), head = q->pkt.n;
        if (app && k != QK_APP)
            put_numbers(&q->pkt, (u64[]){0x1c, 0x0c, 0, 0}, 4);
        else if (app)
            put_numbers(&q->pkt, (u64[]){0x1d, code, 0}, 3);
        else
            put_numbers(&q->pkt, (u64[]){0x1c, code, 0, 0}, 4);
        while (id == QS_INITIAL && q->pkt.n < QUIC_MTU - QUIC_TAG)
            buf_putc(&q->pkt, 0);
        if (finish(q, k, sp->next_pn, length, head, pn_bytes)) {
            sp->next_pn++;
            os_send(q->c->fd, q->pkt.p, q->pkt.n);
        }
    }
}

/**
 * Note that the frames of a packet have to be sent again, as far as they still matter.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param p (const SentPacket*)
 * @return (void)
 */
static void send_again(Quic* q, QuicSpace* sp, const SentPacket* p) {
    for (int i = 0; i < p->nframes; i++) {
        const SentFrame* f = &p->frames[i];
        QuicStream* s      = f->kind == SF_CRYPTO ? NULL : quic_find(q, f->id);
        switch (f->kind) {
        case SF_CRYPTO:
            qout_lost(&sp->out, f->off, f->n, false);
            break;
        case SF_STREAM:
            if (s)
                qout_lost(&s->out, f->off, f->n, f->fin);
            break;
        case SF_MAX_DATA:
            q->tell_max = true;
            break;
        case SF_MAX_STREAM_DATA:
            if (s)
                s->tell_max = !s->rx_done;
            break;
        case SF_RESET:
            if (s)
                s->tell_reset = true;
            break;
        case SF_STOP:
            if (s)
                s->tell_stop = !s->rx_done;
            break;
        case SF_RETIRE:
            vec_push(&q->retire, f->id);
            break;
        case SF_MAX_STREAMS:
            *(f->id ? &q->tell_uni : &q->tell_bidi) = true;
            break;
        case SF_DATAGRAM:
            q->count.datagrams_lost++;
            break;
        case SF_BLOCKED:
            break;
        }
    }
}

/**
 * Note that the frames of a packet have arrived.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param p (const SentPacket*)
 * @return (void)
 */
static void arrived(Quic* q, QuicSpace* sp, const SentPacket* p) {
    for (int i = 0; i < p->nframes; i++) {
        const SentFrame* f = &p->frames[i];
        QuicStream* s;
        if (f->kind == SF_CRYPTO)
            qout_acked(&sp->out, f->off, f->n, false);
        else if (f->kind == SF_STREAM && (s = quic_find(q, f->id)))
            qout_acked(&s->out, f->off, f->n, f->fin);
        else if (f->kind == SF_RESET && (s = quic_find(q, f->id)))
            s->out.fin_acked = true;
    }
}

/**
 * Take a measurement of the way there and back (RFC 9002, 5.3).
 * @param q (Quic*)
 * @param rtt (f64)
 * @param delay (f64) that the server says it waited
 * @return (void)
 */
static void measure(Quic* q, f64 rtt, f64 delay) {
    q->latest_rtt = rtt;
    if (!q->min_rtt) {
        q->min_rtt = q->srtt = rtt;
        q->rttvar            = rtt / 2;
        return;
    }
    q->min_rtt = MIN(q->min_rtt, rtt);
    if (q->confirmed)
        delay = MIN(delay, q->ack_delay);
    if (rtt >= q->min_rtt + delay)
        rtt -= delay;
    q->rttvar = 0.75 * q->rttvar + 0.25 * fabs(q->srtt - rtt);
    q->srtt   = 0.875 * q->srtt + 0.125 * rtt;
}

/**
 * Find the packets that later ones have overtaken by too much, and slow down for them.
 * @param q (Quic*)
 * @param sp (QuicSpace*)
 * @param now (f64)
 * @return (void)
 */
static void find_lost(Quic* q, QuicSpace* sp, f64 now) {
    f64 wait = MAX(1.125 * MAX(q->srtt, q->latest_rtt), 1), newest = -1;
    sp->loss_at = INFINITY;
    for (size_t i = 0; i < sp->sent.n; i++) {
        SentPacket* p = &sp->sent.p[i];
        if ((i64)p->pn >= sp->largest_acked)
            break;
        if (p->gone)
            continue;
        if ((i64)p->pn + PACKET_GAP > sp->largest_acked && now < p->at + wait) {
            sp->loss_at = MIN(sp->loss_at, p->at + wait);
            continue;
        }
        newest = MAX(newest, p->at);
        q->count.lost_bytes += p->bytes;
        q->count.lost_packets++;
        send_again(q, sp, p);
        packet_gone(q, p);
    }
    compact(sp);
    if (newest > q->recovery_at) {
        q->recovery_at = now;
        q->ssthresh = q->cwnd = MAX(q->cwnd * 7 / 10, (u64)MIN_WINDOW);
    }
}

/**
 * Take what the server confirms.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @param largest (u64) below next_pn of the space
 * @param delay_ms (f64)
 * @param acked (const QRanges*)
 * @return (void)
 */
void quic_on_ack(Quic* q, QuicSpaceId id, u64 largest, f64 delay_ms, const QRanges* acked) {
    QuicSpace* sp     = &q->space[id];
    f64 now           = now_ms();
    bool any          = false;
    bool full         = q->in_flight * OLD_WINDOW >= q->cwnd;
    sp->largest_acked = MAX(sp->largest_acked, (i64)largest);
    for (size_t i = 0; i < sp->sent.n && sp->sent.p[i].pn <= largest; i++) {
        SentPacket* p = &sp->sent.p[i];
        if (p->gone || !ranges_has(acked, p->pn))
            continue;
        if (p->pn == largest)
            measure(q, MAX(now - p->at, 0.01), delay_ms);
        if (full && p->at > q->recovery_at)
            q->cwnd += q->cwnd < q->ssthresh ? p->bytes : (u64)QUIC_MTU * p->bytes / q->cwnd;
        arrived(q, sp, p);
        q->count.acked_bytes += p->bytes;
        packet_gone(q, p);
        any = true;
    }
    if (!any)
        return;
    q->ptos = 0;
    find_lost(q, sp, now);
}

/**
 * Send everything again that is on its way, for the path or the keys have changed.
 * @param q (Quic*)
 * @param early_only (bool) what went out ahead of the handshake and was refused
 * @return (void)
 */
void quic_resend_all(Quic* q, bool early_only) {
    for (int id = early_only ? QS_APP : 0; id < QS_COUNT; id++) {
        QuicSpace* sp = &q->space[id];
        for (size_t i = 0; i < sp->sent.n; i++) {
            SentPacket* p = &sp->sent.p[i];
            if (p->gone || (early_only && !p->early))
                continue;
            send_again(q, sp, p);
            packet_gone(q, p);
        }
        compact(sp);
    }
}

/**
 * Give up the keys and packets of a space; it is over.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @return (void)
 */
void quic_drop_space(Quic* q, QuicSpaceId id) {
    QuicSpace* sp = &q->space[id];
    if (sp->dropped)
        return;
    sp->dropped = true;
    sp->loss_at = sp->ack_at = INFINITY;
    for (size_t i = 0; i < sp->sent.n; i++)
        if (!sp->sent.p[i].gone)
            packet_gone(q, &sp->sent.p[i]);
    vec_free(&sp->sent);
    vec_free(&sp->got);
    qout_free(&sp->out);
    qin_free(&sp->in);
    int k = id == QS_INITIAL ? QK_INITIAL : QK_HANDSHAKE;
    if (id != QS_APP) {
        quic_keys_free(&q->rx[k]);
        quic_keys_free(&q->tx[k]);
    }
    q->ptos = 0;
}

/**
 * Return when something must have been heard about the packets on their way, and of which space.
 * @param q (const Quic*)
 * @param in (QuicSpaceId*)
 * @return (f64) INFINITY when nothing is awaited
 */
static f64 pto_at(const Quic* q, QuicSpaceId* in) {
    f64 best = INFINITY, wait = q->srtt + MAX(4 * q->rttvar, 1.0);
    bool waits = false;
    for (int id = 0; id < QS_COUNT; id++) {
        const QuicSpace* sp = &q->space[id];
        if (sp->dropped || !sp->sent.n || (id == QS_APP && !q->shook))
            continue;
        waits = true;
        f64 at =
            sp->last_sent + (wait + (id == QS_APP ? q->ack_delay : 0)) * (1 << MIN(q->ptos, 8));
        if (at < best) {
            best = at;
            *in  = (QuicSpaceId)id;
        }
    }
    if (waits || q->confirmed)
        return best;
    *in = q->tx[QK_HANDSHAKE].aead ? QS_HANDSHAKE : QS_INITIAL;
    if (q->space[*in].dropped)
        return INFINITY;
    return MAX(q->space[*in].last_sent, q->heard_at) + wait * (1 << MIN(q->ptos, 8));
}

/**
 * Ask again, because no answer came in time.
 * @param q (Quic*)
 * @param id (QuicSpaceId)
 * @return (void)
 */
static void probe(Quic* q, QuicSpaceId id) {
    QuicSpace* sp = &q->space[id];
    q->ptos++;
    q->probe_in = id;
    q->probes   = 2;
    for (size_t i = 0, k = 0; i < sp->sent.n && k < 2; i++)
        if (!sp->sent.p[i].gone) {
            send_again(q, sp, &sp->sent.p[i]);
            k++;
        }
    quic_send(q);
    q->probes = 0;
    if (q->c->dead || !q->shook || q->ptos < PTO_MOVE)
        return;
    quic_move(q);
    f64 silent = now_ms() - q->heard_at;
    if ((q->ptos >= PTO_GIVE_UP && silent > GIVE_UP_MS) ||
        (q->new_fd < 0 && !h3_answered(q->c) && silent > GIVE_UP_IDLE_MS))
        conn_fail(q->c, "timeout: the connection went silent");
}

/**
 * Say that there is more to send than the server allows, while nothing is on its way (RFC 9000,
 * 4.1).
 * @param q (Quic*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (bool) it is to be sent now
 */
static bool say_blocked(Quic* q, f64 now, f64* wake) {
    bool any = false, due = q->blocked_at && now >= q->blocked_at;
    for (size_t i = 0; q->shook && !q->in_flight && i < q->streams.n; i++) {
        QuicStream* s = q->streams.p[i];
        if (s->reset || !qout_pending(&s->out, VARINT_MAX) ||
            qout_pending(&s->out, send_limit(q, s)))
            continue;
        any = true;
        if (due && s->out.next >= s->tx_max)
            s->tell_blocked = true;
        else if (due)
            q->tell_blocked = true;
    }
    if (any && (due || !q->blocked_at))
        q->blocked_at = now + (due ? BLOCKED_MS : MAX(3 * q->srtt, 200));
    else if (!any)
        q->blocked_at = 0;
    if (any)
        *wake = MIN(*wake, q->blocked_at);
    return any && due;
}

/**
 * Do what is due: acknowledge, declare lost, ask again, try the new path.
 * @param q (Quic*)
 * @param now (f64)
 * @param wake (f64*) lowered to the next time
 * @return (void)
 */
void quic_alarm(Quic* q, f64 now, f64* wake) {
    QuicSpaceId in = QS_INITIAL;
    bool send      = false;
    for (int id = 0; id < QS_COUNT; id++) {
        QuicSpace* sp = &q->space[id];
        if (now >= sp->loss_at) {
            find_lost(q, sp, now);
            send = true;
        }
        send |= sp->unacked && now >= sp->ack_at;
    }
    if (q->new_fd >= 0 && now >= q->challenge_at) {
        if (q->challenges++ >= MOVE_TRIES || q->cids.n < 2) {
            quic_shut(q, &q->new_fd);
        } else {
            q->challenge_at = now + MAX(3 * q->srtt, 200) * q->challenges;
            quic_send_path(q, q->new_fd, q->cids.p[1].id, 0x1a, q->challenge);
        }
    }
    send |= say_blocked(q, now, wake);
    if (now >= pto_at(q, &in))
        probe(q, in);
    else if (send)
        quic_send(q);
    if (q->c->dead) {
        *wake = now;
        return;
    }
    *wake = MIN(*wake, pto_at(q, &in));
    for (int id = 0; id < QS_COUNT; id++) {
        const QuicSpace* sp = &q->space[id];
        *wake               = MIN(*wake, sp->loss_at);
        if (sp->unacked)
            *wake = MIN(*wake, sp->ack_at);
    }
    if (q->new_fd >= 0)
        *wake = MIN(*wake, q->challenge_at);
}
