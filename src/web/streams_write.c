#include "streams.h"

/**
 * Mark everything that a WritableStream holds.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
void web_ws_trace(JSTracer* t, void* p) {
    WS* s = p;
    js_trace(t, s->error);
    js_trace(t, s->writer);
    js_trace(t, s->ctl);
    js_trace(t, s->in_write);
    js_trace(t, s->close_req);
    js_trace(t, s->in_close);
    js_trace(t, s->abort_promise);
    js_trace(t, s->abort_reason);
    js_trace(t, s->of);
    for (size_t i = 0; i < s->reqs.n; i++)
        js_trace(t, s->reqs.p[i]);
}

/**
 * Free the write request list of a dead WritableStream.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
void web_ws_free(JSRuntime* rt, void* p) { vec_free(&((WS*)p)->reqs); }

/**
 * Mark the stream and the promises of a writer.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void ww_trace(JSTracer* t, void* p) {
    WW* x = p;
    js_trace(t, x->stream);
    js_trace(t, x->closed);
    js_trace(t, x->ready);
}

/**
 * Mark everything that a writable stream controller holds.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void wc_trace(JSTracer* t, void* p) {
    WC* c = p;
    js_trace(t, c->stream);
    js_trace(t, c->signal);
    js_trace(t, c->size);
    algo_trace(t, &c->write);
    algo_trace(t, &c->close);
    algo_trace(t, &c->abort);
    queue_trace(t, &c->q);
}

/**
 * Free the queue of a dead controller.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void wc_free(JSRuntime* rt, void* p) { queue_free(&((WC*)p)->q); }

WEB_CLASS(WritableStream, .trace = web_ws_trace, .finalize = web_ws_free,
          .transfer = web_writable_transfer);
WEB_CLASS(WritableStreamDefaultWriter, .trace = ww_trace);
WEB_CLASS(WritableStreamDefaultController, .trace = wc_trace, .finalize = wc_free);

/**
 * Return true if close was requested or is running.
 * @param s (const WS*)
 * @return (bool)
 */
bool ws_closing(const WS* s) { return s->close_req || s->in_close; }

/**
 * Resolve or reject the promise in the slot, if any, and empty the slot.
 * @param w (Web*)
 * @param slot (JSValue*)
 * @param ok (bool)
 * @param v (JSValue)
 * @return (void)
 */
static void settle(Web* w, JSValue* slot, bool ok, JSValue v) {
    JSValue p = *slot;
    *slot     = 0;
    if (!p)
        return;
    if (ok)
        js_resolve(w->cx, p, v);
    else
        js_reject(w->cx, p, v);
}

/**
 * Reject *p, or replace it by a rejected promise if it was settled; marks it as handled.
 * @param w (Web*)
 * @param p (JSValue*)
 * @param e (JSValue)
 * @return (void)
 */
static void ensure_rejected(Web* w, JSValue* p, JSValue e) {
    if (pending(*p))
        js_reject(w->cx, *p, e);
    else
        *p = web_rejected(w, e);
    web_handled(w, *p);
}

/**
 * RejectCloseAndClosedPromiseIfNeeded: reject them with the stored error.
 * @param w (Web*)
 * @param s (WS*)
 * @return (void)
 */
static void reject_closed(Web* w, WS* s) {
    settle(w, &s->close_req, false, s->error);
    if (s->writer) {
        WW* x = ww_of(s->writer);
        if (pending(x->closed))
            js_reject(w->cx, x->closed, s->error);
        web_handled(w, x->closed);
    }
}

/**
 * Drop the algorithms, so that nothing keeps the sink alive.
 * @param c (WC*)
 * @return (void)
 */
static void wc_clear(WC* c) {
    c->write = c->close = c->abort = (StreamAlgo){0};
    c->size                        = 0;
    c->cleared                     = true;
}

/**
 * Step after abort(): resolve the abort promise.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue abort_done(Web* w, JSValue sv, JSValue v) {
    WS* s = ws_of(sv);
    settle(w, &s->abort_promise, true, JS_UNDEFINED);
    reject_closed(w, s);
    return JS_UNDEFINED;
}

/**
 * Step after a failed abort(): reject the abort promise.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue abort_failed(Web* w, JSValue sv, JSValue e) {
    WS* s = ws_of(sv);
    settle(w, &s->abort_promise, false, e);
    reject_closed(w, s);
    return JS_UNDEFINED;
}

/**
 * Go from erroring to errored: reject the waiting writes and run the abort algorithm.
 * @param w (Web*)
 * @param sv (JSValue)
 * @return (void)
 */
static void finish_erroring(Web* w, JSValue sv) {
    WS* s    = ws_of(sv);
    s->state = ST_ERRORED;
    WC* c    = wc_of(s->ctl);
    queue_reset(&c->q);
    for (size_t i = 0; i < s->reqs.n; i++)
        js_reject(w->cx, s->reqs.p[i], s->error);
    s->reqs.n = 0;
    if (!s->abort_promise) {
        reject_closed(w, s);
        return;
    }
    JSValue reason  = s->abort_reason;
    s->abort_reason = 0;
    if (s->abort_erroring) {
        settle(w, &s->abort_promise, false, s->error);
        reject_closed(w, s);
        return;
    }
    StreamAlgo a = c->abort;

    JSValue r = algo_promise(w, &a, 1, &reason);
    HOLD(a.fn);
    HOLD(a.self);
    wc_clear(c);
    web_react(w, r, abort_done, abort_failed, sv);
}

/**
 * Go to the erroring state; it ends at once if no write or close is running.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param reason (JSValue)
 * @return (void)
 */
static void start_erroring(Web* w, JSValue sv, JSValue reason) {
    WS* s    = ws_of(sv);
    s->state = ST_ERRORING;
    s->error = reason;
    if (s->writer)
        ensure_rejected(w, &ww_of(s->writer)->ready, reason);
    if (!s->in_write && !s->in_close && wc_of(s->ctl)->started)
        finish_erroring(w, sv);
}

/**
 * React to a failed write, close or start of the sink.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void deal_with_rejection(Web* w, JSValue sv, JSValue e) {
    if (ws_of(sv)->state == ST_OPEN)
        start_erroring(w, sv, e);
    else
        finish_erroring(w, sv);
}

/**
 * Set the backpressure and renew or resolve the ready promise of the writer.
 * @param w (Web*)
 * @param s (WS*)
 * @param bp (bool)
 * @return (void)
 */
static void set_backpressure(Web* w, WS* s, bool bp) {
    if (s->writer && bp != s->backpressure) {
        WW* x = ww_of(s->writer);
        if (bp)
            x->ready = js_promise_new(w->cx);
        else
            js_resolve(w->cx, x->ready, JS_UNDEFINED);
    }
    s->backpressure = bp;
}

/**
 * WritableStreamAbort: return the abort promise, resolved if the stream has ended.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param reason (JSValue)
 * @return (JSValue)
 */
