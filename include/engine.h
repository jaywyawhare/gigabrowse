#ifndef ENGINE_H
#define ENGINE_H
#include "web.h"
typedef struct Browser Browser;
typedef struct Page Page;

typedef struct BrowserConfig {
    const char* profile_dir;
    bool insecure_test_mode;
    bool dark;
    bool get_only;
    bool profile_script;
    bool gpc;
    bool apart;
    int (*waiting)(void);
    int (*stuck)(Page* p, f64 ms);
    const struct NetElsewhere* elsewhere;
    const char* push_service;
} BrowserConfig;

enum { WAITS_NOT, WAITS, WAITS_TO_LEAVE };

enum { STUCK_USUAL, STUCK_GO_ON, STUCK_WAIT, STUCK_STOP };

Browser* browser_new(const BrowserConfig* cfg);
void browser_free(Browser* b);
Net* browser_net(Browser* b);
void browser_use_processes(Browser* b, bool on);
void browser_split_frames(Browser* b, bool on);
void page_join_frames(Page* p, bool on);
bool page_is_far(const Page* p);
bool page_spot(Page* p, Str selector, Rect* out);
void page_settle(Page* p);
void browser_erased(Browser* b, Str site);

typedef struct PagePick {
    u64 under;
    int n;
    Rect at;
    char name[64];
} PagePick;

bool page_pick(Page* p, f32 x, f32 y, int up, PagePick* out, Buf* selector);
bool page_selector(Element* e, Buf* out);
i64 page_process(const Page* p);
int page_frame_processes(const Page* p, i64* out, int max);
Page* page_in_frame(const Page* p, u32 frame);
void page_place_in_tab(const Page* p, f32* x, f32* y);
Page* page_with_keys(Page* p);
struct IpcChannel;
struct IpcProtocol;
extern const struct IpcProtocol renderer_page_protocol;
void renderer_run(struct IpcChannel* c);
void renderer_before(void);
JSRuntime* browser_runtime(Browser* b);
void browser_set_comfort(Browser* b, bool less_motion, bool more_contrast);
void browser_spare(Browser* b, bool on);
void browser_drop_resting(Browser* b);
void browser_mask_anew(Browser* b);

typedef struct ContextInfo {
    f32 x, y;
    Str link, image, selection;
    bool editable;
    Str misspelled;
    Element* video;
    bool table;
} ContextInfo;

typedef struct PageAsk {
    u32 ticket, what;
    Str origin;
    bool clicked;
} PageAsk;

typedef struct SpellSpan {
    u32 a, b;
} SpellSpan;

struct LoginSent;
struct FillSent;
struct AuthnAsk;
struct AuthnSignal;

enum { DIALOG_LEAVE = 3, DIALOG_LOGIN, DIALOG_RESEND, DIALOG_BARE };

struct MediaFrame;

enum { PADS = 4, PAD_BUTTONS = 17, PAD_AXES = 4 };

typedef struct PadState {
    f32 button[PAD_BUTTONS];
    u32 pressed;
    f32 axis[PAD_AXES];
    bool rumbles;
} PadState;

#define TIP_BYTES 1000

typedef enum HostTopic {
    HOST_AX,
    HOST_AX_NEWS,
    HOST_EXT,
    HOST_DEV,
    HOST_EXPORT,
    HOST_KEEP,
    HOST_TRANSLATE,
    HOST_TOPICS
} HostTopic;

typedef struct FormPost {
    Str method, type, body;
} FormPost;

