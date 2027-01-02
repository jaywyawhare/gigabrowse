#include "fuzz.h"
#include "../src/net/quic.h"
#include "phonelink.h"
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/socket.h>

/**
 * Read an address and everything made from it; what is written must read back as the same.
 * @param in (Str) a base address, a line end, an address, a line end, a value for its parts
 * @return (void)
 */
static void run_url(Str in) {
    Str base = fuzz_line(&in), rel = fuzz_line(&in);
    Url b, u, again;
    bool has = url_parse(base, NULL, &b);
    if (url_parse(rel, has ? &b : NULL, &u)) {
        if (!url_parse(u.href, NULL, &again))
            panic("an address does not read back");
        fuzz_same(u.href, again.href, "an address");
        url_free(&again);
        Buf o = {0}, mime = {0};
        url_origin(&u, &o);
        data_url_process(&u, &mime, &o);
        idna_to_unicode(u.host, &o);
        referrer_compute(u.href, S("strict-origin-when-cross-origin"), has ? &b : &u, &o);
        psl_registrable_domain(u.host);
        url_trustworthy(&u), port_blocked(&u);
        basic_auth(&u, &o);
        if (has)
            url_same_site(&u, &b), url_near(&u, &b);
        for (int part = URL_HREF; part <= URL_HASH; part++) {
            Url c;
            url_copy(&u, &c);
            url_set(&c, (UrlPart)part, in);
            url_free(&c);
        }
        url_strip(&u);
        url_unwrap(&u);
        url_free(&u);
        buf_free(&o);
        buf_free(&mime);
    }
    if (has)
        url_free(&b);
}

/**
 * Read a packet of a phone, as a friend or a stranger.
 * @param in (Str) a byte that says which, then the line
 * @return (void)
 */
static void run_phoneline(Str in) {
    Arena a = {0};
    PhonePacket p;
    if (in.n && phone_packet_read(&a, str_sub(in, 1, in.n), in.p[0] & 1, &p)) {
        if (p.text.n > PHONE_TEXT || p.link.n > PHONE_URL || p.code.n > PHONE_CODE)
            panic("more of a packet than there may be");
        if (!(in.p[0] & 1) && p.kind == PACKET_GIFT)
            panic("a stranger gave something");
        Buf b = {0};
        phone_put_page(&b, p.text);
        if (p.kind == PACKET_STEP && (p.step <= STEP_NONE || p.step >= STEP__N))
            panic("a step that does not exist");
        buf_free(&b);
    }
    arena_free(&a);
}

static bool fuzz_hello;

/**
 * Take the news of a talker.
 * @param ud (void*)
 * @param m (const PhoneMsg*)
 * @return (void)
 */
static void phone_news(void* ud, const PhoneMsg* m) {
    fuzz_hello |= m->what == PHONE_HELLO;
    if (m->what == PHONE_UP || m->what == PHONE_GOT || m->what == PHONE_ASKED ||
        m->what == PHONE_PROOF)
        panic("somebody without a key got through");
}

/**
 * Speak with a talker without having a key.
 * @param in (Str) whether we were dialled, the size of the pieces, the bytes
 * @return (void)
 */
static void run_phone(Str in) {
    static Buf id, key, cert;
    if (!id.n && !phone_own_new(&id, &key, &cert))
        panic("no key");
    if (in.n < 2)
        return;
    PhoneTalk* t      = phone_talk_new(phone_news, NULL);
    const size_t step = (u8)in.p[1] + 1u;
    phone_talk_do(t, &(PhoneMsg){.what = PHONE_BEGIN,
                                 .id   = buf_str(&id),
                                 .name = S("x"),
                                 .key  = buf_str(&key),
                                 .cert = buf_str(&cert)});
    phone_talk_do(t, &(PhoneMsg){.what = PHONE_HEAR, .data = in});
    phone_talk_do(t, &(PhoneMsg){.what = PHONE_OPEN,
                                 .conn = 1,
                                 .on   = in.p[0] & 1,
                                 .id   = S("aaaaaaaabbbbccccddddeeeeeeeeeeee")});
    for (size_t at = 2; at < in.n; at += step) {
        fuzz_hello = false;
        phone_talk_do(t,
                      &(PhoneMsg){.what = PHONE_IN, .conn = 1, .data = str_sub(in, at, at + step)});
        if (fuzz_hello)
            phone_talk_do(t, &(PhoneMsg){.what = PHONE_GO, .conn = 1});
    }
    phone_talk_free(t);
}

