#include "link.h"
#include "net.h"
#include "os.h"
#include <math.h>
#include <openssl/rand.h>

#define GATHER_MS 8000.
#define ASK_MS 300.
#define GATE_MS 1000.

enum { HOST = 126, REFLECTED = 100, RELAYED = 2, QUERY_TRIES = 6 };

/**
 * Return the priority of a candidate.
 * @param type (u32)
 * @param family (int)
 * @param server (int)
 * @return (u32)
 */
static u32 priority(u32 type, int family, int server) {
    return type << 24 | (u32)((family == 6 ? 65535 : 65279) - server) << 8 | 255;
}

typedef struct Lookup {
    Desk* desk;
    char host[256];
    Found f;
} Lookup;

/**
 * Look a name up; that may take long and cannot be ended, so it has a thread of its own.
 * @param ud (void*) Lookup
 * @return (void*)
 */
static void* look_up(void* ud) {
    Lookup* l = ud;
    l->f.n    = rtc_lookup(l->host, l->f.family, l->f.addr, (int)ARRAY_LEN(l->f.addr));
    for (int i = 0; i < l->f.n; i++)
        l->f.addr[i].port = (u16)l->f.port;
    pthread_mutex_lock(&l->desk->lock);
    RtcLink* k = l->desk->k;
    if (k) {
        pthread_mutex_lock(&k->lock);
        vec_push(&k->found, l->f);
        pthread_mutex_unlock(&k->lock);
        link_wake(k);
    }
    pthread_mutex_unlock(&l->desk->lock);
    desk_unref(l->desk);
    free(l);
    return NULL;
}

/**
 * Have a name looked up.
 * @param k (RtcLink*) locked
 * @param host (Str)
 * @param f (Found) what the answer is for
 * @return (bool)
 */
static bool begin_lookup(RtcLink* k, Str host, Found f) {
    if (k->lookups >= MAX_LOOKUPS)
        return false;
    Lookup* l = xcalloc(1, sizeof *l);
    l->desk   = desk_ref(k->desk);
    l->f      = f;
    snprintf(l->host, sizeof l->host, STR_FMT, STR_ARG(host));
    if (!os_thread(look_up, l, 0)) {
        desk_unref(l->desk);
        free(l);
        return false;
    }
    k->lookups++;
    return true;
}

/**
 * Look for the address behind the name of a candidate.
 * @param k (RtcLink*) locked
 * @param host (Str) of mDNS
 * @param prio (u32)
 * @param port (int)
 * @return (bool)
 */
static bool look_for(RtcLink* k, Str host, u32 prio, int port) {
    bool ok = true;
    if (!k->running) {
        Later l = {.priority = prio, .port = port};
        snprintf(l.host, sizeof l.host, STR_FMT, STR_ARG(host));
        ok = k->later.n < MAX_LOOKUPS;
        if (ok)
            vec_push(&k->later, l);
        return ok;
    }
    for (int family = 4; family <= 6; family += 2)
        ok &= begin_lookup(k, host,
                           (Found){.server = -1, .priority = prio, .port = port, .family = family});
    return ok;
}

/**
 * Tell the page about a candidate.
 * @param k (RtcLink*) locked
 * @param host (const char*) address or name
 * @param port (int)
 * @param type (const char*)
 * @param prio (u32)
 * @param family (int)
 * @return (void)
 */
static void tell(RtcLink* k, const char* host, int port, const char* type, u32 prio, int family) {
    RtcNews n = {.what = RTC_CANDIDATE};
    buf_printf(&n.text, "candidate:%u 1 udp %u %s %d typ %s%s", (prio >> 24) * 10 + (u32)family,
               prio, host, port, type,
               strcmp(type, "host") ? (family == 6 ? " raddr :: rport 0" : " raddr 0.0.0.0 rport 0")
                                    : "");
    link_news(k, n);
}

/**
 * Others can ask for the name of a way now, or not.
 * @param ud (void*) RtcLink, locked
 * @param name (Str)
 * @param ok (bool)
 * @return (void)
 */
static void on_name(void* ud, Str name, bool ok) {
    RtcLink* k = ud;
    for (int i = 0; i < WAYS; i++) {
        Way* w = &k->way[i];
        if (w->fd < 0 || !str_eq(str_c(w->text), name))
            continue;
        w->told = true;
        if (ok)
            tell(k, w->text, w->own.port, "host", priority(HOST, w->own.family, 0), w->own.family);
    }
}

/**
 * Open a socket on one address of ours, and give that a name.
 * @param k (RtcLink*) locked
 * @param i (int) the way
 * @param own (const RtcAddr*) without a port
 * @return (void)
 */
