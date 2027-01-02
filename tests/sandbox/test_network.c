#include "liar.h"
#include "../../src/net/wire.h"
#include "../net/http_server.h"
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <unistd.h>

enum { LOADS = 40, KILLS = 4, NETS = 4, FLOOD = 160 };

static const struct {
    const char* name;
    bool keeps;
} lies[] = {{"a request that nobody made", false},
            {"a body before the head", false},
            {"two heads", false},
            {"status 5", false},
            {"an upgrade that nobody asked for", false},
            {"a line feed in a header", false},
            {"headers that end too early", false},
            {"three thousand headers", false},
            {"a server where the request must not go", false},
            {"a decoded body where there is no coding", false},
            {"more sent than there was", false},
            {"an error of no known kind", false},
            {"an error with a zero in it", false},
            {"an end without a head", false},
            {"a message of a WebSocket for a page", false},
            {"the end of a WebSocket for a page", false},
            {"questions about certificates at once", false},
            {"bytes that are no message", false},
            {"a frame longer than any", false},
            {"nothing, and goes", false},
            {"a head, and goes", false},
            {"half a body, and goes", false},
            {"a cookie for another site", true},
            {"a certificate for a server without TLS", true},
            {"an error that lies about a certificate", true},
            {"a million messages", false}};

/**
 * Send a head.
 * @param c (IpcChannel*)
 * @param id (u64)
 * @param status (u32)
 * @param name (const char*) of a header
 * @param value (Str)
 * @param times (u32) that the header is there
 * @param near (u32)
 * @return (void)
 */
static void send_head(IpcChannel* c, u64 id, u32 status, const char* name, Str value, u32 times,
                      u32 near) {
    Buf h = {0};
    ser_u32(&h, times);
    for (u32 i = 0; i < times; i++) {
        ser_str(&h, str_c(name));
        ser_str(&h, value);
    }
    ipc_send(c, WM_HEAD, 0,
             &(WmHead){.id      = id,
                       .status  = status,
                       .reach   = near,
                       .proto   = P_H1,
                       .until   = 1893456000000,
                       .reason  = S("Fine"),
                       .headers = buf_str(&h),
                       .issuer  = S("Trust\x01Me")});
    buf_free(&h);
}

/**
 * Answer as a server does that has nothing to hide.
 * @param c (IpcChannel*)
 * @param id (u64)
 * @return (void)
 */
static void answer(IpcChannel* c, u64 id) {
    send_head(c, id, 200, "X-Good", S("1"), 1, 0);
    ipc_send(c, WM_DATA, 0, &(WmBytes){id, S("good")});
    ipc_send(c, WM_DONE, 0, &(WmDone){id, S("")});
}

/**
 * Write bytes into the channel past everything that checks them.
 * @param c (IpcChannel*)
 * @param p (const void*)
 * @param n (size_t)
 * @return (void)
 */
static void write_raw(IpcChannel* c, const void* p, size_t n) {
    ipc_flush(c, 1000);
    if (write((int)ipc_waits(c), p, n) < 0)
        _exit(1);
}

/**
 * Tell one of the lies that are about the head and the body.
 * @param c (IpcChannel*)
 * @param id (u64)
 * @param lie (Str)
 * @return (bool) false when it is none of them
 */
