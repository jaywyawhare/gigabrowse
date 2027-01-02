#include "forms.h"
#include "range.h"
#include "geometry.h"

/**
 * Construct the interface with this name by its original constructor; undefined if unknown.
 * @param w (Web*)
 * @param iface (const char*)
 * @param argc (int)
 * @param argv (const JSValue*)
 * @return (JSValue)
 */
JSValue web_construct(Web* w, const char* iface, int argc, const JSValue* argv) {
    int lo = 0, hi = web_nnames - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2, c = strcmp(web_names[m].name, iface);
        if (!c)
            return js_construct(w->cx, web_interface(w, web_names[m].iface), argc, argv);
        if (c < 0)
            lo = m + 1;
        else
            hi = m - 1;
    }
    return JS_UNDEFINED;
}

/**
 * Bring style and layout up to date; false when w's page does not show the document of n.
 * @param w (Web*)
 * @param n (Node*)
 * @return (bool)
 */
bool web_page_ready(Web* w, Node* n) {
    if (!w || !w->page || w->dead || n->doc != w->doc || !n->in_document)
        return false;
    page_update_rendering(w->page);
    return page_layout(w->page) != NULL;
}

/**
 * Turn page coordinates into viewport coordinates.
 * @param w (Web*)
 * @param r (Rect)
 * @return (Rect)
 */
static Rect to_view(Web* w, Rect r) {
    f32 x, y;
    page_scroll_pos(w->page, &x, &y);
    r.x -= x;
    r.y -= y;
    return r;
}

/**
 * Turn viewport coordinates into page coordinates.
 * @param w (Web*)
 * @param r (Rect)
 * @return (Rect)
 */
static Rect from_view(Web* w, Rect r) {
    f32 x, y;
    page_scroll_pos(w->page, &x, &y);
    r.x += x;
    r.y += y;
    return r;
}

/**
 * Return the computed style of e, or NULL.
 * @param e (const Element*)
 * @return (const ComputedStyle*)
 */
static const ComputedStyle* cs_of(const Element* e) { return e->style; }

/**
 * Return the up-to-date box of e, or NULL when it has none.
 * @param w (Web*)
 * @param e (Element*)
 * @return (Box*)
 */
static Box* layout_box(Web* w, Element* e) {
    return web_page_ready(w, &e->n) ? box_of(&e->n) : NULL;
}

typedef struct Rects {
    VEC(Rect) v;
} Rects;

/**
 * Collect a rect that the layout reports; ud is a Rects.
 * @param ud (void*)
 * @param r (Rect)
 * @return (void)
 */
static void add_rect(void* ud, Rect r) { vec_push(&((Rects*)ud)->v, r); }

/**
 * Append the client rects of n in viewport coordinates; none when it has no box.
 * @param w (Web*)
 * @param n (Node*)
 * @param out (Rects*)
 * @return (void)
 */
static void rects_of(Web* w, Node* n, Rects* out) {
    if (!web_page_ready(w, n))
        return;
    size_t from = out->v.n;
    if (is_el(n) && ((Element*)n)->style && ((Element*)n)->ns == NS_HTML && !box_of(n) &&
        cs_of((Element*)n)->display == DISP_CONTENTS)
        return;
    Rect shape;
    if (box_of(n))
        node_client_rects(page_layout(w->page), n, add_rect, out);
    else if (is_el(n) && ((Element*)n)->ns == NS_SVG && web_svg_rect((Element*)n, &shape))
        vec_push(&out->v, shape);
    for (size_t i = from; box_of(n) && i < out->v.n; i++)
        out->v.p[i] = to_view(w, out->v.p[i]);
}

/**
 * Return the union of the rects that are not empty, or the first one when all are.
 * @param r (const Rects*)
 * @return (Rect)
 */
static Rect bounding(const Rects* r) {
    Rect u   = {0};
    bool any = false;
    for (size_t i = 0; i < r->v.n; i++) {
        Rect a = r->v.p[i];
        if (a.w == 0 && a.h == 0)
            continue;
        if (!any) {
            u   = a;
            any = true;
            continue;
        }
        f32 x1 = MAX(u.x + u.w, a.x + a.w), y1 = MAX(u.y + u.h, a.y + a.h);
        u.x = MIN(u.x, a.x);
        u.y = MIN(u.y, a.y);
        u.w = x1 - u.x;
        u.h = y1 - u.y;
    }
    return any ? u : r->v.n ? r->v.p[0] : (Rect){0};
}

/**
 * Compute getBoundingClientRect() of e; false and a zero rect when it has no box.
 * @param w (Web*)
 * @param e (Element*)
 * @param out (Rect*)
 * @return (bool)
 */
bool web_client_rect(Web* w, Element* e, Rect* out) {
    Rects r = {0};
    rects_of(w, &e->n, &r);
    bool any = r.v.n;
    *out     = bounding(&r);
    vec_free(&r.v);
    return any;
}

/**
 * Get the size of the content box of e; false and zeros when it is not rendered.
 * @param w (Web*)
 * @param e (Element*)
 * @param width (f32*)
 * @param height (f32*)
 * @return (bool)
 */
bool web_content_size(Web* w, Element* e, f32* width, f32* height) {
    Box* b = layout_box(w, e);
    *width = *height = 0;
    if (!b)
        return false;
    Rect r  = box_content_rect(b);
    *width  = r.w;
    *height = r.h;
    return true;
}

/**
 * Make a DOMRectList from r and free r.
 * @param w (Web*)
 * @param r (Rects*)
 * @return (JSValue)
 */
static JSValue rect_list(Web* w, Rects* r) {
    JSValue l = web_rect_list(w, r->v.p, (u32)r->v.n);
    vec_free(&r->v);
    return l;
}

/**
 * Make a DOMRect from r.
 * @param w (Web*)
 * @param r (Rect)
 * @return (JSValue)
 */
static JSValue rect_out(Web* w, Rect r) {
    return web_rect_js(w, (f64)r.x, (f64)r.y, (f64)r.w, (f64)r.h);
}

WEB_OP(Element, getClientRects) {
    Rects r = {0};
    rects_of(web_of_node(NODE), NODE, &r);
    return rect_list(w->w, &r);
}

WEB_OP(Element, getBoundingClientRect) {
    Rect r;
    web_client_rect(web_of_node(NODE), ELEM, &r);
    return rect_out(w->w, r);
}

/**
 * Append the client rects of a range: whole elements, and the selected parts of texts.
 * @param w (Web*)
 * @param r (const WebRange*)
 * @param out (Rects*)
 * @return (void)
 */
