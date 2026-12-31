#include "internal.h"

#define DICT_DEPTH_MAX 64

/**
 * Append the "Failed to execute 'x' on 'Y': " start of an error message.
 * @param w (WCall*)
 * @param out (Buf*)
 * @return (void)
 */
void web_prefix(WCall* w, Buf* out) {
    const char* in = w->iface ? w->iface->name : "Window";
    if (!w->m) {
        buf_printf(out, "Failed to construct '%s': ", in);
        return;
    }
    if (w->m->kind == WM_OP || w->m->kind == WM_ASYNCITER || w->m->kind == WM_SETLIKE ||
        w->m->kind == WM_MAPLIKE)
        buf_printf(out, "Failed to execute '%s' on '%s': ", w->m->name, in);
    else if (w->argc > 0)
        buf_printf(out, "Failed to set the '%s' property on '%s': ", w->m->name, in);
    else
        buf_printf(out, "Failed to read the '%s' property from '%s': ", w->m->name, in);
}

/**
 * Append the path of dictionary members under conversion, outermost first.
 * @param in (const struct WebInMember*)
 * @param out (Buf*)
 * @return (void)
 */
static void in_members(const struct WebInMember* in, Buf* out) {
    if (!in)
        return;
    in_members(in->out, out);
    buf_printf(out, "Failed to read the '%s' property from '%s': ", in->member, in->dict);
}

/**
 * Throw a DOMException named dom, or an error of type t, unless one is pending already.
 * @param w (WCall*)
 * @param dom (const char*)
 * @param t (JSErrorType)
 * @param fmt (const char*)
 * @param ap (va_list)
 * @return (JSValue)
 */
static JSValue fail_v(WCall* w, const char* dom, JSErrorType t, const char* fmt, va_list ap) {
    if (js_has_exception(w->cx))
        return JS_EXCEPTION;
    Buf b = {0};
    web_prefix(w, &b);
    in_members(w->in, &b);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    buf_reserve(&b, (size_t)n + 1);
    vsnprintf(b.p + b.n, (size_t)n + 1, fmt, ap);
    b.n += (size_t)n;
    if (dom)
        js_throw(w->cx, web_dom_exception(web_of(w->cx), str_c(dom), buf_str(&b)));
    else {
        buf_putc(&b, 0);
        js_throw_error(w->cx, t, "%s", b.p);
    }
    buf_free(&b);
    return JS_EXCEPTION;
}

/**
 * Throw a DOMException, or a real TypeError for that name, with the usual message prefix.
 * @param w (WCall*)
 * @param dom (const char*)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue web_fail(WCall* w, const char* dom, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    JSValue r = str_eq(str_c(dom), S("TypeError")) ? fail_v(w, NULL, JS_TYPE_ERROR, fmt, ap)
                                                   : fail_v(w, dom, JS_ERROR, fmt, ap);
    va_end(ap);
    return r;
}

/**
 * Throw a TypeError with the usual message prefix; returns JS_EXCEPTION.
 * @param w (WCall*)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue web_type_error(WCall* w, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    JSValue r = fail_v(w, NULL, JS_TYPE_ERROR, fmt, ap);
    va_end(ap);
    return r;
}

/**
 * Throw a RangeError with the usual message prefix; returns JS_EXCEPTION.
 * @param w (WCall*)
 * @param fmt (const char*)
 * @return (JSValue)
 */
JSValue web_range_error(WCall* w, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    JSValue r = fail_v(w, NULL, JS_RANGE_ERROR, fmt, ap);
    va_end(ap);
    return r;
}

/**
 * Create a JS string from WTF-8.
 * @param w (Web*)
 * @param s (Str)
 * @return (JSValue)
 */
JSValue web_str(Web* w, Str s) { return js_string(w->cx, s); }

/**
 * Create a JS string, or null for a NULL Str.
 * @param w (Web*)
 * @param s (Str)
 * @return (JSValue)
 */
JSValue web_nstr(Web* w, Str s) { return s.p ? js_string(w->cx, s) : JS_NULL; }

/**
 * Return the JS string of an atom; the first 65536 atoms are cached per runtime.
 * @param w (Web*)
 * @param a (Atom)
 * @return (JSValue)
 */
JSValue web_atom(Web* w, Atom a) {
    WebRT* rt = w->rt;
    if (a < rt->atom_strs.n && rt->atom_strs.p[a])
        return rt->atom_strs.p[a];
    JSValue v = js_string(w->cx, atom_str(a));
    if (a >= 1u << 16)
        return v;
    if (!rt->webs.n)
        return v;
    while (rt->atom_strs.n <= a)
        vec_push(&rt->atom_strs, 0);
    return rt->atom_strs.p[a] = v;
}

