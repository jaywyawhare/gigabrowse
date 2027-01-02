#include "builtin.h"
#include "typed.h"
#include "wasm.h"
#include "clone.h"

typedef struct Wr {
    JSContext* cx;
    JSCloned* c;
    HashTab* ids;
    u32 nids;
    const JSCloneHooks* h;
} Wr;

typedef struct Rd {
    JSContext* cx;
    JSCloned* c;
    size_t at;
    JList objs;
    const JSCloneHooks* h;
} Rd;

/**
 * Throw a DataCloneError by the hook or as a DOMException; always returns false.
 * @param cx (JSContext*)
 * @param h (const JSCloneHooks*)
 * @param msg (const char*)
 * @return (bool)
 */
static bool clone_error(JSContext* cx, const JSCloneHooks* h, const char* msg) {
    if (h && h->throw_error) {
        h->throw_error(cx, msg, h->ud);
        return false;
    }
    JSValue f = js_get(cx, js_global(cx), S("DOMException"));
    if (f == JS_EXCEPTION)
        js_take_exception(cx);
    JSValue a[2] = {js_string(cx, str_c(msg)), CSTR("DataCloneError")}, e;
    if (jv_is_ctor(f)) {
        e = js_construct(cx, f, 2, a);
        if (e == JS_EXCEPTION)
            return false;
    } else {
        e = jerr_new(cx, JS_ERROR, a[0]);
        js_define(cx, e, S("name"), a[1], JS_WC);
        js_define(cx, e, S("code"), js_int(25), JS_WC);
    }
    js_throw(cx, e);
    return false;
}

/**
 * Throw the DataCloneError for a value that cannot be cloned; always returns false.
 * @param w (Wr*)
 * @param v (JSValue)
 * @return (bool)
 */
static bool refuse(Wr* w, JSValue v) {
    Buf b = {0};
    if (v_class(v, C_PROXY))
        buf_puts(&b, S("#<Object>"));
    else if (v_class(v, C_HOST)) {
        buf_puts(&b, str_c(jhost_def(w->cx->rt, v)->name));
        buf_puts(&b, S(" object"));
    } else
        jv_describe(w->cx, v, &b);
    buf_puts(&b, S(" could not be cloned."));
    buf_putc(&b, 0);
    clone_error(w->cx, w->h, b.p);
    buf_free(&b);
    return false;
}

/**
 * Write an integer in 7-bit groups, the lowest first.
 * @param w (Wr*)
 * @param v (u64)
 * @return (void)
 */
static void put_u64(Wr* w, u64 v) {
    do {
        buf_putc(&w->c->b, (char)((v & 127) | (v > 127 ? 128 : 0)));
        v >>= 7;
    } while (v);
}

/**
 * Write the 8 bytes of a double.
 * @param w (Wr*)
 * @param d (f64)
 * @return (void)
 */
static void put_f64(Wr* w, f64 d) { buf_put(&w->c->b, &d, 8); }

/**
 * Write one byte: a T_* tag or a small number.
 * @param w (Wr*)
 * @param t (int)
 * @return (void)
 */
static void put_tag(Wr* w, int t) { buf_putc(&w->c->b, (char)t); }

/**
 * Write a string as tag, length and Latin-1 or UTF-16 units.
 * @param w (Wr*)
 * @param s (JSString*)
 * @return (void)
 */
static void put_str(Wr* w, JSString* s) {
    jstr_flat(w->cx->rt, s);
    bool wide = jstr_wide(s);
    put_tag(w, wide ? T_STR16 : T_STR8);
    put_u64(w, jstr_len(s));
    if (wide)
        buf_put(&w->c->b, jstr_w(s), (size_t)jstr_len(s) * 2);
    else
        buf_put(&w->c->b, jstr_l(s), jstr_len(s));
}

static bool put_value(Wr* w, JSValue v);

/**
 * Write the enumerable own string-keyed properties, calling getters, up to T_STOP.
 * @param w (Wr*)
 * @param o (JSObject*)
 * @return (bool)
 */
