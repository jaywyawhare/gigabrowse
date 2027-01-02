#include "http.h"
#include <limits.h>
#include <stdio.h>

static char default_ua[256];
#define POLL_BUDGET_MS 8.0

enum { COALESCE_MAX = 256 * 1024 };

/**
 * Compose the user agent string of this program.
 * @return (void)
 */
static void compose_ua(void) {
    snprintf(default_ua, sizeof default_ua,
             "Mozilla/5.0 (%s) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" NET_UA_VERSION
             ".0.0.0 %sSafari/537.36",
             os_brand.agent, os_brand.mobile ? "Mobile " : "");
}

/**
 * Return the user agent string of a Net that was not given another.
 * @return (const char*)
 */
const char* net_default_user_agent(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, compose_ua);
    return default_ua;
}

/**
 * Wake the network thread out of its sleep; callable from any thread.
 * @param n (Net*)
 * @return (void)
 */
void net_wake(Net* n) { os_loop_wake(n->loop); }

/**
 * Hand a command, with the data and references in it, to the network thread.
 * @param n (Net*)
 * @param c (Cmd)
 * @return (void)
 */
void post_cmd(Net* n, Cmd c) {
    if (n->away) {
        away_cmd(n, c);
        return;
    }
    Cmd* p  = xmalloc(sizeof *p);
    *p      = c;
    p->next = NULL;
    pthread_mutex_lock(&n->mu);
    bool first = !n->cmd_head;
    if (n->cmd_tail)
        n->cmd_tail->next = p;
    else
        n->cmd_head = p;
    n->cmd_tail = p;
    pthread_mutex_unlock(&n->mu);
    if (first)
        net_wake(n);
}

/**
 * Append an event and wake the caller's thread; n->mu must be held.
 * @param n (Net*)
 * @param e (Event*)
 * @return (void)
 */
static void push_event(Net* n, Event* e) {
    e->next = NULL;
    if (n->ev_tail)
        n->ev_tail->next = e;
    else {
        n->ev_head = e;
        os_bell_ring(&n->bell);
    }
    n->ev_tail = e;
    pthread_cond_signal(&n->ev_cond);
}

/**
 * Hand an event, owned by the queue from now on, to the caller's thread; references its request.
 * @param n (Net*)
 * @param e (Event*)
 * @return (void)
 */
void post_event(Net* n, Event* e) {
    if (e->r)
        atomic_fetch_add(&e->r->refs, 1);
    pthread_mutex_lock(&n->mu);
    push_event(n, e);
    pthread_mutex_unlock(&n->mu);
}

/**
 * Queue body bytes for a request, joined to its last data event while that is still small.
 * @param r (NetRequest*)
 * @param c (Str)
 * @return (void)
 */
void post_data(NetRequest* r, Str c) {
    Net* n = r->net;
    atomic_fetch_add(&r->queued, c.n);
    pthread_mutex_lock(&n->mu);
    Event* t = n->ev_tail;
    if (t && t->type == EV_DATA && t->r == r && t->data.n + c.n <= COALESCE_MAX)
        buf_puts(&t->data, c);
    else {
        Event* e = xcalloc(1, sizeof *e);
        e->type  = EV_DATA;
        e->r     = r;
        buf_puts(&e->data, c);
        atomic_fetch_add(&r->refs, 1);
        push_event(n, e);
    }
    pthread_mutex_unlock(&n->mu);
}

/**
 * Free a response with all its strings; NULL is allowed.
 * @param r (NetResponse*)
 * @return (void)
 */
void response_free(NetResponse* r) {
    if (!r)
        return;
    str_free(&r->status_text);
    headers_free(&r->headers);
    headers_free(&r->raw_headers);
    headers_free(&r->raw_sent);
    url_free(&r->url);
    url_free(&r->raw_url);
    str_free(&r->raw_via);
    free(r->raw_proxy);
    free(r);
}

/**
 * Drop one reference to a request; the last one frees it with its response.
 * @param r (NetRequest*)
 * @return (void)
 */
void req_unref(NetRequest* r) {
    if (atomic_fetch_sub(&r->refs, 1) != 1)
        return;
    response_free(r->resp);
    tap_note_free(r->note);
    free(r->source);
    free(r);
}

/**
 * Take a request off the list of those whose callbacks may still run.
 * @param r (NetRequest*)
 * @return (void)
 */
static void live_remove(NetRequest* r) {
    if (r->prev)
        r->prev->next = r->next;
    else
        r->net->live = r->next;
    if (r->next)
        r->next->prev = r->prev;
    r->net->active--;
}

/**
 * Have the addresses of documents and downloads checked before they are asked for.
 * @param n (Net*) that has had no request yet
 * @param guard (NetGuard)
 * @return (void)
 */
void net_set_guard(Net* n, NetGuard guard) { n->guard = guard; }

/**
 * Tell whether a request for a document would end with a warning.
 * @param n (Net*)
 * @param url (Str)
 * @param top (bool) for the document of a tab
 * @return (bool)
 */
bool net_warns(Net* n, Str url, bool top) {
    Buf why   = {0};
    bool stop = n->guard && n->guard(url, top, &why);
    buf_free(&why);
    return stop;
}

/**
 * Make the handle of a request and put it on the list of those whose callbacks may run.
 * @param n (Net*)
 * @param cb (const NetCallbacks*)
 * @param refs (int)
 * @return (NetRequest*)
 */
