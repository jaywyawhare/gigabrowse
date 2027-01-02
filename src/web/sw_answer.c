#include "sw.h"

#define HOPS_MAX 20
#define UPDATE_MS 1000.0

const char web_sw_no_answer[] = "http: the service worker leaves it to the network";

typedef struct SwAnswer {
    SwHost* h;
    SwVersion* v;
    u64 event;
    NetRequest* r;
    Arena ar;
    Headers h_f;
    NetFetch f;
    Str client, result;
    bool navigates, headed, reload, history;
    bool only;
    int hops;
    NetResponse* head;
    Buf body;
    NetRequest* race;
    NetResponse* raced;
    Buf early;
    char* race_error;
    bool won, fell, race_over;
} SwAnswer;

/**
 * An event has no answer to give any more: what it still does is limited in time from now on.
 * @param p (SwPending*)
 * @return (void)
 */
static void let_be(SwPending* p) {
    p->ans     = NULL;
    p->streams = false;
    p->since   = now_ms();
}

/**
 * Free the record of a request, which is over or somebody else's now.
 * @param a (SwAnswer*)
 * @return (void)
 */
static void answer_free(SwAnswer* a) {
    SwHost* h = a->h;
    for (size_t i = 0; i < h->answers.n; i++)
        if (h->answers.p[i] == a) {
            vec_remove(&h->answers, i);
            break;
        }
    for (size_t i = 0; i < h->pending.n; i++)
        if (h->pending.p[i].ans == a)
            let_be(&h->pending.p[i]);
    if (a->head) {
        free((char*)a->head->status_text.p);
        headers_free(&a->head->headers);
        headers_free(&a->head->raw_headers);
        url_free(&a->head->url);
        url_free(&a->head->raw_url);
        free(a->head);
    }
    if (a->race)
        net_cancel(a->race);
    net_response_free(a->raced);
    buf_free(&a->early);
    free(a->race_error);
    sw_version_unref(a->v);
    headers_free(&a->h_f);
    arena_free(&a->ar);
    buf_free(&a->body);
    free(a);
}

/**
 * Tell the service worker about the answer to an event, if it still runs.
 * @param a (const SwAnswer*)
 * @param kind (SwTellKind) CREDIT or LEFT
 * @param n (size_t)
 * @return (void)
 */
static void say(const SwAnswer* a, SwTellKind kind, size_t n) {
    if (!a->v->th || !a->event)
        return;
    SwTell* t = sw_tell(kind);
    t->event  = a->event;
    t->n      = n;
    web_inbox_post(sw_thread_inbox(a->v->th), 0, sw_told, sw_tell_free, t);
}

/**
 * NetSource.left: nobody wants the answer any more.
 * @param ud (void*) SwAnswer*
 * @return (void)
 */
static void left(void* ud) {
    SwAnswer* a = ud;
    say(a, SWT_LEFT, 0);
    a->r = NULL;
    answer_free(a);
}

/**
 * NetSource.eased: a part of the body has been read, so more may come.
 * @param ud (void*) SwAnswer*
 * @param n (ptrdiff_t)
 * @return (void)
 */
static void eased(void* ud, ptrdiff_t n) {
    SwAnswer* a = ud;
    SwTell* t   = a->v->th && !a->won ? sw_tell(SWT_CREDIT) : NULL;
    if (!t)
        return;
    t->event = a->event;
    t->n     = (size_t)n;
    web_inbox_post(sw_thread_inbox(a->v->th), 0, sw_told, sw_tell_free, t);
}

/**
 * The network's answer to a race is the one: stop listening to the version and pass it on.
 * @param a (SwAnswer*) gone afterwards when the answer had come whole
 * @return (void)
 */
