#include "builtin.h"
#include "jit.h"

/**
 * Tell whether a code unit is WhiteSpace or LineTerminator, as trim() and number parsing need.
 * @param u (u32)
 * @return (bool)
 */
bool lib_ws(u32 u) {
    return u == ' ' || (u >= 9 && u <= 13) || u == 0xA0 ||
           (u >= 0x1680 && (u == 0xFEFF || u == 0x2028 || u == 0x2029 || uc_white_space(u)));
}

#define THIS_STR(name)                                                                             \
    ({                                                                                             \
        if (js_is_nullish(c->this_val))                                                            \
            return jerr_type(cx, "String.prototype.%s called on null or undefined", (name));       \
        jstr_flat(cx->rt, as_str(TRY(jv_to_str(cx, c->this_val))));                                \
    })
#define STR(v) jstr_flat(cx->rt, as_str(TRY(jv_to_str(cx, (v)))))

/**
 * Implement String as a conversion that accepts symbols, and as a wrapper object with new.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue string_ctor(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue s     = AK(empty);
    if (c->argc) {
        if (js_is_undefined(c->new_target) && js_is_symbol(c->argv[0]))
            return jv_invoke(cx, c->argv[0], AK(toString), 0, NULL);
        s = TRY(jv_to_str(cx, c->argv[0]));
    }
    if (js_is_undefined(c->new_target))
        return s;
    JSValue p = TRY(jo_create_from_ctor(cx, c->new_target, I_StringPrototype));
    return jo_wrap_primitive(cx, C_STRING, s, p);
}

/**
 * Implement String.fromCharCode.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue from_char_code(JSCall* c) {
    JSContext* cx = c->cx;
    u32 u;
    if (c->argc == 1)
        return js_to_u32(cx, ARG(0), &u) ? jstr_char(cx->rt, u & 0xFFFF) : JS_EXCEPTION;
    StrBuild b = {0};
    for (int i = 0; i < c->argc; i++) {
        if (!js_to_u32(cx, c->argv[i], &u)) {
            sb_free(&b);
            return JS_EXCEPTION;
        }
        sb_put(&b, u & 0xFFFF);
    }
    return sb_done(cx, &b);
}

/**
 * Implement String.fromCodePoint.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue from_code_point(JSCall* c) {
    JSContext* cx = c->cx;
    StrBuild b    = {0};
    f64 d;
    for (int i = 0; i < c->argc; i++) {
        if (!jv_to_num(cx, c->argv[i], &d)) {
            sb_free(&b);
            return JS_EXCEPTION;
        }
        if (!(d >= 0 && d <= 0x10FFFF && d == trunc(d))) {
            sb_free(&b);
            return jerr_value(cx, JS_RANGE_ERROR, "Invalid code point %s", c->argv[i]);
        }
        sb_put_cp(&b, (u32)d);
    }
    return sb_done(cx, &b);
}

/**
 * Implement String.raw.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue raw(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue t = TRY(js_to_object(cx, ARG(0))), r = TRY(jo_get(cx, as_obj(t), AK(raw), t));
    r = TRY(js_to_object(cx, r));
    i64 n;
    if (!jv_length(cx, as_obj(r), &n))
        return JS_EXCEPTION;
    StrBuild b = {0};
    for (i64 i = 0; i < n && !b.overflow; i++) {
        PropKey k;
        JSValue s = JS_EXCEPTION;
        if (jv_to_key(cx, jv_i64(i), &k)) {
            s = jo_get(cx, as_obj(r), k, r);
            if (s != JS_EXCEPTION)
                s = jv_to_str(cx, s);
        }
        if (s != JS_EXCEPTION) {
            sb_put_str(cx->rt, &b, as_str(s));
            if (i + 1 < n && i + 1 < c->argc) {
                s = jv_to_str(cx, c->argv[i + 1]);
                if (s != JS_EXCEPTION)
                    sb_put_str(cx->rt, &b, as_str(s));
            }
        }
        if (s == JS_EXCEPTION || (UNLIKELY(--cx->rt->budget < 0) && !jerr_interrupt(cx))) {
            sb_free(&b);
            return JS_EXCEPTION;
        }
    }
    return sb_done(cx, &b);
}

enum { CH_AT, CH_CHARAT, CH_CODE, CH_POINT };

/**
 * Return the code point at i of a flat string and its length in units; lone surrogates count as
 * one.
 * @param s (JSString*)
 * @param i (u32)
 * @param len (u32*)
 * @return (u32)
 */
static u32 point_at(JSString* s, u32 i, u32* len) {
    u32 u = jstr_at(s, i);
    *len  = 1;
    if (u >= 0xD800 && u < 0xDC00 && i + 1 < jstr_len(s)) {
        u32 lo = jstr_at(s, i + 1);
        if (lo >= 0xDC00 && lo < 0xE000) {
            *len = 2;
            return 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
        }
    }
    return u;
}

