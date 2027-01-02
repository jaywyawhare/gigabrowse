#include "internal.h"
#include "far.h"

typedef struct Import {
    SheetX* x;
    Sheet* into;
    int index, depth;
    Str url;
    Req* q;
    struct Import* next;
} Import;

struct SheetX {
    Element* el;
    View* v;
    Sheet* sheet;
    Req* q;
    Import* imports;
    Str url;
    int* blocks;
    const char* enc;
    bool link, dirty, loading, failed, no_event;
    bool asks;
    bool by_world;
    bool alternate;
};

#define MAX_IMPORT_DEPTH 10

/**
 * Tell whether a list separated by whitespace has the word want, ignoring case.
 * @param list (Str)
 * @param want (Str)
 * @return (bool)
 */
static bool has_token(Str list, Str want) {
    for (size_t i = 0; i < list.n;) {
        while (i < list.n && ch_ws((u8)list.p[i]))
            i++;
        size_t j = i;
        while (j < list.n && !ch_ws((u8)list.p[j]))
            j++;
        if (j > i && str_ieq(str_sub(list, i, j), want))
            return true;
        i = j;
    }
    return false;
}

/**
 * Tell whether a MIME type is text/css or empty.
 * @param t (Str)
 * @return (bool)
 */
static bool css_type(Str t) {
    ptrdiff_t s = str_find_ch(t, ';');
    t           = str_trim(s < 0 ? t : str_sub(t, 0, (size_t)s));
    return !t.n || str_ieq(t, S("text/css"));
}

/**
 * Tell whether a <link> loads a style sheet.
 * @param e (const Element*)
 * @return (bool)
 */
bool link_is_sheet(const Element* e) {
    return has_token(el_get(e, A_rel), S("stylesheet")) && el_get(e, A_href).n &&
           css_type(el_get(e, A_type)) && !el_has(e, A_disabled);
}

/**
 * Tell whether a media query list matches the viewport now; an empty one does.
 * @param v (View*)
 * @param media (Str)
 * @return (bool)
 */
static bool media_on(View* v, Str media) {
    f32 w, h, d;
    page_viewport(v->p, &w, &h, &d);
    return !media.n || media_matches(media, &(MediaEnv){.width          = w,
                                                        .height         = h,
                                                        .dpr            = d,
                                                        .dark           = view_prefers_dark(v),
                                                        .reduced_motion = v->p->b->less_motion,
                                                        .more_contrast  = v->p->b->more_contrast,
                                                        .hover          = true,
                                                        .fine_pointer   = true,
                                                        .page_zoom      = v->p->zoom,
                                                        .device_w       = page_screen(v->p).x,
                                                        .device_h       = page_screen(v->p).y});
}

/**
 * Tell what waits for a sheet: scripts and rendering for one that the parser found, rendering alone
 * for one that a script puts in the head with blocking=render, nothing for others.
 * @param x (const SheetX*)
 * @return (int*) the count of its view, or NULL
 */
static int* held_up(const SheetX* x) {
    View* v = x->v;
    if (v->stage != ST_PARSING || !media_on(v, el_get(x->el, A_media)))
        return NULL;
    return x->el->n.from_source ? &v->css_block : x->asks ? &v->css_hold : NULL;
}

/**
 * Nothing waits for a sheet any more.
 * @param x (SheetX*)
 * @return (void)
 */
static void let_go(SheetX* x) {
    if (x->blocks && *x->blocks > 0)
        --*x->blocks;
    x->blocks = NULL;
}

/**
 * Mark a sheet as loading.
 * @param x (SheetX*)
 * @return (void)
 */
static void begin(SheetX* x) {
    if (x->loading)
        return;
    x->loading = true;
    x->failed  = false;
    x->blocks  = held_up(x);
    if (x->blocks)
        ++*x->blocks;
}

/**
 * End the load of a sheet when nothing is outstanding, and fire load or error.
 * @param x (SheetX*)
 * @return (void)
 */
