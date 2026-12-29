#include "internal.h"

/**
 * Return the matrix that moves by x, y.
 * @param x (f32)
 * @param y (f32)
 * @return (Mat)
 */
Mat pt_translate(f32 x, f32 y) { return (Mat){1, 0, 0, 1, x, y}; }

/**
 * Get the used border radii of b; false when it is square, as cells with collapsed borders are.
 * @param b (const Box*)
 * @param r (f32[BOX_CORNERS])
 * @return (bool)
 */
bool pt_radii(const Box* b, f32 r[BOX_CORNERS]) {
    if (b->kind == BOX_TABLE_CELL && b->cs->border_collapse) {
        memset(r, 0, 8 * sizeof *r);
        return false;
    }
    return box_radii(b->cs, b->w, b->h, r);
}

/**
 * Tell whether the viewport took over the overflow of b: of html, or body when html has none.
 * @param b (const Box*)
 * @return (bool)
 */
static bool lends_overflow(const Box* b) {
    if (b->anonymous || b->pseudo)
        return false;
    return el_is(b->node, T_html) ||
           (el_is(b->node, T_body) && b->parent && el_is(b->parent->node, T_html) &&
            b->parent->cs->overflow_x == OVF_VISIBLE && b->parent->cs->overflow_y == OVF_VISIBLE);
}

/**
 * Tell on which axes b clips its content; false when on none.
 * @param b (const Box*)
 * @param x (bool*)
 * @param y (bool*)
 * @return (bool)
 */
bool pt_used_overflow(const Box* b, bool* x, bool* y) {
    *x = *y = false;
    if (b->anonymous || b->is_replaced || b->kind == BOX_INLINE || b->kind == BOX_TEXT ||
        b->kind == BOX_BR || b->kind == BOX_TABLE_WRAPPER || b->kind == BOX_VIEWPORT ||
        (b->kind >= BOX_TABLE_SECTION && b->kind <= BOX_TABLE_ROW) || b->kind == BOX_TABLE_COL)
        return false;
    const ComputedStyle* s = b->cs;
    if (box_is_scroller(b) || (s->contain & 16 && s->display != DISP_RUBY_TEXT) ||
        s->content_visibility) {
        *x = *y = true;
        return true;
    }
    if ((s->overflow_x != OVF_CLIP && s->overflow_y != OVF_CLIP) || lends_overflow(b))
        return false;
    *x = s->overflow_x == OVF_CLIP;
    *y = s->overflow_y == OVF_CLIP;
    return true;
}

/**
 * Return what b clips its content to, relative to b; unbounded on an axis it does not clip.
 * @param b (const Box*)
 * @param x (bool)
 * @param y (bool)
 * @return (Rect)
 */
Rect pt_clip_rect(const Box* b, bool x, bool y) {
    Rect r = box_clip_edge(b);
    if (box_skips_contents(b))
        return (Rect){r.x, r.y, 0, 0};
    if (!x) {
        r.x = -1e7f;
        r.w = 2e7f;
    }
    if (!y) {
        r.y = -1e7f;
        r.h = 2e7f;
    }
    return r;
}

/**
 * Get the rectangle of the old `clip` property relative to b; false when it does not apply.
 * @param b (const Box*)
 * @param out (Rect*)
 * @return (bool)
 */
static bool clip_property(const Box* b, Rect* out) {
    Str s = b->oof ? style_text(b->cs, PROP_clip) : (Str){0};
    if (!str_starts(s, S("rect(")))
        return false;
    f32 v[4]      = {0, b->w, b->h, 0};
    const char *q = s.p + 5, *e = s.p + s.n;
    for (int i = 0; i < 4 && q < e; i++) {
        while (q < e && (*q == ' ' || *q == ','))
            q++;
        if (q < e && *q != 'a') {
            char* z;
            v[i] = strtof(q, &z);
            if (z == q)
                break;
        }
        while (q < e && *q != ' ' && *q != ',')
            q++;
    }
    *out = (Rect){v[3], v[0], MAX(0, v[1] - v[3]), MAX(0, v[2] - v[0])};
    return true;
}

/**
 * Return the overflow that decides on a scrollbar, for the viewport that of html or body.
 * @param b (const Box*)
 * @param axis (int)
 * @return (u8)
 */
