#include "internal.h"

enum { MAX_NESTED = 400 };

/**
 * Set the canvas matrix, snapping grid and cull rectangle for a layer space, m mapping to the page.
 * @param p (Painter*)
 * @param m (Mat)
 * @return (void)
 */
void pt_set_space(Painter* p, Mat m) {
    Mat k = mat_mul(p->base, m);
    p->m  = m;
    canvas_set_transform(p->c, k);
    f32 s   = hypotf(p->base.a, p->base.b);
    p->snap = k.b == 0 && k.c == 0 && k.a > 0 && k.d > 0
                  ? (Snap){k.a, k.d, k.e, k.f}
                  : (Snap){s > 0 ? s : 1, s > 0 ? s : 1, 0, 0};
    p->cull = pt_grow(canvas_clip_bounds(p->c), 1);
}

/**
 * Clip the canvas to what b shows of its content, its border box being at x, y.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void clip_box(Painter* p, const Box* b, f32 x, f32 y) {
    bool cx, cy;
    f32 r[BOX_CORNERS];
    if (!pt_used_overflow(b, &cx, &cy))
        return;
    Rect k    = pt_snap(p, pt_at(pt_clip_rect(b, cx, cy), x, y));
    Path edge = {0};
    if (cx && cy && b->cs->border_shape &&
        pt_bshape_clip(p, b, pt_snap(p, (Rect){x, y, b->w, b->h}), &edge)) {
        if (edge.pts.n)
            canvas_clip_path(p->c, &edge, false);
        else
            canvas_clip_rect(p->c, (Rect){0});
        path_free(&edge);
    } else if (cx && cy && pt_radii(b, r)) {
        const Rect o = pt_snap(p, (Rect){x, y, b->w, b->h});
        Path q       = {0};
        box_path(&q, o, r,
                 (f32[4]){k.y - o.y, o.x + o.w - k.x - k.w, o.y + o.h - k.y - k.h, k.x - o.x});
        canvas_clip_path(p->c, &q, false);
        path_free(&q);
    } else
        canvas_clip_rect(p->c, k);
}

/**
 * Apply the clips from have to want, the outermost first; those around p->root are on already.
 * @param p (Painter*)
 * @param have (const PClip*)
 * @param want (const PClip*)
 * @return (void)
 */
static void apply_clips(Painter* p, const PClip* have, const PClip* want) {
    if (want == have || !want || !pt_within(p->t, want->b, p->root))
        return;
    apply_clips(p, have, want->up);
    pt_set_space(p, pt_space(p->t, want->b, p->root, p->vsx, p->vsy));
    if (want->rect)
        canvas_clip_rect(p->c, pt_snap(p, want->r));
    else
        clip_box(p, want->b, 0, 0);
}

typedef void Phase(Painter* p, PBox* q, f32 x, f32 y);
#define EACH_KID(k, q)                                                                             \
    for (PBox* k = (q) + 1, *e_ = p->t->v + (q)->end; k < e_; k = p->t->v + k->end)

/**
 * Run a phase on the content of q, clipped to q and moved by its scroll.
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @param f (Phase*)
 * @return (void)
 */
static void inside(Painter* p, PBox* q, f32 x, f32 y, Phase* f) {
    const Box* b = q->b;
    if (!(q->flags & PB_CLIPS)) {
        f(p, q, x, y);
        return;
    }
    if (!(q->flags & PB_SPILL)) {
        f(p, q, x, y);
        return;
    }
    Rect cull = p->cull;
    canvas_save(p->c);
    clip_box(p, b, x, y);
    p->cull = rect_intersect(cull, pt_grow(canvas_clip_bounds(p->c), 1));
    if (!rect_empty(p->cull))
        f(p, q, x - b->scroll_x, y - b->scroll_y);
    canvas_restore(p->c);
    p->cull = cull;
}

/**
 * css-tables 3.7: the background of a row or a row group shows in its cells only, but is positioned
 * in the whole.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param cs (const ComputedStyle*)
 * @param q (const Box*)
 * @param x (f32)
 * @param y (f32)
 * @param g (const BoxGeom*)
 * @return (void)
 */
static void behind_cells(Painter* p, const Box* b, const ComputedStyle* cs, const Box* q, f32 x,
                         f32 y, const BoxGeom* g) {
    for (const Box* c = q->first; c; c = c->next) {
        const f32 cx = x + c->x, cy = y + c->y;
        if (c->kind != BOX_TABLE_CELL) {
            if (c->kind == BOX_TABLE_ROW && q->kind == BOX_TABLE_SECTION)
                behind_cells(p, b, cs, c, cx, cy, g);
            continue;
        }
        const Rect r = pt_snap(p, (Rect){cx, cy, c->w, c->h});
        if (rect_empty(r) || !pt_meets(p->cull, r) || pt_hidden_cell(c))
            continue;
        canvas_save(p->c);
        canvas_clip_rect(p->c, r);
        pt_decorate(p, b, cs, g, true);
        canvas_restore(p->c);
    }
}

/**
 * Paint the native look of the control e in the border box r of b; false when it has none.
 * @param p (Painter*)
 * @param e (Element*)
 * @param b (const Box*)
 * @param r (Rect)
 * @return (bool)
 */
static bool control_look(Painter* p, Element* e, const Box* b, Rect r) {
    ControlLook look;
    if (p->h && p->h->control)
        return p->h->control(p->h->ud, e, (Box*)(uintptr_t)b, p->c, r);
    paint_control_look(e, b, &look);
    return paint_control(p->c, e, b, r, &look);
}

/**
 * Paint what a control without its native look shows inside its box, within the round corners.
 * @param p (Painter*)
 * @param e (Element*)
 * @param b (const Box*)
 * @param g (const BoxGeom*)
 * @return (void)
 */
static void control_inside(Painter* p, Element* e, const Box* b, const BoxGeom* g) {
    ControlLook look;
    if (p->h && p->h->control_look)
        p->h->control_look(p->h->ud, e, b, &look);
    else
        paint_control_look(e, b, &look);
    Path pad = {0};
    pt_box_path(&pad, g, 1);
    canvas_save(p->c);
    canvas_clip_path(p->c, &pad, false);
    paint_control_inside(p->c, e, b, g->border, &look);
    canvas_restore(p->c);
    path_free(&pad);
}

/**
 * Paint the background, borders and native look of b as one piece with the border box r.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param r (Rect)
 * @return (void)
 */
