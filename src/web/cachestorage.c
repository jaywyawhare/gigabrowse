#include "cachedisk.h"
#include "sw.h"
#include "os.h"
#include <pthread.h>

typedef CacheRec Rec;
typedef struct Store Store;

typedef struct Shelf {
    int refs;
    Str name;
    Store* in;
    char* path;
    bool gone;
    VEC(Rec*) r;
} Shelf;

struct Store {
    VEC(Shelf*) s;
    Str dir, key;
    char* folder;
    bool held;
    u64 last;
    size_t size, records;
    int shelves;
    bool over;
};

enum { MAX_MEMORY = 256 << 20, MAX_FILES = 90000 };

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static Map stores;

/**
 * Keep v alive until the current call returns.
 * @param w (WCall*)
 * @param v (JSValue)
 * @return (void)
 */
static void keep(WCall* w, JSValue v) {
    if (!w->keep)
        w->keep = js_array(w->cx, NULL, 0);
    js_array_push(w->cx, w->keep, v);
}

/**
 * Return a malloc'd copy of s that the caller frees.
 * @param s (Str)
 * @return (Str)
 */
static Str own(Str s) { return (Str){str_dupz(s), s.n}; }

/**
 * Append all headers of from to to.
 * @param to (Headers*)
 * @param from (const Headers*)
 * @return (void)
 */
static void copy(Headers* to, const Headers* from) {
    for (size_t i = 0; i < from->n; i++)
        headers_add(to, from->p[i].name, from->p[i].value);
}

/**
 * Drop a reference to a record, freeing it with the last; the lock guards the count.
 * @param r (Rec*)
 * @return (void)
 */
static void rec_unref(Rec* r) {
    if (r && !--r->refs)
        cache_rec_free(r);
}

/**
 * Remove the i-th record of a cache and take its size off the store.
 * @param s (Shelf*)
 * @param i (size_t)
 * @return (void)
 */
static void shelf_remove(Shelf* s, size_t i) {
    Rec* r = s->r.p[i];
    vec_remove(&s->r, i);
    s->in->size -= r->size;
    s->in->records--;
    if (r->path)
        cache_remove(r->path);
    rec_unref(r);
}

/**
 * Free the store of a browser that has ended once no cache points at it.
 * @param s (Store*)
 * @return (void)
 */
static void store_sweep(Store* s) {
    if (!s->over || s->shelves)
        return;
    vec_free(&s->s);
    free((char*)s->dir.p);
    free((char*)s->key.p);
    free(s->folder);
    free(s);
}

/**
 * Drop a reference to a cache; the last one frees it with its records.
 * @param s (Shelf*)
 * @return (void)
 */
static void shelf_unref(Shelf* s) {
    if (--s->refs)
        return;
    while (s->r.n)
        shelf_remove(s, s->r.n - 1);
    vec_free(&s->r);
    s->in->shelves--;
    store_sweep(s->in);
    free(s->path);
    free((char*)s->name.p);
    free(s);
}

/**
 * Find a cache of the store by name, or NULL.
 * @param s (Store*)
 * @param name (Str)
 * @return (Shelf*)
 */
static Shelf* shelf_find(Store* s, Str name) {
    for (size_t i = 0; i < s->s.n; i++)
        if (str_eq(s->s.p[i]->name, name))
            return s->s.p[i];
    return NULL;
}

/**
 * Append a new cache to a store.
 * @param s (Store*)
 * @param name (Str)
 * @return (Shelf*)
 */
static Shelf* shelf_new(Store* s, Str name) {
    Shelf* f = xcalloc(1, sizeof *f);
    f->refs  = 1;
    f->in    = s;
    f->name  = own(name);
    s->shelves++;
    vec_push(&s->s, f);
    return f;
}

/**
 * Take a cache out of its store; Cache objects that show it keep it.
 * @param s (Store*)
 * @param i (size_t)
 * @return (void)
 */
static void shelf_remove_at(Store* s, size_t i) {
    Shelf* f = s->s.p[i];
    vec_remove(&s->s, i);
    if (f->path)
        cache_remove(f->path);
    free(f->path);
    f->path = NULL;
    f->gone = true;
    shelf_unref(f);
}

/**
 * Put a record in the place that it has in its cache.
 * @param f (Shelf*)
 * @param r (Rec*) a reference
 * @return (void)
 */
static void shelf_add(Shelf* f, Rec* r) {
    size_t at = f->r.n;
    while (at && f->r.p[at - 1]->place > r->place)
        at--;
    vec_push(&f->r, r);
    for (size_t k = f->r.n - 1; k > at; k--)
        f->r.p[k] = f->r.p[k - 1];
    f->r.p[at] = r;
    f->in->size += r->size;
    f->in->records++;
}

/**
 * Read what the files of a store say.
 * @param s (Store*)
 * @return (void)
 */
