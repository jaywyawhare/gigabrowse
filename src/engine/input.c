#include "input.h"
#include "far.h"
#include "cssc.h"

#define SNAP_MS 120.0
#define LATCH_MS 200.0

/**
 * Dispatch a plain event at t, or at the window for NULL; false when it was cancelled.
 * @param v (View*)
 * @param t (Node*)
 * @param type (const char*)
 * @param bubbles (bool)
 * @param cancelable (bool)
 * @return (bool)
 */
bool fire(View* v, Node* t, const char* type, bool bubbles, bool cancelable) {
    if (!live(v) || !v->web)
        return true;
    return web_dispatch_simple(v->web, t, str_c(type),
                               (EventInit){bubbles, cancelable, !strcmp(type, "input")});
}

/**
 * Dispatch an InputEvent at t; false when it was cancelled.
 * @param v (View*)
 * @param t (Element*)
 * @param type (const char*)
 * @param data (Str)
 * @param input_type (const char*)
 * @return (bool)
 */
bool fire_input(View* v, Element* t, const char* type, Str data, const char* input_type) {
    if (!live(v) || !v->web)
        return true;
    const bool ok = web_dispatch_input(v->web, &t->n, str_c(type), data,
                                       input_type ? str_c(input_type) : S(""));
    if (!strcmp(type, "input"))
        spell_edited(v, t, true);
    return ok;
}

/**
 * Dispatch a mouse, pointer or wheel event at t; false when it was cancelled.
 * @param v (View*)
 * @param t (Element*)
 * @param type (const char*)
 * @param m (const MouseInfo*)
 * @return (bool)
 */
bool mouse_event(View* v, Element* t, const char* type, const MouseInfo* m) {
    if (!live(v) || !v->web || t->n.doc != v->doc)
        return true;
    return web_dispatch_mouse(v->web, &t->n, str_c(type), m);
}

/**
 * Return n if it is an element, else the element around it; a shadow root gives its host.
 * @param n (Node*)
 * @return (Element*)
 */
Element* event_element(Node* n) {
    while (n && !is_el(n))
        n = n->is_shadow_root ? &node_host(n)->n : n->parent;
    return (Element*)n;
}

/**
 * Return m with client position x, y of a document and its page position to match.
 * @param v (View*)
 * @param m (const MouseInfo*)
 * @param x (f32)
 * @param y (f32)
 * @return (MouseInfo)
 */
MouseInfo mouse_for(View* v, const MouseInfo* m, f32 x, f32 y) {
    MouseInfo r      = *m;
    r.x              = x;
    r.y              = y;
    r.page_x         = x + v->sx;
    r.page_y         = y + v->sy;
    r.related        = NULL;
    r.detail         = MAX(m->detail, 0);
    r.dx             = m->dx / v->p->zoom;
    r.dy             = m->dy / v->p->zoom;
    const Pointer* q = pointer_of(v->p);
    f32 zoom         = root_of(v->p)->zoom;
    r.screen_x       = q->x * zoom;
    r.screen_y       = q->y * zoom + PAGE_TOOLBAR + PAGE_MENU_BAR;
    return r;
}

typedef struct Skip {
    View* v;
    Element* hit;
} Skip;

/**
 * Hit test callback: remember the topmost element that is not inert.
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void first_lively(void* ud, Element* e) {
    Skip* s = ud;
    if (!s->hit && !is_inert(s->v, e))
        s->hit = e;
}

/**
 * Find what is at client point x, y of the tab, going down into frames.
 * @param top (Page*)
 * @param x (f32)
 * @param y (f32)
 * @return (Spot)
 */
Spot spot_at(Page* top, f32 x, f32 y) {
    Spot s = {.v = top->v, .x = x, .y = y};
    for (int depth = 0; depth <= MAX_FRAME_DEPTH; depth++) {
        View* v = s.v;
        view_update(v);
        s.el  = doc_element(v->doc);
        s.hit = (Hit){0};
        if (!layout_root(v->l))
            return s;
        s.hit      = hit_test(v->l, s.x + v->sx, s.y + v->sy);
        Element* e = as_el(s.hit.node);
        if (e && is_inert(v, e)) {
            Skip k = {v, NULL};
            hit_test_all(v->l, s.x + v->sx, s.y + v->sy, first_lively, &k);
            s.hit =
                (Hit){.node = k.hit ? &k.hit->n : NULL, .box = k.hit ? box_of(&k.hit->n) : NULL};
            e = k.hit;
        }
        if (!e)
            return s;
        s.el = e;
        if (el_is(&e->n, T_img) && s.hit.box) {
            Rect c     = box_content_rect(s.hit.box);
            Element* a = web_area_at(e, s.hit.x - c.x, s.hit.y - c.y);
            if (a)
                s.el = a;
        }
        Page* k = page_of_frame(e);
        if (!k || !live(k->v) || !s.hit.box || s.hit.scrollbar)
            return s;
        Rect c = box_content_rect(s.hit.box);
        if (s.hit.x < c.x || s.hit.y < c.y || s.hit.x >= c.x + c.w || s.hit.y >= c.y + c.h)
            return s;
        s.x = s.hit.x - c.x;
        s.y = s.hit.y - c.y;
        if (k->away) {
            s.away = k;
            return s;
        }
        s.v = k->v;
    }
    return s;
}

/**
 * The target of events: the captured element, the document where the button went down, or else what
 * is under the mouse.
 * @param top (Page*)
 * @return (Spot)
 */
static Spot target_spot(Page* top) {
    Pointer* q = pointer_of(top);
    if (q->lock)
        return pointer_lock_spot(q);
    Spot s;
    if (away_held(top, &s))
        return s;
    s          = spot_at(top, q->x, q->y);
    View* held = in_view(q->capture_v, q->capture) ? q->capture_v
                 : q->buttons && live(q->down_v)   ? q->down_v
                                                   : NULL;
    if (held && held != s.v) {
        s = (Spot){.v = held, .el = doc_element(held->doc), .x = q->x, .y = q->y};
        view_client(held, &s.x, &s.y);
    }
    if (in_view(q->capture_v, q->capture))
        s.el = q->capture;
    return s;
}

/**
 * Append e and its flat tree ancestors, each pinned.
 * @param e (Element*)
 * @param out (Els*)
 * @return (void)
 */
static void chain_of(Element* e, Els* out) {
    for (Node* n = e ? &e->n : NULL; n; n = flat_up(n))
        if (is_el(n))
            vec_push(out, keep((Element*)n));
}

/**
 * Unpin and free a list made by chain_of.
 * @param l (Els*)
 * @return (void)
 */
static void chain_free(Els* l) {
    for (size_t i = 0; i < l->n; i++)
        drop(l->p[i]);
    vec_free(l);
}

/**
 * Move the hover of one document to e and fire the out, leave, over and enter events.
 * @param v (View*)
 * @param e (Element*)
 * @param m (const MouseInfo*)
 * @param mouse (bool)
 * @return (void)
 */
static void hover_to(View* v, Element* e, const MouseInfo* m, bool mouse) {
    Ui* u        = ui_of(v);
    Element* old = u->hover;
    if (old == e)
        return;
    Els a = {0}, b = {0};
    chain_of(old, &a);
    chain_of(e, &b);
    size_t i = a.n, k = b.n;
    while (i && k && a.p[i - 1] == b.p[k - 1]) {
        i--;
        k--;
    }
    u->hover = e;
    state_chain(&u->hovered, e, EL_HOVER);
    Element* label = NULL;
    for (size_t j = 0; j < b.n && !label; j++)
        if (el_is(&b.p[j]->n, T_label))
            label = b.p[j];
    Element* ctl = label ? label_control(label) : NULL;
    if (u->hover_ctl && u->hover_ctl != ctl) {
        bool in = false;
        for (size_t j = 0; j < b.n; j++)
            in |= b.p[j] == u->hover_ctl;
        if (!in)
            el_set_state(u->hover_ctl, EL_HOVER, false);
    }
    u->hover_ctl = ctl;
    if (ctl)
        el_set_state(ctl, EL_HOVER, true);
    static const char* const names[2][4] = {
        {"pointerout", "pointerleave", "pointerover", "pointerenter"},
        {"mouseout", "mouseleave", "mouseover", "mouseenter"}};
    for (int r = 0; r < (mouse ? 2 : 1); r++) {
        MouseInfo x = *m;
        x.button    = r ? 0 : -1;
        x.detail    = 0;
        x.related   = e ? &e->n : NULL;
        if (i || (old && !i))
            mouse_event(v, old, names[r][0], &x);
        for (size_t j = 0; j < i; j++)
            mouse_event(v, a.p[j], names[r][1], &x);
        x.related = old ? &old->n : NULL;
        if (e)
            mouse_event(v, e, names[r][2], &x);
        for (size_t j = k; j-- > 0;)
            mouse_event(v, b.p[j], names[r][3], &x);
    }
    chain_free(&a);
    chain_free(&b);
}

