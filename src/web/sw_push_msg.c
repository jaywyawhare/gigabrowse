#include "sw_push.h"
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <stdlib.h>

enum { SALT = 16, HEAD = SALT + 4 + 1 + PUSH_POINT, TAG = 16, HASH = 32 };

/**
 * Make the keys of a new subscription.
 * @param k (SwKeys*)
 * @return (bool)
 */
bool sw_keys_new(SwKeys* k) {
    EVP_PKEY* p = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    BIGNUM* d   = NULL;
    size_t n    = 0;
    bool ok     = p && RAND_bytes(k->auth, PUSH_AUTH) == 1 &&
                  EVP_PKEY_get_bn_param(p, OSSL_PKEY_PARAM_PRIV_KEY, &d) &&
                  BN_bn2binpad(d, k->secret, PUSH_SECRET) == PUSH_SECRET &&
                  EVP_PKEY_get_octet_string_param(p, OSSL_PKEY_PARAM_ENCODED_PUBLIC_KEY, k->point,
                                                  PUSH_POINT, &n) &&
                  n == PUSH_POINT;
    BN_clear_free(d);
    EVP_PKEY_free(p);
    return ok;
}

/**
 * Tell whether bytes are a public key on P-256, uncompressed.
 * @param key (Str)
 * @return (bool)
 */
bool sw_push_app_ok(Str key) {
    EVP_PKEY* p = key.n == PUSH_POINT ? web_p256(key, (Str){0}) : NULL;
    bool ok     = p != NULL;
    EVP_PKEY_free(p);
    return ok;
}

/**
 * Agree on a secret with the sender of a message.
 * @param k (const SwKeys*)
 * @param point (Str) the sender's key
 * @param out (u8*) HASH bytes
 * @return (bool)
 */
static bool agree(const SwKeys* k, Str point, u8* out) {
    EVP_PKEY* mine  = web_p256(str_n((const char*)k->point, PUSH_POINT),
                               str_n((const char*)k->secret, PUSH_SECRET));
    EVP_PKEY* its   = web_p256(point, (Str){0});
    EVP_PKEY_CTX* c = mine && its ? EVP_PKEY_CTX_new(mine, NULL) : NULL;
    size_t n        = HASH;
    bool ok         = c && EVP_PKEY_derive_init(c) == 1 && EVP_PKEY_derive_set_peer(c, its) == 1 &&
                      EVP_PKEY_derive(c, out, &n) == 1 && n == HASH;
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(mine);
    EVP_PKEY_free(its);
    return ok;
}

/**
 * HKDF with SHA-256 for up to HASH bytes.
 * @param salt (Str)
 * @param secret (const u8*) HASH bytes
 * @param info (Str)
 * @param out (u8*)
 * @param n (size_t)
 * @return (void)
 */
static void derive(Str salt, const u8* secret, Str info, u8* out, size_t n) {
    u8 prk[HASH], all[HASH];
    Buf b = {0};
    HMAC(EVP_sha256(), salt.p, (int)salt.n, secret, HASH, prk, NULL);
    buf_puts(&b, info);
    buf_putc(&b, 1);
    HMAC(EVP_sha256(), prk, HASH, (const u8*)b.p, b.n, all, NULL);
    memcpy(out, all, MIN(n, (size_t)HASH));
    buf_free(&b);
}

/**
 * Open the one record that a message consists of.
 * @param key (const u8*)
 * @param nonce (const u8*)
 * @param in (Str) with its tag
 * @param out (u8*) room for in.n bytes
 * @return (bool)
 */
static bool unseal(const u8* key, const u8* nonce, Str in, u8* out) {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int n = 0, end = 0, len = (int)in.n - TAG;
    bool ok = c && EVP_DecryptInit_ex(c, EVP_aes_128_gcm(), NULL, key, nonce) == 1 &&
              EVP_DecryptUpdate(c, out, &n, (const u8*)in.p, len) == 1 &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, TAG, (void*)(in.p + len)) == 1 &&
              EVP_DecryptFinal_ex(c, out + n, &end) == 1;
    EVP_CIPHER_CTX_free(c);
    return ok;
}

/**
 * Open a message.
 * @param k (const SwKeys*)
 * @param body (Str) with the content coding aes128gcm
 * @param out (Buf*) gets the text
 * @return (bool) false: it is damaged, or not for this subscription
 */