static void open_way(RtcLink* k, int i, const RtcAddr* own) {
    Way* w = &k->way[i];
    w->own = *own;
    w->fd  = rtc_udp_new(&w->own);
    if (w->fd < 0)
        return;
    u8 b[16];
    RAND_bytes(b, sizeof b);
    snprintf(w->text, sizeof w->text,
             "%02x%02x%02x%02x-%02x%02x-4%01x%02x-a%01x%02x-%02x%02x%02x%02x%02x%02x.local", b[0],
             b[1], b[2], b[3], b[4], b[5], b[6] & 15, b[7], b[8] & 15, b[9], b[10], b[11], b[12],
             b[13], b[14], b[15]);
}

/**
 * Leave all relays.
 * @param k (RtcLink*) locked
 * @return (void)
 */
static void leave_relays(RtcLink* k) {
    for (int i = 0; i < k->nrelays; i++) {
        turn_free(k->relay[i].turn);
        rtc_stream_free(k->relay[i].stream);
        k->relay[i] = (Relay){0};
    }
    k->nrelays = 0;
}

/**
 * Close a socket whose address is ours no more.
 * @param k (RtcLink*) locked
 * @param i (int) the way
 * @return (void)
 */
void gather_close(RtcLink* k, int i) {
    Way* w = &k->way[i];
    names_free(w->name);
    if (w->fd >= 0)
        os_sock_close(w->fd);
    *w = (Way){.fd = -1};
}

/**
 * Open the ways that lead toward the page: with a page on this computer nothing leaves it.
 * @param k (RtcLink*) locked
 * @return (void)
 */
static void open_ways(RtcLink* k) {
    const Str host = str_c(k->g.toward);
    RtcAddr to[2]  = {0}, own;
    int n          = 0;
    if (str_eq(host, S("localhost")) || str_ends(host, S(".localhost")))
        n = rtc_addr_parse(S("127.0.0.1"), 0, &to[0]);
    else if (host.n && host.p[0] == '[')
        n = rtc_addr_parse(str_sub(host, 1, host.n - 1), 0, &to[0]);
    else if (rtc_addr_parse(host, 0, &to[0]))
        n = 1;
    if (!n) {
        rtc_addr_parse(S("192.0.2.1"), 0, &to[0]);
        rtc_addr_parse(S("2001:db8::1"), 0, &to[1]);
        n = 2;
    }
    for (int i = 0; i < n; i++) {
        const Way* w = &k->way[i];
        if (!rtc_route(&to[i], &own) || (w->fd >= 0 && !memcmp(w->own.ip, own.ip, sizeof own.ip)))
            continue;
        leave_relays(k);
        gather_close(k, i);
        open_way(k, i, &own);
    }
}

/**
 * Ask the servers when their addresses are known.
 * @param k (RtcLink*) locked
 * @param f (const Found*)
 * @param now (f64)
 * @return (void)
 */
static void ask_server(RtcLink* k, const Found* f, f64 now) {
    const RtcServer* s = &k->g.servers[f->server];
    bool used[WAYS]    = {false};
    for (int i = 0; i < f->n; i++)
        for (int w = 0; w < WAYS; w++) {
            if (k->way[w].fd < 0 || k->way[w].own.family != f->addr[i].family || used[w] ||
                ice_barred(k->ice, &f->addr[i]))
                continue;
            used[w] = true;
            if (!s->turn) {
                Query q = {.way = w, .server = f->addr[i], .due = now};
                RAND_bytes(q.id, sizeof q.id);
                vec_push(&k->queries, q);
            } else if (k->nrelays < RELAYS) {
                Relay* r  = &k->relay[k->nrelays];
                r->k      = k;
                r->way    = w;
                r->server = f->addr[i];
                r->number = f->server;
                r->by     = s->by;
                r->told   = false;
                k->nrelays++;
            }
        }
}

/**
 * TurnHost.send.
 * @param ud (void*) Relay
 * @param packet (Str)
 * @return (void)
 */
static void to_relay(void* ud, Str packet) {
    const Relay* r = ud;
    if (r->stream) {
        rtc_stream_send(r->stream, packet);
        r->k->sent += packet.n;
        r->k->packets_sent++;
    } else
        link_send(r->k, r->way, &r->server, packet);
}

/**
 * Begin to gather.
 * @param k (RtcLink*) locked
 * @param now (f64)
 * @return (void)
 */
