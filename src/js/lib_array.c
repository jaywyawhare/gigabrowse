#include "builtin.h"
#include "jit.h"

#define IDX_MAX 9007199254740991ll
#define INLINE static inline __attribute__((always_inline))
#define TICK(ret)                                                                                  \
    do {                                                                                           \
        if (UNLIKELY(--cx->rt->budget < 0) && !jerr_interrupt(cx))                                 \
            return ret;                                                                            \
    } while (0)
#define FN_OR_THROW(v)                                                                             \
    do {                                                                                           \
        if (!jv_is_callable(v))                                                                    \
            return jerr_value(cx, JS_TYPE_ERROR, "%s is not a function", (v));                     \
    } while (0)
#define THIS_OBJ(name)                                                                             \
    ({                                                                                             \
        if (js_is_nullish(c->this_val))                                                            \
            return jerr_type(cx, "Array.prototype." name " called on null or undefined");          \
        as_obj(TRY(js_to_object(cx, c->this_val)));                                                \
    })
#define LENGTH(o)                                                                                  \
    ({                                                                                             \
        i64 n_;                                                                                    \
        if (!jv_length(cx, (o), &n_))                                                              \
            return JS_EXCEPTION;                                                                   \
        n_;                                                                                        \
    })

/**
 * Return the property key of index i, which may exceed the array index range.
 * @param cx (JSContext*)
 * @param i (i64)
 * @return (PropKey)
 */
static inline PropKey kx(JSContext* cx, i64 i) {
    if (LIKELY(i < 0xFFFFFFFFll))
        return KEY_INDEX(i);
    PropKey k;
    jv_to_key(cx, jv_i64(i), &k);
    return k;
}

/**
 * Tell whether element i can be read from the dense storage of an ordinary object.
 * @param o (const JSObject*)
 * @param i (i64)
 * @return (bool)
 */
static inline bool direct(const JSObject* o, i64 i) {
    return !(o->h.flags & (OF_EXOTIC | OF_SPARSE)) && i < o->nelems && o->elems[i];
}

/**
 * Get element i as [[Get]] does; may run script, returns JS_EXCEPTION when that threw.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param i (i64)
 * @return (JSValue)
 */
static inline JSValue el(JSContext* cx, JSObject* o, i64 i) {
    return LIKELY(direct(o, i)) ? o->elems[i] : jo_get(cx, o, kx(cx, i), vcell(o));
}

/**
 * 1 = present and read into *v, 0 = hole, -1 = threw
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param i (i64)
 * @param v (JSValue*)
 * @return (int)
 */
INLINE int peek(JSContext* cx, JSObject* o, i64 i, JSValue* v) {
    if (LIKELY(direct(o, i))) {
        *v = o->elems[i];
        return 1;
    }
    int h = jo_has(cx, o, kx(cx, i));
    if (h <= 0)
        return h;
    *v = jo_get(cx, o, kx(cx, i), vcell(o));
    return *v == JS_EXCEPTION ? -1 : 1;
}

/**
 * Set element i, throwing when it is refused; false on exception.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param i (i64)
 * @param v (JSValue)
 * @return (bool)
 */
static bool put(JSContext* cx, JSObject* o, i64 i, JSValue v) {
    if (LIKELY(direct(o, i) && !o->h.flags2)) {
        o->elems[i] = v;
        return true;
    }
    return jv_set(cx, vcell(o), kx(cx, i), v, true) >= 0;
}

/**
 * Implement DeletePropertyOrThrow for element i; false on exception.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param i (i64)
 * @return (bool)
 */
static bool del(JSContext* cx, JSObject* o, i64 i) {
    int r = jo_delete(cx, o, kx(cx, i));
    if (!r)
        jerr_key(cx, JS_TYPE_ERROR, "Cannot delete property '%s' of [object Array]", kx(cx, i));
    return r > 0;
}

/**
 * Set the length property, throwing when it is refused; false on exception.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param n (i64)
 * @return (bool)
 */
static bool put_len(JSContext* cx, JSObject* o, i64 n) {
    return jv_set(cx, vcell(o), AK(length), jv_i64(n), true) >= 0;
}

/**
 * CreateDataPropertyOrThrow at the end of a result array.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param i (i64)
 * @param v (JSValue)
 * @return (bool)
 */
static inline bool append(JSContext* cx, JSObject* o, i64 i, JSValue v) {
    if (LIKELY(obj_is_dense_array(o) && o->nelems == i && !(o->h.flags & OF_NOEXT) &&
               !o->h.flags2)) {
        jo_array_push(cx, o, v);
        return true;
    }
    return jo_create_data(cx, o, kx(cx, i), v);
}

/**
 * A dense extensible array with nothing on its prototypes: moving elements around cannot run JS or
 * skip a hole.
 * @param cx (JSContext*)
 * @param o (const JSObject*)
 * @return (bool)
 */
bool lib_array_plain(JSContext* cx, const JSObject* o) {
    if (!obj_is_dense_array(o) || o->h.flags & (OF_NOEXT | OF_ISPROTO | OF_EXOTIC) || o->h.flags2 ||
        o->nelems != o->len)
        return false;
    JSValue p = jo_proto(o), q = v_obj(p) ? jo_proto(as_obj(p)) : JS_NULL;
    return v_obj(q) && q == cx->in[I_ObjectPrototype] && !as_obj(p)->elems && !as_obj(q)->elems &&
           !(vptr(p)->flags & OF_EXOTIC);
}

/**
 * Implement ArrayCreate with the default prototype; NULL with a RangeError past 2^32-1.
 * @param cx (JSContext*)
 * @param n (i64)
 * @return (JSObject*)
 */
static JSObject* array_create(JSContext* cx, i64 n) {
    if (n > 0xFFFFFFFFll) {
        jerr_range(cx, "Invalid array length");
        return NULL;
    }
    JSObject* a = jo_new_array(cx, n <= 4096 ? (u32)n : 0);
    a->len      = (u32)n;
    return a;
}

/**
 * Implement ArraySpeciesCreate; NULL on exception.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param n (i64)
 * @return (JSObject*)
 */
static JSObject* species_create(JSContext* cx, JSObject* o, i64 n) {
    int arr = jv_is_array(cx, vcell(o));
    if (arr < 0)
        return NULL;
    JSValue ctor = JS_UNDEFINED;
    if (arr) {
        ctor = jo_get(cx, o, AK(constructor), vcell(o));
        if (ctor == JS_EXCEPTION)
            return NULL;
        if (jv_is_ctor(ctor)) {
            JSContext* r = jo_function_realm(cx, as_obj(ctor));
            if (!r)
                return NULL;
            if (r != cx && ctor == r->in[I_Array])
                ctor = JS_UNDEFINED;
        }
        if (v_obj(ctor)) {
            ctor = jo_get(cx, as_obj(ctor), cx->rt->atoms[SYM_species], ctor);
            if (ctor == JS_EXCEPTION)
                return NULL;
            if (js_is_null(ctor))
                ctor = JS_UNDEFINED;
        }
    }
    if (js_is_undefined(ctor) || ctor == cx->in[I_Array])
        return array_create(cx, n);
    if (!jv_is_ctor(ctor)) {
        jerr_type(cx, "object.constructor[Symbol.species] is not a constructor");
        return NULL;
    }
    JSValue a = jv_i64(n), r = jv_construct(cx, ctor, 1, &a, ctor);
    return r == JS_EXCEPTION ? NULL : as_obj(r);
}

#define SPECIES(o, n)                                                                              \
    ({                                                                                             \
        JSObject* s_ = species_create(cx, (o), (n));                                               \
        if (!s_)                                                                                   \
            return JS_EXCEPTION;                                                                   \
        s_;                                                                                        \
    })
#define CREATE(n)                                                                                  \
    ({                                                                                             \
        JSObject* s_ = array_create(cx, (n));                                                      \
        if (!s_)                                                                                   \
            return JS_EXCEPTION;                                                                   \
        s_;                                                                                        \
    })

/**
 * Implement the Array constructor: one number is a length, anything else the elements.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue array_ctor(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue proto = js_is_undefined(c->new_target) || c->new_target == c->callee
                        ? cx->in[I_ArrayPrototype]
                        : TRY(jo_create_from_ctor(cx, c->new_target, I_ArrayPrototype));
    u32 len       = (u32)c->argc;
    bool sized    = c->argc == 1 && js_is_number(c->argv[0]);
    if (sized) {
        f64 d = js_as_number(c->argv[0]);
        if (!(d >= 0 && d <= 0xFFFFFFFFu && d == trunc(d)))
            return jerr_range(cx, "Invalid array length");
        len = (u32)d;
    }
    JSObject* a = proto == cx->in[I_ArrayPrototype]
                      ? jo_new_array(cx, sized && len > 4096 ? 0 : len)
                      : jo_new_class(cx, C_ARRAY, sizeof(JSObject), proto);
    if (sized)
        a->len = len;
    else
        for (int i = 0; i < c->argc; i++)
            jo_array_push(cx, a, c->argv[i]);
    return vcell(a);
}

/**
 * Implement Array.isArray, which sees through proxies and throws for revoked ones.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue is_array(JSCall* c) {
    int r = jv_is_array(c->cx, ARG(0));
    return r < 0 ? JS_EXCEPTION : js_bool(r);
}

/**
 * Construct the result of from() and of() with ctor, or as an array if it is no constructor.
 * @param cx (JSContext*)
 * @param ctor (JSValue)
 * @param argc (int)
 * @param len (JSValue)
 * @return (JSValue)
 */
