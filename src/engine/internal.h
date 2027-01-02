#ifndef ENGINE_INTERNAL_H
#define ENGINE_INTERNAL_H
#include "engine.h"
#include <math.h>
#include <stdio.h>

#define FRAME_MS (1000.0 / 60)
#define MAX_FRAMES 1000
#define MAX_DEAD_FRAMES 500
#define MAX_FRAME_DEPTH 12
#define MAX_HISTORY 50
#define TASK_LIMIT_MS 15000.0
#define TASK_WAIT_MS 4000.0
#define TASK_LEAVE_MS 1000.0

typedef struct View View;
typedef struct Nav Nav;
typedef struct Req Req;
typedef struct Script Script;
typedef struct ElX ElX;
typedef struct ImgRes ImgRes;
typedef struct Away Away;
typedef struct Preload Preload;
typedef struct Rest Rest;
typedef struct FarSwFile FarSwFile;
typedef struct FarSwAsk FarSwAsk;
typedef struct FarSwStay FarSwStay;

typedef struct Site {
    int refs;
    bool opaque;
    Str ser;
    u64 serial;
    Str part;
} Site;

Site* site_of_url(const Url* u);
Site* site_opaque(void);
Str site_partition(Site* s, const Url* u);
Site* site_ref(Site* s);
void site_unref(Site* s);
bool site_same(const Site* a, const Site* b);

typedef struct NearWait {
    u64 id;
    u32 ticket, view;
    u8 what;
} NearWait;

struct Browser {
    Net* net;
    bool processes;
    bool apart;
    bool (*leave)(const Nav* n);
    void (*travel)(Page* p, int delta);
    u64 service_mask;
    struct FarProcess* renderers;
    Map unkept;
    Map iconless;
    Map unkept_dbs;
    VEC(struct FarSwFile*) far_sw;
    bool far_sw_read;
    VEC(struct FarSwStay*) sw_stays;
    VEC(struct FarSwAsk*) sw_asks;
    JSRuntime* rt;
    JSRuntime* rt_before;
    bool dark, own_rt, get_only;
    int unsent;
    bool videos_beneath;
    const PartHost* part_host;
    Page* leads;
    bool less_motion, more_contrast;
    bool sparing;
    int depth;
    f64 task_start, run_deadline;
    bool kill;
    int (*waiting)(void);
    char* push;
    int (*stuck)(Page* p, f64 ms);
    f64 asked_at, told_at;
    VEC(Page*) pages;
    VEC(Page*) dead_pages;
    VEC(View*) dead_views;
    VEC(Nav*) dead_navs;
    u32 next_doc;
    VEC(struct ImgJob*) img_jobs;
    VEC(struct Ask) asks;
    VEC(NearWait) nears;
    u32 tickets, notices;
    struct Print* print;
    DocumentHooks hooks;
    ServiceHooks service;
    int nresting;
    _Atomic bool memory_low;
    f64 tidy_at;
    f64 tidy_by;
    bool left;
    f64 paint_t;
    f64 (*paint_clock)(void);
    u8 secret[32];
};

struct Ask {
    u32 ticket, view;
};

void engine_enter(Browser* b);
void engine_leave(Browser* b);
bool layout_polled(void* view);
void page_cut_short(Page* p);
void engine_task(Browser* b);

typedef struct Entry {
    Str url, method, body, ctype, html, title, restoration;
    bool has_html;
    u32 step, doc;
    JSCloned* state;
    f32 sx, sy;
    bool foreign;
    bool made;
    Site* site;
    Csp* csp;
    Str policy, features;
    u8 embed;
    bool keyed, isolates;
    Str forms;
    Str key, id;
    JSCloned* api_state;
    bool unsaid;
    u8 near;
} Entry;

typedef enum { HIST_PUSH, HIST_REPLACE, HIST_TRAVERSE, HIST_RELOAD } HistMode;