static u8 bar_overflow(const Box* b, int axis) {
    const Box* s = b;
    if (b->kind == BOX_VIEWPORT) {
        const Box* h = b->first;
        while (h && !el_is(h->node, T_html))
            h = h->next;
        if (!h)
            return OVF_AUTO;
        s = h;
        if (h->cs->overflow_x == OVF_VISIBLE && h->cs->overflow_y == OVF_VISIBLE)
            for (const Box* c = h->first; c; c = c->next)
                if (el_is(c->node, T_body) && !c->pseudo) {
                    s = c;
                    break;
                }
        u8 o = axis ? s->cs->overflow_y : s->cs->overflow_x;
        return o == OVF_VISIBLE ? OVF_AUTO : o == OVF_CLIP ? OVF_HIDDEN : o;
    }
    return axis ? s->cs->overflow_y : s->cs->overflow_x;
}

/**
 * Relative to b's border box, without b's own scroll. false: no scrollbar on this axis.
 * @param b (const Box*)
 * @param axis (int)
 * @param track (Rect*)
 * @param thumb (Rect*)
 * @param classic (bool*)
 * @return (bool)
 */
bool pt_scrollbar(const Box* b, int axis, Rect* track, Rect* thumb, bool* classic) {
    if (!box_is_scroller(b) || b->is_replaced)
        return false;
    u8 o          = bar_overflow(b, axis);
    const Box* st = b->kind == BOX_VIEWPORT && b->first ? b->first : b;
    if (o != OVF_SCROLL && o != OVF_AUTO)
        return false;
    if (st->cs->scrollbar_width == 2)
        return false;
    f32 max[2];
    box_scroll_range((Box*)(uintptr_t)b, &max[0], &max[1]);
    f32 gut = axis ? b->sb_w : b->sb_h, other = axis ? b->sb_h : b->sb_w;
    *classic = gut > 0;
    if (!*classic && max[axis] <= 0)
        return false;
    f32 w     = *classic ? gut : st->cs->scrollbar_width == 1 ? 11 : 15;
    Rect in   = {b->bl, b->bt, b->w - b->bl - b->br, b->h - b->bt - b->bb};
    f32 cross = other > 0                                                             ? other
                : !*classic && max[!axis] > 0 && bar_overflow(b, !axis) >= OVF_SCROLL ? w
                                                                                      : 0;
    bool left = b->cs->direction == 1 && b->cs->writing_mode == 0 && b->kind != BOX_VIEWPORT;
    if (axis)
        *track = (Rect){left ? in.x : in.x + in.w - w, in.y, w, in.h - cross};
    else
        *track = (Rect){in.x + (left ? cross : 0), in.y + in.h - w, in.w - cross, w};
    f32 len = axis ? track->h : track->w, view = axis ? in.h - b->sb_h : in.w - b->sb_w,
        sc = axis ? b->scroll_y : b->scroll_x;
    if (!(len > 0) || !(view > 0) || track->w <= 0)
        return false;
    f32 size = CLAMP(len * view / (view + max[axis]), MIN(20, len), len),
        from = sc < 0 || (!axis && left) ? max[axis] + sc : sc,
        at   = max[axis] > 0 ? (len - size) * CLAMP(from / max[axis], 0, 1) : 0;
    *thumb   = *track;
    if (axis) {
        thumb->y += at;
        thumb->h = size;
    } else {
        thumb->x += at;
        thumb->w = size;
    }
    return true;
}

/**
 * Tell whether b holds the pictures of a view transition, which stay where the viewport is.
 * @param b (const Box*)
 * @return (bool)
 */
static bool is_overlay(const Box* b) {
    return is_el(b->node) && ((const Element*)b->node)->state & EL_OVERLAY;
}

/**
 * Everything between b's border box space and the page (or root).
 * @param b (const Box*)
 * @param root (const Box*)
 * @param vsx (f32)
 * @param vsy (f32)
 * @param own (bool)
 * @return (Mat)
 */
static Mat space_of(const Box* b, const Box* root, f32 vsx, f32 vsy, bool own) {
    Mat m           = own ? box_transform((Box*)(uintptr_t)b) : MAT_ID;
    const Box* skip = NULL;
    for (; b && b != root && b->kind != BOX_VIEWPORT;) {
        m.e += b->x;
        m.f += b->y;
        if (b->oof && !skip) {
            skip = b->cb;
            if ((b->cs->position == POS_FIXED || is_overlay(b)) && b->cb &&
                b->cb->kind == BOX_VIEWPORT) {
                m.e += vsx;
                m.f += vsy;
            }
        }
        const Box* p = b->parent;
        if (p && p == skip)
            skip = NULL;
        if (p && p->kind != BOX_VIEWPORT && !skip) {
            m.e -= p->scroll_x;
            m.f -= p->scroll_y;
        }
        b = p;
        if (b && b != root && b->kind != BOX_VIEWPORT) {
            const ComputedStyle* s = b->cs;
            if (s->motion || s->ntransform || s->indiv_transform[0] || s->indiv_transform[1] ||
                s->indiv_transform[2])
                m = mat_mul(box_transform((Box*)(uintptr_t)b), m);
        }
    }
    return m;
}

