#ifndef DEV_H
#define DEV_H
#include "import.h"
#include <stdarg.h>
#include "jsdebug.h"
#include "spaces.h"
#include "window_priv.h"

void dev_watch(Browser* b, Page* p, DocPhase phase, u32 doc, Str url);
void dev_tap(Browser* b, NetTap* q);
void dev_frame_is(void* ud, Page* p, FrameChange what);
void dev_nav_over(Page* p, bool saved);
bool dev_choose(Page* p, Element* input);
void dev_drags_look(const Tab* t);
void dev_log(Tab* t, int level, Str text, Str file, int line);
bool dev_dialog(Tab* t, int kind, Str msg, Str deflt, Buf* out, int* answer);
void dev_tab_gone(Tab* t);
bool dev_size(const Tab* t, int* w, int* h, f32* dpr);
void dev_fit(const Tab* t, Rect* area);
f32 dev_scale(const Tab* t);
void dev_slow(const Page* p);
f64 dev_pump(f64 now);
void dev_end(void);
bool dev_can(const Tab* t);
bool dev_holds(const Tab* t);
bool dev_drives(const Tab* t);
void dev_tab_new(Tab* t);

typedef enum { SAVES_USUAL, SAVES_NONE, SAVES_THERE, SAVES_NAMED } DevSaves;

char* dev_guid(void);
void dev_download(Download* d);
bool dev_download_refused(const Tab* t, Str url, Str name);
bool dev_wanted(const Page* p);
bool dev_waits(void);
bool dev_stands(const Tab* t);
f64 dev_wait_pump(f64 now);
void dev_start(void);
void dev_browser_gone(Browser* b);
void dev_bury(void);
bool dev_give_up(void);

bool dev_serve(int port);
void dev_serve_stop(void);
bool dev_serving(void);
bool dev_address(Buf* out);
void dev_say_connected(void);
void dev_offer(Win* w);
extern const char* dev_option;
void dev_serve_pump(void);

typedef enum {
    INSPECT_ELEMENTS,
    INSPECT_CONSOLE,
    INSPECT_SOURCES,
    INSPECT_NETWORK,
    INSPECT_SPEED,
    INSPECT_STORAGE,
    INSPECT_DEVICE,
    INSPECT__N
} InspectPane;

void inspect_open(Win* w, int pane);
void inspect_close(Win* w);
void inspect_gone(int tab);
void inspect_bury(void);
void inspect_fit(Win* w, Geom* g);
void inspect_layout(Win* w, Geom* g);
Rect inspect_rect(const Win* w, int i);
int inspect_hit(const Win* w, f32 x, f32 y);
f32 inspect_x(const Win* w, f32 x);
void inspect_name(const Win* w, int i, Buf* b);
void inspect_paint(Win* w, Canvas* c, const Theme* t, f64 now);
void inspect_frame(Win* w);
void inspect_press(Win* w, int i, f32 x, f32 y, int clicks);
bool inspect_typing(int i);
int inspect_edge(const Win* w, HitId h);
void inspect_move(Win* w, f32 x, f32 y);
bool inspect_drag(Win* w, f32 x, f32 y);
bool inspect_wheel(Win* w, f32 x, f32 y, f32 dx, f32 dy);
bool inspect_key(Win* w, const KeyInfo* k, bool dn);
bool inspect_edit(Win* w, Str cmd);
void inspect_menu(Win* w, int i, f32 x, f32 y);
bool inspect_seek(Win* w);
TextField* inspect_field(Win* w);
Rect inspect_field_box(const Win* w);
void inspect_typed(Win* w);

typedef enum {
    DEV_PAGE    = 1,
    DEV_RUNTIME = 2,
    DEV_NETWORK = 4,
    DEV_DOM     = 8,
    DEV_CSS     = 16,
    DEV_LOG     = 32,
    DEV_DEBUG   = 64,
    DEV_LIFE    = 128,
    DEV_AXES    = 256,
    DEV_STORE   = 512
} DevDomain;

typedef struct DevClient DevClient;
typedef VEC(Tab*) DevTabs;

typedef enum { DEV_BROWSER, DEV_TAB, DEV_TARGET } DevKind;

typedef struct DevBoot {
    int id;
    char *source, *world;
} DevBoot;