static bool lie_in_answer(IpcChannel* c, u64 id, Str lie) {
    static const u32 short_list[] = {5};
    if (str_eq(lie, S("a request that nobody made")))
        ipc_send(c, WM_DATA, 0, &(WmBytes){id + 1000, S("x")});
    else if (str_eq(lie, S("a body before the head")))
        ipc_send(c, WM_DATA, 0, &(WmBytes){id, S("x")});
    else if (str_eq(lie, S("two heads"))) {
        send_head(c, id, 200, "A", S("1"), 1, 0);
        send_head(c, id, 200, "A", S("1"), 1, 0);
    } else if (str_eq(lie, S("status 5")))
        send_head(c, id, 5, "A", S("1"), 1, 0);
    else if (str_eq(lie, S("an upgrade that nobody asked for")))
        send_head(c, id, 101, "Upgrade", S("websocket"), 1, 0);
    else if (str_eq(lie, S("a line feed in a header")))
        send_head(c, id, 200, "A", S("1\nSet-Cookie: x=1"), 1, 0);
    else if (str_eq(lie, S("headers that end too early")))
        ipc_send(c, WM_HEAD, 0,
                 &(WmHead){.id = id, .status = 200, .headers = str_n((const char*)short_list, 4)});
    else if (str_eq(lie, S("three thousand headers")))
        send_head(c, id, 200, "A", S("1"), 3000, 0);
    else if (str_eq(lie, S("a server where the request must not go")))
        send_head(c, id, 200, "A", S("1"), 1, NEAR_COMPUTER);
    else if (str_eq(lie, S("a decoded body where there is no coding"))) {
        send_head(c, id, 200, "A", S("1"), 1, 0);
        ipc_send(c, WM_PLAIN, 0, &(WmBytes){id, S("x")});
    } else if (str_eq(lie, S("a cookie for another site"))) {
        send_head(c, id, 200, "Set-Cookie", S("stolen=1; Domain=bank.example"), 1, 0);
        ipc_send(c, WM_DONE, 0, &(WmDone){id, S("")});
    } else if (str_eq(lie, S("a certificate for a server without TLS")))
        answer(c, id);
    else if (str_eq(lie, S("a head, and goes"))) {
        send_head(c, id, 200, "A", S("1"), 1, 0);
        ipc_flush(c, 1000);
        _exit(0);
    } else if (str_eq(lie, S("half a body, and goes"))) {
        send_head(c, id, 200, "Content-Length", S("8"), 1, 0);
        ipc_send(c, WM_DATA, 0, &(WmBytes){id, S("half")});
        ipc_flush(c, 1000);
        _exit(0);
    } else
        return false;
    return true;
}

/**
 * Tell one of the other lies.
 * @param c (IpcChannel*)
 * @param id (u64)
 * @param lie (Str)
 * @return (void)
 */
static void lie_otherwise(IpcChannel* c, u64 id, Str lie) {
    static const u32 junk[64] = {7, 7, 7, 7, 7, 7}, longest[6] = {UINT32_MAX - 1, WM_DATA};
    if (str_eq(lie, S("more sent than there was")))
        ipc_send(c, WM_SENT, 0, &(WmSent){id, 1u << 30});
    else if (str_eq(lie, S("an error of no known kind")))
        ipc_send(c, WM_DONE, 0, &(WmDone){id, S("danger: call this number")});
    else if (str_eq(lie, S("an error with a zero in it")))
        ipc_send(c, WM_DONE, 0, &(WmDone){id, S("http: \0 x")});
    else if (str_eq(lie, S("an error that lies about a certificate")))
        ipc_send(c, WM_DONE, 0, &(WmDone){id, S("tls: certificate not trusted: a lie")});
    else if (str_eq(lie, S("an end without a head")))
        ipc_send(c, WM_DONE, 0, &(WmDone){id, S("")});
    else if (str_eq(lie, S("a message of a WebSocket for a page")))
        ipc_send(c, WM_SOCKET_MESSAGE, 0, &(WmPart){.id = id, .bytes = S("x")});
    else if (str_eq(lie, S("the end of a WebSocket for a page")))
        ipc_send(c, WM_SOCKET_END, 0, &(WmEnd){.id = id, .code = 1000});
    else if (str_eq(lie, S("questions about certificates at once"))) {
        for (int i = 0; i < 64; i++)
            ipc_send(c, WM_TRUST, 0, &(WmTrust){S("bank.example"), S("\xff\xff\xff\xff no list")});
    } else if (str_eq(lie, S("bytes that are no message")))
        write_raw(c, junk, sizeof junk);
    else if (str_eq(lie, S("a frame longer than any")))
        write_raw(c, longest, sizeof longest);
    else if (str_eq(lie, S("nothing, and goes")))
        _exit(0);
    else if (str_eq(lie, S("a million messages")))
        for (int i = 0; i < 1000000 && ipc_flush(c, 2000); i++)
            if (!ipc_send(c, WM_PONG, 0, &(WmFlag){true}))
                break;
}

