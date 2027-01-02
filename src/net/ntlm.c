#define OPENSSL_SUPPRESS_DEPRECATED
#include "login.h"
#include "unicode.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/md4.h>

#define NTLM_MARK "NTLMSSP"
#define UNIX_IN_NT_MS 11644473600000.0

enum { MARK_N = 8, KEY_N = 16, CHALLENGE_N = 8, TYPE2_HEAD = 48, TYPE3_HEAD = 64 };

enum { INFO_TIMESTAMP = 7 };

static const u32 NTLM_UNICODE = 1, NTLM_FLAGS = 0xA0088207;

/**
 * Append a number with its lowest byte first.
 * @param out (Buf*)
 * @param v (u64)
 * @param n (int) how many bytes
 * @return (void)
 */
static void put_le(Buf* out, u64 v, int n) {
    for (int i = 0; i < n; i++)
        buf_putc(out, (char)(v >> (8 * i)));
}

/**
 * Read a number that has its lowest byte first.
 * @param p (const u8*)
 * @param n (int) how many bytes
 * @return (u32)
 */
static u32 get_le(const u8* p, int n) {
    u32 v = 0;
    for (int i = 0; i < n; i++)
        v |= (u32)p[i] << (8 * i);
    return v;
}

/**
 * Append a text as UTF-16 with the lowest byte first.
 * @param s (Str)
 * @param upper (bool) in capitals
 * @param out (Buf*)
 * @return (void)
 */
static void put_wide(Str s, bool upper, Buf* out) {
    const char *p = s.p, *end = s.p + s.n;
    while (s.n && p < end) {
        u32 cp = utf8_next(&p, end);
        cp     = upper ? uc_simple_upper(cp) : cp;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            put_le(out, 0xD800 | cp >> 10, 2);
            put_le(out, 0xDC00 | (cp & 0x3FF), 2);
        } else
            put_le(out, cp, 2);
    }
}

/**
 * Take HMAC-MD5 of two texts, one after the other.
 * @param key (const u8*) KEY_N bytes
 * @param a (Str)
 * @param b (Str)
 * @param out (u8*) KEY_N bytes
 * @return (void)
 */
static void hmac_md5(const u8* key, Str a, Str b, u8* out) {
    Buf all = {0};
    buf_puts(&all, a);
    buf_puts(&all, b);
    HMAC(EVP_md5(), key, KEY_N, (const u8*)all.p, all.n, out, NULL);
    buf_free(&all);
}

/**
 * Make the key that a password, a name and a domain give (MS-NLMP, NTOWFv2).
 * @param user (Str)
 * @param domain (Str)
 * @param password (Str)
 * @param out (u8*) KEY_N bytes
 * @return (void)
 */
static void ntlm_key(Str user, Str domain, Str password, u8* out) {
    Buf wide = {0}, who = {0};
    u8 nt[KEY_N];
    buf_reserve(&wide, password.n * 2 + 2);
    put_wide(password, false, &wide);
    MD4((const u8*)wide.p, wide.n, nt);
    put_wide(user, true, &who);
    put_wide(domain, false, &who);
    hmac_md5(nt, buf_str(&who), S(""), out);
    OPENSSL_cleanse(nt, sizeof nt);
    OPENSSL_cleanse(wide.p, wide.n);
    buf_free(&wide);
    buf_free(&who);
}

/**
 * Append the first message, which says what we can do.
 * @param out (Buf*)
 * @return (void)
 */
void ntlm_type1(Buf* out) {
    buf_put(out, NTLM_MARK, MARK_N);
    put_le(out, 1, 4);
    put_le(out, NTLM_FLAGS, 4);
    put_le(out, 0, 8);
    put_le(out, 0, 8);
}

/**
 * Find the time that a server names among what it says of itself.
 * @param info (Str) the target information
 * @param out (u64*)
 * @return (bool)
 */
static bool server_time(Str info, u64* out) {
    const u8* p = (const u8*)info.p;
    for (size_t at = 0; at + 4 <= info.n;) {
        const u32 id = get_le(p + at, 2), len = get_le(p + at + 2, 2);
        at += 4;
        if (!id || len > info.n - at)
            break;
        if (id == INFO_TIMESTAMP && len == 8) {
            *out = get_le(p + at, 4) | (u64)get_le(p + at + 4, 4) << 32;
            return true;
        }
        at += len;
    }
    return false;
}