static void settle(SheetX* x) {
    if (!x->loading || x->q || x->imports)
        return;
    x->loading = false;
    let_go(x);
    if (!x->no_event && live(x->v))
        view_fire(x->v, x->el, x->failed ? "error" : "load");
}

static void load_imports(SheetX* x, Sheet* s, int depth);

/**
 * Pick a sheet's encoding: the response's, else its @charset rule, else that of what asked for it.
 * @param q (const Req*)
 * @param env (const char*)
 * @return (const char*)
 */
static const char* sheet_encoding(const Req* q, const char* env) {
    const char* enc  = enc_of_type(q->type);
    const Str body   = buf_str(&q->body);
    const Str opener = S("@charset \"");
    if (enc || !str_starts(body, opener))
        return enc ? enc : env;
    size_t end = opener.n;
    while (end < body.n && end < 1024 && body.p[end] != '"')
        end++;
    if (end + 1 >= body.n || body.p[end] != '"' || body.p[end + 1] != ';')
        return env;
    enc = enc_for_label(str_sub(body, opener.n, end));
    if (!enc)
        return env;
    return str_starts(str_c(enc), S("UTF-16")) ? "UTF-8" : enc;
}

/**
 * Attach an imported sheet to its rule and load what it imports in turn.
 * @param q (Req*)
 * @param err (const char*)
 * @return (void)
 */
static void import_done(Req* q, const char* err) {
    Import* m = q->ud;
    SheetX* x = m->x;
    m->q      = NULL;
    for (Import** p = &x->imports; *p; p = &(*p)->next)
        if (*p == m) {
            *p = m->next;
            break;
        }
    if (req_ok(q, err) && live(x->v) && css_type(q->type)) {
        Buf b = {0};
        decode_text(buf_str(&q->body), sheet_encoding(q, x->enc ? x->enc : x->v->enc), &b);
        Sheet* s =
            sheet_parse_q(buf_str(&b), q->url, ORIGIN_AUTHOR, x->v->doc->quirks == QUIRKS_YES);
        buf_free(&b);
        sheet_set_foreign(s, q->opaque);
        sheet_set_href(s, m->url);
        sheet_set_import(m->into, m->index, s);
        x->v->force = true;
        load_imports(x, s, m->depth + 1);
        sheet_unref(s);
    } else
        x->failed = true;
    sheet_unref(m->into);
    drop_own(&m->url);
    free(m);
    settle(x);
}

/**
 * Request everything a sheet imports, down to MAX_IMPORT_DEPTH.
 * @param x (SheetX*)
 * @param s (Sheet*)
 * @param depth (int)
 * @return (void)
 */
static void load_imports(SheetX* x, Sheet* s, int depth) {
    Str url, media;
    if (depth > MAX_IMPORT_DEPTH)
        return;
    for (int i = 0; i < 1000 && sheet_next_import(s, i, &url, &media); i++) {
        if (!url.n)
            continue;
        Import* m = xcalloc(1, sizeof *m);
        *m        = (Import){.x = x, .into = s, .index = i, .depth = depth, .next = x->imports};
        m->url    = own(url);
        sheet_ref(s);
        x->imports = m;
        m->q       = req_start(x->v,
                               &(ReqOpts){.url      = url,
                                          .dest     = S("style"),
                                          .mode     = MODE_NO_CORS,
                                          .cred     = CRED_INCLUDE,
                                          .priority = 8,
                                          .blocks   = true},
                               import_done, m);
    }
}

/**
 * Cancel all requests of a sheet and stop it from blocking.
 * @param x (SheetX*)
 * @return (void)
 */
static void unload(SheetX* x) {
    if (x->q) {
        Req* q = x->q;
        x->q   = NULL;
        req_cancel(q);
    }
    while (x->imports) {
        Import* m  = x->imports;
        x->imports = m->next;
        req_cancel(m->q);
        sheet_unref(m->into);
        drop_own(&m->url);
        free(m);
    }
    let_go(x);
    x->loading = false;
}

