#include "internal.h"

/**
 * Turn edges from the axes of a writing mode to those of the page.
 * @param e (Edges)
 * @param wm (u8)
 * @return (Edges)
 */
Edges ly_physical(Edges e, u8 wm) {
    return !wm       ? e
           : wm == 3 ? (Edges){.t = e.r, .b = e.l, .l = e.t, .r = e.b}
           : wm == 1 ? (Edges){.t = e.l, .b = e.r, .r = e.t, .l = e.b}
                     : (Edges){.t = e.l, .b = e.r, .l = e.t, .r = e.b};
}

/**
 * Return the bounds of two rectangles, empty ones included.
 * @param a (Rect)
 * @param b (Rect)
 * @return (Rect)
 */
static Rect join(Rect a, Rect b) {
    f32 x = MIN(a.x, b.x), y = MIN(a.y, b.y), r = MAX(a.x + a.w, b.x + b.w),
        d = MAX(a.y + a.h, b.y + b.h);
    return (Rect){x, y, r - x, d - y};
}

/**
 * Tell whether a box is a table or a section or row of one.
 * @param c (const LBox*)
 * @return (bool)
 */
static bool in_table(const LBox* c) {
    return c->b.kind == BOX_TABLE || c->b.kind == BOX_TABLE_SECTION || c->b.kind == BOX_TABLE_ROW;
}

/**
 * Return the physical offset of a relatively positioned box, 0 for others.
 * @param b (const LBox*)
 * @param dx (f32*)
 * @param dy (f32*)
 * @return (void)
 */
static void relative_shift(const LBox* b, f32* dx, f32* dy) {
    *dx = *dy              = 0;
    const ComputedStyle* s = b->b.cs;
    if (s->position != POS_RELATIVE || b->b.anonymous || b->b.kind == BOX_TEXT ||
        b->b.kind == BOX_TABLE)
        return;
    const LBox* c = ly_container(b);
    while (c->b.anonymous && c->b.kind == BOX_BLOCK && ly_parent(c))
        c = ly_container(c);
    f32 cw = c->pw - c->b.bl - c->b.br - c->b.pl - c->b.pr - c->b.sb_w,
        ch = c->ph - c->b.bt - c->b.bb - c->b.pt - c->b.pb - c->b.sb_h;
    if (in_table(c))
        ch = MAX(0, c->def_h);
    bool def = c->wm || is_def(c->def_h) || c->b.kind == BOX_VIEWPORT;
    if (b->area && c->b.kind == BOX_GRID) {
        cw  = c->wm ? b->area->h : b->area->w;
        ch  = c->wm ? b->area->w : b->area->h;
        def = true;
    }
    const Len* i = s->inset;
    bool l = !len_is_auto(i[SIDE_LEFT]), r = !len_is_auto(i[SIDE_RIGHT]);
#define VERT_OK(v) (!len_is_auto(v) && (def || !len_has_pct(v)))
    bool rtl = c->b.cs->direction == 1;
    if (l && (!r || !(c->wm ? c->wm == 1 : rtl)))
        *dx = len_resolve(i[SIDE_LEFT], cw);
    else if (r)
        *dx = -len_resolve(i[SIDE_RIGHT], cw);
    if (VERT_OK(i[SIDE_TOP]) && !(c->wm && rtl != (c->wm == 3) && VERT_OK(i[SIDE_BOTTOM])))
        *dy = len_resolve(i[SIDE_TOP], def ? ch : 0);
    else if (VERT_OK(i[SIDE_BOTTOM]))
        *dy = -len_resolve(i[SIDE_BOTTOM], def ? ch : 0);
#undef VERT_OK
}

/**
 * Store padding, borders and scrollbar room in the public box, physically.
 * @param b (LBox*)
 * @return (void)
 */
static void set_edges(LBox* b) {
    Edges p = ly_physical(b->pad, b->wm), r = ly_physical(b->bor, b->wm),
          g = ly_physical(b->sb, b->wm);
    Box* o  = &b->b;
    o->pt   = p.t;
    o->pr   = p.r;
    o->pb   = p.b;
    o->pl   = p.l;
    o->bt   = r.t;
    o->br   = r.r;
    o->bb   = r.b;
    o->bl   = r.l;
    o->sb_w = g.l + g.r;
    o->sb_h = g.t + g.b;
}

/**
 * Not cut by columns, and nothing in it either: it stands in one column as a whole.
 * @param b (const LBox*)
 * @return (bool)
 */
static bool monolithic(const LBox* b) {
    return b->b.is_replaced || b->b.kind == BOX_SVG_ROOT || b->orth || b->is_control ||
           ly_is_scroller(b) || b->ls->contain & 1 ||
           (b->b.is_inline_level && b->b.kind != BOX_INLINE);
}

/**
 * Turn a vector from the axes of b to those of the page.
 * @param b (const LBox*)
 * @param p (Point)
 * @return (Point)
 */
static Point on_page(const LBox* b, Point p) {
    return !b->wm ? p : b->wm == 1 ? (Point){-p.y, p.x} : (Point){p.y, b->wm == 3 ? -p.x : p.x};
}

/**
 * Tell whether the content of c is cut into columns.
 * @param c (const LBox*)
 * @return (bool)
 */
static bool in_strip(const LBox* c) { return c->cols || (c->strip && !monolithic(c)); }

/**
 * Return how far columns move what is at y in c, in c's own axes.
 * @param c (const LBox*)
 * @param y (f32)
 * @return (Point)
 */
static Point strip_move(const LBox* c, f32 y) {
    if (!in_strip(c))
        return (Point){0, 0};
    if (c->cols)
        return ly_strip_shift(c, y);
    Point a = ly_strip_shift(c->strip, c->strip_y), z = ly_strip_shift(c->strip, c->strip_y + y);
    return (Point){z.x - a.x, z.y - a.y};
}

/**
 * Return how far columns move what is at y in c, on the page.
 * @param c (const LBox*)
 * @param y (f32)
 * @return (Point)
 */
Point ly_strip_move(const LBox* c, f32 y) { return on_page(c, strip_move(c, y)); }

/**
 * Forget how columns cut a box.
 * @param b (LBox*)
 * @return (void)
 */
static void drop_slices(LBox* b) {
    b->split = false;
    if (b->b.slices) {
        free(b->b.slices);
        b->b.slices = NULL;
    }
}

/**
 * b stands at its place in its first column.
 * @param b (LBox*)
 * @return (void)
 */
