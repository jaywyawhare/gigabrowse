#include "wire.h"

#define TRUST_MS 60000
#define PREPARE_MS 30.0
#define RATE 0.6

struct Served {
    Served* next;
    u64 id;
    Xfer x;
    Buf text;
    Buf body;
    u64 total;
    bool begun, stopped, held;
    bool reached_told, sent_new;
    bool has_head, coded, decoding, ended;
    int status;
    Str reason;
    Headers h;
    Buf data;
    Buf plain;
    size_t data_at, plain_at;
    size_t next_try, early;
    u64 early_hash;
    char* error;
    WsConn* w;
    WireQueue messages;
    size_t left;
    bool failed, clean;
    int code;
    Buf goodbye;
};

struct Server {
    IpcChannel* c;
    Net* n;
    Served* all;
    Buf roots;
    Map known;
    bool over;
    f64 may, may_at;
    f64 prepare_at;
    bool unread;
    bool news;
};

static struct Server* g_server;

/**
 * Take an exchange off the list and free it.
 * @param v (struct Server*)
 * @param s (Served*)
 * @return (void)
 */
static void served_free(struct Server* v, Served* s) {
    for (Served** p = &v->all; *p; p = &(*p)->next)
        if (*p == s) {
            *p = s->next;
            break;
        }
    if (s->w)
        ws_serve_drop(s->w);
    xfer_free(&s->x);
    str_free(&s->reason);
    headers_free(&s->h);
    buf_free(&s->text);
    buf_free(&s->body);
    buf_free(&s->data);
    buf_free(&s->plain);
    buf_free(&s->goodbye);
    netwire_queue_free(&s->messages);
    free(s->error);
    free(s);
}

/**
 * Find an exchange.
 * @param v (const struct Server*)
 * @param id (u64)
 * @return (Served*) NULL: it is over
 */
static Served* find(const struct Server* v, u64 id) {
    Served* s = v->all;
    while (s && s->id != id)
        s = s->next;
    return s;
}

/**
 * Stop reading an answer, or go on, as the Net and what waits here ask for it.
 * @param s (Served*) it may end in this
 * @return (void)
 */
static void apply_pause(Served* s) {
    const bool on = s->stopped || s->held;
    if (s->w)
        ws_serve_pause(s->w, on);
    else if (!s->decoding)
        xfer_pause(&s->x, on);
}

/**
 * Note the end.
 * @param s (Served*)
 * @param error (const char*) NULL: none
 * @return (void)
 */
static void end(Served* s, const char* error) {
    g_server->news = s->ended = true;
    free(s->error);
    s->error = error ? str_dupz(str_c(error)) : NULL;
}

/**
 * Decode the part of a document that can be already.
 * @param s (Served*)
 * @return (void)
 */
static void decode_early(Served* s) {
    enum { LARGE = 1 << 20, HUGE_PAGE = 16 << 20, ENCODED_MOST = 4 << 20, CUT = 64 };

    if (s->x.decode != DECODE_EARLY || s->data.n < s->next_try || s->data.n > ENCODED_MOST)
        return;
    Buf a = {0}, b = {0};
    bool did;
    size_t n = 0;
    body_decode(&s->h, buf_str(&s->data), &a, &did);
    body_decode(&s->h, str_sub(buf_str(&s->data), 0, s->data.n - CUT), &b, &did);
    while (n < a.n && n < b.n && a.p[n] == b.p[n])
        n++;
    s->next_try =
        a.n > HUGE_PAGE ? SIZE_MAX : s->data.n + (a.n > LARGE ? s->data.n : s->data.n / 4);
    if (n > s->early) {
        buf_puts(&s->plain, str_sub(buf_str(&a), s->early, n));
        s->early      = n;
        s->early_hash = str_hash(str_sub(buf_str(&a), 0, n));
    }
    buf_free(&a);
    buf_free(&b);
}

/**
 * Decode a whole body and pass on what of it was not yet.
 * @param s (Served*)
 * @param body (Str)
 * @return (bool) false when it is damaged
 */
