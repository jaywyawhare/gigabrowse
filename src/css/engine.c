#include "engine.h"

/**
 * Return how many shadow trees lie around the tree of `host`; 0 for the document.
 * @param host (const Element*)
 * @return (u8)
 */
static u8 depth_of(const Element* host) {
    int d = 0;
    for (; host && d < 254; d++)
        host = host_of(node_root(&((Element*)(uintptr_t)host)->n));
    return (u8)d;
}

/**
 * Return the environment media queries are evaluated in.
 * @param se (StyleEngine*)
 * @return (const MediaEnv*)
 */
const MediaEnv* engine_env(StyleEngine* se) { return &se->env; }

/**
 * Return the font set of the engine, or NULL.
 * @param se (StyleEngine*)
 * @return (FontSet*)
 */
FontSet* engine_fonts(StyleEngine* se) { return se->fonts; }

/**
 * Return the document the engine styles.
 * @param se (StyleEngine*)
 * @return (Document*)
 */
Document* engine_doc(StyleEngine* se) { return se->doc; }

/**
 * Hash an element to a slot of the lazy style table.
 * @param e (const Element*)
 * @return (u32)
 */
static u32 lazy_slot(const Element* e) { return (u32)((uintptr_t)e >> 6) * 2654435761u >> 24; }

enum { LAZY_HIGHLIGHT = 2000 };

/**
 * Find the style kept outside the tree for an element or pseudo-element, or NULL.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @param pseudo (int)
 * @return (LazyStyle*)
 */
static LazyStyle* lazy_find(StyleEngine* se, const Element* e, int pseudo) {
    if (se->nlazy + se->nhidden)
        for (LazyStyle* l = se->lazy[lazy_slot(e)]; l; l = l->next)
            if (l->e == e && l->pseudo == pseudo)
                return l;
    return NULL;
}

/**
 * Keep a style outside the tree, taking over the reference; pseudo -1 is a hidden element.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @param cs (ComputedStyle*)
 * @return (LazyStyle*)
 */
static LazyStyle* lazy_put(StyleEngine* se, Element* e, int pseudo, ComputedStyle* cs) {
    LazyStyle *l = xmalloc(sizeof *l), **s = &se->lazy[lazy_slot(e)];
    *l = (LazyStyle){e, pseudo, cs, *s};
    *s = l;
    if (pseudo < 0)
        se->nhidden++;
    else
        se->nlazy++;
    return l;
}

/**
 * e NULL: every entry; hidden_only: just the styles of elements that are not rendered.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @param hidden_only (bool)
 * @return (void)
 */
static void lazy_drop(StyleEngine* se, const Element* e, bool hidden_only) {
    if (!(se->nlazy + se->nhidden) || (hidden_only && !se->nhidden))
        return;
    for (u32 i = e ? lazy_slot(e) : 0, end = e ? i + 1 : 256; i < end; i++)
        for (LazyStyle** p = &se->lazy[i]; *p;) {
            LazyStyle* l = *p;
            if ((e && l->e != e) || (hidden_only && l->pseudo >= 0 && l->e->style)) {
                p = &l->next;
                continue;
            }
            *p = l->next;
            if (l->pseudo < 0)
                se->nhidden--;
            else
                se->nlazy--;
            style_unref(l->cs);
            free(l);
        }
}

/**
 * Return the style an element has now, without updating anything; NULL when none.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (ComputedStyle*)
 */
static ComputedStyle* current_style(StyleEngine* se, Element* e) {
    if (e->style)
        return e->style;
    LazyStyle* l = lazy_find(se, e, -1);
    return l ? l->cs : NULL;
}

/**
 * Hash a container element to a slot in the container size map.
 * @param e (const Element*)
 * @return (u32)
 */
static u32 cont_hash(const Element* e) { return (u32)(((uintptr_t)e >> 6) * 2654435761u); }

/**
 * Rebuild the hash index over `se->conts`, or drop it when few containers remain.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void cont_map_rebuild(StyleEngine* se) {
    if (se->conts.n <= 8) {
        free(se->cont_map);
        se->cont_map = NULL;
        se->cont_cap = 0;
        return;
    }
    u32 cap = 16;
    while (cap * 3 < se->conts.n * 4 + 4)
        cap *= 2;
    if (cap != se->cont_cap) {
        free(se->cont_map);
        se->cont_map = xcalloc(cap, sizeof(u32));
        se->cont_cap = cap;
    } else
        memset(se->cont_map, 0, cap * sizeof(u32));
    u32 mask = cap - 1;
    for (size_t i = 0; i < se->conts.n; i++) {
        u32 h = cont_hash(se->conts.p[i].e) & mask;
        while (se->cont_map[h])
            h = (h + 1) & mask;
        se->cont_map[h] = (u32)(i + 1);
    }
}

/**
 * Insert one container index into `se->cont_map`, growing the table when needed.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @param idx (u32)
 * @return (void)
 */
static void cont_map_put(StyleEngine* se, const Element* e, u32 idx) {
    if (!se->cont_cap || se->conts.n * 4 > se->cont_cap * 3) {
        cont_map_rebuild(se);
        return;
    }
    u32 mask = se->cont_cap - 1;
    u32 h    = cont_hash(e) & mask;
    while (se->cont_map[h])
        h = (h + 1) & mask;
    se->cont_map[h] = idx + 1;
}

/**
 * Return a container's content size, asked from layout once per round; false when unknown.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param w (f32*)
 * @param h (f32*)
 * @return (bool)
 */
bool engine_container_size(StyleEngine* se, Element* e, f32* w, f32* h) {
    if (se->cont_cap) {
        u32 mask = se->cont_cap - 1;
        for (u32 i = cont_hash(e) & mask;; i = (i + 1) & mask) {
            u32 slot = se->cont_map[i];
            if (!slot)
                break;
            const ContSize* cs = &se->conts.p[slot - 1];
            if (cs->e == e) {
                *w = cs->w;
                *h = cs->h;
                return cs->ok;
            }
        }
    } else
        for (size_t i = 0; i < se->conts.n; i++)
            if (se->conts.p[i].e == e) {
                *w = se->conts.p[i].w;
                *h = se->conts.p[i].h;
                return se->conts.p[i].ok;
            }
    ContSize c = {.e = e};
    c.ok       = se->hooks.container_size && se->hooks.container_size(se->hooks.ud, e, &c.w, &c.h);
    vec_push(&se->conts, c);
    if (se->cont_cap || se->conts.n > 8)
        cont_map_put(se, e, (u32)(se->conts.n - 1));
    *w = c.w;
    *h = c.h;
    return c.ok;
}

/**
 * Return the parent element in the flat tree, or NULL.
 * @param e (Element*)
 * @return (Element*)
 */
static Element* flat_parent_el(Element* e) {
    Node* p = flat_parent(&e->n);
    return as_el(p);
}

/**
 * Find the nearest query container of the needed axes and name; NULL when there is none.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param needs (int)
 * @param name (Atom)
 * @param self (bool)
 * @return (Element*)
 */
Element* engine_container_for(StyleEngine* se, Element* e, int needs, Atom name, bool self) {
    enum { CT_NORMAL_, CT_SIZE_, CT_INLINE_ };

    for (Element* p = self ? e : flat_parent_el(e); p; p = flat_parent_el(p)) {
        const ComputedStyle* cs = current_style(se, p);
        if (!cs)
            continue;
        if (needs & CN_BLOCK && cs->container_type != CT_SIZE_)
            continue;
        if (needs & CN_INLINE && cs->container_type == CT_NORMAL_)
            continue;
        if (needs & CN_SCROLL && !cs->container_scrolls)
            continue;
        bool named = !name;
        for (int i = 0; i < cs->ncontainer_names && !named; i++)
            named = cs->container_names[i] == name;
        if (named)
            return p;
    }
    return NULL;
}

/**
 * Boxes of these kinds take no size containment.
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
static bool no_container(const ComputedStyle* cs) {
    u8 d = cs->display;
    return d == DISP_NONE || d == DISP_CONTENTS || d == DISP_INLINE ||
           (d >= DISP_TABLE && d <= DISP_TABLE_COLUMN_GROUP) || d == DISP_RUBY ||
           d == DISP_RUBY_TEXT;
}

/**
 * Find the container that cq* units refer to, skipping boxes that cannot be one.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param needs (int)
 * @param self (bool)
 * @return (Element*)
 */
Element* engine_unit_container(StyleEngine* se, Element* e, int needs, bool self) {
    Element* q = engine_container_for(se, e, needs, 0, self);
    while (q && no_container(current_style(se, q)))
        q = engine_container_for(se, q, needs, 0, false);
    return q;
}

/**
 * Return the current style of the root element, or NULL.
 * @param se (StyleEngine*)
 * @return (const ComputedStyle*)
 */
static const ComputedStyle* root_style(StyleEngine* se) {
    Element* r = doc_element(se->doc);
    return r ? current_style(se, r) : NULL;
}

/**
 * Return how a container stands in its scroller, as of the last frame that was made with it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (ScrollState)
 */
static ScrollState scroll_state(StyleEngine* se, Element* e) {
    for (size_t i = 0; i < se->scrolls.n; i++)
        if (se->scrolls.p[i].e == e)
            return se->scrolls.p[i].s;
    ContScroll c = {.e = e};
    if (se->hooks.scroll_state)
        c.s = se->hooks.scroll_state(se->hooks.ud, e);
    vec_push(&se->scrolls, c);
    return c.s;
}

/**
 * Evaluate one condition of an @container rule against the container it selects.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (bool)
 * @param c (const struct ContAlt*)
 * @return (bool)
 */
static bool container_alt_ok(StyleEngine* se, Element* e, bool pseudo, const struct ContAlt* c) {
    if (cond_unknown(c->cond))
        return false;
    Element* q = engine_container_for(se, e, c->needs, c->name, pseudo);
    if (!q)
        return false;
    const ComputedStyle* qs = current_style(se, q);
    ContainerInfo ci        = {

        .wm = qs->writing_mode, .rtl = qs->direction == 1, .has_scroll = c->needs & CN_SCROLL};
    if (ci.has_scroll)
        ci.scroll = scroll_state(se, q);
    if (c->needs & (CN_INLINE | CN_BLOCK)) {
        bool ok = !no_container(qs) && engine_container_size(se, q, &ci.w, &ci.h);
        if (qs->zoom > 0) {
            ci.w /= qs->zoom;
            ci.h /= qs->zoom;
        }
        ci.has_w = ok;
        ci.has_h = ok && qs->container_type == 1;
        if (qs->writing_mode && qs->container_type == 2) {
            ci.has_w = false;
            ci.has_h = ok;
        }
    }
    const ComputedStyle* root = root_style(se);
    UnitEnv u                 = {.se        = se,
                                 .el        = q,
                                 .font      = qs,
                                 .root      = root,
                                 .root_size = root ? root->font_size : 16,
                                 .uses      = &se->match_uses,
                                 .wm        = qs->writing_mode};
    ci.env                    = unit_env(&u);
    Element* up               = flat_parent_el(q);
    const ComputedStyle* us   = up && c->needs & CN_STYLE ? current_style(se, up) : NULL;
    ColorCtx cx = {.current = color_from_srgb(qs->color), .dark = qs->dark, .env = &ci.env};
    SubstCtx sx = {.vars      = cs_priv(qs)->vars,
                   .parent    = us ? cs_priv(us)->vars : NULL,
                   .el        = q,
                   .se        = se,
                   .uses      = &se->match_uses,
                   .env       = &ci.env,
                   .cx        = &cx,
                   .no_random = true};
    ci.sx       = &sx;
    return cond_container(c->cond, &ci);
}

/**
 * Report whether an element meets all @container rules around a style rule.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (bool)
 * @param c (const ContNode*)
 * @return (bool)
 */
static bool container_ok(StyleEngine* se, Element* e, bool pseudo, const ContNode* c) {
    for (; c; c = c->up) {
        bool ok = false;
        for (int i = 0; i < c->rule->nalts && !ok; i++)
            ok = container_alt_ok(se, e, pseudo, &c->rule->alts[i]);
        if (!ok)
            return false;
    }
    return true;
}

/**
 * Report whether a style used units such as ch that depend on loaded fonts.
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
bool style_uses_font_metrics(const ComputedStyle* cs) {
    return cs_priv(cs)->uses & SU_FONT_METRICS;
}

/**
 * Tell whether an element went out of the flow or came back into it since this was asked last.
 * @param se (StyleEngine*)
 * @return (bool)
 */
bool style_flow_changed(StyleEngine* se) {
    const bool is    = se->flow_changed;
    se->flow_changed = false;
    return is;
}

/**
 * Mark all that may query a container: what is in it and its pseudo-elements.
 * @param e (Element*)
 * @return (void)
 */
static void mark_inside(Element* e) {
    for (Node* n = flat_first(&e->n); n;) {
        if (is_el(n))
            engine_mark(n);
        Node* k = flat_first(n);
        while (!k && n) {
            k = flat_next(n);
            if (!k) {
                n = flat_parent(n);
                if (n == &e->n)
                    n = NULL;
            }
        }
        n = k;
    }
    engine_mark(&e->n);
}

/**
 * Ask again how the containers of scroll-state() stand and mark the content of those that changed.
 * @param se (StyleEngine*)
 * @return (bool)
 */
bool style_scroll_states_changed(StyleEngine* se) {
    bool any = false;
    for (size_t i = 0; i < se->scrolls.n; i++) {
        ContScroll* c       = &se->scrolls.p[i];
        const ScrollState s = se->hooks.scroll_state(se->hooks.ud, c->e);
        if (!memcmp(&s, &c->s, sizeof s))
            continue;
        c->s = s;
        any  = true;
        mark_inside(c->e);
    }
    return any;
}

/**
 * Take elements out of the top layer whose transition of `overlay` is over, and keep those there
 * where one has begun.
 * @param se (StyleEngine*)
 * @return (bool)
 */
static bool settle_leaving(StyleEngine* se) {
    bool any = false;
    for (size_t i = 0; i < se->leaving.n; i++) {
        Element* e    = se->leaving.p[i];
        const bool on = anim_stays_on_top(se, e);
        any |= on != !!(e->state & EL_LEAVING);
        el_set_state(e, EL_LEAVING, on);
    }
    se->leaving.n = 0;
    return any;
}

/**
 * Measure all containers again and mark the content of those that changed size.
 * @param se (StyleEngine*)
 * @return (bool)
 */
bool style_containers_changed(StyleEngine* se) {
    bool any          = settle_leaving(se);
    VEC(ContSize) old = {0};
    memcpy(&old, &se->conts, sizeof old);
    memset(&se->conts, 0, sizeof se->conts);
    if (se->cont_cap)
        memset(se->cont_map, 0, se->cont_cap * sizeof(u32));
    for (size_t i = 0; i < old.n; i++) {
        f32 w, h;
        bool ok = engine_container_size(se, old.p[i].e, &w, &h);
        if (ok == old.p[i].ok && w == old.p[i].w && h == old.p[i].h)
            continue;
        any = true;
        mark_inside(old.p[i].e);
    }
    vec_free(&old);
    se->cont_gen += any;
    return any;
}

/**
 * Return the parent element within the tree; above a shadow tree comes its host.
 * @param e (Element*)
 * @param cx (const SelCtx*)
 * @return (Node*)
 */
static Node* up_in_tree(Element* e, const SelCtx* cx) {
    if (e == cx->host)
        return NULL;
    Node* p = e->n.parent;
    if (is_el(p))
        return p;
    return p && p->is_shadow_root && ((ShadowRoot*)p)->host == cx->host && cx->host ? &cx->host->n
                                                                                    : NULL;
}