static void slice(LBox* b) {
    struct Part {
        f32 a, z;
    };

    const LBox* mc = b->strip;
    const f32 y0 = b->strip_y, end = y0 + b->h, far = 1e5f;
    VEC(struct Part) part = {0};
    for (f32 y = y0, z = y0; part.n < 10000 && ly_strip_part(mc, &y, end, &z); y = z)
        vec_push(&part, (struct Part){y - y0, z - y0});
    if (b->h <= 0.02f || (part.n == 1 && part.p[0].a <= 0.02f && part.p[0].z >= b->h - 0.02f)) {
        vec_free(&part);
        return;
    }
    if (!part.n)
        vec_push(&part, (struct Part){0, 0});
    BoxSlices* s = b->b.slices = xmalloc(sizeof *s + part.n * sizeof *s->s);
    s->n                       = (int)part.n;
    b->split                   = true;
    b->ox                      = b->ax;
    b->oy                      = b->ay;
    const Point p0             = ly_strip_shift(mc, y0);
    Rect all                   = {0};
    for (int i = 0; i < s->n; i++) {
        const f32 a = part.p[i].a, z = part.p[i].z;
        Point p = ly_strip_shift(mc, y0 + (a + z) / 2);
        p       = on_page(b, (Point){p.x - p0.x, p.y - p0.y});

        const f32 ca = a > 0.02f ? a : a - far, cz = z < b->h - 0.02f ? z : z + far;
        Rect full = {b->ax + p.x, b->ay + p.y, b->pw, b->ph}, seen, clip;
        if (!b->wm) {
            seen = (Rect){full.x, full.y + a, full.w, z - a};
            clip = (Rect){full.x - far, full.y + ca, full.w + 2 * far, cz - ca};
        } else {
            f32 x  = b->wm == 1 ? full.x + full.w - z : full.x + a,
                cx = b->wm == 1 ? full.x + full.w - cz : full.x + ca;
            seen   = (Rect){x, full.y, z - a, full.h};
            clip   = (Rect){cx, full.y - far, cz - ca, full.h + 2 * far};
        }
        s->s[i] = (BoxSlice){full, clip};
        all     = i ? join(all, seen) : seen;
    }
    vec_free(&part);
    for (int i = 0; i < s->n; i++) {
        s->s[i].full.x -= all.x;
        s->s[i].full.y -= all.y;
        s->s[i].clip.x -= all.x;
        s->s[i].clip.y -= all.y;
    }
    b->ax = all.x;
    b->ay = all.y;
    b->pw = all.w;
    b->ph = all.h;
}

/**
 * Move an out-of-flow box as the columns move cb and cut it; NULL means it is in no columns.
 * @param b (LBox*)
 * @param cb (const LBox*)
 * @return (void)
 */
void ly_strip_place(LBox* b, const LBox* cb) {
    drop_slices(b);
    b->strip = NULL;
    if (!cb)
        return;
    b->strip   = cb->strip;
    b->strip_y = cb->strip_y + b->ay - cb->oy;
    Point a = ly_strip_shift(cb->strip, cb->strip_y), z = ly_strip_shift(cb->strip, b->strip_y);
    b->ax += z.x - a.x;
    b->ay += z.y - a.y;
    if (!b->cols && !monolithic(b) && !ly_in_spanner(b->strip, b->strip_y))
        slice(b);
}

/**
 * Compute the rectangles of the column rules of a multi-column box.
 * @param b (LBox*)
 * @return (void)
 */
static void column_rules(LBox* b) {
    const Columns* c = b->cols;
    int n            = 0;
    if (b->b.kind == BOX_BLOCK && b->b.ext) {
        free(b->b.ext);
        b->b.ext = NULL;
    }
    if (b->b.kind != BOX_BLOCK || b->ls->col_rule_s < BS_DOTTED || b->ls->col_rule_w <= 0)
        return;
    for (int i = 0; i < c->n; i++)
        n += c->set[i].cols - 1;
    if (n <= 0 || n > 100000)
        return;
    ColumnRules* r = b->b.ext = xmalloc(sizeof *r + (size_t)n * sizeof *r->r);
    r->n                      = 0;
    const f32 cw = b->w - ly_edge_w(b) - b->sb.l - b->sb.r, w = b->ls->col_rule_w,
              gap = c->stride - c->width;
    for (int i = 0; i < c->n; i++)
        for (int k = 1; k < c->set[i].cols; k++) {
            f32 x = (f32)k * c->stride - gap / 2, h = c->set[i].rule;
            x            = ly_cx(b) + (ly_rtl(b) ? cw - x : x) - w / 2;
            Point p      = ly_phys(b, x, c->set[i].out, w, h);
            r->r[r->n++] = (Rect){p.x - b->ax, p.y - b->ay, b->wm ? h : w, b->wm ? w : h};
        }
}

/**
 * Accumulate the relative shifts of nested inline boxes; any reports whether one is shifted.
 * @param p (LBox*)
 * @param x (f32)
 * @param y (f32)
 * @param any (bool*)
 * @return (void)
 */
static void place_inlines(LBox* p, f32 x, f32 y, bool* any) {
    EACH_CHILD (c, p)
        if (c->b.kind == BOX_INLINE) {
            f32 dx, dy;
            relative_shift(c, &dx, &dy);
            c->acc_x = x + dx;
            c->acc_y = y + dy;
            if (c->acc_x != 0 || c->acc_y != 0 || c->b.cs->position == POS_STICKY)
                *any = true;
            c->seen       = false;
            const LBox* q = ly_container(c);
            c->ax         = q->ax;
            c->ay         = q->ay;
            c->pw = c->ph = 0;
            set_edges(c);
            Edges m = ly_physical(c->m, q->wm);
            c->b.mt = m.t;
            c->b.mr = m.r;
            c->b.mb = m.b;
            c->b.ml = m.l;
            place_inlines(c, c->acc_x, c->acc_y, any);
        }
}

/**
 * Return d plus the way from where a cut box is now to where it was laid out.
 * @param b (const LBox*)
 * @param d (Point)
 * @return (Point)
 */
static Point from_split_origin(const LBox* b, Point d) {
    return b->split && !b->wm ? (Point){d.x + (b->ox - b->ax), d.y + (b->oy - b->ay)} : d;
}

/**
 * Give b->b.lines the lines in the columns that hold them, or the lines as they were laid out.
 * @param b (LBox*)
 * @param strip (bool)
 * @return (void)
 */
static void place_lines(LBox* b, bool strip) {
    if (b->b.lines != b->own_lines) {
        free(b->b.lines);
        b->b.lines = b->own_lines;
    }
    b->b.lines_moved = strip && b->b.nlines;
    if (!b->b.lines_moved)
        return;
    b->b.lines = xmalloc((size_t)b->b.nlines * sizeof(Line));
    for (int i = 0; i < b->b.nlines; i++) {
        Line ln       = b->own_lines[i];
        const Point d = from_split_origin(b, strip_move(b, ln.y));
        ln.x += d.x;
        ln.y += d.y;
        ln.baseline += d.y;
        b->b.lines[i] = ln;
    }
}