/**
 * Tell whether a <link> has an alternate sheet, which stays off until the page enables it.
 * @param x (const SheetX*)
 * @return (bool)
 */
static bool alternate_off(const SheetX* x) {
    return x->link && has_token(el_get(x->el, A_rel), S("alternate")) && el_get(x->el, A_title).n &&
           !elx(x->v, x->el, true)->link_on;
}

/**
 * Parse css as the sheet of an element, replacing the old one, and load its imports.
 * @param x (SheetX*)
 * @param css (Str)
 * @param base (Str)
 * @return (void)
 */
static void take(SheetX* x, Str css, Str base) {
    prof_enter(PROF_SHEETS);
    Sheet* s = sheet_parse_q(css, base, ORIGIN_AUTHOR, x->v->doc->quirks == QUIRKS_YES);
    prof_leave();
    sheet_set_owner(s, x->el);
    if (el_get(x->el, A_media).n)
        sheet_set_media(s, el_get(x->el, A_media));
    x->alternate = alternate_off(x);
    sheet_set_disabled(s, x->alternate);
    if (x->sheet) {
        sheet_set_owner(x->sheet, NULL);
        sheet_unref(x->sheet);
    }
    x->sheet          = s;
    x->v->order_dirty = x->v->sheets_dirty = true;
    load_imports(x, s, 1);
}

/**
 * Tell whether a sheet may do without the right type: old pages may leave it out for their own
 * files.
 * @param v (const View*)
 * @param q (const Req*)
 * @return (bool)
 */
static bool untyped_ok(const View* v, const Req* q) {
    Url u;
    if (v->doc->quirks != QUIRKS_YES || q->nosniff || !url_parse(q->url, NULL, &u))
        return false;
    Site* from    = site_of_url(&u);
    const bool ok = site_same(from, v->site);
    site_unref(from);
    url_free(&u);
    return ok;
}

/**
 * Take in the response of a <link>: check its type, decode and parse it.
 * @param q (Req*)
 * @param err (const char*)
 * @return (void)
 */
static void link_done(Req* q, const char* err) {
    SheetX* x = q->ud;
    x->q      = NULL;
    if (!live(x->v))
        return;
    bool ok   = req_ok(q, err) && (css_type(q->type) || untyped_ok(x->v, q));
    x->failed = !ok;
    if (ok) {
        Buf b            = {0};
        const char* hint = enc_for_label(el_get(x->el, A_charset));
        x->enc           = sheet_encoding(q, hint ? hint : x->v->enc);
        decode_text(buf_str(&q->body), x->enc, &b);
        take(x, buf_str(&b), q->url);
        sheet_set_foreign(x->sheet, q->opaque);
        sheet_set_href(x->sheet, x->url);
        buf_free(&b);
    } else
        LOGI("engine", "style sheet %.*s: %s", STR_ARG(q->url), err ? err : "bad status or type");
    settle(x);
}

/**
 * Load or parse the sheet of an element again, or remove it when it no longer applies.
 * @param x (SheetX*)
 * @return (void)
 */
