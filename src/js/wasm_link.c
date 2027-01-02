#include "wasm.h"
#include "os.h"

typedef struct WLink {
    JSContext* cx;
    WInst* in;
    const char* who;
    u32 i;
} WLink;

#define LINK_ERR(fmt, ...)                                                                         \
    wasm_throw(l->cx, I_WasmLinkErrorPrototype, "%s: Import #%u \"%.*s\" \"%.*s\": " fmt, l->who,  \
               l->i, (int)MIN(im->module.n, 200), im->module.p, (int)MIN(im->name.n, 200),         \
               im->name.p, ##__VA_ARGS__)

/**
 * Compute a constant expression of a module that has been validated.
 * @param in (WInst*)
 * @param e (Str)
 * @param type (u8)
 * @param out (WSlot[2])
 * @return (void)
 */
static void eval_const(WInst* in, Str e, u8 type, WSlot out[2]) {
    WDec d = {.m = in->mod, .p = (const u8*)e.p, .base = (const u8*)e.p};
    d.end  = d.p + e.n;
    if (setjmp(d.out))
        panic("wasm: constant expression passed validation but not evaluation: %s", d.err);
    wasm_const_expr(&d, in, type, out);
}

/**
 * Link an imported function.
 * @param l (WLink*)
 * @param im (const WImport*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue import_func(WLink* l, const WImport* im, JSValue v) {
    WFunc* f = &l->in->funcs[im->index];
    if (!jv_is_callable(v))
        return LINK_ERR("function import requires a callable");
    const WFunc* w = wasm_func_of(v);
    if (w && w->sig->canon != f->sig->canon)
        return LINK_ERR("imported function does not match the expected type");
    if (w) {
        *f     = *w;
        f->obj = v;
        return v;
    }
    f->host = v;
    return v;
}

/**
 * Do the limits of an object fit those of the import? Throws the LinkError if not.
 * @param l (WLink*)
 * @param im (const WImport*)
 * @param want (const WLimits*)
 * @param has (const WLimits*)
 * @param size (u32)
 * @return (JSValue)
 */
static JSValue check_limits(WLink* l, const WImport* im, const WLimits* want, const WLimits* has,
                            u32 size) {
    const char* kind = im->kind == WK_MEMORY ? "memory" : "table";
    const char* unit = im->kind == WK_MEMORY ? "pages" : "elements";
    if (size < want->min)
        return LINK_ERR("%s import has %u %s which is smaller than the declared initial of %llu",
                        kind, size, unit, (unsigned long long)want->min);
    if (!want->has_max)
        return JS_UNDEFINED;
    if (!has->has_max)
        return LINK_ERR("%s import has no maximum limit, expected at most %llu", kind,
                        (unsigned long long)want->max);
    if (has->max > want->max)
        return LINK_ERR("%s import has a larger maximum size %llu than the module's declared "
                        "maximum %llu",
                        kind, (unsigned long long)has->max, (unsigned long long)want->max);
    return JS_UNDEFINED;
}

/**
 * Link an imported global: a Global object, or a value for an immutable one.
 * @param l (WLink*)
 * @param im (const WImport*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue import_global(WLink* l, const WImport* im, JSValue v) {
    WGlobalType t = l->in->mod->globals[im->index].t;
    WGlobal* g    = wasm_opaque(l->cx, v, WC_GLOBAL);
    if (g) {
        if (g->t.mut != t.mut)
            return LINK_ERR("imported global does not match the expected mutability");
        if (g->t.type != t.type)
            return LINK_ERR("imported global does not match the expected type");
        l->in->globals[im->index] = g;
        return v;
    }
    if (t.mut)
        return LINK_ERR("imported mutable global must be a WebAssembly.Global object");
    bool ok = t.type == WT_I64         ? js_is_bigint(v)
              : t.type == WT_FUNCREF   ? js_is_null(v) || wasm_func_of(v)
              : t.type == WT_EXTERNREF ? true
              : t.type == WT_V128      ? false
                                       : js_is_number(v);
    if (!ok || t.type == WT_EXNREF)
        return LINK_ERR("global import must be a %s", t.type == WT_I64 ? "BigInt"
                                                      : wasm_is_ref(t.type)
                                                          ? "valid Wasm reference"
                                                          : "number, valid Wasm reference, or "
                                                            "WebAssembly.Global object");
    g                         = wasm_global_new(l->cx, t);
    l->in->globals[im->index] = g;
    return wasm_from_js(l->cx, v, t.type, g->v) ? v : JS_EXCEPTION;
}

/**
 * Link one import to the value found for it.
 * @param l (WLink*)
 * @param im (const WImport*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue link_import(WLink* l, const WImport* im, JSValue v) {
    WInst* in = l->in;
    switch (im->kind) {
    case WK_FUNC:
        return import_func(l, im, v);
    case WK_GLOBAL:
        return import_global(l, im, v);
    case WK_TABLE: {
        WTable* t = wasm_opaque(l->cx, v, WC_TABLE);
        if (!t)
            return LINK_ERR("table import requires a WebAssembly.Table");
        if (t->type != in->mod->tables[im->index].type)
            return LINK_ERR("imported table does not match the expected type");
        in->tables[im->index] = t;
        return check_limits(l, im, &in->mod->tables[im->index].lim, &t->lim, t->n);
    }
    case WK_MEMORY: {
        WMemory* m = wasm_opaque(l->cx, v, WC_MEMORY);
        if (!m)
            return LINK_ERR("memory import must be a WebAssembly.Memory object");
        if (!m->shared != !in->mod->mems[im->index].shared)
            return LINK_ERR("mismatch in shared state of memory, declared = %d, imported = %d",
                            in->mod->mems[im->index].shared, m->shared != NULL);
        if (m->lim.is64 != in->mod->mems[im->index].is64)
            return LINK_ERR("mismatch in address type of memory");
        in->mems[im->index] = m;
        return check_limits(l, im, &in->mod->mems[im->index], &m->lim,
                            (u32)(wasm_memory_len(m) / WPAGE));
    }
    default: {
        WTag* t = wasm_opaque(l->cx, v, WC_TAG);
        if (!t)
            return LINK_ERR("tag import requires a WebAssembly.Tag");
        const WSig* want = in->mod->tags[im->index];
        if (t->sig->np != want->np || (want->np && memcmp(t->sig->params, want->params, want->np)))
            return LINK_ERR("imported tag does not match the expected type");
        in->tags[im->index] = t;
        return v;
    }
    }
}

/**
 * Look up and link all imports.
 * @param l (WLink*)
 * @param imports (JSValue)
 * @return (JSValue)
 */
static JSValue link_imports(WLink* l, JSValue imports) {
    const WModule* m = l->in->mod;
    JSContext* cx    = l->cx;
    for (u32 i = 0; i < m->nimports; i++) {
        const WImport* im = &m->imports[i];
        l->i              = i;
        JSValue mod       = TRY(js_get(cx, imports, im->module));
        if (!v_obj(mod))
            return jerr_type(cx, "%s: Import #%u \"%.*s\": module is not an object or function",
                             l->who, i, (int)MIN(im->module.n, 200), im->module.p);
        JSValue v = TRY(js_get(cx, mod, im->name));
        TRY(link_import(l, im, v));
    }
    return JS_UNDEFINED;
}

/**
 * Make the memories, tables, globals and tags that the module defines.
 * @param cx (JSContext*)
 * @param in (WInst*)
 * @return (bool)
 */
static bool define_own(JSContext* cx, WInst* in) {
    const WModule* m = in->mod;
    WSlot v[2];
    for (u32 i = m->itags; i < m->ntags; i++)
        in->tags[i] = wasm_tag_new(cx, m->tags[i], in->mod_obj, NULL, 0);
    for (u32 i = m->imems; i < m->nmems; i++)
        if (!(in->mems[i] = wasm_memory_new(cx, m->mems[i])))
            return false;
    for (u32 i = m->iglobals; i < m->nglobals; i++) {
        WGlobal* g     = wasm_global_new(cx, m->globals[i].t);
        in->globals[i] = g;
        eval_const(in, m->globals[i].init, g->t.type, v);
        memcpy(g->v, v, sizeof v);
    }
    for (u32 i = m->itables; i < m->ntables; i++) {
        v[0].u = JS_NULL;
        if (m->tables[i].init.p)
            eval_const(in, m->tables[i].init, m->tables[i].type, v);
        if (!(in->tables[i] = wasm_table_new(cx, m->tables[i].type, m->tables[i].lim, v[0].u)))
            return false;
    }
    return true;
}

/**
 * table.init: copy elements of a segment into a table. false with *trap set when out of bounds.
 * @param cx (JSContext*)
 * @param in (WInst*)
 * @param table (u32)
 * @param seg (u32)
 * @param dst (u32)
 * @param src (u32)
 * @param n (u32)
 * @param trap (const char**)
 * @return (bool)
 */
bool wasm_table_init(JSContext* cx, WInst* in, u32 table, u32 seg, u32 dst, u32 src, u32 n,
                     const char** trap) {
    WTable* t      = in->tables[table];
    const WElem* e = &in->mod->elems[seg];
    if ((u64)dst + n > t->n) {
        *trap = "table index is out of bounds";
        return false;
    }
    if ((u64)src + n > in->nelems[seg]) {
        *trap = "element segment out of bounds";
        return false;
    }
    for (u32 i = 0; i < n; i++) {
        if (e->funcs) {
            WFunc* f        = &in->funcs[e->funcs[src + i]];
            t->e[dst + i].v = f->obj;
            t->e[dst + i].f = f;
            continue;
        }
        WSlot v[2];
        eval_const(in, e->exprs[src + i], e->type, v);
        wasm_table_put(t, dst + i, v[0].u);
    }
    return true;
}

/**
 * memory.init: copy bytes of a segment into the memory. false with *trap set when out of bounds.
 * @param in (WInst*)
 * @param mem (u32)
 * @param seg (u32)
 * @param dst (u64)
 * @param src (u32)
 * @param n (u32)
 * @param trap (const char**)
 * @return (bool)
 */
bool wasm_data_init(WInst* in, u32 mem, u32 seg, u64 dst, u32 src, u32 n, const char** trap) {
    WMemory* m = in->mems[mem];
    u64 len    = wasm_memory_len(m);
    if (n > len || dst > len - n || (u64)src + n > in->ndatas[seg]) {
        *trap = "memory access out of bounds";
        return false;
    }
    if (n)
        memcpy(m->base + dst, in->mod->datas[seg].bytes.p + src, n);
    return true;
}

/**
 * Apply the active segments, in order; the first that does not fit throws.
 * @param l (WLink*)
 * @return (bool)
 */
static bool apply_segments(WLink* l) {
    WInst* in        = l->in;
    const WModule* m = in->mod;
    const char* trap = NULL;
    WSlot v[2];
    for (u32 i = 0; i < m->nelems; i++) {
        const WElem* e = &m->elems[i];
        if (e->mode == WSEG_ACTIVE) {
            eval_const(in, e->offset, WT_I32, v);
            if (!wasm_table_init(l->cx, in, e->table, i, v[0].w, 0, e->n, &trap)) {
                wasm_throw(l->cx, I_WasmRuntimeErrorPrototype, "%s: table initializer %u: %s",
                           l->who, i, trap);
                return false;
            }
        }
        if (e->mode != WSEG_PASSIVE)
            in->nelems[i] = 0;
    }
    for (u32 i = 0; i < m->ndatas; i++) {
        const WData* s = &m->datas[i];
        if (s->mode != WSEG_ACTIVE)
            continue;
        bool is64 = m->mems[s->mem].is64;
        eval_const(in, s->offset, is64 ? WT_I64 : WT_I32, v);
        u64 at = is64 ? v[0].u : v[0].w;
        if (!wasm_data_init(in, s->mem, i, at, 0, (u32)s->bytes.n, &trap)) {
            wasm_throw(l->cx, I_WasmRuntimeErrorPrototype,
                       "%s: data segment %u is out of bounds (offset %llu + size %zu > "
                       "memory_size %llu)",
                       l->who, i, (unsigned long long)at, s->bytes.n,
                       (unsigned long long)in->mems[s->mem]->len);
            return false;
        }
        in->ndatas[i] = 0;
    }
    return true;
}

/**
 * Make the frozen object with the exports.
 * @param cx (JSContext*)
 * @param in (WInst*)
 * @return (JSValue)
 */
static JSValue make_exports(JSContext* cx, WInst* in) {
    const WModule* m = in->mod;
    JSValue obj      = js_object_proto(cx, JS_NULL);
    in->exports      = obj;
    for (u32 i = 0; i < m->nexports; i++) {
        const WExport* e = &m->exports[i];
        JSValue v;
        switch (e->kind) {
        case WK_FUNC:
            v = wasm_func_obj(cx, &in->funcs[e->index]);
            break;
        case WK_TABLE:
            v = in->tables[e->index]->obj;
            break;
        case WK_MEMORY:
            v = in->mems[e->index]->obj;
            break;
        case WK_GLOBAL:
            v = in->globals[e->index]->obj;
            break;
        default:
            v = in->tags[e->index]->obj;
            break;
        }
        if (!js_define(cx, obj, e->name, v, JS_ENUMERABLE))
            return JS_EXCEPTION;
    }
    return jo_set_integrity(cx, as_obj(obj), true) < 0 ? JS_EXCEPTION : obj;
}

/**
 * Give the runtime a WebAssembly stack.
 * @param cx (JSContext*)
 * @return (bool)
 */
static bool need_stack(JSContext* cx) {
    WState* st = wasm_state(cx->rt);
    if (st->stack)
        return true;
    void* p = os_mem_reserve(WSTACK_BYTES + WPAGE);
    if (!p || !os_mem_commit(p, WSTACK_BYTES)) {
        if (p)
            os_mem_free(p, WSTACK_BYTES + WPAGE);
        jerr_range(cx, "WebAssembly.Instance(): Out of memory");
        return false;
    }
    st->stack = st->top = p;
    st->stack_end       = st->stack + WSTACK_SLOTS;
    st->frames          = xcalloc(WMAX_FRAMES, sizeof *st->frames);
    return true;
}

/**
 * Make an empty instance of a module with its object.
 * @param cx (JSContext*)
 * @param mod_obj (JSValue)
 * @param proto (JSValue)
 * @return (WInst*)
 */
static WInst* new_instance(JSContext* cx, JSValue mod_obj, JSValue proto) {
    WModule* m = wasm_opaque(cx, mod_obj, WC_MODULE);
    WInst* in  = xcalloc(1, sizeof *in + (m->nglobals + m->ntables + 1) * sizeof(void*));
    wasm_module_ref(m);
    in->cx      = cx;
    in->mod     = m;
    in->mod_obj = mod_obj;
    in->exports = JS_UNDEFINED;
    in->funcs   = xcalloc(m->nfuncs + 1, sizeof *in->funcs);
    in->mems    = xcalloc(m->nmems + 1, sizeof *in->mems);
    in->globals = in->g;
    in->tables  = (WTable**)(void*)(in->g + m->nglobals);
    in->st      = cx->rt->wasm;
    in->tags    = xcalloc(m->ntags + 1, sizeof *in->tags);
    in->nelems  = xcalloc(m->nelems + 1, sizeof *in->nelems);
    in->ndatas  = xcalloc(m->ndatas + 1, sizeof *in->ndatas);
    for (u32 i = 0; i < m->nfuncs; i++) {
        in->funcs[i].inst = in;
        in->funcs[i].sig  = m->funcs[i];
        if (i >= m->ifuncs)
            in->funcs[i].code = &m->codes[i - m->ifuncs];
    }
    for (u32 i = 0; i < m->nelems; i++)
        in->nelems[i] = m->elems[i].n;
    for (u32 i = 0; i < m->ndatas; i++)
        in->ndatas[i] = (u32)m->datas[i].bytes.n;
    in->obj = wasm_object(cx, WC_INSTANCE, in, proto);
    js_note_native(cx->rt, in);
    return in;
}

/**
 * Instantiate a module: link, fill tables and memory, run the start function.
 * @param cx (JSContext*)
 * @param mod_obj (JSValue)
 * @param imports (JSValue)
 * @param who (const char*)
 * @param proto (JSValue)
 * @return (JSValue)
 */
JSValue wasm_instantiate(JSContext* cx, JSValue mod_obj, JSValue imports, const char* who,
                         JSValue proto) {
    const WModule* m = wasm_opaque(cx, mod_obj, WC_MODULE);
    if (!js_is_undefined(imports) && !v_obj(imports))
        return jerr_type(cx, "%s: Argument 1 must be an object", who);
    if (m->nimports && js_is_undefined(imports))
        return jerr_type(cx, "%s: Imports argument must be present and must be an object", who);
    if (!need_stack(cx))
        return JS_EXCEPTION;
    WInst* in = new_instance(cx, mod_obj, proto);
    WLink l   = {.cx = cx, .in = in, .who = who};
    TRY(link_imports(&l, imports));
    if (!define_own(cx, in))
        return JS_EXCEPTION;
    if (m->nmems) {
        in->mem0 = in->mems[0];
        in->mem  = in->mem0->base;
    }
    wasm_native_link(in);
    TRY(make_exports(cx, in));
    if (!apply_segments(&l))
        return JS_EXCEPTION;
    if (m->has_start && !wasm_run(cx, &in->funcs[m->start], cx->rt->wasm->top))
        return JS_EXCEPTION;
    return in->obj;
}
