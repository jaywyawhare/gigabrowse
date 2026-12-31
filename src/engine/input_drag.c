#include "input.h"
#include "far.h"

/**
 * Return what script may do with the data of a drag during an event: a page that something is only
 * dragged across does not learn what it is.
 * @param type (const char*) of the event
 * @return (TransferMode)
 */
static TransferMode mode_of(const char* type) {
    return !strcmp(type, "dragstart") ? TRANSFER_WRITE
           : !strcmp(type, "drop")    ? TRANSFER_READ
                                      : TRANSFER_SEALED;
}

/**
 * Dispatch a DragEvent with the shared DataTransfer; false when a listener cancelled it.
 * @param v (View*)
 * @param t (Node*)
 * @param type (const char*)
 * @param m (const MouseInfo*)
 * @param cancelable (bool)
 * @return (bool)
 */
static bool props(View* v, Node* t, const char* type, const MouseInfo* m, bool cancelable) {
    Pointer* q = pointer_of(v->p);
    Browser* b = v->b;
    if (!live(v) || !v->web || t->doc != v->doc)
        return true;
    JSContext* cx = web_context(v->web);
    JSValue o = js_object(cx), *r = js_root(b->rt, o);

    JSValue *all = q->data ? js_root(b->rt, *q->data) : NULL, *its = NULL;
    if (all && control_hooks.transfer_for)
        its = js_root(b->rt, control_hooks.transfer_for(v->p, *all, mode_of(type)));

    struct {
        const char* n;
        f64 x;
    } n[] = {{"clientX", trunc(m->x)},
             {"clientY", trunc(m->y)},
             {"screenX", trunc(m->screen_x)},
             {"screenY", trunc(m->screen_y)},
             {"button", 0},
             {"buttons", q->data_foreign ? 0 : 1}};

    for (size_t i = 0; i < ARRAY_LEN(n); i++)
        js_set(cx, o, str_c(n[i].n), js_number(n[i].x + 0));
    js_set(cx, o, S("ctrlKey"), js_bool(m->ctrl));
    js_set(cx, o, S("shiftKey"), js_bool(m->shift));
    js_set(cx, o, S("altKey"), js_bool(m->alt));
    js_set(cx, o, S("metaKey"), js_bool(m->meta));
    js_set(cx, o, S("dataTransfer"), its ? *its : all ? *all : JS_NULL);
    bool ok = web_dispatch_custom(v->web, t, S("DragEvent"), str_c(type),
                                  (EventInit){true, cancelable, true}, o);
    if (its) {
        control_hooks.transfer_back(*all, *its);
        js_unroot(b->rt, its);
    }
    if (all)
        js_unroot(b->rt, all);
    js_unroot(b->rt, r);
    return ok;
}

/**
 * Find what a drag from e would move, the selection or a draggable element; false for none.
 * @param v (View*)
 * @param e (Element*)
 * @param src (Element**)
 * @return (bool)
 */
bool draggable_at(View* v, Element* e, Element** src) {
    if (pointer_of(v->p)->was_in_sel) {
        *src = e;
        return true;
    }
    if (!control_hooks.transfer_new)
        return false;
    for (Node* n = &e->n; n; n = flat_up(n)) {
        if (!is_el(n) || ((Element*)n)->ns != NS_HTML)
            continue;
        Str d = el_get((Element*)n, A_draggable);
        if (str_ieq(d, S("false")))
            return false;
        if (str_ieq(d, S("true")) || el_is(n, T_img) ||
            (el_is(n, T_a) && el_has((Element*)n, A_href) && !editing_host(n))) {
            *src = (Element*)n;
            return true;
        }
    }
    return false;
}

/**
 * Clear all drag state of a tab and release the DataTransfer.
 * @param top (Page*)
 * @return (void)
 */
static void finish(Page* top) {
    Pointer* q = pointer_of(top);
    if (q->data) {
        js_unroot(top->b->rt, q->data);
        q->data = NULL;
    }
    q->data_v = q->data_over_v = NULL;
    q->data_over               = NULL;
    q->data_ok = q->data_foreign = false;
    q->data_effect[0]            = 0;
    q->drag                      = DRAG_NONE;
    q->drag_el                   = NULL;
    q->cursor                    = -1;
    if (!top->dead)
        page_mark_dirty(top);
}

