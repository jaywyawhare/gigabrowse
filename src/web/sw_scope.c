#include "sw.h"
#include "event.h"

#define CREDIT ((ptrdiff_t)1 << 20)
#define CLICK_MS 5000.0

typedef struct SwRun {
    WebState s;
    u64 id;
    SwEventKind kind;
    JSValue event, request, handled;
    int waits;
    bool dispatching, failed, responded, answered, left;
    JSValue stream, reader;
    ptrdiff_t credit;
    bool reading, again, parked;
} SwRun;

/**
 * Mark what an event holds.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void run_trace(JSTracer* t, void* p) {
    SwRun* r = p;
    js_trace(t, r->event);
    js_trace(t, r->request);
    js_trace(t, r->handled);
    js_trace(t, r->stream);
    js_trace(t, r->reader);
}

/**
 * Mark the events of a service worker.
 * @param t (JSTracer*)
 * @param s (WebSw*)
 * @return (void)
 */
void sw_scope_trace(JSTracer* t, WebSw* s) {
    js_trace(t, s->self);
    for (size_t i = 0; i < s->runs.n; i++)
        js_trace(t, s->runs.p[i]->s.self);
}

/**
 * Drop the events of a service worker that ends.
 * @param w (Web*)
 * @return (void)
 */
void sw_scope_free(Web* w) {
    WebSw* s = w->sw;
    for (size_t i = 0; i < s->early.n; i++)
        sw_event_free(s->early.p[i]);
    vec_free(&s->early);
    vec_free(&s->runs);
}

/**
 * Send the host a message about an event.
 * @param w (Web*)
 * @param kind (SwUpKind)
 * @param event (u64)
 * @return (SwUp*) for sw_up_send
 */
static SwUp* up(Web* w, SwUpKind kind, u64 event) {
    return sw_up(sw_thread_host(w), kind, web_worker_service(w->worker), event);
}

/**
 * Pass what goes to the console on to the host.
 * @param w (Web*)
 * @param level (int) -1 for an error that nobody caught
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
void sw_log(Web* w, int level, Str text, Str file, int line) {
    SwUp* u = up(w, SWU_LOG, 0);
    u->type = level;
    u->text = sw_own(text);
    u->url  = sw_own(file);
    u->line = line;
    sw_up_send(u);
}

/**
 * Find an event that is not over.
 * @param w (Web*)
 * @param id (u64)
 * @return (SwRun*) or NULL
 */
static SwRun* run_of(Web* w, u64 id) {
    for (size_t i = 0; w->sw && i < w->sw->runs.n; i++)
        if (w->sw->runs.p[i]->id == id)
            return w->sw->runs.p[i];
    return NULL;
}

/**
 * Tell the host that an event is over, if nothing holds it up any more.
 * @param w (Web*)
 * @param r (SwRun*)
 * @return (void)
 */
static void run_check(Web* w, SwRun* r) {
    if (r->dispatching || r->waits > 0)
        return;
    for (size_t i = 0; w->sw && i < w->sw->runs.n; i++)
        if (w->sw->runs.p[i] == r) {
            vec_remove(&w->sw->runs, i);
            SwUp* u = up(w, SWU_OVER, r->id);
            u->ok   = !r->failed;
            sw_up_send(u);
            return;
        }
}

/**
 * Microtask: a promise that held up an event is settled, and its other reactions have run.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue let_go(Web* w, JSValue rv, JSValue v) {
    SwRun* r = OP(rv);
    r->waits--;
    run_check(w, r);
    return JS_UNDEFINED;
}

/**
 * Reaction of waitUntil(): it is fulfilled.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue waited(Web* w, JSValue rv, JSValue v) {
    web_microtask(w, let_go, rv, JS_UNDEFINED);
    return JS_UNDEFINED;
}

/**
 * Reaction of waitUntil(): it is rejected.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue wait_failed(Web* w, JSValue rv, JSValue e) {
    ((SwRun*)OP(rv))->failed = true;
    web_microtask(w, let_go, rv, JS_UNDEFINED);
    return JS_UNDEFINED;
}

/**
 * Find the event that a call is made on.
 * @param w (WCall*)
 * @return (SwRun*) NULL when it is over, or script made it
 */
