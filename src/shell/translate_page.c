#include "translate.h"
#include "css.h"
#include "css_props.h"
#include "engine.h"
#include "layout.h"
#include "unicode.h"

enum { KEPT = 32 };

typedef struct Swapped {
    Node* n;
    char *was, *now;
} Swapped;

typedef struct Doc {
    u32 page, doc, id;
    Map swapped;
} Doc;

static VEC(Doc*) g_docs;
static u32 g_last;

typedef void Visit(void* ud, Node* n);

/**
 * Return the state of a document by the number its observer was given.
 * @param id (void*)
 * @return (Doc*) or NULL when it is forgotten
 */
static Doc* doc_of(void* id) {
    for (size_t i = 0; i < g_docs.n; i++)
        if (g_docs.p[i]->id == (u32)(uintptr_t)id)
            return g_docs.p[i];
    return NULL;
}

/**
 * Return the key of a node in the map of a document.
 * @param n (Node* const*)
 * @return (Str)
 */
static Str key_of(Node* const* n) { return str_n((const char*)n, sizeof *n); }

/**
 * Forget that the text of a node was replaced.
 * @param d (Doc*)
 * @param n (Node*)
 * @return (void)
 */
static void forget(Doc* d, Node* n) {
    Swapped* s = map_get(&d->swapped, key_of(&n));
    if (!s)
        return;
    map_del(&d->swapped, key_of(&n));
    free(s->was);
    free(s->now);
    free(s);
}

/**
 * DOM observer: a node goes away.
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void on_gone(void* ud, Node* n) {
    Doc* d = doc_of(ud);
    if (d)
        forget(d, n);
}

/**
 * Free the state of a document.
 * @param d (Doc*)
 * @return (void)
 */
static void doc_drop(Doc* d) {
    for (size_t i = 0; i < d->swapped.cap; i++) {
        Swapped* s = d->swapped.ents[i].used ? d->swapped.ents[i].val : NULL;
        if (!s)
            continue;
        free(s->was);
        free(s->now);
        free(s);
    }
    map_free(&d->swapped);
    free(d);
}

/**
 * Return the state of the document in a page, made anew when there is none.
 * @param p (Page*)
 * @return (Doc*)
 */
static Doc* state_of(Page* p) {
    const u32 page = page_serial(p), doc = page_document_id(p);
    for (size_t i = 0; i < g_docs.n; i++)
        if (g_docs.p[i]->page == page && g_docs.p[i]->doc == doc)
            return g_docs.p[i];
    if (g_docs.n >= KEPT) {
        doc_drop(g_docs.p[0]);
        vec_remove(&g_docs, 0);
    }
    Doc* d = xcalloc(1, sizeof *d);
    *d     = (Doc){.page = page, .doc = doc, .id = ++g_last};
    vec_push(&g_docs, d);
    doc_observe(
        page_document(p),
        (DomObserver){.ud = (void*)(uintptr_t)d->id, .node_freed = on_gone, .moved_out = on_gone});
    return d;
}

/**
 * Tell whether the words of an element stay where they are: what a user typed or may type, code,
 * and what the page says is not to be translated.
 * @param e (const Element*)
 * @return (bool)
 */
static bool barred(const Element* e) {
    static const char* const tags[]  = {"script", "style",  "noscript", "template", "textarea",
                                        "input",  "select", "option",   "iframe",   "datalist",
                                        "object", "code",   "pre",      "kbd",      "samp",
                                        "svg",    "math",   "output"};
    static const char* const roles[] = {"textbox", "searchbox", "combobox", "spinbutton"};
    for (size_t i = 0; i < ARRAY_LEN(tags); i++)
        if (e->tag == atom(str_c(tags[i])))
            return true;
    Str role = el_get(e, atom(S("role"))), edits = el_get(e, ATOM("contenteditable"));
    for (size_t i = 0; i < ARRAY_LEN(roles); i++)
        if (str_ieq(role, str_c(roles[i])))
            return true;
    for (int i = 0; i < e->nclasses; i++)
        if (e->classes[i] == atom(S("notranslate")))
            return true;
    return (edits.p && !str_ieq(edits, S("false"))) ||
           str_ieq(el_get(e, atom(S("translate"))), S("no"));
}