static bool put_props(Wr* w, JSObject* o) {
    JSContext* cx = w->cx;
    JList keys    = {0};
    if (!jo_own_keys(cx, o, &keys))
        return false;
    for (u32 i = 0; i < keys.n; i++) {
        PropKey k = keys.a->v[i];
        PropDesc d;
        if (key_is_symbol(k))
            continue;
        int r = jo_get_own(cx, o, k, &d);
        if (r < 0)
            return false;
        if (!r || !(d.flags & PA_E))
            continue;
        JSValue v = d.flags & PA_ACC ? jo_get(cx, o, k, vcell(o)) : d.value;
        if (v == JS_EXCEPTION)
            return false;
        if (key_is_index(k)) {
            put_tag(w, T_KEY_IDX);
            put_u64(w, (u32)k);
        } else
            put_str(w, as_str(k));
        if (!put_value(w, v))
            return false;
    }
    put_tag(w, T_STOP);
    return true;
}

/**
 * Write an Error: its type, message, stack and cause.
 * @param w (Wr*)
 * @param o (JSObject*)
 * @return (bool)
 */
static bool put_error(Wr* w, JSObject* o) {
    static const char* const names[] = {"Error",          "TypeError", "RangeError", "SyntaxError",
                                        "ReferenceError", "URIError",  "EvalError"};
    JSContext* cx                    = w->cx;
    JSValue n = jo_get(cx, o, AK(name), vcell(o)), msg = JS_UNDEFINED, stack = JS_UNDEFINED,
            cause = JS_EMPTY;
    if (n == JS_EXCEPTION)
        return false;
    n = js_is_undefined(n) ? AK(Error) : jv_to_str(cx, n);
    if (n == JS_EXCEPTION)
        return false;
    int type = 0;
    for (int i = 0; i < (int)ARRAY_LEN(names); i++)
        if (str_eq(js_str_atomic(cx, n), str_c(names[i])))
            type = i;
    PropDesc d;
    int r = jo_get_own(cx, o, AK(message), &d);
    if (r < 0)
        return false;
    if (r && d.flags & PD_HAS_VALUE && (msg = jv_to_str(cx, d.value)) == JS_EXCEPTION)
        return false;
    if ((r = jo_get_own(cx, o, AK(cause), &d)) < 0)
        return false;
    if (r && d.flags & PD_HAS_VALUE)
        cause = d.value;
    if ((stack = jerr_get_stack(cx, vcell(o))) == JS_EXCEPTION)
        return false;
    if (!v_str(stack))
        stack = JS_UNDEFINED;
    put_tag(w, T_ERR);
    put_tag(w, type);
    put_value(w, msg);
    put_value(w, stack);
    if (cause)
        return put_value(w, cause);
    put_tag(w, T_STOP);
    return true;
}

/**
 * Write an ArrayBuffer's bytes, or a reference to shared memory.
 * @param w (Wr*)
 * @param b (JSBuffer*)
 * @return (bool)
 */
static bool put_buffer(Wr* w, JSBuffer* b) {
    if (b->shared) {
        atomic_fetch_add(&b->shared->refs, 1);
        put_tag(w, T_SBUF);
        put_u64(w, w->c->shared.n);
        put_tag(w, b->resizable);
        vec_push(&w->c->shared, b->shared);
        return true;
    }
    if (b->detached)
        return clone_error(w->cx, w->h, "An ArrayBuffer is detached and could not be cloned.");
    put_tag(w, T_BUF);
    put_tag(w, b->resizable);
    put_u64(w, b->max);
    put_u64(w, b->len);
    buf_put(&w->c->b, b->data, b->len);
    return true;
}

/**
 * Write a host object as bytes from the write_host hook or as a rooted reference.
 * @param w (Wr*)
 * @param v (JSValue)
 * @return (bool)
 */