NetRequest* request_new(Net* n, const NetCallbacks* cb, int refs) {
    NetRequest* r = xcalloc(1, sizeof *r);
    atomic_init(&r->refs, refs);
    r->net  = n;
    r->cb   = *cb;
    r->next = n->live;
    if (n->live)
        n->live->prev = r;
    n->live = r;
    n->active++;
    r->t_start = now_ms();
    r->window  = PAUSE_HIGH;
    return r;
}

/**
 * Give a request to the network thread, with a reference that is there for it.
 * @param r (NetRequest*)
 * @param f (const NetFetch*)
 * @return (void)
 */
void request_send(NetRequest* r, const NetFetch* f) {
    if (r->net->away) {
        away_fetch(r->net, r, f);
        return;
    }
    Verdict* v = tap_start(r, f);
    post_cmd(r->net, (Cmd){.type = CMD_FETCH, .r = r, .f = fetch_new(r->net, f, r, v)});
}

/**
 * Start a request, copying all of f; the handle is valid until done() returns or net_cancel.
 * @param n (Net*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* net_fetch(Net* n, const NetFetch* f, const NetCallbacks* cb) {
    NetRequest* r = request_new(n, cb, 2);
    r->aside      = f->aside;
    if (f->save)
        pace_save(r);
    request_send(r, f);
    return r;
}

/**
 * Open a connection that a request like f would use, unless there is one already.
 * @param n (Net*)
 * @param f (const NetFetch*)
 * @return (void)
 */
void net_preconnect(Net* n, const NetFetch* f) {
    if (n->away)
        return;
    Fetch* c = fetch_new(n, f, NULL, NULL);
    fetch_connect_only(c);
    post_cmd(n, (Cmd){.type = CMD_FETCH, .f = c});
}

/**
 * Stop a request without further callbacks; the handle is gone.
 * @param r (NetRequest*)
 * @return (void)
 */
void net_cancel(NetRequest* r) {
    if (r)
        r->handed = false;
    if (!r || r->cancelled || r->finished)
        return;
    r->cancelled = true;
    tap_tell(r, "canceled", true);
    live_remove(r);
    outside_left(r);
    post_cmd(r->net, (Cmd){.type = CMD_CANCEL, .r = r});
}

/**
 * Give what is left of an answer to other callbacks, which get what has come already at once.
 * @param r (NetRequest*) with its headers there
 * @param cb (const NetCallbacks*)
 * @param got (Str) of the body
 * @return (void)
 */
void net_hand_over(NetRequest* r, const NetCallbacks* cb, Str got) {
    atomic_fetch_add(&r->refs, 1);
    pace_save(r);
    r->cb     = *cb;
    r->handed = r->finished;
    if (r->resp && cb->headers)
        cb->headers(cb->ud, r->resp);
    if (got.n && !r->cancelled && r->handed == r->finished && cb->data)
        cb->data(cb->ud, got);
    req_unref(r);
}

/**
 * Take n bytes off the unread count and resume a paused request once it is low enough.
 * @param r (NetRequest*)
 * @param n (size_t)
 * @return (void)
 */
static void eased(NetRequest* r, size_t n) {
    if (r->net->away && r->id) {
        r->net->away->read(r->net->away->ud, r->id, (i64)n);
        return;
    }
    outside_eased(r, (ptrdiff_t)n);
    if (atomic_fetch_sub(&r->queued, n) - n < r->window / 4 && atomic_exchange(&r->paused, false)) {
        atomic_fetch_add(&r->refs, 1);
        post_cmd(r->net, (Cmd){.type = CMD_RESUME, .r = r});
    }
}

/**
 * Adjust the count of delivered bytes that nobody has read; a high count pauses the request.
 * @param r (NetRequest*)
 * @param n (ptrdiff_t)
 * @return (void)
 */
void net_unread(NetRequest* r, ptrdiff_t n) {
    if (!r || r->cancelled || r->finished || !n)
        return;
    if (r->net->away && r->id)
        r->net->away->read(r->net->away->ud, r->id, -(i64)n);
    else if (n > 0) {
        atomic_fetch_add(&r->queued, (size_t)n);
        outside_eased(r, -n);
    } else
        eased(r, (size_t)-n);
}

/**
 * Let a request finish on its own, without callbacks.
 * @param r (NetRequest*)
 * @return (void)
 */
void net_detach(NetRequest* r) {
    if (r && !r->cancelled && !r->finished)
        r->cb = (NetCallbacks){0};
}

/**
 * Free an event with its data and its references.
 * @param e (Event*)
 * @return (void)
 */
void net_event_free(Event* e) {
    if (e->r)
        req_unref(e->r);
    if (e->w)
        ws_unref(e->w);
    response_free(e->resp);
    buf_free(&e->data);
    free(e->text);
    free(e);
}

/**
 * Give a piece of a body to the caller, through the sieve that the host may have set.
 * @param r (NetRequest*)
 * @param in (Str)
 * @param end (bool) nothing more comes
 * @return (void)
 */
static void body_give(NetRequest* r, Str in, bool end) {
    Buf b = {0};
    if (tap_sieves(r)) {
        tap_sieve(r, in, end, &b);
        in = buf_str(&b);
    }
    if (r->cb.data && in.n)
        r->cb.data(r->cb.ud, in);
    buf_free(&b);
}

/**
 * Have the host say whether a request may go into the local network.
 * @param n (Net*)
 * @param fn (void (*)(void*, const NetNear*))
 * @param ud (void*)
 * @return (void)
 */
void net_set_near(Net* n, void (*fn)(void*, const NetNear*), void* ud) {
    n->near_fn = fn;
    n->near_ud = ud;
}

