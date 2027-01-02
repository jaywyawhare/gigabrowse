#include "sock.h"
#include <stdatomic.h>

struct Sock {
    atomic_int refs;
    WebInbox *home, *via;
    u64 service;
    WsCallbacks cb;
    bool gone;
    WsConn* c;
    struct Sock* up;
    bool dead;
    atomic_size_t queued;
    bool barred;
    Str url, origin;
    VEC(Str) protos;
    CspWorker who;
    bool transport;
    Arena ar;
};

typedef struct Mail {
    Sock* s;
    int kind;
    Buf b;
    Str extra;
    int code;
    bool flag;
} Mail;

enum { M_OPEN, M_MSG, M_CLOSED, M_ERROR, M_START, M_SEND, M_CLOSE, M_FREE };

/**
 * Drop a reference; the last one, on either thread, frees the socket.
 * @param s (Sock*)
 * @return (void)
 */
static void sock_unref(Sock* s) {
    if (atomic_fetch_sub(&s->refs, 1) != 1)
        return;
    if (s->home)
        web_inbox_unref(s->home);
    if (s->via)
        web_inbox_unref(s->via);
    vec_free(&s->protos);
    csp_unref(s->who.csp);
    arena_free(&s->ar);
    free(s);
}

/**
 * Free a message that was run or dropped, with its reference to the socket.
 * @param p (void*)
 * @return (void)
 */
static void mail_free(void* p) {
    Mail* m = p;
    buf_free(&m->b);
    free((char*)m->extra.p);
    sock_unref(m->s);
    free(m);
}

static void sock_close(Sock* s, int code, Str reason);
static void post(Sock* s, bool home, int kind, Str b, Str extra, int code, bool flag);

/**
 * Connection callback in the parent: post "open" to the worker.
 * @param ud (void*)
 * @param p (Str)
 * @param e (Str)
 * @return (void)
 */
static void to_home_open(void* ud, Str p, Str e) { post(ud, true, M_OPEN, p, e, 0, false); }

/**
 * Connection callback in the parent: post a received message to the worker.
 * @param ud (void*)
 * @param d (Str)
 * @param bin (bool)
 * @return (void)
 */
static void to_home_msg(void* ud, Str d, bool bin) { post(ud, true, M_MSG, d, (Str){0}, 0, bin); }

/**
 * Connection callback in the parent: post "error" to the worker.
 * @param ud (void*)
 * @return (void)
 */
static void to_home_error(void* ud) { post(ud, true, M_ERROR, (Str){0}, (Str){0}, 0, false); }

/**
 * Connection callback in the parent: post "closed" to the worker.
 * @param ud (void*)
 * @param code (int)
 * @param r (Str)
 * @param clean (bool)
 * @return (void)
 */
static void to_home_closed(void* ud, int code, Str r, bool clean) {
    Sock* s = ud;
    s->dead = true;
    post(s, true, M_CLOSED, r, (Str){0}, code, clean);
}

/**
 * Open the connection of a service worker, which has no page: the host does it.
 * @param s (const Sock*) of the worker
 * @param cb (const WsCallbacks*)
 * @return (Sock*) or NULL when its policy or the lists forbid it
 */
static Sock* sock_service(const Sock* s, const WsCallbacks* cb) {
    Str top;
    WsReach reach = {.barred = true};
    Str dest      = s->transport ? S("webtransport") : S("");
    Net* net      = sw_socket(s->via, s->service, s->url, dest, &top, &reach.outside);
    if (!net)
        return NULL;
    Sock* up = xcalloc(1, sizeof *up);
    up->refs = 1;
    up->cb   = *cb;
    up->c = s->transport ? wt_connect_within(net, s->url, s->protos.p, (int)s->protos.n, s->origin,
                                             top, &reach, &up->cb)
                         : ws_connect_within(net, s->url, s->protos.p, (int)s->protos.n, s->origin,
                                             top, &reach, &up->cb);
    return up;
}

/**
 * Close the connection that a worker has by way of the thread this runs on.
 * @param s (Sock*) of the worker
 * @return (void)
 */
static void sock_down(Sock* s) {
    s->dead = true;
    if (s->up)
        sock_free(s->up);
    s->up = NULL;
}

/**
 * Close what a worker that ends keeps open for the workers below it.
 * @param w (Web*)
 * @return (void)
 */
void web_socks_stop(Web* w) {
    while (w->socks.n) {
        Sock* s = vec_pop(&w->socks);
        sock_down(s);
        sock_unref(s);
    }
    vec_free(&w->socks);
}

/**
 * Forget a socket of a worker below this one.
 * @param w (Web*)
 * @param s (Sock*)
 * @return (void)
 */