static JSValue new_from(JSContext* cx, JSValue ctor, int argc, JSValue len) {
    if (ctor == cx->in[I_Array] || !jv_is_ctor(ctor))
        return vcell(CREATE(argc ? (i64)js_as_number(len) : 0));
    return jv_construct(cx, ctor, argc, &len, ctor);
}

/**
 * Implement Array.of.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue of(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* a   = as_obj(TRY(new_from(cx, c->this_val, 1, js_int(c->argc))));
    for (int i = 0; i < c->argc; i++)
        if (!append(cx, a, i, c->argv[i]))
            return JS_EXCEPTION;
    return put_len(cx, a, c->argc) ? vcell(a) : JS_EXCEPTION;
}

/**
 * Implement Array.from for iterables and array-likes.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue from(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue items = ARG(0), map = ARG(1), v;
    bool mapping = !js_is_undefined(map);
    if (mapping)
        FN_OR_THROW(map);
    Iter it;
    if (js_is_nullish(items)) {
        iter_open(cx, items, false, &it);
        return JS_EXCEPTION;
    }
    JSValue m = TRY(jv_get_method(cx, items, cx->rt->atoms[SYM_iterator]));
    i64 k     = 0;
    if (!js_is_undefined(m)) {
        JSObject* a = as_obj(TRY(new_from(cx, c->this_val, 0, JS_UNDEFINED)));
        if (!mapping && iter_array_pristine(cx, items)) {
            for (; k < as_obj(items)->len; k++) {
                v = TRY(el(cx, as_obj(items), k));
                if (!append(cx, a, k, v))
                    return JS_EXCEPTION;
            }
            return put_len(cx, a, k) ? vcell(a) : JS_EXCEPTION;
        }
        if (!iter_open_method(cx, items, m, &it))
            return JS_EXCEPTION;
        int r;
        for (; (r = iter_step(cx, &it, &v)) > 0; k++) {
            TICK(JS_EXCEPTION);
            if (mapping) {
                JSValue args[2] = {v, jv_i64(k)};
                v               = jv_call(cx, map, ARG(2), 2, args);
                if (v == JS_EXCEPTION)
                    return iter_close(cx, &it, v);
            }
            if (!append(cx, a, k, v))
                return iter_close(cx, &it, JS_EXCEPTION);
        }
        return r < 0 || !put_len(cx, a, k) ? JS_EXCEPTION : vcell(a);
    }
    JSObject* src = as_obj(TRY(js_to_object(cx, items)));
    i64 n         = LENGTH(src);
    JSObject* a   = as_obj(TRY(new_from(cx, c->this_val, 1, jv_i64(n))));
    for (; k < n; k++) {
        TICK(JS_EXCEPTION);
        v = TRY(el(cx, src, k));
        if (mapping) {
            JSValue args[2] = {v, jv_i64(k)};
            v               = TRY(jv_call(cx, map, ARG(2), 2, args));
        }
        if (!append(cx, a, k, v))
            return JS_EXCEPTION;
    }
    return put_len(cx, a, n) ? vcell(a) : JS_EXCEPTION;
}

enum {
    FA_PROMISE,
    FA_ARRAY,
    FA_MAP,
    FA_THIS,
    FA_ITER,
    FA_NEXT,
    FA_K,
    FA_LEN,
    FA_ERR,
    FA_SRC,
    FA_N
};

enum { ST_NEXT, ST_MAPPED, ST_CLOSED, ST_LIKE, ST_LIKEMAPPED };

#define FA_REJECTED 8
static JSValue fa_step(JSCall* c);

/**
 * Await v, then enter fa_step in the given phase; false on exception.
 * @param cx (JSContext*)
 * @param s (ValArray*)
 * @param v (JSValue)
 * @param phase (int)
 * @return (bool)
 */
static bool fa_await(JSContext* cx, ValArray* s, JSValue v, int phase) {
    JSValue p = jp_promise_resolve(cx, cx->in[I_Promise], v), st = vcell(s);
    if (p == JS_EXCEPTION)
        return false;
    jp_then_internal(cx, as_promise(p), js_closure(cx, S(""), fa_step, 1, phase, &st, 1),
                     js_closure(cx, S(""), fa_step, 1, phase | FA_REJECTED, &st, 1), JS_UNDEFINED);
    return true;
}

/**
 * Set the final length and resolve the result promise; false on exception.
 * @param cx (JSContext*)
 * @param s (ValArray*)
 * @return (bool)
 */
static bool fa_finish(JSContext* cx, ValArray* s) {
    if (!put_len(cx, as_obj(s->v[FA_ARRAY]), (i64)js_as_number(s->v[FA_K])))
        return false;
    jp_resolve(cx, as_promise(s->v[FA_PROMISE]), s->v[FA_ARRAY]);
    return true;
}

/**
 * Begin the next round. false = threw with no iterator to close.
 * @param cx (JSContext*)
 * @param s (ValArray*)
 * @return (bool)
 */
static bool fa_round(JSContext* cx, ValArray* s) {
    if (s->v[FA_ITER]) {
        JSValue r = jv_call(cx, s->v[FA_NEXT], s->v[FA_ITER], 0, NULL);
        return r != JS_EXCEPTION && fa_await(cx, s, r, ST_NEXT);
    }
    i64 k = (i64)js_as_number(s->v[FA_K]);
    if (k >= (i64)js_as_number(s->v[FA_LEN]))
        return fa_finish(cx, s);
    JSValue v = el(cx, as_obj(s->v[FA_SRC]), k);
    return v != JS_EXCEPTION && fa_await(cx, s, v, ST_LIKE);
}

/**
 * Append the awaited value to the result and advance the index; false on exception.
 * @param cx (JSContext*)
 * @param s (ValArray*)
 * @param v (JSValue)
 * @return (bool)
 */
static bool fa_store(JSContext* cx, ValArray* s, JSValue v) {
    i64 k = (i64)js_as_number(s->v[FA_K]);
    if (!append(cx, as_obj(s->v[FA_ARRAY]), k, v))
        return false;
    s->v[FA_K] = jv_i64(k + 1);
    return true;
}

/**
 * AsyncIteratorClose with a throw completion: call return(), await it, then reject with the first
 * error.
 * @param cx (JSContext*)
 * @param s (ValArray*)
 * @return (bool)
 */
static bool fa_close(JSContext* cx, ValArray* s) {
    if (cx->rt->terminating)
        return false;
    s->v[FA_ERR] = js_take_exception(cx);
    JSValue m = jv_get_method(cx, s->v[FA_ITER], AK(return_)), r = JS_UNDEFINED;
    if (m != JS_EXCEPTION && !js_is_undefined(m)) {
        r = jv_call(cx, m, s->v[FA_ITER], 0, NULL);
        if (r != JS_EXCEPTION && fa_await(cx, s, r, ST_CLOSED))
            return true;
    }
    if (cx->rt->has_exc)
        js_take_exception(cx);
    js_throw(cx, s->v[FA_ERR]);
    return false;
}