static bool decode_all(Served* s, Str body) {
    Buf out  = {0};
    bool did = false, ok = body_decode(&s->h, body, &out, &did);
    const Str all = did || !ok ? buf_str(&out) : body;
    ok &= s->early <= all.n && (!s->early || str_hash(str_sub(all, 0, s->early)) == s->early_hash);
    if (ok || !s->early)
        buf_puts(&s->plain, str_sub(all, s->early, all.n));
    buf_free(&out);
    return ok;
}

/**
 * Keep the head of an answer.
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*) taken
 * @return (void)
 */
static void on_headers(Xfer* x, int status, Str reason, Headers* h) {
    Served* s = x->owner;
    if (status < 200 && !(status == 101 && x->ws)) {
        xfer_cancel(x);
        end(s, "http: malformed response");
        return;
    }
    g_server->news = s->has_head = true;
    s->status                    = status;
    s->reason                    = str_own(reason);
    s->h                         = *h;
    *h                           = (Headers){0};
    s->coded    = x->decode && netwire_has_body(status, false) && body_encoded(&s->h);
    s->next_try = 1024;
    if (status == 101 || (x->wt && status < 300))
        s->w = ws_serve(x->net, x, s);
}

/**
 * Keep a part of a body.
 * @param x (Xfer*)
 * @param c (Str)
 * @return (void)
 */
static void on_data(Xfer* x, Str c) {
    Served* s = x->owner;
    if (s->coded && s->data.n + c.n > MAX_BODY_BUFFER) {
        xfer_cancel(x);
        end(s, "http: response too large");
        return;
    }
    g_server->news = true;
    buf_puts(&s->data, c);
    if (s->coded)
        decode_early(s);
    if (!s->held && s->data.n - s->data_at + s->plain.n - s->plain_at > WIRE_HELD) {
        s->held = true;
        apply_pause(s);
    }
}

/**
 * Note the end of an exchange.
 * @param x (Xfer*)
 * @param error (const char*)
 * @return (void)
 */
static void on_done(Xfer* x, const char* error) {
    Served* s = x->owner;
    if (!error && s->coded && !decode_all(s, buf_str(&s->data)))
        error = "http: corrupt compressed body";
    end(s, error);
}

/**
 * Note that more of a request has left.
 * @param x (Xfer*)
 * @return (void)
 */
static void on_sent(Xfer* x) { g_server->news = ((Served*)x->owner)->sent_new = true; }

/**
 * Take what ws.c has to say; data is taken over.
 * @param s (Served*)
 * @param what (EvType)
 * @param data (Buf)
 * @param code (int)
 * @param flag (bool)
 * @return (void)
 */
void serve_socket(Served* s, EvType what, Buf data, int code, bool flag) {
    g_server->news = true;
    if (what == EV_WS_MSG) {
        netwire_queue_add(&s->messages, (WirePiece){.data = data, .binary = flag});
        if (!s->held && s->messages.bytes > WIRE_HELD) {
            s->held = true;
            apply_pause(s);
        }
        return;
    }
    if (what == EV_WS_ERROR)
        s->failed = true;
    if (what == EV_WS_CLOSED) {
        s->w       = NULL;
        s->ended   = true;
        s->clean   = flag;
        s->code    = code;
        s->goodbye = data;
        return;
    }
    buf_free(&data);
}

/**
 * Note that messages have left.
 * @param s (Served*)
 * @param n (size_t)
 * @return (void)
 */
void serve_socket_sent(Served* s, size_t n) {
    s->left += n;
    g_server->news |= n > 0;
}

/**
 * Send a message to the Net, and count it.
 * @param v (struct Server*)
 * @param id (WireMessage)
 * @param body (const void*)
 * @return (bool)
 */
static bool say(struct Server* v, WireMessage id, const void* body) {
    v->may -= 1;
    return ipc_send(v->c, id, 0, body);
}

/**
 * Tell the head of an answer.
 * @param v (struct Server*)
 * @param s (Served*)
 * @return (void)
 */
