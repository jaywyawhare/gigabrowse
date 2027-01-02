#include "fetch.h"

enum { UNSENT, OPENED, HEADERS, LOADING, DONE };

typedef struct Upload {
    WebTarget t;
} Upload;

typedef struct Xhr {
    WebTarget t;
    WebOp op;
    JSValue upload, body, out, xml;
    u8 state, rtype;
    bool send, async, cred, up_done, up_listen, timed_out, failed, out_made, xml_made, sync_over,
        busy, reported, gone;
    Str method, url, user, pass, mime;
    Headers head, resp;
    int status;
    Str status_text, resp_url;
    u32 timeout;
    f64 t0, t_progress;
    u32 gen;
    Buf in;
    f64 total, told;
    Buf text;
    size_t fed;
    EncDecoder* dec;
    bool text_flushed;
    NetRequest* r;
    const char* net_error;
} Xhr;

/**
 * Mark the event listeners of an XMLHttpRequestUpload.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void up_trace(JSTracer* t, void* p) { web_listeners_trace(t, &((WebTarget*)p)->ls); }

/**
 * Free the event listeners of an XMLHttpRequestUpload.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void up_free(JSRuntime* rt, void* p) { web_listeners_free(&((WebTarget*)p)->ls); }

/**
 * Mark the listeners, body and response objects of a request.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void x_trace(JSTracer* t, void* p) {
    Xhr* x = p;
    web_listeners_trace(t, &x->t.ls);
    js_trace(t, x->upload);
    js_trace(t, x->body);
    js_trace(t, x->out);
    js_trace(t, x->xml);
}

/**
 * Free the decoded response text and its decoder.
 * @param x (Xhr*)
 * @return (void)
 */
static void drop_text(Xhr* x) {
    buf_free(&x->text);
    if (x->dec)
        enc_decoder_free(x->dec);
    x->dec          = NULL;
    x->fed          = 0;
    x->text_flushed = false;
}

/**
 * Replace the owned string at *at by a copy of v.
 * @param at (Str*)
 * @param v (Str)
 * @return (void)
 */
static void set(Str* at, Str v) {
    Str n = v.p ? (Str){str_dupz(v), v.n} : (Str){0};
    free((char*)at->p);
    *at = n;
}

/**
 * The response becomes a network error.
 * @param x (Xhr*)
 * @return (void)
 */
static void drop_response(Xhr* x) {
    headers_free(&x->resp);
    x->resp = (Headers){0};
    set(&x->status_text, (Str){0});
    set(&x->resp_url, (Str){0});
    buf_free(&x->in);
    drop_text(x);
    x->status = 0;
    x->total = x->told = 0;
    x->out = x->xml = 0;
    x->out_made = x->xml_made = false;
}

/**
 * Free everything that a dead XMLHttpRequest owns.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void x_free(JSRuntime* rt, void* p) {
    Xhr* x = p;
    web_listeners_free(&x->t.ls);
    drop_response(x);
    headers_free(&x->head);
    free((char*)x->method.p);
    free((char*)x->url.p);
    free((char*)x->user.p);
    free((char*)x->pass.p);
    free((char*)x->mime.p);
}

WEB_CLASS(XMLHttpRequestUpload, .trace = up_trace, .finalize = up_free);
WEB_CLASS(XMLHttpRequest, .trace = x_trace, .finalize = x_free);
#define X ((Xhr*)w->self)

WEB_CTOR(XMLHttpRequest) {
    Xhr* x = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    JSValue v = SELF(x);
    x->async  = true;
    x->upload = SELF(web_obj_new(w->w, WI_XMLHttpRequestUpload, sizeof(Upload)));
    return v;
}

/**
 * Return the realm of the request.
 * @param x (Xhr*)
 * @return (Web*)
 */
static Web* web_of_x(Xhr* x) { return x->t.o.w; }

/**
 * Fire readystatechange.
 * @param w (Web*)
 * @param x (Xhr*)
 * @return (void)
 */
static void changed(Web* w, Xhr* x) { web_fire(w, SELF(x), S("readystatechange"), (EventInit){0}); }

/**
 * Cancel the fetch, if any, and make events and timeouts of this send stale.
 * @param w (Web*)
 * @param x (Xhr*)
 * @return (void)
 */
static void stop(Web* w, Xhr* x) {
    NetRequest* r = x->r;
    x->r          = NULL;
    x->gen++;
    web_op_remove(&x->op);
    if (r)
        web_fetch_cancel(w, r);
}

