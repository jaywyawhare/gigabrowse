#include "internal.h"

enum { MAX_COLS = 10000, MAX_EDGES = 1 << 22 };

#define BIG 1e6f

typedef struct Want {
    f32 min, max, pct, edges;
    bool fixed;
} Want;

typedef struct Cell {
    LBox* b;
    u32 row, col, cspan, rspan;
    f32 w, h, base;
    Want want;
    bool cut, has_want;
} Cell;

typedef VEC(Cell*) Tall;

typedef struct Col {
    f32 min, max, fixmax, pct, raw_pct, more;
    bool fixed, used, hidden, sized;
    LBox* box;
    f32 x, w;
    bool w_changed;
} Col;

typedef struct Row {
    LBox* b;
    u32 cell0, ncells, sect;
    f32 h, base, desc, y, pct;
    f32 nat_h, nat_base, nat_pct;
    bool nat_fixed;
    bool fixed, hidden, spans;
    bool cut, dirty;
} Row;

typedef struct Sect {
    LBox* b;
    u32 row0, nrows;
    f32 h, pct;
    bool fixed, body, loose;
} Sect;

typedef struct Edge {
    const LBox* from;
    f32 w;
    u8 side, style;
    bool blocked;
} Edge;

typedef struct Table {
    Layout* L;
    LBox* b;
    Arena a;
    Cell* cells;
    u32 ncells;
    Col* cols;
    u32 ncols;
    Row* rows;
    u32 nrows;
    Sect* sects;
    u32 nsects;
    f32 sx, sy;
    bool fixed, rtl, collapse;
    Edge *v, *h;
    const Space* paged;
    const Sect *head, *foot;
    f32 head_h, foot_h;
    VEC(f32) heads, feet;
    bool cols_valid, rows_valid, placed_valid;
    bool has_wide, borders_dirty;
    f32 row_inner, row_table_h;
} Table;

/**
 * Parse colspan, rowspan or span, limited to lo..hi; 1 when it is missing or invalid.
 * @param b (const LBox*)
 * @param name (Atom)
 * @param lo (u32)
 * @param hi (u32)
 * @return (u32)
 */
static u32 span_attr(const LBox* b, Atom name, u32 lo, u32 hi) {
    if (!is_el(b->b.node) || b->b.pseudo || b->b.anonymous)
        return 1;
    const Element* e = (Element*)b->b.node;
    if (e->ns != NS_HTML)
        return 1;
    Str s    = el_get(e, name);
    size_t i = 0;
    while (i < s.n && ch_ws((u8)s.p[i]))
        i++;
    if (i < s.n && s.p[i] == '+')
        i++;
    if (i == s.n || !ch_digit(s.p[i]))
        return 1;
    u64 v = 0;
    for (; i < s.n && ch_digit(s.p[i]); i++)
        v = MIN(v * 10 + (u64)(s.p[i] - '0'), 1u << 20);
    if (v < lo)
        return 1;
    return (u32)MIN(v, hi);
}

/**
 * Return how many columns a column box stands for.
 * @param c (const LBox*)
 * @return (u32)
 */
static u32 col_span(const LBox* c) {
    return is_el(c->b.node) && (el_is(c->b.node, T_col) || el_is(c->b.node, T_colgroup))
               ? span_attr(c, A_span, 1, 1000)
               : 1;
}

typedef VEC(Sect) Sects;

/**
 * Add a section and count its rows.
 * @param t (Table*)
 * @param s (LBox*)
 * @param out (Sects*)
 * @return (void)
 */
static void add_sect(Table* t, LBox* s, Sects* out) {
    u32 n = 0;
    EACH_CHILD (r, s)
        if (r->b.kind == BOX_TABLE_ROW && !r->b.oof)
            n++;
    vec_push(out, (Sect){.b     = s,
                         .row0  = t->nrows,
                         .nrows = n,
                         .pct   = -1,
                         .body  = s->b.cs->display == DISP_TABLE_ROW_GROUP});
    t->nrows += n;
}

/**
 * Make the table at least n columns wide.
 * @param t (Table*)
 * @param n (u32)
 * @param cap (size_t*)
 * @return (void)
 */
static void need_cols(Table* t, u32 n, size_t* cap) {
    if (n <= t->ncols)
        return;
    if (n > *cap) {
        *cap    = MAX((size_t)n, *cap * 2);
        t->cols = xreallocarray(t->cols, *cap, sizeof *t->cols);
    }
    for (u32 i = t->ncols; i < n; i++)
        t->cols[i] = (Col){.pct = -1};
    t->ncols = n;
}

/**
 * Let a column box describe the next columns, from *at on.
 * @param t (Table*)
 * @param c (LBox*)
 * @param group (const LBox*)
 * @param at (u32*)
 * @param cap (size_t*)
 * @return (void)
 */
static void column(Table* t, LBox* c, const LBox* group, u32* at, size_t* cap) {
    u32 n = MIN(col_span(c), MAX_COLS - *at);
    need_cols(t, *at + n, cap);
    for (u32 i = 0; i < n; i++, ++*at) {
        t->cols[*at].box    = c;
        t->cols[*at].hidden = c->b.cs->visibility == VIS_COLLAPSE ||
                              (group && group->b.cs->visibility == VIS_COLLAPSE);
    }
}

/**
 * Build the model of a table: sections in order, rows, cells in their slots, columns.
 * @param t (Table*)
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void grid_open(Table* t, Layout* L, LBox* b) {
    *t         = (Table){.L = L, .b = b, .rtl = ly_rtl(b), .collapse = b->ls->border_collapse};
    Sects ss   = {0};
    LBox *head = NULL, *foot = NULL;
    size_t cap = 0;
    u32 at     = 0;
    u8 wk      = b->ls->width.kind;
    t->fixed   = b->ls->table_layout == 1 && wk != LEN_AUTO && wk != LEN_MAX_CONTENT;
    if (!t->collapse) {
        t->sx = b->ls->border_spacing_x;
        t->sy = b->ls->border_spacing_y;
    }
    EACH_CHILD (c, b) {
        if (c->b.oof)
            continue;
        if (c->b.kind == BOX_TABLE_COL) {
            bool kids = false;
            EACH_CHILD (k, c) {
                column(t, k, c, &at, &cap);
                kids = true;
            }
            if (!kids)
                column(t, c, NULL, &at, &cap);
        } else if (c->b.kind == BOX_TABLE_SECTION) {
            if (!head && c->b.cs->display == DISP_TABLE_HEADER_GROUP)
                head = c;
            if (!foot && c->b.cs->display == DISP_TABLE_FOOTER_GROUP)
                foot = c;
        }
    }
    if (head)
        add_sect(t, head, &ss);
    EACH_CHILD (c, b)
        if (c->b.kind == BOX_TABLE_SECTION && !c->b.oof && c != head && c != foot)
            add_sect(t, c, &ss);
    if (foot)
        add_sect(t, foot, &ss);
    t->sects        = ss.p;
    t->nsects       = (u32)ss.n;
    t->rows         = xcalloc(t->nrows + 1, sizeof *t->rows);
    VEC(Cell) cells = {0};
    VEC(u32) busy   = {0};
    VEC(u32) skip   = {0};
    for (u32 s = 0; s < t->nsects; s++) {
        Sect* g = &t->sects[s];
        u32 r = g->row0, end = g->row0 + g->nrows;
        EACH_CHILD (rb, g->b) {
            if (rb->b.kind != BOX_TABLE_ROW || rb->b.oof)
                continue;
            u32 c      = 0;
            t->rows[r] = (Row){.b      = rb,
                               .cell0  = (u32)cells.n,
                               .sect   = s,
                               .pct    = -1,
                               .hidden = rb->b.cs->visibility == VIS_COLLAPSE ||
                                         g->b->b.cs->visibility == VIS_COLLAPSE};
            EACH_CHILD (k, rb) {
                if (k->b.kind != BOX_TABLE_CELL || k->b.oof)
                    continue;
                while (c < busy.n && busy.p[c] > r)
                    c = skip.p[c];
                c      = MIN(c, MAX_COLS - 1);
                u32 cs = MIN(span_attr(k, A_colspan, 1, 1000), MAX_COLS - c),
                    rs = span_attr(k, A_rowspan, 0, 65534);
                rs     = rs == 0 ? end - r : MIN(rs, end - r);
                need_cols(t, c + cs, &cap);
                while (busy.n < c + cs) {
                    vec_push(&busy, 0);
                    vec_push(&skip, 0);
                }
                for (u32 i = c; i < c + cs; i++)
                    if (busy.p[i] < r + rs) {
                        busy.p[i] = r + rs;
                        skip.p[i] = c + cs;
                    }
                t->cols[c].used = true;
                t->has_wide |= cs > 1;
                if (rs > 1)
                    t->rows[r].spans = true;
                vec_push(&cells, (Cell){.b = k, .row = r, .col = c, .cspan = cs, .rspan = rs});
                c += cs;
            }
            t->rows[r].ncells = (u32)cells.n - t->rows[r].cell0;
            r++;
        }
    }
    vec_free(&busy);
    vec_free(&skip);
    t->cells  = cells.p;
    t->ncells = (u32)cells.n;
}

/**
 * Free the model of a table.
 * @param t (Table*)
 * @return (void)
 */
static void grid_close(Table* t) {
    free(t->cells);
    free(t->rows);
    free(t->cols);
    free(t->sects);
    free(t->v);
    free(t->h);
    arena_free(&t->a);
}

/**
 * Free the cached table model owned by a table box.
 * @param b (LBox*)
 * @return (void)
 */
void ly_table_free(LBox* b) {
    if (!b->priv)
        return;
    grid_close(b->priv);
    free(b->priv);
    b->priv = NULL;
}

/**
 * Drop the model and column widths that measuring a table left behind.
 * @param L (Layout*)
 * @return (void)
 */
void ly_table_forget(Layout* L) { L->measured_table = NULL; }

/**
 * ComputedStyle.border_s and border_c are not turned with the axes.
 * @param own (u8)
 * @param wm (u8)
 * @return (u8)
 */
static u8 phys_side(u8 own, u8 wm) {
    static const u8 rl[4] = {SIDE_RIGHT, SIDE_BOTTOM, SIDE_LEFT, SIDE_TOP},
                    lr[4] = {SIDE_LEFT, SIDE_BOTTOM, SIDE_RIGHT, SIDE_TOP},
                    up[4] = {SIDE_LEFT, SIDE_TOP, SIDE_RIGHT, SIDE_BOTTOM};
    return !wm ? own : wm == 1 ? rl[own] : wm == 3 ? up[own] : lr[own];
}

/**
 * Return how strong a border style is when collapsed borders of one width compete.
 * @param s (u8)
 * @return (int)
 */
static int style_rank(u8 s) {
    static const u8 rank[] = {[BS_NONE] = 0,   [BS_HIDDEN] = 0, [BS_INSET] = 1,  [BS_GROOVE] = 2,
                              [BS_OUTSET] = 3, [BS_RIDGE] = 4,  [BS_DOTTED] = 5, [BS_DASHED] = 6,
                              [BS_SOLID] = 7,  [BS_DOUBLE] = 8};
    return s < ARRAY_LEN(rank) ? rank[s] : 0;
}

/**
 * Tell whether collapsed border a wins over b by width, then style (CSS 2 17.6.2.1).
 * @param a (const Edge*)
 * @param b (const Edge*)
 * @return (bool)
 */
static bool stronger(const Edge* a, const Edge* b) {
    if (a->w != b->w)
        return a->w > b->w;
    return style_rank(a->style) > style_rank(b->style);
}

/**
 * Let one side of a box compete for a collapsed edge.
 * @param t (const Table*)
 * @param e (Edge*)
 * @param b (const LBox*)
 * @param own (u8)
 * @return (void)
 */
