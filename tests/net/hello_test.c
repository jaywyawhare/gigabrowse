#include "apart.h"
#include "../../src/net/internal.h"
#include "http_server.h"
#include "../scratch.h"
#include <openssl/ech.h>
#include <openssl/hpke.h>
#include <openssl/sha.h>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <unistd.h>
#endif

#define JA4 "t13d1517h2_8daaf6152771_cb7bf5808d99"

enum {
    MAX_HELLOS             = 200,
    MAX_EXT                = 32,
    T_HELLO                = 1,
    T_ENCRYPTED_EXTENSIONS = 8,
    T_FINISHED             = 20,
    T_COMPRESSED_CERT      = 25,

    EXT_SNI        = 0,
    EXT_GROUPS     = 10,
    EXT_SIGNATURES = 13,
    EXT_ALPN       = 16,
    EXT_PSK        = 41,
    EXT_EARLY_DATA = 42,
    EXT_VERSIONS   = 43,
    EXT_KEY_SHARE  = 51,
    EXT_ALPS       = 17613,
    EXT_ECH        = 65037
};

typedef struct Ext {
    u32 type;
    Str data;
} Ext;

typedef struct Hello {
    Buf raw;
    Str random, session, suites;
    Ext ext[MAX_EXT];
    size_t n;
} Hello;

static pthread_mutex_t seen_mu = PTHREAD_MUTEX_INITIALIZER;
static Hello seen[MAX_HELLOS];
static size_t nseen;
static atomic_int compressed_seen, resumed_seen;
static int settings_sent;

/**
 * Take a number of w bytes off the front of s.
 * @param s (Str*)
 * @param w (int)
 * @return (u32)
 */
static u32 num(Str* s, int w) {
    u32 v = 0;
    for (; w--; *s = str_sub(*s, 1, s->n))
        v = v << 8 | (s->n ? (u8)s->p[0] : 0);
    return v;
}

/**
 * Take a string with a length of w bytes in front off s.
 * @param s (Str*)
 * @param w (int)
 * @return (Str)
 */
static Str vec(Str* s, int w) {
    size_t n = num(s, w);
    Str v    = str_sub(*s, 0, MIN(n, s->n));
    SCHECK(v.n == n);
    *s = str_sub(*s, v.n, s->n);
    return v;
}

/**
 * Tell whether a number is one of those that stand for nothing (RFC 8701).
 * @param v (u32)
 * @return (bool)
 */
static bool is_grease(u32 v) { return (v & 0x0f0f) == 0x0a0a && v >> 8 == (v & 0xff); }

/**
 * Parse the ClientHello in h->raw, a handshake message.
 * @param h (Hello*)
 * @return (void)
 */
static void parse_hello(Hello* h) {
    Str s = buf_str(&h->raw);
    SCHECK(num(&s, 1) == T_HELLO);
    SCHECK(num(&s, 3) == s.n);
    SCHECK(num(&s, 2) == TLS1_2_VERSION);
    h->random  = str_sub(s, 0, 32);
    s          = str_sub(s, 32, s.n);
    h->session = vec(&s, 1);
    h->suites  = vec(&s, 2);
    SCHECK(str_eq(vec(&s, 1), S("\0")));
    Str all = vec(&s, 2);
    SCHECK(!s.n);
    for (h->n = 0; all.n && h->n < MAX_EXT; h->n++) {
        h->ext[h->n].type = num(&all, 2);
        h->ext[h->n].data = vec(&all, 2);
    }
    SCHECK(!all.n);
}

/**
 * Note the messages of handshakes on the side of the server (SSL_CTX_set_msg_callback).
 * @param out (int)
 * @param version (int)
 * @param type (int)
 * @param b (const void*)
 * @param n (size_t)
 * @param s (SSL*)
 * @param arg (void*)
 * @return (void)
 */
static void watch(int out, int version, int type, const void* b, size_t n, SSL* s, void* arg) {
    const u8* p = b;
    if (type != SSL3_RT_HANDSHAKE || !n)
        return;
    if (out && p[0] == T_COMPRESSED_CERT)
        atomic_fetch_add(&compressed_seen, 1);
    if (out || p[0] != T_HELLO)
        return;
    pthread_mutex_lock(&seen_mu);
    if (nseen < MAX_HELLOS) {
        buf_put(&seen[nseen].raw, b, n);
        parse_hello(&seen[nseen++]);
    }
    pthread_mutex_unlock(&seen_mu);
}

/**
 * Serve HTTP/1.1, counting resumed sessions.
 * @param p (Peer*)
 * @return (void)
 */
static void serve(Peer* p) {
    if (SSL_session_reused(p->ssl))
        atomic_fetch_add(&resumed_seen, 1);
    serve_http(p);
}

/**
 * Forget the hellos noted so far.
 * @return (void)
 */
static void forget(void) {
    for (size_t i = 0; i < nseen; i++) {
        buf_free(&seen[i].raw);
        seen[i] = (Hello){0};
    }
    nseen = 0;
}

/**
 * Make a server that takes notes.
 * @param c (const Cert*)
 * @return (SSL_CTX*)
 */
static SSL_CTX* watched_ctx(const Cert* c) {
    SSL_CTX* x = srv_ctx(c, NULL);
    SSL_CTX_set_msg_callback(x, watch);
    return x;
}

/**
 * Return an extension of a hello; NULL when it has none of that type.
 * @param h (const Hello*)
 * @param type (u32)
 * @return (const Ext*)
 */
static const Ext* find(const Hello* h, u32 type) {
    for (size_t i = 0; i < h->n; i++)
        if (h->ext[i].type == type)
            return &h->ext[i];
    return NULL;
}

/**
 * Load a script of a page of a site from the server, on a connection of its own.
 * @param n (Net*)
 * @param s (const Srv*)
 * @param site (int)
 * @return (void)
 */
static void load(Net* n, const Srv* s, int site) {
    NetFetch f = {.url    = U("https://localhost:%d/resp?id=x&body=ok&h=Connection:close", s->port),
                  .origin = U("https://site%d.test", site),
                  .top_origin = U("https://site%d.test", site),
                  .mode       = MODE_NO_CORS,
                  .cred       = CRED_INCLUDE,
                  .dest       = S("script"),
                  .cache      = CACHE_NO_STORE};
    Res r      = get(n, f);
    CHECK_STR(buf_str(&r.body), S("ok"));
    if (r.err[0])
        fprintf(stderr, "error: %s\n", r.err);
    res_free(&r);
}