static void whole_decor(Painter* p, const Box* b, Rect r) {
    const f32 x = r.x, y = r.y;
    BoxGeom g = pt_geom(p, b, r, true, true);
    if (b->kind == BOX_TABLE_ROW || b->kind == BOX_TABLE_SECTION) {
        ComputedStyle cs = *b->cs;
        cs.nbox_shadow   = 0;
        pt_shadow(p, b->cs, &g, false);
        behind_cells(p, b, &cs, b, x, y, &g);
        pt_shadow(p, b->cs, &g, true);
        return;
    }
    if (b->kind == BOX_TABLE_COL)
        return;
    Element* e = b->pseudo && b->pseudo != PSEUDO_SLIDER_THUMB + 1 ? NULL : as_el(b->node);
    ControlLook look;
    if (b->pseudo == PSEUDO_FILE_BUTTON + 1 && b->cs->appearance && !b->cs->author_box &&
        is_el(b->node)) {
        paint_control_look((const Element*)b->node, b, &look);
        paint_button(p->c, g.border, b->cs, look.state & LOOK_DISABLED);
        return;
    }
    if (e && b->cs->appearance && !b->anonymous && control_look(p, e, b, g.border))
        return;
    pt_decorate(p, b, b->cs, &g, b != p->t->canvas);
    if (e && !b->anonymous && paint_has_inside(e, b->cs))
        control_inside(p, e, b, &g);
    if (e && b->cs->appearance && el_is(b->node, T_select) && b->cs->author_box &&
        !b->is_replaced && !el_has(e, A_multiple))
        paint_select_arrow(p->c, g.border, b->cs, 0);
}

/**
 * Paint what q shows of its own at x, y, once or for each piece of a sliced box.
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void own_decor(Painter* p, PBox* q, f32 x, f32 y) {
    const Box* b = q->b;
    if (!(q->flags & PB_DECOR) || p->text_only || !pt_visible(b) || pt_hidden_cell(b))
        return;
    if (!b->slices) {
        whole_decor(p, b, (Rect){x, y, b->w, b->h});
        if (b->kind == BOX_BLOCK && b->ext)
            pt_column_rules(p, b, x, y);
        return;
    }
    for (int i = 0; i < b->slices->n; i++) {
        const BoxSlice* s = &b->slices->s[i];
        const Rect clip   = pt_snap(p, pt_at(s->clip, x, y));
        if (!pt_meets(p->cull, clip))
            continue;
        canvas_save(p->c);
        canvas_clip_rect(p->c, clip);
        whole_decor(p, b, pt_at(s->full, x, y));
        canvas_restore(p->c);
    }
}

/**
 * Paint backgrounds and borders of the in-flow blocks inside q (CSS 2 appendix E, step 4).
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void blocks(Painter* p, PBox* q, f32 x, f32 y) {
    EACH_KID (k, q) {
        if (k->flags & (PB_LAYER | PB_FLOAT | PB_ATOMIC) || !(k->flags & PB_BLOCKS))
            continue;
        f32 kx = x + k->x, ky = y + k->y;
        if (!pt_meets(p->cull, pt_at(k->ink, kx, ky)))
            continue;
        own_decor(p, k, kx, ky);
        if (k->b->kind == BOX_TABLE)
            pt_table_columns(p, k->b, kx, ky);
        inside(p, k, kx, ky, blocks);
        if (k->b->kind == BOX_TABLE)
            pt_table_edges(p, k->b, kx, ky);
    }
}

/**
 * Paint the floats inside q, each as a whole (CSS 2 appendix E, step 5).
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void floats(Painter* p, PBox* q, f32 x, f32 y) {
    EACH_KID (k, q) {
        if (k->flags & (PB_LAYER | PB_ATOMIC) || !(k->flags & (PB_FLOAT | PB_FLOATS)))
            continue;
        f32 kx = x + k->x, ky = y + k->y;
        if (!pt_meets(p->cull, pt_at(k->ink, kx, ky)))
            continue;
        if (k->flags & PB_FLOAT)
            pt_subtree(p, k, kx, ky);
        else
            inside(p, k, kx, ky, floats);
    }
}

/**
 * Return the layer box or container that paints a fragment; NULL when it is a layer itself.
 * @param f (const Frag*)
 * @param cont (const Box*)
 * @return (const Box*)
 */
const Box* pt_owner(const Frag* f, const Box* cont) {
    const Box* b = f->box;
    if (f->kind == FRAG_ATOMIC || f->kind == FRAG_BLOCK) {
        if (pt_box(b)->flags & PB_LAYER)
            return NULL;
        b = b->parent;
    }
    while (b && b != cont && !(pt_box(b)->flags & PB_LAYER))
        b = b->parent;
    return b;
}

/**
 * Get the geometry of piece i of an inline box; with layers, the extent of all pieces joined.
 * @param p (Painter*)
 * @param cont (const Box*)
 * @param i (int)
 * @param layers (bool)
 * @param x (f32)
 * @param y (f32)
 * @return (BoxGeom)
 */
static BoxGeom inline_geom(Painter* p, const Box* cont, int i, bool layers, f32 x, f32 y) {
    const Frag* f = &cont->frags[i];
    bool rtl      = f->box->cs->direction == 1;
    BoxGeom g =
        pt_geom(p, f->box, pt_at(f->r, x, y), rtl ? f->last : f->first, rtl ? f->first : f->last);
    g.cont = cont;
    g.cx   = x;
    g.cy   = y;
    if (layers && !(f->first && f->last) &&
        !str_eq(style_text(f->box->cs, PROP_box_decoration_break), S("clone"))) {
        f32 before = 0, all = 0;
        for (int k = 0; k < cont->nfrags; k++)
            if (cont->frags[k].kind == FRAG_INLINE && cont->frags[k].box == f->box) {
                if (k < i)
                    before += cont->frags[k].r.w;
                all += cont->frags[k].r.w;
            }
        g.whole.x -= rtl ? all - before - f->r.w : before;
        g.whole.w = all;
    }
    return g;
}

static void fg(Painter* p, PBox* q, f32 x, f32 y);

