#include "input.h"
#include "far.h"

#define BLINK_MS 530.0
#define BAR_SHOW 900.0
#define BAR_FADE 250.0

/**
 * Return the pointer and keyboard state of the tab of p, created on first use.
 * @param p (Page*)
 * @return (Pointer*)
 */
Pointer* pointer_of(Page* p) {
    Page* t = root_of(p);
    if (!t->ptr) {
        t->ptr           = xcalloc(1, sizeof *t->ptr);
        t->ptr->cursor   = -1;
        t->ptr->clicks   = 1;
        t->ptr->keyboard = true;
    }
    return t->ptr;
}

/**
 * Store where the content of a frame is in its parent and its scale; false for a tab.
 * @param v (View*)
 * @param r (Rect*)
 * @param k (f32*)
 * @return (bool)
 */
bool frame_place(View* v, Rect* r, f32* k) {
    Page* p = v->p;
    if (!is_inner(p) || !p->frame_el || !live(p->parent->v))
        return false;
    Box* b = box_of(&p->frame_el->n);
    if (!b)
        return false;
    Rect o = box_page_rect(b, true), c = box_content_rect(b);
    *k = b->w > 0 && o.w > 0 ? o.w / b->w : 1;
    *r = (Rect){o.x - p->parent->v->sx + c.x * *k, o.y - p->parent->v->sy + c.y * *k, c.w * *k,
                c.h * *k};
    return true;
}

/**
 * Convert client coordinates of the tab to those of v.
 * @param v (View*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
void view_client(View* v, f32* x, f32* y) {
    Rect r;
    f32 k;
    if (!frame_place(v, &r, &k))
        return;
    view_client(v->p->parent->v, x, y);
    *x = (*x - r.x) / k;
    *y = (*y - r.y) / k;
}

/**
 * Convert a rectangle from page pixels of v to client pixels of the tab.
 * @param v (View*)
 * @param r (Rect*)
 * @return (void)
 */
void rect_to_top(View* v, Rect* r) {
    Rect f;
    f32 k;
    r->x -= v->sx;
    r->y -= v->sy;
    for (; frame_place(v, &f, &k); v = v->p->parent->v)
        *r = (Rect){f.x + r->x * k, f.y + r->y * k, r->w * k, r->h * k};
}

/**
 * Set a state bit on e and its ancestors and clear it on all others that were in *cur.
 * @param cur (Els*)
 * @param e (Element*)
 * @param bit (u32)
 * @return (void)
 */
void state_chain(Els* cur, Element* e, u32 bit) {
    Els now = {0};
    for (Node* n = e ? &e->n : NULL; n; n = flat_up(n))
        if (is_el(n))
            vec_push(&now, (Element*)n);
    size_t i = cur->n, k = now.n;
    while (i && k && cur->p[i - 1] == now.p[k - 1]) {
        i--;
        k--;
    }
    Els old = *cur;
    *cur    = now;
    for (size_t j = 0; j < i; j++)
        if (old.p[j]->n.doc == (e ? e->n.doc : old.p[j]->n.doc))
            el_set_state(old.p[j], bit, false);
    for (size_t j = 0; j < k; j++)
        el_set_state(now.p[j], bit, true);
    vec_free(&old);
}

/**
 * Clear a state bit on the elements of a list that left the document, and unlist them.
 * @param l (Els*)
 * @param bit (u32)
 * @return (void)
 */
static void state_gone(Els* l, u32 bit) {
    for (size_t i = l->n; i-- > 0;)
        if (!l->p[i]->n.in_document) {
            l->p[i]->state &= ~bit;
            vec_remove(l, i);
        }
}

/**
 * Remove every mention of e from a list.
 * @param l (Els*)
 * @param e (const Element*)
 * @return (void)
 */
static void el_out(Els* l, const Element* e) {
    for (size_t i = l->n; i-- > 0;)
        if (l->p[i] == e)
            vec_remove(l, i);
}