/**
 * Implement at, charAt, charCodeAt and codePointAt.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue char_at(JSCall* c) {
    static const char* const names[] = {"at", "charAt", "charCodeAt", "codePointAt"};
    JSContext* cx                    = c->cx;
    JSString* s                      = THIS_STR(names[c->magic]);
    f64 d;
    u32 n = jstr_len(s), l;
    if (!jv_to_integer(cx, ARG(0), &d))
        return JS_EXCEPTION;
    if (c->magic == CH_AT && d < 0)
        d += n;
    if (d < 0 || d >= n)
        return c->magic == CH_CHARAT ? AK(empty)
               : c->magic == CH_CODE ? js_number(NAN)
                                     : JS_UNDEFINED;
    u32 i = (u32)d;
    return c->magic <= CH_CHARAT
               ? jstr_char(cx->rt, jstr_at(s, i))
               : js_int((i32)(c->magic == CH_CODE ? jstr_at(s, i) : point_at(s, i, &l)));
}

/**
 * Implement IsRegExp: 1, 0, or -1 on exception.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @return (int)
 */
int lib_is_regexp(JSContext* cx, JSValue v) {
    if (!v_obj(v))
        return 0;
    JSValue m = jo_get(cx, as_obj(v), cx->rt->atoms[SYM_match], v);
    return m == JS_EXCEPTION ? -1 : js_is_undefined(m) ? v_class(v, C_REGEXP) : jv_truthy(m);
}

enum { S_INDEXOF, S_LASTINDEXOF, S_INCLUDES, S_STARTS, S_ENDS };

/**
 * Implement indexOf, lastIndexOf, includes, startsWith and endsWith.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue search_in(JSCall* c) {
    static const char* const names[] = {"indexOf", "lastIndexOf", "includes", "startsWith",
                                        "endsWith"};
    JSContext* cx                    = c->cx;
    JSString* s                      = THIS_STR(names[c->magic]);
    if (c->magic >= S_INCLUDES) {
        int r = lib_is_regexp(cx, ARG(0));
        if (r)
            return r < 0 ? JS_EXCEPTION
                         : jerr_type(cx,
                                     "First argument to String.prototype.%s must not be a regular "
                                     "expression",
                                     names[c->magic]);
    }
    JSString* t = STR(ARG(0));
    u32 n = jstr_len(s), m = jstr_len(t);
    f64 d;
    if (c->magic == S_LASTINDEXOF) {
        if (!jv_to_num(cx, ARG(1), &d))
            return JS_EXCEPTION;
        d = isnan(d) ? n : trunc(d);
        return js_int((i32)jstr_last_index_of(cx->rt, s, t, d < 0 ? 0 : d > n ? n : (u32)d));
    }
    if (c->magic == S_ENDS && js_is_undefined(ARG(1)))
        d = n;
    else if (!jv_to_integer(cx, ARG(1), &d))
        return JS_EXCEPTION;
    u32 from = d < 0 ? 0 : d > n ? n : (u32)d;
    if (c->magic == S_INDEXOF)
        return js_int((i32)jstr_index_of(cx->rt, s, t, from));
    if (c->magic == S_INCLUDES)
        return js_bool(jstr_index_of(cx->rt, s, t, from) >= 0);
    if (c->magic == S_ENDS) {
        if (m > from)
            return JS_FALSE;
        from -= m;
    }
    if (from + m > n)
        return JS_FALSE;
    for (u32 i = 0; i < m; i++)
        if (jstr_at(s, from + i) != jstr_at(t, i))
            return JS_FALSE;
    return JS_TRUE;
}

/**
 * Implement String.prototype.slice, substring and substr.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue slice(JSCall* c) {
    static const char* const names[] = {"slice", "substring", "substr"};
    JSContext* cx                    = c->cx;
    JSString* s                      = THIS_STR(names[c->magic]);
    i64 n                            = jstr_len(s), a, b;
    f64 x, y = (f64)n;
    if (c->magic == 0) {
        if (!jv_rel_index(cx, ARG(0), n, 0, &a) || !jv_rel_index(cx, ARG(1), n, n, &b))
            return JS_EXCEPTION;
    } else if (c->magic == 1) {
        if (!jv_to_integer(cx, ARG(0), &x) ||
            (!js_is_undefined(ARG(1)) && !jv_to_integer(cx, ARG(1), &y)))
            return JS_EXCEPTION;
        a = (i64)CLAMP(x, 0.0, (f64)n);
        b = (i64)CLAMP(y, 0.0, (f64)n);
        if (a > b) {
            i64 t = a;
            a     = b;
            b     = t;
        }
    } else {
        if (!jv_rel_index(cx, ARG(0), n, 0, &a) ||
            (!js_is_undefined(ARG(1)) && !jv_to_integer(cx, ARG(1), &y)))
            return JS_EXCEPTION;
        b = a + (i64)CLAMP(y, 0.0, (f64)(n - a));
    }
    return a >= b ? AK(empty) : jstr_sub(cx, s, (u32)a, (u32)b);
}

/**
 * Implement String.prototype.concat.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue concat(JSCall* c) {
    JSContext* cx = c->cx;
    JSValue r     = vcell(THIS_STR("concat"));
    for (int i = 0; i < c->argc; i++) {
        JSValue x = TRY(jv_to_str(cx, c->argv[i]));
        r         = TRY(jstr_concat(cx, as_str(r), as_str(x)));
    }
    return r;
}

/**
 * Implement String.prototype.repeat.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue repeat(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR("repeat");
    f64 d;
    if (!jv_to_integer(cx, ARG(0), &d))
        return JS_EXCEPTION;
    if (d < 0 || isinf(d))
        return jerr_value(cx, JS_RANGE_ERROR, "Invalid count value: %s", ARG(0));
    u32 n = jstr_len(s);
    if (!n || !d)
        return AK(empty);
    if (d * n > JSTR_MAX || !gc_fits(cx->rt, (size_t)(d * n) << jstr_wide(s)))
        return jerr_range(cx, "Invalid string length");
    JSString* r = jstr_alloc(cx->rt, n * (u32)d, jstr_wide(s));
    size_t unit = jstr_wide(s) ? 2 : 1, have = n * unit, total = have * (size_t)d;
    memcpy(r->l, jstr_wide(s) ? (const void*)jstr_w(s) : jstr_l(s), have);
    for (; have < total; have *= 2)
        memcpy(r->l + have, r->l, MIN(have, total - have));
    return vcell(r);
}

/**
 * Implement padStart and padEnd.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue pad(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR(c->magic ? "padEnd" : "padStart");
    i64 want;
    if (!jv_to_length(cx, ARG(0), &want))
        return JS_EXCEPTION;
    u32 n = jstr_len(s);
    if (want <= n)
        return vcell(s);
    JSString* f = js_is_undefined(ARG(1)) ? as_str(jstr_char(cx->rt, ' ')) : STR(ARG(1));
    if (!jstr_len(f))
        return vcell(s);
    if (want > JSTR_MAX)
        return jerr_range(cx, "Invalid string length");
    StrBuild b = {0};
    if (c->magic)
        sb_put_str(cx->rt, &b, s);
    u32 fill = (u32)want - n, m = jstr_len(f);
    for (u32 i = 0; i < fill; i += m)
        sb_put_range(cx->rt, &b, f, 0, MIN(m, fill - i));
    if (!c->magic)
        sb_put_str(cx->rt, &b, s);
    return sb_done(cx, &b);
}

/**
 * Implement trim, trimStart and trimEnd.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue trim(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR(c->magic == 3 ? "trim" : c->magic == 1 ? "trimStart" : "trimEnd");
    u32 a = 0, b = jstr_len(s);
    if (c->magic & 1)
        while (a < b && lib_ws(jstr_at(s, a)))
            a++;
    if (c->magic & 2)
        while (b > a && lib_ws(jstr_at(s, b - 1)))
            b--;
    return a == 0 && b == jstr_len(s) ? vcell(s) : jstr_sub(cx, s, a, b);
}

/**
 * Make a string of malloc'd UTF-16 units and free them.
 * @param cx (JSContext*)
 * @param p (u16*)
 * @param n (size_t)
 * @return (JSValue)
 */
