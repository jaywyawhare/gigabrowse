#ifndef LAYOUT_INTERNAL_H
#define LAYOUT_INTERNAL_H
#include "image.h"
#include "layout.h"
#include "unicode.h"
#include "css_props.h"
#include <math.h>
#include <limits.h>

#define INDEF (-1.0f)

/**
 * Tell whether a size is definite, that is not INDEF.
 * @param v (f32)
 * @return (bool)
 */
static inline bool is_def(f32 v) { return v >= 0; }

/**
 * Return v, or other when v is indefinite.
 * @param v (f32)
 * @param other (f32)
 * @return (f32)
 */
static inline f32 def_or(f32 v, f32 other) { return is_def(v) ? v : other; }

enum { MAX_BOX_DEPTH = 600 };

typedef struct Edges {
    f32 t, r, b, l;
} Edges;

typedef struct MinMax {
    f32 min, max;
} MinMax;

typedef struct Strut {
    f32 pos, neg;
} Strut;

/**
 * Return the collapsed margin of a set of adjoining margins.
 * @param s (Strut)
 * @return (f32)
 */
static inline f32 strut_sum(Strut s) { return s.pos + s.neg; }

typedef struct FloatRows {
    f32 cbw, w, h, step;
    Edges m;
    const ComputedStyle* cs;
    bool left;
    int n;
    f32 reach[];
} FloatRows;

/**
 * Add one margin to a set of adjoining margins.
 * @param s (Strut)
 * @param m (f32)
 * @return (Strut)
 */
static inline Strut strut_add(Strut s, f32 m) {
    if (m > s.pos)
        s.pos = m;
    if (m < s.neg)
        s.neg = m;
    return s;
}

/**
 * Unite two sets of adjoining margins.
 * @param a (Strut)
 * @param b (Strut)
 * @return (Strut)
 */
static inline Strut strut_join(Strut a, Strut b) {
    return (Strut){MAX(a.pos, b.pos), MIN(a.neg, b.neg)};
}

typedef struct LBox LBox;
typedef struct Bfc Bfc;
typedef struct Ifc Ifc;
struct LineSink;
typedef struct Mc Mc;
typedef struct Pages Pages;

enum {
    SP_SHRINK   = 1,
    SP_SOFT_H   = 2,
    SP_IGNORE_H = 4,
    SP_IGNORE_W = 8,
    SP_TRIM_A   = 16,
    SP_TRIM_Z   = 32
};

typedef struct ColRow {
    f32 y, end, h, out, room;
    bool last;
} ColRow;

typedef struct Space {
    f32 cbw, cbh;
    f32 edge;
    f32 avail_w, avail_h;
    f32 fix_w, fix_h;
    f32 quirk_h;
    u32 flags;
    Bfc* bfc;
    f32 bfc_x, bfc_y;
    f32 frag_h, frag_y;
    Pages* pages;
    const ColRow* rows;
    f32 page_w;
} Space;

#define SPACE_KEY offsetof(Space, bfc)

typedef struct Inner {
    f32 w, h;
    f32 min_h, max_h;
    const Space* sp;
    f32 content_h;
} Inner;

typedef struct Algo {
    void (*layout)(Layout* l, LBox* b, Inner* in);
    MinMax (*minmax)(Layout* l, LBox* b, f32 content_h);
} Algo;

typedef struct Measured {
    Space key;
    f32 w, h, base1, base2;
    bool intact;
    bool past;
    u32 asked;
} Measured;

enum { NMEASURED = 12 };

struct LBox {
    Box b;
    ComputedStyle *ls, *ps;
    u8 wm, pwm, orth;
    bool synced;
    u32 news;
    u8 ovf_x, ovf_y;
    f32 ax, ay, pw, ph;
    Rect ov;
    bool seen, scroll_known;
    u32 order;
    f32 acc_x, acc_y;
    struct Columns* cols;
    LBox* strip;
    f32 strip_y;
    f32 stick_x, stick_y;
    f32 x, y;
    f32 w, h;
    f32 base1, base2;
    Edges m;
    Edges pad, bor, sb;
    Edges collapsed;
    bool has_collapsed;
    f32 content_h;
    Strut top, bottom;
    bool collapses;
    Strut head, peek_head;
    f32 sx, sy;
    u8 salign_x, salign_y;
    Rect* area;
    struct SubGrid* sub;
    Space key;
    u64 floats;
    bool valid, stale, float_dep;
    bool uncut;
    bool in_top_margin;
    f32 in_deep, in_tallest;
    u8 nmeasured, next_measured, cap_measured;
    Measured* measured;
    MinMax mm;
    f32 mm_h;
    bool mm_valid;
    u8 mm_nold;

