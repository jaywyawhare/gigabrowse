#ifndef PROXY_SERVER_H
#define PROXY_SERVER_H
#define OPENSSL_SUPPRESS_DEPRECATED
#include "http_server.h"
#include <errno.h>
#include <openssl/hmac.h>
#include <openssl/md4.h>
#include <poll.h>

typedef enum {
    PROXY_WORKS,
    PROXY_SILENT,
    PROXY_HANGS_UP,
    PROXY_ASKS,
    PROXY_ASKS_ODD,
    PROXY_REFUSES,
    PROXY_NO_SERVER,
    PROXY_TALKS,
    PROXY_DIGEST,
    PROXY_NTLM,
    PROXY_NEGOTIATE
} ProxyMode;

typedef enum { ENDS_LENGTH, ENDS_CHUNKED, ENDS_CLOSE, ENDINGS } ProxyEnding;

typedef struct TestProxy {
    Srv s;
    atomic_int mode, out;
    atomic_int connects, asks, socks;
    atomic_int ending, round, granted, tickets;
    pthread_mutex_t mu;
    char last[300];
    Buf noise;
} TestProxy;

static TestProxy g_proxy;

/**
 * Connect to a server on this computer, whatever its name.
 * @param name (Str) "name:port"
 * @return (int) -1 when there is none
 */
static int proxy_dial(Str name) {
    const ptrdiff_t colon = str_find_ch(str_sub(name, 1, name.n), ':');
    int error, port = 0;
    for (size_t i = (size_t)colon + 2; i < name.n; i++)
        port = port * 10 + (name.p[i] - '0');
    pthread_mutex_lock(&g_proxy.mu);
    snprintf(g_proxy.last, sizeof g_proxy.last, STR_FMT, STR_ARG(name));
    pthread_mutex_unlock(&g_proxy.mu);
    const int fd = os_connect(&(OsAddr){.ip = {127, 0, 0, 1}, .port = (u16)port}, &error);
    if (fd < 0 || !os_sock_wait(fd, true, 2000))
        return -1;
    int e         = 0;
    socklen_t len = sizeof e;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &len);
    if (e) {
        os_sock_close(fd);
        return -1;
    }
    atomic_fetch_add(&g_proxy.out, 1);
    return fd;
}

/**
 * Carry bytes between a client and a server until one of them ends.
 * @param p (Peer*)
 * @param fd (int) closed
 * @param once (bool) also until the client says something
 * @return (bool) the client has said something
 */
static bool proxy_carry(Peer* p, int fd, bool once) {
    static const size_t most = 65536;
    char* b                  = xmalloc(most);
    bool ok = true, more = false;
    while (ok && !more && !atomic_load(&p->s->stop)) {
        struct pollfd w[] = {{.fd = p->fd, .events = POLLIN}, {.fd = fd, .events = POLLIN}};
        poll(w, 2, 50);
        for (int i = 0; i < 2 && ok && !more; i++) {
            if (!w[i].revents)
                continue;
            if (!i && once) {
                more = true;
                break;
            }
            const ptrdiff_t n = i ? os_recv(fd, b, most) : peer_read(p, b, most);
            if (n < 0 && os_net_error() == EAGAIN)
                continue;
            ok = n > 0;
            if (ok && i)
                ok = peer_write(p, str_n(b, (size_t)n));
            for (ptrdiff_t at = 0; ok && !i && at < n;) {
                const ptrdiff_t r = os_send(fd, b + at, (size_t)(n - at));
                if (r > 0)
                    at += r;
                else
                    ok = os_net_error() == EAGAIN && os_sock_wait(fd, true, 1000);
            }
        }
    }
    free(b);
    os_sock_close(fd);
    return more;
}

/**
 * Do what the proxy does instead of working.
 * @param p (Peer*)
 * @return (bool) false: it works
 */
