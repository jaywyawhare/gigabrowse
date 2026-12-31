#include "../../src/rtc/relay.h"
#include "../net/http_server.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <openssl/md5.h>
#include <openssl/pem.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#define KEY_OF "tom:here:secret"

enum { CLIENTS = 16, FRIENDS = 8 };

typedef struct Client {
    bool used;
    RtcBy by;
    int fd;
    SSL* tls;
    RtcAddr from;
    Buf in, out;
    int relay;
    u16 port;
    u8 made_by[12];
    RtcAddr friend[FRIENDS];
    int friends;
} Client;

static struct {
    int udp, listener[2];
    int port[3];
    SSL_CTX* tls;
    Client client[CLIENTS];
    u8 key[16];
    atomic_int stop, lose, refused, made, strangers;
} S;

/**
 * Open a socket on this computer.
 * @param type (int)
 * @param port (int*)
 * @return (int)
 */
static int open_socket(int type, int* port) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n          = sizeof a;
    const int fd         = socket(AF_INET, type, 0);
    if (bind(fd, (void*)&a, n) || getsockname(fd, (void*)&a, &n))
        panic("no socket");
    if (type == SOCK_STREAM)
        listen(fd, 8);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    *port = ntohs(a.sin_port);
    return fd;
}

/**
 * Send a datagram to a port of this computer.
 * @param fd (int)
 * @param port (int)
 * @param bytes (Str)
 * @return (void)
 */
static void datagram(int fd, int port, Str bytes) {
    struct sockaddr_in a = {.sin_family      = AF_INET,
                            .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                            .sin_port        = htons((u16)port)};
    sendto(fd, bytes.p, bytes.n, 0, (void*)&a, sizeof a);
}

/**
 * Send what waits for a client on its stream.
 * @param c (Client*)
 * @return (void)
 */
static void flush(Client* c) {
    while (c->out.n) {
        const ssize_t n = c->tls ? SSL_write(c->tls, c->out.p, (int)MIN(c->out.n, 16384))
                                 : send(c->fd, c->out.p, c->out.n, 0);
        if (n <= 0)
            break;
        c->out.n -= (size_t)n;
        memmove(c->out.p, c->out.p + n, c->out.n);
    }
    ERR_clear_error();
}

/**
 * Send a message to a client.
 * @param c (Client*)
 * @param b (Str)
 * @return (void)
 */
static void answer(Client* c, Str b) {
    if (c->by == RTC_UDP)
        datagram(S.udp, c->from.port, b);
    else {
        buf_puts(&c->out, b);
        flush(c);
    }
}

/**
 * Make the address of a client at the relay.
 * @param c (Client*)
 * @param m (const Stun*)
 * @param b (Buf*) the answer
 * @return (bool) false: it has one
 */
static bool allocate(Client* c, const Stun* m, Buf* b) {
    int port;
    if (c->relay >= 0 && memcmp(c->made_by, m->id, 12))
        return false;
    if (c->relay < 0) {
        c->relay = open_socket(SOCK_DGRAM, &port);
        c->port  = (u16)port;
        memcpy(c->made_by, m->id, 12);
        atomic_fetch_add(&S.made, 1);
    }
    RtcAddr a = {.family = 4, .ip = {127, 0, 0, 1}, .port = c->port};
    stun_begin(b, STUN_ALLOCATE | STUN_SUCCESS, m->id);
    stun_put_address(b, AT_RELAYED, &a);
    stun_put_number(b, AT_LIFETIME, 600, 4);
    return true;
}

/**
 * Do what a client asks for.
 * @param c (Client*)
 * @param bytes (Str)
 * @return (void)
 */
