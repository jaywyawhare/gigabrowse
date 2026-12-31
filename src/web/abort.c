#include "event.h"

typedef struct AbortAlgo {
    u32 id;
    void (*fn)(Web* w, void* ud, JSValue keep);
    void* ud;
    JSValue keep;
} AbortAlgo;

struct WebSignal {
    WebTarget t;
    bool aborted, dependent;
    JSValue reason;
    VEC(AbortAlgo) algos;
    VEC(JSValue) sources;
    VEC(JSWeak*) dependents;
};

/**
 * Mark the abort reason, the kept values of the algorithms and the source signals.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void signal_trace(JSTracer* t, void* p) {
    WebSignal* s = p;
    js_trace(t, s->reason);
    for (size_t i = 0; i < s->algos.n; i++)
        js_trace(t, s->algos.p[i].keep);
    for (size_t i = 0; i < s->sources.n; i++)
        js_trace(t, s->sources.p[i]);
}

/**
 * Free the lists and weak references of a collected signal.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void signal_finalize(JSRuntime* rt, void* p) {
    WebSignal* s = p;
    vec_free(&s->algos);
    vec_free(&s->sources);
    for (size_t i = 0; i < s->dependents.n; i++)
        js_weak_free(rt, s->dependents.p[i]);
    vec_free(&s->dependents);
}

WEB_CLASS(AbortSignal, .trace = signal_trace, .finalize = signal_finalize);
#define SIG ((WebSignal*)w->self)

/**
 * Tell whether the signal has been aborted.
 * @param s (WebSignal*)
 * @return (bool)
 */
bool web_signal_aborted(WebSignal* s) { return s->aborted; }

/**
 * Return the abort reason, or undefined while the signal is not aborted.
 * @param s (WebSignal*)
 * @return (JSValue)
 */
JSValue web_signal_reason(WebSignal* s) { return s->aborted ? s->reason : JS_UNDEFINED; }

/**
 * Register fn to run once on abort, with keep held alive; the id returned undoes it.
 * @param s (WebSignal*)
 * @param fn (void (*)(Web* w, void* ud, JSValue keep))
 * @param ud (void*)
 * @param keep (JSValue)
 * @return (u32)
 */
u32 web_signal_add(WebSignal* s, void (*fn)(Web* w, void* ud, JSValue keep), void* ud,
                   JSValue keep) {
    static _Thread_local u32 ids;
    vec_push(&s->algos, (AbortAlgo){++ids, fn, ud, keep});
    if (s->dependent)
        web_keep(s->t.o.w, s);
    return ids;
}

/**
 * Drop the abort algorithm with this id; an unknown id is ignored.
 * @param s (WebSignal*)
 * @param id (u32)
 * @return (void)
 */
void web_signal_remove(WebSignal* s, u32 id) {
    for (size_t i = 0; i < s->algos.n; i++)
        if (s->algos.p[i].id == id) {
            vec_remove(&s->algos, i);
            break;
        }
    if (s->dependent && !s->algos.n && !s->t.ls.n)
        web_unkeep(s->t.o.w, s);
}

/**
 * Create a signal that is not aborted; the garbage collector owns it.
 * @param w (Web*)
 * @return (WebSignal*)
 */
WebSignal* web_signal_new(Web* w) {
    WebSignal* s = web_obj_new(w, WI_AbortSignal, sizeof *s);
    s->reason    = JS_UNDEFINED;
    return s;
}

/**
 * Run and drop all abort algorithms, then fire "abort" at the signal.
 * @param s (WebSignal*)
 * @return (void)
 */
static void run_abort(WebSignal* s) {
    Web* w       = s->t.o.w;
    JSValue keep = s->t.o.self;
    while (s->algos.n) {
        AbortAlgo a = s->algos.p[0];
        vec_remove(&s->algos, 0);
        a.fn(w, a.ud, a.keep);
        if (js_has_exception(w->cx))
            web_report_pending(w);
    }
    if (web_has_listener(w, S("abort")))
        web_fire(w, keep, S("abort"), (EventInit){0});
    web_unkeep(w, s);
}

