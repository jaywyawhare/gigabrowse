#include "internal.h"
#include "far.h"
#include "os.h"

/**
 * Store the viewport size in CSS pixels; either output may be NULL.
 * @param p (Page*)
 * @param w (f32*)
 * @param h (f32*)
 * @return (void)
 */
void page_view_size(Page* p, f32* w, f32* h) {
    if (print_view_size(p, w, h))
        return;
    if (w)
        *w = (f32)p->w / p->zoom;
    if (h)
        *h = (f32)p->hgt / p->zoom;
}

/**
 * Tell which color scheme media queries of a document see: that of the page, unless a
 * <meta name=color-scheme> supports only one.
 * @param v (const View*)
 * @return (bool)
 */
bool view_prefers_dark(const View* v) {
    enum { ONLY_LIGHT = 1, ONLY_DARK = 2 };

    return v->page_scheme == ONLY_DARK ||
           (v->page_scheme != ONLY_LIGHT && v->p->dark && !view_prints(v));
}

/**
 * Give style and layout the current viewport, zoom and color scheme.
 * @param v (View*)
 * @return (void)
 */
void view_env(View* v) {
    Page* p             = v->p;
    const PageActs* act = page_acts(p);
    f32 w, h;
    page_view_size(p, &w, &h);
    style_set_env(
        v->se, &(MediaEnv){.width          = w,
                           .height         = h,
                           .dpr            = p->dpr * p->zoom,
                           .dark           = view_prefers_dark(v),
                           .reduced_motion = act->motion < 0 ? p->b->less_motion : act->motion,
                           .more_contrast = act->contrast < 0 ? p->b->more_contrast : act->contrast,
                           .forced        = act->forced > 0,
                           .hover         = !os_brand.mobile,
                           .fine_pointer  = !os_brand.mobile,
                           .page_zoom     = p->zoom,
                           .device_w      = page_screen(p).x,
                           .device_h      = page_screen(p).y,
                           .page_scheme   = v->page_scheme,
                           .text_scale    = root_of(p)->look.text,
                           .print         = view_prints(v) || act->print});
    layout_set_viewport(v->l, w, h, false);
    v->force = true;
}

/**
 * Apply a new viewport or color scheme; size also makes a resize event due.
 * @param p (Page*)
 * @param size (bool)
 * @return (void)
 */
void env_changed(Page* p, bool size) {
    View* v = p->v;
    if (!v)
        return;
    view_env(v);
    v->media_due = true;
    if (size)
        v->resized = true;

    for (u32 i = 0; i < v->cx; i++)
        for (ElX* x = v->xs[i]; x; x = x->next)
            if (x->img)
                img_window_changed(v, x->el);
    page_mark_dirty(p);
}

/**
 * Tell all pages, open ones too, whether the user wants less motion and more contrast.
 * @param b (Browser*)
 * @param less_motion (bool)
 * @param more_contrast (bool)
 * @return (void)
 */
void browser_set_comfort(Browser* b, bool less_motion, bool more_contrast) {
    if (!b || (b->less_motion == less_motion && b->more_contrast == more_contrast))
        return;
    b->less_motion   = less_motion;
    b->more_contrast = more_contrast;
    for (size_t i = 0; i < b->pages.n; i++)
        if (!b->pages.p[i]->dead)
            env_changed(b->pages.p[i], false);
}

/**
 * Have pages spare the battery, or no longer.
 * @param b (Browser*) or NULL
 * @param on (bool)
 * @return (void)
 */
void browser_spare(Browser* b, bool on) {
    if (!b || b->sparing == on)
        return;
    b->sparing = on;
    for (size_t i = 0; i < b->pages.n; i++) {
        Page* p = b->pages.p[i];
        if (p->dead || p->parent)
            continue;
        page_stir(p);
        far_view(p);
    }
}

/**
 * Set the size of a page in view points and its device pixel ratio.
 * @param p (Page*)
 * @param w (int)
 * @param h (int)
 * @param dpr (f32)
 * @return (void)
 */
void page_resize(Page* p, int w, int h, f32 dpr) {
    if (!p || p->dead)
        return;
    w = CLAMP(w, 1, 32767);
    h = CLAMP(h, 1, 32767);
    if (!(dpr > 0 && dpr <= 16))
        dpr = 1;
    bool size = w != p->w || h != p->hgt;
    if (!size && dpr == p->dpr && !is_inner(p))
        return;
    p->w   = w;
    p->hgt = h;
    p->dpr = dpr;
    env_changed(p, size);
    far_view(p);
}

/**
 * Set the zoom factor, keeping the same content at the top; invalid ones mean 1.
 * @param p (Page*)
 * @param z (f32)
 * @return (void)
 */
void page_set_zoom(Page* p, f32 z) {
    if (!p || p->dead)
        return;
    z = z >= 0.1f && z <= 10 ? z : 1;
    if (z == p->zoom)
        return;
    if (p->far) {
        p->zoom = z;
        far_view(p);
        return;
    }
    View* v = p->v;
    f32 h0 = 0, h1 = 0, mx;
    Box* r = layout_root(v->l);
    if (r)
        box_scroll_range(r, &mx, &h0);
    p->zoom = z;
    env_changed(p, true);
    if (h0 > 0 && v->sy > 0) {
        f32 k = v->sy / h0;
        view_update(v);
        if ((r = layout_root(v->l))) {
            box_scroll_range(r, &mx, &h1);
            view_scroll(v, v->sx, k * h1);
        }
    }
}

/**
 * Return the zoom factor.
 * @param p (Page*)
 * @return (f32)
 */
f32 page_zoom(Page* p) { return p->zoom; }

/**
 * Set the preferred color scheme of a page.
 * @param p (Page*)
 * @param dark (bool)
 * @return (void)
 */
void page_set_dark(Page* p, bool dark) {
    if (!p || p->dead || p->dark == dark)
        return;
    p->dark = dark;
    far_view(p);
    env_changed(p, false);
    for (size_t i = 0; i < p->frames.n; i++) {
        Page* c = p->frames.p[i];
        if (!c->frame_el || !c->frame_el->style)
            page_set_dark(c, dark);
    }
}

/**
 * Change how the user wants a tab to look: at once, and in all of its frames.
 * @param p (Page*)
 * @param look (PageLook)
 * @return (void)
 */
void page_set_look(Page* p, PageLook look) {
    if (!p || p->dead || (p->look.text == look.text && p->look.darken == look.darken))
        return;
    const bool text = p->look.text != look.text;
    p->look         = look;
    far_view(p);
    p->look_rev += text;
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; text && i < vs.n; i++)
        view_env(vs.p[i]);
    vec_free(&vs);
    page_mark_dirty(p);
}

/**
 * Tell whether a document has a dark ground of its own.
 * @param v (const View*)
 * @return (bool)
 */
static bool has_dark_ground(const View* v) {
    const Element *root = doc_element(v->doc), *body = doc_body(v->doc);
    const ComputedStyle *a = root ? root->style : NULL, *b = body ? body->style : NULL;
    if (a && a->dark)
        return true;
    const Color c = a && a->bg_color.a >= .5f   ? a->bg_color
                    : b && b->bg_color.a >= .5f ? b->bg_color
                                                : (Color){1, 1, 1, 1};
    const Color t = b ? b->color : (Color){0, 0, 0, 1};
    const f32 at  = .299f * c.r + .587f * c.g + .114f * c.b;
    return at <= .4f && .299f * t.r + .587f * t.g + .114f * t.b > at;
}

/**
 * Tell whether a document is drawn on a dark ground: the user wants it and it has none itself.
 * @param v (const View*)
 * @return (bool)
 */
bool view_darkens(const View* v) {
    return root_of(v->p)->look.darken && !view_prints(v) && !has_dark_ground(v);
}

