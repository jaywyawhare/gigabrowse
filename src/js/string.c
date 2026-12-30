#include "bytecode.h"
#include "internal.h"
#include <stdatomic.h>

/**
 * Return the hash seed of this process, the same in all threads.
 * @return (u64)
 */
static u64 str_seed(void) {
    static _Atomic u64 seed;
    u64 s = atomic_load_explicit(&seed, memory_order_relaxed);
    if (UNLIKELY(!s)) {
        s = str_hash(S("js")) | 1;
        atomic_store_explicit(&seed, s, memory_order_relaxed);
    }
    return s;
}

/**
 * Allocate a flat string of len units, all zero, for the caller to fill.
 * @param rt (JSRuntime*)
 * @param len (u32)
 * @param wide (bool)
 * @return (JSString*)
 */
JSString* jstr_alloc(JSRuntime* rt, u32 len, bool wide) {
    size_t sz   = JSTR_HDR + ((size_t)len << wide);
    JSString* s = gc_alloc(rt, MAX(sz, sizeof(JSString)), T_STRING);
    s->h.aux    = len;
    s->h.flags  = wide ? SF_WIDE : 0;
    return s;
}

/**
 * Return the string of one code unit; Latin-1 ones are shared.
 * @param rt (JSRuntime*)
 * @param u (u32)
 * @return (JSValue)
 */
JSValue jstr_char(JSRuntime* rt, u32 u) {
    if (u < 256)
        return rt->char_strs[u];
    JSString* s = jstr_alloc(rt, 1, true);
    s->w[0]     = (u16)u;
    return vcell(s);
}

/**
 * Make a string from n Latin-1 characters.
 * @param rt (JSRuntime*)
 * @param p (const u8*)
 * @param n (u32)
 * @return (JSString*)
 */
JSString* jstr_latin1(JSRuntime* rt, const u8* p, u32 n) {
    if (n <= 1)
        return n ? as_str(rt->char_strs[p[0]]) : rt->empty_str;
    JSString* s = jstr_alloc(rt, n, false);
    memcpy(s->l, p, n);
    return s;
}

/**
 * Make a string from n UTF-16 units, stored as Latin-1 when all fit.
 * @param rt (JSRuntime*)
 * @param p (const u16*)
 * @param n (u32)
 * @return (JSString*)
 */
JSString* jstr_utf16(JSRuntime* rt, const u16* p, u32 n) {
    if (!n)
        return rt->empty_str;
    u32 acc = 0;
    for (u32 i = 0; i < n; i++)
        acc |= p[i];
    if (n == 1 && acc < 256)
        return as_str(rt->char_strs[p[0]]);
    JSString* s = jstr_alloc(rt, n, acc > 255);
    if (acc > 255)
        memcpy(s->w, p, (size_t)n * 2);
    else
        for (u32 i = 0; i < n; i++)
            s->l[i] = (u8)p[i];
    return s;
}

/**
 * Tell whether all n bytes are below 128.
 * @param p (const char*)
 * @param n (size_t)
 * @return (bool)
 */
static bool is_ascii(const char* p, size_t n) {
    u64 w, acc = 0;
    while (n >= 8) {
        memcpy(&w, p, 8);
        acc |= w;
        p += 8;
        n -= 8;
    }
    while (n--)
        acc |= (u8)*p++;
    return !(acc & 0x8080808080808080ull);
}

/**
 * Make a string from WTF-8; input beyond the maximum string length is cut off.
 * @param rt (JSRuntime*)
 * @param s (Str)
 * @return (JSString*)
 */
JSString* jstr_utf8(JSRuntime* rt, Str s) {
    if (s.n > JSTR_MAX)
        s.n = JSTR_MAX;
    if (is_ascii(s.p, s.n))
        return jstr_latin1(rt, (const u8*)s.p, (u32)s.n);
    const char *p = s.p, *end = s.p + s.n;
    u32 n     = 0;
    bool wide = false;
    while (p < end) {
        u32 c = utf8_next(&p, end);
        n += 1 + (c > 0xFFFF);
        wide |= c > 255;
    }
    JSString* r = jstr_alloc(rt, n, wide);
    p           = s.p;
    if (!wide)
        for (u32 i = 0; p < end;)
            r->l[i++] = (u8)utf8_next(&p, end);
    else
        for (u32 i = 0; p < end;) {
            u32 c = utf8_next(&p, end);
            if (c > 0xFFFF) {
                r->w[i++] = (u16)(0xD800 + ((c - 0x10000) >> 10));
                r->w[i++] = (u16)(0xDC00 + ((c - 0x10000) & 0x3FF));
            } else
                r->w[i++] = (u16)c;
        }
    return r;
}

/**
 * Make a string from a NUL-terminated WTF-8 string.
 * @param rt (JSRuntime*)
 * @param z (const char*)
 * @return (JSString*)
 */
JSString* jstr_c(JSRuntime* rt, const char* z) { return jstr_utf8(rt, str_c(z)); }

/**
 * Return the characters of a flat Latin-1 string, without a terminator.
 * @param s (JSString*)
 * @return (const u8*)
 */
