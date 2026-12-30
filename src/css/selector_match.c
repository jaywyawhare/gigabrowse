#include "selector_impl.h"
#include "unicode.h"

enum { MAX_DEPTH = 4096, HAS_LOCAL_WORK = 20000 };

typedef enum {
    MK_NEST = 1,
    MK_NEST_HOST,
    MK_HAS,
    MK_HAS_WORK,
    MK_HAS_INDEXED,
    MK_HAS_SEEN,
    MK_NTH,
    MK_NTH_LAST,
    MK_TYPE,
    MK_TYPE_LAST,
    MK_TYPE_COUNT,
    MK_RADIO,
    MK_SUBMIT
} MemoKind;

/**
 * Scramble the bits of a hash.
 * @param h (u64)
 * @return (u64)
 */
static u64 mix(u64 h) {
    h ^= h >> 32;
    h *= 0xD6E8FEB86659FD93u;
    h ^= h >> 32;
    return h;
}

/**
 * Hash the three parts of a match cache key.
 * @param k1 (const void*)
 * @param k2 (const void*)
 * @param k3 (u64)
 * @return (u64)
 */
static u64 memo_hash(const void* k1, const void* k2, u64 k3) {
    return mix((u64)(uintptr_t)k1 * 0x9E3779B97F4A7C15u ^ mix((u64)(uintptr_t)k2 + 0x7F4A7C15u) ^
               mix(k3 * 0xC2B2AE3D27D4EB4Fu));
}

/**
 * Find the entry of a key in the match cache, or the free one where it belongs.
 * @param c (SelCache*)
 * @param k1 (const void*)
 * @param k2 (const void*)
 * @param k3 (u64)
 * @return (SelCacheEnt*)
 */
static SelCacheEnt* memo_slot(SelCache* c, const void* k1, const void* k2, u64 k3) {
    u32 i = (u32)memo_hash(k1, k2, k3) & (c->cap - 1);
    while (c->ents[i].gen == c->gen &&
           !(c->ents[i].k1 == k1 && c->ents[i].k2 == k2 && c->ents[i].k3 == k3))
        i = (i + 1) & (c->cap - 1);
    return &c->ents[i];
}

/**
 * Look up a cached answer; false when there is none.
 * @param c (const SelCache*)
 * @param k1 (const void*)
 * @param k2 (const void*)
 * @param k3 (u64)
 * @param val (i32*)
 * @return (bool)
 */
static bool memo_get(const SelCache* c, const void* k1, const void* k2, u64 k3, i32* val) {
    if (!c->cap || !c->n)
        return false;
    SelCacheEnt* e = memo_slot((SelCache*)c, k1, k2, k3);
    if (e->gen != c->gen)
        return false;
    *val = e->val;
    return true;
}

/**
 * Cache an answer, growing the table as needed.
 * @param c (SelCache*)
 * @param k1 (const void*)
 * @param k2 (const void*)
 * @param k3 (u64)
 * @param val (i32)
 * @return (void)
 */
static void memo_put(SelCache* c, const void* k1, const void* k2, u64 k3, i32 val) {
    if (!c->gen)
        c->gen = 1;
    if ((c->n + 1) * 4 > c->cap * 3) {
        SelCache old = *c;
        c->cap       = old.cap ? old.cap * 2 : 64;
        c->ents      = xcalloc(c->cap, sizeof(SelCacheEnt));
        for (u32 i = 0; i < old.cap; i++)
            if (old.ents[i].gen == old.gen)
                *memo_slot(c, old.ents[i].k1, old.ents[i].k2, old.ents[i].k3) = old.ents[i];
        free(old.ents);
    }
    SelCacheEnt* e = memo_slot(c, k1, k2, k3);
    if (e->gen != c->gen) {
        *e = (SelCacheEnt){k1, k2, k3, 0, c->gen};
        c->n++;
    }
    e->val = val;
}

/**
 * Forget all cached answers, as needed after any change of the tree; frees a large table.
 * @param c (SelCache*)
 * @return (void)
 */
void sel_cache_clear(SelCache* c) {
    if (!c->cap)
        return;
    if (c->cap > 16384) {
        free(c->ents);
        *c = (SelCache){0};
        return;
    }
    if (!c->n)
        return;
    c->n = 0;
    if (++c->gen == 0) {
        memset(c->ents, 0, c->cap * sizeof(SelCacheEnt));
        c->gen = 1;
    }
}

/**
 * A stylesheet can serve several shadow roots, so results depend on the context as well as on
 * (selector, element).
 * @param x (const SelCtx*)
 * @param k (MemoKind)
 * @return (u64)
 */
static u64 ctx_key(const SelCtx* x, MemoKind k) {
    return mix((u64)(uintptr_t)x->host + 1) ^ mix((u64)(uintptr_t)x->scope + 3) << 1 ^
           (u64)(x->visited << 5 | k);
}

/**
 * Count a hash in the ancestor filter and remember it for sel_bloom_pop().
 * @param b (SelBloom*)
 * @param h (u32)
 * @return (void)
 */
static void bloom_add(SelBloom* b, u32 h) {
    u8 *p = &b->slot[h & 4095], *q = &b->slot[(h >> 12) & 4095];
    if (*p < 255)
        ++*p;
    if (*q < 255)
        ++*q;
    vec_push(&b->hashes, h);
}

/**
 * Add an element's tag, id, classes and attributes to the ancestor filter.
 * @param b (SelBloom*)
 * @param e (const Element*)
 * @return (void)
 */
void sel_bloom_push(SelBloom* b, const Element* e) {
    vec_push(&b->frames, (u32)b->hashes.n);
    bloom_add(b, sel_hash(SEL_KEY_TAG, sel_lower(e->tag)));
    if (e->id)
        bloom_add(b, sel_hash(SEL_KEY_ID, sel_lower(e->id)));
    for (int i = 0; i < e->nclasses; i++)
        bloom_add(b, sel_hash(SEL_KEY_CLASS, sel_lower(e->classes[i])));
    for (size_t i = 0; i < e->attrs.n; i++) {
        Atom l = e->attrs.p[i].local;
        if (l != A_class && l != A_id && l != A_style)
            bloom_add(b, sel_hash(SEL_KEY_ATTR, sel_lower(l)));
    }
}

/**
 * Return the signature of an element: its tag, id, classes and attributes, and being the root.
 * @param e (const Element*)
 * @return (u64)
 */
u64 sel_signature(const Element* e) {
    u64 s = sel_bit(sel_hash(SEL_KEY_TAG, sel_lower(e->tag)));
    if (e->n.parent && e->n.parent->type == NODE_DOCUMENT)
        s |= SEL_ROOT_BIT;
    if (e->state & SEL_STATES)
        s |= SEL_STATE_BIT;
    if (e->id)
        s |= sel_bit(sel_hash(SEL_KEY_ID, sel_lower(e->id)));
    for (int i = 0; i < e->nclasses; i++)
        s |= sel_bit(sel_hash(SEL_KEY_CLASS, sel_lower(e->classes[i])));
    for (size_t i = 0; i < e->attrs.n; i++)
        s |= sel_bit(sel_hash(SEL_KEY_ATTR, sel_lower(e->attrs.p[i].local)));
    return s;
}

/**
 * Tell what a selector that is a single name, or *, asks for; pseudo-elements do not count.
 * @param c (const SelComplex*)
 * @return (Atom) 0: it asks for more; 0xFFFFFFFF: every element will do
 */
Atom sel_only_name(const SelComplex* c) {
    if (c->ncomp != 1 || c->comp[0].n != 1 || c->nkeys != 1 || c->pseudo_state || c->pseudo_arg)
        return 0;
    const SelSimple* s = &c->comp[0].s[0];
    if (s->type == SS_ANY && s->nsm == NSM_ANY)
        return 0xFFFFFFFF;
    const bool plain =
        s->type == SS_ID || s->type == SS_CLASS || (s->type == SS_TAG && s->nsm == NSM_ANY);
    return plain && s->name == s->low ? s->name : 0;
}

/**
 * Take the element pushed last out of the ancestor filter.
 * @param b (SelBloom*)
 * @return (void)
 */
void sel_bloom_pop(SelBloom* b) {
    u32 to = vec_pop(&b->frames);
    while (b->hashes.n > to) {
        u32 h = vec_pop(&b->hashes);
        u8 *p = &b->slot[h & 4095], *q = &b->slot[(h >> 12) & 4095];
        if (*p < 255)
            --*p;
        if (*q < 255)
            --*q;
    }
}

/**
 * Free the filter's stacks and empty it.
 * @param b (SelBloom*)
 * @return (void)
 */
void sel_bloom_free(SelBloom* b) {
    vec_free(&b->hashes);
    vec_free(&b->frames);
    memset(b->slot, 0, sizeof b->slot);
}

/**
 * Report whether an element has the tag, id, class or attribute of a key, case folded.
 * @param k (SelKey)
 * @param e (const Element*)
 * @return (bool)
 */
bool sel_key_hit(SelKey k, const Element* e) {
    switch (k.kind) {
    case SEL_KEY_UNIVERSAL:
        return true;
    case SEL_KEY_TAG:
        return sel_lower(e->tag) == k.atom;
    case SEL_KEY_ID:
        return e->id && sel_lower(e->id) == k.atom;
    case SEL_KEY_CLASS:
        for (int i = 0; i < e->nclasses; i++)
            if (sel_lower(e->classes[i]) == k.atom)
                return true;
        return false;
    case SEL_KEY_ATTR:
        for (size_t i = 0; i < e->attrs.n; i++)
            if (sel_lower(e->attrs.p[i].local) == k.atom)
                return true;
        return false;
    default:
        return false;
    }
}

/**
 * Report whether names on an element ignore case: HTML elements in HTML documents.
 * @param e (const Element*)
 * @return (bool)
 */
static bool html_in_html(const Element* e) { return e->ns == NS_HTML && e->n.doc->is_html; }

/**
 * Return the namespace URI of an element, 0 for none.
 * @param e (const Element*)
 * @return (Atom)
 */
