#ifndef SHELL_PRIV_H
#define SHELL_PRIV_H
#include "engine.h"
#include "filekind.h"
#include "image.h"
#include "match.h"
#include "split.h"
#include "appinfo.h"
#include "keys.h"
#include "links.h"
#include "permit.h"
#include "words.h"

typedef struct HistEnt {
    char *url, *title;
    f64 last;
    u32 visits, typed;
    Pairs pairs;
} HistEnt;

typedef struct Bookmark {
    char *url, *title;
    u8 level;
    bool shut;
    u64 id;
} Bookmark;

typedef enum { DL_ACTIVE, DL_DONE, DL_FAILED, DL_CANCELED, DL_HELD, DL_STOPPED } DlState;

typedef struct Download {
    char *url, *path, *part, *err;
    i64 got, total;
    u8 state;
    f64 t0, when;
    NetRequest* req;
    int fd;
    f64 painted;
    bool unnamed;
    int tab;
    int jar;
    bool chosen;
    char* sent;
    char* guid;
    bool said, said_over;
    char* origin;
    char* host;
    FileVerdict verdict;
    u32 judging;
    i64 base;
    char* tag;
    bool offer;
    char* top;
    bool once;
    bool repost;
    bool queued;
    char* ctype;
    Buf post;
    bool paused;
    bool single;
    struct Ranges* ranges;
    struct DlLogin* login;
    f64 rate;
    f64 round;
    i64 was;
} Download;

typedef struct SessTab {
    char *url, *title;
    char* home;
    char* home_title;
    bool pinned;
    int space;
    int mate;
    f64 seen;
    int folder;
    VEC(PageStop) trail;
    int at;
    char* name;
    bool reader;
    int jar;
    int fav;
    bool quiet;
    f64 till;
    int live;
    u64 entry;
    u8 entry_state;
    u64 id;
    u32 ground;
} SessTab;

typedef struct SessFolder {
    char* name;
    int space, at;
    bool shut;
    int up;
    f64 till;
    bool quiet;
    int live;
    u64 id;
} SessFolder;

typedef struct SessSplit {
    int tab[PANE_MAX];
    SplitPlan plan;
} SessSplit;

typedef struct SessWin {
    Rect frame;
    int active, space;
    bool zoomed;
    VEC(SessTab) tabs;
    VEC(SessSplit) splits;
    VEC(SessFolder) folders;
    bool same;
} SessWin;

typedef VEC(SessWin) Session;

typedef enum { THEME_AUTO, THEME_LIGHT, THEME_DARK } ThemePref;

typedef enum { TEXT_SMALL, TEXT_NORMAL, TEXT_LARGE } TextPref;

#define SPACE_ICON 40

typedef struct Space {
    char* name;
    u8 color, color2;
    int jar;
    char icon[SPACE_ICON];
    u16 lock;
    bool open;
    f64 used;
    u32 agents;
    u64 id;
} Space;

typedef struct Fav {
    int id;
    char *url, *title;
    int jar;
} Fav;

#define FAV_MAX 12

#define SPACE_MAX 9
#define SPACE_COLORS 8

#define START_MAX 12

typedef struct StartPin {
    char* url;
    int slot;
} StartPin;

#define READER_SIZE 2

typedef enum { FONT_SITE, FONT_SANS, FONT_SERIF, FONT_MONO, FONT__N } BoostFont;

#define BOOST_TEXT_LOW 70
#define BOOST_TEXT_HIGH 200

typedef enum { WIDTH_SITE, WIDTH_WIDE, WIDTH_MEDIUM, WIDTH_NARROW, WIDTH__N } BoostWidth;

typedef struct Boost {
    bool dark;
    u8 font, width;
    int text;
    VEC(char*) hidden;
    Sheet* hiding;
} Boost;

typedef struct PrintWish {
    u8 paper;
    u8 margins;
    bool headers, grounds, two_sided, on_paper;
    f32 margin[4];
} PrintWish;

typedef struct Settings {
    int engine;
    bool bookmarks_bar, restore;
    u8 theme;
    bool sidebar;
    bool side_hidden;
    f32 side_w;
    bool block;
    bool tab_recent;
    VEC(Space) spaces;
    Map unblocked;
    u8 text;
    bool compact;
    bool clock;
    VEC(StartPin) pins;
    Map unlisted;
    int reader_theme;
    int reader_size;
    bool reader_sans;
    u8 sleep;
    Map awake;
    Map boosts;
    Rect pip;
    bool danger;
    bool danger_fresh;
    bool lists_fresh;
    Map list_extras;
    Map trusted;
    bool vault_offer;
    u8 vault_lock;
    u8 gen_length, gen_kinds;
    bool gen_plain;
    bool spelling;
    char language[8];
    bool autofill;
    bool autofill_keep;
    char dns[256];
    char dns_past[1024];
    char proxy[256];
    char translate_url[200];
    char translate_agreed[200];
    Map jar_proxies;
    bool no_follow;
    bool webgpu;
    PrintWish print;
    u8 updates;
    bool handoff;
    bool stays;
    u8 keys;
    VEC(KeyChoice) key_choices;
    bool keys_asked;
    u8 links;
    LinkRules rules;
    char quick_key[40];
    f32 quick_w, quick_h;
    VEC(Fav) favs;
    int jar_top;
    u8 archive;
    u8 tidy_after;
    bool same_tabs;
    bool keep_copies;
    bool keep_told;
    bool agents;
    bool only_encrypted;
    u8 save_energy;
    bool phones;
    u8 dl_at_once, dl_speed;
} Settings;

typedef struct Profile {
    char* dir;
    int lock_fd;
    VEC(HistEnt*) hist;
    Map hist_ix;
    int hist_fd;
    size_t hist_lines;
    bool hist_scraps;
    VEC(Bookmark) marks;
    VEC(Download*) dls;
    Map zoom;
    Map icons;
    Settings set;
    u32 hist_gen, marks_gen;
    u32 set_gen;
    u32 set_shown;
    bool fresh;
    Map icon_urls;
    bool incognito;
    bool context;
    Grants* grants;
} Profile;

bool load_file(const Profile* p, const char* name, Buf* out);
f64 to_num(Str s);
f64 to_wall_ms(Str s);
void put_rec(Buf* b, int n, const Str* f);
void put_lines(const Profile* p, Buf* b, Buf* lines, bool quiet);
int next_rec(Buf* file, size_t* pos, Str* f, int max);

bool profile_open(Profile* p, const char* dir, bool* busy);
void profile_close(Profile* p);
bool profile_read(const Profile* p, const char* name, Buf* out);
bool profile_write(const Profile* p, const char* name, Str data);
u32 random_below(u32 n);
char* profile_path(const Profile* p, const char* name);
char* profile_default_dir(void);
void profile_visit(Profile* p, Str url, Str title, bool typed);
void profile_set_title(Profile* p, Str url, Str title);
Str profile_title(const Profile* p, Str url);
size_t profile_add_history(Profile* p, const HistEnt* v, size_t n, size_t* known);
void profile_forget(Profile* p, Str url);
void profile_clear_history(Profile* p);
typedef VEC(HistEnt*) HistList;
void profile_forget_where(Profile* p, bool (*pick)(const HistEnt*, void*), void* ud, HistList* out);
void profile_restore(Profile* p, HistList* l);
void hist_list_free(HistList* l);
void profile_forget_icons(Profile* p, const HistList* gone);
int profile_mark_find(const Profile* p, Str url);
void profile_mark_add(Profile* p, Str url, Str title, int at);
void profile_mark_del(Profile* p, int i);
void profile_save_marks(Profile* p);
void profile_save_settings(Profile* p);
void profile_settings_text(const Profile* p, Buf* out);
void profile_setting_line(Profile* p, const Str* f, int n);
Profile profile_plain(void);
u64 id_of(Str s);
void profile_merge_history(Profile* p, const HistEnt* v, size_t n);
void dns_apply(void);
void dns_apply_to(Browser* b);
void dns_sign_in(void);
f64 dns_turn(f64 now);
struct Tab;
extern bool proxy_fixed;
void proxy_choose(Settings* s, int jar, Str how);
void proxies_free(Settings* s);
void proxies_apply(void);
void proxy_go_without(void);
void proxy_hold(Browser* b, int jar);
void proxy_failed(struct Tab* t, Str err);
void proxies_pump(void);
bool profile_file_read(const Profile* p, const char* name, Buf* out);
bool profile_file_write(const Profile* p, const char* name, Str data);
void profile_save_downloads(Profile* p);
void profile_save_history(Profile* p);
void saving_begin(void);
void saving_unread(void);
void saving_done(const char* name, int why);
bool saving_again(void);
f64 saving_pump(f64 now);
void profile_set_zoom(Profile* p, Str host, f32 z);
f32 profile_zoom(const Profile* p, Str host);
void profile_icon_urls_clear(Profile* p);
const Surface* profile_icon(Profile* p, Str url);
void profile_set_icon(Profile* p, Str url, const Surface* s);
u64 stable_hash(Str s);
void session_save(Profile* p, const Session* s);
void session_load(Profile* p, Session* out);
void session_free(Session* s);
void session_put(Profile* p, Buf* b, const Session* s);
void session_parse(const Profile* p, Buf* text, Session* out);
Str url_host_of(Str url);
Str url_site_of(Str url);

/**
 * Tell whether an address is one of the web.
 * @param url (Str)
 * @return (bool)
 */
static inline bool url_of_web(Str url) {
    return str_starts(url, S("https://")) || str_starts(url, S("http://"));
}

typedef struct FieldState {
    char* text;
    u32 n, caret, anchor;
} FieldState;

typedef struct TextField {
    Buf text;
    u32 caret, anchor;
    u32 mark_a, mark_b;
    VEC(FieldState) undo, redo;
    u8 last_op;
    f32 scroll;
    f64 blink0;
} TextField;

