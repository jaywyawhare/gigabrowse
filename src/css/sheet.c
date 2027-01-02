#include "engine.h"
#include "cssc.h"
#include "selector.h"
#include <math.h>

enum { MAX_RULE_DEPTH = 64 };

/**
 * Note a change of a sheet: raise its version, and those importing it, and tell engines.
 * @param s (Sheet*)
 * @return (void)
 */
void sheet_changed(Sheet* s) {
    for (int guard = 0; s && guard < 64; guard++) {
        s->version++;
        for (size_t i = 0; i < s->engines.n; i++)
            engine_sheet_changed(s->engines.p[i]);
        s = s->owner ? s->owner->sheet : NULL;
    }
}

/**
 * Note that a rule kept its place but not its meaning, so that nobody compares it with before.
 * @param s (Sheet*)
 * @return (void)
 */
static void sheet_remade(Sheet* s) {
    int guard = 0;
    for (Sheet* p = s; p && guard < 64; p = p->owner ? p->owner->sheet : NULL, guard++)
        p->remade++;
    sheet_changed(s);
}

/**
 * Make a rule in the sheet's arena; it is not yet in its parent's list.
 * @param s (Sheet*)
 * @param parent (Rule*)
 * @param type (u8)
 * @return (Rule*)
 */
static Rule* rule_new(Sheet* s, Rule* parent, u8 type) {
    Rule* r   = arena_new(&s->a, Rule);
    r->type   = type;
    r->sheet  = s;
    r->parent = parent == &s->root ? NULL : parent;
    return r;
}

/**
 * Give a rule an empty declaration block that takes what its type allows.
 * @param r (Rule*)
 * @return (Decls*)
 */
static Decls* rule_new_decls(Rule* r) {
    Sheet* s = r->sheet;
    Decls* d = decls_new(&s->a, s->base_url, s->quirks ? PF_QUIRK_LEN | PF_QUIRK_COLOR : 0);
    d->rule  = r;
    r->decls = d;
    if (r->type == RULE_FONT_PALETTE_VALUES || r->type == RULE_FONT_FEATURE_VALUES ||
        r->type == RULE_VIEW_TRANSITION || r->type == RULE_FONT_FACE ||
        r->type == RULE_COUNTER_STYLE || r->type == RULE_PROPERTY)
        d->kind = r->type;
    if (r->type == RULE_KEYFRAME || r->type == RULE_PAGE || r->type == RULE_MARGIN ||
        r->type == RULE_POSITION_TRY)
        d->takes = r->type;
    return d;
}

/**
 * Free what a rule and its descendants own; the rules are in the sheet's arena.
 * @param r (Rule*)
 * @return (void)
 */
static void rule_free(Rule* r) {
    for (size_t i = 0; i < r->kids.n; i++)
        rule_free(r->kids.p[i]);
    vec_free(&r->kids);
    vec_free(&r->feats);
    decls_free(r->decls);
    if (r->sel)
        selector_free(r->sel);
    if (r->sel2)
        selector_free(r->sel2);
    if (r->import) {
        r->import->owner = NULL;
        sheet_unref(r->import);
    }
}

/**
 * Take back the last child of a rule and free what it owns.
 * @param parent (Rule*)
 * @return (void)
 */
static void drop_last(Rule* parent) { rule_free(parent->kids.p[--parent->kids.n]); }

/**
 * Return the namespaces of a sheet for the selector parser, borrowed.
 * @param s (const Sheet*)
 * @return (SelNamespaces)
 */
static SelNamespaces ns_of(const Sheet* s) {
    return (SelNamespaces){.has_default = s->ns.has_default,
                           .default_uri = s->ns.default_uri,
                           .n           = (int)s->ns.prefix.n,
                           .prefix      = s->ns.prefix.p,
                           .uri         = s->ns.uri.p};
}

/**
 * The rule whose selector & refers to, and whether selectors here are relative to a style rule or a
 * @scope.
 * @param r (const Rule*)
 * @param ctx (u8*)
 * @return (Selector*)
 */
static Selector* parent_selector(const Rule* r, u8* ctx) {
    for (; r && r != &r->sheet->root; r = r->parent) {
        if (r->type == RULE_STYLE) {
            *ctx = SEL_CTX_NESTED;
            return r->sel;
        }
        if (r->type == RULE_SCOPE) {
            *ctx = SEL_CTX_SCOPE;
            return NULL;
        }
    }
    *ctx = SEL_CTX_TOP;
    return NULL;
}

/**
 * Parse a selector as nested in `parent`; NULL when it is invalid.
 * @param parent (const Rule*)
 * @param s (Sheet*)
 * @param text (Str)
 * @param forgiving (bool)
 * @return (Selector*)
 */
static Selector* parse_sel(const Rule* parent, Sheet* s, Str text, bool forgiving) {
    u8 ctx;
    SelNamespaces ns = ns_of(s);
    SelParseOpts o   = {.forgiving = forgiving, .ns = &ns};
    o.parent         = parent_selector(parent, &ctx);
    o.ctx            = ctx;
    return sel_parse(text, &o);
}

/**
 * Parse the prelude of @scope into its start and end selectors; false when invalid.
 * @param r (Rule*)
 * @param parent (const Rule*)
 * @param prelude (Str)
 * @return (bool)
 */
static bool parse_scope(Rule* r, const Rule* parent, Str prelude) {
    Toks t = {0};
    toks_collect(prelude, &r->sheet->a, false, &t);
    size_t i = 0;
    bool ok  = true;
    for (int k = 0; ok && k < 2 && i < t.n; k++) {
        if (k == 1 || t.p[i].type != TK_LPAREN) {
            if (t.p[i].type != TK_IDENT || t.p[i].kw != KW_to) {
                ok = false;
                break;
            }
            i++;
            k = 1;
        }
        if (i >= t.n || t.p[i].type != TK_LPAREN) {
            ok = false;
            break;
        }
        size_t m = MIN((size_t)t.p[i].match, t.n);
        Str in   = str_sub(prelude, t.p[i].end, m < t.n ? t.p[m].start : prelude.n);
        Selector* x;
        if (k == 0)
            x = parse_sel(parent, r->sheet, in, false);
        else {
            SelNamespaces ns = ns_of(r->sheet);
            SelParseOpts o   = {.ctx = SEL_CTX_SCOPE, .ns = &ns};
            x                = sel_parse(in, &o);
        }
        if (!x) {
            ok = false;
            break;
        }
        bool boxes = false;
        for (int j = 0; j < x->l.n; j++)
            boxes |= x->l.v[j].pseudo != SPE_NONE;
        if (boxes || !x->l.n) {
            selector_free(x);
            ok = false;
            break;
        }
        if (k == 0)
            r->sel = x;
        else
            r->sel2 = x;
        i = m + 1;
    }
    ok = ok && i >= t.n;
    vec_free(&t);
    return ok;
}

/**
 * Parse a keyframe selector into offsets from 0 to 1; false when it is invalid.
 * @param r (Rule*)
 * @param prelude (Str)
 * @return (bool)
 */
static bool parse_keyframe_keys(Rule* r, Str prelude) {
    Toks t = {0};
    toks_collect(prelude, &r->sheet->a, false, &t);
    VEC(f32) k     = {0};
    VEC(u8) ranges = {0};
    bool ok = t.n > 0, named = false;
    for (size_t i = 0; ok && i < t.n; i++) {
        const Tok* x    = &t.p[i];
        const int range = x->type == TK_IDENT ? css_range_named(x->s) : -1;
        if (range >= 0 && ++i < t.n)
            x = &t.p[i];
        if (x->type == TK_PCT && (range >= 0 || (x->num >= 0 && x->num <= 100)))
            vec_push(&k, (f32)(x->num / 100));
        else if (range < 0 && x->type == TK_IDENT && (x->kw == KW_from || x->kw == KW_to))
            vec_push(&k, x->kw == KW_to ? 1 : 0);
        else
            ok = false;
        vec_push(&ranges, (u8)(range + 1));
        named |= range >= 0;
        if (ok && ++i < t.n)
            ok = t.p[i].type == TK_COMMA && i + 1 < t.n;
    }
    if (ok) {
        r->nkeys = (int)k.n;
        r->keys  = arena_array(&r->sheet->a, f32, k.n);
        memcpy(r->keys, k.p, k.n * sizeof(f32));
        u8* in = named ? arena_array(&r->sheet->a, u8, ranges.n) : NULL;
        if (in)
            memcpy(in, ranges.p, ranges.n);
        r->key_ranges = in;
    }
    vec_free(&k);
    vec_free(&ranges);
    vec_free(&t);
    return ok;
}

/**
 * Parse dotted layer names, just one if `one` is set; false when invalid.
 * @param r (Rule*)
 * @param prelude (Str)
 * @param one (bool)
 * @return (bool)
 */
static bool parse_layer_names(Rule* r, Str prelude, bool one) {
    Toks t = {0};
    toks_collect(prelude, &r->sheet->a, false, &t);
    VEC(Atom) v = {0};
    bool ok     = t.n > 0;
    for (size_t i = 0; ok && i < t.n;) {
        Buf b = {0};
        for (;;) {
            if (i >= t.n || t.p[i].type != TK_IDENT || css_is_wide(t.p[i].kw)) {
                ok = false;
                break;
            }
            buf_puts(&b, t.p[i++].s);
            if (i < t.n && t.p[i].type == TK_DELIM && t.p[i].s.p[0] == '.' &&
                !(t.p[i].flags & TF_WS_BEFORE) && i + 1 < t.n &&
                !(t.p[i + 1].flags & TF_WS_BEFORE)) {
                buf_putc(&b, '.');
                i++;
            } else
                break;
        }
        if (ok)
            vec_push(&v, atom(buf_str(&b)));
        buf_free(&b);
        if (i < t.n) {
            if (t.p[i].type != TK_COMMA || ++i >= t.n)
                ok = false;
        }
    }
    if (one && v.n != 1)
        ok = false;
    if (ok) {
        r->nnames = (int)v.n;
        r->names  = arena_array(&r->sheet->a, Atom, v.n);
        memcpy(r->names, v.p, v.n * sizeof(Atom));
    }
    vec_free(&v);
    vec_free(&t);
    return ok;
}