/**
 * Paint fragment i of b, whose border box is at x, y: text, inline box or what it holds.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param i (int)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void frag(Painter* p, const Box* b, int i, f32 x, f32 y) {
    const Frag* f = &b->frags[i];
    switch (f->kind) {
    case FRAG_ATOMIC: {
        PBox* k = pt_box(f->box);
        if (pt_meets(p->cull, pt_at(k->ink, x + f->r.x, y + f->r.y)))
            pt_subtree(p, k, x + f->r.x, y + f->r.y);
        break;
    }
    case FRAG_BLOCK: {
        PBox* k = pt_box(f->box);
        if (!(k->flags & PB_FLOAT) && k->flags & PB_FG &&
            pt_meets(p->cull, pt_at(k->ink, x + f->r.x, y + f->r.y)))
            fg(p, k, x + f->r.x, y + f->r.y);
        break;
    }
    case FRAG_INLINE: {
        const ComputedStyle* cs = f->cs ? f->cs : f->box->cs;
        if (p->text_only || !pt_visible(f->box))
            break;
        if (f->box == b) {
            if (f->cs && (pt_seen(cs->bg_color) || cs->nbg)) {
                BoxGeom g = {.border = pt_snap(p, pt_at(f->r, x, y))};
                g.whole   = g.border;
                pt_decorate(p, b, cs, &g, true);
            }
            break;
        }
        if (!pt_seen(cs->bg_color) && !cs->nbg && !cs->nbox_shadow &&
            !(f->box->bt > 0 || f->box->br > 0 || f->box->bb > 0 || f->box->bl > 0))
            break;
        BoxGeom g = inline_geom(p, b, i, cs->nbg > 0, x, y);
        pt_decorate(p, f->box, cs, &g, true);
        break;
    }
    default:
        pt_text(p, b, f, x, y);
    }
}

/**
 * Paint the fragments of b that are in sight and belong to b, or to the inline layer only.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param q (const PBox*)
 * @param only (const Layer*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void lines(Painter* p, const Box* b, const PBox* q, const Layer* only, f32 x, f32 y) {
    int from = only ? only->f0 : 0, to = only ? only->f1 : b->nfrags;
    const Box* own = only ? only->q->b : b;
    if (b->nlines > 8 && b->cs->writing_mode == 0 && !b->lines_moved) {
        f32 top = p->cull.y - y - q->line_over, bottom = p->cull.y + p->cull.h - y + q->line_over;
        int lo = 0, hi = b->nlines;
        while (lo < hi) {
            int m = (lo + hi) / 2;
            if (b->lines[m].y + b->lines[m].h < top)
                lo = m + 1;
            else
                hi = m;
        }
        if (lo == b->nlines)
            return;
        from = MAX(from, b->lines[lo].frag0);
        for (hi = lo; hi < b->nlines && b->lines[hi].y <= bottom;)
            hi++;
        to = hi > lo ? MIN(to, b->lines[hi - 1].frag0 + b->lines[hi - 1].nfrags) : from;
    }
    for (int i = from; i < to; i++)
        if (pt_owner(&b->frags[i], b) == own)
            frag(p, b, i, x, y);
}

/**
 * Paint the lines of q, then its items, markers and the foreground of its blocks.
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void fg_inside(Painter* p, PBox* q, f32 x, f32 y) {
    const Box* b = q->b;
    if (b->nfrags)
        lines(p, b, q, NULL, x, y);
    EACH_KID (k, q) {
        if ((k->flags & (PB_LAYER | PB_ITEM)) == PB_ITEM) {
            if (pt_meets(p->cull, pt_at(k->ink, x + k->x, y + k->y)))
                pt_subtree(p, k, x + k->x, y + k->y);
            continue;
        }
        if (k->flags & (PB_LAYER | PB_FLOAT | PB_ATOMIC) || !(k->flags & PB_FG) ||
            (b->nfrags && k->b->kind != BOX_MARKER))
            continue;
        if (!pt_meets(p->cull, pt_at(k->ink, x + k->x, y + k->y)))
            continue;
        fg(p, k, x + k->x, y + k->y);
    }
}

/**
 * Paint the replaced and inline content of q (CSS 2 appendix E, step 7).
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void fg(Painter* p, PBox* q, f32 x, f32 y) {
    const Box* b = q->b;
    if ((b->is_replaced || b->kind == BOX_SVG_ROOT) && !p->text_only && pt_visible(b)) {
        BoxGeom g        = pt_geom(p, b, (Rect){x, y, b->w, b->h}, true, true);
        const bool notes = canvas_expect(p->c, pt_at(q->ink, x, y));
        pt_replaced(p, b, &g);
        if (notes)
            canvas_restore(p->c);
    }
    inside(p, q, x, y, fg_inside);
}

static void outlines_inside(Painter* p, PBox* q, f32 x, f32 y);

/**
 * Paint the outline of q and those inside it that this layer has to paint.
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void outlines(Painter* p, PBox* q, f32 x, f32 y) {
    const Box* b = q->b;
    if (!(q->flags & PB_OUTLINES))
        return;
    if (!(q->flags & PB_INLINE) && !b->anonymous && b->cs->outline_s &&
        b->kind != BOX_TABLE_WRAPPER && pt_visible(b))
        pt_outline(p, b, b->cs, (Rect){x, y, b->w, b->h});
    inside(p, q, x, y, outlines_inside);
}

/**
 * Paint the outlines of the inline pieces in b that own has to paint.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param own (const Box*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void inline_outlines(Painter* p, const Box* b, const Box* own, f32 x, f32 y) {
    for (int i = 0; i < b->nfrags; i++) {
        const Frag* f = &b->frags[i];
        if (f->kind == FRAG_INLINE && f->box != b && f->box->cs->outline_s && pt_visible(f->box) &&
            pt_owner(f, b) == own)
            pt_outline(p, f->box, f->box->cs, pt_at(f->r, x, y));
    }
}

/**
 * Paint the outlines of the lines and in-flow children of q.
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void outlines_inside(Painter* p, PBox* q, f32 x, f32 y) {
    inline_outlines(p, q->b, q->b, x, y);
    EACH_KID (k, q)
        if (!(k->flags & (PB_LAYER | PB_FLOAT | PB_ATOMIC)) && k->flags & PB_OUTLINES)
            outlines(p, k, x + k->x, y + k->y);
}

/**
 * Paint q at x, y as if it were a stacking context; nothing when nested too deeply.
 * @param p (Painter*)
 * @param q (PBox*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void pt_subtree(Painter* p, PBox* q, f32 x, f32 y) {
    if (p->depth >= MAX_NESTED)
        return;
    p->depth++;
    own_decor(p, q, x, y);
    if (q->flags & PB_BLOCKS)
        inside(p, q, x, y, blocks);
    if (q->flags & PB_FLOATS)
        inside(p, q, x, y, floats);
    if (q->flags & PB_FG)
        fg(p, q, x, y);
    if (q->flags & PB_OUTLINES && !p->text_only)
        outlines(p, q, x, y);
    p->depth--;
}

/**
 * Paint the layers inside q flat, without their effects, for the mask of a text clip.
 * @param p (Painter*)
 * @param q (PBox*)
 * @return (void)
 */
