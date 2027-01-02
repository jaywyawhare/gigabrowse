#include "internal.h"

#define SLICE 24576

/**
 * Take a request off its document, once, and undo what it holds back.
 * @param q (Req*)
 * @return (void)
 */
static void req_unlink(Req* q) {
    if (q->finished)
        return;
    q->finished = true;
    if (q->prev)
        q->prev->next = q->next;
    else
        q->v->reqs = q->next;
    if (q->next)
        q->next->prev = q->prev;
    if (q->blocks)
        q->v->nblock--;
    if (q->module)
        q->v->nmodule--;
}

/**
 * Free a request that has been unlinked.
 * @param q (Req*)
 * @return (void)
 */
static void req_free(Req* q) {
    if (q->el)
        q->el->n.pins--;
    buf_free(&q->body);
    drop_own(&q->type);
    drop_own(&q->url);
    drop_own(&q->asked);
    drop_own(&q->dest);
    drop_own(&q->integrity);
    resp_free(q->resp);
    drop_own(&q->coding);
    csp_unref(q->who.csp);
    free(q);
}

static void rq_done(void* ud, const char* err);

/**
 * Tell whether the policies let a request go to an address, or on to one that it was sent to.
 * @param q (Req*)
 * @param v (View*) of the document that it is for
 * @param url (Str)
 * @param redirected (bool)
 * @return (bool)
 */
static bool policy_lets(Req* q, View* v, Str url, bool redirected) {
    const Str asked = redirected ? q->asked : S("");
    if (q->by_worker)
        return csp_worker_url(v, &q->who, q->dest, url, asked);
    if (!v->csp || (q->pass && v->trusted_module && str_eq(q->dest, S("script"))))
        return true;
    if (!q->guess)
        return csp_url(v, q->dest, url, q->el, q->parser, asked);
    return !redirected || q->guess == 2 || csp_peek(v, q->dest, url, S(""), S(""));
}

/**
 * Tell whether the policies let a request have gone by all the addresses that led to its answer.
 * @param q (Req*)
 * @param r (const NetResponse*) of one that was redirected or answered by a service worker
 * @return (bool)
 */
static bool route_lets(Req* q, const NetResponse* r) {
    Str rest = r->raw_via, hop;
    while (csp_next_hop(&rest, &hop))
        if (!policy_lets(q, q->v, hop, true))
            return false;
    return policy_lets(q, q->v, r->raw_url.href, true);
}

/**
 * Resource timing: may this document see more than that it happened?
 * @param v (const View*)
 * @param r (const NetResponse*)
 * @return (bool)
 */
static bool timing_hidden(const View* v, const NetResponse* r) {
    Buf o = {0}, t = {0};
    url_origin(&r->raw_url, &o);
    bool ok = str_eq(buf_str(&o), v->site->ser);
    o.n     = 0;
    headers_get_all(&r->raw_headers, S("timing-allow-origin"), &t);
    for (Str s = buf_str(&t); s.n && !ok;) {
        ptrdiff_t c = str_find_ch(s, ',');
        Str one     = str_trim(c < 0 ? s : str_sub(s, 0, (size_t)c));
        ok          = str_eq(one, S("*")) || str_eq(one, v->site->ser);
        s           = c < 0 ? S("") : str_sub(s, (size_t)c + 1, s.n);
    }
    buf_free(&o);
    buf_free(&t);
    return !ok;
}

/**
 * Return initiatorType of a request: the element's name, else a guess from the destination.
 * @param q (const Req*)
 * @param f (const NetFetch*)
 * @return (const char*)
 */
static const char* initiator_of(const Req* q, const NetFetch* f) {
    static const struct {
        u32 tag;
        const char* name;
    } t[] = {{T_script, "script"}, {T_link, "link"},   {T_img, "img"},
             {T_iframe, "iframe"}, {T_input, "input"}, {T_video, "video"},
             {T_audio, "audio"},   {T_embed, "embed"}, {T_object, "object"}};

    if (q->el)
        for (size_t i = 0; i < ARRAY_LEN(t); i++)
            if (q->el->tag == t[i].tag)
                return t[i].name;
    return str_eq(f->dest, S("script")) ? "script"
           : str_eq(f->dest, S("image")) || str_eq(f->dest, S("font")) ||
                   str_eq(f->dest, S("style"))
               ? "css"
           : f->dest.n ? "other"
                       : "fetch";
}

/**
 * Give the realm the resource timing entry of a finished request.
 * @param q (Req*)
 * @return (void)
 */
static void note_timing(Req* q) {
    View* v = q->v;
    if (!v->web || !live(v) || !q->t_headers)
        return;
    web_note_resource(v->web, &(WebResource){.url              = q->asked,
                                             .content_type     = q->type,
                                             .content_encoding = q->coding,
                                             .protocol         = str_c(q->protocol),
                                             .initiator        = q->initiator,
                                             .start            = q->t0,
                                             .headers          = q->t_headers,
                                             .end              = now_ms(),
                                             .encoded          = q->wire ? q->wire : q->got,
                                             .decoded          = q->got,
                                             .status           = q->status,
                                             .hidden           = q->hidden,
                                             .cached           = q->cached});
}

