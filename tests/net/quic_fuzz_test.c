#include "quic_kit.h"

enum { ROUNDS = 6000, PACKETS = 24, REQUESTS = 4, TIME_MS = 60000 };

static u32 dice = 1;

typedef struct Ask {
    Xfer x;
    int ends, heads;
} Ask;

/**
 * Return a made-up number below n (xorshift).
 * @param n (u32)
 * @return (u32)
 */
static u32 roll(u32 n) {
    dice ^= dice << 13;
    dice ^= dice >> 17;
    dice ^= dice << 5;
    return dice % n;
}

/**
 * Count the head of an answer, and stop or drop the request now and then (XferOps).
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void on_head(Xfer* x, int status, Str reason, Headers* h) {
    CHECK(!((Ask*)x->owner)->heads++ && status >= 200);
    if (!roll(8))
        xfer_pause(x, true);
}

/**
 * Take a piece of a body, and drop the request now and then (XferOps).
 * @param x (Xfer*)
 * @param d (Str)
 * @return (void)
 */
static void on_body(Xfer* x, Str d) {
    CHECK(((Ask*)x->owner)->heads == 1 && !((Ask*)x->owner)->ends);
    if (!roll(32))
        xfer_cancel(x);
}

/**
 * Count the end of a request (XferOps).
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void on_end(Xfer* x, const char* err) { CHECK(!((Ask*)x->owner)->ends++); }

/**
 * Append a frame of HTTP/3.
 * @param o (Buf*)
 * @param type (u64)
 * @param body (Str)
 * @return (void)
 */
static void put_h3(Buf* o, u64 type, Str body) {
    put_varint(o, type);
    put_varint(o, roll(40) ? body.n : roll(1 << 20));
    buf_puts(o, body);
}

/**
 * Append what an answer on the stream of a request may look like.
 * @param o (Buf*)
 * @return (void)
 */
static void put_answer(Buf* o) {
    static const char* const heads[] = {
        "\0\0\xd9",
        "\0\0\xd9\x54\1"
        "5",
        "\0\0\xd8\xd9",
        "\2\0\xd9\x80",
        "\0\0\x5f\x1d\3"
        "103",
        "\xff\x7f\0\x80",
    };
    static const size_t sizes[] = {3, 6, 4, 4, 8, 4};
    size_t i                    = roll(ARRAY_LEN(heads));
    put_h3(o, 1, str_n(heads[i], sizes[i]));
    for (u32 k = roll(3); k--;)
        put_h3(o, roll(6) ? 0 : roll(0x40), S("hello"));
}

/**
 * Append what the server may say on a stream of its own.
 * @param o (Buf*)
 * @param kind (u32) of the stream
 * @return (void)
 */
static void put_own(Buf* o, u32 kind) {
    put_varint(o, kind);
    if (!kind) {
        put_h3(o, 4, S("\1\x50\0\7\x10\6\x40\x64"));
        if (!roll(3))
            put_h3(o, 7, str_n((char[]){(char)(4 * roll(5))}, 1));
        if (!roll(8))
            put_h3(o, roll(16), S("\4"));
    } else if (kind == 2)
        buf_put(o, "\x3f\xe1\x1f\xd0\1x\x4a\1y\1z\0\x80", 3 + roll(9));
    else
        buf_put(o, "\x80\x44\1\x84", 1 + roll(4));
}

/**
 * Append a STREAM frame with a part of what a stream carries.
 * @param o (Buf*)
 * @return (void)
 */
static void put_stream(Buf* o) {
    Buf b  = {0};
    u32 id = roll(3) ? 4 * roll(REQUESTS + 1) : 4 * roll(5) + 3;
    if (id & 1)
        put_own(&b, roll(8) ? (u32[]){0, 3, 2, 0x21, 1}[id / 4] : roll(5));
    else
        put_answer(&b);
    size_t from = roll(4) ? 0 : roll((u32)b.n), to = roll(4) ? b.n : from + roll((u32)(b.n - from));
    bool fin = roll(2) && !(id & 1);
    put_varint(o, 14 | fin);
    put_varint(o, id);
    put_varint(o, roll(60) ? from : roll(1 << 30));
    put_varint(o, to - from);
    buf_puts(o, str_sub(buf_str(&b), from, to));
    buf_free(&b);
}

/**
 * Append a frame of QUIC: one that carries a stream, or another with numbers that fit or not.
 * @param o (Buf*)
 * @return (void)
 */
static void put_quic(Buf* o) {
    if (roll(3)) {
        put_stream(o);
        return;
    }
    static const u8 numbers[] = {0, 0, 4, 7, 3, 2, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
                                 1, 2, 1, 1, 1, 2, 1, 1, 2, 1, 0, 0, 3, 2, 0, 1};
    u32 type                  = roll(16) ? roll(0x1a) : roll(0x34);
    if (type >= 8 && type < 16)
        type = 0x10;
    put_varint(o, type);
    for (int i = 0; type < ARRAY_LEN(numbers) && i < numbers[type]; i++)
        put_varint(o, roll(12) ? roll(24) : (u64)roll(UINT32_MAX) << 24);
    if (type == 0x18) {
        buf_putc(o, 8);
        for (int i = 0; i < 24; i++)
            buf_putc(o, (char)roll(256));
    } else if (type == 0x1a || type == 0x1b)
        for (int i = 0; i < 8; i++)
            buf_putc(o, (char)roll(256));
}

