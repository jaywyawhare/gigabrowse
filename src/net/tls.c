#include "http.h"
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <stdio.h>

static int ssl_conn_index;
static pthread_once_t tls_once = PTHREAD_ONCE_INIT;

/**
 * Initialize OpenSSL without its configuration file and reserve the slot for Conn pointers.
 * @return (void)
 */
static void tls_init_once(void) {
    OPENSSL_init_ssl(OPENSSL_INIT_NO_LOAD_CONFIG | OPENSSL_INIT_LOAD_SSL_STRINGS |
                         OPENSSL_INIT_LOAD_CRYPTO_STRINGS,
                     NULL);
    ssl_conn_index = SSL_get_ex_new_index(0, NULL, NULL, NULL, NULL);
}

enum { MAX_SESSIONS = 512, MAX_CERTS = 4096, MAX_SESSION_AGE = 3600 };

/**
 * Return the connection that a TLS session belongs to.
 * @param s (const SSL*)
 * @return (Conn*)
 */
Conn* conn_of(const SSL* s) { return SSL_get_ex_data(s, ssl_conn_index); }

/**
 * Append the name under which the session of a connection is kept.
 * @param c (const Conn*)
 * @param out (Buf*)
 * @return (Str)
 */
static Str session_key(const Conn* c, Buf* out) {
    buf_printf(out, "%s" STR_FMT, c->quic ? "q" : "", STR_ARG(c->g->key));
    return buf_str(out);
}

/**
 * Tell whether a certificate may be pinned: an elliptic curve key, current, for two weeks at most.
 * @param x (X509*)
 * @return (bool)
 */
static bool pinnable(X509* x) {
    char curve[64] = "";
    size_t n       = 0;
    int days = 0, seconds = 0;
    EVP_PKEY* key         = X509_get0_pubkey(x);
    const ASN1_TIME *from = X509_get0_notBefore(x), *to = X509_get0_notAfter(x);
    return key && EVP_PKEY_is_a(key, "EC") &&
           EVP_PKEY_get_group_name(key, curve, sizeof curve, &n) && !strcmp(curve, "prime256v1") &&
           X509_cmp_current_time(from) < 0 && X509_cmp_current_time(to) > 0 &&
           ASN1_TIME_diff(&days, &seconds, from, to) && (days < 14 || (days == 14 && !seconds));
}

/**
 * The verify callback of a connection with pinned certificates: the server's own has to be one of
 * them, and nothing else about the chain or the name counts.
 * @param ok (int)
 * @param vc (X509_STORE_CTX*)
 * @return (int)
 */