void field_free(TextField* f);
void field_set(TextField* f, Str s, bool select_all);
void field_insert(TextField* f, Str s);
void field_mark(TextField* f, Str s, u32 sel_a, u32 sel_b);
void field_unmark(TextField* f);
bool field_command(TextField* f, const char* cmd);
Str field_selection(const TextField* f);
void field_select(TextField* f, u32 anchor, u32 caret);
void field_word_at(const TextField* f, u32 off, u32* a, u32* b);
u32 off8_from16(Str s, size_t u16_off);

typedef struct SearchEngine {
    const char *name, *url;
} SearchEngine;

extern const SearchEngine search_engines[];
extern const int nsearch_engines;

typedef enum { OMNI_EMPTY, OMNI_URL, OMNI_SEARCH } OmniKind;

OmniKind omni_classify(Str in, int engine, Buf* url);
OmniKind omni_search(Str in, int engine, Buf* url);

typedef enum {
    SUG_SEARCH,
    SUG_URL,
    SUG_HISTORY,
    SUG_BOOKMARK,
    SUG_TAB,
    SUG_CMD,
    SUG_FOLDER,
    SUG_SITE,
    SUG_KEPT
} SugKind;

typedef struct Suggest {
    u8 kind;
    char *title, *url;
    int tab;
    f64 score;
    char* note;
} Suggest;

#define SUG_MAX 8

typedef struct Omnibox {
    Suggest s[SUG_MAX];
    int n, sel;
    bool open;
    char* typed;
} Omnibox;

void omni_update(Omnibox* o, Profile* p, Str input, bool complete, Buf* completion);
void omni_clear(Omnibox* o);
#define OMNI_FIRST 1000
void omni_offer(Omnibox* o, SugKind k, Str title, Str url, int id, f64 score);
bool omni_match(Str title, Str url, Str q);

typedef struct UrlDisplay {
    Str pre, host, rest;
} UrlDisplay;

UrlDisplay omni_display(Str url);

bool pages_build(Profile* p, Page* pg, Document* d, Str url);
void pages_error(Page* pg, Document* d, Str url, Str err);
void pages_source(Page* pg, Document* d, Str url, Str src);
void pages_message(Page* pg, Document* d, Str title, Str text);
bool pages_is_new_tab(Str url);

void base64_put(Str s, Buf* o);

typedef enum {
    LIB_HISTORY,
    LIB_BOOKMARKS,
    LIB_DOWNLOADS,
    LIB_PASSWORDS,
    LIB_KEYS,
    LIB_PASSKEYS,
    LIB_SEARCHES,
    LIB_AUTOFILL,
    LIB_ARCHIVE,
    LIB_SYNC,
    LIB_SIGNINS,
    LIB_PHONE,
    LIB__N
} LibraryKind;

void pages_touch(LibraryKind k);
bool pages_shown(LibraryKind k);
void pages_refresh(void);
bool history_forget(Str url, bool site);
void history_back(void);
void pages_history_erased(void);
void pages_downloads_erase(void);
bool pages_live(Str url);

typedef struct Theme {
    bool dark;
    Color bg, tab, tab_edge, text, dim, faint, hover, press, field, field_edge, field_hot, line,
        card, card_edge, shadow, accent, on_accent, select, ok, bad, mark;
    Color rest;
    Color link;
    Color fill, on_dim;
    Color low;
    f32 tall;
} Theme;

f32 color_lum(Color c);
Color color_over(Color ground, Color c);
f32 color_contrast(Color c, Color ground);
Color color_fit(Color c, const Color* grounds, int n, f32 want);
Color pill_color(const Theme* t);
Color tile_color(const Theme* t);
Color chosen_color(const Theme* t, bool strong);
Color chosen_text(const Theme* t, bool strong);
Color on_bad(const Theme* t);
Color raised_color(const Theme* t);
Color switch_off_color(const Theme* t);
Color switch_knob_color(const Theme* t, bool on);
void theme_fit(Theme* t, Color ground, bool bar);
void theme_edges(Theme* t);
Theme ui_palette(bool dark, bool active, Color accent);
Theme ui_theme(bool dark, bool active, Color accent);

void habits_tell(void);
void language_choose(const char* tag);
void habits_language(void);
bool habits_country_name(Str code, Buf* out);
bool habits_country_code(Str name, char out[3]);

typedef enum {
    IC_BACK,
    IC_FORWARD,
    IC_RELOAD,
    IC_STOP,
    IC_PLUS,
    IC_CLOSE,
    IC_LOCK,
    IC_UNLOCK,
    IC_WARN,
    IC_GLOBE,
    IC_SEARCH,
    IC_STAR,
    IC_STAR_FULL,
    IC_DOWNLOAD,
    IC_CLOCK,
    IC_UP,
    IC_DOWN,
    IC_FILE,
    IC_FOLDER,
    IC_TAB,
    IC_MORE,
    IC_INFO,
    IC_CHECK,
    IC_ARROW_UPLEFT,
    IC_SIDEBAR,
    IC_SHIELD,
    IC_SHIELD_OFF,
    IC_PIN,
    IC_SPLIT,
    IC_EXPAND,
    IC_COMMAND,
    IC_COPY,
    IC_MINUS,
    IC_COOKIE,
    IC_READER,
    IC_MENU,
    IC_KEY,
    IC_PERSON,
    IC_CARD,
    IC_MASK,
    IC_HOME,
    IC_WORK,
    IC_STUDY,
    IC_BOOK,
    IC_CART,
    IC_MUSIC,
    IC_TRAVEL,
    IC_CODE,
    IC_HEART,
    IC_ART,
    IC_GAME,
    IC_LEAF,
    IC_PLACE,
    IC_BELL,
    IC_CAMERA,
    IC_MICROPHONE,
    IC_WINDOWS,
    IC_SOUND,
    IC_PLAY,
    IC_PAUSE,
    IC_PIP,
    IC_PIP_BACK,
    IC_FEED,
    IC_SLIDERS,
    IC_SUN,
    IC_MOON,
    IC_HALF,
    IC_TRASH,
    IC_UNDO,
    IC_LINK,
    IC_PRINT,
    IC_SHARE,
    IC_PICTURE,
    IC_PEN,
    IC_KEYBOARD,
    IC_TEXT,
    IC_ZOOM_IN,
    IC_ZOOM_OUT,
    IC_ARCHIVE,
    IC_EYE_OFF,
    IC_SWAP,
    IC_OUT,
    IC_TIDY,
    IC_POWER,
    IC_BOLT,
    IC_LAYERS,
    IC_SYNC,
    IC_MARKDOWN,
    IC__N
} Icon;

Str ui_icon_path(Icon ic);
Str ui_icon_fill(Icon ic);
void ui_icon(Canvas* c, Icon ic, f32 cx, f32 cy, f32 size, Color col);

typedef struct TextStyle {
    f32 size;
    int weight;
    bool mono;
} TextStyle;

enum { TX_FADE, TX_CLIP, TX_CENTER = 2, TX_RIGHT = 4 };

f32 ui_text(Canvas* c, Rect box, Str s, TextStyle st, Color col, int flags);
f32 ui_text_w(Str s, TextStyle st);
f32 ui_text_x(Str s, TextStyle st, u32 off);
u32 ui_text_at(Str s, TextStyle st, f32 x);
int ui_wrap(Str s, TextStyle st, f32 width, int max, Str* out);
void ui_rrect(Canvas* c, Rect r, f32 rad, Color fill);
void ui_border(Canvas* c, Rect r, f32 rad, f32 px, Color col);
void ui_shadow(Canvas* c, Rect r, f32 rad, f32 dy, f32 sigma, Color col);
void ui_spinner(Canvas* c, f32 cx, f32 cy, f32 r, f64 t_ms, Color track, Color col);
void ui_ring(Canvas* c, f32 cx, f32 cy, f32 r, f32 frac, Color track, Color col);
Color col_a(Color c, f32 a);
Color col_hex(u32 rgb);
void size_text(Buf* b, i64 n);
int ui_icon_tone(const Surface* s);
void ui_app_icon(Canvas* c, f32 size);

typedef struct Win Win;
typedef struct Reader Reader;

#define SEEN_NEVER 1

#define FOLDER_DEPTH 16
#define FOLDER_LIMIT 10000

typedef struct Folder {
    int id;
    char* name;
    struct Folder* up;
    int space;
    int at;
    bool shut;
    int n, inside;
    int level;
    bool picked;
    bool chosen;
    f32 a;
    f32 share;
    f32 x, y;
    f32 vx, vy;
    f32 sx, sy;
    f32 end;
    bool listed;
    int order, first, last, number;
    f64 till;
    int live;
    u64 sync;
} Folder;

#define BLOCKED_HOSTS 12

typedef struct BlockedHost {
    char host[60];
    int n;
} BlockedHost;

typedef struct Split {
    int id;
    SplitPlan plan;
    struct Tab* tab[PANE_MAX];
    struct Tab* lead;
} Split;

typedef struct BlockedLog {
    u32 doc;
    int n;
    BlockedHost* refused;
} BlockedLog;