/**
 * Tell whether the page of a tab has a dark ground of its own.
 * @param p (Page*)
 * @return (bool)
 */
bool page_is_dark(Page* p) {
    return p && !p->dead && (p->far ? p->far->state.dark : has_dark_ground(p->v));
}

/**
 * Have the host repaint the tab, asking it once until it does.
 * @param p (Page*)
 * @return (void)
 */
void page_mark_dirty(Page* p) {
    Page* t = root_of(p);
    if (t->needs_paint || t->dead)
        return;
    t->needs_paint = true;
    if (t->h.invalidate)
        t->h.invalidate(t->h.ud);
}

/**
 * Tell whether a repaint is due; not while style sheets hold back rendering.
 * @param p (Page*)
 * @return (bool)
 */
bool page_needs_paint(Page* p) {
    if (!p->dead && p->far)
        return far_scene_news(p->far) || p->needs_paint;
    return !p->dead && p->needs_paint && !view_blocked(p->v);
}

/**
 * Mark a node for new boxes and layout, and its ancestors as having such a child.
 * @param n (Node*)
 * @return (void)
 */
void node_dirty_layout(Node* n) {
    if (!n->in_document)
        return;
    n->dirty_layout = n->dirty_tree = 1;
    for (Node* p = flat_parent(n); p && !(p->dirty_child_layout && p->dirty_child_tree);
         p       = flat_parent(p))
        p->dirty_child_layout = p->dirty_child_tree = 1;
    if (view_of(n->doc))
        ((View*)n->doc->view)->force = true;
}

/**
 * Tell whether style or layout is out of date.
 * @param v (View*)
 * @return (bool)
 */
bool view_dirty(View* v) {
    const Node* d = &v->doc->n;
    return v->force || v->sheets_dirty || v->img_q.n || d->dirty_style || d->dirty_child_style ||
           d->dirty_layout || d->dirty_child_layout || d->dirty_tree || d->dirty_child_tree ||
           (v->l && layout_outdated(v->l));
}

/**
 * Tell whether rendering waits for style sheets or first content, for 8 s at most.
 * @param v (View*)
 * @return (bool)
 */
bool view_blocked(View* v) {
    if (pictures_hold(v))
        return true;
    if (v->stage == ST_LOADED || now_ms() - v->t0 > 8000)
        return false;
    if (v->css_hold > 0 || v->css_block > 0)
        return true;
    if (v->stage == ST_CONTENT)
        return false;
    if (v->base_dirty && v->stage == ST_PARSING)
        return true;
    Element* b = doc_body(v->doc);
    return v->stage == ST_PARSING && v->kind == DOC_HTML && (!b || !b->n.first);
}

/**
 * Load the CSS images of all boxes, looking once at each run of equal styles.
 * @param v (View*)
 * @return (void)
 */
static void scan_boxes(View* v) {
    const ComputedStyle* last = NULL;
    for (Box* b = layout_root(v->l); b;) {
        if (b->cs != last) {
            last = b->cs;
            css_images_scan(v, b);
        }
        if (b->first) {
            b = b->first;
            continue;
        }
        while (b && !b->next)
            b = b->parent;
        if (b)
            b = b->next;
    }
}

/**
 * Load the images and fonts that the boxes need which got another style or text.
 * @param v (View*)
 * @return (void)
 */
static void scan_new_boxes(View* v) {
    const bool images = !v->img_dirty && v->img_seen != layout_images_version(v->l);
    FontScan fonts    = fonts_scan(v);
    if (v->img_dirty)
        scan_boxes(v);
    v->img_dirty              = false;
    v->img_seen               = layout_images_version(v->l);
    const ComputedStyle* last = NULL;
    for (Box* b; (b = layout_next_new(v->l));) {
        if (images && b->cs != last)
            css_images_scan(v, b);
        last = b->cs;
        fonts_scan_box(v, &fonts, b);
    }
}

/**
 * Brings style and layout up to date.
 * @param v (View*)
 * @return (bool) true when something changed
 */
bool view_update(View* v) {
    if (v->dead || v->updating)
        return false;
    if (is_inner(v->p) && live(v->p->parent->v))
        view_update(v->p->parent->v);
    if (v->dead || !view_dirty(v))
        return false;
    v->updating           = true;
    v->doc->picture_owner = picture_owner(v);
    images_flush(v);
    objects_flush(v);
    sheets_flush(v);
    v->force     = false;
    bool changed = false;
    for (int round = 0; round < 4; round++) {
        prof_enter(PROF_STYLE);
        int dmg = style_update(v->se);
        prof_leave();
        prof_enter(PROF_LAYOUT);
        bool l = layout_update(v->l);
        prof_leave();
        changed |= dmg || l;
        const bool sizes = style_containers_changed(v->se);
        if (!style_timelines_moved(v->se) && !sizes)
            break;
    }
    Box* r = layout_root(v->l);
    if (r) {
        if (!v->p->parent && !v->initial && doc_body(v->doc))
            prof_mark(MARK_LAYOUT);
        prof_enter(PROF_SCAN);
        if (v->sx != r->scroll_x || v->sy != r->scroll_y) {
            v->sx           = r->scroll_x;
            v->sy           = r->scroll_y;
            v->doc_scrolled = true;
        }
        if (changed)
            anchoring_layout(v);
        snap_layout(v);
        scan_new_boxes(v);
        frames_layout(v);
        images_lazy(v);
        img_jobs_measure(v);
        prof_leave();
    }
    v->updating = false;
    page_mark_dirty(v->p);
    return changed;
}

/**
 * Only as much as reading a computed value that does not depend on layout needs.
 * @param p (Page*)
 * @return (void)
 */
void page_update_style(Page* p) {
    if (!p || p->dead || !p->v || p->v->dead || p->v->updating)
        return;
    View* v = p->v;
    for (Page* up = is_inner(p) ? p->parent : NULL; up; up = is_inner(up) ? up->parent : NULL)
        if (up->v && live(up->v) && view_dirty(up->v)) {
            page_update_rendering(p);
            return;
        }
    if (!view_dirty(v))
        return;
    v->updating = true;
    sheets_flush(v);
    v->updating = false;
    v->updating = true;
    if (!style_uses_containers(v->se))
        style_update(v->se);
    v->updating = false;
    if (style_uses_containers(v->se)) {
        page_update_rendering(p);
        return;
    }
    v->force = true;
    page_mark_dirty(p);
}

/**
 * Bring style and layout up to date for script that asks for geometry.
 * @param p (Page*)
 * @return (void)
 */
void page_update_rendering(Page* p) {
    if (!p || p->dead)
        return;
    Browser* b = p->b;
    b->depth++;
    view_update(p->v);
    b->depth--;
    if (!b->depth) {
        engine_enter(b);
        engine_leave(b);
    }
}

/**
 * Dispatch the queued events of animations and transitions.
 * @param v (View*)
 * @return (void)
 */
