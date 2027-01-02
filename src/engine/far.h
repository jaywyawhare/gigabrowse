#ifndef ENGINE_FAR_H
#define ENGINE_FAR_H
#include "internal.h"
#include "far_scene.h"
#include "sandbox.h"
#include "pack.h"

typedef enum FarMessage {
    FM_HELLO,
    FM_START,
    FM_HISTORY,
    FM_VIEW,
    FM_CLOSE,
    FM_FORGET,
    FM_SHEET,
    FM_SURFACE,
    FM_MEDIA,
    FM_CACHES,
    FM_PAINTED,
    FM_MOUSE,
    FM_KEY,
    FM_TEXT,
    FM_SOCKET_NEWS,
    FM_CALL,
    FM_HEAD,
    FM_DATA,
    FM_SENT,
    FM_DONE,
    FM_ANSWER,
    FM_STAND_IN,
    FM_SW_GO,
    FM_SW_LEFT,
    FM_SW_PUSH,
    FM_SW_NOTICED,
    FM_SW_PERMITS,
    FM_SW_MORE,
    FM_FETCH,
    FM_CANCEL,
    FM_SOCKET,
    FM_READ,
    FM_ASK,
    FM_TELL,
    FM_GO,
    FM_ENTRY,
    FM_FRAME,
    FM_STATE,
    FM_RESULT,
    FM_CONTEXT,
    FM_OPENED,
    FM_ICON,
    FM_SW_SAYS,
    FM_PART,
    FM_FONT_ASK,
    FM_FONT_GIVE,
    FM_COUNT
} FarMessage;

typedef struct FmHello {
    Str secret;
    Str push;
    bool webgpu, driven;
    u64 mask;
} FmHello;

typedef enum { FAR_SHEET_MAIN, FAR_SHEET_FRAMES, FAR_SHEET_COMMON, FAR_SHEETS } FarSheet;

typedef struct FmSheet {
    u32 which;
    Str css;
} FmSheet;

typedef struct FmForget {
    Str site;
} FmForget;

typedef struct FmOpened {
    u32 number;
    Str target;
} FmOpened;

typedef struct FmIcon {
    u32 w, h;
    Str pixels;
} FmIcon;

typedef struct FmStart {
    Str url, referrer;
    u32 doc;
    u32 how;
    u32 x, y;
    u32 sandbox;
    bool discreet, anew;
    Str name;
    Str forms;
    u64 mask, services;
} FmStart;

typedef struct FmStandIn {
    Str url, name;
} FmStandIn;

typedef struct FmSwGo {
    u64 id;
    Str url, method, referrer, policy, client, origin;
    Str headers;
    u32 how;
    Str body;
} FmSwGo;

typedef enum { FAR_SW_NONE, FAR_SW_HEAD, FAR_SW_DATA, FAR_SW_END, FAR_SW_SAYS } FarSwSay;

typedef struct FmSwSays {
    u64 id;
    u32 what;
    Str bytes;
} FmSwSays;

typedef struct FmSwPush {
    Str key, scope, data;
    bool has;
} FmSwPush;

typedef struct FmSwNoticed {
    u32 id, event;
} FmSwNoticed;

typedef struct FmHistory {
    u32 at;
} FmHistory;

typedef struct FmView {
    u32 w, h, dpr, zoom;
    u32 text;
    bool darken, dark, shown, focused, less_motion, more_contrast, sparing, paced;
    Str locale;
    Str language;
} FmView;

typedef struct FmSurface {
    u32 w, h;
    IpcShared pixels;
} FmSurface;

typedef struct FmMedia {
    u32 codecs;
    IpcShared channel;
} FmMedia;

typedef struct FmNothing {
    bool unused;
} FmNothing;

typedef struct FmMouse {
    u32 number;
    u32 what;
    u32 x, y, dx, dy, wheel_x, wheel_y, screen_x, screen_y;
    u32 button, buttons, detail, mods;
} FmMouse;

typedef enum { FAR_MOVE, FAR_DOWN, FAR_UP, FAR_WHEEL, FAR_LEAVE, FAR_MOUSE_COUNT } FarMouse;