typedef struct PageHost {
    void* ud;
    void (*title)(void* ud, Str title);
    void (*url)(void* ud, Str url);
    void (*favicon)(void* ud, const Surface* s);
    void (*loading)(void* ud, bool loading, f32 progress);
    void (*status)(void* ud, Str text);
    void (*tip)(void* ud, Str text);
    void (*cursor)(void* ud, int css_cursor);
    void (*invalidate)(void* ud);
    void (*video)(void* ud);
    Page* (*open)(void* ud, Str url, Str target, bool foreground);
    void (*close)(void* ud);
    void (*console)(void* ud, int level, Str text, Str file, int line);
    int (*dialog)(void* ud, int kind, Str msg, Str deflt, Buf* out);
    void (*choose_file)(void* ud, Element* input);
    void (*download)(void* ud, Str url, Str name);
    void (*security)(void* ud, int level);
    bool (*clipboard)(void* ud, bool write, Buf* text);
    void (*scale)(void* ud, f32* dpr);
    bool (*internal_page)(void* ud, Str url, Buf* html);
    void (*error_page)(void* ud, Str url, Str err, Buf* html);
    void (*context_menu)(void* ud, const ContextInfo* ci);
    bool (*build_page)(void* ud, Page* p, Document* d, Str url, Str err);
    void (*script_ran)(void* ud, Page* p, Str url);
    void (*download_from)(void* ud, Str url, Str name, Str origin, Str top);
    bool (*block)(void* ud, Str url, Str dest);
    int (*user_sheets)(void* ud, Str url, bool main, struct Sheet** out, int max);
    struct Sheet* (*common_sheet)(void* ud, Str url);
    bool (*follow)(void* ud, Str url);
    bool (*discreet)(void* ud, Str url);
    bool (*storage_access)(void* ud, Str embedded, Str top);
    void (*print)(void* ud, Page* p);
    PermState (*permission)(void* ud, Str origin, Permission what);
    bool (*ask)(void* ud, const PageAsk* a);
    void (*ask_over)(void* ud, u32 ticket);
    void (*popup_refused)(void* ud, Str url);
    void (*locate)(void* ud, bool on);
    bool (*notify)(void* ud, const WebNotice* n);
    void (*notify_close)(void* ud, u32 id);
    int (*devices)(void* ud, CaptureDevice* out, int max);
    void (*capture)(void* ud, u32 what);
    struct LiveSource* (*record)(void* ud, const CaptureWish* wish);
    bool (*attended)(void* ud);
    void (*media)(void* ud);
    void (*pip)(void* ud, Element* e, struct MediaFrame* f);
    void (*protected_media)(void* ud);
    void (*login_sent)(void* ud, const struct LoginSent* s);
    void (*fill_sent)(void* ud, const struct FillSent* s);
    void (*say)(void* ud, Str text);
    void (*spell)(void* ud, u32 ticket, Str text);
    bool (*authn)(void* ud, struct AuthnAsk* a);
    void (*authn_cancel)(void* ud, u32 token);
    void (*authn_signal)(void* ud, const struct AuthnSignal* s);
    bool (*download_answer)(void* ud, struct NetRequest* r, Str got, Str url, Str origin, Str top,
                            const struct FormPost* sent);
    void (*outside)(void* ud, Str by, Str url);
    bool (*pointer_lock)(void* ud, bool on);
    u32 (*pads)(void* ud, struct PadState* out);
    void (*rumble)(void* ud, int pad, f32 strong, f32 weak, u32 ms);
    void (*article)(void* ud, bool is);
    void (*of_renderer)(void* ud, Page* from, HostTopic what, Str bytes, Buf* out);
} PageHost;

PermState page_permission(Page* p, Permission what);
WsReach page_reach(Page* p);
bool page_feature(Page* p, Str feature);
bool page_feature_open(Page* p, Str feature);
bool page_domain_relaxes(const Page* p);
u32 page_request(Page* p, u32 what);
void page_unrequest(Page* p, u32 ticket);
void page_locate(Page* p, bool on);
u32 page_notify(Page* p, WebNotice* n);
void page_notify_close(Page* p, u32 id);
int page_devices(Page* p, CaptureDevice* out, int max);
void page_capture(Page* p, u32 what);
struct LiveSource* page_record(Page* p, const CaptureWish* wish);
bool page_clipboard_read(Page* p, Buf* out);
void page_answer(Page* p, u32 ticket, u32 granted);
void page_permissions_changed(Page* p);
void page_located(Page* p, const GeoFix* f);
void page_noticed(Page* p, u32 id, NoticeEvent e);
void page_stop_capture(Page* p, u32 what);

bool page_spelled(Page* p, u32 ticket, const SpellSpan* bad, size_t n);
void page_spell_again(Page* p);
void page_spell_fix(Page* p, Str word);

typedef struct PageActs {
    Str agent, languages, platform;
    bool print;
    bool no_scripts;
    bool offline;
    bool touch, no_csp;
    bool no_service;
    bool focused;
    bool grounded;
    u8 ground[4];
    bool placed;
    i8 motion, contrast, forced;
    GeoFix fix;
} PageActs;

void page_act(Page* p, const PageActs* a);
void page_refers(Page* p, Str from);
void page_acted(Page* p);
void page_files_pack(const Str* paths, int n, Buf* out);
void page_files_unpack(Page* p, Element* input, Str bytes);
const PageActs* page_acts(const Page* p);

typedef enum {
    DOC_GOING,
    DOC_STARTED,
    DOC_CONTENT,
    DOC_COMPLETE,
    DOC_MOVED,
    DOC_LEFT,
    DOC_BACK
} DocPhase;

typedef enum { FRAME_NEW, FRAME_BLANK, FRAME_GONE } FrameChange;

typedef struct DocumentHooks {
    void* ud;
    void (*phase)(void* ud, Page* p, DocPhase phase, u32 doc, Str url);
    bool (*socket)(void* ud, Page* p, Str url, Str dest);
    bool (*connect)(void* ud, Page* p, Str url);
    bool (*in_use)(void* ud, Page* p);
    bool (*script)(void* ud, Page* p, Str text);
    void (*rules)(void* ud, Page* p, Str url, bool frame, Buf* out);
    void (*frame)(void* ud, Page* p, FrameChange what);
    void (*over)(void* ud, Page* p, bool saved);
} DocumentHooks;

typedef enum { READER_OPEN, READER_LOOK, READER_BACK } ReaderDo;

typedef enum { READER_NONE, READER_WHOLE, READER_PART } ReaderGot;

ReaderGot page_reader(Page* p, Page* under, ReaderDo what, Str look);

typedef struct RendererHost {
    DocumentHooks hooks;
    void (*script_ran)(Page* p, Str url);
    void (*stand_in)(Page* p, Str url, Str name);
    f64 (*pump)(f64 now);
    ReaderGot (*reader)(Page* p, Page* under, ReaderDo what, Str look);
    bool (*reader_build)(Page* p, Document* d);
    bool (*reader_follow)(Page* p, Str url, Buf* go);
    void (*gone)(Page* p);
    void (*called)(Page* p, HostTopic what, Str bytes, Buf* out);
    void (*turned)(Page* p);
    bool (*choose)(Page* p, Element* input);
} RendererHost;

