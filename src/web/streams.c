#include "streams.h"

/**
 * Closure body of a WebStep: call the captured C function with its data and the value.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue step_call(JSCall* c) {
    WebStep f = (WebStep)(uintptr_t)js_as_number(js_closure_get(c->callee, 0));
    Web* w    = web_of(c->cx);
    if (!w || w->dead)
        return JS_UNDEFINED;
    return f(w, js_closure_get(c->callee, 1), js_argn(c, 0));
}

/**
 * Step that ignores its value; as a rejection handler it marks the promise as handled.
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue swallow(Web* w, JSValue d, JSValue v) { return JS_UNDEFINED; }

/**
 * Return a JS function that calls f(w, d, value).
 * @param w (Web*)
 * @param f (WebStep)
 * @param d (JSValue)
 * @return (JSValue)
 */
static JSValue step(Web* w, WebStep f, JSValue d) {
    JSValue caps[2] = {js_number((f64)(uintptr_t)f), d};
    return js_closure(w->cx, S(""), step_call, 1, 0, caps, 2);
}

/**
 * Call ok or err with d when p settles; a NULL err swallows the rejection.
 * @param w (Web*)
 * @param p (JSValue)
 * @param ok (WebStep)
 * @param err (WebStep)
 * @param d (JSValue)
 * @return (JSValue)
 */
JSValue web_react(Web* w, JSValue p, WebStep ok, WebStep err, JSValue d) {
    JSValue a = ok ? step(w, ok, d) : JS_UNDEFINED, b = step(w, err ? err : swallow, d);
    return js_promise_then(w->cx, p, a, b);
}

/**
 * Mark a promise as handled, so that its rejection is not reported.
 * @param w (Web*)
 * @param p (JSValue)
 * @return (void)
 */
void web_handled(Web* w, JSValue p) {
    js_promise_then(w->cx, p, JS_UNDEFINED, step(w, swallow, JS_UNDEFINED));
}

/**
 * Queue a microtask that calls fn(w, d, v).
 * @param w (Web*)
 * @param fn (WebStep)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (void)
 */
void web_microtask(Web* w, WebStep fn, JSValue d, JSValue v) {
    js_enqueue_job(w->cx, step(w, fn, d), 1, &v);
}

/**
 * Return a new promise resolved with v.
 * @param w (Web*)
 * @param v (JSValue)
 * @return (JSValue)
 */
JSValue web_resolved(Web* w, JSValue v) {
    JSValue p = js_promise_new(w->cx);
    js_resolve(w->cx, p, v);
    return p;
}

/**
 * Take the pending exception, or undefined if there is none.
 * @param w (Web*)
 * @return (JSValue)
 */
JSValue web_take(Web* w) {
    return js_has_exception(w->cx) ? js_take_exception(w->cx) : JS_UNDEFINED;
}

/**
 * Return a new TypeError with a formatted message without throwing it.
 * @param w (Web*)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue web_type_exception(Web* w, const char* fmt, ...) {
    char m[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    js_throw_error(w->cx, JS_TYPE_ERROR, "%s", m);
    return js_take_exception(w->cx);
}

/**
 * Mark what a WebState holds through its own trace function.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void state_trace(JSTracer* t, void* p) {
    WebState* s = p;
    if (s->trace)
        s->trace(t, p);
}

/**
 * Free a WebState after its own free function ran.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void state_free(JSRuntime* rt, void* p) {
    WebState* s = p;
    if (s->free)
        s->free(p);
    free(p);
}

static const JSClassDef state_class = {
    .name = "Object", .trace = state_trace, .finalize = state_free};

/**
 * Create a zeroed, collected C struct that starts with a WebState; its self keeps it alive.
 * @param w (Web*)
 * @param size (size_t)
 * @param trace (void (*)(JSTracer*, void*))
 * @param fin (void (*)(void*))
 * @return (void*)
 */
void* web_state_new(Web* w, size_t size, void (*trace)(JSTracer*, void*), void (*fin)(void*)) {
    if (!w->rt->state_class)
        w->rt->state_class = js_new_class(w->rt->rt, &state_class);
    WebState* s = xcalloc(1, size);
    s->trace    = trace;
    s->free     = fin;
    s->self     = js_object_class(w->cx, w->rt->state_class, s, JS_NULL);
    return s;
}

/**
 * Return true if the promise is neither fulfilled nor rejected.
 * @param p (JSValue)
 * @return (bool)
 */
bool pending(JSValue p) {
    JSValue r;
    return !js_promise_state(p, &r);
}

/**
 * Return the {value, done} object of a read.
 * @param w (Web*)
 * @param v (JSValue)
 * @param done (bool)
 * @return (JSValue)
 */
JSValue read_result(Web* w, JSValue v, bool done) {
    JSValue o = js_object(w->cx);
    js_define(w->cx, o, S("value"), v, JS_WEC);
    js_define(w->cx, o, S("done"), js_bool(done), JS_WEC);
    return o;
}

/**
 * Mark the chunks that wait in the queue.
 * @param t (JSTracer*)
 * @param q (Queue*)
 * @return (void)
 */
void queue_trace(JSTracer* t, Queue* q) {
    for (size_t i = q->head; i < q->q.n; i++)
        js_trace(t, q->q.p[i].v);
}

/**
 * Empty the queue and keep its memory (ResetQueue).
 * @param q (Queue*)
 * @return (void)
 */
void queue_reset(Queue* q) {
    q->q.n = q->head = 0;
    q->total         = 0;
}

/**
 * Free the memory of the queue.
 * @param q (Queue*)
 * @return (void)
 */
void queue_free(Queue* q) { vec_free(&q->q); }

/**
 * Remove the first item without touching the total size.
 * @param q (Queue*)
 * @return (void)
 */
static void queue_drop(Queue* q) {
    if (++q->head == q->q.n)
        q->head = q->q.n = 0;
    else if (q->head > 64 && q->head * 2 > q->q.n) {
        memmove(q->q.p, q->q.p + q->head, (q->q.n - q->head) * sizeof *q->q.p);
        q->q.n -= q->head;
        q->head = 0;
    }
}

/**
 * EnqueueValueWithSize: append v; throws RangeError and returns false for an invalid size.
 * @param w (Web*)
 * @param q (Queue*)
 * @param v (JSValue)
 * @param size (f64)
 * @return (bool)
 */
bool queue_put(Web* w, Queue* q, JSValue v, f64 size) {
    if (!(size >= 0) || isinf(size)) {
        js_throw_error(w->cx, JS_RANGE_ERROR,
                       "The return value of a queuing strategy's size function must be a finite, "
                       "non-NaN, non-negative number");
        return false;
    }
    vec_push(&q->q, (QItem){.v = v, .size = size});
    q->total += size;
    return true;
}

/**
 * DequeueValue: remove and return the first item of a queue that is not empty.
 * @param q (Queue*)
 * @return (JSValue)
 */
JSValue queue_take(Queue* q) {
    QItem i = q->q.p[q->head];
    queue_drop(q);
    q->total -= i.size;
    if (q->total < 0)
        q->total = 0;
    return i.v;
}

/**
 * Mark the function and the this value of an algorithm.
 * @param t (JSTracer*)
 * @param a (StreamAlgo*)
 * @return (void)
 */
void algo_trace(JSTracer* t, StreamAlgo* a) {
    js_trace(t, a->fn);
    js_trace(t, a->self);
}

/**
 * Call a C or JS algorithm; undefined if there is none, JS_EXCEPTION if it threw.
 * @param w (Web*)
 * @param a (StreamAlgo*)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @return (JSValue)
 */
JSValue algo_call(Web* w, StreamAlgo* a, int argc, const JSValue* argv) {
    if (a->c)
        return a->c(w, a->self, argc > 0 ? argv[0] : JS_UNDEFINED,
                    argc > 1 ? argv[1] : JS_UNDEFINED);
    return a->fn ? js_call(w->cx, a->fn, a->self, argc, argv) : JS_UNDEFINED;
}

/**
 * Call an algorithm and return a promise of its result; a throw becomes a rejection.
 * @param w (Web*)
 * @param a (StreamAlgo*)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @return (JSValue)
 */
JSValue algo_promise(Web* w, StreamAlgo* a, int argc, const JSValue* argv) {
    JSValue r = algo_call(w, a, argc, argv);
    if (js_is_exception(r))
        return web_rejected(w, web_take(w));
    if (js_is_undefined(r))
        return web_resolved(w, r);
    r = js_promise_resolve(w->cx, r);
    return js_is_exception(r) ? web_rejected(w, web_take(w)) : r;
}

