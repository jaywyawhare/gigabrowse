#include "fetch.h"

/**
 * Copy s into a NUL-terminated string that the caller frees.
 * @param s (Str)
 * @return (Str)
 */
static Str own(Str s) { return (Str){str_dupz(s), s.n}; }

/**
 * Make a JS string from a ByteString: every byte becomes one Latin-1 character.
 * @param w (Web*)
 * @param s (Str)
 * @return (JSValue)
 */
JSValue web_byte_str(Web* w, Str s) {
    Buf b = {0};
    latin1_to_utf8((const u8*)s.p, s.n, &b);
    JSValue v = web_str(w, buf_str(&b));
    buf_free(&b);
    return v;
}

/**
 * Return the network stack of the page's browser, or NULL when the window has no page.
 * @param w (Web*)
 * @return (Net*)
 */
Net* web_net(Web* w) {
    Browser* b = w->page ? page_browser(w->page) : NULL;
    return b ? browser_net(b) : NULL;
}

/**
 * List op as in flight in window w, with keep rooted until web_op_remove(); kill stops it.
 * @param w (Web*)
 * @param op (WebOp*)
 * @param keep (JSValue)
 * @param kill (void (*)(WebOp*))
 * @return (void)
 */
void web_op_add(Web* w, WebOp* op, JSValue keep, void (*kill)(WebOp*)) {
    op->w    = w;
    op->kill = kill;
    op->root = js_root(w->rt->rt, keep);
    op->next = w->ops;
    op->at   = &w->ops;
    if (op->next)
        op->next->at = &op->next;
    w->ops = op;
}

/**
 * Take op off its window's list and unroot its value; does nothing the second time.
 * @param op (WebOp*)
 * @return (void)
 */
void web_op_remove(WebOp* op) {
    if (!op->at)
        return;
    *op->at = op->next;
    if (op->next)
        op->next->at = op->at;
    op->at = NULL;
    js_unroot(op->w->rt->rt, op->root);
}

/**
 * Kill every request the window has in flight, without calling script, and drop its blob URLs.
 * @param w (Web*)
 * @return (void)
 */
void web_net_shutdown(Web* w) {
    while (w->ops) {
        WebOp* op    = w->ops;
        JSValue hold = *op->root;
        web_op_remove(op);
        op->kill(op);
        HOLD(hold);
    }
    web_blob_urls_drop(w);
}

/**
 * Start a request for window w; NULL when there is no network or the request is blocked.
 * @param w (Web*)
 * @param f (NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* web_fetch_start(Web* w, NetFetch* f, const NetCallbacks* cb) {
    return web_fetch(w, f, cb);
}

/**
 * Finalizer of Headers: free the list, its sorted view and the order.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void headers_done(JSRuntime* rt, void* p) {
    WebHeaders* h = p;
    headers_free(&h->h);
    headers_free(&h->view);
    vec_free(&h->order);
}

/**
 * Compare two Header entries by name, for sorting.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_name(const void* a, const void* b) {
    return str_cmp(((const Header*)a)->name, ((const Header*)b)->name);
}

/**
 * What iteration shows: names in lower case, sorted, values of one name joined, except those of
 * Set-Cookie.
 * @param h (WebHeaders*)
 * @return (void)
 */
static void sort_view(WebHeaders* h) {
    if (h->sorted)
        return;
    h->sorted = true;
    headers_free(&h->view);
    h->view  = (Headers){0};
    Map seen = {0};
    for (size_t i = 0; i < h->h.n; i++) {
        Buf low = {0}, v = {0};
        for (size_t k = 0; k < h->h.p[i].name.n; k++)
            buf_putc(&low, (char)ch_lower(h->h.p[i].name.p[k]));
        Str name = buf_str(&low);
        if (str_eq(name, S("set-cookie")))
            headers_add(&h->view, name, h->h.p[i].value);
        else if (!map_has(&seen, name)) {
            map_set(&seen, name, h);
            headers_get_all(&h->h, name, &v);
            headers_add(&h->view, name, v.n ? buf_str(&v) : S(""));
        }
        buf_free(&low);
        buf_free(&v);
    }
    map_free(&seen);
    sort_stable(h->view.p, h->view.n, sizeof(Header), by_name);
}

/**
 * Iterate Headers: give entry i of the sorted, combined view; false past the end.
 * @param w (Web*)
 * @param p (void*)
 * @param i (u32)
 * @param k (JSValue*)
 * @param v (JSValue*)
 * @return (bool)
 */
static bool headers_pair(Web* w, void* p, u32 i, JSValue* k, JSValue* v) {
    WebHeaders* h = p;
    sort_view(h);
    if (i >= h->view.n)
        return false;
    *k = web_byte_str(w, h->view.p[i].name);
    *v = web_byte_str(w, h->view.p[i].value);
    return true;
}

WEB_CLASS(Headers, .finalize = headers_done, .pair = headers_pair);

/**
 * Make an empty Headers object with the given guard.
 * @param w (Web*)
 * @param g (HeaderGuard)
 * @return (WebHeaders*)
 */
WebHeaders* web_headers_new(Web* w, HeaderGuard g) {
    WebHeaders* h = web_obj_new(w, WI_Headers, sizeof *h);
    h->guard      = (u8)g;
    return h;
}

/**
 * Tell whether a name may be set on no-cors requests; its value is checked separately.
 * @param n (Str)
 * @return (bool)
 */
static bool safelisted_name(Str n) {
    return str_ieq(n, S("accept")) || str_ieq(n, S("accept-language")) ||
           str_ieq(n, S("content-language")) || str_ieq(n, S("content-type"));
}

/**
 * "Normalize" a header value: strip HTTP white space at both ends, without a copy.
 * @param v (Str)
 * @return (Str)
 */
static Str value_norm(Str v) { return http_trim(v); }

/**
 * 1: go on, 0: ignore silently, -1: threw
 * @param w (WCall*)
 * @param h (WebHeaders*)
 * @param name (Str)
 * @param value (Str)
 * @return (int)
 */
static int may_change(WCall* w, WebHeaders* h, Str name, Str value) {
    if (!header_name_ok(name)) {
        web_type_error(w, "Invalid name");
        return -1;
    }
    if (!header_value_ok(value)) {
        web_type_error(w, "Invalid value");
        return -1;
    }
    if (h->guard == GUARD_IMMUTABLE) {
        web_type_error(w, "Headers are immutable");
        return -1;
    }
    if ((h->guard == GUARD_REQUEST || h->guard == GUARD_REQUEST_NO_CORS) &&
        header_forbidden(name, value))
        return 0;
    if (h->guard == GUARD_RESPONSE &&
        (str_ieq(name, S("set-cookie")) || str_ieq(name, S("set-cookie2"))))
        return 0;
    return 1;
}

/**
 * "Append" a header under the guard of h; false when it threw, true also when it was ignored.
 * @param w (WCall*)
 * @param h (WebHeaders*)
 * @param name (Str)
 * @param value (Str)
 * @return (bool)
 */
