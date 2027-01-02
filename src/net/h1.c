#include "http.h"

/**
 * End of the head (index just past the empty line), or 0.
 * @param in (Str)
 * @param scan (size_t*)
 * @return (size_t)
 */
static size_t head_end(Str in, size_t* scan) {
    size_t i = *scan;
    while (i < in.n) {
        const char* nl = memchr(in.p + i, '\n', in.n - i);
        if (!nl) {
            *scan = in.n;
            return 0;
        }
        size_t k = (size_t)(nl - in.p) + 1;
        if (k < in.n && in.p[k] == '\n')
            return k + 1;
        if (k + 1 < in.n && in.p[k] == '\r' && in.p[k + 1] == '\n')
            return k + 2;
        if (k >= in.n || (in.p[k] == '\r' && k + 1 >= in.n)) {
            *scan = k - 1;
            return 0;
        }
        i = k;
    }
    return 0;
}

/**
 * Take one line off s and return it without its line end.
 * @param s (Str*)
 * @return (Str)
 */
static Str next_line(Str* s) {
    const char* nl = memchr(s->p, '\n', s->n);
    size_t n       = nl ? (size_t)(nl - s->p) : s->n;
    Str l          = {s->p, n};
    *s             = str_sub(*s, n + 1, s->n);
    if (l.n && l.p[l.n - 1] == '\r')
        l.n--;
    return l;
}

/**
 * Parse "HTTP/x.y nnn reason" into o; false when malformed. The reason is malloc'd.
 * @param l (Str)
 * @param o (H1Head*)
 * @return (bool)
 */
static bool parse_status_line(Str l, H1Head* o) {
    if (!str_starts(l, S("HTTP/")) || l.n < 8 || !ch_digit(l.p[5]) || l.p[6] != '.' ||
        !ch_digit(l.p[7]))
        return false;
    o->major = l.p[5] - '0';
    o->minor = l.p[7] - '0';
    size_t i = 8;
    if (i >= l.n || l.p[i] != ' ')
        return false;
    while (i < l.n && l.p[i] == ' ')
        i++;
    size_t d = i;
    int st   = 0;
    while (i < l.n && ch_digit(l.p[i]) && i - d < 4)
        st = st * 10 + (l.p[i++] - '0');
    if (i == d || i - d > 3 || (i < l.n && l.p[i] != ' '))
        return false;
    o->status = st;
    o->reason = str_own(str_trim(str_sub(l, i, l.n)));
    return true;
}

/**
 * Free the strings of a response head and zero it.
 * @param h (H1Head*)
 * @return (void)
 */
void h1_head_free(H1Head* h) {
    str_free(&h->reason);
    headers_free(&h->h);
    *h = (H1Head){0};
}

/**
 * Tell whether a head holds a NUL, or a CR that is not part of a line end. That is how response
 * splitting looks, so the message must be refused.
 * @param h (Str)
 * @return (bool)
 */
static bool looks_split(Str h) {
    if (memchr(h.p, 0, h.n))
        return true;
    for (const char *p = h.p, *e = h.p + h.n; (p = memchr(p, '\r', (size_t)(e - p))); p++)
        if (p + 1 >= e || p[1] != '\n')
            return true;
    return false;
}

/**
 * Parse field lines up to an empty one, unfolding continued ones and skipping malformed ones; false
 * when there are too many.
 * @param h (Str)
 * @param out (Headers*)
 * @return (bool)
 */
