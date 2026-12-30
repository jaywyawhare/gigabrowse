#ifndef CSS_ENGINE_H
#define CSS_ENGINE_H
#include "css_int.h"
#include "selector.h"

typedef struct ScopeNode {
    const Rule* rule;
    struct ScopeNode* up;
} ScopeNode;

typedef struct ContNode {
    const Rule* rule;
    struct ContNode* up;
} ContNode;

typedef struct Around {
    const ScopeNode* scope;
    const ContNode* cont;
} Around;

enum { REF_ANC = 2 };

#define REF_ANY 0xFFFFFFFFu

typedef struct RuleRef {
    const SelComplex* sel;
    u64 self, up;
    const Decls* decls;
    const Around* in;
    u32 anc[REF_ANC];
    u32 order, spec;
    u32 only;
    u16 layer;
    u8 pseudo;
    u8 origin : 2;
    bool starting : 1;
    bool more_anc : 1;
} RuleRef;

typedef struct NamedRule {
    Rule* rule;
    u32 version;
    u16 layer;
} NamedRule;

typedef struct Pending {
    RuleRef r;
    const struct Layer* layer;
    u32 key;
} Pending;

typedef struct KeyRange {
    u32 key, at, n;
} KeyRange;

typedef struct MediaUse {
    const Cond* cond;
    bool was;
} MediaUse;

typedef struct RuleIndex {
    int refs;
    bool quirks;
    VEC(Sheet*) sheets;
    VEC(u32) versions;
    VEC(u32) remade;
    VEC(const Selector*) sels;
    VEC(u32) decl_versions;
    VEC(const Selector*) limits;
    Arena a;
    VEC(RuleRef) r;
    KeyRange* slots;
    u32 cap;
    SelFeatures* features;
    u32 stale;
    u64 pseudos;
    u64 prefixed;
    bool has_part, has_container, has_starting;
    VEC(Selector*) made;
    VEC(struct SheetRules*) flats;
    VEC(MediaUse) media;
    VEC(NamedRule)
    keyframes, faces, props, counters, pages, features_of, tries, across;
} RuleIndex;

RuleIndex* index_get(StyleEngine* se, Sheet* const* sheets, size_t n);
void index_features(RuleIndex* ix, RuleIndex* was, const RuleRef** fresh, u32 gone);
void index_unref(StyleEngine* se, RuleIndex* ix);
RuleIndex* index_of_sheet(StyleEngine* se, Sheet* s);
bool index_current(const RuleIndex* ix, Sheet* const* sheets, size_t n);
bool index_media_changed(const RuleIndex* ix, const MediaEnv* env);
void index_file(RuleIndex* ix, const Pending* v, size_t n);

typedef struct RuleDelta {
    RuleIndex rules;
    bool parts, counters;
    bool keyframes;
} RuleDelta;

bool delta_make(RuleDelta* d, RuleIndex* was, RuleIndex* now);
void delta_free(RuleDelta* d);

enum { KEY_PREFIX = 8 };

/**
 * Hash the start of an attribute's value for KEY_PREFIX.
 * @param low (Atom) name, lower case
 * @param v (Str) at least SEL_PREFIX_MIN long
 * @return (Atom)
 */
static inline Atom prefix_key(Atom low, Str v) {
    u64 a, b;
    memcpy(&a, v.p, 8);
    memcpy(&b, v.p + 8, 8);
    a = (a ^ low) * 0x9E3779B97F4A7C15u;
    return (Atom)(((a ^ a >> 32 ^ b) * 0x9E3779B97F4A7C15u) >> 36);
}

/**
 * Find the rules filed under a key kind and name in O(1); NULL when there are none.
 * @param ix (const RuleIndex*)
 * @param kind (u8)
 * @param a (Atom)
 * @return (const KeyRange*)
 */
static inline const KeyRange* index_find(const RuleIndex* ix, u8 kind, Atom a) {
    u32 key = (u32)kind << 28 | (a & 0xFFFFFFF);
    if (!ix->cap)
        return NULL;
    for (u32 h = key * 2654435761u >> 9;; h++) {
        const KeyRange* k = &ix->slots[h & (ix->cap - 1)];
        if (!k->n)
            return NULL;
        if (k->key == key)
            return k;
    }
}

typedef struct TreeStyles {
    StyleEngine* se;
    Node* root;
    Element* host;
    VEC(Sheet*) sheets;
    RuleIndex* ix;
    bool dirty, from_above;
} TreeStyles;

typedef struct Match {
    u64 k1, k2;
    const Decls* d;
    const ContNode* later;
} Match;

