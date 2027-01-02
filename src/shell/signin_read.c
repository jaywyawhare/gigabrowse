#include "signins.h"
#include <math.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/sha.h>

#define COOKIES_MAX 20000
#define VALUE_MAX 8192
#define MS_1601 11644473600000.0
#define MS_2001 978307200000.0
#define SEAL "v10"
#define SEAL_KEPT "v11"

enum { SAME_UNSAID, SAME_NONE, SAME_LAX, SAME_STRICT };

/**
 * Free cookies after overwriting their texts.
 * @param s (Signins*)
 * @return (void)
 */
void signins_free(Signins* s) {
    for (size_t i = 0; i < s->v.n; i++) {
        OPENSSL_cleanse(s->v.p[i].block, s->v.p[i].size);
        free(s->v.p[i].block);
    }
    for (size_t i = 0; i < s->bound.n; i++)
        free(s->bound.p[i]);
    vec_free(&s->v);
    vec_free(&s->bound);
}

/**
 * Copy a text behind others in a block.
 * @param at (char**) moves on
 * @param s (Str)
 * @return (Str) the copy
 */
static Str lay(char** at, Str s) {
    Str r = str_n(*at, s.n);
    if (s.n)
        memcpy(*at, s.p, s.n);
    *at += s.n;
    return r;
}

/**
 * Add a cookie, with copies of its texts.
 * @param s (Signins*)
 * @param b (CookieBring) with texts that are borrowed
 * @param sealed (bool)
 * @param fate (SigninFate) SIGNIN_TAKEN when nothing speaks against it so far
 * @return (void)
 */
static void add(Signins* s, CookieBring b, bool sealed, SigninFate fate) {
    CookieInfo* c      = &b.c;
    Str* const texts[] = {&c->name, &c->value, &c->domain, &c->path, &c->partition};
    if (s->v.n >= COOKIES_MAX)
        return;
    c->host_only = !str_starts(c->domain, S("."));
    if (!c->host_only)
        c->domain = str_sub(c->domain, 1, c->domain.n);
    if (!(c->expires >= 0))
        c->expires = 0;
    Signin x = {.sealed = sealed, .fate = (u8)fate};
    for (size_t i = 0; i < ARRAY_LEN(texts); i++) {
        if (texts[i]->n > VALUE_MAX) {
            *texts[i] = S("");
            x.fate    = SIGNIN_BAD;
        }
        x.size += texts[i]->n;
    }
    x.block  = xmalloc(x.size + 1);
    char* at = x.block;
    for (size_t i = 0; i < ARRAY_LEN(texts); i++)
        *texts[i] = lay(&at, *texts[i]);
    x.b = b;
    vec_push(&s->v, x);
}

/**
 * Return a time of Chromium, microseconds since 1601, as wall_ms.
 * @param us (i64)
 * @return (f64) 0 for none
 */
static f64 chromium_ms(i64 us) { return us > 0 ? MAX((f64)us / 1000 - MS_1601, 0) : 0; }

enum {
    CH_HOST,
    CH_TOP,
    CH_NAME,
    CH_VALUE,
    CH_SEALED,
    CH_PATH,
    CH_EXPIRES,
    CH_SECURE,
    CH_HTTP,
    CH_USED,
    CH_ENDS,
    CH_STAYS,
    CH_SAME,
    CH_MADE,
    CH_SET,
    CH__N
};

/**
 * Row of the table of cookies.
 * @param ud (void*) Signins*
 * @param v (const SqlValue*)
 * @return (void)
 */
static void on_chromium(void* ud, const SqlValue* v) {
    static const u8 same[] = {SAME_NONE, SAME_LAX, SAME_STRICT};
    const bool sealed      = v[CH_SEALED].s.n > 0;
    const i64 set          = v[CH_SET].i > 0 ? v[CH_SET].i : v[CH_MADE].i;
    const i64 is           = v[CH_SAME].i;
    CookieBring b          = {.c       = {.name       = v[CH_NAME].s,
                                          .value      = sealed ? v[CH_SEALED].s : v[CH_VALUE].s,
                                          .domain     = v[CH_HOST].s,
                                          .path       = v[CH_PATH].s,
                                          .partition  = v[CH_TOP].s,
                                          .expires    = chromium_ms(v[CH_EXPIRES].i),
                                          .persistent = v[CH_ENDS].i && v[CH_STAYS].i,
                                          .secure     = v[CH_SECURE].i != 0,
                                          .http_only  = v[CH_HTTP].i != 0,
                                          .same_site  = is >= 0 && is < 3 ? same[is] : SAME_UNSAID},
                              .created = chromium_ms(v[CH_MADE].i),
                              .set     = chromium_ms(set),
                              .used    = chromium_ms(v[CH_USED].i)};
    add(ud, b, sealed, SIGNIN_TAKEN);
}

