#include "controls.h"
#include "far.h"
#include "input.h"
#include "internal.h"

#define PLACE_MAX 64
#define LOAD_MS 3e4
#define SETTLE_MS 250
#define SETTLE_TRIES 20
#define KEEP_MAX 300

typedef struct Place {
    Atom id;
    int n;
    int path[PLACE_MAX];
} Place;

typedef struct Field {
    Place at;
    ControlType type;
    Str name;
    Str text;
    bool on, half, by_user;
    bool filled, set;
} Field;

typedef struct Scroller {
    Place at;
    f32 x, y;
    bool set;
} Scroller;

struct PageState {
    Browser* b;
    Url url;
    VEC(Entry) hist;
    int cur, tries;
    u32 step, sandbox;
    Str name, referrer;
    Map session;
    VEC(Field) fields;
    VEC(Scroller) scrollers;
    f32 x, y, last_x, last_y;
    Color ground;
};

/**
 * Tell whether a document has loaded, or had the time to: some pages load without an end.
 * @param v (const View*)
 * @return (bool)
 */
static bool loaded(const View* v) { return !view_incomplete(v) || now_ms() - v->t0 > LOAD_MS; }

/**
 * Tell whether the tab of a page draws no frames and has rare timers: it is out of sight and has
 * loaded.
 * @param p (Page*)
 * @return (bool)
 */
bool page_rests(Page* p) {
    const Page* top = p ? root_of(p) : NULL;
    return top && top->hidden && !top->dead && loaded(top->v);
}

/**
 * Tell whether something in the documents that are here needs the tab to keep the pace of its
 * timers: it plays something, or holds a call.
 * @param p (Page*)
 * @return (bool)
 */
bool page_holds_pace(Page* p) {
    Page* top = p ? root_of(p) : NULL;
    if (!top || top->dead)
        return false;
    bool on     = page_media_live(top);
    ViewList vs = {0};
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n && !on; i++)
        on = live(vs.p[i]) && vs.p[i]->web && web_rtc_calls(vs.p[i]->web);
    vec_free(&vs);
    return on;
}

/**
 * Tell whether the timers of a tab keep their pace out of sight, also for what another process of
 * the tab does.
 * @param p (Page*)
 * @return (bool)
 */
bool page_keeps_pace(Page* p) { return p && (root_of(p)->paced || page_holds_pace(p)); }

/**
 * Page host: a page nobody looks at asks in vain.
 * @param ud (void*)
 * @param kind (int)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @return (int)
 */
static int no_dialog(void* ud, int kind, Str msg, Str deflt, Buf* out) {
    UNUSED(ud);
    UNUSED(kind);
    UNUSED(msg);
    UNUSED(deflt);
    UNUSED(out);
    return 0;
}

/**
 * Tell a tab whether anybody can see it.
 * @param p (Page*)
 * @param shown (bool)
 * @return (void)
 */
void page_show(Page* p, bool shown) {
    if (!p || p->dead || is_inner(p) || p->hidden == !shown)
        return;
    engine_enter(p->b);
    p->hidden = !shown;
    far_view(p);
    p->next_frame = 0;
    ViewList vs   = {0};
    views_of(p, &vs);
    int (*dialog)(void*, int, Str, Str, Buf*) = p->h.dialog;
    if (!shown)
        p->h.dialog = no_dialog;
    for (size_t i = 0; i < vs.n; i++)
        if (live(vs.p[i]) && vs.p[i]->web) {
            web_dispatch_simple(vs.p[i]->web, &vs.p[i]->doc->n, S("visibilitychange"),
                                (EventInit){.bubbles = true});
            if (!shown && live(vs.p[i]))
                web_transition_over(vs.p[i]->web, S("the document is not visible"));
        }
    vec_free(&vs);
    p->h.dialog = dialog;
    if (shown && !p->dead)
        page_mark_dirty(p);
    if (!shown)
        parts_drop(p);
    engine_leave(p->b);
}