const u8* jstr_l(JSString* s) { return s->h.flags & SF_SLICE ? s->base->l + s->off : s->l; }

/**
 * Return the units of a flat UTF-16 string, without a terminator.
 * @param s (JSString*)
 * @return (const u16*)
 */
const u16* jstr_w(JSString* s) { return s->h.flags & SF_SLICE ? s->base->w + s->off : s->w; }

/**
 * Copies a flat string's units into a buffer of the given width.
 * @param dst (void*)
 * @param wide (bool)
 * @param at (u32)
 * @param s (JSString*)
 * @param from (u32)
 * @param n (u32)
 * @return (void)
 */
static void copy_units(void* dst, bool wide, u32 at, JSString* s, u32 from, u32 n) {
    if (!wide)
        memcpy((u8*)dst + at, jstr_l(s) + from, n);
    else if (jstr_wide(s))
        memcpy((u16*)dst + at, jstr_w(s) + from, (size_t)n * 2);
    else {
        const u8* p = jstr_l(s) + from;
        u16* d      = (u16*)dst + at;
        for (u32 i = 0; i < n; i++)
            d[i] = p[i];
    }
}

/**
 * Flatten a rope in place and return s, so that its characters can be read; rt may be NULL.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @return (JSString*)
 */
JSString* jstr_flat(JSRuntime* rt, JSString* s) {
    if (LIKELY(!(s->h.flags & SF_ROPE)))
        return s;
    if (!rt)
        rt = gc_runtime_of(s);
    bool wide         = jstr_wide(s);
    JSString* f       = jstr_alloc(rt, jstr_len(s), wide);
    VEC(JSString*) st = {0};
    u32 at            = jstr_len(s);
    vec_push(&st, s);
    while (st.n) {
        JSString* x = vec_pop(&st);
        while (x->h.flags & SF_ROPE) {
            vec_push(&st, x->left);
            x = x->right;
        }
        at -= jstr_len(x);
        copy_units(wide ? (void*)f->w : (void*)f->l, wide, at, x, 0, jstr_len(x));
    }
    vec_free(&st);
    s->h.flags = (u8)((s->h.flags & ~SF_ROPE) | SF_SLICE);
    s->base    = f;
    s->right   = NULL;
    s->off     = 0;
    return s;
}

enum { ROPE_MIN = 24 };

typedef struct Piece {
    const u8* p;
    u32 n;
    u8 digits[12];
} Piece;

/**
 * Get at the characters of a flat Latin-1 string or of an integer in decimal.
 * @param v (JSValue)
 * @param out (Piece*)
 * @return (bool) false for anything else
 */
static inline bool piece_of(JSValue v, Piece* out) {
    if (js_is_int(v)) {
        i32 i = js_as_int(v);
        u32 u = i < 0 ? 0 - (u32)i : (u32)i;
        u8* p = out->digits + sizeof out->digits;
        do {
            *--p = (u8)('0' + u % 10);
            u /= 10;
        } while (u);
        if (i < 0)
            *--p = '-';
        out->p = p;
        out->n = (u32)(out->digits + sizeof out->digits - p);
        return true;
    }
    if (!v_str(v) || as_str(v)->h.flags & (SF_ROPE | SF_WIDE))
        return false;
    out->p = jstr_l(as_str(v));
    out->n = jstr_len(as_str(v));
    return true;
}

/**
 * Copy at most 24 bytes without a call.
 * @param d (u8*)
 * @param s (const u8*)
 * @param n (u32)
 * @return (void)
 */
static inline void copy_few(u8* d, const u8* s, u32 n) {
    for (; n >= 8; n -= 8, d += 8, s += 8)
        memcpy(d, s, 8);
    if (n & 4) {
        memcpy(d, s, 4);
        d += 4;
        s += 4;
    }
    for (n &= 3; n; n--) {
        *d++ = *s++;
        __asm__ volatile("" : "+r"(d));
    }
}

/**
 * Join two values of which one is a string and the other a string or an integer, when both are
 * short: the most frequent additions.
 * @param rt (JSRuntime*)
 * @param a (JSValue)
 * @param b (JSValue)
 * @return (JSValue) 0 when it is not that
 */
JSValue jstr_join(JSRuntime* rt, JSValue a, JSValue b) {
    Piece x, y;
    if (!piece_of(a, &x) || !piece_of(b, &y) || (js_is_int(a) && js_is_int(b)))
        return 0;
    u32 n = x.n + y.n;
    if (n > ROPE_MIN || !x.n || !y.n)
        return 0;
    JSString* s = jstr_alloc(rt, n, false);
    copy_few(s->l, x.p, x.n);
    copy_few(s->l + x.n, y.p, y.n);
    return vcell(s);
}

/**
 * Return a followed by b, as a rope unless short; RangeError when too long.
 * @param cx (JSContext*)
 * @param a (JSString*)
 * @param b (JSString*)
 * @return (JSValue)
 */