/**
 * Take in the head of a response; a redirect that the policy forbids ends the request.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void rq_headers(void* ud, const NetResponse* r) {
    Req* q = ud;
    if (q->refused)
        return;
    clear_site_data(q->v, r, false);
    q->t_headers = now_ms();
    q->hidden    = timing_hidden(q->v, r);
    q->cached    = r->from_cache;
    q->protocol  = r->protocol;
    q->status    = r->raw_status;
    q->opaque    = r->type == RESP_OPAQUE;
    set_own(&q->coding, headers_get(&r->raw_headers, S("content-encoding")));
    for (Str n = str_trim(headers_get(&r->raw_headers, S("content-length")));
         n.n && ch_digit(n.p[0]) && q->wire < (u64)1 << 50; n = str_sub(n, 1, n.n))
        q->wire = q->wire * 10 + (u64)(n.p[0] - '0');
    if (q->pass) {
        set_own(&q->type, headers_get(&r->raw_headers, S("content-type")));
        if (!q->url.n)
            set_own(&q->url, r->raw_url.href);
    }
    if ((r->raw_redirected || r->raw_served) && !route_lets(q, r)) {
        net_cancel(q->r);
        q->refused = true;
        rq_done(q, "blocked: content security policy");
        return;
    }
    if (q->keep) {
        resp_free(q->resp);
        q->resp = resp_copy(r);
    }
    if (q->pass) {
        Browser* b = q->v->b;
        engine_enter(b);
        if (q->cb.headers)
            q->cb.headers(q->cb.ud, r);
        engine_leave(b);
        return;
    }
    q->status = r->raw_status;
    resp_type(&r->raw_headers, &q->type);
    q->nosniff =
        str_ieq(str_trim(headers_get(&r->raw_headers, S("x-content-type-options"))), S("nosniff"));
    set_own(&q->url, r->raw_url.href);
}

/**
 * Collect body bytes, or pass them on for a request made by script.
 * @param ud (void*)
 * @param c (Str)
 * @return (void)
 */
static void rq_data(void* ud, Str c) {
    Req* q = ud;
    if (q->refused)
        return;
    q->got += c.n;
    if (!q->pass) {
        buf_puts(&q->body, c);
        return;
    }
    Browser* b = q->v->b;
    engine_enter(b);
    if (q->cb.data)
        q->cb.data(q->cb.ud, c);
    engine_leave(b);
}

/**
 * Pass upload progress on to script.
 * @param ud (void*)
 * @param a (u64)
 * @param t (u64)
 * @return (void)
 */
static void rq_sent(void* ud, u64 a, u64 t) {
    Req* q     = ud;
    Browser* b = q->v->b;
    engine_enter(b);
    if (q->cb.sent)
        q->cb.sent(q->cb.ud, a, t);
    engine_leave(b);
}

/**
 * End a request with a result, NULL for success; its owner is told and it is freed.
 * @param q (Req*)
 * @param err (const char*)
 * @return (void)
 */
void req_finish(Req* q, const char* err) { rq_done(q, err); }

/**
 * Unlink a finished request, tell its owner, and free it.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void rq_done(void* ud, const char* err) {
    Req* q     = ud;
    Browser* b = q->v->b;
    engine_enter(b);
    q->r = NULL;
    if (q->refused)
        err = q->blocked ? "blocked: by the browser" : "blocked: content security policy";

    bool blocks = q->blocks, module = q->module;
    View* v   = q->v;
    q->blocks = q->module = false;
    req_unlink(q);
    if (!err)
        note_timing(q);
    if (q->pass) {
        if (q->cb.done)
            q->cb.done(q->cb.ud, err);
    } else
        q->done(q, err);
    if (blocks)
        v->nblock--;
    if (module)
        v->nmodule--;
    req_free(q);
    engine_leave(b);
}

/**
 * Put a request on its document, counting it if it holds back the load event.
 * @param v (View*)
 * @param q (Req*)
 * @return (void)
 */
static void req_link(View* v, Req* q) {
    q->v    = v;
    q->next = v->reqs;
    if (v->reqs)
        v->reqs->prev = q;
    v->reqs = q;
    if (q->blocks)
        v->nblock++;
    if (q->module)
        v->nmodule++;
}

/**
 * Return in whose name a document asks: that of the page a page was made from, see page_set_source.
 * @param host (const Page*) the page that the document is in
 * @param v (const View*)
 * @return (const View*)
 */
static const View* asker(const Page* host, const View* v) {
    return host->source ? host->source->v : v;
}

/**
 * Fill in what a request says of the document that sends it, and how it treats the cache.
 * @param v (const View*)
 * @param host (const Page*) the page that the document is in
 * @param f (NetFetch*)
 * @return (void)
 */
static void say_who_asks(const View* v, const Page* host, NetFetch* f) {
    const View* as = asker(host, v);
    if (!f->origin.n)
        f->origin = as->site->ser;
    if (!f->referrer.p && str_starts(as->url.scheme, S("http")))
        f->referrer = as->url.href;
    if (!f->referrer_policy.n)
        f->referrer_policy = as->policy;
    const View* top = asker(host, top_of((Page*)(uintptr_t)host)->v);
    f->top_origin   = v->bare ? partition_of(v->p, true) : site_partition(top->site, &top->url);
    f->discreet     = page_discreet(v->p, as->url.href);
    if (v->hard && v->stage != ST_LOADED && f->cache == CACHE_DEFAULT)
        f->cache = CACHE_RELOAD;
    near_limits(as, as->beyond, f);
    f->embed = page_embeds(v->p);
    f->barred |= !page_may_ask_storage(v->p);
}

/**
 * Send a request to the service worker of a document, or without one to the network.
 * @param v (View*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
static NetRequest* answered(View* v, const NetFetch* f, const NetCallbacks* cb) {
    NetRequest* r = page_acts(v->p)->no_service ? NULL : web_sw_ask(v->web, f, cb);
    return r ? r : net_fetch(v->b->net, f, cb);
}

/**
 * Refuse a request that sends something where only reading is allowed, and count it unless it is
 * one that the host blocks anyway.
 * @param v (View*)
 * @param q (Req*)
 * @param f (NetFetch*) emptied when refused
 * @return (void)
 */
static void hold_back(View* v, Req* q, NetFetch* f) {
    const PageHost* h = &root_of(v->p)->h;
    const bool reads  = !f->method.n || str_eq(f->method, S("GET")) || str_eq(f->method, S("HEAD"));
    if (!v->b->get_only || (reads && !f->body.n))
        return;
    v->b->unsent += !h->block || !h->block(h->ud, f->url, f->dest);
    q->refused = true;
    f->url     = S("about:refused");
    f->method  = S("GET");
    f->body    = (Str){0};
    f->headers = NULL;
}

/**
 * Send a request after policy, upgrade and preload checks; a refused one fails later.
 * @param v (View*)
 * @param q (Req*)
 * @param in (const NetFetch*)
 * @return (Req*)
 */
