#ifndef WEB_INTERNAL_H
#define WEB_INTERNAL_H
#include "engine.h"
#include "idl_gen.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>

typedef u16 WebIfaceId;
typedef struct WebIface WebIface;
typedef struct WorkerThread WorkerThread;
typedef struct WebMember WebMember;
typedef struct WebType WebType;
typedef struct WebEvent WebEvent;

typedef enum {
    WT_UNDEF,
    WT_ANY,
    WT_OBJECT,
    WT_SYMBOL,
    WT_BOOL,
    WT_BYTE,
    WT_OCTET,
    WT_SHORT,
    WT_USHORT,
    WT_LONG,
    WT_ULONG,
    WT_LLONG,
    WT_ULLONG,
    WT_FLOAT,
    WT_UFLOAT,
    WT_DOUBLE,
    WT_UDOUBLE,
    WT_BIGINT,
    WT_STR,
    WT_BYTESTR,
    WT_USV,
    WT_ENUM,
    WT_IFACE,
    WT_WINDOWPROXY,
    WT_CALLBACK,
    WT_CBIFACE,
    WT_DICT,
    WT_SEQ,
    WT_ASYNCSEQ,
    WT_RECORD,
    WT_UNION,
    WT_PROMISE,
    WT_BUFFER,
    WT_VIEW,
    WT_TYPED,
    WT_ABSENT
} WebTypeKind;

enum {
    WTF_NULL        = 1,
    WTF_CLAMP       = 2,
    WTF_ENFORCE     = 4,
    WTF_NULL_EMPTY  = 8,
    WTF_SHARED      = 16,
    WTF_RESIZABLE   = 32,
    WTF_NONOBJ_NULL = 64,
    WTF_TRUSTED     = 128
};
typedef struct WVal WVal;

typedef struct WSeq {
    WVal* v;
    u32 n;
} WSeq;

struct WVal {
    JSValue v;

    union {
        bool b;
        i32 i;
        u32 u;
        i64 l;
        u64 ul;
        f64 d;
        Str s;
        i32 e;
        void* p;
        const WVal* dict;
        WSeq seq;
    };

    u8 kind;
    bool has;
    u8 trusted;
};

struct WebType {
    u8 kind, flags;
    u16 ref;
    const WebType* sub;
    u16 nsub;
    const char* name;
};

typedef enum { TRUST_NONE, TRUST_HTML, TRUST_SCRIPT, TRUST_URL } WebTrust;

typedef struct WCall {
    JSContext* cx;
    Web* w;
    void* self;
    JSValue this_val, new_target;
    const WVal* a;
    int argc, overload;
    const WebMember* m;
    const WebIface* iface;
    Arena ar;
    JSValue keep;
    JSValue iter_of, iter_m;
    Web* was;
    char small[192];
    u32 nsmall;

    const struct WebInMember {
        const char *member, *dict;
        const struct WebInMember* out;
    }* in;
} WCall;

typedef JSValue (*WebFn)(WCall* w);
#define WEB_OP(I, m) JSValue wi_##I##_##m(WCall* w)
#define WEB_GET(I, m) JSValue wi_##I##_##m##_get(WCall* w)
#define WEB_SET(I, m) JSValue wi_##I##_##m##_set(WCall* w)
#define WEB_CTOR(I) JSValue wi_##I##_ctor(WCall* w)
#define WEB_FACTORY(I) JSValue wi_##I##_factory(WCall* w)
#define WEB_CLASS(I, ...) const WebClassOps wc_##I = {__VA_ARGS__}
#define WEB_EXPOSE(...) _Static_assert(1, "");
#define NODE ((Node*)w->self)
#define ELEM ((Element*)w->self)
#define DOC ((Document*)w->self)
#define VEC_UNLINK(v, x)                                                                           \
    do {                                                                                           \
        for (size_t i_ = (v)->n; i_-- > 0;)                                                        \
            if ((v)->p[i_] == (x)) {                                                               \
                (v)->p[i_] = vec_last(v);                                                          \
                (v)->n--;                                                                          \
                break;                                                                             \
            }                                                                                      \
    } while (0)

typedef void (*WebNameSink)(void* ud, Str name);

typedef struct WebLegacy {
    u32 (*length)(Web* w, void* self);
    JSValue (*item)(Web* w, void* self, u32 i);
    int (*set_item)(Web* w, void* self, u32 i, JSValue v);
    JSValue (*named)(Web* w, void* self, Str name);
    int (*set_named)(Web* w, void* self, Str name, JSValue v);
    int (*del_named)(Web* w, void* self, Str name);
    void (*names)(Web* w, void* self, WebNameSink add, void* ud);
} WebLegacy;

typedef struct WebClassOps {
    void (*trace)(JSTracer* t, void* self);
    void (*finalize)(JSRuntime* rt, void* self);
    const WebLegacy* legacy;
    bool (*pair)(Web* w, void* self, u32 i, JSValue* k, JSValue* v);
    JSValue* (*backing)(void* self);
    void (*backing_changed)(Web* w, void* self);
    JSNative call;
    bool undetectable;
    JSValue (*clone)(Web* to, void* self);
    JSValue (*transfer)(Web* to, void* self, bool check);
    bool (*save)(Web* w, void* self, Buf* out);
    JSValue (*load)(Web* to, WebIfaceId id, Str bytes);
} WebClassOps;

