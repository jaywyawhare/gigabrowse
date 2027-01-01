#include "sw.h"
#include "link.h"
#include "os.h"
#include <stdatomic.h>
#include <math.h>
#include <time.h>

/**
 * Return an owned, NUL-terminated copy of s.
 * @param s (Str)
 * @return (Str)
 */
static Str dup(Str s) { return str_n(str_dupz(s), s.n); }

typedef struct Post {
    u32 tag;
    void (*run)(Web* w, void* data);
    void (*drop)(void* data);
    void* data;
} Post;

struct WebInbox {
    pthread_mutex_t mu;
    pthread_cond_t cond;
    atomic_int refs;
    VEC(Post) q;
    bool closed, idle;
    Net* net;
    atomic_bool due;
};

/**
 * Create an inbox with one reference; posts wake the network loop net, if given.
 * @param net (Net*)
 * @return (WebInbox*)
 */
WebInbox* web_inbox_new(Net* net) {
    WebInbox* in = xcalloc(1, sizeof *in);
    pthread_mutex_init(&in->mu, NULL);
    pthread_cond_init(&in->cond, NULL);
    in->refs = 1;
    in->net  = net;
    return in;
}

/**
 * Return the inbox of w, created at the first use; borrowed.
 * @param w (Web*)
 * @return (WebInbox*)
 */
WebInbox* web_inbox(Web* w) {
    if (!w->inbox) {
        Browser* b       = w->page ? page_browser(w->page) : NULL;
        w->inbox         = web_inbox_new(b ? browser_net(b) : NULL);
        w->inbox->closed = w->dead;
    }
    return w->inbox;
}

/**
 * Take a reference; safe on any thread.
 * @param in (WebInbox*)
 * @return (WebInbox*)
 */
WebInbox* web_inbox_ref(WebInbox* in) {
    atomic_fetch_add(&in->refs, 1);
    return in;
}

/**
 * Drop a reference (NULL is allowed); the last one frees the inbox. Safe on any thread.
 * @param in (WebInbox*)
 * @return (void)
 */
void web_inbox_unref(WebInbox* in) {
    if (!in || atomic_fetch_sub(&in->refs, 1) != 1)
        return;
    vec_free(&in->q);
    pthread_mutex_destroy(&in->mu);
    pthread_cond_destroy(&in->cond);
    free(in);
}

/**
 * Post run(w, data) to another thread; a closed inbox calls drop at once.
 * @param in (WebInbox*)
 * @param tag (u32)
 * @param run (void (*)(Web* w, void* data))
 * @param drop (void (*)(void* data))
 * @param data (void*)
 * @return (void)
 */
void web_inbox_post(WebInbox* in, u32 tag, void (*run)(Web* w, void* data),
                    void (*drop)(void* data), void* data) {
    pthread_mutex_lock(&in->mu);
    bool closed = in->closed;
    if (!closed) {
        vec_push(&in->q, (Post){tag, run, drop, data});
        in->idle = false;
        atomic_store(&in->due, true);
        if (in->net)
            net_nudge(in->net);
        pthread_cond_broadcast(&in->cond);
    }
    pthread_mutex_unlock(&in->mu);
    if (closed && drop)
        drop(data);
}

/**
 * Return true if messages wait in the inbox of w.
 * @param w (Web*)
 * @return (bool)
 */
bool web_inbox_due(Web* w) { return w->inbox && atomic_load(&w->inbox->due); }

/**
 * Take the first message with this tag, 0 for any; false if there is none.
 * @param in (WebInbox*)
 * @param tag (u32)
 * @param p (Post*)
 * @return (bool)
 */
static bool inbox_take(WebInbox* in, u32 tag, Post* p) {
    pthread_mutex_lock(&in->mu);
    size_t i = 0;
    while (tag && i < in->q.n && in->q.p[i].tag != tag)
        i++;
    bool got = i < in->q.n;
    if (got) {
        *p = in->q.p[i];
        vec_remove(&in->q, i);
    }
    if (!in->q.n)
        atomic_store(&in->due, false);
    pthread_mutex_unlock(&in->mu);
    return got;
}

/**
 * Run the messages that are there now, each followed by a microtask checkpoint.
 * @param in (WebInbox*)
 * @param w (Web*) whose inbox it is, or NULL for one that belongs to no realm
 * @return (bool) there were any
 */
bool web_inbox_drain(WebInbox* in, Web* w) {
    if (!atomic_load(&in->due))
        return false;
    web_inbox_ref(in);
    pthread_mutex_lock(&in->mu);
    Post* batch = in->q.p;
    size_t n    = in->q.n;
    in->q       = (typeof(in->q)){0};
    atomic_store(&in->due, false);
    pthread_mutex_unlock(&in->mu);
    for (size_t i = 0; i < n; i++) {
        if (w && w->dead) {
            if (batch[i].drop)
                batch[i].drop(batch[i].data);
            continue;
        }
        batch[i].run(w, batch[i].data);
        if (w && !w->dead && w->rt->depth == 0)
            web_microtasks(w);
    }
    free(batch);
    web_inbox_unref(in);
    return true;
}

/**
 * Run the messages that are there now for a realm.
 * @param w (Web*)
 * @return (void)
 */
void web_inbox_run(Web* w) { web_inbox_drain(w->inbox, w); }

/**
 * Close an inbox and drop what waits in it; NULL is allowed.
 * @param in (WebInbox*)
 * @return (void)
 */
void web_inbox_shut(WebInbox* in) {
    if (!in)
        return;
    pthread_mutex_lock(&in->mu);
    in->closed = true;
    in->net    = NULL;
    Post* q    = in->q.p;
    size_t n   = in->q.n;
    in->q      = (typeof(in->q)){0};
    atomic_store(&in->due, false);
    pthread_mutex_unlock(&in->mu);
    for (size_t i = 0; i < n; i++)
        if (q[i].drop)
            q[i].drop(q[i].data);
    free(q);
}

/**
 * Close the inbox of w and drop what waits in it.
 * @param w (Web*)
 * @return (void)
 */
void web_inbox_close(Web* w) { web_inbox_shut(w->inbox); }

/**
 * Sleeps until something arrives, stop is set or the deadline (now_ms) has come.
 * @param in (WebInbox*)
 * @param deadline (f64)
 * @param stop (atomic_bool*)
 * @param idle (bool)
 * @return (void)
 */
static void inbox_wait(WebInbox* in, f64 deadline, atomic_bool* stop, bool idle) {
    pthread_mutex_lock(&in->mu);
    f64 ms = deadline - now_ms();
    if (!in->q.n && !atomic_load(stop) && ms > 0) {
        in->idle = idle && ms > 5000;
        if (ms > 1e7)
            pthread_cond_wait(&in->cond, &in->mu);
        else
            os_cond_wait(&in->cond, &in->mu, ms);
        in->idle = false;
    }
    pthread_mutex_unlock(&in->mu);
}

/**
 * Change the number of answers that w waits for; while it is not 0, w is not idle.
 * @param w (Web*)
 * @param d (int)
 * @return (void)
 */
void web_background(Web* w, int d) { w->background += d; }

static Str web_worker_profile(const WorkerThread* th);

typedef struct MsgJob {
    WCall* w;
    const WSeq* move;
    Web* to;
    JSValue made;
    bool store;
    bool away;
} MsgJob;

/**
 * Clone hook: throw a DataCloneError.
 * @param cx (JSContext*)
 * @param msg (const char*)
 * @param ud (void*)
 * @return (void)
 */
static void msg_error(JSContext* cx, const char* msg, void* ud) {
    js_take_exception(cx);
    web_fail(((MsgJob*)ud)->w, "DataCloneError", "%s", msg);
}

/**
 * Clone hook: write a platform object, as an index if it is transferred; false if it cannot.
 * @param cx (JSContext*)
 * @param obj (JSValue)
 * @param out (Buf*)
 * @param ud (void*)
 * @return (bool)
 */
static bool msg_write_host(JSContext* cx, JSValue obj, Buf* out, void* ud) {
    MsgJob* j = ud;
    for (u32 i = 0; j->move && i < j->move->n; i++)
        if (j->move->v[i].v == obj) {
            buf_printf(out, "t%u", i);
            return true;
        }
    WebIfaceId id          = web_iface_of(obj);
    const WebClassOps* ops = id == WI_NONE ? NULL : web_ifaces[id].ops;
    if (!ops || !ops->save || (j->away && !web_msg_leaves(id)))
        return false;
    if (j->store)
        buf_printf(out, "n%s ", web_ifaces[id].name);
    else
        buf_printf(out, "o%u ", (u32)id);
    return ops->save(j->w->w, js_opaque_any(obj, NULL), out);
}

/**
 * Clone hook: make the platform object that msg_write_host wrote; null if it is unknown.
 * @param cx (JSContext*)
 * @param s (Str)
 * @param ud (void*)
 * @return (JSValue)
 */
static JSValue msg_read_host(JSContext* cx, Str s, void* ud) {
    MsgJob* j = ud;
    if (s.n && s.p[0] == 'n') {
        ptrdiff_t sp = str_find_ch(s, ' ');
        for (int id = 0; sp > 0 && id < WI_COUNT; id++)
            if (web_ifaces[id].name &&
                str_eq(str_sub(s, 1, (size_t)sp), str_c(web_ifaces[id].name)))
                return web_ifaces[id].ops && web_ifaces[id].ops->load
                           ? web_ifaces[id].ops->load(j->to, (WebIfaceId)id,
                                                      str_sub(s, (size_t)sp + 1, s.n))
                           : JS_NULL;
        return JS_NULL;
    }
    u32 n    = 0;
    size_t i = 1;
    for (; i < s.n && s.p[i] >= '0' && s.p[i] <= '9' && n < 100000; i++)
        n = n * 10 + (u32)(s.p[i] - '0');
    if (s.n && s.p[0] == 't')
        return js_get_index(cx, j->made, n);
    const WebClassOps* ops = s.n && s.p[0] == 'o' && n < WI_COUNT ? web_ifaces[n].ops : NULL;
    return ops && ops->load ? ops->load(j->to, (WebIfaceId)n, str_sub(s, MIN(i + 1, s.n), s.n))
                            : JS_NULL;
}

/**
 * Free a message and discard the ports that were not received; NULL is allowed.
 * @param m (WebMsg*)
 * @return (void)
 */
