#include "../../src/net/wire.h"
#include "http_server.h"
#ifdef __APPLE__
#define Point MacPoint
#define Rect MacRect
#include <SystemConfiguration/SystemConfiguration.h>
#undef Point
#undef Rect

typedef struct Fake {
    IpcChannel *main, *child;
    pthread_t serving;
    atomic_int stop;
    bool served;
} Fake;

static _Atomic(IpcChannel*) g_child;
static atomic_int script_asked, script_held;
static const char* script_says = "DIRECT";
static _Atomic(uint64_t) g_frozen;

/**
 * Read the clock of the system, which no test can stop.
 * @return (uint64_t) in nanoseconds
 */
static uint64_t real_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_UPTIME_RAW, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}

/**
 * Give the time, or the one it was stopped at, in the place of the function of the system.
 * @param clock (clockid_t)
 * @return (uint64_t)
 */
uint64_t clock_gettime_nsec_np(clockid_t clock) {
    const uint64_t at = atomic_load(&g_frozen);
    return at ? at : real_ns();
}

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
 * Give settings with a script in the place of those of the system.
 * @param store (SCDynamicStoreRef)
 * @return (CFDictionaryRef)
 */
CFDictionaryRef SCDynamicStoreCopyProxies(SCDynamicStoreRef store) {
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(d, kSCPropNetProxiesProxyAutoConfigEnable, kCFBooleanTrue);
    CFDictionarySetValue(d, kSCPropNetProxiesProxyAutoConfigURLString,
                         CFSTR("http://127.0.0.1:65000/pac"));
    return d;
}

/**
 * NetScripts.start.
 * @param script (Str)
 * @return (void*)
 */
static void* script_start(Str script) { return &script_asked; }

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
    atomic_fetch_add(&script_asked, 1);
    while (atomic_load(&script_held))
        os_sleep(10);
    buf_puts(out, str_c(script_says));
    return 1;
}

/**
 * NetScripts.end.
 * @param s (void*)
 * @return (void)
 */
static void script_end(void* s) {}

/**
 * Answer every request of a Net with the script.
 * @param ud (void*) Fake*
 * @return (void*)
 */
static void* serve_script(void* ud) {
    Fake* f = ud;
    IpcIncoming in;
    Buf none = {0};
    netwire_put_headers(&(Headers){0}, &none);
    while (!atomic_load(&f->stop)) {
        if (ipc_recv(f->child, &in, 10) != IPC_GOT || in.id != WM_START)
            continue;
        const u64 id = ((const WmStart*)in.body)->id;
        ipc_send(f->child, WM_HEAD, 0,
                 &(WmHead){.id = id, .status = 200, .reason = S("OK"), .headers = buf_str(&none)});
        ipc_send(f->child, WM_DATA, 0, &(WmBytes){id, S("the-script")});
        ipc_send(f->child, WM_DONE, 0, &(WmDone){id, S("")});
    }
    buf_free(&none);
    return NULL;
}

/**
 * NetProcess.start: the test is the other end; of a second Net, which gets the script, a thread is.
 * @return (void*)
 */
static void* fake_start(void) {
    IpcHandle h[2];
    CHECK(ipc_pair(h));
    Fake* f   = xcalloc(1, sizeof *f);
    f->main   = ipc_open(h[0], IPC_BROKER, &netwire_protocol);
    f->child  = ipc_open(h[1], IPC_CHILD, &netwire_protocol);
    f->served = atomic_load(&g_child) != NULL;
    if (f->served)
        CHECK(!pthread_create(&f->serving, NULL, serve_script, f));
    else
        atomic_store(&g_child, f->child);
    return f;
}

/**
 * NetProcess.ready.
 * @param p (void*)
 * @return (int)
 */
static int fake_ready(void* p) { return 1; }

/**
 * NetProcess.channel.
 * @param p (void*)
 * @return (IpcChannel*)
 */
static IpcChannel* fake_channel(void* p) { return ((Fake*)p)->main; }

/**
 * NetProcess.number.
 * @param p (void*)
 * @return (i64)
 */
static i64 fake_number(void* p) { return 1; }

/**
 * NetProcess.end.
 * @param p (void*)
 * @return (void)
 */
static void fake_end(void* p) {
    Fake* f = p;
    if (f->served) {
        atomic_store(&f->stop, 1);
        pthread_join(f->serving, NULL);
    } else
        atomic_store(&g_child, NULL);
    ipc_free(f->main);
    ipc_free(f->child);
    free(f);
}