/**
 * Take one value of a header, as headers_split gives it.
 * @param ud (void*)
 * @param v (Str)
 * @return (void)
 */
static void count_value(void* ud, Str v) { *(size_t*)ud += v.n; }

/**
 * Ask everything of a set of response headers that a fetch asks.
 * @param h (const Headers*)
 * @param u (const Url*)
 * @return (void)
 */
static void ask_headers(const Headers* h, const Url* u) {
    static const char* const lists[] = {"Cache-Control", "Vary", "Content-Type",
                                        "Access-Control-Allow-Headers"};
    size_t sum                       = 0;
    MimeType m;
    Preflight p;
    Origin o;
    const char* why;
    for (size_t i = 0; i < ARRAY_LEN(lists); i++)
        headers_split(h, str_c(lists[i]), count_value, &sum);
    if (headers_extract_mime(h, &m)) {
        Buf b = {0};
        mime_serialize(&m, &b);
        buf_free(&b);
        mime_free(&m);
    }
    h1_content_length(h);
    headers_nosniff(h), referrer_policy_parse(h), nosniff_blocked(h, S("script"));
    origin_parse(S("https://a.test"), &o);
    corp_blocked(h, &o, u, false), corp_blocked(h, &o, u, true);
    cors_check(h, S("https://a.test"), true, &why);
    if (preflight_parse(h, S("PUT"), true, &p)) {
        preflight_allows(&p, S("PUT"), h, true, true, &why);
        preflight_free(&p);
    }
    header_exposed(h, S("x-a"), true);
    orb_headers(h, 206);
    cache_storable(200, h, h);
    CacheEnt e = {.status = 200, .h = *h, .t_req = 1e12, .t_resp = 1e12};
    cache_freshness(&e, h, 1.1e12);
    size_t from, to;
    range_parse(headers_get(h, S("Range")), 1000, &from, &to);
    http_date(headers_get(h, S("Date")));
    sri_check(headers_get(h, S("Integrity")), S("body"));
    origin_free(&o);
}

/**
 * Read a whole HTTP/1 answer without a connection: its head, cookies, policies and body.
 * @param in (Str)
 * @return (void)
 */
static void run_head(Str in) {
    static CookieJar* jar;
    if (!jar)
        jar = cookie_jar_new(NULL);
    size_t scan = 0;
    H1Head h;
    ptrdiff_t n = h1_parse_head(in, &scan, &h);
    if (n <= 0)
        return;
    Url u;
    url_parse(S("https://www.a.test/dir/page"), NULL, &u);
    CookieCtx cx = {.url = &u, .http_api = true, .safe_method = true};
    Buf out      = {0};
    Hsts* hsts   = hsts_new(NULL);
    for (size_t i = 0; i < h.h.n; i++) {
        if (str_ieq(h.h.p[i].name, S("Set-Cookie")))
            cookie_jar_set(jar, &cx, h.h.p[i].value);
        else if (str_ieq(h.h.p[i].name, S("Strict-Transport-Security")))
            hsts_note(hsts, u.host, h.h.p[i].value);
    }
    cookie_jar_get(jar, &cx, &out);
    cookie_jar_clear(jar);
    ask_headers(&h.h, &u);
    Str body = str_sub(in, (size_t)n, in.n), slice;
    bool decoded;
    buf_free(&out);
    body_decode(&h.h, body, &out, &decoded);
    net_mime_sniff(headers_get(&h.h, S("Content-Type")), body, false, NULL);
    orb_sniff_blocks(body);
    Chunked ch = {0};
    size_t off = 0;
    while (chunked_next(&ch, body, &off, &slice) == 1) {
    }
    hsts_free(hsts);
    buf_free(&out);
    url_free(&u);
    h1_head_free(&h);
}

/**
 * Decode header blocks one after another with the same table, and encode what came out.
 * @param in (Str) blocks, each behind its length in one byte
 * @return (void)
 */
