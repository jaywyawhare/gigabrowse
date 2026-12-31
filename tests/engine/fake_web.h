#include "authn.h"
#include "engine.h"
#include "../test.h"
#include <math.h>

struct Web {
    Page* p;
    Document* d;
    JSContext* cx;
    JSValue *fns, *keep;
    VEC(struct Tm {
        f64 due;
        int seq;
        JSValue* fn;
    })
    timers;
    VEC(JSValue*) rafs;
    int seq, depth;
};

static Buf fake_log;
static int fake_live;

/**
 * Return the fake window of a native call.
 * @param c (JSCall*)
 * @return (Web*)
 */
static Web* me(JSCall* c) { return js_context_opaque(c->cx); }

/**
 * Return argument i as text in the arena.
 * @param c (JSCall*)
 * @param i (int)
 * @param a (Arena*)
 * @return (Str)
 */
static Str arg(JSCall* c, int i, Arena* a) { return js_to_str(c->cx, js_argn(c, i), a); }

/**
 * Return the element named by argument i: "body", "head" or an id; NULL when there is none.
 * @param c (JSCall*)
 * @param i (int)
 * @return (Element*)
 */
static Element* by_id(JSCall* c, int i) {
    Arena a    = {0};
    Str s      = arg(c, i, &a);
    Element* e = str_eq(s, S("body"))   ? doc_body(me(c)->d)
                 : str_eq(s, S("head")) ? doc_head(me(c)->d)
                                        : doc_by_id(me(c)->d, atom(s));
    arena_free(&a);
    return e;
}

/**
 * Call the script's listeners for "*" and for this type, then run jobs at depth 0.
 * @param w (Web*)
 * @param t (Node*)
 * @param type (Str)
 * @return (void)
 */
static void run_event(Web* w, Node* t, Str type) {
    Buf n = {0};
    if (!t)
        buf_puts(&n, S("window"));
    else if (t->type == NODE_DOCUMENT)
        buf_puts(&n, S("document"));
    else {
        Element* e = (Element*)t;
        if (e->id) {
            buf_putc(&n, '#');
            buf_puts(&n, atom_str(e->id));
        } else
            buf_puts(&n, atom_str(e->tag));
    }
    JSValue f = js_get(w->cx, *w->fns, type), all = js_get(w->cx, *w->fns, S("*"));
    JSValue av[2] = {js_string(w->cx, type), js_string(w->cx, buf_str(&n))};
    w->depth++;
    if (js_is_function(all) && js_is_exception(js_call(w->cx, all, JS_UNDEFINED, 2, av)))
        js_take_exception(w->cx);
    if (js_is_function(f) && js_is_exception(js_call(w->cx, f, JS_UNDEFINED, 2, av)))
        js_take_exception(w->cx);
    w->depth--;
    if (!w->depth)
        js_run_jobs(js_runtime(w->cx));
    buf_free(&n);
}

