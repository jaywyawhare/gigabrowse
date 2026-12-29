#include "http.h"
#include "image.h"
#include "openssl/brotli/decode.h"
#include "openssl/hello.h"
#include <openssl/err.h>
#include <openssl/ocsp.h>

/* clang-format off */
static const char suites13[] =
    "TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256";
static const char suites12[] =
    "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
    "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
    "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305:"
    "ECDHE-RSA-AES128-SHA:ECDHE-RSA-AES256-SHA:"
    "AES128-GCM-SHA256:AES256-GCM-SHA384:AES128-SHA:AES256-SHA";
static const char groups[] = "*X25519MLKEM768:*X25519:P-256:P-384";

static const char small_groups[] = "*X25519:X25519MLKEM768:P-256:P-384";
static const char signatures[] =
    "mldsa44:mldsa65:mldsa87:"
    "ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256:rsa_pkcs1_sha256:"
    "ecdsa_secp384r1_sha384:rsa_pss_rsae_sha384:rsa_pkcs1_sha384:"
    "rsa_pss_rsae_sha512:rsa_pkcs1_sha512";
/* clang-format on */

enum { EXT_SCT = 18, EXT_ALPS = 17613, EXT_TRUST_ANCHORS = 51764 };

#define ECH_KEEP_MS 3600e3

/**
 * Unpack a certificate for OpenSSL, which was built for this function of Google's library.
 * @param in_n (size_t)
 * @param in (const uint8_t*)
 * @param out_n (size_t*) the room, then what it took
 * @param out (uint8_t*)
 * @return (BrotliDecoderResult)
 */
BrotliDecoderResult BrotliDecoderDecompress(size_t in_n, const uint8_t* in, size_t* out_n,
                                            uint8_t* out) {
    Buf b   = {0};
    bool ok = brotli_decode(str_n((const char*)in, in_n), &b, *out_n) && b.n && b.n <= *out_n;
    if (ok) {
        memcpy(out, b.p, b.n);
        *out_n = b.n;
    }
    buf_free(&b);
    return ok ? BROTLI_DECODER_RESULT_SUCCESS : BROTLI_DECODER_RESULT_ERROR;
}

/**
 * Give the content of an extension that OpenSSL does not know (SSL_custom_ext_add_cb_ex).
 * @param s (SSL*)
 * @param type (unsigned)
 * @param context (unsigned)
 * @param out (const unsigned char**)
 * @param n (size_t*)
 * @param x (X509*)
 * @param chainidx (size_t)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int add_extension(SSL* s, unsigned type, unsigned context, const unsigned char** out,
                         size_t* n, X509* x, size_t chainidx, int* alert, void* arg) {
    static const u8 none[] = {0, 0}, h2[] = {0, 3, 2, 'h', '2'}, h3[] = {0, 3, 2, 'h', '3'};
    if (type == EXT_TRUST_ANCHORS) {
        *out = none;
        *n   = sizeof none;
    } else if (type == EXT_ALPS) {
        const Conn* c = conn_of(s);
        *out          = c && c->quic ? h3 : h2;
        *n            = sizeof h2;
    }
    return 1;
}

/**
 * Take what the server answers to such an extension (SSL_custom_ext_parse_cb_ex).
 * @param s (SSL*)
 * @param type (unsigned)
 * @param context (unsigned)
 * @param in (const unsigned char*)
 * @param n (size_t)
 * @param x (X509*)
 * @param chainidx (size_t)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int take_extension(SSL* s, unsigned type, unsigned context, const unsigned char* in,
                          size_t n, X509* x, size_t chainidx, int* alert, void* arg) {
    if (type != EXT_ALPS)
        return 1;
    HelloState* st = hello_state(s);
    if (st)
        st->settings = true;
    return st != NULL;
}

/**
 * Refuse a certificate when the answer of its issuer, sent along by the server, says that it was
 * revoked.
 * @param s (SSL*)
 * @param arg (void*)
 * @return (int) 0 refuses
 */