void entry_free(Entry* e);
Entry* page_entry(Page* p);
void history_commit(Page* p, Nav* n, View* v);
void page_leave_name(Page* p, const Url* to);
void history_run(Page* top);
void history_same_doc(Page* p, Str url, bool replace, JSCloned** api);
void history_store(View* v, JSCloned* state, Str url, bool replace, JSCloned** api);
bool history_can_rewrite(const View* v, const Url* u);
bool history_go_step(Page* p, u32 first, u32 end);
void navigation_name(Entry* e);
void navigation_came(Page* p, View* v, HistMode mode);
bool navigation_of_origin(const View* v, const Entry* e);
bool navigation_ask(Page* p, Page* from, Navigate* n);
void history_save_scroll(Page* p);
void history_drop(Page* p);
void formstate_save(Page* p);
void formstate_text(Page* p, Str* out);
void formstate_restore(View* v);
void clear_site_data(const View* v, const NetResponse* r, bool page);
void login_note(Nav* n, const Headers* h);
void login_hide(Str url, Buf* out);
bool login_ask(Nav* n);
int page_ask(Page* p, int kind, Str msg, Str deflt, Buf* out);
void history_load(Page* p);
void history_retry(Page* p);

const Color* waking_ground(const Page* p);
const Url* waking_from(const Page* p);
void waking_parsed(View* v);
void waking_loaded(View* v);

void view_phase(View* v, DocPhase phase);
void parser_root(void* view);

struct Nav {
    Page* p;
    View* v;
    NetRequest* r;
    Str url, method, body, ctype, referrer, html;
    bool has_html, internal_ok, error_doc, from_web;
    bool by_script;
    bool by_user;
    f64 made;
    Site* site;
    Str base;
    HistMode mode;
    int entry;
    JSCloned* api_state;
    Str key, id;
    CacheMode cache;
    bool initial;
    bool ready, done, committed, dead;
    Str err;
    Buf raw;
    Buf head;
    bool held;
    bool given;
    size_t fed;
    Str type;
    int status;
    bool nosniff, isolates, site_keyed;
    u8 embed;
    bool bare;
    f64 t0, t_headers;
    Str final_url, refresh, link, policy, doc_policy, features;
    const char* enc;
    EncDecoder* dec;
    bool tentative, no_store;
    f64 total, got;
    bool crossed;
    bool mixed;
    const char* protocol;
    bool login;
    u8 beyond, creator_beyond;
    Str realm;
    char client[40];
    int moves;
    Csp *creator_csp, *csp;
    bool creator_keyed;
    u8 creator_embed;
    bool creator_isolates;
    bool saved;
    bool goes_on;
};

Nav* nav_new(Page* p, Str url);
void nav_like(Nav* n, Site* site, Csp* csp);
void nav_again(Nav* n, Str url);
bool nav_is_users(const Page* p, Page* from);
void host_download(Page* p, Str url, Str name, const Site* by);
void nav_start(Nav* n);
void nav_stuck(Page* p);
void nav_free(Nav* n);
void nav_drop(Nav* n);
f64 nav_due(const Nav* n);
bool navs_run(Page* top);
Str view_url_of(View* v, Arena* a, Str rel);
void view_color_scheme(View* v);
void view_meta(View* v, Element* meta);
void view_refresh(View* v, Str value);
void nav_feed(Nav* n);
void nav_restart(View* v, const char* enc);
bool url_internal(Str url);
void page_url_changed(Page* p);
Page* page_new_child(View* parent, Element* el, u32 sandbox);
Nav* nav_html(Page* p, Str html, Str base_url);
void nav_go(Page* p, Page* from, Str url, HistMode m);
void nav_crashed(Page* p);

typedef struct FarOrigin {
    Str referrer, policy;
    bool replace, held, by_user;
    Page* by;
} FarOrigin;

void nav_far(Page* p, Str url, Str method, Str type, Str body, FarOrigin from);
void nav_given(Page* p, Str url, Str referrer, HistMode mode, bool anew);
void history_far(Page* p, int at, Str url);
void history_to(Page* p, int at);
int history_at(Page* p);
Str history_url(Page* p, int at);

typedef enum { OUT_NOT, OUT_REFUSED, OUT_GIVEN } Outside;

Outside nav_outside(Page* p, Page* from, Str by, Str url, f64 since);
bool link_opens(const View* v, Str url);

NetRequest* far_sw_go(Page* p, const NetFetch* f, int how, Str client, const NetCallbacks* cb);
f64 far_sw_turn(Browser* b);
bool far_sw_push(Browser* b, Str key, Str scope, bool has, Str data);
bool far_sw_noticed(Browser* b, u32 id, NoticeEvent e);
void far_sw_permits(Browser* b);
void far_sw_free(Browser* b);
bool bfcache_may(Page* p);