static bool proxy_misbehaves(Peer* p) {
    const int mode = atomic_load(&g_proxy.mode);
    char junk[256];
    if (mode == PROXY_TALKS)
        peer_write(p, buf_str(&g_proxy.noise));
    while (mode == PROXY_SILENT && atomic_load(&g_proxy.mode) == PROXY_SILENT &&
           !atomic_load(&p->s->stop) &&
           (!os_sock_wait(p->fd, false, 20) || peer_read(p, junk, sizeof junk) > 0)) {
    }
    return mode == PROXY_TALKS || mode == PROXY_SILENT || mode == PROXY_HANGS_UP;
}

/**
 * Read so many bytes.
 * @param p (Peer*)
 * @param b (u8*)
 * @param n (size_t)
 * @return (bool)
 */
static bool proxy_read(Peer* p, u8* b, size_t n) {
    for (size_t at = 0; at < n;) {
        const ptrdiff_t r = peer_read(p, b + at, n - at);
        if (r <= 0)
            return false;
        at += (size_t)r;
    }
    return true;
}

/**
 * Agree with a client of SOCKS on who it is.
 * @param p (Peer*)
 * @param mode (int)
 * @return (bool)
 */
static bool proxy_greet(Peer* p, int mode) {
    u8 b[300] = {0}, who[256] = {0}, word[256] = {0};
    if (!proxy_read(p, b, 2) || !proxy_read(p, b + 2, b[1]))
        return false;
    SCHECK(b[0] == 5 && b[2] == 0 && (b[1] == 1 || (b[1] == 2 && b[3] == 2)));
    if (mode != PROXY_ASKS && mode != PROXY_ASKS_ODD)
        return peer_write(p, str_n("\5\0", 2));
    if (mode == PROXY_ASKS_ODD || b[1] != 2) {
        peer_write(p, S("\5\xff"));
        return false;
    }
    peer_write(p, S("\5\2"));
    if (!proxy_read(p, b, 2) || !proxy_read(p, who, b[1]) || !proxy_read(p, b + 1, 1) ||
        !proxy_read(p, word, b[1]))
        return false;
    SCHECK(b[0] == 1);
    const bool ok = !strcmp((char*)who, "me") && !strcmp((char*)word, "a b:c");
    return peer_write(p, ok ? str_n("\1\0", 2) : S("\1\1")) && ok;
}

/**
 * Be a proxy of SOCKS.
 * @param p (Peer*)
 * @return (void)
 */
static void proxy_socks(Peer* p) {
    const int mode = atomic_load(&g_proxy.mode);
    u8 b[600];
    Buf name = {0};
    if (!proxy_greet(p, mode) || !proxy_read(p, b, 5))
        return;
    SCHECK(b[0] == 5 && b[1] == 1 && !b[2]);
    const size_t len = b[3] == 3 ? b[4] + 1u : b[3] == 1 ? 4 : 16;
    if (!proxy_read(p, b + 5, len + 1))
        return;
    if (b[3] == 3)
        buf_put(&name, b + 5, b[4]);
    else if (b[3] == 1)
        buf_printf(&name, "%d.%d.%d.%d", b[4], b[5], b[6], b[7]);
    else
        buf_puts(&name, S("[v6]"));
    buf_printf(&name, ":%d", b[4 + len] << 8 | b[5 + len]);
    atomic_fetch_add(&g_proxy.socks, 1);
    const int fd = mode == PROXY_WORKS || mode == PROXY_ASKS ? proxy_dial(buf_str(&name)) : -1;
    buf_free(&name);
    const u8 code = mode == PROXY_REFUSES ? 2 : fd < 0 ? 4 : 0;

    const u8 said[] = {5, code, 0, 3, 2, 'a', 'b', 0, 80};
    for (size_t i = 0; i < sizeof said; i++)
        peer_write(p, str_n((const char*)&said[i], 1));
    if (fd >= 0)
        proxy_carry(p, fd, false);
}

/**
 * Ask a server for what a client wants of it, and carry the answer.
 * @param p (Peer*)
 * @param r (const SReq*)
 * @return (bool) the client wants more
 */
