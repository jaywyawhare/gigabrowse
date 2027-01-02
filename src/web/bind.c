#include "internal.h"

static _Thread_local VEC(WebRT*) runtimes;
static _Thread_local WebRT* last_rt;
static const JSClassDef iter_class;
extern const JSClassDef web_winprops_class;

/**
 * Free hook of the JS runtime: release the WebRT that belongs to it.
 * @param rt (JSRuntime*)
 * @return (void)
 */
static void rt_free(JSRuntime* rt) {
    for (size_t i = 0; i < runtimes.n; i++)
        if (runtimes.p[i]->rt == rt) {
            WebRT* r = runtimes.p[i];
            vec_remove(&runtimes, i);
            if (last_rt == r)
                last_rt = NULL;
            web_custom_rt_free(r);
            web_storage_rt_free(r);
            for (u32 k = 0; k < WI_COUNT; k++)
                free(r->defs[k]);
            for (size_t k = 0; k < ARRAY_LEN(r->sel); k++) {
                free((char*)r->sel[k].text.p);
                if (r->sel[k].sel)
                    selector_free(r->sel[k].sel);
            }
            free(r->cls2iface);
            map_free(&r->event_types);
            vec_free(&r->docs);
            vec_free(&r->atom_strs);
            vec_free(&r->webs);
            vec_free(&r->signal_slots);
            vec_free(&r->observers);
            vec_free(&r->ranges);
            vec_free(&r->iters);
            vec_free(&r->pending);
            vec_free(&r->channels);
            vec_free(&r->ce_stack);
            vec_free(&r->ce_running);
            vec_free(&r->ce_active);
            free(r);
            return;
        }
}

/**
 * Return the binding state of a runtime, creating it on first use.
 * @param rt (JSRuntime*)
 * @return (WebRT*)
 */
WebRT* web_rt(JSRuntime* rt) {
    if (last_rt && last_rt->rt == rt)
        return last_rt;
    for (size_t i = 0; i < runtimes.n; i++)
        if (runtimes.p[i]->rt == rt)
            return last_rt = runtimes.p[i];
    WebRT* r = xcalloc(1, sizeof *r);
    r->rt    = rt;
    js_set_free_hook(rt, rt_free);
    r->iter_class     = js_new_class(rt, &iter_class);
    r->winprops_class = js_new_class(rt, &web_winprops_class);
    r->xwin_class     = js_new_class(rt, &web_xwin_class);
    r->ncls           = r->xwin_class + 1;
    r->cls2iface      = xmalloc(r->ncls * sizeof(u16));
    for (u32 i = 0; i < r->ncls; i++)
        r->cls2iface[i] = WI_NONE;
    vec_push(&runtimes, r);
    return last_rt = r;
}

/**
 * Make rt the runtime that web_unwrap and the hooks without a context mean, and return the one it
 * was before: browsers on one thread each have their own.
 * @param rt (JSRuntime*) nothing changes for NULL, a freed one, and one that has no page yet
 * @return (JSRuntime*) or NULL
 */
JSRuntime* web_rt_use(JSRuntime* rt) {
    JSRuntime* was = last_rt ? last_rt->rt : NULL;
    if (was != rt)
        for (size_t i = 0; i < runtimes.n; i++)
            if (runtimes.p[i]->rt == rt)
                last_rt = runtimes.p[i];
    if (last_rt)
        js_act_use(last_rt->rt);
    return was;
}

/**
 * Return the binding state used last on this thread, or NULL.
 * @return (WebRT*)
 */
WebRT* web_rt_any(void) { return last_rt; }

/**
 * Return the interface a wrapper object was made for, WI_NONE for other values.
 * @param v (JSValue)
 * @return (WebIfaceId)
 */
WebIfaceId web_iface_of(JSValue v) {
    u32 c = 0;
    if (!js_opaque_any(v, &c))
        return WI_NONE;
    return last_rt && c < last_rt->ncls ? last_rt->cls2iface[c] : WI_NONE;
}

/**
 * Return the native object behind v when it implements id, else NULL.
 * @param v (JSValue)
 * @param id (WebIfaceId)
 * @return (void*)
 */
void* web_unwrap(JSValue v, WebIfaceId id) {
    u32 c   = 0;
    void* p = js_opaque_any(v, &c);
    if (!p || !last_rt || c >= last_rt->ncls)
        return NULL;
    u16 i = last_rt->cls2iface[c];
    return i != WI_NONE && web_is_a(i, id) ? p : NULL;
}

/**
 * Mark the cached [SameObject] values.
 * @param t (JSTracer*)
 * @param s (WebSames*)
 * @return (void)
 */
void web_same_trace(JSTracer* t, WebSames* s) {
    for (size_t i = 0; i < s->n; i++)
        js_trace(t, s->p[i].v);
}

/**
 * Find or add the slot for key; the pointer is valid until the next slot is added.
 * @param s (WebSames*)
 * @param key (const void*)
 * @return (JSValue*)
 */
static JSValue* same_slot(WebSames* s, const void* key) {
    for (size_t i = 0; i < s->n; i++)
        if (s->p[i].key == key)
            return &s->p[i].v;
    vec_push(s, (WebSame){key, 0});
    return &vec_last(s).v;
}

/**
 * Return the [SameObject] cache slot of a wrapper for key; 0 inside when still empty.
 * @param w (Web*)
 * @param self (void*)
 * @param id (WebIfaceId)
 * @param key (const void*)
 * @return (JSValue*)
 */
JSValue* web_same(Web* w, void* self, WebIfaceId id, const void* key) {
    if (!web_is_a(id, WI_Node))
        return same_slot(&((WebObj*)self)->same, key);
    Node* n = self;
    if (n->type == NODE_ATTR)
        return same_slot(&((AttrNode*)n)->same, key);
    Web* world = web_of_node(n);
    if (w && UNLIKELY(w->home))
        world = w;
    if (world && UNLIKELY(world->home))
        return same_slot(web_world_sames(world, n), key);
    return same_slot(&nodex(n)->same, key);
}

/**
 * Return the slot of a node for something that is the same in all worlds, 0 inside at first.
 * @param w (Web*)
 * @param node (void*)
 * @param key (const void*)
 * @return (JSValue*)
 */
JSValue* web_state(Web* w, void* node, const void* key) {
    return same_slot(&nodex(node)->same, key);
}

/**
 * Mark what every WebObj holds: its realm, cached values, listeners and class specifics.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void obj_trace(JSTracer* t, void* p) {
    WebObj* o         = p;
    const WebIface* i = &web_ifaces[o->iface];
    web_same_trace(t, &o->same);
    if (o->w)
        js_trace(t, js_global(o->w->cx));
    if (i->flags & WIF_TARGET)
        web_listeners_trace(t, &((WebTarget*)o)->ls);
    if (i->ops && i->ops->trace)
        i->ops->trace(t, p);
}

/**
 * Run the class finalizer and free a collected WebObj.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void obj_finalize(JSRuntime* rt, void* p) {
    WebObj* o         = p;
    const WebIface* i = &web_ifaces[o->iface];
    if (i->ops && i->ops->finalize)
        i->ops->finalize(rt, p);
    if (i->flags & WIF_TARGET)
        web_listeners_free(&((WebTarget*)o)->ls);
    vec_free(&o->same);
    js_forget_native(rt, o);
    free(o);
}

void web_node_trace(JSTracer* t, void* p);
void web_node_finalize(JSRuntime* rt, JSValue self, void* p);
void web_window_trace(JSTracer* t, void* p);
void web_window_finalize(JSRuntime* rt, void* p);
static int hook_get(JSContext* cx, JSValue obj, void* self, JSValue key, JSValue* out, int* attrs);
static int hook_set(JSContext* cx, JSValue obj, void* self, JSValue key, JSValue v);
static int hook_del(JSContext* cx, JSValue obj, void* self, JSValue key);
static bool hook_keys(JSContext* cx, JSValue obj, void* self, JSValue out);
static int hook_define(JSContext* cx, JSValue obj, void* self, JSValue key, const JSValue* v);
int web_window_get(JSContext* cx, JSValue obj, void* self, JSValue key, JSValue* out, int* attrs);
static int web_window_del(JSContext* cx, JSValue obj, void* self, JSValue key);
bool web_window_keys(JSContext* cx, JSValue obj, void* self, JSValue out);

/**
 * Tell whether id is a global object interface, whose opaque is the Web itself.
 * @param id (WebIfaceId)
 * @return (bool)
 */