static void refresh(SheetX* x) {
    Element* e = x->el;
    View* v    = x->v;
    x->dirty   = false;
    bool on    = e->n.in_document && e->n.doc == v->doc &&
                 (x->link ? link_is_sheet(e)
                          : !el_get(e, A_type).n || str_ieq(el_get(e, A_type), S("text/css")));
    if (!on) {
        unload(x);
        drop_own(&x->url);
        if (x->sheet) {
            sheet_set_owner(x->sheet, NULL);
            sheet_unref(x->sheet);
            x->sheet       = NULL;
            v->order_dirty = true;
        }
        return;
    }
    x->failed = false;
    if (!x->link && v->csp && !x->by_world) {
        Buf b = {0};
        for (Node* n = e->n.first; n; n = n->next)
            if (is_text(n))
                buf_puts(&b, buf_str(&as_text(n)->data));
        bool ok = !b.n || page_csp_inline(v->p, CSP_INLINE_STYLE, e, buf_str(&b));
        buf_free(&b);
        if (!ok) {
            unload(x);
            if (x->sheet) {
                sheet_set_owner(x->sheet, NULL);
                sheet_unref(x->sheet);
                x->sheet       = NULL;
                v->order_dirty = true;
            }
            return;
        }
    }
    if (!x->link) {
        Buf b = {0};
        for (Node* n = e->n.first; n; n = n->next)
            if (is_text(n))
                buf_puts(&b, buf_str(&as_text(n)->data));
        unload(x);
        x->no_event = false;
        begin(x);
        take(x, buf_str(&b), v->doc->base_url);
        buf_free(&b);
        settle(x);
        return;
    }
    Arena a = {0};
    Str u   = view_url_of(v, &a, el_get(e, A_href));
    if (!u.p) {
        unload(x);
        x->failed = x->loading = true;
        settle(x);
    } else if (!str_eq(u, x->url) || (!x->sheet && !x->loading)) {
        unload(x);
        set_own(&x->url, u);
        begin(x);
        ReqOpts o = {.url       = u,
                     .dest      = S("style"),
                     .integrity = el_get(e, A_integrity),
                     .policy    = el_get(e, A_referrerpolicy),
                     .blocks    = true,
                     .priority  = x->blocks ? 9 : 2,
                     .el        = e};
        cors_attr(v, e, false, &o);
        x->q = req_start(v, &o, link_done, x);
    } else if (x->sheet) {
        sheet_set_media(x->sheet, el_get(e, A_media));
        if (x->alternate != alternate_off(x)) {
            x->alternate = !x->alternate;
            sheet_set_disabled(x->sheet, x->alternate);
            v->order_dirty = true;
        }
    }
    arena_free(&a);
}

/**
 * The element came, went or changed.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
void sheet_el_changed(View* v, Element* e) {
    ElX* x = elx(v, e, e->n.in_document);
    if (!x)
        return;
    if (!x->sheet) {
        if (!e->n.in_document)
            return;
        x->sheet       = xcalloc(1, sizeof *x->sheet);
        x->sheet->el   = e;
        x->sheet->v    = v;
        x->sheet->link = e->tag == T_link;
        x->sheet->asks = has_token(el_get(e, ATOM("blocking")), S("render")) && !doc_body(v->doc);
        vec_push(&v->sheets, x->sheet);
    }
    x->sheet->dirty = v->sheets_dirty = true;
    x->sheet->by_world                = v->p && web_in_world(v->p->b->rt);
}

/**
 * Free the sheet of an element that dies.
 * @param v (View*)
 * @param x (SheetX*)
 * @return (void)
 */
void sheet_el_gone(View* v, SheetX* x) {
    for (size_t i = 0; i < v->sheets.n; i++)
        if (v->sheets.p[i] == x) {
            vec_remove(&v->sheets, i);
            break;
        }
    unload(x);
    if (x->sheet) {
        if (!v->dead)
            sheet_set_owner(x->sheet, NULL);
        sheet_unref(x->sheet);
        v->order_dirty = v->sheets_dirty = true;
    }
    drop_own(&x->url);
    free(x);
}

/**
 * Return the adopted sheets of a document or shadow root, or NULL.
 * @param v (View*)
 * @param scope (Node*)
 * @return (struct Adopted*)
 */
static struct Adopted* adopted_of(View* v, Node* scope) {
    for (size_t i = 0; i < v->adopted.n; i++)
        if (v->adopted.p[i].scope == scope)
            return &v->adopted.p[i];
    return NULL;
}

/**
 * Store up to cap adopted sheets of a scope and return how many there are.
 * @param p (Page*)
 * @param scope (Node*)
 * @param out (Sheet**)
 * @param cap (int)
 * @return (int)
 */