static Req* req_send(View* v, Req* q, const NetFetch* in) {
    NetFetch f = *in;
    Buf up     = {0};
    set_own(&q->dest, f.dest);
    set_own(&q->asked, f.url);
    q->sends = f.body.n > 0;
    hold_back(v, q, &f);
    Page* host = root_of(v->p);
    if (!q->refused && host->h.block && host->h.block(host->h.ud, f.url, f.dest)) {
        q->refused = q->blocked = true;
        f.url                   = S("about:refused");
        f.body                  = (Str){0};
    }
    if (!q->refused && v->web && !web_blob_url_mine(v->web, f.url)) {
        q->refused = true;
        f.url      = S("about:refused");
    }
    if (!q->refused) {
        if (csp_upgrade(v->csp, f.url, &up) || csp_upgrade(q->who.csp, f.url, &up))
            f.url = buf_str(&up);
        if (!policy_lets(q, v, f.url, false)) {
            q->refused = true;
            f.url      = S("about:refused");
        }
    }
    say_who_asks(v, host, &f);
    if (q->by_worker)
        f.embed = q->who.embed;
    f.from = v->p->serial;
    f.withheld &= !q->refused;
    req_link(v, q);
    q->t0        = now_ms();
    q->initiator = initiator_of(q, in);
    if (web_watch && v->web && !q->refused && !q->by_worker)
        web_watch->asks(web_watch->ud, v->web, v->p, f.url,
                        v->hp && v->stage == ST_PARSING ? html_parser_line(v->hp) : 0);
    if (!q->refused && !q->keep && !q->by_worker && preload_take(v, q, &f)) {
        buf_free(&up);
        return q;
    }
    NetCallbacks cb = {.ud      = q,
                       .headers = rq_headers,
                       .data    = rq_data,
                       .done    = rq_done,
                       .sent    = q->cb.sent ? rq_sent : NULL};
    q->r            = q->refused ? net_fetch(v->b->net, &f, &cb) : answered(v, &f, &cb);
    buf_free(&up);
    return q;
}

/**
 * Request a resource for a document; done is called once unless it is cancelled.
 * @param v (View*)
 * @param o (const ReqOpts*)
 * @param done (void (*)(Req*, const char*))
 * @param ud (void*)
 * @return (Req*)
 */
Req* req_start(View* v, const ReqOpts* o, void (*done)(Req*, const char*), void* ud) {
    Req* q    = xcalloc(1, sizeof *q);
    q->blocks = o->blocks;
    q->done   = done;
    q->ud     = ud;
    q->el     = o->el;
    q->url    = own(o->url);
    q->parser = o->parser;
    q->keep   = o->keep;
    q->guess  = o->guess;
    if (q->el)
        q->el->n.pins++;
    return req_send(v, q,
                    &(NetFetch){.method          = S("GET"),
                                .url             = o->url,
                                .dest            = o->dest,
                                .integrity       = o->integrity,
                                .referrer_policy = o->policy,
                                .mode            = o->mode,
                                .cred            = o->cred,
                                .same_site       = o->same_site,
                                .priority        = o->priority});
}

/**
 * Detach a request from the preload or network that answers it; keepalive ones go on.
 * @param q (Req*)
 * @return (void)
 */
static void let_go(Req* q) {
    if (q->from)
        preload_leave(q);
    else if (q->r) {
        if (q->keepalive)
            net_detach(q->r);
        else
            net_cancel(q->r);
    }
}

/**
 * Drop a request without telling its owner; NULL and finished ones are allowed.
 * @param q (Req*)
 * @return (void)
 */
void req_cancel(Req* q) {
    if (!q || q->finished)
        return;
    let_go(q);
    req_unlink(q);
    req_free(q);
}

/**
 * The document gives up on a request: its owner hears of it, script only when `tell`.
 * @param q (Req*)
 * @param tell (bool)
 * @return (void)
 */
void req_abort(Req* q, bool tell) {
    let_go(q);
    q->r = NULL;
    req_unlink(q);
    if (!q->pass)
        q->done(q, "blocked: stopped");
    else if (tell && q->cb.done)
        q->cb.done(q->cb.ud, "blocked: stopped");
    req_free(q);
}

/**
 * Tell whether a request succeeded: no error, and status 2xx or none at all.
 * @param q (const Req*)
 * @param err (const char*)
 * @return (bool)
 */
bool req_ok(const Req* q, const char* err) {
    return !err && (q->status == 0 || (q->status >= 200 && q->status < 300));
}

/**
 * Find a request of page_fetch in a document by the name that its caller got; the name of one that
 * is over finds nothing.
 * @param v (const View*)
 * @param r (const NetRequest*)
 * @return (Req*) or NULL
 */
static Req* req_named(const View* v, const NetRequest* r) {
    Req* q = r ? v->reqs : NULL;
    while (q && q->name != (uintptr_t)r)
        q = q->next;
    return q;
}

/**
 * Send a request for script; NULL when the document is gone.
 * @param p (Page*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* page_fetch(Page* p, const NetFetch* f, const NetCallbacks* cb) {
    return page_fetch_for(p, NULL, f, cb);
}

/**
 * Send a request for script of a page or of a worker that it has; NULL when the document is gone.
 * @param p (Page*)
 * @param who (const CspWorker*) the worker, or NULL
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* page_fetch_for(Page* p, const CspWorker* who, const NetFetch* f,
                           const NetCallbacks* cb) {
    static u64 names;
    View* v = p->v;
    if (!live(v))
        return NULL;
    login_carried(v, f->url, f->body);
    v->sends++;
    Req* q         = xcalloc(1, sizeof *q);
    const u64 name = q->name = ++names;
    q->pass                  = true;
    q->keepalive             = f->keepalive;
    q->cb                    = *cb;
    q->blocks                = f->priority >= 0 && v->stage != ST_LOADED;
    q->module = str_eq(f->dest, S("script")) && f->priority >= 0 && v->stage != ST_LOADED;
    if (who) {
        q->by_worker = true;
        q->who       = *who;
        csp_ref(who->csp);
    }
    NetFetch g = *f;
    g.withheld = f->keepalive && page_withholds(p, f->url, false);
    req_send(v, q, &g);
    return (NetRequest*)(uintptr_t)name;
}

/**
 * Adjust the count of delivered bytes that nobody has read of a request of page_fetch.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @param n (ptrdiff_t)
 * @return (void)
 */