void renderer_host(const RendererHost* h);
bool page_host_call(Page* p, HostTopic what, Str bytes, bool acted, Buf* out);
bool page_host_wait(Page* p, HostTopic what, Str bytes, bool acted, int ms, Buf* out);
bool page_host_ask(Page* p, HostTopic what, Str bytes, Buf* out);
void renderer_nest(HostTopic what, bool (*more)(void));
u32 page_asking_frame(void);
bool page_host_speaks_for(const Page* p, Str url);
void page_rules(Page* p, Str url, Buf* out);
void page_article(Page* p, bool is);
void page_stand_in(Page* p, Str url, Str name);

void browser_set_document_hooks(Browser* b, const DocumentHooks* h);

typedef struct ServiceHooks {
    void* ud;
    bool (*block)(void* ud, Str top, Str url, Str dest);
    bool (*discreet)(void* ud, Str top);
    PermState (*permission)(void* ud, Str origin, Permission what);
    bool (*notify)(void* ud, const WebNotice* n);
    void (*unnotify)(void* ud, u32 id);
    Page* (*open)(void* ud, Str url);
    bool (*front)(void* ud, Page* p);
} ServiceHooks;

void browser_set_service_hooks(Browser* b, const ServiceHooks* h);
f64 browser_service_step(Browser* b);
void browser_service_permits(Browser* b);
bool browser_service_noticed(Browser* b, u32 id, NoticeEvent e);

typedef struct ServiceAsk {
    Str url, top, csp;
} ServiceAsk;

NetRequest* browser_service_fetch(Browser* b, const ServiceAsk* a, const NetFetch* f,
                                  const NetCallbacks* cb);
bool browser_service_socket(Browser* b, const ServiceAsk* a, Str url, Str dest);
u8 browser_service_beyond(Browser* b, const ServiceAsk* a);
u64 browser_service_mask(Browser* b, Str top);
const char* browser_push_service(const Browser* b);
PermState browser_service_permission(Browser* b, Str origin, Permission what);
bool browser_service_apart(const Browser* b);
void browser_service_pushed(Browser* b, Str key, Str scope, bool has, Str data);
u32 browser_service_notify(Browser* b, WebNotice* n);
void browser_service_unnotify(Browser* b, u32 id);
Page* browser_service_open(Browser* b, Page* p, Str url);
Page* browser_page(Browser* b, u32 serial);
bool page_failed(const Page* p);
void page_inject_sheet(Page* p, struct Sheet* s, bool user);
void page_eject_sheet(Page* p, struct Sheet* s);

Page* page_new(Browser* b, const PageHost* h, int w, int hgt, f32 dpr);
void page_free(Page* p);
void page_set_source(Page* p, Page* source);
typedef struct PageState PageState;
void page_show(Page* p, bool shown);
bool page_may_sleep(Page* p);
bool page_typed(Page* p);
bool page_state_typed(const PageState* s);
PageState* page_sleep(Page* p);
void page_wake(Page* p, PageState* s);
void page_state_free(PageState* s);

typedef struct PageStop {
    Str url;
    f32 x, y;
} PageStop;

void page_trail_erase(Page* p);
void page_state_trail_erase(PageState* s);
int page_trail(Page* p, PageStop* out, int cap, int* at);
int page_refused(const Page* p);
int page_state_trail(const PageState* s, PageStop* out, int cap, int* at);
PageState* page_state_new(Browser* b, const PageStop* stops, int n, int at);
void page_navigate(Page* p, Str url);
void page_lead(Browser* b, Page* from);
void page_load_html(Page* p, Str html, Str base_url);
void page_reload(Page* p, bool bypass_cache);
void page_stop(Page* p);
bool page_go(Page* p, int delta);
bool page_can_go(Page* p, int delta);
void page_submit(Page* p, Str method, Str url, Str content_type, Str body, Str target);

enum { SUBMIT_NOOPENER = 1, SUBMIT_NOREFERRER = 2, SUBMIT_REPLACE = 4 };

void page_submit_how(Page* p, Str method, Str url, Str ctype, Str body, Str target, u32 how);
bool page_incomplete(Page* p);
void page_submit_rel(Page* p, Str method, Str url, Str content_type, Str body, Str target,
                     bool noopener, bool noreferrer);
void page_push_state(Page* p, JSValue state, Str url, bool replace);

typedef struct PagePlace {
    Str url, key, id;
    int at;
    bool same_doc;
    JSCloned* state;
} PagePlace;

