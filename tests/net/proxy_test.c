#include "apart.h"
#include "proxy_server.h"
#include <netdb.h>
#include <signal.h>
#ifdef __APPLE__
#define Point MacPoint
#define Rect MacRect
#include <SystemConfiguration/SystemConfiguration.h>
#undef Point
#undef Rect
#endif

static atomic_int system_asked;
static Srv web, tls, sockets, names;
static Srv g_secure;
static atomic_int datagrams;
static int udp_port;
static Buf g_link;

/**
 * Find nothing, and count, in the place of the function of the system.
 * @param host (const char*)
 * @param service (const char*)
 * @param hints (const struct addrinfo*)
 * @param res (struct addrinfo**)
 * @return (int)
 */
int getaddrinfo(const char* host, const char* service, const struct addrinfo* hints,
                struct addrinfo** res) {
    atomic_fetch_add(&system_asked, 1);
    return EAI_NONAME;
}

typedef struct Setting {
    int web, tls, socks;
    const char* except;
    bool script;
    const char* pac;
} Setting;

#ifdef __APPLE__
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Setting g_setting;

/**
 * Say that the settings may have changed, in the place of the function of the system.
 * @param token (int)
 * @param check (int*)
 * @return (uint32_t)
 */
uint32_t notify_check(int token, int* check) {
    *check = 1;
    return 0;
}

/**
 * Add one proxy to settings.
 * @param d (CFMutableDictionaryRef)
 * @param on (CFStringRef)
 * @param host (CFStringRef)
 * @param port (CFStringRef)
 * @param number (int) 0: it is off
 * @return (void)
 */
static void put_proxy(CFMutableDictionaryRef d, CFStringRef on, CFStringRef host, CFStringRef port,
                      int number) {
    const int yes = number > 0;
    CFNumberRef a = CFNumberCreate(NULL, kCFNumberIntType, &yes),
                b = CFNumberCreate(NULL, kCFNumberIntType, &number);
    CFDictionarySetValue(d, on, a);
    CFDictionarySetValue(d, host, CFSTR("127.0.0.1"));
    CFDictionarySetValue(d, port, b);
    CFRelease(a);
    CFRelease(b);
}

/**
 * Give our settings in the place of those of the system.
 * @param store (SCDynamicStoreRef)
 * @return (CFDictionaryRef)
 */
CFDictionaryRef SCDynamicStoreCopyProxies(SCDynamicStoreRef store) {
    pthread_mutex_lock(&g_lock);
    const Setting s = g_setting;
    pthread_mutex_unlock(&g_lock);
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    put_proxy(d, kSCPropNetProxiesHTTPEnable, kSCPropNetProxiesHTTPProxy, kSCPropNetProxiesHTTPPort,
              s.web);
    put_proxy(d, kSCPropNetProxiesHTTPSEnable, kSCPropNetProxiesHTTPSProxy,
              kSCPropNetProxiesHTTPSPort, s.tls);
    put_proxy(d, kSCPropNetProxiesSOCKSEnable, kSCPropNetProxiesSOCKSProxy,
              kSCPropNetProxiesSOCKSPort, s.socks);
    if (s.script)
        CFDictionarySetValue(d, kSCPropNetProxiesProxyAutoConfigEnable, kCFBooleanTrue);
    if (s.pac) {
        CFStringRef at = CFStringCreateWithCString(NULL, s.pac, kCFStringEncodingUTF8);
        CFDictionarySetValue(d, kSCPropNetProxiesProxyAutoConfigURLString, at);
        CFRelease(at);
    }
    if (s.except) {
        CFStringRef all = CFStringCreateWithCString(NULL, s.except, kCFStringEncodingUTF8);
        CFArrayRef list = CFStringCreateArrayBySeparatingStrings(NULL, all, CFSTR(","));
        CFDictionarySetValue(d, kSCPropNetProxiesExceptionsList, list);
        CFRelease(list);
        CFRelease(all);
    }
    return d;
}

/**
 * Change the settings of the system, as far as this program sees them.
 * @param s (Setting)
 * @return (void)
 */
static void set_system(Setting s) {
    pthread_mutex_lock(&g_lock);
    g_setting = s;
    pthread_mutex_unlock(&g_lock);
}
#endif

/**
 * Accept a WebSocket, say one thing and wait for its end.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_socket_once(Peer* p) {
    Buf carry = {0}, b = {0};
    SReq r;
    u8 md[EVP_MAX_MD_SIZE], text[64];
    unsigned n = 0;
    char junk[64];
    if (!peer_request(p, &r, &carry))
        return;
    buf_puts(&b, headers_get(&r.h.h, S("Sec-WebSocket-Key")));
    buf_puts(&b, S("258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    EVP_Digest(b.p, b.n, md, &n, EVP_sha1(), NULL);
    EVP_EncodeBlock(text, md, (int)n);
    b.n = 0;
    buf_printf(&b,
               "HTTP/1.1 101 Go\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Accept: %s\r\n\r\n\x81\x02hi",
               text);
    peer_write(p, buf_str(&b));
    while (peer_read(p, junk, sizeof junk) > 0) {
    }
    buf_free(&b);
    buf_free(&carry);
    sreq_free(&r);
}

/**
 * Be a name server over HTTPS for which every name is this computer.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_names(Peer* p) {
    Buf carry = {0};
    SReq r;
    for (bool on = true; on && peer_request(p, &r, &carry);) {
        const u8* q = (const u8*)r.body.p;
        size_t end  = 12;
        Buf o = {0}, a = {0};
        while (end < r.body.n && q[end])
            end += q[end] + 1u;
        const bool v4 = q[end + 2] == 1;
        buf_put(&a, (u8[]){0, 0, 0x81, 0x80, 0, 1, 0, v4, 0, 0, 0, 0}, 12);
        buf_put(&a, q + 12, end + 5 - 12);
        if (v4)
            buf_put(&a, (u8[]){0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 127, 0, 0, 1}, 16);
        buf_printf(&o, "HTTP/1.1 200 Yes\r\nContent-Length: %zu\r\n\r\n", a.n);
        buf_puts(&o, buf_str(&a));
        on = peer_write(p, buf_str(&o));
        buf_free(&a);
        buf_free(&o);
        sreq_free(&r);
    }
    buf_free(&carry);
}

/**
 * Thread: count datagrams.
 * @param ud (void*) the socket
 * @return (void*)
 */
static void* count_datagrams(void* ud) {
    const int fd = (int)(intptr_t)ud;
    char b[2048];
    while (recv(fd, b, sizeof b, 0) > 0)
        atomic_fetch_add(&datagrams, 1);
    return NULL;
}

typedef struct Count {
    int servers, out, asked;
} Count;

/**
 * Return how many connections there have been, how many of them the proxy made, and how many names
 * were looked up here.
 * @return (Count)
 */
static Count count(void) {
    return (Count){atomic_load(&web.conns) + atomic_load(&tls.conns) + atomic_load(&sockets.conns) +
                       atomic_load(&names.conns),
                   atomic_load(&g_proxy.out), atomic_load(&system_asked)};
}

/**
 * Check that what has come to the servers since a count came from the proxy.
 * @param since (Count)
 * @param through (int) so many connections, or -1: one at least
 * @return (void)
 */
static void check_through(Count since, int through) {
    const Count now = count();
    CHECK(now.servers - since.servers == now.out - since.out);
    CHECK(through < 0 ? now.out > since.out : now.out - since.out == through);
    CHECK(now.asked == since.asked);
}