/**
 * Every document of the tab: the frames on the way to v are hovered too.
 * @param top (Page*)
 * @param v (View*)
 * @param e (Element*)
 * @param mouse (bool)
 * @return (void)
 */
static void hover_path(Page* top, View* v, Element* e, bool mouse) {
    Pointer* q  = pointer_of(top);
    ViewList vs = {0};
    views_of(top, &vs);
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < vs.n; i++) {
            View* w = vs.p[pass ? i : vs.n - 1 - i];
            if (!live(w))
                continue;
            Element* want = w == v && in_view(v, e) ? e : NULL;
            for (Page* p = v && live(v) ? v->p : NULL; p && is_inner(p); p = p->parent)
                if (p->parent->v == w)
                    want = p->frame_el;
            if ((want != NULL) != pass || ui_of(w)->hover == want)
                continue;
            f32 x = q->x, y = q->y;
            view_client(w, &x, &y);
            MouseInfo m = mouse_for(w, &q->last, x, y);
            m.buttons   = q->buttons;
            hover_to(w, want, &m, mouse);
        }
    vec_free(&vs);
}

/**
 * Show the URL of a link in the host's status line; an empty string clears it.
 * @param top (Page*)
 * @param s (Str)
 * @return (void)
 */
void set_status(Page* top, Str s) {
    Pointer* q = pointer_of(top);
    if (str_eq(q->status, s))
        return;
    set_own(&q->status, s);
    if (top->h.status)
        top->h.status(top->h.ud, s.n ? q->status : S(""));
}

/**
 * Tell the host which title belongs to what is under the mouse; an empty one says that none does.
 * @param top (Page*)
 * @param s (Str)
 * @return (void)
 */
static void set_tip(Page* top, Str s) {
    Pointer* q = pointer_of(top);
    if (str_eq(q->tip, s))
        return;
    set_own(&q->tip, s);
    if (top->h.tip)
        top->h.tip(top->h.ud, s.n ? q->tip : S(""));
}

/**
 * Return the title of an element, or that of the nearest one around it that has any: an empty one
 * stops the search. In SVG it is the text of an element of its own.
 * @param n (Node*)
 * @param out (Arena*)
 * @return (Str) at most TIP_BYTES of it
 */
static Str title_around(Node* n, Arena* out) {
    for (; n; n = flat_up(n)) {
        if (!is_el(n))
            continue;
        const Attr* a = el_attr((Element*)n, A_title);
        if (a && ((Element*)n)->ns == NS_HTML)
            return str_cut(str_trim(a->value), TIP_BYTES);
        for (Node* c = ((Element*)n)->ns == NS_HTML ? NULL : n->first; c; c = c->next)
            if (el_is_svg(c, T_title)) {
                Buf b = {0};
                node_text_content(c, &b);
                Str own = arena_str(out, str_cut(str_trim(buf_str(&b)), TIP_BYTES));
                buf_free(&b);
                return own;
            }
    }
    return S("");
}

/**
 * Return the link at or above n, an <a>, <area> or SVG <a> with href, or NULL.
 * @param n (Node*)
 * @return (Element*)
 */
Element* link_around(Node* n) {
    for (; n; n = flat_up(n))
        if ((el_is(n, T_a) || el_is(n, T_area))
                ? el_has((Element*)n, A_href)
                : el_is_svg(n, T_a) &&
                      (el_has((Element*)n, A_href) || el_has((Element*)n, A_xlink_href)))
            return (Element*)n;
    return NULL;
}

/**
 * Return the absolute URL of a link in the arena, or an empty string when it is invalid.
 * @param v (View*)
 * @param a (Element*)
 * @param out (Arena*)
 * @return (Str)
 */
Str link_url(View* v, Element* a, Arena* out) {
    Attr* h = el_attr(a, A_href);
    if (!h)
        h = el_attr(a, A_xlink_href);
    Str u = h ? view_url_of(v, out, str_trim(h->value)) : (Str){0};
    return u.p ? u : S("");
}

/**
 * Tell whether client point x, y is on the corner that resizes e.
 * @param v (View*)
 * @param e (Element*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static bool resize_corner(View* v, Element* e, f32 x, f32 y) {
    Box* b = box_of(&e->n);
    if (!b || !b->cs->resize || (!box_is_scroller(b) && control_type(e) != CTL_TEXTAREA))
        return false;
    Rect r = box_page_rect(b, true);
    x += v->sx - r.x;
    y += v->sy - r.y;
    return x >= r.w - b->br - 15 && x < r.w && y >= r.h - b->bb - 15 && y < r.h;
}

/**
 * Return the cursor for a spot, a CUR_ value.
 * @param s (const Spot*)
 * @return (int)
 */
static int cursor_of(const Spot* s) {
    const ComputedStyle* cs = s->el ? s->el->style : NULL;
    if (s->hit.scrollbar && pointer_of(s->v->p)->bar_v == s->v)
        return CUR_DEFAULT;
    if (!cs)
        return CUR_DEFAULT;
    if (resize_corner(s->v, s->el, s->x, s->y))
        return CUR_NWSE_RESIZE;
    if (control_is_text(control_type(s->el)) && cs->cursor == CUR_TEXT && s->hit.box &&
        control_part(s->el, s->hit.x, s->hit.y))
        return CUR_DEFAULT;
    if (cs->cursor != CUR_AUTO)
        return cs->cursor;
    if (s->hit.box && s->hit.box->kind == BOX_TEXT && selectable(&s->el->n))
        return CUR_TEXT;
    return editing_host(&s->el->n) ? CUR_TEXT : CUR_DEFAULT;
}

/**
 * Fire lost and got events for a change of capture: "process pending pointer capture".
 * @param top (Page*)
 * @return (void)
 */
static void capture_settle(Page* top) {
    Pointer* q = pointer_of(top);
    if (q->capture_next == q->capture)
        return;
    Element *old = q->capture, *now = q->capture_next;
    View *ov = q->capture_v, *nv = q->capture_next_v;
    q->capture   = now;
    q->capture_v = now ? nv : NULL;
    keep(old);
    keep(now);
    MouseInfo m = q->last;
    m.buttons   = q->buttons;
    if (in_view(ov, old)) {
        MouseInfo x = mouse_for(ov, &m, q->x, q->y);
        view_client(ov, &x.x, &x.y);
        mouse_event(ov, old, "lostpointercapture", &x);
    }
    if (in_view(nv, now)) {
        MouseInfo x = mouse_for(nv, &m, q->x, q->y);
        view_client(nv, &x.x, &x.y);
        mouse_event(nv, now, "gotpointercapture", &x);
    }
    drop(old);
    drop(now);
}