/**
 * Note where an element is; false when it could not be found there again.
 * @param e (const Element*)
 * @param out (Place*)
 * @return (bool)
 */
static bool place_of(const Element* e, Place* out) {
    *out = (Place){0};
    if (e->n.in_shadow || !e->n.in_document)
        return false;
    for (const Node* n = &e->n; n->parent; n = n->parent) {
        const Element* k = (const Element*)n;
        if (k->id && doc_by_id(n->doc, k->id) == k) {
            out->id = k->id;
            return true;
        }
        if (out->n == PLACE_MAX)
            return false;
        int i = 0;
        for (const Node* s = n->prev; s; s = s->prev)
            i += s->type == NODE_ELEMENT;
        out->path[out->n++] = i;
    }
    return true;
}

/**
 * Return the element at a place, or NULL.
 * @param d (Document*)
 * @param p (const Place*)
 * @return (Element*)
 */
static Element* place_find(Document* d, const Place* p) {
    Element* e = p->id ? doc_by_id(d, p->id) : NULL;
    if (p->id && !e)
        return NULL;
    for (int i = p->n; i-- > 0;) {
        e = el_first_child(e ? &e->n : &d->n);
        for (int k = p->path[i]; k > 0 && e; k--)
            e = el_next_sibling(e);
        if (!e)
            return NULL;
    }
    return e;
}

/**
 * Append the choices of a select, a digit for each option.
 * @param sel (Element*)
 * @param out (Buf*)
 * @return (bool) true when one of them is not what the markup says
 */
static bool choices_of(Element* sel, Buf* out) {
    bool touched = false;
    for (Element* o = select_next(sel, NULL); o; o = select_next(sel, o)) {
        buf_putc(out, option_selected(o) ? '1' : '0');
        const Control* c = o->data;
        touched |= c && c->on_dirty;
    }
    return touched;
}

/**
 * Tell whether a field holds what its markup does not, and append it.
 * @param e (Element*) a control
 * @param out (Buf*)
 * @return (bool)
 */
static bool field_changed(Element* e, Buf* out) {
    ControlType t    = control_type(e);
    const Control* c = e->data;
    if (!c)
        return false;
    if (t == CTL_SELECT)
        return choices_of(e, out);
    if (t == CTL_CHECKBOX || t == CTL_RADIO)
        return c->on_dirty && c->on != el_has(e, A_checked);
    if (t == CTL_FILE)
        return c->files.n > 0;
    if (!c->dirty || t == CTL_HIDDEN || t == CTL_OPTION ||
        !(control_is_text(t) || t == CTL_RANGE || t == CTL_COLOR))
        return false;
    buf_puts(out, control_shown(e));
    if (t != CTL_TEXTAREA)
        return !str_eq(buf_str(out), el_get(e, A_value));
    Buf was = {0};
    for (const Node* n = e->n.first; n; n = n->next)
        if (n->type == NODE_TEXT)
            buf_puts(&was, buf_str(&((const Text*)n)->data));
    bool same = str_eq(buf_str(&was), buf_str(out));
    buf_free(&was);
    return !same;
}

/**
 * Look at the fields below a node, shadow trees included, and keep the changed ones in s.
 * @param root (Node*)
 * @param s (PageState*) NULL: only look
 * @param used (bool) somebody has used the page, so what script-made fields hold may be theirs
 * @return (bool) false when one is changed that could not be brought back, or too many are
 */
