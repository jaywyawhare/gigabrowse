#include "apart.h"
#include "http_server.h"

#define A "http://web-platform.test"
#define B "http://not-web-platform.test"

typedef enum { TLS_GOOD, TLS_SILENT, TLS_BACK, TLS_LOST, TLS_LOST_STRICT } TlsMode;

static atomic_int g_mode, g_tls, g_plain;
static SSL_CTX* g_ctx;
static Srv S1, S2;
static Net* N;

/**
 * Check what the two functions make of an address; want NULL: it stays, byte for byte.
 * @param in (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void tidy(const char* in, const char* want) {
    Url u;
    CHECK(url_parse(str_c(in), NULL, &u));
    Str before = str_own(u.href);
    bool did   = url_unwrap(&u);
    did |= url_strip(&u);
    CHECK(did == (want != NULL));
    CHECK_STR(u.href, want ? str_c(want) : before);
    str_free(&before);
    url_free(&u);
}

/**
 * Check which parameters go and that all others stay as they are.
 * @return (void)
 */
static void test_strip(void) {
    static const char* const gone[] = {
        "gclid", "gclsrc",  "dclid",   "gbraid", "wbraid",      "fbclid",     "msclkid", "twclid",
        "yclid", "ttclid",  "igshid",  "mc_eid", "mkt_tok",     "_hsenc",     "_hsmi",   "vero_id",
        "_gl",   "utm_foo", "srsltid", "igsh",   "oly_anon_id", "oly_enc_id", "utm_term"};
    for (size_t i = 0; i < ARRAY_LEN(gone); i++) {
        tidy(U("https://a.example/p?%s=x", gone[i]).p, "https://a.example/p");
        tidy(U("https://a.example/?a=1&%s=x%%26&b#f", gone[i]).p, "https://a.example/?a=1&b#f");
    }
    tidy("https://a.example/?utm_source=a&utm_medium=b&utm_campaign=c", "https://a.example/");
    tidy("https://a.example/?q=%41+b&&x=%2F&gclid&y=;z", "https://a.example/?q=%41+b&&x=%2F&y=;z");
    tidy("https://a.example/#utm_source=a&gclid=b", "https://a.example/");
    tidy("https://a.example/?b=1&_ga=2#utm_source=a", "https://a.example/?b=1");
    static const char* const kept[] = {
        "https://a.example/?q=gclid&id=1&ref=x&source=y",
        "https://a.example/?my_gclid=1&gclidx=2&GCLID=3&xutm_source=4&utm=5",
        "https://a.example/gclid=1/utm_source=2",
        "https://a.example/#id=1&gclid=b",
        "https://a.example/#/list?utm_source=a",
        "https://a.example/#utm",
        "https://a.example/#",
        "https://mail.example/unsubscribe#utm_source=a",
        "https://a.example/?",
        "https://a.example/?&&",
        "https://mail.example/unsubscribe?mkt_tok=abc&utm_source=x",
        "https://mail.example/v/emailWebview?mkt_tok=abc",
        "mailto:x@a.example?utm_source=a",
        "data:text/plain,?utm_source=a",
    };
    for (size_t i = 0; i < ARRAY_LEN(kept); i++)
        tidy(kept[i], NULL);
}

/**
 * Check which links are replaced by their target.
 * @return (void)
 */
