#include "internal.h"

#define POLL_STEP 64

/**
 * Return constraints for a containing block of this size, either being INDEF when unknown.
 * @param cbw (f32)
 * @param cbh (f32)
 * @return (Space)
 */
Space ly_space(f32 cbw, f32 cbh) {
    return (Space){.cbw     = cbw,
                   .cbh     = cbh,
                   .edge    = is_def(cbw) ? cbw : 0,
                   .avail_w = is_def(cbw) ? cbw : INFINITY,
                   .avail_h = INDEF,
                   .fix_w   = INDEF,
                   .fix_h   = INDEF,
                   .quirk_h = INDEF};
}

/**
 * Turn constraints from the axes of the parent to those of the box.
 * @param c (const LBox*)
 * @param sp (const Space*)
 * @return (Space)
 */
Space ly_own_space(const LBox* c, const Space* sp) {
    Space s = *sp;
    if (!c->orth)
        return s;
    s.cbw     = sp->cbh;
    s.cbh     = sp->cbw;
    s.avail_w = sp->avail_h;
    s.avail_h = isfinite(sp->avail_w) ? sp->avail_w : INDEF;
    s.fix_w   = sp->fix_h;
    s.fix_h   = sp->fix_w;
    s.quirk_h = INDEF;

    s.flags = (sp->flags & SP_IGNORE_H ? SP_IGNORE_W : 0) |
              (sp->flags & SP_IGNORE_W ? SP_IGNORE_H : 0) | SP_SHRINK;
    s.bfc    = NULL;
    s.frag_h = 0;
    return s;
}

/**
 * Resolve a margin or padding; percentages of an unknown width count as 0.
 * @param v (Len)
 * @param basis (f32)
 * @return (f32)
 */
static inline f32 edge_len(Len v, f32 basis) {
    if (v.kind == LEN_PX)
        return v.v;
    return len_resolve(v, is_def(basis) && isfinite(basis) ? basis : 0);
}

/**
 * Resolve the margins of a box; auto and parts of a table get 0.
 * @param c (LBox*)
 * @param edge (f32)
 * @return (void)
 */
void ly_margins(LBox* c, f32 edge) {
    if (c->b.kind == BOX_TABLE || (c->b.kind >= BOX_TABLE_SECTION && c->b.kind <= BOX_TABLE_COL)) {
        c->m = (Edges){0};
        return;
    }
    const Len* m = c->ps->margin;
    c->m         = (Edges){edge_len(m[0], edge), edge_len(m[1], edge), edge_len(m[2], edge),
                           edge_len(m[3], edge)};
}

/**
 * Resolve padding, borders and scrollbar gutters; edge is the basis of percentages.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param edge (f32)
 * @return (void)
 */
void ly_edges(Layout* L, LBox* b, f32 edge) {
    b->pad = b->bor = b->sb = (Edges){0};
    u8 k                    = b->b.kind;
    if (k == BOX_TABLE_WRAPPER || (k >= BOX_TABLE_SECTION && k <= BOX_TABLE_ROW) ||
        k == BOX_TABLE_COL)
        return;
    const ComputedStyle* s = b->ls;
    if (k != BOX_TABLE || !s->border_collapse) {
        const Len* p = s->padding;
        b->pad       = (Edges){MAX(0, edge_len(p[0], edge)), MAX(0, edge_len(p[1], edge)),
                               MAX(0, edge_len(p[2], edge)), MAX(0, edge_len(p[3], edge))};
    }
    const LBox* p = ly_parent(b);
    if (p && p->is_control && b->b.anonymous && el_is(p->b.node, T_select) &&
        !ly_is_listbox((Element*)p->b.node))
        b->pad = ly_menu_padding(p);
    const f32* w = s->border_w;
    b->bor       = b->has_collapsed ? b->collapsed : (Edges){w[0], w[1], w[2], w[3]};
    if (!L->classic_sb || b->b.is_replaced || !ly_is_scroller(b) || s->scrollbar_width == 2)
        return;
    f32 t       = s->scrollbar_width == 1 ? 8 : L->sb_size;
    bool stable = s->scrollbar_gutter & 1;

    bool v = b->ovf_y == OVF_SCROLL || (b->ovf_y == OVF_AUTO && b->b.sb_w > 0) ||
             (stable && b->ovf_y != OVF_VISIBLE);
    bool h = b->ovf_x == OVF_SCROLL || (b->ovf_x == OVF_AUTO && b->b.sb_h > 0);
    if (b->wm) {
        if (h)
            *(b->wm == 3 ? &b->sb.l : &b->sb.r) = t;
        if (v)
            *(b->wm == 1 ? &b->sb.t : &b->sb.b) = t;
        return;
    }
    if (v) {
        if (s->scrollbar_gutter == 3)
            b->sb.l = b->sb.r = t;
        else if (ly_rtl(b))
            b->sb.l = t;
        else
            b->sb.r = t;
    }
    if (h)
        b->sb.b = t;
}

/**
 * Return the preferred aspect ratio, 0 when none.
 * @param b (const LBox*)
 * @return (f32)
 */
f32 ly_ratio(const LBox* b) {
    return b->ls->aspect_ratio > 0 && isfinite(b->ls->aspect_ratio) ? b->ls->aspect_ratio : 0;
}

/**
 * Tell whether the aspect ratio is that of the border box.
 * @param b (const LBox*)
 * @return (bool)
 */
static bool ratio_on_border(const LBox* b) { return b->ls->box_sizing == 1 && !b->ls->aspect_auto; }

/**
 * Return the border box width that the aspect ratio gives for a border box height.
 * @param b (const LBox*)
 * @param h (f32)
 * @return (f32)
 */
static f32 w_from_h(const LBox* b, f32 h) {
    f32 r = ly_ratio(b), ew = ly_edge_w(b), eh = ly_edge_h(b);
    return ratio_on_border(b) ? MAX(h * r, ew) : MAX(0, h - eh) * r + ew;
}

/**
 * Return the border box height that the aspect ratio gives for a border box width.
 * @param b (const LBox*)
 * @param w (f32)
 * @return (f32)
 */
static f32 h_from_w(const LBox* b, f32 w) {
    f32 r = ly_ratio(b), ew = ly_edge_w(b), eh = ly_edge_h(b);
    return ratio_on_border(b) ? MAX(w / r, eh) : MAX(0, w - ew) / r + eh;
}

/**
 * Return the sum of the margins along the own inline axis.
 * @param c (const LBox*)
 * @return (f32)
 */
static f32 margins_w(const LBox* c) { return c->orth ? c->m.t + c->m.b : c->m.l + c->m.r; }

/**
 * Return the sum of the margins along the own block axis.
 * @param c (const LBox*)
 * @return (f32)
 */