/**
 * Append the argument to fake_log, separated by a space: log(text).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_log(JSCall* c) {
    Arena a = {0};
    if (fake_log.n)
        buf_putc(&fake_log, ' ');
    buf_puts(&fake_log, arg(c, 0, &a));
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * Set the only listener of an event type: on(type, function).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_on(JSCall* c) {
    js_set_v(c->cx, *me(c)->fns, js_argn(c, 0), js_argn(c, 1));
    return JS_UNDEFINED;
}

/**
 * Queue a timer: setTimeout(function, ms).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_timeout(JSCall* c) {
    Web* w = me(c);
    f64 ms = 0;
    js_to_number(c->cx, js_argn(c, 1), &ms);
    vec_push(&w->timers, (struct Tm){now_ms() + (ms > 0 ? ms : 0), w->seq++,
                                     js_root(js_runtime(c->cx), js_argn(c, 0))});
    return JS_UNDEFINED;
}

/**
 * Queue an animation frame callback: raf(function).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_raf(JSCall* c) {
    Web* w = me(c);
    vec_push(&w->rafs, js_root(js_runtime(c->cx), js_argn(c, 0)));
    return JS_UNDEFINED;
}

/**
 * Write to the parser, opening the document first when none is active: write(html).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_write(JSCall* c) {
    Web* w        = me(c);
    Arena a       = {0};
    Str s         = arg(c, 0, &a);
    HtmlParser* p = page_parser(w->p);
    if (!p) {
        page_document_open(w->p);
        p = page_parser(w->p);
    }
    if (p)
        html_parser_write(p, s);
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * End a document opened by write(): doc_close().
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_close(JSCall* c) {
    page_document_close(me(c)->p);
    return JS_UNDEFINED;
}

/**
 * Return an attribute, or the text content for "text"; null when absent: get(id, name).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_get(JSCall* c) {
    Element* e = by_id(c, 0);
    Arena a    = {0};
    Str n      = arg(c, 1, &a);
    JSValue v  = JS_NULL;
    if (e && str_eq(n, S("text"))) {
        Buf b = {0};
        node_text_content(&e->n, &b);
        v = js_string(c->cx, buf_str(&b));
        buf_free(&b);
    } else if (e && el_has(e, atom(n)))
        v = js_string(c->cx, el_get(e, atom(n)));
    arena_free(&a);
    return v;
}

/**
 * Set an attribute: set(id, name, value).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_set(JSCall* c) {
    Element* e = by_id(c, 0);
    Arena a    = {0};
    Str n = arg(c, 1, &a), v = arg(c, 2, &a);
    if (e)
        el_set(e, atom(n), v);
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * Append parsed html and prepare its scripts: insert(id, html, async).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_insert(JSCall* c) {
    Web* w     = me(c);
    Element* e = by_id(c, 0);
    Arena a    = {0};
    Str h      = arg(c, 1, &a);
    bool async = c->argc < 3 || js_to_bool(c->cx, c->argv[2]);
    if (e) {
        Node* f         = html_parse_fragment(w->d, e, h, false, false);
        VEC(Element*) s = {0};
        for (Node* n = f; n; n = node_next(n, f)) {
            if (el_is(n, T_script)) {
                n->already_started = 0;
                vec_push(&s, (Element*)n);
            }
        }
        node_append(&e->n, f);
        for (size_t i = 0; i < s.n; i++)
            page_prepare_script(w->p, s.p[i], async);
        vec_free(&s);
    }
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * Remove an element: remove(id).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_remove(JSCall* c) {
    Element* e = by_id(c, 0);
    if (e)
        node_remove(&e->n);
    return JS_UNDEFINED;
}

/**
 * Navigate to a URL, resolved against the document: nav(url, replace).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_nav(JSCall* c) {
    Web* w  = me(c);
    Arena a = {0};
    Str u   = url_resolve(&a, w->d->base_url, arg(c, 0, &a));
    if (u.p)
        page_navigate_from(w->p, w->p, u, js_to_bool(c->cx, js_argn(c, 1)));
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * Move in the session history; returns whether that is possible: go(delta).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_go(JSCall* c) {
    int n = 0;
    js_to_i32(c->cx, js_argn(c, 0), &n);
    return js_bool(page_go(me(c)->p, n));
}

/**
 * Push or replace a history entry: push(state, url, replace).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_push(JSCall* c) {
    Web* w  = me(c);
    Arena a = {0};
    Str u   = url_resolve(&a, w->d->base_url, arg(c, 1, &a));
    page_push_state(w->p, js_argn(c, 0), u, js_to_bool(c->cx, js_argn(c, 2)));
    arena_free(&a);
    return js_has_exception(c->cx) ? JS_EXCEPTION : JS_UNDEFINED;
}

/**
 * Return the state of the current history entry: state().
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_state(JSCall* c) { return page_history_state(me(c)->p); }

/**
 * Return the document's readiness: ready().
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_ready(JSCall* c) { return js_string(c->cx, page_ready_state(me(c)->p)); }

/**
 * Return the page's address: url().
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_url(JSCall* c) { return js_string(c->cx, page_url(me(c)->p)->href); }

/**
 * Evaluate a script in a child frame and return its result as text: frame(index, script).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_frame(JSCall* c) {
    int n = 0;
    js_to_i32(c->cx, js_argn(c, 0), &n);
    Page* k = page_frame(me(c)->p, n);
    Arena a = {0};
    Buf b   = {0};
    if (k)
        page_eval(k, arg(c, 1, &a), &b);
    JSValue v = js_string(c->cx, buf_str(&b));
    buf_free(&b);
    arena_free(&a);
    return v;
}

/**
 * Tell whether a child frame has this page's origin: same(index).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_same(JSCall* c) {
    int n = 0;
    js_to_i32(c->cx, js_argn(c, 0), &n);
    Page* k = page_frame(me(c)->p, n);
    return js_bool(k && page_same_origin(k, me(c)->p));
}

/**
 * Update layout and return the width of an element's box, -1 without one: width(id).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_width(JSCall* c) {
    Element* e = by_id(c, 0);
    page_update_rendering(me(c)->p);
    Box* b = e ? box_of(&e->n) : NULL;
    return js_number(b ? b->w : -1);
}

/**
 * Evaluate a script while another one runs: nested(script).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue f_eval(JSCall* c) {
    Arena a = {0};
    Buf b   = {0};
    page_eval(me(c)->p, arg(c, 0, &a), &b);
    buf_free(&b);
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * Create a window whose global has the functions listed at the top of this file.
 * @param p (Page*)
 * @param rt (JSRuntime*)
 * @return (Web*)
 */
Web* web_new(Page* p, JSRuntime* rt) {
    Web* w = xcalloc(1, sizeof *w);
    fake_live++;
    w->p  = p;
    w->d  = page_document(p);
    w->cx = js_context_new(rt);
    js_set_context_opaque(w->cx, w);
    w->fns = js_root(rt, js_object(w->cx));

    static const struct {
        const char* n;
        JSNative f;
        int len;
    } fs[] = {{"log", f_log, 1},       {"on", f_on, 2},       {"setTimeout", f_timeout, 2},
              {"raf", f_raf, 1},       {"write", f_write, 1}, {"doc_close", f_close, 0},
              {"get", f_get, 2},       {"set", f_set, 3},     {"insert", f_insert, 2},
              {"remove", f_remove, 1}, {"nav", f_nav, 1},     {"go", f_go, 1},
              {"push", f_push, 2},     {"state", f_state, 0}, {"ready", f_ready, 0},
              {"url", f_url, 0},       {"frame", f_frame, 2}, {"same", f_same, 1},
              {"width", f_width, 1},   {"nested", f_eval, 1}};

    for (size_t i = 0; i < ARRAY_LEN(fs); i++)
        js_set(w->cx, js_global(w->cx), str_c(fs[i].n),
               js_function(w->cx, str_c(fs[i].n), fs[i].f, fs[i].len, 0, NULL));
    return w;
}

/**
 * Ignore a resource timing entry.
 * @param w (Web*)
 * @param r (const WebResource*)
 * @return (void)
 */