/**
 * Return how far relative positioning moves a fragment of b, that of the inline boxes included.
 * @param f (const Frag*)
 * @return (Point)
 */
static Point relative_move(const Frag* f) {
    const LBox* o = LB(f->box);
    if (f->kind == FRAG_INLINE)
        return (Point){o->acc_x, o->acc_y};
    const LBox* p = ly_parent(o);
    Point d       = {0, 0};
    if (p->b.kind == BOX_INLINE)
        d = (Point){p->acc_x, p->acc_y};
    if (f->kind == FRAG_ATOMIC || f->kind == FRAG_BLOCK) {
        f32 rx, ry;
        relative_shift(o, &rx, &ry);
        d.x += rx;
        d.y += ry;
    }
    return d;
}

/**
 * Turn a fragment from b's own axes to physical ones, and move it to its column and position.
 * @param b (const LBox*)
 * @param f (Frag*)
 * @param strip (bool)
 * @param shifted (bool)
 * @return (void)
 */
static void place_frag(const LBox* b, Frag* f, bool strip, bool shifted) {
    if (b->wm) {
        const Point p = ly_phys(b, f->r.x, f->r.y, f->r.w, f->r.h);
        f->r          = (Rect){p.x - b->ax, p.y - b->ay, f->r.h, f->r.w};
        f->baseline   = b->wm == 1 ? (b->split ? b->h + b->ox - b->ax : b->pw) - f->baseline
                                   : f->baseline + (b->split ? b->ox - b->ax : 0);
    }
    Point d[2] = {{0, 0}, {0, 0}};
    if (strip) {
        const bool in_line = f->line < b->b.nlines;
        d[0]               = in_line ? ly_strip_move(b, b->own_lines[f->line].y) : (Point){0, 0};
        d[0]               = from_split_origin(b, d[0]);
    }
    if (shifted && LB(f->box) != b)
        d[1] = relative_move(f);
    for (int i = 0; i < 2; i++) {
        f->r.x += d[i].x;
        f->r.y += d[i].y;
        f->baseline += b->wm ? d[i].x : d[i].y;
    }
}

/**
 * Make a box, whose fragments lie in b, at least as large as fragment f of it.
 * @param b (const LBox*)
 * @param f (const Frag*)
 * @return (void)
 */
static void hold_frag(const LBox* b, const Frag* f) {
    LBox* o = LB(f->box);
    Rect r  = {b->ax + f->r.x, b->ay + f->r.y, f->r.w, f->r.h};
    if (o->seen && (f->kind == FRAG_INLINE || o->b.kind == BOX_TEXT))
        r = join((Rect){o->ax, o->ay, o->pw, o->ph}, r);
    o->seen = true;
    o->ax   = r.x;
    o->ay   = r.y;
    o->pw   = r.w;
    o->ph   = r.h;
}

/**
 * Put the lines and fragments of a container in physical place and size its inline boxes.
 * @param b (LBox*)
 * @return (void)
 */
static void place_frags(LBox* b) {
    bool shifted = false;
    place_inlines(b, 0, 0, &shifted);
    EACH_CHILD (c, b)
        if (c->b.cs->position == POS_RELATIVE && c->b.kind != BOX_TEXT)
            shifted = true;
    for (int i = 0; i < b->b.nfrags && !shifted; i++)
        shifted =
            b->lfrags[i].kind == FRAG_ATOMIC && b->lfrags[i].box->cs->position == POS_RELATIVE;
    const bool strip = b->cols || b->split;
    place_lines(b, strip);
    if (b->b.frags != b->lfrags) {
        free(b->b.frags);
        b->b.frags = b->lfrags;
    }
    if (shifted || b->wm || strip) {
        b->b.frags = xmalloc((size_t)b->b.nfrags * sizeof(Frag));
        memcpy(b->b.frags, b->lfrags, (size_t)b->b.nfrags * sizeof(Frag));
    }
    for (int i = 0; i < b->b.nfrags; i++) {
        Frag* f = &b->b.frags[i];
        place_frag(b, f, strip, shifted);
        if (f->kind == FRAG_INLINE && LB(f->box) != b)
            hold_frag(b, f);
    }
    for (int i = 0; b->ifc && i < b->ifc->n; i++)
        if (b->ifc->items[i].type == IT_BR && b->ifc->items[i].box->b.kind == BOX_BR) {
            LBox* t = b->ifc->items[i].box;
            t->seen = false;
            t->pw = t->ph = 0;
        }
    for (size_t i = 0; i < b->ifc_texts.n; i++) {
        LBox* t = b->ifc_texts.p[i];
        t->seen = false;
        t->pw = t->ph = 0;
        t->ax         = b->ax;
        t->ay         = b->ay;
    }
    for (int i = 0; i < b->b.nfrags; i++)
        if (b->b.frags[i].kind == FRAG_TEXT)
            hold_frag(b, &b->b.frags[i]);
}

/**
 * An inline box that holds a block is as high as the block, and as wide as the container: the line
 * the block has for itself.
 * @param b (LBox*)
 * @return (void)
 */
static void adopt_blocks(LBox* b) {
    LBox *p = ly_parent(b), *c = ly_container(b);
    while (p && p->b.kind == BOX_INLINE) {
        Rect r       = {b->ax, b->ay, b->pw, b->ph};
        const Box* k = c ? &c->b : NULL;
        if (k && !c->wm && !b->strip) {
            r.x = c->ax + k->bl + k->pl + p->acc_x;
            r.w = MAX(0, c->pw - k->bl - k->pl - k->pr - k->br - k->sb_w);
        }
        if (p->seen)
            r = join((Rect){p->ax, p->ay, p->pw, p->ph}, r);
        p->seen = true;
        p->ax   = r.x;
        p->ay   = r.y;
        p->pw   = r.w;
        p->ph   = r.h;
        p       = ly_parent(p);
    }
}

/**
 * Compute the page position of an in-flow box or float whose container has been placed.
 * @param b (LBox*)
 * @return (void)
 */