/**
 * Append the first six bytes of the SHA-256 of s in hexadecimal, as JA4 has them.
 * @param o (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void put_hash(Buf* o, Str s) {
    u8 d[SHA256_DIGEST_LENGTH];
    SHA256((const u8*)s.p, s.n, d);
    for (int i = 0; i < 6; i++)
        buf_printf(o, "%02x", d[i]);
}

/**
 * Compare two numbers (qsort).
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_number(const void* a, const void* b) {
    u32 x = *(const u32*)a, y = *(const u32*)b;
    return (x > y) - (x < y);
}

/**
 * Append numbers as a list in hexadecimal, sorted if asked for.
 * @param o (Buf*)
 * @param v (u32*)
 * @param n (size_t)
 * @param sorted (bool)
 * @return (void)
 */
static void put_list(Buf* o, u32* v, size_t n, bool sorted) {
    if (sorted)
        qsort(v, n, sizeof *v, by_number);
    for (size_t i = 0; i < n; i++)
        buf_printf(o, "%s%04x", i ? "," : "", v[i]);
}

/**
 * Compute the JA4 of a hello, see github.com/FoxIO-LLC/ja4.
 * @param h (const Hello*)
 * @param out (Buf*)
 * @return (void)
 */
static void ja4(const Hello* h, Buf* out) {
    u32 v[64];
    size_t n = 0, all = 0;
    Buf suites = {0}, rest = {0};
    for (Str s = h->suites; s.n && n < 64;) {
        u32 one = num(&s, 2);
        if (!is_grease(one))
            v[n++] = one;
    }
    put_list(&suites, v, n, true);
    size_t nsuites = n;
    for (size_t i = n = 0; i < h->n; i++) {
        u32 type = h->ext[i].type;
        all += !is_grease(type);
        if (!is_grease(type) && type != EXT_SNI && type != EXT_ALPN)
            v[n++] = type;
    }
    put_list(&rest, v, n, true);
    buf_putc(&rest, '_');
    Str s = find(h, EXT_SIGNATURES)->data;
    n     = 0;
    for (num(&s, 2); s.n && n < 64;) {
        u32 one = num(&s, 2);
        if (!is_grease(one))
            v[n++] = one;
    }
    put_list(&rest, v, n, false);
    buf_printf(out, "t13d%02zu%02zuh2_", nsuites, all);
    put_hash(out, buf_str(&suites));
    buf_putc(out, '_');
    put_hash(out, buf_str(&rest));
    buf_free(&suites);
    buf_free(&rest);
}

/**
 * Check one hello by itself: GREASE where browsers have it, nothing that was not agreed on.
 * @param h (const Hello*)
 * @return (void)
 */
static void check_form(const Hello* h) {
    Buf id = {0};
    ja4(h, &id);
    CHECK_STR(buf_str(&id), S(JA4));
    buf_free(&id);
    Str suites = h->suites, groups = find(h, EXT_GROUPS)->data;
    Str signatures = find(h, EXT_SIGNATURES)->data, versions = find(h, EXT_VERSIONS)->data;
    Str shares = find(h, EXT_KEY_SHARE)->data;
    CHECK(is_grease(num(&suites, 2)));
    num(&groups, 2);
    CHECK(is_grease(num(&groups, 2)));
    num(&signatures, 2);
    CHECK(is_grease(num(&signatures, 2)));
    num(&versions, 1);
    CHECK(is_grease(num(&versions, 2)));
    CHECK_STR(versions, S("\x03\x04\x03\x03"));
    num(&shares, 2);
    CHECK(is_grease(num(&shares, 2)));
    CHECK(is_grease(h->ext[0].type) && !h->ext[0].data.n);
    CHECK(is_grease(h->ext[h->n - 1].type) && str_eq(h->ext[h->n - 1].data, S("\0")));
    CHECK(h->ext[0].type != h->ext[h->n - 1].type);
    CHECK(!find(h, EXT_PSK) && !find(h, EXT_EARLY_DATA));
    CHECK(h->session.n == 32);
}

/**
 * Check that two hellos differ in nothing but their random parts.
 * @param a (const Hello*)
 * @param b (const Hello*)
 * @return (void)
 */
static void check_same(const Hello* a, const Hello* b) {
    CHECK(!str_eq(a->random, b->random) && !str_eq(a->session, b->session));
    CHECK_STR(str_sub(a->suites, 2, a->suites.n), str_sub(b->suites, 2, b->suites.n));
    CHECK(a->n == b->n);
    for (size_t i = 0; i < a->n; i++) {
        u32 type = a->ext[i].type;
        if (is_grease(type))
            continue;
        const Ext* other = find(b, type);
        CHECK(other != NULL);
        if (!other)
            continue;
        Str x = a->ext[i].data, y = other->data;
        if (type == EXT_KEY_SHARE || type == EXT_ECH) {
            CHECK(!str_eq(x, y));
            CHECK(type == EXT_ECH || x.n == y.n);
            continue;
        }
        size_t skip = 0;
        if (type == EXT_GROUPS || type == EXT_SIGNATURES)
            skip = 4;
        else if (type == EXT_VERSIONS)
            skip = 3;
        CHECK_STR(str_sub(x, skip, x.n), str_sub(y, skip, y.n));
    }
}

/**
 * Tell whether two hellos have their extensions in the same order.
 * @param a (const Hello*)
 * @param b (const Hello*)
 * @return (bool)
 */
static bool same_order(const Hello* a, const Hello* b) {
    if (a->n != b->n)
        return false;
    for (size_t i = 0; i < a->n; i++)
        if (a->ext[i].type != b->ext[i].type && !is_grease(a->ext[i].type))
            return false;
    return true;
}

/**
 * Check that a hello has nothing in it that names the user, the profile or the machine.
 * @param h (const Hello*)
 * @param profile (const char*)
 * @return (void)
 */
static void check_nameless(const Hello* h, const char* profile) {
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    const char* names[] = {
        host,      getenv("USER"), getenv("USERNAME"), getenv("HOME"), strrchr(profile, '/') + 1,
        "Mozilla", "secret"};
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        if (names[i] && strlen(names[i]) > 2)
            CHECK(str_find(buf_str(&h->raw), str_c(names[i])) < 0);
}