static Atom el_ns_uri(const Element* e) {
    static Atom known[NS_OTHER];
    if (e->ns == NS_NONE)
        return 0;
    if (e->ns >= NS_OTHER)
        return e->ns_other;
    if (!known[e->ns])
        known[e->ns] = atom(ns_uri((Namespace)e->ns));
    return known[e->ns];
}

/**
 * Return the previous sibling element, or NULL.
 * @param e (const Element*)
 * @return (Element*)
 */
static Element* prev_el(const Element* e) {
    Node* n = e->n.prev;
    while (n && n->type != NODE_ELEMENT)
        n = n->prev;
    return (Element*)n;
}

/**
 * Parent for combinators: from the top of the context's shadow tree this is its (featureless) host,
 * where the walk ends.
 * @param x (const SelCtx*)
 * @param e (const Element*)
 * @return (Element*)
 */
static Element* up(const SelCtx* x, const Element* e) {
    Node* p = e->n.parent;
    if (!p || e == x->host)
        return NULL;
    if (p->type == NODE_ELEMENT)
        return (Element*)p;
    return x->host && sel_shadow_host(p) == x->host ? x->host : NULL;
}

/**
 * Compare `n` bytes, ignoring ASCII case when `fold` is set.
 * @param a (const char*)
 * @param b (const char*)
 * @param n (size_t)
 * @param fold (bool)
 * @return (bool)
 */
static bool cmp(const char* a, const char* b, size_t n, bool fold) {
    if (!fold)
        return memcmp(a, b, n) == 0;
    for (size_t i = 0; i < n; i++)
        if (ch_lower((u8)a[i]) != ch_lower((u8)b[i]))
            return false;
    return true;
}

/**
 * Test an attribute value against the operator and value of an attribute selector.
 * @param s (const SelSimple*)
 * @param v (Str)
 * @param fold (bool)
 * @return (bool)
 */
static bool value_matches(const SelSimple* s, Str v, bool fold) {
    Str w = s->val;
    switch (s->op) {
    case OP_EXISTS:
        return true;
    case OP_EQ:
        return v.n == w.n && cmp(v.p, w.p, w.n, fold);
    case OP_DASH:
        return v.n >= w.n && cmp(v.p, w.p, w.n, fold) && (v.n == w.n || v.p[w.n] == '-');
    case OP_PREFIX:
        return w.n && v.n >= w.n && cmp(v.p, w.p, w.n, fold);
    case OP_SUFFIX:
        return w.n && v.n >= w.n && cmp(v.p + v.n - w.n, w.p, w.n, fold);
    case OP_SUBSTR:
        if (!w.n || v.n < w.n)
            return false;
        if (!fold)
            return str_find(v, w) >= 0;
        for (size_t i = 0; i + w.n <= v.n; i++)
            if (cmp(v.p + i, w.p, w.n, true))
                return true;
        return false;
    case OP_WORD:
        for (size_t i = 0; w.n && i < v.n;) {
            while (i < v.n && ch_ws(v.p[i]))
                i++;
            size_t j = i;
            while (j < v.n && !ch_ws(v.p[j]))
                j++;
            if (j - i == w.n && cmp(v.p + i, w.p, w.n, fold))
                return true;
            i = j;
        }
        return false;
    }
    return false;
}

/**
 * Report whether an element has an attribute that an attribute selector matches.
 * @param s (const SelSimple*)
 * @param e (const Element*)
 * @return (bool)
 */
static bool attr_matches(const SelSimple* s, const Element* e) {
    bool html = html_in_html(e);
    Atom name = html ? s->low : s->name;
    bool fold = s->flag == 'i' || (!s->flag && s->fold && html);
    for (size_t i = 0; i < e->attrs.n; i++) {
        const Attr* a = &e->attrs.p[i];
        if (a->local != name)
            continue;
        if (s->nsm == NSM_NULL ? a->ns != NS_NONE || a->ns_uri
                               : s->nsm == NSM_URI && a->ns_uri != s->uri &&
                                     !str_eq(ns_uri((Namespace)a->ns), atom_str(s->uri)))
            continue;
        if (value_matches(s, a->value, fold))
            return true;
    }
    return false;
}

/**
 * Return the value of an attribute without a namespace; its pointer is NULL when absent.
 * @param e (const Element*)
 * @param name (Atom)
 * @return (Str)
 */
static Str attr_ns_none(const Element* e, Atom name) {
    for (size_t i = 0; i < e->attrs.n; i++)
        if (e->attrs.p[i].local == name && e->attrs.p[i].ns == NS_NONE)
            return e->attrs.p[i].value.p ? e->attrs.p[i].value : S("");
    return (Str){0};
}

/**
 * Return the language of an element, from itself, an ancestor or the document.
 * @param e (const Element*)
 * @return (Str)
 */
static Str element_lang(const Element* e) {
    static Atom lang_;
    if (!lang_)
        lang_ = ATOM("lang");
    for (const Node* n = &e->n; n; n = n->parent ? n->parent : (const Node*)sel_shadow_host(n)) {
        if (n->type != NODE_ELEMENT)
            continue;
        const Element* x = (const Element*)n;
        for (size_t i = 0; i < x->attrs.n; i++)
            if (x->attrs.p[i].ns == NS_XML && x->attrs.p[i].local == lang_)
                return x->attrs.p[i].value;
        if (x->ns == NS_HTML || x->ns == NS_SVG) {
            Str v = attr_ns_none(x, lang_);
            if (v.p)
                return v;
        }
    }
    return sel_hooks.document_language ? sel_hooks.document_language(sel_hooks.ud, e->n.doc)
                                       : S("");
}

/**
 * Split the first subtag off a language tag; the rest is NULL after the last one.
 * @param s (Str*)
 * @return (Str)
 */
static Str subtag(Str* s) {
    ptrdiff_t i = str_find_ch(*s, '-');
    Str head    = i < 0 ? *s : str_n(s->p, (size_t)i);
    *s          = i < 0 ? (Str){NULL, 0} : str_n(s->p + i + 1, s->n - (size_t)i - 1);
    return head;
}

/**
 * Match a language tag against a range by RFC 4647 extended filtering.
 * @param range (Str)
 * @param tag (Str)
 * @return (bool)
 */
static bool lang_matches(Str range, Str tag) {
    if (!range.n || !tag.n)
        return !range.n && !tag.n;
    Str r = subtag(&range), t = subtag(&tag);
    if (!str_eq(r, S("*")) && !str_ieq(r, t))
        return false;
    while (range.p) {
        r = subtag(&range);
        if (str_eq(r, S("*")))
            continue;
        for (;;) {
            if (!tag.p)
                return false;
            t = subtag(&tag);
            if (str_ieq(r, t))
                break;
            if (t.n == 1)
                return false;
        }
    }
    return true;
}

/**
 * 'L', 'R' (R or AL), or 0 for everything else. unicode.h only exposes whole-string levels, so ask
 * it in two contexts.
 * @param cp (u32)
 * @return (int)
 */
static int strong_dir(u32 cp) {
    if (cp < 0x80)
        return ch_alpha((int)cp) ? 'L' : 0;
    if (cp == 0x85 || (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x206F))
        return 0;
    if (cp == 0x200E)
        return 'L';
    if (cp == 0x200F || cp == 0x61C)
        return 'R';
    static u32 last_cp;
    static int last;
    if (cp == last_cp)
        return last;
    char s[8];
    u8 lv[8];
    memcpy(s, "\xD7\x90", 2);
    int n = utf8_put(s + 2, cp);
    memcpy(s + 2 + n, "\xD7\x90", 2);
    uc_bidi_levels(str_n(s, (size_t)n + 4), 0, lv);
    int r = lv[2] == 0 ? 'L' : 0;
    if (!r) {
        s[0]     = 'a';
        n        = utf8_put(s + 1, cp);
        s[1 + n] = 'a';
        uc_bidi_levels(str_n(s, (size_t)n + 2), 0, lv);
        r = lv[1] == 1 ? 'R' : 0;
    }
    last_cp     = cp;
    return last = r;
}

/**
 * Find the direction of text by its first strong character: 1 rtl, 0 ltr, -1 none.
 * @param s (Str)
 * @return (int)
 */
static int text_dir(Str s) {
    for (const char *p = s.p, *end = s.p + s.n; p < end;) {
        int d = strong_dir(utf8_next(&p, end));
        if (d)
            return d == 'R';
    }
    return -1;
}

typedef enum { DIR_NONE, DIR_LTR, DIR_RTL, DIR_AUTO } DirState;

/**
 * Return the state of an element's dir attribute.
 * @param e (const Element*)
 * @return (DirState)
 */
static DirState dir_state(const Element* e) {
    if (e->ns != NS_HTML)
        return DIR_NONE;
    Str v = attr_ns_none(e, A_dir);
    if (v.n == 3 && str_ieq(v, S("ltr")))
        return DIR_LTR;
    if (v.n == 3 && str_ieq(v, S("rtl")))
        return DIR_RTL;
    if (v.n == 4 && str_ieq(v, S("auto")))
        return DIR_AUTO;
    return DIR_NONE;
}

/**
 * Report whether an input's type is in a list like "|a|b|"; unknown types are "text".
 * @param e (const Element*)
 * @param list (const char*)
 * @return (bool)
 */
static bool type_in(const Element* e, const char* list) {
    char buf[24] = "|";
    Str t        = attr_ns_none(e, A_type);
    static const char known[] =
        "|hidden|text|search|tel|url|email|password|date|month|week|time|datetime-local|number|"
        "range|color|checkbox|radio|file|submit|image|reset|button|";
    if (t.n && t.n <= 16) {
        for (size_t i = 0; i < t.n; i++)
            buf[i + 1] = (char)ch_lower((u8)t.p[i]);
        memcpy(buf + 1 + t.n, "|", 2);
        if (!strstr(known, buf))
            memcpy(buf, "|text|", 7);
    } else
        memcpy(buf, "|text|", 7);
    return strstr(list, buf) != NULL;
}

/**
 * Report whether dir=auto looks at the value of this form control.
 * @param e (const Element*)
 * @return (bool)
 */
static bool value_dir_control(const Element* e) {
    return el_is(&e->n, T_textarea) ||
           (el_is(&e->n, T_input) &&
            type_in(e, "|hidden|text|search|tel|url|email|password|submit|reset|button|"));
}