/**
 * Row of the table "meta": note whether values come with a hash.
 * @param ud (void*) Signins*
 * @param v (const SqlValue*) key, value
 * @return (void)
 */
static void on_meta(void* ud, const SqlValue* v) {
    enum { HASHED_FROM = 24 };

    if (!str_eq(v[0].s, S("version")))
        return;
    i64 n = v[1].i;
    for (size_t i = 0; i < v[1].s.n && i < 6 && ch_digit((u8)v[1].s.p[i]); i++)
        n = n * 10 + (v[1].s.p[i] - '0');
    ((Signins*)ud)->hashed = n >= HASHED_FROM;
}

/**
 * Read the cookies of a browser made from Chromium.
 * @param s (Signins*)
 * @param db (Str)
 * @param wal (Str)
 * @return (bool)
 */
bool signins_chromium(Signins* s, Str db, Str wal) {
    static const char* const meta[]      = {"key", "value"};
    static const char* const want[CH__N] = {[CH_HOST]    = "host_key",
                                            [CH_TOP]     = "top_frame_site_key",
                                            [CH_NAME]    = "name",
                                            [CH_VALUE]   = "value",
                                            [CH_SEALED]  = "encrypted_value",
                                            [CH_PATH]    = "path",
                                            [CH_EXPIRES] = "expires_utc",
                                            [CH_SECURE]  = "is_secure",
                                            [CH_HTTP]    = "is_httponly",
                                            [CH_USED]    = "last_access_utc",
                                            [CH_ENDS]    = "has_expires",
                                            [CH_STAYS]   = "is_persistent",
                                            [CH_SAME]    = "samesite",
                                            [CH_MADE]    = "creation_utc",
                                            [CH_SET]     = "last_update_utc"};
    _Static_assert(CH__N <= SQL_COLUMNS, "columns");
    Sql* q = sql_open(db, wal);
    if (!q)
        return false;
    sql_scan(q, "meta", meta, ARRAY_LEN(meta), on_meta, s);
    const bool ok = sql_scan(q, "cookies", want, CH__N, on_chromium, s);
    sql_close(q);
    return ok;
}

/**
 * Row of the table of sessions with a key of their own.
 * @param ud (void*) Signins*
 * @param v (const SqlValue*) the site
 * @return (void)
 */
static void on_bound(void* ud, const SqlValue* v) {
    Signins* s = ud;
    if (v[0].s.n && v[0].s.n <= 300 && s->bound.n < COOKIES_MAX)
        vec_push(&s->bound, str_dupz(v[0].s));
}

/**
 * Read which sites have sessions that are bound to the device (DBSC).
 * @param s (Signins*)
 * @param db (Str)
 * @param wal (Str)
 * @return (bool)
 */
bool signins_bound(Signins* s, Str db, Str wal) {
    static const char* const want[] = {"key"};
    Sql* q                          = sql_open(db, wal);
    const bool ok = q && sql_scan(q, "dbsc_session_tbl", want, ARRAY_LEN(want), on_bound, s);
    sql_close(q);
    return ok;
}

/**
 * Make the key for the values out of the password of the browser.
 * @param password (Str)
 * @param rounds (int) 1003 on macOS, 1 on Linux
 * @param key (u8[SIGNIN_KEY]) a secret of the caller
 * @return (void)
 */
void signin_key(Str password, int rounds, u8 key[SIGNIN_KEY]) {
    static const u8 salt[] = "saltysalt";
    PKCS5_PBKDF2_HMAC_SHA1(password.p, (int)password.n, salt, sizeof salt - 1, rounds, SIGNIN_KEY,
                           key);
}