static void anim_events(View* v) {
    typedef struct Ev {
        Element* el;
        char type[24];
        Str name;
        f32 elapsed;
        int pseudo;
        StyleAnim* anim;
    } Ev;

    VEC(Ev) q = {0};
    AnimEvent e;
    while (style_next_anim_event(v->se, &e)) {
        style_anim_ref(e.anim);
        Ev x = {.el      = e.target,
                .anim    = e.anim,
                .name    = own(e.name),
                .elapsed = e.elapsed,
                .pseudo  = e.pseudo};
        snprintf(x.type, sizeof x.type, "%s", e.type);
        if (e.target)
            e.target->n.pins++;
        vec_push(&q, x);
    }
    for (size_t i = 0; i < q.n; i++) {
        Ev* x   = &q.p[i];
        bool tr = x->type[0] == 't', own = tr || x->type[0] == 'a';

        const bool part = x->el && x->el->transition;
        Element* at     = part && live(v) ? doc_element(v->doc) : x->el;
        if (live(v) && v->web && !own)
            web_animation_event(v->web, &(AnimEvent){.target  = x->el,
                                                     .pseudo  = x->pseudo,
                                                     .type    = x->type,
                                                     .name    = x->name,
                                                     .elapsed = x->elapsed,
                                                     .anim    = x->anim});
        else if (live(v) && v->web && at) {
            JSContext* cx = web_context(v->web);
            JSValue o     = js_object(cx);
            js_set(cx, o, tr ? S("propertyName") : S("animationName"), js_string(cx, x->name));
            js_set(cx, o, S("elapsedTime"), js_number(x->elapsed));
            Buf name = {0};
            if (part)
                style_transition_name(x->el, &name);
            js_set(cx, o, S("pseudoElement"),
                   js_string(cx, part                         ? buf_str(&name)
                                 : x->pseudo == PSEUDO_BEFORE ? S("::before")
                                 : x->pseudo == PSEUDO_AFTER  ? S("::after")
                                 : x->pseudo == PSEUDO_MARKER ? S("::marker")
                                                              : S("")));
            buf_free(&name);
            js_set(cx, o, S("animation"), web_animation_js(v->web, x->anim));
            web_dispatch_custom(v->web, &at->n, tr ? S("TransitionEvent") : S("AnimationEvent"),
                                str_c(x->type), (EventInit){.bubbles = true}, o);
        }
        if (x->el)
            x->el->n.pins--;
        style_anim_unref(x->anim);
        drop_own(&x->name);
    }
    vec_free(&q);
}

/**
 * Fire scroll at everything that scrolled, and scrollend unless a smooth scroll of it goes on.
 * @param v (View*)
 * @return (void)
 */
static void scroll_events(View* v) {
    bool doc = v->doc_scrolled, over = !v->smooth.on || v->smooth.el;
    v->doc_scrolled = false;
    VEC(Element*) q = {0};
    memcpy(&q, &v->scrolled, sizeof q);
    memset(&v->scrolled, 0, sizeof v->scrolled);
    for (size_t i = 0; i < q.n; i++)
        q.p[i]->n.pins++;
    for (size_t i = 0; i < q.n; i++) {
        if (live(v) && v->web)
            web_dispatch_simple(v->web, &q.p[i]->n, S("scroll"), (EventInit){0});
        if (live(v) && v->web && q.p[i]->n.in_document && !(v->smooth.on && v->smooth.el == q.p[i]))
            web_dispatch_simple(v->web, &q.p[i]->n, S("scrollend"), (EventInit){0});
        q.p[i]->n.pins--;
    }
    vec_free(&q);
    if (doc && live(v) && v->web)
        web_dispatch_simple(v->web, &v->doc->n, S("scroll"), (EventInit){.bubbles = true});
    if (doc && over && live(v) && v->web)
        web_dispatch_simple(v->web, &v->doc->n, S("scrollend"), (EventInit){.bubbles = true});
}

/**
 * Fire scrollend where a smooth scroll ended without moving in its last step.
 * @param v (View*)
 * @return (void)
 */
static void scroll_end_events(View* v) {
    VEC(Element*) ended = {0};
    memcpy(&ended, &v->scroll_ended, sizeof ended);
    memset(&v->scroll_ended, 0, sizeof v->scroll_ended);
    for (size_t i = 0; i < ended.n; i++)
        if (ended.p[i])
            ended.p[i]->n.pins++;
    for (size_t i = 0; i < ended.n; i++) {
        Element* e = ended.p[i];
        if (live(v) && v->web)
            web_dispatch_simple(v->web, e ? &e->n : &v->doc->n, S("scrollend"),
                                (EventInit){.bubbles = !e});
        if (e)
            e->n.pins--;
    }
    vec_free(&ended);
}

/**
 * Tell whether a document has something to do in the next frame.
 * @param v (View*)
 * @return (bool)
 */
bool view_wants_frame(View* v) {
    if (!live(v) || view_blocked(v))
        return false;
    return view_dirty(v) || v->font_news || v->animating || (v->se && style_wants_tick(v->se)) ||
           v->media_due || pictures_due(v) || swap_due(v) || v->resized || v->doc_scrolled ||
           v->scrolled.n || v->scroll_ended.n || v->smooth.on ||
           (v->web && web_wants_frame(v->web));
}

/**
 * First (contentful) paint, for scripts that measure: there is a box tree, and in it text or a
 * picture.
 * @param v (View*)
 * @return (void)
 */
static void note_paint(View* v) {
    if (v->painted == 2 || !v->web || !layout_root(v->l))
        return;
    u8 now = 1;
    for (Node* n = v->doc->n.first; n && now == 1; n = node_next(n, NULL)) {
        if (is_text(n) && n->parent && box_of(n->parent) && str_trim(buf_str(&as_text(n)->data)).n)
            now = 2;
        else if (el_is(n, T_img) || el_is(n, T_canvas) || el_is_svg(n, T_svg))
            now = box_of(n) ? 2 : 1;
    }
    if (now == v->painted)
        return;
    v->painted = now;
    web_note_paint(v->web, now == 2);
}

/**
 * Run "update the rendering" of the HTML Standard for a tab, all documents step by step.
 * @param top (Page*)
 * @param now (f64)
 * @return (void)
 */
void render(Page* top, f64 now) {
    ViewList vs = {0};
    autofocus_flush(top);
    views_of(top, &vs);
    for (size_t i = vs.n; i-- > 0;)
        if (view_blocked(vs.p[i]))
            vec_remove(&vs, i);
#define EACH(...)                                                                                  \
    for (size_t i = 0; i < vs.n; i++) {                                                            \
        View* v = vs.p[i];                                                                         \
        if (!live(v))                                                                              \
            continue;                                                                              \
        engine_task(v->b);                                                                         \
        __VA_ARGS__                                                                                \
    }
    EACH(swap_reveal(v);)
    EACH(if (v->resized) {
        v->resized = false;
        if (v->web)
            web_dispatch_simple(v->web, NULL, S("resize"), (EventInit){0});
    })
    EACH(frame_smooth(v, now); if (v->doc_scrolled || v->scrolled.n) scroll_events(v);
         if (v->scroll_ended.n) scroll_end_events(v);)
    EACH(v->media_due = false; if (v->web) web_media_update(v->web);)
    EACH(v->animating = style_tick(
             v->se, floor((now - (v->web ? web_time_origin(v->web) : v->t0)) * 10) / 10000);
         if (v->animating) v->force = true; if (v->web) web_animations_tick(v->web);
         anim_events(v);)
    EACH(if (v->web && web_wants_frame(v->web)) {
        prof_enter(PROF_SCRIPT);
        web_run_animation_frames(v->web, now);
        prof_leave();
    })
    EACH(if (v->kind == DOC_PDF) pdf_view_frame(v); scroll_states_update(v);)
    EACH(ui_frame(v); if (live(v) && !view_dirty(v)) anchoring_hold(v, true);)
    EACH(note_paint(v);)
    EACH(if (v->web) {
        prof_enter(PROF_OBSERVERS);
        web_run_observers(v->web);
        prof_leave();
        if (live(v))
            view_update(v);
    } if (live(v)) layout_keep_options(v->l);)
    EACH(pictures_frame(v);)
    EACH(v->font_news = false; if (v->web) web_fonts_tick(v->web);)
    EACH(if (v->web) web_present_canvases(v->web);)
#undef EACH
    vec_free(&vs);
}

/**
 * Layout hook: store the natural size of a replaced element; false when it is not one.
 * @param ud (void*)
 * @param e (Element*)
 * @param o (ReplacedInfo*)
 * @return (bool)
 */