/**
 * Call for every text that may be translated, in the tree as it is drawn, so that what is slotted
 * into an editor is barred with it. Frames are documents of their own and stay out, and so does a
 * document that the user writes in.
 * @param d (Document*)
 * @param visit (Visit*)
 * @param ud (void*)
 * @return (void)
 */
static void walk(Document* d, Visit* visit, void* ud) {
    VEC(Node*) todo = {0};
    if (!control_hooks.design_mode || !control_hooks.design_mode(d))
        vec_push(&todo, &d->n);
    while (todo.n) {
        Node* n = todo.p[--todo.n];
        if (is_el(n) && barred((Element*)n))
            continue;
        if (is_text(n))
            visit(ud, n);
        const size_t from = todo.n;
        for (Node* c = flat_first(n); c; c = flat_next(c))
            vec_push(&todo, c);
        for (size_t a = from, b = todo.n; a + 1 < b; a++, b--) {
            Node* t       = todo.p[a];
            todo.p[a]     = todo.p[b - 1];
            todo.p[b - 1] = t;
        }
    }
    vec_free(&todo);
}

/**
 * Write a text with each run of white space as one space and none at its ends.
 * @param s (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void tidy(Str s, Buf* out) {
    bool gap = false;
    for (size_t i = 0; i < s.n; i++) {
        if (ch_ws(s.p[i])) {
            gap = out->n > 0;
            continue;
        }
        if (gap)
            buf_putc(out, ' ');
        gap = false;
        buf_putc(out, s.p[i]);
    }
}

/**
 * Tell whether a text has words in it, and is not an address.
 * @param s (Str) tidy
 * @return (bool)
 */
static bool worded(Str s) {
    bool letter = false, space = false;
    for (const char *p = s.p, *e = p + s.n; p < e;) {
        const u32 c = utf8_next(&p, e);
        letter |= uc_id_start(c);
        space |= c == ' ';
    }
    const bool address = !space && (str_find(s, S("@")) >= 0 || str_find(s, S("://")) >= 0);
    return letter && !address && s.n <= TR_TEXT_MOST;
}

typedef struct Gather {
    Page* page;
    Doc* state;
    Rect seen;
    VEC(char*) texts;
    Map known;
    bool hit;
} Gather;

/**
 * Rect callback: note that a part of the text is on the screen.
 * @param ud (void*) Gather
 * @param r (Rect)
 * @return (void)
 */
static void meets(void* ud, Rect r) {
    Gather* g = ud;
    g->hit |= !rect_empty(rect_intersect(r, g->seen));
}

/**
 * Tell whether a text is drawn where it can be read now.
 * @param g (Gather*)
 * @param n (Node*)
 * @return (bool)
 */
static bool on_screen(Gather* g, Node* n) {
    if (!n->box || !n->parent || !is_el(n->parent))
        return false;
    const ComputedStyle* cs = style_of(page_style(g->page), (Element*)n->parent);
    if (!cs || cs->visibility != VIS_VISIBLE)
        return false;
    const Str masked = style_text(cs, PROP_text_security);
    if (masked.n && !str_ieq(masked, S("none")))
        return false;
    g->hit = false;
    text_range_rects(page_layout(g->page), as_text(n), 0, UINT32_MAX, meets, g);
    return g->hit;
}

/**
 * Visit: take a text that is on the screen and not yet translated.
 * @param ud (void*) Gather
 * @param n (Node*)
 * @return (void)
 */
static void gather(void* ud, Node* n) {
    Gather* g        = ud;
    Buf b            = {0};
    const Str data   = buf_str(&as_text(n)->data);
    const Swapped* s = map_get(&g->state->swapped, key_of(&n));
    if (g->texts.n < TR_TEXTS && !(s && str_eq(data, str_c(s->now)))) {
        tidy(data, &b);
        if (worded(buf_str(&b)) && !map_has(&g->known, buf_str(&b)) && on_screen(g, n)) {
            char* t = str_dupz(buf_str(&b));
            vec_push(&g->texts, t);
            map_set(&g->known, str_c(t), t);
        }
    }
    buf_free(&b);
}

/**
 * Write the language of the document and the texts that are to be translated.
 * @param p (Page*)
 * @param out (Buf*)
 * @return (void)
 */