static bool fields_keep(Node* root, PageState* s, bool used) {
    int changed = 0;
    for (Node* n = root; n; n = node_next(n, root)) {
        if (n->type != NODE_ELEMENT)
            continue;
        Element* e = (Element*)n;
        if (e->shadow && !fields_keep(e->shadow, NULL, used))
            return false;
        ControlType t = control_type(e);
        if (t == CTL_NONE || t == CTL_OPTION)
            continue;
        Buf text = {0};
        Field f  = {.type = t};
        if (field_changed(e, &text)) {
            const Control* c = e->data;
            bool back        = ++changed <= KEEP_MAX && n->from_source && t != CTL_FILE &&
                               t != CTL_PASSWORD && !c->secret && place_of(e, &f.at);
            if (!back && used) {
                buf_free(&text);
                return false;
            }
            if (s && back) {
                f.on      = c->on;
                f.half    = e->state & EL_INDETERMINATE;
                f.by_user = c->by_user;
                f.name    = own(el_get(e, A_name));
                f.text    = own(buf_str(&text));
                vec_push(&s->fields, f);
            }
        }
        buf_free(&text);
    }
    return true;
}

/**
 * Return the element a kept field belongs to, by place or else by type and name; NULL for none.
 * @param d (Document*)
 * @param f (const Field*)
 * @return (Element*)
 */
static Element* field_find(Document* d, const Field* f) {
    Element* e = place_find(d, &f->at);
    if (e && control_type(e) == f->type && str_eq(el_get(e, A_name), f->name))
        return e;
    if (!f->name.n || f->type == CTL_CHECKBOX || f->type == CTL_RADIO)
        return NULL;
    Element* only = NULL;
    for (Node* n = &d->n; n; n = node_next(n, &d->n)) {
        if (n->type != NODE_ELEMENT || control_type((Element*)n) != f->type ||
            !str_eq(el_get((Element*)n, A_name), f->name))
            continue;
        if (only)
            return NULL;
        only = (Element*)n;
    }
    return only;
}

/**
 * Give a field what it held.
 * @param e (Element*)
 * @param f (const Field*)
 * @return (bool) true when that changed it
 */
static bool field_fill(Element* e, const Field* f) {
    Buf now = {0};
    if (f->type == CTL_CHECKBOX || f->type == CTL_RADIO) {
        bool differs = control_checked(e) != f->on;
        if (differs)
            control_set_checked(e, f->on, true);
        el_set_state(e, EL_INDETERMINATE, f->half);
        return differs;
    }
    if (f->type == CTL_SELECT)
        choices_of(e, &now);
    else
        buf_puts(&now, control_shown(e));
    bool differs = !str_eq(buf_str(&now), f->text);
    if (differs && f->type != CTL_SELECT) {
        control_edited(e, f->text);
        control_of(e)->by_user = f->by_user;
    } else if (differs && now.n == f->text.n) {
        size_t i = 0;
        if (!el_has(e, A_multiple))
            select_set_index(e, (int)str_find_ch(f->text, '1'));
        else
            for (Element* o = select_next(e, NULL); o && i < f->text.n; o = select_next(e, o))
                option_set_selected(o, f->text.p[i++] == '1');
    }
    buf_free(&now);
    return differs;
}

/**
 * Fill the kept fields that are there.
 * @param v (View*)
 * @param s (PageState*)
 * @param tell (bool) fire input at them, so that scripts know; else they have yet to run
 * @return (void)
 */
static void fields_fill(View* v, PageState* s, bool tell) {
    bool acted = v->activation > 0;
    for (size_t i = 0; i < s->fields.n && live(v); i++) {
        Field* f   = &s->fields.p[i];
        Element* e = f->set ? NULL : field_find(v->doc, f);
        if (!e)
            continue;
        if (!f->filled || !acted)
            field_fill(e, f);
        f->filled = true;
        f->set    = tell;
        if (!tell)
            continue;
        keep(e);
        if (control_is_text(f->type))
            fire_input(v, e, "input", (Str){0}, "insertReplacementText");
        else
            fire(v, &e->n, "input", true, false);
        drop(e);
    }
}

/**
 * Keep how far the document and the scrolling boxes in it are scrolled.
 * @param v (View*)
 * @param s (PageState*)
 * @return (void)
 */