static void serve(Client* c, Str bytes) {
    Stun m;
    RtcAddr to;
    Buf b         = {0};
    const Str key = str_n((const char*)S.key, sizeof S.key);
    SCHECK(stun_parse(bytes, &m));
    if (m.type == (STUN_SEND | STUN_INDICATION)) {
        if (c->relay >= 0 && stun_address(&m, AT_PEER, &to))
            datagram(c->relay, to.port, stun_get(&m, AT_DATA));
        return;
    }
    const int what = m.type & ~STUN_CLASS;
    if (!stun_has(&m, AT_USERNAME) || !stun_signed(&m, key)) {
        atomic_fetch_add(&S.refused, 1);
        stun_begin(&b, what | STUN_ERROR, m.id);
        stun_put_number(&b, AT_ERROR, 4 << 8 | 1, 4);
        stun_put(&b, AT_REALM, S("here"));
        stun_put(&b, AT_NONCE, S("once"));
        stun_end(&b, S(""));
    } else {
        SCHECK(str_eq(stun_get(&m, AT_USERNAME), S("tom")));
        if (what == STUN_ALLOCATE && !allocate(c, &m, &b)) {
            stun_begin(&b, what | STUN_ERROR, m.id);
            stun_put_number(&b, AT_ERROR, 4 << 8 | 37, 4);
        } else if (what != STUN_ALLOCATE) {
            stun_begin(&b, what | STUN_SUCCESS, m.id);
            stun_put_number(&b, AT_LIFETIME, 600, 4);
            if (what == STUN_PERMISSION && stun_address(&m, AT_PEER, &to) && c->friends < FRIENDS)
                c->friend[c->friends++] = to;
        } else if (atomic_load(&S.lose) > 0 && atomic_fetch_sub(&S.lose, 1) > 0)
            b.n = 0;
        if (b.n)
            stun_end(&b, key);
    }
    if (b.n)
        answer(c, buf_str(&b));
    buf_free(&b);
    if (what == STUN_REFRESH && c->relay >= 0 && !stun_number(&m, AT_LIFETIME, 4)) {
        close(c->relay);
        c->relay   = -1;
        c->friends = 0;
    }
}

/**
 * Hand on what a stranger or a friend sends to an address of the relay.
 * @param c (Client*)
 * @return (void)
 */
static void hand_on(Client* c) {
    char b[2048];
    struct sockaddr_in a;
    socklen_t n = sizeof a;
    ssize_t got;
    while ((got = recvfrom(c->relay, b, sizeof b, 0, (void*)&a, &n)) > 0) {
        RtcAddr from = {.family = 4, .ip = {127, 0, 0, 1}, .port = ntohs(a.sin_port)};
        bool known   = false;
        for (int i = 0; i < c->friends; i++)
            known |= !memcmp(c->friend[i].ip, from.ip, 4);
        atomic_fetch_add(&S.strangers, !known);
        Buf m           = {0};
        const u8 id[12] = {1};
        stun_begin(&m, STUN_DATA | STUN_INDICATION, id);
        stun_put_address(&m, AT_PEER, &from);
        stun_put(&m, AT_DATA, str_n(b, (size_t)got));
        stun_end(&m, S(""));
        if (known)
            answer(c, buf_str(&m));
        buf_free(&m);
    }
}

/**
 * Forget a client.
 * @param c (Client*)
 * @return (void)
 */
static void drop(Client* c) {
    SSL_free(c->tls);
    if (c->by != RTC_UDP)
        close(c->fd);
    if (c->relay >= 0)
        close(c->relay);
    buf_free(&c->in);
    buf_free(&c->out);
    *c = (Client){0};
}

/**
 * Read what a client sends on its stream.
 * @param c (Client*)
 * @return (void)
 */
static void read_stream(Client* c) {
    char b[16384];
    ssize_t n;
    flush(c);
    while ((n = c->tls ? SSL_read(c->tls, b, sizeof b) : recv(c->fd, b, sizeof b, 0)) > 0)
        buf_puts(&c->in, str_n(b, (size_t)n));
    const int e = c->tls ? SSL_get_error(c->tls, (int)n) : 0;
    const bool over =
        c->tls ? e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE : !n || errno != EAGAIN;
    ERR_clear_error();
    while (c->in.n >= 20) {
        const size_t all = 20 + ((size_t)(u8)c->in.p[2] << 8 | (u8)c->in.p[3]);
        if (c->in.n < all)
            break;
        serve(c, str_n(c->in.p, all));
        c->in.n -= all;
        memmove(c->in.p, c->in.p + all, c->in.n);
    }
    if (over)
        drop(c);
}

/**
 * Return a place for a client.
 * @param by (RtcBy)
 * @param from (int) port, by UDP
 * @return (Client*)
 */
