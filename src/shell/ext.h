#ifndef SHELL_EXT_H
#define SHELL_EXT_H
#include "import.h"
#include "shell.h"
#include <stdatomic.h>

typedef struct ExtPack ExtPack;

ExtPack* pack_open(const char* path, const char** why);
void pack_free(ExtPack* p);
bool pack_read(const ExtPack* p, Str name, Buf* out);
bool pack_has(const ExtPack* p, Str name);
void pack_each(const ExtPack* p, void (*fn)(void* ud, Str name), void* ud);
Str pack_key(const ExtPack* p);
Str pack_folder(const ExtPack* p);
bool pack_save(const ExtPack* p, const char* path);
void ext_id_of(Str bytes, char out[33]);
bool ext_name_ok(Str name);

typedef struct ExtPattern {
    Str text;
    u8 schemes;
    bool any_host, below;
    Str host, path;
    int port;
} ExtPattern;

enum { SCHEME_HTTP = 1, SCHEME_HTTPS = 2, SCHEME_FILE = 4, SCHEME_WS = 8, SCHEME_WSS = 16 };

typedef VEC(ExtPattern) ExtPatterns;
typedef VEC(Str) ExtNames;

bool pattern_parse(Str s, ExtPattern* out);
bool pattern_fits(const ExtPattern* p, const Url* u);
bool pattern_everywhere(const ExtPattern* p);
bool patterns_fit(const ExtPatterns* l, const Url* u);
bool pattern_covers(const ExtPattern* wide, const ExtPattern* narrow);
bool glob_fits(Str glob, Str s, bool one);

// clang-format off
#define EXT_PERMISSIONS(X)                                                                         \
    X(ACTIVE_TAB, "activeTab") X(ALARMS, "alarms") X(BOOKMARKS, "bookmarks")                       \
    X(CLIP_READ, "clipboardRead") X(CLIP_WRITE, "clipboardWrite") X(MENUS, "contextMenus")         \
    X(COOKIES, "cookies") X(DNR, "declarativeNetRequest")                                          \
    X(DNR_HOSTS, "declarativeNetRequestWithHostAccess")                                            \
    X(DNR_FEEDBACK, "declarativeNetRequestFeedback") X(DOWNLOADS, "downloads")                     \
    X(FAVICON, "favicon") X(FONTS, "fontSettings") X(HISTORY, "history") X(IDLE, "idle")           \
    X(MANAGEMENT, "management") X(NATIVE, "nativeMessaging") X(NOTIFY, "notifications")            \
    X(OFFSCREEN, "offscreen") X(PRIVACY, "privacy") X(SCRIPTING, "scripting") X(SEARCH, "search")  \
    X(SESSIONS, "sessions") X(SIDE_PANEL, "sidePanel") X(STORAGE, "storage") X(TABS, "tabs")       \
    X(TOP_SITES, "topSites") X(UNLIMITED, "unlimitedStorage") X(USER_SCRIPTS, "userScripts")       \
    X(WEB_NAV, "webNavigation") X(WEB_REQUEST, "webRequest")                                       \
    X(WEB_BLOCKING, "webRequestBlocking") X(WEB_AUTH, "webRequestAuthProvider")
// clang-format on
#define X(id, name) EP_##id,

typedef enum { EXT_PERMISSIONS(X) EP__N } ExtPerm;

#undef X
#define EPB(id) EPB_OF(EP_##id)
#define EPB_OF(p) (1ull << (p))

ExtPerm perm_named(Str name);
const char* perm_name(ExtPerm p);

typedef enum { RUN_START, RUN_END, RUN_IDLE } ExtRunAt;

typedef struct ExtScript {
    Str id;
    ExtPatterns matches, excludes;
    ExtNames globs, not_globs, js, css;
    u8 run_at;
    bool all_frames, about_blank, main_world, user_css, code;
} ExtScript;

typedef struct ExtCommand {
    Str name, key, about;
} ExtCommand;

typedef struct ExtRuleset {
    Str id, path;
    bool on;
} ExtRuleset;