void page_fetch_unread(Page* p, NetRequest* r, ptrdiff_t n) {
    const Req* q = p->dead ? NULL : req_named(p->v, r);
    if (q && q->r)
        net_unread(q->r, n);
}

static const f64 WORKER_ANSWER_MS = 60000;

/**
 * Block until a request of page_fetch is over, running only its callbacks; false when the time ran
 * out first.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @param timeout_ms (f64)
 * @return (bool)
 */
bool page_fetch_wait(Page* p, NetRequest* r, f64 timeout_ms) {
    const Req* q = p->dead ? NULL : req_named(p->v, r);
    if (!q || !q->r)
        return false;
    if (!net_outside_waits(q->r))
        return net_wait(p->b->net, q->r, timeout_ms);
    NetRequest* const asked = q->r;
    const f64 until         = now_ms() + MIN(timeout_ms, WORKER_ANSWER_MS);
    for (f64 left = until - now_ms(); left > 0; left = until - now_ms()) {
        web_sw_turn(p->b);
        if (net_wait(p->b->net, asked, MIN(left, 5)))
            return true;
    }
    return false;
}

/**
 * Cancel a request of page_fetch, whichever page it belongs to; no callback follows.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @return (void)
 */
void page_fetch_cancel(Page* p, NetRequest* r) {
    const Browser* b = p->b;
    for (size_t i = 0; r && i < b->pages.n; i++) {
        Req* q = req_named(b->pages.p[i]->v, r);
        if (q) {
            q->keepalive = false;
            req_cancel(q);
            return;
        }
    }
}

/**
 * Give up a request of page_fetch, letting a keepalive one finish unobserved.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @return (void)
 */
void page_fetch_leave(Page* p, NetRequest* r) {
    const Browser* b = p->b;
    for (size_t i = 0; r && i < b->pages.n; i++) {
        Req* q = req_named(b->pages.p[i]->v, r);
        if (q) {
            req_cancel(q);
            return;
        }
    }
}

/**
 * Add d to the count of things that hold back the load event.
 * @param v (View*)
 * @param d (int)
 * @return (void)
 */
void view_block(View* v, int d) { v->nblock += d; }

/**
 * Set the request and credentials mode from the crossorigin attribute of e.
 * @param v (const View*)
 * @param e (const Element*)
 * @param module (bool)
 * @param o (ReqOpts*)
 * @return (void)
 */
void cors_attr(const View* v, const Element* e, bool module, ReqOpts* o) {
    Attr* a   = el_attr(e, A_crossorigin);
    bool cred = a && str_ieq(a->value, S("use-credentials"));
    o->mode   = a || module ? MODE_CORS : MODE_NO_CORS;
    o->cred   = o->mode == MODE_NO_CORS || cred ? CRED_INCLUDE : CRED_SAME_ORIGIN;
    if (str_eq(v->url.scheme, S("file")) && str_starts(o->url, S("file:")))
        o->mode = MODE_NO_CORS;
}

/**
 * The Content-Type of a response.
 * @param h (const Headers*)
 * @param out (Str*)
 * @return (void)
 */
void resp_type(const Headers* h, Str* out) {
    Buf b = {0};
    MimeType m;
    headers_get_all(h, S("content-type"), &b);
    if (str_find_ch(buf_str(&b), ',') >= 0) {
        bool ok = mime_extract(buf_str(&b), &m);
        b.n     = 0;
        if (ok)
            mime_serialize(&m, &b);
        mime_free(&m);
    }
    set_own(out, buf_str(&b));
    buf_free(&b);
}

/**
 * Return the encoding named by the charset of a Content-Type, or NULL.
 * @param ct (Str)
 * @return (const char*)
 */
const char* enc_of_type(Str ct) {
    for (size_t i = 0; i + 8 <= ct.n; i++)
        if (str_ieq(str_sub(ct, i, i + 8), S("charset="))) {
            Str v         = str_sub(ct, i + 8, ct.n);
            ptrdiff_t end = str_find_ch(v, ';');
            v             = str_trim(end < 0 ? v : str_sub(v, 0, (size_t)end));
            if (v.n >= 2 && (v.p[0] == '"' || v.p[0] == '\''))
                v = str_sub(v, 1, v.n - (v.p[v.n - 1] == v.p[0]));
            return enc_for_label(v);
        }
    return NULL;
}

/**
 * Append s decoded to UTF-8; a byte order mark wins over enc, NULL means UTF-8.
 * @param s (Str)
 * @param enc (const char*)
 * @param out (Buf*)
 * @return (void)
 */
void decode_text(Str s, const char* enc, Buf* out) {
    if (str_starts(s, S("\xEF\xBB\xBF")))
        enc = "UTF-8";
    else if (str_starts(s, S("\xFE\xFF")))
        enc = "UTF-16BE";
    else if (str_starts(s, S("\xFF\xFE")))
        enc = "UTF-16LE";
    EncDecoder* d = enc_decoder_new(enc ? enc : "UTF-8", false, false);
    if (!d) {
        buf_puts(out, s);
        return;
    }
    enc_decode(d, s, true, out);
    enc_decoder_free(d);
}

/**
 * Queue a task that runs after delay milliseconds; el is pinned until then and s copied.
 * @param v (View*)
 * @param fn (void (*)(View*, Task*))
 * @param el (Element*)
 * @param s (Str)
 * @param delay (f64)
 * @return (void)
 */
void view_post(View* v, void (*fn)(View*, Task*), Element* el, Str s, f64 delay) {
    if (v->dead)
        return;
    if (el)
        el->n.pins++;
    vec_push(&v->tasks,
             (Task){.fn = fn, .el = el, .s = own(s), .due = delay > 0 ? now_ms() + delay : 0});
}