static Client* client_of(RtcBy by, int from) {
    for (int i = 0; by == RTC_UDP && i < CLIENTS; i++)
        if (S.client[i].used && S.client[i].by == by && S.client[i].from.port == from)
            return &S.client[i];
    for (int i = 0; i < CLIENTS; i++)
        if (!S.client[i].used) {
            S.client[i] = (Client){.used = true, .by = by, .relay = -1, .from.port = (u16)from};
            return &S.client[i];
        }
    panic("too many clients");
}

/**
 * The thread of the relay.
 * @param ud (void*)
 * @return (void*)
 */
static void* relay(void* ud) {
    UNUSED(ud);
    while (!atomic_load(&S.stop)) {
        char b[2048];
        struct sockaddr_in a;
        socklen_t n = sizeof a;
        ssize_t got;
        while ((got = recvfrom(S.udp, b, sizeof b, 0, (void*)&a, &n)) > 0)
            serve(client_of(RTC_UDP, ntohs(a.sin_port)), str_n(b, (size_t)got));
        for (int i = 0; i < 2; i++) {
            const int fd = accept(S.listener[i], NULL, NULL);
            if (fd < 0)
                continue;
            fcntl(fd, F_SETFL, O_NONBLOCK);
            Client* c = client_of(i ? RTC_TLS : RTC_TCP, 0);
            c->fd     = fd;
            if (i) {
                c->tls = SSL_new(S.tls);
                SSL_set_mode(c->tls,
                             SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
                SSL_set_fd(c->tls, fd);
                SSL_set_accept_state(c->tls);
            }
        }
        for (int i = 0; i < CLIENTS; i++) {
            Client* c = &S.client[i];
            if (c->used && c->relay >= 0)
                hand_on(c);
            if (c->used && c->by != RTC_UDP)
                read_stream(c);
        }
        usleep(500);
    }
    for (int i = 0; i < CLIENTS; i++)
        if (S.client[i].used)
            drop(&S.client[i]);
    return NULL;
}

typedef struct End {
    RtcLink* k;
    struct End* other;
    int relayed, others, messages, open;
    size_t bytes;
    char last[8];
} End;

/**
 * RtcLink's news: the test looks by itself.
 * @param ud (void*)
 * @return (void)
 */
static void nothing(void* ud) { UNUSED(ud); }

/**
 * Do what a page would do with the news of an end.
 * @param e (End*)
 * @return (void)
 */
static void pump(End* e) {
    RtcNews n;
    while (rtc_next(e->k, &n)) {
        const Str t = buf_str(&n.text);
        if (n.what == RTC_CANDIDATE) {
            const bool ours = str_find(t, S(" typ relay")) > 0;
            e->relayed += ours;
            e->others += !ours;
            CHECK(rtc_candidate(e->other->k, t));
        } else if (n.what == RTC_MESSAGE) {
            e->messages++;
            e->bytes += t.n;
            snprintf(e->last, sizeof e->last, STR_FMT, STR_ARG(str_sub(t, 0, 7)));
        }
        e->open += n.what == RTC_CHANNEL_OPEN;
        buf_free(&n.text);
    }
}

/**
 * Have two ends look for addresses, and tell each the name of the other.
 * @param e (End[2])
 * @param g (const RtcGather*)
 * @return (void)
 */
static void introduce(End e[2], const RtcGather* g) {
    for (int i = 0; i < 2; i++) {
        Buf name = {0}, secret = {0};
        rtc_credentials(e[!i].k, &name, &secret);
        rtc_lead(e[i].k, i == 0);
        rtc_gather(e[i].k, g);
        rtc_peer(e[i].k, buf_str(&name), buf_str(&secret), false);
        buf_free(&name);
        buf_free(&secret);
    }
}

/**
 * Look for a way anew: the address of the relay is told again, and messages go on.
 * @param e (End[2]) connected
 * @param g (const RtcGather*)
 * @return (void)
 */
static void again(End e[2], const RtcGather* g) {
    RtcStats s;
    const int had = e[1].messages;
    const f64 end = now_ms() + 8000;
    for (int i = 0; i < 2; i++) {
        e[i].relayed = 0;
        rtc_restart(e[i].k);
    }
    introduce(e, g);
    while (now_ms() < end && !(e[0].relayed && e[1].relayed)) {
        pump(&e[0]);
        pump(&e[1]);
        usleep(1000);
    }
    CHECK(e[0].relayed == 1 && e[1].relayed == 1);
    rtc_channel_send(e[0].k, 0, S("bye"), false);
    do {
        pump(&e[1]);
        rtc_stats(e[1].k, &s);
        usleep(1000);
    } while (now_ms() < end &&
             (e[1].messages == had || rtc_ice_state(e[1].k) != RTC_ICE_CONNECTED));
    CHECK(e[1].messages == had + 1 && s.via >= 2);
}

/**
 * Connect two ends through the relay and send messages both ways.
 * @param by (RtcBy)
 * @param password (const char*)
 * @param tls (SSL_CTX*)
 * @param ms (int) how long to try
 * @return (bool) all have come
 */
static bool call(RtcBy by, const char* password, SSL_CTX* tls, int ms) {
    End e[2];
    RtcIdentity* c[2];
    RtcGather g = {.nservers = 1, .relay_only = true, .tls = tls, .toward = "localhost"};
    g.servers[0] =
        (RtcServer){.host = "127.0.0.1", .port = S.port[by], .turn = true, .by = by, .user = "tom"};
    if (by == RTC_TLS)
        strcpy(g.servers[0].host, "localhost");
    snprintf(g.servers[0].password, sizeof g.servers[0].password, "%s", password);
    for (int i = 0; i < 2; i++) {
        c[i]   = rtc_identity_new();
        e[i]   = (End){.other = &e[!i]};
        e[i].k = rtc_new(c[i], nothing, NULL);
    }
    introduce(e, &g);
    for (int i = 0; i < 2; i++) {
        Buf print = {0};
        rtc_identity_print(c[!i], &print);
        rtc_fingerprint(e[i].k, S("sha-256"), buf_str(&print));
        rtc_begin(e[i].k, i == 0);
        rtc_messages(e[i].k, 5000);
        rtc_channel_open(e[i].k, &(RtcChannel){.id          = 0,
                                               .ordered     = true,
                                               .negotiated  = true,
                                               .retransmits = -1,
                                               .lifetime    = -1,
                                               .label       = S("x")});
        buf_free(&print);
    }
    rtc_identity_unref(c[0]);
    rtc_identity_unref(c[1]);
    const f64 from = now_ms(), end = from + ms;
    f64 there = 0;
    Buf big   = {0};
    for (int i = 0; i < 100000; i++)
        buf_putc(&big, (char)i);
    while (now_ms() < end && !(e[1].messages == 21 && e[0].messages == 1)) {
        pump(&e[0]);
        pump(&e[1]);
        if (!there && e[0].open && e[1].open) {
            there = now_ms();
            for (int i = 0; i < 20; i++)
                rtc_channel_send(e[0].k, 0, buf_str(&big), true);
            rtc_channel_send(e[0].k, 0, S("bye"), false);
            rtc_channel_send(e[1].k, 0, S("hello"), false);
        }
        usleep(1000);
    }
    const bool ok = e[1].messages == 21 && e[1].bytes == 20 * 100000 + 3 &&
                    !strcmp(e[1].last, "bye") && !strcmp(e[0].last, "hello");
    if (ok) {
        RtcStats s;
        rtc_stats(e[0].k, &s);
        printf("by %d: connected after %.0f ms, 2 MB in %.0f ms\n", by, there - from,
               now_ms() - there);
        CHECK(s.via >= 2 && s.sent > 2000000);
        again(e, &g);
    }
    CHECK(!e[0].others && !e[1].others);
    CHECK(ok == (e[0].relayed == 1 && e[1].relayed == 1));
    rtc_free(e[0].k);
    rtc_free(e[1].k);
    buf_free(&big);
    return ok;
}

/**
 * Check that a stream that says nonsense, says it slowly or hangs up is no trouble.
 * @return (void)
 */
static void nonsense(void) {
    int port;
    const int l = open_socket(SOCK_STREAM, &port);
    RtcAddr own = {.family = 4, .ip = {127, 0, 0, 1}}, to = own;
    to.port  = (u16)port;
    u32 seed = 7;
    for (int turn = 0; turn < 60; turn++) {
        Stream* s = rtc_stream_new(&own, &to, NULL);
        int fd = -1, came = 0;
        Str m;
        for (int i = 0; i < 500 && (fd < 0 || !rtc_stream_ready(s)); i++, usleep(200)) {
            fd = fd < 0 ? accept(l, NULL, NULL) : fd;
            rtc_stream_run(s);
        }
        CHECK(fd >= 0 && rtc_stream_ready(s));
        Buf b = {0};
        for (int i = 0; i < turn % 4; i++) {
            const u8 id[12] = {2};
            Buf one         = {0};
            stun_begin(&one, STUN_DATA | STUN_INDICATION, id);
            stun_put(&one, AT_DATA, str_n("0123456789abcdef", (size_t)(turn % 16)));
            stun_end(&one, S(""));
            buf_puts(&b, buf_str(&one));
            buf_free(&one);
        }
        for (int i = 0; turn % 2 && i < 300; i++) {
            seed = seed * 1103515245 + 12345;
            buf_putc(&b, (char)(seed >> 16));
        }
        for (size_t at = 0; at < b.n; at += 7) {
            send(fd, b.p + at, MIN(b.n - at, 7), 0);
            rtc_stream_run(s);
            while (rtc_stream_next(s, &m))
                came++;
        }
        close(fd);
        for (int i = 0; i < 500 && !rtc_stream_over(s); i++, usleep(200)) {
            rtc_stream_run(s);
            while (rtc_stream_next(s, &m))
                came++;
        }
        CHECK(came >= turn % 4 && rtc_stream_over(s));
        rtc_stream_send(s, S("late"));
        rtc_stream_free(s);
        buf_free(&b);
    }
    close(l);
}

/**
 * Put certificates before the browser's side of the relays, as a renderer does.
 * @param c (IpcChannel*)
 * @param host (const char*)
 * @param chain (Str)
 * @return (bool) they are trusted
 */
static bool trusted(IpcChannel* c, const char* host, Str chain) {
    IpcIncoming in;
    const RelayAsk q = {.what = RELAY_TRUST, .text = str_c(host), .chain = chain};
    const bool heard = ipc_send(c, RELAY_MSG_ASK, 0, &q) && ipc_recv(c, &in, 20000) == IPC_GOT;
    CHECK(heard);
    return heard && ((const RelayAnswer*)in.body)->ok;
}

/**
 * Check that a process of pages gets no socket and no name while there is a proxy, and that one it
 * has ends when a proxy is set.
 * @return (void)
 */
static void test_gate(void) {
    Net* n      = net_new(&(NetConfig){0});
    NetGate* g  = net_gate(n);
    RtcAddr own = {0};
    IpcHandle h;
    IpcIncoming in;
    rtc_addr_parse(S("127.0.0.1"), 0, &own);
    const RelayAsk asks[] = {
        {.what = RELAY_UDP, .a = str_n((const char*)&own, sizeof own)},
        {.what = RELAY_ROUTE, .a = str_n((const char*)&own, sizeof own)},
        {.what = RELAY_TCP,
         .a    = str_n((const char*)&own, sizeof own),
         .b    = str_n((const char*)&own, sizeof own)},
        {.what = RELAY_NAME, .a = str_n((const char*)&own, sizeof own), .text = S("a.local")},
        {.what = RELAY_LOOKUP, .family = 4, .text = S("localhost")}};
    CHECK(rtc_relay(&h, g));
    IpcChannel* c = ipc_open(h, IPC_CHILD, &rtc_relay_protocol);
    net_set_proxy(n, S("direct"));
    CHECK(ipc_send(c, RELAY_MSG_ASK, 0, &asks[0]) && ipc_recv(c, &in, 5000) == IPC_GOT);
    CHECK(((const RelayAnswer*)in.body)->ok);
    const int fd = (int)ipc_claim(c);
    net_set_proxy(n, S("http://127.0.0.1:9"));
    for (size_t i = 0; i < ARRAY_LEN(asks); i++) {
        CHECK(ipc_send(c, RELAY_MSG_ASK, 0, &asks[i]) && ipc_recv(c, &in, 5000) == IPC_GOT);
        CHECK(!((const RelayAnswer*)in.body)->ok);
    }
    const f64 end = now_ms() + 3000;
    while (os_send(fd, "x", 1) > 0 && now_ms() < end)
        os_sleep(50);
    CHECK(now_ms() < end);
    os_sock_close(fd);
    ipc_free(c);
    net_free(n);
    net_gate_drop(g);
}

/**
 * Check who is believed to be a relay when the page is in a process that knows no roots.
 * @param ca (const Cert*)
 * @param us (const Cert*) of localhost, by it
 * @return (void)
 */
static void test_trust(const Cert* ca, const Cert* us) {
    char path[300];
    IpcHandle h;
    Buf chain = {0};
    u8* der   = NULL;
    snprintf(path, sizeof path, "%s/relay-ca-%d.pem", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp",
             (int)getpid());
    FILE* f = fopen(path, "w");
    CHECK(f && PEM_write_X509(f, ca->x));
    if (f)
        fclose(f);
    setenv("SSL_CERT_FILE", path, 1);
    CHECK(rtc_relay(&h, NULL));
    IpcChannel* c = ipc_open(h, IPC_CHILD, &rtc_relay_protocol);
    const u32 n   = (u32)i2d_X509(us->x, &der);
    buf_put(&chain, &n, sizeof n);
    buf_put(&chain, der, n);
    CHECK(trusted(c, "localhost", buf_str(&chain)));
    CHECK(!trusted(c, "example.com", buf_str(&chain)));
    CHECK(!trusted(c, "", buf_str(&chain)));
    CHECK(!trusted(c, "localhost", S("")));
    for (size_t cut = 1; cut < chain.n; cut += 31)
        CHECK(!trusted(c, "localhost", str_n(chain.p, cut)));
    for (size_t i = 0; i < chain.n; i += 7) {
        chain.p[i] ^= 1;
        CHECK(!trusted(c, "localhost", buf_str(&chain)));
        chain.p[i] ^= 1;
    }
    ipc_free(c);
    unsetenv("SSL_CERT_FILE");
    unlink(path);
    OPENSSL_free(der);
    buf_free(&chain);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    pthread_t t;
    signal(SIGPIPE, SIG_IGN);
    Cert ca         = make_cert("Test CA", "", NULL, -100, 10000),
         us         = make_cert("localhost", "DNS:localhost", &ca, -100, 10000);
    SSL_CTX *trusts = SSL_CTX_new(TLS_client_method()), *doubts = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_verify(trusts, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_verify(doubts, SSL_VERIFY_PEER, NULL);
    X509_STORE_add_cert(SSL_CTX_get_cert_store(trusts), ca.x);
    EVP_Digest(KEY_OF, strlen(KEY_OF), S.key, NULL, EVP_md5(), NULL);
    S.tls = srv_ctx(&us, NULL);
    S.udp = open_socket(SOCK_DGRAM, &S.port[RTC_UDP]);
    for (int i = 0; i < 2; i++)
        S.listener[i] = open_socket(SOCK_STREAM, &S.port[RTC_TCP + i]);
    pthread_create(&t, NULL, relay, NULL);
    CHECK(call(RTC_UDP, "secret", NULL, 10000));
    CHECK(call(RTC_TCP, "secret", NULL, 10000));
    CHECK(call(RTC_TLS, "secret", trusts, 10000));
    atomic_store(&S.lose, 2);
    const int before = atomic_load(&S.made);
    CHECK(call(RTC_UDP, "secret", NULL, 10000));
    CHECK(atomic_load(&S.made) == before + 2);
    CHECK(!call(RTC_UDP, "guess", NULL, 1500));
    CHECK(!call(RTC_TCP, "guess", NULL, 1500));
    CHECK(atomic_load(&S.made) == before + 2);
    CHECK(!call(RTC_TLS, "secret", doubts, 1500));
    CHECK(!call(RTC_TLS, "secret", NULL, 1500));
    CHECK(atomic_load(&S.made) == before + 2);
    nonsense();
    atomic_store(&S.stop, 1);
    pthread_join(t, NULL);
    SRV_CHECKS();
    test_trust(&ca, &us);
    test_gate();
    SSL_CTX_free(S.tls);
    SSL_CTX_free(trusts);
    SSL_CTX_free(doubts);
    cert_free(&ca);
    cert_free(&us);
    TEST_DONE();
}
