#include "sw_push.h"

#define REST_MS 30000.0
#define DEAF_MS 10000.0
#define EVENT_MS 300000.0
#define TRY_MS 100.0
#define DAY_MS 86400000.0
#define HOUR_MS 3600000.0
#define STRIKES 3

static VEC(SwHost*) hosts;

/**
 * Return the host of a browser.
 * @param b (Browser*)
 * @param make (bool) also when nothing was registered in it yet
 * @return (SwHost*) or NULL
 */
SwHost* sw_host(Browser* b, bool make) {
    for (size_t i = 0; i < hosts.n; i++)
        if (hosts.p[i]->b == b)
            return hosts.p[i]->ending ? NULL : hosts.p[i];
    if (!b || (!make && !web_is_sealed() && !net_profile_dir(browser_net(b)).n))
        return NULL;
    SwHost* h = xcalloc(1, sizeof *h);
    h->b      = b;
    h->net    = browser_net(b);
    h->rt     = browser_runtime(b);
    h->in     = web_inbox_new(h->net);
    vec_push(&hosts, h);
    sw_load(h);
    return h;
}

/**
 * Return the host that an inbox belongs to.
 * @param in (const WebInbox*)
 * @return (SwHost*) or NULL when it has ended
 */
SwHost* sw_host_in(const WebInbox* in) {
    for (size_t i = 0; i < hosts.n; i++)
        if (hosts.p[i]->in == in)
            return hosts.p[i];
    return NULL;
}

/**
 * Find a registration by its number.
 * @param h (SwHost*)
 * @param id (u64)
 * @return (SwReg*) or NULL
 */
SwReg* sw_reg(SwHost* h, u64 id) {
    for (size_t i = 0; id && i < h->regs.n; i++)
        if (h->regs.p[i]->id == id)
            return h->regs.p[i];
    return NULL;
}

/**
 * "Match service worker registration": the one with the longest scope that an address begins with.
 * @param h (SwHost*)
 * @param key (Str) storage key
 * @param url (Str)
 * @return (SwReg*) or NULL
 */
SwReg* sw_match(SwHost* h, Str key, Str url) {
    SwReg* best = NULL;
    ptrdiff_t c = str_find_ch(url, '#');
    url         = c < 0 ? url : str_sub(url, 0, (size_t)c);
    for (size_t i = 0; i < h->regs.n; i++) {
        SwReg* r = h->regs.p[i];
        if (!r->gone && str_starts(url, r->scope) && str_eq(r->key, key) &&
            (!best || r->scope.n > best->scope.n))
            best = r;
    }
    return best;
}

/**
 * Make a version of a registration with one reference.
 * @param r (SwReg*)
 * @param url (Str) of its script
 * @param module (bool)
 * @return (SwVersion*)
 */
SwVersion* sw_version_new(SwReg* r, Str url, bool module) {
    SwVersion* v = xcalloc(1, sizeof *v);
    v->refs      = 1;
    v->reg       = r;
    v->id        = ++r->h->ids;
    v->url       = sw_own(url);
    v->module    = module;
    v->state     = WE_ServiceWorkerState_parsed;
    return v;
}

/**
 * Take a reference to a version.
 * @param v (SwVersion*)
 * @return (SwVersion*)
 */
SwVersion* sw_version_ref(SwVersion* v) {
    v->refs++;
    return v;
}

/**
 * Drop a reference to a version; the last one ends it.
 * @param v (SwVersion*)
 * @return (void)
 */
void sw_version_unref(SwVersion* v) {
    if (!v || --v->refs)
        return;
    sw_thread_stop(v->th);
    sw_scripts_unref(v->scripts);
    free((char*)v->routes.p);
    free((char*)v->url.p);
    free((char*)v->csp.p);
    free(v);
}

/**
 * Find a version by its number, also one that is only just being replaced.
 * @param h (SwHost*)
 * @param id (u64)
 * @return (SwVersion*) or NULL
 */
