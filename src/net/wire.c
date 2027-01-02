#include "internal.h"
#include "wire.h"

#define START_MS 20000.0
#define QUIET_MS 10000.0
#define SIGN_MS 20000.0
#define QUIET_MOST_MS 300000.0
#define SLEPT_MS 5000.0
#define LOSS_WINDOW_MS 60000.0
#define WAIT_MOST_MS 30000.0
#define SETTINGS_MS 2000.0
#define GRACE_MS 1000.0
#define NEARBY_MS 30000.0
#define NOBODY_MS 3000.0
#define PATIENCE_MS 5000.0

enum {
    AT_ONCE        = 3,
    TURN_MESSAGES  = 256,
    STARTING_LOOK  = 50,
    PAUSED_MOST    = 32 << 20,
    CERTIFICATES   = 10,
    STATUS_LEAST   = 200,
    STATUS_UPGRADE = 101,
    WAYS_ASKED     = 8,
    WAYS_POLL_MS   = 20,
    WAYS_NAMED     = 64,
    WAYS_SHARE     = 4,
    WAYS_BURST     = 16,
    WAYS_A_SECOND  = 4,
    URL_NAMED      = 1024
};

#define LOST "http: the process that has the connections has ended"
#define CHANGED "http: the settings of the network have changed"

typedef struct Nearby {
    OsAddr a[WIRE_KNOWN];
    size_t n;
    const char* error;
    bool pending;
    f64 until;
} Nearby;

struct WireEnd {
    WireEnd* next;
    u64 id;
    Xfer* x;
    const char* error;
    bool sent, again, connect_only, taken;
    bool decoding, coded;
    Str coding, body;
    size_t pushed;
    u64 since_pause;
    size_t plain;
    WireQueue out;
    Xfer ahead;
    Buf text;
};

typedef struct Asked {
    u64 id;
    u32 kind, port, to_port;
    Str host, to;
    f64 until;
} Asked;

typedef struct Named {
    Str by, host;
    int port;
    f64 until;
} Named;

struct Wire {
    const NetProcess* how;
    void* process;
    IpcChannel* c;
    bool ready, broken, more, asked;
    f64 heard, asked_at, started, not_before;
    f64 quiet;
    int losses;
    f64 loss_at;
    u32 round;
    _Atomic i64 lost;
    _Atomic i64 number;
    bool judging;
    u64 ids;
    WireEnd* all;
    Buf dns, dns_host;
    int dns_port;
    const Proxy* dns_proxy;
    const Proxy* dns_gone;
    Asked ways[WAYS_ASKED];
    size_t nways;
    Named named[WAYS_NAMED];
    f64 ways_may, ways_at;
    _Atomic i64 ways_refused;
    u64 settings;
    f64 looked, outdated;
    Map nearby;
};

/**
 * Return a Wire without a process.
 * @param how (const NetProcess*)
 * @return (struct Wire*)
 */
struct Wire* netwire_make(const NetProcess* how) {
    struct Wire* w = xcalloc(1, sizeof *w);
    w->how         = how;
    return w;
}

/**
 * Return how often the process has been started again.
 * @param n (const Net*)
 * @return (i64) -1 when there is none
 */
i64 net_restarts(const Net* n) { return n->wire ? atomic_load(&n->wire->lost) : -1; }

/**
 * Return the number of the process with the connections.
 * @param n (const Net*)
 * @return (i64) 0 when there is none
 */
i64 net_process_number(const Net* n) { return n->wire ? atomic_load(&n->wire->number) : 0; }

/**
 * Return how many questions about ways were not taken from the process.
 * @param n (const Net*)
 * @return (i64) -1 when there is none
 */
i64 net_ways_refused(const Net* n) { return n->wire ? atomic_load(&n->wire->ways_refused) : -1; }

/**
 * Forget a question about a way.
 * @param w (struct Wire*)
 * @param i (size_t)
 * @return (void)
 */
static void way_drop(struct Wire* w, size_t i) {
    str_free(&w->ways[i].host);
    str_free(&w->ways[i].to);
    memmove(w->ways + i, w->ways + i + 1, (--w->nways - i) * sizeof *w->ways);
}

/**
 * Take an exchange off the list, and let go of its Xfer.
 * @param w (struct Wire*)
 * @param e (WireEnd*)
 * @return (void)
 */
static void end_free(struct Wire* w, WireEnd* e) {
    for (WireEnd** p = &w->all; *p; p = &(*p)->next)
        if (*p == e) {
            *p = e->next;
            break;
        }
    if (e->x) {
        e->x->wire   = NULL;
        e->x->active = false;
    }
    netwire_queue_free(&e->out);
    buf_free(&e->text);
    free(e);
}

/**
 * End an exchange and tell its owner, who may start others or cancel them.
 * @param w (struct Wire*)
 * @param e (WireEnd*)
 * @param error (const char*) NULL: none
 * @return (void)
 */
static void end_done(struct Wire* w, WireEnd* e, const char* error) {
    Xfer* x          = e->x;
    const bool taken = e->taken, heard = x && !e->connect_only;
    end_free(w, e);
    if (heard && taken)
        ws_wire_end(x->owner, 1006, S(""), false, false);
    else if (heard && !proxy_next(x, error))
        x->ops->done(x, error);
}

/**
 * Start the process; what is asked meanwhile waits for it.
 * @param n (Net*)
 * @return (void)
 */
void netwire_open(Net* n) {
    struct Wire* w = n->wire;
    w->settings    = w->how->settings ? w->how->settings() : 0;
    w->looked      = now_ms();
    w->outdated    = 0;
    w->process     = w->how->start();
    w->c           = w->process ? w->how->channel(w->process) : NULL;
    w->ready = w->broken = w->asked = w->judging = false;
    atomic_store(&w->number, w->process ? w->how->number(w->process) : 0);
    w->started = w->heard = now_ms();
    w->round++;
    if (w->c)
        os_loop_add(n->loop, (int)ipc_waits(w->c), n);
    else
        w->broken = true;
}