static int on_pinned(int ok, X509_STORE_CTX* vc) {
    if (X509_STORE_CTX_get_error_depth(vc))
        return 1;
    const SSL* s  = X509_STORE_CTX_get_ex_data(vc, SSL_get_ex_data_X509_STORE_CTX_idx());
    const Conn* c = s ? conn_of(s) : NULL;
    X509* leaf    = X509_STORE_CTX_get_current_cert(vc);
    u8 sum[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    bool known = false;
    if (c && leaf && X509_digest(leaf, EVP_sha256(), sum, &n) && n == 32)
        for (size_t i = 0; i + 32 <= c->g->pins.n; i += 32)
            known |= !memcmp(c->g->pins.p + i, sum, 32);
    ok = known && pinnable(leaf);
    X509_STORE_CTX_set_error(vc, ok ? X509_V_OK : X509_V_ERR_CERT_REJECTED);
    return ok;
}

/**
 * Keep a new session for its pool; returns 1 when it takes the reference, else 0.
 * @param ssl (SSL*)
 * @param s (SSL_SESSION*)
 * @return (int)
 */
static int on_new_session(SSL* ssl, SSL_SESSION* s) {
    Conn* c = conn_of(ssl);
    if (!c || c->dead || c->retired || c->g->pins.n)
        return 0;
    Net* n           = c->net;
    Buf kb           = {0};
    Str key          = session_key(c, &kb);
    SSL_SESSION* old = map_get(&n->sessions, key);
    if (!old && n->sessions.n >= MAX_SESSIONS)
        for (size_t i = 0; i < n->sessions.cap; i++)
            if (n->sessions.ents[i].used) {
                SSL_SESSION_free(n->sessions.ents[i].val);
                map_del(&n->sessions, n->sessions.ents[i].key);
                break;
            }
    if (old)
        SSL_SESSION_free(old);
    map_set(&n->sessions, key, s);
    buf_free(&kb);
    return 1;
}

typedef struct Roots {
    SSL_CTX* ctx;
    bool some;
} Roots;

/**
 * Trust the certificates in a PEM file; callback of os_roots.
 * @param ud (void*) Roots*
 * @param path (const char*)
 * @return (void)
 */
static void add_root_file(void* ud, const char* path) {
    Roots* r = ud;
    r->some |= SSL_CTX_load_verify_file(r->ctx, path) == 1;
}

/**
 * Trust a root certificate; callback of os_roots.
 * @param ud (void*) Roots*
 * @param der (Str)
 * @return (bool) false when it is no certificate
 */
static bool add_root(void* ud, Str der) {
    Roots* r    = ud;
    const u8* p = (const u8*)der.p;
    X509* x     = d2i_X509(NULL, &p, (long)der.n);
    if (!x)
        return false;
    if (X509_check_ca(x) == 1 && !X509_NAME_cmp(X509_get_subject_name(x), X509_get_issuer_name(x)))
        r->some |= X509_STORE_add_cert(SSL_CTX_get_cert_store(r->ctx), x) == 1;
    X509_free(x);
    return true;
}

static bool (*g_trusts)(const Str* chain, size_t n, const char* host);

/**
 * Have somebody else say from now on which chains of certificates lead to a root that is trusted.
 * @param trusts (bool (*)(const Str* chain, size_t n, const char* host))
 * @return (void)
 */
void net_trust_elsewhere(bool (*trusts)(const Str* chain, size_t n, const char* host)) {
    g_trusts = trusts;
}

static int on_verify(int ok, X509_STORE_CTX* vc);

/**
 * Tell whether certificates are those of a host and lead to a root that is trusted.
 * @param store (X509_STORE*) the known roots
 * @param chain (const Str*) in DER, that of the host first; hostile
 * @param n (size_t)
 * @param host (const char*) name or address
 * @return (bool)
 */
static bool chain_good(X509_STORE* store, const Str* chain, size_t n, const char* host) {
    STACK_OF(X509)* sent = sk_X509_new_null();
    X509_STORE_CTX* vc   = X509_STORE_CTX_new();
    bool ok              = sent && vc && n && *host;
    for (size_t i = 0; ok && i < n; i++) {
        const u8* p = (const u8*)chain[i].p;
        X509* x     = d2i_X509(NULL, &p, (long)chain[i].n);
        ok          = x && sk_X509_push(sent, x);
        if (!ok)
            X509_free(x);
    }
    ok = ok && X509_STORE_CTX_init(vc, store, sk_X509_value(sent, 0), sent);
    if (ok) {
        X509_VERIFY_PARAM* v = X509_STORE_CTX_get0_param(vc);
        X509_STORE_CTX_set_default(vc, "ssl_server");
        X509_VERIFY_PARAM_set_hostflags(v, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS |
                                               X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        X509_STORE_CTX_set_verify_cb(vc, on_verify);
        ok = (host_is_ip(str_c(host)) ? X509_VERIFY_PARAM_set1_ip_asc(v, host)
                                      : X509_VERIFY_PARAM_set1_host(v, host, 0)) &&
             X509_verify_cert(vc) == 1;
    }
    X509_STORE_CTX_free(vc);
    sk_X509_pop_free(sent, X509_free);
    ERR_clear_error();
    return ok;
}

/**
 * Let the system decide about a chain that ends without a root we know; all else stays as OpenSSL
 * found it.
 * @param ok (int)
 * @param vc (X509_STORE_CTX*)
 * @return (int)
 */
static int on_verify(int ok, X509_STORE_CTX* vc) {
    int e = X509_STORE_CTX_get_error(vc);
    if (ok || (e != X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY &&
               e != X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT &&
               e != X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE &&
               e != X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN))
        return ok;
    Str chain[10];
    size_t n             = 0;
    STACK_OF(X509)* sent = X509_STORE_CTX_get0_untrusted(vc);
    X509_VERIFY_PARAM* v = X509_STORE_CTX_get0_param(vc);
    const char* name     = X509_VERIFY_PARAM_get0_host(v, 0);
    char* ip             = name ? NULL : X509_VERIFY_PARAM_get1_ip_asc(v);
    const char* host     = name ? name : ip;
    for (int i = 0; i < sk_X509_num(sent) && n < ARRAY_LEN(chain); i++) {
        u8* der = NULL;
        int len = i2d_X509(sk_X509_value(sent, i), &der);
        if (len > 0)
            chain[n++] = str_n((char*)der, (size_t)len);
    }
    const SSL* s       = X509_STORE_CTX_get_ex_data(vc, SSL_get_ex_data_X509_STORE_CTX_idx());
    const Conn* c      = s ? conn_of(s) : NULL;
    const size_t whole = c ? issuer_add(c->g, chain, n, ARRAY_LEN(chain)) : n;
    ok                 = n && host;
    if (ok && whole > n)
        ok = chain_good(SSL_CTX_get_cert_store(SSL_get_SSL_CTX(s)), chain, whole, host);
    else if (ok)
        ok = (g_trusts ? g_trusts : os_trusts)(chain, n, host);
    n = whole;
    if (ok)
        X509_STORE_CTX_set_error(vc, X509_V_OK);
    OPENSSL_free(ip);
    for (size_t i = 0; i < n; i++)
        OPENSSL_free((void*)(uintptr_t)chain[i].p);
    return ok;
}

/**
 * Load the certificates that we trust.
 * @param ctx (SSL_CTX*)
 * @return (bool) false when there are none
 */
static bool load_roots(SSL_CTX* ctx) {
    const char* env = getenv("SSL_CERT_FILE");
    Roots roots     = {.ctx = ctx};
    if (env && *env)
        add_root_file(&roots, env);
    if (!roots.some)
        os_roots(add_root_file, add_root, &roots);
    ERR_clear_error();
    return roots.some;
}

/**
 * Load the certificates that we trust in the process for connections.
 * @param n (const Net*)
 * @param ctx (SSL_CTX*)
 * @return (bool) true
 */
static bool server_roots(const Net* n, SSL_CTX* ctx) {
    const Str pem = serve_roots(n);
    BIO* in       = pem.n ? BIO_new_mem_buf(pem.p, (int)pem.n) : NULL;
    if (!in)
        load_roots(ctx);
    for (X509* x; in && (x = PEM_read_bio_X509(in, NULL, NULL, NULL)); X509_free(x))
        X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), x);
    BIO_free(in);
    ERR_clear_error();
    return true;
}

