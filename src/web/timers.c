#include "event.h"

/**
 * Queue fn to run from the event loop after delay ms; data is kept alive.
 * @param w (Web*)
 * @param fn (WebTaskFn)
 * @param data (JSValue)
 * @param ud (void*)
 * @param delay (f64)
 * @return (void)
 */
void web_post_task(Web* w, WebTaskFn fn, JSValue data, void* ud, f64 delay) {
    if (w->dead)
        return;
    vec_push(&w->tasks, (WebTask){fn, data, ud, delay > 0 ? now_ms() + delay : 0});
}

/**
 * Return true if a comes first: earlier due time, then earlier sequence number.
 * @param a (const Due*)
 * @param b (const Due*)
 * @return (bool)
 */
static bool before(const Due* a, const Due* b) {
    return a->due < b->due || (a->due == b->due && a->seq < b->seq);
}

/**
 * Add an entry to the binary heap of due timers.
 * @param w (Web*)
 * @param d (Due)
 * @return (void)
 */
static void heap_push(Web* w, Due d) {
    vec_push(&w->heap, d);
    Due* h   = w->heap.p;
    size_t i = w->heap.n - 1;
    while (i && before(&d, &h[(i - 1) / 2])) {
        h[i] = h[(i - 1) / 2];
        i    = (i - 1) / 2;
    }
    h[i] = d;
}

/**
 * Remove the first entry of the heap, which must not be empty.
 * @param w (Web*)
 * @return (void)
 */
static void heap_pop(Web* w) {
    Due *h = w->heap.p, d = vec_pop(&w->heap);
    size_t n = w->heap.n, i = 0;
    if (!n)
        return;
    for (size_t c; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && before(&h[c + 1], &h[c]))
            c++;
        if (!before(&h[c], &d))
            break;
        h[i] = h[c];
    }
    h[i] = d;
}

/**
 * Return the live timer with this id by binary search, or NULL.
 * @param w (Web*)
 * @param id (i32)
 * @return (WebTimer*)
 */
static WebTimer* find(Web* w, i32 id) {
    size_t lo = 0, hi = w->timers.n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (w->timers.p[m].id < id)
            lo = m + 1;
        else
            hi = m;
    }
    return lo < w->timers.n && w->timers.p[lo].id == id && !w->timers.p[lo].dead ? &w->timers.p[lo]
                                                                                 : NULL;
}

/**
 * Mark a timer dead and compact the list when half of it is dead; t is invalid after that.
 * @param w (Web*)
 * @param t (WebTimer*)
 * @return (void)
 */
static void kill_timer(Web* w, WebTimer* t) {
    t->dead = true;
    t->fn = t->args = 0;
    if (++w->timers_dead < 64 || w->timers_dead * 2 < w->timers.n)
        return;
    size_t k = 0;
    for (size_t i = 0; i < w->timers.n; i++)
        if (!w->timers.p[i].dead)
            w->timers.p[k++] = w->timers.p[i];
    w->timers.n    = k;
    w->timers_dead = 0;
}

/**
 * Return the delay in ms: at least 0, and at least 4 above nesting level 5.
 * @param nesting (int)
 * @param ms (f64)
 * @return (f64)
 */
static f64 clamp(int nesting, f64 ms) {
    if (!(ms > 0))
        ms = 0;
    return nesting > 5 && ms < 4 ? 4 : ms;
}

/**
 * Tell whether the policy of a realm lets a timer have a string for a handler.
 * @param w (Web*)
 * @param code (Str)
 * @return (bool)
 */
static bool may_compile(Web* w, Str code) {
    return w->worker ? web_worker_evals(w) : !w->page || page_csp_eval(w->page, code);
}

/**
 * Implement setTimeout() and setInterval(): return the new timer id.
 * @param w (WCall*)
 * @param repeat (bool)
 * @return (JSValue)
 */