int page_places(Page* p, int* now);
bool page_place(Page* p, int i, PagePlace* out);
void page_place_state(Page* p, JSCloned* state);
bool page_go_place(Page* p, int i);
int page_came(Page* p, PagePlace* from);
void page_navigate_api(Page* p, Str url, bool replace, bool push);
void page_navigate_commit(Page* p, Str url, bool replace, Navigate* n);
void page_navigate_scroll(Page* p, bool back);
bool page_may_rewrite(Page* p, Str url);
void page_transition_begin(Page* p);
const char* page_transition_show(Page* p);
void page_transition_end(Page* p);
void page_transition_types(Page* p, bool on, const Atom* types, int n);
JSValue page_history_state(Page* p);
int page_history_length(Page* p);
bool page_step(Page* p, f64 max_ms);
bool page_run(Page* p, f64 timeout_ms);
f64 page_next_wake(Page* p);
bool page_attends(Page* p);
void page_update_style(Page* p);
void page_resize(Page* p, int w, int h, f32 dpr);
void page_set_zoom(Page* p, f32 z);
f32 page_zoom(Page* p);
void page_set_dark(Page* p, bool dark);

typedef struct PageLook {
    f32 text;
    bool darken;
} PageLook;

void page_set_look(Page* p, PageLook look);
bool page_is_dark(Page* p);
void page_user_style_changed(Page* p);
void page_update_rendering(Page* p);
void page_update_frame(Page* p);
bool page_needs_paint(Page* p);
bool page_has_picture(const Page* p);
void page_set_beat(Page* p, f64 at, f64 every);
bool page_fetch_images(Page* p);
bool page_extent(Page* p, Rect* out);
void page_paint_part(Page* p, Rect part, f32 scale, Surface* target);
void page_paint(Page* p, Surface* target);
const CanvasSum* page_sum(Page* p, int w, int h);
void page_paint_over(Page* p, Surface* target, CanvasSum* shown);
bool page_paint_moved(Page* p, Surface* target, CanvasSum* shown, const Surface* front,
                      const CanvasSum* there);

void page_paint_slid(Page* p, Surface* target, CanvasSum* shown);
void page_painted(Page* p);
bool page_streams(Page* p);

typedef struct PageVideo {
    const void* id;
    struct MediaFrame* f;
    Rect at;
} PageVideo;

void browser_videos_beneath(Browser* b, bool on);
const PageVideo* page_videos(Page* p, int* n);
bool page_video_news(const Page* p);

typedef struct PagePart {
    struct MediaFrame* f;
    Mat m;
    f32 alpha;
    Rect clip;
} PagePart;

typedef struct PartHost {
    struct MediaFrame* (*make)(int w, int h);
    void (*done)(struct MediaFrame* f);
} PartHost;

void browser_parts(Browser* b, const PartHost* h);
const PagePart* page_parts(Page* p, int* n);
void page_mouse_move(Page* p, const MouseInfo* m);
void page_mouse_button(Page* p, const MouseInfo* m, bool down);
bool page_wheel(Page* p, const MouseInfo* m);
void page_mouse_leave(Page* p);
int page_pans(Page* p, f32 x, f32 y);
bool page_touch(Page* p, const TouchInfo* t);
bool page_select_to(Page* p, int grip, f32 x, f32 y);
bool page_drop_popup(Page* p);
void page_key(Page* p, const KeyInfo* k, bool down);
bool page_key_taken(Page* p);
void page_insert_text(Page* p, Str text, bool composing);
void page_focus(Page* p, bool focused);
bool page_tab_out(Page* p, bool forward);
void page_tab_in(Page* p, bool forward);
bool page_edit_command(Page* p, const char* cmd);
void page_set_files(Page* p, Element* input, const Str* paths, int n);
struct ControlFile;
void page_give_files(Page* p, Element* input, const struct ControlFile* f, int n);
int page_find(Page* p, Str text, bool forward, bool match_case, int* index);
int page_find_count(Page* p, int* index, bool* busy);
void page_find_clear(Page* p);

typedef struct PageMark {
    Str text, before, after;
} PageMark;

int page_answered(const Page* p);
int page_marks_set(Page* p, const PageMark* m, size_t n, int show);
bool page_mark_selection(Page* p, Buf* text, Buf* before, Buf* after);
bool page_pdf(Page* p, Buf* out);
Document* page_document(Page* p);
u32 page_document_id(const Page* p);
Layout* page_layout(Page* p);
StyleEngine* page_style(Page* p);
Web* page_web(Page* p);
Browser* page_browser(Page* p);
FontSet* page_fonts(Page* p);
const Url* page_url(Page* p);
Str page_title(Page* p);
Str page_ready_state(Page* p);
Page* page_parent(Page* p);
Page* page_top(Page* p);
bool page_is_away(const Page* p);
bool page_is_root(const Page* p, Rect* seen);
Element* page_frame_element(Page* p);
Page* page_of_frame(Element* iframe);
int page_nframes(Page* p);
Page* page_frame(Page* p, int i);
void page_scroll_to(Page* p, f32 x, f32 y, bool smooth);
void page_scroll_pos(Page* p, f32* x, f32* y);
void page_scroll_into_view(Page* p, Element* e, Str block, Str inline_, bool smooth);
Element* page_focused(Page* p);
u32 page_focus_moves(const Page* p);
bool page_unloads(const Page* p);
Page* page_with_focus(Page* p);
void page_set_focus(Page* p, Element* e, bool visible);
void page_viewport(Page* p, f32* w, f32* h, f32* dpr);
void page_sheets_changed(Page* p, Node* scope);
Surface* page_image_surface(Page* p, Element* img, int* nw, int* nh, bool* complete, bool* broken);
void page_mark_dirty(Page* p);
NetRequest* page_fetch(Page* p, const NetFetch* f, const NetCallbacks* cb);
HtmlParser* page_parser(Page* p);
void page_document_open(Page* p);
void page_document_close(Page* p);
void page_document_put(Page* p, Str html);
void page_activate(Page* p, Element* e, const MouseInfo* m);
void page_click(Page* p, Element* e);
bool page_press_reaches(Page* top, f32 x, f32 y, const Element* e);
void page_eval(Page* p, Str js, Buf* result);
bool page_call(Page* p, void (*fn)(Page* p, JSContext* cx, void* ud), void* ud);
Str page_referrer(Page* p);
void page_navigate_web(Page* p, Str url, bool replace);
Page* page_open_window(Page* p, Str url, Str target, Str features, bool* created);