typedef enum { REST_NOT, REST_YES, REST_SPENT } RestState;

RestState bfcache_lie_down(Page* p);
bool bfcache_rested(Page* p);
void bfcache_rise(Page* p);
bool bfcache_leave(Page* p, bool rest);
void bfcache_stay(Page* p);
void bfcache_frames(Page* p, void (*fn)(Page* frame, void* ud), void* ud);
void bfcache_put(Page* p, u32 csp_sandbox);
bool bfcache_restore(Page* p, u32 doc, bool by_script);
void bfcache_trim(Page* p, f64 now);
f64 bfcache_wake(Page* p);
void bfcache_free(Page* p);

struct Page {
    u32 serial;
    Browser* b;
    Map session;
    struct Far* far;
    PageHost h;
    Page *parent, *opener;
    bool root;
    struct Away* away;
    Rect sight;
    Str allow;
    u32 group;
    Page* source;
    Element* frame_el;
    VEC(Page*) frames;
    Str name;
    View* v;
    Nav* nav;
    int w, hgt;
    f32 dpr, zoom;
    bool dark, dead, focused, closing, paced;
    f64 declined;
    f64 stayed;
    u32 held;
    bool popup;
    bool clicked;
    bool cut;
    bool hidden;
    bool beside;
    VEC(Entry) hist;
    int cur;
    u32 step;
    int go;
    bool go_set, go_script;
    bool needs_paint, loading;
    bool by_user;
    Element* by_element;
    u32 focus_moves;
    struct Pictures* carried;
    bool pushes;
    f32 progress;
    f64 next_frame;
    f64 beat_at, beat;
    f64 painting, cost;
    bool slow;
    bool still;
    f64 stirred;
    Str last_title;
    u64 mask;
    bool joins;
    int refused;
    f64 came;
    u64 mask_told;
    u32 sandbox, csp_sandbox;
    VEC(Rest*) resting;
    struct Pointer* ptr;
    PageState* waking;
    PageLook look;
    PageActs* acts;
    Str refers;
    u32 look_rev;
    struct Parts* parts;
    CanvasSum sum;
    VEC(PageVideo) videos;
    bool video_cut, video_note, video_news;
    bool video_missed;
    f64 video_wait;
    u8 sum_rest, sum_skip;
};

enum {
    SB_ON           = 1,
    SB_SCRIPTS      = 2,
    SB_SAME_ORIGIN  = 4,
    SB_FORMS        = 8,
    SB_POPUPS       = 16,
    SB_TOP          = 32,
    SB_MODALS       = 64,
    SB_TOP_USER     = 128,
    SB_ESCAPE       = 256,
    SB_STORAGE      = 512,
    SB_POINTER_LOCK = 1024,
    SB_DOWNLOADS    = 2048
};

Page* top_of(Page* p);
Page* root_of(Page* p);

/**
 * Tell whether a page is part of another one in this process.
 * @param p (const Page*)
 * @return (bool)
 */
static inline bool is_inner(const Page* p) { return p->parent && !p->root; }

void page_drop(Page* p);
void acts_free(Page* p);
void page_loading(Page* p, bool on, f32 progress);
bool page_blocks_load(Page* p);
typedef VEC(View*) ViewList;
void views_of(Page* top, ViewList* out);

typedef enum { DOC_HTML, DOC_XML, DOC_TEXT, DOC_IMAGE, DOC_DIR, DOC_PDF } DocKind;

typedef enum { ST_PARSING, ST_DEFER, ST_CONTENT, ST_LOADED } Stage;

typedef struct Task {
    void (*fn)(View* v, struct Task* t);
    Element* el;
    Str s;
    f64 due;
} Task;

typedef struct Refresh {
    bool on, replace;
    f64 at;
    Str url;
} Refresh;

typedef struct FontLoad {
    u32 id;
    int next;
    bool started;
    u8 state;
} FontLoad;

struct Injected {
    Sheet* s;
    bool user;
};

struct Adopted {
    Node* scope;
    VEC(Sheet*) s;
};
typedef struct SheetX SheetX;
typedef struct ImgX ImgX;

typedef struct ScrollWay {
    const Element* el;
    u8 x, y;
} ScrollWay;