static JSValue set_timer(WCall* w, bool repeat) {
    Web* me = w->w;
    f64 ms  = w->a[1].i;
    if (!js_is_function(w->a[0].v) && !may_compile(me, w->a[0].s))
        return js_int(0);
    int nesting = me->nesting + 1;
    WebTimer t  = {.id       = ++me->timer_id,
                   .interval = ms > 0 ? ms : 0,
                   .nesting  = nesting,
                   .seq      = ++me->timer_seq,
                   .repeat   = repeat};
    t.fn        = js_is_function(w->a[0].v) ? w->a[0].v : web_str(me, w->a[0].s);
    if (w->argc > 2) {
        JSValue a = js_array(w->cx, NULL, 0);
        for (int i = 2; i < w->argc; i++)
            js_array_push(w->cx, a, w->a[i].v);
        t.args = a;
    }
    t.due = now_ms() + clamp(nesting - 1, ms);
    vec_push(&me->timers, t);
    heap_push(me, (Due){t.due, t.seq, t.id});
    return js_int(t.id);
}

/**
 * Implement clearTimeout() and clearInterval(); unknown ids are ignored.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue clear_timer(WCall* w) {
    WebTimer* t = find(w->w, w->a[0].i);
    if (t)
        kill_timer(w->w, t);
    return JS_UNDEFINED;
}

WEB_OP(WindowOrWorkerGlobalScope, setTimeout) { return set_timer(w, false); }

WEB_OP(WindowOrWorkerGlobalScope, setInterval) { return set_timer(w, true); }

WEB_OP(WindowOrWorkerGlobalScope, clearTimeout) { return clear_timer(w); }

WEB_OP(WindowOrWorkerGlobalScope, clearInterval) { return clear_timer(w); }

WEB_OP(WindowOrWorkerGlobalScope, queueMicrotask) {
    js_enqueue_job(web_fn_realm(w->w, w->a[0].v)->cx, w->a[0].v, 0, NULL);
    return JS_UNDEFINED;
}

/**
 * Run the handler of a timer and schedule it again if it is an interval.
 * @param w (Web*)
 * @param id (i32)
 * @return (void)
 */
static void run_timer(Web* w, i32 id) {
    WebTimer* t = find(w, id);
    if (!t)
        return;
    JSValue fn = t->fn, args = t->args, argv[16], *av = argv;
    int nesting = t->nesting;
    bool repeat = t->repeat;
    if (!repeat)
        kill_timer(w, t);
    i64 n = args ? js_length(w->cx, args) : 0;
    if (n > 16) {
        av = argv;
        n  = MIN(n, 16);
    }
    for (i64 i = 0; i < n; i++)
        argv[i] = js_get_index(w->cx, args, (u32)i);
    w->nesting = nesting;
    if (js_is_function(fn)) {
        if (args && js_length(w->cx, args) > 16) {
            JSValue a[2] = {web_window(w), args};
            web_call_report(w, js_get(w->cx, fn, S("apply")), fn, 2, a);
        } else
            web_call_report(w, fn, web_window(w), (int)n, av);
    } else {
        Arena a = {0};
        web_run_script(w, arena_str(&a, js_str_atomic(w->cx, fn)), w->doc ? w->doc->url : S(""), 1,
                       NULL);
        arena_free(&a);
    }
    w->nesting = 0;
    if (w->dead || !repeat || !(t = find(w, id)))
        return;
    t->nesting = nesting + 1;
    t->seq     = ++w->timer_seq;
    t->due     = now_ms() + clamp(t->nesting - 1, t->interval);
    heap_push(w, (Due){t->due, t->seq, t->id});
}

/**
 * Remove heap entries of timers that were cleared or scheduled anew from the top.
 * @param w (Web*)
 * @return (void)
 */
static void drop_stale(Web* w) {
    while (w->heap.n) {
        WebTimer* t = find(w, w->heap.p[0].id);
        if (t && t->seq == w->heap.p[0].seq)
            return;
        heap_pop(w);
    }
}

/**
 * Return when a timer runs: in a tab that is loaded and out of sight, at full
 * seconds only, unless it plays something or holds a call, in any of its frames.
 * @param w (Web*)
 * @param due (f64) now_ms() time
 * @return (f64)
 */
static f64 runs_at(Web* w, f64 due) {
    return page_rests(w->page) && !web_av_live(w) && !page_keeps_pace(w->page)
               ? ceil(due / 1000) * 1000
               : due;
}

/**
 * Return when w needs web_run_timers next, in now_ms() time; INFINITY if idle.
 * @param w (Web*)
 * @return (f64)
 */
