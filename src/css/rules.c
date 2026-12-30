#include "engine.h"
#include "cssc.h"
#include <math.h>

typedef struct Layer {
    Atom name;
    struct Layer *kids, *last, *next;
    u32 order;
} Layer;

typedef struct Named {
    NamedRule n;
    const Layer* layer;
    u8 type;
} Named;

typedef struct Builder {
    StyleEngine* se;
    RuleIndex* ix;
    Layer root;
    u32 nlayers;
    VEC(Pending) v;
    VEC(Named) named;
    int imports;
    Arena* around;
    bool linked;
} Builder;

struct SheetRules {
    int refs;
    u32 version;
    Arena a;
    VEC(Pending) v;
    VEC(Named) named;
    VEC(const Selector*) sels;
    VEC(u32) decl_versions;
    VEC(MediaUse) media;
    u64 prefixed;
};

typedef struct Cx {
    Layer* layer;
    const Around* in;
    const Selector* sel;
    bool starting;
    u8 origin;
} Cx;

/**
 * Append a layer to its parent's list; name 0 makes an anonymous one.
 * @param b (Builder*)
 * @param in (Layer*)
 * @param name (Atom)
 * @return (Layer*)
 */
static Layer* layer_new(Builder* b, Layer* in, Atom name) {
    Layer* l = arena_new(&b->ix->a, Layer);
    l->name  = name;
    if (in->last)
        in->last->next = l;
    else
        in->kids = l;
    in->last = l;
    b->nlayers++;
    return l;
}

/**
 * Return the layer with a dotted name below `in`, creating what is missing.
 * @param b (Builder*)
 * @param in (Layer*)
 * @param dotted (Atom)
 * @return (Layer*)
 */
static Layer* layer_at(Builder* b, Layer* in, Atom dotted) {
    Str s = atom_str(dotted);
    for (size_t i = 0; i <= s.n;) {
        size_t j = i;
        while (j < s.n && s.p[j] != '.')
            j++;
        Atom a   = atom(str_sub(s, i, j));
        Layer* k = in->kids;
        while (k && k->name != a)
            k = k->next;
        in = k ? k : layer_new(b, in, a);
        i  = j + 1;
    }
    return in;
}

/**
 * Nested layers come before what sits directly in their parent.
 * @param b (Builder*)
 * @return (void)
 */
static void layer_order(Builder* b) {
    VEC(Layer*) st   = {0};
    VEC(Layer*) post = {0};
    vec_push(&st, &b->root);
    while (st.n) {
        Layer* l = vec_pop(&st);
        vec_push(&post, l);
        for (Layer* k = l->kids; k; k = k->next)
            vec_push(&st, k);
    }
    for (size_t i = post.n; i-- > 0;)
        post.p[i]->order = (u32)(post.n - 1 - i);
    vec_free(&st);
    vec_free(&post);
}

/**
 * Return the shared selector :where(:scope) that bare declarations in @scope stand for.
 * @return (const Selector*)
 */
static const Selector* scope_self(void) {
    static Selector* s;
    if (!s)
        s = sel_of_table(SEL(WHERE(IS_(scope))), NULL, NULL);
    return s;
}

/**
 * File each selector of a style rule under its keys, to be indexed.
 * @param b (Builder*)
 * @param sel (const Selector*)
 * @param d (const Decls*)
 * @param cx (const Cx*)
 * @return (void)
 */
static void add_rule(Builder* b, const Selector* sel, const Decls* d, const Cx* cx) {
    if (!sel || !d || !d->d.n)
        return;
    const u32 order  = (u32)b->ix->sels.n;
    const bool scope = cx->in && cx->in->scope;
    vec_push(&b->ix->sels, sel);
    vec_push(&b->ix->decl_versions, d->version);
    for (int i = 0; i < sel->l.n; i++) {
        const SelComplex* c = &sel->l.v[i];
        if (!c->ncomp || c->pseudo == SPE_WEBKIT_UNKNOWN || c->pseudo_of)
            continue;
        Pending p = {.r     = {.sel      = c,
                               .self     = c->self,
                               .up       = c->up,
                               .decls    = d,
                               .in       = cx->in,
                               .anc      = {c->anc[0], c->anc[1]},
                               .order    = order,
                               .spec     = c->spec,
                               .only     = scope ? 0 : sel_only_name(c),
                               .pseudo   = c->pseudo,
                               .origin   = cx->origin,
                               .starting = cx->starting,
                               .more_anc = c->anc[REF_ANC] != 0},
                     .layer = cx->layer};
        b->ix->pseudos |= 1ull << c->pseudo;
        for (int k = 0; k < c->nkeys; k++) {
            Atom low;
            Str start;
            p.key = (u32)c->keys[k].kind << 28 | (c->keys[k].atom & 0xFFFFFFF);
            if (c->keys[k].kind == SEL_KEY_ATTR && sel_value_prefix(c, &low, &start)) {
                p.key = (u32)KEY_PREFIX << 28 | prefix_key(low, start);
                b->ix->prefixed |= 1ull << (low & 63);
            }
            if (c->keys[k].kind == SEL_KEY_PART)
                b->ix->has_part = b->linked = true;
            vec_push(&b->v, p);
        }
        if (scope && c->uses_scope && !(c->nkeys == 1 && c->keys[0].kind == SEL_KEY_HOST)) {
            p.key = (u32)SEL_KEY_HOST << 28;
            vec_push(&b->v, p);
        }
    }
}

/**
 * Becoming a scope root, or a limit, matters to the element and to everything below it.
 * @param ix (RuleIndex*)
 * @param root (Selector*)
 * @return (void)
 */
static void scope_features(RuleIndex* ix, Selector* root) {
    if (!root)
        return;
    Selector* below = sel_of_table(SEL({.t = CS_NEST}, DESC, ANY), NULL, root);
    vec_push(&ix->limits, root);
    vec_push(&ix->limits, below);
    vec_push(&ix->made, below);
}