/**
 * Report whether a node is a slot in a shadow tree.
 * @param n (const Node*)
 * @return (bool)
 */
static bool shadow_slot(const Node* n) {
    return el_is(n, T_slot) && sel_shadow_host(node_root((Node*)n));
}

/**
 * Find the direction of the text in an element for dir=auto; -1 when it has none.
 * @param root (Element*)
 * @param can_exclude_root (bool)
 * @return (int)
 */
static int contained_dir(Element* root, bool can_exclude_root) {
    if (can_exclude_root &&
        (el_is(&root->n, T_bdi) || el_is(&root->n, T_script) || el_is(&root->n, T_style) ||
         el_is(&root->n, T_textarea) || dir_state(root)))
        return -1;
    for (Node* n = root->n.first; n;) {
        bool skip = false;
        if (n->type == NODE_ELEMENT) {
            Element* e = (Element*)n;
            skip       = el_is(n, T_bdi) || el_is(n, T_script) || el_is(n, T_style) ||
                         el_is(n, T_textarea) || dir_state(e);
            if (!skip && shadow_slot(n))
                return sel_dir_is_rtl(sel_shadow_host(node_root(n)));
        } else if (is_text(n)) {
            int d = text_dir(buf_str(&as_text(n)->data));
            if (d >= 0)
                return d;
        }
        n = skip ? node_next_skip(n, &root->n) : node_next(n, &root->n);
    }
    return -1;
}

/**
 * Resolve dir=auto: 1 rtl, 0 ltr, -1 when no text decides.
 * @param e (Element*)
 * @return (int)
 */
static int auto_dir(Element* e) {
    if (value_dir_control(e)) {
        Str v = {0};
        Buf b = {0};
        if (!sel_hooks.form_value || !sel_hooks.form_value(sel_hooks.ud, e, &v)) {
            if (e->tag == T_textarea) {
                node_text_content(&e->n, &b);
                v = buf_str(&b);
            } else
                v = attr_ns_none(e, A_value);
        }
        int d = text_dir(v);
        if (d < 0 && v.n)
            d = 0;
        buf_free(&b);
        return d;
    }
    if (shadow_slot(&e->n)) {
        for (Node* n = flat_first(&e->n); n; n = flat_next(n)) {
            if (n->parent == &e->n)
                break;
            int d = is_text(n)                ? text_dir(buf_str(&as_text(n)->data))
                    : n->type == NODE_ELEMENT ? contained_dir((Element*)n, true)
                                              : -1;
            if (d >= 0)
                return d;
        }
        return -1;
    }
    return contained_dir(e, false);
}

/**
 * Report whether the HTML directionality of an element is right to left.
 * @param e (Element*)
 * @return (bool)
 */
bool sel_dir_is_rtl(Element* e) {
    for (;;) {
        DirState d = dir_state(e);
        if (d == DIR_LTR || d == DIR_RTL)
            return d == DIR_RTL;
        if (d == DIR_AUTO || el_is(&e->n, T_bdi))
            return auto_dir(e) == 1;
        if (el_is(&e->n, T_input) && type_in(e, "|tel|"))
            return false;
        Node* p    = e->n.parent;
        Element* h = p && p->type != NODE_ELEMENT ? sel_shadow_host(p) : (Element*)p;
        if (!h)
            return false;
        e = h;
    }
}

SelHooks sel_hooks;

/**
 * Install the callbacks that answer for live form controls; NULL removes them.
 * @param h (const SelHooks*)
 * @return (void)
 */
void sel_set_hooks(const SelHooks* h) { sel_hooks = h ? *h : (SelHooks){0}; }

/**
 * Ask the embedder about an element's state: 1, 0, or -1 when it does not know.
 * @param e (const Element*)
 * @param q (SelQuery)
 * @return (int)
 */
static int hook(const Element* e, SelQuery q) {
    return sel_hooks.query ? sel_hooks.query(sel_hooks.ud, e, q) : -1;
}

/**
 * Report whether an element is of a kind that can be disabled.
 * @param e (const Element*)
 * @return (bool)
 */
static bool can_disable(const Element* e) {
    if (e->ns != NS_HTML)
        return false;
    switch (e->tag) {
    case T_button:
    case T_input:
    case T_select:
    case T_textarea:
    case T_optgroup:
    case T_option:
    case T_fieldset:
        return true;
    default:
        return false;
    }
}

/**
 * Report whether a disabled fieldset applies; the content of its first legend is exempt.
 * @param e (const Element*)
 * @return (bool)
 */
static bool in_disabled_fieldset(const Element* e) {
    const Node* child = &e->n;
    for (const Node* p = child->parent; p; child = p, p = p->parent) {
        if (!el_is(p, T_fieldset) || !el_has((const Element*)p, A_disabled))
            continue;
        const Node* lg = p->first;
        while (lg && !el_is(lg, T_legend))
            lg = lg->next;
        if (lg != child || child == &e->n)
            return true;
    }
    return false;
}

/**
 * Report whether a form element is disabled, by itself or by a container (HTML).
 * @param e (const Element*)
 * @return (bool)
 */
bool sel_is_disabled(const Element* e) {
    if (!can_disable(e))
        return false;
    if (el_has(e, A_disabled))
        return true;
    if (e->tag == T_option) {
        const Node* p = e->n.parent;
        while (p && !el_is(p, T_optgroup) && !el_is(p, T_select))
            p = p->parent;
        return el_is(p, T_optgroup) && el_has((const Element*)p, A_disabled);
    }
    return e->tag != T_optgroup && in_disabled_fieldset(e);
}

/**
 * Report whether :read-write matches: an editable control or contenteditable content.
 * @param e (const Element*)
 * @return (bool)
 */
static bool read_write(const Element* e) {
    int h = hook(e, SEL_Q_READ_WRITE);
    if (h >= 0)
        return h;
    if (e->ns != NS_HTML)
        return false;
    if (e->tag == T_textarea ||
        (e->tag == T_input &&
         type_in(
             e, "|text|search|url|tel|email|password|date|month|week|time|datetime-local|number|")))
        return !el_has(e, A_readonly) && !sel_is_disabled(e);
    for (const Node* n = &e->n; n && n->type == NODE_ELEMENT; n = n->parent) {
        Str v = ((const Element*)n)->ns == NS_HTML
                    ? attr_ns_none((const Element*)n, A_contenteditable)
                    : (Str){0};
        if (v.p && (!v.n || str_ieq(v, S("true")) || str_ieq(v, S("plaintext-only"))))
            return e->tag != T_input;
        if (str_ieq(v, S("false")))
            return false;
    }
    return false;
}

/**
 * Tell whether a control is required: 1 yes, 0 optional, -1 when neither applies.
 * @param e (const Element*)
 * @return (int)
 */
static int requiredness(const Element* e) {
    if (el_is(&e->n, T_input)
            ? type_in(e, "|hidden|range|color|submit|image|reset|button|") && el_has(e, A_required)
            : !el_is(&e->n, T_select) && !el_is(&e->n, T_textarea))
        return e->tag == T_input && e->ns == NS_HTML ? 0 : -1;
    return el_has(e, A_required);
}

/**
 * Return the node whose subtree holds a radio group: the nearest form or the tree root.
 * @param e (const Element*)
 * @return (const Node*)
 */
static const Node* radio_group_root(const Element* e) {
    const Node* n = &e->n;
    while (n->parent && !el_is(n, T_form))
        n = n->parent;
    return n;
}

/**
 * Preorder inside a group, leaving out nested forms, whose controls belong to them.
 * @param n (Node*)
 * @param root (const Node*)
 * @return (Node*)
 */
static Node* group_next(Node* n, const Node* root) {
    return el_is(n, T_form) ? node_next_skip(n, root) : node_next(n, root);
}

/**
 * Report whether :checked matches, by live state if known, else by markup.
 * @param e (const Element*)
 * @return (bool)
 */
static bool checked(const Element* e) {
    int h = hook(e, SEL_Q_CHECKED);
    if (el_is(&e->n, T_option))
        return h >= 0 ? h : e->state & EL_CHECKED || el_has(e, A_selected);
    if (!el_is(&e->n, T_input) || !type_in(e, "|checkbox|radio|"))
        return false;
    return h >= 0 ? h : e->state & EL_CHECKED || el_has(e, A_checked);
}

/**
 * Report whether :indeterminate matches; a radio button does when none in its group is on.
 * @param x (const SelCtx*)
 * @param e (const Element*)
 * @return (bool)
 */
static bool indeterminate(const SelCtx* x, const Element* e) {
    int h = hook(e, SEL_Q_INDETERMINATE);
    if (h >= 0)
        return h;
    if (el_is(&e->n, T_progress))
        return !el_has(e, A_value);
    if (!el_is(&e->n, T_input))
        return false;
    if (type_in(e, "|checkbox|"))
        return e->state & EL_INDETERMINATE;
    if (!type_in(e, "|radio|"))
        return false;
    Str name = attr_ns_none(e, A_name);
    if (!name.n)
        return !checked(e);
    const Node* root = radio_group_root(e);
    const void* k2   = (const void*)(uintptr_t)atom(name);
    i32 any          = 0;
    if (memo_get(x->cache, root, k2, MK_RADIO, &any))
        return !any;
    for (Node* n = root->first; n && !any; n = group_next(n, root))
        any = el_is(n, T_input) && type_in((Element*)n, "|radio|") &&
              str_eq(attr_ns_none((Element*)n, A_name), name) && checked((Element*)n);
    memo_put(x->cache, root, k2, MK_RADIO, any);
    return !any;
}

/**
 * Report whether a node is a submit button.
 * @param n (const Node*)
 * @return (bool)
 */
static bool submit_button(const Node* n) {
    if (el_is(n, T_input))
        return type_in((const Element*)n, "|submit|image|");
    if (!el_is(n, T_button))
        return false;
    Str t = attr_ns_none((const Element*)n, A_type);
    return !str_ieq(t, S("button")) && !str_ieq(t, S("reset"));
}

