#include "far.h"
#include "input.h"

enum { PANS_ACROSS = 1, PANS_ALONG = 2, PANS_BOTH = 3 };

enum { ACTION_NONE = 1, ACTION_PAN_X = 2, ACTION_PAN_Y = 4, ACTION_PINCH = 8 };

/**
 * Tell in which directions an element lets a finger scroll.
 * @param e (const Element*)
 * @return (int) PANS_
 */
static int pans_of(const Element* e) {
    const ComputedStyle* cs = e->style;
    const int action        = cs ? cs->touch_action : 0;
    if (action & ACTION_NONE)
        return 0;
    if (action & (ACTION_PAN_X | ACTION_PAN_Y | ACTION_PINCH))
        return (action & ACTION_PAN_X ? PANS_ACROSS : 0) | (action & ACTION_PAN_Y ? PANS_ALONG : 0);
    if (e->ns == NS_HTML && e->tag == T_input && str_ieq(el_get(e, A_type), S("range")))
        return PANS_ALONG;
    return PANS_BOTH;
}

/**
 * Tell in which directions a finger that comes down at a point scrolls.
 * @param p (Page*) of a tab
 * @param x (f32) as for page_mouse_move
 * @param y (f32)
 * @return (int) PANS_; both when the page is in another process, which would have to be asked
 */
int page_pans(Page* p, f32 x, f32 y) {
    if (!p || p->dead || p->far || is_inner(p))
        return PANS_BOTH;
    int pans = PANS_BOTH;
    engine_enter(p->b);
    const Spot s = spot_at(p, x / p->zoom, y / p->zoom);
    for (Node* n = s.el ? &s.el->n : NULL; n && pans; n = flat_parent(n))
        if (is_el(n)) {
            const Box* b = box_of(n);
            pans &= pans_of((const Element*)n);
            if (b && box_is_scroller(b))
                break;
        }
    engine_leave(p->b);
    return pans;
}

/**
 * Return which tracked finger has an id, or -1.
 * @param q (const Pointer*)
 * @param id (int)
 * @return (int)
 */
static int finger_of(const Pointer* q, int id) {
    for (int i = 0; i < q->nfingers; i++)
        if (q->finger[i].id == id)
            return i;
    return -1;
}

/**
 * Forget a finger and drop the element it held.
 * @param q (Pointer*)
 * @param i (int)
 * @return (void)
 */
static void finger_drop(Pointer* q, int i) {
    drop(q->finger[i].el);
    q->finger[i] = q->finger[--q->nfingers];
}

/**
 * Fill one TouchPoint from a host point, in the document of v.
 * @param v (View*)
 * @param src (const TouchPoint*)
 * @param zoom (f32)
 * @param target (Node*)
 * @return (TouchPoint)
 */
static TouchPoint point_in(View* v, const TouchPoint* src, f32 zoom, Node* target) {
    TouchPoint p = *src;
    p.x /= zoom;
    p.y /= zoom;
    view_client(v, &p.x, &p.y);
    p.page_x = p.x + v->sx;
    p.page_y = p.y + v->sy;
    p.target = target;
    return p;
}

/**
 * Remember the target of a finger that came down, or look it up.
 * @param p (Page*)
 * @param q (Pointer*)
 * @param t (const TouchInfo*)
 * @param i (int) index of the changed finger
 * @param s (Spot*)
 * @return (void)
 */
static void finger_target(Page* p, Pointer* q, const TouchInfo* t, int i, Spot* s) {
    const f32 z = p->zoom;
    *s          = spot_at(p, t->p[i].x / z, t->p[i].y / z);
    if (t->phase != TOUCH_START)
        return;
    if (q->nfingers == TOUCH_MAX || finger_of(q, t->p[i].id) >= 0)
        return;
    Element* e                  = s->el ? s->el : doc_element(s->v->doc);
    q->finger[q->nfingers].id   = t->p[i].id;
    q->finger[q->nfingers].el   = keep(e);
    q->finger[q->nfingers].v    = s->v;
    q->finger[q->nfingers].away = s->away;
    q->nfingers++;
}

