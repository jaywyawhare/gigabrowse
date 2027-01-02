#include "dev.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { TEXT_MAX = 20000, PROPS_MAX = 100000, PREVIEW_MAX = 5, PREVIEW_LIST = 100, STACK_MAX = 10 };

enum { ARGS_MAX = 20000, VALUES_MAX = 200000 };

#define ANSWER_MAX ((size_t)64 << 20)

/**
 * Return the one copy of the name of an isolated world, which is its key too.
 * @param name (Str)
 * @return (const char*)
 */
const char* dev_world(Str name) {
    for (size_t i = 0; i < dev.worlds.n; i++)
        if (str_eq(name, str_c(dev.worlds.p[i])))
            return dev.worlds.p[i];
    vec_push(&dev.worlds, str_dupz(name));
    return vec_last(&dev.worlds);
}

/**
 * Return the realm of a context while its document is still there.
 * @param c (const DevCtx*)
 * @param p (Page**) gets the page; may be NULL
 * @return (Web*) or NULL
 */
Web* dev_ctx_web(const DevCtx* c, Page** p) {
    Tab* t     = dev_tab(c->tab);
    Page* page = t && t->page ? browser_page(dev_side->browser(t), c->page) : NULL;
    if (!page || page_document_id(page) != c->doc || !page_web(page))
        return NULL;
    if (p)
        *p = page;
    return c->world ? web_world(page_web(page), c->world, true) : page_web(page);
}

/**
 * Send Runtime.executionContextCreated.
 * @param s (DevSession*)
 * @param c (const DevCtx*)
 * @return (void)
 */
void dev_ctx_say(DevSession* s, const DevCtx* c) {
    Page* p;
    if (!dev_ctx_web(c, &p))
        return;
    Buf b = {0}, frame = {0};
    dev_frame_id(p, &frame);
    dev_put(&b,
            "{'context':{'id':%d,'origin':%s,'name':%z,'uniqueId':'%d.%u','auxData':{'isDefault':"
            "%b,'type':%z,'frameId':%s}}}",
            c->id, page_origin(p), c->world ? c->world : "", c->id, c->doc, !c->world,
            c->world ? "isolated" : "default", buf_str(&frame));
    dev_emit_to(s, "Runtime.executionContextCreated", buf_str(&b));
    buf_free(&b);
    buf_free(&frame);
}

/**
 * Return the context of a page or of an isolated world in it; a new one is told to all tools.
 * @param p (Page*)
 * @param world (const char*) from dev_world, or NULL
 * @return (DevCtx*) valid until the next call; NULL when there is no realm
 */
DevCtx* dev_ctx(Page* p, const char* world) {
    u32 page = page_serial(p), doc = page_document_id(p);
    for (size_t i = 0; i < dev.ctxs.n; i++)
        if (dev.ctxs.p[i].page == page && dev.ctxs.p[i].doc == doc && dev.ctxs.p[i].world == world)
            return &dev.ctxs.p[i];
    Tab* t = dev_tab_of(p);
    if (!t || !page_web(p))
        return NULL;
    DevCtx c = {.id = ++dev.serials, .page = page, .doc = doc, .tab = t->id, .world = world};
    vec_push(&dev.ctxs, c);
    EACH_SESSION(s)
    if (s->kind == DEV_TARGET && s->tab == t->id && s->on & DEV_RUNTIME)
        dev_ctx_say(s, &c);
    return &vec_last(&dev.ctxs);
}

/**
 * Find a context by its number.
 * @param id (int)
 * @return (DevCtx*) or NULL
 */
static DevCtx* ctx_by(int id) {
    for (size_t i = 0; i < dev.ctxs.n; i++)
        if (dev.ctxs.p[i].id == id)
            return &dev.ctxs.p[i];
    return NULL;
}

/**
 * Note the contexts of a page and the frames in it.
 * @param p (Page*)
 * @return (void)
 */
static void note_all(Page* p) {
    if (page_web(p))
        dev_ctx(p, NULL);
    for (int i = 0; i < page_nframes(p); i++)
        note_all(page_frame(p, i));
}

/**
 * Let go of the older half of what was held for lines of the console, if there is too much of it: a
 * page can write to the console for ever.
 * @return (void)
 */
static void make_room(void) {
    size_t kept = 0, half = dev.objects.n / 2;
    if (dev.objects.n < VALUES_MAX)
        return;
    for (size_t i = 0; i < dev.objects.n; i++) {
        const DevObject o = dev.objects.p[i];
        if (i < half && !strcmp(o.group, "console")) {
            js_unroot(o.rt, o.root);
            free(o.group);
        } else
            dev.objects.p[kept++] = o;
    }
    dev.objects.n = kept;
}

/**
 * Hold an object for tools.
 * @param ctx (int)
 * @param rt (JSRuntime*)
 * @param v (JSValue)
 * @param group (Str)
 * @return (int) its number
 */
int dev_hold(int ctx, JSRuntime* rt, JSValue v, Str group) {
    make_room();
    vec_push(&dev.objects, (DevObject){.id    = ++dev.serials,
                                       .ctx   = ctx,
                                       .rt    = rt,
                                       .root  = js_root(rt, v),
                                       .group = str_dupz(group)});
    return dev.serials;
}

/**
 * Let go of objects.
 * @param ctx (int) 0: of any context
 * @param group (const char*) NULL: of any group
 * @param id (int) 0: any
 * @return (void)
 */
void dev_release(int ctx, const char* group, int id) {
    size_t kept = 0;
    for (size_t i = 0; i < dev.objects.n; i++) {
        const DevObject o = dev.objects.p[i];
        if ((ctx && o.ctx != ctx) || (group && strcmp(o.group, group)) || (id && o.id != id)) {
            dev.objects.p[kept++] = o;
            continue;
        }
        js_unroot(o.rt, o.root);
        free(o.group);
    }
    dev.objects.n = kept;
    if (!kept)
        vec_free(&dev.objects);
}

/**
 * Forget the contexts of a document, and tell tools.
 * @param page (u32)
 * @param doc (u32)
 * @return (void)
 */
void dev_ctx_drop(u32 page, u32 doc) {
    for (size_t i = dev.ctxs.n; i-- > 0;) {
        DevCtx c = dev.ctxs.p[i];
        if (c.page != page || c.doc != doc)
            continue;
        dev_release(c.id, NULL, 0);
        vec_remove(&dev.ctxs, i);
        Buf b = {0};
        dev_put(&b, "{'executionContextId':%d,'executionContextUniqueId':'%d.%u'}", c.id, c.id,
                c.doc);
        dev_emit(c.tab, DEV_RUNTIME, "Runtime.executionContextDestroyed", buf_str(&b));
        buf_free(&b);
    }
}

/**
 * Find the object that an objectId stands for.
 * @param id (Str)
 * @param tab (int) it has to be one of this tab
 * @param c (DevCtx**)
 * @param v (JSValue*)
 * @return (bool)
 */
bool dev_held(Str id, int tab, DevCtx** c, JSValue* v) {
    char z[40];
    snprintf(z, sizeof z, STR_FMT, (int)MIN(id.n, sizeof z - 1), id.p);
    int n = atoi(z);
    for (size_t i = 0; n && i < dev.objects.n; i++)
        if (dev.objects.p[i].id == n) {
            *c = ctx_by(dev.objects.p[i].ctx);
            *v = *dev.objects.p[i].root;
            return *c && (*c)->tab == tab;
        }
    return false;
}

