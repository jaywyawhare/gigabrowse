#include "cachedisk.h"
#include "sw_push.h"
#include "os.h"
#include <openssl/sha.h>
#include <stdlib.h>

static const char MAGIC[] = "GBSERVW1";

enum {
    MAGIC_N   = 8,
    START     = 12,
    HEAD_MAX  = 4 << 20,
    BODY_MAX  = 80 << 20,
    FILES_MAX = 5000,
    COUNT_MAX = 1000
};

typedef struct Saved {
    Str key, scope, top, preload_value, url, csp, sub, routes;
    u8 flags[8];
    f64 checked;
    u32 n;
    size_t body;
} Saved;

static const WebSwFiles* away;

/**
 * Keep all files elsewhere from now on.
 * @param f (const WebSwFiles*)
 * @return (void)
 */
void web_sw_elsewhere(const WebSwFiles* f) { away = f; }

/**
 * Append the NUL-terminated path of a registration's file.
 * @param dir (Str) of the profile
 * @param key (Str)
 * @param scope (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void path_of(Str dir, Str key, Str scope, Buf* out) {
    Buf name = {0};
    buf_puts(&name, key);
    buf_putc(&name, '\n');
    buf_puts(&name, scope);
    cache_folder(dir, "serviceworkers", buf_str(&name), out);
    buf_free(&name);
}

/**
 * Take apart the bytes of a file.
 * @param all (Str)
 * @param s (Saved*)
 * @return (bool) false when it is damaged
 */
static bool parse(Str all, Saved* s) {
    u32 head;
    if (all.n < START || memcmp(all.p, MAGIC, MAGIC_N))
        return false;
    memcpy(&head, all.p + MAGIC_N, 4);
    if (head > HEAD_MAX || head > all.n - START)
        return false;
    CacheIn in = {str_sub(all, START, START + head), false};
    cache_take(&in, s->flags, sizeof s->flags);
    cache_take(&in, &s->checked, 8);
    cache_take(&in, &s->n, 4);
    Str* parts[] = {&s->key, &s->scope, &s->top, &s->preload_value, &s->url, &s->csp, &s->sub};
    for (size_t i = 0; i < ARRAY_LEN(parts); i++)
        *parts[i] = cache_take_str(&in);
    s->routes = s->flags[5] ? cache_take_str(&in) : (Str){0};
    s->body   = START + head;
    return !in.bad && !in.s.n && s->n && s->n <= COUNT_MAX && isfinite(s->checked) && s->key.n &&
           s->url.n && str_starts(s->scope, S("http")) &&
           s->flags[0] <= WE_ServiceWorkerUpdateViaCache_none;
}

/**
 * Take the scripts out of the bytes of a file.
 * @param all (Str)
 * @param s (const Saved*)
 * @return (SwScripts*) or NULL when they are damaged
 */
static SwScripts* scripts_of(Str all, const Saved* s) {
    CacheIn in     = {str_sub(all, s->body, all.n), false};
    SwScripts* out = sw_scripts_new();
    for (u32 i = 0; i < s->n && !in.bad; i++) {
        Str url = cache_take_str(&in), src = cache_take_str(&in);
        if (!in.bad)
            sw_scripts_add(out, url, src);
    }
    Buf main  = {0};
    bool good = !in.bad && !in.s.n && sw_scripts_get(out, s->url, &main) == SW_FOUND;
    buf_free(&main);
    if (good) {
        sw_scripts_seal(out);
        return out;
    }
    sw_scripts_unref(out);
    return NULL;
}

/**
 * Make the folder of a file.
 * @param path (const char*)
 * @return (void)
 */
static void make_folder(const char* path) {
    char* folder          = str_dupz(str_c(path));
    *strrchr(folder, '/') = 0;
    os_make_dir(folder);
    free(folder);
}