static void store_load_files(Store* s) {
    CacheFiles v = {0};
    cache_scan(s->folder, s->key, &v);
    for (size_t i = 0; i < v.n; i++) {
        CacheFile* c = &v.p[i];
        Shelf* f     = shelf_find(s, c->shelf);
        s->last      = MAX(s->last, c->id);
        if (!c->rec->url.n) {
            f = f ? f : shelf_new(s, c->shelf);
            free(f->path);
            f->path      = c->rec->path;
            c->rec->path = NULL;
        }
        if (!c->rec->url.n || !f)
            rec_unref(c->rec);
        else {
            for (size_t k = f->r.n; k-- > 0;)
                if (f->r.p[k]->place == c->rec->place)
                    shelf_remove(f, k);
            shelf_add(f, c->rec);
        }
        free((char*)c->shelf.p);
    }
    s->held = s->held && !v.n;
    vec_free(&v);
}

/**
 * Write a cache, if it has no file yet but should have one.
 * @param f (Shelf*)
 * @return (bool) false when that failed
 */
static bool shelf_save(Shelf* f) {
    Store* s = f->in;
    if (!f->path && s->folder && !s->held && !f->gone)
        f->path = cache_write(s->folder, s->key, ++s->last, f->name, NULL);
    return f->path || !s->folder || s->held || f->gone;
}

/**
 * Write a record, if it should have a file, and let go of its body.
 * @param f (Shelf*) its cache
 * @param r (Rec*)
 * @return (bool) false when that failed
 */
static bool rec_save(Shelf* f, Rec* r) {
    Store* s = f->in;
    if (!s->folder || s->held || f->gone || r->path)
        return true;
    r->path = shelf_save(f) ? cache_write(s->folder, s->key, ++s->last, f->name, r) : NULL;
    if (r->path)
        buf_free(&r->body);
    return r->path;
}

/**
 * Write a store that was in memory, once that is allowed.
 * @param s (Store*)
 * @return (void)
 */
static void store_settle(Store* s) {
    if (!s->held || !cache_may_keep(s->dir, s->key))
        return;
    s->held = false;
    for (size_t i = 0; i < s->s.n; i++) {
        Shelf* f = s->s.p[i];
        bool ok  = shelf_save(f);
        for (size_t k = 0; k < f->r.n && ok; k++)
            ok = rec_save(f, f->r.p[k]);
    }
}

/**
 * Return the store of a storage key in a profile, made on demand; the caller holds the lock.
 * @param dir (Str) empty: none
 * @param of (Str) the storage key
 * @return (Store*)
 */
static Store* store_at(Str dir, Str of) {
    Buf k   = {0};
    Str key = of;
    if (dir.n)
        net_key_serial(&key);
    buf_puts(&k, dir);
    buf_putc(&k, '\n');
    buf_puts(&k, key);
    Store* s = map_get(&stores, buf_str(&k));
    if (!s) {
        s       = xcalloc(1, sizeof *s);
        s->dir  = own(dir);
        s->key  = own(key);
        s->held = dir.n || cache_is_away();
        s->last = 1;
        if (dir.n || cache_is_away()) {
            Buf folder = {0};
            cache_folder(dir, "caches", s->key, &folder);
            s->folder = folder.p;
            store_load_files(s);
        }
        map_set(&stores, buf_str(&k), s);
    }
    store_settle(s);
    buf_free(&k);
    return s;
}

/**
 * Return the store of the realm's storage key; the caller holds the lock.
 * @param w (Web*)
 * @return (Store*)
 */
static Store* store_of(Web* w) {
    Buf k = {0};
    web_storage_key(w, &k);
    Store* s = store_at(web_profile_dir(w), buf_str(&k));
    buf_free(&k);
    return s;
}

/**
 * Write the caches of a profile that waited until the user had been to a site.
 * @param dir (Str)
 * @return (void)
 */
void web_caches_keep(Str dir) {
    pthread_mutex_lock(&mu);
    for (size_t i = 0; dir.n && i < stores.cap; i++) {
        Store* s = stores.ents[i].used ? stores.ents[i].val : NULL;
        if (s && str_eq(s->dir, dir))
            store_settle(s);
    }
    pthread_mutex_unlock(&mu);
}

/**
 * Add up the caches of a store that are not deleted yet.
 * @param s (const Store*)
 * @param told (bool) for script: without what other origins sent, whose size is not to be told
 * @return (u64) bytes
 */
static u64 store_size(const Store* s, bool told) {
    u64 n = 0;
    for (size_t i = 0; i < s->s.n; i++)
        for (size_t k = 0; k < s->s.p[i]->r.n; k++) {
            const Rec* r = s->s.p[i]->r.p[k];
            bool opaque =
                r->type == WE_ResponseType_opaque || r->type == WE_ResponseType_opaqueredirect;
            n += told && opaque ? 0 : r->size;
        }
    return n;
}

/**
 * Return the bytes that the caches of a realm hold, for script.
 * @param w (Web*)
 * @return (u64)
 */
u64 web_caches_usage(Web* w) {
    pthread_mutex_lock(&mu);
    u64 n = store_size(store_of(w), true);
    pthread_mutex_unlock(&mu);
    return n;
}