static void race_won(SwAnswer* a) {
    say(a, SWT_LEFT, 0);
    for (size_t i = 0; i < a->h->pending.n; i++)
        if (a->h->pending.p[i].ans == a)
            let_be(&a->h->pending.p[i]);
    a->won            = true;
    a->event          = 0;
    NetResponse* head = a->raced;
    a->raced          = NULL;
    if (!net_outside_head(a->r, a->f.dest, head)) {
        answer_free(a);
        return;
    }
    net_outside_data(a->r, buf_str(&a->early));
    a->early.n = 0;
    if (a->race_over) {
        net_outside_end(a->r, a->race_error);
        answer_free(a);
    }
}

/**
 * NetCallbacks.headers of the request that races the version.
 * @param ud (void*) SwAnswer*
 * @param r (const NetResponse*)
 * @return (void)
 */
static void race_headers(void* ud, const NetResponse* r) {
    SwAnswer* a = ud;
    a->raced    = net_response_copy(r);
    if (a->fell || (r->raw_status >= 200 && r->raw_status < 300))
        race_won(a);
}

/**
 * NetCallbacks.data of the request that races the version.
 * @param ud (void*) SwAnswer*
 * @param chunk (Str)
 * @return (void)
 */
static void race_data(void* ud, Str chunk) {
    SwAnswer* a = ud;
    if (a->won)
        net_outside_data(a->r, chunk);
    else
        buf_puts(&a->early, chunk);
}

static void to_network(SwAnswer* a);

/**
 * NetCallbacks.done of the request that races the version.
 * @param ud (void*) SwAnswer*
 * @param error (const char*) or NULL
 * @return (void)
 */
static void race_done(void* ud, const char* error) {
    SwAnswer* a   = ud;
    a->race       = NULL;
    a->race_over  = true;
    a->race_error = error ? str_dupz(str_c(error)) : NULL;
    if (a->won) {
        net_outside_end(a->r, error);
        answer_free(a);
    } else if (a->fell && !a->raced)
        to_network(a);
}

/**
 * Let the network answer.
 * @param a (SwAnswer*) gone afterwards
 * @return (void)
 */
static void to_network(SwAnswer* a) {
    if (a->race || a->raced) {
        a->fell = true;
        if (a->raced)
            race_won(a);
        return;
    }
    if (a->only)
        net_outside_end(a->r, web_sw_no_answer);
    else
        net_outside_send(a->r, &a->f);
    answer_free(a);
}

/**
 * End a request.
 * @param a (SwAnswer*) gone afterwards
 * @param error (const char*) or NULL
 * @return (void)
 */
static void finish(SwAnswer* a, const char* error) {
    net_outside_end(a->r, error);
    answer_free(a);
}

/**
 * The version ended before it had answered.
 * @param a (SwAnswer*)
 * @return (void)
 */
void sw_answer_lost(SwAnswer* a) {
    bool harmless = !a->event || !a->f.method.n || str_eq(a->f.method, S("GET")) ||
                    str_eq(a->f.method, S("HEAD"));
    if (a->h->ending)
        finish(a, "blocked: the browser ends");
    else if (!a->headed && !a->head && harmless)
        to_network(a);
    else
        finish(a, "http: the service worker stopped");
}

/**
 * Tell why a response does not fit the request, or NULL (Fetch, "HTTP fetch", step 5).
 * @param a (const SwAnswer*)
 * @param u (const SwUp*)
 * @return (const char*)
 */
static const char* misfit(const SwAnswer* a, const SwUp* u) {
    const ReqMode m = a->f.mode;
    const char* bad = "http: the service worker's response does not fit the request";
    if (u->error)
        return u->error;
    if (u->type == WE_ResponseType_error)
        return "http: the service worker gave an error";
    if (u->type == WE_ResponseType_opaque && m != MODE_NO_CORS)
        return bad;
    if (u->type == WE_ResponseType_opaque && a->f.embed == EMBED_AGREED &&
        net_embed_refused(&u->h, a->f.origin, u->url))
        return "blocked: Cross-Origin-Resource-Policy";
    if (u->type == WE_ResponseType_cors && m == MODE_SAME_ORIGIN)
        return bad;
    bool manual = a->f.redirect == REDIR_MANUAL || a->f.redirect == REDIR_WEB;
    if (u->type == WE_ResponseType_opaqueredirect && !manual)
        return bad;
    return u->redirected && a->f.redirect != REDIR_FOLLOW ? bad : NULL;
}