static SwRun* run_here(WCall* w) {
    const WebSw* s = w->w->sw;
    for (size_t i = 0; s && i < s->runs.n; i++)
        if (OP(s->runs.p[i]->event) == w->self)
            return s->runs.p[i];
    return NULL;
}

/**
 * Keep an event going until a promise is settled.
 * @param w (Web*)
 * @param r (SwRun*)
 * @param p (JSValue)
 * @return (void)
 */
static void extend(Web* w, SwRun* r, JSValue p) {
    r->waits++;
    web_handled(w, web_react(w, p, waited, wait_failed, r->s.self));
}

WEB_EXPOSE(ExtendableEvent, InstallEvent, FetchEvent, ExtendableMessageEvent)

WEB_OP(ExtendableEvent, waitUntil) {
    SwRun* r = run_here(w);
    if (!r)
        return web_fail(w, "InvalidStateError", "The event handler is already finished.");
    extend(w->w, r, w->a[0].v);
    return JS_UNDEFINED;
}

WEB_OP(InstallEvent, addRoutes) {
    SwRun* r = run_here(w);
    if (!r)
        return web_fail(w, "InvalidStateError", "The event handler is already finished.");
    Buf b = {0};
    if (!sw_routes_put(w, &w->a[0], &b)) {
        buf_free(&b);
        return JS_EXCEPTION;
    }
    SwCmd* c  = sw_cmd(SWC_ROUTES);
    c->a      = sw_own(buf_str(&b));
    JSValue p = sw_ask(w->w, c);
    buf_free(&b);
    extend(w->w, r, p);
    return p;
}

/**
 * The answer has been given, or there will be none.
 * @param w (Web*)
 * @param r (SwRun*)
 * @param error (const char*) static, or NULL
 * @return (void)
 */
static void answer_end(Web* w, SwRun* r, const char* error) {
    if (r->answered)
        return;
    r->answered = true;
    SwUp* u     = up(w, SWU_END, r->id);
    u->error    = error;
    sw_up_send(u);
    if (r->handled && error)
        js_reject(w->cx, r->handled, web_type_exception(w, "The response is an error."));
    else if (r->handled)
        js_resolve(w->cx, r->handled, JS_UNDEFINED);
    web_microtask(w, let_go, r->s.self, JS_UNDEFINED);
}

static void body_read(Web* w, SwRun* r);

/**
 * ReadOps.chunk: send a piece of the body, and go on if the page keeps up.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param c (JSValue)
 * @return (void)
 */
static void body_chunk(Web* w, JSValue rv, JSValue c) {
    SwRun* r = OP(rv);
    u8* p;
    size_t n;
    JSArrayType t;
    bool view;
    if (r->answered)
        return;
    if (!js_buffer_bytes(c, &p, &n, &t, &view) || t != JS_U8 || !view) {
        answer_end(w, r, "http: the service worker's stream gave something else than bytes");
        return;
    }
    SwUp* u = up(w, SWU_DATA, r->id);
    buf_put(&u->data, p, n);
    sw_up_send(u);
    r->credit -= (ptrdiff_t)n;
    if (r->credit <= 0)
        r->parked = true;
    else if (r->reading)
        r->again = true;
    else
        body_read(w, r);
}

/**
 * ReadOps.close: the body is whole.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param c (JSValue)
 * @return (void)
 */
static void body_close(Web* w, JSValue rv, JSValue c) { answer_end(w, OP(rv), NULL); }

/**
 * ReadOps.error: the stream failed.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param e (JSValue)
 * @return (void)
 */
static void body_error(Web* w, JSValue rv, JSValue e) {
    answer_end(w, OP(rv), "http: the service worker's stream failed");
}

/**
 * Read from the body until it has nothing ready, or the page has enough.
 * @param w (Web*)
 * @param r (SwRun*)
 * @return (void)
 */