static void scrolls_keep(View* v, PageState* s) {
    s->x = v->sx;
    s->y = v->sy;
    for (u32 i = 0; i < v->cx; i++)
        for (const ElX* x = v->xs[i]; x; x = x->next) {
            Scroller k = {.x = x->sx, .y = x->sy};
            if (x->scrolled && (k.x != 0 || k.y != 0) && s->scrollers.n < KEEP_MAX &&
                place_of(x->el, &k.at))
                vec_push(&s->scrollers, k);
        }
}

/**
 * Scroll to where the page was, as far as it goes.
 * @param v (View*)
 * @param s (PageState*)
 * @return (bool) true when there is nothing more to do
 */
static bool scrolls_set(View* v, PageState* s) {
    bool all = true;
    if (v->sx != s->last_x || v->sy != s->last_y) {
        s->x = v->sx;
        s->y = v->sy;
    } else if (v->sx != s->x || v->sy != s->y) {
        view_scroll(v, s->x, s->y);
        s->last_x = v->sx;
        s->last_y = v->sy;
        all       = v->sx == s->x && v->sy == s->y;
    }
    for (size_t i = 0; i < s->scrollers.n && live(v); i++) {
        Scroller* k = &s->scrollers.p[i];
        Element* e  = k->set ? NULL : place_find(v->doc, &k->at);
        if (e) {
            page_scroll_element(v->p, e, k->x, k->y, false);
            const ElX* x = elx(v, e, false);
            k->set       = x && fabsf(x->sx - k->x) < 1 && fabsf(x->sy - k->y) < 1;
        }
        all = all && k->set;
    }
    return all;
}

/**
 * Return the color that is seen behind a document: of its root or body, or of the canvas.
 * @param v (View*)
 * @return (Color)
 */
static Color ground_of(View* v) {
    const Element* from[] = {doc_element(v->doc), doc_body(v->doc)};
    for (size_t i = 0; i < ARRAY_LEN(from); i++) {
        const ComputedStyle* cs = from[i] ? from[i]->style : NULL;
        if (cs && cs->bg_color.a >= 1)
            return cs->bg_color;
    }
    return base_color(v);
}

/**
 * Return the address a page had when it fell asleep, for as long as it is waking up.
 * @param p (const Page*)
 * @return (const Url*) or NULL
 */
const Url* waking_from(const Page* p) { return p->waking ? &p->waking->url : NULL; }

/**
 * Return the color a page had when it fell asleep, for as long as it is waking up.
 * @param p (const Page*)
 * @return (const Color*) NULL when it is not known
 */
const Color* waking_ground(const Page* p) {
    return p->waking && p->waking->ground.a > 0 ? &p->waking->ground : NULL;
}

/**
 * Free what a page left behind when it fell asleep.
 * @param s (PageState*) or NULL
 * @return (void)
 */
void page_state_free(PageState* s) {
    if (!s)
        return;
    for (size_t i = 0; i < s->hist.n; i++)
        entry_free(&s->hist.p[i]);
    for (size_t i = 0; i < s->fields.n; i++) {
        drop_own(&s->fields.p[i].name);
        drop_own(&s->fields.p[i].text);
    }
    if (s->b)
        web_session_end(s->b->rt, (Page*)(void*)s);
    far_notes_free(&s->session);
    vec_free(&s->hist);
    vec_free(&s->fields);
    vec_free(&s->scrollers);
    drop_own(&s->name);
    drop_own(&s->referrer);
    url_free(&s->url);
    free(s);
}

/**
 * Tell whether v is the document that the state of its page is about.
 * @param v (const View*)
 * @return (bool)
 */
static bool awaited(const View* v) {
    const Page* p = v->p;
    if (is_inner(p) || !p->waking || v->is_error || page_entry(v->p)->step != p->waking->step)
        return false;
    const Url *a = &v->url, *b = &p->waking->url;
    return str_eq(a->scheme, b->scheme) && str_eq(a->host, b->host) && a->port == b->port &&
           str_eq(a->path, b->path);
}

