#include "internal.h"

enum {
    MOVES      = 2,
    NEAR_MS    = 100,
    STILL_MS   = 200,
    AWAY_MS    = 1000,
    CHURN      = 4,
    MAX_LAYERS = 4096,
    MAX_SIDE   = 8192,
    STEP       = 512,
    MAX_DEPTH  = 200,
    GRID       = 64
};

#define MAX_AREA 4.0f
#define LARGE 1.5f

typedef struct Track {
    const void* node;
    int pseudo;
    Mat m;
    f32 x, y, alpha;
    u8 moves, churn;
    f64 seen, moved, away;
    Rect swept;
} Track;

struct PartTracks {
    Track *v, *was;
    u32 cap, was_cap;
    f64 away;
    u8 churn;
    f32 x, y;
    bool here;
};

typedef struct Plan {
    Painter p;
    PartTracks* tracks;
    PaintPart* out;
    Rect at[PAINT_PARTS];
    int n, clash;
    Rect view;
    f32 area;
    f64 now, again;
} Plan;

/**
 * Make an empty memory of how boxes move.
 * @return (PartTracks*)
 */
PartTracks* part_tracks_new(void) { return xcalloc(1, sizeof(PartTracks)); }

/**
 * Free the memory of how boxes move.
 * @param t (PartTracks*) or NULL
 * @return (void)
 */
void part_tracks_free(PartTracks* t) {
    if (!t)
        return;
    free(t->v);
    free(t->was);
    free(t);
}

/**
 * Have no parts at all for a while.
 * @param t (PartTracks*)
 * @param now (f64)
 * @return (void)
 */
void part_tracks_pause(PartTracks* t, f64 now) { t->away = now + AWAY_MS; }

/**
 * Find the slot of a box in a table, or the empty one where it belongs.
 * @param v (Track*)
 * @param cap (u32) a power of two; 0: there is no table
 * @param node (const void*)
 * @param pseudo (int)
 * @return (Track*) NULL without a table
 */
static Track* slot(Track* v, u32 cap, const void* node, int pseudo) {
    if (!cap)
        return NULL;
    u64 h = ((uintptr_t)node >> 4 ^ (u64)pseudo) * 0x9E3779B97F4A7C15ull;
    for (u32 i = (u32)(h >> 32) & (cap - 1);; i = (i + 1) & (cap - 1))
        if (!v[i].node || (v[i].node == node && v[i].pseudo == pseudo))
            return &v[i];
}

/**
 * Return what is known of the box of a layer.
 * @param t (const PartTracks*)
 * @param l (const Layer*)
 * @return (Track*) NULL: it is none that could move
 */
static Track* track_of(const PartTracks* t, const Layer* l) {
    const Box* b = l->q->b;
    Track* k     = l->real && b->node ? slot(t->v, t->cap, b->node, b->pseudo) : NULL;
    return k && k->node ? k : NULL;
}

/**
 * Count the layers of a context.
 * @param l (const Layer*)
 * @param depth (int)
 * @return (u32) MAX_LAYERS + 1 at most, also when they are nested too deeply
 */
static u32 count(const Layer* l, int depth) {
    u32 n = depth > MAX_DEPTH ? MAX_LAYERS + 1 : 1;
    for (u32 i = 0; i < l->nkids && n <= MAX_LAYERS; i++)
        n += count(l->kids[i], depth + 1);
    return MIN(n, MAX_LAYERS + 1);
}

/**
 * Compare a box with the frame before, and note how it is now.
 * @param P (Plan*)
 * @param l (const Layer*)
 * @return (void)
 */