static f32 margins_h(const LBox* c) { return c->orth ? c->m.l + c->m.r : c->m.t + c->m.b; }

/**
 * Turn the value of a sizing property into a border box size, by box-sizing.
 * @param b (const LBox*)
 * @param v (f32)
 * @param edges (f32)
 * @return (f32)
 */
static f32 boxed(const LBox* b, f32 v, f32 edges) {
    return b->ls->box_sizing == 1 ? MAX(v, edges) : MAX(v, 0) + edges;
}

/**
 * css-tables 3.10.5: what is in a cell has no say in how high the row gets by a percentage.
 * @param b (const LBox*)
 * @return (f32)
 */
static f32 cell_basis(const LBox* b) {
    if (!b->b.is_replaced && !ly_is_scroller(b))
        return INDEF;
    const LBox* c = ly_container(b);
    while (c && c->b.anonymous && c->b.kind == BOX_BLOCK)
        c = ly_container(c);
    if (!c || c->b.kind != BOX_TABLE_CELL || b->b.oof)
        return INDEF;
    return b->b.is_replaced && is_def(c->cell_h) ? c->cell_h : c->cell_trial ? 0 : INDEF;
}

/**
 * Tell whether a box is that of the html or body element.
 * @param b (const LBox*) or NULL
 * @return (bool)
 */
static bool is_root_or_body(const LBox* b) {
    return b && !b->b.pseudo && (el_is(b->b.node, T_html) || el_is(b->b.node, T_body));
}

/**
 * Return what percentage heights of a box refer to, INDEF when unknown.
 * @param L (const Layout*)
 * @param b (const LBox*)
 * @param sp (const Space*)
 * @return (f32)
 */
static f32 height_basis(const Layout* L, const LBox* b, const Space* sp) {
    f32 cell = cell_basis(b);
    if (is_def(cell))
        return cell;
    if (is_def(sp->cbh))
        return sp->cbh;
    return L->quirks && b->b.kind != BOX_TABLE_CELL ? sp->quirk_h : INDEF;
}

/**
 * Return the table inside a wrapper, or NULL.
 * @param w (const LBox*)
 * @return (LBox*)
 */
static LBox* table_of(const LBox* w) {
    EACH_CHILD (c, w)
        if (c->b.kind == BOX_TABLE)
            return c;
    return NULL;
}

/**
 * Tell whether a size is min-content, max-content or fit-content.
 * @param v (Len)
 * @return (bool)
 */
static bool keyword(Len v) { return v.kind >= LEN_MIN_CONTENT && v.kind <= LEN_FIT_CONTENT; }

/**
 * Tell whether a size is fit-content() with an argument.
 * @param v (Len)
 * @return (bool)
 */
static bool fit_arg(Len v) { return v.kind == LEN_FIT_CONTENT && len_has_arg(v); }

/**
 * Tell whether a box other than the viewport is a scroll container.
 * @param b (const LBox*)
 * @return (bool)
 */
static bool scrolls(const LBox* b) { return b->b.kind != BOX_VIEWPORT && ly_is_scroller(b); }

/**
 * Return the width that vertical scrollbars take.
 * @param b (const LBox*)
 * @return (f32)
 */
static f32 sbw(const LBox* b) { return b->sb.l + b->sb.r; }

/**
 * What percentage heights inside b refer to while its intrinsic width is found.
 * @param L (const Layout*)
 * @param b (const LBox*)
 * @param sp (const Space*)
 * @param def_h (f32)
 * @return (f32)
 */
static f32 basis_inside(const Layout* L, const LBox* b, const Space* sp, f32 def_h) {
    return is_def(def_h) || b->ls->height.kind != LEN_AUTO || b->b.oof ? def_h
                                                                       : ly_quirk_h(L, b, sp);
}

/**
 * calc-size(): from what its basis gives, w with the edges e, to the outcome.
 * @param b (const LBox*)
 * @param v (Len)
 * @param w (f32)
 * @param e (f32)
 * @param basis (f32)
 * @return (f32)
 */
f32 ly_sized(const LBox* b, Len v, f32 w, f32 e, f32 basis) {
    if (!len_sized(v) || !is_def(w))
        return w;
    return boxed(
        b, len_calc_size(v, b->ls->box_sizing == 1 ? w : MAX(0, w - e), is_def(basis) ? basis : 0),
        e);
}

static f32 kw_w(Layout* L, LBox* b, Len v, const Space* sp);

/**
 * Resolve a width property to a border box width, INDEF for auto and what is unknown.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param v (Len)
 * @param sp (const Space*)
 * @return (f32)
 */
f32 ly_len_w(Layout* L, LBox* b, Len v, const Space* sp) {
    f32 e = ly_edge_w(b);
    if (!len_sized(v))
        return kw_w(L, b, v, sp);
    if (v.kind == LEN_PX)
        return boxed(b, len_calc_size(v, 0, is_def(sp->cbw) ? sp->cbw : 0), e);
    return ly_sized(b, v, kw_w(L, b, v, sp), v.kind == LEN_STRETCH ? e : e + sbw(b), sp->cbw);
}

/**
 * Resolve a width like ly_len_w(), leaving calc-size() out.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param v (Len)
 * @param sp (const Space*)
 * @return (f32)
 */
static f32 kw_w(Layout* L, LBox* b, Len v, const Space* sp) {
    f32 e = ly_edge_w(b);
    switch (v.kind) {
    case LEN_PX:
        return boxed(b, v.v, e);
    case LEN_PCT:
    case LEN_CALC:
        return is_def(sp->cbw) && isfinite(sp->cbw) ? boxed(b, len_resolve(v, sp->cbw), e) : INDEF;
    case LEN_STRETCH:
        if (len_has_arg(v))
            return v.pct && !(is_def(sp->cbw) && isfinite(sp->cbw))
                       ? INDEF
                       : MAX(len_resolve(v, sp->cbw) - margins_w(b), e);
        return isfinite(sp->avail_w) ? MAX(sp->avail_w - margins_w(b), e) : INDEF;
    case LEN_MIN_CONTENT:
    case LEN_MAX_CONTENT:
    case LEN_FIT_CONTENT:
        break;
    default:
        return INDEF;
    }
    f32 dh = ly_def_h(L, b, sp, INDEF);
    if (is_def(dh) && ly_ratio(b) > 0)
        return w_from_h(b, dh + ly_edge_h(b) + ly_sb_h(b));
    MinMax m = ly_minmax(L, b, basis_inside(L, b, sp, dh));
    e += sbw(b);
    if (v.kind == LEN_MIN_CONTENT)
        return m.min + e;
    if (v.kind == LEN_MAX_CONTENT)
        return (b->b.kind == BOX_TABLE ? b->plain_max : m.max) + e;
    f32 room = sp->avail_w - margins_w(b) - e;
    if (fit_arg(v))
        room = v.pct && !is_def(sp->cbw) ? INFINITY : len_resolve(v, sp->cbw) - margins_w(b) - e;
    return MAX(m.min, MIN(m.max, room)) + e;
}