/**
 * Let a request that waits for it go on, or end it.
 * @param n (Net*)
 * @param id (u64) of the question
 * @param bit (u8) where it may go, or 0
 * @return (void)
 */
void net_near_answer(Net* n, u64 id, u8 bit) {
    post_cmd(n, (Cmd){.type = CMD_NEAR, .id = id, .code = bit});
}

/**
 * Ask the host whether what sent an event may go into the local network.
 * @param n (Net*)
 * @param e (const Event*)
 * @param may (bool) false: nobody can be asked, for the page stands still until it has its answer
 * @return (void)
 */
void near_asked(Net* n, const Event* e, bool may) {
    if (!may || !n->near_fn)
        net_near_answer(n, e->a, 0);
    else
        n->near_fn(n->near_ud, &(NetNear){e->a, (u32)e->b, (u8)e->code, buf_str(&e->data)});
}

/**
 * Run the callback of one event, unless its request was cancelled, and free the event.
 * @param e (Event*)
 * @return (void)
 */
void net_event_run(Event* e) {
    NetRequest* r = e->r;
    if (e->w)
        ws_dispatch(e);
    else if (!r->cancelled)
        switch (e->type) {
        case EV_HEADERS:
            r->resp          = e->resp;
            e->resp          = NULL;
            r->resp->t_start = r->t_start;
            if (tap_sieves(r)) {
                headers_del(&r->resp->headers, S("Content-Length"));
                headers_del(&r->resp->raw_headers, S("Content-Length"));
            }
            tap_tell(r, NULL, false);
            if (r->cb.headers)
                r->cb.headers(r->cb.ud, r->resp);
            break;
        case EV_DATA: {
            size_t n = e->data.n;
            tap_data(r, buf_str(&e->data));
            body_give(r, buf_str(&e->data), false);
            eased(r, n);
            break;
        }
        case EV_ASK:
            tap_asked(e);
            break;
        case EV_NEAR:
            near_asked(r->net, e, !r->blocking);
            break;
        case EV_SENT:
            if (r->cb.sent)
                r->cb.sent(r->cb.ud, e->a, e->b);
            break;
        case EV_DONE:
            if (r->resp)
                body_give(r, S(""), true);
            if (r->cancelled)
                break;
            r->finished = true;
            if (r->resp)
                r->resp->t_end = e->t;
            live_remove(r);
            tap_tell(r, e->text, true);
            do {
                r->handed = false;
                if (r->cb.done)
                    r->cb.done(r->cb.ud, e->text);
            } while (r->handed);
            req_unref(r);
            break;
        default:
            break;
        }
    net_event_free(e);
}

/**
 * Return a descriptor that is readable while net_poll has work.
 * @param n (Net*)
 * @return (int)
 */
int net_fd(Net* n) { return n->bell.fd; }

/**
 * Make net_fd readable without an event, so that the caller's loop turns once.
 * @param n (Net*)
 * @return (void)
 */
void net_nudge(Net* n) { os_bell_ring(&n->bell); }

/**
 * Return how many requests are neither finished nor cancelled.
 * @param n (Net*)
 * @return (size_t)
 */
size_t net_active(Net* n) { return n->active; }

/**
 * Return the User-Agent string; it lives as long as the Net.
 * @param n (Net*)
 * @return (Str)
 */
Str net_user_agent(Net* n) { return str_c(n->user_agent); }

/**
 * Tell whether every request says that its data may not be sold (Global Privacy Control).
 * @param n (const Net*)
 * @return (bool)
 */
bool net_gpc(const Net* n) { return n->gpc; }

/**
 * Dispatch the waiting events within a time budget; true when there were any.
 * @param n (Net*)
 * @return (bool)
 */
bool net_poll(Net* n) {
    bool any  = false;
    f64 until = now_ms() + POLL_BUDGET_MS;
    if (n->pace)
        net_pace_turn(n);
    for (;;) {
        pthread_mutex_lock(&n->mu);
        Event* e = n->ev_head;
        if (e) {
            if (!(n->ev_head = e->next))
                n->ev_tail = NULL;
        }
        if (!n->ev_head)
            os_bell_quiet(&n->bell);
        pthread_mutex_unlock(&n->mu);
        if (!e)
            break;
        if ((!n->pace && !(e->r && e->r->save)) || !pace_holds(n, e))
            net_event_run(e);
        any = true;
        if (now_ms() > until)
            break;
    }
    return any;
}

/**
 * Block until r is done, running only its callbacks; false when the time ran out first.
 * @param n (Net*)
 * @param r (NetRequest*)
 * @param timeout_ms (f64)
 * @return (bool)
 */
bool net_wait(Net* n, NetRequest* r, f64 timeout_ms) {
    enum { PUMP_MS = 20 };

    f64 until = now_ms() + MIN(timeout_ms, 1e9);
    bool over = false;
    atomic_fetch_add(&r->refs, 1);
    tap_hurry(r);
    r->blocking = true;
    if (n->pace)
        pace_hurry(n, r);
    while (!(over = r->finished || r->cancelled)) {
        pthread_mutex_lock(&n->mu);
        Event *e = NULL, *prev = NULL;
        for (;;) {
            for (e = n->ev_head, prev = NULL; e && e->r != r && !(e->r && e->r->aside);
                 prev = e, e = e->next) {
            }
            f64 left = until - now_ms();
            if (e || n->away || left <= 0)
                break;
            os_cond_wait(&n->ev_cond, &n->mu, left);
        }
        if (!e && n->away) {
            pthread_mutex_unlock(&n->mu);
            if (n->away->pump(n->away->ud, PUMP_MS) && now_ms() < until)
                continue;
            break;
        }
        if (e) {
            if (prev)
                prev->next = e->next;
            else
                n->ev_head = e->next;
            if (n->ev_tail == e)
                n->ev_tail = prev;
        }
        pthread_mutex_unlock(&n->mu);
        if (!e)
            break;
        net_event_run(e);
    }
    r->blocking = false;
    req_unref(r);
    return over;
}

