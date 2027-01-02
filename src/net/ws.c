#include "ws.h"
#include <openssl/crypto.h>
#include "image.h"
#include <openssl/evp.h>
#include <openssl/rand.h>

enum { OP_CONT, OP_TEXT, OP_BIN, OP_CLOSE = 8, OP_PING, OP_PONG };

#define MAX_MESSAGE ((size_t)128 << 20)
#define HANDSHAKE_MS 60000.0
#define CLOSE_REPLY_MS 10000.0
#define CLOSE_TCP_MS 2000.0

/**
 * Drop one reference to a WebSocket; the last one frees it.
 * @param w (WsConn*)
 * @return (void)
 */
void ws_unref(WsConn* w) {
    if (atomic_fetch_sub(&w->refs, 1) != 1)
        return;
    if (w->url_ok)
        url_free(&w->url);
    origin_free(&w->origin);
    origin_free(&w->top);
    buf_free(&w->origin_s);
    buf_free(&w->top_s);
    headers_free(&w->protocols);
    headers_free(&w->x.h);
    buf_free(&w->reason);
    buf_free(&w->msg);
    buf_free(&w->window);
    vec_free(&w->marks);
    free(w);
}

/**
 * Queue an event for the caller, unless that has freed the handle; takes data and text.
 * @param w (WsConn*)
 * @param t (EvType)
 * @param data (Buf)
 * @param text (char*)
 * @param code (int)
 * @param flag (bool)
 * @return (void)
 */
static void post(WsConn* w, EvType t, Buf data, char* text, int code, bool flag) {
    if (w->orphan) {
        buf_free(&data);
        free(text);
        return;
    }
    if (w->served) {
        serve_socket(w->served, t, data, code, flag);
        return;
    }
    Event* e = xcalloc(1, sizeof *e);
    *e       = (Event){.type = t, .w = w, .data = data, .text = text, .code = code, .flag = flag};
    atomic_fetch_add(&w->refs, 1);
    post_event(w->net, e);
}

/**
 * Tell whether s is strict UTF-8: no surrogates, no overlong forms, nothing above U+10FFFF.
 * @param s (Str)
 * @return (bool)
 */
bool utf8_valid(Str s) {
    const u8 *p = (const u8*)s.p, *e = p + s.n;
    while (p < e) {
        u8 b = *p++;
        if (b < 0x80)
            continue;
        int more = b >= 0xC2 && b <= 0xDF   ? 1
                   : b >= 0xE0 && b <= 0xEF ? 2
                   : b >= 0xF0 && b <= 0xF4 ? 3
                                            : 0;
        if (!more || e - p < more)
            return false;
        u8 lo = b == 0xE0   ? 0xA0
                : b == 0xF0 ? 0x90
                            : 0x80,
           hi = b == 0xED   ? 0x9F
                : b == 0xF4 ? 0x8F
                            : 0xBF;
        if (*p < lo || *p > hi)
            return false;
        for (p++; --more; p++)
            if ((*p & 0xC0) != 0x80)
                return false;
    }
    return true;
}

/**
 * Post a message, and pause reading when too much is unread.
 * @param w (WsConn*)
 * @param m (Buf) taken over
 * @param binary (bool)
 * @return (void)
 */
static void message_give(WsConn* w, Buf m, bool binary) {
    size_t n = m.n + sizeof(Event);
    if (!w->served && atomic_fetch_add(&w->inbound, n) + n > PAUSE_HIGH) {
        atomic_store(&w->paused, true);
        if (atomic_load(&w->inbound) <= PAUSE_LOW)
            atomic_exchange(&w->paused, false);
        else if (w->x.wire)
            xfer_pause(&w->x, true);
    }
    post(w, EV_WS_MSG, m, NULL, 0, binary);
}

/**
 * Post a message of a session, unless it may be lost and too much is unread already.
 * @param w (WsConn*)
 * @param m (Buf) taken over
 * @param may_drop (bool)
 * @return (void)
 */
void ws_give(WsConn* w, Buf m, bool may_drop) {
    if (may_drop && atomic_load(&w->paused))
        buf_free(&m);
    else
        message_give(w, m, true);
}

/**
 * End the connection on the network side: post error and close, drop the thread's reference.
 * @param w (WsConn*)
 * @param code (int)
 * @param clean (bool)
 * @param error (bool)
 * @return (void)
 */
void ws_end(WsConn* w, int code, bool clean, bool error) {
    if (w->st == W_CLOSED)
        return;
    w->st = W_CLOSED;
    if (w->wt && w->c)
        wt_leave(w);
    xfer_cancel(w->held);
    if (w->c) {
        w->c->ws     = NULL;
        w->c->dead   = true;
        w->net->pump = true;
        w->c         = NULL;
    }
    if (error)
        post(w, EV_WS_ERROR, (Buf){0}, NULL, 0, false);
    Buf r     = w->reason;
    w->reason = (Buf){0};
    if (!clean)
        r.n = 0;
    post(w, EV_WS_CLOSED, r, NULL, code, clean);
    if (w->nprev)
        w->nprev->nnext = w->nnext;
    else
        w->net->ws_net = w->nnext;
    if (w->nnext)
        w->nnext->nprev = w->nprev;
    ws_unref(w);
}

/**
 * Do a command where the connection is elsewhere.
 * @param n (Net*)
 * @param c (const Cmd*)
 * @return (void)
 */
void ws_away(Net* n, const Cmd* c) {
    static const NetSocketDo all[] = {[CMD_WS_OPEN]  = NET_SOCKET_OPEN,
                                      [CMD_WS_SEND]  = NET_SOCKET_SEND,
                                      [CMD_WS_CLOSE] = NET_SOCKET_CLOSE,
                                      [CMD_WS_FREE]  = NET_SOCKET_FREE};
    WsConn* w                      = c->w;
    Buf protocols                  = {0};
    if (c->type == CMD_WS_OPEN)
        w->id = ++n->away_ids;
    for (size_t i = 0; c->type == CMD_WS_OPEN && i < w->protocols.n; i++)
        buf_printf(&protocols, "%s" STR_FMT, i ? "\n" : "", STR_ARG(w->protocols.p[i].name));
    if (c->type != CMD_WS_RESUME)
        n->away->socket(n->away->ud, &(NetSocket){.id        = w->id,
                                                  .transport = w->wt,
                                                  .barred    = w->reach.barred,
                                                  .what      = all[c->type],
                                                  .url       = w->url.href,
                                                  .origin    = buf_str(&w->origin_s),
                                                  .top       = buf_str(&w->top_s),
                                                  .protocols = buf_str(&protocols),
                                                  .data      = buf_str(&c->data),
                                                  .code      = c->code,
                                                  .binary    = c->flag});
    buf_free(&protocols);
}