/**
 * Abort the signal and its dependents, once; an undefined reason becomes an AbortError.
 * @param s (WebSignal*)
 * @param reason (JSValue)
 * @return (void)
 */
void web_signal_abort(WebSignal* s, JSValue reason) {
    if (s->aborted)
        return;
    Web* w      = s->t.o.w;
    s->reason   = js_is_undefined(reason)
                      ? web_dom_exception(w, S("AbortError"), S("signal is aborted without reason"))
                      : reason;
    s->aborted  = true;
    JSValue run = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < s->dependents.n; i++) {
        WebSignal* d = web_unwrap(js_weak_get(s->dependents.p[i]), WI_AbortSignal);
        if (!d || d->aborted)
            continue;
        d->aborted = true;
        d->reason  = s->reason;
        js_array_push(w->cx, run, d->t.o.self);
    }
    run_abort(s);
    for (i64 i = 0, n = js_length(w->cx, run); i < n; i++)
        run_abort(web_unwrap(js_get_index(w->cx, run, (u32)i), WI_AbortSignal));
}

WEB_GET(AbortSignal, aborted) { return js_bool(SIG->aborted); }

WEB_GET(AbortSignal, reason) { return SIG->reason; }

WEB_OP(AbortSignal, throwIfAborted) {
    return SIG->aborted ? js_throw(w->cx, SIG->reason) : JS_UNDEFINED;
}

WEB_OP(AbortSignal, abort) {
    WebSignal* s = web_signal_new(w->w);
    web_signal_abort(s, w->a[0].v);
    return s->t.o.self;
}

/**
 * Task of AbortSignal.timeout(): abort with a TimeoutError if the signal is still alive.
 * @param w (Web*)
 * @param sig (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void timed_out(Web* w, JSValue sig, void* ud) {
    WebSignal* s = web_unwrap(js_weak_get(ud), WI_AbortSignal);
    js_weak_free(js_runtime(w->cx), ud);
    if (s)
        web_signal_abort(s, web_dom_exception(w, S("TimeoutError"), S("signal timed out")));
}

WEB_OP(AbortSignal, timeout) {
    WebSignal* s = web_signal_new(w->w);
    web_post_task(w->w, timed_out, s->t.o.self, js_weak_new(js_runtime(w->cx), s->t.o.self),
                  (f64)w->a[0].ul);
    return s->t.o.self;
}

/**
 * Create a dependent signal over n signals; already aborted when one of them is.
 * @param w (Web*)
 * @param in (const JSValue*)
 * @param n (u32)
 * @return (JSValue)
 */
JSValue web_signal_any(Web* w, const JSValue* in, u32 n) {
    WebSignal* s = web_signal_new(w);
    for (u32 i = 0; i < n; i++) {
        WebSignal* x = web_unwrap(in[i], WI_AbortSignal);
        if (x->aborted) {
            s->aborted = true;
            s->reason  = x->reason;
            return s->t.o.self;
        }
    }
    s->dependent = n > 0;
    for (u32 i = 0; i < n; i++) {
        WebSignal* x = web_unwrap(in[i], WI_AbortSignal);
        for (size_t k = 0; k < (x->dependent ? x->sources.n : 1); k++) {
            JSValue src = x->dependent ? x->sources.p[k] : in[i];
            bool dup    = false;
            for (size_t j = 0; j < s->sources.n; j++)
                dup |= s->sources.p[j] == src;
            if (dup)
                continue;
            WebSignal* o = web_unwrap(src, WI_AbortSignal);
            if (o->dependents.n >= 32 && !(o->dependents.n & (o->dependents.n - 1))) {
                size_t m = 0;
                for (size_t j = 0; j < o->dependents.n; j++) {
                    JSWeak* d = o->dependents.p[j];
                    if (web_unwrap(js_weak_get(d), WI_AbortSignal))
                        o->dependents.p[m++] = d;
                    else
                        js_weak_free(js_runtime(w->cx), d);
                }
                o->dependents.n = m;
            }
            vec_push(&s->sources, src);
            vec_push(&o->dependents, js_weak_new(js_runtime(w->cx), s->t.o.self));
        }
    }
    return s->t.o.self;
}

