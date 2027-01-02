#ifndef WEB_H
#define WEB_H
#include "js.h"
#include "paint.h"
#include "net.h"
#include "image.h"
#include "livemedia.h"
struct Page;
struct Browser;

typedef struct Web Web;

Web* web_new(struct Page* p, JSRuntime* rt);

void web_free(Web* w);

void web_window_left(Web* old);

bool web_url_secure(Str url);

bool web_can_rest(Web* w);

void web_rest(Web* w, bool on);

bool web_missed(const Web* w);

void web_window_reuse(Web* w);
bool web_window_fits(Web* w);

typedef void (*WebHighlightFn)(void* ud, Str name, Node* from, u32 from_offset, Node* to,
                               u32 to_offset);
void web_highlights_each(Web* w, WebHighlightFn add, void* ud);

void web_document_gone(JSRuntime* rt, Document* d);

JSCloned* web_state_write(Web* w, JSValue v);

JSValue web_state_read(Web* w, JSCloned* c);

Web* web_world(Web* w, const void* key, bool eval);

void web_tool_run(Web* w, void (*fn)(Web* w, JSContext* cx, void* ud), void* ud);

typedef struct WebHeard {
    Str type;
    bool capture, passive, once;
    JSValue fn;
} WebHeard;

void web_each_listener(JSValue v, void (*fn)(void* ud, const WebHeard* h), void* ud);

typedef enum {
    SOCKET_NEW,
    SOCKET_OPEN,
    SOCKET_SENT,
    SOCKET_GOT,
    SOCKET_FAILED,
    SOCKET_OVER
} WebSocketPhase;

typedef struct WebSocketNews {
    u32 id;
    WebSocketPhase what;
    Str text, more;
    bool binary, session;
} WebSocketNews;

typedef struct WebWatch {
    void* ud;
    void (*console)(void* ud, Web* w, const char* kind, int argc, const JSValue* argv, Str text);
    void (*thrown)(void* ud, Web* w, JSValue err, Str text, Str file, int line, int col);
    void (*socket)(void* ud, Web* w, const WebSocketNews* n);
    void (*kept)(void* ud, struct Page* p);
    void (*asks)(void* ud, Web* w, struct Page* p, Str url, int line);
} WebWatch;

extern const WebWatch* web_watch;

void web_storage_key(Web* w, Buf* out);

bool web_look_area(Web* w, bool session, void (*fn)(void* ud, Str key, Str value), void* ud);

bool web_change_area(Web* w, bool session, Str key, const Str* value);
void web_clear_area(Web* w, bool session);

typedef struct WebDbPart {
    Str name, store, index, path;
    u64 version, count;
    bool counts, unique, multi;
} WebDbPart;

void web_look_dbs(Web* w, const Str* name, void (*fn)(void* ud, const WebDbPart* p), void* ud);

typedef struct WebDbRow {
    JSValue key, primary, value;
    Str id;
} WebDbRow;

i64 web_look_rows(Web* w, const WebDbPart* of, u64 skip, u32 most,
                  void (*fn)(void* ud, const WebDbRow* r), void* ud);

const char* web_drop_db(Web* w, Str name, const Str* store, const Str* id);

typedef struct WebCacheRow {
    Str cache, method, url;
    const Headers* headers;
    u64 id, size;
    int status;
} WebCacheRow;

void web_look_caches(Web* w, const Str* name, u64 skip, u32 most,
                     void (*fn)(void* ud, const WebCacheRow* r), void* ud);
bool web_look_cached(Web* w, Str cache, u64 id, Buf* body);
bool web_drop_cached(Web* w, Str cache, const u64* id);

typedef struct WebSwRow {
    u64 id;
    Str scope, url;
    const char *installing, *waiting, *active;
    bool runs, fetches;
} WebSwRow;

typedef enum { WEB_SW_UPDATE, WEB_SW_REMOVE, WEB_SW_STOP, WEB_SW_SKIP } WebSwWish;

void web_look_workers(Web* w, void (*fn)(void* ud, const WebSwRow* r), void* ud);
bool web_change_worker(Web* w, u64 id, WebSwWish what);

bool web_in_world(JSRuntime* rt);