/**
 * Read a method of an underlying source or sink into out; false = threw.
 * @param w (WCall*)
 * @param o (JSValue)
 * @param name (const char*)
 * @param out (StreamAlgo*)
 * @return (bool)
 */
bool algo_get(WCall* w, JSValue o, const char* name, StreamAlgo* out) {
    *out = (StreamAlgo){.self = o};
    if (!js_is_object(o))
        return true;
    JSValue f = js_get(w->cx, o, str_c(name));
    if (js_is_exception(f))
        return false;
    if (js_is_undefined(f))
        return true;
    if (!js_is_function(f)) {
        web_type_error(w, "member %s is not a function.", name);
        return false;
    }
    out->fn = f;
    return true;
}

/**
 * Read a queuing strategy; throws RangeError and returns false for a bad highWaterMark.
 * @param w (WCall*)
 * @param dict (const WVal*)
 * @param dflt (f64)
 * @param hwm (f64*)
 * @param size (JSValue*)
 * @return (bool)
 */
bool strategy(WCall* w, const WVal* dict, f64 dflt, f64* hwm, JSValue* size) {
    const WVal *h = &dict->dict[WD_QueuingStrategy_highWaterMark],
               *s = &dict->dict[WD_QueuingStrategy_size];
    *hwm          = h->has ? h->d : dflt;
    *size         = s->has ? s->v : 0;
    if (*hwm >= 0)
        return true;
    web_range_error(w, "Invalid highWaterMark");
    return false;
}

/**
 * The size of a chunk; false = threw.
 * @param w (Web*)
 * @param fn (JSValue)
 * @param chunk (JSValue)
 * @param out (f64*)
 * @return (bool)
 */
static bool chunk_size(Web* w, JSValue fn, JSValue chunk, f64* out) {
    *out = 1;
    if (!fn)
        return true;
    JSValue r = js_call(w->cx, fn, JS_UNDEFINED, 1, &chunk);
    return !js_is_exception(r) && js_to_number(w->cx, r, out);
}

/**
 * Mark the reader, controller and error of a ReadableStream.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
void web_rs_trace(JSTracer* t, void* p) {
    RS* s = p;
    js_trace(t, s->reader);
    js_trace(t, s->ctl);
    js_trace(t, s->error);
}

/**
 * Mark the stream, closed promise and waiting read requests of a reader.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void rd_trace(JSTracer* t, void* p) {
    RD* r = p;
    js_trace(t, r->stream);
    js_trace(t, r->closed);
    for (size_t i = r->head; i < r->reqs.n; i++)
        js_trace(t, r->reqs.p[i].d);
}

/**
 * Free the request list of a dead reader.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void rd_free(JSRuntime* rt, void* p) { vec_free(&((RD*)p)->reqs); }

/**
 * Mark everything that a readable stream controller holds.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void rc_trace(JSTracer* t, void* p) {
    RC* c = p;
    js_trace(t, c->stream);
    js_trace(t, c->size);
    js_trace(t, c->byob);
    algo_trace(t, &c->pull);
    algo_trace(t, &c->cancel);
    queue_trace(t, &c->q);
    for (size_t i = 0; i < c->pend.n; i++)
        js_trace(t, c->pend.p[i].buffer);
}

/**
 * Free the queue and the pull-into list of a dead controller.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void rc_free(JSRuntime* rt, void* p) {
    queue_free(&((RC*)p)->q);
    vec_free(&((RC*)p)->pend);
}

/**
 * Mark the controller and view of a ReadableStreamBYOBRequest.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void br_trace(JSTracer* t, void* p) {
    js_trace(t, ((BR*)p)->ctl);
    js_trace(t, ((BR*)p)->view);
}

WEB_CLASS(ReadableStream, .trace = web_rs_trace, .transfer = web_readable_transfer);
WEB_CLASS(ReadableStreamDefaultReader, .trace = rd_trace, .finalize = rd_free);
WEB_CLASS(ReadableStreamBYOBReader, .trace = rd_trace, .finalize = rd_free);
WEB_CLASS(ReadableStreamDefaultController, .trace = rc_trace, .finalize = rc_free);
WEB_CLASS(ReadableByteStreamController, .trace = rc_trace, .finalize = rc_free);
WEB_CLASS(ReadableStreamBYOBRequest, .trace = br_trace);

/**
 * Return the number of read requests that wait at the reader.
 * @param r (const RD*)
 * @return (size_t)
 */
static size_t nreqs(const RD* r) { return r->reqs.n - r->head; }

/**
 * Remove and return the first waiting read request; the reader must have one.
 * @param r (RD*)
 * @return (ReadReq)
 */
static ReadReq take_req(RD* r) {
    ReadReq q = r->reqs.p[r->head++];
    if (r->head == r->reqs.n)
        r->head = r->reqs.n = 0;
    return q;
}

/**
 * Return the reader that locks the stream, or NULL.
 * @param s (const RS*)
 * @return (RD*)
 */
static RD* reader_of(const RS* s) { return s->reader ? rd_of(s->reader) : NULL; }

/**
 * Remove all read requests and run their close (what = 0) or error steps with v.
 * @param w (Web*)
 * @param r (RD*)
 * @param what (int)
 * @param v (JSValue)
 * @return (void)
 */
static void each_req(Web* w, RD* r, int what, JSValue v) {
    size_t n = nreqs(r);
    if (!n)
        return;
    JSValue hold = js_array(w->cx, NULL, 0);
    ReadReq* q   = xmalloc(n * sizeof *q);
    memcpy(q, r->reqs.p + r->head, n * sizeof *q);
    r->head = r->reqs.n = 0;
    for (size_t i = 0; i < n; i++)
        js_array_push(w->cx, hold, q[i].d);
    for (size_t i = 0; i < n; i++)
        if (what)
            q[i].ops->error(w, q[i].d, v);
        else
            q[i].ops->close(w, q[i].d, v);
    free(q);
    HOLD(hold);
}

/**
 * ReadableStreamClose: close the stream and the waiting default reads.
 * @param w (Web*)
 * @param s (RS*)
 * @return (void)
 */
void rs_close(Web* w, RS* s) {
    s->state = ST_CLOSED;
    RD* r    = reader_of(s);
    if (!r)
        return;
    js_resolve(w->cx, r->closed, JS_UNDEFINED);
    if (!r->byob)
        each_req(w, r, 0, JS_UNDEFINED);
}

/**
 * ReadableStreamError: error the stream and all waiting reads with e.
 * @param w (Web*)
 * @param s (RS*)
 * @param e (JSValue)
 * @return (void)
 */
void rs_error(Web* w, RS* s, JSValue e) {
    s->state = ST_ERRORED;
    s->error = e;
    RD* r    = reader_of(s);
    if (!r)
        return;
    js_reject(w->cx, r->closed, e);
    web_handled(w, r->closed);
    each_req(w, r, 1, e);
}

static JSValue rc_cancel(Web* w, JSValue cv, JSValue reason);

/**
 * Step that fulfills with undefined.
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue to_undefined(Web* w, JSValue d, JSValue v) { return JS_UNDEFINED; }

/**
 * Step that rejects with the same reason.
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue rethrow(Web* w, JSValue d, JSValue v) { return js_throw(w->cx, v); }

/**
 * ReadableStreamCancel: return the promise of the cancel algorithm.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param reason (JSValue)
 * @return (JSValue)
 */
JSValue rs_cancel(Web* w, JSValue sv, JSValue reason) {
    RS* s        = rs_of(sv);
    s->disturbed = true;
    if (s->state == ST_CLOSED)
        return web_resolved(w, JS_UNDEFINED);
    if (s->state == ST_ERRORED)
        return web_rejected(w, s->error);
    rs_close(w, s);
    RD* r = reader_of(s);
    if (r && r->byob)
        each_req(w, r, 0, JS_UNDEFINED);
    return web_react(w, rc_cancel(w, s->ctl, reason), to_undefined, rethrow, JS_UNDEFINED);
}

/**
 * Lock the stream sv with the new reader r and return the reader.
 * @param w (Web*)
 * @param r (RD*)
 * @param sv (JSValue)
 * @param byob (bool)
 * @return (JSValue)
 */
static JSValue rd_attach(Web* w, RD* r, JSValue sv, bool byob) {
    RS* s     = rs_of(sv);
    r->byob   = byob;
    r->stream = sv;
    s->reader = SELF(r);
    r->closed = js_promise_new(w->cx);
    if (s->state == ST_CLOSED)
        js_resolve(w->cx, r->closed, JS_UNDEFINED);
    if (s->state == ST_ERRORED) {
        js_reject(w->cx, r->closed, s->error);
        web_handled(w, r->closed);
    }
    return SELF(r);
}