/**
 * Write a registration, if its site may keep something and it has an installed version.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_save(SwReg* r) {
    Str dir = net_profile_dir(r->h->net), key = r->key;
    SwVersion* v = r->at[SW_WAITING] ? r->at[SW_WAITING] : r->at[SW_ACTIVE];
    if ((!dir.n && !away) || !v || r->gone)
        return;
    net_key_serial(&key);
    if (!away && !web_idb_may_keep(dir, key))
        return;
    sw_scripts_load(r, v);
    if (!v->scripts)
        return;
    u8 flags[8] = {(u8)r->via,
                   r->preload,
                   v->module,
                   v->fetches,
                   v->state == WE_ServiceWorkerState_activated,
                   v->routes.n > 0};
    u32 n       = sw_scripts_count(v->scripts);
    Buf b = {0}, body = {0}, path = {0}, sub = {0};
    buf_put(&b, MAGIC, MAGIC_N);
    buf_put(&b, "\0\0\0\0", 4);
    buf_put(&b, flags, sizeof flags);
    buf_put(&b, &r->checked, 8);
    buf_put(&b, &n, 4);
    sw_sub_put(r, &sub);
    Str parts[] = {r->key, r->scope, r->top, r->preload_value, v->url, v->csp, buf_str(&sub)};
    for (size_t i = 0; i < ARRAY_LEN(parts); i++)
        cache_put_str(&b, parts[i].p ? parts[i] : S(""));
    if (v->routes.n)
        cache_put_str(&b, v->routes);
    u32 head = (u32)(b.n - START);
    memcpy(b.p + MAGIC_N, &head, 4);
    for (u32 i = 0; i < n; i++) {
        Str url;
        Buf src = {0};
        sw_scripts_at(v->scripts, i, &url, &src);
        cache_put_str(&body, url);
        cache_put_str(&body, buf_str(&src));
        buf_free(&src);
    }
    r->saved = b.n <= HEAD_MAX && body.n <= BODY_MAX;
    if (r->saved && away) {
        buf_puts(&b, buf_str(&body));
        away->write(r->key, r->scope, buf_str(&b));
    } else if (r->saved) {
        path_of(dir, r->key, r->scope, &path);
        make_folder(path.p);
        r->saved = cache_write_file(path.p, buf_str(&b), buf_str(&body));
    }
    buf_free(&b);
    buf_free(&body);
    buf_free(&path);
    buf_free(&sub);
}

/**
 * Delete the file of a registration.
 * @param r (const SwReg*)
 * @return (void)
 */
void sw_unsave(const SwReg* r) {
    Str dir = net_profile_dir(r->h->net);
    if (away)
        away->write(r->key, r->scope, S(""));
    if (!dir.n)
        return;
    Buf path = {0};
    path_of(dir, r->key, r->scope, &path);
    os_remove(path.p);
    buf_free(&path);
}

/**
 * Read the scripts of a version from its file, if they are not there.
 * @param r (SwReg*)
 * @param v (SwVersion*)
 * @return (void)
 */
void sw_scripts_load(SwReg* r, SwVersion* v) {
    Str dir = net_profile_dir(r->h->net);
    if (v->scripts || (!dir.n && !away))
        return;
    Buf path = {0}, all = {0};
    Saved s;
    if (away)
        away->read(r->key, r->scope, &all);
    else {
        path_of(dir, r->key, r->scope, &path);
        file_read(path.p, &all);
    }
    if (parse(buf_str(&all), &s) && str_eq(s.url, v->url) && str_eq(s.key, r->key) &&
        str_eq(s.scope, r->scope))
        v->scripts = scripts_of(buf_str(&all), &s);
    buf_free(&path);
    buf_free(&all);
}

/**
 * Make the registration that a file describes.
 * @param h (SwHost*)
 * @param s (const Saved*)
 * @return (void)
 */
static void restore(SwHost* h, const Saved* s) {
    SwReg* r = sw_reg_new(h, s->key, s->scope);
    free((char*)r->top.p);
    r->top           = sw_own(s->top);
    r->via           = s->flags[0];
    r->preload       = s->flags[1];
    r->preload_value = s->preload_value.n ? sw_own(s->preload_value) : (Str){0};
    r->checked       = s->checked;
    r->saved         = true;
    SwVersion* v     = sw_version_new(r, s->url, s->flags[2]);
    v->csp           = sw_own(s->csp);
    v->fetches       = s->flags[3];
    v->routes        = s->routes.n ? sw_own(s->routes) : (Str){0};
    bool active      = s->flags[4];
    sw_sub_take(r, s->sub);
    v->state = active ? WE_ServiceWorkerState_activated : WE_ServiceWorkerState_installed;
    r->at[active ? SW_ACTIVE : SW_WAITING] = v;
}

