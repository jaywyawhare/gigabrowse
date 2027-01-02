#include "streams.h"

typedef struct Tee {
    WebState s;
    JSValue stream, reader, b[2], reason[2], cancel_p;
    bool canceled[2], again[2], reading, clone, bytes, byob;
} Tee;

/**
 * Return the native state behind a tee's self value.
 * @param v (JSValue)
 * @return (Tee*)
 */
static inline Tee* tee_of(JSValue v) { return OP(v); }

/**
 * Mark both branches, the source and the promises of a tee.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void tee_trace(JSTracer* t, void* p) {
    Tee* x = p;
    js_trace(t, x->stream);
    js_trace(t, x->reader);
    js_trace(t, x->cancel_p);
    for (int i = 0; i < 2; i++) {
        js_trace(t, x->b[i]);
        js_trace(t, x->reason[i]);
    }
}

/**
 * Return the controller of branch i.
 * @param t (Tee*)
 * @param i (int)
 * @return (JSValue)
 */
static JSValue ctl_of(Tee* t, int i) { return rs_of(t->b[i])->ctl; }

/**
 * Resolve the cancel promise at the end of the source, unless both branches canceled.
 * @param w (Web*)
 * @param t (Tee*)
 * @return (void)
 */
static void tee_settle(Web* w, Tee* t) {
    if (!t->canceled[0] || !t->canceled[1])
        js_resolve(w->cx, t->cancel_p, JS_UNDEFINED);
}

/**
 * Error both branches with the pending exception and cancel the source.
 * @param w (Web*)
 * @param t (Tee*)
 * @return (void)
 */
static void tee_fail(Web* w, Tee* t) {
    JSValue e = web_take(w);
    rc_error(w, ctl_of(t, 0), e);
    rc_error(w, ctl_of(t, 1), e);
    js_resolve(w->cx, t->cancel_p, rs_cancel(w, t->stream, e));
}

/**
 * Cancel branch i; the source is canceled with both reasons once both are.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param i (int)
 * @param reason (JSValue)
 * @return (JSValue)
 */
static JSValue tee_cancel(Web* w, JSValue tv, int i, JSValue reason) {
    Tee* t         = tee_of(tv);
    t->canceled[i] = true;
    t->reason[i]   = reason;
    if (t->canceled[!i])
        js_resolve(w->cx, t->cancel_p, rs_cancel(w, t->stream, js_array(w->cx, t->reason, 2)));
    return t->cancel_p;
}

/**
 * Cancel algorithm of the first branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param r (JSValue)
 * @param u (JSValue)
 * @return (JSValue)
 */
static JSValue tee_cancel0(Web* w, JSValue tv, JSValue r, JSValue u) {
    return tee_cancel(w, tv, 0, r);
}

/**
 * Cancel algorithm of the second branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param r (JSValue)
 * @param u (JSValue)
 * @return (JSValue)
 */
static JSValue tee_cancel1(Web* w, JSValue tv, JSValue r, JSValue u) {
    return tee_cancel(w, tv, 1, r);
}

/**
 * Step for an errored source: error both branches.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue tee_source_failed(Web* w, JSValue tv, JSValue e) {
    Tee* t = tee_of(tv);
    rc_error(w, ctl_of(t, 0), e);
    rc_error(w, ctl_of(t, 1), e);
    tee_settle(w, t);
    return JS_UNDEFINED;
}

static JSValue tee_pull(Web* w, JSValue tv, JSValue a, JSValue b);

/**
 * Microtask: enqueue a chunk in both branches, cloned for the second if asked for.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @return (JSValue)
 */
static JSValue tee_chunk_job(Web* w, JSValue tv, JSValue chunk) {
    Tee* t      = tee_of(tv);
    t->again[0] = false;
    JSValue c2  = chunk;
    if (!t->canceled[1] && t->clone) {
        c2 = js_structured_clone(w->cx, w->cx, chunk, NULL, 0, NULL);
        if (js_is_exception(c2)) {
            tee_fail(w, t);
            return JS_UNDEFINED;
        }
    }
    if (!t->canceled[0] && !rc_enqueue(w, ctl_of(t, 0), chunk))
        web_take(w);
    if (!t->canceled[1] && !rc_enqueue(w, ctl_of(t, 1), c2))
        web_take(w);
    t->reading = false;
    if (t->again[0])
        tee_pull(w, tv, 0, 0);
    return JS_UNDEFINED;
}