static struct {
    pthread_once_t once;
    SSL_CTX* ctx;
} g_judge = {.once = PTHREAD_ONCE_INIT};

/**
 * Load the roots for net_trusts.
 * @return (void)
 */
static void judge_begin(void) {
    g_judge.ctx = SSL_CTX_new(TLS_client_method());
    if (g_judge.ctx && !load_roots(g_judge.ctx)) {
        SSL_CTX_free(g_judge.ctx);
        g_judge.ctx = NULL;
    }
}

/**
 * Tell whether certificates are those of a host and lead to a root that is trusted, for a process
 * that cannot ask the system. Any thread.
 * @param chain (const Str*) in DER, that of the host first; hostile
 * @param n (size_t)
 * @param host (const char*) name or address
 * @return (bool)
 */
bool net_trusts(const Str* chain, size_t n, const char* host) {
    pthread_once(&tls_once, tls_init_once);
    pthread_once(&g_judge.once, judge_begin);
    return g_judge.ctx && chain_good(SSL_CTX_get_cert_store(g_judge.ctx), chain, n, host);
}

/**
 * Return the SSL_CTX that all connections of a kind share, made on first use.
 * @param n (Net*)
 * @param kind (OfferKind)
 * @return (SSL_CTX*) NULL with ca_error set when there are no roots
 */
