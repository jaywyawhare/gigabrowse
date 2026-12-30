#include "http.h"
#include <openssl/err.h>
#include <openssl/x509v3.h>

enum { LINKS_MOST = 3, BODY_MOST = 65536, URL_MOST = 1024, WALK_MOST = 10 };

#define ASK_MS 8000.0

struct Issuer {
    struct Issuer* next;
    struct Issuer* open;
    Net* net;
    Str url, target, authority, host, partition;
    X509* cert;
    bool over, ok;
    f64 until;
    Xfer x;
    Buf body;
};

/**
 * Find the certificate that signed another one.
 * @param child (X509*)
 * @param sent (STACK_OF(X509)*)
 * @param more (const struct Issuer*)
 * @return (X509*) borrowed; NULL when it is not there
 */
static X509* parent_of(X509* child, STACK_OF(X509) * sent, const struct Issuer* more) {
    for (int i = 0; i < sk_X509_num(sent); i++)
        if (sk_X509_value(sent, i) != child &&
            X509_check_issued(sk_X509_value(sent, i), child) == X509_V_OK)
            return sk_X509_value(sent, i);
    for (; more; more = more->next)
        if (more->cert && more->cert != child && X509_check_issued(more->cert, child) == X509_V_OK)
            return more->cert;
    return NULL;
}

/**
 * Follow the chain of a server as far as it is known.
 * @param sent (STACK_OF(X509)*) that of the server first
 * @param more (const struct Issuer*)
 * @return (X509*) the last one; NULL when the server has sent nothing
 */
static X509* last_known(STACK_OF(X509) * sent, const struct Issuer* more) {
    X509* at = sk_X509_num(sent) ? sk_X509_value(sent, 0) : NULL;
    for (int i = 0; at && i < WALK_MOST; i++) {
        X509* up = X509_self_signed(at, 0) == 1 ? NULL : parent_of(at, sent, more);
        if (!up)
            break;
        at = up;
    }
    return at;
}

/**
 * Append the http address where the issuer of a certificate says that its own can be had.
 * @param x (X509*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool address_in(X509* x, Buf* out) {
    AUTHORITY_INFO_ACCESS* all = X509_get_ext_d2i(x, NID_info_access, NULL, NULL);
    bool found                 = false;
    for (int i = 0; i < sk_ACCESS_DESCRIPTION_num(all) && !found; i++) {
        const ACCESS_DESCRIPTION* d = sk_ACCESS_DESCRIPTION_value(all, i);
        if (OBJ_obj2nid(d->method) != NID_ad_ca_issuers || d->location->type != GEN_URI)
            continue;
        const ASN1_IA5STRING* s = d->location->d.uniformResourceIdentifier;
        const Str url = str_n((const char*)ASN1_STRING_get0_data(s), ASN1_STRING_get_length(s));
        found         = url.n <= URL_MOST && str_istarts(url, S("http://"));
        if (found)
            buf_puts(out, url);
    }
    AUTHORITY_INFO_ACCESS_free(all);
    return found;
}

/**
 * Look at the status of an answer (XferOps).
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void on_head(Xfer* x, int status, Str reason, Headers* h) {
    ((struct Issuer*)x->owner)->ok = status == 200;
}

/**
 * Collect the certificate (XferOps).
 * @param x (Xfer*)
 * @param d (Str)
 * @return (void)
 */
static void on_data(Xfer* x, Str d) {
    struct Issuer* i = x->owner;
    if (i->body.n + d.n <= BODY_MOST)
        buf_puts(&i->body, d);
    else
        i->ok = false;
}

/**
 * Read the certificate, and let the group connect again (XferOps).
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(Xfer* x, const char* err) {
    struct Issuer* i = x->owner;
    const u8* p      = (const u8*)i->body.p;
    if (!err && i->ok && i->body.n)
        i->cert = d2i_X509(NULL, &p, (long)i->body.n);
    if (i->cert && X509_check_ca(i->cert) < 1) {
        X509_free(i->cert);
        i->cert = NULL;
    }
    ERR_clear_error();
    i->over      = true;
    x->net->pump = true;
}

/**
 * Ask for a certificate.
 * @param c (const Conn*) that wants it
 * @param url (Str)
 * @return (bool) false when that is no address to ask at
 */