void web_msg_free(WebMsg* m) {
    if (!m)
        return;
    if (m->c)
        js_clone_free(m->c);
    for (size_t i = 0; i < m->ports.n; i++)
        web_port_discard(m->ports.p[i]);
    for (size_t i = 0; i < m->moved.n; i++)
        web_move_drop(m->moved.p[i]);
    vec_free(&m->moved);
    vec_free(&m->moved_at);
    vec_free(&m->ports);
    vec_free(&m->at);
    free(m);
}

/**
 * Serialize v and transfer the objects of move; the caller frees it.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param move (const WSeq*)
 * @param away (bool) it goes to another process
 * @return (WebMsg*) NULL = threw
 */
static WebMsg* write_msg(WCall* w, JSValue v, const WSeq* move, bool away) {
    u32 n        = move ? move->n : 0;
    JSValue* raw = arena_array(&w->ar, JSValue, n + 1);
    for (u32 i = 0; i < n; i++) {
        raw[i] = move->v[i].v;
        if (!js_opaque_any(raw[i], NULL))
            continue;
        const bool moves = !away && web_moves(raw[i]);
        if (moves && !web_move_check(w, raw[i]))
            return NULL;
        if (!moves && !web_unwrap(raw[i], WI_MessagePort)) {
            web_fail(
                w, "DataCloneError",
                "Value at index %u does not have a type that can be transferred to another thread.",
                i);
            return NULL;
        }
        for (u32 k = 0; k < i; k++)
            if (raw[k] == raw[i]) {
                web_fail(w, "DataCloneError", "%s at index %u is a duplicate of an earlier one.",
                         moves ? "Object" : "Port", i);
                return NULL;
            }
    }
    MsgJob j       = {.w = w, .move = move, .away = away};
    JSCloneHooks h = {.write_host = msg_write_host, .throw_error = msg_error, .ud = &j};
    JSCloned* c    = js_clone_write(w->cx, v, raw, (int)n, &h);
    if (!c)
        return NULL;
    if (web_unshared(w->w) && js_clone_shares(c)) {
        js_clone_free(c);
        web_fail(w, "DataCloneError",
                 "SharedArrayBuffer transfer requires self.crossOriginIsolated.");
        return NULL;
    }
    WebMsg* m = xcalloc(1, sizeof *m);
    m->c      = c;
    m->nmove  = n;
    if (js_clone_bound(c))
        m->cluster = web_cluster(w->w);
    for (u32 i = 0; i < n; i++)
        if (web_moves(raw[i])) {
            void* t = web_move_out(w, raw[i]);
            if (!t) {
                web_msg_free(m);
                return NULL;
            }
            vec_push(&m->moved, t);
            vec_push(&m->moved_at, i);
        } else if (js_opaque_any(raw[i], NULL)) {
            void* t = web_port_detach(w, web_unwrap(raw[i], WI_MessagePort));
            if (!t) {
                if (!js_has_exception(w->cx))
                    web_fail(w, "DataCloneError", "Port at index %u is already neutered.", i);
                web_msg_free(m);
                return NULL;
            }
            vec_push(&m->ports, t);
            vec_push(&m->at, i);
        }
    return m;
}

/**
 * Serialize a value for another thread; see write_msg.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param move (const WSeq*)
 * @return (WebMsg*)
 */
WebMsg* web_msg_write(WCall* w, JSValue v, const WSeq* move) {
    return write_msg(w, v, move, false);
}

/**
 * Serialize a value for another process, which takes fewer kinds of objects; see write_msg.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param move (const WSeq*)
 * @return (WebMsg*)
 */
WebMsg* web_msg_write_away(WCall* w, JSValue v, const WSeq* move) {
    return write_msg(w, v, move, true);
}

/**
 * Deserialize a message in the realm to; *ports (may be NULL) gets the frozen port array.
 * @param to (Web*)
 * @param m (WebMsg*)
 * @param ports (JSValue*)
 * @return (JSValue)
 */
JSValue web_msg_read(Web* to, WebMsg* m, JSValue* ports) {
    JSContext* cx = to->cx;
    MsgJob j      = {.to = to, .made = js_array(cx, NULL, 0)};
    JSValue list  = js_array(cx, NULL, 0);
    for (u32 i = 0, k = 0, b = 0; i < m->nmove; i++) {
        bool port = k < m->at.n && m->at.p[k] == i;
        js_array_push(cx, j.made,
                      port ? web_port_attach(to, m->ports.p[k++])
                      : b < m->moved_at.n && m->moved_at.p[b] == i
                          ? web_move_in(to, m->moved.p[b++])
                          : JS_NULL);
        if (port)
            js_array_push(cx, list, js_get_index(cx, j.made, i));
    }
    m->ports.n = m->moved.n = 0;
    if (m->cluster && m->cluster != web_cluster(to))
        return js_throw_error(cx, JS_TYPE_ERROR, "The message is for another agent cluster");
    JSCloneHooks h = {.read_host = msg_read_host, .ud = &j};
    JSValue v      = js_clone_read(cx, m->c, &h);
    if (ports)
        *ports = web_frozen(to, list);
    HOLD(j.made);
    return v;
}

/**
 * Append the bytes of a structured clone of v that is fit for storage; false = threw.
 * @param w (WCall*)
 * @param v (JSValue)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_value_save(WCall* w, JSValue v, Buf* out) {
    MsgJob j       = {.w = w, .store = true};
    JSCloneHooks h = {.write_host = msg_write_host, .throw_error = msg_error, .ud = &j};
    JSCloned* c    = js_clone_write(w->cx, v, NULL, 0, &h);
    if (!c)
        return false;
    Str s;
    bool ok = js_clone_bytes(c, &s);
    if (ok)
        buf_puts(out, s);
    else
        web_fail(w, "DataCloneError", "A SharedArrayBuffer can not be stored.");
    js_clone_free(c);
    return ok;
}

/**
 * Return the value that web_value_save wrote, or JS_EXCEPTION.
 * @param w (Web*)
 * @param bytes (Str)
 * @return (JSValue)
 */
JSValue web_value_load(Web* w, Str bytes) {
    MsgJob j       = {.to = w};
    JSCloneHooks h = {.read_host = msg_read_host, .ud = &j};
    return js_clone_read_bytes(w->cx, bytes, &h);
}

/**
 * Serialize a history state for another realm; the caller frees it.
 * @param w (Web*)
 * @param v (JSValue)
 * @return (JSCloned*) NULL = threw
 */
JSCloned* web_state_write(Web* w, JSValue v) {
    WCall me       = {.cx = w->cx, .w = w};
    MsgJob j       = {.w = &me};
    JSCloneHooks h = {.write_host = msg_write_host, .throw_error = msg_error, .ud = &j};
    return js_clone_write(w->cx, v, NULL, 0, &h);
}

/**
 * Return the value of a serialized history state in w.
 * @param w (Web*)
 * @param c (JSCloned*)
 * @return (JSValue)
 */
JSValue web_state_read(Web* w, JSCloned* c) {
    MsgJob j       = {.to = w};
    JSCloneHooks h = {.read_host = msg_read_host, .ud = &j};
    return js_clone_read(w->cx, c, &h);
}

/**
 * Return the profile directory, borrowed; empty if nothing is to be kept.
 * @param w (Web*)
 * @return (Str)
 */
Str web_profile_dir(Web* w) {
    if (w->worker)
        return web_worker_profile(w->worker);
    Browser* b = w->page ? page_browser(w->page) : NULL;
    return b && browser_net(b) ? net_profile_dir(browser_net(b)) : S("");
}

struct WorkerThread {
    atomic_int refs;
    atomic_bool stop, over;
    WebInbox *in, *_Atomic parent;
    Str url, name, origin, key, ua, dir;
    u64 owner;
    u64 cluster;
    bool gpc, isolated;
    u64 mask;
    bool worklet;
    bool module, secure, shared;
    struct WorkerObj* obj;
    bool background;
    Buf src;
    bool js_type, failed, running;
    VEC(WebInbox*) past;
    bool closing, ready;
    VEC(WebMsg*) held;
    void* host;
    u64 service;
    SwScripts* scripts;
    SwNews self;
    CspWorker csp;
    Str policy;
    bool revalidate;
};

static WebWorkerHooks host_hooks;

/**
 * Set what the host adds to the workers that start from now on.
 * @param h (const WebWorkerHooks*)
 * @return (void)
 */
void web_set_worker_hooks(const WebWorkerHooks* h) { host_hooks = *h; }

static atomic_ullong data_owners = 1ull << 63;

/**
 * Return a number for the origin of w: two global scopes with an opaque origin share it only if
 * that origin is the same.
 * @param w (Web*)
 * @return (u64)
 */
u64 web_blob_owner(Web* w) { return w->page ? page_origin_serial(w->page) : w->worker->owner; }

/**
 * Let nobody read a message: it was lost on its way here.
 * @param m (WebMsg*)
 * @return (void)
 */
void web_msg_lose(WebMsg* m) { m->cluster = NO_CLUSTER; }

/**
 * Return the number of the agent cluster of a worker.
 * @param th (const WorkerThread*)
 * @return (u64)
 */
u64 web_worker_cluster(const WorkerThread* th) { return th->cluster; }

/**
 * Return the storage key of a worker, borrowed.
 * @param th (const WorkerThread*)
 * @return (Str)
 */
Str web_worker_key(const WorkerThread* th) { return th->key; }

/**
 * Return true for a shared worker.
 * @param th (const WorkerThread*)
 * @return (bool)
 */
bool web_worker_shared(const WorkerThread* th) { return th->shared; }

/**
 * Return the number of the version that a service worker runs, 0 for all others.
 * @param th (const WorkerThread*) or NULL
 * @return (u64)
 */
u64 web_worker_service(const WorkerThread* th) { return th ? th->service : 0; }

/**
 * Tell whether a worker may turn strings into code, reporting violations.
 * @param w (Web*) of the worker
 * @return (bool)
 */
bool web_worker_evals(Web* w) {
    web_worker_breaches(w, S("eval"), S(""));
    return w->worker->csp.evals;
}

/**
 * Tell what the policy of a worker asks of strings that become code.
 * @param th (const WorkerThread*)
 * @return (CspTrust)
 */
CspTrust web_worker_trust(const WorkerThread* th) { return th->csp.trust; }

/**
 * Return what the requests of a worker are held to.
 * @param th (const WorkerThread*)
 * @return (const CspWorker*) borrowed, on the thread of the worker
 */
const CspWorker* web_worker_rules(const WorkerThread* th) { return &th->csp; }

/**
 * Hold a worker to the policies that came with its script, in place of those of its creator.
 * @param th (WorkerThread*)
 * @param r (const NetResponse*)
 * @return (bool) false: its creator is careful about what others give
 * (Cross-Origin-Embedder-Policy) and may not have a worker that is not
 */