static SSL_CTX* context(Net* n, OfferKind kind) {
    if (n->ctx[kind] || n->ca_error)
        return n->ctx[kind];
    if (kind && !context(n, OFFER_WEB))
        return NULL;
    pthread_once(&tls_once, tls_init_once);
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        n->ca_error = "tls: cannot initialize";
        return NULL;
    }
    if (!offer_set(ctx, kind)) {
        SSL_CTX_free(ctx);
        ERR_clear_error();
        n->ca_error = "tls: this build of OpenSSL lacks what we need";
        return NULL;
    }
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION |
                                 SSL_OP_IGNORE_UNEXPECTED_EOF | SSL_OP_LEGACY_SERVER_CONNECT);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER |
                              SSL_MODE_RELEASE_BUFFERS);
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL);
    SSL_CTX_sess_set_new_cb(ctx, on_new_session);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, on_verify);
    if (kind)
        SSL_CTX_set1_cert_store(ctx, SSL_CTX_get_cert_store(n->ctx[OFFER_WEB]));
    else if (!(n->server ? server_roots(n, ctx) : g_trusts || load_roots(ctx))) {
        SSL_CTX_free(ctx);
        n->ca_error = "tls: no trusted CA bundle found on this system";
        return NULL;
    }
    return n->ctx[kind] = ctx;
}

/**
 * Have the shared context ready before the first handshake needs it.
 * @param n (Net*)
 * @return (void)
 */
void conn_tls_prepare(Net* n) { context(n, OFFER_WEB); }

/**
 * Tell whether test mode skips the certificate check of a host.
 * @param h (Str)
 * @return (bool)
 */
static bool test_host(Str h) {
    return host_is_local(h) || str_eq(h, S("web-platform.test")) ||
           str_ends(h, S(".web-platform.test")) || str_eq(h, S("not-web-platform.test")) ||
           str_ends(h, S(".not-web-platform.test"));
}

/**
 * Resume an earlier session with the same host for the same top-level site, if it is not too old:
 * a ticket names the browser to the server as a cookie does.
 * @param c (Conn*)
 * @return (void)
 */
static void resume(Conn* c) {
    Map* all         = &c->net->sessions;
    Buf kb           = {0};
    Str key          = session_key(c, &kb);
    SSL_SESSION* old = map_get(all, key);
    if (!old) {
        buf_free(&kb);
        return;
    }
    bool tls13 = SSL_SESSION_get_protocol_version(old) >= TLS1_3_VERSION;
    bool fresh = time(NULL) - SSL_SESSION_get_time_ex(old) < MAX_SESSION_AGE;
    if (fresh && (tls13 || !c->ech))
        SSL_set_session(c->ssl, old);
    if (tls13 || !fresh) {
        map_del(all, key);
        SSL_SESSION_free(old);
    }
    buf_free(&kb);
}

/**
 * Return the context of all encrypted connections: it knows whom to trust.
 * @param n (Net*)
 * @return (SSL_CTX*) borrowed; NULL when there are no roots
 */
SSL_CTX* net_tls_context(Net* n) { return context(n, OFFER_WS); }

/**
 * Make a session that accepts nobody but a host. Any thread.
 * @param ctx (SSL_CTX*)
 * @param h (Str) name or address
 * @return (SSL*) NULL when it cannot be verified
 */
SSL* net_tls_session(SSL_CTX* ctx, Str h) {
    SSL* s = SSL_new(ctx);
    if (!s)
        return NULL;
    bool ip = host_is_ip(h);
    if (ip && h.p[0] == '[')
        h = str_sub(h, 1, h.n - 1);
    if (!ip && h.n && h.p[h.n - 1] == '.')
        h.n--;
    char* z = str_dupz(h);
    int ok  = 1;
    if (ip)
        ok = X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(s), z);
    else {
        SSL_set_tlsext_host_name(s, z);
        SSL_set_hostflags(s, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS |
                                 X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        ok = SSL_set1_dnsname(s, z);
    }
    free(z);
    if (!ok) {
        SSL_free(s);
        return NULL;
    }
    return s;
}

/**
 * Accept whatever certificate servers on this computer have, for tests: nobody is between them and
 * us.
 * @param n (Net*)
 * @param on (bool)
 * @return (void)
 */
void net_own_certs(Net* n, bool on) { post_cmd(n, (Cmd){.type = CMD_OWN_CERTS, .flag = on}); }

/**
 * [net] Take over the choice.
 * @param n (Net*)
 * @param on (bool)
 * @return (void)
 */