/**
 * Fire the TouchEvent of t at the target of the changed finger.
 * @param p (Page*)
 * @param q (Pointer*)
 * @param t (const TouchInfo*)
 * @param s (const Spot*)
 * @return (bool) true when the page cancelled it
 */
static bool touch_fire(Page* p, Pointer* q, const TouchInfo* t, const Spot* s) {
    static const char* const names[] = {"touchstart", "touchmove", "touchend", "touchcancel"};

    if (s->away || !s->el || !live(s->v) || !in_view(s->v, s->el))
        return false;
    TouchInfo e  = *t;
    Node* target = &s->el->n;
    for (int k = 0; k < e.n; k++) {
        int f    = finger_of(q, e.p[k].id);
        Node* at = f >= 0 && q->finger[f].el ? &q->finger[f].el->n : target;
        View* v  = f >= 0 && live(q->finger[f].v) ? q->finger[f].v : s->v;
        e.p[k]   = point_in(v, &t->p[k], p->zoom, at);
    }
    keep(s->el);
    const bool taken = !web_dispatch_touch(view_web(s->v), target, str_c(names[t->phase]), &e);
    drop(s->el);
    return taken;
}

/**
 * Write a TouchInfo for another process.
 * @param out (Buf*)
 * @param t (const TouchInfo*)
 * @return (void)
 */
void touch_pack(Buf* out, const TouchInfo* t) {
    u32 n = (u32)CLAMP(t->n, 0, TOUCH_MAX);
    buf_put(out, &t->phase, sizeof t->phase);
    buf_put(out, &n, sizeof n);
    buf_put(out, &t->changed, sizeof t->changed);
    u8 mods = t->ctrl | t->shift << 1 | t->alt << 2 | t->meta << 3;
    buf_put(out, &mods, 1);
    for (u32 i = 0; i < n; i++) {
        buf_put(out, &t->p[i].id, sizeof t->p[i].id);
        buf_put(out, &t->p[i].x, sizeof t->p[i].x);
        buf_put(out, &t->p[i].y, sizeof t->p[i].y);
        buf_put(out, &t->p[i].screen_x, sizeof t->p[i].screen_x);
        buf_put(out, &t->p[i].screen_y, sizeof t->p[i].screen_y);
    }
}

/**
 * Read a TouchInfo written by touch_pack.
 * @param in (Str)
 * @param t (TouchInfo*)
 * @return (bool) false when the bytes are short
 */
bool touch_unpack(Str in, TouchInfo* t) {
    *t = (TouchInfo){0};
    if (in.n < sizeof t->phase + sizeof(u32) + sizeof t->changed + 1)
        return false;
    memcpy(&t->phase, in.p, sizeof t->phase);
    in = str_sub(in, sizeof t->phase, in.n);
    u32 n;
    memcpy(&n, in.p, sizeof n);
    in = str_sub(in, sizeof n, in.n);
    memcpy(&t->changed, in.p, sizeof t->changed);
    in       = str_sub(in, sizeof t->changed, in.n);
    u8 mods  = (u8)in.p[0];
    in       = str_sub(in, 1, in.n);
    t->n     = (int)MIN(n, (u32)TOUCH_MAX);
    t->ctrl  = mods & 1;
    t->shift = mods >> 1 & 1;
    t->alt   = mods >> 2 & 1;
    t->meta  = mods >> 3 & 1;
    for (int i = 0; i < t->n; i++) {
        if (in.n < sizeof t->p[i].id + 4 * sizeof(f32))
            return false;
        memcpy(&t->p[i].id, in.p, sizeof t->p[i].id);
        in = str_sub(in, sizeof t->p[i].id, in.n);
        memcpy(&t->p[i].x, in.p, sizeof t->p[i].x);
        in = str_sub(in, sizeof t->p[i].x, in.n);
        memcpy(&t->p[i].y, in.p, sizeof t->p[i].y);
        in = str_sub(in, sizeof t->p[i].y, in.n);
        memcpy(&t->p[i].screen_x, in.p, sizeof t->p[i].screen_x);
        in = str_sub(in, sizeof t->p[i].screen_x, in.n);
        memcpy(&t->p[i].screen_y, in.p, sizeof t->p[i].screen_y);
        in = str_sub(in, sizeof t->p[i].screen_y, in.n);
    }
    return t->n > 0 && t->phase >= 0 && t->phase <= TOUCH_CANCEL;
}