void web_note_resource(Web* w, const WebResource* r) {}

/**
 * Ignore a navigation timing entry.
 * @param w (Web*)
 * @param r (const WebResource*)
 * @param type (int)
 * @param redirects (int)
 * @return (void)
 */
void web_note_navigation(Web* w, const WebResource* r, int type, int redirects) {}

/**
 * Ignore a paint timing entry.
 * @param w (Web*)
 * @param contentful (bool)
 * @return (void)
 */
void web_note_paint(Web* w, bool contentful) {}

/**
 * Do nothing: the fake keeps no session data.
 * @param rt (JSRuntime*)
 * @param top (struct Page*)
 * @return (void)
 */
void web_session_end(JSRuntime* rt, struct Page* top) {}

/**
 * Do nothing: the fake has no state of a runtime.
 * @param rt (JSRuntime*)
 * @return (JSRuntime*)
 */
JSRuntime* web_rt_use(JSRuntime* rt) { return NULL; }

/**
 * Return NULL: nothing of the fake is a popover.
 * @param w (Web*)
 * @param e (Element*)
 * @return (Element*)
 */
Element* web_popover_source(Web* w, Element* e) { return NULL; }

/**
 * Do nothing: the fake has no view transitions.
 * @param w (Web*)
 * @return (void)
 */
void web_transition_step(Web* w) {}

/**
 * Do nothing: the fake keeps no data of sites.
 * @param serial (u32)
 * @return (void)
 */
void web_browser_over(u32 serial) {}

/**
 * Do nothing: the fake keeps no session data.
 * @param rt (JSRuntime*)
 * @param from (struct Page*)
 * @param to (struct Page*)
 * @return (void)
 */
void web_session_move(JSRuntime* rt, struct Page* from, struct Page* to) {}

/**
 * Do nothing: the fake stores nothing.
 * @param rt (JSRuntime*)
 * @param dir (Str)
 * @param host (Str)
 * @return (void)
 */
void web_keep_site(JSRuntime* rt, Str dir, Str host) {}

/**
 * Drop the timers and callbacks of a window and free it.
 * @param w (Web*)
 * @return (void)
 */
void web_free(Web* w) {
    JSRuntime* rt = js_runtime(w->cx);
    fake_live--;
    for (size_t i = 0; i < w->timers.n; i++)
        js_unroot(rt, w->timers.p[i].fn);
    for (size_t i = 0; i < w->rafs.n; i++)
        js_unroot(rt, w->rafs.p[i]);
    js_unroot(rt, w->fns);
    vec_free(&w->timers);
    vec_free(&w->rafs);
    js_context_free(w->cx);
    free(w);
}

/**
 * Return the script context of a window.
 * @param w (Web*)
 * @return (JSContext*)
 */
JSContext* web_context(Web* w) { return w->cx; }

/**
 * Return null: the fake has no node wrappers.
 * @param w (Web*)
 * @param n (Node*)
 * @return (JSValue)
 */
JSValue web_wrap_node(Web* w, Node* n) {
    UNUSED(w);
    UNUSED(n);
    return JS_NULL;
}

/**
 * Throw the exception's name as a string.
 * @param cx (JSContext*)
 * @param name (const char*)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue web_throw_dom(JSContext* cx, const char* name, const char* fmt, ...) {
    UNUSED(fmt);
    return js_throw(cx, js_string(cx, str_c(name)));
}

/**
 * Run the listeners of an event; never cancelled.
 * @param w (Web*)
 * @param t (Node*)
 * @param type (Str)
 * @param i (EventInit)
 * @return (bool)
 */
bool web_dispatch_simple(Web* w, Node* t, Str type, EventInit i) {
    UNUSED(i);
    run_event(w, t, type);
    return true;
}

/**
 * Run the listeners of an event, ignoring its interface and properties; never cancelled.
 * @param w (Web*)
 * @param t (Node*)
 * @param iface (Str)
 * @param type (Str)
 * @param i (EventInit)
 * @param props (JSValue)
 * @return (bool)
 */
bool web_dispatch_custom(Web* w, Node* t, Str iface, Str type, EventInit i, JSValue props) {
    UNUSED(iface);
    UNUSED(i);
    UNUSED(props);
    run_event(w, t, type);
    return true;
}

/**
 * Print a script error and append "!error" to fake_log.
 * @param w (Web*)
 * @param err (JSValue)
 * @return (bool)
 */
bool web_dispatch_error(Web* w, JSValue err) {
    Arena a = {0};
    Str s   = js_to_str(w->cx, err, &a);
    fprintf(stderr, "script error: " STR_FMT "\n", STR_ARG(s));
    buf_puts(&fake_log, S(" !error"));
    arena_free(&a);
    return true;
}

/**
 * Take bytes that nobody asks for again.
 * @param w (Web*)
 * @param take (Buf*)
 * @param type (Str)
 * @param url (Buf*)
 * @return (void)
 */
void web_blob_url(Web* w, Buf* take, Str type, Buf* url) { buf_free(take); }

/**
 * Ignore a script that did not start.
 * @param w (Web*)
 * @param e (Element*)
 * @return (void)
 */
void web_script_unstarted(Web* w, Element* e) {}

/**
 * Run the pending jobs unless a script is on the stack.
 * @param w (Web*)
 * @return (void)
 */
void web_microtasks(Web* w) {
    if (!w->depth)
        js_run_jobs(js_runtime(w->cx));
}