WEB_OP(AbortSignal, any) {
    WSeq in    = w->a[0].seq;
    JSValue* v = arena_array(&w->ar, JSValue, in.n + 1);
    for (u32 i = 0; i < in.n; i++)
        v[i] = in.v[i].v;
    return web_signal_any(w->w, v, in.n);
}

/**
 * onabort or a listener on a dependent signal: script waits for it even without holding a
 * reference.
 * @param s (WebSignal*)
 * @return (void)
 */
void web_signal_observed(WebSignal* s) {
    if (s->dependent && !s->aborted)
        web_keep(s->t.o.w, s);
}

typedef struct Controller {
    WebObj o;
    JSValue signal;
} Controller;

/**
 * Mark the signal of an AbortController.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void controller_trace(JSTracer* t, void* p) { js_trace(t, ((Controller*)p)->signal); }

WEB_CLASS(AbortController, .trace = controller_trace);

WEB_CTOR(AbortController) {
    Controller* c = web_obj_new_ctor(w, sizeof *c);
    if (!c)
        return JS_EXCEPTION;
    c->signal = web_signal_new(w->w)->t.o.self;
    return c->o.self;
}

WEB_GET(AbortController, signal) { return ((Controller*)w->self)->signal; }

WEB_OP(AbortController, abort) {
    web_signal_abort(web_unwrap(((Controller*)w->self)->signal, WI_AbortSignal), w->a[0].v);
    return JS_UNDEFINED;
}

typedef struct DomEx {
    WebObj o;
    JSValue name, message, constraint;
    JSValue details;
    f64 quota, requested;
} DomEx;

/**
 * Mark the name and message strings.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void domex_trace(JSTracer* t, void* p) {
    js_trace(t, ((DomEx*)p)->name);
    js_trace(t, ((DomEx*)p)->message);
    js_trace(t, ((DomEx*)p)->constraint);
    js_trace(t, ((DomEx*)p)->details);
}

static JSValue domex_clone(Web* to, void* self);
static bool domex_save(Web* w, void* self, Buf* out);
static JSValue domex_load(Web* to, WebIfaceId id, Str s);
WEB_CLASS(DOMException, .trace = domex_trace, .clone = domex_clone, .save = domex_save,
          .load = domex_load);

static const struct {
    const char* name;
    int code;
} codes[] = {{"IndexSizeError", 1},
             {"HierarchyRequestError", 3},
             {"WrongDocumentError", 4},
             {"InvalidCharacterError", 5},
             {"NoModificationAllowedError", 7},
             {"NotFoundError", 8},
             {"NotSupportedError", 9},
             {"InUseAttributeError", 10},
             {"InvalidStateError", 11},
             {"SyntaxError", 12},
             {"InvalidModificationError", 13},
             {"NamespaceError", 14},
             {"InvalidAccessError", 15},
             {"TypeMismatchError", 17},
             {"SecurityError", 18},
             {"NetworkError", 19},
             {"AbortError", 20},
             {"URLMismatchError", 21},
             {"QuotaExceededError", 22},
             {"TimeoutError", 23},
             {"InvalidNodeTypeError", 24},
             {"DataCloneError", 25}};

/**
 * Fill in a DOMException, define its own "stack" property and return its JS object.
 * @param w (Web*)
 * @param x (DomEx*)
 * @param name (Str)
 * @param message (Str)
 * @return (JSValue)
 */
static JSValue domex_init(Web* w, DomEx* x, Str name, Str message) {
    JSContext* cx = w->cx;
    JSValue self  = x->o.self;
    x->quota = x->requested = NAN;
    x->name                 = js_string(cx, name);
    x->message              = js_string(cx, message);
    Arena a                 = {0};
    Str at                  = js_capture_stack(cx, &a, 0);
    Buf b                   = {0};
    buf_puts(&b, name.n ? name : S("Error"));
    if (message.n) {
        buf_puts(&b, S(": "));
        buf_puts(&b, message);
    }
    if (at.n) {
        if (at.p[0] != '\n')
            buf_putc(&b, '\n');
        buf_puts(&b, at);
    }
    js_define(cx, self, S("stack"), js_string(cx, buf_str(&b)), JS_WC);
    buf_free(&b);
    arena_free(&a);
    return self;
}