static void tell_head(struct Server* v, Served* s) {
    Buf h        = {0};
    NetCert cert = {0};
    if (str_eq(s->x.scheme, S("https")))
        net_certificate(v->n, s->x.host, &cert);
    Str issuer = str_c(cert.issuer);
    while (issuer.n && !utf8_valid(issuer))
        issuer.n--;
    netwire_put_headers(&s->h, &h);
    say(v, WM_HEAD,
        &(WmHead){.id      = s->id,
                  .until   = (u64)CLAMP(cert.until, 0, 4e15),
                  .status  = (u32)s->status,
                  .reach   = s->x.reach,
                  .proto   = s->x.proto,
                  .reason  = str_sub(s->reason, 0, MAX_HEAD_BYTES),
                  .headers = buf_str(&h),
                  .issuer  = issuer});
    s->has_head = false;
    buf_free(&h);
}

/**
 * Send as much of a body as there is room for.
 * @param v (struct Server*)
 * @param id (u64)
 * @param what (WireMessage) WM_DATA or WM_PLAIN
 * @param b (Buf*)
 * @param at (size_t*) what of it has been sent
 * @param keep (bool) all of it is needed later
 * @return (bool) true when nothing is left
 */
static bool tell_body(struct Server* v, u64 id, WireMessage what, Buf* b, size_t* at, bool keep) {
    while (*at < b->n && ipc_unsent(v->c) < WIRE_WAITING && v->may >= 1) {
        const Str part = str_sub(buf_str(b), *at, *at + WIRE_PART);
        if (!say(v, what, &(WmBytes){id, part}))
            return false;
        *at += part.n;
    }
    if (*at < b->n)
        return false;
    if (!keep) {
        *at  = 0;
        b->n = 0;
        if (b->cap > WIRE_HELD)
            buf_free(b);
    }
    return true;
}

/**
 * Tell the Net what is new about an exchange, as far as there is room.
 * @param v (struct Server*)
 * @param s (Served*) freed when that was its end
 * @return (void)
 */
static void tell(struct Server* v, Served* s) {
    if (ipc_unsent(v->c) >= WIRE_WAITING || v->may < 1)
        return;
    if (s->x.reached && !s->reached_told && !s->has_head)
        say(v, WM_REACHED, &(WmId){s->id});
    s->reached_told |= s->x.reached;
    if (s->sent_new)
        say(v, WM_SENT, &(WmSent){s->id, s->x.body_off});
    s->sent_new = false;
    if (s->has_head)
        tell_head(v, s);
    bool all = tell_body(v, s->id, WM_DATA, &s->data, &s->data_at, s->coded && !s->ended);
    all      = tell_body(v, s->id, WM_PLAIN, &s->plain, &s->plain_at, false) && all;
    netwire_queue_send(&s->messages, v->c, WM_SOCKET_MESSAGE, s->id, &v->may);
    all = all && !s->messages.bytes && s->messages.first == s->messages.all.n;
    if (s->left)
        say(v, WM_SOCKET_SENT, &(WmSent){s->id, s->left});
    s->left = 0;
    if (s->ended && all) {
        if (s->code)
            say(v, WM_SOCKET_END,
                &(WmEnd){s->id, (u32)s->code, str_cut(buf_str(&s->goodbye), WIRE_REASON), s->clean,
                         s->failed});
        else
            say(v, WM_DONE,
                &(WmDone){s->id, s->error ? str_cut(str_c(s->error), WIRE_ERROR) : S("")});
        served_free(v, s);
    } else if (s->held && all) {
        s->held = false;
        apply_pause(s);
    }
}

/**
 * Keep a string of a message for as long as the exchange lives; there is room for it.
 * @param s (Served*)
 * @param text (Str)
 * @return (Str)
 */
static Str keep(Served* s, Str text) {
    const size_t at = s->text.n;
    buf_puts(&s->text, text);
    return str_n(s->text.p + at, text.n);
}