/**
 * Continue Array.fromAsync after an await; magic holds the phase and whether it was rejected.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue fa_step(JSCall* c) {
    JSContext* cx = c->cx;
    ValArray* s   = (ValArray*)vptr(js_closure_get(c->callee, 0));
    JSValue v     = ARG(0);
    bool ok = true, rejected = c->magic & FA_REJECTED;
    if (rejected && (c->magic & 7) != ST_CLOSED) {
        js_throw(cx, v);
        ok = (c->magic & 7) == ST_MAPPED && fa_close(cx, s);
    } else
        switch (c->magic & 7) {
        case ST_NEXT: {
            if (!v_obj(v)) {
                jerr_value(cx, JS_TYPE_ERROR, "Iterator result %s is not an object", v);
                ok = false;
                break;
            }
            JSValue d = jo_get(cx, as_obj(v), AK(done), v);
            if (d == JS_EXCEPTION) {
                ok = false;
                break;
            }
            if (jv_truthy(d)) {
                ok = fa_finish(cx, s);
                break;
            }
            v = jo_get(cx, as_obj(v), AK(value), v);
            if (v == JS_EXCEPTION) {
                ok = false;
                break;
            }
            if (js_is_undefined(s->v[FA_MAP])) {
                ok = fa_store(cx, s, v) ? fa_round(cx, s) : fa_close(cx, s);
                break;
            }
            JSValue args[2] = {v, s->v[FA_K]},
                    m       = jv_call(cx, s->v[FA_MAP], s->v[FA_THIS], 2, args);
            ok              = m != JS_EXCEPTION && fa_await(cx, s, m, ST_MAPPED);
            if (!ok)
                ok = fa_close(cx, s);
            break;
        }
        case ST_MAPPED:
            ok = fa_store(cx, s, v) ? fa_round(cx, s) : fa_close(cx, s);
            break;
        case ST_CLOSED:
            js_throw(cx, s->v[FA_ERR]);
            ok = false;
            break;
        case ST_LIKE:
            if (!js_is_undefined(s->v[FA_MAP])) {
                JSValue args[2] = {v, s->v[FA_K]},
                        m       = jv_call(cx, s->v[FA_MAP], s->v[FA_THIS], 2, args);
                ok              = m != JS_EXCEPTION && fa_await(cx, s, m, ST_LIKEMAPPED);
                break;
            }
            __attribute__((fallthrough));
        case ST_LIKEMAPPED:
            ok = fa_store(cx, s, v) && fa_round(cx, s);
            break;
        }
    if (!ok) {
        if (cx->rt->terminating)
            return JS_EXCEPTION;
        jp_reject_pending(cx, as_promise(s->v[FA_PROMISE]));
    }
    return JS_UNDEFINED;
}

/**
 * Look up the iterator or length, create the result and begin the first round; false on exception.
 * @param cx (JSContext*)
 * @param s (ValArray*)
 * @param ctor (JSValue)
 * @param items (JSValue)
 * @return (bool)
 */
static bool fa_start(JSContext* cx, ValArray* s, JSValue ctor, JSValue items) {
    if (!js_is_undefined(s->v[FA_MAP]) && !jv_is_callable(s->v[FA_MAP])) {
        jerr_value(cx, JS_TYPE_ERROR, "%s is not a function", s->v[FA_MAP]);
        return false;
    }
    Iter it;
    JSValue m = jv_get_method(cx, items, cx->rt->atoms[SYM_asyncIterator]), sm = JS_UNDEFINED;
    if (m == JS_EXCEPTION)
        return false;
    if (js_is_undefined(m) &&
        (sm = jv_get_method(cx, items, cx->rt->atoms[SYM_iterator])) == JS_EXCEPTION)
        return false;
    if (!js_is_undefined(m) || !js_is_undefined(sm)) {
        if (!iter_open_method(cx, items, js_is_undefined(m) ? sm : m, &it))
            return false;
        if (js_is_undefined(m)) {
            it.it   = iter_async_from_sync(cx, it.it, it.next);
            it.next = jo_get(cx, as_obj(it.it), AK(next), it.it);
        }
        s->v[FA_ITER]  = it.it;
        s->v[FA_NEXT]  = it.next;
        s->v[FA_ARRAY] = new_from(cx, ctor, 0, JS_UNDEFINED);
    } else {
        JSValue o = js_to_object(cx, items);
        i64 n;
        if (o == JS_EXCEPTION || !jv_length(cx, as_obj(o), &n))
            return false;
        s->v[FA_SRC]   = o;
        s->v[FA_LEN]   = jv_i64(n);
        s->v[FA_ARRAY] = new_from(cx, ctor, 1, jv_i64(n));
    }
    if (s->v[FA_ARRAY] == JS_EXCEPTION) {
        s->v[FA_ARRAY] = JS_UNDEFINED;
        return false;
    }
    return fa_round(cx, s);
}

/**
 * Implement Array.fromAsync; every failure rejects the returned promise.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue from_async(JSCall* c) {
    JSContext* cx    = c->cx;
    JSPromise* p     = jp_new(cx);
    ValArray* s      = valarray_new(cx->rt, FA_N);
    s->v[FA_PROMISE] = vcell(p);
    s->v[FA_MAP]     = ARG(1);
    s->v[FA_THIS]    = ARG(2);
    s->v[FA_K]       = js_int(0);
    if (!fa_start(cx, s, c->this_val, ARG(0))) {
        if (cx->rt->terminating)
            return JS_EXCEPTION;
        jp_reject_pending(cx, p);
    }
    return vcell(p);
}

enum { IT_FOREACH, IT_MAP, IT_FILTER, IT_SOME, IT_EVERY };

/**
 * An index as the argument of a callback.
 * @param k (i64)
 * @return (JSValue)
 */
INLINE JSValue index_arg(i64 k) { return LIKELY(k <= INT32_MAX) ? js_int((i32)k) : jv_i64(k); }

/**
 * Run forEach, map, filter, some or every (IT_*) over the elements of o, skipping holes.
 * @param c (JSCall*)
 * @param op (int)
 * @param o (JSObject*)
 * @return (JSValue)
 */
static JSValue each_of(JSCall* c, int op, JSObject* o) {
    JSContext* cx = c->cx;
    i64 n = LENGTH(o), k = 0, to = 0;
    JSValue f = ARG(0), t = ARG(1), v;
    FN_OR_THROW(f);
    JSObject* res = op == IT_MAP ? SPECIES(o, n) : op == IT_FILTER ? SPECIES(o, 0) : NULL;
    JSCallback cb;
    callback_begin(&cb, cx, f, t, 3);
    for (; k < n; k++) {
        TICK(JS_EXCEPTION);
        int h = peek(cx, o, k, &v);
        if (h < 0)
            return JS_EXCEPTION;
        if (!h)
            continue;
        cb.args[0] = v;
        cb.args[1] = index_arg(k);
        cb.args[2] = vcell(o);
        JSValue r  = TRY(callback_run(&cb));
        switch (op) {
        case IT_MAP:
            if (!append(cx, res, k, r))
                return JS_EXCEPTION;
            break;
        case IT_FILTER:
            if (r != JS_FALSE && (r == JS_TRUE || jv_truthy(r)) && !append(cx, res, to++, v))
                return JS_EXCEPTION;
            break;
        case IT_SOME:
            if (jv_truthy(r))
                return JS_TRUE;
            break;
        case IT_EVERY:
            if (!jv_truthy(r))
                return JS_FALSE;
            break;
        }
    }
    return res ? vcell(res) : op == IT_SOME ? JS_FALSE : op == IT_EVERY ? JS_TRUE : JS_UNDEFINED;
}

/**
 * Implement Array.prototype.forEach.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue forEach(JSCall* c) {
    JSContext* cx = c->cx;
    return each_of(c, IT_FOREACH, THIS_OBJ("forEach"));
}

/**
 * Implement Array.prototype.map.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue map_(JSCall* c) {
    JSContext* cx = c->cx;
    return each_of(c, IT_MAP, THIS_OBJ("map"));
}

/**
 * Implement Array.prototype.filter.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue filter(JSCall* c) {
    JSContext* cx = c->cx;
    return each_of(c, IT_FILTER, THIS_OBJ("filter"));
}

/**
 * Implement Array.prototype.some.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue some(JSCall* c) {
    JSContext* cx = c->cx;
    return each_of(c, IT_SOME, THIS_OBJ("some"));
}

/**
 * Implement Array.prototype.every.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue every(JSCall* c) {
    JSContext* cx = c->cx;
    return each_of(c, IT_EVERY, THIS_OBJ("every"));
}

/**
 * Implement FindViaPredicate over o; holes are visited as undefined.
 * @param c (JSCall*)
 * @param o (JSObject*)
 * @return (JSValue)
 */
static JSValue find_in(JSCall* c, JSObject* o) {
    JSContext* cx = c->cx;
    i64 n         = LENGTH(o);
    bool last     = c->magic & 2;
    FN_OR_THROW(ARG(0));
    JSCallback cb;
    callback_begin(&cb, cx, ARG(0), ARG(1), 3);
    for (i64 i = 0; i < n; i++) {
        TICK(JS_EXCEPTION);
        i64 k      = last ? n - 1 - i : i;
        JSValue v  = TRY(el(cx, o, k));
        cb.args[0] = v;
        cb.args[1] = index_arg(k);
        cb.args[2] = vcell(o);
        if (jv_truthy(TRY(callback_run(&cb))))
            return c->magic & 1 ? jv_i64(k) : v;
    }
    return c->magic & 1 ? js_int(-1) : JS_UNDEFINED;
}