static void body_read(Web* w, SwRun* r) {
    static const ReadOps ops = {body_chunk, body_close, body_error};
    JSValue hold             = r->s.self;
    do {
        r->again   = false;
        r->reading = true;
        web_reader_read(w, r->reader, &ops, hold);
        r->reading = false;
    } while (r->again && !r->answered);
    HOLD(hold);
}

/**
 * Send a response to the host.
 * @param w (Web*)
 * @param r (SwRun*)
 * @param v (JSValue) Response with a body that nobody has read
 * @return (void)
 */
static void answer(Web* w, SwRun* r, JSValue v) {
    WebRespInfo seen, in;
    JSValue inner   = web_response_inside(v);
    WebHasBody* has = OP(inner);
    web_response_info(OP(v), &seen);
    web_response_info(has, &in);
    SwUp* u       = up(w, SWU_HEAD, r->id);
    u->type       = seen.type;
    u->status     = in.status;
    u->redirected = seen.redirected;
    u->text       = sw_own(in.text);
    u->url        = sw_own(in.url);
    for (size_t i = 0; i < in.h->n; i++)
        if (!str_ieq(in.h->p[i].name, S("set-cookie")))
            headers_add(&u->h, in.h->p[i].name, in.h->p[i].value);
    sw_up_send(u);
    WebBody* b = has->body ? OP(has->body) : NULL;
    if (!b || (b->complete && !b->stream && !b->error)) {
        if (b) {
            u       = up(w, SWU_DATA, r->id);
            u->data = b->buf;
            b->buf  = (Buf){0};
            b->used = true;
            sw_up_send(u);
        }
        answer_end(w, r, NULL);
        return;
    }
    r->stream = web_body_stream(w, has->body);
    r->reader = web_readable_reader(w, r->stream);
    r->credit = CREDIT;
    if (js_is_exception(r->reader)) {
        r->reader = 0;
        web_take(w);
        answer_end(w, r, "http: the body of the service worker's response is in use");
    } else
        body_read(w, r);
    HOLD(inner);
}

/**
 * Reaction of respondWith(): there is a response, or something else.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue responded(Web* w, JSValue rv, JSValue v) {
    SwRun* r        = OP(rv);
    WebHasBody* has = web_unwrap(v, WI_Response);
    if (r->left)
        answer_end(w, r, "blocked: nobody waits any more");
    else if (!has) {
        sw_log(w, -1, S("respondWith() was given something that is no Response"), web_url(w), 0);
        answer_end(w, r, "http: the service worker gave no response");
    } else if (has->body && web_body_unusable(OP(has->body))) {
        sw_log(w, -1, S("respondWith() was given a Response whose body has been read"), web_url(w),
               0);
        answer_end(w, r, "http: the service worker's response has been read already");
    } else
        answer(w, r, v);
    return JS_UNDEFINED;
}

/**
 * Reaction of respondWith(): the promise was rejected.
 * @param w (Web*)
 * @param rv (JSValue) SwRun
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue respond_failed(Web* w, JSValue rv, JSValue e) {
    web_report_rejection(w, e);
    answer_end(w, OP(rv), "http: the service worker refused");
    return JS_UNDEFINED;
}

WEB_OP(FetchEvent, respondWith) {
    SwRun* r = run_here(w);
    if (!r || !r->dispatching || r->kind != SWE_FETCH)
        return web_fail(w, "InvalidStateError", "The event has already been dispatched.");
    if (r->responded)
        return web_fail(w, "InvalidStateError", "respondWith() was already called.");
    WebEvent* e  = w->self;
    r->responded = true;
    e->stop = e->stop_now = true;
    r->waits++;
    web_handled(w->w, web_react(w->w, w->a[0].v, responded, respond_failed, r->s.self));
    return JS_UNDEFINED;
}

/**
 * Hear from the host about an answer: more may come, or nobody wants it.
 * @param w (Web*)
 * @param t (const SwTell*) CREDIT or LEFT
 * @return (void)
 */