JSValue ws_abort(Web* w, JSValue sv, JSValue reason) {
    WS* s = ws_of(sv);
    if (s->state == ST_CLOSED || s->state == ST_ERRORED)
        return web_resolved(w, JS_UNDEFINED);
    WebSignal* sig = OP(wc_of(s->ctl)->signal);
    web_signal_abort(sig, reason);
    if (s->state == ST_CLOSED || s->state == ST_ERRORED)
        return web_resolved(w, JS_UNDEFINED);
    if (s->abort_promise)
        return s->abort_promise;
    bool was          = s->state == ST_ERRORING;
    JSValue p         = js_promise_new(w->cx);
    s->abort_promise  = p;
    s->abort_reason   = was ? JS_UNDEFINED : reason;
    s->abort_erroring = was;
    if (!was)
        start_erroring(w, sv, reason);
    return p;
}

static void wc_advance(Web* w, JSValue cv);

/**
 * WritableStreamClose: queue the close and return its promise.
 * @param w (Web*)
 * @param sv (JSValue)
 * @return (JSValue)
 */
static JSValue wstream_close(Web* w, JSValue sv) {
    WS* s = ws_of(sv);
    if (s->state == ST_CLOSED || s->state == ST_ERRORED)
        return web_rejected(w, web_type_exception(w, "Cannot close a %s writable stream",
                                                  s->state == ST_CLOSED ? "CLOSED" : "ERRORED"));
    JSValue p    = js_promise_new(w->cx);
    s->close_req = p;
    if (s->writer && s->backpressure && s->state == ST_OPEN)
        js_resolve(w->cx, ww_of(s->writer)->ready, JS_UNDEFINED);
    WC* c = wc_of(s->ctl);
    vec_push(&c->q.q, (QItem){.v = JS_EMPTY});
    wc_advance(w, s->ctl);
    return p;
}

/**
 * Return the high water mark minus the queued size.
 * @param c (const WC*)
 * @return (f64)
 */
static f64 wc_desired(const WC* c) { return c->hwm - c->q.total; }

/**
 * Start erroring the stream with e if it is still writable.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
void wc_error_if_needed(Web* w, JSValue cv, JSValue e) {
    WC* c = wc_of(cv);
    if (ws_of(c->stream)->state == ST_OPEN) {
        JSValue s = c->stream;
        wc_clear(c);
        start_erroring(w, s, e);
    }
}

/**
 * Step after a write: resolve its promise and go on with the queue.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue wrote(Web* w, JSValue cv, JSValue v) {
    WC* c = wc_of(cv);
    WS* s = ws_of(c->stream);
    settle(w, &s->in_write, true, JS_UNDEFINED);
    if (queue_n(&c->q))
        queue_take(&c->q);
    if (!ws_closing(s) && s->state == ST_OPEN)
        set_backpressure(w, s, wc_desired(c) <= 0);
    wc_advance(w, cv);
    return JS_UNDEFINED;
}

/**
 * Step after a failed write: reject its promise and error the stream.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue write_failed(Web* w, JSValue cv, JSValue e) {
    WC* c = wc_of(cv);
    WS* s = ws_of(c->stream);
    if (s->state == ST_OPEN)
        wc_clear(c);
    settle(w, &s->in_write, false, e);
    deal_with_rejection(w, c->stream, e);
    return JS_UNDEFINED;
}

/**
 * Step after close(): the stream is closed, even if an abort was waiting.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue closed(Web* w, JSValue cv, JSValue v) {
    WS* s = ws_of(wc_of(cv)->stream);
    settle(w, &s->in_close, true, JS_UNDEFINED);
    if (s->state == ST_ERRORING) {
        s->error = 0;
        settle(w, &s->abort_promise, true, JS_UNDEFINED);
        s->abort_reason = 0;
    }
    s->state = ST_CLOSED;
    if (s->writer)
        js_resolve(w->cx, ww_of(s->writer)->closed, JS_UNDEFINED);
    return JS_UNDEFINED;
}

/**
 * Step after a failed close(): reject the close and abort promises.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue close_failed(Web* w, JSValue cv, JSValue e) {
    JSValue sv = wc_of(cv)->stream;
    WS* s      = ws_of(sv);
    settle(w, &s->in_close, false, e);
    settle(w, &s->abort_promise, false, e);
    s->abort_reason = 0;
    deal_with_rejection(w, sv, e);
    return JS_UNDEFINED;
}

/**
 * Start the next queued write or close if none is running.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (void)
 */
static void wc_advance(Web* w, JSValue cv) {
    WC* c = wc_of(cv);
    WS* s = ws_of(c->stream);
    if (!c->started || s->in_write)
        return;
    if (s->state == ST_ERRORING) {
        finish_erroring(w, c->stream);
        return;
    }
    if (!queue_n(&c->q))
        return;
    JSValue chunk = c->q.q.p[c->q.head].v;
    if (!chunk) {
        s->in_close  = s->close_req;
        s->close_req = 0;
        queue_take(&c->q);
        JSValue p = algo_promise(w, &c->close, 0, NULL);
        wc_clear(c);
        web_react(w, p, closed, close_failed, cv);
        return;
    }
    s->in_write = s->reqs.p[0];
    vec_remove(&s->reqs, 0);
    JSValue a[2] = {chunk, cv};
    web_react(w, algo_promise(w, &c->write, 2, a), wrote, write_failed, cv);
}

/**
 * Return the size of a chunk; if the size function fails, start erroring and return 1.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param chunk (JSValue)
 * @return (f64)
 */
static f64 wc_chunk_size(Web* w, JSValue cv, JSValue chunk) {
    WC* c = wc_of(cv);
    f64 d = 1;
    if (!c->size)
        return 1;
    JSValue r = js_call(w->cx, c->size, JS_UNDEFINED, 1, &chunk);
    if (!js_is_exception(r) && js_to_number(w->cx, r, &d))
        return d;
    wc_error_if_needed(w, cv, web_take(w));
    return 1;
}

/**
 * Queue a chunk and start writing it if possible.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param chunk (JSValue)
 * @param size (f64)
 * @return (void)
 */
static void wc_write(Web* w, JSValue cv, JSValue chunk, f64 size) {
    WC* c = wc_of(cv);
    WS* s = ws_of(c->stream);
    if (!queue_put(w, &c->q, chunk, size)) {
        wc_error_if_needed(w, cv, web_take(w));
        return;
    }
    if (!ws_closing(s) && s->state == ST_OPEN)
        set_backpressure(w, s, wc_desired(c) <= 0);
    wc_advance(w, cv);
}

/**
 * Step after start(): the controller may write from now on.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue wc_started(Web* w, JSValue cv, JSValue v) {
    wc_of(cv)->started = true;
    wc_advance(w, cv);
    return JS_UNDEFINED;
}

/**
 * Step after a failed start(): error the stream.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue wc_start_failed(Web* w, JSValue cv, JSValue e) {
    wc_of(cv)->started = true;
    deal_with_rejection(w, wc_of(cv)->stream, e);
    return JS_UNDEFINED;
}

/**
 * Give the stream a new controller and call start; false = start threw.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param start (StreamAlgo)
 * @param write (StreamAlgo)
 * @param close (StreamAlgo)
 * @param abort (StreamAlgo)
 * @param hwm (f64)
 * @param size (JSValue)
 * @return (bool)
 */