/**
 * Resolve a height property to a border box height; content_h, or INDEF, serves keywords.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param v (Len)
 * @param sp (const Space*)
 * @param content_h (f32)
 * @return (f32)
 */
f32 ly_len_h(Layout* L, LBox* b, Len v, const Space* sp, f32 content_h) {
    f32 e = ly_edge_h(b);
    if (len_sized(v)) {
        const f32 basis = height_basis(L, b, sp);
        if (v.kind == LEN_PX)
            return boxed(b, len_calc_size(v, 0, is_def(basis) ? basis : 0), e);
        Len k  = v;
        k.calc = NULL;
        return ly_sized(b, v, ly_len_h(L, b, k, sp, content_h),
                        v.kind == LEN_STRETCH ? e : e + ly_sb_h(b), basis);
    }
    switch (v.kind) {
    case LEN_PX:
        return boxed(b, v.v, e);
    case LEN_PCT:
    case LEN_CALC: {
        f32 basis = height_basis(L, b, sp);
        return is_def(basis) ? boxed(b, len_resolve(v, basis), e) : INDEF;
    }
    case LEN_STRETCH: {
        if (len_has_arg(v)) {
            const f32 basis = v.pct ? height_basis(L, b, sp) : 0;
            return is_def(basis) ? MAX(len_resolve(v, basis) - margins_h(b), e) : INDEF;
        }
        f32 a = is_def(sp->avail_h) ? sp->avail_h : sp->cbh;
        if (!is_def(a) && L->quirks && is_root_or_body((const LBox*)b->b.parent))
            a = sp->quirk_h;
        return is_def(a) ? MAX(a - margins_h(b), e) : INDEF;
    }
    case LEN_MIN_CONTENT:
    case LEN_MAX_CONTENT:
    case LEN_FIT_CONTENT:
        if (is_def(content_h) && ly_ratio(b) > 0)
            return h_from_w(b, b->w);
        return is_def(content_h) ? content_h + e + ly_sb_h(b) : INDEF;
    default:
        return INDEF;
    }
}

/**
 * With an aspect ratio, limits of one axis act on the other as well (css-sizing-4 "size
 * transfers").
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @param w (f32)
 * @return (f32)
 */
f32 ly_transferred(Layout* L, LBox* b, const Space* sp, f32 w) {
    if (!ly_ratio(b) || sp->flags & SP_IGNORE_H)
        return w;
    f32 lo = ly_len_h(L, b, b->ls->min_h, sp, INDEF), hi = ly_len_h(L, b, b->ls->max_h, sp, INDEF);
    if (is_def(hi))
        w = MIN(w, w_from_h(b, hi));
    if (is_def(lo) && b->ls->min_h.kind != LEN_AUTO)
        w = MAX(w, w_from_h(b, lo));
    return w;
}

/**
 * Apply min-width and max-width to a border box width.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @param w (f32)
 * @return (f32)
 */
f32 ly_clamp_w(Layout* L, LBox* b, const Space* sp, f32 w) {
    if (sp->flags & SP_IGNORE_W)
        return MAX(w, ly_edge_w(b));
    f32 hi = b->ls->max_w.kind == LEN_NONE ? INDEF : ly_len_w(L, b, b->ls->max_w, sp),
        lo = b->ls->min_w.kind == LEN_AUTO ? INDEF : ly_len_w(L, b, b->ls->min_w, sp);
    if (b->ls->min_w.kind == LEN_AUTO && len_sized(b->ls->min_w))
        lo = ly_sized(b, b->ls->min_w, ly_edge_w(b), ly_edge_w(b), sp->cbw);
    if (!is_def(lo) && len_has_pct(b->ls->min_w))
        lo = boxed(b, len_resolve(b->ls->min_w, 0), ly_edge_w(b));
    if (is_def(hi))
        w = MIN(w, hi);
    if (is_def(lo))
        w = MAX(w, lo);
    return MAX(w, ly_edge_w(b));
}

/**
 * Apply min-height and max-height to a border box height.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @param h (f32)
 * @param content_h (f32)
 * @return (f32)
 */
f32 ly_clamp_h(Layout* L, LBox* b, const Space* sp, f32 h, f32 content_h) {
    if (sp->flags & SP_IGNORE_H)
        return MAX(h, ly_edge_h(b));
    f32 hi = b->ls->max_h.kind == LEN_NONE ? INDEF : ly_len_h(L, b, b->ls->max_h, sp, content_h),
        lo = b->ls->min_h.kind == LEN_AUTO ? INDEF : ly_len_h(L, b, b->ls->min_h, sp, content_h);
    if (b->ls->min_h.kind == LEN_AUTO && len_sized(b->ls->min_h))
        lo = ly_sized(b, b->ls->min_h, ly_edge_h(b), ly_edge_h(b), height_basis(L, b, sp));
    if (is_def(hi))
        h = MIN(h, hi);
    if (is_def(lo))
        h = MAX(h, lo);
    return MAX(h, ly_edge_h(b));
}

/**
 * css-sizing-4: a width that comes from the height does not go below the content, unless min-width
 * says so.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param w (f32)
 * @param def_h (f32)
 * @return (f32)
 */
static f32 auto_min_w(Layout* L, LBox* b, f32 w, f32 def_h) {
    return b->ls->min_w.kind == LEN_AUTO && !scrolls(b)
               ? MAX(w, ly_minmax(L, b, def_h).min + ly_edge_w(b))
               : w;
}

/**
 * Return the fit-content width of a border box; h is its content height or INDEF.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @param h (f32)
 * @return (f32)
 */
static f32 fit(Layout* L, LBox* b, const Space* sp, f32 h) {
    MinMax m = ly_minmax(L, b, basis_inside(L, b, sp, h));
    f32 e    = ly_edge_w(b) + sbw(b);
    return MAX(m.min, MIN(m.max, sp->avail_w - margins_w(b) - e)) + e;
}

/**
 * Return the used border box width under these constraints.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @return (f32)
 */