/**
 * Return the matrix from the space of b, its transform included, to the page or to root.
 * @param t (const PTree*)
 * @param b (const Box*)
 * @param root (const Box*)
 * @param vsx (f32)
 * @param vsy (f32)
 * @return (Mat)
 */
Mat pt_space(const PTree* t, const Box* b, const Box* root, f32 vsx, f32 vsy) {
    UNUSED(t);
    return space_of(b, root, vsx, vsy, b != root);
}

/**
 * Return the matrix from b to the page or to root without the transform of b itself.
 * @param b (const Box*)
 * @param root (const Box*)
 * @param vsx (f32)
 * @param vsy (f32)
 * @return (Mat)
 */
Mat pt_outer_space(const Box* b, const Box* root, f32 vsx, f32 vsy) {
    return space_of(b, root, vsx, vsy, false);
}

/**
 * Return the matrix from the space of a layer to the page or to root.
 * @param t (const PTree*)
 * @param l (const Layer*)
 * @param root (const Box*)
 * @param vsx (f32)
 * @param vsy (f32)
 * @return (Mat)
 */
Mat pt_layer_space(const PTree* t, const Layer* l, const Box* root, f32 vsx, f32 vsy) {
    if (!l->cont)
        return pt_space(t, l->q->b, root, vsx, vsy);
    if (l->cont == root)
        return pt_translate(-l->cont->scroll_x, -l->cont->scroll_y);
    Mat m = pt_space(t, l->cont, root, vsx, vsy);
    return l->cont->kind != BOX_VIEWPORT
               ? mat_mul(m, pt_translate(-l->cont->scroll_x, -l->cont->scroll_y))
               : m;
}

/**
 * Tell whether a style has a transform, perspective or anything else that makes a 3D space.
 * @param s (const ComputedStyle*)
 * @return (bool)
 */
static bool transformed(const ComputedStyle* s) {
    return s->motion || s->ntransform || s->indiv_transform[0] || s->indiv_transform[1] ||
           s->indiv_transform[2] || s->perspective.kind != LEN_NONE || s->preserve_3d;
}

/**
 * Tell whether b or a box around it is transformed, which makes fixed backgrounds scroll.
 * @param b (const Box*)
 * @return (bool)
 */
bool pt_turned(const Box* b) {
    for (; b && b->kind != BOX_VIEWPORT; b = b->parent)
        if (b->kind != BOX_INLINE && !b->anonymous &&
            (transformed(b->cs) || b->cs->will_change & 8))
            return true;
    return false;
}

/**
 * Tell whether b is a modal dialog, fullscreen, an open popover, or the ::backdrop of one.
 * @param b (const Box*)
 * @return (bool)
 */
static bool in_top_layer(const Box* b) {
    return !b->anonymous && is_el(b->node) && (!b->pseudo || b->pseudo == PSEUDO_BACKDROP + 1) &&
           ((Element*)b->node)->state & (EL_ON_TOP | EL_OVERLAY);
}

/**
 * Tell whether a style draws the box and all in it as one: opacity, filters, blending, clips,
 * masks.
 * @param s (const ComputedStyle*)
 * @return (bool)
 */
static bool has_group_effect(const ComputedStyle* s) {
    for (int i = 0; i < s->nmask; i++)
        if (s->mask[i].img.kind != IMG_NONE)
            return true;
    return s->opacity < 1 || s->nfilter || s->nbackdrop || s->isolation || s->mix_blend ||
           s->clip_path.kind;
}

/**
 * Return 0 for a box painted with its parent, 1: positioned with z-index auto, 2: stacking context.
 * @param b (const Box*)
 * @return (int)
 */
static int layer_kind(const Box* b) {
    if (b->anonymous || b->kind == BOX_TEXT || b->kind == BOX_BR || b->kind == BOX_MARKER ||
        b->kind == BOX_TABLE_COL || b->pseudo == PSEUDO_MARKER + 1)
        return 0;
    if (b->kind == BOX_TABLE && b->parent && b->parent->kind == BOX_TABLE_WRAPPER)
        return 0;
    if (b->kind == BOX_VIEWPORT)
        return 2;
    const ComputedStyle* s = b->cs;
    if (b->parent && b->parent->kind == BOX_SVG_ROOT)
        return 2;
    bool item = b->parent && (b->parent->kind == BOX_FLEX || b->parent->kind == BOX_GRID);
    if (((s->position != POS_STATIC || item) && !s->z_auto) || s->position == POS_FIXED ||
        s->position == POS_STICKY || has_group_effect(s) || s->will_change & 1 ||
        (b->kind != BOX_INLINE &&
         (transformed(s) || box_is_contained(b) ||
          (s->backface_hidden && b->parent && b->parent->cs->preserve_3d))) ||
        el_is(b->node, T_html) || in_top_layer(b) || pt_in_transition(s))
        return 2;
    return s->position != POS_STATIC;
}