/**
 * Run the Net until it says a certain thing to its process.
 * @param n (Net*)
 * @param id (u32)
 * @param in (IpcIncoming*)
 * @param ms (f64)
 * @return (bool) false: it has not in that time
 */
static bool hear(Net* n, u32 id, IpcIncoming* in, f64 ms) {
    for (const uint64_t until = real_ns() + (uint64_t)(ms * 1e6); real_ns() < until;) {
        net_poll(n);
        while (g_child && ipc_recv(g_child, in, 0) == IPC_GOT)
            if (in->id == id)
                return true;
        os_sleep(5);
    }
    return false;
}

/**
 * Say in a certificate where that of its issuer can be had, and sign it again.
 * @param c (Cert*)
 * @param url (const char*)
 * @param by (const Cert*) whose key signs
 * @return (void)
 */
static void point(Cert* c, const char* url, const Cert* by) {
    char value[128];
    snprintf(value, sizeof value, "caIssuers;URI:%s", url);
    add_ext(c->x, c->x, NID_info_access, value);
    X509_sign(c->x, by->key, EVP_sha256());
}

/**
 * Send the Net certificates to judge and wait until it has.
 * @param n (Net*)
 * @param host (const char*)
 * @param certs (const Cert* const*) that of the server first
 * @param count (size_t)
 * @return (void)
 */
static void send_chain(Net* n, const char* host, const Cert* const* certs, size_t count) {
    Buf chain = {0};
    for (size_t i = 0; i < count; i++) {
        u8* der       = NULL;
        const int len = i2d_X509(certs[i]->x, &der);
        ser_str(&chain, str_n((char*)der, (size_t)len));
        OPENSSL_free(der);
    }
    IpcIncoming in;
    ipc_send(g_child, WM_TRUST, 0, &(WmTrust){str_c(host), buf_str(&chain)});
    CHECK(hear(n, WM_TRUSTED, &in, 10000));
    buf_free(&chain);
}

/**
 * Show the Net a certificate of an absent issuer that says where to get that one's.
 * @param n (Net*)
 * @return (void)
 */
static void show(Net* n) {
    Cert ca   = make_cert("ca", NULL, NULL, -3600, 3600);
    Cert leaf = make_cert("leaf", "DNS:site.t.example", &ca, -3600, 3600);
    point(&leaf, "http://link.t.example:81/link.cer", &ca);
    send_chain(n, "site.t.example", (const Cert*[]){&leaf}, 1);
    cert_free(&leaf);
    cert_free(&ca);
}

/**
 * Show the Net the certificate of a server that says where to get that of its absent issuer.
 * @param n (Net*)
 * @param server (const char*)
 * @param host (const char*) that the certificate names
 * @return (void)
 */
static void name(Net* n, const char* server, const char* host) {
    char san[80], url[100];
    snprintf(san, sizeof san, "DNS:%s", server);
    snprintf(url, sizeof url, "http://%s:81/c", host);
    Cert ca   = make_cert("ca", NULL, NULL, -3600, 3600);
    Cert leaf = make_cert("leaf", san, &ca, -3600, 3600);
    point(&leaf, url, &ca);
    send_chain(n, server, (const Cert*[]){&leaf}, 1);
    cert_free(&leaf);
    cert_free(&ca);
}

/**
 * Ask the Net which way leads to a host.
 * @param id (u64)
 * @param host (const char*)
 * @return (void)
 */
static void ask(u64 id, const char* host) {
    ipc_send(g_child, WM_WAY_ASK, 0, &(WmWay){.id = id, .to_port = 81, .to = str_c(host)});
}

/**
 * Make a Net whose connections this program pretends to have.
 * @return (Net*)
 */
static Net* begin(void) {
    Net* n = net_new(&(NetConfig){0});
    IpcIncoming in;
    CHECK(hear(n, WM_SETUP, &in, 5000));
    return n;
}

/**
 * Check that a question about a host is refused and the script is not run.
 * @param n (Net*)
 * @param host (const char*)
 * @return (void)
 */
static void refused(Net* n, const char* host) {
    IpcIncoming in;
    const i64 before = net_ways_refused(n);
    const int runs   = atomic_load(&script_asked);
    ask(99, host);
    CHECK(!hear(n, WM_WAY, &in, 300));
    CHECK(net_ways_refused(n) == before + 1 && atomic_load(&script_asked) == runs);
}

/**
 * Check that the script runs only for a host that a certificate has named, and not too often.
 * @return (void)
 */