/**
 * Decrypt AES-128-CBC in its place.
 * @param key (const u8*)
 * @param p (u8*)
 * @param n (size_t) at most VALUE_MAX
 * @return (int) bytes of the text, -1 when the key does not fit
 */
static int decrypt(const u8* key, u8* p, size_t n) {
    static const u8 blanks[] = "                ";
    EVP_CIPHER_CTX* x        = EVP_CIPHER_CTX_new();
    int most = 0, last = 0;
    const bool ok = x && EVP_DecryptInit_ex(x, EVP_aes_128_cbc(), NULL, key, blanks) == 1 &&
                    EVP_DecryptUpdate(x, p, &most, p, (int)n) == 1 &&
                    EVP_DecryptFinal_ex(x, p + most, &last) == 1;
    EVP_CIPHER_CTX_free(x);
    return ok ? most + last : -1;
}

/**
 * Decrypt the value of a cookie.
 * @param s (Signin*)
 * @param keys (const SigninKeys*) for the values sealed as "v10" and as "v11"
 * @param hashed (bool) see Signins
 * @return (bool) false when no key fits: it stays closed
 */
bool signin_open(Signin* s, const SigninKeys* keys, bool hashed) {
    Str* value = &s->b.c.value;
    if (!s->sealed)
        return true;
    const u8* key = keys->has10 && str_starts(*value, S(SEAL))        ? keys->v10
                    : keys->has11 && str_starts(*value, S(SEAL_KEPT)) ? keys->v11
                                                                      : NULL;
    if (!key)
        return false;
    *value      = str_sub(*value, sizeof SEAL - 1, value->n);
    const int n = value->n ? decrypt(key, (u8*)value->p, value->n) : -1;
    s->sealed   = false;
    value->n    = (size_t)MAX(n, 0);
    if (!hashed || n < 0)
        return n >= 0;
    Buf domain = {0};
    u8 is[SHA256_DIGEST_LENGTH];
    buf_printf(&domain, "%s" STR_FMT, s->b.c.host_only ? "" : ".", STR_ARG(s->b.c.domain));
    SHA256((const u8*)domain.p, domain.n, is);
    buf_free(&domain);
    const bool ok = value->n >= sizeof is && !memcmp(value->p, is, sizeof is);
    *value        = str_sub(*value, ok ? sizeof is : value->n, value->n);
    return ok;
}

enum {
    GK_ATTRS,
    GK_NAME,
    GK_VALUE,
    GK_HOST,
    GK_PATH,
    GK_EXPIRY,
    GK_USED,
    GK_MADE,
    GK_SECURE,
    GK_HTTP,
    GK_SAME,
    GK_PARTED,
    GK_SET,
    GK__N
};

/**
 * Turn the site at the top, "(https,example.com)" with a port or a mark after it, into the form
 * that the cookie store has.
 * @param key (Str)
 * @param out (Buf*)
 * @return (void) out stays empty when it is something else
 */
static void gecko_site(Str key, Buf* out) {
    if (key.n < 5 || key.p[0] != '(' || key.p[key.n - 1] != ')')
        return;
    key             = str_sub(key, 1, key.n - 1);
    ptrdiff_t comma = str_find_ch(key, ',');
    if (comma < 0)
        return;
    Str host      = str_sub(key, (size_t)comma + 1, key.n);
    ptrdiff_t end = str_find_ch(host, ',');
    buf_puts(out, str_sub(key, 0, (size_t)comma));
    buf_puts(out, S("://"));
    buf_puts(out, end < 0 ? host : str_sub(host, 0, (size_t)end));
}

/**
 * Read what a cookie is kept apart by: "^userContextId=2&partitionKey=%28https%2Cexample.com%29".
 * @param attrs (Str)
 * @param parted (bool) its site asked for a partition, and did not only get one
 * @param site (Buf*) gets the partition
 * @return (SigninFate)
 */