/**
 * Calls f for every element pointer of the tab's pointer state that is in this document.
 * @param v (View*)
 * @param gone (bool (*)(const Element*, const void*))
 * @param ud (const void*)
 * @return (void)
 */
static void each_ref(View* v, bool (*gone)(const Element*, const void*), const void* ud) {
    Pointer* q = root_of(v->p)->ptr;
    if (!q)
        return;
    Element** refs[] = {&q->down_el, &q->active,       &q->drag_el,    &q->data_over,
                        &q->capture, &q->capture_next, &q->key_active, &q->wheel_el,
                        &q->bar_el,  &q->player,       &q->table};
    if (q->lock && q->lock->n.doc == v->doc && gone(q->lock, ud))
        pointer_lock_gone(root_of(v->p));
    for (size_t i = 0; i < ARRAY_LEN(refs); i++)
        if (*refs[i] && (*refs[i])->n.doc == v->doc && gone(*refs[i], ud)) {
            if (refs[i] == &q->drag_el)
                q->drag = DRAG_NONE;
            if (refs[i] == &q->bar_el)
                q->bar_v = NULL;
            if (refs[i] == &q->capture)
                q->capture_v = NULL;
            if (refs[i] == &q->wheel_el) {
                q->wheel_v = NULL;
                q->snap_t  = 0;
            }
            *refs[i] = NULL;
        }
}

/**
 * Match elements that are no longer in a document.
 * @param e (const Element*)
 * @param ud (const void*)
 * @return (bool)
 */
static bool is_out(const Element* e, const void* ud) {
    UNUSED(ud);
    return !e->n.in_document;
}

/**
 * Match the one element ud points to.
 * @param e (const Element*)
 * @param ud (const void*)
 * @return (bool)
 */
static bool is_this(const Element* e, const void* ud) { return &e->n == ud; }

/**
 * Match every element.
 * @param e (const Element*)
 * @param ud (const void*)
 * @return (bool)
 */
static bool is_any(const Element* e, const void* ud) {
    UNUSED(e);
    UNUSED(ud);
    return true;
}

/**
 * DOM observer: keep the selection right around an inserted node.
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void on_inserted(void* ud, Node* n) {
    View* v = ud;
    if (n->doc != v->doc || v->dead || !n->parent)
        return;
    if (v->anchor.node)
        sel_moved_node(v, n, n->parent, n->prev, true);
}

/**
 * DOM observer: forget what points into a removed subtree and mend the selection.
 * @param ud (void*)
 * @param n (Node*)
 * @param parent (Node*)
 * @param prev (Node*)
 * @param next (Node*)
 * @return (void)
 */
static void on_removed(void* ud, Node* n, Node* parent, Node* prev, Node* next) {
    View* v = ud;
    Ui* u   = ui_of(v);
    UNUSED(next);
    if (parent->doc != v->doc || v->dead)
        return;
    if (v->anchor.node)
        sel_moved_node(v, n, parent, prev, false);
    if (!parent->in_document || !is_el(n))
        return;
    if (v->doc->moving) {
        pointer_of(v->p)->moved = true;
        return;
    }
    each_ref(v, is_out, NULL);
    if (v->focus && !v->focus->n.in_document)
        u->nav_from = parent;
    if (u->nav_from && !u->nav_from->in_document)
        u->nav_from = parent;
    for (size_t i = u->modals.n; i-- > 0;)
        if (!u->modals.p[i]->n.in_document)
            vec_remove(&u->modals, i);
    if (u->hovered.n)
        state_gone(&u->hovered, EL_HOVER);
    if (u->pressed.n)
        state_gone(&u->pressed, EL_ACTIVE);
    if (u->hover_ctl && !u->hover_ctl->n.in_document)
        u->hover_ctl = NULL;
    if (u->hover && !u->hover->n.in_document) {
        u->hover                = u->hovered.n ? u->hovered.p[0] : NULL;
        pointer_of(v->p)->moved = true;
    }
    popup_node_gone(root_of(v->p), NULL);
}

