#include "link.h"
#include "net.h"
#include "os.h"
#include <math.h>
#include <stdatomic.h>

enum { MAX_NEWS = 100000, MAX_DATAGRAM = 2048, AT_ONCE = 64, MAX_RUNNING = 200 };

static _Atomic int g_running;

/**
 * Add a reference.
 * @param d (Desk*)
 * @return (Desk*) d
 */
Desk* desk_ref(Desk* d) {
    __atomic_add_fetch(&d->refs, 1, __ATOMIC_RELAXED);
    return d;
}

/**
 * Drop a reference.
 * @param d (Desk*)
 * @return (void)
 */
void desk_unref(Desk* d) {
    if (__atomic_sub_fetch(&d->refs, 1, __ATOMIC_ACQ_REL))
        return;
    pthread_mutex_destroy(&d->lock);
    free(d);
}

/**
 * Have the thread look around now.
 * @param k (RtcLink*)
 * @return (void)
 */
void link_wake(RtcLink* k) {
    if (k->awake)
        os_bell_ring(&k->wake);
}

/**
 * Return what a message costs until the page takes it; the rest does not count.
 * @param n (const RtcNews*)
 * @return (size_t)
 */
static size_t news_size(const RtcNews* n) {
    return n->what == RTC_MESSAGE ? n->text.n + sizeof *n : 0;
}

/**
 * Tell the page something.
 * @param k (RtcLink*) locked
 * @param n (RtcNews) its text is taken
 * @return (void)
 */
void link_news(RtcLink* k, RtcNews n) {
    if (k->dead || k->list.n - k->list_at >= MAX_NEWS) {
        buf_free(&n.text);
        return;
    }
    if (k->list_at > 1024 && k->list_at * 2 > k->list.n) {
        k->list.n -= k->list_at;
        memmove(k->list.p, k->list.p + k->list_at, k->list.n * sizeof *k->list.p);
        k->list_at = 0;
    }
    vec_push(&k->list, n);
    k->unread += news_size(&n);
    if (k->sctp && n.what == RTC_MESSAGE)
        sctp_waiting(k->sctp, k->unread);
    if (!k->told)
        k->news(k->ud);
    k->told = true;
}

/**
 * Take the next news.
 * @param k (RtcLink*)
 * @param out (RtcNews*) the text is the caller's
 * @return (bool) false when there is none
 */
bool rtc_next(RtcLink* k, RtcNews* out) {
    pthread_mutex_lock(&k->lock);
    const bool any = k->list_at < k->list.n;
    if (any) {
        *out = k->list.p[k->list_at++];
        k->unread -= news_size(out);
        if (k->sctp && sctp_waiting(k->sctp, k->unread))
            link_wake(k);
    } else {
        k->list_at = k->list.n = 0;
        k->told                = false;
    }
    pthread_mutex_unlock(&k->lock);
    return any;
}

/**
 * Send a packet by a way: IceHost.send, too.
 * @param ud (void*) RtcLink, locked
 * @param via (int) a socket, or a relay
 * @param to (const RtcAddr*)
 * @param packet (Str)
 * @return (void)
 */
void link_send(void* ud, int via, const RtcAddr* to, Str packet) {
    RtcLink* k = ud;
    if (via >= WAYS) {
        if (via - WAYS < k->nrelays)
            turn_send(k->relay[via - WAYS].turn, to, packet, now_ms());
        return;
    }
    if (k->way[via].fd >= 0 && k->way[via].own.family == to->family &&
        rtc_udp_send(k->way[via].fd, to, packet)) {
        k->sent += packet.n;
        k->packets_sent++;
    }
}

/**
 * Send a packet by the way in use.
 * @param k (RtcLink*) locked
 * @param packet (Str)
 * @return (bool) false when there is none
 */
bool link_send_peer(RtcLink* k, Str packet) {
    int via;
    RtcAddr to;
    if (!ice_route(k->ice, &via, &to))
        return false;
    link_send(k, via, &to, packet);
    return true;
}

/**
 * DtlsHost.send.
 * @param ud (void*)
 * @param packet (Str)
 * @return (void)
 */