/**
 * Evaluate a classic script, report its exception, and run microtasks.
 * @param w (Web*)
 * @param src (Str)
 * @param url (Str)
 * @param line (int)
 * @param cur (Element*)
 * @return (void)
 */
void web_run_script(Web* w, Str src, Str url, int line, Element* cur) {
    UNUSED(cur);
    w->depth++;
    if (js_is_exception(js_eval(w->cx, src, url, line, 0)) && js_has_exception(w->cx))
        web_dispatch_error(w, js_take_exception(w->cx));
    w->depth--;
    web_microtasks(w);
}

/**
 * Evaluate a module as a classic script.
 * @param w (Web*)
 * @param src (Str)
 * @param url (Str)
 * @param script (Element*)
 * @return (void)
 */
void web_run_module(Web* w, Str src, Str url, Element* script) {
    UNUSED(script);
    web_run_script(w, src, url, 1, NULL);
}

/**
 * Return true: every script may run.
 * @param w (Web*)
 * @param e (Element*)
 * @param text (Buf*)
 * @return (bool)
 */
bool web_trusted_script(Web* w, Element* e, Buf* text) { return true; }

/**
 * Take the code of a javascript: URL as it is.
 * @param w (Web*)
 * @param code (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_trusted_url(Web* w, Str code, Buf* out) {
    buf_puts(out, code);
    return true;
}

/**
 * Ignore a report.
 * @param w (Web*)
 * @param event (JSValue)
 * @return (void)
 */
void web_report_violation(Web* w, JSValue event) {}

/**
 * Ignore an import map.
 * @param w (Web*)
 * @param json (Str)
 * @return (void)
 */
void web_set_import_map(Web* w, Str json) {
    UNUSED(w);
    UNUSED(json);
}

/**
 * Return when the first timer is due, or infinity.
 * @param w (Web*)
 * @return (f64)
 */
f64 web_next_timer(Web* w) {
    f64 t = INFINITY;
    for (size_t i = 0; i < w->timers.n; i++)
        t = MIN(t, w->timers.p[i].due);
    return t;
}

/**
 * Run all due timers in order of time and creation; true when any ran.
 * @param w (Web*)
 * @param now (f64)
 * @return (bool)
 */
bool web_run_timers(Web* w, f64 now) {
    bool did = false;
    for (;;) {
        size_t k = w->timers.n;
        for (size_t i = 0; i < w->timers.n; i++)
            if (w->timers.p[i].due <= now &&
                (k == w->timers.n || w->timers.p[i].due < w->timers.p[k].due))
                k = i;
        if (k == w->timers.n)
            return did;
        JSValue* fn = w->timers.p[k].fn;
        vec_remove(&w->timers, k);
        w->depth++;
        if (js_is_exception(js_call(w->cx, *fn, JS_UNDEFINED, 0, NULL)) && js_has_exception(w->cx))
            web_dispatch_error(w, js_take_exception(w->cx));
        w->depth--;
        js_unroot(js_runtime(w->cx), fn);
        web_microtasks(w);
        did = true;
    }
}

/**
 * This web layer has no canvases.
 * @param w (Web*)
 * @return (void)
 */
void web_present_canvases(Web* w) { UNUSED(w); }

/**
 * Nor any to wait for.
 * @param w (Web*)
 * @return (void)
 */
void web_settle_canvases(Web* w) { UNUSED(w); }

/**
 * Tell whether an animation frame callback waits.
 * @param w (Web*)
 * @return (bool)
 */
bool web_wants_frame(Web* w) { return w->rafs.n > 0; }

/**
 * The tests have no blob: URLs.
 * @param w (Web*)
 * @param url (Str)
 * @return (bool)
 */
bool web_blob_url_mine(Web* w, Str url) { return true; }

/**
 * Return false: there are no isolated worlds here.
 * @param rt (JSRuntime*)
 * @return (bool)
 */
bool web_in_world(JSRuntime* rt) { return false; }

/**
 * Ignore the muted errors flag of a script.
 * @param w (Web*)
 * @param url (Str)
 * @param on (bool)
 * @return (void)
 */
void web_mute_errors(Web* w, Str url, bool on) {
    UNUSED(w);
    UNUSED(url);
    UNUSED(on);
}

/**
 * Ignore a form owner set by the parser.
 * @param w (Web*)
 * @param control (Element*)
 * @param form (Element*)
 * @return (void)
 */
void web_set_form_owner(Web* w, Element* control, Element* form) {
    UNUSED(w);
    UNUSED(control);
    UNUSED(form);
}

/**
 * Return 0 as the time origin.
 * @param w (Web*)
 * @return (f64)
 */
f64 web_time_origin(Web* w) {
    UNUSED(w);
    return 0;
}

/**
 * Go on with the current document of the page.
 * @param w (Web*)
 * @return (void)
 */
void web_window_reuse(Web* w) { w->d = page_document(w->p); }

/**
 * Tell that any realm goes on with the next document.
 * @param w (Web*)
 * @return (bool)
 */
bool web_window_fits(Web* w) { return true; }

/**
 * Do nothing: the fake has no wrappers to detach.
 * @param rt (JSRuntime*)
 * @param d (Document*)
 * @return (void)
 */
void web_document_gone(JSRuntime* rt, Document* d) {
    UNUSED(rt);
    UNUSED(d);
}

/**
 * Run the callbacks queued before this frame; true when there were any.
 * @param w (Web*)
 * @param now (f64)
 * @return (bool)
 */