/**
 * Tell whether b may paint the native look of a control, or what a control shows without it.
 * @param b (const Box*)
 * @return (bool)
 */
static bool has_look(const Box* b) {
    return is_el(b->node) &&
           (b->cs->appearance || paint_has_inside((const Element*)b->node, b->cs));
}

/**
 * Tell whether b may paint something of its own: background, border, shadow, native look.
 * @param b (const Box*)
 * @return (bool)
 */
static bool has_decor(const Box* b) {
    const ComputedStyle* s = b->cs;
    if (b->anonymous && !b->is_replaced)
        return false;
    return pt_seen(s->bg_color) || s->nbg || s->border_shape || s->nbox_shadow || b->bt > 0 ||
           b->br > 0 || b->bb > 0 || b->bl > 0 || s->border_image.kind ||
           (b->kind == BOX_TABLE && s->border_collapse) || (b->kind == BOX_BLOCK && b->ext) ||
           has_look(b);
}

/**
 * Return the bounds of two rectangles, an empty one not counting.
 * @param a (Rect)
 * @param b (Rect)
 * @return (Rect)
 */
static Rect join(Rect a, Rect b) {
    if (rect_empty(b))
        return a;
    if (rect_empty(a))
        return b;
    f32 x = MIN(a.x, b.x), y = MIN(a.y, b.y);
    return (Rect){x, y, MAX(a.x + a.w, b.x + b.w) - x, MAX(a.y + a.h, b.y + b.h) - y};
}

/**
 * Return what the shadows, outline and border image of a box at r can cover, r included.
 * @param s (const ComputedStyle*)
 * @param r (Rect)
 * @return (Rect)
 */
static Rect decor_ink(const ComputedStyle* s, Rect r) {
    Rect o = r;
    for (int i = 0; i < s->nbox_shadow; i++) {
        const Shadow* k = &s->box_shadow[i];
        if (!k->inset)
            o = join(o, pt_at(pt_grow(r, MAX(0, k->spread + k->blur * 1.6f)), k->x, k->y));
    }
    if (s->outline_s && s->outline_w > 0)
        o = join(o, pt_grow(r, MAX(0, s->outline_off) + 2 * s->outline_w + 3));
    if (s->border_image.kind) {
        f32 m = 0;
        for (int i = 0; i < 4; i++)
            m = MAX(m, s->bi_outset_num[i] ? s->bi_outset[i] * s->border_w[i] : s->bi_outset[i]);
        o = join(o, pt_grow(r, m));
    }
    return o;
}

/**
 * Return what text in r can cover with overhanging glyphs, a stroke with its mitred corners,
 * decoration lines and shadows.
 * @param s (const ComputedStyle*)
 * @param r (Rect)
 * @return (Rect)
 */
Rect pt_text_ink(const ComputedStyle* s, Rect r) {
    const Str w       = style_text(s, PROP_text_stroke_width);
    const f32 overrun = s->font_size * 0.5f + (w.n ? 2 * MAX(0, strtof(w.p, NULL)) : 0);
    Rect o = pt_grow(r, overrun + (s->deco_line ? s->underline_off + MAX(0, s->deco_thick) : 0));
    for (int i = 0; i < s->ntext_shadow; i++)
        o = join(o, pt_at(pt_grow(r, overrun + s->text_shadow[i].blur * 1.6f), s->text_shadow[i].x,
                          s->text_shadow[i].y));
    return o;
}

/**
 * Return the innermost clip that is around both a and b; NULL when there is none.
 * @param a (PClip*)
 * @param b (PClip*)
 * @return (PClip*)
 */
static PClip* lca(PClip* a, PClip* b) {
    while (a != b) {
        if (!a || (b && b->depth > a->depth))
            b = b->up;
        else
            a = a->up;
    }
    return a;
}

typedef struct Build {
    PTree* t;
    VEC(Layer*) layers;
} Build;

/**
 * Count the boxes of a subtree, b included, without recursion.
 * @param b (const Box*)
 * @return (u32)
 */
static u32 count(const Box* b) {
    u32 n = 0;
    for (const Box* q = b; q;) {
        n++;
        if (q->first) {
            q = q->first;
            continue;
        }
        while (q != b && !q->next)
            q = q->parent;
        q = q == b ? NULL : q->next;
    }
    return n;
}

/**
 * Append a pointer to an array in an arena, whose capacity doubles as needed.
 * @param a (Arena*)
 * @param v (void***)
 * @param n (u32*)
 * @param cap (u32*)
 * @param x (void*)
 * @return (void)
 */
