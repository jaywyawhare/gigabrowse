#include "builtin.h"
#include "wasm.h"

static const char* const g_class_names[] = {
    "WebAssembly.Module", "WebAssembly.Instance", "WebAssembly.Memory",   "WebAssembly.Table",
    "WebAssembly.Global", "WebAssembly.Tag",      "WebAssembly.Exception"};

/**
 * The payload of `this`; NULL with a TypeError when it is not of class wc.
 * @param c (JSCall*)
 * @param wc (int)
 * @return (void*)
 */
static void* this_of(JSCall* c, int wc) {
    void* p = wasm_opaque(c->cx, c->this_val, wc);
    if (!p)
        jerr_type(c->cx, "Receiver is not a %s", g_class_names[wc]);
    return p;
}

/**
 * Prototype for the object a constructor makes; an exception when it was called without new.
 * @param c (JSCall*)
 * @param wc (int)
 * @param slot (Intrinsic)
 * @return (JSValue)
 */
static JSValue ctor_proto(JSCall* c, int wc, Intrinsic slot) {
    if (js_is_undefined(c->new_target))
        return jerr_type(c->cx, "%s(): %s must be invoked with 'new'", g_class_names[wc],
                         g_class_names[wc]);
    return jo_create_from_ctor(c->cx, c->new_target, slot);
}

/**
 * Give obj the prototype that new.target asks for.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param proto (JSValue)
 * @return (JSValue)
 */
static JSValue with_proto(JSContext* cx, JSValue obj, JSValue proto) {
    return jo_proto(as_obj(obj)) == proto || js_set_proto(cx, obj, proto) ? obj : JS_EXCEPTION;
}

/**
 * The bytes of a BufferSource argument; false with a TypeError.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param who (const char*)
 * @param out (Str*)
 * @return (bool)
 */
static bool source_bytes(JSContext* cx, JSValue v, const char* who, Str* out) {
    u8* p;
    size_t n;
    JSArrayType t;
    bool view;
    if (!js_buffer_bytes(v, &p, &n, &t, &view)) {
        jerr_type(cx, "%s: Argument 0 must be a buffer source", who);
        return false;
    }
    *out = str_n((const char*)p, n);
    return true;
}

/**
 * Compile bytes into a Module object; a CompileError when they are not a valid module.
 * @param cx (JSContext*)
 * @param bytes (Str)
 * @param who (const char*)
 * @param proto (JSValue)
 * @return (JSValue)
 */
static JSValue compile(JSContext* cx, Str bytes, const char* who, JSValue proto) {
    char err[320];
    WModule* m = wasm_module_new((const u8*)bytes.p, bytes.n, err, sizeof err);
    if (!m)
        return wasm_throw(cx, I_WasmCompileErrorPrototype, "%s: %s", who, err);
    gc_external(cx->rt, (ptrdiff_t)WMODULE_COST(m->nbytes));
    return wasm_object(cx, WC_MODULE, m, proto);
}

/**
 * new WebAssembly.Module(bytes).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue module_ctor(JSCall* c) {
    JSValue proto = TRY(ctor_proto(c, WC_MODULE, I_WasmModulePrototype));
    Str b;
    if (!source_bytes(c->cx, ARG(0), "WebAssembly.Module()", &b))
        return JS_EXCEPTION;
    return compile(c->cx, b, "WebAssembly.Module()", proto);
}

/**
 * The Module argument of the static methods; NULL with a TypeError.
 * @param c (JSCall*)
 * @param who (const char*)
 * @return (WModule*)
 */
static WModule* module_arg(JSCall* c, const char* who) {
    WModule* m = wasm_opaque(c->cx, ARG(0), WC_MODULE);
    if (!m)
        jerr_type(c->cx, "%s: Argument 0 must be a WebAssembly.Module", who);
    return m;
}