enum { WD_NONE, WD_NULL, WD_TRUE, WD_FALSE, WD_EMPTY, WD_UNDEF, WD_STR, WD_NUM };

typedef struct WebArg {
    const char* name;
    const WebType* t;
    bool optional, variadic;
    u8 dk;
    f64 num;
    const char* str;
} WebArg;

typedef struct WebSig {
    const WebArg* args;
    u8 nargs, nreq;
    bool variadic;
    const WebType* ret;
} WebSig;

typedef enum {
    WM_OP,
    WM_ATTR,
    WM_CONST,
    WM_HANDLER,
    WM_EVSLOT,
    WM_VALUES,
    WM_PAIRS,
    WM_SETLIKE,
    WM_MAPLIKE,
    WM_ASYNCITER
} WebMemberKind;

enum {
    WMF_CE           = 1,
    WMF_UNFORGEABLE  = 2,
    WMF_LENIENT_THIS = 4,
    WMF_LENIENT_SET  = 8,
    WMF_REPLACEABLE  = 16,
    WMF_SECURE       = 32,
    WMF_UNSCOPABLE   = 64,
    WMF_SAME         = 128,
    WMF_STATIC       = 256,
    WMF_PROMISE      = 512,
    WMF_NOSET        = 1024,
    WMF_READONLY     = 2048,
    WMF_ISOLATED     = 4096,
    WMF_NOT_WINDOW   = 8192,
    WMF_NOT_WORKER   = 16384,
    WMF_NOT_SERVICE  = 32768
};

typedef enum {
    WR_NONE,
    WR_STR,
    WR_NSTR,
    WR_URL,
    WR_BOOL,
    WR_LONG,
    WR_ULONG,
    WR_DOUBLE,
    WR_TOKENS,
    WR_ELEMENT,
    WR_ELEMENTS
} WebReflectKind;

enum { WRF_NONNEG = 1, WRF_POSITIVE = 2, WRF_FALLBACK = 4, WRF_DEFAULT = 8, WRF_RANGE = 16 };

struct WebMember {
    const char* name;
    u8 kind, nsigs, length, rk;
    u16 flags;
    WebFn fn, set;
    const WebSig* sigs;
    const WebType* type;
    const char* str;
    const char* forward;
    f64 num, num2, num3;
    u8 rflags;
    u16 slot, slot_src;
};

enum {
    WIF_CALLBACK     = 1,
    WIF_NAMESPACE    = 2,
    WIF_GLOBAL       = 4,
    WIF_HIDDEN       = 8,
    WIF_UNENUM_NAMES = 16,
    WIF_OVERRIDE     = 32,
    WIF_SECURE       = 64,
    WIF_TARGET       = 128,
    WIF_EVENT        = 256,
    WIF_NOT_WINDOW   = 512,
    WIF_WORKER       = 1024,
    WIF_SERVICE      = 2048,
    WIF_WORKLET      = 4096
};

struct WebIface {
    const char* name;
    u16 parent, last, flags, nmembers;
    const WebMember* members;
    const WebClassOps* ops;
    WebFn ctor;
    const WebSig* ctor_sigs;
    u8 ctor_length, ctor_nsigs;
    u16 slot_base, nslots;
};

enum { WN_IFACE, WN_FACTORY };

typedef struct WebName {
    const char* name;
    u16 iface;
    u8 kind;
    i16 factory;
} WebName;

typedef struct WebFactory {
    WebFn fn;
    const WebSig* sig;
    u8 length;
} WebFactory;

typedef struct WebDictMember {
    const char* name;
    const WebType* t;
    bool required;
    u8 dk;
    f64 num;
    const char* str;
} WebDictMember;

typedef struct WebDict {
    const char* name;
    const WebDictMember* m;
    u16 n;
} WebDict;

typedef struct WebEnum {
    const char* name;
    const char* const* v;
    u16 n;
} WebEnum;

extern const WebIface web_ifaces[];
extern const WebName web_names[];
extern const int web_nnames;
extern const WebFactory web_factories[];
extern const WebDict web_dicts[];
extern const WebEnum web_enums[];

typedef struct WebSame {
    const void* key;
    JSValue v;
} WebSame;

typedef VEC(WebSame) WebSames;

typedef struct WebObj {
    JSValue self;
    Web* w;
    WebSames same;
    WebIfaceId iface;
} WebObj;
typedef struct WebListener WebListener;

typedef struct WebListeners {
    WebListener* p;
    u32 n;
} WebListeners;

typedef struct WebTarget {
    WebObj o;
    WebListeners ls;
} WebTarget;

void* web_obj_new(Web* w, WebIfaceId id, size_t size);
JSValue web_node_object(Web* w, WebIfaceId id, void* node, JSValue proto);
void* web_obj_new_ctor(WCall* w, size_t size);

/**
 * Return the JS object of a WebObj, or null for NULL.
 * @param obj (void*)
 * @return (JSValue)
 */
static inline JSValue web_obj_js(void* obj) { return obj ? ((WebObj*)obj)->self : JS_NULL; }

void* web_unwrap(JSValue v, WebIfaceId id);
WebIfaceId web_iface_of(JSValue v);

/**
 * Tell whether interface i is base or inherits from it.
 * @param i (WebIfaceId)
 * @param base (WebIfaceId)
 * @return (bool)
 */