SwVersion* sw_version(SwHost* h, u64 id) {
    for (size_t i = 0; i < h->regs.n; i++)
        for (int k = 0; k < SW_GONE; k++)
            if (h->regs.p[i]->at[k] && h->regs.p[i]->at[k]->id == id)
                return h->regs.p[i]->at[k];
    for (size_t i = 0; i < h->pending.n; i++)
        if (h->pending.p[i].v->id == id)
            return h->pending.p[i].v;
    return sw_job_version(h, id);
}

/**
 * Tell whether there are events that a version has not finished.
 * @param h (const SwHost*)
 * @param v (const SwVersion*)
 * @return (bool)
 */
bool sw_busy(const SwHost* h, const SwVersion* v) {
    for (size_t i = 0; i < h->pending.n; i++)
        if (h->pending.p[i].v == v)
            return true;
    return false;
}

/**
 * Let a version run, unless it does.
 * @param v (SwVersion*)
 * @return (bool) false: it cannot, or had to be stopped too often
 */
bool sw_version_wake(SwVersion* v) {
    if (browser_service_apart(v->reg->h->b))
        return false;
    SwReg* r  = v->reg;
    SwHost* h = r->h;
    if (v->th)
        return true;
    if (h->ending || v->strikes >= STRIKES)
        return false;
    sw_scripts_load(r, v);
    if (!v->scripts)
        return false;
    SwStart s = {.host       = h->in,
                 .url        = v->url,
                 .origin     = r->origin,
                 .key        = r->key,
                 .ua         = net_user_agent(h->net),
                 .dir        = net_profile_dir(h->net),
                 .gpc        = net_gpc(h->net),
                 .module     = v->module,
                 .revalidate = r->via == WE_ServiceWorkerUpdateViaCache_none,
                 .version    = v->id,
                 .mask       = browser_service_mask(h->b, r->top),
                 .scripts    = v->scripts};
    s.csp     = browser_service_csp(&(ServiceAsk){.url = v->url, .top = r->top, .csp = v->csp});
    sw_news_of(r, &s.self);
    v->ran     = false;
    v->rest_at = now_ms() + REST_MS;
    v->th      = sw_thread_start(&s);
    return v->th;
}

/**
 * Make an event for a version.
 * @param v (SwVersion*)
 * @param kind (SwEventKind)
 * @return (SwEvent*) for sw_send
 */
SwEvent* sw_event_new(SwVersion* v, SwEventKind kind) {
    SwEvent* e = xcalloc(1, sizeof *e);
    e->kind    = kind;
    e->version = v->id;
    e->id      = ++v->reg->h->ids;
    e->host    = web_inbox_ref(v->reg->h->in);
    sw_news_of(v->reg, &e->self);
    return e;
}

/**
 * Send an event to a version, which starts if it does not run.
 * @param v (SwVersion*)
 * @param e (SwEvent*) taken over
 * @return (SwPending*) until the next call of anything here; NULL when it cannot run
 */
SwPending* sw_send(SwVersion* v, SwEvent* e) {
    SwHost* h = v->reg->h;
    if (!sw_version_wake(v)) {
        web_inbox_unref(e->host);
        e->host = NULL;
        sw_event_free(e);
        return NULL;
    }
    vec_push(&h->pending,
             (SwPending){.id = e->id, .kind = e->kind, .v = sw_version_ref(v), .since = now_ms()});
    web_inbox_post(sw_thread_inbox(v->th), 0, sw_event_run, sw_event_free, e);
    return &h->pending.p[h->pending.n - 1];
}

/**
 * Look for a new version of what was looked at a day ago, once an hour if that fails.
 * @param r (SwReg*)
 * @return (void)
 */
static void look_again(SwReg* r) {
    if (r->gone || wall_ms() - r->checked < DAY_MS || now_ms() < r->look_at)
        return;
    r->look_at = now_ms() + HOUR_MS;
    sw_job_soon(r, 0);
}

/**
 * An event is over: go on with what waited for that.
 * @param h (SwHost*)
 * @param p (SwPending) taken off the list
 * @param ok (bool)
 * @return (void)
 */
