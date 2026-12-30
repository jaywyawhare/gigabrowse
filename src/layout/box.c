#include "internal.h"

/**
 * Turn the four sides of a style property from physical into flow axes, in place.
 * @param v (Len*)
 * @param wm (u8)
 * @return (void)
 */
static void turn4(Len* v, u8 wm) {
    Len t = v[SIDE_TOP], r = v[SIDE_RIGHT], b = v[SIDE_BOTTOM], l = v[SIDE_LEFT];
    v[SIDE_LEFT]   = wm == 3 ? b : t;
    v[SIDE_RIGHT]  = wm == 3 ? t : b;
    v[SIDE_TOP]    = wm == 1 ? r : l;
    v[SIDE_BOTTOM] = wm == 1 ? l : r;
}

#define SWAP(T, a, b)                                                                              \
    do {                                                                                           \
        T t_ = (a);                                                                                \
        (a)  = (b);                                                                                \
        (b)  = t_;                                                                                 \
    } while (0)

/**
 * Make room for n entries; true when the table was emptied and all must be linked again.
 * @param h (Chains*)
 * @param n (size_t)
 * @return (bool)
 */
bool ly_chains_grow(Chains* h, size_t n) {
    if (n <= h->cap && h->cap)
        return false;
    u32 cap = MAX(h->cap, 32);
    while (cap < n)
        cap *= 2;
    free(h->head);
    h->head = xcalloc(cap, sizeof *h->head);
    h->cap  = cap;
    return true;
}

/**
 * Enter a rotated style in the hash index.
 * @param L (Layout*)
 * @param i (size_t)
 * @return (void)
 */
static void link_rot(Layout* L, size_t i) {
    u32* at        = ly_chain(&L->rot_at, L->rot[i].base, NULL, (void*)(uintptr_t)L->rot[i].wm);
    L->rot[i].next = *at;
    *at            = (u32)i + 1;
}

/**
 * Free the rotated styles whose base style nothing else refers to.
 * @param L (Layout*)
 * @return (void)
 */
void ly_rot_sweep(Layout* L) {
    size_t n = 0;
    for (size_t i = 0; i < L->nrot; i++) {
        if (L->rot[i].base->refs > 1) {
            L->rot[n++] = L->rot[i];
            continue;
        }
        free(L->rot[i].rot);
        style_unref(L->rot[i].base);
    }
    if (n == L->nrot)
        return;
    L->nrot = n;
    memset(L->rot_at.head, 0, L->rot_at.cap * sizeof *L->rot_at.head);
    for (size_t i = 0; i < n; i++)
        link_rot(L, i);
}

/**
 * Turn the lengths of a style into the axes of a writing mode.
 * @param cs (ComputedStyle*)
 * @param wm (u8)
 * @param r (ComputedStyle*) room for the result
 * @return (ComputedStyle*) r, or cs where nothing turns
 */
ComputedStyle* ly_turned_style(ComputedStyle* cs, u8 wm, ComputedStyle* r) {
    if (!wm)
        return cs;
    *r = *cs;
    SWAP(Len, r->width, r->height);
    SWAP(Len, r->min_w, r->min_h);
    SWAP(Len, r->max_w, r->max_h);
    turn4(r->margin, wm);
    turn4(r->padding, wm);
    turn4(r->inset, wm);
    f32 t = r->border_w[0], rr = r->border_w[1], b = r->border_w[2], l = r->border_w[3];
    r->border_w[SIDE_LEFT]   = wm == 3 ? b : t;
    r->border_w[SIDE_RIGHT]  = wm == 3 ? t : b;
    r->border_w[SIDE_TOP]    = wm == 1 ? rr : l;
    r->border_w[SIDE_BOTTOM] = wm == 1 ? l : rr;
    SWAP(u8, r->overflow_x, r->overflow_y);
    if (r->aspect_ratio > 0)
        r->aspect_ratio = 1 / r->aspect_ratio;
    return r;
}

/**
 * Return a style seen in the axes of a writing mode, made on first use and owned by the layout.
 * @param L (Layout*)
 * @param cs (ComputedStyle*)
 * @param wm (u8)
 * @return (ComputedStyle*)
 */
