#ifndef CSS_SELECTOR_H
#define CSS_SELECTOR_H
#include "css.h"

Atom sel_lower(Atom a);

typedef struct SelComplex SelComplex;

typedef struct SelList {
    SelComplex* v;
    int n;
    u32 max_spec;
} SelList;

typedef enum {
    SEL_KEY_UNIVERSAL,
    SEL_KEY_TAG,
    SEL_KEY_ATTR,
    SEL_KEY_CLASS,
    SEL_KEY_ID,
    SEL_KEY_HOST,
    SEL_KEY_SLOTTED,
    SEL_KEY_PART
} SelKeyKind;

typedef struct SelKey {
    u8 kind;
    Atom atom;
} SelKey;

enum { SEL_PREFIX_MIN = 16 };

bool sel_value_prefix(const SelComplex* c, Atom* low, Str* prefix);
Atom sel_subject_class(const SelComplex* c, int i, bool* more);

enum { SEL_MAX_KEYS = 16, SEL_MAX_ANC = 4 };

typedef enum {
    SPE_NONE,
    SPE_BEFORE,
    SPE_AFTER,
    SPE_MARKER,
    SPE_BACKDROP,
    SPE_FIRST_LINE,
    SPE_FIRST_LETTER,
    SPE_PLACEHOLDER,
    SPE_SELECTION,
    SPE_FILE_BUTTON,
    SPE_SCROLLBAR,
    SPE_SCROLLBAR_THUMB,
    SPE_SCROLLBAR_TRACK,
    SPE_SCROLLBAR_TRACK_PIECE,
    SPE_SCROLLBAR_BUTTON,
    SPE_SCROLLBAR_CORNER,
    SPE_RESIZER,
    SPE_TARGET_TEXT,
    SPE_SPELLING_ERROR,
    SPE_GRAMMAR_ERROR,
    SPE_SEARCH_TEXT,
    SPE_HIGHLIGHT,
    SPE_CUE,
    SPE_DETAILS_CONTENT,
    SPE_VIEW_TRANSITION,
    SPE_VT_GROUP,
    SPE_VT_IMAGE_PAIR,
    SPE_VT_OLD,
    SPE_VT_NEW,
    SPE_PICKER,
    SPE_PICKER_ICON,
    SPE_CHECKMARK,
    SPE_COLUMN,
    SPE_SCROLL_MARKER,
    SPE_SCROLL_MARKER_GROUP,
    SPE_SCROLL_BUTTON,
    SPE_WEBKIT_UNKNOWN,
    SPE_SLIDER_TRACK,
    SPE_SLIDER_THUMB,
    SPE_COUNT,
    SPE_ANY = 0xFF
} SelPseudoElem;

typedef struct SelCompound SelCompound;

struct SelComplex {
    SelCompound* comp;
    int ncomp;
    u32 spec;
    u8 pseudo;
    Atom pseudo_arg;
    Atom* pseudo_classes;
    int npseudo_classes;
    u8 pseudo_of;
    SelCompound* pseudo_state;
    u8 nkeys;
    bool uses_scope;
    SelKey* keys;
    SelKey key1;
    const struct Selector* nest;
    u32 anc[SEL_MAX_ANC];
    u64 self, up;
    Str pseudo_text;
};

#define SEL_SPEC(a, b, c) ((u32)(a) << 20 | (u32)(b) << 10 | (u32)(c))

struct Selector {
    SelList l;
    int refs;
    Selector* parent;
    int depth;
    Arena a;
    bool uses_nesting;
};

/**
 * Take a reference to a selector and return it; NULL is allowed.
 * @param s (Selector*)
 * @return (Selector*)
 */
static inline Selector* sel_ref(Selector* s) {
    if (s)
        s->refs++;
    return s;
}

typedef struct SelNamespaces {
    bool has_default;
    Atom default_uri;
    int n;
    const Atom *prefix, *uri;
} SelNamespaces;

typedef enum { SEL_CTX_TOP, SEL_CTX_NESTED, SEL_CTX_SCOPE } SelNesting;

typedef struct SelParseOpts {
    u8 ctx;
    bool forgiving;
    bool strict;
    Selector* parent;
    const SelNamespaces* ns;
} SelParseOpts;