/**
 * A lone surrogate is ED A0..BF xx; U+FFFD is EF BF BD: the same length.
 * @param p (char*)
 * @param n (size_t)
 * @return (void)
 */
static void usv_fix(char* p, size_t n) {
    for (size_t i = 0; i + 2 < n; i++)
        if ((u8)p[i] == 0xED && (u8)p[i + 1] >= 0xA0) {
            p[i]     = (char)0xEF;
            p[i + 1] = (char)0xBF;
            p[i + 2] = (char)0xBD;
            i += 2;
        }
}

/**
 * Replace lone surrogates by U+FFFD in place (USVString).
 * @param b (Buf*)
 * @return (void)
 */
void web_usv(Buf* b) { usv_fix(b->p, b->n); }

/**
 * Copy a JS string, NUL-terminated, into memory that lives as long as the call.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param usv (bool)
 * @return (Str)
 */
Str web_arena_str(WCall* w, JSValue v, bool usv) {
    Str s = js_str_atomic(w->cx, v);
    char* p;
    if (s.n + w->nsmall < sizeof w->small) {
        p = w->small + w->nsmall;
        w->nsmall += (u32)s.n + 1;
    } else
        p = arena_alloc(&w->ar, s.n + 1);
    memcpy(p, s.p, s.n);
    p[s.n] = 0;
    if (usv)
        usv_fix(p, s.n);
    return (Str){p, s.n};
}

/**
 * Keep v alive until the current call returns.
 * @param w (WCall*)
 * @param v (JSValue)
 * @return (void)
 */
static void keep(WCall* w, JSValue v) {
    if (!js_is_cell(v))
        return;
    if (!w->keep)
        w->keep = js_array(w->cx, NULL, 0);
    js_array_push(w->cx, w->keep, v);
}

static const char* const num_names[] = {
    [WT_BYTE] = "byte",       [WT_OCTET] = "octet",
    [WT_SHORT] = "short",     [WT_USHORT] = "unsigned short",
    [WT_LONG] = "long",       [WT_ULONG] = "unsigned long",
    [WT_LLONG] = "long long", [WT_ULLONG] = "unsigned long long",
    [WT_FLOAT] = "float",     [WT_DOUBLE] = "double"};

/**
 * Convert to a WebIDL integer type, with [Clamp] and [EnforceRange]; false: threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @return (bool)
 */
static bool conv_int(WCall* w, JSValue v, const WebType* t, WVal* o) {
    static const struct {
        f64 lo, hi;
        int bits;
    } r[] = {[WT_BYTE]   = {-128, 127, 8},
             [WT_OCTET]  = {0, 255, 8},
             [WT_SHORT]  = {-32768, 32767, 16},
             [WT_USHORT] = {0, 65535, 16},
             [WT_LONG]   = {-2147483648.0, 2147483647, 32},
             [WT_ULONG]  = {0, 4294967295.0, 32},
             [WT_LLONG]  = {-9007199254740991.0, 9007199254740991.0, 64},
             [WT_ULLONG] = {0, 9007199254740991.0, 64}};

    i64 x;
    if (js_is_int(v) && !(t->flags & (WTF_CLAMP | WTF_ENFORCE)))
        x = js_as_int(v);
    else {
        f64 d;
        if (!js_to_number(w->cx, v, &d))
            return false;
        if (t->flags & WTF_ENFORCE) {
            if (!isfinite(d)) {
                web_type_error(w, "Value is %s and cannot be converted to '%s'.",
                               isnan(d) ? "NaN" : "infinite", num_names[t->kind]);
                return false;
            }
            d = trunc(d);
            if (d < r[t->kind].lo || d > r[t->kind].hi) {
                web_type_error(w, "Value is outside the '%s' value range.", num_names[t->kind]);
                return false;
            }
            x = (i64)d;
        } else if (t->flags & WTF_CLAMP) {
            x = isnan(d) ? 0 : (i64)nearbyint(CLAMP(d, r[t->kind].lo, r[t->kind].hi));
        } else if (isfinite(d) && fabs(d) < 9e15)
            x = (i64)d;
        else if (!js_to_i64(w->cx, js_number(d), &x))
            return false;
    }
    switch (t->kind) {
    case WT_BYTE:
        o->i = (i8)x;
        break;
    case WT_OCTET:
        o->i = (u8)x;
        break;
    case WT_SHORT:
        o->i = (i16)x;
        break;
    case WT_USHORT:
        o->i = (u16)x;
        break;
    case WT_LONG:
        o->i = (i32)x;
        break;
    case WT_ULONG:
        o->u = (u32)x;
        break;
    default:
        o->l = x;
        break;
    }
    return true;
}

/**
 * Return the index of s in an IDL enum, or -1.
 * @param t (const WebType*)
 * @param s (Str)
 * @return (int)
 */
