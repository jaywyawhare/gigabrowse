#include "selector_impl.h"

typedef enum {
    R_SELF,
    R_CHILD,
    R_DESC,
    R_NEXT,
    R_NEXTDESC,
    R_SIB,
    R_SIBDESC,
    R_ALLSIB,
    R_ALLSIBDESC,
    R_COUNT
} Reach;

typedef enum { ON_TREE, ON_HOST, ON_SLOTTED, ON_PART } On;

typedef enum { HAS_NO, HAS_UP, HAS_SIB, HAS_UPSIB, HAS_ALL } HasMode;

enum { F_SLOTTED = 1, F_PART = 2, F_INHERIT = 4, F_ALWAYS = 8 };

typedef struct Ent {
    u8 on, has, reach, flags;
    SelKey via;
    SelKey subj;
    SelKey arg;
    const Element* last;
    u64 round;
} Ent;

typedef VEC(Ent) EntVec;

typedef enum { FK_CLASS, FK_ID, FK_ATTR, FK_STATE } FeatKind;

typedef struct Feat {
    u8 kind;
    u32 name;
    EntVec v;
} Feat;

typedef struct Walked {
    const Node *parent, *at;
    u64 round;
} Walked;

struct SelFeatures {
    VEC(Feat) feats;
    u32* index;
    u32 cap;
    EntVec empty, next1, nexts, prev1, prevs, hooks, dir, slotting, has_struct;
    u8 from_above;
    bool has_part, has_slotted;
    bool everything;
    int budget;
    Walked walked_next, walked_prev;
};

enum { MAX_ENTS = 48, MAX_HAS_ENTS = 1024 };

/**
 * Hash a feature, its kind and name, for the feature index.
 * @param kind (u8)
 * @param name (u32)
 * @return (u32)
 */
static u32 feat_hash(u8 kind, u32 name) {
    u32 h = (name * 8 + kind) * 0x9E3779B1u;
    return h ^ h >> 15;
}

/**
 * Find a feature by kind and name; NULL when no selector mentions it.
 * @param f (const SelFeatures*)
 * @param kind (u8)
 * @param name (u32)
 * @return (Feat*)
 */
static Feat* feat_find(const SelFeatures* f, u8 kind, u32 name) {
    if (!f->cap)
        return NULL;
    for (u32 i = feat_hash(kind, name) & (f->cap - 1); f->index[i]; i = (i + 1) & (f->cap - 1)) {
        Feat* x = &f->feats.p[f->index[i] - 1];
        if (x->kind == kind && x->name == name)
            return x;
    }
    return NULL;
}

/**
 * Return the entries of a feature, adding it when it is new.
 * @param f (SelFeatures*)
 * @param kind (u8)
 * @param name (u32)
 * @return (EntVec*)
 */
static EntVec* feat_get(SelFeatures* f, u8 kind, u32 name) {
    Feat* x = feat_find(f, kind, name);
    if (x)
        return &x->v;
    if ((f->feats.n + 1) * 2 > f->cap) {
        f->cap = f->cap ? f->cap * 2 : 64;
        free(f->index);
        f->index = xcalloc(f->cap, sizeof(u32));
        for (size_t i = 0; i < f->feats.n; i++) {
            u32 h = feat_hash(f->feats.p[i].kind, f->feats.p[i].name) & (f->cap - 1);
            while (f->index[h])
                h = (h + 1) & (f->cap - 1);
            f->index[h] = (u32)i + 1;
        }
    }
    vec_push(&f->feats, (Feat){.kind = kind, .name = name});
    u32 h = feat_hash(kind, name) & (f->cap - 1);
    while (f->index[h])
        h = (h + 1) & (f->cap - 1);
    f->index[h] = (u32)f->feats.n;
    return &vec_last(&f->feats).v;
}

/**
 * Report whether two selector keys are equal.
 * @param a (SelKey)
 * @param b (SelKey)
 * @return (bool)
 */
static bool key_eq(SelKey a, SelKey b) { return a.kind == b.kind && a.atom == b.atom; }

/**
 * Report whether entry `a` already marks everything that `b` would.
 * @param a (const Ent*)
 * @param b (const Ent*)
 * @return (bool)
 */
static bool covers(const Ent* a, const Ent* b) {
    return a->on == b->on && a->has == b->has && a->reach == b->reach &&
           (a->flags & b->flags) == b->flags &&
           ((a->flags ^ b->flags) & (F_SLOTTED | F_PART)) == 0 &&
           (!a->via.kind || key_eq(a->via, b->via)) &&
           (!a->subj.kind || key_eq(a->subj, b->subj)) && (!a->arg.kind || key_eq(a->arg, b->arg));
}

/**
 * Add an entry unless one covers it; beyond `max` entries its filters are dropped.
 * @param v (EntVec*)
 * @param e (Ent)
 * @param max (u32)
 * @return (void)
 */
static void ent_add(EntVec* v, Ent e, u32 max) {
    if (v->n >= max)
        e.via = e.subj = e.arg = (SelKey){0};
    for (size_t i = 0; i < v->n; i++)
        if (covers(&v->p[i], &e))
            return;
    if (!v->cap)
        v->p = xreallocarray(NULL, v->cap = 1, sizeof *v->p);
    vec_push(v, e);
}

typedef enum { VIA_IS, VIA_NTH, VIA_HAS, VIA_HOST, VIA_HOST_CTX, VIA_SLOT_ARG } Via;

typedef struct Frame {
    const SelComplex* c;
    int k;
    Via via;
    const struct Frame* up;
} Frame;

/**
 * Extend a reach by one more combinator on the way to the subject.
 * @param r (Reach)
 * @param comb (u8)
 * @return (Reach)
 */
static Reach go(Reach r, u8 comb) {
    if (comb == COMB_DESC || comb == COMB_CHILD)
        return r == R_SELF     ? (comb == COMB_CHILD ? R_CHILD : R_DESC)
               : r == R_CHILD  ? R_DESC
               : r == R_NEXT   ? R_NEXTDESC
               : r == R_SIB    ? R_SIBDESC
               : r == R_ALLSIB ? R_ALLSIBDESC
                               : r;
    if (comb == COMB_ADJ || comb == COMB_SIB)
        return r == R_SELF && comb == COMB_ADJ ? R_NEXT : r == R_SELF || r == R_NEXT ? R_SIB : r;
    return r;
}

static bool compound_has_tree_pseudo(const SelCompound* cp);

/**
 * Does inserting an element matter to this argument even if nothing inside the inserted subtree can
 * match its subject?
 * @param c (const SelComplex*)
 * @return (bool)
 */
static bool order_sensitive(const SelComplex* c) {
    for (int i = 0; i < c->ncomp; i++)
        if (c->comp[i].comb == COMB_ADJ || c->comp[i].comb == COMB_SIB ||
            compound_has_tree_pseudo(&c->comp[i]))
            return true;
    return false;
}

/**
 * Report whether a compound depends on siblings, children or controls around the element.
 * @param cp (const SelCompound*)
 * @return (bool)
 */