/**
 * Serialize for storage as "<length of the name> <name><message>".
 * @param w (Web*)
 * @param self (void*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool domex_save(Web* w, void* self, Buf* out) {
    DomEx* x = self;
    Str n    = js_str_atomic(w->cx, x->name);
    buf_printf(out, "%zu ", n.n);
    buf_puts(out, n);
    buf_puts(out, js_str_atomic(w->cx, x->message));
    return true;
}

/**
 * Rebuild a DOMException from the text domex_save wrote.
 * @param to (Web*)
 * @param id (WebIfaceId)
 * @param s (Str)
 * @return (JSValue)
 */
static JSValue domex_load(Web* to, WebIfaceId id, Str s) {
    size_t n = 0, i = 0;
    UNUSED(id);
    while (i < s.n && s.p[i] >= '0' && s.p[i] <= '9' && n < s.n)
        n = n * 10 + (size_t)(s.p[i++] - '0');
    i = MIN(i + 1, s.n);
    n = MIN(n, s.n - i);
    return web_dom_exception(to, str_sub(s, i, i + n), str_sub(s, i + n, s.n));
}

/**
 * Copy a DOMException into another realm for structured cloning, stack included.
 * @param to (Web*)
 * @param self (void*)
 * @return (JSValue)
 */
static JSValue domex_clone(Web* to, void* self) {
    DomEx *x = self, *n = web_obj_new(to, x->o.iface, sizeof *n);
    n->name      = x->name;
    n->message   = x->message;
    n->quota     = x->quota;
    n->requested = x->requested;
    JSValue st   = js_get(x->o.w->cx, x->o.self, S("stack"));
    if (js_is_exception(st))
        js_take_exception(x->o.w->cx);
    else
        js_define(to->cx, n->o.self, S("stack"), js_is_string(st) ? st : JS_UNDEFINED, JS_WC);
    return n->o.self;
}

WEB_CTOR(DOMException) {
    DomEx* x = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    return domex_init(w->w, x, w->a[1].s, w->a[0].s);
}

WEB_CTOR(QuotaExceededError) {
    DomEx* x = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    domex_init(w->w, x, S("QuotaExceededError"), w->a[0].s);
    const WVal *q = &w->a[1].dict[WD_QuotaExceededErrorOptions_quota],
               *r = &w->a[1].dict[WD_QuotaExceededErrorOptions_requested];
    if (q->has)
        x->quota = q->d;
    if (r->has)
        x->requested = r->d;
    if (x->quota < 0 || x->requested < 0)
        return web_range_error(w, "The '%s' member must not be negative.",
                               x->quota < 0 ? "quota" : "requested");
    if (x->quota > x->requested)
        return web_range_error(w, "'requested' must not be less than 'quota'.");
    return x->o.self;
}

WEB_GET(QuotaExceededError, quota) {
    f64 d = ((DomEx*)w->self)->quota;
    return isnan(d) ? JS_NULL : js_number(d);
}

WEB_GET(QuotaExceededError, requested) {
    f64 d = ((DomEx*)w->self)->requested;
    return isnan(d) ? JS_NULL : js_number(d);
}

WEB_GET(DOMException, name) { return ((DomEx*)w->self)->name; }

WEB_GET(DOMException, message) { return ((DomEx*)w->self)->message; }

WEB_GET(DOMException, code) {
    Str n = js_str_atomic(w->cx, ((DomEx*)w->self)->name);
    for (size_t i = 0; i < ARRAY_LEN(codes); i++)
        if (str_eq(n, str_c(codes[i].name)))
            return js_int(codes[i].code);
    return js_int(0);
}

/**
 * Create a DOMException, or a QuotaExceededError object for that name, without throwing it.
 * @param w (Web*)
 * @param name (Str)
 * @param message (Str)
 * @return (JSValue)
 */
JSValue web_dom_exception(Web* w, Str name, Str message) {
    return domex_init(
        w,
        web_obj_new(w,
                    str_eq(name, S("QuotaExceededError")) ? WI_QuotaExceededError : WI_DOMException,
                    sizeof(DomEx)),
        name, message);
}