typedef struct FmKey {
    Str key, code;
    u32 keycode, mods;
    bool down;
} FmKey;

typedef struct FmText {
    Str text;
    bool composing;
} FmText;

typedef enum {
    FAR_EDIT,
    FAR_EVAL,
    FAR_FIND,
    FAR_FIND_CLEAR,
    FAR_TAB_OUT,
    FAR_TAB_IN,
    FAR_SCROLL_TO,
    FAR_KEY_TAKEN,
    FAR_PLACE,
    FAR_SETTLE,
    FAR_FRAGMENT,
    FAR_MAY_LEAVE,
    FAR_LEAVE_PAGE,
    FAR_RESTYLE,
    FAR_FORMS,
    FAR_ANSWERED,
    FAR_PERMITS,
    FAR_TRAIL,
    FAR_DRAG,
    FAR_LOGIN_AT,
    FAR_LOGIN_SEEK,
    FAR_LOGIN_FILL,
    FAR_CODE_FILL,
    FAR_CODE_PASTE,
    FAR_LOGIN_RESULT,
    FAR_FILL_AT,
    FAR_FILL,
    FAR_PRINT,
    FAR_LOCATED,
    FAR_NOTICED,
    FAR_PLAYER,
    FAR_PICK,
    FAR_UNFILL,
    FAR_READER,
    FAR_SHOT,
    FAR_STOP,
    FAR_SPELLED,
    FAR_SPELL_AGAIN,
    FAR_SPELL_FIX,
    FAR_TAKE_POINTER,
    FAR_PADS_LOOK,
    FAR_AUTHN_DONE,
    FAR_HOST,
    FAR_PIP_SIZE,
    FAR_UNRECORD,
    FAR_REST,
    FAR_RESTED,
    FAR_WAKE,
    FAR_KIN_IS,
    FAR_FRAME,
    FAR_SEEN,
    FAR_POSTED,
    FAR_PORT_IS,
    FAR_TIED,
    FAR_TAB,
    FAR_TOUCH,
    FAR_SEL_ENDS,
    FAR_SELECT_TO,
    FAR_CURSOR,
    FAR_CALLS
} FarCall;

typedef enum { TIE_HERE, TIE_AWAY, TIE_OVER } FarTieIs;

typedef struct FmCall {
    u32 number, what, a, b, c;
    Str text;
} FmCall;

typedef struct FmResult {
    u32 number, a, b;
    Str text;
} FmResult;

typedef struct FmBlock {
    u64 id;
    Str bytes;
} FmBlock;

typedef struct FmSent {
    u64 id, sent, total;
} FmSent;

typedef struct FmFetch {
    u64 id;
    Str url, origin, method, referrer, policy, integrity, dest;
    u32 mode, cred, redirect, cache, priority;
    u32 flags;
    u32 frame;
    Str top;
    Str about;
    u32 by;
    Str headers;
    Str body;
} FmFetch;

typedef struct FmSocket {
    u64 id;
    u32 what, code;
    bool binary, transport, barred;
    Str url, origin, top, protocols, data;
} FmSocket;

typedef struct FmSocketNews {
    u64 id, n;
    u32 what, code;
    bool flag;
    Str extensions, data;
} FmSocketNews;

typedef struct FmId {
    u64 id;
} FmId;

typedef struct FmRead {
    u64 id, n;
    bool less;
} FmRead;

typedef enum {
    FAR_COOKIES,
    FAR_STORE,
    FAR_DIALOG,
    FAR_CLIPBOARD,
    FAR_PERMISSION,
    FAR_REQUEST,
    FAR_PRINTED,
    FAR_NOTIFY,
    FAR_FILES,
    FAR_DB_READ,
    FAR_DB_LIST,
    FAR_RULES,
    FAR_LOCK,
    FAR_PADS,
    FAR_COOKIE_ACCESS,
    FAR_AUTHN,
    FAR_HOST_ASK,
    FAR_SW_LIST,
    FAR_SW_READ,
    FAR_SW_MAY,
    FAR_SW_NOTIFY,
    FAR_DEVICES,
    FAR_RECORD,
    FAR_RUMBLE,
    FAR_ASKS
} FarAsk;