static void range_rects(Web* w, const WebRange* r, Rects* out) {
    if (!r->s.n || !web_page_ready(w, r->s.n))
        return;
    Node *root = node_root(r->s.n), *stop;
    if (is_text(r->s.n) && r->s.n == r->e.n)
        stop = node_next_skip(r->s.n, root);
    else {
        Node* c = r->e.n->first;
        u32 k   = r->e.off;
        if (is_text(r->e.n))
            stop = node_next_skip(r->e.n, root);
        else {
            while (c && k--)
                c = c->next;
            stop = c ? c : node_next_skip(r->e.n, root);
        }
    }
    Node* n = r->s.n;
    if (!is_text(n)) {
        Node* c = n->first;
        u32 k   = r->s.off;
        while (c && k--)
            c = c->next;
        n = c ? c : node_next_skip(n, root);
    }
    size_t from = out->v.n;
    for (; n && n != stop;) {
        if (is_text(n)) {
            u32 a = n == r->s.n ? r->s.off : 0, b = n == r->e.n ? r->e.off : UINT32_MAX;
            Rect inside_svg;
            if (box_of(n))
                text_range_rects(page_layout(w->page), as_text(n), a, b, add_rect, out);
            else if (web_svg_text_rect(as_text(n), a, b, &inside_svg))
                add_rect(out, from_view(w, inside_svg));
        } else if (is_el(n) && box_of(n) && !node_contains(n, r->e.n)) {
            node_client_rects(page_layout(w->page), n, add_rect, out);
            n = node_next_skip(n, root);
            continue;
        }
        n = node_next(n, root);
    }
    for (size_t i = from; i < out->v.n; i++)
        out->v.p[i] = to_view(w, out->v.p[i]);
}

WEB_OP(Range, getClientRects) {
    Rects r     = {0};
    WebRange* g = w->self;
    if (g->s.n)
        range_rects(web_of_node(g->s.n), g, &r);
    return rect_list(w->w, &r);
}

WEB_OP(Range, getBoundingClientRect) {
    Rects r     = {0};
    WebRange* g = w->self;
    if (g->s.n)
        range_rects(web_of_node(g->s.n), g, &r);
    Rect b = bounding(&r);
    vec_free(&r.v);
    return rect_out(w->w, b);
}

/**
 * Tell whether an ancestor would be the offsetParent of e, but for shadow trees.
 * @param p (Node*)
 * @param is_static (bool) e has no position of its own, so that tables count
 * @return (bool)
 */
static bool holds_offsets(Node* p, bool is_static) {
    const ComputedStyle* s = is_el(p) ? cs_of((Element*)p) : NULL;
    if (!s || s->display == DISP_CONTENTS)
        return false;
    return s->position != POS_STATIC || el_is(p, T_body) ||
           (is_static && (el_is(p, T_td) || el_is(p, T_th) || el_is(p, T_table))) ||
           (box_of(p) && (s->transform || s->ntransform));
}

/**
 * Find the offsetParent of e, but none that a closed shadow tree would give away.
 * @param w (Web*)
 * @param e (Element*)
 * @return (Element*)
 */
static Element* offset_parent(Web* w, Element* e) {
    Box* b = layout_box(w, e);
    if (!b || el_is(&e->n, T_body) || e == doc_element(e->n.doc))
        return NULL;
    const ComputedStyle* cs = cs_of(e);
    if (cs && cs->position == POS_FIXED &&
        (!b->cb || b->cb->kind == BOX_VIEWPORT || !b->cb->parent))
        return NULL;
    bool is_static = !cs || cs->position == POS_STATIC;
    Node* root     = node_root(&e->n);
    for (Node* p = flat_parent(&e->n); p; p = flat_parent(p)) {
        if (!holds_offsets(p, is_static))
            continue;
        for (Node* r = root; r; r = r->is_shadow_root ? node_root(&node_host(r)->n) : NULL)
            if (r == node_root(p))
                return (Element*)p;
    }
    return NULL;
}

/**
 * Return the page rect of a box without transforms; an inline box starts at its first line.
 * @param w (Web*)
 * @param e (Element*)
 * @param b (Box*)
 * @return (Rect)
 */
static Rect untransformed(Web* w, Element* e, Box* b) {
    if (b->kind != BOX_INLINE)
        return box_page_rect(b, false);
    Rects r = {0};
    node_client_rects(page_layout(w->page), &e->n, add_rect, &r);
    Rect f = r.v.n ? r.v.p[0] : (Rect){0};
    for (size_t i = 1; i < r.v.n; i++) {
        Rect a = r.v.p[i];
        f32 x1 = MAX(f.x + f.w, a.x + a.w), y1 = MAX(f.y + f.h, a.y + a.h);
        f.x = MIN(f.x, a.x);
        f.w = x1 - f.x;
        f.h = MAX(f.h, y1 - f.y);
    }
    if (r.v.n)
        f.x = r.v.p[0].x;
    vec_free(&r.v);
    return f;
}

/**
 * Return the used `zoom` of a box; sizes are told to script as if there were none.
 * @param b (const Box*)
 * @return (f32)
 */
static f32 zoom_of(const Box* b) { return b && b->cs && b->cs->zoom > 0 ? b->cs->zoom : 1; }

/**
 * offsetLeft (what 0), offsetTop (1), offsetWidth (2) or offsetHeight (3) of `this`.
 * @param w (WCall*)
 * @param what (int)
 * @return (JSValue)
 */
static JSValue offset(WCall* w, int what) {
    Element* e = ELEM;
    Web* me    = web_of_node(NODE);
    Box* b     = layout_box(me, e);
    if (!b)
        return js_int(0);
    Rect r      = untransformed(me, e, b);
    const f32 z = zoom_of(b);
    if (what == 2)
        return js_int((i32)lroundf(r.w / z));
    if (what == 3)
        return js_int((i32)lroundf(r.h / z));
    if (el_is(NODE, T_body))
        return js_int(0);
    Element* p = offset_parent(me, e);
    Box* pb    = p ? box_of(&p->n) : NULL;
    f32 ox = 0, oy = 0;
    if (pb) {
        Rect o = untransformed(me, p, pb);
        ox     = o.x;
        oy     = o.y;
        if (!el_is(&p->n, T_body) || (p->style && cs_of(p)->position != POS_STATIC)) {
            ox += pb->kind == BOX_INLINE ? 0 : pb->bl;
            oy += pb->kind == BOX_INLINE ? 0 : pb->bt;
        } else {
            ox = 0;
            oy = 0;
        }
    }
    return js_int((i32)lroundf((what ? r.y - oy : r.x - ox) / z));
}

