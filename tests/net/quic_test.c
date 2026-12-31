#include "quic_kit.h"

static const u32 extensions[] = {0, 10, 13, 16, 27, 43, 45, 51, 57, 17613, 51764, 65037};
static const u32 parameters[] = {0x01, 0x03, 0x04, 0x05, 0x06, 0x07,
                                 0x08, 0x09, 0x0f, 0x11, 0x20, 0x3128};

/**
 * Turn digits into bytes.
 * @param s (const char*)
 * @param b (Buf*) emptied first
 * @return (Str) what is in b then
 */
static Str bytes(const char* s, Buf* b) {
    b->n = 0;
    for (; s[0] && s[1]; s += 2)
        buf_putc(b, (char)(ch_hex(s[0]) << 4 | ch_hex(s[1])));
    return buf_str(b);
}

/**
 * Follow the examples of RFC 9001, appendix A, and RFC 9000, A.1.
 * @return (void)
 */
static void test_keys(void) {
    Buf id = {0}, b = {0};
    QuicKeys k = {0};
    u64 v;
    bytes("8394c8f03e515708", &id);
    CHECK(quic_keys_initial(&k, buf_str(&id), false, true));
    CHECK_STR(str_n((char*)k.iv, 12), bytes("fa044b2f42a3fd3b46fb255c", &b));
    quic_keys_free(&k);
    k = (QuicKeys){0};
    CHECK(quic_keys_initial(&k, buf_str(&id), true, false));
    CHECK_STR(str_n((char*)k.iv, 12), bytes("0ac1493ca1905853b0bba03e", &b));
    quic_keys_free(&k);
    bytes("ff000000010008f067a5502a4262b5746f6b656e04a265ba2eff4d829058fb3f0f2496ba", &b);
    CHECK(quic_retry_ok(buf_str(&id), buf_str(&b)));
    b.p[20] ^= 1;
    CHECK(!quic_retry_ok(buf_str(&id), buf_str(&b)));
    Str s = bytes("c2197c5eff14e88c9d7f3e7d7bbd40254029", &b);
    CHECK(wire_varint(&s, &v) && v == 151288809941952652);
    CHECK(wire_varint(&s, &v) && v == 494878333);
    CHECK(wire_varint(&s, &v) && v == 15293);
    CHECK(wire_varint(&s, &v) && v == 37 && s.n == 2);
    CHECK(!wire_varint(&(Str){s.p, 0}, &v));
    CHECK(quic_full_number(0x9b32, 2, 0xa82f30eb) == 0xa82f9b32);
    buf_free(&id);
    buf_free(&b);
}

/**
 * Follow the examples of RFC 9204, appendix B.
 * @return (void)
 */
static void test_headers(void) {
    QpDecoder d = {.limit = 4096};
    Headers h   = {0};
    Buf b       = {0};
    bool big;
    CHECK(qpack_decode(&d, 0, bytes("0000510b2f696e6465782e68746d6c", &b), &h, &big) == 1);
    CHECK(h.n == 1);
    CHECK_STR(headers_get(&h, S(":path")), S("/index.html"));
    headers_free(&h);
    h = (Headers){0};
    CHECK(!qpack_decode(&d, 4, bytes("03811011", &b), &h, &big));
    CHECK(qpack_instructions(&d, bytes("3fbd01c00f7777772e6578616d706c652e636f6d", &b)));
    CHECK(qpack_instructions(&d, bytes("c10c2f73616d706c652f70617468", &b)));
    CHECK(qpack_decode(&d, 4, bytes("03811011", &b), &h, &big) == 1);
    CHECK_STR(headers_get(&h, S(":authority")), S("www.example.com"));
    CHECK_STR(headers_get(&h, S(":path")), S("/sample/path"));
    CHECK(d.out.n && d.out.p[d.out.n - 1] == (char)0x84);
    headers_free(&h);
    h = (Headers){0};
    CHECK(qpack_decode(&d, 8, bytes("0000ff", &b), &h, &big) < 0);
    headers_free(&h);
    qpack_decoder_free(&d);
    buf_free(&b);
}

/**
 * Take an instruction to insert an entry in pieces of one byte, and refuse one as soon as it is
 * known to be wrong instead of waiting for more.
 * @return (void)
 */