static inline bool web_is_a(WebIfaceId i, WebIfaceId base) {
    return i >= base && i <= web_ifaces[base].last;
}

JSValue web_proto(Web* w, WebIfaceId id);
JSValue web_interface(Web* w, WebIfaceId id);
JSValue web_ctor_proto(WCall* w);
JSValue* web_same(Web* w, void* self, WebIfaceId id, const void* key);
void web_same_trace(JSTracer* t, WebSames* s);

typedef struct WebReg {
    struct WebObserver* mo;
    struct WebRegOpts* opts;
    Node* source;
} WebReg;

typedef enum { CE_NONE, CE_UNDEFINED, CE_FAILED, CE_PRECUSTOM, CE_CUSTOM } CEState;
typedef struct WebDocData WebDocData;
typedef struct AttrNode AttrNode;

typedef struct NodeX {
    u64 epoch;
    WebListeners ls;
    WebSames same;
    VEC(WebReg) regs;
    struct CEDef* ce;
    u8 ce_state;
    bool has_attr_nodes, slot_signaled, internals_attached, internals_taken, is_ignored, failed,
        parser_form, force_async, in_click, handlers_noted;
    Atom is;
    struct WorldNode* worlds;
    JSValue registry;
    VEC(struct CEReaction) ce_queue;
    size_t ce_at;
    WebDocData* doc;
} NodeX;

/**
 * Return the extra data of a node, or NULL when it has none; nodex() makes it.
 * @param n (const Node*)
 * @return (NodeX*)
 */
static inline NodeX* nodex_get(const Node* n) { return n->events; }

NodeX* nodex(Node* n);

struct WebDocData {
    Web* w;
    JSValue location;
    u64 tree_version;
    bool owned;
    bool is_xml_document;
    Str ready;
    bool names_dirty;
    Map names;
    Str fallback_base;
    bool base_known, design_mode;
    Str domain;
    HtmlParser* parser;
};

WebDocData* web_doc(Document* d);
Web* web_of_node(const Node* n);
Document* web_doc_new(Web* w, bool html);

struct AttrNode {
    Node n;
    Element* owner;
    JSValue owner_js, self;
    Atom name, local, prefix, ns_uri;
    Str value;
    WebSames same;
    WebListeners ls;
    AttrNode *prev, *next;
    Web* world;
    AttrNode* others;
};

JSValue web_attr_new(Web* w, Document* d, Atom qname, Atom local, Atom prefix, Atom ns, Str value);
JSValue web_wrap_attr(Web* w, Element* e, Attr* a);
WebIfaceId web_node_iface(const Node* n);
WebIfaceId web_html_iface(Atom tag);
void web_node_wrapped(Node* n, JSValue obj);

typedef struct SelCache {
    Str text;
    Selector* sel;
} SelCache;

typedef struct WebRT {
    JSRuntime* rt;
    int nwebs;
    u32 class_ids[WI_COUNT];
    JSClassDef* defs[WI_COUNT];
    u32 flow_class, leave_class;
    u32 iter_class, winprops_class, xwin_class, retired_class;
    u16* cls2iface;
    u32 ncls;
    VEC(Document*) docs;
    AttrNode* attrs;
    u64 collected_epoch;
    f64 collect_again;
    bool terminated;
    int mo_suppress;
    VEC(JSValue)
    atom_strs;
    bool late_layers;
    VEC(struct CEQueue) ce_stack, ce_running;
    struct CEBackup* ce_backup;
    VEC(struct CEDef*) ce_active;
    bool any_ce, any_is;
    VEC(Web*) webs;
    Map event_types;
    VEC(Node*) signal_slots;
    VEC(struct WebObserver*) observers;
    u32 mo_regs;
    bool mo_queued;
    VEC(struct WebRange*)
    ranges;
    VEC(struct WebIter*) iters;
    SelCache sel[64];
    u32 sel_next;

    struct {
        Node* root;
        u8 kind;
        u16 id;
        Atom a, b;
        JSWeak* c;
        const Web* world;
    } coll[64];

    VEC(Node*) pending;
    int no_write;
    bool moving;
    AttrNode* attr_to_link;
    bool in_checkpoint;
    u32 depth;
    VEC(struct BroadcastPort*) channels;
    struct Area* areas;
    void (*form_submit)(Web* w, Element* form, Element* submitter);
    bool user_submits;
    void (*form_reset)(Web* w, Element* form);
    u32 state_class;
    Web* world;
} WebRT;

WebRT* web_rt(JSRuntime* rt);
WebRT* web_rt_any(void);

typedef struct Due {
    f64 due;
    u64 seq;
    i32 id;
} Due;

typedef struct WebTimer {
    i32 id;
    f64 due;
    f64 interval;
    int nesting;
    u64 seq;
    JSValue fn;
    JSValue args;
    bool repeat, dead;
    u8 kind;
} WebTimer;

typedef void (*WebTaskFn)(Web* w, JSValue data, void* ud);

typedef struct WebTask {
    WebTaskFn fn;
    JSValue data;
    void* ud;
    f64 due;
} WebTask;
typedef struct WorkerThread WorkerThread;