static ComputedStyle* rotated(Layout* L, ComputedStyle* cs, u8 wm) {
    if (!wm)
        return cs;
    if (L->nrot)
        for (u32 i = *ly_chain(&L->rot_at, cs, NULL, (void*)(uintptr_t)wm); i;
             i     = L->rot[i - 1].next)
            if (L->rot[i - 1].base == cs && L->rot[i - 1].wm == wm)
                return L->rot[i - 1].rot;
    ComputedStyle* r = xmalloc(sizeof *r);
    ly_turned_style(cs, wm, r);
    r->refs = 1u << 30;
    style_ref(cs);
    if (L->nrot == L->caprot)
        L->rot = xreallocarray(L->rot, L->caprot = MAX((size_t)16, L->caprot * 2), sizeof *L->rot);
    L->rot[L->nrot++] = (struct RotEnt){cs, r, wm, 0};
    if (ly_chains_grow(&L->rot_at, L->nrot))
        for (size_t i = 0; i < L->nrot; i++)
            link_rot(L, i);
    else
        link_rot(L, L->nrot - 1);
    return r;
}

/**
 * May a and b count differently?
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool counts_otherwise(const ComputedStyle* a, const ComputedStyle* b) {
    return a->list_type != b->list_type || a->display != b->display || a->lang != b->lang ||
           a->quotes_auto != b->quotes_auto || a->contain != b->contain ||
           a->content_visibility != b->content_visibility ||
           a->container_type != b->container_type ||
           (a->cnt_inc != b->cnt_inc && !style_prop_eq(a, b, PROP_counter_increment)) ||
           (a->cnt_set != b->cnt_set && !style_prop_eq(a, b, PROP_counter_set)) ||
           (a->cnt_reset != b->cnt_reset && !style_prop_eq(a, b, PROP_counter_reset)) ||
           (a->content.items != b->content.items && !style_prop_eq(a, b, PROP_content)) ||
           (a->quotes != b->quotes && !style_prop_eq(a, b, PROP_quotes));
}

/**
 * May the box around an out-of-flow box give it another static position or grid area?
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool placed_otherwise(const ComputedStyle* a, const ComputedStyle* b) {
    return a->align_self.kind != b->align_self.kind ||
           a->justify_self.kind != b->justify_self.kind || a->direction != b->direction ||
           a->writing_mode != b->writing_mode ||
           memcmp(&a->row_start, &b->row_start, sizeof a->row_start) ||
           memcmp(&a->row_end, &b->row_end, sizeof a->row_end) ||
           memcmp(&a->col_start, &b->col_start, sizeof a->col_start) ||
           memcmp(&a->col_end, &b->col_end, sizeof a->col_end);
}

/**
 * Tell whether two lengths differ in kind or in px.
 * @param a (Len)
 * @param b (Len)
 * @return (bool)
 */
static bool other_px(Len a, Len b) { return a.kind != b.kind || a.v != b.v; }

/**
 * May an orthogonal flow somewhere in the box get other room? See orthogonal_room().
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool limits_otherwise(const ComputedStyle* a, const ComputedStyle* b) {
    return other_px(a->height, b->height) || other_px(a->max_h, b->max_h) ||
           other_px(a->min_h, b->min_h) || other_px(a->width, b->width) ||
           other_px(a->max_w, b->max_w) || other_px(a->min_w, b->min_w) ||
           a->box_sizing != b->box_sizing || a->overflow_x != b->overflow_x ||
           a->overflow_y != b->overflow_y;
}

/**
 * Tell whether a style refers to an image, or to something like a gradient.
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
static bool names_image(const ComputedStyle* cs) {
    bool any = cs->nbg || cs->nmask || cs->border_image.kind || cs->list_image.kind;
    for (int i = 0; i < cs->content.n; i++)
        any |= cs->content.items[i].kind == CT_IMAGE;
    return any;
}

/**
 * Tell whether two transform functions are of the same kind and stay in the plane.
 * @param a (const Transform*)
 * @param b (const Transform*)
 * @return (bool)
 */