/**
 * End the process.
 * @param n (Net*)
 * @return (void)
 */
static void close_process(Net* n) {
    struct Wire* w = n->wire;
    if (w->c)
        os_loop_remove(n->loop, (int)ipc_waits(w->c));
    atomic_store(&w->number, 0);
    if (w->process)
        w->how->end(w->process);
    w->process = NULL;
    w->c       = NULL;
    w->ready   = false;
    while (w->nways)
        way_drop(w, 0);
    for (size_t i = 0; i < WAYS_NAMED; i++) {
        str_free(&w->named[i].by);
        str_free(&w->named[i].host);
        w->named[i] = (Named){0};
    }
}

/**
 * End the process for good.
 * @param n (Net*)
 * @return (void)
 */
void netwire_free(Net* n) {
    struct Wire* w = n->wire;
    close_process(n);
    while (w->all)
        end_free(w, w->all);
    buf_free(&w->dns);
    buf_free(&w->dns_host);
    for (size_t i = 0; i < w->nearby.cap; i++)
        if (w->nearby.ents[i].used)
            free(w->nearby.ents[i].val);
    map_free(&w->nearby);
    free(w);
    n->wire = NULL;
}

/**
 * Tell whether an exchange can be asked for once more: nothing of an answer has come, and asking
 * twice does no harm.
 * @param e (const WireEnd*)
 * @return (bool)
 */
static bool repeatable(const WireEnd* e) {
    const Xfer* x = e->x;
    if (!x || e->again || e->taken || x->ws)
        return false;
    return e->decoding
               ? !e->plain
               : !x->got_head && (str_eq(x->method, S("GET")) || str_eq(x->method, S("HEAD")) ||
                                  str_eq(x->method, S("OPTIONS")));
}

/**
 * Have what the process was doing done by the next one, or fail where that must not be.
 * @param w (struct Wire*)
 * @param why (const char*) not copied
 * @return (void)
 */
static void drop_sent(struct Wire* w, const char* why) {
    for (WireEnd* e = w->all; e; e = e->next) {
        if (e->error || (!e->sent && e->x))
            continue;
        if (repeatable(e)) {
            e->again = true;
            e->sent  = false;
        } else
            e->error = why;
    }
}

/**
 * Give up a process that has ended, broken a rule or gone silent.
 * @param n (Net*)
 * @param why (const char*)
 * @return (void)
 */
static void lose(Net* n, const char* why) {
    struct Wire* w = n->wire;
    const f64 now  = now_ms();
    LOGW("net", "the network process is lost: %s", why);
    close_process(n);
    w->broken     = false;
    w->losses     = now - w->loss_at < LOSS_WINDOW_MS ? w->losses + 1 : 1;
    w->loss_at    = now;
    w->not_before = w->losses <= AT_ONCE
                        ? now
                        : now + MIN(1000.0 * (1 << MIN(w->losses - AT_ONCE - 1, 5)), WAIT_MOST_MS);
    atomic_fetch_add(&w->lost, 1);
    drop_sent(w, LOST);
}

/**
 * Look whether names are looked up differently since the process was started.
 * @param w (struct Wire*)
 * @return (void)
 */
static void look_at_settings(struct Wire* w) {
    const f64 now = now_ms();
    if (!w->how->settings || w->outdated || !w->process || now - w->looked < SETTINGS_MS)
        return;
    w->looked = now;
    if (w->how->settings() != w->settings)
        w->outdated = now;
}

/**
 * Put a new process in the place of one with outdated settings, once it is idle or had its time.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
static void renew(Net* n, f64 now, f64* wake) {
    struct Wire* w = n->wire;
    bool busy      = false;
    if (!w->outdated || !w->process)
        return;
    for (const WireEnd* e = w->all; e; e = e->next)
        busy |= e->sent;
    if (busy && now < w->outdated + GRACE_MS) {
        *wake = MIN(*wake, w->outdated + GRACE_MS);
        return;
    }
    LOGI("net", "a new network process, as the settings for names have changed");
    close_process(n);
    drop_sent(w, CHANGED);
    netwire_open(n);
}

/**
 * Send a message to the process; it is given up at the next turn when that cannot be.
 * @param w (struct Wire*)
 * @param id (WireMessage)
 * @param body (const void*)
 * @return (void)
 */
static void tell(struct Wire* w, WireMessage id, const void* body) {
    if (w->ready && !w->broken && !ipc_send(w->c, id, 0, body))
        w->broken = true;
}

/**
 * Tell whether the process has something to do that it ought to speak about.
 * @param w (const struct Wire*)
 * @return (bool)
 */
static bool is_busy(const struct Wire* w) {
    for (const WireEnd* e = w->all; e; e = e->next)
        if (e->sent && !e->taken)
            return true;
    return false;
}

/**
 * Make the entry of an exchange, behind the others.
 * @param n (Net*)
 * @param x (Xfer*)
 * @return (WireEnd*)
 */
static WireEnd* end_new(Net* n, Xfer* x) {
    struct Wire* w = n->wire;
    WireEnd* e     = xcalloc(1, sizeof *e);
    WireEnd** p    = &w->all;
    if (!is_busy(w))
        w->heard = now_ms();
    w->quiet = QUIET_MS;
    while (*p)
        p = &(*p)->next;
    *p        = e;
    e->id     = ++w->ids;
    e->x      = x;
    x->net    = n;
    x->c      = NULL;
    x->wire   = e;
    x->active = true;
    return e;
}