struct Web {
    WebTarget t;
    Page* page;
    JSContext* cx;
    WebRT* rt;
    Document* doc;
    bool dead, secure, reporting, sel_queued;
    u16 resolving;
    bool resting;
    bool left;
    JSValue *protos, *ctors;
    WebSames fns;
    JSValue array_fns[5], iter_proto;
    JSValue event;
    JSValue opener, status;
    VEC(WebTimer) timers;
    u32 timers_dead;
    i32 timer_id;
    u64 timer_seq;
    int nesting;
    JSValue telling;
    VEC(struct Due) heap;
    VEC(WebTask) tasks;
    u32 task_head;

    struct {
        i32 id;
        JSValue fn;
    }* raf;

    u32 nraf, craf;
    i32 raf_id;
    bool raf_running;
    VEC(WebTimer) idle;
    f64 idle_at;
    f64 stop_told;
    f64 time_origin, wall_origin, stamps[6];
    struct WebModules* mods;
    Element* current_script;
    VEC(JSValue) rejected, reported;
    struct CERegistry* registry;
    WebInbox* inbox;
    WorkerThread* worker;
    VEC(WorkerThread*) workers;
    VEC(struct Relay*) relayed;
    VEC(struct Sock*) socks;
    int background;
    void (*entry_done)(Web* w, bool ok);
    struct WebConsole* console;
    struct WebPerf* perf;
    VEC(struct XEnt) xwins;
    Str ua;
    bool gpc;
    Map muted;
    VEC(WebObj*) keep;
    struct WebLayers* layers;
    u64 opaque_origin;
    JSValue fullscreen;
    JSValue pads;
    bool pads_wanted, pads_looking;
    bool fonts_due;
    bool observe_new;
    struct WebHighlights* highlights;
    bool highlights_stale;
    struct WebOp* ops;
    struct WebIdb* idb;
    struct WebLocks* locks;
    struct Navigation* navigation;
    JSValue navigate_form;
    JSValue navigate_by;
    bool navigate_user;
    struct ViewTransition* transition;
    struct WebGrants* grants;
    struct WebSw* sw;
    u64 mask;
    int gpu_losses;
    bool isolated;
    bool apart;
    Web* home;
    const void* world_key;
    bool world_eval;
    VEC(Web*) worlds;
    struct Media* avs;
    struct AvSession* session;
    struct AudioCtx* audio;
    struct AudioWorld* audio_world;
};

NetRequest* web_fetch(Web* w, const NetFetch* f, const NetCallbacks* cb);
void web_fetch_cancel(Web* w, NetRequest* r);
void web_fetch_unread(Web* w, NetRequest* r, ptrdiff_t n);
void web_fetch_leave(Web* w, NetRequest* r);
bool web_fetch_wait(Web* w, NetRequest* r, f64 timeout_ms);
Str web_url(Web* w);
Str web_base_url(Web* w);
bool web_resolve(Web* w, Str url, Buf* out);
bool web_worker_shared(const WorkerThread* th);
u64 web_worker_service(const WorkerThread* th);
u64 web_worker_cluster(const WorkerThread* th);
bool web_worker_evals(Web* w);
CspTrust web_worker_trust(const WorkerThread* th);
bool web_worker_headers(Web* w, Str url, const NetResponse* r);
const CspWorker* web_worker_rules(const WorkerThread* th);
void web_worker_breaches(Web* w, Str dest, Str url);
void web_sw_trace(JSTracer* t, Web* w);
void web_sw_free(Web* w);
WorkerThread* web_worklet_new(Web* me);
bool web_worker_is_worklet(const WorkerThread* th);
WebInbox* web_worklet_inbox(const WorkerThread* th);
void web_worklet_stop(Web* me, WorkerThread* th);
void web_load_worklet_module(Web* w, Str url, bool include, JSValue promise);
int web_module_fate(Web* w, Str url);
void web_port_pair(Web* w, JSValue out[2]);
WebInbox* web_worker_parent(Web* w);
void web_inbox_run(Web* w);
bool web_inbox_due(Web* w);
void web_inbox_close(Web* w);
void web_background(Web* w, int d);
typedef struct WebMsg WebMsg;
WebMsg* web_msg_write(WCall* w, JSValue v, const WSeq* move);
void web_msg_lose(WebMsg* m);
JSValue web_msg_read(Web* to, WebMsg* m, JSValue* ports);
void web_msg_free(WebMsg* m);
bool web_value_save(WCall* w, JSValue v, Buf* out);
JSValue web_value_load(Web* w, Str bytes);
void web_kept(Web* w);
Str web_profile_dir(Web* w);
void web_locks_shutdown(Web* w);
void web_authn_shutdown(Web* w);
bool web_authn_waits(const Web* w);
void web_storage_key(Web* w, Buf* out);
void web_storage_key_at(Page* p, Str origin, Buf* out);
Str web_worker_key(const WorkerThread* th);
bool web_cookies(Web* w, Buf* out, Str line);
bool web_cookies_refused(Page* p);
bool web_storage_barred(Page* p);
void web_cookies_changed(Web* w);
void web_idb_checkpoint(Web* w);
void web_idb_shutdown(Web* w);
JSValue web_idb_parent(JSValue v);
u64 web_caches_site(Str dir, u32 serial, Str site, bool drop);
void web_caches_keep(Str dir);
u64 web_sw_site(Net* net, Str site, bool drop);
void web_sw_keep(Str dir);
u64 sw_files_site(Str dir, Str site, bool drop);
u64 web_caches_usage(Web* w);
u64 web_caches_held(Web* w);
void web_caches_over(u32 serial);
u64 web_idb_site(Str dir, u32 serial, Str site, bool drop);
bool web_key_in(Str key, u32 serial, Str site);
void web_worker_over(Str key);
void web_idb_keep(Str dir, Str host);
void web_idb_forget(Str dir);
void web_idb_before_thread(Str key);
bool web_idb_may_keep(Str dir, Str origin);
u64 web_idb_usage(Str dir, Str origin);
void* web_port_detach(WCall* w, void* port);
JSValue web_port_attach(Web* to, void* token);
void web_port_discard(void* token);
bool web_moves(JSValue v);
bool web_move_check(WCall* w, JSValue v);
void* web_move_out(WCall* w, JSValue v);
JSValue web_move_in(Web* to, void* token);
void web_move_drop(void* token);
WebEvent* web_message_event(Web* w, JSValue data, Str origin, JSValue ports, JSValue source);
Web* web_new_worker(JSRuntime* rt, WorkerThread* th);
bool web_worker_origin(Web* w, Buf* out);
void web_worker_console(Web* w, int level, Str text, Str file, int line);
void web_worker_error(Web* w, Str msg, Str file, int line, int col);
void web_workers_stop(Web* w);
void web_relays_stop(Web* w);
void web_socks_stop(Web* w);
bool web_workers_busy(Web* w);
void web_console_out(Web* w, int level, Str text, Str file, int line);
bool web_load_module(Web* w, Str url, void (*done)(Web* w, bool ok));