static void over(SwHost* h, SwPending p, bool ok) {
    SwVersion* v = p.v;
    v->rest_at   = now_ms() + REST_MS;
    if (p.ans)
        sw_answer_lost(p.ans);
    if (p.kind == SWE_INSTALL)
        sw_job_installed(h, p.job, ok);
    if (p.kind == SWE_ACTIVATE)
        sw_activated(v->reg, v);
    if (p.kind == SWE_PUSH)
        sw_push_over(h, &p);
    if (p.kind == SWE_SYNC)
        sw_sync_over(&p, ok);
    if (p.kind != SWE_INSTALL)
        look_again(v->reg);
    if (v->state == WE_ServiceWorkerState_redundant && !sw_busy(h, v)) {
        sw_thread_stop(v->th);
        v->th = NULL;
    } else if (v->reg->at[SW_WAITING] && !sw_busy(h, v))
        sw_try(v->reg);
    sw_version_unref(v);
}

/**
 * Stop a version that hangs, and end the events it had.
 * @param h (SwHost*)
 * @param v (SwVersion*)
 * @return (void)
 */
void sw_halt(SwHost* h, SwVersion* v) {
    sw_version_ref(v);
    sw_thread_stop(v->th);
    v->th = NULL;
    for (size_t i = 0; i < h->pending.n;) {
        if (h->pending.p[i].v != v) {
            i++;
            continue;
        }
        SwPending p = h->pending.p[i];
        vec_remove(&h->pending, i);
        over(h, p, false);
        i = 0;
    }
    sw_version_unref(v);
}

/**
 * Write what a service worker says to the console of a page that it controls.
 * @param h (SwHost*)
 * @param u (const SwUp*)
 * @return (void)
 */
static void log_line(SwHost* h, const SwUp* u) {
    const SwVersion* v = sw_version(h, u->version);
    WebRT* rt          = web_rt(h->rt);
    for (size_t i = 0; v && i < rt->webs.n; i++) {
        Web* w    = rt->webs.p[i];
        Buf k     = {0};
        bool mine = sw_is_client(h, w);
        if (mine)
            web_storage_key(w, &k);
        mine = mine && str_eq(buf_str(&k), v->reg->key);
        buf_free(&k);
        if (!mine)
            continue;
        if (u->type < 0)
            web_console_error(w, u->text, u->url, u->line);
        else
            web_console_out(w, u->type, u->text, u->url, u->line);
        return;
    }
}

/**
 * Hear a service worker.
 * @param h (SwHost*)
 * @param u (SwUp*)
 * @return (void)
 */
static void hear(SwHost* h, SwUp* u) {
    if (u->kind == SWU_LOG) {
        log_line(h, u);
        return;
    }
    if (u->kind == SWU_RAN) {
        SwVersion* v = sw_version(h, u->version);
        if (v) {
            v->ran = true;
            if (v->state == WE_ServiceWorkerState_parsed)
                v->fetches = u->fetches;
            sw_job_ran(h, v, u->ok);
        }
        return;
    }
    size_t i = 0;
    while (i < h->pending.n && h->pending.p[i].id != u->event)
        i++;
    if (i == h->pending.n)
        return;
    if (u->kind == SWU_BEGUN)
        h->pending.p[i].begun = true;
    else if (u->kind == SWU_OVER) {
        SwPending p = h->pending.p[i];
        vec_remove(&h->pending, i);
        over(h, p, u->ok);
    } else
        sw_answer_up(h, u);
}

void sw_up_free(void* p);

/**
 * Inbox message: a service worker has something to say.
 * @param w (Web*) NULL
 * @param p (void*) SwUp*
 * @return (void)
 */
static void up_run(Web* w, void* p) {
    SwUp* u   = p;
    SwHost* h = sw_host_in(u->host);
    if (h && !h->ending)
        hear(h, u);
    sw_up_free(u);
}

/**
 * Send a message to the host from any thread.
 * @param u (SwUp*) taken over
 * @return (void)
 */
void sw_up_send(SwUp* u) { web_inbox_post(u->host, 0, up_run, sw_up_free, u); }

/**
 * Send a request that a service worker makes.
 * @param host (WebInbox*)
 * @param version (u64)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) or NULL when it has none to answer for it
 */