/**
 * Chunk steps of a default tee: go on in a microtask, as the spec demands.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @return (void)
 */
static void tee_chunk(Web* w, JSValue tv, JSValue chunk) {
    web_microtask(w, tee_chunk_job, tv, chunk);
}

/**
 * Close steps of a default tee: close the branches that were not canceled.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void tee_close(Web* w, JSValue tv, JSValue c) {
    Tee* t     = tee_of(tv);
    t->reading = false;
    for (int i = 0; i < 2; i++)
        if (!t->canceled[i])
            rc_close(w, ctl_of(t, i));
    tee_settle(w, t);
}

/**
 * Error steps of a tee; the branches learn of it through the closed promise.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void tee_error(Web* w, JSValue tv, JSValue e) { tee_of(tv)->reading = false; }

static const ReadOps tee_ops = {tee_chunk, tee_close, tee_error};

/**
 * Pull algorithm of both branches of a default tee: one read serves both.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue tee_pull(Web* w, JSValue tv, JSValue a, JSValue b) {
    Tee* t = tee_of(tv);
    if (t->reading) {
        t->again[0] = true;
        return JS_UNDEFINED;
    }
    t->reading = true;
    rd_read(w, t->reader, (ReadReq){&tee_ops, tv});
    return JS_UNDEFINED;
}

static JSValue bt_pull(Web* w, JSValue tv, int i);

/**
 * Step for an errored source; d is [tee, reader], and a replaced reader is ignored.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue bt_failed(Web* w, JSValue d, JSValue e) {
    JSValue tv = js_get_index(w->cx, d, 0);
    if (tee_of(tv)->reader == js_get_index(w->cx, d, 1))
        tee_source_failed(w, tv, e);
    return JS_UNDEFINED;
}

/**
 * Watch the closed promise of the current reader for errors of the source.
 * @param w (Web*)
 * @param tv (JSValue)
 * @return (void)
 */
static void bt_watch(Web* w, JSValue tv) {
    Tee* t       = tee_of(tv);
    JSValue d[2] = {tv, t->reader};
    web_react(w, rd_of(t->reader)->closed, NULL, bt_failed, js_array(w->cx, d, 2));
}

/**
 * Replace the reader of a byte tee by one of the other kind, if needed.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param byob (bool)
 * @return (void)
 */
static void bt_switch(Web* w, JSValue tv, bool byob) {
    Tee* t = tee_of(tv);
    if (t->byob == byob)
        return;
    rd_release(w, t->reader);
    t->byob   = byob;
    t->reader = rd_acquire(w, t->stream, byob);
    bt_watch(w, tv);
}

/**
 * End a read and start the next one if a branch asked for it meanwhile.
 * @param w (Web*)
 * @param tv (JSValue)
 * @return (void)
 */
static void bt_next(Web* w, JSValue tv) {
    Tee* t     = tee_of(tv);
    t->reading = false;
    if (t->again[0])
        bt_pull(w, tv, 0);
    else if (t->again[1])
        bt_pull(w, tv, 1);
}

/**
 * Microtask: enqueue a chunk in both branches of a byte tee, copied for the second.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @return (JSValue)
 */
static JSValue bt_chunk_job(Web* w, JSValue tv, JSValue chunk) {
    Tee* t      = tee_of(tv);
    t->again[0] = t->again[1] = false;
    JSValue c2                = chunk;
    if (!t->canceled[0] && !t->canceled[1]) {
        c2 = clone_u8(w, chunk);
        if (js_is_exception(c2)) {
            tee_fail(w, t);
            return JS_UNDEFINED;
        }
    }
    if (!t->canceled[0] && !bc_enqueue(w, ctl_of(t, 0), chunk))
        web_take(w);
    if (!t->canceled[1] && !bc_enqueue(w, ctl_of(t, 1), c2))
        web_take(w);
    bt_next(w, tv);
    return JS_UNDEFINED;
}

/**
 * Chunk steps of a default read of a byte tee.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param chunk (JSValue)
 * @return (void)
 */
static void bt_chunk(Web* w, JSValue tv, JSValue chunk) {
    web_microtask(w, bt_chunk_job, tv, chunk);
}