static void push_ptr(Arena* a, void*** v, u32* n, u32* cap, void* x) {
    if (*n == *cap) {
        u32 c    = *cap ? *cap * 2 : 4;
        void** w = arena_array(a, void*, c);
        if (*n)
            memcpy(w, *v, *n * sizeof *w);
        *v   = w;
        *cap = c;
    }
    (*v)[(*n)++] = x;
}

/**
 * Make the layer of a box and add it to the kids of its context; the top layer goes to the root.
 * @param B (Build*)
 * @param q (PBox*)
 * @param kind (int)
 * @param ctx (Layer*)
 * @return (Layer*)
 */
static Layer* layer_new(Build* B, PBox* q, int kind, Layer* ctx) {
    Layer* l               = arena_new(&B->t->a, Layer);
    const ComputedStyle* s = q->b->cs;
    bool item  = q->b->parent && (q->b->parent->kind == BOX_FLEX || q->b->parent->kind == BOX_GRID);
    l->q       = q;
    l->real    = kind == 2;
    l->foreign = q->b->parent && q->b->parent->kind == BOX_SVG_ROOT;
    l->ctx     = ctx;
    l->z       = (s->position != POS_STATIC || item) && !s->z_auto ? s->z_index : 0;
    if (in_top_layer(q->b)) {
        l->top = 1;
        l->ctx = B->t->root;
    }
    if (l->ctx && !l->foreign)
        push_ptr(&B->t->a, (void***)&l->ctx->kids, &l->ctx->nkids, &l->ctx->capkids, l);
    if (l->ctx && s->mix_blend && l->real)
        l->ctx->blend_inside = true;
    if (s->nbackdrop && l->real)
        for (Layer* k = l->ctx; k && !k->backdrop_inside; k = k->ctx)
            k->backdrop_inside = true;
    vec_push(&B->layers, l);
    if (l->real)
        pt_classify_3d(l);
    return l;
}

/**
 * The fragments of a container: ink, and which of them its positioned inline boxes own.
 * @param q (PBox*)
 * @return (void)
 */
static void scan_frags(PBox* q) {
    const Box* b = q->b;
    int line     = -1;
    for (int i = 0; i < b->nfrags; i++) {
        const Frag* f  = &b->frags[i];
        const Box* own = f->box;
        if (f->kind == FRAG_ATOMIC || f->kind == FRAG_BLOCK)
            own = pt_box(own)->flags & PB_LAYER ? NULL : own->parent;
        while (own && own != b && !(pt_box(own)->flags & PB_LAYER))
            own = own->parent;
        if (!own)
            continue;
        const ComputedStyle* s = f->cs ? f->cs : f->box->cs;
        Rect ink = f->kind == FRAG_TEXT || f->kind == FRAG_ELLIPSIS ? pt_text_ink(s, f->r)
                   : f->kind == FRAG_INLINE ? decor_ink(s, f->r)
                                            : pt_at(pt_box(f->box)->ink, f->r.x, f->r.y);
        if (own == b) {
            q->ink = join(q->ink, ink);
            if (f->kind == FRAG_INLINE && s->outline_s && s->outline_w > 0)
                q->flags |= PB_OUTLINES;
        } else {
            PBox* o  = pt_box(own);
            Layer* l = o->layer;
            if (l->f1 == 0)
                l->f0 = i;
            l->f1  = i + 1;
            o->ink = join(o->ink, ink);
            if (f->kind == FRAG_INLINE && s->outline_s && s->outline_w > 0)
                o->flags |= PB_OUTLINES;
        }
        if (f->line != line)
            line = f->line;
        if (line >= 0 && line < b->nlines && !rect_empty(ink))
            q->line_over =
                MAX(q->line_over, MAX(b->lines[line].y - ink.y,
                                      ink.y + ink.h - b->lines[line].y - b->lines[line].h));
    }
    if (b->nfrags)
        q->flags |= PB_FG;
}

typedef struct Ordered {
    Box* b;
    i32 order;
    u32 at;
} Ordered;

/**
 * Compare two boxes for qsort by `order`, then by their place in the document.
 * @param x (const void*)
 * @param y (const void*)
 * @return (int)
 */
static int ordered_cmp(const void* x, const void* y) {
    const Ordered *a = x, *b = y;
    return a->order != b->order ? (a->order < b->order ? -1 : 1) : a->at < b->at ? -1 : 1;
}

/**
 * The children of a flex or grid container in order-modified document order; NULL when that is
 * their order anyway.
 * @param b (Box*)
 * @param n (u32*)
 * @return (Box**)
 */