JSValue jstr_concat(JSContext* cx, JSString* a, JSString* b) {
    JSRuntime* rt = cx->rt;
    u32 la = jstr_len(a), lb = jstr_len(b);
    if (!la)
        return vcell(b);
    if (!lb)
        return vcell(a);
    if (la + (u64)lb > JSTR_MAX)
        return jerr_range(cx, "Invalid string length");
    u32 n     = la + lb;
    bool wide = jstr_wide(a) || jstr_wide(b);
    if (n <= ROPE_MIN) {
        jstr_flat(rt, a);
        jstr_flat(rt, b);
        JSString* s = jstr_alloc(rt, n, wide);
        void* d     = wide ? (void*)s->w : (void*)s->l;
        copy_units(d, wide, 0, a, 0, la);
        copy_units(d, wide, la, b, 0, lb);
        return vcell(s);
    }
    JSString* s = gc_alloc(rt, sizeof(JSString), T_STRING);
    s->h.aux    = n;
    s->h.flags  = (u8)(SF_ROPE | (wide ? SF_WIDE : 0));
    s->left     = a;
    s->right    = b;
    return vcell(s);
}

enum { JOIN_FLAT = 512, JOIN_DIRECT = 4096 };

/**
 * Put strings and integers with a known total length into one flat string.
 * @param rt (JSRuntime*)
 * @param v (const JSValue*)
 * @param p (const Piece*) those of v; without characters where a string is a rope or wide
 * @param n (u32)
 * @param total (u32)
 * @param wide (bool)
 * @return (JSValue)
 */
static JSValue join_flat(JSRuntime* rt, const JSValue* v, const Piece* p, u32 n, u32 total,
                         bool wide) {
    for (u32 i = 0; i < n; i++)
        if (p[i].n == total && v_str(v[i]))
            return v[i];
    for (u32 i = 0; i < n; i++)
        if (!p[i].p)
            jstr_flat(rt, as_str(v[i]));
    JSString* s = jstr_alloc(rt, total, wide);
    for (u32 i = 0, at = 0; i < n; at += p[i++].n) {
        if (!p[i].p)
            copy_units(wide ? (void*)s->w : (void*)s->l, wide, at, as_str(v[i]), 0, p[i].n);
        else if (wide)
            for (u32 k = 0; k < p[i].n; k++)
                s->w[at + k] = p[i].p[k];
        else if (p[i].n <= ROPE_MIN)
            copy_few(s->l + at, p[i].p, p[i].n);
        else
            memcpy(s->l + at, p[i].p, p[i].n);
    }
    return vcell(s);
}

/**
 * Join strings and integers; RangeError when too long.
 * @param cx (JSContext*)
 * @param v (const JSValue*) where a collection finds them
 * @param n (u32) up to JOIN_MAX
 * @return (JSValue)
 */
JSValue jstr_join_all(JSContext* cx, const JSValue* v, u32 n) {
    Piece p[JOIN_MAX];
    u64 total     = 0;
    u32 max_piece = 0;
    bool wide = false, has_rope = false;
    for (u32 i = 0; i < n; i++) {
        if (!piece_of(v[i], &p[i])) {
            JSString* s = as_str(v[i]);
            p[i].p      = NULL;
            p[i].n      = jstr_len(s);
            wide |= jstr_wide(s);
            has_rope |= (s->h.flags & SF_ROPE) != 0;
        }
        if (p[i].n > max_piece)
            max_piece = p[i].n;
        total += p[i].n;
    }
    if (total > JSTR_MAX)
        return jerr_range(cx, "Invalid string length");
    if (total <= JOIN_FLAT || (!has_rope && total <= JOIN_DIRECT && max_piece * 4 <= total * 3))
        return join_flat(cx->rt, v, p, n, (u32)total, wide);
    JSValue all = 0;
    for (u32 i = 0, k; i < n; i += k) {
        u32 run = p[i].n;
        bool rw = !p[i].p && jstr_wide(as_str(v[i]));
        for (k = 1; i + k < n && run + p[i + k].n <= JOIN_FLAT; k++) {
            run += p[i + k].n;
            rw |= !p[i + k].p && jstr_wide(as_str(v[i + k]));
        }
        JSValue part = k == 1 && v_str(v[i]) ? v[i] : join_flat(cx->rt, v + i, p + i, k, run, rw);
        all          = all ? TRY(jstr_concat(cx, as_str(all), as_str(part))) : part;
    }
    return all;
}

/**
 * Return the units [from, to), clamped; long pieces share the storage of s.
 * @param cx (JSContext*)
 * @param s (JSString*)
 * @param from (u32)
 * @param to (u32)
 * @return (JSValue)
 */