/**
 * End the request because its global goes away; no events.
 * @param op (WebOp*)
 * @return (void)
 */
static void kill(WebOp* op) {
    Xhr* x = (Xhr*)((char*)op - offsetof(Xhr, op));
    if (x->r)
        web_fetch_cancel(op->w, x->r);
    x->r = NULL;
    x->gen++;
    x->send = false;
}

WEB_OP(XMLHttpRequest, open) {
    Xhr* x     = X;
    Web* me    = w->w;
    Str m      = w->a[0].s;
    bool three = w->argc > 2, async = !three || w->a[2].b;
    if (me->doc && !web_active(me))
        return web_fail(w, "InvalidStateError", "The document is not fully active.");
    if (!header_name_ok(m))
        return web_fail(w, "SyntaxError", "'" STR_FMT "' is not a valid HTTP method.", STR_ARG(m));
    if (method_forbidden(m))
        return web_fail(w, "SecurityError", "'" STR_FMT "' HTTP method is unsupported.",
                        STR_ARG(m));
    Url u;
    Buf full  = {0};
    bool good = me->doc ? web_resolve_url(web_of_x(x)->doc, w->a[1].s, &full) &&
                              url_parse(buf_str(&full), NULL, &u)
                        : web_url_parse(web_of_x(x), w->a[1].s, &u);
    buf_free(&full);
    if (!good)
        return web_fail(w, "SyntaxError", "Invalid URL");
    if (!async && !me->worker && (x->timeout || x->rtype)) {
        url_free(&u);
        return web_fail(
            w, "InvalidAccessError",
            "Synchronous requests from a document must not set a timeout or response type.");
    }
    if (three && u.host.n) {
        if (w->a[3].has && w->a[3].s.p)
            url_set(&u, URL_USERNAME, w->a[3].s);
        if (w->a[4].has && w->a[4].s.p)
            url_set(&u, URL_PASSWORD, w->a[4].s);
    }
    stop(me, x);
    set(&x->method, method_normalize(m));
    if (u.has_fragment) {
        url_set(&u, URL_HASH, S(""));
    }
    set(&x->url, u.href);
    x->gone = str_starts(u.href, S("blob:")) && !web_blob_url_live(u.href);
    url_free(&u);
    x->send = x->up_listen = x->failed = false;
    x->async                           = async;
    headers_free(&x->head);
    x->head = (Headers){0};
    drop_response(x);
    if (x->state != OPENED) {
        x->state = OPENED;
        changed(me, x);
    }
    return JS_UNDEFINED;
}

WEB_OP(XMLHttpRequest, setRequestHeader) {
    Xhr* x = X;
    if (x->state != OPENED || x->send)
        return web_fail(w, "InvalidStateError", "The object's state must be OPENED.");
    Str n = w->a[0].s, v = http_trim(w->a[1].s);
    if (!header_name_ok(n) || !header_value_ok(v))
        return web_fail(w, "SyntaxError", "'" STR_FMT "' is not a valid HTTP header.", STR_ARG(n));
    if (header_forbidden(n, v))
        return JS_UNDEFINED;
    Buf b = {0};
    headers_get_all(&x->head, n, &b);
    if (headers_get(&x->head, n).p) {
        buf_puts(&b, S(", "));
        buf_puts(&b, v);
        headers_set(&x->head, n, buf_str(&b));
    } else
        headers_add(&x->head, n, v);
    buf_free(&b);
    return JS_UNDEFINED;
}

WEB_GET(XMLHttpRequest, readyState) { return js_int(X->state); }

WEB_GET(XMLHttpRequest, upload) { return X->upload; }

WEB_GET(XMLHttpRequest, timeout) { return js_number(X->timeout); }

WEB_GET(XMLHttpRequest, withCredentials) { return js_bool(X->cred); }

WEB_SET(XMLHttpRequest, withCredentials) {
    if (X->state > OPENED || X->send)
        return web_fail(w, "InvalidStateError",
                        "The value may only be set if the object's state is UNSENT or OPENED.");
    X->cred = w->a[0].b;
    return JS_UNDEFINED;
}

enum { ERR_ERROR, ERR_ABORT, ERR_TIMEOUT };

static const char* const err_names[] = {"error", "abort", "timeout"};