/**
 * WebAssembly.Module.exports and imports (magic 1): an array of descriptors.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue module_describe(JSCall* c) {
    static const char* const kinds[] = {"function", "table", "memory", "global", "tag"};
    JSContext* cx                    = c->cx;
    const WModule* m =
        module_arg(c, c->magic ? "WebAssembly.Module.imports()" : "WebAssembly.Module.exports()");
    if (!m)
        return JS_EXCEPTION;
    JSValue out = js_array(cx, NULL, 0);
    for (u32 i = 0; i < (c->magic ? m->nimports : m->nexports); i++) {
        JSValue o = js_object(cx);
        u8 kind   = c->magic ? m->imports[i].kind : m->exports[i].kind;
        if (c->magic)
            js_define(cx, o, S("module"), js_string(cx, m->imports[i].module), JS_WEC);
        js_define(cx, o, S("name"),
                  js_string(cx, c->magic ? m->imports[i].name : m->exports[i].name), JS_WEC);
        js_define(cx, o, S("kind"), js_string(cx, str_c(kinds[kind])), JS_WEC);
        js_array_push(cx, out, o);
    }
    return out;
}

/**
 * WebAssembly.Module.customSections(module, name).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue module_custom(JSCall* c) {
    static const char* const who = "WebAssembly.Module.customSections()";
    JSContext* cx                = c->cx;
    const WModule* m             = module_arg(c, who);
    if (!m)
        return JS_EXCEPTION;
    if (js_is_undefined(ARG(1)))
        return jerr_type(cx, "%s: Argument 1 is required", who);
    Arena a  = {0};
    Str name = js_to_str(cx, ARG(1), &a);
    if (!name.p && cx->rt->has_exc) {
        arena_free(&a);
        return JS_EXCEPTION;
    }
    JSValue out = js_array(cx, NULL, 0);
    for (u32 i = 0; i < m->ncustoms; i++)
        if (str_eq(m->customs[i].name, name))
            js_array_push(cx, out,
                          js_arraybuffer(cx, m->customs[i].bytes.p, m->customs[i].bytes.n));
    arena_free(&a);
    return out;
}

/**
 * new WebAssembly.Instance(module, imports).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue instance_ctor(JSCall* c) {
    JSValue proto = TRY(ctor_proto(c, WC_INSTANCE, I_WasmInstancePrototype));
    if (!module_arg(c, "WebAssembly.Instance()"))
        return JS_EXCEPTION;
    return wasm_instantiate(c->cx, ARG(0), ARG(1), "WebAssembly.Instance()", proto);
}

/**
 * WebAssembly.Instance.prototype.exports.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue instance_exports(JSCall* c) {
    const WInst* in = this_of(c, WC_INSTANCE);
    return in ? in->exports : JS_EXCEPTION;
}

/**
 * [EnforceRange] unsigned long, at most hi.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param what (const char*)
 * @param hi (f64)
 * @param out (u32*)
 * @return (bool)
 */
static bool enforce_u32(JSContext* cx, JSValue v, const char* what, f64 hi, u32* out) {
    f64 d;
    if (!jv_to_num(cx, v, &d))
        return false;
    const char* bad = NULL;
    if (d != d || isinf(d))
        bad = "must be convertible to a valid number";
    d = trunc(d);
    if (!bad && d < 0)
        bad = "is below the lower bound";
    if (!bad && d > UINT32_MAX)
        bad = "is above the upper bound";
    if (!bad && d > hi) {
        jerr_range(cx, "%s: value %.17g is above the upper bound %.17g", what, d, hi);
        return false;
    }
    if (bad) {
        jerr_type(cx, "%s: value %.17g %s", what, d, bad);
        return false;
    }
    *out = (u32)d;
    return true;
}

/**
 * Read initial, minimum and maximum of a memory or table descriptor.
 * @param cx (JSContext*)
 * @param desc (JSValue)
 * @param who (const char*)
 * @param cap (u32)
 * @param out (WLimits*)
 * @return (bool)
 */
static bool read_limits(JSContext* cx, JSValue desc, const char* who, u32 cap, WLimits* out) {
    static const char* const names[] = {"initial", "maximum", "minimum"};
    JSValue v[3];
    u32 n[3];
    char what[80];
    for (int i = 0; i < 3; i++) {
        v[i] = js_get(cx, desc, str_c(names[i]));
        if (v[i] == JS_EXCEPTION)
            return false;
        snprintf(what, sizeof what, "%s: Property '%s'", who, names[i]);
        if (!js_is_undefined(v[i]) &&
            !enforce_u32(cx, v[i], what, i == 1 ? UINT32_MAX : cap, &n[i]))
            return false;
    }
    bool initial = !js_is_undefined(v[0]), minimum = !js_is_undefined(v[2]);
    if (initial == minimum) {
        jerr_type(cx,
                  initial ? "%s: The properties 'initial' and 'minimum' are not allowed at the "
                            "same time"
                          : "%s: Property 'initial' is required",
                  who);
        return false;
    }
    out->min     = initial ? n[0] : n[2];
    out->has_max = !js_is_undefined(v[1]);
    out->max     = out->has_max ? n[1] : UINT32_MAX;
    if (out->max < out->min) {
        jerr_range(cx, "%s: Property 'maximum': value %llu is below the lower bound %llu", who,
                   (unsigned long long)out->max, (unsigned long long)out->min);
        return false;
    }
    return true;
}

/**
 * Read the address property of a memory descriptor, "i32" or "i64".
 * @param cx (JSContext*)
 * @param desc (JSValue)
 * @param who (const char*)
 * @param is64 (bool*)
 * @return (bool)
 */
static bool address_type(JSContext* cx, JSValue desc, const char* who, bool* is64) {
    JSValue v = js_get(cx, desc, S("address"));
    *is64     = false;
    if (v == JS_EXCEPTION)
        return false;
    if (js_is_undefined(v))
        return true;
    Arena a = {0};
    Str s   = js_to_str(cx, v, &a);
    *is64   = str_eq(s, S("i64"));
    bool ok = *is64 || str_eq(s, S("i32"));
    arena_free(&a);
    if (!ok)
        jerr_type(cx, "%s: Property 'address' must be 'i32' or 'i64'", who);
    return ok;
}

/**
 * A number of pages of a 64-bit memory, which comes as a BigInt.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param what (const char*)
 * @param out (u64*)
 * @return (bool)
 */