/**
 * Close steps of a default read of a byte tee: close both branches and their BYOB reads.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void bt_close(Web* w, JSValue tv, JSValue c) {
    Tee* t     = tee_of(tv);
    t->reading = false;
    for (int i = 0; i < 2; i++)
        if (!t->canceled[i] && !bc_close(w, ctl_of(t, i)))
            web_take(w);
    for (int i = 0; i < 2; i++)
        if (rc_of(ctl_of(t, i))->pend.n && !bc_respond(w, ctl_of(t, i), 0))
            web_take(w);
    tee_settle(w, t);
}

static const ReadOps bt_ops = {bt_chunk, bt_close, tee_error};

/**
 * Microtask: chunk fills the BYOB request of branch i, and the other branch gets a copy.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param i (int)
 * @param chunk (JSValue)
 * @return (JSValue)
 */
static JSValue bt_into_job(Web* w, JSValue tv, int i, JSValue chunk) {
    Tee* t      = tee_of(tv);
    t->again[0] = t->again[1] = false;
    if (!t->canceled[!i]) {
        JSValue c2 = clone_u8(w, chunk);
        if (js_is_exception(c2)) {
            tee_fail(w, t);
            return JS_UNDEFINED;
        }
        if (!t->canceled[i] && !bc_respond_view(w, ctl_of(t, i), chunk))
            web_take(w);
        if (!bc_enqueue(w, ctl_of(t, !i), c2))
            web_take(w);
    } else if (!t->canceled[i] && !bc_respond_view(w, ctl_of(t, i), chunk))
        web_take(w);
    bt_next(w, tv);
    return JS_UNDEFINED;
}

/**
 * bt_into_job for the buffer of the first branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (JSValue)
 */
static JSValue bt_into_job0(Web* w, JSValue tv, JSValue c) { return bt_into_job(w, tv, 0, c); }

/**
 * bt_into_job for the buffer of the second branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (JSValue)
 */
static JSValue bt_into_job1(Web* w, JSValue tv, JSValue c) { return bt_into_job(w, tv, 1, c); }

/**
 * Chunk steps of a BYOB read into the buffer of the first branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void bt_into0(Web* w, JSValue tv, JSValue c) { web_microtask(w, bt_into_job0, tv, c); }

/**
 * Chunk steps of a BYOB read into the buffer of the second branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void bt_into1(Web* w, JSValue tv, JSValue c) { web_microtask(w, bt_into_job1, tv, c); }

/**
 * Close both branches; chunk is the empty view that branch i gets back, or undefined.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param i (int)
 * @param chunk (JSValue)
 * @return (void)
 */
static void bt_into_close(Web* w, JSValue tv, int i, JSValue chunk) {
    Tee* t     = tee_of(tv);
    t->reading = false;
    if (!t->canceled[i] && !bc_close(w, ctl_of(t, i)))
        web_take(w);
    if (!t->canceled[!i] && !bc_close(w, ctl_of(t, !i)))
        web_take(w);
    if (!js_is_undefined(chunk)) {
        if (!t->canceled[i] && rc_of(ctl_of(t, i))->pend.n &&
            !bc_respond_view(w, ctl_of(t, i), chunk))
            web_take(w);
        if (!t->canceled[!i] && rc_of(ctl_of(t, !i))->pend.n && !bc_respond(w, ctl_of(t, !i), 0))
            web_take(w);
    }
    tee_settle(w, t);
}

/**
 * Close steps of a BYOB read into the buffer of the first branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void bt_into_close0(Web* w, JSValue tv, JSValue c) { bt_into_close(w, tv, 0, c); }

/**
 * Close steps of a BYOB read into the buffer of the second branch.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void bt_into_close1(Web* w, JSValue tv, JSValue c) { bt_into_close(w, tv, 1, c); }

static const ReadOps bt_into_ops[2] = {{bt_into0, bt_into_close0, tee_error},
                                       {bt_into1, bt_into_close1, tee_error}};

/**
 * Pull algorithm of branch i of a byte tee: read into its BYOB request if it has one.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param i (int)
 * @return (JSValue)
 */
static JSValue bt_pull(Web* w, JSValue tv, int i) {
    Tee* t = tee_of(tv);
    if (t->reading) {
        t->again[i] = true;
        return JS_UNDEFINED;
    }
    t->reading  = true;
    JSValue req = bc_request(w, ctl_of(t, i));
    bt_switch(w, tv, !js_is_null(req));
    if (js_is_null(req))
        rd_read(w, t->reader, (ReadReq){&bt_ops, tv});
    else
        rd_read_into(w, t->reader, ((BR*)OP(req))->view, 1, (ReadReq){&bt_into_ops[i], tv});
    return JS_UNDEFINED;
}