/**
 * Send as much of a request as there is room for.
 * @param w (struct Wire*)
 * @param e (WireEnd*)
 * @return (void)
 */
static void push(struct Wire* w, WireEnd* e) {
    const Str body = e->decoding ? e->body : e->x ? e->x->body : S("");
    while (e->pushed < body.n && !w->broken && ipc_unsent(w->c) < WIRE_WAITING) {
        const Str part = str_sub(body, e->pushed, e->pushed + WIRE_PART);
        tell(w, WM_BODY, &(WmBytes){e->id, part});
        e->pushed += part.n;
    }
    f64 may = INFINITY;
    netwire_queue_send(&e->out, w->c, WM_SOCKET_SEND, e->id, &may);
    if (e->out.first == e->out.all.n || !e->out.all.p[e->out.first].close)
        return;
    const WirePiece* last = &e->out.all.p[e->out.first];
    const bool orphan     = last->orphan;
    tell(w, WM_SOCKET_CLOSE, &(WmClose){e->id, (u32)last->code, buf_str(&last->data), orphan});
    netwire_queue_next(&e->out);
    if (orphan)
        end_free(w, e);
}

/**
 * Tell the process which proxy leads to the name server.
 * @param w (struct Wire*)
 * @return (void)
 */
static void say_dns_proxy(struct Wire* w) {
    const Proxy* p = w->dns_proxy;
    tell(w, WM_DNS_PROXY,
         &(WmProxy){p ? p->kind : OS_PROXY_NONE, p ? (u32)p->port : 0, p ? p->host : S("")});
}

/**
 * Tell the process how to ask the name server that was chosen, when that is another way now.
 * @param n (Net*)
 * @return (void)
 */
static void tell_dns_proxy(Net* n) {
    struct Wire* w = n->wire;
    const Proxy* p = w->dns_host.n ? proxy_for(n, true, buf_str(&w->dns_host), w->dns_port) : NULL;
    if (p == w->dns_proxy)
        return;
    w->dns_proxy = p;
    say_dns_proxy(w);
}

/**
 * Tell whether a proxy is the one that a message names.
 * @param p (const Proxy*) or NULL
 * @param kind (u32)
 * @param host (Str)
 * @param port (u32)
 * @return (bool)
 */
static bool is_named(const Proxy* p, u32 kind, Str host, u32 port) {
    return p && p->kind == kind && (u32)p->port == port && str_eq(p->host, host);
}

/**
 * Take over that the proxy to the name server cannot be reached, and answer with what is next.
 * @param n (Net*)
 * @param m (const WmProxy*) from the process, which is believed only of a proxy it was told
 * @return (void)
 */
static void on_dns_gone(Net* n, const WmProxy* m) {
    struct Wire* w    = n->wire;
    const Proxy* gone = is_named(w->dns_proxy, m->kind, m->host, m->port)  ? w->dns_proxy
                        : is_named(w->dns_gone, m->kind, m->host, m->port) ? w->dns_gone
                                                                           : NULL;
    if (gone) {
        w->dns_proxy = proxy_after(n, gone, true, buf_str(&w->dns_host), w->dns_port);
        w->dns_gone  = gone;
    }
    say_dns_proxy(w);
}

/**
 * Answer the questions about ways for which the script has been heard.
 * @param n (Net*)
 * @return (void)
 */
static void answer_ways(Net* n) {
    struct Wire* w = n->wire;
    const f64 now  = now_ms();
    for (size_t i = 0; i < w->nways;) {
        const Asked a = w->ways[i];
        if (now >= a.until) {
            way_drop(w, i);
            continue;
        }
        if (proxy_waits(n, false, a.to, (int)a.to_port)) {
            i++;
            continue;
        }
        const Proxy* p = proxy_for(n, false, a.to, (int)a.to_port);
        if (is_named(p, a.kind, a.host, a.port))
            p = proxy_after(n, p, false, a.to, (int)a.to_port);
        tell(w, WM_WAY,
             &(WmWay){a.id, p ? p->kind : OS_PROXY_NONE, p ? (u32)p->port : 0, p ? p->host : S(""),
                      a.to_port, a.to});
        way_drop(w, i);
    }
}

/**
 * Count the names that the certificates of one domain hold.
 * @param w (const struct Wire*)
 * @param by (Str)
 * @param now (f64)
 * @return (size_t)
 */
static size_t names_held(const struct Wire* w, Str by, f64 now) {
    size_t held = 0;
    for (size_t i = 0; i < WAYS_NAMED; i++)
        held += w->named[i].until > now && str_eq(w->named[i].by, by);
    return held;
}

/**
 * Choose a name's slot: its own, its full domain's oldest, a free one or the crowd's oldest.
 * @param w (struct Wire*)
 * @param by (Str) domain of the server that showed the certificate
 * @param host (Str)
 * @param port (int)
 * @return (Named*)
 */
static Named* named_slot(struct Wire* w, Str by, Str host, int port) {
    const f64 now = now_ms();
    Named *unused = NULL, *mine = NULL, *crowd = NULL;
    size_t most = 0;
    for (size_t i = 0; i < WAYS_NAMED; i++) {
        Named* a = &w->named[i];
        if (a->until <= now) {
            unused = a;
            continue;
        }
        const bool own = str_eq(a->by, by);
        if (own && a->port == port && str_eq(a->host, host))
            return a;
        if (own && (!mine || a->until < mine->until))
            mine = a;
        const size_t held = names_held(w, a->by, now);
        if (held > most || (held == most && a->until < crowd->until)) {
            most  = held;
            crowd = a;
        }
    }
    if (names_held(w, by, now) >= WAYS_SHARE)
        return mine;
    return unused ? unused : crowd;
}

/**
 * Drop the one dot that may end a host.
 * @param host (Str)
 * @return (Str) a part of it
 */