JSValue jstr_sub(JSContext* cx, JSString* s, u32 from, u32 to) {
    JSRuntime* rt = cx->rt;
    u32 len       = jstr_len(s);
    if (to > len)
        to = len;
    if (from >= to)
        return vcell(rt->empty_str);
    u32 n = to - from;
    if (n == len)
        return vcell(s);
    jstr_flat(rt, s);
    if (n == 1)
        return jstr_char(rt, jstr_at(s, from));
    bool wide      = jstr_wide(s);
    JSString* base = s->h.flags & SF_SLICE ? s->base : s;
    if (n <= 24 || (n < 2048 && n < jstr_len(base) / 32)) {
        if (wide)
            return vcell(jstr_utf16(rt, jstr_w(s) + from, n));
        return vcell(jstr_latin1(rt, jstr_l(s) + from, n));
    }
    JSString* r = gc_alloc(rt, sizeof(JSString), T_STRING);
    r->h.aux    = n;
    r->h.flags  = (u8)(SF_SLICE | (wide ? SF_WIDE : 0));
    r->off      = (s->h.flags & SF_SLICE ? s->off : 0) + from;
    r->base     = base;
    return vcell(r);
}

/**
 * Four units at a time, 16 bits for each, so that both representations of a string hash alike.
 * @param h (u64)
 * @param four (u64)
 * @return (u64)
 */
