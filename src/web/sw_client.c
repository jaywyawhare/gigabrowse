#include "sw_push.h"
#include "os.h"
#include <openssl/rand.h>

#define HOLD_MS 20.0

typedef struct SwWorkerObj {
    WebTarget t;
    u64 id;
    int state;
    Str url;
} SwWorkerObj;

typedef struct SwRegObj {
    WebTarget t;
    u64 id, seq;
    Str scope;
    int via;
    JSValue at[SW_GONE];
} SwRegObj;

typedef struct Preload {
    WebObj o;
    u64 reg;
} Preload;

/**
 * Make an id for a client.
 * @param out (char[40])
 * @return (void)
 */
void web_client_id(char out[40]) {
    u8 b[16];
    if (RAND_bytes(b, sizeof b) != 1)
        os_random(b, sizeof b);
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    for (int i = 0, at = 0; i < 16; i++)
        at += snprintf(out + at, (size_t)(40 - at), "%s%02x",
                       i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", b[i]);
}

/**
 * Return what a realm knows of service workers, made on demand.
 * @param w (Web*)
 * @return (WebSw*)
 */
WebSw* web_sw(Web* w) {
    if (!w->sw) {
        w->sw = xcalloc(1, sizeof *w->sw);
        web_client_id(w->sw->id);
    }
    return w->sw;
}

/**
 * Mark what the realm holds.
 * @param t (JSTracer*)
 * @param w (Web*)
 * @return (void)
 */
void web_sw_trace(JSTracer* t, Web* w) {
    WebSw* s = w->sw;
    if (!s)
        return;
    for (size_t i = 0; i < s->waits.n; i++)
        js_trace(t, s->waits.p[i].promise);
    js_trace(t, s->container);
    js_trace(t, s->encodings);
    js_trace(t, s->ready);
    for (size_t i = 0; i < s->regs.n; i++)
        js_trace(t, SELF(s->regs.p[i]));
    for (size_t i = 0; i < s->workers.n; i++)
        js_trace(t, SELF(s->workers.p[i]));
    sw_scope_trace(t, s);
}

/**
 * Forget it all: the realm ends, or its document does.
 * @param w (Web*)
 * @return (void)
 */
void web_sw_free(Web* w) {
    WebSw* s = w->sw;
    if (!s)
        return;
    sw_scope_free(w);
    for (size_t i = 0; i < s->held.n; i++)
        sw_tell_free(s->held.p[i]);
    vec_free(&s->held);
    vec_free(&s->waits);
    vec_free(&s->regs);
    vec_free(&s->workers);
    free(s);
    w->sw = NULL;
}

/**
 * Send a command to the host.
 * @param w (Web*)
 * @param c (SwCmd*) taken over
 * @return (void)
 */
void sw_post(Web* w, SwCmd* c) {
    c->reply = web_inbox_ref(web_inbox(w));
    if (web_worker_service(w->worker)) {
        if (c->kind == SWC_POST_WORKER)
            c->reg = web_worker_service(w->worker);
        else
            c->version = web_worker_service(w->worker);
        c->host = web_inbox_ref(sw_thread_host(w));
        web_inbox_post(c->host, 0, sw_cmd_run, sw_cmd_free, c);
        return;
    }
    Buf b     = {0};
    SwHost* h = w->page ? sw_host(page_browser(w->page), true) : NULL;
    if (!h || !w->doc) {
        sw_cmd_free(c);
        return;
    }
    web_storage_key(w, &b);
    c->key    = sw_own(buf_str(&b));
    c->origin = sw_own(page_origin(w->page));
    c->top    = sw_own(page_top_origin(w->page));
    c->client = sw_own(str_c(web_sw(w)->id));
    c->page   = sw_own(w->doc->url);
    buf_free(&b);
    sw_command(h, c);
}

/**
 * Send a command to the host.
 * @param w (Web*)
 * @param c (SwCmd*) taken over
 * @return (JSValue) a promise for the answer
 */
JSValue sw_ask(Web* w, SwCmd* c) {
    JSValue p = js_promise_new(w->cx);
    sw_ask_for(w, c, p);
    return p;
}

/**
 * Send a command to the host whose answer settles a promise that is there already.
 * @param w (Web*)
 * @param c (SwCmd*) taken over
 * @param promise (JSValue)
 * @return (void)
 */
void sw_ask_for(Web* w, SwCmd* c, JSValue promise) {
    WebSw* s  = web_sw(w);
    c->ticket = ++s->tickets;
    vec_push(&s->waits, (SwWait){c->ticket, c->kind, promise});
    sw_post(w, c);
}

/**
 * Finalizer of ServiceWorker.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void worker_done(JSRuntime* rt, void* p) { free((char*)((SwWorkerObj*)p)->url.p); }

WEB_CLASS(ServiceWorker, .finalize = worker_done);

/**
 * Return the object for a version, the same each time.
 * @param w (Web*)
 * @param s (const SwSeen*)
 * @return (JSValue) null for none
 */
JSValue sw_worker_object(Web* w, const SwSeen* s) {
    WebSw* all = web_sw(w);
    if (!s->id)
        return JS_NULL;
    for (size_t i = 0; i < all->workers.n; i++)
        if (all->workers.p[i]->id == s->id)
            return SELF(all->workers.p[i]);
    SwWorkerObj* o = web_obj_new(w, WI_ServiceWorker, sizeof *o);
    o->id          = s->id;
    o->state       = s->state;
    o->url         = sw_own(s->url);
    vec_push(&all->workers, o);
    return SELF(o);
}

/**
 * Bring a worker's state up to date: it only ever goes forward.
 * @param w (Web*)
 * @param s (const SwSeen*)
 * @return (void)
 */
static void worker_state(Web* w, const SwSeen* s) {
    WebSw* all = w->sw;
    for (size_t i = 0; s->id && all && i < all->workers.n; i++) {
        SwWorkerObj* o = all->workers.p[i];
        if (o->id != s->id || o->state >= s->state)
            continue;
        o->state = s->state;
        web_fire(w, SELF(o), S("statechange"), (EventInit){0});
        return;
    }
}

#define WORKER ((SwWorkerObj*)w->self)

WEB_GET(ServiceWorker, scriptURL) { return web_str(w->w, WORKER->url); }

WEB_GET(ServiceWorker, state) {
    static const char* const names[] = {[WE_ServiceWorkerState_parsed]     = "parsed",
                                        [WE_ServiceWorkerState_installing] = "installing",
                                        [WE_ServiceWorkerState_installed]  = "installed",
                                        [WE_ServiceWorkerState_activating] = "activating",
                                        [WE_ServiceWorkerState_activated]  = "activated",
                                        [WE_ServiceWorkerState_redundant]  = "redundant"};
    return web_str(w->w, str_c(names[WORKER->state]));
}

WEB_OP(ServiceWorker, postMessage) {
    const WSeq* move =
        w->overload == 0 ? &w->a[1].seq : &w->a[1].dict[WD_StructuredSerializeOptions_transfer].seq;
    WebMsg* m = web_msg_write(w, w->a[0].v, move);
    if (!m)
        return JS_EXCEPTION;
    SwCmd* c   = sw_cmd(SWC_POST_WORKER);
    c->version = WORKER->id;
    c->msg     = m;
    sw_post(w->w, c);
    return JS_UNDEFINED;
}

/**
 * Mark the workers of a registration.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void reg_trace(JSTracer* t, void* p) {
    for (int i = 0; i < SW_GONE; i++)
        js_trace(t, ((SwRegObj*)p)->at[i]);
}

/**
 * Finalizer of ServiceWorkerRegistration.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void reg_done(JSRuntime* rt, void* p) { free((char*)((SwRegObj*)p)->scope.p); }

WEB_CLASS(ServiceWorkerRegistration, .trace = reg_trace, .finalize = reg_done);

/**
 * Put what is known of a registration into its object.
 * @param w (Web*)
 * @param o (SwRegObj*)
 * @param n (const SwNews*)
 * @return (void)
 */
static void reg_set(Web* w, SwRegObj* o, const SwNews* n) {
    o->seq = n->seq;
    o->via = n->via;
    for (int i = 0; i < SW_GONE; i++)
        o->at[i] = n->at[i].id ? sw_worker_object(w, &n->at[i]) : 0;
}

/**
 * Return the object for a registration, the same each time.
 * @param w (Web*)
 * @param n (const SwNews*)
 * @return (JSValue)
 */
JSValue sw_reg_object(Web* w, const SwNews* n) {
    WebSw* s = web_sw(w);
    for (size_t i = 0; i < s->regs.n; i++)
        if (s->regs.p[i]->id == n->reg) {
            if (n->seq > s->regs.p[i]->seq)
                reg_set(w, s->regs.p[i], n);
            return SELF(s->regs.p[i]);
        }
    SwRegObj* o = web_obj_new(w, WI_ServiceWorkerRegistration, sizeof *o);
    o->id       = n->reg;
    o->scope    = sw_own(n->scope);
    vec_push(&s->regs, o);
    reg_set(w, o, n);
    return SELF(o);
}

/**
 * Something has changed in a registration: bring its object up to date and fire the events.
 * @param w (Web*)
 * @param n (const SwNews*)
 * @return (void)
 */
static void reg_news(Web* w, const SwNews* n) {
    JSValue rv = 0;
    for (size_t i = 0; i < w->sw->regs.n; i++) {
        SwRegObj* o = w->sw->regs.p[i];
        if (o->id != n->reg)
            continue;
        rv = SELF(o);
        if (n->seq > o->seq)
            reg_set(w, o, n);
    }
    if (rv && n->found)
        web_fire(w, rv, S("updatefound"), (EventInit){0});
    for (int i = 0; i < SW_PLACES && w->sw; i++)
        worker_state(w, &n->at[i]);
    HOLD(rv);
}

#define REG ((SwRegObj*)w->self)

/**
 * Return the number of the registration behind an object.
 * @param v (JSValue) ServiceWorkerRegistration
 * @return (u64)
 */
u64 sw_reg_id(JSValue v) { return ((SwRegObj*)web_unwrap(v, WI_ServiceWorkerRegistration))->id; }

/**
 * Return the worker at a place, or null.
 * @param o (const SwRegObj*)
 * @param i (int)
 * @return (JSValue)
 */
static JSValue place(const SwRegObj* o, int i) { return o->at[i] ? o->at[i] : JS_NULL; }

WEB_GET(ServiceWorkerRegistration, installing) { return place(REG, SW_INSTALLING); }

WEB_GET(ServiceWorkerRegistration, waiting) { return place(REG, SW_WAITING); }

WEB_GET(ServiceWorkerRegistration, active) { return place(REG, SW_ACTIVE); }

WEB_GET(ServiceWorkerRegistration, scope) { return web_str(w->w, REG->scope); }

WEB_GET(ServiceWorkerRegistration, updateViaCache) {
    static const char* const names[] = {[WE_ServiceWorkerUpdateViaCache_imports] = "imports",
                                        [WE_ServiceWorkerUpdateViaCache_all]     = "all",
                                        [WE_ServiceWorkerUpdateViaCache_none]    = "none"};
    return web_str(w->w, str_c(names[REG->via]));
}

/**
 * Ask something about a registration.
 * @param kind (SwCmdKind)
 * @param reg (u64)
 * @return (SwCmd*) for sw_ask
 */
static SwCmd* about(SwCmdKind kind, u64 reg) {
    SwCmd* c = sw_cmd(kind);
    c->reg   = reg;
    return c;
}

WEB_OP(ServiceWorkerRegistration, update) { return sw_ask(w->w, about(SWC_UPDATE, REG->id)); }

WEB_OP(ServiceWorkerRegistration, unregister) {
    return sw_ask(w->w, about(SWC_UNREGISTER, REG->id));
}

WEB_CLASS(NavigationPreloadManager, .trace = NULL);

WEB_GET(ServiceWorkerRegistration, navigationPreload) {
    Preload* p = web_obj_new(w->w, WI_NavigationPreloadManager, sizeof *p);
    p->reg     = REG->id;
    return SELF(p);
}

#define PRELOAD ((Preload*)w->self)

/**
 * Turn navigation preload on or off.
 * @param w (WCall*)
 * @param on (bool)
 * @return (JSValue)
 */
static JSValue preload_set(WCall* w, bool on) {
    SwCmd* c = about(SWC_PRELOAD, PRELOAD->reg);
    c->flag  = on;
    return sw_ask(w->w, c);
}

WEB_OP(NavigationPreloadManager, enable) { return preload_set(w, true); }

WEB_OP(NavigationPreloadManager, disable) { return preload_set(w, false); }

WEB_OP(NavigationPreloadManager, setHeaderValue) {
    if (!header_value_ok(w->a[0].s))
        return web_type_error(w, "The value is no valid header value.");
    SwCmd* c = about(SWC_PRELOAD, PRELOAD->reg);
    c->has   = true;
    c->a     = sw_own(w->a[0].s);
    return sw_ask(w->w, c);
}

WEB_OP(NavigationPreloadManager, getState) {
    return sw_ask(w->w, about(SWC_PRELOAD_STATE, PRELOAD->reg));
}

WEB_CLASS(ServiceWorkerContainer, .trace = NULL);

/**
 * Return the ServiceWorkerContainer of a window.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue container(Web* w) {
    WebSw* s = web_sw(w);
    if (!s->container)
        s->container = SELF(web_obj_new(w, WI_ServiceWorkerContainer, sizeof(WebTarget)));
    return s->container;
}

WEB_GET(Navigator, serviceWorker) {
    if (w->w->home || !w->w->page)
        return JS_UNDEFINED;
    if (page_sandboxed_origin(w->w->page))
        return web_fail(w, "SecurityError",
                        "Service worker is disabled because the context is sandboxed and lacks the "
                        "'allow-same-origin' flag.");
    return container(w->w);
}

WEB_GET(ServiceWorkerContainer, controller) {
    Web* me = w->w;
    SwHost* h =
        me->sw && me->sw->ctl && web_active(me) ? sw_host(page_browser(me->page), false) : NULL;
    SwReg* r     = h ? sw_reg(h, me->sw->ctl) : NULL;
    SwVersion* v = r ? r->at[SW_ACTIVE] : NULL;
    return v ? sw_worker_object(me, &(SwSeen){v->id, v->state, v->url}) : JS_NULL;
}

/**
 * Tell why an address cannot be that of a service worker or of a scope, or NULL.
 * @param u (const Url*)
 * @return (const char*)
 */
static const char* unfit(const Url* u) {
    if (!str_eq(u->scheme, S("http")) && !str_eq(u->scheme, S("https")))
        return "The URL protocol is not supported.";
    for (size_t i = 0; i + 2 < u->path.n; i++)
        if (u->path.p[i] == '%' && (str_ieq(str_sub(u->path, i + 1, i + 3), S("2f")) ||
                                    str_ieq(str_sub(u->path, i + 1, i + 3), S("5c"))))
            return "The URL contains a disallowed escape character.";
    return NULL;
}

/**
 * Check an address that is given to register(), and append it without its fragment.
 * @param w (WCall*)
 * @param what (const char*)
 * @param in (Str)
 * @param base (const Url*)
 * @param out (Buf*)
 * @return (bool) false: threw
 */
static bool address(WCall* w, const char* what, Str in, const Url* base, Buf* out) {
    Url u;
    if (!url_parse(in, base, &u)) {
        web_type_error(w, "The %s '" STR_FMT "' is not a valid URL.", what, STR_ARG(in));
        return false;
    }
    const char* bad = unfit(&u);
    Buf mine = {0}, its = {0};
    web_origin(w->w, &mine);
    url_origin(&u, &its);
    bool same      = str_eq(buf_str(&mine), buf_str(&its));
    ptrdiff_t hash = str_find_ch(u.href, '#');
    buf_puts(out, hash < 0 ? u.href : str_sub(u.href, 0, (size_t)hash));
    url_free(&u);
    if (bad)
        web_type_error(w, "%s", bad);
    else if (!same)
        web_fail(w, "SecurityError",
                 "The origin of the provided %s ('" STR_FMT
                 "') does not match the current origin ('" STR_FMT "').",
                 what, STR_ARG(buf_str(&its)), STR_ARG(buf_str(&mine)));
    buf_free(&mine);
    buf_free(&its);
    return !bad && same;
}

WEB_OP(ServiceWorkerContainer, register) {
    Web* me        = w->w;
    const WVal* o  = w->a[1].dict;
    const WVal* sc = &o[WD_RegistrationOptions_scope];
    Buf url = {0}, scope = {0};
    Url base, script;
    if (!me->page || !me->secure || !url_parse(web_base_url(me), NULL, &base))
        return web_fail(w, "InvalidStateError", "The document is in an invalid state.");
    bool ok = address(w, "scriptURL", w->a[0].s, &base, &url);
    if (ok && url_parse(buf_str(&url), NULL, &script)) {
        ok = address(w, "scope", sc->has ? sc->s : S("./"), sc->has ? &base : &script, &scope);
        url_free(&script);
    }
    url_free(&base);
    if (ok && !page_csp_url(me->page, S("serviceworker"), buf_str(&url))) {
        web_fail(w, "SecurityError", "The Content Security Policy refuses the script.");
        ok = false;
    }
    JSValue p = JS_EXCEPTION;
    if (ok) {
        SwCmd* c = sw_cmd(SWC_REGISTER);
        c->a     = sw_own(buf_str(&url));
        c->b     = sw_own(buf_str(&scope));
        c->type  = o[WD_RegistrationOptions_type].e;
        c->via   = o[WD_RegistrationOptions_updateViaCache].e;
        p        = sw_ask(me, c);
    }
    buf_free(&url);
    buf_free(&scope);
    return p;
}

WEB_OP(ServiceWorkerContainer, getRegistration) {
    Url base;
    Buf url = {0};
    if (!url_parse(web_base_url(w->w), NULL, &base))
        return web_fail(w, "InvalidStateError", "The document is in an invalid state.");
    bool ok = address(w, "documentURL", w->a[0].s, &base, &url);
    url_free(&base);
    SwCmd* c = ok ? sw_cmd(SWC_GET) : NULL;
    if (c)
        c->a = sw_own(buf_str(&url));
    buf_free(&url);
    return c ? sw_ask(w->w, c) : JS_EXCEPTION;
}

WEB_OP(ServiceWorkerContainer, getRegistrations) { return sw_ask(w->w, sw_cmd(SWC_GET_ALL)); }

WEB_GET(ServiceWorkerContainer, ready) {
    WebSw* s = web_sw(w->w);
    if (!s->ready) {
        SwCmd* c = sw_cmd(SWC_READY);
        c->a     = sw_own(w->w->doc ? w->w->doc->url : S(""));
        s->ready = sw_ask(w->w, c);
    }
    return s->ready;
}

/**
 * Fire a message of a service worker at the container.
 * @param w (Web*)
 * @param t (SwTell*) taken over
 * @return (void)
 */
static void message(Web* w, SwTell* t) {
    JSValue ports = 0, v = web_msg_read(w, t->msg, &ports), at = container(w);
    WebEvent* e;
    if (js_is_exception(v)) {
        js_take_exception(w->cx);
        e = web_event_new(w, WI_MessageEvent, S("messageerror"), (EventInit){0});
    } else
        e = web_message_event(w, v, t->origin, ports, sw_worker_object(w, &t->from));
    sw_tell_free(t);
    web_dispatch(w, at, e);
}

/**
 * Tell whether the document is there, so that messages may come.
 * @param w (Web*)
 * @return (bool)
 */
static bool opened(Web* w) {
    const WebDocData* x = w->doc ? web_doc(w->doc) : NULL;
    Str ready           = !x ? S("") : x->ready.p ? x->ready : page_ready_state(w->page);
    return w->sw->open || !str_eq(ready, S("loading"));
}

/**
 * Task: deliver the messages that wait, once the document is there.
 * @param w (Web*)
 * @param v (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void release(Web* w, JSValue v, void* ud) {
    if (w->sw && w->sw->held.n && !opened(w)) {
        web_post_task(w, release, JS_UNDEFINED, NULL, HOLD_MS);
        return;
    }
    while (w->sw && w->sw->held.n && !w->dead) {
        SwTell* t = w->sw->held.p[0];
        vec_remove(&w->sw->held, 0);
        message(w, t);
    }
}

WEB_OP(ServiceWorkerContainer, startMessages) {
    web_sw(w->w)->open = true;
    web_post_task(w->w, release, JS_UNDEFINED, NULL, 0);
    return JS_UNDEFINED;
}

/**
 * Return a frozen array of registrations.
 * @param w (Web*)
 * @param t (const SwTell*)
 * @return (JSValue)
 */
static JSValue all_regs(Web* w, const SwTell* t) {
    JSValue a = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < t->regs.n; i++)
        js_array_push(w->cx, a, sw_reg_object(w, &t->regs.p[i]));
    return web_frozen(w, a);
}