/**
 * Load an address as an image of a page.
 * @param n (Net*)
 * @param url (Str)
 * @return (Res)
 */
static Res load(Net* n, Str url) {
    return get(n, (NetFetch){.url        = url,
                             .top_origin = S("http://top.example"),
                             .cache      = CACHE_NO_STORE,
                             .mode       = MODE_NO_CORS,
                             .dest       = S("image")});
}

/**
 * Load an address and check how that ends.
 * @param n (Net*)
 * @param url (Str)
 * @param error (const char*) how it has to begin; empty: none
 * @return (void)
 */
static void check_load(Net* n, Str url, const char* error) {
    Res r         = load(n, url);
    const bool ok = *error ? str_starts(str_c(r.err), str_c(error)) : !r.err[0] && r.status == 200;
    CHECK(ok);
    if (!ok)
        fprintf(stderr, "  " STR_FMT ": \"%s\", status %d\n", STR_ARG(url), r.err, r.status);
    res_free(&r);
}

typedef struct Talk {
    bool open, heard, failed, closed;
} Talk;

/**
 * WsCallbacks.open.
 * @param ud (void*)
 * @param protocol (Str)
 * @param extensions (Str)
 * @return (void)
 */
static void on_open(void* ud, Str protocol, Str extensions) { ((Talk*)ud)->open = true; }

/**
 * WsCallbacks.message.
 * @param ud (void*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_message(void* ud, Str data, bool binary) {
    ((Talk*)ud)->heard = str_eq(data, S("hi"));
}

/**
 * WsCallbacks.closed.
 * @param ud (void*)
 * @param code (int)
 * @param reason (Str)
 * @param clean (bool)
 * @return (void)
 */
static void on_closed(void* ud, int code, Str reason, bool clean) { ((Talk*)ud)->closed = true; }

/**
 * WsCallbacks.error.
 * @param ud (void*)
 * @return (void)
 */
static void on_error(void* ud) { ((Talk*)ud)->failed = true; }

/**
 * Open a WebSocket.
 * @param n (Net*)
 * @param url (Str)
 * @param t (Talk*)
 * @return (WsConn*)
 */
static WsConn* talk(Net* n, Str url, Talk* t) {
    *t = (Talk){0};
    return ws_connect(n, url, NULL, 0, S("http://top.example"),
                      &(WsCallbacks){t, on_open, on_message, on_closed, on_error});
}

/**
 * Load all kinds of things through the proxy.
 * @param n (Net*)
 * @param socks (bool)
 * @return (void)
 */
static void test_through(Net* n, bool socks) {
    Count c     = count();
    const int s = atomic_load(&g_proxy.socks), a = atomic_load(&g_proxy.asks),
              t = atomic_load(&g_proxy.connects);
    Talk k;
    check_load(n, U("http://plain.t.example:%d/resp?id=p&body=x", web.port), "");
    CHECK_STR(proxy_last(), U("plain.t.example:%d", web.port));
    check_load(n, U("http://plain.t.example:%d/resp?id=p&body=y", web.port), "");
    check_through(c, -1);
    c = count();
    check_load(n, U("https://safe.t.example:%d/resp?body=x", tls.port), "");
    CHECK_STR(proxy_last(), U("safe.t.example:%d", tls.port));
    check_load(n, U("https://safe.t.example:%d/resp?body=x", tls.port), "");
    check_through(c, 1);
    c = count();
    check_load(n, U("http://192.0.2.7:%d/resp?body=x", web.port), "");
    CHECK_STR(proxy_last(), U("192.0.2.7:%d", web.port));
    WsConn* w = talk(n, U("ws://talk.t.example:%d/", sockets.port), &k);
    CHECK(res_spin(n, &k.heard, 5000));
    CHECK_STR(proxy_last(), U("talk.t.example:%d", sockets.port));
    ws_free(w);
    check_through(c, 2);
    CHECK((atomic_load(&g_proxy.socks) > s) == socks);
    CHECK((atomic_load(&g_proxy.asks) > a) == !socks);
    CHECK((atomic_load(&g_proxy.connects) > t) == !socks);
}

/**
 * Check that a proxy that fails, in whatever way, is not gone around.
 * @param n (Net*)
 * @param socks (bool)
 * @return (void)
 */
static void test_failures(Net* n, bool socks) {
    static const struct {
        ProxyMode mode;
        const char *tls, *web;
    } all[] = {{PROXY_HANGS_UP, "proxy: ", "http: "},
               {PROXY_ASKS, NET_PROXY_ASKS, NET_PROXY_ASKS},
               {PROXY_REFUSES, "proxy: ", NULL},
               {PROXY_NO_SERVER, "connect: the proxy", NULL}};

    Talk k;
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        const Count c = count();
        atomic_store(&g_proxy.mode, all[i].mode);
        check_load(n, U("https://f%zu.t.example:%d/", i, tls.port), all[i].tls);
        if (socks || all[i].web)
            check_load(n, U("http://f%zu.t.example:%d/", i, web.port),
                       socks ? all[i].tls : all[i].web);
        WsConn* w = talk(n, U("ws://f%zu.t.example:%d/", i, sockets.port), &k);
        CHECK(res_spin(n, &k.closed, 5000) && k.failed && !k.open);
        ws_free(w);
        check_through(c, 0);
    }
    atomic_store(&g_proxy.mode, PROXY_WORKS);
}

/**
 * Check that a proxy is told who we are, and that it is known which one asks.
 * @param how (Str) the proxy
 * @param odd (const char*) the error when it wants a kind of login that we do not know
 * @return (void)
 */
static void test_login(Str how, const char* odd) {
    Net* n        = net_new(&(NetConfig){0});
    Buf at        = {0};
    const Count c = count();
    Talk k;
    net_set_proxy(n, how);
    atomic_store(&g_proxy.mode, PROXY_ASKS);
    CHECK(!net_proxy_asks(n, &at));
    check_load(n, U("https://l.t.example:%d/resp?body=x", tls.port), NET_PROXY_ASKS);
    CHECK(net_proxy_asks(n, &at) && !net_proxy_asks(n, &at));
    CHECK_STR(buf_str(&at), how);
    net_proxy_login(n, buf_str(&at), S("me"), S("wrong"));
    check_load(n, U("https://l.t.example:%d/resp?body=x", tls.port), NET_PROXY_ASKS);
    check_load(n, U("http://l.t.example:%d/resp?body=x", web.port), NET_PROXY_ASKS);
    at.n = 0;
    CHECK(net_proxy_asks(n, &at));
    check_through(c, 0);
    net_proxy_login(n, S("http://127.0.0.1:1"), S("x"), S("y"));
    net_proxy_login(n, buf_str(&at), S("me"), S("a b:c"));
    check_load(n, U("https://l.t.example:%d/resp?body=x&id=lt", tls.port), "");
    check_load(n, U("http://l.t.example:%d/resp?body=x&id=lw", web.port), "");
    check_load(n, U("http://l.t.example:%d/resp?body=x&id=lw", web.port), "");
    WsConn* w = talk(n, U("ws://l.t.example:%d/", sockets.port), &k);
    CHECK(res_spin(n, &k.heard, 5000));
    ws_free(w);
    check_through(c, -1);
    CHECK(!net_proxy_asks(n, &at));
    if (odd) {
        atomic_store(&g_proxy.mode, PROXY_ASKS_ODD);
        check_load(n, U("https://m.t.example:%d/", tls.port), odd);
        CHECK(!net_proxy_asks(n, &at));
    }
    atomic_store(&g_proxy.mode, PROXY_WORKS);
    buf_free(&at);
    net_free(n);
}