/**
 * Report whether :default matches; a form's default button is its first submit button.
 * @param x (const SelCtx*)
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_default(const SelCtx* x, const Element* e) {
    int h = hook(e, SEL_Q_DEFAULT);
    if (h >= 0)
        return h;
    if (el_is(&e->n, T_option))
        return el_has(e, A_selected);
    if (el_is(&e->n, T_input) && type_in(e, "|checkbox|radio|"))
        return el_has(e, A_checked);
    if (!submit_button(&e->n))
        return false;
    const Node* form = e->n.parent;
    while (form && !el_is(form, T_form))
        form = form->parent;
    if (!form)
        return false;
    i32 is_first = 0;
    if (memo_get(x->cache, form, e, MK_SUBMIT, &is_first))
        return is_first;
    if (memo_get(x->cache, form, NULL, MK_SUBMIT, &is_first))
        return false;
    const Node* n = form->first;
    while (n && !submit_button(n))
        n = group_next((Node*)n, form);
    memo_put(x->cache, form, NULL, MK_SUBMIT, 1);
    if (n)
        memo_put(x->cache, form, n, MK_SUBMIT, 1);
    return n == &e->n;
}

/**
 * Report whether a control has no value, judged by markup.
 * @param e (const Element*)
 * @return (bool)
 */
static bool control_empty(const Element* e) {
    if (e->tag != T_textarea)
        return !attr_ns_none(e, A_value).n;
    for (const Node* n = e->n.first; n; n = n->next)
        if (is_text(n) && as_text((Node*)n)->data.n)
            return false;
    return true;
}

/**
 * Report whether :placeholder-shown matches.
 * @param e (const Element*)
 * @return (bool)
 */
static bool placeholder_shown(const Element* e) {
    int h = hook(e, SEL_Q_PLACEHOLDER_SHOWN);
    if (h >= 0)
        return h;
    if (e->state & EL_PLACEHOLDER)
        return true;
    if (!el_is(&e->n, T_textarea) &&
        !(el_is(&e->n, T_input) && type_in(e, "|text|search|url|tel|email|password|number|")))
        return false;
    return el_has(e, A_placeholder) && control_empty(e);
}

/**
 * Parse a whole string as a number; false when it is not one.
 * @param s (Str)
 * @param out (f64*)
 * @return (bool)
 */
static bool parse_f64(Str s, f64* out) {
    char buf[64], *end;
    if (!s.n || s.n >= sizeof buf || !(ch_digit(s.p[0]) || s.p[0] == '-' || s.p[0] == '.'))
        return false;
    memcpy(buf, s.p, s.n);
    buf[s.n] = 0;
    *out     = strtod(buf, &end);
    return *end == 0;
}

/**
 * Test a number or range input: 1 in range, 0 out of it, -1 when it has no range.
 * @param e (const Element*)
 * @return (int)
 */
static int in_range(const Element* e) {
    f64 v, lo, hi;
    if (!el_is(&e->n, T_input) || !type_in(e, "|number|range|") || el_has(e, A_readonly) ||
        sel_is_disabled(e))
        return -1;
    bool range  = type_in(e, "|range|");
    bool has_lo = parse_f64(attr_ns_none(e, A_min), &lo),
         has_hi = parse_f64(attr_ns_none(e, A_max), &hi);
    if (!has_lo && !has_hi && !range)
        return -1;
    if (range || !parse_f64(attr_ns_none(e, A_value), &v))
        return 1;
    return !(has_lo && v < lo) && !(has_hi && v > hi);
}

/**
 * Tell whether a control or form is valid: 1 yes, 0 no, -1 when it is not validated.
 * @param e (const Element*)
 * @return (int)
 */
static int validity(const Element* e) {
    int h = hook(e, SEL_Q_VALID);
    if (h == 1)
        return 1;
    if (h == 0)
        return hook(e, SEL_Q_INVALID) == 1 ? 0 : -1;
    if (el_is(&e->n, T_form) || el_is(&e->n, T_fieldset)) {
        for (Node* n = e->n.first; n; n = node_next(n, &e->n))
            if (is_el(n) && (el_is(n, T_input) || el_is(n, T_select) || el_is(n, T_textarea)) &&
                validity((Element*)n) == 0)
                return 0;
        return 1;
    }
    bool input = el_is(&e->n, T_input);
    if (!input && !el_is(&e->n, T_select) && !el_is(&e->n, T_textarea))
        return submit_button(&e->n) && !sel_is_disabled(e) ? 1 : -1;
    if (sel_is_disabled(e) || el_has(e, A_readonly) ||
        (input && type_in(e, "|hidden|reset|button|")))
        return -1;
    for (const Node* p = e->n.parent; p; p = p->parent)
        if (el_is(p, T_datalist))
            return -1;
    if (requiredness(e) == 1) {
        if (input && type_in(e, "|checkbox|radio|")) {
            if (!checked(e))
                return 0;
        } else if (e->tag == T_select) {
            const Element* pick = NULL;
            for (Node* n = e->n.first; n; n = node_next(n, &e->n)) {
                if (!el_is(n, T_option))
                    continue;
                if (el_has((Element*)n, A_selected))
                    pick = (Element*)n;
                else if (!pick && !el_has(e, A_multiple) && !sel_is_disabled((Element*)n))
                    pick = (Element*)n;
            }
            if (!pick || (el_has(pick, A_value) && !attr_ns_none(pick, A_value).n))
                return 0;
        } else if (control_empty(e))
            return 0;
    }
    return in_range(e) != 0;
}

/**
 * Report whether :user-valid or :user-invalid matches.
 * @param e (const Element*)
 * @param want_valid (bool)
 * @return (bool)
 */
static bool user_validity(const Element* e, bool want_valid) {
    int h = hook(e, want_valid ? SEL_Q_USER_VALID : SEL_Q_USER_INVALID);
    return h >= 0 ? h : !want_valid && (e->state & EL_USER_INVALID);
}

/**
 * Report whether an element is a hyperlink.
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_link(const Element* e) {
    if (e->ns == NS_HTML)
        return (e->tag == T_a || e->tag == T_area) && el_has(e, A_href);
    if (e->ns != NS_SVG || e->tag != T_a)
        return false;
    for (size_t i = 0; i < e->attrs.n; i++)
        if (e->attrs.p[i].local == A_href &&
            (e->attrs.p[i].ns == NS_NONE || e->attrs.p[i].ns == NS_XLINK))
            return true;
    return false;
}

/**
 * Report whether :defined matches; only undefined custom elements fail.
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_defined(const Element* e) {
    if (e->ns != NS_HTML || e->n.defined)
        return true;
    if (el_has(e, A_is))
        return false;
    static const char* const reserved[] = {"annotation-xml", "color-profile", "font-face",
                                           "font-face-src",  "font-face-uri", "font-face-format",
                                           "font-face-name", "missing-glyph"};
    Str t                               = atom_str(e->tag);
    if (str_find_ch(t, '-') < 0 || t.p[0] < 'a' || t.p[0] > 'z')
        return true;
    for (size_t i = 0; i < ARRAY_LEN(reserved); i++)
        if (str_eq(t, str_c(reserved[i])))
            return true;
    return false;
}

/**
 * Report whether :open matches details, dialog or a control showing its picker.
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_open(const Element* e) {
    if (el_is(&e->n, T_details) || el_is(&e->n, T_dialog))
        return el_has(e, A_open);
    return (el_is(&e->n, T_select) || el_is(&e->n, T_input)) && e->state & EL_OPEN;
}

/**
 * Return the level of an HTML heading, or 0 for other elements.
 * @param e (const Element*)
 * @return (int)
 */
static int heading_level(const Element* e) {
    if (e->ns != NS_HTML)
        return 0;
    switch (e->tag) {
    case T_h1:
        return 1;
    case T_h2:
        return 2;
    case T_h3:
        return 3;
    case T_h4:
        return 4;
    case T_h5:
        return 5;
    case T_h6:
        return 6;
    default:
        return 0;
    }
}

/**
 * Report whether two elements have the same name and namespace.
 * @param a (const Element*)
 * @param b (const Element*)
 * @return (bool)
 */
static bool same_type(const Element* a, const Element* b) {
    return a->tag == b->tag && a->ns == b->ns && a->ns_other == b->ns_other;
}

static bool match_list(SelCtx* x, const SelList* l, Element* e, u32* spec);

/**
 * 1-based position among siblings (from the end when last), of the same type, or matching `of`. e
 * itself is known to qualify.
 * @param x (SelCtx*)
 * @param e (Element*)
 * @param last (bool)
 * @param type (bool)
 * @param of (const SelList*)
 * @return (int)
 */
static int nth_index(SelCtx* x, Element* e, bool last, bool type, const SelList* of) {
    int idx = 1, steps = 0;
    const Element* s = e;
    if (!of) {
        for (; steps < 48 && (s = last ? next_el(s) : prev_el(s)); steps++)
            if (!type || same_type(s, e))
                idx++;
        if (!s)
            return idx;
    }
    u64 k = of     ? ctx_key(x, last ? MK_NTH_LAST : MK_NTH)
            : type ? last ? MK_TYPE_LAST : MK_TYPE
            : last ? MK_NTH_LAST
                   : MK_NTH;
    if (memo_get(x->cache, e, of, k, &idx))
        return idx;
    s = e;
    for (const Element* t; (t = last ? next_el(s) : prev_el(s));)
        s = t;
    idx             = 0;
    const void* run = s;
    for (; s; s = last ? prev_el(s) : next_el(s)) {
        if (of && !match_list(x, of, (Element*)s, NULL))
            continue;
        i32 n = ++idx;
        if (type) {
            u64 tk = (u64)MK_TYPE_COUNT | (u64)last << 7 | (u64)s->ns << 8 | (u64)s->tag << 16;
            const void* k2 = (const void*)(uintptr_t)(s->ns_other + 1);
            if (!memo_get(x->cache, run, k2, tk, &n))
                n = 0;
            memo_put(x->cache, run, k2, tk, ++n);
        }
        memo_put(x->cache, s, of, k, n);
    }
    return memo_get(x->cache, e, of, k, &idx) ? idx : 1;
}

/**
 * Report whether a position, counted from 1, satisfies An+B.
 * @param s (const SelSimple*)
 * @param idx (int)
 * @return (bool)
 */
