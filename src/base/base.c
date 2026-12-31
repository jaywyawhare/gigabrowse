#include "os.h"
#include "simd.h"
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

LogLevel log_level = LOG_WARN;

/**
 * Set log_level from the environment variable BROWSER_LOG before main runs.
 * @return (void)
 */
__attribute__((constructor)) static void log_init(void) {
    const char* e = getenv("BROWSER_LOG");
    if (!e)
        return;
    static const char* const names[] = {"debug", "info", "warn", "error"};
    for (int i = 0; i < 4; i++)
        if (!strcmp(e, names[i]))
            log_level = (LogLevel)i;
}

/**
 * Write one message to stderr with its level and module; it is cut at 2047 bytes.
 * @param l (LogLevel)
 * @param mod (const char*)
 * @param fmt (const char*)
 * @return (void)
 */
void log_at(LogLevel l, const char* mod, const char* fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%c [%s] %s\n", "DIWE"[l], mod, msg);
}

/**
 * Print a message to stderr and abort the process.
 * @param fmt (const char*)
 * @return (void)
 */
_Noreturn void panic(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("panic: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    abort();
}

/**
 * Allocate n bytes, uninitialized; never NULL, aborts when memory is out.
 * @param n (size_t)
 * @return (void*)
 */
void* xmalloc(size_t n) {
    void* p = malloc(n ? n : 1);
    if (!p)
        panic("out of memory (%zu)", n);
    return p;
}

/**
 * Allocate c zeroed elements of s bytes; aborts on overflow or when memory is out.
 * @param c (size_t)
 * @param s (size_t)
 * @return (void*)
 */
void* xcalloc(size_t c, size_t s) {
    void* p = calloc(c ? c : 1, s ? s : 1);
    if (!p)
        panic("out of memory");
    return p;
}

/**
 * Resize an allocation to n bytes; aborts when memory is out.
 * @param q (void*)
 * @param n (size_t)
 * @return (void*)
 */
void* xrealloc(void* q, size_t n) {
    void* p = realloc(q, n ? n : 1);
    if (!p)
        panic("out of memory (%zu)", n);
    return p;
}

/**
 * Resize an allocation to c elements of s bytes; aborts on overflow or when memory is out.
 * @param q (void*)
 * @param c (size_t)
 * @param s (size_t)
 * @return (void*)
 */
void* xreallocarray(void* q, size_t c, size_t s) {
    size_t n;
    if (__builtin_mul_overflow(c, s, &n))
        panic("allocation overflow");
    return xrealloc(q, n);
}

/**
 * Return pages of freed memory to the system.
 * @return (void)
 */
void mem_trim(void) { os_mem_trim(); }

/**
 * Compare two strings for equality, ignoring the case of ASCII letters.
 * @param a (Str)
 * @param b (Str)
 * @return (bool)
 */
bool str_ieq(Str a, Str b) {
    if (a.n != b.n)
        return false;
    for (size_t i = 0; i < a.n; i++)
        if (ch_lower((u8)a.p[i]) != ch_lower((u8)b.p[i]))
            return false;
    return true;
}

/**
 * Tell whether s begins with prefix, in any case.
 * @param s (Str)
 * @param prefix (Str)
 * @return (bool)
 */
bool str_istarts(Str s, Str prefix) { return str_ieq(str_sub(s, 0, prefix.n), prefix); }

/**
 * Tell whether a text is as a pattern says.
 * @param s (Str)
 * @param like (Str) with * for any text and ? for any character
 * @param any_case (bool)
 * @return (bool)
 */
bool str_fits(Str s, Str like, bool any_case) {
    size_t i = 0, k = 0, star = SIZE_MAX, from = 0;
    while (k < s.n) {
        if (i < like.n && like.p[i] == '*') {
            star = i++;
            from = k;
        } else if (i < like.n && (like.p[i] == '?' || like.p[i] == s.p[k] ||
                                  (any_case && ch_lower(like.p[i]) == ch_lower(s.p[k])))) {
            i++;
            k++;
        } else if (star != SIZE_MAX) {
            i = star + 1;
            k = ++from;
        } else
            return false;
    }
    while (i < like.n && like.p[i] == '*')
        i++;
    return i == like.n;
}

/**
 * Tell whether one of the words in a text is a word, ignoring ASCII case.
 * @param s (Str)
 * @param word (Str)
 * @return (bool)
 */
bool str_has_word(Str s, Str word) {
    for (size_t i = 0; i < s.n;) {
        while (i < s.n && ch_ws(s.p[i]))
            i++;
        size_t a = i;
        while (i < s.n && !ch_ws(s.p[i]))
            i++;
        if (str_ieq(str_sub(s, a, i), word))
            return true;
    }
    return false;
}

/**
 * Order two strings by their bytes: negative, zero or positive, a prefix before the longer one.
 * @param a (Str)
 * @param b (Str)
 * @return (int)
 */
int str_cmp(Str a, Str b) {
    size_t n = MIN(a.n, b.n);
    int c    = n ? memcmp(a.p, b.p, n) : 0;
    return c ? c : (a.n > b.n) - (a.n < b.n);
}

/**
 * Tell whether s begins with f.
 * @param s (Str)
 * @param f (Str)
 * @return (bool)
 */
bool str_starts(Str s, Str f) { return s.n >= f.n && str_eq(str_n(s.p, f.n), f); }

/**
 * Tell whether s ends with f.
 * @param s (Str)
 * @param f (Str)
 * @return (bool)
 */
bool str_ends(Str s, Str f) { return s.n >= f.n && str_eq(str_n(s.p + (s.n - f.n), f.n), f); }

/**
 * Return the offset of the first d in s, 0 for an empty d, or -1 when absent.
 * @param s (Str)
 * @param d (Str)
 * @return (ptrdiff_t)
 */
ptrdiff_t str_find(Str s, Str d) {
    if (!d.n)
        return 0;
    if (s.n < d.n)
        return -1;
    const char* q = memmem(s.p, s.n, d.p, d.n);
    return q ? q - s.p : -1;
}

/**
 * Return the offset of the first byte c in s, or -1 when absent.
 * @param s (Str)
 * @param c (char)
 * @return (ptrdiff_t)
 */
ptrdiff_t str_find_ch(Str s, char c) {
    const char* q = s.n ? memchr(s.p, c, s.n) : NULL;
    return q ? q - s.p : -1;
}

/**
 * Borrow the bytes from..to of s; both ends are clamped, so the result may be empty.
 * @param s (Str)
 * @param from (size_t)
 * @param to (size_t)
 * @return (Str)
 */
Str str_sub(Str s, size_t from, size_t to) {
    if (to > s.n)
        to = s.n;
    if (from >= to)
        return (Str){s.p, 0};
    return (Str){s.p + from, to - from};
}

/**
 * Convert an offset in UTF-16 units to bytes, at most the length of s.
 * @param s (Str)
 * @param units (u32)
 * @return (size_t)
 */
size_t utf16_to_bytes(Str s, u32 units) {
    const char *p = s.p, *e = s.p + s.n;
    while (p < e && units) {
        u32 k = utf8_next(&p, e) >= 0x10000 ? 2 : 1;
        units -= MIN(k, units);
    }
    return (size_t)(p - s.p);
}

/**
 * Borrow the start of a UTF-8 string, cut between characters.
 * @param s (Str)
 * @param max (size_t) bytes
 * @return (Str)
 */
Str str_cut(Str s, size_t max) {
    if (s.n > max)
        for (s.n = max; s.n && ((u8)s.p[s.n] & 0xc0) == 0x80;)
            s.n--;
    return s;
}

/**
 * Borrow s without the ASCII whitespace at its ends.
 * @param s (Str)
 * @return (Str)
 */
Str str_trim(Str s) {
    while (s.n && ch_ws((u8)s.p[0])) {
        s.p++;
        s.n--;
    }
    while (s.n && ch_ws((u8)s.p[s.n - 1]))
        s.n--;
    return s;
}

/**
 * Copy s into a new NUL-terminated string, which the caller frees.
 * @param s (Str)
 * @return (char*)
 */
char* str_dupz(Str s) {
    char* p = xmalloc(s.n + 1);
    if (s.n)
        memcpy(p, s.p, s.n);
    p[s.n] = 0;
    return p;
}

static u64 hash_seed_v;

/**
 * Choose the random, nonzero hash seed of this process unless it is already set.
 * @return (void)
 */
__attribute__((constructor(101))) static void hash_seed_init(void) {
    if (!hash_seed_v) {
        os_random(&hash_seed_v, sizeof hash_seed_v);
        hash_seed_v |= 1;
    }
}

/**
 * Return the hash seed, choosing it first when a constructor runs earlier than ours.
 * @return (u64)
 */
static inline u64 hash_seed(void) {
    if (UNLIKELY(!hash_seed_v))
        hash_seed_init();
    return hash_seed_v;
}

/**
 * Multiply to 128 bits and fold the halves together: the mixing step of str_hash.
 * @param a (u64)
 * @param b (u64)
 * @return (u64)
 */
static inline u64 mix(u64 a, u64 b) {
    __uint128_t r = (__uint128_t)a * b;
    return (u64)r ^ (u64)(r >> 64);
}

/**
 * Hash a string with the seed of this process; values differ from run to run.
 * @param s (Str)
 * @return (u64)
 */
u64 str_hash(Str s) {
    u64 seed = hash_seed(), h = seed ^ (s.n * 0x9E3779B97F4A7C15ull), w;
    const char* p = s.p;
    size_t n      = s.n;
    while (n >= 8) {
        memcpy(&w, p, 8);
        h = mix(h ^ w ^ 0xA0761D6478BD642Full, seed ^ 0xE7037ED1A0B428DBull);
        p += 8;
        n -= 8;
    }
    w = 0;
    if (n)
        memcpy(&w, p, n);
    return mix(h ^ w ^ 0x8EBC6AF09C88C6E3ull, seed ^ 0x589965CC75374CC3ull);
}

struct ArenaBlock {
    ArenaBlock* next;
    size_t used, cap;
    size_t pad_;
};

_Static_assert(sizeof(ArenaBlock) % 16 == 0, "arena header alignment");

/**
 * Set the size of the first block of an arena that is still empty; later it has no effect.
 * @param a (Arena*)
 * @param n (size_t)
 * @return (void)
 */
void arena_start(Arena* a, size_t n) {
    if (!a->head)
        a->total = n;
}

/**
 * Return n zeroed bytes, 16-byte aligned, that live until arena_free; aborts when out of memory.
 * @param a (Arena*)
 * @param n (size_t)
 * @return (void*)
 */
void* arena_alloc(Arena* a, size_t n) {
    if (n > SIZE_MAX / 2)
        panic("arena allocation too large");
    n             = (n + 15) & ~(size_t)15;
    ArenaBlock* b = a->head;
    if (!b || b->cap - b->used < n) {
        size_t cap = MAX(b          ? MIN(b->cap * 2, (size_t)1 << 20)
                         : a->total ? a->total
                                    : (size_t)4096,
                         n);
        if (!b)
            a->total = 0;
        ArenaBlock* nb = xcalloc(1, sizeof(ArenaBlock) + cap);
        nb->cap        = cap;
        nb->next       = b;
        a->head = b = nb;
        a->total += cap;
    }
    void* p = (char*)(b + 1) + b->used;
    b->used += n;
    return p;
}

/**
 * Copy s into the arena with a NUL after it.
 * @param a (Arena*)
 * @param s (Str)
 * @return (Str)
 */
Str arena_str(Arena* a, Str s) {
    char* p = arena_alloc(a, s.n + 1);
    if (s.n)
        memcpy(p, s.p, s.n);
    return (Str){p, s.n};
}

/**
 * Format into the arena and return the text, which has a NUL after it.
 * @param a (Arena*)
 * @param fmt (const char*)
 * @return (Str)
 */
Str arena_printf(Arena* a, const char* fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0)
        panic("bad format");
    char* p = arena_alloc(a, (size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, fmt, aq);
    va_end(aq);
    return (Str){p, (size_t)n};
}

/**
 * Free everything the arena handed out and leave it empty and usable.
 * @param a (Arena*)
 * @return (void)
 */
void arena_free(Arena* a) {
    for (ArenaBlock *b = a->head, *nx; b; b = nx) {
        nx = b->next;
        free(b);
    }
    *a = (Arena){0};
}

/**
 * Make room for extra more bytes, at least doubling the capacity when it has to grow.
 * @param b (Buf*)
 * @param extra (size_t)
 * @return (void)
 */
void buf_reserve(Buf* b, size_t extra) {
    size_t need;
    if (__builtin_add_overflow(b->n, extra, &need))
        panic("buffer overflow");
    if (need <= b->cap)
        return;
    size_t c = b->cap ? b->cap : 64;
    while (c < need)
        c = c > SIZE_MAX / 2 ? need : c * 2;
    b->p   = xrealloc(b->p, c);
    b->cap = c;
}

/**
 * Append n bytes.
 * @param b (Buf*)
 * @param p (const void*)
 * @param n (size_t)
 * @return (void)
 */
void buf_put(Buf* b, const void* p, size_t n) {
    if (!n)
        return;
    buf_reserve(b, n);
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

/**
 * Append one byte.
 * @param b (Buf*)
 * @param c (char)
 * @return (void)
 */
void buf_putc(Buf* b, char c) {
    buf_reserve(b, 1);
    b->p[b->n++] = c;
}

/**
 * Append a string.
 * @param b (Buf*)
 * @param s (Str)
 * @return (void)
 */
void buf_puts(Buf* b, Str s) { buf_put(b, s.p, s.n); }

/**
 * Append formatted text; the NUL written after it is not counted.
 * @param b (Buf*)
 * @param fmt (const char*)
 * @return (void)
 */
void buf_printf(Buf* b, const char* fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0)
        panic("bad format");
    buf_reserve(b, (size_t)n + 1);
    vsnprintf(b->p + b->n, (size_t)n + 1, fmt, aq);
    va_end(aq);
    b->n += (size_t)n;
}

/**
 * Append bytes as hexadecimal digits.
 * @param b (Buf*)
 * @param p (const u8*)
 * @param n (size_t)
 * @return (void)
 */
void hex_put(Buf* b, const u8* p, size_t n) {
    for (size_t i = 0; i < n; i++)
        buf_printf(b, "%02x", p[i]);
}

/**
 * Read exactly n bytes written as hexadecimal digits.
 * @param s (Str)
 * @param out (u8*)
 * @param n (size_t)
 * @return (bool)
 */
bool hex_read(Str s, u8* out, size_t n) {
    if (s.n != n * 2)
        return false;
    for (size_t i = 0; i < n; i++) {
        int a = ch_hex(s.p[2 * i]), b = ch_hex(s.p[2 * i + 1]);
        if (a < 0 || b < 0)
            return false;
        out[i] = (u8)(a << 4 | b);
    }
    return true;
}

/**
 * Append a code point as WTF-8; one above U+10FFFF becomes U+FFFD.
 * @param b (Buf*)
 * @param cp (u32)
 * @return (void)
 */
void buf_put_cp(Buf* b, u32 cp) {
    char t[4];
    buf_put(b, t, (size_t)utf8_put(t, cp));
}

/**
 * Free the bytes and leave the buffer empty and usable.
 * @param b (Buf*)
 * @return (void)
 */
void buf_free(Buf* b) {
    free(b->p);
    *b = (Buf){0};
}

/**
 * Return the slot that holds key, or the free slot where it belongs; the map must have slots.
 * @param m (const Map*)
 * @param key (Str)
 * @param h (u64)
 * @return (size_t)
 */
static size_t map_slot(const Map* m, Str key, u64 h) {
    size_t i = h & (m->cap - 1);
    while (m->ents[i].used && !(m->ents[i].hash == h && str_eq(m->ents[i].key, key)))
        i = (i + 1) & (m->cap - 1);
    return i;
}

/**
 * Return the value stored under key, or NULL when the key is absent.
 * @param m (const Map*)
 * @param key (Str)
 * @return (void*)
 */
void* map_get(const Map* m, Str key) {
    if (!m->n)
        return NULL;
    MapEnt* e = &m->ents[map_slot(m, key, str_hash(key))];
    return e->used ? e->val : NULL;
}

/**
 * Tell whether key is in the map, whatever its value.
 * @param m (const Map*)
 * @param key (Str)
 * @return (bool)
 */
bool map_has(const Map* m, Str key) {
    return m->n && m->ents[map_slot(m, key, str_hash(key))].used;
}

/**
 * Store val under key, replacing the old value; the key is copied when it is new.
 * @param m (Map*)
 * @param key (Str)
 * @param val (void*)
 * @return (void)
 */
void map_set(Map* m, Str key, void* val) {
    if ((m->n + 1) * 4 > m->cap * 3) {
        Map g  = {.cap = m->cap ? m->cap * 2 : 16, .n = m->n};
        g.ents = xcalloc(g.cap, sizeof(MapEnt));
        for (size_t i = 0; i < m->cap; i++)
            if (m->ents[i].used)
                g.ents[map_slot(&g, m->ents[i].key, m->ents[i].hash)] = m->ents[i];
        free(m->ents);
        *m = g;
    }
    u64 h     = str_hash(key);
    MapEnt* e = &m->ents[map_slot(m, key, h)];
    if (!e->used) {
        *e = (MapEnt){.key = {str_dupz(key), key.n}, .hash = h, .used = true};
        m->n++;
    }
    e->val = val;
}

/**
 * Remove key and free its copy, not the value; false when it was absent.
 * @param m (Map*)
 * @param key (Str)
 * @return (bool)
 */
bool map_del(Map* m, Str key) {
    if (!m->n)
        return false;
    size_t mask = m->cap - 1, i = map_slot(m, key, str_hash(key));
    if (!m->ents[i].used)
        return false;
    free((char*)m->ents[i].key.p);
    for (size_t j = (i + 1) & mask; m->ents[j].used; j = (j + 1) & mask) {
        size_t home = m->ents[j].hash & mask;
        if (((j - home) & mask) >= ((j - i) & mask)) {
            m->ents[i] = m->ents[j];
            i          = j;
        }
    }
    m->ents[i] = (MapEnt){0};
    m->n--;
    return true;
}

/**
 * Free the table and its key copies, not the values, and leave the map empty and usable.
 * @param m (Map*)
 * @return (void)
 */
void map_free(Map* m) {
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used)
            free((char*)m->ents[i].key.p);
    free(m->ents);
    *m = (Map){0};
}