/**
 * Set the pending pointer capture target, NULL to release; needs a pressed button.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_set_pointer_capture(Page* p, Element* e) {
    if (!p || p->dead)
        return;
    Pointer* q = pointer_of(p);
    if (e && (!q->buttons || !in_view(p->v, e)))
        return;
    q->capture_next   = e;
    q->capture_next_v = e ? p->v : NULL;
}

/**
 * Return the pending capture target if it is in this page, else NULL.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_pointer_capture(Page* p) {
    Pointer* q = p && !p->dead ? root_of(p)->ptr : NULL;
    return q && q->capture_next && q->capture_next_v == p->v ? q->capture_next : NULL;
}

/**
 * Tell whether a mouse button is held down in the tab.
 * @param p (Page*)
 * @return (bool)
 */
bool page_button_down(Page* p) {
    return p && !p->dead && root_of(p)->ptr && root_of(p)->ptr->buttons;
}

/**
 * Each window has a time of its own.
 * @param p (Page*)
 * @return (f64)
 */
f64 page_last_activation(Page* p) {
    return !p || p->dead ? 0 : p->far ? p->far->acted : p->v->activation;
}

/**
 * Give user activation to frames below p that have the same origin as `by`.
 * @param p (Page*)
 * @param by (const View*)
 * @param now (f64)
 * @return (void)
 */
static void activate_below(Page* p, const View* by, f64 now) {
    for (size_t i = 0; i < p->frames.n; i++) {
        Page* c = p->frames.p[i];
        if (c->dead)
            continue;
        if (site_same(c->v->site, by->site))
            c->v->activation = now;
        activate_below(c, by, now);
    }
}

/**
 * Record user activation for a window, its ancestors and its same-origin descendants.
 * @param v (View*)
 * @return (void)
 */
void view_activated(View* v) {
    f64 now = now_ms();
    for (Page* p = v->p; p; p = p->parent)
        p->v->activation = now;
    activate_below(v->p, v, now);
    view_keep_site(root_of(v->p)->v, false);
}

/**
 * Use up the transient user activation of every window of the tab.
 * @param p (Page*)
 * @return (void)
 */
void page_consume_activation(Page* p) {
    if (!p || p->dead)
        return;
    p = root_of(p);
    for (size_t i = 0; i < p->b->pages.n; i++) {
        Page* q = p->b->pages.p[i];
        if (!q->dead && root_of(q) == p && q->v->activation != 0)
            q->v->activation = ACTIVATION_USED;
    }
}

/**
 * Scroll so that the dragged thumb follows the mouse; off is where it was grabbed.
 * @param v (View*)
 * @param e (Element*)
 * @param axis (int)
 * @param off (f32)
 * @return (void)
 */
static void scrollbar_drag(View* v, Element* e, int axis, f32 off) {
    Pointer* q = pointer_of(v->p);
    Box* b     = e ? box_of(&e->n) : layout_root(v->l);
    Rect track, thumb;
    bool classic;
    f32 x = q->x, y = q->y, max[2];
    if (!b || !paint_scrollbar(b, axis, &track, &thumb, &classic))
        return;
    view_client(v, &x, &y);
    if (e) {
        Rect r = box_page_rect(b, true);
        x += v->sx - r.x;
        y += v->sy - r.y;
    }
    f32 at   = (axis ? y - track.y : x - track.x) - off,
        room = axis ? track.h - thumb.h : track.w - thumb.w;
    if (!(room > 0))
        return;
    box_scroll_range(b, &max[0], &max[1]);
    f32 to = CLAMP(at / room, 0, 1) * max[axis];
    if (!axis && b->cs->direction == 1)
        to -= max[0];
    scroll_free(v, e, axis ? b->scroll_x : to, axis ? to : b->scroll_y, false);
    show_bar(v, e);
}

/**
 * Set the inline size of e by how far its corner was dragged.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
static void resize_drag(View* v, Element* e) {
    Pointer* q = pointer_of(v->p);
    Box* b     = box_of(&e->n);
    if (!b)
        return;
    bool border = b->cs->box_sizing == 1;
    int how     = b->cs->resize;
    f32 w    = MAX(q->drag_x + q->x - q->down_x, 15) - (border ? 0 : b->pl + b->pr + b->bl + b->br),
        h    = MAX(q->drag_y + q->y - q->down_y, 15) - (border ? 0 : b->pt + b->pb + b->bt + b->bb);
    Decls* d = style_inline(v->se, e);
    if (how != 3 && how != 4)
        decls_put(d, PROP_width, (const CVal[]){PX(MAX(w, 0)), {0}});
    if (how != 2 && how != 5)
        decls_put(d, PROP_height, (const CVal[]){PX(MAX(h, 0)), {0}});
    style_inline_changed(v->se, e);
}

/**
 * Continue whatever a held button is dragging, after a move or an autoscroll.
 * @param top (Page*)
 * @return (void)
 */
static void drag_step(Page* top) {
    Pointer* q = pointer_of(top);
    View* v    = q->drag_v;
    if (q->drag == DRAG_NONE || q->drag == DRAG_DATA || q->drag == DRAG_DATA_MAYBE)
        return;
    if (!live(v)) {
        q->drag = DRAG_NONE;
        return;
    }
    f32 x = q->x, y = q->y;
    view_update(v);
    view_client(v, &x, &y);
    if (fabsf(q->x - q->down_x) + fabsf(q->y - q->down_y) >= 3)
        q->drag_moved = true;
    switch (q->drag) {
    case DRAG_SELECT:
        if (q->drag_moved)
            sel_drag(v, x, y);
        break;
    case DRAG_FIELD:
        if (q->drag_moved && in_view(v, q->drag_el))
            field_drag(v, q->drag_el, x, y);
        break;
    case DRAG_RANGE:
        if (in_view(v, q->drag_el))
            range_drag(v, q->drag_el, x, y, false);
        break;
    case DRAG_SCROLLBAR:
        scrollbar_drag(v, q->drag_el, q->drag_axis, q->drag_off);
        break;
    case DRAG_RESIZE:
        if (in_view(v, q->drag_el))
            resize_drag(v, q->drag_el);
        break;
    case DRAG_LIST:
        if (in_view(v, q->drag_el))
            list_mouse(v, q->drag_el, x, y, false, true, false);
        break;
    case DRAG_PLAYER:
        if (in_view(v, q->drag_el))
            media_ui_drag(v, q, x);
        break;
    default:
        break;
    }
}

/**
 * While something is being selected and the mouse is outside of the box, that box scrolls.
 * @param top (Page*)
 * @return (bool)
 */
bool drag_autoscroll(Page* top) {
    Pointer* q = pointer_of(top);
    View* v    = q->drag == DRAG_DATA ? q->data_over_v : q->drag_v;
    if (!live(v))
        return false;
    f32 x = q->x, y = q->y, w, h;
    view_client(v, &x, &y);
    Element* e = q->drag == DRAG_FIELD || q->drag == DRAG_LIST ? q->drag_el : NULL;
    if (e && in_view(v, e) && box_of(&e->n)) {
        Rect r = box_page_rect(box_of(&e->n), true);
        f32 cx = x + v->sx, cy = y + v->sy,
            dx = cx < r.x         ? cx - r.x
                 : cx > r.x + r.w ? cx - r.x - r.w
                                  : 0,
            dy = cy < r.y         ? cy - r.y
                 : cy > r.y + r.h ? cy - r.y - r.h
                                  : 0;
        if ((dx || dy) && scroll_box(v, e, dx / 4, dy / 4, false)) {
            drag_step(top);
            return true;
        }
        return false;
    }
    page_view_size(v->p, &w, &h);
    f32 edge = q->drag == DRAG_DATA ? 20 : 0;
    f32 dx   = x < edge       ? x - edge
               : x > w - edge ? x - w + edge
                              : 0,
        dy   = y < edge       ? y - edge
               : y > h - edge ? y - h + edge
                              : 0;
    if ((dx || dy) && q->inside + q->drag_moved &&
        scroll_box(v, NULL, CLAMP(dx / 3, -40, 40), CLAMP(dy / 3, -40, 40), false)) {
        drag_step(top);
        return true;
    }
    return false;
}

typedef struct Look {
    int cursor;
    Arena a;
    Str status, tip;
    bool bar;
    View* v;
    Element* bar_el;
    int axis;
} Look;

