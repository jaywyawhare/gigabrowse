#include "wasm.h"
#include "os.h"
#include "jit.h"
#include "wasm_jit.h"
#include <stdarg.h>

#define SPACES_MAX 1024

static _Atomic int g_spaces;

/**
 * Reserve the addresses of a memory; NULL when there are too many.
 * @param n (size_t)
 * @return (void*)
 */
static void* space_new(size_t n) {
    void* p = atomic_fetch_add(&g_spaces, 1) < SPACES_MAX ? os_mem_reserve(n) : NULL;
    if (!p)
        atomic_fetch_sub(&g_spaces, 1);
    return p;
}

/**
 * Give them back.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void wasm_space_free(void* p, size_t n) {
    os_mem_free(p, n);
    atomic_fetch_sub(&g_spaces, 1);
}

/**
 * Tracer of memories.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void memory_trace(JSTracer* t, void* p) {
    WMemory* m = p;
    if (!m)
        return;
    t->rt->ext_bytes += m->len;
    gc_mark_value(t, m->buffer);
}

/**
 * Finalizer of memories.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void memory_free(JSRuntime* rt, void* p) {
    WMemory* m = p;
    if (!m)
        return;
    if (m->shared)
        shared_release(m->shared);
    else
        wasm_space_free(m->base, m->reserved);
    js_forget_native(rt, m);
    free(m);
}

/**
 * Tracer of tables.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void table_trace(JSTracer* t, void* p) {
    WTable* tab = p;
    if (!tab)
        return;
    t->rt->ext_bytes += tab->cap * sizeof *tab->e;
    for (u32 i = 0; i < tab->n; i++) {
        if (tab->e[i].v)
            gc_mark_value(t, tab->e[i].v);
        if (tab->e[i].f)
            gc_mark_value(t, tab->e[i].f->inst->obj);
    }
}

/**
 * Finalizer of tables.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void table_free(JSRuntime* rt, void* p) {
    WTable* t = p;
    if (!t)
        return;
    js_forget_native(rt, t);
    free(t->e);
    free(t);
}

/**
 * Tracer of globals.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void global_trace(JSTracer* t, void* p) {
    WGlobal* g = p;
    if (g && wasm_is_ref(g->t.type) && g->v[0].u)
        gc_mark_value(t, g->v[0].u);
}

/**
 * Finalizer of globals and tags, which hold nothing else.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void plain_free(JSRuntime* rt, void* p) {
    if (!p)
        return;
    js_forget_native(rt, p);
    free(p);
}

/**
 * Tracer of exceptions: the tag and the references among the values.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void exn_trace(JSTracer* t, void* p) {
    WExn* e = p;
    if (!e)
        return;
    gc_mark_value(t, e->tag->obj);
    const WSlot* at = e->v;
    for (u32 i = 0; i < e->tag->sig->np; at += wasm_width(e->tag->sig->params[i]), i++)
        if (wasm_is_ref(e->tag->sig->params[i]) && at->u)
            gc_mark_value(t, at->u);
}

/**
 * Tracer of tags: the types of a module's tag live in the module.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void tag_trace(JSTracer* t, void* p) {
    WTag* tag = p;
    if (tag && tag->mod_obj)
        gc_mark_value(t, tag->mod_obj);
}

/**
 * Tracer of modules: they hold no values, but their memory counts.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void module_trace(JSTracer* t, void* p) {
    const WModule* m = p;
    if (m)
        t->rt->ext_bytes += WMODULE_COST(m->nbytes);
}

/**
 * Finalizer of modules.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void module_free(JSRuntime* rt, void* p) {
    if (p)
        wasm_module_unref(p);
}

/**
 * Tracer of instances.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void instance_trace(JSTracer* t, void* p) {
    WInst* in = p;
    if (!in)
        return;
    const WModule* m = in->mod;
    gc_mark_cell(t, in->cx);
    gc_mark_value(t, in->mod_obj);
    gc_mark_value(t, in->exports);
    for (u32 i = 0; i < m->nfuncs; i++) {
        const WFunc* f = &in->funcs[i];
        if (f->obj)
            gc_mark_value(t, f->obj);
        if (f->host)
            gc_mark_value(t, f->host);
        if (f->inst && f->inst != in)
            gc_mark_value(t, f->inst->obj);
    }
    for (u32 i = 0; i < m->nmems; i++)
        if (in->mems[i])
            gc_mark_value(t, in->mems[i]->obj);
    for (u32 i = 0; i < m->ntables; i++)
        if (in->tables[i])
            gc_mark_value(t, in->tables[i]->obj);
    for (u32 i = 0; i < m->nglobals; i++)
        if (in->globals[i])
            gc_mark_value(t, in->globals[i]->obj);
    for (u32 i = 0; i < m->ntags; i++)
        if (in->tags[i])
            gc_mark_value(t, in->tags[i]->obj);
}

/**
 * Finalizer of instances.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void instance_free(JSRuntime* rt, void* p) {
    WInst* in = p;
    if (!in)
        return;
    js_forget_native(rt, in);
    wasm_module_unref(in->mod);
    free(in->funcs);
    free(in->mems);
    free(in->tags);
    free(in->nelems);
    free(in->ndatas);
    free(in);
}

static const JSClassDef g_classes[] = {
    {.name = "WebAssembly.Module", .finalize = module_free, .trace = module_trace},
    {.name = "WebAssembly.Instance", .finalize = instance_free, .trace = instance_trace},
    {.name = "WebAssembly.Memory", .finalize = memory_free, .trace = memory_trace},
    {.name = "WebAssembly.Table", .finalize = table_free, .trace = table_trace},
    {.name = "WebAssembly.Global", .finalize = plain_free, .trace = global_trace},
    {.name = "WebAssembly.Tag", .finalize = plain_free, .trace = tag_trace},
    {.name = "WebAssembly.Exception", .finalize = plain_free, .trace = exn_trace},
};

/**
 * The WebAssembly state of a runtime, made on the first call.
 * @param rt (JSRuntime*)
 * @return (WState*)
 */