/**
 * Report whether an element is at or below a scoping limit of an @scope rule.
 * @param sc (const Rule*)
 * @param root (Element*)
 * @param e (Element*)
 * @param cx (SelCtx*)
 * @return (bool)
 */
static bool past_limit(const Rule* sc, Element* root, Element* e, SelCtx* cx) {
    if (!sc->sel2)
        return false;
    SelCtx c = *cx;
    c.pseudo = SPE_NONE;
    c.scope  = &root->n;
    for (Element* x = e; x; x = (Element*)up_in_tree(x, cx)) {
        if (sel_match_list(sc->sel2, x, &c, NULL))
            return true;
        if (x == root)
            break;
    }
    return false;
}

static bool is_scope_root(const ScopeNode* s, Element* r, SelCtx* cx);

/**
 * Is e in the scope rooted at r?
 * @param s (const ScopeNode*)
 * @param r (Element*)
 * @param e (Element*)
 * @param cx (SelCtx*)
 * @return (bool)
 */
static bool scoped(const ScopeNode* s, Element* r, Element* e, SelCtx* cx) {
    return is_scope_root(s, r, cx) && !past_limit(s->rule, r, e, cx);
}

/**
 * Report whether `r` is a scoping root of an @scope rule, itself in the outer scopes.
 * @param s (const ScopeNode*)
 * @param r (Element*)
 * @param cx (SelCtx*)
 * @return (bool)
 */
static bool is_scope_root(const ScopeNode* s, Element* r, SelCtx* cx) {
    const Rule* sc = s->rule;
    if (!sc->sel) {
        const Sheet* sh = sc->sheet;
        while (!sh->owner_el && sh->owner)
            sh = sh->owner->sheet;
        Element* o = sh->owner_el;
        Node* want = o && o->n.in_document ? o->n.parent : NULL;
        if (want && !is_el(want))
            want = want->is_shadow_root && cx->host ? &cx->host->n : NULL;
        if (want ? &r->n != want : up_in_tree(r, cx) != NULL)
            return false;
    }
    if (!s->up) {
        SelCtx c = *cx;
        c.pseudo = SPE_NONE;
        c.scope  = NULL;
        return !sc->sel || sel_match_list(sc->sel, r, &c, NULL);
    }
    for (Element* p = r; p; p = (Element*)up_in_tree(p, cx)) {
        SelCtx c = *cx;
        c.pseudo = SPE_NONE;
        c.scope  = &p->n;
        if ((!sc->sel || sel_match_list(sc->sel, r, &c, NULL)) && scoped(s->up, p, r, cx))
            return true;
    }
    return false;
}

/**
 * Finds the nearest scoping root for which the rule matches.
 * @param r (const RuleRef*)
 * @param e (Element*)
 * @param cx (SelCtx*)
 * @param prox (u32*)
 * @return (bool)
 */
static bool match_scoped(const RuleRef* r, Element* e, SelCtx* cx, u32* prox) {
    u32 hops   = 0;
    bool known = false;
    if (!r->sel->uses_scope) {
        if (!sel_match(r->sel, e, cx))
            return false;
        known = true;
    }

    if (known)
        hops++;
    for (Element* p = known ? (Element*)up_in_tree(e, cx) : e; p;
         p          = (Element*)up_in_tree(p, cx), hops++) {
        if (!known) {
            cx->scope = &p->n;
            bool ok   = sel_match(r->sel, e, cx);
            cx->scope = NULL;
            if (!ok)
                continue;
        }
        if (scoped(r->in->scope, p, e, cx)) {
            *prox = hops;
            return true;
        }
    }
    return false;
}

typedef struct Matcher {
    StyleEngine* se;
    Element* e;
    SelCtx cx;
    const SelBloom* bloom;
    u64 self, up;
    bool starting;
    bool any_size;
    u8 rank;
} Matcher;

enum { FEW_RULES = 4 };

/**
 * Pack the cascade criteria above order of appearance into one comparable number.
 * @param pseudo (u8)
 * @param lv (u8)
 * @param rank (u8)
 * @param attached (bool)
 * @param layer (u16)
 * @param spec (u32)
 * @return (u64)
 */
static inline u64 match_key(u8 pseudo, u8 lv, u8 rank, bool attached, u16 layer, u32 spec) {
    return (u64)pseudo << 57 | (u64)lv << 55 | (u64)rank << 47 | (u64)attached << 46 |
           (u64)layer << 30 | spec;
}

/**
 * Compute the signatures of the element and its parent. A shadow host has no names in its own tree.
 * @param m (Matcher*)
 * @return (void)
 */
static void sign(Matcher* m) {
    const Node* p = m->e->n.parent;
    m->self       = sel_signature(m->e);
    m->up         = p && p->type == NODE_ELEMENT ? sel_signature((const Element*)p) : ~0ull;
}

/**
 * Report whether the ancestor filter lacks a name that the selector of a rule needs.
 * @param b (const SelBloom*)
 * @param r (const RuleRef*)
 * @return (bool)
 */
static inline bool ref_rejected(const SelBloom* b, const RuleRef* r) {
    for (int i = 0; i < REF_ANC && r->anc[i]; i++)
        if (!sel_bloom_has(b, r->anc[i]))
            return true;
    return r->more_anc && sel_bloom_rejects(b, r->sel);
}

/**
 * Report whether the selector of a rule asks for no more than what the element was found by.
 * @param r (const RuleRef*)
 * @param name (Atom)
 * @return (bool)
 */
static inline bool is_only(const RuleRef* r, Atom name) {
    return r->only && (r->only == name || r->only == REF_ANY);
}

/**
 * Test the rules filed under one key against the element and record those that match.
 * @param m (Matcher*)
 * @param ix (const RuleIndex*)
 * @param k (const KeyRange*)
 * @param name (Atom) the name of the element that led to k, as it is spelled; 0: none
 * @return (void)
 */
static void test_range(Matcher* m, const RuleIndex* ix, const KeyRange* k, Atom name) {
    if (!k)
        return;
    const RuleRef *r = ix->r.p + k->at, *end = r + k->n;
    if (k->n > FEW_RULES && !m->self)
        sign(m);
    const u64 not_self = m->self ? ~m->self : 0, not_up = m->self ? ~m->up : 0;
    for (; r < end; r++) {
        if ((r->self & not_self) | (r->up & not_up))
            continue;
        if (m->bloom && ref_rejected(m->bloom, r))
            continue;
        if (r->starting != m->starting || (m->cx.pseudo != SPE_ANY && r->pseudo != m->cx.pseudo))
            continue;
        const ContNode* cont = r->in ? r->in->cont : NULL;
        u32 prox             = 0xFFFFFFFF;
        if (r->in && r->in->scope ? !match_scoped(r, m->e, &m->cx, &prox)
                                  : !is_only(r, name) && !sel_match(r->sel, m->e, &m->cx))
            continue;
        if (cont && !r->pseudo && !m->any_size && !container_ok(m->se, m->e, false, cont))
            continue;
        Match x = {.k1    = match_key(r->pseudo,
                                      r->origin == ORIGIN_UA     ? LV_UA
                                      : r->origin == ORIGIN_USER ? LV_USER
                                                                 : LV_AUTHOR,
                                      m->rank, false, r->layer, r->spec),
                   .k2    = (u64)(0xFFFFFFFF - prox) << 32 | r->order,
                   .d     = r->decls,
                   .later = r->pseudo ? cont : NULL};
        vec_push(&m->se->m, x);
    }
}

/**
 * Test the rules of one index by the element's id, classes, attributes and tag.
 * @param m (Matcher*)
 * @param ix (const RuleIndex*)
 * @return (void)
 */
static void test_tree(Matcher* m, const RuleIndex* ix) {
    Element* e = m->e;
    if (e->id)
        test_range(m, ix, index_find(ix, SEL_KEY_ID, sel_lower(e->id)), e->id);
    for (int i = 0; i < e->nclasses; i++) {
        const KeyRange* k = index_find(ix, SEL_KEY_CLASS, sel_lower(e->classes[i]));
        bool dup          = false;
        Atom name         = e->classes[i];
        for (int j = 0; k && j < e->nclasses && !dup; j++)
            if (j != i && sel_lower(e->classes[j]) == sel_lower(e->classes[i])) {
                dup  = j < i;
                name = 0;
            }
        if (!dup)
            test_range(m, ix, k, name);
    }
    for (size_t i = 0; i < e->attrs.n; i++) {
        Atom low = sel_lower(e->attrs.p[i].local);
        Str v    = e->attrs.p[i].value;
        test_range(m, ix, index_find(ix, SEL_KEY_ATTR, low), 0);
        if (ix->prefixed >> (low & 63) & 1 && v.n >= SEL_PREFIX_MIN)
            test_range(m, ix, index_find(ix, KEY_PREFIX, prefix_key(low, v)), 0);
    }
    test_range(m, ix, index_find(ix, SEL_KEY_TAG, sel_lower(e->tag)), e->tag);
    test_range(m, ix, index_find(ix, SEL_KEY_UNIVERSAL, 0), 0);
}

/**
 * Sort matches in cascade order, stably; `*tmp` is a buffer reused between calls.
 * @param a (Match*)
 * @param n (size_t)
 * @param tmp (Match**)
 * @param cap (size_t*)
 * @return (void)
 */
static void sort_matches(Match* a, size_t n, Match** tmp, size_t* cap) {
#define BEFORE(x, y) ((x).k1 < (y).k1 || ((x).k1 == (y).k1 && (x).k2 < (y).k2))
    if (n <= 24) {
        for (size_t i = 1; i < n; i++) {
            Match x  = a[i];
            size_t j = i;
            for (; j && BEFORE(x, a[j - 1]); j--)
                a[j] = a[j - 1];
            a[j] = x;
        }
        return;
    }
    if (*cap < n) {
        *cap = n * 2;
        *tmp = xreallocarray(*tmp, *cap, sizeof **tmp);
    }
    Match *src = a, *dst = *tmp;
    for (size_t w = 1; w < n; w *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * w) {
            size_t i = lo, mid = MIN(lo + w, n), j = mid, hi = MIN(lo + 2 * w, n);
            for (size_t k = lo; k < hi; k++)
                dst[k] = i < mid && (j >= hi || !BEFORE(src[j], src[i])) ? src[i++] : src[j++];
        }
        Match* t = src;
        src      = dst;
        dst      = t;
    }
    if (src != a)
        memcpy(a, src, n * sizeof *a);
#undef BEFORE
}

/**
 * Test the rules of the user agent, the common sheet and the tree that an element is in.
 * @param m (Matcher*)
 * @param host (Element*) of that tree, NULL for the document
 * @return (void)
 */
static void test_scope(Matcher* m, Element* host) {
    StyleEngine* se = m->se;
    test_tree(m, se->ua);
    const TreeStyles* t = tree_at(se, host);
    if (t && t->ix)
        test_tree(m, t->ix);
    if (se->common && !host)
        test_tree(m, index_of_sheet(se, se->common));
}

/**
 * Collect in se->m all rules matching an element, weakest first, for one pseudo or all.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (u8)
 * @param starting (bool)
 * @param bloom (const SelBloom*)
 * @return (void)
 */
void engine_match(StyleEngine* se, Element* e, u8 pseudo, bool starting, const SelBloom* bloom) {
    se->nmatch++;
    se->match_uses = 0;
    static Match* tmp;
    static size_t tmp_cap;
    se->m.n       = 0;
    Node* root    = node_root(&e->n);
    Element* host = host_of(root);
    u8 depth      = depth_of(host);
    bool quirks   = se->doc->quirks == QUIRKS_YES;
    Matcher m = {.se = se, .e = e, .bloom = bloom, .starting = starting, .rank = (u8)(255 - depth)};
    m.cx      = (SelCtx){.host    = host,
                         .bloom   = bloom,
                         .cache   = &se->cache,
                         .visited = SEL_VISITED_STATE,
                         .quirks  = quirks,
                         .pseudo  = pseudo};
    m.cx.pseudo_arg = se->match_name;
    m.cx.pseudo_el  = se->match_el;
    if (pseudo == SPE_SLIDER_TRACK || pseudo == SPE_SLIDER_THUMB)
        m.cx.pseudo_state = e->state & (EL_HOVER | EL_ACTIVE);
    test_scope(&m, host);
    m.bloom = m.cx.bloom = NULL;
    const TreeStyles* t  = e->shadow ? tree_at(se, e) : NULL;
    if (t && t->ix) {
        m.cx.host = e;
        m.rank    = (u8)(255 - depth - 1);
        test_range(&m, t->ix, index_find(t->ix, SEL_KEY_HOST, 0), 0);
    }
    int hops = 0;
    for (Element* s = slot_assigned(&e->n); s && hops < 64; s = slot_assigned(&s->n), hops++) {
        m.cx.host = host_of(node_root(&s->n));
        t         = m.cx.host ? tree_at(se, m.cx.host) : NULL;
        if (!t || !t->ix)
            continue;
        m.rank = (u8)(255 - depth_of(m.cx.host));
        test_range(&m, t->ix, index_find(t->ix, SEL_KEY_SLOTTED, 0), 0);
    }
    if (host && el_has(e, A_part))
        for (Element* h = host;; h = host_of(node_root(&h->n))) {
            t = tree_at(se, h);
            if (t && t->ix && t->ix->has_part) {
                m.cx.host = h;
                m.rank    = (u8)(255 - depth_of(h));
                test_range(&m, t->ix, index_find(t->ix, SEL_KEY_PART, 0), 0);
            }
            if (!h)
                break;
        }
    if (pseudo == SPE_NONE || pseudo == SPE_ANY)
        if (!starting) {
            Decls* in = engine_inline(se, e);
            if (in && in->d.n)
                vec_push(&se->m,
                         (Match){match_key(SPE_NONE, LV_AUTHOR, (u8)(255 - depth), true, 0xFFFF, 0),
                                 0, in, NULL});
            const Decls* hint = hints_for(se, e);
            if (hint)
                vec_push(&se->m,
                         (Match){match_key(SPE_NONE, LV_HINTS, 0, false, 0, 0), 0, hint, NULL});
        }
    sort_matches(se->m.p, se->m.n, &tmp, &tmp_cap);
    size_t w = 0;
    for (size_t i = 0; i < se->m.n; i++)
        if (!w || se->m.p[i].d != se->m.p[w - 1].d || se->m.p[i].k1 != se->m.p[w - 1].k1 ||
            se->m.p[i].k2 != se->m.p[w - 1].k2)
            se->m.p[w++] = se->m.p[i];
    se->m.n = w;
}

/**
 * Return the end of the run of matches with the pseudo-element of match `i`.
 * @param se (const StyleEngine*)
 * @param i (size_t)
 * @return (size_t)
 */
static size_t group_end(const StyleEngine* se, size_t i) {
    u64 p = se->m.p[i].k1 >> 57;
    while (i < se->m.n && se->m.p[i].k1 >> 57 == p)
        i++;
    return i;
}

/**
 * Return the first match for a pseudo-element or a later one.
 * @param se (const StyleEngine*)
 * @param pseudo (u8)
 * @return (size_t)
 */
static size_t group_start(const StyleEngine* se, u8 pseudo) {
    size_t i = 0;
    while (i < se->m.n && se->m.p[i].k1 >> 57 < pseudo)
        i++;
    return i;
}

enum { P_LINE = 1, P_LETTER = 2, P_MARKER = 4, P_HIGHLIGHT = 8, P_TEXT = P_LINE | P_LETTER };

/**
 * Return the restricted pseudo-elements that a longhand applies to, as P_ bits.
 * @param p (int)
 * @return (u8)
 */