/**
 * Pull algorithm of the first branch of a byte tee.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue bt_pull0(Web* w, JSValue tv, JSValue a, JSValue b) { return bt_pull(w, tv, 0); }

/**
 * Pull algorithm of the second branch of a byte tee.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue bt_pull1(Web* w, JSValue tv, JSValue a, JSValue b) { return bt_pull(w, tv, 1); }

/**
 * Split a stream into out; clone copies the chunks of the second.
 * @param w (Web*)
 * @param sv (JSValue)
 * @param clone (bool)
 * @param out (JSValue[2])
 * @return (bool) false = threw (locked)
 */
bool web_readable_tee(Web* w, JSValue sv, bool clone, JSValue out[2]) {
    bool bytes     = rc_of(rs_of(sv)->ctl)->bytes;
    JSValue reader = rd_acquire(w, sv, false);
    if (js_is_exception(reader))
        return false;
    Tee* t                           = web_state_new(w, sizeof *t, tee_trace, NULL);
    JSValue tv                       = t->s.self;
    t->stream                        = sv;
    t->reader                        = reader;
    t->clone                         = clone;
    t->bytes                         = bytes;
    t->cancel_p                      = js_promise_new(w->cx);
    static const StreamFn cancels[2] = {tee_cancel0, tee_cancel1}, pulls[2] = {bt_pull0, bt_pull1};
    for (int i = 0; i < 2; i++)
        t->b[i] = rs_create(w, (StreamAlgo){0},
                            (StreamAlgo){.c = bytes ? pulls[i] : tee_pull, .self = tv},
                            (StreamAlgo){.c = cancels[i], .self = tv}, bytes ? 0 : 1, 0, bytes);
    if (bytes)
        bt_watch(w, tv);
    else
        web_react(w, rd_of(reader)->closed, NULL, tee_source_failed, tv);
    out[0] = t->b[0];
    out[1] = t->b[1];
    return true;
}

WEB_OP(ReadableStream, tee) {
    JSValue b[2] = {0};
    if (web_stream_locked(w->this_val))
        return web_type_error(w, "Cannot tee a locked stream");
    return web_readable_tee(w->w, w->this_val, false, b) ? js_array(w->cx, b, 2) : JS_EXCEPTION;
}

typedef struct From {
    WebState s;
    JSValue it, next, stream;
    bool sync;
} From;

/**
 * Return the native state behind the self value of ReadableStream.from().
 * @param v (JSValue)
 * @return (From*)
 */
static inline From* from_of(JSValue v) { return OP(v); }

/**
 * Mark the iterator, its next method and the stream.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void from_trace(JSTracer* t, void* p) {
    From* f = p;
    js_trace(t, f->it);
    js_trace(t, f->next);
    js_trace(t, f->stream);
}

/**
 * Step: enqueue a value of the iterator.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue from_value(Web* w, JSValue fv, JSValue v) {
    return web_readable_enqueue(w, from_of(fv)->stream, v) ? JS_UNDEFINED : JS_EXCEPTION;
}

/**
 * Step: a sync iterator gave a promise that rejected; close the iterator and rethrow.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue from_value_failed(Web* w, JSValue fv, JSValue e) {
    From* f   = from_of(fv);
    JSValue m = js_get(w->cx, f->it, S("return"));
    if (js_is_function(m))
        js_call(w->cx, m, f->it, 0, NULL);
    web_take(w);
    return js_throw(w->cx, e);
}

/**
 * Step that rejects with the same reason.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue rethrow(Web* w, JSValue d, JSValue e) { return js_throw(w->cx, e); }

/**
 * Step: handle an iterator result object; done closes the stream.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param r (JSValue)
 * @return (JSValue)
 */