typedef struct Tab {
    Win* win;
    int id;
    bool pinned;
    char* home;
    char* home_title;
    int space;
    Folder* folder;
    f64 seen;
    bool behind;
    Surface* thumb;
    u64 thumb_key;
    Split* split;
    int view;
    int blocked;
    u32 ground;
    Page* page;
    char *url, *title, *status;
    char* tip;
    char* pending;
    Surface* icon;
    bool loading, addr_dirty, muted_dialogs, focus_page;
    f32 progress;
    int security, ndialogs;
    const Document* dialogs_of;
    f64 t_load;
    bool want_addr;
    bool stale;
    bool fresh;
    bool failing, failed;
    bool typed;
    bool proxy_asks;
    TextField addr;
    f32 tx, ty, tw;
    f32 vx, vy, vw;
    f32 sx, sy, sw;
    f32 pale;
    f32 veil;
    f32 share;
    int row;
    f32 bar, bar_a;
    char* src_url;
    Buf src;
    NetRequest* src_req;
    bool src_ready, src_reload;
    char* src_type;
    bool leaving;
    int cursor;
    int pw, ph;
    f32 pdpr;
    f64 fit_at, fit_ms;
    BlockedHost* refused;
    u32 counted;
    BlockedLog left[6];
    u32 nleft;
    Reader* reader;
    bool article;
    f32 keep_y;
    f32 left_y;
    int article_tries;
    f64 article_due;
    const void* article_doc;
    u64 article_seen;
    PageState* memo;
    f64 awake_till;
    bool drowsy;
    bool shown;
    bool icon_sought;
    bool picked;
    int same;
    u8 away;
    bool gone;
    Surface* still;
    struct Printing* print;
    TabPermits* permits;
    bool read_again;
    int jar;
    bool jar_own;
    int fav;
    char popup[33];
    int popup_at;
    f64 popup_due;
    u64 popup_seen;
    int from;
    char* opener;
    char* danger;
    char* hop;
    f64 came;
    char* asker;
    struct LoginOffer* offer;
    struct FillOffer* fills[2];
    struct PasskeyAsk* passkey;
    u8 playing;
    f64 play_t;
    char* name;
    int live;
    u64 entry;
    u8 entry_state;
    f64 till;
    u64 sync;
} Tab;

typedef enum { HERE, AWAY_SHOWN, AWAY_AWAKE, AWAY_ASLEEP, AWAY_OFF } Away;

typedef enum {
    H_NONE,
    H_TITLEBAR,
    H_TAB,
    H_TAB_CLOSE,
    H_NEW_TAB,
    H_BACK,
    H_FORWARD,
    H_RELOAD,
    H_ADDR,
    H_SECURITY,
    H_STAR,
    H_DOWNLOADS,
    H_MARK,
    H_MARK_MORE,
    H_CHROME,
    H_PAGE,
    H_SUG,
    H_FIND,
    H_FIND_FIELD,
    H_FIND_PREV,
    H_FIND_NEXT,
    H_FIND_CLOSE,
    H_DLP,
    H_DL_ROW,
    H_DL_ACTION,
    H_DL_ALL,
    H_PAGE2,
    H_SPLIT_BAR,
    H_SCRIM,
    H_PEEK,
    H_PEEK_OPEN,
    H_PEEK_SPLIT,
    H_PEEK_CLOSE,
    H_CARD,
    H_SHIELD,
    H_SIDE_TOGGLE,
    H_SIDE_EDGE,
    H_PILL,
    H_SPACE,
    H_SPACE_ADD,
    H_TIDY,
    H_TOAST,
    H_TOAST_ACT,
    H_SWITCH,
    H_FOLDER,
    H_FOLDER_NAME,
    H_GROUP,
    H_SITE,
    H_READER,
    H_BOOST,
    H_BOOST_ACT,
    H_EXT,
    H_DL_KEEP,
    H_DL_DELETE,
    H_DL_PAUSE,
    H_FOLDER_ADD,
    H_MENU,
    H_CAPTION,
    H_LOGIN,
    H_KEEP,
    H_KEEP_MENU,
    H_PERMIT,
    H_PERMIT_ICON,
    H_PICTURE,
    H_PANE,
    H_PLAYER,
    H_PASSKEY,
    H_FULL_LEAVE,
    H_AGENT,
    H_INSPECT,
    H_PHONE,
    H_KEPT
} HitKind;

typedef enum { PP_GRIP, PP_BACK, PP_RELOAD, PP_ADDR, PP_CLOSE, PP__N } PanePart;

enum { PL_ROW, PL_PLAY, PL_PIP, PL__N };

typedef enum { PH_BESIDE, PH_BACK, PH_ADDRESS, PH_TABS, PH_MENU, PH__N } PhonePart;

typedef struct HitId {
    u8 kind;
    int i;
} HitId;

typedef VEC(HitId) HitIds;

typedef enum {
    L_BAR1,
    L_BAR_LAST = L_BAR1 + PANE_MAX - 1,
    L_PAGE6,
    L_PAGE5,
    L_PAGE4,
    L_PAGE3,
    L_PAGE2,
    L_PEEK,
    L_PAGE,
    L_LIT,
    L_INSPECT,
    L_PHONE,
    L_CHROME,
    L_CAPTION,
    L_STATUS,
    L_FIND,
    L_BOOST,
    L_LOGIN,
    L_PASSKEY,
    L_PICTURE,
    L_AGENT,
    L_POPUP,
    L_TIP,
    L_TOAST,
    L_STUCK,
    L__N
} LayerId;

typedef enum {
    FOCUS_PAGE,
    FOCUS_ADDR,
    FOCUS_FIND,
    FOCUS_FOLDER,
    FOCUS_CHROME,
    FOCUS_SITE,
    FOCUS_INSPECT,
    FOCUS_KEPT
} Focus;

typedef enum {
    SITE_CARD,
    SITE_COPY,
    SITE_STOP,
    SITE_ZOOM_OUT,
    SITE_ZOOM_RESET,
    SITE_ZOOM_IN,
    SITE_CLEAR,
    SITE_PERMITS,
    SITE_FOLLOW,
    SITE_LINKS,
    SITE_BLOCK,
    SITE__N
} SiteItem;

typedef struct SiteCard {
    bool right;
    bool ring;
    bool held;
    bool keys;
    u8 at;
    f32 knob, h, to_h;
    f32 bar;
    f64 sure;
    int tab;
    u64 state, of;
    bool proven;
    NetCert cert;
    size_t cookies;
    u64 bytes, stored;
    struct SiteLook* look;
} SiteCard;

typedef enum { BAR_EDIT, BAR_NEW_TAB, BAR_SPLIT, BAR_FOLDER, BAR_COMMANDS } BarMode;

typedef enum { BOOST_OFF, BOOST_PICK, BOOST_PANEL } BoostMode;

typedef enum {
    BC_CLOSE,
    BC_DARK,
    BC_SMALLER,
    BC_LARGER,
    BC_FONT,
    BC_WIDTH = BC_FONT + FONT__N,
    BC_HIDE  = BC_WIDTH + WIDTH__N,
    BC_SHOW,
    BC_RESET,
    BC__N
} BoostControl;

#define EXT_BUTTONS 8

typedef enum { CAPTION_MIN, CAPTION_MAX, CAPTION_CLOSE, CAPTION_N } CaptionButton;

typedef enum {
    AG_CARD,
    AG_READ,
    AG_ACT,
    AG_OPEN,
    AG_REFUSE,
    AG_ALLOW,
    AG_SIGN,
    AG_STOP,
    AG__N
} AgentItem;

typedef struct Geom {
    f32 chrome_h, strip_h, bar_y, marks_y, tab_w, tabs_x, tabs_end;
    Rect new_tab, back, forward, reload, addr, security, star, addr_text, downloads;
    VEC(Rect) marks;
    int marks_shown;
    Rect marks_more;
    Rect page, sug, find, find_text, find_prev, find_next, find_close, dlp, dl_all, status, tip;
    f32 sug_row;
    Rect area;
    SplitPlaces panes;
    Rect pane_page[PANE_MAX];
    f32 pane_bar;
    Rect rest[PANE_MAX];
    Rect card;
    Rect shield, reader, toast, toast_act;
    Rect peek, peek_open, peek_split, peek_close, drop;
    Rect side, toggle, pill, pill_text, list, line, tidy, space_name, space_add;
    Rect boost, boost_ctl[BC__N];
    Rect favs;
    Rect private_tag;
    Rect dots[SPACE_MAX];
    int ndots;
    f32 pins_y, rest_y;
    f32 list_h;
    Rect site, site_item[SITE__N];
    f32 site_row[SITE__N];
    int site_lines;
    Rect menu, caption[CAPTION_N];
    Rect keep, keep_menu;
    Rect permit_icon, permit, permit_item[PERMIT__N];
    Rect exts[EXT_BUTTONS + 1];
    Rect player[PL__N];
    Rect agent[AG__N];
    Rect strip, strip_leave;
    Rect phone, on[PH__N];
} Geom;

#define SWITCH_MAX 10

typedef struct Switcher {
    bool on, shown;
    int ids[SWITCH_MAX];
    int n, sel, cols;
    f64 due;
    f32 x, y;
    f32 cell_w, cell_h;
    Rect card;
    bool preview;
    f64 preview_t;
} Switcher;

typedef enum { WHEEL_LOOSE, WHEEL_BEGIN, WHEEL_MOVE, WHEEL_END, WHEEL_COAST } WheelPhase;

typedef struct Swipe {
    u8 state, along;
    bool loose, done, drawing;
    f32 x, v;
    f32 goal;
    f32 gone, down;
    f32 base;
    int from;

    struct {
        int from;
        f32 x, v;
        f64 at;
    } cut;

    f64 at;
    Surface* pic[3];
} Swipe;

typedef struct Glow {
    u8 kind;
    int name;
    f32 a;
    f32 in;
} Glow;

typedef struct Ghost {
    Surface* pic;
    Rect r;
    f32 a;
} Ghost;

struct Win {
    void* plat;
    struct App* owner;
    f32 w, h, dpr;
    bool key, fullscreen, dark, closing;
    VEC(Tab*) tabs;
    int active;
    f32 tab_scroll;
    f32 wheel_zoom;
    Focus focus;
    Omnibox omni;
    int searching;
    bool key_ours, key_ext;
    bool find_open;
    TextField find;
    int find_n, find_i;
    bool find_busy;
    bool dl_open;
    f64 dl_came;
    HitId hover, press;
    f32 mx, my;