static void begin(RtcLink* k, f64 now) {
    k->gathering  = false;
    k->gather_end = now + GATHER_MS;
    open_ways(k);
    for (size_t i = 0; i < k->later.n; i++)
        look_for(k, str_c(k->later.p[i].host), k->later.p[i].priority, k->later.p[i].port);
    k->later.n = 0;
    for (int i = 0; i < WAYS; i++) {
        Way* w = &k->way[i];
        if (w->fd < 0 || k->g.relay_only)
            continue;
        ice_open(k->ice, i, &w->own, priority(HOST, w->own.family, 0));
        if (w->name)
            on_name(k, str_c(w->text), true);
        else
            w->name = names_new(&w->own, str_c(w->text), on_name, k);
    }
    k->queries.n = 0;
    bool there   = false;
    for (int i = 0; i < k->nrelays; i++) {
        there |= k->relay[i].turn && turn_state(k->relay[i].turn) == TURN_OPEN;
        k->relay[i].told = false;
    }
    if (!there)
        leave_relays(k);
    for (int i = 0; i < k->g.nservers; i++) {
        const RtcServer* s = &k->g.servers[i];
        Found f            = {.server = i, .port = s->port};
        if (s->turn && k->nrelays)
            continue;
        if (!s->turn && k->g.relay_only)
            continue;
        if (rtc_addr_parse(str_c(s->host), s->port, &f.addr[0])) {
            f.n = 1;
            ask_server(k, &f, now);
        } else
            k->looking += begin_lookup(k, str_c(s->host), f);
    }
}

/**
 * Take what the helpers have found.
 * @param k (RtcLink*) locked
 * @param now (f64)
 * @return (void)
 */
void gather_found(RtcLink* k, f64 now) {
    for (size_t i = 0; i < k->found.n; i++) {
        const Found* f = &k->found.p[i];
        k->lookups--;
        if (f->server >= 0) {
            k->looking--;
            if (f->server < k->g.nservers)
                ask_server(k, f, now);
        } else
            for (int a = 0; a < f->n; a++)
                ice_candidate(k->ice, &f->addr[a], f->priority);
    }
    k->found.n = 0;
}

/**
 * Ask a server what our address is.
 * @param k (RtcLink*) locked
 * @param q (Query*)
 * @param now (f64)
 * @return (void)
 */
static void ask(RtcLink* k, Query* q, f64 now) {
    Buf b = {0};
    if (q->tries >= QUERY_TRIES) {
        q->over = true;
        return;
    }
    stun_begin(&b, STUN_BINDING | STUN_REQUEST, q->id);
    stun_end(&b, S(""));
    link_send(k, q->way, &q->server, buf_str(&b));
    buf_free(&b);
    q->due = now + ASK_MS * (1 << MIN(q->tries, 3));
    q->tries++;
}

/**
 * Begin with a relay.
 * @param k (RtcLink*) locked
 * @param r (Relay*)
 * @return (void)
 */
static void meet(RtcLink* k, Relay* r) {
    const RtcServer* s = &k->g.servers[r->number];
    r->turn =
        turn_new(&(TurnHost){r, to_relay, r->by != RTC_UDP}, str_c(s->user), str_c(s->password));
    if (r->by == RTC_UDP)
        return;
    SSL* tls = r->by == RTC_TLS && k->g.tls ? net_tls_session(k->g.tls, str_c(s->host)) : NULL;
    if (r->by == RTC_TLS && !tls)
        turn_break(r->turn);
    else
        r->stream = rtc_stream_new(&k->way[r->way].own, &r->server, tls);
}

/**
 * Do what is due for a relay, and tell its address once there is one.
 * @param k (RtcLink*) locked
 * @param i (int)
 * @param now (f64)
 * @return (f64) when to call again
 */
static f64 relay_tick(RtcLink* k, int i, f64 now) {
    Relay* r = &k->relay[i];
    f64 next = INFINITY;
    if (!r->turn)
        meet(k, r);
    if (r->stream && rtc_stream_over(r->stream))
        turn_break(r->turn);
    if (!r->stream || rtc_stream_ready(r->stream))
        next = turn_tick(r->turn, now);
    if (turn_state(r->turn) != TURN_OPEN || r->told)
        return next;
    const RtcAddr* a = turn_address(r->turn);
    const u32 p      = priority((u32)(RELAYED - (int)r->by), a->family, i);
    char text[48];
    rtc_addr_text(a, text);
    r->told = true;
    ice_open(k->ice, WAYS + i, a, p);
    tell(k, text, a->port, "relay", p, a->family);
    return next;
}

/**
 * Close all that is open: there is a proxy now, and calls cannot go through one.
 * @param k (RtcLink*) locked
 * @param now (f64)
 * @return (void)
 */
static void close_all(RtcLink* k, f64 now) {
    if (k->gathering)
        k->gather_end = now;
    k->gathering = false;
    leave_relays(k);
    for (int i = 0; i < WAYS; i++)
        gather_close(k, i);
    k->queries.n = k->found.n = k->later.n = 0;
}