static JSValue from_result(Web* w, JSValue fv, JSValue r) {
    From* f = from_of(fv);
    if (!js_is_object(r))
        return js_throw_error(w->cx, JS_TYPE_ERROR,
                              "The iterator's next() method did not return an object");
    JSValue d = js_get(w->cx, r, S("done"));
    if (js_is_exception(d))
        return d;
    if (js_to_bool(w->cx, d)) {
        if (f->sync) {
            JSValue v = js_get(w->cx, r, S("value"));
            if (js_is_exception(v))
                return v;
        }
        web_readable_close(w, f->stream);
        return JS_UNDEFINED;
    }
    JSValue v = js_get(w->cx, r, S("value"));
    if (js_is_exception(v))
        return v;
    if (!f->sync)
        return from_value(w, fv, v);
    v = js_promise_resolve(w->cx, v);
    return js_is_exception(v) ? from_value_failed(w, fv, web_take(w))
                              : web_react(w, v, from_value, from_value_failed, fv);
}

/**
 * Pull algorithm of ReadableStream.from(): call next().
 * @param w (Web*)
 * @param fv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue from_pull(Web* w, JSValue fv, JSValue a, JSValue b) {
    From* f   = from_of(fv);
    JSValue r = js_call(w->cx, f->next, f->it, 0, NULL);
    if (js_is_exception(r))
        return r;
    if (f->sync)
        return from_result(w, fv, r);
    r = js_promise_resolve(w->cx, r);
    return js_is_exception(r) ? r : web_react(w, r, from_result, rethrow, fv);
}

/**
 * Step: check that the result of return() is an object; throws TypeError otherwise.
 * @param w (Web*)
 * @param d (JSValue)
 * @param r (JSValue)
 * @return (JSValue)
 */
static JSValue from_returned(Web* w, JSValue d, JSValue r) {
    return js_is_object(r)
               ? JS_UNDEFINED
               : js_throw_error(w->cx, JS_TYPE_ERROR,
                                "The iterator's return() method did not return an object");
}

/**
 * Step that fulfills with undefined.
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue nothing(Web* w, JSValue d, JSValue v) { return JS_UNDEFINED; }

/**
 * Cancel algorithm of ReadableStream.from(): call return(reason) if the iterator has it.
 * @param w (Web*)
 * @param fv (JSValue)
 * @param reason (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue from_cancel(Web* w, JSValue fv, JSValue reason, JSValue b) {
    From* f   = from_of(fv);
    JSValue m = js_get(w->cx, f->it, S("return"));
    if (js_is_exception(m) || js_is_nullish(m))
        return js_is_exception(m) ? m : JS_UNDEFINED;
    if (!js_is_function(m))
        return js_throw_error(w->cx, JS_TYPE_ERROR,
                              "The iterator's return property is not a function");
    JSValue r = js_call(w->cx, m, f->it, 1, &reason);
    if (js_is_exception(r))
        return r;
    if (f->sync) {
        if (!js_is_object(r))
            return from_returned(w, 0, r);
        r = js_get(w->cx, r, S("value"));
        if (js_is_exception(r))
            return r;
        r = js_promise_resolve(w->cx, r);
        return js_is_exception(r) ? r : web_react(w, r, nothing, rethrow, fv);
    }
    r = js_promise_resolve(w->cx, r);
    return js_is_exception(r) ? r : web_react(w, r, from_returned, rethrow, fv);
}

WEB_OP(ReadableStream, from) {
    JSContext* cx = w->cx;
    JSValue src   = w->a[0].v;
    if (!js_is_object(src))
        return web_type_error(w, "parameter 1 is not an object.");
    bool sync = false;
    JSValue m = js_get_v(cx, src, js_well_known(cx, S("asyncIterator")));
    if (js_is_exception(m))
        return m;
    if (js_is_nullish(m)) {
        sync = true;
        m    = js_get_v(cx, src, js_well_known(cx, S("iterator")));
        if (js_is_exception(m))
            return m;
    }
    if (!js_is_function(m))
        return web_type_error(w, "parameter 1 is not async iterable.");
    JSValue it = js_call(cx, m, src, 0, NULL);
    if (js_is_exception(it))
        return it;
    if (!js_is_object(it))
        return web_type_error(w, "The iterator method did not return an object");
    JSValue next = js_get(cx, it, S("next"));
    if (js_is_exception(next))
        return next;
    From* f    = web_state_new(w->w, sizeof *f, from_trace, NULL);
    JSValue fv = f->s.self;
    f->it      = it;
    f->next    = next;
    f->sync    = sync;
    f->stream  = web_readable(w->w, from_pull, from_cancel, fv, 0, false);
    return f->stream;
}

typedef struct Iter {
    WebState s;
    JSValue reader, ongoing;
    bool finished, keep;
} Iter;

/**
 * Mark the reader and the ongoing promise of an async iterator.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void iter_trace(JSTracer* t, void* p) {
    js_trace(t, ((Iter*)p)->reader);
    js_trace(t, ((Iter*)p)->ongoing);
}

/**
 * Chunk steps of next(); d is [iterator, promise].
 * @param w (Web*)
 * @param d (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void it_chunk(Web* w, JSValue d, JSValue c) {
    js_resolve(w->cx, js_get_index(w->cx, d, 1), read_result(w, c, false));
}

/**
 * Mark the iterator as finished and release its reader; d is [iterator, promise].
 * @param w (Web*)
 * @param d (JSValue)
 * @return (void)
 */