/**
 * Consume a string or url() token at `*i`; false when there is none.
 * @param t (const Toks*)
 * @param i (size_t*)
 * @param url (Str*)
 * @return (bool)
 */
static bool prelude_url(const Toks* t, size_t* i, Str* url) {
    if (*i >= t->n)
        return false;
    const Tok* k = &t->p[*i];
    if (k->type == TK_STR || k->type == TK_URL) {
        *url = k->s;
        ++*i;
        return true;
    }
    if (k->type == TK_FUNC && k->kw == KW_url && *i + 1 < t->n && t->p[*i + 1].type == TK_STR &&
        k->match > *i + 1 && k->match < t->n) {
        Arena a = {0};
        Str mods;
        PS p    = {.t = t->p, .i = (int)*i + 2, .n = (int)k->match, .a = &a};
        bool ok = css_url_modifiers(&p, &mods);
        arena_free(&a);
        if (ok) {
            *url = t->p[*i + 1].s;
            *i   = k->match + 1;
        }
        return ok;
    }
    return false;
}

/**
 * Parse the prelude of @import; false when it has no URL.
 * @param r (Rule*)
 * @param prelude (Str)
 * @return (bool)
 */
static bool parse_import(Rule* r, Str prelude) {
    Sheet* s = r->sheet;
    Toks t   = {0};
    toks_collect(prelude, &s->a, false, &t);
    size_t i = 0;
    bool ok  = prelude_url(&t, &i, &r->prelude);
    if (ok) {
        r->url = css_url_join(s->base_url, r->prelude, &s->a);
        for (bool more = true; more && i < t.n;) {
            const Tok* k = &t.p[i];
            size_t m     = MIN((size_t)k->match, t.n - 1);
            Str in = k->type == TK_FUNC
                         ? str_trim(str_sub(prelude, k->end,
                                            t.p[m].type == TK_RPAREN ? t.p[m].start : prelude.n))
                         : (Str){0};
            more   = false;
            if (!r->has_layer && k->type == TK_IDENT && k->kw == KW_layer) {
                more = r->has_layer = true;
                i++;
            } else if (!r->has_layer && k->type == TK_FUNC && k->kw == KW_layer) {
                if (parse_layer_names(r, in, true))
                    more = r->has_layer = true;
            } else if (!r->supports.p && k->type == TK_FUNC && k->kw == KW_supports) {
                r->supports = in;
                more        = true;
            } else if (!r->scoped && k->type == TK_FUNC && k->kw == KW_scope) {
                more = r->scoped = parse_scope(r, &s->root, in);
                if (!more) {
                    if (r->sel)
                        selector_free(r->sel);
                    if (r->sel2)
                        selector_free(r->sel2);
                    r->sel2 = NULL;
                    more = r->scoped = (r->sel = parse_sel(&s->root, s, in, false)) != NULL;
                }
            }
            if (more && k->type == TK_FUNC)
                i = m + 1;
        }
        r->media = i < t.n ? str_trim(str_sub(prelude, t.p[i].start, prelude.n)) : (Str){"", 0};
        r->cond  = cond_parse_media(r->media, &s->a);
    }
    vec_free(&t);
    return ok;
}

/**
 * Declare the namespace of an @namespace rule in its sheet.
 * @param r (Rule*)
 * @return (void)
 */
static void add_namespace(Rule* r) {
    Sheet* s = r->sheet;
    Atom uri = r->url.n ? atom(r->url) : 0;
    if (!r->name) {
        s->ns.has_default = true;
        s->ns.default_uri = uri;
        return;
    }
    size_t k = 0;
    while (k < s->ns.prefix.n && s->ns.prefix.p[k] != r->name)
        k++;
    if (k < s->ns.prefix.n)
        s->ns.uri.p[k] = uri;
    else {
        vec_push(&s->ns.prefix, r->name);
        vec_push(&s->ns.uri, uri);
    }
}

/**
 * Parse the prelude of @namespace and declare it; false when it is invalid.
 * @param r (Rule*)
 * @param prelude (Str)
 * @return (bool)
 */
static bool parse_namespace(Rule* r, Str prelude) {
    Sheet* s = r->sheet;
    Toks t   = {0};
    toks_collect(prelude, &s->a, false, &t);
    size_t i = 0;
    if (t.n && t.p[0].type == TK_IDENT) {
        r->name = atom(t.p[0].s);
        i       = 1;
    }
    bool ok = prelude_url(&t, &i, &r->url) && i == t.n;
    if (ok)
        add_namespace(r);
    vec_free(&t);
    return ok;
}

/**
 * [ name? [ :left | :right | :first | :blank ]* ]#, without spaces inside.
 * @param text (Str)
 * @param a (Arena*)
 * @param out (Str*)
 * @return (bool)
 */
static bool page_selector(Str text, Arena* a, Str* out) {
    Toks t = {0};
    toks_collect(text, a, false, &t);
    Buf b   = {0};
    bool ok = true;
    for (size_t i = 0; ok && i < t.n; i++) {
        bool any = false;
        if (i)
            buf_puts(&b, S(", "));
        if (t.p[i].type == TK_IDENT) {
            ok = t.p[i].kw != KW_auto && !css_is_wide(t.p[i].kw);
            css_put_ident(&b, t.p[i].s);
            any = true;
            i++;
        }
        while (ok && i < t.n && t.p[i].type == TK_COLON && !(any && t.p[i].flags & TF_WS_BEFORE)) {
            const Tok* u = i + 1 < t.n ? &t.p[i + 1] : NULL;
            ok = u && u->type == TK_IDENT && !(u->flags & TF_WS_BEFORE) &&
                 (u->kw == KW_left || u->kw == KW_right || u->kw == KW_first || u->kw == KW_blank);
            if (ok) {
                buf_putc(&b, ':');
                buf_puts(&b, kw_str(u->kw));
            }
            any = true;
            i += 2;
        }
        ok = ok && any && (i >= t.n || (t.p[i].type == TK_COMMA && i + 1 < t.n));
    }
    vec_free(&t);
    if (ok)
        *out = arena_str(a, buf_str(&b));
    buf_free(&b);
    return ok;
}

typedef struct Order {
    bool past_import, past_namespace;
} Order;

static void parse_children(Rule* parent, Syn* y, int depth, Order* ord);

/**
 * Report whether a rule is a style rule or inside one.
 * @param r (const Rule*)
 * @return (bool)
 */
static bool in_style_rule(const Rule* r) {
    for (; r && r != &r->sheet->root; r = r->parent)
        if (r->type == RULE_STYLE)
            return true;
    return false;
}

/**
 * Report whether a rule is a style or scope rule or inside one.
 * @param r (const Rule*)
 * @return (bool)
 */
static bool in_style(const Rule* r) {
    for (; r && r != &r->sheet->root; r = r->parent)
        if (r->type == RULE_STYLE || r->type == RULE_SCOPE)
            return true;
    return false;
}

/**
 * Parse a block of declarations only, skipping any rules in it.
 * @param r (Rule*)
 * @param y (Syn*)
 * @return (void)
 */
static void parse_decl_block(Rule* r, Syn* y) {
    rule_new_decls(r);
    for (SynItem it; (it = syn_next(y, SYN_BLOCK_DECLS)) != SYN_END;) {
        if (it == SYN_DECL)
            decls_add_parsed(r->decls, y);
        else if (r->type == RULE_PAGE && it == SYN_AT && y->has_block && !str_trim(y->prelude).n &&
                 css_page_box(y->name) >= 0) {
            Rule* k = rule_new(r->sheet, r, RULE_MARGIN);
            k->name = atom_lower(y->name);
            vec_push(&r->kids, k);
            parse_decl_block(k, y);
        } else if (it == SYN_RULE || (it == SYN_AT && y->has_block))
            syn_skip_block(y);
    }
    decls_finish(r->decls);
}

/**
 * Return the value of a rule's descriptor by its lower case name, or NULL.
 * @param r (const Rule*)
 * @param name (Str)
 * @return (const Val*)
 */
static const Val* desc(const Rule* r, Str name) {
    const Decl* d = decls_find(r->decls, PROP_CUSTOM, atom(name));
    return d ? d->v : NULL;
}

static const char* const feature_blocks[] = {"swash",           "stylistic",         "ornaments",
                                             "annotation",      "character-variant", "styleset",
                                             "historical-forms"};

/**
 * Return the serialization of a font family list, copied into arena `a`.
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (Str)
 */
static Str families_text(const Val* v, Arena* a) {
    Buf b = {0};
    val_put(&b, v);
    Str s = arena_str(a, buf_str(&b));
    buf_free(&b);
    return s;
}

/**
 * Return the number of feature values in an @font-feature-values rule.
 * @param r (Rule*)
 * @return (int)
 */
int rule_nfeatures(Rule* r) { return (int)r->feats.n; }