/**
 * Set the function that looks up blob: URLs; it runs inside net_fetch, on the same thread.
 * @param n (Net*)
 * @param fn (bool (*)(void*, Str, Buf*, Buf*))
 * @param ud (void*)
 * @return (void)
 */
void net_set_blob_resolver(Net* n, bool (*fn)(void*, Str, Buf*, Buf*), void* ud) {
    n->blob_fn = fn;
    n->blob_ud = ud;
}

/**
 * Forget a site's HTTP passwords, cached answers, https pins and open connections; network thread
 * only.
 * @param n (Net*)
 * @param site (Str) empty for every site
 * @return (void)
 */
static void forget_site(Net* n, Str site) {
    fetches_forget(n, site);
    if (site.n)
        conns_forget_site(n, site);
    cookie_jar_late(n->jar, site);
    hsts_forget(n->hsts, site);
    for (size_t i = 0; i < n->auth.cap; i++) {
        MapEnt* e = &n->auth.ents[i];
        if (!e->used || !key_of_site(e->key, site))
            continue;
        free(e->val);
        e->val = NULL;
    }
    cache_drop_site(n->cache, site);
    preflight_cache_clear(n);
}

/**
 * Carry out every queued command; network thread only.
 * @param n (Net*)
 * @return (void)
 */
static void run_cmds(Net* n) {
    pthread_mutex_lock(&n->mu);
    Cmd* c      = n->cmd_head;
    n->cmd_head = n->cmd_tail = NULL;
    pthread_mutex_unlock(&n->mu);
    for (Cmd* next; c; c = next) {
        next = c->next;
        switch (c->type) {
        case CMD_FETCH:
            if (c->r)
                c->r->f = c->f;
            fetch_begin(n, c->f);
            break;
        case CMD_CANCEL:
            if (c->r->f)
                fetch_cancel(c->r->f);
            req_unref(c->r);
            break;
        case CMD_RESUME:
            if (c->r->f)
                fetch_resume(c->r->f);
            req_unref(c->r);
            break;
        case CMD_VERDICT:
            if (c->r->f)
                fetch_verdict(c->r->f, c->verdict);
            else
                verdict_free(c->verdict);
            req_unref(c->r);
            break;
        case CMD_NEAR:
            if (!fetch_near(n, c->id, (u8)c->code))
                ws_near(n, c->id, (u8)c->code);
            break;
        case CMD_CLEAR_CACHE:
            cache_clear(n->cache);
            preflight_cache_clear(n);
            break;
        case CMD_FORGET:
            conns_forget(n);
            break;
        case CMD_DNS_PAST:
            doh_past_changed(n);
            break;
        case CMD_DNS:
            doh_use(n, buf_str(&c->data));
            break;
        case CMD_PROXY:
            proxy_use(n, buf_str(&c->data));
            break;
        case CMD_PROXY_LOGIN:
            proxy_login_text(n, buf_str(&c->data));
            OPENSSL_cleanse(c->data.p, c->data.n);
            break;
        case CMD_OWN_CERTS:
            own_certs_use(n, c->flag);
            break;
        case CMD_QUIT:
            n->quit = true;
            break;
        case CMD_FORGET_SITE:
            forget_site(n, buf_str(&c->data));
            break;
        default:
            ws_cmd(n, c);
            break;
        }
        buf_free(&c->data);
        free(c);
    }
}

enum { WAITING_MS = 20 };

/**
 * Turn the loop once: connections that are due, what waits for its time, then what comes.
 * @param n (Net*)
 * @return (void)
 */
void net_turn(Net* n) {
    OsEvent ev[128];
    if (!n->server)
        proxy_turn(n);
    if (n->waiting)
        proxy_go_on(n);
    for (int i = 0; i < 16 && n->pump; i++) {
        n->pump = false;
        conns_reap(n);
        groups_pump(n);
    }
    f64 now = now_ms(), wake = n->pump ? now : INFINITY;
    conns_timers(n, now, &wake);
    doh_timers(n, now, &wake);
    issuer_timers(n, now, &wake);
    ws_timers(n, now, &wake);
    fetch_timers(n, now, &wake);
    if (n->wire)
        netwire_turn(n, now, &wake);
    if (n->server)
        serve_turn(n, now, &wake);
    if (n->jar)
        cookie_jar_turn(n->jar, now, &wake);
    if (n->waiting)
        wake = MIN(wake, now + WAITING_MS);
    if (n->pump)
        wake = now;
    int k = os_loop_wait(n->loop, ev, ARRAY_LEN(ev), wake - now);
    for (int i = 0; i < k; i++) {
        if (!ev[i].ud) {
            workers_finish(n->workers);
            run_cmds(n);
        } else if (ev[i].ud != n)
            conn_event(ev[i].ud, &ev[i]);
        else if (n->wire)
            netwire_event(n);
        else
            serve_event(n);
    }
}

/**
 * Run the event loop of the network thread until CMD_QUIT, then free what belongs to it.
 * @param arg (void*)
 * @return (void*)
 */