typedef struct ExtShare {
    ExtNames files;
    ExtPatterns matches;
} ExtShare;

typedef struct ExtManifest {
    Arena a;
    Str text;
    const Json* json;
    int version;
    Str name, number, about, home;
    u64 perms, optional;
    ExtNames unknown;
    ExtPatterns hosts, optional_hosts;
    VEC(ExtScript) scripts;
    VEC(ExtCommand) commands;
    VEC(ExtRuleset) rulesets;
    VEC(ExtShare) shares;
    Str worker, back_page;
    bool module, has_back;
    ExtNames back_scripts;
    bool action;
    Str popup, title;
    const Json *icons, *action_icons;
    Str options;
    Str csp, sandbox_csp;
    ExtNames sandboxed;
    Map messages;
} ExtManifest;

bool manifest_read(const ExtPack* p, const char* id, ExtManifest* m, const char** why);
void manifest_free(ExtManifest* m);
void script_read(Arena* a, const Json* j, ExtScript* out);
void script_free(ExtScript* s);
void names_read(const Json* list, ExtNames* out);
void patterns_read(const Json* list, ExtPatterns* out);
void manifest_message(const Map* messages, Str name, const Str* args, int nargs, Buf* out);
Str manifest_icon(const Json* icons, int size);
Str rooted(Str path);

// clang-format off
#define EXT_KINDS(X)                                                                               \
    X(MAIN, "main_frame") X(SUB, "sub_frame") X(STYLE, "stylesheet") X(SCRIPT, "script")           \
    X(IMAGE, "image") X(FONT, "font") X(OBJECT, "object") X(XHR, "xmlhttprequest") X(PING, "ping") \
    X(CSP, "csp_report") X(MEDIA, "media") X(SOCKET, "websocket") X(TRANSPORT, "webtransport")     \
    X(BUNDLE, "webbundle") X(OTHER, "other")
// clang-format on
#define X(id, name) KIND_##id,

typedef enum { EXT_KINDS(X) KIND__N } ExtKind;

#undef X
extern const char* const kind_names[KIND__N + 1];

typedef enum {
    ACT_NONE,
    ACT_REDIRECT,
    ACT_UPGRADE,
    ACT_BLOCK,
    ACT_ALLOW_ALL,
    ACT_ALLOW,
    ACT_HEADERS
} RuleAction;

typedef struct Rules Rules;

typedef struct RuleAsk {
    Buf url, lower;
    size_t host, host_end;
    u32 kind, method;
    bool third, by_page;
    int tab;
    VEC(u32) words;
    u64 pairs[16];
    VEC(u64) to, from;
} RuleAsk;

typedef struct RuleHit {
    RuleAction action;
    u32 id;
    u64 rank;
    Str what;
    Str regex;
} RuleHit;

typedef struct RuleHits {
    RuleHit best;
    VEC(RuleHit) headers;
} RuleHits;

Rules* rules_compile(Str json, bool strict, Buf* why);
Rules* rules_load(Buf* bytes);
Str rules_bytes(const Rules* r);
void rules_free(Rules* r);
int rules_count(const Rules* r);
void rules_disable(Rules* r, const u32* ids, size_t n);
void ask_start(RuleAsk* q, const Url* u, Str from_host, u32 kind, Str method, bool third, int tab);
void ask_free(RuleAsk* q);
void rules_ask(Rules* r, const RuleAsk* q, RuleHits* out);
bool rules_redirect(const RuleHit* h, const Url* u, Str files, Buf* to);
bool rules_regex_ok(Str regex, bool any_case);

typedef enum {
    WIRE_CALL,
    WIRE_LISTEN,
    WIRE_UNLISTEN,
    WIRE_ANSWER,
    WIRE_READY,
    WIRE_GONE,
    WIRE_REPLY,
    WIRE_FAIL,
    WIRE_EVENT,
    WIRE_KILL,
    WIRE_SAY,
    WIRE_HANGUP
} WireKind;

typedef struct ExtWire {
    u32 ctx;
    u8 kind;
    u32 only;
    u64 n;
    Str name, body;
} ExtWire;