/**
 * Take what is pending and make it undefined.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue quiet(JSContext* cx, JSValue v) {
    if (!js_is_exception(v))
        return v;
    js_take_exception(cx);
    return JS_UNDEFINED;
}

/**
 * Append the text of a value, cut when it is long.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param b (Buf*)
 * @return (void)
 */
static void put_text(JSContext* cx, JSValue v, Buf* b) {
    Arena a = {0};
    Str s   = js_to_str(cx, v, &a);
    if (!s.p)
        js_take_exception(cx);
    buf_puts(b, str_sub(s, 0, MIN(s.n, TEXT_MAX)));
    arena_free(&a);
}

/**
 * Append how an object is described in one line.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param kind (const char*) js_debug_kind
 * @param b (Buf*)
 * @return (void)
 */
static void describe(JSContext* cx, JSValue v, const char* kind, Buf* b) {
    Node* n = web_unwrap_node(v);
    if (n && n->type != NODE_ATTR) {
        dev_node_label(n, b);
        return;
    }
    if (js_is_function(v)) {
        Str src = js_debug_source(v);
        if (src.n)
            buf_puts(b, str_sub(src, 0, MIN(src.n, TEXT_MAX)));
        else
            buf_puts(b, S("function () { [native code] }"));
        return;
    }
    js_debug_text(cx, v, b);
}

/**
 * Append the members that tell what a value is: its type, and for a primitive its value.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param b (Buf*)
 * @return (bool) false: it is an object, and its description is still to come
 */
static bool put_primitive(JSContext* cx, JSValue v, Buf* b) {
    Buf t = {0};
    if (js_is_undefined(v))
        dev_put(b, "'type':'undefined'");
    else if (js_is_null(v))
        dev_put(b, "'type':'object','subtype':'null','value':null");
    else if (js_is_bool(v))
        dev_put(b, "'type':'boolean','value':%b", v == JS_TRUE);
    else if (js_is_number(v)) {
        f64 d = js_as_number(v);
        put_text(cx, v, &t);
        if (!isfinite(d) || (d == 0 && signbit(d)))
            dev_put(b, "'type':'number','unserializableValue':%s,'description':%s",
                    d == 0 ? S("-0") : buf_str(&t), d == 0 ? S("-0") : buf_str(&t));
        else
            dev_put(b, "'type':'number','value':%r,'description':%s", buf_str(&t), buf_str(&t));
    } else if (js_is_string(v))
        dev_put(b, "'type':'string','value':%s", js_str_atomic(cx, v));
    else if (js_is_bigint(v)) {
        put_text(cx, v, &t);
        buf_putc(&t, 'n');
        dev_put(b, "'type':'bigint','unserializableValue':%s,'description':%s", buf_str(&t),
                buf_str(&t));
    } else if (js_is_symbol(v)) {
        JSValue d = quiet(cx, js_get(cx, v, S("description")));
        buf_puts(&t, S("Symbol("));
        if (js_is_string(d))
            buf_puts(&t, js_str_atomic(cx, d));
        buf_putc(&t, ')');
        dev_put(b, "'type':'symbol','description':%s", buf_str(&t));
    } else {
        buf_free(&t);
        return false;
    }
    buf_free(&t);
    return true;
}

typedef struct Preview {
    JSContext* cx;
    Buf* b;
    int n, max;
    bool over;
} Preview;

/**
 * Append a property to a preview.
 * @param ud (void*) Preview
 * @param q (const JSDebugProp*)
 * @return (void)
 */
static void preview_prop(void* ud, const JSDebugProp* q) {
    Preview* p = ud;
    if (!(q->attrs & JS_ENUMERABLE) || js_is_symbol(q->key) || p->over)
        return;
    if (p->n >= p->max) {
        p->over = true;
        return;
    }
    Buf text         = {0};
    const char* kind = js_debug_kind(q->value);
    const char* type = "object";
    if (q->accessor)
        type = "accessor";
    else if (js_is_function(q->value))
        type = "function";
    else if (!js_is_object(q->value)) {
        type = js_is_undefined(q->value) ? "undefined"
               : js_is_bool(q->value)    ? "boolean"
               : js_is_number(q->value)  ? "number"
               : js_is_string(q->value)  ? "string"
               : js_is_bigint(q->value)  ? "bigint"
               : js_is_symbol(q->value)  ? "symbol"
                                         : "object";
        if (!js_is_symbol(q->value))
            put_text(p->cx, q->value, &text);
        text.n = MIN(text.n, 100);
    } else
        describe(p->cx, q->value, kind, &text);
    if (text.n > 200)
        text.n = 200;
    dev_put(p->b, "%r{'name':%s,'type':%z,'value':%s", p->n ? S(",") : S(""),
            js_str_atomic(p->cx, q->key), type, buf_str(&text));
    if (js_is_null(q->value) && !q->accessor)
        dev_put(p->b, ",'subtype':'null'");
    else if (kind && !q->accessor)
        dev_put(p->b, ",'subtype':%z", kind);
    buf_putc(p->b, '}');
    p->n++;
    buf_free(&text);
}

/**
 * Append the first properties of an object as an ObjectPreview.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param kind (const char*)
 * @param text (Str) its description
 * @param b (Buf*)
 * @return (void)
 */
static void put_preview(JSContext* cx, JSValue v, const char* kind, Str text, Buf* b) {
    Buf list  = {0};
    bool is   = kind && (!strcmp(kind, "array") || !strcmp(kind, "typedarray"));
    Preview p = {.cx = cx, .b = &list, .max = is ? PREVIEW_LIST : PREVIEW_MAX};
    p.over |= !js_debug_props(cx, v, PROPS_MAX, preview_prop, &p);
    dev_put(b, ",'preview':{'type':'object','description':%s,'overflow':%b,'properties':[%r]", text,
            p.over, buf_str(&list));
    if (kind)
        dev_put(b, ",'subtype':%z", kind);
    buf_putc(b, '}');
    buf_free(&list);
}

/**
 * Append a value as a RemoteObject.
 * @param cx (JSContext*)
 * @param ctx (int) of DevCtx
 * @param v (JSValue)
 * @param how (const DevShape*)
 * @param out (Buf*)
 * @return (void)
 */
static void remote(JSContext* cx, int ctx, JSValue v, const DevShape* how, Buf* out) {
    buf_putc(out, '{');
    if (put_primitive(cx, v, out)) {
        if (js_is_symbol(v))
            dev_put(out, ",'objectId':'%d'", dev_hold(ctx, js_runtime(cx), v, how->group));
        buf_putc(out, '}');
        return;
    }
    if (how->by_value) {
        dev_put(out, "'type':%z,'value':", js_is_function(v) ? "function" : "object");
        dev.unfit = dev_value(cx, v, out);
        buf_putc(out, '}');
        return;
    }
    const char* kind = js_debug_kind(v);
    Node* n          = web_unwrap_node(v);
    if (n && n->type != NODE_ATTR)
        kind = "node";
    Buf cls = {0}, text = {0};
    js_debug_class(cx, v, &cls);
    describe(cx, v, kind, &text);
    dev_put(out, "'type':%z,'className':%s,'description':%s,'objectId':'%d'",
            js_is_function(v) ? "function" : "object", buf_str(&cls), buf_str(&text),
            dev_hold(ctx, js_runtime(cx), v, how->group));
    if (kind)
        dev_put(out, ",'subtype':%z", kind);
    if (how->preview && !js_is_function(v))
        put_preview(cx, v, kind, buf_str(&text), out);
    buf_putc(out, '}');
    buf_free(&cls);
    buf_free(&text);
}

