#include "http.h"
#include <pthread.h>

enum {
    SCRIPT_WAIT_MS = 10000,
    SCRIPT_OLD_MS  = 3600 * 1000,
    ANSWER_OLD_MS  = 300 * 1000,
    AGAIN_MS       = 5000,
    STUCK_MS       = 30000,
    ANSWERS_MOST   = 4000,
    KEY_MOST       = 1400,
    WAYS_MOST      = 8
};

typedef struct Found {
    NetWay way;
    bool asked;
    u8 n;
    f64 until;
    OsProxy* list;
} Found;

typedef struct Question {
    struct Question* next;
    bool names;
    Str key, url, host, script;
} Question;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t more;
    bool runs;
    Question *head, *tail;
    Map found;
} g_find = {.lock = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER};

static const NetScripts* g_scripts;
static atomic_bool g_lost;

static struct {
    Str url;
    Buf text;
    bool have;
    f64 until, stuck_until;
    void* running;
} g_script;

/**
 * Say who runs the scripts that name proxies.
 * @param s (const NetScripts*) borrowed for good; NULL: nobody
 * @return (void)
 */
void net_use_scripts(const NetScripts* s) { g_scripts = s; }

/**
 * Tell whether scripts are followed, for people.
 * @return (bool) false: nobody runs them, or the last one cannot be had or does not end
 */
bool net_scripts_work(void) { return g_scripts && !atomic_load(&g_lost); }

/**
 * Append an address as scripts read it.
 * @param a (const OsAddr*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_address(const OsAddr* a, Buf* out) {
    for (int i = 0; i < (a->v6 ? 16 : 4); i += a->v6 ? 2 : 1)
        if (a->v6)
            buf_printf(out, "%s%x", i ? ":" : "", (unsigned)(a->ip[i] << 8 | a->ip[i + 1]));
        else
            buf_printf(out, "%s%d", i ? "." : "", a->ip[i]);
}

/**
 * Find the address that this computer has towards the internet, without sending anything.
 * @param out (OsAddr*)
 * @return (size_t) how many were found
 */
static size_t own_address(OsAddr* out) {
    const OsAddr away = {.ip = {192, 0, 2, 1}, .port = 9};
    int error         = 0;
    const int s       = os_connect_udp(&away, &error);
    const bool ok     = s >= 0 && os_sock_own(s, out);
    if (s >= 0)
        os_sock_close(s);
    return ok;
}

/**
 * Look up a name for a script.
 * @param ud (void*) const Question*
 * @param host (Str) empty: this computer
 * @param all (bool) with the addresses of version 6, else the first one of version 4
 * @param out (Buf*) gets them with ";" between
 * @return (void)
 */
static void look_up(void* ud, Str host, bool all, Buf* out) {
    const Question* q = ud;
    OsAddr a[16];
    size_t n = 0;
    char name[256];
    for (size_t i = 0; i < host.n; i++)
        if (!ch_alpha(host.p[i]) && !ch_digit(host.p[i]) && !strchr("-_.:", host.p[i]))
            return;
    if (!host.n)
        n = own_address(a);
    else if (q->names && host.n < sizeof name) {
        snprintf(name, sizeof name, STR_FMT, STR_ARG(host));
        if (os_lookup(name, a, ARRAY_LEN(a), &n) != OS_LOOKUP_OK)
            return;
    }
    for (size_t i = 0; i < n; i++) {
        if (a[i].v6 && !all)
            continue;
        if (out->n)
            buf_putc(out, ';');
        put_address(&a[i], out);
        if (!all)
            return;
    }
}

typedef struct Got {
    Buf* text;
    int status;
    bool done, ok;
} Got;