static bool put_host(Wr* w, JSValue v) {
    WModule* m = wasm_opaque(w->cx, v, WC_MODULE);
    if (m) {
        put_tag(w, T_WASM);
        put_tag(w, false);
        put_u64(w, w->c->mods.n);
        wasm_module_ref(m);
        vec_push(&w->c->mods, m);
        return true;
    }
    const WMemory* mem = wasm_opaque(w->cx, v, WC_MEMORY);
    if (mem && mem->shared) {
        put_tag(w, T_WASM);
        put_tag(w, true);
        put_u64(w, w->c->shared.n);
        put_u64(w, mem->lim.min);
        put_u64(w, mem->lim.max);
        put_u64(w, mem->lim.is64);
        atomic_fetch_add(&mem->shared->refs, 1);
        vec_push(&w->c->shared, mem->shared);
        return true;
    }
    if (w->h && w->h->write_host) {
        Buf out = {0};
        bool ok = w->h->write_host(w->cx, v, &out, w->h->ud);
        if (ok) {
            put_tag(w, T_HOST_BYTES);
            put_u64(w, out.n);
            buf_put(&w->c->b, out.p, out.n);
        }
        buf_free(&out);
        return ok || (w->cx->rt->has_exc ? false : refuse(w, v));
    }
    if (!w->h || !w->h->clone_host)
        return refuse(w, v);
    put_tag(w, T_HOST_REF);
    put_u64(w, w->c->hosts.n);
    vec_push(&w->c->hosts, js_root(w->cx->rt, v));
    return true;
}

/**
 * Write a typed array or DataView.
 * @param w (Wr*)
 * @param t (JSTyped*)
 * @return (bool)
 */
static bool put_view(Wr* w, JSTyped* t) {
    JSContext* cx = w->cx;
    JSValue v     = vcell(t);
    if (jt_oob(t))
        return t->buf->detached
                   ? clone_error(cx, w->h, "An ArrayBuffer is detached and could not be cloned.")
                   : refuse(w, v);
    put_tag(w, T_VIEW);
    if (!put_value(w, vcell(t->buf)))
        return false;
    put_tag(w, t->type);
    put_tag(w, t->track);
    put_u64(w, t->off);
    put_u64(w, t->len);
    w->ids = hash_set(cx->rt, w->ids, v, js_int((i32)w->nids++));
    return true;
}

/**
 * Write a Map or Set with the entries it has before any getter runs.
 * @param w (Wr*)
 * @param m (JSMap*)
 * @param map (bool)
 * @return (bool)
 */
static bool put_map(Wr* w, JSMap* m, bool map) {
    HashTab* t = m->t;
    JList l    = {0};
    for (u32 i = 0; i < t->used; i++)
        if (t->e[i].key) {
            jlist_push(w->cx, &l, t->e[i].key);
            if (map)
                jlist_push(w->cx, &l, t->e[i].val);
        }
    put_tag(w, map ? T_MAP_ : T_SET_);
    put_u64(w, l.n);
    for (u32 i = 0; i < l.n; i++)
        if (!put_value(w, l.a->v[i]))
            return false;
    return true;
}

/**
 * Write an object, or a reference to it when it was written before.
 * @param w (Wr*)
 * @param v (JSValue)
 * @return (bool)
 */
static bool put_object(Wr* w, JSValue v) {
    JSContext* cx = w->cx;
    JSRuntime* rt = cx->rt;
    CHECK_STACK(cx, false);
    HashEnt* seen = hash_find(rt, w->ids, v);
    if (seen) {
        put_tag(w, T_REF);
        put_u64(w, (u32)js_as_int(seen->val));
        return true;
    }
    JSObject* o = as_obj(v);
    if (o->h.flags & OF_CALLABLE && o->h.cls != C_HOST)
        return refuse(w, v);
    if (o->h.cls == C_TYPEDARRAY || o->h.cls == C_DATAVIEW)
        return put_view(w, (JSTyped*)o);
    w->ids = hash_set(rt, w->ids, v, js_int((i32)w->nids++));
    switch (o->h.cls) {
    case C_OBJECT:
        put_tag(w, T_OBJ);
        return put_props(w, o);
    case C_ARRAY:
        put_tag(w, T_ARR);
        put_u64(w, o->len);
        return put_props(w, o);
    case C_BOOLEAN:
    case C_NUMBER:
    case C_STRING:
    case C_BIGINT:
        put_tag(w, T_BOXED);
        return put_value(w, as_box(v)->v);
    case C_DATE:
        put_tag(w, T_DATE_);
        put_f64(w, js_as_number(as_box(v)->v));
        return true;
    case C_REGEXP:
        put_tag(w, T_RE);
        put_str(w, as_str(as_regexp(v)->source));
        put_str(w, as_str(as_regexp(v)->flags));
        return true;
    case C_ERROR:
        return put_error(w, o);
    case C_ARRAYBUFFER:
    case C_SHARED_ARRAYBUFFER:
        return put_buffer(w, as_buf(v));
    case C_HOST:
        return put_host(w, v);
    case C_MAP:
    case C_SET:
        return put_map(w, (JSMap*)o, o->h.cls == C_MAP);
    default:
        return refuse(w, v);
    }
}