/**
 * Append a value as a RemoteObject.
 * @param cx (JSContext*)
 * @param ctx (int) the number of its context
 * @param v (JSValue)
 * @param how (const DevShape*)
 * @param out (Buf*)
 * @return (void)
 */
void dev_remote(JSContext* cx, int ctx, JSValue v, const DevShape* how, Buf* out) {
    js_debug_hush(js_runtime(cx), true);
    remote(cx, ctx, v, how, out);
    js_debug_hush(js_runtime(cx), false);
}

/**
 * Append an error as ExceptionDetails.
 * @param cx (JSContext*)
 * @param ctx (int)
 * @param err (JSValue)
 * @param how (const DevShape*)
 * @param out (Buf*)
 * @return (void)
 */
void dev_exception(JSContext* cx, int ctx, JSValue err, const DevShape* how, Buf* out) {
    Str file = {0};
    int line = 1, col = 1;
    DevShape plain = {.group = how->group, .preview = how->preview};
    js_error_location(cx, err, &file, &line, &col);
    dev_put(out,
            "{'exceptionId':%d,'text':'Uncaught','lineNumber':%d,'columnNumber':%d,'url':%s,"
            "'exception':",
            ++dev.serials, MAX(line - 1, 0), MAX(col - 1, 0), file.p ? file : S(""));
    dev_remote(cx, ctx, err, &plain, out);
    buf_putc(out, '}');
}

typedef struct Wait {
    int n, client, session, ctx;
    f64 id;
    DevShape how;
    char* group;
} Wait;

static VEC(Wait) waits;

/**
 * Append the members of an answer to evaluate and callFunctionOn.
 * @param cx (JSContext*)
 * @param ctx (int)
 * @param v (JSValue)
 * @param failed (bool) v was thrown
 * @param how (const DevShape*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_result(JSContext* cx, int ctx, JSValue v, bool failed, const DevShape* how,
                       Buf* out) {
    DevShape plain = {.group = how->group, .preview = how->preview};
    buf_puts(out, S("{\"result\":"));
    dev_remote(cx, ctx, v, failed ? &plain : how, out);
    if (failed) {
        buf_puts(out, S(",\"exceptionDetails\":"));
        dev_exception(cx, ctx, v, how, out);
    }
    buf_putc(out, '}');
}

/**
 * A promise that a tool waits for has settled: answer.
 * @param c (JSCall*) magic 1: it was rejected
 * @return (JSValue)
 */
static JSValue settled(JSCall* c) {
    int n = js_as_int(js_closure_get(c->callee, 0));
    for (size_t i = 0; i < waits.n; i++) {
        if (waits.p[i].n != n)
            continue;
        Wait w = waits.p[i];
        vec_remove(&waits, i);
        w.how.group = str_c(w.group);
        Buf b       = {0};
        dev.unfit   = NULL;
        put_result(c->cx, w.ctx, js_argn(c, 0), c->magic, &w.how, &b);
        const Str why = str_c(dev.unfit);
        dev_reply(w.client, w.session, w.id, why.n ? S("") : buf_str(&b), why);
        buf_free(&b);
        free(w.group);
        break;
    }
    return JS_UNDEFINED;
}

/**
 * Answer a call once a promise has settled.
 * @param c (DevCall*)
 * @param w (Web*)
 * @param ctx (int)
 * @param promise (JSValue)
 * @param how (const DevShape*)
 * @return (void)
 */
void dev_wait(DevCall* c, Web* w, int ctx, JSValue promise, const DevShape* how) {
    JSContext* cx = web_context(w);
    Wait x        = {.n       = ++dev.serials,
                     .client  = c->s->client->serial,
                     .session = c->s->serial,
                     .ctx     = ctx,
                     .id      = c->id,
                     .how     = *how,
                     .group   = str_dupz(how->group)};
    vec_push(&waits, x);
    c->later     = true;
    JSValue n    = js_int(x.n);
    JSValue ok   = js_closure(cx, S(""), settled, 1, 0, &n, 1);
    JSValue bad  = js_closure(cx, S(""), settled, 1, 1, &n, 1);
    JSValue then = js_promise_then(cx, promise, ok, bad);
    UNUSED(quiet(cx, then));
}

/**
 * Tell tools that what they waited for will not come: its context is gone.
 * @return (void)
 */
static void waits_over(void) {
    for (size_t i = waits.n; i-- > 0;)
        if (!ctx_by(waits.p[i].ctx)) {
            Wait w = waits.p[i];
            vec_remove(&waits, i);
            dev_reply(w.client, w.session, w.id, S(""), S("Execution context was destroyed."));
            free(w.group);
        }
}

/**
 * Find the context that a call names, or the one of the page.
 * @param c (DevCall*) fails when there is none
 * @param key (const char*) of the parameter with its number
 * @return (DevCtx*)
 */
static DevCtx* ctx_of(DevCall* c, const char* key) {
    DevCtx* x = json_get(c->p, key) ? ctx_by((int)json_num(c->p, key, 0)) : NULL;
    Str u     = json_text(c->p, "uniqueContextId");
    if (!json_get(c->p, key) && u.n) {
        char z[24];
        snprintf(z, sizeof z, STR_FMT, (int)MIN(u.n, sizeof z - 1), u.p);
        x = ctx_by(atoi(z));
    } else if (!json_get(c->p, key))
        x = dev_ctx(c->t->page, NULL);
    if (x && x->tab == c->t->id && dev_ctx_web(x, NULL))
        return x;
    dev_fail(c, "Cannot find context with specified id");
    return NULL;
}

/**
 * Read how a tool wants its result.
 * @param c (const DevCall*)
 * @return (DevShape)
 */
static DevShape shape_of(const DevCall* c) {
    return (DevShape){.by_value = json_true(c->p, "returnByValue"),
                      .preview  = json_true(c->p, "generatePreview"),
                      .group    = json_text(c->p, "objectGroup")};
}

typedef struct Job {
    DevCall* c;
    DevCtx ctx;
    JSValue self;
} Job;

/**
 * Finish a call with what its code returned or threw.
 * @param j (const Job*)
 * @param w (Web*)
 * @param v (JSValue)
 * @return (void)
 */
static void finish(const Job* j, Web* w, JSValue v) {
    JSContext* cx = web_context(w);
    DevShape how  = shape_of(j->c);
    bool failed   = js_is_exception(v);
    if (failed && js_stopped(cx)) {
        js_take_exception(cx);
        dev_fail(j->c, "Execution was terminated");
        return;
    }
    if (failed)
        v = js_take_exception(cx);
    if (!failed && json_true(j->c->p, "awaitPromise") && js_is_promise(v))
        dev_wait(j->c, w, j->ctx.id, v, &how);
    else {
        dev.unfit = NULL;
        put_result(cx, j->ctx.id, v, failed, &how, &j->c->out);
        if (dev.unfit)
            dev_fail(j->c, "%s", dev.unfit);
    }
}

/**
 * Find the context that a realm belongs to.
 * @param cx (const JSContext*)
 * @param w (Web**)
 * @return (DevCtx*) or NULL
 */
static DevCtx* ctx_with(const JSContext* cx, Web** w) {
    for (size_t i = 0; i < dev.ctxs.n; i++) {
        *w = dev_ctx_web(&dev.ctxs.p[i], NULL);
        if (*w && web_context(*w) == cx)
            return &dev.ctxs.p[i];
    }
    return NULL;
}

