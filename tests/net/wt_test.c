#include "apart.h"
#include "wt_server.h"

enum { SOON_MS = 8000, KEPT = 300 };

typedef struct Seen {
    u64 id, reset, stop;
    Buf data;
    size_t size, told;
    bool fin, was_reset, was_stopped;
} Seen;

typedef struct Session {
    Net* n;
    WsConn* w;
    bool opened, ready, closed, failed, clean, drained, got_close, holds, counted;
    int code;
    u64 room, close_code, written, written_of[8], token_id[8];
    char reason[64];
    Seen s[KEPT];
    int nstreams;
    Buf datagrams;
} Session;

/**
 * Send a message to the session.
 * @param g (Session*)
 * @param kind (WtKind)
 * @param id (u64)
 * @param n (u64)
 * @param data (Str)
 * @return (void)
 */
static void say(Session* g, WtKind kind, u64 id, u64 n, Str data) {
    Buf b = {0};
    wt_put(&b, kind, id, n, data);
    ws_send(g->w, buf_str(&b), true);
    buf_free(&b);
}

/**
 * Return what is known of a stream.
 * @param g (Session*)
 * @param id (u64)
 * @return (Seen*)
 */
static Seen* seen(Session* g, u64 id) {
    for (int i = 0; i < g->nstreams; i++)
        if (g->s[i].id == id)
            return &g->s[i];
    CHECK(g->nstreams < KEPT);
    g->s[g->nstreams].id = id;
    return &g->s[g->nstreams++];
}

/**
 * Tell the session that what has come was read.
 * @param g (Session*)
 * @param s (Seen*)
 * @return (void)
 */
static void consume(Session* g, Seen* s) {
    if (s->size > s->told)
        say(g, WT_READ, s->id, s->size - s->told, S(""));
    s->told = s->size;
}

/**
 * WsCallbacks.open.
 * @param ud (void*)
 * @param protocol (Str)
 * @param extensions (Str)
 * @return (void)
 */
static void on_open(void* ud, Str protocol, Str extensions) { ((Session*)ud)->opened = true; }

/**
 * WsCallbacks.message.
 * @param ud (void*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_message(void* ud, Str data, bool binary) {
    Session* g = ud;
    WtMsg m;
    CHECK(binary && wt_get(data, &m));
    switch (m.kind) {
    case WT_READY:
        g->ready = true;
        g->room  = m.n;
        break;
    case WT_OPENED:
        CHECK(m.id < ARRAY_LEN(g->token_id));
        g->token_id[m.id] = m.n + 1;
        break;
    case WT_INCOMING:
        seen(g, m.id);
        break;
    case WT_DATA: {
        Seen* s = seen(g, m.id);
        buf_puts(&s->data, m.data);
        s->size += m.data.n;
        if (!g->holds)
            consume(g, s);
        break;
    }
    case WT_FIN:
        seen(g, m.id)->fin = true;
        break;
    case WT_RESET:
        seen(g, m.id)->was_reset = true;
        seen(g, m.id)->reset     = m.n;
        break;
    case WT_STOP:
        seen(g, m.id)->was_stopped = true;
        seen(g, m.id)->stop        = m.n;
        break;
    case WT_WRITTEN:
        g->written += m.n;
        g->written_of[m.id / 4 % 8] += m.n;
        break;
    case WT_DATAGRAM:
        buf_puts(&g->datagrams, m.data);
        buf_putc(&g->datagrams, '|');
        break;
    case WT_CLOSE:
        g->got_close  = true;
        g->close_code = m.id;
        snprintf(g->reason, sizeof g->reason, STR_FMT, STR_ARG(m.data));
        break;
    case WT_STATS:
        g->counted = true;
        break;
    case WT_DRAIN:
        g->drained = true;
        break;
    default:
        CHECK(!"a message for this side");
    }
}

/**
 * WsCallbacks.error.
 * @param ud (void*)
 * @return (void)
 */
static void on_error(void* ud) { ((Session*)ud)->failed = true; }

/**
 * WsCallbacks.closed.
 * @param ud (void*)
 * @param code (int)
 * @param reason (Str)
 * @param clean (bool)
 * @return (void)
 */
static void on_closed(void* ud, int code, Str reason, bool clean) {
    Session* g = ud;
    g->closed  = true;
    g->code    = code;
    g->clean   = clean;
}

/**
 * Ask for a session.
 * @param n (Net*)
 * @param url (Str)
 * @param reach (WsReach)
 * @return (Session*)
 */