/**
 * The document of a page that wakes up is parsed: fill its fields before its scripts look at them.
 * @param v (View*)
 * @return (void)
 */
void waking_parsed(View* v) {
    if (awaited(v))
        fields_fill(v, v->p->waking, false);
}

/**
 * Task: put the rest of a page that wakes up in its place, and look again later if some is missing.
 * @param v (View*)
 * @param t (Task*) or NULL
 * @return (void)
 */
static void settle(View* v, Task* t) {
    UNUSED(t);
    if (!live(v) || !v->p->waking)
        return;
    PageState* s = v->p->waking;
    if (!awaited(v)) {
        v->p->waking = NULL;
        page_state_free(s);
        return;
    }
    v->p->waking = NULL;
    fields_fill(v, s, true);
    bool done = !live(v) || scrolls_set(v, s);
    for (size_t i = 0; i < s->fields.n; i++)
        done = done && s->fields.p[i].set;
    if (done || !live(v) || ++s->tries >= SETTLE_TRIES) {
        page_state_free(s);
        return;
    }
    v->p->waking = s;
    view_post(v, settle, NULL, (Str){0}, SETTLE_MS);
}

/**
 * The document of a page has loaded: finish waking up, unless this is another document.
 * @param v (View*)
 * @return (void)
 */
void waking_loaded(View* v) {
    Page* p = v->p;
    if (is_inner(p) || !p->waking || v->is_error)
        return;
    p->waking->last_x = v->sx;
    p->waking->last_y = v->sy;
    settle(v, NULL);
}

/**
 * Tell whether a document or one below it has something under way or unsaved that sleep would lose.
 * @param p (Page*)
 * @param used (bool)
 * @return (bool)
 */
static bool must_stay(Page* p, bool used) {
    View* v        = p->v;
    const Entry* e = page_entry(p);
    if (p->nav || !loaded(v) || v->opened || e->body.n ||
        (e->method.n && !str_eq(e->method, S("GET"))) || str_eq(v->url.scheme, S("blob")))
        return true;
    if (rich_edited(v) || pdf_view_changed(v))
        return true;
    for (const Req* q = v->reqs; q; q = q->next)
        if (q->sends)
            return true;
    if (is_inner(p)) {
        PageState none = {0};
        bool ok        = fields_keep(&v->doc->n, &none, false);
        bool held      = !ok || none.fields.n;
        for (size_t i = 0; i < none.fields.n; i++) {
            drop_own(&none.fields.p[i].name);
            drop_own(&none.fields.p[i].text);
        }
        vec_free(&none.fields);
        if (held && used)
            return true;
    } else if (!fields_keep(&v->doc->n, NULL, used))
        return true;
    for (size_t i = 0; i < p->frames.n; i++)
        if (must_stay(p->frames.p[i], used))
            return true;
    return false;
}

/**
 * Tell whether a field below a node, shadow trees included, holds what the user has typed or
 * chosen.
 * @param root (Node*)
 * @return (bool)
 */
static bool fields_typed(Node* root) {
    bool typed = false;
    Buf text   = {0};
    for (Node* n = root; n && !typed; n = node_next(n, root)) {
        Element* e = n->type == NODE_ELEMENT ? (Element*)n : NULL;
        if (!e)
            continue;
        typed         = e->shadow && fields_typed(e->shadow);
        ControlType t = control_type(e);
        if (typed || t == CTL_NONE || t == CTL_OPTION)
            continue;
        const Control* c = e->data;
        text.n           = 0;
        typed            = c && c->by_user && field_changed(e, &text);
    }
    buf_free(&text);
    return typed;
}

/**
 * Tell whether a page or a frame of it holds what the user has typed or chosen.
 * @param p (Page*)
 * @return (bool)
 */