/**
 * DOM observer: keep the selection right in text that changed.
 * @param ud (void*)
 * @param t (Text*)
 * @param off (u32)
 * @param removed (u32)
 * @param added (u32)
 * @param old (Str)
 * @return (void)
 */
static void on_text(void* ud, Text* t, u32 off, u32 removed, u32 added, Str old) {
    View* v = ud;
    UNUSED(old);
    if (v->anchor.node && is_text(&t->n))
        sel_text_changed(v, t, off, removed, added);
}

/**
 * DOM observer: move the selection along with text that was split or joined.
 * @param ud (void*)
 * @param from (Text*)
 * @param from_off (u32)
 * @param to (Text*)
 * @param to_off (u32)
 * @return (void)
 */
static void on_moved(void* ud, Text* from, u32 from_off, Text* to, u32 to_off) {
    View* v        = ud;
    DomPoint* p[2] = {&v->anchor, &v->caret};
    for (int i = 0; i < 2; i++)
        if (p[i]->node == &from->n && p[i]->off > from_off)
            *p[i] = (DomPoint){&to->n, p[i]->off - from_off + to_off};
    ui_of(v)->spans.ok = false;
}

/**
 * DOM observer: keep the stack of modal dialogs up to date.
 * @param ud (void*)
 * @param e (Element*)
 * @param old (u32)
 * @return (void)
 */
static void on_state(void* ud, Element* e, u32 old) {
    View* v = ud;
    Ui* u   = ui_of(v);
    if (!((e->state ^ old) & EL_MODAL))
        return;
    el_out(&u->modals, e);
    if (e->state & EL_MODAL && e->n.doc == v->doc)
        vec_push(&u->modals, e);
}

/**
 * DOM observer: clear every pointer to a node that is about to be freed.
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void on_freed(void* ud, Node* n) {
    View* v    = ud;
    Ui* u      = ui_of(v);
    Page* top  = root_of(v->p);
    Pointer* q = top->ptr;
    if (v->anchor.node == n || v->caret.node == n) {
        v->anchor = v->caret = (DomPoint){0};
        u->spans.ok          = false;
    }
    if (q && (q->sel_a.node == n || q->sel_b.node == n)) {
        q->sel_a = q->sel_b = (DomPoint){0};
        if (q->drag == DRAG_SELECT)
            q->drag = DRAG_NONE;
    }
    if (u->nav_from == n)
        u->nav_from = NULL;
    if (u->find || u->kept || u->rich) {
        find_node_gone(v, n);
        person_marks_node_gone(v, n);
        rich_node_gone(v, n);
    }
    if (n->type != NODE_ELEMENT)
        return;
    Element* e = (Element*)n;
    if (u->hover == e)
        u->hover = NULL;
    if (u->hover_ctl == e)
        u->hover_ctl = NULL;
    if (e->state & EL_HOVER)
        el_out(&u->hovered, e);
    if (e->state & EL_ACTIVE)
        el_out(&u->pressed, e);
    if (u->modals.n)
        el_out(&u->modals, e);
    autofocus_drop(v, e);
    each_ref(v, is_this, n);
    popup_node_gone(top, n);
}

/**
 * Restyle and lay out a form control whose state changed.
 * @param e (Element*)
 * @return (void)
 */
static void control_changed(Element* e) {
    View* v = view_of(e->n.doc);
    if (!v || v->dead || v->updating || !e->n.in_document)
        return;
    style_state_changed(v->se, e);
    node_dirty_layout(&e->n);
    Element* s = control_type(e) == CTL_OPTION ? option_select(e) : NULL;
    if (s)
        node_dirty_layout(&s->n);
    page_mark_dirty(v->p);
}

/**
 * Create the interactive state of a document and start watching its DOM.
 * @param v (View*)
 * @return (void)
 */