static void* net_main(void* arg) {
    Net* n = arg;
    os_thread_name("network");
    n->rbuf = xmalloc(RBUF);
    if (n->wire)
        netwire_open(n);
    n->hsts  = hsts_new(n->profile_dir);
    n->cache = cache_new(n->profile_dir, n->cache_bytes, n->workers);
    while (!n->quit)
        net_turn(n);
    run_cmds(n);
    while (n->fetches)
        fetch_cancel(n->fetches);
    ws_net_free(n);
    doh_free(n);
    conns_free_all(n);
    if (n->wire)
        netwire_free(n);
    dns_free(n);
    conn_tls_free(n);
    cache_free(n->cache);
    hsts_free(n->hsts);
    preflight_cache_clear(n);
    for (size_t i = 0; i < n->auth.cap; i++)
        if (n->auth.ents[i].used)
            free(n->auth.ents[i].val);
    map_free(&n->auth);
    map_free(&n->plain_hosts);
    free(n->rbuf);
    OPENSSL_thread_stop();
    return NULL;
}

static const NetProcess* g_process;

/**
 * Let each Net made from now on have its connections in a process of its own.
 * @param p (const NetProcess*) or NULL
 * @return (void)
 */
void net_use_process(const NetProcess* p) { g_process = p; }

/**
 * Make a Net that has no threads yet.
 * @param cfg (const NetConfig*)
 * @return (Net*)
 */
Net* net_blank(const NetConfig* cfg) {
    static _Atomic u32 serials;
    Net* n = xcalloc(1, sizeof *n);
    OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, NULL);
    if (cfg->profile_dir && os_make_dirs(cfg->profile_dir))
        n->profile_dir = str_dupz(str_c(cfg->profile_dir));
    n->user_agent  = str_dupz(str_c(cfg->user_agent && header_value_ok(str_c(cfg->user_agent))
                                        ? cfg->user_agent
                                        : net_default_user_agent()));
    n->insecure    = cfg->insecure_test_mode;
    n->gpc         = cfg->gpc;
    n->serial      = cfg->apart ? atomic_fetch_add(&serials, 1) + 1 : 0;
    n->cache_bytes = cfg->cache_bytes;
    pthread_mutex_init(&n->mu, NULL);
    pthread_cond_init(&n->ev_cond, NULL);
    n->away = cfg->elsewhere;
    n->loop = n->away ? NULL : os_loop_new();
    if ((!n->loop && !n->away) || !os_bell_new(&n->bell))
        panic("net: out of file descriptors");
    if (!n->away)
        n->workers = workers_new(n);
    proxy_begin(n);
    return n;
}

/**
 * Start the network thread; without a usable profile_dir nothing is kept on disk.
 * @param cfg (const NetConfig*)
 * @return (Net*)
 */
Net* net_new(const NetConfig* cfg) {
    Net* n        = net_blank(cfg);
    n->jar        = cookie_jar_new(n->profile_dir);
    n->exceptions = exceptions_new(n->profile_dir);
    if (n->away)
        return n;
    if (g_process)
        n->wire = netwire_make(g_process);
    if (pthread_create(&n->thread, NULL, net_main, n))
        panic("net: cannot start the network thread");
    return n;
}

/**
 * Cancel everything without callbacks, join the network thread and free.
 * @param n (Net*)
 * @return (void)
 */
void net_free(Net* n) {
    if (!n)
        return;
    while (n->live)
        net_cancel(n->live);
    ws_detach_all(n);
    if (!n->away) {
        post_cmd(n, (Cmd){.type = CMD_QUIT});
        pthread_join(n->thread, NULL);
        workers_close(n->workers);
        os_loop_free(n->loop);
    }
    for (Event *e = n->ev_head, *next; e; e = next) {
        next = e->next;
        net_event_free(e);
    }
    pace_free(n);
    cookie_jar_free(n->jar);
    exceptions_free(n->exceptions);
    for (size_t i = 0; i < n->mem_store.cap; i++)
        if (n->mem_store.ents[i].used) {
            buf_free(n->mem_store.ents[i].val);
            free(n->mem_store.ents[i].val);
        }
    map_free(&n->mem_store);
    for (size_t i = 0; i < n->certs.cap; i++)
        if (n->certs.ents[i].used)
            free(n->certs.ents[i].val);
    map_free(&n->certs);
    proxy_free(n);
    buf_free(&n->dns_past);
    os_bell_free(&n->bell);
    pthread_mutex_destroy(&n->mu);
    pthread_cond_destroy(&n->ev_cond);
    free(n->profile_dir);
    free(n->user_agent);
    free(n);
}

/**
 * Append the cookies a top-level page at u has; HttpOnly ones only when asked for.
 * @param n (Net*)
 * @param u (const Url*)
 * @param http_only_too (bool)
 * @param out (Buf*)
 * @return (void)
 */
void cookies_get(Net* n, const Url* u, bool http_only_too, Buf* out) {
    CookieCtx c = {.url = u, .http_api = http_only_too, .safe_method = true};
    cookie_jar_get(n->jar, &c, out);
}

/**
 * Store one cookie line for a top-level page at u; an invalid one is ignored.
 * @param n (Net*)
 * @param u (const Url*)
 * @param line (Str)
 * @param from_http (bool)
 * @return (void)
 */
void cookies_set(Net* n, const Url* u, Str line, bool from_http) {
    CookieCtx c = {.url = u, .http_api = from_http, .safe_method = true};
    if (cookie_jar_set(n->jar, &c, line))
        net_wake(n);
}