#define ATOM_CHUNK 4096u

typedef struct AtomEnt {
    Str s;
    u64 hash;
} AtomEnt;

typedef struct AtomTab {
    struct AtomTab* old;
    u32 cap;
    _Atomic u32 ids[];
} AtomTab;

static _Atomic(AtomEnt*) atom_chunks[1u << 16];
static _Atomic(AtomTab*) atom_tab;
static _Atomic u32 atom_count;
static Arena atom_arena;
static pthread_mutex_t atom_lock = PTHREAD_MUTEX_INITIALIZER;

/**
 * Return the string and hash behind a nonzero atom that has been given out.
 * @param a (Atom)
 * @return (const AtomEnt*)
 */
static const AtomEnt* atom_ent(Atom a) {
    return &atomic_load_explicit(&atom_chunks[a / ATOM_CHUNK],
                                 memory_order_acquire)[a % ATOM_CHUNK];
}

/**
 * Look a string up in one table; when absent return 0 and store its free slot in *at if given.
 * @param t (const AtomTab*)
 * @param s (Str)
 * @param h (u64)
 * @param at (u32*)
 * @return (Atom)
 */
static Atom atom_probe(const AtomTab* t, Str s, u64 h, u32* at) {
    for (u32 i = (u32)h & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
        Atom a = atomic_load_explicit(&t->ids[i], memory_order_acquire);
        if (!a) {
            if (at)
                *at = i;
            return 0;
        }
        const AtomEnt* e = atom_ent(a);
        if (e->hash == h && str_eq(e->s, s))
            return a;
    }
}