static inline bool is_global(WebIfaceId id) { return web_ifaces[id].flags & WIF_GLOBAL; }

/**
 * Return the JS class id of an interface, registering the class on first use.
 * @param rt (WebRT*)
 * @param id (WebIfaceId)
 * @return (u32)
 */
u32 web_class(WebRT* rt, WebIfaceId id) {
    if (rt->class_ids[id])
        return rt->class_ids[id];
    const WebIface* i = &web_ifaces[id];
    JSClassDef* d = rt->defs[id] = xcalloc(1, sizeof *d);
    d->name                      = i->name;
    if (is_global(id)) {
        d->trace             = web_window_trace;
        d->finalize          = web_window_finalize;
        d->get_own           = web_window_get;
        d->keys              = web_window_keys;
        d->del               = web_window_del;
        d->named_after_own   = true;
        d->immutable_proto   = true;
        d->always_extensible = id == WI_Window;
    } else {
        d->is_error = web_is_a(id, WI_DOMException);
        bool node   = web_is_a(id, WI_Node);
        d->trace    = node ? web_node_trace : obj_trace;
        if (node)
            d->finalize_self = web_node_finalize;
        else
            d->finalize = obj_finalize;
        if (i->ops && i->ops->legacy) {
            d->get_own         = hook_get;
            d->set             = hook_set;
            d->del             = hook_del;
            d->keys            = hook_keys;
            d->define          = hook_define;
            d->index_is_name   = !i->ops->legacy->item;
            d->named_after_own = !(i->flags & WIF_OVERRIDE);
        }
        if (i->ops) {
            d->call            = i->ops->call;
            d->is_undetectable = i->ops->undetectable;
        }
    }
    u32 c = js_new_class(rt->rt, d);
    if (c >= rt->ncls) {
        rt->cls2iface = xreallocarray(rt->cls2iface, c + 1, sizeof(u16));
        while (rt->ncls <= c)
            rt->cls2iface[rt->ncls++] = WI_NONE;
    }
    rt->cls2iface[c]         = id;
    return rt->class_ids[id] = c;
}

/**
 * The brand-checked opaque of w->this_val, or NULL; sets the realm of `this` when that is alive.
 * @param w (WCall*)
 * @param id (WebIfaceId)
 * @return (void*)
 */
static inline void* take_this(WCall* w, WebIfaceId id) {
    u32 c           = 0;
    const WebRT* rt = w->w->rt;
    void* p         = js_opaque_any(w->this_val, &c);
    if (UNLIKELY(!p || c >= rt->ncls))
        return NULL;
    WebIfaceId i = rt->cls2iface[c];
    if (UNLIKELY(i == WI_NONE || !web_is_a(i, id)))
        return NULL;
    Web* own = web_is_a(i, WI_Node) ? web_of_node(p) : is_global(i) ? p : ((WebObj*)p)->w;
    if (own && !own->dead)
        w->w = own;
    return p;
}

/**
 * Return the realm of the script that called, or the function's own when that one is gone.
 * @param w (WCall*)
 * @return (Web*)
 */
Web* web_caller(WCall* w) {
    Web* c = web_of(js_caller_realm(w->cx));
    return c && !c->dead ? c : web_of(w->cx);
}

/**
 * Set up the call context and check `this`; false with a pending TypeError on failure.
 * @param w (WCall*)
 * @param c (JSCall*)
 * @param m (const WebMember*)
 * @param id (WebIfaceId)
 * @return (bool)
 */
static bool enter(WCall* w, JSCall* c, const WebMember* m, WebIfaceId id) {
    memset(w, 0, offsetof(WCall, small));
    w->nsmall = 0;
    w->in     = NULL;
    w->cx     = c->cx;
    w->w      = web_of(c->cx);
    if (w->w)
        w->was = web_world_set(w->w->rt, w->w);
    w->m          = m;
    w->iface      = &web_ifaces[id];
    w->new_target = c->new_target;
    w->this_val   = c->this_val;
    if (UNLIKELY(!w->w || (w->w->dead &&
                           !(m && !(m->flags & WMF_STATIC) && take_this(w, id) && !w->w->dead)))) {
        if (w->w)
            w->w->rt->world = w->was;
        js_throw_error(c->cx, JS_TYPE_ERROR, "Illegal invocation");
        return false;
    }
    if (m && !(m->flags & WMF_STATIC)) {
        if (js_is_nullish(w->this_val))
            w->this_val = js_global(c->cx);
        w->self = take_this(w, id);
        if (UNLIKELY(!w->self)) {
            JSValue now = web_xwin_current(w->w, w->this_val);
            if (now) {
                w->this_val = now;
                w->self     = take_this(w, id);
            }
            if (!w->self) {
                w->w->rt->world = w->was;
                js_throw_error(c->cx, JS_TYPE_ERROR, "Illegal invocation");
                return false;
            }
        }
    }
    w->w->rt->depth++;
    return true;
}

/**
 * End a successful enter: free the call's arena and pass r through.
 * @param w (WCall*)
 * @param r (JSValue)
 * @return (JSValue)
 */
static inline JSValue leave(WCall* w, JSValue r) {
    if (w->ar.head)
        arena_free(&w->ar);
    w->w->rt->depth--;
    w->w->rt->world = w->was;
    return r;
}

/**
 * Turn the result of a promise-returning member into a promise, exceptions into rejections.
 * @param w (WCall*)
 * @param r (JSValue)
 * @return (JSValue)
 */
static JSValue settle(WCall* w, JSValue r) {
    if (js_is_exception(r) && w->m->flags & WMF_PROMISE && js_has_exception(w->cx)) {
        JSValue e = js_take_exception(w->cx);
        JSValue p = js_promise_new(w->cx);
        js_reject(w->cx, p, e);
        return p;
    }
    return js_is_exception(r) || !(w->m->flags & WMF_PROMISE) || js_is_promise(r)
               ? r
               : js_promise_resolve(w->cx, r);
}

/**
 * `this` was not right. kind: 0 call 1 get 2 set
 * @param w (WCall*)
 * @param c (JSCall*)
 * @param kind (int)
 * @return (JSValue)
 */