/**
 * Tell whether a document has tasks that are due: what waits for an idle moment comes later.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_tasks_wait(const Page* p) {
    for (size_t i = 0; !p->dead && i < p->v->tasks.n; i++)
        if (!p->v->tasks.p[i].due)
            return true;
    return false;
}

/**
 * Run the tasks that are due now, not those they post; true when any ran.
 * @param v (View*)
 * @return (bool)
 */
bool view_tasks(View* v) {
    if (!v->tasks.n)
        return false;
    VEC(Task) now_q = {0}, later = {0};
    memcpy(&now_q, &v->tasks, sizeof now_q);
    memset(&v->tasks, 0, sizeof v->tasks);
    bool did = false;
    f64 now  = now_ms();
    for (size_t i = 0; i < now_q.n; i++) {
        Task t = now_q.p[i];
        if (t.due > now && !v->dead) {
            vec_push(&later, t);
            continue;
        }
        if (live(v)) {
            engine_task(v->b);
            prof_enter(PROF_SCRIPT);
            t.fn(v, &t);
            prof_leave();
            did = true;
        }
        if (t.el)
            t.el->n.pins--;
        free((char*)t.s.p);
    }
    for (size_t i = 0; i < v->tasks.n; i++)
        vec_push(&later, v->tasks.p[i]);
    vec_free(&v->tasks);
    vec_free(&now_q);
    memcpy(&v->tasks, &later, sizeof later);
    return did;
}

/**
 * Task: fire the event named by its string at its element.
 * @param v (View*)
 * @param t (Task*)
 * @return (void)
 */
static void fire_task(View* v, Task* t) {
    if (v->web)
        web_dispatch_simple(v->web, &t->el->n, t->s, (EventInit){0});
}

/**
 * Withdraw the queued load event of a frame's blank page; false when there is none.
 * @param e (Element*)
 * @return (bool)
 */
bool page_take_blank_load(Element* e) {
    Page* c = page_of_frame(e);
    View* v = c && c->parent ? c->parent->v : NULL;
    if (!v || !c->v || !c->v->initial || c->nav)
        return false;
    for (size_t i = 0; i < v->tasks.n; i++)
        if (v->tasks.p[i].fn == fire_task && v->tasks.p[i].el == e) {
            free((char*)v->tasks.p[i].s.p);
            vec_remove(&v->tasks, i);
            e->n.pins--;
            return true;
        }
    return false;
}

/**
 * The blank page of a new iframe loads while the parser inserts it: a script that comes next in the
 * source finds that load over, and an onload it sets is for what it navigates to.
 * @param v (View*)
 * @return (void)
 */
void view_blank_loads(View* v) {
    for (size_t i = 0; live(v) && v->web && i < v->tasks.n; i++) {
        Element* e = v->tasks.p[i].el;
        if (v->tasks.p[i].fn != fire_task || !el_is(&e->n, T_iframe))
            continue;
        e->n.pins++;
        if (page_take_blank_load(e)) {
            web_dispatch_simple(v->web, &e->n, S("load"), (EventInit){0});
            i = (size_t)-1;
        }
        e->n.pins--;
    }
}

/**
 * Queue a task that fires a plain event at el.
 * @param v (View*)
 * @param el (Element*)
 * @param type (const char*)
 * @return (void)
 */
void view_fire(View* v, Element* el, const char* type) {
    view_post(v, fire_task, el, str_c(type), 0);
}

/**
 * Parser hook: handle a script end tag; true makes the parser wait.
 * @param ud (void*)
 * @param e (Element*)
 * @return (bool)
 */
static bool hook_script(void* ud, Element* e) {
    View* v = ud;
    return live(v) && !v->stopped && script_from_parser(v, e);
}

/**
 * Get the URL out of what follows the time in a refresh: "url=x", quoted or not, or just "x".
 * @param s (Str)
 * @return (Str)
 */
static Str refresh_url(Str s) {
    Str u = str_trim(s);
    if (u.n >= 3 && str_ieq(str_sub(u, 0, 3), S("url"))) {
        Str r = str_trim(str_sub(u, 3, u.n));
        if (r.n && r.p[0] == '=')
            u = str_trim(str_sub(r, 1, r.n));
    }
    if (!u.n || (u.p[0] != '"' && u.p[0] != '\''))
        return u;
    ptrdiff_t q = str_find_ch(str_sub(u, 1, u.n), u.p[0]);
    return q < 0 ? str_sub(u, 1, u.n) : str_sub(u, 1, 1 + (size_t)q);
}

/**
 * Read the time of a refresh and what separates it from the URL.
 * @param c (Str) trimmed, not empty
 * @param seconds (f64*) without the fraction
 * @param at (size_t*) gets where the URL may begin
 * @return (bool) false when the value is not valid
 */
static bool refresh_time(Str c, f64* seconds, size_t* at) {
    size_t i = 0;
    f64 s    = 0;
    while (i < c.n && ch_digit(c.p[i]))
        s = s * 10 + (c.p[i++] - '0');
    if (!i && c.p[0] != '.')
        return false;
    while (i < c.n && (ch_digit(c.p[i]) || c.p[i] == '.'))
        i++;
    size_t digits = i;
    while (i < c.n && ch_ws((u8)c.p[i]))
        i++;
    if (i < c.n && (c.p[i] == ';' || c.p[i] == ','))
        i++;
    else if (i < c.n && i == digits)
        return false;
    *seconds = s;
    *at      = i;
    return true;
}

/**
 * The value of <meta http-equiv=refresh> or of a Refresh header: "5; url=x", "0;URL='x'", "5".
 * @param v (View*)
 * @param c (Str)
 * @return (void)
 */
void view_refresh(View* v, Str c) {
    size_t i;
    f64 s;
    c = str_trim(c);
    if (!c.n || v->refresh.on || sandboxed(v->p, SB_SCRIPTS) || !refresh_time(c, &s, &i))
        return;
    Str u = refresh_url(str_sub(c, i, c.n));
    Url t, base;
    if (!url_parse(v->doc->base_url, NULL, &base))
        return;
    if (url_parse(u, &base, &t)) {
        if (u.n == 0) {
            url_free(&t);
            url_copy(&v->url, &t);
        }
        if (!str_eq(t.scheme, S("javascript")))
            v->refresh = (Refresh){.on      = true,
                                   .replace = s < 1,
                                   .at      = now_ms() + MIN(s, 1e6) * 1000,
                                   .url     = own(t.href)};
        url_free(&t);
    }
    url_free(&base);
}