bool page_typed(Page* p) {
    if (p && !p->dead && p->far)
        return far_typed(p);
    if (!p || p->dead || !p->v)
        return false;
    bool typed = rich_edited(p->v) || fields_typed(&p->v->doc->n);
    for (size_t i = 0; i < p->frames.n && !typed; i++)
        typed = page_typed(p->frames.p[i]);
    return typed;
}

/**
 * Tell whether a sleeping tab holds what the user has typed or chosen.
 * @param s (const PageState*) or NULL
 * @return (bool)
 */
bool page_state_typed(const PageState* s) {
    for (size_t i = 0; s && i < s->fields.n; i++)
        if (s->fields.p[i].by_user)
            return true;
    return false;
}

/**
 * Tell whether a tab could be freed and come back without a loss; its beforeunload handlers run.
 * @param p (Page*)
 * @return (bool)
 */
bool page_may_sleep(Page* p) {
    if (!p || p->dead || is_inner(p) || p->b->depth || p->opener || p->popup || p->waking ||
        p->go_set)
        return false;
    for (size_t i = 0; i < p->b->pages.n; i++)
        if (p->b->pages.p[i]->opener && root_of(p->b->pages.p[i]->opener) == p)
            return false;
    if (p->far && (far_typed(p) || far_attends(p)))
        return false;
    if (page_attends(p) || must_stay(p, page_last_activation(p) != 0))
        return false;
    int (*dialog)(void*, int, Str, Str, Buf*) = p->h.dialog;
    p->h.dialog                               = no_dialog;
    bool ok                                   = page_may_leave(p);
    p->h.dialog                               = dialog;
    return ok;
}

/**
 * Free a tab for which page_may_sleep was true just now, and return what it needs to come back.
 * @param p (Page*)
 * @return (PageState*)
 */
PageState* page_sleep(Page* p) {
    Browser* b   = p->b;
    PageState* s = xcalloc(1, sizeof *s);
    engine_enter(b);
    history_save_scroll(p);
    if (p->far)
        formstate_save(p);
    far_drop(p);
    page_keep_site(p);
    p->h       = (PageHost){0};
    p->closing = true;
    fields_keep(&p->v->doc->n, s, false);
    scrolls_keep(p->v, s);
    view_unload_events(p->v, false);
    s->b        = b;
    s->cur      = p->cur;
    s->step     = page_entry(p)->step;
    s->sandbox  = p->sandbox;
    s->name     = own(p->name);
    s->referrer = own(p->v->referrer);
    s->ground   = ground_of(p->v);
    url_copy(&p->v->url, &s->url);
    for (size_t i = 0; i < p->hist.n; i++) {
        p->hist.p[i].doc = 0;
        vec_push(&s->hist, p->hist.p[i]);
    }
    p->cur    = 0;
    p->hist.n = 0;
    vec_push(&p->hist, (Entry){.url = own(S("about:blank"))});
    web_session_move(b->rt, p, (Page*)(void*)s);
    s->session = p->session;
    p->session = (Map){0};
    page_drop(p);
    engine_leave(b);
    return s;
}

/**
 * Load in a new tab what a sleeping one showed, with its history, fields and scroll positions.
 * @param p (Page*) made by page_new just now
 * @param s (PageState*) taken
 * @return (void)
 */
void page_wake(Page* p, PageState* s) {
    engine_enter(p->b);
    for (size_t i = 0; i < p->hist.n; i++)
        entry_free(&p->hist.p[i]);
    p->hist.n = 0;
    for (size_t i = 0; i < s->hist.n; i++)
        vec_push(&p->hist, s->hist.p[i]);
    s->hist.n  = 0;
    p->cur     = s->cur;
    p->step    = s->step;
    p->sandbox = s->sandbox;
    p->waking  = s;
    set_own(&p->name, s->name);
    set_own(&p->v->referrer, s->referrer);
    web_session_move(p->b->rt, (Page*)(void*)s, p);
    p->session = s->session;
    s->session = (Map){0};
    history_load(p);
    engine_leave(p->b);
}