/**
 * Make an OverconstrainedError.
 * @param w (Web*)
 * @param constraint (Str) the one that cannot be met
 * @param msg (Str)
 * @return (JSValue)
 */
JSValue web_overconstrained(Web* w, Str constraint, Str msg) {
    DomEx* x      = web_obj_new(w, WI_OverconstrainedError, sizeof *x);
    JSValue self  = domex_init(w, x, S("OverconstrainedError"), msg);
    x->constraint = web_str(w, constraint);
    return self;
}

WEB_CTOR(OverconstrainedError) {
    DomEx* x = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    domex_init(w->w, x, S("OverconstrainedError"), w->a[1].s);
    x->constraint = web_str(w->w, w->a[0].s);
    return x->o.self;
}

/**
 * Make an RTCError about a data channel that ended with its connection.
 * @param w (Web*)
 * @param detail (const char*) of RTCErrorDetailType
 * @param cause (int) of SCTP
 * @param message (Str)
 * @return (JSValue)
 */
JSValue web_rtc_error(Web* w, const char* detail, int cause, Str message) {
    DomEx* x     = web_obj_new(w, WI_RTCError, sizeof *x);
    JSValue self = domex_init(w, x, S("OperationError"), message);
    x->details   = js_object(w->cx);
    js_set(w->cx, x->details, S("errorDetail"), web_str(w, str_c(detail)));
    js_set(w->cx, x->details, S("sctpCauseCode"), js_int(cause));
    return self;
}

WEB_CTOR(RTCError) {
    static const struct {
        const char* name;
        int at;
    } numbers[] = {{"sdpLineNumber", WD_RTCErrorInit_sdpLineNumber},
                   {"sctpCauseCode", WD_RTCErrorInit_sctpCauseCode},
                   {"receivedAlert", WD_RTCErrorInit_receivedAlert},
                   {"sentAlert", WD_RTCErrorInit_sentAlert}};

    const WVal* d = w->a[0].dict;
    DomEx* x      = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    domex_init(w->w, x, S("OperationError"), w->a[1].s);
    x->details = js_object(w->cx);
    js_set(w->cx, x->details, S("errorDetail"), js_get(w->cx, w->a[0].v, S("errorDetail")));
    for (size_t i = 0; i < ARRAY_LEN(numbers); i++)
        if (d[numbers[i].at].has)
            js_set(w->cx, x->details, str_c(numbers[i].name),
                   js_get(w->cx, w->a[0].v, str_c(numbers[i].name)));
    return x->o.self;
}

/**
 * Return a member of an RTCError, null when it is not known.
 * @param w (WCall*)
 * @param name (const char*)
 * @return (JSValue)
 */
static JSValue detail(WCall* w, const char* name) {
    JSValue v = js_get(w->cx, ((DomEx*)w->self)->details, str_c(name));
    return js_is_nullish(v) ? JS_NULL : v;
}

WEB_GET(RTCError, errorDetail) { return detail(w, "errorDetail"); }

WEB_GET(RTCError, sdpLineNumber) { return detail(w, "sdpLineNumber"); }

WEB_GET(RTCError, sctpCauseCode) { return detail(w, "sctpCauseCode"); }

WEB_GET(RTCError, receivedAlert) { return detail(w, "receivedAlert"); }

WEB_GET(RTCError, sentAlert) { return detail(w, "sentAlert"); }

/**
 * Set the two members that a WebTransportError has beyond a DOMException.
 * @param w (Web*)
 * @param x (DomEx*)
 * @param session (bool) the source
 * @param code (u64) of the stream, or WT_NO_CODE
 * @return (void)
 */
static void transport_details(Web* w, DomEx* x, bool session, u64 code) {
    x->details = js_object(w->cx);
    js_set(w->cx, x->details, S("source"), web_str(w, session ? S("session") : S("stream")));
    js_set(w->cx, x->details, S("streamErrorCode"),
           code == WT_NO_CODE ? JS_NULL : js_number((f64)code));
}

/**
 * Make a WebTransportError.
 * @param w (Web*)
 * @param session (bool) the whole session failed, not one stream
 * @param code (u64) of the stream, or WT_NO_CODE
 * @param message (Str)
 * @return (JSValue)
 */