/**
 * Return bytes for a field: headers that can be read, more often than not.
 * @param name (const char*)
 * @param n (u32)
 * @return (Str)
 */
static Str noise_block(const char* name, u32 n) {
    static const char* const rows[][2] = {{"Content-Encoding", "gzip"},
                                          {"Location", "/again"},
                                          {"Upgrade", "websocket"},
                                          {"Set-Cookie", "a=1; Domain=com"},
                                          {"Content-Length", "99999999999999"},
                                          {"Cache-Control", "max-age=100"}};
    static Buf b;
    b.n = 0;
    if (strcmp(name, "headers"))
        return str_n("GET / x", n);
    ser_u32(&b, n);
    for (u32 i = 0; i < n; i++) {
        const u32 k = liar_rnd(ARRAY_LEN(rows));
        ser_str(&b, str_c(rows[k][0]));
        ser_str(&b, str_c(rows[k][1]));
    }
    return buf_str(&b);
}

/**
 * Return text for a field.
 * @param name (const char*)
 * @return (Str)
 */
static Str noise_text(const char* name) {
    return strcmp(name, "error") || liar_rnd(2) ? S("") : S("http: noise");
}

/**
 * Say anything about a request, most of it in a form that can be read.
 * @param c (IpcChannel*)
 * @param id (u64)
 * @return (void)
 */
static void make_noise(IpcChannel* c, u64 id) {
    static const u32 usual[] = {200, 200, 101, 304, 204, 302, 401, 206};
    static _Alignas(16) u8 body[IPC_BODY_MAX];
    static Buf junk;
    if (!junk.n) {
        arc4random_buf(&liar_seed, sizeof liar_seed);
        for (int i = 0; i < 1 << 14; i++)
            buf_putc(&junk, (char)liar_rnd(256));
    }
    liar_block = noise_block;
    liar_text  = noise_text;
    for (u32 i = liar_rnd(12); i > 0; i--) {
        const u32 what =
            liar_rnd(3) ? WM_HEAD + liar_rnd(4) : WM_PONG + liar_rnd(WM_COUNT - WM_PONG);
        lie(&netwire_protocol.messages[what], body, buf_str(&junk));
        if (what != WM_PONG && what != WM_TRUST && liar_rnd(20))
            ((WmId*)(void*)body)->id = id;
        if (what == WM_HEAD && liar_rnd(9))
            ((WmHead*)(void*)body)->status = usual[liar_rnd(ARRAY_LEN(usual))];
        if (!ipc_send(c, what, 0, body))
            return;
    }
}

/**
 * Be the enemy: an address "/<lie>" gets that, "/flood" more than anybody has asked for.
 * @param c (IpcChannel*)
 * @return (void)
 */
static void run_enemy(IpcChannel* c) {
    IpcIncoming in;
    while (ipc_recv(c, &in, -1) == IPC_GOT) {
        if (in.id != WM_START)
            continue;
        const WmStart* m = in.body;
        const u64 id     = m->id;
        Buf lie          = {0};
        url_percent_decode(str_sub(m->target, 1, m->target.n), &lie);
        if (str_eq(buf_str(&lie), S("good")))
            answer(c, id);
        else if (str_eq(buf_str(&lie), S("flood"))) {
            Buf b = {0};
            send_head(c, id, 200, "A", S("1"), 1, 0);
            buf_reserve(&b, WIRE_PART);
            memset(b.p, 'x', b.n = WIRE_PART);
            for (int i = 0; i < FLOOD * 4 && ipc_flush(c, 5000); i++)
                ipc_send(c, WM_DATA, 0, &(WmBytes){id, buf_str(&b)});
            buf_free(&b);
        } else if (str_eq(buf_str(&lie), S("noise")))
            make_noise(c, id);
        else if (!lie_in_answer(c, id, buf_str(&lie)))
            lie_otherwise(c, id, buf_str(&lie));
        buf_free(&lie);
    }
}

/**
 * Return a request of a page that must not reach this computer.
 * @param url (Str)
 * @return (NetFetch)
 */