static void test_named(void) {
    Net* n = begin();
    IpcIncoming in;
    show(n);
    refused(n, "secret.t.example");
    ask(2, "link.t.example");
    CHECK(hear(n, WM_WAY, &in, 5000) && ((const WmWay*)in.body)->id == 2);
    CHECK(atomic_load(&script_asked) == 1);
    atomic_store(&g_frozen, real_ns() + 4100000000);
    for (u64 i = 0; i < 40; i++)
        ask(10 + i, "link.t.example");
    for (u64 i = 0; i < 16; i++)
        CHECK(hear(n, WM_WAY, &in, 5000) && ((const WmWay*)in.body)->id == 10 + i);
    CHECK(!hear(n, WM_WAY, &in, 500));
    CHECK(net_ways_refused(n) == 1 + 24);
    net_free(n);
    atomic_store(&g_frozen, 0);
}

/**
 * Check that the script is asked about a host.
 * @param n (Net*)
 * @param id (u64)
 * @param host (const char*)
 * @return (void)
 */
static void answered(Net* n, u64 id, const char* host) {
    IpcIncoming in;
    ask(id, host);
    CHECK(hear(n, WM_WAY, &in, 5000) && ((const WmWay*)in.body)->id == id);
}

/**
 * Check that a named host is found in upper case and with one dot at its end, and no other.
 * @return (void)
 */
static void test_forms(void) {
    Net* n = begin();
    show(n);
    refused(n, "other.t.example.");
    refused(n, "link.t.example..");
    answered(n, 1, "link.t.example.");
    answered(n, 2, "LINK.T.EXAMPLE");
    net_free(n);
}

/**
 * Check which certificates may name a host: only the last of a signed chain that has a gap.
 * @return (void)
 */
static void test_forged(void) {
    Net* n    = begin();
    Cert root = make_cert("root", NULL, NULL, -3600, 3600);
    Cert self = make_cert("self", NULL, NULL, -3600, 3600);
    add_ext(self.x, self.x, NID_subject_alt_name, "DNS:site.t.example");
    point(&self, "http://self.t.example:81/c", &self);
    send_chain(n, "site.t.example", (const Cert*[]){&self}, 1);
    refused(n, "self.t.example");

    Cert mid = make_cert("mid", NULL, NULL, -3600, 3600);
    X509_set_issuer_name(mid.x, X509_get_subject_name(root.x));
    point(&mid, "http://mid.t.example:81/c", &root);
    Cert leaf = make_cert("leaf", "DNS:site.t.example", &mid, -3600, 3600);
    point(&leaf, "http://leaf.t.example:81/c", &mid);
    send_chain(n, "other.t.example", (const Cert*[]){&leaf, &mid}, 2);
    refused(n, "mid.t.example");

    X509_sign(leaf.x, root.key, EVP_sha256());
    send_chain(n, "site.t.example", (const Cert*[]){&leaf, &mid}, 2);
    refused(n, "mid.t.example");

    X509_sign(leaf.x, mid.key, EVP_sha256());
    send_chain(n, "site.t.example", (const Cert*[]){&leaf, &mid}, 2);
    refused(n, "leaf.t.example");
    IpcIncoming in;
    ask(1, "mid.t.example");
    CHECK(hear(n, WM_WAY, &in, 5000) && ((const WmWay*)in.body)->id == 1);

    Cert bare = make_cert("leaf", "DNS:site.t.example", &mid, -3600, 3600);
    point(&bare, "http://bare.t.example:81/c", &root);
    send_chain(n, "site.t.example", (const Cert*[]){&bare}, 1);
    ask(3, "bare.t.example");
    CHECK(hear(n, WM_WAY, &in, 5000) && ((const WmWay*)in.body)->id == 3);
    cert_free(&bare);

    Cert dot = make_cert("leaf", "DNS:site.t.example", &mid, -3600, 3600);
    point(&dot, "http://dot.t.example.:81/c", &root);
    send_chain(n, "site.t.example..", (const Cert*[]){&dot}, 1);
    refused(n, "dot.t.example");
    send_chain(n, "site.t.example.", (const Cert*[]){&dot}, 1);
    answered(n, 4, "dot.t.example");
    cert_free(&dot);

    Cert tls = make_cert("tls", "DNS:site.t.example", &root, -3600, 3600);
    point(&tls, "https://tls.t.example:81/c", &root);
    send_chain(n, "site.t.example", (const Cert*[]){&tls}, 1);
    refused(n, "tls.t.example");
    cert_free(&tls);
    cert_free(&leaf);
    cert_free(&mid);
    cert_free(&self);
    cert_free(&root);
    net_free(n);
}