/**
 * Write any value; false with an error pending.
 * @param w (Wr*)
 * @param v (JSValue)
 * @return (bool)
 */
static bool put_value(Wr* w, JSValue v) {
    if (js_is_int(v)) {
        put_tag(w, T_INT);
        i32 i = js_as_int(v);
        buf_put(&w->c->b, &i, 4);
        return true;
    }
    if (js_is_number(v)) {
        put_tag(w, T_F64);
        put_f64(w, js_as_double(v));
        return true;
    }
    if (!js_is_cell(v)) {
        put_tag(w, js_is_undefined(v) ? T_UNDEF
                   : js_is_null(v)    ? T_NULL
                   : v == JS_TRUE     ? T_TRUE
                                      : T_FALSE);
        return true;
    }
    switch (vptr(v)->type) {
    case T_STRING:
        put_str(w, as_str(v));
        return true;
    case T_BIGINT: {
        JSBigInt* b = as_big(v);
        put_tag(w, T_BIG);
        put_tag(w, b->neg);
        put_u64(w, b->n);
        buf_put(&w->c->b, b->d, (size_t)b->n * 4);
        return true;
    }
    case T_OBJECT:
        return put_object(w, v);
    default:
        return refuse(w, v);
    }
}

/**
 * Free a clone with the shared, moved and host references it holds.
 * @param c (JSCloned*)
 * @return (void)
 */
void js_clone_free(JSCloned* c) {
    if (!c)
        return;
    for (size_t i = 0; i < c->shared.n; i++)
        shared_release(c->shared.p[i]);
    for (size_t i = 0; i < c->moved.n; i++)
        free(c->moved.p[i].data);
    for (size_t i = 0; i < c->hosts.n; i++)
        js_unroot(c->rt, c->hosts.p[i]);
    for (size_t i = 0; i < c->mods.n; i++)
        wasm_module_unref(c->mods.p[i]);
    vec_free(&c->mods);
    vec_free(&c->shared);
    vec_free(&c->moved);
    vec_free(&c->hosts);
    buf_free(&c->b);
    free(c);
}

/**
 * Serialize a value and detach the transferred buffers; NULL with an error pending.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @param transfer (const JSValue*)
 * @param n (int)
 * @param h (const JSCloneHooks*)
 * @return (JSCloned*)
 */
JSCloned* js_clone_write(JSContext* cx, JSValue v, const JSValue* transfer, int n,
                         const JSCloneHooks* h) {
    JSCloned* c = xcalloc(1, sizeof *c);
    c->rt       = cx->rt;
    Wr w        = {.cx = cx, .c = c, .ids = hash_new(cx->rt), .h = h};
    for (int i = 0; i < n; i++) {
        JSValue t = transfer[i];
        if (v_class(t, C_HOST))
            continue;
        if (!v_class(t, C_ARRAYBUFFER)) {
            clone_error(cx, h, "Found invalid value in transferList.");
            goto fail;
        }
        if (as_buf(t)->owner) {
            jerr_type(cx, "ArrayBuffer is not detachable and could not be cloned.");
            goto fail;
        }
        if (hash_find(cx->rt, w.ids, t)) {
            clone_error(cx, h, "Transfer list contains duplicate ArrayBuffer");
            goto fail;
        }
        w.ids = hash_set(cx->rt, w.ids, t, js_int((i32)w.nids++));
    }
    if (!put_value(&w, v))
        goto fail;
    for (int i = 0; i < n; i++)
        if (v_class(transfer[i], C_ARRAYBUFFER) && as_buf(transfer[i])->detached) {
            clone_error(cx, h, "An ArrayBuffer is detached and could not be cloned.");
            goto fail;
        }
    for (int i = 0; i < n; i++) {
        if (!v_class(transfer[i], C_ARRAYBUFFER))
            continue;
        JSBuffer* b = as_buf(transfer[i]);
        vec_push(&c->moved, (Moved){b->data, b->len, b->max, b->resizable});
        jbuf_detach(b);
    }
    return c;
fail:
    js_clone_free(c);
    return NULL;
}