static NetFetch ask(Str url) {
    return (NetFetch){.method     = S("GET"),
                      .url        = url,
                      .mode       = MODE_NAVIGATE,
                      .cred       = CRED_INCLUDE,
                      .top_origin = S("http://page.example"),
                      .outside    = NEAR_ALL,
                      .dest       = S("document")};
}

/**
 * Hear each lie, and see that the next request is answered.
 * @return (void)
 */
static void test_lies(void) {
    for (size_t i = 0; i < ARRAY_LEN(lies); i++) {
        Net* n   = net_new(&(NetConfig){0});
        Buf path = {0}, cookies = {0};
        Url bank;
        NetCert cert;
        url_percent_encode(str_c(lies[i].name), "component", &path);
        Res r = get(n, ask(U("http://page.example/" STR_FMT, STR_ARG(buf_str(&path)))));
        if ((net_restarts(n) == 0) != lies[i].keeps || (!lies[i].keeps && !r.err[0])) {
            fprintf(stderr, "%s: ended %d times, \"%s\"\n", lies[i].name, (int)net_restarts(n),
                    r.err);
            CHECK(!"a lie is found out");
        }
        CHECK(net_restarts(n) <= 2);
        url_parse(S("http://bank.example/"), NULL, &bank);
        cookies_get(n, &bank, true, &cookies);
        CHECK(!cookies.n && !net_certificate(n, S("page.example"), &cert));
        Res good = get(n, ask(S("http://page.example/good")));
        CHECK_STR(buf_str(&good.body), S("good"));
        CHECK(!good.err[0]);
        res_free(&r);
        res_free(&good);
        url_free(&bank);
        buf_free(&path);
        buf_free(&cookies);
        net_free(n);
    }
}

/**
 * Keep a body from being read and see that the enemy cannot fill the memory with it.
 * @return (void)
 */
static void test_flood(void) {
    Net* n = net_new(&(NetConfig){0});
    Res r  = {0};
    res_start(n, ask(S("http://page.example/flood")), &r);
    const f64 end = now_ms() + 15000;
    while (net_restarts(n) == 0 && now_ms() < end)
        os_sleep(10);
    CHECK(net_restarts(n) == 1);
    CHECK(res_spin(n, &r.done, 15000) && r.err[0]);
    CHECK(r.body.n < (100u << 20));
    res_free(&r);
    net_free(n);
}

/**
 * Ask much of a process that says anything at all; the Net has to live, and to end every request
 * that is over.
 * @return (void)
 */
static void test_noise(void) {
    enum { ROUNDS = 150, ASKED = 24 };

    static Res all[ASKED];
    for (int k = 0; k < ROUNDS; k++) {
        Net* n    = net_new(&(NetConfig){.cache_bytes = 1 << 20});
        int got   = 0;
        WsConn* w = ws_connect(n, S("ws://page.example/noise"), NULL, 0, S("http://page.example"),
                               &(WsCallbacks){.ud = &got});
        for (int i = 0; i < ASKED; i++) {
            NetFetch f = ask(S("http://page.example/noise"));
            f.mode     = i % 3 ? MODE_NAVIGATE : MODE_CORS;
            f.origin   = i % 3 ? S("") : S("http://page.example");
            f.cache    = i % 2 ? CACHE_DEFAULT : CACHE_NO_STORE;
            all[i]     = (Res){.cancel_at = i % 8 == 7};
            res_start(n, f, &all[i]);
        }
        bool never = false;
        res_spin(n, &never, 60);
        ws_free(w);
        net_free(n);
        for (int i = 0; i < ASKED; i++)
            res_free(&all[i]);
    }
    CHECK(true);
}

static atomic_int nearby_asked;

/**
 * Know one name that is only known nearby, in the place of the function of the system.
 * @param host (const char*)
 * @param service (const char*)
 * @param hints (const struct addrinfo*)
 * @param res (struct addrinfo**)
 * @return (int)
 */