static Box** by_order(Box* b, u32* n) {
    *n       = 0;
    bool any = false;
    for (Box* c = b->first; c; c = c->next) {
        (*n)++;
        any |= !c->anonymous && !c->oof && c->cs->order != 0;
    }
    if (!any)
        return NULL;
    Ordered* v = xmalloc(*n * sizeof *v);
    Box** out  = xmalloc(*n * sizeof *out);
    u32 i      = 0;
    for (Box* c = b->first; c; c = c->next, i++)
        v[i] = (Ordered){c, c->anonymous || c->oof ? 0 : c->cs->order, i};
    qsort(v, *n, sizeof *v, ordered_cmp);
    for (i = 0; i < *n; i++)
        out[i] = v[i].b;
    free(v);
    return out;
}

/**
 * Make the layer of a box that needs one, clipped by clip and what the box clips itself with.
 * @param B (Build*)
 * @param q (PBox*)
 * @param kind (int)
 * @param ctx (Layer*)
 * @param clip (PClip*)
 * @return (Layer*)
 */
static Layer* box_layer(Build* B, PBox* q, int kind, Layer* ctx, PClip* clip) {
    PTree* t = B->t;
    Box* b   = q->b;
    Layer* l = layer_new(B, q, kind, ctx);
    Rect r;
    q->flags |= PB_LAYER;
    q->layer = l;
    if (!l->ctx)
        t->root = l;
    if (l->top)
        clip = NULL;
    if (clip_property(b, &r)) {
        PClip* c = arena_new(&t->a, PClip);
        *c       = (PClip){clip, b, clip ? clip->depth + 1 : 1, true, r, 0, false};
        clip     = c;
    }
    l->clip = l->base = clip;
    if (b->kind == BOX_INLINE) {
        Box* c = b->parent;
        l->ox  = b->x;
        l->oy  = b->y;
        while (c->kind == BOX_INLINE) {
            l->ox += c->x;
            l->oy += c->y;
            c = c->parent;
        }
        l->cont = c;
    }
    return l;
}

/**
 * Return the bounds of the column rules or collapsed borders of a box: columns may overflow it, and
 * the table around loose cells is anonymous, with nothing else to paint.
 * @param b (const Box*)
 * @return (Rect)
 */
static Rect lines_ink(const Box* b) {
    const ColumnRules* rules = b->kind == BOX_BLOCK ? b->ext : NULL;
    const TableParts* table  = b->kind == BOX_TABLE ? b->ext : NULL;
    Rect r                   = {0};
    for (int i = 0; rules && i < rules->n; i++)
        r = join(r, rules->r[i]);
    for (int i = 0; table && i < table->nedges; i++)
        r = join(r, table->edges[i].r);
    return r;
}

/**
 * Set the flags and the ink of what a block-level or atomic box paints itself.
 * @param q (PBox*)
 * @return (void)
 */
static void own_ink(PBox* q) {
    const Box* b            = q->b;
    const ComputedStyle* cs = b->cs;
    const Rect all          = {0, 0, b->w, b->h};
    if (has_decor(b))
        q->flags |= PB_DECOR | PB_BLOCKS;
    if (b->is_replaced || (!b->anonymous && (q->flags & PB_DECOR || cs->outline_s)))
        q->ink = decor_ink(cs, all);
    if (has_look(b))
        q->ink = join(q->ink, pt_grow(all, PT_THUMB));
    if (b->ext)
        q->ink = join(q->ink, lines_ink(b));
    for (int i = 0; b->slices && i < b->slices->n; i++) {
        const BoxSlice* s = &b->slices->s[i];
        q->ink            = join(q->ink, rect_intersect(decor_ink(cs, s->full), s->clip));
    }
    if (cs->border_shape) {
        const Rect k = decor_ink(cs, pt_bshape_bounds(b, all));
        if (isfinite(k.x) && isfinite(k.y) && isfinite(k.w) && isfinite(k.h))
            q->ink = join(q->ink, k);
    }
    if (b->is_replaced && !b->anonymous &&
        (cs->overflow_x == OVF_VISIBLE || cs->overflow_y == OVF_VISIBLE))
        q->ink = join(q->ink, pt_grow(all, MAX(b->w, b->h)));
    if (cs->outline_s && cs->outline_w > 0 && !b->anonymous)
        q->flags |= PB_OUTLINES;
    if (b->is_replaced || b->kind == BOX_SVG_ROOT)
        q->flags |= PB_FG;
}

/**
 * Add the ink and the flags of a child that is not a layer to those of its parent.
 * @param q (PBox*)
 * @param k (const PBox*)
 * @param in (Rect*)
 * @return (void)
 */