WEB_GET(HTMLElement, offsetLeft) { return offset(w, 0); }

WEB_GET(HTMLElement, offsetTop) { return offset(w, 1); }

WEB_GET(HTMLElement, offsetWidth) { return offset(w, 2); }

WEB_GET(HTMLElement, offsetHeight) { return offset(w, 3); }

WEB_GET(HTMLElement, offsetParent) {
    return web_wrap_node(w->w, (Node*)offset_parent(web_of_node(NODE), ELEM));
}

/**
 * Get the position of an image in the page, in whole CSS px; zeros when it has no box.
 * @param w (Web*)
 * @param e (Element*)
 * @param x (i32*)
 * @param y (i32*)
 * @return (void)
 */
void web_image_xy(Web* w, Element* e, i32* x, i32* y) {
    Box* b = layout_box(w, e);
    Rect r = b ? untransformed(w, e, b) : (Rect){0};
    *x     = (i32)lroundf(r.x);
    *y     = (i32)lroundf(r.y);
}

/**
 * Tell whether e is the body of a document in quirks mode.
 * @param e (const Element*)
 * @return (bool)
 */
static bool quirks_body(const Element* e) {
    return e->n.doc->quirks == QUIRKS_YES && doc_body(e->n.doc) == e;
}

/**
 * e scrolls the viewport and not itself.
 * @param e (Element*)
 * @return (int)
 */
static int viewport_role(Element* e) {
    bool quirks = e->n.doc->quirks == QUIRKS_YES;
    if (e == doc_element(e->n.doc))
        return quirks ? 2 : 1;
    if (!quirks_body(e))
        return 0;
    Box* b = box_of(&e->n);
    return b && box_is_scroller(b) ? 0 : 1;
}

/**
 * Tell whether client* and scroll* are 0 because there is no box, or only an inline one.
 * @param b (const Box*)
 * @return (bool)
 */
static bool no_box(const Box* b) { return !b || b->kind == BOX_INLINE || b->kind == BOX_TEXT; }

/**
 * Return the table inside a table wrapper, which has the borders; other boxes as they are.
 * @param b (Box*)
 * @return (Box*)
 */
static Box* main_box(Box* b) {
    if (b && b->kind == BOX_TABLE_WRAPPER)
        for (Box* c = b->first; c; c = c->next)
            if (c->kind == BOX_TABLE)
                return c;
    return b;
}

/**
 * clientLeft (what 0), clientTop (1), clientWidth (2) or clientHeight (3) of `this`.
 * @param w (WCall*)
 * @param what (int)
 * @return (JSValue)
 */
static JSValue client(WCall* w, int what) {
    Element* e = ELEM;
    Web* me    = web_of_node(NODE);
    Box* b     = layout_box(me, e);
    if (what < 2)
        return js_int(
            no_box(b) ? 0 : (i32)lroundf((what ? main_box(b)->bt : main_box(b)->bl) / zoom_of(b)));
    if (!me->page || !page_layout(me->page) || !e->n.in_document)
        return js_int(0);
    if ((e == doc_element(e->n.doc) && e->n.doc->quirks != QUIRKS_YES) || quirks_body(e)) {
        f32 vw, vh, dpr;
        Box* r = layout_root(page_layout(me->page));
        page_viewport(me->page, &vw, &vh, &dpr);
        return js_int((i32)lroundf(what == 2 ? vw - (r ? r->sb_w : 0) : vh - (r ? r->sb_h : 0)));
    }
    if (no_box(b))
        return js_int(0);
    if (b->kind == BOX_TABLE_WRAPPER)
        return js_int((i32)lroundf((what == 2 ? b->w : b->h) / zoom_of(b)));
    Rect p = box_padding_rect(b);
    return js_int((i32)lroundf((what == 2 ? p.w : p.h) / zoom_of(b)));
}

WEB_GET(Element, clientLeft) { return client(w, 0); }

WEB_GET(Element, clientTop) { return client(w, 1); }

WEB_GET(Element, clientWidth) { return client(w, 2); }

WEB_GET(Element, clientHeight) { return client(w, 3); }

/**
 * scrollWidth or scrollHeight of `this`, in whole CSS px.
 * @param w (WCall*)
 * @param height (bool)
 * @return (JSValue)
 */
static JSValue scroll_size(WCall* w, bool height) {
    Element* e = ELEM;
    Web* me    = web_of_node(NODE);
    Box* b     = layout_box(me, e);
    if (!me->page || !page_layout(me->page) || !e->n.in_document)
        return js_int(0);
    bool view = (e == doc_element(e->n.doc) && e->n.doc->quirks != QUIRKS_YES) ||
                (quirks_body(e) && viewport_role(e) == 1);
    if (view) {
        b = layout_root(page_layout(me->page));
        if (!b)
            return js_int(0);
    }
    if (no_box(b))
        return js_int(0);
    Rect p = box_padding_rect(b);
    f32 mx = 0, my = 0;
    box_overflow_range(b, &mx, &my);
    return js_int(
        (i32)lroundf((height ? p.h + fabsf(my) : p.w + fabsf(mx)) / (view ? 1 : zoom_of(b))));
}

WEB_GET(Element, scrollWidth) { return scroll_size(w, false); }

WEB_GET(Element, scrollHeight) { return scroll_size(w, true); }

/**
 * Get scrollLeft and scrollTop of e; zeros when it has no box.
 * @param w (Web*)
 * @param e (Element*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
static void scroll_pos(Web* w, Element* e, f32* x, f32* y) {
    *x = *y = 0;
    if (!web_page_ready(w, &e->n))
        return;
    int role = viewport_role(e);
    if (role == 1) {
        page_scroll_pos(w->page, x, y);
        return;
    }
    Box* b = role ? NULL : box_of(&e->n);
    if (b) {
        *x = b->scroll_x;
        *y = b->scroll_y;
    }
}

/**
 * Getter of scrollTop or scrollLeft.
 * @param w (WCall*)
 * @param top (bool)
 * @return (JSValue)
 */
static JSValue scroll_get(WCall* w, bool top) {
    f32 x, y;
    scroll_pos(web_of_node(NODE), ELEM, &x, &y);
    return js_number((f64)(top ? y : x));
}

/**
 * Tell whether `scroll-behavior: smooth` holds for e, which may be NULL.
 * @param e (const Element*)
 * @return (bool)
 */
