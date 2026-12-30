#include "wire.h"
#include <stdio.h>

enum { MAX_WORKERS = 8 };

struct Workers {
    atomic_int refs;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    Job *head, *tail, *done_head, *done_tail;
    int idle, count, waiting;
    Net* net;
};

/**
 * Drop one reference to the pool; the last thread or the owner frees it.
 * @param w (Workers*)
 * @return (void)
 */
static void workers_unref(Workers* w) {
    if (atomic_fetch_sub(&w->refs, 1) != 1)
        return;
    pthread_mutex_destroy(&w->mu);
    pthread_cond_destroy(&w->cv);
    free(w);
}

/**
 * Append a job to a queue; the caller holds the pool's mutex.
 * @param head (Job**)
 * @param tail (Job**)
 * @param j (Job*)
 * @return (void)
 */
static void job_push(Job** head, Job** tail, Job* j) {
    j->next = NULL;
    if (*tail)
        (*tail)->next = j;
    else
        *head = j;
    *tail = j;
}

/**
 * Take the first job off a queue, NULL when it is empty; the caller holds the pool's mutex.
 * @param head (Job**)
 * @param tail (Job**)
 * @return (Job*)
 */
static Job* job_pop(Job** head, Job** tail) {
    Job* j = *head;
    if (j && !(*head = j->next))
        *tail = NULL;
    return j;
}

/**
 * Run queued jobs until the pool closes, handing results back or dropping them after the close.
 * @param arg (void*)
 * @return (void*)
 */
static void* worker_main(void* arg) {
    Workers* w = arg;
    os_thread_name("net-helper");
    pthread_mutex_lock(&w->mu);
    while (w->net) {
        Job* j = job_pop(&w->head, &w->tail);
        if (!j) {
            w->idle++;
            pthread_cond_wait(&w->cv, &w->mu);
            w->idle--;
            continue;
        }
        w->waiting--;
        pthread_mutex_unlock(&w->mu);
        j->work(j);
        pthread_mutex_lock(&w->mu);
        if (w->net) {
            job_push(&w->done_head, &w->done_tail, j);
            net_wake(w->net);
        } else
            j->drop(j);
    }
    pthread_mutex_unlock(&w->mu);
    workers_unref(w);
    return NULL;
}

/**
 * Create a pool without threads; workers_push starts up to MAX_WORKERS on demand.
 * @param n (Net*)
 * @return (Workers*)
 */
Workers* workers_new(Net* n) {
    Workers* w = xcalloc(1, sizeof *w);
    atomic_init(&w->refs, 1);
    w->net = n;
    pthread_mutex_init(&w->mu, NULL);
    pthread_cond_init(&w->cv, NULL);
    return w;
}

/**
 * Queue a job, which the pool now owns, and start a thread when no idle one is left for it.
 * @param w (Workers*)
 * @param j (Job*)
 * @return (void)
 */
void workers_push(Workers* w, Job* j) {
    pthread_mutex_lock(&w->mu);
    job_push(&w->head, &w->tail, j);
    w->waiting++;
    if (w->waiting > w->idle && w->count < MAX_WORKERS) {
        atomic_fetch_add(&w->refs, 1);
        if (os_thread(worker_main, w, 0))
            w->count++;
        else
            atomic_fetch_sub(&w->refs, 1);
    }
    pthread_cond_signal(&w->cv);
    pthread_mutex_unlock(&w->mu);
}

/**
 * Run the finish callbacks of all completed jobs; network thread only.
 * @param w (Workers*)
 * @return (void)
 */
void workers_finish(Workers* w) {
    for (;;) {
        pthread_mutex_lock(&w->mu);
        Job* j = job_pop(&w->done_head, &w->done_tail);
        Net* n = w->net;
        pthread_mutex_unlock(&w->mu);
        if (!j)
            return;
        j->finish(n, j);
    }
}

/**
 * Drop all jobs and detach from the Net without waiting for threads that are still busy.
 * @param w (Workers*)
 * @return (void)
 */
void workers_close(Workers* w) {
    pthread_mutex_lock(&w->mu);
    w->net = NULL;
    Job* j;
    while ((j = job_pop(&w->head, &w->tail)))
        j->drop(j);
    while ((j = job_pop(&w->done_head, &w->done_tail)))
        j->drop(j);
    pthread_cond_broadcast(&w->cv);
    pthread_mutex_unlock(&w->mu);
    workers_unref(w);
}

enum { DNS_TTL = 60000, DNS_NEG_TTL = 3000, MAX_ADDRS = 16, DNS_CACHE = 1024 };