    struct {
        MinMax mm;
        f32 h;
    } mm_old[3];

    Strut peek;
    f32 peek_w;
    u32 peek_gen;
    bool peek_through;
    bool leaks_floats;
    bool is_block_level, breaks_inline;
    bool cut;
    bool center_y;
    bool is_control, shrinks;
    bool has_first_letter, force_pre, outside_marker;
    u8 symbol;
    bool nested_marker;
    u16 depth;
    u32 src_a, src_b;
    LBox* next_piece;
    ComputedStyle* img_cs;
    ComputedStyle *anon_cs, *anon_of;
    u16 gen_item;
    u8 gen;
    Str gen_text;
    Ifc *ifc, *ifc1;
    VEC(LBox*) ifc_texts;
    ComputedStyle* first_line;
    char* lineblob;
    Frag* lfrags;
    void* priv;
    f32 def_h;
    ReplacedInfo ri;
    f32 shifted;
    f32 plain_max;
    f32 cell_h;
    u32 asked, laid_gen;
    bool mm_asks;
    bool split;
    bool lead_push;
    f32 cell_saw;
    struct Anchored* anch;
    FloatRows* rows;
    f32 ox, oy;
    Line* own_lines;
    bool cell_trial, cell_cut;
    bool touched : 1, child_touched : 1, refilled : 1;
    bool own_dirty;
    bool ifc_dirty;
    bool grafted;
    u8 remade;
};

_Static_assert(sizeof(LBox) <= 1024, "a box fits its size class");

#define LB(p) ((LBox*)(p))
#define BX(p) ((Box*)(p))
#define EACH_CHILD(c, p) for (LBox* c = LB((p)->b.first); c; c = LB(c->b.next))

/**
 * A <foreignObject>: a block out of flow whose parent is the box of the outermost <svg>. src/paint
 * puts it where the drawing has it.
 * @param b (const LBox*)
 * @return (bool)
 */
static inline bool ly_is_foreign(const LBox* b) {
    return b->b.oof && !b->b.pseudo && b->b.kind == BOX_BLOCK &&
           el_is_svg(b->b.node, T_foreignObject);
}

/**
 * Return the next sibling, or NULL.
 * @param b (const LBox*)
 * @return (LBox*)
 */
static inline LBox* ly_next(const LBox* b) { return LB(b->b.next); }

/**
 * Return the parent box, or NULL for the viewport and unlinked boxes.
 * @param b (const LBox*)
 * @return (LBox*)
 */
static inline LBox* ly_parent(const LBox* b) { return LB(b->b.parent); }

void ly_box_news(Layout* l, LBox* b);
LBox* ly_box_new(Layout* l, BoxKind k, ComputedStyle* cs, Node* n);
void ly_box_free(Layout* l, LBox* b);
void ly_append(LBox* parent, LBox* c);
void ly_insert(LBox* parent, LBox* c, LBox* before);
void ly_unlink(LBox* c);
LBox* ly_walk(LBox* n, const LBox* root);
LBox* ly_walk_skip(LBox* n, const LBox* root);
void ly_set_style(Layout* l, LBox* b, ComputedStyle* cs);
ComputedStyle* ly_anon_style(Layout* l, LBox* parent, Display d);
void ly_rot_sweep(Layout* l);
void ly_touch(LBox* b);
void ly_drop_caches(LBox* b);
void ly_dirty(Layout* l, LBox* b);
void ly_dirty_inline(Layout* l, LBox* b);
LBox* ly_container(const LBox* b);