static bool pages64(JSContext* cx, JSValue v, const char* what, u64* out) {
    WSlot s;
    if (!wasm_from_js(cx, v, WT_I64, &s))
        return false;
    if (s.u > WMAX_PAGES64) {
        jerr_type(cx, "%s must be in the range of pages", what);
        return false;
    }
    *out = s.u;
    return true;
}

/**
 * read_limits for a 64-bit memory.
 * @param cx (JSContext*)
 * @param desc (JSValue)
 * @param who (const char*)
 * @param out (WLimits*)
 * @return (bool)
 */
static bool read_limits64(JSContext* cx, JSValue desc, const char* who, WLimits* out) {
    JSValue initial = js_get(cx, desc, S("initial"));
    JSValue maximum = initial == JS_EXCEPTION ? initial : js_get(cx, desc, S("maximum"));
    if (maximum == JS_EXCEPTION)
        return false;
    if (js_is_undefined(initial)) {
        jerr_type(cx, "%s: Property 'initial' is required", who);
        return false;
    }
    out->has_max = !js_is_undefined(maximum);
    out->max     = UINT32_MAX;
    if (!pages64(cx, initial, "'initial'", &out->min) ||
        (out->has_max && !pages64(cx, maximum, "'maximum'", &out->max)))
        return false;
    if (out->max < out->min) {
        jerr_range(cx, "%s: Property 'maximum' is below the lower bound", who);
        return false;
    }
    return true;
}

/**
 * The argument of Memory.prototype.grow, a BigInt for a 64-bit memory.
 * @param cx (JSContext*)
 * @param m (const WMemory*)
 * @param v (JSValue)
 * @param n (u32*)
 * @return (bool)
 */
static bool grow_argument(JSContext* cx, const WMemory* m, JSValue v, u32* n) {
    static const char* const what = "WebAssembly.Memory.grow(): Argument 0";
    if (!m->lim.is64)
        return enforce_u32(cx, v, what, UINT32_MAX, n);
    u64 pages;
    if (!pages64(cx, v, what, &pages))
        return false;
    *n = (u32)MIN(pages, UINT32_MAX);
    return true;
}

/**
 * new WebAssembly.Memory(descriptor).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue memory_ctor(JSCall* c) {
    static const char* const who = "WebAssembly.Memory()";
    JSContext* cx                = c->cx;
    JSValue proto                = TRY(ctor_proto(c, WC_MEMORY, I_WasmMemoryPrototype));
    WLimits lim                  = {0};
    if (!v_obj(ARG(0)))
        return jerr_type(cx, "%s: Argument 0 must be a memory descriptor", who);
    if (!address_type(cx, ARG(0), who, &lim.is64) ||
        !(lim.is64 ? read_limits64(cx, ARG(0), who, &lim)
                   : read_limits(cx, ARG(0), who, WMAX_PAGES, &lim)))
        return JS_EXCEPTION;
    bool shared = js_to_bool(cx, TRY(js_get(cx, ARG(0), S("shared"))));
    if (shared && !lim.has_max)
        return jerr_type(cx, "%s: If shared is true, maximum property should be specified.", who);
    lim.shared = shared;
    WMemory* m = wasm_memory_new(cx, lim);
    return m ? with_proto(cx, m->obj, proto) : JS_EXCEPTION;
}

/**
 * WebAssembly.Memory.prototype.buffer.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue memory_buffer(JSCall* c) {
    WMemory* m = this_of(c, WC_MEMORY);
    return m ? wasm_memory_buffer(c->cx, m) : JS_EXCEPTION;
}

/**
 * WebAssembly.Memory.prototype.toFixedLengthBuffer and toResizableBuffer (magic 1).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue memory_to_buffer(JSCall* c) {
    WMemory* m = this_of(c, WC_MEMORY);
    if (m && c->magic && !m->lim.has_max)
        return jerr_type(c->cx,
                         "WebAssembly.Memory.toResizableBuffer(): Memory must have a maximum");
    return m ? wasm_memory_view(c->cx, m, c->magic) : JS_EXCEPTION;
}

/**
 * WebAssembly.Memory.prototype.grow(delta).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue memory_grow(JSCall* c) {
    WMemory* m = this_of(c, WC_MEMORY);
    u32 n;
    if (!m || !grow_argument(c->cx, m, ARG(0), &n))
        return JS_EXCEPTION;
    i64 old = wasm_memory_grow(c->cx, m, n);
    if (old < 0)
        return jerr_range(c->cx, n > m->max - wasm_memory_len(m) / WPAGE
                                     ? "WebAssembly.Memory.grow(): Maximum memory size exceeded"
                                     : "WebAssembly.Memory.grow(): Unable to grow instance memory");
    if (m->lim.is64) {
        const WSlot s = {.s = old};
        return wasm_to_js(c->cx, WT_I64, &s);
    }
    return js_int((i32)old);
}

/**
 * The reference type that a descriptor names, "anyfunc" or "externref"; 0 with a TypeError.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @return (u8)
 */
