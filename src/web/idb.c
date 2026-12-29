#include "idb.h"

typedef enum {
    OP_PUT,
    OP_ADD,
    OP_GET,
    OP_GET_KEY,
    OP_ALL,
    OP_ALL_KEYS,
    OP_ALL_RECORDS,
    OP_COUNT,
    OP_DELETE,
    OP_CLEAR,
    OP_CURSOR,
    OP_BUILD
} OpKind;

typedef struct Op {
    u8 kind;
    bool has_key;
    int dir;
    u32 count;
    Store* s;
    Index* ix;
    JSValue req, src, cur;
    Buf key, pk, val;
    Range r;
} Op;

typedef struct Req {
    WebTarget t;
    JSValue result, error, source, tx;
    bool done, waiting;
    OpenReq* open;
} Req;

typedef struct DbObj {
    WebTarget t;
    Conn* conn;
    JSValue change, names, name;
    u64 version;
    bool closed;
} DbObj;

typedef struct TxObj {
    WebTarget t;
    Tx* tx;
    JSValue db, error, names, open;
    int mode, durability;
    bool active, started, committing, finished, posted;
    VEC(Op) q;
    size_t head;
    VEC(JSValue) stores, failed;
} TxObj;

typedef struct StoreObj {
    WebObj o;
    Store* s;
    JSValue tx, path;
    VEC(JSValue) ix;
} StoreObj;

typedef struct IndexObj {
    WebObj o;
    Index* ix;
    JSValue store, path;
} IndexObj;

typedef struct CurObj {
    WebObj o;
    JSValue source, req, key, pk, val;
    int dir;
    bool got, key_only;
    Buf at;
    u32 split;
    Range r;
} CurObj;

typedef struct RangeObj {
    WebObj o;
    Buf lo, hi;
    JSValue lower, upper;
    bool has_lo, has_hi, lo_open, hi_open;
} RangeObj;

typedef struct RecObj {
    WebObj o;
    JSValue key, pk, val;
} RecObj;

typedef struct Live {
    u64 id;
    void* o;
} Live;

struct WebIdb {
    VEC(Live) live;
    VEC(TxObj*) fresh;
};

/**
 * Return the IndexedDB state of a window or worker, made on first use.
 * @param w (Web*)
 * @return (struct WebIdb*)
 */
static struct WebIdb* state(Web* w) {
    if (!w->idb)
        w->idb = xcalloc(1, sizeof *w->idb);
    return w->idb;
}

/**
 * Register o as the receiver of messages for id, and keep it alive.
 * @param w (Web*)
 * @param id (u64)
 * @param o (void*)
 * @return (void)
 */
static void enlist(Web* w, u64 id, void* o) {
    vec_push(&state(w)->live, (Live){id, o});
    web_keep(w, o);
}

/**
 * Return the object that messages for id go to, or NULL.
 * @param w (Web*)
 * @param id (u64)
 * @return (void*)
 */
static void* find(Web* w, u64 id) {
    for (size_t i = 0; w->idb && i < w->idb->live.n; i++)
        if (w->idb->live.p[i].id == id)
            return w->idb->live.p[i].o;
    return NULL;
}

/**
 * End what enlist() did for o.
 * @param w (Web*)
 * @param o (void*)
 * @return (void)
 */
static void delist(Web* w, void* o) {
    for (size_t i = 0; w->idb && i < w->idb->live.n; i++)
        if (w->idb->live.p[i].o == o) {
            vec_remove(&w->idb->live, i);
            web_unkeep(w, o);
            return;
        }
}

/**
 * Free the bounds of a range.
 * @param r (Range*)
 * @return (void)
 */
static void ranges_free(Range* r) {
    buf_free(&r->lo);
    buf_free(&r->hi);
}

/**
 * Free the buffers of a queued operation.
 * @param o (Op*)
 * @return (void)
 */
static void op_free(Op* o) {
    buf_free(&o->key);
    buf_free(&o->pk);
    buf_free(&o->val);
    ranges_free(&o->r);
}

/**
 * Tracer of IDBRequest: result, error, source and transaction.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void req_trace(JSTracer* t, void* p) {
    Req* r = p;
    js_trace(t, r->result);
    js_trace(t, r->error);
    js_trace(t, r->source);
    js_trace(t, r->tx);
}

/**
 * Tracer of IDBDatabase: upgrade transaction and names.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void db_trace(JSTracer* t, void* p) {
    DbObj* d = p;
    js_trace(t, d->change);
    js_trace(t, d->names);
    js_trace(t, d->name);
}

/**
 * Finalizer of IDBDatabase: close and free its connection.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void db_finalize(JSRuntime* rt, void* p) {
    DbObj* d = p;
    if (!d->conn)
        return;
    idb_lock();
    if (!d->conn->gone)
        idb_conn_close(d->conn);
    idb_unlock();
    idb_conn_free(d->conn);
}

/**
 * Tracer of IDBTransaction: database, stores, and what its queued operations need.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void tx_trace(JSTracer* t, void* p) {
    TxObj* x = p;
    js_trace(t, x->db);
    js_trace(t, x->error);
    js_trace(t, x->names);
    js_trace(t, x->open);
    for (size_t i = x->head; i < x->q.n; i++) {
        js_trace(t, x->q.p[i].req);
        js_trace(t, x->q.p[i].src);
        js_trace(t, x->q.p[i].cur);
    }
    for (size_t i = 0; i < x->stores.n; i++)
        js_trace(t, x->stores.p[i]);
    for (size_t i = 0; i < x->failed.n; i++)
        js_trace(t, x->failed.p[i]);
}

/**
 * Finalizer of IDBTransaction: free the queue and the lists.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void tx_finalize(JSRuntime* rt, void* p) {
    TxObj* x = p;
    for (size_t i = x->head; i < x->q.n; i++)
        op_free(&x->q.p[i]);
    vec_free(&x->q);
    vec_free(&x->stores);
    vec_free(&x->failed);
}

/**
 * Tracer of IDBObjectStore: transaction, key path and index objects.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void store_trace(JSTracer* t, void* p) {
    StoreObj* s = p;
    js_trace(t, s->tx);
    js_trace(t, s->path);
    for (size_t i = 0; i < s->ix.n; i++)
        js_trace(t, s->ix.p[i]);
}

/**
 * Finalizer of IDBObjectStore: drop the reference to the store.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void store_finalize(JSRuntime* rt, void* p) {
    StoreObj* s = p;
    idb_store_unref(s->s);
    vec_free(&s->ix);
}

/**
 * Tracer of IDBIndex: store object and key path.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void index_trace(JSTracer* t, void* p) {
    IndexObj* x = p;
    js_trace(t, x->store);
    js_trace(t, x->path);
}

/**
 * Finalizer of IDBIndex: drop the reference to the index.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void index_finalize(JSRuntime* rt, void* p) { idb_index_unref(((IndexObj*)p)->ix); }

/**
 * Tracer of IDBCursor: source, request, keys and value.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void cur_trace(JSTracer* t, void* p) {
    CurObj* c = p;
    js_trace(t, c->source);
    js_trace(t, c->req);
    js_trace(t, c->key);
    js_trace(t, c->pk);
    js_trace(t, c->val);
}

/**
 * Finalizer of IDBCursor: free position and range.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void cur_finalize(JSRuntime* rt, void* p) {
    CurObj* c = p;
    buf_free(&c->at);
    ranges_free(&c->r);
}

/**
 * Tracer of IDBKeyRange: the bounds as JS values.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void range_trace(JSTracer* t, void* p) {
    js_trace(t, ((RangeObj*)p)->lower);
    js_trace(t, ((RangeObj*)p)->upper);
}

/**
 * Finalizer of IDBKeyRange: free the encoded bounds.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void range_finalize(JSRuntime* rt, void* p) {
    RangeObj* r = p;
    buf_free(&r->lo);
    buf_free(&r->hi);
}

/**
 * Tracer of IDBRecord: keys and value.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void rec_trace(JSTracer* t, void* p) {
    RecObj* r = p;
    js_trace(t, r->key);
    js_trace(t, r->pk);
    js_trace(t, r->val);
}

WEB_CLASS(IDBFactory, .trace = NULL);
WEB_CLASS(IDBRequest, .trace = req_trace);
WEB_CLASS(IDBOpenDBRequest, .trace = req_trace);
WEB_CLASS(IDBDatabase, .trace = db_trace, .finalize = db_finalize);
WEB_CLASS(IDBTransaction, .trace = tx_trace, .finalize = tx_finalize);
WEB_CLASS(IDBObjectStore, .trace = store_trace, .finalize = store_finalize);
WEB_CLASS(IDBIndex, .trace = index_trace, .finalize = index_finalize);
WEB_CLASS(IDBCursor, .trace = cur_trace, .finalize = cur_finalize);
WEB_CLASS(IDBCursorWithValue, .trace = cur_trace, .finalize = cur_finalize);
WEB_CLASS(IDBKeyRange, .trace = range_trace, .finalize = range_finalize);
WEB_CLASS(IDBRecord, .trace = rec_trace);
WEB_EXPOSE(IDBVersionChangeEvent, IDBGetAllOptions)

/**
 * "Get the parent" of an event target: request, transaction, database; 0 for none.
 * @param v (JSValue)
 * @return (JSValue)
 */
JSValue web_idb_parent(JSValue v) {
    WebIfaceId id = web_iface_of(v);
    if (web_is_a(id, WI_IDBRequest))
        return ((Req*)OP(v))->tx;
    return id == WI_IDBTransaction ? ((TxObj*)OP(v))->db : 0;
}

typedef VEC(Str) Names;

/**
 * Compare two Str, for sorting.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_name(const void* a, const void* b) { return str_cmp(*(const Str*)a, *(const Str*)b); }

/**
 * Append a copy of s to a list of names.
 * @param l (Names*)
 * @param s (Str)
 * @return (void)
 */
static void add_name(Names* l, Str s) { vec_push(l, str_n(str_dupz(s), s.n)); }

/**
 * Make a sorted DOMStringList from l and free l.
 * @param w (Web*)
 * @param l (Names*)
 * @return (JSValue)
 */
static JSValue names_js(Web* w, Names* l) {
    JSValue a = js_array(w->cx, NULL, 0);
    if (l->n)
        qsort(l->p, l->n, sizeof(Str), by_name);
    for (size_t i = 0; i < l->n; i++) {
        js_array_push(w->cx, a, web_str(w, l->p[i]));
        free((char*)l->p[i].p);
    }
    vec_free(l);
    return web_string_list(w, a);
}

/**
 * Return the sorted names of the object stores, frozen once the connection is closed.
 * @param w (Web*)
 * @param d (DbObj*)
 * @return (JSValue)
 */
static JSValue db_names(Web* w, DbObj* d) {
    if (d->names)
        return d->names;
    Names l = {0};
    idb_lock();
    if (!d->conn->gone)
        for (size_t i = 0; i < d->conn->db->stores.n; i++)
            add_name(&l, d->conn->db->stores.p[i]->name);
    idb_unlock();
    return names_js(w, &l);
}