static JSValue failed_enter(WCall* w, JSCall* c, int kind) {
    const WebMember* m                  = w->m;
    static const char* const harmless[] = {"addEventListener",     "removeEventListener",
                                           "clearTimeout",         "clearInterval",
                                           "cancelAnimationFrame", "cancelIdleCallback"};
    if (!kind && (w->w->dead || web_window_gone(w->w, w->this_val)))
        for (size_t i = 0; i < ARRAY_LEN(harmless); i++)
            if (!strcmp(m->name, harmless[i])) {
                if (js_has_exception(c->cx))
                    js_take_exception(c->cx);
                return JS_UNDEFINED;
            }
    JSValue r = m->flags & WMF_STATIC
                    ? 0
                    : web_xwin_member(w->w, w->this_val, m->name, kind, c->argc, c->argv);
    if (!r && kind && m->flags & WMF_LENIENT_THIS && js_has_exception(c->cx)) {
        js_take_exception(c->cx);
        return JS_UNDEFINED;
    }
    return m->flags & WMF_PROMISE ? settle(w, r ? r : JS_EXCEPTION) : r ? r : JS_EXCEPTION;
}

/**
 * Native entry point of all operations: check `this`, convert arguments, call the member.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue call_op(JSCall* c) {
    const WebMember* m = c->data;
    WCall w;
    if (!enter(&w, c, m, (WebIfaceId)c->magic))
        return failed_enter(&w, c, 0);
    bool ce = m->flags & WMF_CE;
    if (ce)
        web_ce_push(w.w->rt);
    JSValue r = web_invoke(&w, m->sigs, m->nsigs, m->fn, c->argc, c->argv);
    if (ce)
        web_ce_pop(w.w->rt);
    leave(&w, r);
    return m->flags & WMF_PROMISE ? settle(&w, r) : r;
}

/**
 * Read an attribute: handler, event slot, [SameObject] cache or getter function.
 * @param w (WCall*)
 * @param id (WebIfaceId)
 * @return (JSValue)
 */
static JSValue get_attr(WCall* w, WebIfaceId id) {
    const WebMember* m = w->m;
    switch (m->kind) {
    case WM_HANDLER:
        return web_handler_get(w->w, w->self, id, m);
    case WM_EVSLOT: {
        WebEvent* e = w->self;
        u32 s       = w->iface->slot_base + m->slot;
        return s < e->nslots ? e->slots[s] : JS_UNDEFINED;
    }
    default:
        break;
    }
    if (!(m->flags & WMF_SAME) || m->flags & WMF_STATIC)
        return m->fn(w);
    WebIfaceId real = web_iface_of(w->this_val);
    JSValue v       = *web_same(w->w, w->self, real, m);
    if (v)
        return v;
    v = m->fn(w);
    if (js_is_cell(v))
        *web_same(w->w, w->self, real, m) = v;
    return v;
}

/**
 * Native entry point of all attribute getters.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue call_get(JSCall* c) {
    const WebMember* m = c->data;
    WCall w;
    if (!enter(&w, c, m, (WebIfaceId)c->magic))
        return failed_enter(&w, c, 1);
    JSValue r = get_attr(&w, (WebIfaceId)c->magic);
    leave(&w, r);
    return m->flags & WMF_PROMISE ? settle(&w, r) : r;
}

/**
 * Native entry point of all attribute setters: converts the value and applies PutForwards etc.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue call_set(JSCall* c) {
    const WebMember* m = c->data;
    WCall w;
    if (!enter(&w, c, m, (WebIfaceId)c->magic))
        return failed_enter(&w, c, 2);
    w.argc    = 1;
    JSValue v = c->argc ? c->argv[0] : JS_UNDEFINED, r = JS_UNDEFINED;
    if (m->flags & WMF_REPLACEABLE && !m->set)
        return leave(&w, js_define(c->cx, w.this_val, str_c(m->name), v, JS_WEC) ? JS_UNDEFINED
                                                                                 : JS_EXCEPTION);
    if (m->flags & WMF_LENIENT_SET)
        return leave(&w, JS_UNDEFINED);
    bool ce = m->flags & WMF_CE;
    if (ce)
        web_ce_push(w.w->rt);
    if (m->forward) {
        JSValue o = js_get(c->cx, w.this_val, str_c(m->name));
        if (js_is_exception(o))
            r = o;
        else if (!js_is_object(o))
            r = js_throw_error(c->cx, JS_TYPE_ERROR, "The '%s' attribute is not an object",
                               m->name);
        else if (!js_put(c->cx, o, str_c(m->forward), v))
            r = JS_EXCEPTION;
    } else if (m->kind == WM_HANDLER)
        web_handler_set(w.w, w.self, (WebIfaceId)c->magic, m, js_is_object(v) ? v : JS_NULL);
    else {
        WVal a;
        const WebType* t = m->type;
        bool ok          = web_convert(&w, v, t, &a, NULL);
        if (!ok && t->kind == WT_ENUM && !js_is_object(v) && !js_is_symbol(v)) {
            js_take_exception(c->cx);
            r = JS_UNDEFINED;
        } else if (!ok)
            r = JS_EXCEPTION;
        else {
            w.a = &a;
            r   = m->set(&w);
        }
    }
    if (ce)
        web_ce_pop(w.w->rt);
    return leave(&w, js_is_exception(r) ? r : JS_UNDEFINED);
}

/**
 * Native entry point of interface constructors; TypeError without `new`.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue call_ctor(JSCall* c) {
    WebIfaceId id     = (WebIfaceId)c->magic;
    const WebIface* i = &web_ifaces[id];
    WCall w;
    if (!enter(&w, c, NULL, id))
        return JS_EXCEPTION;
    if (!i->ctor)
        return leave(&w, js_throw_error(c->cx, JS_TYPE_ERROR, "Illegal constructor"));
    if (js_is_undefined(c->new_target))
        return leave(&w, web_type_error(&w, "Please use the 'new' operator, this DOM object "
                                            "constructor cannot be called as a function."));
    JSValue r = web_invoke(&w, i->ctor_sigs, i->ctor_nsigs, i->ctor, c->argc, c->argv);
    return leave(&w, r);
}

/**
 * Native entry point of legacy factory functions such as Image and Option.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue call_factory(JSCall* c) {
    const WebFactory* f = &web_factories[c->magic >> 16];
    WCall w;
    if (!enter(&w, c, NULL, (WebIfaceId)(c->magic & 0xFFFF)))
        return JS_EXCEPTION;
    if (js_is_undefined(c->new_target))
        return leave(&w, web_type_error(&w, "Please use the 'new' operator, this DOM object "
                                            "constructor cannot be called as a function."));
    JSValue r = web_invoke(&w, f->sig, 1, f->fn, c->argc, c->argv);
    return leave(&w, r);
}

/**
 * Return the prototype for the object under construction, honoring new.target; may throw.
 * @param w (WCall*)
 * @return (JSValue)
 */
JSValue web_ctor_proto(WCall* w) {
    WebIfaceId id = (WebIfaceId)(w->iface - web_ifaces);
    if (js_is_undefined(w->new_target) || w->new_target == w->w->ctors[id])
        return web_proto(w->w, id);
    JSValue p = js_get(w->cx, w->new_target, S("prototype"));
    if (js_is_exception(p) || js_is_object(p))
        return p;
    JSContext* realm = js_function_realm(w->cx, w->new_target);
    Web* rw          = realm ? web_of(realm) : NULL;
    return web_proto(rw && !rw->dead ? rw : w->w, id);
}

/**
 * Create a JS function for a member, named prefix + name, with data as its closure pointer.
 * @param w (Web*)
 * @param prefix (const char*)
 * @param name (const char*)
 * @param fn (JSNative)
 * @param len (int)
 * @param id (WebIfaceId)
 * @param data (const void*)
 * @return (JSValue)
 */