static inline u64 hash_step(u64 h, u64 four) {
    h = (h ^ four) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

/**
 * Fold a hash state to 32 bits with the top bit set, so that it is never 0.
 * @param h (u64)
 * @return (u32)
 */
static inline u32 hash_end(u64 h) { return (u32)(h ^ h >> 32) | 0x80000000u; }

/**
 * Hash n Latin-1 characters.
 * @param p (const u8*)
 * @param n (u32)
 * @return (u32)
 */
static u32 hash_units8(const u8* p, u32 n) {
    u64 h = str_seed() ^ n;
    for (; n;) {
        u32 k = MIN(n, 4), v = 0;
        if (k == 4)
            memcpy(&v, p, 4);
        else
            for (u32 i = 0; i < k; i++)
                v |= (u32)p[i] << (8 * i);
        u64 w = (v | (u64)v << 16) & 0x0000FFFF0000FFFFull;
        h     = hash_step(h, (w | w << 8) & 0x00FF00FF00FF00FFull);
        p += k;
        n -= k;
    }
    return hash_end(h);
}

/**
 * Hash n UTF-16 units; equal text hashes like hash_units8.
 * @param p (const u16*)
 * @param n (u32)
 * @return (u32)
 */
static u32 hash_units16(const u16* p, u32 n) {
    u64 h = str_seed() ^ n;
    for (; n;) {
        u32 k = MIN(n, 4);
        u64 w = 0;
        for (u32 i = 0; i < k; i++)
            w |= (u64)p[i] << (16 * i);
        h = hash_step(h, w);
        p += k;
        n -= k;
    }
    return hash_end(h);
}

/**
 * Return the hash of a string, computed once and kept in it.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @return (u32)
 */
u32 jstr_hash(JSRuntime* rt, JSString* s) {
    if (s->hash)
        return s->hash;
    jstr_flat(rt, s);
    return s->hash = jstr_wide(s) ? hash_units16(jstr_w(s), jstr_len(s))
                                  : hash_units8(jstr_l(s), jstr_len(s));
}

/**
 * Compare two flat strings of the same length.
 * @param a (JSString*)
 * @param b (JSString*)
 * @return (bool)
 */
static bool units_eq(JSString* a, JSString* b) {
    u32 n   = jstr_len(a);
    bool wa = jstr_wide(a), wb = jstr_wide(b);
    if (!wa && !wb)
        return !memcmp(jstr_l(a), jstr_l(b), n);
    if (wa && wb)
        return !memcmp(jstr_w(a), jstr_w(b), (size_t)n * 2);
    const u16* w = wa ? jstr_w(a) : jstr_w(b);
    const u8* l  = wa ? jstr_l(b) : jstr_l(a);
    for (u32 i = 0; i < n; i++)
        if (w[i] != l[i])
            return false;
    return true;
}

/**
 * Tell whether two strings have the same units.
 * @param rt (JSRuntime*)
 * @param a (JSString*)
 * @param b (JSString*)
 * @return (bool)
 */
bool jstr_eq(JSRuntime* rt, JSString* a, JSString* b) {
    if (a == b)
        return true;
    if (jstr_len(a) != jstr_len(b))
        return false;
    if ((a->h.flags & b->h.flags & SF_ATOM) || (a->hash && b->hash && a->hash != b->hash))
        return false;
    jstr_flat(rt, a);
    jstr_flat(rt, b);
    return units_eq(a, b);
}

/**
 * Compare by code units: -1, 0 or 1.
 * @param rt (JSRuntime*)
 * @param a (JSString*)
 * @param b (JSString*)
 * @return (int)
 */
int jstr_cmp(JSRuntime* rt, JSString* a, JSString* b) {
    if (a == b)
        return 0;
    jstr_flat(rt, a);
    jstr_flat(rt, b);
    u32 la = jstr_len(a), lb = jstr_len(b), n = MIN(la, lb);
    if (!jstr_wide(a) && !jstr_wide(b)) {
        int c = memcmp(jstr_l(a), jstr_l(b), n);
        if (c)
            return c < 0 ? -1 : 1;
    } else
        for (u32 i = 0; i < n; i++) {
            u32 x = jstr_at(a, i), y = jstr_at(b, i);
            if (x != y)
                return x < y ? -1 : 1;
        }
    return la < lb ? -1 : la > lb;
}

/**
 * Store an interned string in the first free or deleted slot; there must be one.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @return (void)
 */
static void atoms_put(JSRuntime* rt, JSString* s) {
    u32 i = s->hash & (rt->atoms_cap - 1);
    while ((uintptr_t)rt->atoms_tab[i] > 1)
        i = (i + 1) & (rt->atoms_cap - 1);
    rt->atoms_tab[i] = s;
}

/**
 * Rebuild the intern table for its live strings, dropping tombstones.
 * @param rt (JSRuntime*)
 * @return (void)
 */
static void atoms_grow(JSRuntime* rt) {
    u32 oc         = rt->atoms_cap;
    JSString** old = rt->atoms_tab;
    u32 nc         = 1024;
    while (nc < rt->atoms_n * 3)
        nc *= 2;
    rt->atoms_tab  = xcalloc(nc, sizeof(JSString*));
    rt->atoms_cap  = nc;
    rt->atoms_dead = rt->atoms_n;
    for (u32 i = 0; i < oc; i++)
        if ((uintptr_t)old[i] > 1)
            atoms_put(rt, old[i]);
    free(old);
}

/**
 * atoms_dead counts used slots, live or tombstone, so probes always end.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @return (void)
 */
static void atoms_insert(JSRuntime* rt, JSString* s) {
    if ((rt->atoms_dead + 1) * 4 > rt->atoms_cap * 3)
        atoms_grow(rt);
    s->h.flags |= SF_ATOM;
    atoms_put(rt, s);
    rt->atoms_n++;
    rt->atoms_dead++;
}

/**
 * Return the interned string with these units, or NULL.
 * @param rt (JSRuntime*)
 * @param hash (u32)
 * @param p (const void*)
 * @param wide (bool)
 * @param n (u32)
 * @return (JSString*)
 */
static JSString* atoms_find(JSRuntime* rt, u32 hash, const void* p, bool wide, u32 n) {
    if (!rt->atoms_cap)
        return NULL;
    for (u32 i = hash & (rt->atoms_cap - 1);; i = (i + 1) & (rt->atoms_cap - 1)) {
        JSString* s = rt->atoms_tab[i];
        if (!s)
            return NULL;
        if ((uintptr_t)s == 1 || s->hash != hash || jstr_len(s) != n)
            continue;
        if (!wide && !jstr_wide(s)) {
            if (!memcmp(jstr_l(s), p, n))
                return s;
            continue;
        }
        if (wide && jstr_wide(s)) {
            if (!memcmp(jstr_w(s), p, (size_t)n * 2))
                return s;
            continue;
        }
        u32 k = 0;
        while (k < n && jstr_at(s, k) == (wide ? ((const u16*)p)[k] : ((const u8*)p)[k]))
            k++;
        if (k == n)
            return s;
    }
}

/**
 * Return the interned string equal to s, which becomes it when there is none; not for indices.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @return (JSString*)
 */
JSString* jstr_atomize(JSRuntime* rt, JSString* s) {
    if (s->h.flags & SF_ATOM)
        return s;
    u32 h = jstr_hash(rt, s), n = jstr_len(s);
    JSString* f = atoms_find(rt, h, jstr_wide(s) ? (const void*)jstr_w(s) : (const void*)jstr_l(s),
                             jstr_wide(s), n);
    if (f)
        return f;
    if (s->h.flags & SF_SLICE) {
        f = jstr_alloc(rt, n, jstr_wide(s));
        copy_units(jstr_wide(s) ? (void*)f->w : (void*)f->l, jstr_wide(s), 0, s, 0, n);
        f->hash = h;
        s       = f;
    }
    atoms_insert(rt, s);
    return s;
}

/**
 * Tell whether a flat string is a canonical array index and return its number.
 * @param s (JSString*)
 * @param out (u32*)
 * @return (bool)
 */
bool jstr_is_index(JSString* s, u32* out) {
    u32 n = jstr_len(s);
    if (n == 0 || n > 10 || (s->h.flags & (SF_ATOM | SF_ROPE)))
        return false;
    u32 c = jstr_at(s, 0);
    if (c - '0' > 9 || (c == '0' && n > 1))
        return false;
    u64 v = 0;
    for (u32 i = 0; i < n; i++) {
        c = jstr_at(s, i);
        if (c - '0' > 9)
            return false;
        v = v * 10 + (c - '0');
    }
    if (v >= 0xFFFFFFFFull)
        return false;
    *out = (u32)v;
    return true;
}

/**
 * Convert a string to a property key.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @return (PropKey)
 */
PropKey jstr_to_key(JSRuntime* rt, JSString* s) {
    if (s->h.flags & SF_ATOM)
        return vcell(s);
    KeyEnt* e = &rt->keys[(uintptr_t)s >> 5 & (KEY_CACHE - 1)];
    if (e->s == s)
        return e->key;
    u32 i;
    jstr_flat(rt, s);
    e->key = jstr_is_index(s, &i) ? KEY_INDEX(i) : vcell(jstr_atomize(rt, s));
    e->s   = s;
    return e->key;
}

/**
 * Tell whether a WTF-8 string is a canonical array index and return its number.
 * @param s (Str)
 * @param out (u32*)
 * @return (bool)
 */
static bool utf8_index(Str s, u32* out) {
    if (!s.n || s.n > 10 || !ch_digit(s.p[0]) || (s.p[0] == '0' && s.n > 1))
        return false;
    u64 v = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (!ch_digit(s.p[i]))
            return false;
        v = v * 10 + (u64)(s.p[i] - '0');
    }
    if (v >= 0xFFFFFFFFull)
        return false;
    *out = (u32)v;
    return true;
}