/**
 * Tell whether a box is a scroll container, overflow: hidden and the viewport included.
 * @param b (const LBox*)
 * @return (bool)
 */
static inline bool ly_is_scroller(const LBox* b) {
    return b->b.kind == BOX_VIEWPORT || b->ovf_x == OVF_HIDDEN || b->ovf_x >= OVF_SCROLL ||
           b->ovf_y == OVF_HIDDEN || b->ovf_y >= OVF_SCROLL;
}

Edges ly_menu_padding(const LBox* b);

void ly_survey(Layout* L);
void ly_regraft(Layout* L, LBox* b);
void ly_unlist(Layout* L, const LBox* b);
void ly_order(Layout* L);
int ly_by_order(const void* a, const void* b);
void ly_refresh(LBox* b);
bool ly_establishes_bfc(const LBox* b);

/**
 * Return where the content box starts along the line, from the border box, own axes.
 * @param b (const LBox*)
 * @return (f32)
 */
static inline f32 ly_cx(const LBox* b) { return b->bor.l + b->pad.l + b->sb.l; }

/**
 * Return where the content box starts in block direction, from the border box, own axes.
 * @param b (const LBox*)
 * @return (f32)
 */
static inline f32 ly_cy(const LBox* b) { return b->bor.t + b->pad.t + b->sb.t; }

/**
 * Return the room that scrollbars take off the height, own axes.
 * @param b (const LBox*)
 * @return (f32)
 */
static inline f32 ly_sb_h(const LBox* b) { return b->sb.t + b->sb.b; }

/**
 * Return the width of borders and padding on both sides, own axes, without scrollbars.
 * @param b (const LBox*)
 * @return (f32)
 */
static inline f32 ly_edge_w(const LBox* b) { return b->bor.l + b->pad.l + b->bor.r + b->pad.r; }

/**
 * Return the height of borders and padding at both ends, own axes, without scrollbars.
 * @param b (const LBox*)
 * @return (f32)
 */
static inline f32 ly_edge_h(const LBox* b) { return b->bor.t + b->pad.t + b->bor.b + b->pad.b; }

/**
 * Return the border box width of a child in its parent's axes.
 * @param c (const LBox*)
 * @return (f32)
 */
static inline f32 ly_pw(const LBox* c) { return c->orth ? c->h : c->w; }

/**
 * Return the border box height of a child in its parent's axes.
 * @param c (const LBox*)
 * @return (f32)
 */
static inline f32 ly_ph(const LBox* c) { return c->orth ? c->w : c->h; }

/**
 * Tell whether the direction of a box is right to left.
 * @param b (const LBox*)
 * @return (bool)
 */
static inline bool ly_rtl(const LBox* b) { return b->b.cs->direction == 1; }

Space ly_space(f32 cbw, f32 cbh);
void ly_layout(Layout* l, LBox* c, const Space* sp);
void ly_measure(Layout* l, LBox* c, const Space* sp, f32* w, f32* h);
void ly_cell_measure(Layout* l, LBox* c, const Space* sp, f32* h, f32* base1);
void ly_margins(LBox* c, f32 edge);
void ly_edges(Layout* l, LBox* b, f32 edge);
void ly_spoil(LBox* b);
MinMax ly_minmax(Layout* l, LBox* b, f32 content_h);
MinMax ly_contrib(Layout* l, LBox* c, f32 cbh);
MinMax ly_contrib_h(Layout* l, LBox* c, f32 cbh, f32 fix_h);
MinMax ly_outer_minmax(Layout* l, LBox* c, const Space* sp);
f32 ly_len_w(Layout* l, LBox* c, Len v, const Space* sp);
f32 ly_len_h(Layout* l, LBox* c, Len v, const Space* sp, f32 content_h);
f32 ly_used_w(Layout* l, LBox* b, const Space* sp);
f32 ly_used_h(Layout* l, LBox* b, const Space* sp, f32 content_h);
f32 ly_def_h(Layout* l, LBox* b, const Space* sp, f32 w);
f32 ly_sized(const LBox* b, Len v, f32 w, f32 e, f32 basis);
f32 ly_clamp_w(Layout* l, LBox* b, const Space* sp, f32 w);
f32 ly_transferred(Layout* l, LBox* b, const Space* sp, f32 w);
f32 ly_clamp_h(Layout* l, LBox* b, const Space* sp, f32 h, f32 content_h);
f32 ly_quirk_h(const Layout* l, const LBox* b, const Space* sp);
f32 ly_ratio(const LBox* b);
Space ly_own_space(const LBox* c, const Space* sp);
f32 ly_align_k(Align a, bool rev, bool self_rev);