enum { LV_UA, LV_USER, LV_HINTS, LV_AUTHOR };

typedef struct FontFace {
    Rule* rule;
    u32 version, id;
    bool seen, off;
} FontFace;

typedef struct JsFace {
    Rule* rule;
    Sheet* sheet;
    bool off;
} JsFace;

typedef struct ContSize {
    Element* e;
    f32 w, h;
    bool ok;
} ContSize;

typedef struct ContScroll {
    Element* e;
    ScrollState s;
} ContScroll;

enum { SHARE_INLINE = 8 };

typedef struct ShareEnt {
    u64 hash;
    ComputedStyle *parent, *cs;
    const Decls** d;
    const Decls* small[SHARE_INLINE];
    u32 n;
    u64 pseudos;
    Atom lang;
    u8 flags, pseudo;
} ShareEnt;

typedef struct StylePair {
    ComputedStyle *old, *cs;
    u64 moved;
    int dmg;
    bool force, same;
} StylePair;

enum { SHARE_SLOTS_MIN = 128, SHARE_SLOTS_MAX = 16384, SHARE_WAYS = 4 };

typedef struct LazyStyle {
    Element* e;
    int pseudo;
    ComputedStyle* cs;
    struct LazyStyle* next;
} LazyStyle;

typedef struct TransitionPart {
    const Element* e;
    Decls* decls;
    Sheet* keys;
} TransitionPart;

enum { CLOCK_TIME, CLOCK_NONE, CLOCK_SCROLL, CLOCK_VIEW, CLOCK_NAMED };

enum { CLOCK_RANGES = 7 };

typedef struct ScrollLen {
    f64 px, share;
    const CalcNode* calc;
    bool automatic;
} ScrollLen;

typedef struct ScrollPoint {
    u8 range;
    ScrollLen at;
} ScrollPoint;

typedef struct ScrollClock {
    u8 kind, scroller, axis;
    Atom name;
    ScrollLen inset[2];
    Str words;
    ScrollPoint from, to;
    bool own;
    Element* of;
} ScrollClock;

typedef struct ClockReading {
    f64 at;
    bool edge;
    f64 start, end, from[CLOCK_RANGES], to[CLOCK_RANGES];
} ClockReading;

ScrollClock clock_of(const ComputedStyle* cs, int i, Arena* a);
ScrollClock clock_from(const AnimDriver* d, Arena* a);
bool clock_point(Str s, bool end, f32 em, Arena* a, ScrollPoint* out);
Str clock_range_text(const ComputedStyle* cs, int i, bool end);
bool clock_driver(StyleEngine* se, Element* e, int pseudo, const ScrollClock* c, AnimDriver* out);
void clock_read(StyleEngine* se, Element* e, int pseudo, const ScrollClock* c, ClockReading* r);
f64 clock_key(const ClockReading* r, int range, f64 off);

struct StyleEngine {
    Atom match_name;
    const Element* match_el;
    VEC(TransitionPart) parts;
    Sheet* transition_keys;
    Document* doc;
    FontSet* fonts;
    StyleHooks hooks;
    MediaEnv env;
    TreeStyles* tree;
    VEC(TreeStyles*) shadows;
    RuleIndex* ua;
    bool ua_quirks;
    VEC(RuleIndex*) indexes;
    u64 round;
    bool clocked;
    u32 tries_version;
    bool still;
    bool flow_changed;
    bool sheets_changed, groups, styled, in_update;
    bool all;
    u16 recheck;
    int damage;
    u32 font_gen;
    SelCache cache;
    SelBloom bloom;
    VEC(Match) m;
    ShareEnt* share;
    u32 share_slots, share_used;
    StylePair pairs[64];
    Map hints;
    bool dir_auto;
    LazyStyle* lazy[256];
    u32 nlazy, nhidden;
    VEC(ContSize) conts;
    u32* cont_map;
    u32 cont_cap;
    VEC(ContScroll) scrolls;
    VEC(Element*) leaving;
    VEC(PropReg*) regs;
    VEC(PropReg*) js_regs;
    Arena reg_arena, js_arena;

    struct {
        Atom name;
        const PropReg* r;
    }* regmap;

    u32 regcap;
    VEC(FontFace) faces;
    VEC(JsFace) js_faces;
    bool regs_viewport;
    u16 match_uses;
    bool untimed;
    VEC(FontFaceReq) face_reqs;
    Arena face_arena;
    void* inline_set;
    Sheet* common;
    u32 inline_n, inline_cap;
    bool siblings;
    const Node* sib_done;
    bool own_write;
    f64 now;
    u32 match_gen, anim_seq, trans_gen;
    bool ticking;
    VEC(struct AnimRec*) recs;
    struct AnimRec** rec_slots;
    u32 rec_cap;
    bool strays;
    VEC(StyleAnim*) anims;
    VEC(AnimEvent) events;
    size_t event_at;
    Arena anim_tmp;
    u32 cont_gen;
    u64 nmatch, ncascade;
};