static bool nth_matches(const SelSimple* s, int idx) {
    i64 d = (i64)idx - s->b;
    return s->a ? d % s->a == 0 && d / s->a >= 0 : d == 0;
}

/**
 * Report whether :empty matches: no child elements and no text.
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_empty(const Element* e) {
    for (const Node* n = e->n.first; n; n = n->next)
        if (n->type == NODE_ELEMENT || (is_text(n) && as_text((Node*)n)->data.n))
            return false;
    return true;
}

/**
 * Flattened slotted nodes.
 * @param x (SelCtx*)
 * @param slot (Element*)
 * @param of (const SelList*)
 * @param top (bool)
 * @param depth (int)
 * @return (bool)
 */
static bool any_slotted(SelCtx* x, Element* slot, const SelList* of, bool top, int depth) {
    if (depth > 64)
        return false;
    for (Node* n = flat_first(&slot->n); n; n = flat_next(n)) {
        if (top && n->parent == &slot->n)
            return false;
        if (shadow_slot(n)) {
            if (any_slotted(x, (Element*)n, of, false, depth + 1))
                return true;
        } else if (of ? is_el(n) && match_list(x, of, (Element*)n, NULL) : is_el(n) || is_text(n))
            return true;
    }
    return false;
}

typedef enum { M_YES, M_LOCAL, M_SIBLINGS, M_NEVER } Verdict;

static Verdict match_from(SelCtx* x, const SelComplex* c, int i, Element* e);
static bool match_compound(SelCtx* x, const SelCompound* cp, Element* e);
static bool has_of(SelCtx* x, const SelList* l, Element* e);

/**
 * Match :has() and note on the element that its style may depend on the answer.
 * @param x (SelCtx*)
 * @param l (const SelList*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_has(SelCtx* x, const SelList* l, Element* e) {
    e->n.has_tested = 1;
    return has_of(x, l, e);
}

static Featureless host_compound(SelCtx* x, const SelCompound* cp);

/**
 * The shadow host as seen from inside: three-valued, because :not() of something it can never match
 * does not match either.
 * @param x (SelCtx*)
 * @param l (const SelList*)
 * @return (Featureless)
 */
static Featureless host_list(SelCtx* x, const SelList* l) {
    Featureless r = FL_NEVER;
    for (int i = 0; i < l->n && r != FL_TRUE; i++) {
        if (!l->v[i].ncomp || l->v[i].pseudo)
            continue;
        Featureless f = host_compound(x, &l->v[i].comp[0]);
        if (f == FL_TRUE && l->v[i].ncomp > 1)
            f = FL_FALSE;
        r = MAX(r, f);
    }
    return r;
}

/**
 * Match a list against an element as if seen from outside the shadow tree.
 * @param x (SelCtx*)
 * @param l (const SelList*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_as_element(SelCtx* x, const SelList* l, Element* e) {
    Element* host = x->host;
    x->host       = NULL;
    bool ok       = match_list(x, l, e, NULL);
    x->host       = host;
    return ok;
}

/**
 * Match a simple selector against the featureless shadow host.
 * @param x (SelCtx*)
 * @param s (const SelSimple*)
 * @return (Featureless)
 */
static Featureless host_simple(SelCtx* x, const SelSimple* s) {
    if (s->type == SS_NEST) {
        const Selector* parent = x->nest;
        if (!parent)
            return FL_NEVER;
        i32 v;
        u64 k = ctx_key(x, MK_NEST_HOST);
        if (memo_get(x->cache, parent, x->host, k, &v))
            return (Featureless)v;
        x->nest       = parent->parent;
        Featureless f = host_list(x, &parent->l);
        x->nest       = parent;
        memo_put(x->cache, parent, x->host, k, f);
        return f;
    }
    if (s->type != SS_PSEUDO)
        return FL_NEVER;
    switch (s->pc) {
    case PC_HOST:
        return FL_TRUE;
    case PC_HOST_FN:
        return match_as_element(x, &s->list, x->host) ? FL_TRUE : FL_FALSE;
    case PC_HOST_CONTEXT:
        for (Node* n = &x->host->n; n; n = n->parent ? n->parent : (Node*)sel_shadow_host(n))
            if (is_el(n) && match_as_element(x, &s->list, (Element*)n))
                return FL_TRUE;
        return FL_FALSE;
    case PC_HAS:
        return match_has(x, &s->list, x->host) ? FL_TRUE : FL_FALSE;
    case PC_IS:
    case PC_WHERE:
        return host_list(x, &s->list);
    case PC_NOT: {
        Featureless f = host_list(x, &s->list);
        return f == FL_NEVER ? f : f == FL_TRUE ? FL_FALSE : FL_TRUE;
    }
    default:
        return FL_NEVER;
    }
}

/**
 * Match a compound against the shadow host; it must name the host in some way.
 * @param x (SelCtx*)
 * @param cp (const SelCompound*)
 * @return (Featureless)
 */
static Featureless host_compound(SelCtx* x, const SelCompound* cp) {
    bool strong = false, all = true;
    if (x->depth > MAX_DEPTH)
        return FL_NEVER;
    x->depth++;
    for (int i = 0; i < cp->n; i++) {
        Featureless f = host_simple(x, &cp->s[i]);
        if (f == FL_NEVER) {
            x->depth--;
            return f;
        }
        strong |= !(cp->s[i].type == SS_PSEUDO && cp->s[i].pc == PC_HAS);
        all &= f == FL_TRUE;
    }
    x->depth--;
    return !strong ? FL_NEVER : all ? FL_TRUE : FL_FALSE;
}

/**
 * Report whether :scope matches: the scoping root, or the root element without one.
 * @param x (const SelCtx*)
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_scope(const SelCtx* x, const Element* e) {
    if (x->scope && x->scope->type == NODE_ELEMENT)
        return &e->n == x->scope;
    return !x->host && e->n.parent && e->n.parent->type == NODE_DOCUMENT &&
           (!x->scope || x->scope->type == NODE_DOCUMENT);
}

/**
 * Match `&` against the selector list of the parent rule.
 * @param x (SelCtx*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_nest(SelCtx* x, Element* e) {
    const Selector* parent = x->nest;
    if (!parent)
        return is_scope(x, e);
    i32 v;
    u64 k     = 0;
    bool memo = parent->uses_nesting && parent->parent;
    if (memo) {
        k = ctx_key(x, MK_NEST);
        if (memo_get(x->cache, parent, e, k, &v))
            return v;
    }
    x->nest = parent->parent;
    v       = match_list(x, &parent->l, e, NULL);
    x->nest = parent;
    if (memo)
        memo_put(x->cache, parent, e, k, v);
    return v;
}

/**
 * Test a pseudo-class after a pseudo-element, as in ::before:hover, against the state of the
 * latter.
 * @param x (SelCtx*)
 * @param s (const SelSimple*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_on_pseudo(SelCtx* x, const SelSimple* s, Element* e) {
    switch (s->pc) {
    case PC_IS:
    case PC_WHERE:
    case PC_NOT: {
        bool any = false;
        for (int i = 0; i < s->list.n && !any; i++)
            any = s->list.v[i].ncomp == 1 && match_compound(x, &s->list.v[i].comp[0], e);
        return any != (s->pc == PC_NOT);
    }
    case PC_HOVER:
        return x->pseudo_state & EL_HOVER;
    case PC_ACTIVE:
        return x->pseudo_state & EL_ACTIVE;
    case PC_FOCUS:
        return x->pseudo_state & EL_FOCUS;
    case PC_FOCUS_VISIBLE:
        return x->pseudo_state & EL_FOCUS_VISIBLE;
    case PC_FOCUS_WITHIN:
        return x->pseudo_state & (EL_FOCUS_WITHIN | EL_FOCUS);
    case PC_ENABLED:
        return true;
    case PC_ONLY_CHILD:
        return x->pseudo_el && !x->pseudo_el->n.prev && !x->pseudo_el->n.next;
    default:
        return false;
    }
}

/**
 * Report whether an element is the root of a document in which a view transition is active.
 * @param e (const Element*)
 * @return (bool)
 */
static bool in_transition(const Element* e) {
    return e->n.doc->in_transition && e->n.parent == &e->n.doc->n;
}

/**
 * Report whether the active view transition has one of the types a selector names, if it names any.
 * @param e (const Element*)
 * @param s (const SelSimple*)
 * @return (bool)
 */
static bool has_transition_type(const Element* e, const SelSimple* s) {
    const Document* d = e->n.doc;
    if (s->pc == PC_TRANSITION)
        return true;
    for (int i = 0; i < d->ntransition_types; i++)
        for (int k = 0; k < s->nargs; k++)
            if (d->transition_types[i] == s->args[k])
                return true;
    return false;
}

/**
 * Return the bits of Element.state any of which makes a pseudo-class match; 0 for those that are
 * about something else.
 * @param pc (u8) a PseudoClass
 * @return (u32)
 */
u32 sel_state_bits(u8 pc) {
    static const u32 bits[] = {[PC_HOVER]         = EL_HOVER,
                               [PC_ACTIVE]        = EL_ACTIVE,
                               [PC_FOCUS]         = EL_FOCUS,
                               [PC_FOCUS_VISIBLE] = EL_FOCUS_VISIBLE,
                               [PC_FOCUS_WITHIN]  = EL_FOCUS_WITHIN,
                               [PC_TARGET]        = EL_TARGET,
                               [PC_FULLSCREEN]    = EL_FULLSCREEN,
                               [PC_MODAL]         = EL_MODAL,
                               [PC_TOP_DIALOG]    = EL_MODAL | EL_LEAVING,
                               [PC_POPOVER_OPEN]  = EL_POPOVER_OPEN,
                               [PC_AUTOFILL]      = EL_AUTOFILL};
    return pc < ARRAY_LEN(bits) ? bits[pc] : 0;
}