/**
 * Tell whether an alignment value lets an auto size stretch: auto, normal or stretch.
 * @param a (Align)
 * @return (bool)
 */
static inline bool ly_stretches(Align a) {
    return a.kind == AL_AUTO || a.kind == AL_NORMAL || a.kind == AL_STRETCH;
}

bool ly_unsafe(const ComputedStyle* cs, int prop);

/**
 * Map a computed writing-mode to the codes of LBox.wm.
 * @param cs (const ComputedStyle*)
 * @return (u8)
 */
static inline u8 ly_wm(const ComputedStyle* cs) {
    return cs->writing_mode < 3 ? cs->writing_mode : cs->writing_mode == 3 ? 1 : 3;
}

bool ly_self_rev_in(const LBox* b, const LBox* p, bool x);
bool ly_self_rev(const LBox* b, bool horizontal);

/**
 * Tell whether row-reverse, track-reverse and the like grow the content backwards on an axis.
 * @param b (const LBox*)
 * @param horizontal (bool)
 * @return (bool)
 */
static inline bool ly_flex_flips(const LBox* b, bool horizontal) {
    const ComputedStyle* s = b->b.cs;
    if (b->b.kind == BOX_GRID && s->lanes && s->lanes_dir & 12) {
        const bool rows =
            s->lanes_dir & 3 ? (s->lanes_dir & 3) == 1 : !s->grid_cols && s->grid_rows;
        return s->lanes_dir & (rows == (horizontal == !b->wm) ? 4 : 8);
    }
    if (b->b.kind != BOX_FLEX)
        return false;
    return (s->flex_dir < 2) == (horizontal == !b->wm) ? s->flex_dir & 1 : s->flex_wrap == 2;
}

/**
 * Tell whether the overflow of a box extends to the left, by writing mode and flow.
 * @param b (const LBox*)
 * @return (bool)
 */
static inline bool ly_scrolls_left(const LBox* b) {
    return (b->wm ? b->wm == 1 : ly_rtl(b)) != ly_flex_flips(b, true);
}

/**
 * Tell whether the overflow of a box extends upwards, by writing mode and flow.
 * @param b (const LBox*)
 * @return (bool)
 */
static inline bool ly_scrolls_up(const LBox* b) {
    return (b->wm && ly_rtl(b) != (b->wm == 3)) != ly_flex_flips(b, false);
}

bool ly_has_rtl(Str s);
void ly_stand_up(const ComputedStyle* cs, ShapedRun* runs, int n, Str s);
void ly_hyphenate(Str s, u32 from, u32 to, const ComputedStyle* cs, u8* brk);

enum { OOF_FREE = -1, OOF_AT_CENTER = 3 };

typedef struct OofGuide {
    Rect in, outer;
    bool filled[2];
    i8 pin[2];
    f32 center[2];
    bool anchored;
    bool measure;
    f32 room_w, room_h;
    bool fits;
} OofGuide;

LBox* ly_pseudo_box(Element* e, int pseudo);
Rect ly_oof_area(const LBox* b);
void ly_place_oof(Layout* L, LBox* b, OofGuide* g);
bool ly_is_anchored(const LBox* b);
void ly_place_anchored(Layout* L, LBox* b);
void ly_see(Layout* L, LBox* b, bool seen);
void ly_free_anchored(LBox* b);
void ly_new_options(Layout* L);
u32 ly_top_order(const LBox* b);
bool ly_anchored_insets(const LBox* b, f32 out[4]);
ComputedStyle* ly_turned_style(ComputedStyle* cs, u8 wm, ComputedStyle* room);
bool ly_centers_all(const LBox* b);
void ly_slide_thumb(Layout* L, LBox* track, f32 room);
void ly_shift_content(LBox* b, f32 dx, f32 dy);
const Algo* ly_algo(const LBox* b);
extern const Algo ly_block_algo, ly_table_algo;
void ly_cell_shift(LBox* o, f32 dy);
void ly_tables(Layout* l);
void ly_table_forget(Layout* l);
void ly_table_free(LBox* b);