/**
 * Run the "request error steps" with event what; fires nothing for a synchronous request.
 * @param w (Web*)
 * @param x (Xhr*)
 * @param what (int)
 * @return (void)
 */
static void request_error(Web* w, Xhr* x, int what) {
    x->state  = DONE;
    x->send   = false;
    x->failed = true;
    drop_response(x);
    if (!x->async)
        return;
    JSValue self = SELF(x);
    changed(w, x);
    if (!x->up_done) {
        x->up_done = true;
        if (x->up_listen) {
            web_progress(w, x->upload, err_names[what], false, 0, 0);
            web_progress(w, x->upload, "loadend", false, 0, 0);
        }
    }
    web_progress(w, self, err_names[what], false, 0, 0);
    web_progress(w, self, "loadend", false, 0, 0);
    HOLD(self);
}

static void arm(Web* w, Xhr* x);

/**
 * Task: the timeout may be over; wait again if it was made longer.
 * @param w (Web*)
 * @param xv (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void time_over(Web* w, JSValue xv, void* ud) {
    Xhr* x = OP(xv);
    if ((u32)(uintptr_t)ud != x->gen || !x->send || !x->timeout)
        return;
    if (now_ms() - x->t0 + 0.5 < x->timeout) {
        arm(w, x);
        return;
    }
    stop(w, x);
    x->timed_out = true;
    web_enter(w);
    request_error(w, x, ERR_TIMEOUT);
    web_leave(w);
}

/**
 * Queue the timeout task of the current send.
 * @param w (Web*)
 * @param x (Xhr*)
 * @return (void)
 */
static void arm(Web* w, Xhr* x) {
    web_post_task(w, time_over, SELF(x), (void*)(uintptr_t)x->gen,
                  MAX(0, x->t0 + x->timeout - now_ms()));
}

WEB_SET(XMLHttpRequest, timeout) {
    if (!X->async && X->state >= OPENED && !w->w->worker)
        return web_fail(w, "InvalidAccessError",
                        "Timeouts cannot be set for synchronous requests made from a document.");
    X->timeout = w->a[0].u;
    if (X->timeout && X->send && X->async)
        arm(w->w, X);
    return JS_UNDEFINED;
}

WEB_OP(XMLHttpRequest, abort) {
    Xhr* x  = X;
    bool on = (x->state == OPENED && x->send) || x->state == HEADERS || x->state == LOADING;
    stop(w->w, x);
    if (on)
        request_error(w->w, x, ERR_ABORT);
    if (x->state == DONE) {
        x->state = UNSENT;
        drop_response(x);
    }
    return JS_UNDEFINED;
}

/**
 * Return the request behind a fetch callback's data.
 * @param ud (void*)
 * @return (Xhr*)
 */
static Xhr* x_of(void* ud) { return ud; }

/**
 * Fire the last upload events once.
 * @param w (Web*)
 * @param x (Xhr*)
 * @return (void)
 */
static void uploaded(Web* w, Xhr* x) {
    if (x->up_done)
        return;
    x->up_done = true;
    if (!x->up_listen)
        return;
    f64 n                            = x->body ? (f64)((WebBody*)OP(x->body))->buf.n : 0;
    u32 gen                          = x->gen;
    static const char* const names[] = {"progress", "load", "loadend"};
    for (int i = 0; i < 3 && gen == x->gen; i++)
        web_progress(w, x->upload, names[i], n > 0, n, n);
}

/**
 * Fetch callback: fire upload progress, at most every 50 ms.
 * @param ud (void*)
 * @param sent (u64)
 * @param total (u64)
 * @return (void)
 */
static void on_sent(void* ud, u64 sent, u64 total) {
    Xhr* x = x_of(ud);
    Web* w = x->op.w;
    if (!x->async || x->up_done || !x->up_listen || sent >= total || now_ms() - x->t_progress < 50)
        return;
    x->t_progress = now_ms();
    web_enter(w);
    web_progress(w, x->upload, "progress", true, (f64)sent, (f64)total);
    web_leave(w);
}