/**
 * Do what is due.
 * @param k (RtcLink*) locked
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 gather_tick(RtcLink* k, f64 now) {
    f64 next = INFINITY;
    if (net_gate_shut(k->g.gate))
        close_all(k, now);
    else if (k->gathering)
        begin(k, now);
    if (k->g.gate)
        next = now + GATE_MS;
    bool busy = k->looking > 0;
    for (size_t i = 0; i < k->queries.n; i++) {
        Query* q = &k->queries.p[i];
        if (!q->over && now >= q->due)
            ask(k, q, now);
        busy |= !q->over;
        next = q->over ? next : MIN(next, q->due);
    }
    for (int i = 0; i < k->nrelays; i++) {
        next = MIN(next, relay_tick(k, i, now));
        busy |= turn_state(k->relay[i].turn) == TURN_ASKING;
    }
    for (int i = 0; i < WAYS; i++)
        busy |= k->way[i].name && !k->gathered && k->gather_end - now > GATHER_MS - 1500 &&
                !k->g.relay_only && !k->way[i].told;
    if (k->gather_end > 0 && !k->gathered && (!busy || now > k->gather_end)) {
        k->gathered = true;
        link_news(k, (RtcNews){.what = RTC_GATHERED});
    }
    if (k->gathered && k->peer_done && !k->lookups)
        ice_no_more(k->ice);
    if (ice_wanted(k->ice) != k->told_wanted) {
        k->told_wanted = ice_wanted(k->ice);
        link_news(k, (RtcNews){.what = RTC_NEAR});
    }
    return k->gathered || !(k->gather_end > 0) ? next : MIN(next, now + 100);
}

/**
 * Take the answer of a server.
 * @param k (RtcLink*) locked
 * @param way (int)
 * @param from (const RtcAddr*)
 * @param packet (Str)
 * @param now (f64)
 * @return (bool) false when it is something else
 */
bool gather_packet(RtcLink* k, int way, const RtcAddr* from, Str packet, f64 now) {
    Stun m;
    RtcAddr seen;
    UNUSED(now);
    if (!stun_is(packet) || !stun_parse(packet, &m) || (m.type & STUN_CLASS) == STUN_REQUEST)
        return false;
    for (size_t i = 0; i < k->queries.n; i++) {
        Query* q = &k->queries.p[i];
        if (q->way != way || memcmp(q->id, m.id, 12) || !rtc_addr_same(&q->server, from))
            continue;
        if (!q->over && m.type == (STUN_BINDING | STUN_SUCCESS) &&
            stun_address(&m, AT_MAPPED, &seen)) {
            char text[48];
            rtc_addr_text(&seen, text);
            bool twice = false;
            for (size_t o = 0; o < k->queries.n; o++)
                twice |= o != i && k->queries.p[o].over && k->queries.p[o].tries < 0 &&
                         k->queries.p[o].way == way;
            if (!twice)
                tell(k, text, seen.port, "srflx", priority(REFLECTED, seen.family, 0), seen.family);
            q->tries = -1;
        }
        q->over = true;
        return true;
    }
    return false;
}

/**
 * Read a candidate: "candidate:1 1 udp 2130706431 HOST PORT typ host ...".
 * @param k (RtcLink*)
 * @param text (Str)
 * @return (bool) false when it is of no use: TCP, another component, damaged
 */
bool rtc_candidate(RtcLink* k, Str text) {
    Str word[8];
    int n = 0;
    if (str_starts(text, S("a=")))
        text = str_sub(text, 2, text.n);
    for (size_t i = 0; i < text.n && n < 8;) {
        const size_t from = i;
        while (i < text.n && text.p[i] != ' ')
            i++;
        word[n++] = str_sub(text, from, i);
        i++;
    }
    if (n < 8 || !str_starts(word[0], S("candidate:")) || !str_eq(word[1], S("1")) ||
        !str_ieq(word[2], S("udp")))
        return false;
    u64 number[2] = {0};
    for (int w = 0; w < 2; w++)
        for (size_t i = 0; i < word[w ? 5 : 3].n; i++) {
            const char c = word[w ? 5 : 3].p[i];
            if (!ch_digit(c) || number[w] > UINT32_MAX)
                return false;
            number[w] = number[w] * 10 + (u64)(c - '0');
        }
    RtcAddr a;
    bool ok = number[1] > 0 && number[1] < 65536;
    pthread_mutex_lock(&k->lock);
    if (ok && rtc_addr_parse(word[4], (int)number[1], &a))
        ice_candidate(k->ice, &a, (u32)number[0]);
    else if (ok && str_ends(word[4], S(".local")) && word[4].n < sizeof((Later*)0)->host)
        ok = look_for(k, word[4], (u32)number[0], (int)number[1]);
    else
        ok = false;
    pthread_mutex_unlock(&k->lock);
    link_wake(k);
    return ok;
}

/**
 * Close the sockets, take the names back and leave the relays.
 * @param k (RtcLink*) without its thread
 * @return (void)
 */
void gather_free(RtcLink* k) {
    leave_relays(k);
    for (int i = 0; i < WAYS; i++)
        gather_close(k, i);
    vec_free(&k->queries);
    vec_free(&k->found);
    vec_free(&k->later);
}