static u8 table_kind(JSContext* cx, JSValue v) {
    v = js_to_string(cx, v);
    if (v == JS_EXCEPTION)
        return 0;
    if (jv_same_value(v, CSTR("anyfunc")))
        return WT_FUNCREF;
    if (jv_same_value(v, CSTR("externref")))
        return WT_EXTERNREF;
    jerr_type(cx, "WebAssembly.Table(): Descriptor property 'element' must be a WebAssembly "
                  "reference type");
    return 0;
}

/**
 * Convert a value for a table or global that may be missing: null, or undefined in externref.
 * @param c (JSCall*)
 * @param i (int)
 * @param type (u8)
 * @param who (const char*)
 * @param out (WSlot*)
 * @return (bool)
 */
static bool ref_arg(JSCall* c, int i, u8 type, const char* who, WSlot* out) {
    JSValue v = ARG(i);
    if (i >= c->argc && type == WT_FUNCREF)
        v = JS_NULL;
    if (type == WT_FUNCREF && !js_is_null(v) && !wasm_func_of(v)) {
        jerr_type(c->cx,
                  "%s: Argument %d is invalid for table: function-typed object must be null (if "
                  "nullable) or a Wasm function object",
                  who, i);
        return false;
    }
    return wasm_from_js(c->cx, v, type, out);
}

/**
 * new WebAssembly.Table(descriptor, value).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue table_ctor(JSCall* c) {
    static const char* const who = "WebAssembly.Table()";
    JSContext* cx                = c->cx;
    JSValue proto                = TRY(ctor_proto(c, WC_TABLE, I_WasmTablePrototype));
    WLimits lim                  = {0};
    WSlot init;
    if (!v_obj(ARG(0)))
        return jerr_type(cx, "%s: Argument 0 must be a table descriptor", who);
    u8 type = table_kind(cx, TRY(js_get(cx, ARG(0), S("element"))));
    if (!type || !read_limits(cx, ARG(0), who, WMAX_TABLE, &lim) ||
        !ref_arg(c, 1, type, who, &init))
        return JS_EXCEPTION;
    WTable* t = wasm_table_new(cx, type, lim, init.u);
    return t ? with_proto(cx, t->obj, proto) : JS_EXCEPTION;
}

/**
 * WebAssembly.Table.prototype.length.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue table_length(JSCall* c) {
    const WTable* t = this_of(c, WC_TABLE);
    return t ? js_int((i32)t->n) : JS_EXCEPTION;
}

/**
 * WebAssembly.Table.prototype.get(index) and set(index, value) (magic 1).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue table_access(JSCall* c) {
    const char* who = c->magic ? "WebAssembly.Table.set()" : "WebAssembly.Table.get()";
    WTable* t       = this_of(c, WC_TABLE);
    char what[64];
    u32 i;
    WSlot v;
    snprintf(what, sizeof what, "%s: Argument 0", who);
    if (!t || !enforce_u32(c->cx, ARG(0), what, UINT32_MAX, &i))
        return JS_EXCEPTION;
    if (i >= t->n)
        return jerr_range(c->cx, "%s: invalid address %u in %s table of size %u", who, i,
                          wasm_type_name(t->type), t->n);
    if (!c->magic)
        return wasm_table_get(c->cx, t, i);
    if (!ref_arg(c, 1, t->type, who, &v))
        return JS_EXCEPTION;
    wasm_table_put(t, i, v.u);
    return JS_UNDEFINED;
}

/**
 * WebAssembly.Table.prototype.grow(delta, value).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue table_grow(JSCall* c) {
    static const char* const who = "WebAssembly.Table.grow()";
    WTable* t                    = this_of(c, WC_TABLE);
    u32 n;
    WSlot v;
    if (!t || !enforce_u32(c->cx, ARG(0), "WebAssembly.Table.grow(): Argument 0", UINT32_MAX, &n) ||
        !ref_arg(c, 1, t->type, who, &v))
        return JS_EXCEPTION;
    i64 old = wasm_table_grow(c->cx, t, n, v.u);
    if (old < 0)
        return jerr_range(c->cx, "%s: failed to grow table by %u", who, n);
    return js_int((i32)old);
}

/**
 * The value type with a name of the JavaScript API; 0 when there is none, or an exception.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param who (const char*)
 * @return (u8)
 */
static u8 value_type(JSContext* cx, JSValue v, const char* who) {
    static const struct {
        const char* name;
        u8 type;
    } types[] = {{"i32", WT_I32},
                 {"i64", WT_I64},
                 {"f32", WT_F32},
                 {"f64", WT_F64},
                 {"externref", WT_EXTERNREF},
                 {"anyfunc", WT_FUNCREF},
                 {"v128", WT_V128}};

    v = js_to_string(cx, v);
    if (v == JS_EXCEPTION)
        return 0;
    for (size_t i = 0; i < ARRAY_LEN(types); i++)
        if (jv_same_value(v, CSTR(types[i].name)))
            return types[i].type;
    jerr_type(cx, "%s: %s must be a WebAssembly type", who,
              strstr(who, "Tag") ? "Argument 0 parameter type" : "Descriptor property 'value'");
    return 0;
}