static bool same_turn(const Transform* a, const Transform* b) {
    if (!a || !b)
        return a == b;
    if (a->kind != b->kind || a->kind == TF_MATRIX3D || a->kind == TF_PERSPECTIVE ||
        a->kind == TF_ROTATE3D)
        return false;
    return a->kind == TF_TRANSLATE ? a->v[0] == 0 && b->v[0] == 0
           : a->kind == TF_SCALE   ? a->v[2] == 1 && b->v[2] == 1
                                   : true;
}

/**
 * Tell whether the paint tree of src/paint stays right when a style replaces another: the common
 * animations, of transforms, opacity and colours, should not cost a new one in every frame.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool same_layers(const ComputedStyle* a, const ComputedStyle* b) {
    static const u16 may[] = {PROP_transform,
                              PROP_translate,
                              PROP_rotate,
                              PROP_scale,
                              PROP_opacity,
                              PROP_color,
                              PROP_background_color,
                              PROP_border_top_color,
                              PROP_border_right_color,
                              PROP_border_bottom_color,
                              PROP_border_left_color};
    bool same = (a->opacity < 1) == (b->opacity < 1) && a->nbg == b->nbg &&
                (a->bg_color.a > 0) == (b->bg_color.a > 0) && a->ntransform == b->ntransform;
    for (int i = 0; i < 3 && same; i++)
        same = same_turn(a->indiv_transform[i], b->indiv_transform[i]);
    for (int i = 0; i < a->ntransform && same; i++)
        same = same_turn(&a->transform[i], &b->transform[i]);
    return same && style_same_but(a, b, may, ARRAY_LEN(may));
}

/**
 * Note whether any box asks for a break between columns or pages.
 * @param L (Layout*)
 * @param cs (const ComputedStyle*)
 * @return (void)
 */
static void note_breaks(Layout* L, const ComputedStyle* cs) {
    L->has_breaks |= cs->break_before == BREAK_COLUMN || cs->break_after == BREAK_COLUMN;
    L->has_page_breaks |= (cs->break_before >= BREAK_PAGE && cs->break_before <= BREAK_VERSO) ||
                          (cs->break_after >= BREAK_PAGE && cs->break_after <= BREAK_VERSO);
}

/**
 * Give a box a style and derive its writing mode and rotated styles from it and its parent.
 * @param L (Layout*)
 * @param b (LBox*)
 * @param cs (ComputedStyle*)
 * @return (void)
 */
void ly_set_style(Layout* L, LBox* b, ComputedStyle* cs) {
    if (b->b.cs != cs) {
        const ComputedStyle* old = b->b.cs;
        if (old && L->has_orth && limits_otherwise(old, cs))
            L->rooms = true;
        if (L->has_counted && old && counts_otherwise(old, cs))
            L->recount = true;
        if (old && b->b.oof && b->b.parent && placed_otherwise(old, cs)) {
            ly_dirty(L, ly_container(b));
            if (b->area) {
                b->b.cb     = NULL;
                L->relinked = true;
            }
        }
        L->version++;
        if (!old || !same_layers(old, cs))
            L->tree_version++;
        style_ref(cs);
        style_unref(b->b.cs);
        b->b.cs = cs;
        ly_box_news(L, b);
        note_breaks(L, cs);
        L->rebordered = true;
        if (old)
            L->restyled = true;
        if (names_image(cs))
            L->images_version++;
    }
    LBox* p = ly_parent(b);

    bool in_flow_of_parent = b->b.kind == BOX_INLINE || b->b.kind == BOX_TEXT ||
                             b->b.kind == BOX_BR ||
                             (b->b.kind >= BOX_TABLE_SECTION && b->b.kind <= BOX_TABLE_ROW) ||
                             b->b.kind == BOX_TABLE_COL;
    u8 pwm                 = p ? p->wm : 0;
    b->wm   = p && in_flow_of_parent                                       ? pwm
              : b->b.kind == BOX_VIEWPORT                                  ? b->wm
              : p && p->b.kind == BOX_VIEWPORT && el_is(b->b.node, T_html) ? pwm
                                                                           : ly_wm(cs);
    b->orth = p && !b->wm != !pwm;
    L->has_orth |= b->orth;
    b->pwm = pwm;
    b->ls  = rotated(L, cs, b->wm);
    b->ps  = rotated(L, cs, p ? pwm : b->wm);
}