static void test_pieces(void) {
    enum { LONG = 30000 };

    static const struct {
        const char* hex;
        bool ok;
    } said[] = {
        {"3fe11f41ff", true},           {"3fe11f61ff0178", false},
        {"3fe11fc181fe", false},        {"3fe11fc184ffffffff", false},
        {"3fffffffffff", true},         {"3fffffffffffff", false},
        {"3fe11fc17fffffffffff", true}, {"3fe11fc17fffffffffffff", false},
        {"3fe11fc17fffffff7f", false},  {"3fe11f8000", false},
    };

    Buf b = {0};
    for (size_t i = 0; i < ARRAY_LEN(said); i++) {
        QpDecoder d = {.limit = 4096};
        CHECK(qpack_instructions(&d, bytes(said[i].hex, &b)) == said[i].ok);
        qpack_decoder_free(&d);
    }
    QpDecoder d = {.limit = 65536};
    Buf name = {0}, value = {0};
    for (int i = 0; i < LONG; i++) {
        buf_putc(&name, (char)('a' + i % 26));
        buf_putc(&value, (char)('0' + i % 10));
    }
    b.n = 0;
    hp_put_int(&b, 0x20, 5, 65536);
    hp_put_str(&b, 0x40, 5, buf_str(&name));
    hp_put_str(&b, 0, 7, buf_str(&value));
    for (size_t i = 0; i < b.n; i++) {
        CHECK(qpack_instructions(&d, str_n(b.p + i, 1)));
        CHECK(d.inserted == (i + 1 == b.n));
    }
    CHECK(d.t.n == 1 && !d.in.n);
    if (d.t.n) {
        CHECK_STR(hp_table_at(&d.t, 0)->name, buf_str(&name));
        CHECK_STR(hp_table_at(&d.t, 0)->value, buf_str(&value));
    }
    qpack_decoder_free(&d);
    buf_free(&name);
    buf_free(&value);
    buf_free(&b);
}

/**
 * Take the pieces of the ClientHello out of the first packets.
 * @param sink (int) where they went
 * @param hello (Buf*)
 * @return (int) how many packets
 */
static int gather(int sink, Buf* hello) {
    u8 d[2048];
    int packets = 0;
    QuicKeys k  = {0};
    buf_reserve(hello, 8192);
    for (ssize_t n; poll(&(struct pollfd){sink, POLLIN, 0}, 1, 200) > 0 &&
                    (n = recv(sink, d, sizeof d, 0)) > 0;
         packets++) {
        QuicHead h;
        Str p, data;
        u64 pn, type, off, len;
        CHECK(n == 1250 && quic_head(str_n((char*)d, (size_t)n), 0, &h) && h.type == QP_INITIAL);
        CHECK(h.dcid.n == 8 && !h.scid.n && !h.token.n && h.end == 1250);
        if (!packets)
            CHECK(quic_keys_initial(&k, h.dcid, false, false));
        if (!quic_unprotect(&k, d, &h, (u64)packets, &pn, &p)) {
            CHECK(!"packet opened");
            break;
        }
        CHECK(pn == (u64)packets + 1);
        while (p.n && wire_varint(&p, &type)) {
            CHECK(type <= 1 || type == 6);
            if (type != 6)
                continue;
            bool ok = wire_varint(&p, &off) && wire_varint(&p, &len) && wire_take(&p, len, &data) &&
                      off + len <= 8192;
            CHECK(ok);
            if (!ok)
                break;
            memcpy(hello->p + off, data.p, data.n);
            hello->n = MAX(hello->n, off + len);
        }
    }
    quic_keys_free(&k);
    return packets;
}

/**
 * Tell whether a number is in a list.
 * @param v (const u32*)
 * @param n (size_t)
 * @param x (u64)
 * @return (bool)
 */
static bool listed(const u32* v, size_t n, u64 x) {
    bool found = false;
    for (size_t i = 0; i < n; i++)
        found |= v[i] == x;
    return found;
}

/**
 * Check our transport parameters: those of that browser, and one that nobody knows.
 * @param p (Str)
 * @return (void)
 */
static void check_parameters(Str p) {
    size_t known = 0, unknown = 0;
    while (p.n) {
        u64 id, n;
        Str v;
        if (!wire_varint(&p, &id) || !wire_varint(&p, &n) || !wire_take(&p, n, &v)) {
            CHECK(!"parameters are whole");
            return;
        }
        if (listed(parameters, ARRAY_LEN(parameters), id))
            known++;
        else {
            CHECK(id % 31 == 27 && v.n < 16);
            unknown++;
        }
        CHECK(id != 0x0f || !v.n);
        CHECK(id != 0x11 || v.n == 12);
    }
    CHECK(known == ARRAY_LEN(parameters) && unknown == 1);
}