static int check_staple(SSL* s, void* arg) {
    unsigned char* der    = NULL;
    long n                = SSL_get_tlsext_status_ocsp_resp(s, &der);
    const u8* p           = der;
    STACK_OF(X509)* chain = SSL_get0_verified_chain(s);
    if (n <= 0 || !chain || sk_X509_num(chain) < 2)
        return 1;
    OCSP_RESPONSE* r  = d2i_OCSP_RESPONSE(NULL, &p, n);
    OCSP_BASICRESP* b = r ? OCSP_response_get1_basic(r) : NULL;
    OCSP_CERTID* id   = OCSP_cert_to_id(NULL, sk_X509_value(chain, 0), sk_X509_value(chain, 1));
    X509_STORE* store = SSL_CTX_get_cert_store(SSL_get_SSL_CTX(s));
    int status        = V_OCSP_CERTSTATUS_UNKNOWN;
    ASN1_GENERALIZEDTIME *from = NULL, *until = NULL;
    bool revoked = b && id && OCSP_basic_verify(b, chain, store, OCSP_TRUSTOTHER) == 1 &&
                   OCSP_resp_find_status(b, id, &status, NULL, NULL, &from, &until) == 1 &&
                   status == V_OCSP_CERTSTATUS_REVOKED &&
                   OCSP_check_validity(from, until, 300, -1) == 1;
    OCSP_CERTID_free(id);
    OCSP_BASICRESP_free(b);
    OCSP_RESPONSE_free(r);
    ERR_clear_error();
    if (revoked)
        SSL_set_verify_result(s, X509_V_ERR_CERT_REVOKED);
    return !revoked;
}

/**
 * Note that a server has refused an encrypted ClientHello (info callback of OpenSSL).
 * @param s (const SSL*)
 * @param where (int)
 * @param alert (int) level and description
 * @return (void)
 */
static void on_info(const SSL* s, int where, int alert) {
    Conn* c = conn_of(s);
    if (c && where == SSL_CB_WRITE_ALERT && (alert & 0xff) == SSL_AD_ECH_REQUIRED)
        c->ech_refused = true;
}

/**
 * Set what all connections of a kind offer.
 * @param ctx (SSL_CTX*)
 * @param kind (OfferKind)
 * @return (bool) false when this OpenSSL lacks a part of it
 */
bool offer_set(SSL_CTX* ctx, OfferKind kind) {
    static const struct {
        unsigned type, context;
        int without;
    } own[] = {
        {EXT_SCT, SSL_EXT_CLIENT_HELLO | SSL_EXT_TLS1_2_SERVER_HELLO | SSL_EXT_TLS1_3_CERTIFICATE,
         OFFER_QUIC},
        {EXT_ALPS, SSL_EXT_CLIENT_HELLO | SSL_EXT_TLS1_3_ENCRYPTED_EXTENSIONS, OFFER_WS},
        {EXT_TRUST_ANCHORS,
         SSL_EXT_CLIENT_HELLO | SSL_EXT_TLS1_3_ENCRYPTED_EXTENSIONS | SSL_EXT_TLS1_3_CERTIFICATE,
         -1},
    };

    bool ok = SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) &&
              SSL_CTX_set_ciphersuites(ctx, suites13) && SSL_CTX_set_cipher_list(ctx, suites12) &&
              SSL_CTX_set1_groups_list(ctx, groups) && SSL_CTX_set1_sigalgs_list(ctx, signatures) &&
              SSL_CTX_set_tlsext_status_type(ctx, TLSEXT_STATUSTYPE_ocsp) &&
              SSL_CTX_set_tlsext_status_cb(ctx, check_staple);
    for (size_t i = 0; ok && i < ARRAY_LEN(own); i++)
        ok = own[i].without == (int)kind ||
             SSL_CTX_add_custom_ext(ctx, own[i].type, own[i].context, add_extension, NULL, NULL,
                                    take_extension, NULL);
    SSL_CTX_set_info_callback(ctx, on_info);
    SSL_CTX_set_options(ctx, SSL_OP_GREASE | SSL_OP_ECH_GREASE | SSL_OP_NO_ENCRYPT_THEN_MAC);
    return ok;
}

/**
 * Read the keys for an encrypted ClientHello out of the DNS record of a server.
 * @param list (Str) ECHConfigList
 * @return (OSSL_ECHSTORE*) NULL when there is none that we can use
 */