int getaddrinfo(const char* host, const char* service, const struct addrinfo* hints,
                struct addrinfo** res) {
    static struct sockaddr_in here = {.sin_family = AF_INET};
    static struct addrinfo one     = {
        .ai_family = AF_INET, .ai_addrlen = sizeof here, .ai_addr = (struct sockaddr*)&here};
    atomic_fetch_add(&nearby_asked, 1);
    if (strcmp(host, "printer.local"))
        return EAI_NONAME;
    here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    *res                 = &one;
    return 0;
}

/**
 * Leave the answer above where it is.
 * @param res (struct addrinfo*)
 * @return (void)
 */
void freeaddrinfo(struct addrinfo* res) {}

static _Atomic(SbProcess*) g_process;

/**
 * Start the real process and remember it.
 * @return (void*)
 */
static void* start_known(void) {
    SbProcess* p = sandbox_start(SB_NETWORK, S(""));
    atomic_store(&g_process, p);
    return p;
}

/**
 * Look whether a process is ready.
 * @param p (void*)
 * @return (int)
 */
static int ready_known(void* p) { return sandbox_ready(p, 0) ? 1 : sandbox_ended(p) ? -1 : 0; }

/**
 * Return the channel of a process.
 * @param p (void*)
 * @return (IpcChannel*)
 */
static IpcChannel* channel_known(void* p) { return sandbox_channel(p); }

/**
 * Return the number of a process.
 * @param p (void*)
 * @return (i64)
 */
static i64 number_known(void* p) { return sandbox_pid(p); }

/**
 * End a process, and forget it.
 * @param p (void*)
 * @return (void)
 */
static void end_known(void* p) {
    SbProcess* was = p;
    atomic_compare_exchange_strong(&g_process, &was, NULL);
    sandbox_end(p);
}

static const NetProcess known = {.start   = start_known,
                                 .ready   = ready_known,
                                 .channel = channel_known,
                                 .number  = number_known,
                                 .end     = end_known};

/**
 * Send a signal to the process, if there is one now.
 * @param what (int)
 * @return (void)
 */
static void hit(int what) {
    SbProcess* p = atomic_load(&g_process);
    if (p)
        kill((pid_t)sandbox_pid(p), what);
}

/**
 * End the process again and again while requests of all kinds are under way: each has to come to
 * an end, one that must not be repeated is not, and cookies stay.
 * @param s (Srv*)
 * @param turn (int) each ends it at other moments
 * @return (void)
 */
static void test_kills(Srv* s, int turn) {
    static Res all[LOADS];
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    Url here;
    Buf jar = {0};
    Res r   = get(n, (NetFetch){.method = S("GET"),
                                .url    = U("http://localhost:%d/resp?h=Set-Cookie:kept=1", s->port),
                                .mode   = MODE_NAVIGATE,
                                .dest   = S("document")});
    CHECK(!r.err[0]);
    res_free(&r);
    for (int k = 0; k < KILLS; k++) {
        size_t bad = 0;
        for (int i = 0; i < LOADS; i++) {
            const bool post = i % 5 == 4;
            all[i]          = (Res){0};
            res_start(n,
                      (NetFetch){.method = post ? S("POST") : S("GET"),
                                 .url = U("http://localhost:%d/resp?id=k%d.%d.%d&repeat=%d&delay=%d"
                                          "&body=0123456789abcdef",
                                          s->port, turn, k, i, i * 997, i % 7 * 3),
                                 .body  = post ? S("once") : S(""),
                                 .cache = CACHE_NO_STORE,
                                 .mode  = MODE_NAVIGATE,
                                 .dest  = S("document")},
                      &all[i]);
        }
        bool never = false;
        res_spin(n, &never, k * 4 + turn);
        hit(SIGKILL);
        for (int i = 0; i < LOADS; i++) {
            char id[24];
            CHECK(res_spin(n, &all[i].done, 20000));
            snprintf(id, sizeof id, "k%d.%d.%d", turn, k, i);
            if (i % 5 == 4)
                CHECK(srv_count(s, id) <= 1);
            if (!all[i].err[0])
                CHECK(all[i].body.n == (size_t)MAX(i * 997, 1) * 16);
            bad += all[i].err[0] != 0;
            CHECK(!all[i].err[0] || str_starts(str_c(all[i].err), S("http: the process")));
            res_free(&all[i]);
        }
        CHECK(bad < LOADS);
    }
    CHECK(net_restarts(n) >= KILLS / 2);
    url_parse(U("http://localhost:%d/", s->port), NULL, &here);
    cookies_get(n, &here, true, &jar);
    CHECK_STR(buf_str(&jar), S("kept=1"));
    url_free(&here);
    buf_free(&jar);
    net_free(n);
}