/**
 * Note cursor, link and scrollbar of a spot before script can change it; free l.a afterwards.
 * @param s (const Spot*)
 * @return (Look)
 */
static Look look_at(const Spot* s) {
    Look l     = {.cursor = cursor_of(s),
                  .v      = s->v,
                  .bar    = s->hit.scrollbar != NULL,
                  .axis   = s->hit.scrollbar_axis};
    l.bar_el   = s->hit.scrollbar == doc_element(s->v->doc) ? NULL : s->hit.scrollbar;
    Element* a = link_around(&s->el->n);
    if (a) {
        Str to   = link_url(s->v, a, &l.a);
        Page* in = target_page(s->v->p, to, link_target(s->v, a));
        l.status = nav_shown(in ? in : root_of(s->v->p), to, &l.a);
    }
    l.tip = l.bar ? S("") : arena_str(&l.a, title_around(&s->el->n, &l.a));
    return l;
}

/**
 * Update hover, cursor and status under the mouse; real also fires the move events.
 * @param top (Page*)
 * @param real (bool)
 * @return (void)
 */
void pointer_moved(Page* top, bool real) {
    Pointer* q = pointer_of(top);
    q->moved   = false;
    capture_settle(top);
    if (top->dead)
        return;
    Spot s = target_spot(top);
    if (!live(s.v) || !s.el)
        return;
    Look l      = look_at(&s);
    MouseInfo m = mouse_for(s.v, &q->last, s.x, s.y);
    m.buttons   = q->buttons;
    keep(s.el);
    media_ui_hover(top, &s, real);
    hover_path(top, s.v, s.el, !q->no_mouse);
    const bool passed = away_mouse(top, &s, real);
    if (real && !passed && in_view(s.v, s.el)) {
        m.button = -1;
        m.detail = 0;
        mouse_event(s.v, s.el, "pointermove", &m);
        m.button = 0;
        if (!q->no_mouse && in_view(s.v, s.el))
            mouse_event(s.v, s.el, "mousemove", &m);
    }
    drop(s.el);
    if (!top->dead && real)
        drag_step(top);
    if (!top->dead) {
        bool hot = l.bar && live(l.v) && q->bar_v == l.v && q->bar_el == l.bar_el;
        if (hot != q->bar_hot) {
            q->bar_hot = hot;
            q->bar_t   = now_ms();
            page_mark_dirty(top);
        }
        if (hot)
            q->bar_axis = l.axis;
        if (!passed && (q->drag == DRAG_NONE || q->drag == DRAG_DATA_MAYBE)) {
            if (l.cursor != q->cursor) {
                q->cursor = l.cursor;
                if (top->h.cursor)
                    top->h.cursor(top->h.ud, l.cursor);
            }
            if (!top->dead)
                set_status(top, l.status);
            if (!top->dead)
                set_tip(top, l.tip);
        }
    }
    arena_free(&l.a);
}

/**
 * Store the last mouse input of the host, converted to CSS pixels.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @return (void)
 */
static void place(Page* p, const MouseInfo* m) {
    Pointer* q = pointer_of(p);
    q->last    = *m;
    if (!q->lock) {
        q->x = isfinite(m->x) ? m->x / p->zoom : 0;
        q->y = isfinite(m->y) ? m->y / p->zoom : 0;
    }
    q->last.x = q->x;
    q->last.y = q->y;
    q->inside = true;
}

/**
 * Handle a mouse move: a popup, a drag, or hover and move events.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @return (void)
 */
void page_mouse_move(Page* p, const MouseInfo* m) {
    if (p && !p->dead && p->far) {
        far_mouse(p, FAR_MOVE, m);
        return;
    }
    if (!p || p->dead || is_inner(p))
        return;
    engine_enter(p->b);
    page_stir(p);
    Pointer* q = pointer_of(p);
    place(p, m);
    if (q->drag == DRAG_DATA)
        drag_data_move(p, m);
    else if (popup_mouse(p, m, 0)) {
    } else if (q->drag == DRAG_DATA_MAYBE &&
               fabsf(q->x - q->down_x) + fabsf(q->y - q->down_y) >= 4) {
        pointer_moved(p, true);
        if (!p->dead && q->drag == DRAG_DATA_MAYBE) {
            q->drag = DRAG_NONE;
            drag_data_begin(p, m);
        }
    } else
        pointer_moved(p, true);
    engine_leave(p->b);
}

/**
 * Look under the mouse in a document that is shown again: it has moved since.
 * @param top (Page*)
 * @return (void)
 */
void ui_woken(Page* top) {
    if (top->dead || !top->ptr)
        return;
    if (top->ptr->inside)
        top->ptr->moved = true;
    else
        hover_path(top, NULL, NULL, true);
}

/**
 * End the hover when the mouse leaves the view, unless a button is held.
 * @param p (Page*)
 * @return (void)
 */
void page_mouse_leave(Page* p) {
    if (p && !p->dead && p->far) {
        far_mouse(p, FAR_LEAVE, NULL);
        return;
    }
    if (!p || p->dead || is_inner(p) || !p->ptr || !p->ptr->inside)
        return;
    Pointer* q = p->ptr;
    if (q->buttons)
        return;
    engine_enter(p->b);
    q->inside = false;
    media_ui_hover(p, NULL, false);
    hover_path(p, NULL, NULL, true);
    away_mouse(p, NULL, true);
    if (!p->dead) {
        set_status(p, S(""));
        set_tip(p, S(""));
        if (q->bar_hot) {
            q->bar_hot = false;
            q->bar_t   = now_ms();
            page_mark_dirty(p);
        }
        q->cursor = -1;
    }
    engine_leave(p->b);
}

/**
 * Tell whether e is a disabled control or inside one, where clicks are not events.
 * @param e (Element*)
 * @return (bool)
 */
static bool dead_control(Element* e) {
    for (Node* n = &e->n; n; n = flat_up(n))
        if (el_is(n, T_button) || el_is(n, T_input) || el_is(n, T_select) || el_is(n, T_textarea)) {
            if (sel_is_disabled((Element*)n))
                return true;
        }
    return false;
}

/**
 * Return the form control at or above e, options aside, or NULL.
 * @param e (Element*)
 * @return (Element*)
 */
static Element* pressed_control(Element* e) {
    for (Node* n = &e->n; n; n = flat_up(n)) {
        ControlType t = is_el(n) ? control_type((Element*)n) : CTL_NONE;
        if (t != CTL_NONE && t != CTL_OPTION)
            return (Element*)n;
    }
    return NULL;
}

/**
 * Begin a drag of kind k at e.
 * @param q (Pointer*)
 * @param k (DragKind)
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
static void start(Pointer* q, DragKind k, View* v, Element* e) {
    q->drag        = k;
    q->drag_v      = v;
    q->drag_el     = e;
    q->scroll_next = now_ms() + 50;
}

/**
 * Grab the thumb or scroll by a page; false when no scrollbar that shows was hit.
 * @param top (Page*)
 * @param s (const Spot*)
 * @return (bool)
 */
static bool on_scrollbar(Page* top, const Spot* s) {
    Pointer* q = pointer_of(top);
    if (!s->hit.scrollbar)
        return false;
    Element* e = s->hit.scrollbar == doc_element(s->v->doc) ? NULL : s->hit.scrollbar;
    Box* b     = e ? box_of(&e->n) : layout_root(s->v->l);
    Rect track, thumb;
    bool classic;
    int axis = s->hit.scrollbar_axis;
    if (!b || !paint_scrollbar(b, axis, &track, &thumb, &classic))
        return false;
    if (!classic && (q->bar_v != s->v || q->bar_el != e))
        return false;
    f32 x = s->x, y = s->y;
    if (e) {
        Rect r = box_page_rect(b, true);
        x += s->v->sx - r.x;
        y += s->v->sy - r.y;
    }
    f32 at = axis ? y : x, a = axis ? thumb.y : thumb.x, n = axis ? thumb.h : thumb.w;
    if (at >= a && at < a + n) {
        start(q, DRAG_SCROLLBAR, s->v, e);
        q->drag_axis = axis;
        q->drag_off  = at - a;
        return true;
    }
    f32 page = (axis ? b->h : b->w) * (at < a ? -0.875f : 0.875f);
    scroll_box(s->v, e, axis ? 0 : page, axis ? page : 0, true);
    return true;
}