static int enum_find(const WebType* t, Str s) {
    const WebEnum* e = &web_enums[t->ref];
    for (int i = 0; i < e->n; i++)
        if (str_eq(str_c(e->v[i]), s))
            return i;
    return -1;
}

/**
 * Read the @@iterator property of v; may throw.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue iterator_method(JSContext* cx, JSValue v) {
    return js_get_v(cx, v, js_well_known(cx, S("iterator")));
}

typedef struct SeqCtx {
    WCall* w;
    const WebType* t;
    VEC(WVal) out;
    const char* what;
    bool failed;
} SeqCtx;

/**
 * Iteration callback: convert one sequence element; false stops after an exception.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param ud (void*)
 * @return (bool)
 */
static bool seq_item(JSContext* cx, JSValue v, void* ud) {
    SeqCtx* s = ud;
    keep(s->w, v);
    WVal o;
    if (!web_convert(s->w, v, s->t, &o, NULL)) {
        s->failed = true;
        return false;
    }
    vec_push(&s->out, o);
    return true;
}

/**
 * Convert an iterable to an IDL sequence in the call's arena; false: threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @param what (const char*)
 * @return (bool)
 */
static bool conv_seq(WCall* w, JSValue v, const WebType* t, WVal* o, const char* what) {
    if (!js_is_object(v)) {
        web_type_error(w, "%s%scannot be converted to a sequence.",
                       what ? what : "The provided value", " ");
        return false;
    }
    JSValue m  = w->iter_of == v ? w->iter_m : iterator_method(w->cx, v);
    w->iter_of = 0;
    if (js_is_exception(m))
        return false;
    if (!js_is_function(m)) {
        web_type_error(w, "The object must have a callable @@iterator property.");
        return false;
    }
    SeqCtx s = {.w = w, .t = t->sub};
    bool ok  = js_iterate_method(w->cx, v, m, seq_item, &s) && !s.failed;
    if (ok) {
        o->seq.n = (u32)s.out.n;
        o->seq.v = s.out.n ? arena_array(&w->ar, WVal, s.out.n) : NULL;
        if (s.out.n)
            memcpy(o->seq.v, s.out.p, s.out.n * sizeof(WVal));
    }
    vec_free(&s.out);
    return ok;
}

typedef struct RecCtx {
    WCall* w;
    JSValue obj;
    const WebType* t;
    VEC(WVal) out;
    Map seen;
} RecCtx;

/**
 * Convert one own property to a key and value pair of an IDL record; false: threw.
 * @param cx (JSContext*)
 * @param key (JSValue)
 * @param ud (void*)
 * @return (bool)
 */
static bool record_item(JSContext* cx, JSValue key, void* ud) {
    RecCtx* r = ud;
    WVal k, v;
    keep(r->w, key);
    if (!web_convert(r->w, key, &r->t->sub[0], &k, NULL))
        return false;
    JSValue x = js_get_v(cx, r->obj, key);
    if (js_is_exception(x))
        return false;
    keep(r->w, x);
    if (!web_convert(r->w, x, &r->t->sub[1], &v, NULL))
        return false;
    if (r->t->sub[0].kind == WT_USV) {
        size_t at = (size_t)(uintptr_t)map_get(&r->seen, k.s);
        if (at) {
            r->out.p[at * 2 - 1] = v;
            return true;
        }
        map_set(&r->seen, k.s, (void*)(uintptr_t)(r->out.n / 2 + 1));
    }
    vec_push(&r->out, k);
    vec_push(&r->out, v);
    return true;
}

/**
 * Convert an object to an IDL record; seq.v holds keys and values by turns; false: threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @return (bool)
 */
static bool conv_record(WCall* w, JSValue v, const WebType* t, WVal* o) {
    if (!js_is_object(v)) {
        web_type_error(w, "The provided value cannot be converted to a record.");
        return false;
    }
    RecCtx r = {.w = w, .obj = v, .t = t};
    bool ok  = js_each_own(w->cx, v, record_item, &r);
    if (ok) {
        o->seq = (WSeq){arena_array(&w->ar, WVal, r.out.n + 1), (u32)(r.out.n / 2)};
        if (r.out.n)
            memcpy(o->seq.v, r.out.p, r.out.n * sizeof(WVal));
    }
    vec_free(&r.out);
    map_free(&r.seen);
    return ok;
}

/**
 * Produce the IDL default value of an absent argument or member; false: threw.
 * @param w (WCall*)
 * @param dk (u8)
 * @param num (f64)
 * @param str (const char*)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @return (bool)
 */