static u8 pseudo_bits(int p) {
    static const struct {
        const char* prefix;
        u8 bits;
    } groups[] = {{"font-", P_TEXT | P_MARKER},
                  {"background-", P_TEXT},
                  {"text-decoration-", P_TEXT | P_HIGHLIGHT},
                  {"text-underline-", P_TEXT | P_HIGHLIGHT},
                  {"text-emphasis-", P_TEXT | P_MARKER},
                  {"ruby-", P_TEXT},
                  {"margin-", P_LETTER},
                  {"padding-", P_LETTER},
                  {"border-", P_LETTER},
                  {"animation-", P_MARKER},
                  {"transition-", P_MARKER}};

    static const struct {
        u16 p;
        u8 bits;
    } single[] = {{PROP_line_height, P_TEXT | P_MARKER},
                  {PROP_color, P_TEXT | P_MARKER | P_HIGHLIGHT},
                  {PROP_letter_spacing, P_TEXT | P_MARKER},
                  {PROP_word_spacing, P_TEXT | P_MARKER},
                  {PROP_text_transform, P_TEXT | P_MARKER},
                  {PROP_text_shadow, P_TEXT | P_MARKER | P_HIGHLIGHT},
                  {PROP_vertical_align, P_TEXT},
                  {PROP_float_, P_LETTER},
                  {PROP_box_shadow, P_LETTER},
                  {PROP_opacity, P_LETTER},
                  {PROP_content, P_MARKER},
                  {PROP_direction, P_MARKER},
                  {PROP_unicode_bidi, P_MARKER},
                  {PROP_white_space_collapse, P_MARKER},
                  {PROP_text_wrap_mode, P_MARKER},
                  {PROP_line_break, P_MARKER},
                  {PROP_word_break, P_MARKER},
                  {PROP_overflow_wrap, P_MARKER},
                  {PROP_hyphens, P_MARKER},
                  {PROP_cursor, P_MARKER},
                  {PROP_counter_reset, P_MARKER},
                  {PROP_counter_increment, P_MARKER},
                  {PROP_counter_set, P_MARKER},
                  {PROP_quotes, P_MARKER},

                  {PROP_text_indent, P_MARKER},
                  {PROP_text_align, P_MARKER},
                  {PROP_text_align_last, P_MARKER},
                  {PROP_background_color, P_HIGHLIGHT},
                  {PROP_text_fill_color, P_HIGHLIGHT},
                  {PROP_text_stroke_color, P_HIGHLIGHT},
                  {PROP_text_stroke_width, P_HIGHLIGHT},
                  {PROP_fill, P_HIGHLIGHT},
                  {PROP_stroke, P_HIGHLIGHT},
                  {PROP_stroke_width, P_HIGHLIGHT}};

    u8 bits = 0;
    for (size_t i = 0; i < ARRAY_LEN(groups); i++)
        if (str_starts(str_c(css_props[p].name), str_c(groups[i].prefix)))
            bits |= groups[i].bits;
    for (size_t i = 0; i < ARRAY_LEN(single); i++)
        if (single[i].p == p)
            bits |= single[i].bits;
    return bits;
}

/**
 * Test whether a longhand applies to a pseudo-element, which matters for those that are not boxes.
 * @param pseudo (int)
 * @param p (u16)
 * @return (bool)
 */
static bool pseudo_allows(int pseudo, u16 p) {
    static u8 ok[PROP_LONGHANDS];
    if (!ok[PROP_color])
        for (int i = 0; i < PROP_LONGHANDS; i++)
            ok[i] = pseudo_bits(i);
    switch (pseudo) {
    case PSEUDO_FIRST_LINE:
        return ok[p] & P_LINE;
    case PSEUDO_FIRST_LETTER:
        return ok[p] & P_LETTER;
    case PSEUDO_MARKER:
        return ok[p] & P_MARKER;
    case PSEUDO_SELECTION:
    case SPE_HIGHLIGHT - 1:
        return ok[p] & P_HIGHLIGHT;
    default:
        return true;
    }
}

typedef struct Group {
    const Decls* d;
    u64 k1;
    bool imp;
} Group;

typedef struct Casc {
    Winner win[PROP_LONGHANDS];
    u64 set[(PROP_LONGHANDS + 63) / 64];
    VEC(const Decl*) cust;
    VEC(u32) cust_grp;
    VEC(Group) g;
    bool reverts;
} Casc;

static _Thread_local struct {
    u32 *gen, *idx;
    size_t cap;
    u32 now;
} names;

static _Thread_local int cascading;
static _Thread_local VEC(struct LateWide {
    const RawVal* raw;
    u16 kw;
}) late;

/**
 * Return how many substitutions have so far turned into a CSS-wide keyword.
 * @return (size_t)
 */
size_t engine_nlate(void) { return late.n; }

/**
 * Record that a substitution gave revert or the like, so the cascade runs again.
 * @param raw (const RawVal*)
 * @param kw (u16)
 * @return (void)
 */
void engine_late_wide(const RawVal* raw, u16 kw) {
    if (!cascading)
        return;
    for (size_t i = 0; i < late.n; i++)
        if (late.p[i].raw == raw)
            return;
    vec_push(&late, ((struct LateWide){raw, kw}));
}

/**
 * The keyword that takes back a declaration, 0 for others.
 * @param v (const Val*)
 * @return (u16)
 */
static u16 rolls_back(const Val* v) {
    if (v->t == VT_WIDE)
        return v->kw == KW_revert || v->kw == KW_revert_layer || v->kw == KW_revert_rule ? v->kw
                                                                                         : 0;
    if (late.n && (v->t == VT_RAW || v->t == VT_PENDING))
        for (size_t i = 0; i < late.n; i++)
            if (late.p[i].raw == v->raw)
                return late.p[i].kw;
    return 0;
}

/**
 * Let the declarations of one group win over the earlier ones.
 * @param c (Casc*)
 * @param gi (u32)
 * @param pseudo (int)
 * @param seq (u32*)
 * @return (void)
 */
static void apply_group(Casc* c, u32 gi, int pseudo, u32* seq) {
    const Group* g = &c->g.p[gi];
    const Decl *d = g->d->d.p, *end = d + g->d->d.n;
    for (; d < end; d++) {
        if (d->important != g->imp)
            continue;
        if (rolls_back(d->v))
            c->reverts = true;
        if (d->prop < PROP_LONGHANDS) {
            if (pseudo >= PSEUDO_MARKER && !pseudo_allows(pseudo, d->prop))
                continue;
            c->win[d->prop] = (Winner){.v = d->v, .order = ++*seq, .from = g->d};
            c->set[d->prop / 64] |= 1ull << (d->prop % 64);
        } else if (d->prop == PROP_CUSTOM) {
            Atom a = d->custom;
            if (a >= names.cap) {
                size_t cap = MAX(names.cap * 2, (size_t)a + 1024);
                names.gen  = xreallocarray(names.gen, cap, sizeof(u32));
                names.idx  = xreallocarray(names.idx, cap, sizeof(u32));
                memset(names.gen + names.cap, 0, (cap - names.cap) * sizeof(u32));
                names.cap = cap;
            }
            if (names.gen[a] == names.now) {
                c->cust.p[names.idx[a]]     = d;
                c->cust_grp.p[names.idx[a]] = gi;
            } else {
                names.gen[a] = names.now;
                names.idx[a] = (u32)c->cust.n;
                vec_push(&c->cust, d);
                vec_push(&c->cust_grp, gi);
            }
        }
    }
}

/**
 * Important declarations win in the opposite order of origins, trees and layers.
 * @param k (u64)
 * @return (u64)
 */
static u64 important_key(u64 k) {
    u64 lv = k >> 55 & 3, rank = k >> 47 & 255, layer = k >> 30 & 0xFFFF;
    return (k & ~((3ull << 55) | (255ull << 47) | (0xFFFFull << 30))) | (3 - lv) << 55 |
           (255 - rank) << 47 | (0xFFFF - layer) << 30;
}

/**
 * What a declaration that rolls back gives way to: the best one below it that is not in the same
 * origin (or layer).
 * @param c (const Casc*)
 * @param gi (u32)
 * @param prop (int)
 * @param custom (Atom)
 * @param v (const Val*)
 * @param wm (u8)
 * @param dir (u8)
 * @param where (u32*)
 * @return (const Decl*)
 */
static const Decl* roll_back(const Casc* c, u32 gi, int prop, Atom custom, const Val* v, u8 wm,
                             u8 dir, u32* where) {
    for (;;) {
        const Group* g  = &c->g.p[gi];
        u64 lv          = g->k1 >> 55 & 3;
        u32 j           = gi;
        const Decl* hit = NULL;
        while (!hit && j-- > 0) {
            const Group* h = &c->g.p[j];
            u64 hl         = h->k1 >> 55 & 3;
            if (rolls_back(v) == KW_revert
                    ? (lv == LV_UA || (hl >= LV_HINTS && lv >= LV_HINTS) || hl >= lv)
                    : rolls_back(v) == KW_revert_layer && h->k1 >> 30 == g->k1 >> 30)
                continue;
            for (size_t i = h->d->d.n; i-- > 0 && !hit;) {
                const Decl* d = &h->d->d.p[i];
                if (d->important != h->imp || d->custom != custom)
                    continue;
                if (d->prop == prop ||
                    (!custom && d->prop >= PROP_FIRST_LOGICAL && d->prop < PROP_LONGHANDS &&
                     logical_to_physical(d->prop, wm, dir) == prop))
                    hit = d;
            }
        }
        if (!hit)
            return NULL;
        *where = j;
        if (!rolls_back(hit->v))
            return hit;
        gi = j;
        v  = hit->v;
    }
}

/**
 * Return the index of the group a winning declaration came from.
 * @param c (const Casc*)
 * @param w (const Winner*)
 * @param prop (int)
 * @return (u32)
 */
static u32 group_of(const Casc* c, const Winner* w, int prop) {
    for (u32 i = (u32)c->g.n; i-- > 0;)
        if (c->g.p[i].d == w->from) {
            for (size_t k = 0; k < w->from->d.n; k++)
                if (w->from->d.p[k].v == w->v && w->from->d.p[k].important == c->g.p[i].imp &&
                    (w->from->d.p[k].prop == prop || w->from->d.p[k].prop >= PROP_FIRST_LOGICAL))
                    return i;
        }
    return 0;
}

/**
 * Report whether a longhand is in a bitset.
 * @param set (const u64*)
 * @param p (int)
 * @return (bool)
 */
static bool has(const u64* set, int p) { return set[p / 64] >> (p % 64) & 1; }

/**
 * Resolve a winning revert, revert-layer or revert-rule to the declaration it falls back to.
 * @param c (Casc*)
 * @param p (int)
 * @param wm (u8)
 * @param dir (u8)
 * @return (void)
 */
static void unroll(Casc* c, int p, u8 wm, u8 dir) {
    if (!has(c->set, p) || !rolls_back(c->win[p].v))
        return;
    u32 at;
    const Decl* d = roll_back(c, group_of(c, &c->win[p], p), p, 0, c->win[p].v, wm, dir, &at);
    if (d) {
        c->win[p].v    = d->v;
        c->win[p].as   = d->prop >= PROP_FIRST_LOGICAL ? d->prop : 0;
        c->win[p].from = c->g.p[at].d;
    } else
        c->set[p / 64] &= ~(1ull << (p % 64));
}

/**
 * Apply all declarations in cascade order: normal ones, animations, important ones, `over`.
 * @param k (Casc*)
 * @param pseudo (int)
 * @param ms (const Match*)
 * @param n (size_t)
 * @param anim (const Decls*)
 * @param over (const Decls*)
 * @return (void)
 */
static void gather(Casc* k, int pseudo, const Match* ms, size_t n, const Decls* anim,
                   const Decls* over) {
    u32 seq    = 0;
    size_t imp = 0;
    for (size_t i = 0; i < n; i++) {
        vec_push(&k->g, (Group){ms[i].d, ms[i].k1, false});
        imp += ms[i].d->has_important;
        apply_group(k, (u32)i, pseudo, &seq);
    }
    const u64 top = match_key(0, LV_AUTHOR, 255, true, 0xFFFF, 0x3FFFFFFF);
    if (anim) {
        vec_push(&k->g, (Group){anim, top, false});
        apply_group(k, (u32)k->g.n - 1, pseudo, &seq);
    }
    if (imp) {
        VEC(Match) im = {0};
        for (size_t i = 0; i < n; i++)
            if (ms[i].d->has_important)
                vec_push(&im, (Match){important_key(ms[i].k1), ms[i].k2, ms[i].d, NULL});
        Match* t  = NULL;
        size_t tc = 0;
        sort_matches(im.p, im.n, &t, &tc);
        free(t);
        for (size_t i = 0; i < im.n; i++) {
            vec_push(&k->g, (Group){im.p[i].d, important_key(im.p[i].k1), true});
            apply_group(k, (u32)k->g.n - 1, pseudo, &seq);
        }
        vec_free(&im);
    }
    if (over) {
        vec_push(&k->g, (Group){over, top, false});
        apply_group(k, (u32)k->g.n - 1, pseudo, &seq);
    }
}

/**
 * Replace custom properties set to revert or revert-layer by what they roll back to.
 * @param k (Casc*)
 * @return (void)
 */
static void unroll_customs(Casc* k) {
    size_t w = 0;
    for (size_t i = 0; i < k->cust.n; i++) {
        const Decl* d = k->cust.p[i];
        u32 at;
        if (rolls_back(d->v))
            d = roll_back(k, k->cust_grp.p[i], PROP_CUSTOM, d->custom, d->v, 0, 0, &at);
        if (d)
            k->cust.p[w++] = d;
    }
    k->cust.n = w;
}

/**
 * Report whether any flow-relative longhand is declared.
 * @param k (const Casc*)
 * @return (bool)
 */
static bool has_logical(const Casc* k) {
    const size_t first = PROP_FIRST_LOGICAL / 64;
    bool any           = k->set[first] >> (PROP_FIRST_LOGICAL % 64) != 0;
    for (size_t w = first + 1; w < ARRAY_LEN(k->set); w++)
        any |= k->set[w] != 0;
    return any;
}

/**
 * Find the writing mode and direction that flow-relative properties are mapped by.
 * @param k (const Casc*)
 * @param in (const ComputeIn*)
 * @param wm (u8*)
 * @param dir (u8*)
 * @return (void)
 */
static void flow_of(const Casc* k, const ComputeIn* in, u8* wm, u8* dir) {
    static const u16 two[]      = {PROP_direction, PROP_writing_mode};
    u8* dst[]                   = {dir, wm};
    u64 only[ARRAY_LEN(k->set)] = {0};
    bool slow                   = false;
    for (int i = 0; i < 2; i++) {
        int p = two[i];
        if (!has(k->set, p))
            continue;
        only[p / 64] |= 1ull << (p % 64);
        const Val* v = k->win[p].v;
        if (v->t == VT_KW)
            *dst[i] = (u8)grammar_kw_index(prop_grammar(p), v->kw);
        else if (v->t == VT_WIDE) {
            if (v->kw == KW_initial)
                *dst[i] = 0;
        } else
            slow = true;
    }
    if (slow) {
        ComputeIn x       = *in;
        x.set             = only;
        ComputedStyle* cs = style_compute(&x);
        *dir              = cs->direction;
        *wm               = cs->writing_mode;
        style_unref(cs);
    }
}

/**
 * Let flow-relative declarations compete by order with the physical ones they map to.
 * @param k (Casc*)
 * @param wm (u8)
 * @param dir (u8)
 * @return (void)
 */