/**
 * Get the label around an element, looking no further than a focusable element.
 * @param e (Element*)
 * @param focusable (Element*) or NULL
 * @return (Element*)
 */
static Element* label_around(Element* e, Element* focusable) {
    for (Node* n = &e->n; n && n != (focusable ? &focusable->n : NULL); n = flat_up(n))
        if (el_is(n, T_label))
            return (Element*)n;
    return NULL;
}

/**
 * Press a text field: step, clear, open its picker or place the caret, depending on the part.
 * @param v (View*)
 * @param q (Pointer*)
 * @param c (Element*)
 * @param s (const Spot*)
 * @param part (int) as control_part gives it
 * @param shift (bool)
 * @return (void)
 */
static void press_field(View* v, Pointer* q, Element* c, const Spot* s, int part, bool shift) {
    int step = part == 1 ? 1 : -1;
    switch (part) {
    case 1:
    case 2:
        start(q, DRAG_NONE, v, c);
        if (control_mutable(c) && range_step(v, c, step, 0) && in_view(v, c)) {
            q->repeat   = step;
            q->repeat_t = now_ms() + 400;
            q->drag_v   = v;
            q->drag_el  = c;
        }
        break;
    case 3:
        if (control_mutable(c))
            field_pick(v, c, S(""));
        break;
    case 4:
    case 5:
        popup_open(v, c, false);
        break;
    default:
        start(q, DRAG_FIELD, v, c);
        field_mouse(v, c, s->x, s->y, q->clicks, shift);
        if (picker_fits(control_type(c)) && q->clicks == 1)
            popup_open(v, c, false);
    }
}

/**
 * Press an enabled control, or start a drag or a selection where there is none.
 * @param s (Spot*)
 * @param q (Pointer*)
 * @param c (Element*) the control or NULL
 * @param t (ControlType) what c was before the press moved the focus
 * @param part (int) as control_part gives it
 * @param shift (bool)
 * @param meta (bool)
 * @return (void)
 */
static void press_target(Spot* s, Pointer* q, Element* c, ControlType t, int part, bool shift,
                         bool meta) {
    View* v    = s->v;
    int clicks = q->clicks;
    Element* src;
    if (t == CTL_SELECT) {
        if (!select_is_list(c))
            popup_open(v, c, false);
        else if (list_mouse(v, c, s->x, s->y, true, shift, meta))
            start(q, DRAG_LIST, v, c);
    } else if (control_is_text(t))
        press_field(v, q, c, s, part, shift);
    else if (t == CTL_RANGE) {
        start(q, DRAG_RANGE, v, c);
        range_drag(v, c, s->x, s->y, true);
    } else if (!c && !shift && clicks == 1 && draggable_at(v, s->el, &src))
        start(q, DRAG_DATA_MAYBE, v, src);
    else if (t == CTL_NONE) {
        q->drag_unit = UNIT_CHAR;
        if (sel_mouse(v, s, clicks, shift) && live(v))
            start(q, DRAG_SELECT, v, NULL);
    }
}

/**
 * What pressing the main button does when no listener objected.
 * @param top (Page*)
 * @param s (Spot*)
 * @param shift (bool)
 * @param meta (bool)
 * @return (void)
 */
static void press_default(Page* top, Spot* s, bool shift, bool meta) {
    Pointer* q = pointer_of(top);
    View* v    = s->v;
    Element *e = s->el, *c = pressed_control(e);
    ControlType t = c ? control_type(c) : CTL_NONE;
    bool text     = control_is_text(t);
    if (resize_corner(v, e, s->x, s->y)) {
        Box* b = box_of(&e->n);
        start(q, DRAG_RESIZE, v, e);
        q->drag_x = b->w;
        q->drag_y = b->h;
        return;
    }
    q->was_in_sel  = !shift && q->clicks == 1 && !text && sel_contains(v, s->x, s->y);
    Element* f     = focus_around(v, &e->n);
    Element* label = label_around(e, f);
    int part       = text && s->hit.box ? control_part(c, s->hit.x, s->hit.y) : 0;
    keep(e);
    keep(c);
    if (!(label && v->focus && label_control(label) == v->focus))
        focus_set(v, f, FOCUS_MOUSE);
    if (in_view(v, e))
        ui_of(v)->nav_from = &e->n;
    if (in_view(v, e) && (!c || in_view(v, c))) {
        view_update(v);
        if (!c || !sel_is_disabled(c))
            press_target(s, q, c, t, part, shift, meta);
    }
    drop(e);
    drop(c);
}

/**
 * Tell whether a point is on the selected text of a control.
 * @param v (View*)
 * @param c (Element*)
 * @param s (const Spot*)
 * @return (bool)
 */
static bool on_selected(View* v, Element* c, const Spot* s) {
    u32 off, from, to;
    control_range(c, &from, &to, NULL);
    return layout_control_caret_from_point(v->l, c, s->x + v->sx, s->y + v->sy, &off) &&
           off >= from && off <= to && from < to;
}

/**
 * Note the picture and the video under the mouse for the menu.
 * @param v (View*)
 * @param e (Element*)
 * @param q (const Pointer*)
 * @param ci (ContextInfo*)
 * @return (void)
 */
static void context_media(View* v, Element* e, const Pointer* q, ContextInfo* ci) {
    AvInfo av;
    if (el_is(&e->n, T_img))
        ci->image = page_image_src(v->p, e);
    if (!link_opens(v, ci->image))
        ci->image = S("");
    if (q->player && web_av_info(q->player, &av) && av.may_pip)
        ci->video = q->player;
}

/**
 * Find the innermost table that a node is in: an element, or what a script made of others.
 * @param n (Node*)
 * @return (Element*) or NULL
 */
static Element* table_around(Node* n) {
    static const char* const roles[] = {"table", "grid", "treegrid"};
    for (; n; n = flat_parent(n)) {
        const Str role = is_el(n) ? el_get((Element*)n, A_role) : S("");
        bool is        = el_is(n, T_table) && !str_eq(role, S("presentation"));
        for (size_t i = 0; i < ARRAY_LEN(roles); i++)
            is = is || str_ieq(role, str_c(roles[i]));
        if (is)
            return (Element*)n;
    }
    return NULL;
}

/**
 * Return the table that the last context menu of a tab was opened on.
 * @param top (Page*)
 * @return (Element*) or NULL when there was none, or it has gone
 */
Element* page_context_table(Page* top) { return pointer_of(top)->table; }

/**
 * Fire contextmenu, select the word under the mouse and have the host open its menu.
 * @param top (Page*)
 * @param s (Spot*)
 * @param m (MouseInfo*)
 * @return (void)
 */