/**
 * Return m with the mouse position in client coordinates of v.
 * @param v (View*)
 * @param m (const MouseInfo*)
 * @return (MouseInfo)
 */
static MouseInfo place(View* v, const MouseInfo* m) {
    Pointer* q = pointer_of(v->p);
    f32 x = q->x, y = q->y;
    view_client(v, &x, &y);
    return mouse_for(v, m, x, y);
}

/**
 * Fire dragstart and begin a drag of the selection, link or image; false when cancelled.
 * @param top (Page*)
 * @param m (const MouseInfo*)
 * @return (bool)
 */
bool drag_data_begin(Page* top, const MouseInfo* m) {
    Pointer* q   = pointer_of(top);
    View* v      = q->drag_v;
    Element* src = q->drag_el;
    if (!in_view(v, src))
        return false;
    Buf text = {0}, html = {0};
    Arena a = {0};
    DataItem it[3];
    int n = 0;
    if (q->was_in_sel) {
        sel_text(v, &text);
        sel_html(v, &html);
    } else if (el_is(&src->n, T_a) || el_is(&src->n, T_img)) {
        Str u = el_is(&src->n, T_a) ? link_url(v, src, &a) : page_image_src(v->p, src);
        if (u.n) {
            it[n++] = (DataItem){S("text/uri-list"), arena_str(&a, u), NULL};
            buf_puts(&text, u);
            html_serialize(&src->n, true, &html);
        }
    }
    if (text.n)
        it[n++] = (DataItem){S("text/plain"), buf_str(&text), NULL};
    if (html.n)
        it[n++] = (DataItem){S("text/html"), buf_str(&html), NULL};
    keep(src);
    JSValue t       = control_hooks.transfer_new && view_web(v)
                          ? control_hooks.transfer_new(v->p, it, n, true)
                          : JS_NULL;
    q->data         = js_is_object(t) ? js_root(v->b->rt, t) : NULL;
    q->data_foreign = false;
    MouseInfo at    = place(v, m);
    at.x += q->down_x - q->x;
    at.y += q->down_y - q->y;
    at.screen_x += q->down_x - q->x;
    at.screen_y += q->down_y - q->y;
    bool go = props(v, &src->n, "dragstart", &at, true) && in_view(v, src);
    if (go) {
        at.button  = 0;
        at.buttons = 0;
        mouse_event(v, src, "pointercancel", &at);
        go = in_view(v, src);
    }
    if (go) {
        q->drag   = DRAG_DATA;
        q->drag_v = q->data_v = v;
        q->drag_el            = src;
        q->scroll_next        = now_ms() + 100;
        q->capture_next       = NULL;
        if (live(q->active_v))
            state_chain(&ui_of(q->active_v)->pressed, NULL, EL_ACTIVE);
    } else
        finish(top);
    drop(src);
    buf_free(&text);
    buf_free(&html);
    arena_free(&a);
    if (go && m->detail != MOUSE_DRAG_HELD)
        drag_data_move(top, m);
    return go;
}

/**
 * Text can be dropped where it could be typed, without a listener.
 * @param v (View*)
 * @param e (Element*)
 * @return (bool)
 */
static bool takes_text(View* v, Element* e) {
    return e && ((control_is_text(control_type(e)) && control_mutable(e)) ||
                 (control_type(e) == CTL_NONE && editing_host(&e->n)));
}

/**
 * Store the operation a drop would do now, "none" when the source does not allow it.
 * @param q (Pointer*)
 * @param drop_as (char*)
 * @param n (size_t)
 * @return (void)
 */