f32 ly_used_w(Layout* L, LBox* b, const Space* sp) {
    if (is_def(sp->fix_w))
        return MAX(sp->fix_w, ly_edge_w(b));
    if (b->b.is_replaced) {
        f32 w, h;
        ly_replaced_size(L, b, sp, &w, &h);
        return w;
    }
    if (b->b.kind == BOX_TABLE_WRAPPER) {
        LBox* t = table_of(b);
        f32 w = 0, cap = 0;
        EACH_CHILD (c, b)
            if (c->b.kind == BOX_TABLE_CAPTION && !c->b.oof && !c->b.is_float)
                cap = MAX(cap, ly_contrib(L, c, INDEF).min);
        if (t) {
            Space s = *sp;
            s.flags |= SP_SHRINK;
            s.avail_w -= margins_w(b);
            ly_margins(t, 0);
            ly_edges(L, t, sp->edge);
            w = MAX(ly_used_w(L, t, &s), ly_minmax(L, t, INDEF).min + ly_edge_w(t));
        }
        return MAX(w, cap);
    }
    Len v          = sp->flags & SP_IGNORE_W ? (Len){.kind = LEN_AUTO} : b->ls->width;
    f32 w          = ly_len_w(L, b, v, sp), cw;
    bool intrinsic = keyword(v);
    if (intrinsic && ly_ratio(b) > 0 && is_def(cw = ly_def_h(L, b, sp, INDEF)))
        return ly_clamp_w(L, b, sp, auto_min_w(L, b, w, cw));
    if (!is_def(w)) {
        f32 dh = ly_def_h(L, b, sp, INDEF);
        if (is_def(dh) && ly_ratio(b) > 0) {
            return ly_clamp_w(
                L, b, sp,
                ly_sized(b, v, auto_min_w(L, b, w_from_h(b, dh + ly_edge_h(b) + ly_sb_h(b)), dh),
                         ly_edge_w(b) + sbw(b), sp->cbw));
        }
        if (b->is_control && (ly_control_size(L, b, &cw, &dh), is_def(cw)))
            w = cw + ly_edge_w(b) + sbw(b);
        else if (sp->flags & SP_SHRINK || b->shrinks || !isfinite(sp->avail_w))
            w = fit(L, b, sp, dh);
        else
            w = MAX(sp->avail_w - margins_w(b), ly_edge_w(b));
        w         = ly_sized(b, v, w, ly_edge_w(b) + sbw(b), sp->cbw);
        intrinsic = true;
    }
    if (intrinsic)
        w = ly_transferred(L, b, sp, w);
    return ly_clamp_w(L, b, sp, w);
}

/**
 * Quirks: an auto-height html or body reaches the bottom of the viewport.
 * @param L (const Layout*)
 * @param b (const LBox*)
 * @param sp (const Space*)
 * @return (f32)
 */
static f32 quirk_fill(const Layout* L, const LBox* b, const Space* sp) {
    if (!L->quirks || b->b.is_float || b->b.oof || b->wm || !is_root_or_body(b))
        return INDEF;
    f32 h = is_def(sp->cbh) ? sp->cbh : sp->quirk_h;
    return is_def(h) ? MAX(0, h - b->m.t - b->m.b) : INDEF;
}

/**
 * Return what percentage heights inside b refer to in quirks mode, INDEF when nothing.
 * @param L (const Layout*)
 * @param b (const LBox*)
 * @param sp (const Space*)
 * @return (f32)
 */
f32 ly_quirk_h(const Layout* L, const LBox* b, const Space* sp) {
    if (!L->quirks || (b->b.parent && b->b.parent->kind == BOX_TABLE_CELL))
        return INDEF;
    f32 f = quirk_fill(L, b, sp);
    return is_def(f) ? MAX(0, f - ly_edge_h(b)) : is_def(sp->cbh) ? sp->cbh : sp->quirk_h;
}

/**
 * Return the content height if it is known before layout, else INDEF.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @param w (f32)
 * @return (f32)
 */
f32 ly_def_h(Layout* L, LBox* b, const Space* sp, f32 w) {
    f32 e = ly_edge_h(b) + ly_sb_h(b);
    if (b->b.kind == BOX_VIEWPORT)
        return MAX(0, (b->wm ? L->vw : L->vh) - e);
    if (is_def(sp->fix_h))
        return sp->flags & SP_SOFT_H ? INDEF : MAX(0, sp->fix_h - e);
    if (sp->flags & SP_IGNORE_H)
        return INDEF;
    Len v = b->ls->height;
    f32 h = ly_len_h(L, b, v, sp, INDEF);
    if (!is_def(h) && is_def(w) && ly_ratio(b) > 0)
        h = h_from_w(b, w);
    return is_def(h) ? MAX(0, ly_clamp_h(L, b, sp, h, INDEF) - e) : INDEF;
}

/**
 * Return the used border box height once the height of the content is known.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @param content_h (f32)
 * @return (f32)
 */
f32 ly_used_h(Layout* L, LBox* b, const Space* sp, f32 content_h) {
    f32 e = ly_edge_h(b);
    if (b->b.kind == BOX_VIEWPORT)
        return b->wm ? L->vw : L->vh;
    if (is_def(sp->fix_h))
        return MAX(sp->fix_h, e);
    if (b->b.kind == BOX_TABLE_WRAPPER)
        return content_h;
    Len v = sp->flags & SP_IGNORE_H ? (Len){.kind = LEN_AUTO} : b->ls->height;
    f32 h = ly_len_h(L, b, v, sp, INDEF);
    if (!is_def(h)) {
        h = content_h + e + ly_sb_h(b);
        if (ly_ratio(b) > 0 && !(sp->flags & SP_IGNORE_H)) {
            f32 r = h_from_w(b, b->w);
            h     = b->ls->min_h.kind == LEN_AUTO && !scrolls(b) ? MAX(r, h) : r;
        }
        f32 q = L->pages ? INDEF : quirk_fill(L, b, sp);
        if (is_def(q))
            h = MAX(h, q);
        h = ly_sized(b, v, h, e + ly_sb_h(b), height_basis(L, b, sp));
    }
    h = ly_clamp_h(L, b, sp, h, content_h);
    return b->b.kind == BOX_TABLE ? MAX(h, content_h + e + ly_sb_h(b)) : h;
}

/**
 * Note that the boxes below c are not where its layouts have put them any more.
 * @param c (LBox*)
 * @return (void)
 */
void ly_spoil(LBox* c) {
    c->stale = true;
    for (int i = 0; i < c->nmeasured; i++)
        c->measured[i].intact = false;
}

/**
 * Return contain-intrinsic-width/height, "auto? [none | <length>]", in px; INDEF for none.
 * @param b (const LBox*)
 * @param width (bool)
 * @return (f32)
 */
f32 ly_contain_intrinsic(const LBox* b, bool width) {
    if (b->wm)
        width = !width;
    Str s =
        style_text(b->b.cs, width ? PROP_contain_intrinsic_width : PROP_contain_intrinsic_height);
    ptrdiff_t sp = str_find_ch(s, ' ');
    if (sp >= 0)
        s = str_sub(s, (size_t)sp + 1, s.n);
    f32 v;
    return s.n && css_parse_length(s, b->b.cs->font_size, &v) ? MAX(v, 0) : INDEF;
}