void own_certs_use(Net* n, bool on) {
    n->own_certs = on;
    if (n->wire)
        netwire_own_certs(n);
    else if (!on)
        conns_forget(n);
}

/**
 * Create the TLS session of a connected socket; false with a static error in *err.
 * @param c (Conn*)
 * @param err (const char**)
 * @return (bool)
 */
bool conn_tls_setup(Conn* c, const char** err) {
    SSL_CTX* ctx = context(c->net, c->quic ? OFFER_QUIC : c->g->ws ? OFFER_WS : OFFER_WEB);
    if (!ctx) {
        *err = c->net->ca_error;
        return false;
    }
    SSL* s = c->ssl = net_tls_session(ctx, c->g->host);
    if (!s) {
        *err = "tls: host name cannot be verified";
        return false;
    }
    SSL_set_ex_data(s, ssl_conn_index, c);
    if ((c->net->insecure && test_host(c->g->host)) ||
        (c->net->own_certs && host_is_local(c->g->host)))
        SSL_set_verify(s, SSL_VERIFY_NONE, NULL);
    if (c->g->pins.n)
        SSL_set_verify(s, SSL_VERIFY_PEER, on_pinned);
    offer_connection(c);
    if (!c->g->pins.n)
        resume(c);
    if (c->outer) {
        BIO* through = BIO_new(BIO_f_ssl());
        if (!through) {
            *err = "tls: cannot initialize";
            return false;
        }
        BIO_set_ssl(through, c->outer, BIO_NOCLOSE);
        SSL_set_bio(s, through, through);
    } else if (!c->quic)
        SSL_set_fd(s, c->fd);
    SSL_set_connect_state(s);
    return true;
}

/**
 * Create the TLS session with a proxy, which has to show a certificate for its own name.
 * @param c (Conn*)
 * @return (bool)
 */
bool conn_proxy_tls_setup(Conn* c) {
    SSL_CTX* ctx = net_tls_context(c->net);
    c->outer     = ctx ? net_tls_session(ctx, c->g->proxy->host) : NULL;
    if (!c->outer)
        return false;
    SSL_set_fd(c->outer, c->fd);
    SSL_set_connect_state(c->outer);
    return true;
}

/**
 * Advance the handshake with a proxy.
 * @param c (Conn*)
 * @param err (const char**) why it failed, static
 * @return (int) 1: done, 0: in progress, -1: failed
 */
int conn_proxy_tls_handshake(Conn* c, const char** err) {
    ERR_clear_error();
    os_net_error_clear();
    const int r = SSL_do_handshake(c->outer);
    if (r == 1)
        return 1;
    const int e     = SSL_get_error(c->outer, r);
    const bool wait = ssl_really_blocked();
    if (wait && e == SSL_ERROR_WANT_READ)
        c->rd_ready = false;
    else if (wait && e == SSL_ERROR_WANT_WRITE)
        c->wr_ready = false;
    else {
        *err = SSL_get_verify_result(c->outer) != X509_V_OK ? NET_PROXY_UNTRUSTED : NET_PROXY_GONE;
        ERR_clear_error();
        return -1;
    }
    return 0;
}

/**
 * Note who vouched for a host, in place of what was known.
 * @param n (Net*)
 * @param host (Str)
 * @param cert (const NetCert*)
 * @return (void)
 */
void cert_keep(Net* n, Str host, const NetCert* cert) {
    pthread_mutex_lock(&n->mu);
    NetCert* own = map_get(&n->certs, host);
    if (!own && n->certs.n < MAX_CERTS)
        map_set(&n->certs, host, own = xcalloc(1, sizeof *own));
    if (own)
        *own = *cert;
    pthread_mutex_unlock(&n->mu);
}

/**
 * Keep the issuer and the end of the certificate of a new connection for net_certificate().
 * @param c (Conn*)
 * @return (void)
 */