static void add_child(PBox* q, const PBox* k, Rect* in) {
    if (!(k->flags & PB_INLINE) || (k->b->kind == BOX_INLINE && k->flags & (PB_BLOCKS | PB_FLOATS)))
        *in = join(*in, pt_at(k->ink, k->x, k->y));
    if (k->flags & PB_FLOAT)
        q->flags |= PB_FLOATS;
    else if (k->flags & PB_ATOMIC)
        q->flags |= PB_FG;
    else
        q->flags |= k->flags & (PB_BLOCKS | PB_FLOATS | PB_FG | PB_OUTLINES);
}

/**
 * Cut the ink of the content to the clip of its box, and mark the box when some of it spills.
 * @param q (PBox*)
 * @param cx (bool)
 * @param cy (bool)
 * @param in (Rect)
 * @return (Rect)
 */
static Rect clip_ink(PBox* q, bool cx, bool cy, Rect in) {
    Box* b       = q->b;
    const Rect k = pt_clip_rect(b, cx, cy);
    f32 rad[BOX_CORNERS], mx, my;
    if (pt_radii(b, rad) || b->cs->border_shape || in.x < k.x || in.y < k.y ||
        in.x + in.w > k.x + k.w || in.y + in.h > k.y + k.h || b->scroll_x != 0 || b->scroll_y != 0)
        q->flags |= PB_SPILL;
    box_scroll_range(b, &mx, &my);
    if (mx <= 0 && my <= 0)
        return rect_intersect(in, k);
    q->flags |= PB_SPILL;
    return k;
}

/**
 * Forget the paint records of a box and all in it, which is not painted.
 * @param b (Box*)
 * @return (void)
 */
static void unpaint(Box* b) {
    b->paint = NULL;
    for (Box* c = b->first; c; c = c->next)
        unpaint(c);
}

/**
 * Return the next child to paint; those that position-visibility hides are left out.
 * @param b (const Box*)
 * @param c (Box*) the one before, NULL for the first
 * @param sorted (Box**) the children of a flex or grid container in their order, or NULL
 * @param n (u32) how many those are
 * @param at (u32*) where to go on in them
 * @return (Box*) or NULL
 */
static Box* next_child(const Box* b, Box* c, Box** sorted, u32 n, u32* at) {
    for (;;) {
        if (sorted)
            c = *at < n ? sorted[(*at)++] : NULL;
        else
            c = c ? c->next : b->first;
        if (!c || !c->unseen)
            return c;
        unpaint(c);
    }
}

/**
 * Make the paint records of b and its subtree in preorder, with layers, clips and ink bounds.
 * @param B (Build*)
 * @param b (Box*)
 * @param ctx (Layer*)
 * @return (PBox*)
 */
static PBox* build(Build* B, Box* b, Layer* ctx) {
    PTree* t = B->t;
    PBox* q  = &t->v[t->n++];
    *q       = (PBox){.b = b, .x = b->x, .y = b->y};
    b->paint = q;

    const Box* from = b->oof ? b->cb : b->parent;
    PClip* clip     = from && from->kind != BOX_VIEWPORT ? pt_box(from)->inside : NULL;
    const int kind  = layer_kind(b);
    if (kind) {
        Layer* l = box_layer(B, q, kind, ctx, clip);
        clip     = l->clip;
        if (l->real)
            ctx = l;
    }
    q->inside = clip;
    bool cx, cy;
    const bool text = b->kind == BOX_TEXT || b->kind == BOX_BR;
    if (pt_used_overflow(b, &cx, &cy)) {
        PClip* c  = arena_new(&t->a, PClip);
        *c        = (PClip){clip, b, clip ? clip->depth + 1 : 1, false, {0}, 0, false};
        q->inside = c;
        q->flags |= PB_CLIPS;
    }
    if (b->kind == BOX_VIEWPORT || (box_is_scroller(b) && !b->is_replaced))
        push_ptr(&t->a, (void***)&ctx->scrollers, &ctx->nscrollers, &ctx->capscrollers, q);
    if (text || b->kind == BOX_INLINE)
        q->flags |= PB_INLINE | (text ? PB_FG : 0);
    if (b->is_float)
        q->flags |= PB_FLOAT;
    else if (b->is_inline_level && !(q->flags & PB_INLINE) && !b->oof)
        q->flags |= PB_ATOMIC;
    if (!text && b->kind != BOX_INLINE && b->kind != BOX_TABLE_WRAPPER && b->kind != BOX_VIEWPORT)
        own_ink(q);
    Rect in          = {0};
    const bool items = b->kind == BOX_FLEX || b->kind == BOX_GRID;
    u32 nsorted      = 0;
    Box** sorted     = items ? by_order(b, &nsorted) : NULL;
    u32 at           = 0;
    for (Box* c = NULL; (c = next_child(b, c, sorted, nsorted, &at));) {
        PBox* k = build(B, c, ctx);
        k->prev = q->last;
        q->last = (u32)(k - t->v);
        if (items && !c->oof && !(k->flags & (PB_INLINE | PB_FLOAT)))
            k->flags |= PB_ATOMIC | PB_ITEM;
        if (!(k->flags & PB_LAYER))
            add_child(q, k, &in);
    }
    free(sorted);
    q->end = t->n;
    if (b->nfrags) {
        const Rect own = q->ink;
        q->ink         = in;
        scan_frags(q);
        in     = q->ink;
        q->ink = own;
    }
    if (q->flags & PB_CLIPS)
        in = clip_ink(q, cx, cy, in);
    if (b->kind == BOX_INLINE && q->flags & PB_LAYER)
        in = pt_at(in, q->layer->ox, q->layer->oy);
    q->ink = join(q->ink, in);
    return q;
}