static bool css_smooth(const Element* e) {
    const ComputedStyle* cs = e ? e->style : NULL;
    return cs && cs->scroll_behavior == 1;
}

/**
 * Scroll e, or the viewport when e stands for it. how: a ScrollBehavior
 * @param w (Web*)
 * @param e (Element*)
 * @param x (f64)
 * @param y (f64)
 * @param how (int)
 * @param by (bool) as a step from where it is
 * @return (void)
 */
static void scroll_el(Web* w, Element* e, f64 x, f64 y, int how, bool by) {
    if (!web_page_ready(w, &e->n))
        return;
    int role = viewport_role(e);
    if (role == 2)
        return;
    bool smooth = how == WE_ScrollBehavior_smooth ||
                  (how == WE_ScrollBehavior_auto && css_smooth(role ? doc_element(e->n.doc) : e));
    if (by && (role || box_of(&e->n)))
        page_scroll_step(w->page, role ? NULL : e, (f32)x, (f32)y, smooth);
    else if (role)
        page_scroll_to(w->page, (f32)x, (f32)y, smooth);
    else if (box_of(&e->n))
        page_scroll_element(w->page, e, (f32)x, (f32)y, smooth);
}

/**
 * "Normalize non-finite values": NaN and infinities become 0.
 * @param v (f64)
 * @return (f64)
 */
static f64 only_finite(f64 v) { return isfinite(v) ? v : 0; }

/**
 * Setter of scrollTop or scrollLeft, by scroll-behavior of the element.
 * @param w (WCall*)
 * @param top (bool)
 * @return (JSValue)
 */
static JSValue scroll_set(WCall* w, bool top) {
    f32 x, y;
    Web* me = web_of_node(NODE);
    scroll_pos(me, ELEM, &x, &y);
    f64 v = only_finite(w->a[0].d);
    scroll_el(me, ELEM, top ? (f64)x : v, top ? v : (f64)y, WE_ScrollBehavior_auto, false);
    return JS_UNDEFINED;
}

WEB_GET(Element, scrollTop) { return scroll_get(w, true); }

WEB_SET(Element, scrollTop) { return scroll_set(w, true); }

WEB_GET(Element, scrollLeft) { return scroll_get(w, false); }

WEB_SET(Element, scrollLeft) { return scroll_set(w, false); }

/**
 * The promise of the scroll methods.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue scrolled(WCall* w) {
    JSValue o = js_object(w->cx);
    js_set(w->cx, o, S("interrupted"), JS_FALSE);
    return js_promise_resolve(w->cx, o);
}

typedef struct Target {
    f64 x, y;
    int how;
} Target;

/**
 * Read the arguments of a scroll method; (x, y) is where it stands now, `by` adds to that.
 * @param w (WCall*)
 * @param x (f64)
 * @param y (f64)
 * @param by (bool)
 * @return (Target)
 */
static Target target(WCall* w, f64 x, f64 y, bool by) {
    Target t = {x, y, WE_ScrollBehavior_auto};
    f64 bx = by ? x : 0, by_ = by ? y : 0;
    if (w->overload == 1) {
        t.x = bx + only_finite(w->a[0].d);
        t.y = by_ + only_finite(w->a[1].d);
        return t;
    }
    const WVal *d = w->a[0].dict, *l = &d[WD_ScrollToOptions_left], *u = &d[WD_ScrollToOptions_top],
               *b = &d[WD_ScrollToOptions_behavior];
    if (l->has)
        t.x = bx + only_finite(l->d);
    if (u->has)
        t.y = by_ + only_finite(u->d);
    if (b->has)
        t.how = b->e;
    return t;
}

/**
 * scroll(), scrollTo() and, with `by`, scrollBy() of an element.
 * @param w (WCall*)
 * @param by (bool)
 * @return (JSValue)
 */
static JSValue el_scroll(WCall* w, bool by) {
    f32 x, y;
    Web* me = web_of_node(NODE);
    scroll_pos(me, ELEM, &x, &y);
    Target t = target(w, (f64)x, (f64)y, by);
    scroll_el(me, ELEM, t.x, t.y, t.how, by);
    return scrolled(w);
}

WEB_OP(Element, scroll) { return el_scroll(w, false); }

WEB_OP(Element, scrollTo) { return el_scroll(w, false); }

WEB_OP(Element, scrollBy) { return el_scroll(w, true); }

WEB_OP(Element, scrollIntoView) {
    static const char* const pos[] = {"start", "center", "end", "nearest"};
    const WVal* a                  = &w->a[0];
    int block = 0, inl = 3, how = WE_ScrollBehavior_auto;
    if (a->kind == WT_BOOL && !a->b)
        block = 2;
    if (a->kind == WT_DICT) {
        block = a->dict[WD_ScrollIntoViewOptions_block].e;
        inl   = a->dict[WD_ScrollIntoViewOptions_inline].e;
        how   = a->dict[WD_ScrollIntoViewOptions_behavior].e;
    }
    Web* me = web_of_node(NODE);
    if (web_page_ready(me, NODE) && box_of(NODE))
        page_scroll_into_view(me->page, ELEM, str_c(pos[block]), str_c(pos[inl]),
                              how == WE_ScrollBehavior_smooth);
    return scrolled(w);
}

WEB_OP(Element, scrollIntoViewIfNeeded) {
    Web* me       = web_of_node(NODE);
    const Str how = w->a[0].b ? S("if-needed") : S("nearest");
    if (web_page_ready(me, NODE) && box_of(NODE))
        page_scroll_into_view(me->page, ELEM, how, how, false);
    return JS_UNDEFINED;
}

WEB_GET(HTMLElement, scrollParent) {
    Web* me = web_of_node(NODE);
    if (!layout_box(me, ELEM) || ELEM == doc_element(NODE->doc) || el_is(NODE, T_body))
        return JS_NULL;
    if (cs_of(ELEM) && cs_of(ELEM)->position == POS_FIXED)
        return JS_NULL;
    for (Node* p = flat_parent(NODE); p; p = flat_parent(p)) {
        Box* b = is_el(p) ? box_of(p) : NULL;
        if (b && box_is_scroller(b) && !viewport_role((Element*)p))
            return web_wrap_node(w->w, p);
    }
    Element* r = doc_element(NODE->doc);
    return web_wrap_node(w->w, (Node*)r);
}

/**
 * Tell whether something in an <svg>, which has no box of its own, is drawn with it.
 * @param e (Element*)
 * @return (bool)
 */