static void on_dtls_send(void* ud, Str packet) { link_send_peer(ud, packet); }

/**
 * DtlsHost.data: it is SCTP.
 * @param ud (void*)
 * @param bytes (Str)
 * @return (void)
 */
static void on_dtls_data(void* ud, Str bytes) {
    RtcLink* k = ud;
    if (k->sctp)
        sctp_packet(k->sctp, bytes, now_ms());
}

/**
 * A packet has come: give it to the machine it is for, told by its first byte (RFC 7983).
 * @param k (RtcLink*) locked
 * @param via (int)
 * @param from (const RtcAddr*)
 * @param packet (Str)
 * @param now (f64)
 * @return (void)
 */
static void on_packet(RtcLink* k, int via, const RtcAddr* from, Str packet, f64 now) {
    const u8 first = packet.n ? (u8)packet.p[0] : 0;
    if (via < WAYS && gather_packet(k, via, from, packet, now))
        return;
    if (ice_packet(k->ice, via, from, packet, now) || !ice_knows(k->ice, via, from))
        return;
    if (first >= 20 && first <= 63) {
        if (dtls_state(k->dtls) == RTC_DTLS_NEW) {
            k->early.n = 0;
            buf_puts(&k->early, packet);
        } else
            dtls_packet(k->dtls, packet);
    } else if (first >= 128 && first <= 191)
        media_packet(k, packet, now);
}

/**
 * Read what has come to a socket.
 * @param k (RtcLink*) locked
 * @param way (int)
 * @param now (f64)
 * @return (void)
 */
static void read_way(RtcLink* k, int way, f64 now) {
    char b[MAX_DATAGRAM];
    for (int i = 0; i < AT_ONCE; i++) {
        RtcAddr from;
        f64 ago;
        const ptrdiff_t got = rtc_udp_get(k->way[way].fd, b, sizeof b, &from, &ago);
        if (got == RTC_BROKEN)
            gather_close(k, way);
        if (got < 0)
            return;
        k->got += (u64)got;
        k->packets_got++;
        RtcAddr peer;
        Str data = str_n(b, (size_t)got);
        int via  = way;
        for (int r = 0; r < k->nrelays && via == way; r++)
            if (k->relay[r].turn && !k->relay[r].stream && k->relay[r].way == way &&
                rtc_addr_same(&k->relay[r].server, &from)) {
                via = WAYS + r;
                if (!turn_packet(k->relay[r].turn, data, now, &peer, &data))
                    via = -1;
                from = peer;
            }
        if (via >= 0)
            on_packet(k, via, &from, data, now_ms() - ago);
    }
}

/**
 * Read what has come from a relay that is not reached by UDP.
 * @param k (RtcLink*) locked
 * @param i (int) the relay
 * @return (void)
 */
static void read_relay(RtcLink* k, int i) {
    Relay* r = &k->relay[i];
    Str message, data;
    RtcAddr from;
    rtc_stream_run(r->stream);
    while (rtc_stream_next(r->stream, &message)) {
        const f64 now = now_ms();
        k->got += message.n;
        k->packets_got++;
        if (turn_packet(r->turn, message, now, &from, &data))
            on_packet(k, WAYS + i, &from, data, now);
    }
}

/**
 * Begin DTLS when there is a way, and what builds on it once the ends know each other.
 * @param k (RtcLink*) locked
 * @param now (f64)
 * @return (void)
 */
static void secure(RtcLink* k, f64 now) {
    int via;
    RtcAddr to;
    if (k->begin && dtls_state(k->dtls) == RTC_DTLS_NEW && ice_route(k->ice, &via, &to)) {
        dtls_start(k->dtls, k->client);
        if (k->early.n)
            dtls_packet(k->dtls, buf_str(&k->early));
        k->early.n = 0;
    }
    if (dtls_state(k->dtls) != RTC_DTLS_CONNECTED)
        return;
    if (!k->srtp_out) {
        u8 ours[SRTP_KEY], theirs[SRTP_KEY];
        const int profile = dtls_keys(k->dtls, ours, theirs);
        if (profile) {
            k->srtp_out = srtp_new(profile, ours);
            k->srtp_in  = srtp_new(profile, theirs);
        }
    }
    if (k->sctp_port && !k->sctp)
        channels_start(k, now);
}