JSValue web_transport_error(Web* w, bool session, u64 code, Str message) {
    DomEx* x     = web_obj_new(w, WI_WebTransportError, sizeof *x);
    JSValue self = domex_init(w, x, S("WebTransportError"), message);
    transport_details(w, x, session, code);
    return self;
}

/**
 * Return the stream error code of a reason that script gave.
 * @param w (Web*)
 * @param reason (JSValue)
 * @return (u32) 0 when it names none
 */
u32 web_transport_code(Web* w, JSValue reason) {
    const DomEx* x = web_unwrap(reason, WI_WebTransportError);
    f64 code       = 0;
    if (!x || !js_to_number(w->cx, js_get(w->cx, x->details, S("streamErrorCode")), &code))
        return 0;
    return (u32)code;
}

WEB_CTOR(WebTransportError) {
    DomEx* x = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    domex_init(w->w, x, S("WebTransportError"), w->a[0].s);
    const WVal* code   = &w->a[1].dict[WD_WebTransportErrorOptions_streamErrorCode];
    const WVal* source = &w->a[1].dict[WD_WebTransportErrorOptions_source];
    const bool session = source->has && source->e == WE_WebTransportErrorSource_session;
    transport_details(w->w, x, session, code->has && code->kind != WT_UNDEF ? code->u : WT_NO_CODE);
    return x->o.self;
}

WEB_GET(WebTransportError, source) {
    return js_get(w->cx, ((DomEx*)w->self)->details, S("source"));
}

WEB_GET(WebTransportError, streamErrorCode) {
    return js_get(w->cx, ((DomEx*)w->self)->details, S("streamErrorCode"));
}

WEB_GET(OverconstrainedError, constraint) { return ((DomEx*)w->self)->constraint; }

/**
 * Throw a DOMException with a formatted message; always returns JS_EXCEPTION.
 * @param cx (JSContext*)
 * @param name (const char*)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue web_throw_dom(JSContext* cx, const char* name, const char* fmt, ...) {
    Buf b = {0};
    va_list ap;
    va_start(ap, fmt);
    char tmp[512];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof tmp) {
        buf_reserve(&b, (size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(b.p, (size_t)n + 1, fmt, ap);
        va_end(ap);
        b.n = (size_t)n;
    } else
        buf_put(&b, tmp, (size_t)MAX(n, 0));
    Web* w    = web_of(cx);
    JSValue e = w ? web_dom_exception(w, str_c(name), buf_str(&b)) : JS_UNDEFINED;
    buf_free(&b);
    return js_throw(cx, e);
}

/**
 * Work out the "Uncaught ..." message and the source position of a thrown value.
 * @param w (Web*)
 * @param err (JSValue)
 * @param a (Arena*)
 * @param msg (Str*)
 * @param file (Str*)
 * @param line (int*)
 * @param col (int*)
 * @return (void)
 */
static void describe(Web* w, JSValue err, Arena* a, Str* msg, Str* file, int* line, int* col) {
    JSContext* cx = w->cx;
    *file         = (Str){0};
    *line = *col = 0;
    Str f;
    if (js_error_location(cx, err, &f, line, col))
        *file = arena_str(a, f);
    Str s     = {0};
    DomEx* dx = web_unwrap(err, WI_DOMException);
    if (dx)
        s = arena_printf(a, STR_FMT ": " STR_FMT, STR_ARG(js_str_atomic(cx, dx->name)),
                         STR_ARG(js_str_atomic(cx, dx->message)));
    else if (js_is_object(err) && !js_is_error(err)) {
        JSValue c = js_get(cx, err, S("constructor")),
                n = js_is_object(c) ? js_get(cx, c, S("name")) : JS_UNDEFINED;
        if (js_has_exception(cx))
            js_take_exception(cx);
        s = js_is_string(n) && js_str_atomic(cx, n).n
                ? arena_printf(a, "#<" STR_FMT ">", STR_ARG(js_str_atomic(cx, n)))
                : S("#<Object>");
    } else {
        s = js_to_str(cx, err, a);
        if (!s.p) {
            js_take_exception(cx);
            s = S("exception");
        }
    }
    *msg = arena_printf(a, "Uncaught " STR_FMT, STR_ARG(s));
}