void pt_layers_in(Painter* p, PBox* q) {
    const Mat m     = p->m;
    const Snap snap = p->snap;
    const Rect cull = p->cull;
    for (PBox *k = q + 1, *e = p->t->v + q->end; k < e; k++) {
        const Layer* L = k->layer;
        if (!(k->flags & PB_LAYER) || L->d3 || L->in3d || L->top)
            continue;
        canvas_save(p->c);
        pt_set_space(p, pt_layer_space(p->t, L, p->root, p->vsx, p->vsy));
        if (L->cont)
            lines(p, L->cont, pt_box(L->cont), L, 0, 0);
        else
            pt_subtree(p, k, 0, 0);
        canvas_restore(p->c);
    }
    p->m    = m;
    p->snap = snap;
    p->cull = cull;
}

/**
 * Append the basic shape or box of clip-path; false when there is none. bb: the border box.
 * @param b (const Box*)
 * @param cs (const ComputedStyle*)
 * @param bb (Rect)
 * @param out (Path*)
 * @return (bool)
 */
bool pt_shape_path(const Box* b, const ComputedStyle* cs, Rect bb, Path* out) {
    return pt_shape_edge(b, cs, &cs->clip_path, bb, out);
}

/**
 * Append a basic shape in its reference box; false when there is none. bb: the border box.
 * @param b (const Box*)
 * @param cs (const ComputedStyle*)
 * @param cp (const ClipPath*)
 * @param bb (Rect)
 * @param out (Path*)
 * @return (bool)
 */
bool pt_shape_edge(const Box* b, const ComputedStyle* cs, const ClipPath* cp, Rect bb, Path* out) {
    f32 t = 0, r = 0, bo = 0, l = 0;
    switch (cp->box) {
    case 1:
        t  = b->bt;
        r  = b->br;
        bo = b->bb;
        l  = b->bl;
        break;
    case 2:
    case 4:
        t  = b->bt + b->pt;
        r  = b->br + b->pr;
        bo = b->bb + b->pb;
        l  = b->bl + b->pl;
        break;
    case 3:
        t  = -b->mt;
        r  = -b->mr;
        bo = -b->mb;
        l  = -b->ml;
        break;
    case 7:
        t  = b->bt / 2;
        r  = b->br / 2;
        bo = b->bb / 2;
        l  = b->bl / 2;
        break;
    default:
        break;
    }
    return box_shape_path(cs, cp, bb, (const f32[4]){t, r, bo, l}, out);
}

/**
 * One reference to an element is the business of src/paint/svg_fx.c; images and lists of layers are
 * put together here.
 * @param p (const Painter*)
 * @param b (const Box*)
 * @return (bool)
 */
static bool has_mask(const Painter* p, const Box* b) {
    const ComputedStyle* cs = b->cs;
    bool any                = false;
    for (int i = 0; i < cs->nmask; i++)
        any |= cs->mask[i].img.kind != IMG_NONE;
    if (!any || cs->nmask > 1 || cs->mask[0].img.kind != IMG_URL)
        return any;
    const Str url = cs->mask[0].img.url, base = layout_document(p->l)->base_url;
    const ptrdiff_t h = str_find_ch(url, '#'), bh = str_find_ch(base, '#');
    if (h < 0 || (h > 0 && !str_eq(str_sub(url, 0, (size_t)h),
                                   bh < 0 ? base : str_sub(base, 0, (size_t)bh))))
        return true;
    const Element* to = doc_by_id(layout_document(p->l), atom(str_sub(url, (size_t)h + 1, url.n)));
    return to && !el_is_svg(&to->n, T_mask);
}

/**
 * Combine all mask layers of L as alpha over dev; NULL without memory.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param dev (Rect)
 * @param bb (Rect)
 * @param m (Mat)
 * @return (Surface*) the caller frees it
 */
static Surface* mask_surface(Painter* p, const Layer* L, Rect dev, Rect bb, Mat m) {
    static const Blend composite[] = {BLEND_SRC_OVER, BLEND_SRC_OUT, BLEND_SRC_IN, BLEND_XOR};
    const Box* b                   = L->q->b;
    const ComputedStyle* cs        = b->cs;
    const Rect all                 = {0, 0, dev.w, dev.h};
    Surface* sum                   = surface_new((int)dev.w, (int)dev.h);
    if (!sum)
        return NULL;
    Canvas* out  = canvas_new(sum);
    Element* e   = b->pseudo ? NULL : as_el(b->node);
    SvgEnv env   = p->env;
    env.viewport = bb;
    for (int i = cs->nmask; i-- > 0;) {
        Surface* s = cs->nmask == 1 ? sum : surface_new(sum->w, sum->h);
        if (!s)
            break;
        Painter in = *p;
        in.base    = mat_mul(pt_translate(-dev.x, -dev.y), p->base);
        if (!e || !svg_mask_layer(e, cs, &env, s, mat_mul(in.base, m), bb, i)) {
            in.c = canvas_new(s);
            memset(&in.glyphs, 0, sizeof in.glyphs);
            memset(&in.clusters, 0, sizeof in.clusters);
            in.ink = NULL;
            pt_set_space(&in, m);
            const Box* k = L->cont;
            if (!k) {
                BoxGeom g = pt_geom(&in, b, bb, true, true);
                pt_bg_layers(&in, &cs->mask[i], 1, b, cs, &g, NULL, true);
            } else
                for (int j = L->f0; j < L->f1; j++)
                    if (k->frags[j].kind == FRAG_INLINE && k->frags[j].box == b) {
                        BoxGeom g = inline_geom(&in, k, j, true, 0, 0);
                        pt_bg_layers(&in, &cs->mask[i], 1, b, cs, &g, NULL, true);
                    }
            canvas_free(in.c);
            vec_free(&in.glyphs);
            vec_free(&in.clusters);
            free(in.ink);
            if (svg_mask_luminance(cs, i))
                surface_luminance_to_alpha(s);
        }
        if (s == sum)
            break;
        canvas_set_blend(out,
                         i == cs->nmask - 1 ? BLEND_SRC_OVER : composite[cs->mask[i].blend & 3]);
        canvas_draw_image(out, s, all, all, false);
        surface_free(s);
    }
    canvas_free(out);
    return sum;
}

