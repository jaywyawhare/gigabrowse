#include "http.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>

enum { BAD_MS = 300 * 1000 };

typedef enum { USE_SYSTEM, USE_NONE, USE_OWN } ProxyUse;

struct NetGate {
    atomic_int refs, use;
};

typedef struct {
    Str like;
    int port;
    bool plain, tls;
} Past;

static struct {
    bool set;
    char how[512], login[2048];
} g_start;

static char g_pretend[1024];

/**
 * Take the system to want something, whatever it says: a test must not change its settings.
 * @param what (Str) "unknown": a proxy that cannot be found out; the address of a script; or empty
 * @return (void)
 */
void net_system_pretend(Str what) { snprintf(g_pretend, sizeof g_pretend, STR_FMT, STR_ARG(what)); }

/**
 * Find the proxy that the system wants for a host.
 * @param tls (bool)
 * @param host (const char*) as os_proxy takes it
 * @param out (OsProxy*)
 * @return (void)
 */
void net_system_proxy(bool tls, const char* host, OsProxy* out) {
    if (!g_pretend[0]) {
        os_proxy(tls, host, out);
        return;
    }
    *out = (OsProxy){.script = true};
    if (strcmp(g_pretend, "unknown") != 0)
        memcpy(out->url, g_pretend, sizeof out->url);
}

/**
 * Read the address of a proxy: "http://host:port", "https://host:port" (TLS to the proxy),
 * "socks5://host:port", or without a scheme, which is http.
 * @param text (Str)
 * @param p (Proxy*) gets kind, host and port; the host is malloc'd
 * @return (bool)
 */
bool proxy_parse(Str text, Proxy* p) {
    static const struct {
        const char* scheme;
        u8 kind;
        int port;
    } kinds[] = {{"http", OS_PROXY_HTTP, 80},
                 {"https", OS_PROXY_HTTPS, 443},
                 {"socks5", OS_PROXY_SOCKS5, 1080},
                 {"socks5h", OS_PROXY_SOCKS5, 1080},
                 {"socks", OS_PROXY_SOCKS5, 1080}};

    const ptrdiff_t at = str_find(text, S("://"));
    const Str scheme   = at < 0 ? S("http") : str_sub(text, 0, (size_t)at);
    Buf b              = {0};
    Url u;
    size_t k = 0;
    while (k < ARRAY_LEN(kinds) && !str_ieq(scheme, str_c(kinds[k].scheme)))
        k++;
    buf_puts(&b, S("ftp://"));
    buf_puts(&b, at < 0 ? text : str_sub(text, (size_t)at + 3, text.n));
    bool ok = k < ARRAY_LEN(kinds) && url_parse(buf_str(&b), NULL, &u);
    if (ok) {
        ok = u.host.n && u.host.n < 254 && u.path.n <= 1 && !u.has_query && !u.has_fragment &&
             !u.username.n && !u.password.n;
        if (ok)
            *p = (Proxy){.kind = kinds[k].kind,
                         .host = str_own(u.host),
                         .port = u.port >= 0                ? u.port
                                 : str_ends(text, S(":21")) ? 21
                                                            : kinds[k].port};
        url_free(&u);
    }
    buf_free(&b);
    return ok;
}

/**
 * Tell whether a text is the address of a proxy that can be used.
 * @param text (Str)
 * @return (bool)
 */
bool net_proxy_ok(Str text) {
    Proxy p;
    if (!proxy_parse(text, &p))
        return false;
    str_free(&p.host);
    return true;
}

/**
 * Choose what every Net uses from the start that is made from now on.
 * @param how (Str) as in net_set_proxy
 * @param login (Str) "name:password", or empty
 * @return (void)
 */
void net_proxy_start(Str how, Str login) {
    g_start.set = true;
    snprintf(g_start.login, sizeof g_start.login, STR_FMT, STR_ARG(login));
    snprintf(g_start.how, sizeof g_start.how, STR_FMT, STR_ARG(how));
}

/**
 * Choose what requests go through from now on.
 * @param n (Net*)
 * @param how (Str) empty: as the system does; "direct": nothing; else the address of a proxy
 * @return (void)
 */