/**
 * What the console shows: errors with their stack, other objects in full.
 * @param w (Web*)
 * @param err (JSValue)
 * @param a (Arena*)
 * @param msg (Str)
 * @return (Str)
 */
static Str with_stack(Web* w, JSValue err, Arena* a, Str msg) {
    if (!js_is_error(err) && !web_unwrap(err, WI_DOMException)) {
        Buf b = {0};
        web_inspect(w->cx, err, &b);
        Str s = arena_printf(a, "Uncaught " STR_FMT, STR_ARG(buf_str(&b)));
        buf_free(&b);
        return s;
    }
    JSValue st = js_get(w->cx, err, S("stack"));
    if (js_is_exception(st))
        js_take_exception(w->cx);
    return js_is_string(st)
               ? arena_printf(a, "Uncaught " STR_FMT, STR_ARG(js_str_atomic(w->cx, st)))
               : msg;
}

/**
 * Mark or unmark a script URL whose errors must reach the page as "Script error." only.
 * @param w (Web*)
 * @param url (Str)
 * @param on (bool)
 * @return (void)
 */
void web_mute_errors(Web* w, Str url, bool on) {
    if (on)
        map_set(&w->muted, url, w);
    else if (w->muted.n)
        map_del(&w->muted, url);
}

/**
 * Tell whether errors of this script file are hidden from the page.
 * @param w (Web*)
 * @param file (Str)
 * @return (bool)
 */
static bool muted(Web* w, Str file) { return file.p && w->muted.n && map_has(&w->muted, file); }

/**
 * Make an ErrorEvent that tells no more than the page may know.
 * @param w (Web*)
 * @param type (Str)
 * @param err (JSValue)
 * @param msg (Str)
 * @param file (Str)
 * @param line (int)
 * @param col (int)
 * @return (WebEvent*)
 */
static WebEvent* error_event(Web* w, Str type, JSValue err, Str msg, Str file, int line, int col) {
    WebEvent* e =
        web_event_new(w, WI_ErrorEvent, type, (EventInit){.cancelable = str_eq(type, S("error"))});
    bool hide = muted(w, file);
    web_event_set(e, "message", web_str(w, hide ? S("Script error.") : msg));
    web_event_set(e, "filename", web_str(w, hide ? S("") : file));
    web_event_set(e, "lineno", js_int(hide ? 0 : line));
    web_event_set(e, "colno", js_int(hide ? 0 : col));
    web_event_set(e, "error", hide ? JS_NULL : err);
    return e;
}

/**
 * Make an ErrorEvent for an error that is told elsewhere than on the window.
 * @param w (Web*)
 * @param type (Str)
 * @param err (JSValue)
 * @return (WebEvent*)
 */
WebEvent* web_error_event(Web* w, Str type, JSValue err) {
    Arena a = {0};
    Str msg, file;
    int line, col;
    describe(w, err, &a, &msg, &file, &line, &col);
    WebEvent* e = error_event(w, type, err, msg, file.p ? file : web_url(w), line, col);
    arena_free(&a);
    return e;
}

/**
 * Returns true when a listener handled it.
 * @param w (Web*)
 * @param err (JSValue)
 * @param where (JSValue)
 * @return (bool)
 */
static bool report(Web* w, JSValue err, JSValue where) {
    if (w->dead)
        return true;
    Arena a = {0};
    Str msg, file;
    int line, col;
    describe(w, err, &a, &msg, &file, &line, &col);
    Str at;
    if (!file.p && where && js_error_location(w->cx, where, &at, &line, &col))
        file = arena_str(&a, at);
    if (!file.p)
        file = arena_str(&a, web_url(w));
    bool handled = false;
    if (!w->reporting) {
        w->reporting = true;
        WebEvent* e  = error_event(w, S("error"), err, msg, file, line, col);
        handled      = web_has_listener(w, S("error")) && !web_dispatch(w, web_window(w), e);
        w->reporting = false;
    }
    if (!handled && !w->dead && w->worker && muted(w, file)) {
        web_console_error(w, msg, file, line);
        web_worker_error(w, S("Script error."), S(""), 0, 0);
    } else if (!handled && !w->dead && w->worker)
        web_worker_error(w, msg, file, line, col);
    else if (!handled && !w->dead) {
        Str full = msg;
        if (js_is_object(err))
            full = with_stack(w, err, &a, full);
        if (web_watch && w->page)
            web_watch->thrown(web_watch->ud, w, err, full, file, line, col);
        web_console_error(w, full, file, line);
    }
    arena_free(&a);
    return handled;
}