/**
 * Make a JS string from a name that another thread may be changing.
 * @param w (Web*)
 * @param name (const Str*)
 * @return (JSValue)
 */
static JSValue name_js(Web* w, const Str* name) {
    Buf b = {0};
    idb_lock();
    buf_puts(&b, *name);
    idb_unlock();
    JSValue v = web_str(w, b.p ? buf_str(&b) : S(""));
    buf_free(&b);
    return v;
}

/**
 * Set b to a bound just after key, and after key followed by any primary key.
 * @param b (Buf*)
 * @param key (Str)
 * @return (void)
 */
static void above(Buf* b, Str key) {
    b->n = 0;
    buf_puts(b, key);
    buf_putc(b, (char)0xFF);
}

/**
 * Set r to the range that holds just key, followed by any primary key.
 * @param r (Range*)
 * @param key (Str)
 * @return (void)
 */
static void only(Range* r, Str key) {
    r->has_lo = r->has_hi = true;
    r->lo.n               = 0;
    buf_puts(&r->lo, key);
    above(&r->hi, key);
}

/**
 * Throw DataError for an invalid key, unless an exception is pending already.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue data_error(WCall* w) {
    return js_has_exception(w->cx) ? JS_EXCEPTION
                                   : web_fail(w, "DataError", "The parameter is not a valid key.");
}

/**
 * Turn a key range object into a half-open range over encoded keys.
 * @param out (Range*)
 * @param r (const RangeObj*)
 * @return (void)
 */
static void copy_range(Range* out, const RangeObj* r) {
    out->has_lo = r->has_lo;
    out->has_hi = r->has_hi;
    if (r->has_lo) {
        if (r->lo_open)
            above(&out->lo, buf_str(&r->lo));
        else
            buf_puts(&out->lo, buf_str(&r->lo));
    }
    if (r->has_hi) {
        if (r->hi_open)
            buf_puts(&out->hi, buf_str(&r->hi));
        else
            above(&out->hi, buf_str(&r->hi));
    }
}

/**
 * "Convert a value to a key range", where null may mean everything; false when it threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param may_be_null (bool)
 * @param out (Range*)
 * @return (bool)
 */
static bool range_of(WCall* w, JSValue v, bool may_be_null, Range* out) {
    RangeObj* r = web_unwrap(v, WI_IDBKeyRange);
    if (r) {
        copy_range(out, r);
        return true;
    }
    if (js_is_nullish(v)) {
        if (may_be_null)
            return true;
        web_fail(w, "DataError", "No key or key range specified.");
        return false;
    }
    Buf k   = {0};
    bool ok = idb_key(w->cx, v, &k, 0);
    if (ok)
        only(out, buf_str(&k));
    else
        data_error(w);
    buf_free(&k);
    return ok;
}

/**
 * Make an IDBKeyRange; DataError for invalid keys and for bounds that exclude everything.
 * @param w (WCall*)
 * @param lo (JSValue)
 * @param hi (JSValue)
 * @param has_lo (bool)
 * @param has_hi (bool)
 * @param lo_open (bool)
 * @param hi_open (bool)
 * @return (JSValue)
 */
static JSValue new_range(WCall* w, JSValue lo, JSValue hi, bool has_lo, bool has_hi, bool lo_open,
                         bool hi_open) {
    Buf a = {0}, b = {0};
    if ((has_lo && !idb_key(w->cx, lo, &a, 0)) || (has_hi && !idb_key(w->cx, hi, &b, 0))) {
        data_error(w);
        goto fail;
    }
    if (has_lo && has_hi) {
        int c = str_cmp(buf_str(&a), buf_str(&b));
        if (c > 0) {
            web_fail(w, "DataError", "The lower key is greater than the upper key.");
            goto fail;
        }
        if (!c && (lo_open || hi_open)) {
            web_fail(w, "DataError",
                     "The lower key and upper key are equal and one of the bounds is open.");
            goto fail;
        }
    }
    RangeObj* r  = web_obj_new(w->w, WI_IDBKeyRange, sizeof *r);
    JSValue self = r->o.self;
    r->lo        = a;
    r->hi        = b;
    r->has_lo    = has_lo;
    r->has_hi    = has_hi;
    r->lo_open   = lo_open;
    r->hi_open   = hi_open;
    r->lower = r->upper = JS_UNDEFINED;
    if (has_lo)
        r->lower = idb_key_js(w->w, buf_str(&a));
    if (has_hi)
        r->upper = idb_key_js(w->w, buf_str(&b));
    return self;
fail:
    buf_free(&a);
    buf_free(&b);
    return JS_EXCEPTION;
}

WEB_OP(IDBKeyRange, only) { return new_range(w, w->a[0].v, w->a[0].v, true, true, false, false); }

WEB_OP(IDBKeyRange, lowerBound) { return new_range(w, w->a[0].v, 0, true, false, w->a[1].b, true); }

WEB_OP(IDBKeyRange, upperBound) { return new_range(w, 0, w->a[0].v, false, true, true, w->a[1].b); }

WEB_OP(IDBKeyRange, bound) {
    return new_range(w, w->a[0].v, w->a[1].v, true, true, w->a[2].b, w->a[3].b);
}

#define RANGE ((RangeObj*)w->self)

WEB_GET(IDBKeyRange, lower) { return RANGE->lower; }

WEB_GET(IDBKeyRange, upper) { return RANGE->upper; }

WEB_GET(IDBKeyRange, lowerOpen) { return js_bool(RANGE->lo_open); }

WEB_GET(IDBKeyRange, upperOpen) { return js_bool(RANGE->hi_open); }

/**
 * Tell whether the encoded key k lies in r.
 * @param r (const Range*)
 * @param k (Str)
 * @return (bool)
 */
static bool inside(const Range* r, Str k) {
    return (!r->has_lo || str_cmp(k, buf_str(&r->lo)) >= 0) &&
           (!r->has_hi || str_cmp(k, buf_str(&r->hi)) < 0);
}

WEB_OP(IDBKeyRange, includes) {
    Buf k = {0};
    if (!idb_key(w->cx, w->a[0].v, &k, 0)) {
        buf_free(&k);
        return data_error(w);
    }
    Range r = {0};
    copy_range(&r, RANGE);
    bool in = inside(&r, buf_str(&k));
    buf_free(&k);
    ranges_free(&r);
    return js_bool(in);
}

/**
 * Make a pending request of this interface with a source and a transaction.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @param source (JSValue)
 * @param tx (JSValue)
 * @return (Req*)
 */
static Req* req_new(Web* w, WebIfaceId id, JSValue source, JSValue tx) {
    Req* r    = web_obj_new(w, id, sizeof *r);
    r->result = JS_UNDEFINED;
    r->error  = JS_NULL;
    r->source = source;
    r->tx     = tx;
    return r;
}

/**
 * Make an AbortError object without throwing it.
 * @param w (Web*)
 * @param msg (const char*)
 * @return (JSValue)
 */
static JSValue abort_error(Web* w, const char* msg) {
    return web_dom_exception(w, S("AbortError"), str_c(msg));
}

/**
 * Count an open request as background work of the window while it waits for the store.
 * @param w (Web*)
 * @param r (Req*)
 * @param on (bool)
 * @return (void)
 */
static void waiting(Web* w, Req* r, bool on) {
    if (r->waiting != on) {
        r->waiting = on;
        web_background(w, on ? 1 : -1);
    }
}

/**
 * Dispatch an event; false when it was cancelled. threw, if given: a listener threw.
 * @param w (Web*)
 * @param target (JSValue)
 * @param type (const char*)
 * @param bubbles (bool)
 * @param cancelable (bool)
 * @param threw (bool*)
 * @return (bool)
 */
static bool fire(Web* w, JSValue target, const char* type, bool bubbles, bool cancelable,
                 bool* threw) {
    WebEvent* e = web_event_new(w, WI_Event, str_c(type),
                                (EventInit){.bubbles = bubbles, .cancelable = cancelable});
    JSValue ev  = e->o.self;
    bool r      = web_dispatch(w, target, e);
    if (threw)
        *threw = e->threw;
    HOLD(ev);
    return r;
}

/**
 * Dispatch an IDBVersionChangeEvent; without has_new its newVersion is null.
 * @param w (Web*)
 * @param target (JSValue)
 * @param type (const char*)
 * @param old (u64)
 * @param now (u64)
 * @param has_new (bool)
 * @param threw (bool*)
 * @return (bool)
 */
static bool fire_version(Web* w, JSValue target, const char* type, u64 old, u64 now, bool has_new,
                         bool* threw) {
    WebEvent* e = web_event_new(w, WI_IDBVersionChangeEvent, str_c(type), (EventInit){0});
    JSValue ev  = e->o.self;
    web_event_set(e, "oldVersion", js_number((f64)old));
    web_event_set(e, "newVersion", has_new ? js_number((f64)now) : JS_NULL);
    bool r = web_dispatch(w, target, e);
    if (threw)
        *threw = e->threw;
    HOLD(ev);
    return r;
}

WEB_GET(IDBRequest, result) {
    Req* r = w->self;
    return r->done ? r->result : web_fail(w, "InvalidStateError", "The request has not finished.");
}

WEB_GET(IDBRequest, error) {
    Req* r = w->self;
    return r->done ? r->error : web_fail(w, "InvalidStateError", "The request has not finished.");
}

WEB_GET(IDBRequest, source) {
    JSValue v = ((Req*)w->self)->source;
    return v ? v : JS_NULL;
}

WEB_GET(IDBRequest, transaction) {
    JSValue v = ((Req*)w->self)->tx;
    return v ? v : JS_NULL;
}

WEB_GET(IDBRequest, readyState) {
    return web_str(w->w, ((Req*)w->self)->done ? S("done") : S("pending"));
}

static void run(Web* w, JSValue v, void* ud);

/**
 * Post the task that runs a started transaction, unless one is under way.
 * @param w (Web*)
 * @param t (TxObj*)
 * @return (void)
 */
static void schedule(Web* w, TxObj* t) {
    if (t->started && !t->posted && !t->finished) {
        t->posted = true;
        web_post_task(w, run, SELF(t), NULL, 0);
    }
}

/**
 * Make the IDBTransaction for tx and register it for messages.
 * @param w (Web*)
 * @param tx (Tx*)
 * @param db (JSValue)
 * @param mode (int)
 * @return (TxObj*)
 */
static TxObj* tx_obj(Web* w, Tx* tx, JSValue db, int mode) {
    TxObj* t = web_obj_new(w, WI_IDBTransaction, sizeof *t);
    t->tx    = tx;
    t->db    = db;
    t->mode  = mode;
    t->error = JS_NULL;
    enlist(w, tx->id, t);
    web_background(w, 1);
    return t;
}

/**
 * Make the transactions created since the last microtask checkpoint inactive.
 * @param w (Web*)
 * @return (void)
 */