static void place_one(LBox* b) {
    LBox *c = ly_container(b), *p = ly_parent(b);
    Point at = ly_phys(c, b->x, b->y, ly_pw(b), ly_ph(b));
    f32 dx, dy;
    b->pw = b->wm ? b->h : b->w;
    b->ph = b->wm ? b->w : b->h;
    relative_shift(b, &dx, &dy);
    if (p != c) {
        dx += p->acc_x;
        dy += p->acc_y;
    }
    drop_slices(b);
    b->strip = NULL;
    if (in_strip(c)) {
        Point d = ly_strip_move(c, b->y);
        dx += d.x;
        dy += d.y;
        b->strip   = c->cols ? c : c->strip;
        b->strip_y = (c->cols ? 0 : c->strip_y) + b->y;
    }
    b->ax = at.x + dx;
    b->ay = at.y + dy;
    if (b->strip && !b->cols && !monolithic(b) && !ly_in_spanner(b->strip, b->strip_y))
        slice(b);
    Edges m = ly_physical(b->m, c->wm);
    b->b.mt = m.t;
    b->b.mr = m.r;
    b->b.mb = m.b;
    b->b.ml = m.l;
}

/**
 * Move a box that was placed anew, and all in flow below it, to where its parent is now.
 * @param root (LBox*) it has its new place
 * @param by (Point) how far that is from the old one
 * @return (void)
 */
static void follow(LBox* root, Point by) {
    for (LBox* b = root; b;) {
        if (b->b.oof && b != root) {
            b = ly_walk_skip(b, root);
            continue;
        }
        if (b != root) {
            const LBox* p = ly_parent(b);
            b->ax         = p->ax + (b->b.x - b->stick_x);
            b->ay         = p->ay + (b->b.y - b->stick_y);
        }
        b->ov = b->b.overflow;
        b->ov.x += b->ax;
        b->ov.y += b->ay;
        b->ox += by.x;
        b->oy += by.y;
        b = ly_walk(b, root);
    }
}

/**
 * Place an in-flow box.
 * @param L (const Layout*)
 * @param b (LBox*)
 * @return (bool)
 */
static bool stays(const Layout* L, LBox* b) {
    const Rect was = {b->ax, b->ay, b->pw, b->ph};
    const LBox *p = ly_parent(b), *had = b->strip;
    const bool anon  = b->b.anonymous && b->b.kind == BOX_BLOCK,
               track = b->b.kind >= BOX_TABLE_SECTION && b->b.kind <= BOX_TABLE_ROW;
    place_one(b);
    if (p->touched && (anon || track || b->b.kind == BOX_TABLE_COL))
        b->touched = true;
    if (L->recommit || b->touched || b->child_touched || b->b.needs_layout ||
        b->b.child_needs_layout || had || b->strip || was.w != b->pw || was.h != b->ph)
        return false;
    if (was.x != b->ax || was.y != b->ay)
        follow(b, (Point){b->ax - was.x, b->ay - was.y});
    return true;
}

/**
 * Place a subtree whose root has its position, leaving out boxes that are out of flow and what
 * stays as it is.
 * @param L (Layout*)
 * @param root (LBox*)
 * @return (void)
 */
static void place_tree(Layout* L, LBox* root) {
    for (LBox* b = root; b;) {
        bool kept = false;
        if (b != root) {
            if (b->b.oof) {
                b = ly_walk_skip(b, root);
                continue;
            }
            if (b->b.kind == BOX_TEXT || b->b.kind == BOX_INLINE || b->b.kind == BOX_BR) {
                const LBox* c = ly_container(b);
                if (b->b.kind != BOX_INLINE && (c->ifc_dirty || (b->pw == 0 && b->ph == 0))) {
                    b->ax = c->ax;
                    b->ay = c->ay;
                    b->pw = b->ph = 0;
                }
                vec_push(&L->placed, b);
                b = ly_walk(b, root);
                continue;
            }
            kept = stays(L, b);
        }
        if (!kept) {
            set_edges(b);
            if (b->cols)
                column_rules(b);
            else if (b->b.kind == BOX_BLOCK && b->b.ext) {
                free(b->b.ext);
                b->b.ext = NULL;
            }
        }
        if (b != root && b->is_block_level && !b->b.is_float && ly_parent(b)->b.kind == BOX_INLINE)
            adopt_blocks(b);
        if (kept) {
            vec_push(&L->kept, b);
            b = ly_walk_skip(b, root);
            continue;
        }
        place_frags(b);
        vec_push(&L->placed, b);
        b = ly_walk(b, root);
    }
}

/**
 * Tell whether an overflow value cuts off overflow.
 * @param o (u8)
 * @return (bool)
 */
static bool clips(u8 o) { return o != OVF_VISIBLE; }

/**
 * Join the padding around the margin boxes of all items into b->ov, for a flex or lanes container.
 * @param b (LBox*)
 * @return (void)
 */
static void item_overflow(LBox* b) {
    f32 x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    EACH_CHILD (c, b)
        if (!c->b.oof) {
            x0 = MIN(x0, c->x - c->m.l);
            x1 = MAX(x1, c->x + ly_pw(c) + c->m.r);
            y0 = MIN(y0, c->y - c->m.t);
            y1 = MAX(y1, c->y + ly_ph(c) + c->m.b);
        }
    if (!(x1 >= x0 && y1 >= y0))
        return;
    x0 -= b->pad.l;
    x1 += b->pad.r;
    y0 -= b->pad.t;
    y1 += b->pad.b;
    const Point at = ly_phys(b, x0, y0, x1 - x0, y1 - y0);
    Rect all       = {at.x, at.y, b->wm ? y1 - y0 : x1 - x0, b->wm ? x1 - x0 : y1 - y0};
    const Rect pb  = b->ov;
    if (ly_scrolls_left(b))
        all.w = MIN(all.x + all.w, pb.x + pb.w) - all.x;
    else {
        const f32 d = MAX(0, pb.x - all.x);
        all.x += d;
        all.w -= d;
    }
    if (ly_scrolls_up(b))
        all.h = MIN(all.y + all.h, pb.y + pb.h) - all.y;
    else {
        const f32 d = MAX(0, pb.y - all.y);
        all.y += d;
        all.h -= d;
    }
    if (all.w > 0 && all.h > 0)
        b->ov = join(b->ov, all);
}

/**
 * Join a rectangle along the box's own axes into b->ov.
 * @param b (LBox*)
 * @param x (f32)
 * @param y (f32)
 * @param w (f32)
 * @param h (f32)
 * @return (void)
 */
static void join_flow_rect(LBox* b, f32 x, f32 y, f32 w, f32 h) {
    const Point p = ly_phys(b, x, y, w, h);
    b->ov         = join(b->ov, (Rect){p.x, p.y, b->wm ? h : w, b->wm ? w : h});
}

/**
 * Join the padding around the lines and the blocks in b into b->ov.
 * @param b (LBox*)
 * @return (void)
 */