static bool wc_setup(Web* w, JSValue sv, StreamAlgo start, StreamAlgo write, StreamAlgo close,
                     StreamAlgo abort, f64 hwm, JSValue size) {
    WC* c                   = web_obj_new(w, WI_WritableStreamDefaultController, sizeof *c);
    JSValue cv              = c->o.self;
    c->stream               = sv;
    c->hwm                  = hwm;
    c->size                 = size;
    c->write                = write;
    c->close                = close;
    c->abort                = abort;
    ws_of(sv)->ctl          = cv;
    c->signal               = SELF(web_signal_new(w));
    ws_of(sv)->backpressure = wc_desired(c) <= 0;
    JSValue r               = algo_call(w, &start, 1, &cv);
    if (js_is_exception(r))
        return false;
    web_react(w, web_resolved(w, r), wc_started, wc_start_failed, cv);
    return true;
}

/**
 * Create a stream from algorithms; start is a C algorithm that cannot throw.
 * @param w (Web*)
 * @param start (StreamAlgo)
 * @param write (StreamAlgo)
 * @param close (StreamAlgo)
 * @param abort (StreamAlgo)
 * @param hwm (f64)
 * @param size (JSValue)
 * @return (JSValue)
 */
JSValue ws_create(Web* w, StreamAlgo start, StreamAlgo write, StreamAlgo close, StreamAlgo abort,
                  f64 hwm, JSValue size) {
    JSValue s = SELF(web_obj_new(w, WI_WritableStream, sizeof(WS)));
    wc_setup(w, s, start, write, close, abort, hwm, size);
    return s;
}

WEB_GET(WritableStreamDefaultController, signal) { return ((WC*)w->self)->signal; }

WEB_OP(WritableStreamDefaultController, error) {
    wc_error_if_needed(w->w, w->this_val, w->a[0].v);
    return JS_UNDEFINED;
}

/**
 * Lock the stream sv with the new writer x and return the writer.
 * @param w (Web*)
 * @param x (WW*)
 * @param sv (JSValue)
 * @return (JSValue)
 */
static JSValue ww_attach(Web* w, WW* x, JSValue sv) {
    WS* s     = ws_of(sv);
    x->stream = sv;
    s->writer = SELF(x);
    x->ready  = js_promise_new(w->cx);
    x->closed = js_promise_new(w->cx);
    if (s->state == ST_CLOSED)
        js_resolve(w->cx, x->closed, JS_UNDEFINED);
    if (s->state == ST_CLOSED || (s->state == ST_OPEN && (ws_closing(s) || !s->backpressure)))
        js_resolve(w->cx, x->ready, JS_UNDEFINED);
    if (s->state == ST_ERRORING || s->state == ST_ERRORED) {
        js_reject(w->cx, x->ready, s->error);
        web_handled(w, x->ready);
    }
    if (s->state == ST_ERRORED) {
        js_reject(w->cx, x->closed, s->error);
        web_handled(w, x->closed);
    }
    return SELF(x);
}

/**
 * Create a writer for the stream; throws TypeError if it is locked.
 * @param w (Web*)
 * @param sv (JSValue)
 * @return (JSValue)
 */
JSValue ww_acquire(Web* w, JSValue sv) {
    if (ws_of(sv)->writer || ws_of(sv)->detached)
        return js_throw_error(w->cx, JS_TYPE_ERROR,
                              "Cannot create writer when WritableStream is locked");
    JSValue x = SELF(web_obj_new(w, WI_WritableStreamDefaultWriter, sizeof(WW)));
    return ww_attach(w, ww_of(x), sv);
}

/**
 * Release the lock of a writer; its promises are rejected.
 * @param w (Web*)
 * @param xv (JSValue)
 * @return (void)
 */
void ww_release(Web* w, JSValue xv) {
    WW* x     = ww_of(xv);
    JSValue e = web_type_exception(w, "This writable stream writer has been released and cannot be "
                                      "used to monitor the stream's state");
    ensure_rejected(w, &x->ready, e);
    ensure_rejected(w, &x->closed, e);
    ws_of(x->stream)->writer = 0;
    x->stream                = 0;
}

/**
 * Write a chunk through a writer; the promise settles when the sink has taken it.
 * @param w (Web*)
 * @param xv (JSValue)
 * @param chunk (JSValue)
 * @return (JSValue)
 */
JSValue ww_write(Web* w, JSValue xv, JSValue chunk) {
    WW* x      = ww_of(xv);
    JSValue sv = x->stream;
    WS* s      = ws_of(sv);
    f64 size   = wc_chunk_size(w, s->ctl, chunk);
    if (x->stream != sv)
        return web_rejected(
            w,
            web_type_exception(
                w, "This writable stream writer has been released and cannot be used to write to"));
    if (s->state == ST_ERRORED)
        return web_rejected(w, s->error);
    if (ws_closing(s) || s->state == ST_CLOSED)
        return web_rejected(w, web_type_exception(w, "Cannot write to a %s writable stream",
                                                  s->state == ST_CLOSED ? "CLOSED" : "CLOSING"));
    if (s->state == ST_ERRORING)
        return web_rejected(w, s->error);
    JSValue p = js_promise_new(w->cx);
    vec_push(&s->reqs, p);
    wc_write(w, s->ctl, chunk, size);
    return p;
}

/**
 * Close the stream for a pipe: an already closed one is no error.
 * @param w (Web*)
 * @param xv (JSValue)
 * @return (JSValue)
 */
JSValue ww_close_propagate(Web* w, JSValue xv) {
    JSValue sv = ww_of(xv)->stream;
    WS* s      = ws_of(sv);
    if (ws_closing(s) || s->state == ST_CLOSED)
        return web_resolved(w, JS_UNDEFINED);
    if (s->state == ST_ERRORED)
        return web_rejected(w, s->error);
    return wstream_close(w, sv);
}

/**
 * Return the desired size of the stream; *null is set if it is errored or erroring.
 * @param x (WW*)
 * @param null (bool*)
 * @return (f64)
 */
f64 ww_desired(WW* x, bool* null) {
    WS* s = ws_of(x->stream);
    *null = s->state == ST_ERRORED || s->state == ST_ERRORING;
    return s->state == ST_OPEN ? wc_desired(wc_of(s->ctl)) : 0;
}

#define WRITER ((WW*)w->self)

WEB_CTOR(WritableStreamDefaultWriter) {
    WS* s = ws_of(w->a[0].v);
    if (s->writer || s->detached)
        return web_type_error(w, "Cannot create writer when WritableStream is locked");
    WW* x = web_obj_new_ctor(w, sizeof *x);
    return x ? ww_attach(w->w, x, w->a[0].v) : JS_EXCEPTION;
}