typedef struct WebInbox WebInbox;

WebInbox* web_inbox(Web* w);
WebInbox* web_inbox_ref(WebInbox* in);
void web_inbox_unref(WebInbox* in);

void web_inbox_post(WebInbox* in, u32 tag, void (*run)(Web* w, void* data),
                    void (*drop)(void* data), void* data);

typedef struct WebWorkerHooks {
    void* (*begin)(Web* w, Str name, Str url);
    void (*ran)(void* host);
    void (*end)(void* host);
} WebWorkerHooks;

void web_sound_unasked(bool on);
void web_set_worker_hooks(const WebWorkerHooks* h);

JSContext* web_context(Web* w);

JSValue web_wrap_node(Web* w, Node* n);

Node* web_unwrap_node(JSValue v);

Element* web_area_at(Element* img, f32 x, f32 y);

bool web_moving(Web* w);

JSValue web_throw_dom(JSContext* cx, const char* name, const char* fmt, ...) PRINTF_LIKE(3, 4);

typedef struct EventInit {
    bool bubbles, cancelable, composed;
} EventInit;

bool web_dispatch_simple(Web* w, Node* target, Str type, EventInit i);

typedef struct MouseInfo {
    f32 x, y, page_x, page_y, screen_x, screen_y, dx, dy;
    int button, buttons, detail;
    bool ctrl, shift, alt, meta;
    Node* related;
    f32 wheel_x, wheel_y;
} MouseInfo;

enum { MOUSE_DRAG_HELD = -1, MOUSE_DRAG_ENTERS = -2 };

bool web_fullscreen_escape(Web* w);

void web_pads_look(Web* w);

void web_pointer_lock_event(Web* w, bool ok);

bool web_dispatch_mouse(Web* w, Node* target, Str type, const MouseInfo* m);

enum { TOUCH_START, TOUCH_MOVE, TOUCH_END, TOUCH_CANCEL, TOUCH_MAX = 10 };

typedef struct TouchPoint {
    int id;
    f32 x, y, page_x, page_y, screen_x, screen_y;
    Node* target;
} TouchPoint;

typedef struct TouchInfo {
    int phase, n, changed;
    TouchPoint p[TOUCH_MAX];
    bool ctrl, shift, alt, meta;
} TouchInfo;

bool web_dispatch_touch(Web* w, Node* target, Str type, const TouchInfo* t);

typedef struct KeyInfo {
    Str key, code;
    int keycode;
    bool ctrl, shift, alt, meta, repeat, composing;
} KeyInfo;

bool web_dispatch_key(Web* w, Node* target, Str type, const KeyInfo* k);

bool web_dispatch_input(Web* w, Node* target, Str type, Str data, Str input_type);

bool web_dispatch_error(Web* w, JSValue err);

bool web_dispatch_custom(Web* w, Node* target, Str iface, Str type, EventInit i, JSValue props);

typedef struct WebResource {
    Str url, content_type, content_encoding, protocol;
    const char* initiator;
    f64 start, headers, end;
    u64 encoded, decoded;
    int status;
    bool hidden, blocking, cached;
} WebResource;

void web_note_resource(Web* w, const WebResource* r);

void web_note_navigation(Web* w, const WebResource* r, int type, int redirects);

void web_note_paint(Web* w, bool contentful);

void web_run_script(Web* w, Str src, Str url, int line, Element* current);

void web_mute_errors(Web* w, Str url, bool on);

void web_run_module(Web* w, Str src, Str url, Element* script);

void web_script_unstarted(Web* w, Element* script);

void web_microtasks(Web* w);

f64 web_next_timer(Web* w);

bool web_run_timers(Web* w, f64 now);

bool web_run_animation_frames(Web* w, f64 now);
void web_present_canvases(Web* w);
void web_settle_canvases(Web* w);

bool web_wants_frame(Web* w);

f64 web_time_origin(Web* w);

void web_media_update(Web* w);

void web_animations_tick(Web* w);

void web_animation_event(Web* w, const AnimEvent* ev);

JSValue web_animation_js(Web* w, StyleAnim* a);

void web_fonts_tick(Web* w);

void web_run_observers(Web* w);