WState* wasm_state(JSRuntime* rt) {
    if (rt->wasm)
        return rt->wasm;
    wasm_team_prepare();
    WState* st = xcalloc(1, sizeof *st);
    for (size_t i = 0; i < ARRAY_LEN(g_classes); i++)
        st->cls[i] = js_new_class(rt, &g_classes[i]);
    return rt->wasm = st;
}

/**
 * Free the WebAssembly state of a runtime that goes away.
 * @param rt (JSRuntime*)
 * @return (void)
 */
void wasm_state_free(JSRuntime* rt) {
    WState* st = rt->wasm;
    if (!st)
        return;
    if (st->stack)
        os_mem_free(st->stack, WSTACK_BYTES + WPAGE);
    free(st->frames);
    free(st);
    rt->wasm = NULL;
}

/**
 * Make an object of a WebAssembly class.
 * @param cx (JSContext*)
 * @param wc (int)
 * @param p (void*)
 * @param proto (JSValue)
 * @return (JSValue)
 */
JSValue wasm_object(JSContext* cx, int wc, void* p, JSValue proto) {
    static const Intrinsic protos[] = {I_WasmModulePrototype,   I_WasmInstancePrototype,
                                       I_WasmMemoryPrototype,   I_WasmTablePrototype,
                                       I_WasmGlobalPrototype,   I_WasmTagPrototype,
                                       I_WasmExceptionPrototype};
    if (js_is_undefined(proto))
        proto = cx->in[protos[wc]];
    return js_object_class(cx, wasm_state(cx->rt)->cls[wc], p, proto);
}

/**
 * The payload of an object of class wc; NULL for anything else.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param wc (int)
 * @return (void*)
 */
void* wasm_opaque(JSContext* cx, JSValue v, int wc) {
    return v_obj(v) ? js_opaque(v, wasm_state(cx->rt)->cls[wc]) : NULL;
}

/**
 * Throw an error with one of the WebAssembly prototypes.
 * @param cx (JSContext*)
 * @param proto (Intrinsic)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue wasm_throw(JSContext* cx, Intrinsic proto, const char* fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    JSObject* e = jerr_alloc(cx, cx->in[proto]);
    jo_add(cx, e, AK(message), CSTR(msg), PA_WC);
    jerr_install_stack(cx, e, JS_UNDEFINED);
    return js_throw(cx, vcell(e));
}

/**
 * What a trap says that compiled code finds itself.
 * @param kind (u32) WTrapKind
 * @return (const char*)
 */