/**
 * Give a made-up Kerberos token, as the system would with a ticket.
 * @param host (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool ticket(const char* host, Buf* out) {
    CHECK(!strcmp(host, "127.0.0.1"));
    buf_puts(out, S("ticket"));
    return true;
}

/**
 * Give none, as the system does without a ticket.
 * @param host (const char*)
 * @param out (Buf*)
 * @return (bool) false
 */
static bool no_ticket(const char* host, Buf* out) { return false; }

/**
 * Load through a proxy over TLS, plain, twice over, and by WebSocket.
 * @param n (Net*)
 * @param id (int) for addresses of their own
 * @return (void)
 */
static void load_all(Net* n, int id) {
    Talk k;
    check_load(n, U("https://s%d.t.example:%d/resp?body=x", id, tls.port), "");
    check_load(n, U("http://s%d.t.example:%d/resp?body=x&id=%d", id, web.port, id), "");
    check_load(n, U("http://s%d.t.example:%d/resp?body=y&id=%d", id, web.port, id), "");
    WsConn* w = talk(n, U("ws://s%d.t.example:%d/", id, sockets.port), &k);
    CHECK(res_spin(n, &k.heard, 5000));
    ws_free(w);
}

/**
 * Check a login that needs the password: asked for, refused when wrong, then taken.
 * @param how (Str) the proxy
 * @param mode (ProxyMode) PROXY_DIGEST or PROXY_NTLM
 * @param ending (ProxyEnding) how the proxy's question ends
 * @return (void)
 */
static void test_password(Str how, ProxyMode mode, ProxyEnding ending) {
    Net* n       = net_new(&(NetConfig){0});
    Buf at       = {0};
    const int id = (int)mode * 10 + (int)ending;
    net_set_proxy(n, how);
    atomic_store(&g_proxy.ending, ending);
    atomic_store(&g_proxy.mode, mode);
    atomic_store(&g_proxy.granted, 0);
    check_load(n, U("https://q%d.t.example:%d/resp?body=x", id, tls.port), NET_PROXY_ASKS);
    CHECK(net_proxy_asks(n, &at));
    net_proxy_login(n, buf_str(&at), S("me"), S("wrong"));
    check_load(n, U("https://q%d.t.example:%d/resp?body=x", id, tls.port), NET_PROXY_ASKS);
    check_load(n, U("http://q%d.t.example:%d/resp?body=x", id, web.port), NET_PROXY_ASKS);
    CHECK(atomic_load(&g_proxy.granted) == 0);
    net_proxy_login(n, buf_str(&at), S("me"), S("a b:c"));
    load_all(n, id);
    CHECK(atomic_load(&g_proxy.granted) > 0);
    if (mode == PROXY_DIGEST) {
        atomic_fetch_add(&g_proxy.round, 1);
        load_all(n, id + 100);
    }
    atomic_store(&g_proxy.mode, PROXY_WORKS);
    atomic_store(&g_proxy.ending, ENDS_LENGTH);
    buf_free(&at);
    net_free(n);
}

/**
 * Check Kerberos: the system's token is sent; without one the next kind of login is taken.
 * @param how (Str) the proxy
 * @param ending (ProxyEnding)
 * @return (void)
 */
static void test_negotiate(Str how, ProxyEnding ending) {
    const int id = 500 + (int)ending;
    atomic_store(&g_proxy.ending, ending);
    atomic_store(&g_proxy.mode, PROXY_NEGOTIATE);
    net_gss_pretend(ticket);
    Net* n = net_new(&(NetConfig){0});
    Buf at = {0};
    net_set_proxy(n, how);
    atomic_store(&g_proxy.tickets, 0);
    load_all(n, id);
    CHECK(atomic_load(&g_proxy.tickets) > 0);
    CHECK(!net_proxy_asks(n, &at));
    net_free(n);
    net_gss_pretend(no_ticket);
    n = net_new(&(NetConfig){0});
    net_set_proxy(n, how);
    atomic_store(&g_proxy.tickets, 0);
    check_load(n, U("https://k%d.t.example:%d/resp?body=x", id, tls.port), NET_PROXY_ASKS);
    CHECK(net_proxy_asks(n, &at) && !atomic_load(&g_proxy.tickets));
    net_proxy_login(n, buf_str(&at), S("me"), S("a b:c"));
    load_all(n, id + 100);
    net_gss_pretend(NULL);
    atomic_store(&g_proxy.mode, PROXY_WORKS);
    atomic_store(&g_proxy.ending, ENDS_LENGTH);
    buf_free(&at);
    net_free(n);
}

/**
 * Check a proxy that is spoken to over TLS: its certificate, and that one that is not there or not
 * trusted is not gone around.
 * @param n (Net*)
 * @param port (int)
 * @return (void)
 */
static void test_secure(Net* n, int port) {
    const Str how = str_c(strdup(U("https://localhost:%d", port).p));
    net_set_proxy(n, how);
    test_through(n, false);
    test_failures(n, false);
    test_login(how, "proxy: it wants a kind of login");
    Count c = count();
    net_set_proxy(n, U("https://127.0.0.1:%d", port));
    check_load(n, U("http://cert.t.example:%d/resp?body=x", web.port), NET_PROXY_UNTRUSTED);
    check_load(n, U("https://cert.t.example:%d/resp?body=x", tls.port), NET_PROXY_UNTRUSTED);
    net_set_proxy(n, U("https://localhost:%d", g_proxy.s.port));
    check_load(n, U("http://plain2.t.example:%d/resp?body=x", web.port), NET_PROXY_GONE);
    net_set_proxy(n, S("https://localhost:1"));
    check_load(n, U("https://gone.t.example:%d/resp?body=x", tls.port), NET_PROXY_GONE);
    check_through(c, 0);
    free((char*)how.p);
}

/**
 * Give the certificate to whoever asks.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_link(Peer* p) {
    Buf carry = {0}, o = {0};
    SReq r;
    if (peer_request(p, &r, &carry)) {
        buf_printf(&o, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                   g_link.n);
        buf_puts(&o, buf_str(&g_link));
        peer_write(p, buf_str(&o));
        sreq_free(&r);
    }
    buf_free(&o);
    buf_free(&carry);
}

static _Atomic(const char*) script_says;
static _Atomic(const char*) script_says_other;
static const char* script_other = "names.";
static atomic_int script_asked, script_ended, script_slow;
static char script_heard[300], script_text[100];

/**
 * NetScripts.start.
 * @param script (Str)
 * @return (void*)
 */
static void* script_start(Str script) {
    snprintf(script_text, sizeof script_text, STR_FMT, STR_ARG(script));
    return script_text;
}

/**
 * NetScripts.ask.
 * @param s (void*)
 * @param url (Str)
 * @param host (Str)
 * @param look (void (*)(void* ud, Str host, bool all, Buf* out))
 * @param ud (void*)
 * @param out (Buf*)
 * @return (int)
 */
static int script_ask(void* s, Str url, Str host,
                      void (*look)(void* ud, Str host, bool all, Buf* out), void* ud, Buf* out) {
    const char* names_way = atomic_load(&script_says_other);
    const char* says =
        names_way && str_starts(host, S("names.")) ? names_way : atomic_load(&script_says);
    snprintf(script_heard, sizeof script_heard, STR_FMT " " STR_FMT, STR_ARG(url), STR_ARG(host));
    atomic_fetch_add(&script_asked, 1);
    os_sleep(atomic_load(&script_slow));
    buf_puts(out, str_c(says));
    return says ? 1 : -1;
}