/**
 * Begin with an exchange once the body of the request is here.
 * @param v (struct Server*)
 * @param s (Served*)
 * @return (void)
 */
static void begin(struct Server* v, Served* s) {
    if (s->begun || s->body.n < s->total)
        return;
    s->begun = true;
    if (s->decoding) {
        end(s, decode_all(s, buf_str(&s->body)) ? NULL : "http: corrupt compressed body");
        buf_free(&s->body);
        return;
    }
    s->x.body = buf_str(&s->body);
    xfer_start(v->n, &s->x);
    xfer_pause(&s->x, s->stopped);
}

/**
 * Make an exchange, behind the others.
 * @param v (struct Server*)
 * @param id (u64)
 * @param total (u64) bytes of the body
 * @return (Served*)
 */
static Served* served_new(struct Server* v, u64 id, u64 total) {
    Served* s  = xcalloc(1, sizeof *s);
    Served** p = &v->all;
    while (*p)
        p = &(*p)->next;
    *p       = s;
    s->id    = id;
    s->total = total;
    buf_reserve(&s->body, (size_t)total);
    return s;
}

/**
 * Keep what the Net knows about a host.
 * @param v (struct Server*)
 * @param host (Str)
 * @param known (Str)
 * @return (void)
 */
static void keep_known(struct Server* v, Str host, Str known) {
    Buf* b = map_get(&v->known, host);
    if (!b && known.n)
        map_set(&v->known, host, b = xcalloc(1, sizeof *b));
    if (!b)
        return;
    b->n = 0;
    buf_puts(b, known);
}

/**
 * Return the addresses that the Net has found for a host.
 * @param n (const Net*)
 * @param host (Str)
 * @param a (OsAddr*) WIRE_KNOWN
 * @return (size_t) how many
 */
size_t serve_known(const Net* n, Str host, OsAddr* a) {
    const Buf* b = map_get(&n->server->known, host);
    if (!b || !b->n)
        return 0;
    memcpy(a, b->p, b->n);
    return b->n / sizeof *a;
}

/**
 * Take a request.
 * @param v (struct Server*)
 * @param m (const WmStart*)
 * @return (void)
 */
static void start(struct Server* v, const WmStart* m) {
    static const XferOps ops = {
        .headers = on_headers, .data = on_data, .done = on_done, .sent = on_sent};
    Served* s = served_new(v, m->id, m->total);
    buf_reserve(&s->text, m->method.n + m->host.n + m->target.n + m->authority.n + m->partition.n +
                              m->pins.n);
    s->x = (Xfer){.ops         = &ops,
                  .owner       = s,
                  .method      = keep(s, m->method),
                  .scheme      = m->tls ? S("https") : S("http"),
                  .host        = keep(s, m->host),
                  .target      = keep(s, m->target),
                  .authority   = keep(s, m->authority),
                  .partition   = keep(s, m->partition),
                  .pins        = keep(s, m->pins),
                  .proxy       = netwire_proxy(v->n, m->proxy_kind, m->proxy, m->proxy_port),
                  .port        = (int)m->port,
                  .cred        = m->cred,
                  .ws          = m->ws,
                  .wt          = m->wt,
                  .no_retry    = m->no_retry,
                  .unused      = m->fresh,
                  .outside     = (u8)m->outside,
                  .decode      = (u8)m->decode,
                  .priority    = (int)m->priority - WIRE_PRIORITY,
                  .urgency     = (int)m->urgency,
                  .incremental = m->incremental};
    netwire_get_headers(m->headers, &s->x.h);
    keep_known(v, m->host, m->known);
    if (m->connect) {
        xfer_connect(v->n, &s->x);
        served_free(v, s);
    } else
        begin(v, s);
}

/**
 * Do what the Net wants done with an exchange.
 * @param v (struct Server*)
 * @param s (Served*)
 * @param in (const IpcIncoming*)
 * @return (void)
 */