static bool hold_to(WorkerThread* th, const NetResponse* r) {
    const CspWorker old = th->csp;
    th->csp             = csp_of_worker(r, th->secure);
    th->policy          = referrer_policy_parse(&r->headers);
    csp_unref(old.csp);
    return th->shared || !old.embed || th->csp.embed;
}

/**
 * Hold a module worker to the policies that came with its first module.
 * @param w (Web*)
 * @param url (Str) that was asked for
 * @param r (const NetResponse*)
 * @return (bool) false: the worker may not run
 */
bool web_worker_headers(Web* w, Str url, const NetResponse* r) {
    WorkerThread* th = w->worker;
    bool http        = str_eq(r->url.scheme, S("http")) || str_eq(r->url.scheme, S("https"));
    if (!th || !th->module || th->service || th->worklet || !http || !str_eq(url, th->url))
        return true;
    return hold_to(th, r);
}

/**
 * Tell whether it is the thread of a worklet.
 * @param th (const WorkerThread*)
 * @return (bool)
 */
bool web_worker_is_worklet(const WorkerThread* th) { return th->worklet; }

/**
 * Return the inbox of a worklet, borrowed.
 * @param th (const WorkerThread*)
 * @return (WebInbox*)
 */
WebInbox* web_worklet_inbox(const WorkerThread* th) { return th->in; }

/**
 * Return the inbox of the thread that a worker reports to, borrowed.
 * @param w (Web*)
 * @return (WebInbox*)
 */
WebInbox* web_worker_parent(Web* w) { return w->worker->parent; }

/**
 * Return the profile directory of a worker, borrowed.
 * @param th (const WorkerThread*)
 * @return (Str)
 */
static Str web_worker_profile(const WorkerThread* th) { return th->dir; }

typedef struct WorkerObj {
    WebTarget t;
    WorkerThread* th;
} WorkerObj;

/**
 * Drop a reference to a worker; the last one, on either thread, frees it.
 * @param p (void*)
 * @return (void)
 */
static void th_unref(void* p) {
    WorkerThread* th = p;
    if (atomic_fetch_sub(&th->refs, 1) != 1)
        return;
    web_inbox_unref(th->in);
    web_inbox_unref(th->parent);
    for (size_t i = 0; i < th->past.n; i++)
        web_inbox_unref(th->past.p[i]);
    vec_free(&th->past);
    free((char*)th->url.p);
    free((char*)th->name.p);
    free((char*)th->origin.p);
    free((char*)th->key.p);
    free((char*)th->ua.p);
    free((char*)th->dir.p);
    buf_free(&th->src);
    sw_scripts_unref(th->scripts);
    sw_news_free(&th->self);
    csp_unref(th->csp.csp);
    free(th);
}

/**
 * Take a reference to a worker.
 * @param th (WorkerThread*)
 * @return (WorkerThread*)
 */
static WorkerThread* th_ref(WorkerThread* th) {
    atomic_fetch_add(&th->refs, 1);
    return th;
}

static atomic_int ending;

/**
 * Tell a worker thread to end and wake it; does not wait for it.
 * @param th (WorkerThread*)
 * @return (void)
 */
static void th_stop(WorkerThread* th) {
    if (!atomic_exchange(&th->stop, true) && th->running)
        atomic_fetch_add(&ending, 1);
    pthread_mutex_lock(&th->in->mu);
    pthread_cond_broadcast(&th->in->cond);
    pthread_mutex_unlock(&th->in->mu);
}

/**
 * Interrupt hook of a worker's runtime: true once it has to stop.
 * @param ud (void*)
 * @return (bool)
 */
static bool interrupted(void* ud) {
    return atomic_load_explicit(&((WorkerThread*)ud)->stop, memory_order_relaxed);
}

/**
 * Message that only wakes the receiver.
 * @param w (Web*)
 * @param data (void*)
 * @return (void)
 */
static void nothing(Web* w, void* data) {
    UNUSED(w);
    UNUSED(data);
}

/**
 * Wake hook of a worker's runtime: post an empty message to its inbox.
 * @param ud (void*)
 * @return (void)
 */
static void woken(void* ud) { web_inbox_post(ud, 0, nothing, NULL, NULL); }

/**
 * Return the URL of the document or worker, borrowed.
 * @param w (Web*)
 * @return (Str)
 */
Str web_url(Web* w) { return w->doc ? w->doc->url : w->worker ? w->worker->url : S(""); }

/**
 * Return the URL that relative URLs of w resolve against, borrowed.
 * @param w (Web*)
 * @return (Str)
 */
Str web_base_url(Web* w) { return w->doc ? w->doc->base_url : web_url(w); }

/**
 * Append url resolved against the base URL; appends it unchanged and returns false if invalid.
 * @param w (Web*)
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_resolve(Web* w, Str url, Buf* out) {
    Url b, u;
    bool based = url_parse(web_base_url(w), NULL, &b), ok = url_parse(url, based ? &b : NULL, &u);
    buf_puts(out, ok ? u.href : url);
    if (ok)
        url_free(&u);
    if (based)
        url_free(&b);
    return ok;
}

/**
 * Append the origin of a worker; false if w is a window.
 * @param w (Web*)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_worker_origin(Web* w, Buf* out) {
    if (!w->worker)
        return false;
    buf_puts(out, w->worker->origin);
    return true;
}

typedef struct Relay {
    atomic_int refs;
    u32 tag;
    WebInbox *home, *via;
    NetFetch f;
    Arena ar;
    Headers h;
    NetCallbacks cb;
    bool cancelled, done;
    Web* pw;
    NetRequest* req;
    bool aborted;
    i64 lying, told;
    i64 fresh;
    bool taking;
    atomic_llong read;
    atomic_bool telling;
    CspWorker who;
    u64 service;
    bool adopted, keeps;
    VEC(struct Piece*) early;
    Buf script;
} Relay;

typedef struct Piece {
    Relay* r;
    int kind;
    NetResponse resp;
    Buf b;
    char* error;
    u64 sent, total;
} Piece;

enum { P_HEADERS, P_DATA, P_DONE, P_SENT };

static atomic_uint next_tag = 1;

/**
 * Drop a reference to a relayed fetch; the last one, on either thread, frees it.
 * @param p (void*)
 * @return (void)
 */
static void relay_unref(void* p) {
    Relay* r = p;
    if (atomic_fetch_sub(&r->refs, 1) != 1)
        return;
    web_inbox_unref(r->home);
    web_inbox_unref(r->via);
    csp_unref(r->who.csp);
    buf_free(&r->script);
    headers_free(&r->h);
    arena_free(&r->ar);
    free(r);
}

/**
 * Take a reference to a relayed fetch.
 * @param r (Relay*)
 * @return (Relay*)
 */
static Relay* relay_ref(Relay* r) {
    atomic_fetch_add(&r->refs, 1);
    return r;
}

/**
 * Append copies of all headers of from, which may be NULL.
 * @param to (Headers*)
 * @param from (const Headers*)
 * @return (void)
 */
static void copy_headers(Headers* to, const Headers* from) {
    for (size_t i = 0; from && i < from->n; i++)
        headers_add(to, from->p[i].name, from->p[i].value);
}

/**
 * Set to to a parsed copy of from, empty if from is.
 * @param to (Url*)
 * @param from (const Url*)
 * @return (void)
 */
static void copy_url(Url* to, const Url* from) {
    if (!from->href.n || !url_parse(from->href, NULL, to))
        *to = (Url){.port = -1};
}

/**
 * Free a piece of a response.
 * @param p (void*)
 * @return (void)
 */
static void piece_free(void* p) {
    Piece* x = p;
    if (x->kind == P_HEADERS) {
        free((char*)x->resp.status_text.p);
        free((char*)x->resp.raw_via.p);
        headers_free(&x->resp.headers);
        headers_free(&x->resp.raw_headers);
        if (x->resp.url.href.p)
            url_free(&x->resp.url);
        if (x->resp.raw_url.href.p)
            url_free(&x->resp.raw_url);
    }
    buf_free(&x->b);
    free(x->error);
    relay_unref(x->r);
    free(x);
}

/**
 * Collect a script that a service worker imports while it is new, and keep it when it is whole.
 * @param w (Web*)
 * @param x (const Piece*)
 * @return (void)
 */
static void keep_script(Web* w, const Piece* x) {
    Relay* r = x->r;
    if (x->kind == P_HEADERS)
        r->keeps = !x->resp.raw_status || (x->resp.raw_status >= 200 && x->resp.raw_status < 300);
    if (x->kind == P_DATA)
        buf_puts(&r->script, buf_str(&x->b));
    if (x->kind == P_DONE && !x->error)
        sw_scripts_add(w->worker->scripts, r->f.url, buf_str(&r->script));
}

/**
 * Tell the network how much of a body lies here or with the worker unread, so that it does not
 * bring gigabytes that nobody asks for.
 * @param pw (Web*) the parent, or NULL for a service worker's
 * @param r (Relay*)
 * @return (void)
 */
static void relay_tell(Web* pw, Relay* r) {
    const i64 more = r->lying - r->told;
    if (!r->req || !more)
        return;
    r->told = r->lying;
    if (pw)
        web_fetch_unread(pw, r->req, (ptrdiff_t)more);
    else
        net_unread(r->req, (ptrdiff_t)more);
}

/**
 * Message to the parent: the worker has read some of the body.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void relay_eased(Web* pw, void* p) {
    Relay* r = p;
    atomic_store(&r->telling, false);
    r->lying -= atomic_exchange(&r->read, 0);
    relay_tell(pw, r);
    relay_unref(r);
}

/**
 * Count bytes that the worker has read, and see that the parent hears of them.
 * @param r (Relay*)
 * @param n (i64) less than 0: it keeps more
 * @return (void)
 */
static void relay_read(Relay* r, i64 n) {
    r->fresh += n;
    if (r->taking || r->cancelled || !r->fresh)
        return;
    atomic_fetch_add(&r->read, r->fresh);
    r->fresh = 0;
    if (!atomic_exchange(&r->telling, true))
        web_inbox_post(r->via, 0, relay_eased, relay_unref, relay_ref(r));
}

/**
 * Pass a piece of the response to the callbacks of the worker, unless it canceled.
 * @param w (Web*)
 * @param p (void*)
 * @return (void)
 */