static bool default_value(WCall* w, u8 dk, f64 num, const char* str, const WebType* t, WVal* o) {
    *o = (WVal){.v = JS_UNDEFINED, .has = true};
    switch (dk) {
    case WD_NULL:
        return web_convert(w, JS_NULL, t, o, NULL);
    case WD_TRUE:
    case WD_FALSE:
        return web_convert(w, js_bool(dk == WD_TRUE), t, o, NULL);
    case WD_NUM:
        return web_convert(w, js_number(num), t, o, NULL);
    case WD_EMPTY:
        if (t->kind == WT_SEQ || t->kind == WT_RECORD) {
            o->kind = t->kind;
            o->seq  = (WSeq){0};
            return true;
        }
        if (t->kind == WT_UNION) {
            const WebType* seq = NULL;
            for (int i = 0; i < t->nsub; i++) {
                if (t->sub[i].kind == WT_DICT) {
                    seq = NULL;
                    break;
                }
                if (t->sub[i].kind == WT_SEQ)
                    seq = &t->sub[i];
            }
            if (seq)
                return default_value(w, dk, num, str, seq, o);
        }
        return web_convert(w, JS_UNDEFINED, t, o, NULL);
    case WD_STR:
        if (t->kind == WT_ENUM) {
            o->kind = WT_ENUM;
            o->e    = enum_find(t, str_c(str));
            return true;
        }
        if (t->kind == WT_UNION) {
            for (u32 i = 0; i < t->nsub; i++)
                if (t->sub[i].kind == WT_ENUM)
                    return default_value(w, dk, num, str, &t->sub[i], o);
        }
        o->kind = WT_STR;
        o->s    = str_c(str);
        return true;
    default:
        o->has = dk == WD_UNDEF;
        return true;
    }
}

/**
 * Tell whether dictionaries are nested so deeply that their objects may well go round in a circle.
 * @param in (const struct WebInMember*)
 * @return (bool)
 */
static bool too_deep(const struct WebInMember* in) {
    int depth = 0;
    while (in && depth < DICT_DEPTH_MAX) {
        in = in->out;
        depth++;
    }
    return in;
}

/**
 * Convert to an IDL dictionary; members sit at their WD_ indices; false: threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @param what (const char*)
 * @return (bool)
 */
static bool conv_dict(WCall* w, JSValue v, const WebType* t, WVal* o, const char* what) {
    const WebDict* d = &web_dicts[t->ref];
    bool absent      = js_is_nullish(v);
    if (!absent && !js_is_object(v)) {
        web_type_error(w, "The provided value is not of type '%s'.", d->name);
        return false;
    }
    if (too_deep(w->in)) {
        web_range_error(w, "The dictionary is nested too deeply.");
        return false;
    }
    WVal* m = arena_array(&w->ar, WVal, d->n + 1);
    for (int i = 0; i < d->n; i++) {
        const WebDictMember* dm = &d->m[i];
        JSValue x               = absent ? JS_UNDEFINED : js_get(w->cx, v, str_c(dm->name));
        if (js_is_exception(x))
            return false;
        struct WebInMember in = {dm->name, d->name, w->in};
        w->in                 = &in;
        bool ok;
        if (js_is_undefined(x)) {
            if (dm->required) {
                web_type_error(w, "Required member is undefined.");
                w->in = in.out;
                return false;
            }
            ok = default_value(w, dm->dk, dm->num, dm->str, dm->t, &m[i]);
        } else {
            keep(w, x);
            ok = web_convert(w, x, dm->t, &m[i], NULL);
        }
        w->in = in.out;
        if (!ok)
            return false;
    }
    o->dict = m;
    return true;
}

/**
 * Tell whether v is the ArrayBuffer, view or typed array that t asks for.
 * @param v (JSValue)
 * @param t (const WebType*)
 * @return (bool)
 */
static bool is_buffer(JSValue v, const WebType* t) {
    u8* p;
    size_t n;
    JSArrayType at;
    bool view;
    return js_buffer_bytes(v, &p, &n, &at, &view) && (t->kind == WT_BUFFER) != view &&
           (t->kind != WT_TYPED || at == t->ref);
}

/**
 * Rate how well an object fits a type of buffer or view: of an ArrayBuffer and a SharedArrayBuffer
 * in a union the second fits shared memory.
 * @param v (JSValue)
 * @param t (const WebType*)
 * @return (int) as match_rank
 */
static int buffer_rank(JSValue v, const WebType* t) {
    if (!is_buffer(v, t))
        return 255;
    return t->flags & WTF_SHARED || !js_buffer_shared(v) ? 3 : 4;
}

/**
 * Rate how well v fits a type for overloads and unions: lower is better, 255 no, -1 threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param has_iter (bool*)
 * @return (int)
 */