/**
 * Note the status of the answer.
 * @param ud (void*) Got*
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) { ((Got*)ud)->status = r->raw_status; }

/**
 * Keep a part of the script.
 * @param ud (void*) Got*
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(void* ud, Str chunk) {
    Got* g = ud;
    buf_puts(g->text, str_sub(chunk, 0, MIN(chunk.n, NET_SCRIPT_MOST + 1 - g->text->n)));
}

/**
 * Note the end.
 * @param ud (void*) Got*
 * @param error (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* error) {
    Got* g  = ud;
    g->done = true;
    g->ok   = !error && g->status == 200;
}

/**
 * Get a script: without a proxy, as there is none before it is there, and without cookies.
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool get_script(Str url, Buf* out) {
    static const Str schemes[] = {S("http://"), S("https://"), S("file://")};
    bool known                 = false;
    for (size_t i = 0; i < ARRAY_LEN(schemes); i++)
        known |= str_istarts(url, schemes[i]);
    if (!known)
        return false;
    Net* n = net_new(&(NetConfig){0});
    Got g  = {.text = out};
    net_set_proxy(n, S("direct"));
    NetRequest* r = net_fetch(n,
                              &(NetFetch){.method = S("GET"),
                                          .url    = url,
                                          .mode   = MODE_CORS,
                                          .cred   = CRED_OMIT,
                                          .cache  = CACHE_NO_STORE},
                              &(NetCallbacks){&g, on_headers, on_data, on_done, NULL});
    if (!g.done && !net_wait(n, r, SCRIPT_WAIT_MS))
        net_cancel(r);
    net_free(n);
    return g.done && g.ok && out->n && out->n <= NET_SCRIPT_MOST;
}

/**
 * End the process of the script.
 * @return (void)
 */
static void script_end(void) {
    if (g_script.running)
        g_scripts->end(g_script.running);
    g_script.running = NULL;
}

/**
 * Have the script of an address at hand; one that cannot be got again stays in use.
 * @param url (Str)
 * @return (bool)
 */
static bool script_ready(Str url) {
    const bool same = str_eq(url, g_script.url);
    if (same && now_ms() < g_script.until)
        return g_script.have;
    Buf text       = {0};
    const bool got = get_script(url, &text);
    g_script.until = now_ms() + (got ? SCRIPT_OLD_MS : AGAIN_MS);
    if (!got && same) {
        buf_free(&text);
        return g_script.have;
    }
    if (!same || !str_eq(buf_str(&text), buf_str(&g_script.text))) {
        script_end();
        g_script.stuck_until = 0;
    }
    buf_free(&g_script.text);
    str_free(&g_script.url);
    g_script.text        = text;
    g_script.url         = str_own(url);
    return g_script.have = got;
}

/**
 * Ask the script about a server.
 * @param q (const Question*)
 * @param out (Buf*)
 * @return (bool) false: it cannot be had, fails or does not end
 */
static bool script_ask(const Question* q, Buf* out) {
    if (!g_scripts || !script_ready(q->script) || now_ms() < g_script.stuck_until) {
        atomic_store(&g_lost, true);
        return false;
    }
    if (!g_script.running)
        g_script.running = g_scripts->start(buf_str(&g_script.text));
    const int said = g_script.running ? g_scripts->ask(g_script.running, q->url, q->host, look_up,
                                                       (void*)(uintptr_t)q, out)
                                      : -1;
    atomic_store(&g_lost, said < 0);
    if (said < 0) {
        script_end();
        g_script.stuck_until = now_ms() + STUCK_MS;
    }
    return said > 0;
}

/**
 * Read one way, such as "PROXY a:80".
 * @param one (Str)
 * @param out (OsProxy*) kind none for DIRECT
 * @return (bool) false: it is not known here
 */