/**
 * Return the style of anonymous children of p with this display; p keeps the reference.
 * @param L (Layout*)
 * @param p (LBox*)
 * @param d (Display)
 * @return (ComputedStyle*)
 */
ComputedStyle* ly_anon_style(Layout* L, LBox* p, Display d) {
    (void)L;
    if (p->anon_of != p->b.cs || p->anon_cs->display != d) {
        style_unref(p->anon_cs);
        style_unref(p->anon_of);
        p->anon_cs = style_anonymous(p->b.cs, d);
        p->anon_of = p->b.cs;
        style_ref(p->anon_of);
    }
    return p->anon_cs;
}

/**
 * Note that a box got another style or text.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
void ly_box_news(Layout* L, LBox* b) {
    if (b->news)
        return;
    vec_push(&L->news, b);
    b->news = (u32)L->news.n;
}

/**
 * Create an unlinked box that needs layout; free it with ly_box_free().
 * @param L (Layout*)
 * @param k (BoxKind)
 * @param cs (ComputedStyle*)
 * @param n (Node*)
 * @return (LBox*)
 */
LBox* ly_box_new(Layout* L, BoxKind k, ComputedStyle* cs, Node* n) {
    LBox* b       = xcalloc(1, sizeof *b);
    L->rebordered = true;
    L->newborn++;
    b->remade = L->update_no;
    if (is_el(n))
        L->recount = true;
    b->b.kind      = (u8)k;
    b->b.node      = n;
    b->b.anonymous = !n;
    b->b.baseline = b->b.last_baseline = b->base1 = b->base2 = NAN;
    b->b.needs_layout = b->own_dirty = true;
    b->ifc_dirty                     = true;
    ly_set_style(L, b, cs);
    return b;
}

/**
 * Take a box out of its parent; does nothing when it has none.
 * @param c (LBox*)
 * @return (void)
 */
void ly_unlink(LBox* c) {
    Box *b = &c->b, *p = b->parent;
    if (!p)
        return;
    if (b->prev)
        b->prev->next = b->next;
    else
        p->first = b->next;
    if (b->next)
        b->next->prev = b->prev;
    else
        p->last = b->prev;
    b->parent = b->prev = b->next = NULL;
}

/**
 * Tell the ancestors of a box, up to the first one out of flow, that something in them has to be
 * laid out.
 * @param b (LBox*)
 * @return (void)
 */
static void tell_ancestors(LBox* b) {
    for (LBox *c = b, *p; !c->b.oof && (p = ly_parent(c)); c = p) {
        if (p->b.child_needs_layout)
            break;
        p->b.child_needs_layout = true;
    }
}

/**
 * Have the next commit go over a box.
 * @param b (LBox*)
 * @return (void)
 */
void ly_touch(LBox* b) {
    b->touched = true;
    for (LBox* p; !b->b.oof && (p = ly_parent(b)) && !p->child_touched; b = p)
        p->child_touched = true;
}

/**
 * Move a box into p before another child, or to the end when before is NULL.
 * @param p (LBox*)
 * @param c (LBox*)
 * @param before (LBox*)
 * @return (void)
 */
void ly_insert(LBox* p, LBox* c, LBox* before) {
    ly_unlink(c);
    c->b.parent = &p->b;
    c->b.next   = before ? &before->b : NULL;
    c->b.prev   = before ? before->b.prev : p->b.last;
    if (c->b.prev)
        c->b.prev->next = &c->b;
    else
        p->b.first = &c->b;
    if (before)
        before->b.prev = &c->b;
    else
        p->b.last = &c->b;
    ly_touch(c);
    if (c->b.child_needs_layout || (c->b.needs_layout && c->valid))
        tell_ancestors(c);
}

/**
 * Move a box to the end of p's children.
 * @param p (LBox*)
 * @param c (LBox*)
 * @return (void)
 */