/**
 * Implement find, findIndex, findLast and findLastIndex.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue find(JSCall* c) {
    JSContext* cx = c->cx;
    return find_in(c, THIS_OBJ("find"));
}

/**
 * Implement reduce and reduceRight.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue reduce(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = c->magic ? THIS_OBJ("reduceRight") : THIS_OBJ("reduce");
    i64 n = LENGTH(o), i = 0;
    FN_OR_THROW(ARG(0));
    JSValue acc = ARG(1), v;
    bool have   = c->argc >= 2;
    JSCallback cb;
    callback_begin(&cb, cx, ARG(0), JS_UNDEFINED, 4);
    for (; i < n; i++) {
        TICK(JS_EXCEPTION);
        i64 k = c->magic ? n - 1 - i : i;
        int h = peek(cx, o, k, &v);
        if (h < 0)
            return JS_EXCEPTION;
        if (!h)
            continue;
        if (!have) {
            acc  = v;
            have = true;
            continue;
        }
        cb.args[0] = acc;
        cb.args[1] = v;
        cb.args[2] = index_arg(k);
        cb.args[3] = vcell(o);
        acc        = TRY(callback_run(&cb));
    }
    return have ? acc : jerr_type(cx, "Reduce of empty array with no initial value");
}

/**
 * First index from k on whose element may equal x: elements in place that certainly differ are
 * passed over.
 * @param cx (JSContext*)
 * @param o (const JSObject*)
 * @param k (i64)
 * @param x (JSValue)
 * @return (i64)
 */
static i64 skip_unequal(JSContext* cx, const JSObject* o, i64 k, JSValue x) {
    if (o->h.flags & (OF_EXOTIC | OF_SPARSE) || js_is_double(x) || !x)
        return k;
    i64 from = k;
    if (v_obj(x)) {
        while (k < o->nelems && o->elems[k] != x && o->elems[k] &&
               !(v_obj(o->elems[k]) && vptr(o->elems[k])->flags2 & OF2_IDENTITY))
            k++;
    } else if (!js_is_cell(x)) {
        while (k < o->nelems && o->elems[k] != x && o->elems[k] && !js_is_double(o->elems[k]))
            k++;
    }
    cx->rt->budget -= (i32)MIN((k - from) >> 3, 1 << 20);
    return k;
}

/**
 * Implement indexOf (strict equality, skips holes) and includes (SameValueZero).
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue index_of(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = c->magic ? THIS_OBJ("includes") : THIS_OBJ("indexOf");
    i64 n         = LENGTH(o), k;
    JSValue x = ARG(0), v, no = c->magic ? JS_FALSE : js_int(-1);
    if (!n)
        return no;
    if (!jv_rel_index(cx, ARG(1), n, 0, &k))
        return JS_EXCEPTION;
    for (; (k = skip_unequal(cx, o, k, x)) < n; k++) {
        TICK(JS_EXCEPTION);
        if (c->magic) {
            v = TRY(el(cx, o, k));
            if (jv_same_value_zero(v, x))
                return JS_TRUE;
            continue;
        }
        if (obj_is_dense_array(o) && k >= o->nelems &&
            lib_array_plain(
                cx,
                &(JSObject){.h = o->h, .shape = o->shape, .len = o->nelems, .nelems = o->nelems}))
            return no;
        int h = peek(cx, o, k, &v);
        if (h < 0)
            return JS_EXCEPTION;
        if (h &&
            (v == x ? !js_is_double(v) || js_as_double(v) == js_as_double(v) : jv_strict_eq(v, x)))
            return jv_i64(k);
    }
    return no;
}

/**
 * Implement Array.prototype.lastIndexOf.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue last_index_of(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("lastIndexOf");
    i64 n         = LENGTH(o);
    if (!n)
        return js_int(-1);
    f64 d = (f64)(n - 1);
    if (c->argc > 1 && !jv_to_integer(cx, ARG(1), &d))
        return JS_EXCEPTION;
    if (d < 0)
        d += (f64)n;
    JSValue v;
    for (i64 k = d < 0 ? -1 : (i64)MIN(d, (f64)(n - 1)); k >= 0; k--) {
        TICK(JS_EXCEPTION);
        int h = peek(cx, o, k, &v);
        if (h < 0)
            return JS_EXCEPTION;
        if (h && jv_strict_eq(v, ARG(0)))
            return jv_i64(k);
    }
    return js_int(-1);
}

/**
 * Implement Array.prototype.at.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue at(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("at");
    i64 n         = LENGTH(o);
    f64 d;
    if (!jv_to_integer(cx, ARG(0), &d))
        return JS_EXCEPTION;
    if (d < 0)
        d += (f64)n;
    return d < 0 || d >= (f64)n ? JS_UNDEFINED : el(cx, o, (i64)d);
}

/**
 * Implement Array.prototype.push.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue push(JSCall* c) {
    JSContext* cx = c->cx;
    if (LIKELY(v_class(c->this_val, C_ARRAY) && lib_array_plain(cx, as_obj(c->this_val)))) {
        JSObject* a = as_obj(c->this_val);
        for (int i = 0; i < c->argc; i++)
            jo_array_push(cx, a, c->argv[i]);
        return jv_i64(a->len);
    }
    JSObject* o = THIS_OBJ("push");
    i64 n       = LENGTH(o);
    if (n + c->argc > IDX_MAX)
        return jerr_type(
            cx, "Pushing %d elements on an array-like of length %lld is disallowed by ECMA-262",
            c->argc, (long long)n);
    for (int i = 0; i < c->argc; i++)
        if (!put(cx, o, n++, c->argv[i]))
            return JS_EXCEPTION;
    return put_len(cx, o, n) ? jv_i64(n) : JS_EXCEPTION;
}

/**
 * Implement Array.prototype.pop.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue pop(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("pop");
    if (LIKELY(o->h.cls == C_ARRAY && lib_array_plain(cx, o) && o->len && o->elems[o->len - 1])) {
        JSValue v           = o->elems[--o->nelems];
        o->elems[o->nelems] = JS_EMPTY;
        o->len              = o->nelems;
        return v;
    }
    i64 n = LENGTH(o);
    if (!n)
        return put_len(cx, o, 0) ? JS_UNDEFINED : JS_EXCEPTION;
    JSValue v = TRY(el(cx, o, n - 1));
    return del(cx, o, n - 1) && put_len(cx, o, n - 1) ? v : JS_EXCEPTION;
}

/**
 * Generic move of `n` elements; holes travel as deletions.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param to (i64)
 * @param from_ (i64)
 * @param n (i64)
 * @return (bool)
 */
static bool move(JSContext* cx, JSObject* o, i64 to, i64 from_, i64 n) {
    bool back = from_ < to;
    for (i64 j = 0; j < n; j++) {
        TICK(false);
        i64 i = back ? n - 1 - j : j;
        JSValue v;
        int h = peek(cx, o, from_ + i, &v);
        if (h < 0 || !(h ? put(cx, o, to + i, v) : del(cx, o, to + i)))
            return false;
    }
    return true;
}

/**
 * Implement Array.prototype.shift.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue shift(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("shift");
    if (LIKELY(o->h.cls == C_ARRAY && lib_array_plain(cx, o) && o->len)) {
        JSValue v = o->elems[0];
        memmove(o->elems, o->elems + 1, (size_t)(o->nelems - 1) * 8);
        o->elems[--o->nelems] = JS_EMPTY;
        o->len                = o->nelems;
        return v ? v : JS_UNDEFINED;
    }
    i64 n = LENGTH(o);
    if (!n)
        return put_len(cx, o, 0) ? JS_UNDEFINED : JS_EXCEPTION;
    JSValue v = TRY(el(cx, o, 0));
    return move(cx, o, 0, 1, n - 1) && del(cx, o, n - 1) && put_len(cx, o, n - 1) ? v
                                                                                  : JS_EXCEPTION;
}

/**
 * Implement Array.prototype.unshift.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue unshift(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("unshift");
    u32 k         = (u32)c->argc;
    if (k && o->h.cls == C_ARRAY && lib_array_plain(cx, o) && o->nelems < JSTR_MAX) {
        jo_elems_reserve(cx, o, o->nelems + k);
        memmove(o->elems + k, o->elems, (size_t)o->nelems * 8);
        memcpy(o->elems, c->argv, (size_t)k * 8);
        o->len = o->nelems += k;
        return jv_i64(o->len);
    }
    i64 n = LENGTH(o);
    if (k) {
        if (n + k > IDX_MAX)
            return jerr_type(
                cx,
                "Unshifting %u elements on an array-like of length %lld is disallowed by ECMA-262",
                k, (long long)n);
        if (!move(cx, o, k, 0, n))
            return JS_EXCEPTION;
        for (u32 i = 0; i < k; i++)
            if (!put(cx, o, i, c->argv[i]))
                return JS_EXCEPTION;
    }
    return put_len(cx, o, n + k) ? jv_i64(n + k) : JS_EXCEPTION;
}

/**
 * Implement Array.prototype.slice.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue slice(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("slice");
    i64 n = LENGTH(o), k, end, to = 0;
    if (!jv_rel_index(cx, ARG(0), n, 0, &k) || !jv_rel_index(cx, ARG(1), n, n, &end))
        return JS_EXCEPTION;
    JSObject* a = SPECIES(o, MAX(end - k, 0));
    if (end > k && lib_array_plain(cx, o) && end <= o->nelems && a->shape == cx->sh_array &&
        !a->nelems && !(a->h.flags & OF_SPARSE) && !a->h.flags2) {
        jo_elems_reserve(cx, a, (u32)(end - k));
        memcpy(a->elems, o->elems + k, (size_t)(end - k) * 8);
        a->nelems = a->len = (u32)(end - k);
        return vcell(a);
    }
    for (; k < end; k++, to++) {
        TICK(JS_EXCEPTION);
        JSValue v;
        int h = peek(cx, o, k, &v);
        if (h < 0 || (h && !append(cx, a, to, v)))
            return JS_EXCEPTION;
    }
    return put_len(cx, a, to) ? vcell(a) : JS_EXCEPTION;
}

/**
 * Splice a plain array in place, moving the cnt removed elements into the empty array a.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param a (JSObject*)
 * @param start (i64)
 * @param cnt (i64)
 * @param values (const JSValue*)
 * @param ins (i64)
 * @return (void)
 */