static Session* ask(Net* n, Str url, WsReach reach) {
    Session* g     = xcalloc(1, sizeof *g);
    g->n           = n;
    WsCallbacks cb = {g, on_open, on_message, on_closed, on_error};
    g->w = wt_connect_within(n, url, NULL, 0, S("https://localhost"), S("https://localhost"),
                             &reach, &cb);
    return g;
}

/**
 * Free a session that was asked for.
 * @param g (Session*)
 * @return (void)
 */
static void drop(Session* g) {
    ws_free(g->w);
    for (int i = 0; i < g->nstreams; i++)
        buf_free(&g->s[i].data);
    buf_free(&g->datagrams);
    free(g);
}

/**
 * Run the callbacks until cond holds; the test fails when it does not in time.
 */
#define UNTIL(g, cond)                                                                             \
    do {                                                                                           \
        for (f64 end_ = now_ms() + SOON_MS; !(cond) && now_ms() < end_;) {                         \
            os_bell_wait(net_fd((g)->n), 10);                                                      \
            net_poll((g)->n);                                                                      \
        }                                                                                          \
        CHECK(cond);                                                                               \
    } while (0)

/**
 * Run the callbacks for a while.
 * @param n (Net*)
 * @param ms (int)
 * @return (void)
 */
static void idle(Net* n, int ms) {
    for (f64 end = now_ms() + ms; now_ms() < end;) {
        os_bell_wait(net_fd(n), 10);
        net_poll(n);
    }
}

/**
 * Ask for a session on a path of the server.
 * @param n (Net*)
 * @param v (const WtSrv*)
 * @param path (const char*)
 * @return (Session*)
 */
static Session* ask_path(Net* n, const WtSrv* v, const char* path) {
    char url[128];
    snprintf(url, sizeof url, "https://localhost:%d%s", v->port, path);
    return ask(n, str_c(url), (WsReach){0});
}

/**
 * Open a session on a path of the server.
 * @param n (Net*)
 * @param v (const WtSrv*)
 * @param path (const char*)
 * @return (Session*) open
 */
static Session* session(Net* n, const WtSrv* v, const char* path) {
    Session* g = ask_path(n, v, path);
    UNTIL(g, g->ready || g->closed);
    CHECK(g->opened && g->ready && !g->closed);
    return g;
}

/**
 * Ask for a stream and wait for its id.
 * @param g (Session*)
 * @param token (u64) below 8
 * @param uni (bool)
 * @return (u64)
 */
static u64 open_stream(Session* g, u64 token, bool uni) {
    say(g, WT_OPEN, token, uni, S(""));
    UNTIL(g, g->token_id[token]);
    return g->token_id[token] - 1;
}