static JSValue native(Web* w, const char* prefix, const char* name, JSNative fn, int len,
                      WebIfaceId id, const void* data) {
    char full[96];
    snprintf(full, sizeof full, "%s%s", prefix, name);
    return js_function(w->cx, str_c(full), fn, len, id, (void*)(uintptr_t)data);
}

/**
 * Create the setter function of an attribute, or undefined when it is read-only.
 * @param w (Web*)
 * @param m (const WebMember*)
 * @param id (WebIfaceId)
 * @return (JSValue)
 */
static JSValue setter_of(Web* w, const WebMember* m, WebIfaceId id) {
    bool has = m->set || m->forward || m->kind == WM_HANDLER ||
               m->flags & (WMF_REPLACEABLE | WMF_LENIENT_SET);
    return has ? native(w, "set ", m->name, call_set, 1, id, m) : JS_UNDEFINED;
}

/**
 * Define an operation or attribute as a property of o.
 * @param w (Web*)
 * @param o (JSValue)
 * @param m (const WebMember*)
 * @param id (WebIfaceId)
 * @return (void)
 */
static void define_member(Web* w, JSValue o, const WebMember* m, WebIfaceId id) {
    JSContext* cx = w->cx;
    int fixed     = m->flags & WMF_UNFORGEABLE ? 0 : JS_CONFIGURABLE;
    if (m->kind == WM_OP)
        js_define(cx, o, str_c(m->name), native(w, "", m->name, call_op, m->length, id, m),
                  JS_ENUMERABLE | (fixed ? JS_WC : 0));
    else
        js_define_accessor(cx, o, str_c(m->name), native(w, "get ", m->name, call_get, 0, id, m),
                           setter_of(w, m, id), JS_ENUMERABLE | fixed);
}

static bool is_sealed;

/**
 * This process has documents and no network: leave service workers, calls and the recording of
 * media out of all realms that are made from now on.
 * @return (void)
 */
void web_sealed(void) { is_sealed = true; }

/**
 * Tell whether web_sealed was called.
 * @return (bool)
 */
bool web_is_sealed(void) { return is_sealed; }

/**
 * Tell whether a member exists in this kind of realm (window or worker, secure or not).
 * @param w (Web*)
 * @param m (const WebMember*)
 * @return (bool)
 */
static bool exposed(Web* w, const WebMember* m) {
    u32 other = web_worker_service(w->worker) ? WMF_NOT_SERVICE
                : w->worker                   ? WMF_NOT_WORKER
                                              : WMF_NOT_WINDOW;
    if (!wg_on() && !strcmp(m->name, "gpu"))
        return false;
    return !(m->flags & other) && !(m->flags & WMF_ISOLATED) &&
           (w->secure || !(m->flags & WMF_SECURE));
}

/**
 * [LegacyUnforgeable] members live on every instance; their functions are shared per realm.
 * @param id (WebIfaceId)
 * @return (bool)
 */
static bool has_unforgeable(WebIfaceId id) {
    static _Thread_local u8 known[WI_COUNT];
    if (!known[id]) {
        known[id] = 1;
        for (u32 k = id; k != WI_NONE; k = web_ifaces[k].parent)
            for (int i = 0; i < web_ifaces[k].nmembers; i++)
                if (web_ifaces[k].members[i].flags & WMF_UNFORGEABLE)
                    known[id] = 2;
    }
    return known[id] == 2;
}

/**
 * Define all [LegacyUnforgeable] members, inherited ones too, as own properties of o.
 * @param w (Web*)
 * @param o (JSValue)
 * @param id (WebIfaceId)
 * @return (void)
 */
static void define_unforgeable(Web* w, JSValue o, WebIfaceId id) {
    for (u32 k = id; k != WI_NONE; k = web_ifaces[k].parent)
        for (int i = 0; i < web_ifaces[k].nmembers; i++) {
            const WebMember* m = &web_ifaces[k].members[i];
            if (!(m->flags & WMF_UNFORGEABLE))
                continue;
            if (m->kind == WM_OP) {
                JSValue f = *same_slot(&w->fns, m);
                if (!f) {
                    f = native(w, "", m->name, call_op, m->length, (WebIfaceId)k, m);
                    *same_slot(&w->fns, m) = f;
                }
                js_define(w->cx, o, str_c(m->name), f, JS_ENUMERABLE);
                continue;
            }
            JSValue g = *same_slot(&w->fns, m), s = *same_slot(&w->fns, &m->set);
            if (!g) {
                g                      = native(w, "get ", m->name, call_get, 0, (WebIfaceId)k, m);
                *same_slot(&w->fns, m) = g;
                s                      = setter_of(w, m, (WebIfaceId)k);
                *same_slot(&w->fns, &m->set) = s;
            }
            js_define_accessor(w->cx, o, str_c(m->name), g, s ? s : JS_UNDEFINED, JS_ENUMERABLE);
        }
    if (id == WI_Location) {
        js_define(
            w->cx, o, S("valueOf"),
            js_get(w->cx,
                   js_get(w->cx, js_get(w->cx, js_global(w->cx), S("Object")), S("prototype")),
                   S("valueOf")),
            0);
        js_define_v(w->cx, o, js_well_known(w->cx, S("toPrimitive")), JS_UNDEFINED, 0);
    }
}

/**
 * Return the per-realm slot for key, where shared functions and prototypes are cached.
 * @param w (Web*)
 * @param key (const void*)
 * @return (JSValue*)
 */
JSValue* web_fn_slot(Web* w, const void* key) { return same_slot(&w->fns, key); }

typedef struct Iter {
    JSValue target;
    void* self;
    const WebClassOps* ops;
    Web* w;
    u32 i;
    u8 kind;
    WebIfaceId id;
} Iter;

/**
 * Mark the iterated object and its realm.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void iter_trace(JSTracer* t, void* p) {
    js_trace(t, ((Iter*)p)->target);
    js_trace(t, js_global(((Iter*)p)->w->cx));
}

/**
 * Free the state of a collected iterator.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void iter_free(JSRuntime* rt, void* p) { free(p); }

static const JSClassDef iter_class = {
    .name = "Iterator", .trace = iter_trace, .finalize = iter_free};

/**
 * Create a { value, done } iterator result object.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param done (bool)
 * @return (JSValue)
 */
static JSValue iter_result(JSContext* cx, JSValue v, bool done) {
    JSValue o = js_object(cx);
    js_set(cx, o, S("value"), v);
    js_set(cx, o, S("done"), js_bool(done));
    return o;
}