WEB_GET(WritableStreamDefaultWriter, closed) { return WRITER->closed; }

WEB_GET(WritableStreamDefaultWriter, ready) { return WRITER->ready; }

WEB_GET(WritableStreamDefaultWriter, desiredSize) {
    if (!WRITER->stream)
        return web_type_error(w, "This writable stream writer has been released and cannot be used "
                                 "to get the desiredSize");
    bool n;
    f64 d = ww_desired(WRITER, &n);
    return n ? JS_NULL : js_number(d);
}

/**
 * Throw the TypeError for a writer without a stream.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue released(WCall* w) {
    return web_type_error(
        w, "This writable stream writer has been released and cannot be used to write to");
}

WEB_OP(WritableStreamDefaultWriter, abort) {
    return WRITER->stream ? ws_abort(w->w, WRITER->stream, w->a[0].v) : released(w);
}

WEB_OP(WritableStreamDefaultWriter, close) {
    if (!WRITER->stream)
        return released(w);
    if (ws_closing(ws_of(WRITER->stream)))
        return web_type_error(w, "Cannot close an already-closing stream");
    return wstream_close(w->w, WRITER->stream);
}

WEB_OP(WritableStreamDefaultWriter, releaseLock) {
    if (WRITER->stream)
        ww_release(w->w, w->this_val);
    return JS_UNDEFINED;
}

WEB_OP(WritableStreamDefaultWriter, write) {
    return WRITER->stream ? ww_write(w->w, w->this_val, w->a[0].v) : released(w);
}

WEB_CTOR(WritableStream) {
    JSValue sink = w->a[0].has ? w->a[0].v : JS_UNDEFINED;
    StreamAlgo start, write, close, abort;
    if (!algo_get(w, sink, "abort", &abort) || !algo_get(w, sink, "close", &close) ||
        !algo_get(w, sink, "start", &start))
        return JS_EXCEPTION;
    if (js_is_object(sink)) {
        JSValue t = js_get(w->cx, sink, S("type"));
        if (js_is_exception(t))
            return t;
        if (!js_is_undefined(t))
            return web_range_error(w, "Invalid type is specified");
    }
    if (!algo_get(w, sink, "write", &write))
        return JS_EXCEPTION;
    f64 hwm;
    JSValue size;
    if (!strategy(w, &w->a[1], 1, &hwm, &size))
        return JS_EXCEPTION;
    WS* s = web_obj_new_ctor(w, sizeof *s);
    if (!s)
        return JS_EXCEPTION;
    JSValue sv = s->o.self;
    return wc_setup(w->w, sv, start, write, close, abort, hwm, size) ? sv : JS_EXCEPTION;
}

#define WSTREAM ((WS*)w->self)

WEB_GET(WritableStream, locked) { return js_bool(WSTREAM->writer || WSTREAM->detached); }

WEB_OP(WritableStream, abort) {
    return WSTREAM->writer || WSTREAM->detached ? web_type_error(w, "Cannot abort a locked stream")
                                                : ws_abort(w->w, w->this_val, w->a[0].v);
}

WEB_OP(WritableStream, close) {
    if (WSTREAM->writer || WSTREAM->detached)
        return web_type_error(w, "Cannot close a locked stream");
    if (ws_closing(WSTREAM))
        return web_type_error(w, "Cannot close an already-closing stream");
    return wstream_close(w->w, w->this_val);
}

WEB_OP(WritableStream, getWriter) {
    return WSTREAM->writer || WSTREAM->detached
               ? web_type_error(w, "Cannot create writer when WritableStream is locked")
               : ww_acquire(w->w, w->this_val);
}

/**
 * Mark both sides, the controller and the backpressure promise of a TransformStream.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void ts_trace(JSTracer* t, void* p) {
    TS* s = p;
    js_trace(t, s->readable);
    js_trace(t, s->writable);
    js_trace(t, s->ctl);
    js_trace(t, s->change);
}

/**
 * Mark the stream, algorithms and finish promise of a transform controller.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void tc_trace(JSTracer* t, void* p) {
    TC* c = p;
    js_trace(t, c->stream);
    js_trace(t, c->finish);
    algo_trace(t, &c->transform);
    algo_trace(t, &c->flush);
    algo_trace(t, &c->cancel);
}

JSValue web_transform_transfer(Web* to, void* self, bool check);
WEB_CLASS(TransformStream, .trace = ts_trace, .transfer = web_transform_transfer);
WEB_CLASS(TransformStreamDefaultController, .trace = tc_trace);

/**
 * Return the native TransformStream of a wrapper that is known to be one.
 * @param v (JSValue)
 * @return (TS*)
 */
static inline TS* ts_of(JSValue v) { return OP(v); }

/**
 * Return the native controller of a TransformStream.
 * @param v (JSValue)
 * @return (TC*)
 */
static inline TC* tc_of(JSValue v) { return OP(v); }

/**
 * Return the controller of the readable side.
 * @param s (TS*)
 * @return (JSValue)
 */
static JSValue ts_rc(TS* s) { return rs_of(s->readable)->ctl; }

/**
 * Return the controller of the writable side.
 * @param s (TS*)
 * @return (JSValue)
 */
static JSValue ts_wc(TS* s) { return ws_of(s->writable)->ctl; }

/**
 * Set the backpressure and resolve the promise of those who wait for a change.
 * @param w (Web*)
 * @param s (TS*)
 * @param bp (bool)
 * @return (void)
 */
static void ts_backpressure(Web* w, TS* s, bool bp) {
    if (s->change)
        js_resolve(w->cx, s->change, JS_UNDEFINED);
    s->change = js_promise_new(w->cx);
    s->bp     = bp;
}

/**
 * Drop the algorithms, so that nothing keeps the transformer alive.
 * @param c (TC*)
 * @return (void)
 */
static void tc_clear(TC* c) { c->transform = c->flush = c->cancel = (StreamAlgo){0}; }

/**
 * End the backpressure, so that a waiting write goes on.
 * @param w (Web*)
 * @param s (TS*)
 * @return (void)
 */
static void ts_unblock(Web* w, TS* s) {
    if (s->bp)
        ts_backpressure(w, s, false);
}

/**
 * Error the writable side with e and unblock a waiting write.
 * @param w (Web*)
 * @param s (TS*)
 * @param e (JSValue)
 * @return (void)
 */
static void ts_error_writable(Web* w, TS* s, JSValue e) {
    tc_clear(tc_of(s->ctl));
    wc_error_if_needed(w, ts_wc(s), e);
    ts_unblock(w, s);
}

/**
 * Error both sides with e.
 * @param w (Web*)
 * @param s (TS*)
 * @param e (JSValue)
 * @return (void)
 */
static void ts_error(Web* w, TS* s, JSValue e) {
    rc_error(w, ts_rc(s), e);
    ts_error_writable(w, s, e);
}