/**
 * Tell whether an address belongs in the session file: loading it does nothing but show a page.
 * @param url (Str)
 * @return (bool)
 */
static bool on_disk(Str url) {
    return str_starts(url, S("http:")) || str_starts(url, S("https:")) ||
           str_starts(url, S("file:"));
}

/**
 * List up to cap entries around the current one that a URL alone can bring back.
 * @param hist (const Entry*)
 * @param n (int)
 * @param cur (int)
 * @param out (PageStop*) strings are borrowed
 * @param cap (int) at least 1
 * @param at (int*) index in out of the current one, -1 when it is left out
 * @return (int)
 */
static int trail(const Entry* hist, int n, int cur, PageStop* out, int cap, int* at) {
    int from = CLAMP(cur - cap / 2, 0, MAX(0, n - cap)), k = 0;
    *at = -1;
    for (int i = from; i < n && k < cap; i++) {
        const Entry* e = &hist[i];
        if (e->has_html || e->body.n || (e->method.n && !str_eq(e->method, S("GET"))) ||
            !on_disk(e->url))
            continue;
        if (i == cur)
            *at = k;
        out[k++] = (PageStop){e->url, e->sx, e->sy};
    }
    return k;
}

/**
 * List the history of a tab for the session file, as trail() does.
 * @param p (Page*)
 * @param out (PageStop*)
 * @param cap (int)
 * @param at (int*)
 * @return (int)
 */
int page_trail(Page* p, PageStop* out, int cap, int* at) {
    history_save_scroll(p);
    return trail(p->hist.p, (int)p->hist.n, p->cur, out, cap, at);
}

/**
 * List the history of a sleeping tab for the session file, as trail() does.
 * @param s (const PageState*)
 * @param out (PageStop*)
 * @param cap (int)
 * @param at (int*)
 * @return (int)
 */
int page_state_trail(const PageState* s, PageStop* out, int cap, int* at) {
    return trail(s->hist.p, (int)s->hist.n, s->cur, out, cap, at);
}

/**
 * Do what page_trail_erase does for a sleeping tab.
 * @param s (PageState*)
 * @return (void)
 */
void page_state_trail_erase(PageState* s) {
    engine_enter(s->b);
    for (int i = 0; i < (int)s->hist.n; i++)
        if (i != s->cur)
            entry_free(&s->hist.p[i]);
    if (s->hist.n) {
        s->hist.p[0] = s->hist.p[s->cur];
        s->hist.n    = 1;
    }
    s->cur = 0;
    engine_leave(s->b);
}

/**
 * Make the state of a tab from a history that was listed before; NULL when that is empty or
 * damaged.
 * @param b (Browser*)
 * @param stops (const PageStop*)
 * @param n (int)
 * @param at (int) index of the current one
 * @return (PageState*)
 */
PageState* page_state_new(Browser* b, const PageStop* stops, int n, int at) {
    Url u;
    if (n <= 0 || at < 0 || at >= n || !url_parse(stops[at].url, NULL, &u))
        return NULL;
    for (int i = 0; i < n; i++)
        if (!on_disk(stops[i].url)) {
            url_free(&u);
            return NULL;
        }
    PageState* s = xcalloc(1, sizeof *s);
    s->url       = u;
    s->b         = b;
    s->cur       = at;
    for (int i = 0; i < n; i++)
        vec_push(&s->hist, (Entry){.url    = own(stops[i].url),
                                   .method = own(S("GET")),
                                   .step   = (u32)i + 1,
                                   .sx     = stops[i].x,
                                   .sy     = stops[i].y});
    s->step = (u32)at + 1;
    s->x    = stops[at].x;
    s->y    = stops[at].y;
    return s;
}