/**
 * Implement next() of pair iterators; the iterator lets go of its target at the end.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue pair_next(JSCall* c) {
    Web* w   = web_of(c->cx);
    Iter* it = w ? js_opaque(c->this_val, w->rt->iter_class) : NULL;
    if (!it || it->id != c->magic)
        return js_throw_error(c->cx, JS_TYPE_ERROR, "Illegal invocation");
    JSValue k, v;
    if (!it->target || !it->ops->pair(it->w, it->self, it->i, &k, &v)) {
        it->target = 0;
        return iter_result(c->cx, JS_UNDEFINED, true);
    }
    it->i++;
    if (it->kind == 0) {
        JSValue kv[2] = {k, v};
        return iter_result(c->cx, js_array(c->cx, kv, 2), false);
    }
    return iter_result(c->cx, it->kind == 1 ? k : v, false);
}

/**
 * Implement entries, keys, values and forEach of pair iterables; magic is iface << 2 | kind.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue pair_iter(JSCall* c) {
    Web* w        = web_of(c->cx);
    WebIfaceId id = (WebIfaceId)(c->magic >> 2);
    void* self    = web_unwrap(c->this_val, id);
    if (!w || w->dead || !self)
        return js_throw_error(c->cx, JS_TYPE_ERROR, "Illegal invocation");
    const WebClassOps* ops = web_ifaces[id].ops;
    int kind               = c->magic & 3;
    if (kind == 3) {
        JSValue f = js_argn(c, 0);
        if (!c->argc)
            return js_throw_error(
                c->cx, JS_TYPE_ERROR,
                "Failed to execute 'forEach' on '%s': 1 argument required, but only 0 present.",
                web_ifaces[id].name);
        if (!js_is_function(f))
            return js_throw_error(
                c->cx, JS_TYPE_ERROR,
                "Failed to execute 'forEach' on '%s': parameter 1 is not of type 'Function'.",
                web_ifaces[id].name);
        JSValue k, v;
        for (u32 i = 0; ops->pair(w, self, i, &k, &v); i++) {
            JSValue args[3] = {v, k, c->this_val};
            if (js_is_exception(js_call(c->cx, f, js_argn(c, 1), 3, args)))
                return JS_EXCEPTION;
        }
        return JS_UNDEFINED;
    }
    JSValue proto = *same_slot(&w->fns, &web_ifaces[id]);
    if (!proto) {
        proto = js_object_proto(c->cx, w->iter_proto);
        char tag[80];
        snprintf(tag, sizeof tag, "%s Iterator", web_ifaces[id].name);
        js_define(c->cx, proto, S("next"), js_function(c->cx, S("next"), pair_next, 0, id, NULL),
                  JS_WEC);
        js_define_v(c->cx, proto, js_well_known(c->cx, S("toStringTag")),
                    js_string(c->cx, str_c(tag)), JS_CONFIGURABLE);
        *same_slot(&w->fns, &web_ifaces[id]) = proto;
    }
    Iter* it = xcalloc(1, sizeof *it);
    *it      = (Iter){c->this_val, self, ops, w, 0, (u8)kind, id};
    return js_object_class(c->cx, w->rt->iter_class, it, proto);
}

enum {
    SL_SIZE,
    SL_HAS,
    SL_GET,
    SL_ENTRIES,
    SL_KEYS,
    SL_VALUES,
    SL_FOREACH,
    SL_ADD,
    SL_SET,
    SL_DELETE,
    SL_CLEAR
};

static const char* const sl_names[] = {"size",    "has", "get", "entries", "keys", "values",
                                       "forEach", "add", "set", "delete",  "clear"};

typedef struct FwdCtx {
    JSValue fn, that, self;
} FwdCtx;

/**
 * Call the forEach callback with the wrapper in place of the backing collection.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue setlike_each(JSCall* c) {
    JSValue a[3] = {js_argn(c, 0), js_argn(c, 1), js_closure_get(c->callee, 2)};
    return js_call(c->cx, js_closure_get(c->callee, 0), js_closure_get(c->callee, 1), 3, a);
}

/**
 * Forward a setlike or maplike member to the backing collection; magic is iface << 4 | SL_*.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue setlike_call(JSCall* c) {
    const WebMember* m = c->data;
    WebIfaceId id      = (WebIfaceId)(c->magic >> 4);
    int k              = c->magic & 15;
    WCall w;
    if (!enter(&w, c, m, id))
        return JS_EXCEPTION;
    WebMember named = *m;
    named.name      = sl_names[k];
    w.m             = &named;
    JSContext* cx   = c->cx;
    JSValue b       = *w.iface->ops->backing(w.self);
    if (k == SL_SIZE)
        return leave(&w, js_get(cx, b, S("size")));
    int need = k == SL_SET                                                          ? 2
               : k == SL_ENTRIES || k == SL_KEYS || k == SL_VALUES || k == SL_CLEAR ? 0
                                                                                    : 1;
    if (c->argc < need)
        return leave(&w, web_type_error(&w, "%d argument%s required, but only %d present.", need,
                                        need == 1 ? "" : "s", c->argc));
    JSValue a[2] = {js_argn(c, 0), js_argn(c, 1)}, r = JS_EXCEPTION;
    if (k == SL_FOREACH) {
        if (!js_is_function(a[0]))
            return leave(&w, web_type_error(&w, "parameter 1 is not of type 'Function'."));
        JSValue caps[3] = {a[0], a[1], w.this_val};
        a[0]            = js_closure(cx, S(""), setlike_each, 3, 0, caps, 3);
        a[1]            = JS_UNDEFINED;
    } else
        for (int i = 0; i < need; i++) {
            WVal v;
            char what[32];
            snprintf(what, sizeof what, "parameter %d", i + 1);
            if (!web_convert(&w, a[i], &m->type[i], &v, what))
                goto out;
            a[i] = v.kind == WT_IFACE || v.kind == WT_ANY || v.kind == WT_OBJECT
                       ? v.v
                       : web_js(w.w, &v, &m->type[i]);
        }
    r = js_call(cx, js_get(cx, b, str_c(sl_names[k])), b, need, a);
    if (k >= SL_ADD && !js_is_exception(r)) {
        if (w.iface->ops->backing_changed)
            w.iface->ops->backing_changed(w.w, w.self);
        if (k == SL_ADD || k == SL_SET)
            r = w.this_val;
    }
out:
    return leave(&w, r);
}

/**
 * Define the setlike or maplike members on o, except those the interface declares itself.
 * @param w (Web*)
 * @param o (JSValue)
 * @param m (const WebMember*)
 * @param id (WebIfaceId)
 * @return (void)
 */
static void define_setlike(Web* w, JSValue o, const WebMember* m, WebIfaceId id) {
    JSContext* cx = w->cx;
    bool map      = m->kind == WM_MAPLIKE;
    int first     = map ? SL_ENTRIES : SL_VALUES;
    for (int k = 0; k <= SL_CLEAR; k++) {
        if ((k == SL_GET || k == SL_SET) && !map)
            continue;
        if (k == SL_ADD && map)
            continue;
        if (k >= SL_ADD && m->flags & WMF_READONLY)
            continue;
        if (js_has_own(cx, o, str_c(sl_names[k])) > 0)
            continue;
        int len   = k == SL_SET ? 2
                                : k == SL_HAS || k == SL_GET || k == SL_ADD || k == SL_DELETE ||
                                    k == SL_FOREACH;
        JSValue f = js_function(cx,
                                str_c(k == SL_SIZE           ? "get size"
                                      : !map && k == SL_KEYS ? "values"
                                                             : sl_names[k]),
                                setlike_call, len, id << 4 | k, (void*)(uintptr_t)m);
        if (k == SL_SIZE)
            js_define_accessor(cx, o, S("size"), f, JS_UNDEFINED, JS_ENUMERABLE | JS_CONFIGURABLE);
        else
            js_define(cx, o, str_c(sl_names[k]), f, JS_WEC);
        if (k == first)
            js_define_v(cx, o, js_well_known(cx, S("iterator")), f, JS_WC);
    }
}

/**
 * Define the iteration members of an iterable, async iterable, setlike or maplike declaration.
 * @param w (Web*)
 * @param o (JSValue)
 * @param m (const WebMember*)
 * @param id (WebIfaceId)
 * @return (void)
 */