    struct {
        bool on, moved;
        Tab* tab;
        f32 grab, x, start_x, y, grab_y, start_y;
        Tab* from;
        int fav;
        f64 scroll_t;
    } drag;

    u8 bar;
    TextField cmd;
    struct Palette* palette;
    Tab* peek;
    Tab* cover;
    bool want_peek, fresh_peek;
    int space;
    bool side_open;
    f32 side_a;
    f64 side_close;
    Swipe swipe;
    f32 scrolls[SPACE_MAX];
    bool show_active;
    int ntidy;
    f64 tidy_t;

    struct {
        char *text, *url, *asker;
        f64 until;
        int undo;
        u8 from;
        const char* act;
        void (*call)(struct Win*);
    } toast;

    struct {
        VEC(Folder*) list;
        Folder *renaming, *lifted, *into;
        TextField name;
        int naming;
        char* old_name;
        bool moved;
        f32 grab_y, start_y, drag_y, start_x, drag_x;
        int base;
        f32 indent;
        HitId asked;
        f64 open_at;
        int onto;
        bool armed;
        f64 onto_at;
    } folders;

    struct {
        Tab* at;
        u8 edge;
        bool all;
        bool swap;
        Tab* lift;
        bool out;
        f32 near[PANE_MAX];
    } panes;

    SiteCard site;
    PermitCard permit;
    struct KeptCard* kept;

    struct {
        u8 mode;
        bool keys, ring;
        bool took;
        bool back;
        int row;
        int tab;
        char* site;
        u64 under;
        int up;
        bool on;
        Rect to, at;
        char* label;
    } boost;

    bool selecting;
    u32 sel_a, sel_b;

    struct {
        bool on, drawn;
        int drag;
    } grips;

    bool touching;
    Geom g;
    u32 dirty;
    f64 last_anim, hover_t;
    Glow glow[4];
    Ghost ghosts[6];

    struct {
        Rect at;
        f32 a;
    } floats[L__N];

    f32 line_y, line_v;
    f32 side_away;
    f32 chrome_away;
    f32 pop, pop_v;
    size_t dls_seen;
    int space_drawn;
    bool tip_on;
    f32 tip_x, tip_y;
    Switcher sw;
    int cursor;
    char* ctx[4];
    Element* ctx_video;
    bool ctx_editable, ctx_on, ctx_table;
    f32 ctx_x, ctx_y;
    int blink;
    f64 last_spin;
    bool spun;
    bool fresh_click;
    bool page_down;
    int buttons;
    HitId kbd;
    bool side_held;
    bool framed;
    bool zoomed;
    f64 side_due;
    f32 side_rest;
    struct LoginCard* login;
    bool quick;
    f32 opened_w, opened_h;
    int before;
    f64 used;

    struct {
        bool on;
        bool strip;
        f64 due, close;
        f32 rest;
        f64 note;
    } bare;

    struct {
        bool on;
        bool mouse;
        bool held;
        HitId from;
        struct PickStep* step;
        struct PickStep* dragged;
    } pick;

    bool same_in;
    u64 same_sum;

    struct {
        int tab;
        bool bare;
        bool screen;
        f64 again;
        f64 note;
    } stage;

    Tab* lock;
};

typedef struct ClosedFolder ClosedFolder;

#define CLOSED_MAX 500

typedef struct ClosedTab {
    int tab;
    char *url, *title;
    int space, at;
    int jar;
    bool jar_own;
    ClosedFolder* folder;
    SessTab past;
    char* name;
    int view;
    int pane;
    SplitPlan plan;
    int id;
    f64 when;
    char* path;
    size_t off;
    Pairs pairs;
} ClosedTab;

typedef struct Jar {
    int id;
    Browser* b;
    void* watch;
    bool gone;
} Jar;

typedef VEC(ClosedTab) ClosedList;

typedef struct ShelfTask {
    u8 what;
    int v[4];
    f64 when;
    bool show;
} ShelfTask;

typedef struct OldCopy {
    f64 when;
    Buf text;
} OldCopy;

typedef VEC(OldCopy) OldCopies;

typedef struct Shelf {
    bool loaded, unsaved;
    bool by_space;
    bool sealed;
    int ids;
    u32 gen;
    ClosedList gone, cleared;
    OldCopies copies;
    VEC(ShelfTask) tasks;
    f64 due;
    f64 wall, boot, sure;
    f64 copied;
    Buf copy;
    f64 day;
} Shelf;

typedef struct BoostUndo {
    char* site;
    Boost* was;
} BoostUndo;

typedef struct App {
    Browser* b;
    Profile prof;
    VEC(Win*) wins;
    Win* front;
    ClosedList closed;
    bool erase_due;
    int jar_due;
    Session kept;
    VEC(Tab*) dead;
    VEC(Win*) dead_wins;
    int in_page;
    bool dark;
    Color accent;
    f64 session_due, trim_due;
    bool quitting, reduce_motion;
    bool more_contrast, no_color_only;
    bool videos_beneath;
    const PartHost* part_host;
    bool all_keys;
    bool voiceover;
    bool say_softly;
    char* said;
    f64 dns_until;
    f64 sleep_due;
    int pressure;
    bool own_frame;
    bool touch;
    u32 touched;
    VEC(Download*) dls_removed;
    VEC(BoostUndo) boost_undos;
    void* net_watch;
    VEC(Jar) jars;
    f64 seal_at;
    bool fit_due;
    struct LiveStore* live;
    int context;
    bool ends;
    u8 dl_how;
    char* dl_dir;
    char* clip;
    Shelf shelf;

    struct {
        bool touched;
    } same;
} App;

extern App* app_now;
#define app (*app_now)

App* app_enter(App* a);
void app_back(App** a);
#define KEEP_APP App* kept_app __attribute__((cleanup(app_back), unused)) = app_now
App* app_home(void);
App* app_private(void);
App* app_ahead(void);
void app_lead(void);
App* app_next(const App* a);
#define EACH_APP(a) for (App* a = app_home(); a; a = app_next(a))
#define EACH_TAB(t)                                                                                \
    for (size_t i_ = 0; i_ < app.wins.n; i_++)                                                     \
        for (size_t k_ = 0; k_ < app.wins.p[i_]->tabs.n; k_++)                                     \
            for (Tab* t = app.wins.p[i_]->tabs.p[k_]; t; t = NULL)
App* context_new(void);
App* context_by(int number);
void context_end(App* a);
void contexts_end(void);
f64 apps_pump(f64 budget_ms);
Tab* private_window(Str url);
bool private_elsewhere(int cmd);
bool private_page_elsewhere(Str name);
bool private_may_end(Win* w);
bool downloads_may_end(Win* w, bool all);
void private_end(void);
void private_share_marks(void);
void private_share_settings(void);

/**
 * Tell whether a window has the layout for a telephone.
 * @param w (const Win*)
 * @return (bool)
 */
static inline bool win_phone(const Win* w) { return app.touch && w->w < 600 && !w->quick; }

/**
 * Tell whether the tabs of a window are in a sidebar.
 * @param w (const Win*)
 * @return (bool)
 */
static inline bool win_side(const Win* w) {
    return (app.prof.set.sidebar || win_phone(w)) && !w->quick;
}

/**
 * Tell whether the sidebar, or the bar in Full Page View, is out of sight until it is called.
 * @param w (const Win*)
 * @return (bool)
 */
static inline bool win_tucked(const Win* w) {
    return w->bare.on || (win_side(w) && (app.prof.set.side_hidden || win_phone(w)));
}

bool fullpage_lights(const Win* w);
bool fullpage_has(const Page* p);

void chrome_layout(Win* w);
HitId chrome_hit(Win* w, f32 x, f32 y);
Rect chrome_layer_rect(Win* w, LayerId l);
void chrome_paint(Win* w, LayerId l, Canvas* c);
bool chrome_animate(Win* w, f64 now);
void chrome_settle(Win* w);
Theme chrome_theme(Win* w);
bool chrome_opaque(LayerId l);
f32 chrome_radius(Win* w, LayerId l);
TextStyle chrome_field_style(Win* w);
void paint_bubble_box(Win* w, Canvas* c, const Theme* t, Rect r);
const char* chrome_tip(Win* w, Buf* buf);
void chrome_name(Win* w, HitId h, Buf* out);
Rect chrome_rect(Win* w, HitId h);
#define ADDR_STYLE ((TextStyle){13, 400, false})
#define DLP_ROWS 5
#define TAB_GAP 4.f

#include "webax.h"

void win_web_press(Win* w, const Node* node, bool focus_only);