void net_set_proxy(Net* n, Str how) {
    Buf b = {0};
    buf_puts(&b, how);
    atomic_store(&n->gate->use, !how.n                     ? USE_SYSTEM
                                : str_eq(how, S("direct")) ? USE_NONE
                                                           : USE_OWN);
    post_cmd(n, (Cmd){.type = CMD_PROXY, .data = b});
}

/**
 * Take the next entry of a list of hosts.
 * @param list (Str*) gets what is behind it
 * @return (Str) may be empty
 */
static Str next_past(Str* list) {
    size_t k = 0;
    while (k < list->n && list->p[k] != ',' && list->p[k] != ';')
        k++;
    const Str one = str_trim(str_sub(*list, 0, k));
    *list         = str_sub(*list, MIN(k + 1, list->n), list->n);
    return one;
}

/**
 * Read an entry of such a list.
 * @param one (Str) a name with * in it, perhaps with http:// or https:// and a port
 * @param p (Past*)
 * @return (bool) false when it cannot be kept to
 */
static bool read_past(Str one, Past* p) {
    *p = (Past){.plain = true, .tls = true};
    if (str_istarts(one, S("http://"))) {
        p->tls = false;
        one    = str_sub(one, 7, one.n);
    } else if (str_istarts(one, S("https://"))) {
        p->plain = false;
        one      = str_sub(one, 8, one.n);
    }
    const ptrdiff_t colon = str_find_ch(one, ':');
    p->like               = colon < 0 ? one : str_sub(one, 0, (size_t)colon);
    if (colon >= 0) {
        const Str port = str_sub(one, (size_t)colon + 1, one.n);
        if (!port.n || port.n > 5)
            return false;
        for (size_t i = 0; i < port.n; i++) {
            if (!ch_digit(port.p[i]))
                return false;
            p->port = p->port * 10 + port.p[i] - '0';
        }
        if (!p->port || p->port > 65535)
            return false;
    }
    for (size_t i = 0; i < p->like.n; i++) {
        const char c = p->like.p[i];
        if (!ch_alpha(c) && !ch_digit(c) && c != '-' && c != '_' && c != '.' && c != '*')
            return false;
    }
    return p->like.n > 0;
}

/**
 * Tell whether a list has only entries that can be kept to.
 * @param list (Str) see net_set_proxy_past
 * @return (bool)
 */
static bool past_ok(Str list) {
    while (list.n) {
        const Str one = next_past(&list);
        Past p;
        if (one.n && !str_eq(one, S("<local>")) && !str_eq(one, S("<-loopback>")) &&
            !read_past(one, &p))
            return false;
    }
    return true;
}

/**
 * Tell whether a host goes past the proxy that was chosen.
 * @param n (Net*)
 * @param tls (bool)
 * @param host (Str)
 * @param port (int) 0: whether it does with every scheme and port
 * @return (bool)
 */
static bool goes_past(Net* n, bool tls, Str host, int port) {
    bool past = false;
    if (host.n && host.p[host.n - 1] == '.')
        host.n--;
    pthread_mutex_lock(&n->mu);
    Str list = buf_str(&n->proxy_past);
    while (list.n && !past) {
        const Str one = next_past(&list);
        Past p;
        if (str_eq(one, S("<local>")))
            past = str_find_ch(host, '.') < 0 && str_find_ch(host, ':') < 0;
        else if (!read_past(one, &p) || (p.port && p.port != port) ||
                 !(port ? (tls ? p.tls : p.plain) : p.tls && p.plain))
            continue;
        else if (p.like.p[0] == '.')
            past = host.n > p.like.n &&
                   str_fits(str_sub(host, host.n - p.like.n, host.n), p.like, true);
        else
            past = str_fits(host, p.like, true);
    }
    pthread_mutex_unlock(&n->mu);
    return past;
}

/**
 * Choose which hosts go past the proxy that is chosen next.
 * @param n (Net*)
 * @param list (Str)
 * @return (bool) false: it cannot be kept to, and nothing was changed
 */
bool net_set_proxy_past(Net* n, Str list) {
    if (!past_ok(list))
        return false;
    pthread_mutex_lock(&n->mu);
    n->proxy_past.n = 0;
    buf_puts(&n->proxy_past, list);
    pthread_mutex_unlock(&n->mu);
    return true;
}