static SigninFate gecko_apart(Str attrs, bool parted, Buf* site) {
    SigninFate fate = SIGNIN_TAKEN;
    if (str_starts(attrs, S("^")))
        attrs = str_sub(attrs, 1, attrs.n);
    while (attrs.n) {
        ptrdiff_t and = str_find_ch(attrs, '&');
        Str one       = and < 0 ? attrs : str_sub(attrs, 0, (size_t)and);
        attrs         = and < 0 ? S("") : str_sub(attrs, (size_t)and + 1, attrs.n);
        if (!str_starts(one, S("partitionKey=")))
            return SIGNIN_APART;
        Buf key = {0};
        url_percent_decode(str_sub(one, 13, one.n), &key);
        site->n = 0;
        gecko_site(buf_str(&key), site);
        buf_free(&key);
        fate = parted && site->n ? SIGNIN_TAKEN : SIGNIN_THIRD;
    }
    return fate;
}

/**
 * Row of moz_cookies.
 * @param ud (void*) Signins*
 * @param v (const SqlValue*)
 * @return (void)
 */
static void on_gecko(void* ud, const SqlValue* v) {
    enum { LAX = 1, STRICT = 2 };

    static const f64 as_seconds = 1e11;
    const f64 expiry            = v[GK_EXPIRY].r;
    const bool secure           = v[GK_SECURE].i != 0;
    const i64 is = v[GK_SAME].i, set = v[GK_SET].i > 0 ? v[GK_SET].i : v[GK_MADE].i;
    Buf site              = {0};
    const SigninFate fate = gecko_apart(v[GK_ATTRS].s, v[GK_PARTED].i != 0, &site);
    CookieBring b         = {.c       = {.name       = v[GK_NAME].s,
                                         .value      = v[GK_VALUE].s,
                                         .domain     = v[GK_HOST].s,
                                         .path       = v[GK_PATH].s,
                                         .partition  = buf_str(&site),
                                         .expires    = expiry < as_seconds ? expiry * 1000 : expiry,
                                         .persistent = true,
                                         .secure     = secure,
                                         .http_only  = v[GK_HTTP].i != 0,

                                         .same_site = is == STRICT        ? SAME_STRICT
                                                      : is == LAX         ? SAME_LAX
                                                      : is == 0 && secure ? SAME_NONE
                                                                          : SAME_UNSAID},
                             .created = MAX(v[GK_MADE].r / 1000, 0),
                             .set     = MAX((f64)set / 1000, 0),
                             .used    = MAX(v[GK_USED].r / 1000, 0)};
    add(ud, b, false, fate);
    buf_free(&site);
}

/**
 * Read the cookies of a browser made from Firefox.
 * @param s (Signins*)
 * @param db (Str)
 * @param wal (Str)
 * @return (bool)
 */
bool signins_gecko(Signins* s, Str db, Str wal) {
    static const char* const want[GK__N] = {[GK_ATTRS]  = "originAttributes",
                                            [GK_NAME]   = "name",
                                            [GK_VALUE]  = "value",
                                            [GK_HOST]   = "host",
                                            [GK_PATH]   = "path",
                                            [GK_EXPIRY] = "expiry",
                                            [GK_USED]   = "lastAccessed",
                                            [GK_MADE]   = "creationTime",
                                            [GK_SECURE] = "isSecure",
                                            [GK_HTTP]   = "isHttpOnly",
                                            [GK_SAME]   = "sameSite",
                                            [GK_PARTED] = "isPartitionedAttributeSet",
                                            [GK_SET]    = "updateTime"};
    _Static_assert(GK__N <= SQL_COLUMNS, "columns");
    Sql* q        = sql_open(db, wal);
    const bool ok = q && sql_scan(q, "moz_cookies", want, GK__N, on_gecko, s);
    sql_close(q);
    return ok;
}

/**
 * Read a number of four bytes.
 * @param s (Str)
 * @param at (size_t)
 * @param big (bool) the highest byte is the first
 * @param out (u32*)
 * @return (bool) false when it is not all there
 */
static bool word(Str s, size_t at, bool big, u32* out) {
    if (at > s.n || s.n - at < 4)
        return false;
    const u8* p = (const u8*)s.p + at;
    *out        = big ? (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]
                      : (u32)p[3] << 24 | (u32)p[2] << 16 | (u32)p[1] << 8 | p[0];
    return true;
}

/**
 * Read a time, seconds since 2001, as wall_ms.
 * @param s (Str) with 8 bytes at `at`
 * @param at (size_t)
 * @return (f64) 0 when there is none
 */