/**
 * Match a pseudo-class against an element, or the pseudo-element being matched.
 * @param x (SelCtx*)
 * @param s (const SelSimple*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_pseudo(SelCtx* x, const SelSimple* s, Element* e) {
    if (x->on_pseudo)
        return match_on_pseudo(x, s, e);
    switch ((PseudoClass)s->pc) {
    case PC_ROOT:
        return e->n.parent && e->n.parent->type == NODE_DOCUMENT;
    case PC_EMPTY:
        return is_empty(e);
    case PC_SCOPE:
        return is_scope(x, e);
    case PC_FIRST_CHILD:
        return !prev_el(e);
    case PC_LAST_CHILD:
        return !next_el(e);
    case PC_ONLY_CHILD:
        return !prev_el(e) && !next_el(e);
    case PC_FIRST_OF_TYPE:
        return nth_index(x, e, false, true, NULL) == 1;
    case PC_LAST_OF_TYPE:
        return nth_index(x, e, true, true, NULL) == 1;
    case PC_ONLY_OF_TYPE:
        return nth_index(x, e, false, true, NULL) == 1 && nth_index(x, e, true, true, NULL) == 1;
    case PC_NTH_CHILD:
    case PC_NTH_LAST_CHILD:
        if (s->has_of && !match_list(x, &s->list, e, NULL))
            return false;
        return (s->a == 1 && s->b <= 1) ||
               nth_matches(s, nth_index(x, e, s->pc == PC_NTH_LAST_CHILD, false,
                                        s->has_of ? &s->list : NULL));
    case PC_NTH_OF_TYPE:
    case PC_NTH_LAST_OF_TYPE:
        return nth_matches(s, nth_index(x, e, s->pc == PC_NTH_LAST_OF_TYPE, true, NULL));
    case PC_IS:
    case PC_WHERE:
        return match_list(x, &s->list, e, NULL);
    case PC_NOT:
        return !match_list(x, &s->list, e, NULL);
    case PC_HAS:
        return match_has(x, &s->list, e);
    case PC_HOST:
    case PC_HOST_FN:
    case PC_HOST_CONTEXT:
        return false;
    case PC_HAS_SLOTTED:
        return shadow_slot(&e->n) && any_slotted(x, e, NULL, true, 0);
    case PC_HAS_SLOTTED_FN:
        return shadow_slot(&e->n) && any_slotted(x, e, &s->list, true, 0);
    case PC_LANG: {
        Str l = element_lang(e);
        for (int i = 0; i < s->nargs; i++)
            if (lang_matches(atom_str(s->args[i]), l))
                return true;
        return false;
    }
    case PC_DIR: {
        Str d    = atom_str(s->args[0]);
        bool rtl = str_eq(d, S("rtl"));
        return (rtl || str_eq(d, S("ltr"))) && sel_dir_is_rtl(e) == rtl;
    }
    case PC_HEADING:
        return heading_level(e);
    case PC_HEADING_FN: {
        int h = heading_level(e);
        for (int i = 0; h && i < s->nargs; i++)
            if (s->ints[i] == h)
                return true;
        return false;
    }
    case PC_STATE:
        return sel_hooks.custom_state && sel_hooks.custom_state(sel_hooks.ud, e, s->args[0]);
    case PC_DEFINED:
        return is_defined(e);
    case PC_LINK:
        return is_link(e) && !(x->visited == SEL_VISITED_STATE && e->state & EL_VISITED);
    case PC_ANY_LINK:
        return is_link(e);
    case PC_VISITED:
        return x->visited == SEL_VISITED_STATE && e->state & EL_VISITED && is_link(e);
    case PC_OPEN:
        return is_open(e);
    case PC_ENABLED:
        return can_disable(e) && !sel_is_disabled(e);
    case PC_DISABLED:
        return sel_is_disabled(e);
    case PC_READ_WRITE:
        return read_write(e);
    case PC_READ_ONLY:
        return !read_write(e);
    case PC_PLACEHOLDER_SHOWN:
        return placeholder_shown(e);
    case PC_DEFAULT:
        return is_default(x, e);
    case PC_CHECKED:
        return checked(e);
    case PC_INDETERMINATE:
        return indeterminate(x, e);
    case PC_VALID:
        return validity(e) == 1;
    case PC_INVALID:
        return validity(e) == 0;
    case PC_IN_RANGE: {
        int h = hook(e, SEL_Q_IN_RANGE);
        return h >= 0 ? h : in_range(e) == 1;
    }
    case PC_OUT_OF_RANGE: {
        int h = hook(e, SEL_Q_OUT_OF_RANGE);
        return h >= 0 ? h : in_range(e) == 0;
    }
    case PC_REQUIRED:
        return requiredness(e) == 1;
    case PC_OPTIONAL:
        return requiredness(e) == 0;
    case PC_USER_VALID:
        return user_validity(e, true);
    case PC_USER_INVALID:
        return user_validity(e, false);
    case PC_PLAYING:
        return hook(e, SEL_Q_PLAYING) == 1;
    case PC_PAUSED:
        return hook(e, SEL_Q_PAUSED) == 1;
    case PC_SEEKING:
        return hook(e, SEL_Q_SEEKING) == 1;
    case PC_BUFFERING:
        return hook(e, SEL_Q_BUFFERING) == 1;
    case PC_STALLED:
        return hook(e, SEL_Q_STALLED) == 1;
    case PC_MUTED:
        return hook(e, SEL_Q_MUTED) == 1;
    case PC_VOLUME_LOCKED:
        return hook(e, SEL_Q_VOLUME_LOCKED) == 1;
    case PC_TRANSITION:
    case PC_TRANSITION_TYPE:
        return in_transition(e) && has_transition_type(e, s);
    default:
        return e->state & sel_state_bits(s->pc);
    }
}

/**
 * Report whether an element has the class of a selector, ignoring case in quirks mode.
 * @param e (const Element*)
 * @param s (const SelSimple*)
 * @param quirks (bool)
 * @return (bool)
 */
static bool has_atom(const Element* e, const SelSimple* s, bool quirks) {
    if (!quirks) {
        for (int i = 0; i < e->nclasses; i++)
            if (e->classes[i] == s->name)
                return true;
        return false;
    }
    for (int i = 0; i < e->nclasses; i++)
        if (sel_lower(e->classes[i]) == s->low)
            return true;
    return false;
}

/**
 * Match one simple selector against an element.
 * @param x (SelCtx*)
 * @param s (const SelSimple*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_simple(SelCtx* x, const SelSimple* s, Element* e) {
    switch (s->type) {
    case SS_TAG:
        if (e->tag != (html_in_html(e) ? s->low : s->name))
            return false;
        break;
    case SS_ANY:
        break;
    case SS_ID:
        return x->quirks ? e->id && sel_lower(e->id) == s->low : e->id == s->name;
    case SS_CLASS:
        return has_atom(e, s, x->quirks);
    case SS_ATTR:
        return attr_matches(s, e);
    case SS_PSEUDO:
        return match_pseudo(x, s, e);
    case SS_NEST:
        return match_nest(x, e);
    case SS_SLOTTED:
        return match_list(x, &s->list, e, NULL);
    case SS_PART:
        return true;
    case SS_ANCHOR:
        return e == x->has_anchor;
    }
    return s->nsm == NSM_ANY || (s->nsm == NSM_NULL ? e->ns == NS_NONE : el_ns_uri(e) == s->uri);
}

/**
 * Match all simple selectors of a compound, the cheap ones first.
 * @param x (SelCtx*)
 * @param cp (const SelCompound*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_compound(SelCtx* x, const SelCompound* cp, Element* e) {
    if (cp->bare_hover && x->quirks && !x->on_pseudo && !is_link(e))
        return false;
    if (LIKELY(!cp->heavy)) {
        for (int i = 0; i < cp->n; i++)
            if (!match_simple(x, &cp->s[i], e))
                return false;
        return true;
    }
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < cp->n; i++) {
            const SelSimple* s = &cp->s[i];
            if ((s->type == SS_NEST || s->list.n) == (pass == 1) && !match_simple(x, s, e))
                return false;
        }
    return true;
}

typedef VEC(Atom) AtomVec;

/**
 * Append the words of a space-separated list as atoms.
 * @param v (Str)
 * @param out (AtomVec*)
 * @return (void)
 */
static void split_ws(Str v, AtomVec* out) {
    for (size_t i = 0; i < v.n;) {
        while (i < v.n && ch_ws(v.p[i]))
            i++;
        size_t j = i;
        while (j < v.n && !ch_ws(v.p[j]))
            j++;
        if (j > i)
            vec_push(out, atom(str_n(v.p + i, j - i)));
        i = j;
    }
}

/**
 * Report whether a list contains an atom.
 * @param v (const AtomVec*)
 * @param a (Atom)
 * @return (bool)
 */
static bool atoms_have(const AtomVec* v, Atom a) {
    for (size_t i = 0; i < v->n; i++)
        if (v->p[i] == a)
            return true;
    return false;
}

/**
 * Append the names under which an exportparts attribute passes on the parts `in`.
 * @param spec (Str)
 * @param in (const AtomVec*)
 * @param out (AtomVec*)
 * @return (void)
 */
static void forward_parts(Str spec, const AtomVec* in, AtomVec* out) {
    for (size_t i = 0; i <= spec.n;) {
        size_t j = i;
        while (j < spec.n && spec.p[j] != ',')
            j++;
        Str item = str_trim(str_sub(spec, i, j)), inner = item, outer = item;
        ptrdiff_t k = str_find_ch(item, ':');
        if (k >= 0) {
            inner = str_trim(str_sub(item, 0, (size_t)k));
            outer = str_trim(str_sub(item, (size_t)k + 1, item.n));
        }
        Atom a = inner.n && outer.n ? atom_find(inner) : 0, b = a ? atom(outer) : 0;
        if (a && atoms_have(in, a) && !atoms_have(out, b))
            vec_push(out, b);
        i = j + 1;
    }
}

/**
 * Match ::part() and what precedes it, through exportparts up to the scope's tree.
 * @param x (SelCtx*)
 * @param c (const SelComplex*)
 * @param i (int)
 * @param e (Element*)
 * @return (Verdict)
 */