static bool compound_has_tree_pseudo(const SelCompound* cp) {
    for (int i = 0; i < cp->n; i++) {
        const SelSimple* s = &cp->s[i];
        if (s->type == SS_NEST)
            return true;
        if (s->type != SS_PSEUDO)
            continue;
        if (s->pc == PC_EMPTY || (s->pc >= PC_FIRST_CHILD && s->pc <= PC_NTH_LAST_OF_TYPE) ||
            s->pc == PC_DIR || (s->pc >= PC_DEFAULT && s->pc <= PC_INVALID))
            return true;
        for (int j = 0; j < s->list.n; j++)
            if (s->list.v[j].ncomp > 1 || order_sensitive(&s->list.v[j]))
                return true;
    }
    return false;
}

/**
 * Can part of the argument lie above the anchor, as in :has(:is(.above .below))?
 * @param c (const SelComplex*)
 * @return (bool)
 */
static bool escapes_anchor(const SelComplex* c) {
    for (int i = 0; i < c->ncomp; i++)
        for (int j = 0; j < c->comp[i].n; j++) {
            const SelSimple* s = &c->comp[i].s[j];
            if (s->type == SS_NEST)
                return true;
            for (int k = 0; k < s->list.n; k++)
                if (s->list.v[k].ncomp > 1 || escapes_anchor(&s->list.v[k]))
                    return true;
        }
    return false;
}

/**
 * Turns "X is compound fr->k, at reach r from it" into entries.
 * @param f (SelFeatures*)
 * @param v (EntVec*)
 * @param fr (const Frame*)
 * @param r (Reach)
 * @param flags (u8)
 * @param via (SelKey)
 * @return (void)
 */
static void emit(SelFeatures* f, EntVec* v, const Frame* fr, Reach r, u8 flags, SelKey via) {
    Ent e = {.on = ON_TREE, .has = HAS_NO, .flags = flags, .via = via};
    if (--f->budget < 0) {
        f->everything = true;
        return;
    }
    for (;; fr = fr->up) {
        const SelComplex* c = fr->c;
        int stop            = fr->via == VIA_HAS && fr->up ? c->ncomp - 1 : 0;
        if (fr->via == VIA_HAS && fr->up) {
            u8 mode = HAS_NO;
            bool up = false, sib = false;
            for (int i = fr->k; i < stop; i++) {
                u8 cb = c->comp[i].comb;
                if (cb == COMB_DESC || cb == COMB_CHILD)
                    up = true;
                else
                    sib = true;
            }

            const bool below = stop && (c->comp[stop - 1].comb == COMB_DESC ||
                                        c->comp[stop - 1].comb == COMB_CHILD);
            mode             = r != R_SELF || e.has ? HAS_ALL
                               : below              ? HAS_UP
                               : up && sib          ? HAS_UPSIB
                                                    : HAS_SIB;
            e.arg            = c->nkeys == 1 ? c->keys[0] : (SelKey){0};
            if (order_sensitive(c))
                e.flags |= F_ALWAYS;
            if (e.flags & F_INHERIT ||
                (v == &f->has_struct && e.flags & F_ALWAYS && escapes_anchor(c)))
                mode = HAS_ALL;
            e.has = mode;
            r     = R_SELF;
            e.via = sel_best_key(&fr->up->c->comp[fr->up->k]);
            continue;
        }
        for (int i = fr->k - 1; i >= 0; i--) {
            u8 cb = c->comp[i].comb;
            r     = go(r, cb);
            if (cb == COMB_SLOTTED)
                e.flags |= F_SLOTTED;
            if (cb == COMB_PART)
                e.flags |= F_PART;
        }
        if (!fr->up) {
            const SelCompound* cp = &c->comp[0];
            e.reach               = (u8)r;
            if (cp->comb == COMB_SLOTTED && fr->k == 0)
                e.on = ON_SLOTTED;
            if (cp->comb == COMB_PART && fr->k == 0)
                e.on = ON_PART;
            for (int i = 0; i < c->nkeys; i++) {
                e.subj = c->keys[i];
                if (e.subj.kind == SEL_KEY_SLOTTED) {
                    const SelList* l = &cp->s[0].list;
                    e.subj           = l->n == 1 ? sel_best_key(&l->v[0].comp[0]) : (SelKey){0};
                } else if (e.subj.kind >= SEL_KEY_HOST)
                    e.subj = (SelKey){0};
                ent_add(v, e, v == &f->has_struct ? MAX_HAS_ENTS : MAX_ENTS);
            }
            return;
        }
        if (fr->via == VIA_NTH)
            r = r == R_SELF || r == R_NEXT || r == R_SIB ? R_ALLSIB
                : r == R_NEXTDESC || r == R_SIBDESC      ? R_ALLSIBDESC
                                                         : r;
        if (fr->via == VIA_HOST || fr->via == VIA_HOST_CTX) {
            bool position = v == &f->next1 || v == &f->nexts || v == &f->prev1 || v == &f->prevs;
            if (position || r > R_DESC || e.has > (fr->via == VIA_HOST ? HAS_UP : HAS_NO))
                f->from_above = 2;
            else if (r != R_SELF && !f->from_above)
                f->from_above = 1;
            e.on = ON_HOST;
            r    = R_SELF;
        }
    }
}

/**
 * Record that a compound depends on a feature.
 * @param f (SelFeatures*)
 * @param kind (u8)
 * @param name (u32)
 * @param fr (const Frame*)
 * @param r (Reach)
 * @param flags (u8)
 * @return (void)
 */
static void add_name(SelFeatures* f, u8 kind, u32 name, const Frame* fr, Reach r, u8 flags) {
    emit(f, feat_get(f, kind, name), fr, r, flags, (SelKey){0});
}

/**
 * Record that a compound depends on an attribute of the element itself.
 * @param f (SelFeatures*)
 * @param a (Atom)
 * @param fr (const Frame*)
 * @return (void)
 */
static void add_attr(SelFeatures* f, Atom a, const Frame* fr) {
    add_name(f, FK_ATTR, a, fr, R_SELF, 0);
}

/**
 * Record that a compound depends on an attribute of the element or of an ancestor.
 * @param f (SelFeatures*)
 * @param a (Atom)
 * @param fr (const Frame*)
 * @param flags (u8)
 * @return (void)
 */
static void add_inherited(SelFeatures* f, Atom a, const Frame* fr, u8 flags) {
    add_name(f, FK_ATTR, a, fr, R_SELF, flags);
    add_name(f, FK_ATTR, a, fr, R_DESC, flags);
}

/**
 * Record that a compound depends on bits of the state of an element.
 * @param f (SelFeatures*)
 * @param bits (u32) any number of them
 * @param fr (const Frame*)
 * @return (void)
 */
static void add_state(SelFeatures* f, u32 bits, const Frame* fr) {
    for (; bits; bits &= bits - 1)
        add_name(f, FK_STATE, bits & -bits, fr, R_SELF, 0);
}

static void collect_list(SelFeatures* f, const SelList* l, const Selector* nest, Via via,
                         const Frame* up);

/**
 * Record what a pseudo-class depends on, its arguments included.
 * @param f (SelFeatures*)
 * @param s (const SelSimple*)
 * @param nest (const Selector*)
 * @param fr (const Frame*)
 * @return (void)
 */