static bool lh_replaced(void* ud, Element* e, ReplacedInfo* o) {
    return e->transition ? pictures_size(ud, e, o) : img_replaced(ud, e, o);
}

/**
 * Layout hook: return the scroll offset of an element along an axis.
 * @param ud (void*)
 * @param e (Element*)
 * @param axis (int)
 * @return (f32)
 */
static f32 lh_scroll(void* ud, Element* e, int axis) {
    View* v = ud;
    if (e == doc_element(v->doc))
        return axis ? v->sy : v->sx;
    ElX* x = elx(v, e, false);
    return x && x->scrolled ? (axis ? x->sy : x->sx) : 0;
}

/**
 * Layout hook: note a scroller that snaps, for snap_layout.
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void lh_snapper(void* ud, Element* e) { vec_push(&((View*)ud)->snappers, e); }

/**
 * Return the color of the canvas behind a page: white, or near black in dark mode.
 * @param v (View*)
 * @return (Color)
 */
Color base_color(View* v) {
    const PageActs* act = page_acts(v->p);
    if (act->grounded)
        return (Color){(f32)act->ground[0] / 255, (f32)act->ground[1] / 255,
                       (f32)act->ground[2] / 255, (f32)act->ground[3] / 255};
    const Color* was = v->initial ? waking_ground(v->p) : NULL;
    if (was)
        return *was;
    if (view_darkens(v))
        return tone_color(TONE_GROUND, (Color){1, 1, 1, 1});
    Element *r = doc_element(v->doc), *body = doc_body(v->doc);
    const ComputedStyle* cs = r ? r->style : NULL;
    bool dark               = cs && cs->dark;
    if (v->initial && !(body && body->n.first))
        dark = view_prefers_dark(v);
    return dark ? (Color){0.07f, 0.07f, 0.07f, 1} : (Color){1, 1, 1, 1};
}

/**
 * A frame shows what is behind it, unless its root uses another color scheme than its element:
 * css-color-adjust asks for an opaque canvas then. about:blank never gets one.
 * @param frame (View*)
 * @param e (const Element*)
 * @return (bool)
 */
static bool frame_is_opaque(View* frame, const Element* e) {
    const Element* root         = doc_element(frame->doc);
    const ComputedStyle *inside = root ? root->style : NULL, *outside = e->style;
    const Page* p  = frame->p;
    const bool in  = view_darkens(frame) || (inside && inside->dark),
               out = view_darkens(p->parent->v) || (outside && outside->dark);
    return inside && outside && in != out && !str_eq(frame->url.href, S("about:blank"));
}

/**
 * Return what a frame that is painted by itself has behind it: nothing, unless it needs a ground.
 * @param v (View*)
 * @return (Color)
 */
static Color frame_color(View* v) {
    const Element* root     = doc_element(v->doc);
    const ComputedStyle* cs = root ? root->style : NULL;
    const bool opaque =
        cs && (view_darkens(v) || cs->dark) != v->p->dark && !str_eq(v->url.href, S("about:blank"));
    return opaque ? base_color(v) : (Color){0};
}

/**
 * Paint hook: paint the document of a frame, or a picture or canvas, into r.
 * @param ud (void*)
 * @param e (Element*)
 * @param c (Canvas*)
 * @param r (Rect)
 * @return (void)
 */
static void ph_replaced(void* ud, Element* e, Canvas* c, Rect r) {
    View* v = ud;
    if (e->transition) {
        pictures_paint(v, e, c, r);
        return;
    }
    ElX* fx = elx(v, e, false);
    if (el_is(&e->n, T_iframe) || el_is(&e->n, T_frame) || (fx && fx->frame)) {
        ElX* x  = fx;
        View* k = x && x->frame ? x->frame->v : NULL;
        if (k && away_paint(k->p, c, r))
            return;
        if (!k || !layout_root(k->l) || (view_blocked(k) && !pictures_hold(k)))
            return;
        PaintHooks h;
        render_hooks(k, NULL, &h);
        f32 w, hh;
        page_view_size(k->p, &w, &hh);
        canvas_save(c);
        canvas_clip_rect(c, r);
        if (frame_is_opaque(k, e)) {
            Paint backdrop = paint_color(base_color(k));
            canvas_fill_rect(c, r, &backdrop);
        }
        canvas_concat(c, (Mat){1, 0, 0, 1, r.x, r.y});
        PaintOpts o = {.hooks    = &h,
                       .scale    = 1,
                       .clip     = {k->sx, k->sy, w, hh},
                       .scroll_x = k->sx,
                       .scroll_y = k->sy,
                       .darken   = view_darkens(k)};
        ui_paint_opts(k, &o);
        if (!pictures_still(k, c)) {
            highlights_collect(k);
            paint_page(k->l, c, &o);
            ui_overlay(k, c);
        }
        canvas_restore(c);
        return;
    }
    if (e->ns == NS_HTML)
        img_paint(v, e, c, r);
}

/**
 * Paint hook: return the pixels and natural size of a CSS image, or NULL.
 * @param ud (void*)
 * @param im (const CssImage*)
 * @param w (f32*)
 * @param h (f32*)
 * @param ratio (f32*)
 * @return (Surface*)
 */
static Surface* ph_image(void* ud, const CssImage* im, f32* w, f32* h, f32* ratio) {
    View* v      = ud;
    ImgRes* r    = im->url.n ? image_get(v, im->url, true) : NULL;
    Surface *s   = res_ready(r) ? image_surface(v, r, w, h, ratio) : NULL,
            *own = s && im->as_stored ? image_as_stored(r, w, h, ratio) : NULL;
    if (im->density > 0 && !(r && r->svg)) {
        *w /= im->density;
        *h /= im->density;
    }
    return own ? own : s;
}

/**
 * Paint hook: return the document of an SVG image, or NULL.
 * @param ud (void*)
 * @param im (const CssImage*)
 * @return (SvgDoc*)
 */
static SvgDoc* ph_vector(void* ud, const CssImage* im) {
    ImgRes* r = im->url.n ? image_get(ud, im->url, true) : NULL;
    return r ? r->svg : NULL;
}

/**
 * Paint hook: return the SVG document a <use> refers to, or NULL.
 * @param ud (void*)
 * @param url (Str)
 * @return (SvgDoc*)
 */
static SvgDoc* ph_external(void* ud, Str url) { return image_external(ud, url); }

/**
 * Layout hook: work out shape-outside; images of other origins are refused.
 * @param ud (void*)
 * @param s (FloatShape*)
 * @return (bool)
 */
static bool lh_float_shape(void* ud, FloatShape* s) {
    View* v            = ud;
    const CssImage* im = &s->cs->shape_outside->img;
    if (im->kind == IMG_URL && !str_starts(im->url, S("data:"))) {
        Url u;
        const bool ok = url_parse(im->url, NULL, &u), same = ok && url_same_origin(&u, &v->url);
        if (ok)
            url_free(&u);
        const ImgRes* r = same ? image_get(v, im->url, true) : NULL;
        if (!r || r->cross)
            return false;
    }
    const PaintHooks h = {.ud = v, .image = ph_image, .vector = ph_vector};
    return paint_float_shape(&h, s);
}

/**
 * Fill in the layout and paint hooks of a document; either may be NULL.
 * @param v (View*)
 * @param l (LayoutHooks*)
 * @param p (PaintHooks*)
 * @return (void)
 */
void render_hooks(View* v, LayoutHooks* l, PaintHooks* p) {
    if (l)
        *l = (LayoutHooks){.ud          = v,
                           .replaced    = lh_replaced,
                           .scroll      = lh_scroll,
                           .float_shape = lh_float_shape,
                           .snapper     = lh_snapper};
    if (p)
        *p = (PaintHooks){.ud       = v,
                          .replaced = ph_replaced,
                          .image    = ph_image,
                          .vector   = ph_vector,
                          .external = ph_external};
    ui_hooks(v, l, p);
}