/**
 * Look up a string whose hash is known without a lock; 0 when it is not interned.
 * @param s (Str)
 * @param h (u64)
 * @return (Atom)
 */
static Atom atom_find_h(Str s, u64 h) {
    const AtomTab* t = atomic_load_explicit(&atom_tab, memory_order_acquire);
    return t ? atom_probe(t, s, h, NULL) : 0;
}

/**
 * Return the atom of s, or 0 when it was never interned.
 * @param s (Str)
 * @return (Atom)
 */
Atom atom_find(Str s) { return atom_find_h(s, str_hash(s)); }

/**
 * Publish a table twice as large holding atoms 1..n; the caller holds the lock.
 * @param old (AtomTab*)
 * @param n (u32)
 * @return (AtomTab*)
 */
static AtomTab* atom_grow(AtomTab* old, u32 n) {
    u32 cap    = old ? old->cap * 2 : 4096, at;
    AtomTab* t = xcalloc(1, sizeof *t + cap * sizeof(u32));
    t->old     = old;
    t->cap     = cap;
    for (Atom a = 1; a <= n; a++) {
        const AtomEnt* e = atom_ent(a);
        atom_probe(t, e->s, e->hash, &at);
        atomic_store_explicit(&t->ids[at], a, memory_order_relaxed);
    }
    atomic_store_explicit(&atom_tab, t, memory_order_release);
    return t;
}