/**
 * Evaluate a media condition and record the answer, so that a change of it is noticed.
 * @param b (Builder*)
 * @param c (const Cond*)
 * @return (bool)
 */
static bool media_now(Builder* b, const Cond* c) {
    if (!c)
        return true;
    MediaUse u = {c, cond_media(c, &b->se->env)};
    vec_push(&b->ix->media, u);
    return u.was;
}

static void add_sheet(Builder* b, Sheet* s, Cx cx, int depth);

/**
 * Tell whether rules of a type are looked up by name later.
 * @param type (int)
 * @return (bool)
 */
static bool is_named(int type) {
    return type == RULE_KEYFRAMES || type == RULE_FONT_FACE || type == RULE_PROPERTY ||
           type == RULE_COUNTER_STYLE || type == RULE_PAGE || type == RULE_FONT_FEATURE_VALUES ||
           type == RULE_POSITION_TRY || type == RULE_VIEW_TRANSITION;
}

/**
 * Return the entry of a rule that others refer to by name.
 * @param r (Rule*)
 * @return (NamedRule)
 */
static NamedRule named(Rule* r) {
    return (NamedRule){.rule = r, .version = r->decls ? r->decls->version : 0};
}

/**
 * Return the conditions `out` with one more, a container or a scope, inside of them.
 * @param b (Builder*)
 * @param out (const Around*) may be NULL
 * @param cont (const Rule*) or NULL
 * @param scope (const Rule*) or NULL
 * @return (const Around*)
 */
static const Around* around(Builder* b, const Around* out, const Rule* cont, const Rule* scope) {
    Arena* a  = b->around;
    Around* n = arena_new(a, Around);
    if (out)
        *n = *out;
    if (cont) {
        ContNode* c = arena_new(a, ContNode);
        *c          = (ContNode){cont, (ContNode*)(uintptr_t)n->cont};
        n->cont     = c;
    }
    if (scope) {
        ScopeNode* s = arena_new(a, ScopeNode);
        *s           = (ScopeNode){scope, (ScopeNode*)(uintptr_t)n->scope};
        n->scope     = s;
    }
    return n;
}

/**
 * Collect the rules below `parent` that apply now, following imports up to a limit.
 * @param b (Builder*)
 * @param parent (const Rule*)
 * @param cx (Cx)
 * @param depth (int)
 * @return (void)
 */
static void add_kids(Builder* b, const Rule* parent, Cx cx, int depth) {
    for (size_t i = 0; i < parent->kids.n; i++) {
        Rule* r = parent->kids.p[i];
        Cx in   = cx;
        switch (r->type) {
        case RULE_STYLE:
            in.sel = r->sel;
            add_rule(b, r->sel, r->decls, &in);
            if (r->kids.n)
                add_kids(b, r, in, depth);
            break;
        case RULE_NESTED_DECLS:
            add_rule(b, cx.sel, r->decls, &cx);
            break;
        case RULE_MEDIA:
            if (media_now(b, r->cond))
                add_kids(b, r, cx, depth);
            break;
        case RULE_SUPPORTS:
            if (cond_supports(r->cond))
                add_kids(b, r, cx, depth);
            break;
        case RULE_STARTING_STYLE:
            in.starting         = true;
            b->ix->has_starting = b->linked = true;
            add_kids(b, r, in, depth);
            break;
        case RULE_LAYER_STATEMENT:
            b->linked = true;
            for (int k = 0; k < r->nnames; k++)
                layer_at(b, cx.layer, r->names[k]);
            break;
        case RULE_LAYER_BLOCK:
            b->linked = true;
            in.layer  = r->nnames ? layer_at(b, cx.layer, r->names[0]) : layer_new(b, cx.layer, 0);
            add_kids(b, r, in, depth);
            break;
        case RULE_CONTAINER:
            in.in                = around(b, cx.in, r, NULL);
            b->ix->has_container = true;
            add_kids(b, r, in, depth);
            break;
        case RULE_SCOPE:
            b->linked = true;
            in.in     = around(b, cx.in, NULL, r);
            in.sel    = scope_self();
            scope_features(b->ix, r->sel);
            scope_features(b->ix, r->sel2);
            add_kids(b, r, in, depth);
            break;
        case RULE_IMPORT: {
            bool on =
                media_now(b, r->cond) && (!r->supports.p || css_supports_condition(r->supports));
            b->linked = true;
            if (on && r->has_layer)
                in.layer =
                    r->nnames ? layer_at(b, cx.layer, r->names[0]) : layer_new(b, cx.layer, 0);
            if (on && r->scoped) {
                in.in = around(b, cx.in, NULL, r);
                scope_features(b->ix, r->sel);
                scope_features(b->ix, r->sel2);
            }
            if (on && r->import && depth < 32 && b->imports++ < 4096)
                add_sheet(b, r->import, in, depth + 1);
            break;
        }
        default:
            if (is_named(r->type))
                vec_push(&b->named, (Named){.n = named(r), .layer = cx.layer, .type = r->type});
            break;
        }
    }
}

/**
 * Collect the rules of a sheet, unless it is disabled or its media do not match.
 * @param b (Builder*)
 * @param s (Sheet*)
 * @param cx (Cx)
 * @param depth (int)
 * @return (void)
 */
static void add_sheet(Builder* b, Sheet* s, Cx cx, int depth) {
    if (s->disabled || !media_now(b, s->media))
        return;
    add_kids(b, &s->root, cx, depth);
}

/**
 * Drop a reference to what a sheet keeps of its rules; NULL is allowed.
 * @param f (struct SheetRules*)
 * @return (void)
 */
void sheet_rules_unref(struct SheetRules* f) {
    if (!f || --f->refs)
        return;
    arena_free(&f->a);
    vec_free(&f->v);
    vec_free(&f->named);
    vec_free(&f->sels);
    vec_free(&f->decl_versions);
    vec_free(&f->media);
    free(f);
}