static void kids(Painter* p, const Layer* L, u32 from, u32 to);

/**
 * Paint the scrollbars, their corner and the resize grip of a scroll container.
 * @param p (Painter*)
 * @param q (const PBox*)
 * @return (void)
 */
static void bars(Painter* p, const PBox* q) {
    const Box* b = q->b;
    if (!pt_visible(b))
        return;
    canvas_save(p->c);
    if (b->kind == BOX_VIEWPORT)
        pt_set_space(p, pt_translate(p->vsx, p->vsy));
    else {
        apply_clips(p, NULL, q->inside ? q->inside->up : NULL);
        pt_set_space(p, pt_space(p->t, b, p->root, p->vsx, p->vsy));
    }
    bool drawn[2] = {false, false};
    for (int axis = 0; axis < 2; axis++) {
        Rect track, thumb;
        bool classic, hot = false;
        if (!pt_scrollbar(b, axis, &track, &thumb, &classic))
            continue;
        f32 a =
            p->h && p->h->scrollbar ? p->h->scrollbar(p->h->ud, (Box*)(uintptr_t)b, axis, &hot) : 1;
        if ((!classic && a <= 0) || !pt_meets(p->cull, track))
            continue;
        paint_scrollbar_part(p->c, b, axis, track, thumb, classic, hot, a);
        drawn[axis] = classic;
    }
    if (b->cs->resize && b->kind != BOX_VIEWPORT) {
        const Rect in   = {b->bl, b->bt, b->w - b->bl - b->br, b->h - b->bt - b->bb};
        const bool left = b->cs->direction == 1;
        Path g          = {0};
        Paint c         = paint_color(pt_dark(p->c, b->cs) ? (Color){.75f, .75f, .75f, 1}
                                                           : (Color){.5f, .5f, .5f, 1});
        const f32 x = left ? in.x : in.x + in.w, y = in.y + in.h, d = left ? 1 : -1;
        path_move(&g, x + 9 * d, y - 2);
        path_line(&g, x + 2 * d, y - 9);
        path_move(&g, x + 5 * d, y - 2);
        path_line(&g, x + 2 * d, y - 5);
        if (in.w > 12 && in.h > 12)
            canvas_stroke_path(p->c, &g, &(Stroke){.width = 0.8f, .miter = 4}, &c);
        path_free(&g);
    }
    if (drawn[0] && drawn[1]) {
        Paint c =
            paint_color(pt_dark(p->c, b->kind == BOX_VIEWPORT && b->first ? b->first->cs : b->cs)
                            ? (Color){.17f, .17f, .17f, 1}
                            : (Color){.98f, .98f, .98f, 1});
        canvas_fill_rect(
            p->c, (Rect){b->w - b->br - b->sb_w, b->h - b->bb - b->sb_h, b->sb_w, b->sb_h}, &c);
    }
    canvas_restore(p->c);
}

/**
 * Paint the scrollbars of all scroll containers in a stacking context.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @return (void)
 */
static void all_bars(Painter* p, const Layer* L) {
    for (u32 i = L->real ? 0 : L->nscrollers; i < L->nscrollers && !p->text_only; i++)
        bars(p, L->scrollers[i]);
}

/**
 * Paint the box of L, the kids below its content, and the content; m is the space of L.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param m (Mat)
 * @return (void)
 */
static void own_content(Painter* p, const Layer* L, Mat m) {
    PBox* q       = L->q;
    Canvas* c     = p->c;
    bool own_clip = L->clip != L->base;
    if (own_clip) {
        canvas_save(c);
        apply_clips(p, L->base, L->clip);
        pt_set_space(p, m);
    }
    if (!L->cont) {
        own_decor(p, q, 0, 0);
        if (L->nneg) {
            if (own_clip)
                canvas_restore(c);
            kids(p, L, 0, L->nneg);
            if (own_clip) {
                canvas_save(c);
                apply_clips(p, L->base, L->clip);
            }
            pt_set_space(p, m);
        }
        if (q->flags & PB_BLOCKS)
            inside(p, q, 0, 0, blocks);
        if (q->flags & PB_FLOATS)
            inside(p, q, 0, 0, floats);
        if (q->flags & PB_FG)
            fg(p, q, 0, 0);
        if (q->flags & PB_OUTLINES)
            outlines(p, q, 0, 0);
    } else {
        if (L->nneg) {
            if (own_clip)
                canvas_restore(c);
            kids(p, L, 0, L->nneg);
            if (own_clip) {
                canvas_save(c);
                apply_clips(p, L->base, L->clip);
            }
            pt_set_space(p, m);
        }
        if (q->flags & PB_BLOCKS)
            blocks(p, q, L->ox, L->oy);
        if (q->flags & PB_FLOATS)
            floats(p, q, L->ox, L->oy);
        lines(p, L->cont, pt_box(L->cont), L, 0, 0);
        if (q->flags & PB_OUTLINES)
            inline_outlines(p, L->cont, q->b, 0, 0);
    }
    if (own_clip)
        canvas_restore(c);
}

/**
 * Paint the box of L with its content, unless that goes elsewhere, and the kids above it.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param m (Mat) the space of L
 * @return (void)
 */
static void layer_content(Painter* p, const Layer* L, Mat m) {
    if (!p->routed || L->to == p->pass)
        own_content(p, L, m);
    kids(p, L, L->nneg, L->nkids);
}

/**
 * Return the box that clip-path and masks measure from, in the space of the layer.
 * @param L (const Layer*)
 * @return (Rect)
 */
Rect pt_ref_box(const Layer* L) {
    const Box* b = L->q->b;
    if (L->cont)
        for (int i = L->f0; i < L->f1; i++)
            if (L->cont->frags[i].kind == FRAG_INLINE && L->cont->frags[i].box == b)
                return L->cont->frags[i].r;
    return (Rect){L->ox, L->oy, b->w, b->h};
}

/**
 * A backdrop-filter that refers to an SVG <filter>, or that an SVG <clipPath> cuts: what is beneath
 * goes through a group as if the element had painted it.
 * @param p (Painter*)
 * @param e (Element*)
 * @param cs (const ComputedStyle*)
 * @param box (Rect)
 * @param border (Rect)
 * @param up (int)
 * @param url (bool)
 * @return (void)
 */