typedef struct Found {
    Web* w;
    JSValue list;
} Found;

/**
 * Add an element that $$ found to its list.
 * @param ud (void*) Found
 * @param e (Element*)
 * @return (void)
 */
static void add_found(void* ud, Element* e) {
    Found* f = ud;
    js_array_push(web_context(f->w), f->list, web_wrap_node(f->w, &e->n));
}

/**
 * $(selector, root) and, with magic 1, $$(selector, root) of the console.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue find_elements(JSCall* c) {
    Web* w;
    DevCtx* x = ctx_with(c->cx, &w);
    Page* p   = NULL;
    Arena a   = {0};
    Node* n   = web_unwrap_node(js_argn(c, 1));
    if (!x || !dev_ctx_web(x, &p) || !page_document(p))
        return JS_NULL;
    Selector* s = selector_parse(js_to_str(c->cx, js_argn(c, 0), &a), false, false);
    arena_free(&a);
    if (!s)
        return js_throw_error(c->cx, JS_SYNTAX_ERROR, "This is not a valid selector");
    if (!n)
        n = &page_document(p)->n;
    Found f = {w, js_array(c->cx, NULL, 0)};
    if (c->magic)
        selector_query_all(s, n, add_found, &f);
    Element* one = c->magic ? NULL : selector_query(s, n);
    selector_free(s);
    return c->magic ? f.list : web_wrap_node(w, one ? &one->n : NULL);
}

/**
 * Put $0, $ and $$ into a realm for the time of a call, unless the page has its own.
 * @param w (Web*)
 * @param tab (int)
 * @param on (bool) false: take them away again
 * @param ours (bool[3]) which of them were put there: calls can lie in one another
 * @return (void)
 */
static void line_tools(Web* w, int tab, bool on, bool ours[3]) {
    static const char* const names[] = {"$0", "$", "$$"};
    JSContext* cx                    = web_context(w);
    JSValue g                        = js_global(cx);
    for (int i = 0; i < 3; i++) {
        Str name = str_c(names[i]);
        if (!on) {
            if (ours[i])
                js_delete(cx, g, name);
            continue;
        }
        ours[i] = js_has(cx, g, name) == 0;
        if (ours[i])
            js_define(cx, g, name,
                      i ? js_function(cx, name, find_elements, 1, i - 1, NULL)
                        : web_wrap_node(w, dev_chosen(dev_tab(tab))),
                      JS_CONFIGURABLE | JS_WRITABLE);
    }
}

/**
 * Run the code of a tool in a page, whose policy about eval is not for it.
 * @param p (Page*)
 * @param w (Web*)
 * @param fn (void (*)(Web*, JSContext*, void*))
 * @param j (Job*)
 * @return (void)
 */
static void run_job(Page* p, Web* w, void (*fn)(Web*, JSContext*, void*), Job* j) {
    JSRuntime* rt = browser_runtime(page_browser(p));
    js_tools_eval(rt, true);
    DEV_PG(page_call_in(p, w, fn, j));
    js_tools_eval(rt, false);
}

/**
 * Runtime.evaluate, in its realm.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) Job
 * @return (void)
 */
static void evaluate_in(Web* w, JSContext* cx, void* ud) {
    const Job* j = ud;
    bool line    = json_true(j->c->p, "includeCommandLineAPI"), ours[3];
    if (line)
        line_tools(w, j->ctx.tab, true, ours);
    Str src   = json_text(j->c->p, "expression");
    JSValue v = js_eval(cx, src, S(""), 1, JS_EVAL_SCRIPT);
    if (js_is_exception(v) && !js_stopped(cx) && src.n && src.p[0] == '{') {
        JSValue first = js_take_exception(cx);
        Buf b         = {0};
        dev_put(&b, "(%r\n)", src);
        v = js_eval(cx, buf_str(&b), S(""), 1, JS_EVAL_SCRIPT);
        buf_free(&b);
        if (js_is_exception(v)) {
            js_take_exception(cx);
            js_throw(cx, first);
        }
    }
    finish(j, w, v);
    if (line)
        line_tools(w, j->ctx.tab, false, ours);
}

/**
 * Runtime.evaluate.
 * @param c (DevCall*)
 * @return (void)
 */
static void evaluate(DevCall* c) {
    if (json_true(c->p, "throwOnSideEffect")) {
        dev_put(&c->out, "{'result':{'type':'undefined'},'exceptionDetails':{'exceptionId':1,"
                         "'text':'Uncaught','lineNumber':0,'columnNumber':0,'exception':{'type':"
                         "'object','subtype':'error','className':'EvalError','description':"
                         "'EvalError: Possible side-effect in debug-evaluate'}}}");
        return;
    }
    DevCtx* x = ctx_of(c, "contextId");
    if (!x)
        return;
    Job j = {.c = c, .ctx = *x};
    Page* p;
    Web* w = dev_ctx_web(x, &p);
    if (json_true(c->p, "userGesture"))
        page_acted(p);
    run_job(p, w, evaluate_in, &j);
}

/**
 * Read a CallArgument.
 * @param cx (JSContext*)
 * @param tab (int) objects have to be of this tab
 * @param a (const Json*)
 * @return (JSValue) JS_EXCEPTION with an error pending
 */
JSValue dev_argument(JSContext* cx, int tab, const Json* a) {
    Str id = json_text(a, "objectId"), odd = json_text(a, "unserializableValue");
    const Json* v = json_get(a, "value");
    if (id.n) {
        DevCtx* c;
        JSValue o;
        if (dev_held(id, tab, &c, &o))
            return o;
        return js_throw_error(cx, JS_ERROR, "Could not find object with given id");
    }
    if (odd.n) {
        if (odd.p[odd.n - 1] == 'n' && odd.n < 1000) {
            for (size_t i = odd.p[0] == '-'; i + 1 < odd.n; i++)
                if (!ch_digit(odd.p[i]))
                    return JS_UNDEFINED;
            return js_eval(cx, odd, S(""), 1, JS_EVAL_SCRIPT);
        }
        return js_number(str_eq(odd, S("Infinity"))    ? INFINITY
                         : str_eq(odd, S("-Infinity")) ? -INFINITY
                         : str_eq(odd, S("-0"))        ? -0.0
                                                       : NAN);
    }
    return v ? js_json_parse(cx, v->raw) : JS_UNDEFINED;
}

/**
 * Runtime.callFunctionOn, in its realm.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) Job
 * @return (void)
 */
static void call_in(Web* w, JSContext* cx, void* ud) {
    const Job* j = ud;
    Buf b        = {0};
    dev_put(&b, "(%r\n)", json_text(j->c->p, "functionDeclaration"));
    JSValue f = js_eval(cx, buf_str(&b), S(""), 1, JS_EVAL_SCRIPT);
    buf_free(&b);
    int argc         = 0;
    const Json* list = json_get(j->c->p, "arguments");
    if (!js_is_exception(f) && !js_is_function(f)) {
        dev_fail(j->c, "Given expression does not evaluate to a function");
        return;
    }
    int most = 0;
    for (const Json* a = list ? list->child : NULL; a; a = a->next)
        most++;
    if (most > ARGS_MAX) {
        dev_fail(j->c, "Too many arguments");
        return;
    }
    JSValue argv[most + 1];
    for (const Json* a = list ? list->child : NULL; a; a = a->next) {
        argv[argc] = dev_argument(cx, j->ctx.tab, a);
        if (js_is_exception(argv[argc])) {
            Arena ar    = {0};
            JSValue why = js_take_exception(cx);
            Str s       = js_to_str(cx, quiet(cx, js_get(cx, why, S("message"))), &ar);
            dev_fail(j->c, STR_FMT, STR_ARG(s));
            arena_free(&ar);
            return;
        }
        argc++;
    }
    finish(j, w, js_is_exception(f) ? f : js_call(cx, f, j->self, argc, argv));
}