/**
 * Compare many connections of two profiles.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_crowd(const Cert* cert) {
    enum { EACH = 24, ALL = 2 * EACH };

    SSL_CTX* ctx = watched_ctx(cert);
    Srv s;
    srv_start(&s, serve, ctx);
    char dir[2][200];
    for (int k = 0; k < 2; k++) {
        snprintf(dir[k], sizeof dir[k], "%s", temp_dir());
        Net* n = net_new(&(NetConfig){.profile_dir        = dir[k],
                                      .user_agent         = k ? "Mozilla/5.0 Other" : NULL,
                                      .insecure_test_mode = true,
                                      .gpc                = k});
        Url u;
        CHECK(url_parse(U("https://localhost:%d/", s.port), NULL, &u));
        cookies_set(n, &u, S("secret=secret; Max-Age=9999"), false);
        url_free(&u);
        for (int i = 0; i < EACH; i++)
            load(n, &s, i);
        net_free(n);
    }
    srv_stop(&s);
    CHECK(nseen == ALL && !atomic_load(&resumed_seen));
    size_t repeats = 0, places[MAX_EXT] = {0};
    for (size_t i = 0; i < nseen; i++) {
        check_form(&seen[i]);
        check_nameless(&seen[i], dir[i / EACH]);
        for (size_t j = 0; j < i; j++) {
            check_same(&seen[i], &seen[j]);
            repeats += same_order(&seen[i], &seen[j]);
        }
        for (size_t j = 1; j + 1 < seen[i].n; j++)
            places[j] += seen[i].ext[j].type == EXT_SNI;
    }
    CHECK(!repeats);
    for (size_t j = 0; j < MAX_EXT; j++)
        CHECK(places[j] < ALL / 3);
    forget();
    SSL_CTX_free(ctx);
}

/**
 * Check that a server which wants another key share sees the same browser a second time.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_retry_request(const Cert* cert) {
    SSL_CTX* ctx = watched_ctx(cert);
    Srv s;
    SSL_CTX_set1_groups_list(ctx, "P-384");
    srv_start(&s, serve, ctx);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    load(n, &s, 1);
    net_free(n);
    srv_stop(&s);
    CHECK(nseen == 2);
    if (nseen == 2) {
        CHECK(same_order(&seen[0], &seen[1]));
        CHECK_STR(seen[0].random, seen[1].random);
        CHECK_STR(find(&seen[0], EXT_ECH)->data, find(&seen[1], EXT_ECH)->data);
        CHECK_STR(find(&seen[0], EXT_GROUPS)->data, find(&seen[1], EXT_GROUPS)->data);
        CHECK(find(&seen[1], EXT_KEY_SHARE)->data.n == 2 + 4 + 97);
    }
    forget();
    SSL_CTX_free(ctx);
}

/**
 * Check that a session is taken up again within a site only, and not after the cookies are gone.
 * @param cert (const Cert*)
 * @param version (int)
 * @return (void)
 */
static void test_sessions(const Cert* cert, int version) {
    SSL_CTX* ctx = watched_ctx(cert);
    Srv s;
    SSL_CTX_set_min_proto_version(ctx, version);
    SSL_CTX_set_max_proto_version(ctx, version);
    srv_start(&s, serve, ctx);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    atomic_store(&resumed_seen, 0);
    load(n, &s, 1);
    CHECK(atomic_load(&resumed_seen) == 0);
    load(n, &s, 1);
    CHECK(atomic_load(&resumed_seen) == 1);
    load(n, &s, 2);
    CHECK(atomic_load(&resumed_seen) == 1);
    net_clear_data(n, true, false);
    load(n, &s, 1);
    load(n, &s, 2);
    CHECK(atomic_load(&resumed_seen) == 1);
    CHECK(nseen == 5);
    if (nseen == 5 && version == TLS1_3_VERSION) {
        for (int i = 0; i < 5; i++) {
            CHECK((find(&seen[i], EXT_PSK) != NULL) == (i == 1));
            CHECK(!find(&seen[i], EXT_EARLY_DATA));
        }
        CHECK(seen[1].ext[seen[1].n - 1].type == EXT_PSK);
    }
    load(n, &s, 1);
    CHECK(atomic_load(&resumed_seen) == 2);
    u64 bytes = 0;
    net_site_cookies(n, S("site1.test"), false, &bytes);
    load(n, &s, 1);
    CHECK(atomic_load(&resumed_seen) == 3);
    net_site_cookies(n, S("site1.test"), true, &bytes);
    load(n, &s, 1);
    CHECK(atomic_load(&resumed_seen) == 3);
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
}

/**
 * Send settings with the EncryptedExtensions (SSL_custom_ext_add_cb_ex).
 * @param s (SSL*)
 * @param type (unsigned)
 * @param context (unsigned)
 * @param out (const unsigned char**)
 * @param n (size_t*)
 * @param x (X509*)
 * @param chain (size_t)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int add_settings(SSL* s, unsigned type, unsigned context, const unsigned char** out,
                        size_t* n, X509* x, size_t chain, int* alert, void* arg) {
    *out = (const u8*)"\0\0\6\4\0\0\0\0\0\0\1\0\1\0\0";
    *n   = 15;
    return 1;
}

/**
 * Note our answer to the settings of a server, which has to come before the Finished
 * (SSL_set_msg_callback).
 * @param out (int)
 * @param version (int)
 * @param type (int)
 * @param b (const void*)
 * @param n (size_t)
 * @param s (SSL*)
 * @param arg (void*)
 * @return (void)
 */
static void watch_own(int out, int version, int type, const void* b, size_t n, SSL* s, void* arg) {
    static bool finished;
    const u8* p = b;
    if (!out || type != SSL3_RT_HANDSHAKE || !n)
        return;
    if (p[0] == T_HELLO)
        finished = false;
    finished |= p[0] == T_FINISHED;
    if (p[0] == T_ENCRYPTED_EXTENSIONS) {
        CHECK(!finished);
        CHECK_STR(str_n(b, n), S("\x08\0\0\x06\0\x04\x44\xcd\0\0"));
        settings_sent++;
    }
}

/**
 * Connect to a server of a group and make the TLS session the way the network module does.
 * @param n (Net*)
 * @param g (Group*)
 * @param c (Conn*)
 * @return (void)
 */
static void dial(Net* n, Group* g, Conn* c) {
    int error;
    OsAddr a        = {.ip = {127, 0, 0, 1}, .port = (u16)g->port};
    const char* why = NULL;
    *c              = (Conn){.net = n, .g = g, .fd = os_connect(&a, &error)};
    CHECK(c->fd >= 0 && os_sock_wait(c->fd, true, 5000));
    CHECK(conn_tls_setup(c, &why));
    SSL_set_msg_callback(c->ssl, watch_own);
}

/**
 * Shake hands, load something and hang up.
 * @param c (Conn*)
 * @return (bool)
 */