/**
 * Ask another process to deliver a touch; true when that page cancelled it.
 * @param p (Page*)
 * @param t (const TouchInfo*)
 * @return (bool)
 */
static bool touch_far(Page* p, const TouchInfo* t) {
    Buf b = {0};
    FmResult r;
    touch_pack(&b, t);
    bool ok = p->far && far_call(p, (FmCall){.what = FAR_TOUCH, .text = buf_str(&b)}, &r, NULL, 0);
    buf_free(&b);
    return ok && r.a;
}

/**
 * Put the points of t into the view of a frame whose document is elsewhere.
 * @param top (Page*)
 * @param child (Page*)
 * @param e (TouchInfo*)
 * @return (void)
 */
static void touch_into(Page* top, Page* child, TouchInfo* e) {
    if (!live(child->v))
        return;
    for (int i = 0; i < e->n; i++) {
        f32 x = e->p[i].x / top->zoom, y = e->p[i].y / top->zoom;
        view_client(child->v, &x, &y);
        e->p[i].x = x * child->zoom;
        e->p[i].y = y * child->zoom;
    }
}

/**
 * Deliver TouchEvent for the fingers that are down; true when the page cancelled it.
 * @param p (Page*) of a tab
 * @param t (const TouchInfo*) in view points, as for page_mouse_move
 * @return (bool)
 */
bool page_touch(Page* p, const TouchInfo* t) {
    if (!p || p->dead || is_inner(p) || !t || t->n < 1 || t->phase < 0 || t->phase > TOUCH_CANCEL)
        return false;
    if (p->far)
        return touch_far(p, t);
    engine_enter(p->b);
    page_stir(p);
    Pointer* q = pointer_of(p);
    int i      = 0;
    for (; i < t->n; i++)
        if (t->p[i].id == t->changed)
            break;
    if (i == t->n)
        i = 0;
    Spot s     = {0};
    int known  = finger_of(q, t->p[i].id);
    Page* away = NULL;
    if (known < 0)
        finger_target(p, q, t, i, &s);
    else {
        s.v  = q->finger[known].v;
        s.el = q->finger[known].el;
        away = q->finger[known].away;
    }
    if (!away)
        away = s.away;
    bool taken = false;
    if (away && !away->dead) {
        TouchInfo e = *t;
        touch_into(p, away, &e);
        taken = touch_far(away, &e);
    } else
        taken = touch_fire(p, q, t, &s);
    if ((t->phase == TOUCH_END || t->phase == TOUCH_CANCEL) &&
        (known = finger_of(q, t->changed)) >= 0)
        finger_drop(q, known);
    if (t->phase == TOUCH_CANCEL)
        while (q->nfingers)
            finger_drop(q, 0);
    engine_leave(p->b);
    return taken;
}

/**
 * Ask another process for the caret rectangles of its selection ends.
 * @param p (Page*)
 * @param anchor (Rect*)
 * @param focus (Rect*)
 * @return (bool)
 */
static bool sel_ends_far(Page* p, Rect* anchor, Rect* focus) {
    Buf text = {0};
    FmResult r;
    if (!p->far || !far_call(p, (FmCall){.what = FAR_SEL_ENDS}, &r, &text, 0) || !r.a ||
        text.n < 8 * sizeof(f32)) {
        buf_free(&text);
        return false;
    }
    memcpy(anchor, text.p, sizeof *anchor);
    memcpy(focus, text.p + sizeof *anchor, sizeof *focus);
    buf_free(&text);
    return true;
}

/**
 * Store the caret rectangles of the selection ends in view points.
 * @param p (Page*)
 * @param anchor (Rect*)
 * @param focus (Rect*)
 * @return (bool) false when nothing is selected
 */