void ui_new(View* v) {
    v->ui                 = xcalloc(1, sizeof *v->ui);
    control_hooks.changed = control_changed;
    doc_observe(v->doc, (DomObserver){.ud            = v,
                                      .inserted      = on_inserted,
                                      .removed       = on_removed,
                                      .text_changed  = on_text,
                                      .text_moved    = on_moved,
                                      .state_changed = on_state,
                                      .node_freed    = on_freed,
                                      .moved_out     = on_freed});
    controls_observe(v->doc);
}

/**
 * Forget every pointer of the tab's pointer state into a document, and end its popup and search.
 * @param v (View*)
 * @return (void)
 */
void ui_rest(View* v) {
    Page* top  = root_of(v->p);
    Pointer* q = top->ptr;
    each_ref(v, is_any, NULL);
    find_free(v);
    person_marks_free(v);
    if (v->ui)
        spell_free(v);
    if (q) {
        View** vs[] = {&q->down_v,    &q->active_v,       &q->drag_v,  &q->data_v, &q->data_over_v,
                       &q->capture_v, &q->capture_next_v, &q->wheel_v, &q->bar_v};
        for (size_t i = 0; i < ARRAY_LEN(vs); i++)
            if (*vs[i] == v) {
                *vs[i] = NULL;
                if (vs[i] == &q->drag_v)
                    q->drag = DRAG_NONE;
            }
        if ((q->sel_a.node && q->sel_a.node->doc == v->doc) ||
            (q->sel_b.node && q->sel_b.node->doc == v->doc))
            q->sel_a = q->sel_b = (DomPoint){0};
        popup_view_gone(top, v);
    }
}

/**
 * Free the interactive state of a document and forget every pointer into it.
 * @param v (View*)
 * @return (void)
 */
void ui_free(View* v) {
    Ui* u = v->ui;
    if (!u)
        return;
    ui_rest(v);
    if (u->rich)
        rich_free(u->rich);
    vec_free(&u->hovered);
    vec_free(&u->pressed);
    vec_free(&u->modals);
    vec_free(&u->wishes);
    vec_free(&u->spans);
    free(u);
    v->ui = NULL;
}

/**
 * Free the pointer state of a tab.
 * @param p (Page*)
 * @return (void)
 */
void ui_page_free(Page* p) {
    Pointer* q = p->ptr;
    if (!q)
        return;
    popup_free(p);
    while (q->nfingers)
        drop(q->finger[--q->nfingers].el);
    drop_own(&q->status);
    drop_own(&q->tip);
    buf_free(&q->clip_text);
    buf_free(&q->clip_html);
    buf_free(&q->typed);
    free(q);
    p->ptr = NULL;
}

/**
 * Return the first byte of the shown text that comes from DOM byte dom or a later one.
 * @param b (const Box*)
 * @param dom (u32)
 * @return (u32)
 */
u32 map_find(const Box* b, u32 dom) {
    if (!b->text_map)
        return MIN(dom, (u32)b->text.n);
    size_t lo = 0, hi = b->text.n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (b->text_map[m] < dom)
            lo = m + 1;
        else
            hi = m;
    }
    return (u32)lo;
}

/**
 * Paint hook: store the selected bytes of a text box; false when nothing is selected.
 * @param ud (void*)
 * @param b (Box*)
 * @param a (u32*)
 * @param z (u32*)
 * @return (bool)
 */
static bool ph_selection(void* ud, Box* b, u32* a, u32* z) {
    View* v = ud;
    if (!b->node || b->kind != BOX_TEXT)
        return false;
    if (is_text(b->node)) {
        if (b->anonymous || !sel_span(v, b->node, a, z))
            return false;
        *a = map_find(b, *a);
        *z = map_find(b, *z);
        return *z > *a;
    }
    if (b->node != (Node*)v->focus || !b->parent || b->parent->pseudo || !is_el(b->node) ||
        !control_is_text(control_type(v->focus)))
        return false;
    u32 s, e;
    control_quiet++;
    control_range(v->focus, &s, &e, NULL);
    control_quiet--;
    *a = (u32)MIN(utf16_to_bytes(b->text, s), b->text.n);
    *z = (u32)MIN(utf16_to_bytes(b->text, e), b->text.n);
    return *z > *a;
}

