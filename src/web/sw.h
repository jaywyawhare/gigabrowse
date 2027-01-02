#ifndef WEB_SW_H
#define WEB_SW_H
#include "fetch.h"

typedef struct SwScript {
    Str url;
    Buf src;
} SwScript;

typedef VEC(SwScript) SwScriptVec;
typedef struct SwScripts SwScripts;

typedef enum { SW_FOUND, SW_MAY_ADD, SW_TOO_LATE } SwFound;

SwScripts* sw_scripts_new(void);
SwScripts* sw_scripts_ref(SwScripts* s);
void sw_scripts_unref(SwScripts* s);
SwFound sw_scripts_get(SwScripts* s, Str url, Buf* out);
void sw_scripts_add(SwScripts* s, Str url, Str src);
void sw_scripts_seal(SwScripts* s);
u32 sw_scripts_count(SwScripts* s);
bool sw_scripts_at(SwScripts* s, u32 i, Str* url, Buf* src);

typedef struct SwSeen {
    u64 id;
    int state;
    Str url;
} SwSeen;

enum { SW_INSTALLING, SW_WAITING, SW_ACTIVE, SW_GONE, SW_PLACES };

typedef struct SwNews {
    u64 reg, seq;
    Str scope;
    int via;
    SwSeen at[SW_PLACES];
    bool found;
} SwNews;

typedef struct SwStart {
    WebInbox* host;
    Str url, origin, key, ua, dir;
    bool gpc, module, revalidate;
    CspWorker csp;
    u64 version, mask;
    SwScripts* scripts;
    SwNews self;
} SwStart;

WorkerThread* sw_thread_start(const SwStart* s);
void sw_thread_stop(WorkerThread* th);
WebInbox* sw_thread_inbox(WorkerThread* th);
const SwNews* sw_thread_self(const Web* w);
WebInbox* sw_thread_host(const Web* w);
void* sw_relay_begin(WorkerThread* th, const NetFetch* f);
NetRequest* sw_relay_take(Web* w, void* relay, const NetCallbacks* cb);
void sw_relay_drop(void* relay);
WebInbox* web_inbox_new(Net* net);
bool web_inbox_drain(WebInbox* in, Web* w);
void web_inbox_shut(WebInbox* in);

typedef struct SwClientInfo {
    Str id, url;
    int type, frame;
    bool visible, focused;
} SwClientInfo;

typedef enum {
    SWC_REGISTER,
    SWC_UPDATE,
    SWC_UNREGISTER,
    SWC_GET,
    SWC_GET_ALL,
    SWC_READY,
    SWC_POST_WORKER,
    SWC_POST_CLIENT,
    SWC_SKIP,
    SWC_CLAIM,
    SWC_CLIENT,
    SWC_CLIENTS,
    SWC_OPEN,
    SWC_FOCUS,
    SWC_NAVIGATE,
    SWC_PRELOAD,
    SWC_PRELOAD_STATE,
    SWC_NOTIFY,
    SWC_NOTES,
    SWC_NOTE_CLOSE,
    SWC_PUSH,
    SWC_PUSH_GET,
    SWC_PUSH_END,
    SWC_PUSH_STATE,
    SWC_ROUTES,
    SWC_SYNC,
    SWC_SYNC_TAGS
} SwCmdKind;

typedef struct SwNote {
    Str title, body, tag, lang, icon, image, badge, data;
    int dir, silent;
    f64 when;
    bool renotify, stay;
    u32 id;
} SwNote;

typedef struct SwCmd {
    SwCmdKind kind;
    WebInbox *host, *reply;
    u32 ticket;
    u64 reg, version;
    Str a, b;
    bool flag, has;
    int type, via;
    WebMsg* msg;
    SwNote* note;
    Str key, origin, top, client, page;
    u64 mask;
} SwCmd;

SwCmd* sw_cmd(SwCmdKind kind);
void sw_cmd_free(void* c);
struct SwHost;
void sw_command(struct SwHost* h, SwCmd* c);
void sw_cmd_run(Web* w, void* c);

typedef enum { SWT_REPLY, SWT_NEWS, SWT_CONTROL, SWT_MESSAGE, SWT_CREDIT, SWT_LEFT } SwTellKind;

typedef struct SwSub SwSub;

typedef struct SwTell {
    SwTellKind kind;
    u32 ticket;
    const char* error;
    Str text;
    bool flag;
    VEC(SwNews) regs;
    VEC(SwClientInfo) clients;
    VEC(SwNote) notes;
    VEC(Str) tags;
    WebMsg* msg;
    SwSeen from;
    Str origin;
    SwSub* sub;
    u64 event;
    size_t n;
} SwTell;

SwTell* sw_tell(SwTellKind kind);
void sw_tell_free(void* t);
void sw_told(Web* w, void* t);

