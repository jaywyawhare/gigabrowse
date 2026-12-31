#ifndef ENGINE_INPUT_H
#define ENGINE_INPUT_H
#include "internal.h"
#include "controls.h"
#include "unicode.h"

typedef struct Popup Popup;
typedef struct Finder Finder;
typedef struct Kept Kept;
typedef struct RichEdit RichEdit;
typedef struct Speller Speller;

typedef enum {
    DRAG_NONE,
    DRAG_SELECT,
    DRAG_FIELD,
    DRAG_RANGE,
    DRAG_SCROLLBAR,
    DRAG_RESIZE,
    DRAG_LIST,
    DRAG_DATA_MAYBE,
    DRAG_DATA,
    DRAG_PLAYER
} DragKind;

typedef enum { UNIT_CHAR, UNIT_WORD, UNIT_LINE, UNIT_PARAGRAPH, UNIT_ALL } Unit;

typedef struct Pointer {
    f32 x, y;
    bool inside;
    MouseInfo last;
    int buttons, down_button, clicks;
    f64 down_t;
    f32 down_x, down_y;
    View* down_v;
    Element *down_el, *active;
    View* active_v;
    bool no_mouse;
    DragKind drag;
    View* drag_v;
    Element* drag_el;
    int drag_axis;
    f32 drag_off, drag_x, drag_y;
    Unit drag_unit;
    bool drag_moved, was_in_sel;
    f64 scroll_t;
    DomPoint sel_a, sel_b;
    u32 field_a, field_b;
    JSValue* data;
    bool data_ok;
    char data_effect[8];
    Element* data_over;
    View *data_v, *data_over_v;
    bool data_foreign;
    Str data_text;
    Element *capture, *capture_next;
    View* capture_v;
    bool capture_set;
    Element* key_active;
    bool key_eaten, key_press, key_did;
    KeyInfo key;
    char key_buf[32], code_buf[32];
    bool keyboard;
    View* wheel_v;
    Element* wheel_el;
    f64 wheel_t, snap_t;
    f32 snap_x, snap_y;
    bool wheel_x;
    Popup* popup;
    View* capture_next_v;
    View* bar_v;
    Element* bar_el;
    int bar_axis;
    bool bar_hot;
    f64 bar_t;
    f64 repeat_t, scroll_next;
    int repeat;
    Buf typed;
    f64 typed_t;
    u64 list_sig;
    Buf clip_text, clip_html;
    int cursor;
    Str status, tip;
    f64 blink0, fake_t;
    bool blink_on;
    bool moved;
    Element* player;
    f64 player_t;
    f64 sign_due;
    int player_part;
    Element* table;
    Element* lock;
    View* lock_v;

    struct {
        int id;
        Element* el;
        View* v;
        Page* away;
    } finger[TOUCH_MAX];

    int nfingers;
} Pointer;

typedef VEC(Element*) Els;

typedef struct SelSpan {
    const Node* n;
    u32 a, b;
} SelSpan;

typedef struct Wish {
    Element* e;
    u32 order;
} Wish;

typedef struct Ui {
    Element *hover, *hover_ctl;
    Els hovered, pressed;
    u32 version;
    Node* nav_from;
    bool autofocus_done;
    VEC(Wish) wishes;
    Els modals;

    struct {
        SelSpan* p;
        size_t n, cap;
        bool ok;
        DomPoint a, b;
        u64 ver;
    } spans;

    f32 goal_x;
    bool goal;
    bool sel_word;
    bool caret_scroll;
    Finder* find;
    Kept* kept;
    RichEdit* rich;
    Speller* spell;
    bool script_sel;
} Ui;

Pointer* pointer_of(Page* p);

/**
 * Return the interactive state of a document.
 * @param v (View*)
 * @return (Ui*)
 */
static inline Ui* ui_of(View* v) { return v->ui; }