static void contend(const Table* t, Edge* e, const LBox* b, u8 own) {
    if (e->blocked || e->style == BS_HIDDEN)
        return;
    u8 side = phys_side(own, t->b->wm), style = b->b.cs->border_s[side];
    if (style == BS_NONE)
        return;
    Edge n = {.from  = b,
              .w     = style == BS_HIDDEN ? 0 : b->b.cs->border_w[side],
              .side  = side,
              .style = style};
    if (style == BS_HIDDEN || !e->from || stronger(&n, e))
        *e = n;
}

/**
 * Return the collapsed edge left of visual column i in a row.
 * @param t (const Table*)
 * @param row (u32)
 * @param i (u32)
 * @return (Edge*)
 */
static Edge* vedge(const Table* t, u32 row, u32 i) {
    return &t->v[(size_t)row * (t->ncols + 1) + i];
}

/**
 * Return the collapsed edge above a row in visual column i.
 * @param t (const Table*)
 * @param row (u32)
 * @param i (u32)
 * @return (Edge*)
 */
static Edge* hedge(const Table* t, u32 row, u32 i) { return &t->h[(size_t)row * t->ncols + i]; }

/**
 * Return the leftmost visual column of a span of columns.
 * @param t (const Table*)
 * @param col (u32)
 * @param span (u32)
 * @return (u32)
 */
static u32 visual(const Table* t, u32 col, u32 span) {
    return t->rtl ? t->ncols - col - span : col;
}

/**
 * Let a box compete for all edges around its rows and visual columns.
 * @param t (const Table*)
 * @param b (const LBox*)
 * @param r0 (u32)
 * @param r1 (u32)
 * @param c0 (u32)
 * @param c1 (u32)
 * @return (void)
 */
static void contend_rect(const Table* t, const LBox* b, u32 r0, u32 r1, u32 c0, u32 c1) {
    for (u32 i = c0; i < c1; i++) {
        contend(t, hedge(t, r0, i), b, SIDE_TOP);
        contend(t, hedge(t, r1, i), b, SIDE_BOTTOM);
    }
    for (u32 r = r0; r < r1; r++) {
        contend(t, vedge(t, r, c0), b, SIDE_LEFT);
        contend(t, vedge(t, r, c1), b, SIDE_RIGHT);
    }
}

/**
 * Find the winner of every collapsed edge; false when there are none, or too many.
 * @param t (Table*)
 * @return (bool)
 */
static bool resolve_borders(Table* t) {
    if (!t->collapse || !t->nrows || !t->ncols || (u64)(t->nrows + 1) * (t->ncols + 1) > MAX_EDGES)
        return false;
    t->v = xcalloc((size_t)t->nrows * (t->ncols + 1), sizeof *t->v);
    t->h = xcalloc((size_t)(t->nrows + 1) * t->ncols, sizeof *t->h);
    for (u32 k = 0; k < t->ncells; k++) {
        const Cell* c = &t->cells[k];
        u32 x = visual(t, c->col, c->cspan), xe = x + c->cspan, ye = c->row + c->rspan;
        if (c->cspan > 1)
            for (u32 r = c->row; r < ye; r++)
                for (u32 i = x + 1; i < xe; i++)
                    vedge(t, r, i)->blocked = true;
        if (c->rspan > 1)
            for (u32 r = c->row + 1; r < ye; r++)
                for (u32 i = x; i < xe; i++)
                    hedge(t, r, i)->blocked = true;
    }
    for (u32 k = 0; k < t->ncells; k++) {
        const Cell* c = &t->cells[k];
        u32 x         = visual(t, c->col, c->cspan);
        contend_rect(t, c->b, c->row, c->row + c->rspan, x, x + c->cspan);
    }
    for (u32 r = 0; r < t->nrows; r++)
        contend_rect(t, t->rows[r].b, r, r + 1, 0, t->ncols);
    for (u32 s = 0; s < t->nsects; s++)
        if (t->sects[s].nrows)
            contend_rect(t, t->sects[s].b, t->sects[s].row0, t->sects[s].row0 + t->sects[s].nrows,
                         0, t->ncols);
    for (u32 i = 0; i < t->ncols; i++)
        if (t->cols[i].box) {
            u32 x = visual(t, i, 1);
            contend_rect(t, t->cols[i].box, 0, t->nrows, x, x + 1);
        }
    for (u32 i = 0; i < t->ncols; i++) {
        const LBox* g = t->cols[i].box ? ly_parent(t->cols[i].box) : NULL;
        if (!g || g->b.kind != BOX_TABLE_COL)
            continue;
        u32 j = i;
        while (j + 1 < t->ncols && t->cols[j + 1].box && ly_parent(t->cols[j + 1].box) == g)
            j++;
        u32 x = visual(t, i, j - i + 1);
        contend_rect(t, g, 0, t->nrows, x, x + j - i + 1);
        i = j;
    }
    contend_rect(t, t->b, 0, t->nrows, 0, t->ncols);
    return true;
}

/**
 * Give a box its collapsed borders and mark it for layout when they changed.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param e (Edges)
 * @return (void)
 */
static void take_collapsed(Layout* L, LBox* b, Edges e) {
    if (b->has_collapsed && !memcmp(&b->collapsed, &e, sizeof e))
        return;
    b->collapsed     = e;
    b->has_collapsed = true;
    ly_dirty(L, b);
}

/**
 * Take the collapsed borders away from a box.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void drop_collapsed(Layout* L, LBox* b) {
    if (b->has_collapsed) {
        b->has_collapsed = false;
        ly_dirty(L, b);
    }
}

/**
 * Half of the widest collapsed border on every side: what cells and the table have as their
 * borders. Before anything is laid out, because the table's own edges are asked for first.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void collapse_table(Layout* L, LBox* b) {
    Table t;
    if (b->priv)
        ((Table*)b->priv)->borders_dirty = true;
    if (!b->ls->border_collapse) {
        if (!b->has_collapsed)
            return;
        drop_collapsed(L, b);
        EACH_CHILD (s, b)
            EACH_CHILD (r, s)
                EACH_CHILD (c, r)
                    drop_collapsed(L, c);
        return;
    }
    grid_open(&t, L, b);
    Edges all = {0};
    bool ok   = resolve_borders(&t);
    if (!ok && t.collapse && !t.nrows) {
        const f32* w = b->ls->border_w;
        all          = (Edges){w[0] / 2, w[1] / 2, w[2] / 2, w[3] / 2};
    }
    for (u32 k = 0; k < t.ncells; k++) {
        const Cell* c = &t.cells[k];
        Edges e       = {0};
        if (ok) {
            u32 x = visual(&t, c->col, c->cspan), xe = x + c->cspan, ye = c->row + c->rspan;
            for (u32 i = x; i < xe; i++) {
                e.t = MAX(e.t, hedge(&t, c->row, i)->w);
                e.b = MAX(e.b, hedge(&t, ye, i)->w);
            }
            for (u32 r = c->row; r < ye; r++) {
                e.l = MAX(e.l, vedge(&t, r, x)->w);
                e.r = MAX(e.r, vedge(&t, r, xe)->w);
            }
        }
        e.t /= 2;
        e.r /= 2;
        e.b /= 2;
        e.l /= 2;
        take_collapsed(L, c->b, e);
    }
    if (ok) {
        for (u32 i = 0; i < t.ncols; i++) {
            all.t = MAX(all.t, hedge(&t, 0, i)->w / 2);
            all.b = MAX(all.b, hedge(&t, t.nrows, i)->w / 2);
        }
        for (u32 r = 0; r < t.nrows; r++) {
            all.l = MAX(all.l, vedge(&t, r, 0)->w / 2);
            all.r = MAX(all.r, vedge(&t, r, t.ncols)->w / 2);
        }
    }
    take_collapsed(L, b, all);
    grid_close(&t);
}

/**
 * Update the collapsed borders of all tables that will be laid out.
 * @param L (Layout*)
 * @return (void)
 */
void ly_tables(Layout* L) {
    for (size_t i = 0; L->rebordered && i < L->tables.n; i++) {
        LBox* b = L->tables.p[i];
        if ((b->b.needs_layout || b->b.child_needs_layout || !b->valid))
            collapse_table(L, b);
    }
    L->rebordered = false;
}

/**
 * Return the border box height that a height property of a cell asks for, 0 when none.
 * @param t (const Table*)
 * @param c (const LBox*)
 * @param v (Len)
 * @return (f32)
 */
static f32 px_height(const Table* t, const LBox* c, Len v) {
    f32 e = c->orth ? ly_edge_w(c) : ly_edge_h(c);
    if (v.kind != LEN_PX)
        return 0;
    if (t->L->quirks && is_el(c->b.node) && (el_is(c->b.node, T_td) || el_is(c->b.node, T_th)))
        return MAX(v.v, e);
    return c->b.cs->box_sizing == 1 ? MAX(v.v, e) : MAX(v.v, 0) + e;
}

/**
 * Return the content height a cell sets itself, or INDEF, and keep it for its content.
 * @param t (const Table*)
 * @param c (LBox*)
 * @return (f32)
 */
static f32 own_height(const Table* t, LBox* c) {
    return c->cell_h = c->ps->height.kind == LEN_PX && !c->orth
                           ? MAX(0, px_height(t, c, c->ps->height) - ly_edge_h(c) - ly_sb_h(c))
                           : INDEF;
}

/**
 * Forget the sizes of the boxes in a cell that go by its height as such, and of those on the way.
 * @param b (LBox*)
 * @return (bool) there are any
 */
static bool drop_by_height(LBox* b) {
    bool any = b->b.is_replaced || (b->b.kind != BOX_TABLE_CELL && ly_is_scroller(b));
    if (!any && (b->b.kind == BOX_INLINE || b->b.kind == BOX_TABLE_CELL ||
                 (b->b.kind == BOX_BLOCK && b->b.anonymous)))
        EACH_CHILD (c, b)
            any |= !c->b.oof && drop_by_height(c);
    if (!any)
        return false;
    b->valid = false;
    for (int i = 0; i < b->nmeasured; i++) {
        b->measured[i].intact = false;
        b->measured[i].past   = true;
    }
    return true;
}

/**
 * Prepare a cell for being measured for the height of its row.
 * @param t (const Table*)
 * @param c (LBox*)
 * @param table_h (f32)
 * @return (void)
 */
static void begin_trial(const Table* t, LBox* c, f32 table_h) {
    const f32 own = own_height(t, c), basis = is_def(own) ? own : is_def(table_h) ? 0 : INDEF;
    c->cell_trial = is_def(basis);
    if (basis != c->cell_saw)
        drop_by_height(c);
    c->cell_saw = basis;
}

/**
 * Turn a width property of a cell into a border box width, by box-sizing.
 * @param c (const LBox*)
 * @param v (f32)
 * @param e (f32)
 * @return (f32)
 */
static f32 boxed(const LBox* c, f32 v, f32 e) {
    return c->b.cs->box_sizing == 1 ? MAX(v, e) : MAX(v, 0) + e;
}

/**
 * The percentage in a width, or -1.
 * @param v (Len)
 * @return (f32)
 */
static f32 percent_of(Len v) {
    return (v.kind == LEN_PCT || (v.kind == LEN_CALC && !v.calc && v.v == 0)) && v.pct > 0 ? v.pct
                                                                                           : -1;
}

/**
 * Tell whether a cell has the nowrap attribute in quirks mode.
 * @param L (const Layout*)
 * @param c (const LBox*)
 * @return (bool)
 */
static bool nowrap_quirk(const Layout* L, const LBox* c) {
    return L->quirks && is_el(c->b.node) && !c->b.pseudo && ATOM("nowrap") &&
           el_has((Element*)c->b.node, ATOM("nowrap"));
}