static bool drawn_in_svg(Element* e) {
    while (e && e->ns == NS_SVG && cs_of(e) && cs_of(e)->display != DISP_NONE && !box_of(&e->n)) {
        Node* up = flat_parent(&e->n);
        e        = up && is_el(up) ? (Element*)up : NULL;
    }
    return e && e->ns == NS_SVG && box_of(&e->n);
}

WEB_OP(Element, checkVisibility) {
    Web* me = web_of_node(NODE);
    if (!layout_box(me, ELEM) && !drawn_in_svg(ELEM))
        return JS_FALSE;
    const WVal* d = w->a[0].dict;
    bool op       = d[WD_CheckVisibilityOptions_checkOpacity].b ||
                    d[WD_CheckVisibilityOptions_opacityProperty].b,
         vis      = d[WD_CheckVisibilityOptions_checkVisibilityCSS].b ||
                    d[WD_CheckVisibilityOptions_visibilityProperty].b;
    if (vis && cs_of(ELEM) && cs_of(ELEM)->visibility)
        return JS_FALSE;
    for (Node* p = NODE; p; p = flat_parent(p)) {
        const ComputedStyle* s = is_el(p) ? cs_of((Element*)p) : NULL;
        if (!s)
            continue;
        if (p != NODE && box_of(p) && box_skips_contents(box_of(p)))
            return JS_FALSE;
        if (op && s->opacity == 0)
            return JS_FALSE;
    }
    return JS_TRUE;
}

#define DOC_W (web_of_node(NODE))

/**
 * Tell whether a viewport point lies in the viewport, edges included.
 * @param w (Web*)
 * @param x (f64)
 * @param y (f64)
 * @return (bool)
 */
static bool point_ok(Web* w, f64 x, f64 y) {
    f32 vw, vh, d;
    page_viewport(w->page, &vw, &vh, &d);
    return x >= 0 && y >= 0 && x <= (f64)vw && y <= (f64)vh;
}

/**
 * "Retarget" n for script that sees scope: a host stands for what is inside its shadow tree.
 * @param n (Node*)
 * @param scope (Node*)
 * @return (Node*)
 */
static Node* retarget(Node* n, Node* scope) {
    for (;;) {
        Node* r = node_root(n);
        if (r == scope || !r->is_shadow_root)
            return n;
        for (Node* s = scope; s; s = s->is_shadow_root ? node_root(&node_host(s)->n) : NULL)
            if (s == r)
                return n;
        n = &node_host(r)->n;
    }
}

/**
 * Return the area of an image map when the hit is on an image that has one there, else what was
 * hit.
 * @param b (Box*)
 * @param n (Node*)
 * @param x (f32)
 * @param y (f32)
 * @return (Node*)
 */
static Node* through_map(Box* b, Node* n, f32 x, f32 y) {
    if (!n || !el_is(n, T_img) || !b)
        return n;
    Rect c     = box_content_rect(b);
    Element* a = web_area_at((Element*)n, x - c.x, y - c.y);
    return a ? &a->n : n;
}

/**
 * elementFromPoint of a document or shadow root: the topmost element there, as that tree sees it.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue element_at(WCall* w) {
    Web* me = DOC_W;
    if (!web_page_ready(me, NODE) || !point_ok(me, w->a[0].d, w->a[1].d))
        return JS_NULL;
    f32 x, y;
    page_scroll_pos(me->page, &x, &y);
    Hit h   = hit_test(page_layout(me->page), (f32)w->a[0].d + x, (f32)w->a[1].d + y);
    Node* n = h.node ? through_map(h.box, h.node, h.x, h.y) : NULL;
    return web_wrap_node(w->w, n ? retarget(n, NODE) : (Node*)doc_element(NODE->doc));
}

WEB_OP(Document, elementFromPoint) { return element_at(w); }

WEB_OP(ShadowRoot, elementFromPoint) { return element_at(w); }

typedef struct Found {
    VEC(Node*) v;
    Node* scope;
} Found;

/**
 * Collect a hit element for elementsFromPoint, retargeted and not twice in a row.
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void found(void* ud, Element* e) {
    Found* f = ud;
    Node* n  = retarget(&e->n, f->scope);
    if (!f->v.n || vec_last(&f->v) != n)
        vec_push(&f->v, n);
}

/**
 * elementsFromPoint of a document or shadow root: all elements there, topmost first.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue elements_at(WCall* w) {
    Web* me   = DOC_W;
    JSValue a = js_array(w->cx, NULL, 0);
    if (!web_page_ready(me, NODE) || !point_ok(me, w->a[0].d, w->a[1].d))
        return a;
    f32 x, y;
    page_scroll_pos(me->page, &x, &y);
    Found f = {.scope = NODE};
    Hit h   = hit_test(page_layout(me->page), (f32)w->a[0].d + x, (f32)w->a[1].d + y);
    Node* n = h.node ? through_map(h.box, h.node, h.x, h.y) : NULL;
    if (n && n != h.node)
        vec_push(&f.v, retarget(n, NODE));
    hit_test_all(page_layout(me->page), (f32)w->a[0].d + x, (f32)w->a[1].d + y, found, &f);
    Element* r = doc_element(NODE->doc);
    if (r && (!f.v.n || vec_last(&f.v) != &r->n))
        vec_push(&f.v, &r->n);
    for (size_t i = 0; i < f.v.n; i++)
        js_array_push(w->cx, a, web_wrap_node(w->w, f.v.p[i]));
    vec_free(&f.v);
    return a;
}

WEB_OP(Document, elementsFromPoint) { return elements_at(w); }

WEB_OP(ShadowRoot, elementsFromPoint) { return elements_at(w); }

typedef struct Caret {
    WebObj o;
    JSValue node;
    u32 off;
} Caret;

/**
 * Tracer of CaretPosition: its node.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void caret_trace(JSTracer* t, void* p) { js_trace(t, ((Caret*)p)->node); }

WEB_CLASS(CaretPosition, .trace = caret_trace);
#define CARET ((Caret*)w->self)

WEB_GET(CaretPosition, offsetNode) { return CARET->node; }

WEB_GET(CaretPosition, offset) { return js_number(CARET->off); }

WEB_OP(CaretPosition, getClientRect) {
    Node* n = web_unwrap_node(CARET->node);
    Web* me = n ? web_of_node(n) : NULL;
    if (!n || !web_page_ready(me, n))
        return JS_NULL;
    return rect_out(w->w, to_view(me, layout_caret_rect(page_layout(me->page), n, CARET->off)));
}

/**
 * Find the caret position at the viewport point in the arguments; NULL when nothing is there.
 * @param w (WCall*)
 * @param offset (u32*)
 * @return (Node*)
 */