static void piece_run(Web* w, void* p) {
    Piece* x = p;
    Relay* r = x->r;
    if (!r->cancelled && !r->adopted) {
        vec_push(&r->early, x);
        return;
    }
    if (r->keeps && !r->cancelled)
        keep_script(w, x);
    if (!r->cancelled) {
        if (x->kind == P_HEADERS && r->cb.headers)
            r->cb.headers(r->cb.ud, &x->resp);
        if (x->kind == P_DATA) {
            r->taking = true;
            if (r->cb.data)
                r->cb.data(r->cb.ud, buf_str(&x->b));
            r->taking = false;
            relay_read(r, (i64)x->b.n);
        }
        if (x->kind == P_SENT && r->cb.sent)
            r->cb.sent(r->cb.ud, x->sent, x->total);
        if (x->kind == P_DONE) {
            r->done = r->cancelled = true;
            w->background--;
            if (r->cb.done)
                r->cb.done(r->cb.ud, x->error);
            relay_unref(r);
        }
    }
    piece_free(x);
}

/**
 * Create a piece of the given kind that holds a reference to r.
 * @param r (Relay*)
 * @param kind (int)
 * @return (Piece*)
 */
static Piece* piece(Relay* r, int kind) {
    Piece* x = xcalloc(1, sizeof *x);
    x->r     = relay_ref(r);
    x->kind  = kind;
    return x;
}

/**
 * Post a piece to the worker.
 * @param x (Piece*)
 * @return (void)
 */
static void send_piece(Piece* x) {
    web_inbox_post(x->r->home, x->r->tag, piece_run, piece_free, x);
}

/**
 * Fetch callback in the parent: send a deep copy of the response headers.
 * @param ud (void*)
 * @param n (const NetResponse*)
 * @return (void)
 */
static void up_headers(void* ud, const NetResponse* n) {
    Piece* x            = piece(ud, P_HEADERS);
    x->resp             = *n;
    x->resp.status_text = dup(n->status_text);
    x->resp.raw_via     = dup(n->raw_via);
    x->resp.headers = x->resp.raw_headers = (Headers){0};
    copy_headers(&x->resp.headers, &n->headers);
    copy_headers(&x->resp.raw_headers, &n->raw_headers);
    copy_url(&x->resp.url, &n->url);
    copy_url(&x->resp.raw_url, &n->raw_url);
    send_piece(x);
}

/**
 * Fetch callback in the parent: send a chunk of the body.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void up_data(void* ud, Str s) {
    Relay* r = ud;
    Piece* x = piece(r, P_DATA);
    buf_puts(&x->b, s);
    r->lying += (i64)s.n;
    relay_tell(r->pw, r);
    send_piece(x);
}

/**
 * Fetch callback in the parent: send the upload progress.
 * @param ud (void*)
 * @param sent (u64)
 * @param total (u64)
 * @return (void)
 */
static void up_sent(void* ud, u64 sent, u64 total) {
    Piece* x = piece(ud, P_SENT);
    x->sent  = sent;
    x->total = total;
    send_piece(x);
}

/**
 * Take a fetch off the list of its parent: it is over there.
 * @param r (Relay*)
 * @return (void)
 */
static void relay_off(Relay* r) {
    for (size_t i = 0; r->pw && i < r->pw->relayed.n; i++)
        if (r->pw->relayed.p[i] == r) {
            vec_remove(&r->pw->relayed, i);
            return;
        }
}

/**
 * Fetch callback in the parent: send the end and drop the parent's reference.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void up_done(void* ud, const char* error) {
    Relay* r = ud;
    relay_off(r);
    Piece* x   = piece(r, P_DONE);
    x->error   = error ? str_dupz(str_c(error)) : NULL;
    r->req     = NULL;
    r->aborted = true;
    send_piece(x);
    relay_unref(r);
}

static NetRequest* start_fetch(Web* w, const CspWorker* who, const NetFetch* f,
                               const NetCallbacks* cb);

/**
 * Message to the parent: start the fetch for a worker.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void relay_start(Web* pw, void* p) {
    Relay* r = p;
    r->pw    = pw;
    if (r->aborted) {
        relay_unref(r);
        return;
    }
    NetCallbacks cb = {r, up_headers, up_data, up_done, r->cb.sent ? up_sent : NULL};
    NetRequest* q =
        pw ? start_fetch(pw, &r->who, &r->f, &cb) : sw_net(r->via, r->service, &r->f, &cb);
    if (!r->aborted) {
        r->req = q;
        if (pw)
            vec_push(&pw->relayed, r);
        relay_tell(pw, r);
        if (!q)
            up_done(r, "blocked: ");
    }
}

/**
 * The parent is gone: answer the worker with an error.
 * @param p (void*)
 * @return (void)
 */
static void relay_refuse(void* p) { up_done(p, "blocked: the page is gone"); }

/**
 * Message to the parent: cancel the fetch of a worker; drops the reference of the handle.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void relay_abort(Web* pw, void* p) {
    Relay* r = p;
    if (!r->aborted && r->req) {
        if (pw)
            web_fetch_cancel(pw, r->req);
        else
            net_cancel(r->req);
        r->req = NULL;
        relay_off(r);
        relay_unref(r);
    }
    r->aborted = true;
    relay_unref(r);
}

/**
 * End the requests that a realm has under way for its workers, as it ends itself: nobody would hear
 * of them any more.
 * @param w (Web*)
 * @return (void)
 */
void web_relays_stop(Web* w) {
    while (w->relayed.n) {
        Relay* r = vec_last(&w->relayed);
        web_fetch_cancel(w, r->req);
        up_done(r, "blocked: the page is gone");
    }
    vec_free(&w->relayed);
}

/**
 * Make a relayed fetch with two references: for the handle, and for the parent until it is over.
 * @param home (WebInbox*) of the worker
 * @param via (WebInbox*) of the parent
 * @param f (const NetFetch*) copied
 * @return (Relay*)
 */
static Relay* relay_new(WebInbox* home, WebInbox* via, const NetFetch* f) {
    Relay* r = xcalloc(1, sizeof *r);
    r->refs  = 2;
    r->tag   = atomic_fetch_add(&next_tag, 1);
    if (!r->tag)
        r->tag = atomic_fetch_add(&next_tag, 1);
    r->home = web_inbox_ref(home);
    r->via  = web_inbox_ref(via);
    r->f    = net_fetch_copy(&r->ar, f, &r->h);
    return r;
}

/**
 * Answer a service worker's request for a script with the one that was kept when it was new.
 * @param w (Web*)
 * @param r (Relay*)
 * @return (bool) true: it is new, and the network has to bring the script
 */
static bool fetch_script(Web* w, Relay* r) {
    Buf src     = {0};
    SwFound got = sw_scripts_get(w->worker->scripts, r->f.url, &src);
    if (got == SW_MAY_ADD) {
        r->keeps = true;
        if (w->worker->revalidate)
            r->f.cache = CACHE_NO_CACHE;
        return true;
    }
    if (got == SW_FOUND) {
        Piece* h       = piece(r, P_HEADERS);
        h->resp.status = h->resp.raw_status = 200;
        h->resp.status_text                 = dup(S("OK"));
        h->resp.protocol                    = "";
        headers_add(&h->resp.headers, S("Content-Type"), S("text/javascript"));
        copy_headers(&h->resp.raw_headers, &h->resp.headers);
        url_parse(r->f.url, NULL, &h->resp.url);
        url_parse(r->f.url, NULL, &h->resp.raw_url);
        send_piece(h);
        Piece* d = piece(r, P_DATA);
        d->b     = src;
        send_piece(d);
    }
    up_done(r, got == SW_FOUND ? NULL : "blocked: a service worker imports all when it is new");
    return false;
}

/**
 * Begin a request on the main thread whose answer a service worker takes over later.
 * @param th (WorkerThread*)
 * @param f (const NetFetch*)
 * @return (void*) for sw_relay_take or sw_relay_drop
 */
void* sw_relay_begin(WorkerThread* th, const NetFetch* f) {
    Relay* r   = relay_new(th->in, th->parent, f);
    r->service = th->service;
    relay_start(NULL, r);
    return r;
}

/**
 * Take over a request that the host began; what has come already is given at once.
 * @param w (Web*)
 * @param relay (void*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) for web_fetch_cancel; may be over
 */
NetRequest* sw_relay_take(Web* w, void* relay, const NetCallbacks* cb) {
    Relay* r   = relay_ref(relay);
    r->cb      = *cb;
    r->adopted = true;
    w->background++;
    for (size_t i = 0; i < r->early.n; i++)
        piece_run(w, r->early.p[i]);
    vec_free(&r->early);
    bool over = r->done;
    relay_unref(r);
    return over ? NULL : relay;
}

/**
 * Give up a request that the host began and nobody took over; any thread, NULL is allowed.
 * @param relay (void*)
 * @return (void)
 */
void sw_relay_drop(void* relay) {
    Relay* r = relay;
    if (!r)
        return;
    r->cancelled = true;
    for (size_t i = 0; i < r->early.n; i++)
        piece_free(r->early.p[i]);
    vec_free(&r->early);
    web_inbox_post(r->via, 0, relay_abort, relay_unref, r);
}

/**
 * Start a fetch, for a worker by way of its parent; NULL if there is no network.
 * @param w (Web*)
 * @param who (const CspWorker*) the worker that asks, w or one below it; NULL for a page
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
static NetRequest* start_fetch(Web* w, const CspWorker* who, const NetFetch* f,
                               const NetCallbacks* cb) {
    if (w->page) {
        if (str_ieq(str_sub(f->url, 0, 5), S("blob:")))
            web_blob_urls_init(w);
        return page_fetch_for(w->page, who, f, cb);
    }
    if (!w->worker || w->dead)
        return NULL;
    Relay* r    = relay_new(w->inbox, w->worker->parent, f);
    NetFetch* c = &r->f;
    r->cb       = *cb;
    r->adopted  = true;
    r->service  = w->worker->service;
    r->who      = *who;
    csp_ref(who->csp);
    if (!c->origin.n && c->mode != MODE_NAVIGATE)
        c->origin = arena_str(&r->ar, w->worker->origin);
    if (!c->referrer.p)
        c->referrer = arena_str(&r->ar, w->worker->url);
    if (!c->referrer_policy.n)
        c->referrer_policy = w->worker->policy;
    c->priority = -1;
    c->barred |= w->worker->shared;
    w->background++;
    if (r->service && str_eq(c->dest, S("script")) && !fetch_script(w, r))
        return (NetRequest*)r;
    web_inbox_post(r->via, 0, relay_start, relay_refuse, r);
    return (NetRequest*)r;
}

/**
 * Start a fetch from any realm; a worker's goes through its parent.
 * @param w (Web*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) NULL if there is no network
 */