static bool proxy_ask(Peer* p, const SReq* r) {
    const Str rest        = str_sub(r->path, 7, r->path.n);
    const ptrdiff_t slash = str_find_ch(rest, '/');
    const Str whole       = buf_str(&r->in);
    Buf name = {0}, o = {0};
    SCHECK(str_starts(r->path, S("http://")) && slash > 0);
    buf_puts(&name, str_sub(rest, 0, (size_t)slash));
    SCHECK(str_eq(headers_get(&r->h.h, S("Host")), buf_str(&name)));
    if (str_find_ch(buf_str(&name), ':') < 0)
        buf_puts(&name, S(":80"));
    atomic_fetch_add(&g_proxy.asks, 1);
    buf_puts(&o, r->method);
    buf_putc(&o, ' ');
    buf_puts(&o, str_sub(whole, r->method.n + 1 + 7 + (size_t)slash, whole.n));
    const int fd = atomic_load(&g_proxy.mode) != PROXY_NO_SERVER ? proxy_dial(buf_str(&name)) : -1;
    bool more    = false;
    if (fd < 0)
        peer_write(p, S("HTTP/1.1 502 No\r\nContent-Length: 5\r\nConnection: close\r\n\r\nproxy"));
    else {
        os_send(fd, o.p, o.n);
        more = proxy_carry(p, fd, true);
    }
    buf_free(&name);
    buf_free(&o);
    return more;
}

/**
 * Hash a text and write it in hex.
 * @param md (const EVP_MD*)
 * @param text (const char*)
 * @param out (char*) room for 65
 * @return (void)
 */