static void sock_forget(Web* w, Sock* s) {
    for (size_t i = 0; i < w->socks.n; i++)
        if (w->socks.p[i] == s) {
            vec_remove(&w->socks, i);
            sock_unref(s);
            return;
        }
}

/**
 * Run a message between a worker and the thread that has its connection, then free it.
 * @param w (Web*)
 * @param p (void*)
 * @return (void)
 */
static void mail_run(Web* w, void* p) {
    Mail* m = p;
    Sock* s = m->s;
    Str b   = m->b.n ? buf_str(&m->b) : S("");
    if (m->kind <= M_ERROR && !s->gone) {
        if (m->kind == M_OPEN)
            s->cb.open(s->cb.ud, b, m->extra);
        else if (m->kind == M_MSG)
            s->cb.message(s->cb.ud, b, m->flag);
        else if (m->kind == M_ERROR)
            s->cb.error(s->cb.ud);
        else {
            s->gone = true;
            s->cb.closed(s->cb.ud, m->code, b, m->flag);
        }
    } else if (m->kind == M_START) {
        WsCallbacks cb = {s, to_home_open, to_home_msg, to_home_closed, to_home_error};
        s->up = w ? sock_open(w, &s->who, s->url, s->protos.p, (int)s->protos.n, s->origin, &cb,
                              s->transport, s->barred)
                  : sock_service(s, &cb);
        if (!s->up) {
            to_home_error(s);
            to_home_closed(s, 1006, S(""), false);
        } else if (w && w->worker) {
            atomic_fetch_add(&s->refs, 1);
            vec_push(&w->socks, s);
        }
    } else if (m->kind == M_SEND) {
        atomic_fetch_sub(&s->queued, b.n);
        if (s->up && !s->dead)
            sock_send(s->up, b, m->flag);
        if (w && w->page)
            page_login_sends(w->page, s->url, b);
    } else if (m->kind == M_CLOSE) {
        if (s->up && !s->dead)
            sock_close(s->up, m->code, b);
    } else if (m->kind == M_FREE) {
        sock_down(s);
        if (w)
            sock_forget(w, s);
    }
    mail_free(m);
}

/**
 * Post a message to the worker (home) or to the thread that has the connection; copies b.
 * @param s (Sock*)
 * @param home (bool)
 * @param kind (int)
 * @param b (Str)
 * @param extra (Str)
 * @param code (int)
 * @param flag (bool)
 * @return (void)
 */
static void post(Sock* s, bool home, int kind, Str b, Str extra, int code, bool flag) {
    Mail* m = xcalloc(1, sizeof *m);
    m->s    = s;
    m->kind = kind;
    m->code = code;
    m->flag = flag;
    buf_puts(&m->b, b);
    if (extra.p)
        m->extra = (Str){str_dupz(extra), extra.n};
    atomic_fetch_add(&s->refs, 1);
    web_inbox_post(home ? s->home : s->via, 0, mail_run, mail_free, m);
}

/**
 * Open a connection, for a worker through its parent; NULL if there is no network or CSP forbids.
 * @param w (Web*)
 * @param who (const CspWorker*) the worker that asks, w or one below it; NULL for a page
 * @param url (Str)
 * @param protos (const Str*)
 * @param n (int)
 * @param origin (Str)
 * @param cb (const WsCallbacks*)
 * @param transport (bool) a WebTransport session
 * @param barred (bool) a worker below may not use what the user granted with storage access
 * @return (Sock*)
 */
Sock* sock_open(Web* w, const CspWorker* who, Str url, const Str* protos, int n, Str origin,
                const WsCallbacks* cb, bool transport, bool barred) {
    Net* net = web_net(w);
    if (!net && !w->worker)
        return NULL;
    Sock* s = xcalloc(1, sizeof *s);
    s->refs = 1;
    s->cb   = *cb;
    if (net) {
        if (!page_csp_socket(w->page, who, url, transport ? S("webtransport") : S(""))) {
            free(s);
            return NULL;
        }
        WsReach reach = page_reach(w->page);
        reach.barred |= barred;
        Str top = page_top_origin(w->page);
        s->c    = transport ? wt_connect_within(net, url, protos, n, origin, top, &reach, cb)
                            : ws_connect_within(net, url, protos, n, origin, top, &reach, cb);
        return s;
    }
    s->home      = web_inbox_ref(web_inbox(w));
    s->via       = web_inbox_ref(web_worker_parent(w));
    s->service   = web_worker_service(w->worker);
    s->who       = *who;
    s->transport = transport;
    s->barred    = barred || web_worker_shared(w->worker);
    csp_ref(who->csp);
    s->url    = arena_str(&s->ar, url);
    s->origin = arena_str(&s->ar, origin);
    for (int i = 0; i < n; i++)
        vec_push(&s->protos, arena_str(&s->ar, protos[i]));
    post(s, false, M_START, (Str){0}, (Str){0}, 0, false);
    return s;
}