static void read_effect(Pointer* q, char* drop_as, size_t n) {
    Str d = {0}, al = {0};
    drop_as[0] = 0;
    if (q->data && control_hooks.transfer_effect)
        control_hooks.transfer_effect(*q->data, &d, &al);
    if (al.n && d.n && !str_eq(al, S("all")) && !str_eq(al, S("uninitialized"))) {
        Buf x = {0}, y = {0};
        for (size_t i = 0; i < al.n; i++)
            buf_putc(&x, (char)ch_lower((u8)al.p[i]));
        buf_puts(&y, d);
        if (str_find(buf_str(&x), buf_str(&y)) < 0)
            d = S("none");
        buf_free(&x);
        buf_free(&y);
    }
    snprintf(drop_as, n, STR_FMT, STR_ARG(d.n ? d : S("copy")));
}

/**
 * Every dragenter and dragover starts from the operation the source prefers (HTML 6.11.5); the
 * listener may change it.
 * @param v (View*)
 * @return (void)
 */
static void offer_effect(View* v) {
    Pointer* q = pointer_of(v->p);
    if (!q->data || !js_is_object(*q->data) || !live(v) || !v->web ||
        !control_hooks.transfer_effect)
        return;
    Str d = {0}, al = {0};
    control_hooks.transfer_effect(*q->data, &d, &al);
    Str to        = str_eq(al, S("none"))                                ? S("none")
                    : str_eq(al, S("link"))                              ? S("link")
                    : str_eq(al, S("move")) || str_eq(al, S("linkMove")) ? S("move")
                                                                         : S("copy");
    JSContext* cx = web_context(v->web);
    js_set(cx, *q->data, S("dropEffect"), js_string(cx, to));
}

/**
 * Fire drag, dragenter, dragleave and dragover for a move and show the cursor to match.
 * @param top (Page*)
 * @param m (const MouseInfo*)
 * @return (void)
 */
void drag_data_move(Page* top, const MouseInfo* m) {
    Pointer* q = pointer_of(top);
    if (!q->data_foreign && in_view(q->data_v, q->drag_el)) {
        MouseInfo at = place(q->data_v, m);
        if (!props(q->data_v, &q->drag_el->n, "drag", &at, true)) {
            drag_data_end(top, m, false);
            return;
        }
    }
    if (top->dead)
        return;
    Spot s = spot_at(top, q->x, q->y);
    if (!live(s.v) || !s.el)
        return;
    View* v    = s.v;
    Element *e = keep(s.el), *old = q->data_over;
    MouseInfo at = mouse_for(v, m, s.x, s.y);
    if (old != e) {
        View* ov = q->data_over_v;
        keep(old);
        q->data_over   = e;
        q->data_over_v = v;
        offer_effect(v);
        props(v, &e->n, "dragenter", &at, true);
        if (in_view(ov, old)) {
            MouseInfo x = place(ov, m);
            props(ov, &old->n, "dragleave", &x, false);
        }
        drop(old);
    }
    if (!top->dead && in_view(v, e) && m->detail != MOUSE_DRAG_ENTERS) {
        offer_effect(v);
        bool asked = !props(v, &e->n, "dragover", &at, true);
        read_effect(q, q->data_effect, sizeof q->data_effect);
        q->data_ok = asked ? strcmp(q->data_effect, "none") != 0 : takes_text(v, e);
        if (!asked)
            snprintf(q->data_effect, sizeof q->data_effect, "%s",
                     q->data_ok ? q->data_foreign ? "copy" : "move" : "none");
        int c = !q->data_ok                       ? CUR_NO_DROP
                : !strcmp(q->data_effect, "move") ? CUR_MOVE
                : !strcmp(q->data_effect, "link") ? CUR_ALIAS
                                                  : CUR_COPY;
        if (!top->dead && c != q->cursor) {
            q->cursor = c;
            if (top->h.cursor)
                top->h.cursor(top->h.ud, c);
        }
    }
    drop(e);
    if (!top->dead)
        page_mark_dirty(top);
}

/**
 * Get the text that is being dragged: that of the drag's data, else the selection it began on.
 * @param q (Pointer*)
 * @param text (Buf*)
 * @return (void)
 */