/**
 * Read n bytes; panics when the data ends early.
 * @param r (Rd*)
 * @param out (void*)
 * @param n (size_t)
 * @return (void)
 */
static void get_raw(Rd* r, void* out, size_t n) {
    if (r->c->b.n - r->at < n)
        panic("clone: truncated data");
    if (n)
        memcpy(out, r->c->b.p + r->at, n);
    r->at += n;
}

/**
 * Read one byte.
 * @param r (Rd*)
 * @return (int)
 */
static int get_tag(Rd* r) {
    u8 t;
    get_raw(r, &t, 1);
    return t;
}

/**
 * Read an integer written by put_u64().
 * @param r (Rd*)
 * @return (u64)
 */
static u64 get_u64(Rd* r) {
    u64 v = 0;
    for (int sh = 0; sh < 64; sh += 7) {
        int b = get_tag(r);
        v |= (u64)(b & 127) << sh;
        if (b < 128)
            break;
    }
    return v;
}

static JSValue get_value(Rd* r);

/**
 * Read a string whose tag was read already.
 * @param r (Rd*)
 * @param wide (bool)
 * @return (JSValue)
 */
static JSValue get_str(Rd* r, bool wide) {
    u32 n       = (u32)get_u64(r);
    JSString* s = jstr_alloc(r->cx->rt, n, wide);
    get_raw(r, wide ? (void*)s->w : s->l, (size_t)n << wide);
    return vcell(s);
}

/**
 * Give a new object the next id for later references and return it.
 * @param r (Rd*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue keep(Rd* r, JSValue v) {
    jlist_push(r->cx, &r->objs, v);
    return v;
}

/**
 * Read properties up to T_STOP into o; false with an error pending.
 * @param r (Rd*)
 * @param o (JSObject*)
 * @return (bool)
 */
static bool get_props(Rd* r, JSObject* o) {
    for (int t; (t = get_tag(r)) != T_STOP;) {
        PropKey k = t == T_KEY_IDX ? KEY_INDEX(get_u64(r))
                                   : jstr_to_key(r->cx->rt, as_str(get_str(r, t == T_STR16)));
        JSValue v = get_value(r);
        if (v == JS_EXCEPTION || !jo_create_data(r->cx, o, k, v))
            return false;
    }
    return true;
}

/**
 * Read an array after its tag.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_array(Rd* r) {
    u32 n       = (u32)get_u64(r);
    JSObject* o = jo_new_array(r->cx, MIN(n, 1024));
    keep(r, vcell(o));
    if (!get_props(r, o))
        return JS_EXCEPTION;
    if (o->len != n)
        jo_array_set_length(r->cx, o, n);
    return vcell(o);
}

/**
 * Read a Map or Set after its tag.
 * @param r (Rd*)
 * @param map (bool)
 * @return (JSValue)
 */
static JSValue get_map(Rd* r, bool map) {
    JSContext* cx = r->cx;
    JSMap* m      = (JSMap*)jo_new_class(cx, map ? C_MAP : C_SET, sizeof(JSMap),
                                         cx->in[map ? I_MapPrototype : I_SetPrototype]);
    m->t          = hash_new(cx->rt);
    keep(r, vcell(m));
    for (u64 n = get_u64(r); n; n -= map ? 2 : 1) {
        JSValue k = TRY(get_value(r)), v = map ? TRY(get_value(r)) : k;
        m->t = hash_set(cx->rt, m->t, k, v);
    }
    return vcell(m);
}