/**
 * The request names what it is, carries no cookie, and streams echo both ways.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_streams(Net* n, WtSrv* v) {
    Session* g = session(n, v, "/echo?q=1");
    CHECK(strstr(v->heads, ":method: CONNECT\n:protocol: webtransport\n"));
    CHECK(strstr(v->heads, ":path: /echo?q=1\n"));
    CHECK(strstr(v->heads, "origin: https://localhost\n"));
    CHECK(!strstr(v->heads, "cookie:"));
    char origin[64];
    Url u;
    Buf jar = {0};
    snprintf(origin, sizeof origin, "https://localhost:%d/", v->port);
    CHECK(url_parse(str_c(origin), NULL, &u));
    cookies_get(n, &u, true, &jar);
    CHECK_STR(buf_str(&jar), S(""));
    url_free(&u);
    buf_free(&jar);
    u64 bidi = open_stream(g, 1, false);
    CHECK(!(bidi & 3));
    say(g, WT_DATA, bidi, 0, S("hello"));
    say(g, WT_FIN, bidi, 0, S(""));
    UNTIL(g, seen(g, bidi)->fin);
    CHECK_STR(buf_str(&seen(g, bidi)->data), S("hello"));
    u64 uni = open_stream(g, 2, true);
    CHECK((uni & 3) == 2);
    say(g, WT_DATA, uni, 0, S("one way"));
    say(g, WT_FIN, uni, 0, S(""));
    UNTIL(g, g->nstreams == 2 && g->s[1].fin);
    CHECK((g->s[1].id & 3) == 3);
    CHECK_STR(buf_str(&g->s[1].data), S("one way"));
    u64 large = open_stream(g, 3, false);
    Buf up    = {0};
    for (size_t i = 0; i < 3u << 20; i++)
        buf_putc(&up, (char)(i * 31 >> 3));
    const u64 before = g->written;
    for (size_t at = 0; at < up.n; at += 65536)
        say(g, WT_DATA, large, 0, str_sub(buf_str(&up), at, MIN(at + 65536, up.n)));
    say(g, WT_FIN, large, 0, S(""));
    UNTIL(g, seen(g, large)->fin);
    CHECK(str_eq(buf_str(&seen(g, large)->data), buf_str(&up)));
    UNTIL(g, g->written - before == up.n);
    buf_free(&up);
    drop(g);
}

/**
 * The server opens streams of both kinds, and more in turn than it may have open at once.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_from_server(Net* n, WtSrv* v) {
    Session* g = session(n, v, "/push");
    UNTIL(g, seen(g, 7)->fin && seen(g, 1)->size == 4);
    CHECK_STR(buf_str(&seen(g, 7)->data), S("from the server"));
    CHECK_STR(buf_str(&seen(g, 1)->data), S("ping"));
    say(g, WT_DATA, 1, 0, S("pong"));
    UNTIL(g, seen(g, 1)->size == 8);
    CHECK_STR(buf_str(&seen(g, 1)->data), S("pingpong"));
    drop(g);
    g = session(n, v, "/many");
    UNTIL(g, g->nstreams == 250 && g->s[249].fin);
    drop(g);
}

/**
 * The server may send no more than script has read plus the window.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_backpressure(Net* n, WtSrv* v) {
    Session* g = ask_path(n, v, "/big");
    g->holds   = true;
    UNTIL(g, seen(g, 7)->size > 5u << 20);
    idle(n, 500);
    Seen* s = seen(g, 7);
    CHECK(s->size <= 6u << 20 && !s->fin);
    g->holds = false;
    consume(g, s);
    UNTIL(g, seen(g, 7)->fin);
    s = seen(g, 7);
    CHECK(s->size == WTS_BIG);
    for (size_t i = 0; i < s->data.n; i++)
        CHECK(s->data.p[i] == (char)(i * 7 + (i >> 8)));
    drop(g);
}

/**
 * Datagrams go and come; one that does not fit is dropped.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_datagrams(Net* n, WtSrv* v) {
    Session* g = session(n, v, "/echo");
    CHECK(g->room > 1000 && g->room < 1250);
    Buf big = {0};
    for (int i = 0; i < 4000; i++)
        buf_putc(&big, 'x');
    say(g, WT_DATAGRAM, 0, 0, buf_str(&big));
    big.n = (size_t)g->room;
    say(g, WT_DATAGRAM, 0, 0, buf_str(&big));
    say(g, WT_DATAGRAM, 0, 0, S("small"));
    UNTIL(g, str_find(buf_str(&g->datagrams), S("small|")) >= 0);
    CHECK(g->datagrams.n == g->room + 7);
    buf_free(&big);
    drop(g);
}

/**
 * Either side gives up one direction of a stream, with a code.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_reset_stop(Net* n, WtSrv* v) {
    Session* g = session(n, v, "/echo");
    u64 a      = open_stream(g, 1, false);
    say(g, WT_DATA, a, 0, S("RESET"));
    UNTIL(g, seen(g, a)->was_reset);
    CHECK(seen(g, a)->reset == 42);
    u64 b = open_stream(g, 2, false);
    say(g, WT_DATA, b, 0, S("STOP"));
    UNTIL(g, seen(g, b)->was_stopped);
    CHECK(seen(g, b)->stop == 43);
    u64 c = open_stream(g, 3, false);
    say(g, WT_DATA, c, 0, S("x"));
    UNTIL(g, seen(g, c)->size == 1);
    say(g, WT_RESET, c, 5, S(""));
    UNTIL(g, str_find(buf_str(&g->datagrams), S("reset:52e4a40fa8e0|")) >= 0);
    u64 d = open_stream(g, 4, false);
    say(g, WT_DATA, d, 0, S("y"));
    UNTIL(g, seen(g, d)->size == 1);
    say(g, WT_STOP, d, 30, S(""));
    UNTIL(g, str_find(buf_str(&g->datagrams), S("stop:52e4a40fa8fa|")) >= 0);
    drop(g);
}

/**
 * Of two streams of one send group the one with the higher order goes first, although it was filled
 * later; the server reads nothing until both are filled.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_order(Net* n, WtSrv* v) {
    enum { SIZE = 3 << 20 };

    Session* g  = session(n, v, "/echo");
    const u64 a = open_stream(g, 1, false), b = open_stream(g, 2, false);
    const u32 group = 0;
    Buf piece       = {0};
    for (int i = 0; i < SIZE; i++)
        buf_putc(&piece, 'x');
    say(g, WT_ORDER, b, 7, str_n((const char*)&group, sizeof group));
    atomic_store(&v->held, 1);
    UNTIL(g, atomic_load(&v->parked));
    say(g, WT_DATA, a, 0, buf_str(&piece));
    say(g, WT_DATA, b, 0, buf_str(&piece));
    say(g, WT_STATS, 0, 0, S(""));
    UNTIL(g, g->counted);
    atomic_store(&v->held, 0);
    UNTIL(g, g->written_of[b / 4] == SIZE);
    CHECK(g->written_of[a / 4] < SIZE / 2);
    UNTIL(g, g->written_of[a / 4] == SIZE);
    buf_free(&piece);
    drop(g);
}

/**
 * The client closes, the server closes, and it asks to close soon.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @return (void)
 */