/**
 * Return the window or worker that a JS context belongs to.
 * @param cx (JSContext*)
 * @return (Web*)
 */
static inline Web* web_of(JSContext* cx) { return js_context_opaque(cx); }

/**
 * Return the global object of w.
 * @param w (Web*)
 * @return (JSValue)
 */
static inline JSValue web_window(Web* w) { return js_global(w->cx); }

JSValue web_window_for(Web* from, Page* p);
bool web_same_origin(Web* a, Web* b);
Str* web_domain(Web* w);
bool web_active(Web* w);
void web_origin(Web* w, Buf* out);
u64 web_origin_id(Web* w);
u64 web_cluster(Web* w);
void web_net_shutdown(Web* w);
void web_av_shutdown(Web* w);
void web_av_removed(Web* w, Node* root);
bool web_webgl_busy(Web* w);
bool web_webgl_waiting(Web* w);
void web_webgl_shutdown(Web* w);
bool web_webgpu_busy(Web* w);
bool web_webgpu_waiting(Web* w);
void web_webgpu_shutdown(Web* w);
void web_present_gpu(Web* w);
void web_settle_gpu(Web* w);
bool wg_on(void);
bool web_may_sound(const Web* w);
void web_audio_shutdown(Web* w);
bool web_audio_loud(const Web* w);
void av_session_info(const Web* w, AvInfo* out);
bool web_audio_runs(const Web* w);
bool web_audio_open(const Web* w);
bool web_audio_in_block(const Web* w);
void web_audio_world_over(Web* w);
void web_fullscreen_toggle(Web* w, Element* e);
void web_pads_heard(Web* w);
void web_keep(Web* w, void* obj);
void web_unkeep(Web* w, void* obj);
void web_post_task(Web* w, WebTaskFn fn, JSValue data, void* ud, f64 delay_ms);

/**
 * Brackets for C code that calls into script: web_enter .. web_leave, which runs microtasks at the
 * outermost level.
 * @param w (Web*)
 * @return (void)
 */
static inline void web_enter(Web* w) { w->rt->depth++; }

void web_leave(Web* w);

/**
 * Note in whose world native code runs from now on; returns what to put back.
 * @param rt (WebRT*)
 * @param w (Web*) NULL and windows stand for the page itself
 * @return (Web*)
 */
static inline Web* web_world_set(WebRT* rt, Web* w) {
    Web* was  = rt->world;
    rt->world = w && w->home ? w : NULL;
    return was;
}

Web* web_home_of(const Node* n);
Web* web_world_in(Web* w);
Web* web_world_make(Web* home);
void web_worlds_free(Web* w);
JSValue web_world_wrapper(Web* w, Node* n);
void web_world_wrapped(Web* w, Node* n, JSValue obj);
bool web_world_unwrapped(NodeX* x, JSValue obj);
WebSames* web_world_sames(Web* w, Node* n);
void web_world_trace(JSTracer* t, const NodeX* x);
u32 web_world_pins(const NodeX* x);
void web_world_node_gone(Node* n, NodeX* x);
AttrNode* web_world_attr(const WebRT* rt, AttrNode* x);
JSValue web_world_view(Web* to, JSValue v);
WebEvent* web_event_view(Web* to, WebEvent* e);
void web_event_viewed(WebEvent* e, WebEvent* v);
Page* web_xwin_page(WebRT* rt, JSValue v);
JSValue* web_state(Web* w, void* node, const void* key);

JSValue web_str(Web* w, Str s);
JSValue web_nstr(Web* w, Str s);
JSValue web_atom(Web* w, Atom a);
JSValue web_js(Web* w, const WVal* v, const WebType* t);
JSValue web_frozen(Web* w, JSValue array);
bool web_convert(WCall* w, JSValue v, const WebType* t, WVal* out, const char* what);
JSValue web_invoke(WCall* w, const WebSig* sigs, int nsigs, WebFn fn, int argc,
                   const JSValue* argv);