typedef struct WindowFeatures {
    bool noopener, noreferrer, popup;
} WindowFeatures;

WindowFeatures page_window_features(Str features);
bool page_is_popup(Page* p);
bool page_hidden(Page* p);
bool page_rests(Page* p);
void page_close(Page* p);
Page* page_opener(Page* p);
u64 page_group(const Page* p);
bool page_sandboxed_origin(Page* p);
bool page_in_sandbox(const Page* p);
int page_dialog(Page* p, int kind, Str msg, Str deflt, Buf* out);
void page_console(Page* p, int level, Str text, Str file, int line);

typedef struct DomPoint {
    Node* node;
    u32 off;
} DomPoint;

void page_selection(Page* p, DomPoint* anchor, DomPoint* focus);
void page_set_selection(Page* p, DomPoint anchor, DomPoint focus);
bool page_text_chosen(Page* p);
bool page_selection_ends(Page* p, Rect* anchor, Rect* focus);
int page_cursor_now(Page* p);
bool page_point_at(Page* p, f32 x, f32 y, DomPoint* out);
Element* page_context_table(Page* top);
void page_prepare_script(Page* p, Element* script, bool force_async);
void page_navigate_from(Page* p, Page* from, Str url, bool replace);
bool page_may_navigate(Page* p, Page* from, Str url);
Page* page_open(Page* from, Str url, Str target, bool noopener, bool* created);
Str page_name(Page* p);
void page_set_name(Page* p, Str name);
bool page_closed(Page* p);
void page_load_changed(Page* p);
u32 page_serial(const Page* p);
Str page_origin(Page* p);
Str page_top_origin(Page* p);
EmbedMode page_embeds(const Page* p);
bool page_bare(const Page* p);
bool page_same_origin(Page* a, Page* b);
u64 page_origin_serial(Page* p);
bool page_scripting(Page* p);
void page_fetch_cancel(Page* p, NetRequest* r);
void page_fetch_unread(Page* p, NetRequest* r, ptrdiff_t n);
bool page_fetch_wait(Page* p, NetRequest* r, f64 timeout_ms);
void page_fetch_leave(Page* p, NetRequest* r);
Str page_scroll_restoration(Page* p);
void page_set_scroll_restoration(Page* p, Str mode);
int page_font_state(Page* p, u32 id);
void page_font_load(Page* p, u32 id);
Sheet* page_sheet_of(Page* p, Element* owner);
Element* page_sheet_owner(Page* p, Sheet* s);
int page_sheets(Page* p, Node* scope, Sheet** out, int cap);
void page_set_adopted_sheets(Page* p, Node* scope, Sheet* const* sheets, int n);
int page_adopted_sheets(Page* p, Node* scope, Sheet** out, int cap);
Str page_image_src(Page* p, Element* img);
Surface* page_image_straight(Element* img);
bool page_image_foreign(Element* img);
void page_set_canvas(Page* p, Element* canvas, Surface* s);
void page_canvas_changed(Page* p, Element* canvas);
void page_set_video(Page* p, Element* video, struct MediaFrame* f, int w, int h);
bool page_video_box(Page* p, Element* video, int* w, int* h);
void page_media_changed(Page* p);
void page_protected_media(Page* p);
void page_pip(Page* p, Element* e, struct MediaFrame* f);
void page_scroll_element(Page* p, Element* e, f32 x, f32 y, bool smooth);
void page_scroll_step(Page* p, Element* e, f32 x, f32 y, bool smooth);

typedef struct AvInfo {
    bool video, audio, paused, ended, waiting, muted, failed, locked;
    bool started, audible, pip, may_pip, live;
    f64 time, duration, volume, rate, buffered;
    int w, h;
    Str title, artist, album;
    bool next, previous;
    u8 captions;
    bool again, loop;
} AvInfo;

/**
 * Tell whether a player is heard, would be when it goes on, or is in the small window.
 * @param in (const AvInfo*)
 * @return (bool)
 */
static inline bool av_heard(const AvInfo* in) {
    return in->pip || (in->audio && !in->muted && in->volume > 0);
}

typedef enum {
    AV_TOGGLE,
    AV_PLAY,
    AV_PAUSE,
    AV_SEEK,
    AV_SKIP,
    AV_VOLUME,
    AV_MUTE,
    AV_PIP,
    AV_FULLSCREEN,
    AV_NEXT,
    AV_PREVIOUS,
    AV_CAPTIONS,
    AV_STOP,
    AV_RATE,
    AV_LOOP,
    AV_BY_KEY = 64
} AvDo;