const char* wasm_trap_text(u32 kind) {
    static const char* const text[] = {[WTRAP_UNREACHABLE] = "unreachable",
                                       [WTRAP_MEMORY]      = "memory access out of bounds",
                                       [WTRAP_DIV_ZERO]    = "divide by zero",
                                       [WTRAP_REM_ZERO]    = "remainder by zero",
                                       [WTRAP_OVERFLOW]    = "divide result unrepresentable",
                                       [WTRAP_CONVERT]   = "float unrepresentable in integer range",
                                       [WTRAP_TABLE]     = "table index is out of bounds",
                                       [WTRAP_SIGNATURE] = "function signature mismatch",
                                       [WTRAP_NULL_REF]  = "rethrowing null value",
                                       [WTRAP_UNALIGNED] =
                                           "operation does not support unaligned accesses"};
    return text[kind];
}

/**
 * Throw the RuntimeError of a trap.
 * @param cx (JSContext*)
 * @param msg (const char*)
 * @return (JSValue)
 */
JSValue wasm_trap(JSContext* cx, const char* msg) {
    return wasm_throw(cx, I_WasmRuntimeErrorPrototype, "%s", msg);
}

/**
 * Make a memory with its object; NULL with a RangeError when the memory cannot be had.
 * @param cx (JSContext*)
 * @param lim (WLimits)
 * @return (WMemory*)
 */
WMemory* wasm_memory_new(JSContext* cx, WLimits lim) {
    u32 max = lim.has_max && lim.max < WMAX_PAGES ? (u32)lim.max : WMAX_PAGES;
    if (lim.min > max) {
        jerr_range(cx, "WebAssembly.Memory(): could not allocate memory");
        return NULL;
    }
    size_t len = (size_t)lim.min * WPAGE, reserved = MAX((size_t)max * WPAGE, WPAGE);
#ifndef JIT_X86
    if (wasm_native_ready())
        reserved = WREACH;
#endif
    void* p = NULL;
    if (gc_fits(cx->rt, len))
        p = space_new(reserved);
    if (!p && !cx->rt->gc_off) {
        js_gc(cx->rt);
        if (gc_fits(cx->rt, len))
            p = space_new(reserved);
    }
    if (!p || (len && !os_mem_commit(p, len))) {
        if (p)
            wasm_space_free(p, reserved);
        jerr_range(cx, "WebAssembly.Memory(): could not allocate memory");
        return NULL;
    }
    if (lim.shared) {
        SharedMem* s = xcalloc(1, sizeof *s);
        *s           = (SharedMem){.max = (size_t)max * WPAGE, .data = p, .mapped = reserved};
        atomic_store(&s->len, len);
        return wasm_memory_adopt(cx, s, lim);
    }
    WMemory* m  = xcalloc(1, sizeof *m);
    m->base     = p;
    m->len      = len;
    m->max      = max;
    m->lim      = lim;
    m->buffer   = JS_UNDEFINED;
    m->reserved = reserved;
    m->obj      = wasm_object(cx, WC_MEMORY, m, JS_UNDEFINED);
    js_note_native(cx->rt, m);
    gc_external(cx->rt, (ptrdiff_t)len);
    return m;
}

/**
 * Make the object of a shared memory in one more runtime.
 * @param cx (JSContext*)
 * @param s (SharedMem*) gets one more reference
 * @param lim (WLimits)
 * @return (WMemory*)
 */
WMemory* wasm_memory_adopt(JSContext* cx, SharedMem* s, WLimits lim) {
    WMemory* m = xcalloc(1, sizeof *m);
    atomic_fetch_add(&s->refs, 1);
    m->shared = s;
    m->base   = s->data;
    m->len    = atomic_load(&s->len);
    m->max    = (u32)MIN(lim.max, WMAX_PAGES);
    m->lim    = lim;
    m->buffer = JS_UNDEFINED;
    m->obj    = wasm_object(cx, WC_MEMORY, m, JS_UNDEFINED);
    js_note_native(cx->rt, m);
    gc_external(cx->rt, (ptrdiff_t)m->len);
    return m;
}

/**
 * The bytes of a memory now; another thread may have made a shared one larger.
 * @param m (WMemory*)
 * @return (u64)
 */
u64 wasm_memory_len(WMemory* m) {
    if (m->shared)
        m->len = atomic_load(&m->shared->len);
    return m->len;
}

/**
 * Detach the buffer handed out last; one over shared memory just stays behind.
 * @param m (WMemory*)
 * @return (void)
 */
static void drop_buffer(WMemory* m) {
    if (!js_is_undefined(m->buffer) && !m->shared)
        jbuf_detach(as_buf(m->buffer));
    m->buffer = JS_UNDEFINED;
}

