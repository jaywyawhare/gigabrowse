#ifndef BASE_H
#define BASE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;
typedef float f32;
typedef double f64;

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define UNUSED(x) ((void)(x))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))

void* xmalloc(size_t n);
void* xcalloc(size_t count, size_t size);
void* xrealloc(void* p, size_t n);
void* xreallocarray(void* p, size_t count, size_t size);
void mem_trim(void);
void mem_watch(void (*f)(void* ud), void* ud);
_Noreturn void panic(const char* fmt, ...) PRINTF_LIKE(1, 2);

typedef struct Str {
    const char* p;
    size_t n;
} Str;

#define S(lit) ((Str){"" lit, sizeof(lit) - 1})
#define STR_FMT "%.*s"
#define STR_ARG(s) (int)(s).n, (s).p

/**
 * Borrow n bytes at p as a Str.
 * @param p (const char*)
 * @param n (size_t)
 * @return (Str)
 */
static inline Str str_n(const char* p, size_t n) { return (Str){p, n}; }

/**
 * Borrow a NUL-terminated string as a Str; NULL gives the empty string.
 * @param z (const char*)
 * @return (Str)
 */
static inline Str str_c(const char* z) { return (Str){z, z ? strlen(z) : 0}; }

/**
 * Tell whether two strings hold the same bytes.
 * @param a (Str)
 * @param b (Str)
 * @return (bool)
 */
static inline bool str_eq(Str a, Str b) {
    return a.n == b.n && (a.n == 0 || memcmp(a.p, b.p, a.n) == 0);
}

bool str_ieq(Str a, Str b);
bool str_istarts(Str s, Str prefix);
bool str_fits(Str s, Str like, bool any_case);
bool str_has_word(Str s, Str word);
int str_cmp(Str a, Str b);
bool str_starts(Str s, Str prefix);
bool str_ends(Str s, Str suffix);
ptrdiff_t str_find(Str s, Str needle);
ptrdiff_t str_find_ch(Str s, char c);
Str str_sub(Str s, size_t from, size_t to);
size_t utf16_to_bytes(Str s, u32 units);
Str str_cut(Str s, size_t max);
Str str_trim(Str s);
char* str_dupz(Str s);
u64 str_hash(Str s);

/**
 * Tell whether c is ASCII whitespace as HTML defines it: tab, LF, FF, CR or space.
 * @param c (int)
 * @return (bool)
 */
static inline bool ch_ws(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r';
}

/**
 * Tell whether c is an ASCII digit.
 * @param c (int)
 * @return (bool)
 */
static inline bool ch_digit(int c) { return c >= '0' && c <= '9'; }

/**
 * Tell whether c is an ASCII letter.
 * @param c (int)
 * @return (bool)
 */
static inline bool ch_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/**
 * Return c with an ASCII capital lowercased; anything else is unchanged.
 * @param c (int)
 * @return (int)
 */
static inline int ch_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/**
 * Return the value of a hexadecimal digit, or -1 when c is not one.
 * @param c (int)
 * @return (int)
 */
static inline int ch_hex(int c) {
    return ch_digit(c)            ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}

typedef struct ArenaBlock ArenaBlock;

typedef struct Arena {
    ArenaBlock* head;
    size_t total;
} Arena;

void* arena_alloc(Arena* a, size_t n);
Str arena_str(Arena* a, Str s);
Str arena_printf(Arena* a, const char* fmt, ...) PRINTF_LIKE(2, 3);
void arena_free(Arena* a);
void arena_start(Arena* a, size_t n);
#define arena_new(a, T) ((T*)arena_alloc((a), sizeof(T)))
#define arena_array(a, T, n) ((T*)arena_alloc((a), sizeof(T) * (size_t)(n)))

typedef struct Buf {
    char* p;
    size_t n, cap;
} Buf;

void buf_reserve(Buf* b, size_t extra);
void buf_put(Buf* b, const void* p, size_t n);
void buf_putc(Buf* b, char c);
void buf_puts(Buf* b, Str s);
void buf_printf(Buf* b, const char* fmt, ...) PRINTF_LIKE(2, 3);
void buf_put_cp(Buf* b, u32 cp);
void hex_put(Buf* b, const u8* p, size_t n);
bool hex_read(Str s, u8* out, size_t n);
void buf_free(Buf* b);

/**
 * Borrow the contents of a buffer; valid until the buffer is next written or freed.
 * @param b (const Buf*)
 * @return (Str)
 */
static inline Str buf_str(const Buf* b) { return (Str){b->p, b->n}; }

#define VEC(T)                                                                                     \
    struct {                                                                                       \
        T* p;                                                                                      \
        size_t n, cap;                                                                             \
    }