/**
 * Make the head of the answer out of what the service worker sent.
 * @param a (const SwAnswer*)
 * @param u (SwUp*) loses its headers
 * @return (NetResponse*)
 */
static NetResponse* head_of(const SwAnswer* a, SwUp* u) {
    static const u8 types[] = {[WE_ResponseType_basic]          = RESP_BASIC,
                               [WE_ResponseType_cors]           = RESP_CORS,
                               [WE_ResponseType_default]        = RESP_DEFAULT,
                               [WE_ResponseType_error]          = RESP_ERROR,
                               [WE_ResponseType_opaque]         = RESP_OPAQUE,
                               [WE_ResponseType_opaqueredirect] = RESP_OPAQUE_REDIRECT};
    NetResponse* n          = xcalloc(1, sizeof *n);
    n->type                 = types[u->type];
    n->raw_status           = u->status;
    n->raw_served           = true;
    n->from_cache           = true;
    n->raw_headers          = u->h;
    u->h                    = (Headers){0};
    bool hidden             = n->type == RESP_OPAQUE || n->type == RESP_OPAQUE_REDIRECT;
    n->status               = hidden ? 0 : u->status;
    n->status_text          = sw_own(hidden ? S("") : u->text);
    n->redirected           = u->redirected && !hidden;
    for (size_t i = 0; !hidden && i < n->raw_headers.n; i++)
        headers_add(&n->headers, n->raw_headers.p[i].name, n->raw_headers.p[i].value);
    Str at          = u->url.n && !a->navigates ? u->url : a->f.url;
    n->raw_url.port = n->url.port = -1;
    if (!url_parse(at, NULL, &n->raw_url))
        n->raw_url = (Url){.port = -1};
    if (n->type != RESP_OPAQUE && !url_parse(at, NULL, &n->url))
        n->url = (Url){.port = -1};
    return n;
}

/**
 * The body is whole.
 * @param a (SwAnswer*) gone afterwards
 * @param error (const char*) or NULL
 * @return (void)
 */
static void body_end(SwAnswer* a, const char* error) {
    NetResponse* head = a->head;
    if (!head || error) {
        finish(a, error);
        return;
    }
    if (!net_digest_matches(a->f.integrity, buf_str(&a->body))) {
        finish(a, "integrity: digest does not match");
        return;
    }
    a->head = NULL;
    if (net_outside_head(a->r, a->f.dest, head)) {
        net_outside_data(a->r, buf_str(&a->body));
        finish(a, NULL);
    } else
        answer_free(a);
}

/**
 * A registration goes away: end or pass on the answers of its versions, also those that waited for
 * one to become active.
 * @param h (SwHost*)
 * @param r (const SwReg*)
 * @return (void)
 */
void sw_answers_lost(SwHost* h, const SwReg* r) {
    for (size_t i = h->answers.n; i-- > 0;)
        if (h->answers.p[i]->v->reg == r)
            sw_answer_lost(h->answers.p[i]);
}

/**
 * Make the fetch event for a request as it is now.
 * @param a (const SwAnswer*)
 * @return (SwEvent*)
 */