static bool talk(Conn* c) {
    char err[200] = "", reply[200];
    int r;
    while (!(r = conn_tls_handshake(c, err, sizeof err)))
        os_sleep(1);
    bool ok = r == 1;
    if (ok) {
        Str q =
            S("GET /resp?id=e&body=ok HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        ok = SSL_write(c->ssl, q.p, (int)q.n) > 0;
        while ((r = SSL_read(c->ssl, reply, sizeof reply)) <= 0 &&
               SSL_get_error(c->ssl, r) == SSL_ERROR_WANT_READ &&
               os_sock_wait(c->fd, false, 5000)) {
        }
        ok = ok && r > 0;
    }
    SSL_free(c->ssl);
    os_sock_close(c->fd);
    return ok;
}

/**
 * Do both, with keys at hand.
 * @param n (Net*)
 * @param g (Group*)
 * @param again (bool*) whether it would try once more
 * @return (bool)
 */
static bool shake(Net* n, Group* g, bool* again) {
    Conn c;
    dial(n, g, &c);
    bool ok = talk(&c);
    *again  = c.again;
    return ok;
}

/**
 * Check that a server with ALPS gets its answer before the Finished.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_settings(const Cert* cert) {
    SSL_CTX* ctx = watched_ctx(cert);
    Srv s;
    SSL_CTX_add_custom_ext(ctx, EXT_ALPS,
                           SSL_EXT_CLIENT_HELLO | SSL_EXT_TLS1_3_ENCRYPTED_EXTENSIONS, add_settings,
                           NULL, NULL, NULL, NULL);
    srv_start(&s, serve, ctx);
    Net* n  = net_new(&(NetConfig){.insecure_test_mode = true});
    Group g = {.key = S("k"), .host = S("localhost"), .port = s.port, .tls = true};
    bool again;
    CHECK(!shake(n, &g, &again));
    CHECK(settings_sent == 1);
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
}

typedef enum { SOUND, TOO_SHORT, TOO_LONG, HUGE_SIZE, CUT, GARBAGE, DAMAGES } Damage;

/**
 * Check that a certificate packed with Brotli is unpacked, and a damaged one refused.
 * @param cert (const Cert*)
 * @param how (Damage)
 * @return (void)
 */
static void test_compressed(const Cert* cert, Damage how) {
    u8* der    = NULL;
    size_t len = (size_t)i2d_X509(cert->x, &der), all = len + 9;
    Buf m = {0}, z = {0};
    buf_putc(&m, 0);
    for (int k = 0; k < 2; k++) {
        size_t v = k ? len : len + 5;
        buf_putc(&m, (char)(v >> 16));
        buf_putc(&m, (char)(v >> 8));
        buf_putc(&m, (char)v);
    }
    buf_put(&m, (char*)der, len);
    buf_put(&m, "\0\0", 2);
    CHECK(m.n == all);
    u32 bits = (u32)(m.n - 1) << 4 | 1u << 20;
    for (int i = 0; i < 3; i++)
        buf_putc(&z, (char)(bits >> 8 * i));
    buf_puts(&z, buf_str(&m));
    buf_putc(&z, 3);
    SSL_CTX* ctx = watched_ctx(cert);
    size_t size  = m.n;
    if (how == TOO_SHORT || how == TOO_LONG)
        size += how == TOO_LONG ? 1 : (size_t)-1;
    if (how == HUGE_SIZE)
        size = 0xffffff;
    if (how == CUT)
        z.n /= 2;
    if (how == GARBAGE)
        memset(z.p, 0xa5, z.n);
    CHECK(SSL_CTX_set1_compressed_cert(ctx, TLSEXT_comp_cert_brotli, (u8*)z.p, z.n, size) == 1);
    Srv s;
    srv_start(&s, serve, ctx);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    Res r  = get(n, (NetFetch){.url  = U("https://localhost:%d/resp?id=x&body=ok", s.port),
                               .mode = MODE_NAVIGATE,
                               .dest = S("document")});
    CHECK(how ? !r.got && r.err[0] : r.status == 200 && !r.err[0]);
    CHECK(atomic_load(&compressed_seen) >= 1 + (int)how);
    res_free(&r);
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
    OPENSSL_free(der);
    buf_free(&m);
    buf_free(&z);
}

/**
 * Make keys for an encrypted ClientHello, the server's and what a client gets from the DNS.
 * @param name (const char*) what the outer hello says
 * @param half (OSSL_ECHSTORE**) the public half
 * @return (OSSL_ECHSTORE*)
 */
static OSSL_ECHSTORE* ech_keys(const char* name, OSSL_ECHSTORE** half) {
    OSSL_ECHSTORE *made = OSSL_ECHSTORE_new(NULL, NULL), *es = OSSL_ECHSTORE_new(NULL, NULL);
    OSSL_HPKE_SUITE suite = OSSL_HPKE_SUITE_DEFAULT;
    BIO* pem              = BIO_new(BIO_s_mem());
    char* text            = NULL;
    Buf list              = {0};
    CHECK(OSSL_ECHSTORE_new_config(made, OSSL_ECH_CURRENT_VERSION, 0, name, suite) == 1);
    CHECK(OSSL_ECHSTORE_write_pem(made, 0, pem) == 1);
    long n      = BIO_get_mem_data(pem, &text);
    Str all     = str_n(text, (size_t)n);
    Str begin   = S("-----BEGIN ECHCONFIG-----\n");
    ptrdiff_t a = str_find(all, begin), z = str_find(all, S("\n-----END ECHCONFIG"));
    CHECK(a >= 0 && z > a);
    if (a >= 0 && z > a)
        CHECK(base64_decode_forgiving(str_sub(all, (size_t)a + begin.n, (size_t)z), &list));
    BIO* in = BIO_new_mem_buf(list.p, (int)list.n);
    *half   = OSSL_ECHSTORE_new(NULL, NULL);
    CHECK(OSSL_ECHSTORE_read_echconfiglist(*half, in) == 1);
    CHECK(OSSL_ECHSTORE_read_pem(es, pem, OSSL_ECH_FOR_RETRY) == 1);
    BIO_free(in);
    BIO_free(pem);
    buf_free(&list);
    OSSL_ECHSTORE_free(made);
    return es;
}

/**
 * Note both names of an encrypted ClientHello that the server could open.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_ech(Peer* p) {
    char *inner = NULL, *outer = NULL;
    SCHECK(SSL_ech_get1_status(p->ssl, &inner, &outer) == SSL_ECH_STATUS_SUCCESS);
    SCHECK(inner && outer && !strcmp(inner, "localhost") && !strcmp(outer, "cover.test"));
    OPENSSL_free(inner);
    OPENSSL_free(outer);
    serve(p);
}

/**
 * Check the inner hello: it offers TLS 1.3 alone, and hides nothing from the server
 * (SSL_CTX_set_client_hello_cb).
 * @param s (SSL*)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int check_inner(SSL* s, int* alert, void* arg) {
    static const unsigned old[] = {11, 23, 35, 65281}, needed[] = {0, 10, 13, 16, 51};
    const u8* b = NULL;
    size_t n    = 0;
    SCHECK(SSL_client_hello_get0_ciphers(s, &b) == 8);
    SCHECK(SSL_client_hello_get0_ext(s, EXT_VERSIONS, &b, &n) && n == 5 && b[3] == 3 && b[4] == 4);
    for (size_t i = 0; i < ARRAY_LEN(old); i++)
        SCHECK(!SSL_client_hello_get0_ext(s, old[i], &b, &n));
    for (size_t i = 0; i < ARRAY_LEN(needed); i++)
        SCHECK(SSL_client_hello_get0_ext(s, needed[i], &b, &n));
    return SSL_CLIENT_HELLO_SUCCESS;
}

/**
 * Check the hello inside another one: the outer one looks as ever, but for the name; a server that
 * wants another key share or has other keys by now is served in the end.
 * @param cert (const Cert*)
 * @param groups (const char*) those of the server; NULL for the usual ones
 * @param stale (bool) the client starts with old keys
 * @return (void)
 */
static void test_encrypted(const Cert* cert, const char* groups, bool stale) {
    OSSL_ECHSTORE *fresh, *old;
    OSSL_ECHSTORE* keys = ech_keys("cover.test", &fresh);
    OSSL_ECHSTORE_free(ech_keys("cover.test", &old));
    SSL_CTX* ctx = watched_ctx(cert);
    Srv s;
    bool again;
    SSL_CTX_set1_echstore(ctx, keys);
    if (!stale)
        SSL_CTX_set_client_hello_cb(ctx, check_inner, NULL);
    if (groups)
        SSL_CTX_set1_groups_list(ctx, groups);
    srv_start(&s, serve_ech, ctx);
    Net* n      = net_new(&(NetConfig){.insecure_test_mode = true});
    Group g     = {.key = S("k"), .host = S("localhost"), .port = s.port, .tls = true};
    g.ech       = stale ? old : fresh;
    g.ech_until = INFINITY;
    if (stale) {
        Conn late;
        dial(n, &g, &late);
        CHECK(!shake(n, &g, &again));
        CHECK(again && g.ech && g.ech_retried && g.ech_until < now_ms() + 3601e3);
        CHECK(!talk(&late) && late.again);
    }
    CHECK(shake(n, &g, &again));
    CHECK(!g.ech_retried);
    CHECK(nseen == (stale ? 3 : groups ? 2 : 1) && seen[0].n == 19);
    for (size_t i = 0; i < nseen; i++) {
        Buf id = {0};
        ja4(&seen[i], &id);
        CHECK_STR(buf_str(&id), S(JA4));
        CHECK_STR(find(&seen[i], EXT_SNI)->data, S("\0\x0d\0\0\x0a"
                                                   "cover.test"));
        CHECK(str_find(buf_str(&seen[i].raw), S("localhost")) < 0);
        buf_free(&id);
    }
    forget();
    CHECK(shake(n, &g, &again) && nseen);
    for (size_t i = 0; i < nseen; i++)
        CHECK(str_find(buf_str(&seen[i].raw), S("localhost")) < 0);
    if (stale) {
        Conn c;
        g.ech_until = now_ms() - 1;
        dial(n, &g, &c);
        CHECK(!c.ech && !g.ech);
        SSL_free(c.ssl);
        os_sock_close(c.fd);
    }
    offer_forget(&g);
    CHECK(!g.ech);
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
    OSSL_ECHSTORE_free(keys);
    OSSL_ECHSTORE_free(stale ? fresh : old);
}

/**
 * Check a server that refuses the keys it has just sent: that ends the attempt, not all later ones.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_refused_twice(const Cert* cert) {
    OSSL_ECHSTORE *half, *old, *older;
    OSSL_ECHSTORE* keys = ech_keys("cover.test", &half);
    OSSL_ECHSTORE_free(ech_keys("cover.test", &old));
    OSSL_ECHSTORE_free(ech_keys("cover.test", &older));
    SSL_CTX* ctx = watched_ctx(cert);
    SSL_CTX_set1_echstore(ctx, keys);
    Srv s;
    bool again;
    srv_start(&s, serve, ctx);
    Net* n  = net_new(&(NetConfig){.insecure_test_mode = true});
    Group g = {.key       = S("k"),
               .host      = S("localhost"),
               .port      = s.port,
               .tls       = true,
               .ech       = old,
               .ech_until = INFINITY};
    CHECK(!shake(n, &g, &again) && again);
    OSSL_ECHSTORE_free(g.ech);
    g.ech = older;
    CHECK(!shake(n, &g, &again) && !again && !g.ech);
    CHECK(shake(n, &g, &again));
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
    OSSL_ECHSTORE_free(keys);
    OSSL_ECHSTORE_free(half);
}

/**
 * Check that only a server with a certificate for the cover name can take back the keys, whether
 * it has other keys, none at all or an old TLS only, and that the name stays hidden until then.
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_cover(const Cert* ca) {
    enum { OTHER_KEYS, NO_ECH, OLD_TLS, KINDS };

    char path[256];
    snprintf(path, sizeof path, "%s/ca.pem", temp_dir());
    FILE* f = fopen(path, "w");
    PEM_write_X509(f, ca->x);
    fclose(f);
    setenv("SSL_CERT_FILE", path, 1);
    for (int i = 0; i < 2 * KINDS; i++) {
        int right = i & 1, kind = i / 2;
        Cert cert = make_cert("s", right ? "DNS:cover.test,DNS:localhost" : "DNS:localhost", ca,
                              -3600, 3600);
        OSSL_ECHSTORE *half, *old;
        OSSL_ECHSTORE* keys = ech_keys("cover.test", &half);
        OSSL_ECHSTORE_free(ech_keys("cover.test", &old));
        SSL_CTX* ctx = watched_ctx(&cert);
        if (kind == OTHER_KEYS)
            SSL_CTX_set1_echstore(ctx, keys);
        if (kind == OLD_TLS)
            SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION);
        Srv s;
        bool again;
        srv_start(&s, serve, ctx);
        Net* n  = net_new(&(NetConfig){0});
        Group g = {.key       = S("k"),
                   .host      = S("localhost"),
                   .port      = s.port,
                   .tls       = true,
                   .ech       = old,
                   .ech_until = INFINITY};
        CHECK(!shake(n, &g, &again) && again == right && (g.ech == old) == !right);
        CHECK(nseen == 1 && str_find(buf_str(&seen[0].raw), S("localhost")) < 0);
        forget();
        if (!right) {
            CHECK(!shake(n, &g, &again) && !again && g.ech == old);
            CHECK(nseen == 1 && str_find(buf_str(&seen[0].raw), S("localhost")) < 0);
        } else if (kind != OTHER_KEYS) {
            CHECK(shake(n, &g, &again));
            CHECK(nseen == 1 && str_find(buf_str(&seen[0].raw), S("localhost")) >= 0);
        }
        offer_forget(&g);
        net_free(n);
        srv_stop(&s);
        forget();
        SSL_CTX_free(ctx);
        cert_free(&cert);
        OSSL_ECHSTORE_free(keys);
        OSSL_ECHSTORE_free(half);
    }
    unsetenv("SSL_CERT_FILE");
    remove(path);
}

typedef struct Middle {
    int fd, port, to;
    pthread_t t;
} Middle;

/**
 * Change the last byte of the random number of the second ServerHello in b, with which a server
 * says that it could open the encrypted hello.
 * @param b (u8*) records
 * @param n (size_t)
 * @param hellos (int*) seen so far
 * @return (void)
 */
static void forge(u8* b, size_t n, int* hellos) {
    for (size_t i = 0; i + 5 < n; i += 5 + ((size_t)b[i + 3] << 8 | b[i + 4]))
        if (b[i] == SSL3_RT_HANDSHAKE && b[i + 5] == SSL3_MT_SERVER_HELLO && ++*hellos == 2 &&
            i + 5 + 4 + 2 + 32 <= n)
            b[i + 5 + 4 + 2 + 31] ^= 1;
}

/**
 * Pass bytes on in both directions until one side hangs up.
 * @param arg (void*) Middle
 * @return (void*)
 */
static void* middle_main(void* arg) {
    Middle* m = arg;
    int error, hellos = 0;
    OsAddr a = {.ip = {127, 0, 0, 1}, .port = (u16)m->to};
    int s[2] = {os_accept(m->fd), os_connect(&a, &error)};
    static u8 b[1 << 16];
    os_sock_wait(s[1], true, 5000);
    f64 until = now_ms() + 20000;
    for (bool open = true; open && now_ms() < until;)
        for (int i = 0; i < 2 && open; i++) {
            if (!os_sock_wait(s[i], false, 10))
                continue;
            ptrdiff_t n = os_recv(s[i], b, sizeof b);
            if (n > 0 && i)
                forge(b, (size_t)n, &hellos);
            open = n > 0 && os_send(s[!i], b, (size_t)n) == n;
        }
    SCHECK(hellos == 2);
    os_sock_close(s[0]);
    os_sock_close(s[1]);
    return NULL;
}

/**
 * Check that nobody on the way can make us show the name: a server that opened the first encrypted
 * hello and seems to fail with the second one proves nothing about its keys.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_downgrade(const Cert* cert) {
    OSSL_ECHSTORE* half;
    OSSL_ECHSTORE* keys = ech_keys("cover.test", &half);
    SSL_CTX* ctx        = watched_ctx(cert);
    SSL_CTX_set1_echstore(ctx, keys);
    SSL_CTX_set1_groups_list(ctx, "P-384");
    Srv s;
    srv_start(&s, serve_ech, ctx);
    OsAddr a = {.ip = {127, 0, 0, 1}};
    Middle m = {.fd = os_listen(&a), .to = s.port};
    CHECK(m.fd >= 0);
    pthread_create(&m.t, NULL, middle_main, &m);
    Net* n      = net_new(&(NetConfig){.insecure_test_mode = true});
    Group g     = {.key = S("k"), .host = S("localhost"), .port = a.port, .tls = true};
    g.ech       = half;
    g.ech_until = INFINITY;
    bool again;
    CHECK(!shake(n, &g, &again));
    CHECK(!again && g.ech && !(g.ech_off_until > 0));
    pthread_join(m.t, NULL);
    os_sock_close(m.fd);
    OSSL_ECHSTORE_free(g.ech);
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
    OSSL_ECHSTORE_free(keys);
}

static atomic_int hang_ups;

/**
 * Close the connection instead of answering, as often as hang_ups says
 * (SSL_CTX_set_client_hello_cb).
 * @param s (SSL*)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int hang_up(SSL* s, int* alert, void* arg) {
    if (atomic_load(&hang_ups) <= 0)
        return SSL_CLIENT_HELLO_SUCCESS;
    atomic_fetch_sub(&hang_ups, 1);
    os_sock_finish(SSL_get_fd(s));
    return SSL_CLIENT_HELLO_ERROR;
}

/**
 * Check who gets a hello that fits one packet: a server that hangs up on the large one, unless it
 * has answered one before.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_small_hello(const Cert* cert) {
    enum { LARGE = 2 + 4 + 1216 };

    SSL_CTX* ctx = watched_ctx(cert);
    Srv s;
    bool again;
    SSL_CTX_set_client_hello_cb(ctx, hang_up, NULL);
    srv_start(&s, serve, ctx);
    Net* n  = net_new(&(NetConfig){.insecure_test_mode = true});
    Group g = {.key = S("k"), .host = S("localhost"), .port = s.port, .tls = true};
    atomic_store(&hang_ups, 1);
    CHECK(!shake(n, &g, &again) && again);
    CHECK(shake(n, &g, &again) && g.small_hello && !g.large_hello);
    CHECK(nseen == 3);
    if (nseen == 3) {
        CHECK(find(&seen[0], EXT_KEY_SHARE)->data.n > LARGE);
        CHECK(seen[1].raw.n < 1300 && find(&seen[1], EXT_KEY_SHARE)->data.n < LARGE);
        CHECK(find(&seen[2], EXT_KEY_SHARE)->data.n == LARGE);
    }
    g.small_hello = false;
    conn_tls_forget(n, S(""));
    atomic_store(&hang_ups, 2);
    CHECK(!shake(n, &g, &again) && again);
    CHECK(!shake(n, &g, &again) && !again && !g.small_hello);
    CHECK(shake(n, &g, &again) && g.large_hello);
    conn_tls_forget(n, S(""));
    atomic_store(&hang_ups, 1);
    CHECK(!shake(n, &g, &again) && !again && !g.small_hello);
    CHECK(shake(n, &g, &again));
    net_free(n);
    srv_stop(&s);
    forget();
    SSL_CTX_free(ctx);
}

static atomic_int slow_hellos;

/**
 * Take the first hello and refuse all others, each after a different time
 * (SSL_CTX_set_client_hello_cb).
 * @param s (SSL*)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int dawdle(SSL* s, int* alert, void* arg) {
    int k = atomic_fetch_add(&slow_hellos, 1);
    if (!k)
        return SSL_CLIENT_HELLO_SUCCESS;
    os_sleep((1 + k % 7) * 20);
    return SSL_CLIENT_HELLO_ERROR;
}

/**
 * Check that a server which stopped working is not asked over and over just because there is always
 * one connection that has not failed yet.
 * @param cert (const Cert*)
 * @return (void)
 */
static void test_hammering(const Cert* cert) {
    enum { MANY = 12 };

    SSL_CTX* ctx = srv_ctx(cert, NULL);
    SSL_CTX_set_client_hello_cb(ctx, dawdle, NULL);
    Srv s;
    srv_start(&s, serve_http, ctx);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    load(n, &s, 1);
    Res r[MANY] = {0};
    for (int i = 0; i < MANY; i++)
        res_start(n,
                  (NetFetch){.url        = U("https://localhost:%d/resp?id=y%d", s.port, i),
                             .origin     = S("https://site1.test"),
                             .top_origin = S("https://site1.test"),
                             .mode       = MODE_NO_CORS,
                             .cred       = CRED_INCLUDE,
                             .dest       = S("script"),
                             .cache      = CACHE_NO_STORE},
                  &r[i]);
    for (int i = 0; i < MANY; i++)
        CHECK(res_spin(n, &r[i].done, 1000) && r[i].err[0]);
    CHECK(atomic_load(&slow_hellos) <= 1 + MANY);
    Res busy = {0}, late = {0};
    NetFetch f = {.url        = U("https://localhost:%d/raw?id=z&hang=1", s.port),
                  .origin     = S("https://site1.test"),
                  .top_origin = S("https://site1.test"),
                  .mode       = MODE_NO_CORS,
                  .cred       = CRED_INCLUDE,
                  .dest       = S("script"),
                  .cache      = CACHE_NO_STORE};
    atomic_store(&slow_hellos, 0);
    res_start(n, f, &busy);
    f64 until = now_ms() + 5000;
    while (!srv_count(&s, "z") && now_ms() < until)
        os_sleep(10);
    f.url = U("https://localhost:%d/resp?id=l", s.port);
    res_start(n, f, &late);
    CHECK(res_spin(n, &late.done, 15000) && late.err[0] && !busy.done);
    CHECK(atomic_load(&slow_hellos) > 2 && atomic_load(&slow_hellos) < 9);
    net_cancel(busy.r);
    res_free(&busy);
    res_free(&late);
    net_free(n);
    for (int i = 0; i < MANY; i++)
        res_free(&r[i]);
    srv_stop(&s);
    SSL_CTX_free(ctx);
}

/**
 * Check that a configuration file of OpenSSL, which the environment can name, changes nothing.
 * @return (void)
 */
static void test_config(void) {
    static const char text[] = "openssl_conf = a\n[a]\nssl_conf = b\n[b]\nsystem_default = c\n"
                               "[c]\nMaxProtocol = TLSv1.2\n";
    char path[256];
    snprintf(path, sizeof path, "%s/openssl.cnf", temp_dir());
    CHECK(write_atomic(path, str_c(text)));
    setenv("OPENSSL_CONF", path, 1);
    net_free(net_new(&(NetConfig){0}));
    u8 md[EVP_MAX_MD_SIZE];
    CHECK(EVP_Digest("", 0, md, NULL, EVP_sha256(), NULL) == 1);
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    CHECK(SSL_CTX_get_max_proto_version(ctx) == 0);
    SSL_CTX_free(ctx);
    unsetenv("OPENSSL_CONF");
    remove(path);
}

/**
 * Read the HTTPS records that a name server may send, sound and damaged ones.
 * @return (void)
 */
static void test_records(void) {
    static const struct {
        Str rr;
        const char* want;
    } t[] = {
        {S("\0\1\0\0\5\0\3abc"), "abc"},
        {S("\0\1\0\0\1\0\3\2h2\0\5\0\3abc"), "abc"},
        {S("\0\1\4a.b\0\0\0\5\0\3abc"), NULL},
        {S("\0\1\1a\4test\0\0\5\0\3abc"), "abc"},
        {S("\0\1\1b\4test\0\0\5\0\3abc"), "abc"},
        {S("\0\0\0\0\5\0\3abc"), NULL},
        {S("\0\1\0"), NULL},
        {S("\0\1\0\0\5\0\4abc"), NULL},
        {S("\0\1\0\0\5\0\3abc\0\1\0\3\2h2"), NULL},
        {S("\0\1\0\0\0\0\2\0\5\0\5\0\3abc"), "abc"},
        {S("\0\1\0\0\0\0\2\0\x63\0\5\0\3abc"), NULL},
        {S("\0\1\0\0\1\0\3\2h3\0\2\0\0\0\5\0\3abc"), "abc"},
        {S("\0\1\0\0\3\0\2\x01\xbb\0\5\0\3abc"), "abc"},
        {S("\0\1\0\0\3\0\2\x20\xfb\0\5\0\3abc"), "abc"},
        {S("\0\1\0\0\3\0\2\0\x19\0\5\0\3abc"), NULL},
        {S("\0\1\0\0\3\0\2\0\0\0\5\0\3abc"), NULL},
        {S("\0\1\0\0\3\0\3\x20\xfb\0\0\5\0\3abc"), NULL},
        {S(""), NULL},
    };

    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        HttpsRecord r;
        bool ok = https_rr_read(t[i].rr, 443, &r);
        CHECK(ok == (t[i].want != NULL));
        if (ok && t[i].want)
            CHECK_STR(r.ech, str_c(t[i].want));
        for (size_t cut = 0; cut < t[i].rr.n; cut++)
            https_rr_read(str_sub(t[i].rr, 0, cut), 443, &r);
    }
}