/**
 * Return a frozen array of clients.
 * @param w (Web*)
 * @param t (const SwTell*)
 * @return (JSValue)
 */
static JSValue all_clients(Web* w, const SwTell* t) {
    JSValue a = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < t->clients.n; i++)
        js_array_push(w->cx, a, sw_client_object(w, &t->clients.p[i]));
    return web_frozen(w, a);
}

/**
 * Return the value that a promise for a command resolves to.
 * @param w (Web*)
 * @param kind (SwCmdKind)
 * @param t (const SwTell*)
 * @return (JSValue)
 */
static JSValue result(Web* w, SwCmdKind kind, const SwTell* t) {
    JSValue v = JS_UNDEFINED;
    switch (kind) {
    case SWC_REGISTER:
    case SWC_UPDATE:
    case SWC_GET:
    case SWC_READY:
        return t->regs.n ? sw_reg_object(w, &t->regs.p[0]) : JS_UNDEFINED;
    case SWC_GET_ALL:
        return all_regs(w, t);
    case SWC_UNREGISTER:
    case SWC_PUSH_END:
        return js_bool(t->flag);
    case SWC_CLIENTS:
        return all_clients(w, t);
    case SWC_CLIENT:
        return t->clients.n ? sw_client_object(w, &t->clients.p[0]) : JS_UNDEFINED;
    case SWC_OPEN:
    case SWC_FOCUS:
    case SWC_NAVIGATE:
        return t->clients.n ? sw_client_object(w, &t->clients.p[0]) : JS_NULL;
    case SWC_PRELOAD_STATE:
        v = js_object(w->cx);
        js_set(w->cx, v, S("enabled"), js_bool(t->flag));
        js_set(w->cx, v, S("headerValue"), web_byte_str(w, t->text));
        return v;
    case SWC_NOTES:
        return sw_note_objects(w, t);
    case SWC_PUSH:
    case SWC_PUSH_GET:
        return sw_push_object(w, t);
    case SWC_PUSH_STATE:
        return web_str(w, t->text);
    case SWC_SYNC_TAGS:
        v = js_array(w->cx, NULL, 0);
        for (size_t i = 0; i < t->tags.n; i++)
            js_array_push(w->cx, v, web_str(w, t->tags.p[i]));
        return v;
    default:
        return JS_UNDEFINED;
    }
}