/**
 * Resolve a URL of the document in its encoding, into the arena; null when invalid.
 * @param v (View*)
 * @param a (Arena*)
 * @param rel (Str)
 * @return (Str)
 */
Str view_url_of(View* v, Arena* a, Str rel) {
    Url base, u;
    Str r      = {0};
    bool based = url_parse(v->doc->base_url, NULL, &base);
    if (url_parse_enc(rel, based ? &base : NULL, v->doc->encoding.n ? v->doc->encoding.p : NULL,
                      &u)) {
        r = arena_str(a, u.href);
        url_free(&u);
    }
    if (based)
        url_free(&base);
    return r;
}

/**
 * The value of a <meta name=color-scheme>: bits of light and dark, 0 for normal, -1 when it is no
 * valid color-scheme.
 * @param s (Str)
 * @return (int)
 */
static int scheme_of(Str s) {
    static const char* const wide[] = {"inherit", "initial", "unset", "revert", "revert-layer"};
    s                               = str_trim(s);
    for (size_t i = 0; i < ARRAY_LEN(wide); i++)
        if (str_ieq(s, str_c(wide[i])))
            return -1;
    if (!s.n || str_find_ch(s, '(') >= 0 || !css_supports(S("color-scheme"), s))
        return -1;
    int bits = 0;
    for (size_t i = 0; i < s.n;) {
        while (i < s.n && ch_ws((u8)s.p[i]))
            i++;
        size_t f = i;
        while (i < s.n && !ch_ws((u8)s.p[i]))
            i++;
        Str w = str_n(s.p + f, i - f);
        bits |= str_ieq(w, S("light")) ? 1 : str_ieq(w, S("dark")) ? 2 : 0;
    }
    return bits;
}

/**
 * Restyle when the first valid <meta name=color-scheme> says something new.
 * @param v (View*)
 * @return (void)
 */
void view_color_scheme(View* v) {
    int k = -1;
    for (Node* n = &v->doc->n; n && k < 0; n = node_next(n, &v->doc->n))
        if (el_is(n, T_meta) && str_ieq(el_get((Element*)n, A_name), S("color-scheme")))
            k = scheme_of(el_get((Element*)n, A_content));
    if (v->page_scheme == MAX(k, 0))
        return;
    v->page_scheme = (u8)MAX(k, 0);
    view_env(v);
}

/**
 * Carry out a <meta>: refresh, policy, color scheme, referrer and encoding.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
void view_meta(View* v, Element* e) {
    if (node_root(&e->n) != &v->doc->n)
        return;
    Str he = el_get(e, A_http_equiv), name = el_get(e, A_name);
    if (str_ieq(he, S("refresh")))
        view_refresh(v, el_get(e, A_content));
    if (str_ieq(he, S("content-security-policy")) && e->n.parent && el_is(e->n.parent, T_head))
        csp_meta(v, el_get(e, A_content));
    if (str_ieq(name, S("color-scheme")))
        view_color_scheme(v);
    if (str_ieq(name, S("referrer")) && el_get(e, A_content).n)
        set_own(&v->policy, str_trim(el_get(e, A_content)));
    if (v->nav && v->nav->tentative && v->kind == DOC_HTML && !v->opened) {
        const char* enc = el_has(e, A_charset)             ? enc_for_label(el_get(e, A_charset))
                          : str_ieq(he, S("content-type")) ? enc_of_type(el_get(e, A_content))
                                                           : NULL;
        if (!enc)
            return;
        if (str_starts(str_c(enc), S("UTF-16")))
            enc = "UTF-8";
        if (str_ieq(str_c(enc), S("x-user-defined")))
            enc = "windows-1252";
        if (v->enc && !strcmp(enc, v->enc))
            v->nav->tentative = false;
        else
            v->restart = enc;
    }
}

/**
 * Parser hook: act on a style, meta, title or select that is now complete.
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void hook_done(void* ud, Element* e) {
    View* v = ud;
    if (!live(v) || e->ns != NS_HTML)
        return;
    if (e->tag == T_style)
        sheet_el_changed(v, e);
    else if (e->tag == T_meta && e->n.in_document)
        view_meta(v, e);
    else if (e->tag == T_title)
        v->title_dirty = true;
    else if (e->tag == T_select)
        select_update_selectedcontent(e, NULL);
}

/**
 * Parser hook: record the form owner the parser gave a control.
 * @param ud (void*)
 * @param control (Element*)
 * @param form (Element*)
 * @return (void)
 */
static void hook_form(void* ud, Element* control, Element* form) {
    View* v = ud;
    Web* w  = live(v) ? view_web(v) : NULL;
    if (w)
        web_set_form_owner(w, control, form);
}

/**
 * Fill in the hooks that connect a parser to the document.
 * @param v (View*)
 * @param h (HtmlParserHooks*)
 * @return (void)
 */
void parser_hooks(View* v, HtmlParserHooks* h) {
    *h = (HtmlParserHooks){
        .ud = v, .script = hook_script, .element_done = hook_done, .form_owner = hook_form};
    if (v->b->hooks.phase)
        h->root = parser_root;
}

/**
 * Parse one slice of input; true when it did something.
 * @param v (View*)
 * @return (bool)
 */