/**
 * Return the interned string of a WTF-8 text; array indices become plain strings.
 * @param rt (JSRuntime*)
 * @param s (Str)
 * @return (JSString*)
 */
JSString* jstr_intern_utf8(JSRuntime* rt, Str s) {
    u32 idx;
    if (s.n == 1 && (u8)s.p[0] < 128 && !ch_digit(s.p[0]))
        return jstr_atomize(rt, as_str(rt->char_strs[(u8)s.p[0]]));
    if (utf8_index(s, &idx))
        return jstr_utf8(rt, s);
    if (is_ascii(s.p, s.n)) {
        u32 h       = hash_units8((const u8*)s.p, (u32)s.n);
        JSString* f = atoms_find(rt, h, s.p, false, (u32)s.n);
        if (f)
            return f;
        if (s.n == 1)
            return jstr_atomize(rt, as_str(rt->char_strs[(u8)s.p[0]]));
        f = jstr_alloc(rt, (u32)s.n, false);
        if (s.n)
            memcpy(f->l, s.p, s.n);
        f->hash = h;
        atoms_insert(rt, f);
        return f;
    }
    return jstr_atomize(rt, jstr_utf8(rt, s));
}

/**
 * Return the interned string of UTF-16 units; array indices become plain strings.
 * @param rt (JSRuntime*)
 * @param p (const u16*)
 * @param n (u32)
 * @return (JSString*)
 */
JSString* jstr_intern_utf16(JSRuntime* rt, const u16* p, u32 n) {
    JSString* s = jstr_utf16(rt, p, n);
    u32 idx;
    return jstr_is_index(s, &idx) ? s : jstr_atomize(rt, s);
}

/**
 * Return the property key of a WTF-8 name.
 * @param rt (JSRuntime*)
 * @param s (Str)
 * @return (PropKey)
 */
PropKey atom_utf8(JSRuntime* rt, Str s) {
    u32 idx;
    if (utf8_index(s, &idx))
        return KEY_INDEX(idx);
    return vcell(jstr_intern_utf8(rt, s));
}

/**
 * Return the property key of a NUL-terminated name.
 * @param rt (JSRuntime*)
 * @param z (const char*)
 * @return (PropKey)
 */
PropKey atom_c(JSRuntime* rt, const char* z) { return atom_utf8(rt, str_c(z)); }

/**
 * Tell whether a key is the string z, which must be ASCII; false for symbols and indices.
 * @param k (PropKey)
 * @param z (const char*)
 * @return (bool)
 */
bool key_eq_c(PropKey k, const char* z) {
    if (!key_is_string(k))
        return false;
    JSString* s = as_str(k);
    size_t n    = strlen(z);
    return !jstr_wide(s) && jstr_len(s) == n && !memcmp(jstr_l(s), z, n);
}

/**
 * Convert a key to the value script sees: a string or symbol.
 * @param rt (JSRuntime*)
 * @param k (PropKey)
 * @return (JSValue)
 */
JSValue key_to_value(JSRuntime* rt, PropKey k) {
    if (!key_is_index(k))
        return k;
    u32 i = (u32)k;
    if (i < 10)
        return rt->char_strs['0' + i];
    char b[12];
    int n = 0;
    char t[12];
    while (i) {
        t[n++] = (char)('0' + i % 10);
        i /= 10;
    }
    for (int j = 0; j < n; j++)
        b[j] = t[n - 1 - j];
    return vcell(jstr_latin1(rt, (u8*)b, (u32)n));
}

/**
 * Convert a key to a value for host hooks, where indices are numbers.
 * @param k (PropKey)
 * @return (JSValue)
 */
JSValue key_to_native(PropKey k) { return key_is_index(k) ? jv_i64((u32)k) : k; }

/**
 * Linear search for the inputs on which plain comparison goes quadratic. rev: both strings are read
 * backwards.
 * @param h (JSString*)
 * @param nd (JSString*)
 * @param from (u32)
 * @param rev (bool)
 * @return (i64)
 */