/**
 * Runtime.callFunctionOn.
 * @param c (DevCall*)
 * @return (void)
 */
static void call_function(DevCall* c) {
    Job j = {.c = c, .self = JS_UNDEFINED};
    DevCtx* x;
    Str id = json_text(c->p, "objectId");
    if (!id.n)
        x = ctx_of(c, "executionContextId");
    else if (!dev_held(id, c->t->id, &x, &j.self)) {
        x = NULL;
        dev_fail(c, "Could not find object with given id");
    }
    Page* p;
    Web* w = x ? dev_ctx_web(x, &p) : NULL;
    if (!w) {
        if (x)
            dev_fail(c, "Cannot find context with specified id");
        return;
    }
    j.ctx = *x;
    if (json_true(c->p, "userGesture"))
        page_acted(p);
    run_job(p, w, call_in, &j);
}

typedef struct Props {
    JSContext* cx;
    int ctx, n;
    DevShape how;
    Buf* out;
    bool own, accessors, inherited;
    Map seen;
} Props;

/**
 * Append a PropertyDescriptor.
 * @param ud (void*) Props
 * @param q (const JSDebugProp*)
 * @return (void)
 */
static void put_prop(void* ud, const JSDebugProp* q) {
    Props* p = ud;
    Buf name = {0};
    if ((p->accessors && !q->accessor) || (p->inherited && !q->accessor && !p->accessors) ||
        p->out->n > ANSWER_MAX)
        return;
    if (js_is_symbol(q->key))
        put_primitive(p->cx, q->key, &name);
    Str key = js_is_symbol(q->key) ? S("Symbol") : js_str_atomic(p->cx, q->key);
    if (js_is_symbol(q->key)) {
        JSValue d = quiet(p->cx, js_get(p->cx, q->key, S("description")));
        name.n    = 0;
        buf_puts(&name, S("Symbol("));
        if (js_is_string(d))
            buf_puts(&name, js_str_atomic(p->cx, d));
        buf_putc(&name, ')');
        key = buf_str(&name);
    } else {
        buf_puts(&name, key);
        key = buf_str(&name);
        if (map_has(&p->seen, key)) {
            buf_free(&name);
            return;
        }
        map_set(&p->seen, key, p);
    }
    if (p->n++)
        buf_putc(p->out, ',');
    dev_put(p->out, "{'name':%s,'configurable':%b,'enumerable':%b,'isOwn':%b", key,
            (q->attrs & JS_CONFIGURABLE) != 0, (q->attrs & JS_ENUMERABLE) != 0, !p->inherited);
    if (q->accessor) {
        buf_puts(p->out, S(",\"get\":"));
        dev_remote(p->cx, p->ctx, q->get, &p->how, p->out);
        buf_puts(p->out, S(",\"set\":"));
        dev_remote(p->cx, p->ctx, q->set, &p->how, p->out);
    } else {
        dev_put(p->out, ",'writable':%b,'value':", (q->attrs & JS_WRITABLE) != 0);
        dev_remote(p->cx, p->ctx, q->value, &p->how, p->out);
    }
    if (js_is_symbol(q->key)) {
        buf_puts(p->out, S(",\"symbol\":"));
        dev_remote(p->cx, p->ctx, q->key, &p->how, p->out);
    }
    buf_putc(p->out, '}');
    buf_free(&name);
}

/**
 * Append an InternalPropertyDescriptor.
 * @param p (Props*)
 * @param name (const char*)
 * @param v (JSValue)
 * @return (void)
 */
static void put_internal(Props* p, const char* name, JSValue v) {
    if (p->n++)
        buf_putc(p->out, ',');
    dev_put(p->out, "{'name':%z,'value':", name);
    dev_remote(p->cx, p->ctx, v, &p->how, p->out);
    buf_putc(p->out, '}');
}

typedef struct Entries {
    JSContext* cx;
    JSValue list;
} Entries;

/**
 * Add an entry of a Map or a Set to a list of objects with a key and a value.
 * @param ud (void*) Entries
 * @param key (JSValue)
 * @param value (JSValue)
 * @return (void)
 */
static void add_entry(void* ud, JSValue key, JSValue value) {
    Entries* e = ud;
    JSValue o  = js_object_proto(e->cx, JS_NULL);
    if (key != JS_EMPTY)
        js_set(e->cx, o, S("key"), key);
    js_set(e->cx, o, S("value"), value);
    js_array_push(e->cx, e->list, o);
}

/**
 * Append what an object has besides its properties.
 * @param p (Props*)
 * @param v (JSValue)
 * @return (void)
 */
static void put_internals(Props* p, JSValue v) {
    static const char* const states[] = {"pending", "fulfilled", "rejected"};
    const char* kind                  = js_debug_kind(v);
    p->n                              = 0;
    put_internal(p, "[[Prototype]]", js_debug_proto(p->cx, v));
    if (js_is_promise(v)) {
        JSValue r = JS_UNDEFINED;
        int state = js_promise_state(v, &r);
        put_internal(p, "[[PromiseState]]", js_string(p->cx, str_c(states[state])));
        put_internal(p, "[[PromiseResult]]", r);
    }
    if (kind && (!strcmp(kind, "map") || !strcmp(kind, "set"))) {
        Entries e = {.cx = p->cx, .list = js_array(p->cx, NULL, 0)};
        js_debug_entries(v, add_entry, &e);
        put_internal(p, "[[Entries]]", e.list);
    }
}

/**
 * Runtime.getProperties, in its realm.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) Job
 * @return (void)
 */
static void props_in(Web* w, JSContext* cx, void* ud) {
    const Job* j = ud;
    UNUSED(w);
    Props p = {.cx  = cx,
               .ctx = j->ctx.id,
               .out = &j->c->out,
               .how = {.preview = json_true(j->c->p, "generatePreview"), .group = S("console")},
               .own = json_true(j->c->p, "ownProperties"),
               .accessors = json_true(j->c->p, "accessorPropertiesOnly")};
    buf_puts(p.out, S("{\"result\":["));
    js_debug_props(cx, j->self, PROPS_MAX, put_prop, &p);
    JSValue o = p.own ? JS_NULL : js_debug_proto(cx, j->self);
    for (p.inherited = true; js_is_object(o); o = js_debug_proto(cx, o))
        js_debug_props(cx, o, PROPS_MAX, put_prop, &p);
    buf_puts(p.out, S("],\"internalProperties\":["));
    if (!p.accessors)
        put_internals(&p, j->self);
    buf_puts(p.out, S("]}"));
    map_free(&p.seen);
}

/**
 * Do something with the object that a call names, in its realm.
 * @param c (DevCall*) fails when there is none
 * @param fn (void (*)(Web* w, JSContext* cx, void* ud)) gets a Job
 * @return (void)
 */