static void test_unwrap(void) {
    static const char* const to[][2] = {
        {"https://www.google.com/"
         "url?sa=t&url=https%3A%2F%2Fa.example%2Fp%3Fx%3D1%26gclid%3D2&usg=z",
         "https://a.example/p?x=1"},
        {"https://www.google.co.uk/url?q=http://a.example/&sa=D", "http://a.example/"},
        {"https://l.facebook.com/l.php?u=https%3A%2F%2Fa.example%2F%3Ffbclid%3DIw&h=AT",
         "https://a.example/"},
        {"https://lm.facebook.com/l.php?u=https%3A%2F%2Fa.example%2F", "https://a.example/"},
        {"https://l.instagram.com/?u=https%3A%2F%2Fa.example%2F&e=x", "https://a.example/"},
        {"https://out.reddit.com/t3_x?url=https%3A%2F%2Fa.example%2F&token=y",
         "https://a.example/"},
        {"https://www.youtube.com/redirect?event=v&q=https%3A%2F%2Fa.example%2F",
         "https://a.example/"},
        {"https://duckduckgo.com/l/?uddg=https%3A%2F%2Fa.example%2F&rut=x", "https://a.example/"},
        {"https://www.bing.com/ck/a?!&&p=1&u=a1aHR0cHM6Ly9hLmV4YW1wbGUvP3E9Pz8_&ntb=1",
         "https://a.example/?q=???"},

        {"https://l.facebook.com/l.php?u=https%3A%2F%2Fwww.google.com%2Furl%3Fq%3Dhttps%253A%252F%"
         "252Fa.example%252F",
         "https://a.example/"},
    };
    for (size_t i = 0; i < ARRAY_LEN(to); i++)
        tidy(to[i][0], to[i][1]);
    static const char* const kept[] = {
        "https://www.google.com/search?q=https://a.example/",
        "https://www.google.com/url?q=javascript:alert(1)",
        "https://www.google.com/url?q=file:///etc/passwd",
        "https://www.google.com/url?q=/search%3Fq%3Dx",
        "https://www.google.com/url?q=",
        "https://accounts.google.com/url?q=https://a.example/",
        "https://google.evil.example/url?q=https://a.example/",
        "https://notfacebook.com/l.php?u=https://a.example/",
        "https://www.facebook.com/sharer.php?u=https://a.example/",
        "https://www.bing.com/ck/a?u=a1%25%25%25",
        "https://www.bing.com/ck/a?u=a1",
    };
    for (size_t i = 0; i < ARRAY_LEN(kept); i++)
        tidy(kept[i], NULL);
    Buf deep = {0};
    buf_puts(&deep, S("https://a.example/"));
    for (int i = 0; i < 6; i++) {
        Buf outer = {0};
        buf_puts(&outer, S("https://vk.com/away.php?to="));
        url_percent_encode(buf_str(&deep), "component", &outer);
        buf_free(&deep);
        deep = outer;
    }
    Url u;
    CHECK(url_parse(buf_str(&deep), NULL, &u) && url_unwrap(&u));
    CHECK_STR(u.host, S("vk.com"));
    url_free(&u);
    buf_free(&deep);
}

/**
 * Check which addresses count as short links.
 * @return (void)
 */
static void test_short(void) {
    static const struct {
        const char* url;
        bool is;
    } all[] = {{"https://t.co/abc", true},        {"http://bit.ly/a?b=1", true},
               {"https://lnkd.in/x", true},       {"https://t.co/", false},
               {"https://bit.ly", false},         {"https://at.co/abc", false},
               {"https://t.co.example/a", false}, {"ftp://t.co/abc", false}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Url u;
        CHECK(url_parse(str_c(all[i].url), NULL, &u));
        CHECK(url_is_short(&u) == all[i].is);
        url_free(&u);
    }
}

/**
 * Describe the opening of a page by the user.
 * @param url (Str)
 * @return (NetFetch)
 */
static NetFetch nav(Str url) {
    return (NetFetch){.url      = url,
                      .mode     = MODE_NAVIGATE,
                      .cred     = CRED_INCLUDE,
                      .dest     = S("document"),
                      .discreet = true};
}