static i64 find_kmp(JSString* h, JSString* nd, u32 from, bool rev) {
    u32 n = jstr_len(h), m = jstr_len(nd), *back = xmalloc((size_t)m * 4), k = 0;
    i64 at = -1;
#define HAY(i) jstr_at(h, rev ? n - 1 - (i) : (i))
#define NDL(i) jstr_at(nd, rev ? m - 1 - (i) : (i))
    back[0] = 0;
    for (u32 i = 1; i < m; i++) {
        while (k && NDL(i) != NDL(k))
            k = back[k - 1];
        k += NDL(i) == NDL(k);
        back[i] = k;
    }
    k = 0;
    for (u32 i = from; i < n && at < 0; i++) {
        while (k && HAY(i) != NDL(k))
            k = back[k - 1];
        k += HAY(i) == NDL(k);
        if (k == m)
            at = i + 1 - m;
    }
#undef HAY
#undef NDL
    free(back);
    return at;
}

typedef u8 V16 __attribute__((vector_size(16)));

/**
 * Find the next i in [i, last] with h[i] == a and h[i+m-1] == b; past last when there is none.
 * @param h (const u8*)
 * @param i (size_t)
 * @param last (size_t)
 * @param m (size_t)
 * @param a (u8)
 * @param b (u8)
 * @return (size_t)
 */
static size_t next_pair(const u8* h, size_t i, size_t last, size_t m, u8 a, u8 b) {
    const V16 va = (V16){0} + a, vb = (V16){0} + b;
    for (; i + 15 <= last; i += 16) {
        V16 x, y;
        memcpy(&x, h + i, 16);
        memcpy(&y, h + i + m - 1, 16);
        const V16 hit = (V16)(x == va) & (V16)(y == vb);
        u64 w[2];
        memcpy(w, &hit, 16);
        if (w[0])
            return i + (size_t)__builtin_ctzll(w[0]) / 8;
        if (w[1])
            return i + 8 + (size_t)__builtin_ctzll(w[1]) / 8;
    }
    while (i <= last && (h[i] != a || h[i + m - 1] != b))
        i++;
    return i;
}

/**
 * Return the first index of nd at or after from, or -1; linear even for hostile input.
 * @param rt (JSRuntime*)
 * @param h (JSString*)
 * @param nd (JSString*)
 * @param from (u32)
 * @return (i64)
 */
i64 jstr_index_of(JSRuntime* rt, JSString* h, JSString* nd, u32 from) {
    u32 n = jstr_len(h), m = jstr_len(nd);
    if (from > n)
        from = n;
    if (!m)
        return from;
    if (m > n - from)
        return -1;
    jstr_flat(rt, h);
    jstr_flat(rt, nd);
    u64 budget = (u64)n * 8 + 4096;
    u32 last   = n - m;
    if (!jstr_wide(h) && !jstr_wide(nd)) {
        const u8 *p = jstr_l(h), *d = jstr_l(nd);
        if (m == 1) {
            const u8* q = memchr(p + from, d[0], n - from);
            return q ? q - p : -1;
        }
        for (size_t i = from; (i = next_pair(p, i, last, m, d[0], d[m - 1])) <= last; i++) {
            if (!memcmp(p + i, d, m))
                return (i64)i;
            if (budget < m)
                return find_kmp(h, nd, (u32)i + 1, false);
            budget -= m;
        }
        return -1;
    }
    u32 c0 = jstr_at(nd, 0);
    for (u32 i = from; i <= last; i++) {
        if (jstr_at(h, i) != c0)
            continue;
        u32 k = 1;
        while (k < m && jstr_at(h, i + k) == jstr_at(nd, k))
            k++;
        if (k == m)
            return i;
        if (budget < k)
            return find_kmp(h, nd, i + 1, false);
        budget -= k;
    }
    return -1;
}

/**
 * Return the last index of nd at or before from, or -1; linear even for hostile input.
 * @param rt (JSRuntime*)
 * @param h (JSString*)
 * @param nd (JSString*)
 * @param from (u32)
 * @return (i64)
 */
i64 jstr_last_index_of(JSRuntime* rt, JSString* h, JSString* nd, u32 from) {
    u32 n = jstr_len(h), m = jstr_len(nd);
    if (m > n)
        return -1;
    jstr_flat(rt, h);
    jstr_flat(rt, nd);
    u64 budget = (u64)n * 8 + 4096;
    for (i64 i = MIN(from, n - m); i >= 0; i--) {
        u32 k = 0;
        while (k < m && jstr_at(h, (u32)i + k) == jstr_at(nd, k))
            k++;
        if (k == m)
            return i;
        if (budget < k) {
            i64 r = i ? find_kmp(h, nd, n - ((u32)i - 1 + m), true) : -1;
            return r < 0 ? -1 : (i64)n - r - m;
        }
        budget -= k;
    }
    return -1;
}

/**
 * Append a string to a buffer as WTF-8.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @param out (Buf*)
 * @return (void)
 */
void jstr_to_buf(JSRuntime* rt, JSString* s, Buf* out) {
    jstr_flat(rt, s);
    if (jstr_wide(s))
        utf16_to_utf8(jstr_w(s), jstr_len(s), out);
    else
        latin1_to_utf8(jstr_l(s), jstr_len(s), out);
}