/**
 * Report whether what a sheet keeps of its rules is what applies now.
 * @param s (const Sheet*)
 * @param env (const MediaEnv*)
 * @return (bool)
 */
static bool flat_current(const Sheet* s, const MediaEnv* env) {
    const struct SheetRules* f = s->flat;
    if (!f || f->version != s->version)
        return false;
    for (size_t i = 0; i < f->media.n; i++)
        if (cond_media(f->media.p[i].cond, env) != f->media.p[i].was)
            return false;
    return true;
}

#define APPEND(to, from, at)                                                                       \
    do {                                                                                           \
        const size_t n_ = (from)->n - (at);                                                        \
        vec_reserve(to, (to)->n + n_);                                                             \
        if (n_)                                                                                    \
            memcpy((to)->p + (to)->n, (from)->p + (at), n_ * sizeof *(from)->p);                   \
        (to)->n += n_;                                                                             \
    } while (0)

/**
 * Add the rules that a sheet has kept.
 * @param b (Builder*)
 * @param f (struct SheetRules*)
 * @return (void)
 */
static void add_flat(Builder* b, struct SheetRules* f) {
    const u32 order   = (u32)b->ix->sels.n;
    const size_t at   = b->v.n;
    const size_t name = b->named.n;
    b->ix->prefixed |= f->prefixed;
    APPEND(&b->v, &f->v, 0);
    APPEND(&b->named, &f->named, 0);
    APPEND(&b->ix->sels, &f->sels, 0);
    APPEND(&b->ix->decl_versions, &f->decl_versions, 0);
    APPEND(&b->ix->media, &f->media, 0);
    for (size_t i = at; i < b->v.n; i++) {
        b->v.p[i].r.order += order;
        b->v.p[i].layer = &b->root;
        b->ix->pseudos |= 1ull << b->v.p[i].r.pseudo;
        b->ix->has_container |= b->v.p[i].r.in != NULL;
    }
    for (size_t i = name; i < b->named.n; i++)
        b->named.p[i].layer = &b->root;
}

/**
 * Add the rules of one of the sheets of an index.
 * @param b (Builder*)
 * @param s (Sheet*)
 * @return (void)
 */
static void add_top_sheet(Builder* b, Sheet* s) {
    if (flat_current(s, &b->se->env)) {
        add_flat(b, s->flat);
        s->flat->refs++;
        vec_push(&b->ix->flats, s->flat);
        return;
    }
    RuleIndex* ix   = b->ix;
    const size_t at = b->v.n, name = b->named.n, sel = ix->sels.n, media = ix->media.n;
    struct SheetRules* f = s->indexed == s->version + 1 ? xcalloc(1, sizeof *f) : NULL;
    b->linked            = false;
    b->around            = f ? &f->a : &ix->a;
    add_sheet(b, s, (Cx){.layer = &b->root, .origin = s->origin}, 0);
    s->indexed = s->version + 1;
    if (!f)
        return;
    f->refs = 1;
    vec_push(&ix->flats, f);
    if (b->linked)
        return;
    sheet_rules_unref(s->flat);
    f->refs++;
    s->flat     = f;
    f->version  = s->version;
    f->prefixed = ix->prefixed;
    APPEND(&f->v, &b->v, at);
    APPEND(&f->named, &b->named, name);
    APPEND(&f->sels, &ix->sels, sel);
    APPEND(&f->decl_versions, &ix->decl_versions, sel);
    APPEND(&f->media, &ix->media, media);
    for (size_t i = 0; i < f->v.n; i++)
        f->v.p[i].r.order -= (u32)sel;
}

/**
 * Return the slot of a key in an index, or the free one where it belongs.
 * @param ix (const RuleIndex*)
 * @param key (u32)
 * @return (KeyRange*)
 */
static KeyRange* slot_of(const RuleIndex* ix, u32 key) {
    u32 h = key * 2654435761u >> 9;
    while (ix->slots[h & (ix->cap - 1)].n && ix->slots[h & (ix->cap - 1)].key != key)
        h++;
    return &ix->slots[h & (ix->cap - 1)];
}

/**
 * Make rules those of an index, grouped by key in a hash table; within a key they keep their order.
 * @param ix (RuleIndex*)
 * @param v (const Pending*)
 * @param n (size_t)
 * @return (void)
 */
void index_file(RuleIndex* ix, const Pending* v, size_t n) {
    for (ix->cap = 8; ix->cap < n * 2; ix->cap *= 2) {
    }
    ix->slots = xcalloc(ix->cap, sizeof *ix->slots);
    for (size_t i = 0; i < n; i++) {
        KeyRange* k = slot_of(ix, v[i].key);
        k->key      = v[i].key;
        k->n++;
    }
    u32 at = 0;
    for (u32 i = 0; i < ix->cap; i++) {
        ix->slots[i].at = at;
        at += ix->slots[i].n;
    }
    vec_reserve(&ix->r, n);
    ix->r.n = n;
    for (size_t i = 0; i < n; i++)
        ix->r.p[slot_of(ix, v[i].key)->at++] = v[i].r;
    for (u32 i = 0; i < ix->cap; i++)
        ix->slots[i].at -= ix->slots[i].n;
}

/**
 * Make the features of an index, from those of one that goes away when there is one.
 * @param ix (RuleIndex*)
 * @param was (RuleIndex*) NULL: from scratch
 * @param fresh (const RuleRef**) by order, the rules that `was` lacks
 * @param gone (u32) how many rules of `was` ix lacks
 * @return (void)
 */
void index_features(RuleIndex* ix, RuleIndex* was, const RuleRef** fresh, u32 gone) {
    if (ix->features)
        return;
    const bool more = was && was->refs == 1 && (was->stale + gone) * 2 < was->sels.n;
    if (more) {
        ix->features  = was->features;
        ix->stale     = was->stale + gone;
        was->features = NULL;
    } else
        ix->features = sel_features_new();
    for (size_t i = 0; i < ix->sels.n; i++)
        if (!more || fresh[i])
            sel_features_add(ix->features, ix->sels.p[i]);
    for (size_t i = 0; i < ix->limits.n; i++)
        sel_features_add(ix->features, ix->limits.p[i]);
}

