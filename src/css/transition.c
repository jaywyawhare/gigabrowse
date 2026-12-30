#include "engine.h"
#include "cssc.h"
#include "selector_impl.h"

static const u8 kinds[] = {[TRANSITION_ROOT]  = SPE_VIEW_TRANSITION,
                           [TRANSITION_GROUP] = SPE_VT_GROUP,
                           [TRANSITION_PAIR]  = SPE_VT_IMAGE_PAIR,
                           [TRANSITION_OLD]   = SPE_VT_OLD,
                           [TRANSITION_NEW]   = SPE_VT_NEW};

/**
 * Return what the user agent says about an element, or NULL.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @return (TransitionPart*)
 */
static TransitionPart* part_of(StyleEngine* se, const Element* e) {
    for (size_t i = 0; i < se->parts.n; i++)
        if (se->parts.p[i].e == e)
            return &se->parts.p[i];
    return NULL;
}

/**
 * Collect in se->m the rules for an element that stands for a pseudo-element of the root, as if
 * they were rules for that element.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @return (void)
 */
void transition_match(StyleEngine* se, const Element* e) {
    enum { LEVEL_SHIFT = 55, PSEUDO_SHIFT = 57 };

    se->match_name = e->id;
    se->match_el   = e;
    engine_match(se, doc_element(e->n.doc), kinds[e->transition], false, NULL);
    se->match_name = 0;
    se->match_el   = NULL;
    size_t own     = 0;
    for (size_t i = 0; i < se->m.n; i++) {
        se->m.p[i].k1 &= (1ull << PSEUDO_SHIFT) - 1;
        own += se->m.p[i].k1 >> LEVEL_SHIFT == LV_UA;
    }
    const TransitionPart* t = part_of(se, e);
    if (t && t->decls)
        vec_insert(&se->m, own, ((Match){.k1 = (u64)LV_UA << LEVEL_SHIFT, .d = t->decls}));
}

static const CDecl gone[] = {D(opacity, NUM(0)), {0}},
                   plus[] = {D(mix_blend_mode, KW(plus_lighter)), {0}};

/**
 * Return the sheet with the animations that all view transitions share.
 * @param se (StyleEngine*)
 * @return (Sheet*)
 */
static Sheet* shared_keys(StyleEngine* se) {
    if (!se->transition_keys) {
        Sheet* s = se->transition_keys = sheet_new(ORIGIN_UA, false);
        sheet_add_keyframes(s, ATOM("-ua-view-transition-fade-out"), &(CKeyframe){1, gone}, 1);
        sheet_add_keyframes(s, ATOM("-ua-view-transition-fade-in"), &(CKeyframe){0, gone}, 1);
        sheet_add_keyframes(s, ATOM("-ua-mix-blend-mode-plus-lighter"),
                            (const CKeyframe[]){{0, plus}, {1, plus}}, 2);
    }
    return se->transition_keys;
}

/**
 * Find the @keyframes rule of the user agent for an animation of an element, or NULL.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @param name (Atom)
 * @return (const Rule*)
 */
const Rule* transition_keyframes(StyleEngine* se, const Element* e, Atom name) {
    if (!str_starts(atom_str(name), S("-ua-")))
        return NULL;
    const TransitionPart* t = part_of(se, e);
    const Sheet* from[]     = {shared_keys(se), t ? t->keys : NULL};
    for (size_t i = 0; i < ARRAY_LEN(from); i++)
        for (size_t k = 0; from[i] && k < from[i]->root.kids.n; k++)
            if (from[i]->root.kids.p[k]->name == name)
                return from[i]->root.kids.p[k];
    return NULL;
}

/**
 * Mark all elements of the transition for restyling.
 * @param se (StyleEngine*)
 * @return (void)
 */
void transition_mark(StyleEngine* se) {
    Element* root = se->doc->transition;
    for (Node* n = root ? &root->n : NULL; n; n = node_next(n, &root->n))
        engine_mark(n);
}

/**
 * Free what the user agent says about one pseudo-element.
 * @param t (TransitionPart*)
 * @return (void)
 */
static void part_free(TransitionPart* t) {
    decls_free(t->decls);
    sheet_unref(t->keys);
}

/**
 * Set what the user agent says about an element that stands for a pseudo-element.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @param d (const CDecl*)
 * @param from (const CDecl*) first keyframe of a group, NULL: as it was
 * @return (void)
 */
void style_transition_part(StyleEngine* se, const Element* e, const CDecl* d, const CDecl* from) {
    TransitionPart* t = part_of(se, e);
    if (!t) {
        vec_push(&se->parts, (TransitionPart){.e = e});
        t = &vec_last(&se->parts);
    }
    if (!t->decls)
        t->decls = decls_parse(S(""), S(""));
    decls_set_text(t->decls, S(""));
    decls_of_table(t->decls, d);
    if (from) {
        Buf name = {0};
        buf_puts(&name, S("-ua-view-transition-group-anim-"));
        buf_puts(&name, atom_str(e->id));
        sheet_unref(t->keys);
        t->keys = sheet_new(ORIGIN_UA, false);
        sheet_add_keyframes(t->keys, atom(buf_str(&name)), &(CKeyframe){0, from}, 1);
        buf_free(&name);
    }
    engine_mark((Node*)(uintptr_t)&e->n);
}