/**
 * Paint hook: return the opacity of an overlay scrollbar and whether it is hot.
 * @param ud (void*)
 * @param b (Box*)
 * @param axis (int)
 * @param hot (bool*)
 * @return (f32)
 */
static f32 ph_scrollbar(void* ud, Box* b, int axis, bool* hot) {
    View* v    = ud;
    Pointer* q = pointer_of(v->p);
    Element* e = b->kind == BOX_VIEWPORT ? NULL : as_el(b->node);
    *hot       = false;
    if (q->drag == DRAG_SCROLLBAR && q->drag_v == v && q->drag_el == e) {
        *hot = q->drag_axis == axis;
        return 1;
    }
    if (q->bar_v != v || q->bar_el != e)
        return 0;
    *hot  = q->bar_hot && q->bar_axis == axis;
    f64 t = v->p->b->paint_t - q->bar_t;
    return q->bar_hot || t < BAR_SHOW ? 1 : (f32)MAX(0, 1 - (t - BAR_SHOW) / BAR_FADE);
}

/**
 * Show the overlay scrollbar of e, or of the document for NULL, for a while.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
void show_bar(View* v, Element* e) {
    Pointer* q = pointer_of(v->p);
    if (q->bar_v != v || q->bar_el != e)
        q->bar_hot = false;
    q->bar_v  = v;
    q->bar_el = e;
    q->bar_t  = now_ms();
    page_mark_dirty(v->p);
}

/**
 * Layout hook: what opened a popover.
 * @param ud (void*)
 * @param e (Element*)
 * @return (Element*) or NULL
 */
static Element* popover_invoker(void* ud, Element* e) {
    UNUSED(ud);
    return control_hooks.invoker && e->state & EL_POPOVER_OPEN ? control_hooks.invoker(e) : NULL;
}

/**
 * Install the hooks by which layout and paint ask about controls, selection and scrollbars.
 * @param v (View*)
 * @param l (LayoutHooks*)
 * @param p (PaintHooks*)
 * @return (void)
 */
void ui_hooks(View* v, LayoutHooks* l, PaintHooks* p) {
    UNUSED(v);
    if (l) {
        l->control_text = control_text;
        l->slider       = control_slider;
        l->invoker      = popover_invoker;
    }
    if (p) {
        p->control      = control_paint;
        p->control_look = control_look;
        p->selection    = ph_selection;
        p->scrollbar    = ph_scrollbar;
        p->highlights   = highlights_of;
        p->instead      = date_paint;
    }
}

/**
 * Where text would go in, page px. false: nowhere, or something is selected and there is no caret.
 * @param v (View*)
 * @param always (bool)
 * @param r (Rect*)
 * @param cs (const ComputedStyle**)
 * @return (bool)
 */
static bool caret_at(View* v, bool always, Rect* r, const ComputedStyle** cs) {
    Element *f, *h;
    if (!layout_root(v->l) || !typing_in(v, &f, &h))
        return false;
    if (f) {
        u32 s, e;
        int dir;
        control_range(f, &s, &e, &dir);
        if (s != e && !always)
            return false;
        Box* b = box_of(&f->n);
        if (!b)
            return false;
        *cs     = b->cs;
        *r      = layout_caret_rect(v->l, &f->n, dir == 2 ? s : e);
        Rect in = box_page_rect(b, true), p = box_padding_rect(b);
        in = (Rect){in.x + p.x, in.y + p.y, p.w, p.h};
        if (r->x > in.x + in.w - 1 && r->x < in.x + in.w + 2)
            r->x = in.x + in.w - 1;
        *r = rect_intersect(*r, in);
        return !rect_empty(*r);
    }
    DomPoint a, b;
    if (!v->caret.node || !v->caret.node->in_document || (!always && sel_range(v, &a, &b)))
        return false;
    Element* e = event_element(v->caret.node);
    *cs        = e ? e->style : NULL;
    *r         = layout_caret_rect(v->l, v->caret.node, v->caret.off);
    return *cs && r->h > 0;
}