static int match_rank(WCall* w, JSValue v, const WebType* t, bool* has_iter) {
    bool obj = js_is_object(v);
    if (js_is_nullish(v)) {
        if (t->kind == WT_DICT || (js_is_null(v) && t->flags & WTF_NULL))
            return 1;
        if (js_is_undefined(v) && t->kind == WT_UNDEF)
            return 0;
        if (js_is_undefined(v) && t->flags & WTF_NULL)
            return 1;
    }
    switch (t->kind) {
    case WT_ANY:
        return 20;
    case WT_IFACE:
        return obj && web_unwrap(v, t->ref) ? 2 : 255;
    case WT_WINDOWPROXY: {
        u32 c;
        js_opaque_any(v, &c);
        return obj && (web_unwrap(v, WI_Window) || js_instance_of_class(v, w->w->rt->xwin_class))
                   ? 2
                   : 255;
    }
    case WT_BUFFER:
    case WT_VIEW:
    case WT_TYPED:
        return obj ? buffer_rank(v, t) : 255;
    case WT_PROMISE:
        return js_is_promise(v) ? 3 : 19;
    case WT_CALLBACK:
        return js_is_function(v) || (obj && t->flags & WTF_NONOBJ_NULL) ? 4 : 255;
    case WT_SEQ:
    case WT_ASYNCSEQ:
        if (!obj)
            return 255;
        if (!*has_iter) {
            JSValue m = iterator_method(w->cx, v);
            if (js_is_exception(m))
                return -1;
            *has_iter  = true;
            w->iter_of = v;
            w->iter_m  = m;
        }
        return js_is_nullish(w->iter_m) ? 255 : 5;
    case WT_DICT:
    case WT_RECORD:
    case WT_CBIFACE:
    case WT_OBJECT:
        return obj ? 6 : 255;
    case WT_BOOL:
        return js_is_bool(v) ? 5 : 16;
    case WT_BIGINT:
        return js_is_bigint(v) ? 5 : 17;
    case WT_SYMBOL:
        return js_is_symbol(v) ? 5 : 255;
    case WT_STR:
    case WT_USV:
    case WT_BYTESTR:
    case WT_ENUM:
        return js_is_string(v) ? 9 : 10;
    case WT_UNION: {
        int best = 255;
        for (int i = 0; i < t->nsub; i++) {
            int r = match_rank(w, v, &t->sub[i], has_iter);
            if (r < 0)
                return r;
            best = MIN(best, r);
        }
        return best;
    }
    case WT_UNDEF:
    case WT_ABSENT:
        return 255;
    default:
        return js_is_number(v) ? 5 : 15;
    }
}

/**
 * Return the type that fits v best, its index in *which; NULL when none does or it threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType* const*)
 * @param n (int)
 * @param which (int*)
 * @return (const WebType*)
 */
static const WebType* pick(WCall* w, JSValue v, const WebType* const* t, int n, int* which) {
    int best = 255, at = -1;
    bool it = w->iter_of == v && js_is_object(v);
    for (int i = 0; i < n; i++) {
        int r = match_rank(w, v, t[i], &it);
        if (r < 0)
            return NULL;
        if (r < best) {
            best = r;
            at   = i;
        }
    }
    if (which)
        *which = at;
    return at < 0 ? NULL : t[at];
}

/**
 * Throw the TypeError for a value that is not of type t, named by what; always false.
 * @param w (WCall*)
 * @param t (const WebType*)
 * @param what (const char*)
 * @return (bool)
 */
static bool not_of_type(WCall* w, const WebType* t, const char* what) {
    const char* n = t->name                     ? t->name
                    : t->kind == WT_IFACE       ? web_ifaces[t->ref].name
                    : t->kind == WT_WINDOWPROXY ? "Window"
                    : t->kind == WT_BUFFER      ? "ArrayBuffer"
                    : t->kind == WT_VIEW        ? "ArrayBufferView"
                                                : "Object";
    if (t->kind == WT_CALLBACK)
        n = "Function";
    if (what)
        web_type_error(w, "%s is not of type '%s'.", what, n);
    else
        web_type_error(w,
                       t->kind == WT_IFACE || t->kind == WT_ABSENT
                           ? "Failed to convert value to '%s'."
                           : "The provided value is not of type '%s'.",
                       n);
    return false;
}

/**
 * Convert to float or double; a non-finite value throws unless the type is unrestricted.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @return (bool)
 */
static bool conv_float(WCall* w, JSValue v, const WebType* t, WVal* o) {
    if (!js_to_number(w->cx, v, &o->d))
        return false;
    if (t->kind == WT_FLOAT || t->kind == WT_UFLOAT)
        o->d = (f32)o->d;
    if ((t->kind == WT_FLOAT || t->kind == WT_DOUBLE) && !isfinite(o->d)) {
        web_type_error(w, "The provided %s value is non-finite.", num_names[t->kind]);
        return false;
    }
    return true;
}