static void context_menu(Page* top, Spot* s, MouseInfo* m) {
    View* v    = s->v;
    Element *e = s->el, *c = pressed_control(e);
    if (!mouse_event(v, e, "contextmenu", m) || !in_view(v, e) || top->dead)
        return;
    ControlType t = c && in_view(v, c) ? control_type(c) : CTL_NONE;
    view_update(v);
    if (control_is_text(t)) {
        if (v->focus == c && !on_selected(v, c, s))
            field_mouse(v, c, s->x, s->y, 2, false);
    } else if (!sel_contains(v, s->x, s->y)) {
        Hit h = hit_test(v->l, s->x + v->sx, s->y + v->sy);
        if (h.box && h.box->kind == BOX_TEXT && !link_around(&e->n))
            sel_mouse(v, s, 2, false);
        else if (v->anchor.node && !editing_host(v->anchor.node))
            sel_set(v, v->caret, v->caret);
    }
    if (!in_view(v, e) || top->dead || !top->h.context_menu || pointer_of(top)->lock)
        return;
    Arena a = {0};
    Buf sel = {0}, wrong = {0};
    Element* l     = link_around(&e->n);
    ContextInfo ci = {.x         = pointer_of(top)->x * top->zoom,
                      .y         = pointer_of(top)->y * top->zoom,
                      .link      = l ? link_url(v, l, &a) : S(""),
                      .image     = S(""),
                      .selection = S("")};
    context_media(v, e, pointer_of(top), &ci);
    if (!link_opens(v, ci.link))
        ci.link = S("");
    if (control_is_text(t))
        buf_puts(&sel, field_selected(c));
    else
        sel_text(v, &sel);
    ci.selection = buf_str(&sel);
    if (spell_select(v, &wrong))
        ci.selection = ci.misspelled = buf_str(&wrong);
    ci.table    = (pointer_of(top)->table = table_around(&e->n)) != NULL;
    ci.editable = control_is_text(t) ? control_mutable(c) : editing_host(&e->n) != NULL;
    top->h.context_menu(top->h.ud, &ci);
    buf_free(&sel);
    buf_free(&wrong);
    arena_free(&a);
}

static const u8 button_bit[5] = {1, 4, 2, 8, 16};

/**
 * Count the clicks of a press and note when and where it is; the host's own count wins.
 * @param q (Pointer*)
 * @param b (int)
 * @param detail (int) count of the host, or 0
 * @return (void)
 */
static void count_clicks(Pointer* q, int b, int detail) {
    f64 now     = now_ms();
    bool repeat = q->down_button == b && now - q->down_t < 500 && fabsf(q->x - q->down_x) <= 4 &&
                  fabsf(q->y - q->down_y) <= 4;
    if (detail > 0)
        q->clicks = MIN(detail, 1000);
    else
        q->clicks = repeat ? q->clicks + 1 : 1;
    q->down_t = now;
    q->down_x = q->x;
    q->down_y = q->y;
}

/**
 * Do what follows mousedown: the default action, the focus and the context menu.
 * @param top (Page*)
 * @param v (View*) the view that got the event
 * @param m (MouseInfo*)
 * @param host (const MouseInfo*)
 * @param ok (bool) no listener objected
 * @return (void)
 */
static void after_mousedown(Page* top, View* v, MouseInfo* m, const MouseInfo* host, bool ok) {
    if (top->dead || !live(v))
        return;
    Pointer* q = pointer_of(top);
    int b      = m->button;
    Spot s     = target_spot(top);
    if (s.v != v || !in_view(v, s.el))
        return;
    bool menu = b == 2 || (b == 0 && host->ctrl);
    if (b == 0 && !menu && !(s.hit.scrollbar && on_scrollbar(top, &s)) && ok)
        press_default(top, &s, host->shift, host->meta);
    else if (ok && b)
        focus_set(v, focus_around(v, &s.el->n), FOCUS_MOUSE);
    if (menu && !top->dead && in_view(v, s.el)) {
        q->down_el = b == 2 ? q->down_el : NULL;
        context_menu(top, &s, m);
    }
}

/**
 * Handle a button going down: hover, events, focus, and the default action.
 * @param top (Page*)
 * @param host (const MouseInfo*)
 * @return (void)
 */
static void press(Page* top, const MouseInfo* host) {
    Pointer* q = pointer_of(top);
    int b      = CLAMP(host->button, 0, 4);
    bool chord = q->buttons != 0;
    if (q->drag == DRAG_DATA || popup_mouse(top, host, 1) || top->dead)
        return;
    q->keyboard = false;
    count_clicks(q, b, host->detail);
    q->drag_moved = false;
    q->repeat     = 0;
    if (!chord)
        q->no_mouse = false;
    pointer_moved(top, false);
    if (top->dead)
        return;
    Spot s = target_spot(top);
    if (away_press(top, chord, &s))
        return;
    q->buttons |= button_bit[b];
    q->down_button = b;
    s              = target_spot(top);
    if (!live(s.v) || !s.el)
        return;
    View* v = s.v;
    view_activated(v);
    if (b == 0 && !chord && !host->ctrl && media_ui_press(top, &s))
        return;
    if (!chord)
        q->down_v = v;
    q->down_el = s.el;
    if (b == 0) {
        q->active_v = v;
        state_chain(&ui_of(v)->pressed, dead_control(s.el) ? NULL : s.el, EL_ACTIVE);
    }
    MouseInfo m = mouse_for(v, &q->last, s.x, s.y);
    m.button    = b;
    m.buttons   = q->buttons;
    m.detail    = q->clicks;
    Element* e  = keep(s.el);
    bool ok     = mouse_event(v, e, chord ? "pointermove" : "pointerdown", &m);
    if (!chord && !ok)
        q->no_mouse = true;
    if (control_hooks.light_dismiss && live(v) && !chord)
        control_hooks.light_dismiss(v->p, e->n.in_document ? &e->n : NULL, &m, true);
    ok = !q->no_mouse;
    if (ok && in_view(v, e))
        ok = mouse_event(v, e, "mousedown", &m);
    after_mousedown(top, v, &m, host, ok);
    drop(e);
}

/**
 * Return the nearest common ancestor of two pinned elements, the target of a click, or NULL.
 * @param a (Element*)
 * @param b (Element*)
 * @return (Element*)
 */
static Element* common(Element* a, Element* b) {
    Els x = {0}, y = {0};
    chain_of(a, &x);
    chain_of(b, &y);
    Element* c = NULL;
    for (size_t i = x.n, k = y.n; i && k && x.p[i - 1] == y.p[k - 1]; i--, k--)
        c = x.p[i - 1];
    chain_free(&x);
    chain_free(&y);
    return c;
}

/**
 * Forget what the button went down on, after a menu has taken its release.
 * @param q (Pointer*)
 * @return (void)
 */
static void forget_press(Pointer* q) {
    if (live(q->active_v))
        state_chain(&ui_of(q->active_v)->pressed, NULL, EL_ACTIVE);
    q->drag   = DRAG_NONE;
    q->down_v = q->active_v = NULL;
    q->down_el              = NULL;
}

/**
 * Find where a button goes up; while a drag goes on, the target is still that of the drag.
 * @param top (Page*)
 * @param b (int)
 * @return (Spot) empty when the page is gone
 */
static Spot release_spot(Page* top, int b) {
    Pointer* q = pointer_of(top);
    q->buttons |= button_bit[b];
    capture_settle(top);
    Spot s = top->dead ? (Spot){0} : target_spot(top);
    q->buttons &= ~button_bit[b];
    return s;
}

/**
 * Do what the end of a drag means for the control or the selection it began on.
 * @param top (Page*)
 * @param v (View*)
 * @param e (Element*) under the pointer now
 * @param drag (DragKind)
 * @param dv (View*)
 * @param de (Element*)
 * @return (void)
 */
static void finish_drag(Page* top, View* v, Element* e, DragKind drag, View* dv, Element* de) {
    if (!live(dv))
        return;
    if (drag == DRAG_LIST && in_view(dv, de))
        list_done(dv, de);
    if (drag == DRAG_RANGE && in_view(dv, de))
        field_commit(dv, de);
    if (drag == DRAG_DATA_MAYBE && pointer_of(top)->was_in_sel && in_view(v, e) && dv == v) {
        Spot at = target_spot(top);
        if (at.v == v && at.el)
            sel_mouse(v, &at, 1, false);
    }
}

/**
 * Send click, dblclick or auxclick; a middle click on a link follows it.
 * @param v (View*)
 * @param c (Element*) what both the press and the release were on
 * @param b (int)
 * @param m (MouseInfo*)
 * @return (void)
 */