/**
 * Read the head of a file.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool read_head(const char* path, Buf* out) {
    u32 n   = 0;
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    buf_reserve(out, START);
    bool ok = fread(out->p, 1, START, f) == START;
    if (ok)
        memcpy(&n, out->p + MAGIC_N, 4);
    ok = ok && n <= HEAD_MAX;
    if (ok) {
        buf_reserve(out, START + (size_t)n);
        ok     = fread(out->p + START, 1, n, f) == n;
        out->n = ok ? START + n : 0;
    }
    fclose(f);
    return ok;
}

typedef void (*FileFn)(void* ud, const char* path, u64 bytes);

/**
 * Call fn for every file of a registration in a profile.
 * @param dir (Str)
 * @param fn (FileFn)
 * @param ud (void*)
 * @return (void)
 */
static void each_file(Str dir, FileFn fn, void* ud) {
    Buf folder = {0};
    if (!dir.n)
        return;
    buf_printf(&folder, STR_FMT "/serviceworkers", STR_ARG(dir));
    buf_putc(&folder, 0);
    OsDir* d = os_dir_open(folder.p);
    int n    = 0;
    for (const char* e; n < FILES_MAX && (e = os_dir_next(d));) {
        OsStat st;
        if (e[0] == '.')
            continue;
        Buf p = {0};
        buf_printf(&p, "%s/%s", folder.p, e);
        buf_putc(&p, 0);
        int fd  = os_open(p.p, OS_READ | OS_NOFOLLOW);
        bool ok = fd >= 0 && os_stat_fd(fd, &st) && st.file;
        if (fd >= 0)
            os_close(fd);
        if (ok) {
            fn(ud, p.p, st.size);
            n++;
        }
        buf_free(&p);
    }
    os_dir_close(d);
    buf_free(&folder);
}

/**
 * FileFn: take in a registration, or delete what is none.
 * @param ud (void*) SwHost*
 * @param path (const char*)
 * @param bytes (u64)
 * @return (void)
 */
static void load_file(void* ud, const char* path, u64 bytes) {
    Buf b = {0};
    Saved s;
    if (read_head(path, &b) && parse(buf_str(&b), &s))
        restore(ud, &s);
    else
        os_remove(path);
    buf_free(&b);
}

/**
 * Find a registration by its key and scope.
 * @param h (SwHost*)
 * @param key (Str)
 * @param scope (Str)
 * @return (SwReg*) or NULL
 */
static SwReg* reg_with(SwHost* h, Str key, Str scope) {
    for (size_t i = 0; i < h->regs.n; i++)
        if (str_eq(h->regs.p[i]->key, key) && str_eq(h->regs.p[i]->scope, scope))
            return h->regs.p[i];
    return NULL;
}

/**
 * Take in the registrations of a profile that are not there yet.
 * @param h (SwHost*)
 * @return (void)
 */
void sw_load(SwHost* h) {
    if (away) {
        Buf all = {0};
        away->list(&all);
        CacheIn in = {buf_str(&all), false};
        Saved s;
        while (in.s.n && !in.bad)
            if (parse(cache_take_str(&in), &s) && !reg_with(h, s.key, s.scope))
                restore(h, &s);
        buf_free(&all);
        return;
    }
    each_file(net_profile_dir(h->net), load_file, h);
    sw_push_begin(h);
}

typedef struct Tally {
    Str site;
    bool drop;
    u64 bytes;
} Tally;

/**
 * FileFn: count a file of a site, and delete it if that is wanted.
 * @param ud (void*) Tally*
 * @param path (const char*)
 * @param bytes (u64)
 * @return (void)
 */
static void tally_file(void* ud, const char* path, u64 bytes) {
    Tally* t = ud;
    Buf b    = {0};
    Saved s;
    bool named = read_head(path, &b) && parse(buf_str(&b), &s);
    if (!t->site.n || (named && net_key_of_site(s.key, t->site))) {
        t->bytes += bytes;
        if (t->drop)
            os_remove(path);
    }
    buf_free(&b);
}