typedef enum {
    CMD_NONE,
    CMD_NEW_TAB,
    CMD_NEW_WINDOW,
    CMD_CLOSE_TAB,
    CMD_CLOSE_WINDOW,
    CMD_REOPEN,
    CMD_LOCATION,
    CMD_BAR,
    CMD_OPEN_FILE,
    CMD_SAVE_PAGE,
    CMD_RELOAD,
    CMD_RELOAD_HARD,
    CMD_STOP,
    CMD_BACK,
    CMD_FORWARD,
    CMD_HOME,
    CMD_FIND,
    CMD_FIND_NEXT,
    CMD_FIND_PREV,
    CMD_FIND_SELECTION,
    CMD_ZOOM_IN,
    CMD_ZOOM_OUT,
    CMD_ZOOM_RESET,
    CMD_BOOKMARK,
    CMD_BOOKMARKS_BAR,
    CMD_BOOKMARKS,
    CMD_HISTORY,
    CMD_CLEAR_HISTORY,
    CMD_DOWNLOADS,
    CMD_SOURCE,
    CMD_NEXT_TAB,
    CMD_PREV_TAB,
    CMD_DUP_TAB,
    CMD_MOVE_TAB_WINDOW,
    CMD_SETTINGS,
    CMD_ABOUT,
    CMD_FULLSCREEN,
    CMD_QUIT,
    CMD_SIDEBAR,
    CMD_SIDEBAR_MODE,
    CMD_PIN,
    CMD_TIDY,
    CMD_COPY_URL,
    CMD_SPLIT,
    CMD_PEEK_OPEN,
    CMD_BLOCK_SITE,
    CMD_SPACE_NEW,
    CMD_SPACE_NEXT,
    CMD_SPACE_PREV,
    CMD_THEME_AUTO,
    CMD_THEME_LIGHT,
    CMD_THEME_DARK,
    CMD_IMPORT,
    CMD_TEXT_LARGER,
    CMD_TEXT_SMALLER,
    CMD_REGION_NEXT,
    CMD_REGION_PREV,
    CMD_TAB_UP,
    CMD_TAB_DOWN,
    CMD_SITE,
    CMD_COMPACT,
    CMD_WELCOME,
    CMD_READER,
    CMD_SLEEP_OTHERS,
    CMD_STYLE_SITE,
    CMD_HIDE_ELEMENT,
    CMD_SHORTCUTS,
    CMD_TAB_RENAME,
    CMD_PASTE_GO,
    CMD_PASTE_SEARCH,
    CMD_COPY_MARKDOWN,
    CMD_COPY_CLEAN,
    CMD_SIGN_OUT,
    CMD_CLOSE_COPIES,
    CMD_PANE_NEXT,
    CMD_PANE_SWAP,
    CMD_PANE_OUT,
    CMD_PANE_CLOSE,
    CMD_PANES_TURN,
    CMD_PANES_EVEN,
    CMD_PANES_APART,
    CMD_TAB_1,
    CMD_TAB_9 = CMD_TAB_1 + 8,
    CMD_SPACE_1,
    CMD_SPACE_9 = CMD_SPACE_1 + 8,
    CMD_FOLDER_NEW,
    CMD_FOLDER_TAB,
    CMD_PASSWORDS,
    CMD_FILL_PASSWORD,
    CMD_CODE_FROM_PAGE,
    CMD_SPELLING,
    CMD_AUTOFILL,
    CMD_PASSKEYS,
    CMD_NEW_PRIVATE,
    CMD_PRINT,
    CMD_EXTENSIONS,
    CMD_PIP,
    CMD_EXPORT_MARKS,
    CMD_SEARCH_ADD,
    CMD_SEARCHES,
    CMD_PICTURE,
    CMD_SHARE,
    CMD_UPDATE,
    CMD_CREDITS,
    CMD_PRIVACY,
    CMD_CRASHES,
    CMD_QUICK,
    CMD_QUICK_KEEP,
    CMD_LINKS,
    CMD_AGENTS,
    CMD_LIVE,
    CMD_LIVE_FOLLOW,
    CMD_LIVE_REFRESH,
    CMD_FOLDER_MOVE,
    CMD_FOLDER_OUT,
    CMD_FOLDERS_OPEN,
    CMD_FOLDERS_SHUT,
    CMD_PERMISSIONS,
    CMD_STOP_RECORDING,
    CMD_FOLLOW_SITE,
    CMD_CLEAR_SPACE,
    CMD_FAV,
    CMD_LOCK_SPACE,
    CMD_FULL_PAGE,
    CMD_PICK_ALL,
    CMD_ARCHIVE,
    CMD_DONE,
    CMD_KEEP_1,
    CMD_KEEP_3,
    CMD_KEEP_7,
    CMD_KEEP_DATE,
    CMD_BACKUPS,
    CMD_SYNC,
    CMD_PHONE,
    CMD_PHONE_SEND,
    CMD_INSPECT,
    CMD_CONSOLE,
    CMD_DEV_SERVE,
    CMD_PAGE_MARKDOWN,
    CMD_SAVE_MARKDOWN,
    CMD_TEXT_MARKDOWN,
    CMD_HIGHLIGHT,
    CMD_KEPT_COPY,
    CMD_TRANSLATE,
    CMD_SHOW_ORIGINAL,
    CMD_MARK_0 = 1000,
    CMD_HIST_0 = 1000000
} Cmd;

typedef struct MenuItem {
    const char* title;
    int id;
    bool disabled, checked;
} MenuItem;

Win* win_new(const Rect* frame, bool with_tab);
Win* win_make(const Rect* frame, bool quick);
void win_free(Win* w);

/**
 * Return the URL to show for a tab: the one it is going to, else the one it has.
 * @param t (const Tab*)
 * @return (Str)
 */
static inline Str tab_url(const Tab* t) { return str_c(t->pending ? t->pending : t->url); }

/**
 * Cut a host to what fits.
 * @param host (Str) ASCII, as in an address
 * @param n (size_t)
 * @return (Str)
 */
static inline Str host_tail(Str host, size_t n) {
    return str_sub(host, host.n > n ? host.n - n : 0, host.n);
}

#define SPIN_MS 3e4

/**
 * Tell whether a tab shows a spinner.
 * @param t (const Tab*)
 * @return (bool)
 */
static inline bool tab_spins(const Tab* t) {
    return t->loading && (!t->t_load || now_ms() - t->t_load < SPIN_MS);
}

Tab* win_tab(Win* w);
Tab* bar_tab(Win* w);
Tab* win_base(Win* w);
Tab* win_shown(Win* w, LayerId l);
u32 ground_of(const Tab* t);
bool ground_waits(const Tab* t, Color* color);
void ground_over(Tab* t);
LayerId win_layer(const Tab* t);
Tab* win_open(Win* w, Str url, bool foreground, int at);
Tab* win_open_from(Win* w, const Tab* from, Str url, bool foreground, int at);
void win_select(Win* w, int i);
Tab* win_select_tab(Win* w, Tab* t);
void tab_find_icon(Tab* t);
void win_close_tab(Win* w, int i);
bool win_may_close(Win* w);
bool win_may_end(Win* w);
bool app_may_quit(void);
bool app_ask_quit(void);
void app_painted(Win* w);
void app_begin(void);
void file_address(Str text, Buf* out);
void open_address(Win* w, Str text);
void open_private(const Str* urls, int n);
void win_navigate(Win* w, Str url);
void win_resize(Win* w, f32 pw, f32 ph, f32 dpr);
void win_set_key(Win* w, bool key);
void app_set_dark(bool dark);
void win_command(Win* w, int cmd);
bool win_command_enabled(Win* w, int cmd, bool* checked);
void win_dirty(Win* w, u32 layers);
#define DIRTY(l) (1u << (l))
#define DIRTY_PAGES (((1u << (L_PAGE + 1)) - (1u << L_PAGE6)) & ~DIRTY(L_PEEK))
#define DIRTY_UI (((1u << L__N) - 1) & ~DIRTY_PAGES)

bool tab_shown(const Win* w, const Tab* t);
int tabs_find(const Win* w, const Tab* t);
int tabs_nth(const Win* w, int n);
int tabs_step(const Win* w, int by);
int tabs_count(const Win* w, bool pinned);
void tabs_place(Win* w, Tab* t, bool pinned, int rank);
Tab* tabs_recent(const Win* w, const Tab* but);
void tab_pin(Tab* t, bool on);
bool tab_unload(Tab* t);
void tab_drop_page(Tab* t);
bool copies_any(Win* w);
void win_close_copies(Win* w);
int space_count(void);
Str space_name(int i);
Color space_color(int color);
int space_tint(int i);
int space_last(const Win* w, int i);
void space_select(Win* w, int i);
void space_new(Win* w);
void space_remove(int i);
void space_drop(Win* w, int i);
void space_menu(Win* w, int i, f32 x, f32 y);
int tidy_count(Win* w);
void win_tidy(Win* w);
void win_toast(Win* w, const char* text, int undo);
void win_toast_call(Win* w, const char* text, const char* button, void (*act)(Win*));
#define TOAST_CALL (-29)
#define UNDO_PICK (-20)
#define UNDO_START (-1)
#define UNDO_BOOST (-2)
#define UNDO_RESTART (-3)
#define UNDO_CRASH (-4)
#define POPUP_OPEN (-5)
#define UNDO_LINKS (-12)
void toast_undo(Win* w);
void toast_popup(Win* w, Str url, Str origin);
const char* toast_act(const Win* w);
bool folders_here(const Win* w);
Folder* folder_leave(Tab* t);
void folder_join(Tab* t, Folder* was);
void tab_set_space(Tab* t, int space);
void folders_merge(Win* w, int lo);
void folder_put(Win* w, Folder* f, Tab* t);
void folder_take_out(Win* w, Tab* t);
bool folder_fits(Win* w, Folder* f, const Folder* in);
bool folder_nest(Win* w, Folder* f, Folder* in);
void folder_remove(Win* w, int i);
void folder_to_space(Win* w, Folder* f, int space);
void folders_save(Win* w, SessWin* out);
int folder_number(const Tab* t);
void folders_restore(Win* w, const SessWin* sw, Tab* const* made);
void folders_tidy(Win* w);
void folders_free(Win* w);
bool tab_folded(const Tab* t);
void folder_new(Win* w, Tab* t);
void folder_toggle(Win* w, int i);
void folders_fold(Win* w, Folder* in, bool shut);
void folder_show(Win* w, Folder* f);
void folder_rename(Win* w, Folder* f);
Folder* folder_renaming(const Win* w);
void folder_edited(Win* w);
bool folder_command(Win* w, Str cmd);
bool folder_can(const Win* w, int cmd);
bool folder_run(Win* w, int cmd);
void folder_menu(Win* w, int i, f32 x, f32 y);
#define FOLDER_ITEMS 12
int folder_items(Win* w, const Tab* t, MenuItem* out);
bool folder_choice(Win* w, Tab* t, int r);
void folder_grab(Win* w, const Folder* in, f32 x);
void folders_drag_tab(Win* w, Tab* t, f32 mid);
f64 folder_spring(Win* w, f64 now);
void sidebar_new_menu(Win* w);
void folder_new_inside(Win* w, int i);
Rect folder_add_rect(Win* w, int i);
bool folder_over_tab(Win* w, const Tab* t, f32 mid);
f64 folder_pair_wait(Win* w, f64 now);
bool folder_pairs(const Win* w, const Tab* on);
bool folder_pair(Win* w, Tab* t);
void folder_unpair(Win* w);
void folder_press(Win* w, int i, f32 x, f32 y);
void folder_drag(Win* w, f32 x, f32 y);
Folder* folder_dragged(const Win* w);
bool folder_drop(Win* w);
void folders_rows(Win* w, HitIds* out);
bool folders_step(Win* w, HitId h, int by, bool go);
void folder_ask(Win* w, HitId h);
void folders_offer(Win* w, Str q);
Str folder_note(const Suggest* s);

