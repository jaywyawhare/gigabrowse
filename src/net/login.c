#include "login.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

/**
 * Tell whether a byte may be part of a token of a header (RFC 7230, 3.2.6).
 * @param c (char)
 * @return (bool)
 */
static bool token_char(char c) {
    return ch_alpha(c) || (c >= '0' && c <= '9') || (c && strchr("!#$%&'*+-.^_`|~", c));
}

/**
 * Step over spaces, tabs and, if asked, commas.
 * @param v (Str)
 * @param at (size_t)
 * @param commas (bool)
 * @return (size_t) where something else begins
 */
static size_t skip_blank(Str v, size_t at, bool commas) {
    while (at < v.n && (v.p[at] == ' ' || v.p[at] == '\t' || (commas && v.p[at] == ',')))
        at++;
    return at;
}

/**
 * Find the end of a token.
 * @param v (Str)
 * @param at (size_t)
 * @return (size_t)
 */
static size_t token_end(Str v, size_t at) {
    while (at < v.n && token_char(v.p[at]))
        at++;
    return at;
}

/**
 * Find the end of a value, which may be in quotes.
 * @param v (Str)
 * @param at (size_t)
 * @return (size_t)
 */
static size_t value_end(Str v, size_t at) {
    if (at >= v.n || v.p[at] != '"') {
        while (at < v.n && v.p[at] != ',' && v.p[at] != ' ')
            at++;
        return at;
    }
    for (at++; at < v.n && v.p[at] != '"'; at++)
        if (v.p[at] == '\\' && at + 1 < v.n)
            at++;
    return MIN(at + 1, v.n);
}

/**
 * Find the end of a token68, which is all that a challenge holds if it is there.
 * @param v (Str)
 * @param at (size_t)
 * @return (size_t) at: there is none
 */
static size_t token68_end(Str v, size_t at) {
    size_t k = at;
    while (k < v.n && (ch_alpha(v.p[k]) || (v.p[k] >= '0' && v.p[k] <= '9') ||
                       (v.p[k] && strchr("-._~+/", v.p[k]))))
        k++;
    if (k == at)
        return at;
    while (k < v.n && v.p[k] == '=')
        k++;
    const size_t after = skip_blank(v, k, false);
    return after == v.n || v.p[after] == ',' ? k : at;
}

/**
 * Take the next challenge of a header such as WWW-Authenticate (RFC 7235).
 * @param v (Str*) gets what is behind it
 * @param out (Challenge*)
 * @return (bool) false: there is none left
 */
bool login_challenge(Str* v, Challenge* out) {
    size_t at        = skip_blank(*v, 0, true);
    const size_t end = token_end(*v, at);
    if (end == at)
        return false;
    *out                = (Challenge){.scheme = str_sub(*v, at, end)};
    at                  = skip_blank(*v, end, false);
    const size_t one    = token68_end(*v, at);
    const size_t params = at;
    size_t past         = at;
    if (one > at) {
        out->token = str_sub(*v, at, one);
        past       = one;
    }
    while (one == params) {
        const size_t name  = skip_blank(*v, at, true);
        const size_t named = token_end(*v, name);
        at                 = skip_blank(*v, named, false);
        if (named == name || at >= v->n || v->p[at] != '=')
            break;
        at = past = value_end(*v, skip_blank(*v, at + 1, false));
    }
    if (one == params)
        out->params = str_sub(*v, params, past);
    *v = str_sub(*v, past, v->n);
    return true;
}

/**
 * Find a parameter of a challenge and write it without its quotes.
 * @param params (Str)
 * @param name (const char*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool) false: it is not there or does not fit
 */
static bool param(Str params, const char* name, char* out, size_t cap) {
    size_t at = 0;
    while ((at = skip_blank(params, at, true)) < params.n) {
        const size_t named = token_end(params, at);
        const Str key      = str_sub(params, at, named);
        at                 = skip_blank(params, named, false);
        if (!key.n || at >= params.n || params.p[at] != '=')
            return false;
        at               = skip_blank(params, at + 1, false);
        const size_t end = value_end(params, at);
        if (str_ieq(key, str_c(name))) {
            const bool quoted = at < end && params.p[at] == '"';
            size_t n          = 0;
            for (size_t i = at + quoted; i < end && !(quoted && params.p[i] == '"'); i++) {
                if (quoted && params.p[i] == '\\' && i + 1 < end)
                    i++;
                if (n + 1 >= cap)
                    return false;
                out[n++] = params.p[i];
            }
            out[n] = 0;
            return true;
        }
        at = end;
    }
    return false;
}