/**
 * NetScripts.end.
 * @param s (void*)
 * @return (void)
 */
static void script_end(void* s) { atomic_fetch_add(&script_ended, 1); }

typedef struct Chain {
    Srv links, site;
    Cert link, leaf;
    SSL_CTX* ctx;
} Chain;

/**
 * Start a server that leaves out a certificate, and the one that gives it.
 * @param k (Chain*)
 * @param ca (const Cert*)
 * @return (void)
 */
static void chain_start(Chain* k, const Cert* ca) {
    *k = (Chain){0};
    srv_start(&k->links, serve_link, NULL);
    k->link = make_cert("link", NULL, NULL, -3600, 3600);
    X509_set_issuer_name(k->link.x, X509_get_subject_name(ca->x));
    X509_sign(k->link.x, ca->key, EVP_sha256());
    k->leaf = make_cert("leaf", "DNS:*.t.example,DNS:localhost", &k->link, -3600, 3600);
    char where[100];
    snprintf(where, sizeof where, "caIssuers;URI:http://link.t.example:%d/link.cer", k->links.port);
    add_ext(k->leaf.x, k->link.x, NID_info_access, where);
    X509_sign(k->leaf.x, k->link.key, EVP_sha256());
    u8* der     = NULL;
    const int n = i2d_X509(k->link.x, &der);
    g_link.n    = 0;
    buf_put(&g_link, der, (size_t)n);
    OPENSSL_free(der);
    k->ctx = srv_ctx(&k->leaf, NULL);
    srv_start(&k->site, serve_http, k->ctx);
}

/**
 * Stop them.
 * @param k (Chain*)
 * @return (void)
 */
static void chain_stop(Chain* k) {
    srv_stop(&k->site);
    srv_stop(&k->links);
    SSL_CTX_free(k->ctx);
    buf_free(&g_link);
    cert_free(&k->leaf);
    cert_free(&k->link);
}

/**
 * Check that a certificate left out by a server is asked for through the proxy of its connection.
 * @param how (Str)
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_issuer(Str how, const Cert* ca) {
    Chain k;
    chain_start(&k, ca);
    Net* net = net_new(&(NetConfig){0});
    net_set_proxy(net, how);
    const int asks = atomic_load(&g_proxy.asks);
    check_load(net, U("https://chain.t.example:%d/resp?body=x", k.site.port), "");
    CHECK(atomic_load(&g_proxy.asks) == asks + 1 && atomic_load(&k.links.conns) == 1);
    CHECK_STR(proxy_last(), U("chain.t.example:%d", k.site.port));
    net_free(net);
    chain_stop(&k);
}

#ifdef __APPLE__
/**
 * Check that a direct server's certificate is asked for as set for the certificate's host.
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_issuer_direct(const Cert* ca) {
    static const NetScripts how = {script_start, script_ask, script_end};
    char pac[100], says[100];
    snprintf(pac, sizeof pac, "http://127.0.0.1:%d/resp?body=the-script", web.port);
    snprintf(says, sizeof says, "PROXY 127.0.0.1:1; PROXY 127.0.0.1:%d", g_proxy.s.port);
    atomic_store(&script_says, says);
    net_use_scripts(&how);
    const Setting all[] = {{.web = g_proxy.s.port}, {.script = true, .pac = pac}};
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Chain k;
        chain_start(&k, ca);
        set_system(all[i]);
        Net* n      = net_new(&(NetConfig){0});
        const int c = atomic_load(&g_proxy.out);
        check_load(n, U("https://localhost:%d/resp?body=x", k.site.port), "");
        CHECK(atomic_load(&g_proxy.out) == c + 1 && atomic_load(&k.links.conns) == 1);
        net_free(n);
        chain_stop(&k);
    }
    set_system((Setting){0});
}

/**
 * Check that a proxied server's certificate is fetched through the proxy, despite settings.
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_issuer_kept(const Cert* ca) {
    static const NetScripts how = {script_start, script_ask, script_end};
    const int port              = g_proxy.s.port;
    char pac[100], says[100];
    snprintf(pac, sizeof pac, "http://127.0.0.1:%d/resp?body=the-script", web.port);
    snprintf(says, sizeof says, "PROXY 127.0.0.1:%d", port);
    atomic_store(&script_says, says);
    script_other = "link.";
    atomic_store(&script_says_other, "DIRECT");
    net_use_scripts(&how);
    const Setting all[] = {{.web = port, .tls = port, .except = "link.t.example"},
                           {.script = true, .pac = pac}};
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Chain k;
        chain_start(&k, ca);
        set_system(all[i]);
        script_heard[0] = 0;
        Net* n          = net_new(&(NetConfig){0});
        const Count c   = count();
        check_load(n, U("https://kept%zu.t.example:%d/resp?body=x", i, k.site.port), "");
        CHECK(atomic_load(&g_proxy.out) == c.out + 3 && atomic_load(&k.links.conns) == 1);
        CHECK(count().asked == c.asked && !strstr(script_heard, "link."));
        net_free(n);
        chain_stop(&k);
    }
    atomic_store(&script_says_other, NULL);
    script_other = "names.";
    set_system((Setting){0});
}

/**
 * Check that encrypted DNS goes the ways that a script names for its server, in their order.
 * @return (void)
 */
static void test_dns_ways(void) {
    static const NetScripts how = {script_start, script_ask, script_end};
    char pac[100], says[100];
    snprintf(pac, sizeof pac, "http://127.0.0.1:%d/resp?body=the-script", web.port);
    snprintf(says, sizeof says, "PROXY 127.0.0.1:1; PROXY 127.0.0.1:%d; DIRECT", g_proxy.s.port);
    atomic_store(&script_says, "DIRECT");
    net_use_scripts(&how);
    set_system((Setting){.script = true, .pac = pac});
    const char* const ways[] = {says, "PROXY 127.0.0.1:1; PROXY 127.0.0.1:2"};
    for (size_t i = 0; i < ARRAY_LEN(ways); i++) {
        atomic_store(&script_says_other, ways[i]);
        Net* n = net_new(&(NetConfig){0});
        net_set_dns(n, U("https://names.t.example:%d/dns-query", names.port));
        const Count c = count();
        check_load(n, U("http://doh%zu.t.example:%d/resp?body=x", i, web.port),
                   i ? "dns: the encrypted name server did not answer" : "");
        const Count d = count();
        CHECK(i ? d.out == c.out : d.out > c.out);
        CHECK(d.asked == c.asked);
        net_free(n);
    }
    atomic_store(&script_says_other, NULL);
    set_system((Setting){0});
}
#endif

/**
 * Check proxies that are not there, and addresses that are none.
 * @param n (Net*)
 * @return (void)
 */