static void map_logical(Casc* k, u8 wm, u8 dir) {
    for (size_t w = PROP_FIRST_LOGICAL / 64; w < ARRAY_LEN(k->set); w++)
        for (u64 m = k->set[w]; m; m &= m - 1) {
            int l = (int)(w * 64) + __builtin_ctzll(m);
            if (l < PROP_FIRST_LOGICAL)
                continue;
            int p = logical_to_physical(l, wm, dir);
            if (!has(k->set, p) || k->win[p].order < k->win[l].order) {
                k->win[p]    = k->win[l];
                k->win[p].as = (u16)l;
                k->set[p / 64] |= 1ull << (p % 64);
            }
        }
}

/**
 * Report whether an author or hint sets a background or border, which disables the native look of
 * a control (css-ui-4, 7.2).
 * @param k (const Casc*)
 * @return (bool)
 */
static bool authored_box(const Casc* k) {
    static const u16 box[] = {PROP_background_color,
                              PROP_background_image,
                              PROP_border_top_color,
                              PROP_border_right_color,
                              PROP_border_bottom_color,
                              PROP_border_left_color,
                              PROP_border_top_style,
                              PROP_border_right_style,
                              PROP_border_bottom_style,
                              PROP_border_left_style,
                              PROP_border_top_width,
                              PROP_border_right_width,
                              PROP_border_bottom_width,
                              PROP_border_left_width,
                              PROP_border_image_source,
                              PROP_border_top_left_radius,
                              PROP_border_top_right_radius,
                              PROP_border_bottom_right_radius,
                              PROP_border_bottom_left_radius,
                              PROP_border_image_slice,
                              PROP_border_image_width,
                              PROP_border_image_outset,
                              PROP_border_image_repeat,
                              PROP_background_attachment,
                              PROP_background_position_x,
                              PROP_background_position_y,
                              PROP_background_clip,
                              PROP_background_origin,
                              PROP_background_size};
    for (size_t i = 0; i < ARRAY_LEN(box); i++) {
        if (!has(k->set, box[i]))
            continue;
        const u32 at = group_of(k, &k->win[box[i]], box[i]);
        if (at < k->g.n &&
            (k->g.p[at].imp ? 3 - (k->g.p[at].k1 >> 55 & 3) : k->g.p[at].k1 >> 55 & 3) >= LV_HINTS)
            return true;
    }
    return false;
}

/**
 * Tell whether an element is a drop-down that is asked to look like a plain box with an arrow.
 * @param e (const Element*)
 * @param pseudo (int)
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
static bool is_plain_menu(const Element* e, int pseudo, const ComputedStyle* cs) {
    enum { MENULIST_BUTTON = 3 };

    return cs->appearance == MENULIST_BUTTON && pseudo < 0 && e && e->tag == T_select &&
           !el_has(e, A_multiple);
}

/**
 * Tell whether an element, or the backdrop of one, is in the top layer.
 * @param e (const Element*) or NULL
 * @param pseudo (int)
 * @return (bool)
 */
static bool in_top_layer(const Element* e, int pseudo) {
    return e && (pseudo < 0 || pseudo == PSEUDO_BACKDROP) && e->state & EL_TOP_LAYER;
}

/**
 * Cascade matches and compute the style, taking substituted keywords as recorded so far.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @param ms (const Match*)
 * @param n (size_t)
 * @param parent (const ComputedStyle*)
 * @param blockify (bool)
 * @param anim (const Decls*)
 * @param over (const Decls*)
 * @return (ComputedStyle*)
 */
static ComputedStyle* cascade_once(StyleEngine* se, Element* e, int pseudo, const Match* ms,
                                   size_t n, const ComputedStyle* parent, bool blockify,
                                   const Decls* anim, const Decls* over) {
    se->ncascade++;
    static Casc c;
    static bool busy;
    Casc *own = busy ? xcalloc(1, sizeof *own) : NULL, *k = own ? own : &c;
    if (!own)
        busy = true;
    memset(k->set, 0, sizeof k->set);
    k->cust.n = k->cust_grp.n = k->g.n = 0;
    k->reverts                         = false;
    names.now++;
    gather(k, pseudo, ms, n, anim, over);
    const ComputedStyle* root = pseudo < 0 && !parent ? NULL : root_style(se);
    if (root == NULL && parent)
        root = parent;
    ComputeIn in = {.se       = se,
                    .el       = e,
                    .pseudo   = pseudo,
                    .parent   = parent,
                    .root     = parent ? root : NULL,
                    .win      = k->win,
                    .set      = k->set,
                    .customs  = k->cust.p,
                    .blockify = blockify};
    if (k->reverts) {
        unroll_customs(k);
        unroll(k, PROP_direction, 0, 0);
        unroll(k, PROP_writing_mode, 0, 0);
    }
    in.ncustoms = (int)k->cust.n;
    u8 wm = parent ? parent->writing_mode : 0, dir = parent ? parent->direction : 0;
    if (has_logical(k)) {
        if (has(k->set, PROP_direction) || has(k->set, PROP_writing_mode))
            flow_of(k, &in, &wm, &dir);
        map_logical(k, wm, dir);
    }
    if (k->reverts)
        for (int p = 0; p < PROP_FIRST_LOGICAL; p++)
            unroll(k, p, wm, dir);
    ComputedStyle* cs = style_compute(&in);
    if (!over || !decls_find(over, PROP_overlay, 0))
        cs->overlay = in_top_layer(e, pseudo);
    if (cs->appearance && !cs->author_box)
        cs->author_box = authored_box(k) || is_plain_menu(e, pseudo, cs);
    if (own) {
        vec_free(&own->cust);
        vec_free(&own->cust_grp);
        vec_free(&own->g);
        free(own);
    } else
        busy = false;
    return cs;
}

/**
 * Cascade matches and compute the style, again while var() yields revert; caller owns it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @param ms (const Match*)
 * @param n (size_t)
 * @param parent (const ComputedStyle*)
 * @param blockify (bool)
 * @param anim (const Decls*)
 * @param over (const Decls*)
 * @return (ComputedStyle*)
 */
ComputedStyle* engine_cascade(StyleEngine* se, Element* e, int pseudo, const Match* ms, size_t n,
                              const ComputedStyle* parent, bool blockify, const Decls* anim,
                              const Decls* over) {
    const size_t outer = late.n;
    for (int tries = 0;; tries++) {
        const size_t was = late.n;
        cascading++;
        ComputedStyle* cs = cascade_once(se, e, pseudo, ms, n, parent, blockify, anim, over);
        cascading--;
        if (late.n == was || tries == 8) {
            late.n = outer;
            return cs;
        }
        style_unref(cs);
    }
}

/**
 * Empty the style sharing cache, releasing its references.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void share_clear(StyleEngine* se) {
    vars_cache_clear(se);
    if (!se->share_used)
        return;
    for (u32 i = 0; i < se->share_slots; i++) {
        ShareEnt* s = &se->share[i];
        if (s->cs) {
            style_unref(s->cs);
            style_unref(s->parent);
            free(s->d);
        }
    }
    memset(se->share, 0, se->share_slots * sizeof *se->share);
    se->share_used = 0;
}

/**
 * Empty the style sharing cache from another CSS module.
 * @param se (StyleEngine*)
 * @return (void)
 */
void engine_share_clear(StyleEngine* se) { share_clear(se); }

/**
 * Find the ways of the sharing cache that a hash belongs to.
 * @param se (StyleEngine*)
 * @param hash (u64)
 * @return (ShareEnt*) SHARE_WAYS entries
 */
static ShareEnt* share_set(StyleEngine* se, u64 hash) {
    return &se->share[hash & (se->share_slots - 1) & ~(u64)(SHARE_WAYS - 1)];
}

/**
 * Make the sharing cache, or make it four times as large.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void share_grow(StyleEngine* se) {
    ShareEnt* old   = se->share;
    u32 nold        = se->share_slots;
    se->share_slots = nold ? MIN(nold * 4, (u32)SHARE_SLOTS_MAX) : SHARE_SLOTS_MIN;
    se->share       = xcalloc(se->share_slots, sizeof *se->share);

    for (u32 i = 0; i < nold; i++) {
        if (!old[i].cs)
            continue;
        ShareEnt* s = share_set(se, old[i].hash);
        while (s->cs)
            s++;
        *s = old[i];
    }
    free(old);
}

/**
 * Find an empty entry for a hash, enlarging the table or dropping the older entry of its set.
 * @param se (StyleEngine*)
 * @param hash (u64)
 * @return (ShareEnt*)
 */
static ShareEnt* share_entry(StyleEngine* se, u64 hash) {
    for (;;) {
        ShareEnt* set = se->share ? share_set(se, hash) : NULL;
        for (int w = 0; set && w < SHARE_WAYS; w++)
            if (!set[w].cs) {
                se->share_used++;
                return &set[w];
            }
        if (se->share_slots < SHARE_SLOTS_MAX) {
            share_grow(se);
            continue;
        }
        style_unref(set[SHARE_WAYS - 1].cs);
        style_unref(set[SHARE_WAYS - 1].parent);
        free(set[SHARE_WAYS - 1].d);
        for (int w = SHARE_WAYS - 1; w > 0; w--)
            set[w] = set[w - 1];
        return &set[0];
    }
}

/**
 * Return the language that an element says it has.
 * @param e (const Element*)
 * @return (Atom) 0: it says nothing, 0xFFFFFFFF: it is empty
 */
static Atom own_lang(const Element* e) {
    const Attr* l = el_attr_ns(e, ATOM("http://www.w3.org/XML/1998/namespace"), A_lang);
    if (!l)
        l = el_attr(e, A_lang);
    if (!l)
        return 0;
    const Atom lang = atom_lower(l->value);
    return lang ? lang : 0xFFFFFFFF;
}

/**
 * Store a newly computed style in the sharing cache.
 * @param se (StyleEngine*)
 * @param h (u64)
 * @param parent (ComputedStyle*)
 * @param cs (ComputedStyle*)
 * @param ms (const Match*)
 * @param n (size_t)
 * @param pseudos (u64)
 * @param lang (Atom)
 * @param flags (u8)
 * @param pseudo (int)
 * @return (void)
 */
static void share_store(StyleEngine* se, u64 h, ComputedStyle* parent, ComputedStyle* cs,
                        const Match* ms, size_t n, u64 pseudos, Atom lang, u8 flags, int pseudo) {
    ShareEnt* s       = share_entry(se, h);
    *s                = (ShareEnt){.hash    = h,
                                   .parent  = parent,
                                   .cs      = cs,
                                   .n       = (u32)n,
                                   .pseudos = pseudos,
                                   .lang    = lang,
                                   .flags   = flags,
                                   .pseudo  = (u8)(pseudo + 1),
                                   .d = n > SHARE_INLINE ? xmalloc(n * sizeof(Decls*)) : NULL};
    const Decls** dst = s->d ? s->d : s->small;
    for (size_t i = 0; i < n; i++)
        dst[i] = ms[i].d;
    style_ref(cs);
    style_ref(parent);
}

/**
 * Return the style for a list of matches, from the sharing cache if possible; caller owns it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @param ms (const Match*)
 * @param n (size_t)
 * @param parent (ComputedStyle*)
 * @param blockify (bool)
 * @param pseudos (u64)
 * @return (ComputedStyle*)
 */
static ComputedStyle* resolve(StyleEngine* se, Element* e, int pseudo, const Match* ms, size_t n,
                              ComputedStyle* parent, bool blockify, u64 pseudos) {
    const Atom lang = pseudo < 0 ? own_lang(e) : 0;

    u8 flags = blockify | (pseudo < 0 && el_is(&e->n, T_noscript)) << 1;
    u64 h    = ((uintptr_t)parent >> 4) * 0x9E3779B97F4A7C15ull ^ pseudos ^ (u64)lang << 32 ^
               (u64)(pseudo + 1) << 8 ^ flags;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uintptr_t)ms[i].d >> 4) * 0x9E3779B97F4A7C15ull ^ h >> 29;
    h ^= h >> 32;
    bool cacheable = n <= 256 && !e->transition;
    ShareEnt* set  = se->share ? share_set(se, h) : NULL;
    if (cacheable && set)
        for (int w = 0; w < SHARE_WAYS; w++) {
            ShareEnt* s = &set[w];
            if (!s->cs || s->hash != h || s->parent != parent || s->n != n ||
                s->pseudos != pseudos || s->lang != lang || s->flags != flags ||
                s->pseudo != (u8)(pseudo + 1))
                continue;
            const Decls* const* ds = s->d ? s->d : s->small;
            bool same              = true;
            for (size_t i = 0; i < n && same; i++)
                same = ds[i] == ms[i].d;
            if (!same)
                continue;
            style_ref(s->cs);
            cs_priv(s->cs)->uses |= se->match_uses & ~(SU_ATTR | SU_CONTAINER);
            return s->cs;
        }
    vars_cache(pseudo >= 0 || !e->inline_style);
    ComputedStyle* cs = engine_cascade(se, e, pseudo, ms, n, parent, blockify, NULL, NULL);
    vars_cache(false);
    StylePriv* p = cs_priv(cs);
    p->pseudos   = pseudos;
    if (blockify)
        p->uses |= SU_BLOCKIFIED;
    p->uses |= se->match_uses & ~(SU_ATTR | SU_CONTAINER);
    if (cacheable && !(p->uses & (SU_ATTR | SU_CONTAINER)) && !(pseudo < 0 && e->inline_style))
        share_store(se, h, parent, cs, ms, n, pseudos, lang, flags, pseudo);
    return cs;
}

/**
 * Report whether a display type is a flex or grid container, which blockifies children.
 * @param d (u8)
 * @return (bool)
 */
static bool is_flexy(u8 d) {
    return d == DISP_FLEX || d == DISP_INLINE_FLEX || d == DISP_GRID || d == DISP_INLINE_GRID;
}

/**
 * Return a bitset of the pseudo-elements the current matches style.
 * @param se (const StyleEngine*)
 * @return (u64)
 */
static u64 pseudos_of(const StyleEngine* se) {
    u64 m = 0;
    for (size_t i = 0; i < se->m.n; i++)
        m |= 1ull << (se->m.p[i].k1 >> 57);
    return m & ~1ull;
}

/**
 * Does the pseudo-element exist, given its style and its element's?
 * @param e (const Element*)
 * @param pseudo (int)
 * @param own (const ComputedStyle*)
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
static bool generated(const Element* e, int pseudo, const ComputedStyle* own,
                      const ComputedStyle* cs) {
    if (own->display == DISP_NONE && pseudo != PSEUDO_BACKDROP)
        return false;
    if (pseudo == PSEUDO_BEFORE || pseudo == PSEUDO_AFTER)
        return cs->content.n && cs->display != DISP_NONE;
    if (pseudo == PSEUDO_MARKER)
        return own->display == DISP_LIST_ITEM;
    if (pseudo == PSEUDO_BACKDROP)
        return e->state & EL_ON_TOP && cs->display != DISP_NONE && own->display != DISP_NONE;
    return true;
}

enum { NO_ANIM = -1 };

/**
 * Compute a pseudo-element's style from the current matches; NULL when it makes no box.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @param own (ComputedStyle*)
 * @param old (ComputedStyle*)
 * @param why (int)
 * @param moves (bool)
 * @return (ComputedStyle*)
 */