static JSValue from_units(JSContext* cx, u16* p, size_t n) {
    JSValue r = js_string16(cx, p, n);
    free(p);
    return r;
}

/**
 * Implement toLowerCase and toUpperCase with the mappings that depend on no locale.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue change_case(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR(c->magic ? "toUpperCase" : "toLowerCase");
    u32 n = jstr_len(s), i = 0;
    if (!jstr_wide(s)) {
        const u8* p = jstr_l(s);
        char lo     = c->magic ? 'a' : 'A';
        bool change = false;
        for (; i < n && p[i] < 128; i++)
            change |= (u8)(p[i] - lo) < 26;
        if (i == n) {
            if (!change)
                return vcell(s);
            JSString* r = jstr_alloc(cx->rt, n, false);
            p           = jstr_l(s);
            for (i = 0; i < n; i++)
                r->l[i] = (u8)(p[i] - lo) < 26 ? p[i] ^ 32 : p[i];
            return vcell(r);
        }
    }
    u16* tmp;
    size_t m;
    const u16* w = jstr_u16(cx->rt, s, &tmp);
    u16* r       = uc_convert_case(w, n, c->magic ? UC_UPPER : UC_LOWER, S(""), &m);
    free(tmp);
    return from_units(cx, r, m);
}

/**
 * Implement String.prototype.normalize.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue normalize(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR("normalize");
    UcNorm f      = UC_NFC;
    if (!js_is_undefined(ARG(0))) {
        JSString* n = STR(ARG(0));
        if (key_eq_c(vcell(jstr_atomize(cx->rt, n)), "NFD"))
            f = UC_NFD;
        else if (key_eq_c(vcell(jstr_atomize(cx->rt, n)), "NFKC"))
            f = UC_NFKC;
        else if (key_eq_c(vcell(jstr_atomize(cx->rt, n)), "NFKD"))
            f = UC_NFKD;
        else if (!key_eq_c(vcell(jstr_atomize(cx->rt, n)), "NFC"))
            return jerr_range(cx, "The normalization form should be one of NFC, NFD, NFKC, NFKD.");
    }
    u16* tmp;
    size_t m;
    const u16* w = jstr_u16(cx->rt, s, &tmp);
    u16* r       = uc_normalize(w, jstr_len(s), f, &m);
    free(tmp);
    return from_units(cx, r, m);
}

/**
 * Implement isWellFormed and toWellFormed.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue well_formed(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR(c->magic ? "toWellFormed" : "isWellFormed");
    u32 n         = jstr_len(s), l;
    if (!jstr_wide(s))
        return c->magic ? vcell(s) : JS_TRUE;
    StrBuild b = {0};
    for (u32 i = 0; i < n; i += l) {
        u32 u = point_at(s, i, &l);
        if (u >= 0xD800 && u < 0xE000) {
            if (!c->magic)
                return JS_FALSE;
            u = 0xFFFD;
        }
        if (c->magic)
            sb_put_cp(&b, u);
    }
    return c->magic ? sb_done(cx, &b) : JS_TRUE;
}

/**
 * Append the capture that `$n` or `$nn` at tpl[i] names; returns its length, 0 if there is none.
 * @param rt (JSRuntime*)
 * @param b (StrBuild*)
 * @param caps (const JSValue*)
 * @param ncaps (int)
 * @param tpl (JSString*)
 * @param i (u32)
 * @return (u32)
 */