/**
 * Number a port.
 * @param ctx (u32) that opens it
 * @param i (u32) counts the ports of this context
 * @return (u64)
 */
static inline u64 port_number(u32 ctx, u32 i) { return (u64)ctx << 20 | (i & 0xFFFFF); }

ExtWire* wire_new(WireKind kind, u32 ctx, u64 n, Str name, Str body);

typedef struct ExtShared {
    atomic_int refs;
    atomic_bool gone;
    _Atomic u64 perms;
    char id[33];
    ExtManifest m;
} ExtShared;

ExtShared* shared_ref(ExtShared* s);
void shared_unref(ExtShared* s);

typedef enum { CTX_SCRIPT = 1, CTX_PAGE = 2, CTX_WORKER = 4 } CtxKind;

typedef struct ExtCtx ExtCtx;

u32 ctx_id(const ExtCtx* c);
ExtCtx* ctx_new(Web* w, ExtShared* sh, u32 id, CtxKind kind, Str base);
void ctx_close(ExtCtx* c);
void ctx_end(void);
void ctx_wire(Web* w, void* wire);
bool ctx_ask(u32 ctx, u32 listener, Str args, Buf* result);
void ctx_run(Web* w, ExtCtx* c, u64 n, Str code, Str url, bool function, Str args);

typedef struct CtxHost {
    void (*up)(ExtWire* m);
    int (*windows)(const char* id, Str type, Web** out, int cap);
} CtxHost;

void ctx_host(const CtxHost* h);

typedef enum { AREA_LOCAL, AREA_SYNC, AREA_SESSION, AREA__N } ExtAreaKind;

typedef struct ExtArea {
    Map vals;
    size_t bytes;
    bool loaded, changed;
    bool open;
} ExtArea;

typedef struct ExtFace {
    int tab;
    char *badge, *title, *popup;
    Surface* icon;
    Color back, text;
    bool has_back, has_text;
    int on;
    int hits;
} ExtFace;

typedef struct ExtMenu {
    char *id, *parent, *title;
    u32 contexts;
    u8 type;
    bool checked, off, hidden;
    char* patterns;
    ExtPatterns pages, targets;
    bool has_pages, has_targets;
} ExtMenu;

typedef struct ExtAlarm {
    char* name;
    f64 at, every;
} ExtAlarm;

typedef struct ExtAdded {
    Arena a;
    Str json;
    ExtScript s;
    bool lasting;
} ExtAdded;

typedef struct ExtRuleFile {
    Rules* r;
    bool on;
    VEC(u32) off;
} ExtRuleFile;

typedef struct ExtOwnRules {
    char* json;
    Rules* r;
} ExtOwnRules;

typedef struct ExtBack {
    Page* page;
    u32 ctx;
    u32 call;
    bool ready;
    bool failed;
    f64 used;
    void* host;
    VEC(ExtWire*) queue;
} ExtBack;

typedef struct ExtVisit {
    int tab;
    char* host;
} ExtVisit;

typedef struct ExtApp {
    char *name, *program;
    bool yes;
    bool passing;
} ExtApp;

typedef struct Ext {
    char id[33];
    ExtPack* pack;
    ExtShared* sh;
    ExtManifest* m;
    char* path;
    bool on, proven, changed;
    bool only;
    VEC(char*) sites;
    u64 granted;
    VEC(char*) extras;
    ExtPatterns hosts;
    f64 when;
    char* last;
    Map wants;
    ExtArea area[AREA__N];
    f64 save_due;
    VEC(ExtRuleFile) rules;
    ExtOwnRules dynamic, session;
    VEC(ExtAdded*) added;
    bool counts;
    VEC(ExtFace) faces;
    VEC(ExtMenu*) menus;
    VEC(ExtAlarm) alarms;
    VEC(ExtVisit) visits;
    Map files, sheets;
    ExtBack back, offscreen;
    Surface* icon;
    bool icon_sought;
    f32 pop_w, pop_h;
    bool boots;
    VEC(ExtApp) apps;
    char* note;
} Ext;