static void on_object(DevCall* c, void (*fn)(Web* w, JSContext* cx, void* ud)) {
    Job j = {.c = c};
    DevCtx* x;
    Page* p;
    Web* w = NULL;
    if (dev_held(json_text(c->p, "objectId"), c->t->id, &x, &j.self))
        w = dev_ctx_web(x, &p);
    if (!w) {
        dev_fail(c, "Could not find object with given id");
        return;
    }
    j.ctx = *x;
    DEV_PG(page_call_in(p, w, fn, &j));
}

/**
 * Runtime.getProperties.
 * @param c (DevCall*)
 * @return (void)
 */
static void get_properties(DevCall* c) { on_object(c, props_in); }

typedef struct Listeners {
    JSContext* cx;
    const Job* j;
    int n;
} Listeners;

/**
 * Append an EventListener.
 * @param ud (void*) Listeners
 * @param h (const WebHeard*)
 * @return (void)
 */
static void put_listener(void* ud, const WebHeard* h) {
    Listeners* l     = ud;
    Buf* out         = &l->j->c->out;
    const DevShape s = {.group = json_text(l->j->c->p, "objectGroup")};
    u32 script       = 0;
    int line = 1, col = 1;
    if (js_is_object(h->fn))
        js_debug_function(h->fn, &script, &line, &col);
    dev_put(out,
            "%r{'type':%s,'useCapture':%b,'passive':%b,'once':%b,'scriptId':'%u',"
            "'lineNumber':%d,'columnNumber':%d",
            l->n++ ? S(",") : S(""), h->type, h->capture, h->passive, h->once, script, line - 1,
            col - 1);
    if (js_is_object(h->fn)) {
        buf_puts(out, S(",\"handler\":"));
        dev_remote(l->cx, l->j->ctx.id, h->fn, &s, out);
    }
    buf_putc(out, '}');
}

/**
 * DOMDebugger.getEventListeners, in the realm of the object.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) Job
 * @return (void)
 */
static void listeners_in(Web* w, JSContext* cx, void* ud) {
    Listeners l = {.cx = cx, .j = ud};
    UNUSED(w);
    buf_puts(&l.j->c->out, S("{\"listeners\":["));
    web_each_listener(l.j->self, put_listener, &l);
    buf_puts(&l.j->c->out, S("]}"));
}

/**
 * DOMDebugger.getEventListeners.
 * @param c (DevCall*)
 * @return (void)
 */
static void get_listeners(DevCall* c) { on_object(c, listeners_in); }

/**
 * Append a line of a stack trace, "name (url:line:column)", as a CallFrame.
 * @param one (Str)
 * @param more (bool) there was one before it
 * @param b (Buf*)
 * @return (void)
 */
static void put_frame(Str one, bool more, Buf* b) {
    Str name        = S("");
    ptrdiff_t paren = str_find(one, S(" ("));
    int num[2]      = {1, 1};
    if (paren >= 0 && str_ends(one, S(")"))) {
        name = str_sub(one, 0, (size_t)paren);
        one  = str_sub(one, (size_t)paren + 2, one.n - 1);
    }
    for (int k = 1; k >= 0; k--) {
        size_t e = one.n;
        while (e && ch_digit(one.p[e - 1]))
            e--;
        if (e == one.n || !e || one.p[e - 1] != ':')
            continue;
        char z[12];
        snprintf(z, sizeof z, STR_FMT, (int)MIN(one.n - e, 11), one.p + e);
        num[k] = atoi(z);
        one.n  = e - 1;
    }
    dev_put(b, "%r{'functionName':%s,'scriptId':'0','url':%s,'lineNumber':%d,'columnNumber':%d}",
            more ? S(",") : S(""), name, one, num[0] - 1, num[1] - 1);
}

/**
 * Append the functions at work as CallFrames.
 * @param cx (JSContext*)
 * @param b (Buf*)
 * @return (int) how many
 */
static int put_stack(JSContext* cx, Buf* b) {
    Arena a   = {0};
    Str stack = js_capture_stack(cx, &a, 0);
    int n     = 0;
    while (stack.n && n < STACK_MAX) {
        ptrdiff_t nl = str_find_ch(stack, '\n');
        Str one      = str_trim(str_sub(stack, 0, nl < 0 ? stack.n : (size_t)nl));
        stack        = nl < 0 ? S("") : str_sub(stack, (size_t)nl + 1, stack.n);
        if (str_starts(one, S("at ")))
            put_frame(str_sub(one, 3, one.n), n++ > 0, b);
    }
    arena_free(&a);
    return n;
}

/**
 * WebWatch: a script has called the console.
 * @param ud (void*)
 * @param w (Web*)
 * @param kind (const char*)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @param text (Str)
 * @return (void)
 */
static void on_console(void* ud, Web* w, const char* kind, int argc, const JSValue* argv,
                       Str text) {
    UNUSED(ud);
    UNUSED(text);
    JSContext* cx = web_context(w);
    DevCtx* x     = ctx_with(cx, &w);
    dev_side->console();
    if (!x || !dev_wants(x->tab, DEV_RUNTIME))
        return;
    Buf b        = {0};
    DevCtx c     = *x;
    DevShape how = {.preview = true, .group = S("console")};
    dev_put(&b, "{'type':%z,'args':[", kind);
    for (int i = 0; i < argc && b.n < ANSWER_MAX; i++) {
        if (i)
            buf_putc(&b, ',');
        dev_remote(cx, c.id, argv[i], &how, &b);
    }
    dev_put(&b, "],'executionContextId':%d,'timestamp':%f,'stackTrace':{'callFrames':[", c.id,
            wall_ms());
    put_stack(cx, &b);
    buf_puts(&b, S("]}}"));
    dev_emit(c.tab, DEV_RUNTIME, "Runtime.consoleAPICalled", buf_str(&b));
    buf_free(&b);
}

/**
 * WebWatch: nobody caught an error.
 * @param ud (void*)
 * @param w (Web*)
 * @param err (JSValue)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @param col (int)
 * @return (void)
 */
static void on_thrown(void* ud, Web* w, JSValue err, Str text, Str file, int line, int col) {
    UNUSED(ud);
    UNUSED(text);
    JSContext* cx = web_context(w);
    DevCtx* x     = ctx_with(cx, &w);
    dev_side->console();
    if (!x || !dev_wants(x->tab, DEV_RUNTIME))
        return;
    DevCtx c     = *x;
    Buf b        = {0};
    DevShape how = {.preview = true, .group = S("console")};
    dev_put(&b,
            "{'timestamp':%f,'exceptionDetails':{'exceptionId':%d,'text':'Uncaught',"
            "'lineNumber':%d,'columnNumber':%d,'url':%s,'executionContextId':%d,'exception':",
            wall_ms(), ++dev.serials, MAX(line - 1, 0), MAX(col - 1, 0), file, c.id);
    dev_remote(cx, c.id, err, &how, &b);
    buf_puts(&b, S("}}"));
    dev_emit(c.tab, DEV_RUNTIME, "Runtime.exceptionThrown", buf_str(&b));
    buf_free(&b);
}

/**
 * Tell the tools of a tab what becomes of a WebTransport session.
 * @param tab (int)
 * @param n (const WebSocketNews*)
 * @return (void)
 */
static void on_session(int tab, const WebSocketNews* n) {
    const char* name = n->what == SOCKET_NEW    ? "Network.webTransportCreated"
                       : n->what == SOCKET_OPEN ? "Network.webTransportConnectionEstablished"
                                                : "Network.webTransportClosed";
    Buf b            = {0};
    dev_put(&b, "{'transportId':'%d.%u','timestamp':%f", (int)dev.place, n->id, dev_stamp());
    if (n->what == SOCKET_NEW)
        dev_put(&b, ",'url':%s", n->text);
    buf_putc(&b, '}');
    dev_emit(tab, DEV_NETWORK, name, buf_str(&b));
    buf_free(&b);
}