static u32 substitute_group(JSRuntime* rt, StrBuild* b, const JSValue* caps, int ncaps,
                            JSString* tpl, u32 i) {
    u32 d = jstr_at(tpl, i + 1) - '0', len = 2;
    u32 k2 = i + 2 < jstr_len(tpl) ? jstr_at(tpl, i + 2) - '0' : 10;
    if (d > 9)
        return 0;
    if (k2 <= 9 && d * 10 + k2 >= 1 && d * 10 + k2 <= (u32)ncaps) {
        d   = d * 10 + k2;
        len = 3;
    }
    if (d < 1 || d > (u32)ncaps)
        return 0;
    if (v_str(caps[d - 1]))
        sb_put_str(rt, b, as_str(caps[d - 1]));
    return len;
}

/**
 * Append the group that `$<name>` at tpl[i] names; its length, 0 without `>`, -1 on exception.
 * @param cx (JSContext*)
 * @param b (StrBuild*)
 * @param named (JSValue)
 * @param tpl (JSString*)
 * @param i (u32)
 * @return (i64)
 */
static i64 substitute_name(JSContext* cx, StrBuild* b, JSValue named, JSString* tpl, u32 i) {
    u32 e = i + 2, n = jstr_len(tpl);
    while (e < n && jstr_at(tpl, e) != '>')
        e++;
    if (e == n)
        return 0;
    JSValue name = jstr_sub(cx, tpl, i + 2, e), v;
    PropKey pk;
    if (name == JS_EXCEPTION || !jv_to_key(cx, name, &pk) ||
        (v = jv_get(cx, named, pk)) == JS_EXCEPTION)
        return -1;
    if (!js_is_undefined(v)) {
        v = jv_to_str(cx, v);
        if (v == JS_EXCEPTION)
            return -1;
        sb_put_str(cx->rt, b, as_str(v));
    }
    return e + 1 - i;
}

/**
 * GetSubstitution. caps[0..ncaps) are the groups without the whole match; undefined entries become
 * "".
 * @param cx (JSContext*)
 * @param b (StrBuild*)
 * @param s (JSString*)
 * @param pos (u32)
 * @param matched (u32)
 * @param caps (const JSValue*)
 * @param ncaps (int)
 * @param named (JSValue)
 * @param tpl (JSString*)
 * @param text (JSString*)
 * @return (bool)
 */
bool lib_substitute(JSContext* cx, StrBuild* b, JSString* s, u32 pos, u32 matched,
                    const JSValue* caps, int ncaps, JSValue named, JSString* tpl, JSString* text) {
    JSRuntime* rt = cx->rt;
    u32 n = jstr_len(tpl), end = MIN(pos + matched, jstr_len(s));
    for (u32 i = 0; i < n;) {
        u32 u = jstr_at(tpl, i), k = i + 1 < n ? jstr_at(tpl, i + 1) : 0;
        i64 used = 2;
        if (u != '$')
            k = 0;
        switch (k) {
        case '$':
            sb_put(b, '$');
            break;
        case '&':
            if (text)
                sb_put_str(rt, b, text);
            else
                sb_put_range(rt, b, s, pos, end);
            break;
        case '`':
            sb_put_range(rt, b, s, 0, pos);
            break;
        case '\'':
            sb_put_range(rt, b, s, end, jstr_len(s));
            break;
        case '<':
            used = js_is_undefined(named) ? 0 : substitute_name(cx, b, named, tpl, i);
            break;
        default:
            used = k ? substitute_group(rt, b, caps, ncaps, tpl, i) : 0;
        }
        if (used < 0)
            return false;
        if (!used)
            sb_put(b, u);
        i += used ? (u32)used : 1;
    }
    return true;
}