typedef VEC(Ext*) Exts;
typedef VEC(char*) ExtLines;

extern Exts exts;

void ext_load_all(void);
Ext* ext_find(Str id);
void ext_save(Ext* e);
f64 ext_save_pump(f64 now);
void ext_free_all(void);
void ext_drop(Ext* e);
bool ext_has(const Ext* e, ExtPerm p);
bool ext_allowed(const Ext* e, Str top_url);
bool ext_may(const Ext* e, const Url* u);
void ext_hosts_changed(Ext* e);
Str ext_file(Ext* e, Str path);

typedef struct ExtDraft {
    ExtPack* pack;
    ExtShared* sh;
    char id[33];
    bool proven;
} ExtDraft;

ExtDraft* draft_open(const char* path, const char** why);
void draft_free(ExtDraft* d);
Ext* draft_install(ExtDraft* d, const char** why);
void ext_remove(Ext* e);
void ext_switch(Ext* e, bool on);
bool ext_reload(Ext* e, const char** why);

ExtArea* ext_area(Ext* e, ExtAreaKind k);
void area_put(ExtArea* a, Str key, Str json);
void ext_rules_ready(Ext* e);
const char* ext_own_rules(Ext* e, ExtOwnRules* o, Str json, Buf* why);

typedef struct ExtListener {
    Arena a;
    u32 n;
    Str event;
    Str rest;
    ExtPatterns urls;
    u32 kinds;
    int tab;
    bool blocking, headers, body;
    bool filtered;
} ExtListener;

typedef enum { ROLE_SCRIPT, ROLE_TAB, ROLE_POPUP, ROLE_BACK, ROLE_OFFSCREEN, ROLE_WORKER } ExtRole;

typedef struct ExtDoc {
    Page* p;
    bool far, blank, failed;
    int frame, parent;
    u32 id;
    u32 page, doc;
    Str url;
    Str counts;
} ExtDoc;

typedef VEC(ExtDoc) ExtDocs;

typedef struct ExtPeer {
    u32 id;
    Ext* e;
    u8 role;
    u32 page, doc;
    bool far;
    int tab;
    ExtCtx* ctx;
    WebInbox* in;
    VEC(ExtListener*) listeners;
} ExtPeer;

typedef VEC(ExtPeer*) ExtPeers;

extern ExtPeers peers;

ExtPeer* peer_find(u32 id);
Page* peer_page(const ExtPeer* p);
bool peer_doc(const ExtPeer* p, ExtDoc* out);
void peer_send(ExtPeer* p, ExtWire* m);
ExtListener* peer_listens(const ExtPeer* p, Str event);
bool ext_knows(const Tab* t);
Tab* tab_by_id(int id, Win** w);
int frame_id(Page* p);
Page* page_by_frame(Page* top, int id);
ExtPeer* script_peer(Ext* e, Page* p, bool make);
ExtDoc doc_near(Page* p);
bool doc_open_to(const Ext* e, const ExtDoc* d);
bool script_fits(const ExtScript* s, const ExtDoc* d, const Url* u);
void peer_end(ExtPeer* p);
void ext_take(const ExtWire* m);
void ext_nudge(void);
u32 ext_next_ctx(void);
void back_wake(Ext* e);
void ext_page_open(Ext* e, ExtBack* b, Str path);
void ext_back_close(ExtBack* b);
Sheet* ext_sheet(Ext* e, Str path, bool user, Page* p);

typedef struct ExtCall {
    Ext* e;
    ExtPeer* from;
    u32 ctx, n;
    Str name;
    const Json* args;
} ExtCall;

typedef struct ExtGroup ExtGroup;

const Json* call_arg(const ExtCall* c, int i);
void call_done(const ExtCall* c, Str json);
void call_fail(const ExtCall* c, const char* fmt, ...) PRINTF_LIKE(2, 3);
void reply_done(u32 ctx, u32 n, Str json);
void reply_fail(u32 ctx, u32 n, Str why);