static Node* caret_at(WCall* w, u32* offset) {
    Web* me = DOC_W;
    if (!web_page_ready(me, NODE) || !point_ok(me, w->a[0].d, w->a[1].d))
        return NULL;
    f32 x, y;
    page_scroll_pos(me->page, &x, &y);
    f32 px = (f32)w->a[0].d + x, py = (f32)w->a[1].d + y;
    Layout* l = page_layout(me->page);
    Hit h     = hit_test(l, px, py);
    if (!h.node)
        return NULL;
    Node* at = h.node;
    u32 off  = 0;
    Text* t;
    if (is_el(at) && control_is_text(control_type((Element*)at)))
        layout_control_caret_from_point(l, (Element*)at, px, py, &off);
    else if (layout_caret_from_point(l, px, py, &t, &off))
        at = &t->n;
    Node* shown = retarget(at, NODE);
    if (shown != at) {
        off = node_index(shown);
        at  = shown->parent ? shown->parent : shown;
    }
    *offset = off;
    return at;
}

WEB_OP(Document, caretPositionFromPoint) {
    u32 off;
    Node* at = caret_at(w, &off);
    if (!at)
        return JS_NULL;
    Caret* c = web_obj_new(w->w, WI_CaretPosition, sizeof *c);
    c->node  = web_wrap_node(w->w, at);
    c->off   = off;
    return c->o.self;
}

WEB_OP(Document, caretRangeFromPoint) {
    u32 off;
    Node* at = caret_at(w, &off);
    if (!at)
        return JS_NULL;
    if (is_el(at) && control_is_text(control_type((Element*)at)))
        off = 0;
    const Bound p = {at, off};
    return web_range_new(w->w, p, p)->o.self;
}

WEB_GET(Document, scrollingElement) {
    Web* me = DOC_W;
    if (DOC->quirks != QUIRKS_YES)
        return web_wrap_node(w->w, (Node*)doc_element(DOC));
    Element* b = doc_body(DOC);
    if (!b || !el_is(&b->n, T_body))
        return JS_NULL;
    if (web_page_ready(me, &b->n) && !viewport_role(b))
        return JS_NULL;
    return web_wrap_node(w->w, &b->n);
}

#define WIN ((Web*)w->self)

/**
 * Return width (0), height (1) or device pixel ratio (2) of the window's viewport.
 * @param w (Web*)
 * @param i (int)
 * @return (f64)
 */
static f64 view_dim(Web* w, int i) {
    f32 v[3] = {0};
    if (w->page)
        page_viewport(w->page, &v[0], &v[1], &v[2]);
    return (f64)v[i];
}

WEB_GET(Window, innerWidth) { return js_int((i32)lround(view_dim(WIN, 0))); }

WEB_GET(Window, innerHeight) { return js_int((i32)lround(view_dim(WIN, 1))); }

WEB_GET(Window, outerWidth) { return js_int((i32)(WIN->page ? page_outer(WIN->page).x : 0)); }

WEB_GET(Window, outerHeight) { return js_int((i32)(WIN->page ? page_outer(WIN->page).y : 0)); }

WEB_GET(Window, devicePixelRatio) { return js_number(WIN->page ? view_dim(WIN, 2) : 1); }

WEB_GET(Window, screenX) { return js_int(0); }

WEB_GET(Window, screenY) { return js_int(PAGE_MENU_BAR); }

WEB_GET(Window, screenLeft) { return js_int(0); }

WEB_GET(Window, screenTop) { return js_int(PAGE_MENU_BAR); }

/**
 * Return scrollY or scrollX of a window, with layout up to date where that can matter: it may
 * only shorten the way down, not send a document away from its start.
 * @param w (Web*)
 * @param top (bool)
 * @return (f32)
 */
static f32 win_scroll(Web* w, bool top) {
    f32 x = 0, y = 0;
    if (w->page && !w->dead) {
        page_scroll_pos(w->page, &x, &y);
        if (x != 0 || y != 0) {
            page_update_rendering(w->page);
            page_scroll_pos(w->page, &x, &y);
        }
    }
    return top ? y : x;
}

WEB_GET(Window, scrollX) { return js_number((f64)win_scroll(WIN, false)); }

WEB_GET(Window, scrollY) { return js_number((f64)win_scroll(WIN, true)); }

WEB_GET(Window, pageXOffset) { return js_number((f64)win_scroll(WIN, false)); }

WEB_GET(Window, pageYOffset) { return js_number((f64)win_scroll(WIN, true)); }

/**
 * scroll(), scrollTo() and, with `by`, scrollBy() of the window.
 * @param w (WCall*)
 * @param by (bool)
 * @return (JSValue)
 */
static JSValue win_scroll_to(WCall* w, bool by) {
    Web* me = WIN;
    if (!me->page || me->dead || !me->doc)
        return scrolled(w);
    f32 x, y;
    page_update_rendering(me->page);
    page_scroll_pos(me->page, &x, &y);
    Target t          = target(w, (f64)x, (f64)y, by);
    const bool smooth = t.how == WE_ScrollBehavior_smooth ||
                        (t.how == WE_ScrollBehavior_auto && css_smooth(doc_element(me->doc)));
    if (by)
        page_scroll_step(me->page, NULL, (f32)t.x, (f32)t.y, smooth);
    else
        page_scroll_to(me->page, (f32)t.x, (f32)t.y, smooth);
    return scrolled(w);
}

WEB_OP(Window, scroll) { return win_scroll_to(w, false); }

WEB_OP(Window, scrollTo) { return win_scroll_to(w, false); }

WEB_OP(Window, scrollBy) { return win_scroll_to(w, true); }

WEB_OP(Window, moveTo) { return JS_UNDEFINED; }

WEB_OP(Window, moveBy) { return JS_UNDEFINED; }

WEB_OP(Window, resizeTo) { return JS_UNDEFINED; }

WEB_OP(Window, resizeBy) { return JS_UNDEFINED; }

typedef struct Scr {
    WebObj o;
    JSValue orientation;
} Scr;

/**
 * Tracer of Screen: its orientation object.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void screen_trace(JSTracer* t, void* p) { js_trace(t, ((Scr*)p)->orientation); }

WEB_CLASS(Screen, .trace = screen_trace);

WEB_GET(Window, screen) {
    Scr* s = web_obj_new(WIN, WI_Screen, sizeof *s);
    return s->o.self;
}

#define OWNER (((WebObj*)w->self)->w)

/**
 * Return the size of the screen that the page of a window sees; 0 by 0 when that is gone.
 * @param w (Web*)
 * @return (Point)
 */