typedef struct Anchored {
    Element* el;
    const Node* node;
    f32 at, off;
    u64 placed;
    int cost;
    bool stale, mine;
    f32 began;
} Anchored;

struct ElX {
    Element* el;
    ElX* next;
    SheetX* sheet;
    ImgX* img;
    Page* frame;
    Surface* canvas;
    int vw, vh;
    struct MediaFrame* film;
    f32 sx, sy;
    bool scrolled;
    const Element* snapped[2];
    bool frame_lazy;
    bool link_on;
    u8 obj;
    Req* obj_req;
};

ElX* elx(View* v, Element* e, bool make);
void elx_drop(View* v, ElX* x);

typedef struct Highlighted {
    const Node* text;
    u32 from, to;
    u32 order;
    Atom name;
} Highlighted;

void videos_begin(Page* p);
bool videos_retry(Page* p);
bool video_cut(View* v, Element* e, Canvas* c, Rect d);
bool video_next(Page* p, const Element* e, struct MediaFrame* f);
void videos_drop(Page* p);

void parts_plan(Page* p);
void parts_paint(Page* p);
void parts_drop(Page* p);
void parts_rest(Page* p, f64 now);
f64 parts_wake(const Page* p);
int parts_late(const Page* p);
void page_opts(View* v, PaintHooks* h, PaintOpts* o);

void highlights_collect(View* v);
int highlights_of(void* ud, Box* text, PaintMark* out, int max);

struct View {
    bool resting;
    bool may_rest;
    bool no_store;
    bool completing;
    f64 activation;
    bool lock_free;
    f64 print_end;
    bool print_due;
    Page* p;
    Browser* b;
    Document* doc;
    StyleEngine* se;
    Layout* l;
    FontSet* fs;
    Web* web;
    Site* site;
    Url url;
    Str last_modified, referrer, policy;
    Str features;
    u8 beyond;
    u8 embed;
    bool bare;
    Str bare_part;
    bool locating;
    u32 capturing;
    bool dead, initial, internal, scripting, is_error, isolates;
    u32 id;
    DocKind kind;
    HtmlParser* hp;
    XmlParser* xp;
    Nav* nav;
    Buf in;
    size_t at;
    bool eof, tentative, stopped, opened;
    const char *enc, *restart;
    int in_parser, in_unload;
    bool hidden;
    Stage stage;
    const char* ready;
    int nblock, ndecode;
    Req* reqs;
    VEC(Task) tasks;
    Refresh refresh;
    f64 t0;
    Script* blocking;
    VEC(Script*) defer, inorder, async;
    int nmodule, no_write;
    int in_script;
    VEC(SheetX*) sheets;
    bool sheets_dirty, order_dirty;
    int css_block, css_hold;
    VEC(FontLoad) fonts;
    Map font_cache;
    bool font_news;
    VEC(struct Adopted) adopted;
    VEC(struct Injected) injected;
    bool started;
    VEC(Node*) scoped;
    Map images;
    VEC(Element*) img_q;
    VEC(Element*) obj_q;
    bool img_dirty;
    u32 img_seen;
    f64 next_anim;
    bool favicon_done;
    ElX** xs;
    u32 nx, cx;
    u8 page_scheme;
    bool media_due;
    bool force, updating, animating, resized, title_dirty, base_dirty, frag_done, placed;
    f32 sx, sy, placed_x, placed_y;
    VEC(Element*) scrolled;
    bool doc_scrolled;
    u32 scrolls, scrolls_then;
    VEC(Element*) scroll_ended;
    f64 lazy_check;
    VEC(Element*) snappers;
    const Element* snapped[2];
    VEC(Anchored) anchored;
    VEC(ScrollWay) ways;
    bool all_images;

    struct {
        bool on, moved;
        Element* el;
        f32 x0, y0, x1, y1;
        f64 t0;
    } smooth;

    VEC(Highlighted) highlighted;
    Element* focus;
    bool focus_visible;
    Element* target;
    DomPoint anchor, caret;
    Csp* csp;
    bool made;
    bool telling_load, load_muted;
    bool site_keyed;
    bool trusted_module;
    bool gave_way;
    u8 painted;
    WebResource nav_res;
    int nav_type;
    bool hard;
    VEC(Preload*) preloads;
    int preconnects;
    bool preload_due, scan_off;
    size_t scan, scan_wait;
    Element* pre;
    struct Ui* ui;
    bool signs_in;
    bool fills;
    bool secret;
    u32 sends;
    struct PdfView* pdf;