/**
 * Take in what has happened to a WebSocket whose connection is elsewhere.
 * @param n (Net*)
 * @param e (const NetSocketNews*)
 * @return (void)
 */
void net_feed_socket(Net* n, const NetSocketNews* e) {
    static const EvType all[] = {[NET_SOCKET_OPENED]  = EV_WS_OPEN,
                                 [NET_SOCKET_MESSAGE] = EV_WS_MSG,
                                 [NET_SOCKET_ERROR]   = EV_WS_ERROR,
                                 [NET_SOCKET_CLOSED]  = EV_WS_CLOSED};
    WsConn* w                 = n->ws_live;
    while (w && w->id != e->id)
        w = w->next;
    if (!w)
        return;
    if (e->what == NET_SOCKET_SENT) {
        atomic_fetch_sub(&w->buffered, MIN(atomic_load(&w->buffered), (size_t)e->n));
        return;
    }
    if (e->what == NET_SOCKET_MESSAGE)
        atomic_fetch_add(&w->inbound, e->data.n + sizeof(Event));
    Buf data = {0};
    buf_puts(&data, e->data);
    post(w, all[e->what], data, e->extensions.n ? str_dupz(e->extensions) : NULL, e->code, e->flag);
}

/**
 * Append one final, masked frame to the output of the connection.
 * @param w (WsConn*)
 * @param op (int)
 * @param d (Str)
 * @return (void)
 */
static void send_frame(WsConn* w, int op, Str d) {
    Buf* o        = &w->c->out;
    size_t before = o->n;
    u8 h[14];
    size_t k = 2;
    h[0]     = (u8)(0x80 | op);
    if (d.n < 126)
        h[1] = (u8)(0x80 | d.n);
    else if (d.n < 65536) {
        h[1] = 0x80 | 126;
        h[2] = (u8)(d.n >> 8);
        h[3] = (u8)d.n;
        k    = 4;
    } else {
        h[1] = 0x80 | 127;
        for (int i = 0; i < 8; i++)
            h[2 + i] = (u8)((u64)d.n >> (56 - 8 * i));
        k = 10;
    }
    u8* mask = h + k;
    RAND_bytes(mask, 4);
    buf_put(o, h, k + 4);
    size_t at = o->n;
    buf_put(o, d.p, d.n);
    u32 m;
    u8* p    = (u8*)o->p + at;
    size_t i = 0;
    memcpy(&m, mask, 4);
    for (; i + 4 <= d.n; i += 4) {
        u32 v;
        memcpy(&v, p + i, 4);
        v ^= m;
        memcpy(p + i, &v, 4);
    }
    for (; i < d.n; i++)
        p[i] ^= mask[i & 3];
    w->queued += o->n - before;
}

/**
 * Send a Close frame once, code 0 for an empty one, and start waiting for the answer.
 * @param w (WsConn*)
 * @param code (int)
 * @param reason (Str)
 * @return (void)
 */
static void send_close(WsConn* w, int code, Str reason) {
    if (w->sent_close)
        return;
    Buf b = {0};
    if (code > 0) {
        buf_putc(&b, (char)(code >> 8));
        buf_putc(&b, (char)code);
        buf_puts(&b, str_sub(reason, 0, 123));
    }
    send_frame(w, OP_CLOSE, buf_str(&b));
    buf_free(&b);
    w->sent_close = true;
    w->st         = W_CLOSING;
    w->deadline   = now_ms() + (w->got_close ? CLOSE_TCP_MS : CLOSE_REPLY_MS);
}

/**
 * Run "fail the WebSocket connection": script learns only 1006.
 * @param w (WsConn*)
 * @param code (int)
 * @param why (const char*)
 * @return (void)
 */
static void fail(WsConn* w, int code, const char* why) {
    LOGI("net", "websocket: %s", why);
    if (w->c && !w->c->dead) {
        send_close(w, code, (Str){0});
        conn_flush(w->c);
    }
    ws_end(w, 1006, false, true);
}

typedef struct ExtScan {
    int n;
    bool ok, pmd, no_context;
} ExtScan;

/**
 * Check one accepted extension: only permessage-deflate, once, with known parameters.
 * @param ud (void*)
 * @param v (Str)
 * @return (void)
 */
static void ext_cb(void* ud, Str v) {
    ExtScan* s = ud;
    for (int i = 0; v.n || !i; i++) {
        ptrdiff_t semi = str_find_ch(v, ';');
        Str p          = http_trim(semi < 0 ? v : str_sub(v, 0, (size_t)semi));
        v              = semi < 0 ? (Str){0} : str_sub(v, (size_t)semi + 1, v.n);
        if (!i) {
            if (s->n++ || !str_ieq(p, S("permessage-deflate")))
                s->ok = false;
            else
                s->pmd = true;
        } else if (str_ieq(p, S("server_no_context_takeover")))
            s->no_context = true;
        else if (!str_ieq(p, S("client_no_context_takeover")) &&
                 !(p.n >= 23 && (str_ieq(str_sub(p, 0, 23), S("server_max_window_bits=")) ||

                                 str_ieq(str_sub(p, 0, 23), S("client_max_window_bits=")))))
            s->ok = false;
    }
}

typedef struct Tok {
    Str want;
    bool hit;
} Tok;

/**
 * Set hit when a list member equals the wanted token.
 * @param ud (void*)
 * @param v (Str)
 * @return (void)
 */
static void tok_cb(void* ud, Str v) {
    Tok* t = ud;
    if (str_ieq(v, t->want))
        t->hit = true;
}

/**
 * Describe the handshake to the cookie jar; the result borrows from the connection.
 * @param w (const WsConn*)
 * @return (CookieCtx)
 */
static CookieCtx cookie_ctx(const WsConn* w) {
    bool cross = (w->origin.present && !origin_same_site(&w->origin, &w->url)) ||
                 (w->top.present && !origin_same_site(&w->top, &w->url));
    return (CookieCtx){.url         = &w->url,
                       .http_api    = true,
                       .cross_site  = cross,
                       .safe_method = true,
                       .partition   = w->x.partition,
                       .third_party =
                           w->top.present && third_party_refused(w->net, &w->top, &w->origin,
                                                                 &w->url, w->reach.barred)};
}