/**
 * Decode UTF-8 to Latin-1 bytes in place; throws a TypeError for characters beyond that.
 * @param w (WCall*)
 * @param s (Str*)
 * @return (bool)
 */
static bool to_latin1(WCall* w, Str* s) {
    char* d       = (char*)s->p;
    const char *p = s->p, *e = p + s->n;
    while (p < e) {
        u32 c = utf8_next(&p, e);
        if (c > 255) {
            web_type_error(w, "String contains non ISO-8859-1 code point.");
            return false;
        }
        *d++ = (char)c;
    }
    s->n = (size_t)(d - s->p);
    return true;
}

/**
 * Convert to a string type or enum; o->s is a copy in the arena of the call.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @return (bool)
 */
static bool conv_string(WCall* w, JSValue v, const WebType* t, WVal* o) {
    if (js_is_null(v) && t->flags & WTF_NULL_EMPTY) {
        o->s = S("");
        return true;
    }
    JSValue s = js_is_string(v) ? v : js_to_string(w->cx, v);
    if (js_is_exception(s))
        return false;
    o->s = web_arena_str(w, s, t->kind == WT_USV);
    if (t->kind == WT_BYTESTR)
        return to_latin1(w, &o->s);
    if (t->kind != WT_ENUM)
        return true;
    Str text = o->s;
    o->e     = enum_find(t, text);
    if (o->e >= 0)
        return true;
    web_type_error(w, "The provided value '" STR_FMT "' is not a valid enum value of type %s.",
                   STR_ARG(text), web_enums[t->ref].name);
    return false;
}

/**
 * Convert to the member type of a union that fits the value best; throws when none does.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @param what (const char*)
 * @return (bool)
 */
static bool conv_union(WCall* w, JSValue v, const WebType* t, WVal* o, const char* what) {
    const WebType* c[32];
    for (int i = 0; i < t->nsub && i < 32; i++)
        c[i] = &t->sub[i];
    const WebType* best = pick(w, v, c, MIN(t->nsub, 32), NULL);
    if (best) {
        WebType member = *best;
        member.flags |= t->flags & WTF_SHARED;
        return web_convert(w, v, &member, o, what) &&
               (!(t->flags & WTF_TRUSTED) || web_trust_arg(w, t, o));
    }
    if (js_has_exception(w->cx))
        return false;
    Buf b = {0};
    for (int i = 0; i < t->nsub; i++) {
        const WebType* u = &t->sub[i];
        const char* num  = num_names[MIN(u->kind, WT_DOUBLE)];
        buf_printf(&b, "%s%s", i ? " or " : "",
                   u->name               ? u->name
                   : u->kind == WT_IFACE ? web_ifaces[u->ref].name
                   : u->kind == WT_DICT  ? web_dicts[u->ref].name
                   : u->kind == WT_ENUM  ? web_enums[u->ref].name
                   : num                 ? num
                                         : "Object");
    }
    web_type_error(w, "The provided value is not of type '(" STR_FMT ")'.", STR_ARG(buf_str(&b)));
    buf_free(&b);
    return false;
}

/**
 * Convert a value to a buffer or a view of one.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param what (const char*)
 * @return (bool) false: threw
 */
static bool conv_buffer(WCall* w, JSValue v, const WebType* t, const char* what) {
    if (!is_buffer(v, t))
        return not_of_type(w, t, what);
    if (t->flags & WTF_SHARED || !js_buffer_shared(v))
        return true;
    web_type_error(w, "%s must not be shared.", what ? what : "The provided value");
    return false;
}

/**
 * Convert a JS value to an IDL type; what names it in messages, may be NULL; false: threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param t (const WebType*)
 * @param o (WVal*)
 * @param what (const char*)
 * @return (bool)
 */