    struct {
        Str url, key, id;
        u8 mode;
    } came;

    struct Pictures* pictures;
    struct Pictures* arrived;
    bool revealed;
};

void login_submit(View* v);
void login_carried(View* v, Str url, Str body);
bool login_may_send(View* v, Str url);
View* view_new(Page* p, Str url, Site* site, DocKind kind, Str base);
void view_drop(View* v);
void view_free(View* v);
void view_unload_events(View* v, bool rests);
void view_transition_event(View* v, Str type, bool persisted);
void view_take_window(View* v, View* old);
Web* view_web(View* v);
bool view_parse(View* v);
bool view_progress(View* v);
bool view_blocked(View* v);
void view_post(View* v, void (*fn)(View*, Task*), Element* el, Str s, f64 delay);
bool view_tasks(View* v);
void view_fire(View* v, Element* el, const char* type);
void view_set_ready(View* v, const char* s);
void view_stop(View* v);
void view_update_base(View* v);
void parser_hooks(View* v, HtmlParserHooks* h);
void view_doc_error(View* v);
void view_doc_image(View* v);
bool view_doc_feed(View* v);
void view_doc_pdf(View* v);
void pdf_view_load(View* v, Buf* data, bool cut);
void pdf_view_free(View* v);
void pdf_view_went(View* v, const Element* e);
void pdf_view_frame(View* v);
bool pdf_view_click(View* v, Element* e);
bool pdf_view_enter(View* v, Element* field);
void pdf_view_left(View* v, Element* field);
void pdf_view_fragment(View* v);
bool pdf_view_changed(const View* v);
int pdf_view_find(View* v, Str text, bool forward, bool match_case, int* index);
int pdf_view_find_count(const View* v, int* index, bool* busy);
void pdf_view_find_clear(View* v);
bool pdf_all_text(View* v, DomPoint a, DomPoint b, Buf* out);

struct Req {
    Req *prev, *next;
    View* v;
    NetRequest* r;
    Buf body;
    bool blocks, pass, finished, nosniff;
    NetCallbacks cb;
    void (*done)(Req* q, const char* err);
    void* ud;
    u64 name;
    Element* el;
    int status;
    Str type, url, dest;
    Str asked;
    bool module, parser, refused, blocked, keep;
    NetResponse* resp;
    Preload* from;
    Str integrity;
    f64 t0, t_headers;
    u64 got, wire;
    const char* initiator;
    bool hidden, cached, sends;
    const char* protocol;
    Str coding;
    bool opaque, keepalive;
    int guess;
    bool by_worker;
    CspWorker who;
};

typedef struct ReqOpts {
    Str url, dest, integrity, policy;
    ReqMode mode;
    CredMode cred;
    int priority;
    bool blocks;
    Element* el;
    bool parser;
    bool keep;
    bool same_site;
    int guess;
} ReqOpts;

Req* req_start(View* v, const ReqOpts* o, void (*done)(Req*, const char*), void* ud);
void req_cancel(Req* q);
void req_abort(Req* q, bool tell);
void req_finish(Req* q, const char* err);
bool req_ok(const Req* q, const char* err);
void decode_text(Str body, const char* enc, Buf* out);
const char* enc_of_type(Str content_type);
void resp_type(const Headers* h, Str* out);
bool nav_unshowable(const Headers* h);
void cors_attr(const View* v, const Element* e, bool module, ReqOpts* o);
void view_block(View* v, int d);

bool script_from_parser(View* v, Element* e);
bool scripts_run(View* v);
bool scripts_due(View* v);
bool scripts_deferred_left(View* v);
void scripts_free(View* v);
void view_blank_loads(View* v);

void sheet_el_changed(View* v, Element* e);
void sheet_el_gone(View* v, SheetX* x);
void sheets_flush(View* v);
void sheets_free(View* v);
bool link_is_sheet(const Element* e);
void fonts_need(View* v, u32 id);

typedef struct FontScan {
    int left;
    const ComputedStyle* cs;
    FontDesc d;
    u64 seen[4];
} FontScan;

FontScan fonts_scan(View* v);
void fonts_scan_box(View* v, FontScan* s, const Box* b);
void fonts_scan_all(View* v, Layout* l);