bool page_selection_ends(Page* p, Rect* anchor, Rect* focus) {
    if (!p || p->dead || is_inner(p) || !anchor || !focus)
        return false;
    if (p->far)
        return sel_ends_far(p, anchor, focus);
    engine_enter(p->b);
    View* v = focused_view(root_of(p));
    if (!live(v)) {
        engine_leave(p->b);
        return false;
    }
    if (v->p->far) {
        Page* c = v->p;
        engine_leave(p->b);
        if (!sel_ends_far(c, anchor, focus))
            return false;
        far_place(c->far, &anchor->x, &anchor->y);
        far_place(c->far, &focus->x, &focus->y);
        return true;
    }
    DomPoint a, f;
    page_selection(v->p, &a, &f);
    page_update_rendering(v->p);
    Rect ra = point_rect(v, a), rf = point_rect(v, f);
    rect_to_top(v, &ra);
    rect_to_top(v, &rf);
    *anchor = (Rect){ra.x * p->zoom, ra.y * p->zoom, ra.w * p->zoom, ra.h * p->zoom};
    *focus  = (Rect){rf.x * p->zoom, rf.y * p->zoom, rf.w * p->zoom, rf.h * p->zoom};
    engine_leave(p->b);
    return a.node && f.node && (a.node != f.node || a.off != f.off);
}

/**
 * Ask the renderer which cursor the mouse has now: what it says by itself comes later.
 * @param p (Page*)
 * @return (int) -1 when the page is not in a renderer, whose answer is the host's at once
 */
int page_cursor_now(Page* p) {
    FmResult r;
    if (!p || p->dead || !p->far || !far_call(p, (FmCall){.what = FAR_CURSOR}, &r, NULL, 0))
        return -1;
    return (int)r.a;
}

/**
 * Return the text position nearest to a point in view coordinates.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param out (DomPoint*)
 * @return (bool)
 */
bool page_point_at(Page* p, f32 x, f32 y, DomPoint* out) {
    bool ok = false;
    if (!p || p->dead || p->far || is_inner(p) || !out)
        return false;
    engine_enter(p->b);
    View* v = focused_view(root_of(p));
    if (live(v)) {
        f32 cx = x / p->zoom, cy = y / p->zoom;
        page_update_rendering(v->p);
        view_update(v);
        view_client(v, &cx, &cy);
        *out = point_at(v, cx, cy, &ok);
    }
    engine_leave(p->b);
    return ok;
}

/**
 * Move one end of the selection to a point in view coordinates.
 * @param p (Page*)
 * @param grip (int) 1 for the anchor, 2 for the focus
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
bool page_select_to(Page* p, int grip, f32 x, f32 y) {
    if (!p || p->dead || is_inner(p) || (grip != 1 && grip != 2))
        return false;
    if (p->far) {
        FmResult r;
        return far_call(
                   p,
                   (FmCall){
                       .what = FAR_SELECT_TO, .a = (u32)grip, .b = far_bits(x), .c = far_bits(y)},
                   &r, NULL, 0) &&
               r.a;
    }
    engine_enter(p->b);
    View* fv = focused_view(root_of(p));
    Page* c  = live(fv) ? fv->p : NULL;
    f32 cx = x / p->zoom, cy = y / p->zoom;
    if (c && c->far && live(c->v))
        view_client(c->v, &cx, &cy);
    engine_leave(p->b);
    if (c && c->far && live(c->v)) {
        FmResult r;
        return far_call(c,
                        (FmCall){.what = FAR_SELECT_TO,
                                 .a    = (u32)grip,
                                 .b    = far_bits(cx * c->zoom),
                                 .c    = far_bits(cy * c->zoom)},
                        &r, NULL, 0) &&
               r.a;
    }
    DomPoint pt, a, f;
    if (!page_point_at(p, x, y, &pt))
        return false;
    engine_enter(p->b);
    View* v = focused_view(root_of(p));
    bool ok = live(v);
    if (ok) {
        a  = v->anchor;
        f  = v->caret;
        ok = a.node && f.node;
        if (ok)
            sel_set(v, grip == 1 ? pt : a, grip == 1 ? f : pt);
    }
    engine_leave(p->b);
    return ok;
}

/**
 * Close the list of a drop-down or a picker without a choice, as the way back of a telephone does
 * first.
 * @param p (Page*) of a tab
 * @return (bool) false when none was open
 */
bool page_drop_popup(Page* p) {
    if (!p || p->dead || p->far || !popup_owner(p))
        return false;
    engine_enter(p->b);
    popup_close(p, false);
    engine_leave(p->b);
    return true;
}