extern const Algo ly_flex_algo, ly_grid_algo;
f32 ly_len_axis(Layout* l, LBox* c, bool x, Len v, const Space* sp, f32 content);
f32 ly_clamp_axis(Layout* l, LBox* c, bool x, f32 v, const Space* sp, f32 content);
f32 ly_edge_axis(const LBox* c, bool x);
f32 ly_box_ratio(const LBox* c);
f32 ly_ratio_size(const LBox* c, bool x, f32 other);
bool ly_scrolls_axis(const LBox* c, bool x);
void ly_try(Layout* l, LBox* c, const Space* sp);
int ly_items(LBox* b, LBox*** out);
bool ly_item_baseline(const LBox* b, const LBox* c, bool x, bool last, f32* pos);
f32 ly_gap(Len g, f32 basis);
bool ly_grid_tracks(const LBox* b, const f32** cols, int* ncols, const f32** rows, int* nrows,
                    int lead[2], int reps[2], int sub[2]);
void ly_distribute(Align a, f32 room, int n, f32* before, f32* between);

typedef struct ColSet {
    f32 y0, end, h, out, used, rule, room;
    int cols;
    bool span;
} ColSet;

typedef struct McMark {
    size_t nsets;
    int nth;
    const ColRow* rows;
    f32 out, frag_h, frag_y, shortage;
    Strut st;
    ColSet top;
} McMark;

typedef struct Columns {
    f32 stride, width;
    int n;
    ColSet set[];
} Columns;

bool ly_is_multicol(const LBox* b);
void ly_multicol_layout(Layout* l, LBox* b, Inner* in);
MinMax ly_multicol_minmax(const LBox* b, MinMax content);
Point ly_strip_shift(const LBox* mc, f32 y);
bool ly_strip_part(const LBox* mc, f32* y, f32 end, f32* z);
bool ly_in_spanner(const LBox* mc, f32 y);
bool ly_spans(const LBox* c);
f32 ly_spanner(Bfc* f, LBox* c, f32 last, f32 end, f32* x, f32* y);
McMark ly_mc_mark(const Bfc* f);
void ly_mc_rewind(Bfc* f, const McMark* k);
size_t ly_mc_sets(const Bfc* f);
ColRow ly_col_row(const Bfc* f, f32 y);
f32 ly_row_skip(const Bfc* f, f32 y, f32 h);
void ly_short(Bfc* f, f32 y, f32 by);

bool ly_replaced_info(Layout* l, LBox* b);
void ly_replaced_size(Layout* l, LBox* b, const Space* sp, f32* w, f32* h);
bool ly_control_size(Layout* l, LBox* b, f32* w, f32* h);
bool ly_is_listbox(const Element* select);
bool svg_view_box(const Element* e, f32 v[4]);

typedef struct FloatBox {
    f32 l, t, r, b;
    bool left;
    f32 max_l, max_r, top;
    const FloatRows* rows;
} FloatBox;

struct Bfc {
    VEC(FloatBox) f;
    size_t skip;
    f32 skip_y;
    f32 frag_h, frag_y;
    Pages* pages;
    const ColRow* rows;
    bool fragmented;
    f32 shortage;
    struct Mc* mc;
    bool dry;
    bool pushed, top_margin;
    f32 deep;
    f32 tallest;
    VEC(f32)
    cuts;
    int clamp;
    f32 clamp_y;
    bool clamped;
    bool collapse;
    int lines, fit;
    f32 limit;
};