void web_idb_checkpoint(Web* w) {
    if (w->idb) {
        for (size_t i = 0; i < w->idb->fresh.n; i++)
            w->idb->fresh.p[i]->active = false;
        w->idb->fresh.n = 0;
    }
}

/**
 * Close a connection from script; its list of store names stays as it is.
 * @param w (Web*)
 * @param d (DbObj*)
 * @return (void)
 */
static void close_db(Web* w, DbObj* d) {
    if (d->closed)
        return;
    d->names  = db_names(w, d);
    d->closed = true;
    idb_lock();
    idb_conn_close(d->conn);
    idb_unlock();
    delist(w, d);
}

/**
 * Mark an open request as done and let the next request for its database go on.
 * @param w (Web*)
 * @param r (Req*)
 * @return (void)
 */
static void open_done(Web* w, Req* r) {
    idb_lock();
    idb_open_over(r->open);
    idb_unlock();
    r->open = NULL;
    waiting(w, r, false);
    r->done = true;
    delist(w, r);
}

/**
 * End an open request with a DOMException and fire `error`.
 * @param w (Web*)
 * @param r (Req*)
 * @param name (const char*)
 * @param msg (const char*)
 * @return (void)
 */
static void open_failed(Web* w, Req* r, const char* name, const char* msg) {
    JSValue self = SELF(r);
    r->result    = JS_UNDEFINED;
    r->error     = web_dom_exception(w, str_c(name), str_c(msg));
    r->tx        = 0;
    open_done(w, r);
    fire(w, self, "error", true, true, NULL);
    HOLD(self);
}

/**
 * After an upgrade transaction, settle its open request: success, or an AbortError.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param ok (bool)
 * @return (void)
 */
static void upgrade_over(Web* w, TxObj* t, bool ok) {
    if (!t->open)
        return;
    JSValue rv = t->open, dv = t->db;
    Req* r    = OP(rv);
    DbObj* d  = OP(dv);
    t->open   = 0;
    d->change = 0;
    if (ok && !d->closed) {
        r->tx = 0;
        open_done(w, r);
        fire(w, rv, "success", false, false, NULL);
    } else {
        close_db(w, d);
        open_failed(w, r, "AbortError",
                    ok ? "The connection was closed."
                       : "Version change transaction was aborted in upgradeneeded event handler.");
    }
    HOLD(rv);
    HOLD(dv);
}

/**
 * Mark a transaction as finished; its Tx is gone.
 * @param w (Web*)
 * @param t (TxObj*)
 * @return (void)
 */
static void tx_done(Web* w, TxObj* t) {
    t->finished = true;
    t->active   = false;
    t->tx       = NULL;
    web_background(w, -1);
}

/**
 * Task: fail the open requests of an aborted transaction, then fire `abort`.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void aborted(Web* w, JSValue tv, void* ud) {
    TxObj* t = OP(tv);
    for (size_t i = 0; i < t->failed.n; i++) {
        JSValue rv = t->failed.p[i];
        Req* r     = OP(rv);
        r->done    = true;
        r->result  = JS_UNDEFINED;
        r->error =
            abort_error(w, "The transaction was aborted, so the request cannot be fulfilled.");
        fire(w, rv, "error", true, true, NULL);
        if (w->dead)
            return;
    }
    t->failed.n = 0;
    delist(w, t);
    if (t->open)
        ((DbObj*)OP(t->db))->change = 0;
    fire(w, tv, "abort", true, false, NULL);
    if (!w->dead)
        upgrade_over(w, t, false);
    HOLD(tv);
}

/**
 * "Abort a transaction" with an error object, or 0 for none; events follow in a task.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param error (JSValue)
 * @return (void)
 */
static void abort_tx(Web* w, TxObj* t, JSValue error) {
    if (t->finished)
        return;
    if (t->mode == TX_CHANGE)
        ((DbObj*)OP(t->db))->version = t->tx->old_version;
    idb_lock();
    idb_tx_abort(t->tx);
    idb_unlock();
    tx_done(w, t);
    if (error)
        t->error = error;
    for (size_t i = t->head; i < t->q.n; i++) {
        if (t->q.p[i].req)
            vec_push(&t->failed, t->q.p[i].req);
        op_free(&t->q.p[i]);
    }
    t->q.n = t->head = 0;
    web_post_task(w, aborted, SELF(t), NULL, 0);
}

/**
 * Tell whether an origin keeps more than it may, once a transaction is written: all its databases
 * and caches count.
 * @param w (Web*)
 * @param t (const Tx*)
 * @return (bool)
 */
static bool over_quota(Web* w, const Tx* t) {
    Db* db = t->db;

    enum { STEP = 1 << 20 };

    idb_lock();
    idb_count_bytes(db);
    bool look = db->bytes >= db->sure && db->bytes > t->from;
    idb_unlock();
    if (!look)
        return false;
    u64 caches = web_caches_held(w);
    idb_lock();
    bool over = (f64)(db->bytes + idb_others(db) + caches) > WEB_QUOTA;
    db->sure  = over ? 0 : db->bytes + STEP;
    idb_unlock();
    return over;
}

/**
 * "Commit a transaction" and fire `complete`; aborts it when over quota or not writable.
 * @param w (Web*)
 * @param t (TxObj*)
 * @return (void)
 */
static void commit_tx(Web* w, TxObj* t) {
    JSValue self = SELF(t);
    bool full    = t->mode != TX_RO && over_quota(w, t->tx);
    idb_lock();
    bool ok = !full && idb_tx_commit(t->tx);
    idb_unlock();
    if (!ok) {
        abort_tx(w, t,
                 web_dom_exception(w, full ? S("QuotaExceededError") : S("UnknownError"),
                                   full ? S("The database has reached the storage quota.")
                                        : S("The transaction could not be written to disk.")));
        return;
    }
    if (t->mode != TX_RO)
        web_kept(w);
    tx_done(w, t);
    delist(w, t);
    if (t->open)
        ((DbObj*)OP(t->db))->change = 0;
    fire(w, self, "complete", false, false, NULL);
    if (!w->dead)
        upgrade_over(w, t, true);
    HOLD(self);
}

#define TX ((TxObj*)w->self)

WEB_GET(IDBTransaction, objectStoreNames) {
    return TX->names ? TX->names : db_names(w->w, OP(TX->db));
}

WEB_GET(IDBTransaction, mode) {
    static const char* const m[] = {"readonly", "readwrite", "versionchange"};
    return web_str(w->w, str_c(m[TX->mode]));
}

WEB_GET(IDBTransaction, durability) {
    static const char* const m[] = {"default", "strict", "relaxed"};
    return web_str(w->w, str_c(m[TX->durability]));
}

WEB_GET(IDBTransaction, db) { return TX->db; }

WEB_GET(IDBTransaction, error) { return TX->error; }

WEB_OP(IDBTransaction, abort) {
    if (TX->finished || TX->committing)
        return web_fail(w, "InvalidStateError", "The transaction has %s.",
                        TX->finished ? "finished" : "already started committing");
    abort_tx(w->w, TX, 0);
    return JS_UNDEFINED;
}

WEB_OP(IDBTransaction, commit) {
    if (!TX->active)
        return web_fail(
            w, TX->finished || TX->committing ? "InvalidStateError" : "TransactionInactiveError",
            "The transaction is not active.");
    TX->committing = true;
    TX->active     = false;
    schedule(w->w, TX);
    return JS_UNDEFINED;
}

/**
 * Return the IDBObjectStore for s in t, the same object each time.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param s (Store*)
 * @return (JSValue)
 */
static JSValue store_obj(Web* w, TxObj* t, Store* s) {
    for (size_t i = 0; i < t->stores.n; i++)
        if (((StoreObj*)OP(t->stores.p[i]))->s == s)
            return t->stores.p[i];
    atomic_fetch_add(&s->refs, 1);
    StoreObj* o = web_obj_new(w, WI_IDBObjectStore, sizeof *o);
    JSValue v   = o->o.self;
    o->s        = s;
    o->tx       = SELF(t);
    o->path     = idb_keypath_js(w, &s->kp);
    vec_push(&t->stores, v);
    return v;
}

WEB_OP(IDBTransaction, objectStore) {
    if (TX->finished)
        return web_fail(w, "InvalidStateError", "The transaction has finished.");
    Store* s = NULL;
    idb_lock();
    if (TX->mode == TX_CHANGE)
        s = idb_store_find(TX->tx->db, w->a[0].s);
    else
        for (size_t i = 0; i < TX->tx->scope.n && !s; i++)
            if (str_eq(TX->tx->scope.p[i]->name, w->a[0].s))
                s = TX->tx->scope.p[i];
    idb_unlock();
    return s ? store_obj(w->w, TX, s)
             : web_fail(w, "NotFoundError", "The specified object store was not found.");
}

/**
 * Tell whether a sorts after b.
 * @param a (Str)
 * @param b (Str)
 * @return (bool)
 */
static bool gt(Str a, Str b) { return str_cmp(a, b) > 0; }

/**
 * Find the entry before a cursor: the last one that is in range and below all bounds.
 * @param t (const Tree*)
 * @param r (const Range*)
 * @param unique (bool) take the first entry with the same index key
 * @param at (Str) the entry it stands on, p NULL at the start
 * @param split (u32) length of the index key in at
 * @param last (Str) a key that the entry may not pass, with 0xFF behind it, or p NULL
 * @return (Ent*) NULL at the end
 */
static Ent* step_back(const Tree* t, const Range* r, bool unique, Str at, u32 split, Str last) {
    Str b = {0};
    if (r->has_hi)
        b = buf_str(&r->hi);
    if (at.p) {
        Str x = unique ? str_sub(at, 0, split) : at;
        if (!b.p || gt(b, x))
            b = x;
    }
    if (last.p && (!b.p || gt(b, last)))
        b = last;
    Pos p  = b.p ? tree_seek(t, b) : (Pos){t->c.n, 0};
    Ent* e = tree_prev(t, &p) ? tree_at(t, p) : NULL;
    if (e && unique)
        e = tree_at(t, tree_seek(t, str_n(e->b, e->split)));
    return e && inside(r, ent_key(e)) ? e : NULL;
}

/**
 * The entry after `at` (none yet: at.p NULL) in direction dir, at or beyond key + pk when given.
 * split: length of the index key in at.
 * @param t (const Tree*)
 * @param r (const Range*)
 * @param dir (int)
 * @param at (Str)
 * @param split (u32)
 * @param key (Str)
 * @param pk (Str)
 * @return (Ent*)
 */