/**
 * Look at the first packets as somebody on the way does, who can read them all.
 * @param n (Net*)
 * @return (void)
 */
static void test_look(Net* n) {
    Buf order[2] = {0};
    for (int i = 0; i < 2; i++) {
        int port, sink = udp_socket(&port);
        Group g   = {.host = S("localhost"), .port = 443, .tls = true};
        Buf hello = {0};
        Conn* c   = kit_open(n, &g, port);
        CHECK(gather(sink, &hello) == 2);
        Str h        = buf_str(&hello), body;
        size_t found = 0;
        CHECK(h.n > 1500 && h.p[0] == 1 && !h.p[38]);
        CHECK_STR(str_sub(h, 39, 47), S("\0\6\x13\1\x13\2\x13\3"));
        for (size_t at = 51; at + 4 <= h.n; at += 4 + body.n) {
            const u8* e = (const u8*)h.p + at;
            u32 type    = (u32)e[0] << 8 | e[1];
            body        = str_sub(h, at + 4, at + 4 + ((size_t)e[2] << 8 | e[3]));
            CHECK(listed(extensions, ARRAY_LEN(extensions), type));
            buf_printf(&order[i], "%u ", type);
            found++;
            if (type == 57)
                check_parameters(body);
            else if (type == 13)
                CHECK_STR(body, S("\0\x12\4\3\x08\4\4\1\5\3\x08\5\5\1\x08\6\6\1\2\1"));
            else if (type == 10)
                CHECK_STR(body, S("\0\x08\x11\xec\0\x1d\0\x17\0\x18"));
            else if (type == 16)
                CHECK_STR(body, S("\0\3\2h3"));
            else if (type == 43)
                CHECK_STR(body, S("\2\3\4"));
        }
        CHECK(found == ARRAY_LEN(extensions));
        kit_close(c);
        close(sink);
        buf_free(&hello);
    }
    CHECK(!str_eq(buf_str(&order[0]), buf_str(&order[1])));
    buf_free(&order[0]);
    buf_free(&order[1]);
}

/**
 * Check what may go ahead of the handshake, where somebody could send it again.
 * @param n (Net*)
 * @return (void)
 */
static void test_early(Net* n) {
    int port, sink = udp_socket(&port);
    Group g = {.host = S("localhost"), .port = 443, .tls = true};
    Conn* c = kit_open(n, &g, port);
    kit_shake(c, &(QuicLimits){1 << 20, 1 << 18, 1 << 18, 100, 3, 0});

    static const struct {
        const char *method, *body;
        bool retried, may;
    } asks[] = {{"GET", "", false, true},  {"HEAD", "", false, true},    {"POST", "", false, false},
                {"PUT", "", false, false}, {"DELETE", "", false, false}, {"GET", "x", false, false},
                {"GET", "", true, false}};

    for (size_t i = 0; i < ARRAY_LEN(asks); i++) {
        Xfer x      = {.method  = str_c(asks[i].method),
                       .body    = str_c(asks[i].body),
                       .retried = asks[i].retried};
        c->q->shook = false;
        CHECK(h3_can_start(c, &x) == asks[i].may);
        c->q->shook = true;
        CHECK(h3_can_start(c, &x));
    }
    kit_close(c);
    close(sink);
}

/**
 * Return where the next datagram came from.
 * @param sink (int)
 * @param first (u8[8]) its second to ninth byte, where the id of the server is
 * @return (int) a port, 0 when there is none
 */
static int source(int sink, u8 first[8]) {
    struct sockaddr_in a = {0};
    socklen_t n          = sizeof a;
    u8 d[2048];
    poll(&(struct pollfd){sink, POLLIN, 0}, 1, 200);
    ssize_t got = recvfrom(sink, d, sizeof d, 0, (struct sockaddr*)&a, &n);
    if (got < 9)
        return 0;
    memcpy(first, d + 1, 8);
    return ntohs(a.sin_port);
}

/**
 * Move to another path: it is tried with an id of its own, used only once the server has answered
 * there, and the old id is given up.
 * @param n (Net*)
 * @return (void)
 */