/**
 * Wait for what the WebGL canvases of a tab have drawn, before a picture of it is taken.
 * @param p (Page*)
 * @return (void)
 */
static void settle_canvases(Page* p) {
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        if (live(vs.p[i]) && vs.p[i]->web)
            web_settle_canvases(vs.p[i]->web);
    vec_free(&vs);
}

/**
 * Tell whether any document of a tab has out-of-date style or layout.
 * @param p (Page*)
 * @return (bool)
 */
static bool any_dirty(Page* p) {
    if (p->dead || !p->v)
        return false;
    if (is_inner(p) && live(p->parent->v) && view_dirty(p->parent->v))
        return true;
    if (live(p->v) && view_dirty(p->v))
        return true;
    for (size_t i = 0; i < p->frames.n; i++)
        if (!p->frames.p[i]->root && any_dirty(p->frames.p[i]))
            return true;
    return false;
}

/**
 * Bring all documents of a tab up to date before it is painted.
 * @param p (Page*)
 * @return (void)
 */
static void prepare(Page* p) {
    if (any_dirty(p)) {
        ViewList vs   = {0};
        const f64 was = p->b->task_start;
        if (!was)
            p->b->task_start = now_ms();
        views_of(p, &vs);
        for (size_t i = 0; i < vs.n; i++)
            if (live(vs.p[i]))
                view_update(vs.p[i]);
        vec_free(&vs);
        p->b->task_start = was;
    }
    p->needs_paint = false;
    p->b->paint_t  = p->b->paint_clock ? p->b->paint_clock() : now_ms();
}

/**
 * Say how the document of a tab is painted as it is scrolled now.
 * @param v (View*)
 * @param h (PaintHooks*) filled in, and used by o
 * @param o (PaintOpts*)
 * @return (void)
 */
void page_opts(View* v, PaintHooks* h, PaintOpts* o) {
    const Page* p = v->p;
    f32 w, hh;
    const f32 scale = p->dpr * p->zoom, x = nearbyintf(v->sx * scale) / scale,
              y = nearbyintf(v->sy * scale) / scale;
    render_hooks(v, NULL, h);
    page_view_size(v->p, &w, &hh);
    *o = (PaintOpts){.hooks    = h,
                     .scale    = scale,
                     .clip     = {x, y, w, hh},
                     .scroll_x = x,
                     .scroll_y = y,
                     .darken   = view_darkens(v)};
    ui_paint_opts(v, o);
}

/**
 * Draw what a tab that is up to date shows, and free the canvas.
 * @param p (Page*)
 * @param c (Canvas*) for the whole view in device pixels, perhaps clipped
 * @param apart (bool) without its moving parts
 * @return (void)
 */
static void draw(Page* p, Canvas* c, bool apart) {
    View* v         = p->v;
    const f32 scale = p->dpr * p->zoom;
    canvas_anchor(c, (int)nearbyintf(v->sx * scale), (int)nearbyintf(v->sy * scale));
    canvas_clear(c, p->root ? frame_color(v) : base_color(v));
    if (layout_root(v->l)) {
        PaintHooks h;
        PaintOpts o;
        page_opts(v, &h, &o);
        o.apart = apart && parts_late(p) >= 0;
        canvas_save(c);
        highlights_collect(v);
        paint_page(v->l, c, &o);
        canvas_restore(c);
        canvas_set_transform(c, (Mat){o.scale, 0, 0, o.scale, 0, 0});
        if (!o.apart || !parts_late(p))
            ui_overlay(v, c);
    }
    p->video_missed |= canvas_cut_missed(c);
    canvas_free(c);
}

/**
 * End the painting of a tab: what died meanwhile is freed.
 * @param b (Browser*)
 * @return (void)
 */
static void painted(Browser* b) {
    prof_leave();
    b->depth--;
    if (!b->depth) {
        engine_enter(b);
        engine_leave(b);
    }
}

/**
 * Paint a tab into target, which has its size in device pixels.
 * @param p (Page*)
 * @param target (Surface*)
 * @return (void)
 */
void page_paint(Page* p, Surface* target) {
    if (p && !p->dead && p->far && target) {
        far_paint(p, target, true);
        return;
    }
    if (!p || p->dead || !target)
        return;
    p->b->depth++;
    p->video_cut = false;
    settle_canvases(p);
    prepare(p);
    prof_enter(PROF_PAINT);
    draw(p, canvas_new_recorded(target), false);
    painted(p->b);
}

/**
 * Tell where the document of a tab begins and how large it is.
 * @param p (Page*)
 * @param out (Rect*) in px of the document
 * @return (bool) false when it is not laid out
 */
bool page_extent(Page* p, Rect* out) {
    if (p && !p->dead && p->far)
        return far_extent(p, out);
    Box* r = p && !p->dead ? layout_root(p->v->l) : NULL;
    f32 w, h;
    if (!r)
        return false;
    page_view_size(p, &w, &h);
    const f32 x = r->scroll_x, y = r->scroll_y;
    f32 mx, my;
    box_scroll_range(r, &mx, &my);
    box_set_scroll(r, -mx, -my);
    *out = (Rect){r->scroll_x, r->scroll_y, w + mx, h + my};
    box_set_scroll(r, x, y);
    return true;
}

/**
 * Paint a part of the document of a tab as if it was not scrolled, so that what stays in its place
 * on screen is there once, at the top.
 * @param p (Page*)
 * @param part (Rect) in px of the document
 * @param scale (f32) device pixels for one of these
 * @param target (Surface*) gets the part from its left upper corner on
 * @return (void)
 */
void page_paint_part(Page* p, Rect part, f32 scale, Surface* target) {
    if (!p || p->dead || !target)
        return;
    if (p->far) {
        far_paint_part(p, part, scale, target);
        return;
    }
    const bool wants = p->needs_paint;
    p->b->depth++;
    settle_canvases(p);
    prepare(p);
    p->needs_paint = wants;
    prof_enter(PROF_PAINT);
    View* v   = p->v;
    Canvas* c = canvas_new_recorded(target);
    Box* r    = layout_root(v->l);
    canvas_clear(c, p->root ? frame_color(v) : base_color(v));
    if (r) {
        const f32 x = r->scroll_x, y = r->scroll_y;
        PaintHooks h;
        render_hooks(v, NULL, &h);
        const PaintOpts o = {.hooks = &h, .scale = scale, .clip = part, .darken = view_darkens(v)};
        box_set_scroll(r, 0, 0);
        canvas_concat(c, (Mat){1, 0, 0, 1, -part.x * scale, -part.y * scale});
        highlights_collect(v);
        paint_page(v->l, c, &o);
        box_set_scroll(r, x, y);
    }
    canvas_free(c);
    painted(p->b);
}

enum { REST_MAX = 31 };

/**
 * Bring a tab up to date and return what a w by h surface would show of it, borrowed; NULL for a
 * while after frames that changed nearly everywhere.
 * @param p (Page*)
 * @param w (int)
 * @param h (int)
 * @return (const CanvasSum*)
 */