static void backdrop_ref(Painter* p, Element* e, const ComputedStyle* cs, Rect box, Rect border,
                         int up, bool url) {
    Rect at;
    Mat back;
    Surface* s = mat_invert(canvas_transform(p->c), &back)
                     ? canvas_copy_backdrop(p->c, up, border, &at)
                     : NULL;
    if (!s)
        return;
    ComputedStyle st = *cs;
    st.nmask         = 0;
    st.filter        = cs->backdrop;
    st.nfilter       = cs->nbackdrop;
    SvgEnv env       = p->env;
    env.viewport     = box;
    Canvas* in;
    SvgGroup* g = svg_group_begin(e, &st, &env, p->c, box, &in);
    if (g) {
        canvas_save(in);
        if (!url)
            canvas_push_layer(in, border, 1, BLEND_SRC_OVER, cs->backdrop, cs->nbackdrop);
        canvas_set_transform(in, mat_mul(canvas_transform(in), back));
        canvas_draw_image(in, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, at, false);
        if (!url)
            canvas_pop_layer(in);
        canvas_restore(in);
        svg_group_end(g);
    }
    surface_free(s);
}

typedef struct Effects {
    Rect bb;
    bool group;
    bool masked;
    bool url;
    Rect dev;
    int up;
    f32 alpha;
} Effects;

/**
 * Clip the canvas to the basic shape of clip-path.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param bb (Rect)
 * @return (void)
 */
static void clip_to_shape(Painter* p, const Box* b, Rect bb) {
    const ComputedStyle* cs = b->cs;
    Path q                  = {0};
    if (!cs->clip_path.kind || cs->clip_path.kind == CLIP_URL)
        return;
    if (pt_shape_path(b, cs, bb, &q)) {
        if (q.pts.n)
            canvas_clip_path(p->c, &q, cs->clip_path.evenodd);
        else
            canvas_clip_rect(p->c, (Rect){0, 0, 0, 0});
    }
    path_free(&q);
    p->cull = pt_grow(canvas_clip_bounds(p->c), 1);
}

/**
 * Tell whether a layer has to be drawn on its own before it is blended with what is behind it.
 * @param p (const Painter*)
 * @param L (const Layer*)
 * @param fx (const Effects*)
 * @return (bool)
 */
static bool needs_group(const Painter* p, const Layer* L, const Effects* fx) {
    const Box* b            = L->q->b;
    const ComputedStyle* cs = b->cs;
    if (fx->alpha < 1 || cs->mix_blend || (cs->nfilter && !fx->url) || fx->masked ||
        (L->blend_inside && b != p->t->html))
        return true;
    return L->backdrop_inside &&
           (cs->clip_path.kind || cs->nbackdrop || cs->nmask || cs->will_change & 16 ||
            (pt_in_transition(cs) && b != p->t->html));
}

/**
 * Push the canvas layers of a group, with its opacity, blend mode and filters.
 * @param p (Painter*)
 * @param cs (const ComputedStyle*)
 * @param bounds (Rect)
 * @param m (Mat)
 * @param fx (Effects*)
 * @return (void)
 */
static void push_group(Painter* p, const ComputedStyle* cs, Rect bounds, Mat m, Effects* fx) {
    Canvas* c         = p->c;
    const int nfilter = fx->url ? 0 : cs->nfilter;
    if (fx->masked) {
        fx->dev = canvas_clip_device(c);
        if (p->o && p->o->paged && !nfilter) {
            const Rect r = mat_rect(canvas_transform(c), bounds);
            const f32 x = floorf(r.x) - 1, y = floorf(r.y) - 1;
            fx->dev = rect_intersect(
                fx->dev, (Rect){x, y, ceilf(r.x + r.w) + 1 - x, ceilf(r.y + r.h) + 1 - y});
        }
        canvas_set_transform(c, MAT_ID);
        canvas_push_layer(c, fx->dev, fx->alpha, (Blend)cs->mix_blend, NULL, 0);
        pt_set_space(p, m);
        if (nfilter)
            canvas_push_layer(c, bounds, 1, BLEND_SRC_OVER, cs->filter, nfilter);
        fx->up = nfilter ? 2 : 1;
    } else {
        canvas_push_layer(c, bounds, fx->alpha, (Blend)cs->mix_blend, fx->url ? NULL : cs->filter,
                          nfilter);
        fx->up = 1;
    }
    pt_set_space(p, m);
}

/**
 * Put the group on the canvas, through its mask.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param m (Mat)
 * @param fx (const Effects*)
 * @return (void)
 */
static void pop_group(Painter* p, const Layer* L, Mat m, const Effects* fx) {
    Canvas* c = p->c;
    if (!fx->masked) {
        canvas_pop_layer(c);
        return;
    }
    if (fx->up > 1)
        canvas_pop_layer(c);
    const Rect dev = rect_intersect(fx->dev, canvas_layer_device(c));
    Surface* s     = rect_empty(dev) ? NULL : mask_surface(p, L, dev, fx->bb, m);
    canvas_set_transform(c, MAT_ID);
    if (s)
        canvas_pop_layer_masked(c, s, dev, false);
    else
        canvas_pop_layer(c);
    surface_free(s);
}

/**
 * Paint the backdrop-filter of a box: what is behind it, filtered, within its border.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param fx (const Effects*)
 * @return (void)
 */
static void paint_backdrop(Painter* p, const Box* b, const Effects* fx) {
    const ComputedStyle* cs = b->cs;
    Canvas* c               = p->c;
    BoxGeom g               = pt_geom(p, b, fx->bb, true, true);
    Path q                  = {0};
    canvas_save(c);
    if (pt_bshape_edge(p, b, g.border, false, &q))
        g.border = path_bounds(&q);
    else if (g.round)
        pt_box_path(&q, &g, 0);
    if (q.pts.n)
        canvas_clip_path(c, &q, false);
    else
        canvas_clip_rect(c, g.border);
    path_free(&q);
    Element* own = as_el(b->node);
    bool ref     = false;
    for (int i = 0; i < cs->nbackdrop; i++)
        ref |= cs->backdrop[i].kind == FILTER_URL;
    if ((ref || cs->clip_path.kind == CLIP_URL) && own && !b->pseudo)
        backdrop_ref(p, own, cs, fx->bb, g.border, fx->up, ref);
    else if (fx->up)
        canvas_draw_backdrop(c, fx->up, g.border, cs->backdrop, cs->nbackdrop);
    else
        canvas_push_backdrop(c, g.border, cs->backdrop, cs->nbackdrop);
    canvas_restore(c);
}