NetRequest* web_fetch(Web* w, const NetFetch* f, const NetCallbacks* cb) {
    const CspWorker* who = w->worker ? &w->worker->csp : NULL;
    if (who)
        web_worker_breaches(w, f->dest, f->url);
    if ((!w->page && !w->worker) || web_blob_url_mine(w, f->url))
        return start_fetch(w, who, f, cb);
    NetFetch refused = *f;
    refused.url      = S("blob:revoked");
    return start_fetch(w, who, &refused, cb);
}

/**
 * Adjust the count of delivered bytes of a fetch that nobody has read; too many make it pause.
 * @param w (Web*)
 * @param q (NetRequest*)
 * @param n (ptrdiff_t)
 * @return (void)
 */
void web_fetch_unread(Web* w, NetRequest* q, ptrdiff_t n) {
    if (w->worker)
        relay_read((Relay*)q, -(i64)n);
    else if (w->page)
        page_fetch_unread(w->page, q, n);
}

/**
 * Let a fetch go on without its document (keepalive); a worker's is canceled.
 * @param w (Web*)
 * @param q (NetRequest*)
 * @return (void)
 */
void web_fetch_leave(Web* w, NetRequest* q) {
    if (q && !w->worker && w->page)
        page_fetch_leave(w->page, q);
    else
        web_fetch_cancel(w, q);
}

/**
 * Cancel a fetch, of which no callback runs any more; NULL is allowed.
 * @param w (Web*)
 * @param q (NetRequest*)
 * @return (void)
 */
void web_fetch_cancel(Web* w, NetRequest* q) {
    if (!q)
        return;
    if (!w->worker) {
        if (w->page)
            page_fetch_cancel(w->page, q);
        return;
    }
    Relay* r = (Relay*)q;
    if (r->cancelled)
        return;
    r->cancelled = true;
    w->background--;
    web_inbox_post(r->via, 0, relay_abort, relay_unref, r);
}

/**
 * Block until the fetch is over; false after timeout_ms (0: no limit) or if the worker stops.
 * @param w (Web*)
 * @param q (NetRequest*)
 * @param timeout_ms (f64)
 * @return (bool)
 */
bool web_fetch_wait(Web* w, NetRequest* q, f64 timeout_ms) {
    if (!w->worker)
        return w->page && page_fetch_wait(w->page, q, timeout_ms > 0 ? timeout_ms : INFINITY);
    Relay* r          = relay_ref((Relay*)q);
    f64 until         = timeout_ms > 0 && isfinite(timeout_ms) ? now_ms() + timeout_ms : INFINITY;
    atomic_bool* stop = &w->worker->stop;
    while (!r->done && !r->cancelled && !atomic_load(stop) && now_ms() < until) {
        Post p;
        if (inbox_take(r->home, r->tag, &p)) {
            p.run(w, p.data);
            continue;
        }
        pthread_mutex_lock(&r->home->mu);
        bool there = false;
        for (size_t i = 0; i < r->home->q.n; i++)
            there |= r->home->q.p[i].tag == r->tag;
        if (!there && !atomic_load(stop)) {
            f64 ms = MIN(until - now_ms(), 1000);
            if (ms > 0)
                os_cond_wait(&r->home->cond, &r->home->mu, ms);
        }
        pthread_mutex_unlock(&r->home->mu);
    }
    bool done = r->done;
    relay_unref(r);
    return done;
}

typedef struct Mail {
    WorkerThread* th;
    WebMsg* m;
    Str msg, file, text;
    int line, col, level;
} Mail;

/**
 * Create a message about a worker that holds a reference to it.
 * @param th (WorkerThread*)
 * @return (Mail*)
 */
static Mail* mail(WorkerThread* th) {
    Mail* l = xcalloc(1, sizeof *l);
    l->th   = th_ref(th);
    return l;
}

/**
 * Free a message with everything in it.
 * @param p (void*)
 * @return (void)
 */
static void mail_free(void* p) {
    Mail* l = p;
    web_msg_free(l->m);
    free((char*)l->msg.p);
    free((char*)l->file.p);
    free((char*)l->text.p);
    th_unref(l->th);
    free(l);
}

/**
 * Fire message, messageerror or, in a shared worker, connect at target; frees m.
 * @param w (Web*)
 * @param target (JSValue)
 * @param m (WebMsg*)
 * @return (void)
 */
static void deliver(Web* w, JSValue target, WebMsg* m) {
    JSValue ports = 0, v = web_msg_read(w, m, &ports);
    WebEvent* e;
    if (w->worker && w->worker->shared) {
        JSValue port = js_is_exception(v) ? (js_take_exception(w->cx), JS_UNDEFINED)
                                          : js_get_index(w->cx, ports, 0);
        if (js_is_object(port)) {
            e = web_event_new(w, WI_MessageEvent, S("connect"), (EventInit){0});
            web_event_set(e, "data", js_string(w->cx, S("")));
            web_event_set(e, "origin", js_string(w->cx, S("")));
            web_event_set(e, "lastEventId", js_string(w->cx, S("")));
            web_event_set(e, "ports", ports);
            web_event_set(e, "source", port);
            web_dispatch(w, target, e);
        }
        web_msg_free(m);
        return;
    }
    if (js_is_exception(v)) {
        js_take_exception(w->cx);
        e = web_event_new(w, WI_MessageEvent, S("messageerror"), (EventInit){0});
    } else
        e = web_message_event(w, v, S(""), ports, JS_NULL);
    web_dispatch(w, target, e);
    web_msg_free(m);
}

/**
 * Message to a worker: deliver a postMessage, or hold it until the script has run.
 * @param w (Web*)
 * @param p (void*)
 * @return (void)
 */
static void to_worker(Web* w, void* p) {
    Mail* l          = p;
    WorkerThread* th = w->worker;
    if (th->closing) {
    } else if (!th->ready) {
        vec_push(&th->held, l->m);
        l->m = NULL;
    } else {
        WebMsg* m = l->m;
        l->m      = NULL;
        deliver(w, web_window(w), m);
    }
    mail_free(l);
}

/**
 * Deliver the messages that came before the worker's script had run.
 * @param w (Web*)
 * @return (void)
 */
static void open_port(Web* w) {
    WorkerThread* th = w->worker;
    th->ready        = true;
    if (th->host)
        host_hooks.ran(th->host);
    for (size_t i = 0; i < th->held.n; i++)
        if (th->closing || w->dead)
            web_msg_free(th->held.p[i]);
        else {
            deliver(w, web_window(w), th->held.p[i]);
            web_microtasks(w);
        }
    vec_free(&th->held);
}

static void load_failed(Web* pw, void* p);

/**
 * The script of a service worker has run, or could not be: from here on it takes events.
 * @param w (Web*)
 * @param ok (bool)
 * @return (void)
 */
static void service_ran(Web* w, bool ok) {
    w->worker->ready = true;
    sw_ran(w, ok && !w->worker->failed);
}

/**
 * Completion of a module worker's script: report the failure or open the port.
 * @param w (Web*)
 * @param ok (bool)
 * @return (void)
 */
static void module_done(Web* w, bool ok) {
    if (w->worker->service)
        service_ran(w, ok);
    else if (!ok)
        web_inbox_post(w->worker->parent, 0, load_failed, mail_free, mail(w->worker));
    else
        open_port(w);
}

/**
 * First message of a worker: run its script.
 * @param w (Web*)
 * @param p (void*)
 * @return (void)
 */
static void run_main(Web* w, void* p) {
    WorkerThread* th = p;
    if (th->worklet) {
        th_unref(th);
        return;
    }
    if (host_hooks.begin && !th->shared && !th->service)
        th->host = host_hooks.begin(w, th->name, th->url);
    if (th->module)
        web_load_module(w, th->url, module_done);
    else {
        web_mute_errors(w, th->url, str_starts(th->url, S("file:")));
        web_run_script(w, buf_str(&th->src), th->url, 1, NULL);
        buf_free(&th->src);
        if (th->service)
            service_ran(w, true);
        else
            open_port(w);
    }
    th_unref(th);
}

/**
 * Thread of a worker: create the realm and run its event loop until it has to stop.
 * @param p (void*)
 * @return (void*)
 */
static void* worker_main(void* p) {
    WorkerThread* th = p;
    os_thread_name("web worker");
    JSRuntime* rt = js_runtime_new();
    js_set_memory_limit(rt, (size_t)2 << 30);
    js_set_interrupt(rt, interrupted, th);
    js_set_can_block(rt, true);
    js_set_wake(rt, woken, th->in);
    Web* w    = web_new_worker(rt, th);
    f64 frame = 0;
    while (!atomic_load(&th->stop) && !th->closing) {
        web_run_timers(w, now_ms());
        web_microtasks(w);
        if (w->nraf && now_ms() >= frame) {
            frame = now_ms() + 1000.0 / 60;
            web_run_animation_frames(w, now_ms());
            web_microtasks(w);
        }
        if (atomic_load(&th->stop) || th->closing)
            break;
        inbox_wait(th->in, w->nraf ? MIN(web_next_timer(w), frame) : web_next_timer(w), &th->stop,
                   !w->background);
    }
    if (!atomic_exchange(&th->stop, true))
        atomic_fetch_add(&ending, 1);
    if (th->host)
        host_hooks.end(th->host);
    web_free(w);
    js_set_wake(rt, NULL, NULL);
    js_runtime_free(rt);
    web_worker_over(th->key);
    for (size_t i = 0; i < th->held.n; i++)
        web_msg_free(th->held.p[i]);
    vec_free(&th->held);
    atomic_store(&th->over, true);
    atomic_fetch_sub(&ending, 1);
    th_unref(th);
    return NULL;
}

/**
 * Attach a new realm to its worker; must happen before any script runs.
 * @param w (Web*)
 * @param th (WorkerThread*)
 * @return (void)
 */
void web_worker_inbox(Web* w, WorkerThread* th) {
    w->worker   = th;
    w->inbox    = web_inbox_ref(th->in);
    w->secure   = th->secure;
    w->ua       = th->ua;
    w->gpc      = th->gpc;
    w->mask     = th->mask;
    w->isolated = th->isolated;
}

/**
 * Return the Worker object of a worker, NULL if it is gone, or found dead and only not swept yet.
 * @param pw (Web*)
 * @param th (const WorkerThread*)
 * @return (WorkerObj*)
 */
static WorkerObj* object_of(Web* pw, const WorkerThread* th) {
    return th->obj && js_is_live(pw->rt->rt, th->obj->t.o.self) ? th->obj : NULL;
}

