#ifndef INSPECT_H
#define INSPECT_H
#include "dev.h"
#include "inspect_text.h"

typedef struct INode {
    int id, type, nkids;
    bool known, open;
    u32 forced;
    char *name, *text;
    VEC(char*) attrs;
    struct INode *up, *first, *last, *prev, *next;
} INode;

typedef enum { INK_TEXT, INK_DIM, INK_NAME, INK_VALUE, INK_BAD, INK_WARN } Ink;

typedef struct IValue {
    char *name, *text;
    char* object;
    u8 tone;
    bool open, asked, waits;
    VEC(struct IValue*) kids;
} IValue;

typedef struct ILog {
    u8 tone;
    char mark;
    char* where;
    char* key;
    int count;
    int late;
    VEC(IValue*) parts;
} ILog;

typedef struct IMsg {
    char* text;
    size_t size;
    f64 at;
    bool sent, binary;
} IMsg;

typedef struct IReq {
    char *id, *url, *method, *type, *mime, *error, *sent, *got;
    char *posted, *who, *protocol;
    char* stack;
    int status;
    f64 began, answered, ended, size, wire;
    f64 when;
    bool cached;
    VEC(struct IMsg) msgs;
    size_t held, lost;
} IReq;

typedef struct IScript {
    char *id, *url, *text;
    bool sheet, inside, waits;
    char* map;
    u8 asked;
    IMap* maps;
    struct IScript* of;
    int file;
    IText plain, nice;
    bool shows_nice;
    int first;
} IScript;

typedef struct IFound {
    IScript* in_;
    int line;
    char* text;
} IFound;

typedef struct IBreak {
    char *id, *url;
    IPlace at;
    char* when;
    bool log, off;
    char* file;
    int line;
} IBreak;

typedef struct IFrame {
    char *id, *name, *script;
    int line, col;
    VEC(IValue*) scopes;
} IFrame;

typedef enum { IF_NONE, IF_FILTER, IF_LINE, IF_EDIT } IField;

enum { ITOOLS_MAX = 24 };

typedef enum {
    IN_BODY,
    IN_EDGE,
    IN_PICK,
    IN_PANE,
    IN_MORE = IN_PANE + INSPECT__N,
    IN_CLEAR,
    IN_FILTER,
    IN_PLACE,
    IN_CLOSE,
    IN_TOOL,
    IN_LINE = IN_TOOL + ITOOLS_MAX,
    IN_EDIT,
    IN_COLOR,
    IN__N
} IControl;

typedef struct IRun {
    Str s;
    u8 tone;
    bool struck;
} IRun;

typedef enum {
    IR_NOTE,
    IR_NODE,
    IR_STYLE,
    IR_RULE,
    IR_VALUE,
    IR_REQ,
    IR_SCRIPT,
    IR_FRAME,
    IR_HEAD,
    IR_OWN
} IRowKind;

typedef enum { ION_TEXT, ION_FOLD, ION_BOX, ION_COLOR, ION_END } IPart;

typedef struct IStyle {
    Str sheet;
    int line, col;
    Str text, one;
    Str selector;
    int sel_line, sel_col;
    bool off;
    Str color;
} IStyle;

typedef struct IRow {
    u8 kind, nruns;
    i8 box;
    i8 fold;
    u8 tone;
    char mark;
    bool top;
    bool plain;
    bool boxed;
    bool colored, link;
    Color color;
    f32 indent;
    void* at;
    int id;
    IRun run[5];
    Str end;
} IRow;

typedef struct IList {
    Rect r;
    f32 scroll;
    VEC(IRow) rows;
    int sel;
    bool ended;
} IList;

typedef struct ITool {
    const char *name, *hint;
    int id;
    bool on;
    bool left;
} ITool;

typedef struct IWant {
    int id;
    char *key, *result;
    bool came, used;
} IWant;

typedef struct Inspect {
    int tab;
    int host;
    DevClient* client;
    int pane;
    bool stale, restyle;
    bool debugs, wants;
    Arena rows;
    IList left, right;
    f32 share, share_w;
    Rect box, bar, code, ctl[IN__N];
    Rect sides;
    f32 right_top;
    u8 side;
    bool edit_left;
    Point pressed;
    u8 field;
    TextField filter, line, edit;
    int sub[INSPECT__N];
    void* own[INSPECT__N];
    struct ITool tools[ITOOLS_MAX];
    int ntools;
    int serial, waits, late;
    VEC(IWant) wanted;
    Buf got;
    bool failed;
    Arena reply;
    INode* root;
    Map nodes;
    INode* chosen;
    char* editing;
    char* sheet;
    int sheet_line, sheet_col;
    char *before, *after;
    bool states, classes;
    VEC(char*) dropped;
    Map meant;
    Buf facts, colors;
    bool stops;
    char* sought;
    int finds, find;
    Buf styles, computed;
    VEC(ILog*) logs;
    VEC(char*) typed;
    int recall;
    int errors;
    int shown;
    int picked;
    bool arrived;
    VEC(IReq*) reqs;
    IReq* req;
    char* body;
    VEC(IScript*) scripts;
    IScript* script;
    VEC(IBreak) breaks;
    VEC(IFrame*) frames;
    int frame;
    char* why;
    f32 code_x, code_y;
    int code_line;
    int asked_line;
    u8 throws;
    VEC(IValue*) watch;
    bool rewatch;
    bool sheets;
    bool by_menu;
    bool searches;
    VEC(struct IFound) found;
    char* found_for;
    void* loads;
} Inspect;

typedef struct InspectPanel InspectPanel;