/**
 * Tell paint where the caret is, when it shows at this moment.
 * @param v (View*)
 * @param o (PaintOpts*)
 * @return (void)
 */
void ui_paint_opts(View* v, PaintOpts* o) {
    Page* top  = root_of(v->p);
    Pointer* q = pointer_of(top);
    const ComputedStyle* cs;
    if (!top->focused || !q->blink_on || focused_view(top) != v ||
        !caret_at(v, false, &o->caret, &cs))
        return;
    o->caret_on    = true;
    o->caret_color = cs->caret_auto ? cs->color : cs->caret_color;
}

/**
 * Tell whether text is selected in a page, without asking its process.
 * @param p (Page*)
 * @return (bool)
 */
bool page_text_chosen(Page* p) {
    DomPoint a, b;
    View* v;
    if (!p || p->dead)
        return false;
    p = root_of(p);
    if (p->far)
        return page_with_keys(p)->far->state.chosen;
    v = focused_view(p);
    if (live(v) && v->p->far)
        return v->p->far->state.chosen;
    if (live(v)) {
        a = v->anchor;
        b = v->caret;
    } else
        page_selection(p, &a, &b);
    return a.node && b.node && (a.node != b.node || a.off != b.off);
}

/**
 * Store the caret in view points for the input method; false when there is none.
 * @param p (Page*)
 * @param r (Rect*)
 * @return (bool)
 */
bool page_caret_rect(Page* p, Rect* r) {
    if (!p || p->dead || is_inner(p))
        return false;
    if (p->far) {
        const Far* f     = far_typing(p)->far;
        const FmState* s = &f->state;
        *r               = (Rect){far_real(s->x), far_real(s->y), far_real(s->w), far_real(s->h)};
        far_place(f, &r->x, &r->y);
        return s->writes;
    }
    View* v = focused_view(p);
    const ComputedStyle* cs;
    page_update_rendering(v->p);
    if (!live(v) || !caret_at(v, true, r, &cs))
        return false;
    rect_to_top(v, r);
    *r = (Rect){r->x * p->zoom, r->y * p->zoom, r->w * p->zoom, r->h * p->zoom};
    return true;
}

/**
 * Tell what kind of text the focused field of a page takes, for a keyboard on the screen.
 * @param p (Page*)
 * @return (PageTypes)
 */
PageTypes page_typing_kind(Page* p) {
    static const struct {
        const char* name;
        PageTypes kind;
    } kinds[] = {{"email", PAGE_TYPES_EMAIL},      {"tel", PAGE_TYPES_PHONE},
                 {"url", PAGE_TYPES_ADDRESS},      {"number", PAGE_TYPES_NUMBER},
                 {"numeric", PAGE_TYPES_NUMBER},   {"decimal", PAGE_TYPES_NUMBER},
                 {"password", PAGE_TYPES_PASSWORD}};

    if (p->far)
        return (PageTypes)far_typing(p)->far->state.types;
    Page* at         = page_with_focus(p);
    const Element* e = at ? page_focused(at) : NULL;
    if (!e || e->tag != T_input)
        return PAGE_TYPES_LINES;
    const Str type = el_get(e, A_type), mode = el_get(e, atom(S("inputmode")));
    if (str_ieq(type, S("password")))
        return PAGE_TYPES_PASSWORD;
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++)
        if (str_ieq(mode.n ? mode : type, str_c(kinds[i].name)))
            return kinds[i].kind;
    return PAGE_TYPES_TEXT;
}

