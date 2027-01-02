#include "gss.h"
#include "login.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#define ODD_LOGIN "proxy: it wants a kind of login that is not known here"

enum { TRIES_MOST = 4, HOST_MOST = 255 };

typedef struct {
    Job j;
    u64 id;
    char host[HOST_MOST + 1];
    Buf token;
} TokenJob;

typedef struct {
    bool offers[LOGIN_SCHEMES];
    Str ntlm;
    DigestAsk digest;
} Offers;

static NetTokenFn g_token;

/**
 * Take Kerberos tokens from a function instead of the system: a test has no ticket.
 * @param fn (NetTokenFn) or NULL
 * @return (void)
 */
void net_gss_pretend(NetTokenFn fn) { g_token = fn; }

/**
 * Make a token, which may ask a server of the network, so this runs beside the Net.
 * @param j (Job*)
 * @return (void)
 */
static void token_work(Job* j) {
    TokenJob* t = (TokenJob*)j;
    if (!(g_token ? g_token : gss_token)(t->host, &t->token))
        t->token.n = 0;
}

/**
 * Forget a job.
 * @param j (Job*)
 * @return (void)
 */
static void token_drop(Job* j) {
    TokenJob* t = (TokenJob*)j;
    OPENSSL_cleanse(t->token.p, t->token.n);
    buf_free(&t->token);
    free(t);
}

/**
 * Hand a token to the connection that waits for it, in whichever process that is.
 * @param n (Net*)
 * @param j (Job*)
 * @return (void)
 */
static void token_done(Net* n, Job* j) {
    TokenJob* t = (TokenJob*)j;
    if (n->wire)
        netwire_token(n, t->id, buf_str(&t->token));
    else
        proxy_login_token(n, t->id, buf_str(&t->token));
    token_drop(j);
}

/**
 * Begin to make a Kerberos token for a proxy.
 * @param n (Net*) that may use the system
 * @param id (u64) comes back with the token
 * @param host (Str) of the proxy
 * @return (void)
 */
void proxy_token_make(Net* n, u64 id, Str host) {
    TokenJob* t = xcalloc(1, sizeof *t);
    t->j        = (Job){.work = token_work, .finish = token_done, .drop = token_drop};
    t->id       = id;
    snprintf(t->host, sizeof t->host, STR_FMT, STR_ARG(host));
    workers_push(n->workers, &t->j);
}

/**
 * Tell whether a connection still waits for a Kerberos token, and ask for it the first time.
 * @param c (Conn*)
 * @return (bool)
 */
bool proxy_login_waits(Conn* c) {
    const Proxy* p = c->g->proxy;
    if (p->scheme != LOGIN_NEGOTIATE || p->kind == OS_PROXY_SOCKS5 || c->login.leg == 2 ||
        c->login.next.n)
        return false;
    if (c->login.waiting)
        return true;
    c->login.waiting = true;
    c->login.id      = ++c->net->login_ids;
    if (c->net->server)
        serve_token_ask(c->net, c->login.id, p->host);
    else
        proxy_token_make(c->net, c->login.id, p->host);
    return true;
}

/**
 * Go on with a connection whose token has been made.
 * @param n (Net*)
 * @param id (u64)
 * @param token (Str) empty: Kerberos cannot be used with this proxy
 * @return (void)
 */
void proxy_login_token(Net* n, u64 id, Str token) {
    Conn* c = n->conns;
    while (c && !(c->login.waiting && c->login.id == id && !c->dead))
        c = c->next;
    if (!c)
        return;
    c->login.waiting = false;
    if (token.n)
        buf_puts(&c->login.next, token);
    else {
        Proxy* p  = proxy_entry(n, c->g->proxy);
        p->no_gss = true;
        p->scheme = LOGIN_NONE;
    }
    conn_run(c);
    n->pump = true;
}

/**
 * Append a scheme and bytes in base64.
 * @param scheme (const char*)
 * @param bytes (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void put_token(const char* scheme, Str bytes, Buf* out) {
    buf_puts(out, str_c(scheme));
    buf_reserve(out, (bytes.n + 2) / 3 * 4 + 1);
    out->n += (size_t)EVP_EncodeBlock((u8*)out->p + out->n, (const u8*)bytes.p, (int)bytes.n);
}

/**
 * Take bytes out of base64.
 * @param text (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool take_token(Str text, Buf* out) {
    if (!text.n || text.n % 4 || text.n > 16384)
        return false;
    buf_reserve(out, text.n);
    const int n = EVP_DecodeBlock((u8*)out->p + out->n, (const u8*)text.p, (int)text.n);
    if (n < 0)
        return false;
    out->n += (size_t)n - (text.p[text.n - 1] == '=') - (text.p[text.n - 2] == '=');
    return true;
}

/**
 * Append the Proxy-Authorization line of a Digest login.
 * @param p (Proxy*)
 * @param method (Str)
 * @param uri (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void put_digest(Proxy* p, Str method, Str uri, Buf* out) {
    char cnonce[33];
    digest_cnonce(cnonce);
    buf_puts(out, S("\r\nProxy-Authorization: "));
    digest_put(p->digest, &(DigestUse){method, uri, p->user, p->password, cnonce, ++p->nc}, out);
}

/**
 * Append what a request says to its proxy about who we are, as far as the proxy has said how it
 * wants to be told.
 * @param c (Conn*)
 * @param method (Str) of the request
 * @param uri (Str) of the request, which Digest signs
 * @param out (Buf*) gets a line that begins with CRLF, or nothing
 * @return (void)
 */