/**
 * Return the name of feature value `i` and its numbers, borrowed from the rule.
 * @param r (Rule*)
 * @param i (int)
 * @param block (int*)
 * @param v (const u32**)
 * @param n (int*)
 * @return (Str)
 */
Str rule_feature(Rule* r, int i, int* block, const u32** v, int* n) {
    const struct FeatureValue* f = &r->feats.p[i];
    *block                       = f->block;
    *v                           = f->v;
    *n                           = f->n;
    return atom_str(f->name);
}

/**
 * Set or replace a named feature value; n 0 removes it.
 * @param r (Rule*)
 * @param block (int)
 * @param name (Str)
 * @param v (const u32*)
 * @param n (int)
 * @return (void)
 */
void rule_feature_set(Rule* r, int block, Str name, const u32* v, int n) {
    const Atom a = atom(name);
    size_t i     = 0;
    while (i < r->feats.n && (r->feats.p[i].block != block || r->feats.p[i].name != a))
        i++;
    if (!n) {
        if (i < r->feats.n)
            vec_remove(&r->feats, i);
        return;
    }
    if (i == r->feats.n)
        vec_push(&r->feats, (struct FeatureValue){.block = (u8)block, .name = a});
    u32* c = arena_array(&r->sheet->a, u32, n);
    memcpy(c, v, sizeof *c * (size_t)n);
    r->feats.p[i].v = c;
    r->feats.p[i].n = n;
}

/**
 * @font-feature-values: blocks of `name: number+`.
 * @param r (Rule*)
 * @param y (Syn*)
 * @return (void)
 */
static void parse_features(Rule* r, Syn* y) {
    rule_new_decls(r);
    for (SynItem it; (it = syn_next(y, SYN_BLOCK_DECLS)) != SYN_END;) {
        if (it == SYN_DECL) {
            decls_add_parsed(r->decls, y);
            continue;
        }
        size_t k = ARRAY_LEN(feature_blocks);
        if (it == SYN_AT && y->has_block && !y->prelude.n)
            for (k = 0;
                 k < ARRAY_LEN(feature_blocks) && !str_ieq(y->name, str_c(feature_blocks[k]));)
                k++;
        if (k == ARRAY_LEN(feature_blocks)) {
            if (it == SYN_RULE || (it == SYN_AT && y->has_block))
                syn_skip_block(y);
            continue;
        }
        for (SynItem d; (d = syn_next(y, SYN_BLOCK_DECLS)) != SYN_END;) {
            if (d == SYN_RULE || (d == SYN_AT && y->has_block))
                syn_skip_block(y);
            const int n = (int)y->value.n, most = k == 4 ? 2 : k == 5 ? 64 : 1;
            u32 v[64];
            bool ok = d == SYN_DECL && !y->bad && !y->important && n > 0 && n <= most;
            for (int i = 0; i < n && ok; i++) {
                const Tok* t = &y->value.p[i];
                ok           = t->type == TK_NUM && t->flags & TF_INT && t->num >= 0;
                if (ok)
                    v[i] = (u32)MIN(t->num, 4294967295.0);
            }
            if (ok)
                rule_feature_set(r, (int)k, y->name, v, n);
        }
    }
    decls_finish(r->decls);
}

/**
 * [ <name>? <condition>? ]#
 * @param r (Rule*)
 * @param pre (Str)
 * @return (bool)
 */
static bool parse_containers(Rule* r, Str pre) {
    Sheet* s = r->sheet;
    Toks t   = {0};
    toks_collect(pre, &s->a, false, &t);
    VEC(struct ContAlt) v = {0};
    bool ok               = t.n > 0;
    for (size_t i = 0; ok && i <= t.n; i++) {
        const size_t from = i;
        for (; i < t.n && t.p[i].type != TK_COMMA; i++)
            if (t.p[i].type == TK_FUNC || t.p[i].type == TK_LPAREN || t.p[i].type == TK_LBRACK ||
                t.p[i].type == TK_LBRACE)
                i = MIN(t.p[i].match, t.n - 1);
        struct ContAlt c = {0};
        ok = i > from && (c.cond = cond_parse_container(
                              str_sub(pre, t.p[from].start, t.p[i - 1].end), &s->a, &c.name));
        if (ok) {
            c.needs = cond_container_needs(c.cond);
            vec_push(&v, c);
        }
    }
    vec_free(&t);
    if (ok) {
        r->nalts = (int)v.n;
        r->alts  = arena_array(&s->a, struct ContAlt, v.n);
        memcpy(r->alts, v.p, v.n * sizeof *v.p);
        r->cond = v.p[0].cond;
        r->name = v.n == 1 ? v.p[0].name : 0;
    }
    vec_free(&v);
    return ok;
}

/**
 * Append a container name and condition.
 * @param b (Buf*)
 * @param c (const struct ContAlt*)
 * @return (void)
 */
static void put_container(Buf* b, const struct ContAlt* c) {
    if (c->name)
        css_put_ident(b, atom_str(c->name));
    const size_t e = b->n;
    if (c->name)
        buf_putc(b, ' ');
    const size_t s = b->n;
    cond_put(b, c->cond);
    if (b->n == s)
        b->n = e;
}

/**
 * Return the number of conditions of an @container rule, 0 for other rules.
 * @param r (Rule*)
 * @return (int)
 */
int rule_nconditions(Rule* r) { return r->type == RULE_CONTAINER ? r->nalts : 0; }

/**
 * Append condition `i` of an @container rule and return its container name.
 * @param r (Rule*)
 * @param i (int)
 * @param query (Buf*)
 * @return (Str)
 */
Str rule_condition_at(Rule* r, int i, Buf* query) {
    cond_put(query, r->alts[i].cond);
    return atom_str(r->alts[i].name);
}

/**
 * Return the syntax descriptor of @property, `*` when it is missing.
 * @param r (const Rule*)
 * @return (Str)
 */
static Str property_syntax(const Rule* r) {
    const Val* v = desc(r, S("syntax"));
    return v ? val_str(v) : S("*");
}

/**
 * Report whether the initial value of @property fits its syntax or is missing.
 * @param r (const Rule*)
 * @return (bool)
 */
static bool initial_ok(const Rule* r) {
    const Val* v = desc(r, S("initial-value"));
    return !v || css_property_initial_ok(property_syntax(r), v->raw->text, r->sheet->base_url);
}

/**
 * `@property --name <type>? [: <value>]?;`, where the type is one component or type( <syntax> ).
 * @param r (Rule*)
 * @param pre (Str)
 * @return (bool)
 */
static bool property_statement(Rule* r, Str pre) {
    Sheet* s = r->sheet;
    Toks t   = {0};
    toks_collect(pre, &s->a, false, &t);
    size_t i = 1;
    bool ok  = t.n && t.p[0].type == TK_IDENT && t.p[0].s.n > 2 && str_starts(t.p[0].s, S("--"));
    if (ok)
        r->name = atom(t.p[0].s);
    Buf q = {0};
    if (ok && i < t.n && t.p[i].type == TK_FUNC && str_ieq(t.p[i].s, S("type"))) {
        const size_t e = t.p[i].match;
        if (e < t.n)
            buf_puts(&q, str_trim(str_sub(pre, t.p[i].end, t.p[e].start)));
        ok = e < t.n && q.n;
        i  = e + 1;
    } else if (ok && i < t.n && t.p[i].type != TK_COLON) {
        const size_t from = i;
        while (i < t.n && t.p[i].type != TK_COLON)
            i++;
        buf_puts(&q, str_trim(str_sub(pre, t.p[from].start, t.p[i - 1].end)));
        ok = q.p[0] == '<' && str_find_ch(buf_str(&q), '|') < 0;
    }
    ok = ok && (!q.n || css_syntax_ok(buf_str(&q))) && (i >= t.n || t.p[i].type == TK_COLON);
    for (size_t k = i; k < t.n && ok; k++)
        ok = !(t.p[k].type == TK_DELIM && t.p[k].s.n == 1 && t.p[k].s.p[0] == '!') &&
             t.p[k].type != TK_SEMI;
    if (ok) {
        rule_new_decls(r);
        if (q.n) {
            Buf str = {0};
            css_put_string(&str, buf_str(&q));
            decls_set(r->decls, S("syntax"), buf_str(&str), false);
            buf_free(&str);
        }
        if (i < t.n) {
            Val* v = arena_new(&s->a, Val);
            v->t   = VT_RAW;
            v->raw = raw_parse(&s->a, str_trim(str_sub(pre, t.p[i].end, pre.n)), s->base_url);
            vec_push(&r->decls->d,
                     (Decl){.prop = PROP_CUSTOM, .custom = ATOM("initial-value"), .v = v});
        }
        decls_finish(r->decls);
        ok = initial_ok(r);
    }
    buf_free(&q);
    vec_free(&t);
    return ok;
}

/**
 * Parse an at-rule without a block; NULL when it is unknown, invalid or out of place.
 * @param parent (Rule*)
 * @param y (Syn*)
 * @param ord (Order*)
 * @return (Rule*)
 */