/**
 * Return the bytes that the caches of a realm take from what its origin may keep.
 * @param w (Web*)
 * @return (u64)
 */
u64 web_caches_held(Web* w) {
    pthread_mutex_lock(&mu);
    u64 n = store_size(store_of(w), false);
    pthread_mutex_unlock(&mu);
    return n;
}

/**
 * Add up the caches of a site, or of every site when it is empty; drop deletes them too, and what
 * Cache objects still show is not found any more if it was in a file.
 * @param dir (Str) of the profile, empty for those in memory
 * @param serial (u32) of the browser
 * @param site (Str)
 * @param drop (bool)
 * @return (u64) bytes
 */
u64 web_caches_site(Str dir, u32 serial, Str site, bool drop) {
    u64 sum = 0;
    pthread_mutex_lock(&mu);
    for (size_t i = 0; i < stores.cap; i++) {
        Store* s = stores.ents[i].used ? stores.ents[i].val : NULL;
        if (!s || !str_eq(s->dir, dir) || !web_key_in(s->key, dir.n ? 0 : serial, site))
            continue;
        sum += !s->folder || s->held ? store_size(s, false) : 0;
        while (drop && s->s.n)
            shelf_remove_at(s, s->s.n - 1);
        s->held |= drop && s->folder;
    }
    if (drop && dir.n)
        sum += cache_files_site(dir, site, true);
    pthread_mutex_unlock(&mu);
    return drop || !dir.n ? sum : sum + cache_files_site(dir, site, false);
}

/**
 * Forget the caches of a browser that has ended, and which sites had any.
 * @param serial (u32)
 * @return (void)
 */
void web_caches_over(u32 serial) {
    pthread_mutex_lock(&mu);
    for (size_t i = 0; i < stores.cap;) {
        Store* s = stores.ents[i].used ? stores.ents[i].val : NULL;
        if (!s || s->dir.n || !web_key_in(s->key, serial, S(""))) {
            i++;
            continue;
        }
        while (s->s.n)
            shelf_remove_at(s, s->s.n - 1);
        Str key = own(stores.ents[i].key);
        map_del(&stores, key);
        free((char*)key.p);
        s->over = true;
        store_sweep(s);
        i = 0;
    }
    pthread_mutex_unlock(&mu);
}

typedef struct Query {
    Str method, url;
    const Headers* h;
    bool no_search, no_method, no_vary;
} Query;

/**
 * Return the part of u before the first at, or all of u.
 * @param u (Str)
 * @param at (char)
 * @return (Str)
 */
static Str cut(Str u, char at) {
    ptrdiff_t i = str_find_ch(u, at);
    return i < 0 ? u : str_sub(u, 0, (size_t)i);
}

typedef struct Vary {
    const Headers *a, *b;
    bool differs, star;
} Vary;

/**
 * Compare one header named by Vary between two requests, noting "*" and differences.
 * @param ud (void*)
 * @param name (Str)
 * @return (void)
 */
static void vary_cb(void* ud, Str name) {
    Vary* v = ud;
    Buf a = {0}, b = {0};
    if (str_eq(name, S("*")))
        v->star = true;
    headers_get_all(v->a, name, &a);
    headers_get_all(v->b, name, &b);
    v->differs |= !str_eq(buf_str(&a), buf_str(&b));
    buf_free(&a);
    buf_free(&b);
}

/**
 * Tell whether a record matches a query ("request matches cached item").
 * @param r (const Rec*)
 * @param q (const Query*)
 * @return (bool)
 */
static bool fits(const Rec* r, const Query* q) {
    if (!q->no_method && !str_eq(q->method, S("GET")))
        return false;
    Str a = cut(r->url, '#'), b = cut(q->url, '#');
    if (q->no_search) {
        a = cut(a, '?');
        b = cut(b, '?');
    }
    if (!str_eq(a, b))
        return false;
    if (q->no_vary || r->type == WE_ResponseType_opaque)
        return true;
    static const Headers none;
    Vary v = {&r->req, q->h ? q->h : &none, false, false};
    headers_split(&r->resp, S("Vary"), vary_cb, &v);
    return !v.differs && !v.star;
}

/**
 * Build a query from a request argument and CacheQueryOptions; false when it threw.
 * @param w (WCall*)
 * @param in (const WVal*)
 * @param opts (const WVal*)
 * @param q (Query*)
 * @return (bool)
 */
static bool query(WCall* w, const WVal* in, const WVal* opts, Query* q) {
    *q = (Query){0};
    if (opts) {
        const WVal* o = opts->dict;
        q->no_search  = o[WD_CacheQueryOptions_ignoreSearch].b;
        q->no_method  = o[WD_CacheQueryOptions_ignoreMethod].b;
        q->no_vary    = o[WD_CacheQueryOptions_ignoreVary].b;
    }
    JSValue r = web_request_from(w, in);
    if (js_is_exception(r))
        return false;
    keep(w, r);
    web_request_info(OP(r), &q->method, &q->url, &q->h);
    return true;
}

/**
 * Copy the body of a record.
 * @param r (const Rec*)
 * @param out (Buf*)
 * @return (bool) false: its file is gone
 */