/**
 * Intern s and return its atom; equal strings give equal atoms on every thread.
 * @param s (Str)
 * @return (Atom)
 */
Atom atom(Str s) {
    u64 h  = str_hash(s);
    Atom a = atom_find_h(s, h);
    if (a)
        return a;
    pthread_mutex_lock(&atom_lock);
    AtomTab* t = atomic_load_explicit(&atom_tab, memory_order_relaxed);
    u32 n = atomic_load_explicit(&atom_count, memory_order_relaxed), at = 0;
    if (!t || (n + 1) * 2 > t->cap)
        t = atom_grow(t, n);
    a = atom_probe(t, s, h, &at);
    if (!a) {
        a = n + 1;
        if (a / ATOM_CHUNK >= ARRAY_LEN(atom_chunks))
            panic("too many atoms");
        if (!atomic_load_explicit(&atom_chunks[a / ATOM_CHUNK], memory_order_relaxed))
            atomic_store_explicit(&atom_chunks[a / ATOM_CHUNK],
                                  xcalloc(ATOM_CHUNK, sizeof(AtomEnt)), memory_order_release);
        AtomEnt* e = &atomic_load_explicit(&atom_chunks[a / ATOM_CHUNK],
                                           memory_order_relaxed)[a % ATOM_CHUNK];
        e->s       = arena_str(&atom_arena, s);
        e->hash    = h;
        atomic_store_explicit(&atom_count, a, memory_order_release);
        atomic_store_explicit(&t->ids[at], a, memory_order_release);
    }
    pthread_mutex_unlock(&atom_lock);
    return a;
}