static Rule* parse_statement(Rule* parent, Syn* y, Order* ord) {
    Sheet* s = parent->sheet;
    bool top = parent == &s->root, nested = in_style_rule(parent);
    u16 kw = kw_id(y->name);
    Rule* r;
    if (kw == KW_layer) {
        r = rule_new(s, parent, RULE_LAYER_STATEMENT);
        return !nested && parse_layer_names(r, y->prelude, false) ? r : NULL;
    }
    if (kw == KW_import && top && !ord->past_import) {
        r = rule_new(s, parent, RULE_IMPORT);
        if (!parse_import(r, y->prelude))
            return NULL;
        r->import_index = (int)s->imports.n;
        vec_push(&s->imports, r);
        return r;
    }
    if (kw == KW_property && !nested) {
        r = rule_new(s, parent, RULE_PROPERTY);
        if (property_statement(r, y->prelude))
            return r;
        rule_free(r);
        return NULL;
    }
    if (kw == KW_namespace && top && !ord->past_namespace) {
        r = rule_new(s, parent, RULE_NAMESPACE);
        if (!parse_namespace(r, y->prelude))
            return NULL;
        ord->past_import = true;
        return r;
    }
    return NULL;
}

/**
 * Return the RULE_* of an at-rule with a block, or -1 when its name is unknown.
 * @param name (Str)
 * @return (int)
 */
static int block_rule_type(Str name) {
    switch (kw_id(name)) {
    case KW_media:
        return RULE_MEDIA;
    case KW_supports:
        return RULE_SUPPORTS;
    case KW_container:
        return RULE_CONTAINER;
    case KW_layer:
        return RULE_LAYER_BLOCK;
    case KW_scope:
        return RULE_SCOPE;
    case KW_starting_style:
        return RULE_STARTING_STYLE;
    case KW_font_face:
        return RULE_FONT_FACE;
    case KW_keyframes:
    case KW__webkit_keyframes:
        return RULE_KEYFRAMES;
    case KW_property:
        return RULE_PROPERTY;
    case KW_counter_style:
        return RULE_COUNTER_STYLE;
    case KW_page:
        return RULE_PAGE;
    case KW_position_try:
        return RULE_POSITION_TRY;
    default:
        return str_ieq(name, S("font-palette-values"))   ? RULE_FONT_PALETTE_VALUES
               : str_ieq(name, S("font-feature-values")) ? RULE_FONT_FEATURE_VALUES
               : str_ieq(name, S("view-transition"))     ? RULE_VIEW_TRANSITION
                                                         : -1;
    }
}

/**
 * Parse the prelude of a rule that takes one name, such as @keyframes; false when it is invalid.
 * @param r (Rule*)
 * @param pre (Str)
 * @return (bool)
 */
static bool parse_rule_name(Rule* r, Str pre) {
    Lex l = lex_new(pre, &r->sheet->a);
    Tok t, u;
    css_lex_next(&l, &t);
    css_lex_next(&l, &u);
    bool ident = t.type == TK_IDENT;
    u16 k      = ident ? kw_id(t.s) : 0;
    if (u.type != TK_EOF || !(ident || (r->type == RULE_KEYFRAMES && t.type == TK_STR)))
        return false;
    if (ident && (!css_valid_custom_ident(k) || k == KW_none))
        return false;
    if ((r->type == RULE_PROPERTY || r->type == RULE_FONT_PALETTE_VALUES ||
         r->type == RULE_POSITION_TRY) &&
        !str_starts(t.s, S("--")))
        return false;
    bool style = r->type == RULE_COUNTER_STYLE && r->sheet->origin != ORIGIN_UA;
    if (style && (k == KW_decimal || k == KW_disc || k == KW_square || k == KW_circle ||
                  k == KW_disclosure_open || k == KW_disclosure_closed))
        return false;
    r->name = style ? counter_name(t.s) : atom(t.s);
    return true;
}

/**
 * Parse the prelude of an at-rule with a block by its type; false when it is invalid there.
 * @param r (Rule*)
 * @param parent (const Rule*)
 * @param pre (Str)
 * @return (bool)
 */
static bool parse_prelude(Rule* r, const Rule* parent, Str pre) {
    Arena* a    = &r->sheet->a;
    bool nested = in_style_rule(parent);
    r->prelude  = pre;
    switch (r->type) {
    case RULE_MEDIA:
        r->cond = cond_parse_media(pre, a);
        return true;
    case RULE_SUPPORTS:
        return (r->cond = cond_parse_supports(pre, a)) != NULL;
    case RULE_CONTAINER:
        return parse_containers(r, pre);
    case RULE_LAYER_BLOCK:
        return !pre.n || parse_layer_names(r, pre, true);
    case RULE_SCOPE:
        return parse_scope(r, parent, pre);
    case RULE_STARTING_STYLE:
        return !pre.n;
    case RULE_FONT_FACE:
    case RULE_VIEW_TRANSITION:
        return !pre.n && !nested;
    case RULE_FONT_FEATURE_VALUES: {
        const Val* fam = nested ? NULL : css_parse_families(pre, a);
        if (fam)
            r->prelude = families_text(fam, a);
        return fam != NULL;
    }
    case RULE_PAGE:
        return !nested && page_selector(pre, a, &r->prelude);
    default:
        return !nested && parse_rule_name(r, pre);
    }
}

/**
 * Parse the keyframes in the block of a rule, skipping invalid ones.
 * @param r (Rule*)
 * @param y (Syn*)
 * @return (void)
 */
static void parse_keyframes(Rule* r, Syn* y) {
    for (SynItem it; (it = syn_next(y, SYN_BLOCK_RULES)) != SYN_END;) {
        if (it == SYN_AT && y->has_block)
            syn_skip_block(y);
        if (it != SYN_RULE)
            continue;
        Rule* k = rule_new(r->sheet, r, RULE_KEYFRAME);
        if (!parse_keyframe_keys(k, y->prelude)) {
            syn_skip_block(y);
            continue;
        }
        parse_decl_block(k, y);
        vec_push(&r->kids, k);
    }
}

/**
 * Parse an at-rule with its block; NULL when it is dropped, its block then skipped.
 * @param parent (Rule*)
 * @param y (Syn*)
 * @param depth (int)
 * @param ord (Order*)
 * @return (Rule*)
 */
static Rule* parse_at(Rule* parent, Syn* y, int depth, Order* ord) {
    if (!y->has_block)
        return depth > MAX_RULE_DEPTH ? NULL : parse_statement(parent, y, ord);
    int type = depth > MAX_RULE_DEPTH ? -1 : block_rule_type(y->name);
    Rule* r  = type < 0 ? NULL : rule_new(parent->sheet, parent, (u8)type);
    if (!r || !parse_prelude(r, parent, y->prelude)) {
        if (r && r->sel)
            selector_free(r->sel);
        if (r && r->sel2)
            selector_free(r->sel2);
        syn_skip_block(y);
        return NULL;
    }
    switch (type) {
    case RULE_FONT_FEATURE_VALUES:
        parse_features(r, y);
        return r;
    case RULE_KEYFRAMES:
        parse_keyframes(r, y);
        return r;
    case RULE_PROPERTY:
        parse_decl_block(r, y);
        if (initial_ok(r))
            return r;
        rule_free(r);
        return NULL;
    case RULE_FONT_FACE:
    case RULE_PAGE:
    case RULE_COUNTER_STYLE:
    case RULE_FONT_PALETTE_VALUES:
    case RULE_VIEW_TRANSITION:
    case RULE_POSITION_TRY:
        parse_decl_block(r, y);
        return r;
    default:
        parse_children(r, y, depth + 1, ord);
        return r;
    }
}

/**
 * Parse a style rule with what is nested in it; NULL when its selector is invalid.
 * @param parent (Rule*)
 * @param y (Syn*)
 * @param depth (int)
 * @param ord (Order*)
 * @return (Rule*)
 */
static Rule* parse_style_rule(Rule* parent, Syn* y, int depth, Order* ord) {
    Sheet* s = parent->sheet;
    if (depth > MAX_RULE_DEPTH) {
        syn_skip_block(y);
        return NULL;
    }
    Rule* r = rule_new(s, parent, RULE_STYLE);
    r->sel  = parse_sel(parent, s, y->prelude, false);
    if (!r->sel) {
        syn_skip_block(y);
        return NULL;
    }
    r->prelude = y->prelude;
    parse_children(r, y, depth + 1, ord);
    return r;
}

/**
 * Contents of a block.
 * @param parent (Rule*)
 * @param y (Syn*)
 * @param depth (int)
 * @param ord (Order*)
 * @return (void)
 */
static void parse_children(Rule* parent, Syn* y, int depth, Order* ord) {
    Sheet* s   = parent->sheet;
    bool style = parent->type == RULE_STYLE, decls_ok = in_style(parent);
    Decls* cur = NULL;
    if (style)
        cur = rule_new_decls(parent);
    for (SynItem it; (it = syn_next(y, parent == &s->root ? SYN_TOP
                                       : decls_ok         ? SYN_BLOCK_DECLS
                                                          : SYN_BLOCK_RULES)) != SYN_END;) {
        if (it == SYN_ERROR)
            continue;
        if (it == SYN_DECL) {
            if (!cur) {
                Rule* nd = rule_new(s, parent, RULE_NESTED_DECLS);
                cur      = rule_new_decls(nd);
                vec_push(&parent->kids, nd);
            }
            decls_add_parsed(cur, y);
            continue;
        }
        if (cur) {
            decls_finish(cur);
            if (cur->rule != parent && !cur->d.n)
                drop_last(parent);
            cur = NULL;
        }
        Rule* r = it == SYN_AT ? parse_at(parent, y, depth, ord)
                               : parse_style_rule(parent, y, depth, ord);
        if (!r)
            continue;
        if (parent == &s->root && r->type != RULE_IMPORT && r->type != RULE_LAYER_STATEMENT) {
            ord->past_import = true;
            if (r->type != RULE_NAMESPACE)
                ord->past_namespace = true;
        }
        vec_push(&parent->kids, r);
    }
    if (cur) {
        decls_finish(cur);
        if (cur->rule != parent && !cur->d.n)
            drop_last(parent);
    }
}