static OSSL_ECHSTORE* read_keys(Str list) {
    BIO* in           = list.n ? BIO_new_mem_buf(list.p, (int)list.n) : NULL;
    OSSL_ECHSTORE* es = in ? OSSL_ECHSTORE_new(NULL, NULL) : NULL;
    int n             = 0;
    if (es && (OSSL_ECHSTORE_read_echconfiglist(es, in) != 1 ||
               OSSL_ECHSTORE_num_entries(es, &n) != 1 || !n)) {
        OSSL_ECHSTORE_free(es);
        es = NULL;
    }
    BIO_free(in);
    ERR_clear_error();
    return es;
}

/**
 * Set what a connection for HTTP/3 offers.
 * @param s (SSL*)
 * @return (void)
 */
static void offer_quic(SSL* s) {
    static const u8 h3[]    = "\x02h3";
    static const char sig[] = "ecdsa_secp256r1_sha256:rsa_pss_rsae_sha256:rsa_pkcs1_sha256:"
                              "ecdsa_secp384r1_sha384:rsa_pss_rsae_sha384:rsa_pkcs1_sha384:"
                              "rsa_pss_rsae_sha512:rsa_pkcs1_sha512:rsa_pkcs1_sha1";
    SSL_set_min_proto_version(s, TLS1_3_VERSION);
    SSL_set_alpn_protos(s, h3, sizeof h3 - 1);
    SSL_set1_sigalgs_list(s, sig);
    SSL_set_tlsext_status_type(s, -1);
    SSL_set_options(s, SSL_OP_NO_EXTENDED_MASTER_SECRET);
    SSL_set_session_ticket_ext(s, NULL, 0);
    SSL_clear_options(s, SSL_OP_GREASE);
}

/**
 * Set what one connection offers besides: protocols, groups, and its hello inside another one when
 * the server has keys for that.
 * @param c (Conn*)
 * @return (void)
 */
void offer_connection(Conn* c) {
    static const u8 h2[] = "\x02h2\x08http/1.1", h1[] = "\x08http/1.1";
    Group* g = c->g;
    if (c->quic)
        offer_quic(c->ssl);
    else if (g->ws)
        SSL_set_alpn_protos(c->ssl, h1, sizeof h1 - 1);
    else
        SSL_set_alpn_protos(c->ssl, h2, sizeof h2 - 1);
    c->small_hello = g->small_hello && !c->quic;
    if (c->small_hello)
        SSL_set1_groups_list(c->ssl, small_groups);
    if (g->ech && now_ms() >= g->ech_until) {
        OSSL_ECHSTORE_free(g->ech);
        g->ech = NULL;
    }
    c->ech_round = g->ech_round;
    if (now_ms() < g->ech_off_until)
        return;
    Str keys          = dns_ech(c->net, c);
    OSSL_ECHSTORE* es = g->ech ? g->ech : read_keys(keys);
    c->ech            = es && SSL_set1_echstore(c->ssl, es) == 1;
    if (es != g->ech)
        OSSL_ECHSTORE_free(es);
}

/**
 * Learn from a server that could not open the encrypted ClientHello.
 * @param c (Conn*)
 * @return (bool) false when it is not worth another try
 */
bool offer_refused(Conn* c) {
    Group* g = c->g;
    if (!c->ech || !c->ech_refused)
        return false;
    if (c->ech_round != g->ech_round)
        return true;
    if (g->ech_retried) {
        if (g->ech)
            offer_forget(g);
        return false;
    }
    OSSL_ECHSTORE_free(g->ech);
    unsigned char* list = NULL;
    size_t n            = 0;
    SSL_ech_get1_retry_config(c->ssl, &list, &n);
    g->ech = read_keys(str_n((const char*)list, n));
    OPENSSL_free(list);
    g->ech_until = now_ms() + ECH_KEEP_MS;
    if (!g->ech)
        g->ech_off_until = g->ech_until;
    g->ech_retried = true;
    g->ech_round++;
    return true;
}

/**
 * Forget what a server said about its keys; those in the DNS count again.
 * @param g (Group*)
 * @return (void)
 */
void offer_forget(Group* g) {
    OSSL_ECHSTORE_free(g->ech);
    g->ech           = NULL;
    g->ech_off_until = 0;
    g->ech_round++;
}