static void content_overflow(LBox* b) {
    const Box* o           = &b->b;
    const ComputedStyle* s = o->cs;
    const bool flex = o->kind == BOX_FLEX, row = flex && s->flex_dir < 2;

    const bool rtl = ly_rtl(b) != (flex && (row ? s->flex_dir & 1 : s->flex_wrap == 2)),
               up  = flex && (row ? s->flex_wrap == 2 : s->flex_dir & 1);
    const f32 top = b->bor.t + b->sb.t, y1 = top + b->pad.t;
    f32 x0 = ly_cx(b), x1 = b->w - b->bor.r - b->sb.r - b->pad.r, y0 = y1;
    for (int k = 0; k < o->nlines; k++)
        if (rtl)
            x0 = MIN(x0, o->lines[k].x);
        else
            x1 = MAX(x1, o->lines[k].x + o->lines[k].w);
    EACH_CHILD (c, b)
        if (!c->b.oof && c->is_block_level) {
            y0 = MIN(y0, c->y - c->m.t);
            if (rtl)
                x0 = MIN(x0, c->x - c->m.l);
            else
                x1 = MAX(x1, c->x + ly_pw(c) + c->m.r);
        }
    x0 -= b->pad.l;
    x1 = MAX(x0, x1 + b->pad.r);
    join_flow_rect(b, x0, top, x1 - x0, b->content_h + b->pad.t + b->pad.b);
    if (up)
        join_flow_rect(b, x0, y0 - b->pad.t, x1 - x0, y1 - y0 + b->pad.t);
}

/**
 * Join the text in the lines of b to b->ov.
 * @param b (LBox*)
 * @return (void)
 */
static void text_overflow(LBox* b) {
    const Box* o = &b->b;
    for (int k = 0; k < o->nfrags; k++) {
        const Frag* f = &o->frags[k];
        Rect r        = f->r;
        if (f->kind == FRAG_ELLIPSIS && f->line < o->nlines) {
            r.x = o->lines[f->line].x;
            r.w = o->lines[f->line].w;
        } else if (f->kind != FRAG_TEXT || (r.w <= 0 && r.h <= 0))
            continue;
        b->ov = join(b->ov, (Rect){b->ax + r.x, b->ay + r.y, r.w, r.h});
    }
}

/**
 * Set b->ov to what b itself overflows with: its padding box, its text, and in a scroll container
 * the padding after the content.
 * @param b (LBox*)
 * @return (void)
 */
static void own_overflow(LBox* b) {
    if (b->b.kind == BOX_INLINE || b->b.kind == BOX_TEXT || b->b.kind == BOX_BR) {
        b->ov = (Rect){b->ax, b->ay, b->pw, b->ph};
        return;
    }
    Box* o = &b->b;
    b->ov  = box_padding_rect(o);
    b->ov.x += b->ax;
    b->ov.y += b->ay;
    text_overflow(b);
    const bool closed = box_is_contained(o) && o->cs->contain & 4;
    if ((!closed && !ly_is_scroller(b)) || el_is(o->node, T_input))
        return;
    bool edges = b->pad.t || b->pad.r || b->pad.b || b->pad.l;
    for (LBox* k = LB(b->b.first); k && !edges; k = ly_next(k))
        edges = !k->b.oof && (k->m.r > 0 || k->m.b > 0 || k->m.l > 0);
    if (!edges)
        return;
    if ((o->kind == BOX_FLEX || (o->kind == BOX_GRID && o->cs->lanes)) && !b->is_control)
        item_overflow(b);
    else
        content_overflow(b);
}

static void settle_scroll(Layout* L, LBox* b);

/**
 * Return the overflow of a box as far as it is not cut in its own axes; r is its border box.
 * @param b (LBox*)
 * @param r (Rect)
 * @param cut_x (bool)
 * @param cut_y (bool)
 * @return (Rect)
 */
static Rect clipped_overflow(LBox* b, Rect r, bool cut_x, bool cut_y) {
    Rect o       = b->ov;
    const bool h = b->wm ? cut_y : cut_x, v = b->wm ? cut_x : cut_y;
    Rect k = r;
    if (h || v) {
        k = box_clip_edge(&b->b);
        k.x += r.x;
        k.y += r.y;
    }
    if (h) {
        o.x = MAX(o.x, k.x);
        o.w = MAX(0, MIN(b->ov.x + b->ov.w, k.x + k.w) - o.x);
    }
    if (v) {
        o.y = MAX(o.y, k.y);
        o.h = MAX(0, MIN(b->ov.y + b->ov.h, k.y + k.h) - o.y);
    }
    return o;
}

/**
 * Get a box with what it lets out of its overflow, on the page and transformed; false if empty.
 * @param b (LBox*)
 * @param out (Rect*)
 * @return (bool)
 */
static bool outer_overflow(LBox* b, Rect* out) {
    const ComputedStyle* s = b->b.cs;
    Rect r                 = {b->ax, b->ay, b->pw, b->ph};

    const bool contained = box_is_contained(&b->b), pc = contained && s->contain & 16,
               cut_x = pc || clips(b->ovf_x), cut_y = pc || clips(b->ovf_y),
               edges = b->ovf_x == OVF_CLIP && b->ovf_y == OVF_CLIP && !b->b.is_replaced;
    if (contained ? pc && !ly_is_scroller(b) : !cut_x || !cut_y || edges)
        r = join(r, clipped_overflow(b, r, cut_x, cut_y));
    *out = r;
    if (r.w <= 0 && r.h <= 0)
        return false;
    if (b->b.anonymous || b->b.kind == BOX_TABLE ||
        (!s->motion && !s->ntransform && !s->indiv_transform[0] && !s->indiv_transform[1] &&
         !s->indiv_transform[2]))
        return true;
    const Rect t = mat_rect(box_transform(&b->b), (Rect){r.x - b->ax, r.y - b->ay, r.w, r.h});
    *out         = (Rect){t.x + b->ax, t.y + b->ay, t.w, t.h};
    return true;
}

/**
 * Tell whether no scrolling of up leads to r: it lies wholly before the start.
 * @param up (LBox*)
 * @param r (Rect)
 * @return (bool)
 */
static bool out_of_reach(LBox* up, Rect r) {
    if (!ly_is_scroller(up))
        return false;
    const Rect q = box_padding_rect(&up->b);
    const f32 px = up->ax + q.x, py = up->ay + q.y;
    return (r.w > 0 && (ly_scrolls_left(up) ? r.x >= px + q.w : r.x + r.w <= px)) ||
           (r.h > 0 && (ly_scrolls_up(up) ? r.y >= py + q.h : r.y + r.h <= py));
}