typedef struct ImgJob ImgJob;

struct ImgRes {
    ImgJob* job;
    int w, h;
    Str url;
    Image* im;
    SvgDoc* svg;
    Surface *raster, *stored;
    f32 raster_scale;
    ReplacedInfo svg_info;
    bool loading, failed, pinned, sized;
    f64 t0;
    Req* q;
    VEC(Element*) waiting;
    int frame;
    bool drawn;
    bool cross;
};

u64 picture_owner(const View* v);
void img_job_start(View* v, ImgRes* r, Buf* body, bool texture);
bool img_for_texture(const ImgRes* r);
void img_keep_file(Image* im, Buf* body);
void img_job_drop(ImgJob* j);
void img_job_size(ImgJob* j, int w, int h);
void img_job_measure(View* v, const ImgRes* r);
void img_jobs_measure(View* v);
bool img_jobs_finish(Browser* b);
void img_decoded(View* v, ImgRes* r, Image* im);
void img_changed(View* v, Element* e);
void img_came(View* v, Element* e);
void img_window_changed(View* v, Element* e);
void img_x_free(View* v, ElX* x);
bool images_flush(View* v);
void images_free(View* v);
ImgRes* image_get(View* v, Str url, bool start);
Str image_jpeg(void* v, const Surface* s);
bool image_lossy(void* v, const Surface* s);
SvgDoc* image_external(View* v, Str url);
Surface* image_surface(View* v, ImgRes* r, f32* w, f32* h, f32* ratio);
Surface* image_as_stored(ImgRes* r, f32* w, f32* h, f32* ratio);
bool img_replaced(View* v, Element* e, ReplacedInfo* out);
void img_paint(View* v, Element* e, Canvas* c, Rect r);
void media_ui_paint(View* v, Element* e, Canvas* c, Rect r);
bool res_ready(const ImgRes* r);
bool img_there(View* v, Element* e);
void images_lazy(View* v);
f64 images_frame(View* v, f64 now);
void favicon_load(View* v);
void css_images_scan(View* v, Box* b);

void frame_inserted(View* v, Element* e);
void frame_attr(View* v, Element* e);
void frame_removed(View* v, Element* e);
void frame_loaded(Page* child);
void frames_layout(View* v);
void frames_lazy(View* v);

typedef enum { OBJ_NONE, OBJ_LOADING, OBJ_IMAGE, OBJ_FRAME } ObjState;

void object_changed(View* v, Element* e);
void object_gone(View* v, ElX* x);
bool objects_flush(View* v);

void view_observe(View* v);
void view_unobserve(View* v);

void view_env(View* v);
bool view_prints(const View* v);
bool print_view_size(const Page* p, f32* w, f32* h);
bool print_holds(Page* p);
void print_drop(Browser* b);
void env_changed(Page* p, bool size);
void page_stir(Page* p);
bool view_dirty(View* v);
Color base_color(View* v);
bool view_wants_frame(View* v);
bool view_update(View* v);
void render(Page* top, f64 now);
Rect img_fit(View* v, Element* e, Rect r, f32 nw, f32 nh);
void node_dirty_layout(Node* n);
typedef struct Pictures Pictures;
void pictures_drop(Pictures* k);
Pictures* pictures_take(View* v, f64 since);
bool pictures_give(View* v, Pictures* k);
bool pictures_across(const Pictures* k, const Site* s);

typedef struct Swap {
    u8 type;
    bool by_page;
    bool same_origin;
    int entry;
    Str url;
} Swap;

void swap_out(Page* p, const Swap* s, Str* key, Str* id);
void swap_left(View* v);
void swap_stays(Page* p);
void swap_in(Page* p);
bool swap_due(const View* v);
void swap_reveal(View* v);
Str navigation_uuid(void);
void pictures_free(View* v);
bool pictures_hold(const View* v);
bool pictures_still(const View* v, Canvas* c);
bool pictures_due(const View* v);
void pictures_frame(View* v);
bool pictures_size(const View* v, const Element* e, ReplacedInfo* o);
void pictures_paint(View* v, Element* e, Canvas* c, Rect r);
void view_scroll(View* v, f32 x, f32 y);
void view_fragment(View* v, bool focus);
Element* view_find_fragment(View* v, Str frag);
void page_view_size(Page* p, f32* w, f32* h);
void render_hooks(View* v, LayoutHooks* lh, PaintHooks* ph);
bool view_prefers_dark(const View* v);
bool view_darkens(const View* v);
bool frame_smooth(View* v, f64 now);
bool scroll_now(View* v, Element* e, f32 x, f32 y);
void scroll_free(View* v, Element* e, f32 x, f32 y, bool smooth);
Rect scrollport(View* v, Box* s);
Rect scroll_target(Box* b);