/**
 * Pin an element so that it survives script, and return it; pair with drop.
 * @param e (Element*)
 * @return (Element*) NULL is allowed
 */
static inline Element* keep(Element* e) {
    if (e)
        e->n.pins++;
    return e;
}

/**
 * Undo one keep; NULL is allowed.
 * @param e (Element*)
 * @return (void)
 */
static inline void drop(Element* e) {
    if (e)
        e->n.pins--;
}

/**
 * Return the parent of a node in the flat tree, or NULL.
 * @param n (Node*)
 * @return (Node*)
 */
static inline Node* flat_up(Node* n) { return flat_parent(n); }

bool frame_place(View* v, Rect* r, f32* k);
void view_client(View* v, f32* x, f32* y);
void rect_to_top(View* v, Rect* r);
void state_chain(Els* cur, Element* e, u32 bit);

void pointer_moved(Page* top, bool real);
bool drag_autoscroll(Page* top);
void reveal_rect(View* v, Element* e, Rect r);
void drag_paint(View* v, Canvas* c);

typedef struct Spot {
    View* v;
    Element* el;
    f32 x, y;
    Hit hit;
    Page* away;
} Spot;

void pointer_lock_gone(Page* top);
Spot pointer_lock_spot(const Pointer* q);

Spot spot_at(Page* top, f32 x, f32 y);
bool fire(View* v, Node* t, const char* type, bool bubbles, bool cancelable);
bool fire_input(View* v, Element* t, const char* type, Str data, const char* input_type);
MouseInfo mouse_for(View* v, const MouseInfo* m, f32 x, f32 y);
bool scroll_box(View* v, Element* e, f32 dx, f32 dy, bool smooth);
bool scroll_from(View* v, Node* from, f32 dx, f32 dy, bool smooth);
bool scroll_edge(View* v, Node* from, bool end);
void click_on(View* v, Element* e);
void show_bar(View* v, Element* e);
Element* link_around(Node* n);
Str link_url(View* v, Element* a, Arena* out);
Str link_target(View* v, Element* e);
bool mouse_event(View* v, Element* t, const char* type, const MouseInfo* m);

bool key_typed(View* v, u32 cp);
void submit_implicitly(View* v, Element* field);
Element* event_element(Node* n);

/**
 * Tell whether n is still connected to the live document of v.
 * @param v (const View*)
 * @param n (const Node*)
 * @return (bool)
 */
static inline bool node_in_view(const View* v, const Node* n) {
    return live(v) && n && n->doc == v->doc && n->in_document;
}

/**
 * Tell whether e is still connected to the live document of v.
 * @param v (const View*)
 * @param e (const Element*)
 * @return (bool)
 */
static inline bool in_view(const View* v, const Element* e) { return e && node_in_view(v, &e->n); }

void set_status(Page* top, Str s);
void clipboard_event(View* v, const char* type, bool cut, bool plain);
bool clipboard_offer(View* v, Node* t, Str text);
void drag_data_move(Page* top, const MouseInfo* m);
void drag_data_end(Page* top, const MouseInfo* m, bool drop_it);
bool drag_data_begin(Page* top, const MouseInfo* m);
bool draggable_at(View* v, Element* e, Element** src);
void range_drag(View* v, Element* e, f32 x, f32 y, bool start);
bool range_step(View* v, Element* e, int steps, int kind);

View* focused_view(Page* top);

typedef enum { FOCUS_SCRIPT, FOCUS_MOUSE, FOCUS_KEY } FocusHow;

void focus_set(View* v, Element* e, FocusHow how);

#define PLAYER_SHOW_MS 2600
bool media_ui_controls(const Element* e);
void media_ui_overlay(View* v, Canvas* c);
void media_ui_hover(Page* top, const Spot* s, bool real);
f64 media_ui_wake(Page* top, f64 now);
bool media_ui_press(Page* top, const Spot* s);
void media_ui_drag(View* v, Pointer* q, f32 x);
void media_ui_click(Element* e, int clicks);
bool media_ui_key(Element* e, const KeyInfo* k);