enum { HTTPS_RR_WAIT = 300, HTTPS_RR_HELPERS = 2 };

typedef struct DnsEnt {
    bool pending;
    bool stale;
    OsAddr* a;
    size_t n;
    const char* err;
    f64 expires;
    Buf ech;
    bool h3;
    OsAddr* alt;
    size_t nalt;
    int alt_port;
    VEC(Conn*) wait;
} DnsEnt;

typedef struct DnsJob {
    Job j;
    char *key, *host;
    OsAddr a[MAX_ADDRS];
    size_t n;
    OsLookup err;
    HttpsRr* rr;
    HttpsPick pick;
    OsAddr alt[MAX_ADDRS];
    size_t nalt;
    bool hold, heard, late;
} DnsJob;

typedef struct Aside {
    atomic_int refs;
    atomic_bool done;
    OsAddr a[MAX_ADDRS];
    size_t n;
    char host[];
} Aside;

/**
 * Look a name up at the system, IPv4 and IPv6 interleaved.
 * @param host (const char*)
 * @param out (OsAddr*) MAX_ADDRS
 * @param n (size_t*)
 * @return (OsLookup)
 */
static OsLookup look_up(const char* host, OsAddr* out, size_t* n) {
    OsAddr all[4 * MAX_ADDRS];
    size_t k, at[2] = {0};
    OsLookup err = os_lookup(host, all, ARRAY_LEN(all), &k);

    *n = 0;
    for (int turn = 0, misses = 0; *n < MAX_ADDRS && misses < 2; turn ^= 1) {
        while (at[turn] < k && (all[at[turn]].v6 == all[0].v6) != (turn == 0))
            at[turn]++;
        if (at[turn] >= k) {
            misses++;
            continue;
        }
        misses      = 0;
        out[(*n)++] = all[at[turn]++];
    }
    return err;
}

/**
 * Drop one of the two references to a lookup on the side.
 * @param s (Aside*)
 * @return (void)
 */
static void aside_unref(Aside* s) {
    if (atomic_fetch_sub(&s->refs, 1) == 1)
        free(s);
}

/**
 * Look a name up on a thread that nobody has to wait for.
 * @param arg (void*) Aside
 * @return (void*)
 */
static void* aside_main(void* arg) {
    Aside* s = arg;
    look_up(s->host, s->a, &s->n);
    atomic_store(&s->done, true);
    aside_unref(s);
    return NULL;
}

/**
 * Look a name up, but wait no longer than until a given time.
 * @param host (const char*)
 * @param until (f64) as now_ms tells it
 * @param out (OsAddr*) MAX_ADDRS
 * @param n (size_t*) left alone when the answer is late
 * @return (bool) false: no answer in time
 */
static bool look_up_until(const char* host, f64 until, OsAddr* out, size_t* n) {
    size_t len = strlen(host) + 1;
    Aside* s   = xcalloc(1, sizeof *s + len);
    atomic_init(&s->refs, 2);
    memcpy(s->host, host, len);
    if (!os_thread(aside_main, s, 0)) {
        free(s);
        return false;
    }
    while (!atomic_load(&s->done) && now_ms() < until)
        os_sleep(1);
    bool done = atomic_load(&s->done);
    if (done) {
        *n = s->n;
        memcpy(out, s->a, s->n * sizeof *out);
    }
    aside_unref(s);
    return done;
}

/**
 * Free a lookup job.
 * @param j (Job*)
 * @return (void)
 */
static void dns_drop(Job* j) {
    DnsJob* d = (DnsJob*)j;
    https_rr_take(d->rr, 0, NULL, NULL);
    buf_free(&d->pick.ech);
    free(d->key);
    free(d->host);
    free(d);
}

/**
 * Give a connection the addresses of a finished entry with its own port, or the error. An encrypted
 * one goes where the HTTPS record says.
 * @param c (Conn*)
 * @param e (const DnsEnt*)
 * @return (void)
 */
static void deliver(Conn* c, const DnsEnt* e) {
    OsAddr a[MAX_ADDRS];
    bool named         = e->nalt && c->tls && !c->g->proxy;
    c->moved           = named && now_ms() >= c->g->alt_off_until;
    c->fallback        = named && !c->moved;
    const OsAddr* from = c->moved ? e->alt : e->a;
    size_t n           = c->moved ? e->nalt : e->n;
    for (size_t i = 0; i < n; i++) {
        a[i]      = from[i];
        a[i].port = (u16)(c->moved && e->alt_port ? e->alt_port : conn_port(c));
    }
    conn_dns_ready(c, a, n, n ? NULL : e->err);
}