static bool append(WCall* w, WebHeaders* h, Str name, Str value) {
    value  = value_norm(value);
    int ok = may_change(w, h, name, value);
    if (ok <= 0)
        return ok == 0;
    if (h->guard == GUARD_REQUEST_NO_CORS) {
        Buf t = {0};
        headers_get_all(&h->h, name, &t);
        if (headers_get(&h->h, name).p)
            buf_puts(&t, S(", "));
        buf_puts(&t, value);
        bool safe =
            safelisted_name(name) && cors_header_safelisted(name, t.n ? buf_str(&t) : S(""));
        buf_free(&t);
        if (!safe)
            return true;
    }
    headers_add(&h->h, name, value);
    h->sorted = false;
    if (h->guard == GUARD_REQUEST_NO_CORS)
        headers_del(&h->h, S("range"));
    return true;
}

/**
 * "Fill" h from a HeadersInit, a sequence of pairs or a record; false when it threw.
 * @param w (WCall*)
 * @param h (WebHeaders*)
 * @param v (const WVal*)
 * @return (bool)
 */
bool web_headers_fill(WCall* w, WebHeaders* h, const WVal* v) {
    if (!v->has || v->kind == WT_UNDEF)
        return true;
    for (u32 i = 0; i < v->seq.n; i++) {
        const WVal *k = &v->seq.v[2 * i], *x = k + 1;
        if (v->kind == WT_SEQ) {
            if (v->seq.v[i].seq.n != 2) {
                web_type_error(w, "Invalid value");
                return false;
            }
            k = &v->seq.v[i].seq.v[0];
            x = &v->seq.v[i].seq.v[1];
        }
        if (!append(w, h, k->s, x->s))
            return false;
    }
    return true;
}

#define HDR ((WebHeaders*)w->self)

WEB_CTOR(Headers) {
    WebHeaders* h = web_obj_new_ctor(w, sizeof *h);
    if (!h)
        return JS_EXCEPTION;
    JSValue v = h->o.self;
    return web_headers_fill(w, h, &w->a[0]) ? v : JS_EXCEPTION;
}