/**
 * Return why the stream cannot get such a reader, or NULL if it can.
 * @param sv (JSValue)
 * @param byob (bool)
 * @return (const char*)
 */
static const char* cannot_attach(JSValue sv, bool byob) {
    RS* s = rs_of(sv);
    if (s->reader || s->detached)
        return "ReadableStreamDefaultReader constructor can only accept readable streams that are "
               "not yet locked to a reader";
    return byob && !(s->ctl && rc_of(s->ctl)->bytes)
               ? "Cannot use a BYOB reader with a non-byte stream"
               : NULL;
}

/**
 * Create a reader for the stream; throws TypeError if it is locked or not a byte stream.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param byob (bool)
 * @return (JSValue)
 */
JSValue rd_acquire(Web* w, JSValue sv, bool byob) {
    const char* no = cannot_attach(sv, byob);
    if (no)
        return js_throw_error(w->cx, JS_TYPE_ERROR, "%s", no);
    JSValue r = SELF(web_obj_new(
        w, byob ? WI_ReadableStreamBYOBReader : WI_ReadableStreamDefaultReader, sizeof(RD)));
    return rd_attach(w, rd_of(r), sv, byob);
}

/**
 * Release the lock of a reader; its waiting reads are rejected.
 * @param w (Web*)
 * @param rv (JSValue)
 * @return (void)
 */
void rd_release(Web* w, JSValue rv) {
    RD* r     = rd_of(rv);
    RS* s     = rs_of(r->stream);
    JSValue e = web_type_exception(w, "This readable stream reader has been released and cannot be "
                                      "used to monitor the stream's state");
    if (s->state == ST_OPEN)
        js_reject(w->cx, r->closed, e);
    else
        r->closed = web_rejected(w, e);
    web_handled(w, r->closed);
    RC* c = rc_of(s->ctl);
    if (c->bytes && c->pend.n) {
        c->pend.p[0].reader = PI_NONE;
        c->pend.n           = 1;
    }
    s->reader = 0;
    r->stream = 0;
    each_req(w, r, 1, web_type_exception(w, "Releasing reader"));
}

static void bc_pull_steps(Web* w, JSValue cv, ReadReq q);

/**
 * Read one chunk with a default reader; q gets it at once or when it arrives.
 * @param w (Web*)
 * @param rv (JSValue)
 * @param q (ReadReq)
 * @return (void)
 */
void rd_read(Web* w, JSValue rv, ReadReq q) {
    RD* r        = rd_of(rv);
    RS* s        = rs_of(r->stream);
    s->disturbed = true;
    if (s->state == ST_CLOSED) {
        q.ops->close(w, q.d, JS_UNDEFINED);
        return;
    }
    if (s->state == ST_ERRORED) {
        q.ops->error(w, q.d, s->error);
        return;
    }
    JSValue cv = s->ctl;
    RC* c      = rc_of(cv);
    if (c->bytes) {
        bc_pull_steps(w, cv, q);
        return;
    }
    if (queue_n(&c->q)) {
        JSValue chunk = queue_take(&c->q);
        if (c->close_req && !queue_n(&c->q)) {
            c->pull = c->cancel = (StreamAlgo){0};
            c->size             = 0;
            rs_close(w, s);
        } else
            rc_call_pull(w, cv);
        q.ops->chunk(w, q.d, chunk);
        HOLD(chunk);
        return;
    }
    vec_push(&r->reqs, q);
    rc_call_pull(w, cv);
}

/**
 * Read at least min elements into view with a BYOB reader; q gets the filled view.
 * @param w (Web*)
 * @param rv (JSValue)
 * @param view (JSValue)
 * @param min (u64)
 * @param q (ReadReq)
 * @return (void)
 */
void rd_read_into(Web* w, JSValue rv, JSValue view, u64 min, ReadReq q) {
    RS* s        = rs_of(rd_of(rv)->stream);
    s->disturbed = true;
    if (s->state == ST_ERRORED)
        q.ops->error(w, q.d, s->error);
    else
        bc_read_into(w, s->ctl, view, min, q);
}

/**
 * Give chunk to the first waiting read request, if there still is one; done runs its close steps.
 * @param w (Web*)
 * @param s (RS*)
 * @param chunk (JSValue)
 * @param done (bool)
 * @return (void)
 */
static void fulfill(Web* w, RS* s, JSValue chunk, bool done) {
    RD* r = reader_of(s);
    if (!r || !nreqs(r))
        return;
    ReadReq q = take_req(r);
    if (done)
        q.ops->close(w, q.d, chunk);
    else
        q.ops->chunk(w, q.d, chunk);
    HOLD(q.d);
}

/**
 * read() of script: d is the promise
 * @param w (Web*)
 * @param d (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void js_chunk(Web* w, JSValue d, JSValue c) {
    js_resolve(w->cx, d, read_result(w, c, false));
}

/**
 * Close steps of read(): resolve the promise d with {value: c, done: true}.
 * @param w (Web*)
 * @param d (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void js_close(Web* w, JSValue d, JSValue c) {
    js_resolve(w->cx, d, read_result(w, c, true));
}

/**
 * Error steps of read(): reject the promise d.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void js_error(Web* w, JSValue d, JSValue e) { js_reject(w->cx, d, e); }

static const ReadOps js_ops = {js_chunk, js_close, js_error};

#define READER ((RD*)w->self)

/**
 * Implement the constructors of the two reader classes.
 * @param w (WCall*)
 * @param byob (bool)
 * @return (JSValue)
 */
static JSValue reader_ctor(WCall* w, bool byob) {
    JSValue sv     = w->a[0].v;
    const char* no = cannot_attach(sv, byob);
    if (no)
        return web_type_error(w, "%s", no);
    RD* r = web_obj_new_ctor(w, sizeof *r);
    return r ? rd_attach(w->w, r, sv, byob) : JS_EXCEPTION;
}

WEB_CTOR(ReadableStreamDefaultReader) { return reader_ctor(w, false); }

WEB_CTOR(ReadableStreamBYOBReader) { return reader_ctor(w, true); }

WEB_GET(ReadableStreamGenericReader, closed) { return READER->closed; }

WEB_OP(ReadableStreamGenericReader, cancel) {
    if (!READER->stream)
        return web_type_error(w, "This readable stream reader has been released and cannot be used "
                                 "to cancel its previous owner stream");
    return rs_cancel(w->w, READER->stream, w->a[0].v);
}

WEB_OP(ReadableStreamDefaultReader, releaseLock) {
    if (READER->stream)
        rd_release(w->w, w->this_val);
    return JS_UNDEFINED;
}

WEB_OP(ReadableStreamBYOBReader, releaseLock) {
    if (READER->stream)
        rd_release(w->w, w->this_val);
    return JS_UNDEFINED;
}

WEB_OP(ReadableStreamDefaultReader, read) {
    if (!READER->stream)
        return web_type_error(w, "This readable stream reader has been released and cannot be used "
                                 "to read from its previous owner stream");
    JSValue p = js_promise_new(w->w->cx);
    rd_read(w->w, w->this_val, (ReadReq){&js_ops, p});
    return p;
}

/**
 * Return the ArrayBuffer below a view.
 * @param w (Web*)
 * @param view (JSValue)
 * @return (JSValue)
 */
static JSValue view_buffer(Web* w, JSValue view) { return js_get(w->cx, view, S("buffer")); }

/**
 * Return the byte offset of a view in its buffer.
 * @param w (Web*)
 * @param view (JSValue)
 * @return (size_t)
 */
static size_t view_offset(Web* w, JSValue view) {
    f64 d     = 0;
    JSValue v = js_get(w->cx, view, S("byteOffset"));
    if (js_is_number(v))
        d = js_as_number(v);
    return d > 0 ? (size_t)d : 0;
}

/**
 * Return the byte length of a buffer or view, 0 if it is detached.
 * @param v (JSValue)
 * @return (size_t)
 */
static size_t bytes_of(JSValue v) {
    size_t n = 0;
    u8* p;
    JSArrayType t;
    bool view;
    js_buffer_bytes(v, &p, &n, &t, &view);
    return n;
}

/**
 * Return true if the buffer is detached.
 * @param buf (JSValue)
 * @return (bool)
 */
static bool detached(JSValue buf) {
    u8* p;
    size_t n;
    JSArrayType t;
    bool view;
    return !js_buffer_bytes(buf, &p, &n, &t, &view);
}