bool focusable(View* v, Element* e, bool by_tab);
Element* focus_target(View* v, Element* e, FocusHow how);
Element* focus_around(View* v, Node* n);
bool focus_step(Page* top, bool forward);
void focus_check(View* v);

void autofocus_drop(View* v, const Element* e);
bool is_inert(View* v, Element* e);
Element* label_control(Element* label);
Element* editing_host(Node* n);
bool host_plain(const Element* host);
bool typing_in(View* v, Element** field, Element** host);

void field_focused(View* v, Element* e, FocusHow how);
void field_blurred(View* v, Element* e);
void field_mouse(View* v, Element* e, f32 x, f32 y, int clicks, bool shift);
void field_drag(View* v, Element* e, f32 x, f32 y);
bool edit_field_command(View* v, Element* e, Str cmd);
void edit_field_insert(View* v, Element* e, Str text, const char* input_type);
void edit_field_paste_part(View* v, Element* e, Str part, Str whole);
void field_compose(View* v, Element* e, Str text, bool commit);
void field_compose_end(View* v, Element* e);
bool field_composition(Element* e, u32* a, u32* b);
void field_reveal(View* v, Element* e);
void field_pick(View* v, Element* e, Str value);
void field_try(View* v, Element* e, Str value);
Str field_selected(Element* e);
i64 field_most(Element* e);
void field_commit(View* v, Element* e);
u32 off16(Str s, size_t byte);
size_t text_word(Str s, size_t from, bool forward);
void text_word_at(Str s, size_t at, size_t* a, size_t* b);

bool rich_command(View* v, Element* host, Str cmd);
void rich_insert(View* v, Element* host, Str text, const char* input_type);
void rich_insert_html(View* v, Element* host, Str html, const char* input_type);
void rich_compose(View* v, Element* host, Str text, bool commit);
void rich_free(RichEdit* r);
bool rich_edited(const View* v);
void rich_node_gone(View* v, Node* n);
bool rich_composition(View* v, DomPoint* a, DomPoint* b);
void rich_delete(View* v, Element* host, const char* type);
void rich_compose_end(View* v);

int point_cmp(DomPoint a, DomPoint b);
u32 node_len(const Node* n);
bool sel_range(View* v, DomPoint* start, DomPoint* end);
void sel_set(View* v, DomPoint a, DomPoint f);
bool sel_mouse(View* v, const Spot* s, int clicks, bool shift);
void sel_drag(View* v, f32 x, f32 y);
bool sel_command(View* v, Str cmd, Element* host);
void sel_text(View* v, Buf* out);
void sel_html(View* v, Buf* out);
void range_text(DomPoint a, DomPoint b, bool rendered, Buf* out);
bool sel_contains(View* v, f32 x, f32 y);
u32 map_find(const Box* b, u32 dom);
bool sel_span(View* v, const Node* text, u32* a, u32* b);
void sel_moved_node(View* v, Node* n, Node* parent, Node* prev, bool inserted);
void sel_text_changed(View* v, Text* t, u32 off, u32 removed, u32 added);
bool selectable(Node* n);
DomPoint point_at(View* v, f32 x, f32 y, bool* ok);
DomPoint point_step(DomPoint p, Unit u, bool forward, Element* host);
Rect point_rect(View* v, DomPoint p);
DomPoint point_line(View* v, DomPoint p, bool down, f32* goal, Element* host);
DomPoint point_line_end(View* v, DomPoint p, bool end, Element* host);
void select_all(View* v, Element* host);
bool block_node(const Node* n);

void find_free(View* v);
void find_node_gone(View* v, Node* n);
void find_paint(View* v, Canvas* c);
void person_marks_free(View* v);
void person_marks_node_gone(View* v, const Node* n);
void person_marks_paint(View* v, Canvas* c);
void range_rects(View* v, DomPoint a, DomPoint b, void (*cb)(void*, Rect), void* ud);
bool scroller_clip(Node* n, Rect* out);