bool view_parse(View* v) {
    if (!live(v) || v->in_parser || v->in_script || v->stage != ST_PARSING || v->stopped)
        return false;
    if (v->restart) {
        const char* e = v->restart;
        v->restart    = NULL;
        nav_restart(v, e);
        return true;
    }
    if (v->blocking) {
        if (v->scan_wait != v->in.n) {
            v->scan_wait = v->in.n;
            prof_enter(PROF_SCAN);
            preload_scan(v);
            prof_leave();
        }
        return false;
    }
    engine_task(v->b);
    if (v->kind == DOC_XML && !v->hp) {
        if (!v->eof)
            return false;
        if (!v->xp) {
            HtmlParserHooks h;
            parser_hooks(v, &h);
            h.element_done = hook_done;
            v->xp          = xml_parser_new(v->doc, buf_str(&v->in), &h);
        }
        v->in_parser++;
        bool done = xml_parser_run(v->xp);
        v->in_parser--;
        if (done && live(v)) {
            v->stage = ST_DEFER;
            view_set_ready(v, "interactive");
        }
        return true;
    }
    if ((v->kind == DOC_TEXT || v->kind == DOC_DIR) && !v->opened)
        return view_doc_feed(v);
    if (!v->hp)
        return false;
    if (html_parser_done(v->hp)) {
        v->stage = ST_DEFER;
        view_set_ready(v, "interactive");
        return true;
    }
    if (v->at < v->in.n) {
        Str s = str_sub(buf_str(&v->in), v->at, v->at + SLICE);
        v->at += s.n;
        v->in_parser++;
        prof_enter(PROF_PARSE);
        html_parser_feed(v->hp, s);
        prof_leave();
        v->in_parser--;
        return true;
    }
    if (!v->eof)
        return false;
    v->in_parser++;
    html_parser_finish(v->hp);
    v->in_parser--;
    return true;
}

/**
 * Run document.open(): drop loads and content and start a new parser.
 * @param p (Page*)
 * @return (void)
 */
void page_document_open(Page* p) {
    View* v = p->v;
    if (!live(v) || v->no_write || v->in_unload || v->kind == DOC_XML)
        return;
    if (v->hp && !html_parser_done(v->hp) && (v->in_script || v->in_parser))
        return;
    if (p->nav) {
        nav_drop(p->nav);
        p->nav = NULL;
    }
    if (v->nav) {
        nav_drop(v->nav);
        v->nav = NULL;
    }
    scripts_free(v);
    if (v->hp)
        html_parser_free(v->hp);
    v->hp = NULL;
    while (v->doc->n.first)
        node_remove(v->doc->n.first);
    if (!v->doc->mode_locked)
        v->doc->quirks = QUIRKS_NO;
    v->in.n = v->at = 0;
    v->eof          = false;
    v->opened       = true;
    v->load_muted   = v->telling_load;
    v->stopped      = false;
    v->initial      = false;
    v->refresh.on   = false;
    v->blocking     = NULL;
    v->stage        = ST_PARSING;
    HtmlParserHooks h;
    parser_hooks(v, &h);
    v->hp    = html_parser_new(v->doc, &h, v->scripting);
    v->ready = "loading";
}

/**
 * Run document.close(): finish the parser that document.open() started.
 * @param p (Page*)
 * @return (void)
 */
void page_document_close(Page* p) {
    View* v = p->v;
    if (!live(v) || !v->opened)
        return;
    v->eof = true;
    if (!v->hp || v->in_parser || v->in_script || v->stage != ST_PARSING || v->blocking ||
        v->stopped)
        return;
    v->in_parser++;
    html_parser_finish(v->hp);
    v->in_parser--;
    if (live(v) && v->stage == ST_PARSING && v->hp && html_parser_done(v->hp)) {
        v->stage = ST_DEFER;
        view_set_ready(v, "interactive");
    }
}

/**
 * Put markup in place of what a document has: its window stays, as with document.write.
 * @param p (Page*) or a frame
 * @param html (Str)
 * @return (void)
 */
void page_document_put(Page* p, Str html) {
    View* v = p && !p->dead ? p->v : NULL;
    if (!live(v))
        return;
    engine_enter(p->b);
    page_document_open(p);
    HtmlParser* hp = page_parser(p);
    if (hp) {
        v->in_parser++;
        html_parser_write(hp, html);
        v->in_parser--;
        if (live(v))
            page_document_close(p);
    }
    engine_leave(p->b);
}

/**
 * Stop loading: abort requests and scripts and count the document as loaded.
 * @param v (View*)
 * @return (void)
 */
void view_stop(View* v) {
    if (v->dead)
        return;
    for (int i = 0; v->reqs && i < 10000; i++)
        req_abort(v->reqs, true);
    if (v->nav) {
        nav_drop(v->nav);
        v->nav = NULL;
    }
    v->refresh.on = false;
    if (v->stage == ST_LOADED)
        return;
    v->stopped = true;
    scripts_free(v);
    v->css_block = v->css_hold = 0;
    v->stage                   = ST_LOADED;
    v->ready                   = "complete";
    v->force                   = true;
}

/**
 * Compute the base URL from the first <base href>, or the fallback base URL.
 * @param v (View*)
 * @return (void)
 */
void view_update_base(View* v) {
    v->base_dirty = false;
    Element* b    = NULL;
    Document* d   = v->doc;
    for (Node* n = &d->n; n && !b; n = node_next(n, &d->n))
        if (el_is(n, T_base) && el_has((Element*)n, A_href))
            b = (Element*)n;
    Str fall = v->url.href;
    if (str_starts(v->url.href, S("about:")) && v->p->parent)
        fall = v->p->parent->v->doc->base_url;
    else if (str_starts(v->url.href, S("about:blank"))) {
        if (!b)
            return;
        fall = d->base_url;
    }
    Url f, u;
    if (!url_parse(fall, NULL, &f))
        return;
    if (b && url_parse(el_get(b, A_href), &f, &u)) {
        if (!str_eq(u.scheme, S("data")) && !str_eq(u.scheme, S("javascript")) &&
            csp_base(v, u.href))
            fall = u.href;
        set_own(&d->base_url, fall);
        url_free(&u);
    } else
        set_own(&d->base_url, fall);
    url_free(&f);
}

/**
 * Set document.readyState, a static string, and fire readystatechange.
 * @param v (View*)
 * @param s (const char*)
 * @return (void)
 */
void view_set_ready(View* v, const char* s) {
    if (v->p->waking && !strcmp(s, "interactive"))
        waking_parsed(v);
    v->ready = s;
    if (v->web)
        web_dispatch_simple(v->web, &v->doc->n, S("readystatechange"), (EventInit){0});
}

/**
 * Goes to where the history entry was left, or to the fragment.
 * @param v (View*)
 * @param last (bool)
 * @return (void)
 */