static Str undotted(Str host) {
    host.n -= host.n && host.p[host.n - 1] == '.';
    return host;
}

/**
 * Keep the host that a certificate names as the place where its issuer's can be had.
 * @param w (struct Wire*)
 * @param server (Str) that showed the certificate
 * @param url (Str)
 * @return (void)
 */
static void way_name(struct Wire* w, Str server, Str url) {
    Url u;
    if (!url_parse(url, NULL, &u))
        return;
    if (!str_eq(u.scheme, S("http"))) {
        url_free(&u);
        return;
    }
    const Str domain = psl_registrable_domain(undotted(server));
    const Str by     = domain.n ? domain : undotted(server);
    const Str host   = undotted(u.host);
    const int port   = u.port >= 0 ? u.port : 80;
    Named* a         = named_slot(w, by, host, port);
    str_free(&a->by);
    str_free(&a->host);
    *a = (Named){str_own(by), str_own(host), port, now_ms() + 2 * ISSUER_ASK_MS};
    url_free(&u);
}

/**
 * Tell whether a certificate that was shown to us has named a host.
 * @param w (const struct Wire*)
 * @param host (Str)
 * @param port (u32)
 * @return (bool)
 */
static bool way_named(const struct Wire* w, Str host, u32 port) {
    for (size_t i = 0; i < WAYS_NAMED; i++)
        if (w->named[i].until > now_ms() && (u32)w->named[i].port == port &&
            str_ieq(w->named[i].host, undotted(host)))
            return true;
    return false;
}

/**
 * Keep a question about a way, if it may be asked, until it can be answered.
 * @param n (Net*)
 * @param m (const WmWay*)
 * @return (void)
 */
static void on_way_ask(Net* n, const WmWay* m) {
    struct Wire* w = n->wire;
    const f64 now  = now_ms();
    w->ways_may    = MIN(w->ways_may + (now - w->ways_at) * WAYS_A_SECOND / 1000, (f64)WAYS_BURST);
    w->ways_at     = now;
    if (w->ways_may < 1 || (proxy_scripted(n, false, m->to) && !way_named(w, m->to, m->to_port))) {
        atomic_fetch_add(&w->ways_refused, 1);
        return;
    }
    w->ways_may -= 1;
    if (w->nways == WAYS_ASKED)
        way_drop(w, 0);
    w->ways[w->nways++] = (Asked){
        m->id, m->kind, m->port, m->to_port, str_own(m->host), str_own(m->to), now + ISSUER_ASK_MS};
    answer_ways(n);
}

/**
 * Tell whether the way to the name server that was chosen is not known yet.
 * @param n (Net*)
 * @return (bool)
 */
bool netwire_dns_waits(Net* n) {
    const struct Wire* w = n->wire;
    return w->dns_host.n && proxy_waits(n, true, buf_str(&w->dns_host), w->dns_port);
}

/**
 * Tell the process what a proxy wants to know of us.
 * @param n (Net*)
 * @param p (const Proxy*)
 * @return (void)
 */
void netwire_proxy_login(Net* n, const Proxy* p) {
    tell(n->wire, WM_PROXY_LOGIN,
         &(WmProxyLogin){p->kind, (u32)p->port, p->host, p->user, p->password});
}

/**
 * Give the process a Kerberos token.
 * @param n (Net*)
 * @param id (u64)
 * @param token (Str)
 * @return (void)
 */
void netwire_token(Net* n, u64 id, Str token) { tell(n->wire, WM_TOKEN, &(WmBytes){id, token}); }

/**
 * Make a token that the process asks for, if it is for a proxy that we go through: it must not get
 * one for a server of its own choice.
 * @param n (Net*)
 * @param m (const WmBytes*) the host of the proxy
 * @return (void)
 */
static void on_token_ask(Net* n, const WmBytes* m) {
    const Proxy* p = n->proxies;
    while (p && !(p->kind != OS_PROXY_SOCKS5 && str_eq(p->host, m->bytes)))
        p = p->next;
    if (p)
        proxy_token_make(n, m->id, p->host);
    else
        netwire_token(n, m->id, S(""));
}

/**
 * The way that things go has changed.
 * @param n (Net*)
 * @return (void)
 */
void netwire_proxy_changed(Net* n) {
    if (n->wire->ready)
        tell_dns_proxy(n);
}

typedef struct Naming {
    Job j;
    char *host, *key;
    OsAddr a[WIRE_KNOWN];
    size_t n;
    OsLookup how;
} Naming;

/**
 * Look a name up on a helper thread and keep the first address of each kind.
 * @param j (Job*)
 * @return (void)
 */
static void name_work(Job* j) {
    Naming* g = (Naming*)j;
    OsAddr all[16];
    size_t n;
    g->how = os_lookup(g->host, all, ARRAY_LEN(all), &n);
    for (size_t i = 0; i < n && g->n < WIRE_KNOWN; i++)
        if (!g->n || g->a[0].v6 != all[i].v6)
            g->a[g->n++] = all[i];
}

/**
 * Free a question for a name.
 * @param j (Job*)
 * @return (void)
 */
static void name_drop(Job* j) {
    free(((Naming*)j)->host);
    free(((Naming*)j)->key);
    free(j);
}

/**
 * Keep what was found, for the next turn to hand over.
 * @param n (Net*)
 * @param j (Job*)
 * @return (void)
 */
static void named(Net* n, Job* j) {
    const Naming* g = (Naming*)j;
    Nearby* k       = map_get(&n->wire->nearby, str_c(g->key));
    memcpy(k->a, g->a, sizeof k->a);
    k->n = g->n;
    k->error =
        g->how == OS_LOOKUP_AGAIN ? "dns: name server did not answer" : "dns: host not found";
    k->pending = false;
    k->until   = now_ms() + (g->n ? NEARBY_MS : NOBODY_MS);
    name_drop(j);
}