/**
 * Make an empty sheet with one reference, owned by the caller.
 * @param o (Origin)
 * @param quirks (bool)
 * @return (Sheet*)
 */
Sheet* sheet_new(Origin o, bool quirks) {
    css_init();
    Sheet* s      = xcalloc(1, sizeof *s);
    s->refs       = 1;
    s->origin     = (u8)o;
    s->quirks     = quirks;
    s->base_url   = (Str){"", 0};
    s->root.sheet = s;
    return s;
}

/**
 * Append the rules of a C table to a sheet; rules with one media value share an @media.
 * @param s (Sheet*)
 * @param c (const CRule*)
 * @param n (int)
 * @return (void)
 */
void sheet_add_table(Sheet* s, const CRule* c, int n) {
    Rule* media = NULL;
    for (int i = 0; i < n; i++, c++) {
        if (c->ns) {
            Rule* r = rule_new(s, &s->root, RULE_NAMESPACE);
            r->name = c->prefix ? atom(str_c(c->prefix)) : 0;
            r->url  = ns_uri(c->ns);
            add_namespace(r);
            vec_push(&s->root.kids, r);
            continue;
        }
        if (!c->media)
            media = NULL;
        else if (!i || !media || c[-1].media != c->media) {
            media       = rule_new(s, &s->root, RULE_MEDIA);
            media->cond = cond_of_table(&s->a, c->media);
            vec_push(&s->root.kids, media);
        }
        Rule *in = media ? media : &s->root, *r = rule_new(s, in, RULE_STYLE);
        r->sel = sel_of_table(c->sel, s, NULL);
        decls_of_table(rule_new_decls(r), c->decls);
        vec_push(&in->kids, r);
    }
    sheet_changed(s);
}

/**
 * Append a @keyframes rule made of C tables.
 * @param s (Sheet*)
 * @param name (Atom)
 * @param k (const CKeyframe*)
 * @param n (int)
 * @return (void)
 */
void sheet_add_keyframes(Sheet* s, Atom name, const CKeyframe* k, int n) {
    Rule* r = rule_new(s, &s->root, RULE_KEYFRAMES);
    r->name = name;
    for (int i = 0; i < n; i++) {
        Rule* f    = rule_new(s, r, RULE_KEYFRAME);
        f->keys    = arena_array(&s->a, f32, 1);
        f->keys[0] = k[i].at;
        f->nkeys   = 1;
        decls_of_table(rule_new_decls(f), k[i].decls);
        vec_push(&r->kids, f);
    }
    vec_push(&s->root.kids, r);
    sheet_changed(s);
}

/**
 * Make a sheet with one empty @font-face rule, for a FontFace of script.
 * @param base_url (Str)
 * @param has_data (bool)
 * @return (Sheet*)
 */
Sheet* sheet_new_font_face(Str base_url, bool has_data) {
    Sheet* s    = sheet_new(ORIGIN_AUTHOR, false);
    s->base_url = arena_str(&s->a, base_url);
    Rule* r     = rule_new(s, &s->root, RULE_FONT_FACE);
    r->has_data = has_data;
    rule_new_decls(r);
    vec_push(&s->root.kids, r);
    return s;
}

/**
 * Make a sheet from a C table of rules; the caller owns a reference.
 * @param rules (const CRule*)
 * @param n (int)
 * @param o (Origin)
 * @return (Sheet*)
 */
Sheet* sheet_from_table(const CRule* rules, int n, Origin o) {
    Sheet* s = sheet_new(o, false);
    sheet_add_table(s, rules, n);
    return s;
}

/**
 * Parse a sheet, in quirks mode if asked; never fails. The caller owns a reference.
 * @param css (Str)
 * @param base (Str)
 * @param o (Origin)
 * @param quirks (bool)
 * @return (Sheet*)
 */
Sheet* sheet_parse_q(Str css, Str base, Origin o, bool quirks) {
    Sheet* s    = sheet_new(o, quirks);
    s->base_url = arena_str(&s->a, base);
    if (str_starts(css, S("\xEF\xBB\xBF")))
        css = str_sub(css, 3, css.n);
    css       = arena_str(&s->a, css);
    s->source = css;
    Syn y     = syn_new(css, &s->a);
    Order ord = {0};
    parse_children(&s->root, &y, 0, &ord);
    syn_free(&y);
    return s;
}

/**
 * Replace all rules as CSSStyleSheet.replace() does, without @import; old rules stay valid.
 * @param s (Sheet*)
 * @param css (Str)
 * @return (void)
 */
void sheet_replace(Sheet* s, Str css) {
    for (size_t i = 0; i < s->root.kids.n; i++) {
        Rule* r     = s->root.kids.p[i];
        r->detached = true;
        r->parent   = NULL;
        vec_push(&s->dead, r);
    }
    s->root.kids.n = 0;
    s->imports.n   = 0;
    s->ns.prefix.n = s->ns.uri.n = 0;
    s->ns.has_default            = false;
    s->ns.default_uri            = 0;
    css                          = arena_str(&s->a, css);
    s->source                    = css;
    Syn y                        = syn_new(css, &s->a);
    Order ord                    = {0};
    parse_children(&s->root, &y, 0, &ord);
    syn_free(&y);
    size_t k = 0;
    for (size_t i = 0; i < s->root.kids.n; i++) {
        Rule* r = s->root.kids.p[i];
        if (r->type == RULE_IMPORT) {
            r->detached = true;
            r->parent   = NULL;
            vec_push(&s->dead, r);
        } else
            s->root.kids.p[k++] = r;
    }
    s->root.kids.n = k;
    s->imports.n   = 0;
    sheet_changed(s);
}

/**
 * Parse a sheet, copying its text; never fails. The caller owns a reference.
 * @param css (Str)
 * @param base (Str)
 * @param o (Origin)
 * @return (Sheet*)
 */
Sheet* sheet_parse(Str css, Str base, Origin o) { return sheet_parse_q(css, base, o, false); }

/**
 * Take a reference to a sheet; NULL is allowed.
 * @param s (Sheet*)
 * @return (void)
 */
void sheet_ref(Sheet* s) {
    if (s)
        s->refs++;
}

/**
 * Drop a reference to a sheet, freeing it and its rules with the last one.
 * @param s (Sheet*)
 * @return (void)
 */
void sheet_unref(Sheet* s) {
    if (!s || --s->refs)
        return;
    index_unref(NULL, s->index);
    rule_free(&s->root);
    for (size_t i = 0; i < s->dead.n; i++)
        rule_free(s->dead.p[i]);
    vec_free(&s->dead);
    vec_free(&s->imports);
    vec_free(&s->engines);
    vec_free(&s->ns.prefix);
    vec_free(&s->ns.uri);
    sheet_rules_unref(s->flat);
    arena_free(&s->media_arena);
    arena_free(&s->a);
    free(s);
}

/**
 * Return URL and media of import `i`; false past the end.
 * @param s (Sheet*)
 * @param i (int)
 * @param url (Str*)
 * @param media (Str*)
 * @return (bool)
 */
bool sheet_next_import(Sheet* s, int i, Str* url, Str* media) {
    if (i < 0 || (size_t)i >= s->imports.n)
        return false;
    Rule* r = s->imports.p[i];
    *url    = r->detached || (r->supports.p && !css_supports_condition(r->supports)) ? (Str){"", 0}
                                                                                     : r->url;
    *media  = r->media;
    return true;
}

/**
 * Attach the loaded sheet of import `i`, taking a reference; NULL detaches it.
 * @param s (Sheet*)
 * @param i (int)
 * @param child (Sheet*)
 * @return (void)
 */
void sheet_set_import(Sheet* s, int i, Sheet* child) {
    if (i < 0 || (size_t)i >= s->imports.n || child == s)
        return;
    Rule* r = s->imports.p[i];
    sheet_ref(child);
    const bool other = r->import;
    if (other) {
        r->import->owner = NULL;
        sheet_unref(r->import);
    }
    r->import = child;
    if (child)
        child->owner = r;
    if (other)
        sheet_remade(s);
    else
        sheet_changed(s);
}

/**
 * Set the media query list the whole sheet depends on.
 * @param s (Sheet*)
 * @param m (Str)
 * @return (void)
 */
void sheet_set_media(Sheet* s, Str m) {
    arena_free(&s->media_arena);
    s->media      = cond_parse_media(m, &s->media_arena);
    s->media_text = arena_str(&s->media_arena, m);
    sheet_changed(s);
}

/**
 * Return the media text of a sheet, valid until it is set again.
 * @param s (Sheet*)
 * @return (Str)
 */
Str sheet_media(Sheet* s) { return s->media_text; }

/**
 * Enable or disable a sheet.
 * @param s (Sheet*)
 * @param d (bool)
 * @return (void)
 */
void sheet_set_disabled(Sheet* s, bool d) {
    if (s->disabled != d) {
        s->disabled = d;
        sheet_changed(s);
    }
}

/**
 * Report whether a sheet is disabled.
 * @param s (const Sheet*)
 * @return (bool)
 */
bool sheet_disabled(const Sheet* s) { return s->disabled; }

/**
 * Return the number of top-level rules.
 * @param s (Sheet*)
 * @return (int)
 */
int sheet_nrules(Sheet* s) { return (int)s->root.kids.n; }

/**
 * Return top-level rule `i`, or NULL when out of range.
 * @param s (Sheet*)
 * @param i (int)
 * @return (Rule*)
 */