enum { FOLDER_TO_NEW = -1, FOLDER_TO_TOP = 0 };

void folder_picked(Win* w, int id, Str url, bool put);
void folder_delete(Win* w, int i);
void folder_bin(Win* w, int i);
void folder_back(Win* w, const ClosedTab* c, bool show);
void folder_forget(ClosedFolder* c);
bool folder_had(const ClosedFolder* c, int live);
int split_count(const Tab* t);
Tab* split_tab(const Tab* t, int i);
int split_pane(const Tab* t);
bool split_leads(const Tab* t);
Tab* split_head(const Tab* t);
void split_lead(Tab* t);
void split_gather(Win* w);
void split_scatter(Win* w, Tab* t);
SplitPlan split_with(const Tab* beside, const Tab* t, PaneEdge edge, bool all, int* at);
bool split_add(Win* w, Tab* beside, Tab* t, PaneEdge edge, bool all);
bool split_join(Win* w, Tab* beside, Tab* t, PaneEdge edge, bool all);
void split_rejoin(Win* w, Tab* t, const ClosedTab* c);
void split_refit(Win* w);
void split_leave(Tab* t);
void split_make(Tab* const* v, const SplitPlan* plan, int lead, int id);
void split_unmake(Tab* t);
void split_end(Tab* t);
void split_apart(Tab* t);
void split_swap(Tab* a, Tab* b);
bool panes_fit(Win* w, int cmd);
bool panes_command(Win* w, int cmd);
bool panes_aim(Win* w, f32 x, f32 y, f32 reach);
void panes_aim_off(Win* w);
bool panes_join(Win* w, Tab* t);
void panes_land(Win* w, Tab* t);
void panes_press(Win* w, HitId h, f32 x, f32 y, int clicks);
bool panes_drag(Win* w, f32 x, f32 y);
bool panes_drop(Win* w, f32 x, f32 y);
void panes_point(Win* w);
void panes_click(Win* w, int i);
void panes_menu(Win* w, int i, f32 x, f32 y);
void panes_step(Win* w, int i, int by);
int panes_cursor(const Win* w, HitId h);
bool panes_wait(const Win* w, const Tab* t, f64 now);
Rect panes_frame(Win* w, Color* color);
#define FRAME_ROUND 9.f
void split_save(const Win* w, SessWin* out);
void split_restore(Win* w, const SessWin* sw, Tab* const* made);
void peek_show(Win* w, Tab* t);
void peek_close(Win* w);
void peek_expand(Win* w, bool split);
Page* tab_web_page(const Tab* t);
int reader_percent(void);
bool reader_command(Win* w, int cmd);
void reader_close(Tab* t);
void reader_drop(Tab* t);
void reader_recheck(Tab* t);
void article_told(void* ud, bool is);
void far_host_told(void* ud, Page* from, HostTopic what, Str bytes, Buf* out);
f64 reader_step(Tab* t, f64 budget);

#define PRINT_WISH_MAX 160
void print_wish_write(const PrintWish* p, char* out);
void print_wish_read(PrintWish* p, Str s);
bool print_command(Win* w, int cmd);
bool print_give_way(Win* w, int cmd);
void print_close(Tab* t);
void print_forget(Tab* t);
f64 print_step(Tab* t, f64 budget);
f64 print_pump(f64 budget);
void print_later(void);
bool print_waits(void);
bool print_nested(void);
int apps_bells(int* out, int max);
bool print_takes(Win* w, f32 x, f32 y);
void print_asked(void* ud, Page* p);
struct PrinterOps;
void print_set_ops(const struct PrinterOps* ops);
bool reader_veil(const Tab* t, Color* ground);
bool tab_needs_paint(Tab* t);
bool tab_video_news(Tab* t);
void bar_open(Win* w, BarMode mode);
void bar_offer(Win* w, Str typed);
void bar_run(Win* w, int row, bool new_tab);
const char* command_keys(int cmd);

/**
 * Tell whether a pinned tab was closed: it has no page and nothing to come back to.
 * @param t (const Tab*)
 * @return (bool)
 */
static inline bool tab_off(const Tab* t) {
    return t->pinned && (t->away ? t->away == AWAY_OFF : !t->page && !t->memo);
}

/**
 * Tell whether a tab has a page, here or in another window.
 * @param t (const Tab*)
 * @return (bool)
 */
static inline bool tab_awake(const Tab* t) {
    return t->page || t->away == AWAY_SHOWN || t->away == AWAY_AWAKE;
}

void tab_see(Tab* t);
bool tab_may_sleep(Tab* t);
bool tab_may_go(Tab* t);
void tab_sleep(Tab* t);
void sleep_others(Win* w);
bool sleep_has_others(const Win* w);
f64 sleep_run(f64 now);
void sleep_pressure(int level);
bool sleep_never(Str url);
void sleep_set_never(Str url, bool on);
void sleep_trail(const Tab* t, SessTab* out);
void sleep_trail_free(SessTab* t);
void sess_tab_free(SessTab* t);
void sleep_restore(Tab* t, const SessTab* from);
bool block_tracker(Str host);
bool block_wants(Str page, Str url, Str dest);
bool block_on(Str page);
extern const char block_boxes[];
extern const char block_players[];
void block_set_site(Str page, bool on);
void block_note(Tab* t, Str url);
void block_rules_changed(void);
void block_document(Tab* t);
void block_free(Tab* t);
int block_count(const Tab* t, const BlockedHost** last, int* nlast);
bool block_by_lists(const Tab* t);

typedef struct FilterList {
    char *file, *title;
    f64 when;
    size_t rules;
    bool on, too_big;
} FilterList;

const FilterList* lists_all(int* n);
void lists_switch(Str file, bool on);
int lists_ask(Str page, Str url, Str dest);
Sheet* lists_common_sheet(Str page);
Sheet* lists_site_sheet(Str page);
void lists_expect(void);
bool lists_accept(const char* file, Str text);
bool lists_is_on(Str file);
bool lists_path(char* out, const char* file);
Str lists_standin(Str page, Str url, Str dest);
bool lists_params(Str page, Str url, Str dest, Buf* out);
void lists_policies(Str page, Str url, Str dest, void (*each)(void* ud, bool csp, Str value),
                    void* ud);
void lists_edits(Str page, Str url, Str dest, void (*each)(void* ud, bool cut, Str value),
                 void* ud);
void lists_reveal(void);
#define OWN_RULES "own-rules.txt"
bool lists_write_own(Str rules);
void lists_free(void);

typedef enum { LIST_BASE, LIST_COOKIES, LIST_REGION } ListGroup;

typedef struct ListSource {
    const char *file, *by, *what, *url;
    ListGroup group;
    int days;
    bool trusted;
    bool checked;
} ListSource;

const ListSource* lists_source(int i);
const ListSource* lists_source_of(Str file);
bool lists_wanted(const ListSource* s);
bool lists_plausible(const ListSource* s, Str text);
void lists_agree(bool on);
void lists_want(ListGroup group, Str file, bool on);
void lists_update(void);
void lists_mirror(const char* base);
f64 lists_pump(void);
Str lists_state(bool* busy);
void lists_stop(void);
void tab_unwanted(Tab* t);

void danger_start(void);
NetGuard danger_warden(void);
void danger_stop(void);
f64 danger_pump(void);
void danger_update(void);
void danger_trust(Str site, bool on);
void danger_page(Page* pg, Document* d, Str url, Str why);
void danger_notice(Page* pg, Document* d, Str url);
void danger_words(Str why, Buf* out);
bool danger_follow(Tab* t, Str url);

void switch_step(Win* w, int by, bool repeat);
void switch_end(Win* w, bool go);
bool switch_key(Win* w, Str key);
bool switch_mouse(Win* w, f32 x, f32 y, bool press, bool held);
void switch_pick(Win* w, int i);
f64 switch_due(Win* w, f64 now);
f64 preview_wait(const Win* w);
bool preview_follow(Win* w);
void thumb_take(Tab* t, const Surface* s);
void thumb_shown(Win* w);
const Surface* thumb_of(const Tab* t);

HitId access_at(Win* w);
HitId access_row(Win* w);
void access_enter(Win* w, HitId h);
void access_step(Win* w, HitId from, int by);
void access_region(Win* w, int by);
void access_edit(Win* w, Str cmd);
void access_type(Win* w, Str s);
bool access_menu(Win* w);
bool access_can_move(Win* w, HitId h, int by);
bool access_fits(Win* w, int cmd);
bool access_command(Win* w, int cmd);
void access_move(Win* w, HitId h, int by);
void access_tick(Win* w, f64 now);
LayerId access_layer(Win* w);
void access_paint(Win* w, LayerId l, Canvas* c, const Theme* t);

typedef enum { AX_CLOSE, AX_PIN, AX_SPLIT, AX_UP, AX_DOWN, AX__N } AxAction;