static void test_nowhere(Net* n) {
    static const char* const bad[] = {"",
                                      "ftp://a.example:1",
                                      "gopher://a.example:1",
                                      "socks4://a.example:1",
                                      "http://a.example:1/path",
                                      "http://a:b@a.example:1",
                                      "http://",
                                      "a b:1",
                                      "direct:x:y"};
    const Count c                  = count();
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        CHECK(!net_proxy_ok(str_c(bad[i])));
    CHECK(net_proxy_ok(S("proxy.example:3128")) && net_proxy_ok(S("socks5://[::1]:9")));
    CHECK(net_proxy_ok(S("http://proxy.example")) && net_proxy_ok(S("https://proxy.example")));
    net_set_proxy(n, S("http://127.0.0.1:1"));
    check_load(n, U("https://a.t.example:%d/", tls.port), "proxy: it cannot be reached");
    check_load(n, U("http://a.t.example:%d/", web.port), "proxy: it cannot be reached");
    net_set_proxy(n, S("socks5://127.0.0.1:1"));
    check_load(n, U("https://a.t.example:%d/", tls.port), "proxy: it cannot be reached");
    net_set_proxy(n, S("nonsense://x"));
    check_load(n, U("https://a.t.example:%d/", tls.port), NET_PROXY_UNKNOWN);
    check_through((Count){c.servers, c.out, atomic_load(&system_asked)}, 0);
    net_set_proxy(n, S("http://missing.example:80"));
    check_load(n, U("https://b.t.example:%d/", tls.port), "proxy: its name was not found");
    check_through((Count){c.servers, c.out, atomic_load(&system_asked)}, 0);
}

/**
 * Check what never goes to a proxy, and what pages may not reach through it.
 * @param n (Net*)
 * @return (void)
 */
static void test_near(Net* n) {
    const int before = atomic_load(&g_proxy.s.conns), direct = atomic_load(&web.conns);
    check_load(n, U("http://localhost:%d/resp?body=x&h=Connection:close", web.port), "");
    check_load(n, U("http://127.0.0.1:%d/resp?body=x&h=Connection:close", web.port), "");
    CHECK(atomic_load(&g_proxy.s.conns) == before && atomic_load(&web.conns) == direct + 2);
    static const char* const inside[] = {"192.168.0.9", "printer", "nas.local"};
    for (size_t i = 0; i < ARRAY_LEN(inside); i++) {
        const int out = atomic_load(&g_proxy.out);
        Res r         = get(n, (NetFetch){.url     = U("http://%s:%d/", inside[i], web.port),
                                          .origin  = S("http://top.example"),
                                          .outside = NEAR_ALL,
                                          .mode    = MODE_NO_CORS});
        CHECK(str_starts(str_c(r.err), S("blocked: ")));
        CHECK(atomic_load(&g_proxy.out) == out);
        res_free(&r);
    }
}

/**
 * Check that a server that offers HTTP/3 is not asked over UDP behind a proxy, but is without one.
 * @param n (Net*)
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_udp(Net* n, Str how) {
    net_set_proxy(n, how);
    const Count c = count();
    for (int i = 0; i < 3; i++)
        check_load(
            n, U("https://three.t.example:%d/resp?h=Alt-Svc:h3%%3D%%22:%d%%22", tls.port, udp_port),
            "");
    os_sleep(100);
    CHECK(!atomic_load(&datagrams));
    check_through(c, 1);
    net_set_proxy(n, S("direct"));
    for (int i = 0; i < 3; i++)
        check_load(
            n, U("https://localhost:%d/resp?h=Alt-Svc:h3%%3D%%22:%d%%22", tls.port, udp_port), "");
    CHECK(atomic_load(&datagrams) > 0);
}

/**
 * Check that what is under way ends when the proxy is another one.
 * @param n (Net*)
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_change(Net* n, Str how) {
    Talk k;
    Res slow = {0};
    net_set_proxy(n, S("direct"));
    WsConn* w = talk(n, U("ws://localhost:%d/", sockets.port), &k);
    CHECK(res_spin(n, &k.heard, 5000));
    net_set_proxy(n, how);
    os_sleep(50);
    net_poll(n);
    CHECK(!k.closed);
    ws_free(w);
    w = talk(n, U("ws://talk.t.example:%d/", sockets.port), &k);
    CHECK(res_spin(n, &k.heard, 5000));
    res_start(n,
              (NetFetch){.url  = U("http://slow.t.example:%d/raw?hang=1&d=HTTP/1.1%%20200%%20A%%0A"
                                   "Content-Length:9%%0A%%0Aabc",
                                   web.port),
                         .mode = MODE_NAVIGATE},
              &slow);
    CHECK(res_spin(n, &slow.got, 5000) && !slow.done);
    net_set_proxy(n, S("direct"));
    CHECK(res_spin(n, &k.closed, 5000) && res_spin(n, &slow.done, 5000));
    CHECK_STR(str_c(slow.err), S("proxy: the settings have changed"));
    ws_free(w);
    res_free(&slow);
}

/**
 * Check that a document that is tried over https first does not go another way when the proxy
 * fails.
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_trial(Str how) {
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    net_set_proxy(n, how);
    static const ProxyMode ways[] = {PROXY_HANGS_UP, PROXY_ASKS, PROXY_WORKS};
    for (size_t i = 0; i < ARRAY_LEN(ways); i++) {
        const Count c = count();
        atomic_store(&g_proxy.mode, ways[i]);
        Res r = get(n, (NetFetch){.url      = U("http://doc.t.example:%d/resp?body=doc", web.port),
                                  .mode     = MODE_NAVIGATE,
                                  .dest     = S("document"),
                                  .discreet = true});
        if (ways[i] == PROXY_WORKS)
            CHECK(!r.err[0] && str_eq(buf_str(&r.body), S("doc")));
        else
            CHECK(str_starts(str_c(r.err), S("proxy: ")));
        check_through(c, ways[i] == PROXY_WORKS ? -1 : 0);
        res_free(&r);
    }
    if (str_starts(how, S("http:"))) {
        atomic_store(&g_proxy.mode, PROXY_REFUSES);
        Res r = get(n, (NetFetch){.url      = U("http://other.t.example:%d/", web.port),
                                  .mode     = MODE_NAVIGATE,
                                  .dest     = S("document"),
                                  .discreet = true});
        CHECK(!r.err[0] && r.status == 403);
        res_free(&r);
        atomic_store(&g_proxy.mode, PROXY_WORKS);
    }
    net_free(n);
}

static bool waiting;
static u64 held_id;

/**
 * Tap: hold what a proxy wants a login for.
 * @param ud (void*) char[64]: gets the address of the proxy
 * @param q (NetTap*)
 * @return (void)
 */
static void hold_login(void* ud, NetTap* q) {
    q->ask_answer = q->stage == TAP_SEND;
    if (!q->proxy)
        return;
    CHECK(q->stage == TAP_ANSWER);
    snprintf(ud, 64, "%s", q->proxy);
    q->hold = true;
    waiting = true;
    held_id = q->id;
}