/**
 * Fetch callback: take over the response head and go to HEADERS_RECEIVED.
 * @param ud (void*)
 * @param n (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* n) {
    Xhr* x = x_of(ud);
    Web* w = x->op.w;
    if (x->state != OPENED)
        return;
    u32 gen = x->gen;
    web_enter(w);
    if (x->async)
        uploaded(w, x);
    if (gen == x->gen) {
        x->status = n->status;
        set(&x->status_text, n->status_text);
        Str u = n->url.href;
        if (u.p && n->url.has_fragment)
            u.n -= n->url.fragment.n + 1;
        set(&x->resp_url, u);
        for (size_t i = 0; i < n->headers.n; i++)
            headers_add(&x->resp, n->headers.p[i].name, n->headers.p[i].value);
        Str len = headers_get(&n->headers, S("content-length"));
        if (len.p && !headers_get(&n->headers, S("content-encoding")).p) {
            f64 v = 0;
            for (size_t i = 0; i < len.n && ch_digit(len.p[i]); i++)
                v = v * 10 + (len.p[i] - '0');
            x->total = v;
        }
        x->state = HEADERS;
        if (x->async)
            changed(w, x);
    }
    web_leave(w);
}

/**
 * Fetch callback: collect the body; fires progress at most every 50 ms.
 * @param ud (void*)
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(void* ud, Str chunk) {
    Xhr* x = x_of(ud);
    Web* w = x->op.w;
    if (x->state != HEADERS && x->state != LOADING)
        return;
    buf_puts(&x->in, chunk);
    if (!x->async)
        return;
    f64 now = now_ms();
    if (x->state == LOADING && now - x->t_progress < 50)
        return;
    x->t_progress = now;
    x->state      = LOADING;
    u32 gen       = x->gen;
    web_enter(w);
    changed(w, x);
    if (gen == x->gen && x->state == LOADING) {
        x->told = (f64)x->in.n + 1;
        web_progress(w, SELF(x), "progress", x->total > 0, (f64)x->in.n, x->total);
    }
    web_leave(w);
}

/**
 * Fetch callback: finish the request with load or error, and loadend.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    Xhr* x = x_of(ud);
    Web* w = x->op.w;
    x->r   = NULL;
    if (!x->async) {
        x->sync_over = true;
        x->failed    = err != NULL;
        x->state     = DONE;
        x->send      = false;
        return;
    }
    JSValue self = SELF(x);
    web_enter(w);
    web_op_remove(&x->op);
    u32 gen = x->gen;
    if (err)
        request_error(w, x, ERR_ERROR);
    else {
        f64 n = (f64)x->in.n;
        if (x->told != n + 1)
            web_progress(w, self, "progress", x->total > 0, n, x->total);
        if (gen == x->gen) {
            x->state = DONE;
            x->send  = false;
            changed(w, x);
        }
        if (gen == x->gen)
            web_progress(w, self, "load", x->total > 0, n, x->total);
        if (gen == x->gen)
            web_progress(w, self, "loadend", x->total > 0, n, x->total);
    }
    web_leave(w);
    HOLD(self);
}

/**
 * Task: fail a send for which no fetch could be started.
 * @param w (Web*)
 * @param xv (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void refused(Web* w, JSValue xv, void* ud) {
    Xhr* x = OP(xv);
    if ((u32)(uintptr_t)ud == x->gen && x->send)
        on_done(x, "blocked: no network");
}

/**
 * Content-Type for a text body: the author's charset gives way to the one really used.
 * @param x (Xhr*)
 * @return (void)
 */
static void fix_charset(Xhr* x) {
    Str ct = headers_get(&x->head, S("content-type"));
    MimeType m;
    if (!ct.p || !mime_parse(ct, &m))
        return;
    Str cs = mime_param(&m, S("charset"));
    if (cs.p && !str_ieq(cs, S("utf-8"))) {
        Buf b = {0};
        headers_set(&m.params, S("charset"), S("UTF-8"));
        mime_serialize(&m, &b);
        headers_set(&x->head, S("Content-Type"), buf_str(&b));
        buf_free(&b);
    }
    mime_free(&m);
}

/**
 * Fail a synchronous request and throw its TimeoutError or NetworkError.
 * @param w (WCall*)
 * @param x (Xhr*)
 * @param what (int)
 * @return (JSValue)
 */
static JSValue sync_error(WCall* w, Xhr* x, int what) {
    request_error(w->w, x, what);
    return what == ERR_TIMEOUT
               ? web_fail(w, "TimeoutError", "The request timed out.")
               : web_fail(w, "NetworkError", "Failed to load '" STR_FMT "'.", STR_ARG(x->url));
}

/**
 * Make the serialized document the request body; false = threw.
 * @param w (WCall*)
 * @param x (Xhr*)
 * @param doc (Node*)
 * @param type (Buf*) gets the content type
 * @return (bool)
 */