void ly_hide(LBox* b);
void ly_bfc_free(Bfc* f);
f32 ly_float_clear(const Bfc* f, int clear);
f32 ly_float_bottom(const Bfc* f);
f32 ly_float_band(Bfc* f, f32 y, f32 h, f32* l, f32* r);
f32 ly_float_lines(Bfc* f, f32 y, f32 h, f32* l, f32* r);
const FloatRows* ly_float_rows(Layout* l, LBox* c, f32 cbw, f32 w, f32 h);
bool ly_float_active(Bfc* f, f32 y);
u64 ly_floats_near(const Bfc* f, f32 x, f32 y);
void ly_float_put(Bfc* f, Rect margin_box, bool left, const FloatRows* rows);
void ly_float_rewind(Bfc* f, size_t n);
f32 ly_frag_push(Bfc* f, f32 y, f32 h);

enum {
    BREAK_AVOID = 1,
    BREAK_AVOID_PAGE,
    BREAK_PAGE,
    BREAK_LEFT,
    BREAK_RIGHT,
    BREAK_RECTO,
    BREAK_VERSO,
    BREAK_AVOID_COLUMN,
    BREAK_COLUMN,
    INSIDE_AVOID_COLUMN = 3
};

bool ly_page_top(Pages* p, f32 y);
f32 ly_page_end(Pages* p, f32 y);
f32 ly_page_room(Pages* p);
void ly_pages_begin(Layout* L, Space* sp);
void ly_pages_free(Layout* l);
void ly_pages_rewind(Pages* p, f32 y);
void ly_pages_settle(Layout* L);
f32 ly_page_w(Pages* p, f32 y);
f32 ly_page_break(const Bfc* f, const LBox* prev, const LBox* c, f32 y);
f32 ly_keep_below(Layout* l, const LBox* c);
bool ly_cuts(const LBox* c);
void ly_page_items(Layout* l, LBox* b, Inner* in);

/**
 * Tell whether y, in the space of the formatting context, is at the top of a column.
 * @param f (const Bfc*)
 * @param y (f32)
 * @return (bool)
 */
static inline bool ly_frag_top(const Bfc* f, f32 y) {
    if (f->pages)
        return ly_page_top(f->pages, y - f->frag_y);
    const ColRow r = f->rows ? ly_col_row(f, y) : (ColRow){.h = f->frag_h};
    const f32 at   = (y - f->frag_y - r.y) / r.h;
    return (at - floorf(at + 1e-4f)) * r.h < 0.01f;
}

/**
 * Return the y of the next column cut after y.
 * @param f (const Bfc*)
 * @param y (f32)
 * @return (f32)
 */
static inline f32 ly_frag_next(const Bfc* f, f32 y) {
    if (f->pages)
        return f->frag_y + ly_page_end(f->pages, y - f->frag_y);
    const ColRow r = f->rows ? ly_col_row(f, y) : (ColRow){.h = f->frag_h};
    const f32 from = f->frag_y + r.y;
    return from + (floorf((y - from) / r.h + 1e-4f) + 1) * r.h;
}

f32 ly_flow_part(Layout* l, LBox* b, Inner* in, Bfc* f, f32 cx, f32 cw, f32 y,
                 struct LineSink* sink, f32* last);
bool ly_place_float(Layout* l, LBox* c, Bfc* f, f32 x, f32 w, f32 y, f32 cbh, f32 quirk_h, f32 room,
                    Rect* out);

typedef enum {
    IT_TEXT,
    IT_TAB,
    IT_OPEN,
    IT_CLOSE,
    IT_ATOMIC,
    IT_FLOAT,
    IT_OOF,
    IT_BR,
    IT_BLOCK,
    IT_WBR,
    IT_RUBY
} ItemType;

typedef struct Item {
    u8 type, level, para;
    bool wrap, shy, soft;
    u32 start, end;
    LBox* box;
    ComputedStyle* cs;
    ShapedRun* runs;
    int nruns;
    u32 box_off;
    LBox* lca;
} Item;

enum { LY_BREAK_HYPHEN = UC_BREAK_MANDATORY + 1 };

/**
 * Tell whether a line may end at a place inside a text.
 * @param brk (u8) of Ifc.brk
 * @return (bool)
 */
static inline bool ly_may_break(u8 brk) {
    return brk == UC_BREAK_ALLOWED || brk == LY_BREAK_HYPHEN;
}