/**
 * Read an Error after its tag.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_error(Rd* r) {
    JSContext* cx    = r->cx;
    JSErrorType type = (JSErrorType)get_tag(r);
    JSValue msg = get_value(r), stack = get_value(r), e = keep(r, jerr_new(cx, type, msg));
    jerr_set_stack(cx, e, stack);
    if (r->c->b.p[r->at] == T_STOP) {
        r->at++;
        return e;
    }
    js_define(cx, e, S("cause"), TRY(get_value(r)), JS_WC);
    return e;
}

/**
 * Read an ArrayBuffer after its tag.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_buffer(Rd* r) {
    JSContext* cx = r->cx;
    bool rs       = get_tag(r);
    size_t max = (size_t)get_u64(r), n = (size_t)get_u64(r);
    u8* p = gc_fits(cx->rt, n) ? malloc(MAX(n, 1)) : NULL;
    if (!p)
        return jerr_range(cx, "Array buffer allocation failed");
    get_raw(r, p, n);
    return keep(r, vcell(jbuf_take(cx, p, n, max, rs)));
}

/**
 * Read a typed array or DataView after its tag.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_view(Rd* r) {
    JSContext* cx = r->cx;
    JSValue b     = TRY(get_value(r));
    int type      = get_tag(r);
    bool track    = get_tag(r);
    size_t off = (size_t)get_u64(r), len = (size_t)get_u64(r);
    JSValue proto = cx->in[type == JS_DATAVIEW ? I_DataViewPrototype : I_Int8ArrayPrototype + type];
    return keep(r, vcell(jt_view(cx, type, as_buf(b), off, len, track, proto)));
}

/**
 * Read a host object after its tag by the hook for references or for bytes.
 * @param r (Rd*)
 * @param bytes (bool)
 * @return (JSValue)
 */
static JSValue get_host(Rd* r, bool bytes) {
    JSContext* cx         = r->cx;
    const JSCloneHooks* h = r->h;
    size_t n = (size_t)get_u64(r), at = r->at;
    if (bytes)
        r->at += n;
    if (!h || !(bytes ? h->read_host != NULL : h->clone_host != NULL)) {
        clone_error(cx, h, "The object could not be cloned.");
        return JS_EXCEPTION;
    }
    return keep(r, TRY(bytes ? h->read_host(cx, str_n(r->c->b.p + at, n), h->ud)
                             : h->clone_host(cx, *r->c->hosts.p[n], h->ud)));
}

/**
 * Read a BigInt: its sign, its length in 32-bit digits and the digits.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_bigint(Rd* r) {
    bool neg    = get_tag(r);
    u32 n       = (u32)get_u64(r);
    JSBigInt* b = jbig_alloc(r->cx, n);
    get_raw(r, b->d, (size_t)n * 4);
    b->neg = neg;
    return vcell(b);
}

/**
 * Read a reference to an object that was read before.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_ref(Rd* r) {
    u64 i = get_u64(r);
    if (i >= r->objs.n)
        panic("clone: bad reference");
    return r->objs.a->v[i];
}

/**
 * Read a WebAssembly module or shared memory.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_wasm(Rd* r) {
    if (get_tag(r)) {
        SharedMem* s = r->c->shared.p[get_u64(r)];
        WLimits lim  = {.min = get_u64(r), .has_max = true, .shared = true};
        lim.max      = get_u64(r);
        lim.is64     = get_u64(r);
        return keep(r, wasm_memory_adopt(r->cx, s, lim)->obj);
    }
    WModule* m = r->c->mods.p[get_u64(r)];
    wasm_module_ref(m);
    return keep(r, wasm_object(r->cx, WC_MODULE, m, JS_UNDEFINED));
}

/**
 * Read one value; JS_EXCEPTION with an error pending.
 * @param r (Rd*)
 * @return (JSValue)
 */