static void first_scroll(View* v, bool last) {
    if (v->frag_done || (v->placed && (v->sx != v->placed_x || v->sy != v->placed_y))) {
        v->frag_done = true;
        return;
    }
    Entry* e = page_entry(v->p);
    if (e->sx || e->sy) {
        if (!str_eq(e->restoration, S("manual"))) {
            f32 x = e->sx, y = e->sy;
            view_scroll(v, x, y);
        }
    } else if (v->url.has_fragment)
        view_fragment(v, !v->placed || (!v->target && !v->focus));
    v->frag_done = last;
    v->placed    = true;
    v->placed_x  = v->sx;
    v->placed_y  = v->sy;
}

/**
 * Tell whether a frame still holds back the load event of the page around it.
 * @param p (Page*)
 * @return (bool)
 */
bool page_blocks_load(Page* p) { return p->nav || p->v->stage != ST_LOADED || away_waits(p); }

/**
 * Finish the load: readyState complete, load, pageshow, then tell the frame or tab.
 * @param v (View*)
 * @return (void)
 */
static void complete(View* v) {
    Page* p = v->p;
    if (v->nav) {
        nav_drop(v->nav);
        v->nav = NULL;
    }
    v->stage = ST_LOADED;
    if (v->hp) {
        html_parser_free(v->hp);
        v->hp = NULL;
    }
    if (v->xp) {
        xml_parser_free(v->xp);
        v->xp = NULL;
    }
    view_set_ready(v, "complete");
    if (live(v))
        first_scroll(v, false);
    v->completing = true;
    if (live(v) && v->web)
        web_dispatch_simple(v->web, NULL, S("load"), (EventInit){0});
    if (live(v) && v->web)
        view_transition_event(v, S("pageshow"), false);
    v->completing = false;
    view_phase(v, DOC_COMPLETE);
    if (!live(v))
        return;
    if (!is_inner(p) && !p->hidden)
        p->next_frame = 0;
    first_scroll(v, true);
    waking_loaded(v);
    if (!live(v))
        return;
    if (v->print_due)
        page_print(p);
    if (!live(v))
        return;
    if (is_inner(p))
        frame_loaded(p);
    else {
        if (!p->nav)
            page_loading(p, false, 1);
        if (live(v))
            favicon_load(v);
    }
}

/**
 * Go where a refresh of the page says.
 * @param v (View*)
 * @return (void)
 */
static void run_refresh(View* v) {
    v->refresh.on = false;
    Str u         = own(v->refresh.url);
    nav_go(v->p, v->p, u, str_eq(u, v->url.href) || v->refresh.replace ? HIST_REPLACE : HIST_PUSH);
    drop_own(&u);
}

/**
 * Fire DOMContentLoaded and scroll to the fragment if the sheets are there.
 * @param v (View*)
 * @return (void)
 */
static void content_loaded(View* v) {
    v->stage = ST_CONTENT;
    view_phase(v, DOC_STARTED);
    if (!live(v))
        return;
    engine_task(v->b);
    if (v->nav_type && !v->is_error)
        formstate_restore(v);
    if (!v->p->parent)
        prof_mark(MARK_CONTENT);
    prof_enter(PROF_SCRIPT);
    if (v->web)
        web_dispatch_simple(v->web, &v->doc->n, S("DOMContentLoaded"),
                            (EventInit){.bubbles = true});
    view_phase(v, DOC_CONTENT);
    if (live(v) && !v->css_block)
        first_scroll(v, false);
    prof_leave();
    page_loading(v->p, true, 0.8f);
}

/**
 * Tell whether a frame of a page is still on its way.
 * @param p (const Page*)
 * @return (bool)
 */
static bool frames_wait(const Page* p) {
    for (size_t i = 0; i < p->frames.n; i++)
        if (page_blocks_load(p->frames.p[i]))
            return true;
    return false;
}

/**
 * Tell whether nothing that the load event waits for is left, in the document or its frames.
 * @param v (const View*)
 * @return (bool)
 */
static bool all_loaded(const View* v) {
    const Page* p = v->p;
    if (p->parent && p->nav && p->nav->from_web)
        return false;
    if (v->nblock || v->tasks.n || v->img_q.n || v->obj_q.n || v->sheets_dirty || v->async.n ||
        v->inorder.n)
        return false;
    return !frames_wait(p);
}

/**
 * Tell whether a page that nobody has seen yet could be drawn before its next script runs.
 * @param v (View*)
 * @return (bool)
 */
static bool first_frame_due(View* v) {
    return !v->gave_way && !is_inner(v->p) && !v->p->hidden && v->painted < 2 && scripts_due(v) &&
           view_wants_frame(v);
}

/**
 * Advance the life cycle: title, scripts, refresh, DOMContentLoaded and load.
 * @param v (View*)
 * @return (bool)
 */
bool view_progress(View* v) {
    if (!live(v) || v->in_parser || v->in_script)
        return false;
    if (v->base_dirty)
        view_update_base(v);
    if (v->title_dirty) {
        v->title_dirty = false;
        if (!v->p->parent)
            page_title(v->p);
    }
    if (first_frame_due(v)) {
        v->gave_way      = true;
        v->p->next_frame = 0;
        return true;
    }
    bool did = scripts_run(v);
    if (!live(v))
        return true;
    if (v->refresh.on && v->stage == ST_LOADED && now_ms() >= v->refresh.at) {
        run_refresh(v);
        return true;
    }
    if (v->stage == ST_DEFER && !scripts_deferred_left(v)) {
        content_loaded(v);
        return true;
    }
    if (v->stage == ST_LOADED && v->p->loading && !v->p->nav && !frames_wait(v->p))
        page_loading(v->p, false, 1);
    if (v->stage != ST_CONTENT || did || !all_loaded(v))
        return did;
    if (view_dirty(v)) {
        view_update(v);
        if (v->nblock || !live(v))
            return true;
    }
    engine_task(v->b);
    if (!v->p->parent)
        prof_mark(MARK_LOAD);
    prof_enter(PROF_SCRIPT);
    complete(v);
    prof_leave();
    return true;
}