NetRequest* sw_net(WebInbox* host, u64 version, const NetFetch* f, const NetCallbacks* cb) {
    SwHost* h          = sw_host_in(host);
    const SwVersion* v = h && !h->ending ? sw_version(h, version) : NULL;
    if (!v)
        return NULL;
    ServiceAsk ask = {.url = v->url, .top = v->reg->top, .csp = v->csp};
    return browser_service_fetch(h->b, &ask, f, cb);
}

/**
 * Tell whether a service worker may open a WebSocket.
 * @param host (WebInbox*)
 * @param version (u64)
 * @param url (Str)
 * @param dest (Str) as in page_csp_socket
 * @param top (Str*) gets the origin of the top-level site, borrowed
 * @param beyond (u8*) gets NEAR_ bits, where it may not go
 * @return (Net*) for ws_connect_below, or NULL
 */
Net* sw_socket(WebInbox* host, u64 version, Str url, Str dest, Str* top, u8* beyond) {
    SwHost* h          = sw_host_in(host);
    const SwVersion* v = h && !h->ending ? sw_version(h, version) : NULL;
    if (!v)
        return NULL;
    *top           = v->reg->top;
    ServiceAsk ask = {.url = v->url, .top = v->reg->top, .csp = v->csp};
    *beyond        = browser_service_beyond(h->b, &ask);
    return browser_service_socket(h->b, &ask, url, dest) ? h->net : NULL;
}

/**
 * Return when an event has lasted too long.
 * @param p (const SwPending*)
 * @return (f64) on the clock of now_ms, or INFINITY
 */
static f64 until(const SwPending* p) {
    return p->streams ? INFINITY : p->since + (p->begun ? EVENT_MS : DEAF_MS);
}

/**
 * Stop what hangs and what has nothing to do.
 * @param h (SwHost*)
 * @param now (f64)
 * @return (void)
 */
static void watch(SwHost* h, f64 now) {
    for (size_t i = 0; i < h->pending.n; i++) {
        const SwPending* p = &h->pending.p[i];
        if (now > until(p)) {
            p->v->strikes++;
            sw_halt(h, p->v);
            return;
        }
    }
    for (size_t i = 0; i < h->regs.n; i++)
        for (int k = 0; k < SW_GONE; k++) {
            SwVersion* v = h->regs.p[i]->at[k];
            if (v && v->th && now >= v->rest_at && !sw_busy(h, v) && k != SW_INSTALLING) {
                sw_thread_stop(v->th);
                v->th = NULL;
            }
        }
}

/**
 * Give waiting versions a chance when a page has gone, and let go of what was unregistered.
 * @param h (SwHost*)
 * @return (void)
 */
static void tend(SwHost* h) {
    for (size_t i = h->regs.n; i-- > 0;) {
        SwReg* r = h->regs.p[i];
        if (r->gone) {
            if (!sw_in_use(r))
                sw_reg_drop(r);
        } else if (r->at[SW_WAITING])
            sw_try(r);
    }
}

/**
 * Tell whether a browser has service workers at work, or something to do for them.
 * @param b (Browser*)
 * @return (bool)
 */
bool web_sw_busy(Browser* b) {
    for (size_t i = 0; i < hosts.n; i++) {
        const SwHost* h = hosts.p[i];
        if (h->b != b)
            continue;
        bool runs = h->pending.n || h->jobs.n || h->shows.n || !isinf(sw_push_wake(h));
        for (size_t k = 0; k < h->regs.n && !runs; k++)
            for (int at = 0; at < SW_GONE; at++)
                runs |= h->regs.p[k]->at[at] && h->regs.p[k]->at[at]->th;
        return runs;
    }
    return false;
}

/**
 * Do what the service workers of a browser wait for.
 * @param b (Browser*)
 * @return (bool) something was done
 */
bool web_sw_turn(Browser* b) {
    SwHost* h = NULL;
    for (size_t i = 0; i < hosts.n && !h; i++)
        h = hosts.p[i]->b == b ? hosts.p[i] : NULL;
    if (!h || h->ending)
        return false;
    bool did = web_inbox_drain(h->in, NULL);
    f64 now  = now_ms();
    watch(h, now);
    sw_jobs_turn(h, now);
    sw_push_turn(h, now);
    sw_sync_turn(h, now);
    if (now - h->tried > TRY_MS) {
        h->tried = now;
        tend(h);
    }
    return did;
}