const CanvasSum* page_sum(Page* p, int w, int h) {
    if (p && !p->dead && p->far) {
        far_scene_look(p->far);
        p->needs_paint = false;
        return p->far->any && p->sum.w == w && p->sum.h == h ? &p->sum : NULL;
    }
    if (!p || p->dead || w <= 0 || h <= 0)
        return NULL;
    p->b->depth++;
    prepare(p);
    prof_enter(PROF_PAINT);
    const f64 start = now_ms();
    const f32 scale = p->dpr * p->zoom;
    const View* v   = p->v;
    bool look       = true;
    p->sum.w        = 0;
    parts_plan(p);
    if (look && p->sum_skip) {
        p->sum_skip--;
        look = false;
    }
    videos_begin(p);
    if (look)
        do
            draw(p,
                 canvas_new_sum_at(&p->sum, w, h, (int)nearbyintf(v->sx * scale),
                                   (int)nearbyintf(v->sy * scale)),
                 true);
        while (videos_retry(p));
    parts_paint(p);
    p->painting += now_ms() - start;
    painted(p->b);
    return look ? &p->sum : NULL;
}

typedef struct Copying {
    const Far* far;
    Surface* to;
    bool whole;
} Copying;

/**
 * canvas_sum_each callback: copy a part of a far page.
 * @param ud (void*) Copying
 * @param r (Rect)
 * @return (void)
 */
static void copy_part(void* ud, Rect r) {
    Copying* c = ud;
    c->whole &= far_scene_copy(c->far, c->to, r);
}

/**
 * Copy what differs between a far page and a surface of its size, and let its renderer go on.
 * @param p (Page*) that page_sum has told of
 * @param target (Surface*)
 * @param shown (CanvasSum*) what target shows, brought up to date
 * @return (void)
 */
static void copy_diff(Page* p, Surface* target, CanvasSum* shown) {
    Copying c = {.far = p->far, .to = target, .whole = true};
    canvas_sum_each(shown, &p->sum, copy_part, &c);
    canvas_sum_copy(shown, &p->sum);
    if (!c.whole) {
        shown->w       = 0;
        p->needs_paint = true;
    }
    far_scene_taken(p->far);
}

/**
 * Grow a rectangle over every whole-only area of s that it touches, within bounds.
 * @param s (const CanvasSum*)
 * @param u (Rect)
 * @param bounds (Rect)
 * @return (Rect)
 */
static Rect grow_whole(const CanvasSum* s, Rect u, Rect bounds) {
    for (bool again = true; again;) {
        again = false;
        for (size_t k = 0; k < s->whole.n; k++) {
            const Rect w = rect_intersect(s->whole.p[k], bounds);
            if (!rect_empty(rect_intersect(u, w))) {
                const Rect next = rect_union(u, w);
                if (memcmp(&next, &u, sizeof u)) {
                    u     = next;
                    again = true;
                }
            }
        }
    }
    return u;
}

/**
 * Join dirty rectangles that meet or whose union adds little paint, growing whole-only areas.
 * @param s (const CanvasSum*)
 * @param r (Rect*)
 * @param n (int)
 * @param bounds (Rect)
 * @return (int)
 */
static int join_dirty(const CanvasSum* s, Rect* r, int n, Rect bounds) {
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < n; i++) {
            r[i] = grow_whole(s, r[i], bounds);
            for (int j = i + 1; j < n; j++) {
                const Rect u    = grow_whole(s, rect_union(r[i], r[j]), bounds);
                const f32 extra = u.w * u.h - r[i].w * r[i].h - r[j].w * r[j].h;
                if (rect_empty(rect_intersect(r[i], r[j])) && extra > 16384.0f)
                    continue;
                r[i]  = u;
                r[j]  = r[--n];
                again = true;
                j     = i;
            }
        }
    }
    return n;
}

/**
 * Merge nearby or wide dirty rectangles so paint_diff() walks the display tree fewer times.
 * @param s (const CanvasSum*)
 * @param r (Rect*)
 * @param n (int)
 * @param bounds (Rect)
 * @return (int)
 */
static int coalesce_dirty(const CanvasSum* s, Rect* r, int n, Rect bounds) {
    if (n <= 1)
        return n;
    Rect all = r[0];
    f32 sum  = 0;
    for (int i = 0; i < n; i++) {
        all = rect_union(all, r[i]);
        sum += r[i].w * r[i].h;
    }
    all = grow_whole(s, all, bounds);
    if (sum >= 0.5f * bounds.w * bounds.h || all.w * all.h <= sum * 1.5f + 16384.0f) {
        r[0] = all;
        return 1;
    }
    return join_dirty(s, r, n, bounds);
}

/**
 * Paint what differs between a tab and a surface of its size, which was scrolled as the tab is.
 * @param p (Page*)
 * @param target (Surface*)
 * @param shown (CanvasSum*) what target shows, brought up to date
 * @return (void)
 */
static void paint_diff(Page* p, Surface* target, CanvasSum* shown) {
    if (p->far) {
        copy_diff(p, target, shown);
        return;
    }
    const bool known         = p->sum.w == target->w && p->sum.h == target->h;
    Rect r[CANVAS_SUM_RECTS] = {{0, 0, (f32)target->w, (f32)target->h}};
    int n                    = known ? canvas_sum_diff(shown, &p->sum, r) : 1;
    if (known && shown->w) {
        const bool all = n && r[0].w * r[0].h >= (f32)target->w * (f32)target->h;
        p->sum_rest    = all ? (u8)MIN(p->sum_rest * 2 + 1, REST_MAX) : 0;
        p->sum_skip    = p->sum_rest;
    }
    if (known)
        n = coalesce_dirty(&p->sum, r, n, (Rect){0, 0, (f32)target->w, (f32)target->h});
    int moving;
    page_parts(p, &moving);
    if (n || moving)
        page_stir(p);
    p->b->depth++;
    prof_enter(PROF_PAINT);
    p->video_note   = !known;
    const f64 start = now_ms();
    do
        for (int i = 0; i < n; i++)
            draw(p, canvas_new_recorded_part(target, r[i]), true);
    while (!known && videos_retry(p));
    p->video_cut = false;
    p->painting += now_ms() - start;
    painted(p->b);
    if (known)
        canvas_sum_copy(shown, &p->sum);
    else
        shown->w = 0;
}

/**
 * Paint what differs between a tab and a surface of its size.
 * @param p (Page*)
 * @param target (Surface*)
 * @param shown (CanvasSum*) what target shows, brought up to date
 * @return (void)
 */
void page_paint_over(Page* p, Surface* target, CanvasSum* shown) {
    if (p && !p->dead && p->far && target &&
        !(p->far->any && p->sum.w == target->w && p->sum.h == target->h)) {
        far_paint(p, target, false);
        shown->w = 0;
        return;
    }
    if (!p || p->dead || !target)
        return;
    if (shown->ox != p->sum.ox || shown->oy != p->sum.oy)
        shown->w = 0;
    paint_diff(p, target, shown);
}

/**
 * The same for a surface in which what is still in sight was moved already since the document has
 * scrolled.
 * @param p (Page*)
 * @param target (Surface*)
 * @param shown (CanvasSum*) what target showed before, brought up to date
 * @return (void)
 */
void page_paint_slid(Page* p, Surface* target, CanvasSum* shown) { paint_diff(p, target, shown); }

/**
 * End a frame of a tab: its host has all that it wants of what page_sum() told of.
 * @param p (Page*)
 * @return (void)
 */
void page_painted(Page* p) {
    if (p && !p->dead && p->far)
        far_scene_taken(p->far);
}

/**
 * Paint a tab when its document has scrolled since front was painted: what of that is still in
 * sight is moved to its new place, and only the rest painted.
 * @param p (Page*)
 * @param target (Surface*)
 * @param shown (CanvasSum*) what target shows, brought up to date
 * @param front (const Surface*) of the same size, another one
 * @param there (const CanvasSum*) what front shows
 * @return (bool) false: nothing was done, it would not help
 */