/**
 * Return the widths a cell asks for; without measure its content is left out.
 * @param t (Table*)
 * @param c (LBox*)
 * @param measure (bool)
 * @return (Want)
 */
static Want want_of(Table* t, LBox* c, bool measure) {
    Want w                 = {.pct = -1};
    const ComputedStyle* s = c->ps;
    f32 e;
    if (c->orth) {
        MinMax m = measure ? ly_contrib(t->L, c, INDEF) : (MinMax){0, 0};
        ly_edges(t->L, c, 0);
        e     = ly_edge_h(c);
        w.min = m.min;
        w.max = m.max;
    } else {
        ly_edges(t->L, c, 0);
        e        = ly_edge_w(c) + c->sb.l + c->sb.r;
        MinMax m = measure ? ly_minmax(t->L, c, own_height(t, c)) : (MinMax){0, 0};
        w.min    = m.min + e;
        w.max    = m.max + e;
    }
    w.edges = e;
    w.pct   = percent_of(s->width);
    if (s->width.kind == LEN_PX) {
        w.fixed = true;
        f32 px  = boxed(c, s->width.v, e);
        if (nowrap_quirk(t->L, c))
            w.min = MAX(w.min, px);
        w.max = MAX(w.min, px);
        if (t->fixed)
            w.min = px;
    }
    if (s->max_w.kind == LEN_PX)
        w.max = MIN(w.max, boxed(c, s->max_w.v, e));
    else if (s->max_w.kind == LEN_PCT && w.pct >= 0)
        w.pct = MIN(w.pct, s->max_w.pct);
    if (s->min_w.kind == LEN_PX)
        w.min = MAX(w.min, boxed(c, s->min_w.v, e));
    w.max = MAX(w.max, w.min);
    return w;
}

/**
 * Tell whether a column holds nothing of its own, so that it adds no spacing.
 * @param t (const Table*)
 * @param c (const Col*)
 * @return (bool)
 */
static bool merged(const Table* t, const Col* c) { return !t->fixed && !c->used && !c->sized; }

/**
 * Hand out `target` over the columns [from, to) (css-tables 3.9.3.2, 3.9.4); grow_fixed lets fixed
 * columns grow when nothing else can.
 * @param t (const Table*)
 * @param from (u32)
 * @param to (u32)
 * @param target (f32)
 * @param grow_fixed (bool)
 * @param out (f32*)
 * @return (void)
 */
static void share(const Table* t, u32 from, u32 to, f32 target, bool grow_fixed, f32* out) {
    f32 g[4] = {0}, fixed = 0, autos = 0, pct = 0, extra;
    u32 nauto = 0, nfixed = 0, n = 0;
    for (u32 i = from; i < to; i++) {
        const Col* c  = &t->cols[i];
        out[i - from] = 0;
        if (merged(t, c))
            continue;
        n++;
        g[0] += c->min;
        if (c->pct >= 0) {
            f32 p = MAX(c->min, c->pct * target / 100);
            g[1] += p;
            g[2] += p;
            g[3] += p;
            pct += c->pct;
        } else if (c->fixed) {
            g[1] += c->min;
            g[2] += c->max;
            g[3] += c->max;
            fixed += c->max;
            nfixed++;
        } else {
            g[1] += c->min;
            g[2] += c->min;
            g[3] += c->max;
            autos += c->max;
            nauto++;
        }
    }
    int k = 0;
    while (k < 4 && g[k] < target)
        k++;
    extra = k == 0 ? 0 : k < 4 ? (target - g[k - 1]) / (g[k] - g[k - 1]) : target - g[3];
    for (u32 i = from; i < to; i++) {
        const Col* c = &t->cols[i];
        if (merged(t, c))
            continue;
        f32 lo = c->min, w = lo;
        if (c->pct >= 0) {
            f32 p = MAX(lo, c->pct * target / 100);
            w     = k == 0 ? lo : k == 1 ? lo + (p - lo) * extra : p;
        } else if (c->fixed)
            w = k <= 1 ? lo : k == 2 ? lo + (c->max - lo) * extra : c->max;
        else
            w = k <= 2 ? lo : k == 3 ? lo + (c->max - lo) * extra : c->max;
        if (k == 4) {
            if (nauto) {
                if (c->pct < 0 && !c->fixed)
                    w += autos > 0 ? extra * c->max / autos : extra / (f32)nauto;
            } else if (nfixed && (grow_fixed || pct <= 0)) {
                if (!grow_fixed) {
                } else if (c->pct < 0)
                    w += fixed > 0 ? extra * c->max / fixed : extra / (f32)nfixed;
            } else if (pct <= 0)
                w += extra / (f32)n;
            else if (c->pct >= 0)
                w += extra * c->pct / pct;
        }
        out[i - from] = w;
    }
}

/**
 * Order cells by colspan, then column, for qsort().
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_span(const void* a, const void* b) {
    const Cell *x = *(Cell* const*)a, *y = *(Cell* const*)b;
    return x->cspan != y->cspan ? (x->cspan < y->cspan ? -1 : 1)
           : x->col != y->col   ? (x->col < y->col ? -1 : 1)
           : x < y              ? -1
                                : x > y;
}

/**
 * Return the number of spacings between the columns from..to.
 * @param t (const Table*)
 * @param from (u32)
 * @param to (u32)
 * @return (u32)
 */
static u32 gaps(const Table* t, u32 from, u32 to) {
    u32 n = 0;
    for (u32 i = from; i < to; i++)
        n += !merged(t, &t->cols[i]);
    return n ? n - 1 : 0;
}

/**
 * Distribute the widths of a spanning cell over its columns; tmp has room for cspan floats.
 * @param t (Table*)
 * @param c (const Cell*)
 * @param w (Want)
 * @param tmp (f32*)
 * @return (void)
 */
static void span_auto(Table* t, const Cell* c, Want w, f32* tmp) {
    Col* q = t->cols;
    u32 a = c->col, b = c->col + c->cspan;
    f32 gap = t->sx * (f32)gaps(t, a, b), lo = MAX(0, w.min - gap), hi = MAX(0, w.max - gap);
    if (w.pct >= 0) {
        f32 have = 0, rest = 0;
        u32 n = 0;
        for (u32 i = a; i < b; i++)
            if (!merged(t, &q[i])) {
                if (q[i].pct >= 0)
                    have += q[i].pct;
                else {
                    n++;
                    rest += q[i].max;
                }
            }
        f32 more = w.pct - have;
        if (more > 0 && n)
            for (u32 i = a; i < b; i++)
                if (!merged(t, &q[i]) && q[i].pct < 0)
                    q[i].pct = rest > 0 ? more * q[i].max / rest : more / (f32)n;
    }
    share(t, a, b, lo, true, tmp);
    for (u32 i = a; i < b; i++)
        q[i].min = MAX(q[i].min, tmp[i - a]);
    for (u32 i = a; i < b; i++)
        q[i].max = MAX(q[i].max, q[i].min);
    share(t, a, b, hi, w.fixed, tmp);
    for (u32 i = a; i < b; i++)
        q[i].max = MAX(q[i].max, tmp[i - a]);
}

/**
 * Divide the width of a first-row cell among its columns in fixed layout.
 * @param t (Table*)
 * @param c (const Cell*)
 * @param w (Want)
 * @return (void)
 */
static void span_fixed(Table* t, const Cell* c, Want w) {
    Col* q   = t->cols;
    f32 each = MAX(0, w.max - t->sx * (f32)(c->cspan - 1)) / (f32)c->cspan;
    for (u32 i = c->col; i < c->col + c->cspan; i++) {
        if (q[i].pct >= 0 || q[i].fixed)
            continue;
        if (w.pct >= 0)
            q[i].pct = w.pct / (f32)c->cspan;
        else if (w.fixed) {
            q[i].min = q[i].max = each;
            q[i].fixed          = true;
        }
    }
}

/**
 * Read the widths that <col> elements give the columns.
 * @param t (Table*)
 * @return (void)
 */
static void read_cols(Table* t) {
    Col* q = t->cols;
    for (u32 i = 0; i < t->ncols; i++) {
        const LBox *b = q[i].box, *g = b ? ly_parent(b) : NULL;
        if (!b)
            continue;
        const ComputedStyle* s = b->ls;
        if (s->width.kind == LEN_AUTO && g && g->b.kind == BOX_TABLE_COL)
            s = g->ls;
        if (percent_of(s->width) > 0) {
            q[i].pct   = percent_of(s->width);
            q[i].sized = true;
        } else if (s->width.kind == LEN_PX && (s->width.v > 0 || t->fixed)) {
            f32 v = s->width.v;
            if (s->max_w.kind == LEN_PX)
                v = MIN(v, s->max_w.v);
            q[i].fixmax = v;
            q[i].fixed = q[i].sized = true;
            if (t->fixed)
                q[i].min = v;
        }
        if (s->min_w.kind == LEN_PX && s->min_w.v > 0) {
            q[i].min    = MAX(q[i].min, s->min_w.v);
            q[i].fixmax = MAX(q[i].fixmax, q[i].min);
            q[i].sized  = true;
        }
        q[i].max = MAX(q[i].fixmax, q[i].min);
    }
}

/**
 * Take the column widths from the cells of the first row that has any (17.5.2.1).
 * @param t (Table*)
 * @return (void)
 */
static void fixed_columns(Table* t) {
    Col* q = t->cols;
    u32 n  = t->nrows ? t->rows[0].ncells : 0;
    for (u32 r = 0; r < t->nrows && !n; r++)
        n = t->rows[r].ncells;
    for (u32 k = 0; k < n; k++) {
        const Cell* c = &t->cells[k];
        const Want w  = want_of(t, c->b, false);
        if (w.pct >= 0 && c->cspan == 1 && q[c->col].pct < 0 && !q[c->col].fixed &&
            c->b->b.cs->box_sizing != 1)
            q[c->col].more = w.edges;
        span_fixed(t, c, w);
    }
}

/**
 * Reset the computed width fields of all columns while keeping structural info.
 * @param t (Table*)
 * @return (void)
 */
static void reset_cols(Table* t) {
    for (u32 i = 0; i < t->ncols; i++) {
        Col* o    = &t->cols[i];
        o->min    = 0;
        o->max    = 0;
        o->fixmax = 0;
        o->more   = 0;
        o->pct    = -1;
        o->raw_pct = -1;
        o->fixed  = false;
        o->sized  = false;
    }
}

/**
 * Collect the column widths from all cells, those that span several columns last (17.5.2.2).
 * @param t (Table*)
 * @param use_cached (bool)
 * @return (void)
 */
static void auto_columns(Table* t, bool use_cached) {
    Col* q          = t->cols;
    VEC(Cell*) wide = {0};
    for (u32 k = 0; k < t->ncells; k++) {
        Cell* c = &t->cells[k];
        if (c->cspan > 1) {
            vec_push(&wide, c);
            continue;
        }
        Want w;
        if (use_cached && c->has_want)
            w = c->want;
        else {
            w           = want_of(t, c->b, true);
            c->want     = w;
            c->has_want = true;
        }
        Col* o = &q[c->col];
        o->min = MAX(o->min, w.min);
        if (w.fixed) {
            o->fixed  = true;
            o->fixmax = MAX(o->fixmax, w.max);
        } else
            o->max = MAX(o->max, w.max);
        if (w.pct >= 0)
            o->pct = MAX(o->pct, w.pct);
    }
    for (u32 i = 0; i < t->ncols; i++) {
        q[i].max     = MAX(q[i].fixed ? q[i].fixmax : q[i].max, q[i].min);
        q[i].raw_pct = q[i].pct;
    }
    if (wide.n) {
        qsort(wide.p, wide.n, sizeof *wide.p, by_span);
        f32* tmp = xcalloc(vec_last(&wide)->cspan, sizeof *tmp);
        for (size_t k = 0; k < wide.n; k++) {
            Cell* c = wide.p[k];
            Want w;
            if (use_cached && c->has_want)
                w = c->want;
            else {
                w           = want_of(t, c->b, true);
                c->want     = w;
                c->has_want = true;
            }
            span_auto(t, c, w, tmp);
        }
        free(tmp);
        for (u32 i = 0; i < t->ncols; i++)
            q[i].raw_pct = q[i].pct;
    }
    vec_free(&wide);
}