/**
 * Tell whether content-visibility hides the content of a box.
 * @param b (const LBox*)
 * @return (bool)
 */
static bool skips_contents(const LBox* b) { return box_skips_contents(&b->b); }

/**
 * Tell whether containment makes a box size itself on this axis as if it were empty.
 * @param b (const LBox*)
 * @param width (bool)
 * @return (bool)
 */
bool ly_size_contained(const LBox* b, bool width) {
    u8 c = b->ls->contain;
    if (b->b.kind == BOX_INLINE || b->b.kind == BOX_VIEWPORT ||
        b->b.cs->display == DISP_RUBY_TEXT ||
        (b->b.kind >= BOX_TABLE && b->b.kind < BOX_TABLE_CAPTION))
        return false;
    return c & 1 || (width && c & 2) || skips_contents(b) || b->ls->container_type == 1 ||
           (width && b->ls->container_type == 2);
}

/**
 * Return the cached intrinsic widths of the content box, for this content height or INDEF.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param content_h (f32)
 * @return (MinMax)
 */
MinMax ly_minmax(Layout* L, LBox* b, f32 content_h) {
    if (b->mm_valid && b->mm_h == content_h)
        return b->mm;
    if (!b->mm_valid)
        b->mm_nold = 0;

    for (int i = 0; i < b->mm_nold; i++)
        if (b->mm_old[i].h == content_h)
            return b->mm_old[i].mm;
    MinMax m       = {0, 0};
    f32 cw         = INDEF, ch;
    const Algo* a  = ly_algo(b);
    const u32 laid = L->laid, asks = L->asks;
    if (b->is_control)
        ly_control_size(L, b, &cw, &ch);
    if (is_def(cw))
        m.min = m.max = cw;
    else if (ly_size_contained(b, true))
        m.min = m.max = def_or(ly_contain_intrinsic(b, true), 0);
    else if (a)
        m = a->minmax(L, b, content_h);
    if (L->laid != laid) {
        if (L->measuring)
            b->stale = true;
        else
            ly_spoil(b);
        L->shortcuts++;
    }
    b->mm_asks |= L->asks != asks;
    m.min = isfinite(m.min) ? MAX(m.min, 0) : 0;
    m.max = isfinite(m.max) ? MAX(m.max, m.min) : m.min;
    if (b->mm_valid) {
        memmove(b->mm_old + 1, b->mm_old, sizeof b->mm_old - sizeof b->mm_old[0]);
        b->mm_old[0].mm = b->mm;
        b->mm_old[0].h  = b->mm_h;
        b->mm_nold      = (u8)MIN(b->mm_nold + 1, 3);
    }
    b->mm       = m;
    b->mm_h     = content_h;
    b->mm_valid = true;
    return m;
}

typedef struct SavedEdges {
    Edges pad, bor, sb, m;
} SavedEdges;

/**
 * Return the edges of a box, for restore_edges().
 * @param c (const LBox*)
 * @return (SavedEdges)
 */
static SavedEdges save_edges(const LBox* c) { return (SavedEdges){c->pad, c->bor, c->sb, c->m}; }

/**
 * Set the edges of a box to those saved.
 * @param c (LBox*)
 * @param s (SavedEdges)
 * @return (void)
 */
static void restore_edges(LBox* c, SavedEdges s) {
    c->pad = s.pad;
    c->bor = s.bor;
    c->sb  = s.sb;
    c->m   = s.m;
}

/**
 * Tell whether a size is as wide as the content, but only up to the room there is.
 * @param l (Len)
 * @return (bool)
 */
static bool by_room(Len l) { return l.kind == LEN_FIT_CONTENT && !len_has_arg(l); }

/**
 * Bring the contributions of a child within its limits.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param ps (const Space*)
 * @param r (MinMax)
 * @return (MinMax)
 */
static MinMax clamp_contrib(Layout* L, LBox* c, const Space* ps, MinMax r) {
    Space tight = *ps;
    if (by_room(c->ls->min_w) || by_room(c->ls->max_w))
        tight.avail_w = 0;
    return (MinMax){ly_clamp_w(L, c, &tight, r.min), ly_clamp_w(L, c, ps, r.max)};
}

/**
 * Return the min- and max-content contributions of a child, margins included.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param cbh (f32)
 * @return (MinMax)
 */
MinMax ly_contrib(Layout* L, LBox* c, f32 cbh) { return ly_contrib_h(L, c, cbh, INDEF); }

/**
 * Return the contributions like ly_contrib() for a child of this height, or INDEF.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param cbh (f32)
 * @param fix_h (f32)
 * @return (MinMax)
 */
MinMax ly_contrib_h(Layout* L, LBox* c, f32 cbh, f32 fix_h) {
    SavedEdges save = save_edges(c);
    ly_margins(c, 0);
    f32 mg   = c->m.l + c->m.r;
    Space ps = ly_space(INDEF, cbh);
    ps.fix_h = fix_h;
    MinMax r;
    if (c->orth) {
        f32 w, h;
        ps.avail_h = is_def(cbh) ? cbh : INDEF;
        ly_measure(L, c, &ps, &w, &h);
        c->m = save.m;
        return (MinMax){w + mg, w + mg};
    }
    ly_edges(L, c, 0);
    f32 e                  = ly_edge_w(c) + sbw(c);
    const ComputedStyle* s = c->ls;
    bool pct               = len_has_pct(s->width),
         pct_max           = s->max_w.kind == LEN_PCT ||
                   (s->max_w.kind == LEN_CALC && (s->max_w.calc || s->max_w.pct));
    if (c->b.is_replaced) {
        f32 w, h;
        ly_replaced_size(L, c, &ps, &w, &h);
        r = (MinMax){
            pct || pct_max
                ? MIN(w, is_def(ly_len_w(L, c, s->min_w, &ps)) ? ly_len_w(L, c, s->min_w, &ps) : e)
                : w,
            w};
        restore_edges(c, save);
        return (MinMax){r.min + mg, r.max + mg};
    }
    f32 w  = c->b.kind == BOX_TABLE_WRAPPER ? INDEF
             : (s->width.kind == LEN_FIT_CONTENT && !ly_ratio(c)) ||
                    (s->width.kind == LEN_STRETCH && !len_has_arg(s->width))
                 ? INDEF
                 : ly_len_w(L, c, s->width, &ps);
    f32 dh = ly_def_h(L, c, &ps, INDEF);
    if (is_def(dh) && ly_ratio(c) > 0 && (!is_def(w) || keyword(s->width))) {
        w = auto_min_w(L, c, w_from_h(c, dh + ly_edge_h(c)), dh);
        r = (MinMax){w, w};
    } else if (is_def(w))
        r = (MinMax){w, w};
    else {
        r = ly_minmax(L, c, basis_inside(L, c, &ps, dh));
        r.min += e;
        r.max += e;
        if (fit_arg(s->width)) {
            if (!s->width.pct)
                r.min = r.max = CLAMP(len_resolve(s->width, 0) - mg, r.min, r.max);
        }
        if (c->b.kind != BOX_TABLE_WRAPPER) {
            r.min = ly_sized(c, s->width, r.min, e, INDEF);
            r.max = ly_sized(c, s->width, r.max, e, INDEF);
        }
        if (c->is_control && pct)
            r.min = e;
        r.min = ly_transferred(L, c, &ps, r.min);
        r.max = ly_transferred(L, c, &ps, r.max);
    }
    if (c->b.kind != BOX_TABLE_WRAPPER)
        r = clamp_contrib(L, c, &ps, r);
    restore_edges(c, save);
    return (MinMax){r.min + mg, r.max + mg};
}