/**
 * WebWatch: something happens to a WebSocket of a page.
 * @param ud (void*)
 * @param w (Web*)
 * @param n (const WebSocketNews*)
 * @return (void)
 */
static void on_socket(void* ud, Web* w, const WebSocketNews* n) {
    static const char* const names[] = {"webSocketCreated",    "webSocketHandshakeResponseReceived",
                                        "webSocketFrameSent",  "webSocketFrameReceived",
                                        "webSocketFrameError", "webSocketClosed"};
    UNUSED(ud);
    const DevCtx* x = ctx_with(web_context(w), &w);
    if (!x || !dev_wants(x->tab, DEV_NETWORK))
        return;
    char name[60];
    Buf b = {0}, data = {0};
    if (n->session) {
        on_session(x->tab, n);
        return;
    }
    dev_put(&b, "{'requestId':'%d.%u','timestamp':%f", (int)dev.place, n->id, dev_stamp());
    if (n->what == SOCKET_NEW) {
        dev_put(&b, ",'url':%s,'initiator':{'type':'script','stack':{'callFrames':[", n->text);
        put_stack(web_context(w), &b);
        buf_puts(&b, S("]}}"));
    } else if (n->what == SOCKET_OPEN) {
        dev_put(&b, ",'response':{'status':101,'statusText':'Switching Protocols','headers':{");
        dev_put(&b, "'Upgrade':'websocket','Connection':'Upgrade'");
        if (n->text.n)
            dev_put(&b, ",'Sec-WebSocket-Protocol':%s", n->text);
        if (n->more.n)
            dev_put(&b, ",'Sec-WebSocket-Extensions':%s", n->more);
        buf_puts(&b, S("}}"));
    } else if (n->what == SOCKET_SENT || n->what == SOCKET_GOT) {
        if (n->binary)
            base64_put(n->text, &data);
        dev_put(&b, ",'response':{'opcode':%d,'mask':%b,'payloadData':%s}", n->binary ? 2 : 1,
                n->what == SOCKET_SENT, n->binary ? buf_str(&data) : n->text);
    } else if (n->what == SOCKET_FAILED)
        dev_put(&b, ",'errorMessage':'Error in connection establishment'");
    buf_putc(&b, '}');
    const int tab = x->tab;
    snprintf(name, sizeof name, "Network.%s", names[n->what]);
    dev_emit(tab, DEV_NETWORK, name, buf_str(&b));
    if (n->what == SOCKET_NEW) {
        b.n = 0;
        dev_put(&b,
                "{'requestId':'%d.%u','timestamp':%f,'wallTime':%f,'request':{'headers':{"
                "'Upgrade':'websocket','Connection':'Upgrade','Sec-WebSocket-Version':'13'}}}",
                (int)dev.place, n->id, dev_stamp(), wall_ms() / 1000);
        dev_emit(tab, DEV_NETWORK, "Network.webSocketWillSendHandshakeRequest", buf_str(&b));
    }
    buf_free(&b);
    buf_free(&data);
}

/**
 * WebWatch: a page has changed what its site keeps.
 * @param ud (void*)
 * @param p (Page*)
 * @return (void)
 */
static void on_kept(void* ud, Page* p) {
    UNUSED(ud);
    const Tab* t = dev_tab_of(p);
    if (t)
        dev_store_changed(t->id);
}

/**
 * WebWatch: a request is about to go out.
 * @param ud (void*)
 * @param w (Web*)
 * @param p (Page*)
 * @param url (Str)
 * @param line (int)
 * @return (void)
 */
static void on_asks(void* ud, Web* w, Page* p, Str url, int line) {
    UNUSED(ud);
    Tab* t = dev_tab_of(p);
    if (!t || !dev_wants(t->id, DEV_NETWORK))
        return;
    Buf b = {0}, at = {0};
    dev_url(p, &at);
    buf_puts(&b, S("{\"type\":\"script\",\"stack\":{\"callFrames\":["));
    if (!put_stack(web_context(w), &b)) {
        b.n = 0;
        dev_put(&b, "{'type':%z,'url':%s,'lineNumber':%d}", line > 0 ? "parser" : "other",
                buf_str(&at), MAX(line - 1, 0));
    } else
        buf_puts(&b, S("]}}"));
    dev_side->asks(t, url, buf_str(&b));
    buf_free(&b);
    buf_free(&at);
}

/**
 * Listen to the consoles of all pages.
 * @return (void)
 */
void dev_console_begin(void) {
    static const WebWatch watch = {.console = on_console,
                                   .thrown  = on_thrown,
                                   .socket  = on_socket,
                                   .kept    = on_kept,
                                   .asks    = on_asks};
    web_watch                   = &watch;
}

/**
 * A script calls a function that a tool has put into the page.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue binding(JSCall* c) {
    JSValue name = js_closure_get(c->callee, 0), arg = js_argn(c, 0);
    int id    = js_as_int(js_closure_get(c->callee, 1));
    DevCtx* x = ctx_by(id);
    if (!js_is_string(arg))
        return js_throw_error(c->cx, JS_ERROR, "Invalid arguments: should be exactly one string.");
    if (!x)
        return JS_UNDEFINED;
    Buf b = {0};
    dev_put(&b, "{'name':%s,", js_str_atomic(c->cx, name));
    dev_put(&b, "'payload':%s,'executionContextId':%d}", js_str_atomic(c->cx, arg), id);
    dev_emit(x->tab, DEV_RUNTIME, "Runtime.bindingCalled", buf_str(&b));
    buf_free(&b);
    return JS_UNDEFINED;
}

typedef struct Bind {
    const char* name;
    int ctx;
} Bind;

/**
 * Put a binding into a realm.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) Bind
 * @return (void)
 */
static void bind_in(Web* w, JSContext* cx, void* ud) {
    const Bind* b = ud;
    UNUSED(w);
    JSValue caps[] = {js_string(cx, str_c(b->name)), js_int(b->ctx)};
    if (!js_define(cx, js_global(cx), str_c(b->name),
                   js_closure(cx, str_c(b->name), binding, 1, 0, caps, 2), JS_WC))
        js_take_exception(cx);
}

/**
 * Runtime.addBinding: in every context of the tab, now and later.
 * @param c (DevCall*)
 * @return (void)
 */
static void add_binding(DevCall* c) {
    Str name = json_text(c->p, "name");
    vec_push(&c->s->bindings, str_dupz(name));
    note_all(c->t->page);
    for (size_t i = 0; i < dev.ctxs.n; i++) {
        DevCtx x = dev.ctxs.p[i];
        Page* p;
        Web* w = x.tab == c->t->id ? dev_ctx_web(&x, &p) : NULL;
        Bind b = {vec_last(&c->s->bindings), x.id};
        if (w)
            DEV_PG(page_call_in(p, w, bind_in, &b));
    }
}

/**
 * Runtime.removeBinding: documents that come do not get it.
 * @param c (DevCall*)
 * @return (void)
 */
static void remove_binding(DevCall* c) {
    Str name = json_text(c->p, "name");
    for (size_t i = c->s->bindings.n; i-- > 0;)
        if (str_eq(str_c(c->s->bindings.p[i]), name)) {
            free(c->s->bindings.p[i]);
            vec_remove(&c->s->bindings, i);
        }
}