typedef struct DevSession {
    int serial;
    u32 bit;
    char id[33];
    DevClient* client;
    DevKind kind;
    int tab;
    u32 on;
    bool discover, attach;
    const char* filter;
    bool halt;
    VEC(DevBoot) boots;
    VEC(char*) bindings;
    VEC(char*) sticky;
    int main;
    VEC(char*) intercept;
    char* headers;
    bool auths;
    bool fresh;
    bool slow;
    bool records;
    VEC(char*) blocked;
    bool mute;
    bool chooses;
    bool drags, dragging;
} DevSession;

struct DevClient {
    int serial;
    void (*send)(void* ud, Str json);
    void* ud;
    bool ours;
    bool own_certs;
    VEC(DevSession*) sessions;
    bool gone;
};

typedef struct DevCall DevCall;
typedef struct DevMethod DevMethod;

typedef struct DevSide {
    const DevMethod* const* tables;
    void (*tabs)(DevTabs* out);
    Browser* (*browser)(const Tab* t);
    void (*busy)(int more);
    void (*leave)(DevSession* s);
    void (*nobody)(void);
    u64 (*loader)(Page* p, bool begins);
    const char* (*failure)(Page* p);
    void (*nest)(bool (*more)(void));
    void (*stopped)(Tab* t);
    void (*console)(void);
    bool (*elsewhere)(DevCall* c, Str method);
    void (*after)(DevCall* c, Str method);
    void (*enter)(Tab* t);
    bool single;
    void (*goes)(Tab* t, Str url);
    const Str* (*files)(void);
    void (*asks)(Tab* t, Str url, Str who);
    void (*pace)(const DevCall* c);
} DevSide;

extern const DevSide* dev_side;

#define DEV_PG(...)                                                                                \
    do {                                                                                           \
        dev_side->busy(1);                                                                         \
        __VA_ARGS__;                                                                               \
        dev_side->busy(-1);                                                                        \
    } while (0)

DevClient* dev_client(void (*send)(void* ud, Str json), void* ud, DevKind kind, int tab, bool ours);
DevClient* dev_client_on(const DevSide* side, DevClient c, DevKind kind, int tab);
DevSession* dev_session_by(int serial);
void dev_client_free(DevClient* c);
void dev_early(DevSession* s, const Tab* t, int ctx);
void dev_session_end(DevSession* s);
void dev_message(DevClient* c, Str json);
void dev_handle(DevClient* c, Str json);
void dev_answer(DevSession* s, f64 id, Str result, Str error, int code);
void dev_boot_add(DevSession* s, int id, Str source, Str world);
void dev_boots_clear(DevSession* s);
void dev_texts_clear(char*** p, size_t* n);

struct DevCall {
    DevSession* s;
    f64 id;
    const Json* p;
    Str text;
    Str method;
    Tab* t;
    Buf out;
    Buf err;
    int code;
    bool later;
};

struct DevMethod {
    const char* name;
    void (*run)(DevCall* c);
};

extern const DevMethod dev_context_methods[], dev_target_methods[], dev_runtime_methods[],
    dev_page_methods[], dev_frame_methods[], dev_emulate_methods[], dev_input_methods[],
    dev_dom_methods[], dev_css_methods[], dev_net_methods[], dev_debug_methods[],
    dev_overlay_methods[], dev_search_methods[], dev_ax_methods[], dev_undo_methods[],
    dev_look_methods[], dev_marks_methods[], dev_store_methods[], dev_profile_methods[];

void dev_fail(DevCall* c, const char* fmt, ...) PRINTF_LIKE(2, 3);
void dev_reply(int client, int session, f64 id, Str result, Str error);
void dev_put(Buf* b, const char* fmt, ...);
void dev_vput(Buf* b, const char* fmt, va_list ap);
void dev_emit(int tab, u32 domain, const char* method, Str params);
void dev_emit_to(DevSession* s, const char* method, Str params);
#define EACH_SESSION(s)                                                                            \
    for (size_t ci_ = 0; ci_ < dev.clients.n; ci_++)                                               \
        for (size_t si_ = 0; si_ < dev.clients.p[ci_]->sessions.n; si_++)                          \
            for (DevSession* s = dev.clients.p[ci_]->sessions.p[si_]; s; s = NULL)

Tab* dev_tab(int id);
bool dev_may_see(const Tab* t);
void dev_tabs(DevTabs* out);
Tab* dev_tab_of(const Page* p);
bool dev_wants(int tab, u32 domain);
bool dev_theirs(int tab, u32 domain);
void dev_frame_id(const Page* p, Buf* out);
Page* dev_frame(const Tab* t, Str id);
void dev_url(const Page* p, Buf* out);
f64 dev_stamp(void);