Str web_arena_str(WCall* w, JSValue string, bool usv);
void web_usv(Buf* b);

JSValue web_fail(WCall* w, const char* dom_name, const char* fmt, ...) PRINTF_LIKE(3, 4);
JSValue web_type_error(WCall* w, const char* fmt, ...) PRINTF_LIKE(2, 3);
JSValue web_range_error(WCall* w, const char* fmt, ...) PRINTF_LIKE(2, 3);
void web_prefix(WCall* w, Buf* out);
JSValue web_dom_exception(Web* w, Str name, Str message);
JSValue web_overconstrained(Web* w, Str constraint, Str message);
JSValue web_transport_error(Web* w, bool session, u64 code, Str message);
u32 web_transport_code(Web* w, JSValue reason);
JSValue web_rtc_error(Web* w, const char* detail, int cause, Str message);
JSValue web_call_report(Web* w, JSValue fn, JSValue this_val, int argc, const JSValue* argv);
Web* web_fn_realm(Web* w, JSValue fn);
Web* web_caller(WCall* w);
void web_report_from(Web* w, JSValue err, JSValue where);
void web_report_exception(Web* w, JSValue err);
bool web_error_muted(Web* w, JSValue err);
void web_report_rejection(Web* w, JSValue reason);
void web_report_pending(Web* w);
JSValue web_rejected(Web* w, JSValue err);

struct WebEvent {
    WebObj o;
    Atom type;
    bool bubbles, cancelable, composed, trusted, stop, stop_now, canceled, passive, dispatching,
        initialized, is_click;
    u8 phase;
    f64 time;
    JSValue target, related, current;
    JSValue load_target;
    struct WebPath* path;
    JSValue* slots;
    u16 nslots;
    MouseInfo* mouse;
    Str from_origin;
    u64 from_origin_id;
    u32 mods;
    u32 which;
    bool threw;
    VEC(JSValue) views;
};

WebEvent* web_event_new(Web* w, WebIfaceId id, Str type, EventInit i);
void web_event_set(WebEvent* e, const char* attr, JSValue v);
JSValue web_event_get(WebEvent* e, const char* attr);
JSValue web_touch_list(Web* w, const WVal* seq);
void web_touch_constructed(Web* w, WebEvent* e, const WVal* touches, const WVal* target,
                           const WVal* changed);
bool web_dispatch(Web* w, JSValue target, WebEvent* e);
bool web_dispatch_node(Web* w, Node* target, WebEvent* e);
bool web_fire(Web* w, JSValue target, Str type, EventInit i);
bool web_has_listener(Web* w, Str type);
void web_erase_listeners(Web* w, void* self, WebIfaceId id);
WebListeners* web_listeners(void* self, WebIfaceId id);
void web_listeners_trace(JSTracer* t, WebListeners* ls);
void web_listeners_free(WebListeners* ls);
JSValue web_handler_get(Web* w, void* self, WebIfaceId id, const WebMember* m);
void web_handler_set(Web* w, void* self, WebIfaceId id, const WebMember* m, JSValue fn);
JSValue web_event_constructor(WCall* w);
JSValue web_swap_activation(Web* w, const PageSwap* s);
WebEvent* web_error_event(Web* w, Str type, JSValue err);
JSValue web_outermost(Web* w, Element* e);
void web_click(Web* w, Element* e, bool trusted);
bool web_is_editable(const Element* e);
Element* web_activation_target(Element* e);

typedef struct WebSignal WebSignal;
bool web_signal_aborted(WebSignal* s);
JSValue web_signal_reason(WebSignal* s);
u32 web_signal_add(WebSignal* s, void (*fn)(Web* w, void* ud, JSValue keep), void* ud,
                   JSValue keep);
void web_signal_remove(WebSignal* s, u32 id);
WebSignal* web_signal_new(Web* w);
JSValue web_signal_any(Web* w, const JSValue* in, u32 n);
void web_signal_abort(WebSignal* s, JSValue reason);

typedef struct WebQName {
    Atom ns, prefix, local, name;
} WebQName;