/**
 * Return the Worker object of a message, NULL if it was terminated or its page is gone.
 * @param pw (Web*)
 * @param l (Mail*)
 * @return (WorkerObj*)
 */
static WorkerObj* live(Web* pw, Mail* l) {
    return !atomic_load(&l->th->stop) && !pw->dead ? object_of(pw, l->th) : NULL;
}

/**
 * Message to the parent: fire a message event at the Worker.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void from_worker(Web* pw, void* p) {
    Mail* l      = p;
    WorkerObj* o = object_of(pw, l->th);
    if (o && o->th) {
        WebMsg* m = l->m;
        l->m      = NULL;
        deliver(pw, o->t.o.self, m);
    }
    mail_free(l);
}

/**
 * Remove a worker from the list of pw and let its Worker object be collected.
 * @param pw (Web*)
 * @param th (WorkerThread*)
 * @return (void)
 */
static void let_go(Web* pw, WorkerThread* th) {
    for (size_t i = 0; i < pw->workers.n; i++)
        if (pw->workers.p[i] == th) {
            vec_remove(&pw->workers, i);
            break;
        }
    if (th->obj)
        web_unkeep(pw, th->obj);
}

static void shared_over(WorkerThread* th, bool failed);

/**
 * Message to the parent: the script could not be loaded; fire error.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void load_failed(Web* pw, void* p) {
    Mail* l = p;
    if (l->th->shared) {
        shared_over(l->th, true);
        mail_free(l);
        return;
    }
    WorkerObj* o = live(pw, l);
    if (o) {
        JSValue hold = o->t.o.self;
        th_stop(l->th);
        let_go(pw, l->th);
        web_fire(pw, hold, S("error"), (EventInit){0, 1, 0});
        HOLD(hold);
    }
    mail_free(l);
}

/**
 * Message to the parent: fire error at the Worker; unhandled, it goes on to the parent.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void error_up(Web* pw, void* p) {
    Mail* l = p;
    if ((l->th->shared || l->th->worklet) && !pw->dead)
        web_console_error(pw, l->msg, l->file, l->line);
    WorkerObj* o = object_of(pw, l->th);
    if (o && o->th) {
        JSValue hold = o->t.o.self;
        WebEvent* e  = web_event_new(pw, WI_ErrorEvent, S("error"), (EventInit){0, 1, 0});
        web_event_set(e, "message", web_str(pw, l->msg));
        web_event_set(e, "filename", web_str(pw, l->file));
        web_event_set(e, "lineno", js_int(l->line));
        web_event_set(e, "colno", js_int(l->col));
        web_event_set(e, "error", JS_NULL);
        if (web_dispatch(pw, hold, e) && !pw->dead) {
            if (pw->worker)
                web_worker_error(pw, l->msg, l->file, l->line, l->col);
            else {
                e = web_event_new(pw, WI_ErrorEvent, S("error"), (EventInit){0, 1, 0});
                web_event_set(e, "message", web_str(pw, l->msg));
                web_event_set(e, "filename", web_str(pw, l->file));
                web_event_set(e, "lineno", js_int(l->line));
                web_event_set(e, "colno", js_int(l->col));
                web_event_set(e, "error", JS_NULL);
                if ((!web_has_listener(pw, S("error")) || web_dispatch(pw, web_window(pw), e)) &&
                    !pw->dead)
                    web_console_error(pw, l->msg, l->file, l->line);
            }
        }
        HOLD(hold);
    }
    mail_free(l);
}

/**
 * Report an uncaught exception of a worker to its parent.
 * @param w (Web*)
 * @param msg (Str)
 * @param file (Str)
 * @param line (int)
 * @param col (int)
 * @return (void)
 */
void web_worker_error(Web* w, Str msg, Str file, int line, int col) {
    if (w->worker->service) {
        w->worker->failed |= !w->worker->ready;
        sw_log(w, -1, msg, file, line);
        return;
    }
    Mail* l = mail(w->worker);
    l->msg  = dup(msg);
    l->file = dup(file);
    l->line = line;
    l->col  = col;
    web_inbox_post(w->worker->parent, 0, error_up, mail_free, l);
}

/**
 * Message to the parent: log a console message of a worker.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void console_up(Web* pw, void* p) {
    Mail* l = p;
    web_console_out(pw, l->level, l->text, l->file, l->line);
    mail_free(l);
}

/**
 * Pass a console message of a worker on to its parent.
 * @param w (Web*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
void web_worker_console(Web* w, int level, Str text, Str file, int line) {
    if (w->worker->service) {
        sw_log(w, level, text, file, line);
        return;
    }
    Mail* l  = mail(w->worker);
    l->text  = dup(text);
    l->file  = dup(file);
    l->line  = line;
    l->level = level;
    web_inbox_post(w->worker->parent, 0, console_up, mail_free, l);
}

/**
 * Message to the parent: the worker closed itself.
 * @param pw (Web*)
 * @param p (void*)
 * @return (void)
 */
static void closed_up(Web* pw, void* p) {
    Mail* l = p;
    if (l->th->shared)
        shared_over(l->th, false);
    else
        let_go(pw, l->th);
    mail_free(l);
}

/**
 * Return true if a worker of w is running, or any worker is just ending.
 * @param w (Web*)
 * @return (bool)
 */
bool web_workers_busy(Web* w) {
    if (atomic_load(&ending) > 0)
        return true;
    for (size_t i = 0; i < w->workers.n; i++) {
        WorkerThread* th = w->workers.p[i];
        if (atomic_load(&th->stop) || th->worklet)
            continue;
        pthread_mutex_lock(&th->in->mu);
        bool idle = th->in->idle;
        pthread_mutex_unlock(&th->in->mu);
        if (!idle)
            return true;
    }
    return false;
}

static void shared_leave(Web* w, WorkerThread* th);

/**
 * Stop the workers of w and leave its shared ones.
 * @param w (Web*)
 * @return (void)
 */
void web_workers_stop(Web* w) {
    for (size_t i = 0; i < w->workers.n; i++)
        if (w->workers.p[i]->shared)
            shared_leave(w, w->workers.p[i]);
        else
            th_stop(w->workers.p[i]);
    vec_free(&w->workers);
}

/**
 * the main script, fetched here so that a blob: URL may be revoked right after `new Worker`
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void main_headers(void* ud, const NetResponse* r) {
    WorkerThread* th = ud;
    if (r->url.href.n) {
        free((char*)th->url.p);
        th->url = dup(r->url.href);
    }
    MimeType m;
    bool http  = str_eq(r->url.scheme, S("http")) || str_eq(r->url.scheme, S("https"));
    th->failed = r->status && (r->status < 200 || r->status > 299);
    if (http && headers_extract_mime(&r->headers, &m)) {
        th->failed |= !mime_is_javascript(m.essence);
        mime_free(&m);
    } else
        th->failed |= http;
    if (http)
        th->failed |= !hold_to(th, r);
}

/**
 * Collect the source of the worker's script.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void main_data(void* ud, Str s) { buf_puts(&((WorkerThread*)ud)->src, s); }

/**
 * Start the thread of a worker.
 * @param th (WorkerThread*)
 * @return (bool)
 */
static bool launch(WorkerThread* th) {
    th->running = true;
    web_inbox_post(th->in, 0, run_main, th_unref, th_ref(th));
    th_ref(th);
    bool ok = os_thread(worker_main, th, (size_t)16 << 20);
    if (!ok) {
        atomic_store(&th->stop, true);
        th_unref(th);
    }
    return ok;
}

/**
 * Start the thread of a worker; a failure is reported as a failed load.
 * @param pw (Web*)
 * @param th (WorkerThread*)
 * @return (void)
 */
static void spawn(Web* pw, WorkerThread* th) {
    if (!launch(th))
        web_inbox_post(web_inbox(pw), 0, load_failed, mail_free, mail(th));
}

/**
 * Start a service worker.
 * @param s (const SwStart*) copied
 * @return (WorkerThread*) for sw_thread_stop, or NULL
 */
WorkerThread* sw_thread_start(const SwStart* s) {
    WorkerThread* th = xcalloc(1, sizeof *th);
    th->refs         = 1;
    th->in           = web_inbox_new(NULL);
    th->parent       = web_inbox_ref(s->host);
    th->url          = dup(s->url);
    th->origin       = dup(s->origin);
    th->owner = th->cluster = atomic_fetch_add(&data_owners, 1);
    th->key                 = dup(s->key);
    th->ua                  = dup(s->ua);
    th->dir                 = dup(s->dir);
    th->name                = dup(S(""));
    th->gpc                 = s->gpc;
    th->mask                = s->mask;
    th->secure              = true;
    th->module              = s->module;
    th->service             = s->version;
    th->revalidate          = s->revalidate;
    th->csp                 = s->csp;
    th->scripts             = sw_scripts_ref(s->scripts);
    th->self                = s->self;
    if (!th->module)
        sw_scripts_get(th->scripts, th->url, &th->src);
    if (launch(th))
        return th;
    th_unref(th);
    return NULL;
}

/**
 * Tell a service worker to end; it is not used any more.
 * @param th (WorkerThread*)
 * @return (void)
 */
void sw_thread_stop(WorkerThread* th) {
    if (!th)
        return;
    th_stop(th);
    th_unref(th);
}

/**
 * Return the registration of a service worker as it was when the thread started, borrowed.
 * @param w (const Web*)
 * @return (const SwNews*)
 */
const SwNews* sw_thread_self(const Web* w) { return &w->worker->self; }

/**
 * Return the inbox of the host of a service worker, borrowed.
 * @param w (const Web*)
 * @return (WebInbox*)
 */
WebInbox* sw_thread_host(const Web* w) { return w->worker->parent; }

/**
 * Return the inbox of a service worker, borrowed.
 * @param th (WorkerThread*)
 * @return (WebInbox*)
 */
WebInbox* sw_thread_inbox(WorkerThread* th) { return th->in; }

typedef struct MainLoad {
    WorkerThread* th;
    Web* w;
} MainLoad;