/**
 * Add pages to a memory and detach its ArrayBuffer unless that is resizable.
 * @param cx (JSContext*)
 * @param m (WMemory*)
 * @param pages (u32)
 * @return (i64)
 */
i64 wasm_memory_grow(JSContext* cx, WMemory* m, u32 pages) {
    static pthread_mutex_t growing = PTHREAD_MUTEX_INITIALIZER;
    if (m->shared)
        pthread_mutex_lock(&growing);
    u32 old      = (u32)(wasm_memory_len(m) / WPAGE);
    size_t delta = (size_t)pages * WPAGE;
    bool ok      = pages <= m->max - old && (!delta || gc_fits(cx->rt, delta)) &&
                   (!delta || os_mem_commit(m->base + m->len, delta));
    if (ok)
        m->len += delta;
    if (m->shared) {
        atomic_store(&m->shared->len, m->len);
        pthread_mutex_unlock(&growing);
    }
    if (!ok)
        return -1;
    if (!js_is_undefined(m->buffer) && as_buf(m->buffer)->resizable)
        as_buf(m->buffer)->len = m->len;
    else
        drop_buffer(m);
    gc_external(cx->rt, (ptrdiff_t)delta);
    return old;
}

/**
 * The buffer over a memory, resizable or not; the last one if it is of that kind.
 * @param cx (JSContext*)
 * @param m (WMemory*)
 * @param resizable (bool)
 * @return (JSValue)
 */
JSValue wasm_memory_view(JSContext* cx, WMemory* m, bool resizable) {
    size_t max = resizable ? (size_t)m->max * WPAGE : m->len;
    if (!js_is_undefined(m->buffer) && as_buf(m->buffer)->resizable == resizable)
        return m->buffer;
    drop_buffer(m);
    JSBuffer* b = m->shared ? jbuf_from_shared(cx, m->shared, resizable)
                            : jbuf_take(cx, m->base, m->len, max, resizable);
    b->owner    = m->obj;
    m->buffer   = vcell(b);
    if (m->shared)
        jo_set_integrity(cx, &b->o, true);
    else
        gc_external(cx->rt, -(ptrdiff_t)m->len);
    return m->buffer;
}

/**
 * The buffer over a memory; the same one until the memory grows.
 * @param cx (JSContext*)
 * @param m (WMemory*)
 * @return (JSValue)
 */
JSValue wasm_memory_buffer(JSContext* cx, WMemory* m) {
    if (m->shared && !js_is_undefined(m->buffer) && !as_buf(m->buffer)->resizable &&
        as_buf(m->buffer)->len != wasm_memory_len(m))
        drop_buffer(m);
    return js_is_undefined(m->buffer) ? wasm_memory_view(cx, m, false) : m->buffer;
}

/**
 * Resize the buffer b of a memory to n bytes: whole pages, and only up.
 * @param cx (JSContext*)
 * @param b (JSBuffer*)
 * @param n (size_t)
 * @return (bool)
 */
bool wasm_buffer_resize(JSContext* cx, JSBuffer* b, size_t n) {
    WMemory* m = wasm_opaque(cx, b->owner, WC_MEMORY);
    return n % WPAGE == 0 && n >= m->len &&
           wasm_memory_grow(cx, m, (u32)((n - m->len) / WPAGE)) >= 0;
}

/**
 * Make a table with its object, all elements init; NULL with a RangeError when it is too big.
 * @param cx (JSContext*)
 * @param type (u8)
 * @param lim (WLimits)
 * @param init (JSValue)
 * @return (WTable*)
 */
WTable* wasm_table_new(JSContext* cx, u8 type, WLimits lim, JSValue init) {
    if (lim.min > WMAX_TABLE || !gc_fits(cx->rt, lim.min * sizeof(WTabEnt))) {
        jerr_range(cx, "WebAssembly.Table(): could not allocate table");
        return NULL;
    }
    WTable* t = xcalloc(1, sizeof *t);
    t->type   = type;
    t->lim    = lim;
    t->obj    = wasm_object(cx, WC_TABLE, t, JS_UNDEFINED);
    js_note_native(cx->rt, t);
    wasm_table_grow(cx, t, lim.min, init);
    return t;
}

/**
 * Add n elements to a table.
 * @param cx (JSContext*)
 * @param t (WTable*)
 * @param n (u32)
 * @param init (JSValue)
 * @return (i64)
 */
