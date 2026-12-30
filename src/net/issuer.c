#include "http.h"
#include <openssl/err.h>
#include <openssl/x509v3.h>

enum { LINKS_MOST = 3, BODY_MOST = 65536, URL_MOST = 1024, WALK_MOST = 10 };

struct Issuer {
    struct Issuer* next;
    struct Issuer* open;
    Net* net;
    Str url, target, authority, host, partition;
    X509* cert;
    u64 id;
    bool over, ok;
    f64 until;
    Xfer x;
    Buf body;
};

/**
 * Tell whether a certificate that is named as the issuer of another one has signed it.
 * @param up (X509*)
 * @param child (X509*)
 * @param named (bool*) set when it is named as the issuer
 * @return (bool)
 */
static bool signer_of(X509* up, X509* child, bool* named) {
    if (!up || up == child || X509_check_issued(up, child) != X509_V_OK)
        return false;
    *named = true;
    return X509_verify(child, X509_get0_pubkey(up)) == 1;
}

/**
 * Find the certificate that signed another one, among all that are named as its issuer.
 * @param child (X509*)
 * @param sent (STACK_OF(X509)*)
 * @param more (const struct Issuer*)
 * @param named (bool*) set when any is named as the issuer
 * @return (X509*) borrowed; NULL when it is not there
 */
static X509* parent_of(X509* child, STACK_OF(X509) * sent, const struct Issuer* more, bool* named) {
    for (int i = 0; i < sk_X509_num(sent); i++)
        if (signer_of(sk_X509_value(sent, i), child, named))
            return sk_X509_value(sent, i);
    for (; more; more = more->next)
        if (signer_of(more->cert, child, named))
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
        bool named = false;
        X509* up   = X509_self_signed(at, 0) == 1 ? NULL : parent_of(at, sent, more, &named);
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
 * Parse a chain of certificates, up to the first that cannot be read.
 * @param chain (const Str*) in DER
 * @param n (size_t)
 * @param out (STACK_OF(X509)*)
 * @return (void)
 */
static void parse_chain(const Str* chain, size_t n, STACK_OF(X509) * out) {
    for (size_t i = 0; i < n; i++) {
        const u8* p = (const u8*)chain[i].p;
        X509* x     = d2i_X509(NULL, &p, (long)chain[i].n);
        if (!x || !sk_X509_push(out, x)) {
            X509_free(x);
            break;
        }
    }
}

/**
 * Find where the signed chain of a server's certificate stops for want of an issuer.
 * @param sent (STACK_OF(X509)*) that of the server first
 * @param host (const char*)
 * @return (X509*) borrowed; NULL unless it is for the host, every link holds and the last has a gap
 */
static X509* at_gap(STACK_OF(X509) * sent, const char* host) {
    X509* at   = sk_X509_num(sent) ? sk_X509_value(sent, 0) : NULL;
    size_t len = strlen(host);
    len -= len && host[len - 1] == '.';
    if (at && X509_check_host(at, host, len, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT, NULL) != 1 &&
        X509_check_ip_asc(at, host, 0) != 1)
        return NULL;
    for (int i = 0; at && i < WALK_MOST; i++) {
        if (!X509_NAME_cmp(X509_get_subject_name(at), X509_get_issuer_name(at)))
            return NULL;
        bool named = false;
        X509* up   = parent_of(at, sent, NULL, &named);
        if (!up)
            return named ? NULL : at;
        at = X509_check_ca(up) == 1 ? up : NULL;
    }
    return NULL;
}

/**
 * Append the address of the one issuer that a chain for a host lacks.
 * @param chain (const Str*) in DER, that of the server first
 * @param n (size_t)
 * @param host (const char*)
 * @param url (Buf*)
 * @return (bool)
 */
bool issuer_named(const Str* chain, size_t n, const char* host, Buf* url) {
    STACK_OF(X509)* sent = sk_X509_new_null();
    parse_chain(chain, n, sent);
    X509* last       = at_gap(sent, host);
    const bool found = last && address_in(last, url);
    sk_X509_pop_free(sent, X509_free);
    ERR_clear_error();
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
    if (x->net->server && !x->kept && proxy_gone(x, err)) {
        serve_way_ask(x->net, i->id, x->proxy, x->host, x->port);
        return;
    }
    if (!err && i->ok && i->body.n)
        i->cert = d2i_X509(NULL, &p, (long)i->body.n);
    if (i->cert && X509_check_ca(i->cert) != 1) {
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
    i->until     = now_ms() + ISSUER_ASK_MS;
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
                          .kept      = c->g->proxy != NULL,
                          .priority  = 1 << 20,
                          .urgency   = 1};
    headers_add(&i->x.h, S("Accept"), S("*/*"));
    c->g->issuers   = i;
    i->open         = c->net->issuing;
    c->net->issuing = i;
    if (c->net->server && !i->x.kept) {
        i->id = ++c->net->seq;
        serve_way_ask(c->net, i->id, NULL, i->host, i->x.port);
    } else
        xfer_start(c->net, &i->x);
    buf_free(&target);
    buf_free(&authority);
    url_free(&u);
    return true;
}

/**
 * Take the way that the Net has named to where a certificate is.
 * @param n (Net*) of the process that only connects
 * @param id (u64) as asked
 * @param way (const Proxy*) NULL: to the server itself; that of the last try: there is no other
 * @return (void)
 */
void issuer_way(Net* n, u64 id, const Proxy* way) {
    struct Issuer* i = n->issuing;
    while (i && (i->id != id || i->over || i->x.active))
        i = i->open;
    if (!i)
        return;
    if (i->x.net && way == i->x.proxy) {
        i->over = n->pump = true;
        return;
    }
    i->x.proxy = way;
    i->body.n  = 0;
    i->ok      = false;
    xfer_start(n, &i->x);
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