/**
 * Hands over to arg[sym](this, extra) when the argument is an object that has it.
 * @param c (JSCall*)
 * @param sym (AtomId)
 * @param pass_second (bool)
 * @param out (JSValue*)
 * @return (int)
 */
static int dispatch(JSCall* c, AtomId sym, bool pass_second, JSValue* out) {
    JSContext* cx = c->cx;
    if (!v_obj(ARG(0)))
        return 0;
    JSValue m = jv_get_method(cx, ARG(0), cx->rt->atoms[sym]), a[2] = {c->this_val, ARG(1)};
    if (m == JS_EXCEPTION)
        return -1;
    if (js_is_undefined(m))
        return 0;
    *out = jv_call(cx, m, ARG(0), pass_second ? 2 : 1, a);
    return *out == JS_EXCEPTION ? -1 : 1;
}

/**
 * Check that a regular expression argument has the g flag; false with msg as a TypeError.
 * @param cx (JSContext*)
 * @param rx (JSValue)
 * @param msg (const char*)
 * @return (bool)
 */
static bool needs_global(JSContext* cx, JSValue rx, const char* msg) {
    int r = lib_is_regexp(cx, rx);
    if (r <= 0)
        return r == 0;
    JSValue f = jv_get(cx, rx, AK(flags));
    if (f == JS_EXCEPTION)
        return false;
    if (js_is_nullish(f)) {
        jerr_type(cx, "%s", msg);
        return false;
    }
    f = jv_to_str(cx, f);
    if (f == JS_EXCEPTION)
        return false;
    if (jstr_index_of(cx->rt, as_str(f), as_str(jstr_char(cx->rt, 'g')), 0) >= 0)
        return true;
    jerr_type(cx, "%s", msg);
    return false;
}

/**
 * Implement match, matchAll and search through the symbol method of the pattern.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue match(JSCall* c) {
    JSContext* cx = c->cx;
    if (js_is_nullish(c->this_val))
        return jerr_type(cx, "String.prototype.%s called on null or undefined",
                         c->magic == SYM_match      ? "match"
                         : c->magic == SYM_matchAll ? "matchAll"
                                                    : "search");
    if (c->magic == SYM_matchAll && v_obj(ARG(0)) &&
        !needs_global(cx, ARG(0),
                      "String.prototype.matchAll called with a non-global RegExp argument"))
        return JS_EXCEPTION;
    JSValue r, s;
    int h = dispatch(c, (AtomId)c->magic, false, &r);
    if (h)
        return h < 0 ? JS_EXCEPTION : r;
    s           = TRY(jv_to_str(cx, c->this_val));
    JSValue src = js_is_undefined(ARG(0)) ? AK(empty) : TRY(jv_to_str(cx, ARG(0)));
    JSValue rx =
        TRY(lib_regexp_new(cx, src, c->magic == SYM_matchAll ? jstr_char(cx->rt, 'g') : AK(empty)));
    return jv_invoke(cx, rx, cx->rt->atoms[c->magic], 1, &s);
}

/**
 * Tell whether a flat string contains a '$' substitution marker.
 * @param s (JSString*)
 * @return (bool)
 */
static bool has_dollar(JSString* s) {
    u32 n = jstr_len(s);
    if (!n)
        return false;
    if (!jstr_wide(s))
        return memchr(jstr_l(s), '$', n) != NULL;
    const u16* w = jstr_w(s);
    for (u32 i = 0; i < n; i++)
        if (w[i] == '$')
            return true;
    return false;
}

/**
 * Find the next Latin-1 match of pat in s from cur, falling back to jstr_index_of on hostile input.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @param pat (JSString*)
 * @param cur (u32)
 * @param scan_budget (u64*)
 * @return (i64)
 */
static i64 find_latin1_next(JSRuntime* rt, JSString* s, JSString* pat, u32 cur, u64* scan_budget) {
    u32 n = jstr_len(s), m = jstr_len(pat);
    if (m > n - cur)
        return -1;
    const u8 *sp = jstr_l(s), *pp = jstr_l(pat);
    u8 c0 = pp[0], cl = pp[m - 1];
    u32 lim = n - m;
    while (cur <= lim) {
        const u8* hit = memchr(sp + cur, c0, lim - cur + 1);
        if (!hit)
            return -1;
        u32 at = (u32)(hit - sp);
        if (m == 1 || (hit[m - 1] == cl && (m <= 2 || !memcmp(hit + 1, pp + 1, m - 2))))
            return at;
        if (*scan_budget < m)
            return jstr_index_of(rt, s, pat, at + 1);
        *scan_budget -= m;
        cur = at + 1;
    }
    return -1;
}

/**
 * Replace one or all Latin-1 matches with a literal Latin-1 replacement containing no '$'.
 * @param cx (JSContext*)
 * @param s (JSString*)
 * @param pat (JSString*)
 * @param tpl (JSString*)
 * @param all (bool)
 * @param first_pos (u32)
 * @return (JSValue)
 */