static bool ask(const Conn* c, Str url) {
    static const XferOps ops = {.headers = on_head, .data = on_data, .done = on_done};
    Url u;
    if (!url_parse(url, NULL, &u))
        return false;
    if (!str_eq(u.scheme, S("http")) || !u.host.n || u.username.n || port_blocked(&u)) {
        url_free(&u);
        return false;
    }
    struct Issuer* i = xcalloc(1, sizeof *i);
    Buf target = {0}, authority = {0};
    buf_puts(&target, u.path);
    url_part_text(&u, URL_SEARCH, &target);
    url_part_text(&u, URL_HOST, &authority);
    i->next      = c->g->issuers;
    i->net       = c->net;
    i->url       = str_own(url);
    i->host      = str_own(u.host);
    i->target    = str_own(buf_str(&target));
    i->authority = str_own(buf_str(&authority));
    i->partition = str_own(c->g->q->partition);
    i->until     = now_ms() + ASK_MS;
    i->x         = (Xfer){.ops       = &ops,
                          .owner     = i,
                          .method    = S("GET"),
                          .scheme    = S("http"),
                          .host      = i->host,
                          .port      = u.port >= 0 ? u.port : 80,
                          .target    = i->target,
                          .authority = i->authority,
                          .partition = i->partition,
                          .outside   = (u8)(NEAR_ALL & ~conn_near(c)),
                          .proxy     = c->g->proxy,
                          .priority  = 1 << 20,
                          .urgency   = 1};
    headers_add(&i->x.h, S("Accept"), S("*/*"));
    c->g->issuers   = i;
    i->open         = c->net->issuing;
    c->net->issuing = i;
    xfer_start(c->net, &i->x);
    buf_free(&target);
    buf_free(&authority);
    url_free(&u);
    return true;
}

/**
 * Fetch the certificate that was missing to prove who a server is, if it says where that is.
 * @param c (Conn*)
 * @return (bool) true: connect again once issuer_waits says no
 */
bool issuer_ask(Conn* c) {
    const long why         = SSL_get_verify_result(c->ssl);
    const struct Issuer* i = c->g->issuers;
    int n                  = 0;
    Buf url                = {0};
    if ((why != X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY &&
         why != X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE) ||
        !c->g->q)
        return false;
    X509* last = last_known(SSL_get_peer_cert_chain(c->ssl), i);
    bool good  = last && address_in(last, &url);
    for (; good && i; i = i->next)
        good = ++n < LINKS_MOST && !str_eq(i->url, buf_str(&url));
    good = good && ask(c, buf_str(&url));
    buf_free(&url);
    if (!good)
        issuer_forget(c->g);
    return good;
}

/**
 * Tell whether a group waits for a certificate.
 * @param g (const Group*)
 * @return (bool)
 */
bool issuer_waits(const Group* g) { return g->issuers && !g->issuers->over; }

/**
 * Put the certificates that were fetched behind those that a server has sent.
 * @param g (const Group*)
 * @param chain (Str*) grows by malloc'd certificates of OpenSSL in DER
 * @param n (size_t) how many there are
 * @param most (size_t)
 * @return (size_t) how many there are now
 */
size_t issuer_add(const Group* g, Str* chain, size_t n, size_t most) {
    for (const struct Issuer* i = g->issuers; i && n < most; i = i->next) {
        u8* der = NULL;
        int len = i->cert ? i2d_X509(i->cert, &der) : 0;
        if (len > 0)
            chain[n++] = str_n((char*)der, (size_t)len);
    }
    return n;
}

/**
 * Take what is over off the list, and give up what takes too long.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
void issuer_timers(Net* n, f64 now, f64* wake) {
    for (struct Issuer** p = &n->issuing; *p;) {
        struct Issuer* i = *p;
        if (!i->over && now >= i->until) {
            xfer_cancel(&i->x);
            i->over = n->pump = true;
            *wake             = now;
        }
        if (i->over) {
            *p = i->open;
            continue;
        }
        *wake = MIN(*wake, i->until);
        p     = &i->open;
    }
}

/**
 * Forget the certificates that were fetched for a group.
 * @param g (Group*)
 * @return (void)
 */
void issuer_forget(Group* g) {
    while (g->issuers) {
        struct Issuer* i = g->issuers;
        g->issuers       = i->next;
        for (struct Issuer** p = &i->net->issuing; *p; p = &(*p)->open)
            if (*p == i) {
                *p = i->open;
                break;
            }
        i->net->pump = true;
        xfer_free(&i->x);
        X509_free(i->cert);
        str_free(&i->url);
        str_free(&i->host);
        str_free(&i->target);
        str_free(&i->authority);
        str_free(&i->partition);
        buf_free(&i->body);
        free(i);
    }
}