static void test_move(Net* n) {
    int port, sink = udp_socket(&port), from, last = 0;
    Group g = {.host = S("localhost"), .port = 443, .tls = true};
    Conn* c = kit_open(n, &g, port);
    Quic* q = c->q;
    u8 id[8], frame[9] = {0x1b};
    f64 wake = INFINITY;
    kit_shake(c, &(QuicLimits){1 << 20, 1 << 18, 1 << 18, 100, 3, 0});
    int old = c->fd;
    quic_move(q);
    CHECK(q->new_fd < 0);
    on_frames(q, QS_APP, c->fd, 1, S("\x1e"));
    quic_move(q);
    CHECK(q->new_fd < 0);
    on_frames(q, QS_APP, c->fd, 2, S("\x18\1\0\x08newpath!0123456789abcdef"));
    CHECK(q->cids.n == 2);
    while ((from = source(sink, id)))
        last = from;
    quic_move(q);
    CHECK(q->new_fd >= 0 && c->fd == old);
    quic_alarm(q, now_ms(), &wake);
    from = source(sink, id);
    CHECK(from && from != last && !memcmp(id, "newpath!", 8));
    on_frames(q, QS_APP, q->new_fd, 3, str_n((char*)frame, 9));
    CHECK(c->fd == old && q->new_fd >= 0);
    int fresh = q->new_fd;
    memcpy(frame + 1, q->challenge, 8);
    on_frames(q, QS_APP, q->new_fd, 4, str_n((char*)frame, 9));
    CHECK(c->fd == fresh && q->new_fd < 0 && q->cids.n == 1 && q->cids.p[0].seq == 1);
    CHECK(q->retire.n == 1 && !q->retire.p[0]);
    quic_run(c);
    for (int next; (next = source(sink, id));)
        last = next;
    CHECK(!q->retire.n && last == from && !memcmp(id, "newpath!", 8));
    q->may_move = false;
    on_frames(q, QS_APP, c->fd, 5, S("\x18\2\0\x08thirdone0123456789abcdef"));
    quic_move(q);
    CHECK(q->new_fd < 0);
    kit_close(c);
    close(sink);
}

/**
 * Keep a packet that comes in one datagram with the end of the handshake until HTTP/3 is there: it
 * mostly has the settings of the server.
 * @param n (Net*)
 * @return (void)
 */
static void test_joined(Net* n) {
    static const char key[32];
    int port, sink = udp_socket(&port);
    Group g    = {.host = S("localhost"), .port = 443, .tls = true};
    Conn* c    = kit_open(n, &g, port);
    Quic* q    = c->q;
    QuicKeys k = {0};
    Buf p      = {0};
    u8 mask[5];
    buf_put(&p, "\x40\1\x0a\3\5\0\4\2\6\x32\0\0\0\0\0\0\0\0\0\0", 20);
    buf_reserve(&p, QUIC_TAG);
    CHECK(quic_keys_set(&k, 0x1301, str_n(key, sizeof key), true));
    CHECK(quic_seal(&k, 1, str_n(p.p, 2), (u8*)p.p + 2, p.n - 2));
    p.n += QUIC_TAG;
    CHECK(quic_mask(&k, (u8*)p.p + 5, mask));
    p.p[0] = (char)(p.p[0] ^ (mask[0] & 0x1f));
    p.p[1] = (char)(p.p[1] ^ mask[1]);
    CHECK(quic_keys_set(&q->rx[QK_APP], 0x1301, str_n(key, sizeof key), false));
    CHECK(quic_keys_set(&q->tx[QK_APP], 0x1301, str_n(key, sizeof key), true));
    q->shook = q->heard = true;
    q->peer             = (QuicLimits){1 << 20, 1 << 18, 1 << 18, 100, 3, 0};
    on_datagram(q, (u8*)p.p, p.n, c->fd);
    CHECK(q->parked.n == 1 && !q->peer_uni);
    on_shook(q);
    CHECK(!c->dead && !q->parked.n && q->peer_uni == 1 && quic_find(q, 3) && quic_find(q, 3)->ud);
    quic_keys_free(&k);
    buf_free(&p);
    kit_close(c);
    close(sink);
}

/**
 * Begin again with the token of a Retry packet, but not with one that leaves no room for a hello.
 * @param n (Net*)
 * @return (void)
 */