/**
 * Stop the process as a hole in it could, or sleep: a moment is no matter, for good is its end.
 * @param s (Srv*)
 * @return (void)
 */
static void test_stopped(Srv* s) {
    Net* n     = net_new(&(NetConfig){.insecure_test_mode = true});
    NetFetch f = {.method = S("GET"),
                  .url    = U("http://localhost:%d/resp?body=here", s->port),
                  .mode   = MODE_NAVIGATE,
                  .cache  = CACHE_NO_STORE,
                  .dest   = S("document")};
    for (int i = 0; i < 2; i++) {
        Res r = get(n, f);
        CHECK_STR(buf_str(&r.body), S("here"));
        res_free(&r);
        hit(SIGSTOP);
        r = (Res){0};
        res_start(n, f, &r);
        CHECK(!res_spin(n, &r.done, 1000));
        if (!i)
            hit(SIGCONT);
        CHECK(res_spin(n, &r.done, 40000));
        CHECK_STR(r.err[0] ? str_c(r.err) : buf_str(&r.body), S("here"));
        CHECK(net_restarts(n) == i);
        res_free(&r);
    }
    net_free(n);
}

/**
 * Compressed answers from the cache are decoded in the process too: end it meanwhile, or have
 * nobody wait for them any more.
 * @param s (Srv*)
 * @return (void)
 */
static void test_stored(Srv* s) {
    enum { ASKED = 20 };

    static Res all[ASKED];
    Net* n     = net_new(&(NetConfig){.insecure_test_mode = true, .cache_bytes = 1 << 20});
    NetFetch f = {.method = S("GET"),
                  .url    = U("http://localhost:%d/resp?h=Cache-Control:max-age%%3D3600"
                              "&h=Content-Encoding:br&body=%%0B%%02%%80hello%%03",
                              s->port),
                  .mode   = MODE_NAVIGATE,
                  .dest   = S("document")};
    Res r      = get(n, f);
    bool never = false;
    CHECK_STR(buf_str(&r.body), S("hello"));
    res_free(&r);
    for (int k = 0; k < 3; k++) {
        hit(SIGSTOP);
        for (int i = 0; i < ASKED; i++) {
            all[i] = (Res){0};
            res_start(n, f, &all[i]);
        }
        res_spin(n, &never, 50);
        for (int i = 0; i < ASKED; i += 4)
            net_cancel(all[i].r);
        hit(SIGKILL);
        for (int i = 0; i < ASKED; i++) {
            if (i % 4) {
                CHECK(res_spin(n, &all[i].done, 20000));
                CHECK_STR(all[i].err[0] ? str_c(all[i].err) : buf_str(&all[i].body), S("hello"));
                CHECK(all[i].cached);
            }
            res_free(&all[i]);
        }
    }
    CHECK(net_restarts(n) == 3);
    net_free(n);
}

/**
 * Open many Nets, one with nothing to do in between, and end them at once at any stage.
 * @param s (Srv*)
 * @return (void)
 */
static void test_short_lives(Srv* s) {
    for (int i = 0; i < 20; i++) {
        Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
        Res r  = {0};
        if (i % 4)
            res_start(
                n,
                (NetFetch){.method = S("GET"),
                           .url = U("http://localhost:%d/resp?repeat=50000&body=abcdefgh", s->port),
                           .mode = MODE_NAVIGATE,
                           .dest = S("document")},
                &r);
        res_spin(n, &r.done, i % 6 * 4);
        net_free(n);
        res_free(&r);
    }
    CHECK(true);
}

enum { TINY = 200000, WIDE = 200, WIDE_HEADER = 60000 };