static void look(Plan* P, const Layer* l) {
    PartTracks* t = P->tracks;
    const Box* b  = l->q->b;
    if (l->real && b->node && !l->cont && b->kind != BOX_VIEWPORT) {
        const Track* was = slot(t->was, t->was_cap, b->node, b->pseudo);
        Track* k         = slot(t->v, t->cap, b->node, b->pseudo);
        const Mat m      = box_transform((Box*)(uintptr_t)b);
        const f32 alpha  = b->cs->opacity;
        if (was && was->node) {
            *k = *was;
            const bool moved =
                memcmp(&m, &k->m, sizeof m) || k->x != b->x || k->y != b->y || k->alpha != alpha;
            if (moved && P->now - k->seen < NEAR_MS) {
                k->moves = (u8)MIN(k->moves + 1, 255);
                k->moved = P->now;
            } else if (P->now - k->moved > STILL_MS) {
                k->moves = 0;
                k->swept = (Rect){0};
            }
        }
        k->node   = b->node;
        k->pseudo = b->pseudo;
        k->m      = m;
        k->x      = b->x;
        k->y      = b->y;
        k->alpha  = alpha;
        k->seen   = P->now;
        if (!t->here)
            k->swept = (Rect){0};
    }
    for (u32 i = 0; i < l->nkids; i++)
        look(P, l->kids[i]);
}

/**
 * Tell whether a layer has moved in the last frames and may be shown as a part.
 * @param P (const Plan*)
 * @param l (const Layer*)
 * @return (Track*) NULL: no
 */
static Track* moving(const Plan* P, const Layer* l) {
    Track* k = track_of(P->tracks, l);
    return k && k->moves >= MOVES && P->now >= k->away ? k : NULL;
}

/**
 * Tell whether anything inside a layer moves by itself.
 * @param P (const Plan*)
 * @param l (const Layer*)
 * @return (bool)
 */
static bool moves_inside(const Plan* P, const Layer* l) {
    for (u32 i = 0; i < l->nkids; i++)
        if (moving(P, l->kids[i]) || moves_inside(P, l->kids[i]))
            return true;
    return false;
}

/**
 * Tell whether a layer only puts its content and its kids on what is behind it, one after the
 * other, so that they can go to different pictures.
 * @param P (const Plan*)
 * @param l (const Layer*)
 * @return (bool)
 */
static bool plain(const Plan* P, const Layer* l) {
    const ComputedStyle* s = l->q->b->cs;
    if (l->q->b->kind == BOX_VIEWPORT)
        return true;
    return l->real && !l->foreign && !l->d3 && !l->planes && !(s->opacity < 1) && !s->mix_blend &&
           !s->nfilter && !s->nbackdrop && !s->nmask && !s->clip_path.kind &&
           (!l->blend_inside || l->q->b == P->p.t->html) &&
           !(l->backdrop_inside &&
             (s->will_change & 16 || (pt_in_transition(s) && l->q->b != P->p.t->html)));
}

/**
 * Work out what the clips around a layer leave of the view, when that is an upright rectangle.
 * @param P (const Plan*)
 * @param l (const Layer*)
 * @param out (Rect*) device px
 * @return (bool) false: it is something else, or does not hold for all of the layer
 */
static bool clip_of(const Plan* P, const Layer* l, Rect* out) {
    const Painter* p = &P->p;
    const PClip *c = l->clip, *base = l->base;
    if (c && c->b == l->q->b)
        c = c->up;
    if (base && base->b == l->q->b)
        base = base->up;
    if (c != base)
        return false;
    *out = P->view;
    for (; c; c = c->up) {
        bool x, y;
        f32 radii[BOX_CORNERS];
        const Mat m = mat_mul(p->base, pt_space(p->t, c->b, NULL, p->vsx, p->vsy));
        if (m.b != 0 || m.c != 0 || !(m.a > 0) || !(m.d > 0))
            return false;
        Rect r = c->r;
        if (!c->rect) {
            if (!pt_used_overflow(c->b, &x, &y))
                continue;
            if (c->b->cs->border_shape || pt_radii(c->b, radii))
                return false;
            r = pt_clip_rect(c->b, x, y);
        }
        const Rect d = mat_rect(m, r);
        const f32 x0 = floorf(d.x + .5f), y0 = floorf(d.y + .5f);
        *out = rect_intersect(
            *out, (Rect){x0, y0, floorf(d.x + d.w + .5f) - x0, floorf(d.y + d.h + .5f) - y0});
    }
    return true;
}

/**
 * Tell whether a layer can be a picture of its own at all.
 * @param l (const Layer*)
 * @return (bool)
 */