bool web_convert(WCall* w, JSValue v, const WebType* t, WVal* o, const char* what) {
    JSContext* cx = w->cx;
    *o            = (WVal){.v = v, .kind = t->kind, .has = true};
    if (t->flags & WTF_NULL && js_is_nullish(v) && !(js_is_undefined(v) && t->kind == WT_ANY)) {
        o->kind = WT_UNDEF;
        o->v    = JS_NULL;
        o->p    = NULL;
        o->s    = (Str){0};
        return true;
    }
    switch (t->kind) {
    case WT_UNDEF:
    case WT_ANY:
    case WT_ASYNCSEQ:
        return true;
    case WT_BOOL:
        o->b = js_to_bool(cx, v);
        return true;
    case WT_BYTE:
    case WT_OCTET:
    case WT_SHORT:
    case WT_USHORT:
    case WT_LONG:
    case WT_ULONG:
    case WT_LLONG:
    case WT_ULLONG:
        return conv_int(w, v, t, o);
    case WT_FLOAT:
    case WT_UFLOAT:
    case WT_DOUBLE:
    case WT_UDOUBLE:
        return conv_float(w, v, t, o);
    case WT_BIGINT:
        return js_is_bigint(v) || not_of_type(w, t, what);
    case WT_SYMBOL:
        return js_is_symbol(v) || not_of_type(w, t, what);
    case WT_OBJECT:
        return js_is_object(v) || not_of_type(w, t, what);
    case WT_STR:
    case WT_USV:
    case WT_BYTESTR:
    case WT_ENUM:
        return conv_string(w, v, t, o);
    case WT_IFACE:
        o->p = web_unwrap(v, t->ref);
        return o->p || not_of_type(w, t, what);
    case WT_WINDOWPROXY:
        o->p = web_unwrap(v, WI_Window);
        if (o->p || js_instance_of_class(v, w->w->rt->xwin_class))
            return true;
        return not_of_type(w, t, what);
    case WT_ABSENT:
        return not_of_type(w, t, what);
    case WT_CALLBACK:
        if (t->flags & WTF_NONOBJ_NULL) {
            if (!js_is_object(v)) {
                o->v    = JS_NULL;
                o->kind = WT_UNDEF;
            }
            return true;
        }
        return js_is_function(v) || not_of_type(w, t, what);
    case WT_CBIFACE:
        if (js_is_object(v))
            return true;
        web_type_error(w, "%s is not of type 'Object'.", what ? what : "The provided value");
        return false;
    case WT_DICT:
        return conv_dict(w, v, t, o, what);
    case WT_SEQ:
        return conv_seq(w, v, t, o, what);
    case WT_RECORD:
        return conv_record(w, v, t, o);
    case WT_PROMISE:
        o->v = js_promise_resolve(cx, v);
        keep(w, o->v);
        return !js_is_exception(o->v);
    case WT_BUFFER:
    case WT_VIEW:
    case WT_TYPED:
        return conv_buffer(w, v, t, what);
    case WT_UNION:
        return conv_union(w, v, t, o, what);
    }
    return true;
}

/**
 * Fills out[0 .. max(nargs, argc)).
 * @param w (WCall*)
 * @param s (const WebSig*)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @param out (WVal*)
 * @return (bool)
 */
static bool conv_args(WCall* w, const WebSig* s, int argc, const JSValue* argv, WVal* out) {
    static const char* const names[] = {"parameter 1", "parameter 2", "parameter 3",
                                        "parameter 4", "parameter 5", "parameter 6",
                                        "parameter 7", "parameter 8", "parameter 9"};
    char what[32];
    int n = s->variadic ? MAX(argc, s->nargs) : s->nargs;
    for (int i = 0; i < n; i++) {
        const WebArg* a = &s->args[MIN(i, s->nargs - 1)];
        JSValue v       = i < argc ? argv[i] : JS_UNDEFINED;
        if (i >= argc && a->variadic) {
            out[i] = (WVal){.v = JS_UNDEFINED};
            continue;
        }
        if (js_is_undefined(v) && a->optional) {
            if (!default_value(w, a->dk, a->num, a->str, a->t, &out[i]))
                return false;
            continue;
        }
        if (LIKELY(js_is_number(v) && (a->t->kind == WT_DOUBLE || a->t->kind == WT_UDOUBLE))) {
            out[i] = (WVal){.v = v, .kind = a->t->kind, .has = true, .d = js_as_number(v)};
            if (isfinite(out[i].d) || a->t->kind == WT_UDOUBLE)
                continue;
        }
        const char* name = i < (int)ARRAY_LEN(names) ? names[i] : what;
        if (name == what)
            snprintf(what, sizeof what, "parameter %d", i + 1);
        if (!web_convert(w, v, a->t, &out[i], name))
            return false;
    }
    return true;
}

/**
 * Index of the overload to use, -1 after throwing.
 * @param w (WCall*)
 * @param s (const WebSig*)
 * @param n (int)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @return (int)
 */