/**
 * Call fn for every stored cookie.
 * @param n (Net*)
 * @param fn (void (*)(void* ud, const CookieInfo* c))
 * @param ud (void*)
 * @return (void)
 */
void cookies_each(Net* n, void (*fn)(void* ud, const CookieInfo* c), void* ud) {
    cookie_jar_each(n->jar, fn, ud);
}

/**
 * Take over cookies of another browser.
 * @param n (Net*)
 * @param v (CookieBring*) the most important first; gets what became of each
 * @param count (size_t)
 * @return (void)
 */
void net_bring_cookies(Net* n, CookieBring* v, size_t count) { cookie_jar_bring(n->jar, v, count); }

/**
 * Take back what net_bring_cookies did last, and end the connections that knew those cookies.
 * @param n (Net*)
 * @return (bool) false when nothing is known of it
 */
bool net_unbring_cookies(Net* n) {
    const bool ok = cookie_jar_unbring(n->jar);
    if (ok)
        post_cmd(n, (Cmd){.type = CMD_FORGET});
    return ok;
}

/**
 * Tell whether script in a frame at u below the document top is held to Partitioned cookies.
 * @param n (Net*)
 * @param u (const Url*)
 * @param top (Str)
 * @param barred (bool) the frame may not use what the user granted with storage access
 * @return (bool)
 */
bool cookies_frame_refused(Net* n, const Url* u, Str top, bool barred) {
    Origin t;
    origin_parse(top, &t);
    bool r =
        t.present && third_party_refused(n, &t, &(Origin){.present = true, .url = *u}, u, barred);
    origin_free(&t);
    return r;
}

/**
 * Let what the site of u stores outlive the session.
 * @param n (Net*)
 * @param u (const Url*)
 * @return (bool) false when it did already
 */
bool net_keep_site(Net* n, const Url* u) {
    Str site = psl_registrable_domain(u->host);
    if (!cookie_jar_keep(n->jar, site.p ? site : u->host))
        return false;
    if (!n->away)
        net_wake(n);
    return true;
}

/**
 * Say whether session cookies are there again in the next run, for tabs that are.
 * @param n (Net*)
 * @param on (bool)
 * @return (void)
 */
void net_set_resume(Net* n, bool on) { cookie_jar_set_resume(n->jar, on); }

/**
 * Go on with the session cookies that the last run had for the site of a tab that is back.
 * @param n (Net*)
 * @param url (Str)
 * @return (void)
 */
void net_resume_site(Net* n, Str url) {
    Url u;
    if (!url_parse(url, NULL, &u))
        return;
    const Str site = psl_registrable_domain(u.host);
    if (u.host.n)
        cookie_jar_resume(n->jar, site.p ? site : u.host);
    url_free(&u);
}

/**
 * Tell whether what is stored under a key outlives the session; always for what is no website's.
 * @param n (Net*)
 * @param storage_key (Str)
 * @return (bool)
 */
bool net_site_kept(Net* n, Str storage_key) {
    Buf host = {0};
    net_keep_host(storage_key, &host);
    bool kept = !host.n || cookie_jar_kept(n->jar, buf_str(&host));
    buf_free(&host);
    return kept;
}

/**
 * Append the cookies that script sees in a frame at u below the document top.
 * @param n (Net*)
 * @param u (const Url*)
 * @param top (Str)
 * @param cross_site (bool)
 * @param barred (bool) the frame may not use what the user granted with storage access
 * @param out (Buf*)
 * @return (void)
 */
void cookies_frame_get(Net* n, const Url* u, Str top, bool cross_site, bool barred, Buf* out) {
    CookieCtx c = {.url         = u,
                   .safe_method = true,
                   .cross_site  = cross_site,
                   .partition   = top,
                   .third_party = cookies_frame_refused(n, u, top, barred)};
    if (n->away)
        n->away->cookies_get(n->away->ud, u, top, cross_site, barred, out);
    else
        cookie_jar_get(n->jar, &c, out);
}

/**
 * Store a cookie line written by script in a frame at u below the document top.
 * @param n (Net*)
 * @param u (const Url*)
 * @param top (Str)
 * @param cross_site (bool)
 * @param barred (bool) the frame may not use what the user granted with storage access
 * @param line (Str)
 * @return (void)
 */
void cookies_frame_set(Net* n, const Url* u, Str top, bool cross_site, bool barred, Str line) {
    CookieCtx c = {.url         = u,
                   .safe_method = true,
                   .cross_site  = cross_site,
                   .partition   = top,
                   .third_party = cookies_frame_refused(n, u, top, barred),
                   .long_lived  = !net_protection(n, top)};
    if (n->away)
        n->away->cookies_set(n->away->ud, u, top, cross_site, barred, line);
    else if (cookie_jar_set(n->jar, &c, line))
        net_wake(n);
}

/**
 * Store a cookie line for a developer tool, HttpOnly ones too.
 * @param n (Net*)
 * @param u (const Url*)
 * @param top (Str) for a Partitioned one: the site that keeps it for itself
 * @param line (Str)
 * @return (bool) false: no server at u could set it
 */
bool cookies_tool_set(Net* n, const Url* u, Str top, Str line) {
    CookieCtx c = {
        .url = u, .http_api = true, .safe_method = true, .partition = top, .long_lived = true};
    const bool ok = cookie_jar_set(n->jar, &c, line);
    if (ok)
        net_wake(n);
    return ok;
}