/**
 * Serve plain HTTP and, on the same port, TLS as g_mode says.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_both(Peer* p) {
    u8 first = 0;
    if (recv(p->fd, (char*)&first, 1, MSG_PEEK) != 1)
        return;
    if (first != 0x16) {
        atomic_fetch_add(&g_plain, 1);
        serve_http(p);
        return;
    }
    atomic_fetch_add(&g_tls, 1);
    TlsMode mode = (TlsMode)atomic_load(&g_mode);
    if (mode == TLS_SILENT) {
        char junk[2048];
        while (!atomic_load(&p->s->stop) &&
               (!os_sock_wait(p->fd, false, 50) || os_recv(p->fd, junk, sizeof junk) > 0)) {
        }
        return;
    }
    p->ssl = SSL_new(g_ctx);
    SSL_set_fd(p->ssl, p->fd);
    if (SSL_accept(p->ssl) != 1)
        return;
    if (mode == TLS_GOOD) {
        serve_http(p);
        return;
    }
    Buf carry = {0}, o = {0};
    SReq r;
    if (peer_request(p, &r, &carry)) {
        if (mode == TLS_BACK)
            buf_printf(&o,
                       "HTTP/1.1 302 X\r\nConnection: close\r\nContent-Length: 0\r\nLocation: "
                       "http://" STR_FMT STR_FMT "?" STR_FMT "\r\n\r\n",
                       STR_ARG(headers_get(&r.h.h, S("Host"))), STR_ARG(r.path), STR_ARG(r.query));
        else
            buf_printf(&o, "HTTP/1.1 404 X\r\n%sConnection: close\r\nContent-Length: 4\r\n\r\nlost",
                       mode == TLS_LOST_STRICT ? "Strict-Transport-Security: max-age=0\r\n" : "");
        peer_write(p, buf_str(&o));
        sreq_free(&r);
    }
    buf_free(&o);
    buf_free(&carry);
}

/**
 * Open a page at a host in a fresh network and check where it ends up.
 * @param mode (TlsMode)
 * @param f (NetFetch)
 * @param scheme (const char*) of the final address
 * @param tls (int) connections with TLS that may be made
 * @return (void)
 */
static void trial(TlsMode mode, NetFetch f, const char* scheme, int tls) {
    atomic_store(&g_mode, mode);
    atomic_store(&g_tls, 0);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    for (int i = 0; i < 2; i++) {
        Res r = get(n, f);
        CHECK_STR(str_c(r.err), S(""));
        Url u;
        CHECK(url_parse(buf_str(&r.url), NULL, &u));
        CHECK_STR(u.scheme, str_c(scheme));
        url_free(&u);
        CHECK_STR(buf_str(&r.body), mode == TLS_LOST_STRICT ? S("lost") : S("hi"));
        res_free(&r);
    }
    CHECK(atomic_load(&g_tls) == tls);
    net_free(n);
}

/**
 * Check that documents go over https where that works, and over http without a word where not.
 * @return (void)
 */
static void test_https_first(void) {
    Str url = U(A ":%d/resp?body=hi&h=Connection:close", S1.port);
    atomic_store(&g_plain, 0);
    trial(TLS_GOOD, nav(url), "https", 2);
    CHECK(atomic_load(&g_plain) == 0);
    trial(TLS_BACK, nav(url), "http", 1);
    trial(TLS_LOST, nav(url), "http", 2);
    trial(TLS_LOST_STRICT, nav(url), "https", 2);
    f64 t0 = now_ms();
    trial(TLS_SILENT, nav(url), "http", 1);
    CHECK(now_ms() - t0 > 2500 && now_ms() - t0 < 6000);
    NetFetch f = nav(url);
    f.discreet = false;
    trial(TLS_GOOD, f, "http", 0);
    f        = nav(url);
    f.method = S("POST");
    trial(TLS_GOOD, f, "http", 0);
    f        = nav(url);
    f.dest   = S("iframe");
    f.origin = U(A ":%d", S1.port);
    trial(TLS_GOOD, f, "http", 0);
    f.save = true;
    trial(TLS_GOOD, f, "https", 2);
    trial(TLS_LOST, f, "http", 2);
    trial(TLS_GOOD, nav(U("http://127.0.0.1:%d/resp?body=hi&h=Connection:close", S1.port)), "http",
          0);
    trial(TLS_GOOD, nav(U("http://localhost:%d/resp?body=hi&h=Connection:close", S1.port)), "http",
          0);
    int before = atomic_load(&S2.conns);
    trial(TLS_GOOD, nav(U(B ":%d/resp?body=hi&h=Connection:close", S2.port)), "http", 0);
    CHECK(atomic_load(&S2.conns) - before <= 4);
    f64 t1 = now_ms();
    trial(
        TLS_SILENT,
        nav(U(A ":%d/resp?status=302&h=Connection:close&h=Location:/resp%%3Fbody%%3Dhi", S1.port)),
        "http", 1);
    CHECK(now_ms() - t1 < 5000);
}