/**
 * Send a message.
 * @param s (Sock*)
 * @param data (Str)
 * @param bin (bool)
 * @return (void)
 */
void sock_send(Sock* s, Str data, bool bin) {
    if (s->c) {
        ws_send(s->c, data, bin);
        return;
    }
    atomic_fetch_add(&s->queued, data.n);
    post(s, false, M_SEND, data, (Str){0}, 0, bin);
}

/**
 * Start the closing handshake.
 * @param s (Sock*)
 * @param code (int)
 * @param reason (Str)
 * @return (void)
 */
static void sock_close(Sock* s, int code, Str reason) {
    if (s->c)
        ws_close(s->c, code, reason);
    else
        post(s, false, M_CLOSE, reason, (Str){0}, code, false);
}

/**
 * Return the bytes that were queued by send and are not sent yet.
 * @param s (Sock*)
 * @return (size_t)
 */
static size_t sock_buffered(Sock* s) { return s->c ? ws_buffered(s->c) : atomic_load(&s->queued); }

/**
 * End the connection without further callbacks and drop the reference.
 * @param s (Sock*)
 * @return (void)
 */
void sock_free(Sock* s) {
    s->gone = true;
    if (s->c)
        ws_free(s->c);
    else
        post(s, false, M_FREE, (Str){0}, (Str){0}, 0, false);
    s->c = NULL;
    sock_unref(s);
}

enum { CONNECTING, OPEN, CLOSING, CLOSED };

typedef struct Ws {
    WebTarget t;
    WebOp op;
    Sock* s;
    u8 state;
    bool buffers, failed;
    Str url, proto, ext, origin;
    f64 extra, fresh;
    bool settling;
    u32 id;
} Ws;

/**
 * Tell developer tools something about a WebSocket of a page.
 * @param x (const Ws*)
 * @param w (Web*)
 * @param n (WebSocketNews) without its id
 * @return (void)
 */
static void tell(const Ws* x, Web* w, WebSocketNews n) {
    n.id = x->id;
    if (web_watch && w->page && !w->worker)
        web_watch->socket(web_watch->ud, w, &n);
}

/**
 * Mark the event listeners of a WebSocket.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void ws_trace(JSTracer* t, void* p) { web_listeners_trace(t, &((WebTarget*)p)->ls); }

/**
 * Free the connection and the strings of a dead WebSocket.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void ws_done(JSRuntime* rt, void* p) {
    Ws* x = p;
    web_listeners_free(&x->t.ls);
    if (x->s)
        sock_free(x->s);
    free((char*)x->url.p);
    free((char*)x->proto.p);
    free((char*)x->ext.p);
    free((char*)x->origin.p);
}

WEB_CLASS(WebSocket, .trace = ws_trace, .finalize = ws_done);
#define WSO ((Ws*)w->self)

/**
 * Return an owned, NUL-terminated copy of s.
 * @param s (Str)
 * @return (Str)
 */
static Str own(Str s) { return (Str){str_dupz(s), s.n}; }

/**
 * End the connection with code 1001 because the global goes away; no events.
 * @param op (WebOp*)
 * @return (void)
 */
static void kill(WebOp* op) {
    Ws* x = (Ws*)((char*)op - offsetof(Ws, op));
    if (x->s) {
        sock_close(x->s, 1001, S(""));
        sock_free(x->s);
    }
    x->s     = NULL;
    x->state = CLOSED;
}

/**
 * Connection callback: fire open.
 * @param ud (void*)
 * @param proto (Str)
 * @param ext (Str)
 * @return (void)
 */
static void on_open(void* ud, Str proto, Str ext) {
    Ws* x  = ud;
    Web* w = x->op.w;
    if (x->state != CONNECTING)
        return;
    x->state = OPEN;
    x->proto = own(proto);
    x->ext   = own(ext);
    tell(x, w, (WebSocketNews){.what = SOCKET_OPEN, .text = proto, .more = ext});
    web_enter(w);
    web_fire(w, SELF(x), S("open"), (EventInit){0});
    web_leave(w);
}