static bool can_part(const Layer* l) {
    const ComputedStyle* s = l->q->b->cs;
    if (l->d3 || l->in3d || l->planes || l->foreign || l->backdrop_inside || l->blend_inside ||
        s->mix_blend || s->nbackdrop)
        return false;
    for (int i = 0; i < s->nfilter; i++)
        if (s->filter[i].kind == FILTER_URL)
            return false;
    return !(l->q->flags & PB_LAYER) || !l->cont;
}

/**
 * Find the picture for something that is painted now, above all it may lie on.
 * @param P (Plan*)
 * @param r (Rect) device px that it may touch
 * @param reads (bool) it changes with the pixels behind it
 * @return (int) as Layer.to
 */
static int place(Plan* P, Rect r, bool reads) {
    int top = P->n - 1;
    while (top >= 0 && !pt_meets(P->at[top], r))
        top--;
    if (top < 0 || rect_empty(r))
        return 0;
    if (reads) {
        P->clash = top;
        return 0;
    }
    for (int i = top; i < P->n; i++)
        if (!P->out[i].id) {
            P->at[i] = rect_union(P->at[i], r);
            return i + 1;
        }
    if (P->n == PAINT_PARTS) {
        P->clash = top;
        return 0;
    }
    P->at[P->n]    = r;
    P->out[P->n++] = (PaintPart){.m = MAT_ID, .alpha = 1, .clip = P->view};
    return P->n;
}

/**
 * Cut the ink of something large, as a row of slides, down to what is in sight and a little around
 * it.
 * @param P (const Plan*)
 * @param n (PaintPart*)
 * @param back (Mat) from device px to the space of the ink
 * @param s (f32) px of the picture in a unit of the ink
 * @return (void)
 */
static void cut_large(const Plan* P, PaintPart* n, Mat back, f32 s) {
    const f32 w = n->ink.w * s, h = n->ink.h * s;
    if (w < MAX_SIDE && h < MAX_SIDE && w * h <= LARGE * P->view.w * P->view.h)
        return;
    const f32 g  = STEP / P->p.o->scale;
    const Rect r = rect_empty(n->clip) ? n->clip : mat_rect(back, pt_grow(n->clip, 2));
    const f32 x = floorf(r.x / g) * g, y = floorf(r.y / g) * g;
    n->ink = rect_intersect(
        n->ink, (Rect){x, y, ceilf((r.x + r.w) / g) * g - x, ceilf((r.y + r.h) / g) * g - y});
}

/**
 * Make a part of a layer that moves.
 * @param P (Plan*)
 * @param l (const Layer*)
 * @param k (Track*)
 * @return (int) as Layer.to, or -1: it has to be painted with the page
 */
static int lift(Plan* P, const Layer* l, Track* k) {
    const Painter* p = &P->p;
    PaintPart n      = {.id = l->q->b->node, .pseudo = l->q->b->pseudo, .layer = l};
    Mat back;
    if (P->n == PAINT_PARTS || !can_part(l) || !clip_of(P, l, &n.clip) || moves_inside(P, l))
        return -1;
    n.ink   = pt_ink(p, l, l->q->b, 0);
    n.m     = mat_mul(p->base, pt_layer_space(p->t, l, NULL, p->vsx, p->vsy));
    n.alpha = CLAMP(l->q->b->cs->opacity, 0, 1);
    if (rect_empty(n.ink) || !mat_invert(n.m, &back))
        return -1;
    const f32 s = MAX(p->o->scale, MAX(hypotf(n.m.a, n.m.b), hypotf(n.m.c, n.m.d)));
    cut_large(P, &n, back, s);
    const Rect now =
        rect_empty(n.ink) ? n.ink : rect_intersect(pt_grow(mat_rect(n.m, n.ink), 2), n.clip);
    if (!(n.ink.w * s < MAX_SIDE && n.ink.h * s < MAX_SIDE))
        return -1;
    P->again = MIN(P->again, k->moved + STILL_MS + 1);
    if (rect_empty(now))
        return NOWHERE;
    P->area += n.ink.w * n.ink.h * s * s;
    if (P->area > MAX_AREA * P->view.w * P->view.h)
        return -1;
    k->swept       = rect_empty(k->swept) ? now : rect_union(k->swept, now);
    P->at[P->n]    = k->swept;
    P->out[P->n++] = n;
    return P->n;
}

