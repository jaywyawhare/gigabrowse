#include "http.h"

#define GRANT_MS (30.0 * 86400e3)

struct Exceptions {
    pthread_mutex_t lock;
    Map off;
    Map grants;
    atomic_bool all;
    atomic_bool any;
    char* path;
};

typedef struct Grant {
    f64 until;
} Grant;

/**
 * Return the registrable domain of a URL, or its host when it has none; borrowed.
 * @param u (const Url*)
 * @return (Str)
 */
static Str party(const Url* u) {
    Str d = psl_registrable_domain(u->host);
    return d.p ? d : u->host;
}

/**
 * Append the map key of a grant; ws and wss count as the http and https that they start as.
 * @param top (const Url*)
 * @param embedded (const Url*)
 * @param out (Buf*)
 * @return (void)
 */
static void grant_key(const Url* top, const Url* embedded, Buf* out) {
    url_site(top, out);
    buf_putc(out, ' ');
    Buf at = {0};
    url_site(embedded, &at);
    Str site = buf_str(&at);
    if (str_starts(site, S("ws"))) {
        buf_puts(out, S("http"));
        site = str_sub(site, 2, site.n);
    }
    buf_puts(out, site);
    buf_free(&at);
}

/**
 * Store a decision about an embedded site; the caller holds the lock.
 * @param x (Exceptions*)
 * @param key (Str)
 * @param until (f64) 0 refuses
 * @return (void)
 */
static void grant_put(Exceptions* x, Str key, f64 until) {
    Grant* g = map_get(&x->grants, key);
    if (!g) {
        g = xcalloc(1, sizeof *g);
        map_set(&x->grants, key, g);
    }
    g->until = until;
}

/**
 * Take in one line of the file: "off HOST" or "grant UNTIL TOP EMBEDDED"; others are ignored.
 * @param x (Exceptions*)
 * @param line (Str)
 * @param now (f64)
 * @return (void)
 */
static void load_line(Exceptions* x, Str line, f64 now) {
    static char yes;
    if (str_starts(line, S("off ")) && line.n > 4) {
        map_set(&x->off, str_sub(line, 4, line.n), &yes);
        return;
    }
    if (!str_starts(line, S("grant ")))
        return;
    size_t i  = 6;
    f64 until = 0;
    for (; i < line.n && i < 21 && ch_digit((u8)line.p[i]); i++)
        until = until * 10 + (line.p[i] - '0');
    Str key = i < line.n && line.p[i] == ' ' ? str_sub(line, i + 1, line.n) : S("");
    if (str_find_ch(key, ' ') > 0 && until > now)
        grant_put(x, key, MIN(until, now + GRANT_MS));
}

/**
 * Note whether there is any exception; the caller holds the lock.
 * @param x (Exceptions*)
 * @return (void)
 */
static void count(Exceptions* x) {
    atomic_store(&x->any, atomic_load(&x->all) || x->off.n || x->grants.n);
}

/**
 * Load the exceptions from profile/site-access; NULL keeps them in memory only.
 * @param profile (const char*)
 * @return (Exceptions*)
 */
Exceptions* exceptions_new(const char* profile) {
    Exceptions* x = xcalloc(1, sizeof *x);
    pthread_mutex_init(&x->lock, NULL);
    if (!profile)
        return x;
    Buf p = {0}, f = {0};
    buf_printf(&p, "%s/site-access", profile);
    x->path = str_dupz(buf_str(&p));
    buf_free(&p);
    if (file_read(x->path, &f)) {
        f64 now = wall_ms();
        for (Str s = buf_str(&f); s.n;) {
            ptrdiff_t nl = str_find_ch(s, '\n');
            load_line(x, nl < 0 ? s : str_sub(s, 0, (size_t)nl), now);
            s = nl < 0 ? S("") : str_sub(s, (size_t)nl + 1, s.n);
        }
    }
    count(x);
    buf_free(&f);
    return x;
}

/**
 * Write the exceptions to the profile; the caller holds the lock.
 * @param x (Exceptions*)
 * @return (void)
 */
static void save(Exceptions* x) {
    count(x);
    if (!x->path)
        return;
    Buf b = {0};
    for (size_t i = 0; i < x->off.cap; i++)
        if (x->off.ents[i].used)
            buf_printf(&b, "off " STR_FMT "\n", STR_ARG(x->off.ents[i].key));
    for (size_t i = 0; i < x->grants.cap; i++) {
        const Grant* g = x->grants.ents[i].used ? x->grants.ents[i].val : NULL;
        if (g && g->until)
            buf_printf(&b, "grant %.0f " STR_FMT "\n", g->until, STR_ARG(x->grants.ents[i].key));
    }
    if (!write_atomic(x->path, buf_str(&b)))
        LOGW("net", "cannot save %s", x->path);
    buf_free(&b);
}

/**
 * Forget all decisions about embedded sites, not where the user turned the protection off.
 * @param x (Exceptions*)
 * @return (void)
 */
void exceptions_forget_grants(Exceptions* x) {
    pthread_mutex_lock(&x->lock);
    bool had = x->grants.n;
    for (size_t i = 0; i < x->grants.cap; i++)
        if (x->grants.ents[i].used)
            free(x->grants.ents[i].val);
    map_free(&x->grants);
    if (had)
        save(x);
    pthread_mutex_unlock(&x->lock);
}

/**
 * Free the exceptions; every change has been saved already.
 * @param x (Exceptions*)
 * @return (void)
 */