static bool parse_fields(Str h, Headers* out) {
    Buf cur       = {0};
    size_t name_n = 0;
    for (Str l; out->n <= MAX_HEADERS;) {
        l = next_line(&h);
        if (l.n && (l.p[0] == ' ' || l.p[0] == '\t')) {
            if (cur.n) {
                buf_putc(&cur, ' ');
                buf_puts(&cur, http_trim(l));
            }
            continue;
        }
        if (cur.n)
            headers_add(out, (Str){cur.p, name_n},
                        http_trim(str_sub(buf_str(&cur), name_n, cur.n)));
        cur.n = 0;
        if (!l.n)
            break;
        ptrdiff_t colon = str_find_ch(l, ':');
        if (colon <= 0)
            continue;
        Str name = http_trim(str_sub(l, 0, (size_t)colon));
        if (!header_name_ok(name))
            continue;
        buf_puts(&cur, name);
        name_n = name.n;
        buf_puts(&cur, str_sub(l, (size_t)colon + 1, l.n));
    }
    buf_free(&cur);
    return out->n <= MAX_HEADERS;
}

/**
 * Parse a response head: bytes consumed, 0 when more input is needed, -1 when malformed.
 * @param in (Str)
 * @param scan (size_t*)
 * @param out (H1Head*)
 * @return (ptrdiff_t)
 */
ptrdiff_t h1_parse_head(Str in, size_t* scan, H1Head* out) {
    *out        = (H1Head){0};
    size_t skip = 0;
    while (skip < in.n && (in.p[skip] == '\n' ||
                           (in.p[skip] == '\r' && skip + 1 < in.n && in.p[skip + 1] == '\n')))
        skip += in.p[skip] == '\r' ? 2 : 1;
    if (skip > 64)
        return -1;
    if (skip > *scan)
        *scan = skip;
    Str probe = str_sub(in, skip, in.n);
    if (!str_starts(probe, S("HTTP/")) && !(probe.n < 5 && str_starts(S("HTTP/"), probe)) &&
        !(probe.n == 1 && probe.p[0] == '\r'))
        return -1;
    size_t end = head_end(in, scan);
    if (!end)
        return in.n > MAX_HEAD_BYTES ? -1 : 0;
    if (end > MAX_HEAD_BYTES)
        return -1;
    Str h = str_sub(in, skip, end);
    if (looks_split(h))
        return -1;
    if (!parse_status_line(next_line(&h), out) || !parse_fields(h, &out->h)) {
        h1_head_free(out);
        return -1;
    }
    return (ptrdiff_t)end;
}

typedef struct LenScan {
    Str first;
    bool any, bad;
} LenScan;

/**
 * Keep the first Content-Length value and flag any that differs from it.
 * @param ud (void*)
 * @param v (Str)
 * @return (void)
 */
static void len_cb(void* ud, Str v) {
    LenScan* s = ud;
    if (!s->any) {
        s->any   = true;
        s->first = str_own(v);
    } else if (!str_eq(s->first, v))
        s->bad = true;
}

/**
 * Fetch "extract a length": the value, LEN_NONE, or LEN_BAD on conflict or overflow.
 * @param h (const Headers*)
 * @return (i64)
 */
i64 h1_content_length(const Headers* h) {
    LenScan s = {0};
    headers_split(h, S("Content-Length"), len_cb, &s);
    i64 r = LEN_NONE;
    if (s.bad)
        r = LEN_BAD;
    else if (s.any && s.first.n) {
        r = 0;
        for (size_t i = 0; i < s.first.n; i++) {
            if (!ch_digit(s.first.p[i])) {
                r = LEN_NONE;
                break;
            }
            if (r > (INT64_MAX - 9) / 10) {
                r = LEN_BAD;
                break;
            }
            r = r * 10 + (s.first.p[i] - '0');
        }
    }
    str_free(&s.first);
    return r;
}

enum { CH_SIZE, CH_EXT, CH_DATA, CH_DATA_END, CH_TRAILER, CH_DONE };

/**
 * Decode chunked input: 1 with a body slice in out, 0 needs input, 2 finished, -1 malformed.
 * @param c (Chunked*)
 * @param in (Str)
 * @param off (size_t*)
 * @param out (Str*)
 * @return (int)
 */