/**
 * Return where the scrollbars of a context lie.
 * @param P (const Plan*)
 * @param l (const Layer*)
 * @return (Rect) device px
 */
static Rect bars_at(const Plan* P, const Layer* l) {
    const Painter* p = &P->p;
    Rect all         = {0};
    for (u32 i = 0; i < l->nscrollers; i++) {
        const Box* b = l->scrollers[i]->b;
        const Mat m  = b->kind == BOX_VIEWPORT ? pt_translate(p->vsx, p->vsy)
                                               : pt_space(p->t, b, NULL, p->vsx, p->vsy);
        for (int axis = 0; axis < 2; axis++) {
            Rect track, thumb;
            bool classic;
            if (!pt_scrollbar(b, axis, &track, &thumb, &classic) && !b->cs->resize)
                continue;
            const Rect r =
                mat_rect(mat_mul(p->base, m), b->cs->resize ? (Rect){0, 0, b->w, b->h} : track);
            all = rect_empty(all) ? r : rect_union(all, r);
        }
    }
    return all;
}

/**
 * Tell whether something in a layer needs the pixels behind it.
 * @param l (const Layer*)
 * @return (bool)
 */
static bool reads_behind(const Layer* l) {
    const ComputedStyle* s = l->q->b->cs;
    return l->backdrop_inside || l->blend_inside || (l->real && (s->mix_blend || s->nbackdrop));
}

/**
 * Decide in painting order where a layer and its kids go.
 * @param P (Plan*)
 * @param l (Layer*)
 * @return (void)
 */
static void route(Plan* P, Layer* l) {
    const Painter* p = &P->p;
    const Box* b     = l->q->b;
    l->split         = false;
    l->to = l->bars_to = 0;
    if (P->clash >= 0)
        return;
    Track* k = moving(P, l);
    if (k) {
        const int to = lift(P, l, k);
        l->to        = (u8)MAX(to, 0);
        if (to >= 0)
            return;
    }
    if (l->real && !(b->cs->opacity > 0))
        return;
    const Mat m = b->kind == BOX_VIEWPORT ? MAT_ID : pt_layer_space(p->t, l, NULL, p->vsx, p->vsy);
    if (!plain(P, l)) {
        if (P->n) {
            const Rect r = l->d3 || l->planes ? P->view : mat_rect(p->base, pt_ink(p, l, NULL, 0));
            l->to        = (u8)place(P, pt_grow(r, 1), reads_behind(l));
        }
        return;
    }
    l->split = true;
    if (P->n) {
        Rect r = mat_rect(mat_mul(p->base, m), l->q->ink);
        for (u32 i = 0; i < l->nneg; i++)
            r = rect_union(r, mat_rect(p->base, pt_ink(p, l->kids[i], NULL, 0)));
        l->to = (u8)place(P, pt_grow(r, 1), false);
    }
    for (u32 i = 0; i < l->nneg; i++) {
        l->kids[i]->split = false;
        l->kids[i]->to    = l->to;
        if (P->n && reads_behind(l->kids[i]))
            P->clash = P->n - 1;
    }
    for (u32 i = l->nneg; i < l->nkids; i++)
        route(P, l->kids[i]);
    if (P->n && l->nscrollers && P->clash < 0)
        l->bars_to = (u8)place(P, bars_at(P, l), false);
}

/**
 * Give the pictures of what stays their size: on a grid, so that it seldom changes.
 * @param P (Plan*)
 * @return (bool) false: together they are too large
 */