static Point screen_of(Web* w) {
    if (!w->page)
        return (Point){0, 0};
    const Point s = page_screen(w->page);
    Page* top     = w->page;
    for (Page* up = page_parent(top); up; up = page_parent(top))
        top = up;
    return url_is_extension(page_url(top)) ? (Point){MAX(s.x, 1440), MAX(s.y, 900)} : s;
}

WEB_GET(Screen, width) { return js_int((i32)screen_of(OWNER).x); }

WEB_GET(Screen, height) { return js_int((i32)screen_of(OWNER).y); }

WEB_GET(Screen, availWidth) { return js_int((i32)screen_of(OWNER).x); }

WEB_GET(Screen, availHeight) { return js_int(MAX(0, (i32)screen_of(OWNER).y - PAGE_MENU_BAR)); }

WEB_GET(Screen, colorDepth) { return js_int(24); }

WEB_GET(Screen, pixelDepth) { return js_int(24); }

typedef struct Orient {
    WebTarget t;
} Orient;

WEB_CLASS(ScreenOrientation, .trace = NULL);

WEB_GET(Screen, orientation) {
    Scr* s = w->self;
    if (!s->orientation) {
        Orient* o      = web_obj_new(s->o.w, WI_ScreenOrientation, sizeof *o);
        s->orientation = o->t.o.self;
    }
    return s->orientation;
}

WEB_GET(ScreenOrientation, type) {
    Point s = screen_of(OWNER);
    return web_str(w->w, s.x >= s.y ? S("landscape-primary") : S("portrait-primary"));
}

WEB_GET(ScreenOrientation, angle) { return js_int(0); }

WEB_OP(ScreenOrientation, lock) {
    return web_rejected(
        w->w, web_dom_exception(w->w, S("NotSupportedError"),
                                S("screen.orientation.lock() is not available on this device.")));
}

WEB_OP(ScreenOrientation, unlock) { return JS_UNDEFINED; }

typedef struct VView {
    WebTarget t;
} VView;

WEB_CLASS(VisualViewport, .trace = NULL);

WEB_GET(Window, visualViewport) {
    VView* v = web_obj_new(WIN, WI_VisualViewport, sizeof *v);
    return v->t.o.self;
}

WEB_GET(VisualViewport, offsetLeft) { return js_int(0); }

WEB_GET(VisualViewport, offsetTop) { return js_int(0); }

WEB_GET(VisualViewport, pageLeft) { return js_number((f64)win_scroll(OWNER, false)); }

WEB_GET(VisualViewport, pageTop) { return js_number((f64)win_scroll(OWNER, true)); }

WEB_GET(VisualViewport, width) { return js_number(view_dim(OWNER, 0)); }

WEB_GET(VisualViewport, height) { return js_number(view_dim(OWNER, 1)); }

WEB_GET(VisualViewport, scale) { return js_int(OWNER->page ? 1 : 0); }

typedef struct Inner {
    Buf out;
    int need;
    bool space, start;
} Inner;

/**
 * Require at least n line breaks before the next text of innerText.
 * @param t (Inner*)
 * @param n (int)
 * @return (void)
 */
static void in_need(Inner* t, int n) {
    if (t->need < n)
        t->need = n;
    t->space = false;
    t->start = true;
}

/**
 * Write the line breaks that are due, unless there is no text before them.
 * @param t (Inner*)
 * @return (void)
 */
static void in_flush(Inner* t) {
    if (t->need > 0 && t->out.n)
        for (int i = 0; i < t->need; i++)
            buf_putc(&t->out, '\n');
    t->need = 0;
}

/**
 * Append the rendered text of a box, collapsing spaces as its white-space says.
 * @param t (Inner*)
 * @param b (const Box*)
 * @param cs (const ComputedStyle*)
 * @return (void)
 */
static void in_text(Inner* t, const Box* b, const ComputedStyle* cs) {
    bool keep = cs->white_space == WS_PRE || cs->white_space == WS_PRE_WRAP ||
                cs->white_space == WS_BREAK_SPACES;
    for (size_t i = 0; i < b->text.n; i++) {
        char c = b->text.p[i];
        if (!keep && c == ' ') {
            if (!t->start)
                t->space = true;
            continue;
        }
        if (c == '\n') {
            in_flush(t);
            t->space = false;
            buf_putc(&t->out, '\n');
            t->start = true;
            continue;
        }
        in_flush(t);
        if (t->space) {
            buf_putc(&t->out, ' ');
            t->space = false;
        }
        buf_putc(&t->out, c);
        t->start = false;
    }
}

/**
 * Tell whether a display value makes innerText start and end a line.
 * @param d (u8)
 * @return (bool)
 */
static bool blockish(u8 d) {
    return d == DISP_BLOCK || d == DISP_FLOW_ROOT || d == DISP_FLEX || d == DISP_GRID ||
           d == DISP_TABLE || d == DISP_TABLE_CAPTION || d == DISP_LIST_ITEM;
}

static void in_children(Inner* t, Node* p, int depth);

/**
 * Tell whether no later sibling of n has this display value.
 * @param n (const Node*)
 * @param display (u8)
 * @return (bool)
 */
static bool last_shown(const Node* n, u8 display) {
    for (n = n->next; n; n = n->next)
        if (is_el(n) && ((const Element*)n)->style &&
            ((const ComputedStyle*)((const Element*)n)->style)->display == display)
            return false;
    return true;
}

/**
 * Tell whether n is the last row of its table, over all row groups.
 * @param n (const Node*)
 * @return (bool)
 */
static bool last_row(const Node* n) {
    if (!last_shown(n, DISP_TABLE_ROW))
        return false;
    const Node* p = n->parent;
    if (!is_el(p) || !((const Element*)p)->style)
        return true;
    u8 d = ((const ComputedStyle*)((const Element*)p)->style)->display;
    if (d == DISP_TABLE)
        return true;
    for (n = p->next; n; n = n->next)
        if (is_el(n) && ((const Element*)n)->style &&
            (d = ((const ComputedStyle*)((const Element*)n)->style)->display,
             d == DISP_TABLE_ROW_GROUP || d == DISP_TABLE_FOOTER_GROUP ||
                 d == DISP_TABLE_HEADER_GROUP))
            return false;
    return true;
}