static void test_close(Net* n, WtSrv* v) {
    Session* g = session(n, v, "/echo");
    say(g, WT_CLOSE, 3, 0, S("done"));
    UNTIL(g, g->closed);
    CHECK(g->clean && !g->failed && g->code == 1000);
    CHECK(atomic_load(&v->close_code) == 3);
    CHECK_STR(str_c(v->reason), S("done"));
    drop(g);
    g                = session(n, v, "/echo");
    const int closed = atomic_load(&v->closed);
    drop(g);
    g = ask_path(n, v, "/close");
    UNTIL(g, g->closed);
    CHECK(g->got_close && g->close_code == 7 && g->clean);
    CHECK_STR(str_c(g->reason), S("bye"));
    CHECK(atomic_load(&v->closed) == closed + 1 && !atomic_load(&v->close_code));
    drop(g);
    g = ask_path(n, v, "/fin");
    UNTIL(g, g->closed);
    CHECK(g->clean && !g->got_close);
    drop(g);
    g = session(n, v, "/drain");
    UNTIL(g, g->drained);
    CHECK(!g->closed);
    drop(g);
}

/**
 * Check that a session is refused without ever being ready.
 * @param n (Net*)
 * @param url (const char*)
 * @param reach (WsReach)
 * @return (void)
 */
static void refused(Net* n, const char* url, WsReach reach) {
    Session* g = ask(n, str_c(url), reach);
    UNTIL(g, g->closed);
    CHECK(g->failed && !g->ready && !g->clean && g->code == 1006);
    drop(g);
}

/**
 * Answer a question about the local network.
 * @param ud (void*) Net*
 * @param q (const NetNear*)
 * @return (void)
 */
static void allow(void* ud, const NetNear* q) { net_near_answer(ud, q->id, q->what); }

/**
 * What may not be reached is refused before a packet goes out.
 * @param n (Net*)
 * @param v (WtSrv*)
 * @param c (const Cert*)
 * @return (void)
 */
static void test_refusals(Net* n, WtSrv* v, const Cert* c) {
    char url[96];
    snprintf(url, sizeof url, "https://localhost:%d/deny", v->port);
    refused(n, url, (WsReach){0});
    const int conns = atomic_load(&v->conns);
    snprintf(url, sizeof url, "http://localhost:%d/echo", v->port);
    refused(n, url, (WsReach){0});
    refused(n, "https://localhost:25/echo", (WsReach){0});
    snprintf(url, sizeof url, "https://localhost:%d/echo", v->port);
    refused(n, url, (WsReach){.outside = NEAR_ALL});
    CHECK(atomic_load(&v->conns) == conns);
    Session* g = ask(n, str_c(url), (WsReach){.outside = NEAR_ALL, .near_ask = NEAR_ALL});
    net_set_near(n, allow, n);
    UNTIL(g, g->ready);
    drop(g);
    net_set_proxy(n, S("http://127.0.0.1:9"));
    refused(n, "https://transport.test/echo", (WsReach){0});
    net_set_proxy(n, S(""));
    WtSrv plain;
    wts_start(&plain, c);
    plain.no_sessions = true;
    snprintf(url, sizeof url, "https://localhost:%d/echo", plain.port);
    refused(n, url, (WsReach){0});
    CHECK(!atomic_load(&plain.sessions));
    wts_stop(&plain);
}

/**
 * Run the tests of WebTransport against a server on this machine.
 * @return (int)
 */
int main(void) {
    apart_begin();
    Cert c = make_cert("localhost", "DNS:localhost", NULL, -3600, 3600);
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    WtSrv v;
    wts_start(&v, &c);
    test_streams(n, &v);
    wts_stop(&v);
    wts_start(&v, &c);
    test_from_server(n, &v);
    test_backpressure(n, &v);
    test_datagrams(n, &v);
    test_order(n, &v);
    test_reset_stop(n, &v);
    wts_stop(&v);
    wts_start(&v, &c);
    test_close(n, &v);
    test_refusals(n, &v, &c);
    net_free(n);
    wts_stop(&v);
    cert_free(&c);
    TEST_DONE();
}