static void splice_dense(JSContext* cx, JSObject* o, JSObject* a, i64 start, i64 cnt,
                         const JSValue* values, i64 ins) {
    i64 n = o->len;
    if (cnt) {
        jo_elems_reserve(cx, a, (u32)cnt);
        memcpy(a->elems, o->elems + start, (size_t)cnt * 8);
        a->nelems = a->len = (u32)cnt;
    }
    jo_elems_reserve(cx, o, (u32)(n + ins - cnt));
    memmove(o->elems + start + ins, o->elems + start + cnt, (size_t)(n - start - cnt) * 8);
    if (ins)
        memcpy(o->elems + start, values, (size_t)ins * 8);
    if (ins < cnt)
        memset(o->elems + n + ins - cnt, 0, (size_t)(cnt - ins) * 8);
    o->nelems = o->len = (u32)(n + ins - cnt);
}

/**
 * Number of elements splice removes, of rest from the start position on; false on exception.
 * @param c (JSCall*)
 * @param rest (i64)
 * @param cnt (i64*)
 * @return (bool)
 */
static bool delete_count(JSCall* c, i64 rest, i64* cnt) {
    f64 d;
    if (c->argc < 2) {
        *cnt = c->argc ? rest : 0;
        return true;
    }
    if (!jv_to_integer(c->cx, ARG(1), &d))
        return false;
    *cnt = (i64)CLAMP(d, 0, (f64)rest);
    return true;
}

/**
 * Implement Array.prototype.splice.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue splice(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("splice");
    i64 n = LENGTH(o), start, ins = MAX(c->argc - 2, 0), cnt;
    if (!jv_rel_index(cx, ARG(0), n, 0, &start))
        return JS_EXCEPTION;
    if (!delete_count(c, n - start, &cnt))
        return JS_EXCEPTION;
    if (n + ins - cnt > IDX_MAX)
        return jerr_type(cx,
                         "Splicing beyond the maximum array-like length is disallowed by ECMA-262");
    JSObject* a = SPECIES(o, cnt);
    if (lib_array_plain(cx, o) && o->len == n && n + ins < JSTR_MAX && a->shape == cx->sh_array &&
        !a->nelems && !(a->h.flags & OF_SPARSE) && !a->h.flags2 && a != o) {
        splice_dense(cx, o, a, start, cnt, ins ? c->argv + 2 : NULL, ins);
        return vcell(a);
    }
    for (i64 i = 0; i < cnt; i++) {
        TICK(JS_EXCEPTION);
        JSValue v;
        int h = peek(cx, o, start + i, &v);
        if (h < 0 || (h && !append(cx, a, i, v)))
            return JS_EXCEPTION;
    }
    if (!put_len(cx, a, cnt))
        return JS_EXCEPTION;
    if (ins != cnt && !move(cx, o, start + ins, start + cnt, n - start - cnt))
        return JS_EXCEPTION;
    for (i64 k = n; k > n - cnt + ins; k--) {
        TICK(JS_EXCEPTION);
        if (!del(cx, o, k - 1))
            return JS_EXCEPTION;
    }
    for (i64 i = 0; i < ins; i++)
        if (!put(cx, o, start + i, c->argv[i + 2]))
            return JS_EXCEPTION;
    return put_len(cx, o, n - cnt + ins) ? vcell(a) : JS_EXCEPTION;
}

/**
 * Implement Array.prototype.concat, honouring Symbol.isConcatSpreadable.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue concat(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject *o = THIS_OBJ("concat"), *a = SPECIES(o, 0);
    i64 n = 0;
    for (int i = -1; i < c->argc; i++) {
        JSValue e  = i < 0 ? vcell(o) : c->argv[i], v;
        int spread = 0;
        if (v_obj(e)) {
            JSValue s = TRY(jo_get(cx, as_obj(e), cx->rt->atoms[SYM_isConcatSpreadable], e));
            spread    = js_is_undefined(s) ? jv_is_array(cx, e) : jv_truthy(s);
            if (spread < 0)
                return JS_EXCEPTION;
        }
        if (!spread) {
            if (n >= IDX_MAX)
                return jerr_type(cx, "Array length exceeds the maximum safe integer");
            if (!append(cx, a, n++, e))
                return JS_EXCEPTION;
            continue;
        }
        JSObject* s = as_obj(e);
        i64 len     = LENGTH(s);
        if (n + len > IDX_MAX)
            return jerr_type(cx, "Array length exceeds the maximum safe integer");
        for (i64 k = 0; k < len; k++, n++) {
            TICK(JS_EXCEPTION);
            int h = peek(cx, s, k, &v);
            if (h < 0 || (h && !append(cx, a, n, v)))
                return JS_EXCEPTION;
        }
    }
    return put_len(cx, a, n) ? vcell(a) : JS_EXCEPTION;
}

/**
 * Implement FlattenIntoArray: append at *n, mapping by f unless undefined; false on exception.
 * @param cx (JSContext*)
 * @param to (JSObject*)
 * @param n (i64*)
 * @param src (JSObject*)
 * @param len (i64)
 * @param depth (f64)
 * @param f (JSValue)
 * @param t (JSValue)
 * @return (bool)
 */
static bool flatten(JSContext* cx, JSObject* to, i64* n, JSObject* src, i64 len, f64 depth,
                    JSValue f, JSValue t) {
    CHECK_STACK(cx, false);
    for (i64 k = 0; k < len; k++) {
        TICK(false);
        JSValue v;
        int h = peek(cx, src, k, &v), arr = 0;
        if (h < 0)
            return false;
        if (!h)
            continue;
        if (!js_is_undefined(f)) {
            JSValue a[3] = {v, jv_i64(k), vcell(src)};
            v            = jv_call(cx, f, t, 3, a);
            if (v == JS_EXCEPTION)
                return false;
        }
        if (depth > 0 && (arr = jv_is_array(cx, v)) < 0)
            return false;
        if (arr) {
            i64 m;
            if (!jv_length(cx, as_obj(v), &m) ||
                !flatten(cx, to, n, as_obj(v), m, depth - 1, JS_UNDEFINED, JS_UNDEFINED))
                return false;
        } else if (!append(cx, to, (*n)++, v))
            return false;
    }
    return true;
}