static void test_retry(Net* n) {
    static const u8 key[]    = {0xbe, 0x0c, 0x69, 0x0b, 0x9f, 0x66, 0x57, 0x5a,
                                0x1d, 0x76, 0x6b, 0x54, 0xe3, 0x68, 0xc8, 0x4e};
    static const u8 nonce[]  = {0x46, 0x15, 0x99, 0xd3, 0x5d, 0x63,
                                0x2b, 0xf2, 0x23, 0x98, 0x25, 0xbb};
    static const int sizes[] = {80, 512, 513, 1200, 1300};
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++) {
        int port, sink = udp_socket(&port), len;
        Group g = {.host = S("localhost"), .port = 443, .tls = true};
        Conn* c = kit_open(n, &g, port);
        u8 d[2048], id[8];
        Buf p = {0};
        while (source(sink, id)) {
        }
        buf_putc(&p, 8);
        buf_puts(&p, c->q->first_dcid);
        buf_put(&p, "\xf0\0\0\0\1\0\4over", 11);
        for (int k = 0; k < sizes[i]; k++)
            buf_putc(&p, (char)k);
        buf_reserve(&p, QUIC_TAG);
        EVP_CIPHER_CTX* e = EVP_CIPHER_CTX_new();
        CHECK(EVP_EncryptInit_ex(e, EVP_aes_128_gcm(), NULL, key, nonce) == 1 &&
              EVP_EncryptUpdate(e, NULL, &len, (u8*)p.p, (int)p.n) == 1 &&
              EVP_EncryptFinal_ex(e, d, &len) == 1 &&
              EVP_CIPHER_CTX_ctrl(e, EVP_CTRL_AEAD_GET_TAG, QUIC_TAG, p.p + p.n) == 1);
        EVP_CIPHER_CTX_free(e);
        on_datagram(c->q, (u8*)p.p + 9, p.n + QUIC_TAG - 9, c->fd);
        CHECK(c->dead == (sizes[i] > 512));
        quic_run(c);
        int packets = 0;
        for (ssize_t got; poll(&(struct pollfd){sink, POLLIN, 0}, 1, 200) > 0 &&
                          (got = recv(sink, d, sizeof d, 0)) > 0;
             packets++) {
            QuicHead h;
            CHECK(got == 1250 && quic_head(str_n((char*)d, (size_t)got), 0, &h));
            CHECK_STR(h.dcid, S("over"));
            CHECK(h.token.n == (size_t)sizes[i]);
        }
        CHECK(c->dead ? !packets : packets >= 2 && packets <= 4);
        buf_free(&p);
        kit_close(c);
        close(sink);
    }
}

typedef struct Lone {
    Group g;
    Conn* c;
    Xfer x;
    int sink, heads, ends;
    size_t longest;
} Lone;

/**
 * Note the head of an answer (XferOps).
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void lone_head(Xfer* x, int status, Str reason, Headers* h) {
    Lone* l = x->owner;
    l->heads++;
    for (size_t i = 0; i < h->n; i++)
        l->longest = MAX(l->longest, h->p[i].value.n);
}

/**
 * Take a piece of a body (XferOps).
 * @param x (Xfer*)
 * @param d (Str)
 * @return (void)
 */
static void lone_body(Xfer* x, Str d) {}

/**
 * Note the end of a request (XferOps).
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void lone_end(Xfer* x, const char* err) { ((Lone*)x->owner)->ends++; }

/**
 * Open a connection with one request on it.
 * @param n (Net*)
 * @param l (Lone*) stays where it is
 * @param uni_data (u64) how much the server takes on each of our streams beside the requests
 * @return (QuicStream*) that of the request
 */
static QuicStream* lone_open(Net* n, Lone* l, u64 uni_data) {
    static const XferOps ops = {.headers = lone_head, .data = lone_body, .done = lone_end};
    int port;
    *l      = (Lone){.g = {.host = S("localhost"), .port = 443, .tls = true}};
    l->sink = udp_socket(&port);
    l->c    = kit_open(n, &l->g, port);
    kit_shake(l->c, &(QuicLimits){1 << 20, 1 << 18, uni_data, 100, 3, 0});
    l->x = (Xfer){.net       = n,
                  .g         = &l->g,
                  .c         = l->c,
                  .active    = true,
                  .ops       = &ops,
                  .owner     = l,
                  .method    = S("GET"),
                  .scheme    = S("https"),
                  .authority = S("localhost"),
                  .target    = S("/"),
                  .no_retry  = true};
    h3_start(l->c, &l->x);
    return quic_find(l->c->q, 0);
}

/**
 * Close it.
 * @param l (Lone*)
 * @return (void)
 */
static void lone_close(Lone* l) {
    conn_fail(l->c, "end");
    xfer_free(&l->x);
    kit_close(l->c);
    close(l->sink);
}

/**
 * Take a long head of an answer that comes byte by byte, between other frames.
 * @param n (Net*)
 * @return (void)
 */