void autofocus_wish(View* v, Element* e);
void autofocus_flush(Page* top);

void anchoring_moved(View* v, Element* e);
void anchoring_hold(View* v, bool all);
void anchoring_refocus(View* v);
void anchoring_layout(View* v);
void anchoring_drop(View* v, const Node* n);

void scrolled_by(View* v, Element* e, f32 dx, f32 dy);
ScrollState scroll_state_of(void* ud, Element* e);
void scroll_states_update(View* v);
void scroll_state_drop(View* v, const Element* e);

void scroll_snapped(View* v, Element* e, f32 x, f32 y, bool smooth, int way_x, int way_y);
bool snap_wanted(View* v, Element* e);
void snap_settle(View* v, Element* e, f32 dx, f32 dy);
void snap_layout(View* v);

void ui_new(View* v);
void ui_free(View* v);
void ui_rest(View* v);
void ui_woken(Page* top);
void focus_lost(View* v, Element* e);
void focus_fragment(View* v, Element* e);
void focus_moved(View* v, Node* n, Node* parent);
bool away_commit(Nav* n);
void away_end(Page* p);
bool away_goes(Page* p, Str url, HistMode m);
bool away_close(Page* p);
bool away_drag(Page* top, const MouseInfo* m, u32* frame, Buf* at);
bool away_left(const Nav* n);
bool away_paint(Page* p, Canvas* c, Rect r);
void away_size(Page* p, int w, int h);
bool away_waits(const Page* p);
void away_travel(Page* p, int to);
void away_root_gone(Page* p);
void away_reveal(Page* root);
int page_find_look(Page* p, Str text, bool match_case, int* index);
int away_nframes(const Page* p);
Page* away_frame(const Page* p, int i);
void history_entry_elsewhere(Page* p, Str url, bool replace);
bool nav_leave(Nav* n);
void nav_say_referrer(View* v, const Nav* n);
Page* page_stand_in_new(Browser* b, Page* parent, Str origin);
void page_blank(View* v);
void page_stands_for(Page* p, Str origin);
void ui_page_free(Page* p);
void touch_pack(Buf* out, const TouchInfo* t);
bool touch_unpack(Str in, TouchInfo* t);
void ui_hooks(View* v, LayoutHooks* l, PaintHooks* p);
void ui_paint_opts(View* v, PaintOpts* o);
void ui_overlay(View* v, Canvas* c);
bool ui_tick(Page* top, f64 now);
f64 ui_wake(Page* top);
void ui_frame(View* v);

typedef enum {
    PROF_OTHER,
    PROF_WAIT,
    PROF_NET,
    PROF_PARSE,
    PROF_SCRIPT,
    PROF_STYLE,
    PROF_LAYOUT,
    PROF_SHEETS,
    PROF_IMAGES,
    PROF_FONTS,
    PROF_SCAN,
    PROF_OBSERVERS,
    PROF_PAINT,
    PROF_COUNT
} ProfKind;

typedef enum {
    MARK_RESPONSE,
    MARK_COMMIT,
    MARK_LAYOUT,
    MARK_CONTENT,
    MARK_LOAD,
    MARK_COUNT
} ProfMark;

void prof_reset(void);
void prof_enter(ProfKind k);
void prof_leave(void);
void prof_mark(ProfMark m);
void prof_script_start(JSRuntime* rt);
void prof_script_stop(void);
void prof_script_sample(JSRuntime* rt);
void prof_record(bool on);
bool prof_scripts(void);
const char* prof_name(ProfKind k);
void record_enter(ProfKind k, int depth);
void record_leave(int depth);
void record_sample(JSRuntime* rt, ProfKind in, int depth);

void preload_link(View* v, Element* e);
void preload_scan(View* v);
void preload_header(View* v, Str links);
bool preloads_run(View* v);
void preloads_free(View* v);
bool preload_take(View* v, Req* q, const NetFetch* f);
void preload_leave(Req* q);
NetResponse* resp_copy(const NetResponse* r);
void resp_free(NetResponse* r);
#define ACTIVATION_USED (-1e15)
void view_activated(View* v);