static SwEvent* event_for(const SwAnswer* a) {
    SwEvent* e   = sw_event_new(a->v, SWE_FETCH);
    e->f         = net_fetch_copy(&e->ar, &a->f, &e->h);
    e->f.headers = &e->h;
    Url to;
    Buf from = {0};
    if (url_parse(a->f.url, NULL, &to)) {
        referrer_compute(a->f.referrer, a->f.referrer_policy, &to, &from);
        url_free(&to);
    }
    e->f.referrer = arena_str(&e->ar, from.n ? buf_str(&from) : S(""));
    buf_free(&from);
    e->client_id = sw_own(a->client);
    e->result_id = sw_own(a->result);
    e->reload    = a->reload;
    e->history   = a->history;
    if (!headers_get(&e->h, S("accept")).p)
        headers_add(&e->h, S("Accept"), net_accept(a->f.mode, a->f.dest));
    if (a->navigates)
        headers_add(&e->h, S("Upgrade-Insecure-Requests"), S("1"));
    return e;
}

/**
 * Have the network begin with a document while the service worker starts.
 * @param a (const SwAnswer*)
 * @return (void*) see sw_relay_take
 */
static void* preload(const SwAnswer* a) {
    const SwReg* r = a->v->reg;
    Headers h      = {0};
    NetFetch f     = a->f;
    for (size_t i = 0; i < a->h_f.n; i++)
        headers_add(&h, a->h_f.p[i].name, a->h_f.p[i].value);
    headers_add(&h, S("Service-Worker-Navigation-Preload"),
                r->preload_value.p ? r->preload_value : S("true"));
    f.headers   = &h;
    f.redirect  = REDIR_MANUAL;
    void* relay = sw_relay_begin(a->v->th, &f);
    headers_free(&h);
    return relay;
}

/**
 * Send the fetch event of a request, unless its version is still being activated.
 * @param a (SwAnswer*) may be gone afterwards
 * @return (void)
 */
static void ask(SwAnswer* a) {
    if (a->won || a->v->state == WE_ServiceWorkerState_activating)
        return;
    SwEvent* e = event_for(a);
    a->event   = e->id;
    if (a->navigates && !a->only && a->v->reg->preload && str_eq(a->f.method, S("GET")) &&
        sw_version_wake(a->v))
        e->preload = preload(a);
    SwPending* p = sw_send(a->v, e);
    if (p)
        p->ans = a;
    else
        to_network(a);
}

/**
 * Follow a redirect that the service worker made up: it is asked again, for the new address.
 * @param a (SwAnswer*) may be gone afterwards
 * @param u (SwUp*) the head of the redirect; it becomes an opaque one where the caller follows
 * @return (bool) false: it is no redirect, or not for us to follow
 */
static bool follow(SwAnswer* a, SwUp* u) {
    static const int moves[] = {301, 302, 303, 307, 308};
    bool redirect            = false;
    Str to                   = headers_get(&u->h, S("location"));
    for (size_t i = 0; i < ARRAY_LEN(moves); i++)
        redirect |= u->status == moves[i];
    if (!redirect || !to.p || u->type == WE_ResponseType_opaque ||
        u->type == WE_ResponseType_opaqueredirect)
        return false;
    if (a->f.redirect == REDIR_MANUAL || a->f.redirect == REDIR_WEB) {
        u->type = WE_ResponseType_opaqueredirect;
        return false;
    }
    Url from, next;
    bool ok =
        a->f.redirect == REDIR_FOLLOW && ++a->hops <= HOPS_MAX && url_parse(a->f.url, NULL, &from);
    if (ok) {
        ok = url_parse(to, &from, &next);
        url_free(&from);
    }
    if (ok) {
        ok = str_starts(next.scheme, S("http"));
        if (u->status == 303 || (u->status < 303 && str_eq(a->f.method, S("POST")))) {
            a->f.method = S("GET");
            a->f.body   = (Str){0};
        }
        a->f.url = arena_str(&a->ar, next.href);
        url_free(&next);
    }
    say(a, SWT_LEFT, 0);
    for (size_t i = 0; i < a->h->pending.n; i++)
        if (a->h->pending.p[i].ans == a)
            let_be(&a->h->pending.p[i]);
    if (ok)
        ask(a);
    else
        finish(a, "http: the service worker's redirect cannot be followed");
    return true;
}