bool web_run_animation_frames(Web* w, f64 now) {
    size_t n  = w->rafs.n;
    JSValue t = js_number(now);
    for (size_t i = 0; i < n; i++) {
        w->depth++;
        js_call(w->cx, *w->rafs.p[i], JS_UNDEFINED, 1, &t);
        w->depth--;
        js_unroot(js_runtime(w->cx), w->rafs.p[i]);
        web_microtasks(w);
    }
    memmove(w->rafs.p, w->rafs.p + n, (w->rafs.n - n) * sizeof *w->rafs.p);
    w->rafs.n -= n;
    return n > 0;
}

/**
 * Do nothing: the fake has no observers.
 * @param w (Web*)
 * @return (void)
 */
void web_run_observers(Web* w) { UNUSED(w); }

/**
 * Return false: the fake has no observers.
 * @param w (Web*)
 * @return (bool)
 */
bool web_observers_waiting(Web* w) {
    UNUSED(w);
    return false;
}

/**
 * Do nothing: the fake has no CSS highlights.
 * @param w (Web*)
 * @param add (WebHighlightFn)
 * @param ud (void*)
 * @return (void)
 */
void web_highlights_each(Web* w, WebHighlightFn add, void* ud) {
    UNUSED(w);
    UNUSED(add);
    UNUSED(ud);
}

static bool fake_can_rest;

/**
 * Stand in for the test of secure addresses.
 * @param url (Str)
 * @return (bool)
 */
bool web_url_secure(Str url) { return str_starts(url, S("https:")); }

/**
 * Tell whether realms may rest, as the test wants it.
 * @param w (Web*)
 * @return (bool)
 */
bool web_can_rest(Web* w) {
    UNUSED(w);
    return fake_can_rest;
}

/**
 * Do nothing: windows of the fake do not hear of each other.
 * @param w (Web*)
 * @param on (bool)
 * @return (void)
 */
void web_rest(Web* w, bool on) {
    UNUSED(w);
    UNUSED(on);
}

static bool fake_missed;

/**
 * Tell whether a message went to a window while it rested, as the test wants it.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_missed(const Web* w) {
    UNUSED(w);
    return fake_missed;
}

/**
 * Do nothing when a page leaves its window.
 * @param old (Web*)
 * @return (void)
 */
void web_window_left(Web* old) { UNUSED(old); }

/**
 * The fake has no Web Audio.
 * @param w (const Web*)
 * @param out (AvInfo*)
 * @return (bool)
 */
bool web_audio_info(const Web* w, AvInfo* out) {
    UNUSED(w);
    UNUSED(out);
    return false;
}

/**
 * Do nothing: there is nothing to pause.
 * @param w (Web*)
 * @param on (bool)
 * @return (void)
 */
void web_audio_hold(Web* w, bool on) {
    UNUSED(w);
    UNUSED(on);
}

/**
 * Do nothing: the fake has no media query lists.
 * @param w (Web*)
 * @return (void)
 */
void web_media_update(Web* w) { UNUSED(w); }

/**
 * Do nothing: the fake has no FontFaceSet.
 * @param w (Web*)
 * @return (void)
 */
void web_fonts_tick(Web* w) { UNUSED(w); }

/**
 * Do nothing: the fake has no animation objects.
 * @param w (Web*)
 * @return (void)
 */
void web_animations_tick(Web* w) { UNUSED(w); }

/**
 * Ignore an animation event.
 * @param w (Web*)
 * @param ev (const AnimEvent*)
 * @return (void)
 */
void web_animation_event(Web* w, const AnimEvent* ev) {
    UNUSED(w);
    UNUSED(ev);
}

/**
 * Return null: the fake has no animation objects.
 * @param w (Web*)
 * @param a (StyleAnim*)
 * @return (JSValue)
 */
JSValue web_animation_js(Web* w, StyleAnim* a) {
    UNUSED(w);
    UNUSED(a);
    return JS_NULL;
}

/**
 * Return false: nothing scripted is in motion.
 * @param w (Web*)
 * @return (bool)
 */
bool web_moving(Web* w) {
    UNUSED(w);
    return false;
}

/**
 * Do nothing: these pages have no fullscreen.
 * @param w (Web*)
 * @return (bool)
 */
bool web_fullscreen_escape(Web* w) {
    UNUSED(w);
    return false;
}

/**
 * Do nothing: these pages know no game controllers.
 * @param w (Web*)
 * @return (void)
 */
void web_pads_look(Web* w) { UNUSED(w); }

/**
 * Do nothing: scripts of these tests lock no pointer.
 * @param w (Web*)
 * @param ok (bool)
 * @return (void)
 */
void web_pointer_lock_event(Web* w, bool ok) {
    UNUSED(w);
    UNUSED(ok);
}

/**
 * Run the listeners of a mouse event; never cancelled.
 * @param w (Web*)
 * @param t (Node*)
 * @param type (Str)
 * @param m (const MouseInfo*)
 * @return (bool)
 */
bool web_dispatch_mouse(Web* w, Node* t, Str type, const MouseInfo* m) {
    UNUSED(m);
    run_event(w, t, type);
    return true;
}

/**
 * Run the listeners of a touch event; never cancelled.
 * @param w (Web*)
 * @param t (Node*)
 * @param type (Str)
 * @param info (const TouchInfo*)
 * @return (bool)
 */
bool web_dispatch_touch(Web* w, Node* t, Str type, const TouchInfo* info) {
    UNUSED(info);
    run_event(w, t, type);
    return true;
}

/**
 * Run the listeners of a key event; never cancelled.
 * @param w (Web*)
 * @param t (Node*)
 * @param type (Str)
 * @param k (const KeyInfo*)
 * @return (bool)
 */