/**
 * Drop the styles, animations and rules of a transition that is over.
 * @param se (StyleEngine*)
 * @param root (Element*)
 * @return (void)
 */
void style_transition_gone(StyleEngine* se, Element* root) {
    engine_drop_tree(se, &root->n);
    for (size_t i = 0; i < se->parts.n; i++)
        part_free(&se->parts.p[i]);
    se->parts.n = 0;
}

/**
 * Free what is kept for view transitions.
 * @param se (StyleEngine*)
 * @return (void)
 */
void transition_free(StyleEngine* se) {
    for (size_t i = 0; i < se->parts.n; i++)
        part_free(&se->parts.p[i]);
    vec_free(&se->parts);
    sheet_unref(se->transition_keys);
}

/**
 * Restyle a document after a transition became active, ended or got other types, if a selector asks
 * for that.
 * @param se (StyleEngine*)
 * @return (void)
 */
void style_transition_changed(StyleEngine* se) {
    if (sel_asks_transition()) {
        sel_cache_clear(&se->cache);
        style_invalidate_all(se);
    }
}

/**
 * Find the element that stands for a pseudo-element now.
 * @param d (Document*)
 * @param s (Str)
 * @param valid (bool*) s is the name of one of a view transition
 * @return (Element*) NULL when there is none
 */
Element* style_transition_find(Document* d, Str s, bool* valid) {
    Atom name              = 0;
    const SelPseudoElem pe = str_starts(s, S("::")) ? sel_parse_pseudo(s, &name) : SPE_NONE;
    *valid        = pe == SPE_VIEW_TRANSITION || (pe >= SPE_VT_GROUP && pe <= SPE_VT_NEW && name);
    Element* root = *valid ? d->transition : NULL;
    for (Node* n = root ? &root->n : NULL; n; n = node_next(n, &root->n))
        if (kinds[((Element*)n)->transition] == pe && ((Element*)n)->id == name)
            return (Element*)n;
    return NULL;
}

/**
 * Return the style a pseudo-element of a view transition would have if it was there.
 * @param se (StyleEngine*)
 * @param s (Str) its name
 * @return (ComputedStyle*) a new reference; NULL when it is no such name
 */
ComputedStyle* style_transition_any(StyleEngine* se, Str s) {
    Atom name              = 0;
    const SelPseudoElem pe = sel_parse_pseudo(s, &name);
    Element* root          = doc_element(se->doc);
    u8 kind                = TRANSITION_ROOT;
    while (kind < TRANSITION_NEW && kinds[kind] != pe)
        kind++;
    if (kinds[kind] != pe || !root)
        return NULL;
    Element* e    = el_new(se->doc, NS_HTML, ATOM("-ua-view-transition"));
    e->id         = name;
    e->transition = kind;
    return style_of_instance(se, e, style_of(se, root));
}

/**
 * Append the name of the pseudo-element that an element stands for.
 * @param e (const Element*)
 * @param out (Buf*)
 * @return (void)
 */
void style_transition_name(const Element* e, Buf* out) {
    buf_puts(out, S("::"));
    buf_puts(out, str_c(sel_pe_name(kinds[e->transition])));
    if (e->transition == TRANSITION_ROOT)
        return;
    buf_putc(out, '(');
    css_escape_ident(atom_str(e->id), out);
    buf_putc(out, ')');
}

/**
 * Read the next of a list of identifiers.
 * @param s (Str)
 * @param at (size_t*) where to go on; 0 at first
 * @return (Atom) 0 past the last one, or when the list is `none`
 */
Atom css_next_ident(Str s, size_t* at) {
    Arena mem   = {0};
    const Str r = str_sub(s, *at, s.n);
    Lex lex     = lex_new(r, &mem);
    Tok t;
    do
        css_lex_next(&lex, &t);
    while (t.type == TK_WS);
    const Atom a = t.type == TK_IDENT && !str_eq(s, S("none")) ? atom(t.s) : 0;
    *at += t.end;
    arena_free(&mem);
    return a;
}

/**
 * Tell whether a document wants a view transition when it takes the place of another one of its
 * origin, or another one its place.
 * @param se (StyleEngine*)
 * @param types (Buf*) gets those that such a transition has, separated by spaces
 * @return (bool)
 */
bool style_transition_across(StyleEngine* se, Buf* types) {
    const RuleIndex* ix = se->tree ? se->tree->ix : NULL;
    if (!ix || !ix->across.n)
        return false;
    const Decls* d = vec_last(&ix->across).rule->decls;
    Buf b          = {0};
    decls_get(d, S("navigation"), &b);
    const bool on = str_eq(buf_str(&b), S("auto"));
    buf_free(&b);
    if (on)
        decls_get(d, S("types"), types);
    return on;
}