/**
 * Hear what a service worker answers to an event.
 * @param h (SwHost*)
 * @param u (SwUp*)
 * @return (void)
 */
void sw_answer_up(SwHost* h, SwUp* u) {
    SwAnswer* a = NULL;
    for (size_t i = 0; i < h->answers.n && !a; i++)
        a = h->answers.p[i]->event == u->event ? h->answers.p[i] : NULL;
    if (!a)
        return;
    const char* bad;
    if (u->kind == SWU_HEAD && a->race) {
        net_cancel(a->race);
        a->race = NULL;
    }
    if (u->kind == SWU_HEAD) {
        net_response_free(a->raced);
        a->raced = NULL;
    }
    switch (u->kind) {
    case SWU_FALLBACK:
        to_network(a);
        break;
    case SWU_HEAD:
        if (!u->error && follow(a, u))
            break;
        bad = misfit(a, u);
        if (bad) {
            say(a, SWT_LEFT, 0);
            finish(a, bad);
            break;
        }
        if (a->f.integrity.n) {
            a->head = head_of(a, u);
            break;
        }
        a->headed = true;
        for (size_t i = 0; i < h->pending.n; i++)
            h->pending.p[i].streams |= h->pending.p[i].ans == a;
        if (!net_outside_head(a->r, a->f.dest, head_of(a, u))) {
            say(a, SWT_LEFT, 0);
            answer_free(a);
        }
        break;
    case SWU_DATA:
        if (a->head) {
            buf_puts(&a->body, buf_str(&u->data));
            say(a, SWT_CREDIT, u->data.n);
        } else
            net_outside_data(a->r, buf_str(&u->data));
        break;
    case SWU_END:
        body_end(a, u->error);
        break;
    default:
        break;
    }
}

/**
 * A version is active now: ask it what had to wait for that.
 * @param h (SwHost*)
 * @param v (SwVersion*)
 * @return (void)
 */
void sw_answers_go(SwHost* h, SwVersion* v) {
    for (size_t i = h->answers.n; i-- > 0;)
        if (i < h->answers.n && h->answers.p[i]->v == v && !h->answers.p[i]->event)
            ask(h->answers.p[i]);
}

/**
 * Return the version that answers the requests of a registration's pages, or NULL.
 * @param r (SwReg*) or NULL
 * @param f (const NetFetch*)
 * @return (SwVersion*)
 */
static SwVersion* answers(SwReg* r, const NetFetch* f) {
    SwVersion* v = r ? r->at[SW_ACTIVE] : NULL;
    if (str_eq(f->dest, S("embed")) || str_eq(f->dest, S("object")))
        return NULL;
    return v && (v->fetches || v->routes.n) && !f->direct && !f->withheld &&
                   str_starts(f->url, S("http"))
               ? v
               : NULL;
}

typedef struct Asking {
    Str client, result;
    bool navigates, reload, history, only;
} Asking;

typedef struct Kept {
    SwUp head;
    Buf body;
} Kept;

/**
 * Answer a request with what a route took from a cache, as if the version had sent it.
 * @param a (SwAnswer*) gone afterwards
 * @param k (Kept*) loses its headers
 * @return (void)
 */
static void from_cache(SwAnswer* a, Kept* k) {
    SwHost* h = a->h;
    u64 event = a->event = ++h->ids;
    k->head.kind         = SWU_HEAD;
    k->head.event        = event;
    sw_answer_up(h, &k->head);
    SwUp rest = {.kind = SWU_DATA, .event = event, .data = k->body};
    if (k->body.n)
        sw_answer_up(h, &rest);
    rest.kind = SWU_END;
    sw_answer_up(h, &rest);
}

/**
 * Drop what was taken from a cache.
 * @param k (Kept*)
 * @return (void)
 */
static void kept_free(Kept* k) {
    free((char*)k->head.text.p);
    free((char*)k->head.url.p);
    headers_free(&k->head.h);
    buf_free(&k->body);
}