/**
 * Append a tab or line break that stands for itself; collapsed space before it is dropped.
 * @param t (Inner*)
 * @param c (char)
 * @return (void)
 */
static void in_break(Inner* t, char c) {
    in_flush(t);
    t->space = false;
    buf_putc(&t->out, c);
    t->start = true;
}

/**
 * Handle elements whose content does not count: br and replaced ones.
 * @param t (Inner*)
 * @param e (Element*)
 * @return (bool) false for all others
 */
static bool in_atomic(Inner* t, Element* e) {
    if (e->ns != NS_HTML)
        return false;
    switch (e->tag) {
    case T_br:
        in_break(t, '\n');
        return true;
    case T_img:
    case T_input:
        if (t->space) {
            in_flush(t);
            buf_putc(&t->out, ' ');
            t->space = false;
        }
        t->start = false;
        return true;
    case T_textarea:
    case T_iframe:
    case T_video:
    case T_audio:
    case T_canvas:
        return true;
    case T_object:
        return box_of(&e->n) && box_of(&e->n)->is_replaced;
    default:
        return false;
    }
}

/**
 * Return how many line breaks an element needs around it: 2 for a paragraph, 1 for a block.
 * @param n (const Node*)
 * @param cs (const ComputedStyle*)
 * @return (int)
 */
static int breaks_around(const Node* n, const ComputedStyle* cs) {
    if (el_is(n, T_p))
        return 2;
    return blockish(cs->display) || cs->float_ || cs->position == POS_ABSOLUTE ||
           cs->position == POS_FIXED || el_is(n, T_option) || el_is(n, T_optgroup);
}

/**
 * Append the tab after a table cell or the line break after a row, unless it is the last one.
 * @param t (Inner*)
 * @param n (Node*)
 * @param display (u8)
 * @return (void)
 */
static void in_table_part(Inner* t, Node* n, u8 display) {
    if (display == DISP_TABLE_CELL && !last_shown(n, DISP_TABLE_CELL))
        in_break(t, '\t');
    if (display == DISP_TABLE_ROW && !last_row(n))
        in_break(t, '\n');
}

/**
 * Append what node n adds to innerText; stops at a depth of 2000.
 * @param t (Inner*)
 * @param n (Node*)
 * @param depth (int)
 * @return (void)
 */
static void in_node(Inner* t, Node* n, int depth) {
    if (depth > 2000)
        return;
    if (is_text(n)) {
        const ComputedStyle* cs = is_el(n->parent) ? cs_of((Element*)n->parent) : NULL;
        Box* b                  = box_of(n);
        if (b && cs && !cs->visibility)
            in_text(t, b, cs);
        return;
    }
    if (!is_el(n))
        return;
    const ComputedStyle* cs = cs_of((Element*)n);
    bool option             = el_is(n, T_option) || el_is(n, T_optgroup);
    if (!cs || cs->display == DISP_NONE || (!box_of(n) && cs->display != DISP_CONTENTS && !option))
        return;
    if (in_atomic(t, (Element*)n))
        return;
    int breaks = breaks_around(n, cs);
    if (breaks)
        in_need(t, breaks);
    in_children(t, n, depth);
    bool inline_block = cs->display == DISP_INLINE_BLOCK || cs->display == DISP_INLINE_FLEX ||
                        cs->display == DISP_INLINE_GRID || cs->display == DISP_INLINE_TABLE;
    if (inline_block && t->start && !t->need)
        t->start = false;
    in_table_part(t, n, cs->display);
    if (breaks)
        in_need(t, breaks);
}

/**
 * Append what the children of p add to innerText.
 * @param t (Inner*)
 * @param p (Node*)
 * @param depth (int)
 * @return (void)
 */
static void in_children(Inner* t, Node* p, int depth) {
    for (Node* c = p->first; c; c = c->next)
        in_node(t, c, depth + 1);
}

/**
 * Getter of innerText: rendered text, or the text content when `this` is not rendered.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue inner_text(WCall* w) {
    Web* me = web_of_node(NODE);
    Inner t = {.start = true};
    if (!layout_box(me, ELEM))
        node_text_content(NODE, &t.out);
    else
        in_children(&t, NODE, 0);
    JSValue v = web_empty_str(w->w, buf_str(&t.out));
    buf_free(&t.out);
    return v;
}

WEB_GET(HTMLElement, innerText) { return inner_text(w); }

WEB_GET(HTMLElement, outerText) { return inner_text(w); }

/**
 * Make a fragment from s in which every line break is a <br>.
 * @param w (Web*)
 * @param d (Document*)
 * @param s (Str)
 * @return (Node*)
 */
static Node* text_fragment(Web* w, Document* d, Str s) {
    Node* f = fragment_new(d);
    web_wrap_node(w, f);
    for (size_t i = 0; i < s.n;) {
        size_t k = i;
        while (k < s.n && s.p[k] != '\n' && s.p[k] != '\r')
            k++;
        if (k > i)
            node_append(f, text_new(d, str_sub(s, i, k)));
        if (k == s.n)
            break;
        node_append(f, &el_new(d, NS_HTML, T_br)->n);
        i = k + 1 + (s.p[k] == '\r' && k + 1 < s.n && s.p[k + 1] == '\n');
    }
    return f;
}

WEB_SET(HTMLElement, innerText) {
    web_replace_all(w->w, NODE, text_fragment(w->w, NODE->doc, w->a[0].s));
    return JS_UNDEFINED;
}

/**
 * Append the text node after t to t and remove it; does nothing when either is no text.
 * @param t (Node*)
 * @return (void)
 */
static void merge_next(Node* t) {
    Node* n = t ? t->next : NULL;
    if (!t || t->type != NODE_TEXT || !n || n->type != NODE_TEXT)
        return;
    text_replace(as_text(t), text_len16(as_text(t)), 0, buf_str(&as_text(n)->data));
    node_remove(n);
}

WEB_SET(HTMLElement, outerText) {
    Node *p = NODE->parent, *next = NODE->next, *prev = NODE->prev;
    if (!p)
        return web_fail(w, "NoModificationAllowedError", "The element has no parent.");
    Node* f = text_fragment(w->w, NODE->doc, w->a[0].s);
    if (!f->first)
        node_append(f, text_new(NODE->doc, S("")));
    if (!web_replace(w, p, f, NODE))
        return JS_EXCEPTION;
    if (next && next->parent == p)
        merge_next(next->prev);
    if (prev && prev->parent == p)
        merge_next(prev);
    return JS_UNDEFINED;
}