/**
 * Check that a host may give the login while a request waits, also one that tries https first.
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_login_held(Str how) {
    Net* n      = net_new(&(NetConfig){.insecure_test_mode = true});
    char at[64] = "";
    net_set_proxy(n, how);
    net_set_tap(n, hold_login, at);
    atomic_store(&g_proxy.mode, PROXY_ASKS);
    for (int i = 0; i < 3; i++) {
        const bool given = i > 0;
        const Count c    = count();
        Res r            = {0};
        NetTap q         = {.stage = TAP_ANSWER, .again = given};
        waiting          = false;
        res_start(n,
                  (NetFetch){.url      = U("http://doc.t.example:%d/resp?body=doc", web.port),
                             .mode     = MODE_NAVIGATE,
                             .dest     = S("document"),
                             .discreet = true},
                  &r);
        if (i < 2) {
            CHECK(res_spin(n, &waiting, 5000) && !r.done && str_eq(str_c(at), how));
            check_through(c, 0);
            if (given)
                net_proxy_login(n, str_c(at), S("me"), S("a b:c"));
            CHECK(net_tap_go(n, held_id, &q, NULL));
        }
        CHECK(res_spin(n, &r.done, 8000));
        CHECK(given ? !r.err[0] && str_eq(buf_str(&r.body), S("doc"))
                    : str_eq(str_c(r.err), S(NET_PROXY_ASKS)));
        if (i < 2)
            check_through(c, given ? -1 : 0);
        else
            CHECK(count().servers - c.servers == count().out - c.out);
        res_free(&r);
    }
    atomic_store(&g_proxy.mode, PROXY_WORKS);
    net_free(n);
}

/**
 * Check that a preflight that is the first to meet a proxy waits for the login too, and that the
 * request follows it.
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_login_preflight(Str how) {
    for (int given = 0; given < 2; given++) {
        Net* n      = net_new(&(NetConfig){.insecure_test_mode = true});
        char at[64] = "";
        char id[16];
        Res r    = {0};
        NetTap q = {.stage = TAP_ANSWER, .again = given};
        waiting  = false;
        snprintf(id, sizeof id, "pre%d%c", given, how.p[0]);
        net_set_proxy(n, how);
        net_set_tap(n, hold_login, at);
        atomic_store(&g_proxy.mode, PROXY_ASKS);
        res_start(n,
                  (NetFetch){.url    = U("http://api.t.example:%d/resp?id=%s&body=yes&h="
                                         "Access-Control-Allow-Origin:*&h="
                                         "Access-Control-Allow-Methods:PUT",
                                         web.port, id),
                             .mode   = MODE_CORS,
                             .method = S("PUT"),
                             .origin = S("http://page.t.example")},
                  &r);
        CHECK(res_spin(n, &waiting, 5000) && !r.done && str_eq(str_c(at), how));
        CHECK(srv_count(&web, id) == 0);
        if (given)
            net_proxy_login(n, str_c(at), S("me"), S("a b:c"));
        CHECK(net_tap_go(n, held_id, &q, NULL));
        CHECK(res_spin(n, &r.done, 8000));
        CHECK(given ? !r.err[0] && str_eq(buf_str(&r.body), S("yes"))
                    : str_eq(str_c(r.err), S(NET_PROXY_ASKS)));
        CHECK(srv_count(&web, id) == (given ? 2 : 0));
        res_free(&r);
        net_free(n);
        atomic_store(&g_proxy.mode, PROXY_WORKS);
    }
}

/**
 * Give the client nonsense in place of a proxy: it ends each time, and nothing goes out.
 * @param n (Net*)
 * @return (void)
 */
static void test_noise(Net* n) {
    static const char* const starts[] = {"HTTP/1.1 200 Go\r\n\r\n", "HTTP/1.1 100 A\r\n\r\n",
                                         "\5\0\5\0\0\3", "\5\0\5\0\0\1\1\2\3\4\0\1",
                                         "HTTP/1.1 407"};
    static const size_t lens[]        = {19, 18, 6, 12, 12};
    const Count c                     = count();
    u32 s                             = 7;
    for (int i = 0; i < 200; i++) {
        const size_t k  = (size_t)i % ARRAY_LEN(starts);
        g_proxy.noise.n = 0;
        buf_put(&g_proxy.noise, starts[k], lens[k]);
        for (int j = 0; j < 40; j++) {
            s = s * 1664525 + 1013904223;
            if (j < i % 7)
                g_proxy.noise.p[(s >> 8) % g_proxy.noise.n] = (char)(s >> 24);
            else if (i % 3)
                buf_putc(&g_proxy.noise, (char)(s >> 16));
        }
        atomic_store(&g_proxy.mode, PROXY_TALKS);
        net_set_proxy(n, U("%s://127.0.0.1:%d", i % 2 ? "socks5" : "http", g_proxy.s.port));
        Res r = load(n, U("https://n%d.t.example:%d/", i, tls.port));
        CHECK(r.err[0]);
        res_free(&r);
    }
    atomic_store(&g_proxy.mode, PROXY_WORKS);
    check_through(c, 0);
}

#ifdef __APPLE__
/**
 * Check that nothing goes out while the system wants a proxy that is not known, whatever asks.
 * @param n (Net*) that goes as the system does
 * @return (void)
 */
static void test_unknown(Net* n) {
    const Count c    = count();
    const int before = atomic_load(&datagrams);
    Talk k;
    CHECK(net_dns_hides(n, S("a.t.example")));
    check_load(n, U("http://a.t.example:%d/resp?body=x", web.port), NET_PROXY_UNKNOWN);
    check_load(n, U("https://a.t.example:%d/resp?body=x", tls.port), NET_PROXY_UNKNOWN);
    check_load(n, U("http://192.0.2.7:%d/resp?body=x", web.port), NET_PROXY_UNKNOWN);
    WsConn* w = talk(n, U("ws://talk.t.example:%d/", sockets.port), &k);
    CHECK(res_spin(n, &k.closed, 5000) && !k.open);
    ws_free(w);
    net_set_dns(n, U("https://names.t.example:%d/dns-query", names.port));
    check_load(n, U("http://a.t.example:%d/resp?body=x", web.port), NET_PROXY_UNKNOWN);
    net_set_dns(n, S(""));
    check_through(c, 0);
    CHECK(atomic_load(&datagrams) == before);
    check_load(n, U("http://127.0.0.1:%d/resp?body=x", web.port), "");
}

/**
 * Check that what a script says is kept to: one way, several in their order, none that is known
 * here, and no answer at all.
 * @return (void)
 */
static void test_script(void) {
    static const NetScripts how = {script_start, script_ask, script_end};

    static const struct {
        const char* says;
        const char* error;
        int out;
    } all[] = {{"PROXY 127.0.0.1:%d", "", 1},
               {" SOCKS5 localhost:%d ; DIRECT", "", 1},
               {"socks 127.0.0.1:%d", "", 1},
               {"PROXY 127.0.0.1:1; PROXY 127.0.0.1:%d; DIRECT", "", 1},
               {"PROXY missing.example:1; SOCKS 127.0.0.1:%d", "", 1},
               {"HTTPS 127.0.0.1:1; PROXY 127.0.0.1:%d", "", 1},
               {"PROXY 127.0.0.1:1", "proxy: it cannot be reached", 0},
               {"PROXY 127.0.0.1:2; PROXY 127.0.0.1:3", "proxy: it cannot be reached", 0},
               {"HTTPS localhost:%d", "", 1},
               {"HTTPS localhost:%d; DIRECT", "", 1},
               {"HTTPS localhost:1; HTTPS localhost:%d", "", 1},
               {"HTTPS 127.0.0.1:%d; DIRECT", NET_PROXY_UNTRUSTED, 0},
               {"HTTPS 127.0.0.1:%d", NET_PROXY_GONE, 0},
               {"HTTPS 127.0.0.1:1; DIRECT", "dns: ", -1},
               {"PROXY 127.0.0.1:%d/x", NET_PROXY_UNKNOWN, 0},
               {"PROXY http://127.0.0.1:%d", NET_PROXY_UNKNOWN, 0},
               {"nonsense", NET_PROXY_UNKNOWN, 0},
               {"DIRECTLY", NET_PROXY_UNKNOWN, 0},
               {"DIRECT", "dns: ", -1},
               {"", "dns: ", -1},
               {"PROXY 127.0.0.1:1; DIRECT", "dns: ", -1},
               {"PROXY 127.0.0.1:1; PROXY 127.0.0.1:2; DIRECT", "dns: ", -1},
               {"PROXY 127.0.0.1:%d; PROXY 127.0.0.1:1; DIRECT", "", 1},
               {NULL, NET_PROXY_UNKNOWN, 0}};

    char pac[100], says[ARRAY_LEN(all)][100];
    snprintf(pac, sizeof pac, "http://127.0.0.1:%d/resp?body=the-script", web.port);
    set_system((Setting){.script = true, .pac = pac});
    Net* m = net_new(&(NetConfig){0});
    check_load(m, U("http://a.t.example:%d/resp?body=x", web.port), NET_PROXY_UNKNOWN);
    net_free(m);
    CHECK(!net_scripts_work());
    net_use_scripts(&how);
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Net* n            = net_new(&(NetConfig){0});
        const bool secure = all[i].says && (strstr(all[i].says, "HTTPS localhost") ||
                                            strstr(all[i].says, "HTTPS 127.0.0.1:%d; DIRECT"));
        snprintf(says[i], sizeof says[i], all[i].says ? all[i].says : "%d",
                 secure ? g_secure.port : g_proxy.s.port);
        atomic_store(&script_says, all[i].says ? says[i] : NULL);
        const Count c = count();
        check_load(n, U("https://pac%zu.t.example:%d/resp?body=x&secret=1", i, tls.port),
                   all[i].error);
        const Count d = count();
        CHECK(d.out - c.out == MAX(all[i].out, 0) &&
              d.servers - c.servers == d.out - c.out + (i == 0));
        CHECK(all[i].out < 0 || is_apart() || strstr(all[i].says ? all[i].says : "", "missing") ||
              d.asked == c.asked);
        CHECK(net_scripts_work() == (all[i].says != NULL));
        NetGate* gate = net_gate(n);
        CHECK(net_gate_shut(gate));
        net_gate_drop(gate);
        CHECK_STR(str_c(script_heard),
                  U("https://pac%zu.t.example:%d/ pac%zu.t.example", i, tls.port, i));
        net_free(n);
    }
    CHECK_STR(str_c(script_text), S("the-script"));
    CHECK(atomic_load(&script_ended) == 1);
    set_system((Setting){0});
}