/**
 * Check which name is asked for HTTPS records, where aliases and other endpoint names lead, and
 * that a chain of aliases ends.
 * @return (void)
 */
static void test_pick(void) {
    HttpsPick p;
    char at[HTTPS_NAME_MAX + 1];
    https_pick_begin(&p, S("a.test"), 443);
    CHECK_STR(str_c(p.name), S("a.test"));
    https_pick_begin(&p, S("a.test"), 8443);
    CHECK_STR(str_c(p.name), S("_8443._https.a.test"));
    https_pick_add(&p, S("\0\1\0\0\5\0\3own"));
    https_pick_add(&p, S("\0\0\1b\4test\0"));
    CHECK(https_pick_follow(&p) && !p.ech.n);
    CHECK_STR(str_c(p.name), S("b.test"));
    CHECK(!https_pick_follow(&p));
    CHECK(!https_pick_elsewhere(&p, S("a.test"), at));
    https_pick_add(&p, S("\0\1\0\0\5\0\3six"));
    CHECK(https_pick_elsewhere(&p, S("a.test"), at));
    CHECK_STR(str_c(at), S("b.test"));
    p.ech.n = 0;
    p.got   = false;
    https_pick_add(&p, S("\0\2\1c\4test\0\0\5\0\3two"));
    https_pick_add(&p, S("\0\1\1d\4test\0\0\5\0\3one"));
    CHECK_STR(buf_str(&p.ech), S("one"));
    CHECK(https_pick_elsewhere(&p, S("a.test"), at));
    CHECK_STR(str_c(at), S("d.test"));
    buf_free(&p.ech);

    https_pick_begin(&p, S("a.test"), 443);
    https_pick_add(&p, S("\0\1\0\0\5\0\3own"));
    CHECK(!https_pick_follow(&p) && !https_pick_elsewhere(&p, S("a.test"), at));
    int hops = 0;
    do
        https_pick_add(&p, S("\0\0\4loop\4test\0"));
    while (https_pick_follow(&p) && ++hops < 100);
    CHECK(hops == HTTPS_HOPS && !https_pick_elsewhere(&p, S("a.test"), at));
    buf_free(&p.ech);

    https_pick_begin(&p, S("a.test"), 443);
    https_pick_add(&p, S("\0\1\0\0\3\0\2\x20\xfb\0\5\0\3own"));
    CHECK(p.to == 8443 && https_pick_elsewhere(&p, S("a.test"), at));
    CHECK_STR(str_c(at), S("a.test"));
    buf_free(&p.ech);
}