typedef struct FarRumble {
    i32 pad;
    f32 strong, weak;
    u32 ms;
} FarRumble;

typedef enum {
    FAR_SET_COOKIE = FAR_ASKS,
    FAR_SET_STORE,
    FAR_DB_WRITE,
    FAR_DB_DROP,
    FAR_COPY,
    FAR_TITLE,
    FAR_STATUS,
    FAR_CONSOLE,
    FAR_OPEN,
    FAR_CLOSE,
    FAR_DOWNLOAD,
    FAR_SAVE,
    FAR_LOGIN_SENT,
    FAR_FILL_SENT,
    FAR_OUTSIDE,
    FAR_ASK_OVER,
    FAR_LOCATE,
    FAR_NOTICE_OVER,
    FAR_REFUSED,
    FAR_PLAYS,
    FAR_ATTENDS,
    FAR_ARTICLE,
    FAR_FOLLOW,
    FAR_SPELL,
    FAR_TIP,
    FAR_UNLOCK,
    FAR_SAY,
    FAR_PROTECTED,
    FAR_AUTHN_OVER,
    FAR_AUTHN_SIGNAL,
    FAR_PIP,
    FAR_SW_WRITE,
    FAR_SW_DROP,
    FAR_SW_UNNOTIFY,
    FAR_SW_OPEN,
    FAR_SW_FRONT,
    FAR_HOST_TELL,
    FAR_KIN,
    FAR_BOX,
    FAR_LOST,
    FAR_PASS,
    FAR_FOCUS,
    FAR_POST,
    FAR_PORT,
    FAR_STEP,
    FAR_PART,
    FAR_CHAIN,
    FAR_TIE_POST,
    FAR_TIE_CLOSE,
    FAR_REVEAL,
    FAR_TELLS
} FarTell;

#define FAR_CROSS 1u
#define FAR_BARRED 2u

typedef struct FmAsk {
    u32 what, n;
    u32 doc;
    Str a, top, b;
} FmAsk;

typedef struct FmAnswer {
    bool ok;
    Str text;
} FmAnswer;

typedef struct FmGo {
    Str url, method, type, referrer, policy;
    u32 how;
    u32 steps;
    u32 doc;
    u32 sandbox;
    bool anew;
    bool held;
    bool by_user;
    u32 number, serial;
    u32 tie;
    Str body;
} FmGo;

typedef struct FarAddress {
    u32 number, serial;
} FarAddress;

typedef enum { KIN_ISOLATES = 1, KIN_EMBED = 2, KIN_KEYED = 8 } FarKinIs;

typedef struct FarNode {
    u32 serial, up;
    u32 child;
    u32 is;
    bool named;
    Str name, origin, features;
} FarNode;

typedef struct FarKin {
    u32 number;
    FarAddress in;
    u32 is, n;
    bool fills;
    bool bare;
    Str origin, features, name;
    Str allow, src;
    FarNode* p;
} FarKin;

typedef struct FarKins {
    u32 tab, w, h;
    Str bare;
    u32 n;
    FarKin* p;
} FarKins;

typedef struct FarBox {
    u32 w, h;
    f32 zoom;
    bool shown, dark;
    Rect seen;
    u32 sandbox;
    bool fills;
    Str name, allow, src;
} FarBox;

typedef struct FarPass {
    u32 event;
    f32 x, y;
} FarPass;

typedef struct FarPosted {
    FarAddress from;
    Str origin, want, bytes;
} FarPosted;

typedef struct FarHole {
    u32 serial;
    Mat at;
    Rect clip;
    f32 alpha;
    bool over;
} FarHole;

typedef struct FarHoles {
    u32 n;
    FarHole* p;
} FarHoles;