struct Ifc {
    Str text;
    Item* items;
    int n;
    u8* brk;
    f32* pos;
    u8* edge;
    bool bidi, has_floats, stale;
    u8 base_level;
    int nseg;
};

enum {
    EDGE_GROW_START  = 1,
    EDGE_CUT_START   = 2,
    EDGE_CUT_WRAPPED = 4,
    EDGE_MAY_CUT_END = 8,
    EDGE_CUT_END     = 16
};

Ifc* ly_ifc(Layout* l, LBox* b, bool first_line);

/**
 * Return the advance of an item from its start to byte off, in px.
 * @param f (const Ifc*)
 * @param it (const Item*)
 * @param off (u32)
 * @return (f32)
 */
static inline f32 ly_adv(const Ifc* f, const Item* it, u32 off) {
    return off > it->start ? f->pos[off - 1] : 0;
}

bool ly_inline_before_oof(const LBox* b);
ComputedStyle* ly_merge_style(Layout* l, ComputedStyle* cs, ComputedStyle* block,
                              ComputedStyle* line);
void ly_merged_free(Layout* l);
Str ly_cased(Layout* l, Str s, const ComputedStyle* cs);
ComputedStyle* ly_first_line_style(Layout* l, LBox* b);
void ly_ifc_free(LBox* b);
int ly_ruby_base(const Item* items, int i);
bool ly_ifc_empty(const Ifc* f, int from, int to);
MinMax ly_ifc_minmax(Layout* l, LBox* b, f32 content_h);
typedef VEC(Line) Lines;
typedef VEC(Frag) Frags;
typedef VEC(ShapedRun) Runs;

typedef struct LineSink {
    Lines lines;
    Frags frags;
    Runs runs;
    VEC(ShapedGlyph) glyphs;
    VEC(u32) own;
} LineSink;

typedef struct RunCtx {
    Layout* l;
    LBox* b;
    Ifc* ifc;
    LineSink* out;
    Bfc* bfc;
    f32 bfc_x, bfc_y;
    f32 x, w, cbh, quirk_h;
    bool first;
    int cut;
    bool trim_a, trim_z;
} RunCtx;

enum { TRIM_START = 1, TRIM_END = 2 };

int ly_box_trim(const LBox* b);
f32 ly_run_lines(RunCtx* c, int from, int to, f32 y);
void ly_lines_finish(LBox* b, LineSink* s);
void ly_lines_drop(LBox* b);

/**
 * Tell whether text-wrap lets the lines of this style wrap.
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
static inline bool ly_wraps(const ComputedStyle* cs) { return cs->text_wrap != 1; }

/**
 * The bytes of a space separator (Zs) of three UTF-8 bytes.
 * @param b (u32)
 * @return (bool)
 */
static inline bool ly_space_utf8(u32 b) {
    return (b >= 0xE28080 && b <= 0xE2808A) || b == 0xE280AF || b == 0xE2819F || b == 0xE38080 ||
           b == 0xE19A80;
}

typedef struct FontInfo {
    FontStack* st;
    f32 asc, desc, line, xh, size, zero;
} FontInfo;

const FontInfo* ly_font(Layout* l, const ComputedStyle* cs);
void ly_shape_opts(const ComputedStyle* cs, bool rtl, ShapeOpts* o);
f32 ly_line_height(Layout* l, const ComputedStyle* cs);

enum { GEN_NONE, GEN_TEXT, GEN_COUNTED, GEN_CONTROL };

void ly_build(Layout* l);
bool ly_make_content(Layout* l, LBox* b, Element* e, const ComputedStyle* cs, int pseudo);
LBox* ly_make_marker(Layout* l, Element* e, LBox* li);
void ly_set_text(LBox* t, Str s, u8 gen);
void ly_counters(Layout* l);
f32 ly_contain_intrinsic(const LBox* b, bool width);
bool ly_size_contained(const LBox* b, bool width);
ReplacedInfo ly_url_size(const CssImage* img);
void ly_first_letter(Layout* l, LBox* b);
ComputedStyle* ly_letter_style(Layout* l, LBox* f, ComputedStyle* cs);