bool page_paint_moved(Page* p, Surface* target, CanvasSum* shown, const Surface* front,
                      const CanvasSum* there) {
    if (!p || p->dead || !target || !p->sum.w || there->w != p->sum.w || there->h != p->sum.h ||
        target->w != there->w || target->h != there->h || front->w != there->w ||
        front->h != there->h)
        return false;
    const int dx = p->sum.ox - there->ox, dy = p->sum.oy - there->oy, w = there->w - abs(dx),
              h = there->h - abs(dy);
    if ((!dx && !dy) || w <= 0 || h <= 0 || (f64)w * h < 0.5 * there->w * there->h)
        return false;
    const f64 start = now_ms();
    for (int y = 0; y < h; y++)
        memcpy(target->px + (size_t)(y + MAX(-dy, 0)) * (size_t)target->stride + MAX(-dx, 0),
               front->px + (size_t)(y + MAX(dy, 0)) * (size_t)front->stride + MAX(dx, 0),
               (size_t)w * 4);
    p->painting += now_ms() - start;
    canvas_sum_copy(shown, there);
    paint_diff(p, target, shown);
    return true;
}

/**
 * Move a scroller at once and note the scroll event; false when it did not move.
 * @param v (View*)
 * @param e (Element*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
bool scroll_now(View* v, Element* e, f32 x, f32 y) {
    Box* b = e ? box_of(&e->n) : layout_root(v->l);
    if (!b || !box_is_scroller(b))
        return false;
    f32 ox = b->scroll_x, oy = b->scroll_y;
    box_set_scroll(b, x, y);
    if (e) {
        ElX* k      = elx(v, e, true);
        k->sx       = b->scroll_x;
        k->sy       = b->scroll_y;
        k->scrolled = true;
    } else {
        v->sx = b->scroll_x;
        v->sy = b->scroll_y;
    }
    if (b->scroll_x == ox && b->scroll_y == oy)
        return false;
    anchoring_moved(v, e);
    if (e) {
        bool have = false;
        for (size_t i = 0; i < v->scrolled.n; i++)
            have |= v->scrolled.p[i] == e;
        if (!have)
            vec_push(&v->scrolled, e);
    } else {
        v->doc_scrolled = true;
        v->scrolls++;
    }
    images_lazy(v);
    page_mark_dirty(v->p);
    return true;
}

/**
 * Note that a smooth scroll of e, NULL for the document, is over with no scroll event to come.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
static void scroll_ended(View* v, Element* e) {
    vec_push(&v->scroll_ended, e);
    page_mark_dirty(v->p);
}

/**
 * Scroll e, or the document for NULL, to x, y as it is, ending a smooth scroll of it.
 * @param v (View*)
 * @param e (Element*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void scroll_free(View* v, Element* e, f32 x, f32 y, bool smooth) {
    if (!live(v))
        return;
    view_update(v);
    Box* b = e ? box_of(&e->n) : layout_root(v->l);
    if (!b)
        return;
    bool moved = false;
    if (v->smooth.on && v->smooth.el == e) {
        moved        = v->smooth.moved;
        v->smooth.on = false;
    }
    if (!smooth) {
        if (!scroll_now(v, e, x, y) && moved)
            scroll_ended(v, e);
        anchoring_hold(v, false);
        return;
    }
    if (v->smooth.on && !scroll_now(v, v->smooth.el, v->smooth.x1, v->smooth.y1) && v->smooth.moved)
        scroll_ended(v, v->smooth.el);
    v->smooth.on    = true;
    v->smooth.moved = moved;
    v->smooth.el    = e;
    v->smooth.x0    = b->scroll_x;
    v->smooth.y0    = b->scroll_y;
    v->smooth.x1    = x;
    v->smooth.y1    = y;
    v->smooth.t0    = now_ms();
}

/**
 * Advance the smooth scroll to the time now; false when there is none.
 * @param v (View*)
 * @param now (f64)
 * @return (bool)
 */
bool frame_smooth(View* v, f64 now) {
    if (!v->smooth.on)
        return false;
    f32 t = (f32)CLAMP((now - v->smooth.t0) / 300, 0, 1), k = 1 - (1 - t) * (1 - t) * (1 - t);
    if (t >= 1)
        v->smooth.on = false;
    if (scroll_now(v, v->smooth.el, v->smooth.x0 + (v->smooth.x1 - v->smooth.x0) * k,
                   v->smooth.y0 + (v->smooth.y1 - v->smooth.y0) * k))
        v->smooth.moved = true;
    else if (!v->smooth.on && v->smooth.moved)
        scroll_ended(v, v->smooth.el);
    return true;
}

/**
 * Scroll the document to x, y at once.
 * @param v (View*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void view_scroll(View* v, f32 x, f32 y) { scroll_free(v, NULL, x, y, false); }

/**
 * Scroll the document to x, y in CSS pixels.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_to(Page* p, f32 x, f32 y, bool smooth) {
    if (p && !p->dead && p->far) {
        far_call(p,
                 (FmCall){.what = FAR_SCROLL_TO, .a = far_bits(x), .b = far_bits(y), .c = smooth},
                 NULL, NULL, 0);
        return;
    }
    if (p && !p->dead)
        scroll_snapped(p->v, NULL, x, y, smooth, 0, 0);
}

/**
 * Store the scroll offset of the document.
 * @param p (Page*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
void page_scroll_pos(Page* p, f32* x, f32* y) {
    if (p && !p->dead && p->far) {
        *x = p->far->x;
        *y = p->far->y;
        return;
    }
    *x = p->v->sx;
    *y = p->v->sy;
}

/**
 * Scroll an element to x, y; the root element stands for the document.
 * @param p (Page*)
 * @param e (Element*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_element(Page* p, Element* e, f32 x, f32 y, bool smooth) {
    if (!p || p->dead || e->n.doc != p->v->doc)
        return;
    bool root = e == doc_element(p->v->doc) ||
                (p->v->doc->quirks == QUIRKS_YES && e == doc_body(p->v->doc) &&
                 !(box_of(&e->n) && box_is_scroller(box_of(&e->n))));
    scroll_snapped(p->v, root ? NULL : e, x, y, smooth, 0, 0);
}

/**
 * How far to scroll a range [a, a+n] into a window [0, size]: cssom-view "scroll into view" for one
 * axis. if-needed: to the middle when nothing of it shows, else as nearest.
 * @param how (Str)
 * @param a (f32)
 * @param n (f32)
 * @param size (f32)
 * @return (f32)
 */
static f32 align(Str how, f32 a, f32 n, f32 size) {
    if (str_eq(how, S("start")))
        return a;
    if (str_eq(how, S("end")))
        return a + n - size;
    if (str_eq(how, S("center")))
        return a + n / 2 - size / 2;
    if ((a >= 0 && a + n <= size) || (a <= 0 && a + n >= size))
        return 0;
    if (str_eq(how, S("if-needed")) && (a + n <= 0 || a >= size))
        return a + n / 2 - size / 2;
    return (a < 0) == (n <= size) ? a : a + n - size;
}

/**
 * Get the part of a scroller, or of the view, in which things count as visible, in page space.
 * @param v (View*)
 * @param s (Box*) the scroller or the viewport
 * @return (Rect)
 */
Rect scrollport(View* v, Box* s) {
    bool top                = s->kind == BOX_VIEWPORT;
    const Element* root     = top ? doc_element(v->doc) : NULL;
    const ComputedStyle* cs = root ? root->style : top ? NULL : s->cs;
    Rect r;
    if (top) {
        f32 w, h;
        page_view_size(v->p, &w, &h);
        r = (Rect){v->sx, v->sy, w, h};
    } else {
        Rect o = box_page_rect(s, true), q = box_padding_rect(s);
        r = (Rect){o.x + q.x, o.y + q.y, q.w, q.h};
    }
    if (!cs)
        return r;
    f32 t  = len_resolve(cs->scroll_padding[SIDE_TOP], r.h);
    f32 b  = len_resolve(cs->scroll_padding[SIDE_BOTTOM], r.h);
    f32 l  = len_resolve(cs->scroll_padding[SIDE_LEFT], r.w);
    f32 rt = len_resolve(cs->scroll_padding[SIDE_RIGHT], r.w);
    return (Rect){r.x + l, r.y + t, r.w - (l + rt), r.h - (t + b)};
}