static JSValue replace_latin1_literal(JSContext* cx, JSString* s, JSString* pat, JSString* tpl,
                                      bool all, u32 first_pos) {
    JSRuntime* rt = cx->rt;
    u32 n = jstr_len(s), m = jstr_len(pat), tl = jstr_len(tpl);
    const u8 *sp = jstr_l(s), *tp = jstr_l(tpl);
    if (!all) {
        u64 out_len = (u64)n - m + tl;
        if (out_len > JSTR_MAX)
            return jerr_range(cx, "Invalid string length");
        JSString* res = jstr_alloc(rt, (u32)out_len, false);
        if (first_pos)
            memcpy(res->l, sp, first_pos);
        if (tl)
            memcpy(res->l + first_pos, tp, tl);
        u32 tail = n - (first_pos + m);
        if (tail)
            memcpy(res->l + first_pos + tl, sp + first_pos + m, tail);
        return vcell(res);
    }
    size_t cap = tl > m ? MIN((size_t)n + (size_t)n / 2 + tl, (size_t)JSTR_MAX) : (size_t)n;
    if (cap < 64)
        cap = 64;
    u8* buf         = xmalloc(cap);
    u64 out_n       = 0;
    u64 scan_budget = (u64)n * 8 + 4096;
    u32 last = 0, pos = first_pos;
    for (;;) {
        u32 seg  = pos - last;
        u64 need = out_n + seg + tl;
        if (need > JSTR_MAX) {
            free(buf);
            return jerr_range(cx, "Invalid string length");
        }
        if (need > cap) {
            while (cap < need)
                cap = cap > (size_t)JSTR_MAX / 2 ? (size_t)JSTR_MAX : cap * 2;
            buf = xrealloc(buf, cap);
        }
        if (seg)
            memcpy(buf + out_n, sp + last, seg);
        if (tl)
            memcpy(buf + out_n + seg, tp, tl);
        out_n = need;
        last  = pos + m;
        if (UNLIKELY(--rt->budget < 0) && !jerr_interrupt(cx)) {
            free(buf);
            return JS_EXCEPTION;
        }
        i64 next = find_latin1_next(rt, s, pat, last, &scan_budget);
        if (next < 0)
            break;
        pos = (u32)next;
    }
    u32 tail = n - last;
    if (out_n + tail > JSTR_MAX) {
        free(buf);
        return jerr_range(cx, "Invalid string length");
    }
    if (out_n + tail > cap)
        buf = xrealloc(buf, (size_t)(out_n + tail));
    if (tail)
        memcpy(buf + out_n, sp + last, tail);
    out_n += tail;
    JSString* res = jstr_latin1(rt, buf, (u32)out_n);
    free(buf);
    return vcell(res);
}

/**
 * Tell whether s, pat and tpl qualify for the Latin-1 literal replacement fast path.
 * @param s (JSString*)
 * @param pat (JSString*)
 * @param tpl (JSString*)
 * @return (bool)
 */
static bool can_replace_latin1_literal(JSString* s, JSString* pat, JSString* tpl) {
    return jstr_len(pat) > 0 && !jstr_wide(s) && !jstr_wide(pat) && !jstr_wide(tpl);
}