f64 web_own_next_timer(Web* w) {
    if (w->dead)
        return INFINITY;
    drop_stale(w);
    f64 at = w->heap.n ? runs_at(w, w->heap.p[0].due) : INFINITY;
    for (size_t i = w->task_head; i < w->tasks.n; i++)
        at = MIN(at, w->tasks.p[i].due);
    if (w->idle.n)
        at = MIN(at, w->idle_at);
    if (web_inbox_due(w))
        at = 0;
    else if (w->background || web_workers_busy(w))
        at = MIN(at, now_ms() + 5);
    else if (web_audio_runs(w))
        at = MIN(at, now_ms() + 500);
    f64 wait = js_async_wait_ms(w->rt->rt);
    if (wait >= 0 && isfinite(wait))
        at = MIN(at, now_ms() + wait);
    return at;
}

static void run_idle(Web* w, f64 now);

/**
 * Run the messages, tasks, timers and idle callbacks due at now; true if any ran.
 * @param w (Web*)
 * @param now (f64)
 * @return (bool)
 */
bool web_own_timers(Web* w, f64 now) {
    if (w->dead)
        return false;
    JSValue hold = js_global(w->cx);
    bool any     = false;
    if (w->rt->depth == 0) {
        web_collect(w);
        web_microtasks(w);
    }
    if (web_inbox_due(w)) {
        web_inbox_run(w);
        any = true;
        if (w->dead)
            return true;
    }
    size_t end = w->tasks.n;
    for (size_t i = w->task_head; i < end && !w->dead; i++) {
        WebTask t    = w->tasks.p[i];
        w->task_head = (u32)i + 1;
        if (t.due > now) {
            vec_push(&w->tasks, t);
            continue;
        }
        any = true;
        t.fn(w, t.data, t.ud);
        if (!w->dead && w->rt->depth == 0)
            web_microtasks(w);
    }
    if (w->dead)
        return any;
    if (w->task_head == w->tasks.n)
        w->task_head = 0, w->tasks.n = 0;
    else if (w->task_head > 256) {
        memmove(w->tasks.p, w->tasks.p + w->task_head,
                (w->tasks.n - w->task_head) * sizeof *w->tasks.p);
        w->tasks.n -= w->task_head;
        w->task_head = 0;
    }
    u64 last = w->timer_seq;
    for (;;) {
        drop_stale(w);
        if (!w->heap.n || runs_at(w, w->heap.p[0].due) > now || w->heap.p[0].seq > last)
            break;
        i32 id = w->heap.p[0].id;
        heap_pop(w);
        any = true;
        run_timer(w, id);
        if (w->dead)
            return true;
    }
    if (!any && w->idle.n && w->idle_at <= now && (!w->page || !page_tasks_wait(w->page))) {
        run_idle(w, now);
        any = true;
    }
    __asm__ volatile("" : : "r"(hold));
    return any;
}

WEB_OP(AnimationFrameProvider, requestAnimationFrame) {
    Web* me = w->w;
    if (me->nraf == me->craf) {
        me->craf = me->craf ? me->craf * 2 : 8;
        me->raf  = xreallocarray(me->raf, me->craf, sizeof *me->raf);
    }
    me->raf[me->nraf].id   = ++me->raf_id;
    me->raf[me->nraf++].fn = w->a[0].v;
    if (me->page && !me->raf_running)
        page_mark_dirty(me->page);
    return js_number(me->raf_id);
}

WEB_OP(AnimationFrameProvider, cancelAnimationFrame) {
    for (u32 i = 0; i < w->w->nraf; i++)
        if ((u32)w->w->raf[i].id == w->a[0].u)
            w->w->raf[i].fn = 0;
    return JS_UNDEFINED;
}

/**
 * Return the time origin of w in now_ms() time.
 * @param w (Web*)
 * @return (f64)
 */
f64 web_time_origin(Web* w) { return w->time_origin; }

/**
 * Return true if animation frame callbacks, new observations or font events are waiting.
 * @param w (Web*)
 * @return (bool)
 */
bool web_own_wants_frame(Web* w) {
    return !w->dead && (w->nraf > 0 || w->observe_new || w->fonts_due);
}