/**
 * Return when web_sw_turn has something to do without news from another thread, or INFINITY.
 * @param b (Browser*)
 * @return (f64)
 */
f64 web_sw_wake(Browser* b) {
    f64 t = INFINITY;
    for (size_t n = 0; n < hosts.n; n++) {
        const SwHost* h = hosts.p[n];
        if (h->b != b || h->ending)
            continue;
        t = MIN(MIN(sw_jobs_wake(h), sw_push_wake(h)), sw_sync_wake(h));
        for (size_t i = 0; i < h->pending.n; i++)
            t = MIN(t, until(&h->pending.p[i]) + 1);
        for (size_t i = 0; i < h->regs.n; i++)
            for (int k = SW_WAITING; k < SW_GONE; k++) {
                const SwVersion* v = h->regs.p[i]->at[k];
                if (v && v->th && !sw_busy(h, v))
                    t = MIN(t, v->rest_at);
            }
    }
    return t;
}

/**
 * End the service workers of a browser; its pages are gone.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_end(Browser* b) {
    size_t at = 0;
    while (at < hosts.n && hosts.p[at]->b != b)
        at++;
    if (at == hosts.n)
        return;
    SwHost* h = hosts.p[at];
    h->ending = true;
    web_inbox_shut(h->in);
    sw_push_free(h);
    sw_jobs_free(h);
    while (h->answers.n)
        sw_answer_lost(h->answers.p[h->answers.n - 1]);
    while (h->pending.n)
        sw_version_unref(vec_pop(&h->pending).v);
    while (h->regs.n)
        sw_reg_drop(h->regs.p[h->regs.n - 1]);
    sw_window_free(h);
    vec_free(&h->pending);
    vec_free(&h->answers);
    vec_free(&h->regs);
    vec_free(&h->jobs);
    web_inbox_unref(h->in);
    vec_remove(&hosts, at);
    free(h);
}

/**
 * Go on receiving push messages if a profile has subscriptions; it may have no page that would.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_start(Browser* b) {
    if (sw_push_kept(net_profile_dir(browser_net(b))))
        sw_host(b, true);
}

/**
 * The user has changed what sites may do.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_permits(Browser* b) {
    for (size_t i = 0; i < hosts.n; i++)
        if (hosts.p[i]->b == b && !hosts.p[i]->ending)
            sw_push_check(hosts.p[i]);
}

/**
 * In a renderer: there may be registrations that it could not read before.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_more(Browser* b) {
    for (size_t i = 0; i < hosts.n; i++)
        if (hosts.p[i]->b == b && !hosts.p[i]->ending)
            sw_load(hosts.p[i]);
}

/**
 * Unregister the service workers of a site.
 * @param net (Net*) of the browser
 * @param site (Str) or empty for all
 * @param drop (bool) false: only add up what they take
 * @return (u64) bytes on disk
 */
u64 web_sw_site(Net* net, Str site, bool drop) {
    for (size_t i = 0; drop && i < hosts.n; i++) {
        SwHost* h     = hosts.p[i];
        const bool of = net ? h->net == net : web_is_sealed();
        for (size_t k = of && !h->ending ? h->regs.n : 0; k-- > 0;)
            if (k < h->regs.n && web_key_in(h->regs.p[k]->key, net_serial(net), site))
                sw_unregister(h->regs.p[k]);
    }
    return net ? sw_files_site(net_profile_dir(net), site, drop) : 0;
}

/**
 * Write the registrations of a profile that waited until the user had been to their site.
 * @param dir (Str)
 * @return (void)
 */
void web_sw_keep(Str dir) {
    for (size_t i = 0; dir.n && i < hosts.n; i++)
        for (size_t k = 0; str_eq(net_profile_dir(hosts.p[i]->net), dir) && k < hosts.p[i]->regs.n;
             k++)
            if (!hosts.p[i]->regs.p[k]->saved)
                sw_save(hosts.p[i]->regs.p[k]);
}