static void run_hpack(Str in) {
    HpDecoder d;
    HpEncoder e;
    hpack_decoder_init(&d, 4096);
    hpack_encoder_init(&e);
    Buf out = {0};
    while (in.n) {
        size_t n  = MIN((size_t)fuzz_byte(&in), in.n);
        Headers h = {0};
        bool big;
        bool ok = hpack_decode(&d, str_sub(in, 0, n), &h, &big);
        for (size_t i = 0; ok && i < h.n; i++)
            hpack_encode(&e, h.p[i].name, h.p[i].value, i % 5 == 4, &out);
        if (n > 4)
            hpack_encoder_limit(&e, (u8)in.p[0] * 40u);
        headers_free(&h);
        in = str_sub(in, n, in.n);
        if (!ok)
            break;
    }
    hp_table_free(&d.t);
    hp_table_free(&e.t);
    buf_free(&out);
}

typedef struct Exchange {
    Xfer x;
    bool over, cancel, dither;
    size_t got;
} Exchange;

static int far_end = -1;

/**
 * Return a network without threads: only what connections need.
 * @return (Net*)
 */
static Net* wire_net(void) {
    static Net n;
    if (n.loop)
        return &n;
    pthread_mutex_init(&n.mu, NULL);
    n.loop = os_loop_new();
    if (!os_bell_new(&n.bell))
        panic("no bell");
    n.hsts       = hsts_new(NULL);
    n.jar        = cookie_jar_new(NULL);
    n.exceptions = exceptions_new(NULL);
    n.rbuf       = xmalloc(RBUF);
    n.user_agent = str_dupz(S("fuzz"));
    return &n;
}

/**
 * Take the head of an answer.
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void on_head(Xfer* x, int status, Str reason, Headers* h) {
    Exchange* e = x->owner;
    if (e->over)
        panic("a head after the end");
    e->got += (size_t)status + reason.n + h->n;
}

/**
 * Take a piece of the body; some exchanges are given up then, others paused.
 * @param x (Xfer*)
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(Xfer* x, Str chunk) {
    Exchange* e = x->owner;
    if (e->over)
        panic("data after the end");
    for (size_t i = 0; i < chunk.n; i++)
        e->got += (u8)chunk.p[i];
    if (e->cancel) {
        e->over = true;
        xfer_cancel(x);
    } else if (e->dither)
        xfer_pause(x, true);
}

/**
 * Note the end of an exchange, which comes once.
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(Xfer* x, const char* err) {
    Exchange* e = x->owner;
    UNUSED(err);
    if (e->over)
        panic("two ends");
    e->over = true;
}

/**
 * Open a connection whose other end is ours, for the group of a queued exchange.
 * @param n (Net*)
 * @param g (Group*)
 * @param proto (Proto)
 * @return (Conn*)
 */
static Conn* wire_conn(Net* n, Group* g, Proto proto) {
    int s[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, s))
        panic("no sockets");
    fcntl(s[0], F_SETFL, O_NONBLOCK);
    fcntl(s[1], F_SETFL, O_NONBLOCK);
    Conn* c  = xcalloc(1, sizeof *c);
    *c       = (Conn){.net      = n,
                      .g        = g,
                      .st       = CS_OPEN,
                      .proto    = proto,
                      .fd       = s[0],
                      .rd_ready = true,
                      .wr_ready = true};
    n->conns = c;
    n->nconns++;
    g->nconns++;
    far_end = s[1];
    return c;
}

/**
 * Read away what the client sent.
 * @return (void)
 */
static void wire_drain(void) {
    char junk[4096];
    while (read(far_end, junk, sizeof junk) > 0) {
    }
}

/**
 * Send the client a server's bytes in pieces, running the connection after each, then hang up.
 * @param n (Net*)
 * @param in (Str)
 * @param step (size_t)
 * @param e (Exchange*) exchanges to wake when they are paused
 * @param ne (int)
 * @return (void)
 */
static void wire_feed(Net* n, Str in, size_t step, Exchange* e, int ne) {
    for (size_t off = 0; off < in.n && n->conns && !n->conns->dead;) {
        ptrdiff_t r = write(far_end, in.p + off, MIN(step, in.n - off));
        off += r > 0 ? (size_t)r : 0;
        n->conns->rd_ready = n->conns->wr_ready = true;
        conn_run(n->conns);
        wire_drain();
        for (int i = 0; i < ne; i++)
            if (!e[i].over)
                xfer_pause(&e[i].x, false);
        if (r <= 0 && !n->conns->rd_ready)
            break;
    }
    close(far_end);
    if (!n->conns || n->conns->dead)
        return;
    n->conns->rd_ready = true;
    conn_run(n->conns);
    for (int i = 0; i < ne; i++)
        if (!e[i].over)
            xfer_pause(&e[i].x, false);
}