int page_adopted_sheets(Page* p, Node* scope, Sheet** out, int cap) {
    const struct Adopted* a = p->v ? adopted_of(p->v, scope) : NULL;
    const int n             = a ? (int)a->s.n : 0;
    for (int i = 0; i < n && i < cap; i++)
        out[i] = a->s.p[i];
    return n;
}

/**
 * Tell whether a sheet belongs to the tree of scope, a document or shadow root.
 * @param x (const SheetX*)
 * @param scope (Node*)
 * @return (bool)
 */
static bool in_scope(const SheetX* x, Node* scope) {
    return x->sheet && x->el->n.in_document && node_root(&x->el->n) == scope;
}

typedef VEC(SheetX*) XList;

enum { USER_SHEETS = 8 };

/**
 * Append the sheets of a scope in tree order of their elements.
 * @param v (View*)
 * @param scope (Node*)
 * @param out (XList*)
 * @return (void)
 */
static void owners(View* v, Node* scope, XList* out) {
    for (size_t i = 0; i < v->sheets.n; i++) {
        SheetX* x = v->sheets.p[i];
        if (!in_scope(x, scope))
            continue;
        size_t k = out->n;
        while (k && node_compare_position(&out->p[k - 1]->el->n, &x->el->n) & 2)
            k--;
        vec_insert(out, k, x);
    }
}

/**
 * Give the style engine the sheets of a scope in cascade order, adopted ones last.
 * @param v (View*)
 * @param scope (Node*)
 * @return (void)
 */
static void set_scope(View* v, Node* scope) {
    XList xs        = {0};
    VEC(Sheet*) all = {0};
    owners(v, scope, &xs);
    Page* top = v->p ? root_of(v->p) : NULL;
    if (top && top->v && top->h.user_sheets) {
        Sheet* user[USER_SHEETS];
        const bool main = top->v == v && !top->root && scope == &v->doc->n;
        const int n = top->h.user_sheets(top->h.ud, top->v->doc->url, main, user, ARRAY_LEN(user));
        for (int i = 0; i < n; i++)
            vec_push(&all, user[i]);
    }
    for (size_t i = 0; i < v->injected.n; i++)
        if (scope == &v->doc->n || v->injected.p[i].user)
            vec_push(&all, v->injected.p[i].s);
    for (size_t i = 0; i < xs.n; i++)
        vec_push(&all, xs.p[i]->sheet);
    struct Adopted* a = adopted_of(v, scope);
    if (a)
        for (size_t i = 0; i < a->s.n; i++)
            vec_push(&all, a->s.p[i]);
    prof_enter(PROF_SHEETS);
    if (top && top->v && top->h.common_sheet && scope == &v->doc->n)
        style_set_common(v->se, top->h.common_sheet(top->h.ud, top->v->doc->url));
    style_set_sheets(v->se, scope, all.p, (int)all.n);
    prof_leave();
    vec_free(&xs);
    vec_free(&all);
}

/**
 * Remember a shadow root that has sheets.
 * @param v (View*)
 * @param scope (Node*)
 * @return (void)
 */
static void note_scope(View* v, Node* scope) {
    if (!scope || !scope->is_shadow_root)
        return;
    for (size_t i = 0; i < v->scoped.n; i++)
        if (v->scoped.p[i] == scope)
            return;
    vec_push(&v->scoped, scope);
}

/**
 * Load changed sheets and hand the style engine the new set.
 * @param v (View*)
 * @return (void)
 */
void sheets_flush(View* v) {
    if (!v->sheets_dirty || v->dead)
        return;
    if (v->base_dirty)
        view_update_base(v);
    v->sheets_dirty = false;
    for (size_t i = 0; i < v->sheets.n; i++)
        if (v->sheets.p[i]->dirty)
            refresh(v->sheets.p[i]);
    v->sheets_dirty = false;
    if (!v->order_dirty)
        return;
    v->order_dirty = false;
    for (size_t i = 0; i < v->sheets.n; i++)
        if (v->sheets.p[i]->sheet && v->sheets.p[i]->el->n.in_shadow &&
            v->sheets.p[i]->el->n.in_document)
            note_scope(v, node_root(&v->sheets.p[i]->el->n));
    set_scope(v, &v->doc->n);
    for (size_t i = 0; i < v->scoped.n; i++)
        set_scope(v, v->scoped.p[i]);
    v->force = true;
}