bool web_split_name(WCall* w, const WVal* ns, Str qualified, bool attr, WebQName* out);
bool web_valid_element_name(Str s);
bool web_valid_attr_name(Str s);
bool web_valid_doctype_name(Str s);
bool web_valid_custom_name(Str s);
bool web_valid_shadow_host(const Element* e);
Str web_lower(WCall* w, Str s);
Atom web_el_ns(const Element* e);
Atom web_lookup_ns(Node* n, Str prefix);
JSValue web_tag_name(Web* w, const Element* e);
JSValue web_construct_node(WCall* w, Node* n);
void web_attr_put(Web* w, AttrNode* x, Str v);
Str web_attr_value(const AttrNode* x);
void web_set_text_content(Web* w, Node* n, Str s);
void web_text_slice(const Text* t, size_t off, size_t count, Buf* out);
JSValue web_reflect_get(WCall* w);
JSValue web_reflect_set(WCall* w);
JSValue web_html_constructor(WCall* w);
JSValue web_default_tojson(WCall* w);
void web_doc_base_url(Document* d, Buf* out);
void web_update_base(Document* d);
bool web_names_relevant(const Element* e);
void web_names_free(WebDocData* x);
bool web_doc_names(Document* d, Atom name, const Element* e, bool window);
JSValue web_window_named(Web* w, Str name);
bool web_name_pending(Web* w, Str s);
JSValue web_window_open(Web* w, Str url, Str target, Str features);
void web_child_text(const Node* n, Buf* out);
bool web_resolve_url(Document* d, Str url, Buf* out);
bool web_parse_long(Str s, i64* out);
bool web_parse_double(Str s, f64* out);
bool web_insert(WCall* w, Node* parent, Node* child, Node* before);
bool web_replace(WCall* w, Node* parent, Node* node, Node* child);
bool web_adjacent(WCall* w, Str where, Node** parent, Node** before);
void web_insert_node(Web* w, Node* parent, Node* child, Node* before);
void web_replace_all(Web* w, Node* parent, Node* node);
void web_adopt(Web* w, Node* n, Document* d);
Node* web_clone_node(Web* w, Node* n, Document* d, bool deep, JSValue fallback_registry);
Node* web_nodes_arg(WCall* w, int first, Node* ctx);
Element* web_create_element(Web* w, Document* d, const WebQName* q, Atom is, JSValue registry,
                            bool sync_ce);
JSValue web_token_list(Web* w, Element* e, Atom attr);

typedef enum {
    COLL_CHILDREN,
    COLL_CHILD_NODES,
    COLL_TAG,
    COLL_TAG_NS,
    COLL_CLASS,
    COLL_NAME,
    COLL_ALL_NAMED,
    COLL_DOC_NAMED,
    COLL_WIN_NAMED,
    COLL_FILTER,
    COLL_STATIC,
    COLL_FILL
} CollKind;

typedef bool (*CollMatch)(Element* e, Node* root, void* ud);
JSValue web_collection(Web* w, WebIfaceId id, Node* root, CollKind k, Atom a, Atom b);
JSValue web_collection_filter(Web* w, WebIfaceId id, Node* root, CollMatch match, void* ud);
struct Coll;
typedef void (*CollFill)(struct Coll* c, Node* root, Atom a);
JSValue web_collection_fill(Web* w, WebIfaceId id, Node* root, CollFill fill, Atom a);
void web_coll_add(struct Coll* c, Node* n);
Node* web_coll_root(void* coll);
Atom web_coll_name(void* coll);
void web_coll_trace(JSTracer* t, void* p);
void web_coll_finalize(JSRuntime* rt, void* p);
u32 web_coll_length(Web* w, void* coll);
JSValue web_coll_item(Web* w, void* coll, u32 i);
JSValue web_coll_named(Web* w, void* coll, Str name);
void web_coll_names(Web* w, void* coll, WebNameSink add, void* ud);
JSValue web_node_list(Web* w, Node* const* nodes, u32 n);
u32 web_collection_length(void* coll);
Node* web_collection_item(void* coll, u32 i);

void web_ce_push(WebRT* rt);
void web_ce_pop(WebRT* rt);
void web_ce_inserted(Web* w, Node* root);
void web_ce_removed(Web* w, Node* root, Node* old_parent);
void web_ce_adopted(Web* w, Node* root, Document* from, Document* to);
void web_ce_attr(Web* w, Element* e, const Attr* a, Str old, bool had);
void web_ce_upgrade_tree(Web* w, Node* root);
void web_ce_form(Element* e, const char* callback, int argc, const JSValue* argv);
void web_ce_moved(Web* w, Node* root);
void web_ce_cloned(Web* w, Node* from, Node* copy, JSValue fallback_registry);
bool web_ce_disables(Element* e, const char* feature);
JSValue web_registry_js(Web* w);
Atom web_is_value(const Element* e);
bool web_ce_is_face(const Element* e);

typedef struct WebInternals {
    WebObj o;
    JSValue el, value, state, states, anchor, form, message;
    u16 validity;
    bool disabled;
} WebInternals;

WebInternals* web_internals(const Element* e);
void web_face_update(Web* w, Element* e, bool upgraded);
bool web_custom_state(const Element* e, Str name);
JSValue web_validity_state(Web* w, JSValue owner, u16 (*flags)(JSValue owner));
Element* web_form_owner(Element* e);
bool web_el_disabled(const Element* e);
Element* web_label_control(Element* label);
bool web_is_labelable(const Element* e);

void web_mo_transient(Web* w, Node* removed, Node* old_parent);
void web_mo_child_list(Web* w, Node* target, Node* const* added, u32 nadded, Node* const* removed,
                       u32 nremoved, Node* prev, Node* next);
bool web_mo_wanted(WebRT* rt);

JSValue web_clone(WCall* w, Web* to, JSValue v, const WSeq* transfer, JSValue* ports);
void web_target_observed(Web* w, void* self, WebIfaceId id, Atom type, bool handler);
void web_wasm_install(Web* w);
Web* web_of_live(WebRT* rt, Web* w);

JSValue web_post_to_window(Web* from, Web* to, int argc, const JSValue* argv);
JSValue web_post_away(Web* from, Page* to, int argc, const JSValue* argv);
bool web_target_origin(WCall* w, Web* from, Str target, Buf* out);
bool web_base64_decode(Str s, Buf* out);
JSValue web_string_list(Web* w, JSValue array);
bool web_scroll_restoration_manual(Web* w);