/**
 * Settle the promise that waits for an answer.
 * @param w (Web*)
 * @param t (const SwTell*)
 * @return (void)
 */
static void reply(Web* w, const SwTell* t) {
    WebSw* s = web_sw(w);
    size_t i = 0;
    while (i < s->waits.n && s->waits.p[i].ticket != t->ticket)
        i++;
    if (i == s->waits.n)
        return;
    SwWait a = s->waits.p[i];
    vec_remove(&s->waits, i);
    if (!t->error)
        js_resolve(w->cx, a.promise, result(w, a.kind, t));
    else if (!strcmp(t->error, "TypeError"))
        js_reject(w->cx, a.promise, web_type_exception(w, STR_FMT, STR_ARG(t->text)));
    else
        js_reject(w->cx, a.promise, web_dom_exception(w, str_c(t->error), t->text));
    HOLD(a.promise);
}

/**
 * Inbox message of a page or a service worker: the host has something to say.
 * @param w (Web*)
 * @param p (void*) SwTell*
 * @return (void)
 */
void sw_told(Web* w, void* p) {
    SwTell* t = p;
    WebSw* s  = web_sw(w);
    web_enter(w);
    switch (t->kind) {
    case SWT_REPLY:
        reply(w, t);
        break;
    case SWT_NEWS:
        if (w->worker)
            sw_reg_object(w, sw_thread_self(w));
        reg_news(w, &t->regs.p[0]);
        web_kept(w);
        break;
    case SWT_CONTROL:
        web_fire(w, container(w), S("controllerchange"), (EventInit){0});
        break;
    case SWT_MESSAGE:
        vec_push(&s->held, t);
        if (s->held.n == 1)
            web_post_task(w, release, JS_UNDEFINED, NULL, 0);
        t = NULL;
        break;
    default:
        sw_scope_told(w, t);
        break;
    }
    web_leave(w);
    if (t)
        sw_tell_free(t);
}