/**
 * Write the answers to the challenge of a server.
 * @param a (const NtlmUse*) who we are, and our challenge
 * @param domain (Str)
 * @param user (Str)
 * @param type2 (Str) the server's message, checked
 * @param info (Str) its target information
 * @param lm (Buf*)
 * @param nt (Buf*)
 * @return (void)
 */
static void answers(const NtlmUse* a, Str domain, Str user, Str type2, Str info, Buf* lm, Buf* nt) {
    const Str theirs = str_sub(type2, 24, 24 + CHALLENGE_N);
    const Str ours   = str_n((const char*)a->challenge, CHALLENGE_N);
    u64 time         = a->time;
    const bool timed = server_time(info, &time);
    u8 key[KEY_N], sum[KEY_N];
    Buf blob = {0};
    ntlm_key(user, domain, a->password, key);
    put_le(&blob, 0x0101, 8);
    put_le(&blob, time, 8);
    buf_puts(&blob, ours);
    put_le(&blob, 0, 4);
    buf_puts(&blob, info);
    put_le(&blob, 0, 4);
    hmac_md5(key, theirs, buf_str(&blob), sum);
    buf_put(nt, sum, KEY_N);
    buf_puts(nt, buf_str(&blob));
    if (timed) {
        for (int i = 0; i < KEY_N + CHALLENGE_N; i++)
            buf_putc(lm, 0);
    } else {
        hmac_md5(key, theirs, ours, sum);
        buf_put(lm, sum, KEY_N);
        buf_puts(lm, ours);
    }
    OPENSSL_cleanse(key, sizeof key);
    buf_free(&blob);
}

/**
 * Append the message that answers a server's challenge, with NTLM version 2 (MS-NLMP).
 * @param type2 (Str) the server's message, as bytes
 * @param a (const NtlmUse*) "domain\name" or a name, the password, our challenge and the time
 * @param out (Buf*)
 * @return (bool) false: the server's message makes no sense
 */
bool ntlm_type3(Str type2, const NtlmUse* a, Buf* out) {
    const u8* p = (const u8*)type2.p;
    if (type2.n < TYPE2_HEAD || memcmp(p, NTLM_MARK, MARK_N) || get_le(p + 8, 4) != 2 ||
        !(get_le(p + 20, 4) & NTLM_UNICODE))
        return false;
    const u32 len = get_le(p + 40, 2), at = get_le(p + 44, 4);
    if (at > type2.n || len > type2.n - at)
        return false;
    const ptrdiff_t slash = str_find_ch(a->user, '\\');
    const Str domain      = str_sub(a->user, 0, slash < 0 ? 0 : (size_t)slash);
    const Str user        = str_sub(a->user, (size_t)(slash + 1), a->user.n);
    Buf field[6]          = {{0}};
    answers(a, domain, user, type2, str_sub(type2, at, at + len), &field[0], &field[1]);
    put_wide(domain, false, &field[2]);
    put_wide(user, false, &field[3]);
    const size_t start = out->n;
    buf_put(out, NTLM_MARK, MARK_N);
    put_le(out, 3, 4);
    size_t offset = TYPE3_HEAD;
    for (size_t i = 0; i < ARRAY_LEN(field); i++) {
        put_le(out, field[i].n, 2);
        put_le(out, field[i].n, 2);
        put_le(out, offset, 4);
        offset += field[i].n;
    }
    put_le(out, NTLM_FLAGS & get_le(p + 20, 4), 4);
    for (size_t i = 0; i < ARRAY_LEN(field); i++) {
        buf_puts(out, buf_str(&field[i]));
        buf_free(&field[i]);
    }
    return out->n - start == offset;
}

/**
 * Return the time as Windows counts it, in tenths of microseconds since 1601.
 * @return (u64)
 */
u64 ntlm_now(void) { return (u64)((wall_ms() + UNIX_IN_NT_MS) * 10000.0); }