struct InspectPanel {
    const char* name;
    const char* find;
    void (*clear)(Inspect* v);
    int (*tools)(const Inspect* v, ITool* out);
    void (*act)(Win* w, Inspect* v, int id);
    void (*place)(Inspect* v, Rect r);
    f32 heads;
    void (*shown)(Inspect* v);
    void (*look)(Inspect* v);
    void (*again)(Inspect* v);
    void (*rows)(Inspect* v);
    void (*paint)(Win* w, Canvas* c, const Theme* t, Inspect* v);
    bool (*paint_row)(Canvas* c, const Theme* t, const Inspect* v, const IRow* r, Rect q);
    bool (*press)(Win* w, Inspect* v, f32 x, f32 y, int clicks);
    void (*row)(Win* w, Inspect* v, IRow r, IPart on, int clicks);
    bool (*edit)(Win* w, Inspect* v, Str cmd);
    bool (*key)(Win* w, Inspect* v, const KeyInfo* k, bool dn);
    void (*line)(Inspect* v, Str text);
    bool (*done)(Win* w, Inspect* v, Str text);
    bool (*seek)(Inspect* v, bool go);
    void (*point)(Win* w, Inspect* v, const IRow* r);
    void (*menu)(Win* w, Inspect* v, f32 x, f32 y);
    bool (*wheel)(Inspect* v, f32 x, f32 y, f32 dx, f32 dy);
    void (*event)(Inspect* v, Str method, const Json* params);
    void (*anew)(Inspect* v);
    void (*end)(Inspect* v);
};

const InspectPanel* inspect_panel(int pane);
extern const InspectPanel inspect_elements, inspect_console, inspect_sources, inspect_network,
    inspect_device, inspect_storage, inspect_speed;

#define BAR 36.f
#define PAD 12.f
#define CODE_ROW 18.f
#define LIST_ROW 20.f

Inspect* inspect_of(const Win* w);
Win* inspect_page_win(const Inspect* v);
void inspect_move_out(Win* w, Inspect* v, bool out);
const Json* inspect_ask(Inspect* v, const char* method, const char* params, ...);
const Json* inspect_want(Inspect* v, const char* method, const char* params, ...);
void inspect_forget_wanted(Inspect* v);
void inspect_wanted_used(Inspect* v);
void inspect_choose(Inspect* v, INode* n);
void inspect_open_node(Inspect* v, INode* n, bool open);
void inspect_reveal(Inspect* v, int node);
void inspect_look(Inspect* v);
void inspect_open_value(Inspect* v, IValue* x);
void inspect_read_value(Inspect* v, IValue* x);
void inspect_run(Inspect* v, Str line);
void inspect_late(Inspect* v, int id, const Json* result);
bool inspect_may_paste(Inspect* v);
void inspect_pane(Inspect* v, int pane);
void inspect_find(Inspect* v);
void inspect_document(Inspect* v);
int inspect_int(const Json* o, const char* key, int dflt);
char* inspect_copy(const Json* o, const char* key);
IValue* inspect_value(const Json* remote, Str name, bool plain);
void inspect_value_free(IValue* x);
void inspect_log(Inspect* v, Str text, Ink tone);
void inspect_put_curl(const IReq* r, bool secrets, Buf* out);
void inspect_put_har(IReq* const* reqs, size_t n, bool secrets,
                     void (*body)(void* ud, const IReq* r, Buf* out), void* ud, Buf* out);
void inspect_put_date(f64 s, Buf* out);
bool inspect_is_secret(Str header);
void inspect_plain_url(Str url, Buf* out);
void inspect_show_script(Inspect* v, IScript* s, int line);
void inspect_show_place(Inspect* v, Str id, int line);
IScript* inspect_script(Inspect* v, Str id);
void inspect_drop_scripts(Inspect* v);
void inspect_know_sheets(Inspect* v);
void inspect_drop_frames(Inspect* v);
void inspect_arrived(Inspect* v);
void iload_map(Inspect* v, IScript* s);
void iload_drop(Inspect* v);
void inspect_map_came(Inspect* v, IScript* s, Str json);
void inspect_rows(Inspect* v);
IRow* irow_add(IList* l, IRowKind kind, void* at, int depth);
void irow_text(IRow* r, Str s, Ink tone);
IRow* irow_note(IList* l, const char* s, Ink tone);
void irow_value(Inspect* v, IList* l, IValue* x, int depth);
void irow_lines(IList* l, Str s, bool pairs);
bool itext_has(Str s, Str what);
Str itext_line(Arena* a, Str s);
Str itext_name(Str url);
extern const TextStyle T_CODE, T_PANE, T_NOTE;
void inspect_enter(Win* w, Inspect* v, IField f);
void inspect_edit_text(Win* w, Inspect* v, const char* what, Str text, bool left);
void inspect_rows_anew(Win* w, Inspect* v);
bool inspect_beside(const Win* w);
f32 inspect_end_width(const IRow* r, f32 wide);
Rect inspect_color_at(const IRow* r, Rect q);
void ipick_open(Inspect* v, Rect at, Str color, void (*chosen)(Inspect* v, Str color, bool again));
void ipick_close(Inspect* v);
void ipick_layout(Inspect* v);
void ipick_paint(Win* w, Canvas* c, const Theme* t, const Inspect* v);
void ipick_drag(Inspect* v, f32 x, f32 y, bool first);
bool ipick_key(Inspect* v, Str cmd);
bool inspect_tall(const Inspect* v);
Color inspect_ink(const Theme* t, int tone);
#endif