#define vec_reserve(v, need)                                                                       \
    do {                                                                                           \
        size_t need_ = (need);                                                                     \
        if (need_ > (v)->cap) {                                                                    \
            size_t c_ = (v)->cap ? (v)->cap * 2 : 8;                                               \
            while (c_ < need_)                                                                     \
                c_ *= 2;                                                                           \
            (v)->p   = xreallocarray((v)->p, c_, sizeof(*(v)->p));                                 \
            (v)->cap = c_;                                                                         \
        }                                                                                          \
    } while (0)
#define vec_push(v, ...)                                                                           \
    do {                                                                                           \
        vec_reserve((v), (v)->n + 1);                                                              \
        (v)->p[(v)->n++] = (__VA_ARGS__);                                                          \
    } while (0)
#define vec_pop(v) ((v)->p[--(v)->n])
#define vec_last(v) ((v)->p[(v)->n - 1])
#define vec_insert(v, i, ...)                                                                      \
    do {                                                                                           \
        size_t i_ = (i);                                                                           \
        vec_reserve((v), (v)->n + 1);                                                              \
        memmove((v)->p + i_ + 1, (v)->p + i_, ((v)->n - i_) * sizeof(*(v)->p));                    \
        (v)->p[i_] = (__VA_ARGS__);                                                                \
        (v)->n++;                                                                                  \
    } while (0)
#define vec_remove(v, i)                                                                           \
    do {                                                                                           \
        size_t i_ = (i);                                                                           \
        memmove((v)->p + i_, (v)->p + i_ + 1, ((v)->n - i_ - 1) * sizeof(*(v)->p));                \
        (v)->n--;                                                                                  \
    } while (0)
#define vec_free(v)                                                                                \
    do {                                                                                           \
        free((v)->p);                                                                              \
        (v)->p = NULL;                                                                             \
        (v)->n = (v)->cap = 0;                                                                     \
    } while (0)

typedef struct MapEnt {
    Str key;
    u64 hash;
    void* val;
    bool used;
} MapEnt;

typedef struct Map {
    MapEnt* ents;
    size_t n, cap;
} Map;

void* map_get(const Map* m, Str key);
bool map_has(const Map* m, Str key);
void map_set(Map* m, Str key, void* val);
bool map_del(Map* m, Str key);
void map_free(Map* m);

void sort_stable(void* p, size_t n, size_t size, int (*cmp)(const void*, const void*));

typedef u32 Atom;
Atom atom(Str s);
Atom atom_lower(Str s);
Atom atom_find(Str s);
Str atom_str(Atom a);
#define ATOM(lit) atom(S(lit))

#define CP_BAD 0xFFFDu

/**
 * Read a big-endian 32-bit number from four bytes.
 * @param p (const u8*)
 * @return (u32)
 */
static inline u32 load_be32(const u8* p) {
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

u32 utf8_next(const char** p, const char* end);
int utf8_put(char out[4], u32 cp);
size_t ascii_len(const void* p, size_t n);
size_t utf8_to_utf16_len(Str s);
size_t utf8_to_utf16(Str s, u16* out);
u16 half_of(f32 f);
u32 small_float_of(f32 v, int mantissa);
void utf16_to_utf8(const u16* p, size_t n, Buf* out);
void latin1_to_utf8(const u8* p, size_t n, Buf* out);

f64 now_ms(void);
f64 wall_ms(void);
f64 boot_ms(void);
void time_shift(f64 wall, f64 boot);
bool file_read(const char* path, Buf* out);
bool file_write(const char* path, Str data);
bool file_read_own(const char* path, Buf* out);
bool file_replace(const char* path, Str data, bool sync);
bool file_save(const char* path, Str data);
bool file_remove_all(const char* path);

typedef enum { LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR } LogLevel;

extern LogLevel log_level;
void log_at(LogLevel l, const char* mod, const char* fmt, ...) PRINTF_LIKE(3, 4);
#define LOGD(m, ...)                                                                               \
    do {                                                                                           \
        if (log_level <= LOG_DEBUG)                                                                \
            log_at(LOG_DEBUG, m, __VA_ARGS__);                                                     \
    } while (0)
#define LOGI(m, ...)                                                                               \
    do {                                                                                           \
        if (log_level <= LOG_INFO)                                                                 \
            log_at(LOG_INFO, m, __VA_ARGS__);                                                      \
    } while (0)
#define LOGW(m, ...)                                                                               \
    do {                                                                                           \
        if (log_level <= LOG_WARN)                                                                 \
            log_at(LOG_WARN, m, __VA_ARGS__);                                                      \
    } while (0)
#define LOGE(m, ...) log_at(LOG_ERROR, m, __VA_ARGS__)
#endif