/**
 * Count a record (HttpsRrFn).
 * @param ud (void*) Buf that collects them
 * @param data (Str)
 * @return (void)
 */
static void collect(void* ud, Str data) {
    buf_puts(ud, data);
    buf_putc(ud, '|');
}

/**
 * Take the records out of whole messages, sound and damaged ones.
 * @return (void)
 */
static void test_messages(void) {
    Str m   = S("\1\2\x81\x80\0\1\0\3\0\0\0\0"
                "\1a\4test\0\0\x41\0\1"
                "\xc0\x0c\0\5\0\1\0\0\0\1\0\2\xc0\x0c"
                "\xc0\x0c\0\x41\0\1\0\0\0\1\0\3one"
                "\1b\0\0\x41\0\1\0\0\0\1\0\3two");
    Buf got = {0};
    https_rr_message(m, collect, &got);
    CHECK_STR(buf_str(&got), S("one|two|"));
    char bad[128];
    for (size_t i = 0; i < m.n; i++) {
        https_rr_message(str_sub(m, 0, i), collect, &got);
        for (int v = 0; v < 256; v += 5) {
            memcpy(bad, m.p, m.n);
            bad[i] = (char)v;
            https_rr_message(str_n(bad, m.n), collect, &got);
        }
    }
    buf_free(&got);
}