typedef enum {
    NEWS_LOADED,
    NEWS_CRASHED,
    NEWS_GO,
    NEWS_ENTRY,
    NEWS_FOCUS,
    NEWS_WHEEL,
    NEWS_REVEAL,
    NEWS_FILLS
} FrameNews;

typedef enum { TAB_LOOK, TAB_GO, TAB_CLEAR, TAB_DOS } FarTabDo;

void far_pack_kins(Pack* p, FarKins* k);
void far_pack_kin(Pack* p, FarKin* k);
void far_pack_box(Pack* p, FarBox* b);
void far_pack_pass(Pack* p, FarPass* x);
void far_pack_posted(Pack* p, FarPosted* x);
void far_pack_holes(Pack* p, FarHoles* h);

enum { FAR_FIND_COUNT = 4 };

enum { FAR_NODES_MAX = MAX_FRAMES, FAR_KINS_MAX = 300, FAR_HOLES_MAX = 200 };

#define FAR_ELSEWHERE "elsewhere: "
#define FAR_NOWHERE "nowhere"
#define FAR_WAY "far-way:"

typedef struct FmEntry {
    Str url;
    u32 at;
    u32 doc;
} FmEntry;

typedef struct FmState {
    bool loading, typed, dark, fullscreen, writes, chosen;
    bool code;
    u32 types;
    u32 progress;
    u32 cursor, doc;
    u32 x, y, w, h;
} FmState;

typedef struct FmContext {
    u32 x, y;
    bool editable, misspelled, table;
    Str link, image, selection;
} FmContext;

enum { FAR_BLOCK_MAX = 512 << 10, FAR_PARTS_MAX = 128 << 20, FAR_DOCUMENT = 0 };

/**
 * Return the bits of a number, for a message.
 * @param f (f32)
 * @return (u32)
 */
static inline u32 far_bits(f32 f) {
    u32 v;
    memcpy(&v, &f, sizeof v);
    return v;
}

/**
 * Return the finite number that has these bits, 0 for any other.
 * @param v (u32)
 * @return (f32)
 */
static inline f32 far_real(u32 v) {
    f32 f;
    memcpy(&f, &v, sizeof f);
    return isfinite(f) ? f : 0;
}

Str far_send_parts(IpcChannel* c, Str bytes);

typedef struct Far Far;
typedef struct FarRequest FarRequest;
typedef struct FarSocket FarSocket;

typedef struct FarGuest {
    Str site;
    bool top;
} FarGuest;

typedef struct FarProcess {
    Browser* b;
    struct FarProcess* next;
    SbProcess* process;
    SbIdentity who;
    Buf site, top_site;
    VEC(FarGuest) guests;
    VEC(char*) tops;
    VEC(FarRequest*) requests;
    VEC(FarSocket*) sockets;
    Buf parts;
    Buf now;
    VEC(Far*) pages;
    const Sheet* common;
    struct FarMedia* media;
    int holds;
    bool tabbed;
    bool sw_listed;
    int depth;
    bool lost;
} FarProcess;

typedef struct FarWait {
    struct FarWait* before;
    FmResult result;
    Buf text;
    u32 number;
    bool done;
} FarWait;

typedef struct FarAuthn {
    u32 here, there;
} FarAuthn;

typedef struct FarPicture {
    u32 number;
    struct MediaFrame* f;
} FarPicture;

typedef struct FarScene {
    SceneMap map;
    u64 salt;
    u32 seen;
    u32 top;
    bool pending;
    bool told, looks;
    int streak;
    f64 news_at;
    Buf copy;
    VEC(FarPicture) held;
    VEC(PagePart) parts;
} FarScene;