/**
 * Fetch callback: check the response of the worker's script.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void ml_headers(void* ud, const NetResponse* r) { main_headers(((MainLoad*)ud)->th, r); }

/**
 * Fetch callback: collect the worker's script.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void ml_data(void* ud, Str s) { main_data(((MainLoad*)ud)->th, s); }

/**
 * Fetch callback: start the worker or report the failure.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void ml_done(void* ud, const char* error) {
    MainLoad* l      = ud;
    WorkerThread* th = l->th;
    if (th->stop) {
    } else if (error || th->failed) {
        web_inbox_post(web_inbox(l->w), 0, load_failed, mail_free, mail(th));
        Buf b = {0};
        buf_printf(&b, "Failed to load the worker script " STR_FMT "%s%s", STR_ARG(th->url),
                   error ? ": " : "", error ? error : "");
        web_console_error(l->w, buf_str(&b), web_url(l->w), 0);
        buf_free(&b);
    } else
        spawn(l->w, th);
    th_unref(th);
    free(l);
}

/**
 * Stop the thread of a dead Worker object.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void worker_finalize(JSRuntime* rt, void* p) {
    WorkerObj* o = p;
    UNUSED(rt);
    if (!o->th)
        return;
    o->th->obj = NULL;
    th_stop(o->th);
    th_unref(o->th);
}

WEB_CLASS(Worker, .finalize = worker_finalize);

/**
 * The address, resolved and allowed; false = threw.
 * @param w (WCall*)
 * @param what (const char*)
 * @param src (Str)
 * @param u (Buf*)
 * @param o (Buf*)
 * @param data (bool*)
 * @return (bool)
 */
static bool worker_url(WCall* w, const char* what, Str src, Buf* u, Buf* o, bool* data) {
    Web* me = w->w;
    if (!(me->doc ? web_resolve_url(me->doc, src, u) : web_resolve(me, src, u))) {
        web_fail(w, "SyntaxError",
                 "Failed to construct '%s': Script at '" STR_FMT
                 "' cannot be accessed: the URL is not valid.",
                 what, STR_ARG(src));
        return false;
    }
    web_origin(me, o);
    Url x;
    bool same = false;
    *data     = str_starts(buf_str(u), S("data:"));
    if (url_parse(buf_str(u), NULL, &x)) {
        Buf q = {0};
        url_origin(&x, &q);
        same = str_eq(buf_str(&q), buf_str(o)) && !str_eq(buf_str(&q), S("null"));
        buf_free(&q);
        same |= str_starts(x.href, S("blob:")) ||
                (str_eq(x.scheme, S("file")) && str_starts(web_url(me), S("file:")));
        url_free(&x);
    }
    if (same || *data)
        return true;
    web_fail(w, "SecurityError",
             "Failed to construct '%s': Script at '" STR_FMT
             "' cannot be accessed from origin '" STR_FMT "'.",
             what, STR_ARG(buf_str(u)), STR_ARG(buf_str(o)));
    return false;
}

/**
 * u: taken over. The thread starts when the main script is there.
 * @param me (Web*)
 * @param u (Buf*)
 * @param origin (Str)
 * @param data (bool)
 * @param name (Str)
 * @param module (bool)
 * @param shared (bool)
 * @param obj (struct WorkerObj*)
 * @return (WorkerThread*)
 */
static WorkerThread* worker_new(Web* me, Buf* u, Str origin, bool data, Str name, bool module,
                                bool shared, struct WorkerObj* obj) {
    WorkerThread* th = xcalloc(1, sizeof *th);
    th->refs         = 1;
    th->in           = web_inbox_new(NULL);
    th->parent       = web_inbox_ref(web_inbox(me));
    th->url          = buf_str(u);
    th->origin       = data ? dup(S("null")) : dup(origin);
    th->owner        = data ? atomic_fetch_add(&data_owners, 1) : web_blob_owner(me);
    Buf key          = {0};
    if (data)
        buf_puts(&key, S("null"));
    else
        web_storage_key(me, &key);
    th->key = buf_str(&key);
    web_idb_before_thread(th->key);
    th->ua       = dup(web_user_agent(me));
    th->dir      = dup(web_profile_dir(me));
    th->gpc      = web_gpc(me);
    th->mask     = me->mask;
    th->isolated = me->isolated && !shared;
    th->cluster  = shared ? atomic_fetch_add(&data_owners, 1) : web_cluster(me);
    th->secure   = me->secure;
    th->name     = dup(name);
    th->csp      = me->worker ? me->worker->csp : page_csp_worker(me->page);
    csp_ref(th->csp.csp);
    th->module = module;
    th->shared = shared;
    th->obj    = obj;
    vec_push(&me->workers, th);
    return th;
}

/**
 * Start the thread of a worklet.
 * @param me (Web*)
 * @return (WorkerThread*) web_worklet_stop gives it back
 */
WorkerThread* web_worklet_new(Web* me) {
    Buf u = {0}, o = {0};
    buf_puts(&u, web_base_url(me));
    web_origin(me, &o);
    WorkerThread* th = worker_new(me, &u, buf_str(&o), false, S(""), true, false, NULL);
    th->worklet      = true;
    buf_free(&o);
    spawn(me, th);
    return th;
}

/**
 * End a worklet.
 * @param me (Web*) who made it
 * @param th (WorkerThread*)
 * @return (void)
 */
void web_worklet_stop(Web* me, WorkerThread* th) {
    th_stop(th);
    let_go(me, th);
    th_unref(th);
}

/**
 * Fetch the script of a worker and start it; a module worker starts at once.
 * @param me (Web*)
 * @param th (WorkerThread*)
 * @param origin (Str)
 * @param data (bool)
 * @return (void)
 */
static void worker_load(Web* me, WorkerThread* th, Str origin, bool data) {
    Buf blob = {0}, type = {0};
    if (th->module && !str_starts(th->url, S("blob:")))
        spawn(me, th);
    else if (th->module && web_blob_url_mine(me, th->url) &&
             web_blob_url_get(th->url, &blob, &type))
        spawn(me, th);
    else {
        MainLoad* l = xcalloc(1, sizeof *l);
        *l          = (MainLoad){th_ref(th), me};
        NetFetch f  = {.method   = S("GET"),
                       .url      = th->url,
                       .origin   = origin,
                       .referrer = web_url(me),
                       .mode     = MODE_SAME_ORIGIN,
                       .cred     = CRED_SAME_ORIGIN,
                       .dest     = th->shared ? S("sharedworker") : S("worker"),
                       .priority = -1};
        if (data || str_starts(th->url, S("blob:")) || str_starts(th->url, S("file:")))
            f.mode = MODE_NO_CORS;
        NetCallbacks cb = {l, ml_headers, ml_data, ml_done, NULL};
        Str keep        = dup(th->url);
        f.url           = keep;
        if (!web_fetch(me, &f, &cb))
            web_inbox_post(web_inbox(me), 0, load_failed, mail_free, mail(th));
        free((char*)keep.p);
    }
    buf_free(&blob);
    buf_free(&type);
}

WEB_CTOR(Worker) {
    Web* me = w->w;
    Buf u = {0}, o = {0};
    bool data;
    const WVal* opt = w->a[1].dict;
    WorkerObj* k =
        worker_url(w, "Worker", w->a[0].s, &u, &o, &data) ? web_obj_new_ctor(w, sizeof *k) : NULL;
    if (!k) {
        buf_free(&u);
        buf_free(&o);
        return JS_EXCEPTION;
    }
    k->th = worker_new(me, &u, buf_str(&o), data, opt[WD_WorkerOptions_name].s,
                       opt[WD_WorkerOptions_type].e == WE_WorkerType_module, false, k);
    web_keep(me, k);
    worker_load(me, k->th, buf_str(&o), data);
    buf_free(&o);
    return k->t.o.self;
}

#define WORKER ((WorkerObj*)w->self)

WEB_OP(Worker, terminate) {
    th_stop(WORKER->th);
    let_go(WORKER->t.o.w, WORKER->th);
    WORKER->th->obj = NULL;
    return JS_UNDEFINED;
}

/**
 * Implement postMessage() of both sides: send argument 0 to the inbox in, to be run there.
 * @param w (WCall*)
 * @param th (WorkerThread*)
 * @param in (WebInbox*)
 * @param run (void (*)(Web*, void*))
 * @return (JSValue)
 */
static JSValue post(WCall* w, WorkerThread* th, WebInbox* in, void (*run)(Web*, void*)) {
    const WSeq* move =
        w->overload == 0 ? &w->a[1].seq : &w->a[1].dict[WD_StructuredSerializeOptions_transfer].seq;
    WebMsg* m = web_msg_write(w, w->a[0].v, move);
    if (!m)
        return JS_EXCEPTION;
    Mail* l = mail(th);
    l->m    = m;
    web_inbox_post(in, 0, run, mail_free, l);
    return JS_UNDEFINED;
}

WEB_OP(Worker, postMessage) { return post(w, WORKER->th, WORKER->th->in, to_worker); }

typedef struct SharedObj {
    WebTarget t;
    WorkerThread* th;
    JSValue port;
} SharedObj;

typedef struct Shared {
    WorkerThread* th;
    Str key;
    VEC(Web*) pages;
    VEC(SharedObj*) objs;
} Shared;

static VEC(Shared*) shared;

/**
 * Return the entry of a shared worker and its index in *at (may be NULL), or NULL.
 * @param th (const WorkerThread*)
 * @param at (size_t*)
 * @return (Shared*)
 */
static Shared* shared_of(const WorkerThread* th, size_t* at) {
    for (size_t i = 0; i < shared.n; i++)
        if (shared.p[i]->th == th) {
            if (at)
                *at = i;
            return shared.p[i];
        }
    return NULL;
}

/**
 * Stop a shared worker and remove its entry.
 * @param at (size_t)
 * @return (void)
 */
static void shared_free(size_t at) {
    Shared* s = shared.p[at];
    vec_remove(&shared, at);
    th_stop(s->th);
    th_unref(s->th);
    free((char*)s->key.p);
    vec_free(&s->pages);
    vec_free(&s->objs);
    free(s);
}

/**
 * Task: fire error at a SharedWorker.
 * @param w (Web*)
 * @param obj (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void refused(Web* w, JSValue obj, void* ud) {
    web_fire(w, obj, S("error"), (EventInit){0, 1, 0});
}

/**
 * End a shared worker that closed itself or, with failed, could not be loaded.
 * @param th (WorkerThread*)
 * @param failed (bool)
 * @return (void)
 */
static void shared_over(WorkerThread* th, bool failed) {
    size_t at;
    Shared* s = shared_of(th, &at);
    if (!s)
        return;
    for (size_t i = 0; failed && i < s->objs.n; i++) {
        const WebObj* o = &s->objs.p[i]->t.o;
        if (js_is_live(o->w->rt->rt, o->self))
            web_post_task(o->w, refused, o->self, NULL, 0);
    }
    for (size_t i = 0; i < s->pages.n; i++)
        let_go(s->pages.p[i], th);
    shared_free(at);
}