static Ent* step(const Tree* t, const Range* r, int dir, Str at, u32 split, Str key, Str pk) {
    bool unique = dir & 1;
    Buf a = {0}, k = {0};
    if (key.p) {
        buf_puts(&k, key);
        buf_puts(&k, pk);
    }
    Ent* e;
    if (dir >= 2) {
        if (key.p)
            buf_putc(&k, (char)0xFF);
        e = step_back(t, r, unique, at, split, key.p ? buf_str(&k) : (Str){0});
        buf_free(&k);
        return e;
    }
    Str b = {0};
    if (r->has_lo)
        b = buf_str(&r->lo);
    if (at.p) {
        above(&a, unique ? str_sub(at, 0, split) : at);
        if (!b.p || gt(buf_str(&a), b))
            b = buf_str(&a);
    }
    if (key.p && (!b.p || gt(buf_str(&k), b)))
        b = buf_str(&k);
    e = tree_at(t, b.p ? tree_seek(t, b) : (Pos){0, 0});
    buf_free(&a);
    buf_free(&k);
    return e && (!r->has_hi || str_cmp(ent_key(e), buf_str(&r->hi)) < 0) ? e : NULL;
}

/**
 * Return the key of an entry as the index or store sorts it, without the primary key.
 * @param e (const Ent*)
 * @return (Str)
 */
static Str ent_ik(const Ent* e) { return str_n(e->b, e->split); }

/**
 * Return the primary key of an entry of the operation's store or index.
 * @param o (const Op*)
 * @param e (const Ent*)
 * @return (Str)
 */
static Str ent_pk(const Op* o, const Ent* e) {
    return o->ix ? str_n(e->b + e->split, e->kn - e->split) : ent_key(e);
}

/**
 * Load the value of an entry, through the index if there is one; JS_EXCEPTION when that fails.
 * @param w (Web*)
 * @param o (const Op*)
 * @param e (const Ent*)
 * @return (JSValue)
 */
static JSValue ent_value(Web* w, const Op* o, const Ent* e) {
    if (o->ix)
        e = tree_get(&o->s->t, ent_pk(o, e));
    return e ? web_value_load(w, ent_val(e)) : JS_UNDEFINED;
}

typedef struct IxKey {
    Index* ix;
    Buf k;
} IxKey;

typedef VEC(IxKey) IxKeys;

/**
 * Append the distinct keys that index ix has for the value doc; invalid ones are skipped.
 * @param w (Web*)
 * @param ix (Index*)
 * @param doc (JSValue)
 * @param out (IxKeys*)
 * @return (void)
 */
static void keys_for(Web* w, Index* ix, JSValue doc, IxKeys* out) {
    JSValue v;
    if (idb_eval(w, doc, &ix->kp, &v) <= 0) {
        js_take_exception(w->cx);
        return;
    }
    bool many    = ix->multi && js_is_array(w->cx, v);
    size_t first = out->n;
    for (i64 i = 0, n = many ? js_length(w->cx, v) : 1; i < n; i++) {
        IxKey k = {.ix = ix};
        char at[24];
        snprintf(at, sizeof at, "%lld", (long long)i);
        if (many && js_has_own(w->cx, v, str_c(at)) <= 0)
            continue;
        bool dup = !idb_key(w->cx, many ? js_get_index(w->cx, v, (u32)i) : v, &k.k, 0);
        if (js_has_exception(w->cx))
            js_take_exception(w->cx);
        for (size_t j = first; j < out->n && !dup; j++)
            dup = str_eq(buf_str(&out->p[j].k), buf_str(&k.k));
        if (dup)
            buf_free(&k.k);
        else
            vec_push(out, k);
    }
}

/**
 * Free a list of index keys.
 * @param l (IxKeys*)
 * @return (void)
 */
static void ixkeys_free(IxKeys* l) {
    for (size_t i = 0; i < l->n; i++)
        buf_free(&l->p[i].k);
    vec_free(l);
}

/**
 * Tell whether a unique index has an entry for key k already; call with the lock held.
 * @param ix (const Index*)
 * @param k (Str)
 * @return (bool)
 */
static bool taken(const Index* ix, Str k) {
    Ent* e = tree_at(&ix->t, tree_seek(&ix->t, k));
    return e && str_eq(ent_ik(e), k);
}

/**
 * Add an index entry for primary key pk, and its reverse.
 * @param t (Tx*)
 * @param k (const IxKey*)
 * @param pk (Str)
 * @param tmp (Buf*)
 * @return (void)
 */
static void put_index(Tx* t, const IxKey* k, Str pk, Buf* tmp) {
    tmp->n = 0;
    buf_puts(tmp, buf_str(&k->k));
    buf_puts(tmp, pk);
    idb_put(t, &k->ix->t, buf_str(tmp), (u32)k->k.n, S(""));
    tmp->n = 0;
    buf_puts(tmp, pk);
    buf_puts(tmp, buf_str(&k->k));
    idb_put(t, &k->ix->rev, buf_str(tmp), (u32)pk.n, S(""));
}

/**
 * Delete a record and all its index entries.
 * @param t (Tx*)
 * @param s (Store*)
 * @param pk (Str)
 * @param tmp (Buf*)
 * @return (void)
 */
void idb_drop_record(Tx* t, Store* s, Str pk, Buf* tmp) {
    for (size_t i = 0; i < s->ix.n; i++) {
        Index* ix = s->ix.p[i];
        for (Ent* e; (e = tree_at(&ix->rev, tree_seek(&ix->rev, pk))) && str_eq(ent_ik(e), pk);) {
            tmp->n = 0;
            buf_puts(tmp, str_n(e->b + e->split, e->kn - e->split));
            buf_puts(tmp, pk);
            idb_del(t, &ix->t, buf_str(tmp));
            tmp->n = 0;
            buf_puts(tmp, ent_key(e));
            idb_del(t, &ix->rev, buf_str(tmp));
        }
    }
    idb_del(t, &s->t, pk);
}

/**
 * Store a record with its index entries; false, with nothing changed, if a constraint fails.
 * @param t (Tx*)
 * @param s (Store*)
 * @param pk (Str)
 * @param val (Str)
 * @param k (const IxKeys*)
 * @param add (bool)
 * @return (bool)
 */
static bool put_record(Tx* t, Store* s, Str pk, Str val, const IxKeys* k, bool add) {
    size_t mark = t->undo.n;
    Buf tmp     = {0};
    bool ok     = !add || !tree_get(&s->t, pk);
    if (ok)
        idb_drop_record(t, s, pk, &tmp);
    for (size_t i = 0; ok && i < k->n; i++)
        if (k->p[i].ix->unique && taken(k->p[i].ix, buf_str(&k->p[i].k)))
            ok = false;
    if (ok) {
        for (size_t i = 0; i < k->n; i++)
            put_index(t, &k->p[i], pk, &tmp);
        idb_put(t, &s->t, pk, (u32)pk.n, val);
    } else
        idb_undo_to(t, mark);
    buf_free(&tmp);
    return ok;
}

#define MAX_GEN 9007199254740992.0

/**
 * Run put() or add(): generate the key if needed and store; sets *err when it fails.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param o (Op*)
 * @param err (JSValue*)
 * @return (JSValue)
 */
static JSValue run_put(Web* w, TxObj* t, Op* o, JSValue* err) {
    Store* s    = o->s;
    JSValue doc = 0, kv = o->has_key ? idb_key_js(w, buf_str(&o->key)) : 0;
    if (!kv) {
        if (s->gen > MAX_GEN) {
            *err = web_dom_exception(w, S("ConstraintError"),
                                     S("The maximum key number has been reached."));
            return 0;
        }
        kv = js_number(s->gen);
        idb_key(w->cx, kv, &o->key, 0);
        idb_lock();
        idb_set_gen(t->tx, s, s->gen + 1);
        idb_unlock();
        if (s->kp.set) {
            doc     = web_value_load(w, buf_str(&o->val));
            WCall c = {.cx = w->cx, .w = w, .iface = &web_ifaces[WI_IDBObjectStore]};
            Buf b   = {0};
            if (js_is_exception(doc) || !idb_inject(w, doc, s->kp.p.p[0], kv) ||
                !web_value_save(&c, doc, &b)) {
                *err = js_take_exception(w->cx);
                buf_free(&b);
                arena_free(&c.ar);
                return 0;
            }
            arena_free(&c.ar);
            buf_free(&o->val);
            o->val = b;
        }
    } else if (s->autoinc && js_is_number(kv) && js_as_number(kv) >= s->gen) {
        idb_lock();
        idb_set_gen(t->tx, s, MIN(floor(js_as_number(kv)), MAX_GEN) + 1);
        idb_unlock();
    }
    IxKeys keys = {0};
    for (size_t i = 0; i < s->ix.n; i++)
        if (s->ix.p[i]->ready) {
            if (!doc)
                doc = web_value_load(w, buf_str(&o->val));
            if (js_is_exception(doc)) {
                *err = js_take_exception(w->cx);
                ixkeys_free(&keys);
                return 0;
            }
            keys_for(w, s->ix.p[i], doc, &keys);
        }
    idb_lock();
    bool ok = put_record(t->tx, s, buf_str(&o->key), buf_str(&o->val), &keys, o->kind == OP_ADD);
    idb_unlock();
    ixkeys_free(&keys);
    HOLD(doc);
    if (!ok)
        *err = web_dom_exception(w, S("ConstraintError"),
                                 o->kind == OP_ADD && tree_get(&s->t, buf_str(&o->key))
                                     ? S("Key already exists in the object store.")
                                     : S("Unable to add key to index: at least one key does not "
                                         "satisfy the uniqueness requirements."));
    return kv;
}

/**
 * Make an IDBRecord from an entry.
 * @param w (Web*)
 * @param o (const Op*)
 * @param e (const Ent*)
 * @return (JSValue)
 */
static JSValue record_js(Web* w, const Op* o, const Ent* e) {
    RecObj* r    = web_obj_new(w, WI_IDBRecord, sizeof *r);
    JSValue self = r->o.self;
    r->key       = idb_key_js(w, ent_ik(e));
    r->pk        = idb_key_js(w, ent_pk(o, e));
    r->val       = ent_value(w, o, e);
    return self;
}

/**
 * Run getAll(), getAllKeys() or getAllRecords() and return the array; sets *err on failure.
 * @param w (Web*)
 * @param o (const Op*)
 * @param err (JSValue*)
 * @return (JSValue)
 */
static JSValue run_all(Web* w, const Op* o, JSValue* err) {
    const Tree* t = o->ix ? &o->ix->t : &o->s->t;
    JSValue a     = js_array(w->cx, NULL, 0);
    u32 n         = 0;
    for (Ent* e = step(t, &o->r, o->dir, (Str){0}, 0, (Str){0}, (Str){0}); e;
         e      = step(t, &o->r, o->dir, ent_key(e), e->split, (Str){0}, (Str){0})) {
        JSValue v = o->kind == OP_ALL        ? ent_value(w, o, e)
                    : o->kind == OP_ALL_KEYS ? idb_key_js(w, ent_pk(o, e))
                                             : record_js(w, o, e);
        if (js_is_exception(v)) {
            *err = js_take_exception(w->cx);
            return 0;
        }
        js_array_push(w->cx, a, v);
        if (++n == o->count)
            break;
    }
    return a;
}

/**
 * "Iterate a cursor" o->count times; returns the cursor, or null at the end.
 * @param w (Web*)
 * @param o (const Op*)
 * @param err (JSValue*)
 * @return (JSValue)
 */