/**
 * Implement replace and replaceAll; string patterns are handled here, others by the pattern.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue replace(JSCall* c) {
    JSContext* cx = c->cx;
    JSRuntime* rt = cx->rt;
    if (js_is_nullish(c->this_val))
        return jerr_type(cx, "String.prototype.%s called on null or undefined",
                         c->magic ? "replaceAll" : "replace");
    if (c->magic && v_obj(ARG(0)) &&
        !needs_global(cx, ARG(0), "replaceAll must be called with a global RegExp"))
        return JS_EXCEPTION;
    JSValue r;
    int h = dispatch(c, SYM_replace, true, &r);
    if (h)
        return h < 0 ? JS_EXCEPTION : r;
    JSString *s = STR(c->this_val), *pat = STR(ARG(0)), *tpl = NULL;
    bool fn = jv_is_callable(ARG(1));
    if (!fn)
        tpl = STR(ARG(1));
    u32 m = jstr_len(pat), n = jstr_len(s), last = 0;
    i64 pos = jstr_index_of(rt, s, pat, 0);
    if (pos < 0)
        return vcell(s);
    bool literal = false;
    if (!fn) {
        jstr_flat(rt, tpl);
        literal = !has_dollar(tpl);
        if (literal && can_replace_latin1_literal(s, pat, tpl))
            return replace_latin1_literal(cx, s, pat, tpl, c->magic != 0, (u32)pos);
    }
    StrBuild b = {0};
    while (pos >= 0) {
        sb_put_range(rt, &b, s, last, (u32)pos);
        bool ok = true;
        if (fn) {
            JSValue a[3] = {vcell(pat), js_int((i32)pos), vcell(s)},
                    x    = jv_call(cx, ARG(1), JS_UNDEFINED, 3, a);
            if (x != JS_EXCEPTION)
                x = jv_to_str(cx, x);
            if ((ok = x != JS_EXCEPTION))
                sb_put_str(rt, &b, as_str(x));
        } else if (literal)
            sb_put_str(rt, &b, tpl);
        else
            ok = lib_substitute(cx, &b, s, (u32)pos, m, NULL, 0, JS_UNDEFINED, tpl, NULL);
        if (!ok || (UNLIKELY(--rt->budget < 0) && !jerr_interrupt(cx))) {
            sb_free(&b);
            return JS_EXCEPTION;
        }
        last = (u32)pos + m;
        if (!c->magic || b.overflow)
            break;
        u32 next = (u32)pos + MAX(m, 1u);
        pos      = next > n ? -1 : jstr_index_of(rt, s, pat, next);
    }
    sb_put_range(rt, &b, s, last, n);
    return sb_done(cx, &b);
}

/**
 * Implement String.prototype.split; string separators are handled here.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue split(JSCall* c) {
    JSContext* cx = c->cx;
    JSRuntime* rt = cx->rt;
    if (js_is_nullish(c->this_val))
        return jerr_type(cx, "String.prototype.split called on null or undefined");
    JSValue r;
    int h = dispatch(c, SYM_split, true, &r);
    if (h)
        return h < 0 ? JS_EXCEPTION : r;
    JSString* s = STR(c->this_val);
    u32 lim = 0xFFFFFFFF, n = jstr_len(s), from = 0;
    if (!js_is_undefined(ARG(1)) && !js_to_u32(cx, ARG(1), &lim))
        return JS_EXCEPTION;
    JSString* sep = STR(ARG(0));
    JSObject* a   = jo_new_array(cx, 0);
    if (!lim)
        return vcell(a);
    if (js_is_undefined(ARG(0))) {
        jo_array_push(cx, a, vcell(s));
        return vcell(a);
    }
    u32 m = jstr_len(sep);
    if (!m) {
        for (u32 i = 0; i < n && i < lim; i++)
            jo_array_push(cx, a, jstr_char(rt, jstr_at(s, i)));
        return vcell(a);
    }
    for (i64 pos; (pos = jstr_index_of(rt, s, sep, from)) >= 0; from = (u32)pos + m) {
        jo_array_push(cx, a, TRY(jstr_sub(cx, s, from, (u32)pos)));
        if (a->len >= lim)
            return vcell(a);
        if (UNLIKELY(--rt->budget < 0) && !jerr_interrupt(cx))
            return JS_EXCEPTION;
    }
    jo_array_push(cx, a, TRY(jstr_sub(cx, s, from, n)));
    return vcell(a);
}

/**
 * Implement String.prototype[Symbol.iterator].
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue iterator(JSCall* c) {
    JSContext* cx = c->cx;
    JSString* s   = THIS_STR("[Symbol.iterator]");
    JSBoxObj* b   = (JSBoxObj*)jo_new_class(cx, C_STRING_ITER, sizeof(JSBoxObj),
                                            cx->in[I_StringIteratorPrototype]);
    b->v          = vcell(s);
    return vcell(b);
}

/**
 * Implement %StringIteratorPrototype%.next, one code point at a time.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue iter_next(JSCall* c) {
    JSContext* cx = c->cx;
    JSBoxObj* b   = (JSBoxObj*)jb_this(c, C_STRING_ITER, "String Iterator.prototype.next");
    if (!b)
        return JS_EXCEPTION;
    if (!b->v || b->pos >= jstr_len(as_str(b->v))) {
        b->v = JS_EMPTY;
        return vm_iter_result(cx, JS_UNDEFINED, true);
    }
    u32 l, p = b->pos;
    point_at(as_str(b->v), p, &l);
    b->pos += l;
    return vm_iter_result(cx,
                          l == 1 ? jstr_char(cx->rt, jstr_at(as_str(b->v), p))
                                 : jstr_sub(cx, as_str(b->v), p, p + l),
                          false);
}

/**
 * Implement String.prototype.valueOf and toString.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue value_of(JSCall* c) {
    if (v_str(c->this_val))
        return c->this_val;
    if (v_class(c->this_val, C_STRING))
        return as_box(c->this_val)->v;
    return jerr_type(c->cx, "String.prototype.%s requires that 'this' be a String",
                     c->magic ? "toString" : "valueOf");
}

static const struct {
    const char *name, *tag, *attr;
} html[] = {
    {"anchor", "a", "name"},      {"big", "big", NULL},       {"blink", "blink", NULL},
    {"bold", "b", NULL},          {"fixed", "tt", NULL},      {"fontcolor", "font", "color"},
    {"fontsize", "font", "size"}, {"italics", "i", NULL},     {"link", "a", "href"},
    {"small", "small", NULL},     {"strike", "strike", NULL}, {"sub", "sub", NULL},
    {"sup", "sup", NULL},
};

/**
 * Implement the HTML methods of Annex B (CreateHTML); magic is the index in html.
 * @param c (JSCall*)
 * @return (JSValue)
 */