static void collect_pseudo(SelFeatures* f, const SelSimple* s, const Selector* nest,
                           const Frame* fr) {
    static Atom lang_;
    if (!lang_)
        lang_ = ATOM("lang");
    SelKey own = sel_best_key(&fr->c->comp[fr->k]);
#define POS(vec) emit(f, &f->vec, fr, R_SELF, 0, own.kind ? own : (SelKey){SEL_KEY_UNIVERSAL, 1})
    switch ((PseudoClass)s->pc) {
    case PC_EMPTY:
        emit(f, &f->empty, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_FIRST_CHILD:
        POS(next1);
        break;
    case PC_LAST_CHILD:
        POS(prev1);
        break;
    case PC_ONLY_CHILD:
        POS(next1);
        POS(prev1);
        break;
    case PC_FIRST_OF_TYPE:
    case PC_NTH_OF_TYPE:
        POS(nexts);
        break;
    case PC_LAST_OF_TYPE:
    case PC_NTH_LAST_OF_TYPE:
        POS(prevs);
        break;
    case PC_ONLY_OF_TYPE:
        POS(nexts);
        POS(prevs);
        break;
    case PC_NTH_CHILD:
        POS(nexts);
        collect_list(f, &s->list, nest, VIA_NTH, fr);
        break;
    case PC_NTH_LAST_CHILD:
        POS(prevs);
        collect_list(f, &s->list, nest, VIA_NTH, fr);
        break;
    case PC_IS:
    case PC_WHERE:
    case PC_NOT:
        collect_list(f, &s->list, nest, VIA_IS, fr);
        break;
    case PC_HAS:
        collect_list(f, &s->list, nest, VIA_HAS, fr);
        for (int i = 0; i < s->list.n; i++)
            if (s->list.v[i].ncomp)
                emit(f, &f->has_struct, &(Frame){&s->list.v[i], 0, VIA_HAS, fr}, R_SELF, 0,
                     (SelKey){0});
        break;
    case PC_HOST_CONTEXT:
        f->from_above = MAX(f->from_above, 1);
        collect_list(f, &s->list, nest, VIA_HOST_CTX, fr);
        break;
    case PC_HOST_FN:
        collect_list(f, &s->list, nest, VIA_HOST, fr);
        break;
    case PC_HAS_SLOTTED:
    case PC_HAS_SLOTTED_FN:
        emit(f, &f->slotting, fr, R_SELF, 0, own);
        break;
    case PC_LANG:
        f->from_above = MAX(f->from_above, 1);
        add_inherited(f, lang_, fr, F_INHERIT);
        break;
    case PC_DIR:
        f->from_above = 2;
        add_inherited(f, A_dir, fr, F_INHERIT);
        add_name(f, FK_ATTR, A_type, fr, R_SELF, 0);
        add_name(f, FK_ATTR, A_value, fr, R_SELF, 0);
        emit(f, &f->dir, fr, R_SELF, F_INHERIT, (SelKey){0});
        emit(f, &f->dir, fr, R_DESC, F_INHERIT, (SelKey){0});
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_LINK:
    case PC_VISITED:
        add_state(f, EL_VISITED, fr);
        add_attr(f, A_href, fr);
        break;
    case PC_ANY_LINK:
        add_attr(f, A_href, fr);
        break;
    case PC_OPEN:
        add_state(f, EL_OPEN, fr);
        add_attr(f, A_open, fr);
        break;
    case PC_ENABLED:
    case PC_DISABLED:
        add_inherited(f, A_disabled, fr, 0);
        break;
    case PC_READ_ONLY:
    case PC_READ_WRITE:
        add_inherited(f, A_disabled, fr, 0);
        add_inherited(f, A_contenteditable, fr, 0);
        add_attr(f, A_readonly, fr);
        add_attr(f, A_type, fr);
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_REQUIRED:
    case PC_OPTIONAL:
        add_attr(f, A_required, fr);
        add_attr(f, A_type, fr);
        break;
    case PC_IN_RANGE:
    case PC_OUT_OF_RANGE:
    case PC_VALID:
    case PC_INVALID:
    case PC_USER_VALID:
    case PC_USER_INVALID:
        add_inherited(f, A_disabled, fr, 0);
        add_state(f, EL_USER_INVALID, fr);
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_CHECKED:
        add_state(f, EL_CHECKED, fr);
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_INDETERMINATE:
        add_state(f, EL_INDETERMINATE, fr);
        add_state(f, EL_CHECKED, fr);
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_PLACEHOLDER_SHOWN:
        add_state(f, EL_PLACEHOLDER, fr);
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_DEFAULT:
    case PC_DEFINED:
    case PC_STATE:
    case PC_PLAYING:
    case PC_PAUSED:
    case PC_SEEKING:
    case PC_BUFFERING:
    case PC_STALLED:
    case PC_MUTED:
    case PC_VOLUME_LOCKED:
        emit(f, &f->hooks, fr, R_SELF, 0, (SelKey){0});
        break;
    case PC_ROOT:
    case PC_SCOPE:
    case PC_HOST:
    case PC_HEADING:
    case PC_HEADING_FN:
        break;
    default:
        add_state(f, sel_state_bits(s->pc), fr);
        break;
    }
#undef POS
}

/**
 * Record what every compound of a complex selector depends on.
 * @param f (SelFeatures*)
 * @param c (const SelComplex*)
 * @param nest (const Selector*)
 * @param via (Via)
 * @param up (const Frame*)
 * @return (void)
 */
static void collect_complex(SelFeatures* f, const SelComplex* c, const Selector* nest, Via via,
                            const Frame* up) {
    if (c->pseudo_state && (c->pseudo == SPE_SLIDER_TRACK || c->pseudo == SPE_SLIDER_THUMB)) {
        const Frame subject = {c, 0, via, up};
        add_state(f, EL_HOVER, &subject);
        add_state(f, EL_ACTIVE, &subject);
    }
    for (int k = 0; k < c->ncomp && !f->everything; k++) {
        const SelCompound* cp = &c->comp[k];
        Frame fr              = {c, k, via, up};
        for (int i = 0; i < cp->n; i++) {
            const SelSimple* s = &cp->s[i];
            switch (s->type) {
            case SS_ID:
                add_name(f, FK_ID, s->low, &fr, R_SELF, 0);
                break;
            case SS_CLASS:
                add_name(f, FK_CLASS, s->low, &fr, R_SELF, 0);
                break;
            case SS_ATTR:
                add_name(f, FK_ATTR, s->low, &fr, R_SELF, 0);
                break;
            case SS_NEST:
                if (nest && --f->budget < 0)
                    f->everything = true;
                else if (nest)
                    collect_list(f, &nest->l, nest->parent, VIA_IS, &fr);
                break;
            case SS_SLOTTED:
                f->has_slotted = true;
                collect_list(f, &s->list, nest, VIA_SLOT_ARG, &fr);
                break;
            case SS_PART:
                f->has_part = true;
                break;
            case SS_PSEUDO:
                collect_pseudo(f, s, nest, &fr);
                break;
            default:
                break;
            }
        }
        if (cp->comb == COMB_ADJ || cp->comb == COMB_SIB) {
            SelKey own = sel_best_key(cp);
            emit(f, cp->comb == COMB_ADJ ? &f->next1 : &f->nexts, &fr, R_SELF, 0,
                 own.kind ? own : (SelKey){SEL_KEY_UNIVERSAL, 1});
        }
    }
}

/**
 * Record what the selectors of a nested list depend on; `via` tells how it is nested.
 * @param f (SelFeatures*)
 * @param l (const SelList*)
 * @param nest (const Selector*)
 * @param via (Via)
 * @param up (const Frame*)
 * @return (void)
 */
static void collect_list(SelFeatures* f, const SelList* l, const Selector* nest, Via via,
                         const Frame* up) {
    for (int i = 0; i < l->n && !f->everything; i++)
        if (l->v[i].ncomp)
            collect_complex(f, &l->v[i], nest, via, up);
}

/**
 * Make an empty feature set; free it with sel_features_free().
 * @return (SelFeatures*)
 */
SelFeatures* sel_features_new(void) { return xcalloc(1, sizeof(SelFeatures)); }

/**
 * Free a feature set; NULL is allowed.
 * @param f (SelFeatures*)
 * @return (void)
 */
void sel_features_free(SelFeatures* f) {
    if (!f)
        return;
    for (size_t i = 0; i < f->feats.n; i++)
        vec_free(&f->feats.p[i].v);
    vec_free(&f->feats);
    free(f->index);
    EntVec* all[] = {&f->empty, &f->next1, &f->nexts,    &f->prev1,     &f->prevs,
                     &f->hooks, &f->dir,   &f->slotting, &f->has_struct};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        vec_free(all[i]);
    free(f);
}

/**
 * Record everything a rule's selectors depend on.
 * @param f (SelFeatures*)
 * @param s (const Selector*)
 * @return (void)
 */
void sel_features_add(SelFeatures* f, const Selector* s) {
    for (int i = 0; i < s->l.n; i++) {
        if (!s->l.v[i].ncomp || s->l.v[i].pseudo == SPE_WEBKIT_UNKNOWN)
            continue;
        f->budget = 20000;
        collect_complex(f, &s->l.v[i], s->parent, VIA_IS, NULL);
    }
}

/**
 * Report whether selectors of a shadow tree depend on nodes above its host.
 * @param f (const SelFeatures*)
 * @return (bool)
 */
bool sel_features_from_above(const SelFeatures* f) { return f->from_above || f->everything; }

/**
 * Report whether a scope's selectors can depend on `x`, a node above its host.
 * @param iv (const SelInval*)
 * @param x (Node*)
 * @return (bool)
 */
bool sel_inval_sees(const SelInval* iv, Node* x) {
    if (!iv->host || !sel_features_from_above(iv->f))
        return false;
    if (iv->f->from_above == 2 || iv->f->everything)
        return true;
    for (Node* n = &iv->host->n; n; n = n->parent ? n->parent : (Node*)sel_shadow_host(n))
        if (n == x)
            return true;
    return false;
}

/**
 * Return the first child element, or NULL.
 * @param p (const Node*)
 * @return (Element*)
 */
static Element* first_el(const Node* p) {
    Node* n = p->first;
    while (n && n->type != NODE_ELEMENT)
        n = n->next;
    return (Element*)n;
}

/**
 * Mark all elements with a part attribute in a shadow tree and those nested in it.
 * @param iv (const SelInval*)
 * @param shadow (Node*)
 * @return (void)
 */
static void mark_parts(const SelInval* iv, Node* shadow) {
    for (Node* n = shadow->first; n; n = node_next(n, shadow)) {
        if (n->type != NODE_ELEMENT)
            continue;
        if (el_has((Element*)n, A_part))
            iv->mark(iv->ud, (Element*)n);
        if (((Element*)n)->shadow)
            mark_parts(iv, ((Element*)n)->shadow);
    }
}

/**
 * Mark the children of a host that hit a key, following slots passed on to inner hosts.
 * @param iv (const SelInval*)
 * @param host (Element*)
 * @param k (SelKey)
 * @param depth (int)
 * @return (void)
 */
static void mark_slotted_in(const SelInval* iv, Element* host, SelKey k, int depth) {
    for (Element* c = first_el(&host->n); c; c = next_el(c)) {
        if (sel_key_hit(k, c))
            iv->mark(iv->ud, c);
        Element* outer =
            el_is(&c->n, T_slot) && depth < 64 ? sel_shadow_host(node_root(&c->n)) : NULL;
        if (outer)
            mark_slotted_in(iv, outer, k, depth + 1);
    }
}

/**
 * Mark an element, or its slotted nodes or parts when the entry's subject is one of those.
 * @param iv (const SelInval*)
 * @param e (const Ent*)
 * @param x (Element*)
 * @param exact (bool)
 * @return (void)
 */
static void reach_one(const SelInval* iv, const Ent* e, Element* x, bool exact) {
    if (e->flags & F_SLOTTED) {
        if (iv->host && (el_is(&x->n, T_slot) || x == iv->host))
            mark_slotted_in(iv, iv->host, e->subj, 0);
    } else if (e->flags & F_PART) {
        if (x->shadow)
            mark_parts(iv, x->shadow);
    } else if (exact || sel_key_hit(e->subj, x))
        iv->mark(iv->ud, x);
}

/**
 * Apply an entry to all descendants of a node that hit its subject key.
 * @param iv (const SelInval*)
 * @param e (const Ent*)
 * @param top (Node*)
 * @return (void)
 */
static void reach_tree(const SelInval* iv, const Ent* e, Node* top) {
    for (Node* n = top->first; n; n = node_next(n, top))
        if (n->type == NODE_ELEMENT)
            reach_one(iv, e, (Element*)n, false);
}

/**
 * Apply an entry to an element's descendants; those of the scope's host are its shadow tree.
 * @param iv (const SelInval*)
 * @param e (const Ent*)
 * @param x (Element*)
 * @return (void)
 */
static void reach_desc(const SelInval* iv, const Ent* e, Element* x) {
    if (x == iv->host) {
        if (x->shadow)
            reach_tree(iv, e, x->shadow);
    } else
        reach_tree(iv, e, &x->n);
}

/**
 * Does applying it to one sibling say nothing about the others? The rest is applied once, from the
 * earliest sibling hit.
 * @param e (const Ent*)
 * @return (bool)
 */
static bool local_reach(const Ent* e) { return e->reach <= R_NEXTDESC; }

/**
 * x plays the part of the compound that the entry starts from.
 * @param iv (const SelInval*)
 * @param e (const Ent*)
 * @param x (Element*)
 * @return (void)
 */
static void apply_reach(const SelInval* iv, const Ent* e, Element* x) {
    switch ((Reach)e->reach) {
    case R_SELF:
        reach_one(iv, e, x, true);
        break;
    case R_CHILD: {
        const Node* p = x == iv->host ? x->shadow : &x->n;
        for (Element* c = p ? first_el(p) : NULL; c; c = next_el(c))
            reach_one(iv, e, c, false);
        break;
    }
    case R_DESC:
        reach_desc(iv, e, x);
        break;
    case R_NEXT: {
        Element* s = next_el(x);
        if (s)
            reach_one(iv, e, s, false);
        break;
    }
    case R_NEXTDESC: {
        Element* s = next_el(x);
        if (s)
            reach_tree(iv, e, &s->n);
        break;
    }
    case R_SIB:
        for (Element* s = next_el(x); s; s = next_el(s))
            reach_one(iv, e, s, false);
        break;
    case R_SIBDESC:
        for (Element* s = next_el(x); s; s = next_el(s))
            reach_tree(iv, e, &s->n);
        break;
    case R_ALLSIB:
        if (x->n.parent) {
            for (Element* s = first_el(x->n.parent); s; s = next_el(s))
                reach_one(iv, e, s, s == x);
        } else
            reach_one(iv, e, x, true);
        break;
    case R_ALLSIBDESC:
        if (x->n.parent)
            for (Element* s = first_el(x->n.parent); s; s = next_el(s))
                reach_tree(iv, e, &s->n);
        else
            reach_tree(iv, e, &x->n);
        break;
    case R_COUNT:
        break;
    }
}

/**
 * Report whether an element may be the anchor of the :has() an entry comes from.
 * @param iv (const SelInval*)
 * @param e (const Ent*)
 * @param a (Element*)
 * @return (bool)
 */
static bool anchor_ok(const SelInval* iv, const Ent* e, Element* a) {
    if (e->on == ON_HOST)
        return a == iv->host;
    return a == iv->host || (a->n.has_tested && sel_key_hit(e->via, a));
}

/**
 * Anchors above (and beside) a position given by its parent and previous sibling.
 * @param iv (const SelInval*)
 * @param e (const Ent*)
 * @param parent (Node*)
 * @param prev (Node*)
 * @param all_root (Node*)
 * @return (void)
 */
static void apply_has(const SelInval* iv, const Ent* e, Node* parent, Node* prev, Node* all_root) {
    Element* top = NULL;
    if (e->has == HAS_ALL) {
        Element* h = sel_shadow_host(all_root);
        if (e->reach != R_SELF && e->on != ON_HOST) {
            if (is_el(all_root))
                reach_one(iv, e, (Element*)all_root, false);
            reach_tree(iv, e, all_root);
        } else
            for (Node* n = all_root; n; n = node_next(n, all_root))
                if (is_el(n) && anchor_ok(iv, e, (Element*)n))
                    apply_reach(iv, e, (Element*)n);
        if (h && h == iv->host)
            apply_reach(iv, e, h);
        return;
    }
    for (Node *p = parent, *s = prev;; s = p->prev, p = p->parent) {
        Element* far = NULL;
        if (e->has != HAS_UP)
            for (; s; s = s->prev) {
                if (!is_el(s) || !anchor_ok(iv, e, (Element*)s))
                    continue;
                if (local_reach(e))
                    apply_reach(iv, e, (Element*)s);
                else
                    far = (Element*)s;
            }
        if (far)
            apply_reach(iv, e, far);
        if (e->has == HAS_SIB || !p)
            break;
        Element* a = p->type == NODE_ELEMENT          ? (Element*)p
                     : sel_shadow_host(p) == iv->host ? iv->host
                                                      : NULL;
        if (!a)
            break;
        if (anchor_ok(iv, e, a)) {
            if (e->reach == R_DESC)
                top = a;
            else
                apply_reach(iv, e, a);
        }
        if (p->type != NODE_ELEMENT)
            break;
    }
    if (!top)
        return;

    if (iv->round && e->round == iv->round && e->last == top)
        return;
    apply_reach(iv, e, top);
    if (!(e->flags & (F_SLOTTED | F_PART))) {
        Ent* m   = (Ent*)(uintptr_t)e;
        m->last  = top;
        m->round = iv->round;
    }
}

typedef enum { REL_TREE, REL_HOST, REL_LIGHT, REL_INNER, REL_ABOVE } Rel;

/**
 * Tell where a changed node is relative to the scope whose selectors are considered.
 * @param iv (const SelInval*)
 * @param x (Node*)
 * @return (Rel)
 */
static Rel relation(const SelInval* iv, Node* x) {
    Node *root = node_root(x), *scope = iv->host ? iv->host->shadow : NULL;
    if (x == (Node*)iv->host)
        return REL_HOST;
    if (iv->host ? root == scope : !root->is_shadow_root)
        return REL_TREE;
    if (iv->host) {
        for (Node* p = x; p; p = p->parent)
            if (p == &iv->host->n)
                return REL_LIGHT;
        for (Element* s = slot_assigned(x); s; s = slot_assigned(&s->n))
            if (node_root(&s->n) == scope)
                return REL_LIGHT;
    }
    for (Element* h = sel_shadow_host(root); h; h = sel_shadow_host(root)) {
        root = node_root(&h->n);
        if (iv->host ? root == scope : !root->is_shadow_root)
            return REL_INNER;
    }
    return REL_ABOVE;
}

/**
 * Mark every element that the rules of a scope can match.
 * @param iv (const SelInval*)
 * @param x (Node*)
 * @return (void)
 */
static void restyle_scope(const SelInval* iv, Node* x) {
    Node* root = iv->host ? iv->host->shadow : node_root(x);
    while (!iv->host && root->is_shadow_root)
        root = node_root(&sel_shadow_host(root)->n);
    for (Node* n = root; n; n = node_next(n, root))
        if (is_el(n)) {
            iv->mark(iv->ud, (Element*)n);
            if (((Element*)n)->shadow)
                mark_parts(iv, ((Element*)n)->shadow);
        }
    if (iv->host) {
        iv->mark(iv->ud, iv->host);
        mark_slotted_in(iv, iv->host, (SelKey){0}, 0);
    }
}

/**
 * Mark the elements that the entries of a changed feature of `x` can affect.
 * @param iv (const SelInval*)
 * @param v (const EntVec*)
 * @param x (Element*)
 * @param rel (Rel)
 * @return (void)
 */
static void apply(const SelInval* iv, const EntVec* v, Element* x, Rel rel) {
    VEC(SelKey) below = {0};
    for (size_t i = 0; i < v->n; i++) {
        const Ent* e = &v->p[i];
        bool ok      = false;
        switch (rel) {
        case REL_TREE:
            ok = e->on == ON_TREE || e->on == ON_PART || (e->on == ON_HOST && iv->f->from_above);
            break;
        case REL_HOST:
            ok = e->on == ON_HOST;
            break;
        case REL_LIGHT:
            ok = e->on == ON_SLOTTED || (e->on == ON_HOST && (e->has || iv->f->from_above));
            break;
        case REL_INNER:
            ok = e->on == ON_PART;
            break;
        case REL_ABOVE:
            ok = e->on == ON_HOST || e->flags & F_INHERIT;
            break;
        }
        if (e->flags & F_INHERIT && e->on != ON_HOST && !e->has &&
            (e->on == ON_PART || (iv->host && (rel == REL_HOST || rel == REL_ABOVE)))) {
            Ent all   = *e;
            all.reach = R_DESC;
            if (e->on == ON_PART)
                all.flags |= F_PART;
            if (e->on == ON_SLOTTED)
                mark_slotted_in(iv, iv->host, e->subj, 0);
            else if (e->on == ON_TREE) {
                apply_reach(iv, &all, iv->host);
                reach_one(iv, e, iv->host, true);
            } else {
                reach_one(iv, e, x, true);
                reach_one(iv, &all, x, true);
                apply_reach(iv, &all, x);
            }
            continue;
        }
        if (e->flags & F_INHERIT && e->has && iv->host && (rel == REL_HOST || rel == REL_ABOVE)) {
            Ent any = *e;
            any.on  = ON_TREE;
            apply_has(iv, &any, NULL, NULL, iv->host->shadow);
            if (e->on == ON_SLOTTED)
                mark_slotted_in(iv, iv->host, e->subj, 0);
            continue;
        }
        if (!ok)
            continue;
        if (e->on == ON_HOST && (!e->has || iv->f->from_above)) {
            if (iv->host)
                apply_reach(iv, e, iv->host);
        } else if (e->has)
            apply_has(iv, e, x->n.parent, x->n.prev, node_root(&x->n));
        else if (e->reach == R_DESC && !(e->flags & (F_SLOTTED | F_PART)))
            vec_push(&below, e->subj);
        else
            apply_reach(iv, e, x);
    }
    if (below.n) {
        Node* top = x == iv->host && x->shadow ? x->shadow : &x->n;
        for (Node* n = top->first; n; n = node_next(n, top))
            for (size_t i = 0; is_el(n) && i < below.n; i++)
                if (sel_key_hit(below.p[i], (Element*)n)) {
                    iv->mark(iv->ud, (Element*)n);
                    break;
                }
    }
    vec_free(&below);
}

/**
 * Report whether a space-separated list contains a word.
 * @param v (Str)
 * @param w (Str)
 * @return (bool)
 */
static bool has_word(Str v, Str w) {
    for (size_t i = 0; i < v.n;) {
        while (i < v.n && ch_ws(v.p[i]))
            i++;
        size_t j = i;
        while (j < v.n && !ch_ws(v.p[j]))
            j++;
        if (j - i == w.n && w.n && memcmp(v.p + i, w.p, w.n) == 0)
            return true;
        i = j;
    }
    return false;
}

/**
 * Apply the entries of the classes that are in `from` but not in `not_in`.
 * @param iv (const SelInval*)
 * @param e (Element*)
 * @param rel (Rel)
 * @param from (Str)
 * @param not_in (Str)
 * @return (void)
 */
static void class_diff(const SelInval* iv, Element* e, Rel rel, Str from, Str not_in) {
    for (size_t i = 0; i < from.n;) {
        while (i < from.n && ch_ws(from.p[i]))
            i++;
        size_t j = i;
        while (j < from.n && !ch_ws(from.p[j]))
            j++;
        Str w   = str_n(from.p + i, j - i);
        Atom a  = w.n && !has_word(not_in, w) ? atom_find(w) : 0;
        Feat* x = a ? feat_find(iv->f, FK_CLASS, sel_lower(a)) : NULL;
        if (x)
            apply(iv, &x->v, e, rel);
        i = j;
    }
}

/**
 * Report whether an attribute affects the form control pseudo-classes.
 * @param a (Atom)
 * @return (bool)
 */
static bool hooks_attr(Atom a) {
    switch (a) {
    case A_type:
    case A_value:
    case A_checked:
    case A_selected:
    case A_required:
    case A_readonly:
    case A_disabled:
    case A_multiple:
    case A_placeholder:
    case A_min:
    case A_max:
    case A_step:
    case A_minlength:
    case A_maxlength:
    case A_name:
    case A_form:
    case A_is:
        return true;
    default:
        return a == ATOM("pattern");
    }
}

/**
 * Directionality of a dir=auto ancestor may have flipped, and with it everything that inherits from
 * it.
 * @param iv (const SelInval*)
 * @param from (Node*)
 * @param rel (Rel)
 * @return (void)
 */
static void dir_auto_changed(const SelInval* iv, Node* from, Rel rel) {
    if (!iv->f->dir.n)
        return;
    for (Node* p = from; p; p = p->parent ? p->parent : (Node*)sel_shadow_host(p)) {
        if (!is_el(p))
            continue;
        Element *s = slot_assigned(p), *e = (Element*)p;
        for (int d = 0; s && d < 64; s = slot_assigned(&s->n), d++)
            if (str_ieq(el_get(s, A_dir), S("auto")))
                apply(iv, &iv->f->dir, s, relation(iv, &s->n));
        if (str_ieq(el_get(e, A_dir), S("auto")) || el_is(p, T_bdi))
            apply(iv, &iv->f->dir, e, p == from ? rel : relation(iv, p));
    }
}

/**
 * What is slotted where changed under iv->host. nodes: also for nodes that were there before the
 * change.
 * @param iv (const SelInval*)
 * @param nodes (bool)
 * @return (void)
 */
static void slotting_changed(const SelInval* iv, bool nodes) {
    if (!iv->host || !iv->host->shadow)
        return;
    if (nodes && iv->f->has_slotted)
        mark_slotted_in(iv, iv->host, (SelKey){0}, 0);
    if (!iv->f->slotting.n)
        return;
    for (Node* n = iv->host->shadow->first; n; n = node_next(n, iv->host->shadow))
        if (el_is(n, T_slot))
            apply(iv, &iv->f->slotting, (Element*)n, REL_TREE);
}

/**
 * Compare an element's type attribute, ignoring case.
 * @param e (const Element*)
 * @param t (const char*)
 * @return (bool)
 */
static bool type_is(const Element* e, const char* t) {
    return str_ieq(el_get(e, A_type), str_c(t));
}

/**
 * Report whether a node is a radio button.
 * @param n (const Node*)
 * @return (bool)
 */
static bool is_radio(const Node* n) {
    return el_is(n, T_input) && type_is((const Element*)n, "radio");
}

/**
 * Report whether a node may be a submit button.
 * @param n (const Node*)
 * @return (bool)
 */
static bool is_submit(const Node* n) {
    return el_is(n, T_button) || (el_is(n, T_input) && (type_is((const Element*)n, "submit") ||
                                                        type_is((const Element*)n, "image")));
}

/**
 * Validity shows on forms and fieldsets; a radio group shares :indeterminate, a form has one
 * :default submit button.
 * @param iv (const SelInval*)
 * @param from (Node*)
 * @param rel (Rel)
 * @param radios (bool)
 * @param submits (bool)
 * @return (void)
 */
static void controls_changed(const SelInval* iv, Node* from, Rel rel, bool radios, bool submits) {
    Node *top = from, *form = NULL;
    for (Node* p = from; p; top = p, p = p->parent) {
        if (el_is(p, T_form) || el_is(p, T_fieldset) || el_is(p, T_select))
            apply(iv, &iv->f->hooks, (Element*)p, rel == REL_LIGHT ? relation(iv, p) : rel);
        if (!form && el_is(p, T_form))
            form = p;
    }
    if (iv->groups && (radios || submits)) {
        *iv->groups = true;
        return;
    }
    if (form)
        top = form;
    else
        submits = false;
    for (Node* n = radios || submits ? top : NULL; n; n = node_next(n, top))
        if ((radios && is_radio(n)) || (submits && is_submit(n)))
            apply(iv, &iv->f->hooks, (Element*)n, rel);
}

/**
 * Mark what depends on a control's form state; `regroup` includes its form and radio group.
 * @param iv (const SelInval*)
 * @param e (Element*)
 * @param regroup (bool)
 * @return (void)
 */
static void hooks_changed(const SelInval* iv, Element* e, bool regroup) {
    Rel rel = relation(iv, &e->n);
    if (!iv->f->hooks.n)
        return;
    apply(iv, &iv->f->hooks, e, rel);
    if (e->ns == NS_HTML && e->n.parent)
        controls_changed(iv, e->n.parent, rel, regroup || is_radio(&e->n), regroup);
}

/**
 * Mark what depends on the state of radio and submit buttons in a subtree.
 * @param iv (const SelInval*)
 * @param root (Node*)
 * @return (void)
 */
void sel_inval_groups(const SelInval* iv, Node* root) {
    if (!iv->f->everything && iv->f->hooks.n)
        for (Node* n = root; n; n = node_next(n, root))
            if (is_radio(n) || is_submit(n))
                apply(iv, &iv->f->hooks, (Element*)n, REL_TREE);
}

/**
 * Mark what may change when the form state of a control has changed.
 * @param iv (const SelInval*)
 * @param e (Element*)
 * @return (void)
 */
void sel_inval_hooks(const SelInval* iv, Element* e) {
    if (iv->f->everything)
        restyle_scope(iv, &e->n);
    else
        hooks_changed(iv, e, false);
}

/**
 * Mark what may change when an attribute has changed; an absent value is empty.
 * @param iv (const SelInval*)
 * @param e (Element*)
 * @param local (Atom)
 * @param old_value (Str)
 * @param new_value (Str)
 * @return (void)
 */
void sel_inval_attr(const SelInval* iv, Element* e, Atom local, Str old_value, Str new_value) {
    const SelFeatures* f = iv->f;
    if (f->everything) {
        restyle_scope(iv, &e->n);
        return;
    }
    Rel rel  = relation(iv, &e->n);
    Atom low = sel_lower(local);
    Feat* x  = feat_find(f, FK_ATTR, low);
    if (x)
        apply(iv, &x->v, e, rel);
    if (low == A_class) {
        class_diff(iv, e, rel, old_value, new_value);
        class_diff(iv, e, rel, new_value, old_value);
    } else if (low == A_id) {
        for (int i = 0; i < 2; i++) {
            Str v  = i ? new_value : old_value;
            Atom a = v.n ? atom_find(v) : 0;
            if (a && (x = feat_find(f, FK_ID, sel_lower(a))))
                apply(iv, &x->v, e, rel);
        }
    }
    if (f->has_part && (rel == REL_INNER || rel == REL_TREE)) {
        if (low == A_part)
            iv->mark(iv->ud, e);
        else if (low == A_exportparts && e->shadow)
            mark_parts(iv, e->shadow);
    }
    if (f->hooks.n && hooks_attr(low))
        hooks_changed(iv, e, low == A_type || low == A_name || low == A_form);
    if (low == A_dir || low == A_type || low == A_value)
        dir_auto_changed(iv, e->n.parent, rel);
    if (low == A_slot && rel == REL_LIGHT) {
        if (f->has_slotted)
            iv->mark(iv->ud, e);
        slotting_changed(iv, el_is(&e->n, T_slot));
    } else if (low == A_name && el_is(&e->n, T_slot) && rel == REL_TREE)
        slotting_changed(iv, true);
}

/**
 * Mark what may change when EL_* state bits of an element have changed.
 * @param iv (const SelInval*)
 * @param e (Element*)
 * @param changed_bits (u32)
 * @return (void)
 */
void sel_inval_state(const SelInval* iv, Element* e, u32 changed_bits) {
    if (iv->f->everything) {
        restyle_scope(iv, &e->n);
        return;
    }
    Rel rel = relation(iv, &e->n);
    for (u32 b = changed_bits; b; b &= b - 1) {
        Feat* x = feat_find(iv->f, FK_STATE, b & -b);
        if (x)
            apply(iv, &x->v, e, rel);
    }
    if (changed_bits & (EL_CHECKED | EL_USER_INVALID) && iv->f->hooks.n)
        sel_inval_hooks(iv, e);
}

/**
 * Report whether a node or a descendant hits a key; keys that cannot tell count as yes.
 * @param n (Node*)
 * @param k (SelKey)
 * @return (bool)
 */
static bool subtree_hits(Node* n, SelKey k) {
    if (!k.kind || k.kind >= SEL_KEY_HOST)
        return true;
    for (Node* c = n; c; c = node_next(c, n))
        if (is_el(c) && sel_key_hit(k, (Element*)c))
            return true;
    return false;
}

/**
 * Siblings whose position or neighbours changed; via filters on the compound that depends on it.
 * @param iv (const SelInval*)
 * @param v (const EntVec*)
 * @param from (Node*)
 * @param until (const Node*) where to stop, NULL for the last one
 * @param forward (bool)
 * @param only_one (bool)
 * @param rel (Rel)
 * @return (void)
 */
static void positions(const SelInval* iv, const EntVec* v, Node* from, const Node* until,
                      bool forward, bool only_one, Rel rel) {
    if (from == until)
        return;
    size_t own = 0;
    while (own < v->n && v->p[own].has)
        own++;
    if (own == v->n)
        return;
    Element** far = xcalloc(v->n, sizeof *far);
    for (Node* s = from; s && s != until; s = forward ? s->next : s->prev) {
        if (!is_el(s))
            continue;
        for (size_t i = 0; i < v->n; i++) {
            const Ent* e = &v->p[i];
            if (e->has || !(e->on == ON_TREE      ? rel == REL_TREE
                            : e->on == ON_SLOTTED ? rel == REL_LIGHT
                                                  : e->on == ON_HOST && iv->f->from_above))
                continue;
            if (e->via.kind && !sel_key_hit(e->via, (Element*)s))
                continue;
            if (e->on == ON_HOST)
                apply_reach(iv, e, iv->host);
            else if (local_reach(e))
                apply_reach(iv, e, (Element*)s);
            else if (!forward || !far[i])
                far[i] = (Element*)s;
        }
        if (only_one)
            break;
    }
    for (size_t i = 0; i < v->n; i++)
        if (far[i])
            apply_reach(iv, &v->p[i], far[i]);
    free(far);
}

/**
 * Apply positions() to all siblings on one side of a change, except for those that an earlier
 * change of the round reached.
 * @param iv (const SelInval*)
 * @param v (const EntVec*)
 * @param done (Walked*)
 * @param parent (const Node*)
 * @param n (const Node*) the node that came or went
 * @param from (Node*) its neighbour on that side
 * @param forward (bool)
 * @param rel (Rel)
 * @return (void)
 */
static void positions_beyond(const SelInval* iv, const EntVec* v, Walked* done, const Node* parent,
                             const Node* n, Node* from, bool forward, Rel rel) {
    if (!v->n)
        return;
    bool known = iv->round && done->round == iv->round && done->parent == parent;
    if (known && done->at == n) {
        bool gone = !from || (forward ? from->prev : from->next) != n;
        known     = gone;
        done->at  = from;
    }
    positions(iv, v, from, known ? done->at : NULL, forward, false, rel);
    *done = (Walked){.parent = parent, .at = from, .round = iv->round};
}

/**
 * Restyle what the :has() entries of the features reach when n is inserted or removed.
 * @param iv (const SelInval*)
 * @param parent (Node*)
 * @param n (Node*)
 * @param prev (Node*)
 * @param rel (Rel)
 * @return (void)
 */
static void has_changed(const SelInval* iv, Node* parent, Node* n, Node* prev, Rel rel) {
    const SelFeatures* f = iv->f;
    for (size_t i = 0; i < f->has_struct.n; i++) {
        const Ent* e = &f->has_struct.p[i];

        bool here = e->on == ON_TREE      ? rel == REL_TREE
                    : e->on == ON_SLOTTED ? rel == REL_LIGHT
                                          : e->on == ON_HOST && (rel == REL_LIGHT || f->from_above);
        if (!here || !(e->flags & F_ALWAYS || subtree_hits(n, e->arg)))
            continue;
        if (e->on == ON_HOST && f->from_above) {
            apply_reach(iv, e, iv->host);
            continue;
        }

        Node* last = e->flags & F_ALWAYS && parent->last != n ? parent->last : prev;
        apply_has(iv, e, parent, last, node_root(parent));
    }
}

/**
 * Restyle form owners and radio groups when form controls enter or leave with n.
 * @param iv (const SelInval*)
 * @param parent (Node*)
 * @param n (Node*)
 * @param rel (Rel)
 * @return (void)
 */
static void moved_controls(const SelInval* iv, Node* parent, Node* n, Rel rel) {
    bool control = false, radio = false, submit = false;
    for (Node* c = n; c; c = node_next(c, n)) {
        control |= el_is(c, T_input) || el_is(c, T_button) || el_is(c, T_select) ||
                   el_is(c, T_textarea) || el_is(c, T_option);
        radio |= is_radio(c);
        submit |= is_submit(c);
    }
    if (control)
        controls_changed(iv, parent, rel, radio, submit);
}

/**
 * Mark what may change when `n` was added or removed between `prev` and `next`.
 * @param iv (const SelInval*)
 * @param parent (Node*)
 * @param n (Node*)
 * @param prev (Node*)
 * @param next (Node*)
 * @return (void)
 */
void sel_inval_children(const SelInval* iv, Node* parent, Node* n, Node* prev, Node* next) {
    const SelFeatures* f = iv->f;
    if (f->everything) {
        restyle_scope(iv, parent);
        return;
    }
    Rel prel = relation(iv, parent), rel = prel == REL_HOST ? REL_LIGHT : prel;
    if (f->empty.n && is_el(parent))
        apply(iv, &f->empty, (Element*)parent, prel);
    if (n->type == NODE_ELEMENT) {
        SelFeatures* memo = (SelFeatures*)(uintptr_t)f;
        positions(iv, &f->next1, next, NULL, true, true, rel);
        positions(iv, &f->prev1, prev, NULL, false, true, rel);
        positions_beyond(iv, &f->nexts, &memo->walked_next, parent, n, next, true, rel);
        positions_beyond(iv, &f->prevs, &memo->walked_prev, parent, n, prev, false, rel);
        has_changed(iv, parent, n, prev, rel);
        if (f->hooks.n)
            moved_controls(iv, parent, n, rel);

        if (el_is(n, T_legend) && el_is(parent, T_fieldset)) {
            Feat* x = feat_find(f, FK_ATTR, A_disabled);
            if (x)
                apply(iv, &x->v, (Element*)parent, prel);
        }
    } else if (f->hooks.n && is_text(n) && el_is(parent, T_textarea))
        sel_inval_hooks(iv, (Element*)parent);
    if (iv->host && (prel == REL_HOST || rel == REL_TREE) && (f->has_slotted || f->slotting.n)) {
        bool slots = el_is(n, T_slot);
        if (rel == REL_TREE)
            for (Node* c = n; c && !slots; c = node_next(c, n))
                slots = el_is(c, T_slot);
        if (slots || prel == REL_HOST)
            slotting_changed(iv, slots);
    }
    dir_auto_changed(iv, parent, prel);
}

/**
 * Mark what may change when the data of a text node has changed.
 * @param iv (const SelInval*)
 * @param text (Node*)
 * @return (void)
 */
void sel_inval_text(const SelInval* iv, Node* text) {
    Node* p = text->parent;
    if (!p)
        return;
    if (iv->f->everything) {
        restyle_scope(iv, p);
        return;
    }
    if (is_el(p)) {
        Rel rel = relation(iv, p);
        apply(iv, &iv->f->empty, (Element*)p, rel);
        if (el_is(p, T_textarea))
            sel_inval_hooks(iv, (Element*)p);
        dir_auto_changed(iv, p, rel);
    }
}

/**
 * Mark what may change when other nodes have been assigned to a slot.
 * @param iv (const SelInval*)
 * @param slot (Element*)
 * @return (void)
 */
void sel_inval_slot(const SelInval* iv, Element* slot) {
    if (!iv->host)
        return;
    if (iv->f->everything) {
        restyle_scope(iv, &slot->n);
        return;
    }
    Node* root = node_root(&slot->n);

    if (root != iv->host->shadow || ((ShadowRoot*)root)->manual_slots)
        slotting_changed(iv, true);
}

/**
 * Call `cb` once for each scope whose rules can see `x`; NULL is the document.
 * @param x (Node*)
 * @param cb (void (*)(void* ud, Element* host))
 * @param ud (void*)
 * @return (void)
 */
void sel_inval_scopes(Node* x, void (*cb)(void* ud, Element* host), void* ud) {
    VEC(Element*) seen = {0};
#define VISIT(h)                                                                                   \
    do {                                                                                           \
        Element* h_ = (h);                                                                         \
        bool dup    = false;                                                                       \
        for (size_t i_ = 0; i_ < seen.n && !dup; i_++)                                             \
            dup = seen.p[i_] == h_;                                                                \
        if (!dup) {                                                                                \
            vec_push(&seen, h_);                                                                   \
            cb(ud, h_);                                                                            \
        }                                                                                          \
    } while (0)
    for (Node* n = x; n; n = n->parent ? n->parent : (Node*)sel_shadow_host(n)) {
        if (n->type != NODE_ELEMENT) {
            VISIT(sel_shadow_host(n));
            continue;
        }
        if (((Element*)n)->shadow)
            VISIT((Element*)n);
        if (!n->parent)
            VISIT(NULL);
        int d = 0;
        for (Element* s = slot_assigned(n); s && d < 64; s = slot_assigned(&s->n), d++)
            VISIT(sel_shadow_host(node_root(&s->n)));
    }
    vec_free(&seen);
#undef VISIT
}