/**
 * Connection callback: fire message with a string, Blob or ArrayBuffer.
 * @param ud (void*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_message(void* ud, Str data, bool binary) {
    Ws* x  = ud;
    Web* w = x->op.w;
    if (x->state != OPEN)
        return;
    tell(x, w, (WebSocketNews){.what = SOCKET_GOT, .text = data, .binary = binary});
    web_enter(w);
    JSValue v;
    if (!binary)
        v = web_str(w, data.n ? data : S(""));
    else if (x->buffers)
        v = js_arraybuffer(w->cx, data.p, data.n);
    else {
        Buf b = {0};
        buf_puts(&b, data);
        v = web_blob(w, &b, S(""));
    }
    if (js_is_exception(v))
        web_take(w);
    else
        web_dispatch(w, SELF(x), web_message_event(w, v, x->origin, 0, JS_NULL));
    web_leave(w);
}

/**
 * Connection callback: remember the failure; the event is fired on close.
 * @param ud (void*)
 * @return (void)
 */
static void on_error(void* ud) { ((Ws*)ud)->failed = true; }

/**
 * Connection callback: fire error after a failure, then close, and free the connection.
 * @param ud (void*)
 * @param code (int)
 * @param reason (Str)
 * @param clean (bool)
 * @return (void)
 */
static void on_closed(void* ud, int code, Str reason, bool clean) {
    Ws* x  = ud;
    Web* w = x->op.w;
    if (x->state == CLOSED)
        return;
    JSValue self = SELF(x);
    x->state     = CLOSED;
    web_enter(w);
    web_op_remove(&x->op);
    if (x->failed) {
        tell(x, w, (WebSocketNews){.what = SOCKET_FAILED});
        web_fire(w, self, S("error"), (EventInit){0});
    }
    tell(x, w, (WebSocketNews){.what = SOCKET_OVER});
    WebEvent* e = web_event_new(w, WI_CloseEvent, S("close"), (EventInit){0});
    web_event_set(e, "wasClean", js_bool(clean));
    web_event_set(e, "code", js_int(code));
    web_event_set(e, "reason", web_str(w, reason.n ? reason : S("")));
    web_dispatch(w, self, e);
    if (x->s) {
        sock_free(x->s);
        x->s = NULL;
    }
    web_leave(w);
    HOLD(self);
}

/**
 * Task: fail a WebSocket that could not be opened.
 * @param w (Web*)
 * @param v (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void refused(Web* w, JSValue v, void* ud) {
    Ws* x = OP(v);
    if (x->state != CLOSED && x->op.at) {
        x->failed = true;
        on_closed(x, 1006, S(""), false);
    }
}

/**
 * Return true if url is mixed content: ws: in an https: page, except to this machine.
 * @param w (Web*)
 * @param url (Str)
 * @return (bool)
 */
static bool insecure_blocked(Web* w, Str url) {
    Url u;
    bool local = false, page = str_starts(web_url(w), S("https:"));
    if (!page || !str_starts(url, S("ws:")))
        return false;
    if (url_parse(url, NULL, &u)) {
        local = host_near(u.host) != 0;
        url_free(&u);
    }
    return !local;
}

WEB_CTOR(WebSocket) {
    Web* me = w->w;
    Url u;
    if (!web_url_parse(me, w->a[0].s, &u))
        return web_fail(w, "SyntaxError", "The URL '" STR_FMT "' is invalid.", STR_ARG(w->a[0].s));
    if (str_eq(u.scheme, S("http")))
        url_set(&u, URL_PROTOCOL, S("ws"));
    else if (str_eq(u.scheme, S("https")))
        url_set(&u, URL_PROTOCOL, S("wss"));
    const char* why = !str_eq(u.scheme, S("ws")) && !str_eq(u.scheme, S("wss"))
                          ? "The URL's scheme must be either 'http', 'https', 'ws', or 'wss'."
                      : u.has_fragment ? "The URL contains a fragment identifier."
                                       : NULL;
    const WVal* p   = &w->a[1];
    const WVal* l   = p->kind == WT_SEQ ? p->seq.v : p;
    u32 n           = p->kind == WT_SEQ ? p->seq.n : p->has && p->kind != WT_UNDEF ? 1 : 0;
    Str* protos     = arena_alloc(&w->ar, (n + 1) * sizeof(Str));
    Map seen        = {0};
    for (u32 i = 0; i < n && !why; i++) {
        protos[i] = l[i].s;
        if (!header_name_ok(l[i].s))
            why = "The subprotocol is invalid.";
        else if (map_has(&seen, atom_str(atom_lower(l[i].s))))
            why = "A subprotocol is duplicated.";
        else
            map_set(&seen, atom_str(atom_lower(l[i].s)), protos);
    }
    map_free(&seen);
    Ws* x = why ? NULL : web_obj_new_ctor(w, sizeof *x);
    if (!x) {
        url_free(&u);
        return why ? web_fail(w, "SyntaxError", "%s", why) : JS_EXCEPTION;
    }
    JSValue v = SELF(x);
    x->url    = own(u.href);
    Buf o = {0}, uo = {0};
    url_origin(&u, &uo);
    x->origin = own(buf_str(&uo));
    buf_free(&uo);
    url_free(&u);
    web_origin(me, &o);
    web_op_add(me, &x->op, v, kill);
    WsCallbacks cb = {x, on_open, on_message, on_closed, on_error};
    static _Atomic u32 made;
    x->id = ++made;
    tell(x, me, (WebSocketNews){.what = SOCKET_NEW, .text = x->url});
    if (me->worker)
        web_worker_breaches(me, S(""), x->url);
    if (!insecure_blocked(me, x->url))
        x->s = sock_open(me, me->worker ? web_worker_rules(me->worker) : NULL, x->url, protos,
                         (int)n, buf_str(&o), &cb, false, false);
    if (!x->s)
        web_post_task(me, refused, v, NULL, 0);
    buf_free(&o);
    return v;
}