static bool read_way(Str one, OsProxy* out) {
    static const struct {
        Str word;
        const char* scheme;
    } kinds[] = {{S("PROXY"), "http"},
                 {S("HTTP"), "http"},
                 {S("HTTPS"), "https"},
                 {S("SOCKS"), "socks5"},
                 {S("SOCKS5"), "socks5"}};

    size_t k = 0, gap = 0;
    Proxy p;
    *out = (OsProxy){0};
    if (str_ieq(one, S("DIRECT")))
        return true;
    while (gap < one.n && one.p[gap] != ' ' && one.p[gap] != '\t')
        gap++;
    while (k < ARRAY_LEN(kinds) && !str_ieq(str_sub(one, 0, gap), kinds[k].word))
        k++;
    if (k == ARRAY_LEN(kinds))
        return false;
    Buf b = {0};
    buf_printf(&b, "%s://" STR_FMT, kinds[k].scheme, STR_ARG(str_trim(str_sub(one, gap, one.n))));
    const bool ok =
        str_find(str_sub(one, gap, one.n), S("://")) < 0 && proxy_parse(buf_str(&b), &p);
    if (ok) {
        *out = (OsProxy){.kind = p.kind, .port = p.port};
        snprintf(out->host, sizeof out->host, STR_FMT, STR_ARG(p.host));
        str_free(&p.host);
    }
    buf_free(&b);
    return ok;
}

/**
 * Read what a script has said; DIRECT does not count behind a way that is not known here.
 * @param said (Str) such as "PROXY a:80; SOCKS b:1; DIRECT"; empty is DIRECT
 * @param f (Found*)
 * @return (void)
 */
static void read_ways(Str said, Found* f) {
    bool odd = false, any = false;
    f->list = xcalloc(WAYS_MOST, sizeof *f->list);
    while (said.n && f->n < WAYS_MOST) {
        const ptrdiff_t end = str_find_ch(said, ';');
        const Str one       = str_trim(end < 0 ? said : str_sub(said, 0, (size_t)end));
        said                = end < 0 ? S("") : str_sub(said, (size_t)end + 1, said.n);
        OsProxy* p          = &f->list[f->n];
        any |= one.n > 0;
        if (!one.n)
            continue;
        if (!read_way(one, p))
            odd = true;
        else if (p->kind || !odd)
            f->n++;
    }
    f->way = f->n ? WAY_PROXY : any ? WAY_UNKNOWN : WAY_DIRECT;
}

/**
 * Keep an answer, unless who asked is gone.
 * @param key (Str)
 * @param said (Str)
 * @param ok (bool) false: there is none
 * @return (void)
 */
static void answered(Str key, Str said, bool ok) {
    Found now = {.way = WAY_UNKNOWN};
    if (ok)
        read_ways(said, &now);
    now.until = now_ms() + (now.way == WAY_UNKNOWN ? AGAIN_MS : ANSWER_OLD_MS);
    pthread_mutex_lock(&g_find.lock);
    Found* f = map_get(&g_find.found, key);
    if (f) {
        free(f->list);
        *f = now;
    } else
        free(now.list);
    pthread_mutex_unlock(&g_find.lock);
}

/**
 * Thread: answer questions for as long as the program runs.
 * @param ud (void*)
 * @return (void*)
 */
static void* find_main(void* ud) {
    os_thread_name("proxy script");
    for (;;) {
        pthread_mutex_lock(&g_find.lock);
        while (!g_find.head)
            pthread_cond_wait(&g_find.more, &g_find.lock);
        Question* q      = g_find.head;
        g_find.head      = q->next;
        const bool there = map_has(&g_find.found, q->key);
        pthread_mutex_unlock(&g_find.lock);
        Buf said = {0};
        if (there) {
            const bool ok = script_ask(q, &said);
            answered(q->key, buf_str(&said), ok);
        }
        buf_free(&said);
        str_free(&q->key);
        str_free(&q->url);
        str_free(&q->host);
        str_free(&q->script);
        free(q);
    }
    return NULL;
}

/**
 * Have the thread ask the script; the lock is held.
 * @param n (Net*)
 * @param script (Str)
 * @param key (Str)
 * @param tls (bool)
 * @param host (Str)
 * @param port (int)
 * @return (void)
 */