/**
 * Return a string as UTF-16; free(*to_free) afterwards, which is NULL when s was used itself.
 * @param rt (JSRuntime*)
 * @param s (JSString*)
 * @param to_free (u16**)
 * @return (const u16*)
 */
const u16* jstr_u16(JSRuntime* rt, JSString* s, u16** to_free) {
    jstr_flat(rt, s);
    *to_free = NULL;
    if (jstr_wide(s))
        return jstr_w(s);
    u32 n       = jstr_len(s);
    const u8* p = jstr_l(s);
    u16* w = *to_free = xmalloc((size_t)n * 2 + 2);
    for (u32 i = 0; i < n; i++)
        w[i] = p[i];
    return w;
}

/**
 * Convert the builder's content from Latin-1 to UTF-16.
 * @param b (StrBuild*)
 * @return (void)
 */
static void sb_widen(StrBuild* b) {
    u32 cap = MAX(b->cap, 32u);
    u16* w  = xmalloc((size_t)cap * 2);
    for (u32 i = 0; i < b->n; i++)
        w[i] = b->p[i];
    free(b->p);
    b->p    = (u8*)w;
    b->cap  = cap;
    b->wide = true;
}

/**
 * Make room for extra units; false when the result would exceed the maximum string length.
 * @param b (StrBuild*)
 * @param extra (u32)
 * @return (bool)
 */
static bool sb_room(StrBuild* b, u32 extra) {
    if (b->overflow || b->n + (u64)extra > JSTR_MAX) {
        b->overflow = true;
        return false;
    }
    if (b->n + extra <= b->cap)
        return true;
    u32 c = MAX(b->cap * 2, 32u);
    while (c < b->n + extra)
        c *= 2;
    b->p   = xreallocarray(b->p, c, b->wide ? 2 : 1);
    b->cap = c;
    return true;
}

/**
 * Append one code unit; past the maximum length only the overflow flag is set.
 * @param b (StrBuild*)
 * @param u (u32)
 * @return (void)
 */
void sb_put(StrBuild* b, u32 u) {
    if (u > 255 && !b->wide)
        sb_widen(b);
    if (!sb_room(b, 1))
        return;
    if (b->wide)
        ((u16*)(void*)b->p)[b->n++] = (u16)u;
    else
        b->p[b->n++] = (u8)u;
}

/**
 * Append a code point as one or two units.
 * @param b (StrBuild*)
 * @param c (u32)
 * @return (void)
 */
void sb_put_cp(StrBuild* b, u32 c) {
    if (c > 0xFFFF) {
        sb_put(b, 0xD800 + ((c - 0x10000) >> 10));
        sb_put(b, 0xDC00 + ((c - 0x10000) & 0x3FF));
    } else
        sb_put(b, c);
}

/**
 * Append n Latin-1 characters.
 * @param b (StrBuild*)
 * @param p (const char*)
 * @param n (size_t)
 * @return (void)
 */
void sb_putn(StrBuild* b, const char* p, size_t n) {
    for (size_t i = 0; i < n; i++)
        sb_put(b, (u8)p[i]);
}

/**
 * Append a NUL-terminated Latin-1 string.
 * @param b (StrBuild*)
 * @param z (const char*)
 * @return (void)
 */
void sb_puts(StrBuild* b, const char* z) { sb_putn(b, z, strlen(z)); }

/**
 * Append the units [from, to) of a string, clamped to its length.
 * @param rt (JSRuntime*)
 * @param b (StrBuild*)
 * @param s (JSString*)
 * @param from (u32)
 * @param to (u32)
 * @return (void)
 */
void sb_put_range(JSRuntime* rt, StrBuild* b, JSString* s, u32 from, u32 to) {
    if (to > jstr_len(s))
        to = jstr_len(s);
    if (from >= to)
        return;
    jstr_flat(rt, s);
    if (jstr_wide(s) && !b->wide)
        sb_widen(b);
    if (!sb_room(b, to - from))
        return;
    copy_units(b->p, b->wide, b->n, s, from, to - from);
    b->n += to - from;
}

/**
 * Append a whole string.
 * @param rt (JSRuntime*)
 * @param b (StrBuild*)
 * @param s (JSString*)
 * @return (void)
 */
void sb_put_str(JSRuntime* rt, StrBuild* b, JSString* s) { sb_put_range(rt, b, s, 0, jstr_len(s)); }

/**
 * Free the content and reset the builder.
 * @param b (StrBuild*)
 * @return (void)
 */
void sb_free(StrBuild* b) {
    free(b->p);
    *b = (StrBuild){0};
}

/**
 * Turn the content into a string and free it; RangeError when it became too long.
 * @param cx (JSContext*)
 * @param b (StrBuild*)
 * @return (JSValue)
 */
JSValue sb_done(JSContext* cx, StrBuild* b) {
    if (b->overflow) {
        sb_free(b);
        return jerr_range(cx, "Invalid string length");
    }
    JSString* s =
        b->wide ? jstr_utf16(cx->rt, (u16*)(void*)b->p, b->n) : jstr_latin1(cx->rt, b->p, b->n);
    sb_free(b);
    return vcell(s);
}