static JSValue run_cursor(Web* w, const Op* o, JSValue* err) {
    CurObj* c     = OP(o->cur);
    const Tree* t = o->ix ? &o->ix->t : &o->s->t;
    Ent* e        = NULL;
    for (u32 i = 0; i < o->count; i++) {
        bool first = !c->at.p;
        e          = step(t, &c->r, c->dir, first ? (Str){0} : buf_str(&c->at), c->split,
                          i || !o->has_key ? (Str){0} : buf_str(&o->key), buf_str(&o->pk));
        if (!e)
            break;
        c->at.n = 0;
        buf_puts(&c->at, ent_key(e));
        c->split = e->split;
    }
    c->key = c->pk = c->val = JS_UNDEFINED;
    if (!e)
        return JS_NULL;
    c->key = idb_key_js(w, ent_ik(e));
    c->pk  = o->ix ? idb_key_js(w, ent_pk(o, e)) : c->key;
    if (!c->key_only)
        c->val = ent_value(w, o, e);
    if (js_is_exception(c->val)) {
        c->val = JS_UNDEFINED;
        *err   = js_take_exception(w->cx);
        return 0;
    }
    c->got = true;
    return o->cur;
}

/**
 * Fill a new index from the records of its store; false when it is unique and they are not.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param o (Op*)
 * @return (bool)
 */
static bool run_build(Web* w, TxObj* t, Op* o) {
    Buf tmp      = {0};
    bool ok      = true;
    o->ix->ready = true;
    for (Pos p = {0, 0}; ok; p = tree_next(&o->s->t, p)) {
        Ent* e = tree_at(&o->s->t, p);
        if (!e)
            break;
        IxKeys keys = {0};
        JSValue doc = web_value_load(w, ent_val(e));
        if (js_is_exception(doc)) {
            js_take_exception(w->cx);
            continue;
        }
        keys_for(w, o->ix, doc, &keys);
        idb_lock();
        for (size_t i = 0; i < keys.n && ok; i++) {
            ok = !o->ix->unique || !taken(o->ix, buf_str(&keys.p[i].k));
            if (ok)
                put_index(t->tx, &keys.p[i], ent_key(e), &tmp);
        }
        idb_unlock();
        ixkeys_free(&keys);
        HOLD(doc);
    }
    buf_free(&tmp);
    return ok;
}

/**
 * Run one queued operation and return its result; sets *err when it fails.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param o (Op*)
 * @param err (JSValue*)
 * @return (JSValue)
 */
static JSValue run_op(Web* w, TxObj* t, Op* o, JSValue* err) {
    const Tree* tree = o->ix ? &o->ix->t : &o->s->t;
    Str no           = {0};
    switch (o->kind) {
    case OP_PUT:
    case OP_ADD:
        return run_put(w, t, o, err);
    case OP_GET:
    case OP_GET_KEY: {
        Ent* e    = step(tree, &o->r, 0, no, 0, no, no);
        JSValue v = !e                  ? JS_UNDEFINED
                    : o->kind == OP_GET ? ent_value(w, o, e)
                                        : idb_key_js(w, ent_pk(o, e));
        if (js_is_exception(v))
            *err = js_take_exception(w->cx);
        return v;
    }
    case OP_ALL:
    case OP_ALL_KEYS:
    case OP_ALL_RECORDS:
        return run_all(w, o, err);
    case OP_COUNT: {
        if (!o->r.has_lo && !o->r.has_hi)
            return js_number((f64)tree->count);
        f64 n = 0;
        for (Pos p = o->r.has_lo ? tree_seek(tree, buf_str(&o->r.lo)) : (Pos){0, 0};;
             p     = tree_next(tree, p)) {
            Ent* e = tree_at(tree, p);
            if (!e || !inside(&o->r, ent_key(e)))
                return js_number(n);
            n++;
        }
    }
    case OP_DELETE:
    case OP_CLEAR: {
        Buf tmp = {0}, pk = {0};
        idb_lock();
        for (Ent* e; (e = step(&o->s->t, &o->r, 0, no, 0, no, no));) {
            pk.n = 0;
            buf_puts(&pk, ent_key(e));
            idb_drop_record(t->tx, o->s, buf_str(&pk), &tmp);
        }
        idb_unlock();
        buf_free(&tmp);
        buf_free(&pk);
        return JS_UNDEFINED;
    }
    default:
        return run_cursor(w, o, err);
    }
}

/**
 * Task: run queued operations with their events for up to 8 ms, and commit when none is left.
 * @param w (Web*)
 * @param tv (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void run(Web* w, JSValue tv, void* ud) {
    TxObj* t  = OP(tv);
    f64 until = now_ms() + 8;
    t->posted = false;
    while (!t->finished && !w->dead) {
        if (t->head == t->q.n) {
            if (!t->active)
                commit_tx(w, t);
            break;
        }
        Op o       = t->q.p[t->head++];
        JSValue rv = o.req, err = 0, keep[2] = {o.src, o.cur};
        if (t->head == t->q.n)
            t->head = t->q.n = 0;
        if (o.kind == OP_BUILD) {
            bool ok = run_build(w, t, &o);
            op_free(&o);
            if (!ok)
                abort_tx(w, t,
                         web_dom_exception(w, S("ConstraintError"),
                                           S("Unable to add key to index: at least one key does "
                                             "not satisfy the uniqueness requirements.")));
            continue;
        }
        JSValue v = run_op(w, t, &o, &err);
        op_free(&o);
        Req* r     = OP(rv);
        r->done    = true;
        r->result  = err ? JS_UNDEFINED : v;
        r->error   = err ? err : JS_NULL;
        bool threw = false;
        t->active  = !t->committing;
        bool go_on = fire(w, rv, err ? "error" : "success", !!err, !!err, &threw);
        t->active  = false;
        if (w->dead)
            break;
        if (threw)
            abort_tx(w, t, abort_error(w, "Uncaught exception in event handler."));
        else if (err && go_on)
            abort_tx(w, t, err);
        HOLD(rv);
        HOLD(keep[0]);
        HOLD(keep[1]);
        if (now_ms() > until) {
            schedule(w, t);
            break;
        }
    }
    HOLD(tv);
}

/**
 * Takes o. again: the request of a cursor that moves on.
 * @param w (Web*)
 * @param t (TxObj*)
 * @param o (Op*)
 * @param again (JSValue)
 * @return (JSValue)
 */
static JSValue place(Web* w, TxObj* t, Op* o, JSValue again) {
    if (!again)
        again = SELF(req_new(w, WI_IDBRequest, o->src, SELF(t)));
    else
        ((Req*)OP(again))->done = false;
    o->req = again;
    vec_push(&t->q, *o);
    schedule(w, t);
    return again;
}

/**
 * Make the IDBDatabase for a finished open request, which hands over its connection.
 * @param w (Web*)
 * @param q (OpenReq*)
 * @return (DbObj*)
 */
static DbObj* db_obj(Web* w, OpenReq* q) {
    DbObj* d   = web_obj_new(w, WI_IDBDatabase, sizeof *d);
    d->conn    = q->conn;
    q->conn    = NULL;
    d->version = q->version;
    d->name    = name_js(w, &q->db->name);
    enlist(w, d->conn->id, d);
    return d;
}

/**
 * Handle a message of the store for object id; ignored when that is gone.
 * @param w (Web*)
 * @param m (IdbMsg)
 * @param id (u64)
 * @param old (u64)
 * @param now (u64)
 * @param has_new (bool)
 * @return (void)
 */
void idb_told(Web* w, IdbMsg m, u64 id, u64 old, u64 now, bool has_new) {
    void* o = find(w, id);
    if (!o || w->dead)
        return;
    JSValue self = SELF(o);
    Req* r       = o;
    switch (m) {
    case MSG_TX_START:
        ((TxObj*)o)->started = true;
        schedule(w, o);
        break;
    case MSG_VERSIONCHANGE: {
        DbObj* d = o;
        if (!d->closed)
            fire_version(w, self, "versionchange", old, now, has_new, NULL);
        idb_lock();
        idb_conn_ack(d->conn);
        idb_unlock();
        break;
    }
    case MSG_BLOCKED:
        waiting(w, r, false);
        fire_version(w, self, "blocked", old, now, has_new, NULL);
        break;
    case MSG_VERSION_ERROR:
        open_failed(w, r, "VersionError",
                    "The requested version is less than the existing version.");
        break;
    case MSG_DELETED:
        r->result = JS_UNDEFINED;
        open_done(w, r);
        fire_version(w, self, "success", old, 0, false, NULL);
        break;
    case MSG_OPENED:
        r->result = SELF(db_obj(w, r->open));
        open_done(w, r);
        fire(w, self, "success", false, false, NULL);
        break;
    case MSG_UPGRADE: {
        DbObj* d    = db_obj(w, r->open);
        JSValue dv  = SELF(d);
        TxObj* t    = tx_obj(w, r->open->tx, dv, TX_CHANGE);
        JSValue tv  = SELF(t);
        r->open->tx = NULL;
        waiting(w, r, false);
        t->open    = self;
        t->started = t->active = true;
        d->change              = tv;
        r->done                = true;
        r->result              = dv;
        r->tx                  = tv;
        bool threw             = false;
        fire_version(w, self, "upgradeneeded", old, now, true, &threw);
        t->active = false;
        if (w->dead)
            break;
        if (threw)
            abort_tx(w, t, abort_error(w, "Uncaught exception in event handler."));
        schedule(w, t);
        HOLD(dv);
        HOLD(tv);
    }
    }
    HOLD(self);
}

/**
 * Abort and close everything a window or worker has open, before it goes away.
 * @param w (Web*)
 * @return (void)
 */
void web_idb_shutdown(Web* w) {
    struct WebIdb* s = w->idb;
    if (!s)
        return;
    idb_lock();
    for (size_t i = 0; i < s->live.n; i++)
        if (((WebObj*)s->live.p[i].o)->iface == WI_IDBTransaction) {
            TxObj* t = s->live.p[i].o;
            if (t->tx)
                idb_tx_abort(t->tx);
            t->tx       = NULL;
            t->finished = true;
        }
    for (size_t i = 0; i < s->live.n; i++)
        if (((WebObj*)s->live.p[i].o)->iface == WI_IDBOpenDBRequest) {
            Req* r = s->live.p[i].o;
            if (r->open)
                idb_open_over(r->open);
            r->open = NULL;
        }
    for (size_t i = 0; i < s->live.n; i++)
        if (((WebObj*)s->live.p[i].o)->iface == WI_IDBDatabase) {
            DbObj* d = s->live.p[i].o;
            if (!d->closed)
                idb_conn_close(d->conn);
            d->closed = true;
        }
    idb_unlock();
    vec_free(&s->live);
    vec_free(&s->fresh);
    free(s);
    w->idb = NULL;
}

/**
 * Let the open connections of a window rest with it, or go on.
 * @param w (Web*)
 * @param on (bool)
 * @return (void)
 */