/**
 * Take a WebSocket and send so many tiny messages at once.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_tiny(Peer* p) {
    Buf carry = {0}, b = {0};
    SReq r;
    u8 sum[EVP_MAX_MD_SIZE], text[64];
    unsigned n = 0;
    if (!peer_request(p, &r, &carry))
        return;
    buf_puts(&b, headers_get(&r.h.h, S("Sec-WebSocket-Key")));
    buf_puts(&b, S("258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    EVP_Digest(b.p, b.n, sum, &n, EVP_sha1(), NULL);
    EVP_EncodeBlock(text, sum, (int)n);
    b.n = 0;
    buf_printf(&b,
               "HTTP/1.1 101 Go\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Accept: %s\r\n\r\n",
               (const char*)text);
    for (int i = 0; i < TINY; i++)
        buf_put(&b, "\x82\x01x", 3);
    peer_write(p, buf_str(&b));
    while (!atomic_load(&p->s->stop) && peer_read(p, text, sizeof text) > 0) {
    }
    buf_free(&b);
    buf_free(&carry);
    sreq_free(&r);
}

/**
 * Count a message.
 * @param ud (void*) int
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_tiny(void* ud, Str data, bool binary) { *(int*)ud += data.n == 1 && binary; }

/**
 * A server that sends more messages than the channel lets through waits; nobody is ended for it.
 * @return (void)
 */
static void test_tiny_messages(void) {
    static Srv s;
    int got        = 0;
    Net* n         = net_new(&(NetConfig){.insecure_test_mode = true});
    WsCallbacks cb = {.ud = &got, .message = on_tiny};
    srv_start(&s, serve_tiny, NULL);
    WsConn* w = ws_connect(n, U("ws://localhost:%d/", s.port), NULL, 0, S("http://a.example"), &cb);
    bool never = false;
    for (const f64 end = now_ms() + 60000; got < TINY && now_ms() < end;)
        res_spin(n, &never, 20);
    CHECK(got == TINY);
    CHECK(net_restarts(n) == 0);
    ws_free(w);
    net_free(n);
    srv_stop(&s);
}

/**
 * A page that asks for much more at once than the channel holds gets all of it.
 * @param s (Srv*)
 * @return (void)
 */
static void test_wide_requests(Srv* s) {
    static Res all[WIDE];
    Net* n    = net_new(&(NetConfig){.insecure_test_mode = true});
    Headers h = {0};
    Buf b     = {0};
    buf_reserve(&b, WIDE_HEADER);
    memset(b.p, 'x', b.n = WIDE_HEADER);
    headers_add(&h, S("X-Wide"), buf_str(&b));
    for (int i = 0; i < WIDE; i++)
        res_start(n,
                  (NetFetch){.method  = S("GET"),
                             .url     = U("http://localhost:%d/resp?body=%d", s->port, i),
                             .headers = &h,
                             .cache   = CACHE_NO_STORE,
                             .mode    = MODE_NAVIGATE,
                             .dest    = S("document")},
                  &all[i]);
    for (int i = 0; i < WIDE; i++) {
        CHECK(res_spin(n, &all[i].done, 30000));
        CHECK_STR(all[i].err[0] ? str_c(all[i].err) : buf_str(&all[i].body), U("%d", i));
        res_free(&all[i]);
    }
    CHECK(net_restarts(n) == 0);
    headers_free(&h);
    buf_free(&b);
    net_free(n);
}

static atomic_uint settings_now;

/**
 * Return a number for the settings that the test pretends to have.
 * @return (u64)
 */
static u64 settings_known(void) { return atomic_load(&settings_now); }

/**
 * Return a request that may reach this computer.
 * @param url (Str)
 * @return (NetFetch)
 */
static NetFetch near(Str url) {
    NetFetch f = ask(url);
    f.outside  = 0;
    f.cache    = CACHE_NO_STORE;
    return f;
}

/**
 * Check that only a name the process cannot find is looked up here, once a site, and used.
 * @param s (Srv*)
 * @return (void)
 */