WEB_OP(Headers, append) {
    return append(w, HDR, w->a[0].s, w->a[1].s) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_OP(Headers, delete) {
    int ok = may_change(w, HDR, w->a[0].s, S(""));
    if (ok <= 0)
        return ok ? JS_EXCEPTION : JS_UNDEFINED;
    if (HDR->guard == GUARD_REQUEST_NO_CORS && !safelisted_name(w->a[0].s) &&
        !str_ieq(w->a[0].s, S("range")))
        return JS_UNDEFINED;
    headers_del(&HDR->h, w->a[0].s);
    if (HDR->guard == GUARD_REQUEST_NO_CORS)
        headers_del(&HDR->h, S("range"));
    HDR->sorted = false;
    return JS_UNDEFINED;
}

WEB_OP(Headers, get) {
    if (!header_name_ok(w->a[0].s))
        return web_type_error(w, "Invalid name");
    if (!headers_get(&HDR->h, w->a[0].s).p)
        return JS_NULL;
    Buf b = {0};
    headers_get_all(&HDR->h, w->a[0].s, &b);
    JSValue v = web_byte_str(w->w, b.n ? buf_str(&b) : S(""));
    buf_free(&b);
    return v;
}

WEB_OP(Headers, has) {
    return header_name_ok(w->a[0].s) ? js_bool(headers_get(&HDR->h, w->a[0].s).p)
                                     : web_type_error(w, "Invalid name");
}

WEB_OP(Headers, set) {
    Str value = value_norm(w->a[1].s);
    int ok    = may_change(w, HDR, w->a[0].s, value);
    if (ok <= 0)
        return ok ? JS_EXCEPTION : JS_UNDEFINED;
    if (HDR->guard == GUARD_REQUEST_NO_CORS &&
        !(safelisted_name(w->a[0].s) && cors_header_safelisted(w->a[0].s, value)))
        return JS_UNDEFINED;
    headers_set(&HDR->h, w->a[0].s, value);
    if (HDR->guard == GUARD_REQUEST_NO_CORS)
        headers_del(&HDR->h, S("range"));
    HDR->sorted = false;
    return JS_UNDEFINED;
}

WEB_OP(Headers, getSetCookie) {
    JSValue a = js_array(w->w->cx, NULL, 0);
    for (size_t i = 0; i < HDR->h.n; i++)
        if (str_ieq(HDR->h.p[i].name, S("set-cookie")))
            js_array_push(w->w->cx, a, web_byte_str(w->w, HDR->h.p[i].value));
    return a;
}

/**
 * Append all headers of from to to, without guard checks.
 * @param to (Headers*)
 * @param from (const Headers*)
 * @return (void)
 */
static void copy_headers(Headers* to, const Headers* from) {
    for (size_t i = 0; i < from->n; i++)
        headers_add(to, from->p[i].name, from->p[i].value);
}

typedef struct Request {
    WebHasBody b;
    Str method, url, referrer, integrity;
    u8 mode, cred, cache, redirect, policy, priority;
    bool keepalive, gone;
    bool reload, history;
    Str dest;
    Str asker;
    JSValue signal;
} Request;

static const char *const modes[]            = {"navigate", "same-origin", "no-cors", "cors"},
                         *const creds[]     = {"omit", "same-origin", "include"},
                         *const caches[]    = {"default",  "no-store",    "reload",
                                               "no-cache", "force-cache", "only-if-cached"},
                         *const redirects[] = {"follow", "error", "manual"},
                         *const policies[]  = {"",
                                               "no-referrer",
                                               "no-referrer-when-downgrade",
                                               "same-origin",
                                               "origin",
                                               "strict-origin",
                                               "origin-when-cross-origin",
                                               "strict-origin-when-cross-origin",
                                               "unsafe-url"};

/**
 * Mark the body and the headers object of a request or response.
 * @param t (JSTracer*)
 * @param b (WebHasBody*)
 * @return (void)
 */
static void has_body_trace(JSTracer* t, WebHasBody* b) {
    js_trace(t, b->body);
    js_trace(t, b->headers);
}

/**
 * Tracer of Request: body, headers and signal.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void req_trace(JSTracer* t, void* p) {
    has_body_trace(t, p);
    js_trace(t, ((Request*)p)->signal);
}

/**
 * Finalizer of Request: free its strings.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void req_done(JSRuntime* rt, void* p) {
    Request* r = p;
    free((char*)r->method.p);
    free((char*)r->url.p);
    free((char*)r->referrer.p);
    free((char*)r->integrity.p);
    free((char*)r->dest.p);
    free((char*)r->asker.p);
}

WEB_CLASS(Request, .trace = req_trace, .finalize = req_done);
#define REQ ((Request*)w->self)

/**
 * Replace the owned string at `at` by a copy of v.
 * @param at (Str*)
 * @param v (Str)
 * @return (void)
 */
static void set(Str* at, Str v) {
    Str n = own(v);
    free((char*)at->p);
    *at = n;
}

/**
 * Make an AbortSignal that follows src; one that never aborts when src is 0.
 * @param w (Web*)
 * @param src (JSValue)
 * @return (JSValue)
 */
static JSValue signal_like(Web* w, JSValue src) { return web_signal_any(w, &src, src ? 1 : 0); }

/**
 * Parse in against the base URL of w; false when invalid.
 * @param w (Web*)
 * @param in (Str)
 * @param out (Url*)
 * @return (bool) the caller frees out on success
 */
bool web_url_parse(Web* w, Str in, Url* out) {
    Url base;
    bool has = url_parse(web_base_url(w), NULL, &base), ok = url_parse(in, has ? &base : NULL, out);
    if (has)
        url_free(&base);
    return ok;
}

/**
 * Set up a new request from a URL string; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param url (Str)
 * @return (bool)
 */
static bool request_from_url(WCall* w, Request* r, Str url) {
    Url u;
    if (!web_url_parse(w->w, url, &u)) {
        web_type_error(w, "Failed to parse URL from " STR_FMT, STR_ARG(url));
        return false;
    }
    bool secret = u.username.n || u.password.n;
    if (!secret)
        r->url = own(u.href);
    r->gone = str_starts(u.href, S("blob:")) && !web_blob_url_live(u.href);
    url_free(&u);
    if (secret) {
        web_type_error(
            w, "Request cannot be constructed from a URL that includes credentials: " STR_FMT,
            STR_ARG(url));
        return false;
    }
    r->method    = own(S("GET"));
    r->mode      = WE_RequestMode_cors;
    r->cred      = CRED_SAME_ORIGIN;
    r->referrer  = own(S("about:client"));
    r->integrity = own(S(""));
    return true;
}

/**
 * Copy everything but signal, headers and body from another request.
 * @param r (Request*)
 * @param from (const Request*)
 * @param changed (bool) init has members, which resets the referrer
 * @return (void)
 */
static void request_copy(Request* r, const Request* from, bool changed) {
    r->method    = own(from->method);
    r->url       = own(from->url);
    r->referrer  = own(from->referrer);
    r->integrity = own(from->integrity);
    r->mode      = from->mode;
    r->cred      = from->cred;
    r->cache     = from->cache;
    r->redirect  = from->redirect;
    r->policy    = from->policy;
    r->keepalive = from->keepalive;
    r->priority  = from->priority;
    r->gone      = from->gone;
    if (!changed) {
        if (r->mode == WE_RequestMode_navigate) {
            r->dest  = from->dest.p ? own(from->dest) : (Str){0};
            r->asker = from->asker.p ? own(from->asker) : (Str){0};
        }
        return;
    }
    if (r->mode == WE_RequestMode_navigate)
        r->mode = WE_RequestMode_same_origin;
    set(&r->referrer, S("about:client"));
    r->policy = 0;
}

/**
 * Set the referrer from init: "" for none, "about:client" for other origins; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param s (Str)
 * @return (bool)
 */
static bool init_referrer(WCall* w, Request* r, Str s) {
    if (!s.n) {
        set(&r->referrer, s);
        return true;
    }
    Url u;
    if (!web_url_parse(w->w, s, &u)) {
        web_type_error(w, "Referrer '" STR_FMT "' is not a valid URL.", STR_ARG(s));
        return false;
    }
    Buf mine = {0}, its = {0};
    web_origin(w->w, &mine);
    url_origin(&u, &its);
    bool client = (str_eq(u.scheme, S("about")) && str_eq(u.path, S("client"))) ||
                  !str_eq(buf_str(&mine), buf_str(&its));
    set(&r->referrer, client ? S("about:client") : u.href);
    buf_free(&mine);
    buf_free(&its);
    url_free(&u);
    return true;
}

/**
 * Set the method from init, normalized; false when it threw for a forbidden or invalid one.
 * @param w (WCall*)
 * @param r (Request*)
 * @param m (Str)
 * @return (bool)
 */
static bool init_method(WCall* w, Request* r, Str m) {
    if (!header_name_ok(m)) {
        web_type_error(w, "'" STR_FMT "' is not a valid HTTP method.", STR_ARG(m));
        return false;
    }
    if (method_forbidden(m)) {
        web_type_error(w, "'" STR_FMT "' HTTP method is unsupported.", STR_ARG(m));
        return false;
    }
    set(&r->method, method_normalize(m));
    return true;
}

/**
 * Apply the members of init other than signal, headers and body; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param o (const WVal*) the RequestInit
 * @return (bool)
 */
static bool init_members(WCall* w, Request* r, const WVal* o) {
    if (o[WD_RequestInit_window].has && !js_is_null(o[WD_RequestInit_window].v)) {
        web_type_error(w, "'window' can only be set to null.");
        return false;
    }
    if (o[WD_RequestInit_referrer].has && !init_referrer(w, r, o[WD_RequestInit_referrer].s))
        return false;
    if (o[WD_RequestInit_referrerPolicy].has)
        r->policy = (u8)o[WD_RequestInit_referrerPolicy].e;
    if (o[WD_RequestInit_mode].has)
        r->mode = (u8)o[WD_RequestInit_mode].e;
    if (o[WD_RequestInit_mode].has && r->mode == WE_RequestMode_navigate) {
        web_type_error(w, "Cannot construct a Request with a RequestInit whose mode member is set "
                          "as 'navigate'.");
        return false;
    }
    if (o[WD_RequestInit_credentials].has)
        r->cred = (u8)o[WD_RequestInit_credentials].e;
    if (o[WD_RequestInit_cache].has)
        r->cache = (u8)o[WD_RequestInit_cache].e;
    if (r->cache == CACHE_ONLY && r->mode != WE_RequestMode_same_origin) {
        web_type_error(w, "'only-if-cached' can be set only with 'same-origin' mode");
        return false;
    }
    if (o[WD_RequestInit_redirect].has)
        r->redirect = (u8)o[WD_RequestInit_redirect].e;
    if (o[WD_RequestInit_integrity].has)
        set(&r->integrity, o[WD_RequestInit_integrity].s);
    if (o[WD_RequestInit_keepalive].has)
        r->keepalive = o[WD_RequestInit_keepalive].b;
    if (o[WD_RequestInit_priority].has)
        r->priority = (u8)o[WD_RequestInit_priority].e;
    return !o[WD_RequestInit_method].has || init_method(w, r, o[WD_RequestInit_method].s);
}

/**
 * Make the headers of a request from init, else from the source request; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param init (const WVal*) the headers member
 * @param from (const Request*) may be NULL
 * @param changed (bool) init has members, so that no-cors rules apply to copied headers
 * @return (bool)
 */
static bool init_headers(WCall* w, Request* r, const WVal* init, const Request* from,
                         bool changed) {
    bool no_cors  = r->mode == WE_RequestMode_no_cors;
    WebHeaders* h = web_headers_new(w->w, no_cors ? GUARD_REQUEST_NO_CORS : GUARD_REQUEST);
    r->b.headers  = h->o.self;
    if (init->has)
        return web_headers_fill(w, h, init);
    if (!from)
        return true;
    const Headers* fh = &((WebHeaders*)OP(from->b.headers))->h;
    if (!changed || !no_cors) {
        copy_headers(&h->h, fh);
        return true;
    }
    for (size_t i = 0; i < fh->n; i++)
        if (!append(w, h, fh->p[i].name, fh->p[i].value))
            return false;
    return true;
}

/**
 * Set the body of a request, and its Content-Type unless given, from init; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param o (const WVal*) the RequestInit
 * @return (bool)
 */
static bool init_body(WCall* w, Request* r, const WVal* o) {
    const WVal* body = &o[WD_RequestInit_body];
    if (r->keepalive && body->kind == WT_IFACE && web_unwrap(body->v, WI_ReadableStream)) {
        web_type_error(w, "keepalive requests cannot have a stream as body");
        return false;
    }
    Buf type  = {0};
    JSValue b = web_body_extract(w, body, &type);
    if (js_is_exception(b)) {
        buf_free(&type);
        return false;
    }
    r->b.body  = b;
    Headers* h = &((WebHeaders*)OP(r->b.headers))->h;
    if (type.n && !headers_get(h, S("content-type")).p)
        headers_add(h, S("Content-Type"), buf_str(&type));
    buf_free(&type);
    if (((WebBody*)OP(b))->from_stream && !o[WD_RequestInit_duplex].has) {
        web_type_error(w,
                       "The `duplex` member must be specified for a request with a streaming body");
        return false;
    }
    return true;
}

/**
 * Move the body of another request over, which leaves that one used; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param from (Request*)
 * @return (bool)
 */
static bool take_body(WCall* w, Request* r, Request* from) {
    if (web_body_unusable(OP(from->b.body))) {
        web_type_error(
            w, "Cannot construct a Request with a Request object that has already been used.");
        return false;
    }
    JSValue keep = from->b.body, moved = web_body_clone(w->w, &keep);
    if (js_is_exception(moved))
        return false;
    r->b.body    = moved;
    WebBody* old = web_body_new(w->w);
    old->used = old->complete = true;
    from->b.body              = old->s.self;
    return true;
}

/**
 * Do what the Request constructor does, for a fresh r; false when it threw.
 * @param w (WCall*)
 * @param r (Request*)
 * @param input (const WVal*) a URL or a Request
 * @param init (const WVal*) a RequestInit
 * @return (bool)
 */
static bool req_init(WCall* w, Request* r, const WVal* input, const WVal* init) {
    const WVal* o      = init->dict;
    Request* from      = input->kind == WT_IFACE ? input->p : NULL;
    JSValue src_signal = from ? from->signal : 0;
    bool any           = false;
    for (int i = 0; i <= WD_RequestInit_window; i++)
        any |= o[i].has;
    if (from)
        request_copy(r, from, any);
    else if (!request_from_url(w, r, input->s))
        return false;
    if (!init_members(w, r, o))
        return false;
    if (o[WD_RequestInit_signal].has)
        src_signal = o[WD_RequestInit_signal].p ? o[WD_RequestInit_signal].v : 0;
    r->signal    = signal_like(w->w, src_signal);
    bool no_cors = r->mode == WE_RequestMode_no_cors;
    if (no_cors && !method_safelisted(r->method)) {
        web_type_error(w, "'" STR_FMT "' is unsupported in no-cors mode.", STR_ARG(r->method));
        return false;
    }
    if (!init_headers(w, r, &o[WD_RequestInit_headers], from, any))
        return false;
    const WVal* body = &o[WD_RequestInit_body];
    bool has         = body->has && body->kind != WT_UNDEF;
    if ((has || (from && from->b.body)) &&
        (str_eq(r->method, S("GET")) || str_eq(r->method, S("HEAD")))) {
        web_type_error(w, "Request with GET/HEAD method cannot have body.");
        return false;
    }
    if (has ? !init_body(w, r, o) : from && from->b.body && !take_body(w, r, from))
        return false;
    if (r->b.body && ((WebBody*)OP(r->b.body))->from_stream && no_cors) {
        web_type_error(
            w,
            "If request is made from ReadableStream, mode should be \"same-origin\" or \"cors\"");
        return false;
    }
    return true;
}

WEB_CTOR(Request) {
    Request* r = web_obj_new_ctor(w, sizeof *r);
    if (!r)
        return JS_EXCEPTION;
    JSValue v = r->b.o.self;
    return req_init(w, r, &w->a[0], &w->a[1]) ? v : JS_EXCEPTION;
}

WEB_GET(Request, method) { return web_byte_str(w->w, REQ->method); }

WEB_GET(Request, url) { return web_str(w->w, REQ->url); }

WEB_GET(Request, headers) { return REQ->b.headers; }

WEB_GET(Request, destination) { return web_str(w->w, REQ->dest.p ? REQ->dest : S("")); }

WEB_GET(Request, referrer) { return web_str(w->w, REQ->referrer); }

WEB_GET(Request, referrerPolicy) { return web_str(w->w, str_c(policies[REQ->policy])); }

WEB_GET(Request, mode) { return web_str(w->w, str_c(modes[REQ->mode])); }

WEB_GET(Request, credentials) { return web_str(w->w, str_c(creds[REQ->cred])); }

WEB_GET(Request, cache) { return web_str(w->w, str_c(caches[REQ->cache])); }

WEB_GET(Request, redirect) { return web_str(w->w, str_c(redirects[REQ->redirect])); }

WEB_GET(Request, integrity) { return web_str(w->w, REQ->integrity); }

WEB_GET(Request, keepalive) { return js_bool(REQ->keepalive); }

WEB_GET(Request, isReloadNavigation) { return js_bool(REQ->reload); }

WEB_GET(Request, isHistoryNavigation) { return js_bool(REQ->history); }

WEB_GET(Request, signal) { return REQ->signal; }

WEB_GET(Request, duplex) { return web_str(w->w, S("half")); }

WEB_OP(Request, clone) {
    Request* r = REQ;
    if (r->b.body && web_body_unusable(OP(r->b.body)))
        return web_type_error(w, "Request body is already used");
    JSValue body = r->b.body ? web_body_clone(w->w, &r->b.body) : 0;
    if (js_is_exception(body))
        return body;
    Request* n    = web_obj_new(w->w, WI_Request, sizeof *n);
    JSValue nv    = n->b.o.self;
    n->b.body     = body;
    n->method     = own(r->method);
    n->url        = own(r->url);
    n->referrer   = own(r->referrer);
    n->integrity  = own(r->integrity);
    n->mode       = r->mode;
    n->cred       = r->cred;
    n->cache      = r->cache;
    n->redirect   = r->redirect;
    n->policy     = r->policy;
    n->keepalive  = r->keepalive;
    n->priority   = r->priority;
    n->gone       = r->gone;
    n->reload     = r->reload;
    n->history    = r->history;
    n->dest       = r->dest.p ? own(r->dest) : (Str){0};
    n->asker      = r->asker.p ? own(r->asker) : (Str){0};
    WebHeaders* h = web_headers_new(w->w, ((WebHeaders*)OP(r->b.headers))->guard);
    n->b.headers  = h->o.self;
    copy_headers(&h->h, &((WebHeaders*)OP(r->b.headers))->h);
    n->signal = signal_like(w->w, r->signal);
    return nv;
}

typedef struct Response {
    WebHasBody b;
    int status;
    Str text, url;
    u8 type;
    bool redirected;
    JSValue inside;
} Response;

static const char* const resp_types[] = {"basic", "cors",   "default",
                                         "error", "opaque", "opaqueredirect"};

/**
 * Tracer of Response: body and headers.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void resp_trace(JSTracer* t, void* p) {
    has_body_trace(t, p);
    js_trace(t, ((Response*)p)->inside);
}

/**
 * Finalizer of Response: free its strings.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void resp_done(JSRuntime* rt, void* p) {
    Response* r = p;
    free((char*)r->text.p);
    free((char*)r->url.p);
}

WEB_CLASS(Response, .trace = resp_trace, .finalize = resp_done);
#define RESP ((Response*)w->self)

/**
 * Tell whether s is a "null body status", which forbids a response body.
 * @param s (int)
 * @return (bool)
 */
static bool null_status(int s) { return s == 101 || s == 103 || s == 204 || s == 205 || s == 304; }

/**
 * Make a Response without body or headers, with a status, a type and a header guard.
 * @param w (Web*)
 * @param status (int)
 * @param type (u8)
 * @param g (HeaderGuard)
 * @return (JSValue)
 */
static JSValue resp_new(Web* w, int status, u8 type, HeaderGuard g) {
    Response* r  = web_obj_new(w, WI_Response, sizeof *r);
    JSValue v    = r->b.o.self;
    r->status    = status;
    r->type      = type;
    r->b.headers = web_headers_new(w, g)->o.self;
    return v;
}

/**
 * Return the header list of a response.
 * @param r (Response*)
 * @return (Headers*)
 */
static Headers* resp_headers(Response* r) { return &((WebHeaders*)OP(r->b.headers))->h; }

/**
 * Check a response for WebAssembly.compileStreaming; returns what is wrong with it, or NULL.
 * @param v (JSValue)
 * @param o (WebHasBody**) set to the response
 * @return (const char*)
 */
const char* web_response_wasm(JSValue v, WebHasBody** o) {
    Response* r = web_unwrap(v, WI_Response);
    if (!r)
        return "An argument must be provided, which must be a Response or Promise<Response> object";
    if (r->status < 200 || r->status > 299)
        return "HTTP status code is not ok";
    if (!str_ieq(str_trim(headers_get(resp_headers(r), S("content-type"))), S("application/wasm")))
        return "Incorrect response MIME type. Expected 'application/wasm'.";
    *o = &r->b;
    return NULL;
}

/**
 * "Initialize a response" from ResponseInit, body (0: none) and its type; false when it threw.
 * @param w (WCall*)
 * @param r (Response*)
 * @param init (const WVal*)
 * @param body (JSValue)
 * @param type (Str)
 * @return (bool)
 */
static bool resp_init(WCall* w, Response* r, const WVal* init, JSValue body, Str type) {
    const WVal* o = init->dict;
    u32 status    = o[WD_ResponseInit_status].u;
    Str text      = o[WD_ResponseInit_statusText].s;
    if (status < 200 || status > 599) {
        web_range_error(w, "The status provided (%u) is outside the range [200, 599].", status);
        return false;
    }
    for (size_t i = 0; i < text.n; i++)
        if (((u8)text.p[i] < 32 && text.p[i] != '\t') || text.p[i] == 127) {
            web_type_error(w, "Invalid statusText");
            return false;
        }
    r->status = (int)status;
    set(&r->text, text);
    WebHeaders* h = OP(r->b.headers);
    if (!web_headers_fill(w, h, &o[WD_ResponseInit_headers]))
        return false;
    if (!body)
        return true;
    if (null_status((int)status)) {
        web_type_error(w, "Response with null body status cannot have body");
        return false;
    }
    r->b.body = body;
    if (type.n && !headers_get(&h->h, S("content-type")).p) {
        headers_add(&h->h, S("Content-Type"), type);
        h->sorted = false;
    }
    return true;
}

WEB_CTOR(Response) {
    Response* r = web_obj_new_ctor(w, sizeof *r);
    if (!r)
        return JS_EXCEPTION;
    JSValue v = r->b.o.self, body = 0;
    r->type      = WE_ResponseType_default;
    r->b.headers = web_headers_new(w->w, GUARD_RESPONSE)->o.self;
    Buf type     = {0};
    if (w->a[0].has && w->a[0].kind != WT_UNDEF)
        body = web_body_extract(w, &w->a[0], &type);
    bool ok = !js_is_exception(body) && resp_init(w, r, &w->a[1], body, buf_str(&type));
    buf_free(&type);
    HOLD(body);
    return ok ? v : JS_EXCEPTION;
}

WEB_OP(Response, error) { return resp_new(w->w, 0, WE_ResponseType_error, GUARD_IMMUTABLE); }

WEB_OP(Response, redirect) {
    Url u;
    u32 s = w->a[1].u;
    if (!web_url_parse(w->w, w->a[0].s, &u))
        return web_type_error(w, "Failed to parse URL from " STR_FMT, STR_ARG(w->a[0].s));
    if (s != 301 && s != 302 && s != 303 && s != 307 && s != 308) {
        url_free(&u);
        return web_range_error(w, "Invalid status code");
    }
    JSValue v = resp_new(w->w, (int)s, WE_ResponseType_default, GUARD_IMMUTABLE);
    headers_add(resp_headers(OP(v)), S("Location"), u.href);
    url_free(&u);
    return v;
}

WEB_OP(Response, json) {
    JSValue j = js_json_stringify(w->cx, w->a[0].v);
    if (js_is_exception(j))
        return j;
    if (!js_is_string(j))
        return web_type_error(w, "The data is not JSON serializable");
    WebBody* b = web_body_new(w->w);
    JSValue bv = b->s.self, v = resp_new(w->w, 200, WE_ResponseType_default, GUARD_RESPONSE);
    b->complete = true;
    buf_puts(&b->buf, web_arena_str(w, j, true));
    return resp_init(w, OP(v), &w->a[1], bv, S("application/json")) ? v : JS_EXCEPTION;
}

WEB_GET(Response, type) { return web_str(w->w, str_c(resp_types[RESP->type])); }

WEB_GET(Response, url) { return web_str(w->w, RESP->url.p ? RESP->url : S("")); }

WEB_GET(Response, redirected) { return js_bool(RESP->redirected); }

WEB_GET(Response, status) { return js_int(RESP->status); }

WEB_GET(Response, ok) { return js_bool(RESP->status >= 200 && RESP->status <= 299); }

WEB_GET(Response, statusText) { return web_byte_str(w->w, RESP->text.p ? RESP->text : S("")); }

WEB_GET(Response, headers) { return RESP->b.headers; }

/**
 * Copy a response, both of which can be read afterwards.
 * @param w (Web*)
 * @param r (Response*)
 * @return (JSValue) JS_EXCEPTION = threw
 */
static JSValue resp_clone(Web* w, Response* r) {
    JSValue body = r->b.body ? web_body_clone(w, &r->b.body) : 0;
    JSValue in   = r->inside && !js_is_exception(body) ? resp_clone(w, OP(r->inside)) : 0;
    if (js_is_exception(body) || js_is_exception(in))
        return JS_EXCEPTION;
    JSValue v   = resp_new(w, r->status, r->type, ((WebHeaders*)OP(r->b.headers))->guard);
    Response* n = OP(v);
    n->b.body   = body;
    n->inside   = in;
    if (r->text.p)
        n->text = own(r->text);
    if (r->url.p)
        n->url = own(r->url);
    n->redirected = r->redirected;
    copy_headers(resp_headers(n), resp_headers(r));
    return v;
}

WEB_OP(Response, clone) {
    if (RESP->b.body && web_body_unusable(OP(RESP->b.body)))
        return web_type_error(w, "Response body is already used");
    return resp_clone(w->w, RESP);
}

/**
 * Return the response that an opaque one hides, for others than script, or else v itself.
 * @param v (JSValue) Response
 * @return (JSValue) Response
 */
JSValue web_response_inside(JSValue v) {
    const Response* r = OP(v);
    return r->inside ? r->inside : v;
}

/**
 * Hide a response in an opaque one.
 * @param w (Web*)
 * @param inside (JSValue) Response
 * @param type (u8) opaque or opaqueredirect
 * @return (JSValue) Response
 */
static JSValue resp_hide(Web* w, JSValue inside, u8 type) {
    JSValue v   = resp_new(w, 0, type, GUARD_IMMUTABLE);
    Response* r = OP(v);
    r->inside   = inside;
    if (type == WE_ResponseType_opaqueredirect) {
        const Response* in = OP(inside);
        r->url             = own(in->url.p ? in->url : S(""));
    }
    return v;
}

typedef struct FetchOp {
    WebState s;
    WebOp op;
    NetRequest* r;
    JSValue promise, req, resp, body, signal;
    u32 sig;
    bool over, null_body;
    size_t kept;
} FetchOp;

/**
 * Tracer of FetchOp: promise, request, response, body and signal.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void op_trace(JSTracer* t, void* p) {
    FetchOp* f = p;
    js_trace(t, f->promise);
    js_trace(t, f->req);
    js_trace(t, f->resp);
    js_trace(t, f->body);
    js_trace(t, f->signal);
}

/**
 * Return the FetchOp that contains this list entry.
 * @param op (WebOp*)
 * @return (FetchOp*)
 */
static FetchOp* op_of(WebOp* op) { return (FetchOp*)((char*)op - offsetof(FetchOp, op)); }

/**
 * Mark the fetch as over, leave signal, body and list; f may be collected from here on.
 * @param f (FetchOp*)
 * @return (void)
 */
static void op_end(FetchOp* f) {
    f->over = true;
    if (f->signal && f->sig)
        web_signal_remove(OP(f->signal), f->sig);
    f->sig = 0;
    if (f->body) {
        WebBody* b = OP(f->body);
        b->cancel = b->eaten = NULL;
    }
    web_op_remove(&f->op);
}

/**
 * Drop a fetch whose window goes away: the network request is left, no script runs.
 * @param op (WebOp*)
 * @return (void)
 */
static void op_kill(WebOp* op) {
    FetchOp* f = op_of(op);
    f->over    = true;
    if (f->r)
        web_fetch_leave(op->w, f->r);
    f->r = NULL;
}

/**
 * Fails what is left of the fetch: the promise, or the body when there is a response already.
 * @param w (Web*)
 * @param f (FetchOp*)
 * @param e (JSValue)
 * @return (void)
 */
static void op_fail(Web* w, FetchOp* f, JSValue e) {
    if (f->resp) {
        if (f->body)
            web_body_finish(w, OP(f->body), e);
    } else
        js_reject(w->cx, f->promise, e);
}

/**
 * Abort steps of the signal: cancel the request, then fail the upload, promise and body with it.
 * @param w (Web*)
 * @param ud (void*)
 * @param fv (JSValue)
 * @return (void)
 */
static void op_abort(Web* w, void* ud, JSValue fv) {
    FetchOp* f = OP(fv);
    if (f->over)
        return;
    JSValue reason = web_signal_reason(OP(f->signal));
    f->sig         = 0;
    NetRequest* r  = f->r;
    f->r           = NULL;
    op_end(f);
    if (r)
        web_fetch_cancel(w, r);
    Request* q  = OP(f->req);
    WebBody* up = q->b.body ? OP(q->b.body) : NULL;
    if (up && up->from_stream && up->stream && !f->resp) {
        JSValue unused;
        if (!web_stream_locked(up->stream))
            web_handled(w, web_readable_cancel(w, up->stream, reason));
        else if (!web_readable_errored(up->stream, &unused))
            web_readable_error(w, up->stream, reason);
    }
    op_fail(w, f, reason);
}

/**
 * Cancel the request because script cancelled the response body; ud is the FetchOp.
 * @param w (Web*)
 * @param ud (void*)
 * @return (void)
 */
static void op_cancel(Web* w, void* ud) {
    FetchOp* f    = ud;
    NetRequest* r = f->r;
    JSValue hold  = f->s.self;
    f->r          = NULL;
    if (f->over)
        return;
    op_end(f);
    if (r)
        web_fetch_cancel(w, r);
    HOLD(hold);
}

/**
 * Tells the network how much of the body lies here unread, so that it does not fetch gigabytes
 * nobody asks for.
 * @param w (Web*)
 * @param ud (void*)
 * @return (void)
 */
static void op_eaten(Web* w, void* ud) {
    FetchOp* f = ud;
    if (f->over || !f->r || !f->body)
        return;
    WebBody* b = OP(f->body);
    size_t now = b->wait ? 0 : b->buf.n - b->given;
    web_fetch_unread(w, f->r, (ptrdiff_t)now - (ptrdiff_t)f->kept);
    f->kept = now;
}

/**
 * Make the Response from the network's headers and resolve the promise of fetch() with it.
 * @param ud (void*)
 * @param n (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* n) {
    FetchOp* f = ud;
    Web* w     = f->op.w;
    if (f->over || f->resp)
        return;
    static const u8 types[] = {WE_ResponseType_basic,  WE_ResponseType_cors,
                               WE_ResponseType_opaque, WE_ResponseType_opaqueredirect,
                               WE_ResponseType_error,  WE_ResponseType_default};
    web_enter(w);
    bool hides    = n->type == RESP_OPAQUE || n->type == RESP_OPAQUE_REDIRECT;
    const Url* at = hides ? &n->raw_url : &n->url;
    JSValue v     = resp_new(w, hides ? n->raw_status : n->status,
                             hides ? WE_ResponseType_default : types[n->type], GUARD_IMMUTABLE);
    Response* r   = OP(v);
    f->resp       = v;
    r->text       = own(n->status_text);
    Str u         = at->href.p ? at->href : S("");
    if (at->has_fragment)
        u.n -= at->fragment.n + 1;
    r->url        = own(u);
    r->redirected = n->redirected;
    if (hides)
        f->resp = resp_hide(w, v, types[n->type]);
    copy_headers(resp_headers(r), hides ? &n->raw_headers : &n->headers);
    Request* q = OP(f->req);
    f->null_body =
        null_status(r->status) || n->type == RESP_OPAQUE_REDIRECT || str_eq(q->method, S("HEAD"));
    if (!f->null_body) {
        WebBody* b = web_body_new(w);
        f->body = r->b.body = b->s.self;
        b->cancel           = op_cancel;
        b->eaten            = op_eaten;
        b->ud               = f;
    }
    js_resolve(w->cx, f->promise, f->resp);
    web_leave(w);
}

/**
 * Append a chunk from the network to the response body.
 * @param ud (void*)
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(void* ud, Str chunk) {
    FetchOp* f = ud;
    Web* w     = f->op.w;
    if (f->over || !f->body)
        return;
    web_enter(w);
    web_body_push(w, OP(f->body), chunk);
    op_eaten(w, f);
    web_leave(w);
}

/**
 * Finish the body, or fail the fetch with a TypeError when err is set.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    FetchOp* f = ud;
    Web* w     = f->op.w;
    if (f->over)
        return;
    JSValue hold = f->s.self;
    f->r         = NULL;
    web_enter(w);
    op_end(f);
    if (err)
        op_fail(w, f, web_type_exception(w, f->resp ? "network error" : "Failed to fetch"));
    else if (f->body)
        web_body_finish(w, OP(f->body), 0);
    web_leave(w);
    HOLD(hold);
}

/**
 * Task that fails a fetch the network did not take, so that fetch() itself never rejects early.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void failed_task(Web* w, JSValue fv, void* ud) { on_done(OP(fv), "blocked: no network"); }

/**
 * Put a request's referrer into f: "" means none, "about:client" keeps the default.
 * @param w (Web*)
 * @param referrer (Str)
 * @param f (NetFetch*)
 * @return (void)
 */
void web_net_referrer(Web* w, Str referrer, NetFetch* f) {
    if (!referrer.n)
        f->referrer_policy = S("no-referrer");
    else if (!str_eq(referrer, S("about:client")))
        f->referrer = referrer;
}

/**
 * Send the request of f with body; when it cannot start, a task rejects the promise.
 * @param w (Web*)
 * @param f (FetchOp*)
 * @param body (Str)
 * @return (void)
 */
static void launch(Web* w, FetchOp* f, Str body) {
    Request* q                  = OP(f->req);
    static const u8 net_modes[] = {MODE_SAME_ORIGIN, MODE_SAME_ORIGIN, MODE_NO_CORS, MODE_CORS};
    NetFetch n                  = {.method          = q->method,
                                   .url             = q->gone ? S("blob:revoked") : q->url,
                                   .headers         = &((WebHeaders*)OP(q->b.headers))->h,
                                   .body            = body,
                                   .referrer_policy = str_c(policies[q->policy]),
                                   .integrity       = q->integrity,
                                   .mode            = net_modes[q->mode],
                                   .cred            = q->cred,
                                   .redirect        = q->redirect,
                                   .cache           = q->cache,
                                   .priority        = -1,
                                   .keepalive       = q->keepalive,
                                   .opaque_body     = true};
    if (q->mode == WE_RequestMode_navigate) {
        n.mode   = MODE_NAVIGATE;
        n.dest   = q->dest;
        n.origin = q->asker;
    }
    web_net_referrer(w, q->referrer, &n);
    NetCallbacks cb = {.ud = f, .headers = on_headers, .data = on_data, .done = on_done};
    f->r            = web_fetch_start(w, &n, &cb);
    if (!f->r)
        web_post_task(w, failed_task, f->s.self, NULL, 0);
}

/**
 * Make the promise of a response that somebody else has asked the network for.
 * @param w (Web*)
 * @param request (JSValue) Request
 * @param begin (NetRequest* (*)(void* ud, Web* w, const NetCallbacks* cb)) may call back at once,
 * and returns NULL when the request is over by then
 * @param ud (void*)
 * @return (JSValue)
 */
JSValue web_request_start(Web* w, JSValue request,
                          NetRequest* (*begin)(void* ud, Web* w, const NetCallbacks* cb),
                          void* ud) {
    FetchOp* f = web_state_new(w, sizeof *f, op_trace, NULL);
    JSValue fv = f->s.self, p = js_promise_new(w->cx);
    f->promise = p;
    f->req     = request;
    web_op_add(w, &f->op, fv, op_kill);
    NetCallbacks cb = {.ud = f, .headers = on_headers, .data = on_data, .done = on_done};
    NetRequest* r   = begin(ud, w, &cb);
    if (!f->over)
        f->r = r;
    HOLD(fv);
    return p;
}

/**
 * Launch the fetch once its upload stream was read to the end.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param bytes (Str)
 * @return (void)
 */
static void upload_ready(Web* w, JSValue fv, Str bytes) {
    FetchOp* f = OP(fv);
    if (!f->over)
        launch(w, f, bytes.n ? bytes : S(""));
}

/**
 * Reject the fetch with a TypeError because its upload stream failed.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void upload_failed(Web* w, JSValue fv, JSValue e) {
    FetchOp* f = OP(fv);
    if (f->over)
        return;
    op_end(f);
    op_fail(w, f, web_type_exception(w, "Failed to fetch"));
}

/**
 * Run fetch() on a Request object and return the promise; an aborted signal rejects at once.
 * @param w (Web*)
 * @param rv (JSValue)
 * @return (JSValue)
 */
static JSValue start(Web* w, JSValue rv) {
    Request* q     = OP(rv);
    JSValue p      = js_promise_new(w->cx);
    WebSignal* sig = q->signal ? OP(q->signal) : NULL;
    if (sig && web_signal_aborted(sig)) {
        WebBody* up = q->b.body ? OP(q->b.body) : NULL;
        if (up && up->from_stream && up->stream && !web_stream_locked(up->stream))
            web_handled(w, web_readable_cancel(w, up->stream, web_signal_reason(sig)));
        js_reject(w->cx, p, web_signal_reason(sig));
        return p;
    }
    FetchOp* f = web_state_new(w, sizeof *f, op_trace, NULL);
    JSValue fv = f->s.self;
    f->promise = p;
    f->req     = rv;
    web_op_add(w, &f->op, fv, op_kill);
    if (sig) {
        f->signal = q->signal;
        f->sig    = web_signal_add(sig, op_abort, NULL, fv);
    }
    WebBody* b = q->b.body ? OP(q->b.body) : NULL;
    if (b && b->stream)
        web_read_all(w, b->stream, upload_ready, upload_failed, fv);
    else {
        Str body = b ? buf_str(&b->buf) : S("");
        if (b)
            b->used = true;
        launch(w, f, body);
    }
    return p;
}

WEB_OP(WindowOrWorkerGlobalScope, fetch) {
    Request* r = web_obj_new(w->w, WI_Request, sizeof *r);
    JSValue rv = r->b.o.self;
    if (!req_init(w, r, &w->a[0], &w->a[1]))
        return JS_EXCEPTION;
    return start(w->w, rv);
}

/**
 * Turn a RequestInfo into a Request: an object is returned as it is.
 * @param w (WCall*)
 * @param input (const WVal*)
 * @return (JSValue)
 */
JSValue web_request_from(WCall* w, const WVal* input) {
    if (input->kind == WT_IFACE)
        return input->v;
    static const WVal none[WD_RequestInit_window + 1];
    const WVal init = {.dict = none, .kind = WT_DICT};
    Request* r      = web_obj_new(w->w, WI_Request, sizeof *r);
    JSValue v       = r->b.o.self;
    return req_init(w, r, input, &init) ? v : JS_EXCEPTION;
}

/**
 * Make a CORS Request from stored parts, all copied; no checks.
 * @param w (Web*)
 * @param method (Str)
 * @param url (Str)
 * @param h (const Headers*)
 * @return (JSValue)
 */
JSValue web_request_make(Web* w, Str method, Str url, const Headers* h) {
    Request* r    = web_obj_new(w, WI_Request, sizeof *r);
    JSValue v     = r->b.o.self;
    r->method     = own(method);
    r->url        = own(url);
    r->referrer   = own(S("about:client"));
    r->integrity  = own(S(""));
    r->mode       = WE_RequestMode_cors;
    r->cred       = CRED_SAME_ORIGIN;
    WebHeaders* o = web_headers_new(w, GUARD_REQUEST);
    r->b.headers  = o->o.self;
    copy_headers(&o->h, h);
    r->signal = signal_like(w, 0);
    return v;
}

/**
 * Make the Request that a service worker sees of a page's request.
 * @param w (Web*)
 * @param f (const NetFetch*)
 * @param reload (bool)
 * @param history (bool)
 * @return (JSValue)
 */
JSValue web_request_of(Web* w, const NetFetch* f, bool reload, bool history) {
    static const u8 to_mode[] = {[MODE_NAVIGATE]    = WE_RequestMode_navigate,
                                 [MODE_NO_CORS]     = WE_RequestMode_no_cors,
                                 [MODE_CORS]        = WE_RequestMode_cors,
                                 [MODE_SAME_ORIGIN] = WE_RequestMode_same_origin};
    static const Headers none;
    JSValue v    = web_request_make(w, f->method.n ? f->method : S("GET"), f->url,
                                    f->headers ? f->headers : &none);
    Request* r   = OP(v);
    r->mode      = to_mode[f->mode];
    r->cred      = (u8)f->cred;
    r->cache     = (u8)f->cache;
    r->redirect  = f->redirect == REDIR_WEB ? REDIR_MANUAL : (u8)f->redirect;
    r->keepalive = f->keepalive;
    r->reload    = reload;
    r->history   = history;
    r->dest      = own(f->dest);
    r->asker     = own(f->origin);
    set(&r->referrer, str_eq(f->referrer_policy, S("no-referrer")) ? S("") : f->referrer);
    set(&r->integrity, f->integrity);
    Str policy = f->referrer_policy.n ? f->referrer_policy : S("strict-origin-when-cross-origin");
    for (size_t i = 0; i < ARRAY_LEN(policies); i++)
        if (str_eq(policy, str_c(policies[i])))
            r->policy = (u8)i;
    ((WebHeaders*)OP(r->b.headers))->guard = GUARD_IMMUTABLE;
    if (f->body.n) {
        WebBody* b  = web_body_new(w);
        r->b.body   = b->s.self;
        b->complete = true;
        buf_puts(&b->buf, f->body);
    }
    return v;
}

/**
 * Abort the signal of a Request: nobody waits for the answer any more.
 * @param request (JSValue)
 * @return (void)
 */
void web_request_abort(JSValue request) {
    const Request* r = OP(request);
    if (r->signal)
        web_signal_abort(OP(r->signal), JS_UNDEFINED);
}

/**
 * Give method, URL and headers of a Request, borrowed from it.
 * @param p (const void*)
 * @param method (Str*)
 * @param url (Str*)
 * @param h (const Headers**)
 * @return (void)
 */
void web_request_info(const void* p, Str* method, Str* url, const Headers** h) {
    const Request* r = p;
    *method          = r->method;
    *url             = r->url;
    *h               = &((WebHeaders*)OP(r->b.headers))->h;
}

/**
 * Fetch a Request object and return the promise of its response.
 * @param w (Web*)
 * @param request (JSValue)
 * @return (JSValue)
 */
JSValue web_request_fetch(Web* w, JSValue request) { return start(w, request); }

/**
 * Make an immutable Response from stored parts; the bytes of body are taken, NULL means none.
 * @param w (Web*)
 * @param i (const WebRespInfo*)
 * @param body (Buf*)
 * @return (JSValue)
 */
JSValue web_response_make(Web* w, const WebRespInfo* i, Buf* body) {
    if (i->type == WE_ResponseType_opaque || i->type == WE_ResponseType_opaqueredirect) {
        WebRespInfo in = *i;
        in.type        = WE_ResponseType_default;
        return resp_hide(w, web_response_make(w, &in, body), i->type);
    }
    JSValue v   = resp_new(w, i->status, i->type, GUARD_IMMUTABLE);
    Response* r = OP(v);
    set(&r->text, i->text);
    set(&r->url, i->url);
    r->redirected = i->redirected;
    copy_headers(resp_headers(r), i->h);
    if (!body)
        return v;
    WebBody* b  = web_body_new(w);
    r->b.body   = b->s.self;
    b->buf      = *body;
    b->complete = true;
    *body       = (Buf){0};
    return v;
}

/**
 * Give the parts of a Response, borrowed from it.
 * @param p (const void*)
 * @param i (WebRespInfo*)
 * @return (void)
 */
void web_response_info(const void* p, WebRespInfo* i) {
    const Response* r = p;
    *i                = (WebRespInfo){r->status,
                                      r->type,
                                      r->redirected,
                                      r->text.p ? r->text : S(""),
                                      r->url.p ? r->url : S(""),
                                      &((WebHeaders*)OP(r->b.headers))->h};
}

/**
 * Send what sendBeacon was given, and see whether it signs the user in.
 * @param me (Web*)
 * @param net (Net*)
 * @param f (const NetFetch*)
 * @return (void)
 */
static void send_beacon(Web* me, Net* net, const NetFetch* f) {
    if (me->page)
        page_login_sends(me->page, f->url, f->body);
    net_fetch(net, f, &(NetCallbacks){0});
}

WEB_OP(Navigator, sendBeacon) {
    Web* me = w->w;
    Url u;
    if (!web_url_parse(me, w->a[0].s, &u))
        return web_type_error(w, "The URL argument is ill-formed or unsupported.");
    if (!str_eq(u.scheme, S("http")) && !str_eq(u.scheme, S("https"))) {
        url_free(&u);
        return web_type_error(w, "Beacons are only supported over HTTP(S).");
    }
    Buf type = {0}, origin = {0};
    JSValue bv = 0, r = JS_TRUE;
    if (w->a[1].has && w->a[1].kind != WT_UNDEF) {
        if (w->a[1].kind == WT_IFACE && web_unwrap(w->a[1].v, WI_ReadableStream))
            r = web_type_error(w, "sendBeacon cannot have a ReadableStream body.");
        else
            bv = web_body_extract(w, &w->a[1], &type);
    }
    if (js_is_exception(bv))
        r = bv;
    Str body = bv && !js_is_exception(bv) ? buf_str(&((WebBody*)OP(bv))->buf) : S("");
    if (r == JS_TRUE && body.n > 65536)
        r = JS_FALSE;
    if (r == JS_TRUE) {
        Headers h = {0};
        if (type.n)
            headers_add(&h, S("Content-Type"), buf_str(&type));
        web_origin(me, &origin);
        bool cors  = type.n && !cors_header_safelisted(S("content-type"), buf_str(&type));
        NetFetch f = {.method   = S("POST"),
                      .url      = u.href,
                      .headers  = &h,
                      .body     = body.n ? body : S(""),
                      .mode     = cors ? MODE_CORS : MODE_NO_CORS,
                      .cred     = CRED_INCLUDE,
                      .priority = -1,
                      .origin   = buf_str(&origin)};
        if (str_starts(web_url(me), S("http")))
            f.referrer = web_url(me);
        if (me->page) {
            f.top_origin = page_top_origin(me->page);
            f.outside    = page_reach(me->page).outside;
        }
        Net* net = web_net(me);
        if (me->page && page_withholds(me->page, u.href, true))
            r = JS_TRUE;
        else if (net && (!me->page || page_csp_url(me->page, S("beacon"), u.href)))
            send_beacon(me, net, &f);
        else
            r = JS_FALSE;
        headers_free(&h);
    }
    HOLD(bv);
    buf_free(&type);
    buf_free(&origin);
    url_free(&u);
    return r;
}