/**
 * Get the rectangle of a box in page space with its scroll-margin around it.
 * @param b (Box*)
 * @return (Rect)
 */
Rect scroll_target(Box* b) {
    const ComputedStyle* cs = b->cs;
    Rect r                  = box_page_rect(b, true);
    if (!cs)
        return r;
    f32 t  = len_resolve(cs->scroll_margin[SIDE_TOP], 0);
    f32 bt = len_resolve(cs->scroll_margin[SIDE_BOTTOM], 0);
    f32 l  = len_resolve(cs->scroll_margin[SIDE_LEFT], 0);
    f32 rt = len_resolve(cs->scroll_margin[SIDE_RIGHT], 0);
    return (Rect){r.x - l, r.y - t, r.w + (l + rt), r.h + (t + bt)};
}

/**
 * Tell whether a box is in one that stays where it is when the document scrolls along an axis.
 * @param b (const Box*)
 * @param axis (int) 0 x, 1 y
 * @return (bool)
 */
static bool in_fixed_box(const Box* b, int axis) {
    for (; b && b->kind != BOX_VIEWPORT; b = b->parent)
        if (b->cs && b->cs->position == POS_FIXED && !box_follows_scroll(b, axis))
            return true;
    return false;
}

/**
 * Return where a box will be seen from a scroller once the one that glides between them is there.
 * @param v (const View*)
 * @param b (const Box*)
 * @param s (const Box*)
 * @param r (Rect) of b now
 * @return (Rect)
 */
static Rect after_glide(const View* v, const Box* b, const Box* s, Rect r) {
    Box* g = v->smooth.on && v->smooth.el ? box_of(&v->smooth.el->n) : NULL;
    for (b = b->parent; g && b && b != s; b = b->parent)
        if (b == g) {
            const Rect in = box_scroll_area(g);
            r.x -= CLAMP(v->smooth.x1, in.x, in.x + in.w) - g->scroll_x;
            r.y -= CLAMP(v->smooth.y1, in.y, in.y + in.h) - g->scroll_y;
        }
    return r;
}

/**
 * Turn positions along the block and inline axis of an element into those along x and y.
 * @param cs (const ComputedStyle*)
 * @param block (Str*) becomes that along y
 * @param inline_ (Str*) becomes that along x
 * @return (void)
 */
static void to_axes(const ComputedStyle* cs, Str* block, Str* inline_) {
    enum { HORIZONTAL, VERTICAL_RL, VERTICAL_LR, SIDEWAYS_RL, SIDEWAYS_LR };

    const Str start = S("start"), end = S("end");
    const u8 wm = cs->writing_mode;
    Str* turned = wm == VERTICAL_RL || wm == SIDEWAYS_RL ? block : NULL;
    for (int i = 0; i < 2; i++) {
        if (turned && (str_eq(*turned, start) || str_eq(*turned, end)))
            *turned = str_eq(*turned, start) ? end : start;
        turned = (cs->direction == 1) != (wm == SIDEWAYS_LR) ? inline_ : NULL;
    }
    if (wm != HORIZONTAL) {
        const Str t = *block;
        *block      = *inline_;
        *inline_    = t;
    }
}

/**
 * Run scrollIntoView through all scrollers and same-origin parent pages.
 * @param p (Page*)
 * @param e (Element*)
 * @param block (Str)
 * @param inline_ (Str)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_into_view(Page* p, Element* e, Str block, Str inline_, bool smooth) {
    View* v = p->v;
    if (!live(v) || e->n.doc != v->doc)
        return;
    view_update(v);
    Box* b = box_of(&e->n);
    if (!b)
        return;
    const bool fixed_x = in_fixed_box(b, 0), fixed_y = in_fixed_box(b, 1);
    if (b->cs)
        to_axes(b->cs, &block, &inline_);
    for (Box* s = b->parent; s; s = s->parent) {
        bool top = s->kind == BOX_VIEWPORT;
        if (!top && !box_is_scroller(s))
            continue;
        Rect r = after_glide(v, b, s, scroll_target(b)), port = scrollport(v, s);
        f32 dx = top && fixed_x ? 0 : align(inline_, r.x - port.x, r.w, port.w);
        f32 dy = top && fixed_y ? 0 : align(block, r.y - port.y, r.h, port.h);
        if (dx == 0 && dy == 0)
            continue;
        const Element* root     = top ? doc_element(v->doc) : NULL;
        const ComputedStyle* cs = root ? root->style : top ? NULL : s->cs;
        bool glide              = smooth || (cs && cs->scroll_behavior == 1);
        Element* el             = top ? NULL : as_el(s->node);
        if (top || el)
            scroll_snapped(v, el, s->scroll_x + dx, s->scroll_y + dy, glide, 0, 0);
    }
    if (p->parent && p->frame_el && page_same_origin(p, p->parent))
        page_scroll_into_view(p->parent, p->frame_el, S("nearest"), S("nearest"), smooth);
}

/**
 * Return the element a fragment indicates, by id or <a name>, or NULL.
 * @param v (View*)
 * @param f (Str)
 * @return (Element*)
 */
Element* view_find_fragment(View* v, Str f) {
    Document* d = v->doc;
    Element* e  = NULL;
    Buf dec     = {0};
    Atom id     = atom_find(f);
    if (id)
        e = doc_by_id(d, id);
    if (!e) {
        url_percent_decode(f, &dec);
        id = atom_find(buf_str(&dec));
        if (id)
            e = doc_by_id(d, id);
    }
    for (Node* n = &d->n; n && !e; n = node_next(n, &d->n))
        if (el_is(n, T_a) &&
            (str_eq(el_get((Element*)n, A_name), f) ||
             (dec.n && str_eq(el_get((Element*)n, A_name), buf_str(&dec)))) &&
            f.n)
            e = (Element*)n;
    buf_free(&dec);
    return e;
}

/**
 * Opens what hides n: closed details around it, hidden=until-found.
 * @param n (Node*)
 * @return (void)
 */
static void reveal(Node* n) {
    for (Node *p = flat_parent(n), *k = n; p; k = p, p = flat_parent(p)) {
        if (el_is(p, T_details) && !el_has((Element*)p, A_open) && !el_is(k, T_summary))
            el_set((Element*)p, A_open, S(""));
        if (is_el(p) && str_ieq(el_get((Element*)p, A_hidden), S("until-found")))
            el_remove_attr((Element*)p, A_hidden);
    }
}

/**
 * Go to the fragment of the URL: set :target, open details around it and scroll.
 * @param v (View*)
 * @param focus (bool) the focus goes there too
 * @return (void)
 */
void view_fragment(View* v, bool focus) {
    v->frag_done = true;
    if (v->kind == DOC_PDF) {
        pdf_view_fragment(v);
        return;
    }
    Str f      = v->url.fragment;
    Element* e = f.n ? view_find_fragment(v, f) : NULL;
    if (v->target != e) {
        if (v->target)
            el_set_state(v->target, EL_TARGET, false);
        v->target = e;
        if (e)
            el_set_state(e, EL_TARGET, true);
    }
    if (e)
        reveal(&e->n);
    if (e)
        page_scroll_into_view(v->p, e, S("start"), S("nearest"), false);
    if (e && focus && live(v))
        focus_fragment(v, e);
    else if (!e && v->url.has_fragment && (!f.n || str_ieq(f, S("top"))))
        view_scroll(v, 0, 0);
}