/**
 * new WebAssembly.Global(descriptor, value).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue global_ctor(JSCall* c) {
    static const char* const who = "WebAssembly.Global()";
    JSContext* cx                = c->cx;
    JSValue proto                = TRY(ctor_proto(c, WC_GLOBAL, I_WasmGlobalPrototype));
    if (!v_obj(ARG(0)))
        return jerr_type(cx, "%s: Argument 0 must be a global descriptor", who);
    bool mut = js_to_bool(cx, TRY(js_get(cx, ARG(0), S("mutable"))));
    u8 type  = value_type(cx, TRY(js_get(cx, ARG(0), S("value"))), who);
    if (!type)
        return JS_EXCEPTION;
    WSlot v      = {0};
    JSValue init = ARG(1);
    if (type == WT_V128)
        return jerr_type(cx, "%s: v128 globals cannot be made by script", who);
    if (type == WT_FUNCREF && js_is_undefined(init))
        init = JS_NULL;
    if ((!js_is_undefined(init) || type == WT_EXTERNREF) && !wasm_from_js(cx, init, type, &v))
        return JS_EXCEPTION;
    WGlobal* g = wasm_global_new(cx, (WGlobalType){type, mut});
    g->v[0]    = v;
    return with_proto(cx, g->obj, proto);
}

/**
 * WebAssembly.Global.prototype.value and valueOf.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue global_get(JSCall* c) {
    const WGlobal* g = this_of(c, WC_GLOBAL);
    return g ? wasm_to_js(c->cx, g->t.type, g->v) : JS_EXCEPTION;
}

/**
 * Setter of WebAssembly.Global.prototype.value.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue global_set(JSCall* c) {
    WGlobal* g = this_of(c, WC_GLOBAL);
    WSlot v    = {0};
    if (!g)
        return JS_EXCEPTION;
    if (!g->t.mut)
        return jerr_type(
            c->cx, "set WebAssembly.Global.value: Can't set the value of an immutable global.");
    if (!wasm_from_js(c->cx, ARG(0), g->t.type, &v))
        return JS_EXCEPTION;
    g->v[0] = v;
    return JS_UNDEFINED;
}

/**
 * new WebAssembly.Tag(descriptor).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue tag_ctor(JSCall* c) {
    static const char* const who = "WebAssembly.Tag()";
    JSContext* cx                = c->cx;
    JSValue proto                = TRY(ctor_proto(c, WC_TAG, I_WasmTagPrototype));
    if (!v_obj(ARG(0)))
        return jerr_type(cx, "%s: Argument 0 must be a tag type", who);
    JSValue params = TRY(js_get(cx, ARG(0), S("parameters")));
    JList l        = {0};
    if (!v_obj(params))
        return jerr_type(cx, "%s: Argument 0 must be a tag type with 'parameters'", who);
    if (!iter_to_list(cx, params, &l))
        return JS_EXCEPTION;
    if (l.n > WMAX_ARITY)
        return jerr_type(cx, "%s: Argument 0 contains too many parameters", who);
    u8 types[WMAX_ARITY];
    for (u32 i = 0; i < l.n; i++)
        if (!(types[i] = value_type(cx, l.a->v[i], who)))
            return JS_EXCEPTION;
    return with_proto(cx, wasm_tag_new(cx, NULL, JS_EMPTY, types, l.n)->obj, proto);
}

/**
 * new WebAssembly.Exception(tag, payload).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue exception_ctor(JSCall* c) {
    static const char* const who = "WebAssembly.Exception()";
    JSContext* cx                = c->cx;
    JSValue proto                = TRY(ctor_proto(c, WC_EXCEPTION, I_WasmExceptionPrototype));
    WTag* tag                    = wasm_opaque(cx, ARG(0), WC_TAG);
    if (!tag)
        return jerr_type(cx, "%s: Argument 0 must be a WebAssembly tag", who);
    if (tag->is_js)
        return jerr_type(cx, "%s: Argument 0 cannot be WebAssembly.JSTag", who);
    JList l = {0};
    if (!v_obj(ARG(1)))
        return jerr_type(cx, "%s: Argument 1 must be iterable", who);
    if (!iter_to_list(cx, ARG(1), &l))
        return JS_EXCEPTION;
    if (l.n != tag->sig->np)
        return jerr_type(cx, "%s: Number of exception values does not match signature length", who);
    WExn* e   = wasm_exn_new(cx, tag);
    WSlot* at = e->v;
    for (u32 i = 0; i < l.n; at += wasm_width(tag->sig->params[i]), i++)
        if (!wasm_from_js(cx, l.a->v[i], tag->sig->params[i], at))
            return JS_EXCEPTION;
    return with_proto(cx, e->obj, proto);
}

/**
 * WebAssembly.Exception.prototype.is(tag) and getArg(tag, index) (magic 1).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue exception_query(JSCall* c) {
    static const char* const who = "WebAssembly.Exception.getArg()";
    const WExn* e                = this_of(c, WC_EXCEPTION);
    if (!e)
        return JS_EXCEPTION;
    const WTag* tag = wasm_opaque(c->cx, ARG(0), WC_TAG);
    if (!tag)
        return jerr_type(c->cx, "%s: Argument 0 must be a WebAssembly tag",
                         c->magic ? who : "WebAssembly.Exception.is()");
    if (!c->magic)
        return js_bool(tag == e->tag);
    u32 i;
    if (!enforce_u32(c->cx, ARG(1), "WebAssembly.Exception.getArg(): Index", UINT32_MAX, &i))
        return JS_EXCEPTION;
    if (tag != e->tag)
        return jerr_type(c->cx, "%s: First argument does not match the exception tag", who);
    if (i >= tag->sig->np)
        return jerr_range(c->cx, "%s: Index must be convertible to a valid number", who);
    return wasm_to_js(c->cx, tag->sig->params[i], e->v + wasm_slots(tag->sig->params, i));
}

/**
 * WebAssembly.validate(bytes).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue validate(JSCall* c) {
    Str b;
    char err[320];
    if (!source_bytes(c->cx, ARG(0), "WebAssembly.validate()", &b))
        return JS_EXCEPTION;
    WModule* m = wasm_module_new((const u8*)b.p, b.n, err, sizeof err);
    if (m)
        wasm_module_unref(m);
    return js_bool(m != NULL);
}

/**
 * Settle a promise with v, or with the pending exception when v is one.
 * @param cx (JSContext*)
 * @param promise (JSValue)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue settle(JSContext* cx, JSValue promise, JSValue v) {
    if (v != JS_EXCEPTION)
        js_resolve(cx, promise, v);
    else if (js_stopped(cx))
        return JS_EXCEPTION;
    else
        js_reject(cx, promise, js_take_exception(cx));
    return promise;
}

/**
 * The job behind WebAssembly.instantiate: arguments are the promise, the module, the imports and
 * whether the module goes into the result.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue instantiate_job(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue v     = wasm_instantiate(cx, ARG(1), ARG(2), "WebAssembly.instantiate()", JS_UNDEFINED);
    if (v != JS_EXCEPTION && ARG(3) == JS_TRUE) {
        JSValue both = js_object(cx);
        js_define(cx, both, S("module"), ARG(1), JS_WEC);
        js_define(cx, both, S("instance"), v, JS_WEC);
        v = both;
    }
    return settle(cx, ARG(0), v) == JS_EXCEPTION ? JS_EXCEPTION : JS_UNDEFINED;
}

/**
 * Settle the promise of a compilation, or go on to the instance.
 * @param cx (JSContext*)
 * @param promise (JSValue)
 * @param mod (JSValue) or an exception
 * @param instantiate (bool)
 * @param imports (JSValue)
 * @return (void)
 */