struct Far {
    Page* p;
    FarProcess* pr;
    u32 number, doc;
    IpcShm shared;
    u32 w, h;
    FarScene scene;
    bool any;
    bool busy;
    bool attends;
    bool asked;
    bool choosing;
    bool reads;
    bool leaving;
    bool spent;
    FmState state;
    f32 x, y;
    Str title;
    f64 acted;
    f64 clipboard_until;
    f64 counted, launched;
    u32 tabs, saves;
    u32 spell_as, spell_of;
    int sheets, checked, pictured;
    bool pictures;
    struct PdfDoc* picture_file;
    f64 held;
    u32 calls;
    struct FarWait* waits;
    Buf chosen;
    Buf plays;
    bool paced;
    f64 plays_at;
    bool locked;
    bool lock_free;
    VEC(FarAuthn) authn;
    u32 frame;
    u64 asked_by;
    bool landed;
    bool moved;
    bool told_seen;
    Rect seen;
    int at;
    Buf kin;
    FmMouse events[32];
    u32 nevents;
    Arena holes_mem;
    FarHoles holes;
    f64 kin_since;
    u32 kin_said;
    struct FarTab* tab;
    bool pip;
    f64 pip_asked;
    u32 records;
};

Far* far_root(const Far* f);
Far* far_up(const Far* f);
Far* far_in(const Far* f, u32 frame);
PageHost* far_host(const Far* f);
PermState far_permission(const Far* f, u32 what);
Str far_top_origin(const Far* f);

typedef struct FarGuestAsk {
    u32 page, frame;
    u64 id;
    Str referrer, policy, about;
    Str top;
    u32 way;
} FarGuestAsk;

bool far_frame_takes(FarProcess* pr, const FarGuestAsk* a, const NetResponse* r, NetRequest* q,
                     Buf* error);
void far_frame_unasked(FarProcess* pr, u32 page, u64 id);

typedef struct FarWay {
    u32 id, owner, frame;
    bool anew;
    Str url, method, type, body, referrer, policy, origin;
} FarWay;

typedef struct FarTab {
    u32 focus, over, dragged;
    bool clicked;
    int found;
    u32 last;
    VEC(FarWay) ways;
} FarTab;

FarTab* far_tab(Far* f);
void far_tab_free(Far* f);
bool far_on_path(const Far* f);
bool far_passed(Far* f, u32 frame, Str bytes);
bool far_focused(Far* f, u32 frame, Str bytes);
Far* far_numbered(const Page* top, u32 number);
Far* far_under(const Far* f, u32 frame, const MouseInfo* m);
void far_drag_over(Far* top, Far* f);
void far_post_all(Page* top, FmCall q);
u32 far_ticket(const Far* f, u32 ticket);
void far_answer(Page* top, u32 ticket, u32 granted);
void far_located(Page* top, const GeoFix* fix);
void far_unrecord(Page* top, u32 what);
bool far_typed(const Page* top);
bool far_attends(const Page* top);
bool far_take_pointer(Page* top);
Page* far_player(const Page* top);
const FarWay* far_way(const FarProcess* pr, u32 page, u32 frame, Str url);
bool far_bring(Far* f, Far* to, const FmAsk* m, FarPosted x, u32 serial);
bool far_frame_tell(Far* f, const FmAsk* m, bool* ok);
bool far_port_tell(FarProcess* pr, const FmAsk* m);
void far_tie(Far* by, Far* at);
bool far_tied(const Far* f);
void far_tie_moves(Far* old, Far* now);
void far_ties_end(const Far* f);
bool far_tie_tell(Far* f, const FmAsk* m, Str all);
void far_tie_goes(Far* f, const FmGo* m, Str body);
void far_ports_end(const FarProcess* pr);
bool far_frame_goes(Far* f, const FmGo* m, Str body);
void far_frame_entry(Far* f, const FmEntry* m);
void far_frame_state(Far* f, bool was_busy, bool was_filled);
void far_frame_left(Far* f);
bool far_frames_step(Page* top, f64 end);
f64 far_frames_wake(const Page* top);
void far_frames_view(Page* p);
void far_frames_drawn(Far* f, Surface* s);
int far_frames_still(Far* f, Str tail, Surface* s);
bool far_picture_new(Far* f, Str holes);
bool far_in_sight(const Far* f);
Page* far_typing(Page* top);
void far_place(const Far* f, f32* x, f32* y);
bool far_place_seen(const Far* f, Rect* r);
void far_mouse_send(Far* f, FmMouse m);
void far_keys_wait(Page* top);
bool far_tab_out(Page* top, bool forward);
void far_tab_step(Page* top, bool forward);
bool far_command(Page* top, Str cmd);
int far_find(Page* top, Str text, u32 how, int* index);
bool far_find_clear(Far* f, void* ud);
bool far_has_frames(const Page* top);
typedef bool (*FarEach)(Far* f, void* ud);
bool far_each(const Page* p, FarEach fn, void* ud);
bool far_in_tab_of(const FarProcess* pr, Str top, bool site);
FarProcess* far_frame_process(const Page* top, Str site);