typedef struct DevDoc {
    u32 page, doc;
    int tab;
    u64 loader;
    bool seen;
} DevDoc;

DevDoc* dev_doc(Page* p);
u64 dev_next_loader(Page* p, u32 frame);
u64 dev_coming(Page* p, u32 frame);
void dev_phase(Page* p, DocPhase phase, u32 doc, Str url);
void dev_say_going(int tab, Str frame, Str url);
void dev_doc_gone(u32 page, u32 doc);
void dev_put_frame_id(u32 place, u32 frame, Buf* out);

typedef struct DevCtx {
    int id;
    u32 page, doc;
    int tab;
    const char* world;
} DevCtx;

typedef struct DevObject {
    int id, ctx;
    JSRuntime* rt;
    JSValue* root;
    char* group;
} DevObject;

typedef struct Dev {
    VEC(DevClient*) clients;
    VEC(DevSession*) dead;
    VEC(DevDoc) docs;
    VEC(DevCtx) ctxs;
    VEC(DevObject) objects;
    VEC(char*) worlds;
    int serials;
    u32 place;
    u64 loaders;
    bool on;
    int depth;
    bool said;
    const char* unfit;
    bool going;
} Dev;

extern Dev dev;

DevCtx* dev_ctx(Page* p, const char* world);
const char* dev_world(Str name);
Web* dev_ctx_web(const DevCtx* c, Page** p);
void dev_ctx_say(DevSession* s, const DevCtx* c);
void dev_ctx_all(DevSession* s);
void dev_ctx_drop(u32 page, u32 doc);
int dev_hold(int ctx, JSRuntime* rt, JSValue v, Str group);
void dev_release(int ctx, const char* group, int id);
bool dev_held(Str id, int tab, DevCtx** c, JSValue* v);

typedef struct DevShape {
    bool by_value, preview;
    Str group;
} DevShape;

void dev_remote(JSContext* cx, int ctx, JSValue v, const DevShape* how, Buf* out);
void dev_exception(JSContext* cx, int ctx, JSValue err, const DevShape* how, Buf* out);
void dev_wait(DevCall* c, Web* w, int ctx, JSValue promise, const DevShape* how);
JSValue dev_argument(JSContext* cx, int tab, const Json* a);
void dev_runtime_start(Page* p);
void dev_boot_now(Page* p, const DevBoot* b);
void dev_runtime_back(Page* p);
void dev_console_begin(void);

const char* dev_value(JSContext* cx, JSValue v, Buf* out);

void dev_trips_end(const DevSession* s);
void dev_arrived(Page* p);

void dev_say_stopped(Tab* t);
void dev_page_phase(Tab* t, Page* p, DocPhase phase);
void dev_lifecycle(Tab* t, Page* p, const char* name);
void dev_page_gone(DevSession* s);
int dev_dialog_open(void);

int dev_node_id(Node* n);
Node* dev_node(int id);
Node* dev_chosen(const Tab* t);
bool dev_may_open(const Url* u);
void dev_dom_drop(u32 page, u32 doc);
void dev_dom_reset(int tab);
int dev_push_node(DevCall* c, Node* n);
void dev_dom_join(DevSession* s);
Node* dev_node_of(DevCall* c);
JSValue dev_node_js(const DevCtx* c, Node* n);
Str dev_node_label(const Node* n, Buf* b);

void dev_set_attribute(DevCall* c, Node* n, Str name, Str value);
void dev_drop_attribute(DevCall* c, Node* n, Str name);
void dev_set_value(DevCall* c, Node* n, Str value);
Page* dev_laid_out(const Tab* t, Node* n);
Page* dev_page_with(const Tab* t, const Document* d);

typedef struct DevBox {
    Rect content, padding, border, margin;
} DevBox;

bool dev_box(const Tab* t, Node* n, DevBox* out);
Node* dev_node_at(const Tab* t, f32 x, f32 y);

void dev_look_state(void* ud, Element* e, u32 old);
void dev_look_leave(const DevSession* s);

typedef enum { MARK_TRACK, MARK_GAP, MARK_ITEM, MARK_STOP } DevMarkKind;

typedef struct DevMark {
    Rect r;
    int n;
    int kind;
} DevMark;

enum { MARKS_MAX = 1200 };

int dev_marks(const Tab* t, Node* lit, bool stops, DevMark* out, int cap);

void dev_undo_attribute(const DevCall* c, Element* e, Str name);
void dev_undo_value(const DevCall* c, Node* n);
void dev_undo_nodes(const DevCall* c, Node* n);
void dev_undo_came(const DevCall* c, int before);
void dev_undo_style(const DevCall* c, int sheet, Decls* d, Str text);
void dev_undo_leave(const DevSession* s);