typedef enum {
    SWE_INSTALL,
    SWE_ACTIVATE,
    SWE_FETCH,
    SWE_MESSAGE,
    SWE_PUSH,
    SWE_NOTE_CLICK,
    SWE_NOTE_CLOSE,
    SWE_SYNC
} SwEventKind;

typedef struct SwEvent {
    SwEventKind kind;
    u64 id, version;
    WebInbox* host;
    bool begun;
    SwNews self;
    SwClientInfo client;
    SwSeen from;
    Arena ar;
    Headers h;
    NetFetch f;
    Str client_id, result_id;
    bool reload, history;
    void* preload;
    WebMsg* msg;
    Buf data;
    bool has;
    SwNote note;
    Str action;
} SwEvent;

void sw_event_free(void* e);
void sw_event_run(Web* w, void* e);
void sw_ran(Web* w, bool ok);
void sw_log(Web* w, int level, Str text, Str file, int line);

typedef enum {
    SWU_RAN,
    SWU_BEGUN,
    SWU_OVER,
    SWU_FALLBACK,
    SWU_HEAD,
    SWU_DATA,
    SWU_END,
    SWU_LOG
} SwUpKind;

typedef struct SwUp {
    SwUpKind kind;
    WebInbox* host;
    u64 version, event;
    bool ok, fetches, redirected;
    const char* error;
    int status, type;
    Str text, url;
    Headers h;
    Buf data;
    int line;
} SwUp;

SwUp* sw_up(WebInbox* host, SwUpKind kind, u64 version, u64 event);
void sw_up_send(SwUp* u);

typedef struct SwReg SwReg;
typedef struct SwHost SwHost;

typedef struct SwVersion {
    int refs;
    SwReg* reg;
    u64 id;
    Str url, csp, routes;
    bool module;
    int state;
    SwScripts* scripts;
    bool fetches, skip;
    bool ran;
    int strikes;
    WorkerThread* th;
    f64 rest_at;
} SwVersion;

typedef struct SwSync {
    Str tag;
    u64 event;
    f64 due;
    int tries;
    bool again;
} SwSync;

struct SwReg {
    SwHost* h;
    u64 id, seq;
    Str key, scope, origin, top;
    u64 mask;
    int via;
    SwVersion* at[SW_GONE];
    bool gone;
    bool preload;
    Str preload_value;
    f64 checked;
    f64 look_at;
    bool saved;
    SwSub* sub;
    f64 shown;
    VEC(SwSync) syncs;
};

typedef struct SwPending {
    u64 id;
    SwEventKind kind;
    SwVersion* v;
    f64 since;
    bool begun;
    struct SwJob* job;
    struct SwAnswer* ans;
    bool streams;
} SwPending;

typedef struct SwOpening {
    u32 page;
    u32 ticket;
    WebInbox* reply;
    u64 reg;
} SwOpening;

struct SwHost {
    Browser* b;
    Net* net;
    JSRuntime* rt;
    WebInbox* in;
    VEC(SwReg*) regs;
    VEC(struct SwJob*) jobs;
    VEC(SwPending) pending;
    VEC(struct SwAnswer*) answers;
    VEC(SwNote) notes;
    VEC(u64) note_regs;
    VEC(struct SwShow*) shows;
    VEC(SwOpening) openings;
    struct SwStream* push;
    u64 ids;
    bool ending;
    f64 tried;
};

SwHost* sw_host(Browser* b, bool make);
SwHost* sw_host_in(const WebInbox* in);
Str sw_own(Str s);
SwReg* sw_reg(SwHost* h, u64 id);
SwReg* sw_match(SwHost* h, Str key, Str url);
SwReg* sw_reg_new(SwHost* h, Str key, Str scope);
SwVersion* sw_version_new(SwReg* r, Str url, bool module);
SwVersion* sw_version_ref(SwVersion* v);
void sw_version_unref(SwVersion* v);
SwVersion* sw_version(SwHost* h, u64 id);
bool sw_version_wake(SwVersion* v);
bool sw_busy(const SwHost* h, const SwVersion* v);
void sw_halt(SwHost* h, SwVersion* v);
SwEvent* sw_event_new(SwVersion* v, SwEventKind kind);
SwPending* sw_send(SwVersion* v, SwEvent* e);
Web* sw_client_of(SwHost* h, Str id);
void sw_client_info(Web* w, SwClientInfo* out);
void sw_client_info_free(SwClientInfo* c);
void sw_news_of(const SwReg* r, SwNews* out);
void sw_news_free(SwNews* n);
void sw_note_free(SwNote* n);
Net* sw_socket(WebInbox* host, u64 version, Str url, Str dest, Str* top, u8* beyond);
NetRequest* sw_net(WebInbox* host, u64 version, const NetFetch* f, const NetCallbacks* cb);