/**
 * Implement Array.prototype.flat.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue flat(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("flat");
    i64 len = LENGTH(o), n = 0;
    f64 d = 1;
    if (!js_is_undefined(ARG(0)) && !jv_to_integer(cx, ARG(0), &d))
        return JS_EXCEPTION;
    JSObject* a = SPECIES(o, 0);
    return flatten(cx, a, &n, o, len, d, JS_UNDEFINED, JS_UNDEFINED) ? vcell(a) : JS_EXCEPTION;
}

/**
 * Implement Array.prototype.flatMap.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue flat_map(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("flatMap");
    i64 len = LENGTH(o), n = 0;
    if (!jv_is_callable(ARG(0)))
        return jerr_type(cx, "flatMap mapper function is not callable");
    JSObject* a = SPECIES(o, 0);
    return flatten(cx, a, &n, o, len, 1, ARG(0), ARG(1)) ? vcell(a) : JS_EXCEPTION;
}

/**
 * Implement Array.prototype.with.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue with(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("with");
    i64 n         = LENGTH(o);
    f64 d;
    if (!jv_to_integer(cx, ARG(0), &d))
        return JS_EXCEPTION;
    if (d < 0)
        d += (f64)n;
    if (d < 0 || d >= (f64)n)
        return jerr_value(cx, JS_RANGE_ERROR, "Invalid index : %s", ARG(0));
    JSObject* a = CREATE(n);
    for (i64 i = 0; i < n; i++) {
        TICK(JS_EXCEPTION);
        JSValue v = i == (i64)d ? ARG(1) : TRY(el(cx, o, i));
        append(cx, a, i, v);
    }
    return vcell(a);
}

/**
 * Implement Array.prototype.toReversed.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue to_reversed(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("toReversed");
    i64 n         = LENGTH(o);
    JSObject* a   = CREATE(n);
    for (i64 i = 0; i < n; i++) {
        TICK(JS_EXCEPTION);
        append(cx, a, i, TRY(el(cx, o, n - 1 - i)));
    }
    return vcell(a);
}

/**
 * Implement Array.prototype.toSpliced.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue to_spliced(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("toSpliced");
    i64 n = LENGTH(o), start, ins = MAX(c->argc - 2, 0), skip, w = 0;
    if (!jv_rel_index(cx, ARG(0), n, 0, &start))
        return JS_EXCEPTION;
    if (c->argc < 2)
        skip = c->argc ? n - start : 0;
    else {
        f64 d;
        if (!jv_to_integer(cx, ARG(1), &d))
            return JS_EXCEPTION;
        skip = d<0 ? 0 : d>(f64)(n - start) ? n - start : (i64)d;
    }
    if (n + ins - skip > IDX_MAX)
        return jerr_type(cx, "Array length exceeds the maximum safe integer");
    JSObject* a = CREATE(n + ins - skip);
    for (i64 i = 0; i < start; i++) {
        TICK(JS_EXCEPTION);
        append(cx, a, w++, TRY(el(cx, o, i)));
    }
    for (i64 i = 0; i < ins; i++)
        append(cx, a, w++, c->argv[i + 2]);
    for (i64 i = start + skip; i < n; i++) {
        TICK(JS_EXCEPTION);
        append(cx, a, w++, TRY(el(cx, o, i)));
    }
    return vcell(a);
}

/**
 * Implement Array.prototype.fill.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue fill(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("fill");
    i64 n         = LENGTH(o), k, end;
    if (!jv_rel_index(cx, ARG(1), n, 0, &k) || !jv_rel_index(cx, ARG(2), n, n, &end))
        return JS_EXCEPTION;
    if (k == 0 && obj_is_dense_array(o) && !o->nelems && end == o->len && end <= 1 << 26) {
        JSObject shape = *o;
        shape.len      = 0;
        if (lib_array_plain(cx, &shape)) {
            jo_elems_reserve(cx, o, (u32)end);
            for (; k < end; k++)
                o->elems[k] = ARG(0);
            o->nelems = (u32)end;
            return vcell(o);
        }
    }
    for (; k < end; k++) {
        TICK(JS_EXCEPTION);
        if (!put(cx, o, k, ARG(0)))
            return JS_EXCEPTION;
    }
    return vcell(o);
}

/**
 * Implement Array.prototype.reverse; holes move with the elements.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue reverse(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("reverse");
    i64 n         = LENGTH(o);
    for (i64 lo = 0; lo < n / 2; lo++) {
        TICK(JS_EXCEPTION);
        i64 hi = n - 1 - lo;
        JSValue a, b;
        int ha = peek(cx, o, lo, &a), hb;
        if (ha < 0 || (hb = peek(cx, o, hi, &b)) < 0)
            return JS_EXCEPTION;
        if (hb && !put(cx, o, lo, b))
            return JS_EXCEPTION;
        if (ha && !hb && !del(cx, o, lo))
            return JS_EXCEPTION;
        if (ha && !put(cx, o, hi, a))
            return JS_EXCEPTION;
        if (hb && !ha && !del(cx, o, hi))
            return JS_EXCEPTION;
    }
    return vcell(o);
}

/**
 * Implement Array.prototype.copyWithin.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue copy_within(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("copyWithin");
    i64 n         = LENGTH(o), to, k, end;
    if (!jv_rel_index(cx, ARG(0), n, 0, &to) || !jv_rel_index(cx, ARG(1), n, 0, &k) ||
        !jv_rel_index(cx, ARG(2), n, n, &end))
        return JS_EXCEPTION;
    i64 cnt = MIN(end - k, n - to);
    if (cnt > 0 && k < to && to < k + cnt)
        return move(cx, o, to, k, cnt) ? vcell(o) : JS_EXCEPTION;
    for (i64 i = 0; i < cnt; i++) {
        TICK(JS_EXCEPTION);
        JSValue v;
        int h = peek(cx, o, k + i, &v);
        if (h < 0 || !(h ? put(cx, o, to + i, v) : del(cx, o, to + i)))
            return JS_EXCEPTION;
    }
    return vcell(o);
}

typedef struct SortCx {
    JSContext* cx;
    JSValue cmp;
    int numeric;
    JSCallback cb;
} SortCx;

/**
 * A number stored as a double even when it is an integer, unlike js_number.
 * @param d (f64)
 * @return (JSValue)
 */
static inline JSValue as_stored_double(f64 d) {
    JSValue v;
    memcpy(&v, &d, 8);
    return v + JS_DOUBLE_OFFSET;
}

/**
 * Compare strings or call the comparator: 1 when a must come after b, 0 when not, -1 when the
 * comparator threw.
 * @param s (SortCx*)
 * @param a (const JSValue*)
 * @param b (const JSValue*)
 * @return (int)
 */
static int after_by_call(SortCx* s, const JSValue* a, const JSValue* b) {
    JSContext* cx = s->cx;
    if (js_is_undefined(s->cmp))
        return jstr_cmp(cx->rt, as_str(a[0]), as_str(b[0])) > 0;
    s->cb.args[0] = a[1];
    s->cb.args[1] = b[1];
    JSValue r     = callback_run(&s->cb);
    if (r == JS_EXCEPTION)
        return -1;
    if (js_is_int(r))
        return js_as_int(r) > 0;
    f64 d;
    return jv_to_num(cx, r, &d) ? d > 0 : -1;
}

/**
 * 1 when a must come after b, 0 when not, -1 when the comparator threw.
 * @param s (SortCx*)
 * @param a (const JSValue*)
 * @param b (const JSValue*)
 * @return (int)
 */
INLINE int after(SortCx* s, const JSValue* a, const JSValue* b) {
    if (s->numeric)
        return js_as_double(a[0]) > js_as_double(b[0]);
    return after_by_call(s, a, b);
}

/**
 * Sort n (key, value) pairs of a stably with scratch space t; false when the comparator threw.
 * @param s (SortCx*)
 * @param a (ValArray*)
 * @param t (ValArray*)
 * @param n (size_t)
 * @return (bool)
 */
static bool merge_sort(SortCx* s, ValArray* a, ValArray* t, size_t n) {
    JSValue *v = a->v, *w = t->v;
    for (size_t lo = 0; lo < n; lo += 8)
        for (size_t i = lo + 1, hi = MIN(lo + 8, n); i < hi; i++) {
            JSValue x[2] = {v[i * 2], v[i * 2 + 1]};
            size_t j     = i;
            for (; j > lo; j--) {
                int r = after(s, &v[(j - 1) * 2], x);
                if (r < 0)
                    return false;
                if (!r)
                    break;
                v[j * 2]     = v[(j - 1) * 2];
                v[j * 2 + 1] = v[(j - 1) * 2 + 1];
            }
            v[j * 2]     = x[0];
            v[j * 2 + 1] = x[1];
        }
    for (size_t width = 8; width < n; width *= 2) {
        for (size_t lo = 0; lo < n; lo += width * 2) {
            size_t mid = MIN(lo + width, n), hi = MIN(lo + width * 2, n), i = lo, j = mid, k = lo;
            if (mid < hi) {
                int r = after(s, &v[(mid - 1) * 2], &v[mid * 2]);
                if (r < 0)
                    return false;
                if (!r) {
                    memcpy(&w[lo * 2], &v[lo * 2], (hi - lo) * 16);
                    continue;
                }
            }
            while (i < mid && j < hi) {
                int r = after(s, &v[i * 2], &v[j * 2]);
                if (r < 0)
                    return false;
                size_t from_ = r ? j++ : i++;
                w[k * 2]     = v[from_ * 2];
                w[k * 2 + 1] = v[from_ * 2 + 1];
                k++;
            }
            memcpy(&w[k * 2], &v[i * 2], (mid - i) * 16);
            k += mid - i;
            memcpy(&w[k * 2], &v[j * 2], (hi - j) * 16);
        }
        JSValue* x = v;
        v          = w;
        w          = x;
    }
    if (v != a->v)
        memcpy(a->v, v, n * 16);
    return true;
}

/**
 * Reads `n` elements and sorts them.
 * @param cx (JSContext*)
 * @param o (JSObject*)
 * @param n (i64)
 * @param cmp (JSValue)
 * @param skip_holes (bool)
 * @param count (size_t*)
 * @param undefs (size_t*)
 * @return (ValArray*)
 */