static void change(struct Server* v, Served* s, const IpcIncoming* in) {
    if (in->id == WM_BODY) {
        buf_puts(&s->body, ((const WmBytes*)in->body)->bytes);
        begin(v, s);
    } else if (in->id == WM_CANCEL)
        served_free(v, s);
    else if (in->id == WM_PAUSE) {
        s->stopped = ((const WmPause*)in->body)->on;
        if (s->begun)
            apply_pause(s);
    } else if (in->id == WM_SOCKET_TAKE && s->w) {
        const WmTake* m = in->body;
        ws_serve_open(s->w, m->deflate, m->no_context);
    } else if (in->id == WM_SOCKET_SEND && s->w) {
        const WmPart* m = in->body;
        buf_puts(&s->body, m->bytes);
        if (!m->more) {
            ws_serve_send(s->w, CMD_WS_SEND, buf_str(&s->body), 0, m->binary);
            buf_free(&s->body);
        }
    } else if (in->id == WM_SOCKET_CLOSE) {
        const WmClose* m = in->body;
        WsConn* w        = s->w;
        const bool gone  = m->orphan;
        if (gone)
            s->w = NULL;
        if (w)
            ws_serve_send(w, gone ? CMD_WS_FREE : CMD_WS_CLOSE, m->reason, (int)m->code, false);
        if (gone)
            served_free(v, s);
    }
}

/**
 * Tell the Net that the proxy to the name server cannot be reached.
 * @param n (Net*)
 * @param p (const Proxy*)
 * @return (void)
 */
void serve_dns_gone(Net* n, const Proxy* p) {
    say(n->server, WM_DNS_GONE, &(WmProxy){p->kind, (u32)p->port, p->host});
}

/**
 * Ask the Net which way leads to a host over http.
 * @param n (Net*)
 * @param id (u64) comes back with the answer
 * @param gone (const Proxy*) one that was tried and cannot be reached, or NULL
 * @param host (Str)
 * @param port (int)
 * @return (void)
 */
void serve_way_ask(Net* n, u64 id, const Proxy* gone, Str host, int port) {
    say(n->server, WM_WAY_ASK,
        &(WmWay){id, gone ? gone->kind : OS_PROXY_NONE, gone ? (u32)gone->port : 0,
                 gone ? gone->host : S(""), (u32)port, host});
}

/**
 * Ask the Net for a Kerberos token, which only it can make: we are shut off from the tickets.
 * @param n (Net*)
 * @param id (u64) comes back with the token
 * @param host (Str) of the proxy
 * @return (void)
 */
void serve_token_ask(Net* n, u64 id, Str host) {
    say(n->server, WM_TOKEN_ASK, &(WmBytes){id, host});
}

/**
 * Take a message of the Net.
 * @param v (struct Server*)
 * @param in (const IpcIncoming*)
 * @return (void)
 */
static void take(struct Server* v, const IpcIncoming* in) {
    if (in->id == WM_SETUP) {
        const WmSetup* m = in->body;
        v->n->insecure   = m->insecure;
        v->prepare_at    = now_ms() + PREPARE_MS;
        buf_puts(&v->roots, m->roots);
        doh_use(v->n, m->dns);
    } else if (in->id == WM_DNS)
        doh_use(v->n, ((const WmText*)in->body)->text);
    else if (in->id == WM_DNS_PAST) {
        doh_past_set(v->n, ((const WmText*)in->body)->text);
        doh_past_changed(v->n);
    } else if (in->id == WM_FORGET) {
        const Str site = ((const WmForget*)in->body)->site;
        if (site.n)
            conns_forget_site(v->n, site);
        else
            conns_forget(v->n);
    } else if (in->id == WM_DNS_PROXY) {
        const WmProxy* m = in->body;
        v->n->doh_proxy  = netwire_proxy(v->n, m->kind, m->host, m->port);
        doh_proxy_changed(v->n);
    } else if (in->id == WM_WAY) {
        const WmWay* m = in->body;
        issuer_way(v->n, m->id, netwire_proxy(v->n, m->kind, m->host, m->port));
    } else if (in->id == WM_PROXY_LOGIN) {
        const WmProxyLogin* m = in->body;
        proxy_login(
            v->n,
            proxy_entry(v->n, &(Proxy){.kind = (u8)m->kind, .host = m->host, .port = (int)m->port}),
            m->user, m->password);
    } else if (in->id == WM_TOKEN) {
        const WmBytes* m = in->body;
        proxy_login_token(v->n, m->id, m->bytes);
    } else if (in->id == WM_OWN_CERTS)
        own_certs_use(v->n, ((const WmFlag*)in->body)->ok);
    else if (in->id == WM_PING)
        ipc_send(v->c, WM_PONG, 0, &(WmFlag){true});
    else if (in->id == WM_START)
        start(v, in->body);
    else if (in->id == WM_DECODE) {
        const WmDecode* m = in->body;
        Served* s         = served_new(v, m->id, m->total);
        s->decoding       = true;
        headers_add(&s->h, S("Content-Encoding"), m->coding);
        begin(v, s);
    } else if (in->id != WM_TRUSTED) {
        Served* s = find(v, ((const WmId*)in->body)->id);
        if (s)
            change(v, s, in);
    }
}