/**
 * Cap column percentage widths so their sum does not exceed 100 in auto layout.
 * @param t (Table*)
 * @return (void)
 */
static void cap_col_pcts(Table* t) {
    Col* q   = t->cols;
    f32 left = t->fixed ? INFINITY : 100;
    for (u32 i = 0; i < t->ncols; i++) {
        if (q[i].raw_pct >= 0) {
            q[i].pct = MIN(q[i].raw_pct, left);
            left -= q[i].pct;
            if (q[i].pct <= 0)
                q[i].sized = false;
        } else
            q[i].pct = -1;
    }
}

/**
 * Find the min, max and percentage width of every column, by table-layout.
 * @param t (Table*)
 * @param use_cached (bool)
 * @return (void)
 */
static void column_sizes(Table* t, bool use_cached) {
    reset_cols(t);
    read_cols(t);
    if (t->fixed) {
        fixed_columns(t);
        for (u32 i = 0; i < t->ncols; i++)
            t->cols[i].raw_pct = t->cols[i].pct;
    } else
        auto_columns(t, use_cached);
    cap_col_pcts(t);
}

/**
 * Remember a dirty cell index, growing the list as needed.
 * @param dirty_p (u32**)
 * @param dirty_n (size_t*)
 * @param dirty_cap (size_t*)
 * @param k (u32)
 * @return (void)
 */
static void note_dirty(u32** dirty_p, size_t* dirty_n, size_t* dirty_cap, u32 k) {
    if (*dirty_n == *dirty_cap) {
        *dirty_cap = *dirty_cap ? *dirty_cap * 2 : 16;
        *dirty_p   = xreallocarray(*dirty_p, *dirty_cap, sizeof **dirty_p);
    }
    (*dirty_p)[(*dirty_n)++] = k;
}

/**
 * Tell whether cached columns still match the column boxes of a table.
 * @param t (const Table*)
 * @param L (const Layout*)
 * @param b (LBox*)
 * @return (bool)
 */
static bool same_cols(const Table* t, const Layout* L, LBox* b) {
    u32 at = 0;
    EACH_CHILD (c, b) {
        if (c->b.oof || c->b.kind != BOX_TABLE_COL)
            continue;
        bool kids = false;
        EACH_CHILD (k, c) {
            u32 n = MIN(col_span(k), MAX_COLS - at);
            bool hidden =
                k->b.cs->visibility == VIS_COLLAPSE || c->b.cs->visibility == VIS_COLLAPSE;
            if (k->remade == L->update_no)
                return false;
            for (u32 i = 0; i < n; i++, at++)
                if (at >= t->ncols || t->cols[at].box != k || t->cols[at].hidden != hidden)
                    return false;
            kids = true;
        }
        if (kids)
            continue;
        u32 n       = MIN(col_span(c), MAX_COLS - at);
        bool hidden = c->b.cs->visibility == VIS_COLLAPSE;
        if (c->remade == L->update_no)
            return false;
        for (u32 i = 0; i < n; i++, at++)
            if (at >= t->ncols || t->cols[at].box != c || t->cols[at].hidden != hidden)
                return false;
    }
    if (at > t->ncols)
        return false;
    for (u32 i = at; i < t->ncols; i++)
        if (t->cols[i].box)
            return false;
    return true;
}

/**
 * Tell whether cached sections still match the table, in paint order.
 * @param t (const Table*)
 * @param L (const Layout*)
 * @param b (LBox*)
 * @return (bool)
 */
static bool same_sects(const Table* t, const Layout* L, LBox* b) {
    LBox *head = NULL, *foot = NULL;
    u32 s = 0;
    EACH_CHILD (c, b) {
        if (c->b.oof || c->b.kind != BOX_TABLE_SECTION)
            continue;
        if (!head && c->b.cs->display == DISP_TABLE_HEADER_GROUP)
            head = c;
        if (!foot && c->b.cs->display == DISP_TABLE_FOOTER_GROUP)
            foot = c;
    }
    if (head) {
        if (s >= t->nsects || t->sects[s].b != head || head->remade == L->update_no)
            return false;
        s++;
    }
    EACH_CHILD (c, b)
        if (c->b.kind == BOX_TABLE_SECTION && !c->b.oof && c != head && c != foot) {
            if (s >= t->nsects || t->sects[s].b != c || c->remade == L->update_no)
                return false;
            s++;
        }
    if (foot) {
        if (s >= t->nsects || t->sects[s].b != foot || foot->remade == L->update_no)
            return false;
        s++;
    }
    return s == t->nsects;
}

/**
 * Tell whether cached rows and cells still match one section.
 * @param t (const Table*)
 * @param L (const Layout*)
 * @param s (u32)
 * @param nr (u32*)
 * @param nk (u32*)
 * @return (bool)
 */
static bool same_rows(const Table* t, const Layout* L, u32 s, u32* nr, u32* nk) {
    LBox* g = t->sects[s].b;
    u32 n   = 0;
    EACH_CHILD (rb, g) {
        if (rb->b.kind != BOX_TABLE_ROW || rb->b.oof)
            continue;
        if (*nr >= t->nrows || t->rows[*nr].b != rb || rb->remade == L->update_no)
            return false;
        bool hidden = rb->b.cs->visibility == VIS_COLLAPSE || g->b.cs->visibility == VIS_COLLAPSE;
        if (t->rows[*nr].hidden != hidden || t->rows[*nr].sect != s)
            return false;
        u32 ncells = 0;
        EACH_CHILD (k, rb) {
            if (k->b.kind != BOX_TABLE_CELL || k->b.oof)
                continue;
            if (*nk >= t->ncells || t->cells[*nk].b != k || k->remade == L->update_no)
                return false;
            u32 ncs = MIN(span_attr(k, A_colspan, 1, 1000), MAX_COLS - t->cells[*nk].col);
            u32 nrs = span_attr(k, A_rowspan, 0, 65534);
            u32 end = t->sects[s].row0 + t->sects[s].nrows;
            nrs     = nrs == 0 ? end - *nr : MIN(nrs, end - *nr);
            if (ncs != t->cells[*nk].cspan || nrs != t->cells[*nk].rspan ||
                t->cells[*nk].row != *nr)
                return false;
            (*nk)++;
            ncells++;
        }
        if (ncells != t->rows[*nr].ncells)
            return false;
        (*nr)++;
        n++;
    }
    return n == t->sects[s].nrows;
}

/**
 * Tell whether the cached grid still names the same boxes, spans and collapsed rows or columns.
 * @param t (const Table*)
 * @param L (const Layout*)
 * @param b (LBox*)
 * @return (bool)
 */
static bool same_grid(const Table* t, const Layout* L, LBox* b) {
    u32 nr = 0, nk = 0;
    if (!same_cols(t, L, b) || !same_sects(t, L, b))
        return false;
    for (u32 s = 0; s < t->nsects; s++)
        if (!same_rows(t, L, s, &nr, &nk))
            return false;
    return nr == t->nrows && nk == t->ncells;
}

/**
 * Mark dirty cells of a reused grid; false when a section, row or column box itself changed.
 * @param t (Table*)
 * @param dirty_p (u32**)
 * @param dirty_n (size_t*)
 * @param dirty_cap (size_t*)
 * @return (bool)
 */
static bool collect_dirty(Table* t, u32** dirty_p, size_t* dirty_n, size_t* dirty_cap) {
    for (u32 r = 0; r < t->nrows; r++)
        t->rows[r].dirty = false;
    for (u32 s = 0; s < t->nsects; s++) {
        Sect* g = &t->sects[s];
        if (!g->b->b.needs_layout && !g->b->b.child_needs_layout)
            continue;
        if (g->b->b.needs_layout)
            return false;
        u32 end = g->row0 + g->nrows;
        for (u32 r = g->row0; r < end; r++) {
            Row* q = &t->rows[r];
            if (!q->b->b.needs_layout && !q->b->b.child_needs_layout)
                continue;
            if (q->b->b.needs_layout)
                return false;
            for (u32 k = q->cell0; k < q->cell0 + q->ncells; k++) {
                LBox* o = t->cells[k].b;
                if (!o->b.needs_layout && !o->b.child_needs_layout && o->valid && o->mm_valid)
                    continue;
                q->dirty = true;
                note_dirty(dirty_p, dirty_n, dirty_cap, k);
            }
        }
    }
    return true;
}

/**
 * Tell whether the table box still has the same layout, direction and spacing as the cache.
 * @param t (const Table*)
 * @param b (LBox*)
 * @return (bool)
 */
static bool same_table_style(const Table* t, LBox* b) {
    u8 wk      = b->ls->width.kind;
    bool fixed = b->ls->table_layout == 1 && wk != LEN_AUTO && wk != LEN_MAX_CONTENT;
    f32 sx     = b->ls->border_collapse ? 0 : b->ls->border_spacing_x;
    f32 sy     = b->ls->border_collapse ? 0 : b->ls->border_spacing_y;
    if (t->fixed != fixed || t->rtl != ly_rtl(b) || t->collapse != b->ls->border_collapse ||
        t->sx != sx || t->sy != sy)
        return false;
    EACH_CHILD (c, b)
        if (!c->b.oof && c->b.kind == BOX_TABLE_COL &&
            (c->b.needs_layout || c->b.child_needs_layout))
            return false;
    return true;
}

/**
 * Check whether the cached table grid still matches the box tree and collect dirty cell indices.
 * @param t (Table*)
 * @param L (const Layout*)
 * @param b (LBox*)
 * @param dirty_p (u32**)
 * @param dirty_n (size_t*)
 * @param dirty_cap (size_t*)
 * @return (bool)
 */
static bool can_reuse_grid(Table* t, const Layout* L, LBox* b, u32** dirty_p, size_t* dirty_n,
                           size_t* dirty_cap) {
    if (!t || b->b.needs_layout || !same_table_style(t, b) || !same_grid(t, L, b))
        return false;
    return collect_dirty(t, dirty_p, dirty_n, dirty_cap);
}

/**
 * Return the up-to-date cached Table for b, rebuilding only when structure changed.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param dirty_p (u32**)
 * @param dirty_n (size_t*)
 * @param full (bool*)
 * @return (Table*)
 */
static Table* table_sync(Layout* L, LBox* b, u32** dirty_p, size_t* dirty_n, bool* full) {
    *dirty_p       = NULL;
    *dirty_n       = 0;
    size_t cap     = 0;
    Table* t       = b->priv;
    if (can_reuse_grid(t, L, b, dirty_p, dirty_n, &cap)) {
        t->L  = L;
        *full = false;
        return t;
    }
    free(*dirty_p);
    *dirty_p = NULL;
    *dirty_n = 0;
    ly_table_free(b);
    t = xcalloc(1, sizeof *t);
    grid_open(t, L, b);
    t->borders_dirty = true;
    b->priv          = t;
    *full            = true;
    return t;
}

/**
 * Raise a column from one dirty auto-layout cell, or ask for a full rescan.
 * @param t (Table*)
 * @param k (u32)
 * @param rescan (bool*)
 * @param changed (bool*)
 * @return (void)
 */