static void it_end(Web* w, JSValue d) {
    Iter* i     = OP(js_get_index(w->cx, d, 0));
    i->finished = true;
    web_reader_release(w, i->reader);
}

/**
 * Close steps of next(): resolve with {done: true}.
 * @param w (Web*)
 * @param d (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void it_close(Web* w, JSValue d, JSValue c) {
    it_end(w, d);
    js_resolve(w->cx, js_get_index(w->cx, d, 1), read_result(w, JS_UNDEFINED, true));
}

/**
 * Error steps of next(): reject with e.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void it_error(Web* w, JSValue d, JSValue e) {
    it_end(w, d);
    js_reject(w->cx, js_get_index(w->cx, d, 1), e);
}

static const ReadOps it_ops = {it_chunk, it_close, it_error};

/**
 * Step: run next() of the async iterator and return its promise.
 * @param w (Web*)
 * @param iv (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue it_next(Web* w, JSValue iv, JSValue v) {
    Iter* i = OP(iv);
    if (i->finished || !rd_of(i->reader)->stream)
        return web_resolved(w, read_result(w, JS_UNDEFINED, true));
    JSValue d[2] = {iv, js_promise_new(w->cx)};
    rd_read(w, i->reader, (ReadReq){&it_ops, js_array(w->cx, d, 2)});
    return d[1];
}

/**
 * Step: return the {value, done: true} result of return().
 * @param w (Web*)
 * @param value (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue it_value(Web* w, JSValue value, JSValue v) { return read_result(w, value, true); }

/**
 * Step: run return(); d is [iterator, value].
 * @param w (Web*)
 * @param d (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue it_return(Web* w, JSValue d, JSValue v) {
    Iter* i       = OP(js_get_index(w->cx, d, 0));
    JSValue value = js_get_index(w->cx, d, 1), p;
    if (i->finished)
        return read_result(w, value, true);
    i->finished = true;
    if (!rd_of(i->reader)->stream)
        return read_result(w, value, true);
    if (i->keep) {
        rd_release(w, i->reader);
        return read_result(w, value, true);
    }
    p = rs_cancel(w, rd_of(i->reader)->stream, value);
    rd_release(w, i->reader);
    return web_react(w, p, it_value, rethrow, value);
}

/**
 * next() (magic 0) and return() (magic 1) of the async iterator; calls queue up in order.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue it_method(JSCall* c) {
    Web* w  = web_of(c->cx);
    Iter* i = w && w->rt->state_class ? js_opaque(c->this_val, w->rt->state_class) : NULL;
    if (!i || i->s.trace != iter_trace) {
        js_throw_error(c->cx, JS_TYPE_ERROR, "Illegal invocation");
        return web_rejected(w, js_take_exception(c->cx));
    }
    JSValue iv = c->this_val, d = iv, p;
    if (c->magic) {
        JSValue a[2] = {iv, js_argn(c, 0)};
        d            = js_array(c->cx, a, 2);
    }
    WebStep f = c->magic ? it_return : it_next;
    if (i->ongoing && pending(i->ongoing))
        p = web_react(w, i->ongoing, f, f, d);
    else
        p = web_resolved(w, f(w, d, JS_UNDEFINED));
    i->ongoing = p;
    return p;
}

WEB_OP(ReadableStream, values) {
    Web* me       = w->w;
    JSContext* cx = me->cx;
    static const char key;
    bool keep = false;
    JSValue o = w->a[0].has ? w->a[0].v : JS_UNDEFINED;
    if (!js_is_nullish(o)) {
        if (!js_is_object(o))
            return web_type_error(
                w, "The provided value is not of type 'ReadableStreamIteratorOptions'.");
        JSValue k = js_get(cx, o, S("preventCancel"));
        if (js_is_exception(k))
            return k;
        keep = js_to_bool(cx, k);
    }
    if (web_stream_locked(w->this_val))
        return web_type_error(w, "ReadableStreamDefaultReader constructor can only accept readable "
                                 "streams that are not yet locked to a reader");
    JSValue proto = *web_same(me, me, WI_Window, &key);
    if (!proto) {
        proto = js_object_proto(cx, js_async_iterator_proto(cx));
        js_define(cx, proto, S("next"), js_function(cx, S("next"), it_method, 0, 0, NULL), JS_WEC);
        js_define(cx, proto, S("return"), js_function(cx, S("return"), it_method, 1, 1, NULL),
                  JS_WEC);
        js_define_v(cx, proto, js_well_known(cx, S("toStringTag")),
                    js_string(cx, S("ReadableStream AsyncIterator")), JS_CONFIGURABLE);
        *web_same(me, me, WI_Window, &key) = proto;
    }
    Iter* i    = web_state_new(me, sizeof *i, iter_trace, NULL);
    JSValue iv = i->s.self;
    js_set_proto(cx, iv, proto);
    i->keep   = keep;
    i->reader = rd_acquire(me, w->this_val, false);
    return iv;
}

typedef struct Link {
    WebState s;
    JSValue end, peer;
    Web* to;
} Link;

/**
 * Mark both ends of a transferred stream.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void link_trace(JSTracer* t, void* p) {
    js_trace(t, ((Link*)p)->end);
    js_trace(t, ((Link*)p)->peer);
}

/**
 * Return the realm that a stream was moved to, NULL if it is gone.
 * @param w (Web*)
 * @param l (Link*)
 * @return (Web*)
 */