/**
 * Take the connection of an exchange that the server has upgraded.
 * @param w (WsConn*)
 * @param x (Xfer*)
 * @return (void)
 */
static void take_over(WsConn* w, Xfer* x) {
    Conn* c     = x->c;
    x->active   = false;
    x->c        = NULL;
    c->x        = NULL;
    c->proto    = P_WS;
    c->ws       = w;
    w->c        = c;
    w->st       = W_OPEN;
    w->deadline = INFINITY;
}

/**
 * Validate the handshake answer and take the connection over from HTTP, or fail.
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void hs_headers(Xfer* x, int status, Str reason, Headers* h) {
    WsConn* w = x->owner;
    UNUSED(reason);
    if (w->wt) {
        if (status < 200 || status > 299) {
            fail(w, 0, "server refused the session");
            return;
        }
        Buf answered = {0};
        for (size_t i = 0; i < h->n && answered.n < 32 << 10; i++)
            if (!str_starts(h->p[i].name, S(":")) && !str_ieq(h->p[i].name, S("set-cookie")))
                buf_printf(&answered, STR_FMT ": " STR_FMT "\n", STR_ARG(h->p[i].name),
                           STR_ARG(h->p[i].value));
        post(w, EV_WS_OPEN, answered, NULL, 0, false);
        if (x->wire) {
            netwire_socket_take(x, false, false);
            w->st       = W_OPEN;
            w->deadline = INFINITY;
        } else
            wt_take(w, x);
        return;
    }
    CookieCtx ck = cookie_ctx(w);
    ck.answer    = true;
    for (size_t i = 0; i < h->n; i++)
        if (str_ieq(h->p[i].name, S("Set-Cookie")))
            cookie_jar_set(w->net->jar, &ck, h->p[i].value);
    if (status != 101) {
        fail(w, 0, "server refused the upgrade");
        return;
    }
    Tok up      = {S("Upgrade"), false};
    ExtScan ext = {.ok = true};
    headers_split(h, S("Connection"), tok_cb, &up);
    if (!up.hit || !str_ieq(headers_get(h, S("Upgrade")), S("websocket"))) {
        fail(w, 0, "bad Upgrade answer");
        return;
    }
    if (!str_eq(headers_get(h, S("Sec-WebSocket-Accept")), str_c(w->accept))) {
        fail(w, 0, "bad Sec-WebSocket-Accept");
        return;
    }
    if (headers_get(h, S("Sec-WebSocket-Extensions")).n)
        headers_split(h, S("Sec-WebSocket-Extensions"), ext_cb, &ext);
    if (!ext.ok) {
        fail(w, 0, "unknown extension");
        return;
    }
    Buf pb = {0};
    headers_get_all(h, S("Sec-WebSocket-Protocol"), &pb);
    bool ok = headers_get(h, S("Sec-WebSocket-Protocol")).p ? false : !w->protocols.n;
    for (size_t i = 0; i < w->protocols.n; i++)
        if (str_eq(w->protocols.p[i].name, buf_str(&pb)))
            ok = true;
    if (!ok) {
        buf_free(&pb);
        fail(w, 0, "bad subprotocol");
        return;
    }
    w->deflate         = ext.pmd;
    w->peer_no_context = ext.no_context;
    if (x->wire) {
        netwire_socket_take(x, ext.pmd, ext.no_context);
        w->st       = W_OPEN;
        w->deadline = INFINITY;
    } else
        take_over(w, x);
    post(w, EV_WS_OPEN, pb, w->deflate ? str_dupz(S("permessage-deflate")) : NULL, 0, false);
}

/**
 * Ignore the body of an answer that is not an upgrade.
 * @param x (Xfer*)
 * @param d (Str)
 * @return (void)
 */
static void hs_data(Xfer* x, Str d) {
    UNUSED(x);
    UNUSED(d);
}

/**
 * Fail the WebSocket: the exchange ended without an upgrade.
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void hs_done(Xfer* x, const char* err) {
    WsConn* w = x->owner;
    u8 bit    = err ? near_refused(err) : 0;
    if (!(bit & w->reach.near_ask) || w->orphan) {
        fail(w, 0, err ? err : "no upgrade");
        return;
    }
    w->at_door  = true;
    w->deadline = INFINITY;
    w->reach.near_ask &= (u8)~bit;
    Event* e = xcalloc(1, sizeof *e);
    *e       = (Event){.type = EV_NEAR, .w = w, .a = w->id, .b = w->reach.near_from, .code = bit};
    buf_puts(&e->data, w->url.href);
    atomic_fetch_add(&w->refs, 1);
    post_event(w->net, e);
}

static const XferOps hs_ops = {.headers = hs_headers, .data = hs_data, .done = hs_done};

/**
 * Map http(s) to ws(s) and apply HSTS; returns why the address is refused, static, or NULL.
 * @param w (WsConn*)
 * @return (const char*)
 */
static const char* prepare_address(WsConn* w) {
    Url* u = &w->url;
    if (w->wt) {
        if (!w->url_ok || !str_eq(u->scheme, S("https")))
            return "invalid address";
        return port_blocked(u) ? "port not allowed" : NULL;
    }
    if (w->url_ok && str_eq(u->scheme, S("http")))
        url_set(u, URL_PROTOCOL, S("ws"));
    if (w->url_ok && str_eq(u->scheme, S("https")))
        url_set(u, URL_PROTOCOL, S("wss"));
    if (!w->url_ok || (!str_eq(u->scheme, S("ws")) && !str_eq(u->scheme, S("wss"))))
        return "invalid address";
    if (port_blocked(u))
        return "port not allowed";
    if (mixed_blocked(&w->origin, &w->top, u) && !(w->reach.near_mixed && near_surely(u->host)))
        return "insecure connection from a secure page";
    if (str_eq(u->scheme, S("ws")) && !(w->top.present && third_party(&w->top, u)) &&
        hsts_check(w->net->hsts, u->host))
        url_set(u, URL_PROTOCOL, S("wss"));
    return NULL;
}

/**
 * Make a random Sec-WebSocket-Key and note the Sec-WebSocket-Accept that answers it.
 * @param w (WsConn*)
 * @param key (char[32])
 * @return (void)
 */