static void dragged_text(Pointer* q, Buf* text) {
    DataItem it;
    if (q->data && control_hooks.transfer_get) {
        for (int i = 0; i < 100 && control_hooks.transfer_get(*q->data, i, &it); i++)
            if (str_eq(it.type, S("text/plain")) && !it.file)
                buf_puts(text, it.data);
    } else if (live(q->data_v) && q->was_in_sel)
        sel_text(q->data_v, text);
    else if (!q->data)
        buf_puts(text, q->data_text);
}

/**
 * Drop text in an editor.
 * @param v (View*)
 * @param h (Element*)
 * @param p (DomPoint)
 * @param text (Str)
 * @return (void)
 */
static void drop_in_editor(View* v, Element* h, DomPoint p, Str text) {
    Pointer* q = pointer_of(root_of(v->p));
    Node* t    = p.node;
    DomPoint a, b;
    bool own_text = q->was_in_sel && q->data_v == v && sel_range(v, &a, &b) &&
                    node_contains(&h->n, a.node) && node_contains(&h->n, b.node);
    if (own_text && point_cmp(p, a) >= 0 && point_cmp(p, b) <= 0)
        return;
    keep(h);
    t->pins++;
    if (own_text) {
        if (p.node == b.node && is_text(p.node) && point_cmp(p, b) > 0)
            p.off -= b.off - (a.node == b.node ? a.off : 0);
        rich_delete(v, h, "deleteByDrag");
    }
    if (in_view(v, h) && node_in_view(v, t) && p.off <= node_len(t)) {
        focus_set(v, h, FOCUS_MOUSE);
        if (node_in_view(v, t) && p.off <= node_len(t)) {
            sel_set(v, p, p);
            if (in_view(v, h))
                rich_insert(v, h, text, "insertFromDrop");
        }
    }
    t->pins--;
    drop(h);
}

/**
 * Insert dropped text where the mouse is, moving it when it comes from the same editor.
 * @param top (Page*)
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
static void insert_dropped(Page* top, View* v, Element* e) {
    Pointer* q = pointer_of(top);
    Buf text   = {0};
    f32 x = q->x, y = q->y;
    dragged_text(q, &text);
    if (!text.n) {
        buf_free(&text);
        return;
    }
    view_client(v, &x, &y);
    keep(e);
    if (control_is_text(control_type(e))) {
        focus_set(v, e, FOCUS_MOUSE);
        if (in_view(v, e)) {
            field_mouse(v, e, x, y, 1, false);
            edit_field_insert(v, e, buf_str(&text), "insertFromDrop");
        }
    } else {
        Element* h = editing_host(&e->n);
        bool ok;
        DomPoint p = point_at(v, x, y, &ok);
        if (h && ok && editing_host(p.node) == h)
            drop_in_editor(v, h, p, buf_str(&text));
    }
    drop(e);
    buf_free(&text);
}

/**
 * End a drag with drop or dragleave, then dragend; drop_it is false when it is cancelled.
 * @param top (Page*)
 * @param m (const MouseInfo*)
 * @param drop_it (bool)
 * @return (void)
 */
void drag_data_end(Page* top, const MouseInfo* m, bool drop_it) {
    Pointer* q = pointer_of(top);
    View *v = q->data_over_v, *sv = q->data_v;
    Element *e = q->data_over, *src = q->drag_el;
    bool foreign = q->data_foreign, done = false;
    char effect[8];
    snprintf(effect, sizeof effect, "%s", drop_it && q->data_ok ? q->data_effect : "none");
    keep(e);
    keep(src);
    q->drag = DRAG_NONE;
    if (in_view(v, e)) {
        MouseInfo at = place(v, m);
        if (drop_it && q->data_ok) {
            done = true;
            if (props(v, &e->n, "drop", &at, true) && !top->dead && in_view(v, e) &&
                takes_text(v, e))
                insert_dropped(top, v, e);
        } else
            props(v, &e->n, "dragleave", &at, false);
    }
    if (!foreign && !top->dead && in_view(sv, src)) {
        MouseInfo at = place(sv, m);
        if (q->data && js_is_object(*q->data) && live(sv) && sv->web)
            js_set(web_context(sv->web), *q->data, S("dropEffect"),
                   js_string(web_context(sv->web), done ? str_c(effect) : S("none")));
        props(sv, &src->n, "dragend", &at, false);
    }
    drop(e);
    drop(src);
    if (!top->dead)
        finish(top);
    else if (q->data) {
        js_unroot(top->b->rt, q->data);
        q->data = NULL;
    }
}