/**
 * Detach a page from a shared worker; the last one ends it. The caller clears w->workers.
 * @param w (Web*)
 * @param th (WorkerThread*)
 * @return (void)
 */
static void shared_leave(Web* w, WorkerThread* th) {
    size_t at;
    Shared* s = shared_of(th, &at);
    if (!s)
        return;
    for (size_t i = s->pages.n; i-- > 0;)
        if (s->pages.p[i] == w)
            vec_remove(&s->pages, i);
    for (size_t i = s->objs.n; i-- > 0;)
        if (s->objs.p[i]->t.o.w == w)
            vec_remove(&s->objs, i);
    if (!s->pages.n) {
        shared_free(at);
        return;
    }
    if (!th->running) {
        shared_over(th, true);
        return;
    }
    if (atomic_load(&th->parent) != w->inbox)
        return;
    vec_push(&th->past, atomic_load(&th->parent));
    atomic_store(&th->parent, web_inbox_ref(web_inbox(s->pages.p[0])));
}

/**
 * Mark the port of a SharedWorker.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void shared_trace(JSTracer* t, void* p) { js_trace(t, ((SharedObj*)p)->port); }

/**
 * Remove a dead SharedWorker object from the entry it belongs to.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void shared_finalize(JSRuntime* rt, void* p) {
    SharedObj* o = p;
    for (size_t i = 0; i < shared.n; i++)
        for (size_t k = shared.p[i]->objs.n; k-- > 0;)
            if (shared.p[i]->objs.p[k] == o)
                vec_remove(&shared.p[i]->objs, k);
}

WEB_CLASS(SharedWorker, .trace = shared_trace, .finalize = shared_finalize);

WEB_GET(SharedWorker, port) { return ((SharedObj*)w->self)->port; }

WEB_CTOR(SharedWorker) {
    Web* me = w->w;
    Buf u = {0}, o = {0}, key = {0};
    bool data;
    const WVal *a = &w->a[1], *opt = a->kind == WT_DICT ? a->dict : NULL;
    Str name     = opt ? opt[WD_WorkerOptions_name].s : a->has ? a->s : S("");
    bool module  = opt && opt[WD_WorkerOptions_type].e == WE_WorkerType_module;
    SharedObj* k = worker_url(w, "SharedWorker", w->a[0].s, &u, &o, &data)
                       ? web_obj_new_ctor(w, sizeof *k)
                       : NULL;
    if (!k) {
        buf_free(&u);
        buf_free(&o);
        return JS_EXCEPTION;
    }
    JSValue pair[2];
    web_port_pair(me, pair);
    k->port     = pair[0];
    WVal inside = {.v = pair[1], .has = true};
    WebMsg* m   = web_msg_write(w, JS_NULL, &(WSeq){&inside, 1});
    if (!m) {
        buf_free(&u);
        buf_free(&o);
        return JS_EXCEPTION;
    }
    Buf sk = {0};
    web_storage_key(me, &sk);
    buf_printf(&key, STR_FMT "\n" STR_FMT "\n" STR_FMT, STR_ARG(buf_str(&sk)), STR_ARG(buf_str(&u)),
               STR_ARG(name));
    buf_free(&sk);
    Shared* s = NULL;
    for (size_t i = 0; i < shared.n && !s; i++)
        if (str_eq(shared.p[i]->key, buf_str(&key)) && !atomic_load(&shared.p[i]->th->stop))
            s = shared.p[i];
    bool fresh = !s;
    if (s && s->th->module != module) {
        web_msg_free(m);
        web_post_task(me, refused, k->t.o.self, NULL, 0);
        buf_free(&u);
        buf_free(&o);
        buf_free(&key);
        return k->t.o.self;
    }
    if (fresh) {
        s      = xcalloc(1, sizeof *s);
        s->th  = worker_new(me, &u, buf_str(&o), data, name, module, true, NULL);
        s->key = dup(buf_str(&key));
        vec_push(&shared, s);
    } else
        buf_free(&u);
    k->th = s->th;
    vec_push(&s->objs, k);
    bool known = false;
    for (size_t i = 0; i < s->pages.n; i++)
        known |= s->pages.p[i] == me;
    if (!known) {
        vec_push(&s->pages, me);
        if (!fresh)
            vec_push(&me->workers, s->th);
    }
    Mail* l = mail(s->th);
    l->m    = m;
    web_inbox_post(s->th->in, 0, to_worker, mail_free, l);
    if (fresh)
        worker_load(me, s->th, buf_str(&o), data);
    buf_free(&o);
    buf_free(&key);
    return k->t.o.self;
}

/**
 * Implement close(): the running script goes on to its end, nothing starts after it.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue close_worker(Web* w) {
    WorkerThread* th = w->worker;
    if (th->closing)
        return JS_UNDEFINED;
    th->closing = true;
    web_inbox_post(th->parent, 0, closed_up, mail_free, mail(th));
    return JS_UNDEFINED;
}

WEB_CLASS(SharedWorkerGlobalScope, .trace = NULL);

WEB_OP(SharedWorkerGlobalScope, close) { return close_worker(w->w); }

WEB_GET(SharedWorkerGlobalScope, name) { return web_str(w->w, w->w->worker->name); }

WEB_OP(DedicatedWorkerGlobalScope, postMessage) {
    return post(w, w->w->worker, w->w->worker->parent, from_worker);
}

WEB_OP(DedicatedWorkerGlobalScope, close) { return close_worker(w->w); }

WEB_GET(DedicatedWorkerGlobalScope, name) { return web_str(w->w, w->w->worker->name); }

WEB_GET(WorkerGlobalScope, self) { return web_window(w->w); }

WEB_CLASS(WorkerLocation, .trace = NULL);

WEB_GET(WorkerGlobalScope, location) {
    static const char k;
    Web* me   = w->w;
    JSValue v = *web_same(me, me, WI_WorkerGlobalScope, &k);
    if (!v) {
        WebObj* l                                   = web_obj_new(me, WI_WorkerLocation, sizeof *l);
        v                                           = l->self;
        *web_same(me, me, WI_WorkerGlobalScope, &k) = v;
    }
    return v;
}

/**
 * Return a part of the worker's URL as the WorkerLocation getters define it.
 * @param w (WCall*)
 * @param what (int)
 * @return (JSValue)
 */
static JSValue part(WCall* w, int what) {
    Url u;
    Buf b = {0};
    if (!url_parse(w->w->worker->url, NULL, &u))
        return web_str(w->w, S(""));
    url_part_text(&u, what, &b);
    JSValue v = web_str(w->w, buf_str(&b));
    url_free(&u);
    buf_free(&b);
    return v;
}

#define WL(n, p)                                                                                   \
    WEB_GET(WorkerLocation, n) { return part(w, p); }
WL(href, URL_HREF)
WL(origin, -1)
WL(protocol, URL_PROTOCOL)
WL(host, URL_HOST)
WL(hostname, URL_HOSTNAME)
WL(port, URL_PORT)
WL(pathname, URL_PATHNAME)
WL(search, URL_SEARCH)
WL(hash, URL_HASH)

typedef struct Import {
    Buf src;
    Str url;
    bool ok, over;
    bool foreign;
} Import;

/**
 * Fetch callback of importScripts(): check status and MIME type, keep the final URL.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void im_headers(void* ud, const NetResponse* r) {
    Import* m = ud;
    MimeType t;
    const Url* u     = r->raw_url.href.n ? &r->raw_url : &r->url;
    const Headers* h = r->raw_status ? &r->raw_headers : &r->headers;
    int status       = r->raw_status ? r->raw_status : r->status;
    bool http        = str_eq(u->scheme, S("http")) || str_eq(u->scheme, S("https"));
    m->ok            = !status || (status >= 200 && status < 300);
    m->foreign       = r->type == RESP_OPAQUE;
    if (http) {
        bool js = headers_extract_mime(h, &t);
        if (js) {
            js = mime_is_javascript(t.essence);
            mime_free(&t);
        }
        m->ok &= js;
    }
    if (u->href.n && !m->foreign) {
        free((char*)m->url.p);
        m->url = dup(u->href);
    }
}

/**
 * Fetch callback of importScripts(): collect the source.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void im_data(void* ud, Str s) { buf_puts(&((Import*)ud)->src, s); }

/**
 * Fetch callback of importScripts(): the fetch is over.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void im_done(void* ud, const char* error) {
    Import* m = ud;
    m->over   = true;
    if (error)
        m->ok = false;
}

WEB_OP(WorkerGlobalScope, importScripts) {
    Web* me = w->w;
    if (me->worker->module)
        return web_type_error(w, "Module scripts don't support importScripts().");
    int n     = w->argc;
    Str* urls = arena_array(&w->ar, Str, n + 1);
    for (int i = 0; i < n; i++) {
        Buf u   = {0};
        bool ok = web_resolve(me, w->a[i].s, &u);
        urls[i] = arena_str(&w->ar, buf_str(&u));
        buf_free(&u);
        if (!ok)
            return web_fail(w, "SyntaxError", "The URL '" STR_FMT "' is invalid.",
                            STR_ARG(w->a[i].s));
    }
    for (int i = 0; i < n; i++) {
        Import m        = {.url = dup(urls[i])};
        NetCallbacks cb = {&m, im_headers, im_data, im_done, NULL};
        NetFetch f      = {.method   = S("GET"),
                           .url      = urls[i],
                           .referrer = web_url(me),
                           .mode     = MODE_NO_CORS,
                           .cred     = CRED_INCLUDE,
                           .dest     = S("script")};
        NetRequest* q   = web_fetch(me, &f, &cb);
        if (q && !web_fetch_wait(me, q, 0)) {
            if (!m.over)
                web_fetch_cancel(me, q);
            m.ok = false;
        }
        web_mute_errors(me, m.url, m.foreign);
        JSValue r = q && m.ok
                        ? js_eval(me->cx, buf_str(&m.src), m.url, 1, JS_EVAL_SCRIPT)
                        : web_fail(w, "NetworkError", "The script at '" STR_FMT "' failed to load.",
                                   STR_ARG(urls[i]));
        buf_free(&m.src);
        free((char*)m.url.p);
        if (js_is_exception(r) && m.ok && m.foreign && js_has_exception(me->cx)) {
            js_take_exception(me->cx);
            return web_fail(w, "NetworkError", "The script at '" STR_FMT "' threw an error.",
                            STR_ARG(urls[i]));
        }
        if (js_is_exception(r))
            return r;
    }
    return JS_UNDEFINED;
}