/**
 * Say what a proxy is told that asks who we are.
 * @param n (Net*)
 * @param address (Str) of the proxy
 * @param user (Str)
 * @param password (Str)
 * @return (void)
 */
void net_proxy_login(Net* n, Str address, Str user, Str password) {
    Buf b = {0};
    if (str_find_ch(address, '\n') >= 0 || str_find_ch(user, '\n') >= 0)
        return;
    buf_reserve(&b, address.n + user.n + password.n + 3);
    buf_printf(&b, STR_FMT "\n" STR_FMT "\n", STR_ARG(address), STR_ARG(user));
    buf_puts(&b, password);
    post_cmd(n, (Cmd){.type = CMD_PROXY_LOGIN, .data = b});
}

/**
 * Tell whether a request has failed for want of a login since this was asked last.
 * @param n (Net*)
 * @param address (Buf*) gets that of the proxy
 * @return (bool)
 */
bool net_proxy_asks(Net* n, Buf* address) {
    pthread_mutex_lock(&n->mu);
    const bool asks = n->proxy_asks.n > 0;
    buf_puts(address, buf_str(&n->proxy_asks));
    n->proxy_asks.n = 0;
    pthread_mutex_unlock(&n->mu);
    return asks;
}

/**
 * Return what tells whether connections may go past a Net.
 * @param n (Net*)
 * @return (NetGate*) for net_gate_drop; it may outlive the Net
 */
NetGate* net_gate(Net* n) { return net_gate_share(n->gate); }

/**
 * Take another reference to a gate.
 * @param g (NetGate*) or NULL
 * @return (NetGate*) g
 */
NetGate* net_gate_share(NetGate* g) {
    if (g)
        atomic_fetch_add(&g->refs, 1);
    return g;
}

/**
 * Tell whether the system wants a proxy, be it one that is not known.
 * @param p (const OsProxy*)
 * @return (bool)
 */
static bool names_one(const OsProxy* p) { return p->kind || p->script; }

/**
 * Tell whether there is a proxy, so that nothing may connect by itself.
 * @param g (const NetGate*) or NULL
 * @return (bool)
 */
bool net_gate_shut(const NetGate* g) {
    const int use = g ? atomic_load(&g->use) : USE_NONE;
    OsProxy web = {0}, tls = {0};
    if (use != USE_SYSTEM)
        return use == USE_OWN;
    net_system_proxy(true, "", &tls);
    net_system_proxy(false, "", &web);
    return names_one(&tls) || names_one(&web);
}

/**
 * Ask the system which proxy a host is reached through.
 * @param tls (bool)
 * @param host (Str) of a parsed URL
 * @param out (OsProxy*)
 * @return (void)
 */
static void ask_system(bool tls, Str host, OsProxy* out) {
    char name[256];
    host = host_bare(host);
    snprintf(name, sizeof name, STR_FMT, STR_ARG(host));
    net_system_proxy(tls, name, out);
}

/**
 * Tell whether a name is the proxy's to look up, so that the system must not be asked for it.
 * @param n (Net*)
 * @param host (Str)
 * @return (bool)
 */
bool proxy_has_names(Net* n, Str host) {
    const int use = atomic_load(&n->gate->use);
    OsProxy web, tls;
    if (use == USE_NONE || net_host_near(n, host) == NEAR_COMPUTER)
        return false;
    ask_system(false, host, &web);
    ask_system(true, host, &tls);
    return use == USE_OWN ? !goes_past(n, false, host, 0) : names_one(&web) || names_one(&tls);
}

/**
 * Let go of a gate.
 * @param g (NetGate*)
 * @return (void)
 */
void net_gate_drop(NetGate* g) {
    if (g && atomic_fetch_sub(&g->refs, 1) == 1)
        free(g);
}

/**
 * Return the entry for a proxy, which stays there until the Net is gone.
 * @param n (Net*)
 * @param p (const Proxy*) kind, host and port
 * @return (Proxy*)
 */