/**
 * Return the element size in bytes of a typed array type, 1 for DataView.
 * @param t (JSArrayType)
 * @return (u8)
 */
static u8 elem_size(JSArrayType t) {
    static const u8 z[] = {1, 1, 1, 2, 2, 4, 4, 2, 4, 8, 8, 8, 1};
    return z[t];
}

WEB_OP(ReadableStreamBYOBReader, read) {
    JSValue view = w->a[0].v, buf = view_buffer(w->w, view);
    u64 min = w->a[1].dict[WD_ReadableStreamBYOBReaderReadOptions_min].ul;
    u8* p;
    size_t n;
    JSArrayType t;
    bool is_view;
    if (!js_buffer_bytes(view, &p, &n, &t, &is_view) || !n)
        return web_type_error(w, "The view's byte length must be non-zero");
    if (!bytes_of(buf))
        return web_type_error(w, "The view's buffer has no bytes");
    if (!min)
        return web_type_error(w, "The 'min' option must be greater than 0");
    if (min > n / elem_size(t))
        return web_range_error(w, "The 'min' option is larger than the view");
    if (!READER->stream)
        return web_type_error(w, "This readable stream reader has been released and cannot be used "
                                 "to read from its previous owner stream");
    JSValue pr = js_promise_new(w->w->cx);
    rd_read_into(w->w, w->this_val, view, min, (ReadReq){&js_ops, pr});
    return pr;
}

/**
 * Return true if the stream is readable and close was not requested.
 * @param c (const RC*)
 * @return (bool)
 */
bool rc_can_enqueue(const RC* c) { return !c->close_req && rs_of(c->stream)->state == ST_OPEN; }

/**
 * Return the desired size; *null (may be NULL) is set if the stream is errored.
 * @param c (const RC*)
 * @param null (bool*)
 * @return (f64)
 */
f64 rc_desired(const RC* c, bool* null) {
    int st = rs_of(c->stream)->state;
    if (null)
        *null = st == ST_ERRORED;
    return st == ST_OPEN ? c->hwm - c->q.total : 0;
}

/**
 * Return true if the source should be asked for more data now.
 * @param c (const RC*)
 * @return (bool)
 */
bool rc_should_pull(const RC* c) {
    if (!rc_can_enqueue(c) || !c->started)
        return false;
    RD* r = reader_of(rs_of(c->stream));
    return (r && nreqs(r)) || rc_desired(c, NULL) > 0;
}

/**
 * Drop the algorithms, so that nothing keeps the source alive.
 * @param c (RC*)
 * @return (void)
 */
static void rc_clear(RC* c) {
    c->pull = c->cancel = (StreamAlgo){0};
    c->size             = 0;
}

/**
 * Step after a pull: pull again if that was asked for meanwhile.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue pulled(Web* w, JSValue cv, JSValue v) {
    RC* c      = rc_of(cv);
    c->pulling = false;
    if (c->pull_again) {
        c->pull_again = false;
        rc_call_pull(w, cv);
    }
    return JS_UNDEFINED;
}

/**
 * Step after a failed start or pull: error the stream.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue pull_failed(Web* w, JSValue cv, JSValue e) {
    rc_error(w, cv, e);
    return JS_UNDEFINED;
}

/**
 * Call the pull algorithm if needed; a pull that is still running is repeated after it.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (void)
 */
void rc_call_pull(Web* w, JSValue cv) {
    RC* c = rc_of(cv);
    if (!rc_should_pull(c))
        return;
    if (c->pulling) {
        c->pull_again = true;
        return;
    }
    c->pulling = true;
    web_react(w, algo_promise(w, &c->pull, 1, &cv), pulled, pull_failed, cv);
}

/**
 * Close the stream once its queue is empty; ignored if it cannot be closed.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (void)
 */
void rc_close(Web* w, JSValue cv) {
    RC* c = rc_of(cv);
    if (!rc_can_enqueue(c))
        return;
    c->close_req = true;
    if (!queue_n(&c->q)) {
        rc_clear(c);
        rs_close(w, rs_of(c->stream));
    }
}

/**
 * Enqueue a chunk; false = threw because the size function failed, the stream is errored too.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param chunk (JSValue)
 * @return (bool)
 */
bool rc_enqueue(Web* w, JSValue cv, JSValue chunk) {
    RC* c = rc_of(cv);
    if (!rc_can_enqueue(c))
        return true;
    RS* s = rs_of(c->stream);
    RD* r = reader_of(s);
    if (r && nreqs(r))
        fulfill(w, s, chunk, false);
    else {
        f64 size;
        if (!chunk_size(w, c->size, chunk, &size) || !queue_put(w, &c->q, chunk, size)) {
            JSValue e = web_take(w);
            rc_error(w, cv, e);
            js_throw(w->cx, e);
            return false;
        }
    }
    rc_call_pull(w, cv);
    return true;
}

static void bc_drop_pending(RC* c);

/**
 * Error the stream and drop its queue; ignored unless it is readable.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
void rc_error(Web* w, JSValue cv, JSValue e) {
    RC* c = rc_of(cv);
    RS* s = rs_of(c->stream);
    if (s->state != ST_OPEN)
        return;
    if (c->bytes)
        bc_drop_pending(c);
    queue_reset(&c->q);
    rc_clear(c);
    rs_error(w, s, e);
}

/**
 * Run the [[CancelSteps]] of a controller and return the promise of the source.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param reason (JSValue)
 * @return (JSValue)
 */
static JSValue rc_cancel(Web* w, JSValue cv, JSValue reason) {
    RC* c = rc_of(cv);
    if (c->bytes)
        bc_drop_pending(c);
    queue_reset(&c->q);
    StreamAlgo a = c->cancel;
    JSValue p    = algo_promise(w, &a, 1, &reason);
    HOLD(a.self);
    HOLD(a.fn);
    rc_clear(c);
    return p;
}

/**
 * Step after start(): the controller may pull from now on.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue started(Web* w, JSValue cv, JSValue v) {
    rc_of(cv)->started = true;
    rc_call_pull(w, cv);
    return JS_UNDEFINED;
}

/**
 * Give the stream a new controller and call start; false = start threw.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param start (StreamAlgo)
 * @param pull (StreamAlgo)
 * @param cancel (StreamAlgo)
 * @param hwm (f64)
 * @param size (JSValue)
 * @param bytes (bool)
 * @param auto_chunk (u64)
 * @return (bool)
 */
bool rc_setup(Web* w, JSValue sv, StreamAlgo start, StreamAlgo pull, StreamAlgo cancel, f64 hwm,
              JSValue size, bool bytes, u64 auto_chunk) {
    RC* c = web_obj_new(
        w, bytes ? WI_ReadableByteStreamController : WI_ReadableStreamDefaultController, sizeof *c);
    JSValue cv     = c->o.self;
    c->bytes       = bytes;
    c->stream      = sv;
    c->hwm         = hwm;
    c->size        = size;
    c->pull        = pull;
    c->cancel      = cancel;
    c->auto_chunk  = auto_chunk;
    rs_of(sv)->ctl = cv;
    JSValue r      = algo_call(w, &start, 1, &cv);
    if (js_is_exception(r))
        return false;
    web_react(w, web_resolved(w, r), started, pull_failed, cv);
    return true;
}

#define CTL ((RC*)w->self)

WEB_GET(ReadableStreamDefaultController, desiredSize) {
    bool n;
    f64 d = rc_desired(CTL, &n);
    return n ? JS_NULL : js_number(d);
}

WEB_OP(ReadableStreamDefaultController, close) {
    if (!rc_can_enqueue(CTL))
        return web_type_error(
            w, CTL->close_req
                   ? "Cannot close a readable stream that has already been requested to be closed"
                   : "Cannot close an errored or closed readable stream");
    rc_close(w->w, w->this_val);
    return JS_UNDEFINED;
}