void proxy_login_put(Conn* c, Str method, Str uri, Buf* out) {
    Proxy* p       = proxy_entry(c->net, c->g->proxy);
    const bool who = p->user.n > 0;
    if (p->scheme == LOGIN_BASIC && who) {
        buf_puts(out, S("\r\nProxy-Authorization: "));
        basic_put(p->user, p->password, out);
    } else if (p->scheme == LOGIN_DIGEST && who && p->digest)
        put_digest(p, method, uri, out);
    else if (p->scheme == LOGIN_NTLM && who && !c->login.next.n && !c->login.leg) {
        Buf hello = {0};
        ntlm_type1(&hello);
        put_token("\r\nProxy-Authorization: NTLM ", buf_str(&hello), out);
        buf_free(&hello);
        c->login.leg = 1;
    } else if ((p->scheme == LOGIN_NTLM || p->scheme == LOGIN_NEGOTIATE) && c->login.next.n) {
        put_token(p->scheme == LOGIN_NTLM ? "\r\nProxy-Authorization: NTLM "
                                          : "\r\nProxy-Authorization: Negotiate ",
                  buf_str(&c->login.next), out);
        c->login.next.n = 0;
        c->login.leg    = 2;
    } else
        return;
    c->login.sent = p->scheme;
}

/**
 * Read which kinds of login a proxy offers.
 * @param h (const Headers*) of its answer
 * @param out (Offers*)
 * @return (void)
 */
static void offers_read(const Headers* h, Offers* out) {
    const Str name = S("Proxy-Authenticate");
    Challenge c;
    *out                      = (Offers){0};
    out->offers[LOGIN_DIGEST] = digest_pick(h, name, &out->digest);
    for (size_t i = 0; i < h->n; i++) {
        Str v = h->p[i].value;
        while (str_ieq(h->p[i].name, name) && login_challenge(&v, &c)) {
            out->offers[LOGIN_BASIC] |= str_ieq(c.scheme, S("Basic"));
            out->offers[LOGIN_NEGOTIATE] |= str_ieq(c.scheme, S("Negotiate"));
            if (str_ieq(c.scheme, S("NTLM"))) {
                out->offers[LOGIN_NTLM] = true;
                out->ntlm               = c.token.n ? c.token : out->ntlm;
            }
        }
    }
}

/**
 * Answer the challenge of NTLM on the connection that got it.
 * @param c (Conn*)
 * @param p (const Proxy*)
 * @param challenge (Str) in base64
 * @return (const char*) why that cannot be done, or NULL
 */
static const char* ntlm_answer(Conn* c, const Proxy* p, Str challenge) {
    Buf theirs  = {0};
    NtlmUse use = {.user = p->user, .password = p->password, .time = ntlm_now()};
    RAND_bytes(use.challenge, sizeof use.challenge);
    const bool ok =
        take_token(challenge, &theirs) && ntlm_type3(buf_str(&theirs), &use, &c->login.next);
    buf_free(&theirs);
    return ok ? NULL : ODD_LOGIN;
}

/**
 * Take over a way of saying who we are, and tell why that cannot be done now.
 * @param c (Conn*)
 * @param p (Proxy*)
 * @param o (const Offers*)
 * @param best (u8) LOGIN_*
 * @return (const char*) NULL: ask again
 */
static const char* use_scheme(Conn* c, Proxy* p, const Offers* o, u8 best) {
    const bool again = c->login.sent == best;
    p->scheme        = best;
    if (best == LOGIN_NEGOTIATE) {
        c->login.leg = 0;
        return NULL;
    }
    if (best == LOGIN_DIGEST) {
        if (!p->digest)
            p->digest = xmalloc(sizeof *p->digest);
        *p->digest = o->digest;
        p->nc      = 0;
    }
    if (!p->user.n)
        return NET_PROXY_ASKS;
    if (best == LOGIN_NTLM) {
        if (again && c->login.leg == 1 && o->ntlm.n)
            return ntlm_answer(c, p, o->ntlm);
        c->login.leg = 0;
        return again ? NET_PROXY_ASKS : NULL;
    }
    return again && !(best == LOGIN_DIGEST && o->digest.stale) ? NET_PROXY_ASKS : NULL;
}

/**
 * Decide what follows when a proxy wants to know who we are.
 * @param c (Conn*)
 * @param h (const Headers*) of its answer
 * @return (const char*) why the request fails, or NULL: it is to be sent again
 */
const char* proxy_login_answer(Conn* c, const Headers* h) {
    Proxy* p = proxy_entry(c->net, c->g->proxy);
    Offers o;
    offers_read(h, &o);
    if (o.offers[LOGIN_NEGOTIATE] && c->login.sent == LOGIN_NEGOTIATE)
        p->no_gss = true;
    o.offers[LOGIN_NEGOTIATE] &= !p->no_gss;
    u8 best = LOGIN_SCHEMES - 1;
    while (best && !o.offers[best])
        best--;
    const char* err = !best
                          ? (headers_get(h, S("Proxy-Authenticate")).p ? ODD_LOGIN : NET_PROXY_ASKS)
                      : ++c->login.tries > TRIES_MOST ? NET_PROXY_ASKS
                                                      : use_scheme(c, p, &o, best);
    c->login.sent   = LOGIN_NONE;
    if (err)
        c->g->redials = 0;
    return err;
}

/**
 * Note that a proxy has let a request through.
 * @param c (Conn*)
 * @return (void)
 */
void proxy_login_ok(Conn* c) {
    if (c->login.sent == LOGIN_NTLM || c->login.sent == LOGIN_NEGOTIATE)
        c->login.leg = 2;
    c->login.sent  = LOGIN_NONE;
    c->login.tries = 0;
    c->g->redials  = 0;
}

/**
 * Overwrite and free what a connection holds for its login.
 * @param c (Conn*)
 * @return (void)
 */
void proxy_login_free(Conn* c) {
    OPENSSL_cleanse(c->login.next.p, c->login.next.n);
    buf_free(&c->login.next);
}