bool web_av_info(Element* e, AvInfo* out);
void web_av_do(Element* e, AvDo what, f64 v);
void web_av_captions(Element* e, void (*each)(void* ud, Str line), void* ud);
void web_av_pip_size(Element* e, int w, int h);
void web_av_painted(Element* e, int w, int h);
bool web_av_has(const Web* w, const Element* e);
bool web_av_any(const Web* w);
Element* web_av_current(Web* w);
bool web_av_live(Web* w);
Web* web_av_owner(Element* e);
bool web_session_key(Web* w, AvDo* what, f64 v, bool paused);
bool web_rtc_calls(const Web* w);
bool page_holds_pace(Page* p);
bool page_keeps_pace(Page* p);
const Surface* web_av_picture(Element* e, int* w, int* h, bool* clean);
Element* page_media(Page* p, Page** in);
bool page_media_info(Page* p, AvInfo* out, Element** e);
bool page_player_info(Page* p, Element* e, AvInfo* out);
void page_player_do(Page* p, Element* e, AvDo what, f64 v);
void page_pip_size(Page* p, Element* e, int w, int h);
void page_media_do(Page* p, AvDo what, f64 v);
bool web_audio_info(const Web* w, AvInfo* out);
void web_audio_hold(Web* w, bool on);
bool page_media_live(Page* p);
bool page_media_has(Page* p, const Element* e);

typedef enum {
    CTL_NONE,
    CTL_HIDDEN,
    CTL_TEXT,
    CTL_SEARCH,
    CTL_TEL,
    CTL_URL,
    CTL_EMAIL,
    CTL_PASSWORD,
    CTL_DATE,
    CTL_MONTH,
    CTL_WEEK,
    CTL_TIME,
    CTL_DATETIME,
    CTL_NUMBER,
    CTL_RANGE,
    CTL_COLOR,
    CTL_CHECKBOX,
    CTL_RADIO,
    CTL_FILE,
    CTL_SUBMIT,
    CTL_IMAGE,
    CTL_RESET,
    CTL_BUTTON,
    CTL_TEXTAREA,
    CTL_SELECT,
    CTL_OPTION
} ControlType;

typedef struct ControlFile {
    Str path, name, type;
    Str bytes;
    f64 mtime;
    u64 size;
} ControlFile;

typedef struct Control {
    Element* el;
    u8 type;
    bool dirty;
    bool secret;
    bool by_user;
    bool touched;
    bool on, on_dirty, on_attr;
    Buf text;
    Buf value;
    u32 sel_start, sel_end;
    u8 sel_dir;
    Str committed;
    bool has_committed;
    VEC(ControlFile) files;
    u32 noptions;
    bool none_ok;
    int active;
    void* edit;
    void (*edit_free)(void*);
    u64 synced;
    const void* group[2];
    Atom group_name;
} Control;

ControlType control_type(const Element* e);
Control* control_of(Element* e);
bool control_is_text(ControlType t);
bool control_has_range(ControlType t);
bool control_mutable(const Element* e);
Str control_value(Element* e);
void control_set_value(Element* e, Str v);
void control_sanitize(const Element* e, Str v, Buf* out);
bool web_input_number(ControlType t, Str s, f64* out);
bool web_input_string(ControlType t, f64 v, Buf* out);
f64 web_input_step(const Element* e, ControlType t, f64* base);
bool web_input_limit(const Element* e, ControlType t, bool max, f64* out);
void control_type_changed(Element* e, ControlType was);
void control_reset(Element* e);
void control_copy(Element* from, Element* to);
void control_range(Element* e, u32* start, u32* end, int* dir);
bool control_set_range(Element* e, u32 start, u32 end, int dir);
void control_replace(Element* e, u32 start, u32 end, Str with);
bool control_checked(Element* e);
void control_set_checked(Element* e, bool on, bool dirty);
Element* control_radio_checked(Element* radio);
Element* select_next(Element* select, Element* prev);
Element* option_select(const Element* option);
bool option_disabled(const Element* option);
bool option_selected(Element* option);
void option_set_selected(Element* option, bool on);
int select_index(Element* select);
void select_set_index(Element* select, int i);
void option_text(Element* option, Buf* out);
void option_label(Element* option, Buf* out);
bool select_is_list(const Element* select);
void control_give_files(Element* e, const ControlFile* f, int n);
const char* control_type_by_name(Str name);
void control_set_files(Element* e, const Str* paths, int n);
void controls_observe(Document* d);

typedef struct DataItem {
    Str type, data;
    const ControlFile* file;
} DataItem;

typedef enum { TRANSFER_WRITE, TRANSFER_READ, TRANSFER_SEALED } TransferMode;

typedef struct ControlHooks {
    Element* (*form_owner)(Element* control);
    int (*query)(const Element* e, SelQuery q);
    bool (*custom_state)(const Element* e, Atom state);
    bool (*design_mode)(Document* d);
    void (*submit)(Page* p, Element* form);
    void (*light_dismiss)(Page* p, Node* target, const MouseInfo* m, bool down);
    bool (*close_request)(Page* p);
    Element* (*invoker)(const Element* popover);
    JSValue (*transfer_new)(Page* p, const DataItem* items, int n, bool writable);
    bool (*transfer_get)(JSValue t, int i, DataItem* out);
    void (*transfer_effect)(JSValue t, Str* drop, Str* allowed);
    JSValue (*transfer_for)(Page* p, JSValue t, TransferMode mode);
    void (*transfer_back)(JSValue t, JSValue used);
    bool (*nonce)(const Element* e, Buf* out);
    void (*complaint)(Element* e, Buf* out);
    void (*changed)(Element* e);
} ControlHooks;