int chunked_next(Chunked* c, Str in, size_t* off, Str* out) {
    while (*off < in.n || c->st == CH_DONE) {
        char b = c->st == CH_DONE ? 0 : in.p[*off];
        switch (c->st) {
        case CH_SIZE: {
            int d = ch_hex((u8)b);
            if (d >= 0) {
                if (c->left >> 58 || ++c->aux > 32)
                    return -1;
                c->left = c->left << 4 | (u64)d;
                ++*off;
            } else {
                if (!c->aux)
                    return -1;
                c->aux = 0;
                c->st  = CH_EXT;
            }
            break;
        }
        case CH_EXT:
            ++*off;
            if (b == '\n') {
                c->aux = 0;
                c->st  = c->left ? CH_DATA : CH_TRAILER;
            } else if (++c->aux > 16384)
                return -1;
            else if (c->aux == 1 && b != ';' && b != '\r' && b != ' ' && b != '\t')
                return -1;
            break;
        case CH_DATA: {
            size_t n = (size_t)MIN((u64)(in.n - *off), c->left);
            *out     = str_n(in.p + *off, n);
            *off += n;
            c->left -= n;
            if (!c->left)
                c->st = CH_DATA_END;
            return 1;
        }
        case CH_DATA_END:
            ++*off;
            if (b == '\n') {
                c->st  = CH_SIZE;
                c->aux = 0;
            } else if (b != '\r' || c->aux++)
                return -1;
            break;
        case CH_TRAILER:
            ++*off;
            if (b == '\n') {
                if (!(c->aux & 1))
                    c->st = CH_DONE;
                c->aux &= ~(size_t)1;
            } else if (b != '\r') {
                c->aux = (c->aux + 2) | 1;
                if (c->aux > 2 * MAX_HEAD_BYTES)
                    return -1;
            }
            break;
        case CH_DONE:
            return 2;
        }
    }
    return 0;
}

/**
 * Tell whether requests on a connection are for a proxy, which then asks the server.
 * @param c (const Conn*)
 * @return (bool)
 */
static bool by_proxy(const Conn* c) { return c->g->proxy && !tunnel_wanted(c->g); }

/**
 * Write the request head and the first part of the body to the output buffer.
 * @param c (Conn*)
 * @param x (Xfer*)
 * @return (void)
 */
void h1_send(Conn* c, Xfer* x) {
    Buf* o = &c->out;
    buf_puts(o, x->method);
    buf_putc(o, ' ');
    if (by_proxy(c)) {
        buf_puts(o, S("http://"));
        buf_puts(o, x->authority);
    }
    buf_puts(o, x->target);
    buf_puts(o, S(" HTTP/1.1\r\nHost: "));
    buf_puts(o, x->authority);
    if (by_proxy(c))
        proxy_login_put(c, x->method, x->target, o);
    if (!x->ws)
        buf_puts(o, S("\r\nConnection: keep-alive"));
    for (size_t i = 0; i < x->h.n; i++) {
        buf_puts(o, S("\r\n"));
        buf_puts(o, x->h.p[i].name);
        buf_puts(o, S(": "));
        buf_puts(o, x->h.p[i].value);
    }
    buf_puts(o, S("\r\n\r\n"));
    c->scan      = 0;
    c->interim   = 0;
    c->req_sent  = !x->body.n;
    c->keep      = false;
    c->body      = B_HEAD;
    x->head_only = str_eq(x->method, S("HEAD"));
    h1_fill(c);
}

/**
 * Move the next part of the request body to the output buffer when that runs low.
 * @param c (Conn*)
 * @return (void)
 */
void h1_fill(Conn* c) {
    Xfer* x = c->x;
    if (!x || c->req_sent || c->out.n - c->out_off > RBUF)
        return;
    size_t n = MIN(x->body.n - x->body_off, (size_t)4 * RBUF);
    buf_put(&c->out, x->body.p + x->body_off, n);
    x->body_off += n;
    if (x->body_off == x->body.n)
        c->req_sent = true;
    if (x->ops->sent && n)
        x->ops->sent(x);
}