char* dev_style_swap(DevCall* c, int sheet, Decls* d, Str text);

typedef struct DevDecl {
    Str name, value, all;
    bool off;
} DevDecl;

bool dev_decl(Str* text, DevDecl* out);

typedef struct DevBlock {
    Decls* d;
    u32 ver;
    u32 sel, sel_to, from, to;
} DevBlock;

typedef struct DevTyped {
    const Decls* d;
    char *text, *meant;
} DevTyped;

typedef struct DevSheet {
    int id, tab;
    u32 page, doc;
    Sheet* s;
    bool ours, read;
    bool printed;
    bool whole;
    u32 version;
    Buf text;
    VEC(u32) lines;
    VEC(DevBlock) blocks;
    VEC(DevTyped) typed;
} DevSheet;

bool dev_source_read(DevSheet* s);
bool dev_source_same(const DevSheet* s);
void dev_source_splice(DevSheet* s, u32 from, u32 to, Str text);

void dev_sheets_look(Page* p);
void dev_sheets_all(Tab* t);
void dev_sheets_say(DevCall* c);
void dev_sheets_drop(u32 page, u32 doc, int tab);
Str dev_sheet_text(DevSheet* s);
DevSheet* dev_sheet_of(DevCall* c, const Json* o);
const DevBlock* dev_block(const Decls* d, DevSheet** sheet);
void dev_put_range(const DevSheet* s, u32 from, u32 to, Buf* out);
void dev_set_styles(DevCall* c);
void dev_set_selector(DevCall* c);
void dev_set_sheet(DevCall* c);
void dev_new_sheet(DevCall* c);
void dev_add_rule(DevCall* c);

void dev_put_style(const Decls* d, Buf* out);
void dev_put_inline(Element* e, Buf* out);
void dev_put_selector(const Decls* d, Buf* out);
void dev_put_rule(const Decls* d, Origin o, Buf* out);

void dev_search_leave(const DevSession* s);

void dev_overlay_frame(Win* w);
Rect dev_overlay_rect(const Win* w);
void dev_overlay_paint(Win* w, Canvas* c, const Theme* t);
bool dev_overlay_covers(const Win* w);
bool dev_overlay_press(Win* w, int button);
bool dev_overlay_key(Win* w, const KeyInfo* k, bool dn);
void dev_overlay_leave(DevSession* s);
void dev_overlay_take(DevCall* c, bool on);
struct DevLit;
void dev_overlay_told(const Tab* t, const struct DevLit* l);

void dev_target_new(Tab* t, bool fresh);
void dev_target_changed(Tab* t);
void dev_target_gone(int tab);
void dev_targets_look(void);
void dev_target_id(DevKind kind, int tab, Buf* out);
void dev_context_id(int context, Buf* out);
App* dev_context_of(DevCall* c);
void dev_contexts_leave(const DevClient* c);
bool dev_waiting(int tab);
bool dev_net_holds(int tab);
void dev_wait_over(int tab);

typedef struct DevDevice {
    const char* name;
    int w, h;
    f32 dpr;
    bool phone;
} DevDevice;

extern const DevDevice dev_devices[];
extern const char dev_phone_agent[], dev_phone_platform[];
extern const char dev_paste_word[];

bool dev_acts_send(int tab, Str* agent, Str* languages);
void dev_acts_leave(const DevSession* s);
const char* dev_net_error(const char* why);
const char* dev_net_failure(Page* p);
void dev_net_drop(int tab);
void dev_net_release(int tab);
u64 dev_far_loader(Tab* t, u32 frame, bool anew);
void dev_net_leave(DevSession* s);
void dev_net_tap(Tab* t, Page* p, NetTap* q);

void dev_net_asker(Tab* t, Str url, Str who);
f64 dev_net_turn(void);
void dev_net_pace(const DevCall* c);
void dev_net_quick(DevSession* s);

void dev_profile_leave(const DevSession* s);
void dev_profile_page(int tab, const Page* p);

void dev_store_changed(int tab);
void dev_store_turn(void);

void dev_debug_off(DevSession* s);
void dev_debug_pump(void);
int dev_debug_stopped(void);
bool dev_debug_busy(void);
void dev_break_unstick(DevSession* s, Str id);
void dev_debug_forget(const JSRuntime* rt);
void dev_debug_leave(void);
#endif