static f64 apple_ms(Str s, size_t at) {
    f64 t;
    memcpy(&t, s.p + at, sizeof t);
    return isfinite(t) && t != 0 ? MAX(t * 1000 + MS_2001, 1) : 0;
}

/**
 * Read a text of a cookie, which ends with a NUL.
 * @param s (Str) the cookie
 * @param at (size_t) where its offset is
 * @param out (Str*)
 * @return (bool)
 */
static bool apple_text(Str s, size_t at, Str* out) {
    u32 from;
    if (!word(s, at, false, &from) || from >= s.n)
        return false;
    const char* end = memchr(s.p + from, 0, s.n - from);
    if (end)
        *out = str_n(s.p + from, (size_t)(end - s.p) - from);
    return end != NULL;
}

/**
 * Read one cookie.
 * @param s (Signins*)
 * @param c (Str) from its first byte on
 * @return (bool)
 */
static bool apple_cookie(Signins* s, Str c) {
    enum {
        AT_FLAGS   = 8,
        AT_DOMAIN  = 16,
        AT_NAME    = 20,
        AT_PATH    = 24,
        AT_VALUE   = 28,
        AT_EXPIRES = 40,
        AT_MADE    = 48,
        AT_HEAD    = 56,
        IS_SECURE  = 1,
        IS_HTTP    = 4,
        IS_SAME    = 0x38
    };

    CookieBring b = {0};
    u32 size, flags;
    if (!word(c, 0, false, &size) || size < AT_HEAD || size > c.n)
        return false;
    c = str_sub(c, 0, size);
    if (!word(c, AT_FLAGS, false, &flags) || !apple_text(c, AT_DOMAIN, &b.c.domain) ||
        !apple_text(c, AT_NAME, &b.c.name) || !apple_text(c, AT_PATH, &b.c.path) ||
        !apple_text(c, AT_VALUE, &b.c.value))
        return false;
    b.c.expires    = apple_ms(c, AT_EXPIRES);
    b.c.persistent = b.c.expires > 0;
    b.c.secure     = flags & IS_SECURE;
    b.c.http_only  = flags & IS_HTTP;
    b.c.same_site  = (flags & IS_SAME) == 0x38   ? SAME_STRICT
                     : (flags & IS_SAME) == 0x28 ? SAME_LAX
                     : (flags & IS_SAME) == 0x20 ? SAME_NONE
                                                 : SAME_UNSAID;
    if (b.c.same_site == SAME_NONE && !b.c.secure)
        b.c.same_site = SAME_UNSAID;
    b.created = b.set = b.used = apple_ms(c, AT_MADE);
    add(s, b, false, SIGNIN_TAKEN);
    return true;
}

/**
 * Read a page of cookies.
 * @param s (Signins*)
 * @param page (Str)
 * @return (bool)
 */
static bool apple_page(Signins* s, Str page) {
    u32 n, at, size;
    size_t left = page.n;
    bool ok     = true;
    if (!str_starts(page, str_n("\0\0\1\0", 4)) || !word(page, 4, false, &n) || n > page.n / 4)
        return false;
    for (u32 i = 0; i < n; i++) {
        if (!word(page, 8 + 4 * (size_t)i, false, &at) || at >= page.n ||
            !word(page, at, false, &size) || size > left) {
            ok = false;
            continue;
        }
        left -= size;
        ok &= apple_cookie(s, str_sub(page, at, page.n));
    }
    return ok;
}

/**
 * Read the cookies of Safari.
 * @param s (Signins*)
 * @param file (Str)
 * @return (bool)
 */
bool signins_safari(Signins* s, Str file) {
    u32 n, size;
    if (!str_starts(file, S("cook")) || !word(file, 4, true, &n) || n > file.n / 4)
        return false;
    size_t at = 8 + 4 * (size_t)n;
    bool ok   = true;
    for (u32 i = 0; i < n; i++) {
        if (!word(file, 8 + 4 * (size_t)i, true, &size) || at > file.n || size > file.n - at)
            return false;
        ok &= apple_page(s, str_sub(file, at, at + size));
        at += size;
    }
    return ok;
}