static JSValue get_value(Rd* r) {
    JSContext* cx = r->cx;
    int t         = get_tag(r);
    if (t >= T_OBJ)
        CHECK_STACK(cx, JS_EXCEPTION);
    switch (t) {
    case T_UNDEF:
        return JS_UNDEFINED;
    case T_NULL:
        return JS_NULL;
    case T_TRUE:
        return JS_TRUE;
    case T_FALSE:
        return JS_FALSE;
    case T_INT: {
        i32 i;
        get_raw(r, &i, 4);
        return js_int(i);
    }
    case T_F64: {
        f64 d;
        get_raw(r, &d, 8);
        return js_number(d);
    }
    case T_STR8:
    case T_STR16:
        return get_str(r, t == T_STR16);
    case T_BIG:
        return get_bigint(r);
    case T_REF:
        return get_ref(r);
    case T_OBJ: {
        JSObject* o = jo_new_plain(cx, 4);
        keep(r, vcell(o));
        return get_props(r, o) ? vcell(o) : JS_EXCEPTION;
    }
    case T_ARR:
        return get_array(r);
    case T_DATE_: {
        f64 d;
        get_raw(r, &d, 8);
        return keep(r, js_date(cx, d));
    }
    case T_RE: {
        JSValue s = get_value(r), f = get_value(r);
        return keep(r, TRY(vm_regexp_literal(cx, s, f)));
    }
    case T_BOXED:
        return keep(r, js_to_object(cx, get_value(r)));
    case T_MAP_:
    case T_SET_:
        return get_map(r, t == T_MAP_);
    case T_ERR:
        return get_error(r);
    case T_BUF:
        return get_buffer(r);
    case T_SBUF: {
        SharedMem* m = r->c->shared.p[get_u64(r)];
        return keep(r, vcell(jbuf_from_shared(cx, m, get_tag(r))));
    }
    case T_VIEW:
        return get_view(r);
    case T_HOST_REF:
    case T_HOST_BYTES:
        return get_host(r, t == T_HOST_BYTES);
    case T_WASM:
        return get_wasm(r);
    default:
        panic("clone: bad tag %d", t);
    }
}

/**
 * Turn a clone into values of a context; transferred buffers can be read only once.
 * @param cx (JSContext*)
 * @param c (JSCloned*)
 * @param h (const JSCloneHooks*)
 * @return (JSValue)
 */
JSValue js_clone_read(JSContext* cx, JSCloned* c, const JSCloneHooks* h) {
    Rd r = {.cx = cx, .c = c, .h = h};
    for (size_t i = 0; i < c->moved.n; i++) {
        Moved* m = &c->moved.p[i];
        if (!m->data) {
            clone_error(cx, h, "An ArrayBuffer is detached and could not be cloned.");
            return JS_EXCEPTION;
        }
        keep(&r, vcell(jbuf_take(cx, m->data, m->len, m->max, m->resizable)));
        m->data = NULL;
    }
    return get_value(&r);
}

/**
 * Get the bytes of a clone; false when they do not stand for the whole value.
 * @param c (const JSCloned*)
 * @param out (Str*)
 * @return (bool)
 */
bool js_clone_bytes(const JSCloned* c, Str* out) {
    *out = buf_str(&c->b);
    return !c->shared.n && !c->moved.n && !c->hosts.n && !c->mods.n;
}

/**
 * Tell whether a clone refers to memory that it shares with the original.
 * @param c (const JSCloned*)
 * @return (bool)
 */
bool js_clone_shares(const JSCloned* c) { return c->shared.n; }

/**
 * Tell whether a clone holds something that has to stay in the agent cluster of the original.
 * @param c (const JSCloned*)
 * @return (bool)
 */
bool js_clone_bound(const JSCloned* c) { return c->shared.n || c->mods.n; }

/**
 * Turn bytes from js_clone_bytes() into a value.
 * @param cx (JSContext*)
 * @param s (Str)
 * @param h (const JSCloneHooks*)
 * @return (JSValue)
 */
JSValue js_clone_read_bytes(JSContext* cx, Str s, const JSCloneHooks* h) {
    JSCloned c = {.b = {(char*)s.p, s.n, 0}};
    Rd r       = {.cx = cx, .c = &c, .h = h};
    return get_value(&r);
}

/**
 * Clone a value from one context into another; JS_EXCEPTION on failure.
 * @param from (JSContext*)
 * @param to (JSContext*)
 * @param v (JSValue)
 * @param transfer (const JSValue*)
 * @param n (int)
 * @param h (const JSCloneHooks*)
 * @return (JSValue)
 */
JSValue js_structured_clone(JSContext* from, JSContext* to, JSValue v, const JSValue* transfer,
                            int n, const JSCloneHooks* h) {
    if (!js_is_cell(v) && !n)
        return v;
    JSCloned* c = js_clone_write(from, v, transfer, n, h);
    if (!c)
        return JS_EXCEPTION;
    JSValue r = js_clone_read(to, c, h);
    js_clone_free(c);
    return r;
}