static void define_iterable(Web* w, JSValue o, const WebMember* m, WebIfaceId id) {
    static const char* const names[] = {"entries", "keys", "values", "forEach"};
    JSContext* cx                    = w->cx;
    JSValue it                       = js_well_known(cx, S("iterator"));
    if (m->kind == WM_VALUES) {
        for (int k = 0; k < 4; k++)
            js_define(cx, o, str_c(names[k]), w->array_fns[k], JS_WEC);
        js_define_v(cx, o, it, w->array_fns[2], JS_WC);
    } else if (m->kind == WM_PAIRS) {
        for (int k = 0; k < 4; k++) {
            JSValue f = js_function(cx, str_c(names[k]), pair_iter, k == 3, id << 2 | k, NULL);
            js_define(cx, o, str_c(names[k]), f, JS_WEC);
            if (!k)
                js_define_v(cx, o, it, f, JS_WC);
        }
    } else if (m->kind == WM_ASYNCITER) {
        JSValue f = native(w, "", "values", call_op, 0, id, m);
        js_define(cx, o, S("values"), f, JS_WEC);
        js_define_v(cx, o, js_well_known(cx, S("asyncIterator")), f, JS_WC);
    } else
        define_setlike(w, o, m, id);
}

/**
 * Define all exposed members of an interface on its prototype, constructor or global object.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @param proto (JSValue)
 * @param ctor (JSValue)
 * @return (void)
 */
static void define_members(Web* w, WebIfaceId id, JSValue proto, JSValue ctor) {
    const WebIface* i   = &web_ifaces[id];
    JSContext* cx       = w->cx;
    JSValue unscopables = 0, inst = i->flags & WIF_GLOBAL ? js_global(cx) : proto;
    for (int k = 0; k < i->nmembers; k++) {
        const WebMember* m = &i->members[k];
        if (!exposed(w, m))
            continue;
        switch (m->kind) {
        case WM_CONST:
            js_define(cx, ctor, str_c(m->name), js_number(m->num), JS_ENUMERABLE);
            if (js_is_object(proto))
                js_define(cx, proto, str_c(m->name), js_number(m->num), JS_ENUMERABLE);
            break;
        case WM_OP:
        case WM_ATTR:
        case WM_HANDLER:
        case WM_EVSLOT:
            if (m->flags & WMF_STATIC)
                define_member(w, ctor, m, id);
            else if (!(m->flags & WMF_UNFORGEABLE))
                define_member(w, inst, m, id);
            if (m->flags & WMF_UNSCOPABLE) {
                if (!unscopables)
                    unscopables = js_object_proto(cx, JS_NULL);
                js_set(cx, unscopables, str_c(m->name), JS_TRUE);
            }
            break;
        default:
            break;
        }
    }
    for (int k = 0; k < i->nmembers; k++)
        if (i->members[k].kind >= WM_VALUES)
            define_iterable(w, proto, &i->members[k], id);
    if (!js_is_object(proto))
        return;
    if (unscopables)
        js_define_v(cx, proto, js_well_known(cx, S("unscopables")), unscopables, JS_CONFIGURABLE);
    if (i->ops && i->ops->legacy && i->ops->legacy->item &&
        !(i->parent != WI_NONE && web_ifaces[i->parent].ops && web_ifaces[i->parent].ops->legacy)) {
        JSValue it = js_well_known(cx, S("iterator"));
        if (js_is_undefined(js_get_v(cx, proto, it)))
            js_define_v(cx, proto, it, w->array_fns[2], JS_WC);
    }
    js_define_v(cx, proto, js_well_known(cx, S("toStringTag")), js_string(cx, str_c(i->name)),
                JS_CONFIGURABLE);
}

void web_style_protos(Web* w, WebIfaceId id, JSValue proto);

/**
 * Create the prototype and constructor of an interface, its ancestors first.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @return (void)
 */
static void make_interface(Web* w, WebIfaceId id) {
    const WebIface* i = &web_ifaces[id];
    JSContext* cx     = w->cx;
    if (i->flags & WIF_NAMESPACE) {
        JSValue o     = js_object_proto(cx, js_object(cx));
        w->protos[id] = w->ctors[id] = o;
        define_members(w, id, JS_UNDEFINED, o);
        js_define_v(cx, o, js_well_known(cx, S("toStringTag")), js_string(cx, str_c(i->name)),
                    JS_CONFIGURABLE);
        return;
    }
    if (i->flags & WIF_CALLBACK) {
        JSValue f     = js_function(cx, str_c(i->name), call_ctor, 0, id, NULL);
        w->protos[id] = w->ctors[id] = f;
        define_members(w, id, JS_UNDEFINED, f);
        return;
    }
    JSValue pproto = i->parent != WI_NONE ? web_proto(w, i->parent) : JS_UNDEFINED,
            pctor  = i->parent != WI_NONE ? w->ctors[i->parent] : JS_UNDEFINED;
    if (id == WI_Window) {
        pproto = js_object_class(cx, w->rt->winprops_class, w, pproto);
        w->resolving++;
        js_define_v(cx, pproto, js_well_known(cx, S("toStringTag")),
                    js_string(cx, S("WindowProperties")), JS_CONFIGURABLE);
        w->resolving--;
    }
    if (id == WI_DOMException)
        pproto = js_get(cx, js_get(cx, js_global(cx), S("Error")), S("prototype"));
    JSValue proto = js_is_undefined(pproto) ? js_object(cx) : js_object_proto(cx, pproto);
    w->protos[id] = proto;
    if (is_global(id) || id == WI_EventTarget || id == WI_WorkerGlobalScope)
        js_set_immutable_proto(proto);
    JSValue ctor = js_constructor(cx, str_c(i->name), call_ctor, i->ctor_length, id, proto, pctor);
    w->ctors[id] = ctor;
    define_members(w, id, proto, ctor);
    web_style_protos(w, id, proto);
}

/**
 * Return the prototype object of an interface in this realm, made on first use.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @return (JSValue)
 */
JSValue web_proto(Web* w, WebIfaceId id) {
    if (!w->protos[id])
        make_interface(w, id);
    return w->protos[id];
}

/**
 * Return the interface object (constructor) in this realm, made on first use.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @return (JSValue)
 */
JSValue web_interface(Web* w, WebIfaceId id) {
    if (!w->ctors[id])
        make_interface(w, id);
    return w->ctors[id];
}

/**
 * Define the unforgeable Window members on the global object; returns undefined.
 * @param w (Web*)
 * @return (JSValue)
 */
JSValue web_window_unforgeables(Web* w) {
    define_unforgeable(w, js_global(w->cx), WI_Window);
    return JS_UNDEFINED;
}

/**
 * Allocate a zeroed native object of size bytes with its wrapper and return the wrapper.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @param size (size_t)
 * @param proto (JSValue)
 * @return (JSValue)
 */
static JSValue alloc_obj(Web* w, WebIfaceId id, size_t size, JSValue proto) {
    WebObj* o = xcalloc(1, size);
    o->w      = w;
    o->iface  = id;
    o->self   = js_object_class(w->cx, web_class(w->rt, id), o, proto);
    js_note_native(js_runtime(w->cx), o);
    if (has_unforgeable(id))
        define_unforgeable(w, o->self, id);
    return o->self;
}

/**
 * Create a platform object of size bytes, header included; the collector owns it.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @param size (size_t)
 * @return (void*)
 */
void* web_obj_new(Web* w, WebIfaceId id, size_t size) {
    JSValue v = alloc_obj(w, id, size, web_proto(w, id));
    return js_opaque_any(v, NULL);
}

/**
 * Create the object a constructor call makes; NULL when reading the prototype threw.
 * @param w (WCall*)
 * @param size (size_t)
 * @return (void*)
 */