static ComputedStyle* pseudo_style(StyleEngine* se, Element* e, int pseudo, ComputedStyle* own,
                                   ComputedStyle* old, int why, bool moves) {
    size_t a = group_start(se, (u8)(pseudo + 1)),
           b = a < se->m.n && se->m.p[a].k1 >> 57 == (u64)pseudo + 1 ? group_end(se, a) : a;
    if (a == b)
        return NULL;
    if ((pseudo == PSEUDO_MARKER && own->display != DISP_LIST_ITEM) ||
        (pseudo == PSEUDO_BACKDROP && !(e->state & EL_ON_TOP)))
        return NULL;
    static VEC(Match) live;
    live.n = 0;
    for (size_t i = a; i < b; i++)
        if (!se->m.p[i].later || container_ok(se, e, true, se->m.p[i].later))
            vec_push(&live, se->m.p[i]);
    if (!live.n)
        return NULL;
    bool blockify     = pseudo <= PSEUDO_AFTER && is_flexy(own->display);
    ComputedStyle* cs = resolve(se, e, pseudo, live.p, live.n, own, blockify, 0);
    if (why != NO_ANIM)
        cs = anim_restyle(se, e, pseudo, old, cs, own, blockify, live.p, live.n, (Why)why, moves);
    if (generated(e, pseudo, own, cs))
        return cs;
    style_unref(cs);
    return NULL;
}

/**
 * Match and compute an element's style without animations; the caller owns it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param parent (ComputedStyle*)
 * @param blockify (bool)
 * @param bloom (const SelBloom*)
 * @return (ComputedStyle*)
 */
static ComputedStyle* element_style(StyleEngine* se, Element* e, ComputedStyle* parent,
                                    bool blockify, const SelBloom* bloom) {
    if (e->transition)
        transition_match(se, e);
    else
        engine_match(se, e, SPE_ANY, false, bloom);
    size_t n = se->m.n && !(se->m.p[0].k1 >> 57) ? group_end(se, 0) : 0;
    return resolve(se, e, -1, se->m.p, n, parent, blockify || !parent, pseudos_of(se));
}

/**
 * Return the parent in the flat tree; also for nodes that no slot takes.
 * @param n (Node*)
 * @return (Node*)
 */
static Node* flat_up(Node* n) {
    Node* p = n->parent;
    if (p && p->is_shadow_root)
        return &((ShadowRoot*)p)->host->n;
    if (!p)
        return n->is_shadow_root ? &((ShadowRoot*)n)->host->n : NULL;
    if (p->type == NODE_ELEMENT && ((Element*)p)->shadow) {
        Element* s = slot_assigned(n);
        if (s)
            return &s->n;
    }
    return p;
}

/**
 * Mark a node for restyling, and the path to it.
 * @param n (Node*)
 * @return (void)
 */
void engine_mark(Node* n) {
    if (!n->in_document || n->dirty_style)
        return;
    n->dirty_style = 1;
    for (Node* p = flat_up(n); p && !p->dirty_child_style; p = flat_up(p))
        p->dirty_child_style = 1;
}

/**
 * Mark a node and the path to it for a rebuild or a layout, by DAMAGE_* bits.
 * @param n (Node*)
 * @param dmg (int)
 * @return (void)
 */
static void mark_damage(Node* n, int dmg) {
    if (dmg & DAMAGE_TREE && !n->dirty_tree) {
        n->dirty_tree = 1;
        for (Node* p = flat_up(n); p && !p->dirty_child_tree; p = flat_up(p))
            p->dirty_child_tree = 1;
    }
    if (dmg & (DAMAGE_LAYOUT | DAMAGE_TREE) && !n->dirty_layout) {
        n->dirty_layout = 1;
        for (Node* p = flat_up(n); p && !p->dirty_child_layout; p = flat_up(p))
            p->dirty_child_layout = 1;
    }
}

/**
 * Mark a node and the path to it as having a new style object.
 * @param n (Node*)
 * @return (void)
 */
static void mark_restyled(Node* n) {
    n->restyled = 1;
    for (Node* p = flat_up(n); p && !p->child_restyled; p = flat_up(p))
        p->child_restyled = 1;
}

/**
 * What walk_next() comes to once it is through with n and all in it.
 * @param n (Node*)
 * @param root (const Node*)
 * @return (Node*)
 */
static Node* walk_after(Node* n, const Node* root) {
    while (n != root) {
        if (n->next && !n->is_shadow_root)
            return n->next;
        if (n->is_shadow_root) {
            Element* h = ((ShadowRoot*)n)->host;
            n          = &h->n;
            if (n->first)
                return n->first;
            continue;
        }
        n = n->parent;
    }
    return NULL;
}

/**
 * Preorder over a subtree including shadow trees.
 * @param n (Node*)
 * @param root (const Node*)
 * @return (Node*)
 */
static Node* walk_next(Node* n, const Node* root) {
    if (is_el(n) && ((Element*)n)->shadow)
        return ((Element*)n)->shadow;
    return n->first ? n->first : walk_after(n, root);
}

/**
 * Release the styles of an element and its pseudo-elements.
 * @param e (Element*)
 * @return (void)
 */
static void drop_style(Element* e) {
    if (e->style) {
        style_unref(e->style);
        e->style = NULL;
    }
    for (int i = 0; i < 4; i++)
        if (e->pseudo_style[i]) {
            style_unref(e->pseudo_style[i]);
            e->pseudo_style[i] = NULL;
        }
}

/**
 * Drop the styles below a node that is no longer rendered and cancel their animations.
 * @param se (StyleEngine*)
 * @param root (Node*)
 * @return (void)
 */
static void drop_flat(StyleEngine* se, Node* root) {
    for (Node* n = flat_first(root); n;) {
        bool in = !is_el(n) || ((Element*)n)->style;
        if (is_el(n) && in) {
            if (se->nlazy)
                lazy_drop(se, (Element*)n, false);
            if (se->recs.n)
                anim_unrendered(se, (Element*)n, -2);
            drop_style((Element*)n);
        }
        Node* k = in ? flat_first(n) : NULL;
        while (!k && n) {
            k = flat_next(n);
            if (!k) {
                n = flat_parent(n);
                if (n == root)
                    n = NULL;
            }
        }
        n = k;
    }
}

/**
 * Light children without a slot and fallback content of a filled slot are outside the flat tree.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (void)
 */
static void drop_unrendered(StyleEngine* se, Element* e) {
    bool slot = el_is(&e->n, T_slot) && slot_first(e);
    if (e->shadow || slot)
        for (Node* k = e->n.first; k; k = k->next) {
            if (!is_el(k) || !((Element*)k)->style || (!slot && slot_assigned(k)))
                continue;
            for (Node* n = k; n; n = walk_next(n, k))
                if (is_el(n)) {
                    if (se->nlazy)
                        lazy_drop(se, (Element*)n, false);
                    if (se->recs.n)
                        anim_unrendered(se, (Element*)n, -2);
                    drop_style((Element*)n);
                }
        }
}

/**
 * Return the damage between two styles, either of which may be NULL.
 * @param a (ComputedStyle*)
 * @param b (ComputedStyle*)
 * @param inh (bool*)
 * @param moved (u64*) see style_diff(); NULL is fine
 * @return (int)
 */
static int diff(ComputedStyle* a, ComputedStyle* b, bool* inh, u64* moved) {
    u64 unused;
    if (!moved)
        moved = &unused;
    if (inh)
        *inh = a != b;
    *moved = a == b ? 0 : ANY_PROP;
    if (a == b)
        return 0;
    if (!a || !b)
        return DAMAGE_TREE | DAMAGE_LAYOUT | DAMAGE_PAINT;
    varset_unify(cs_priv(a)->vars, &cs_priv(b)->vars);
    return style_diff(a, b, inh, moved);
}

/**
 * Recompute the pseudo-element styles of an element after it changed; returns the damage.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param cs (ComputedStyle*)
 * @param before (u64)
 * @param why (Why)
 * @param moves (bool)
 * @return (int)
 */
static int restyle_pseudos(StyleEngine* se, Element* e, ComputedStyle* cs, u64 before, Why why,
                           bool moves) {
    int dmg = 0;
    u64 now = cs_priv(cs)->pseudos;
    if ((now | before) & (15 << SPE_BEFORE))
        for (int p = 0; p < 4; p++) {
            ComputedStyle *old = e->pseudo_style[p],
                          *new = now >> (p + 1) & 1 ? pseudo_style(se, e, p, cs, old, why, moves)
                                                    : NULL;
            if (!old && !new)
                continue;
            if (!new && se->recs.n)
                anim_unrendered(se, e, p);
            dmg |= diff(old, new, NULL, NULL);
            style_unref(old);
            e->pseudo_style[p] = new;
        }
    u64 rest = ~(u64)(15 << SPE_BEFORE);
    if ((now ^ before) & rest)
        dmg |= DAMAGE_TREE | DAMAGE_LAYOUT | DAMAGE_PAINT;
    if (se->nlazy)
        for (LazyStyle* l = se->lazy[lazy_slot(e)]; l; l = l->next) {
            if (l->e != e || l->pseudo < 0)
                continue;
            bool on_demand = l->pseudo == PSEUDO_SELECTION || l->pseudo >= LAZY_HIGHLIGHT;
            ComputedStyle* new =
                on_demand ? NULL : pseudo_style(se, e, l->pseudo, cs, NULL, NO_ANIM, false);
            dmg |= on_demand ? DAMAGE_PAINT : diff(l->cs, new, NULL, NULL);
            style_unref(l->cs);
            l->cs = new;
            if (!new)
                l->pseudo = 1000;
        }
    return dmg;
}

/**
 * Return the SU_* dependencies of an element and its pseudo-elements.
 * @param e (const Element*)
 * @return (u16)
 */
static u16 uses_of(const Element* e) {
    u16 u = cs_priv(e->style)->uses;
    for (int i = 0; i < 4; i++)
        if (e->pseudo_style[i])
            u |= cs_priv(e->pseudo_style[i])->uses;
    return u;
}

typedef struct Frame {
    Node* n;
    ComputedStyle* cs;
    bool force, deep, changed, flexy, tick, moves;
    u64 moved;
} Frame;

/**
 * Report whether a change makes an element another kind of query container.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool other_container(const ComputedStyle* a, const ComputedStyle* b) {
    return a->container_type != b->container_type || a->container_scrolls != b->container_scrolls ||
           (a->container_type &&
            (no_container(a) != no_container(b) || !a->writing_mode != !b->writing_mode));
}

/**
 * Report whether container queries against an element may now give another answer.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool container_changed(const ComputedStyle* a, const ComputedStyle* b) {
    if (other_container(a, b) || !style_prop_eq(a, b, PROP_container_name))
        return true;
    if (a->font_size != b->font_size || !style_prop_eq(a, b, PROP_font_family) ||
        !style_prop_eq(a, b, PROP_line_height))
        return true;
    if (b->container_scrolls && a->direction != b->direction)
        return true;
    return ((a->container_type || a->container_scrolls) && a->writing_mode != b->writing_mode) ||
           !varset_eq(cs_priv(a)->vars, cs_priv(b)->vars);
}

/**
 * Mark everything the rules of a tree can reach, including its host and slotted nodes.
 * @param se (StyleEngine*)
 * @param t (TreeStyles*)
 * @return (void)
 */
static void tree_restyle(StyleEngine* se, TreeStyles* t) {
    if (!t->host) {
        se->all = true;
        return;
    }
    if (t->ix && t->ix->has_part) {
        for (Node* n = t->root; n; n = walk_next(n, t->root))
            if (is_el(n))
                engine_mark(n);
    } else
        for (Node* n = t->root; n; n = node_next(n, t->root))
            if (is_el(n))
                engine_mark(n);
    engine_mark(&t->host->n);
    for (Node* n = t->host->n.first; n; n = n->next)
        if (is_el(n))
            engine_mark(n);
    for (Node* n = t->root; n; n = node_next(n, t->root))
        if (el_is(n, T_slot))
            for (Node* s = slot_first((Element*)n); s; s = slot_next(s))
                if (is_el(s))
                    engine_mark(s);
}

/**
 * Report whether an element or one of its pseudo-elements names a CSS animation.
 * @param e (const Element*)
 * @return (bool)
 */
static bool animated(const Element* e) {
    bool any = ((const ComputedStyle*)e->style)->nanimations;
    for (int i = 0; i < 4 && !any; i++)
        any = e->pseudo_style[i] && ((const ComputedStyle*)e->pseudo_style[i])->nanimations;
    return any;
}

/**
 * Mark what the rules that came to the document's tree, or left it, can reach.
 * @param se (StyleEngine*)
 * @param d (const RuleDelta*)
 * @return (void)
 */
static void mark_delta(StyleEngine* se, const RuleDelta* d) {
    if (!d->rules.r.n && !d->keyframes)
        return;
    sel_cache_clear(&se->cache);
    Matcher m = {.se       = se,
                 .any_size = true,
                 .cx       = {.cache   = &se->cache,
                              .visited = SEL_VISITED_STATE,
                              .quirks  = se->doc->quirks == QUIRKS_YES,
                              .pseudo  = SPE_ANY}};
    Node* doc = &se->doc->n;
    for (Node *n = doc->first, *next; n; n = next) {
        Element* e = as_el(n);
        next       = !e || e->style ? walk_next(n, doc) : walk_after(n, doc);
        if (!e || !e->style || n->dirty_style)
            continue;
        se->m.n = 0;
        if (!n->in_shadow) {
            m.e    = e;
            m.self = 0;
            test_tree(&m, &d->rules);
        }
        if (se->m.n || (d->keyframes && animated(e)))
            engine_mark(n);
    }
    sel_cache_clear(&se->cache);
}

/**
 * Mark what may look different under the new rule index of a tree, and register what it declares.
 * @param se (StyleEngine*)
 * @param t (TreeStyles*)
 * @param was (RuleIndex*)
 * @return (bool) whether counter styles changed
 */
static bool tree_changed(StyleEngine* se, TreeStyles* t, RuleIndex* was) {
    RuleDelta d    = {0};
    const bool few = !t->host && se->styled && !se->all && delta_make(&d, was, t->ix) && !d.parts;
    bool counters  = (was && was->counters.n) || (t->ix && t->ix->counters.n);
    if (few) {
        engine_faces_rebuild(se);
        mark_delta(se, &d);
        counters = d.counters;
    } else {
        if (!t->host) {
            engine_props_rebuild(se);
            engine_faces_rebuild(se);
        }
        tree_restyle(se, t);
    }
    delta_free(&d);
    return counters;
}

/**
 * Rebuild the rule index of a tree if its sheets or media changed; true when rebuilt.
 * @param se (StyleEngine*)
 * @param t (TreeStyles*)
 * @return (bool)
 */
static bool tree_refresh(StyleEngine* se, TreeStyles* t) {
    if (!t->dirty && !se->sheets_changed)
        return false;
    t->dirty = false;
    if (t->ix && index_current(t->ix, t->sheets.p, t->sheets.n) &&
        !index_media_changed(t->ix, &se->env))
        return false;
    RuleIndex* old = t->ix;
    if (old && t->host)
        tree_restyle(se, t);
    t->ix               = t->sheets.n ? index_get(se, t->sheets.p, t->sheets.n) : NULL;
    const bool counters = tree_changed(se, t, old);
    se->tries_version += (old && old->tries.n) || (t->ix && t->ix->tries.n);
    if (t->ix)
        index_features(t->ix, NULL, NULL, 0);
    t->from_above = t->ix && sel_features_from_above(t->ix->features);

    if (counters) {
        Node* top = t->host ? &t->host->n : NULL;
        if (!top)
            for (top = se->doc->n.first; top && !is_el(top); top = top->next) {
            }
        if (top && top->in_document) {
            mark_damage(top, DAMAGE_TREE | DAMAGE_LAYOUT);
            se->damage |= DAMAGE_TREE | DAMAGE_LAYOUT | DAMAGE_PAINT;
        }
    }
    index_unref(se, old);
    return true;
}