/**
 * Complete the exchange with success; the connection is reused or marked dead.
 * @param c (Conn*)
 * @return (void)
 */
static void finish_ok(Conn* c) {
    Xfer* x    = c->x;
    bool reuse = c->keep && c->req_sent;
    c->body    = B_HEAD;
    c->scan    = 0;
    if (c->login.again) {
        c->login.again = x->got_head = false;
        x->body_off                  = 0;
        h1_send(c, x);
        return;
    }
    if (reuse)
        conn_h1_idle(c);
    else {
        c->x         = NULL;
        c->dead      = true;
        c->net->pump = true;
    }
    x->c = NULL;
    xfer_finish(x, NULL);
}

typedef struct TeScan {
    int n;
    bool chunked_last, unknown;
} TeScan;

/**
 * Count transfer codings and note whether chunked comes last and whether one is unknown.
 * @param ud (void*)
 * @param v (Str)
 * @return (void)
 */
static void te_cb(void* ud, Str v) {
    TeScan* t = ud;
    if (!v.n)
        return;
    t->n++;
    t->chunked_last = str_ieq(v, S("chunked"));
    if (!t->chunked_last && !str_ieq(v, S("identity")))
        t->unknown = true;
}

typedef struct TokScan {
    Str tok;
    bool hit;
} TokScan;

/**
 * Set hit when a list member equals the wanted token.
 * @param ud (void*)
 * @param v (Str)
 * @return (void)
 */
static void tok_cb(void* ud, Str v) {
    TokScan* t = ud;
    if (str_ieq(v, t->tok))
        t->hit = true;
}

/**
 * Tell whether a comma-separated header holds a token, ignoring case.
 * @param h (const Headers*)
 * @param name (Str)
 * @param tok (Str)
 * @return (bool)
 */
static bool has_token(const Headers* h, Str name, Str tok) {
    TokScan t = {tok, false};
    headers_split(h, name, tok_cb, &t);
    return t.hit;
}

/**
 * Send a request again that its proxy has not let through for want of a login: on this connection
 * when what the proxy says has been read, else on a new one.
 * @param c (Conn*) framed for that answer
 * @return (void)
 */
static void send_again(Conn* c) {
    Xfer* x = c->x;
    if (c->keep && c->req_sent && c->g->proxy->scheme != LOGIN_NEGOTIATE) {
        c->login.again = true;
        return;
    }
    if (++c->g->redials > 8) {
        conn_fail(c, NET_PROXY_ASKS);
        return;
    }
    c->x    = NULL;
    x->c    = NULL;
    c->dead = c->net->pump = true;
    xfer_requeue(x);
}

/**
 * Tell the login of a proxy how a request went.
 * @param c (Conn*)
 * @param h (const H1Head*) of the answer
 * @param asks (bool) the proxy wants to know who we are
 * @return (bool) false: the connection has failed for want of that
 */
static bool login_taken(Conn* c, const H1Head* h, bool asks) {
    const char* err = asks ? proxy_login_answer(c, &h->h) : NULL;
    if (err)
        conn_fail(c, err);
    else if (!asks)
        proxy_login_ok(c);
    return !err;
}

/**
 * Act on a response head: settle the body framing and whether the connection can be reused.
 * @param c (Conn*)
 * @param h (H1Head*)
 * @return (void)
 */