bool web_dispatch_key(Web* w, Node* t, Str type, const KeyInfo* k) {
    UNUSED(k);
    run_event(w, t, type);
    return true;
}

/**
 * Run the listeners of an input event; never cancelled.
 * @param w (Web*)
 * @param t (Node*)
 * @param type (Str)
 * @param data (Str)
 * @param kind (Str)
 * @return (bool)
 */
bool web_dispatch_input(Web* w, Node* t, Str type, Str data, Str kind) {
    UNUSED(data);
    UNUSED(kind);
    run_event(w, t, type);
    return true;
}

/**
 * Do nothing: scripts ask for nothing here.
 * @param w (Web*)
 * @param ticket (u32)
 * @param granted (u32)
 * @return (void)
 */
void web_answered(Web* w, u32 ticket, u32 granted) {
    UNUSED(w);
    UNUSED(ticket);
    UNUSED(granted);
}

/**
 * Do nothing: scripts ask for nothing here.
 * @param w (Web*)
 * @return (void)
 */
void web_permissions_changed(Web* w) { UNUSED(w); }

/**
 * Do nothing: there is no Geolocation API.
 * @param w (Web*)
 * @param f (const GeoFix*)
 * @return (void)
 */
void web_located(Web* w, const GeoFix* f) {
    UNUSED(w);
    UNUSED(f);
}

/**
 * Do nothing: there are no notifications.
 * @param w (Web*)
 * @param id (u32)
 * @param e (NoticeEvent)
 * @return (void)
 */
void web_noticed(Web* w, u32 id, NoticeEvent e) {
    UNUSED(w);
    UNUSED(id);
    UNUSED(e);
}

/**
 * Return false: there are no notifications.
 * @param w (const Web*)
 * @param id (u32)
 * @return (bool)
 */
bool web_has_notice(const Web* w, u32 id) {
    UNUSED(w);
    UNUSED(id);
    return false;
}

/**
 * Do nothing: nothing is recorded.
 * @param w (Web*)
 * @param what (u32)
 * @return (void)
 */
void web_stop_capture(Web* w, u32 what) {
    UNUSED(w);
    UNUSED(what);
}

#ifdef FAKE_PAINT
/**
 * Paint a green 10x10 square in place of the page.
 * @param l (Layout*)
 * @param c (Canvas*)
 * @param o (const PaintOpts*)
 * @return (void)
 */
void paint_page(Layout* l, Canvas* c, const PaintOpts* o) {
    Paint p = paint_color((Color){0, 0.5f, 0, 1});
    UNUSED(l);
    canvas_fill_rect(c, (Rect){0, 0, 10, 10}, &p);
    UNUSED(o);
}

/**
 * Do nothing: the fake painter caches nothing.
 * @param l (Layout*)
 * @param b (Box*)
 * @return (void)
 */
void paint_invalidate(Layout* l, Box* b) {
    UNUSED(l);
    UNUSED(b);
}

#endif
/**
 * Return a structured clone of a history state, NULL with an exception pending.
 * @param w (Web*)
 * @param v (JSValue)
 * @return (JSCloned*)
 */
JSCloned* web_state_write(Web* w, JSValue v) { return js_clone_write(w->cx, v, NULL, 0, NULL); }

/**
 * Return a value made from a stored history state.
 * @param w (Web*)
 * @param c (JSCloned*)
 * @return (JSValue)
 */
JSValue web_state_read(Web* w, JSCloned* c) { return js_clone_read(w->cx, c, NULL); }

/**
 * No field of a form has a number in it.
 * @param t (ControlType)
 * @param s (Str)
 * @param out (f64*)
 * @return (bool)
 */
bool web_input_number(ControlType t, Str s, f64* out) { return false; }

/**
 * No number becomes the value of a field.
 * @param t (ControlType)
 * @param v (f64)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_input_string(ControlType t, f64 v, Buf* out) { return false; }

/**
 * Fields have no steps.
 * @param e (const Element*)
 * @param t (ControlType)
 * @param base (f64*)
 * @return (f64)
 */
f64 web_input_step(const Element* e, ControlType t, f64* base) { return 0; }

/**
 * Fields have no limits.
 * @param e (const Element*)
 * @param t (ControlType)
 * @param max (bool)
 * @param out (f64*)
 * @return (bool)
 */
bool web_input_limit(const Element* e, ControlType t, bool max, f64* out) { return false; }

/**
 * Pretend that a site keeps nothing.
 * @param rt (JSRuntime*)
 * @param net (Net*)
 * @param site (Str)
 * @param drop (bool)
 * @return (u64) 0
 */
u64 web_site_data(JSRuntime* rt, Net* net, Str site, bool drop) {
    UNUSED(rt);
    UNUSED(net);
    UNUSED(site);
    UNUSED(drop);
    return 0;
}

/**
 * Say that nothing ever plays.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_av_any(const Web* w) { return false; }

/**
 * Say that nothing is heard.
 * @param w (Web*)
 * @return (bool)
 */
bool web_av_live(Web* w) { return false; }

/**
 * Stand in for web_rtc_calls.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_rtc_calls(const Web* w) { return false; }

/**
 * Stand in for web_av_owner.
 * @param e (Element*)
 * @return (Web*)
 */
Web* web_av_owner(Element* e) { return NULL; }

/**
 * Stand in for web_session_key.
 * @param w (Web*)
 * @param what (AvDo*)
 * @param v (f64)
 * @param paused (bool)
 * @return (bool)
 */