/**
 * Tell the page when ICE or DTLS stand otherwise than before.
 * @param k (RtcLink*) locked
 * @return (void)
 */
static void tell_state(RtcLink* k) {
    const RtcIceState ice   = ice_state(k->ice);
    const RtcDtlsState dtls = dtls_state(k->dtls);
    if (ice == k->ice_was && dtls == k->dtls_was)
        return;
    k->ice_was  = ice;
    k->dtls_was = dtls;
    link_news(k, (RtcNews){.what = RTC_STATE});
}

/**
 * Do what is due in all machines.
 * @param k (RtcLink*) locked
 * @param now (f64)
 * @return (f64) when to call again
 */
static f64 tick(RtcLink* k, f64 now) {
    f64 next = gather_tick(k, now);
    next     = MIN(next, ice_tick(k->ice, now));
    secure(k, now);
    next = MIN(next, dtls_tick(k->dtls, now));
    if (k->sctp)
        next = MIN(next, sctp_tick(k->sctp, now));
    next = MIN(next, media_tick(k, now));
    tell_state(k);
    return next;
}

/**
 * Hear what became of the name of a way.
 * @param w (Way*)
 * @return (void)
 */
static void hear_name(Way* w) {
    if (!w->name || names_run(w->name))
        return;
    names_free(w->name);
    w->name = NULL;
}

/**
 * The thread of a connection.
 * @param ud (void*) RtcLink
 * @return (void*)
 */
static void* run(void* ud) {
    RtcLink* k = ud;
    pthread_mutex_lock(&k->lock);
    while (!k->dead) {
        f64 next = tick(k, now_ms());
        pthread_mutex_unlock(&k->lock);
        next = MIN(next, media_play(k, now_ms()));
        pthread_mutex_lock(&k->lock);
        RtcWait p[1 + 2 * WAYS + RELAYS];
        int what[1 + 2 * WAYS + RELAYS], n = 1;
        p[0] = (RtcWait){.fd = k->wake.fd};
        for (int i = 0; i < WAYS; i++) {
            if (k->way[i].fd >= 0) {
                what[n] = i;
                p[n++]  = (RtcWait){.fd = k->way[i].fd};
            }
            if (k->way[i].name) {
                what[n] = WAYS + i;
                p[n++]  = (RtcWait){.fd = names_fd(k->way[i].name)};
            }
        }
        for (int i = 0; i < k->nrelays; i++)
            if (k->relay[i].stream) {
                what[n] = 2 * WAYS + i;
                p[n++]  = rtc_stream_waits(k->relay[i].stream);
            }
        pthread_mutex_unlock(&k->lock);
        rtc_wait(p, n, next - now_ms());
        pthread_mutex_lock(&k->lock);
        if (p[0].ready)
            os_bell_quiet(&k->wake);
        for (int i = 1; i < n && !k->dead; i++) {
            if (!p[i].ready)
                continue;
            if (what[i] < WAYS)
                read_way(k, what[i], now_ms());
            else if (what[i] >= 2 * WAYS)
                read_relay(k, what[i] - 2 * WAYS);
            else
                hear_name(&k->way[what[i] - WAYS]);
        }
        gather_found(k, now_ms());
    }
    pthread_mutex_unlock(&k->lock);
    return NULL;
}

/**
 * Make a connection that does nothing yet: no socket is opened and nobody is asked.
 * @param c (RtcIdentity*) gets a reference
 * @param news (void (*)(void* ud))
 * @param ud (void*)
 * @return (RtcLink*)
 */
RtcLink* rtc_new(RtcIdentity* c, void (*news)(void* ud), void* ud) {
    RtcLink* k    = xcalloc(1, sizeof *k);
    k->news       = news;
    k->ud         = ud;
    k->desk       = xcalloc(1, sizeof *k->desk);
    k->desk->refs = 1;
    k->desk->k    = k;
    k->ssrc       = rtc_random();
    k->way[0].fd = k->way[1].fd = -1;
    pthread_mutex_init(&k->desk->lock, NULL);
    pthread_mutex_init(&k->lock, NULL);
    k->ice  = ice_new(&(IceHost){k, link_send});
    k->dtls = dtls_new(c, &(DtlsHost){k, on_dtls_send, on_dtls_data, NULL});
    snprintf(k->cname, sizeof k->cname, "%08x%08x", rtc_random(), rtc_random());
    rate_init(&k->rate, 600e3);
    return k;
}