/**
 * Take a Digest challenge, if it is one that can be answered (RFC 7616).
 * @param c (const Challenge*)
 * @param out (DigestAsk*)
 * @return (bool)
 */
bool digest_read(const Challenge* c, DigestAsk* out) {
    char alg[32] = "MD5", qop[128] = "", stale[8] = "";
    *out = (DigestAsk){0};
    if (!str_ieq(c->scheme, S("Digest")) ||
        !param(c->params, "realm", out->realm, sizeof out->realm) ||
        !param(c->params, "nonce", out->nonce, sizeof out->nonce) || !out->nonce[0])
        return false;
    param(c->params, "algorithm", alg, sizeof alg);
    param(c->params, "opaque", out->opaque, sizeof out->opaque);
    out->stale = param(c->params, "stale", stale, sizeof stale) && str_ieq(str_c(stale), S("true"));
    Str name   = str_c(alg);
    out->sess  = name.n > 5 && str_ieq(str_sub(name, name.n - 5, name.n), S("-sess"));
    if (out->sess)
        name.n -= 5;
    out->alg = str_ieq(name, S("MD5"))           ? DIGEST_MD5
               : str_ieq(name, S("SHA-256"))     ? DIGEST_SHA256
               : str_ieq(name, S("SHA-512-256")) ? DIGEST_SHA512_256
                                                 : DIGEST_NONE;
    if (param(c->params, "qop", qop, sizeof qop)) {
        Str list = str_c(qop);
        while (list.n && !out->qop) {
            const ptrdiff_t comma = str_find_ch(list, ',');
            const size_t end      = comma < 0 ? list.n : (size_t)comma;
            out->qop              = str_ieq(str_trim(str_sub(list, 0, end)), S("auth"));
            list                  = str_sub(list, MIN(end + 1, list.n), list.n);
        }
        if (!out->qop)
            return false;
    }
    return out->alg != DIGEST_NONE && (!out->sess || out->qop);
}

/**
 * Hash parts joined by colons and write the result in hex.
 * @param alg (u8) DIGEST_*
 * @param parts (const Str*)
 * @param n (size_t)
 * @param out (char*) room for 65
 * @return (void)
 */
static void hash_hex(u8 alg, const Str* parts, size_t n, char* out) {
    const EVP_MD* md = alg == DIGEST_MD5      ? EVP_md5()
                       : alg == DIGEST_SHA256 ? EVP_sha256()
                                              : EVP_sha512_256();
    Buf all          = {0};
    u8 sum[EVP_MAX_MD_SIZE];
    unsigned len = 0;
    size_t total = n;
    for (size_t i = 0; i < n; i++)
        total += parts[i].n;
    buf_reserve(&all, total);
    for (size_t i = 0; i < n; i++) {
        if (i)
            buf_putc(&all, ':');
        buf_puts(&all, parts[i]);
    }
    EVP_Digest(all.p, all.n, sum, &len, md, NULL);
    for (unsigned i = 0; i < len; i++)
        snprintf(out + 2 * i, 3, "%02x", sum[i]);
    OPENSSL_cleanse(all.p, all.n);
    buf_free(&all);
}

/**
 * Append a name and its value in quotes.
 * @param out (Buf*)
 * @param name (const char*)
 * @param value (Str)
 * @return (void)
 */
static void quoted(Buf* out, const char* name, Str value) {
    buf_puts(out, str_c(name));
    buf_puts(out, S("=\""));
    for (size_t i = 0; i < value.n; i++) {
        if (value.p[i] == '"' || value.p[i] == '\\')
            buf_putc(out, '\\');
        if ((u8)value.p[i] >= ' ')
            buf_putc(out, value.p[i]);
    }
    buf_putc(out, '"');
}

/**
 * Append the Authorization value that answers a Digest challenge.
 * @param d (const DigestAsk*)
 * @param a (const DigestUse*) who asks for what
 * @param out (Buf*)
 * @return (void)
 */