/**
 * Free the adopted sheets, lists and fonts of a document.
 * @param v (View*)
 * @return (void)
 */
void sheets_free(View* v) {
    for (size_t i = 0; i < v->adopted.n; i++) {
        for (size_t k = 0; k < v->adopted.p[i].s.n; k++)
            sheet_unref(v->adopted.p[i].s.p[k]);
        vec_free(&v->adopted.p[i].s);
    }
    vec_free(&v->adopted);
    for (size_t i = 0; i < v->injected.n; i++)
        sheet_unref(v->injected.p[i].s);
    vec_free(&v->injected);
    vec_free(&v->scoped);
    vec_free(&v->sheets);
    vec_free(&v->fonts);
    for (size_t i = 0; i < v->font_cache.cap; i++)
        if (v->font_cache.ents[i].used && v->font_cache.ents[i].val)
            font_unref(v->font_cache.ents[i].val);
    map_free(&v->font_cache);
}

/**
 * Return the sheet of a style or link element, or NULL.
 * @param p (Page*)
 * @param owner (Element*)
 * @return (Sheet*)
 */
Sheet* page_sheet_of(Page* p, Element* owner) {
    View* v = p->v;
    if (owner->n.doc != v->doc)
        return NULL;
    sheets_flush(v);
    ElX* x = elx(v, owner, false);
    return x && x->sheet ? x->sheet->sheet : NULL;
}

/**
 * Return the element a sheet belongs to, or NULL.
 * @param p (Page*)
 * @param s (Sheet*)
 * @return (Element*)
 */
Element* page_sheet_owner(Page* p, Sheet* s) {
    View* v = p->v;
    for (size_t i = 0; i < v->sheets.n; i++)
        if (v->sheets.p[i]->sheet == s)
            return v->sheets.p[i]->el;
    return NULL;
}

/**
 * Store up to cap sheets of a scope, NULL for the document, and return how many there are.
 * @param p (Page*)
 * @param scope (Node*)
 * @param out (Sheet**)
 * @param cap (int)
 * @return (int)
 */
int page_sheets(Page* p, Node* scope, Sheet** out, int cap) {
    View* v  = p->v;
    XList xs = {0};
    sheets_flush(v);
    owners(v, scope ? scope : &v->doc->n, &xs);
    int n = (int)xs.n;
    for (int i = 0; i < n && i < cap; i++)
        out[i] = xs.p[i]->sheet;
    vec_free(&xs);
    return n;
}

/**
 * Set adoptedStyleSheets of a document or shadow root; it takes references.
 * @param p (Page*)
 * @param scope (Node*)
 * @param sheets (Sheet* const*)
 * @param n (int)
 * @return (void)
 */
void page_set_adopted_sheets(Page* p, Node* scope, Sheet* const* sheets, int n) {
    View* v = p->v;
    if (!live(v))
        return;
    struct Adopted* a = adopted_of(v, scope);
    if (!a) {
        vec_push(&v->adopted, (struct Adopted){.scope = scope});
        a = &vec_last(&v->adopted);
    }
    for (int i = 0; i < n; i++)
        sheet_ref(sheets[i]);
    for (size_t i = 0; i < a->s.n; i++)
        sheet_unref(a->s.p[i]);
    a->s.n = 0;
    for (int i = 0; i < n; i++)
        vec_push(&a->s, sheets[i]);
    note_scope(v, scope);
    v->sheets_dirty = v->order_dirty = true;
}

/**
 * Restyle after script changed the rules of a sheet.
 * @param p (Page*)
 * @param scope (Node*)
 * @return (void)
 */