static bool document_body(WCall* w, Xhr* x, Node* doc, Buf* type) {
    WebBody* b  = web_body_new(w->w);
    x->body     = b->s.self;
    b->complete = true;
    bool html   = doc->doc->is_html;
    if (html)
        html_serialize(doc, false, &b->buf);
    else if (!xml_serialize(doc, true, false, &b->buf)) {
        web_fail(w, "InvalidStateError", "The document cannot be serialized.");
        return false;
    }
    web_usv(&b->buf);
    buf_puts(type, html ? S("text/html;charset=UTF-8") : S("application/xml;charset=UTF-8"));
    return true;
}

/**
 * Take the request body and its content type from the argument of send(); false = threw.
 * @param w (WCall*)
 * @param x (Xhr*)
 * @param v (const WVal*)
 * @return (bool)
 */
static bool request_body(WCall* w, Xhr* x, const WVal* v) {
    Buf type  = {0};
    Node* doc = v->kind == WT_IFACE ? web_unwrap(v->v, WI_Document) : NULL;
    if (doc) {
        if (!document_body(w, x, doc, &type))
            return false;
    } else {
        JSValue b = web_body_extract(w, v, &type);
        if (js_is_exception(b)) {
            buf_free(&type);
            return false;
        }
        x->body = b;
    }
    if (headers_get(&x->head, S("content-type")).p) {
        if (doc || v->kind == WT_STR || v->kind == WT_USV ||
            (v->kind == WT_IFACE && web_unwrap(v->v, WI_URLSearchParams)))
            fix_charset(x);
    } else if (type.n)
        headers_add(&x->head, S("Content-Type"), buf_str(&type));
    buf_free(&type);
    return true;
}

/**
 * Fire loadstart on the request and its upload.
 * @param me (Web*)
 * @param x (Xhr*)
 * @param size (size_t) of the request body
 * @return (bool) false = a listener ended or replaced the request
 */
static bool announce_start(Web* me, Xhr* x, size_t size) {
    u32 gen = x->gen;
    web_progress(me, SELF(x), "loadstart", false, 0, 0);
    if (gen == x->gen && !x->up_done && x->up_listen)
        web_progress(me, x->upload, "loadstart", size > 0, 0, (f64)size);
    return gen == x->gen && x->state == OPENED && x->send;
}

/**
 * Run a synchronous request to its end.
 * @param w (WCall*)
 * @param x (Xhr*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (JSValue)
 */
static JSValue send_sync(WCall* w, Xhr* x, const NetFetch* f, const NetCallbacks* cb) {
    Web* me = w->w;
    u32 gen = x->gen;
    x->r    = me->page && !page_feature_open(me->page, S("sync-xhr")) ? NULL : web_fetch(me, f, cb);
    bool ok = x->r != NULL, late = false;
    if (ok && !x->sync_over && !web_fetch_wait(me, x->r, x->timeout)) {
        late = true;
        if (x->r)
            web_fetch_cancel(me, x->r);
    }
    x->r = NULL;
    web_op_remove(&x->op);
    if (late && !x->sync_over)
        return sync_error(w, x, x->timeout ? ERR_TIMEOUT : ERR_ERROR);
    if (!ok || x->failed)
        return sync_error(w, x, ERR_ERROR);
    x->state = DONE;
    x->send  = false;
    changed(me, x);
    if (gen == x->gen)
        web_progress(me, SELF(x), "load", x->total > 0, (f64)x->in.n, x->total);
    if (gen == x->gen)
        web_progress(me, SELF(x), "loadend", x->total > 0, (f64)x->in.n, x->total);
    return JS_UNDEFINED;
}

