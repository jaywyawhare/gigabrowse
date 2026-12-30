#include "apart.h"
#include "http_server.h"
#include <openssl/x509v3.h>

static Buf g_given;
static atomic_int g_asked;
static atomic_size_t g_longest;

/**
 * Remember the longest chain that is up for judgement, and trust none (net_trust_elsewhere).
 * @param chain (const Str*)
 * @param n (size_t)
 * @param host (const char*)
 * @return (bool) false
 */
static bool judge(const Str* chain, size_t n, const char* host) {
    if (n > atomic_load(&g_longest))
        atomic_store(&g_longest, n);
    return false;
}

/**
 * Tell whether Wine asks, not we: it does so once, although trust_ask in os_win.c forbids it.
 * @param r (const SReq*)
 * @return (bool)
 */
static bool wine_asks(const SReq* r) {
#ifdef _WIN32
    return str_starts(headers_get(&r->h.h, S("Accept")), S("application/x-x509-ca-cert"));
#else
    return false;
#endif
}

/**
 * Give the certificate to whoever asks.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_issuer(Peer* p) {
    Buf carry = {0}, o = {0};
    SReq r;
    if (peer_request(p, &r, &carry)) {
        atomic_fetch_add(&g_asked, !wine_asks(&r));
        buf_printf(&o, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                   g_given.n);
        buf_puts(&o, buf_str(&g_given));
        peer_write(p, buf_str(&o));
        sreq_free(&r);
    }
    buf_free(&o);
    buf_free(&carry);
}

/**
 * Make a certificate that may sign others and is signed by another one.
 * @param name (const char*)
 * @param by (const Cert*)
 * @return (Cert)
 */
static Cert make_link(const char* name, const Cert* by) {
    Cert c = make_cert(name, NULL, NULL, -3600, 3600);
    X509_set_issuer_name(c.x, X509_get_subject_name(by->x));
    X509_sign(c.x, by->key, EVP_sha256());
    return c;
}

/**
 * Take from a certificate that it is one of an authority; that it may sign others stays.
 * @param x (X509*)
 * @param by (const Cert*) who signs it again
 * @return (void)
 */
static void drop_constraints(X509* x, const Cert* by) {
    X509_EXTENSION_free(X509_delete_ext(x, X509_get_ext_by_NID(x, NID_basic_constraints, -1)));
    X509_sign(x, by->key, EVP_sha256());
}

typedef struct Case {
    const char* host;
    bool names;
    bool rubbish;
    bool strange;
    bool legacy;
    int asked;
    bool fine;
} Case;

/**
 * Visit a server twice, on two connections.
 * @param t (const Case*)
 * @param root (const Cert*)
 * @param other (const Cert*)
 * @param issuers (const Srv*)
 * @return (void)
 */
static void visit(const Case* t, const Cert* root, const Cert* other, const Srv* issuers) {
    char where[100];
    u8* der   = NULL;
    Srv s     = {0};
    Cert link = make_link("link", t->strange ? other : root);
    Cert leaf = make_cert("leaf", t->host, &link, -3600, 3600);
    if (t->legacy)
        drop_constraints(link.x, t->strange ? other : root);
    const int n = i2d_X509(link.x, &der);
    snprintf(where, sizeof where, "caIssuers;URI:http://localhost:%d/link.cer", issuers->port);
    if (t->names)
        add_ext(leaf.x, link.x, NID_info_access, where);
    X509_sign(leaf.x, link.key, EVP_sha256());
    g_given.n = 0;
    buf_puts(&g_given, t->rubbish ? S("no certificate") : str_n((char*)der, (size_t)n));
    atomic_store(&g_asked, 0);
    SSL_CTX* ctx = srv_ctx(&leaf, NULL);
    srv_start(&s, serve_http, ctx);
    Net* net = net_new(&(NetConfig){0});
    for (int i = 0; i < 2; i++) {
        Res r =
            get(net,
                (NetFetch){.method = S("GET"),
                           .url = U("https://localhost:%d/resp?body=in&h=Connection:close", s.port),
                           .cache = CACHE_NO_STORE,
                           .mode  = MODE_NAVIGATE});
        if (t->fine) {
            CHECK_STR(str_c(r.err), S(""));
            CHECK_STR(buf_str(&r.body), S("in"));
        } else
            CHECK(str_starts(str_c(r.err), S("tls: certificate not trusted")));
        CHECK(atomic_load(&g_asked) == (t->fine ? t->asked : t->asked * (i + 1)));
        res_free(&r);
    }
    net_free(net);
    srv_stop(&s);
    SSL_CTX_free(ctx);
    OPENSSL_free(der);
    cert_free(&leaf);
    cert_free(&link);
}

/**
 * Tell which address the certificates of a server name for the issuer that they lack.
 * @param certs (X509* const*) that of the server first
 * @param n (size_t)
 * @param host (const char*)
 * @return (bool) true: that of the last one in the chain
 */