/**
 * Fill a one pixel line at the bottom of r on the canvas ud.
 * @param ud (void*)
 * @param r (Rect)
 * @return (void)
 */
static void underline(void* ud, Rect r) {
    Paint p = paint_color((Color){0.4f, 0.4f, 0.4f, 1});
    canvas_fill_rect(ud, (Rect){r.x, r.y + r.h - 1, r.w, 1}, &p);
}

/**
 * Underline the text an input method is still working on.
 * @param v (View*)
 * @param c (Canvas*)
 * @return (void)
 */
static void marked_paint(View* v, Canvas* c) {
    u32 a, b;
    DomPoint s, e;
    if (v->focus && field_composition(v->focus, &a, &b)) {
        Rect x = layout_caret_rect(v->l, &v->focus->n, a),
             y = layout_caret_rect(v->l, &v->focus->n, b);
        if (fabsf(x.y - y.y) < 1)
            underline(c, (Rect){MIN(x.x, y.x), x.y, fabsf(y.x - x.x), x.h});
    } else if (rich_composition(v, &s, &e))
        range_rects(v, s, e, underline, c);
}

/**
 * Paint what lies over the page: find marks, composition, drop line, popup.
 * @param v (View*)
 * @param c (Canvas*)
 * @return (void)
 */
void ui_overlay(View* v, Canvas* c) {
    canvas_save(c);
    canvas_concat(c, (Mat){1, 0, 0, 1, -v->sx, -v->sy});
    person_marks_paint(v, c);
    find_paint(v, c);
    if (focused_view(root_of(v->p)) == v) {
        spell_paint(v, c);
        marked_paint(v, c);
    }
    drag_paint(v, c);
    canvas_restore(c);
    media_ui_overlay(v, c);
    if (!is_inner(v->p))
        popup_paint(v->p, c);
}

/**
 * Follow a new layout: check the focus, move the popup, look under the mouse again.
 * @param v (View*)
 * @return (void)
 */
void ui_frame(View* v) {
    Ui* u      = ui_of(v);
    Pointer* q = pointer_of(v->p);
    if (layout_version(v->l) == u->version)
        return;
    u->version = layout_version(v->l);
    q->moved   = true;
    focus_check(v);
    if (!live(v))
        return;
    popup_update(root_of(v->p));
}

/**
 * Scroll so that the caret of the document can be seen.
 * @param v (View*)
 * @return (void)
 */
static void reveal_caret(View* v) {
    Rect r;
    ui_of(v)->caret_scroll = false;
    if (!v->caret.node || !v->caret.node->in_document)
        return;
    r = layout_caret_rect(v->l, v->caret.node, v->caret.off);
    if (r.h > 0)
        reveal_rect(v, event_element(v->caret.node), r);
}

/**
 * Tell whether the tab has a caret that blinks.
 * @param top (Page*)
 * @return (bool)
 */
static bool wants_blink(Page* top) {
    View* v = focused_view(top);
    return top->focused && live(v) && typing_in(v, NULL, NULL);
}

/**
 * Tell whether the drag in progress scrolls when the mouse leaves its box.
 * @param q (const Pointer*)
 * @return (bool)
 */
static bool selecting(const Pointer* q) {
    return q->drag == DRAG_SELECT || q->drag == DRAG_FIELD || q->drag == DRAG_LIST ||
           q->drag == DRAG_DATA;
}

/**
 * Tell whether the caret is in the visible half of its blinking.
 * @param q (const Pointer*)
 * @param now (f64)
 * @return (bool)
 */
static bool blink(const Pointer* q, f64 now) {
    return (i64)((now - q->blink0) / BLINK_MS) % 2 == 0;
}

/**
 * Focus the autofocus element of a page of ours, which comes whole, and bring moved carets into
 * sight.
 * @param top (Page*)
 * @return (void)
 */