WEB_OP(XMLHttpRequest, send) {
    Xhr* x       = X;
    Web* me      = w->w;
    JSValue self = SELF(x);
    if (x->state != OPENED || x->send)
        return web_fail(w, "InvalidStateError", "The object's state must be OPENED.");
    const WVal* v = &w->a[0];
    x->body       = 0;
    if (v->has && v->kind != WT_UNDEF && !js_is_nullish(v->v) && !str_eq(x->method, S("GET")) &&
        !str_eq(x->method, S("HEAD")) && !request_body(w, x, v))
        return JS_EXCEPTION;
    x->up_listen     = false;
    WebListeners* ul = web_listeners(OP(x->upload), WI_XMLHttpRequestUpload);
    x->up_listen     = ul && ul->n;
    x->up_done       = !x->body;
    x->timed_out = x->failed = x->sync_over = false;
    x->send                                 = true;
    x->gen++;
    x->t0         = now_ms();
    x->t_progress = 0;
    Str body      = x->body ? buf_str(&((WebBody*)OP(x->body))->buf) : S("");
    if (!body.n)
        body = S("");
    u32 gen = x->gen;
    if (x->async && !announce_start(me, x, body.n))
        return JS_UNDEFINED;
    if (!headers_get(&x->head, S("accept")).p)
        headers_add(&x->head, S("Accept"), S("*/*"));
    NetFetch f      = {.method          = x->method,
                       .url             = x->gone ? S("blob:revoked") : x->url,
                       .headers         = &x->head,
                       .body            = body,
                       .mode            = MODE_CORS,
                       .cred            = x->cred ? CRED_INCLUDE : CRED_SAME_ORIGIN,
                       .force_preflight = x->up_listen && x->async && x->body,
                       .priority        = -1};
    NetCallbacks cb = {
        .ud = x, .headers = on_headers, .data = on_data, .done = on_done, .sent = on_sent};
    web_op_add(me, &x->op, self, kill);
    if (!x->async)
        return send_sync(w, x, &f, &cb);
    NetRequest* r = web_fetch(me, &f, &cb);
    x->r          = r;
    if (!r)
        web_post_task(me, refused, self, (void*)(uintptr_t)gen, 0);
    else if (x->timeout)
        arm(me, x);
    return JS_UNDEFINED;
}

WEB_GET(XMLHttpRequest, status) { return js_int(X->status); }

WEB_GET(XMLHttpRequest, statusText) {
    return web_byte_str(w->w, X->status_text.p ? X->status_text : S(""));
}

WEB_GET(XMLHttpRequest, responseURL) { return web_str(w->w, X->resp_url.p ? X->resp_url : S("")); }

WEB_OP(XMLHttpRequest, getResponseHeader) {
    if (!headers_get(&X->resp, w->a[0].s).p || str_ieq(w->a[0].s, S("set-cookie")) ||
        str_ieq(w->a[0].s, S("set-cookie2")))
        return JS_NULL;
    Buf b = {0};
    headers_get_all(&X->resp, w->a[0].s, &b);
    JSValue v = web_byte_str(w->w, b.n ? buf_str(&b) : S(""));
    buf_free(&b);
    return v;
}

/**
 * Compare header names for qsort as if they were in upper case.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_upper(const void* a, const void* b) {
    Str x = *(const Str*)a, y = *(const Str*)b;
    for (size_t i = 0; i < x.n && i < y.n; i++) {
        int p = (u8)x.p[i], q = (u8)y.p[i];
        if (p >= 'a' && p <= 'z')
            p -= 32;
        if (q >= 'a' && q <= 'z')
            q -= 32;
        if (p != q)
            return p - q;
    }
    return (x.n > y.n) - (x.n < y.n);
}

WEB_OP(XMLHttpRequest, getAllResponseHeaders) {
    VEC(Str) names = {0};
    Map seen       = {0};
    Buf out        = {0};
    for (size_t i = 0; i < X->resp.n; i++) {
        Str n = X->resp.p[i].name;
        if (str_ieq(n, S("set-cookie")) || str_ieq(n, S("set-cookie2")))
            continue;
        char* low = arena_alloc(&w->ar, n.n + 1);
        for (size_t k = 0; k < n.n; k++)
            low[k] = (char)ch_lower(n.p[k]);
        Str l = {low, n.n};
        if (map_has(&seen, l))
            continue;
        map_set(&seen, l, low);
        vec_push(&names, l);
    }
    if (names.n)
        qsort(names.p, names.n, sizeof(Str), by_upper);
    for (size_t i = 0; i < names.n; i++) {
        buf_puts(&out, names.p[i]);
        buf_puts(&out, S(": "));
        headers_get_all(&X->resp, names.p[i], &out);
        buf_puts(&out, S("\r\n"));
    }
    JSValue v = web_byte_str(w->w, out.n ? buf_str(&out) : S(""));
    buf_free(&out);
    vec_free(&names);
    map_free(&seen);
    return v;
}

WEB_OP(XMLHttpRequest, overrideMimeType) {
    if (X->state >= LOADING)
        return web_fail(w, "InvalidStateError",
                        "MimeType cannot be overridden when the state is LOADING or DONE.");
    MimeType m;
    if (!mime_parse(w->a[0].s, &m)) {
        set(&X->mime, S("application/octet-stream"));
        return JS_UNDEFINED;
    }
    Buf b = {0};
    mime_serialize(&m, &b);
    set(&X->mime, buf_str(&b));
    buf_free(&b);
    mime_free(&m);
    return JS_UNDEFINED;
}

static const char* const types[] = {"", "arraybuffer", "blob", "document", "json", "text"};

WEB_GET(XMLHttpRequest, responseType) { return web_str(w->w, str_c(types[X->rtype])); }

WEB_SET(XMLHttpRequest, responseType) {
    if (w->w->worker && w->a[0].e == WE_XMLHttpRequestResponseType_document)
        return JS_UNDEFINED;
    if (X->state >= LOADING)
        return web_fail(
            w, "InvalidStateError",
            "The response type cannot be set if the object's state is LOADING or DONE.");
    if (!w->w->worker && !X->async && X->state >= OPENED)
        return web_fail(
            w, "InvalidAccessError",
            "The response type cannot be changed for synchronous requests made from a document.");
    X->rtype = (u8)w->a[0].e;
    return JS_UNDEFINED;
}

/**
 * The MIME type to go by; free it. fallback: text/xml
 * @param x (Xhr*)
 * @param m (MimeType*)
 * @return (void)
 */