/**
 * Join what a box overflows with, clipped and transformed, into that of the box around it.
 * @param L (const Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void pass_overflow(const Layout* L, LBox* b) {
    LBox* up = b->b.oof ? LB(b->b.cb) : ly_parent(b);
    const bool menu =
        up->is_control && el_is(up->b.node, T_select) && !ly_is_listbox((Element*)up->b.node);
    if (menu || b->b.kind == BOX_TEXT || b->b.kind == BOX_BR ||
        (b->b.oof && up == L->root && b->b.cs->position == POS_FIXED))
        return;
    if (b->b.kind == BOX_INLINE) {
        if (b->pw > 0 || b->ph > 0 || b->ov.w > 0)
            up->ov = join(up->ov, b->ov);
        return;
    }
    Rect r;
    if (!outer_overflow(b, &r) || out_of_reach(up, r))
        return;
    if (isfinite(r.x) && isfinite(r.y) && isfinite(r.w) && isfinite(r.h))
        up->ov = join(up->ov, r);
}

/**
 * Have the overflow of a box and of all it may pass overflow on to computed again.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void refill(Layout* L, LBox* b) {
    for (; b && !b->refilled; b = b->b.oof ? LB(b->b.cb) : ly_parent(b)) {
        b->refilled = true;
        vec_push(&L->placed, b);
        own_overflow(b);
    }
}

/**
 * Join in what the boxes that stay as they are let out into those whose overflow is made again.
 * @param L (Layout*)
 * @return (void)
 */
static void overflow_of_kept(Layout* L) {
    for (size_t i = 0; i < L->kept.n; i++)
        if (!L->kept.p[i]->refilled)
            pass_overflow(L, L->kept.p[i]);
    for (size_t i = L->nplaced; i < L->placed.n; i++)
        EACH_CHILD (c, L->placed.p[i])
            if (!c->b.oof && !c->refilled)
                pass_overflow(L, c);
    for (size_t i = 0; i < L->oofs.n; i++) {
        LBox* b = L->oofs.p[i];
        if (!b->refilled && LB(b->b.cb)->refilled)
            pass_overflow(L, b);
    }
}

/**
 * Compute the scrollable overflow of the boxes placed, from the leaves up, and settle scroll
 * offsets.
 * @param L (Layout*)
 * @return (void)
 */
static void overflow(Layout* L) {
    overflow_of_kept(L);
    const bool most = L->placed.n * 4 > L->order.n;
    if (!most)
        qsort(L->placed.p, L->placed.n, sizeof *L->placed.p, ly_by_order);
    else
        ly_order(L);
    LBox* const* list = most ? L->order.p : L->placed.p;
    const size_t n    = most ? L->order.n : L->placed.n;
    for (size_t i = n; i-- > 1;) {
        ly_ahead(L->order.p, L->order.n, most ? i - 6 : L->order.n);
        LBox* b = list[i];
        if (!b->refilled)
            continue;
        b->refilled = false;
        pass_overflow(L, b);
        b->b.overflow = (Rect){b->ov.x - b->ax, b->ov.y - b->ay, b->ov.w, b->ov.h};
        settle_scroll(L, b);
    }
    L->root->refilled   = false;
    L->root->b.overflow = L->root->ov;
    settle_scroll(L, L->root);
}

/**
 * After a box got another transform: compute again what the boxes around it overflow with, as far
 * out as that changes.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (bool) false when a scroll range changes: then all has to be placed again
 */
static bool turn(Layout* L, LBox* b) {
    while (b != L->root) {
        LBox* up      = b->b.oof ? LB(b->b.cb) : ly_parent(b);
        const Rect at = {up->ov.x - up->ax, up->ov.y - up->ay, up->ov.w, up->ov.h};
        own_overflow(up);
        for (LBox* k = LB(up->b.first); k; k = ly_next(k))
            if (!k->b.oof)
                pass_overflow(L, k);
        for (size_t i = 0; i < L->oofs.n; i++)
            if (L->oofs.p[i]->b.cb == &up->b)
                pass_overflow(L, L->oofs.p[i]);
        const Rect now = {up->ov.x - up->ax, up->ov.y - up->ay, up->ov.w, up->ov.h};
        if (!memcmp(&now, &at, sizeof now))
            return true;
        if (ly_is_scroller(up))
            return false;
        up->b.overflow = now;
        b              = up;
    }
    return true;
}

/**
 * Settle the overflow around all boxes that got another transform, and forget them.
 * @param L (Layout*)
 * @param moot (bool) there will be a layout anyway
 * @return (bool) false when one has to be done; they are marked for it then
 */
bool ly_turned(Layout* L, bool moot) {
    bool ok = !moot && !(L->anchored && L->turned.n) && L->turned.n <= 32;
    for (size_t i = 0; i < L->turned.n && ok; i++)
        ok = turn(L, L->turned.p[i]);
    for (size_t i = 0; i < L->turned.n && !ok; i++)
        ly_touch(L->turned.p[i]);
    L->turned.n = 0;
    return ok;
}

/**
 * Return the nearest scroll container that moves b, or NULL.
 * @param b (const LBox*)
 * @return (LBox*)
 */
LBox* ly_scroller_of(const LBox* b) {
    for (LBox* p = b->b.oof ? LB(b->b.cb) : ly_parent(b); p;
         p       = p->b.oof ? LB(p->b.cb) : ly_parent(p))
        if (ly_is_scroller(p))
            return p;
    return NULL;
}

/**
 * The scroll container that sticky insets along one physical axis refer to.
 * @param b (const LBox*)
 * @param y (bool)
 * @param fixed (bool*)
 * @return (LBox*)
 */
LBox* ly_scroller_along(const LBox* b, bool y, bool* fixed) {
    *fixed = false;
    for (LBox* p = ly_parent(b); p; p = p->b.oof ? LB(p->b.cb) : ly_parent(p)) {
        const u8 o = y != (p->wm != 0) ? p->ovf_y : p->ovf_x;
        if (p->b.kind == BOX_VIEWPORT || o == OVF_HIDDEN || o >= OVF_SCROLL)
            return p;
        if (p->b.oof && p->b.cs->position == POS_FIXED)
            *fixed = true;
    }
    return NULL;
}

/**
 * Tell whether b is a or below it.
 * @param b (const LBox*)
 * @param a (const LBox*)
 * @return (bool)
 */
static bool inside(const LBox* b, const LBox* a) {
    while (b && b != a)
        b = ly_parent(b);
    return b != NULL;
}

/**
 * One axis of a sticky box, in page coordinates: at `at`, `size` long, between the insets a and b
 * of the scrollport [v, vz], kept in [k, kz].
 * @param at (f32)
 * @param size (f32)
 * @param a (Len)
 * @param b (Len)
 * @param v (f32)
 * @param vz (f32)
 * @param k (f32)
 * @param kz (f32)
 * @param rev (bool)
 * @return (f32)
 */