/**
 * Tell whether other programs of this computer may know a name that name servers do not.
 * @param host (Str)
 * @return (bool)
 */
static bool is_nearby(Str host) {
    return dns_local_name(host) && str_find_ch(host, ':') < 0 && !host_is_local(host);
}

/**
 * Find the addresses to hand over with a request.
 * @param e (WireEnd*) gets an error when there are none
 * @param known (Str*) as in WmStart; nothing where the process has to look
 * @return (bool) false: they are being looked up, or there are none
 */
static bool find_nearby(WireEnd* e, Str* known) {
    const Xfer* x  = e->x;
    struct Wire* w = x->net->wire;
    *known         = S("");
    if (!w->how->finds_less || x->proxy || !is_nearby(x->host))
        return true;
    Buf key = {0};
    buf_printf(&key, "%zu:" STR_FMT STR_FMT, x->partition.n, STR_ARG(x->partition),
               STR_ARG(x->host));
    Nearby* k = map_get(&w->nearby, buf_str(&key));
    if (k && (k->pending || now_ms() < k->until)) {
        const bool found = !k->pending && k->n > 0;
        if (!k->pending) {
            *known   = str_n((const char*)k->a, k->n * sizeof *k->a);
            e->error = k->n ? NULL : k->error;
        }
        buf_free(&key);
        return found;
    }
    if (!k)
        map_set(&w->nearby, buf_str(&key), k = xcalloc(1, sizeof *k));
    k->pending = true;
    Naming* g  = xcalloc(1, sizeof *g);
    g->j       = (Job){NULL, name_work, named, name_drop};
    g->host    = str_dupz(x->host);
    g->key     = str_dupz(buf_str(&key));
    buf_free(&key);
    workers_push(x->net->workers, &g->j);
    return false;
}

/**
 * Hand an exchange over.
 * @param w (struct Wire*)
 * @param e (WireEnd*)
 * @param known (Str) addresses of its host, or empty
 * @return (void)
 */
static void send_start(struct Wire* w, WireEnd* e, Str known) {
    const Xfer* x = e->x;
    Buf h         = {0};
    e->sent       = true;
    e->pushed     = 0;
    if (e->decoding) {
        tell(w, WM_DECODE, &(WmDecode){e->id, e->body.n, e->coding});
    } else {
        netwire_put_headers(&x->h, &h);
        const WmStart m = {
            .id          = e->id,
            .total       = x->body.n,
            .method      = x->method,
            .host        = x->host,
            .target      = x->target,
            .authority   = x->authority,
            .partition   = x->partition,
            .known       = known,
            .pins        = x->pins,
            .headers     = buf_str(&h),
            .proxy       = x->proxy ? x->proxy->host : S(""),
            .proxy_kind  = x->proxy ? x->proxy->kind : OS_PROXY_NONE,
            .proxy_port  = x->proxy ? (u32)x->proxy->port : 0,
            .port        = (u32)x->port,
            .priority    = (u32)(CLAMP(x->priority, -WIRE_PRIORITY, WIRE_PRIORITY) + WIRE_PRIORITY),
            .urgency     = (u32)x->urgency,
            .outside     = x->outside,
            .decode      = x->decode,
            .tls         = str_eq(x->scheme, S("https")),
            .cred        = x->cred,
            .ws          = x->ws,
            .wt          = x->wt,
            .no_retry    = x->no_retry,
            .incremental = x->incremental,
            .fresh       = x->fresh,
            .connect     = e->connect_only};
        if (m.method.n + m.host.n + m.target.n + m.authority.n + m.partition.n + h.n > WIRE_ASK)
            e->error = "http: the request is too large";
        else {
            tell_dns_proxy(x->net);
            tell(w, WM_START, &m);
        }
        if (x->paused)
            tell(w, WM_PAUSE, &(WmPause){e->id, true});
    }
    buf_free(&h);
}

/**
 * Hand an exchange over, or what is left of it, as far as there is room; else the next turn does.
 * @param w (struct Wire*)
 * @param e (WireEnd*) freed when nobody waits for more
 * @return (void)
 */
static void hand_over(struct Wire* w, WireEnd* e) {
    Str known = S("");
    if (!w->ready || w->broken)
        return;
    if (!e->sent && e->x) {
        if (w->outdated || ipc_unsent(w->c) >= WIRE_WAITING ||
            (!e->decoding && !find_nearby(e, &known)))
            return;
        send_start(w, e, known);
        if (e->connect_only) {
            end_free(w, e);
            return;
        }
    }
    if (!e->error)
        push(w, e);
}

/**
 * Ask for a connection, now or when the process is ready.
 * @param n (Net*)
 * @param x (const Xfer*) not needed after this
 * @return (void)
 */
static void connect_ahead(Net* n, const Xfer* x) {
    Xfer own        = {.scheme  = str_eq(x->scheme, S("https")) ? S("https") : S("http"),
                       .proxy   = x->proxy,
                       .port    = x->port,
                       .cred    = x->cred,
                       .outside = x->outside};
    WireEnd* e      = end_new(n, &own);
    e->ahead        = own;
    e->x            = &e->ahead;
    e->connect_only = true;
    buf_puts(&e->text, x->host);
    buf_puts(&e->text, x->partition);
    e->ahead.host      = str_n(e->text.p, x->host.n);
    e->ahead.partition = str_n(e->text.p + x->host.n, x->partition.n);
    hand_over(n->wire, e);
}

/**
 * Ask for an exchange, or only for a connection that it could use.
 * @param n (Net*)
 * @param x (Xfer*)
 * @param connect_only (bool) x is only read, and nothing comes back
 * @return (void)
 */