static void grow_auto_col(Table* t, u32 k, bool* rescan, bool* changed) {
    Cell* c  = &t->cells[k];
    Want old = c->want;
    bool had = c->has_want;
    Want nw  = want_of(t, c->b, true);
    c->want     = nw;
    c->has_want = true;
    if (c->cspan > 1 || !had || old.fixed != nw.fixed) {
        *rescan = true;
        return;
    }
    Col* o = &t->cols[c->col];
    if ((old.min >= o->min && nw.min < old.min) ||
        (old.fixed && old.max >= o->fixmax && nw.max < old.max) ||
        (!old.fixed && old.max >= o->max && nw.max < old.max) ||
        (old.pct >= 0 && old.pct >= o->raw_pct && nw.pct < old.pct)) {
        *rescan = true;
        return;
    }
    if (nw.min > o->min) {
        o->min   = nw.min;
        *changed = true;
    }
    if (nw.fixed) {
        if (!o->fixed || nw.max > o->fixmax) {
            o->fixed  = true;
            o->fixmax = MAX(o->fixmax, nw.max);
            *changed  = true;
        }
    } else if (nw.max > o->max) {
        o->max   = nw.max;
        *changed = true;
    }
    if (nw.pct >= 0 && nw.pct > o->raw_pct) {
        o->raw_pct = nw.pct;
        *changed   = true;
    }
    f32 nmax = MAX(o->fixed ? o->fixmax : o->max, o->min);
    if (nmax != o->max) {
        o->max   = nmax;
        *changed = true;
    }
}

/**
 * Bring the column width model up to date, incrementally when only a few cells changed.
 * @param t (Table*)
 * @param dirty (const u32*)
 * @param ndirty (size_t)
 * @param full (bool)
 * @return (void)
 */
static void sync_columns(Table* t, const u32* dirty, size_t ndirty, bool full) {
    if (full || !t->cols_valid) {
        column_sizes(t, false);
        t->cols_valid = true;
        return;
    }
    if (!ndirty)
        return;
    if (t->fixed) {
        u32 n = 0;
        for (u32 r = 0; r < t->nrows && !n; r++)
            n = t->rows[r].ncells;
        bool hit = false;
        for (size_t i = 0; i < ndirty && !hit; i++)
            hit = dirty[i] < n;
        if (hit)
            column_sizes(t, false);
        return;
    }
    bool rescan = false, changed = false;
    for (size_t i = 0; i < ndirty; i++)
        grow_auto_col(t, dirty[i], &rescan, &changed);
    if (rescan || (t->has_wide && changed))
        column_sizes(t, true);
    else if (changed)
        cap_col_pcts(t);
}

/**
 * Return the sum of all border spacing in a row.
 * @param t (const Table*)
 * @return (f32)
 */
static f32 spacing_w(const Table* t) {
    u32 n = 0;
    for (u32 i = 0; i < t->ncols; i++)
        n += !merged(t, &t->cols[i]);
    return n ? t->sx * (f32)(n + 1) : 0;
}

/**
 * Return the intrinsic widths of a table, percentages of columns considered.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param h (f32)
 * @return (MinMax)
 */
static MinMax table_minmax(Layout* L, LBox* b, f32 h) {
    UNUSED(h);
    u32* dirty    = NULL;
    size_t ndirty = 0;
    bool full     = false;
    Table* t      = table_sync(L, b, &dirty, &ndirty, &full);
    sync_columns(t, dirty, ndirty, full);
    free(dirty);
    MinMax m = {0, 0};
    f32 rest = 0, pct = 0, big = 0;
    for (u32 i = 0; i < t->ncols; i++) {
        const Col* c = &t->cols[i];
        m.min += c->min;
        m.max += c->max;
        if (c->pct >= 0 && t->fixed)
            continue;
        if (c->pct >= 0) {
            pct += c->pct;
            if (c->max > 0)
                big = MAX(big, c->pct > 0 ? c->max * 100 / c->pct : BIG);
        } else
            rest += c->max;
    }
    if (rest > 0 && pct > 0)
        big = MAX(big, pct < 99.99f ? rest * 100 / (100 - pct) : BIG);
    f32 plain = m.max;
    m.max     = MAX(m.max, MIN(big, BIG));
    if (t->fixed && len_has_pct(b->ls->width))
        m.max = BIG;
    f32 s        = spacing_w(t);
    b->plain_max = MAX(plain, m.min) + s;
    m.min += s;
    m.max += s;
    return m;
}

/**
 * Set the used width and position of every column.
 * @param t (Table*)
 * @param room (f32)
 * @param any_w (bool*)
 * @param any_x (bool*)
 * @return (void)
 */
static void place_columns(Table* t, f32 room, bool* any_w, bool* any_x) {
    Col* q = t->cols;
    f32 *w = xcalloc(t->ncols + 1, sizeof *w), avail = MAX(0, room - spacing_w(t));
    if (!t->fixed)
        share(t, 0, t->ncols, avail, true, w);
    else {
        f32 fix = 0, pct = 0;
        u32 nauto = 0;
        for (u32 i = 0; i < t->ncols; i++)
            if (q[i].pct >= 0) {
                pct += w[i] = q[i].pct * avail / 100 + q[i].more;
            } else if (q[i].fixed)
                fix += q[i].max;
            else
                nauto++;
        f32 extra = avail - fix - pct;
        for (u32 i = 0; i < t->ncols; i++) {
            if (q[i].pct >= 0) {
                if ((extra < 0 || (!nauto && fix <= 0)) && pct > 0)
                    w[i] = MAX(0, w[i] * (pct + extra) / pct);
            } else if (q[i].fixed) {
                w[i] = q[i].max;
                if (!nauto && extra > 0)
                    w[i] += fix > 0 ? extra * q[i].max / fix : pct > 0 ? 0 : extra / (f32)t->ncols;
            } else
                w[i] = MAX(0, extra) / (f32)nauto;
        }
    }
    f32 x = t->sx;
    *any_w = *any_x = false;
    for (u32 i = 0; i < t->ncols; i++) {
        const bool out = merged(t, &q[i]) || q[i].hidden;
        const f32 nx   = out && i ? x - t->sx : x;
        const f32 nw   = out ? 0 : w[i];
        q[i].w_changed = !t->placed_valid || q[i].w != nw;
        *any_x |= !t->placed_valid || q[i].x != nx;
        *any_w |= q[i].w_changed;
        q[i].x = nx;
        q[i].w = nw;
        if (!out)
            x += q[i].w + t->sx;
    }
    free(w);
}

/**
 * Tell whether a row has no cells or no height.
 * @param r (const Row*)
 * @return (bool)
 */
static bool empty_row(const Row* r) { return r->ncells == 0 || r->h <= 0; }

typedef struct RowGroup {
    Row* q;
    u32 n;
    f32 basis;
    f32 have, need, loose;
    u32 shown, nloose, nempty, nspans;
    u32 last_empty;
} RowGroup;

/**
 * Tell whether a row has a percentage height that can be resolved.
 * @param g (const RowGroup*)
 * @param q (const Row*)
 * @return (bool)
 */
static bool by_percent(const RowGroup* g, const Row* q) { return q->pct >= 0 && is_def(g->basis); }

/**
 * Tell whether a row with content has an auto height.
 * @param g (const RowGroup*)
 * @param q (const Row*)
 * @return (bool)
 */
static bool is_loose(const RowGroup* g, const Row* q) {
    return !q->fixed && !by_percent(g, q) && !empty_row(q);
}

/**
 * Sum up the heights of the rows that are shown, by the ways they can grow.
 * @param g (RowGroup*)
 * @param span (bool)
 * @return (void)
 */
static void survey_rows(RowGroup* g, bool span) {
    for (u32 i = 0; i < g->n; i++) {
        const Row* q = &g->q[i];
        if (q->hidden)
            continue;
        g->shown++;
        g->have += q->h;
        if (by_percent(g, q))
            g->need += MAX(0, q->pct * g->basis / 100 - q->h);
        g->nspans += span && i && q->spans;
        if (is_loose(g, q)) {
            g->loose += q->h;
            g->nloose++;
        } else if (empty_row(q) && !q->fixed) {
            g->nempty++;
            g->last_empty = i;
        }
    }
}

/**
 * Grow the rows with percentages, as far as they and extra go; returns what is left of extra.
 * @param g (RowGroup*)
 * @param extra (f32)
 * @return (f32)
 */
static f32 grow_percent(RowGroup* g, f32 extra) {
    if (g->need <= 0)
        return extra;
    const f32 k = MIN(1, extra / g->need);
    for (u32 i = 0; i < g->n; i++) {
        Row* q = &g->q[i];
        if (q->hidden || q->pct < 0)
            continue;
        const f32 d = MAX(0, q->pct * g->basis / 100 - q->h) * k;
        q->h += d;
        g->have += d;
        extra -= d;
    }
    return extra;
}

/**
 * Make the rows [a, a + n) together want high; span: for a cell that spans them.
 * @param t (Table*)
 * @param a (u32)
 * @param n (u32)
 * @param want (f32)
 * @param span (bool)
 * @param basis (f32)
 * @return (void)
 */
static void grow_rows(Table* t, u32 a, u32 n, f32 want, bool span, f32 basis) {
    RowGroup g = {.q = t->rows + a, .n = n, .basis = basis};
    survey_rows(&g, span);
    if (!g.shown)
        return;
    f32 extra = want - g.have - t->sy * (f32)(g.shown - 1);
    if (extra > 0.001f)
        extra = grow_percent(&g, extra);
    if (extra <= 0.001f)
        return;
    const bool empties = g.nempty && (!span || g.nempty == g.shown || g.have <= 0);
    for (u32 i = 0; i < n; i++) {
        Row* q = &g.q[i];
        if (q->hidden)
            continue;
        if (g.nspans) {
            if (i && q->spans)
                q->h += extra / (f32)g.nspans;
        } else if (g.nloose && g.loose > 0) {
            if (is_loose(&g, q))
                q->h += extra * q->h / g.loose;
        } else if (empties && span) {
            if (i == g.last_empty)
                q->h += extra;
        } else if (empties) {
            if (!q->fixed && empty_row(q))
                q->h += extra / (f32)g.nempty;
        } else
            q->h += g.have > 0 ? extra * q->h / g.have : extra / (f32)g.shown;
    }
}

/**
 * Return the height of the n rows from a on, with the spacing between them.
 * @param t (const Table*)
 * @param a (u32)
 * @param n (u32)
 * @return (f32)
 */
static f32 rows_h(const Table* t, u32 a, u32 n) {
    f32 h     = 0;
    u32 shown = 0;
    for (u32 i = a; i < a + n; i++)
        if (!t->rows[i].hidden) {
            h += t->rows[i].h;
            shown++;
        }
    return h + (shown ? t->sy * (f32)(shown - 1) : 0);
}

/**
 * Order spanning cells so that nested ones come first, for qsort().
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_rows(const void* a, const void* b) {
    const Cell *x = *(Cell* const*)a, *y = *(Cell* const*)b;
    u32 xe = x->row + x->rspan, ye = y->row + y->rspan;
    return xe != ye           ? (xe < ye ? -1 : 1)
           : x->row != y->row ? (x->row > y->row ? -1 : 1)
           : x < y            ? -1
                              : x > y;
}

/**
 * Tell whether a cell aligns its content to the baseline of the row.
 * @param c (const LBox*)
 * @return (bool)
 */
static bool on_baseline(const LBox* c) {
    u8 v = c->b.cs->vertical_align;
    return v != VA_TOP && v != VA_MIDDLE && v != VA_BOTTOM;
}

/**
 * Return the constraints of a cell of its column width; inner is the percentage basis.
 * @param t (const Table*)
 * @param c (const Cell*)
 * @param inner (f32)
 * @return (Space)
 */
static Space cell_space(const Table* t, const Cell* c, f32 inner) {
    Space sp = ly_space(inner, INDEF);
    sp.fix_w = c->w;
    UNUSED(t);
    return sp;
}

/**
 * Return the used width of a cell from the columns it spans.
 * @param t (const Table*)
 * @param c (const Cell*)
 * @return (f32)
 */