static void test_nearby(Srv* s) {
    NetProcess less = known;
    less.finds_less = true;
    net_use_process(&less);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    for (int i = 0; i < 3; i++) {
        Res r = get(n, near(U("http://printer.local:%d/resp?body=paper", s->port)));
        CHECK_STR(r.err[0] ? str_c(r.err) : buf_str(&r.body), S("paper"));
        res_free(&r);
    }
    CHECK(atomic_load(&nearby_asked) == 1);
    Res r = get(n, near(U("http://localhost:%d/resp?body=here", s->port)));
    CHECK_STR(buf_str(&r.body), S("here"));
    res_free(&r);
    r = get(n, ask(S("http://nobody/")));
    CHECK(str_starts(str_c(r.err), S("dns: ")));
    res_free(&r);
    CHECK(atomic_load(&nearby_asked) == 2);
    for (int i = 0; i < 2; i++) {
        NetFetch other   = near(U("http://printer.local:%d/resp?body=paper", s->port));
        other.top_origin = S("http://other.example");
        other.origin     = other.top_origin;
        other.mode       = MODE_NO_CORS;
        other.dest       = S("image");
        r                = get(n, other);
        CHECK_STR(r.err[0] ? str_c(r.err) : buf_str(&r.body), S("paper"));
        res_free(&r);
    }
    CHECK(atomic_load(&nearby_asked) == 3);
    net_free(n);
    net_use_process(&known);
}

/**
 * Other settings for names bring another process with the next question, which is no loss.
 * @param s (Srv*)
 * @return (void)
 */
static void test_settings(Srv* s) {
    NetProcess told = known;
    told.settings   = settings_known;
    net_use_process(&told);
    Net* n        = net_new(&(NetConfig){.insecure_test_mode = true});
    NetFetch f    = near(U("http://localhost:%d/resp?body=here", s->port));
    NetFetch slow = near(U("http://localhost:%d/resp?delay=6000&body=late", s->port));
    slow.method   = S("POST");
    slow.body     = S("once");
    bool never    = false;
    Res r         = get(n, f);
    const i64 was = net_process_number(n);
    CHECK_STR(buf_str(&r.body), S("here"));
    res_free(&r);
    res_spin(n, &never, 2100);
    r = get(n, f);
    CHECK(net_process_number(n) == was);
    res_free(&r);
    Res late = {0};
    res_start(n, slow, &late);
    atomic_fetch_add(&settings_now, 1);
    res_spin(n, &never, 2100);
    CHECK(net_process_number(n) == was);
    r = get(n, f);
    CHECK_STR(r.err[0] ? str_c(r.err) : buf_str(&r.body), S("here"));
    CHECK(net_process_number(n) != was && net_process_number(n) && net_restarts(n) == 0);
    CHECK(res_spin(n, &late.done, 1000) && str_starts(str_c(late.err), S("http: the settings")));
    res_free(&r);
    res_free(&late);
    net_free(n);
    net_use_process(&known);
}

/**
 * A program that is not there: requests fail at once and say why.
 * @return (void)
 */
static void test_no_program(void) {
    sandbox_set_program("/nonexistent/child");
    CHECK(!network_install());
    net_use_process(&known);
    Net* n = net_new(&(NetConfig){0});
    Res r  = get(n, ask(S("http://page.example/")));
    CHECK(str_starts(str_c(r.err), S("http: the process")));
    res_free(&r);
    net_free(n);
}

/**
 * Be the enemy, or test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbWork works[] = {{SB_NETWORK, &netwire_protocol, run_enemy, NULL}};
    static Srv s;
    if (argc == 2 && !strncmp(argv[1], "--sandbox", 9))
        return sandbox_child_main(argc, argv, works, ARRAY_LEN(works));
    CHECK(use_own_copy(argv[0]));
    CHECK(network_install());
    test_lies();
    test_flood();
    test_noise();
    use_program(argv[0], "browser-child");
    net_use_process(&known);
    srv_start(&s, serve_http, NULL);
    for (int i = 0; i < NETS; i++)
        test_kills(&s, i);
    test_stopped(&s);
    test_stored(&s);
    test_short_lives(&s);
    test_wide_requests(&s);
    test_tiny_messages();
    test_nearby(&s);
    test_settings(&s);
    srv_stop(&s);
    test_no_program();
    SRV_CHECKS();
    TEST_DONE();
}