static bool body_of(const Rec* r, Buf* out) {
    pthread_mutex_lock(&mu);
    bool there = r->path;
    if (!there)
        buf_puts(out, buf_str(&r->body));
    pthread_mutex_unlock(&mu);
    return !there || cache_body(r, out);
}

/**
 * Create a Response object from a record; undefined when its file is gone.
 * @param w (Web*)
 * @param r (const Rec*)
 * @return (JSValue)
 */
static JSValue answer(Web* w, const Rec* r) {
    Buf b = {0};
    if (!body_of(r, &b)) {
        buf_free(&b);
        return JS_UNDEFINED;
    }
    return web_response_make(
        w, &(WebRespInfo){r->status, r->type, r->redirected, r->text, r->resp_url, &r->resp},
        r->has_body ? &b : NULL);
}

typedef VEC(Rec*) Recs;

/**
 * Append referenced matches to out; q NULL takes all, first stops at one. Takes the lock.
 * @param s (Shelf*)
 * @param q (const Query*)
 * @param first (bool)
 * @param out (Recs*)
 * @return (void)
 */
static void pick(Shelf* s, const Query* q, bool first, Recs* out) {
    pthread_mutex_lock(&mu);
    for (size_t i = 0; i < s->r.n && !(first && out->n); i++)
        if (!q || fits(s->r.p[i], q)) {
            s->r.p[i]->refs++;
            vec_push(out, s->r.p[i]);
        }
    pthread_mutex_unlock(&mu);
}

/**
 * Release the records of a list from pick, and the list. Takes the lock.
 * @param l (Recs*)
 * @return (void)
 */
static void drop(Recs* l) {
    pthread_mutex_lock(&mu);
    for (size_t i = 0; i < l->n; i++)
        rec_unref(l->p[i]);
    pthread_mutex_unlock(&mu);
    vec_free(l);
}

typedef struct Cache {
    WebObj o;
    Shelf* s;
} Cache;

/**
 * Release the shelf of a collected Cache object.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void cache_done(JSRuntime* rt, void* p) {
    UNUSED(rt);
    Cache* c = p;
    if (!c->s)
        return;
    pthread_mutex_lock(&mu);
    shelf_unref(c->s);
    pthread_mutex_unlock(&mu);
}

WEB_CLASS(Cache, .finalize = cache_done);
#define SHELF (((Cache*)w->self)->s)

WEB_OP(Cache, match) {
    Query q;
    Recs l = {0};
    if (!query(w, &w->a[0], &w->a[1], &q))
        return JS_EXCEPTION;
    pick(SHELF, &q, true, &l);
    JSValue v = l.n ? answer(w->w, l.p[0]) : JS_UNDEFINED;
    drop(&l);
    return web_resolved(w->w, v);
}

/**
 * Tell whether an optional argument was given and is not undefined.
 * @param v (const WVal*)
 * @return (bool)
 */
static bool some(const WVal* v) { return v->has && v->kind != WT_UNDEF; }

WEB_OP(Cache, matchAll) {
    Query q;
    Recs l = {0};
    if (some(&w->a[0]) && !query(w, &w->a[0], &w->a[1], &q))
        return JS_EXCEPTION;
    pick(SHELF, some(&w->a[0]) ? &q : NULL, false, &l);
    JSValue a = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < l.n; i++) {
        JSValue v = answer(w->w, l.p[i]);
        if (!js_is_undefined(v))
            js_array_push(w->cx, a, v);
    }
    drop(&l);
    return web_resolved(w->w, web_frozen(w->w, a));
}

WEB_OP(Cache, keys) {
    Query q;
    Recs l = {0};
    if (some(&w->a[0]) && !query(w, &w->a[0], &w->a[1], &q))
        return JS_EXCEPTION;
    pick(SHELF, some(&w->a[0]) ? &q : NULL, false, &l);
    JSValue a = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < l.n; i++)
        js_array_push(w->cx, a, web_request_make(w->w, l.p[i]->method, l.p[i]->url, &l.p[i]->req));
    drop(&l);
    return web_resolved(w->w, web_frozen(w->w, a));
}

WEB_OP(Cache, delete) {
    Query q;
    bool any = false;
    if (!query(w, &w->a[0], &w->a[1], &q))
        return JS_EXCEPTION;
    Shelf* s = SHELF;
    pthread_mutex_lock(&mu);
    for (size_t i = s->r.n; i-- > 0;)
        if (fits(s->r.p[i], &q)) {
            shelf_remove(s, i);
            any = true;
        }
    pthread_mutex_unlock(&mu);
    web_kept(w->w);
    return web_resolved(w->w, js_bool(any));
}

typedef struct PutOp {
    WebState s;
    JSValue promise, cache;
    u32 left;
    bool over;
    Recs l;
} PutOp;

/**
 * Mark the promise and the Cache of a running put.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void put_trace(JSTracer* t, void* p) {
    PutOp* o = p;
    js_trace(t, o->promise);
    js_trace(t, o->cache);
}

/**
 * Release the records of a put operation.
 * @param p (void*)
 * @return (void)
 */