/**
 * Let a server's bytes answer up to three requests of one connection.
 * @param in (Str) a byte of what to do, then the bytes
 * @param proto (Proto)
 * @return (void)
 */
static void answer(Str in, Proto proto) {
    static const XferOps ops = {.headers = on_head, .data = on_data, .done = on_done};
    Net* n                   = wire_net();
    u8 how                   = fuzz_byte(&in);
    int ne                   = proto == P_H2 ? 1 + how % 3 : 1;
    Exchange e[3]            = {0};
    for (int i = 0; i < ne; i++) {
        e[i].cancel = how & 4 && i == 1;
        e[i].dither = how & 8 && i != 1;
        e[i].x      = (Xfer){.ops       = &ops,
                             .owner     = &e[i],
                             .method    = how & 16 && !i ? S("HEAD") : S("POST"),
                             .scheme    = S("http"),
                             .host      = S("a.test"),
                             .target    = S("/x"),
                             .authority = S("a.test"),
                             .partition = S("https://a.test"),
                             .port      = 80,
                             .body      = i ? S("a=1&b=2") : S("")};
        headers_add(&e[i].x.h, S("Cookie"), S("a=1; b=2"));
        xfer_start(n, &e[i].x);
    }
    Group* g = e[0].x.g;
    Conn* c  = wire_conn(n, g, proto);
    if (proto == P_H2)
        h2_open(c);
    for (Xfer* x; (x = g->q);) {
        g->q    = x->next;
        x->next = NULL;
        x->c    = c;
        if (proto == P_H2)
            h2_start(c, x);
        else {
            c->x = x;
            h1_send(c, x);
        }
    }
    wire_feed(n, in, how & 32 ? 1 + how / 64 * 7u : MAX(in.n, 1), e, ne);
    for (int i = 0; i < ne; i++) {
        e[i].over = true;
        xfer_free(&e[i].x);
    }
    conns_free_all(n);
}

/**
 * HTTP/1.
 * @param in (Str)
 * @return (void)
 */
static void run_h1(Str in) { answer(in, P_H1); }

/**
 * HTTP/2.
 * @param in (Str)
 * @return (void)
 */
static void run_h2(Str in) { answer(in, P_H2); }

typedef struct Sock {
    WsConn* w;
    bool leave, closed;
    size_t got;
} Sock;

/**
 * Take a message of a WebSocket; some answer by closing or by going away.
 * @param ud (void*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
static void on_message(void* ud, Str data, bool binary) {
    Sock* s = ud;
    if (s->closed)
        panic("a message after the end");
    s->got += data.n + binary;
    if (!s->leave)
        ws_send(s->w, data, binary);
    else if (s->got & 1)
        ws_close(s->w, 1000, S("bye"));
    else {
        ws_free(s->w);
        s->w = NULL;
    }
}

/**
 * Note that a WebSocket is closed.
 * @param ud (void*)
 * @param code (int)
 * @param reason (Str)
 * @param clean (bool)
 * @return (void)
 */
static void on_closed(void* ud, int code, Str reason, bool clean) {
    Sock* s = ud;
    if (s->closed)
        panic("closed twice");
    s->closed = true;
    s->got += (size_t)code + reason.n + clean;
}

/**
 * Do what the page's side of WebSockets has asked the network's side for.
 * @param n (Net*)
 * @return (void)
 */
static void wire_cmds(Net* n) {
    Cmd* c      = n->cmd_head;
    n->cmd_head = n->cmd_tail = NULL;
    for (Cmd* next; c; c = next) {
        next = c->next;
        ws_cmd(n, c);
        buf_free(&c->data);
        free(c);
    }
}

/**
 * Write the good answer to a WebSocket's request.
 * @param x (const Xfer*)
 * @param deflate (bool)
 * @param out (Buf*)
 * @return (void)
 */