/**
 * Intern the ASCII-lowercased form of s.
 * @param s (Str)
 * @return (Atom)
 */
Atom atom_lower(Str s) {
    char tmp[128], *q = s.n <= sizeof tmp ? tmp : xmalloc(s.n);
    for (size_t i = 0; i < s.n; i++)
        q[i] = (char)ch_lower((u8)s.p[i]);
    Atom a = atom(str_n(q, s.n));
    if (q != tmp)
        free(q);
    return a;
}

/**
 * Return the string of an atom, valid forever; empty for 0 and for an atom not given out.
 * @param a (Atom)
 * @return (Str)
 */
Str atom_str(Atom a) {
    return a && a <= atomic_load_explicit(&atom_count, memory_order_acquire) ? atom_ent(a)->s
                                                                             : (Str){"", 0};
}

/**
 * Follows the WHATWG maximal-subpart rule, except that surrogates decode (WTF-8).
 * @param pp (const char**)
 * @param end (const char*)
 * @return (u32)
 */
u32 utf8_next(const char** pp, const char* end) {
    const u8 *p = (const u8*)*pp, *e = (const u8*)end;
    if (p >= e)
        return CP_BAD;
    u32 c = *p++;
    if (c < 0x80) {
        *pp = (const char*)p;
        return c;
    }
    int need;
    u32 lo = 0x80, hi = 0xBF, cp;
    if (c >= 0xC2 && c <= 0xDF) {
        need = 1;
        cp   = c & 0x1F;
    } else if (c >= 0xE0 && c <= 0xEF) {
        need = 2;
        cp   = c & 0x0F;
        if (c == 0xE0)
            lo = 0xA0;
    } else if (c >= 0xF0 && c <= 0xF4) {
        need = 3;
        cp   = c & 0x07;
        if (c == 0xF0)
            lo = 0x90;
        if (c == 0xF4)
            hi = 0x8F;
    } else {
        *pp = (const char*)p;
        return CP_BAD;
    }
    while (need--) {
        if (p >= e || *p < lo || *p > hi) {
            *pp = (const char*)p;
            return CP_BAD;
        }
        cp = cp << 6 | (*p++ & 0x3F);
        lo = 0x80;
        hi = 0xBF;
    }
    *pp = (const char*)p;
    return cp;
}