/**
 * File each rule whose subject has several classes under the one fewest rules ask for.
 * @param b (Builder*)
 * @return (void)
 */
static void spread_classes(Builder* b) {
    enum { SLOTS = 4096, CROWDED = 16 };

    if (b->v.n <= CROWDED)
        return;
#define CLASS_KEY(atom) ((u32)SEL_KEY_CLASS << 28 | ((atom) & 0xFFFFFFF))
#define USED(key) used[(key) * 2654435761u >> 20]
    u32* used = xcalloc(SLOTS, sizeof *used);
    for (size_t i = 0; i < b->v.n; i++)
        if (b->v.p[i].key >> 28 == SEL_KEY_CLASS)
            USED(b->v.p[i].key)++;
    for (size_t i = 0; i < b->v.n; i++) {
        Pending* p          = &b->v.p[i];
        const SelComplex* c = p->r.sel;
        if (p->key >> 28 != SEL_KEY_CLASS || c->nkeys != 1 || USED(p->key) <= CROWDED)
            continue;
        u32 best  = p->key;
        bool own  = false;
        bool more = true;
        for (int k = 0; more; k++) {
            Atom low = sel_subject_class(c, k, &more);
            if (!low)
                continue;
            u32 key = CLASS_KEY(low);
            own |= key == p->key;
            if (USED(key) < USED(best))
                best = key;
        }
        if (!own || best == p->key)
            continue;
        USED(p->key)--;
        USED(best)++;
        p->key = best;
    }
#undef USED
#undef CLASS_KEY
    free(used);
}

/**
 * Turn the collected rules into the hash index and the lists of named rules.
 * @param b (Builder*)
 * @return (void)
 */
static void index_finish(Builder* b) {
    RuleIndex* ix = b->ix;
    layer_order(b);
#define LAYER(l) ((u16)MIN((l)->order, 0xFFFEu) + (u16)((l) == &b->root))
    spread_classes(b);
    for (size_t i = 0; i < b->v.n; i++)
        b->v.p[i].r.layer = LAYER(b->v.p[i].layer);
    index_file(ix, b->v.p, b->v.n);
    for (size_t i = 1; i < b->named.n; i++) {
        Named n  = b->named.p[i];
        size_t k = i;
        for (; k && LAYER(b->named.p[k - 1].layer) > LAYER(n.layer); k--)
            b->named.p[k] = b->named.p[k - 1];
        b->named.p[k] = n;
    }
    for (size_t i = 0; i < b->named.n; i++) {
        Named* n   = &b->named.p[i];
        n->n.layer = LAYER(n->layer);
        if (n->type == RULE_KEYFRAMES)
            vec_push(&ix->keyframes, n->n);
        else if (n->type == RULE_FONT_FACE)
            vec_push(&ix->faces, n->n);
        else if (n->type == RULE_PROPERTY)
            vec_push(&ix->props, n->n);
        else if (n->type == RULE_PAGE)
            vec_push(&ix->pages, n->n);
        else if (n->type == RULE_VIEW_TRANSITION)
            vec_push(&ix->across, n->n);
        else if (n->type == RULE_FONT_FEATURE_VALUES)
            vec_push(&ix->features_of, n->n);
        else if (n->type == RULE_POSITION_TRY)
            vec_push(&ix->tries, n->n);
        else
            vec_push(&ix->counters, n->n);
    }
#undef LAYER
    vec_free(&b->v);
    vec_free(&b->named);
}

/**
 * Build the hash index and the lists of named rules from the sheets of `ix`.
 * @param se (StyleEngine*)
 * @param ix (RuleIndex*)
 * @return (void)
 */
static void index_build(StyleEngine* se, RuleIndex* ix) {
    Builder b = {.se = se, .ix = ix};
    for (size_t i = 0; i < ix->sheets.n; i++)
        add_top_sheet(&b, ix->sheets.p[i]);
    index_finish(&b);
}

/**
 * Return the index of the style rules directly in a sheet, making it when there is none yet.
 * @param se (StyleEngine*)
 * @param s (Sheet*)
 * @return (RuleIndex*) lives as long as the sheet
 */
RuleIndex* index_of_sheet(StyleEngine* se, Sheet* s) {
    if (s->index)
        return s->index;
    RuleIndex* ix = s->index = xcalloc(1, sizeof *ix);
    Builder b                = {.se = se, .ix = ix, .around = &ix->a};
    ix->refs                 = 1;
    for (size_t i = 0; i < s->root.kids.n; i++) {
        const Rule* r = s->root.kids.p[i];
        if (r->type == RULE_STYLE)
            add_rule(&b, r->sel, r->decls, &(Cx){.layer = &b.root, .origin = s->origin});
    }
    index_finish(&b);
    index_features(ix, NULL, NULL, 0);
    return ix;
}

/**
 * Report whether an index was made from exactly these sheets in their current versions.
 * @param ix (const RuleIndex*)
 * @param sheets (Sheet* const*)
 * @param n (size_t)
 * @return (bool)
 */