bool far_send(Far* f, u32 id, const void* body);
bool far_send_process(FarProcess* pr, u32 id, u32 number, const void* body);
FarProcess* far_process(Browser* b, Str site);
Far* far_enter(FarProcess* pr, Page* p, u32 number);
void far_leave(Far* f);
Far* far_of(FarProcess* pr, u32 number);
bool far_scene_new(Far* f, u32 w, u32 h);
void far_scene_drop(Far* f);
bool far_scene_news(const Far* f);
void far_scene_look(Far* f);
bool far_scene_copy(const Far* f, Surface* to, Rect r);
void far_scene_taken(Far* f);
void far_scene_beat(Far* f, f64 at, f64 every);
const PagePart* far_scene_parts(const Far* f, int* n);
void far_scene_draw_parts(const Far* f, Surface* to);
void far_guest(FarProcess* pr, Str url, bool top);
IpcResult far_take(FarProcess* pr, int timeout_ms);
bool far_handle(FarProcess* pr, const IpcIncoming* in);
bool far_may_go(const Far* f, Str url);
void far_spell_asked(Far* f, const FmAsk* m);
void far_reader_said(Far* f, const FmAsk* m);
void far_host_said(Far* f, const FmAsk* m, Buf* out);
extern u32 far_asking;
bool far_acted(const Far* f);
bool far_fetch(FarProcess* pr, u32 number, const FmFetch* q);
void far_cancel(FarProcess* pr, u32 number, u64 id);
void far_read(FarProcess* pr, u32 number, const FmRead* q);
void far_keep_sites(Browser* b);
void far_notes_free(Map* m);
void far_forget(Browser* b, Str site);
bool far_serve(FarProcess* pr, u32 number, const FmAsk* q);
bool far_all_barred(const FarProcess* pr);
bool far_socket(FarProcess* pr, const FmSocket* q);
bool far_own_key(const FarProcess* pr, Str key, Buf* out);
bool far_dbs(FarProcess* pr, const FmAsk* q, Buf* out);
void far_dbs_keep(Browser* b);
void far_hold(FarProcess* pr, bool on);
bool far_sw_serve(FarProcess* pr, u32 number, const FmAsk* q, Buf* out);
bool far_sw_said(FarProcess* pr, const FmSwSays* m);
void far_caches_give(FarProcess* pr);
void far_caches_join(IpcHandle h, bool caches);
bool far_zone_file(const char* name, Buf* out);
void far_sw_keep(Browser* b);
void far_sw_more(FarProcess* pr);
void far_notice_read(Str text, u32 flags, WebNotice* n);
void far_sw_forget(Browser* b, Str site);
bool far_sw_asked(const IpcIncoming* in, Str parts);
void far_sw_install(void);
void far_dbs_forget(Browser* b, Str site);
void far_sockets_free(FarProcess* pr);
bool far_sockets_flush(FarProcess* pr);
bool far_speaks_for(const FarProcess* pr, Str of);
bool far_origin_of(const FarProcess* pr, Str origin);
bool far_is_top(const FarProcess* pr, Str of);
bool far_has_tab(const FarProcess* pr, Str top);
void far_requests_free(FarProcess* pr);
void far_watch(const FarProcess* pr);
void far_unwatch(const FarProcess* pr);
bool far_flush(FarProcess* pr);
bool far_owes(const FarProcess* pr);
void far_give_document(Far* f, NetRequest* r, Str head, Str body, bool done, Str error);