Rule* sheet_rule(Sheet* s, int i) {
    return i >= 0 && (size_t)i < s->root.kids.n ? s->root.kids.p[i] : NULL;
}

/**
 * Return the type of a rule.
 * @param r (Rule*)
 * @return (RuleType)
 */
RuleType rule_type(Rule* r) { return r->type; }

/**
 * Return the number of rules directly inside a rule.
 * @param r (Rule*)
 * @return (int)
 */
int rule_nchildren(Rule* r) { return (int)r->kids.n; }

/**
 * Return the i-th rule inside a rule, or NULL when out of range.
 * @param r (Rule*)
 * @param i (int)
 * @return (Rule*)
 */
Rule* rule_child(Rule* r, int i) { return i >= 0 && (size_t)i < r->kids.n ? r->kids.p[i] : NULL; }

/**
 * Return the rule that contains this one, or NULL at the top level.
 * @param r (Rule*)
 * @return (Rule*)
 */
Rule* rule_parent(Rule* r) { return r->parent; }

/**
 * Return the sheet of a rule, or NULL once the rule was removed.
 * @param r (Rule*)
 * @return (Sheet*)
 */
Sheet* rule_sheet(Rule* r) { return r->detached ? NULL : r->sheet; }

/**
 * Return the declarations of a rule, owned by it; NULL when its type has none.
 * @param r (Rule*)
 * @return (Decls*)
 */
Decls* rule_decls(Rule* r) { return r->decls; }

/**
 * Parse text of bare declarations, which script may insert into a style rule; NULL when empty.
 * @param parent (Rule*)
 * @param text (Str)
 * @return (Rule*)
 */
static Rule* parse_bare_decls(Rule* parent, Str text) {
    Sheet* s = parent->sheet;
    Syn y    = syn_new(arena_str(&s->a, text), &s->a);
    Rule* r  = rule_new(s, parent, RULE_NESTED_DECLS);
    Decls* d = rule_new_decls(r);
    for (SynItem k; (k = syn_next(&y, SYN_BLOCK_DECLS)) != SYN_END;)
        if (k == SYN_DECL)
            decls_add_parsed(d, &y);
        else if (y.has_block)
            syn_skip_block(&y);
    decls_finish(d);
    syn_free(&y);
    if (d->d.n)
        return r;
    decls_free(d);
    return NULL;
}

/**
 * Parse the one rule in a text as a child of `parent`; NULL with the exception name in `*exc`.
 * @param parent (Rule*)
 * @param text (Str)
 * @param exc (const char**)
 * @return (Rule*)
 */
static Rule* parse_one_rule(Rule* parent, Str text, const char** exc) {
    Sheet* s       = parent->sheet;
    bool top       = parent == &s->root;
    size_t imports = s->imports.n;
    Order ord      = {0};
    Rule* r        = NULL;
    int depth      = 0;
    for (Rule* p = parent; p && p != &s->root; p = p->parent)
        depth++;
    *exc       = "SyntaxError";
    Syn y      = syn_new(arena_str(&s->a, text), &s->a);
    SynItem it = syn_next(&y, SYN_TOP);
    if (parent->type == RULE_KEYFRAMES) {
        Rule* k = rule_new(s, parent, RULE_KEYFRAME);
        if (it == SYN_RULE && parse_keyframe_keys(k, y.prelude)) {
            r = k;
            parse_decl_block(k, &y);
        }
    } else if (it == SYN_AT) {
        u16 kw = kw_id(y.name);
        if (!top && (kw == KW_import || kw == KW_namespace))
            *exc = "HierarchyRequestError";
        else
            r = parse_at(parent, &y, depth + 1, &ord);
    } else if (it == SYN_RULE)
        r = parse_style_rule(parent, &y, depth + 1, &ord);
    else if (it == SYN_ERROR && !top && in_style(parent)) {
        r  = parse_bare_decls(parent, text);
        it = SYN_END;
    }
    if (r && it != SYN_END && syn_next(&y, SYN_TOP) != SYN_END) {
        vec_push(&s->dead, r);
        s->imports.n = imports;
        r            = NULL;
    }
    syn_free(&y);
    return r;
}

/**
 * Report whether a top-level rule of type `a` may come before one of type `b`: @import comes
 * first, then @namespace, and only @layer statements may stand between them.
 * @param a (u8)
 * @param b (u8)
 * @return (bool)
 */
static bool may_precede(u8 a, u8 b) {
    if (b == RULE_IMPORT)
        return a == RULE_IMPORT || a == RULE_LAYER_STATEMENT;
    if (b == RULE_NAMESPACE)
        return a == RULE_IMPORT || a == RULE_NAMESPACE || a == RULE_LAYER_STATEMENT;
    return true;
}

/**
 * Tell why a rule cannot be inserted at the top level of a sheet; NULL when it can.
 * @param s (const Sheet*)
 * @param r (const Rule*)
 * @param index (int)
 * @return (const char*)
 */
static const char* misplaced(const Sheet* s, const Rule* r, int index) {
    bool bad = false;
    for (size_t i = 0; i < s->root.kids.n; i++) {
        u8 t = s->root.kids.p[i]->type;
        if (r->type == RULE_NAMESPACE && t != RULE_IMPORT && t != RULE_NAMESPACE)
            return "InvalidStateError";
        bad |= i < (size_t)index ? !may_precede(t, r->type) : !may_precede(r->type, t);
    }
    return bad ? "HierarchyRequestError" : NULL;
}

/**
 * Insert a rule given as text; returns its index, or -1 with the DOM exception name.
 * @param parent (Rule*)
 * @param text (Str)
 * @param index (int)
 * @param exc (const char**)
 * @return (int)
 */
static int insert_into(Rule* parent, Str text, int index, const char** exc) {
    Sheet* s = parent->sheet;
    if (index < 0 || (size_t)index > parent->kids.n) {
        *exc = "IndexSizeError";
        return -1;
    }
    size_t imports = s->imports.n;
    Rule* r        = parse_one_rule(parent, text, exc);
    if (!r)
        return -1;
    *exc = parent == &s->root ? misplaced(s, r, index) : NULL;
    if (*exc) {
        vec_push(&s->dead, r);
        s->imports.n = imports;
        return -1;
    }
    vec_insert(&parent->kids, (size_t)index, r);
    sheet_changed(s);
    return index;
}

/**
 * Remove a rule, which stays valid while the sheet lives; false with the exception name.
 * @param parent (Rule*)
 * @param i (int)
 * @param exc (const char**)
 * @return (bool)
 */
static bool remove_from(Rule* parent, int i, const char** exc) {
    if (i < 0 || (size_t)i >= parent->kids.n) {
        *exc = "IndexSizeError";
        return false;
    }
    Rule* r = parent->kids.p[i];
    if (r->type == RULE_NAMESPACE)
        for (size_t k = 0; k < parent->kids.n; k++) {
            u8 t = parent->kids.p[k]->type;
            if (t != RULE_IMPORT && t != RULE_NAMESPACE) {
                *exc = "InvalidStateError";
                return false;
            }
        }
    vec_remove(&parent->kids, (size_t)i);
    r->detached = true;
    r->parent   = NULL;
    vec_push(&parent->sheet->dead, r);
    *exc = NULL;
    sheet_changed(parent->sheet);
    return true;
}

/**
 * Insert a top-level rule; returns its index, or -1 with the DOM exception name.
 * @param s (Sheet*)
 * @param t (Str)
 * @param i (int)
 * @param exc (const char**)
 * @return (int)
 */
int sheet_insert_rule(Sheet* s, Str t, int i, const char** exc) {
    return insert_into(&s->root, t, i, exc);
}

/**
 * Remove a top-level rule; false with the DOM exception name.
 * @param s (Sheet*)
 * @param i (int)
 * @param exc (const char**)
 * @return (bool)
 */
bool sheet_delete_rule(Sheet* s, int i, const char** exc) { return remove_from(&s->root, i, exc); }

/**
 * Insert a rule inside a rule; returns its index, or -1 with the DOM exception name.
 * @param r (Rule*)
 * @param t (Str)
 * @param i (int)
 * @param exc (const char**)
 * @return (int)
 */
int rule_insert(Rule* r, Str t, int i, const char** exc) { return insert_into(r, t, i, exc); }

/**
 * Remove a rule from inside a rule; false with the DOM exception name.
 * @param r (Rule*)
 * @param i (int)
 * @param exc (const char**)
 * @return (bool)
 */
bool rule_remove(Rule* r, int i, const char** exc) { return remove_from(r, i, exc); }

/**
 * Bind the selectors of nested rules to a new parent selector.
 * @param r (Rule*)
 * @param parent (Selector*)
 * @return (void)
 */
static void rebind(Rule* r, Selector* parent) {
    for (size_t i = 0; i < r->kids.n; i++) {
        Rule* k = r->kids.p[i];
        if (k->type == RULE_SCOPE) {
            if (k->sel)
                sel_set_parent(k->sel, parent);
            continue;
        }
        if (k->type == RULE_STYLE) {
            sel_set_parent(k->sel, parent);
            rebind(k, k->sel);
        } else
            rebind(k, parent);
    }
}

/**
 * Replace a rule's selector, condition or name; false, with no change, when invalid.
 * @param r (Rule*)
 * @param t (Str)
 * @return (bool)
 */