void* web_obj_new_ctor(WCall* w, size_t size) {
    JSValue proto = web_ctor_proto(w);
    if (js_is_exception(proto))
        return NULL;
    return js_opaque_any(alloc_obj(w->w, (WebIfaceId)(w->iface - web_ifaces), size, proto), NULL);
}

/**
 * A wrapper for a node, which has no WebObj header.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @param node (void*)
 * @param proto (JSValue)
 * @return (JSValue)
 */
JSValue web_node_object(Web* w, WebIfaceId id, void* node, JSValue proto) {
    JSValue v = js_object_class(w->cx, web_class(w->rt, id), node,
                                js_is_undefined(proto) ? web_proto(w, id) : proto);
    if (has_unforgeable(id))
        define_unforgeable(w, v, id);
    return v;
}

/**
 * Look up a lazily defined global name in the sorted table; NULL when unknown.
 * @param s (Str)
 * @return (const WebName*)
 */
static const WebName* find_name(Str s) {
    int lo = 0, hi = web_nnames;
    while (lo < hi) {
        int mid = (lo + hi) / 2, c = str_cmp(s, str_c(web_names[mid].name));
        if (!c)
            return &web_names[mid];
        if (c < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return NULL;
}

/**
 * Tell whether a global name exists in this kind of realm (window or worker, secure or not).
 * @param w (Web*)
 * @param n (const WebName*)
 * @return (bool)
 */
static bool name_exposed(Web* w, const WebName* n) {
    if (!wg_on() && (!strncmp(n->name, "GPU", 3) || !strncmp(n->name, "WGSL", 4)))
        return false;
    if (web_lacks(n->name))
        return false;
    if (w->worker && web_worker_is_worklet(w->worker))
        return web_ifaces[n->iface].flags & WIF_WORKLET;
    return (web_worker_service(w->worker) ? web_ifaces[n->iface].flags & WIF_SERVICE
            : w->worker
                ? web_ifaces[n->iface].flags & WIF_WORKER &&
                      n->iface != (web_worker_shared(w->worker) ? WI_DedicatedWorkerGlobalScope
                                                                : WI_SharedWorkerGlobalScope)
                : !(web_ifaces[n->iface].flags & WIF_NOT_WINDOW)) &&
           (w->secure || !(web_ifaces[n->iface].flags & WIF_SECURE));
}

/**
 * Tell whether s names an interface or factory that this realm exposes.
 * @param w (Web*)
 * @param s (Str)
 * @return (bool)
 */
bool web_is_interface_name(Web* w, Str s) {
    const WebName* n = find_name(s);
    return n && name_exposed(w, n);
}

/**
 * Create the interface object or legacy factory function a global name stands for.
 * @param w (Web*)
 * @param n (const WebName*)
 * @return (JSValue)
 */
static JSValue make_name(Web* w, const WebName* n) {
    if (n->kind == WN_IFACE)
        return web_interface(w, n->iface);
    const WebFactory* f = &web_factories[n->factory];
    JSValue fn          = js_constructor(w->cx, str_c(n->name), call_factory, f->length,
                                         n->factory << 16 | n->iface, JS_UNDEFINED, JS_UNDEFINED);
    js_define(w->cx, fn, S("prototype"), web_proto(w, n->iface), 0);
    return fn;
}

/**
 * An own property of the window that is only made when first asked for.
 * @param w (Web*)
 * @param s (Str)
 * @return (bool)
 */
bool web_name_pending(Web* w, Str s) {
    const WebName* n = find_name(s);
    return n && name_exposed(w, n) && !*same_slot(&w->fns, n);
}

JSValue web_frame_at(Web* w, u32 i);

/**
 * Resolve frames[i] and not yet made interface names; 1 found, 0 not a property.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param key (JSValue)
 * @param out (JSValue*)
 * @param attrs (int*)
 * @return (int)
 */
int web_window_get(JSContext* cx, JSValue obj, void* self, JSValue key, JSValue* out, int* attrs) {
    Web* w = self;
    if (w->resolving || w->dead)
        return 0;
    if (js_is_int(key)) {
        JSValue f = js_as_int(key) >= 0 ? web_frame_at(w, (u32)js_as_int(key)) : JS_EMPTY;
        if (!f)
            return 0;
        *out   = f;
        *attrs = JS_ENUMERABLE | JS_CONFIGURABLE;
        return 1;
    }
    if (!js_is_string(key))
        return 0;
    const WebName* n = find_name(js_str_atomic(cx, key));
    if (!n || !name_exposed(w, n))
        return 0;
    w->resolving++;
    JSValue* done = same_slot(&w->fns, n);
    if (*done) {
        w->resolving--;
        return 0;
    }
    *done = JS_TRUE;
    *out  = make_name(w, n);
    js_define(cx, obj, str_c(n->name), *out, JS_WC);
    *attrs = JS_WC;
    w->resolving--;
    return 1;
}

/**
 * Deleting a name nobody looked at yet: make it first, so that it is gone for good.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param key (JSValue)
 * @return (int)
 */
static int web_window_del(JSContext* cx, JSValue obj, void* self, JSValue key) {
    JSValue v;
    int a;
    int r = web_window_get(cx, obj, self, key, &v, &a);
    return r < 0 ? r : r && js_is_int(key) ? 2 : 0;
}

/**
 * List the frame indices, and define all pending interface names; false when it threw.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param out (JSValue)
 * @return (bool)
 */
bool web_window_keys(JSContext* cx, JSValue obj, void* self, JSValue out) {
    Web* w = self;
    if (w->dead)
        return true;
    for (u32 i = 0; web_frame_at(w, i); i++)
        js_array_push(cx, out, js_int((i32)i));
    for (int i = 0; i < web_nnames; i++)
        if (name_exposed(w, &web_names[i])) {
            JSValue v;
            int a;
            w->resolving = 0;
            if (web_window_get(cx, obj, self, js_string(cx, str_c(web_names[i].name)), &v, &a) < 0)
                return false;
        }
    return true;
}

/**
 * Return the indexed and named property hooks of an object and its interface, or NULL.
 * @param obj (JSValue)
 * @param id (WebIfaceId*)
 * @return (const WebLegacy*)
 */
static const WebLegacy* legacy_of(JSValue obj, WebIfaceId* id) {
    *id = web_iface_of(obj);
    return *id == WI_NONE || !web_ifaces[*id].ops ? NULL : web_ifaces[*id].ops->legacy;
}

/**
 * Return a property key as text, stored in tmp (16 bytes) or in hold, which the caller frees.
 * @param cx (JSContext*)
 * @param key (JSValue)
 * @param tmp (char*)
 * @param hold (Buf*)
 * @return (Str)
 */
static Str key_name(JSContext* cx, JSValue key, char* tmp, Buf* hold) {
    if (js_is_int(key))
        return str_n(tmp, (size_t)snprintf(tmp, 16, "%u", (u32)js_as_int(key)));
    if (js_is_number(key))
        return str_n(tmp, (size_t)snprintf(tmp, 16, "%.0f", js_as_number(key)));
    Str s = js_str_atomic(cx, key);
    buf_puts(hold, s);
    return hold->p ? buf_str(hold) : S("");
}

/**
 * Store a numeric property key in *i; false when the key is not a number.
 * @param key (JSValue)
 * @param i (u32*)
 * @return (bool)
 */
static bool key_index(JSValue key, u32* i) {
    if (js_is_int(key)) {
        *i = (u32)js_as_int(key);
        return true;
    }
    if (js_is_number(key)) {
        *i = (u32)js_as_number(key);
        return true;
    }
    return false;
}

/**
 * [[GetOwnProperty]] of legacy platform objects: 1 found, 0 not a property, -1 threw.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param key (JSValue)
 * @param out (JSValue*)
 * @param attrs (int*)
 * @return (int)
 */
static int hook_get(JSContext* cx, JSValue obj, void* self, JSValue key, JSValue* out, int* attrs) {
    WebIfaceId id;
    const WebLegacy* l = legacy_of(obj, &id);
    Web* w             = web_of(cx);
    if (!l || !w || w->dead)
        return 0;
    u32 idx;
    if (l->item && key_index(key, &idx)) {
        JSValue v = l->item(w, self, idx);
        if (!v)
            return 0;
        *out   = v;
        *attrs = JS_ENUMERABLE | JS_CONFIGURABLE | (l->set_item ? JS_WRITABLE : 0);
        return js_is_exception(v) ? -1 : 1;
    }
    if (!l->named || js_is_symbol(key))
        return 0;
    char tmp[16];
    Buf hold  = {0};
    JSValue v = l->named(w, self, key_name(cx, key, tmp, &hold));
    buf_free(&hold);
    if (!v)
        return 0;
    *out   = v;
    *attrs = JS_CONFIGURABLE | (web_ifaces[id].flags & WIF_UNENUM_NAMES ? 0 : JS_ENUMERABLE) |
             (l->set_named ? JS_WRITABLE : 0);
    return js_is_exception(v) ? -1 : 1;
}

/**
 * [[Set]] through the indexed or named setter; 0 leaves it to the ordinary property path.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param key (JSValue)
 * @param v (JSValue)
 * @return (int)
 */
static int hook_set(JSContext* cx, JSValue obj, void* self, JSValue key, JSValue v) {
    WebIfaceId id;
    const WebLegacy* l = legacy_of(obj, &id);
    Web* w             = web_of(cx);
    if (!l || !w || w->dead)
        return 0;
    u32 idx;
    int r = 0;
    if (l->item && key_index(key, &idx)) {
        if (!l->set_item)
            return 2;
        web_ce_push(w->rt);
        r = l->set_item(w, self, idx, v);
        web_ce_pop(w->rt);
        return r ? r : 2;
    }
    if (!l->set_named || js_is_symbol(key))
        return 0;
    char tmp[16];
    Buf hold = {0};
    web_ce_push(w->rt);
    r = l->set_named(w, self, key_name(cx, key, tmp, &hold), v);
    web_ce_pop(w->rt);
    buf_free(&hold);
    return r;
}

/**
 * [[DefineOwnProperty]]: only the setters can make a supported property
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param key (JSValue)
 * @param v (const JSValue*)
 * @return (int)
 */
static int hook_define(JSContext* cx, JSValue obj, void* self, JSValue key, const JSValue* v) {
    WebIfaceId id;
    const WebLegacy* l = legacy_of(obj, &id);
    Web* w             = web_of(cx);
    if (!l || !w || w->dead)
        return 0;
    u32 idx;
    int r;
    if (l->item && key_index(key, &idx))
        return !v || !l->set_item ? 2 : (r = hook_set(cx, obj, self, key, *v)) ? r : 2;
    if (!l->named || js_is_symbol(key))
        return 0;
    if (l->set_named)
        return !v ? 2 : hook_set(cx, obj, self, key, *v);
    JSValue have = JS_UNDEFINED;
    int attrs;
    return (r = hook_get(cx, obj, self, key, &have, &attrs)) > 0 ? 2 : r;
}

/**
 * [[Delete]] of legacy platform objects; 2 refuses, 0 leaves it to the ordinary path.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param key (JSValue)
 * @return (int)
 */
static int hook_del(JSContext* cx, JSValue obj, void* self, JSValue key) {
    WebIfaceId id;
    const WebLegacy* l = legacy_of(obj, &id);
    Web* w             = web_of(cx);
    if (!l || !w || w->dead)
        return 0;
    u32 idx;
    if (l->item && key_index(key, &idx))
        return l->item(w, self, idx) ? 2 : 0;
    if (!l->named || js_is_symbol(key))
        return 0;
    char tmp[16];
    Buf hold = {0};
    Str name = key_name(cx, key, tmp, &hold);
    int r    = 0;
    if (!(web_ifaces[id].flags & WIF_OVERRIDE) && js_has(cx, js_get_proto(cx, obj), name) > 0)
        r = 0;
    else if (l->del_named) {
        web_ce_push(w->rt);
        r = l->del_named(w, self, name);
        web_ce_pop(w->rt);
    } else
        r = l->named(w, self, name) ? 2 : 0;
    buf_free(&hold);
    return r;
}

typedef struct KeySink {
    JSContext* cx;
    JSValue out, obj;
    bool override;
} KeySink;

/**
 * Add a supported property name to the key list unless the prototype chain hides it.
 * @param ud (void*)
 * @param name (Str)
 * @return (void)
 */
static void key_sink(void* ud, Str name) {
    KeySink* k = ud;
    if (!k->override && js_has(k->cx, js_get_proto(k->cx, k->obj), name) > 0)
        return;
    js_array_push(k->cx, k->out, js_string(k->cx, name));
}

/**
 * List the supported indices and names of a legacy platform object.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param self (void*)
 * @param out (JSValue)
 * @return (bool)
 */
static bool hook_keys(JSContext* cx, JSValue obj, void* self, JSValue out) {
    WebIfaceId id;
    const WebLegacy* l = legacy_of(obj, &id);
    Web* w             = web_of(cx);
    if (!l || !w || w->dead)
        return true;
    if (l->length)
        for (u32 i = 0, n = l->length(w, self); i < n; i++)
            js_array_push(cx, out, js_int((i32)i));
    KeySink k = {cx, out, obj, web_ifaces[id].flags & WIF_OVERRIDE};
    if (l->names)
        l->names(w, self, key_sink, &k);
    return true;
}

/**
 * Tell whether values of an IDL type are JSON types for the default toJSON steps.
 * @param t (const WebType*)
 * @return (bool)
 */
static bool jsonable(const WebType* t) {
    if (t->kind == WT_SEQ)
        return jsonable(t->sub);
    if (t->kind != WT_IFACE)
        return t->kind >= WT_BOOL && t->kind <= WT_ENUM;
    for (int i = 0; i < web_ifaces[t->ref].nmembers; i++)
        if (web_ifaces[t->ref].members[i].kind == WM_OP &&
            !strcmp(web_ifaces[t->ref].members[i].name, "toJSON"))
            return true;
    return false;
}

/**
 * Implement [Default] toJSON: the JSON attributes of all inherited interfaces, base first.
 * @param w (WCall*)
 * @return (JSValue)
 */
JSValue web_default_tojson(WCall* w) {
    JSValue o = js_object(w->cx);
    WebIfaceId chain[16];
    int n = 0;
    for (u32 k = web_iface_of(w->this_val); k != WI_NONE && n < 16; k = web_ifaces[k].parent)
        chain[n++] = (WebIfaceId)k;
    while (n--)
        for (int i = 0; i < web_ifaces[chain[n]].nmembers; i++) {
            const WebMember* m = &web_ifaces[chain[n]].members[i];
            if (m->kind != WM_ATTR || m->flags & WMF_STATIC || !exposed(w->w, m) ||
                !jsonable(m->type))
                continue;
            JSValue v = js_get(w->cx, w->this_val, str_c(m->name));
            if (js_is_exception(v) || !js_set(w->cx, o, str_c(m->name), v))
                return JS_EXCEPTION;
        }
    return o;
}