void page_sheets_changed(Page* p, Node* scope) {
    UNUSED(scope);
    p->v->force = p->v->sheets_dirty = p->v->order_dirty = true;
}

/**
 * Restyle a tab and its frames with what PageHost.user_sheets says now.
 * @param p (Page*)
 * @return (void)
 */
void page_user_style_changed(Page* p) {
    if (!p || p->dead)
        return;
    p->look_rev++;
    far_sheets(p, true);
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        page_sheets_changed(vs.p[i]->p, NULL);
    vec_free(&vs);
    page_mark_dirty(p);
}

static void font_try(View* v, FontLoad* f);

/**
 * Return the load state of a font face, or NULL when it was never needed.
 * @param v (View*)
 * @param id (u32)
 * @return (FontLoad*)
 */
static FontLoad* font_find(View* v, u32 id) {
    for (size_t i = 0; i < v->fonts.n; i++)
        if (v->fonts.p[i].id == id)
            return &v->fonts.p[i];
    return NULL;
}

/**
 * Cache a downloaded font, NULL for a bad one, and try the face again with it.
 * @param q (Req*)
 * @param err (const char*)
 * @return (void)
 */
static void font_done(Req* q, const char* err) {
    View* v = q->v;
    u32 id  = (u32)(uintptr_t)q->ud;
    if (!live(v))
        return;
    prof_enter(PROF_FONTS);
    Font* font = req_ok(q, err) ? font_load(buf_str(&q->body), 0) : NULL;
    prof_leave();
    int n;
    const FontFaceReq* r = style_font_faces(v->se, &n);

    for (int i = 0; i < n; i++)
        if (r[i].id == id) {
            FontLoad* f = font_find(v, id);
            if (f && f->next > 0 && f->next <= r[i].n &&
                !map_has(&v->font_cache, r[i].urls[f->next - 1]))
                map_set(&v->font_cache, r[i].urls[f->next - 1], font);
            else if (font) {
                font_unref(font);
                font = NULL;
            }
            n = -1;
        }
    if (n >= 0 && font)
        font_unref(font);
    v->force = v->font_news = true;

    for (size_t i = 0; i < v->fonts.n; i++)
        if (v->fonts.p[i].id == id && v->fonts.p[i].next > 0) {
            v->fonts.p[i].next--;
            font_try(v, &v->fonts.p[i]);
            break;
        }
}

/**
 * Use the next source of a font face that works: local, cached or downloaded.
 * @param v (View*)
 * @param f (FontLoad*)
 * @return (void)
 */
static void font_try(View* v, FontLoad* f) {
    int n;
    f->state             = 1;
    const FontFaceReq* r = style_font_faces(v->se, &n);
    for (int i = 0; i < n; i++)
        if (r[i].id == f->id) {
            while (f->next < r[i].n) {
                Str u = r[i].urls[f->next++];
                if (r[i].is_local[f->next - 1]) {
                    Font* l = font_local(u);
                    if (!l)
                        continue;
                    fontset_set_font(v->fs, f->id, l);
                    f->state = 2;
                    font_unref(l);
                    v->force = true;
                    return;
                }
                if (map_has(&v->font_cache, u)) {
                    Font* c = map_get(&v->font_cache, u);
                    if (!c)
                        continue;
                    fontset_set_font(v->fs, f->id, c);
                    f->state = 2;
                    v->force = true;
                    return;
                }
                ReqOpts o = {.url      = u,
                             .dest     = S("font"),
                             .mode     = MODE_CORS,
                             .cred     = CRED_SAME_ORIGIN,
                             .priority = 7,
                             .blocks   = true};
                if (str_eq(v->url.scheme, S("file")) && str_starts(u, S("file:")))
                    o.mode = MODE_NO_CORS;
                req_start(v, &o, font_done, (void*)(uintptr_t)f->id);
                return;
            }
            break;
        }
    f->state = 3;
}