/**
 * Step after a failed transform(): error both sides and rethrow.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue transform_failed(Web* w, JSValue tv, JSValue e) {
    ts_error(w, ts_of(tv), e);
    return js_throw(w->cx, e);
}

/**
 * Enqueue the chunk unchanged, for a transformer without transform().
 * @param w (Web*)
 * @param cv (JSValue)
 * @param chunk (JSValue)
 * @return (JSValue)
 */
static JSValue enqueue_through(Web* w, JSValue cv, JSValue chunk) {
    return web_transform_enqueue(w, cv, chunk) ? JS_UNDEFINED : JS_EXCEPTION;
}

/**
 * Transform one chunk; the promise rejects if that fails.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @return (JSValue)
 */
static JSValue perform_transform(Web* w, JSValue tv, JSValue chunk) {
    TS* s        = ts_of(tv);
    JSValue a[2] = {chunk, s->ctl}, p;
    TC* c        = tc_of(s->ctl);
    if (!c->transform.c && !c->transform.fn) {
        JSValue r = enqueue_through(w, s->ctl, chunk);
        p = js_is_exception(r) ? web_rejected(w, web_take(w)) : web_resolved(w, JS_UNDEFINED);
    } else
        p = algo_promise(w, &c->transform, 2, a);
    return web_react(w, p, NULL, transform_failed, tv);
}

/**
 * Step after a backpressure change: transform the chunk; d is [stream, chunk].
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue unblocked(Web* w, JSValue d, JSValue v) {
    JSValue tv = js_get_index(w->cx, d, 0), chunk = js_get_index(w->cx, d, 1);
    WS* ws = ws_of(ts_of(tv)->writable);
    if (ws->state == ST_ERRORING)
        return js_throw(w->cx, ws->error);
    return perform_transform(w, tv, chunk);
}

/**
 * Step that rejects with the same reason.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue pass_error(Web* w, JSValue d, JSValue e) { return js_throw(w->cx, e); }

/**
 * Write algorithm of the writable side: transform when there is no backpressure.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @param unused (JSValue)
 * @return (JSValue)
 */
static JSValue sink_write(Web* w, JSValue tv, JSValue chunk, JSValue unused) {
    TS* s = ts_of(tv);
    if (!s->bp)
        return perform_transform(w, tv, chunk);
    JSValue d[2] = {tv, chunk};
    return web_react(w, s->change, unblocked, pass_error, js_array(w->cx, d, 2));
}

/**
 * What is left after cancel() or flush() ran: d is [stream, reason].
 * @param w (Web*)
 * @param s (TS*)
 * @param ok (bool)
 * @param e (JSValue)
 * @return (void)
 */
static void finish(Web* w, TS* s, bool ok, JSValue e) {
    JSValue p = tc_of(s->ctl)->finish;
    if (ok)
        js_resolve(w->cx, p, JS_UNDEFINED);
    else
        js_reject(w->cx, p, e);
}

/**
 * Step after cancel() for an abort: error the readable side; d is [stream, reason].
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue abort_ok(Web* w, JSValue d, JSValue v) {
    TS* s = ts_of(js_get_index(w->cx, d, 0));
    JSValue e;
    if (web_readable_errored(s->readable, &e))
        finish(w, s, false, e);
    else {
        rc_error(w, ts_rc(s), js_get_index(w->cx, d, 1));
        finish(w, s, true, 0);
    }
    return JS_UNDEFINED;
}

/**
 * Step after a failed flush() or cancel(): error the readable side; d is [stream, reason].
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue readable_failed(Web* w, JSValue d, JSValue e) {
    TS* s = ts_of(js_get_index(w->cx, d, 0));
    rc_error(w, ts_rc(s), e);
    finish(w, s, false, e);
    return JS_UNDEFINED;
}

/**
 * Step after flush(): close the readable side; d is [stream, reason].
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue flush_ok(Web* w, JSValue d, JSValue v) {
    TS* s = ts_of(js_get_index(w->cx, d, 0));
    JSValue e;
    if (web_readable_errored(s->readable, &e))
        finish(w, s, false, e);
    else {
        rc_close(w, ts_rc(s));
        finish(w, s, true, 0);
    }
    return JS_UNDEFINED;
}

/**
 * Step after cancel() for a canceled readable side: error the writable side.
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue cancel_ok(Web* w, JSValue d, JSValue v) {
    TS* s  = ts_of(js_get_index(w->cx, d, 0));
    WS* ws = ws_of(s->writable);
    if (ws->state == ST_ERRORED)
        finish(w, s, false, ws->error);
    else {
        wc_error_if_needed(w, ts_wc(s), js_get_index(w->cx, d, 1));
        ts_unblock(w, s);
        finish(w, s, true, 0);
    }
    return JS_UNDEFINED;
}

/**
 * Step after a failed cancel(): error the writable side with that failure.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue cancel_failed(Web* w, JSValue d, JSValue e) {
    TS* s = ts_of(js_get_index(w->cx, d, 0));
    wc_error_if_needed(w, ts_wc(s), e);
    ts_unblock(w, s);
    finish(w, s, false, e);
    return JS_UNDEFINED;
}

/**
 * Run flush() or cancel() once and return the shared finish promise, which ok or err settle.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param reason (JSValue)
 * @param flush (bool)
 * @param ok (WebStep)
 * @param err (WebStep)
 * @return (JSValue)
 */
static JSValue wind_up(Web* w, JSValue tv, JSValue reason, bool flush, WebStep ok, WebStep err) {
    TC* c = tc_of(ts_of(tv)->ctl);
    if (c->finish)
        return c->finish;
    JSValue fin = c->finish = js_promise_new(w->cx), cv = SELF(c);
    StreamAlgo a = flush ? c->flush : c->cancel;
    JSValue p    = algo_promise(w, &a, 1, flush ? &cv : &reason);
    HOLD(a.fn);
    HOLD(a.self);
    tc_clear(c);
    JSValue d[2] = {tv, reason};
    web_react(w, p, ok, err, js_array(w->cx, d, 2));
    return fin;
}

/**
 * Abort algorithm of the writable side.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param reason (JSValue)
 * @param unused (JSValue)
 * @return (JSValue)
 */
static JSValue sink_abort(Web* w, JSValue tv, JSValue reason, JSValue unused) {
    return wind_up(w, tv, reason, false, abort_ok, readable_failed);
}

/**
 * Close algorithm of the writable side: flush the transformer.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue sink_close(Web* w, JSValue tv, JSValue a, JSValue b) {
    return wind_up(w, tv, JS_UNDEFINED, true, flush_ok, readable_failed);
}

/**
 * Cancel algorithm of the readable side.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param reason (JSValue)
 * @param unused (JSValue)
 * @return (JSValue)
 */
static JSValue source_cancel(Web* w, JSValue tv, JSValue reason, JSValue unused) {
    return wind_up(w, tv, reason, false, cancel_ok, cancel_failed);
}