void web_idb_rest(Web* w, bool on) {
    idb_lock();
    for (size_t i = 0; w->idb && i < w->idb->live.n; i++) {
        DbObj* d = w->idb->live.p[i].o;
        if (d->t.o.iface != WI_IDBDatabase || d->closed)
            continue;
        d->conn->resting = on;
        if (on && d->conn->owes)
            idb_conn_close(d->conn);
        d->closed = !on && d->conn->gone;
    }
    idb_unlock();
}

/**
 * Tell whether a connection of a resting window had to go.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_idb_missed(const Web* w) {
    bool missed = false;
    idb_lock();
    for (size_t i = 0; w->idb && i < w->idb->live.n; i++) {
        const DbObj* d = w->idb->live.p[i].o;
        missed |= d->t.o.iface == WI_IDBDatabase && !d->closed && d->conn->gone;
    }
    idb_unlock();
    return missed;
}

WEB_GET(WindowOrWorkerGlobalScope, indexedDB) {
    return SELF(web_obj_new(w->w, WI_IDBFactory, sizeof(WebObj)));
}

/**
 * Get the storage key; false for an opaque origin.
 * @param w (Web*)
 * @param o (Buf*)
 * @return (bool)
 */
bool idb_origin(Web* w, Buf* o) {
    web_storage_key(w, o);
    if (str_starts(web_url(w), S("file:"))) {
        o->n = 0;
        buf_puts(o, S("file://"));
    }
    return !str_eq(buf_str(o), S("null"));
}

/**
 * open() and deleteDatabase(): queue the request and return it.
 * @param w (WCall*)
 * @param del (bool)
 * @return (JSValue)
 */
static JSValue open(WCall* w, bool del) {
    Buf o = {0};
    if (!del && w->a[1].has && !w->a[1].ul)
        return web_type_error(w, "The version provided must not be 0.");
    if (!idb_origin(w->w, &o)) {
        buf_free(&o);
        return web_fail(w, "SecurityError",
                        "access to the Indexed Database API is denied in this context.");
    }
    Req* r     = req_new(w->w, WI_IDBOpenDBRequest, 0, 0);
    OpenReq* q = xcalloc(1, sizeof *q);
    q->w       = w->w;
    q->in      = web_inbox_ref(web_inbox(w->w));
    q->del     = del;
    if (!del && w->a[1].has) {
        q->has_version = true;
        q->version     = w->a[1].ul;
    }
    r->open = q;
    waiting(w->w, r, true);
    idb_lock();
    q->id = idb_id();
    idb_unlock();
    enlist(w->w, q->id, r);
    idb_lock();
    idb_open(idb_db(web_profile_dir(w->w), buf_str(&o), w->a[0].s), q);
    idb_unlock();
    buf_free(&o);
    return SELF(r);
}

WEB_OP(IDBFactory, open) { return open(w, false); }

WEB_OP(IDBFactory, deleteDatabase) { return open(w, true); }

WEB_OP(IDBFactory, cmp) {
    Buf a = {0}, b = {0};
    bool ok = idb_key(w->cx, w->a[0].v, &a, 0) && idb_key(w->cx, w->a[1].v, &b, 0);
    int c   = ok ? str_cmp(buf_str(&a), buf_str(&b)) : 0;
    buf_free(&a);
    buf_free(&b);
    return ok ? js_int((c > 0) - (c < 0)) : data_error(w);
}

WEB_OP(IDBFactory, databases) {
    Buf o = {0};
    if (!idb_origin(w->w, &o)) {
        buf_free(&o);
        return web_fail(w, "SecurityError",
                        "Access to the IndexedDB API is denied in this context.");
    }
    DbInfos l = {0};
    idb_lock();
    idb_list(web_profile_dir(w->w), buf_str(&o), &l);
    idb_unlock();
    buf_free(&o);
    JSValue a = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < l.n; i++) {
        JSValue x = js_object(w->cx);
        js_set(w->cx, x, S("name"), web_str(w->w, l.p[i].name));
        js_set(w->cx, x, S("version"), js_number((f64)l.p[i].version));
        js_array_push(w->cx, a, x);
        free((char*)l.p[i].name.p);
    }
    vec_free(&l);
    return web_resolved(w->w, a);
}

#define DB ((DbObj*)w->self)

/**
 * Copy a keyPath argument into k.
 * @param v (const WVal*)
 * @param k (KeyPath*)
 * @return (void)
 */
static void path_of(const WVal* v, KeyPath* k) {
    if (v->kind == WT_UNDEF)
        return;
    k->set   = true;
    k->array = v->kind == WT_SEQ;
    if (!k->array)
        add_name((Names*)&k->p, v->s);
    else
        for (u32 i = 0; i < v->seq.n; i++)
            add_name((Names*)&k->p, v->seq.v[i].s);
}

/**
 * Tell whether a keyPath argument is a valid key path.
 * @param v (const WVal*)
 * @return (bool)
 */
static bool path_ok(const WVal* v) {
    if (v->kind != WT_SEQ)
        return v->kind == WT_UNDEF || idb_keypath_ok(v->s);
    for (u32 i = 0; i < v->seq.n; i++)
        if (!idb_keypath_ok(v->seq.v[i].s))
            return false;
    return v->seq.n > 0;
}

WEB_GET(IDBDatabase, name) { return DB->name; }

WEB_GET(IDBDatabase, version) { return js_number((f64)DB->version); }

WEB_GET(IDBDatabase, objectStoreNames) { return db_names(w->w, DB); }

WEB_OP(IDBDatabase, close) {
    close_db(w->w, DB);
    return JS_UNDEFINED;
}

/**
 * Return the active upgrade transaction of a database; NULL when it threw.
 * @param w (WCall*)
 * @param d (DbObj*)
 * @return (TxObj*)
 */
static TxObj* upgrading(WCall* w, DbObj* d) {
    TxObj* t = d->change ? OP(d->change) : NULL;
    if (!t || t->finished) {
        web_fail(w, "InvalidStateError",
                 "The database is not running a version change transaction.");
        return NULL;
    }
    if (!t->active) {
        web_fail(w, "TransactionInactiveError", "The transaction is not active.");
        return NULL;
    }
    return t;
}

WEB_OP(IDBDatabase, createObjectStore) {
    TxObj* t = upgrading(w, DB);
    if (!t)
        return JS_EXCEPTION;
    const WVal* path = &w->a[1].dict[WD_IDBObjectStoreParameters_keyPath];
    bool autoinc     = w->a[1].dict[WD_IDBObjectStoreParameters_autoIncrement].b;
    if (!path_ok(path))
        return web_fail(w, "SyntaxError", "The keyPath option is not a valid key path.");
    idb_lock();
    bool there = idb_store_find(t->tx->db, w->a[0].s);
    idb_unlock();
    if (there)
        return web_fail(w, "ConstraintError",
                        "An object store with the specified name already exists.");
    if (autoinc && (path->kind == WT_SEQ || (path->kind != WT_UNDEF && !path->s.n)))
        return web_fail(
            w, "InvalidAccessError",
            "The autoIncrement option was set but the keyPath option was empty or an array.");
    idb_lock();
    Store* s = idb_store_new(t->tx, w->a[0].s);
    path_of(path, &s->kp);
    s->autoinc = autoinc;
    idb_unlock();
    return store_obj(w->w, t, s);
}

WEB_OP(IDBDatabase, deleteObjectStore) {
    TxObj* t = upgrading(w, DB);
    if (!t)
        return JS_EXCEPTION;
    idb_lock();
    Store* s = idb_store_find(t->tx->db, w->a[0].s);
    if (s)
        idb_store_drop(t->tx, s);
    idb_unlock();
    return s ? JS_UNDEFINED
             : web_fail(w, "NotFoundError", "The specified object store was not found.");
}

WEB_OP(IDBDatabase, transaction) {
    TxObj* ch = DB->change ? OP(DB->change) : NULL;
    if (ch && !ch->finished)
        return web_fail(w, "InvalidStateError", "A version change transaction is running.");
    if (DB->closed)
        return web_fail(w, "InvalidStateError", "The database connection is closing.");
    const WVal* v = &w->a[0];
    u32 n         = v->kind == WT_SEQ ? v->seq.n : 1;
    Names names   = {0};
    for (u32 i = 0; i < n; i++) {
        Str s    = v->kind == WT_SEQ ? v->seq.v[i].s : v->s;
        bool dup = false;
        for (size_t k = 0; k < names.n; k++)
            dup |= str_eq(names.p[k], s);
        if (!dup)
            vec_push(&names, s);
    }
    bool missing = false;
    idb_lock();
    for (size_t i = 0; i < names.n; i++)
        missing |= !idb_store_find(DB->conn->db, names.p[i]);
    idb_unlock();
    int mode        = w->a[1].e == WE_IDBTransactionMode_readonly    ? TX_RO
                      : w->a[1].e == WE_IDBTransactionMode_readwrite ? TX_RW
                                                                     : TX_CHANGE;
    const char* why = missing ? "NotFoundError" : !names.n ? "InvalidAccessError" : NULL;
    if (why || mode == TX_CHANGE) {
        vec_free(&names);
        return why ? web_fail(w, why, "%s",
                              missing ? "One of the specified object stores was not found."
                                      : "The storeNames parameter was empty.")
                   : web_type_error(w, "The mode provided ('versionchange') is not one of "
                                       "'readonly' or 'readwrite'.");
    }
    idb_lock();
    Tx* x = idb_tx_new(DB->conn, mode);
    for (size_t i = 0; i < names.n; i++)
        vec_push(&x->scope, idb_store_find(DB->conn->db, names.p[i]));
    idb_unlock();
    TxObj* t      = tx_obj(w->w, x, w->this_val, mode);
    JSValue tv    = SELF(t);
    t->durability = w->a[2].dict[WD_IDBTransactionOptions_durability].e;
    t->active     = true;
    for (size_t i = 0; i < names.n; i++)
        names.p[i] = str_n(str_dupz(names.p[i]), names.p[i].n);
    t->names = names_js(w->w, &names);
    vec_push(&state(w->w)->fresh, t);
    idb_lock();
    idb_tx_queue(x);
    idb_unlock();
    return tv;
}

typedef struct Src {
    Store* s;
    Index* ix;
    TxObj* t;
    JSValue self;
} Src;

/**
 * Return store, index and transaction behind `this`, an IDBObjectStore or IDBIndex.
 * @param w (WCall*)
 * @param index (bool)
 * @return (Src)
 */
static Src src_of(WCall* w, bool index) {
    IndexObj* x = index ? w->self : NULL;
    StoreObj* s = x ? OP(x->store) : w->self;
    return (Src){s->s, x ? x->ix : NULL, OP(s->tx), w->this_val};
}

/**
 * Check that a source exists and its transaction is active, and writable if asked; or throw.
 * @param w (WCall*)
 * @param s (const Src*)
 * @param write (bool)
 * @return (bool)
 */