static f32 cell_span_w(const Table* t, const Cell* c) {
    u32 last = c->col + c->cspan - 1;
    f32 nw   = MAX(0, t->cols[last].x + t->cols[last].w - t->cols[c->col].x);
    if (t->cols[c->col].hidden)
        for (u32 i = c->col; i <= last; i++)
            if (!t->cols[i].hidden) {
                nw = MAX(0, t->cols[last].x + t->cols[last].w - t->cols[i].x);
                break;
            }
    return nw;
}

/**
 * Tell whether a cell can keep the height and baseline from the last layout.
 * @param c (const Cell*)
 * @param nw (f32)
 * @return (bool)
 */
static bool cell_kept(const Cell* c, f32 nw) {
    const LBox* o = c->b;
    return o->valid && !o->stale && !o->b.needs_layout && !o->b.child_needs_layout && c->w == nw;
}

/**
 * Tell whether every cell of a row can keep its last measurement.
 * @param t (const Table*)
 * @param q (const Row*)
 * @return (bool)
 */
static bool row_kept(const Table* t, const Row* q) {
    if (q->dirty)
        return false;
    for (u32 k = q->cell0; k < q->cell0 + q->ncells; k++)
        if (!cell_kept(&t->cells[k], cell_span_w(t, &t->cells[k])))
            return false;
    return true;
}

/**
 * Measure one cell at its column width and store the height and baseline.
 * @param t (Table*)
 * @param c (Cell*)
 * @param inner (f32)
 * @param table_h (f32)
 * @return (void)
 */
static void measure_cell(Table* t, Cell* c, f32 inner, f32 table_h) {
    const ComputedStyle* cs = c->b->ps;
    Space sp                = cell_space(t, c, inner);
    sp.flags                = c->b->orth ? 0 : SP_IGNORE_H;
    ly_edges(t->L, c->b, inner);
    begin_trial(t, c->b, table_h);
    f32 ph, base1;
    ly_cell_measure(t->L, c->b, &sp, &ph, &base1);
    c->b->cell_trial = false;
    f32 css          = MAX(px_height(t, c->b, cs->height), px_height(t, c->b, cs->min_h));
    c->h             = MAX(ph, css);
    if (cs->height.kind == LEN_PCT && is_def(table_h) && ly_is_scroller(c->b))
        c->h = MAX(css, ly_edge_h(c->b));
    c->base = on_baseline(c->b) && !c->b->orth && !isnan(base1) ? base1 : NAN;
}

/**
 * Measure the cells of one row and set its height, baseline and percentage.
 * @param t (Table*)
 * @param q (Row*)
 * @param inner (f32)
 * @param table_h (f32)
 * @param full_rows (bool)
 * @param tall (Tall*)
 * @return (void)
 */
static void size_row(Table* t, Row* q, f32 inner, f32 table_h, bool full_rows, Tall* tall) {
    const ComputedStyle* s = q->b->ls;
    f32 asc = 0, desc = 0;
    bool aligned = false;
    q->h         = 0;
    q->fixed     = false;
    q->pct       = -1;
    if (s->height.kind == LEN_PX) {
        q->h     = MAX(0, s->height.v);
        q->fixed = true;
    } else if (s->height.kind == LEN_PCT)
        q->pct = MAX(0, s->height.pct);
    if (s->min_h.kind == LEN_PX)
        q->h = MAX(q->h, s->min_h.v);
    q->base = NAN;
    for (u32 k = q->cell0; k < q->cell0 + q->ncells; k++) {
        Cell* c                 = &t->cells[k];
        c->cut                  = false;
        f32 nw                  = cell_span_w(t, c);
        const ComputedStyle* cs = c->b->ps;
        if (full_rows || !cell_kept(c, nw)) {
            c->w = nw;
            measure_cell(t, c, inner, table_h);
        }
        if (cs->height.kind == LEN_PX && cs->height.v > 0 && c->rspan == 1)
            q->fixed = true;
        if (cs->height.kind == LEN_PCT && c->rspan == 1)
            q->pct = MAX(q->pct, cs->height.pct);
        if (!isnan(c->base)) {
            asc = MAX(asc, c->base);
            if (c->rspan == 1)
                desc = MAX(desc, c->h - c->base);
            aligned = true;
        }
        if (c->rspan == 1)
            q->h = MAX(q->h, c->h);
        else
            vec_push(tall, c);
    }
    if (aligned) {
        q->base = asc;
        q->h    = MAX(q->h, asc + desc);
    }
    q->nat_h     = q->h;
    q->nat_base  = q->base;
    q->nat_fixed = q->fixed;
    q->nat_pct   = q->pct;
}

/**
 * Measure dirty or width-changed cells and set the heights of rows and sections.
 * @param t (Table*)
 * @param inner (f32)
 * @param table_h (f32)
 * @param full (bool)
 * @return (void)
 */
static void row_sizes(Table* t, f32 inner, f32 table_h, bool full) {
    Tall tall = {0};
    const bool full_rows =
        full || !t->rows_valid || t->row_inner != inner || t->row_table_h != table_h || t->paged;
    for (u32 r = 0; r < t->nrows; r++) {
        Row* q = &t->rows[r];
        q->cut = false;
        if (!full_rows && row_kept(t, q)) {
            q->h     = q->nat_h;
            q->base  = q->nat_base;
            q->fixed = q->nat_fixed;
            q->pct   = q->nat_pct;
            if (q->spans)
                for (u32 k = q->cell0; k < q->cell0 + q->ncells; k++) {
                    Cell* c = &t->cells[k];
                    c->cut  = false;
                    if (c->rspan > 1)
                        vec_push(&tall, c);
                }
            continue;
        }
        size_row(t, q, inner, table_h, full_rows, &tall);
    }
    t->rows_valid  = true;
    t->row_inner   = inner;
    t->row_table_h = table_h;
    if (tall.n) {
        qsort(tall.p, tall.n, sizeof *tall.p, by_rows);
        for (size_t k = 0; k < tall.n; k++) {
            const Cell* c = tall.p[k];
            f32 h         = isnan(c->base) ? c->h : c->h + MAX(0, t->rows[c->row].base - c->base);
            grow_rows(t, c->row, c->rspan, h, true, INDEF);
        }
    }
    vec_free(&tall);
    for (u32 i = 0; i < t->nsects; i++) {
        Sect* g                = &t->sects[i];
        const ComputedStyle* s = g->b->ls;
        g->fixed = g->loose = false;
        g->pct              = -1;
        g->h                = rows_h(t, g->row0, g->nrows);
        if (s->height.kind == LEN_PX && s->height.v > 0) {
            g->fixed = true;
            if (!g->nrows)
                g->h = s->height.v;
            if (s->height.v > g->h) {
                grow_rows(t, g->row0, g->nrows, s->height.v, false, s->height.v);
                g->h = rows_h(t, g->row0, g->nrows);
            }
        } else if (s->height.kind == LEN_PCT && is_def(table_h))
            g->pct = MAX(0, s->height.pct);
    }
}

/**
 * Tell whether a section has a row that is not collapsed.
 * @param t (const Table*)
 * @param g (const Sect*)
 * @return (bool)
 */
static bool shown_sect(const Table* t, const Sect* g) {
    for (u32 r = 0; r < g->nrows; r++)
        if (!t->rows[g->row0 + r].hidden)
            return true;
    return false;
}

/**
 * Return the number of sections with a row that is not collapsed.
 * @param t (const Table*)
 * @return (u32)
 */
static u32 shown_sects(const Table* t) {
    u32 n = 0;
    for (u32 i = 0; i < t->nsects; i++)
        n += shown_sect(t, &t->sects[i]);
    return n;
}

/**
 * Distribute the extra height of a table over its sections and their rows.
 * @param t (Table*)
 * @param want (f32)
 * @return (void)
 */
static void grow_table(Table* t, f32 want) {
    f32 have = 0, need = 0, sum = 0, extra;
    u32 shown = shown_sects(t), n = 0;
    Sect* q = t->sects;
    if (!t->nsects)
        return;
    if (shown)
        want -= t->sy * (f32)(shown - 1);
    f32* h = xcalloc(t->nsects, sizeof *h);
    for (u32 i = 0; i < t->nsects; i++) {
        h[i] = q[i].h;
        have += q[i].h;
        if (q[i].pct >= 0)
            need += MAX(0, q[i].pct * want / 100 - q[i].h);
    }
    extra = want - have;
    if (extra > 0.001f && need > 0) {
        f32 k = MIN(1, extra / need);
        for (u32 i = 0; i < t->nsects; i++)
            if (q[i].pct >= 0)
                h[i] += MAX(0, q[i].pct * want / 100 - q[i].h) * k;
        extra -= need * k;
    }
    bool bodies = false;
    for (u32 i = 0; i < t->nsects; i++)
        bodies |= q[i].body && (q[i].nrows || !shown);
    for (u32 i = 0; i < t->nsects; i++)
        for (u32 r = q[i].row0; r < q[i].row0 + q[i].nrows; r++) {
            const Row* w = &t->rows[r];
            q[i].loose |= !w->hidden && !w->fixed && w->pct < 0 && w->h > 0;
        }
    for (int pass = 0; pass < 4 && extra > 0.001f; pass++) {
#define TAKES(g)                                                                                   \
    (((g).nrows || !shown) && (pass ? !bodies || (g).body : (g).loose) &&                          \
     (pass > 2 || (g).pct < 0) && (pass > 1 || !(g).fixed))
        n   = 0;
        sum = 0;
        for (u32 i = 0; i < t->nsects; i++)
            if (TAKES(q[i])) {
                n++;
                sum += h[i];
            }
        if (!n)
            continue;
        for (u32 i = 0; i < t->nsects; i++)
            if (TAKES(q[i]))
                h[i] += sum > 0 ? extra * h[i] / sum : extra / (f32)n;
        extra = 0;
#undef TAKES
    }
    for (u32 i = 0; i < t->nsects; i++)
        if (h[i] > q[i].h + 0.001f) {
            if (!q[i].nrows) {
                q[i].h = h[i];
                continue;
            }
            grow_rows(t, q[i].row0, q[i].nrows, h[i], false, h[i]);
            q[i].h = rows_h(t, q[i].row0, q[i].nrows);
        }
    free(h);
}

/**
 * Turn a rectangle in the axes of a table to those of the page; bh is the table's height.
 * @param b (const LBox*)
 * @param bh (f32)
 * @param r (Rect)
 * @return (Rect)
 */
static Rect to_phys(const LBox* b, f32 bh, Rect r) {
    return !b->wm       ? r
           : b->wm == 1 ? (Rect){bh - r.y - r.h, r.x, r.h, r.w}
                        : (Rect){r.y, b->wm == 3 ? b->w - r.x - r.w : r.x, r.h, r.w};
}

/**
 * Tell whether two collapsed edges look alike and can be drawn as one line.
 * @param a (const Edge*)
 * @param b (const Edge*)
 * @return (bool)
 */
static bool same_edge(const Edge* a, const Edge* b) {
    if (!a->from || !b->from || a->w != b->w || a->style != b->style || a->side != b->side)
        return false;
    return a->from == b->from || !memcmp(&a->from->b.cs->border_c[a->side],
                                         &b->from->b.cs->border_c[b->side], sizeof(Color));
}

typedef VEC(TableEdge) EdgeList;

typedef struct Joint {
    f32 w;
    const Edge* best;
} Joint;

/**
 * Return the strongest of the two edges of one direction that meet in a grid point.
 * @param t (const Table*)
 * @param r (u32)
 * @param i (u32)
 * @param vertical (bool)
 * @return (Joint)
 */