/**
 * Take a record into the choice (HttpsRrFn).
 * @param ud (void*) DnsJob
 * @param data (Str)
 * @return (void)
 */
static void take_rr(void* ud, Str data) { https_pick_add(&((DnsJob*)ud)->pick, data); }

/**
 * Wait for the HTTPS record on a helper thread, follow its aliases and look up its endpoint. A held
 * lookup gets HTTPS_RR_WAIT for all of that.
 * @param j (Job*)
 * @return (void)
 */
static void rr_work(Job* j) {
    DnsJob* d = (DnsJob*)j;
    char at[HTTPS_NAME_MAX + 1];
    const f64 until = now_ms() + HTTPS_RR_WAIT;
    bool heard      = https_rr_take(d->rr, HTTPS_RR_WAIT, take_rr, d);
    d->rr           = NULL;
    while (https_pick_follow(&d->pick)) {
        HttpsRr* next = https_rr_ask(d->pick.name);
        int left      = d->hold ? (int)MAX(until - now_ms(), 0) : HTTPS_RR_WAIT;
        heard &= https_rr_take(next, left, take_rr, d);
    }
    d->heard = heard || d->pick.got;
    if (!https_pick_elsewhere(&d->pick, str_c(d->host), at))
        return;
    if (!dns_local_name(str_c(at))) {
        if (d->hold)
            d->late = !look_up_until(at, until, d->alt, &d->nalt);
        else
            look_up(at, d->alt, &d->nalt);
    }
    if (!d->nalt)
        d->pick.h3 = false;
}

/**
 * Resolve the host on a helper thread; where keys are known, wait for the record too.
 * @param j (Job*)
 * @return (void)
 */
static void dns_work(Job* j) {
    DnsJob* d = (DnsJob*)j;
    d->rr     = d->pick.port ? https_rr_ask(d->pick.name) : NULL;
    d->err    = look_up(d->host, d->a, &d->n);
    if (d->hold && d->rr)
        rr_work(j);
}

/**
 * Keep what the HTTPS record says about an entry.
 * @param e (DnsEnt*)
 * @param ech (Str)
 * @param h3 (bool)
 * @param alt (const OsAddr*) of the endpoint, when it has another name
 * @param n (size_t)
 * @param port (int) of the endpoint; 0: the origin's
 * @return (void)
 */
static void rr_keep(DnsEnt* e, Str ech, bool h3, const OsAddr* alt, size_t n, int port) {
    e->alt_port = n ? port : 0;
    e->h3       = h3;
    e->ech.n    = 0;
    buf_puts(&e->ech, ech);
    free(e->alt);
    e->nalt = n;
    e->alt  = n ? xreallocarray(NULL, n, sizeof *alt) : NULL;
    if (n)
        memcpy(e->alt, alt, n * sizeof *alt);
}

/**
 * Let helpers wait for HTTPS records, but not all of them: where name servers do not answer such
 * questions, addresses and files would have to wait as well.
 * @param n (Net*)
 * @return (void)
 */
static void rr_pump(Net* n) {
    for (Job* j; n->rr_busy < HTTPS_RR_HELPERS && (j = job_pop(&n->rr_head, &n->rr_tail));) {
        n->rr_busy++;
        workers_push(n->workers, j);
    }
}

/**
 * Store the keys of the HTTPS record, for connections from now on.
 * @param n (Net*)
 * @param j (Job*)
 * @return (void)
 */
static void rr_finish(Net* n, Job* j) {
    n->rr_busy--;
    rr_pump(n);
    DnsJob* d = (DnsJob*)j;
    DnsEnt* e = map_get(&n->dns, str_c(d->key));
    if (e && !n->doh_on)
        rr_keep(e, buf_str(&d->pick.ech), d->pick.h3, d->alt, d->nalt, d->pick.to);
    dns_drop(j);
}

/**
 * Name the entry of the cache for a group: other ports than 443 have HTTPS records of their own.
 * @param g (const Group*)
 * @param b (Buf*) empty; gets the name, to be freed by the caller
 * @return (Str)
 */
static Str ent_key(const Group* g, Buf* b) {
    buf_puts(b, g->dns_key);
    if (g->tls && !g->proxy && g->port != 443)
        buf_printf(b, ":%d", g->port);
    return buf_str(b);
}

/**
 * Find the entry of the cache for a group.
 * @param n (Net*)
 * @param g (const Group*)
 * @return (DnsEnt*) or NULL
 */