static bool usable(WCall* w, const Src* s, bool write) {
    if (s->s->dead || (s->ix && s->ix->dead)) {
        web_fail(w, "InvalidStateError", "The object store or index has been deleted.");
        return false;
    }
    if (!s->t->active) {
        web_fail(w, "TransactionInactiveError", "The transaction is %s.",
                 s->t->finished ? "finished" : "not active");
        return false;
    }
    if (write && s->t->mode == TX_RO) {
        web_fail(w, "ReadOnlyError", "The transaction is read-only.");
        return false;
    }
    return true;
}

/**
 * Queue an operation on a key range and return its request.
 * @param w (WCall*)
 * @param index (bool)
 * @param kind (OpKind)
 * @param v (JSValue)
 * @param may_be_null (bool)
 * @param dir (int)
 * @param count (u32)
 * @return (JSValue)
 */
static JSValue ranged(WCall* w, bool index, OpKind kind, JSValue v, bool may_be_null, int dir,
                      u32 count) {
    Src s = src_of(w, index);
    Op o  = {.kind = (u8)kind, .s = s.s, .ix = s.ix, .src = s.self, .dir = dir, .count = count};
    if (!usable(w, &s, kind == OP_DELETE) || !range_of(w, v, may_be_null, &o.r)) {
        op_free(&o);
        return JS_EXCEPTION;
    }
    return place(w->w, s.t, &o, 0);
}

/**
 * Queue a getAll*() call, whose argument is a query or an IDBGetAllOptions dictionary.
 * @param w (WCall*)
 * @param index (bool)
 * @param kind (OpKind)
 * @return (JSValue)
 */
static JSValue ranged_all(WCall* w, bool index, OpKind kind) {
    JSValue v     = w->argc ? w->a[0].v : JS_UNDEFINED;
    u32 count     = w->argc > 1 && w->a[1].has ? w->a[1].u : 0;
    int dir       = 0;
    bool key      = !js_is_object(v) || web_unwrap(v, WI_IDBKeyRange) || js_is_date(v) ||
                    js_is_array(w->cx, v) || js_buffer_bytes(v, NULL, NULL, NULL, NULL);
    const WVal* d = kind == OP_ALL_RECORDS ? w->a[0].dict : NULL;
    if (!key && !d) {
        WebType t = {.kind = WT_DICT, .ref = WDT_IDBGetAllOptions};
        WVal c;
        if (!web_convert(w, v, &t, &c, "parameter 1"))
            return JS_EXCEPTION;
        d = c.dict;
    }
    if (d) {
        v     = d[WD_IDBGetAllOptions_query].v;
        count = d[WD_IDBGetAllOptions_count].has ? d[WD_IDBGetAllOptions_count].u : 0;
        dir   = d[WD_IDBGetAllOptions_direction].e;
    }
    return ranged(w, index, kind, v ? v : JS_UNDEFINED, true, dir, count);
}

/**
 * Queue openCursor() or, with key_only, openKeyCursor() and return its request.
 * @param w (WCall*)
 * @param index (bool)
 * @param key_only (bool)
 * @return (JSValue)
 */
static JSValue cursor(WCall* w, bool index, bool key_only) {
    Src s   = src_of(w, index);
    Range r = {0};
    if (!usable(w, &s, false) || !range_of(w, w->a[0].v ? w->a[0].v : JS_UNDEFINED, true, &r)) {
        ranges_free(&r);
        return JS_EXCEPTION;
    }
    CurObj* c   = web_obj_new(w->w, key_only ? WI_IDBCursor : WI_IDBCursorWithValue, sizeof *c);
    c->source   = s.self;
    c->dir      = w->a[1].e;
    c->key_only = key_only;
    c->r        = r;
    c->key = c->pk = c->val = JS_UNDEFINED;
    Op o = {.kind = OP_CURSOR, .s = s.s, .ix = s.ix, .src = s.self, .cur = c->o.self, .count = 1};
    return c->req = place(w->w, s.t, &o, 0);
}

WEB_OP(IDBObjectStore, get) { return ranged(w, false, OP_GET, w->a[0].v, false, 0, 0); }

WEB_OP(IDBObjectStore, getKey) { return ranged(w, false, OP_GET_KEY, w->a[0].v, false, 0, 0); }

WEB_OP(IDBObjectStore, count) {
    return ranged(w, false, OP_COUNT, w->a[0].v ? w->a[0].v : JS_UNDEFINED, true, 0, 0);
}

WEB_OP(IDBObjectStore, getAll) { return ranged_all(w, false, OP_ALL); }

WEB_OP(IDBObjectStore, getAllKeys) { return ranged_all(w, false, OP_ALL_KEYS); }

WEB_OP(IDBObjectStore, getAllRecords) { return ranged_all(w, false, OP_ALL_RECORDS); }

WEB_OP(IDBObjectStore, openCursor) { return cursor(w, false, false); }

WEB_OP(IDBObjectStore, openKeyCursor) { return cursor(w, false, true); }

WEB_OP(IDBIndex, get) { return ranged(w, true, OP_GET, w->a[0].v, false, 0, 0); }

WEB_OP(IDBIndex, getKey) { return ranged(w, true, OP_GET_KEY, w->a[0].v, false, 0, 0); }

WEB_OP(IDBIndex, count) {
    return ranged(w, true, OP_COUNT, w->a[0].v ? w->a[0].v : JS_UNDEFINED, true, 0, 0);
}

WEB_OP(IDBIndex, getAll) { return ranged_all(w, true, OP_ALL); }

WEB_OP(IDBIndex, getAllKeys) { return ranged_all(w, true, OP_ALL_KEYS); }

WEB_OP(IDBIndex, getAllRecords) { return ranged_all(w, true, OP_ALL_RECORDS); }

WEB_OP(IDBIndex, openCursor) { return cursor(w, true, false); }

WEB_OP(IDBIndex, openKeyCursor) { return cursor(w, true, true); }

#define STORE ((StoreObj*)w->self)

/**
 * Take the key of a record from its value, for a store with in-line keys; false when it threw.
 * @param w (WCall*)
 * @param s (const Src*)
 * @param o (Op*) has the saved value and gets the key, unless one has to be generated
 * @param at (const Buf*) the key it must be equal to, for a cursor's update(), or NULL
 * @return (bool)
 */
static bool key_from_value(WCall* w, const Src* s, Op* o, const Buf* at) {
    const KeyPath* kp = &s->s->kp;
    JSValue doc       = web_value_load(w->w, buf_str(&o->val)), k;
    int r             = js_is_exception(doc) ? -1 : idb_eval(w->w, doc, kp, &k);
    if (r < 0)
        return false;
    if (r)
        o->has_key = idb_key(w->cx, k, &o->key, 0);
    bool bad = r ? !o->has_key : at || !s->s->autoinc || !idb_can_inject(w->w, doc, kp->p.p[0]);
    HOLD(doc);
    if (!bad && at && !str_eq(buf_str(&o->key), buf_str(at))) {
        web_fail(w, "DataError",
                 "The effective object store of this cursor uses in-line keys and "
                 "evaluating the key path of the value parameter results in a different "
                 "value than the cursor's effective key.");
        return false;
    }
    if (bad && !js_has_exception(w->cx))
        web_fail(w, "DataError",
                 r               ? "Evaluating the object store's key path yielded a value that is "
                                   "not a valid key."
                 : s->s->autoinc ? "A generated key could not be inserted into the value."
                                 : "Evaluating the object store's key path did not yield a value.");
    return !bad;
}

/**
 * The clone, and the key that goes with it. at: cursor.update, where the key must stay the same.
 * @param w (WCall*)
 * @param s (const Src*)
 * @param kind (OpKind)
 * @param v (JSValue)
 * @param key (JSValue)
 * @param at (const Buf*)
 * @return (JSValue)
 */
static JSValue put(WCall* w, const Src* s, OpKind kind, JSValue v, JSValue key, const Buf* at) {
    Op o = {.kind = (u8)kind, .s = s->s, .src = s->self};
    if (!usable(w, s, true))
        return JS_EXCEPTION;
    bool given = key && !js_is_undefined(key), in_line = s->s->kp.set;
    if (!at) {
        if (in_line && given)
            return web_fail(
                w, "DataError",
                "The object store uses in-line keys and the key parameter was provided.");
        if (!in_line && !s->s->autoinc && !given)
            return web_fail(w, "DataError",
                            "The object store uses out-of-line keys and has no key generator and "
                            "the key parameter was not provided.");
        if (given && !(o.has_key = idb_key(w->cx, key, &o.key, 0))) {
            op_free(&o);
            return data_error(w);
        }
    }
    s->t->active = false;
    bool ok      = web_value_save(w, v, &o.val);
    s->t->active = !s->t->finished && !s->t->committing;
    if (ok && s->t->finished) {
        web_fail(w, "TransactionInactiveError", "The transaction is finished.");
        ok = false;
    }
    if (ok && in_line)
        ok = key_from_value(w, s, &o, at);
    else if (ok && at) {
        buf_puts(&o.key, buf_str(at));
        o.has_key = true;
    }
    if (!ok) {
        op_free(&o);
        return JS_EXCEPTION;
    }
    return place(w->w, s->t, &o, 0);
}

WEB_OP(IDBObjectStore, put) {
    Src s = src_of(w, false);
    return put(w, &s, OP_PUT, w->a[0].v, w->argc > 1 ? w->a[1].v : 0, NULL);
}

WEB_OP(IDBObjectStore, add) {
    Src s = src_of(w, false);
    return put(w, &s, OP_ADD, w->a[0].v, w->argc > 1 ? w->a[1].v : 0, NULL);
}

WEB_OP(IDBObjectStore, delete) { return ranged(w, false, OP_DELETE, w->a[0].v, false, 0, 0); }

WEB_OP(IDBObjectStore, clear) {
    Src s = src_of(w, false);
    Op o  = {.kind = OP_CLEAR, .s = s.s, .src = s.self};
    return usable(w, &s, true) ? place(w->w, s.t, &o, 0) : JS_EXCEPTION;
}

/**
 * For what only an upgrade may do. false: threw
 * @param w (WCall*)
 * @param s (const Src*)
 * @return (bool)
 */
static bool may_change(WCall* w, const Src* s) {
    if (s->t->mode != TX_CHANGE) {
        web_fail(w, "InvalidStateError",
                 "The database is not running a version change transaction.");
        return false;
    }
    return usable(w, s, true);
}

WEB_GET(IDBObjectStore, name) { return name_js(w->w, &STORE->s->name); }

WEB_SET(IDBObjectStore, name) {
    Src s = src_of(w, false);
    if (!may_change(w, &s))
        return JS_EXCEPTION;
    if (str_eq(s.s->name, w->a[0].s))
        return JS_UNDEFINED;
    if (idb_store_find(s.t->tx->db, w->a[0].s))
        return web_fail(w, "ConstraintError",
                        "An object store with the specified name already exists.");
    idb_lock();
    idb_store_rename(s.t->tx, s.s, w->a[0].s);
    idb_unlock();
    return JS_UNDEFINED;
}

WEB_GET(IDBObjectStore, keyPath) { return STORE->path; }