bool web_trust(WCall* w, WebTrust kind, Str sink, Str* s);
bool web_trust_arg(WCall* w, const WebType* t, WVal* v);
bool web_trust_attr(WCall* w, const Element* e, Atom ns, Str name, WebTrust has, Str* s);
bool web_trust_attr_node(WCall* w, const AttrNode* x, const Element* e, Str* s);
void web_trust_text(Web* w, Node* e, Str text);
void web_trust_script(Web* w, Node* e);
bool web_trusted_eval(Web* w, const JSEvalAsk* ask);
JSValue web_eval_text(JSContext* cx, JSValue v);

void web_grants_trace(JSTracer* t, Web* w);
void web_grants_free(Web* w);

bool web_may_run_scripts(Document* d);
void web_script_hooks(WebRT* rt);
void web_promise_rejection(JSContext* cx, JSValue promise, JSValue reason, bool handled);
void web_collect(Web* w);

void web_console_error(Web* w, Str text, Str file, int line);
void web_inspect(JSContext* cx, JSValue v, Buf* out);
void web_script_inserted(Web* w, Node* root);
JSValue web_css_module(Web* w, Str css, Str base);
void web_run_pending_scripts(Web* w);

/**
 * Run the scripts that DOM changes made ready; costs nothing when there are none.
 * @param w (Web*)
 * @return (void)
 */
static inline void web_flush_scripts(Web* w) {
    if (w->rt->pending.n)
        web_run_pending_scripts(w);
}

void web_note_handlers(Web* w, Element* e);
void web_attr_changed(Web* w, Element* e, const Attr* a, Str old, bool had);
void web_canvas_resized(Web* w, Element* canvas);

void web_selection_sync(Web* w);

void web_adopt_document(Web* w, Document* d);
void web_drop_document(WebRT* rt, Document* d, bool free_it);
void web_modules_free(Web* w);
void web_modules_trace(JSTracer* t, Web* w);
void web_custom_rt_free(WebRT* rt);
void web_registry_trace(JSTracer* t, Web* w);
void web_registry_free(Web* w);
void web_console_free(Web* w);
void web_console_trace(JSTracer* t, Web* w);
void web_note_load_event(Web* w, Str type, bool end);
void web_perf_free(Web* w);
void web_perf_restart(Web* w);
void web_perf_trace(JSTracer* t, Web* w);
void web_trace_node(JSTracer* t, Node* n);
void web_node_release(Node* n);
void web_window_init(Web* w);
void web_observe_document(Web* w, Document* d);
void web_run_mutation_observers(WebRT* rt);
extern const JSClassDef web_xwin_class;
u32 web_class(WebRT* rt, WebIfaceId id);
JSValue web_window_unforgeables(Web* w);
void* web_observer_id(void);
void web_window_trace(JSTracer* t, void* w);
void web_window_finalize(JSRuntime* rt, void* w);
void web_window_retire(Web* w);
JSValue web_xwin_member(Web* w, JSValue v, const char* name, int kind, int argc,
                        const JSValue* argv);
bool web_sanitize(WCall* w, Node* top, const WVal* options, bool safe);
bool web_handler_known(Str name);
void web_handler_names(void (*each)(void* ud, Str name), void* ud);
bool web_window_gone(Web* from, JSValue v);
Page* web_frame_named(Page* p, Str name);
JSValue* web_fn_slot(Web* w, const void* key);
JSValue web_xwin_current(Web* from, JSValue v);
void web_xwin_trace(JSTracer* t, Web* w);
void web_xwin_free(Web* w);
void web_timers_trace(JSTracer* t, Web* w);
void web_timers_free(Web* w);
void web_layers_trace(JSTracer* t, Web* w);
void web_layers_free(Web* w);
void web_highlights_changed(Web* w);
void web_highlights_sync(Web* w);
f64 web_own_next_timer(Web* w);
bool web_own_timers(Web* w, f64 now);
bool web_own_animation_frames(Web* w, f64 now);
bool web_own_wants_frame(Web* w);
void web_own_observers(Web* w);
bool web_own_observers_waiting(Web* w);
void web_own_media_update(Web* w);
void web_own_animations_tick(Web* w);
void web_own_fonts_tick(Web* w);
void web_install_control_hooks(WebRT* rt);
void web_messaging_shutdown(Web* w);
void web_messaging_rest(Web* w, bool on);
bool web_messaging_missed(const Web* w);
void web_idb_rest(Web* w, bool on);
bool web_idb_missed(const Web* w);
void web_ce_trace_queues(JSTracer* t, WebRT* rt);
void web_mo_trace_pending(JSTracer* t, WebRT* rt);
void web_trace_pinned(JSTracer* t, Document* d);
#define WEB_QUOTA web_quota
extern f64 web_quota;
f64 web_storage_usage(Web* w);
Str web_user_agent(Web* w);
bool web_gpc(Web* w);
void web_put_mask(Web* w);
bool web_lacks(const char* name);
bool web_unshared(const Web* w);
bool web_recent_activation(Web* w);
void web_storage_rt_free(WebRT* rt);
void web_session_copy(Web* w);
JSValue web_frame_at(Web* w, u32 i);
JSValue web_location(Web* w);
bool web_nonce_slot(const Element* e, Buf* out);
#endif