/**
 * Pull algorithm of the readable side: end the backpressure and wait for the next one.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue source_pull(Web* w, JSValue tv, JSValue a, JSValue b) {
    TS* s = ts_of(tv);
    ts_backpressure(w, s, false);
    return s->change;
}

/**
 * Start algorithm of both sides: return the start promise d.
 * @param w (Web*)
 * @param d (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue give_back(Web* w, JSValue d, JSValue a, JSValue b) { return d; }

/**
 * Create both sides and the controller of s; start is the promise that both wait for.
 * @param w (Web*)
 * @param s (TS*)
 * @param start (JSValue)
 * @param whwm (f64)
 * @param wsize (JSValue)
 * @param rhwm (f64)
 * @param rsize (JSValue)
 * @return (JSValue)
 */
static JSValue ts_init(Web* w, TS* s, JSValue start, f64 whwm, JSValue wsize, f64 rhwm,
                       JSValue rsize) {
    JSValue tv    = s->o.self;
    StreamAlgo st = {.c = give_back, .self = start};
    s->writable   = ws_create(w, st, (StreamAlgo){.c = sink_write, .self = tv},
                              (StreamAlgo){.c = sink_close, .self = tv},
                              (StreamAlgo){.c = sink_abort, .self = tv}, whwm, wsize);
    s->readable   = rs_create(w, st, (StreamAlgo){.c = source_pull, .self = tv},
                              (StreamAlgo){.c = source_cancel, .self = tv}, rhwm, rsize, false);
    ts_backpressure(w, s, true);
    TC* c     = web_obj_new(w, WI_TransformStreamDefaultController, sizeof *c);
    c->stream = tv;
    s->ctl    = c->o.self;
    return s->ctl;
}

WEB_CTOR(TransformStream) {
    JSValue src = w->a[0].has ? w->a[0].v : JS_UNDEFINED;
    StreamAlgo start, transform, flush, cancel;
    if (!algo_get(w, src, "cancel", &cancel) || !algo_get(w, src, "flush", &flush))
        return JS_EXCEPTION;
    if (js_is_object(src)) {
        JSValue t = js_get(w->cx, src, S("readableType"));
        if (js_is_exception(t))
            return t;
        if (!js_is_undefined(t))
            return web_range_error(w, "Invalid readableType was specified");
    }
    if (!algo_get(w, src, "start", &start) || !algo_get(w, src, "transform", &transform))
        return JS_EXCEPTION;
    if (js_is_object(src)) {
        JSValue t = js_get(w->cx, src, S("writableType"));
        if (js_is_exception(t))
            return t;
        if (!js_is_undefined(t))
            return web_range_error(w, "Invalid writableType was specified");
    }
    f64 rh, wh;
    JSValue rs, wsz;
    if (!strategy(w, &w->a[2], 0, &rh, &rs) || !strategy(w, &w->a[1], 1, &wh, &wsz))
        return JS_EXCEPTION;
    TS* s = web_obj_new_ctor(w, sizeof *s);
    if (!s)
        return JS_EXCEPTION;
    JSValue tv = s->o.self, begin = js_promise_new(w->w->cx),
            cv   = ts_init(w->w, s, begin, wh, wsz, rh, rs);
    TC* c        = tc_of(cv);
    c->transform = transform;
    c->flush     = flush;
    c->cancel    = cancel;
    JSValue r    = algo_call(w->w, &start, 1, &cv);
    if (js_is_exception(r))
        return r;
    js_resolve(w->w->cx, begin, r);
    return tv;
}

WEB_GET(TransformStream, readable) { return ((TS*)w->self)->readable; }

WEB_GET(TransformStream, writable) { return ((TS*)w->self)->writable; }

/**
 * Create a TransformStream from C functions that get d.
 * @param w (Web*)
 * @param transform (StreamFn)
 * @param flush (StreamFn)
 * @param cancel (StreamFn)
 * @param d (JSValue)
 * @return (JSValue)
 */
JSValue web_transform(Web* w, StreamFn transform, StreamFn flush, StreamFn cancel, JSValue d) {
    TS* s        = web_obj_new(w, WI_TransformStream, sizeof *s);
    JSValue tv   = s->o.self;
    TC* c        = tc_of(ts_init(w, s, JS_UNDEFINED, 1, 0, 0, 0));
    c->transform = (StreamAlgo){.c = transform, .self = d};
    c->flush     = (StreamAlgo){.c = flush, .self = d};
    c->cancel    = (StreamAlgo){.c = cancel, .self = d};
    return tv;
}

/**
 * Pipe readable to writable like pipeTo() without options; both must be unlocked.
 * @param w (Web*)
 * @param readable (JSValue)
 * @param writable (JSValue)
 * @return (JSValue)
 */
JSValue web_stream_pipe(Web* w, JSValue readable, JSValue writable) {
    return pipe_to(w, readable, writable, false, false, false, NULL);
}

/**
 * Return the writable or the readable side of a TransformStream.
 * @param tv (JSValue)
 * @param writable (bool)
 * @return (JSValue)
 */
JSValue web_transform_side(JSValue tv, bool writable) {
    return writable ? ts_of(tv)->writable : ts_of(tv)->readable;
}

/**
 * Enqueue a chunk on the readable side of the controller's stream; false = threw.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param chunk (JSValue)
 * @return (bool)
 */
bool web_transform_enqueue(Web* w, JSValue cv, JSValue chunk) {
    TS* s       = ts_of(tc_of(cv)->stream);
    JSValue rcv = ts_rc(s);
    if (!rc_can_enqueue(rc_of(rcv))) {
        js_throw_error(w->cx, JS_TYPE_ERROR,
                       "Cannot enqueue a chunk into a readable stream that is closed or has been "
                       "requested to be closed");
        return false;
    }
    if (!rc_enqueue(w, rcv, chunk)) {
        ts_error_writable(w, s, web_take(w));
        js_throw(w->cx, rs_of(s->readable)->error);
        return false;
    }
    if (!rc_should_pull(rc_of(rcv)) != s->bp)
        ts_backpressure(w, s, true);
    return true;
}

#define TCTL ((TC*)w->self)

WEB_GET(TransformStreamDefaultController, desiredSize) {
    bool n;
    f64 d = rc_desired(rc_of(ts_rc(ts_of(TCTL->stream))), &n);
    return n ? JS_NULL : js_number(d);
}