WEB_GET(IDBObjectStore, transaction) { return STORE->tx; }

WEB_GET(IDBObjectStore, autoIncrement) { return js_bool(STORE->s->autoinc); }

WEB_GET(IDBObjectStore, indexNames) {
    Names l = {0};
    idb_lock();
    if (!STORE->s->dead)
        for (size_t i = 0; i < STORE->s->ix.n; i++)
            add_name(&l, STORE->s->ix.p[i]->name);
    idb_unlock();
    return names_js(w->w, &l);
}

/**
 * Return the IDBIndex for ix, the same object each time.
 * @param w (Web*)
 * @param s (StoreObj*)
 * @param ix (Index*)
 * @return (JSValue)
 */
static JSValue index_obj(Web* w, StoreObj* s, Index* ix) {
    for (size_t i = 0; i < s->ix.n; i++)
        if (((IndexObj*)OP(s->ix.p[i]))->ix == ix)
            return s->ix.p[i];
    atomic_fetch_add(&ix->refs, 1);
    IndexObj* x = web_obj_new(w, WI_IDBIndex, sizeof *x);
    JSValue v   = x->o.self;
    x->ix       = ix;
    x->store    = SELF(s);
    x->path     = idb_keypath_js(w, &ix->kp);
    vec_push(&s->ix, v);
    return v;
}

WEB_OP(IDBObjectStore, index) {
    Src s = src_of(w, false);
    if (s.s->dead || s.t->finished)
        return web_fail(w, "InvalidStateError",
                        s.s->dead ? "The object store has been deleted."
                                  : "The transaction has finished.");
    Index* ix = idb_index_find(s.s, w->a[0].s);
    return ix ? index_obj(w->w, STORE, ix)
              : web_fail(w, "NotFoundError", "The specified index was not found.");
}

WEB_OP(IDBObjectStore, createIndex) {
    Src s = src_of(w, false);
    if (!may_change(w, &s))
        return JS_EXCEPTION;
    if (idb_index_find(s.s, w->a[0].s))
        return web_fail(w, "ConstraintError", "An index with the specified name already exists.");
    if (!path_ok(&w->a[1]))
        return web_fail(w, "SyntaxError", "The keyPath argument contains an invalid key path.");
    bool multi = w->a[2].dict[WD_IDBIndexParameters_multiEntry].b;
    if (multi && w->a[1].kind == WT_SEQ)
        return web_fail(w, "InvalidAccessError",
                        "The keyPath argument was an array and the multiEntry option is true.");
    idb_lock();
    Index* ix = idb_index_new(s.t->tx, s.s, w->a[0].s);
    path_of(&w->a[1], &ix->kp);
    ix->multi  = multi;
    ix->unique = w->a[2].dict[WD_IDBIndexParameters_unique].b;
    ix->ready  = !s.s->t.count && s.t->head == s.t->q.n;
    idb_unlock();
    JSValue v = index_obj(w->w, STORE, ix);
    if (!ix->ready) {
        Op o = {.kind = OP_BUILD, .s = s.s, .ix = ix, .src = v};
        vec_push(&s.t->q, o);
        schedule(w->w, s.t);
    }
    return v;
}

WEB_OP(IDBObjectStore, deleteIndex) {
    Src s = src_of(w, false);
    if (!may_change(w, &s))
        return JS_EXCEPTION;
    Index* ix = idb_index_find(s.s, w->a[0].s);
    if (!ix)
        return web_fail(w, "NotFoundError", "The specified index was not found.");
    idb_lock();
    idb_index_drop(s.t->tx, s.s, ix);
    idb_unlock();
    return JS_UNDEFINED;
}

#define INDEX ((IndexObj*)w->self)

WEB_GET(IDBIndex, name) { return name_js(w->w, &INDEX->ix->name); }

WEB_SET(IDBIndex, name) {
    Src s = src_of(w, true);
    if (!may_change(w, &s))
        return JS_EXCEPTION;
    if (str_eq(s.ix->name, w->a[0].s))
        return JS_UNDEFINED;
    if (idb_index_find(s.s, w->a[0].s))
        return web_fail(w, "ConstraintError", "An index with the specified name already exists.");
    idb_lock();
    idb_index_rename(s.t->tx, s.s, s.ix, w->a[0].s);
    idb_unlock();
    return JS_UNDEFINED;
}

WEB_GET(IDBIndex, objectStore) { return INDEX->store; }

WEB_GET(IDBIndex, keyPath) { return INDEX->path; }

WEB_GET(IDBIndex, multiEntry) { return js_bool(INDEX->ix->multi); }

WEB_GET(IDBIndex, unique) { return js_bool(INDEX->ix->unique); }

WEB_GET(IDBRecord, key) { return ((RecObj*)w->self)->key; }

WEB_GET(IDBRecord, primaryKey) { return ((RecObj*)w->self)->pk; }

WEB_GET(IDBRecord, value) { return ((RecObj*)w->self)->val; }

#define CUR ((CurObj*)w->self)

WEB_GET(IDBCursor, source) { return CUR->source; }

WEB_GET(IDBCursor, direction) {
    static const char* const d[] = {"next", "nextunique", "prev", "prevunique"};
    return web_str(w->w, str_c(d[CUR->dir]));
}

WEB_GET(IDBCursor, key) { return CUR->key; }

WEB_GET(IDBCursor, primaryKey) { return CUR->pk; }

WEB_GET(IDBCursor, request) { return CUR->req; }

WEB_GET(IDBCursorWithValue, value) { return CUR->val; }

/**
 * Return store, index and transaction behind a cursor.
 * @param c (const CurObj*)
 * @return (Src)
 */
static Src cur_src(const CurObj* c) {
    IndexObj* x = web_unwrap(c->source, WI_IDBIndex);
    StoreObj* s = OP(x ? x->store : c->source);
    return (Src){s->s, x ? x->ix : NULL, OP(s->tx), c->source};
}

/**
 * Check that the cursor `this` stands on a record; throws when not.
 * @param w (WCall*)
 * @return (bool)
 */
static bool has_value(WCall* w) {
    if (CUR->got)
        return true;
    web_fail(w, "InvalidStateError", "The cursor is being iterated or has iterated past its end.");
    return false;
}

/**
 * Return the key at the cursor's position, borrowed.
 * @param c (const CurObj*)
 * @return (Str)
 */
static Str cur_ik(const CurObj* c) { return str_sub(buf_str(&c->at), 0, c->split); }

/**
 * Return the primary key at the cursor's position, borrowed.
 * @param c (const CurObj*)
 * @param index (bool)
 * @return (Str)
 */
static Str cur_pk(const CurObj* c, bool index) {
    return index ? str_sub(buf_str(&c->at), c->split, c->at.n) : buf_str(&c->at);
}

/**
 * Queue the next iteration of the cursor `this`, on its own request.
 * @param w (WCall*)
 * @param s (const Src*)
 * @param o (Op*)
 * @return (JSValue)
 */
static JSValue move(WCall* w, const Src* s, Op* o) {
    CUR->got = false;
    o->kind  = OP_CURSOR;
    o->s     = s->s;
    o->ix    = s->ix;
    o->src   = s->self;
    o->cur   = w->this_val;
    place(w->w, s->t, o, CUR->req);
    return JS_UNDEFINED;
}

WEB_OP(IDBCursor, advance) {
    Src s = cur_src(CUR);
    if (!w->a[0].u)
        return web_type_error(
            w, "A count argument with value 0 (zero) was supplied, must be greater than 0.");
    if (!usable(w, &s, false) || !has_value(w))
        return JS_EXCEPTION;
    Op o = {.count = w->a[0].u};
    return move(w, &s, &o);
}

WEB_OP(IDBCursor, continue) {
    Src s = cur_src(CUR);
    if (!usable(w, &s, false) || !has_value(w))
        return JS_EXCEPTION;
    Op o = {.count = 1};
    if (w->argc && w->a[0].v && !js_is_undefined(w->a[0].v)) {
        if (!(o.has_key = idb_key(w->cx, w->a[0].v, &o.key, 0))) {
            op_free(&o);
            return data_error(w);
        }
        int c = str_cmp(buf_str(&o.key), cur_ik(CUR));
        if (CUR->dir < 2 ? c <= 0 : c >= 0) {
            op_free(&o);
            return web_fail(w, "DataError",
                            "The parameter is %s than or equal to this cursor's position.",
                            CUR->dir < 2 ? "less" : "greater");
        }
    }
    return move(w, &s, &o);
}

WEB_OP(IDBCursor, continuePrimaryKey) {
    Src s = cur_src(CUR);
    if (!usable(w, &s, false))
        return JS_EXCEPTION;
    if (!s.ix || CUR->dir & 1)
        return web_fail(w, "InvalidAccessError",
                        s.ix ? "The cursor's direction is not 'next' or 'prev'."
                             : "The cursor's source is not an index.");
    if (!has_value(w))
        return JS_EXCEPTION;
    Op o = {.count = 1, .has_key = true};
    if (!idb_key(w->cx, w->a[0].v, &o.key, 0) || !idb_key(w->cx, w->a[1].v, &o.pk, 0)) {
        op_free(&o);
        return data_error(w);
    }
    int c = str_cmp(buf_str(&o.key), cur_ik(CUR));
    if (!c)
        c = str_cmp(buf_str(&o.pk), cur_pk(CUR, true));
    if (CUR->dir < 2 ? c <= 0 : c >= 0) {
        op_free(&o);
        return web_fail(w, "DataError",
                        "The parameters are %s than or equal to this cursor's position.",
                        CUR->dir < 2 ? "less" : "greater");
    }
    return move(w, &s, &o);
}

/**
 * Check that update() and delete() are allowed on the cursor `this`; throws when not.
 * @param w (WCall*)
 * @param s (const Src*)
 * @return (bool)
 */
static bool may_write(WCall* w, const Src* s) {
    if (!usable(w, s, true) || !has_value(w))
        return false;
    if (CUR->key_only) {
        web_fail(w, "InvalidStateError", "The cursor is a key cursor.");
        return false;
    }
    return true;
}

WEB_OP(IDBCursor, update) {
    Src s = cur_src(CUR);
    if (!may_write(w, &s))
        return JS_EXCEPTION;
    Str pk    = cur_pk(CUR, s.ix);
    Buf at    = {(char*)pk.p, pk.n, 0};
    s.ix      = NULL;
    JSValue r = put(w, &s, OP_PUT, w->a[0].v, 0, &at);
    if (!js_is_exception(r))
        ((Req*)OP(r))->source = w->this_val;
    return r;
}

WEB_OP(IDBCursor, delete) {
    Src s = cur_src(CUR);
    if (!may_write(w, &s))
        return JS_EXCEPTION;
    Op o = {.kind = OP_DELETE, .s = s.s, .src = s.self};
    only(&o.r, cur_pk(CUR, s.ix));
    JSValue r             = place(w->w, s.t, &o, 0);
    ((Req*)OP(r))->source = w->this_val;
    return r;
}