void sw_scope_told(Web* w, const SwTell* t) {
    SwRun* r = run_of(w, t->event);
    if (!r || r->answered)
        return;
    JSValue hold = r->s.self;
    if (t->kind == SWT_CREDIT) {
        r->credit += (ptrdiff_t)t->n;
        if (r->parked && r->credit > 0) {
            r->parked = false;
            body_read(w, r);
        }
    } else if (!r->left) {
        r->left = true;
        if (r->request)
            web_request_abort(r->request);
        if (r->stream) {
            web_handled(w, web_readable_cancel(w, r->stream,
                                               web_dom_exception(w, S("AbortError"),
                                                                 S("The request was given up."))));
            answer_end(w, r, "blocked: nobody waits any more");
        }
    }
    HOLD(hold);
}

/**
 * Resolve the promise of preloadResponse with what the host has asked the network for.
 * @param ud (void*) the relay
 * @param w (Web*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
static NetRequest* take_preload(void* ud, Web* w, const NetCallbacks* cb) {
    return sw_relay_take(w, ud, cb);
}

/**
 * Make the event object for a request.
 * @param w (Web*)
 * @param e (SwEvent*)
 * @param r (SwRun*)
 * @return (WebEvent*)
 */
static WebEvent* fetch_event(Web* w, SwEvent* e, SwRun* r) {
    WebEvent* v   = web_event_new(w, WI_FetchEvent, S("fetch"), (EventInit){.cancelable = true});
    r->event      = SELF(v);
    r->request    = web_request_of(w, &e->f, e->reload, e->history);
    r->handled    = js_promise_new(w->cx);
    JSValue early = JS_UNDEFINED;
    if (e->preload) {
        early      = web_request_start(w, r->request, take_preload, e->preload);
        e->preload = NULL;
        web_handled(w, early);
    }
    web_handled(w, r->handled);
    web_event_set(v, "request", r->request);
    web_event_set(v, "clientId", web_str(w, e->client_id));
    web_event_set(v, "resultingClientId", web_str(w, e->result_id));
    web_event_set(v, "replacesClientId", web_str(w, S("")));
    web_event_set(v, "handled", r->handled);
    web_event_set(v, "preloadResponse", js_promise_resolve(w->cx, early));
    return v;
}

/**
 * Make the event object for a message.
 * @param w (Web*)
 * @param e (SwEvent*)
 * @return (WebEvent*)
 */
static WebEvent* message_event(Web* w, SwEvent* e) {
    JSValue ports = 0, data = web_msg_read(w, e->msg, &ports);
    bool bad = js_is_exception(data);
    if (bad)
        js_take_exception(w->cx);
    WebEvent* v = web_event_new(w, WI_ExtendableMessageEvent,
                                bad ? S("messageerror") : S("message"), (EventInit){0});
    Buf o       = {0};
    web_origin(w, &o);
    web_event_set(v, "data", bad ? JS_NULL : data);
    web_event_set(v, "origin", web_str(w, buf_str(&o)));
    web_event_set(v, "lastEventId", web_str(w, S("")));
    web_event_set(v, "ports", ports ? ports : web_frozen(w, js_array(w->cx, NULL, 0)));
    web_event_set(v, "source",
                  e->client.id.n ? sw_client_object(w, &e->client) : sw_worker_object(w, &e->from));
    buf_free(&o);
    return v;
}

/**
 * Make the event object for whatever has happened.
 * @param w (Web*)
 * @param e (SwEvent*)
 * @param r (SwRun*)
 * @return (WebEvent*)
 */
static WebEvent* event_for(Web* w, SwEvent* e, SwRun* r) {
    switch (e->kind) {
    case SWE_INSTALL:
        return web_event_new(w, WI_InstallEvent, S("install"), (EventInit){0});
    case SWE_ACTIVATE:
        return web_event_new(w, WI_ExtendableEvent, S("activate"), (EventInit){0});
    case SWE_FETCH:
        return fetch_event(w, e, r);
    case SWE_MESSAGE:
        return message_event(w, e);
    default:
        return sw_other_event(w, e);
    }
}

/**
 * Run the listeners of an event.
 * @param w (Web*)
 * @param e (SwEvent*)
 * @return (void)
 */