/**
 * Check that requests wait for a script that is slow, are let go meanwhile, and that its answers
 * are used again.
 * @return (void)
 */
static void test_script_slow(void) {
    char pac[100], says[64];
    snprintf(pac, sizeof pac, "http://127.0.0.1:%d/resp?body=another", web.port);
    snprintf(says, sizeof says, "PROXY 127.0.0.1:%d", g_proxy.s.port);
    atomic_store(&script_says, says);
    atomic_store(&script_slow, 400);
    set_system((Setting){.script = true, .pac = pac});
    Net* n = net_new(&(NetConfig){0});
    Res r = {0}, gone = {0};
    Talk k;
    const Count c = count();
    res_start(n, (NetFetch){.url = U("http://slow.t.example:%d/resp?body=x", web.port)}, &gone);
    res_start(n, (NetFetch){.url = U("http://slow.t.example:%d/resp?body=x", web.port)}, &r);
    WsConn* w = talk(n, U("ws://slow.t.example:%d/", sockets.port), &k);
    os_sleep(100);
    net_poll(n);
    CHECK(!r.done && count().out == c.out);
    net_cancel(gone.r);
    CHECK(res_spin(n, &r.done, 8000) && !r.err[0] && res_spin(n, &k.heard, 8000) && !gone.done);
    const int asked = atomic_load(&script_asked);
    check_load(n, U("http://slow.t.example:%d/resp?body=y", web.port), "");
    CHECK(atomic_load(&script_asked) == asked);
    NetGate* g = net_gate(n);
    CHECK(net_gate_shut(g) && net_dns_hides(n, S("slow.t.example")));
    net_gate_drop(g);
    ws_free(w);
    res_free(&r);
    r = (Res){0};
    res_start(n, (NetFetch){.url = U("http://slower.t.example:%d/", web.port)}, &r);
    os_sleep(50);
    net_free(n);
    CHECK(!r.done);
    res_free(&r);
    res_free(&gone);
    os_sleep(500);
    atomic_store(&script_slow, 0);
    set_system((Setting){0});
}

/**
 * Check the settings of the system: which proxy is for what, and the exceptions.
 * @param n (Net*)
 * @return (void)
 */
static void test_system(Net* n) {
    const int port = g_proxy.s.port;
    net_set_proxy(n, S(""));
    set_system((Setting){.web = port, .tls = port});
    test_through(n, false);
    NetGate* g = net_gate(n);
    CHECK(net_gate_shut(g));
    set_system((Setting){.socks = port});
    test_through(n, true);
    CHECK(net_gate_shut(g));
    set_system((Setting){.script = true});
    CHECK(net_gate_shut(g));
    test_unknown(n);
    net_gate_drop(g);
    OsProxy p;
    os_proxy(true, "", &p);
    CHECK(p.script && !p.kind);
    set_system((Setting){.web    = port,
                         .tls    = port,
                         .except = "*.near.example,*.near.t.example,"
                                   "10.0.0.0/8,169.254/16"});

    static const struct {
        const char* host;
        bool through;
    } all[] = {{"far.example", true}, {"a.near.example", false}, {"10.1.2.3", false},
               {"11.1.2.3", true},    {"169.254.7.7", false},    {"near.example", true}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        os_proxy(true, all[i].host, &p);
        CHECK((p.kind == OS_PROXY_HTTP) == all[i].through);
    }
    CHECK(net_dns_hides(n, S("far.example")) && !net_dns_hides(n, S("a.near.example")));
    net_set_dns(n, U("https://names.t.example:%d/dns-query", names.port));
    net_nudge(n);
    os_sleep(100);
    const Count c = count();
    check_load(n, U("http://a.near.t.example:%d/resp?body=x", web.port), "");
    const Count d = count();
    CHECK(d.asked == c.asked && d.out > c.out && atomic_load(&names.conns) == d.out - c.out);
    CHECK(d.servers - c.servers == d.out - c.out + 1);
    CHECK_STR(proxy_last(), U("names.t.example:%d", names.port));
    net_set_dns(n, S(""));
    Talk k;
    WsConn* w = talk(n, U("ws://talk.t.example:%d/", sockets.port), &k);
    CHECK(res_spin(n, &k.heard, 5000));
    set_system((Setting){.socks = port});
    net_nudge(n);
    check_load(n, U("http://far.t.example:%d/resp?body=x", web.port), "");
    CHECK(res_spin(n, &k.closed, 5000));
    ws_free(w);
    Net* m = net_new(&(NetConfig){.insecure_test_mode = true});
    set_system((Setting){.tls = port});
    atomic_store(&g_proxy.mode, PROXY_SILENT);
    const Count e = count();
    Res r         = {0};
    res_start(m,
              (NetFetch){.url      = U("http://doc.t.example:%d/", web.port),
                         .mode     = MODE_NAVIGATE,
                         .dest     = S("document"),
                         .discreet = true},
              &r);
    CHECK(!res_spin(m, &r.done, 7000));
    check_through(e, 0);
    net_free(m);
    res_free(&r);
    atomic_store(&g_proxy.mode, PROXY_WORKS);
    set_system((Setting){0});
}
#endif

/**
 * Check lists of exceptions.
 * @return (void)
 */