/**
 * Add up the files of a site, or of every site when it is empty; drop deletes them too. Any thread.
 * @param dir (Str) of the profile
 * @param site (Str)
 * @param drop (bool)
 * @return (u64) bytes
 */
u64 sw_files_site(Str dir, Str site, bool drop) {
    Tally t = {.site = site, .drop = drop};
    each_file(dir, tally_file, &t);
    return t.bytes;
}

/**
 * Read what a file says of itself.
 * @param bytes (Str) its head at least
 * @param out (WebSwFile*) borrows from them
 * @return (bool) false: it is damaged
 */
bool web_sw_read(Str bytes, WebSwFile* out) {
    Saved s;
    if (!parse(bytes, &s))
        return false;
    *out = (WebSwFile){s.key, s.scope, s.flags[3] || s.flags[5]};
    return true;
}

/**
 * Return how long the head of a file is.
 * @param bytes (Str)
 * @return (size_t) 0: it is none
 */
size_t web_sw_head(Str bytes) {
    Saved s;
    return parse(bytes, &s) ? s.body : 0;
}

/**
 * Append the path of a file.
 * @param dir (Str) of the profile
 * @param key (Str)
 * @param scope (Str)
 * @param path (Buf*)
 * @return (bool) false: there is no profile
 */
bool web_sw_path(Str dir, Str key, Str scope, Buf* path) {
    if (dir.n)
        path_of(dir, key, scope, path);
    return dir.n > 0;
}

/**
 * Write a file.
 * @param path (const char*)
 * @param bytes (Str)
 * @return (bool)
 */
bool web_sw_write(const char* path, Str bytes) {
    make_folder(path);
    return cache_write_file(path, bytes, S(""));
}

typedef struct Heads {
    void (*each)(void* ud, Str head);
    void* ud;
} Heads;

/**
 * FileFn: pass on the head of a file.
 * @param ud (void*) Heads
 * @param path (const char*)
 * @param bytes (u64)
 * @return (void)
 */
static void give_head(void* ud, const char* path, u64 bytes) {
    const Heads* h = ud;
    Buf b          = {0};
    UNUSED(bytes);
    if (read_head(path, &b))
        h->each(h->ud, buf_str(&b));
    buf_free(&b);
}

/**
 * Go through the files of a profile.
 * @param dir (Str)
 * @param each (void (*)(void* ud, Str head))
 * @param ud (void*)
 * @return (void)
 */
void web_sw_files(Str dir, void (*each)(void* ud, Str head), void* ud) {
    each_file(dir, give_head, &(Heads){each, ud});
}

/**
 * Listen to the push messages of a registration that a renderer has written, or no longer.
 * @param b (Browser*)
 * @param key (Str)
 * @param scope (Str)
 * @param bytes (Str) its file, or empty
 * @return (void)
 */
void web_sw_shadow(Browser* b, Str key, Str scope, Str bytes) {
    Saved s         = {0};
    const bool good = parse(bytes, &s);
    SwHost* h       = sw_host(b, good && s.sub.n);
    SwReg* r        = h ? reg_with(h, key, scope) : NULL;
    if (!h || (!r && !s.sub.n))
        return;
    if (!r) {
        restore(h, &s);
        r = reg_with(h, key, scope);
    } else {
        sw_push_forget(r);
        sw_sub_take(r, s.sub);
    }
    if (r && good && !r->at[SW_ACTIVE])
        r->at[SW_ACTIVE] = sw_version_new(r, s.url, s.flags[2]);
    sw_push_renew(h);
}

/**
 * In a renderer: a push message has come for a registration.
 * @param b (Browser*)
 * @param key (Str)
 * @param scope (Str)
 * @param has (bool) there are data
 * @param data (Str)
 * @return (void)
 */
void web_sw_pushed(Browser* b, Str key, Str scope, bool has, Str data) {
    SwHost* h = sw_host(b, true);
    SwReg* r  = h ? reg_with(h, key, scope) : NULL;
    if (!r || !r->at[SW_ACTIVE])
        return;
    SwEvent* e = sw_event_new(r->at[SW_ACTIVE], SWE_PUSH);
    e->has     = has;
    buf_puts(&e->data, data);
    sw_send(r->at[SW_ACTIVE], e);
}