/**
 * Delete all cookies, or the HTTP and preflight caches; the caches follow a moment later.
 * @param n (Net*)
 * @param cookies (bool)
 * @param cache (bool)
 * @return (void)
 */
void net_clear_data(Net* n, bool cookies, bool cache) {
    if (cookies) {
        cookie_jar_clear(n->jar);
        exceptions_forget_grants(n->exceptions);
        post_cmd(n, (Cmd){.type = CMD_FORGET});
        net_forget_site(n, S(""));
    }
    if (cache)
        post_cmd(n, (Cmd){.type = CMD_CLEAR_CACHE});
}

/**
 * Forget what else signs the user in at a site, or shows them pages as if they were: remembered
 * HTTP authentication and cached files.
 * @param n (Net*)
 * @param site (Str) registrable domain, or a host without one; empty for every site
 * @return (void)
 */
void net_forget_site(Net* n, Str site) {
    Cmd c = {.type = CMD_FORGET_SITE};
    buf_puts(&c.data, site);
    post_cmd(n, c);
}

static const u32 STORE_MAGIC = 0x3153564b;

/**
 * Make a value for a store map: one malloc block with a copy of s, released by free().
 * @param s (Str)
 * @return (Str*)
 */
Str* store_value(Str s) {
    Str* v  = xmalloc(sizeof *v + s.n + 1);
    char* p = (char*)(v + 1);
    if (s.n)
        memcpy(p, s.p, s.n);
    p[s.n] = 0;
    *v     = str_n(p, s.n);
    return v;
}

/**
 * Return the number that sets a browser apart from the others of the process, or 0.
 * @param n (const Net*)
 * @return (u32)
 */
u32 net_serial(const Net* n) { return n ? n->serial : 0; }

/**
 * Cut the number of its browser off a storage key and return it; 0 when it has none.
 * @param key (Str*) "https://a.example^^2"
 * @return (u32)
 */
u32 net_key_serial(Str* key) {
    ptrdiff_t at = str_find(*key, S("^^"));
    if (at < 0)
        return 0;
    u32 serial = 0;
    for (size_t i = (size_t)at + 2; i < key->n; i++)
        serial = serial * 10 + (u32)(key->p[i] - '0');
    *key = str_sub(*key, 0, (size_t)at);
    return serial;
}

/**
 * Tell whether something is kept for a site: its origin, or that of the page around it, is in it.
 * @param key (Str) "https://a.example" or "https://a.example^https://site.example"
 * @param site (Str) registrable domain, or a host without one; an origin, for what is its own only;
 * empty for every site, but not for extensions: they lose what they keep when they are removed
 * @return (bool)
 */
bool net_key_of_site(Str key, Str site) {
    bool found = !site.n;
    net_key_serial(&key);
    if (found)
        return !str_starts(key, S("chrome-extension://"));
    ptrdiff_t top = str_find_ch(key, '^');
    Str part[2]   = {top < 0 ? key : str_sub(key, 0, (size_t)top),
                     top < 0 ? S("") : str_sub(key, (size_t)top + 1, key.n)};
    if (str_find(site, S("://")) >= 0)
        return str_eq(part[0], site);
    for (int i = 0; i < 2 && !found; i++) {
        Url u;
        if (str_starts(part[i], S("null ")))
            part[i] = str_sub(part[i], 5, part[i].n);
        if (!part[i].n || !url_parse(part[i], NULL, &u))
            continue;
        Str own = psl_registrable_domain(u.host);
        found   = str_eq(own.n ? own : u.host, site);
        url_free(&u);
    }
    return found;
}

/**
 * Count the cookies of a site; drop deletes them too, and with them session tickets and open
 * connections as net_clear_data does.
 * @param n (Net*)
 * @param site (Str)
 * @param drop (bool)
 * @param bytes (u64*) grows by their size
 * @return (size_t)
 */
size_t net_site_cookies(Net* n, Str site, bool drop, u64* bytes) {
    size_t k = cookie_jar_site(n->jar, site, drop, bytes);
    if (drop)
        post_cmd(n, (Cmd){.type = CMD_FORGET});
    return k;
}

/**
 * Tell whether a file of a stored map belongs to a site, which its first bytes say.
 * @param path (const char*)
 * @param site (Str)
 * @return (bool)
 */
static bool store_file_of(const char* path, Str site) {
    char head[2048];
    int fd      = os_open(path, OS_READ);
    ptrdiff_t k = fd < 0 ? 0 : os_read(fd, head, sizeof head);
    if (fd >= 0)
        os_close(fd);
    Reader r   = {str_n(head, (size_t)MAX(0, k)), false};
    bool magic = rd_u32(&r) == STORE_MAGIC;
    Str origin = rd_str(&r);
    return magic && !r.bad ? net_key_of_site(origin, site) : !site.n;
}

/**
 * Add up the files with stored maps of a site; drop deletes them too. Any thread may ask.
 * @param profile (Str) directory
 * @param site (Str) empty for every site
 * @param drop (bool)
 * @return (u64) bytes
 */
u64 net_site_files(Str profile, Str site, bool drop) {
    u64 sum = 0;
    char dir[PATH_MAX], path[PATH_MAX];
    if (snprintf(dir, sizeof dir, STR_FMT "/storage", STR_ARG(profile)) >= (int)sizeof dir)
        return 0;
    OsDir* d = os_dir_open(dir);
    for (const char* name; (name = os_dir_next(d));) {
        OsStat st;
        if (strlen(name) != 40 ||
            snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path ||
            !store_file_of(path, site) || !os_stat(path, &st))
            continue;
        sum += st.size;
        if (drop)
            os_remove(path);
    }
    os_dir_close(d);
    return sum;
}