static void collect(Page* p, Buf* out) {
    Gather g = {.page = p, .state = state_of(p)};
    f32 w, h, dpr, x, y;
    page_update_rendering(p);
    page_viewport(p, &w, &h, &dpr);
    page_scroll_pos(p, &x, &y);
    g.seen = (Rect){x, y, w, h * 1.5f};
    walk(page_document(p), gather, &g);
    Element* root = doc_element(page_document(p));
    Str lang      = root ? el_get(root, atom(S("lang"))) : S("");
    Pack o        = {.out = out};
    pack_text(&o, &lang);
    pack_u32(&o, (u32)g.texts.n, TR_TEXTS);
    for (size_t i = 0; i < g.texts.n; i++) {
        Str s = str_c(g.texts.p[i]);
        pack_text(&o, &s);
        free(g.texts.p[i]);
    }
    map_free(&g.known);
    vec_free(&g.texts);
}

typedef struct Change {
    Doc* state;
    Map to;
} Change;

/**
 * Visit: give a text its translation, and remember what it was.
 * @param ud (void*) Change
 * @param n (Node*)
 * @return (void)
 */
static void put(void* ud, Node* n) {
    Change* c      = ud;
    const Str data = buf_str(&as_text(n)->data);
    Swapped* s     = map_get(&c->state->swapped, key_of(&n));
    if (s && str_eq(data, str_c(s->now)))
        return;
    Buf b = {0};
    tidy(data, &b);
    const char* to = map_get(&c->to, buf_str(&b));
    if (to) {
        size_t a = 0, z = data.n;
        while (a < z && ch_ws(data.p[a]))
            a++;
        while (z > a && ch_ws(data.p[z - 1]))
            z--;
        b.n = 0;
        buf_put(&b, data.p, a);
        buf_puts(&b, str_c(to));
        buf_put(&b, data.p + z, data.n - z);
        forget(c->state, n);
        s  = xcalloc(1, sizeof *s);
        *s = (Swapped){n, str_dupz(data), str_dupz(buf_str(&b))};
        map_set(&c->state->swapped, key_of(&s->n), s);
        text_set(as_text(n), buf_str(&b));
    }
    buf_free(&b);
}

/**
 * Put translations in place of the texts that have them.
 * @param p (Page*)
 * @param in (Pack*) the pairs of the question
 * @return (void)
 */
static void apply(Page* p, Pack* in) {
    Change c        = {.state = state_of(p)};
    const u32 n     = pack_u32(in, 0, TR_TEXTS);
    VEC(char*) held = {0};
    for (u32 i = 0; i < n && !in->bad; i++) {
        Str from = {0}, to = {0};
        pack_text(in, &from);
        pack_text(in, &to);
        vec_push(&held, str_dupz(from));
        vec_push(&held, str_dupz(to));
        map_set(&c.to, str_c(held.p[held.n - 2]), held.p[held.n - 1]);
    }
    if (!in->bad)
        walk(page_document(p), put, &c);
    for (size_t i = 0; i < held.n; i++)
        free(held.p[i]);
    vec_free(&held);
    map_free(&c.to);
}

/**
 * Give back every text that still is what was put there.
 * @param p (Page*)
 * @return (void)
 */
static void restore(Page* p) {
    Doc* d = state_of(p);
    for (size_t i = 0; i < d->swapped.cap; i++) {
        const Swapped* s = d->swapped.ents[i].used ? d->swapped.ents[i].val : NULL;
        if (s && str_eq(buf_str(&as_text(s->n)->data), str_c(s->now)))
            text_set(as_text(s->n), str_c(s->was));
    }
    for (size_t i = 0; i < g_docs.n; i++)
        if (g_docs.p[i] == d) {
            vec_remove(&g_docs, i);
            break;
        }
    doc_drop(d);
}

/**
 * Do what the browser asks with the text of a page, in the process that has its document.
 * @param p (Page*) the page of a tab
 * @param ask (Str)
 * @param out (Buf*) the answer to TR_COLLECT
 * @return (void)
 */
void translate_page(Page* p, Str ask, Buf* out) {
    Arena mem    = {0};
    Pack in      = {.in = ask, .mem = &mem};
    const u32 op = pack_u32(&in, 0, TR__N - 1);
    if (in.bad || !page_document(p))
        return;
    if (op == TR_COLLECT)
        collect(p, out);
    else if (op == TR_APPLY)
        apply(p, &in);
    else
        restore(p);
    arena_free(&mem);
}