static void send_click(View* v, Element* c, int b, MouseInfo* m) {
    if (b == 0 && v->kind == DOC_PDF && pdf_view_click(v, c))
        return;
    keep(c);
    if (b == 0) {
        view_web(v);
        login_click(v, c);
        const bool ok = mouse_event(v, c, "click", m);
        if (ok && in_view(v, c))
            media_ui_click(c, m->detail);
        if (m->detail % 2 == 0 && in_view(v, c))
            mouse_event(v, c, "dblclick", m);
    } else if (mouse_event(v, c, "auxclick", m) && b == 1 && in_view(v, c)) {
        Element* l = link_around(&c->n);
        if (l)
            page_activate(v->p, l, m);
    }
    drop(c);
}

/**
 * Send the events of a button that goes up over an element, end the drag and click.
 * @param top (Page*)
 * @param s (const Spot*)
 * @param b (int)
 * @param drag (DragKind) the drag that the release ends
 * @return (void)
 */
static void release_over(Page* top, const Spot* s, int b, DragKind drag) {
    Pointer* q = pointer_of(top);
    View *v = s->v, *dv = q->drag_v;
    Element *e = keep(s->el), *down = q->down_button == b ? keep(q->down_el) : NULL;
    Element* de = q->drag_el;
    MouseInfo m = mouse_for(v, &q->last, s->x, s->y);
    m.button    = b;
    m.buttons   = q->buttons;
    m.detail    = q->clicks;
    mouse_event(v, e, q->buttons ? "pointermove" : "pointerup", &m);
    if (control_hooks.light_dismiss && live(v) && !q->buttons)
        control_hooks.light_dismiss(v->p, in_view(v, e) ? &e->n : NULL, &m, false);
    if (!q->no_mouse && in_view(v, e))
        mouse_event(v, e, "mouseup", &m);
    if (b == 0)
        finish_drag(top, v, e, drag, dv, de);
    q->capture_next = NULL;
    if (!top->dead)
        capture_settle(top);
    if (!top->dead && in_view(v, down) && in_view(v, e) && !(b == 0 && drag == DRAG_RESIZE)) {
        Element* c = common(down, e);
        if (c && !dead_control(c)) {
            q->last.button = b;
            send_click(v, c, b, &m);
        }
    }
    drop(e);
    drop(down);
}

/**
 * Handle a button going up: events, end of the drag, and the click.
 * @param top (Page*)
 * @param host (const MouseInfo*)
 * @return (void)
 */
static void release(Page* top, const MouseInfo* host) {
    Pointer* q = pointer_of(top);
    int b      = CLAMP(host->button, 0, 4);
    bool had   = q->buttons & button_bit[b];
    q->buttons &= ~button_bit[b];
    q->repeat  = 0;
    bool eaten = popup_mouse(top, host, 2);
    if (top->dead || (!had && away_release(top)) || !had)
        return;
    if (eaten) {
        forget_press(q);
        return;
    }
    DragKind drag = q->drag;
    if (b == 0 && drag == DRAG_DATA) {
        drag_data_end(top, host, true);
        q->down_v   = NULL;
        q->no_mouse = false;
        if (!top->dead)
            pointer_moved(top, false);
        return;
    }
    if (b == 0) {
        q->drag = DRAG_NONE;
        if (live(q->active_v))
            state_chain(&ui_of(q->active_v)->pressed, NULL, EL_ACTIVE);
        q->active_v = NULL;
    }
    if (b == 0 && drag == DRAG_PLAYER)
        return;
    Spot s = release_spot(top, b);
    if (top->dead || !live(s.v) || !s.el)
        return;
    if (b != 0 || drag != DRAG_SCROLLBAR)
        release_over(top, &s, b, drag);
    else if (live(q->drag_v) && (!q->drag_el || in_view(q->drag_v, q->drag_el)))
        snap_settle(q->drag_v, q->drag_el, 0, 0);
    if (top->dead || q->buttons)
        return;
    q->down_v   = NULL;
    q->down_el  = NULL;
    q->no_mouse = false;
    pointer_moved(top, false);
}

/**
 * Handle a mouse button going down or up.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @param down (bool)
 * @return (void)
 */
void page_mouse_button(Page* p, const MouseInfo* m, bool down) {
    if (p && !p->dead && p->far) {
        if (down)
            view_keep_site(p->v, false);
        far_mouse(p, down ? FAR_DOWN : FAR_UP, m);
        return;
    }
    if (!p || p->dead || is_inner(p))
        return;
    engine_enter(p->b);
    page_stir(p);
    place(p, m);
    if (down)
        press(p, m);
    else
        release(p, m);
    engine_leave(p->b);
}

/**
 * Click e as the keyboard would: a trusted event with all its default effects.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
void click_on(View* v, Element* e) {
    if (!in_view(v, e) || sel_is_disabled(e) || (v->kind == DOC_PDF && pdf_view_click(v, e)))
        return;
    Web* w = view_web(v);
    if (!w)
        return;
    keep(e);
    Box* b      = box_of(&e->n);
    Rect r      = b ? box_page_rect(b, true) : (Rect){0};
    KeyInfo* k  = &pointer_of(v->p)->key;
    MouseInfo m = {.x     = r.x - v->sx + r.w / 2,
                   .y     = r.y - v->sy + r.h / 2,
                   .ctrl  = k->ctrl,
                   .shift = k->shift,
                   .alt   = k->alt,
                   .meta  = k->meta};
    m.page_x    = m.x + v->sx;
    m.page_y    = m.y + v->sy;
    web_dispatch_mouse(w, &e->n, S("click"), &m);
    drop(e);
}

/**
 * Tell whether the user may scroll a box along an axis: 0 horizontal, 1 vertical.
 * @param v (View*)
 * @param b (const Box*)
 * @param axis (int)
 * @return (bool)
 */
static bool user_axis(View* v, const Box* b, int axis) {
    const ComputedStyle* cs = b->cs;
    if (b->kind != BOX_VIEWPORT) {
        u8 o = axis ? cs->overflow_y : cs->overflow_x;
        return o == OVF_AUTO || o == OVF_SCROLL;
    }
    Element *r = doc_element(v->doc), *y = doc_body(v->doc);
    cs = r ? r->style : NULL;
    if (cs && cs->overflow_x == OVF_VISIBLE && cs->overflow_y == OVF_VISIBLE && y && y->style)
        cs = y->style;
    if (v->p->frame_el && str_ieq(el_get(v->p->frame_el, ATOM("scrolling")), S("no")))
        return false;
    u8 o = !cs ? OVF_AUTO : axis ? cs->overflow_y : cs->overflow_x;
    return o != OVF_HIDDEN && o != OVF_CLIP;
}

/**
 * Scroll e, or the document for NULL, by a distance; false when it could not move at all.
 * @param v (View*)
 * @param e (Element*)
 * @param dx (f32)
 * @param dy (f32)
 * @param smooth (bool)
 * @return (bool)
 */
bool scroll_box(View* v, Element* e, f32 dx, f32 dy, bool smooth) {
    if (!live(v))
        return false;
    view_update(v);
    Box* b = e ? box_of(&e->n) : layout_root(v->l);
    if (!b || !box_is_scroller(b))
        return false;
    bool go = smooth && v->smooth.on && v->smooth.el == e;
    f32 x0 = go ? v->smooth.x1 : b->scroll_x, y0 = go ? v->smooth.y1 : b->scroll_y, mx, my;
    box_scroll_range(b, &mx, &my);
    bool rtl = b->cs->direction == 1;
    if (!user_axis(v, b, 0))
        dx = 0;
    if (!user_axis(v, b, 1))
        dy = 0;
    f32 x = CLAMP(x0 + dx, b->scroll_x < 0 || (rtl && dx < 0) ? -mx : 0, b->scroll_x < 0 ? 0 : mx),
        y = CLAMP(y0 + dy, 0, my);
    if (x == x0 && y == y0)
        return false;
    scrolled_by(v, e, x - b->scroll_x, y - b->scroll_y);
    if (smooth)
        scroll_snapped(v, e, x, y, true, (dx > 0) - (dx < 0), (dy > 0) - (dy < 0));
    else
        scroll_free(v, e, x, y, false);
    if (!smooth && x0 == b->scroll_x && y0 == b->scroll_y)
        return false;
    show_bar(v, e);
    pointer_of(v->p)->moved = true;
    return true;
}