static void compiled(JSContext* cx, JSValue promise, JSValue mod, bool instantiate,
                     JSValue imports) {
    if (mod == JS_EXCEPTION || !instantiate) {
        settle(cx, promise, mod);
        return;
    }
    JSValue args[] = {promise, mod, imports, JS_TRUE};
    js_enqueue_job(cx, js_function(cx, S(""), instantiate_job, 4, 0, NULL), 4, args);
}

#define WASM_SMALL 8192

struct JSWasmJob {
    JSWasmFeed* feed;
    u8* bytes;
    size_t n;
    WModule* mod;
    char err[320], who[64];
    bool instantiate;
    bool lost;
    u32 number;
};

/**
 * Offer a thread for large modules.
 * @param rt (JSRuntime*)
 * @param start (bool (*)(JSContext* cx, JSWasmJob* job))
 * @return (void)
 */
void js_set_wasm_host(JSRuntime* rt, bool (*start)(JSContext* cx, JSWasmJob* job)) {
    rt->wasm_start = start;
}

/**
 * Compile. Any thread may do that, but for a job that is fed.
 * @param job (JSWasmJob*)
 * @return (void)
 */
void js_wasm_job_run(JSWasmJob* job) {
    if (job->feed) {
        job->mod  = wasm_module_stream(job->feed, job->err, sizeof job->err);
        job->lost = !job->mod && !job->err[0];
        return;
    }
    job->mod   = wasm_module_take(job->bytes, job->n, job->err, sizeof job->err);
    job->bytes = NULL;
}

/**
 * Free a job without a look at its runtime.
 * @param job (JSWasmJob*)
 * @return (void)
 */
void js_wasm_job_free(JSWasmJob* job) {
    if (job->mod)
        wasm_module_unref(job->mod);
    if (job->feed)
        wasm_feed_unref(job->feed);
    free(job->bytes);
    free(job);
}

/**
 * Settle the promise of a job that has run, unless its download failed, on the thread of the
 * runtime, and free it.
 * @param cx (JSContext*)
 * @param job (JSWasmJob*)
 * @return (void)
 */
void js_wasm_job_end(JSContext* cx, JSWasmJob* job) {
    JSValue mod = JS_EXCEPTION;
    if (job->mod) {
        gc_external(cx->rt, (ptrdiff_t)WMODULE_COST(job->mod->nbytes));
        mod      = wasm_object(cx, WC_MODULE, job->mod, JS_UNDEFINED);
        job->mod = NULL;
    } else if (!job->lost) {
        wasm_throw(cx, I_WasmCompileErrorPrototype, "%s: %s", job->who, job->err);
    }
    JSValue list = cx->in[I_WasmPending], pair = js_get_index(cx, list, job->number);
    js_set_index(cx, list, job->number, JS_UNDEFINED);
    if (!job->lost)
        compiled(cx, js_get_index(cx, pair, 0), mod, job->instantiate, js_get_index(cx, pair, 1));
    js_wasm_job_free(job);
}