static bool size_parts(Plan* P) {
    f32 area = 0;
    for (int i = 0; i < P->n; i++) {
        if (P->out[i].id)
            continue;
        const Rect r = rect_intersect(P->at[i], P->view);
        const f32 x = floorf(r.x / GRID) * GRID, y = floorf(r.y / GRID) * GRID;
        const Rect grid = {x, y, ceilf((r.x + r.w) / GRID) * GRID - x,
                           ceilf((r.y + r.h) / GRID) * GRID - y};
        P->out[i].ink = P->out[i].clip = rect_intersect(grid, P->view);
        area += P->out[i].ink.w * P->out[i].ink.h;
    }
    return area <= MAX_AREA * P->view.w * P->view.h;
}

/**
 * Note where all boxes are in this frame.
 * @param P (Plan*)
 * @return (bool) false: there are too many
 */
static bool look_all(Plan* P) {
    PartTracks* t = P->tracks;
    const u32 n   = count(P->p.t->root, 0);
    u32 cap       = 16;
    free(t->was);
    t->was     = t->v;
    t->was_cap = t->cap;
    t->v       = NULL;
    t->cap     = 0;
    if (n > MAX_LAYERS)
        return false;
    while (cap < 2 * n)
        cap *= 2;
    t->v    = xcalloc(cap, sizeof *t->v);
    t->cap  = cap;
    t->here = t->x == P->p.vsx && t->y == P->p.vsy;
    t->x    = P->p.vsx;
    t->y    = P->p.vsy;
    look(P, P->p.t->root);
    return true;
}

/**
 * Find the parts of a page that move, and what lies over them.
 * @param l (Layout*)
 * @param o (const PaintOpts*)
 * @param t (PartTracks*)
 * @param now (f64)
 * @param late (Rect)
 * @param out (PaintPart[PAINT_PARTS])
 * @param late_part (int*)
 * @param again (f64*)
 * @return (int) how many
 */
int paint_parts(Layout* l, const PaintOpts* o, PartTracks* t, f64 now, Rect late,
                PaintPart out[PAINT_PARTS], int* late_part, f64* again) {
    PTree* tree = pt_tree(l);
    *late_part  = 0;
    *again      = INFINITY;
    if (!tree || !(o->scale > 0))
        return 0;
    tree->late_to     = 0;
    const Painter p   = {.t = tree, .l = l, .o = o, .vsx = o->scroll_x, .vsy = o->scroll_y};
    const Rect view   = {0, 0, ceilf(o->clip.w * o->scale), ceilf(o->clip.h * o->scale)};
    Plan P            = {.p = p, .tracks = t, .out = out, .now = now, .view = view};
    P.p.base          = pt_page_base(o);
    P.p.cull          = P.view;
    tree->root->split = false;
    tree->root->to    = 0;
    if (!look_all(&P) || now < t->away || o->darken)
        return 0;
    for (int tries = 0; tries < PAINT_PARTS; tries++) {
        P.n     = 0;
        P.area  = 0;
        P.again = INFINITY;
        P.clash = -1;
        route(&P, tree->root);
        if (P.clash < 0) {
            const int to = rect_empty(late) || !P.n ? 0 : place(&P, late, false);
            if (P.clash < 0) {
                if (!size_parts(&P))
                    break;
                *late_part = tree->late_to = (u8)to;
                *again                     = P.again;
                return P.n;
            }
        }
        const PaintPart* c = &out[P.clash];
        if (!c->id)
            break;
        slot(t->v, t->cap, c->id, c->pseudo)->away = now + AWAY_MS;
    }
    part_tracks_pause(t, now);
    tree->root->split = false;
    tree->root->to    = 0;
    return 0;
}

/**
 * Note whether a part had to be painted again in this frame, and give up on those that always have.
 * @param t (PartTracks*)
 * @param part (const PaintPart*)
 * @param again (bool)
 * @param now (f64)
 * @return (void)
 */
void part_painted(PartTracks* t, const PaintPart* part, bool again, f64 now) {
    Track* k  = part->id ? slot(t->v, t->cap, part->id, part->pseudo) : NULL;
    u8* churn = k ? &k->churn : &t->churn;
    *churn    = again ? (u8)(*churn + 1) : 0;
    if (*churn < CHURN)
        return;
    *churn                     = 0;
    *(k ? &k->away : &t->away) = now + AWAY_MS;
}