/**
 * Mark an element for restyling; the callback of SelInval.
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void on_mark(void* ud, Element* e) {
    UNUSED(ud);
    engine_mark(&e->n);
}

/**
 * Mark what grouped invalidations, collected since the last update, reach in all trees.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void mark_groups(StyleEngine* se) {
    se->groups = false;
    for (size_t i = 0; i <= se->shadows.n; i++) {
        TreeStyles* t = i ? se->shadows.p[i - 1] : se->tree;
        if (!t->root->in_document)
            continue;
        SelInval iv = {.f = se->ua->features, .host = t->host, .mark = on_mark};
        sel_inval_groups(&iv, t->root);
        if (se->common && !i) {
            iv.f = index_of_sheet(se, se->common)->features;
            sel_inval_groups(&iv, t->root);
        }
        if (t->ix) {
            iv.f = t->ix->features;
            sel_inval_groups(&iv, t->root);
        }
    }
}

/**
 * Bring rule indexes, registered properties and caches up to date before a style update.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void prepare(StyleEngine* se) {
    if (se->groups && se->ua)
        mark_groups(se);
    bool q = se->doc->quirks == QUIRKS_YES;
    if (!se->ua || se->ua_quirks != q || index_media_changed(se->ua, &se->env)) {
        Sheet* s       = css_ua_sheet(q);
        RuleIndex* old = se->ua;
        se->ua         = index_get(se, &s, 1);
        index_features(se->ua, NULL, NULL, 0);
        index_unref(se, old);
        se->ua_quirks = q;
        se->all       = true;
        share_clear(se);
        sel_cache_clear(&se->cache);
        se->match_gen++;
    }
    bool any = tree_refresh(se, se->tree);
    for (size_t i = 0; i < se->shadows.n; i++)
        any |= tree_refresh(se, se->shadows.p[i]);
    se->sheets_changed = false;
    if (any || hints_full(se)) {
        share_clear(se);
        if (any)
            sel_cache_clear(&se->cache);
        se->match_gen++;
    }
    if (hints_full(se))
        hints_free(se);
    if (se->fonts && fontset_generation(se->fonts) != se->font_gen) {
        se->font_gen = fontset_generation(se->fonts);
        se->recheck |= SU_FONT_METRICS;
        share_clear(se);
    }
}

typedef struct Visit {
    Element* e;
    Frame up;
    ComputedStyle *old, *cs;
    bool all, blockify, force, changed, deep, tick;
    int damage;
    u64 moved;
} Visit;

/**
 * Report whether an element needs a new cascade, for itself or because of its parent.
 * @param v (const Visit*)
 * @param recheck (u16)
 * @return (bool)
 */
static bool needs_style(const Visit* v, u16 recheck) {
    if (v->all || v->up.force || v->up.deep || v->e->n.dirty_style || !v->old)
        return true;
    if (v->up.changed) {
        const StylePriv* p = cs_priv(v->old);
        if (!!(p->uses & SU_BLOCKIFIED) != v->blockify ||
            (p->uses & SU_EXPLICIT_INHERIT &&
             v->up.moved & (p->uses & SU_FROM_PARENT ? ANY_PROP : p->inherits)))
            return true;
    }
    return recheck && uses_of(v->e) & recheck;
}

/**
 * Show the next frame of an element's own animations, when nothing else has happened to it; false
 * when it needs a new cascade after all.
 * @param se (StyleEngine*)
 * @param v (Visit*)
 * @return (bool)
 */
static bool show_frame(StyleEngine* se, Visit* v) {
    Element* e = v->e;
    bool own = anim_ticking(se, e, -1), done = true;
    ComputedStyle* cs = own ? anim_frame(se, e, -1, v->up.cs, v->blockify || !v->up.cs) : v->old;
    if (!cs)
        return false;
    int dmg    = own ? diff(v->old, cs, &v->force, &v->moved) : 0;
    v->changed = cs != v->old;
    v->tick    = true;
    e->style   = cs;
    mark_restyled(&e->n);
    if (v->force && cs_priv(cs)->pseudos) {
        engine_match(se, e, SPE_ANY, false, NULL);
        dmg |= restyle_pseudos(se, e, cs, cs_priv(cs)->pseudos, WHY_INHERIT, true);
    } else
        for (int p = 0; p < 4; p++) {
            ComputedStyle* was = e->pseudo_style[p];
            if (!was || !anim_ticking(se, e, p))
                continue;
            ComputedStyle* ps =
                anim_frame(se, e, p, cs, p <= PSEUDO_AFTER && is_flexy(cs->display));
            if (!ps) {
                done = false;
                continue;
            }
            dmg |= diff(was, ps, NULL, NULL);
            e->pseudo_style[p] = ps;
            style_unref(was);
        }
    if (own)
        style_unref(v->old);
    v->old = v->cs = cs;
    v->damage |= dmg;
    mark_damage(&e->n, dmg);
    return done;
}

/**
 * Compare the new style of an element with its old one.
 * @param se (StyleEngine*)
 * @param old (ComputedStyle*)
 * @param cs (ComputedStyle*)
 * @return (const StylePair*)
 */
static const StylePair* compare(StyleEngine* se, ComputedStyle* old, ComputedStyle* cs) {
    const u64 h  = ((uintptr_t)old >> 4) * 31 + ((uintptr_t)cs >> 4);
    StylePair* p = &se->pairs[(h * 0x9E3779B97F4A7C15u) >> 58];
    if (p->old == old && p->cs == cs)
        return p;
    style_ref(old);
    style_ref(cs);
    style_unref(p->old);
    style_unref(p->cs);
    *p      = (StylePair){.old = old, .cs = cs};
    p->dmg  = diff(old, cs, &p->force, &p->moved);
    p->same = !p->dmg && !p->force && style_same(old, cs, !p->moved);
    return p;
}

/**
 * Forget the comparisons of an update.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void pairs_clear(StyleEngine* se) {
    for (size_t i = 0; i < ARRAY_LEN(se->pairs); i++) {
        style_unref(se->pairs[i].old);
        style_unref(se->pairs[i].cs);
        se->pairs[i] = (StylePair){0};
    }
}

/**
 * Take over the outcome of an element's cascade: the damage, and the old style object when the new
 * one says the same, so that what inherits from it by name need not look again.
 * @param se (StyleEngine*)
 * @param v (Visit*)
 * @param cs (ComputedStyle*)
 * @param animated (bool)
 * @return (int)
 */
static int take_style(StyleEngine* se, Visit* v, ComputedStyle* cs, bool animated) {
    v->cs = cs;
    if (!v->old || v->old == cs || animated)
        return diff(v->old, cs, &v->force, &v->moved);
    const StylePair* p = compare(se, v->old, cs);
    v->force           = p->force;
    v->moved           = p->moved;
    if (p->same) {
        style_unref(cs);
        style_ref(v->old);
        v->cs    = v->old;
        v->moved = 0;
    }
    return p->dmg;
}

/**
 * Report whether a change of the root's style changes what rem, rlh and the like mean.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool root_units_changed(const ComputedStyle* a, const ComputedStyle* b) {
    return a->font_size != b->font_size || !style_prop_eq(a, b, PROP_line_height) ||
           !style_prop_eq(a, b, PROP_font_family) || !style_prop_eq(a, b, PROP_writing_mode);
}

/**
 * Note what else has to be done anew when the root element was.
 * @param se (StyleEngine*)
 * @param old (const ComputedStyle*) or NULL
 * @param cs (const ComputedStyle*)
 * @param recheck (u16*)
 * @return (void)
 */
static void root_restyled(StyleEngine* se, const ComputedStyle* old, const ComputedStyle* cs,
                          u16* recheck) {
    transition_mark(se);
    if (old && root_units_changed(old, cs)) {
        *recheck |= SU_ROOT_FONT;
        share_clear(se);
    }
}

/**
 * Return the damage of a new style to the parts of a slider: they are styled when layout asks, so
 * nobody has compared them, and one may be displayed no longer.
 * @param old (const ComputedStyle*)
 * @param pseudos (u64)
 * @return (int)
 */
static int slider_damage(const ComputedStyle* old, u64 pseudos) {
    return old && pseudos >> SPE_SLIDER_THUMB & 1 ? DAMAGE_TREE | DAMAGE_LAYOUT : DAMAGE_NONE;
}

/**
 * Drop the styles of pseudo-elements that were made on demand, as the element gets a new one.
 * @param se (StyleEngine*)
 * @param e (const Element*)
 * @return (void)
 */
static void forget_parts(StyleEngine* se, const Element* e) {
    if (se->nlazy)
        lazy_drop(se, e, false);
}

/**
 * Tell whether `position` takes a box out of the flow in one of two styles only.
 * @param a (const ComputedStyle*) may be NULL
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool flow_differs(const ComputedStyle* a, const ComputedStyle* b) {
    if (!a || a->display == DISP_NONE || b->display == DISP_NONE)
        return false;
    return (a->position == POS_ABSOLUTE || a->position == POS_FIXED) !=
           (b->position == POS_ABSOLUTE || b->position == POS_FIXED);
}

/**
 * Cascade an element and its pseudo-elements anew and note what its descendants must redo.
 * @param se (StyleEngine*)
 * @param v (Visit*)
 * @param bloom (const SelBloom*)
 * @param has_containers (bool)
 * @param recheck (u16*)
 * @return (void)
 */
static void restyle(StyleEngine* se, Visit* v, const SelBloom* bloom, bool has_containers,
                    u16* recheck) {
    Element* e         = v->e;
    ComputedStyle* old = v->old;

    Why why    = v->up.tick && !v->all && !*recheck && !e->n.dirty_style && !v->up.deep && old
                     ? WHY_INHERIT
                     : WHY_CHANGE;
    v->tick    = why == WHY_INHERIT;
    u64 before = old ? cs_priv(old)->pseudos : 0;
    forget_parts(se, e);
    ComputedStyle* cs          = element_style(se, e, v->up.cs, v->blockify, bloom);
    u64 pseudos                = cs_priv(cs)->pseudos;
    const ComputedStyle* plain = cs;
    cs = anim_restyle(se, e, -1, old, cs, v->up.cs, v->blockify || !v->up.cs, se->m.p,
                      se->m.n && !(se->m.p[0].k1 >> 57) ? group_end(se, 0) : 0, why, v->up.moves);
    cs_priv(cs)->pseudos = pseudos;
    int dmg              = take_style(se, v, cs, cs != plain);

    e->style = cs = v->cs;
    se->flow_changed |= flow_differs(old, cs);
    dmg |= restyle_pseudos(se, e, cs, before, why, v->up.moves);
    dmg |= slider_damage(old, pseudos);
    v->changed = cs != old;
    if (v->changed || (pseudos | before) & (15 << SPE_BEFORE | 1ull << SPE_SLIDER_THUMB))
        mark_restyled(&e->n);
    if (old && v->changed &&
        ((has_containers && container_changed(old, cs)) ||
         (se->conts.n && other_container(old, cs))))
        v->deep = true;
    if (!v->up.cs)
        root_restyled(se, old, cs, recheck);
    if (old && old->display != DISP_NONE && cs->display == DISP_NONE)
        drop_flat(se, &e->n);
    style_unref(old);
    v->damage |= dmg;
    mark_damage(&e->n, dmg);
    e->n.dirty_style = 0;
}

/**
 * Report whether an element and all below it stay as they are, when only marked ones change.
 * @param up (const Frame*)
 * @param e (const Element*)
 * @return (bool)
 */
static bool passes_by(const Frame* up, const Element* e) {
    return !(up->force | up->deep | up->changed | e->n.dirty_style | e->n.dirty_child_style) &&
           e->style && !e->shadow && e->tag != T_slot;
}

typedef struct Walk {
    VEC(Frame) st;
    bool all, has_containers;
    u16 recheck;
    int total;
} Walk;

/**
 * Restyle one element if anything asks for it; true when its children, whose frame is then on the
 * stack, need a look.
 * @param se (StyleEngine*)
 * @param w (Walk*)
 * @param e (Element*)
 * @return (bool)
 */
static bool visit(StyleEngine* se, Walk* w, Element* e) {
    Node* n        = &e->n;
    const Frame up = vec_last(&w->st);
    Visit v        = {.e        = e,
                      .up       = up,
                      .old      = e->style,
                      .cs       = e->style,
                      .all      = w->all,
                      .blockify = up.flexy || !up.cs,
                      .deep     = up.deep};
    if (needs_style(&v, w->recheck) ||
        (se->recs.n && anim_ticking(se, e, -2) && !show_frame(se, &v)))
        restyle(se, &v, w->st.n > 1 ? &se->bloom : NULL, w->has_containers, &w->recheck);
    w->total |= v.damage;
    if (v.cs->display == DISP_CONTENTS)
        v.changed |= up.changed;
    drop_unrendered(se, e);
    bool descend = v.cs->display != DISP_NONE &&
                   (w->all || w->recheck || v.force || v.deep || v.changed || n->dirty_child_style);
    n->dirty_child_style = 0;
    if (!descend || !flat_first(n))
        return false;
    vec_push(&w->st,
             (Frame){.n       = n,
                     .cs      = v.cs,
                     .force   = v.force,
                     .deep    = v.deep,
                     .changed = v.changed,
                     .moved   = v.moved,
                     .flexy   = v.cs->display == DISP_CONTENTS ? up.flexy : is_flexy(v.cs->display),
                     .tick    = v.tick,
                     .moves   = se->recs.n && (up.moves || anim_moving(se, e))});
    sel_bloom_push(&se->bloom, e);
    return true;
}

/**
 * Go over the document from the frame on the stack until that is done.
 * @param se (StyleEngine*)
 * @param w (Walk*)
 * @return (void)
 */
static void walk_document(StyleEngine* se, Walk* w) {
    Node* n = flat_first(w->st.p[0].n);
    for (;;) {
        if (!n) {
            Frame f = vec_pop(&w->st);
            if (is_el(f.n))
                sel_bloom_pop(&se->bloom);
            if (!w->st.n)
                return;
            n = flat_next(f.n);
            continue;
        }

        const bool idle = !w->all && !w->recheck && !se->recs.n;
        if (!is_el(n))
            n->dirty_style = 0;
        else if (!(idle && passes_by(&vec_last(&w->st), (Element*)n)) &&
                 visit(se, w, (Element*)n)) {
            n = flat_first(n);
            continue;
        }
        n = flat_next(n);
    }
}

/**
 * Restyle what is marked in the document and return the total damage.
 * @param se (StyleEngine*)
 * @return (int)
 */
int style_update(StyleEngine* se) {
    if (se->in_update)
        return 0;
    se->in_update = true;
    prepare(se);
    se->sib_done = NULL;
    Walk w       = {.all = se->all, .recheck = se->recheck, .total = se->damage};
    se->damage   = 0;
    Node* doc    = &se->doc->n;
    if (!se->all && !se->recheck && !doc->dirty_child_style) {
        se->in_update = false;
        return w.total;
    }
    sel_cache_clear(&se->cache);
    lazy_drop(se, NULL, true);
    static _Atomic u64 rounds;
    se->round = ++rounds;
    vec_push(&w.st, (Frame){.n = doc});
    doc->dirty_child_style = doc->dirty_style = 0;
    for (size_t i = 0; i < se->indexes.n; i++)
        w.has_containers |= se->indexes.p[i]->has_container;
    walk_document(se, &w);
    vec_free(&w.st);
    se->all       = false;
    se->recheck   = 0;
    se->styled    = doc_element(se->doc) != NULL;
    se->in_update = se->ticking = false;
    se->still                   = se->env.print;
    pairs_clear(se);
    arena_free(&se->anim_tmp);
    return w.total;
}

/**
 * Make the next update restyle the whole document.
 * @param se (StyleEngine*)
 * @return (void)
 */
void style_invalidate_all(StyleEngine* se) { se->all = true; }