/**
 * Run a script of a tool in a realm.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) const char*
 * @return (void)
 */
static void boot_in(Web* w, JSContext* cx, void* ud) {
    UNUSED(w);
    quiet(cx, js_eval(cx, str_c(ud), S(""), 1, JS_EVAL_SCRIPT));
}

/**
 * Run a script for new documents in those that are there.
 * @param p (Page*) and its frames
 * @param b (const DevBoot*)
 * @return (void)
 */
void dev_boot_now(Page* p, const DevBoot* b) {
    const DevCtx* c = page_web(p) ? dev_ctx(p, b->world ? dev_world(str_c(b->world)) : NULL) : NULL;
    Web* w          = c ? dev_ctx_web(c, NULL) : NULL;
    if (w)
        DEV_PG(page_call_in(p, w, boot_in, b->source));
    for (int i = 0; i < page_nframes(p); i++)
        dev_boot_now(page_frame(p, i), b);
}

/**
 * Make contexts for a document that is shown again, also for the worlds that tools have in all.
 * @param p (Page*)
 * @return (void)
 */
void dev_runtime_back(Page* p) {
    const DevCtx* main = page_web(p) ? dev_ctx(p, NULL) : NULL;
    const int tab      = main ? main->tab : 0;
    EACH_SESSION(s)
    for (size_t i = 0; tab && s->tab == tab && i < s->boots.n; i++)
        if (s->boots.p[i].world)
            dev_ctx(p, dev_world(str_c(s->boots.p[i].world)));
}

/**
 * A document begins: tell tools of its realm, and run what they want to be run first.
 * @param p (Page*)
 * @return (void)
 */
void dev_runtime_start(Page* p) {
    waits_over();
    const DevCtx* main = page_web(p) ? dev_ctx(p, NULL) : NULL;
    if (!main)
        return;
    const int tab = main->tab;
    dev.depth++;
    EACH_SESSION(s) {
        if (s->kind != DEV_TARGET || s->tab != tab)
            continue;
        for (size_t i = 0; i < s->bindings.n; i++) {
            const DevCtx* x = dev_ctx(p, NULL);
            Bind b          = {s->bindings.p[i], x ? x->id : 0};
            if (x)
                page_call_in(p, page_web(p), bind_in, &b);
        }
        for (size_t i = 0; i < s->boots.n; i++) {
            const DevBoot* b = &s->boots.p[i];
            DevCtx* c        = dev_ctx(p, b->world ? dev_world(str_c(b->world)) : NULL);
            Web* w           = c ? dev_ctx_web(c, NULL) : NULL;
            if (w)
                page_call_in(p, w, boot_in, b->source);
        }
    }
    dev.depth--;
}

/**
 * Tell a session about all contexts of its tab.
 * @param s (DevSession*)
 * @return (void)
 */
void dev_ctx_all(DevSession* s) {
    Tab* t = dev_tab(s->tab);
    if (t && t->page)
        note_all(t->page);
    for (size_t i = 0; i < dev.ctxs.n; i++) {
        DevCtx c = dev.ctxs.p[i];
        if (c.tab == s->tab)
            dev_ctx_say(s, &c);
    }
}

/**
 * Runtime.enable.
 * @param c (DevCall*)
 * @return (void)
 */
static void enable(DevCall* c) {
    if (c->s->on & DEV_RUNTIME)
        return;
    note_all(c->t->page);
    c->s->on |= DEV_RUNTIME;
    dev_ctx_all(c->s);
    const DevCtx* main = dev_ctx(c->t->page, NULL);
    if (main)
        dev_early(c->s, c->t, main->id);
}

/**
 * Runtime.disable.
 * @param c (DevCall*)
 * @return (void)
 */
static void disable(DevCall* c) { c->s->on &= ~(u32)DEV_RUNTIME; }

/**
 * Runtime.releaseObject.
 * @param c (DevCall*)
 * @return (void)
 */
static void release_object(DevCall* c) {
    DevCtx* x;
    JSValue v;
    char z[24];
    Str id = json_text(c->p, "objectId");
    if (!dev_held(id, c->t->id, &x, &v))
        return;
    snprintf(z, sizeof z, STR_FMT, (int)MIN(id.n, sizeof z - 1), id.p);
    dev_release(0, NULL, atoi(z));
}

/**
 * Runtime.releaseObjectGroup.
 * @param c (DevCall*)
 * @return (void)
 */
static void release_group(DevCall* c) {
    char* z = str_dupz(json_text(c->p, "objectGroup"));
    for (size_t i = 0; i < dev.ctxs.n; i++)
        if (dev.ctxs.p[i].tab == c->t->id)
            dev_release(dev.ctxs.p[i].id, z, 0);
    free(z);
}

/**
 * Runtime.compileScript: only says whether the text is complete, as a console wants to know.
 * @param w (Web*)
 * @param cx (JSContext*)
 * @param ud (void*) Job
 * @return (void)
 */
static void compile_in(Web* w, JSContext* cx, void* ud) {
    const Job* j = ud;
    UNUSED(w);
    JSValue v =
        js_compile_function(cx, S(""), NULL, 0, json_text(j->c->p, "expression"), S("line"), 1);
    if (js_is_exception(v)) {
        DevShape how = {.group = S("console")};
        buf_puts(&j->c->out, S("{\"exceptionDetails\":"));
        dev_exception(cx, j->ctx.id, js_take_exception(cx), &how, &j->c->out);
        buf_putc(&j->c->out, '}');
    }
}

/**
 * Runtime.compileScript.
 * @param c (DevCall*)
 * @return (void)
 */
static void compile_script(DevCall* c) {
    DevCtx* x = ctx_of(c, "executionContextId");
    Page* p;
    Web* w = x ? dev_ctx_web(x, &p) : NULL;
    if (json_true(c->p, "persistScript"))
        dev_fail(c, "Scripts cannot be kept");
    else if (w) {
        Job j = {.c = c, .ctx = *x};
        DEV_PG(page_call_in(p, w, compile_in, &j));
    }
}

/**
 * Runtime.getHeapUsage.
 * @param c (DevCall*)
 * @return (void)
 */
static void heap_usage(DevCall* c) {
    f64 used = (f64)js_heap_used(browser_runtime(dev_side->browser(c->t)));
    dev_put(&c->out, "{'usedSize':%f,'totalSize':%f}", used, used);
}

/**
 * HeapProfiler.collectGarbage.
 * @param c (DevCall*)
 * @return (void)
 */
static void collect(DevCall* c) { js_gc(browser_runtime(dev_side->browser(c->t))); }

const DevMethod dev_runtime_methods[] = {{"HeapProfiler.collectGarbage", collect},
                                         {"Runtime.enable", enable},
                                         {"Runtime.disable", disable},
                                         {"Runtime.evaluate", evaluate},
                                         {"Runtime.callFunctionOn", call_function},
                                         {"Runtime.getProperties", get_properties},
                                         {"DOMDebugger.getEventListeners", get_listeners},
                                         {"Runtime.releaseObject", release_object},
                                         {"Runtime.releaseObjectGroup", release_group},
                                         {"Runtime.addBinding", add_binding},
                                         {"Runtime.removeBinding", remove_binding},
                                         {"Runtime.compileScript", compile_script},
                                         {"Runtime.getHeapUsage", heap_usage},
                                         {0}};