typedef struct SwJob SwJob;
void sw_job_add(SwHost* h, const SwCmd* c, SwReg* r);
void sw_job_ran(SwHost* h, SwVersion* v, bool ok);
void sw_job_installed(SwHost* h, SwJob* j, bool ok);
SwVersion* sw_job_version(SwHost* h, u64 id);
void sw_jobs_turn(SwHost* h, f64 now);
f64 sw_jobs_wake(const SwHost* h);
void sw_jobs_free(SwHost* h);
void sw_jobs_lost(SwHost* h, const SwReg* r);
bool sw_job_fits(const SwHost* h, Str key);
void sw_job_soon(SwReg* r, f64 delay_ms);

void sw_tell_news(SwReg* r, SwVersion* gone, bool found);
void sw_reply(const SwCmd* c, const char* error, const char* text);
void sw_reply_to(WebInbox* to, u32 ticket, SwTell* t);
void sw_retire(SwVersion* v);
void sw_installed(SwReg* r);
void sw_try(SwReg* r);
void sw_activated(SwReg* r, SwVersion* v);
void sw_unregister(SwReg* r);
bool sw_in_use(const SwReg* r);
bool sw_is_client(const SwHost* h, Web* w);
void sw_control(Web* w, u64 reg);
void sw_claim(SwReg* r);
void sw_reg_drop(SwReg* r);

void sw_answer_up(SwHost* h, SwUp* u);
void sw_answer_lost(struct SwAnswer* a);
void sw_answers_lost(SwHost* h, const SwReg* r);
void sw_answers_go(SwHost* h, SwVersion* v);

void sw_window_cmd(SwHost* h, SwCmd* c, SwReg* r);
void sw_opened(SwHost* h, Web* w);
void sw_window_free(SwHost* h);
void sw_notes_gone(SwHost* h, const SwReg* r);
void sw_notes_copy(const SwNote* from, SwNote* to);
bool sw_same_key(const SwReg* r, Web* w);
void sw_give_client(WebInbox* to, u32 ticket, Web* w);

bool sw_has_page(const SwReg* r, bool online);

void sw_sync_cmd(SwReg* r, const SwCmd* c);
void sw_sync_over(const SwPending* p, bool ok);
void sw_sync_turn(SwHost* h, f64 now);
f64 sw_sync_wake(const SwHost* h);
void sw_sync_free(SwReg* r);
WebEvent* sw_sync_event(Web* w, SwEvent* e);

typedef enum { SW_UNROUTED, SW_TO_NETWORK, SW_TO_CACHE, SW_TO_HANDLER, SW_TO_RACE } SwRoute;

bool sw_routes_put(WCall* w, const WVal* rules, Buf* out);
bool sw_routes_add(SwVersion* v, Str lines);
SwRoute sw_route(const SwVersion* v, const NetFetch* f, Arena* a, Str* cache);
bool web_caches_route(Str dir, Str key, Str name, const NetFetch* f, SwUp* head, Buf* body);

void sw_save(SwReg* r);
void sw_unsave(const SwReg* r);
void sw_load(SwHost* h);
void sw_scripts_load(SwReg* r, SwVersion* v);
u64 sw_files_site(Str dir, Str site, bool drop);

typedef struct SwWait {
    u32 ticket;
    SwCmdKind kind;
    JSValue promise;
} SwWait;

struct SwRun;

typedef struct WebSw {
    char id[40];
    u64 ctl;
    u32 tickets;
    VEC(SwWait) waits;
    JSValue encodings;
    JSValue container, ready, self, reg_self;
    bool asked_ready, open;
    VEC(struct SwRegObj*) regs;
    VEC(struct SwWorkerObj*) workers;
    VEC(SwTell*) held;
    VEC(struct SwRun*) runs;
    VEC(SwEvent*) early;
    bool ran;
    f64 clicked;
} WebSw;

WebSw* web_sw(Web* w);
JSValue sw_ask(Web* w, SwCmd* c);
void sw_ask_for(Web* w, SwCmd* c, JSValue promise);
void sw_post(Web* w, SwCmd* c);
JSValue sw_reg_object(Web* w, const SwNews* n);
JSValue sw_worker_object(Web* w, const SwSeen* s);
JSValue sw_client_object(Web* w, const SwClientInfo* c);
JSValue sw_note_object(Web* w, const SwNote* n, u64 reg);
JSValue sw_note_objects(Web* w, const SwTell* t);
u64 sw_reg_id(JSValue v);
WebEvent* sw_other_event(Web* w, SwEvent* e);
void sw_scope_told(Web* w, const SwTell* t);
void sw_scope_trace(JSTracer* t, WebSw* s);
void sw_scope_free(Web* w);
#endif