/**
 * Check what goes with https first: hosts that insist on https, referrers after going back to http,
 * and what a page that was upgraded asks for over http.
 * @return (void)
 */
static void test_https_company(void) {
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    atomic_store(&g_mode, TLS_GOOD);
    atomic_store(&g_plain, 0);
    Res r = get(n, nav(U(A ":%d/resp?h=Connection:close&h=Strict-Transport-Security:max-age%%3D99",
                         S1.port)));
    res_free(&r);
    atomic_store(&g_mode, TLS_LOST);
    atomic_store(&g_tls, 0);
    r = get(n, nav(U(A ":%d/resp?h=Connection:close", S1.port)));
    CHECK(r.status == 404 && atomic_load(&g_tls) == 1 && atomic_load(&g_plain) == 0);
    res_free(&r);
    net_free(n);

    n                 = net_new(&(NetConfig){.insecure_test_mode = true});
    NetFetch f        = nav(U(A ":%d/resp?id=c1&h=Connection:close", S1.port));
    f.origin          = str_own(U(A ":%d", S1.port));
    f.referrer        = str_own(U(A ":%d/before?x", S1.port));
    f.referrer_policy = S("strict-origin-when-cross-origin");
    r                 = get(n, f);
    CHECK_STR(srv_last(&S1, "c1", "Referer"), f.referrer);
    res_free(&r);
    str_free(&f.origin);
    str_free(&f.referrer);

    atomic_store(&g_mode, TLS_GOOD);
    f = (NetFetch){.url      = U(A ":%d/resp?id=c2&h=Connection:close", S1.port),
                   .mode     = MODE_NO_CORS,
                   .dest     = S("script"),
                   .origin   = str_own(U("https://web-platform.test:%d", S1.port)),
                   .discreet = true};
    r = get(n, f);
    CHECK(!r.err[0] && srv_count(&S1, "c2") == 1);
    res_free(&r);
    f.discreet = false;
    r          = get(n, f);
    CHECK(r.err[0] && srv_count(&S1, "c2") == 1);
    res_free(&r);
    str_free(&f.origin);
    net_free(n);
}

/**
 * Check redirects: what is added on the way is taken out again.
 * @return (void)
 */
static void test_redirects(void) {
    Res r = get(N, nav(U(A ":%d/resp?status=302&h=Location:/"
                           "resp%%3Fid%%3Dr1%%26utm_source%%3Dx%%26k%%3D2%%26gclid%%3D3",
                         S2.port)));
    CHECK_STR(buf_str(&r.url), U(A ":%d/resp?id=r1&k=2", S2.port));
    res_free(&r);
    r = get(N, nav(U(A ":%d/resp?status=302&h=Location:https%%3A//www.google.com/"
                       "url%%3Fq%%3Dhttp%%253A//not-web-platform.test%%253A%d/resp%%253Fid%%253Dr2",
                     S2.port, S2.port)));
    CHECK_STR(buf_str(&r.url), U(B ":%d/resp?id=r2", S2.port));
    res_free(&r);
    NetFetch f =
        nav(U(A ":%d/resp?status=302&h=Location:/resp%%3Fid%%3Dr3%%26gclid%%3D3", S2.port));
    f.discreet = false;
    r          = get(N, f);
    CHECK_STR(buf_str(&r.url), U(A ":%d/resp?id=r3&gclid=3", S2.port));
    res_free(&r);
    r = get(N, nav(U("http://www.web-platform.test:%d/loop", S2.port)));
    CHECK_STR(str_c(r.err), S(""));
    CHECK_STR(buf_str(&r.url), U("http://www.web-platform.test:%d/loop?gclid=1", S2.port));
    res_free(&r);
}