bool ly_in_top_layer(const LBox* b);
void ly_oof(Layout* l, LBox* b);
void ly_strip_place(LBox* b, const LBox* cb);
Edges ly_physical(Edges e, u8 wm);
Point ly_strip_move(const LBox* cont, f32 y);
Point ly_phys(const LBox* cont, f32 x, f32 y, f32 w, f32 h);
bool ly_is_abs_cb(const LBox* b);
bool ly_is_fixed_cb(const LBox* b);
void ly_commit(Layout* l);

void ly_settle(Layout* l, LBox* b);

bool ly_turned(Layout* l, bool moot);
LBox* ly_scroller_along(const LBox* b, bool y, bool* fixed);
LBox* ly_scroller_of(const LBox* b);
f32 ly_stuck_at(const LBox* b, const LBox* s, bool y, f32 scroll);
void ly_stick(Layout* l, LBox* scroller);

typedef struct Merged {
    ComputedStyle *cs, *block, *line, *out;
    u32 next;
} Merged;

/**
 * The box n places after order[i] is on its way into the cache when a pass over all boxes gets
 * there.
 * @param p (LBox**)
 * @param n (size_t)
 * @param i (size_t)
 * @return (void)
 */
static inline void ly_ahead(LBox** p, size_t n, size_t i) {
    if (i >= n)
        return;
    const char* b = (const char*)p[i];
    __builtin_prefetch(b, 1);
    __builtin_prefetch(b + 128, 1);
    __builtin_prefetch(b + 256, 1);
    __builtin_prefetch(b + 384, 1);
}

typedef struct Chains {
    u32 *head, cap;
} Chains;

/**
 * Return the head of the chain for a key of three pointers; the table must not be empty.
 * @param h (const Chains*)
 * @param a (const void*)
 * @param b (const void*)
 * @param c (const void*)
 * @return (u32*)
 */
static inline u32* ly_chain(const Chains* h, const void* a, const void* b, const void* c) {
    u64 k = ((uintptr_t)a >> 4) * 0x9E3779B97F4A7C15u ^ ((uintptr_t)b >> 4) * 0xC2B2AE3D27D4EB4Fu ^
            ((uintptr_t)c + 1) * 0x165667B19E3779F9u;
    return &h->head[(k ^ k >> 32) & (h->cap - 1)];
}

bool ly_chains_grow(Chains* h, size_t n);

struct Layout {
    Document* doc;
    StyleEngine* se;
    FontSet* fs;
    LayoutHooks hooks;
    LBox* root;
    f32 vw, vh;
    Pages* pages;
    bool classic_sb;
    f32 sb_size;
    bool (*poll)(void* ud);
    void* poll_ud;
    u32 polls;
    bool stopped, all, tree_changed, laid_out, in_update, quirks, limited_quirks, has_counted,
        recount, restyled, moved, dirty, recommit, relinked, order_old, rebordered, first_lines,
        has_orth, has_breaks, has_page_breaks, rooms;
    u32 gen, font_gen;
    u8 update_no;
    int measuring;
    u32 shortcuts;
    u32 laid, asks;
    VEC(LBox*) order, oofs, sticky, tables;
    void* measured_table;
    VEC(LBox*) grafts;
    u32 newborn;
    u32 stride;
    VEC(LBox*) anchors;
    u32 tries_seen;
    bool anchors_known, anchored;
    ComputedStyle *lent, *lender;
    bool follows;
    VEC(LBox*) placed, kept;
    size_t nplaced;
    size_t news_at;
    VEC(LBox*) news;
    VEC(LBox*) stale;
    VEC(Node*) loose;

    struct FontEnt {
        u64 key;
        FontInfo fi;
        struct FontEnt* next;
    }* fonts[256];

    u32 nfonts;
    Arena font_mem;
    VEC(Merged) merged;
    Chains merged_at;
    size_t merged_live;

    struct RotEnt {
        ComputedStyle *base, *rot;
        u8 wm;
        u32 next;
    }* rot;

    size_t nrot, caprot;
    Chains rot_at;
    Arena tmp;
    u32 images_version;
    u32 version, tree_version;
    VEC(LBox*)
    turned;
};
#endif