void engine_match(StyleEngine* se, Element* e, u8 pseudo, bool starting, const SelBloom* bloom);
ComputedStyle* engine_cascade(StyleEngine* se, Element* e, int pseudo, const Match* ms, size_t n,
                              const ComputedStyle* parent, bool blockify, const Decls* anim,
                              const Decls* over);

/**
 * Order two matches by cascade priority; true when `a` loses to `b`.
 * @param a (const Match*)
 * @param b (const Match*)
 * @return (bool)
 */
static inline bool match_before(const Match* a, const Match* b) {
    return a->k1 < b->k1 || (a->k1 == b->k1 && a->k2 < b->k2);
}

typedef enum { WHY_CHANGE, WHY_INHERIT, WHY_TICK } Why;

ComputedStyle* anim_restyle(StyleEngine* se, Element* e, int pseudo, ComputedStyle* old,
                            ComputedStyle* base, ComputedStyle* parent, bool blockify,
                            const Match* ms, size_t n, Why why, bool parent_moves);
ComputedStyle* anim_frame(StyleEngine* se, Element* e, int pseudo, ComputedStyle* parent,
                          bool blockify);
bool anim_ticking(StyleEngine* se, const Element* e, int pseudo);
bool anim_moving(StyleEngine* se, const Element* e);
bool anim_stays_on_top(const StyleEngine* se, const Element* e);
void anim_unrendered(StyleEngine* se, Element* e, int pseudo);
void anim_forget(StyleEngine* se, Element* e);
void anim_free(StyleEngine* se);

typedef enum { MIX_LERP, MIX_ADD, MIX_ACCUM } MixOp;

f64 timing_at(const Timing* t, f64 p, bool before);
void style_put_timing(Buf* b, const Timing* t);
Timing timing_copy(const Timing* t, Arena* a);
const Val* val_of_style(StyleEngine* se, const ComputedStyle* cs, int prop, Atom custom, Arena* a);
const Val* val_mix(int prop, const Val* a, const Val* b, MixOp op, f64 p, Arena* ar);
const Val* val_tween(int prop, const Val* a, const Val* b, f64 p, Arena* ar);
const Val* val_for_cascade(int prop, Atom custom, const Val* v, Arena* a);
bool val_same(const Val* a, const Val* b);
const Val* val_clone(StyleEngine* se, int prop, Atom custom, const Val* v, Arena* a);
Val* val_native(Arena* a, const Transform* t, int n);

/**
 * The host of the shadow tree with this root; NULL for the document's tree.
 * @param root (const Node*)
 * @return (Element*)
 */
static inline Element* host_of(const Node* root) {
    return root && root->is_shadow_root ? ((const ShadowRoot*)root)->host : NULL;
}

/**
 * Return the styles of the document (host NULL) or of a host's shadow tree; NULL when none.
 * @param se (StyleEngine*)
 * @param host (Element*)
 * @return (TreeStyles*)
 */
static inline TreeStyles* tree_at(StyleEngine* se, Element* host) {
    if (!host)
        return se->tree;
    TreeStyles* t = host->shadow ? ((ShadowRoot*)host->shadow)->sheets : NULL;
    return t && t->se == se ? t : NULL;
}

ComputedStyle* engine_style_with(StyleEngine* se, Element* e, int pseudo, const Decls* more);
const Rule* engine_keyframes(StyleEngine* se, Element* e, Atom name);
const Decls* hints_for(StyleEngine* se, Element* e);
bool hints_full(const StyleEngine* se);
void hints_free(StyleEngine* se);
Decls* engine_inline(StyleEngine* se, Element* e);
void engine_mark(Node* n);
void engine_props_rebuild(StyleEngine* se);
void engine_faces_rebuild(StyleEngine* se);
void engine_share_clear(StyleEngine* se);
void engine_rules_free(StyleEngine* se);
const Val* rule_desc(const Rule* r, Str name);
void engine_drop_tree(StyleEngine* se, Node* root);
void transition_match(StyleEngine* se, const Element* e);
const Rule* transition_keyframes(StyleEngine* se, const Element* e, Atom name);
void transition_mark(StyleEngine* se);
void transition_free(StyleEngine* se);
#endif