bool web_session_key(Web* w, AvDo* what, f64 v, bool paused) { return false; }

/**
 * Return NULL: nothing plays.
 * @param w (Web*)
 * @return (Element*)
 */
Element* web_av_current(Web* w) { return NULL; }

/**
 * Say that nothing plays here.
 * @param w (const Web*)
 * @param e (const Element*)
 * @return (bool)
 */
bool web_av_has(const Web* w, const Element* e) { return false; }

/**
 * Say that nothing was ever to be played.
 * @param e (Element*)
 * @param out (AvInfo*)
 * @return (bool)
 */
bool web_av_info(Element* e, AvInfo* out) { return false; }

/**
 * Do nothing: nothing plays.
 * @param e (Element*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void web_av_do(Element* e, AvDo what, f64 v) {}

/**
 * Do nothing: there are no captions.
 * @param e (Element*)
 * @param each (void (*)(void* ud, Str line))
 * @param ud (void*)
 * @return (void)
 */
void web_av_captions(Element* e, void (*each)(void* ud, Str line), void* ud) {}

/**
 * Do nothing: no picture is to be made.
 * @param e (Element*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void web_av_painted(Element* e, int w, int h) {}

/**
 * Return true: script of the fake has no say in it.
 * @param w (Web*)
 * @param n (Navigate*)
 * @return (bool)
 */
bool web_navigate(Web* w, Navigate* n) { return true; }

/**
 * Do nothing: nobody listens.
 * @param w (Web*)
 * @param type (int)
 * @return (void)
 */
void web_navigated(Web* w, int type) {}

/**
 * Do nothing: nobody waits.
 * @param w (Web*)
 * @return (void)
 */
void web_navigation_gone(Web* w) {}

/**
 * Do nothing: nobody waits.
 * @param w (Web*)
 * @return (void)
 */
void web_navigation_stop(Web* w) {}

/**
 * Do nothing: nobody waits.
 * @param w (Web*)
 * @return (void)
 */
void web_traversal_over(Web* w) {}

/**
 * Return false: the fake wants no pictures.
 * @param w (Web*)
 * @param s (const PageSwap*)
 * @return (bool)
 */
bool web_page_swap(Web* w, const PageSwap* s) { return false; }

/**
 * Do nothing: there is no transition.
 * @param w (Web*)
 * @return (void)
 */
void web_page_left(Web* w) {}

/**
 * Do nothing: nobody listens.
 * @param w (Web*)
 * @param transition (bool)
 * @param types (Str)
 * @return (void)
 */
void web_page_reveal(Web* w, bool transition, Str types) {}

/**
 * Do nothing: there is no transition.
 * @param w (Web*)
 * @param wrong (Str)
 * @return (void)
 */
void web_transition_over(Web* w, Str wrong) {}

/**
 * Do nothing: there is no transition.
 * @param w (Web*)
 * @param wrong (Str)
 * @return (void)
 */
void web_transition_taken(Web* w, Str wrong) {}

/**
 * Return false: nothing to do.
 * @param b (Browser*)
 * @return (bool)
 */
bool web_sw_busy(Browser* b) { return false; }

/**
 * Do nothing.
 * @param b (Browser*)
 * @return (bool)
 */
bool web_sw_turn(Browser* b) { return false; }

/**
 * Return INFINITY: nothing is due.
 * @param b (Browser*)
 * @return (f64)
 */
f64 web_sw_wake(Browser* b) { return INFINITY; }

/**
 * Do nothing.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_end(Browser* b) {}

/**
 * Stub: nobody has subscribed to anything.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_start(Browser* b) {}

/**
 * Stub: the answers to sites have changed.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_permits(Browser* b) {}

/**
 * Return NULL: the network answers.
 * @param w (Web*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* web_sw_ask(Web* w, const NetFetch* f, const NetCallbacks* cb) { return NULL; }

const WebWatch* web_watch;

/**
 * Return NULL: the network answers.
 * @param p (Page*)
 * @param f (const NetFetch*)
 * @param how (int)
 * @param id (Str)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* web_sw_go(Page* p, const NetFetch* f, int how, Str id, const NetCallbacks* cb) {
    return NULL;
}

/**
 * Do nothing.
 * @param w (Web*)
 * @param id (Str)
 * @param around (Web*)
 * @param past_caches (bool)
 * @return (void)
 */
void web_sw_landed(Web* w, Str id, Web* around, bool past_caches) {}

/**
 * Return false: no service worker showed it.
 * @param b (Browser*)
 * @param id (u32)
 * @param e (NoticeEvent)
 * @return (bool)
 */
bool web_sw_noticed(Browser* b, u32 id, NoticeEvent e) { return false; }

/**
 * Give no id.
 * @param out (char[40])
 * @return (void)
 */
void web_client_id(char out[40]) { out[0] = 0; }

/**
 * Return false: there are no calls.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_in_call(const Web* w) { return false; }

/**
 * Stand in for page_authn_answer.
 * @param token (u32)
 * @param r (const AuthnAnswer*)
 * @return (void)
 */
void page_authn_answer(u32 token, const AuthnAnswer* r) {}

/**
 * Stand in for web_av_pip_size.
 * @param e (Element*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void web_av_pip_size(Element* e, int w, int h) {}

/**
 * Stand in for web_cache_elsewhere.
 * @param f (const WebCacheFiles*)
 * @return (void)
 */
void web_cache_elsewhere(const WebCacheFiles* f) {}