void netwire_start(Net* n, Xfer* x, bool connect_only) {
    struct Wire* w = n->wire;
    look_at_settings(w);
    if (connect_only) {
        connect_ahead(n, x);
        return;
    }
    WireEnd* e  = end_new(n, x);
    x->got_head = false;
    x->body_off = 0;
    hand_over(w, e);
}

/**
 * Forget an exchange that nobody waits for any more.
 * @param x (Xfer*)
 * @return (void)
 */
void netwire_cancel(Xfer* x) {
    struct Wire* w = x->net->wire;
    WireEnd* e     = x->wire;
    if (e->sent)
        tell(w, WM_CANCEL, &(WmId){e->id});
    end_free(w, e);
}

/**
 * Have the process stop with an answer, or go on.
 * @param x (Xfer*)
 * @param on (bool)
 * @return (void)
 */
void netwire_pause(Xfer* x, bool on) {
    x->wire->since_pause = 0;
    if (x->wire->sent)
        tell(x->net->wire, WM_PAUSE, &(WmPause){x->wire->id, on});
}

/**
 * Have the Content-Encoding of a body undone that came from the cache.
 * @param n (Net*)
 * @param x (Xfer*)
 * @param coding (Str) both have to stay until the end
 * @param body (Str)
 * @return (void)
 */
void netwire_decode(Net* n, Xfer* x, Str coding, Str body) {
    struct Wire* w = n->wire;
    WireEnd* e     = end_new(n, x);
    e->decoding = e->coded = true;
    e->coding              = coding;
    e->body                = body;
    x->paused              = false;
    x->reached             = true;
    hand_over(w, e);
}

/**
 * Pass on what net_own_certs was told.
 * @param n (Net*)
 * @return (void)
 */
void netwire_own_certs(Net* n) {
    if (n->wire->ready)
        tell(n->wire, WM_OWN_CERTS, &(WmFlag){n->own_certs});
}

/**
 * Look names up at another server from now on.
 * @param n (Net*)
 * @param url (Str)
 * @return (void)
 */
void netwire_dns(Net* n, Str url) {
    struct Wire* w = n->wire;
    w->dns.n       = 0;
    w->dns_host.n  = 0;
    if (url.n <= 4096)
        buf_puts(&w->dns, url);
    doh_host(url, &w->dns_host, &w->dns_port);
    tell(w, WM_DNS, &(WmText){buf_str(&w->dns)});
}

/**
 * Tell the process which names go past the chosen name server.
 * @param n (Net*)
 * @return (void)
 */
void netwire_dns_past(Net* n) {
    Buf list = {0};
    pthread_mutex_lock(&n->mu);
    buf_puts(&list, buf_str(&n->dns_past));
    pthread_mutex_unlock(&n->mu);
    if (list.n <= 4096)
        tell(n->wire, WM_DNS_PAST, &(WmText){buf_str(&list)});
    buf_free(&list);
}

/**
 * Have what names the user to a site forgotten: tickets, open connections, addresses.
 * @param n (Net*)
 * @param site (Str) empty for every one
 * @return (void)
 */
void netwire_forget(Net* n, Str site) { tell(n->wire, WM_FORGET, &(WmForget){site}); }

/**
 * Begin with the messages of a connection whose handshake was found good.
 * @param x (Xfer*)
 * @param deflate (bool)
 * @param no_context (bool)
 * @return (void)
 */
void netwire_socket_take(Xfer* x, bool deflate, bool no_context) {
    x->wire->taken = true;
    tell(x->net->wire, WM_SOCKET_TAKE, &(WmTake){x->wire->id, deflate, no_context});
}

/**
 * Send a message.
 * @param x (Xfer*)
 * @param data (Buf) taken over
 * @param binary (bool)
 * @return (void)
 */
void netwire_socket_send(Xfer* x, Buf data, bool binary) {
    struct Wire* w = x->net->wire;
    netwire_queue_add(&x->wire->out, (WirePiece){.data = data, .binary = binary});
    hand_over(w, x->wire);
}

/**
 * Close a connection once what waits has gone out.
 * @param x (Xfer*) free from now on when orphan
 * @param code (int) 0: none
 * @param reason (Str)
 * @param orphan (bool)
 * @return (void)
 */
void netwire_socket_close(Xfer* x, int code, Str reason, bool orphan) {
    struct Wire* w = x->net->wire;
    WireEnd* e     = x->wire;
    WirePiece p    = {.close = true, .orphan = orphan, .code = code};
    buf_puts(&p.data, reason);
    netwire_queue_add(&e->out, p);
    if (orphan) {
        x->wire   = NULL;
        x->active = false;
        e->x      = NULL;
    }
    hand_over(w, e);
}

typedef struct Judging {
    Job j;
    u32 round;
    Buf chain, named;
    char host[301];
    bool ok;
} Judging;

/**
 * Look at a chain of certificates on a helper thread, as the system may ask the network about it.
 * @param j (Job*)
 * @return (void)
 */
static void judge(Job* j) {
    Judging* g = (Judging*)j;
    Str chain[CERTIFICATES];
    size_t k = 0;
    Reader r = {.s = buf_str(&g->chain)};
    while (r.s.n && !r.bad && k < CERTIFICATES)
        chain[k++] = rd_str(&r);
    g->ok = !r.bad && !r.s.n && os_trusts(chain, k, g->host);
    if (!g->ok && !r.bad && !r.s.n)
        issuer_named(chain, k, g->host, &g->named);
}

/**
 * Free a question about certificates.
 * @param j (Job*)
 * @return (void)
 */
static void judge_drop(Job* j) {
    buf_free(&((Judging*)j)->chain);
    buf_free(&((Judging*)j)->named);
    free(j);
}