static void tick_views(Page* top) {
    ViewList vs = {0};
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n && !top->dead; i++) {
        View* v = vs.p[i];
        if (!live(v))
            continue;
        Ui* u           = ui_of(v);
        const bool ours = !v->web || v->internal;
        if (ours && v == top->v && !u->autofocus_done && v->stage >= ST_CONTENT) {
            u->autofocus_done = true;
            if (!v->focus && !v->target)
                page_autofocus(v->p, NULL);
        }
        if (live(v) && u->caret_scroll) {
            view_update(v);
            reveal_caret(v);
        }
    }
    vec_free(&vs);
}

/**
 * Blink the caret and fade the scrollbars out.
 * @param top (Page*)
 * @param now (f64)
 * @return (void)
 */
static void tick_paint(Page* top, f64 now) {
    Pointer* q = pointer_of(top);
    bool on    = wants_blink(top) && blink(q, now);
    if (on != q->blink_on) {
        q->blink_on = on;
        page_mark_dirty(top);
    }
    if (!q->bar_v || q->bar_hot || now - q->bar_t <= BAR_SHOW)
        return;
    page_mark_dirty(top);
    if (now - q->bar_t > BAR_SHOW + BAR_FADE) {
        q->bar_v  = NULL;
        q->bar_el = NULL;
    }
}

/**
 * Run what is due by time: autofocus, autoscroll, spin buttons, caret, scrollbars.
 * @param top (Page*)
 * @param now (f64)
 * @return (bool)
 */
bool ui_tick(Page* top, f64 now) {
    Pointer* q = pointer_of(top);
    bool did   = false;
    tick_views(top);
    if (top->dead)
        return true;
    if (selecting(q) && now >= q->scroll_next) {
        q->scroll_next = now + 16;
        did |= drag_autoscroll(top);
    }
    if (!top->dead && q->repeat && now >= q->repeat_t) {
        q->repeat_t = now + 60;
        if (!in_view(q->drag_v, q->drag_el) || !range_step(q->drag_v, q->drag_el, q->repeat, 0))
            q->repeat = 0;
        did = true;
    }
    if (q->snap_t && now >= q->snap_t) {
        q->snap_t = 0;
        if (live(q->wheel_v) && (!q->wheel_el || in_view(q->wheel_v, q->wheel_el)))
            snap_settle(q->wheel_v, q->wheel_el, q->snap_x, q->snap_y);
        did = true;
    }
    if (!top->dead && q->moved && q->inside && now >= q->fake_t) {
        q->moved  = false;
        q->fake_t = now + 50;
        if (!q->buttons)
            pointer_moved(top, false);
    }
    if (top->dead)
        return true;
    spell_tick(top, now);
    tick_paint(top, now);
    media_ui_wake(top, now);
    return did;
}

/**
 * Return when ui_tick next has something to do, or INFINITY.
 * @param top (Page*)
 * @return (f64)
 */
f64 ui_wake(Page* top) {
    Pointer* q = top->ptr;
    f64 t = INFINITY, now = now_ms();
    if (!q)
        return t;
    t = spell_wake(top);
    if (wants_blink(top))
        t = MIN(t, q->blink0 + (floor((now - q->blink0) / BLINK_MS) + 1) * BLINK_MS);
    if (q->bar_v && !q->bar_hot)
        t = MIN(t, MAX(now + 16, q->bar_t + BAR_SHOW));
    if (q->repeat)
        t = MIN(t, q->repeat_t);
    if (q->snap_t)
        t = MIN(t, q->snap_t);
    if (selecting(q))
        t = MIN(t, q->scroll_next);
    if (q->moved && q->inside && !q->buttons)
        t = MIN(t, q->fake_t);
    if (q->player && q->player_t)
        t = MIN(t, q->player_t + PLAYER_SHOW_MS);
    return t;
}