bool rule_set_prelude(Rule* r, Str t) {
    Sheet* s = r->sheet;
    t        = arena_str(&s->a, str_trim(t));
    switch (r->type) {
    case RULE_STYLE: {
        Selector* n = parse_sel(r->parent, s, t, false);
        if (!n)
            return false;
        Selector* old = r->sel;
        r->sel        = n;
        rebind(r, n);
        selector_free(old);
        break;
    }
    case RULE_MEDIA:
        r->cond    = cond_parse_media(t, &s->a);
        r->prelude = t;
        break;
    case RULE_SUPPORTS: {
        Cond* c = cond_parse_supports(t, &s->a);
        if (!c)
            return false;
        r->cond    = c;
        r->prelude = t;
        break;
    }
    case RULE_CONTAINER:
        if (!parse_containers(r, t))
            return false;
        r->prelude = t;
        break;
    case RULE_KEYFRAME:
        if (!parse_keyframe_keys(r, t))
            return false;
        break;
    case RULE_PAGE: {
        Str o;
        if (!page_selector(t, &s->a, &o))
            return false;
        r->prelude = o;
        break;
    }
    case RULE_FONT_FEATURE_VALUES: {
        const Val* f = css_parse_families(t, &s->a);
        if (!f)
            return false;
        r->prelude = families_text(f, &s->a);
        break;
    }
    case RULE_KEYFRAMES:
    case RULE_COUNTER_STYLE: {
        u16 k = kw_id(t);
        if (!t.n || (r->type == RULE_COUNTER_STYLE && (!css_valid_custom_ident(k) || k == KW_none)))
            return false;
        r->name = r->type == RULE_COUNTER_STYLE ? counter_name(t) : atom(t);
        break;
    }
    default:
        return false;
    }
    if (r->type == RULE_MEDIA || r->type == RULE_SUPPORTS)
        sheet_changed(s);
    else
        sheet_remade(s);
    return true;
}

/**
 * Return the index of the last keyframe with exactly these keys, or -1.
 * @param r (Rule*)
 * @param keys (Str)
 * @return (int)
 */
int rule_find_key(Rule* r, Str keys) {
    Arena a   = {0};
    Sheet tmp = {.origin = ORIGIN_AUTHOR};
    Rule want = {.type = RULE_KEYFRAME, .sheet = &tmp};
    int hit   = -1;
    if (parse_keyframe_keys(&want, arena_str(&a, keys)))
        for (size_t i = r->kids.n; i-- > 0 && hit < 0;) {
            const Rule* k = r->kids.p[i];
            if (k->nkeys == want.nkeys &&
                !memcmp(k->keys, want.keys, (size_t)want.nkeys * sizeof *want.keys) &&
                !k->key_ranges == !want.key_ranges &&
                (!want.key_ranges || !memcmp(k->key_ranges, want.key_ranges, (size_t)want.nkeys)))
                hit = (int)i;
        }
    arena_free(&tmp.a);
    arena_free(&a);
    return hit;
}

/**
 * Return the sheet an @import rule loaded, borrowed, or NULL.
 * @param r (Rule*)
 * @return (Sheet*)
 */
Sheet* rule_import(Rule* r) { return r->import; }

/**
 * Return the @import rule that loaded a sheet, or NULL.
 * @param s (Sheet*)
 * @return (Rule*)
 */
Rule* sheet_owner_rule(Sheet* s) { return s->owner; }

/**
 * Note the address that a sheet was asked for at.
 * @param s (Sheet*)
 * @param url (Str)
 * @return (void)
 */
void sheet_set_href(Sheet* s, Str url) { s->href = arena_str(&s->a, url); }

/**
 * Return the address that a sheet was asked for at.
 * @param s (const Sheet*)
 * @return (Str)
 */
Str sheet_href(const Sheet* s) { return s->href.n ? s->href : s->base_url; }

/**
 * Note that another origin sent the sheet without letting script read it.
 * @param s (Sheet*)
 * @param foreign (bool)
 * @return (void)
 */
void sheet_set_foreign(Sheet* s, bool foreign) { s->foreign = foreign; }

/**
 * Tell whether script may not read the rules of the sheet.
 * @param s (const Sheet*)
 * @return (bool)
 */
bool sheet_foreign(const Sheet* s) { return s->foreign; }

/**
 * Replace the media query list of an @import rule; other rules are left alone.
 * @param r (Rule*)
 * @param m (Str)
 * @return (void)
 */
void rule_set_import_media(Rule* r, Str m) {
    if (r->type != RULE_IMPORT)
        return;
    r->media = arena_str(&r->sheet->a, m);
    r->cond  = cond_parse_media(r->media, &r->sheet->a);
    sheet_changed(r->sheet);
}

/**
 * Report whether the condition of an @media or @supports rule holds now.
 * @param r (Rule*)
 * @param env (const MediaEnv*)
 * @return (bool)
 */
bool rule_condition_true(Rule* r, const MediaEnv* env) {
    return r->type == RULE_MEDIA ? !r->cond || cond_media(r->cond, env)
                                 : r->type == RULE_SUPPORTS && cond_supports(r->cond);
}

/**
 * Return the inherits descriptor of an @property rule.
 * @param r (Rule*)
 * @return (bool)
 */
bool rule_property_inherits(Rule* r) {
    const Val* v = desc(r, S("inherits"));
    return !v || val_kw(v, KW_true);
}

/**
 * Return layer name `i` of a rule; a NULL string when out of range.
 * @param r (Rule*)
 * @param i (int)
 * @return (Str)
 */
Str rule_layer_name(Rule* r, int i) {
    return i >= 0 && i < r->nnames ? atom_str(r->names[i]) : (Str){NULL, 0};
}

/**
 * Append a field of a rule as CSSOM shows it; false when the rule does not have it.
 * @param r (Rule*)
 * @param f (RuleField)
 * @param b (Buf*)
 * @return (bool)
 */
bool rule_field(Rule* r, RuleField f, Buf* b) {
    switch (f) {
    case RF_NAME:
        if (r->type == RULE_LAYER_BLOCK) {
            if (r->nnames)
                buf_puts(b, atom_str(r->names[0]));
            return true;
        }
        if (r->name)
            buf_puts(b, atom_str(r->name));
        return true;
    case RF_URL:
        buf_puts(b, r->type == RULE_IMPORT ? r->prelude : r->url);
        return true;
    case RF_MEDIA:
        if (r->type != RULE_IMPORT)
            return false;
        if (r->media.n)
            cond_put(b, r->cond);
        return true;
    case RF_SUPPORTS:
        if (r->type != RULE_IMPORT || !r->supports.p)
            return false;
        buf_puts(b, r->supports);
        return true;
    case RF_LAYER:
        if (r->type != RULE_IMPORT || !r->has_layer)
            return false;
        if (r->nnames)
            buf_puts(b, atom_str(r->names[0]));
        return true;
    case RF_QUERY:
        if (r->type != RULE_CONTAINER)
            return false;
        if (r->nalts == 1)
            cond_put(b, r->cond);
        return true;
    case RF_START:
        if (r->type != RULE_SCOPE || !r->sel)
            return false;
        selector_text(r->sel, b);
        return true;
    case RF_END:
        if (r->type != RULE_SCOPE || !r->sel2)
            return false;
        selector_text(r->sel2, b);
        return true;
    case RF_SYNTAX:
    case RF_INITIAL: {
        const Val* v = r->type == RULE_PROPERTY
                           ? desc(r, f == RF_SYNTAX ? S("syntax") : S("initial-value"))
                           : NULL;
        if (!v)
            return false;
        if (v->t == VT_STR)
            buf_puts(b, val_str(v));
        else
            val_put(b, v);
        return true;
    }
    }
    return false;
}

/**
 * Append a name as an identifier, or as a string where a keyword would be misread.
 * @param b (Buf*)
 * @param n (Atom)
 * @return (void)
 */
static void put_name(Buf* b, Atom n) {
    u16 k = kw_id(atom_str(n));
    if (css_is_wide(k) || k == KW_none || k == KW_default)
        css_put_string(b, atom_str(n));
    else
        css_put_ident(b, atom_str(n));
}

/**
 * Append a dotted layer name, each part escaped as an identifier.
 * @param b (Buf*)
 * @param n (Atom)
 * @return (void)
 */
static void put_layer(Buf* b, Atom n) {
    Str s = atom_str(n);
    for (size_t i = 0; i <= s.n;) {
        size_t j = i;
        while (j < s.n && s.p[j] != '.')
            j++;
        if (i)
            buf_putc(b, '.');
        css_put_ident(b, str_sub(s, i, j));
        i = j + 1;
    }
}