static Verdict match_part(SelCtx* x, const SelComplex* c, int i, Element* e) {
    AtomVec names = {0}, next = {0};
    Verdict r = M_NEVER;
    split_ws(attr_ns_none(e, A_part), &names);
    for (Element* in = e; names.n;) {
        Element* h = sel_shadow_host(node_root(&in->n));
        if (!h)
            break;
        Node* hr = node_root(&h->n);
        if (h == x->host || (x->host ? sel_shadow_host(hr) == x->host : !hr->is_shadow_root)) {
            const SelSimple* s = &c->comp[i].s[0];
            bool all           = true;
            for (int j = 0; j < s->nargs && all; j++)
                all = atoms_have(&names, s->args[j]);
            if (all)
                r = match_from(x, c, i + 1, h);
            break;
        }
        next.n = 0;
        forward_parts(attr_ns_none(h, A_exportparts), &names, &next);
        AtomVec t = names;
        names     = next;
        next      = t;
        in        = h;
    }
    vec_free(&names);
    vec_free(&next);
    return r;
}

/**
 * Match what precedes ::slotted() against the slot of this scope that `e` is in.
 * @param x (SelCtx*)
 * @param c (const SelComplex*)
 * @param i (int)
 * @param e (Element*)
 * @return (Verdict)
 */
static Verdict match_slotted(SelCtx* x, const SelComplex* c, int i, Element* e) {
    if (!x->host || shadow_slot(&e->n))
        return M_NEVER;
    for (Element* s = slot_assigned(&e->n); s; s = slot_assigned(&s->n))
        if (sel_shadow_host(node_root(&s->n)) == x->host)
            return match_from(x, c, i + 1, s);
    return M_NEVER;
}

/**
 * Matches compounds i.. of c with compound i at e. The verdicts keep backtracking polynomial.
 * @param x (SelCtx*)
 * @param c (const SelComplex*)
 * @param i (int)
 * @param e (Element*)
 * @return (Verdict)
 */
static Verdict match_from(SelCtx* x, const SelComplex* c, int i, Element* e) {
    const SelCompound* cp = &c->comp[i];
    x->has_work++;
    if (UNLIKELY(e == x->host) && !(cp->n && cp->s[0].type == SS_ANCHOR))
        return host_compound(x, cp) == FL_TRUE && cp->comb == COMB_NONE ? M_YES : M_LOCAL;
    if (!match_compound(x, cp, e))
        return M_LOCAL;
    if (cp->comb == COMB_NONE)
        return M_YES;
    if (x->depth > MAX_DEPTH || (x->has_limit && x->has_work > x->has_limit))
        return M_NEVER;
    x->depth++;
    Verdict r  = M_NEVER;
    Element* p = e;
    switch (cp->comb) {
    case COMB_DESC:
        while ((p = up(x, p))) {
            r = match_from(x, c, i + 1, p);
            if (r == M_YES || r == M_NEVER)
                break;
        }
        if (r != M_YES)
            r = M_NEVER;
        break;
    case COMB_CHILD:
        if ((p = up(x, e))) {
            r = match_from(x, c, i + 1, p);
            if (r == M_LOCAL)
                r = M_SIBLINGS;
        }
        break;
    case COMB_ADJ:
        r = (p = prev_el(e)) ? match_from(x, c, i + 1, p) : M_SIBLINGS;
        break;
    case COMB_SIB:
        r = M_SIBLINGS;
        while ((p = prev_el(p))) {
            r = match_from(x, c, i + 1, p);
            if (r != M_LOCAL)
                break;
        }
        if (r == M_LOCAL)
            r = M_SIBLINGS;
        break;
    case COMB_SLOTTED:
        r = match_slotted(x, c, i, e);
        break;
    case COMB_PART:
        r = match_part(x, c, i, e);
        break;
    }
    x->depth--;
    return r;
}

/**
 * Match any selector of a list; the highest specificity goes to `*spec` if not NULL.
 * @param x (SelCtx*)
 * @param l (const SelList*)
 * @param e (Element*)
 * @param spec (u32*)
 * @return (bool)
 */
static bool match_list(SelCtx* x, const SelList* l, Element* e, u32* spec) {
    bool any = false;
    if (x->depth > MAX_DEPTH)
        return false;
    x->depth++;
    for (int i = 0; i < l->n; i++) {
        const SelComplex* c = &l->v[i];
        if (!c->ncomp || c->pseudo || (spec && any && c->spec <= *spec))
            continue;
        if (match_from(x, c, 0, e) != M_YES)
            continue;
        any = true;
        if (!spec)
            break;
        *spec = c->spec;
    }
    x->depth--;
    return any;
}

typedef struct HasState {
    int i;
    Element* e;
    u8 how;
} HasState;

/**
 * Find all anchors in a tree that a relative selector of :has() matches, and cache them.
 * @param x (SelCtx*)
 * @param r (const SelComplex*)
 * @param root (Node*)
 * @return (void)
 */
static void index_has(SelCtx* x, const SelComplex* r, Node* root) {
    VEC(HasState) st = {0};
    u64 kh = ctx_key(x, MK_HAS), ks = ctx_key(x, MK_HAS_SEEN);
    for (Node* n = root->type == NODE_ELEMENT ? root : node_next(root, root); n;
         n       = node_next(n, root)) {
        if (n->type != NODE_ELEMENT)
            continue;
        vec_push(&st, (HasState){0, (Element*)n, 0});
        while (st.n) {
            HasState s = vec_pop(&st);
            i32 v;
            u64 k = ks + ((u64)s.i << 12 | (u64)s.how << 8);
            if (s.i) {
                if (memo_get(x->cache, r, s.e, k, &v))
                    continue;
                memo_put(x->cache, r, s.e, k, 1);
            }
            if (s.how) {
                Element* more = s.how == COMB_DESC ? up(x, s.e) : prev_el(s.e);
                if (more)
                    vec_push(&st, (HasState){s.i, more, s.how});
            }
            const SelCompound* cp = &r->comp[s.i];
            if (cp->s && cp->s[0].type == SS_ANCHOR) {
                memo_put(x->cache, r, s.e, kh, 1);
                continue;
            }
            if (s.e == x->host ? host_compound(x, cp) != FL_TRUE || cp->comb == COMB_NONE
                               : !match_compound(x, cp, s.e))
                continue;
            Element* to =
                cp->comb == COMB_DESC || cp->comb == COMB_CHILD ? up(x, s.e) : prev_el(s.e);
            if (to)
                vec_push(&st,
                         (HasState){s.i + 1, to,
                                    cp->comb == COMB_DESC || cp->comb == COMB_SIB ? cp->comb : 0});
        }
    }
    vec_free(&st);
}

/**
 * Tries every element that r could reach from anchor e.
 * @param x (SelCtx*)
 * @param r (const SelComplex*)
 * @param e (Element*)
 * @return (bool)
 */
static bool scan_has(SelCtx* x, const SelComplex* r, Element* e) {
    u8 lead   = r->comp[r->ncomp - 2].comb;
    bool deep = false, sib = false;
    for (int i = 0; i < r->ncomp - 2; i++) {
        u8 c = r->comp[i].comb;
        if (c == COMB_DESC || c == COMB_CHILD)
            deep = true;
        else
            sib = true;
    }
    Node* top = e == x->host ? e->shadow : &e->n;
    if (lead == COMB_DESC || lead == COMB_CHILD) {
        bool all = lead == COMB_DESC || deep;
        for (Node* n = top->first; n; n = all ? node_next(n, top) : n->next) {
            if (n->type == NODE_ELEMENT && match_from(x, r, 0, (Element*)n) == M_YES)
                return true;
            if (x->has_work > x->has_limit)
                return false;
        }
        return false;
    }
    if (e == x->host)
        return false;
    for (Element* s = next_el(e); s; s = lead == COMB_ADJ && !sib ? NULL : next_el(s)) {
        if (match_from(x, r, 0, s) == M_YES)
            return true;
        for (Node* n = deep ? s->n.first : NULL; n; n = node_next(n, &s->n)) {
            if (n->type == NODE_ELEMENT && match_from(x, r, 0, (Element*)n) == M_YES)
                return true;
            if (x->has_work > x->has_limit)
                return false;
        }
        if (x->has_work > x->has_limit)
            return false;
    }
    return false;
}

/**
 * Match :has(), scanning locally until that costs too much, then indexing the whole tree.
 * @param x (SelCtx*)
 * @param l (const SelList*)
 * @param e (Element*)
 * @return (bool)
 */
static bool has_of(SelCtx* x, const SelList* l, Element* e) {
    Element* anchor = x->has_anchor;
    u32 work = x->has_work, limit = x->has_limit;
    bool ok = false;
    if (x->depth > MAX_DEPTH)
        return false;
    u64 k = ctx_key(x, MK_HAS), kw = ctx_key(x, MK_HAS_WORK), ki = ctx_key(x, MK_HAS_INDEXED);
    Node* root = NULL;
    for (int i = 0; i < l->n && !ok; i++) {
        const SelComplex* r = &l->v[i];
        i32 v = 0, spent = 0, indexed = 0;
        if (memo_get(x->cache, r, e, k, &v)) {
            ok = v;
            continue;
        }
        if (!root)
            root = e == x->host                          ? e->shadow
                   : e->n.in_document && !e->n.in_shadow ? &e->n.doc->n
                                                         : node_root(&e->n);
        if (memo_get(x->cache, r, root, ki, &indexed))
            continue;
        memo_get(x->cache, r, root, kw, &spent);
        if (spent < HAS_LOCAL_WORK) {
            x->has_anchor = e;
            x->has_work   = 0;
            x->has_limit  = HAS_LOCAL_WORK;
            v             = scan_has(x, r, e);
            bool gave_up  = !v && x->has_work > x->has_limit;
            memo_put(x->cache, r, root, kw,
                     gave_up ? HAS_LOCAL_WORK : spent + (i32)x->has_work + 1);
            if (!gave_up) {
                memo_put(x->cache, r, e, k, v);
                ok = v;
                continue;
            }
        }
        x->has_anchor = NULL;
        x->has_work   = 0;
        x->has_limit  = 0;
        index_has(x, r, root);
        memo_put(x->cache, r, root, ki, 1);
        ok = memo_get(x->cache, r, e, k, &v) && v;
    }
    x->has_anchor = anchor;
    x->has_work   = work;
    x->has_limit  = limit;
    return ok;
}