/**
 * Draw a line where dropped text would go.
 * @param v (View*)
 * @param c (Canvas*)
 * @return (void)
 */
void drag_paint(View* v, Canvas* c) {
    Pointer* q = pointer_of(v->p);
    if (!(q->drag == DRAG_DATA || q->data_foreign) || q->data_over_v != v || !q->data_ok ||
        !takes_text(v, q->data_over))
        return;
    f32 x = q->x, y = q->y;
    view_client(v, &x, &y);
    Rect r = {0};
    u32 off;
    bool ok;
    if (control_type(q->data_over) != CTL_NONE) {
        if (layout_control_caret_from_point(v->l, q->data_over, x + v->sx, y + v->sy, &off))
            r = layout_caret_rect(v->l, &q->data_over->n, off);
    } else {
        DomPoint p = point_at(v, x, y, &ok);
        if (ok)
            r = point_rect(v, p);
    }
    Paint k = paint_color((Color){0, 0.4f, 0.93f, 1});
    if (r.h > 0)
        canvas_fill_rect(c, (Rect){r.x, r.y, 2, r.h}, &k);
}

typedef struct Dragged {
    const Str* paths;
    const ControlFile* files;
    int n;
} Dragged;

/**
 * Make the DataTransfer of a drag from outside: its files and its text.
 * @param q (Pointer*)
 * @param v (View*) under the pointer
 * @param d (const Dragged*)
 * @param text (Str)
 * @return (void)
 */
static void foreign_data(Pointer* q, View* v, const Dragged* d, Str text) {
    Element* box = el_new(v->doc, NS_HTML, T_input);
    el_set(box, A_type, S("file"));
    el_set(box, A_multiple, S(""));
    if (d->paths)
        control_set_files(box, d->paths, d->n);
    else
        control_give_files(box, d->files, d->n);
    Control* c       = control_of(box);
    VEC(DataItem) it = {0};
    for (size_t i = 0; i < c->files.n; i++)
        vec_push(&it, (DataItem){.type = c->files.p[i].type, .file = &c->files.p[i]});
    if (text.n)
        vec_push(&it, (DataItem){.type = S("text/plain"), .data = text});
    JSValue t = control_hooks.transfer_new(v->p, it.p, (int)it.n, false);
    q->data   = js_is_object(t) ? js_root(v->b->rt, t) : NULL;
    vec_free(&it);
}

/**
 * Find the enabled file input at a place or around it, or NULL.
 * @param s (const Spot*)
 * @return (Element*)
 */
static Element* file_input_at(const Spot* s) {
    if (!live(s->v) || !s->el || !s->el->n.in_document)
        return NULL;
    for (Node* n = &s->el->n; n; n = flat_up(n))
        if (is_el(n) && control_type((Element*)n) == CTL_FILE && !sel_is_disabled((Element*)n))
            return (Element*)n;
    return NULL;
}

/**
 * Handle a drag from outside: phase 0 move, 1 leave, 2 drop; true when it can be taken.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @param phase (int)
 * @param d (const Dragged*)
 * @param text (Str)
 * @return (bool)
 */