static void response_mime(Xhr* x, MimeType* m) {
    if (!headers_extract_mime(&x->resp, m))
        mime_parse(S("text/xml"), m);
}

/**
 * Get the final MIME type: the overridden one, else that of the response; caller frees it.
 * @param x (Xhr*)
 * @param m (MimeType*)
 * @return (void)
 */
static void final_mime(Xhr* x, MimeType* m) {
    if (!x->mime.p || !mime_parse(x->mime, m))
        response_mime(x, m);
}

/**
 * Return the final encoding by the charset parameters, NULL if there is none.
 * @param x (Xhr*)
 * @return (const char*)
 */
static const char* final_charset(Xhr* x) {
    MimeType m;
    const char* label = NULL;
    response_mime(x, &m);
    Str c = mime_param(&m, S("charset"));
    if (c.p)
        label = enc_for_label(c);
    mime_free(&m);
    if (x->mime.p && mime_parse(x->mime, &m)) {
        c = mime_param(&m, S("charset"));
        if (c.p)
            label = enc_for_label(c);
        mime_free(&m);
    }
    return label;
}

/**
 * Return the encoding that a byte order mark tells, or NULL.
 * @param s (Str)
 * @return (const char*)
 */
static const char* bom(Str s) {
    if (s.n >= 3 && !memcmp(s.p, "\xEF\xBB\xBF", 3))
        return "UTF-8";
    if (s.n >= 2 && !memcmp(s.p, "\xFE\xFF", 2))
        return "UTF-16BE";
    if (s.n >= 2 && !memcmp(s.p, "\xFF\xFE", 2))
        return "UTF-16LE";
    return NULL;
}

/**
 * Return the text received so far; the decoder goes on where it stopped.
 * @param w (Web*)
 * @param x (Xhr*)
 * @return (JSValue)
 */
static JSValue text_of(Web* w, Xhr* x) {
    if (!x->in.n)
        return web_str(w, S(""));
    Str in   = buf_str(&x->in);
    bool end = x->state == DONE;
    if (!x->dec && !x->text_flushed) {
        if (in.n < 3 && !end)
            return web_str(w, S(""));
        const char* e = bom(in);
        if (!e)
            e = final_charset(x);
        if (!e && !x->rtype) {
            MimeType m;
            final_mime(x, &m);
            if (mime_is_xml(m.essence))
                e = enc_sniff_xml(in, S(""));
            mime_free(&m);
        }
        x->dec = enc_decoder_new(e ? e : "UTF-8", false, false);
    }
    if (x->dec && (x->fed < in.n || end)) {
        enc_decode(x->dec, str_sub(in, x->fed, in.n), end, &x->text);
        x->fed = in.n;
        if (end) {
            enc_decoder_free(x->dec);
            x->dec          = NULL;
            x->text_flushed = true;
        }
    }
    return web_str(w, x->text.n ? buf_str(&x->text) : S(""));
}