/**
 * Run a style update if anything is pending, keeping its damage for the next caller.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void flush(StyleEngine* se) {
    if (!se->in_update && (!se->ua || se->all || se->recheck || se->sheets_changed || se->groups ||
                           se->doc->n.dirty_child_style))
        se->damage |= style_update(se);
}

/**
 * Return an element's current style, also when it is not rendered; borrowed.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_of(StyleEngine* se, Element* e) {
    if (e->style)
        return e->style;
    flush(se);
    if (e->style)
        return e->style;
    LazyStyle* l = lazy_find(se, e, -1);
    if (l)
        return l->cs;
    VEC(Element*) chain = {0};
    for (Element* p = e; p && !current_style(se, p); p = flat_parent_el(p))
        vec_push(&chain, p);
    ComputedStyle* cs = NULL;
    while (chain.n) {
        Element *x = vec_pop(&chain), *p = flat_parent_el(x);
        ComputedStyle* pc = p ? current_style(se, p) : NULL;
        Element* bp       = p;
        while (bp && current_style(se, bp)->display == DISP_CONTENTS)
            bp = flat_parent_el(bp);
        cs = element_style(se, x, pc, bp && is_flexy(current_style(se, bp)->display), NULL);
        lazy_put(se, x, -1, cs);
    }
    vec_free(&chain);
    return cs;
}

/**
 * Compute the style of an element instantiated by SVG <use>; the caller owns it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param parent (ComputedStyle*)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_of_instance(StyleEngine* se, Element* e, ComputedStyle* parent) {
    flush(se);
    return element_style(se, e, parent, false, NULL);
}

_Static_assert(PSEUDO_SLIDER_THUMB + 1 == SPE_SLIDER_THUMB, "PSEUDO_* go along with SPE_*");

/**
 * Tell whether a number names a pseudo-element that styles are given out for.
 * @param pseudo (int) PSEUDO_*
 * @return (bool)
 */
static bool is_public_pseudo(int pseudo) {
    return (pseudo >= 0 && pseudo <= PSEUDO_SCROLLBAR) || pseudo == PSEUDO_SLIDER_TRACK ||
           pseudo == PSEUDO_SLIDER_THUMB;
}

/**
 * Return the style of a pseudo-element, or NULL when it has none; borrowed.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_of_pseudo(StyleEngine* se, Element* e, int pseudo) {
    if (!is_public_pseudo(pseudo))
        return NULL;
    ComputedStyle* own = style_of(se, e);
    if (pseudo < 4 && e->style)
        return e->pseudo_style[pseudo];
    if (pseudo == PSEUDO_SELECTION) {
        Element* p = e;
        while (p && !(cs_priv(own)->pseudos >> SPE_SELECTION & 1)) {
            p = flat_parent_el(p);
            if (p)
                own = style_of(se, p);
        }
        if (!p)
            return NULL;
        e = p;
    }
    if (!(cs_priv(own)->pseudos >> (pseudo + 1) & 1))
        return NULL;
    LazyStyle* l = lazy_find(se, e, pseudo);
    if (l)
        return l->cs;
    engine_match(se, e, (u8)(pseudo + 1), false, NULL);
    ComputedStyle* cs = pseudo_style(se, e, pseudo, own, NULL, NO_ANIM, false);
    if (cs)
        lazy_put(se, e, pseudo, cs);
    return cs;
}

/**
 * Return the style of ::highlight(name) for the text of e, from the nearest ancestor that has one;
 * borrowed, NULL when there is none.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param name (Atom)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_of_highlight(StyleEngine* se, Element* e, Atom name) {
    const int key = LAZY_HIGHLIGHT + (int)name;
    for (; e; e = flat_parent_el(e)) {
        ComputedStyle* own = style_of(se, e);
        if (!own || !(cs_priv(own)->pseudos >> SPE_HIGHLIGHT & 1))
            continue;
        LazyStyle* l = lazy_find(se, e, key);
        if (l)
            return l->cs;
        se->match_name = name;
        engine_match(se, e, SPE_HIGHLIGHT, false, NULL);
        se->match_name    = 0;
        ComputedStyle* cs = pseudo_style(se, e, SPE_HIGHLIGHT - 1, own, NULL, NO_ANIM, false);
        if (cs) {
            lazy_put(se, e, key, cs);
            return cs;
        }
    }
    return NULL;
}

/**
 * Return a pseudo-element's style even when it makes no box; the caller owns it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param pseudo (int)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_of_pseudo_any(StyleEngine* se, Element* e, int pseudo) {
    if (!is_public_pseudo(pseudo))
        return NULL;
    ComputedStyle* cs = style_of_pseudo(se, e, pseudo);
    if (cs) {
        style_ref(cs);
        return cs;
    }
    ComputedStyle* own = style_of(se, e);
    engine_match(se, e, (u8)(pseudo + 1), false, NULL);
    size_t a        = group_start(se, (u8)(pseudo + 1)),
           b        = a < se->m.n && se->m.p[a].k1 >> 57 == (u64)pseudo + 1 ? group_end(se, a) : a;
    VEC(Match) live = {0};
    for (size_t i = a; i < b; i++)
        vec_push(&live, se->m.p[i]);
    size_t n = 0;
    for (size_t i = 0; i < live.n; i++)
        if (!live.p[i].later || container_ok(se, e, true, live.p[i].later))
            live.p[n++] = live.p[i];
    cs = n ? resolve(se, e, pseudo, live.p, n, own,
                     pseudo <= PSEUDO_AFTER && is_flexy(own->display), 0)
           : NULL;
    vec_free(&live);
    return cs;
}

/**
 * Report whether any rule in use is about a pseudo-element.
 * @param se (const StyleEngine*)
 * @param pseudo (int)
 * @return (bool)
 */
bool style_uses_pseudo(const StyleEngine* se, int pseudo) {
    for (size_t i = 0; i < se->indexes.n; i++)
        if (se->indexes.p[i]->pseudos >> (pseudo + 1) & 1)
            return true;
    return se->common && se->common->index && se->common->index->pseudos >> (pseudo + 1) & 1;
}

/**
 * Report whether the document uses container queries or units.
 * @param se (StyleEngine*)
 * @return (bool)
 */
bool style_uses_containers(StyleEngine* se) {
    if (se->conts.n)
        return true;
    for (size_t i = 0; i < se->indexes.n; i++)
        if (se->indexes.p[i]->has_container)
            return true;
    return false;
}

/**
 * Compute the style of an element or a pseudo-element of it with declarations above all normal
 * ones.
 * @param se (StyleEngine*)
 * @param e (Element*) has a style
 * @param pseudo (int) PSEUDO_*, or -1
 * @param more (const Decls*)
 * @return (ComputedStyle*) a new reference
 */
ComputedStyle* engine_style_with(StyleEngine* se, Element* e, int pseudo, const Decls* more) {
    Element* p = pseudo < 0 ? flat_parent_el(e) : e;
    while (pseudo < 0 && p && style_of(se, p)->display == DISP_CONTENTS)
        p = flat_parent_el(p);
    const ComputedStyle* parent = pseudo < 0 ? p ? style_of(se, p) : NULL : style_of(se, e);
    engine_match(se, e, (u8)(pseudo + 1), false, NULL);
    size_t a = group_start(se, (u8)(pseudo + 1)), n = 0;
    if (a < se->m.n && se->m.p[a].k1 >> 57 == (u64)(pseudo + 1))
        n = group_end(se, a) - a;
    VEC(Match) own = {0};
    for (size_t i = 0; i < n; i++)
        vec_push(&own, se->m.p[a + i]);
    ComputedStyle* cs = engine_cascade(se, e, pseudo, own.p, own.n, parent, false, more, NULL);
    vec_free(&own);
    return cs;
}

/**
 * Return the environment set with style_set_env().
 * @param se (StyleEngine*)
 * @return (const MediaEnv*)
 */
const MediaEnv* style_env(StyleEngine* se) { return &se->env; }

/**
 * Find the @keyframes rule for an animation name used by an element; NULL when none.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param name (Atom)
 * @return (const Rule*)
 */
const Rule* engine_keyframes(StyleEngine* se, Element* e, Atom name) {
    const TreeStyles* t[3] = {tree_at(se, host_of(node_root(&e->n))),
                              e->shadow ? tree_at(se, e) : NULL, se->tree};
    for (int i = 0; i < 3; i++) {
        const NamedRule* best = NULL;
        if (t[i] && t[i]->ix)
            for (size_t k = 0; k < t[i]->ix->keyframes.n; k++) {
                const NamedRule* r = &t[i]->ix->keyframes.p[k];
                if (r->rule->name == name && (!best || r->layer >= best->layer))
                    best = r;
            }
        if (best)
            return best->rule;
    }
    return transition_keyframes(se, e, name);
}

/**
 * Return the @font-face rules in effect; the list lives until the sheets change.
 * @param se (StyleEngine*)
 * @param n (int*)
 * @return (const FontFaceReq*)
 */
const FontFaceReq* style_font_faces(StyleEngine* se, int* n) {
    if (!se->in_update && (!se->ua || se->sheets_changed || se->tree->dirty))
        prepare(se);
    *n = (int)se->face_reqs.n;
    return se->face_reqs.p;
}

/**
 * Hash an element for the table of parsed style attributes.
 * @param e (const Element*)
 * @return (u32)
 */
static u32 inline_hash(const Element* e) { return (u32)((uintptr_t)e >> 5) * 2654435761u >> 8; }

/**
 * Add an element to the table of parsed style attributes, or remove it.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @param add (bool)
 * @return (void)
 */
static void inline_register(StyleEngine* se, Element* e, bool add) {
    if (add && (se->inline_n + 1) * 2 > se->inline_cap) {
        u32 oc      = se->inline_cap;
        Element **o = se->inline_set, **g = xcalloc(se->inline_cap = MAX(64u, oc * 2), sizeof *g);
        for (u32 i = 0; i < oc; i++)
            if (o[i]) {
                u32 h = inline_hash(o[i]);
                while (g[h & (se->inline_cap - 1)])
                    h++;
                g[h & (se->inline_cap - 1)] = o[i];
            }
        free(o);
        se->inline_set = g;
    }
    if (!se->inline_cap)
        return;
    Element** t = se->inline_set;
    u32 mask = se->inline_cap - 1, i = inline_hash(e) & mask;
    while (t[i] && t[i] != e)
        i = (i + 1) & mask;
    if (add) {
        if (!t[i]) {
            t[i] = e;
            se->inline_n++;
        }
        return;
    }
    if (!t[i])
        return;
    se->inline_n--;
    for (u32 j = i;;) {
        t[i] = NULL;
        for (;;) {
            j = (j + 1) & mask;
            if (!t[j])
                return;
            u32 h = inline_hash(t[j]) & mask;
            if (i <= j ? h <= i || h > j : h <= i && h > j)
                break;
        }
        t[i] = t[j];
        i    = j;
    }
}

/**
 * Return the PF_* flags for style attributes of the document.
 * @param se (const StyleEngine*)
 * @return (u8)
 */
static u8 inline_flags(const StyleEngine* se) {
    return se->doc->quirks == QUIRKS_YES ? PF_QUIRK_LEN | PF_QUIRK_COLOR : 0;
}

/**
 * Return an element's parsed style attribute, or NULL when it has none.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (Decls*)
 */
Decls* engine_inline(StyleEngine* se, Element* e) {
    if (e->inline_style)
        return e->inline_style;
    const Attr* a = e->attrs.n ? el_attr(e, A_style) : NULL;
    if (!a || !a->value.n)
        return NULL;
    const bool ok   = e->state & EL_STYLE_SET || !se->hooks.inline_ok ||
                      se->hooks.inline_ok(se->hooks.ud, e, a->value);
    e->inline_style = decls_parse_flags(ok ? a->value : S(""), se->doc->base_url, inline_flags(se));
    inline_register(se, e, true);
    return e->inline_style;
}

/**
 * Forget the parsed style attribute of an element.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (void)
 */
static void inline_drop(StyleEngine* se, Element* e) {
    if (!e->inline_style)
        return;
    decls_free(e->inline_style);
    e->inline_style = NULL;
    inline_register(se, e, false);
}

/**
 * Return an element's style attribute for writing, creating an empty one; borrowed.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (Decls*)
 */
Decls* style_inline(StyleEngine* se, Element* e) {
    Decls* d = engine_inline(se, e);
    if (d)
        return d;
    e->inline_style = decls_parse_flags((Str){"", 0}, se->doc->base_url, inline_flags(se));
    inline_register(se, e, true);
    return e->inline_style;
}

/**
 * Write edited inline declarations back to the style attribute.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (void)
 */
void style_inline_changed(StyleEngine* se, Element* e) {
    if (!e->inline_style)
        return;
    Buf b = {0};
    decls_text(e->inline_style, &b);
    se->own_write = true;
    e->state |= EL_STYLE_SET;
    el_set(e, A_style, buf_str(&b));
    se->own_write = false;
    buf_free(&b);
}

typedef enum { EV_ATTR, EV_STATE, EV_CHILDREN, EV_TEXT, EV_SLOT, EV_HOOKS } EvKind;

typedef struct Event {
    StyleEngine* se;
    EvKind kind;
    Node *x, *n, *prev, *next;
    Atom name;
    Str was, now;
    u32 bits;
} Event;

/**
 * Pass a change of the tree to the invalidation function for its kind.
 * @param v (const Event*)
 * @param f (const SelFeatures*)
 * @param host (Element*)
 * @return (void)
 */
static void tell(const Event* v, const SelFeatures* f, Element* host) {
    SelInval iv = {
        .f = f, .host = host, .mark = on_mark, .groups = &v->se->groups, .round = v->se->round};
    switch (v->kind) {
    case EV_ATTR:
        sel_inval_attr(&iv, (Element*)v->x, v->name, v->was, v->now);
        break;
    case EV_STATE:
        sel_inval_state(&iv, (Element*)v->x, v->bits);
        break;
    case EV_CHILDREN:
        sel_inval_children(&iv, v->x, v->n, v->prev, v->next);
        break;
    case EV_TEXT:
        sel_inval_text(&iv, v->x);
        break;
    case EV_SLOT:
        sel_inval_slot(&iv, (Element*)v->x);
        break;
    case EV_HOOKS:
        sel_inval_hooks(&iv, (Element*)v->x);
        break;
    }
}

/**
 * Let the rules of one tree, and the user agent's, react to a change.
 * @param ud (void*)
 * @param host (Element*)
 * @return (void)
 */
static void visit_tree(void* ud, Element* host) {
    const Event* v      = ud;
    const TreeStyles* t = tree_at(v->se, host);
    if (t && t->ix)
        tell(v, t->ix->features, host);
    if (v->se->common && !host)
        tell(v, index_of_sheet(v->se, v->se->common)->features, host);
    tell(v, v->se->ua->features, host);
}

/**
 * Mark what a change of the tree may restyle, by the rules of every tree that sees it.
 * @param v (Event*)
 * @return (void)
 */
static void dispatch(Event* v) {
    StyleEngine* se = v->se;
    sel_cache_clear(&se->cache);
    lazy_drop(se, NULL, true);
    if (!se->styled || se->all || !v->x || !v->x->in_document)
        return;
    sel_inval_scopes(v->x, visit_tree, v);
    for (size_t i = 0; i < se->shadows.n; i++) {
        const TreeStyles* t = se->shadows.p[i];
        if (!t->from_above || !t->ix || !t->root->in_document)
            continue;
        SelInval iv = {.f = t->ix->features, .host = t->host, .mark = on_mark};
        if (sel_inval_sees(&iv, v->x))
            tell(v, t->ix->features, t->host);
    }
    if (se->siblings && v->kind == EV_CHILDREN && se->sib_done != v->x) {
        se->sib_done = v->x;
        for (Node* n = v->x->first; n; n = n->next)
            if (is_el(n) && ((Element*)n)->style && uses_of((Element*)n) & SU_SIBLINGS)
                engine_mark(n);
    }
    if (se->groups)
        se->doc->n.dirty_child_style = 1;
}