i64 wasm_table_grow(JSContext* cx, WTable* t, u32 n, JSValue init) {
    u32 old = t->n, max = t->lim.has_max ? MIN(t->lim.max, WMAX_TABLE) : WMAX_TABLE;
    if (n > max - old)
        return -1;
    if (old + n > t->cap) {
        u32 cap = MIN(MAX(old + n, t->cap + t->cap / 2), max);
        if (!gc_fits(cx->rt, cap * sizeof *t->e))
            return -1;
        t->e = xreallocarray(t->e, cap, sizeof *t->e);
        gc_external(cx->rt, (ptrdiff_t)((cap - t->cap) * sizeof *t->e));
        t->cap = cap;
    }
    WTabEnt e = {.v = init, .f = wasm_func_of(init)};
    for (u32 i = old; i < old + n; i++)
        t->e[i] = e;
    t->n = old + n;
    return old;
}

/**
 * Store a reference in a table; i is in range.
 * @param t (WTable*)
 * @param i (u32)
 * @param v (JSValue)
 * @return (void)
 */
void wasm_table_put(WTable* t, u32 i, JSValue v) {
    t->e[i] = (WTabEnt){.v = v, .f = t->type == WT_FUNCREF ? wasm_func_of(v) : NULL};
}

/**
 * Read a reference from a table; i is in range.
 * @param cx (JSContext*)
 * @param t (WTable*)
 * @param i (u32)
 * @return (JSValue)
 */
JSValue wasm_table_get(JSContext* cx, WTable* t, u32 i) {
    if (t->e[i].v == JS_EMPTY)
        t->e[i].v = wasm_func_obj(cx, t->e[i].f);
    return t->e[i].v;
}

/**
 * Make a global with its object, holding zero or null.
 * @param cx (JSContext*)
 * @param type (WGlobalType)
 * @return (WGlobal*)
 */
WGlobal* wasm_global_new(JSContext* cx, WGlobalType type) {
    WGlobal* g = xcalloc(1, sizeof *g);
    g->t       = type;
    if (wasm_is_ref(type.type))
        g->v[0].u = JS_NULL;
    g->obj = wasm_object(cx, WC_GLOBAL, g, JS_UNDEFINED);
    js_note_native(cx->rt, g);
    return g;
}

/**
 * Make a tag with its object: with the signature of a module, which mod_obj keeps, or, when sig is
 * NULL, with a copy of n types.
 * @param cx (JSContext*)
 * @param sig (WSig*)
 * @param mod_obj (JSValue)
 * @param types (const u8*)
 * @param n (u32)
 * @return (WTag*)
 */
WTag* wasm_tag_new(JSContext* cx, WSig* sig, JSValue mod_obj, const u8* types, u32 n) {
    WTag* t    = xcalloc(1, sizeof *t + n);
    t->mod_obj = mod_obj;
    if (n)
        memcpy(t->types, types, n);
    t->own = (WSig){.params = t->types, .np = (u16)n, .pslots = (u16)wasm_slots(types, n)};
    t->sig = sig ? sig : &t->own;
    t->obj = wasm_object(cx, WC_TAG, t, JS_UNDEFINED);
    js_note_native(cx->rt, t);
    return t;
}

/**
 * Make an exception with its object; the caller fills in the values.
 * @param cx (JSContext*)
 * @param tag (WTag*)
 * @return (WExn*)
 */
WExn* wasm_exn_new(JSContext* cx, WTag* tag) {
    WExn* e = xcalloc(1, sizeof *e + tag->sig->pslots * sizeof(WSlot));
    e->tag  = tag;
    e->n    = tag->sig->pslots;
    e->obj  = wasm_object(cx, WC_EXCEPTION, e, JS_UNDEFINED);
    js_note_native(cx->rt, e);
    return e;
}

/**
 * ToWebAssemblyValue: convert v to type; false with a TypeError when it cannot be.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param type (u8)
 * @param out (WSlot*)
 * @return (bool)
 */
bool wasm_from_js(JSContext* cx, JSValue v, u8 type, WSlot* out) {
    f64 d;
    switch (type) {
    case WT_I32:
        if (!jv_to_num(cx, v, &d))
            return false;
        out->u = (u32)jv_f64_to_i32(d);
        return true;
    case WT_I64: {
        JSValue b = jv_to_bigint(cx, v);
        if (b == JS_EXCEPTION)
            return false;
        out->u = jbig_to_u64(as_big(b));
        return true;
    }
    case WT_F32:
        if (!jv_to_num(cx, v, &d))
            return false;
        out->u = 0;
        out->f = (f32)d;
        return true;
    case WT_F64:
        if (!jv_to_num(cx, v, &d))
            return false;
        out->d = d;
        return true;
    case WT_EXTERNREF:
        out->u = v;
        return true;
    case WT_FUNCREF:
        out->u = v;
        if (js_is_null(v) || wasm_func_of(v))
            return true;
        break;
    default:
        break;
    }
    jerr_type(cx, "type incompatibility when transforming from/to JS");
    return false;
}