Proxy* proxy_entry(Net* n, const Proxy* p) {
    Proxy* e = n->proxies;
    while (e && !(e->kind == p->kind && e->port == p->port && str_eq(e->host, p->host)))
        e = e->next;
    if (e)
        return e;
    e          = xmalloc(sizeof *e);
    *e         = (Proxy){.next   = n->proxies,
                         .number = n->proxies ? n->proxies->number + 1 : 1,
                         .kind   = p->kind,
                         .port   = p->port,
                         .host   = str_own(p->host)};
    n->proxies = e;
    return e;
}

/**
 * Overwrite and free a secret.
 * @param s (Str*)
 * @return (void)
 */
static void secret_drop(Str* s) {
    if (s->n)
        OPENSSL_cleanse((char*)s->p, s->n);
    str_free(s);
}

/**
 * Keep the login for a proxy, and tell it to the process that connects.
 * @param n (Net*)
 * @param p (Proxy*)
 * @param user (Str)
 * @param password (Str)
 * @return (void)
 */
void proxy_login(Net* n, Proxy* p, Str user, Str password) {
    secret_drop(&p->user);
    secret_drop(&p->password);
    p->no_gss = false;
    if (user.n > PROXY_LOGIN_MOST || password.n > PROXY_LOGIN_MOST)
        return;
    p->user     = str_own(user);
    p->password = str_own(password);
    if (n->wire)
        netwire_proxy_login(n, p);
}

/**
 * Take over a login.
 * @param n (Net*)
 * @param text (Str) address, name and password, with line feeds between
 * @return (void)
 */
void proxy_login_text(Net* n, Str text) {
    const size_t a = (size_t)str_find_ch(text, '\n');
    const Str rest = str_sub(text, a + 1, text.n);
    const size_t b = (size_t)str_find_ch(rest, '\n');
    Proxy p;
    if (!proxy_parse(str_sub(text, 0, a), &p))
        return;
    proxy_login(n, proxy_entry(n, &p), str_sub(rest, 0, b), str_sub(rest, b + 1, rest.n));
    str_free(&p.host);
}

/**
 * Tell whether a challenge offers the Basic scheme.
 * @param h (const Headers*)
 * @param name (Str) WWW-Authenticate or Proxy-Authenticate
 * @return (bool)
 */
bool basic_wanted(const Headers* h, Str name) {
    for (size_t i = 0; i < h->n; i++)
        if (str_ieq(h->p[i].name, name)) {
            Str v = h->p[i].value;
            for (size_t k = 0; k + 5 <= v.n; k++)
                if ((!k || v.p[k - 1] == ' ' || v.p[k - 1] == ',') &&
                    str_ieq(str_sub(v, k, k + 5), S("basic")))
                    return true;
        }
    return false;
}

/**
 * Append what says over HTTP who we are (RFC 7617), and overwrite the copy that takes.
 * @param user (Str)
 * @param password (Str)
 * @param out (Buf*)
 * @return (void)
 */
void basic_put(Str user, Str password, Buf* out) {
    Buf both = {0};
    buf_reserve(&both, user.n + password.n + 2);
    buf_puts(&both, user);
    buf_putc(&both, ':');
    buf_puts(&both, password);
    buf_puts(out, S("Basic "));
    buf_reserve(out, (both.n + 2) / 3 * 4 + 1);
    out->n += (size_t)EVP_EncodeBlock((u8*)out->p + out->n, (const u8*)both.p, (int)both.n);
    OPENSSL_cleanse(both.p, both.n);
    buf_free(&both);
}

/**
 * Append the address of a proxy, as net_proxy_login takes it.
 * @param p (const Proxy*)
 * @param out (Buf*)
 * @return (void)
 */
void proxy_address(const Proxy* p, Buf* out) {
    buf_printf(out, "%s://" STR_FMT ":%d",
               p->kind == OS_PROXY_HTTP    ? "http"
               : p->kind == OS_PROXY_HTTPS ? "https"
                                           : "socks5",
               STR_ARG(p->host), p->port);
}

/**
 * Note that a proxy wants to know who we are.
 * @param n (Net*)
 * @param p (const Proxy*)
 * @return (void)
 */
void proxy_asked(Net* n, const Proxy* p) {
    pthread_mutex_lock(&n->mu);
    n->proxy_asks.n = 0;
    proxy_address(p, &n->proxy_asks);
    pthread_mutex_unlock(&n->mu);
}