enum { NAVIGATE_PUSH, NAVIGATE_REPLACE, NAVIGATE_TRAVERSE, NAVIGATE_RELOAD };

typedef struct Navigate {
    u8 type;
    Str url;
    bool same_doc, hash, user, can_cancel, can_intercept;
    bool scrolls;
    bool is_state;
    Element* source;
    Web* from;
    Str download;
    int place;
    JSCloned* classic;
    JSCloned* api;
} Navigate;

bool web_navigate(Web* w, Navigate* n);
void navigate_free(Navigate* n);

typedef struct PageSwap {
    u8 type;
    bool same_origin;
    Str url, key, id;
    bool transition;
    Str types;
} PageSwap;

bool web_page_swap(Web* w, const PageSwap* s);
void web_page_left(Web* w);
void web_page_reveal(Web* w, bool transition, Str types);
void web_navigation_stop(Web* w);
void web_navigation_gone(Web* w);
void web_traversal_over(Web* w);
void web_navigated(Web* w, int type);
void web_transition_taken(Web* w, Str wrong);
void web_transition_over(Web* w, Str wrong);

bool web_observers_waiting(Web* w);

void web_set_form_owner(Web* w, Element* control, Element* form);

enum { WEB_SESSION_MARK = '|' };

void web_session_end(JSRuntime* rt, struct Page* top);

void web_session_move(JSRuntime* rt, struct Page* from, struct Page* to);

void web_keep_site(JSRuntime* rt, Str profile_dir, Str host);

void web_clear_site_data(JSRuntime* rt, Net* net);

u64 web_site_data(JSRuntime* rt, Net* net, Str site, bool drop);

u64 web_site_size(Str profile, u32 serial, Str site);
bool web_blob_url_mine(Web* w, Str url);

void web_blob_url(Web* w, Buf* take, Str type, Buf* url);

void web_browser_over(u32 serial);

JSRuntime* web_rt_use(JSRuntime* rt);

void web_set_import_map(Web* w, Str json);
bool web_trusted_script(Web* w, Element* e, Buf* text);
bool web_trusted_url(Web* w, Str code, Buf* out);
void web_report_violation(Web* w, JSValue event);

typedef enum {
    PERM_LOCATION,
    PERM_NOTIFY,
    PERM_CAMERA,
    PERM_MICROPHONE,
    PERM_CLIPBOARD,
    PERM_STORAGE,
    PERM_POPUPS,
    PERM_SOUND,
    PERM_DOWNLOADS,
    PERM_SCREEN,
    PERM_DIRECT,
    PERM_PUSH,
    PERM_DEVICES,
    PERM_PROGRAMS,
    PERM__N
} Permission;

#define PERM_BIT(p) (1u << (p))

typedef enum { PERM_ASK, PERM_ALLOW, PERM_BLOCK } PermState;

typedef struct GeoFix {
    f64 lat, lon, accuracy, alt, alt_accuracy, heading, speed;
    f64 when;
    int error;
} GeoFix;

typedef struct WebNotice {
    u32 id;
    Str origin, title, body, tag, url;
    bool silent, renotify, stay;
    const Surface* icon;
} WebNotice;

typedef enum { NOTICE_SHOWN, NOTICE_FAILED, NOTICE_CLICKED, NOTICE_CLOSED } NoticeEvent;

enum { CAPTURE_MODES = 32 };

typedef enum { FACING_UNKNOWN, FACING_USER, FACING_ENVIRONMENT } CaptureFacing;

typedef struct CaptureDevice {
    char id[80], label[80];
    bool camera, output;
    u8 channels;
    u8 facing;
    int n_modes;
    LiveFit modes[CAPTURE_MODES];
} CaptureDevice;

typedef struct CaptureWish {
    Permission what;
    char device[80];
    int w, h;
    f64 fps;
    bool raw;
    bool self;
    bool computer;
} CaptureWish;

struct LiveSource;

void web_answered(Web* w, u32 ticket, u32 granted);

void web_permissions_changed(Web* w);

void web_located(Web* w, const GeoFix* f);
void web_noticed(Web* w, u32 id, NoticeEvent e);
bool web_has_notice(const Web* w, u32 id);