void exceptions_free(Exceptions* x) {
    for (size_t i = 0; i < x->grants.cap; i++)
        if (x->grants.ents[i].used)
            free(x->grants.ents[i].val);
    map_free(&x->grants);
    map_free(&x->off);
    pthread_mutex_destroy(&x->lock);
    free(x->path);
    free(x);
}

/**
 * Turn the protection from third parties off, or on again, for the site at url as the top-level
 * page.
 * @param n (Net*)
 * @param url (Str)
 * @param on (bool)
 * @return (void)
 */
void net_set_protection(Net* n, Str url, bool on) {
    static char yes;
    Exceptions* x = n->exceptions;
    Url u;
    if (!url_parse(url, NULL, &u))
        return;
    Str site = party(&u);
    pthread_mutex_lock(&x->lock);
    if (url_is_http(&u) && on == map_has(&x->off, site)) {
        if (on)
            map_del(&x->off, site);
        else
            map_set(&x->off, site, &yes);
        save(x);
    }
    pthread_mutex_unlock(&x->lock);
    url_free(&u);
}

/**
 * Turn the protection from third parties off, or on again, for every site.
 * @param n (Net*)
 * @param on (bool)
 * @return (void)
 */
void net_set_protection_all(Net* n, bool on) {
    Exceptions* x = n->exceptions;
    pthread_mutex_lock(&x->lock);
    atomic_store(&x->all, !on);
    count(x);
    pthread_mutex_unlock(&x->lock);
}

/**
 * Tell whether third parties are kept apart on the site at url, as they are by default.
 * @param n (Net*)
 * @param url (Str)
 * @return (bool)
 */
bool net_protection(Net* n, Str url) {
    Exceptions* x = n->exceptions;
    Url u;
    if (!atomic_load(&x->any))
        return true;
    if (atomic_load(&x->all))
        return false;
    if (!url_parse(url, NULL, &u))
        return true;
    pthread_mutex_lock(&x->lock);
    bool off = map_has(&x->off, party(&u));
    pthread_mutex_unlock(&x->lock);
    url_free(&u);
    return !off;
}

/**
 * Return what the user decided about the cookies of an embedded site on the site at top.
 * @param n (Net*)
 * @param top (Str)
 * @param embedded (const Url*)
 * @return (StorageAccess)
 */
StorageAccess net_storage_access(Net* n, Str top, const Url* embedded) {
    Exceptions* x = n->exceptions;
    Url t;
    if (!atomic_load(&x->any) || !url_parse(top, NULL, &t))
        return ACCESS_ASK;
    Buf key = {0};
    grant_key(&t, embedded, &key);
    pthread_mutex_lock(&x->lock);
    const Grant* g  = map_get(&x->grants, buf_str(&key));
    StorageAccess r = !g || (g->until && g->until <= wall_ms()) ? ACCESS_ASK
                      : g->until                                ? ACCESS_GRANTED
                                                                : ACCESS_REFUSED;
    pthread_mutex_unlock(&x->lock);
    buf_free(&key);
    url_free(&t);
    return r;
}

/**
 * Remember the user's answer: a yes for thirty days, a no until the browser ends.
 * @param n (Net*)
 * @param top (Str)
 * @param embedded (const Url*)
 * @param allow (bool)
 * @return (void)
 */
void net_set_storage_access(Net* n, Str top, const Url* embedded, bool allow) {
    Exceptions* x = n->exceptions;
    Url t;
    if (!url_parse(top, NULL, &t))
        return;
    Buf key = {0};
    grant_key(&t, embedded, &key);
    pthread_mutex_lock(&x->lock);
    grant_put(x, buf_str(&key), allow ? wall_ms() + GRANT_MS : 0);
    save(x);
    pthread_mutex_unlock(&x->lock);
    buf_free(&key);
    url_free(&t);
}

/**
 * Tell whether u belongs to another site than the top-level document, http and https being alike.
 * @param top (const Origin*) must be present; an opaque one makes everything a third party
 * @param u (const Url*)
 * @return (bool)
 */
bool third_party(const Origin* top, const Url* u) {
    return top->opaque || !host_same_site(top->url.host, u->host);
}

/**
 * Tell whether a request to u must do without cookies that are not partitioned: u is a third party
 * and the user made no exception.
 * @param n (Net*)
 * @param top (const Origin*)
 * @param from (const Origin*) who asks
 * @param u (const Url*)
 * @param barred (bool) the document may not use what the user granted with storage access
 * @return (bool)
 */
bool third_party_refused(Net* n, const Origin* top, const Origin* from, const Url* u, bool barred) {
    if (!third_party(top, u))
        return false;
    if (top->opaque || !atomic_load(&n->exceptions->any))
        return true;
    return net_protection(n, top->url.href) &&
           !(!barred && origin_same_site(from, u) &&
             net_storage_access(n, top->url.href, u) == ACCESS_GRANTED);
}

/**
 * Append the host that decides how long the data of a storage key is kept: that of the top-level
 * site, which follows a '^' in the keys of third parties.
 * @param key (Str)
 * @param out (Buf*)
 * @return (void)
 */
void net_keep_host(Str key, Buf* out) {
    net_key_serial(&key);
    ptrdiff_t hat = str_find_ch(key, '^');
    Url u;
    if (!url_parse(hat < 0 ? key : str_sub(key, (size_t)hat + 1, key.n), NULL, &u)) {
        if (hat >= 0)
            buf_puts(out, S("null"));
        return;
    }
    if (!url_is_extension(&u))
        buf_puts(out, party(&u));
    url_free(&u);
}