typedef enum { GROUP_FIRST, GROUP_RESULTS, GROUP_VALUES } GroupShape;

ExtGroup* group_new(const ExtCall* c, GroupShape shape);
u64 group_ask(ExtGroup* g, u32 ctx, int frame, u32 doc);
void group_close(ExtGroup* g);
void ext_message(ExtPeer* from, const ExtWire* m);
void peer_gone(ExtPeer* p);
bool peer_busy(u32 ctx);
void doc_gone(u32 doc);
u32 question_doc(u64 n);
void ext_fire(Ext* e, Str event, Str args);
void ext_fire_pages(Ext* e, Str event, Str args);
void ext_fire_all(Str event, ExtPerm p, Str args);
void sender_json(const ExtPeer* p, Buf* b);
void json_field(Buf* b, const char* key, Str s);

typedef void ExtApi(ExtCall* c);

typedef struct ExtApiRow {
    const char* name;
    u64 perm;
    bool scripts;
    ExtApi* fn;
} ExtApiRow;

extern const ExtApiRow api_base[], api_store[], api_tabs[], api_script[], api_net[], api_face[];

void tab_json(const Ext* e, const Tab* t, Buf* b);
void tabs_watch(void);
void tabs_watch_end(void);
int win_id(const Win* w);
void ext_visit(Ext* e, Tab* t);
bool ext_sees(const Ext* e, const Tab* t);
void ext_tab_gone(int tab);
bool ext_url(const Ext* e, Str url, Buf* out);

void nav_phase(const ExtDoc* d, DocPhase phase, Str url);
void ext_docs(Page* top, ExtDocs* out);
void script_doc_gone(u32 doc);
void script_ext_gone(const Ext* e);

f64 alarms_run(f64 now);
void ext_open_options(Ext* e);
Ext* ext_asking(u64* perms, ExtPatterns* hosts);
u32 ext_ask_number(void);
void ext_ask_gone(int tab);
void ext_answer(bool yes);

struct NativeApp;
extern const ExtApiRow api_native[];
void native_connect(ExtCall* c, u64 port);
bool native_wire(const ExtPeer* p, const ExtWire* m);
bool native_talks(u32 ctx);
void native_peer_gone(u32 ctx);
f64 native_pump(void);
void native_end(void);
Ext* native_asking(const struct NativeApp** prog, u32* number);
void native_answer(bool yes);
void native_ask_gone(int tab);
void native_allow(Ext* e, Str name, bool yes);
void apps_free(Ext* e);

void net_start(void);
Ext* ext_behind(Str host, bool* disguised);
void ext_disguise(Ext* e, Str top_url, char out[33]);
void ext_real_url(Str url, Buf* out);
bool ext_refuses(void* ud, Page* p, Str url, Str dest);
bool ext_no_connect(void* ud, Page* p, Str url);
void net_page_started(Page* p);
void net_page_left(u32 page);
void net_end(void);

void ext_words(u64 perms, const ExtPatterns* hosts, ExtLines* out);
void ext_page_pump(void);
void ext_page_end(void);

const char* ext_system(void);
Str ext_command_keys(const ExtCommand* k);
void ext_button_run(Win* w, Ext* e);
bool ext_command_at(Win* w, int i, Str* title, Str* by, Str* keys);
void ext_command_run(Win* w, int i);
f64 ext_popup_pump(f64 now);
void ext_site_set(Ext* e, Str host, bool on);

ExtFace* ext_face(Ext* e, int tab, bool make);
void ext_faces_reset(int tab);
bool ext_enabled(Ext* e, int tab);
Str ext_title(Ext* e, int tab);
Str ext_popup(Ext* e, int tab);
const Surface* ext_icon(Ext* e, int tab);
Surface* ext_picture(const ExtPack* pack, const ExtManifest* m);
int ext_menu_items(Win* w, Ext* only, MenuItem* out, int cap);
bool ext_menu_run(Win* w, int item);

void ext_start(Ext* e);
void ext_stop(Ext* e);
void ext_changed(void);

#endif