/**
 * Make a job, whose promise and imports live as long as the realm or until it ends.
 * @param cx (JSContext*)
 * @param promise (JSValue)
 * @param instantiate (bool)
 * @param imports (JSValue)
 * @param who (const char*)
 * @return (JSWasmJob*)
 */
static JSWasmJob* job_new(JSContext* cx, JSValue promise, bool instantiate, JSValue imports,
                          const char* who) {
    JSWasmJob* job = xcalloc(1, sizeof *job);
    snprintf(job->who, sizeof job->who, "%s", who);
    job->instantiate = instantiate;
    job->number      = cx->rt->wasm->njobs++;
    if (js_is_undefined(cx->in[I_WasmPending]))
        cx->in[I_WasmPending] = js_object_proto(cx, JS_NULL);
    JSValue pair = js_array(cx, (JSValue[]){promise, imports}, 2);
    js_set_index(cx, cx->in[I_WasmPending], job->number, pair);
    return job;
}

/**
 * Compile bytes, instantiate the module if asked to, and settle the promise with the result.
 * @param cx (JSContext*)
 * @param promise (JSValue)
 * @param bytes (Str)
 * @param instantiate (bool)
 * @param imports (JSValue)
 * @param who (const char*)
 * @return (void)
 */
void js_wasm_compile(JSContext* cx, JSValue promise, Str bytes, bool instantiate, JSValue imports,
                     const char* who) {
    if (!cx->rt->wasm_start || bytes.n < WASM_SMALL) {
        compiled(cx, promise, compile(cx, bytes, who, JS_UNDEFINED), instantiate, imports);
        return;
    }
    JSWasmJob* job = job_new(cx, promise, instantiate, imports, who);
    job->bytes     = xmalloc(bytes.n);
    job->n         = bytes.n;
    memcpy(job->bytes, bytes.p, bytes.n);
    if (cx->rt->wasm_start(cx, job))
        return;
    js_wasm_job_run(job);
    js_wasm_job_end(cx, job);
}

/**
 * Compile a module on another thread while its bytes come in.
 * @param cx (JSContext*)
 * @param promise (JSValue)
 * @param instantiate (bool)
 * @param imports (JSValue)
 * @param who (const char*)
 * @return (JSWasmFeed*) NULL when that cannot be had now
 */
JSWasmFeed* js_wasm_feed(JSContext* cx, JSValue promise, bool instantiate, JSValue imports,
                         const char* who) {
    JSWasmFeed* f = cx->rt->wasm_start ? wasm_feed_new() : NULL;
    if (!f)
        return NULL;
    JSWasmJob* job = job_new(cx, promise, instantiate, imports, who);
    job->feed      = f;
    if (cx->rt->wasm_start(cx, job))
        return f;
    job->lost = true;
    js_wasm_job_end(cx, job);
    wasm_feed_unref(f);
    return NULL;
}

/**
 * WebAssembly.compile(bytes) and instantiate(bytes or module, imports) (magic 1).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue compile_async(JSCall* c) {
    const char* who = c->magic ? "WebAssembly.instantiate()" : "WebAssembly.compile()";
    JSContext* cx   = c->cx;
    JSValue p       = js_promise_new(cx);
    Str b;
    if (c->magic && !js_is_undefined(ARG(1)) && !v_obj(ARG(1)))
        return settle(cx, p, jerr_type(cx, "%s: Argument 1 must be an object", who));
    if (c->magic && wasm_opaque(cx, ARG(0), WC_MODULE)) {
        JSValue args[] = {p, ARG(0), ARG(1), JS_FALSE};
        js_enqueue_job(cx, js_function(cx, S(""), instantiate_job, 4, 0, NULL), 4, args);
        return p;
    }
    if (!source_bytes(cx, ARG(0), who, &b))
        return settle(cx, p, JS_EXCEPTION);
    js_wasm_compile(cx, p, b, c->magic, ARG(1), who);
    return cx->rt->has_exc ? JS_EXCEPTION : p;
}

/**
 * CompileError, LinkError and RuntimeError, with or without new; magic: the prototype slot.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue error_ctor(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue nt    = js_is_undefined(c->new_target) ? c->callee : c->new_target;
    JSValue proto = TRY(jo_create_from_ctor(cx, nt, (Intrinsic)c->magic));
    JSObject* e   = jerr_alloc(cx, proto);
    if (!js_is_undefined(ARG(0)))
        jo_add(cx, e, AK(message), TRY(jv_to_str(cx, ARG(0))), PA_WC);
    if (v_obj(ARG(1))) {
        int has = jo_has(cx, as_obj(ARG(1)), AK(cause));
        if (has < 0)
            return JS_EXCEPTION;
        if (has)
            jo_add(cx, e, AK(cause), TRY(jo_get(cx, as_obj(ARG(1)), AK(cause), ARG(1))), PA_WC);
    }
    jerr_install_stack(cx, e, v_class(nt, C_FUNCTION) ? nt : JS_UNDEFINED);
    return vcell(e);
}

/**
 * Add a constructor to the namespace object and return its prototype.
 * @param cx (JSContext*)
 * @param ns (JSValue)
 * @param name (const char*)
 * @param fn (JSNative)
 * @param slot (Intrinsic)
 * @param is_error (bool)
 * @return (JSValue)
 */