/**
 * Find the way to a server.
 * @param n (Net*) that decides, so not in the process that only connects
 * @param tls (bool)
 * @param host (Str) of a parsed URL
 * @param port (int)
 * @param out (const Proxy**) for WAY_PROXY
 * @return (NetWay)
 */
static NetWay way_to(Net* n, bool tls, Str host, int port, const Proxy** out) {
    OsProxy found;
    if (n->proxy_use == USE_NONE || net_host_near(n, host) == NEAR_COMPUTER)
        return WAY_DIRECT;
    if (n->proxy_use == USE_OWN) {
        *out = n->own_proxy;
        return goes_past(n, tls, host, port) ? WAY_DIRECT : WAY_PROXY;
    }
    ask_system(tls, host, &found);
    NetWay way = found.pending ? WAY_WAITS : found.script ? WAY_UNKNOWN : WAY_DIRECT;
    if (found.script && found.url[0])
        way = find_way(n, str_c(found.url), tls, host, port, out);
    if (!found.kind || (way != WAY_UNKNOWN && found.script))
        return way;
    *out = proxy_entry(
        n, &(Proxy){.kind = (u8)found.kind, .host = str_c(found.host), .port = found.port});
    return WAY_PROXY;
}

/**
 * Tell whether it is still being found out which way leads to a server.
 * @param n (Net*) that decides
 * @param tls (bool)
 * @param host (Str) of a parsed URL
 * @param port (int)
 * @return (bool)
 */
bool proxy_waits(Net* n, bool tls, Str host, int port) {
    const Proxy* p = NULL;
    return way_to(n, tls, host, port, &p) == WAY_WAITS;
}

/**
 * Tell whether the way to a host is, or may turn out to be, for a script to say.
 * @param n (Net*) that decides
 * @param tls (bool)
 * @param host (Str)
 * @return (bool)
 */
bool proxy_scripted(Net* n, bool tls, Str host) {
    OsProxy found;
    if (n->proxy_use != USE_SYSTEM)
        return false;
    ask_system(tls, host, &found);
    return found.pending || found.script;
}

/**
 * Tell whether an exchange has ended because its proxy cannot be reached.
 * @param x (const Xfer*)
 * @param err (const char*) or NULL
 * @return (bool)
 */
bool proxy_gone(const Xfer* x, const char* err) {
    static const char* const gone[] = {NET_PROXY_GONE, NET_PROXY_NAMELESS, NET_PROXY_SILENT};
    for (size_t i = 0; err && x->proxy && x->proxy->host.n && i < ARRAY_LEN(gone); i++)
        if (!strcmp(err, gone[i]))
            return true;
    return false;
}

/**
 * Pass a proxy over for a while.
 * @param n (Net*)
 * @param p (const Proxy*)
 * @return (void)
 */
void proxy_bad(Net* n, const Proxy* p) { proxy_entry(n, p)->bad_until = now_ms() + BAD_MS; }

/**
 * Find the next way that a script has named when a proxy cannot be reached.
 * @param n (Net*) that decides
 * @param gone (const Proxy*) the one that cannot be reached
 * @param tls (bool)
 * @param host (Str) of a parsed URL
 * @param port (int)
 * @return (const Proxy*) gone: there is no other way; NULL: to the server itself
 */
const Proxy* proxy_after(Net* n, const Proxy* gone, bool tls, Str host, int port) {
    const Proxy* p = NULL;
    if (n->proxy_use != USE_SYSTEM)
        return gone;
    proxy_bad(n, gone);
    const NetWay way = way_to(n, tls, host, port, &p);
    if (way == WAY_DIRECT)
        return NULL;
    return way == WAY_PROXY && now_ms() >= p->bad_until ? p : gone;
}

/**
 * Take the next way that a script has named when the proxy of an exchange cannot be reached.
 * @param x (Xfer*) that has just ended
 * @param err (const char*) or NULL
 * @return (bool) true: it has begun again
 */
bool proxy_next(Xfer* x, const char* err) {
    Net* n = x->net;
    if (n->server || x->kept || !proxy_gone(x, err) ||
        proxy_after(n, x->proxy, str_eq(x->scheme, S("https")), x->host, x->port) == x->proxy)
        return false;
    xfer_start(n, x);
    return true;
}

