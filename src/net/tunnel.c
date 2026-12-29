#include "http.h"

#define MALFORMED "proxy: it gave an answer that makes no sense"
#define HUNG_UP "proxy: it ended the connection"
#define ODD_LOGIN "proxy: it wants a kind of login that is not known here"
#define NO_SERVER "connect: the proxy could not reach the server"

enum { SOCKS = 5, NO_LOGIN = 0, LOGIN = 2, NO_METHOD = 0xFF, BY_V4 = 1, BY_NAME = 3, BY_V6 = 4 };

typedef enum { STEP_METHOD, STEP_LOGIN, STEP_SERVER } SocksStep;

enum { ADDR_V4 = 4, ADDR_V6 = 16, HEAD = 4, PORT = 2, NAME_MOST = 255 };

/**
 * Ask a proxy of HTTP for the way.
 * @param c (Conn*)
 * @return (void)
 */
static void ask_http(Conn* c) {
    const Group* g = c->g;
    buf_printf(&c->out, "CONNECT " STR_FMT ":%d HTTP/1.1\r\nHost: " STR_FMT ":%d\r\n",
               STR_ARG(g->host), g->port, STR_ARG(g->host), g->port);
    if (g->proxy->user.n) {
        buf_puts(&c->out, S("Proxy-Authorization: "));
        basic_put(g->proxy->user, g->proxy->password, &c->out);
        buf_puts(&c->out, S("\r\n"));
    }
    buf_puts(&c->out, S("\r\n"));
}

/**
 * Ask a proxy of SOCKS for the way: by name, unless the server has none.
 * @param c (Conn*)
 * @return (void)
 */
static void ask_socks(Conn* c) {
    const Group* g = c->g;
    const Str host = host_bare(g->host);
    OsAddr a;
    buf_put(&c->out, (u8[]){SOCKS, 1, 0}, 3);
    if (host_addr(host, &a)) {
        buf_putc(&c->out, a.v6 ? BY_V6 : BY_V4);
        buf_put(&c->out, a.ip, a.v6 ? ADDR_V6 : ADDR_V4);
    } else {
        buf_put(&c->out, (u8[]){BY_NAME, (u8)host.n}, 2);
        buf_puts(&c->out, host);
    }
    buf_put(&c->out, (u8[]){(u8)(g->port >> 8), (u8)g->port}, PORT);
}

/**
 * Tell whether a connection needs a way through its proxy, and does not just ask it for things.
 * @param g (const Group*)
 * @return (bool)
 */
bool tunnel_wanted(const Group* g) {
    return g->proxy && (g->tls || g->ws || g->proxy->kind == OS_PROXY_SOCKS5);
}

/**
 * Begin once the proxy is reached.
 * @param c (Conn*)
 * @return (void)
 */
void tunnel_begin(Conn* c) {
    c->st = CS_PROXY;
    if (c->g->proxy->kind != OS_PROXY_SOCKS5)
        ask_http(c);
    else if (c->g->proxy->user.n)
        buf_put(&c->out, (u8[]){SOCKS, 2, NO_LOGIN, LOGIN}, 4);
    else
        buf_put(&c->out, (u8[]){SOCKS, 1, NO_LOGIN}, 3);
}

/**
 * Send what waits.
 * @param c (Conn*)
 * @return (bool) false when the proxy is gone
 */
static bool send_out(Conn* c) {
    while (c->out_off < c->out.n && c->wr_ready) {
        const ptrdiff_t r = conn_send(c, c->out.p + c->out_off, c->out.n - c->out_off);
        if (r == -2)
            return false;
        if (r < 0)
            break;
        c->out_off += (size_t)r;
    }
    return true;
}

/**
 * Read until there are so many bytes.
 * @param c (Conn*)
 * @param want (size_t)
 * @return (int) 1: they are here, 0: not yet, -1: the proxy is gone
 */
static int read_to(Conn* c, size_t want) {
    char b[512];
    while (c->in.n < want && c->rd_ready) {
        const ptrdiff_t r = conn_recv(c, b, MIN(want - c->in.n, sizeof b));
        if (r == -1)
            c->rd_ready = false;
        else if (r <= 0)
            return -1;
        else
            buf_put(&c->in, b, (size_t)r);
    }
    return c->in.n >= want;
}

/**
 * Tell what a proxy of HTTP wants that asks who we are.
 * @param h (const Headers*) of its answer
 * @return (const char*)
 */
const char* tunnel_login_error(const Headers* h) {
    const Str name = S("Proxy-Authenticate");
    return headers_get(h, name).p && !basic_wanted(h, name) ? ODD_LOGIN : NET_PROXY_ASKS;
}

/**
 * Tell why a proxy of HTTP does not open the way.
 * @param h (const H1Head*) of its answer
 * @return (const char*)
 */
static const char* http_refusal(const H1Head* h) {
    const int status = h->status;
    return status == 407                                     ? tunnel_login_error(&h->h)
           : status == 502 || status == 503 || status == 504 ? NO_SERVER
                                                             : NET_PROXY_REFUSES;
}