WEB_OP(ReadableStreamDefaultController, enqueue) {
    if (!rc_can_enqueue(CTL))
        return web_type_error(w, "Cannot enqueue a chunk into a readable stream that is closed or "
                                 "has been requested to be closed");
    return rc_enqueue(w->w, w->this_val, w->a[0].v) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_OP(ReadableStreamDefaultController, error) {
    rc_error(w->w, w->this_val, w->a[0].v);
    return JS_UNDEFINED;
}

/**
 * TransferArrayBuffer: detach buf and return its bytes in a new buffer, or JS_EXCEPTION.
 * @param w (Web*)
 * @param buf (JSValue)
 * @return (JSValue)
 */
static JSValue move_buffer(Web* w, JSValue buf) {
    return js_structured_clone(w->cx, w->cx, buf, &buf, 1, NULL);
}

/**
 * Return a new Uint8Array with a copy of the bytes, or JS_EXCEPTION.
 * @param w (Web*)
 * @param b (Str)
 * @return (JSValue)
 */
JSValue web_u8(Web* w, Str b) {
    JSValue a = js_arraybuffer(w->cx, b.p, b.n);
    return js_is_exception(a) ? a : js_typed_array(w->cx, JS_U8, a, 0, b.n);
}

/**
 * Return a Uint8Array with a copy of the bytes of a view, or JS_EXCEPTION.
 * @param w (Web*)
 * @param view (JSValue)
 * @return (JSValue)
 */
JSValue clone_u8(Web* w, JSValue view) {
    u8* p;
    size_t n;
    JSArrayType t;
    bool v;
    js_buffer_bytes(view, &p, &n, &t, &v);
    return web_u8(w, str_n((char*)p, n));
}

/**
 * Detach the current BYOB request object from the controller.
 * @param c (RC*)
 * @return (void)
 */
static void bc_invalidate(RC* c) {
    if (!c->byob)
        return;
    BR* b   = OP(c->byob);
    b->ctl  = 0;
    b->view = 0;
    c->byob = 0;
}

/**
 * Drop all pull-into descriptors and the BYOB request.
 * @param c (RC*)
 * @return (void)
 */
static void bc_drop_pending(RC* c) {
    bc_invalidate(c);
    c->pend.n = 0;
}

/**
 * Return a view of the filled part of a descriptor in a fresh buffer, undefined on failure.
 * @param w (Web*)
 * @param d (PullInto*)
 * @return (JSValue)
 */
static JSValue pi_view(Web* w, PullInto* d) {
    JSValue b = move_buffer(w, d->buffer);
    if (js_is_exception(b)) {
        web_take(w);
        return JS_UNDEFINED;
    }
    return js_typed_array(w->cx, d->type, b, d->off,
                          d->type == JS_DATAVIEW ? d->filled : d->filled / d->elem);
}

/**
 * Fulfill the first read-into request with the filled descriptor d.
 * @param w (Web*)
 * @param s (RS*)
 * @param d (PullInto*)
 * @return (void)
 */
static void bc_commit(Web* w, RS* s, PullInto* d) {
    bool done = s->state == ST_CLOSED;
    fulfill(w, s, pi_view(w, d), done);
}

/**
 * Remove and return the first pull-into descriptor.
 * @param c (RC*)
 * @return (PullInto)
 */
static PullInto bc_shift(RC* c) {
    PullInto d = c->pend.p[0];
    bc_invalidate(c);
    vec_remove(&c->pend, 0);
    return d;
}

/**
 * Append a range of a buffer, which now belongs to the stream, to the byte queue.
 * @param c (RC*)
 * @param buf (JSValue)
 * @param off (size_t)
 * @param len (size_t)
 * @return (void)
 */
static void bc_push(RC* c, JSValue buf, size_t off, size_t len) {
    vec_push(&c->q.q, (QItem){.v = buf, .off = off, .len = len});
    c->q.total += (f64)len;
}

/**
 * Append a copy of a buffer range to the byte queue; false = failed, the stream is errored.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param buf (JSValue)
 * @param off (size_t)
 * @param len (size_t)
 * @return (bool)
 */
static bool bc_push_copy(Web* w, JSValue cv, JSValue buf, size_t off, size_t len) {
    RC* c = rc_of(cv);
    u8* p;
    size_t n;
    JSArrayType t;
    bool v;
    if (!js_buffer_bytes(buf, &p, &n, &t, &v) || off > n || len > n - off) {
        rc_error(w, cv, web_type_exception(w, "The buffer has been detached"));
        return false;
    }
    JSValue copy = js_arraybuffer(w->cx, p + off, len);
    if (js_is_exception(copy)) {
        JSValue e = web_take(w);
        rc_error(w, cv, e);
        js_throw(w->cx, e);
        return false;
    }
    bc_push(c, copy, 0, len);
    return true;
}

/**
 * EnqueueDetachedPullIntoToQueue: move the bytes of a released reader's read to the queue.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (void)
 */
static void bc_release_head(Web* w, JSValue cv) {
    RC* c      = rc_of(cv);
    PullInto d = c->pend.p[0];
    if (d.filled)
        bc_push_copy(w, cv, d.buffer, d.off, d.filled);
    if (c->pend.n)
        bc_shift(c);
}

/**
 * Copies queued bytes into d; true when it has at least its minimum.
 * @param c (RC*)
 * @param d (PullInto*)
 * @return (bool)
 */
static bool bc_fill(RC* c, PullInto* d) {
    size_t max = (size_t)MIN(c->q.total, (f64)(d->len - d->filled)), rest = max,
           all = d->filled + max, aligned = all - all % d->elem;
    bool ready = false;
    if (aligned >= d->min) {
        rest  = aligned - d->filled;
        ready = true;
    }
    u8* to;
    size_t tn;
    JSArrayType t;
    bool v;
    if (!js_buffer_bytes(d->buffer, &to, &tn, &t, &v))
        return false;
    while (rest) {
        QItem* h = &c->q.q.p[c->q.head];
        size_t k = MIN(rest, h->len), hn;
        u8* from;
        if (js_buffer_bytes(h->v, &from, &hn, &t, &v) && h->off + k <= hn &&
            d->off + d->filled + k <= tn)
            memcpy(to + d->off + d->filled, from + h->off, k);
        if (h->len == k)
            queue_drop(&c->q);
        else {
            h->off += k;
            h->len -= k;
        }
        c->q.total -= (f64)k;
        d->filled += k;
        rest -= k;
    }
    return ready;
}

/**
 * HandleQueueDrain: close if that was requested and the queue is empty, else pull.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (void)
 */
static void bc_drained(Web* w, JSValue cv) {
    RC* c = rc_of(cv);
    if (c->q.total == 0 && c->close_req) {
        rc_clear(c);
        rs_close(w, rs_of(c->stream));
    } else
        rc_call_pull(w, cv);
}

/**
 * FillReadRequestFromQueue: give the first queue entry to a default read request.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param q (ReadReq)
 * @return (void)
 */
static void bc_serve(Web* w, JSValue cv, ReadReq q) {
    RC* c   = rc_of(cv);
    QItem i = c->q.q.p[c->q.head];
    queue_drop(&c->q);
    c->q.total -= (f64)i.len;
    bc_drained(w, cv);
    q.ops->chunk(w, q.d, js_typed_array(w->cx, JS_U8, i.v, i.off, i.len));
    HOLD(i.v);
}

typedef VEC(PullInto) PullList;

/**
 * ProcessPullIntoDescriptorsUsingQueue: move filled descriptors to out; result keeps buffers.
 * @param w (Web*)
 * @param c (RC*)
 * @param out (PullList*)
 * @return (JSValue)
 */
static JSValue bc_match(Web* w, RC* c, PullList* out) {
    JSValue keep = js_array(w->cx, NULL, 0);
    while (c->pend.n && c->q.total > 0) {
        if (!bc_fill(c, &c->pend.p[0]))
            break;
        PullInto d = bc_shift(c);
        js_array_push(w->cx, keep, d.buffer);
        vec_push(out, d);
    }
    return keep;
}

/**
 * Commit the descriptors of l and free the list; keep holds their buffers alive.
 * @param w (Web*)
 * @param s (RS*)
 * @param l (PullList*)
 * @param keep (JSValue)
 * @return (void)
 */
static void bc_commit_all(Web* w, RS* s, PullList* l, JSValue keep) {
    for (size_t i = 0; i < l->n; i++)
        bc_commit(w, s, &l->p[i]);
    vec_free(l);
    HOLD(keep);
}

/**
 * Enqueue a view into a byte stream, whose buffer is transferred; false = threw.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param view (JSValue)
 * @return (bool)
 */
bool bc_enqueue(Web* w, JSValue cv, JSValue view) {
    RC* c = rc_of(cv);
    RS* s = rs_of(c->stream);
    if (!rc_can_enqueue(c))
        return true;
    JSValue buf = view_buffer(w, view);
    size_t off = view_offset(w, view), len = bytes_of(view);
    if (detached(buf)) {
        js_throw_error(w->cx, JS_TYPE_ERROR,
                       "chunk's buffer is detached and so cannot be enqueued");
        return false;
    }
    buf = move_buffer(w, buf);
    if (js_is_exception(buf))
        return false;
    if (c->pend.n) {
        PullInto* f = &c->pend.p[0];
        if (detached(f->buffer)) {
            js_throw_error(w->cx, JS_TYPE_ERROR,
                           "The BYOB request's buffer has been detached and so cannot be filled "
                           "with an enqueued chunk");
            return false;
        }
        bc_invalidate(c);
        JSValue moved = move_buffer(w, f->buffer);
        if (js_is_exception(moved))
            return false;
        c->pend.p[0].buffer = moved;
        if (c->pend.p[0].reader == PI_NONE)
            bc_release_head(w, cv);
    }
    RD* r = reader_of(s);
    if (r && !r->byob) {
        while (nreqs(r) && c->q.total > 0)
            bc_serve(w, cv, take_req(r));
        if (!nreqs(r))
            bc_push(c, buf, off, len);
        else {
            if (c->pend.n)
                bc_shift(c);
            fulfill(w, s, js_typed_array(w->cx, JS_U8, buf, off, len), false);
        }
    } else {
        bc_push(c, buf, off, len);
        if (r) {
            PullList l   = {0};
            JSValue keep = bc_match(w, c, &l);
            bc_commit_all(w, s, &l, keep);
        }
    }
    rc_call_pull(w, cv);
    return true;
}

/**
 * Close a byte stream; false = threw because a read-into is filled up to a partial element.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (bool)
 */
bool bc_close(Web* w, JSValue cv) {
    RC* c = rc_of(cv);
    if (!rc_can_enqueue(c))
        return true;
    if (c->q.total > 0) {
        c->close_req = true;
        return true;
    }
    if (c->pend.n && c->pend.p[0].filled % c->pend.p[0].elem) {
        JSValue e =
            web_type_exception(w, "Insufficient bytes to fill elements in the given buffer");
        rc_error(w, cv, e);
        js_throw(w->cx, e);
        return false;
    }
    rc_clear(c);
    rs_close(w, rs_of(c->stream));
    return true;
}

/**
 * Return the BYOB request for the first pending descriptor, or null.
 * @param w (Web*)
 * @param cv (JSValue)
 * @return (JSValue)
 */
JSValue bc_request(Web* w, JSValue cv) {
    RC* c = rc_of(cv);
    if (!c->byob && c->pend.n) {
        PullInto d   = c->pend.p[0];
        JSValue view = js_typed_array(w->cx, JS_U8, d.buffer, d.off + d.filled, d.len - d.filled);
        BR* b        = web_obj_new(w, WI_ReadableStreamBYOBRequest, sizeof *b);
        b->ctl       = cv;
        b->view      = view;
        c->byob      = b->o.self;
        HOLD(view);
    }
    return c->byob ? c->byob : JS_NULL;
}

/**
 * PullInto: fill view from the queue or leave a descriptor for the source.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param view (JSValue)
 * @param min (u64)
 * @param q (ReadReq)
 * @return (void)
 */
void bc_read_into(Web* w, JSValue cv, JSValue view, u64 min, ReadReq q) {
    RC* c = rc_of(cv);
    RS* s = rs_of(c->stream);
    u8* p;
    size_t n;
    JSArrayType t;
    bool v;
    JSValue buf = view_buffer(w, view);
    size_t off  = view_offset(w, view);
    js_buffer_bytes(view, &p, &n, &t, &v);
    u8 e          = elem_size(t);
    JSValue moved = move_buffer(w, buf);
    if (js_is_exception(moved)) {
        q.ops->error(w, q.d, web_take(w));
        return;
    }
    PullInto d = {.buffer = moved,
                  .buflen = bytes_of(moved),
                  .off    = off,
                  .len    = n,
                  .min    = (size_t)min * e,
                  .elem   = e,
                  .type   = (u8)t,
                  .reader = PI_BYOB};
    if (c->pend.n) {
        vec_push(&c->pend, d);
        vec_push(&rd_of(s->reader)->reqs, q);
        return;
    }
    if (s->state == ST_CLOSED) {
        q.ops->close(w, q.d, js_typed_array(w->cx, t, moved, off, 0));
        return;
    }
    if (c->q.total > 0) {
        if (bc_fill(c, &d)) {
            JSValue out = pi_view(w, &d);
            bc_drained(w, cv);
            q.ops->chunk(w, q.d, out);
            return;
        }
        if (c->close_req) {
            JSValue x =
                web_type_exception(w, "Insufficient bytes to fill elements in the given buffer");
            rc_error(w, cv, x);
            q.ops->error(w, q.d, x);
            return;
        }
    }
    vec_push(&c->pend, d);
    vec_push(&rd_of(s->reader)->reqs, q);
    rc_call_pull(w, cv);
}

/**
 * [[PullSteps]] of a byte controller: serve a default read from the queue or ask for data.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param q (ReadReq)
 * @return (void)
 */
static void bc_pull_steps(Web* w, JSValue cv, ReadReq q) {
    RC* c = rc_of(cv);
    if (c->q.total > 0) {
        bc_serve(w, cv, q);
        return;
    }
    if (c->auto_chunk) {
        JSValue b = js_arraybuffer(w->cx, NULL, (size_t)c->auto_chunk);
        if (js_is_exception(b)) {
            q.ops->error(w, q.d, web_take(w));
            return;
        }
        vec_push(&c->pend, (PullInto){.buffer = b,
                                      .buflen = (size_t)c->auto_chunk,
                                      .len    = (size_t)c->auto_chunk,
                                      .min    = 1,
                                      .elem   = 1,
                                      .type   = JS_U8,
                                      .reader = PI_DEFAULT});
    }
    vec_push(&rd_of(rs_of(c->stream)->reader)->reqs, q);
    rc_call_pull(w, cv);
}

/**
 * RespondInternal: n bytes were written into the first descriptor.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param n (size_t)
 * @return (void)
 */
static void bc_responded(Web* w, JSValue cv, size_t n) {
    RC* c = rc_of(cv);
    RS* s = rs_of(c->stream);
    bc_invalidate(c);
    PullInto* f = &c->pend.p[0];
    PullList l  = {0};
    if (s->state == ST_CLOSED) {
        JSValue keep = js_array(w->cx, NULL, 0);
        if (f->reader == PI_NONE)
            bc_shift(c);
        RD* r = reader_of(s);
        if (r && r->byob)
            while (l.n < nreqs(r) && c->pend.n) {
                PullInto d = bc_shift(c);
                js_array_push(w->cx, keep, d.buffer);
                vec_push(&l, d);
            }
        bc_commit_all(w, s, &l, keep);
    } else {
        f->filled += n;
        if (f->reader == PI_NONE) {
            bc_release_head(w, cv);
            JSValue keep = bc_match(w, c, &l);
            bc_commit_all(w, s, &l, keep);
        } else if (f->filled >= f->min) {
            PullInto d   = bc_shift(c);
            JSValue hold = d.buffer;
            size_t rest  = d.filled % d.elem;
            if (rest)
                bc_push_copy(w, cv, d.buffer, d.off + d.filled - rest, rest);
            d.filled -= rest;
            JSValue keep = bc_match(w, c, &l);
            bc_commit(w, s, &d);
            bc_commit_all(w, s, &l, keep);
            HOLD(hold);
        }
    }
    rc_call_pull(w, cv);
}

/**
 * Implement respond(n) for the first descriptor; false = threw.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param n (u64)
 * @return (bool)
 */
bool bc_respond(Web* w, JSValue cv, u64 n) {
    RC* c       = rc_of(cv);
    PullInto* f = &c->pend.p[0];
    if (rs_of(c->stream)->state == ST_CLOSED) {
        if (n) {
            js_throw_error(w->cx, JS_TYPE_ERROR,
                           "bytesWritten must be 0 when calling respond() on a closed stream");
            return false;
        }
    } else {
        if (!n) {
            js_throw_error(
                w->cx, JS_TYPE_ERROR,
                "bytesWritten must be greater than 0 when calling respond() on a readable stream");
            return false;
        }
        if (n > f->len - f->filled) {
            js_throw_error(w->cx, JS_RANGE_ERROR, "bytesWritten out of range");
            return false;
        }
    }
    JSValue moved = move_buffer(w, f->buffer);
    if (js_is_exception(moved))
        return false;
    c->pend.p[0].buffer = moved;
    bc_responded(w, cv, (size_t)n);
    return true;
}

/**
 * Implement respondWithNewView(view) for the first descriptor; false = threw.
 * @param w (Web*)
 * @param cv (JSValue)
 * @param view (JSValue)
 * @return (bool)
 */
bool bc_respond_view(Web* w, JSValue cv, JSValue view) {
    RC* c       = rc_of(cv);
    PullInto* f = &c->pend.p[0];
    size_t n = bytes_of(view), off = view_offset(w, view);
    JSValue buf = view_buffer(w, view);
    if (rs_of(c->stream)->state == ST_CLOSED) {
        if (n) {
            js_throw_error(
                w->cx, JS_TYPE_ERROR,
                "The view's length must be 0 when calling respondWithNewView() on a closed stream");
            return false;
        }
    } else if (!n) {
        js_throw_error(w->cx, JS_TYPE_ERROR,
                       "The view's length must be greater than 0 when calling respondWithNewView() "
                       "on a readable stream");
        return false;
    }
    const char* bad =
        f->off + f->filled != off    ? "The region specified by view does not match byobRequest"
        : f->buflen != bytes_of(buf) ? "The buffer of view has different capacity than byobRequest"
        : f->filled + n > f->len     ? "The region specified by view is larger than byobRequest"
                                     : NULL;
    if (bad) {
        js_throw_error(w->cx, JS_RANGE_ERROR, "%s", bad);
        return false;
    }
    JSValue moved = move_buffer(w, buf);
    if (js_is_exception(moved))
        return false;
    c->pend.p[0].buffer = moved;
    bc_responded(w, cv, n);
    return true;
}

WEB_GET(ReadableByteStreamController, byobRequest) { return bc_request(w->w, w->this_val); }

WEB_GET(ReadableByteStreamController, desiredSize) {
    bool n;
    f64 d = rc_desired(CTL, &n);
    return n ? JS_NULL : js_number(d);
}

WEB_OP(ReadableByteStreamController, close) {
    if (!rc_can_enqueue(CTL))
        return web_type_error(
            w, CTL->close_req
                   ? "Cannot close a readable stream that has already been requested to be closed"
                   : "Cannot close an errored or closed readable stream");
    return bc_close(w->w, w->this_val) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_OP(ReadableByteStreamController, enqueue) {
    if (!bytes_of(w->a[0].v))
        return web_type_error(w, "chunk is empty or its buffer is detached");
    if (!bytes_of(view_buffer(w->w, w->a[0].v)))
        return web_type_error(w, "chunk's buffer is empty");
    if (!rc_can_enqueue(CTL))
        return web_type_error(w, "Cannot enqueue a chunk into a readable stream that is closed or "
                                 "has been requested to be closed");
    return bc_enqueue(w->w, w->this_val, w->a[0].v) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_OP(ReadableByteStreamController, error) {
    rc_error(w->w, w->this_val, w->a[0].v);
    return JS_UNDEFINED;
}

#define REQ ((BR*)w->self)

WEB_GET(ReadableStreamBYOBRequest, view) { return REQ->view ? REQ->view : JS_NULL; }

WEB_OP(ReadableStreamBYOBRequest, respond) {
    if (!REQ->ctl)
        return web_type_error(w, "This BYOB request has been invalidated");
    if (detached(view_buffer(w->w, REQ->view)))
        return web_type_error(
            w, "The BYOB request's buffer has been detached and so cannot be used as a response");
    return bc_respond(w->w, REQ->ctl, w->a[0].ul) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_OP(ReadableStreamBYOBRequest, respondWithNewView) {
    if (!REQ->ctl)
        return web_type_error(w, "This BYOB request has been invalidated");
    if (detached(view_buffer(w->w, w->a[0].v)))
        return web_type_error(
            w, "The given view's buffer has been detached and so cannot be used as a response");
    return bc_respond_view(w->w, REQ->ctl, w->a[0].v) ? JS_UNDEFINED : JS_EXCEPTION;
}

/**
 * Create a ReadableStream object that has no controller yet.
 * @param w (Web*)
 * @return (RS*)
 */
RS* rs_new(Web* w) { return web_obj_new(w, WI_ReadableStream, sizeof(RS)); }

/**
 * Create a stream from algorithms; start is a C algorithm that cannot throw.
 * @param w (Web*)
 * @param start (StreamAlgo)
 * @param pull (StreamAlgo)
 * @param cancel (StreamAlgo)
 * @param hwm (f64)
 * @param size (JSValue)
 * @param bytes (bool)
 * @return (JSValue)
 */
JSValue rs_create(Web* w, StreamAlgo start, StreamAlgo pull, StreamAlgo cancel, f64 hwm,
                  JSValue size, bool bytes) {
    JSValue s = SELF(rs_new(w));
    rc_setup(w, s, start, pull, cancel, hwm, size, bytes, 0);
    return s;
}

#define RSTREAM ((RS*)w->self)

WEB_CTOR(ReadableStream) {
    JSValue src = w->a[0].has ? w->a[0].v : JS_UNDEFINED;
    StreamAlgo start, pull, cancel;
    u64 chunk  = 0;
    bool bytes = false;
    if (js_is_object(src)) {
        JSValue a = js_get(w->cx, src, S("autoAllocateChunkSize"));
        if (js_is_exception(a))
            return a;
        if (!js_is_undefined(a)) {
            f64 d;
            if (!js_to_number(w->cx, a, &d))
                return JS_EXCEPTION;
            d = trunc(d);
            if (!(d >= 0 && d <= 9007199254740991.0))
                return web_type_error(
                    w, "autoAllocateChunkSize is outside the range of an unsigned long long");
            if (d == 0)
                return web_type_error(w, "autoAllocateChunkSize must be greater than 0");
            chunk = (u64)d;
        }
    }
    if (!algo_get(w, src, "cancel", &cancel) || !algo_get(w, src, "pull", &pull) ||
        !algo_get(w, src, "start", &start))
        return JS_EXCEPTION;
    if (js_is_object(src)) {
        JSValue t = js_get(w->cx, src, S("type"));
        if (js_is_exception(t))
            return t;
        if (!js_is_undefined(t)) {
            Str z = js_to_str(w->cx, t, &w->ar);
            if (!z.p)
                return JS_EXCEPTION;
            if (!str_eq(z, S("bytes")))
                return web_type_error(w, "Invalid type is specified");
            bytes = true;
        }
    }
    f64 hwm;
    JSValue size;
    if (bytes && w->a[1].dict[WD_QueuingStrategy_size].has)
        return web_range_error(w, "Cannot specify a size function with a byte stream");
    if (!strategy(w, &w->a[1], bytes ? 0 : 1, &hwm, &size))
        return JS_EXCEPTION;
    RS* s = web_obj_new_ctor(w, sizeof *s);
    if (!s)
        return JS_EXCEPTION;
    JSValue sv = s->o.self;
    return rc_setup(w->w, sv, start, pull, cancel, hwm, size, bytes, chunk) ? sv : JS_EXCEPTION;
}

WEB_GET(ReadableStream, locked) { return js_bool(web_stream_locked(w->this_val)); }

WEB_OP(ReadableStream, cancel) {
    if (web_stream_locked(w->this_val))
        return web_type_error(w, "Cannot cancel a locked stream");
    return rs_cancel(w->w, w->this_val, w->a[0].v);
}

WEB_OP(ReadableStream, getReader) {
    bool byob      = w->a[0].dict[WD_ReadableStreamGetReaderOptions_mode].has;
    const char* no = cannot_attach(w->this_val, byob);
    if (no)
        return web_type_error(w, "%s", no);
    return rd_acquire(w->w, w->this_val, byob);
}

WEB_OP(ReadableStream, pipeTo) {
    const WVal* o = w->a[1].dict;
    if (RSTREAM->reader || RSTREAM->detached)
        return web_type_error(w, "Cannot pipe a locked stream");
    if (ws_of(w->a[0].v)->writer || ws_of(w->a[0].v)->detached)
        return web_type_error(w, "Cannot pipe to a locked stream");
    return pipe_to(w->w, w->this_val, w->a[0].v, o[WD_StreamPipeOptions_preventClose].b,
                   o[WD_StreamPipeOptions_preventAbort].b, o[WD_StreamPipeOptions_preventCancel].b,
                   o[WD_StreamPipeOptions_signal].has ? o[WD_StreamPipeOptions_signal].p : NULL);
}

WEB_OP(ReadableStream, pipeThrough) {
    const WVal* o = w->a[1].dict;
    JSValue r     = w->a[0].dict[WD_ReadableWritablePair_readable].v,
            d     = w->a[0].dict[WD_ReadableWritablePair_writable].v;
    if (RSTREAM->reader || RSTREAM->detached)
        return web_type_error(w, "Cannot pipe a locked stream");
    if (ws_of(d)->writer || ws_of(d)->detached)
        return web_type_error(w, "parameter 1's 'writable' is locked");
    web_handled(
        w->w,
        pipe_to(w->w, w->this_val, d, o[WD_StreamPipeOptions_preventClose].b,
                o[WD_StreamPipeOptions_preventAbort].b, o[WD_StreamPipeOptions_preventCancel].b,
                o[WD_StreamPipeOptions_signal].has ? o[WD_StreamPipeOptions_signal].p : NULL));
    return r;
}

/**
 * Create a stream of an interface that inherits ReadableStream, fed from C.
 * @param w (Web*)
 * @param iface (WebIfaceId)
 * @param pull (StreamFn)
 * @param cancel (StreamFn)
 * @param d (JSValue) given to both
 * @param hwm (f64)
 * @param bytes (bool) a byte stream
 * @return (JSValue)
 */
JSValue web_readable_of(Web* w, WebIfaceId iface, StreamFn pull, StreamFn cancel, JSValue d,
                        f64 hwm, bool bytes) {
    JSValue s = SELF(web_obj_new(w, iface, sizeof(RS)));
    rc_setup(w, s, (StreamAlgo){0}, (StreamAlgo){.c = pull, .self = d},
             (StreamAlgo){.c = cancel, .self = d}, hwm, 0, bytes, 0);
    return s;
}

/**
 * Create a stream whose pull and cancel are C functions called with d.
 * @param w (Web*)
 * @param pull (StreamFn)
 * @param cancel (StreamFn)
 * @param d (JSValue)
 * @param hwm (f64)
 * @param bytes (bool)
 * @return (JSValue)
 */
JSValue web_readable(Web* w, StreamFn pull, StreamFn cancel, JSValue d, f64 hwm, bool bytes) {
    return web_readable_of(w, WI_ReadableStream, pull, cancel, d, hwm, bytes);
}

/**
 * Enqueue a chunk from C, a Uint8Array for a byte stream; false = threw.
 * @param w (Web*)
 * @param s (JSValue)
 * @param chunk (JSValue)
 * @return (bool)
 */
bool web_readable_enqueue(Web* w, JSValue s, JSValue chunk) {
    JSValue c = rs_of(s)->ctl;
    return rc_of(c)->bytes ? bc_enqueue(w, c, chunk) : rc_enqueue(w, c, chunk);
}

/**
 * Close a stream from C, with the BYOB reads that wait on it; never throws.
 * @param w (Web*)
 * @param s (JSValue)
 * @return (void)
 */
void web_readable_close(Web* w, JSValue s) {
    JSValue cv = rs_of(s)->ctl;
    RC* c      = rc_of(cv);
    if (!c->bytes) {
        rc_close(w, cv);
        return;
    }
    if (!bc_close(w, cv))
        web_take(w);
    else if (rs_of(s)->state == ST_CLOSED && c->pend.n)
        bc_respond(w, cv, 0);
}

/**
 * Error a stream from C; ignored unless it is readable.
 * @param w (Web*)
 * @param s (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
void web_readable_error(Web* w, JSValue s, JSValue e) { rc_error(w, rs_of(s)->ctl, e); }

/**
 * Return how much more the stream wants, in its units; 0 or less means wait.
 * @param s (JSValue)
 * @return (f64)
 */
f64 web_readable_desired(JSValue s) { return rc_desired(rc_of(rs_of(s)->ctl), NULL); }

/**
 * Return true if a read request waits for data.
 * @param s (JSValue)
 * @return (bool)
 */
bool web_readable_wants(JSValue s) {
    RD* r = reader_of(rs_of(s));
    return r && nreqs(r);
}

/**
 * Return true if the stream has a reader or was transferred away.
 * @param s (JSValue)
 * @return (bool)
 */
bool web_stream_locked(JSValue s) { return rs_of(s)->reader || rs_of(s)->detached; }

/**
 * Return true if the stream was ever read from or canceled.
 * @param s (JSValue)
 * @return (bool)
 */
bool web_stream_disturbed(JSValue s) { return rs_of(s)->disturbed; }

/**
 * Return true if the stream is errored and set *e to its error.
 * @param s (JSValue)
 * @param e (JSValue*)
 * @return (bool)
 */
bool web_readable_errored(JSValue s, JSValue* e) {
    *e = rs_of(s)->error;
    return rs_of(s)->state == ST_ERRORED;
}

/**
 * Return a new default reader of the stream, or JS_EXCEPTION if it is locked.
 * @param w (Web*)
 * @param s (JSValue)
 * @return (JSValue)
 */
JSValue web_readable_reader(Web* w, JSValue s) { return rd_acquire(w, s, false); }

/**
 * Read one chunk; the matching function of ops is called with d.
 * @param w (Web*)
 * @param r (JSValue)
 * @param ops (const ReadOps*)
 * @param d (JSValue)
 * @return (void)
 */
void web_reader_read(Web* w, JSValue r, const ReadOps* ops, JSValue d) {
    rd_read(w, r, (ReadReq){ops, d});
}

/**
 * Release the lock of a reader, if it still has it.
 * @param w (Web*)
 * @param r (JSValue)
 * @return (void)
 */
void web_reader_release(Web* w, JSValue r) {
    if (rd_of(r)->stream)
        rd_release(w, r);
}

/**
 * Cancel the stream, locked or not; returns the promise of the source.
 * @param w (Web*)
 * @param s (JSValue)
 * @param reason (JSValue)
 * @return (JSValue)
 */
JSValue web_readable_cancel(Web* w, JSValue s, JSValue reason) { return rs_cancel(w, s, reason); }

typedef struct ReadAll {
    WebState s;
    Buf b;
    JSValue reader, d;
    void (*ok)(Web*, JSValue, Str);
    void (*err)(Web*, JSValue, JSValue);
    bool sync, again;
} ReadAll;

/**
 * Mark the reader and the caller's data of a web_read_all.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void all_trace(JSTracer* t, void* p) {
    js_trace(t, ((ReadAll*)p)->reader);
    js_trace(t, ((ReadAll*)p)->d);
}

/**
 * Free the collected bytes.
 * @param p (void*)
 * @return (void)
 */
static void all_free(void* p) { buf_free(&((ReadAll*)p)->b); }

static void all_more(Web* w, JSValue sv);

/**
 * Append a chunk, which must be a Uint8Array, and read on.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void all_chunk(Web* w, JSValue sv, JSValue c) {
    ReadAll* a = OP(sv);
    u8* p;
    size_t n;
    JSArrayType t;
    bool v;
    if (!js_buffer_bytes(c, &p, &n, &t, &v) || t != JS_U8 || !v) {
        a->err(w, a->d, web_type_exception(w, "Received a chunk that is not a Uint8Array"));
        return;
    }
    buf_put(&a->b, p, n);
    if (a->sync)
        a->again = true;
    else
        all_more(w, sv);
}

/**
 * Report the collected bytes at the end of the stream.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void all_close(Web* w, JSValue sv, JSValue c) {
    ReadAll* a = OP(sv);
    a->ok(w, a->d, buf_str(&a->b));
}

/**
 * Report the error of the stream.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void all_error(Web* w, JSValue sv, JSValue e) {
    ReadAll* a = OP(sv);
    a->err(w, a->d, e);
}

static const ReadOps all_ops = {all_chunk, all_close, all_error};

/**
 * Read until no chunk is ready; a loop, so that chunks that are there already do not nest.
 * @param w (Web*)
 * @param sv (JSValue)
 * @return (void)
 */
static void all_more(Web* w, JSValue sv) {
    ReadAll* a = OP(sv);
    do {
        a->again = false;
        a->sync  = true;
        rd_read(w, a->reader, (ReadReq){&all_ops, sv});
        a->sync = false;
    } while (a->again);
    HOLD(sv);
}

/**
 * Read the whole stream, then call ok with the bytes or err with the error, both with d.
 * @param w (Web*)
 * @param stream (JSValue)
 * @param ok (void (*)(Web*, JSValue, Str))
 * @param err (void (*)(Web*, JSValue, JSValue))
 * @param d (JSValue)
 * @return (void)
 */
void web_read_all(Web* w, JSValue stream, void (*ok)(Web*, JSValue, Str),
                  void (*err)(Web*, JSValue, JSValue), JSValue d) {
    JSValue r = rd_acquire(w, stream, false);
    if (js_is_exception(r)) {
        err(w, d, web_take(w));
        return;
    }
    ReadAll* a = web_state_new(w, sizeof *a, all_trace, all_free);
    a->reader  = r;
    a->d       = d;
    a->ok      = ok;
    a->err     = err;
    all_more(w, a->s.self);
}