bool sw_push_open(const SwKeys* k, Str body, Buf* out) {
    const u8* b = (const u8*)body.p;
    if (body.n < HEAD + 1 + TAG || body.n > 1 << 16 || b[SALT + 4] != PUSH_POINT)
        return false;
    u32 size  = (u32)b[SALT] << 24 | (u32)b[SALT + 1] << 16 | (u32)b[SALT + 2] << 8 | b[SALT + 3];
    Str rest  = str_sub(body, HEAD, body.n);
    Str point = str_sub(body, SALT + 5, HEAD);
    u8 shared[HASH], secret[HASH], key[16], nonce[12];
    if (size < TAG + 2 || rest.n > size || !agree(k, point, shared))
        return false;
    Buf info = {0};
    buf_put(&info, "WebPush: info", 14);
    buf_put(&info, k->point, PUSH_POINT);
    buf_puts(&info, point);
    derive(str_n((const char*)k->auth, PUSH_AUTH), shared, buf_str(&info), secret, HASH);
    buf_free(&info);
    Str salt = str_sub(body, 0, SALT);
    derive(salt, secret, str_n("Content-Encoding: aes128gcm", 28), key, sizeof key);
    derive(salt, secret, str_n("Content-Encoding: nonce", 24), nonce, sizeof nonce);
    size_t n = rest.n - TAG;
    u8* text = xmalloc(rest.n);
    bool ok  = unseal(key, nonce, rest, text);
    while (ok && n && !text[n - 1])
        n--;
    ok = ok && n && text[n - 1] == 2;
    if (ok)
        buf_put(out, text, n - 1);
    free(text);
    return ok;
}

/**
 * Return where the next byte is that is no blank.
 * @param s (Str)
 * @param i (size_t)
 * @return (size_t) s.n when there is none
 */
static size_t after_space(Str s, size_t i) {
    while (i < s.n && ch_ws(s.p[i]))
        i++;
    return i;
}

/**
 * Return where the string that begins at i ends.
 * @param s (Str)
 * @param i (size_t) of its first quote
 * @return (size_t) after the last quote, or 0 when it does not end
 */
static size_t string_end(Str s, size_t i) {
    for (i++; i < s.n; i++) {
        if (s.p[i] == '"')
            return i + 1;
        i += s.p[i] == '\\';
    }
    return 0;
}

/**
 * Return where the value that begins at i ends: at the comma or bracket after it.
 * @param s (Str)
 * @param i (size_t)
 * @return (size_t) 0 when it does not end
 */
static size_t value_end(Str s, size_t i) {
    for (size_t deep = 0; i < s.n;) {
        char c = s.p[i];
        if (!deep && (c == ',' || c == '}'))
            return i;
        deep += c == '{' || c == '[';
        deep -= (c == '}' || c == ']') && deep;
        i = c == '"' ? string_end(s, i) : i + 1;
        if (!i)
            return 0;
    }
    return 0;
}

/**
 * Keep a member of the object if it is one that counts.
 * @param o (SwPushLine*)
 * @param name (Str)
 * @param v (Str) as it is written
 * @return (void)
 */
static void member(SwPushLine* o, Str name, Str v) {
    static const struct {
        const char* name;
        size_t at;
    } texts[] = {{"event", offsetof(SwPushLine, event)},
                 {"id", offsetof(SwPushLine, id)},
                 {"topic", offsetof(SwPushLine, topic)},
                 {"message", offsetof(SwPushLine, message)},
                 {"encoding", offsetof(SwPushLine, encoding)}};

    if (v.n && v.p[0] == '{' && str_eq(name, S("attachment")))
        o->attachment = v;
    if (v.n >= 2 && v.p[0] == '"') {
        for (size_t i = 0; i < ARRAY_LEN(texts); i++)
            if (str_eq(name, str_c(texts[i].name)))
                *(Str*)((char*)o + texts[i].at) = str_sub(v, 1, v.n - 1);
        return;
    }
    char num[24];
    if (!str_eq(name, S("time")) || !v.n || v.n >= sizeof num || !ch_digit(v.p[0]))
        return;
    snprintf(num, sizeof num, STR_FMT, STR_ARG(v));
    o->time = strtod(num, NULL);
}

/**
 * Read a line: one JSON object.
 * @param s (Str)
 * @param out (SwPushLine*)
 * @return (bool) false when it is none
 */
bool sw_push_line(Str s, SwPushLine* out) {
    *out = (SwPushLine){0};
    s    = str_trim(s);
    if (s.n < 2 || s.p[0] != '{')
        return false;
    for (size_t i = after_space(s, 1); i < s.n;) {
        size_t end   = s.p[i] == '"' ? string_end(s, i) : 0;
        size_t colon = end ? after_space(s, end) : s.n;
        if (colon >= s.n || s.p[colon] != ':')
            return false;
        size_t to = value_end(s, colon + 1);
        if (!to)
            return false;
        member(out, str_sub(s, i + 1, end - 1), str_trim(str_sub(s, colon + 1, to)));
        if (s.p[to] == '}')
            return to + 1 == s.n;
        i = after_space(s, to + 1);
    }
    return false;
}