static void put_free(void* p) { drop(&((PutOp*)p)->l); }

/**
 * Reject the promise of a put with e, unless it is settled already.
 * @param w (Web*)
 * @param o (PutOp*)
 * @param e (JSValue)
 * @return (void)
 */
static void put_fail(Web* w, PutOp* o, JSValue e) {
    if (!o->over) {
        o->over = true;
        js_reject(w->cx, o->promise, e);
    }
}

/**
 * Store records at once, each in the place of the ones that it replaces.
 * @param s (Shelf*)
 * @param l (const Recs*)
 * @return (const char*) NULL, or the name of the error and then nothing is changed
 */
static const char* store_all(Shelf* s, const Recs* l) {
    u64 more = 0;
    for (size_t i = 0; i < l->n; i++) {
        l->p[i]->size = l->p[i]->body.n + l->p[i]->url.n + 512;
        more += l->p[i]->size;
        const Rec* r = l->p[i];
        for (size_t k = 0; k < i; k++)
            if (fits(l->p[k], &(Query){.method = r->method, .url = r->url, .h = &r->req}))
                return "InvalidStateError";
    }
    bool memory = !s->in->folder || s->in->held;
    f64 most    = WEB_QUOTA - (f64)web_idb_usage(s->in->dir, s->in->key);
    if (memory)
        most = MIN(most, MAX_MEMORY);
    if ((f64)(s->in->size + more) > most ||
        s->in->records + l->n + (size_t)s->in->shelves > MAX_FILES)
        return "QuotaExceededError";
    for (size_t i = 0; i < l->n; i++) {
        Rec* r   = l->p[i];
        Query q  = {.method = r->method, .url = r->url, .h = &r->req};
        r->place = ++s->in->last;
        for (size_t k = 0; k < s->r.n; k++)
            if (fits(s->r.p[k], &q)) {
                r->place = s->r.p[k]->place;
                break;
            }
        if (!rec_save(s, r))
            return "UnknownError";
    }
    for (size_t i = 0; i < l->n; i++) {
        Rec* r  = l->p[i];
        Query q = {.method = r->method, .url = r->url, .h = &r->req};
        for (size_t k = s->r.n; k-- > 0;)
            if (fits(s->r.p[k], &q))
                shelf_remove(s, k);
        r->refs++;
        shelf_add(s, r);
    }
    return NULL;
}

/**
 * Note one complete response; the last one stores all records at once and settles.
 * @param w (Web*)
 * @param o (PutOp*)
 * @return (void)
 */
static void put_done(Web* w, PutOp* o) {
    if (o->over || --o->left)
        return;
    o->over = true;
    pthread_mutex_lock(&mu);
    const char* bad = store_all(((Cache*)OP(o->cache))->s, &o->l);
    pthread_mutex_unlock(&mu);
    web_kept(w);
    if (bad)
        js_reject(w->cx, o->promise,
                  web_dom_exception(w, str_c(bad),
                                    *bad == 'Q'   ? S("Quota exceeded.")
                                    : *bad == 'I' ? S("There are duplicate requests.")
                                                  : S("The response could not be written.")));
    else
        js_resolve(w->cx, o->promise, JS_UNDEFINED);
}

/**
 * d: [op, index in l]
 * @param w (Web*)
 * @param d (JSValue)
 * @return (size_t)
 */
static size_t idx(Web* w, JSValue d) {
    f64 i = 0;
    js_to_number(w->cx, js_get_index(w->cx, d, 1), &i);
    return (size_t)i;
}

/**
 * Return the operation behind callback data d, and in *r the record d stands for.
 * @param w (Web*)
 * @param d (JSValue)
 * @param r (Rec**)
 * @return (PutOp*)
 */
static PutOp* put_of(Web* w, JSValue d, Rec** r) {
    PutOp* o = OP(js_get_index(w->cx, d, 0));
    *r       = o->l.p[idx(w, d)];
    return o;
}

/**
 * Body callback: the whole response body has arrived.
 * @param w (Web*)
 * @param d (JSValue)
 * @param bytes (Str)
 * @return (void)
 */
static void body_read(Web* w, JSValue d, Str bytes) {
    Rec* r;
    PutOp* o = put_of(w, d, &r);
    buf_puts(&r->body, bytes);
    put_done(w, o);
    HOLD(d);
}

/**
 * Body callback: reading the response body failed with e.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (void)
 */
static void body_bad(Web* w, JSValue d, JSValue e) {
    Rec* r;
    put_fail(w, put_of(w, d, &r), e);
    HOLD(d);
}

/**
 * Tell whether a Vary header contains "*".
 * @param h (const Headers*)
 * @return (bool)
 */
static bool vary_star(const Headers* h) {
    static const Headers none;
    Vary v = {&none, &none, false, false};
    headers_split(h, S("Vary"), vary_cb, &v);
    return v.star;
}