/**
 * Take all that the Net has said.
 * @param n (Net*)
 * @return (void)
 */
void serve_event(Net* n) {
    struct Server* v = n->server;
    IpcIncoming in;
    IpcResult r;
    v->unread = false;
    while ((r = ipc_recv(v->c, &in, 0)) == IPC_GOT)
        take(v, &in);
    v->over |= r != IPC_NOTHING;
}

/**
 * Tell the Net all that is new.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
void serve_turn(Net* n, f64 now, f64* wake) {
    struct Server* v = n->server;
    v->news          = false;
    v->may           = MIN(v->may + (now - v->may_at) * IPC_RATE * RATE / 1000, IPC_RATE);
    v->may_at        = now;
    for (Served *s = v->all, *next; s; s = next) {
        next = s->next;
        tell(v, s);
    }
    if (v->unread)
        serve_event(n);
    if (v->prepare_at && now >= v->prepare_at) {
        v->prepare_at = 0;
        conn_tls_prepare(n);
    } else if (v->prepare_at)
        *wake = MIN(*wake, v->prepare_at);
    if (v->may < 1 && v->all)
        *wake = MIN(*wake, now + 2);
    if (v->unread || v->news)
        *wake = now;
}

/**
 * Return the roots that the user has named.
 * @param n (const Net*)
 * @return (Str) PEM; empty: he has not
 */
Str serve_roots(const Net* n) { return buf_str(&n->server->roots); }

/**
 * Ask the Net whether the system trusts a chain.
 * @param chain (const Str*)
 * @param n (size_t)
 * @param host (const char*)
 * @return (bool)
 */
static bool ask_trust(const Str* chain, size_t n, const char* host) {
    struct Server* v = g_server;
    IpcIncoming in;
    Buf b = {0};
    for (size_t i = 0; i < n; i++)
        ser_str(&b, chain[i]);
    bool ok =
        b.n <= WIRE_CHAIN && ipc_send(v->c, WM_TRUST, 0, &(WmTrust){str_c(host), buf_str(&b)});
    v->unread = true;
    ok =
        ok && ipc_await(v->c, WM_TRUSTED, &in, TRUST_MS) == IPC_GOT && ((const WmFlag*)in.body)->ok;
    buf_free(&b);
    return ok;
}

/**
 * Be the process with the connections until the Net is gone.
 * @param c (IpcChannel*)
 * @return (void)
 */
void net_serve(IpcChannel* c) {
    Net* n          = net_blank(&(NetConfig){0});
    struct Server v = {.c = c, .n = n, .unread = true};
    g_server        = &v;
    n->server       = &v;
    n->rbuf         = xmalloc(RBUF);
    net_trust_elsewhere(ask_trust);
    os_loop_add(n->loop, (int)ipc_waits(c), n);
    while (!v.over)
        net_turn(n);
}