static Web* link_to(Web* w, Link* l) { return web_of_live(w->rt, l->to); }

/**
 * Return a structured clone of v for the realm to; JS_EXCEPTION with a pending error in from.
 * @param from (Web*)
 * @param to (Web*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue cross(Web* from, Web* to, JSValue v) {
    if (from == to && !js_is_object(v))
        return v;
    JSValue r = js_structured_clone(from->cx, to->cx, v, NULL, 0, NULL);
    return js_is_exception(r) ? JS_EXCEPTION : r;
}

/**
 * Clone an error for the realm to; one that cannot be cloned becomes undefined.
 * @param from (Web*)
 * @param to (Web*)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue cross_error(Web* from, Web* to, JSValue e) {
    JSValue r = cross(from, to, e);
    if (!js_is_exception(r))
        return r;
    web_take(from);
    return JS_UNDEFINED;
}

/**
 * Chunk steps of a transferred readable: enqueue a clone in the new realm.
 * @param w (Web*)
 * @param lv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void link_chunk(Web* w, JSValue lv, JSValue c) {
    Link* l = OP(lv);
    Web* to = link_to(w, l);
    if (!to)
        return;
    JSValue v = cross(w, to, c);
    if (js_is_exception(v)) {
        JSValue e = web_take(w);
        web_readable_error(to, l->peer, cross_error(w, to, e));
        web_handled(w, rs_cancel(w, rd_of(l->end)->stream, e));
        return;
    }
    if (!web_readable_enqueue(to, l->peer, v))
        web_take(to);
}

/**
 * Close steps of a transferred readable: close the stream in the new realm.
 * @param w (Web*)
 * @param lv (JSValue)
 * @param c (JSValue)
 * @return (void)
 */
static void link_close(Web* w, JSValue lv, JSValue c) {
    Link* l = OP(lv);
    Web* to = link_to(w, l);
    if (to)
        web_readable_close(to, l->peer);
}