WEB_GET(XMLHttpRequest, responseText) {
    if (X->rtype != WE_XMLHttpRequestResponseType_empty &&
        X->rtype != WE_XMLHttpRequestResponseType_text)
        return web_fail(w, "InvalidStateError",
                        "The value is only accessible if the object's 'responseType' is '' or "
                        "'text' (was '%s').",
                        types[X->rtype]);
    return X->state < LOADING ? web_str(w->w, S("")) : text_of(w->w, X);
}

/**
 * Return the response as a document, made once; null if it is no document.
 * @param w (Web*)
 * @param x (Xhr*)
 * @return (JSValue)
 */
static JSValue document_of(Web* w, Xhr* x) {
    if (x->xml_made)
        return x->xml;
    x->xml_made = true;
    x->xml      = JS_NULL;
    if (!w->doc || !x->in.n)
        return JS_NULL;
    MimeType m;
    final_mime(x, &m);
    bool html = mime_is_html(m.essence), xml = mime_is_xml(m.essence);
    Str essence = {0};
    set(&essence, m.essence);
    mime_free(&m);
    if ((!html && !xml) || (html && !x->rtype)) {
        free((char*)essence.p);
        return JS_NULL;
    }
    Str in = buf_str(&x->in), err = {0};
    const char* e = bom(in);
    if (!e)
        e = final_charset(x);
    if (!e)
        e = html ? enc_sniff_html(in, S("")) : enc_sniff_xml(in, S(""));
    Buf t         = {0};
    EncDecoder* d = enc_decoder_new(e, false, false);
    enc_decode(d, in, true, &t);
    enc_decoder_free(d);
    Document* doc = web_doc_new(w, html);
    set(&doc->content_type, essence);
    set(&doc->url, x->resp_url.p ? x->resp_url : x->url);
    doc->is_xhtml              = str_eq(essence, S("application/xhtml+xml"));
    doc->no_declarative_shadow = true;
    set(&doc->encoding, str_c(e));
    bool ok = true;
    if (html)
        html_parse(doc, t.n ? buf_str(&t) : S(""), false);
    else
        ok = xml_parse(doc, t.n ? buf_str(&t) : S(""), &err);
    web_update_base(doc);
    free((char*)err.p);
    free((char*)essence.p);
    buf_free(&t);
    JSValue v     = web_wrap_node(w, &doc->n);
    return x->xml = ok ? v : JS_NULL;
}

WEB_GET(XMLHttpRequest, responseXML) {
    if (X->rtype != WE_XMLHttpRequestResponseType_empty &&
        X->rtype != WE_XMLHttpRequestResponseType_document)
        return web_fail(w, "InvalidStateError",
                        "The value is only accessible if the object's 'responseType' is '' or "
                        "'document' (was '%s').",
                        types[X->rtype]);
    return X->state != DONE || X->failed ? JS_NULL : document_of(w->w, X);
}

WEB_GET(XMLHttpRequest, response) {
    Xhr* x  = X;
    Web* me = w->w;
    if (x->rtype == WE_XMLHttpRequestResponseType_empty ||
        x->rtype == WE_XMLHttpRequestResponseType_text)
        return x->state < LOADING ? web_str(me, S("")) : text_of(me, x);
    if (x->state != DONE || x->failed)
        return JS_NULL;
    if (x->rtype == WE_XMLHttpRequestResponseType_document)
        return document_of(me, x);
    if (x->out_made)
        return x->out;
    Str in = x->in.n ? buf_str(&x->in) : S("");
    JSValue v;
    Buf t = {0};
    switch (x->rtype) {
    case WE_XMLHttpRequestResponseType_arraybuffer:
        v = js_arraybuffer(w->cx, in.p, in.n);
        break;
    case WE_XMLHttpRequestResponseType_blob: {
        MimeType m;
        Buf ty = {0};
        final_mime(x, &m);
        mime_serialize(&m, &ty);
        mime_free(&m);
        buf_puts(&t, in);
        v = web_blob_typed(me, &t, buf_str(&ty));
        t = (Buf){0};
        buf_free(&ty);
        break;
    }
    default:
        web_decode_utf8(in, &t);
        v = js_json_parse(w->cx, t.n ? buf_str(&t) : S(""));
        break;
    }
    buf_free(&t);
    if (js_is_exception(v)) {
        web_take(me);
        v = JS_NULL;
    }
    x->out_made   = true;
    return x->out = v;
}