static ValArray* sorted(JSContext* cx, JSObject* o, i64 n, JSValue cmp, bool skip_holes,
                        size_t* count, size_t* undefs) {
    JList l  = {0};
    size_t m = 0, u = 0;
    SortCx s = {cx, cmp, vm_is_difference(cx, cmp), {0}};
    for (i64 k = 0; k < n; k++) {
        TICK(NULL);
        JSValue v;
        if (skip_holes) {
            int h = peek(cx, o, k, &v);
            if (h < 0)
                return NULL;
            if (!h)
                continue;
        } else if ((v = el(cx, o, k)) == JS_EXCEPTION)
            return NULL;
        if (js_is_undefined(v)) {
            u++;
            continue;
        }
        if (!js_is_number(v))
            s.numeric = 0;
        jlist_push(cx, &l, JS_UNDEFINED);
        jlist_push(cx, &l, v);
        m++;
    }
    if (!l.a)
        l.a = valarray_new(cx->rt, 2);
    if (js_is_undefined(cmp))
        for (size_t i = 0; i < m; i++) {
            TICK(NULL);
            JSValue x = jv_to_str(cx, l.a->v[i * 2 + 1]);
            if (x == JS_EXCEPTION)
                return NULL;
            l.a->v[i * 2] = vcell(jstr_flat(cx->rt, as_str(x)));
        }
    for (size_t i = 0; s.numeric && i < m; i++) {
        f64 d         = js_as_number(l.a->v[i * 2 + 1]) * s.numeric;
        l.a->v[i * 2] = as_stored_double(d);
    }
    ValArray* t = m > 8 ? valarray_new(cx->rt, (u32)m * 2) : l.a;
    callback_begin(&s.cb, cx, cmp, JS_UNDEFINED, 2);
    if (!merge_sort(&s, l.a, t, m))
        return NULL;
    *count  = m;
    *undefs = u;
    return l.a;
}

#define CHECK_CMP(f)                                                                               \
    do {                                                                                           \
        if (!js_is_undefined(f) && !jv_is_callable(f))                                             \
            return jerr_type(cx,                                                                   \
                             "The comparison function must be either a function or undefined");    \
    } while (0)

typedef struct NumPair {
    u64 key;
    JSValue val;
} NumPair;

/**
 * Scatter one radix pass over u32 keys; false when all keys share one bucket.
 * @param src (const u32*)
 * @param dst (u32*)
 * @param n (size_t)
 * @param cnt (u32*)
 * @param buckets (int)
 * @param shift (int)
 * @param mask (u32)
 * @return (bool)
 */
static bool radix_pass_u32(const u32* src, u32* dst, size_t n, u32* cnt, int buckets, int shift,
                           u32 mask) {
    if (cnt[(src[0] >> shift) & mask] == (u32)n)
        return false;
    u32 sum = 0;
    for (int b = 0; b < buckets; b++) {
        u32 c  = cnt[b];
        cnt[b] = sum;
        sum += c;
    }
    for (size_t i = 0; i < n; i++) {
        u32 k                           = src[i];
        dst[cnt[(k >> shift) & mask]++] = k;
    }
    return true;
}

/**
 * Sort n u32 keys in ascending order with a 3-pass 11-bit LSD radix sort.
 * @param a (u32*)
 * @param tmp (u32*)
 * @param n (size_t)
 * @return (void)
 */
static void radix_sort_u32(u32* a, u32* tmp, size_t n) {
    u32 c0[2048] = {0}, c1[2048] = {0}, c2[1024] = {0};
    for (size_t i = 0; i < n; i++) {
        u32 k = a[i];
        c0[k & 0x7FFu]++;
        c1[(k >> 11) & 0x7FFu]++;
        c2[k >> 22]++;
    }
    u32 *src = a, *dst = tmp;
    if (radix_pass_u32(src, dst, n, c0, 2048, 0, 0x7FFu)) {
        u32* s = src;
        src    = dst;
        dst    = s;
    }
    if (radix_pass_u32(src, dst, n, c1, 2048, 11, 0x7FFu)) {
        u32* s = src;
        src    = dst;
        dst    = s;
    }
    if (radix_pass_u32(src, dst, n, c2, 1024, 22, 0x3FFu)) {
        u32* s = src;
        src    = dst;
        dst    = s;
    }
    if (src != a)
        memcpy(a, src, n * sizeof(u32));
}

/**
 * Map a non-NaN double to a monotonically ordered u64 key, unifying -0 and +0.
 * @param d (f64)
 * @param dir (int)
 * @return (u64)
 */
static inline u64 double_sort_key(f64 d, int dir) {
    d *= dir;
    if (d == 0.0)
        d = 0.0;
    u64 bits;
    memcpy(&bits, &d, 8);
    return bits ^ (bits >> 63 ? ~0ull : 1ull << 63);
}

/**
 * Scatter one 8-bit LSD radix pass over (key, value) pairs; false when one bucket holds all.
 * @param src (const NumPair*)
 * @param dst (NumPair*)
 * @param n (size_t)
 * @param cnt (u32*)
 * @param shift (int)
 * @return (bool)
 */
static bool radix_pass_pair(const NumPair* src, NumPair* dst, size_t n, u32* cnt, int shift) {
    if (cnt[(src[0].key >> shift) & 0xFFu] == (u32)n)
        return false;
    u32 sum = 0;
    for (int b = 0; b < 256; b++) {
        u32 c  = cnt[b];
        cnt[b] = sum;
        sum += c;
    }
    for (size_t i = 0; i < n; i++)
        dst[cnt[(src[i].key >> shift) & 0xFFu]++] = src[i];
    return true;
}

/**
 * Stably sort n (key, value) pairs by ascending u64 key.
 * @param a (NumPair*)
 * @param n (size_t)
 * @return (void)
 */
static void sort_num_pairs(NumPair* a, size_t n) {
    if (n <= 64) {
        for (size_t i = 1; i < n; i++) {
            NumPair x = a[i];
            size_t j  = i;
            for (; j > 0 && a[j - 1].key > x.key; j--)
                a[j] = a[j - 1];
            a[j] = x;
        }
        return;
    }
    u32 hist[8][256] = {0};
    for (size_t i = 0; i < n; i++) {
        u64 k = a[i].key;
        for (int p = 0; p < 8; p++)
            hist[p][(k >> (p * 8)) & 0xFFu]++;
    }
    NumPair* tmp = xmalloc(n * sizeof(NumPair));
    NumPair *src = a, *dst = tmp;
    for (int p = 0; p < 8; p++)
        if (radix_pass_pair(src, dst, n, hist[p], p * 8)) {
            NumPair* s = src;
            src        = dst;
            dst        = s;
        }
    if (src != a)
        memcpy(a, src, n * sizeof(NumPair));
    free(tmp);
}

/**
 * Sort n dense JS integer elements in place using radix or insertion sort.
 * @param v (JSValue*)
 * @param n (size_t)
 * @param dir (int)
 * @return (void)
 */
static void sort_dense_ints(JSValue* v, size_t n, int dir) {
    u32 mask = dir > 0 ? 0x80000000u : 0x7FFFFFFFu;
    if (n <= 64) {
        u32 keys[64];
        for (size_t i = 0; i < n; i++)
            keys[i] = (u32)js_as_int(v[i]) ^ mask;
        for (size_t i = 1; i < n; i++) {
            u32 x    = keys[i];
            size_t j = i;
            for (; j > 0 && keys[j - 1] > x; j--)
                keys[j] = keys[j - 1];
            keys[j] = x;
        }
        for (size_t i = 0; i < n; i++)
            v[i] = JS_TAG_INT | (keys[i] ^ mask);
        return;
    }
    u32* keys = xmalloc(n * 2 * sizeof(u32));
    for (size_t i = 0; i < n; i++)
        keys[i] = (u32)js_as_int(v[i]) ^ mask;
    radix_sort_u32(keys, keys + n, n);
    for (size_t i = 0; i < n; i++)
        v[i] = JS_TAG_INT | (keys[i] ^ mask);
    free(keys);
}

/**
 * Stably sort n dense numeric elements in place; false on holes, non-numbers or NaN.
 * @param v (JSValue*)
 * @param n (size_t)
 * @param dir (int)
 * @return (bool)
 */
static bool sort_numeric_dense(JSValue* v, size_t n, int dir) {
    bool all_int = true;
    for (size_t i = 0; i < n; i++) {
        JSValue x = v[i];
        if (!x || !js_is_number(x))
            return false;
        if (!js_is_int(x))
            all_int = false;
    }
    if (all_int) {
        sort_dense_ints(v, n, dir);
        return true;
    }
    NumPair* pairs = xmalloc(n * sizeof(NumPair));
    for (size_t i = 0; i < n; i++) {
        f64 d = js_as_number(v[i]);
        if (d != d) {
            free(pairs);
            return false;
        }
        pairs[i].key = double_sort_key(d, dir);
        pairs[i].val = v[i];
    }
    sort_num_pairs(pairs, n);
    for (size_t i = 0; i < n; i++)
        v[i] = pairs[i].val;
    free(pairs);
    return true;
}