static void proxy_hex(const EVP_MD* md, const char* text, char* out) {
    u8 sum[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    EVP_Digest(text, strlen(text), sum, &n, md, NULL);
    for (unsigned i = 0; i < n; i++)
        snprintf(out + 2 * i, 3, "%02x", sum[i]);
}

/**
 * Find what a Digest login says under a name.
 * @param login (Str)
 * @param name (const char*) with its = and any quote
 * @param out (char*) room for 128
 * @return (void)
 */
static void proxy_field(Str login, const char* name, char* out) {
    char z[1024];
    snprintf(z, sizeof z, STR_FMT, STR_ARG(login));
    const char* at = strstr(z, name);
    at             = at ? at + strlen(name) : "";
    snprintf(out, 128, "%.*s", (int)strcspn(at, "\","), at);
}

/**
 * Check a Digest login as a server does.
 * @param login (Str)
 * @param method (Str)
 * @param uri (Str)
 * @return (bool)
 */
static bool proxy_digest_right(Str login, Str method, Str uri) {
    char nonce[128], nc[128], cnonce[128], said[128], signed_uri[128], alg[128];
    char one[65], two[65], want[65], z[600];
    proxy_field(login, " nonce=\"", nonce);
    proxy_field(login, " nc=", nc);
    proxy_field(login, " cnonce=\"", cnonce);
    proxy_field(login, " response=\"", said);
    proxy_field(login, " uri=\"", signed_uri);
    proxy_field(login, " algorithm=", alg);
    if (!str_starts(login, S("Digest username=\"me\"")) || strcmp(alg, "SHA-256") ||
        !str_eq(str_c(signed_uri), uri))
        return false;
    proxy_hex(EVP_sha256(), "me:p:a b:c", one);
    snprintf(z, sizeof z, STR_FMT ":%s", STR_ARG(method), signed_uri);
    proxy_hex(EVP_sha256(), z, two);
    snprintf(z, sizeof z, "%s:%s:%s:%s:auth:%s", one, nonce, nc, cnonce, two);
    proxy_hex(EVP_sha256(), z, want);
    return !strcmp(want, said);
}

/**
 * Check the last message of an NTLM login as a server does (MS-NLMP, 3.3.2).
 * @param m (const u8*) the message
 * @param n (size_t)
 * @return (bool)
 */
static bool proxy_ntlm_right(const u8* m, size_t n) {
    static const u8 wide[] = "a\0 \0b\0:\0c", who[] = "M\0E\0";
    u8 nt[16], key[16], sum[16], all[600];
    const size_t len = n > 64 ? (size_t)(m[20] | m[21] << 8) : 0,
                 at  = n > 64 ? (size_t)(m[24] | m[25] << 8) : 0;
    if (len < 16 || at + len > n || len > sizeof all - 8)
        return false;
    MD4(wide, sizeof wide, nt);
    HMAC(EVP_md5(), nt, 16, who, 4, key, NULL);
    memcpy(all, "12345678", 8);
    memcpy(all + 8, m + at + 16, len - 16);
    HMAC(EVP_md5(), key, 16, all, len - 8, sum, NULL);
    return !memcmp(sum, m + at, 16);
}

/**
 * Judge the login of a request to a proxy that wants more than Basic.
 * @param mode (int)
 * @param r (const SReq*)
 * @param known (bool*) set once the connection is the user's, for NTLM and Negotiate
 * @param said (Buf*) gets the challenge when the request is not let through
 * @return (void)
 */
static void proxy_judge(int mode, const SReq* r, bool* known, Buf* said) {
    static const char type2[] = "NTLMSSP\0\2\0\0\0\0\0\0\0\x30\0\0\0\1\2\x88\0"
                                "12345678\0\0\0\0\0\0\0\0\4\0\4\0\x30\0\0\0\0\0\0\0";
    const Str login           = headers_get(&r->h.h, S("Proxy-Authorization"));
    const bool open           = str_eq(r->method, S("CONNECT"));
    const Str line            = str_sub(buf_str(&r->in), r->method.n + 1, r->in.n);
    Str uri                   = str_sub(line, 0, (size_t)str_find_ch(line, ' '));
    if (!open) {
        const Str rest = str_sub(uri, 7, uri.n);
        uri            = str_sub(rest, (size_t)str_find_ch(rest, '/'), rest.n);
    }
    u8 m[1024] = {0};
    size_t n   = 0;
    if (str_starts(login, S("NTLM ")) && login.n < 1300)
        n = (size_t)MAX(EVP_DecodeBlock(m, (const u8*)login.p + 5, (int)login.n - 5), 0);
    char offer[600] = "";
    if (mode == PROXY_DIGEST) {
        const int round = atomic_load(&g_proxy.round);
        char nonce[128], now[32];
        proxy_field(login, " nonce=\"", nonce);
        snprintf(now, sizeof now, "nonce%d", round);
        const bool right = login.n && proxy_digest_right(login, r->method, uri);
        *known           = right && !strcmp(nonce, now);
        snprintf(offer, sizeof offer,
                 "Proxy-Authenticate: Digest realm=\"p\", nonce=\"%s\", qop=\"auth\"\r\n"
                 "Proxy-Authenticate: Digest realm=\"p\", nonce=\"%s\", qop=\"auth\", "
                 "algorithm=SHA-256%s\r\nProxy-Authenticate: Basic realm=\"p\"\r\n",
                 now, now, right && !*known ? ", stale=true" : "");
    } else if (mode == PROXY_NTLM && n > 12 && m[8] == 1) {
        Buf b = {0};
        buf_reserve(&b, sizeof type2 * 2);
        EVP_EncodeBlock((u8*)b.p, (const u8*)type2, 52);
        snprintf(offer, sizeof offer, "Proxy-Authenticate: NTLM %s\r\n", b.p);
        buf_free(&b);
    } else if (mode == PROXY_NTLM) {
        *known |= n > 64 && m[8] == 3 && proxy_ntlm_right(m, n);
        snprintf(offer, sizeof offer,
                 "Proxy-Authenticate: NTLM\r\nProxy-Authenticate: Basic realm=\"p\"\r\n");
    } else {
        *known |= str_eq(login, S("Negotiate dGlja2V0"));
        atomic_fetch_add(&g_proxy.tickets, str_starts(login, S("Negotiate ")));
        snprintf(offer, sizeof offer,
                 "Proxy-Authenticate: Negotiate\r\nProxy-Authenticate: Basic realm=\"p\"\r\n");
        *known |= str_eq(login, S("Basic bWU6YSBiOmM="));
    }
    if (*known) {
        atomic_fetch_add(&g_proxy.granted, 1);
        return;
    }
    const int ending = atomic_load(&g_proxy.ending);
    buf_printf(said, "HTTP/1.1 407 Who\r\n%s", offer);
    buf_puts(said, ending == ENDS_CHUNKED ? S("Transfer-Encoding: chunked\r\n\r\n3\r\nwho\r\n"
                                              "0\r\n\r\n")
                   : ending == ENDS_CLOSE && !(mode == PROXY_NTLM && n > 12 && m[8] == 1)
                       ? S("Connection: close\r\n\r\nwho")
                       : S("Content-Length: 3\r\n\r\nwho"));
}

/**
 * Be a proxy.
 * @param p (Peer*)
 * @return (void)
 */
static void proxy_serve(Peer* p) {
    Buf carry = {0};
    SReq r;
    char first;
    if (proxy_misbehaves(p))
        return;
    if (!p->ssl && recv(p->fd, &first, 1, MSG_PEEK) == 1 && first == 5) {
        proxy_socks(p);
        return;
    }
    bool mine = false;
    for (bool on = true; on && peer_request(p, &r, &carry);) {
        const int mode    = atomic_load(&g_proxy.mode);
        const bool open   = str_eq(r.method, S("CONNECT"));
        const char* said  = NULL;
        on                = false;
        const Str login   = headers_get(&r.h.h, S("Proxy-Authorization"));
        const bool known  = str_eq(login, S("Basic bWU6YSBiOmM="));
        const bool strong = mode >= PROXY_DIGEST;
        Buf asks          = {0};
        SCHECK(mode == PROXY_ASKS || strong || !login.n || known);
        if (strong)
            proxy_judge(mode, &r, &mine, &asks);
        if (mode == PROXY_DIGEST)
            mine = false;
        if (asks.n) {
            on = atomic_load(&g_proxy.ending) != ENDS_CLOSE ||
                 str_find(buf_str(&asks), S("Content-Length: 3")) >= 0;
            peer_write(p, buf_str(&asks));
        } else if (mode == PROXY_ASKS && !known)
            said = "HTTP/1.1 407 Who\r\nProxy-Authenticate: Basic realm=\"p\"\r\nContent-Length: "
                   "0\r\n\r\n";
        else if (mode == PROXY_ASKS_ODD)
            said = "HTTP/1.1 407 Who\r\nProxy-Authenticate: Digest realm=\"basic\"\r\n"
                   "Content-Length: 0\r\n\r\n";
        else if (mode == PROXY_REFUSES)
            said = "HTTP/1.1 403 No\r\nContent-Length: 0\r\n\r\n";
        else if (open) {
            atomic_fetch_add(&g_proxy.connects, 1);
            SCHECK(r.h.h.n == 1u + (login.n > 0) && str_eq(headers_get(&r.h.h, S("Host")), r.path));
            const int fd = mode != PROXY_NO_SERVER ? proxy_dial(r.path) : -1;
            if (fd >= 0) {
                peer_write(p, S("HTTP/1.1 100 Wait\r\n\r\n"));
                peer_write(p, S("HTTP/1.1 200 Go\r\nVia: a test\r\n\r\n"));
                proxy_carry(p, fd, false);
            } else
                said = "HTTP/1.1 503 None\r\nContent-Length: 4\r\n\r\nnone";
        } else
            on = proxy_ask(p, &r);
        if (said)
            peer_write(p, str_c(said));
        buf_free(&asks);
        sreq_free(&r);
    }
    buf_free(&carry);
}

/**
 * Start the proxy.
 * @return (void)
 */
static void proxy_start(void) {
    pthread_mutex_init(&g_proxy.mu, NULL);
    srv_start(&g_proxy.s, proxy_serve, NULL);
}

/**
 * Return the server that was asked for last.
 * @return (Str) valid until the next call
 */
static Str proxy_last(void) {
    static char z[300];
    pthread_mutex_lock(&g_proxy.mu);
    snprintf(z, sizeof z, "%s", g_proxy.last);
    pthread_mutex_unlock(&g_proxy.mu);
    return str_c(z);
}
#endif