/**
 * The response for l[i] is there.
 * @param w (Web*)
 * @param o (PutOp*)
 * @param d (JSValue)
 * @param rv (JSValue)
 * @return (const char*) NULL, or why it cannot be kept
 */
static const char* take(Web* w, PutOp* o, JSValue d, JSValue rv) {
    Rec* r;
    put_of(w, d, &r);
    WebRespInfo i, seen;
    web_response_info(OP(rv), &seen);
    rv             = web_response_inside(rv);
    WebHasBody* hb = OP(rv);
    web_response_info(hb, &i);
    if (seen.status == 206)
        return "Partial response (status code 206) is unsupported";
    if (vary_star(seen.h))
        return "Vary header contains *";
    WebBody* b = hb->body ? OP(hb->body) : NULL;
    if (b && web_body_unusable(b))
        return "Response body is already used";
    r->status     = i.status;
    r->type       = seen.type;
    r->redirected = seen.redirected;
    r->text       = own(i.text);
    r->resp_url   = own(i.url);
    copy(&r->resp, i.h);
    if (!b) {
        put_done(w, o);
        return NULL;
    }
    r->has_body = true;
    web_read_all(w, web_body_stream(w, hb->body), body_read, body_bad, d);
    HOLD(rv);
    return NULL;
}

/**
 * Create an empty put operation in *out and return its promise.
 * @param w (WCall*)
 * @param out (PutOp**)
 * @return (JSValue)
 */
static JSValue put_new(WCall* w, PutOp** out) {
    PutOp* o = web_state_new(w->w, sizeof *o, put_trace, put_free);
    keep(w, o->s.self);
    o->promise = js_promise_new(w->cx);
    o->cache   = ((WebObj*)w->self)->self;
    *out       = o;
    return o->promise;
}

/**
 * Add a record for a request; returns the callback data [op, index] that stands for it.
 * @param w (WCall*)
 * @param o (PutOp*)
 * @param req (JSValue)
 * @return (JSValue)
 */
static JSValue put_add(WCall* w, PutOp* o, JSValue req) {
    Rec* r = xcalloc(1, sizeof *r);
    Str m, u;
    const Headers* h;
    web_request_info(OP(req), &m, &u, &h);
    r->refs   = 1;
    r->method = own(m);
    r->url    = own(u);
    copy(&r->req, h);
    vec_push(&o->l, r);
    o->left++;
    JSValue d = js_array(w->cx, NULL, 0);
    keep(w, d);
    js_array_push(w->cx, d, o->s.self);
    js_array_push(w->cx, d, js_int((i32)o->l.n - 1));
    return d;
}

/**
 * Tell whether a request is an http(s) GET; throws a TypeError otherwise.
 * @param w (WCall*)
 * @param req (JSValue)
 * @return (bool)
 */
static bool cachable(WCall* w, JSValue req) {
    Str m, u;
    const Headers* h;
    web_request_info(OP(req), &m, &u, &h);
    if (!str_starts(u, S("http:")) && !str_starts(u, S("https:"))) {
        web_type_error(w, "Request scheme '" STR_FMT "' is unsupported", STR_ARG(cut(u, ':')));
        return false;
    }
    if (!str_eq(m, S("GET"))) {
        web_type_error(w, "Request method '" STR_FMT "' is unsupported", STR_ARG(m));
        return false;
    }
    return true;
}

WEB_OP(Cache, put) {
    JSValue req = web_request_from(w, &w->a[0]);
    if (js_is_exception(req))
        return req;
    keep(w, req);
    if (!cachable(w, req))
        return JS_EXCEPTION;
    PutOp* o;
    JSValue p = put_new(w, &o), d = put_add(w, o, req);
    const char* bad = take(w->w, o, d, w->a[1].v);
    return bad ? web_type_error(w, "%s", bad) : p;
}

/**
 * Fetch callback of add(): store an ok response, fail the operation for any other.
 * @param w (Web*)
 * @param d (JSValue)
 * @param resp (JSValue)
 * @return (JSValue)
 */
static JSValue added(Web* w, JSValue d, JSValue resp) {
    Rec* r;
    PutOp* o = put_of(w, d, &r);
    if (o->over)
        return JS_UNDEFINED;
    WebRespInfo i;
    web_response_info(OP(resp), &i);
    const char* bad = i.status < 200 || i.status > 299 ? "Request failed" : take(w, o, d, resp);
    if (bad)
        put_fail(w, o, web_type_exception(w, "%s", bad));
    return JS_UNDEFINED;
}

/**
 * Fetch callback of add(): the request failed with e.
 * @param w (Web*)
 * @param d (JSValue)
 * @param e (JSValue)
 * @return (JSValue)
 */
static JSValue add_failed(Web* w, JSValue d, JSValue e) {
    Rec* r;
    put_fail(w, put_of(w, d, &r), e);
    return JS_UNDEFINED;
}

/**
 * Fetch n requests and store all responses or none; returns the promise, or throws.
 * @param w (WCall*)
 * @param v (const WVal*)
 * @param n (u32)
 * @return (JSValue)
 */