/**
 * Serve like serve_http, and at /loop a page that insists on a parameter.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_plain(Peer* p) {
    char head[64] = {0};
    if (recv(p->fd, head, sizeof head - 1, MSG_PEEK) > 0 &&
        str_starts(str_c(head), S("GET /loop "))) {
        Buf carry = {0};
        SReq r;
        if (peer_request(p, &r, &carry))
            peer_write(p, S("HTTP/1.1 302 X\r\nLocation: /loop?gclid=1\r\nContent-Length: "
                            "0\r\nConnection: close\r\n\r\n"));
        sreq_free(&r);
        buf_free(&carry);
        return;
    }
    serve_http(p);
}

/**
 * Ask for a script with a page as referrer, and return the Referer the server saw.
 * @param url (Str)
 * @param id (const char*)
 * @param policy (Str)
 * @param discreet (bool)
 * @return (Str)
 */
static Str referer(Str url, const char* id, Str policy, bool discreet) {
    NetFetch f = {.url             = url,
                  .mode            = MODE_NO_CORS,
                  .dest            = S("script"),
                  .origin          = U(A ":%d", S2.port),
                  .top_origin      = U(A ":%d", S2.port),
                  .referrer        = U(A ":%d/secret?who", S2.port),
                  .referrer_policy = policy,
                  .discreet        = discreet};
    Res r      = get(N, f);
    res_free(&r);
    return srv_last(&S2, id, "Referer");
}

/**
 * Check that a redirect refreshed in the background tells the other site no more than the first.
 * @return (void)
 */
static void test_revalidation(void) {
    Str url    = str_own(U(A ":%d/resp?status=302&id=v0&h=Cache-Control:max-age%%3D0,"
                             "stale-while-revalidate%%3D60&h=Location:" B ":%d/resp%%3Fid%%3Dv1",
                           S2.port, S2.port));
    Str origin = str_own(U(A ":%d/", S2.port));
    CHECK_STR(referer(url, "v1", S("unsafe-url"), true), origin);
    CHECK_STR(referer(url, "v1", S("unsafe-url"), true), origin);
    for (int i = 0; i < 300 && srv_count(&S2, "v1") < 3; i++)
        os_sleep(10);
    CHECK(srv_count(&S2, "v0") == 2 && srv_count(&S2, "v1") == 3);
    CHECK_STR(srv_last(&S2, "v1", "Referer"), origin);
    str_free(&url);
    str_free(&origin);
}

/**
 * Check referrers and Sec-GPC, and that a withheld request stays here.
 * @return (void)
 */