static DnsEnt* ent_of(Net* n, const Group* g) {
    Buf b     = {0};
    DnsEnt* e = map_get(&n->dns, ent_key(g, &b));
    buf_free(&b);
    return e;
}

/**
 * Return the keys that the DNS has for encrypting the ClientHello of a connection.
 * @param n (Net*)
 * @param c (const Conn*)
 * @return (Str) borrowed; empty when there are none, they have not come yet or they belong to an
 * endpoint that the connection does not go to
 */
Str dns_ech(Net* n, const Conn* c) {
    const DnsEnt* e = ent_of(n, c->g);
    return e && !c->g->proxy && (!e->nalt || c->moved || c->fallback) ? buf_str(&e->ech) : S("");
}

/**
 * Tell whether the DNS says that a host speaks HTTP/3.
 * @param n (Net*)
 * @param g (const Group*)
 * @return (bool) false as long as that is not known
 */
bool dns_h3(Net* n, const Group* g) {
    const DnsEnt* e = ent_of(n, g);
    return e && e->h3 && !(e->nalt && now_ms() < g->alt_off_until);
}

/**
 * Store what a lookup found, and answer every connection waiting for it.
 * @param n (Net*)
 * @param key (Str)
 * @param r (const DnsAnswer*)
 * @return (void)
 */
void dns_answered(Net* n, Str key, const DnsAnswer* r) {
    DnsEnt* e = map_get(&n->dns, key);
    if (!e || !e->pending)
        return;
    e->pending = false;
    free(e->a);
    e->n = r->n;
    e->a = r->n ? xreallocarray(NULL, r->n, sizeof *e->a) : NULL;
    if (r->n)
        memcpy(e->a, r->a, r->n * sizeof *e->a);
    e->err     = r->err;
    e->expires = e->stale ? 0 : now_ms() + (r->n ? r->ttl_ms : DNS_NEG_TTL);
    e->stale   = false;
    if (r->alt_late && e->ech.n) {
        e->nalt = 0;
        e->h3   = false;
    } else if (!r->rr_unknown)
        rr_keep(e, r->ech, r->h3, r->alt, r->nalt, r->alt_port);
    while (e->wait.n)
        deliver(vec_pop(&e->wait), e);
}

/**
 * Take over what a helper has found.
 * @param n (Net*)
 * @param j (Job*)
 * @return (void)
 */
static void dns_finish(Net* n, Job* j) {
    DnsJob* d = (DnsJob*)j;
    dns_answered(n, str_c(d->key),
                 &(DnsAnswer){.a   = d->a,
                              .n   = d->n,
                              .err = d->err == OS_LOOKUP_AGAIN ? "dns: name server did not answer"
                                                               : "dns: host not found",
                              .ttl_ms     = DNS_TTL,
                              .ech        = buf_str(&d->pick.ech),
                              .h3         = d->pick.h3,
                              .alt        = d->alt,
                              .nalt       = d->nalt,
                              .alt_port   = d->pick.to,
                              .rr_unknown = !d->heard,
                              .alt_late   = d->late});
    if (!d->rr) {
        dns_drop(j);
        return;
    }
    d->j = (Job){NULL, rr_work, rr_finish, dns_drop};
    job_push(&n->rr_head, &n->rr_tail, j);
    rr_pump(n);
}

/**
 * Tell whether a host is one of the web platform tests, which are on this computer.
 * @param n (const Net*)
 * @param host (Str)
 * @return (bool) always false outside of test mode
 */
static bool is_test_host(const Net* n, Str host) {
    return n->insecure &&
           (str_ends(host, S(".web-platform.test")) ||
            str_ends(host, S(".not-web-platform.test")) || str_eq(host, S("web-platform.test")) ||
            str_eq(host, S("not-web-platform.test")));
}

/**
 * Tell which place a host stands for by its name alone; those of tests are on this computer.
 * @param n (const Net*)
 * @param host (Str)
 * @return (u8) one of NEAR_, or 0
 */
u8 net_host_near(const Net* n, Str host) {
    return is_test_host(n, host) ? NEAR_COMPUTER : host_near(host);
}

/**
 * Resolve IP literals and loopback or test names without DNS: 0 to 2 addresses in a[2].
 * @param n (Net*)
 * @param host (Str)
 * @param a (OsAddr*)
 * @return (size_t)
 */