bool index_current(const RuleIndex* ix, Sheet* const* sheets, size_t n) {
    if (ix->sheets.n != n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (ix->sheets.p[i] != sheets[i] || ix->versions.p[i] != sheets[i]->version)
            return false;
    return true;
}

/**
 * Report whether any media condition of an index now has another answer.
 * @param ix (const RuleIndex*)
 * @param env (const MediaEnv*)
 * @return (bool)
 */
bool index_media_changed(const RuleIndex* ix, const MediaEnv* env) {
    for (size_t i = 0; i < ix->media.n; i++)
        if (cond_media(ix->media.p[i].cond, env) != ix->media.p[i].was)
            return true;
    return false;
}

/**
 * Return an index for the sheets, shared if there is a current one; the caller owns a reference.
 * @param se (StyleEngine*)
 * @param sheets (Sheet* const*)
 * @param n (size_t)
 * @return (RuleIndex*)
 */
RuleIndex* index_get(StyleEngine* se, Sheet* const* sheets, size_t n) {
    for (size_t i = 0; i < se->indexes.n; i++) {
        RuleIndex* ix = se->indexes.p[i];
        if (index_current(ix, sheets, n) && !index_media_changed(ix, &se->env)) {
            ix->refs++;
            return ix;
        }
    }
    RuleIndex* ix = xcalloc(1, sizeof *ix);
    ix->refs      = 1;
    for (size_t i = 0; i < n; i++) {
        sheet_ref(sheets[i]);
        vec_push(&ix->sheets, sheets[i]);
        vec_push(&ix->versions, sheets[i]->version);
        vec_push(&ix->remade, sheets[i]->remade);
    }
    index_build(se, ix);
    vec_push(&se->indexes, ix);
    return ix;
}

/**
 * Drop a reference to an index, freeing it with the last one; NULL is allowed.
 * @param se (StyleEngine*) or NULL for the index of a sheet
 * @param ix (RuleIndex*)
 * @return (void)
 */
void index_unref(StyleEngine* se, RuleIndex* ix) {
    if (!ix || --ix->refs)
        return;
    for (size_t i = 0; se && i < se->indexes.n; i++)
        if (se->indexes.p[i] == ix) {
            vec_remove(&se->indexes, i);
            break;
        }
    sel_features_free(ix->features);
    for (size_t i = 0; i < ix->flats.n; i++)
        sheet_rules_unref(ix->flats.p[i]);
    vec_free(&ix->flats);
    for (size_t i = 0; i < ix->made.n; i++)
        selector_free(ix->made.p[i]);
    vec_free(&ix->made);
    for (size_t i = 0; i < ix->sheets.n; i++)
        sheet_unref(ix->sheets.p[i]);
    vec_free(&ix->sheets);
    vec_free(&ix->versions);
    vec_free(&ix->remade);
    vec_free(&ix->sels);
    vec_free(&ix->decl_versions);
    vec_free(&ix->limits);
    vec_free(&ix->r);
    vec_free(&ix->media);
    vec_free(&ix->keyframes);
    vec_free(&ix->faces);
    vec_free(&ix->props);
    vec_free(&ix->counters);
    vec_free(&ix->pages);
    vec_free(&ix->across);
    vec_free(&ix->features_of);
    vec_free(&ix->tries);
    free(ix->slots);
    arena_free(&ix->a);
    free(ix);
}

/**
 * Return the value of a rule's descriptor by its lower case name, or NULL.
 * @param r (const Rule*)
 * @param name (Str)
 * @return (const Val*)
 */
const Val* rule_desc(const Rule* r, Str name) {
    const Decl* d = r->decls ? decls_find(r->decls, PROP_CUSTOM, atom(name)) : NULL;
    return d ? d->v : NULL;
}

/**
 * Make a custom property value from a copy of `s`.
 * @param a (Arena*)
 * @param s (Str)
 * @return (const VarVal*)
 */
static const VarVal* var_val(Arena* a, Str s) {
    VarVal* v = arena_new(a, VarVal);
    v->text   = arena_str(a, s);
    v->hash   = str_hash(s);
    return v;
}

/**
 * The initial value must not depend on anything: evaluate it with absolute units only.
 * @param se (StyleEngine*)
 * @param a (Arena*)
 * @param name (Atom)
 * @param syntax (Str)
 * @param inherits (bool)
 * @param has_initial (bool)
 * @param initial (Str)
 * @param base (Str)
 * @return (PropReg*)
 */
static PropReg* make_reg(StyleEngine* se, Arena* a, Atom name, Str syntax, bool inherits,
                         bool has_initial, Str initial, Str base) {
    PropReg* r = arena_new(a, PropReg);
    *r         = (PropReg){.name = name, .inherits = inherits, .syntax_text = arena_str(a, syntax)};
    syntax     = str_trim(syntax);
    r->universal = str_eq(syntax, S("*"));
    if (!r->universal && !(r->syntax = grammar_compile_syntax(arena_str(a, syntax), a)))
        return NULL;
    if (!has_initial)
        return r;
    RawVal* raw = raw_parse(a, initial, base);
    if (raw->has_var || !css_raw_ok(raw->toks, raw->n) ||
        (raw->n == 1 && raw->toks[0].type == TK_IDENT && css_is_wide(kw_id(raw->toks[0].s))))
        return NULL;
    if (r->universal) {
        r->initial_text = var_val(a, raw->text);
        return r;
    }
    for (int i = 0; i < raw->n; i++)
        if (raw->toks[i].type == TK_DIM) {
            int u = unit_id(raw->toks[i].s);
            if (u >= U_vw && u < U_cqw) {
                if (se)
                    se->regs_viewport = true;
            } else if (u < 0 || css_units[u].factor == 0)
                return NULL;
        }
    PS p = {.t = raw->toks, .n = raw->n, .a = a, .base_url = base, .flags = PF_NO_TREE};
    if (!raw->n || !grammar_match_all(r->syntax, &p, &r->initial))
        return NULL;
    Buf b       = {0};
    u16 uses    = 0;
    UnitEnv ue  = {.se = se, .font = style_initial(), .root_size = 16, .uses = &uses};
    CalcEnv env = unit_env(&ue);
    ColorCtx cx = {.current = {.a = 1}, .env = &env};
    val_put_computed(&b, r->initial, &env, &cx);
    r->initial_text = var_val(a, buf_str(&b));
    buf_free(&b);
    return r;
}

/**
 * Report whether a string is a valid syntax definition for a registered property.
 * @param s (Str)
 * @return (bool)
 */
bool css_syntax_ok(Str s) {
    Arena a = {0};
    const bool ok =
        str_eq(str_trim(s), S("*")) || grammar_compile_syntax(arena_str(&a, str_trim(s)), &a);
    arena_free(&a);
    return ok;
}

/**
 * Report whether an initial value fits a syntax and does not depend on an element.
 * @param syntax (Str)
 * @param initial (Str)
 * @param base (Str)
 * @return (bool)
 */
bool css_property_initial_ok(Str syntax, Str initial, Str base) {
    Arena a       = {0};
    const bool ok = make_reg(NULL, &a, 0, syntax, false, true, initial, base) != NULL;
    arena_free(&a);
    return ok;
}

/**
 * Store a registered property in the hash table, replacing one of the same name.
 * @param se (StyleEngine*)
 * @param r (const PropReg*)
 * @return (void)
 */
static void reg_put(StyleEngine* se, const PropReg* r) {
    u32 h = r->name * 2654435761u >> 9;
    while (se->regmap[h & (se->regcap - 1)].name &&
           se->regmap[h & (se->regcap - 1)].name != r->name)
        h++;
    se->regmap[h & (se->regcap - 1)].name = r->name;
    se->regmap[h & (se->regcap - 1)].r    = r;
}

/**
 * Collect the registered properties of @property rules and script; script wins.
 * @param se (StyleEngine*)
 * @return (void)
 */
void engine_props_rebuild(StyleEngine* se) {
    arena_free(&se->reg_arena);
    se->regs.n          = 0;
    const RuleIndex* ix = se->tree->ix;
    size_t want         = (ix ? ix->props.n : 0) + se->js_regs.n;
    free(se->regmap);
    se->regmap = NULL;
    se->regcap = 0;
    if (!want)
        return;
    for (se->regcap = 16; se->regcap < want * 2; se->regcap *= 2) {
    }
    se->regmap = xcalloc(se->regcap, sizeof *se->regmap);
    for (size_t i = 0; ix && i < ix->props.n; i++) {
        const Rule* r = ix->props.p[i].rule;
        const Val *sy = rule_desc(r, S("syntax")), *in = rule_desc(r, S("inherits")),
                  *iv = rule_desc(r, S("initial-value"));
        PropReg* g    = make_reg(se, &se->reg_arena, r->name, sy ? val_str(sy) : S("*"),
                                 (!in || val_kw(in, KW_true)), iv != NULL,
                              iv ? iv->raw->text : (Str){0}, r->sheet->base_url);
        if (g)
            reg_put(se, g);
    }
    for (size_t i = 0; i < se->js_regs.n; i++)
        reg_put(se, se->js_regs.p[i]);
    for (u32 i = 0; i < se->regcap; i++)
        if (se->regmap[i].name)
            vec_push(&se->regs, (PropReg*)(uintptr_t)se->regmap[i].r);
}

/**
 * Look up a registered custom property, or NULL.
 * @param se (StyleEngine*)
 * @param name (Atom)
 * @return (const PropReg*)
 */
const PropReg* engine_registered(StyleEngine* se, Atom name) {
    if (!se->regcap)
        return NULL;
    for (u32 h = name * 2654435761u >> 9;; h++) {
        Atom k = se->regmap[h & (se->regcap - 1)].name;
        if (!k)
            return NULL;
        if (k == name)
            return se->regmap[h & (se->regcap - 1)].r;
    }
}

/**
 * Return the i-th registered property, or NULL past the end.
 * @param se (StyleEngine*)
 * @param i (int)
 * @return (const PropReg*)
 */
const PropReg* engine_registered_at(StyleEngine* se, int i) {
    return (size_t)i < se->regs.n ? se->regs.p[i] : NULL;
}

/**
 * Register a property as CSS.registerProperty(); false with a DOM exception name.
 * @param se (StyleEngine*)
 * @param name (Str)
 * @param syntax (Str)
 * @param inherits (bool)
 * @param initial (const Str*)
 * @param exc (const char**)
 * @return (bool)
 */
bool style_register_property(StyleEngine* se, Str name, Str syntax, bool inherits,
                             const Str* initial, const char** exc) {
    *exc = "SyntaxError";
    if (name.n < 3 || !str_starts(name, S("--")))
        return false;
    Atom a = atom(name);
    for (size_t i = 0; i < se->js_regs.n; i++)
        if (se->js_regs.p[i]->name == a) {
            *exc = "InvalidModificationError";
            return false;
        }
    PropReg* r = make_reg(se, &se->js_arena, a, syntax, inherits, initial != NULL,
                          initial ? *initial : (Str){0}, se->doc->base_url);
    if (!r)
        return false;
    *exc = NULL;
    vec_push(&se->js_regs, r);
    engine_props_rebuild(se);
    engine_share_clear(se);
    style_invalidate_all(se);
    return true;
}

/**
 * Return a font-weight descriptor as a number from 1 to 1000, or `dflt`.
 * @param v (const Val*)
 * @param dflt (int)
 * @return (int)
 */
static int weight_of(const Val* v, int dflt) {
    return !v               ? dflt
           : v->t == VT_KW  ? (v->kw == KW_bold ? 700 : dflt)
           : v->t == VT_NUM ? (int)CLAMP(v->num, 1, 1000)
                            : dflt;
}

/**
 * Return a font-stretch descriptor in percent; 100 when it is missing.
 * @param v (const Val*)
 * @return (f32)
 */
static f32 stretch_of(const Val* v) {
    static const u16 k[] = {KW_ultra_condensed, KW_extra_condensed, KW_condensed,
                            KW_semi_condensed,  KW_normal,          KW_semi_expanded,
                            KW_expanded,        KW_extra_expanded,  KW_ultra_expanded};
    static const f32 p[] = {50, 62.5f, 75, 87.5f, 100, 112.5f, 125, 150, 200};
    if (v && v->t == VT_PCT)
        return (f32)v->num;
    for (int i = 0; v && i < 9; i++)
        if (val_kw(v, k[i]))
            return p[i];
    return 100;
}

/**
 * Return item `i` of a descriptor that may be a single value; NULL past the end.
 * @param v (const Val*)
 * @param i (u32)
 * @return (const Val*)
 */
static const Val* nth(const Val* v, u32 i) {
    return !v                                  ? NULL
           : v->t == VT_LIST || v->t == VT_SEQ ? (i < v->n ? v->v[i] : NULL)
           : i                                 ? NULL
                                               : v;
}

/**
 * Report whether a format() of @font-face src can be loaded; NULL means no hint, so yes.
 * @param f (const Val*)
 * @return (bool)
 */
bool css_font_format_ok(const Val* f) {
    static const char* const ok[] = {"woff2",
                                     "woff",
                                     "truetype",
                                     "opentype",
                                     "collection",
                                     "woff2-variations",
                                     "woff-variations",
                                     "truetype-variations",
                                     "opentype-variations"};
    if (!f)
        return true;
    const Val* x = f->n ? f->v[0] : NULL;
    if (!x)
        return true;
    Str s = x->t == VT_KW ? kw_str(x->kw) : val_str(x);
    for (size_t i = 0; i < ARRAY_LEN(ok); i++)
        if (str_ieq(s, str_c(ok[i])))
            return true;
    return false;
}

/**
 * Find a function by name inside a value, a few levels deep, or NULL.
 * @param v (const Val*)
 * @param kw (u16)
 * @param depth (int)
 * @return (const Val*)
 */
static const Val* find_fn(const Val* v, u16 kw, int depth) {
    if (!v || depth > 4)
        return NULL;
    if (v->t == VT_FN && v->kw == kw)
        return v;
    if (v->t == VT_SEQ || v->t == VT_LIST)
        for (u32 i = 0; i < v->n; i++) {
            const Val* r = find_fn(v->v[i], kw, depth + 1);
            if (r)
                return r;
        }
    return NULL;
}

/**
 * Find the first URL inside a value, a few levels deep, or NULL.
 * @param v (const Val*)
 * @param depth (int)
 * @return (const Val*)
 */
static const Val* find_url(const Val* v, int depth) {
    if (!v || depth > 4 || v->t == VT_URL)
        return v && v->t == VT_URL ? v : NULL;
    if (v->t == VT_SEQ || v->t == VT_LIST)
        for (u32 i = 0; i < v->n; i++) {
            const Val* r = find_url(v->v[i], depth + 1);
            if (r)
                return r;
        }
    return NULL;
}

/**
 * A <family>: a string, or words that count as joined by single spaces.
 * @param v (const Val*)
 * @param out (Buf*)
 * @return (void)
 */
static void family_name(const Val* v, Buf* out) {
    if (v->t != VT_LIST && v->t != VT_SEQ) {
        buf_puts(out, v->t == VT_KW ? kw_str(v->kw) : val_str(v));
        return;
    }
    for (u32 i = 0; i < v->n; i++) {
        if (i)
            buf_putc(out, ' ');
        buf_puts(out, v->v[i]->t == VT_KW ? kw_str(v->v[i]->kw) : val_str(v->v[i]));
    }
}

/**
 * Return a percentage descriptor as a fraction, or `normal` when it is absent or a keyword.
 * @param r (const Rule*)
 * @param name (Str)
 * @param normal (f32)
 * @return (f32)
 */
static f32 fraction_desc(const Rule* r, Str name, f32 normal) {
    const Val* v = nth(rule_desc(r, name), 0);
    return v && v->t != VT_KW ? (f32)(v->num / 100) : normal;
}

/**
 * Add an @font-face rule to the font set and store the id it gets.
 * @param se (StyleEngine*)
 * @param f (FontFace*)
 * @return (void)
 */
static void face_register(StyleEngine* se, FontFace* f) {
    const Rule* r  = f->rule;
    const Val *fam = rule_desc(r, S("font-family")), *w = rule_desc(r, S("font-weight")),
              *st = rule_desc(r, S("font-stretch")), *sl = rule_desc(r, S("font-style")),
              *ur = rule_desc(r, S("unicode-range"));
    int w0 = weight_of(nth(w, 0), 400), w1 = nth(w, 1) ? weight_of(nth(w, 1), 400) : w0;
    f32 s0 = stretch_of(nth(st, 0)), s1 = nth(st, 1) ? stretch_of(nth(st, 1)) : s0;
    int style = 0;
    for (u32 i = 0; i < 2; i++) {
        const Val* x = nth(sl, i);
        if (val_kw(x, KW_italic))
            style = 1;
        else if (val_kw(x, KW_oblique))
            style = 2;
    }
    VEC(u32) rg = {0};
    for (u32 i = 0; ur && i < ur->n; i++) {
        vec_push(&rg, (u32)ur->v[i]->num);
        vec_push(&rg, ur->v[i]->n);
    }
    Buf name = {0};
    if (f->off)
        buf_putc(&name, 1);
    else
        family_name(fam, &name);
    f->id = fontset_add(se->fonts, buf_str(&name), MIN(w0, w1), MAX(w0, w1), MIN(s0, s1),
                        MAX(s0, s1), style, rg.p, (int)(rg.n / 2), NULL);
    fontset_set_adjust(se->fonts, f->id,
                       (FontAdjust){.size     = fraction_desc(r, S("size-adjust"), 1),
                                    .ascent   = fraction_desc(r, S("ascent-override"), NAN),
                                    .descent  = fraction_desc(r, S("descent-override"), NAN),
                                    .line_gap = fraction_desc(r, S("line-gap-override"), NAN)});
    buf_free(&name);
    vec_free(&rg);
}

/**
 * Bring the font set and the list of faces to load in line with the @font-face rules.
 * @param se (StyleEngine*)
 * @return (void)
 */
void engine_faces_rebuild(StyleEngine* se) {
    const RuleIndex* ix = se->tree->ix;
    if (!se->fonts || (!se->faces.n && !se->js_faces.n && !(ix && ix->faces.n)))
        return;
    for (size_t i = 0; i < se->faces.n; i++)
        se->faces.p[i].seen = false;
    VEC(FontFace) next = {0};
    size_t nix         = ix ? ix->faces.n : 0;
    for (size_t i = 0; i < nix + se->js_faces.n; i++) {
        Rule* r  = i < nix ? ix->faces.p[i].rule : se->js_faces.p[i - nix].rule;
        bool off = i >= nix && se->js_faces.p[i - nix].off;
        if (!rule_desc(r, S("font-family")) || !(r->has_data || rule_desc(r, S("src"))))
            continue;
        FontFace nf = {.rule = r, .version = r->decls->version, .seen = true, .off = off};
        bool have   = false;
        for (size_t k = 0; k < se->faces.n && !have; k++) {
            FontFace* o = &se->faces.p[k];
            if (o->rule == r && o->version == nf.version && o->off == off && !o->seen) {
                o->seen = have = true;
                nf.id          = o->id;
            }
        }
        if (!have)
            face_register(se, &nf);
        vec_push(&next, nf);
    }
    for (size_t i = 0; i < se->faces.n; i++)
        if (!se->faces.p[i].seen)
            fontset_remove(se->fonts, se->faces.p[i].id);
    vec_free(&se->faces);
    memcpy(&se->faces, &next, sizeof next);
    arena_free(&se->face_arena);
    se->face_reqs.n = 0;
    for (size_t i = 0; i < se->faces.n; i++) {
        const Val *src = rule_desc(se->faces.p[i].rule, S("src")),
                  *dp  = rule_desc(se->faces.p[i].rule, S("font-display"));
        u32 nsrc       = src ? src->n : 0;
        FontFaceReq q  = {.id       = se->faces.p[i].id,
                          .urls     = arena_array(&se->face_arena, Str, nsrc),
                          .is_local = arena_array(&se->face_arena, bool, nsrc),
                          .display  = dp ? kw_str(dp->kw) : S("auto")};
        for (u32 k = 0; k < nsrc; k++) {
            const Val *u = find_url(src->v[k], 0), *lo = find_fn(src->v[k], KW_local, 0);
            if (lo && lo->n && lo->v[0]) {
                q.is_local[q.n] = true;
                Buf b           = {0};
                for (u32 j = 0; j < lo->n; j++) {
                    if (j)
                        buf_putc(&b, ' ');
                    family_name(lo->v[j], &b);
                }
                q.urls[q.n++] = arena_str(&se->face_arena, buf_str(&b));
                buf_free(&b);
            } else if (u && css_font_format_ok(find_fn(src->v[k], KW_format, 0)))
                q.urls[q.n++] = arena_str(&se->face_arena, u->url->abs);
        }
        vec_push(&se->face_reqs, q);
    }
}

/**
 * Rebuild the faces now, unless an update that does it is pending anyway.
 * @param se (StyleEngine*)
 * @return (void)
 */
static void faces_changed(StyleEngine* se) {
    if (se->ua && !se->sheets_changed && !se->tree->dirty && !se->in_update)
        engine_faces_rebuild(se);
}

/**
 * Add a FontFace of script; with `use` false it is loaded but no style can name it.
 * @param se (StyleEngine*)
 * @param r (Rule*)
 * @param use (bool)
 * @return (void)
 */
void style_face_add(StyleEngine* se, Rule* r, bool use) {
    size_t i = 0;
    while (i < se->js_faces.n && se->js_faces.p[i].rule != r)
        i++;
    if (i == se->js_faces.n) {
        sheet_ref(r->sheet);
        vec_push(&se->js_faces, ((JsFace){r, r->sheet, !use}));
    }
    se->js_faces.p[i].off = !use;
    faces_changed(se);
}

/**
 * Remove a FontFace of script and release its sheet; unknown rules are ignored.
 * @param se (StyleEngine*)
 * @param r (Rule*)
 * @return (void)
 */
void style_face_remove(StyleEngine* se, Rule* r) {
    for (size_t i = 0; i < se->js_faces.n; i++)
        if (se->js_faces.p[i].rule == r) {
            Sheet* s = se->js_faces.p[i].sheet;
            vec_remove(&se->js_faces, i);
            for (size_t k = se->faces.n; k-- > 0;)
                if (se->faces.p[k].rule == r) {
                    if (se->fonts)
                        fontset_remove(se->fonts, se->faces.p[k].id);
                    vec_remove(&se->faces, k);
                    if (k < se->face_reqs.n)
                        vec_remove(&se->face_reqs, k);
                }
            faces_changed(se);
            sheet_unref(s);
            return;
        }
}

/**
 * Return the rule of face `i` as listed by style_font_faces(), or NULL.
 * @param se (StyleEngine*)
 * @param i (int)
 * @return (Rule*)
 */
Rule* style_face_rule(StyleEngine* se, int i) {
    return i >= 0 && (size_t)i < se->faces.n ? se->faces.p[i].rule : NULL;
}

/**
 * Free the faces and registered properties of an engine and remove its fonts.
 * @param se (StyleEngine*)
 * @return (void)
 */
void engine_rules_free(StyleEngine* se) {
    for (size_t i = 0; i < se->js_faces.n; i++)
        sheet_unref(se->js_faces.p[i].sheet);
    vec_free(&se->js_faces);
    for (size_t i = 0; i < se->faces.n; i++)
        if (se->fonts)
            fontset_remove(se->fonts, se->faces.p[i].id);
    vec_free(&se->faces);
    vec_free(&se->face_reqs);
    arena_free(&se->face_arena);
    vec_free(&se->regs);
    vec_free(&se->js_regs);
    free(se->regmap);
    arena_free(&se->reg_arena);
    arena_free(&se->js_arena);
}