/**
 * Answer the process that has asked about certificates.
 * @param n (Net*)
 * @param j (Job*)
 * @return (void)
 */
static void judged(Net* n, Job* j) {
    const Judging* g = (Judging*)j;
    if (n->wire && g->round == n->wire->round) {
        n->wire->judging = false;
        n->wire->heard   = now_ms();
        if (g->named.n && g->named.n <= URL_NAMED)
            way_name(n->wire, str_c(g->host), buf_str(&g->named));
        tell(n->wire, WM_TRUSTED, &(WmFlag){g->ok});
    }
    judge_drop(j);
}

/**
 * Take a question about certificates; the process waits for the answer, so there is one at a time.
 * @param n (Net*)
 * @param m (const WmTrust*)
 * @return (bool)
 */
static bool on_trust(Net* n, const WmTrust* m) {
    if (n->wire->judging)
        return false;
    Judging* g = xcalloc(1, sizeof *g);
    g->j       = (Job){NULL, judge, judged, judge_drop};
    g->round   = n->wire->round;
    buf_puts(&g->chain, m->chain);
    snprintf(g->host, sizeof g->host, STR_FMT, STR_ARG(m->host));
    n->wire->judging = true;
    workers_push(n->workers, &g->j);
    return true;
}

/**
 * Take the head of an answer.
 * @param n (Net*)
 * @param e (WireEnd*)
 * @param m (const WmHead*)
 * @return (bool)
 */
static bool on_head(Net* n, WireEnd* e, const WmHead* m) {
    Xfer* x        = e->x;
    Headers h      = {0};
    const bool up  = m->status == STATUS_UPGRADE;
    const bool web = m->status >= STATUS_LEAST;
    if (x->got_head || e->decoding || !(up ? x->ws : web) || !netwire_get_headers(m->headers, &h))
        return false;
    if (x->outside & m->reach) {
        headers_free(&h);
        return false;
    }
    x->got_head = x->reached = true;
    x->reach                 = (u8)m->reach;
    x->proto                 = (u8)m->proto;
    e->coded = x->decode && netwire_has_body((int)m->status, false) && body_encoded(&h);
    if (m->until && str_eq(x->scheme, S("https"))) {
        NetCert cert = {.until = (f64)m->until};
        size_t at    = 0;
        for (size_t i = 0; i < m->issuer.n && at + 1 < sizeof cert.issuer; i++)
            if ((u8)m->issuer.p[i] >= ' ' && m->issuer.p[i] != 127)
                cert.issuer[at++] = m->issuer.p[i];
        cert_keep(n, x->host, &cert);
    }
    x->ops->headers(x, (int)m->status, m->reason, &h);
    headers_free(&h);
    return true;
}

/**
 * Take a part of a body, as it came or decoded.
 * @param e (WireEnd*)
 * @param part (Str)
 * @param plain (bool)
 * @return (bool)
 */
static bool on_body(WireEnd* e, Str part, bool plain) {
    Xfer* x = e->x;
    if (e->taken || (plain ? !e->coded : !x->got_head || e->decoding))
        return false;
    if (plain && (e->plain += part.n) > MAX_BODY_BUFFER)
        return false;
    if (x->paused && (e->since_pause += part.n) > PAUSED_MOST)
        return false;
    if (!plain)
        x->ops->data(x, part);
    else if (x->ops->plain)
        x->ops->plain(x, part);
    return true;
}

/**
 * Take the end of an exchange.
 * @param w (struct Wire*)
 * @param e (WireEnd*)
 * @param error (Str)
 * @return (bool)
 */
static bool on_done(struct Wire* w, WireEnd* e, Str error) {
    static const char* const classes[] = {
        "dns: ", "connect: ", "tls: ", "timeout: ", "http: ", "blocked: ", "proxy: "};
    char text[WIRE_ERROR + 1];
    bool known = !error.n && (e->decoding || e->x->got_head);
    for (size_t i = 0; i < ARRAY_LEN(classes); i++)
        known |= str_starts(error, str_c(classes[i]));
    if (!known || e->taken)
        return false;
    snprintf(text, sizeof text, STR_FMT, STR_ARG(error));
    end_done(w, e, error.n ? text : NULL);
    return true;
}

/**
 * Take what the process says about a WebSocket.
 * @param w (struct Wire*)
 * @param e (WireEnd*)
 * @param in (const IpcIncoming*)
 * @return (bool)
 */
static bool on_socket(struct Wire* w, WireEnd* e, const IpcIncoming* in) {
    WsConn* s = e->x->owner;
    if (!e->taken)
        return false;
    if (in->id == WM_SOCKET_MESSAGE) {
        const WmPart* m = in->body;
        if (e->x->paused && (e->since_pause += m->bytes.n) > PAUSED_MOST + (128u << 20))
            return false;
        return ws_wire_message(s, m->bytes, m->binary, m->more);
    }
    if (in->id == WM_SOCKET_SENT) {
        ws_wire_sent(s, ((const WmSent*)in->body)->n);
        return true;
    }
    const WmEnd* m = in->body;
    if (m->code < 1000 || !utf8_valid(m->reason))
        return false;
    end_free(w, e);
    ws_wire_end(s, m->code, m->reason, m->clean, m->error);
    return true;
}

/**
 * Take a message of the process.
 * @param n (Net*)
 * @param in (const IpcIncoming*)
 * @return (bool) false when no process that works would send it
 */