/**
 * Return the intrinsic border box widths of a child, its width property ignored.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param sp (const Space*)
 * @return (MinMax)
 */
MinMax ly_outer_minmax(Layout* L, LBox* c, const Space* sp) {
    if (c->orth) {
        Space s = *sp;
        f32 w, h;
        s.fix_w = INDEF;
        s.flags |= SP_IGNORE_W;
        ly_measure(L, c, &s, &w, &h);
        return (MinMax){w, w};
    }
    SavedEdges save = save_edges(c);
    ly_margins(c, sp->edge);
    ly_edges(L, c, sp->edge);
    MinMax r;
    if (c->b.is_replaced) {
        Space s = *sp;
        f32 w, h;
        s.fix_w = INDEF;
        s.flags |= SP_IGNORE_W;
        ly_replaced_size(L, c, &s, &w, &h);
        r = (MinMax){w, w};
    } else {
        f32 dh = ly_def_h(L, c, sp, INDEF);
        r      = ly_minmax(L, c, dh);
        r.min += ly_edge_w(c) + sbw(c);
        r.max += ly_edge_w(c) + sbw(c);
        if (is_def(dh) && ly_ratio(c) > 0)
            r.max = MAX(r.min, w_from_h(c, dh + ly_edge_h(c)));
    }
    restore_edges(c, save);
    return r;
}

/**
 * Lay out a box in its own axes, whatever is cached.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param sp (const Space*)
 * @return (void)
 */
static void layout_own(Layout* L, LBox* b, const Space* sp) {
    ly_touch(b);
    ly_edges(L, b, sp->edge);
    b->base1 = b->base2 = NAN;
    b->top = b->bottom = (Strut){0};
    b->collapses       = false;
    b->content_h       = 0;
    b->shifted         = 0;
    b->lead_push       = false;
    if (b->cols) {
        free(b->cols);
        b->cols = NULL;
    }
    if (b->b.is_replaced) {
        ly_replaced_size(L, b, sp, &b->w, &b->h);
        b->top    = strut_add(b->top, b->m.t);
        b->bottom = strut_add(b->bottom, b->m.b);
        return;
    }
    b->w   = ly_used_w(L, b, sp);
    f32 ew = ly_edge_w(b) + sbw(b), eh = ly_edge_h(b) + ly_sb_h(b);
    Inner in = {.w     = MAX(0, b->w - ew),
                .h     = ly_def_h(L, b, sp, b->w),
                .min_h = 0,
                .max_h = INFINITY,
                .sp    = sp};
    if (!(sp->flags & SP_IGNORE_H) && !is_def(sp->fix_h)) {
        f32 lo = ly_len_h(L, b, b->ls->min_h, sp, INDEF),
            hi = ly_len_h(L, b, b->ls->max_h, sp, INDEF);
        if (is_def(lo))
            in.min_h = MAX(0, lo - eh);
        if (is_def(hi))
            in.max_h = MAX(in.min_h, hi - eh);
    }
    b->def_h      = in.h;
    const Algo* a = ly_algo(b);
    const u8 lk = b->ls->min_h.kind, hk = b->ls->max_h.kind;
    if (is_def(in.h) && !is_def(sp->fix_h) && !(sp->flags & SP_IGNORE_H) &&
        (b->b.kind == BOX_FLEX || b->b.kind == BOX_GRID) &&
        ((lk >= LEN_MIN_CONTENT && lk <= LEN_FIT_CONTENT) ||
         (hk >= LEN_MIN_CONTENT && hk <= LEN_FIT_CONTENT))) {
        in.h = INDEF;
        L->measuring++;
        a->layout(L, b, &in);
        L->measuring--;
        in.h         = MAX(0, ly_used_h(L, b, sp, in.content_h) - eh);
        b->content_h = in.content_h = 0;
    }
    if (a)
        a->layout(L, b, &in);
    ly_slide_thumb(L, b, in.w);
    ly_page_items(L, b, &in);
    in.content_h = MAX(0, in.content_h);
    f32 cw, ch = INDEF;
    b->content_h = in.content_h;
    if (b->is_control)
        ly_control_size(L, b, &cw, &ch);
    f32 natural = is_def(ch)                    ? ch
                  : ly_size_contained(b, false) ? def_or(ly_contain_intrinsic(b, false), 0)
                                                : in.content_h;
    b->h        = ly_used_h(L, b, sp, natural);
    f32 room    = b->h - eh - in.content_h;
    u8 ac       = b->b.kind == BOX_BLOCK ? b->ls->align_content.kind : AL_NORMAL;
    if (b->center_y) {
        if (room > 0 || ly_centers_all(b))
            ly_shift_content(b, 0, room / 2);
    } else if (ac != AL_NORMAL && room != 0 &&
               (room > 0 || (b->ls->align_content.unsafe && !ly_is_scroller(b)))) {
        f32 k = ac == AL_CENTER || ac == AL_EVENLY || ac == AL_AROUND
                    ? (room < 0 && ac != AL_CENTER ? 0 : 0.5f)
                : ac == AL_END || ac == AL_FLEX_END || ac == AL_LAST_BASELINE ? 1
                                                                              : 0;
        if (k > 0)
            ly_shift_content(b, 0, room * k);
    }
    if (b->ls->contain & 4 || skips_contents(b))
        b->base1 = b->base2 = NAN;
}

/**
 * Keep the measured size of a box under its key before another layout replaces it.
 * @param c (LBox*)
 * @return (void)
 */