static void remember_cert(Conn* c) {
    X509* x = SSL_get0_peer_certificate(c->ssl);
    struct tm tm;
    if (!x || !ASN1_TIME_to_tm(X509_get0_notAfter(x), &tm))
        return;
    const X509_NAME* by = X509_get_issuer_name(x);
    int at              = X509_NAME_get_index_by_NID(by, NID_organizationName, -1);
    if (at < 0)
        at = X509_NAME_get_index_by_NID(by, NID_commonName, -1);
    u8* text = NULL;
    int n    = 0;
    if (at >= 0)
        n = ASN1_STRING_to_UTF8(&text, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(by, at)));
    NetCert cert = {.until = (f64)timegm(&tm) * 1000};
    size_t w     = 0;
    for (int i = 0; i < n && w + 1 < sizeof cert.issuer; i++)
        if (text[i] >= ' ' && text[i] != 127)
            cert.issuer[w++] = (char)text[i];
    cert_keep(c->net, c->g->host, &cert);
    OPENSSL_free(text);
}

/**
 * Tell who vouched for a host when it was last connected to, and until when.
 * @param n (Net*)
 * @param host (Str)
 * @param out (NetCert*)
 * @return (bool) false when there was no encrypted connection to it in this run
 */
bool net_certificate(Net* n, Str host, NetCert* out) {
    pthread_mutex_lock(&n->mu);
    const NetCert* cert = map_get(&n->certs, host);
    if (cert)
        *out = *cert;
    pthread_mutex_unlock(&n->mu);
    return cert != NULL;
}

/**
 * Advance the handshake: 1 done, 0 in progress, -1 failed with a message in err.
 * @param c (Conn*)
 * @param err (char*)
 * @param errn (size_t)
 * @return (int)
 */
int conn_tls_handshake(Conn* c, char* err, size_t errn) {
    ERR_clear_error();
    os_net_error_clear();
    int r = SSL_do_handshake(c->ssl);
    if (r == 1) {
        remember_cert(c);
        c->g->ech_retried = false;
        if (!c->small_hello && !c->quic) {
            c->g->large_hello = true;
            c->g->small_hello = false;
        }
        return 1;
    }
    int e     = SSL_get_error(c->ssl, r);
    bool wait = ssl_really_blocked();
    if (wait && e == SSL_ERROR_WANT_READ) {
        c->rd_ready = false;
        return 0;
    }
    if (wait && e == SSL_ERROR_WANT_WRITE) {
        c->wr_ready = false;
        return 0;
    }
    long v          = SSL_get_verify_result(c->ssl);
    unsigned long q = ERR_peek_error();
    if (ERR_GET_REASON(q) == SSL_R_ECH_REQUIRED) {
        c->again = offer_refused(c);
        snprintf(err, errn, "tls: the server refuses its own keys for an encrypted hello");
    } else if (v != X509_V_OK) {
        c->again = !c->quic && issuer_ask(c);
        snprintf(err, errn, "tls: certificate not trusted: %s", X509_verify_cert_error_string(v));
    } else if (q) {
        const char* why = ERR_reason_error_string(q);
        snprintf(err, errn, "tls: handshake failed: %s", why ? why : "protocol error");
    } else if (c->quic)
        snprintf(err, errn, "tls: handshake failed");
    else {
        bool mute = BIO_number_read(SSL_get_rbio(c->ssl)) == 0;

        c->again = mute && !c->small_hello && !c->g->large_hello;
        if (mute)
            c->g->small_hello = c->again;
        snprintf(err, errn, "tls: connection closed during the handshake");
    }
    ERR_clear_error();
    return -1;
}

/**
 * Free stored sessions, so that no server can tell the next connection to be from the same browser.
 * @param n (Net*)
 * @param site (Str) registrable domain, or a host without one; empty for every site
 * @return (void)
 */
void conn_tls_forget(Net* n, Str site) {
    Map kept = {0};
    for (size_t i = 0; i < n->sessions.cap; i++) {
        const MapEnt* e = &n->sessions.ents[i];
        if (e->used && site.n && !conns_of_site(e->key, site))
            map_set(&kept, e->key, e->val);
        else if (e->used)
            SSL_SESSION_free(e->val);
    }
    map_free(&n->sessions);
    n->sessions = kept;
}

/**
 * Free the stored sessions and the shared context.
 * @param n (Net*)
 * @return (void)
 */
void conn_tls_free(Net* n) {
    conn_tls_forget(n, S(""));
    for (int i = 0; i < OFFER_KINDS; i++) {
        SSL_CTX_free(n->ctx[i]);
        n->ctx[i] = NULL;
    }
}