/**
 * Begin with the exchanges that have waited; those whose way is still not known wait again.
 * @param n (Net*)
 * @return (void)
 */
void proxy_go_on(Net* n) {
    Xfer* x    = n->waiting;
    n->waiting = NULL;
    for (Xfer* next; x; x = next) {
        const bool paused = x->paused;
        next              = x->next;
        x->waits          = false;
        xfer_start(n, x);
        x->paused = false;
        xfer_pause(x, paused);
    }
}

/**
 * Return the proxy for a request.
 * @param n (Net*) that decides, so not in the process that only connects
 * @param tls (bool)
 * @param host (Str) of a parsed URL
 * @param port (int)
 * @return (const Proxy*) NULL: it goes to the server itself
 */
const Proxy* proxy_for(Net* n, bool tls, Str host, int port) {
    const Proxy* p   = NULL;
    const NetWay way = way_to(n, tls, host, port, &p);
    if (way == WAY_DIRECT)
        return NULL;
    return way == WAY_PROXY ? p : proxy_entry(n, &(Proxy){.kind = OS_PROXY_HTTP});
}

/**
 * End what is under way another way than it would go now, and use no connection again: who sees
 * both ways could join them by it.
 * @param n (Net*)
 * @return (void)
 */
static void end_others(Net* n) {
    const bool before = n->proxied;
    n->proxied        = net_gate_shut(n->gate);
    if (!before && !n->proxied)
        return;
    find_forget(n);
    ws_proxy_changed(n);
    fetches_proxy_changed(n);
    if (n->wire)
        netwire_proxy_changed(n);
    else
        doh_proxy_changed(n);
    conns_forget(n);
    map_free(&n->plain_hosts);
}

/**
 * Take over a choice.
 * @param n (Net*)
 * @param how (Str)
 * @return (void)
 */
void proxy_use(Net* n, Str how) {
    Proxy p      = {.kind = OS_PROXY_HTTP};
    n->own_proxy = NULL;
    n->proxy_use = !how.n ? USE_SYSTEM : str_eq(how, S("direct")) ? USE_NONE : USE_OWN;
    if (n->proxy_use == USE_OWN) {
        proxy_parse(how, &p);
        n->own_proxy = proxy_entry(n, &p);
        str_free(&p.host);
    } else if (n->proxy_use == USE_SYSTEM)
        n->proxy_round = os_proxy_round();
    end_others(n);
}

/**
 * Look whether the user has changed the settings of the system.
 * @param n (Net*)
 * @return (void)
 */
void proxy_turn(Net* n) {
    if (n->proxy_use != USE_SYSTEM)
        return;
    const u32 round = os_proxy_round();
    if (round == n->proxy_round)
        return;
    n->proxy_round = round;
    end_others(n);
}

/**
 * Make what a new Net needs.
 * @param n (Net*)
 * @return (void)
 */
void proxy_begin(Net* n) {
    n->gate = xcalloc(1, sizeof *n->gate);
    atomic_init(&n->gate->refs, 1);
    if (!g_start.set || n->away)
        return;
    const Str login       = str_c(g_start.login);
    const ptrdiff_t colon = str_find_ch(login, ':');
    net_set_proxy(n, str_c(g_start.how));
    if (atomic_load(&n->gate->use) == USE_NONE)
        n->proxy_use = USE_NONE;
    if (colon > 0)
        net_proxy_login(n, str_c(g_start.how), str_sub(login, 0, (size_t)colon),
                        str_sub(login, (size_t)colon + 1, login.n));
}

/**
 * Forget all proxies.
 * @param n (Net*)
 * @return (void)
 */
void proxy_free(Net* n) {
    find_forget(n);
    while (n->proxies) {
        Proxy* p   = n->proxies;
        n->proxies = p->next;
        str_free(&p->host);
        secret_drop(&p->user);
        secret_drop(&p->password);
        free(p->digest);
        free(p);
    }
    buf_free(&n->proxy_asks);
    buf_free(&n->proxy_past);
    net_gate_drop(n->gate);
}