static void stash(LBox* c) {
    if (c->float_dep || c->floats)
        return;
    Measured m = {.key    = c->key,
                  .w      = c->w,
                  .h      = c->h,
                  .base1  = c->base1 - c->shifted,
                  .base2  = c->base2 - c->shifted,
                  .intact = !c->stale,
                  .asked  = c->asked};
    for (int i = 0; i < c->nmeasured; i++)
        if (!memcmp(&c->key, &c->measured[i].key, SPACE_KEY)) {
            m.intact |= c->measured[i].intact;
            c->measured[i] = m;
            return;
        }
    if (c->nmeasured == c->cap_measured && c->cap_measured < NMEASURED) {
        c->cap_measured  = c->cap_measured ? (u8)MIN(c->cap_measured * 2, NMEASURED) : 3;
        c->measured      = xrealloc(c->measured, c->cap_measured * sizeof *c->measured);
        c->next_measured = c->nmeasured;
    }
    if (!c->nmeasured)
        c->next_measured = 0;
    c->measured[c->next_measured] = m;
    c->next_measured              = (u8)((c->next_measured + 1) % c->cap_measured);
    c->nmeasured                  = (u8)MIN(c->nmeasured + 1, c->cap_measured);
}

/**
 * Tell whether a layout depends on columns or a clamp around it, or on the floats there in a way
 * that a number cannot tell. floats gets that number.
 * @param c (const LBox*)
 * @param s (const Space*)
 * @param floats (u64*)
 * @return (bool)
 */
static bool flow_dependent(const LBox* c, const Space* s, u64* floats) {
    *floats = 0;
    if (s->frag_h > 0 || (s->bfc && (c->leaks_floats || s->bfc->mc || s->bfc->frag_h > 0 ||
                                     s->bfc->clamp || s->bfc->clamped)))
        return true;
    if (s->bfc)
        *floats = ly_floats_near(s->bfc, s->bfc_x, s->bfc_y);
    return *floats == 1;
}

/**
 * While something is only being measured, a size found in the cache is as good as a layout: the
 * geometry below stays that of another key and the box is marked stale.
 * @param L (const Layout*)
 * @param c (LBox*)
 * @param s (const Space*)
 * @return (const Measured*)
 */
static const Measured* recall(const Layout* L, LBox* c, const Space* s) {
    for (int i = 0; i < c->nmeasured; i++) {
        Measured* m = &c->measured[i];
        if (memcmp(s, &m->key, SPACE_KEY))
            continue;
        if (m->past)
            return NULL;
        m->asked = L->gen;
        return m;
    }
    return NULL;
}

/**
 * Tell whether the geometry below a box that was just laid out is of another size, because a box
 * in it was only measured.
 * @param b (const LBox*)
 * @return (bool)
 */
static bool holds_stale(const LBox* b) {
    EACH_CHILD (c, b)
        if (!c->b.oof && (c->stale || (!ly_algo(c) && c->b.first && holds_stale(c))))
            return true;
    return false;
}

/**
 * css-writing-modes-4 7.3: how long the lines of an orthogonal flow may get when the containing
 * block's height is not known.
 * @param L (const Layout*)
 * @param c (const LBox*)
 * @return (f32)
 */
static f32 orthogonal_room(const Layout* L, const LBox* c) {
    f32 room          = c->wm ? L->vh : L->vw;
    const LBox* first = ly_parent(c);
    for (const LBox* p = first; p && p->b.kind != BOX_VIEWPORT && (p->wm != 0) != (c->wm != 0);
         p             = ly_parent(p)) {
        if (p->b.kind == BOX_INLINE || p->b.anonymous) {
            if (p == first)
                first = ly_parent(p);
            continue;
        }
        if (p != first && !ly_is_scroller(p))
            continue;
        const ComputedStyle* s = p->ls;
        f32 e = s->box_sizing == 1 ? ly_edge_h(p) : 0, lim = INFINITY;
        if (s->height.kind == LEN_PX)
            lim = s->height.v;
        if (s->max_h.kind == LEN_PX)
            lim = MIN(lim, s->max_h.v);
        if (isfinite(lim) && s->min_h.kind == LEN_PX)
            lim = MAX(lim, s->min_h.v);
        room = MIN(room, MAX(0, lim - e));
        if (ly_is_scroller(p))
            break;
    }
    return room;
}

/**
 * Return the constraints of a child in its own axes, with room for orthogonal flows.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param sp (const Space*)
 * @return (Space)
 */
static Space final_space(Layout* L, LBox* c, const Space* sp) {
    Space s = ly_own_space(c, sp);
    if (c->orth && !is_def(s.avail_w))
        s.avail_w = s.cbw = is_def(s.cbw) ? s.cbw : orthogonal_room(L, c);
    return s;
}

/**
 * Tell whether the layout that c has is right in columns too: neither where it was laid out nor
 * where it is now does a cut go through anything in it that cares.
 * @param L (const Layout*)
 * @param c (LBox*)
 * @param s (const Space*)
 * @return (bool)
 */
static bool stays_uncut(const Layout* L, LBox* c, const Space* s) {
    Bfc* f = s->bfc;
    if (!f || L->pages || !f->mc || !c->valid || !c->uncut || c->stale || c->leaks_floats ||
        f->f.n || f->clamp || f->clamped || memcmp(s, &c->key, SPACE_KEY))
        return false;
    const f32 z = s->bfc_y + c->in_deep;
    if (!f->dry && (f->frag_h <= 0 || (c->in_top_margin && ly_frag_top(f, s->bfc_y)) ||
                    z > ly_frag_next(f, s->bfc_y) - 0.02f))
        return false;
    f->tallest = MAX(f->tallest, c->in_tallest);
    f->deep    = MAX(f->deep, z);
    f->top_margin |= c->in_top_margin;
    return true;
}

/**
 * Lay out the inside of a box and note what columns have to do with it.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param s (const Space*)
 * @return (void)
 */
static void layout_noted(Layout* L, LBox* c, const Space* s) {
    Bfc* f     = s->bfc;
    c->uncut   = true;
    c->in_deep = 0;
    if (!f) {
        layout_own(L, c, s);
        return;
    }
    const f32 tallest = f->tallest, deep = f->deep;
    const bool pushed = f->pushed, top_margin = f->top_margin;
    const size_t sets = ly_mc_sets(f);
    f->tallest        = 0;
    f->deep           = -INFINITY;
    f->pushed = f->top_margin = false;
    layout_own(L, c, s);
    c->uncut         = !f->pushed && !(f->mc && f->f.n);
    c->in_tallest    = f->tallest;
    c->in_deep       = f->deep - s->bfc_y;
    c->in_top_margin = f->top_margin;
    if (ly_mc_sets(f) == sets)
        f->tallest = MAX(f->tallest, tallest);
    f->deep = MAX(f->deep, deep);
    f->pushed |= pushed;
    f->top_margin |= top_margin;
}

/**
 * Lay out a child, or return at once when nothing changed; sets its size and margins.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param sp (const Space*)
 * @return (void)
 */