/**
 * Return the state of a font face: 0 unused, 1 loading, 2 loaded, 3 failed.
 * @param p (Page*)
 * @param id (u32)
 * @return (int)
 */
int page_font_state(Page* p, u32 id) {
    FontLoad* f = p->v ? font_find(p->v, id) : NULL;
    return f ? f->state : 0;
}

/**
 * Start loading a font face for script.
 * @param p (Page*)
 * @param id (u32)
 * @return (void)
 */
void page_font_load(Page* p, u32 id) {
    if (p->v && live(p->v))
        fonts_need(p->v, id);
}

/**
 * Start loading a font face unless that was done before.
 * @param v (View*)
 * @param id (u32)
 * @return (void)
 */
void fonts_need(View* v, u32 id) {
    if (font_find(v, id))
        return;
    vec_push(&v->fonts, (FontLoad){.id = id, .started = true});
    font_try(v, &vec_last(&v->fonts));
}

/**
 * Start a look at the text on the page for the faces it wants.
 * @param v (View*)
 * @return (FontScan)
 */
FontScan fonts_scan(View* v) {
    int n;
    FontScan s           = {0};
    const FontFaceReq* r = style_font_faces(v->se, &n);
    for (int i = 0; i < n; i++)
        s.left += !font_find(v, r[i].id);
    return s;
}

/**
 * Load the face that a character waits for.
 * @param v (View*)
 * @param s (FontScan*)
 * @param cp (u32)
 * @return (void)
 */
static void want_face(View* v, FontScan* s, u32 cp) {
    u32 id;
    if (!fontset_needs(v->fs, &s->d, cp, &id) || font_find(v, id))
        return;
    fonts_need(v, id);
    s->left--;
}

/**
 * Load the faces that the text or the units of one box ask for.
 * @param v (View*)
 * @param s (FontScan*)
 * @param b (const Box*)
 * @return (void)
 */
void fonts_scan_box(View* v, FontScan* s, const Box* b) {
    if (s->left <= 0 || !b->cs)
        return;
    if (b->kind == BOX_TEXT && b->text.n) {
        if (b->cs != s->cs) {
            s->cs = b->cs;
            font_desc_of(b->cs, &s->d);
            memset(s->seen, 0, sizeof s->seen);
        }
        for (const char *p = b->text.p, *end = p + b->text.n; p < end;) {
            u32 cp = utf8_next(&p, end);
            if (cp < 256) {
                if (s->seen[cp / 64] >> (cp % 64) & 1)
                    continue;
                s->seen[cp / 64] |= 1ull << (cp % 64);
            }
            want_face(v, s, cp);
        }
    } else if (b->cs != s->cs && style_uses_font_metrics(b->cs)) {
        s->cs = NULL;
        font_desc_of(b->cs, &s->d);
        want_face(v, s, ' ');
    }
}

/**
 * Load the faces that a layout asks for, all of it.
 * @param v (View*)
 * @param l (Layout*)
 * @return (void)
 */
void fonts_scan_all(View* v, Layout* l) {
    FontScan s = fonts_scan(v);
    for (Box* b = layout_root(l); b && s.left > 0;) {
        fonts_scan_box(v, &s, b);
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
 * For text that no box holds.
 * @param p (Page*)
 * @param d (const FontDesc*)
 * @param text (Str)
 * @return (void)
 */
void page_need_fonts(Page* p, const FontDesc* d, Str text) {
    View* v = p ? p->v : NULL;
    if (!v || !v->se || !v->fs)
        return;
    int n, left = 0;
    const FontFaceReq* r = style_font_faces(v->se, &n);
    for (int i = 0; i < n; i++)
        left += !font_find(v, r[i].id);
    if (!left)
        return;
    u32 id;
    for (const char *q = text.p, *end = q + text.n; q < end;) {
        u32 cp = utf8_next(&q, end);
        if (fontset_needs(v->fs, d, cp, &id) && !font_find(v, id))
            fonts_need(v, id);
    }
}