static f32 stick_axis(f32 at, f32 size, Len a, Len b, f32 v, f32 vz, f32 k, f32 kz, bool rev) {
    f32 d = 0;
    for (int i = 0; i < 2; i++) {
        const bool high = (i == 0) != rev;
        if (len_is_auto(high ? b : a))
            continue;
        if (high) {
            const f32 over = at + d + size - (vz - len_resolve(b, vz - v));
            if (over > 0)
                d -= MIN(over, MAX(0, at + d - k));
        } else {
            const f32 under = v + len_resolve(a, vz - v) - (at + d);
            if (under > 0)
                d += MIN(under, MAX(0, kz - (at + d + size)));
        }
    }
    return d;
}

/**
 * Return how far a box is moved in one axis by its own shift and those of the boxes it is in.
 * @param b (const LBox*)
 * @param y (bool)
 * @return (f32)
 */
static f32 stuck_by(const LBox* b, bool y) {
    f32 d = 0;
    for (; b; b = ly_parent(b))
        d += y ? b->stick_y : b->stick_x;
    return d;
}

/**
 * Return how far a sticky box shifts in one axis; above, around: shifts of the boxes it is in.
 * @param b (const LBox*)
 * @param c (const LBox*)
 * @param y (bool)
 * @param above (f32)
 * @param around (f32)
 * @param scroll (const f32*) as if its scroll container were scrolled there; NULL: as it is
 * @return (f32)
 */
static f32 sticky_shift(const LBox* b, const LBox* c, bool y, f32 above, f32 around,
                        const f32* scroll) {
    const Len *i = b->b.cs->inset, *mg = b->b.cs->margin;
    const bool rtl = c->b.cs->direction == 1;
    const Len lo = i[y ? SIDE_TOP : SIDE_LEFT], hi = i[y ? SIDE_BOTTOM : SIDE_RIGHT];
    bool fixed;
    const LBox* s = len_is_auto(lo) && len_is_auto(hi) ? NULL : ly_scroller_along(b, y, &fixed);
    if (!s)
        return 0;
    const Rect v  = box_padding_rect((Box*)(uintptr_t)&s->b);
    f32 v0        = stuck_by(s, y);
    const f32 off = scroll ? *scroll : y ? s->b.scroll_y : s->b.scroll_x;
    v0 += (y ? v.y + s->ay : v.x + s->ax) + (fixed ? 0 : off);
    Rect k = box_content_rect((Box*)(uintptr_t)&c->b);
    k.x += c->ax;
    k.y += c->ay;
    if (ly_is_scroller(c)) {
        const Box* q  = &c->b;
        const Rect in = {c->ov.x + q->pl, c->ov.y + q->pt, MAX(0, c->ov.w - q->pl - q->pr),
                         MAX(0, c->ov.h - q->pt - q->pb)};
        k             = join(k, in);
    }
    const f32 m0 = len_is_auto(mg[y ? SIDE_TOP : SIDE_LEFT]) ? 0
                   : y                                       ? b->b.mt
                                                             : b->b.ml,
              m1 = len_is_auto(mg[y ? SIDE_BOTTOM : SIDE_RIGHT]) ? 0
                   : y                                           ? b->b.mb
                                                                 : b->b.mr;
    const f32 k0 = (y ? k.y : k.x) + around, kz = k0 + (y ? k.h : k.w);
    return stick_axis((y ? b->ay : b->ax) + above, y ? b->ph : b->pw, lo, hi, v0,
                      v0 + (y ? v.h : v.w), k0 + m0, kz - m1, y ? c->wm && rtl : !c->wm && rtl);
}

/**
 * Return the box that a sticky box stays in.
 * @param b (const LBox*)
 * @return (LBox*) or NULL
 */
static LBox* keeper(const LBox* b) {
    LBox* c = ly_container(b);
    if (b->b.kind == BOX_TABLE_CELL || b->b.kind == BOX_TABLE_ROW || b->b.kind == BOX_TABLE_SECTION)
        while (c && c->b.kind != BOX_TABLE && ly_parent(c))
            c = ly_parent(c);
    return c;
}

/**
 * Return how far sticky boxes would move a box if a scroll container around it were scrolled.
 * @param b (const LBox*)
 * @param s (const LBox*) the scroll container
 * @param y (bool)
 * @param scroll (f32) the scroll offset in that axis
 * @return (f32)
 */
f32 ly_stuck_at(const LBox* b, const LBox* s, bool y, f32 scroll) {
    const LBox* in[32];
    f32 moved[32], all = stuck_by(s, y);
    int n = 0;
    for (; b && b != s; b = ly_parent(b))
        if (b->b.cs->position == POS_STICKY && n < (int)ARRAY_LEN(in))
            in[n++] = b;
    for (int i = n; i-- > 0;) {
        const LBox* c = keeper(in[i]);
        bool fixed;
        moved[i] = y ? in[i]->stick_y : in[i]->stick_x;
        if (c && ly_scroller_along(in[i], y, &fixed) == s) {
            f32 around = all;
            for (int k = i + 1; k < n && inside(in[k], c) && in[k] != c; k++)
                around -= moved[k];
            moved[i] = sticky_shift(in[i], c, y, all, around, &scroll);
        }
        all += moved[i];
    }
    return all;
}

/**
 * Shift one sticky box, and the fragments of an inline one, to where scrolling wants it.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void stick(Layout* L, LBox* b) {
    const LBox* c = keeper(b);
    if (!c)
        return;
    const LBox* up = ly_parent(b);
    const f32 ax = stuck_by(up, false), ay = stuck_by(up, true);
    const LBox* cb = b->b.oof ? LB(b->b.cb) : c;
    const f32 cx = stuck_by(cb, false), cy = stuck_by(cb, true);
    const f32 sx = b->b.oof ? cx - ax : sticky_shift(b, c, false, ax, cx, NULL),
              sy = b->b.oof ? cy - ay : sticky_shift(b, c, true, ay, cy, NULL);
    const f32 dx = sx - b->stick_x, dy = sy - b->stick_y;
    b->stick_x = sx;
    b->stick_y = sy;
    if (dx == 0 && dy == 0)
        return;
    b->b.x += dx;
    b->b.y += dy;
    if (b->b.kind != BOX_INLINE)
        return;
    L->tree_version++;
    L->version++;
    LBox* lines = ly_container(b);
    if (lines->b.frags != lines->lfrags)
        for (int n = 0; n < lines->b.nfrags; n++) {
            Frag* f = &lines->b.frags[n];
            if (LB(f->box) == lines || !inside(LB(f->box), b))
                continue;
            f->r.x += dx;
            f->r.y += dy;
            f->baseline += lines->wm ? dx : dy;
        }
}

/**
 * Return the sides at which a sticky box is held in view, as bits 1 << SIDE_*.
 * @param b (const Box*)
 * @return (u8)
 */