/**
 * ToJSValue.
 * @param cx (JSContext*)
 * @param type (u8)
 * @param s (const WSlot*)
 * @return (JSValue)
 */
JSValue wasm_to_js(JSContext* cx, u8 type, const WSlot* s) {
    switch (type) {
    case WT_I32:
        return js_int(s->i);
    case WT_I64:
        return jbig_from_i64(cx, s->s);
    case WT_F32:
        return jnum(s->f);
    case WT_F64:
        return jnum(s->d);
    case WT_EXTERNREF:
    case WT_FUNCREF:
        return s->u;
    default:
        return jerr_type(cx, "type incompatibility when transforming from/to JS");
    }
}

/**
 * Turn the results at s into the value a call returns: undefined, the value, or an array.
 * @param cx (JSContext*)
 * @param sig (const WSig*)
 * @param s (const WSlot*)
 * @return (JSValue)
 */
static JSValue results_to_js(JSContext* cx, const WSig* sig, const WSlot* s) {
    if (!sig->nr)
        return JS_UNDEFINED;
    if (sig->nr == 1)
        return wasm_to_js(cx, sig->results[0], s);
    JSObject* a = jo_new_array(cx, sig->nr);
    for (u32 i = 0; i < sig->nr; s += wasm_width(sig->results[i]), i++)
        jo_array_push(cx, a, TRY(wasm_to_js(cx, sig->results[i], s)));
    return vcell(a);
}

/**
 * Can values of the signature cross to JavaScript? v128 and exnref cannot.
 * @param sig (const WSig*)
 * @return (bool)
 */
static bool js_compatible(const WSig* sig) {
    for (u32 i = 0; i < sig->np; i++)
        if (sig->params[i] == WT_V128 || sig->params[i] == WT_EXNREF)
            return false;
    for (u32 i = 0; i < sig->nr; i++)
        if (sig->results[i] == WT_V128 || sig->results[i] == WT_EXNREF)
            return false;
    return true;
}

/**
 * What an exported function does when JavaScript calls it.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue exported_call(JSCall* c) {
    JSContext* cx   = c->cx;
    const WFunc* f  = c->data;
    const WSig* sig = f->sig;
    WState* st      = cx->rt->wasm;
    WSlot* base     = st->top;
    u32 slots       = MAX(sig->pslots, sig->rslots);
    if (!js_compatible(sig))
        return jerr_type(cx, "type incompatibility when transforming from/to JS");
    if (st->stack_end - base < (ptrdiff_t)slots)
        return jerr_range(cx, "Maximum call stack size exceeded");
    memset(base, 0, slots * sizeof *base);
    st->top   = base + slots;
    bool ok   = true;
    WSlot* at = base;
    for (u32 i = 0; ok && i < sig->np; at += wasm_width(sig->params[i]), i++)
        ok = wasm_from_js(cx, js_argn(c, (int)i), sig->params[i], at);
    ok        = ok && wasm_run(cx, f, base);
    JSValue r = ok ? results_to_js(cx, sig, base) : JS_EXCEPTION;
    st->top   = base;
    return r;
}

/**
 * The function object of f; there is one for each function of an instance.
 * @param cx (JSContext*)
 * @param f (WFunc*)
 * @return (JSValue)
 */
JSValue wasm_func_obj(JSContext* cx, WFunc* f) {
    if (f->obj)
        return f->obj;
    char name[16];
    int n  = snprintf(name, sizeof name, "%u", (u32)(f - f->inst->funcs));
    f->obj = js_closure(f->inst->cx, str_n(name, (size_t)n), exported_call, f->sig->np, 0,
                        &f->inst->obj, 1);
    as_native(f->obj)->data = f;
    return f->obj;
}

/**
 * The function behind an exported function object; NULL for any other value.
 * @param v (JSValue)
 * @return (WFunc*)
 */
WFunc* wasm_func_of(JSValue v) {
    return v_class(v, C_NATIVE) && as_native(v)->fn == exported_call ? as_native(v)->data : NULL;
}