WEB_GET(WebSocket, url) { return web_str(w->w, WSO->url); }

WEB_GET(WebSocket, readyState) { return js_int(WSO->state); }

WEB_GET(WebSocket, extensions) { return web_str(w->w, WSO->ext.p ? WSO->ext : S("")); }

WEB_GET(WebSocket, protocol) { return web_str(w->w, WSO->proto.p ? WSO->proto : S("")); }

WEB_GET(WebSocket, bufferedAmount) {
    return js_number(WSO->extra + MAX(WSO->fresh, (f64)(WSO->s ? sock_buffered(WSO->s) : 0)));
}

WEB_GET(WebSocket, binaryType) {
    return web_str(w->w, WSO->buffers ? S("arraybuffer") : S("blob"));
}

WEB_SET(WebSocket, binaryType) {
    WSO->buffers = w->a[0].e == WE_BinaryType_arraybuffer;
    return JS_UNDEFINED;
}

WEB_OP(WebSocket, close) {
    Ws* x    = WSO;
    bool has = w->a[0].has;
    int code = has ? (int)w->a[0].u : 0;
    if (has && code != 1000 && (code < 3000 || code > 4999))
        return web_fail(
            w, "InvalidAccessError",
            "The close code must be either 1000, or between 3000 and 4999. %d is neither.", code);
    Str reason = w->a[1].has && w->a[1].s.p ? w->a[1].s : S("");
    if (reason.n > 123)
        return web_fail(w, "SyntaxError",
                        "The close reason must not be greater than 123 UTF-8 bytes.");
    if (x->state >= CLOSING)
        return JS_UNDEFINED;
    if (x->state == CONNECTING) {
        x->state = CLOSING;
        if (x->s) {
            sock_free(x->s);
            x->s = NULL;
        }
        web_post_task(w->w, refused, w->this_val, NULL, 0);
        return JS_UNDEFINED;
    }
    x->state = CLOSING;
    if (x->s)
        sock_close(x->s, has ? code : reason.n ? 1000 : 0, reason);
    return JS_UNDEFINED;
}

/**
 * Task: the turn that made the WebSocket is over; clear its fresh and settling marks.
 * @param w (Web*)
 * @param v (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void settled(Web* w, JSValue v, void* ud) {
    Ws* x       = OP(v);
    x->fresh    = 0;
    x->settling = false;
}

WEB_OP(WebSocket, send) {
    Ws* x         = WSO;
    const WVal* v = &w->a[0];
    if (x->state == CONNECTING)
        return web_fail(w, "InvalidStateError", "Still in CONNECTING state.");
    bool text  = v->kind == WT_USV || v->kind == WT_STR;
    WebBlob* b = v->kind == WT_IFACE ? web_unwrap(v->v, WI_Blob) : NULL;
    Str s      = text ? v->s : b ? blob_bytes(b) : web_buffer_arg(v);
    if (x->state != OPEN)
        x->extra += (f64)s.n;
    else {
        if (!x->settling) {
            x->settling = true;
            x->fresh    = (f64)sock_buffered(x->s);
            web_post_task(w->w, settled, w->this_val, NULL, 0);
        }
        x->fresh += (f64)s.n;
        sock_send(x->s, s.n ? s : S(""), !text);
        tell(x, w->w, (WebSocketNews){.what = SOCKET_SENT, .text = s, .binary = !text});
        if (w->w->page)
            page_login_sends(w->w->page, x->url, s);
    }
    return JS_UNDEFINED;
}