static JSValue add_all(WCall* w, const WVal* v, u32 n) {
    JSValue reqs = js_array(w->cx, NULL, 0), p;
    keep(w, reqs);
    for (u32 i = 0; i < n; i++) {
        JSValue r = web_request_from(w, &v[i]);
        if (js_is_exception(r))
            return r;
        js_array_push(w->cx, reqs, r);
        if (!cachable(w, r))
            return JS_EXCEPTION;
    }
    PutOp* o;
    p = put_new(w, &o);
    if (!n)
        js_resolve(w->cx, p, JS_UNDEFINED);
    JSValue ds = js_array(w->cx, NULL, 0);
    keep(w, ds);
    for (u32 i = 0; i < n; i++)
        js_array_push(w->cx, ds, put_add(w, o, js_get_index(w->cx, reqs, i)));
    for (u32 i = 0; i < n; i++)
        web_react(w->w, web_request_fetch(w->w, js_get_index(w->cx, reqs, i)), added, add_failed,
                  js_get_index(w->cx, ds, i));
    return p;
}

WEB_OP(Cache, add) { return add_all(w, &w->a[0], 1); }

WEB_OP(Cache, addAll) { return add_all(w, w->a[0].seq.v, w->a[0].seq.n); }

WEB_CLASS(CacheStorage, 0);

WEB_GET(WindowOrWorkerGlobalScope, caches) {
    Buf k = {0};
    web_storage_key(w->w, &k);
    bool opaque = str_eq(buf_str(&k), S("null")) || !k.n;
    buf_free(&k);
    if (opaque)
        return web_fail(w, "SecurityError",
                        "Cache storage is disabled because the context is sandboxed and lacks the "
                        "'allow-same-origin' flag.");
    return SELF(web_obj_new(w->w, WI_CacheStorage, sizeof(WebObj)));
}

WEB_OP(CacheStorage, open) {
    Cache* c  = web_obj_new(w->w, WI_Cache, sizeof *c);
    JSValue v = SELF(c);
    pthread_mutex_lock(&mu);
    Store* s = store_of(w->w);
    Shelf* f = shelf_find(s, w->a[0].s);
    if (!f && s->records + (size_t)s->shelves < MAX_FILES) {
        f = shelf_new(s, w->a[0].s);
        shelf_save(f);
    }
    if (f)
        f->refs++;
    c->s = f;
    pthread_mutex_unlock(&mu);
    return f ? web_resolved(w->w, v)
             : web_fail(w, "QuotaExceededError", "There are too many caches.");
}

WEB_OP(CacheStorage, has) {
    pthread_mutex_lock(&mu);
    bool has = shelf_find(store_of(w->w), w->a[0].s);
    pthread_mutex_unlock(&mu);
    return web_resolved(w->w, js_bool(has));
}

WEB_OP(CacheStorage, delete) {
    pthread_mutex_lock(&mu);
    Store* s = store_of(w->w);
    Shelf* f = shelf_find(s, w->a[0].s);
    for (size_t i = 0; f && i < s->s.n; i++)
        if (s->s.p[i] == f) {
            shelf_remove_at(s, i);
            break;
        }
    pthread_mutex_unlock(&mu);
    web_kept(w->w);
    return web_resolved(w->w, js_bool(f));
}

WEB_OP(CacheStorage, keys) {
    JSValue a = js_array(w->cx, NULL, 0);
    Buf names = {0};
    pthread_mutex_lock(&mu);
    Store* s = store_of(w->w);
    for (size_t i = 0; i < s->s.n; i++) {
        buf_put(&names, &s->s.p[i]->name.n, sizeof(size_t));
        buf_puts(&names, s->s.p[i]->name);
    }
    pthread_mutex_unlock(&mu);
    for (size_t at = 0; at < names.n;) {
        size_t n;
        memcpy(&n, names.p + at, sizeof n);
        at += sizeof n;
        js_array_push(w->cx, a, web_str(w->w, str_n(names.p + at, n)));
        at += n;
    }
    buf_free(&names);
    return web_resolved(w->w, a);
}

/**
 * Find the first match in the caches of a store; the caller holds the lock.
 * @param s (Store*)
 * @param name (Str) of the only cache to look in, or a NULL pointer for all
 * @param q (const Query*)
 * @param out (Recs*) gets it, referenced
 * @return (void)
 */
static void first_of(Store* s, Str name, const Query* q, Recs* out) {
    for (size_t i = 0; i < s->s.n && !out->n; i++) {
        Shelf* f = s->s.p[i];
        if (name.p && !str_eq(f->name, name))
            continue;
        for (size_t k = 0; k < f->r.n && !out->n; k++)
            if (fits(f->r.p[k], q)) {
                f->r.p[k]->refs++;
                vec_push(out, f->r.p[k]);
            }
    }
}

/**
 * Take from the caches what answers a request that a route sends there.
 * @param dir (Str) of the profile, or empty
 * @param key (Str) the storage key of the service worker
 * @param name (Str) of the cache, or empty for any
 * @param f (const NetFetch*)
 * @param head (SwUp*) gets what the response says of itself, in copies
 * @param body (Buf*)
 * @return (bool) false: there is none
 */