static Joint joint(const Table* t, u32 r, u32 i, bool vertical) {
    const Edge* a = vertical ? (r ? vedge(t, r - 1, i) : NULL) : (i ? hedge(t, r, i - 1) : NULL);
    const Edge* b =
        vertical ? (r < t->nrows ? vedge(t, r, i) : NULL) : (i < t->ncols ? hedge(t, r, i) : NULL);
    if (a && a->w <= 0)
        a = NULL;
    if (b && b->w <= 0)
        b = NULL;
    const Edge* m = !a ? b : !b ? a : stronger(b, a) ? b : a;
    return (Joint){m ? m->w : 0, m};
}

/**
 * Lines along rows and columns, each one drawn in one go as far as it looks the same.
 * @param t (const Table*)
 * @param vertical (bool)
 * @param at (const f32*)
 * @param along (const f32*)
 * @param bh (f32)
 * @param out (EdgeList*)
 * @return (void)
 */
static void trace(const Table* t, bool vertical, const f32* at, const f32* along, f32 bh,
                  EdgeList* out) {
    u32 lines = vertical ? t->ncols + 1 : t->nrows + 1, n = vertical ? t->nrows : t->ncols;
    for (u32 l = 0; l < lines; l++)
        for (u32 i = 0; i < n;) {
            const Edge* e = vertical ? vedge(t, i, l) : hedge(t, l, i);
            if (!e->from || e->w <= 0 || e->style == BS_HIDDEN) {
                i++;
                continue;
            }
            f32 ends[2];
            u32 j = i;
            for (;;) {
                j++;
                Joint x        = vertical ? joint(t, j, l, false) : joint(t, l, j, true);
                bool wins      = !x.best || (vertical ? stronger(e, x.best) : !stronger(x.best, e));
                const Edge* nx = j < n ? (vertical ? vedge(t, j, l) : hedge(t, l, j)) : NULL;
                if (nx && wins && same_edge(e, nx))
                    continue;
                if (wins && nx && nx->from && stronger(nx, e) && x.best)
                    wins = false;
                ends[1] = along[j] + (wins ? x.w / 2 : -x.w / 2);
                break;
            }
            Joint x        = vertical ? joint(t, i, l, false) : joint(t, l, i, true);
            bool wins      = !x.best || (vertical ? stronger(e, x.best) : !stronger(x.best, e));
            const Edge* pv = i ? (vertical ? vedge(t, i - 1, l) : hedge(t, l, i - 1)) : NULL;
            if (wins && pv && pv->from && pv->w > 0 && !stronger(e, pv) && x.best)
                wins = false;
            ends[0] = along[i] + (wins ? -x.w / 2 : x.w / 2);
            if (ends[1] > ends[0]) {
                Rect r = vertical ? (Rect){at[l] - e->w / 2, ends[0], e->w, ends[1] - ends[0]}
                                  : (Rect){ends[0], at[l] - e->w / 2, ends[1] - ends[0], e->w};
                vec_push(out, (TableEdge){.r        = to_phys(t->b, bh, r),
                                          .from     = &e->from->b,
                                          .side     = e->side,
                                          .vertical = vertical != (t->b->wm != 0)});
            }
            i = j;
        }
}

/**
 * Cut the lines of a table where it goes on on another page: each part is closed by a line.
 * @param t (const Table*)
 * @param e (EdgeList*)
 * @return (void)
 */
static void cut_lines(const Table* t, EdgeList* e) {
    for (u32 r = 1; r < t->nrows; r++) {
        const f32 from = t->rows[r - 1].y + t->rows[r - 1].h, to = t->rows[r].y;
        if (to - from < 1)
            continue;
        for (size_t i = 0, n = e->n; i < n; i++) {
            TableEdge x   = e->p[i];
            const f32 end = x.r.y + x.r.h;
            if (x.vertical && x.r.y < from && end > from + x.r.w) {
                e->p[i].r.h = from - x.r.y;
                x.r.y       = to;
                x.r.h       = end - to;
                if (x.r.h > x.r.w)
                    vec_push(e, x);
            } else if (!x.vertical && fabsf(x.r.y + x.r.h / 2 - to) < 0.1f) {
                e->p[i].r.y = to;
                x.r.y       = from - x.r.h / 2;
                vec_push(e, x);
            }
        }
    }
}

/**
 * Tell whether a column box has a visible background.
 * @param b (const Box*)
 * @return (bool)
 */
static bool shows(const Box* b) {
    return b->cs->visibility == VIS_VISIBLE && (b->cs->bg_color.a > 0 || b->cs->nbg);
}

/**
 * Store what painting needs: the collapsed border lines and the columns behind cells.
 * @param t (Table*)
 * @param bh (f32)
 * @param top (f32)
 * @param bottom (f32)
 * @return (void)
 */
static void paint_model(Table* t, f32 bh, f32 top, f32 bottom) {
    LBox* b              = t->b;
    EdgeList e           = {0};
    VEC(TableColCell) cc = {0};
    if (resolve_borders(t)) {
        f32 *xs = xcalloc(t->ncols + 1, sizeof *xs), *ys = xcalloc(t->nrows + 1, sizeof *ys),
            cx = ly_cx(b);
        for (u32 i = 0; i < t->ncols; i++) {
            u32 v = visual(t, i, 1);
            xs[v] =
                cx + (t->rtl ? b->w - ly_edge_w(b) - t->cols[i].x - t->cols[i].w : t->cols[i].x);
            xs[v + 1] = MAX(xs[v + 1], xs[v] + t->cols[i].w);
        }
        for (u32 r = 0; r < t->nrows; r++)
            ys[r] = t->rows[r].y;
        ys[0]        = top;
        ys[t->nrows] = bottom;
        trace(t, true, xs, ys, bh, &e);
        trace(t, false, ys, xs, bh, &e);
        if (t->paged)
            cut_lines(t, &e);
        free(xs);
        free(ys);
        free(t->v);
        free(t->h);
        t->v = t->h = NULL;
    }
    bool cols = false;
    for (u32 i = 0; i < t->ncols; i++)
        if (t->cols[i].box) {
            const LBox* g = ly_parent(t->cols[i].box);
            cols |= shows(&t->cols[i].box->b) || (g->b.kind == BOX_TABLE_COL && shows(&g->b));
        }
    if (cols)
        for (u32 k = 0; k < t->ncells; k++) {
            const Col* c = &t->cols[t->cells[k].col];
            if (c->box)
                vec_push(&cc, (TableColCell){.cell = &t->cells[k].b->b, .col = &c->box->b});
        }
    free(b->b.ext);
    TableParts* p = b->b.ext = xcalloc(1, sizeof *p + e.n * sizeof *e.p + cc.n * sizeof *cc.p +
                                              (t->heads.n + t->feet.n) * sizeof(f32));
    TableColCell* pc         = (TableColCell*)(p + 1);
    TableEdge* pe            = (TableEdge*)(pc + cc.n);
    if (cc.n)
        memcpy(pc, cc.p, cc.n * sizeof *cc.p);
    if (e.n)
        memcpy(pe, e.p, e.n * sizeof *e.p);
    *p         = (TableParts){.edges = pe, .nedges = (int)e.n, .cells = pc, .ncells = (int)cc.n};
    f32* again = (f32*)(pe + e.n);
    p->heads   = (TableCopies){t->heads.n ? &t->head->b->b : NULL, again, (int)t->heads.n};
    p->feet = (TableCopies){t->feet.n ? &t->foot->b->b : NULL, again + t->heads.n, (int)t->feet.n};
    for (size_t i = 0; i < t->heads.n; i++)
        again[i] = t->heads.p[i] - t->head->b->y;
    for (size_t i = 0; i < t->feet.n; i++)
        again[t->heads.n + i] = t->feet.p[i] - t->foot->b->y;
    vec_free(&t->heads);
    vec_free(&t->feet);
    vec_free(&e);
    vec_free(&cc);
}

/**
 * Set the geometry of a section, row or column box, which has no edges.
 * @param b (LBox*)
 * @param x (f32)
 * @param y (f32)
 * @param w (f32)
 * @param h (f32)
 * @return (void)
 */
static void put(LBox* b, f32 x, f32 y, f32 w, f32 h) {
    b->x = x;
    b->y = y;
    b->w = w;
    b->h = h;
    b->m = b->pad = b->bor = b->sb = (Edges){0};
    b->base1 = b->base2 = NAN;
    b->def_h            = INDEF;
    EACH_CHILD (c, b)
        if (c->b.oof) {
            c->sx = c->sy = 0;
            c->salign_x   = ly_rtl(b) ? 2 : 0;
            if (c->salign_x)
                c->sx = w;
            c->salign_y = 0;
        }
}

/**
 * Set the geometry of column and column group boxes.
 * @param t (Table*)
 * @param cx (f32)
 * @param room (f32)
 * @param y (f32)
 * @param h (f32)
 * @return (void)
 */
static void place_col_boxes(Table* t, f32 cx, f32 room, f32 y, f32 h) {
    EACH_CHILD (c, t->b)
        if (c->b.kind == BOX_TABLE_COL) {
            put(c, cx, y, 0, h);
            EACH_CHILD (k, c)
                put(k, 0, 0, 0, h);
        }
    for (u32 i = 0; i < t->ncols;) {
        LBox* b = t->cols[i].box;
        if (!b)
            break;
        u32 j = i;
        while (j + 1 < t->ncols && t->cols[j + 1].box == b)
            j++;
        f32 x0 = t->cols[i].x, x1 = t->cols[j].x + t->cols[j].w;
        b->x = cx + (t->rtl ? room - x1 : x0);
        b->w = MAX(0, x1 - x0);
        i    = j + 1;
    }
    EACH_CHILD (g, t->b)
        if (g->b.kind == BOX_TABLE_COL && g->b.first) {
            f32 l = INFINITY, r = -INFINITY;
            EACH_CHILD (k, g)
                if (k->b.kind == BOX_TABLE_COL) {
                    l = MIN(l, k->x);
                    r = MAX(r, k->x + k->w);
                }
            if (r < l)
                continue;
            g->x = l;
            g->w = r - l;
            EACH_CHILD (k, g)
                k->x -= l;
        }
}

typedef struct Placed {
    f32 y;
    f32 first, last;
    bool any;
} Placed;

/**
 * Return the baseline of a row without cells on a baseline: their lowest content edge (17.5.3).
 * @param t (const Table*)
 * @param q (const Row*)
 * @return (f32)
 */
static f32 content_base(const Table* t, const Row* q) {
    f32 low = NAN;
    for (u32 k = q->cell0; k < q->cell0 + q->ncells; k++) {
        const LBox* o = t->cells[k].b;
        const f32 v   = q->h - o->pad.b - o->bor.b;
        low           = isnan(low) ? v : MAX(low, v);
    }
    return isnan(low) ? 0 : low;
}

/**
 * Return where the cuts between pages are, from y of the table on.
 * @param t (const Table*)
 * @param y (f32)
 * @param sp (Space) of a box in it
 * @return (Space)
 */
static Space cut_from(const Table* t, f32 y, Space sp) {
    sp.frag_h = t->paged->frag_h;
    sp.frag_y = t->paged->frag_y - y;
    sp.pages  = t->paged->pages;
    return sp;
}

/**
 * Move the place for a row down to where the next page begins, below the head that is repeated.
 * @param t (Table*)
 * @param at (Placed*)
 * @param y (f32)
 * @param foot (f32) the room left for the foot, 0 when the row is in it
 * @return (void)
 */
static void next_page(Table* t, Placed* at, f32 y, f32 foot) {
    if (foot > 0 && at->any)
        vec_push(&t->feet, at->y);
    at->y = y;
    if (!t->head || !at->any)
        return;
    vec_push(&t->heads, y);
    at->y += t->head_h;
}

/**
 * Find the page for a row.
 * @param t (Table*)
 * @param g (const Sect*)
 * @param r (u32)
 * @param inner (f32)
 * @param at (Placed*)
 * @return (void)
 */