/**
 * Note that some style uses sibling-index() or sibling-count().
 * @param se (StyleEngine*)
 * @return (void)
 */
void engine_counts_siblings(StyleEngine* se) { se->siblings = true; }

/**
 * Drop the styles, animations and container sizes of a removed subtree.
 * @param se (StyleEngine*)
 * @param root (Node*)
 * @return (void)
 */
void engine_drop_tree(StyleEngine* se, Node* root) {
    if (!se->styled)
        return;
    for (Node* n = root; n; n = walk_next(n, root))
        if (is_el(n)) {
            if (se->nlazy)
                lazy_drop(se, (Element*)n, false);
            if (se->recs.n)
                anim_unrendered(se, (Element*)n, -2);
            drop_style((Element*)n);
        }
    bool drop_cont = false;
    for (size_t i = se->conts.n; i-- > 0;)
        if (!se->conts.p[i].e->n.in_document) {
            vec_remove(&se->conts, i);
            drop_cont = true;
        }
    if (drop_cont && se->cont_cap)
        cont_map_rebuild(se);
    for (size_t i = se->scrolls.n; i-- > 0;)
        if (!se->scrolls.p[i].e->n.in_document)
            vec_remove(&se->scrolls, i);
}

/**
 * Restyle the nearest dir=auto element or bdi around a change of text.
 * @param se (StyleEngine*)
 * @param n (Node*)
 * @return (void)
 */
static void dir_auto_check(StyleEngine* se, Node* n) {
    if (se->dir_auto)
        for (; n; n = n->parent)
            if (is_el(n) && (el_has((Element*)n, A_dir) || el_is(n, T_bdi))) {
                engine_mark(n);
                return;
            }
}

/**
 * Compute the styles of a tree anew that moveBefore() has put elsewhere: transitions begin at the
 * ones it had.
 * @param se (StyleEngine*)
 * @param root (Node*)
 * @return (void)
 */
static void restyle_moved(StyleEngine* se, Node* root) {
    const Element* up       = as_el(flat_parent(root));
    const ComputedStyle* cs = up ? up->style : NULL;
    if (!root->in_document || (up && (!cs || cs->display == DISP_NONE))) {
        engine_drop_tree(se, root);
        return;
    }
    for (Node* n = root; n; n = walk_next(n, root))
        if (is_el(n))
            engine_mark(n);
}

/**
 * React to an inserted node: restyle what its presence affects.
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void ob_inserted(void* ud, Node* n) {
    StyleEngine* se = ud;
    if (n->doc->moving)
        restyle_moved(se, n);
    dispatch(&(Event){
        .se = se, .kind = EV_CHILDREN, .x = n->parent, .n = n, .prev = n->prev, .next = n->next});
    dir_auto_check(se, n->parent);
}

/**
 * React to a removed node: drop its styles and restyle what it affected.
 * @param ud (void*)
 * @param n (Node*)
 * @param parent (Node*)
 * @param prev (Node*)
 * @param next (Node*)
 * @return (void)
 */
static void ob_removed(void* ud, Node* n, Node* parent, Node* prev, Node* next) {
    StyleEngine* se = ud;
    if (!n->doc->moving)
        engine_drop_tree(se, n);
    dispatch(
        &(Event){.se = se, .kind = EV_CHILDREN, .x = parent, .n = n, .prev = prev, .next = next});
    dir_auto_check(se, parent);
}

/**
 * React to a changed attribute, with the hints and parts that depend on it.
 * @param ud (void*)
 * @param e (Element*)
 * @param a (const Attr*)
 * @param old (Str)
 * @param had (bool)
 * @return (void)
 */
static void ob_attr(void* ud, Element* e, const Attr* a, Str old, bool had) {
    StyleEngine* se = ud;
    if (a->local == A_style && !a->ns_uri && !se->own_write) {
        e->state &= ~(u32)EL_STYLE_SET;
        inline_drop(se, e);
    }
    if (!e->n.in_document)
        return;
    dispatch(&(Event){.se   = se,
                      .kind = EV_ATTR,
                      .x    = &e->n,
                      .name = a->local,
                      .was  = had ? old : (Str){0},
                      .now  = a->value});

    if (el_is(&e->n, T_table) &&
        (a->local == A_border || a->local == A_cellpadding || a->local == ATOM("rules") ||
         a->local == A_bgcolor || a->local == ATOM("bordercolor")))
        for (Node* n = e->n.first; n; n = node_next(n, &e->n))
            if (is_el(n))
                engine_mark(n);
    if (a->local == A_exportparts && e->shadow)
        for (Node* n = e->shadow; n; n = walk_next(n, e->shadow))
            if (is_el(n))
                engine_mark(n);
    if (el_is(&e->n, T_body) &&
        (a->local == ATOM("link") || a->local == ATOM("vlink") || a->local == ATOM("alink"))) {
        share_clear(se);
        style_invalidate_all(se);
    }
    if (a->local == A_dir)
        dir_auto_check(se, e->n.parent);
}

/**
 * React to changed text, for :empty and dir=auto.
 * @param ud (void*)
 * @param t (Text*)
 * @param off (u32)
 * @param rem (u32)
 * @param add (u32)
 * @param old (Str)
 * @return (void)
 */
static void ob_text(void* ud, Text* t, u32 off, u32 rem, u32 add, Str old) {
    UNUSED(off);
    UNUSED(rem);
    UNUSED(add);
    UNUSED(old);
    dispatch(&(Event){.se = ud, .kind = EV_TEXT, .x = &t->n});
    dir_auto_check(ud, t->n.parent);
}

/**
 * React to changed EL_* state bits such as hover and focus.
 * @param ud (void*)
 * @param e (Element*)
 * @param old (u32)
 * @return (void)
 */
static void ob_state(void* ud, Element* e, u32 old) {
    dispatch(&(Event){.se = ud, .kind = EV_STATE, .x = &e->n, .bits = old ^ e->state});
}

/**
 * React to a slot whose assigned nodes changed.
 * @param ud (void*)
 * @param slot (Element*)
 * @return (void)
 */
static void ob_slot(void* ud, Element* slot) {
    dispatch(&(Event){.se = ud, .kind = EV_SLOT, .x = &slot->n});
}

/**
 * Tell the engine that a state only the hooks know, such as :invalid, changed.
 * @param se (StyleEngine*)
 * @param e (Element*)
 * @return (void)
 */
void style_state_changed(StyleEngine* se, Element* e) {
    engine_mark(&e->n);
    dispatch(&(Event){.se = se, .kind = EV_HOOKS, .x = &e->n});
}

/**
 * Free the styles of a tree and release its sheets.
 * @param se (StyleEngine*)
 * @param t (TreeStyles*)
 * @return (void)
 */
static void tree_free(StyleEngine* se, TreeStyles* t) {
    index_unref(se, t->ix);
    for (size_t i = 0; i < t->sheets.n; i++) {
        Sheet* s = t->sheets.p[i];
        for (size_t k = 0; k < s->engines.n; k++)
            if (s->engines.p[k] == se) {
                vec_remove(&s->engines, k);
                break;
            }
        sheet_unref(s);
    }
    vec_free(&t->sheets);
    free(t);
}

/**
 * Forget a node that is being freed or moves to another document.
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void ob_freed(void* ud, Node* n) {
    StyleEngine* se = ud;
    sel_cache_clear(&se->cache);
    if (n->is_shadow_root) {
        ShadowRoot* r = (ShadowRoot*)n;
        TreeStyles* t = r->sheets;
        if (!t || t->se != se)
            return;
        for (size_t i = 0; i < se->shadows.n; i++)
            if (se->shadows.p[i] == t) {
                vec_remove(&se->shadows, i);
                break;
            }
        share_clear(se);
        tree_free(se, t);
        r->sheets = NULL;
    } else if (is_el(n)) {
        Element* e = (Element*)n;
        lazy_drop(se, e, false);
        anim_forget(se, e);
        drop_style(e);
        inline_drop(se, e);
        bool drop_cont = false;
        for (size_t i = se->conts.n; i-- > 0;)
            if (se->conts.p[i].e == e) {
                vec_remove(&se->conts, i);
                drop_cont = true;
            }
        if (drop_cont && se->cont_cap)
            cont_map_rebuild(se);
        for (size_t i = se->leaving.n; i-- > 0;)
            if (se->leaving.p[i] == e)
                vec_remove(&se->leaving, i);
        for (size_t i = se->scrolls.n; i-- > 0;)
            if (se->scrolls.p[i].e == e)
                vec_remove(&se->scrolls, i);
        if (e->tag == T_style || e->tag == T_link)
            for (size_t i = 0; i < se->indexes.n; i++)
                for (size_t k = 0; k < se->indexes.p[i]->sheets.n; k++)
                    if (se->indexes.p[i]->sheets.p[k]->owner_el == e)
                        se->indexes.p[i]->sheets.p[k]->owner_el = NULL;
    }
}

/**
 * Create the style engine of a document and observe it; `fonts` and `h` may be NULL.
 * @param d (Document*)
 * @param fonts (FontSet*)
 * @param h (const StyleHooks*)
 * @return (StyleEngine*)
 */
StyleEngine* style_engine_new(Document* d, FontSet* fonts, const StyleHooks* h) {
    css_init();
    StyleEngine* se = xcalloc(1, sizeof *se);
    se->doc         = d;
    se->fonts       = fonts;
    if (h)
        se->hooks = *h;
    se->env      = (MediaEnv){.width        = 1280,
                              .height       = 720,
                              .dpr          = 1,
                              .hover        = true,
                              .fine_pointer = true,
                              .page_zoom    = 1};
    se->font_gen = fonts ? fontset_generation(fonts) : 0;
    se->tree     = xcalloc(1, sizeof *se->tree);
    *se->tree    = (TreeStyles){.se = se, .root = &d->n, .dirty = true};
    se->all      = true;
    doc_observe(d, (DomObserver){.ud            = se,
                                 .inserted      = ob_inserted,
                                 .removed       = ob_removed,
                                 .attr_changed  = ob_attr,
                                 .text_changed  = ob_text,
                                 .state_changed = ob_state,
                                 .node_freed    = ob_freed,
                                 .moved_out     = ob_freed,
                                 .slot_changed  = ob_slot});
    return se;
}

/**
 * Free a style engine and all styles it gave to the document; NULL is allowed.
 * @param se (StyleEngine*)
 * @return (void)
 */
void style_engine_free(StyleEngine* se) {
    if (!se)
        return;
    doc_unobserve(se->doc, se);
    for (Node* n = &se->doc->n; n; n = walk_next(n, &se->doc->n))
        if (is_el(n))
            drop_style((Element*)n);
    lazy_drop(se, NULL, false);
    anim_free(se);
    Element** in = se->inline_set;
    for (u32 i = 0; i < se->inline_cap; i++)
        if (in[i]) {
            decls_free(in[i]->inline_style);
            in[i]->inline_style = NULL;
        }
    free(in);
    share_clear(se);
    free(se->share);
    engine_rules_free(se);
    for (size_t i = 0; i < se->shadows.n; i++) {
        ((ShadowRoot*)se->shadows.p[i]->root)->sheets = NULL;
        tree_free(se, se->shadows.p[i]);
    }
    vec_free(&se->shadows);
    tree_free(se, se->tree);
    index_unref(se, se->ua);
    sheet_unref(se->common);
    vec_free(&se->indexes);
    sel_cache_clear(&se->cache);
    free(se->cache.ents);
    sel_bloom_free(&se->bloom);
    vec_free(&se->m);
    vec_free(&se->conts);
    free(se->cont_map);
    transition_free(se);
    vec_free(&se->scrolls);
    vec_free(&se->leaving);
    hints_free(se);
    free(se);
}

/**
 * Note that a sheet in use changed; indexes are checked at the next update.
 * @param se (StyleEngine*)
 * @return (void)
 */
void engine_sheet_changed(StyleEngine* se) { se->sheets_changed = true; }

/**
 * Set viewport, resolution and preferences, invalidating what depends on them.
 * @param se (StyleEngine*)
 * @param env (const MediaEnv*)
 * @return (void)
 */
void style_set_env(StyleEngine* se, const MediaEnv* env) {
    MediaEnv o = se->env;
    if (o.width == env->width && o.height == env->height && o.dpr == env->dpr &&
        o.dark == env->dark && o.reduced_motion == env->reduced_motion && o.print == env->print &&
        o.hover == env->hover && o.fine_pointer == env->fine_pointer &&
        o.page_zoom == env->page_zoom && o.device_w == env->device_w &&
        o.device_h == env->device_h && o.page_scheme == env->page_scheme &&
        o.text_scale == env->text_scale && o.more_contrast == env->more_contrast)
        return;
    se->env = *env;
    se->still |= env->print || o.print;
    if (se->regs_viewport) {
        engine_props_rebuild(se);
        se->all = true;
    }
    share_clear(se);
    sel_cache_clear(&se->cache);
    se->sheets_changed = true;
    se->recheck |= SU_VIEWPORT;
    if (o.dark != env->dark || o.dpr != env->dpr || o.page_scheme != env->page_scheme ||
        o.text_scale != env->text_scale)
        se->all = true;
}

/**
 * Set the sheets of the document or a shadow root, in order, taking references.
 * @param se (StyleEngine*)
 * @param scope (Node*)
 * @param sheets (Sheet**)
 * @param n (int)
 * @return (void)
 */
void style_set_sheets(StyleEngine* se, Node* scope, Sheet** sheets, int n) {
    TreeStyles* t = se->tree;
    if (scope && scope->is_shadow_root) {
        ShadowRoot* r = (ShadowRoot*)scope;
        t             = r->sheets;
        if (!t) {
            if (!n)
                return;
            t         = xcalloc(1, sizeof *t);
            *t        = (TreeStyles){.se = se, .root = scope, .host = r->host};
            r->sheets = t;
            vec_push(&se->shadows, t);
        }
    }
    bool same = t->sheets.n == (size_t)n;
    for (int i = 0; i < n && same; i++)
        same = t->sheets.p[i] == sheets[i];
    if (same)
        return;
    for (int i = 0; i < n; i++) {
        sheet_ref(sheets[i]);
        vec_push(&sheets[i]->engines, se);
    }
    for (size_t i = 0; i < t->sheets.n; i++) {
        Sheet* s = t->sheets.p[i];
        for (size_t k = 0; k < s->engines.n; k++)
            if (s->engines.p[k] == se) {
                vec_remove(&s->engines, k);
                break;
            }
        sheet_unref(s);
    }
    t->sheets.n = 0;
    for (int i = 0; i < n; i++)
        vec_push(&t->sheets, sheets[i]);
    t->dirty           = true;
    se->sheets_changed = true;
}

/**
 * Set the sheet that the document shares with others, taking a reference; NULL for none.
 * @param se (StyleEngine*)
 * @param s (Sheet*)
 * @return (void)
 */
void style_set_common(StyleEngine* se, Sheet* s) {
    if (se->common == s)
        return;
    if (s)
        sheet_ref(s);
    sheet_unref(se->common);
    se->common = s;
    se->match_gen++;
    share_clear(se);
    sel_cache_clear(&se->cache);
    style_invalidate_all(se);
}

/**
 * Set the element a sheet belongs to, which an @scope without a prelude refers to.
 * @param s (Sheet*)
 * @param owner (Element*)
 * @return (void)
 */
void sheet_set_owner(Sheet* s, Element* owner) {
    if (s->owner_el != owner) {
        s->owner_el = owner;
        sheet_changed(s);
    }
}