/**
 * Report whether a selector is for the pseudo-element the context asks for.
 * @param c (const SelComplex*)
 * @param x (SelCtx*)
 * @param e (Element*)
 * @return (bool)
 */
static bool match_pe(const SelComplex* c, SelCtx* x, Element* e) {
    if (x->pseudo == SPE_ANY)
        return true;
    if (LIKELY(c->pseudo == x->pseudo && c->pseudo_of == x->pseudo_of && !c->pseudo_state &&
               !c->pseudo_arg && !c->npseudo_classes))
        return true;
    if (c->pseudo != x->pseudo || c->pseudo_of != x->pseudo_of ||
        (c->pseudo_arg && c->pseudo_arg != x->pseudo_arg))
        return false;
    for (int i = 0; i < c->npseudo_classes; i++)
        if (!x->pseudo_el || !el_has_class(x->pseudo_el, c->pseudo_classes[i]))
            return false;
    if (!c->pseudo_state)
        return true;
    x->on_pseudo = true;
    bool ok      = match_compound(x, c->pseudo_state, e);
    x->on_pseudo = false;
    return ok;
}

/**
 * Match a complex selector, including its pseudo-element, in a context.
 * @param c (const SelComplex*)
 * @param e (Element*)
 * @param x (SelCtx*)
 * @return (bool)
 */
bool sel_match(const SelComplex* c, Element* e, SelCtx* x) {
    if (!c->ncomp || c->pseudo == SPE_WEBKIT_UNKNOWN ||
        (x->bloom && sel_bloom_rejects(x->bloom, c)) || !match_pe(c, x, e))
        return false;
    x->nest = c->nest;
    if (LIKELY(x->cache))
        return match_from(x, c, 0, e) == M_YES;
    SelCache tmp = {0};
    x->cache     = &tmp;
    bool ok      = match_from(x, c, 0, e) == M_YES;
    x->cache     = NULL;
    free(tmp.ents);
    return ok;
}

/**
 * Match any selector of a rule; the highest specificity goes to `*spec` if not NULL.
 * @param s (const Selector*)
 * @param e (Element*)
 * @param ctx (SelCtx*)
 * @param spec (u32*)
 * @return (bool)
 */
bool sel_match_list(const Selector* s, Element* e, SelCtx* ctx, u32* spec) {
    bool any = false;
    if (spec)
        *spec = 0;
    for (int i = 0; i < s->l.n; i++) {
        const SelComplex* c = &s->l.v[i];
        if (spec && any && c->spec <= *spec)
            continue;
        if (!sel_match(c, e, ctx))
            continue;
        any = true;
        if (!spec)
            break;
        *spec = c->spec;
    }
    return any;
}

/**
 * DOM APIs: no shadow tree leaks out, so ::part() and ::slotted() match nothing.
 * @param at (Node*)
 * @param scope (Node*)
 * @param cache (SelCache*)
 * @return (SelCtx)
 */
static SelCtx dom_ctx(Node* at, Node* scope, SelCache* cache) {
    Node* root = at->in_document && !at->in_shadow ? NULL : node_root(at);
    return (SelCtx){.host   = root ? sel_shadow_host(root) : NULL,
                    .scope  = scope,
                    .cache  = cache,
                    .quirks = at->doc && at->doc->quirks == QUIRKS_YES};
}

/**
 * Match a selector for the DOM methods, where pseudo-elements never match.
 * @param c (const SelComplex*)
 * @param e (Element*)
 * @param x (SelCtx*)
 * @return (bool)
 */
static bool dom_match(const SelComplex* c, Element* e, SelCtx* x) {
    return c->ncomp && !c->pseudo && c->comp[0].comb < COMB_SLOTTED &&
           match_from(x, c, 0, e) == M_YES;
}

/**
 * Report whether an element matches, as Element.matches(); NULL scope is the element.
 * @param s (const Selector*)
 * @param e (Element*)
 * @param scope (Node*)
 * @return (bool)
 */
bool selector_matches(const Selector* s, Element* e, Node* scope) {
    SelCache cache = {0};
    SelCtx x       = dom_ctx(&e->n, scope ? scope : &e->n, &cache);
    bool ok        = false;
    x.nest         = s->parent;
    for (int i = 0; i < s->l.n && !ok; i++)
        ok = dom_match(&s->l.v[i], e, &x);
    free(cache.ents);
    return ok;
}

typedef VEC(Element*) ElVec;

/**
 * Is the whole selector just its index key (.a, #a, div without namespaces)?
 * @param c (const SelComplex*)
 * @param x (const SelCtx*)
 * @return (bool)
 */
static bool only_key(const SelComplex* c, const SelCtx* x) {
    if (c->ncomp != 1 || c->comp[0].n != 1)
        return false;
    const SelSimple* s = &c->comp[0].s[0];
    return (s->type == SS_CLASS || s->type == SS_ID) && (x->quirks || s->name == s->low);
}

/**
 * Answer a query for one id from the index of the document; false when a tree walk has to decide.
 * @param c (const SelComplex*)
 * @param root (Node*)
 * @param first (bool)
 * @param x (SelCtx*)
 * @param out (ElVec*)
 * @return (bool)
 */
static bool query_id(const SelComplex* c, Node* root, bool first, SelCtx* x, ElVec* out) {
    const SelCompound* cp = &c->comp[0];
    Atom id               = 0;
    for (int i = 0; i < cp->n && !id; i++)
        if (cp->s[i].type == SS_ID)
            id = cp->s[i].name;
    if (!id)
        return false;
    Element* e = doc_by_id(root->doc, id);
    if (!e)
        return true;
    if (!first || &e->n == root || !(root->type == NODE_DOCUMENT || node_contains(root, &e->n)) ||
        !dom_match(c, e, x))
        return false;
    vec_push(out, e);
    return true;
}

/**
 * Return the class that the subject of a selector has to have, spelled as it is there; 0 when it
 * may be written in another case, or is one of several.
 * @param c (const SelComplex*)
 * @param x (const SelCtx*)
 * @return (Atom)
 */
static Atom exact_class(const SelComplex* c, const SelCtx* x) {
    if (x->quirks || c->keys[0].kind != SEL_KEY_CLASS)
        return 0;
    for (int i = 0; i < c->comp[0].n; i++)
        if (c->comp[0].s[i].type == SS_CLASS && c->comp[0].s[i].low == c->keys[0].atom)
            return c->comp[0].s[i].name;
    return 0;
}

/**
 * Tell whether an element has a class.
 * @param e (const Element*)
 * @param name (Atom)
 * @return (bool)
 */
static bool has_class(const Element* e, Atom name) {
    for (int i = 0; i < e->nclasses; i++)
        if (e->classes[i] == name)
            return true;
    return false;
}

/**
 * Walk the tree for a selector with one key, matching in full only the elements that have the key.
 * @param c (const SelComplex*)
 * @param root (Node*)
 * @param first (bool)
 * @param x (SelCtx*)
 * @param out (ElVec*)
 * @return (void)
 */
static void query_key(const SelComplex* c, Node* root, bool first, SelCtx* x, ElVec* out) {
    SelKey k         = c->keys[0];
    bool simple      = only_key(c, x);
    const Atom exact = exact_class(c, x);
    for (Node* n = node_next(root, root); n; n = node_next(n, root)) {
        if (n->type != NODE_ELEMENT ||
            !(exact ? has_class((Element*)n, exact) : sel_key_hit(k, (Element*)n)) ||
            !(simple || dom_match(c, (Element*)n, x)))
            continue;
        if (simple && !x->quirks && !match_compound(x, &c->comp[0], (Element*)n))
            continue;
        vec_push(out, (Element*)n);
        if (first)
            break;
    }
}

/**
 * Append the descendants of `root` that match, in tree order; only one if `first`.
 * @param s (const Selector*)
 * @param root (Node*)
 * @param first (bool)
 * @param out (ElVec*)
 * @return (void)
 */
static void query(const Selector* s, Node* root, bool first, ElVec* out) {
    SelCache cache      = {0};
    SelCtx x            = dom_ctx(root, root, &cache);
    x.nest              = s->parent;
    const SelComplex* c = s->l.v;
    if (s->l.n == 1 && c->nkeys == 1 && !c->pseudo) {
        SelKey k = c->keys[0];
        if (k.kind == SEL_KEY_ID && !x.quirks && root->in_document && !root->in_shadow &&
            query_id(c, root, first, &x, out))
            goto done;
        if (k.kind == SEL_KEY_CLASS || k.kind == SEL_KEY_ID || k.kind == SEL_KEY_TAG ||
            k.kind == SEL_KEY_ATTR) {
            query_key(c, root, first, &x, out);
            goto done;
        }
    }
    for (Node* n = node_next(root, root); n; n = node_next(n, root)) {
        if (n->type != NODE_ELEMENT)
            continue;
        for (int i = 0; i < s->l.n; i++) {
            c        = &s->l.v[i];
            bool hit = false;
            for (int j = 0; j < c->nkeys && !hit; j++)
                hit = sel_key_hit(c->keys[j], (Element*)n);
            if (hit && dom_match(c, (Element*)n, &x)) {
                vec_push(out, (Element*)n);
                break;
            }
        }
        if (first && out->n)
            break;
    }
done:
    free(cache.ents);
}

/**
 * Return the first matching descendant in tree order, as querySelector(), or NULL.
 * @param s (const Selector*)
 * @param root (Node*)
 * @return (Element*)
 */
Element* selector_query(const Selector* s, Node* root) {
    ElVec v = {0};
    query(s, root, true, &v);
    Element* e = v.n ? v.p[0] : NULL;
    vec_free(&v);
    return e;
}

/**
 * Call `cb` for each matching descendant in tree order; it may change the tree.
 * @param s (const Selector*)
 * @param root (Node*)
 * @param cb (void (*)(void*, Element*))
 * @param ud (void*)
 * @return (void)
 */
void selector_query_all(const Selector* s, Node* root, void (*cb)(void*, Element*), void* ud) {
    ElVec v = {0};
    query(s, root, false, &v);
    for (size_t i = 0; i < v.n; i++)
        cb(ud, v.p[i]);
    vec_free(&v);
}