void view_keep_site(View* v, bool always);
void nav_keep_sites(const Nav* n, View* old, View* v);
void page_keep_site(const Page* p);
void page_scrolled_by_user(const Page* p);

/**
 * Tell whether the load of a document is not over: its load event has not ended.
 * @param v (const View*)
 * @return (bool)
 */
static inline bool view_incomplete(const View* v) { return v->stage != ST_LOADED || v->completing; }

bool img_loading_counts(View* v, Element* e);
bool img_dims_count(View* v, Element* e);
Str srcset_choose(View* v, Str set, Str sizes, Str src, f32* density);

void near_limits(const View* v, u8 beyond, NetFetch* f);
void near_ask(void* ud, const NetNear* q);
void near_answered(Browser* b, u32 ticket, u32 granted);
void near_forgo(Browser* b, u32 view);

void view_forgo(View* v);
bool view_engaged(const View* v);

int csp_peek(View* v, Str dest, Str url, Str nonce, Str integrity);
bool csp_next_hop(Str* rest, Str* one);
bool csp_evals(const Csp* c);
bool csp_allows(const Csp* c, Str dest, Str url, bool redirected);
Csp* csp_add(Csp* c, Str text, const Url* self, bool report_only, bool meta);
Csp* csp_of(const NetResponse* r);
CspWorker csp_worker(Csp* c);
void csp_meta(View* v, Str content);
bool page_discreet(const Page* p, Str address);
EmbedMode headers_embed(const Headers* h);
bool headers_isolate(const Headers* h);
bool frame_bare(const Page* p);
Str partition_of(Page* p, bool bare);
void mask_draw(Page* p);
u64 mask_of(const Browser* b, Str site);
bool view_foreign(const View* v, Str url);
void nav_tidy(const Page* p, bool by_page, Url* u);
Str nav_shown(const Page* p, Str url, Arena* a);
Page* target_page(Page* from, Str url, Str target);
bool csp_url(View* v, Str dest, Str url, Element* e, bool parser, Str asked);
bool csp_worker_url(View* v, const CspWorker* who, Str dest, Str url, Str asked);
bool csp_base(View* v, Str url);
bool csp_form(View* v, Str url);
bool csp_ancestors(const Csp* c, Page* up, bool* said);
bool csp_sandbox(const Csp* c, Str* flags);
bool csp_public(const Csp* c);
bool csp_upgrade(const Csp* c, Str url, Buf* out);
u32 sandbox_parse(Str flags);
u32 sandbox_both(u32 a, u32 b);

/**
 * Is the page sandboxed without this allow- flag?
 * @param p (const Page*)
 * @param flag (u32)
 * @return (bool)
 */
static inline bool sandboxed(const Page* p, u32 flag) {
    return (p->sandbox && !(p->sandbox & flag)) || (p->csp_sandbox && !(p->csp_sandbox & flag));
}

bool page_next_feature_open(Page* p, Str feature, Str url);

/**
 * Copy a string that drop_own frees; a null one stays null.
 * @param s (Str)
 * @return (Str)
 */
static inline Str own(Str s) { return s.p ? (Str){str_dupz(s), s.n} : (Str){0}; }

/**
 * Replace the owned string *d by a copy of s, which may point into it.
 * @param d (Str*)
 * @param s (Str)
 * @return (void)
 */
static inline void set_own(Str* d, Str s) {
    Str c = own(s);
    free((char*)d->p);
    *d = c;
}

/**
 * Free an owned string and make it null.
 * @param d (Str*)
 * @return (void)
 */
static inline void drop_own(Str* d) {
    free((char*)d->p);
    *d = (Str){0};
}

/**
 * Tell whether v is still the document its page shows; check it after anything that ran script.
 * @param v (const View*)
 * @return (bool)
 */
static inline bool live(const View* v) {
    return v && !v->dead && !v->resting && !v->p->dead && v->p->v == v;
}

/**
 * Return the view of a document, or NULL when it is shown nowhere.
 * @param d (const Document*)
 * @return (View*)
 */
static inline View* view_of(const Document* d) { return d ? d->view : NULL; }
#endif