/**
 * Append the selector of a keyframe.
 * @param r (const Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_keys(const Rule* r, Buf* b) {
    for (int i = 0; i < r->nkeys; i++) {
        if (i)
            buf_puts(b, S(", "));
        if (r->key_ranges && r->key_ranges[i]) {
            buf_puts(b, css_range_name(r->key_ranges[i] - 1));
            buf_putc(b, ' ');
        }
        css_put_num(b, (f64)r->keys[i] * 100);
        buf_putc(b, '%');
    }
}

/**
 * Append what stands between the at-keyword and the block of a rule.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
void rule_prelude(Rule* r, Buf* b) {
    switch (r->type) {
    case RULE_STYLE:
        selector_text(r->sel, b);
        break;
    case RULE_MEDIA:
        cond_put(b, r->cond);
        break;
    case RULE_IMPORT:
        cond_put(b, r->cond);
        break;
    case RULE_CONTAINER:
        for (int i = 0; i < r->nalts; i++) {
            if (i)
                buf_puts(b, S(", "));
            put_container(b, &r->alts[i]);
        }
        break;
    case RULE_KEYFRAMES:
        buf_puts(b, atom_str(r->name));
        break;
    case RULE_PROPERTY:
    case RULE_COUNTER_STYLE:
    case RULE_FONT_PALETTE_VALUES:
        buf_puts(b, atom_str(r->name));
        break;
    case RULE_POSITION_TRY:
        css_put_ident(b, atom_str(r->name));
        break;
    case RULE_KEYFRAME:
        put_keys(r, b);
        break;
    case RULE_LAYER_BLOCK:
    case RULE_LAYER_STATEMENT:
        for (int i = 0; i < r->nnames; i++) {
            if (i)
                buf_puts(b, S(", "));
            put_layer(b, r->names[i]);
        }
        break;
    case RULE_SCOPE:
        if (r->sel) {
            buf_putc(b, '(');
            selector_text(r->sel, b);
            buf_putc(b, ')');
        }
        if (r->sel2) {
            if (r->sel)
                buf_putc(b, ' ');
            buf_puts(b, S("to ("));
            selector_text(r->sel2, b);
            buf_putc(b, ')');
        }
        break;
    default: {
        bool ws = false;
        for (size_t i = 0; i < r->prelude.n; i++) {
            if (ch_ws((u8)r->prelude.p[i])) {
                ws = true;
                continue;
            }
            if (ws)
                buf_putc(b, ' ');
            ws = false;
            buf_putc(b, r->prelude.p[i]);
        }
    }
    }
}

/**
 * Append the rules inside a rule, one per line, leaving out those without text.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_kids(Rule* r, Buf* b) {
    for (size_t i = 0; i < r->kids.n; i++) {
        size_t s = b->n;
        buf_puts(b, S("  "));
        rule_text(r->kids.p[i], b);
        if (b->n == s + 2)
            b->n = s;
        else
            buf_putc(b, '\n');
    }
}

/**
 * Append the block of a style rule: its declarations, then the rules nested in it.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_style_block(Rule* r, Buf* b) {
    bool lines = r->kids.n > 0;
    buf_puts(b, lines ? S(" {\n") : S(" { "));
    size_t s = b->n;
    if (lines)
        buf_puts(b, S("  "));
    size_t from = b->n;
    decls_text(r->decls, b);
    if (b->n == from)
        b->n = s;
    else
        buf_putc(b, lines ? '\n' : ' ');
    put_kids(r, b);
    buf_putc(b, '}');
}

/**
 * Append the text of an @import rule.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_import(Rule* r, Buf* b) {
    buf_puts(b, S("@import url("));
    css_put_string(b, r->prelude);
    buf_putc(b, ')');
    if (r->has_layer) {
        buf_puts(b, S(" layer"));
        if (r->nnames) {
            buf_putc(b, '(');
            put_layer(b, r->names[0]);
            buf_putc(b, ')');
        }
    }
    if (r->supports.p) {
        buf_puts(b, S(" supports("));
        buf_puts(b, r->supports);
        buf_putc(b, ')');
    }
    if (r->scoped) {
        buf_puts(b, S(" scope("));
        if (r->sel) {
            buf_putc(b, '(');
            selector_text(r->sel, b);
            buf_putc(b, ')');
        }
        if (r->sel2) {
            buf_puts(b, r->sel ? S(" to (") : S("to ("));
            selector_text(r->sel2, b);
            buf_putc(b, ')');
        }
        buf_putc(b, ')');
    }
    if (r->media.n) {
        buf_putc(b, ' ');
        cond_put(b, r->cond);
    }
    buf_putc(b, ';');
}

/**
 * Append the text of an @font-feature-values rule, its values grouped by block.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_feature_values(Rule* r, Buf* b) {
    buf_puts(b, S("@font-feature-values "));
    buf_puts(b, r->prelude);
    buf_puts(b, S(" { "));
    size_t s = b->n;
    decls_text(r->decls, b);
    if (b->n > s)
        buf_putc(b, ' ');
    for (size_t k = 0; k < ARRAY_LEN(feature_blocks); k++) {
        bool any = false;
        for (size_t i = 0; i < r->feats.n; i++) {
            const struct FeatureValue* f = &r->feats.p[i];
            if (f->block != k)
                continue;
            if (!any) {
                buf_putc(b, '@');
                buf_puts(b, str_c(feature_blocks[k]));
                buf_puts(b, S(" { "));
            }
            any = true;
            css_put_ident(b, atom_str(f->name));
            buf_putc(b, ':');
            for (int j = 0; j < f->n; j++)
                buf_printf(b, " %u", f->v[j]);
            buf_puts(b, S("; "));
        }
        if (any)
            buf_puts(b, S("} "));
    }
    buf_putc(b, '}');
}

/**
 * Append the descriptors of @property in their fixed order, with defaults for missing ones.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_property_descriptors(Rule* r, Buf* b) {
    static const char* const o[] = {"syntax", "inherits", "initial-value"};
    size_t s                     = b->n;
    for (int i = 0; i < 3; i++) {
        const Val* v = desc(r, str_c(o[i]));
        if (!v) {
            if (i < 2)
                buf_puts(b, i ? S(" inherits: true;") : S("syntax: \"*\";"));
            continue;
        }
        if (b->n > s)
            buf_putc(b, ' ');
        buf_puts(b, str_c(o[i]));
        buf_puts(b, S(": "));
        val_put(b, v);
        buf_putc(b, ';');
    }
}

/**
 * Append the text of an at-rule that holds descriptors or declarations only.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_descriptor_rule(Rule* r, Buf* b) {
    buf_puts(b, r->type == RULE_FONT_PALETTE_VALUES ? S("@font-palette-values ")
                : r->type == RULE_FONT_FACE         ? S("@font-face")
                : r->type == RULE_VIEW_TRANSITION   ? S("@view-transition")
                : r->type == RULE_PAGE              ? S("@page")
                : r->type == RULE_MARGIN            ? S("@")
                : r->type == RULE_PROPERTY          ? S("@property ")
                : r->type == RULE_POSITION_TRY      ? S("@position-try ")
                                                    : S("@counter-style "));
    if (r->type == RULE_PAGE && r->prelude.n) {
        buf_putc(b, ' ');
        buf_puts(b, r->prelude);
    }
    if (r->name)
        css_put_ident(b, atom_str(r->name));
    buf_puts(b, S(" { "));
    size_t s = b->n;
    if (r->type == RULE_PROPERTY)
        put_property_descriptors(r, b);
    else
        decls_text(r->decls, b);
    for (size_t i = 0; r->type == RULE_PAGE && i < r->kids.n; i++) {
        if (b->n > s)
            buf_putc(b, ' ');
        put_descriptor_rule(r->kids.p[i], b);
    }
    if (b->n > s)
        buf_putc(b, ' ');
    buf_putc(b, '}');
}

/**
 * Append what an at-rule that contains other rules begins with, up to its block.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
void rule_head(Rule* r, Buf* b) {
    static const struct {
        u8 t;
        const char* kw;
    } at[] = {{RULE_MEDIA, "@media "},         {RULE_SUPPORTS, "@supports "},
              {RULE_CONTAINER, "@container "}, {RULE_LAYER_BLOCK, "@layer"},
              {RULE_SCOPE, "@scope"},          {RULE_STARTING_STYLE, "@starting-style"},
              {RULE_KEYFRAMES, "@keyframes "}};

    for (size_t i = 0; i < ARRAY_LEN(at); i++)
        if (at[i].t == r->type)
            buf_puts(b, str_c(at[i].kw));
    if (r->type == RULE_KEYFRAMES)
        put_name(b, r->name);
    else {
        size_t s = b->n;
        if (r->type == RULE_LAYER_BLOCK || r->type == RULE_SCOPE)
            buf_putc(b, ' ');
        rule_prelude(r, b);
        if (b->n == s + 1)
            b->n = s;
    }
}

/**
 * Append the text of an at-rule that contains other rules, one per line.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_group_rule(Rule* r, Buf* b) {
    rule_head(r, b);
    buf_puts(b, S(" {\n"));
    put_kids(r, b);
    buf_putc(b, '}');
}

/**
 * Append the text of a rule as cssText gives it.
 * @param r (Rule*)
 * @param b (Buf*)
 * @return (void)
 */
void rule_text(Rule* r, Buf* b) {
    switch (r->type) {
    case RULE_STYLE:
    case RULE_KEYFRAME:
        rule_prelude(r, b);
        put_style_block(r, b);
        return;
    case RULE_NESTED_DECLS:
        decls_text(r->decls, b);
        return;
    case RULE_IMPORT:
        put_import(r, b);
        return;
    case RULE_NAMESPACE:
        buf_puts(b, S("@namespace "));
        if (r->name) {
            css_put_ident(b, atom_str(r->name));
            buf_putc(b, ' ');
        }
        buf_puts(b, S("url("));
        css_put_string(b, r->url);
        buf_puts(b, S(");"));
        return;
    case RULE_LAYER_STATEMENT:
        buf_puts(b, S("@layer "));
        rule_prelude(r, b);
        buf_putc(b, ';');
        return;
    case RULE_FONT_FEATURE_VALUES:
        put_feature_values(r, b);
        return;
    case RULE_FONT_FACE:
    case RULE_PAGE:
    case RULE_MARGIN:
    case RULE_PROPERTY:
    case RULE_COUNTER_STYLE:
    case RULE_FONT_PALETTE_VALUES:
    case RULE_VIEW_TRANSITION:
    case RULE_POSITION_TRY:
        put_descriptor_rule(r, b);
        return;
    default:
        put_group_rule(r, b);
    }
}