static void ask(Net* n, Str script, Str key, bool tls, Str host, int port) {
    Buf url = {0};
    buf_printf(&url, "%s://" STR_FMT, tls ? "https" : "http", STR_ARG(host));
    if (port != (tls ? 443 : 80))
        buf_printf(&url, ":%d", port);
    buf_putc(&url, '/');
    Question* q = xcalloc(1, sizeof *q);
    *q          = (Question){.names  = !atomic_load(&n->names_hidden),
                             .key    = str_own(key),
                             .url    = str_own(buf_str(&url)),
                             .host   = str_own(host_bare(host)),
                             .script = str_own(script)};
    buf_free(&url);
    if (g_find.head)
        g_find.tail->next = q;
    else
        g_find.head = q;
    g_find.tail = q;
    if (!g_find.runs)
        g_find.runs = os_thread(find_main, NULL, 0);
    pthread_cond_signal(&g_find.more);
}

/**
 * Forget what was said to a Net; the lock is held.
 * @param n (const Net*) NULL: to all
 * @return (void)
 */
static void drop(const Net* n) {
    Map left = {0};
    char own[32];
    snprintf(own, sizeof own, "%p ", (const void*)n);
    for (size_t i = 0; i < g_find.found.cap; i++) {
        const MapEnt* e = &g_find.found.ents[i];
        Found* f        = e->used ? e->val : NULL;
        if (f && n && !str_starts(e->key, str_c(own)))
            map_set(&left, e->key, f);
        else if (f) {
            free(f->list);
            free(f);
        }
    }
    map_free(&g_find.found);
    g_find.found = left;
}

/**
 * Forget what was said to a Net: it is about to go, or the settings have changed.
 * @param n (const Net*)
 * @return (void)
 */
void find_forget(const Net* n) {
    pthread_mutex_lock(&g_find.lock);
    if (g_find.found.n)
        drop(n);
    pthread_mutex_unlock(&g_find.lock);
}

/**
 * Choose among what was said: the first that has not failed a moment ago, else the first.
 * @param n (Net*)
 * @param f (const Found*)
 * @param out (const Proxy**)
 * @return (NetWay)
 */
static NetWay choose(Net* n, const Found* f, const Proxy** out) {
    if (f->way != WAY_PROXY)
        return f->way;
    for (int i = 0; i <= f->n; i++) {
        const OsProxy* p = &f->list[i % f->n];
        if (!p->kind)
            return WAY_DIRECT;
        *out =
            proxy_entry(n, &(Proxy){.kind = (u8)p->kind, .host = str_c(p->host), .port = p->port});
        if (i == f->n || now_ms() >= (*out)->bad_until)
            break;
    }
    return WAY_PROXY;
}

/**
 * Find the way to a server, and have the script asked when that is not known, or old.
 * @param n (Net*)
 * @param script (Str) its address
 * @param tls (bool)
 * @param host (Str) of a parsed URL
 * @param port (int)
 * @param out (const Proxy**) for WAY_PROXY
 * @return (NetWay)
 */
NetWay find_way(Net* n, Str script, bool tls, Str host, int port, const Proxy** out) {
    char key[KEY_MOST];
    snprintf(key, sizeof key, "%p %c" STR_FMT " %d " STR_FMT, (void*)n, tls ? 's' : 'p',
             STR_ARG(host), port, STR_ARG(script));
    pthread_mutex_lock(&g_find.lock);
    Found* f = map_get(&g_find.found, str_c(key));
    if (!f) {
        if (g_find.found.n >= ANSWERS_MOST)
            drop(NULL);
        map_set(&g_find.found, str_c(key), f = xcalloc(1, sizeof *f));
        f->way = WAY_WAITS;
    }
    if (!f->asked && now_ms() >= f->until) {
        f->asked = true;
        ask(n, script, str_c(key), tls, host, port);
    }
    const NetWay way = choose(n, f, out);
    pthread_mutex_unlock(&g_find.lock);
    return way;
}