void digest_put(const DigestAsk* d, const DigestUse* a, Buf* out) {
    static const char* const names[] = {"", "MD5", "SHA-256", "SHA-512-256"};
    char nc[9], own[65], ha2[65], response[65];
    snprintf(nc, sizeof nc, "%08x", a->nc);
    const Str nonce = str_c(d->nonce), cnonce = str_c(a->cnonce);
    hash_hex(d->alg, (Str[]){a->user, str_c(d->realm), a->password}, 3, own);
    if (d->sess)
        hash_hex(d->alg, (Str[]){str_c(own), nonce, cnonce}, 3, own);
    hash_hex(d->alg, (Str[]){a->method, a->uri}, 2, ha2);
    if (d->qop)
        hash_hex(d->alg, (Str[]){str_c(own), nonce, str_c(nc), cnonce, S("auth"), str_c(ha2)}, 6,
                 response);
    else
        hash_hex(d->alg, (Str[]){str_c(own), nonce, str_c(ha2)}, 3, response);
    OPENSSL_cleanse(own, sizeof own);
    quoted(out, "Digest username", a->user);
    quoted(out, ", realm", str_c(d->realm));
    quoted(out, ", nonce", nonce);
    quoted(out, ", uri", a->uri);
    buf_printf(out, ", algorithm=%s%s", names[d->alg], d->sess ? "-sess" : "");
    quoted(out, ", response", str_c(response));
    if (d->opaque[0])
        quoted(out, ", opaque", str_c(d->opaque));
    if (d->qop) {
        buf_printf(out, ", qop=auth, nc=%s", nc);
        quoted(out, ", cnonce", cnonce);
    }
}

/**
 * Make a nonce of our own.
 * @param out (char*) room for 33
 * @return (void)
 */
void digest_cnonce(char* out) {
    u8 b[16];
    RAND_bytes(b, sizeof b);
    for (size_t i = 0; i < sizeof b; i++)
        snprintf(out + 2 * i, 3, "%02x", b[i]);
}

/**
 * Find the Digest challenge that is best answered among those of a response.
 * @param h (const Headers*)
 * @param name (Str) WWW-Authenticate or Proxy-Authenticate
 * @param out (DigestAsk*)
 * @return (bool)
 */
bool digest_pick(const Headers* h, Str name, DigestAsk* out) {
    DigestAsk one;
    Challenge c;
    *out = (DigestAsk){0};
    for (size_t i = 0; i < h->n; i++) {
        Str v = h->p[i].value;
        while (str_ieq(h->p[i].name, name) && login_challenge(&v, &c))
            if (digest_read(&c, &one) && one.alg > out->alg)
                *out = one;
    }
    return out->alg != DIGEST_NONE;
}

/**
 * Tell whether a response asks for a name and a password in a way that can be answered.
 * @param h (const Headers*)
 * @param realm (Buf*) gets what the server calls the place, as its bytes
 * @param stale (bool*) only the nonce of an earlier answer has run out
 * @return (bool)
 */
bool net_login_offered(const Headers* h, Buf* realm, bool* stale) {
    const Str name = S("WWW-Authenticate");
    DigestAsk d;
    *stale = false;
    if (digest_pick(h, name, &d)) {
        buf_puts(realm, str_c(d.realm));
        *stale = d.stale;
        return true;
    }
    for (size_t i = 0; i < h->n; i++) {
        Str v = h->p[i].value;
        Challenge c;
        while (str_ieq(h->p[i].name, name) && login_challenge(&v, &c))
            if (str_ieq(c.scheme, S("Basic"))) {
                char text[DIGEST_TEXT];
                if (param(c.params, "realm", text, sizeof text))
                    buf_puts(realm, str_c(text));
                return true;
            }
    }
    return false;
}

/**
 * Append the Authorization value for a server that has asked who we are: with the Digest scheme if
 * it offers that, else with Basic.
 * @param h (const Headers*) of its question
 * @param a (const NetLoginUse*) who asks for what
 * @param out (Buf*)
 * @return (bool) false: it offers neither
 */
bool net_login_value(const Headers* h, const NetLoginUse* a, Buf* out) {
    DigestAsk d;
    if (digest_pick(h, S("WWW-Authenticate"), &d)) {
        char cnonce[33];
        digest_cnonce(cnonce);
        digest_put(&d, &(DigestUse){a->method, a->uri, a->user, a->password, cnonce, a->nc}, out);
        return true;
    }
    if (!basic_wanted(h, S("WWW-Authenticate")))
        return false;
    basic_put(a->user, a->password, out);
    return true;
}