static JSValue markup(JSCall* c) {
    JSContext* cx = c->cx;
    JSString *s = THIS_STR(html[c->magic].name), *v = html[c->magic].attr ? STR(ARG(0)) : NULL;
    StrBuild b = {0};
    sb_put(&b, '<');
    sb_puts(&b, html[c->magic].tag);
    if (v) {
        sb_put(&b, ' ');
        sb_puts(&b, html[c->magic].attr);
        sb_puts(&b, "=\"");
        for (u32 i = 0; i < jstr_len(v); i++) {
            u32 u = jstr_at(v, i);
            if (u == '"')
                sb_puts(&b, "&quot;");
            else
                sb_put(&b, u);
        }
        sb_put(&b, '"');
    }
    sb_put(&b, '>');
    sb_put_str(cx->rt, &b, s);
    sb_puts(&b, "</");
    sb_puts(&b, html[c->magic].tag);
    sb_put(&b, '>');
    return sb_done(cx, &b);
}

/**
 * Install String, its prototype and the string iterator.
 * @param cx (JSContext*)
 * @return (void)
 */
void lib_string(JSContext* cx) {
    JSValue p = jo_wrap_primitive(cx, C_STRING, AK(empty), cx->in[I_ObjectPrototype]);
    JSValue f = jb_class(cx, "String", string_ctor, 1, 0, JB_CTOR, I_String, I_StringPrototype, p,
                         JS_UNDEFINED);
    static const JSPropDef st[] = {JS_METHOD("fromCharCode", from_char_code, 1, 0),
                                   JS_METHOD("fromCodePoint", from_code_point, 1, 0),
                                   JS_METHOD("raw", raw, 1, 0)};
    static const JSPropDef pr[] = {
        JS_METHOD("at", char_at, 1, CH_AT),
        JS_METHOD("charAt", char_at, 1, CH_CHARAT),
        JS_METHOD("charCodeAt", char_at, 1, CH_CODE),
        JS_METHOD("codePointAt", char_at, 1, CH_POINT),
        JS_METHOD("concat", concat, 1, 0),
        JS_METHOD("endsWith", search_in, 1, S_ENDS),
        JS_METHOD("includes", search_in, 1, S_INCLUDES),
        JS_METHOD("indexOf", search_in, 1, S_INDEXOF),
        JS_METHOD("lastIndexOf", search_in, 1, S_LASTINDEXOF),
        JS_METHOD("startsWith", search_in, 1, S_STARTS),
        JS_METHOD("match", match, 1, SYM_match),
        JS_METHOD("matchAll", match, 1, SYM_matchAll),
        JS_METHOD("search", match, 1, SYM_search),
        JS_METHOD("normalize", normalize, 0, 0),
        JS_METHOD("padEnd", pad, 1, 1),
        JS_METHOD("padStart", pad, 1, 0),
        JS_METHOD("repeat", repeat, 1, 0),
        JS_METHOD("replace", replace, 2, 0),
        JS_METHOD("replaceAll", replace, 2, 1),
        JS_METHOD("slice", slice, 2, 0),
        JS_METHOD("split", split, 2, 0),
        JS_METHOD("substr", slice, 2, 2),
        JS_METHOD("substring", slice, 2, 1),
        JS_METHOD("toLowerCase", change_case, 0, 0),
        JS_METHOD("toUpperCase", change_case, 0, 1),
        JS_METHOD("toLocaleLowerCase", change_case, 0, 0),
        JS_METHOD("toLocaleUpperCase", change_case, 0, 1),
        JS_METHOD("toString", value_of, 0, 1),
        JS_METHOD("valueOf", value_of, 0, 0),
        JS_METHOD("trim", trim, 0, 3),
        JS_METHOD("trimEnd", trim, 0, 2),
        JS_METHOD("trimStart", trim, 0, 1),
        JS_METHOD("isWellFormed", well_formed, 0, 0),
        JS_METHOD("toWellFormed", well_formed, 0, 1),
    };
    JB_PROPS(cx, f, st);
    JB_PROPS(cx, p, pr);
    for (size_t i = 0; i < ARRAY_LEN(html); i++)
        jb_method(cx, p, html[i].name, markup, html[i].attr ? 1 : 0, (int)i);
    js_define(cx, p, S("trimLeft"), js_get(cx, p, S("trimStart")), JS_WC);
    js_define(cx, p, S("trimRight"), js_get(cx, p, S("trimEnd")), JS_WC);
    cx->in[I_StringProto_iterator] = jb_method(cx, p, "@@iterator", iterator, 0, 0);
    as_native(js_get(cx, cx->in[I_StringPrototype], S("charCodeAt")))->intrinsic = JI_CHAR_CODE_AT;
    as_native(js_get(cx, cx->in[I_StringPrototype], S("charAt")))->intrinsic     = JI_CHAR_AT;
    JSValue ip = jb_proto(cx, I_StringIteratorPrototype, cx->in[I_IteratorPrototype]);
    cx->in[I_StringIteratorNext] = jb_method(cx, ip, "next", iter_next, 0, 0);
    js_define_v(cx, ip, cx->rt->atoms[SYM_toStringTag], CSTR("String Iterator"), JS_CONFIGURABLE);
}