void ax_kids(Win* w, HitId h, HitIds* out);
HitId ax_parent_of(Win* w, HitId h);
Rect ax_rect(Win* w, HitId h);
Rect access_rect(Win* w, HitId h);
const char* ax_role_of(Win* w, HitId h);
void ax_name(Win* w, HitId h, Buf* b);
bool ax_text(Win* w, HitId h, Buf* b);
bool ax_selected(Win* w, HitId h);
int ax_on(Win* w, HitId h);
bool ax_has_focus(Win* w, HitId h);
HitId ax_focus(Win* w);
bool ax_enabled_at(Win* w, HitId h);
bool ax_has_state(HitId h);
int ax_depth(const Win* w, HitId h);
bool ax_can_focus(HitId h);
const char* ax_action(Win* w, HitId h, int n);
bool ax_act(Win* w, HitId h, int n);
void access_say(Win* w, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void access_say_row(Win* w);

void ext_init(void);
bool ext_decides(void);
void ext_free(void);
f64 ext_pump(f64 now, f64 budget);
bool ext_popup_close(Win* w);
void ext_button_press(Win* w, int i);
void ext_button_menu(Win* w, int i, f32 x, f32 y);
void ext_button_name(Win* w, int i, Buf* b);
bool ext_key(Win* w, const KeyInfo* k);
bool ext_package_url(Str url, Buf* out);
bool ext_open_package(Win* w, const char* path);
struct Ext;
int ext_menu_items(Win* w, struct Ext* only, MenuItem* out, int cap);
bool ext_menu_run(Win* w, int item);

void site_open(Win* w, u8 from);
void site_press(Win* w, int item);
void site_open_permits(Win* w);
void site_enter(Win* w, int item);
void site_key(Win* w, Str cmd);
void site_name(Win* w, int item, Buf* out);
bool site_switch(Win* w, int item);
Str site_headline(const Tab* t);
void site_look_end(Win* w);

typedef struct StartSite {
    char* url;
    bool pinned;
} StartSite;

typedef VEC(StartSite) StartSites;
void start_sites(const Profile* p, StartSites* out);
void start_sites_free(StartSites* l);
int start_place(const Profile* p, Str url);
void start_pin(Profile* p, Str url, bool on);
void start_remove(Profile* p, Str url);
void start_undo(void);
void start_move(Profile* p, Str url, int to);
void start_changed(const Page* but);
bool start_press(Win* w, f32 x, f32 y);
bool start_drag(Win* w, f32 x, f32 y);
bool start_drop(Win* w);
bool start_edit(Win* w, Str cmd);
f64 start_pump(f64 now);

Str boost_site(Str url);
Boost* boost_of(Str site);
Boost* boost_make(Str site);
void boost_changed(Str site);
void boost_forget(Str site);
void boost_remember(Str site);
void boost_back(Str site);
void boost_undo_clear(void);
void boost_clear(Map* boosts);
bool boost_empty(const Boost* b);
void boost_note(const Boost* b, Buf* out);
bool boost_hide(Boost* b, Str selector);
void boost_show(Boost* b, size_t i);
int boost_sheets(Str url, bool main, Sheet** out, int max);
void boost_look(Tab* t, Str url);
void boost_load(Settings* s, const Str f[3]);
void boost_line(const Boost* b, char out[32]);
bool boost_can(const Tab* t);
int boost_at(Win* w);
void boost_enter(Win* w, int i);
void boost_yield(Win* w);
void boost_open(Win* w, BoostMode mode);
bool boost_command(Win* w, int cmd);
void boost_layout(Win* w, Geom* g);
bool boost_covers(const Win* w);
bool boost_press(Win* w, int button, int clicks);
bool boost_key(Win* w, const KeyInfo* k, bool down);
bool boost_edit(Win* w, Str cmd);
void boost_click(Win* w, int control);
void boost_frame(Win* w);
void boost_undo(Win* w);

void caption_menu(Win* w);
void phone_drawer(Win* w, bool on);
void phone_press(Win* w, int i);
void phone_sent(Str text, Buf* url);

bool address_discreet(void* ud, Str url);
void address_tidy(Str url, Buf* out);
void address_markdown(Str url, Buf* out);
void address_copy(Str url);
bool address_strip(Str url, Buf* out);
Str tab_called(const Tab* t);
Str tab_label(const Tab* t);
void tab_name_set(Tab* t, Str name);
char* tab_name_new(Str name);
void tab_name_ask(Win* w, Tab* t);
void tab_rename(Win* w, Tab* t);
Tab* tab_naming(const Win* w);
void tab_named(Win* w, Tab* t);
void tab_name_back(Win* w, Tab* t);
void tab_name_tick(Win* w);
Rect tab_name_box(Win* w);
void markdown_link(const Tab* t, Buf* out);
void site_sign_out(Win* w, Str site);
void pages_let_go(int jar, Str site);
void pages_show_again(void);
bool more_fits(Win* w, const Tab* t, int cmd);
bool more_command(Win* w, int cmd);

typedef struct Mods {
    bool ctrl, shift, alt, meta;
} Mods;

void win_mouse_move(Win* w, f32 x, f32 y, Mods m, f32 sx, f32 sy);
void win_mouse_down(Win* w, f32 x, f32 y, int button, int clicks, Mods m, f32 sx, f32 sy);
extern f64 pressed_at;
bool pressed_after(f64 since, f64 ms);
void win_mouse_up(Win* w, f32 x, f32 y, int button, int clicks, Mods m, f32 sx, f32 sy);
void win_mouse_leave(Win* w);
void win_wheel(Win* w, f32 x, f32 y, f32 dx, f32 dy, Mods m);
void win_fingers(Win* w, f32 x, f32 y, f32 dx, f32 dy, Mods m, WheelPhase phase);
bool win_touch(Win* w, int phase, int id, f32 x, f32 y, const TouchInfo* t);
bool win_grips(Win* w, int phase, f32 x, f32 y);
bool phone_selected_at(Win* w, f32 x, f32 y);
void win_grips_show(Win* w, bool on);
bool pointer_host(void* ud, bool on);
bool pointer_back(Win* w);
void stage_shrunk(Win* w);
bool stage_says(const Win* w, Buf* out);
u32 pads_host(void* ud, PadState* out);
void pads_changed(void);
void pads_script(int i, bool there, u32 pressed, f32 x, f32 y);
u32 plat_pads(PadState* out);
void plat_rumble(int pad, f32 strong, f32 weak, u32 ms);
void pads_rumble(void* ud, int pad, f32 strong, f32 weak, u32 ms);
void pads_rumbled(int* times, f32* strong, f32* weak, u32* ms);
void pad_android_key(PadState* s, int key, bool down);
void pad_android_axis(PadState* s, int axis, f32 v);
bool win_key_taken(Win* w);
bool win_shortcut(Win* w, const KeyInfo* k, int cmd, bool* runs);
bool win_key(Win* w, const KeyInfo* k, bool down);
void win_insert_text(Win* w, Str s);
void win_mark_text(Win* w, Str s, u32 sel_a, u32 sel_b);
bool win_edit(Win* w, const char* cmd);
TextField* win_field(Win* w);
Rect win_caret_rect(Win* w);
void win_focus(Win* w, Focus f);
void win_drop(Win* w, f32 x, f32 y, const Str* paths, int npaths, Str text);
bool win_drag_over(Win* w, f32 x, f32 y, const Str* paths, int npaths, Str text, bool left);
f32 win_zoom_by(Win* w, f32 factor);
void win_press(Win* w, HitId h);
void win_menu(Win* w, HitId h);
bool win_wants_frame(Win* w);
bool win_has_news(Win* w);
bool win_follows(Win* w);
bool win_all_far(Win* w);
void win_frame(Win* w, f64 now);
bool app_init(const char* profile_dir, bool dark, bool* busy);
void app_open_initial(const Str* urls, int n);
void app_free(void);
f64 app_pump(f64 budget_ms);
Browser* app_browser(const char* dir, bool apart);
void workers_host(Browser* b);
f64 workers_step(void);
void workers_permits(void);
const char* push_service_url(void);
void app_browse(void);
void app_drop(void);
void app_save_session(void);
void app_download(int jar, Str url, Str name, const char* to_path);
void app_download_from(int jar, Str url, Str name, const char* to_path, Str origin, Str top);
void app_download_cancel(Download* d);
bool app_download_answer(int jar, NetRequest* r, Str got, Str url, Str origin, Str top,
                         const struct FormPost* sent);
void downloads_turn(void);
i64 downloads_rate(void);
bool resume_repost(const Download* d);
void app_download_pause(Download* d);
bool dl_can_pause(const Download* d);
void app_download_stop(Download* d);
void app_download_again(const Download* d);
void app_download_keep(Download* d);
void app_download_delete(Download* d);
void app_download_open(const Download* d);
void download_free(Download* d);
char* downloads_part(const char* path);
char* parts_new(const char* to);
void parts_clear(void);
int dl_rows(const Win* w, f32* h);
Rect dl_rect(const Win* w, HitId h);
HitId dl_hit(const Win* w, f32 x, f32 y);
int dl_waiting(void);
void dl_progress(const Download* d, Buf* out);
char* downloads_new_path(Str name);
bool dl_asks(const Download* d);
const char* dl_verb(const Download* d, bool yes);
bool dl_part(u8 kind);
void held_words(const Download* d, Buf* out);
void held_hint(const Download* d, Buf* out);
const char* held_question(const Download* d);
typedef void JudgeDone(u32 id, const char* path, FileVerdict v);
u32 judge_ask(const char* path, Str sent, Str name, JudgeDone* done);
void judge_pump(void);
void judge_finish(void);

typedef enum {
    RESUME_GOES_ON,
    RESUME_ANEW,
    RESUME_ASK_ANEW,
    RESUME_WHOLE,
    RESUME_REFUSED
} ResumeAnswer;

bool resume_range(const Headers* h, i64* from, i64* to, i64* total);
void resume_note(Download* d, const Headers* h);
void resume_ask(const Download* d, Headers* h);
ResumeAnswer resume_answer(Download* d, const NetResponse* r);
bool resume_empty(Download* d);
bool resume_open(Download* d);
void resume_load(Download* d, i64 total, Str tag, bool fresh);
void resume_offer(Win* w);

typedef struct Ranges Ranges;

typedef struct DlBar {
    f32 from, to;
} DlBar;

enum { DL_BARS = 12 };

void ranges_begin(Download* d, const NetResponse* r);
void ranges_data(Download* d, Str data);
bool ranges_over(Download* d, const char* err);
bool ranges_refused(Download* d, const NetResponse* r);
bool ranges_open(Download* d);
i64 ranges_got(const char* part, i64 total, Str tag);
bool ranges_close(Download* d, bool whole);
void ranges_drop(Download* d);
f64 ranges_pump(f64 now);
int ranges_busy(const Download* d);
int ranges_bars(const Download* d, DlBar* out);
typedef struct DlLogin DlLogin;
bool dl_login_wants(Download* d, const NetResponse* r);
bool dl_login_waits(const Download* d);
Str dl_login_url(const Download* d);
void dl_login_add(const Download* d, Str url, Headers* h);
void dl_login_pump(void);
void dl_login_free(Download* d);
void download_login(Download* d, bool ok);
NetRequest* download_fetch(const Download* d, Str url, const Headers* h, const NetCallbacks* cb);
void download_ask_rest(Download* d, i64 from);
void download_broken(Download* d, const char* why);
void download_whole(Download* d);
void download_touched(Download* d);
void quarantine_address(Str url, Buf* out);
void quarantine_source(const char* path, Str url);
Win* app_front(void);

struct MediaFrame;
void player_changed(void* ud);
void player_protected(void* ud);
void player_pip(void* ud, Element* e, struct MediaFrame* f);
void player_gone(Tab* t);
bool player_live(Tab* t);
Tab* player_tab(const Win* w);
void player_show(Tab* t);
f32 player_layout(Win* w, Geom* g, f32 foot);
HitId player_hit(const Win* w, f32 x, f32 y);
void player_name(Win* w, int i, Buf* b);
void player_paint(Win* w, Canvas* c, const Theme* t);
void player_click(Win* w, int i);
bool player_can_pip(Win* w);
void player_toggle_pip(Win* w);
void player_pip_of(Tab* t, Element* e);
f64 player_pump(f64 now);
bool playing_in(const Tab* t, AvInfo* in);
void player_do(Tab* t, Element* e, AvDo what, f64 v);

typedef struct NowPlaying {
    Str title, artist, album;
    f64 time, duration;
    f64 rate, volume;
    bool playing, next, previous, live, loop, muted;
} NowPlaying;

void playing_report(void);
void playing_gone(const Tab* t);
const Tab* playing_told(void);
bool playing_now(NowPlaying* out);
void playing_command(AvDo what, f64 v);

typedef enum {
    KEY_OF_PLAY,
    KEY_OF_PAUSE,
    KEY_OF_TOGGLE,
    KEY_OF_STOP,
    KEY_OF_NEXT,
    KEY_OF_PREVIOUS,
    KEY_OF_FORWARD,
    KEY_OF_BACKWARD,
    KEY_OF_SEEK,
    KEY_OF__N
} PlayKey;

void playing_key(PlayKey k, f64 v);
bool playing_key_on(PlayKey k, const NowPlaying* n);
void plat_playing_init(void);
void plat_playing(const NowPlaying* n);

bool handoff_page(Buf* out);
void handoff_look(void);
extern const bool plat_hands_off;
void plat_handoff(const char* url);

bool code_paste(Win* w, Tab* t);
bool code_typed(Tab* t, Str s);
void link_offer(Win* w, Str text);

typedef enum {
    PIP_NONE,
    PIP_CLOSE,
    PIP_BACK,
    PIP_LESS,
    PIP_PLAY,
    PIP_MORE,
    PIP_SEEK,
    PIP__N
} PipPart;

typedef enum { PIP_MOVE, PIP_LEAVE, PIP_DOWN, PIP_DRAG, PIP_UP } PipMouse;

#define PIP_EDGE 16.f
void pip_paint(Canvas* c, f64* next);
bool pip_mouse(PipMouse what, f32 x, f32 y);
void pip_press(PipPart p);
void pip_placed(Rect screen);
bool pip_picture(Surface* out, f32 dpr);
Rect pip_size(void);

void plat_pip_open(Rect r, bool at_place);
void plat_pip_shape(f32 ratio);
Rect pip_fit(f32 w, f32 ratio, Rect room);
Rect pip_snap(Rect r, f32 screen_w, f32 screen_h);
void plat_pip_frame(const struct MediaFrame* f);
void plat_pip_dirty(void);
void plat_pip_close(void);

int plat_run(void);
bool plat_hand_over(const char* dir, const Str* urls, int n);
void plat_refuse_start(bool busy, const char* dir);
extern bool start_window, start_private;
void ahead_address(const Str* urls, int n, Buf* out);
void ahead_connect(const Str* urls, int n);
void headstart_begin(void);
void plat_window_open(Win* w, const Rect* frame);
void plat_window_close(Win* w);
void plat_window_title(Win* w, const char* title);
void plat_window_flush(Win* w);
void plat_window_front(Win* w);
bool plat_window_frame(Win* w, Rect* out);
void plat_wake(void);
void plat_cursor(Win* w, int css_cursor);
bool plat_hold_pointer(Win* w, bool on);
bool plat_clip_read(Buf* out);
bool plat_clip_picture(Str png);
void plat_clip_write(Str s);
void plat_clip_table(Str text, Str html);

enum { DIALOG_OTHER = 2 };

enum {
    DIALOG_OUTSIDE = 7,
    DIALOG_COOKIES,
    DIALOG_PLAIN,
    DIALOG_CARD,
    DIALOG_MOVE,
    DIALOG_CODE,
    DIALOG_REMOVE
};

const char* dialog_title(int kind, bool first);
int plat_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                bool* suppress);
int plat_open_panel(Win* w, bool multiple, bool dirs, Str accept, void (*each)(void* ud, Str path),
                    void* ud);