static bool names_issuer(X509* const* certs, size_t n, const char* host) {
    Str chain[4];
    Buf url = {0};
    for (size_t i = 0; i < n; i++) {
        u8* der       = NULL;
        const int len = i2d_X509(certs[i], &der);
        chain[i]      = str_n((char*)der, (size_t)len);
    }
    const bool found = issuer_named(chain, n, host, &url);
    for (size_t i = 0; i < n; i++)
        OPENSSL_free((void*)chain[i].p);
    buf_free(&url);
    return found;
}

/**
 * Check which chains name an address; a lone certificate is taken at its word.
 * @param root (const Cert*)
 * @param other (const Cert*)
 * @return (void)
 */
static void test_chains(const Cert* root, const Cert* other) {
    const char* aia = "caIssuers;URI:http://issuer.test/c";
    Cert mid        = make_link("mid", root);
    Cert twin       = make_link("mid", root);
    Cert leaf       = make_cert("leaf", "DNS:site.test", &mid, -3600, 3600);
    add_ext(mid.x, root->x, NID_info_access, aia);
    X509_sign(mid.x, root->key, EVP_sha256());
    add_ext(leaf.x, mid.x, NID_info_access, aia);
    X509_sign(leaf.x, mid.key, EVP_sha256());
    CHECK(names_issuer((X509*[]){leaf.x}, 1, "site.test"));
    CHECK(names_issuer((X509*[]){leaf.x}, 1, "site.test."));
    CHECK(names_issuer((X509*[]){leaf.x}, 1, "SITE.test."));
    CHECK(!names_issuer((X509*[]){leaf.x}, 1, "other.test."));
    CHECK(!names_issuer((X509*[]){leaf.x}, 1, "site.test.."));
    CHECK(names_issuer((X509*[]){leaf.x, twin.x, mid.x}, 3, "site.test"));
    CHECK(!names_issuer((X509*[]){leaf.x, twin.x}, 2, "site.test"));
    X509_sign(leaf.x, other->key, EVP_sha256());
    CHECK(names_issuer((X509*[]){leaf.x}, 1, "site.test"));
    CHECK(!names_issuer((X509*[]){leaf.x, mid.x}, 2, "site.test"));
    X509_sign(leaf.x, mid.key, EVP_sha256());
    drop_constraints(mid.x, root);
    CHECK(X509_check_ca(mid.x) > 1);
    CHECK(!names_issuer((X509*[]){leaf.x, mid.x}, 2, "site.test"));
    cert_free(&leaf);
    cert_free(&twin);
    cert_free(&mid);
}

/**
 * Check what is fetched and then kept: no roots are loaded once there is a judge, so what is kept
 * is judged along with what the server sent. Only for connections in this process.
 * @param root (const Cert*)
 * @param other (const Cert*)
 * @param issuers (const Srv*)
 * @return (void)
 */
static void test_kept(const Cert* root, const Cert* other, const Srv* issuers) {
    static const Case signer = {"DNS:localhost", true, false, true, false, 1, false};
    static const Case legacy = {"DNS:localhost", true, false, false, true, 1, false};
    net_trust_elsewhere(judge);
    atomic_store(&g_longest, 0);
    visit(&signer, root, other, issuers);
    CHECK(atomic_load(&g_longest) == 2);
    atomic_store(&g_longest, 0);
    visit(&legacy, root, other, issuers);
    CHECK(atomic_load(&g_longest) == 1);
    net_trust_elsewhere(NULL);
}

/**
 * Trust one root and visit servers of all kinds.
 * @return (int)
 */
int main(void) {
    static const Case cases[] = {{"DNS:localhost", true, false, false, false, 1, true},
                                 {"DNS:localhost", true, true, false, false, 1, false},
                                 {"DNS:localhost", true, false, true, false, 1, false},
                                 {"DNS:localhost", false, false, false, false, 0, false},
                                 {"DNS:elsewhere.test", true, false, false, false, 1, false}};
    char path[256];
    Srv issuers = {0};
    apart_begin();
    Cert root  = make_cert("root", NULL, NULL, -3600, 3600);
    Cert other = make_cert("other root", NULL, NULL, -3600, 3600);
    snprintf(path, sizeof path, "%s/root.pem", temp_dir());
    FILE* f = fopen(path, "w");
    PEM_write_X509(f, root.x);
    fclose(f);
    setenv("SSL_CERT_FILE", path, 1);
    test_chains(&root, &other);
    srv_start(&issuers, serve_issuer, NULL);
    for (size_t i = 0; i < ARRAY_LEN(cases); i++)
        visit(&cases[i], &root, &other, &issuers);
    if (!is_apart())
        test_kept(&root, &other, &issuers);
    srv_stop(&issuers);
    remove(path);
    buf_free(&g_given);
    cert_free(&root);
    cert_free(&other);
    SRV_CHECKS();
    TEST_DONE();
}