/**
 * Encode c as WTF-8 into o and return the length, 1 to 4; above U+10FFFF writes U+FFFD.
 * @param o (char[4])
 * @param c (u32)
 * @return (int)
 */
int utf8_put(char o[4], u32 c) {
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xC0 | c >> 6);
        o[1] = (char)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12);
        o[1] = (char)(0x80 | (c >> 6 & 63));
        o[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    if (c > 0x10FFFF)
        return utf8_put(o, CP_BAD);
    o[0] = (char)(0xF0 | c >> 18);
    o[1] = (char)(0x80 | (c >> 12 & 63));
    o[2] = (char)(0x80 | (c >> 6 & 63));
    o[3] = (char)(0x80 | (c & 63));
    return 4;
}

/**
 * Return how many bytes from p on are ASCII before the first that is not, at most n.
 * @param p (const void*)
 * @param n (size_t)
 * @return (size_t)
 */
size_t ascii_len(const void* p, size_t n) {
    const u8* b = p;
    size_t i    = 0;
    for (; i + 16 <= n; i += 16) {
        const unsigned first = simd_first((U8x16)((I8x16)simd_load(b + i) < 0));
        if (first < 16)
            return i + first;
    }
    while (i < n && b[i] < 128)
        i++;
    return i;
}

/**
 * Return how many units from p on are ASCII before the first that is not, at most n.
 * @param p (const u16*)
 * @param n (size_t)
 * @return (size_t)
 */
static size_t ascii_len16(const u16* p, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const U16x8 a = (U16x8)simd_load(p + i), b = (U16x8)simd_load(p + i + 8);
        const unsigned first = simd_first(simd_narrow((U16x8)(a > 127), (U16x8)(b > 127)));
        if (first < 16)
            return i + first;
    }
    while (i < n && p[i] < 128)
        i++;
    return i;
}

/**
 * Count the UTF-16 code units s would need.
 * @param s (Str)
 * @return (size_t)
 */
size_t utf8_to_utf16_len(Str s) {
    size_t n = 0;
    for (const char *p = s.p, *e = s.p + s.n; p < e;) {
        const size_t plain = ascii_len(p, (size_t)(e - p));
        n += plain;
        p += plain;
        while (p < e && (u8)*p >= 128)
            n += utf8_next(&p, e) >= 0x10000 ? 2 : 1;
    }
    return n;
}

/**
 * Convert to UTF-16 in out, which must be large enough, and return the units written.
 * @param s (Str)
 * @param out (u16*)
 * @return (size_t)
 */
size_t utf8_to_utf16(Str s, u16* out) {
    size_t n = 0;
    for (const char *p = s.p, *e = s.p + s.n; p < e;) {
        if ((u8)*p < 128) {
            const size_t plain = ascii_len(p, (size_t)(e - p));
            for (size_t i = 0; i < plain; i++)
                out[n + i] = (u8)p[i];
            n += plain;
            p += plain;
            continue;
        }
        u32 c = utf8_next(&p, e);
        if (c >= 0x10000) {
            c -= 0x10000;
            out[n++] = (u16)(0xD800 | c >> 10);
            out[n++] = (u16)(0xDC00 | (c & 0x3FF));
        } else
            out[n++] = (u16)c;
    }
    return n;
}

/**
 * Append UTF-16 as WTF-8, joining surrogate pairs and keeping lone surrogates.
 * @param p (const u16*)
 * @param n (size_t)
 * @param out (Buf*)
 * @return (void)
 */
void utf16_to_utf8(const u16* p, size_t n, Buf* out) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] < 128) {
            const size_t k = i + ascii_len16(p + i, n - i);
            buf_reserve(out, k - i);
            char* d = out->p + out->n;
            for (size_t j = i; j < k; j++)
                d[j - i] = (char)p[j];
            out->n += k - i;
            i = k - 1;
            continue;
        }
        u32 c = p[i];
        if ((c & 0xFC00) == 0xD800 && i + 1 < n && (p[i + 1] & 0xFC00) == 0xDC00)
            c = 0x10000 + ((c & 0x3FF) << 10) + (p[++i] & 0x3FF);
        buf_put_cp(out, c);
    }
}