Selector* sel_parse(Str text, const SelParseOpts* o);
void sel_set_parent(Selector* s, Selector* parent);

/**
 * Report whether a selector is valid and understood, as @supports selector() asks.
 * @param text (Str)
 * @return (bool)
 */
static inline bool sel_supports(Str text) {
    SelParseOpts o = {.strict = true};
    Selector* s    = sel_parse(text, &o);
    bool ok        = s != NULL;
    selector_free(s);
    return ok;
}

void sel_complex_text(const SelComplex* c, Buf* out);
SelPseudoElem sel_parse_pseudo(Str text, Atom* arg);
Atom sel_only_name(const SelComplex* c);

typedef struct SelBloom {
    u8 slot[4096];
    VEC(u32) hashes;
    VEC(u32) frames;
} SelBloom;

void sel_bloom_push(SelBloom* b, const Element* e);
void sel_bloom_pop(SelBloom* b);
void sel_bloom_free(SelBloom* b);

/**
 * Report whether an ancestor may have this hash; false is certain, true may be wrong.
 * @param b (const SelBloom*)
 * @param h (u32)
 * @return (bool)
 */
static inline bool sel_bloom_has(const SelBloom* b, u32 h) {
    return b->slot[h & 4095] && b->slot[(h >> 12) & 4095];
}

/**
 * Report whether no ancestor has a hash the selector needs, so that it cannot match.
 * @param b (const SelBloom*)
 * @param c (const SelComplex*)
 * @return (bool)
 */
static inline bool sel_bloom_rejects(const SelBloom* b, const SelComplex* c) {
    for (int i = 0; i < SEL_MAX_ANC && c->anc[i]; i++)
        if (!sel_bloom_has(b, c->anc[i]))
            return true;
    return false;
}

u64 sel_signature(const Element* e);

typedef struct SelCacheEnt {
    const void *k1, *k2;
    u64 k3;
    i32 val;
    u32 gen;
} SelCacheEnt;

typedef struct SelCache {
    SelCacheEnt* ents;
    u32 n, cap, gen;
} SelCache;

void sel_cache_clear(SelCache* c);

typedef enum { SEL_VISITED_NEVER, SEL_VISITED_STATE } SelVisited;

typedef struct SelCtx {
    Element* host;
    Node* scope;
    const SelBloom* bloom;
    SelCache* cache;
    u8 visited;
    bool quirks;
    u8 pseudo;
    Atom pseudo_arg;
    u8 pseudo_of;
    u32 pseudo_state;
    const Element* pseudo_el;
    const Selector* nest;
    Element* has_anchor;
    u32 has_work, has_limit;
    bool on_pseudo;
    u16 depth;
} SelCtx;

bool sel_asks_transition(void);
bool sel_match(const SelComplex* c, Element* e, SelCtx* ctx);
bool sel_match_list(const Selector* s, Element* e, SelCtx* ctx, u32* spec);

typedef struct SelFeatures SelFeatures;
SelFeatures* sel_features_new(void);
void sel_features_free(SelFeatures* f);
void sel_features_add(SelFeatures* f, const Selector* s);
bool sel_features_from_above(const SelFeatures* f);
void sel_inval_scopes(Node* x, void (*cb)(void* ud, Element* host), void* ud);

typedef struct SelInval {
    const SelFeatures* f;
    Element* host;
    void (*mark)(void* ud, Element* e);
    void* ud;
    bool* groups;
    u64 round;
} SelInval;

bool sel_inval_sees(const SelInval* iv, Node* x);
void sel_inval_attr(const SelInval* iv, Element* e, Atom local, Str old_value, Str new_value);
void sel_inval_state(const SelInval* iv, Element* e, u32 changed_bits);
void sel_inval_hooks(const SelInval* iv, Element* e);
void sel_inval_groups(const SelInval* iv, Node* root);
void sel_inval_children(const SelInval* iv, Node* parent, Node* n, Node* prev, Node* next);
void sel_inval_slot(const SelInval* iv, Element* slot);
void sel_inval_text(const SelInval* iv, Node* text);
#endif