void ly_append(LBox* p, LBox* c) { ly_insert(p, c, NULL); }

/**
 * Free a childless box with all it owns and clear the pointer of its node.
 * @param b (LBox*)
 * @return (void)
 */
static void free_one(LBox* b) {
    Node* n = b->b.node;
    if (n && n->box == b)
        n->box = NULL;
    ly_lines_drop(b);
    ly_ifc_free(b);
    vec_free(&b->ifc_texts);
    style_unref(b->first_line);
    style_unref(b->img_cs);
    style_unref(b->b.cs);
    style_unref(b->anon_cs);
    style_unref(b->anon_of);
    free(b->gen_text.n ? (void*)(uintptr_t)b->gen_text.p : NULL);
    free(b->measured);
    free(b->area);
    free(b->sub);
    if (b->b.kind == BOX_TABLE && b->priv)
        ly_table_free(b);
    else
        free(b->priv);
    free(b->cols);
    free(b->rows);
    ly_free_anchored(b);
    free(b->b.slices);
    free(b->b.ext);
    free(b);
}

/**
 * Unlink a box and free it with its subtree, without recursion.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
void ly_box_free(Layout* L, LBox* b) {
    L->version++;
    L->rebordered = L->order_old = true;
    L->tree_version++;
    ly_regraft(L, ly_parent(b));
    ly_unlink(b);
    for (LBox* n = b;;) {
        while (n->b.first)
            n = LB(n->b.first);
        LBox *up = ly_parent(n), *nx = ly_next(n);
        bool last = n == b;
        if (is_el(n->b.node))
            L->recount = true;
        if (up) {
            up->b.first = nx ? &nx->b : NULL;
            if (nx)
                nx->b.prev = NULL;
        }
        if (n->news)
            L->news.p[n->news - 1] = NULL;
        ly_unlist(L, n);
        free_one(n);
        if (last)
            return;
        n = nx ? nx : up;
    }
}

/**
 * Return the next box in preorder that is not below n, or NULL at the end of root.
 * @param n (LBox*)
 * @param root (const LBox*)
 * @return (LBox*)
 */
LBox* ly_walk_skip(LBox* n, const LBox* root) {
    while (n != root) {
        if (n->b.next)
            return LB(n->b.next);
        n = ly_parent(n);
    }
    return NULL;
}

/**
 * Return the next box in preorder inside root, or NULL at its end.
 * @param n (LBox*)
 * @param root (const LBox*)
 * @return (LBox*)
 */
LBox* ly_walk(LBox* n, const LBox* root) {
    return n->b.first ? LB(n->b.first) : ly_walk_skip(n, root);
}

/**
 * Return the nearest ancestor that is not an inline box, the origin of the position of b.
 * @param b (const LBox*)
 * @return (LBox*)
 */
LBox* ly_container(const LBox* b) {
    LBox* p = ly_parent(b);
    while (p && p->b.kind == BOX_INLINE)
        p = ly_parent(p);
    return p;
}

/**
 * Forget the cached sizes and margins of a box.
 * @param b (LBox*)
 * @return (void)
 */
void ly_drop_caches(LBox* b) {
    b->valid = b->mm_valid = b->mm_asks = false;
    b->nmeasured                        = 0;
    b->peek_gen                         = 0;
}

/**
 * Mark a box for layout that is another one now to the box around it too.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
void ly_dirty(Layout* L, LBox* b) {
    L->dirty          = true;
    b->b.needs_layout = b->own_dirty = true;
    tell_ancestors(b);
}

/**
 * Mark the container of inline content for layout and for collecting its items again.
 * @param L (Layout*)
 * @param b (LBox*)
 * @return (void)
 */
void ly_dirty_inline(Layout* L, LBox* b) {
    if (b->b.kind == BOX_TEXT || b->b.kind == BOX_INLINE || b->b.kind == BOX_BR)
        b = ly_container(b);
    if (!b)
        return;
    L->dirty          = true;
    b->ifc_dirty      = true;
    b->b.needs_layout = true;
    tell_ancestors(b);
}