extern ControlHooks control_hooks;
void page_show_picker(Page* p, Element* control);
void page_tell_invalid(Page* p, Element* control, Str text);
void page_set_pointer_capture(Page* p, Element* e);
Element* page_pointer_capture(Page* p);
bool page_button_down(Page* p);
bool page_may_ask_storage(Page* p);
bool page_ask_storage_access(Page* p);
f64 page_last_activation(Page* p);
void page_consume_activation(Page* p);
int page_tab_stops(Page* top, Element** out, int cap);
bool page_is_focusable(Page* p, Element* e, bool by_tab);
Element* page_focus_target(Page* p, Element* e);
void page_autofocus(Page* p, Element* root);
void page_autofocus_over(Page* p);
void page_control_text_changed(Page* p, Element* e);
void page_clipboard_write(Page* p, Str text);
void page_selection_text(Page* p, DomPoint start, DomPoint end, Buf* out);
bool page_modify_selection(Page* p, bool extend, Str direction, Str granularity);
bool page_exec_command(Page* p, Str cmd, Str value);
bool page_query_command(Page* p, Str cmd, int what, Buf* out);
bool page_caret_rect(Page* p, Rect* r);

typedef enum {
    PAGE_TYPES_LINES,
    PAGE_TYPES_TEXT,
    PAGE_TYPES_ADDRESS,
    PAGE_TYPES_EMAIL,
    PAGE_TYPES_PHONE,
    PAGE_TYPES_NUMBER,
    PAGE_TYPES_PASSWORD
} PageTypes;

PageTypes page_typing_kind(Page* p);
bool page_drag(Page* p, const MouseInfo* m, int phase, const Str* paths, int npaths, Str text);
bool page_drag_files(Page* p, const MouseInfo* m, int phase, const struct ControlFile* files, int n,
                     Str text);
bool page_dragged_link(Page* p, Buf* url);
bool page_dragged_text(Page* p, Buf* text);
void page_drag_stop(Page* p);
bool page_drags(Page* p);
bool page_fullscreen(Page* p);
bool page_filled(Page* p);
void page_leave_fullscreen(Page* p);
bool page_take_pointer(Page* p);
void page_pads_look(Page* p);
const char* page_lock_pointer(Page* p, Element* e);
void page_unlock_pointer(Page* p);
Element* page_pointer_locked(Page* p);
bool page_lock_known(Page* p);
u32 page_pads(Page* p, PadState* out);
void page_rumble(Page* p, int pad, f32 strong, f32 weak, u32 ms);
bool page_pads_away(Page* p);

#define LOGIN_ORIGIN 300

typedef struct LoginSpot {
    u32 page, doc;
    const Element *at, *user, *pass;
    bool fresh;
    bool barred;
    Rect r;
    char origin[LOGIN_ORIGIN];
    int least, most;
    char rules[256];
    char name[256];
    size_t held;
    bool code;
    bool foreign;
} LoginSpot;

typedef struct LoginSent {
    u32 doc;
    char origin[LOGIN_ORIGIN];
    Str user, pass;
    bool fresh;
    u32 sends;
    bool http;
    bool entered;
} LoginSent;

typedef enum { LOGIN_WAITING, LOGIN_PASSED, LOGIN_REFUSED, LOGIN_GONE } LoginResult;

bool page_tells(const Page* top);
bool page_login_at(Page* top, LoginSpot* out);
bool page_login_seek(Page* top);

typedef enum { FILLED_NOTHING, FILLED_NAME, FILLED_PASSWORD, FILLED_TOO_LONG } LoginFilled;

LoginFilled page_code_fill(Page* top, const LoginSpot* s, Str code);
bool page_code_paste(Page* top, const LoginSpot* s, Str code, Str whole);
bool page_writes_code(Page* top);
LoginFilled page_login_fill(Page* top, const LoginSpot* s, Str user, Str pass, bool fresh);
LoginResult page_login_result(Page* top, const LoginSent* s);
void page_login_sends(Page* p, Str url, Str body);

typedef enum {
    FILL_NONE,
    FILL_NAME,
    FILL_GIVEN,
    FILL_FAMILY,
    FILL_COMPANY,
    FILL_STREET,
    FILL_LINE1,
    FILL_LINE2,
    FILL_ROAD,
    FILL_HOUSE,
    FILL_ZIP,
    FILL_CITY,
    FILL_REGION,
    FILL_COUNTRY,
    FILL_COUNTRY_NAME,
    FILL_TEL,
    FILL_EMAIL,
    FILL_CARD_NUMBER,
    FILL_CARD_NAME,
    FILL_CARD_MONTH,
    FILL_CARD_YEAR,
    FILL_CARD_EXPIRY,
    FILL_CARD_CODE,
    FILL__N
} FillKind;