/**
 * Tell how the routes of a version have a request answered.
 * @param v (SwVersion*)
 * @param f (const NetFetch*)
 * @param k (Kept*) gets what a cache has for it
 * @return (SwRoute) SW_TO_CACHE, SW_TO_HANDLER or SW_TO_RACE; SW_TO_NETWORK: the version has no say
 */
static SwRoute routed(SwVersion* v, const NetFetch* f, Kept* k) {
    Arena a = {0};
    Str cache;
    SwRoute to = sw_route(v, f, &a, &cache);
    if (to == SW_TO_CACHE && !web_caches_route(net_profile_dir(v->reg->h->net), v->reg->key, cache,
                                               f, &k->head, &k->body))
        to = SW_TO_NETWORK;
    else if (to == SW_TO_RACE && v->fetches && str_eq(f->method.n ? f->method : S("GET"), S("GET")))
        to = SW_TO_RACE;
    else if (to == SW_UNROUTED || to == SW_TO_HANDLER || to == SW_TO_RACE)
        to = v->fetches ? SW_TO_HANDLER : SW_TO_NETWORK;
    arena_free(&a);
    return to;
}

/**
 * Make a request that a version is to answer.
 * @param v (SwVersion*)
 * @param f (const NetFetch*) copied
 * @param cb (const NetCallbacks*)
 * @param k (const Asking*)
 * @return (NetRequest*) or NULL when its routes leave the request to the network
 */
static NetRequest* answer_new(SwVersion* v, const NetFetch* f, const NetCallbacks* cb,
                              const Asking* k) {
    Kept kept  = {0};
    SwRoute to = routed(v, f, &kept);
    if (to == SW_TO_NETWORK)
        return NULL;
    SwAnswer* a  = xcalloc(1, sizeof *a);
    a->h         = v->reg->h;
    a->v         = sw_version_ref(v);
    a->f         = net_fetch_copy(&a->ar, f, &a->h_f);
    a->navigates = k->navigates;
    a->reload    = k->reload;
    a->history   = k->history;
    a->only      = k->only;
    a->client    = arena_str(&a->ar, k->client);
    a->result    = arena_str(&a->ar, k->result);
    a->r         = net_outside(a->h->net, cb, &(NetSource){.ud = a, .left = left, .eased = eased});
    vec_push(&a->h->answers, a);
    NetRequest* r = a->r;
    if (to == SW_TO_CACHE)
        from_cache(a, &kept);
    else {
        if (to == SW_TO_RACE)
            a->race = net_fetch(a->h->net, &a->f,
                                &(NetCallbacks){a, race_headers, race_data, race_done, NULL});
        ask(a);
    }
    kept_free(&kept);
    return r;
}

/**
 * Ask the service worker that controls a page for the answer to one of its requests.
 * @param w (Web*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) as from net_fetch, or NULL when none is to answer
 */
NetRequest* web_sw_ask(Web* w, const NetFetch* f, const NetCallbacks* cb) {
    if (!w || !w->sw || !w->sw->ctl || !w->page)
        return NULL;
    SwHost* h    = sw_host(page_browser(w->page), false);
    SwVersion* v = h ? answers(sw_reg(h, w->sw->ctl), f) : NULL;
    return v ? answer_new(v, f, cb, &(Asking){.client = str_c(w->sw->id)}) : NULL;
}

/**
 * Tell whether an address may have service workers in a page: it and all pages around it are
 * secure, and the page has an origin.
 * @param p (Page*)
 * @param url (Str)
 * @param u (Url*) parsed when true
 * @return (bool)
 */
static bool may_serve(Page* p, Str url, Url* u) {
    if (!str_starts(url, S("http")) || !web_url_secure(url))
        return false;
    for (Page* up = page_parent(p); up; up = page_parent(up))
        if (!page_web(up) || !page_web(up)->secure)
            return false;
    return url_parse(url, NULL, u);
}