/**
 * Check that the headers of a request come in the order of the browser in our user agent string.
 * @param n (Net*)
 * @param f (NetFetch) for /echo
 * @param want (const char*) their names in order
 * @return (void)
 */
static void check_headers(Net* n, NetFetch f, const char* want) {
    Res r     = get(n, f);
    Buf names = {0};
    Str rest  = buf_str(&r.body);
    ptrdiff_t e, colon;
    rest = str_sub(rest, (size_t)str_find_ch(rest, '\n') + 1, rest.n);
    while ((e = str_find_ch(rest, '\n')) > 0) {
        Str line = str_sub(rest, 0, (size_t)e);
        colon    = str_find_ch(line, ':');
        buf_puts(&names, str_sub(line, 0, (size_t)MAX(colon, 0)));
        buf_putc(&names, ' ');
        rest = str_sub(rest, (size_t)e + 1, rest.n);
    }
    CHECK_STR(buf_str(&names), str_c(want));
    buf_free(&names);
    res_free(&r);
}

/**
 * Check the headers of a page, a script and a request of a script.
 * @return (void)
 */
static void test_headers(void) {
    Srv s;
    Headers own = {0};
    srv_start(&s, serve_http, NULL);
    Net* n   = net_new(&(NetConfig){.insecure_test_mode = true});
    Str echo = str_own(U("http://localhost:%d/echo", s.port));
    Str top  = str_own(U("http://localhost:%d", s.port));
    Url u;
    CHECK(url_parse(echo, NULL, &u));
    cookies_set(n, &u, S("a=b"), false);
    url_free(&u);
    check_headers(n, (NetFetch){.url = echo, .mode = MODE_NAVIGATE, .dest = S("document")},
                  "Host Connection sec-ch-ua sec-ch-ua-mobile sec-ch-ua-platform "
                  "Upgrade-Insecure-Requests User-Agent Accept Sec-Fetch-Site Sec-Fetch-Mode "
                  "Sec-Fetch-User Sec-Fetch-Dest Accept-Encoding Accept-Language Cookie ");
    NetFetch f = {.url        = echo,
                  .origin     = top,
                  .top_origin = top,
                  .referrer   = echo,
                  .cred       = CRED_INCLUDE,
                  .mode       = MODE_NO_CORS,
                  .dest       = S("script")};
    check_headers(n, f,
                  "Host Connection sec-ch-ua-platform User-Agent sec-ch-ua sec-ch-ua-mobile Accept "
                  "Sec-Fetch-Site Sec-Fetch-Mode Sec-Fetch-Dest Referer Accept-Encoding "
                  "Accept-Language Cookie ");
    f.mode    = MODE_NAVIGATE;
    f.dest    = S("document");
    f.by_user = true;
    check_headers(n, f,
                  "Host Connection sec-ch-ua sec-ch-ua-mobile sec-ch-ua-platform "
                  "Upgrade-Insecure-Requests User-Agent Accept Sec-Fetch-Site Sec-Fetch-Mode "
                  "Sec-Fetch-User Sec-Fetch-Dest Referer Accept-Encoding Accept-Language Cookie ");
    f.by_user = false;
    check_headers(n, f,
                  "Host Connection sec-ch-ua sec-ch-ua-mobile sec-ch-ua-platform "
                  "Upgrade-Insecure-Requests User-Agent Accept Sec-Fetch-Site Sec-Fetch-Mode "
                  "Sec-Fetch-Dest Referer Accept-Encoding Accept-Language Cookie ");
    headers_add(&own, S("X-Own"), S("1"));
    headers_add(&own, S("Content-Type"), S("text/plain"));
    f.method  = S("POST");
    f.body    = S("x");
    f.headers = &own;
    f.mode    = MODE_CORS;
    f.dest    = S("");
    check_headers(n, f,
                  "Host Connection Content-Length sec-ch-ua-platform User-Agent sec-ch-ua "
                  "Content-Type X-Own sec-ch-ua-mobile Accept Origin Sec-Fetch-Site Sec-Fetch-Mode "
                  "Sec-Fetch-Dest Referer Accept-Encoding Accept-Language Cookie ");
    headers_free(&own);
    str_free(&echo);
    str_free(&top);
    net_free(n);
    srv_stop(&s);
}

/**
 * Test what a connection shows of us.
 * @return (int)
 */
int main(void) {
    apart_begin();
    test_config();
    Cert ca   = make_cert("ca", NULL, NULL, -3600, 3600);
    Cert cert = make_cert("localhost", "DNS:localhost,DNS:cover.test", &ca, -3600, 3600);
    test_crowd(&cert);
    test_retry_request(&cert);
    test_sessions(&cert, TLS1_3_VERSION);
    test_sessions(&cert, TLS1_2_VERSION);
    test_settings(&cert);
    for (Damage how = SOUND; how < DAMAGES; how++)
        test_compressed(&cert, how);
    test_encrypted(&cert, NULL, false);
    test_encrypted(&cert, "P-384", false);
    test_encrypted(&cert, NULL, true);
    test_refused_twice(&cert);
    test_cover(&ca);
    test_downgrade(&cert);
    test_small_hello(&cert);
    test_hammering(&cert);
    test_records();
    test_pick();
    test_messages();
    test_headers();
    cert_free(&cert);
    cert_free(&ca);
    SRV_CHECKS();
    TEST_DONE();
}