/**
 * Run the animation frame callbacks that were there at the call; false if there were none.
 * @param w (Web*)
 * @param now (f64)
 * @return (bool)
 */
bool web_own_animation_frames(Web* w, f64 now) {
    if (w->dead || !w->nraf)
        return false;
    u32 n        = w->nraf;
    JSValue hold = js_global(w->cx), ts = js_number(floor((now - w->time_origin) * 10) / 10);
    w->raf_running = true;
    for (u32 i = 0; i < n && !w->dead; i++)
        if (w->raf[i].fn) {
            JSValue fn   = w->raf[i].fn;
            w->raf[i].fn = 0;
            web_call_report(w, fn, web_window(w), 1, &ts);
        }
    if (w->dead)
        return true;
    memmove(w->raf, w->raf + n, (w->nraf - n) * sizeof *w->raf);
    w->nraf -= n;
    w->raf_running = false;
    __asm__ volatile("" : : "r"(hold));
    return true;
}

typedef struct Idle {
    WebObj o;
    f64 deadline;
    bool timed_out;
} Idle;

WEB_CLASS(IdleDeadline, .trace = NULL);

WEB_OP(IdleDeadline, timeRemaining) {
    f64 left = ((Idle*)w->self)->deadline - now_ms();
    return js_number(left > 0 ? floor(left * 10) / 10 : 0);
}

WEB_GET(IdleDeadline, didTimeout) { return js_bool(((Idle*)w->self)->timed_out); }

WEB_OP(Window, requestIdleCallback) {
    Web* me     = w->w;
    u32 timeout = w->a[1].dict[WD_IdleRequestOptions_timeout].u;
    vec_push(&me->idle, (WebTimer){.id  = ++me->timer_id,
                                   .fn  = w->a[0].v,
                                   .due = timeout ? now_ms() + timeout : INFINITY});
    return js_int(me->timer_id);
}

WEB_OP(Window, cancelIdleCallback) {
    for (size_t i = 0; i < w->w->idle.n; i++)
        if ((u32)w->w->idle.p[i].id == w->a[0].u) {
            vec_remove(&w->w->idle, i);
            break;
        }
    return JS_UNDEFINED;
}

/**
 * Run idle callbacks for at most 50 ms or until the next timer is due.
 * @param w (Web*)
 * @param now (f64)
 * @return (void)
 */
static void run_idle(Web* w, f64 now) {
    f64 until  = now_ms() + 50;
    w->idle_at = until;
    if (w->heap.n)
        until = MIN(until, w->heap.p[0].due);
    size_t n = w->idle.n;
    for (size_t i = 0; i < n && w->idle.n && !w->dead; i++) {
        WebTimer t = w->idle.p[0];
        vec_remove(&w->idle, 0);
        Idle* d      = web_obj_new(w, WI_IdleDeadline, sizeof *d);
        d->timed_out = t.due <= now;
        d->deadline  = d->timed_out ? 0 : until;
        web_call_report(w, t.fn, web_window(w), 1, &d->o.self);
        if (now_ms() > until)
            break;
    }
    if (!w->idle.n)
        w->idle_at = 0;
}

/**
 * Mark the callbacks and data of all timers and tasks of w.
 * @param t (JSTracer*)
 * @param w (Web*)
 * @return (void)
 */
void web_timers_trace(JSTracer* t, Web* w) {
    for (size_t i = 0; i < w->timers.n; i++) {
        js_trace(t, w->timers.p[i].fn);
        js_trace(t, w->timers.p[i].args);
    }
    for (size_t i = 0; i < w->idle.n; i++)
        js_trace(t, w->idle.p[i].fn);
    for (u32 i = 0; i < w->nraf; i++)
        js_trace(t, w->raf[i].fn);
    for (size_t i = w->task_head; i < w->tasks.n; i++)
        js_trace(t, w->tasks.p[i].data);
}

/**
 * Free the timer and task lists of w.
 * @param w (Web*)
 * @return (void)
 */
void web_timers_free(Web* w) {
    vec_free(&w->timers);
    vec_free(&w->heap);
    vec_free(&w->idle);
    vec_free(&w->tasks);
    free(w->raf);
}

/**
 * Fire a PromiseRejectionEvent at the window; an unhandled one is also reported.
 * @param w (Web*)
 * @param promise (JSValue)
 * @param reason (JSValue)
 * @param type (const char*)
 * @param cancelable (bool)
 * @return (void)
 */