WEB_OP(TransformStreamDefaultController, enqueue) {
    return web_transform_enqueue(w->w, w->this_val, w->a[0].v) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_OP(TransformStreamDefaultController, error) {
    ts_error(w->w, ts_of(TCTL->stream), w->a[0].v);
    return JS_UNDEFINED;
}

WEB_OP(TransformStreamDefaultController, terminate) {
    TS* s = ts_of(TCTL->stream);
    rc_close(w->w, ts_rc(s));
    ts_error_writable(w->w, s,
                      web_type_exception(w->w, "The transform stream has been terminated"));
    return JS_UNDEFINED;
}

/**
 * Create a stream of an interface that inherits WritableStream, with a sink in C.
 * @param w (Web*)
 * @param iface (WebIfaceId)
 * @param write (StreamFn)
 * @param close (StreamFn)
 * @param abort (StreamFn)
 * @param d (JSValue) given to all three
 * @return (JSValue)
 */
JSValue web_writable_of(Web* w, WebIfaceId iface, StreamFn write, StreamFn close, StreamFn abort,
                        JSValue d) {
    JSValue s = SELF(web_obj_new(w, iface, sizeof(WS)));
    wc_setup(w, s, (StreamAlgo){0}, (StreamAlgo){.c = write, .self = d},
             (StreamAlgo){.c = close, .self = d}, (StreamAlgo){.c = abort, .self = d}, 1, 0);
    return s;
}

/**
 * Create a stream whose sink is C functions that get d; high water mark 1.
 * @param w (Web*)
 * @param write (StreamFn)
 * @param close (StreamFn)
 * @param abort (StreamFn)
 * @param d (JSValue)
 * @return (JSValue)
 */
JSValue web_writable(Web* w, StreamFn write, StreamFn close, StreamFn abort, JSValue d) {
    return web_writable_of(w, WI_WritableStream, write, close, abort, d);
}

typedef struct Strat {
    WebObj o;
    f64 hwm;
} Strat;

WEB_CLASS(ByteLengthQueuingStrategy, .trace = NULL);
WEB_CLASS(CountQueuingStrategy, .trace = NULL);

/**
 * Implement the constructors of the two queuing strategies.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue strat_new(WCall* w) {
    Strat* s = web_obj_new_ctor(w, sizeof *s);
    if (!s)
        return JS_EXCEPTION;
    s->hwm = w->a[0].dict[WD_QueuingStrategyInit_highWaterMark].d;
    return s->o.self;
}

WEB_CTOR(ByteLengthQueuingStrategy) { return strat_new(w); }

WEB_CTOR(CountQueuingStrategy) { return strat_new(w); }

WEB_GET(ByteLengthQueuingStrategy, highWaterMark) { return js_number(((Strat*)w->self)->hwm); }

WEB_GET(CountQueuingStrategy, highWaterMark) { return js_number(((Strat*)w->self)->hwm); }

/**
 * The size() of the strategies: 1 for magic 1, else the byteLength of the chunk.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue size_fn(JSCall* c) {
    return c->magic ? js_int(1) : js_get(c->cx, js_argn(c, 0), S("byteLength"));
}

/**
 * Return the size function of the realm, one for each strategy.
 * @param w (Web*)
 * @param count (int)
 * @return (JSValue)
 */
static JSValue the_size_fn(Web* w, int count) {
    static const char key[2];
    JSValue* s = web_same(w, w, WI_Window, &key[count]);
    if (!*s) {
        JSValue f = js_function(w->cx, S("size"), size_fn, count ? 0 : 1, count, NULL);
        s         = web_same(w, w, WI_Window, &key[count]);
        *s        = f;
    }
    return *s;
}

WEB_GET(ByteLengthQueuingStrategy, size) { return the_size_fn(w->w, 0); }

WEB_GET(CountQueuingStrategy, size) { return the_size_fn(w->w, 1); }

typedef struct Pipe {
    WebState s;
    JSValue src, dst, reader, writer, promise, write, signal;
    u32 sig;
    bool no_close, no_abort, no_cancel, down;
    u8 action;
    bool is_error;
    JSValue error;
    int left;
    JSValue act_promise;
} Pipe;

enum { ACT_NONE, ACT_ABORT, ACT_CANCEL, ACT_CLOSE, ACT_SIGNAL };

/**
 * Return the native state behind the self value of a pipe.
 * @param v (JSValue)
 * @return (Pipe*)
 */
static inline Pipe* pipe_of(JSValue v) { return OP(v); }

/**
 * Mark both ends, the promises and the signal of a pipe.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void pipe_trace(JSTracer* t, void* p) {
    Pipe* x = p;
    js_trace(t, x->src);
    js_trace(t, x->dst);
    js_trace(t, x->reader);
    js_trace(t, x->writer);
    js_trace(t, x->promise);
    js_trace(t, x->write);
    js_trace(t, x->signal);
    js_trace(t, x->error);
    js_trace(t, x->act_promise);
}

/**
 * Release both locks and settle the promise of the pipe.
 * @param w (Web*)
 * @param p (Pipe*)
 * @param err (bool)
 * @param e (JSValue)
 * @return (void)
 */
static void pipe_finalize(Web* w, Pipe* p, bool err, JSValue e) {
    ww_release(w, p->writer);
    rd_release(w, p->reader);
    if (p->signal)
        web_signal_remove(OP(p->signal), p->sig);
    if (err)
        js_reject(w->cx, p->promise, e);
    else
        js_resolve(w->cx, p->promise, JS_UNDEFINED);
}

/**
 * Step after the shutdown action: finalize with the error of the pipe, if any.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue acted(Web* w, JSValue pv, JSValue v) {
    Pipe* p = pipe_of(pv);
    pipe_finalize(w, p, p->is_error, p->error);
    return JS_UNDEFINED;
}

/**
 * Step after a failed shutdown action: finalize with that error.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue act_failed(Web* w, JSValue pv, JSValue e) {
    pipe_finalize(w, pipe_of(pv), true, e);
    return JS_UNDEFINED;
}

/**
 * Step: one part of the signal action ended; the last one resolves it.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue part_done(Web* w, JSValue pv, JSValue v) {
    Pipe* p = pipe_of(pv);
    if (!--p->left)
        js_resolve(w->cx, p->act_promise, JS_UNDEFINED);
    return JS_UNDEFINED;
}

/**
 * Step: a part of the signal action failed.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue part_failed(Web* w, JSValue pv, JSValue e) {
    js_reject(w->cx, pipe_of(pv)->act_promise, e);
    return JS_UNDEFINED;
}

/**
 * Run the shutdown action once all writes are done, then finalize.
 * @param w (Web*)
 * @param pv (JSValue)
 * @return (void)
 */
static void pipe_rest(Web* w, JSValue pv) {
    Pipe* p   = pipe_of(pv);
    JSValue r = 0;
    switch (p->action) {
    case ACT_NONE:
        pipe_finalize(w, p, p->is_error, p->error);
        return;
    case ACT_ABORT:
        r = ws_abort(w, p->dst, p->error);
        break;
    case ACT_CANCEL:
        r = rs_cancel(w, p->src, p->error);
        break;
    case ACT_CLOSE:
        r = ww_close_propagate(w, p->writer);
        break;
    case ACT_SIGNAL: {
        r = p->act_promise = js_promise_new(w->cx);
        p->left            = 1;
        JSValue a =
            p->no_abort || ws_of(p->dst)->state != ST_OPEN ? 0 : ws_abort(w, p->dst, p->error);
        JSValue b =
            p->no_cancel || rs_of(p->src)->state != ST_OPEN ? 0 : rs_cancel(w, p->src, p->error);
        if (a) {
            p->left++;
            web_react(w, a, part_done, part_failed, pv);
        }
        if (b) {
            p->left++;
            web_react(w, b, part_done, part_failed, pv);
        }
        part_done(w, pv, 0);
        break;
    }
    }
    web_react(w, r, acted, act_failed, pv);
}

/**
 * Step: go on with the shutdown unless there was a newer write; d is [pipe, that write].
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue writes_done(Web* w, JSValue d, JSValue v) {
    JSValue pv = js_get_index(w->cx, d, 0);
    Pipe* p    = pipe_of(pv);
    if (p->write != js_get_index(w->cx, d, 1)) {
        JSValue n[2] = {pv, p->write};
        web_react(w, p->write, writes_done, NULL, js_array(w->cx, n, 2));
        return JS_UNDEFINED;
    }
    pipe_rest(w, pv);
    return JS_UNDEFINED;
}

/**
 * Shut the pipe down once: wait for the writes, run the action, finalize.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param action (u8)
 * @param is_error (bool)
 * @param error (JSValue)
 * @return (void)
 */
static void pipe_down(Web* w, JSValue pv, u8 action, bool is_error, JSValue error) {
    Pipe* p = pipe_of(pv);
    if (p->down)
        return;
    p->down     = true;
    p->action   = action;
    p->is_error = is_error;
    p->error    = error;
    WS* d       = ws_of(p->dst);
    if (d->state == ST_OPEN && !ws_closing(d)) {
        JSValue n[2] = {pv, p->write};
        web_react(w, p->write, writes_done, NULL, js_array(w->cx, n, 2));
    } else
        pipe_rest(w, pv);
}

/**
 * Step: the source errored; abort the destination unless preventAbort.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue src_errored(Web* w, JSValue pv, JSValue e) {
    Pipe* p = pipe_of(pv);
    pipe_down(w, pv, p->no_abort ? ACT_NONE : ACT_ABORT, true, e);
    return JS_UNDEFINED;
}

/**
 * Step: the source closed; close the destination unless preventClose.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue src_closed(Web* w, JSValue pv, JSValue v) {
    Pipe* p = pipe_of(pv);
    pipe_down(w, pv, p->no_close ? ACT_NONE : ACT_CLOSE, false, 0);
    return JS_UNDEFINED;
}

/**
 * Step: the destination errored or closed; cancel the source unless preventCancel.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue dst_errored(Web* w, JSValue pv, JSValue e) {
    Pipe* p = pipe_of(pv);
    pipe_down(w, pv, p->no_cancel ? ACT_NONE : ACT_CANCEL, true, e);
    return JS_UNDEFINED;
}

static JSValue pipe_step(Web* w, JSValue pv, JSValue v);

/**
 * Step that fulfills with undefined.
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue to_nothing(Web* w, JSValue d, JSValue v) { return JS_UNDEFINED; }

/**
 * Read the next chunk when the writer is ready.
 * @param w (Web*)
 * @param pv (JSValue)
 * @return (void)
 */
static void pipe_loop(Web* w, JSValue pv) {
    Pipe* p = pipe_of(pv);
    if (!p->down)
        web_react(w, ww_of(p->writer)->ready, pipe_step, NULL, pv);
}

/**
 * Chunk steps of a pipe: write the chunk and read on without waiting for it.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param chunk (JSValue)
 * @return (void)
 */
static void pipe_chunk(Web* w, JSValue pv, JSValue chunk) {
    Pipe* p  = pipe_of(pv);
    p->write = web_react(w, ww_write(w, p->writer, chunk), to_nothing, NULL, JS_UNDEFINED);
    pipe_loop(w, pv);
}

/**
 * Close and error steps of a pipe's read: the closed promises handle both.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param v (JSValue)
 * @return (void)
 */
static void pipe_none(Web* w, JSValue pv, JSValue v) {}

static const ReadOps pipe_ops = {pipe_chunk, pipe_none, pipe_none};

/**
 * Step: the writer is ready; read one chunk.
 * @param w (Web*)
 * @param pv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue pipe_step(Web* w, JSValue pv, JSValue v) {
    Pipe* p = pipe_of(pv);
    if (!p->down)
        rd_read(w, p->reader, (ReadReq){&pipe_ops, pv});
    return JS_UNDEFINED;
}

/**
 * Abort algorithm of a pipe: shut down with the reason of its signal.
 * @param w (Web*)
 * @param ud (void*)
 * @param pv (JSValue)
 * @return (void)
 */
static void pipe_signal(Web* w, void* ud, JSValue pv) {
    Pipe* p = pipe_of(pv);
    pipe_down(w, pv, ACT_SIGNAL, true, web_signal_reason(OP(p->signal)));
}

/**
 * ReadableStreamPipeTo: pipe src to dst, both unlocked, and return the promise; sig may be NULL.
 * @param w (Web*)
 * @param src (JSValue)
 * @param dst (JSValue)
 * @param no_close (bool)
 * @param no_abort (bool)
 * @param no_cancel (bool)
 * @param sig (WebSignal*)
 * @return (JSValue)
 */
JSValue pipe_to(Web* w, JSValue src, JSValue dst, bool no_close, bool no_abort, bool no_cancel,
                WebSignal* sig) {
    Pipe* p        = web_state_new(w, sizeof *p, pipe_trace, NULL);
    JSValue pv     = p->s.self;
    p->src         = src;
    p->dst         = dst;
    p->no_close    = no_close;
    p->no_abort    = no_abort;
    p->no_cancel   = no_cancel;
    p->promise     = js_promise_new(w->cx);
    JSValue result = p->promise;
    p->reader      = rd_acquire(w, src, false);
    p->writer      = ww_acquire(w, dst);
    p->write       = web_resolved(w, JS_UNDEFINED);
    RS* s          = rs_of(src);
    WS* d          = ws_of(dst);
    s->disturbed   = true;
    if (sig) {
        p->signal = SELF(sig);
        if (web_signal_aborted(sig)) {
            pipe_signal(w, NULL, pv);
            return result;
        }
        p->sig = web_signal_add(sig, pipe_signal, NULL, pv);
    }
    if (s->state == ST_ERRORED)
        src_errored(w, pv, s->error);
    else
        web_react(w, rd_of(p->reader)->closed, NULL, src_errored, pv);
    if (d->state == ST_ERRORED)
        dst_errored(w, pv, d->error);
    else
        web_react(w, ww_of(p->writer)->closed, NULL, dst_errored, pv);
    if (s->state == ST_CLOSED)
        src_closed(w, pv, 0);
    else
        web_react(w, rd_of(p->reader)->closed, src_closed, NULL, pv);
    if (ws_closing(d) || d->state == ST_CLOSED)
        dst_errored(
            w, pv,
            web_type_exception(
                w, "the destination writable stream closed before all data could be piped to it"));
    pipe_loop(w, pv);
    return result;
}