static bool take(Net* n, const IpcIncoming* in) {
    struct Wire* w = n->wire;
    w->heard       = now_ms();
    w->asked       = false;
    if (in->id == WM_PONG) {
        w->quiet = MIN(w->quiet * 2, QUIET_MOST_MS);
        return true;
    }
    if (in->id == WM_TRUST)
        return on_trust(n, in->body);
    if (in->id == WM_DNS_GONE) {
        on_dns_gone(n, in->body);
        return true;
    }
    if (in->id == WM_TOKEN_ASK) {
        on_token_ask(n, in->body);
        return true;
    }
    if (in->id == WM_WAY_ASK) {
        on_way_ask(n, in->body);
        return true;
    }
    const u64 id = ((const WmId*)in->body)->id;
    WireEnd* e   = w->all;
    while (e && (e->id != id || !e->x))
        e = e->next;
    if (!e || !e->sent)
        return id && id <= w->ids && !e;
    switch (in->id) {
    case WM_REACHED:
        e->x->reached = true;
        return true;
    case WM_HEAD:
        return on_head(n, e, in->body);
    case WM_DATA:
    case WM_PLAIN:
        return on_body(e, ((const WmBytes*)in->body)->bytes, in->id == WM_PLAIN);
    case WM_SENT: {
        const u64 sent = ((const WmSent*)in->body)->n;
        if (sent > e->x->body.n || e->decoding)
            return false;
        e->x->body_off = (size_t)sent;
        if (e->x->ops->sent)
            e->x->ops->sent(e->x);
        return true;
    }
    case WM_DONE:
        return on_done(w, e, ((const WmDone*)in->body)->error);
    default:
        return on_socket(w, e, in);
    }
}

/**
 * Look whether the process has entered its sandbox, and give it what has waited for that.
 * @param n (Net*)
 * @return (void)
 */
static void look_ready(Net* n) {
    struct Wire* w  = n->wire;
    const char* env = getenv("SSL_CERT_FILE");
    const int is    = w->how->ready(w->process);
    Buf roots       = {0};
    if (is < 0 || (!is && now_ms() - w->started > START_MS))
        w->broken = true;
    if (is <= 0 || w->broken)
        return;
    ipc_set_protocol(w->c, &netwire_protocol);
    w->ready     = true;
    w->heard     = now_ms();
    w->dns_proxy = NULL;
    w->dns_gone  = NULL;
    if (env && *env && !(file_read(env, &roots) && roots.n <= WIRE_ROOTS))
        roots.n = 0;
    tell(w, WM_SETUP, &(WmSetup){n->insecure, buf_str(&w->dns), buf_str(&roots)});
    netwire_dns_past(n);
    if (n->own_certs)
        tell(w, WM_OWN_CERTS, &(WmFlag){true});
    for (const Proxy* p = n->proxies; p; p = p->next)
        if (p->user.n)
            netwire_proxy_login(n, p);
    buf_free(&roots);
}

/**
 * Read what the process has said, but not for so long that nothing else has its turn.
 * @param n (Net*)
 * @return (void)
 */
void netwire_event(Net* n) {
    struct Wire* w = n->wire;
    IpcIncoming in;
    IpcResult r = IPC_NOTHING;
    int k       = 0;
    if (w->c && !w->ready)
        look_ready(n);
    if (!w->ready || w->broken)
        return;
    for (w->more = false; k < TURN_MESSAGES && (r = ipc_recv(w->c, &in, 0)) == IPC_GOT; k++)
        if (!take(n, &in)) {
            LOGW("net", "the network process has sent a %s that cannot be", in.type->name);
            w->broken = true;
            return;
        }
    w->more   = r == IPC_GOT;
    w->broken = r == IPC_CLOSED || r == IPC_BROKEN;
}

/**
 * End the exchanges that have failed.
 * @param w (struct Wire*)
 * @return (void)
 */
static void end_failed(struct Wire* w) {
    for (WireEnd* e = w->all; e;) {
        if (!e->error) {
            e = e->next;
            continue;
        }
        end_done(w, e, e->error);
        e = w->all;
    }
}

/**
 * See to a process that has gone silent, has ended or is not there.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
static void watch(Net* n, f64 now, f64* wake) {
    struct Wire* w = n->wire;
    if (w->broken)
        lose(n, !w->c ? "it cannot be started" : *ipc_why(w->c) ? ipc_why(w->c) : "it has ended");
    renew(n, now, wake);
    if (!w->process && now >= w->not_before)
        netwire_open(n);
    if (!w->process) {
        for (WireEnd* e = w->all; e && w->not_before - now > PATIENCE_MS; e = e->next)
            e->error = LOST;
        *wake = MIN(*wake, w->not_before);
        return;
    }
    if (!w->ready) {
        *wake = MIN(*wake, now + STARTING_LOOK);
        return;
    }
    if (!is_busy(w) || w->judging)
        return;
    const f64 until = w->asked ? w->asked_at + SIGN_MS : w->heard + w->quiet;
    if (w->asked && now > until + SLEPT_MS)
        w->asked = false;
    if (now < until) {
        *wake = MIN(*wake, until);
        return;
    }
    if (w->asked) {
        w->broken = true;
        *wake     = now;
        return;
    }
    w->asked    = true;
    w->asked_at = now;
    tell(w, WM_PING, &(WmFlag){true});
    *wake = MIN(*wake, now + SIGN_MS);
}

/**
 * Do what is due before the loop sleeps.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
void netwire_turn(Net* n, f64 now, f64* wake) {
    struct Wire* w = n->wire;
    if (w->more || (w->c && !w->ready))
        netwire_event(n);
    for (WireEnd *e = w->all, *next; e && w->ready && !w->broken; e = next) {
        next = e->next;
        if (!e->error)
            hand_over(w, e);
    }
    if (w->ready && !w->broken)
        answer_ways(n);
    if (w->nways)
        *wake = MIN(*wake, now + WAYS_POLL_MS);
    watch(n, now, wake);
    end_failed(w);
    if (w->more || w->broken || (w->all && w->not_before - now > PATIENCE_MS))
        *wake = now;
}