u8 box_stuck_sides(const Box* b) {
    const f32 x = ((const LBox*)b)->stick_x, y = ((const LBox*)b)->stick_y;
    return (u8)((y > 0) << SIDE_TOP | (x < 0) << SIDE_RIGHT | (y < 0) << SIDE_BOTTOM |
                (x > 0) << SIDE_LEFT);
}

/**
 * Update the sticky boxes inside a scroll container, or all of them when it is NULL.
 * @param L (Layout*)
 * @param scroller (LBox*)
 * @return (void)
 */
void ly_stick(Layout* L, LBox* scroller) {
    for (size_t i = 0; i < L->sticky.n; i++) {
        LBox* b = L->sticky.p[i];
        bool in = !scroller;
        for (LBox* p = ly_parent(b); p && !in; p = ly_parent(p))
            in = p == scroller;
        if (in)
            stick(L, b);
    }
}

/**
 * Limit the scroll offset of a box to its range, asking the host for it the first time.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void settle_scroll(Layout* L, LBox* b) {
    if (!ly_is_scroller(b)) {
        b->b.scroll_x = b->b.scroll_y = 0;
        return;
    }
    f32 x = b->b.scroll_x, y = b->b.scroll_y, mx, my;
    if (!b->scroll_known) {
        b->scroll_known = true;
        Element* e      = b == L->root ? doc_element(L->doc) : as_el(b->b.node);
        if (e && !b->b.pseudo && L->hooks.scroll) {
            x = L->hooks.scroll(L->hooks.ud, e, 0);
            y = L->hooks.scroll(L->hooks.ud, e, 1);
        }
    }
    box_scroll_range(&b->b, &mx, &my);
    b->b.scroll_x           = ly_scrolls_left(b) ? CLAMP(x, 0 - mx, 0) : CLAMP(x, 0, mx);
    b->b.scroll_y           = ly_scrolls_up(b) ? CLAMP(y, 0 - my, 0) : CLAMP(y, 0, my);
    const bool top          = b == L->root;
    Element* own            = top ? doc_element(L->doc) : b->b.pseudo ? NULL : as_el(b->b.node);
    const ComputedStyle* cs = own ? own->style : NULL;
    if (cs && cs->scroll_snap_type & 7 && L->hooks.snapper)
        L->hooks.snapper(L->hooks.ud, top ? NULL : own);
}

/**
 * Set the public position of a box, from its parent.
 * @param b (LBox*)
 * @return (void)
 */
static void set_place(LBox* b) {
    const LBox* p = ly_parent(b);
    b->b.x        = b->ax - (p ? p->ax : 0) + b->stick_x;
    b->b.y        = b->ay - (p ? p->ay : 0) + b->stick_y;
}

/**
 * Store the results of a box that has been placed in its public part.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
static void publish(Layout* L, LBox* b) {
    Box* o          = &b->b;
    const f32 was_w = o->w, was_h = o->h;
    b->stick_x = b->stick_y = 0;
    set_place(b);
    o->w             = b->pw;
    o->h             = b->ph;
    o->baseline      = b->wm ? NAN : b->base1;
    o->last_baseline = b->wm ? NAN : b->base2;
    o->needs_layout = o->child_needs_layout = b->own_dirty = false;
    b->touched = b->child_touched = false;
    b->refilled                   = true;
    own_overflow(b);
    if (o->is_replaced && L->hooks.resized && is_el(o->node) && (was_w != o->w || was_h != o->h)) {
        Rect c = box_content_rect(o);
        L->hooks.resized(L->hooks.ud, (Element*)o->node, c.w, c.h);
    }
}

/**
 * qsort order of boxes out of flow: those of the top layer last, as they may stand beside any other
 * one.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_layer(const void* a, const void* b) {
    const LBox *x = *(LBox* const*)a, *y = *(LBox* const*)b;
    const u32 at = ly_top_order(x), of = ly_top_order(y);
    return at != of ? (at < of ? -1 : 1) : x->order < y->order ? -1 : x->order > y->order;
}

/**
 * Lay out and place all boxes that are out of flow; those that changed also change the overflow of
 * the boxes around them, which are left to refill().
 * @param L (Layout*)
 * @return (void)
 */
static void place_oofs(Layout* L) {
    VEC(LBox*) all = {0};
    bool top       = false;
    for (size_t i = 0; i < L->oofs.n; i++)
        top |= ly_in_top_layer(L->oofs.p[i]);
    for (size_t i = 0; top && i < L->oofs.n; i++)
        vec_push(&all, L->oofs.p[i]);
    if (top)
        qsort(all.p, all.n, sizeof *all.p, by_layer);
    for (size_t i = 0; i < L->oofs.n; i++) {
        LBox* b        = top ? all.p[i] : L->oofs.p[i];
        const Rect was = {b->ax, b->ay, b->pw, b->ph};
        const bool cut = b->strip != NULL;
        if (b->b.needs_layout || b->b.child_needs_layout)
            ly_settle(L, b);
        ly_oof(L, b);
        if (L->recommit || cut || b->strip || b->touched || b->child_touched || b->b.needs_layout ||
            b->b.child_needs_layout || was.x != b->ax || was.y != b->ay || was.w != b->pw ||
            was.h != b->ph)
            place_tree(L, b);
        else
            vec_push(&L->kept, b);
    }
    vec_free(&all);
}

/**
 * Turn the results of layout into the public geometry of the boxes, out-of-flow ones included, as
 * far as something changed.
 * @param L (Layout*)
 * @return (void)
 */
void ly_commit(Layout* L) {
    L->version++;
    L->tree_version++;
    LBox* vp = L->root;
    vp->ax = vp->ay = 0;
    vp->pw          = L->vw;
    vp->ph          = L->vh;
    L->placed.n = L->kept.n = 0;
    L->anchors_known = L->follows = L->anchored = false;
    place_tree(L, vp);
    place_oofs(L);
    for (size_t i = 0; i < L->placed.n; i++) {
        ly_ahead(L->placed.p, L->placed.n, i + 6);
        publish(L, L->placed.p[i]);
    }
    for (size_t i = 0; i < L->kept.n; i++)
        set_place(L->kept.p[i]);
    L->nplaced = L->placed.n;
    for (size_t i = 0; i < L->nplaced; i++)
        if (L->placed.p[i]->b.oof)
            refill(L, LB(L->placed.p[i]->b.cb));
    L->dirty = L->recommit = false;
    overflow(L);
    ly_stick(L, NULL);
}