/**
 * Append Latin-1 bytes as UTF-8.
 * @param p (const u8*)
 * @param n (size_t)
 * @param out (Buf*)
 * @return (void)
 */
void latin1_to_utf8(const u8* p, size_t n, Buf* out) {
    for (size_t i = 0; i < n;) {
        const size_t k = i + ascii_len(p + i, n - i);
        buf_put(out, p + i, k - i);
        for (i = k; i < n && p[i] >= 128; i++)
            buf_put_cp(out, p[i]);
    }
}

/**
 * Return a monotonic time in milliseconds; it stands still while the machine sleeps.
 * @return (f64)
 */
f64 now_ms(void) { return os_clock(); }

static f64 g_wall_shift, g_boot_shift;

/**
 * Have the clocks go wrong, or time pass, for a test.
 * @param wall (f64) ms that the time of day is ahead
 * @param boot (f64) ms that the time since the start of the machine is ahead
 * @return (void)
 */
void time_shift(f64 wall, f64 boot) {
    g_wall_shift = wall;
    g_boot_shift = boot;
}

/**
 * Return the time of day in milliseconds since the Unix epoch.
 * @return (f64)
 */
f64 wall_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (f64)t.tv_sec * 1e3 + (f64)(t.tv_nsec / 1000) / 1e3 + g_wall_shift;
}

/**
 * Return a monotonic time in milliseconds that goes on while the machine sleeps.
 * @return (f64)
 */
f64 boot_ms(void) { return os_clock_awake() + g_boot_shift; }

/**
 * Append a whole file to out; false when it cannot be opened or a read fails.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
bool file_read(const char* path, Buf* out) {
    int fd = os_open(path, OS_READ);
    if (fd < 0)
        return false;
    ptrdiff_t n;
    do {
        buf_reserve(out, 65536);
        n = os_read(fd, out->p + out->n, out->cap - out->n);
        out->n += (size_t)MAX(n, 0);
    } while (n > 0);
    os_close(fd);
    return n == 0;
}

/**
 * Read a file that the caller will replace.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool) false with errno set to ENOENT when there is none, or to another value
 */
bool file_read_own(const char* path, Buf* out) {
    const size_t before = out->n;
    errno               = 0;
    if (file_read(path, out))
        return true;
    const int why = errno ? errno : EIO;
    out->n        = before;
    for (int i = 1; why != ENOENT && i < 100; i++) {
        Buf to = {0};
        buf_printf(&to, "%s.unreadable-%d", path, i);
        buf_putc(&to, 0);
        const bool taken = os_exists(to.p), kept = !taken && os_rename(path, to.p);
        if (!taken)
            LOGW("base", "cannot read %s: %s; %s", path, strerror(why),
                 kept ? "it is kept beside the new one" : "it stays");
        buf_free(&to);
        if (!taken)
            break;
    }
    errno = why;
    return false;
}

/**
 * Replace a file with d; false when it cannot be opened, written or closed.
 * @param path (const char*)
 * @param d (Str)
 * @return (bool)
 */
bool file_write(const char* path, Str d) {
    int fd = os_open(path, OS_WRITE | OS_CREATE | OS_EMPTY | OS_PUBLIC);
    if (fd < 0)
        return false;
    bool ok = os_write(fd, d.p, d.n);
    return os_close(fd) && ok;
}

/**
 * Close a file that was written under another name and give it its own; without success it is
 * deleted, and errno tells why.
 * @param fd (int) -1: it could not be opened
 * @param tmp (const char*)
 * @param path (const char*)
 * @param ok (bool) everything was written; if not, errno is set
 * @return (bool)
 */
static bool put_in_place(int fd, const char* tmp, const char* path, bool ok) {
    int why = errno;
    if (fd >= 0 && !os_close(fd) && ok) {
        ok  = false;
        why = errno;
    }
    if (ok && !os_rename(tmp, path)) {
        ok  = false;
        why = errno;
    }
    if (!ok && fd >= 0)
        os_remove(tmp);
    errno = why;
    return ok;
}

/**
 * Put d in the place of a file at one stroke, readable for this user alone.
 * @param path (const char*)
 * @param d (Str)
 * @param sync (bool) wait for the disk, for what must survive a power cut
 * @return (bool)
 */
bool file_replace(const char* path, Str d, bool sync) {
    Buf tmp = {0};
    int fd  = -1;
    for (int i = 0; fd < 0 && i < 3; i++) {
        tmp.n = 0;
        buf_printf(&tmp, i ? "%s.tmp-%d" : "%s.tmp", path, i);
        buf_putc(&tmp, 0);
        os_remove(tmp.p);
        fd = os_open(tmp.p, OS_WRITE | OS_CREATE | OS_NEW | OS_NOFOLLOW);
    }
    const bool ok =
        put_in_place(fd, tmp.p, path, fd >= 0 && os_write(fd, d.p, d.n) && (!sync || os_sync(fd)));
    buf_free(&tmp);
    return ok;
}