/**
 * Add up the stored maps of a site, in memory or on disk; drop deletes them too.
 * @param n (Net*)
 * @param site (Str) empty for every site
 * @param drop (bool)
 * @return (u64) bytes
 */
u64 net_site_storage(Net* n, Str site, bool drop) {
    u64 sum = 0;
    for (size_t i = 0; i < n->mem_store.cap; i++)
        if (n->mem_store.ents[i].used && net_key_of_site(n->mem_store.ents[i].key, site)) {
            Buf* b = n->mem_store.ents[i].val;
            sum += b->n;
            if (drop)
                buf_free(b);
        }
    return n->profile_dir ? sum + net_site_files(str_c(n->profile_dir), site, drop) : sum;
}

/**
 * Delete the stored maps of all origins, in memory and on disk.
 * @param n (Net*)
 * @return (void)
 */
void net_clear_storage(Net* n) { net_site_storage(n, S(""), true); }

/**
 * Write the NUL-terminated file name for an origin to out; false when nothing goes to disk.
 * @param n (Net*)
 * @param origin (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool store_path(Net* n, Str origin, Buf* out) {
    if (!n->profile_dir)
        return false;
    char hex[41];
    buf_printf(out, "%s/storage", n->profile_dir);
    buf_putc(out, 0);
    os_make_dir(out->p);
    sha256_hex(origin, 20, hex);
    out->n--;
    buf_printf(out, "/%s", hex);
    buf_putc(out, 0);
    return true;
}

/**
 * Return the profile directory, empty when nothing is kept on disk.
 * @param n (const Net*)
 * @return (Str)
 */
Str net_profile_dir(const Net* n) { return n->profile_dir ? str_c(n->profile_dir) : S(""); }

/**
 * Cut the number of the browser off a key that names a file: it is another one at the next start.
 * @param n (const Net*)
 * @param key (Str*)
 * @return (void)
 */
static void disk_key(const Net* n, Str* key) {
    const ptrdiff_t tab = n->away ? str_find_ch(*key, '|') : -1;
    if (n->profile_dir)
        net_key_serial(key);
    if (tab >= 0)
        *key = str_sub(*key, (size_t)tab + 1, key->n);
}

/**
 * Append what is stored for an origin as it is kept; nothing when there is none.
 * @param n (Net*)
 * @param origin (Str)
 * @param out (Buf*)
 * @return (void)
 */
void store_bytes(Net* n, Str origin, Buf* out) {
    Buf path = {0};
    if (n->away) {
        n->away->store_load(n->away->ud, origin, out);
        return;
    }
    disk_key(n, &origin);
    if (store_path(n, origin, &path)) {
        Buf f = {0};
        file_read(path.p, &f);
        buf_puts(out, buf_str(&f));
        buf_free(&f);
    } else {
        const Buf* kept = map_get(&n->mem_store, origin);
        if (kept)
            buf_puts(out, buf_str(kept));
    }
    buf_free(&path);
}

/**
 * Keep the bytes for an origin; empty ones are the end of it.
 * @param n (Net*)
 * @param origin (Str)
 * @param bytes (Str)
 * @return (void)
 */
void store_put(Net* n, Str origin, Str bytes) {
    Buf path = {0};
    if (n->away) {
        n->away->store_save(n->away->ud, origin, bytes);
        return;
    }
    disk_key(n, &origin);
    if (store_path(n, origin, &path)) {
        if (!bytes.n)
            os_remove(path.p);
        else if (!write_atomic(path.p, bytes))
            LOGW("net", "cannot save site data");
    } else {
        Buf* slot = map_get(&n->mem_store, origin);
        if (!slot) {
            slot = xcalloc(1, sizeof *slot);
            map_set(&n->mem_store, origin, slot);
        }
        buf_free(slot);
        buf_puts(slot, bytes);
    }
    buf_free(&path);
}

/**
 * Load the stored map of an origin into out, replacing equal keys; false when there is none.
 * @param n (Net*)
 * @param origin (Str)
 * @param out (Map*)
 * @return (bool)
 */
bool store_load(Net* n, Str origin, Map* out) {
    Buf f = {0};
    store_bytes(n, origin, &f);
    disk_key(n, &origin);
    Reader r = {buf_str(&f), false};
    r.bad    = rd_u32(&r) != STORE_MAGIC || !str_eq(rd_str(&r), origin);
    u32 k    = rd_u32(&r);
    bool ok  = !r.bad;
    for (u32 i = 0; i < k && !r.bad; i++) {
        Str key = rd_str(&r), val = rd_str(&r);
        if (r.bad)
            break;
        free(map_get(out, key));
        map_set(out, key, store_value(val));
    }
    buf_free(&f);
    return ok;
}

/**
 * Replace the stored map of an origin; an empty map deletes its file.
 * @param n (Net*)
 * @param origin (Str)
 * @param m (const Map*)
 * @return (void)
 */
void store_save(Net* n, Str origin, const Map* m) {
    Buf b   = {0};
    Str key = origin;
    disk_key(n, &key);
    ser_u32(&b, STORE_MAGIC);
    ser_str(&b, key);
    ser_u32(&b, (u32)m->n);
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used) {
            ser_str(&b, m->ents[i].key);
            ser_str(&b, *(const Str*)m->ents[i].val);
        }
    store_put(n, origin, m->n ? buf_str(&b) : S(""));
    buf_free(&b);
}