/**
 * Error steps of a transferred readable: error the stream in the new realm.
 * @param w (Web*)
 * @param lv (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void link_error(Web* w, JSValue lv, JSValue e) {
    Link* l = OP(lv);
    Web* to = link_to(w, l);
    if (to)
        web_readable_error(to, l->peer, cross_error(w, to, e));
}

static const ReadOps link_ops = {link_chunk, link_close, link_error};

/**
 * Pull algorithm in the new realm: read from the original stream.
 * @param to (Web*)
 * @param lv (JSValue)
 * @param ctl (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue link_pull(Web* to, JSValue lv, JSValue ctl, JSValue b) {
    Link* l = OP(lv);
    rd_read(rd_of(l->end)->o.w, l->end, (ReadReq){&link_ops, lv});
    return JS_UNDEFINED;
}

/**
 * Cancel algorithm in the new realm: cancel the original stream.
 * @param to (Web*)
 * @param lv (JSValue)
 * @param reason (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue link_cancel(Web* to, JSValue lv, JSValue reason, JSValue b) {
    Link* l  = OP(lv);
    Web* old = rd_of(l->end)->o.w;
    web_handled(old, rs_cancel(old, rd_of(l->end)->stream, cross_error(to, old, reason)));
    return JS_UNDEFINED;
}

/**
 * Move a ReadableStream to the realm to; with check only say if it can move (0 = locked).
 * @param to (Web*)
 * @param self (void*)
 * @param check (bool)
 * @return (JSValue)
 */
JSValue web_readable_transfer(Web* to, void* self, bool check) {
    RS* s = self;
    if (check)
        return web_stream_locked(s->o.self) ? 0 : JS_TRUE;
    Link* l    = web_state_new(to, sizeof *l, link_trace, NULL);
    JSValue lv = l->s.self;
    l->to      = to;
    l->end     = rd_acquire(s->o.w, s->o.self, false);
    l->peer    = web_readable_of(to, (WebIfaceId)s->o.iface, link_pull, link_cancel, lv, 0, false);
    return l->peer;
}

/**
 * Write algorithm in the new realm: write a clone to the original stream.
 * @param to (Web*)
 * @param lv (JSValue)
 * @param chunk (JSValue)
 * @param c (JSValue)
 * @return (JSValue)
 */
static JSValue link_write(Web* to, JSValue lv, JSValue chunk, JSValue c) {
    Link* l   = OP(lv);
    Web* old  = ww_of(l->end)->o.w;
    JSValue v = cross(to, old, chunk);
    if (js_is_exception(v)) {
        JSValue e = web_take(to);
        web_handled(old, ws_abort(old, ww_of(l->end)->stream, cross_error(to, old, e)));
        return js_throw(to->cx, e);
    }
    return ww_write(old, l->end, v);
}

/**
 * Close algorithm in the new realm: close the original stream.
 * @param to (Web*)
 * @param lv (JSValue)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue link_end(Web* to, JSValue lv, JSValue a, JSValue b) {
    Link* l = OP(lv);
    return ww_close_propagate(ww_of(l->end)->o.w, l->end);
}

/**
 * Abort algorithm in the new realm: abort the original stream.
 * @param to (Web*)
 * @param lv (JSValue)
 * @param reason (JSValue)
 * @param b (JSValue)
 * @return (JSValue)
 */
static JSValue link_abort(Web* to, JSValue lv, JSValue reason, JSValue b) {
    Link* l  = OP(lv);
    Web* old = ww_of(l->end)->o.w;
    web_handled(old, ws_abort(old, ww_of(l->end)->stream, cross_error(to, old, reason)));
    return JS_UNDEFINED;
}

/**
 * Move a WritableStream to the realm to; with check only say if it can move (0 = locked).
 * @param to (Web*)
 * @param self (void*)
 * @param check (bool)
 * @return (JSValue)
 */
JSValue web_writable_transfer(Web* to, void* self, bool check) {
    WS* s = self;
    if (check)
        return s->writer || s->detached ? 0 : JS_TRUE;
    Link* l    = web_state_new(to, sizeof *l, link_trace, NULL);
    JSValue lv = l->s.self;
    l->to      = to;
    l->end     = ww_acquire(s->o.w, s->o.self);
    return web_writable_of(to, (WebIfaceId)s->o.iface, link_write, link_end, link_abort, lv);
}

/**
 * Move both sides of a TransformStream to the realm to; check as for the others.
 * @param to (Web*)
 * @param self (void*)
 * @param check (bool)
 * @return (JSValue)
 */
JSValue web_transform_transfer(Web* to, void* self, bool check) {
    TS* s = self;
    RS* r = rs_of(s->readable);
    WS* x = ws_of(s->writable);
    if (check)
        return r->reader || x->writer ? 0 : JS_TRUE;
    TS* n       = web_obj_new(to, WI_TransformStream, sizeof *n);
    JSValue nv  = n->o.self;
    n->readable = web_readable_transfer(to, r, false);
    n->writable = web_writable_transfer(to, x, false);
    return nv;
}