typedef struct FillSpot {
    u32 page, doc;
    const Element* at;
    FillKind kind;
    bool card;
    bool barred;
    bool foreign;
    u32 kinds;
    Rect r;
    char origin[LOGIN_ORIGIN];
    char typed[128];
    size_t held;
} FillSpot;

typedef struct FillSent {
    char origin[LOGIN_ORIGIN];
    bool card;
    Str values[FILL__N];
} FillSent;

bool page_fill_at(Page* top, FillSpot* out);
int page_fill(Page* top, const FillSpot* s, const Str values[FILL__N]);
bool control_is_secret(Element* e, Str label);
bool control_choose(Page* p, Element* e, Str want);

typedef struct PickerHabits {
    char locale[64];
    void (*ask)(char* locale, size_t cap);
    Color accent, on_accent, link[2];
    f64 (*now)(void);
} PickerHabits;

extern PickerHabits picker_habits;

typedef enum {
    CSP_INLINE_SCRIPT,
    CSP_INLINE_HANDLER,
    CSP_INLINE_STYLE,
    CSP_INLINE_STYLE_ATTR,
    CSP_INLINE_NAVIGATION
} CspInline;

bool page_csp_url(Page* p, Str dest, Str url);
bool page_withholds(Page* p, Str url, bool beacon);
bool page_csp_inline(Page* p, CspInline what, Element* e, Str source);
bool page_tasks_wait(const Page* p);
bool page_csp_eval(Page* p, Str source);

typedef enum { CSP_TRUST_FREE, CSP_TRUST_REPORT, CSP_TRUST_ENFORCE } CspTrust;

CspTrust page_csp_trust(const Page* p);
void page_csp_untrusted(Page* p, Str sink, Str source);
bool page_csp_type_policy(Page* p, Str name, bool again);

typedef struct Csp Csp;

typedef struct CspWorker {
    bool evals;
    CspTrust trust;
    bool own;
    Csp* csp;
    u8 embed;
} CspWorker;

Csp* csp_ref(Csp* c);
void csp_unref(Csp* c);
CspWorker page_csp_worker(const Page* p);
CspWorker csp_of_worker(const NetResponse* r, bool secure);
NetRequest* page_fetch_for(Page* p, const CspWorker* who, const NetFetch* f,
                           const NetCallbacks* cb);
bool page_csp_socket(Page* p, const CspWorker* who, Str url, Str dest);
CspWorker browser_service_csp(const ServiceAsk* a);

typedef struct CspBreach {
    const char* directive;
    Str blocked, policy;
    bool report_only;
} CspBreach;

void csp_breaches(const CspWorker* who, Str dest, Str url,
                  void (*tell)(void* ud, const CspBreach* b), void* ud);

enum { PRINT_MARGINS_DEFAULT, PRINT_MARGINS_NONE, PRINT_MARGINS_SMALL, PRINT_MARGINS_OWN };

typedef struct PrintSetup {
    f32 w, h;
    bool landscape;
    u8 margins;
    f32 margin[4];
    f32 scale;
    bool fit;
    bool headers, backgrounds;
    Str date;
} PrintSetup;

bool page_print_begin(Page* p, const PrintSetup* set);
bool page_print_loading(Page* p);
int page_print_layout(Page* p, const PrintSetup* set);
bool page_print_sheet(Page* p, int i, f32* w, f32* h);
void page_print_paint(Page* p, int i, Surface* target);
bool page_print_pdf(Page* p, const bool* wanted, Buf* out);
int page_print_pdf_step(Page* p, const bool* wanted, f64 budget, Buf* out);
void page_print_pdf_stop(Page* p);
void page_print_end(Page* p);
void page_set_beside(Page* p, bool on);
void page_print(Page* p);
void page_call_in(Page* p, Web* w, void (*fn)(Web* w, JSContext* cx, void* ud), void* ud);
void browser_time_anew(Browser* b);

typedef struct RecordSpan {
    const char* kind;
    int depth;
    f64 from, to;
} RecordSpan;

typedef struct RecordFn {
    char *name, *url;
    int line, col;
    u32 caller;
} RecordFn;

typedef struct RecordSample {
    f64 at;
    u32 fn;
} RecordSample;

typedef struct PageRecord {
    f64 from, to;
    const RecordSpan* spans;
    const RecordFn* fns;
    const RecordSample* samples;
    size_t nspans, nfns, nsamples;
    bool cut;
    f64 document;
    f64 largest;
    char* largest_name;
    f64 shift;
    f64 reply;
} PageRecord;

bool page_profile(Page* p);
void page_profile_follow(const Page* p);
bool page_profile_end(void (*fn)(void* ud, const PageRecord* r), void* ud);
void browser_timing(Browser* b, Buf* out);
void page_pending(Page* top, Buf* out);
void page_need_fonts(Page* p, const FontDesc* d, Str text);
bool page_may_leave(Page* p);
bool page_take_blank_load(Element* iframe);

enum { PAGE_TOOLBAR = 87, PAGE_MENU_BAR = 25 };

void page_salt(Page* p, Buf* out);
u64 page_mask(Page* p);
Point page_outer(Page* p);
Point page_screen(Page* p);
bool page_apart(Page* p);
bool page_isolated(Page* p);
#endif