static void shake_hands(const Xfer* x, bool deflate, Buf* out) {
    u8 md[EVP_MAX_MD_SIZE];
    char accept[64];
    unsigned n = 0;
    Buf b      = {0};
    buf_puts(&b, headers_get(&x->h, S("Sec-WebSocket-Key")));
    buf_puts(&b, S("258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    EVP_Digest(b.p, b.n, md, &n, EVP_sha1(), NULL);
    EVP_EncodeBlock((u8*)accept, md, (int)n);
    buf_printf(out,
               "HTTP/1.1 101 S\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Accept: %s\r\n%s\r\n",
               accept, deflate ? "Sec-WebSocket-Extensions: permessage-deflate\r\n" : "");
    buf_free(&b);
}

/**
 * Let a server's frames arrive at an open WebSocket.
 * @param in (Str) a byte of what to do, then the bytes
 * @return (void)
 */
static void run_ws(Str in) {
    Net* n         = wire_net();
    u8 how         = fuzz_byte(&in);
    Sock s         = {.leave = how & 2};
    WsCallbacks cb = {.ud = &s, .message = on_message, .closed = on_closed};
    s.w            = ws_connect(n, S("ws://a.test/"), NULL, 0, S("http://a.test"), &cb);
    wire_cmds(n);
    Group* g = NULL;
    for (size_t i = 0; i < n->groups.cap; i++)
        if (n->groups.ents[i].used)
            g = n->groups.ents[i].val;
    if (!g || !g->q)
        panic("no request");
    Xfer* x = g->q;
    g->q    = NULL;
    Conn* c = wire_conn(n, g, P_H1);
    x->c    = c;
    c->x    = x;
    h1_send(c, x);
    Buf b = {0};
    if (!(how & 128))
        shake_hands(x, how & 1, &b);
    buf_puts(&b, in);
    size_t step = how & 32 ? 1 + how / 64 * 7u : MAX(b.n, 1);
    int far     = far_end;
    for (size_t off = 0; off < b.n && n->conns && !n->conns->dead; off += step) {
        if (write(far, b.p + off, MIN(step, b.n - off)) <= 0)
            break;
        n->conns->rd_ready = n->conns->wr_ready = true;
        conn_run(n->conns);
        wire_drain();
        net_poll(n);
        wire_cmds(n);
    }
    wire_feed(n, S(""), 1, NULL, 0);
    net_poll(n);
    if (s.w)
        ws_free(s.w);
    wire_cmds(n);
    ws_net_free(n);
    net_poll(n);
    conns_free_all(n);
    buf_free(&b);
}

#define FRAME(len, type, flags, id) "\0\0" len type flags "\0\0\0" id
#define SETTINGS "\0\0\0\4\0\0\0\0\0"

/**
 * Look for keys in one HTTPS record; they have to lie inside of it.
 * @param ud (void*)
 * @param rr (Str)
 * @return (void)
 */
static void look_at_record(void* ud, Str rr) {
    HttpsRecord r;
    ++*(int*)ud;
    if (https_rr_read(rr, 443, &r) && r.ech.n &&
        (r.ech.p < rr.p || r.ech.p + r.ech.n > rr.p + rr.n))
        panic("keys that are not in the record");
}

/**
 * Read the answer of a name server about HTTPS records.
 * @param in (Str)
 * @return (void)
 */
static void run_dns(Str in) {
    int n = 0;
    https_rr_message(in, look_at_record, &n);
    look_at_record(&n, in);
}

/**
 * Fill the table of a decoder and read headers with it, in both orders, as streams may arrive.
 * @param in (Str) how long the instructions are, those, a block of headers
 * @return (void)
 */
static void run_qpack(Str in) {
    QpDecoder d = {.limit = 4096};
    QpEncoder e = {0};
    Headers h   = {0};
    bool big;
    if (!in.n)
        return;
    size_t n  = MIN((size_t)(u8)in.p[0], in.n - 1);
    Str table = str_sub(in, 1, 1 + n), block = str_sub(in, 1 + n, in.n);
    qpack_decode(&d, 0, block, &h, &big);
    if (qpack_instructions(&d, table))
        qpack_decode(&d, 4, block, &h, &big);
    if (d.t.size > d.limit)
        panic("a table that is larger than we allow");
    headers_free(&h);
    qpack_limit(&e, 4096);
    qpack_told(&e, block);
    qpack_decoder_free(&d);
    qpack_encoder_free(&e);
}

static const Str qpack_seeds[] = {
    S("\x22\x3f\xbd\x01\xc0\x0fwww.example.com\xc1\x0c/sample/path\x03\x81\x10\x11"),
    S("\0\0\0\x51\x0b/index.html\xd9\x5f\x1d\x83"
      "abc")};
static const Str dns_seeds[] = {
    S("\x12\x34\x81\x80\0\1\0\2\0\0\0\0\1a\4test\0\0\x41\0\1\xC0\x0C\0\x41\0\1\0\0\1\x2C\0\x1B"
      "\0\1\0\0\1\0\6\2h2\2h3\0\3\0\2\1\xBB\0\5\0\4\xFE\x0D\0\0"
      "\xC0\x0C\0\x41\0\1\0\0\1\x2C\0\x0B\0\2\1a\4test\0\0\2\0\0"),
    S("\0\1\1a\4test\0\0\0\0\4\0\1\0\5\0\1\0\x09\x08http/1.1\0\5\0\3abc")};
static const Str url_seeds[] = {
    S("https://user:pw@www.a.test:8080/a/b/../c?q=1#f\n../x/./y?utm_source=1&b=%zz#g\nvalue"),
    S("http://[::ffff:1.2.3.4]/\nhttp://0x7f.1/%2e%2e/\n[::1]:99"),
    S("file:///C|/a\n\\\\host\\x\nC:\\"),
    S("https://xn--bcher-kva.example/\nhttps://b\xC3\xBC"
      "cher.example/\xE2\x98\x83\n\xF0\x9F\x98\x80"),
    S("\ndata:text/plain;charset=utf-8;base64,SGVsbG8=\nx"),
    S("https://a.test/\nhttps://www.google.com/url?q=https%3A%2F%2Fb.test%2F&sa=D\njavascript:"),
    S("https://a.test/\nblob:https://a.test/1-2-3\nmailto:x"),
};
static const Str head_seeds[] = {
    S("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=\"a\\\"b\"\r\nSet-Cookie: a=b; "
      "Domain=.a.test; Path=/dir; Expires=Wed, 09 Jun 2027 10:18:14 GMT; Max-Age=99; Secure; "
      "SameSite=None; Partitioned; HttpOnly\r\nSet-Cookie: __Host-x=1; Secure; Path=/\r\nVary: "
      "Accept, X-A\r\nCache-Control: max-age=10, stale-while-revalidate=5, private=\"x\"\r\nAge: "
      "3\r\nDate: Sun, 06 Nov 1994 08:49:37 GMT\r\nStrict-Transport-Security: max-age=100; "
      "includeSubDomains\r\n\r\n5\r\nhello\r\n0\r\n\r\n"),
    S("HTTP/1.0 206 x\r\nContent-Encoding: gzip, br\r\nRange: bytes=5-9\r\nIntegrity: "
      "sha256-AAAA sha512-x?y\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: "
      "PUT, *\r\nAccess-Control-Allow-Headers: x-a, *\r\nAccess-Control-Max-Age: "
      "5\r\nCross-Origin-Resource-Policy: same-site\r\nReferrer-Policy: bad, "
      "origin\r\nX-Content-Type-Options: nosniff\r\nExpires: Sunday, 06-Nov-94 08:49:37 "
      "GMT\r\nLast-Modified: Sun Nov  6 08:49:37 1994\r\n\r\n\x1f\x8b\x08\0\0\0\0\0\0\3"),
};
static const Str phoneline_seeds[] = {
    S("\1{\"id\":1,\"type\":\"kdeconnect.notification\",\"body\":{\"title\":\"Bank\",\"appName\":"
      "\"SMS\",\"text\":\"Your code is 482 913\\n\\n@a.test #482913\",\"actions\":[\"x\"]}}"),
    S("\1{\"id\":\"1\",\"type\":\"kdeconnect.share.request\",\"body\":{\"text\":\"see "
      "https://a.test/?q=1 \\ud83d\\ude00\"},\"payloadTransferInfo\":{}}"),
    S("\1{\"type\":\"kdeconnect.share.request\",\"body\":{\"url\":\"https://b\\u00fc.test/\"}}"),
    S("\1{\"type\":\"kdeconnect.clipboard\",\"body\":{\"content\":\"G-482913\"}}"),
    S("\0{\"type\":\"kdeconnect.pair\",\"body\":{\"pair\":true,\"timestamp\":\"1766800000\"}}"),
    S("\0{\"type\":\"gigabrowse.pair\",\"body\":{\"step\":1,\"proof\":"
      "\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}}"),
    S("\0{\"type\":\"gigabrowse.pair\",\"body\":{\"step\":4,\"proof\":\"\"}}"),
    S("\0{\"type\":\"kdeconnect.identity\",\"body\":{\"deviceId\":\"x\",\"gigabrowsePairing\":1}}"),
};
static const Str phone_seeds[] = {
    S("\0\x20{\"type\":\"kdeconnect.identity\",\"body\":{\"deviceId\":"
      "\"aaaaaaaabbbbccccddddeeeeeeeeeeee\",\"deviceName\":\"x\",\"protocolVersion\":8,"
      "\"targetProtocolVersion\":\"8\",\"tcpPort\":1716}}\n\x16\3\3\0\x31\2\0\0\x2d\3\3"
      "01234567890123456789012345678901\0\xC0\x2B\0\0\5\xFF\1\0\1\0"),
    S("\1\x40\x16\3\1\0\x2f\1\0\0\x2b\3\3"
      "01234567890123456789012345678901\0\0\2\xC0\x2B\1\0\0\0"),
};
static const Str h1_seeds[] = {
    S("\0HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: "
      "chunked\r\n\r\n5;x=1\r\nhello\r\n0\r\nT: 1\r\n\r\n"),
    S("\x2CHTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: keep-alive\r\n\r\nhelloHTTP/1.1"),
    S("\x08HTTP/1.0 200\r\n\r\nto the end"),
    S("\x10HTTP/1.1 304 x\nETag: \"a\"\n b\n\n"),
};
static const Str hpack_seeds[] = {
    S("\3\x82\x86\x84\x0D\x40\x0A"
      "custom-key\x0D"
      "custom-header"),
    S("\x10\x88\x61\x96\xdf\x69\x7e\x94\x10\x05\x4c\x44\x4a\x82\x00\x10\x01\x3f\xe1\x1f\x20"),
};
static const Str h2_seeds[] = {
    S("\2" SETTINGS "\0\0\1\1\4\0\0\0\1\x88\0\0\5\0\1\0\0\0\1hello"),
    S("\6\0\0\6\4\0\0\0\0\0\0\4\0\0\0\1\0\0\0\4\1\0\0\0\0\0\0\1\1\0\0\0\0\3\x88"
      "\0\0\0\x09\4\0\0\0\3\0\0\4\0\0\0\0\0\3body\0\0\4\3\0\0\0\0\5\0\0\0\7"),
    S("\x0A" SETTINGS "\0\0\4\x08\0\0\0\0\0\0\0\0\7\0\0\x08\6\0\0\0\0\0"
      "12345678"
      "\0\0\x09\1\x2D\0\0\0\1\2\0\0\0\0\5\x88\x5C\1\x35"
      "\0\0\x0A\7\0\0\0\0\0\0\0\0\1\0\0\0\0no"),
};
static const Str ws_seeds[] = {
    S("\0\x81\5hello\x02\2ab\x80\1c\x89\1p\x88\2\3\xE8"),
    S("\1\xC1\7\xF2\x48\xCD\xC9\xC9\x07\0\x41\3\xF2\x48\xCD\x80\4\xC9\xC9\x07\0\xC1\5\xF2\0\x11\0"
      "\0"),
    S("\x22\x82\x7E\0\5abcde\x81\1x"),
    S("\x80HTTP/1.1 101 x\r\nUpgrade: websocket\r\nConnection: upgrade\r\nSec-WebSocket-Accept: "
      "x\r\nSec-WebSocket-Extensions: permessage-deflate; server_max_window_bits=9\r\n\r\n"),
};

#define TARGET(name) {#name, run_##name, name##_seeds, ARRAY_LEN(name##_seeds), NULL}

const FuzzTarget fuzz_targets[] = {TARGET(url),   TARGET(head),      TARGET(h1),  TARGET(hpack),
                                   TARGET(h2),    TARGET(ws),        TARGET(dns), TARGET(qpack),
                                   TARGET(phone), TARGET(phoneline), {0}};