static void test_crumbs(Net* n) {
    enum { LONG = 200000 };

    Lone l;
    QuicStream* s = lone_open(n, &l, 1 << 18);
    Buf b = {0}, f = {0};
    buf_puts(&f, S("\0\0\xd9\x21x"));
    hp_put_int(&f, 0, 7, LONG);
    for (int i = 0; i < LONG; i++)
        buf_putc(&f, 'v');
    buf_puts(&b, S("\x21\3abc"));
    put_varint(&b, 1);
    put_varint(&b, f.n);
    buf_puts(&b, buf_str(&f));
    buf_puts(&b, S("\0\5hello\1\3\0\0\xd9"));
    for (size_t i = 0; i < b.n && !l.c->dead; i++) {
        h3_data(l.c, s, str_n(b.p + i, 1), i + 1 == b.n);
        CHECK(l.heads == (i + 1 >= b.n - 12));
    }
    CHECK(!l.c->dead && l.heads == 1 && l.longest == LONG && l.ends == 1 && l.x.received == 5);
    buf_free(&f);
    buf_free(&b);
    lone_close(&l);
}

/**
 * Bear with a server that takes no confirmations of its entries for a while, not for ever.
 * @param n (Net*)
 * @return (void)
 */
static void test_untold(Net* n) {
    enum { TAKEN = 1000, ROUNDS = 100000 };

    Lone l;
    lone_open(n, &l, TAKEN);
    Conn* c       = l.c;
    QuicStream* s = stream_add(c->q, 3);
    size_t most   = 0;
    int rounds    = 0;
    h3_data(c, s, S("\2\x3f\xe1\x1f\xc1\1a"), false);
    for (; rounds < ROUNDS && !c->dead; rounds++) {
        h3_data(c, s, S("\0"), false);
        quic_send(c->q);
        for (size_t i = 0; i < c->q->streams.n; i++)
            most = MAX(most, c->q->streams.p[i]->out.b.n);
    }
    CHECK(c->dead && l.ends == 1 && rounds > 60000 && most < 70000);
    lone_close(&l);
}

/**
 * Append a parameter that is a number.
 * @param b (Buf*)
 * @param id (u64)
 * @param v (u64)
 * @return (void)
 */
static void put_param(Buf* b, u64 id, u64 v) {
    put_varint(b, id);
    put_varint(b, varint_len(v));
    put_varint(b, v);
}

/**
 * Keep to the limits of a server that did not take early requests, which are lower than those that
 * it once gave, and see when it is too late for that.
 * @param n (Net*)
 * @return (void)
 */
static void test_lowered(Net* n) {
    static const struct {
        QuicLimits now;
        bool fits;
    } said[] = {
        {{5000, 3000, 2000, 1, 3, 0}, true},  {{5000, 3000, 2000, 0, 3, 0}, false},
        {{5000, 3000, 2000, 1, 2, 0}, false}, {{5000, 10, 2000, 1, 3, 0}, false},
        {{5000, 3000, 0, 1, 3, 0}, false},    {{10, 3000, 2000, 1, 3, 0}, false},
    };

    for (size_t i = 0; i < ARRAY_LEN(said); i++) {
        Lone l;
        QuicStream* s        = lone_open(n, &l, 1 << 18);
        Quic* q              = l.c->q;
        const QuicLimits now = said[i].now;
        Buf p                = {0};
        quic_send(q);
        CHECK(s->out.next > 10 && s->out.next < 3000 && s->tx_max == 1 << 18);
        put_param(&p, 4, now.data);
        put_param(&p, 6, now.bidi_data);
        put_param(&p, 7, now.uni_data);
        put_param(&p, 8, now.bidi);
        put_param(&p, 9, now.uni);
        quic_take_params(q, buf_str(&p));
        CHECK(q->peer.data == 1 << 20 && s->tx_max == 1 << 18);
        CHECK(quic_forget_early(q) == said[i].fits);
        CHECK(!memcmp(&q->peer, &now, sizeof now) && s->tx_max == now.bidi_data);
        buf_free(&p);
        lone_close(&l);
    }
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    Net* n = kit_net();
    test_keys();
    test_headers();
    test_pieces();
    test_look(n);
    test_early(n);
    test_move(n);
    test_joined(n);
    test_retry(n);
    test_crumbs(n);
    test_untold(n);
    test_lowered(n);
    kit_net_free(n);
    TEST_DONE();
}