/**
 * Stand in for web_cache_file.
 * @param dir (Str)
 * @param key (Str)
 * @param id (u64)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_cache_file(Str dir, Str key, u64 id, Buf* out) { return false; }

/**
 * Stand in for web_cache_heads.
 * @param dir (Str)
 * @param key (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_cache_heads(Str dir, Str key, Buf* out) { return false; }

/**
 * Stand in for web_cache_may.
 * @param dir (Str)
 * @param key (Str)
 * @return (bool)
 */
bool web_cache_may(Str dir, Str key) { return false; }

/**
 * Stand in for web_cache_put.
 * @param dir (Str)
 * @param key (Str)
 * @param id (u64)
 * @param bytes (Str)
 * @return (bool)
 */
bool web_cache_put(Str dir, Str key, u64 id, Str bytes) { return false; }

/**
 * Stand in for web_is_sealed.
 * @return (bool)
 */
bool web_is_sealed(void) { return false; }

/**
 * Stand in for web_storage_flush.
 * @param w (Web*)
 * @return (void)
 */
void web_storage_flush(Web* w) {}

/**
 * Stand in for web_sw_answer.
 * @param b (struct Browser*)
 * @param key (Str)
 * @param f (const NetFetch*)
 * @param how (int)
 * @param client (Str)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* web_sw_answer(struct Browser* b, Str key, const NetFetch* f, int how, Str client,
                          const NetCallbacks* cb) {
    return NULL;
}

/**
 * Stand in for web_sw_elsewhere.
 * @param f (const WebSwFiles*)
 * @return (void)
 */
void web_sw_elsewhere(const WebSwFiles* f) {}

/**
 * Stand in for web_sw_files.
 * @param dir (Str)
 * @param each (void (*)(void* ud, Str head))
 * @param ud (void*)
 * @return (void)
 */
void web_sw_files(Str dir, void (*each)(void* ud, Str head), void* ud) {}

/**
 * Stand in for web_sw_head.
 * @param bytes (Str)
 * @return (size_t)
 */
size_t web_sw_head(Str bytes) { return 0; }

/**
 * Stand in for web_sw_path.
 * @param dir (Str)
 * @param key (Str)
 * @param scope (Str)
 * @param path (Buf*)
 * @return (bool)
 */
bool web_sw_path(Str dir, Str key, Str scope, Buf* path) { return false; }

/**
 * Stand in for web_sw_pushed.
 * @param b (struct Browser*)
 * @param key (Str)
 * @param scope (Str)
 * @param has (bool)
 * @param data (Str)
 * @return (void)
 */
void web_sw_pushed(struct Browser* b, Str key, Str scope, bool has, Str data) {}

/**
 * Stand in for web_sw_read.
 * @param bytes (Str)
 * @param out (WebSwFile*)
 * @return (bool)
 */
bool web_sw_read(Str bytes, WebSwFile* out) { return false; }

/**
 * Stand in for web_sw_shadow.
 * @param b (struct Browser*)
 * @param key (Str)
 * @param scope (Str)
 * @param bytes (Str)
 * @return (void)
 */
void web_sw_shadow(struct Browser* b, Str key, Str scope, Str bytes) {}

/**
 * Stand in for web_sw_write.
 * @param path (const char*)
 * @param bytes (Str)
 * @return (bool)
 */
bool web_sw_write(const char* path, Str bytes) { return false; }

/**
 * Stand in for web_tool_run.
 * @param w (Web*)
 * @param fn (void (*)(Web* w, JSContext* cx, void* ud))
 * @param ud (void*)
 * @return (void)
 */
void web_tool_run(Web* w, void (*fn)(Web* w, JSContext* cx, void* ud), void* ud) {}

const char web_sw_no_answer[] = "";

/**
 * No WebGPU here.
 * @param on (bool)
 * @return (void)
 */
void web_use_webgpu(bool on) { UNUSED(on); }

/**
 * No WebGPU here.
 * @return (bool) false
 */
bool web_uses_webgpu(void) { return false; }

/**
 * Fill no screen.
 * @param w (Web*)
 * @param e (Element*)
 * @param on (bool)
 * @return (void)
 */
void web_fullscreen_frame(Web* w, Element* e, bool on) {}

/**
 * Have no windows in other processes.
 * @param w (const WebWires*)
 * @param net (Net*)
 * @return (void)
 */
void web_wires_use(const WebWires* w, Net* net) {}

/**
 * Lose a message.
 * @param to (Web*)
 * @param m (const WebPosted*)
 * @return (void)
 */
void web_posted(Web* to, const WebPosted* m) {}

/**
 * Lose what comes for a port.
 * @param id (u64)
 * @param bytes (Str)
 * @param over (bool)
 * @return (void)
 */
void web_port_got(u64 id, Str bytes, bool over) {}

/**
 * Have no ports.
 * @return (void)
 */
void web_wires_turn(void) {}

/**
 * Find no ports in a message.
 * @param bytes (Str)
 * @param out (u64*)
 * @param max (size_t)
 * @return (size_t)
 */
size_t web_wires_in(Str bytes, u64* out, size_t max) { return 0; }

/**
 * Do nothing.
 * @param on (bool)
 * @return (void)
 */
void web_set_driven(bool on) { UNUSED(on); }

/**
 * Nobody drives the browser.
 * @return (bool)
 */
bool web_driven(void) { return false; }

/**
 * Do nothing.
 * @param b (Browser*)
 * @return (void)
 */
void web_sw_more(Browser* b) { UNUSED(b); }