static void on_head(Conn* c, H1Head* h) {
    Xfer* x = c->x;
    if (h->status >= 100 && h->status < 200) {
        if (h->status == 101 && x->ws) {
            x->got_head = true;
            x->ops->headers(x, 101, h->reason, &h->h);
            return;
        }
        if (h->status == 101)
            conn_fail(c, "http: unexpected protocol switch");
        else if (++c->interim > 32)
            conn_fail(c, "http: too many interim responses");
        return;
    }
    const bool asks = h->status == 407 && by_proxy(c);
    if (by_proxy(c) && !login_taken(c, h, asks))
        return;
    TeScan te = {0};
    headers_split(&h->h, S("Transfer-Encoding"), te_cb, &te);
    i64 len      = h1_content_length(&h->h);
    bool no_body = x->head_only || h->status == 204 || h->status == 205 || h->status == 304;
    if (te.unknown) {
        conn_fail(c, "http: unsupported transfer coding");
        return;
    }
    if (!te.chunked_last && len == LEN_BAD && !no_body) {
        conn_fail(c, "http: conflicting Content-Length");
        return;
    }
    c->keep = h->major == 1 && h->minor >= 1 ? !has_token(&h->h, S("Connection"), S("close"))
                                             : has_token(&h->h, S("Connection"), S("keep-alive"));
    if (te.chunked_last && len != LEN_NONE)
        c->keep = false;
    if (no_body) {
        c->body      = B_LEN;
        c->body_left = 0;
    } else if (te.chunked_last) {
        c->body = B_CHUNKED;
        c->ch   = (Chunked){0};
    } else if (len >= 0) {
        c->body      = B_LEN;
        c->body_left = len;
    } else {
        c->body = B_EOF;
        c->keep = false;
    }
    if (asks) {
        send_again(c);
        return;
    }
    x->got_head = true;
    alt_learn(c, &h->h);
    x->ops->headers(x, h->status, h->reason, &h->h);
}

/**
 * Parse the received bytes and hand them to the exchange.
 * @param c (Conn*)
 * @return (void)
 */
void h1_input(Conn* c) {
    while (!c->dead && c->proto == P_H1) {
        Xfer* x = c->x;
        Str in  = str_sub(buf_str(&c->in), c->in_off, c->in.n);
        if (!x) {
            if (in.n)
                c->dead = true;
            return;
        }
        if (c->body == B_HEAD) {
            H1Head h;
            ptrdiff_t n = h1_parse_head(in, &c->scan, &h);
            if (n == 0)
                return;
            if (n < 0) {
                x->got_head = true;
                conn_fail(c, "http: malformed response");
                return;
            }
            c->in_off += (size_t)n;
            c->scan = 0;
            on_head(c, &h);
            h1_head_free(&h);
            continue;
        }
        if (x->paused)
            return;
        Str out;
        if (c->body == B_CHUNKED) {
            int r = chunked_next(&c->ch, buf_str(&c->in), &c->in_off, &out);
            if (r < 0) {
                conn_fail(c, "http: malformed chunked encoding");
                return;
            }
            if (r == 0)
                return;
            if (r == 2)
                finish_ok(c);
            else if (!c->login.again)
                x->ops->data(x, out);
            continue;
        }
        if (c->body == B_LEN && !c->body_left) {
            finish_ok(c);
            continue;
        }
        if (!in.n)
            return;
        size_t n = c->body == B_LEN ? (size_t)MIN((i64)in.n, c->body_left) : in.n;
        c->in_off += n;
        if (c->body == B_LEN)
            c->body_left -= (i64)n;
        if (!c->login.again)
            x->ops->data(x, str_n(in.p, n));
    }
}

/**
 * Handle the server closing the connection: a legitimate end of the body, or a failure.
 * @param c (Conn*)
 * @return (void)
 */
void h1_eof(Conn* c) {
    h1_input(c);
    if (c->dead)
        return;
    Str left = str_sub(buf_str(&c->in), c->in_off, c->in.n);
    if (c->x && !c->x->ws && !c->tls && c->body == B_HEAD && !c->interim &&
        str_starts(left, S("HTTP/")) && str_find_ch(left, '\n') > 0) {
        buf_puts(&c->in, S("\r\n\r\n"));
        h1_input(c);
        if (c->dead)
            return;
    }
    if (c->x && c->x->paused)
        return;
    if (c->x && c->body == B_EOF) {
        c->keep = false;
        finish_ok(c);
        return;
    }
    conn_fail(c, c->x && c->x->got_head ? "http: connection closed before the response was complete"
                                        : "http: connection closed without a response");
}