/**
 * Check that the names of one domain push out neither each other when repeated nor those of others.
 * @return (void)
 */
static void test_crowd(void) {
    Net* n = begin();
    char server[64], host[64];
    name(n, "www.good.example", "link.good.example");
    for (int i = 0; i < 80; i++) {
        snprintf(server, sizeof server, "s%d.evil.example", i);
        snprintf(host, sizeof host, "h%d.evil.example", i);
        name(n, server, host);
    }
    answered(n, 1, "link.good.example");
    answered(n, 2, "h79.evil.example");
    answered(n, 3, "h76.evil.example");
    refused(n, "h75.evil.example");
    const char* same[] = {"a.same.example", "a.same.example.", "A.SAME.EXAMPLE"};
    for (size_t i = 0; i < 6; i++)
        name(n, "www.same.example", same[i % ARRAY_LEN(same)]);
    name(n, "www.same.example", "b.same.example");
    name(n, "www.same.example", "c.same.example");
    name(n, "www.same.example", "d.same.example");
    answered(n, 4, "a.same.example");
    name(n, "www.same.example", "e.same.example");
    refused(n, "a.same.example");
    answered(n, 5, "b.same.example");
    net_free(n);
}

/**
 * Check that the proxy a question says has failed is passed over only when named exactly.
 * @return (void)
 */
static void test_gone(void) {
    script_says = "PROXY p.t.example:1; DIRECT";
    Net* n      = begin();
    IpcIncoming in;
    show(n);
    const char* said[] = {"P.T.EXAMPLE", "p.t.example.", "p.t.example"};
    for (u64 i = 0; i < ARRAY_LEN(said); i++) {
        ipc_send(g_child, WM_WAY_ASK, 0,
                 &(WmWay){.id      = i,
                          .kind    = OS_PROXY_HTTP,
                          .port    = 1,
                          .host    = str_c(said[i]),
                          .to_port = 81,
                          .to      = S("link.t.example")});
        CHECK(hear(n, WM_WAY, &in, 5000));
        CHECK(((const WmWay*)in.body)->kind == (i < 2 ? OS_PROXY_HTTP : OS_PROXY_NONE));
    }
    net_free(n);
    script_says = "DIRECT";
}

/**
 * Check that the newest questions stay when a script is long in coming.
 * @return (void)
 */
static void test_full(void) {
    Net* n = begin();
    IpcIncoming in;
    show(n);
    atomic_store(&script_held, 1);
    for (u64 i = 1; i <= 9; i++)
        ask(i, "link.t.example");
    CHECK(!hear(n, WM_WAY, &in, 300));
    atomic_store(&script_held, 0);
    for (u64 i = 2; i <= 9; i++)
        CHECK(hear(n, WM_WAY, &in, 5000) && ((const WmWay*)in.body)->id == i);
    CHECK(!hear(n, WM_WAY, &in, 300));
    net_free(n);
}

/**
 * Check that a question is given up once nobody waits for its answer any more.
 * @return (void)
 */
static void test_old(void) {
    Net* n = begin();
    IpcIncoming in;
    show(n);
    atomic_store(&script_held, 1);
    ask(1, "link.t.example");
    CHECK(!hear(n, WM_WAY, &in, ISSUER_ASK_MS + 500));
    atomic_store(&script_held, 0);
    CHECK(!hear(n, WM_WAY, &in, 500));
    net_free(n);
}

/**
 * Check that word of a proxy that is not the one in use is answered with the one that is.
 * @return (void)
 */
static void test_dns_late(void) {
    Net* n = begin();
    IpcIncoming in;
    ipc_send(g_child, WM_DNS_GONE, 0, &(WmProxy){OS_PROXY_HTTP, 1, S("gone.t.example")});
    CHECK(hear(n, WM_DNS_PROXY, &in, 2000) && ((const WmProxy*)in.body)->kind == OS_PROXY_NONE);
    net_free(n);
}
#endif

/**
 * Play the process with the connections and ask the Net what it must not be free to ask.
 * @return (int)
 */
int main(void) {
#ifdef __APPLE__
    static const NetProcess how     = {.start   = fake_start,
                                       .ready   = fake_ready,
                                       .channel = fake_channel,
                                       .number  = fake_number,
                                       .end     = fake_end};
    static const NetScripts scripts = {script_start, script_ask, script_end};
    net_use_process(&how);
    net_use_scripts(&scripts);
    test_named();
    test_forms();
    test_forged();
    test_crowd();
    test_gone();
    test_full();
    test_old();
    test_dns_late();
#endif
    TEST_DONE();
}