void web_stop_capture(Web* w, u32 what);
bool web_in_call(const Web* w);

void web_inline_handler_changed(Web* w, Element* e, Str attr, Str code);

bool web_sw_busy(struct Browser* b);

bool web_sw_turn(struct Browser* b);

f64 web_sw_wake(struct Browser* b);

void web_sw_end(struct Browser* b);

void web_sw_start(struct Browser* b);

void web_sw_permits(struct Browser* b);
void web_sw_more(struct Browser* b);

NetRequest* web_sw_ask(Web* w, const NetFetch* f, const NetCallbacks* cb);

NetRequest* web_sw_go(struct Page* p, const NetFetch* f, int how, Str id, const NetCallbacks* cb);

void web_sw_landed(Web* w, Str id, Web* around, bool past_caches);

bool web_sw_noticed(struct Browser* b, u32 id, NoticeEvent e);

void web_client_id(char out[40]);

typedef struct WebDbFiles {
    bool (*read)(Str origin, Str id, Buf* out);
    void (*write)(Str origin, Str id, u64 at, Str bytes);
    void (*drop)(Str origin, Str id);
    void (*list)(Str origin, Buf* out);
    void (*before_thread)(Str origin);
} WebDbFiles;

void web_storage_flush(Web* w);

typedef struct WebSwFiles {
    void (*list)(Buf* out);
    void (*read)(Str key, Str scope, Buf* out);
    void (*write)(Str key, Str scope, Str bytes);
} WebSwFiles;

void web_sw_elsewhere(const WebSwFiles* f);

typedef struct WebSwFile {
    Str key, scope;
    bool serves;
} WebSwFile;

bool web_sw_read(Str bytes, WebSwFile* out);
size_t web_sw_head(Str bytes);
bool web_sw_path(Str dir, Str key, Str scope, Buf* path);
bool web_sw_write(const char* path, Str bytes);
void web_sw_files(Str dir, void (*each)(void* ud, Str head), void* ud);

typedef struct WebCacheFiles {
    void (*scan)(Str key, Buf* out);
    bool (*read)(Str key, u64 id, Buf* out);
    bool (*may)(Str key);
    bool (*write)(Str key, u64 id, Str bytes);
} WebCacheFiles;

void web_cache_elsewhere(const WebCacheFiles* f);

bool web_cache_heads(Str dir, Str key, Buf* out);
bool web_cache_file(Str dir, Str key, u64 id, Buf* out);
bool web_cache_may(Str dir, Str key);
bool web_cache_put(Str dir, Str key, u64 id, Str bytes);

NetRequest* web_sw_answer(struct Browser* b, Str key, const NetFetch* f, int how, Str client,
                          const NetCallbacks* cb);
extern const char web_sw_no_answer[];

void web_sw_shadow(struct Browser* b, Str key, Str scope, Str bytes);
void web_sw_pushed(struct Browser* b, Str key, Str scope, bool has, Str data);

void web_use_webgpu(bool on);
void web_use_quota(f64 bytes);
bool web_uses_webgpu(void);
void web_set_driven(bool on);
bool web_driven(void);
void web_sealed(void);
bool web_is_sealed(void);

void web_idb_elsewhere(const WebDbFiles* f);

bool web_idb_path(Str dir, Str origin, Str id, Buf* path);

bool web_idb_is_of(Str bytes, Str origin);

void web_idb_ids(Str origin, Buf* out);

size_t web_idb_head(Str bytes);

typedef struct WebPosted {
    struct Page* from;
    Str origin, want;
    Str bytes;
} WebPosted;

typedef struct WebWires {
    void* ud;
    void (*post)(void* ud, struct Page* to, struct Page* from, Str origin, Str want, Str bytes);
    void (*port)(void* ud, u64 id, Str bytes, bool over);
} WebWires;

void web_fullscreen_frame(Web* w, Element* e, bool on);
void web_wires_use(const WebWires* w, Net* net);
void web_posted(Web* to, const WebPosted* m);
void web_port_got(u64 id, Str bytes, bool over);
void web_wires_turn(void);
size_t web_wires_in(Str bytes, u64* out, size_t max);
#endif