bool web_caches_route(Str dir, Str key, Str name, const NetFetch* f, SwUp* head, Buf* body) {
    static const Headers none;
    Query q = {.method = f->method.n ? f->method : S("GET"),
               .url    = f->url,
               .h      = f->headers ? f->headers : &none};
    Recs l  = {0};
    pthread_mutex_lock(&mu);
    first_of(store_at(dir, key), name.n ? name : (Str){0}, &q, &l);
    pthread_mutex_unlock(&mu);
    bool ok = l.n && body_of(l.p[0], body);
    if (ok) {
        const Rec* r     = l.p[0];
        head->status     = r->status;
        head->type       = r->type;
        head->redirected = r->redirected;
        head->text       = sw_own(r->text);
        head->url        = sw_own(r->resp_url);
        copy(&head->h, &r->resp);
    }
    drop(&l);
    return ok;
}

WEB_OP(CacheStorage, match) {
    Query q;
    Recs l = {0};
    if (!query(w, &w->a[0], NULL, &q))
        return JS_EXCEPTION;
    const WVal* o    = w->a[1].dict;
    q.no_search      = o[WD_MultiCacheQueryOptions_ignoreSearch].b;
    q.no_method      = o[WD_MultiCacheQueryOptions_ignoreMethod].b;
    q.no_vary        = o[WD_MultiCacheQueryOptions_ignoreVary].b;
    const WVal* name = &o[WD_MultiCacheQueryOptions_cacheName];
    pthread_mutex_lock(&mu);
    first_of(store_of(w->w), name->has ? name->s : (Str){0}, &q, &l);
    pthread_mutex_unlock(&mu);
    JSValue v = l.n ? answer(w->w, l.p[0]) : JS_UNDEFINED;
    drop(&l);
    return web_resolved(w->w, v);
}

/**
 * Describe a response for a tool.
 * @param f (const Shelf*)
 * @param r (const Rec*)
 * @return (WebCacheRow)
 */
static WebCacheRow row_of(const Shelf* f, const Rec* r) {
    return (WebCacheRow){.cache   = f->name,
                         .method  = r->method,
                         .url     = r->url,
                         .headers = &r->resp,
                         .id      = r->place,
                         .size    = r->size,
                         .status  = r->status};
}

/**
 * List the caches of a site, or what is in one of them.
 * @param w (Web*)
 * @param name (const Str*) NULL: list the caches
 * @param skip (u64)
 * @param most (u32)
 * @param fn (void (*)(void* ud, const WebCacheRow* r)) must not ask for caches itself
 * @param ud (void*)
 * @return (void)
 */
void web_look_caches(Web* w, const Str* name, u64 skip, u32 most,
                     void (*fn)(void* ud, const WebCacheRow* r), void* ud) {
    pthread_mutex_lock(&mu);
    Store* s       = store_of(w);
    const Shelf* f = name ? shelf_find(s, *name) : NULL;
    for (size_t i = 0; !name && i < s->s.n; i++)
        fn(ud, &(WebCacheRow){.cache = s->s.p[i]->name, .size = s->s.p[i]->r.n});
    for (u64 i = skip; f && i < f->r.n && i - skip < most; i++) {
        const WebCacheRow row = row_of(f, f->r.p[i]);
        fn(ud, &row);
    }
    pthread_mutex_unlock(&mu);
}

/**
 * Append the body of a response in a cache.
 * @param w (Web*)
 * @param cache (Str)
 * @param id (u64) WebCacheRow.id
 * @param body (Buf*)
 * @return (bool) false when it is not there
 */
bool web_look_cached(Web* w, Str cache, u64 id, Buf* body) {
    bool ok = false;
    pthread_mutex_lock(&mu);
    const Shelf* f = shelf_find(store_of(w), cache);
    for (size_t i = 0; f && i < f->r.n && !ok; i++) {
        const Rec* r = f->r.p[i];
        if (r->place != id)
            continue;
        ok = !r->path || cache_body(r, body);
        if (!r->path)
            buf_puts(body, buf_str(&r->body));
    }
    pthread_mutex_unlock(&mu);
    return ok;
}

/**
 * Delete a response from a cache, or a cache.
 * @param w (Web*)
 * @param cache (Str)
 * @param id (const u64*) NULL: the cache
 * @return (bool) false when it is not there
 */
bool web_drop_cached(Web* w, Str cache, const u64* id) {
    bool ok = false;
    pthread_mutex_lock(&mu);
    Store* s = store_of(w);
    Shelf* f = shelf_find(s, cache);
    for (size_t i = 0; f && id && i < f->r.n && !ok; i++)
        if (f->r.p[i]->place == *id) {
            shelf_remove(f, i);
            ok = true;
        }
    for (size_t i = 0; f && !id && i < s->s.n && !ok; i++)
        if (s->s.p[i] == f) {
            shelf_remove_at(s, i);
            ok = true;
        }
    pthread_mutex_unlock(&mu);
    return ok;
}