bool far_wants(const Page* p, const Url* url, int kind);
void far_commit(Page* p, Nav* n);
void far_drop(Page* p);
bool far_rest(Page* p);
bool far_rested(Page* p, Far* f);
bool far_frames_rested(Page* const* frames, size_t n);
void far_wake(Page* p, bool shown);
bool far_sleeps(Far* f);
void far_travel(Page* p, int at);
bool far_step(Page* p, f64 max_ms);
f64 far_next_wake(Page* p);
bool far_spelled(Page* p, u32 ticket, const SpellSpan* bad, size_t n);
bool far_may_leave(Page* p);
void far_view(Page* p);
void far_paint(Page* p, Surface* target, bool whole);
void far_mouse(Page* p, FarMouse what, const MouseInfo* m);
void far_key(Page* p, const KeyInfo* k, bool down);
void far_text(Page* p, Str text, bool composing);
void far_sheets(Page* p, bool changed);
void far_files(Page* p, const Str* paths, int n);
bool far_call(Page* p, FmCall q, FmResult* r, Buf* text, int timeout_ms);

void far_post(Far* f, FmCall q);

bool far_login_at(Page* p, LoginSpot* out);
bool far_fill_at(Page* p, FillSpot* out);
LoginFilled far_login_fill(Page* p, const LoginSpot* s, Str user, Str pass, bool fresh);
LoginFilled far_code_fill(Page* p, const LoginSpot* s, Str code);
bool far_code_paste(Page* p, const LoginSpot* s, Str code, Str whole);
int far_fill(Page* p, const FillSpot* s, const Str values[FILL__N]);
LoginResult far_login_result(Page* p, const LoginSent* s);
void far_fields_sent(Far* f, const FmAsk* m);
bool far_print_begin(Page* p, const PrintSetup* set);
bool far_print_loading(Page* p);
int far_print_layout(Page* p, const PrintSetup* set);
bool far_print_sheet(Page* p, int i, f32* w, f32* h);
void far_print_paint(Page* p, int i, Surface* target);
int far_print_pdf_step(Page* p, const bool* wanted, f64 budget, Buf* out);
void far_print_pdf_stop(Page* p);
void far_print_drop(Far* f);
void far_print_end(Page* p);

bool far_extent(Page* p, Rect* out);
bool far_fetch_images(Page* p);
void far_paint_part(Page* p, Rect part, f32 scale, Surface* target);

bool far_powers_ask(Far* f, const FmAsk* m, Buf* out, bool* ok);
bool far_powers_told(Far* f, const FmAsk* m);
bool far_unlock(Far* f, bool by_page);
bool far_authn_asked(Far* f, Str bytes);
void far_authn_end(Far* f);
bool far_record_asked(Far* f, Str bytes, Buf* out);
void far_devices_give(Far* f, Buf* out);
void far_record_end(const Far* f, u32 what);
void far_record_look(Far* f);
void far_record_tell(Page* p);
void far_authn_said(Far* f, const FmAsk* m, Str bytes);

void far_plays(Far* f, const FmAsk* m);
void far_pace(Page* top);
void far_pip_said(Far* f, const FmAsk* m);
void far_pip_end(Far* f);
bool far_media_info(const Page* p, AvInfo* out);
bool far_media_live(const Page* p);
void far_media_do(Page* p, AvDo what, f64 v);

typedef struct FarView FarView;

typedef struct FarPainter {
    SceneMap map;
    u32 made, top;
    u64 used, live;
    bool sent, told;
    bool late;
    bool dear;
    f64 sent_at;
} FarPainter;