static void test_headers(void) {
    Str full = str_own(U(A ":%d/secret?who", S2.port)), origin = str_own(U(A ":%d/", S2.port));
    Str loose = S("unsafe-url"), down = S("no-referrer-when-downgrade");
    CHECK_STR(referer(U(B ":%d/resp?id=f1", S2.port), "f1", loose, true), origin);
    CHECK_STR(referer(U(B ":%d/resp?id=f2", S2.port), "f2", down, true), origin);
    CHECK_STR(referer(U(B ":%d/resp?id=f3", S2.port), "f3", loose, false), full);
    CHECK_STR(referer(U(B ":%d/resp?id=f4", S2.port), "f4", S("no-referrer"), true), S(""));
    CHECK_STR(referer(U(A ":%d/resp?id=f5", S2.port), "f5", loose, true), full);
    CHECK_STR(referer(U("http://www.web-platform.test:%d/resp?id=f6", S2.port), "f6", loose, true),
              full);
    CHECK_STR(srv_last(&S2, "f1", "Sec-GPC"), S("1"));
    str_free(&full);
    str_free(&origin);
    NetFetch f = {.url        = U(B ":%d/resp?id=g1&h=Access-Control-Allow-Origin:*", S2.port),
                  .method     = S("PUT"),
                  .mode       = MODE_CORS,
                  .origin     = U(A ":%d", S2.port),
                  .top_origin = U(A ":%d", S2.port)};
    Res r      = get(N, f);
    CHECK(r.err[0]);
    CHECK_STR(srv_last(&S2, "g1", "Sec-GPC"), S("1"));
    res_free(&r);
    f.withheld = true;
    f.url      = U(B ":%d/resp?id=g2", S2.port);
    f.body     = S("where you are");
    r          = get(N, f);
    CHECK_STR(str_c(r.err), S(""));
    CHECK(r.status == 200 && !r.body.n);
    CHECK_STR(buf_str(&r.url), f.url);
    CHECK(srv_count(&S2, "g2") == 0);
    res_free(&r);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    r      = get(n, nav(U(A ":%d/resp?id=g3", S2.port)));
    CHECK_STR(srv_last(&S2, "g3", "Sec-GPC"), S(""));
    CHECK(!net_gpc(n) && net_gpc(N));
    res_free(&r);
    net_free(n);
}

/**
 * Feed random addresses to the two functions: they end, and never make an address of another kind.
 * @return (void)
 */
static void test_random(void) {
    static const char* const bits[] = {"https://",
                                       "www.google.com",
                                       "/url",
                                       "?",
                                       "&",
                                       "=",
                                       "q",
                                       "url",
                                       "utm_",
                                       "gclid",
                                       "%3",
                                       "%",
                                       "%26",
                                       "#",
                                       "u",
                                       "a1",
                                       "l.facebook.com",
                                       "/l.php",
                                       "http://",
                                       "a.example",
                                       "/",
                                       "bing.com",
                                       "/ck/a",
                                       "\xC3\xA9",
                                       ";",
                                       "+",
                                       "unsubscribe"};
    u32 seed                        = 12345;
    for (int i = 0; i < 30000; i++) {
        Buf b = {0};
        for (int k = 0; k < 14; k++) {
            seed = seed * 1103515245 + 12345;
            buf_puts(&b, str_c(bits[(seed >> 16) % ARRAY_LEN(bits)]));
        }
        Url u, again;
        if (url_parse(buf_str(&b), NULL, &u)) {
            bool did = url_unwrap(&u);
            did |= url_strip(&u);
            bool same = url_parse(u.href, NULL, &again) && str_eq(again.href, u.href);
            if (!same || (did && !url_is_http(&u)))
                CHECK(!"a clean address parses to itself");
            url_free(&again);
            url_free(&u);
        }
        buf_free(&b);
    }
}

/**
 * Test everything in signals.c and what the fetch pipeline does with it.
 * @return (int)
 */
int main(void) {
    apart_begin();
    Cert self = make_cert("web-platform.test", NULL, NULL, -1000, 100000);
    g_ctx     = srv_ctx(&self, NULL);
    srv_start(&S1, serve_both, NULL);
    srv_start(&S2, serve_plain, NULL);
    N = net_new(&(NetConfig){.insecure_test_mode = true, .gpc = true});
    test_strip();
    test_unwrap();
    test_short();
    test_random();
    test_https_first();
    test_https_company();
    test_redirects();
    test_headers();
    test_revalidation();
    net_free(N);
    srv_stop(&S1);
    srv_stop(&S2);
    SSL_CTX_free(g_ctx);
    cert_free(&self);
    SRV_CHECKS();
    TEST_DONE();
}