/**
 * Compare two layers for qsort: top layer last, then z-index, then document order.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_z(const void* a, const void* b) {
    const Layer *x = *(Layer* const*)a, *y = *(Layer* const*)b;
    if (x->top != y->top)
        return x->top < y->top ? -1 : 1;
    if (x->top) {
        u32 i = ((Element*)x->q->b->node)->top_order, j = ((Element*)y->q->b->node)->top_order;
        if (i != j)
            return i < j ? -1 : 1;
    }
    if (x->z != y->z && !x->top)
        return x->z < y->z ? -1 : 1;
    return x->q < y->q ? -1 : 1;
}

/**
 * Return the paint tree that hangs on the viewport box, or NULL; its record is the first one.
 * @param vp (Box*)
 * @return (PTree*)
 */
static PTree* tree_of(Box* vp) {
    return vp->paint ? (PTree*)(void*)((char*)vp->paint - offsetof(PTree, v)) : NULL;
}

/**
 * Free the paint tree of a viewport box, if it has one.
 * @param vp (Box*)
 * @return (void)
 */
static void tree_drop(Box* vp) {
    PTree* t = tree_of(vp);
    if (!t)
        return;
    vp->paint = NULL;
    arena_free(&t->a);
    free(t);
}

/**
 * Drop the paint tree of a layout, to be built again by the next paint; b is not used.
 * @param l (Layout*)
 * @param b (Box*)
 * @return (void)
 */
void paint_invalidate(Layout* l, Box* b) {
    UNUSED(b);
    Box* vp = layout_root(l);
    if (vp)
        tree_drop(vp);
}

/**
 * Return the paint tree of a layout, building it when the layout changed; NULL without boxes.
 * @param l (Layout*)
 * @return (PTree*)
 */
PTree* pt_tree(Layout* l) {
    Box* vp = layout_root(l);
    if (!vp)
        return NULL;
    PTree* t = tree_of(vp);
    if (t && t->version == layout_tree_version(l))
        return t;
    tree_drop(vp);
    t = xmalloc(sizeof *t + (size_t)count(vp) * sizeof(PBox));
    memset(t, 0, sizeof *t);
    t->version = layout_tree_version(l);
    t->vp      = vp;
    for (Box* b = vp->first; b && !t->html; b = b->next)
        if (!b->anonymous && !b->pseudo && is_el(b->node) &&
            (Element*)b->node == doc_element(layout_document(l)))
            t->html = b;
    Build B = {.t = t};
    build(&B, vp, NULL);
    for (size_t i = B.layers.n; i-- > 0;) {
        Layer* k = B.layers.p[i];
        if (k->nkids > 1)
            qsort(k->kids, k->nkids, sizeof *k->kids, by_z);
        while (k->nneg < k->nkids && k->kids[k->nneg]->z < 0 && !k->kids[k->nneg]->top)
            k->nneg++;
        for (u32 c = 0; c < k->nkids && k->real; c++)
            if (!k->kids[c]->top)
                k->base = lca(k->base, k->kids[c]->base);
    }
    vec_free(&B.layers);
    if (t->html) {
        const ComputedStyle* s = t->html->cs;
        t->canvas              = t->html;
        bool none              = !pt_seen(s->bg_color);
        for (int i = 0; i < s->nbg; i++)
            none &= s->bg[i].img.kind == IMG_NONE;
        if (none && el_is(t->html->node, T_html) && !s->contain && !s->content_visibility) {
            Element* body = doc_body(layout_document(l));
            Box* bb       = body ? body->n.box : NULL;
            if (bb && bb->kind != BOX_INLINE && !bb->cs->contain && !bb->cs->content_visibility)
                t->canvas = bb;
        }
    }
    return t;
}