/**
 * Write a file where the user wants one, whole or not at all: nothing else there is touched.
 * @param path (const char*)
 * @param d (Str)
 * @return (bool) false with the reason in errno
 */
bool file_save(const char* path, Str d) {
    Buf tmp = {0};
    buf_printf(&tmp, "%s.part-%d", path, os_pid());
    buf_putc(&tmp, 0);
    const int fd  = os_open(tmp.p, OS_WRITE | OS_CREATE | OS_NEW | OS_NOFOLLOW | OS_PUBLIC);
    const bool ok = put_in_place(fd, tmp.p, path, fd >= 0 && os_write(fd, d.p, d.n));
    buf_free(&tmp);
    return ok;
}

/**
 * Delete a file or a folder with all that is in it.
 * @param path (const char*)
 * @return (bool)
 */
bool file_remove_all(const char* path) {
    if (os_remove(path) || os_remove_dir(path))
        return true;
    VEC(char*) names = {0};
    OsDir* d         = os_dir_open(path);
    for (const char* name; (name = os_dir_next(d));) {
        Buf b = {0};
        buf_printf(&b, "%s/%s", path, name);
        buf_putc(&b, 0);
        vec_push(&names, b.p);
    }
    os_dir_close(d);
    for (size_t i = 0; i < names.n; i++) {
        file_remove_all(names.p[i]);
        free(names.p[i]);
    }
    vec_free(&names);
    return os_remove_dir(path);
}

/**
 * Sort n items through a second array of the same size.
 * @param p (char*)
 * @param n (size_t)
 * @param size (size_t)
 * @param cmp (int (*)(const void*, const void*))
 * @param tmp (char*)
 * @return (void)
 */
static void merge_sort(char* p, size_t n, size_t size, int (*cmp)(const void*, const void*),
                       char* tmp) {
    size_t half = n / 2;
    if (!half)
        return;
    merge_sort(p, half, size, cmp, tmp);
    merge_sort(p + half * size, n - half, size, cmp, tmp);
    char *a = p, *mid = p + half * size, *b = mid, *end = p + n * size, *o = tmp;
    if (cmp(mid - size, mid) <= 0)
        return;
    while (a < mid && b < end) {
        char** from = cmp(a, b) <= 0 ? &a : &b;
        memcpy(o, *from, size);
        *from += size;
        o += size;
    }
    memcpy(o, a, (size_t)(mid - a));
    memcpy(p, tmp, (size_t)(o - tmp) + (size_t)(mid - a));
}

/**
 * Sort an array and leave equal items in their order.
 * @param p (void*)
 * @param n (size_t)
 * @param size (size_t) of an item
 * @param cmp (int (*)(const void*, const void*))
 * @return (void)
 */
void sort_stable(void* p, size_t n, size_t size, int (*cmp)(const void*, const void*)) {
    if (n < 2)
        return;
    char* tmp = xreallocarray(NULL, n, size);
    merge_sort(p, n, size, cmp, tmp);
    free(tmp);
}

/**
 * Start a thread that nobody waits for; false when the system refuses.
 * @param run (void* (*)(void*))
 * @param arg (void*)
 * @param stack (size_t) bytes, or 0 for the usual size
 * @return (bool)
 */
bool os_thread(void* (*run)(void*), void* arg, size_t stack) {
    pthread_attr_t at;
    pthread_t t;
    if (pthread_attr_init(&at))
        return false;
    if (stack)
        pthread_attr_setstacksize(&at, stack);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    bool ok = !pthread_create(&t, &at, run, arg);
    pthread_attr_destroy(&at);
    return ok;
}

/**
 * Convert to a 16-bit float, rounding to nearest; too large values become infinite.
 * @param f (f32)
 * @return (u16)
 */
u16 half_of(f32 f) {
    u32 x;
    memcpy(&x, &f, 4);
    u32 s = x >> 16 & 0x8000, m = x & 0x7FFFFF;
    i32 e = (i32)(x >> 23 & 255) - 112;
    if (e >= 31)
        return (u16)(s | 0x7C00 | (isnan(f) ? 0x200 : 0));
    if (e <= 0) {
        if (e < -10)
            return (u16)s;
        m |= 0x800000;
        u32 sh = (u32)(14 - e);
        return (u16)(s | ((m + (1u << (sh - 1))) >> sh));
    }
    return (u16)(s | (((u32)e << 23 | m) + 0x1000) >> 13);
}

/**
 * Return a float as one of 11 or 10 bits without a sign.
 * @param v (f32)
 * @param mantissa (int)
 * @return (u32)
 */
u32 small_float_of(f32 v, int mantissa) {
    return v > 0 ? (u32)half_of(MIN(v, 65024)) >> (10 - mantissa) : 0;
}