/**
 * End a connection.
 * @param k (RtcLink*) NULL is allowed
 * @return (void)
 */
void rtc_free(RtcLink* k) {
    if (!k)
        return;
    pthread_mutex_lock(&k->desk->lock);
    k->desk->k = NULL;
    pthread_mutex_unlock(&k->desk->lock);
    desk_unref(k->desk);
    for (int i = 0; i < RTC_TRACKS; i++)
        rtc_media_source(k, i, NULL);
    pthread_mutex_lock(&k->lock);
    k->dead = true;
    pthread_mutex_unlock(&k->lock);
    link_wake(k);
    if (k->running) {
        pthread_join(k->thread, NULL);
        atomic_fetch_sub(&g_running, 1);
    }
    channels_free(k);
    dtls_free(k->dtls);
    media_free(k);
    gather_free(k);
    net_gate_drop(k->g.gate);
    ice_free(k->ice);
    srtp_free(k->srtp_in);
    srtp_free(k->srtp_out);
    for (size_t i = k->list_at; i < k->list.n; i++)
        buf_free(&k->list.p[i].text);
    vec_free(&k->list);
    buf_free(&k->early);
    if (k->awake)
        os_bell_free(&k->wake);
    pthread_mutex_destroy(&k->lock);
    free(k);
}

/**
 * Start the thread.
 * @param k (RtcLink*) locked
 * @return (bool)
 */
static bool begin(RtcLink* k) {
    const bool many = atomic_fetch_add(&g_running, 1) >= MAX_RUNNING;
    k->awake |= !many && os_bell_new(&k->wake);
    if (many || !k->awake) {
        atomic_fetch_sub(&g_running, 1);
        LOGW("rtc", "there are too many connections");
        return false;
    }
    if (!pthread_create(&k->thread, NULL, run, k))
        return true;
    atomic_fetch_sub(&g_running, 1);
    return false;
}

/**
 * Look for our addresses.
 * @param k (RtcLink*)
 * @param g (const RtcGather*) copied
 * @return (void)
 */
void rtc_gather(RtcLink* k, const RtcGather* g) {
    pthread_mutex_lock(&k->lock);
    net_gate_drop(k->g.gate);
    k->g         = *g;
    k->gathering = true;
    k->gathered  = false;
    if (!k->running)
        k->running = begin(k);
    pthread_mutex_unlock(&k->lock);
    link_wake(k);
}

/**
 * Begin to look for a way anew; the one in use stays until then.
 * @param k (RtcLink*)
 * @return (void)
 */
void rtc_restart(RtcLink* k) {
    pthread_mutex_lock(&k->lock);
    ice_restart(k->ice);
    k->peer_done = false;
    pthread_mutex_unlock(&k->lock);
}

/**
 * Append our name and password.
 * @param k (RtcLink*)
 * @param name (Buf*)
 * @param password (Buf*)
 * @return (void)
 */
void rtc_credentials(RtcLink* k, Buf* name, Buf* password) {
    pthread_mutex_lock(&k->lock);
    buf_puts(name, ice_name(k->ice));
    buf_puts(password, ice_password(k->ice));
    pthread_mutex_unlock(&k->lock);
}

/**
 * Say who decides which way is taken: the one that made the first offer.
 * @param k (RtcLink*)
 * @param controlling (bool)
 * @return (void)
 */
void rtc_lead(RtcLink* k, bool controlling) {
    pthread_mutex_lock(&k->lock);
    ice_lead(k->ice, controlling);
    pthread_mutex_unlock(&k->lock);
}

/**
 * Keep the link's own sockets from addresses of this computer or its network that the page may not
 * reach, candidates and servers alike.
 * @param k (RtcLink*)
 * @param shut (u8) NEAR_ bits that nothing is sent to
 * @param waiting (u8) of those, what the user may yet allow
 * @return (void)
 */