static void test_lists(void) {
    static const struct {
        const char *list, *host;
        bool out;
    } all[] = {{"a.example", "a.example", true},   {"a.example", "b.a.example", true},
               {"a.example", "ba.example", false}, {".a.example, c.example", "x.c.example", true},
               {"*", "a.example", true},           {"", "a.example", false},
               {"10.0.0.0/8", "10.9.9.9", true},   {"10.0.0.0/8", "11.9.9.9", false},
               {"10.0.0.0/33", "10.0.0.0", false}, {"0.0.0.0/0", "8.8.8.8", true},
               {"0.0.0.0/0", "name", false},       {"fe80::/10", "[fe80::1]", true},
               {"fe80::/10", "fec0::1", false},    {"/8;10/", "10.0.0.1", false}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        CHECK(os_proxy_except(str_c(all[i].list), str_c(all[i].host)) == all[i].out);
}

/**
 * Check which hosts go past a proxy that was chosen.
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_past(Str how) {
    static const struct {
        const char *list, *host;
        bool past;
    } all[] = {{"a.example", "a.example", true},
               {"a.example", "b.a.example", false},
               {"a.example", "A.Example.", true},
               {".a.example", "b.a.example", true},
               {".a.example", "a.example", false},
               {".a.example", "ba.example", false},
               {"*.a.example", "b.a.example", true},
               {"*a*e", "xaxe", true},
               {"*a*e", "xaxex", false},
               {"x; b , a.example", "a.example", true},
               {"", "a.example", false},
               {",;", "a.example", false},
               {"<local>", "box", true},
               {"<local>", "a.example", false},
               {"<-loopback>", "a.example", false},
               {"10.0.*", "10.0.3.4", true}};

    Net* n = net_new(&(NetConfig){0});
    net_set_proxy(n, how);
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        CHECK(net_set_proxy_past(n, str_c(all[i].list)));
        if (net_dns_hides(n, str_c(all[i].host)) == all[i].past)
            printf("%s: %s\n", all[i].list, all[i].host);
        CHECK(net_dns_hides(n, str_c(all[i].host)) != all[i].past);
    }
    static const char* const odd[] = {"10.0.0.0/8",
                                      "a.example:",
                                      "a.example:0",
                                      "a:65536",
                                      "a:1:2",
                                      "ftp://a.example",
                                      ":80",
                                      "http://",
                                      "<local>:80",
                                      "a:8x",
                                      "https://a.example/",
                                      "x;http://<local>"};
    for (size_t i = 0; i < ARRAY_LEN(odd); i++)
        CHECK(!net_set_proxy_past(n, str_c(odd[i])));
    CHECK(!net_dns_hides(n, S("10.0.3.4")));
    net_set_proxy_past(n, S("*.t.example"));
    const Count c = count();
    check_load(n, U("http://past.elsewhere.example:%d/resp?body=x", web.port), "");
    check_through(c, 1);
    check_load(n, U("http://past.t.example:%d/resp?body=x", web.port), "dns: ");
    CHECK(count().out == c.out + 1 && (is_apart() || count().asked > c.asked));
    net_free(n);
}

/**
 * Check exceptions that are for one scheme or port only: the name stays the proxy's to look up.
 * @param how (Str) the proxy
 * @return (void)
 */
static void test_past_part(Str how) {
    static const struct {
        const char* list;
        bool tls, past;
    } all[] = {{"*.t.example:%d", false, true},           {"*.t.example:%d", true, true},
               {"*.t.example:1", false, false},           {"http://*.t.example", false, true},
               {"http://*.t.example", true, false},       {"https://*.t.example", false, false},
               {"HTTPS://.t.example:%d", true, true},     {"http://part.t.example:%d", false, true},
               {"http://part.t.example:1", false, false}, {"x:1, http://*:%d", false, true}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Net* n         = net_new(&(NetConfig){0});
        const int port = all[i].tls ? tls.port : web.port;
        char list[64];
        snprintf(list, sizeof list, all[i].list, port);
        CHECK(net_set_proxy_past(n, str_c(list)));
        net_set_proxy(n, how);
        CHECK(net_dns_hides(n, S("part.t.example")));
        const Count c = count();
        check_load(n, U("%s://part.t.example:%d/resp?body=x", all[i].tls ? "https" : "http", port),
                   all[i].past ? "dns: " : "");
        CHECK((count().out == c.out) == all[i].past);
        net_free(n);
    }
}

/**
 * Run all tests of proxies.
 * @return (int)
 */
int main(void) {
    apart_begin();
    signal(SIGPIPE, SIG_IGN);
    char path[256];
    Cert ca   = make_cert("ca", NULL, NULL, -3600, 3600);
    Cert cert = make_cert("site", "DNS:*.t.example,DNS:localhost", &ca, -3600, 3600);
    snprintf(path, sizeof path, "%s/ca.pem", temp_dir());
    FILE* f = fopen(path, "w");
    PEM_write_X509(f, ca.x);
    fclose(f);
    setenv("SSL_CERT_FILE", path, 1);
    SSL_CTX* ctx = srv_ctx(&cert, NULL);
    srv_start(&web, serve_http, NULL);
    srv_start(&tls, serve_http, ctx);
    srv_start(&sockets, serve_socket_once, NULL);
    srv_start(&names, serve_names, ctx);
    proxy_start();
    srv_start(&g_secure, proxy_serve, ctx);
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len         = sizeof at;
    const int udp         = socket(AF_INET, SOCK_DGRAM, 0);
    pthread_t counter;
    CHECK(!bind(udp, (struct sockaddr*)&at, len) && !getsockname(udp, (struct sockaddr*)&at, &len));
    udp_port = ntohs(at.sin_port);
    pthread_create(&counter, NULL, count_datagrams, (void*)(intptr_t)udp);
    Net* n    = net_new(&(NetConfig){0});
    Str http  = str_c(strdup(U("http://127.0.0.1:%d", g_proxy.s.port).p)),
        socks = str_c(strdup(U("socks5://localhost:%d", g_proxy.s.port).p));
    test_lists();
    net_set_proxy(n, S("direct"));
    CHECK(!net_dns_hides(n, S("a.example")));
    net_set_proxy(n, http);
    CHECK(net_dns_hides(n, S("a.example")) && !net_dns_hides(n, S("localhost")));
    test_through(n, false);
    test_failures(n, false);
    test_near(n);
    net_set_proxy(n, socks);
    test_through(n, true);
    test_failures(n, true);
    test_change(n, socks);
    test_udp(n, http);
    test_login(http, "proxy: it wants a kind of login");
    test_login(socks, NULL);
    for (ProxyEnding e = ENDS_LENGTH; e < ENDINGS; e++) {
        test_password(http, PROXY_DIGEST, e);
        test_password(http, PROXY_NTLM, e);
        test_negotiate(http, e);
    }
    test_past(http);
    test_past_part(http);
    test_login_held(http);
    test_login_held(socks);
    test_login_preflight(http);
    test_login_preflight(socks);
    test_nowhere(n);
    test_noise(n);
    test_trial(http);
    test_secure(n, g_secure.port);
    test_issuer(http, &ca);
#ifdef __APPLE__
    test_system(n);
    test_script();
    test_script_slow();
    test_issuer_direct(&ca);
    test_issuer_kept(&ca);
    test_dns_ways();
#endif
    net_free(n);
    shutdown(udp, SHUT_RDWR);
    close(udp);
    srv_stop(&g_proxy.s);
    srv_stop(&g_secure);
    srv_stop(&web);
    srv_stop(&tls);
    srv_stop(&sockets);
    srv_stop(&names);
    buf_free(&g_proxy.noise);
    free((char*)http.p);
    free((char*)socks.p);
    SSL_CTX_free(ctx);
    cert_free(&cert);
    cert_free(&ca);
    remove(path);
    SRV_CHECKS();
    TEST_DONE();
}