void spell_edited(View* v, Element* e, bool by_user);
void spell_tick(Page* top, f64 now);
f64 spell_wake(Page* top);
void spell_paint(View* v, Canvas* c);
bool spell_select(View* v, Buf* out);
void spell_free(View* v);

void popup_open(View* v, Element* e, bool filter);
void popup_close(Page* top, bool commit);
bool popup_mouse(Page* top, const MouseInfo* m, int phase);
bool popup_wheel(Page* top, f32 dy);
bool popup_command(Page* top, Str cmd);
bool popup_type(Page* top, Str text);
void popup_answered(Page* top);
bool popup_modal(Page* top);
Element* popup_owner(Page* top);
void popup_paint(Page* top, Canvas* c);
void popup_node_gone(Page* top, Node* n);
void popup_view_gone(Page* top, View* v);
void popup_free(Page* top);
void popup_update(Page* top);
bool list_mouse(View* v, Element* sel, f32 x, f32 y, bool down, bool shift, bool meta);
void list_done(View* v, Element* sel);
bool list_command(View* v, Element* sel, Str cmd);
bool select_typed(View* v, Element* sel, Str text);
Element* input_datalist(Element* e);

typedef struct Picker Picker;
bool picker_fits(ControlType t);
Picker* picker_new(Element* e, bool dark);
bool date_paint(void* ud, Box* b, Canvas* c, Rect at, Color ink);
bool picker_own(ControlType type, Str value, Buf* out);
bool picker_read(ControlType type, Str s, Buf* out);
void picker_free(Picker* k);
void picker_size(const Picker* k, f32* w, f32* h);
void picker_paint(const Picker* k, View* v, Canvas* c, Rect r);
int picker_mouse(Picker* k, f32 x, f32 y, int phase);
bool picker_wheel(Picker* k, f32 x, f32 y, f32 dy);
int picker_command(Picker* k, Str cmd);
int picker_type(Picker* k, Str text);
Str picker_value(const Picker* k);
void picker_say(const Picker* k, Buf* out);

bool login_field(Element* e);
void login_click(View* v, Element* clicked);
void login_return(View* v);
bool field_drawn(View* v, Element* e, Rect* r);
bool field_seen(View* v, Element* e);
bool view_may_fill(View* v);
void fill_judge(View* v, FillSpot* s);
bool field_sent_bare(View* v, Element* e);

bool fill_field(Element* e);
void fill_tell(View* v, Element* form);

bool control_paint(void* ud, Element* e, Box* b, Canvas* c, Rect border);
void control_look(void* ud, Element* e, const Box* b, ControlLook* out);
bool control_text(void* ud, Element* e, Str* text, bool* placeholder);
f32 control_slider(void* ud, Element* e);
int control_part(Element* e, f32 x, f32 y);
f32 draw_text(View* v, Canvas* c, const FontDesc* d, Str s, Rect r, Color col, int align);
void draw_label(View* v, Canvas* c, const ComputedStyle* cs, Str s, Rect r, Color col, int align,
                bool bold);
f32 label_width(View* v, const ComputedStyle* cs, Str s, bool bold);

void files_chosen(Page* p, Element* e, const Str* paths, const ControlFile* f, int n);

bool away_mouse(Page* top, const Spot* s, bool real);
bool away_press(Page* top, bool chord, const Spot* s);
bool away_held(Page* top, Spot* s);
bool away_release(Page* top);
void away_chain(Page* top, f32 dx, f32 dy);
bool away_focus(Page* c, FocusHow how);
void away_turns(Page* top, bool forward);
void away_focused(Page* top, bool any);
void focus_away(Page* c);
bool focus_ends(Page* top, View* from, bool forward);
bool focus_step_from(Page* top, View* from, bool forward, bool* out);
#endif