/**
 * Implement Array.prototype.sort: values, then undefined, then holes.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue sort(JSCall* c) {
    JSContext* cx = c->cx;
    CHECK_CMP(ARG(0));
    JSObject* o = THIS_OBJ("sort");
    i64 n = LENGTH(o), k = 0;
    if (n < 2)
        return vcell(o);
    int dir = vm_is_difference(cx, ARG(0));
    if (dir && !(o->h.flags & (OF_EXOTIC | OF_SPARSE)) && !o->h.flags2 && n <= (i64)o->nelems &&
        sort_numeric_dense(o->elems, (size_t)n, dir)) {
        if (UNLIKELY((cx->rt->budget -= n) < 0) && !jerr_interrupt(cx))
            return JS_EXCEPTION;
        return vcell(o);
    }
    size_t m, u;
    ValArray* a = sorted(cx, o, n, ARG(0), true, &m, &u);
    if (!a)
        return JS_EXCEPTION;
    for (; k < (i64)m; k++)
        if (!put(cx, o, k, a->v[k * 2 + 1]))
            return JS_EXCEPTION;
    for (; k < (i64)(m + u); k++)
        if (!put(cx, o, k, JS_UNDEFINED))
            return JS_EXCEPTION;
    for (; k < n; k++) {
        TICK(JS_EXCEPTION);
        if (!del(cx, o, k))
            return JS_EXCEPTION;
    }
    return vcell(o);
}

/**
 * Implement Array.prototype.toSorted; holes become undefined.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue to_sorted(JSCall* c) {
    JSContext* cx = c->cx;
    CHECK_CMP(ARG(0));
    JSObject* o   = THIS_OBJ("toSorted");
    i64 n         = LENGTH(o);
    JSObject* res = CREATE(n);
    size_t m, u;
    ValArray* a = sorted(cx, o, n, ARG(0), false, &m, &u);
    if (!a)
        return JS_EXCEPTION;
    for (size_t k = 0; k < (size_t)n; k++)
        append(cx, res, (i64)k, k < m ? a->v[k * 2 + 1] : JS_UNDEFINED);
    return vcell(res);
}

typedef struct JoinFrame {
    JSObject* o;
    struct JoinFrame* up;
} JoinFrame;

/**
 * Join n elements, by toLocaleString when locale; "" for an array that is being joined already.
 * @param c (JSCall*)
 * @param o (JSObject*)
 * @param n (i64)
 * @param sep (JSString*)
 * @param locale (bool)
 * @return (JSValue)
 */
static JSValue join_with(JSCall* c, JSObject* o, i64 n, JSString* sep, bool locale) {
    JSContext* cx = c->cx;

    JoinFrame **top = (JoinFrame**)&cx->rt->join_stack, fr = {o, *top};
    for (JoinFrame* f = *top; f; f = f->up)
        if (f->o == o)
            return AK(empty);
    CHECK_STACK(cx, JS_EXCEPTION);
    *top       = &fr;
    StrBuild b = {0};
    JSValue v  = JS_UNDEFINED;
    for (i64 k = 0; k < n && !b.overflow; k++) {
        if (UNLIKELY(--cx->rt->budget < 0) && !jerr_interrupt(cx)) {
            v = JS_EXCEPTION;
            break;
        }
        if (k && jstr_len(sep))
            sb_put_str(cx->rt, &b, sep);
        v = el(cx, o, k);
        if (v == JS_EXCEPTION)
            break;
        if (js_is_nullish(v))
            continue;
        if (locale) {
            JSValue a[2] = {ARG(0), ARG(1)};
            v            = jv_invoke(cx, v, AK(toLocaleString), 2, a);
            if (v == JS_EXCEPTION)
                break;
        }
        if (!v_str(v) && (v = jv_to_str(cx, v)) == JS_EXCEPTION)
            break;
        sb_put_str(cx->rt, &b, as_str(v));
    }
    *top = fr.up;
    if (v == JS_EXCEPTION) {
        sb_free(&b);
        return v;
    }
    return sb_done(cx, &b);
}

/**
 * Implement Array.prototype.join.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue join(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("join");
    i64 n         = LENGTH(o);
    JSValue sep   = js_is_undefined(ARG(0)) ? AK(comma) : TRY(jv_to_str(cx, ARG(0)));
    return join_with(c, o, n, jstr_flat(cx->rt, as_str(sep)), false);
}

/**
 * Implement Array.prototype.toString: join(), or Object's toString when that is missing.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue to_string(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("toString");
    JSValue f     = TRY(jo_get(cx, o, AK(join), vcell(o)));
    return jv_call(cx, jv_is_callable(f) ? f : cx->in[I_ObjProto_toString], vcell(o), 0, NULL);
}

/**
 * Implement Array.prototype.toLocaleString, separated by commas.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue to_locale_string(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = THIS_OBJ("toLocaleString");
    return join_with(c, o, LENGTH(o), as_str(AK(comma)), true);
}

/**
 * Implement keys, values and entries.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue iterate(JSCall* c) {
    JSContext* cx = c->cx;
    JSObject* o   = c->magic == 0   ? THIS_OBJ("keys")
                    : c->magic == 1 ? THIS_OBJ("values")
                                    : THIS_OBJ("entries");
    return iter_array(cx, vcell(o), c->magic);
}

/**
 * Install Array and its prototype, and record the intrinsics the fast paths compare with.
 * @param cx (JSContext*)
 * @return (void)
 */
void lib_array(JSContext* cx) {
    JSValue p = cx->in[I_ArrayPrototype], f = jb_class(cx, "Array", array_ctor, 1, 0, JB_CTOR,
                                                       I_Array, I_ArrayPrototype, p, JS_UNDEFINED);
    static const JSPropDef st[] = {
        JS_METHOD("isArray", is_array, 1, 0), JS_METHOD("from", from, 1, 0),
        JS_METHOD("fromAsync", from_async, 1, 0), JS_METHOD("of", of, 0, 0),
        JS_GETTER("@@species", lib_species, 0)};
    static const JSPropDef pr[] = {
        JS_METHOD("at", at, 1, 0),
        JS_METHOD("concat", concat, 1, 0),
        JS_METHOD("copyWithin", copy_within, 2, 0),
        JS_METHOD("fill", fill, 1, 0),
        JS_METHOD("find", find, 1, 0),
        JS_METHOD("findIndex", find, 1, 1),
        JS_METHOD("findLast", find, 1, 2),
        JS_METHOD("findLastIndex", find, 1, 3),
        JS_METHOD("lastIndexOf", last_index_of, 1, 0),
        JS_METHOD("pop", pop, 0, 0),
        JS_METHOD("push", push, 1, 0),
        JS_METHOD("reverse", reverse, 0, 0),
        JS_METHOD("shift", shift, 0, 0),
        JS_METHOD("unshift", unshift, 1, 0),
        JS_METHOD("slice", slice, 2, 0),
        JS_METHOD("sort", sort, 1, 0),
        JS_METHOD("splice", splice, 2, 0),
        JS_METHOD("includes", index_of, 1, 1),
        JS_METHOD("indexOf", index_of, 1, 0),
        JS_METHOD("join", join, 1, 0),
        JS_METHOD("keys", iterate, 0, 0),
        JS_METHOD("entries", iterate, 0, 2),
        JS_METHOD("values", iterate, 0, 1),
        JS_METHOD("forEach", forEach, 1, 0),
        JS_METHOD("filter", filter, 1, 0),
        JS_METHOD("flat", flat, 0, 0),
        JS_METHOD("flatMap", flat_map, 1, 0),
        JS_METHOD("map", map_, 1, 0),
        JS_METHOD("every", every, 1, 0),
        JS_METHOD("some", some, 1, 0),
        JS_METHOD("reduce", reduce, 1, 0),
        JS_METHOD("reduceRight", reduce, 1, 1),
        JS_METHOD("toReversed", to_reversed, 0, 0),
        JS_METHOD("toSorted", to_sorted, 1, 0),
        JS_METHOD("toSpliced", to_spliced, 2, 0),
        JS_METHOD("toLocaleString", to_locale_string, 0, 0),
        JS_METHOD("toString", to_string, 0, 0),
        JS_METHOD("with", with, 2, 0),
    };
    JB_PROPS(cx, f, st);
    JB_PROPS(cx, p, pr);
    as_native(js_get(cx, p, S("push")))->intrinsic = JI_PUSH;
    cx->in[I_ArrayProto_values]                    = jo_get(cx, as_obj(p), AK(values), p);
    cx->in[I_ArrayProto_toString]                  = jo_get(cx, as_obj(p), AK(toString), p);
    js_define_v(cx, p, cx->rt->atoms[SYM_iterator], cx->in[I_ArrayProto_values], JS_WC);
    JSObject* un                     = jo_new(cx, JS_NULL);
    static const char* const names[] = {"at",         "copyWithin", "entries",   "fill",
                                        "find",       "findIndex",  "findLast",  "findLastIndex",
                                        "flat",       "flatMap",    "includes",  "keys",
                                        "toReversed", "toSorted",   "toSpliced", "values"};
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        js_define(cx, vcell(un), str_c(names[i]), JS_TRUE, JS_WEC);
    js_define_v(cx, p, cx->rt->atoms[SYM_unscopables], vcell(un), JS_CONFIGURABLE);
}