/**
 * Read the answer to CONNECT.
 * @param c (Conn*)
 * @param err (const char**)
 * @return (int) as tunnel_run
 */
static int run_http(Conn* c, const char** err) {
    for (;;) {
        H1Head h;
        const ptrdiff_t n = h1_parse_head(buf_str(&c->in), &c->scan, &h);
        if (!n) {
            const int more = read_to(c, c->in.n + 1);
            *err           = more < 0 ? HUNG_UP : NULL;
            if (more <= 0)
                return more;
            continue;
        }
        *err = n < 0 ? MALFORMED : NULL;
        if (n < 0)
            return -1;
        const int status = h.status;
        const char* why  = http_refusal(&h);
        h1_head_free(&h);
        c->scan = 0;
        c->in.n = 0;
        if (status >= 100 && status < 200 && status != 101 && ++c->interim <= 32)
            continue;
        if (status >= 200 && status < 300)
            return 1;
        *err = why;
        return -1;
    }
}

/**
 * Tell why a proxy of SOCKS does not open the way.
 * @param code (u8) RFC 1928, 6
 * @return (const char*)
 */
static const char* socks_refusal(u8 code) {
    enum { FAILURE = 1, NETWORK = 3, HOST, CONNECTION, TTL };

    return code == FAILURE || (code >= NETWORK && code <= TTL) ? NO_SERVER : NET_PROXY_REFUSES;
}

/**
 * Say who we are to a proxy of SOCKS (RFC 1929).
 * @param c (Conn*)
 * @return (void)
 */
static void login_socks(Conn* c) {
    const Proxy* p = c->g->proxy;
    buf_put(&c->out, (u8[]){1, (u8)p->user.n}, 2);
    buf_puts(&c->out, p->user);
    buf_putc(&c->out, (char)p->password.n);
    buf_puts(&c->out, p->password);
}

/**
 * Take the first answers of a proxy of SOCKS, about who we are, and say the next thing.
 * @param c (Conn*) there are two bytes
 * @return (const char*) why it cannot go on, or NULL
 */
static const char* greet_socks(Conn* c) {
    const Proxy* p = c->g->proxy;
    const u8 *b = (const u8*)c->in.p, first = b[0], second = b[1];
    const bool fits = p->user.n && p->user.n <= NAME_MOST && p->password.n <= NAME_MOST;
    c->in.n = c->out.n = c->out_off = 0;
    if (c->step == STEP_LOGIN) {
        if (second)
            return NET_PROXY_ASKS;
    } else if (first != SOCKS || (second != NO_LOGIN && second != LOGIN && second != NO_METHOD))
        return MALFORMED;
    else if (second == NO_METHOD || (second == LOGIN && !fits))
        return NET_PROXY_ASKS;
    else if (second == LOGIN) {
        c->step = STEP_LOGIN;
        login_socks(c);
        return NULL;
    }
    c->step = STEP_SERVER;
    ask_socks(c);
    return NULL;
}

/**
 * Read the answers of a proxy of SOCKS.
 * @param c (Conn*)
 * @param err (const char**)
 * @return (int) as tunnel_run
 */
static int run_socks(Conn* c, const char** err) {
    int got = 1;
    while (got > 0 && c->step != STEP_SERVER) {
        got  = read_to(c, 2);
        *err = got > 0 ? greet_socks(c) : NULL;
        if (*err)
            return -1;
        if (got > 0 && !send_out(c))
            got = -1;
    }
    if (got > 0)
        got = read_to(c, HEAD + 1);
    if (got > 0) {
        const u8* b       = (const u8*)c->in.p;
        const size_t addr = b[3] == BY_V4 ? ADDR_V4 : b[3] == BY_V6 ? ADDR_V6 : b[4] + 1u;
        if (b[0] != SOCKS || (!b[1] && b[3] != BY_V4 && b[3] != BY_V6 && b[3] != BY_NAME)) {
            *err = MALFORMED;
            return -1;
        }
        if (b[1]) {
            *err = socks_refusal(b[1]);
            return -1;
        }
        got = read_to(c, HEAD + addr + PORT);
    }
    *err = got < 0 ? HUNG_UP : NULL;
    return got;
}

/**
 * Go on with the talk to the proxy.
 * @param c (Conn*)
 * @param err (const char**) why it failed, static
 * @return (int) 1: the way is open, 0: in progress, -1: failed
 */
int tunnel_run(Conn* c, const char** err) {
    if (c->g->host.n > NAME_MOST || !send_out(c)) {
        *err = c->g->host.n > NAME_MOST ? NET_PROXY_REFUSES : HUNG_UP;
        return -1;
    }
    const int r = c->g->proxy->kind == OS_PROXY_SOCKS5 ? run_socks(c, err) : run_http(c, err);
    if (r > 0) {
        c->in.n = c->out.n = c->out_off = 0;
        c->interim                      = 0;
        c->scan                         = 0;
    }
    return r;
}