/**
 * The scroller around n that takes this; *stop: one that keeps the scroll chain from going on.
 * @param v (View*)
 * @param n (Node*)
 * @param dx (f32)
 * @param dy (f32)
 * @param smooth (bool)
 * @param rv (View**)
 * @param re (Element**)
 * @return (bool)
 */
static bool scroll_chain(View* v, Node* n, f32 dx, f32 dy, bool smooth, View** rv, Element** re) {
    for (int depth = 0; live(v) && depth <= MAX_FRAME_DEPTH; depth++) {
        view_update(v);
        Box* b = NULL;
        for (; n && !b; n = flat_up(n))
            b = box_of(n);
        while (b && b->kind != BOX_VIEWPORT) {
            Element* e = b->pseudo ? NULL : as_el(b->node);
            if (e && box_is_scroller(b) && !b->is_replaced) {
                *rv = v;
                *re = e;
                if (scroll_box(v, e, dx, dy, smooth))
                    return true;
                f32 mx, my;
                box_scroll_range(b, &mx, &my);
                bool over =
                    (dy ? b->cs->overscroll_y : b->cs->overscroll_x) != 0 && (dy ? my : mx) > 0;
                if (over && user_axis(v, b, dy != 0))
                    return false;
            }
            b = b->cs && b->cs->position == POS_FIXED && b->cb && b->cb->kind == BOX_VIEWPORT
                    ? NULL
                    : b->parent;
        }
        *rv = v;
        *re = NULL;
        if (scroll_box(v, NULL, dx, dy, smooth))
            return true;
        const Element* r = doc_element(v->doc);
        if (r && r->style &&
            (dy ? ((ComputedStyle*)r->style)->overscroll_y
                : ((ComputedStyle*)r->style)->overscroll_x))
            return false;
        if (!is_inner(v->p) || !v->p->frame_el)
            return false;
        n = &v->p->frame_el->n;
        v = v->p->parent->v;
    }
    return false;
}

/**
 * Scroll the nearest box around n that can move, going up through frames.
 * @param v (View*)
 * @param n (Node*)
 * @param dx (f32)
 * @param dy (f32)
 * @param smooth (bool)
 * @return (bool)
 */
bool scroll_from(View* v, Node* n, f32 dx, f32 dy, bool smooth) {
    View* rv;
    Element* re;
    return scroll_chain(v, n, dx, dy, smooth, &rv, &re);
}

/**
 * Scroll the nearest box around n smoothly to its top or bottom.
 * @param v (View*)
 * @param n (Node*)
 * @param end (bool)
 * @return (bool)
 */
bool scroll_edge(View* v, Node* n, bool end) {
    return scroll_from(v, n, 0, end ? 1e7f : -1e7f, true);
}

/**
 * Let what the wheel turns snap once it has been still for a while.
 * @param q (Pointer*)
 * @param dx (f32) how far it was turned now
 * @param dy (f32)
 * @return (void)
 */
static void snap_soon(Pointer* q, f32 dx, f32 dy) {
    if (!live(q->wheel_v) || !snap_wanted(q->wheel_v, q->wheel_el))
        return;
    q->snap_x = (q->snap_t ? q->snap_x : 0) + dx;
    q->snap_y = (q->snap_t ? q->snap_y : 0) + dy;
    q->snap_t = q->wheel_t + SNAP_MS;
}

/**
 * Return how far the wheel was turned in CSS pixels.
 * @param p (const Page*)
 * @param by (f32) points
 * @return (f32)
 */
static f32 turned_by(const Page* p, f32 by) { return isfinite(by) ? by / p->zoom : 0; }

/**
 * Handle a wheel event: a popup, the listeners, then scrolling, latched to one box.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @return (bool) false when a listener or a popup has kept it for itself
 */
bool page_wheel(Page* p, const MouseInfo* m) {
    if (!p || p->dead || is_inner(p))
        return false;
    page_scrolled_by_user(p);
    if (p->far) {
        far_mouse(p, FAR_WHEEL, m);
        return true;
    }
    bool ok = false;
    engine_enter(p->b);
    page_stir(p);
    Pointer* q = pointer_of(p);
    place(p, m);
    const f32 dx = turned_by(p, m->wheel_x), dy = turned_by(p, m->wheel_y);
    if ((dx || dy) && !popup_wheel(p, dy)) {
        Spot s = q->lock ? pointer_lock_spot(q) : spot_at(p, q->x, q->y);
        if (away_mouse(p, &s, true)) {
            engine_leave(p->b);
            return true;
        }
        MouseInfo e = mouse_for(s.v, &q->last, s.x, s.y);
        e.wheel_x   = dx;
        e.wheel_y   = dy;
        e.buttons   = q->buttons;
        e.button    = 0;
        e.detail    = 0;
        keep(s.el);
        ok      = !s.el || mouse_event(s.v, s.el, "wheel", &e);
        f64 now = now_ms();
        if (ok && !m->ctrl && !p->dead && in_view(s.v, s.el)) {
            bool latched = now - q->wheel_t < LATCH_MS && live(q->wheel_v) &&
                           (!q->wheel_el || in_view(q->wheel_v, q->wheel_el)) &&
                           q->wheel_x == (fabsf(dx) > fabsf(dy));
            if (latched)
                scroll_box(q->wheel_v, q->wheel_el, dx, dy, false);
            else {
                View* rv    = NULL;
                Element* re = NULL;
                if (scroll_chain(s.v, &s.el->n, dx, dy, false, &rv, &re)) {
                    q->wheel_v  = rv;
                    q->wheel_el = re;
                    q->wheel_x  = fabsf(dx) > fabsf(dy);
                } else {
                    q->wheel_v = NULL;
                    away_chain(p, dx, dy);
                }
            }
            q->wheel_t = now;
            if (!latched)
                q->snap_t = 0;
            snap_soon(q, dx, dy);
        }
        drop(s.el);
    }
    engine_leave(p->b);
    return ok;
}

/**
 * Scrolls everything around so that r can be seen.
 * @param v (View*)
 * @param e (Element*)
 * @param r (Rect)
 * @return (void)
 */
void reveal_rect(View* v, Element* e, Rect r) {
    f32 w, h;
    view_update(v);
    for (Box* b = e ? box_of(&e->n) : NULL; b && b->kind != BOX_VIEWPORT; b = b->parent) {
        if (!box_is_scroller(b) || !is_el(b->node) || b->pseudo)
            continue;
        Rect o = box_page_rect(b, true), p = box_padding_rect(b);
        f32 x0 = o.x + p.x, y0 = o.y + p.y,
            dx = r.x < x0               ? r.x - x0
                 : r.x + r.w > x0 + p.w ? r.x + r.w - x0 - p.w
                                        : 0,
            dy = r.y < y0               ? r.y - y0
                 : r.y + r.h > y0 + p.h ? r.y + r.h - y0 - p.h
                                        : 0;
        if (!dx && !dy)
            continue;
        f32 sx = b->scroll_x, sy = b->scroll_y;
        Node* n = b->node;
        page_scroll_element(v->p, (Element*)n, sx + dx, sy + dy, false);
        if (!(b = box_of(n)))
            return;
        r.x -= b->scroll_x - sx;
        r.y -= b->scroll_y - sy;
    }
    page_view_size(v->p, &w, &h);
    f32 dx = r.x < v->sx             ? r.x - v->sx - 10
             : r.x + r.w > v->sx + w ? r.x + r.w - v->sx - w + 10
                                     : 0,
        dy = r.y < v->sy             ? r.y - v->sy - 10
             : r.y + r.h > v->sy + h ? r.y + r.h - v->sy - h + 10
                                     : 0;
    if (dx || dy)
        page_scroll_to(v->p, v->sx + dx, v->sy + dy, false);
}