/**
 * Begin the filter, clip and mask of a box that refer to SVG elements; NULL if it has none.
 * @param p (Painter*)
 * @param b (const Box*)
 * @param fx (const Effects*)
 * @param m (Mat)
 * @return (SvgGroup*)
 */
static SvgGroup* begin_references(Painter* p, const Box* b, const Effects* fx, Mat m) {
    const ComputedStyle* cs = b->cs;
    Element* e              = as_el(b->node);
    if (!e || b->pseudo ||
        !(fx->url || cs->clip_path.kind == CLIP_URL || (cs->nmask && !fx->masked)))
        return NULL;
    Canvas* in;
    SvgEnv env         = p->env;
    env.viewport       = fx->bb;
    ComputedStyle rest = *cs;
    if (fx->masked)
        rest.nmask = 0;
    SvgGroup* svg = svg_group_begin(e, &rest, &env, p->c, fx->bb, &in);
    Mat inv;
    if (svg && mat_invert(m, &inv)) {
        p->c    = in;
        p->base = mat_mul(canvas_transform(in), inv);
        pt_set_space(p, m);
    }
    return svg;
}

/**
 * Tell whether nothing of a layer is painted here.
 * @param p (const Painter*)
 * @param l (const Layer*)
 * @return (bool)
 */
static bool is_left_out(const Painter* p, const Layer* l) {
    return (l->real && p->lift != l && !(l->q->b->cs->opacity > 0)) || p->depth >= MAX_NESTED ||
           pt_shown_elsewhere(p, l);
}

/**
 * Paint what a layer holds, as pt_layer() does once its effects are begun.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param m (Mat) its space
 * @return (void)
 */
void pt_layer_content(Painter* p, const Layer* L, Mat m) {
    layer_content(p, L, m);
    if (!p->routed || L->bars_to == p->pass)
        all_bars(p, L);
}

/**
 * Put the picture that is kept of a layer on the canvas, if there is one.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param fx (const Effects*)
 * @return (bool)
 */
static bool put_kept(Painter* p, const Layer* L, const Effects* fx) {
    Rect at;
    const Surface* s = pt_kept(p, L, &at);
    if (!s)
        return false;
    const Rect all = {0, 0, at.w, at.h};
    canvas_save(p->c);
    canvas_set_transform(p->c, MAT_ID);
    canvas_push_layer(p->c, at, fx->alpha, (Blend)L->q->b->cs->mix_blend, NULL, 0);
    canvas_draw_image(p->c, s, all, at, false);
    canvas_pop_layer(p->c);
    canvas_restore(p->c);
    return true;
}

/**
 * Paint a layer of which something is to be seen, with all its effects.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param m (Mat) its space
 * @param real (bool) its effects count
 * @param alone (bool) nothing but its own content is in it
 * @return (void)
 */
static void in_sight(Painter* p, const Layer* L, Mat m, bool real, bool alone) {
    const Box* b            = L->q->b;
    const ComputedStyle* cs = b->cs;
    Canvas* const c         = p->c;
    const Mat base          = p->base;
    Effects fx              = {.bb = pt_ref_box(L), .alpha = p->lift == L ? 1 : cs->opacity};
    SvgGroup* svg           = NULL;
    if (real) {
        clip_to_shape(p, b, fx.bb);
        for (int i = 0; i < cs->nfilter; i++)
            fx.url |= cs->filter[i].kind == FILTER_URL;
        fx.masked = has_mask(p, b);
        fx.group  = needs_group(p, L, &fx);
        if (cs->nfilter && fx.group && put_kept(p, L, &fx))
            return;
        if (fx.group)
            push_group(p, cs, alone ? L->q->ink : pt_grow(p->cull, 4096), m, &fx);
        if (cs->nbackdrop && pt_visible(b))
            paint_backdrop(p, b, &fx);
        svg = begin_references(p, b, &fx, m);
    }
    if (b == p->t->html && !p->root && (!p->routed || !p->pass)) {
        pt_set_space(p, MAT_ID);
        pt_canvas_background(p);
        pt_set_space(p, m);
    }
    pt_layer_content(p, L, m);
    svg_group_end(svg);
    p->c    = c;
    p->base = base;
    if (fx.group)
        pop_group(p, L, m, &fx);
}

/**
 * Paint a layer with its clip, mask, filter, blend and opacity; L->base is on the canvas.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @return (void)
 */
static void any_layer(Painter* p, const Layer* L) {
    const Box* b            = L->q->b;
    const ComputedStyle* cs = b->cs;
    if (is_left_out(p, L))
        return;
    if ((L->d3 || L->planes) && p->plane != L && p->shot != L && !L->foreign) {
        pt_paint_3d(p, L);
        return;
    }
    const Mat m = pt_layer_space(p->t, L, p->root, p->vsx, p->vsy);
    Mat inv;
    if (!mat_invert(m, &inv))
        return;
    const Painter was = *p;
    canvas_save(was.c);
    pt_set_space(p, m);
    const bool real = L->real && b->kind != BOX_VIEWPORT && !L->foreign, html = b == p->t->html,
               alone = !L->nkids && !html && !(real && (cs->nfilter || cs->nbackdrop));
    if (!rect_empty(p->cull) && (!alone || pt_meets(p->cull, L->q->ink))) {
        p->depth++;
        in_sight(p, L, m, real, alone);
    }
    canvas_restore(was.c);
    p->snap  = was.snap;
    p->m     = was.m;
    p->cull  = was.cull;
    p->depth = was.depth;
}

/**
 * Paint a layer as any_layer() does, or what of it belongs to the part that is painted.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @return (void)
 */
void pt_layer(Painter* p, const Layer* L) {
    if (!p->routed || L->split) {
        any_layer(p, L);
        return;
    }
    if (L->to != p->pass)
        return;
    p->routed = false;
    any_layer(p, L);
    p->routed = true;
}

/**
 * Paint the child layers from..to of L, siblings sharing the clips they have in common.
 * @param p (Painter*)
 * @param L (const Layer*)
 * @param from (u32)
 * @param to (u32)
 * @return (void)
 */
static void kids(Painter* p, const Layer* L, u32 from, u32 to) {
    const PClip* have = L->base;
    bool saved        = false;
    Canvas* c         = p->c;
    for (u32 i = from; i < to; i++) {
        const Layer* k = L->kids[i];
        if (k->in3d)
            continue;
        const PClip* want = k->top ? NULL : k->base;
        if ((k->d3 || k->planes) && want && want->rect && want->b == k->q->b)
            want = want->up;
        if (want != have) {
            if (saved)
                canvas_restore(c);
            canvas_save(c);
            saved = true;
            have  = want;
            apply_clips(p, L->base, want);
        }
        pt_layer(p, k);
    }
    if (saved)
        canvas_restore(c);
}