static bool drag(Page* p, const MouseInfo* m, int phase, const Dragged* d, Str text) {
    if (!p || p->dead || is_inner(p))
        return false;
    Pointer* q = pointer_of(p);
    if (q->drag == DRAG_DATA)
        return false;
    engine_enter(p->b);
    q->last   = *m;
    q->x      = isfinite(m->x) ? m->x / p->zoom : 0;
    q->y      = isfinite(m->y) ? m->y / p->zoom : 0;
    bool took = false;
    if (phase == 1) {
        if (q->data_foreign)
            drag_data_end(p, m, false);
        engine_leave(p->b);
        return false;
    }
    Spot s = spot_at(p, q->x, q->y);

    const bool fresh = !q->data_foreign || (d->files && phase == 2);
    if (fresh && control_hooks.transfer_new && live(s.v) && view_web(s.v))
        foreign_data(q, s.v, d, text);
    q->data_foreign = true;
    q->was_in_sel   = false;
    q->data_text    = text;
    drag_data_move(p, m);
    if (!p->dead) {
        Element* in = file_input_at(&s);
        bool ok     = q->data_ok;
        took        = ok || (in && d->n > 0);
        if (phase == 2) {
            keep(in);
            drag_data_end(p, m, true);
            if (!ok && in && d->n > 0 && !p->dead && in_view(s.v, in))
                files_chosen(s.v->p, in, d->paths, d->files, d->n);
            drop(in);
        }
    }
    if (!p->dead)
        q->data_text = (Str){0};
    engine_leave(p->b);
    return took;
}

/**
 * Handle a drag from outside.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @param phase (int) 0 move, 1 leave, 2 drop
 * @param paths (const Str*)
 * @param npaths (int)
 * @param text (Str)
 * @return (bool) it can be taken
 */
bool page_drag(Page* p, const MouseInfo* m, int phase, const Str* paths, int npaths, Str text) {
    static const Str none;
    if (p && !p->dead && p->far)
        return far_drag(p, m, phase, paths, npaths, text);
    return drag(p, m, phase, &(Dragged){.paths = paths ? paths : &none, .n = npaths}, text);
}

/**
 * The same with what is in the files.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @param phase (int)
 * @param files (const struct ControlFile*)
 * @param n (int)
 * @param text (Str)
 * @return (bool)
 */
bool page_drag_files(Page* p, const MouseInfo* m, int phase, const struct ControlFile* files, int n,
                     Str text) {
    static const ControlFile none;
    return drag(p, m, phase, &(Dragged){.files = files ? files : &none, .n = n}, text);
}

/**
 * Append what is being dragged: its address, or the text of the selection.
 * @param p (Page*)
 * @param text (Buf*)
 * @return (bool) false when nothing of the page is dragged
 */
bool page_dragged_text(Page* p, Buf* text) {
    Pointer* q;
    if (!p || p->dead || !page_drags(p))
        return false;
    q = pointer_of(p);
    if (q->data_foreign)
        return false;
    dragged_text(q, text);
    return text->n > 0 || page_dragged_link(p, text);
}

/**
 * Append the address of the link that is being dragged, also by its picture, while nothing under
 * the mouse takes it.
 * @param p (Page*)
 * @param url (Buf*)
 * @return (bool) false when none is
 */
bool page_dragged_link(Page* p, Buf* url) {
    Pointer* q = pointer_of(p);
    if (p->dead || q->drag != DRAG_DATA || q->data_foreign || q->data_ok || q->was_in_sel ||
        !in_view(q->data_v, q->drag_el) ||
        !(el_is(&q->drag_el->n, T_a) || el_is(&q->drag_el->n, T_img)))
        return false;
    Element* l = link_around(&q->drag_el->n);
    Arena a    = {0};
    Str u      = l ? link_url(q->data_v, l, &a) : S("");
    bool opens = u.n && link_opens(q->data_v, u) && !str_starts(u, S("javascript:"));
    if (opens)
        buf_puts(url, u);
    arena_free(&a);
    return opens;
}

/**
 * End a drag that began in the page as if it was cancelled.
 * @param p (Page*)
 * @return (void)
 */
void page_drag_stop(Page* p) {
    Pointer* q = pointer_of(p);
    if (p->dead || q->drag != DRAG_DATA)
        return;
    engine_enter(p->b);
    drag_data_end(p, &q->last, false);
    engine_leave(p->b);
}

/**
 * Tell whether something of a page is being dragged as data.
 * @param p (Page*) of a tab
 * @return (bool)
 */
bool page_drags(Page* p) { return !p->dead && p->ptr && p->ptr->drag == DRAG_DATA; }