void far_painter_drop(FarView* v);
void far_painter_into(FarView* v, u32 w, u32 h, IpcShm m);
bool far_painter_waits(FarView* v);
bool far_painter_holds(FarView* v);
f64 far_painter_wake(const FarView* v);
void far_painter_beat(FarView* v);
void far_painter_paint(FarView* v);
void far_plays_tell(void* ud);
void far_pip(void* ud, Element* e, struct MediaFrame* f);
bool far_pointer_lock(void* ud, bool on);
u32 far_pads(void* ud, PadState* out);
void far_rumble(void* ud, int pad, f32 strong, f32 weak, u32 ms);
bool far_storage_access(void* ud, Str embedded, Str top);
void far_say(void* ud, Str text);
int far_devices(void* ud, CaptureDevice* out, int max);
struct LiveSource* far_record(void* ud, const CaptureWish* wish);
void far_protected(void* ud);
bool far_authn(void* ud, struct AuthnAsk* a);
void far_authn_cancel(void* ud, u32 token);
void far_authn_signal(void* ud, const struct AuthnSignal* s);
void far_authn_answered(u32 token, Str bytes);
bool far_child_memory(const IpcIncoming* in);
u32 far_fields_called(Page* p, const FmCall* q, Str bytes, Buf* out);
void far_login_sent(void* ud, const LoginSent* s);
void far_fill_sent(void* ud, const FillSent* s);
u32 far_shot_called(Page* p, const FmCall* q, Str bytes, Buf* out);
u32 far_print_called(Page* p, const FmCall* q, Str bytes, Buf* out);
u32 far_reader_called(FarView* v, const FmCall* q, Str look);
void far_child_call(FarView* v, const FmCall* q, Str parts);
bool far_child_leaving(const IpcIncoming* in);

typedef struct FarWaiting {
    IpcIncoming* in;
    Buf parts;
} FarWaiting;

struct FarView {
    Page* p;
    u32 number;
    Surface target;
    Surface under;
    IpcShm shared;
    CanvasSum shown;
    FarPainter scene;
    bool dirty;
    bool discreet, attends;
    FmState state, told;
    Buf url;
    int at;
    int go;
    u32 go_doc;
    u32 doc, next_doc;
    u32 view;
    f64 attends_at;
    PadState pads[PADS];
    u32 there;
    f64 pads_at;
    Buf kin;
    bool kin_told;
    u32 over;
    u32 held;
    u32 focus;
    bool backwards;
    u32 tie;
    u64 document;
};

typedef struct FarChild {
    IpcChannel* c;
    Browser* b;
    Net* net;
    Buf parts;
    VEC(FarView*) views;
    VEC(FarWaiting) waiting;
    Sheet* sheets[FAR_SHEETS];
    const RendererHost* host;
    u32 made;
    u32 event;
    bool over;
} FarChild;

enum { FAR_MADE = 1u << 31 };

extern FarChild far_child;
NetElsewhere far_net(void);
void far_dbs_install(void);
void far_dbs_send(void);
bool far_dbs_threads(void);
void far_dbs_fetch(Str key);
FarView* far_view_of(u32 number);
FarView* far_view_at(Page* p);
u32 far_doc_now(const FarView* v);
bool far_child_pump(int timeout_ms);
bool far_child_feed(const IpcIncoming* in, Str parts);
Str far_clean(Str s, Buf* hold);
bool far_child_ask(const FarView* v, FmAsk q, Buf* out);
void far_child_tell(const FarView* v, u32 what, u32 n, Str a, Str b);
bool far_child_send(const FarView* v, u32 id, const void* body);
void away_install(void);
void away_kin(Str parts, Str rest);
void away_view_made(FarView* v);
void away_view_gone(void);
void away_tied(u32 number, const FmCall* q);
Page* away_back(u32 number);
bool away_stays(FarView* v);
bool away_called(FarView* v, const FmCall* q, Str bytes, FmResult* r);
void away_about(Page* c, Buf* out);
void away_report(FarView* v, bool now);
bool away_any(const Page* p);
void away_begin(FarView* v);
void away_still(const Surface* s, Buf* out);
void away_holes(const FarView* v, Buf* out);

void far_files_put(const Str* paths, int n, bool whole, Buf* out);
void far_files_get(Str bytes, Page* p, Element* input);
bool far_drag(Page* p, const MouseInfo* m, int phase, const Str* paths, int n, Str text);
bool far_dragged(Page* p, const FmCall* q, Str bytes, u32* frame, Buf* at);
#endif