static void event_dispatch(Web* w, SwEvent* e) {
    WebSw* s       = web_sw(w);
    SwRun* r       = web_state_new(w, sizeof *r, run_trace, NULL);
    JSValue hold   = r->s.self;
    e->begun       = true;
    r->id          = e->id;
    r->kind        = e->kind;
    r->dispatching = true;
    vec_push(&s->runs, r);
    web_enter(w);
    sw_reg_object(w, &e->self);
    if (e->kind == SWE_NOTE_CLICK)
        s->clicked = now_ms();
    WebEvent* v = event_for(w, e, r);
    r->event    = SELF(v);
    web_leave(w);
    web_dispatch(w, web_window(w), v);
    web_enter(w);
    bool refused   = v->canceled;
    r->dispatching = false;
    sw_up_send(up(w, SWU_BEGUN, r->id));
    if (e->kind == SWE_FETCH && !r->responded) {
        if (refused) {
            r->waits++;
            answer_end(w, r, "http: the service worker cancelled the request");
        } else {
            sw_up_send(up(w, SWU_FALLBACK, r->id));
            js_resolve(w->cx, r->handled, JS_UNDEFINED);
        }
    }
    run_check(w, r);
    web_leave(w);
    HOLD(hold);
}

/**
 * Inbox message of a service worker: an event.
 * @param w (Web*)
 * @param p (void*) SwEvent*
 * @return (void)
 */
void sw_event_run(Web* w, void* p) {
    SwEvent* e = p;
    WebSw* s   = web_sw(w);
    if (!s->ran) {
        vec_push(&s->early, e);
        return;
    }
    event_dispatch(w, e);
    sw_event_free(e);
}

/**
 * The script of a service worker has run, or failed to: tell the host, and begin with the events.
 * @param w (Web*)
 * @param ok (bool)
 * @return (void)
 */
void sw_ran(Web* w, bool ok) {
    WebSw* s   = web_sw(w);
    SwUp* u    = up(w, SWU_RAN, 0);
    u->ok      = ok;
    u->fetches = web_has_listener(w, S("fetch"));
    s->ran     = true;
    sw_up_send(u);
    while (s->early.n) {
        SwEvent* e = s->early.p[0];
        vec_remove(&s->early, 0);
        event_dispatch(w, e);
        sw_event_free(e);
    }
}

WEB_CLASS(ServiceWorkerGlobalScope, .trace = NULL);

WEB_GET(ServiceWorkerGlobalScope, registration) {
    WebSw* s = web_sw(w->w);
    if (!s->self)
        s->self = sw_reg_object(w->w, sw_thread_self(w->w));
    return s->self;
}

WEB_GET(ServiceWorkerGlobalScope, serviceWorker) {
    const SwNews* n = sw_thread_self(w->w);
    SwSeen me = {web_worker_service(w->w->worker), WE_ServiceWorkerState_parsed, web_url(w->w)};
    for (int i = 0; i < SW_GONE; i++)
        if (n->at[i].id == me.id)
            me.state = n->at[i].state;
    return sw_worker_object(w->w, &me);
}

WEB_OP(ServiceWorkerGlobalScope, skipWaiting) { return sw_ask(w->w, sw_cmd(SWC_SKIP)); }

typedef struct Client {
    WebObj o;
    SwClientInfo i;
} Client;

/**
 * Finalizer of Client.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void client_done(JSRuntime* rt, void* p) { sw_client_info_free(&((Client*)p)->i); }

WEB_CLASS(Client, .finalize = client_done);
WEB_CLASS(WindowClient, .finalize = client_done);
WEB_CLASS(Clients, .trace = NULL);

/**
 * Make an object for a client; each time a new one.
 * @param w (Web*)
 * @param c (const SwClientInfo*)
 * @return (JSValue)
 */
JSValue sw_client_object(Web* w, const SwClientInfo* c) {
    Client* o = web_obj_new(w, WI_WindowClient, sizeof *o);
    o->i      = *c;
    o->i.id   = sw_own(c->id);
    o->i.url  = sw_own(c->url);
    return SELF(o);
}

#define CLIENT ((Client*)w->self)

WEB_GET(Client, url) { return web_str(w->w, CLIENT->i.url); }

WEB_GET(Client, id) { return web_str(w->w, CLIENT->i.id); }