/**
 * Print an unhandled promise rejection to the console.
 * @param w (Web*)
 * @param reason (JSValue)
 * @return (void)
 */
void web_report_rejection(Web* w, JSValue reason) {
    Arena a = {0};
    Str msg, file;
    int line, col;
    describe(w, reason, &a, &msg, &file, &line, &col);
    if (js_is_object(reason))
        msg = with_stack(w, reason, &a, msg);
    web_console_error(
        w, arena_printf(&a, "Uncaught (in promise)" STR_FMT, STR_ARG(str_sub(msg, 8, msg.n))),
        file.p ? file : arena_str(&a, web_url(w)), line);
    arena_free(&a);
}

/**
 * Tell whether err was thrown by a script whose errors are muted.
 * @param w (Web*)
 * @param err (JSValue)
 * @return (bool)
 */
bool web_error_muted(Web* w, JSValue err) {
    Str f;
    int l, c;
    return w->muted.n && js_error_location(w->cx, err, &f, &l, &c) && muted(w, f);
}

/**
 * Report an exception: "error" event at the global object, console when unhandled.
 * @param w (Web*)
 * @param err (JSValue)
 * @return (void)
 */
void web_report_exception(Web* w, JSValue err) { report(w, err, 0); }

/**
 * Report an exception, taking the position from where when err has none itself.
 * @param w (Web*)
 * @param err (JSValue)
 * @param where (JSValue)
 * @return (void)
 */
void web_report_from(Web* w, JSValue err, JSValue where) { report(w, err, where); }

/**
 * Report an exception; true when no listener handled it.
 * @param w (Web*)
 * @param err (JSValue)
 * @return (bool)
 */
bool web_dispatch_error(Web* w, JSValue err) { return !report(w, err, 0); }

/**
 * Take and report the pending exception, if any; an interrupted script only gets a log line.
 * @param w (Web*)
 * @return (void)
 */
void web_report_pending(Web* w) {
    if (!js_has_exception(w->cx))
        return;
    const bool stopped = js_stopped(w->cx);
    JSValue e          = js_take_exception(w->cx);
    if (stopped) {
        const bool again = js_halted(w->cx) && w->stop_told;
        if (!w->rt->terminated && !w->dead && !again && now_ms() - w->stop_told > 1000) {
            Str file;
            int line;
            const bool known = js_stopped_at(w->cx, &file, &line);
            w->stop_told     = now_ms();
            web_console_error(w, S("A script was stopped because it ran for too long."),
                              known ? file : web_url(w), line);
        }
        return;
    }
    report(w, e, 0);
}

/**
 * Call a function and report what it throws; the result is then JS_EXCEPTION, none pending.
 * @param w (Web*)
 * @param fn (JSValue)
 * @param this_val (JSValue)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @return (JSValue)
 */
JSValue web_call_report(Web* w, JSValue fn, JSValue this_val, int argc, const JSValue* argv) {
    web_enter(w);
    WebRT* rt = w->rt;
    Web* was  = web_world_set(rt, web_fn_realm(w, fn));
    JSValue r = js_call(w->cx, fn, this_val, argc, argv);
    if (js_is_exception(r))
        web_report_pending(web_fn_realm(w, fn));
    rt->world = was;
    web_leave(w);
    return r;
}

/**
 * Return a new promise rejected with err.
 * @param w (Web*)
 * @param err (JSValue)
 * @return (JSValue)
 */
JSValue web_rejected(Web* w, JSValue err) {
    JSValue p = js_promise_new(w->cx);
    js_reject(w->cx, p, err);
    return p;
}