static JSValue add_class(JSContext* cx, JSValue ns, const char* name, JSNative fn, Intrinsic slot,
                         bool is_error) {
    char tag[40];
    JSValue proto = vcell(jo_new(cx, cx->in[is_error ? I_ErrorPrototype : I_ObjectPrototype]));
    JSValue f     = js_constructor(cx, str_c(name), fn, slot == I_WasmExceptionPrototype ? 2 : 1,
                                   (int)slot, proto, is_error ? cx->in[I_Error] : JS_UNDEFINED);
    cx->in[slot]  = proto;
    js_define(cx, ns, str_c(name), f, JS_WC);
    if (is_error) {
        js_define(cx, proto, S("name"), CSTR(name), JS_WC);
        js_define(cx, proto, S("message"), AK(empty), JS_WC);
        return proto;
    }
    snprintf(tag, sizeof tag, "WebAssembly.%s", name);
    js_define_v(cx, proto, js_well_known(cx, S("toStringTag")), CSTR(tag), JS_CONFIGURABLE);
    return proto;
}

/**
 * Define the WebAssembly namespace in a new realm.
 * @param cx (JSContext*)
 * @return (void)
 */
void js_init_wasm(JSContext* cx) {
    static const JSPropDef space[] = {
        JS_IDL_METHOD("compile", compile_async, 1, 0),
        JS_IDL_METHOD("validate", validate, 1, 0),
        JS_IDL_METHOD("instantiate", compile_async, 1, 1),
        JS_STRC("@@toStringTag", "WebAssembly"),
    };
    static const JSPropDef module_static[] = {
        JS_IDL_METHOD("imports", module_describe, 1, 1),
        JS_IDL_METHOD("exports", module_describe, 1, 0),
        JS_IDL_METHOD("customSections", module_custom, 2, 0),
    };
    static const JSPropDef instance[] = {JS_ACCESSOR("exports", instance_exports, NULL, 0)};
    static const JSPropDef memory[]   = {
        JS_IDL_METHOD("grow", memory_grow, 1, 0),
        JS_IDL_METHOD("toFixedLengthBuffer", memory_to_buffer, 0, 0),
        JS_IDL_METHOD("toResizableBuffer", memory_to_buffer, 0, 1),
        JS_ACCESSOR("buffer", memory_buffer, NULL, 0),
    };
    static const JSPropDef table[] = {
        JS_ACCESSOR("length", table_length, NULL, 0),
        JS_IDL_METHOD("grow", table_grow, 1, 0),
        JS_IDL_METHOD("set", table_access, 1, 1),
        JS_IDL_METHOD("get", table_access, 1, 0),
    };
    static const JSPropDef global[] = {
        JS_IDL_METHOD("valueOf", global_get, 0, 0),
        JS_ACCESSOR("value", global_get, global_set, 0),
    };
    static const JSPropDef exception[] = {
        JS_IDL_METHOD("is", exception_query, 1, 0),
        JS_IDL_METHOD("getArg", exception_query, 2, 1),
    };
    wasm_state(cx->rt);
    JSValue ns = js_object(cx);
    JB_PROPS(cx, ns, space);
    add_class(cx, ns, "Module", module_ctor, I_WasmModulePrototype, false);
    JB_PROPS(cx, js_get(cx, ns, S("Module")), module_static);
    JB_PROPS(cx, add_class(cx, ns, "Instance", instance_ctor, I_WasmInstancePrototype, false),
             instance);
    JB_PROPS(cx, add_class(cx, ns, "Table", table_ctor, I_WasmTablePrototype, false), table);
    JB_PROPS(cx, add_class(cx, ns, "Memory", memory_ctor, I_WasmMemoryPrototype, false), memory);
    JB_PROPS(cx, add_class(cx, ns, "Global", global_ctor, I_WasmGlobalPrototype, false), global);
    add_class(cx, ns, "Tag", tag_ctor, I_WasmTagPrototype, false);
    WTag* js_tag  = wasm_tag_new(cx, NULL, JS_EMPTY, &(u8){WT_EXTERNREF}, 1);
    js_tag->is_js = true;
    js_define(cx, ns, S("JSTag"), js_tag->obj, JS_CONFIGURABLE);
    JB_PROPS(cx, add_class(cx, ns, "Exception", exception_ctor, I_WasmExceptionPrototype, false),
             exception);
    add_class(cx, ns, "CompileError", error_ctor, I_WasmCompileErrorPrototype, true);
    add_class(cx, ns, "LinkError", error_ctor, I_WasmLinkErrorPrototype, true);
    add_class(cx, ns, "RuntimeError", error_ctor, I_WasmRuntimeErrorPrototype, true);
    jb_global(cx, "WebAssembly", ns);
}