void ly_layout(Layout* L, LBox* c, const Space* sp) {
    Space s = final_space(L, c, sp);
    ly_margins(c, sp->edge);
    u64 floats;
    bool dep = flow_dependent(c, &s, &floats);
    c->cut   = false;
    L->asks++;
    if (stays_uncut(L, c, &s)) {
        c->asked = L->gen;
        return;
    }
    if (c->valid) {
        if (!dep && !c->float_dep && c->floats == floats && !memcmp(&s, &c->key, SPACE_KEY)) {
            c->asked = L->gen;
            if (!c->stale)
                return;
            if (L->measuring) {
                L->shortcuts++;
                return;
            }
        } else if (!s.bfc)
            stash(c);
    }
    if (L->poll && !(++L->polls % POLL_STEP) && !L->stopped)
        L->stopped = L->poll(L->poll_ud);
    if (UNLIKELY(L->stopped))
        return;
    L->laid++;
    const Measured* hit = !s.bfc && s.frag_h <= 0 ? recall(L, c, &s) : NULL;
    if (hit && (hit->intact || L->measuring)) {
        c->w     = hit->w;
        c->h     = hit->h;
        c->base1 = hit->base1 + c->shifted;
        c->base2 = hit->base2 + c->shifted;
        c->stale = !hit->intact;
        if (c->stale)
            L->shortcuts++;
        else
            ly_edges(L, c, s.edge);
    } else {
        u32 n = L->shortcuts;
        ly_spoil(c);
        c->laid_gen = L->gen;
        layout_noted(L, c, &s);
        c->stale = L->shortcuts != n && holds_stale(c);
    }
    c->key       = s;
    c->key.bfc   = NULL;
    c->key.rows  = NULL;
    c->valid     = true;
    c->asked     = L->gen;
    c->float_dep = dep;
    c->floats    = floats;
}

/**
 * Return the border box size a child would get, in the axes of the parent.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param sp (const Space*)
 * @param w (f32*)
 * @param h (f32*)
 * @return (void)
 */
void ly_measure(Layout* L, LBox* c, const Space* sp, f32* w, f32* h) {
    Space s           = final_space(L, c, sp);
    const Measured* m = c->valid && !memcmp(&s, &c->key, SPACE_KEY) ? NULL : recall(L, c, &s);
    if (m) {
        L->asks++;
        *w = c->orth ? m->h : m->w;
        *h = c->orth ? m->w : m->h;
        ly_margins(c, sp->edge);
        return;
    }
    L->measuring++;
    ly_layout(L, c, sp);
    L->measuring--;
    *w = ly_pw(c);
    *h = ly_ph(c);
}

/**
 * Measure a table cell's height and first baseline, keeping its committed layout key on a hit.
 * @param L (Layout*)
 * @param c (LBox*)
 * @param sp (const Space*)
 * @param h (f32*)
 * @param base1 (f32*)
 * @return (void)
 */
void ly_cell_measure(Layout* L, LBox* c, const Space* sp, f32* h, f32* base1) {
    Space s           = final_space(L, c, sp);
    const Measured* m = c->valid && !memcmp(&s, &c->key, SPACE_KEY) ? NULL : recall(L, c, &s);
    if (m) {
        L->asks++;
        *h     = c->orth ? m->w : m->h;
        *base1 = m->base1;
        ly_margins(c, sp->edge);
        return;
    }
    L->measuring++;
    ly_layout(L, c, sp);
    L->measuring--;
    *h     = ly_ph(c);
    *base1 = c->base1 - c->shifted;
}

/**
 * Return which part of the free space an alignment leaves before the box, 0 to 1.
 * @param a (Align)
 * @param rev (bool)
 * @param self_rev (bool)
 * @return (f32)
 */
f32 ly_align_k(Align a, bool rev, bool self_rev) {
    switch (a.kind) {
    case AL_CENTER:
    case AL_ANCHOR_CENTER:
        return 0.5f;
    case AL_END:
    case AL_FLEX_END:
    case AL_LAST_BASELINE:
        return rev ? 0 : 1;
    case AL_SELF_START:
        return self_rev ? 1 : 0;
    case AL_SELF_END:
        return self_rev ? 0 : 1;
    case AL_LEFT:
        return 0;
    case AL_RIGHT:
        return 1;
    default:
        return rev ? 1 : 0;
    }
}

/**
 * Tell whether align-self or justify-self says unsafe.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @return (bool)
 */
bool ly_unsafe(const ComputedStyle* cs, int prop) {
    return prop == PROP_align_self ? cs->align_self.unsafe : cs->justify_self.unsafe;
}

/**
 * Tell whether the own start side is at the high end of a physical axis.
 * @param b (const LBox*)
 * @param horizontal (bool)
 * @return (bool)
 */
bool ly_self_rev(const LBox* b, bool horizontal) {
    const u8 wm = ly_wm(b->b.cs);
    return horizontal == !wm ? ly_rtl(b) != (wm == 3) : wm == 1;
}

/**
 * Tell whether the own start side is at the high end of an axis of the parent.
 * @param b (const LBox*)
 * @param p (const LBox*)
 * @param x (bool)
 * @return (bool)
 */
bool ly_self_rev_in(const LBox* b, const LBox* p, bool x) {
    return x ? ly_self_rev(b, !p->wm) != (p->wm == 3) : ly_self_rev(b, p->wm != 0) != (p->wm == 1);
}

/**
 * Move the children of p, those of inline boxes included.
 * @param p (LBox*)
 * @param dx (f32)
 * @param dy (f32)
 * @return (void)
 */
static void shift_children(LBox* p, f32 dx, f32 dy) {
    EACH_CHILD (c, p) {
        if (c->b.kind == BOX_INLINE) {
            shift_children(c, dx, dy);
            continue;
        }
        c->x += dx;
        c->y += dy;
        c->sx += dx;
        c->sy += dy;
    }
}

/**
 * Move all that a box contains, its lines, columns and baselines included.
 * @param b (LBox*)
 * @param dx (f32)
 * @param dy (f32)
 * @return (void)
 */
void ly_shift_content(LBox* b, f32 dx, f32 dy) {
    ly_touch(b);
    shift_children(b, dx, dy);
    for (int i = 0; i < b->b.nlines; i++) {
        b->own_lines[i].x += dx;
        b->own_lines[i].y += dy;
        b->own_lines[i].baseline += dy;
    }
    for (int i = 0; b->cols && i < b->cols->n; i++) {
        b->cols->set[i].y0 += dy;
        b->cols->set[i].out += dy;
    }
    for (int i = 0; i < b->b.nfrags; i++) {
        b->lfrags[i].r.x += dx;
        b->lfrags[i].r.y += dy;
        b->lfrags[i].baseline += dy;
    }
    b->base1 += dy;
    b->base2 += dy;
}