void rtc_shut(RtcLink* k, u8 shut, u8 waiting) {
    pthread_mutex_lock(&k->lock);
    ice_shut(k->ice, shut, waiting);
    pthread_mutex_unlock(&k->lock);
    link_wake(k);
}

/**
 * Tell what kinds of addresses were kept from, which the user can be asked about.
 * @param k (RtcLink*)
 * @return (u8) NEAR_ bits
 */
u8 rtc_wanted(RtcLink* k) {
    pthread_mutex_lock(&k->lock);
    const u8 wanted = ice_wanted(k->ice);
    pthread_mutex_unlock(&k->lock);
    return wanted;
}

/**
 * Take over name and password of the other end.
 * @param k (RtcLink*)
 * @param name (Str)
 * @param password (Str)
 * @param lite (bool)
 * @return (void)
 */
void rtc_peer(RtcLink* k, Str name, Str password, bool lite) {
    pthread_mutex_lock(&k->lock);
    ice_peer(k->ice, name, password, lite);
    pthread_mutex_unlock(&k->lock);
    link_wake(k);
}

/**
 * The other end has said that it has no more candidates.
 * @param k (RtcLink*)
 * @return (void)
 */
void rtc_peer_done(RtcLink* k) {
    pthread_mutex_lock(&k->lock);
    k->peer_done = true;
    pthread_mutex_unlock(&k->lock);
}

/**
 * Add a fingerprint that the certificate of the other end may have.
 * @param k (RtcLink*)
 * @param algorithm (Str)
 * @param value (Str)
 * @return (void)
 */
void rtc_fingerprint(RtcLink* k, Str algorithm, Str value) {
    pthread_mutex_lock(&k->lock);
    dtls_peer(k->dtls, algorithm, value);
    pthread_mutex_unlock(&k->lock);
}

/**
 * Let DTLS begin as soon as there is a way.
 * @param k (RtcLink*)
 * @param client (bool)
 * @return (void)
 */
void rtc_begin(RtcLink* k, bool client) {
    pthread_mutex_lock(&k->lock);
    if (!k->begin)
        k->client = client;
    k->begin = true;
    pthread_mutex_unlock(&k->lock);
    link_wake(k);
}

/**
 * Return the name of our end in reports: random for each connection.
 * @param k (const RtcLink*)
 * @return (const char*)
 */
const char* rtc_cname(const RtcLink* k) { return k->cname; }

/**
 * Return how ICE stands.
 * @param k (RtcLink*)
 * @return (RtcIceState)
 */
RtcIceState rtc_ice_state(RtcLink* k) {
    pthread_mutex_lock(&k->lock);
    const RtcIceState s = k->ice_was;
    pthread_mutex_unlock(&k->lock);
    return s;
}

/**
 * Return how DTLS stands.
 * @param k (RtcLink*)
 * @return (RtcDtlsState)
 */
RtcDtlsState rtc_dtls_state(RtcLink* k) {
    pthread_mutex_lock(&k->lock);
    const RtcDtlsState s = k->dtls_was;
    pthread_mutex_unlock(&k->lock);
    return s;
}

/**
 * Tell whether we began, or shall begin, with DTLS.
 * @param k (RtcLink*)
 * @return (bool)
 */
bool rtc_dtls_client(RtcLink* k) {
    pthread_mutex_lock(&k->lock);
    const bool client = k->client;
    pthread_mutex_unlock(&k->lock);
    return client;
}

/**
 * Return what is known about the connection.
 * @param k (RtcLink*)
 * @param out (RtcStats*)
 * @return (void)
 */
void rtc_stats(RtcLink* k, RtcStats* out) {
    pthread_mutex_lock(&k->lock);
    *out = (RtcStats){.sent         = k->sent,
                      .got          = k->got,
                      .packets_sent = k->packets_sent,
                      .packets_got  = k->packets_got,
                      .rtt          = ice_rtt(k->ice),
                      .rate         = k->rate.target};
    ice_way(k->ice, &out->own, &out->peer, &out->via);
    pthread_mutex_unlock(&k->lock);
}
