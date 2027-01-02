#include "../../src/net/http.h"
#include "apart.h"
#include "ech_keys.h"
#include "http_server.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <openssl/ech.h>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

enum { A = 1, AAAA = 28, HTTPS = 65, OPT = 41 };

static atomic_int sent_named, sent_covered;
static atomic_int system_asked, carried, port_443, port_shut, stalls, shuts;
static int stuck[2];
static atomic_int asked[4];
static atomic_int mode;
static Buf ech_list;

enum { WELL, BROKEN, SILENT, GARBAGE, KEYS_SLOW, KEYS_LOST, ENDPOINT_STUCK };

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

enum { SHUT_HOST = 8, STALL_HOST = 9 };

/**
 * Put a pipe that takes no more in the place of a socket, so that its connection never ends.
 * @param fd (int)
 * @return (int)
 */
static int never_connect(int fd) {
    atomic_fetch_add(&stalls, 1);
    dup2(stuck[1], fd);
    errno = EINPROGRESS;
    return -1;
}

/**
 * Connect, but to our own servers when the port is that of HTTPS.
 * @param fd (int)
 * @param a (const struct sockaddr*)
 * @param n (socklen_t)
 * @return (int)
 */
int connect(int fd, const struct sockaddr* a, socklen_t n) {
    struct sockaddr_in to = {0};
    if (a->sa_family == AF_INET) {
        memcpy(&to, a, sizeof to);
        u8 last = ((const u8*)&to.sin_addr)[3];
        if (to.sin_port == htons(443) && last == STALL_HOST)
            return never_connect(fd);
        if (to.sin_port == htons(443) && last == SHUT_HOST) {
            to.sin_port        = htons((u16)atomic_load(&port_shut));
            to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else if (to.sin_port == htons(443))
            to.sin_port = htons((u16)atomic_load(&port_443));
        a = (const struct sockaddr*)&to;
    }
#ifdef __APPLE__
    sa_endpoints_t ends = {.sae_dstaddr = a, .sae_dstaddrlen = n};
    return connectx(fd, &ends, SAE_ASSOCID_ANY, 0, NULL, 0, NULL, NULL);
#else
    return (int)syscall(SYS_connect, fd, a, n);
#endif
}

/**
 * Write, and count the writes that show the name of the late site or its public name in the clear.
 * @param fd (int)
 * @param p (const void*)
 * @param n (size_t)
 * @return (ssize_t)
 */
ssize_t write(int fd, const void* p, size_t n) {
    Str s = str_n(p, n);
    if (str_find(s, S("late.hidden.example")) >= 0)
        atomic_fetch_add(&sent_named, 1);
    if (str_find(s, S("cover.test")) >= 0)
        atomic_fetch_add(&sent_covered, 1);
    return writev(fd, &(struct iovec){(void*)p, n}, 1);
}

/**
 * Append a number of two bytes.
 * @param b (Buf*)
 * @param v (size_t)
 * @return (void)
 */
static void put16(Buf* b, size_t v) { buf_put(b, (u8[]){(u8)(v >> 8), (u8)v}, 2); }

/**
 * Append a record about the name in the question.
 * @param b (Buf*)
 * @param type (int)
 * @param ttl (int)
 * @param data (Str)
 * @return (void)
 */
static void put_record(Buf* b, int type, int ttl, Str data) {
    put16(b, 0xc00c);
    put16(b, (size_t)type);
    put16(b, 1);
    put16(b, 0);
    put16(b, (size_t)ttl);
    put16(b, data.n);
    buf_puts(b, data);
}

/**
 * Read the name and the type in a question, and check the rest of it.
 * @param q (Str)
 * @param name (Buf*)
 * @return (int) the type
 */
static int read_question(Str q, Buf* name) {
    const u8* p = (const u8*)q.p;
    size_t i    = 12;
    SCHECK(q.n % 128 == 0 && !p[0] && !p[1] && p[2] == 1 && !p[3] && p[5] == 1 && p[11] == 1);
    while (i < q.n && p[i]) {
        if (name->n)
            buf_putc(name, '.');
        buf_puts(name, str_sub(q, i + 1, i + 1 + p[i]));
        i += p[i] + 1u;
    }
    SCHECK(i + 16 < q.n && p[i + 5] == 0 && p[i + 6] == 0 && p[i + 7] == OPT);
    return p[i + 1] << 8 | p[i + 2];
}

/**
 * Write the data of the HTTPS record of a name that has one.
 * @param name (Str)
 * @param rr (Buf*)
 * @return (void)
 */
static void put_service(Str name, Buf* rr) {
    if (str_eq(name, S("dead.plain.example"))) {
        buf_put(rr, "\0\1\4dead\6target\7example\0\0\1\0\3\2h3", 30);
        return;
    }
    if (str_eq(name, S("alias.hidden.example"))) {
        buf_put(rr, "\0\0\3svc\6target\7example\0", 22);
        return;
    }
    if (str_eq(name, S("stall.hidden.example"))) {
        buf_put(rr, "\0\0\5stall\6target\7example\0", 24);
        return;
    }
    if (str_eq(name, S("shut.hidden.example"))) {
        buf_put(rr, "\0\0\4shut\6target\7example\0", 23);
        return;
    }
    if (str_eq(name, S("wrong.hidden.example"))) {
        buf_put(rr, "\0\0\5wrong\6target\7example\0", 24);
        return;
    }
    buf_put(rr, "\0\1", 2);
    if (str_eq(name, S("moved.hidden.example")))
        buf_put(rr, "\3svc\6target\7example\0", 20);
    else if (str_eq(name, S("dead.hidden.example")))
        buf_put(rr, "\4dead\6target\7example\0", 21);
    else if (str_eq(name, S("late.hidden.example")))
        buf_put(rr, "\4late\6target\7example\0", 21);
    else if (str_eq(name, S("void.hidden.example")))
        buf_put(rr, "\4void\7missing\7example\0", 22);
    else
        buf_putc(rr, 0);
    buf_put(rr, "\0\1\0\3\2h2", 7);
    if (str_eq(name, S("carried.hidden.example"))) {
        buf_put(rr, "\0\3\0\2", 4);
        put16(rr, (size_t)atomic_load(&carried));
    }
    put16(rr, 5);
    put16(rr, ech_list.n);
    buf_puts(rr, buf_str(&ech_list));
}

/**
 * Tell for how long records hold: shortly where a test waits for them to run out.
 * @return (int) seconds
 */
static int record_ttl(void) {
    int how = atomic_load(&mode);
    return how == KEYS_SLOW || how == ENDPOINT_STUCK ? 1 : 60;
}

/**
 * Write the answer to a question of the stand-in name server.
 * @param q (Str)
 * @param o (Buf*)
 * @return (void)
 */
static void answer(Str q, Buf* o) {
    int ttl  = record_ttl();
    Buf name = {0}, rr = {0};
    int type  = read_question(q, &name);
    bool none = str_ends(buf_str(&name), S("missing.example"));
    bool keys = str_ends(buf_str(&name), S("hidden.example"));
    atomic_fetch_add(&asked[type == A ? 0 : type == AAAA ? 1 : type == HTTPS ? 2 : 3], 1);
    bool alias = str_eq(buf_str(&name), S("alias.hidden.example"));
    bool moved = str_eq(buf_str(&name), S("moved.hidden.example"));
    bool dead  = str_eq(buf_str(&name), S("dead.target.example"));
    bool plain = str_eq(buf_str(&name), S("dead.plain.example"));
    bool stall = str_eq(buf_str(&name), S("stall.target.example"));
    bool shut  = str_eq(buf_str(&name), S("shut.target.example")) ||
                 str_eq(buf_str(&name), S("wrong.target.example"));
    keys |= stall || shut || str_eq(buf_str(&name), S("svc.target.example"));
    bool one = !none && ((type == A && !alias && !moved && !dead) || (type == AAAA && dead) ||
                         (type == HTTPS && (keys || plain)));
    put16(o, 0);
    put16(o, none ? 0x8183 : 0x8180);
    put16(o, 1);
    put16(o, one);
    put16(o, 0);
    put16(o, 0);
    size_t end = 12 + name.n + 2 + 4;
    buf_puts(o, str_sub(q, 12, end));
    u8 v4[4] = {127, 0, 0, stall ? STALL_HOST : shut ? SHUT_HOST : 1};
    if (one && type == A)
        put_record(o, A, ttl, str_n((const char*)v4, sizeof v4));
    else if (one && type == AAAA)
        put_record(o, AAAA, ttl, S("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\1"));
    else if (one) {
        put_service(buf_str(&name), &rr);
        put_record(o, HTTPS, ttl, buf_str(&rr));
    }
    buf_free(&rr);
    buf_free(&name);
}

/**
 * Delay or lose the answer to a question, as the mode says.
 * @param p (Peer*)
 * @param how (int) the mode
 * @param q (Str) the question
 * @return (int) the way to answer
 */
static int hold_back(Peer* p, int how, Str q) {
    Buf name  = {0};
    int type  = read_question(q, &name);
    bool keys = (how == KEYS_SLOW || how == KEYS_LOST) && type == HTTPS;
    bool late = str_eq(buf_str(&name), S("late.target.example"));
    buf_free(&name);
    while (how == ENDPOINT_STUCK && late && atomic_load(&mode) == how && !atomic_load(&p->s->stop))
        usleep(10000);
    if (keys && how == KEYS_LOST) {
        atomic_fetch_add(&asked[2], 1);
        how = BROKEN;
    }
    if (keys && how == KEYS_SLOW)
        usleep(1200000);
    return how;
}

/**
 * Be a name server.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_names(Peer* p) {
    Buf carry = {0};
    SReq r;
    for (bool on = true; on && peer_request(p, &r, &carry);) {
        Buf body = {0}, o = {0};
        int how = atomic_load(&mode);
        SCHECK(str_eq(r.method, S("POST")) && str_eq(r.path, S("/dns-query")) && !r.query.n);
        SCHECK(r.h.h.n == 5);
        SCHECK(!headers_get(&r.h.h, S("Cookie")).n && !headers_get(&r.h.h, S("User-Agent")).n);
        SCHECK(str_eq(headers_get(&r.h.h, S("Content-Type")), S("application/dns-message")));
        how = hold_back(p, how, buf_str(&r.body));
        if (how == WELL || how == KEYS_SLOW || how == KEYS_LOST || how == ENDPOINT_STUCK)
            answer(buf_str(&r.body), &body);
        else if (how == GARBAGE)
            for (int i = 0; i < 300; i++)
                buf_putc(&body, (char)(i * 37));
        while (how == SILENT && atomic_load(&mode) == SILENT && !atomic_load(&p->s->stop))
            usleep(10000);
        buf_printf(&o, "HTTP/1.1 %d X\r\nContent-Length: %zu\r\n\r\n", how == BROKEN ? 500 : 200,
                   body.n);
        buf_puts(&o, buf_str(&body));
        on = peer_write(p, buf_str(&o));
        buf_free(&body);
        buf_free(&o);
        sreq_free(&r);
    }
    buf_free(&carry);
}

/**
 * Load an address from a page of a site.
 * @param n (Net*)
 * @param url (Str)
 * @param site (Str) origin of the page in the address bar; empty: it is the address itself
 * @return (Res)
 */
static Res load(Net* n, Str url, Str site) {
    return get(n, (NetFetch){.url        = url,
                             .origin     = site,
                             .top_origin = site,
                             .cache      = CACHE_NO_STORE,
                             .mode       = site.n ? MODE_NO_CORS : MODE_NAVIGATE,
                             .dest       = site.n ? S("image") : S("document")});
}

/**
 * Check how often the name server was asked since the last time.
 * @param names (int)
 * @return (void)
 */
static void check_asked(int names) {
    for (int i = 0; i < 3; i++)
        CHECK(atomic_exchange(&asked[i], 0) == names);
    CHECK(!atomic_load(&asked[3]));
}

/**
 * Check which addresses can be those of a name server, and those we know.
 * @return (void)
 */
static void test_choice(void) {
    static const char* const bad[] = {
        "",         "http://dns.example/dns-query", "dns.example", "https://a:b@dns.example/",
        "https://", "https://dns.example:25/",      "about:blank"};
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        CHECK(!net_dns_url_ok(str_c(bad[i])));
    CHECK(net_dns_url_ok(S("https://dns.example/dns-query{?dns}")));
    CHECK(net_dns_url_ok(S("https://9.9.9.9:5053/dns-query")));
    size_t k = 0;
    for (const NetDns* d; (d = net_dns_known(k)); k++)
        CHECK(net_dns_url_ok(str_c(d->url)) && d->name[0] && d->about[0]);
    CHECK(k >= 3);
}

/**
 * Check a question: always the same but for the name, and of a size that says little.
 * @return (void)
 */
static void test_question(void) {
    Buf a = {0}, b = {0}, longest = {0};
    CHECK(doh_question(S("a.example"), A, &a) && a.n == 128);
    CHECK(doh_question(S("a.example."), A, &b));
    CHECK_STR(buf_str(&a), buf_str(&b));
    b.n = 0;
    CHECK(!doh_question(S("a..example"), A, &b) && !doh_question(S(""), A, &b));
    CHECK(!doh_question(S("."), A, &b));
    for (int i = 0; i < 64; i++)
        buf_putc(&longest, 'x');
    b.n = 0;
    CHECK(!doh_question(buf_str(&longest), A, &b));
    longest.n = 0;
    while (longest.n < 253)
        buf_putc(&longest, longest.n % 50 == 49 ? '.' : 'x');
    b.n = 0;
    CHECK(doh_question(buf_str(&longest), HTTPS, &b) && b.n == 384);
    buf_puts(&longest, S("x"));
    CHECK(!doh_question(buf_str(&longest), HTTPS, &b));
    buf_free(&a);
    buf_free(&b);
    buf_free(&longest);
}

/**
 * Tell whether a name of the local network is looked up in this process, as always on Linux.
 * @return (bool)
 */
static bool asks_here(void) {
#ifdef __linux__
    return true;
#else
    return !is_apart();
#endif
}

/**
 * Look names up at the server: once for each site, and never at the system.
 * @param n (Net*)
 * @param web (int) port of a site
 * @return (void)
 */
static void test_lookups(Net* n, int web) {
    static const char* const tops[] = {"http://one.test", "http://one.test", "http://two.test"};
    for (int i = 0; i < 3; i++) {
        Res r = load(n, U("http://cdn.example:%d/resp?body=ok&h=Connection:close", web),
                     str_c(tops[i]));
        CHECK_STR(str_c(r.err), S(""));
        res_free(&r);
        check_asked(i != 1);
    }
    net_clear_data(n, true, false);
    Res r =
        load(n, U("http://cdn.example:%d/resp?body=ok&h=Connection:close", web), str_c(tops[0]));
    CHECK_STR(str_c(r.err), S(""));
    res_free(&r);
    check_asked(1);
    r = load(n, U("http://www.missing.example:%d/", web), S(""));
    CHECK_STR(str_c(r.err), S("dns: host not found"));
    res_free(&r);
    check_asked(1);
    CHECK(!atomic_load(&system_asked));
    r = load(n, U("http://printer.local:%d/", web), S(""));
    CHECK_STR(str_c(r.err), S("dns: host not found"));
    res_free(&r);
    check_asked(0);
    CHECK(atomic_exchange(&system_asked, 0) == asks_here());
}

/**
 * Check that names are not shown to the system when the server fails, whatever it does.
 * @param n (Net*)
 * @param web (int) port of a site
 * @return (void)
 */
static void test_failures(Net* n, int web) {
    static const int ways[] = {BROKEN, GARBAGE, SILENT};
    for (size_t i = 0; i < ARRAY_LEN(ways); i++) {
        atomic_store(&mode, ways[i]);
        f64 before = now_ms();
        Res r      = load(n, U("http://f%zu.example:%d/", i, web), S(""));
        CHECK_STR(str_c(r.err), S("dns: the encrypted name server did not answer"));
        CHECK(now_ms() - before < 12000);
        res_free(&r);
    }
    atomic_store(&mode, WELL);
    CHECK(!atomic_load(&system_asked));
    for (int i = 0; i < 3; i++)
        atomic_store(&asked[i], 0);
}

/**
 * Check that the names on the user's list go the system's way, and no others.
 * @param n (Net*)
 * @param web (int) port of a site
 * @return (void)
 */
static void test_past(Net* n, int web) {
    static const struct {
        const char* host;
        bool past;
    } of[] = {{"git.corp.example", true},
              {"corp.example", true},
              {"a.b.Vpn.example", true},
              {"notcorp.example", false},
              {"corp.example.other.example", false}};

    net_set_dns_past(n, S("corp.example, *.vpn.example"));
    atomic_store(&system_asked, 0);
    for (size_t i = 0; i < ARRAY_LEN(of); i++) {
        CHECK(net_dns_hides(n, str_c(of[i].host)) == !of[i].past);
        Res r = load(n, U("http://%s:%d/", of[i].host, web), S(""));
        res_free(&r);
        check_asked(!of[i].past);
        CHECK(atomic_exchange(&system_asked, 0) == (of[i].past && !is_apart()));
    }
    net_set_dns_past(n, S(""));
    CHECK(net_dns_hides(n, S("git.corp.example")));
    Res r = load(n, U("http://git.corp.example:%d/resp?body=ok", web), S(""));
    CHECK_STR(str_c(r.err), S(""));
    res_free(&r);
    check_asked(1);
}

/**
 * Check why the system found no name; without a network it says that nobody answered.
 * @param err (Str)
 * @return (void)
 */
static void check_system(Str err) {
    if (!is_apart() || !str_eq(err, S("dns: name server did not answer")))
        CHECK_STR(err, S("dns: host not found"));
}

/**
 * Check that a server that is gone, or no address at all, lets no name out either.
 * @param n (Net*)
 * @param web (int) port of a site
 * @return (void)
 */
static void test_nowhere(Net* n, int web) {
    static const char* const at[] = {"https://127.0.0.1:59998/dns-query", "nonsense"};
    for (size_t i = 0; i < ARRAY_LEN(at); i++) {
        CHECK(net_dns_url_ok(str_c(at[i])) == !i);
        net_set_dns(n, str_c(at[i]));
        Res r = load(n, U("http://cdn.example:%d/", web), S(""));
        CHECK_STR(str_c(r.err), S("dns: the encrypted name server did not answer"));
        res_free(&r);
        CHECK(!atomic_load(&system_asked));
    }
    net_set_dns(n, S(""));
    Res r = load(n, U("http://cdn.example:%d/", web), S(""));
    check_system(str_c(r.err));
    res_free(&r);
    CHECK(atomic_exchange(&system_asked, 0) == !is_apart());
    check_asked(0);
}

/**
 * Change the server over and over while names are looked up, and forget what was found in between:
 * every load ends, once.
 * @param n (Net*)
 * @param names (int) port of the name server
 * @param web (int) port of a site
 * @return (void)
 */
static void test_haste(Net* n, int names, int web) {
    enum { LOADS = 60 };

    Res r[LOADS] = {0};
    for (int i = 0; i < LOADS; i++) {
        net_set_dns(n, i % 3 ? U("https://localhost:%d/dns-query", names) : S(""));
        res_start(n,
                  (NetFetch){.url  = U("http://h%d.example:%d/resp?body=ok", i % 7, web),
                             .mode = MODE_NAVIGATE},
                  &r[i]);
        if (i % 5 == 4)
            net_clear_data(n, true, false);
        if (i % 4 == 3)
            usleep(3000);
    }
    for (int i = 0; i < LOADS; i++) {
        CHECK(res_spin(n, &r[i].done, 15000));
        if (r[i].err[0])
            check_system(str_c(r[i].err));
        res_free(&r[i]);
    }
    atomic_store(&system_asked, 0);
    for (int i = 0; i < 3; i++)
        atomic_store(&asked[i], 0);
}

/**
 * Note both names in a hello, and answer.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_hidden(Peer* p) {
    char *inner = NULL, *outer = NULL;
    SCHECK(SSL_ech_get1_status(p->ssl, &inner, &outer) == SSL_ECH_STATUS_SUCCESS);
    SCHECK(inner && outer && str_ends(str_c(inner), S(".hidden.example")) &&
           !strcmp(outer, "cover.test"));
    OPENSSL_free(inner);
    OPENSSL_free(outer);
    serve_http(p);
}

/**
 * Load from the hidden site, which only answers a hello that hides its name.
 * @param n (Net*)
 * @return (void)
 */
static void load_hidden(Net* n) {
    Res r = load(n, S("https://www.hidden.example/resp?body=hidden&h=Connection:close"), S(""));
    CHECK_STR(str_c(r.err), S(""));
    CHECK_STR(buf_str(&r.body), S("hidden"));
    res_free(&r);
}

/**
 * Check that the very first connection to a site hides its name when the name server has its keys,
 * also when that answer comes late, and that a later lookup without it forgets none.
 * @param n (Net*)
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_hidden(Net* n, const Cert* ca) {
    Cert cert           = make_cert("s", "DNS:www.hidden.example", ca, -3600, 3600);
    OSSL_ECHSTORE* keys = make_keys(&ech_list);
    SSL_CTX* ctx        = srv_ctx(&cert, NULL);
    Srv s;
    SSL_CTX_set1_echstore(ctx, keys);
    srv_start(&s, serve_hidden, ctx);
    atomic_store(&port_443, s.port);
    load_hidden(n);
    check_asked(1);
    net_clear_data(n, true, false);
    atomic_store(&mode, KEYS_SLOW);
    load_hidden(n);
    check_asked(1);
    os_sleep(10500);
    atomic_store(&mode, KEYS_LOST);
    load_hidden(n);
    check_asked(1);
    atomic_store(&mode, WELL);
    srv_stop(&s);
    SSL_CTX_free(ctx);
    OSSL_ECHSTORE_free(keys);
    cert_free(&cert);
}

/**
 * Load from an address whose site only answers a hello that hides its name.
 * @param n (Net*)
 * @param url (Str)
 * @return (void)
 */
static void load_named(Net* n, Str url) {
    Res r = load(n, url, S(""));
    CHECK_STR(str_c(r.err), S(""));
    CHECK_STR(buf_str(&r.body), S("hidden"));
    res_free(&r);
}

/**
 * Check that the name stays hidden on other ports, behind an alias and at an endpoint with another
 * name, each from the first connection on.
 * @param n (Net*)
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_elsewhere(Net* n, const Cert* ca) {
    Cert cert           = make_cert("e",
                                    "DNS:port.hidden.example,DNS:alias.hidden.example,"
                                    "DNS:moved.hidden.example,DNS:carried.hidden.example",
                                    ca, -3600, 3600);
    OSSL_ECHSTORE* keys = make_keys(&ech_list);
    SSL_CTX* ctx        = srv_ctx(&cert, NULL);
    Srv s;
    SSL_CTX_set1_echstore(ctx, keys);
    srv_start(&s, serve_hidden, ctx);
    atomic_store(&port_443, s.port);
    load_named(n, U("https://port.hidden.example:%d/resp?body=hidden&h=Connection:close", s.port));
    load_named(n, S("https://alias.hidden.example/resp?body=hidden&h=Connection:close"));
    load_named(n, S("https://moved.hidden.example/resp?body=hidden&h=Connection:close"));
    atomic_store(&carried, s.port);
    atomic_store(&port_443, 1);
    load_named(n, S("https://carried.hidden.example/resp?body=hidden&h=Connection:close"));
    srv_stop(&s);
    SSL_CTX_free(ctx);
    OSSL_ECHSTORE_free(keys);
    cert_free(&cert);
}

/**
 * Take a hello, and answer with what is no TLS.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_garbage(Peer* p) {
    char hello[512];
    atomic_fetch_add(&shuts, 1);
    SCHECK(peer_read(p, hello, sizeof hello) > 0);
    peer_write(p, S("this is not TLS\r\n"));
}

/**
 * Count a handshake that reaches the endpoint (SSL_CTX_set_client_hello_cb).
 * @param s (SSL*)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int note_shut(SSL* s, int* alert, void* arg) {
    atomic_fetch_add(&shuts, 1);
    return SSL_CLIENT_HELLO_SUCCESS;
}

/**
 * Check that a site loads from its own addresses when its alias's endpoint cannot be used.
 * @param n (Net*)
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_alias_fails(Net* n, const Cert* ca) {
    Cert cert                = make_cert("g",
                                         "DNS:stall.hidden.example,DNS:shut.hidden.example,"
                                         "DNS:wrong.hidden.example",
                                         ca, -3600, 3600);
    Cert wrong               = make_cert("w", "DNS:other.example", ca, -3600, 3600);
    OSSL_ECHSTORE* keys      = make_keys(&ech_list);
    SSL_CTX* ctx             = srv_ctx(&cert, NULL);
    SSL_CTX* other           = srv_ctx(&wrong, NULL);
    const char* const shut[] = {"https://shut.hidden.example/resp?body=hidden&h=Connection:close",
                                "https://wrong.hidden.example/resp?body=hidden&h=Connection:close"};
    Srv own, bad;
    SSL_CTX_set1_echstore(ctx, keys);
    SSL_CTX_set_client_hello_cb(other, note_shut, NULL);
    srv_start(&own, serve_hidden, ctx);
    atomic_store(&port_443, own.port);
    CHECK(!pipe(stuck) && !fcntl(stuck[1], F_SETFL, O_NONBLOCK));
    while (write(stuck[1], "full", 1) == 1)
        continue;
    net_clear_data(n, true, false);
    f64 from = now_ms();
    load_named(n, S("https://stall.hidden.example/resp?body=hidden&h=Connection:close"));
    f64 took = now_ms() - from;
    close(stuck[0]);
    close(stuck[1]);
    CHECK(atomic_load(&stalls) == 1 && took > ALT_TIMEOUT_MS - 1000 && took < CONNECT_TIMEOUT_MS);
    for (int i = 0; i < 2; i++) {
        srv_start(&bad, i ? serve_http : serve_garbage, i ? other : NULL);
        atomic_store(&port_shut, bad.port);
        atomic_store(&shuts, 0);
        net_clear_data(n, true, false);
        load_named(n, str_c(shut[i]));
        CHECK(atomic_load(&shuts) == 1);
        srv_stop(&bad);
    }
    srv_stop(&own);
    SSL_CTX_free(ctx);
    SSL_CTX_free(other);
    OSSL_ECHSTORE_free(keys);
    cert_free(&cert);
    cert_free(&wrong);
}

/**
 * Count the hellos that reach a site (SSL_CTX_set_client_hello_cb).
 * @param s (SSL*)
 * @param alert (int*)
 * @param arg (void*) atomic_int
 * @return (int)
 */
static int note_hello(SSL* s, int* alert, void* arg) {
    atomic_fetch_add((atomic_int*)arg, 1);
    return SSL_CLIENT_HELLO_SUCCESS;
}

/**
 * Check that a hung endpoint lookup delays a site only as for keys, and which keys it gets.
 * @param n (Net*)
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_late_endpoint(Net* n, const Cert* ca) {
    Cert cert           = make_cert("l", "DNS:late.hidden.example,DNS:cover.test", ca, -3600, 3600);
    OSSL_ECHSTORE* keys = make_keys(&ech_list);
    OSSL_ECHSTORE* other;
    SSL_CTX* ctx      = srv_ctx(&cert, NULL);
    Str url           = S("https://late.hidden.example/resp?body=hidden&h=Connection:close");
    atomic_int hellos = 0;
    Srv s;
    SSL_CTX_set1_echstore(ctx, keys);
    SSL_CTX_set_client_hello_cb(ctx, note_hello, &hellos);
    srv_start(&s, serve_hidden, ctx);
    atomic_store(&port_443, s.port);
    net_clear_data(n, true, false);
    atomic_store(&mode, ENDPOINT_STUCK);
    atomic_store(&sent_named, 0);
    atomic_store(&sent_covered, 0);
    for (int i = 0; i < 4; i++) {
        if (i == 1) {
            os_sleep(10500);
            buf_free(&ech_list);
            other = make_keys(&ech_list);
        } else if (i == 2)
            SSL_CTX_set1_echstore(ctx, other);
        atomic_store(&hellos, 0);
        f64 from = now_ms();
        load_named(n, url);
        f64 took = now_ms() - from;
        CHECK(i < 2 ? took > 1500 && took < 4000 : took < 4000);
        CHECK(atomic_load(&hellos) == (i == 2 ? 2 : 1));
    }
    CHECK(!atomic_load(&sent_named) && atomic_load(&sent_covered) >= 5);
    atomic_store(&mode, WELL);
    os_sleep(100);
    srv_stop(&s);
    SSL_CTX_free(ctx);
    OSSL_ECHSTORE_free(keys);
    OSSL_ECHSTORE_free(other);
    cert_free(&cert);
}

static atomic_int readable;

/**
 * Count the hellos that show the name of a site (SSL_CTX_set_client_hello_cb).
 * @param s (SSL*)
 * @param alert (int*)
 * @param arg (void*)
 * @return (int)
 */
static int note_name(SSL* s, int* alert, void* arg) {
    const u8* b = NULL;
    size_t n    = 0;
    if (SSL_client_hello_get0_ext(s, 0, &b, &n) &&
        str_find(str_n((const char*)b, n), S("dead")) >= 0)
        atomic_fetch_add(&readable, 1);
    return SSL_CLIENT_HELLO_SUCCESS;
}

/**
 * Tell until when the endpoint of a host is left alone; only while the network is idle.
 * @param n (Net*)
 * @param host (Str)
 * @return (f64) 0 when it is not, or there is no such host
 */
static f64 skipped_until(Net* n, Str host) {
    f64 until = 0;
    for (size_t i = 0; i < n->groups.cap; i++) {
        const Group* g = n->groups.ents[i].used ? n->groups.ents[i].val : NULL;
        if (g && str_eq(g->host, host))
            until = MAX(until, g->alt_off_until);
    }
    return until;
}

/**
 * Check that a site whose record names a dead endpoint loads from its own addresses.
 * @param n (Net*)
 * @param ca (const Cert*)
 * @return (void)
 */
static void test_dead_endpoint(Net* n, const Cert* ca) {
    Cert cert          = make_cert("f",
                                   "DNS:dead.hidden.example,DNS:void.hidden.example,"
                                   "DNS:dead.plain.example,DNS:cover.test",
                                   ca, -3600, 3600);
    Cert own           = make_cert("o", "DNS:dead.hidden.example", ca, -3600, 3600);
    OSSL_ECHSTORE* old = make_keys(&ech_list);
    buf_free(&ech_list);
    OSSL_ECHSTORE* keys = make_keys(&ech_list);
    Str hidden          = S("https://dead.hidden.example/resp?body=hidden&h=Connection:close");
    for (int i = 0; i < 2; i++) {
        SSL_CTX* ctx = srv_ctx(&cert, NULL);
        Srv s;
        SSL_CTX_set1_echstore(ctx, i ? old : keys);
        srv_start(&s, serve_hidden, ctx);
        atomic_store(&port_443, s.port);
        net_clear_data(n, true, false);
        load_named(n, hidden);
        load_named(n, S("https://void.hidden.example/resp?body=hidden&h=Connection:close"));
        srv_stop(&s);
        SSL_CTX_free(ctx);
    }
    SSL_CTX* plain = srv_ctx(&cert, NULL);
    Srv s;
    srv_start(&s, serve_http, plain);
    atomic_store(&port_443, s.port);
    net_clear_data(n, true, false);
    load_named(n, S("https://dead.plain.example/resp?body=hidden&h=Connection:close"));
    CHECK(skipped_until(n, S("dead.plain.example")) > 0);
    net_forget_site(n, S("plain.example"));
    Res after = load(n, U("https://127.0.0.1:%d/", s.port), S(""));
    res_free(&after);
    CHECK(skipped_until(n, S("dead.plain.example")) == 0);
    srv_stop(&s);
    SSL_CTX_free(plain);
    SSL_CTX* without = srv_ctx(&own, NULL);
    SSL_CTX_set_client_hello_cb(without, note_name, NULL);
    srv_start(&s, serve_http, without);
    atomic_store(&port_443, s.port);
    net_clear_data(n, true, false);
    Res r = load(n, hidden, S(""));
    CHECK(r.err[0] && !r.body.n && !atomic_load(&readable));
    res_free(&r);
    srv_stop(&s);
    SSL_CTX_free(without);
    OSSL_ECHSTORE_free(keys);
    OSSL_ECHSTORE_free(old);
    cert_free(&cert);
    cert_free(&own);
}

/**
 * Take a record of a message (HttpsRrFn).
 * @param ud (void*) counts bytes
 * @param d (Str)
 * @return (void)
 */
static void eat(void* ud, Str d) {
    HttpsRecord r;
    *(size_t*)ud += d.n;
    if (https_rr_read(d, 443, &r) && r.ech.n)
        *(size_t*)ud += (u8)r.ech.p[r.ech.n - 1];
}

/**
 * Read damaged answers of a name server.
 * @return (void)
 */
static void test_damaged(void) {
    Buf q = {0}, good = {0};
    size_t sum = 0;
    u32 s      = 7, code, ttl;
    CHECK(doh_question(S("www.hidden.example"), HTTPS, &q));
    answer(buf_str(&q), &good);
    ttl = UINT32_MAX;
    CHECK(dns_message(buf_str(&good), HTTPS, &code, &ttl, eat, &sum) && !code && ttl == 60 && sum);
    for (int i = 0; i < 300000; i++) {
        char* p  = xmalloc(good.n);
        size_t n = good.n;
        memcpy(p, good.p, n);
        for (int k = 0; k < 1 + i % 4; k++) {
            s               = s * 1664525 + 1013904223;
            p[(s >> 8) % n] = (char)(s >> 24);
        }
        n -= i % 3 ? 0 : (s >> 12) % n;
        char* cut = xmalloc(n + 1);
        memcpy(cut, p, n);
        dns_message(str_n(cut, n), HTTPS, &code, &ttl, eat, &sum);
        free(cut);
        free(p);
    }
    buf_free(&q);
    buf_free(&good);
    for (int i = 0; i < 4; i++)
        atomic_store(&asked[i], 0);
}

/**
 * Run all tests of encrypted DNS.
 * @return (int)
 */
int main(void) {
    apart_begin();
    signal(SIGPIPE, SIG_IGN);
    char path[256];
    Cert ca   = make_cert("ca", NULL, NULL, -3600, 3600);
    Cert cert = make_cert("dns", "DNS:localhost", &ca, -3600, 3600);
    snprintf(path, sizeof path, "%s/ca.pem", temp_dir());
    FILE* f = fopen(path, "w");
    PEM_write_X509(f, ca.x);
    fclose(f);
    setenv("SSL_CERT_FILE", path, 1);
    SSL_CTX* ctx = srv_ctx(&cert, NULL);
    Srv names, web;
    srv_start(&names, serve_names, ctx);
    srv_start(&web, serve_http, NULL);
    Net* n = net_new(&(NetConfig){0});
    net_set_dns(n, U("https://localhost:%d/dns-query{?dns}", names.port));
    test_choice();
    test_question();
    test_lookups(n, web.port);
    test_failures(n, web.port);
    test_past(n, web.port);
    if (!is_apart()) {
        test_hidden(n, &ca);
        buf_free(&ech_list);
        test_elsewhere(n, &ca);
        buf_free(&ech_list);
        test_dead_endpoint(n, &ca);
        buf_free(&ech_list);
        test_alias_fails(n, &ca);
        buf_free(&ech_list);
        test_late_endpoint(n, &ca);
    }
    for (int i = 0; i < 4; i++)
        atomic_store(&asked[i], 0);
    test_nowhere(n, web.port);
    test_haste(n, names.port, web.port);
    net_set_dns(n, U("https://localhost:%d/dns-query", names.port));
    atomic_store(&mode, SILENT);
    Res late = {0};
    res_start(n, (NetFetch){.url = S("http://late.example/"), .mode = MODE_NAVIGATE}, &late);
    usleep(200000);
    net_free(n);
    srv_stop(&names);
    srv_stop(&web);
    test_damaged();
    res_free(&late);
    SSL_CTX_free(ctx);
    cert_free(&cert);
    cert_free(&ca);
    buf_free(&ech_list);
    remove(path);
    SRV_CHECKS();
    TEST_DONE();
}