/**
 * Pass a request of the SVG painter for an image on to the hooks of the page.
 * @param ud (void*)
 * @param im (const CssImage*)
 * @param w (f32*)
 * @param h (f32*)
 * @param ratio (f32*)
 * @return (Surface*)
 */
static Surface* svg_hook_image(void* ud, const CssImage* im, f32* w, f32* h, f32* ratio) {
    const Painter* p = ud;
    return p->h && p->h->image ? p->h->image(p->h->ud, im, w, h, ratio) : NULL;
}

/**
 * Paint the boxes of a <foreignObject> with the corner of r as their origin.
 * @param ud (void*)
 * @param e (Element*)
 * @param c (Canvas*)
 * @param r (Rect)
 * @return (void)
 */
static void svg_hook_foreign(void* ud, Element* e, Canvas* c, Rect r) {
    const Painter* p = ud;
    Box* b           = e->n.box;
    if (!b || !b->parent || b->parent->kind != BOX_SVG_ROOT || !pt_box(b) ||
        p->depth >= MAX_NESTED || rect_empty(r))
        return;
    Painter in = *p;
    in.depth++;
    in.c     = c;
    in.root  = b;
    in.plane = NULL;
    in.base  = mat_mul(canvas_transform(c), pt_translate(r.x, r.y));
    memset(&in.glyphs, 0, sizeof in.glyphs);
    memset(&in.clusters, 0, sizeof in.clusters);
    in.ink = NULL;
    canvas_save(c);
    pt_layer(&in, pt_box(b)->layer);
    canvas_restore(c);
    vec_free(&in.glyphs);
    vec_free(&in.clusters);
    free(in.ink);
}

/**
 * Pass a request of the SVG painter for another document on to the hooks of the page.
 * @param ud (void*)
 * @param url (Str)
 * @return (SvgDoc*)
 */
static SvgDoc* svg_hook_external(void* ud, Str url) {
    const Painter* p = ud;
    return p->h->external(p->h->ud, url);
}

/**
 * Paint the focus ring and the caret.
 * @param p (Painter*)
 * @return (void)
 */
static void on_top(Painter* p) {
    const PaintOpts* o = p->o;
    pt_set_space(p, MAT_ID);
    if (o->focus && !o->focus->cs->outline_s && pt_visible(o->focus))
        paint_focus_ring(p->c, pt_snap(p, box_page_rect(o->focus, true)), NULL, o->focus->cs);
    if (o->caret_on && !rect_empty(o->caret)) {
        Paint k = paint_color(o->caret_color);
        canvas_retone(p->c, TONE_INK);
        canvas_fill_rect(p->c, pt_snap(p, o->caret), &k);
    }
}

/**
 * Paint the page as o says from the canvas transform on, or the pass of it that p asks for, or
 * p->shot alone with p->base as it is.
 * @param p (Painter*) with t, l and what is not the same for every page
 * @param c (Canvas*)
 * @param o (const PaintOpts*)
 * @param late (bool) the focus ring and the caret too
 * @return (void)
 */
void pt_paint_as(Painter* p, Canvas* c, const PaintOpts* o, bool late) {
    const SvgHooks sh = {.ud       = p,
                         .image    = o->hooks && o->hooks->image ? svg_hook_image : NULL,
                         .external = o->hooks && o->hooks->external ? svg_hook_external : NULL,
                         .foreign  = svg_hook_foreign};
    p->c              = c;
    p->o              = o;
    p->h              = o->hooks;
    p->vsx            = o->scroll_x;
    p->vsy            = o->scroll_y;
    p->env            = (SvgEnv){.se = layout_styles(p->l), .fs = layout_fonts(p->l), .hooks = &sh};
    canvas_save(c);
    canvas_set_tone(c, o->darken ? TONE_GROUND : TONE_NONE);
    if (p->shot)
        pt_layer(p, p->shot);
    else if (p->lift) {
        p->base = canvas_transform(c);
        pt_layer(p, p->lift);
    } else {
        const Layer* html = p->t->html ? pt_box(p->t->html)->layer : NULL;
        p->base           = mat_mul(canvas_transform(c), pt_page_base(o));
        pt_set_space(p, MAT_ID);
        if (!rect_empty(o->clip))
            canvas_clip_rect(c, pt_snap(p, o->clip));
        pt_set_space(p, MAT_ID);
        if (html && (html->d3 || html->planes) && !p->pass)
            pt_canvas_background(p);
        pt_layer(p, p->t->root);
        if (late)
            on_top(p);
    }
    canvas_restore(c);
    vec_free(&p->glyphs);
    vec_free(&p->clusters);
    free(p->ink);
}

/**
 * Paint the page as scrolled and scaled by o, with the focus ring and the caret on top.
 * @param l (Layout*)
 * @param c (Canvas*)
 * @param o (const PaintOpts*)
 * @return (void)
 */
void paint_page(Layout* l, Canvas* c, const PaintOpts* o) {
    PTree* t = pt_tree(l);
    if (!t || !(o->scale > 0))
        return;
    Painter p = {.t = t, .l = l, .routed = o->apart};
    pt_paint_as(&p, c, o, !o->apart || !t->late_to);
}

/**
 * Paint a part of a page, as paint_parts() found it.
 * @param l (Layout*)
 * @param c (Canvas*)
 * @param o (const PaintOpts*) as given to paint_parts
 * @param part (const PaintPart*)
 * @param i (int) which one it is
 * @param scale (f32)
 * @param x (f32) where its picture begins, in scaled units of its ink
 * @param y (f32)
 * @return (void)
 */
void paint_page_part(Layout* l, Canvas* c, const PaintOpts* o, const PaintPart* part, int i,
                     f32 scale, f32 x, f32 y) {
    PTree* t = pt_tree(l);
    if (!t || !(scale > 0))
        return;
    Painter p = {.t = t, .l = l};
    if (part->id) {
        p.lift = part->layer;
        p.root = part->layer->q->b;
        canvas_concat(c, (Mat){scale, 0, 0, scale, -x, -y});
    } else {
        p.routed = true;
        p.pass   = (u8)(i + 1);
        canvas_concat(c, pt_translate(-x, -y));
    }
    pt_paint_as(&p, c, o, t->late_to == i + 1);
}