WEB_GET(Client, type) { return web_str(w->w, S("window")); }

WEB_GET(Client, frameType) {
    static const char* const names[] = {[WE_FrameType_auxiliary] = "auxiliary",
                                        [WE_FrameType_top_level] = "top-level",
                                        [WE_FrameType_nested]    = "nested",
                                        [WE_FrameType_none]      = "none"};
    return web_str(w->w, str_c(names[CLIENT->i.frame]));
}

WEB_GET(WindowClient, visibilityState) {
    return web_str(w->w, CLIENT->i.visible ? S("visible") : S("hidden"));
}

WEB_GET(WindowClient, focused) { return js_bool(CLIENT->i.focused); }

WEB_OP(Client, postMessage) {
    const WSeq* move =
        w->overload == 0 ? &w->a[1].seq : &w->a[1].dict[WD_StructuredSerializeOptions_transfer].seq;
    WebMsg* m = web_msg_write(w, w->a[0].v, move);
    if (!m)
        return JS_EXCEPTION;
    SwCmd* c = sw_cmd(SWC_POST_CLIENT);
    c->a     = sw_own(CLIENT->i.id);
    c->msg   = m;
    sw_post(w->w, c);
    return JS_UNDEFINED;
}

/**
 * Tell whether the user has just clicked a notification, and use that up.
 * @param w (Web*)
 * @return (bool)
 */
static bool clicked(Web* w) {
    WebSw* s   = web_sw(w);
    bool fresh = s->clicked > 0 && now_ms() - s->clicked < CLICK_MS;
    s->clicked = 0;
    return fresh;
}

WEB_OP(WindowClient, focus) {
    if (!clicked(w->w))
        return web_fail(w, "InvalidAccessError", "Not allowed to focus a window.");
    SwCmd* c = sw_cmd(SWC_FOCUS);
    c->a     = sw_own(CLIENT->i.id);
    return sw_ask(w->w, c);
}

/**
 * Resolve an address for a window; web addresses only.
 * @param w (WCall*)
 * @param c (SwCmd*) gets it in b; freed when this fails
 * @return (JSValue) the promise for the answer, or JS_EXCEPTION
 */
static JSValue go(WCall* w, SwCmd* c) {
    Url u;
    if (!web_url_parse(w->w, w->a[0].s, &u)) {
        sw_cmd_free(c);
        return web_type_error(w, "'" STR_FMT "' is not a valid URL.", STR_ARG(w->a[0].s));
    }
    bool web = str_starts(u.scheme, S("http"));
    c->b     = sw_own(u.href);
    url_free(&u);
    if (web)
        return sw_ask(w->w, c);
    sw_cmd_free(c);
    return web_type_error(w, "A service worker cannot open this address.");
}

WEB_OP(WindowClient, navigate) {
    SwCmd* c = sw_cmd(SWC_NAVIGATE);
    c->a     = sw_own(CLIENT->i.id);
    return go(w, c);
}

WEB_OP(Clients, openWindow) {
    Url u;
    if (web_url_parse(w->w, w->a[0].s, &u)) {
        url_free(&u);
        if (!clicked(w->w))
            return web_fail(w, "InvalidAccessError", "Not allowed to open a window.");
    }
    return go(w, sw_cmd(SWC_OPEN));
}

WEB_GET(ServiceWorkerGlobalScope, clients) {
    return SELF(web_obj_new(w->w, WI_Clients, sizeof(WebObj)));
}

WEB_OP(Clients, get) {
    SwCmd* c = sw_cmd(SWC_CLIENT);
    c->a     = sw_own(w->a[0].s);
    return sw_ask(w->w, c);
}

WEB_OP(Clients, matchAll) {
    const WVal* o = w->a[0].dict;
    SwCmd* c      = sw_cmd(SWC_CLIENTS);
    c->flag       = o[WD_ClientQueryOptions_includeUncontrolled].b;
    c->type       = o[WD_ClientQueryOptions_type].e;
    return sw_ask(w->w, c);
}

WEB_OP(Clients, claim) { return sw_ask(w->w, sw_cmd(SWC_CLAIM)); }