static void page_row(Table* t, const Sect* g, u32 r, f32 inner, Placed* at) {
    Row* q      = &t->rows[r];
    const Bfc f = {.frag_h   = t->paged->frag_h,
                   .frag_y   = t->paged->frag_y,
                   .pages    = t->paged->pages,
                   .shortage = INFINITY};
    if (t->head == g)
        return;
    const LBox *prev = NULL, *next = q->b;
    if (r > g->row0)
        prev = t->rows[r - 1].b;
    else if (g > t->sects) {
        prev = g[-1].b;
        next = g->b;
    }
    const f32 forced = prev && at->any ? ly_page_break(&f, prev, next, at->y) : -INFINITY;
    const f32 foot   = t->foot == g ? 0 : t->foot_h;
    if (forced >= at->y)
        next_page(t, at, forced, foot);
    const bool fits = q->h <= f.frag_h - t->head_h - foot;
    if (fits) {
        Bfc probe      = f;
        const f32 down = ly_frag_push(&probe, at->y, q->h + foot);
        if (down > 0)
            next_page(t, at, at->y + down, foot);
        if (!t->L->has_page_breaks)
            return;
    }
    q->cut = !fits;
    for (u32 k = q->cell0; k < q->cell0 + q->ncells; k++) {
        Cell* c = &t->cells[k];
        if (c->rspan != 1 || c->b->orth)
            continue;
        const Space sp = cut_from(t, at->y, cell_space(t, c, inner));
        ly_layout(t->L, c->b, &sp);
        c->cut = !fits || ly_ph(c->b) > q->h + 0.01f;
        q->cut |= c->cut;
        q->h = MAX(q->h, ly_ph(c->b));
    }
}

/**
 * Return the height of a section, and 0 for one that is not repeated on every page: those are heads
 * and feet that leave most of a page to the rows.
 * @param t (const Table*)
 * @param g (const Sect*)
 * @param as (int) DISP_TABLE_HEADER_GROUP or DISP_TABLE_FOOTER_GROUP
 * @return (f32)
 */
static f32 repeated(const Table* t, const Sect* g, int as) {
    f32 h = 0;
    if (t->nsects < 2 || t->b->wm || g->b->b.cs->display != as)
        return 0;
    for (u32 r = g->row0; r < g->row0 + g->nrows; r++)
        h += t->rows[r].hidden ? 0 : t->rows[r].h + t->sy;
    return h <= t->paged->frag_h / 4 ? h : 0;
}

/**
 * Choose the head and the foot that are repeated.
 * @param t (Table*)
 * @return (void)
 */
static void find_ends(Table* t) {
    const Sect *first = t->sects, *last = t->nsects ? first + t->nsects - 1 : first;
    t->head_h = repeated(t, first, DISP_TABLE_HEADER_GROUP);
    t->foot_h = repeated(t, last, DISP_TABLE_FOOTER_GROUP);
    t->head   = t->head_h > 0 ? first : NULL;
    t->foot   = t->foot_h > 0 ? last : NULL;
}

/**
 * Place the rows of a section and the section around them, at left and from at->y on.
 * @param t (Table*)
 * @param g (const Sect*)
 * @param sp (const Space*)
 * @param left (f32)
 * @param inner (f32)
 * @param at (Placed*)
 * @return (void)
 */
static void place_section(Table* t, const Sect* g, const Space* sp, f32 left, f32 inner,
                          Placed* at) {
    f32 y0  = at->y;
    f32 end = y0;
    for (u32 r = g->row0; r < g->row0 + g->nrows; r++) {
        Row* q = &t->rows[r];
        if (t->paged && !q->hidden)
            page_row(t, g, r, inner, at);
        else if (sp->frag_h > 0 && q->h <= sp->frag_h) {
            Bfc f = {
                .frag_h = sp->frag_h, .frag_y = sp->frag_y, .rows = sp->rows, .shortage = INFINITY};
            at->y += ly_frag_push(&f, at->y, q->h);
        }
        if (r == g->row0)
            y0 = at->y;
        q->y = at->y;
        put(q->b, 0, at->y - y0, inner, q->hidden ? 0 : q->h);
        if (q->b->ls->height.kind == LEN_PX)
            q->b->def_h = q->b->ls->height.v;
        if (q->hidden)
            continue;
        if (isnan(q->base))
            q->base = content_base(t, q);
        q->b->base1 = q->b->base2 = q->base;
        at->last                  = at->y + q->base;
        if (isnan(at->first))
            at->first = at->last;
        end     = at->y + q->h;
        at->y   = end + t->sy;
        at->any = true;
    }
    if (!g->nrows && g->h > 0)
        at->y = end = y0 + g->h;
    put(g->b, left, y0, inner, end - y0);
    if (g->b->ls->height.kind == LEN_PX)
        g->b->def_h = g->b->ls->height.v;
}

/**
 * Clip the content of a cell that spans a hidden row or column, or undo that.
 * @param t (const Table*)
 * @param c (const Cell*)
 * @return (void)
 */
static void cut_cell(const Table* t, const Cell* c) {
    LBox* o  = c->b;
    bool cut = false;
    for (u32 i = c->col; i < c->col + c->cspan && !cut; i++)
        cut = t->cols[i].hidden;
    for (u32 r = c->row; r < c->row + c->rspan && !cut; r++)
        cut = t->rows[r].hidden;
    if (cut != o->cell_cut)
        ly_touch(o);
    if (cut) {
        o->ovf_x = o->ovf_y = OVF_HIDDEN;
        o->cell_cut         = true;
    } else if (o->cell_cut) {
        o->ovf_x    = o->ls->overflow_x;
        o->ovf_y    = o->ls->overflow_y;
        o->cell_cut = false;
    }
}

/**
 * Move the content of a cell down to dy from where its layout put it.
 * @param o (LBox*)
 * @param dy (f32)
 * @return (void)
 */
void ly_cell_shift(LBox* o, f32 dy) {
    const f32 by = dy - o->shifted;
    if (by == 0)
        return;
    if (on_baseline(o))
        EACH_CHILD (kid, o)
            if (kid->b.oof)
                kid->sy -= by;
    ly_shift_content(o, 0, by);
    o->shifted = dy;
}

/**
 * Move the content of a cell, which is h high, to where its vertical-align wants it.
 * @param o (LBox*)
 * @param h (f32)
 * @param base (f32)
 * @return (void)
 */
static void align_cell(LBox* o, f32 h, f32 base) {
    const u8 va    = o->b.cs->vertical_align;
    const f32 room = h - ly_edge_h(o) - ly_sb_h(o) - o->content_h;
    f32 dy         = 0;
    if (va == VA_MIDDLE)
        dy = room / 2;
    else if (va == VA_BOTTOM)
        dy = room;
    else if (va != VA_TOP && !isnan(base) && !isnan(o->base1))
        dy = MIN(base - (o->base1 - o->shifted), room);
    ly_cell_shift(o, o->b.has_inline_children || o->b.first ? MAX(dy, 0) : 0);
}

/**
 * Lay out a cell at the size of the rows and columns it spans; sized: the table has a height.
 * @param t (Table*)
 * @param c (Cell*)
 * @param inner (f32)
 * @param sized (bool)
 * @return (void)
 */
static void place_cell(Table* t, Cell* c, f32 inner, bool sized) {
    LBox* o = c->b;
    f32 h = 0, x = t->cols[c->col].x;
    u32 n = 0;
    for (u32 r = c->row; r < c->row + c->rspan; r++)
        if (!t->rows[r].hidden) {
            h += t->rows[r].h;
            n++;
        }
    if (n)
        h += t->sy * (f32)(n - 1);
    for (u32 i = c->col; i < c->col + c->cspan && t->cols[i].hidden; i++)
        x = t->cols[i].x;
    Space sp = cell_space(t, c, inner);
    sp.fix_h = h;
    if (!sized && o->ps->height.kind != LEN_PX)
        sp.flags |= SP_SOFT_H;
    cut_cell(t, c);
    bool cut = false;
    if (t->paged) {
        const f32 y = t->rows[c->row].y;
        cut         = t->rows[c->row].cut || (c->rspan > 1 && h > t->paged->frag_h);
        if (cut)
            sp = cut_from(t, y, sp);
    }
    if (c->cut)
        o->h = h;
    else
        ly_layout(t->L, o, &sp);
    o->x = t->rtl ? inner + t->sx - x - c->w : x - t->sx;
    o->y = 0;
    o->m = (Edges){0};
    if (o->orth)
        return;
    o->w = c->w;
    if (!cut)
        align_cell(o, h, t->rows[c->row].base);
}

/**
 * Lay out the grid box of a table: columns, rows, cells and the boxes behind them.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param in (Inner*)
 * @return (void)
 */
static void table_layout(Layout* L, LBox* b, Inner* in) {
    u32* dirty    = NULL;
    size_t ndirty = 0;
    bool full     = false;
    Table* t      = table_sync(L, b, &dirty, &ndirty, &full);
    sync_columns(t, dirty, ndirty, full);
    free(dirty);
    t->sy    = t->collapse ? 0 : b->ls->border_spacing_y;
    t->paged = NULL;
    t->head = t->foot = NULL;
    t->head_h = t->foot_h = 0;
    bool any_w = false, any_x = false;
    place_columns(t, in->w, &any_w, &any_x);
    UNUSED(any_w);
    UNUSED(any_x);
    const f32 cx = ly_cx(b), cy = ly_cy(b), inner = MAX(0, in->w - 2 * t->sx);
    f32 def = in->h;
    if (!is_def(def) && is_def(in->sp->fix_h))
        def = MAX(0, in->sp->fix_h - (ly_edge_h(b) + ly_sb_h(b)));
    const bool sized = is_def(def);
    const f32 want   = MAX(sized ? def : 0, in->min_h);
    if (!t->ncols && want <= 0)
        t->sy = 0;
    const f32 outer = shown_sects(t) ? 2 * t->sy : 0;
    u32 shown       = 0;
    for (u32 r = 0; r < t->nrows; r++)
        shown += !t->rows[r].hidden;
    if (in->sp->frag_h > 0 && in->sp->pages)
        t->rows_valid = false;
    f32 table_h = sized ? MAX(0, def - outer - (shown ? t->sy * (f32)(shown - 1) : 0)) : INDEF;
    row_sizes(t, inner, table_h, full);
    if (want > 0)
        grow_table(t, want - outer);
    if (in->sp->frag_h > 0 && in->sp->pages) {
        t->paged = in->sp;
        find_ends(t);
    }
    const f32 top = outer > 0 ? cy + t->sy : cy;
    Placed at     = {.y = top, .first = NAN, .last = NAN};
    f32 empty     = 0;
    for (u32 s = 0; s < t->nsects; s++) {
        if (!outer && !t->sects[s].nrows)
            empty += t->sects[s].h;
        place_section(t, &t->sects[s], in->sp, cx + t->sx, inner, &at);
    }
    const f32 bottom = at.any ? at.y - t->sy : at.y;
    b->base1         = at.first;
    b->base2         = at.last;
    for (u32 k = 0; k < t->ncells; k++)
        place_cell(t, &t->cells[k], inner, sized);
    EACH_CHILD (c, b)
        if (c->b.oof) {
            c->sx       = cx;
            c->sy       = cy;
            c->salign_x = c->salign_y = 0;
        }
    place_col_boxes(t, cx, in->w, top, bottom - top);
    in->content_h = at.any ? bottom + t->sy - cy : empty;
    paint_model(t, ly_used_h(L, b, in->sp, in->content_h), top, bottom);
    for (u32 r = 0; r < t->nrows; r++)
        t->rows[r].dirty = false;
    t->placed_valid = true;
    t->paged        = NULL;
}

const Algo ly_table_algo = {table_layout, table_minmax};