static int resolve(WCall* w, const WebSig* s, int n, int argc, const JSValue* argv) {
    int cand[16], nc = 0, need = 255, maxn = 0;
    for (int i = 0; i < n; i++) {
        need = MIN(need, s[i].nreq);
        maxn = MAX(maxn, s[i].variadic ? 255 : s[i].nargs);
    }
    if (argc < need) {
        web_type_error(w, "%d argument%s required, but only %d present.", need,
                       need == 1 ? "" : "s", argc);
        return -1;
    }
    int count = MIN(argc, maxn);
    for (int i = 0; i < n && nc < 16; i++)
        if (count >= s[i].nreq && (count <= s[i].nargs || s[i].variadic))
            cand[nc++] = i;
    if (!nc) {
        web_type_error(w, "Valid arities are: %d, but %d arguments provided.", need, argc);
        return -1;
    }
    if (nc == 1)
        return cand[0];
    for (int a = 0; a < count; a++) {
        const WebType* t[16];
        bool differ = false;
        for (int i = 0; i < nc; i++) {
            t[i] = s[cand[i]].args[MIN(a, s[cand[i]].nargs - 1)].t;
            differ |= t[i] != t[0];
        }
        if (!differ)
            continue;
        if (js_is_undefined(argv[a]))
            for (int i = 0; i < nc; i++)
                if (s[cand[i]].args[MIN(a, s[cand[i]].nargs - 1)].optional)
                    return cand[i];
        int which = -1;
        if (!pick(w, argv[a], t, nc, &which)) {
            if (!js_has_exception(w->cx))
                web_type_error(w, "Overload resolution failed.");
            return -1;
        }
        return cand[which];
    }
    return cand[0];
}

/**
 * Runs fn with converted arguments. small has room for 8.
 * @param w (WCall*)
 * @param sigs (const WebSig*)
 * @param nsigs (int)
 * @param fn (WebFn)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @return (JSValue)
 */
JSValue web_invoke(WCall* w, const WebSig* sigs, int nsigs, WebFn fn, int argc,
                   const JSValue* argv) {
    WVal small[8];
    w->overload = nsigs > 1 ? resolve(w, sigs, nsigs, argc, argv) : 0;
    if (w->overload < 0)
        return JS_EXCEPTION;
    const WebSig* s = &sigs[w->overload];
    if (argc < s->nreq)
        return web_type_error(w, "%d argument%s required, but only %d present.", s->nreq,
                              s->nreq == 1 ? "" : "s", argc);
    int n   = s->variadic ? MAX(argc, s->nargs) : s->nargs;
    WVal* a = n <= 8 ? small : arena_array(&w->ar, WVal, n);
    if (!conv_args(w, s, argc, argv, a))
        return JS_EXCEPTION;
    w->a    = a;
    w->argc = argc;
    return fn(w);
}

/**
 * Freeze an array and return it.
 * @param w (Web*)
 * @param array (JSValue)
 * @return (JSValue)
 */
JSValue web_frozen(Web* w, JSValue array) {
    JSContext* cx = w->cx;
    JSValue f     = js_get(cx, js_get(cx, js_global(cx), S("Object")), S("freeze"));
    return js_is_function(f) ? js_call(cx, f, JS_UNDEFINED, 1, &array) : array;
}

/**
 * Convert an IDL value back to JS; t, which may be NULL, resolves enums and nullables.
 * @param w (Web*)
 * @param v (const WVal*)
 * @param t (const WebType*)
 * @return (JSValue)
 */
JSValue web_js(Web* w, const WVal* v, const WebType* t) {
    if (!v->has)
        return JS_UNDEFINED;
    switch (v->kind) {
    case WT_UNDEF:
        return t && t->flags & WTF_NULL ? JS_NULL : v->v;
    case WT_BOOL:
        return js_bool(v->b);
    case WT_BYTE:
    case WT_OCTET:
    case WT_SHORT:
    case WT_USHORT:
    case WT_LONG:
        return js_int(v->i);
    case WT_ULONG:
        return js_number(v->u);
    case WT_LLONG:
        return js_number((f64)v->l);
    case WT_ULLONG:
        return js_number((f64)v->ul);
    case WT_FLOAT:
    case WT_UFLOAT:
    case WT_DOUBLE:
    case WT_UDOUBLE:
        return js_number(v->d);
    case WT_STR:
    case WT_USV:
        return web_str(w, v->s);
    case WT_BYTESTR: {
        Buf b = {0};
        latin1_to_utf8((const u8*)v->s.p, v->s.n, &b);
        JSValue r = web_str(w, buf_str(&b));
        buf_free(&b);
        return r;
    }
    case WT_ENUM: {
        if (t && t->kind == WT_UNION)
            for (int i = 0; i < t->nsub; i++)
                if (t->sub[i].kind == WT_ENUM) {
                    t = &t->sub[i];
                    break;
                }
        return web_str(w, str_c(web_enums[t->ref].v[v->e]));
    }
    case WT_SEQ: {
        JSValue a = js_array(w->cx, NULL, 0);
        for (u32 i = 0; i < v->seq.n; i++)
            js_array_push(w->cx, a,
                          web_js(w, &v->seq.v[i], t && t->kind == WT_SEQ ? t->sub : NULL));
        return web_frozen(w, a);
    }
    default:
        return v->v;
    }
}
