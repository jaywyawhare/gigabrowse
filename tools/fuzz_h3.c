#include "fuzz.h"

#ifndef _WIN32
#include "../tests/net/quic_kit.h"

/**
 * Drop what a request is told (XferOps).
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void on_head(Xfer* x, int status, Str reason, Headers* h) {}

/**
 * Drop a piece of a body (XferOps).
 * @param x (Xfer*)
 * @param d (Str)
 * @return (void)
 */
static void on_body(Xfer* x, Str d) {}

/**
 * Take the end of a request (XferOps).
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void on_end(Xfer* x, const char* err) {}

/**
 * Put what a server says on its streams into an HTTP/3 connection with two requests under way.
 * @param in (Str) for each piece a byte for the stream and its end, one for the length, the bytes
 * @return (void)
 */
static void run_h3(Str in) {
    static const XferOps ops  = {.headers = on_head, .data = on_body, .done = on_end};
    static const u8 streams[] = {3, 7, 11, 15, 0, 4, 19, 1};
    static Net* n;
    static int port;
    if (!n) {
        udp_socket(&port);
        n = kit_net();
    }
    Group g   = {.host = S("localhost"), .port = 443, .tls = true, .nconnecting = 1};
    Xfer x[2] = {0};
    size_t off[ARRAY_LEN(streams)] = {0};
    Conn* c                        = kit_open(n, &g, port);
    kit_shake(c, &(QuicLimits){1 << 20, 1 << 18, 1 << 18, 8, 3, 0});
    for (int i = 0; i < 2 && !c->dead; i++) {
        x[i] = (Xfer){.net       = n,
                      .g         = &g,
                      .c         = c,
                      .active    = true,
                      .ops       = &ops,
                      .method    = S("GET"),
                      .scheme    = S("https"),
                      .authority = S("localhost"),
                      .target    = S("/"),
                      .no_retry  = true};
        h3_start(c, &x[i]);
    }
    Buf p      = {0};
    c->q->busy = true;
    for (u64 pn = 1; in.n && pn < 64 && !c->dead; pn++) {
        u8 how     = fuzz_byte(&in);
        size_t len = MIN((size_t)fuzz_byte(&in), in.n), s = how % ARRAY_LEN(streams);
        p.n = 0;
        put_varint(&p, 14 | (how >> 7));
        put_varint(&p, streams[s]);
        put_varint(&p, off[s]);
        put_varint(&p, len);
        buf_puts(&p, str_sub(in, 0, len));
        off[s] += len;
        in = str_sub(in, len, in.n);
        on_frames(c->q, QS_APP, c->fd, pn, buf_str(&p));
        c->q->busy = false;
        quic_run(c);
        c->q->busy = true;
    }
    c->q->busy = false;
    buf_free(&p);
    if (!c->dead)
        conn_fail(c, "end");
    for (int i = 0; i < 2; i++)
        xfer_free(&x[i]);
    kit_close(c);
}

static const Str h3_seeds[] = {
    S("\0\x03\0\4\0\1\x01\x02\x3f\x01\x04\x05\x01\x03\0\0\xd9\x85\x07\0\5hello"),
};

#define TARGET(name) {#name, run_##name, name##_seeds, ARRAY_LEN(name##_seeds), NULL}

const FuzzTarget fuzz_targets[] = {TARGET(h3), {0}};
#else
const FuzzTarget fuzz_targets[] = {{0}};
#endif