/**
 * Find the registration for the document at an address that a page goes to.
 * @param h (SwHost*)
 * @param p (Page*)
 * @param url (Str)
 * @return (SwReg*) or NULL
 */
static SwReg* reg_for(SwHost* h, Page* p, Str url) {
    Url u;
    if (!h->regs.n || !may_serve(p, url, &u))
        return NULL;
    Buf o = {0}, key = {0};
    url_origin(&u, &o);
    web_storage_key_at(p, buf_str(&o), &key);
    SwReg* r = sw_match(h, buf_str(&key), url);
    if (r)
        sw_try(r);
    buf_free(&o);
    buf_free(&key);
    url_free(&u);
    return r;
}

/**
 * Ask a service worker for a document.
 * @param p (Page*) that goes there
 * @param f (const NetFetch*)
 * @param how (int) 1: again, 2: back or forward
 * @param id (Str) that the document will have as a client
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) as from net_fetch, or NULL when none is to answer
 */
NetRequest* web_sw_go(Page* p, const NetFetch* f, int how, Str id, const NetCallbacks* cb) {
    SwHost* h = sw_host(page_browser(p), false);
    SwReg* r  = h ? reg_for(h, p, f->url) : NULL;
    if (!answers(r, f) || net_warns(h->net, f->url, !page_parent(p)))
        return NULL;
    Web* from = page_web(p);
    Asking k  = {.navigates = true, .reload = how == 1, .history = how == 2, .result = id};
    if (from && from->sw && sw_is_client(h, from) && page_parent(p))
        k.client = str_c(from->sw->id);
    sw_job_soon(r, UPDATE_MS);
    return answer_new(r->at[SW_ACTIVE], f, cb, &k);
}

/**
 * Ask a service worker for a document of a tab that is not here yet.
 * @param b (Browser*)
 * @param key (Str) the storage key of the document
 * @param f (const NetFetch*)
 * @param how (int) 1: it is loaded again, 2: back or forward
 * @param client (Str) the id of the page that is to come
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) or NULL
 */
NetRequest* web_sw_answer(Browser* b, Str key, const NetFetch* f, int how, Str client,
                          const NetCallbacks* cb) {
    SwHost* h = sw_host(b, false);
    SwReg* r  = h ? sw_match(h, key, f->url) : NULL;
    if (r)
        sw_try(r);
    if (!answers(r, f))
        return NULL;
    sw_job_soon(r, UPDATE_MS);
    return answer_new(r->at[SW_ACTIVE], f, cb,
                      &(Asking){.navigates = true,
                                .only      = true,
                                .reload    = how == 1,
                                .history   = how == 2,
                                .result    = client});
}

/**
 * A document has begun: the registration for its address controls it from the start, and is looked
 * at for an update. One without an address of its own has what its creator has.
 * @param w (Web*) of the document
 * @param id (Str) from web_sw_go's caller, or empty
 * @param around (Web*) that made it, or NULL
 * @param past (bool) the user asked for it past all caches
 * @return (void)
 */
void web_sw_landed(Web* w, Str id, Web* around, bool past) {
    SwHost* h = w->page ? sw_host(page_browser(w->page), false) : NULL;
    if (!h || !h->regs.n || !w->doc || !sw_is_client(h, w))
        return;
    if (id.n)
        snprintf(web_sw(w)->id, sizeof w->sw->id, STR_FMT, STR_ARG(id));
    sw_opened(h, w);
    if (!str_starts(w->doc->url, S("http"))) {
        if (around && around->sw && around->sw->ctl)
            web_sw(w)->ctl = around->sw->ctl;
        return;
    }
    SwReg* r = reg_for(h, w->page, w->doc->url);
    if (!r || !r->at[SW_ACTIVE])
        return;
    if (!past)
        web_sw(w)->ctl = r->id;
    sw_job_soon(r, UPDATE_MS);
}