bool plat_save_panel(Win* w, const char* name, Buf* path);
int plat_menu(Win* w, f32 x, f32 y, const MenuItem* items, int n);
void plat_nest(bool (*going)(void));
int plat_menu_tree(Win* w, f32 x, f32 y, const MenuItem* items, const u8* levels, int n);
int menu_steps(Win* w, f32 x, f32 y, const MenuItem* items, const u8* levels, int n);
void share_steps(Win* w, Rect at, Str url, Str title);
void plat_drag_window(Win* w);
void plat_window_raise(Win* w);
void plat_net_watch(void** watch, Browser* b);
void plat_titlebar_double_click(Win* w);
void plat_caption(Win* w, int button);
void plat_fullscreen(Win* w);
void plat_share(Win* w, Rect at, Str url, Str title);
void plat_reveal(const char* path);
void plat_open_file(const char* path);
bool plat_program_for(const char* url, Buf* name);
void plat_open_url(const char* url);
void h_outside(void* ud, Str by, Str url);
bool plat_quarantine(const char* path, Str origin);
void plat_downloaded(const char* path);
void plat_privacy_settings(void);
void plat_apply_theme(int pref);
void plat_beep(void);
void plat_time(char* out, size_t cap);
void plat_about(void);
void plat_quit(void);
void plat_ime_reset(Win* w);
void plat_backdrop(Win* w);
void plat_marks_changed(void);
bool plat_menu_open(void);
void plat_language_changed(void);
void plat_keys_changed(void);
bool plat_keys_taken(KeyCombo k);
void plat_ax_changed(Win* w);
void plat_ax_loaded(Win* w);
void plat_ax_say(Win* w, const char* text);

void plat_last_frame(Tab* t, void (*use)(Tab* t, const Surface* s));
bool plat_compose(Win* w, Surface* out);
void plat_tick(void);
void plat_turn(void);
void plat_media_init(void);
int mac_outputs(CaptureDevice* out, int max);

typedef enum { SK_PRESS, SK_NEXT, SK_STOP } StuckKey;

int stuck_key(int k);
int stuck_pointer(Win* w, int what, f32 x, f32 y, bool* leave);
int plat_stuck_turn(Win* w);
void plat_stuck_end(void);
void plat_paint_layer(Win* w, LayerId l);
int plat_user_waits(void);

bool tab_ask_storage_access(void* ud, Str embedded, Str top);
bool follow_barred(const Tab* t);
void follow_set_site(const Tab* t, bool barred);
void follow_apply(void);
void webgpu_apply(void);

typedef struct FrameLog {
    bool on;
    int n, pumps, linked;

    struct {
        f64 t, work, page;
    } p[4096];

    f64 launched, first, loaded;
} FrameLog;

extern FrameLog frame_log;
#define DRIVE_NOBODY "nobody"
extern const char* drive_file;
void drive_start(const char* file);
void drive_frame(void);
bool drive_wants_frame(void);
int drive_frames(void);
void drive_step(void);
bool drive_waits(void);
int drive_stuck(Win* w);
bool drive_asks(void);
int drive_dialog(int kind, Str msg, Str deflt, Buf* out, bool* suppress);
int drive_panel(bool save, const char* name, void (*each)(void* ud, Str path), void* ud);
int drive_menu(const MenuItem* items, int n);
void drive_ask_state(void);
bool drive_ask_closing(void);
bool drive_answer(const char* verb, const char* arg);

#include "spaces.h"

int shell_main(const char* profile_dir, const Str* urls, int nurls, int dark);
bool shell_selftest_ui(const char* png, const char* scene, int w, int h, f32 scale);
bool shell_write_icon(const char* png, int size);
#endif