static void make_key(WsConn* w, char key[32]) {
    u8 nonce[16], md[EVP_MAX_MD_SIZE];
    unsigned mdn = 0;
    Buf b        = {0};
    RAND_bytes(nonce, sizeof nonce);
    EVP_EncodeBlock((u8*)key, nonce, sizeof nonce);
    buf_puts(&b, str_c(key));
    buf_puts(&b, S("258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    EVP_Digest(b.p, b.n, md, &mdn, EVP_sha1(), NULL);
    EVP_EncodeBlock((u8*)w->accept, md, (int)mdn);
    buf_free(&b);
}

/**
 * Set target, authority and partition of the handshake request.
 * @param w (WsConn*)
 * @return (void)
 */
static void set_target(WsConn* w) {
    const Url* u = &w->url;
    Buf* b       = &w->reason;
    b->n         = 0;
    buf_puts(b, u->path.n ? u->path : S("/"));
    if (u->has_query) {
        buf_putc(b, '?');
        buf_puts(b, u->query);
    }
    size_t target = b->n;
    url_part_text(u, URL_HOST, b);
    size_t authority = b->n;
    if (w->top.opaque)
        buf_puts(b, w->top.part);
    else if (w->top.present)
        url_site(&w->top.url, b);
    w->x.target    = str_n(b->p, target);
    w->x.authority = str_n(b->p + target, authority - target);
    w->x.partition = str_n(b->p + authority, b->n - authority);
}

/**
 * Add the headers of the opening handshake, with cookies and the credentials in the URL.
 * @param w (WsConn*)
 * @param tls (bool)
 * @return (void)
 */
static void handshake_headers(WsConn* w, bool tls) {
    Headers* h = &w->x.h;
    char key[32];
    make_key(w, key);
    Buf v        = {0};
    CookieCtx ck = cookie_ctx(w);
    headers_add(h, S("Connection"), S("Upgrade"));
    headers_add(h, S("Pragma"), S("no-cache"));
    headers_add(h, S("Cache-Control"), S("no-cache"));
    headers_add(h, S("User-Agent"), str_c(w->net->user_agent));
    headers_add(h, S("Upgrade"), S("websocket"));
    if (w->origin.present)
        headers_add(h, S("Origin"), buf_str(&w->origin_s));
    headers_add(h, S("Sec-WebSocket-Version"), S("13"));
    headers_add(h, S("Accept-Encoding"), tls ? S("gzip, deflate, br, zstd") : S("gzip, deflate"));
    headers_add(h, S("Accept-Language"), S("en-US,en;q=0.9"));
    if (w->net->gpc)
        headers_add(h, S("Sec-GPC"), S("1"));
    cookie_jar_get(w->net->jar, &ck, &v);
    if (v.n)
        headers_add(h, S("Cookie"), buf_str(&v));
    v.n = 0;
    headers_add(h, S("Sec-WebSocket-Key"), str_c(key));
    headers_add(h, S("Sec-WebSocket-Extensions"), S("permessage-deflate; client_max_window_bits"));
    for (size_t i = 0; i < w->protocols.n; i++) {
        if (i)
            buf_puts(&v, S(", "));
        buf_puts(&v, w->protocols.p[i].name);
    }
    if (v.n)
        headers_add(h, S("Sec-WebSocket-Protocol"), buf_str(&v));
    v.n = 0;
    if (w->url.username.n || w->url.password.n) {
        basic_auth(&w->url, &v);
        headers_add(h, S("Authorization"), buf_str(&v));
    }
    buf_free(&v);
}

/**
 * Add a header that a script asks for with a WebTransport session, if it may set it.
 * @param h (Headers*)
 * @param line (Str) "name: value"
 * @return (void)
 */
static void script_header(Headers* h, Str line) {
    const ptrdiff_t at = str_find(line, S(": "));
    if (at < 0)
        return;
    const Str name = str_sub(line, 0, (size_t)at), text = str_sub(line, (size_t)at + 2, line.n);
    if (header_name_ok(name) && header_value_ok(text) && !header_forbidden(name, text) &&
        !str_ieq(str_sub(name, 0, 3), S("wt-")))
        headers_add(h, name, text);
}

/**
 * Append a protocol to the list that the server chooses one from, as a string of RFC 8941.
 * @param list (Buf*)
 * @param name (Str)
 * @return (void)
 */
static void offered(Buf* list, Str name) {
    for (size_t i = 0; i < name.n; i++)
        if ((u8)name.p[i] < ' ' || (u8)name.p[i] > '~')
            return;
    buf_puts(list, list->n ? S(", \"") : S("\""));
    for (size_t i = 0; i < name.n; i++) {
        if (name.p[i] == '"' || name.p[i] == '\\')
            buf_putc(list, '\\');
        buf_putc(list, name.p[i]);
    }
    buf_putc(list, '"');
}

/**
 * Add the hash of a certificate that alone makes a server the right one.
 * @param w (WsConn*)
 * @param hex (Str) of SHA-256
 * @return (void)
 */
static void pin(WsConn* w, Str hex) {
    const size_t at = w->x.pins.n;
    if (hex.n != (size_t)PIN_BYTES * 2 || at + PIN_BYTES > sizeof w->pins)
        return;
    for (size_t i = 0; i < PIN_BYTES; i++) {
        const int a = OPENSSL_hexchar2int((u8)hex.p[2 * i]),
                  b = OPENSSL_hexchar2int((u8)hex.p[2 * i + 1]);
        if (a < 0 || b < 0)
            return;
        w->pins[at + i] = (u8)(a << 4 | b);
    }
    w->x.pins = str_n((const char*)w->pins, at + PIN_BYTES);
}

/**
 * Add the headers of the request that opens a WebTransport session; no cookies and no credentials.
 * @param w (WsConn*)
 * @return (void)
 */
static void session_headers(WsConn* w) {
    Headers* h = &w->x.h;
    Buf list   = {0};
    headers_add(h, S("User-Agent"), str_c(w->net->user_agent));
    headers_add(h, S("Origin"), buf_str(&w->origin_s));
    headers_add(h, S("Sec-WebTransport-Http3-Draft02"), S("1"));
    for (size_t i = 0; i < w->protocols.n; i++) {
        const Str line = w->protocols.p[i].name;
        const Str rest = str_sub(line, 2, line.n);
        if (str_starts(line, S("h ")))
            script_header(h, rest);
        else if (str_starts(line, S("p ")))
            offered(&list, rest);
        else if (str_starts(line, S("c ")))
            pin(w, rest);
    }
    if (list.n)
        headers_add(h, S("WT-Available-Protocols"), buf_str(&list));
    buf_free(&list);
}

/**
 * Check the address and queue the opening handshake.
 * @param w (WsConn*)
 * @return (void)
 */
static void open_conn(WsConn* w) {
    Net* n   = w->net;
    w->nnext = n->ws_net;
    if (n->ws_net)
        n->ws_net->nprev = w;
    n->ws_net       = w;
    w->deadline     = now_ms() + HANDSHAKE_MS;
    const char* why = prepare_address(w);
    if (why) {
        fail(w, 0, why);
        return;
    }
    const Url* u = &w->url;
    bool tls     = str_eq(u->scheme, S("wss"));
    Xfer* x      = &w->x;
    x->ops       = &hs_ops;
    x->owner     = w;
    tls |= w->wt;
    x->method = w->wt ? S("CONNECT") : S("GET");
    x->scheme = tls ? S("https") : S("http");
    x->host   = u->host;
    x->port   = u->port >= 0 ? u->port : tls ? 443 : 80;
    x->ws = x->cred = !w->wt;
    x->wt           = w->wt;
    x->no_retry     = true;
    x->urgency      = w->wt ? 3 : 0;
    x->outside      = near_own(&w->origin, u) ? 0 : w->reach.outside;
    w->id           = ++n->seq;
    set_target(w);
    if (w->wt)
        session_headers(w);
    else
        handshake_headers(w, tls);
    xfer_start(n, x);
}

/**
 * Take the answer of the host about a WebSocket that waits for it: go on, or fail.
 * @param n (Net*)
 * @param id (u64)
 * @param bit (u8) where it may go, or 0
 * @return (void)
 */
void ws_near(Net* n, u64 id, u8 bit) {
    WsConn* w = n->ws_net;
    while (w && (w->id != id || !w->at_door))
        w = w->nnext;
    if (!w)
        return;
    w->at_door = false;
    if (!bit) {
        fail(w, 0, near_error(NEAR_NETWORK));
        return;
    }
    w->reach.outside &= (u8)~bit;
    w->x.outside = w->reach.outside;
    w->deadline  = now_ms() + HANDSHAKE_MS;
    xfer_start(n, &w->x);
}

/**
 * Inflate the buffered message into out, replaying the peer's window; false when corrupt.
 * @param w (WsConn*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool inflate_message(WsConn* w, Buf* out) {
    Buf in     = {0};
    size_t win = w->window.n;
    if (win) {
        u8 h[5] = {0, (u8)win, (u8)(win >> 8), (u8)~win, (u8)(~win >> 8)};
        buf_put(&in, h, 5);
        buf_puts(&in, buf_str(&w->window));
    }
    buf_puts(&in, buf_str(&w->msg));
    buf_put(&in, "\x00\x00\xff\xff\x01\x00\x00\xff\xff", 9);
    bool ok = inflate_raw(buf_str(&in), out, MAX_MESSAGE + win);
    buf_free(&in);
    if (!ok)
        return false;
    size_t keep = w->peer_no_context ? 0 : MIN(out->n, (size_t)32768);
    w->window.n = 0;
    buf_put(&w->window, out->p + out->n - keep, keep);
    if (win) {
        memmove(out->p, out->p + win, out->n - win);
        out->n -= win;
    }
    return true;
}

/**
 * Decode, validate and post the complete message; pause reading when too much is unread.
 * @param w (WsConn*)
 * @return (void)
 */
static void deliver(WsConn* w) {
    Buf m    = {0};
    bool bin = w->msg_op == OP_BIN;
    if (w->msg_deflated) {
        if (!inflate_message(w, &m)) {
            buf_free(&m);
            fail(w, 1007, "corrupt compressed message");
            return;
        }
        w->msg.n = 0;
    } else {
        m      = w->msg;
        w->msg = (Buf){0};
    }
    w->msg_op = 0;
    if (!bin && !utf8_valid(buf_str(&m))) {
        buf_free(&m);
        fail(w, 1007, "text message is not UTF-8");
        return;
    }
    if (w->st == W_CLOSING) {
        buf_free(&m);
        return;
    }
    message_give(w, m, bin);
}

/**
 * Tell whether the script is so far behind that reading should stop.
 * @param w (const WsConn*)
 * @return (bool)
 */
bool ws_paused(const WsConn* w) {
    return w && w->st == W_OPEN && !w->orphan && atomic_load(&((WsConn*)w)->paused);
}

/**
 * Handle the peer's Close frame: check it, answer it, and wait for the end of the connection.
 * @param w (WsConn*)
 * @param p (Str)
 * @return (void)
 */
static void on_close_frame(WsConn* w, Str p) {
    if (w->got_close)
        return;
    int code   = p.n >= 2 ? (u8)p.p[0] << 8 | (u8)p.p[1] : 1005;
    Str why    = str_sub(p, 2, p.n);
    bool legal = (code >= 1000 && code <= 1014 && code != 1004 && code != 1005 && code != 1006) ||
                 (code >= 3000 && code <= 4999);
    if (p.n == 1 || (p.n && !legal)) {
        fail(w, 1002, "bad close code");
        return;
    }
    if (!utf8_valid(why)) {
        fail(w, 1007, "close reason is not UTF-8");
        return;
    }
    w->got_close = true;
    w->code      = code;
    w->reason.n  = 0;
    buf_puts(&w->reason, why);
    send_close(w, p.n ? code : 0, (Str){0});
    w->st       = W_CLOSING;
    w->deadline = MIN(w->deadline, now_ms() + CLOSE_TCP_MS);
}

/**
 * Return the length of the frame header at the start of in and the payload length in *len; 0 while
 * the header is incomplete.
 * @param in (Str)
 * @param len (u64*)
 * @return (size_t)
 */
static size_t frame_header(Str in, u64* len) {
    const u8* p = (const u8*)in.p;
    if (in.n < 2)
        return 0;
    *len = p[1] & 127;
    if (*len < 126)
        return 2;
    size_t n = *len == 126 ? 4 : 10;
    if (in.n < n)
        return 0;
    *len = 0;
    for (size_t i = 2; i < n; i++)
        *len = *len << 8 | p[i];
    return n;
}

/**
 * Tell what is wrong with a frame, given its first two bytes, as a static text, or return NULL.
 * @param w (const WsConn*)
 * @param p (const u8*)
 * @param len (u64)
 * @return (const char*)
 */
static const char* frame_error(const WsConn* w, const u8* p, u64 len) {
    bool fin = p[0] & 0x80, rsv1 = p[0] & 0x40;
    int op       = p[0] & 15;
    bool control = op >= 8;
    if (p[1] & 0x80)
        return "masked frame from the server";
    if ((p[0] & 0x30) || (rsv1 && (!w->deflate || control || op == OP_CONT)))
        return "reserved bits set";
    if (control ? (op > OP_PONG || !fin || len > 125) : op > OP_BIN)
        return "malformed frame";
    if (!control && (op == OP_CONT) != (w->msg_op != 0))
        return "bad fragmentation";
    return NULL;
}

/**
 * Handle every complete frame in the input buffer until a pause or a Close.
 * @param c (Conn*)
 * @return (void)
 */
void ws_input(Conn* c) {
    WsConn* w;
    while (!c->dead && (w = c->ws) && !w->got_close && !ws_paused(w)) {
        Str in = str_sub(buf_str(&c->in), c->in_off, c->in.n);
        u64 len;
        size_t h = frame_header(in, &len);
        if (!h)
            return;
        const u8* p     = (const u8*)in.p;
        const char* why = frame_error(w, p, len);
        if (why) {
            fail(w, 1002, why);
            return;
        }
        if (len > MAX_MESSAGE || w->msg.n + len > MAX_MESSAGE) {
            fail(w, 1009, "message too large");
            return;
        }
        if (in.n - h < len)
            return;
        bool fin = p[0] & 0x80, rsv1 = p[0] & 0x40;
        int op = p[0] & 15;
        Str d  = str_sub(in, h, h + (size_t)len);
        c->in_off += h + (size_t)len;
        if (op == OP_CLOSE)
            on_close_frame(w, d);
        else if (op == OP_PING) {
            if (!w->sent_close)
                send_frame(w, OP_PONG, d);
            if (c->out.n - c->out_off > 64u << 20) {
                fail(w, 1008, "ping flood");
                return;
            }
        } else if (op != OP_PONG) {
            if (op) {
                w->msg_op       = op;
                w->msg_deflated = rsv1;
            }
            buf_puts(&w->msg, d);
            if (fin)
                deliver(w);
        }
    }
    if (c->ws && c->ws->got_close)
        c->in_off = c->in.n;
}

/**
 * Lower the buffered amount by the messages that have left the output buffer.
 * @param c (Conn*)
 * @return (void)
 */
void ws_flushed(Conn* c) {
    WsConn* w = c->ws;
    if (!w)
        return;
    u64 sent    = w->queued - MIN(w->queued, (u64)(c->out.n - c->out_off));
    size_t left = 0;
    while (w->mark0 < w->marks.n && w->marks.p[w->mark0].end <= sent)
        left += w->marks.p[w->mark0++].app;
    if (w->served)
        serve_socket_sent(w->served, left);
    else
        atomic_fetch_sub(&w->buffered, left);
    if (w->mark0 == w->marks.n)
        w->mark0 = w->marks.n = 0;
}

/**
 * End the WebSocket of a lost connection; clean when both sides had sent Close.
 * @param c (Conn*)
 * @param err (const char*)
 * @return (void)
 */
void ws_conn_lost(Conn* c, const char* err) {
    WsConn* w = c->ws;
    if (!w)
        return;
    LOGI("net", "websocket: %s", err);
    bool clean = w->got_close && w->sent_close;
    ws_end(w, w->got_close ? w->code : 1006, clean, false);
}

/**
 * Enforce the handshake and closing deadlines, lowering *wake to the next one.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
void ws_timers(Net* n, f64 now, f64* wake) {
    for (WsConn *w = n->ws_net, *next; w; w = next) {
        next = w->nnext;
        if (now < w->deadline) {
            *wake = MIN(*wake, w->deadline);
            continue;
        }
        if (w->st == W_CONNECTING)
            fail(w, 0, "handshake timed out");
        else
            ws_end(w, w->got_close ? w->code : 1006, w->got_close && w->sent_close, false);
        *wake = now;
    }
}

/**
 * End the connections that go another way than a new one would.
 * @param n (Net*)
 * @return (void)
 */
void ws_proxy_changed(Net* n) {
    for (WsConn *w = n->ws_net, *next; w; w = next) {
        next = w->nnext;
        if (w->x.net && !w->x.waits &&
            w->x.proxy != proxy_for(n, str_eq(w->x.scheme, S("https")), w->x.host, w->x.port))
            fail(w, 0, "proxy: the settings have changed");
    }
}

/**
 * Take a part of a message.
 * @param w (WsConn*)
 * @param part (Str)
 * @param binary (bool)
 * @param more (bool) another part follows
 * @return (bool) false when no process that works would send it
 */
bool ws_wire_message(WsConn* w, Str part, bool binary, bool more) {
    if (w->st == W_CONNECTING || w->msg.n + part.n > MAX_MESSAGE)
        return false;
    buf_puts(&w->msg, part);
    if (more)
        return true;
    Buf m  = w->msg;
    w->msg = (Buf){0};
    if ((!binary && !utf8_valid(buf_str(&m))) || w->st != W_OPEN) {
        buf_free(&m);
        return binary || w->st != W_OPEN;
    }
    message_give(w, m, binary);
    return true;
}

/**
 * Note that messages have left.
 * @param w (WsConn*)
 * @param n (u64) their bytes
 * @return (void)
 */
void ws_wire_sent(WsConn* w, u64 n) {
    atomic_fetch_sub(&w->buffered, (size_t)MIN((u64)atomic_load(&w->buffered), n));
}

/**
 * Take the end of a connection.
 * @param w (WsConn*)
 * @param code (u32)
 * @param reason (Str)
 * @param clean (bool)
 * @param error (bool)
 * @return (void)
 */
void ws_wire_end(WsConn* w, u32 code, Str reason, bool clean, bool error) {
    w->reason.n = 0;
    buf_puts(&w->reason, reason);
    ws_end(w, (int)code, clean, error);
}

/**
 * Do a command with a connection in another process.
 * @param w (WsConn*) that is open or closing
 * @param c (Cmd*)
 * @return (void)
 */
static void wire_cmd(WsConn* w, Cmd* c) {
    const bool open = w->st == W_OPEN;
    if (c->type == CMD_WS_SEND && open) {
        netwire_socket_send(&w->x, c->data, c->flag);
        c->data = (Buf){0};
    } else if (c->type == CMD_WS_CLOSE && open) {
        netwire_socket_close(&w->x, MAX(c->code, 0), str_sub(buf_str(&c->data), 0, WIRE_REASON),
                             false);
        w->st       = W_CLOSING;
        w->deadline = now_ms() + CLOSE_REPLY_MS + CLOSE_TCP_MS;
    } else if (c->type == CMD_WS_RESUME)
        xfer_pause(&w->x, false);
    else if (c->type == CMD_WS_FREE) {
        w->orphan = true;
        netwire_socket_close(&w->x, open ? 1001 : 0, S(""), true);
        ws_end(w, 1006, false, false);
    }
}

/**
 * Take the connection of an upgraded exchange; nothing is read from it before ws_serve_open.
 * @param n (Net*)
 * @param x (Xfer*)
 * @param to (struct Served*)
 * @return (WsConn*) that of the network thread; it is gone when serve_socket hears of the end
 */
WsConn* ws_serve(Net* n, Xfer* x, struct Served* to) {
    WsConn* w = xcalloc(1, sizeof *w);
    atomic_init(&w->refs, 1);
    atomic_init(&w->paused, true);
    w->net    = n;
    w->served = to;
    w->held   = &w->x;
    w->wt     = x->wt;
    w->nnext  = n->ws_net;
    if (n->ws_net)
        n->ws_net->nprev = w;
    n->ws_net = w;
    if (w->wt)
        wt_take(w, x);
    else
        take_over(w, x);
    return w;
}

/**
 * Begin to read, by what the two sides have agreed on.
 * @param w (WsConn*)
 * @param deflate (bool)
 * @param no_context (bool)
 * @return (void)
 */
void ws_serve_open(WsConn* w, bool deflate, bool no_context) {
    w->deflate         = deflate;
    w->peer_no_context = no_context;
    ws_serve_pause(w, false);
}

/**
 * Do what the Net wants done.
 * @param w (WsConn*)
 * @param what (CmdType) CMD_WS_SEND, CMD_WS_CLOSE or CMD_WS_FREE
 * @param data (Str)
 * @param code (int)
 * @param flag (bool)
 * @return (void)
 */
void ws_serve_send(WsConn* w, CmdType what, Str data, int code, bool flag) {
    Cmd c = {.type = what, .w = w, .code = code, .flag = flag};
    if (what == CMD_WS_FREE)
        w->served = NULL;
    buf_puts(&c.data, data);
    atomic_fetch_add(&w->refs, 1);
    ws_cmd(w->net, &c);
    buf_free(&c.data);
}

/**
 * Stop reading, or go on.
 * @param w (WsConn*)
 * @param on (bool)
 * @return (void)
 */
void ws_serve_pause(WsConn* w, bool on) {
    atomic_store(&w->paused, on);
    if (!on && w->c)
        conn_run(w->c);
}

/**
 * End a connection at once.
 * @param w (WsConn*)
 * @return (void)
 */
void ws_serve_drop(WsConn* w) {
    w->served = NULL;
    w->orphan = true;
    ws_end(w, 1006, false, false);
}

/**
 * Carry out a command of the caller's thread and drop the reference it carries.
 * @param n (Net*)
 * @param c (Cmd*)
 * @return (void)
 */
void ws_cmd(Net* n, Cmd* c) {
    WsConn* w = c->w;
    UNUSED(n);
    if (c->type == CMD_WS_OPEN)
        open_conn(w);
    else if (w->st == W_CLOSED) {
    } else if (w->x.wire && w->st != W_CONNECTING)
        wire_cmd(w, c);
    else if (c->type == CMD_WS_SEND) {
        if (w->wt && w->st == W_OPEN) {
            const size_t n_sent = c->data.n;
            wt_command(w, buf_str(&c->data));
            if (w->served)
                serve_socket_sent(w->served, n_sent);
            else
                atomic_fetch_sub(&w->buffered, MIN(atomic_load(&w->buffered), n_sent));
        } else if (w->st != W_OPEN) {
        } else {
            send_frame(w, c->flag ? OP_BIN : OP_TEXT, buf_str(&c->data));
            vec_push(&w->marks, (Mark){w->queued, c->data.n});
            conn_flush(w->c);
        }
    } else if (c->type == CMD_WS_CLOSE) {
        if (w->st == W_CONNECTING)
            fail(w, 0, "closed before the connection was established");
        else if (w->st == W_OPEN) {
            send_close(w, c->code, buf_str(&c->data));
            conn_run(w->c);
        }
    } else if (c->type == CMD_WS_RESUME) {
        if (w->c)
            conn_run(w->c);
    } else if (c->type == CMD_WS_FREE) {
        w->orphan = true;
        if (w->st == W_CONNECTING)
            ws_end(w, 1006, false, false);
        else if (w->wt) {
            if (w->st == W_OPEN)
                wt_close(w, 0, (Str){0});
            ws_end(w, 1000, true, false);
        } else {
            if (w->st == W_OPEN)
                send_close(w, 1001, (Str){0});
            w->deadline = MIN(w->deadline, now_ms() + CLOSE_TCP_MS);
            conn_run(w->c);
        }
    }
    ws_unref(w);
}

/**
 * End all WebSockets without events; network thread, after which none is left there.
 * @param n (Net*)
 * @return (void)
 */
void ws_net_free(Net* n) {
    while (n->ws_net) {
        n->ws_net->orphan = true;
        ws_end(n->ws_net, 1006, false, false);
    }
}

/**
 * Send a command with a copy of data and a new reference to the network thread.
 * @param w (WsConn*)
 * @param t (CmdType)
 * @param data (Str)
 * @param code (int)
 * @param flag (bool)
 * @return (void)
 */
static void send_cmd(WsConn* w, CmdType t, Str data, int code, bool flag) {
    Cmd c = {.type = t, .w = w, .code = code, .flag = flag};
    if (data.n)
        buf_puts(&c.data, data);
    atomic_fetch_add(&w->refs, 1);
    post_cmd(w->net, c);
}

/**
 * Open a WebSocket, never NULL; all failures arrive as callbacks.
 * @param n (Net*)
 * @param url (Str)
 * @param protocols (const Str*)
 * @param nprotocols (int)
 * @param origin (Str)
 * @param cb (const WsCallbacks*)
 * @return (WsConn*)
 */
WsConn* ws_connect(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                   const WsCallbacks* cb) {
    return ws_connect_below(n, url, protocols, nprotocols, origin, origin, cb);
}

/**
 * Open a WebSocket for a frame or worker below the document at top_origin; see ws_connect.
 * @param n (Net*)
 * @param url (Str)
 * @param protocols (const Str*)
 * @param nprotocols (int)
 * @param origin (Str)
 * @param top_origin (Str)
 * @param cb (const WsCallbacks*)
 * @return (WsConn*)
 */
WsConn* ws_connect_below(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                         Str top_origin, const WsCallbacks* cb) {
    return ws_connect_within(n, url, protocols, nprotocols, origin, top_origin, &(WsReach){0}, cb);
}

/**
 * Open a WebSocket or a WebTransport session; see ws_connect_below.
 * @param n (Net*)
 * @param url (Str)
 * @param protocols (const Str*)
 * @param nprotocols (int)
 * @param origin (Str)
 * @param top_origin (Str)
 * @param reach (const WsReach*)
 * @param cb (const WsCallbacks*)
 * @param wt (bool) a session
 * @return (WsConn*)
 */
static WsConn* connect_new(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                           Str top_origin, const WsReach* reach, const WsCallbacks* cb, bool wt) {
    WsConn* w = xcalloc(1, sizeof *w);
    w->reach  = *reach;
    w->wt     = wt;
    w->held   = &w->x;
    atomic_init(&w->refs, 2);
    w->net      = n;
    w->cb       = *cb;
    w->next     = n->ws_live;
    w->deadline = INFINITY;
    if (n->ws_live)
        n->ws_live->prev = w;
    n->ws_live = w;
    w->url_ok  = url_parse(url, NULL, &w->url);
    origin_parse(origin, &w->origin);
    origin_parse(top_origin, &w->top);
    if (n->away)
        buf_puts(&w->top_s, top_origin);
    buf_puts(&w->origin_s, w->origin.opaque || str_starts(origin, S("file:")) ? S("null") : origin);
    for (int i = 0; i < nprotocols; i++)
        if (wt || header_name_ok(protocols[i]))
            headers_add(&w->protocols, protocols[i], S(""));
    send_cmd(w, CMD_WS_OPEN, (Str){0}, 0, false);
    return w;
}

/**
 * Open a WebSocket that may not go everywhere; see ws_connect_below.
 * @param n (Net*)
 * @param url (Str)
 * @param protocols (const Str*)
 * @param nprotocols (int)
 * @param origin (Str)
 * @param top_origin (Str)
 * @param reach (const WsReach*)
 * @param cb (const WsCallbacks*)
 * @return (WsConn*)
 */
WsConn* ws_connect_within(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                          Str top_origin, const WsReach* reach, const WsCallbacks* cb) {
    return connect_new(n, url, protocols, nprotocols, origin, top_origin, reach, cb, false);
}

/**
 * Open a WebTransport session.
 * @param n (Net*)
 * @param url (Str) https
 * @param options (const Str*) lines: "h name: value" a header, "p name" a protocol that is spoken
 * @param noptions (int)
 * @param origin (Str)
 * @param top_origin (Str)
 * @param reach (const WsReach*)
 * @param cb (const WsCallbacks*)
 * @return (WsConn*)
 */
WsConn* wt_connect_within(Net* n, Str url, const Str* options, int noptions, Str origin,
                          Str top_origin, const WsReach* reach, const WsCallbacks* cb) {
    return connect_new(n, url, options, noptions, origin, top_origin, reach, cb, true);
}

/**
 * Queue a message; it is dropped, but stays counted as buffered, unless the state is open.
 * @param w (WsConn*)
 * @param data (Str)
 * @param binary (bool)
 * @return (void)
 */
void ws_send(WsConn* w, Str data, bool binary) {
    atomic_fetch_add(&w->buffered, data.n);
    send_cmd(w, CMD_WS_SEND, data, 0, binary);
}

/**
 * Start the closing handshake; a code of 0 or less sends no status.
 * @param w (WsConn*)
 * @param code (int)
 * @param reason (Str)
 * @return (void)
 */
void ws_close(WsConn* w, int code, Str reason) { send_cmd(w, CMD_WS_CLOSE, reason, code, false); }

/**
 * Return the bytes of messages not yet handed to the operating system.
 * @param w (WsConn*)
 * @return (size_t)
 */
size_t ws_buffered(WsConn* w) { return atomic_load(&w->buffered); }

/**
 * Release the handle at any time, without callbacks; an open connection says goodbye itself.
 * @param w (WsConn*)
 * @return (void)
 */
void ws_free(WsConn* w) {
    if (!w || w->freed)
        return;
    w->freed = true;
    if (w->prev)
        w->prev->next = w->next;
    else
        w->net->ws_live = w->next;
    if (w->next)
        w->next->prev = w->prev;
    send_cmd(w, CMD_WS_FREE, (Str){0}, 0, false);
    ws_unref(w);
}

/**
 * Free every handle, before the network thread stops.
 * @param n (Net*)
 * @return (void)
 */
void ws_detach_all(Net* n) {
    while (n->ws_live)
        ws_free(n->ws_live);
}

/**
 * Run the callback of a WebSocket event on the caller's thread.
 * @param e (Event*)
 * @return (void)
 */
void ws_dispatch(Event* e) {
    WsConn* w = e->w;
    if (e->type == EV_WS_MSG) {
        size_t n = e->data.n + sizeof(Event);
        if (!w->freed && w->cb.message)
            w->cb.message(w->cb.ud, buf_str(&e->data), e->flag);
        if (atomic_fetch_sub(&w->inbound, n) - n <= PAUSE_LOW &&
            atomic_exchange(&w->paused, false) && !w->freed)
            send_cmd(w, CMD_WS_RESUME, (Str){0}, 0, false);
        return;
    }
    if (w->freed)
        return;
    if (e->type == EV_NEAR) {
        near_asked(w->net, e, true);
        return;
    }
    if (e->type == EV_WS_OPEN && w->cb.open)
        w->cb.open(w->cb.ud, buf_str(&e->data), e->text ? str_c(e->text) : (Str){0});
    if (e->type == EV_WS_ERROR && w->cb.error)
        w->cb.error(w->cb.ud);
    if (e->type == EV_WS_CLOSED && w->cb.closed)
        w->cb.closed(w->cb.ud, e->code, buf_str(&e->data), e->flag);
}