static size_t literal_addrs(Net* n, Str host, OsAddr* a) {
    size_t r       = 0;
    bool test_host = is_test_host(n, host);
    memset(a, 0, 2 * sizeof *a);
    if (host_addr(host, a))
        r = 1;
    else if (n->server && serve_known(n, host, a))
        r = serve_known(n, host, a);
    else if (test_host || host_is_local(host)) {
        os_addr_parse("127.0.0.1", a);
        r = 1;
        if (!test_host) {
            os_addr_parse("::1", a + 1);
            r = 2;
        }
    }
    return r;
}

/**
 * Free a cache entry with its addresses and waiting list.
 * @param e (DnsEnt*)
 * @return (void)
 */
static void ent_free(DnsEnt* e) {
    free(e->a);
    free(e->alt);
    buf_free(&e->ech);
    vec_free(&e->wait);
    free(e);
}

/**
 * Remove all expired entries that no lookup is running for.
 * @param n (Net*)
 * @return (void)
 */
static void dns_prune(Net* n) {
    f64 now = now_ms();
    for (size_t i = 0; i < n->dns.cap; i++) {
        MapEnt* m = &n->dns.ents[i];
        DnsEnt* e = m->used ? m->val : NULL;
        if (!e || e->pending || e->expires > now)
            continue;
        ent_free(e);
        map_del(&n->dns, m->key);
        i = (size_t)-1;
    }
}

/**
 * Let no answer of the past count for a new connection.
 * @param n (Net*)
 * @return (void)
 */
void dns_expire(Net* n) {
    for (size_t i = 0; i < n->dns.cap; i++)
        if (n->dns.ents[i].used) {
            DnsEnt* e  = n->dns.ents[i].val;
            e->expires = 0;
            e->stale   = e->pending;
            rr_keep(e, S(""), false, NULL, 0, 0);
        }
    dns_prune(n);
}

/**
 * Resolve host for a connection; conn_dns_ready may run before this returns.
 * @param n (Net*)
 * @param c (Conn*)
 * @param host (Str)
 * @param port (int)
 * @return (void)
 */
void dns_wait(Net* n, Conn* c, Str host, int port) {
    OsAddr lit[4];
    if (!host.n) {
        conn_dns_ready(c, NULL, 0, "dns: host not found");
        return;
    }
    size_t k = doh_server_addrs(n, c->g, port, lit);
    if (!k)
        k = literal_addrs(n, host, lit);
    if (n->insecure && str_starts(host, S("nonexistent.")) && k) {
        conn_dns_ready(c, NULL, 0, "dns: host not found");
        return;
    }
    if (k) {
        for (size_t i = 0; i < k; i++)
            lit[i].port = (u16)port;
        conn_dns_ready(c, lit, k, NULL);
        return;
    }
    Buf kb    = {0};
    Str key   = ent_key(c->g, &kb);
    DnsEnt* e = map_get(&n->dns, key);
    if (e && !e->pending && e->expires > now_ms()) {
        buf_free(&kb);
        deliver(c, e);
        return;
    }
    if (!e) {
        if (n->dns.n >= DNS_CACHE)
            dns_prune(n);
        e = xcalloc(1, sizeof *e);
        map_set(&n->dns, key, e);
    }
    vec_push(&e->wait, c);
    if (!e->pending) {
        int rr_port = c->g->tls ? c->g->port : 443;
        e->pending  = true;
        if (doh_wanted(n, c->g))
            doh_ask(n, key, host, rr_port);
        else {
            DnsJob* d = xcalloc(1, sizeof *d);
            d->key    = str_dupz(key);
            d->j      = (Job){NULL, dns_work, dns_finish, dns_drop};
            d->host   = str_dupz(host);
            if (!c->g->proxy)
                https_pick_begin(&d->pick, host, rr_port);
            d->hold = e->ech.n > 0;
            workers_push(n->workers, &d->j);
        }
    }
    buf_free(&kb);
}

/**
 * Remove a connection from the waiting list of its host.
 * @param n (Net*)
 * @param c (Conn*)
 * @return (void)
 */
void dns_forget(Net* n, Conn* c) {
    DnsEnt* e = ent_of(n, c->g);
    if (e)
        for (size_t i = 0; i < e->wait.n; i++)
            if (e->wait.p[i] == c) {
                vec_remove(&e->wait, i);
                break;
            }
}

/**
 * Free the resolver cache; no lookup may finish after this.
 * @param n (Net*)
 * @return (void)
 */
void dns_free(Net* n) {
    for (Job* j; (j = job_pop(&n->rr_head, &n->rr_tail));)
        j->drop(j);
    for (size_t i = 0; i < n->dns.cap; i++)
        if (n->dns.ents[i].used)
            ent_free(n->dns.ents[i].val);
    map_free(&n->dns);
}