/**
 * Put packets into a connection until it breaks.
 * @param q (Quic*)
 * @param a (Ask*) those under way
 * @return (void)
 */
static void talk(Quic* q, Ask* a) {
    Buf p = {0};
    f64 wake;
    q->busy = true;
    for (u64 pn = 1; pn <= PACKETS && !q->c->dead; pn++) {
        p.n = 0;
        for (u32 k = 1 + roll(4); k--;)
            put_quic(&p);
        if (!roll(6))
            p.p[roll((u32)p.n)] = (char)roll(256);
        if (!roll(20))
            p.n -= roll((u32)p.n);
        u8* text = xmalloc(p.n + 1);
        memcpy(text, p.p, p.n);
        on_frames(q, QS_APP, q->c->fd, pn, str_n((char*)text, p.n));
        free(text);
        q->busy = false;
        quic_run(q->c);
        if (!roll(4) && !q->c->dead)
            quic_timers(q->c, now_ms() + roll(3000), &wake);
        q->busy = true;
        if (!roll(10))
            xfer_cancel(&a[roll(REQUESTS)].x);
        if (!roll(10))
            xfer_pause(&a[roll(REQUESTS)].x, false);
    }
    q->busy = false;
    buf_free(&p);
}

/**
 * Have one connection with some requests, and end it.
 * @param n (Net*) of kit_net
 * @param port (int) nobody reads there
 * @return (void)
 */
static void connection(Net* n, int port) {
    static const XferOps ops = {.headers = on_head, .data = on_body, .done = on_end};
    Group g                  = {.host = S("localhost"), .port = 443, .tls = true, .nconnecting = 1};
    Ask a[REQUESTS]          = {0};
    static const char body[3000];
    Conn* c = kit_open(n, &g, port);
    kit_shake(c, &(QuicLimits){1 << 20, 1 << 18, 1 << 18, REQUESTS, 3, 0});
    for (int i = 0; i < REQUESTS && !c->dead; i++) {
        a[i].x = (Xfer){.net       = n,
                        .g         = &g,
                        .c         = c,
                        .active    = true,
                        .ops       = &ops,
                        .owner     = &a[i],
                        .method    = S("GET"),
                        .scheme    = S("https"),
                        .authority = S("localhost"),
                        .target    = S("/"),
                        .no_retry  = true,
                        .body      = str_n(body, i & 1 ? sizeof body : 0)};
        h3_start(c, &a[i].x);
    }
    talk(c->q, a);
    if (!c->dead)
        conn_fail(c, "end");
    for (int i = 0; i < REQUESTS; i++) {
        CHECK(a[i].ends <= 1);
        xfer_free(&a[i].x);
    }
    CHECK(!g.q);
    kit_close(c);
}

/**
 * Read made-up parameters, heads of packets and Alt-Svc headers.
 * @return (void)
 */
static void test_readers(void) {
    static const char* const said[] = {"h3=\":443\"; ma=60", "h3=\":443\",h2=\"a:1\"", "clear"};
    for (int i = 0; i < 200000; i++) {
        size_t n = roll(64);
        char* p  = xmalloc(n + 1);
        for (size_t k = 0; k < n; k++)
            p[k] = (char)(roll(3) ? roll(24) : roll(256));
        QuicHead h;
        if (quic_head(str_n(p, n), 0, &h))
            CHECK(h.at <= n && h.end <= n);
        Quic q = {.cids = {0}};
        vec_push(&q.cids, (PeerCid){0});
        quic_take_params(&q, str_n(p, n));
        for (size_t k = 0; k < q.cids.n; k++)
            str_free(&q.cids.p[k].id);
        vec_free(&q.cids);
        Str s = str_c(said[roll(3)]);
        n     = MIN(n, s.n);
        memcpy(p, s.p, n);
        if (n)
            p[roll((u32)n)] = (char)roll(256);
        int port = 443;
        f64 age;
        if (alt_parse(str_n(p, n), S("a"), &port, &age))
            CHECK(port > 0 && port < 65536 && age >= 0);
        free(p);
    }
}

/**
 * Run the rounds.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    int rounds = argc > 1 ? atoi(argv[1]) : ROUNDS, port, i;
    int sink   = udp_socket(&port);
    f64 until  = now_ms() + TIME_MS;
    Net* n     = kit_net();
    for (i = 0; i < rounds && !t_fail_ && now_ms() < until; i++) {
        dice = (u32)i * 2654435761u + 1;
        connection(n, port);
    }
    if (t_fail_)
        fprintf(stderr, "round %d\n", i - 1);
    test_readers();
    kit_net_free(n);
    close(sink);
    TEST_DONE();
}