static void rejection_event(Web* w, JSValue promise, JSValue reason, const char* type,
                            bool cancelable) {
    WebEvent* e = web_event_new(w, WI_PromiseRejectionEvent, str_c(type),
                                (EventInit){.cancelable = cancelable});
    web_event_set(e, "promise", promise);
    web_event_set(e, "reason", reason);
    bool handled = !web_dispatch(w, web_window(w), e);
    if (cancelable && !handled && !w->dead)
        web_report_rejection(w, reason);
}

/**
 * Task: fire rejectionhandled for a promise.
 * @param w (Web*)
 * @param promise (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void handled_task(Web* w, JSValue promise, void* ud) {
    JSValue r = JS_UNDEFINED;
    js_promise_state(promise, &r);
    rejection_event(w, promise, r, "rejectionhandled", false);
}

/**
 * Host hook: track promises rejected without a handler and those handled later.
 * @param cx (JSContext*)
 * @param promise (JSValue)
 * @param reason (JSValue)
 * @param handled (bool)
 * @return (void)
 */
void web_promise_rejection(JSContext* cx, JSValue promise, JSValue reason, bool handled) {
    Web* w = web_of(cx);
    if (!w || w->dead)
        return;
    if (!handled) {
        vec_push(&w->rejected, promise);
        return;
    }
    for (size_t i = 0; i < w->rejected.n; i++)
        if (w->rejected.p[i] == promise) {
            vec_remove(&w->rejected, i);
            return;
        }
    if (w->telling == promise) {
        w->telling = 0;
        return;
    }
    for (size_t i = 0; i < w->reported.n; i++)
        if (w->reported.p[i] == promise) {
            vec_remove(&w->reported, i);
            web_post_task(w, handled_task, promise, NULL, 0);
            return;
        }
}

/**
 * "Notify about rejected promises": the batch of one checkpoint.
 * @param w (Web*)
 * @param batch (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void rejected_task(Web* w, JSValue batch, void* ud) {
    for (i64 k = 0, n = js_length(w->cx, batch); k < n && !w->dead; k++) {
        JSValue p = js_get_index(w->cx, batch, (u32)k), r = JS_UNDEFINED;
        if (js_promise_state(p, &r) != 2 || js_promise_handled(p))
            continue;
        if (web_error_muted(w, r)) {
            web_report_rejection(w, r);
            continue;
        }
        w->telling = p;
        rejection_event(w, p, r, "unhandledrejection", true);
        if (w->dead)
            return;
        if (w->telling == p) {
            if (w->reported.n > 1000)
                vec_remove(&w->reported, 0);
            vec_push(&w->reported, p);
        }
        w->telling = 0;
    }
}

/**
 * Perform a microtask checkpoint, unless script or another checkpoint is running.
 * @param w (Web*)
 * @return (void)
 */
void web_microtasks(Web* w) {
    WebRT* rt = w->rt;
    if (rt->depth || rt->in_checkpoint || web_audio_in_block(w))
        return;
    Web* was          = web_world_set(rt, NULL);
    w->nesting        = 0;
    rt->in_checkpoint = true;
    js_run_jobs(rt->rt);
    for (size_t i = 0; i < rt->webs.n; i++) {
        Web* x = rt->webs.p[i];
        web_idb_checkpoint(x);
        if (!x->rejected.n)
            continue;
        JSValue batch = js_array(x->cx, x->rejected.p, (u32)x->rejected.n);
        x->rejected.n = 0;
        web_post_task(x, rejected_task, batch, NULL, 0);
    }
    rt->in_checkpoint = false;
    if (!w->dead)
        web_selection_sync(w);
    rt->world = was;
}

/**
 * Perform a microtask checkpoint if no script is left on the stack.
 * @param w (Web*)
 * @return (void)
 */
void web_after_callback(Web* w) {
    if (w->rt->depth == 0)
        web_microtasks(w);
}

/**
 * End what web_enter began; the outermost call performs a microtask checkpoint.
 * @param w (Web*)
 * @return (void)
 */
void web_leave(Web* w) {
    w->rt->depth--;
    web_after_callback(w);
}
