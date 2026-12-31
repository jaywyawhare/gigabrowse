#include "genlib.h"
#include <setjmp.h>
#include <stdarg.h>

static Arena mem;
#define F(...) arena_printf(&mem, __VA_ARGS__)
#define IS(s, lit) str_eq((s), S(lit))
#define NONE ((Str){0})

typedef struct Type Type;

typedef struct Arg {
    Str name;
    Type* type;
    bool optional, variadic;
    Str dflt;
} Arg;

typedef VEC(Arg) Args;

typedef struct Ext {
    Str name;

    enum { X_FLAG, X_STR, X_LIST, X_ARGS, X_CALL } k;

    Str s;
    StrVec list;
    Args args;
} Ext;

typedef VEC(Ext) Exts;
typedef VEC(Type*) Types;

struct Type {
    Str name;
    Types subs;
    bool null;
    Exts ext;
};

typedef enum { M_CONST, M_CTOR, M_OP, M_ATTR, M_ITER } MemberKind;

typedef struct Member {
    MemberKind kind;
    Str name, value, origin;
    Exts ext;
    Type* type;
    Args args;
    Types subs;
    bool is_static, readonly, stringifier, quiet;
} Member;

typedef VEC(Member*) Members;

typedef struct Iface {
    Str name, parent;
    Exts ext;
    Members members;
    bool callback, is_namespace, used;
    StrVec kids, missing;
    int id, last, slots, slot_base;
} Iface;

typedef struct DictMember {
    Str name;
    Type* type;
    bool required;
    Str dflt;
} DictMember;

typedef VEC(DictMember) DictMembers;

typedef struct Dict {
    Str name, parent;
    DictMembers ms;
    int id;
} Dict;

typedef struct Enum {
    Str name;
    StrVec vals;
    int id;
} Enum;

typedef struct Partial {
    Str name;
    Exts ext;
    Members ms;
} Partial;

typedef struct DPartial {
    Str name;
    DictMembers ms;
} DPartial;

typedef struct Mixin {
    Str name;
    Members ms;
} Mixin;

static Map ifaces, mixins, dicts, enums, typedefs, callbacks;
static VEC(Iface*) all_ifaces;
static VEC(Mixin*) all_mixins;
static VEC(Partial) partials;
static VEC(DPartial) dpartials;

typedef struct Include {
    Str iface, mixin;
} Include;

static VEC(Include) includes;
static bool quiet;

/**
 * Return the extended attribute of this name, or NULL.
 * @param e (const Exts*)
 * @param name (const char*)
 * @return (const Ext*)
 */
static const Ext* ext_get(const Exts* e, const char* name) {
    for (size_t i = 0; i < e->n; i++)
        if (str_eq(e->p[i].name, str_c(name)))
            return &e->p[i];
    return NULL;
}

/**
 * Add an extended attribute unless one of its name is there.
 * @param e (Exts*)
 * @param x (Ext)
 * @return (void)
 */
static void ext_default(Exts* e, Ext x) {
    for (size_t i = 0; i < e->n; i++)
        if (str_eq(e->p[i].name, x.name))
            return;
    vec_push(e, x);
}

/**
 * Add an extended attribute, replacing one of the same name.
 * @param e (Exts*)
 * @param x (Ext)
 * @return (void)
 */
static void ext_set(Exts* e, Ext x) {
    for (size_t i = 0; i < e->n; i++)
        if (str_eq(e->p[i].name, x.name)) {
            e->p[i] = x;
            return;
        }
    vec_push(e, x);
}

/**
 * Return a copy of the list that can grow on its own.
 * @param e (const Exts*)
 * @return (Exts)
 */
static Exts ext_copy(const Exts* e) {
    Exts c = {0};
    for (size_t i = 0; i < e->n; i++)
        vec_push(&c, e->p[i]);
    return c;
}

/**
 * Return a new type of this name, neither nullable nor parametrized.
 * @param name (Str)
 * @return (Type*)
 */
static Type* type_new(Str name) {
    Type* t = arena_new(&mem, Type);
    t->name = name;
    return t;
}

/**
 * Return the interface of this name, NULL when unknown or for an empty name.
 * @param n (Str)
 * @return (Iface*)
 */
static Iface* iface_of(Str n) { return n.n ? map_get(&ifaces, n) : NULL; }

static StrVec toks;
static size_t at;
static jmp_buf bad;
static Str bad_why;

/**
 * Return the end of the digits at p, before e.
 * @param p (const char*)
 * @param e (const char*)
 * @return (const char*)
 */
static const char* skip_digits(const char* p, const char* e) {
    while (p < e && ch_digit(*p))
        p++;
    return p;
}

/**
 * Return the length of the WebIDL number at p, 0 when there is none.
 * @param p (const char*)
 * @param e (const char*)
 * @return (size_t)
 */
static size_t number_len(const char* p, const char* e) {
    const char* s = p;
    if (p < e && *p == '-')
        p++;
    if (e - p > 2 && p[0] == '0' && (p[1] | 32) == 'x' && ch_hex(p[2]) >= 0) {
        for (p += 2; p < e && ch_hex(*p) >= 0;)
            p++;
        return (size_t)(p - s);
    }
    const char* d = p;
    p             = skip_digits(p, e);
    bool any      = p > d;
    if (p < e && *p == '.' && (any || (p + 1 < e && ch_digit(p[1]))))
        p = skip_digits(p + 1, e);
    else if (!any)
        return 0;
    if (p < e && (*p | 32) == 'e') {
        const char* x = p + 1;
        if (x < e && (*x == '+' || *x == '-'))
            x++;
        if (x < e && ch_digit(*x))
            p = skip_digits(x, e);
    }
    return (size_t)(p - s);
}

/**
 * Return the length of the token at the start of s: a string, a number, a word, "..." or a char.
 * @param s (Str)
 * @return (size_t)
 */
static size_t token_len(Str s) {
    ptrdiff_t q = s.p[0] == '"' ? gen_find_from(s, S("\""), 1) : -1;
    if (q > 0)
        return (size_t)q + 1;
    size_t n = number_len(s.p, s.p + s.n);
    if (n)
        return n;
    if (str_starts(s, S("-Infinity")))
        return 9;
    if (str_starts(s, S("Infinity")))
        return 8;
    size_t i = s.p[0] == '_' || s.p[0] == '-';
    if (i < s.n && ch_alpha(s.p[i])) {
        while (i < s.n && (gen_word_ch(s.p[i]) || s.p[i] == '-'))
            i++;
        return i;
    }
    return str_starts(s, S("...")) ? 3 : 1;
}

/**
 * Split IDL text into toks, without comments and white space, and rewind the cursor.
 * @param t (Str)
 * @return (void)
 */
static void tokenize(Str t) {
    toks.n = 0;
    at     = 0;
    for (const char *p = t.p, *e = t.p + t.n; p < e;) {
        Str rest = str_n(p, (size_t)(e - p));
        if (ch_ws(*p) || *p == '\v') {
            p++;
            continue;
        }
        if (str_starts(rest, S("//"))) {
            while (p < e && *p != '\n')
                p++;
            continue;
        }
        ptrdiff_t q = str_starts(rest, S("/*")) ? gen_find_from(rest, S("*/"), 2) : -1;
        if (q >= 0) {
            p += q + 2;
            continue;
        }
        size_t n = token_len(rest);
        vec_push(&toks, str_n(p, n));
        p += n;
    }
}

/**
 * Return the token k places ahead without taking it, empty past the end.
 * @param k (size_t)
 * @return (Str)
 */
static Str peek_at(size_t k) { return at + k < toks.n ? toks.p[at + k] : S(""); }

/**
 * Return the next token without taking it, empty at the end.
 * @return (Str)
 */
static Str peek(void) { return peek_at(0); }

/**
 * Take the next token; a parse error at the end.
 * @return (Str)
 */
static Str next(void) {
    if (at >= toks.n) {
        bad_why = S("unexpected end");
        longjmp(bad, 1);
    }
    return toks.p[at++];
}

/**
 * Take the next token if it is x, and tell whether it was.
 * @param x (const char*)
 * @return (bool)
 */
static bool take(const char* x) {
    if (at >= toks.n || !str_eq(toks.p[at], str_c(x)))
        return false;
    at++;
    return true;
}

/**
 * Take the token x; anything else is a parse error that jumps to bad.
 * @param x (const char*)
 * @return (void)
 */
static void want(const char* x) {
    if (take(x))
        return;
    Buf b = {0};
    buf_printf(&b, "expected '%s', got '" STR_FMT "' near '", x, STR_ARG(peek()));
    for (size_t i = at > 12 ? at - 12 : 0; i < MIN(at + 4, toks.n); i++)
        buf_printf(&b, STR_FMT " ", STR_ARG(toks.p[i]));
    buf_putc(&b, '\'');
    bad_why = buf_str(&b);
    longjmp(bad, 1);
}

/**
 * Drop the underscores that escape an identifier in IDL.
 * @param s (Str)
 * @return (Str)
 */
static Str strip_(Str s) {
    while (s.n && *s.p == '_')
        s.p++, s.n--;
    return s;
}

/**
 * Take an identifier, unescaped.
 * @return (Str)
 */
static Str ident(void) { return strip_(next()); }

static Args parse_args(void);

/**
 * Parse an optional [...] list of extended attributes.
 * @return (Exts)
 */
static Exts parse_ext(void) {
    Exts out = {0};
    if (!take("["))
        return out;
    while (!take("]")) {
        Ext x = {.name = next()};
        if (IS(peek(), "(")) {
            x.k    = X_ARGS;
            x.args = parse_args();
        } else if (take("=")) {
            if (take("(")) {
                x.k = X_LIST;
                while (!take(")")) {
                    Str t = next();
                    if (!IS(t, ","))
                        vec_push(&x.list, t);
                }
            } else {
                x.k = X_STR;
                x.s = next();
                if (IS(peek(), "(")) {
                    x.k    = X_CALL;
                    x.args = parse_args();
                }
            }
        }
        ext_default(&out, x);
        take(",");
    }
    return out;
}

/**
 * Parse a type with its extended attributes, parameters and '?'.
 * @return (Type*)
 */
static Type* parse_type(void) {
    Exts e = parse_ext();
    Type* t;
    if (take("(")) {
        t = type_new(S("union"));
        do
            vec_push(&t->subs, parse_type());
        while (take("or"));
        want(")");
    } else {
        Str n = next();
        if (IS(n, "unsigned") || IS(n, "unrestricted")) {
            Str m = next();
            n     = F(STR_FMT " " STR_FMT, STR_ARG(n), STR_ARG(m));
        }
        if ((IS(n, "long") || IS(n, "unsigned long")) && take("long"))
            n = F(STR_FMT " long", STR_ARG(n));
        t = type_new(strip_(n));
        if (take("<")) {
            do
                vec_push(&t->subs, parse_type());
            while (take(","));
            want(">");
        }
    }
    t->ext = e;
    if (take("?"))
        t->null = true;
    return t;
}

/**
 * Parse an optional "= value"; a NULL Str when there is none.
 * @return (Str)
 */
static Str parse_default(void) {
    if (!take("="))
        return NONE;
    if (take("{")) {
        want("}");
        return S("{}");
    }
    if (take("[")) {
        want("]");
        return S("[]");
    }
    return next();
}

/**
 * Parse a parenthesized argument list; attributes about conversion move to the type.
 * @return (Args)
 */
static Args parse_args(void) {
    Args out = {0};
    want("(");
    while (!take(")")) {
        Exts e                             = parse_ext();
        Arg a                              = {.optional = take("optional")};
        a.type                             = parse_type();
        static const char* const on_type[] = {"Clamp", "EnforceRange", "LegacyNullToEmptyString",
                                              "AllowShared", "AllowResizable"};
        for (size_t i = 0; i < ARRAY_LEN(on_type); i++)
            if (ext_get(&e, on_type[i]))
                ext_set(&a.type->ext, *ext_get(&e, on_type[i]));
        a.variadic = take("...");
        a.name     = ident();
        a.dflt     = parse_default();
        vec_push(&out, a);
        take(",");
    }
    return out;
}

/**
 * Tell whether a token starts an iterable, maplike or setlike declaration.
 * @param t (Str)
 * @return (bool)
 */
static bool is_iter(Str t) {
    return IS(t, "iterable") || IS(t, "async_iterable") || IS(t, "maplike") || IS(t, "setlike");
}

/**
 * Parse the members of an interface, mixin or namespace, with the braces.
 * @return (Members)
 */
static Members parse_members(void) {
    Members out = {0};
    want("{");
    while (!take("}")) {
        Member* m = arena_new(&mem, Member);
        m->ext    = parse_ext();
        Str t = peek(), t1 = peek_at(1);
        if (take("const")) {
            m->kind = M_CONST;
            m->type = parse_type();
            m->name = ident();
            want("=");
            m->value = next();
        } else if (IS(t, "constructor") && IS(t1, "(")) {
            next();
            m->kind = M_CTOR;
            m->name = t;
            m->args = parse_args();
        } else if (is_iter(t) || (IS(t, "readonly") && (IS(t1, "maplike") || IS(t1, "setlike"))) ||
                   (IS(t, "async") && IS(t1, "iterable"))) {
            m->kind     = M_ITER;
            m->readonly = take("readonly");
            m->name     = next();
            if (IS(m->name, "async")) {
                Str of  = next();
                m->name = F("async_" STR_FMT, STR_ARG(of));
            }
            want("<");
            do
                vec_push(&m->subs, parse_type());
            while (take(","));
            want(">");
            if (IS(peek(), "("))
                parse_args();
        } else {
            m->is_static = take("static");
            while (take("getter") || take("setter") || take("deleter")) {
            }
            if (take("stringifier")) {
                m->stringifier = true;
                if (take(";")) {
                    m->kind      = M_OP;
                    m->name      = S("toString");
                    m->type      = type_new(S("DOMString"));
                    m->is_static = false;
                    vec_push(&out, m);
                    continue;
                }
            }
            take("inherit");
            bool ro = take("readonly");
            if (take("attribute")) {
                m->kind     = M_ATTR;
                m->readonly = ro;
                m->quiet    = quiet;
                m->type     = parse_type();
                m->name     = ident();
            } else {
                m->kind = M_OP;
                m->type = parse_type();
                m->name = IS(peek(), "(") ? S("") : ident();
                m->args = parse_args();
            }
        }
        vec_push(&out, m);
        want(";");
    }
    return out;
}

/**
 * Create and register an interface.
 * @param name (Str)
 * @param parent (Str)
 * @param ext (Exts)
 * @param ms (Members)
 * @return (Iface*)
 */
static Iface* iface_new(Str name, Str parent, Exts ext, Members ms) {
    Iface* i   = arena_new(&mem, Iface);
    i->name    = name;
    i->parent  = parent;
    i->ext     = ext;
    i->members = ms;
    map_set(&ifaces, name, i);
    vec_push(&all_ifaces, i);
    return i;
}

/**
 * Parse an interface or namespace after its keyword; partial ones wait in partials.
 * @param e (Exts)
 * @param partial (bool)
 * @param is_namespace (bool)
 * @return (void)
 */
static void parse_interface(Exts e, bool partial, bool is_namespace) {
    Str n = ident(), parent = take(":") ? ident() : NONE;
    Members ms = parse_members();
    if (partial) {
        const Ext *secure = ext_get(&e, "SecureContext"), *exposed = ext_get(&e, "Exposed");
        for (size_t i = 0; i < ms.n; i++) {
            if (secure)
                ext_default(&ms.p[i]->ext, *secure);
            if (exposed)
                ext_default(&ms.p[i]->ext, *exposed);
        }
        vec_push(&partials, (Partial){n, e, ms});
    } else if (!iface_of(n))
        iface_new(n, parent, e, ms)->is_namespace = is_namespace;
}

/**
 * Parse a dictionary after its keyword; the first definition of a name wins.
 * @param partial (bool)
 * @return (void)
 */
static void parse_dictionary(bool partial) {
    Str n = ident(), parent = take(":") ? ident() : NONE;
    DictMembers ms = {0};
    want("{");
    while (!take("}")) {
        Exts e       = parse_ext();
        DictMember m = {.required = take("required")};
        m.type       = parse_type();
        for (size_t i = 0; i < e.n; i++)
            ext_set(&m.type->ext, e.p[i]);
        m.name = ident();
        m.dflt = parse_default();
        vec_push(&ms, m);
        want(";");
    }
    if (partial) {
        vec_push(&dpartials, (DPartial){n, ms});
        return;
    }
    if (map_has(&dicts, n))
        return;
    Dict* d = arena_new(&mem, Dict);
    *d      = (Dict){n, parent, ms, -1};
    map_set(&dicts, n, d);
}

/**
 * Parse one top-level definition with its semicolon.
 * @return (void)
 */
static void parse_definition(void) {
    Exts e       = parse_ext();
    bool partial = take("partial");
    Str k        = next();
    if (IS(k, "callback") && take("interface")) {
        Str n      = ident();
        Members ms = parse_members();
        Iface* i   = iface_of(n);
        if (!i)
            i = iface_new(n, NONE, e, ms);
        i->callback = true;
    } else if (IS(k, "callback")) {
        Str n = ident();
        want("=");
        parse_type();
        parse_args();
        Exts* x = arena_new(&mem, Exts);
        *x      = e;
        map_set(&callbacks, n, x);
    } else if (IS(k, "interface") && take("mixin")) {
        Str n      = ident();
        Members ms = parse_members();
        Mixin* x   = map_get(&mixins, n);
        if (!x) {
            x       = arena_new(&mem, Mixin);
            x->name = n;
            map_set(&mixins, n, x);
            vec_push(&all_mixins, x);
        }
        for (size_t i = 0; i < ms.n; i++) {
            ms.p[i]->origin = n;
            vec_push(&x->ms, ms.p[i]);
        }
    } else if (IS(k, "interface") || IS(k, "namespace"))
        parse_interface(e, partial, IS(k, "namespace"));
    else if (IS(k, "dictionary"))
        parse_dictionary(partial);
    else if (IS(k, "enum")) {
        Enum* x = arena_new(&mem, Enum);
        x->name = ident();
        x->id   = -1;
        want("{");
        while (!take("}")) {
            Str v = next();
            if (!IS(v, ","))
                vec_push(&x->vals, str_sub(v, 1, v.n - 1));
        }
        if (!map_has(&enums, x->name))
            map_set(&enums, x->name, x);
    } else if (IS(k, "typedef")) {
        Type* t = parse_type();
        Str n   = ident();
        if (!map_has(&typedefs, n))
            map_set(&typedefs, n, t);
    } else {
        want("includes");
        Str m = ident();
        vec_push(&includes, (Include){strip_(k), m});
    }
    want(";");
}

static const char* const handler_specs[] = {"html",
                                            "dom",
                                            "uievents",
                                            "pointerevents",
                                            "touch-events",
                                            "selection-api",
                                            "css-animations",
                                            "css-transitions",
                                            "cssom-view",
                                            "fullscreen",
                                            "clipboard-apis",
                                            "css-scroll-snap-2",
                                            "pointerlock",
                                            "gamepad",
                                            "service-workers",
                                            "notifications",
                                            "push-api",
                                            "background-sync"};
#define IDL_DIR "third_party/wpt/interfaces/"

static const char before[] = "enum ImageOrientation { \"from-image\", \"flipY\", \"none\" };";

static const char beyond[] =
    "partial interface ShadowRoot { Element? elementFromPoint(double x, double y); "
    "sequence<Element> elementsFromPoint(double x, double y); };\n"
    "partial interface Element { undefined scrollIntoViewIfNeeded(optional boolean center = "
    "true); };\n"
    "partial interface Document { Range? caretRangeFromPoint(optional double x = 0, optional "
    "double y = 0); };\n"
    "partial interface Animation { attribute (TimelineRangeOffset or CSSNumericValue or "
    "CSSKeywordValue or DOMString) rangeStart; attribute (TimelineRangeOffset or CSSNumericValue "
    "or CSSKeywordValue or DOMString) rangeEnd; };\n"
    "partial interface mixin GlobalEventHandlers { attribute EventHandler onmousewheel; };\n"
    "partial interface WheelEvent { readonly attribute long wheelDelta; readonly attribute long "
    "wheelDeltaX; readonly attribute long wheelDeltaY; };\n"
    "partial namespace console { undefined timeStamp(any... data); undefined profile(any... data); "
    "undefined profileEnd(any... data); };\n"
    "partial dictionary DisplayMediaStreamOptions { boolean preferCurrentTab = false; };\n"
    "partial interface mixin WindowOrWorkerGlobalScope { readonly attribute DOMString "
    "crossOriginEmbedderPolicy; };\n"
    "callback StorageUsageCallback = undefined (unsigned long long usage, unsigned long long "
    "quota);\n"
    "callback StorageQuotaCallback = undefined (unsigned long long granted);\n"
    "callback StorageErrorCallback = undefined (DOMException error);\n"
    "[Exposed=Window, LegacyNoInterfaceObject] interface DeprecatedStorageQuota { undefined "
    "queryUsageAndQuota(StorageUsageCallback success, optional StorageErrorCallback error); "
    "undefined requestQuota(unsigned long long bytes, optional StorageQuotaCallback success, "
    "optional StorageErrorCallback error); };\n"
    "partial interface Navigator { [SameObject] readonly attribute DeprecatedStorageQuota "
    "webkitTemporaryStorage; };\n"
    "partial interface WebTransportDatagramDuplexStream { readonly attribute WritableStream "
    "writable; };";

/**
 * Parse one IDL file; a syntax error is printed and ends that file only.
 * @param name (Str)
 * @return (void)
 */
static void load_file(Str name) {
    if (str_find(name, S(".tentative.")) >= 0 || IS(name, "testutils.idl"))
        return;
    quiet = true;
    for (size_t i = 0; i < ARRAY_LEN(handler_specs); i++)
        if (str_eq(str_sub(name, 0, name.n - 4), str_c(handler_specs[i])))
            quiet = false;
    tokenize(gen_read(F(IDL_DIR STR_FMT, STR_ARG(name)).p));
    if (setjmp(bad)) {
        fprintf(stderr, "gen_idl: " STR_FMT ": " STR_FMT "\n", STR_ARG(name), STR_ARG(bad_why));
        return;
    }
    while (at < toks.n)
        parse_definition();
}

/**
 * Parse definitions of our own.
 * @param text (const char*)
 * @return (void)
 */
static void load_own(const char* text) {
    quiet = false;
    tokenize(str_c(text));
    if (setjmp(bad))
        panic("gen_idl: " STR_FMT, STR_ARG(bad_why));
    while (at < toks.n)
        parse_definition();
}

/**
 * Parse all IDL files, then merge partials and mixins into their interfaces.
 * @return (void)
 */
static void load(void) {
    StrVec files = gen_list(IDL_DIR, ".idl");
    load_own(before);
    load_file(S("dom.idl"));
    load_file(S("html.idl"));
    for (size_t i = 0; i < files.n; i++)
        if (!IS(files.p[i], "dom.idl") && !IS(files.p[i], "html.idl"))
            load_file(files.p[i]);
    load_own(beyond);
    for (size_t i = 0; i < partials.n; i++) {
        Iface* f = iface_of(partials.p[i].name);
        if (!f)
            continue;
        for (size_t k = 0; k < partials.p[i].ms.n; k++)
            vec_push(&f->members, partials.p[i].ms.p[k]);
        for (size_t k = 0; k < partials.p[i].ext.n; k++)
            if (!IS(partials.p[i].ext.p[k].name, "SecureContext"))
                ext_default(&f->ext, partials.p[i].ext.p[k]);
    }
    for (size_t i = 0; i < dpartials.n; i++) {
        Dict* d = map_get(&dicts, dpartials.p[i].name);
        for (size_t k = 0; d && k < dpartials.p[i].ms.n; k++)
            vec_push(&d->ms, dpartials.p[i].ms.p[k]);
    }
    Map seen = {0};
    for (size_t i = 0; i < includes.n; i++) {
        Iface* f = iface_of(includes.p[i].iface);
        Mixin* m = map_get(&mixins, includes.p[i].mixin);
        Str key =
            F(STR_FMT " " STR_FMT, STR_ARG(includes.p[i].iface), STR_ARG(includes.p[i].mixin));
        if (!f || !m || map_has(&seen, key))
            continue;
        map_set(&seen, key, f);
        for (size_t k = 0; k < m->ms.n; k++)
            vec_push(&f->members, m->ms.p[k]);
    }
}

typedef struct Impl {
    Str kind, iface, name;
} Impl;

static VEC(Impl) impls;
static Map impl_set, classes;
static StrVec class_names, exposed_names;

/**
 * Return the key of an implementation in impl_set: "KIND Iface name".
 * @param kind (Str)
 * @param iface (Str)
 * @param name (Str)
 * @return (Str)
 */
static Str impl_key(Str kind, Str iface, Str name) {
    return F(STR_FMT " " STR_FMT " " STR_FMT, STR_ARG(kind), STR_ARG(iface), STR_ARG(name));
}

/**
 * Tell whether src/web implements this member.
 * @param kind (const char*)
 * @param iface (Str)
 * @param name (Str)
 * @return (bool)
 */
static bool has_impl(const char* kind, Str iface, Str name) {
    return map_has(&impl_set, impl_key(str_c(kind), iface, name));
}

/**
 * Record an implementation, once.
 * @param kind (Str)
 * @param iface (Str)
 * @param name (Str)
 * @return (void)
 */
static void add_impl(Str kind, Str iface, Str name) {
    Str k = impl_key(kind, iface, name);
    if (map_has(&impl_set, k))
        return;
    map_set(&impl_set, k, &impl_set);
    vec_push(&impls, (Impl){kind, iface, name});
}

/**
 * Return the first position at or after p that is not white space.
 * @param p (const char*)
 * @param e (const char*)
 * @return (const char*)
 */
static const char* skip_ws(const char* p, const char* e) {
    while (p < e && (ch_ws(*p) || *p == '\v'))
        p++;
    return p;
}

/**
 * Return the word at p, empty when there is none.
 * @param p (const char*)
 * @param e (const char*)
 * @return (Str)
 */
static Str word_at(const char* p, const char* e) {
    const char* s = p;
    while (p < e && gen_word_ch(*p))
        p++;
    return str_n(s, (size_t)(p - s));
}

/**
 * Return the parenthesized text that starts at *p == '(', without nested parentheses unless nest. n
 * is 0 and p NULL when it is not closed that way.
 * @param p (const char*)
 * @param e (const char*)
 * @param nest (bool)
 * @return (Str)
 */
static Str parens(const char* p, const char* e, bool nest) {
    int depth = 0;
    for (const char* q = p; q < e; q++) {
        if (*q == '(' && ++depth > 1 + nest)
            return NONE;
        if (*q == ')' && !--depth)
            return str_n(p + 1, (size_t)(q - p - 1));
    }
    return NONE;
}

/**
 * Split at commas and trim the parts.
 * @param s (Str)
 * @return (StrVec)
 */
static StrVec comma_list(Str s) {
    StrVec v = {0};
    Str f;
    for (Split sp = gen_split(s); gen_next(&sp, ',', &f);)
        vec_push(&v, str_trim(f));
    return v;
}

/**
 * Append every WEB_OP(...), WEB_GET(...), WEB_SET(...), WEB_CTOR(...) and WEB_CLASS(...) in the
 * body of a macro to out.
 * @param body (Str)
 * @param out (StrVec*)
 * @return (void)
 */
static void web_decls(Str body, StrVec* out) {
    static const char* const kinds[] = {"WEB_OP(", "WEB_GET(", "WEB_SET(", "WEB_CTOR(",
                                        "WEB_CLASS("};
    const char* e                    = body.p + body.n;
    for (const char* p = body.p; p < e; p++) {
        Str r    = str_n(p, (size_t)(e - p));
        size_t n = 0;
        for (size_t k = 0; k < ARRAY_LEN(kinds); k++)
            if (str_starts(r, str_c(kinds[k])))
                n = strlen(kinds[k]) - 1;
        const char* q = n ? memchr(p, ')', r.n) : NULL;
        if (!q)
            continue;
        vec_push(out, str_n(p, (size_t)(q + 1 - p)));
        p = q;
    }
}

/**
 * Return text with every word that is a parameter replaced by its argument.
 * @param text (Str)
 * @param params (const StrVec*)
 * @param args (const StrVec*)
 * @return (Str)
 */
static Str substitute(Str text, const StrVec* params, const StrVec* args) {
    Buf b = {0};
    for (const char *p = text.p, *e = p + text.n; p < e;) {
        Str w = word_at(p, e);
        if (!w.n) {
            buf_putc(&b, *p++);
            continue;
        }
        p += w.n;
        for (size_t i = MIN(params->n, args->n); i-- > 0;)
            if (str_eq(params->p[i], w)) {
                w = args->p[i];
                break;
            }
        buf_puts(&b, w);
    }
    return buf_str(&b);
}

typedef struct FileScope {
    const char *p, *e;
    int depth;
} FileScope;

/**
 * Return the end of a line, or of several joined by backslashes.
 * @param p (const char*)
 * @param e (const char*)
 * @return (const char*)
 */
static const char* line_end(const char* p, const char* e) {
    while (p < e && *p != '\n')
        p += *p == '\\' && p + 1 < e ? 2 : 1;
    return p;
}

/**
 * Return the end of the comment, literal or preprocessor directive at p, or p when there is none.
 * @param p (const char*)
 * @param e (const char*)
 * @return (const char*)
 */
static const char* skip_opaque(const char* p, const char* e) {
    Str rest = str_n(p, (size_t)(e - p));
    if (str_starts(rest, S("/*"))) {
        ptrdiff_t n = gen_find_from(rest, S("*/"), 2);
        return n < 0 ? e : p + n + 2;
    }
    if (*p == '#' || str_starts(rest, S("//")))
        return line_end(p, e);
    if (*p != '"' && *p != '\'')
        return p;
    const char* q = p + 1;
    while (q < e && *q != *p)
        q += *q == '\\' ? 2 : 1;
    return q < e ? q + 1 : e;
}

/**
 * Take the next word outside braces, comments, literals and directives; false at the end.
 * @param s (FileScope*)
 * @param w (Str*)
 * @return (bool)
 */
static bool scope_word(FileScope* s, Str* w) {
    while (s->p < s->e) {
        const char* q = skip_opaque(s->p, s->e);
        if (q > s->p) {
            s->p = q;
            continue;
        }
        *w = word_at(s->p, s->e);
        if (!w->n) {
            s->depth += (*s->p == '{') - (*s->p == '}');
            s->p++;
            continue;
        }
        s->p += w->n;
        if (!s->depth)
            return true;
    }
    return false;
}

typedef struct Macro {
    Str name, body;
    StrVec params, decls;
} Macro;

typedef VEC(Macro) Macros;

/**
 * Read the function-like macro whose #define starts at p; false when it is no such macro.
 * @param p (const char*)
 * @param e (const char*)
 * @param m (Macro*)
 * @return (bool)
 */
static bool read_macro(const char* p, const char* e, Macro* m) {
    *m            = (Macro){.name = word_at(p + 8, e)};
    const char* q = m->name.p + m->name.n;
    if (!m->name.n || q >= e || *q != '(')
        return false;
    const char* close = memchr(q, ')', (size_t)(e - q));
    if (!close || close + 1 >= e || close[1] != ' ')
        return false;
    m->params = comma_list(str_n(q + 1, (size_t)(close - q - 1)));
    p         = close + 2;
    m->body   = str_n(p, (size_t)(line_end(p, e) - p));
    return true;
}

/**
 * Return the WEB_* declarations a macro stands for, in terms of its parameters: its own, and those
 * of the file's other macros that it uses.
 * @param ms (const Macros*)
 * @param m (const Macro*)
 * @return (StrVec)
 */
static StrVec macro_decls(const Macros* ms, const Macro* m) {
    StrVec decls = {0};
    for (size_t k = 0; k < m->decls.n; k++)
        vec_push(&decls, m->decls.p[k]);
    for (const char *p = m->body.p, *e = p + m->body.n; p < e;) {
        Str w = word_at(p, e);
        p += w.n ? w.n : 1;
        Str in = w.n && p < e && *p == '(' ? parens(p, e, false) : NONE;
        if (!in.p)
            continue;
        p                 = in.p + in.n + 1;
        const Macro* leaf = NULL;
        for (size_t k = 0; k < ms->n; k++)
            if (str_eq(ms->p[k].name, w))
                leaf = &ms->p[k];
        if (!leaf || leaf == m)
            continue;
        StrVec args = comma_list(in);
        for (size_t k = 0; k < leaf->decls.n; k++)
            vec_push(&decls, substitute(leaf->decls.p[k], &leaf->params, &args));
    }
    return decls;
}

/**
 * Append the declarations of a macro for every use of it at file scope, one a line.
 * @param text (Str)
 * @param m (const Macro*)
 * @param decls (const StrVec*)
 * @param out (Buf*)
 * @return (void)
 */
static void expand_uses(Str text, const Macro* m, const StrVec* decls, Buf* out) {
    FileScope s = {.p = text.p, .e = text.p + text.n};
    for (Str w; scope_word(&s, &w);) {
        if (!str_eq(w, m->name) || s.p >= s.e || *s.p != '(')
            continue;
        Str in = parens(s.p, s.e, true);
        if (!in.p)
            continue;
        s.p         = in.p + in.n + 1;
        StrVec args = comma_list(in);
        for (size_t k = 0; k < decls->n; k++) {
            buf_puts(out, substitute(decls->p[k], &m->params, &args));
            buf_putc(out, '\n');
        }
    }
}

/**
 * Return, one a line, the declarations that the file's own macros around WEB_* stand for.
 * @param text (Str)
 * @return (Str)
 */
static Str expand_macros(Str text) {
    Macros ms     = {0};
    const char* e = text.p + text.n;
    Buf out       = {0};
    for (const char* p = text.p; p < e; p = line_end(p, e) + 1) {
        Macro m;
        if (!str_starts(str_n(p, (size_t)(e - p)), S("#define ")) || !read_macro(p, e, &m))
            continue;
        web_decls(m.body, &m.decls);
        vec_push(&ms, m);
    }
    for (size_t i = 0; i < ms.n; i++) {
        StrVec decls = macro_decls(&ms, &ms.p[i]);
        if (decls.n)
            expand_uses(text, &ms.p[i], &decls, &out);
    }
    return buf_str(&out);
}

/**
 * Record what the WEB_* declaration at p says; one of an unknown kind is ignored.
 * @param p (const char*)
 * @param e (const char*)
 * @return (void)
 */
static void scan_decl(const char* p, const char* e) {
    Str kind = word_at(p + 4, e);
    p        = kind.p + kind.n;
    if (p >= e || *p++ != '(')
        return;
    if (IS(kind, "EXPOSE")) {
        const char* close = memchr(p, ')', (size_t)(e - p));
        while (close && p < close) {
            Str w = word_at(p, close);
            if (w.n)
                vec_push(&exposed_names, w);
            p += w.n ? w.n : 1;
        }
        return;
    }
    Str i = word_at(skip_ws(p, e), e);
    p     = skip_ws(i.p + i.n, e);
    if (!i.n || p >= e)
        return;
    if (IS(kind, "CTOR") || IS(kind, "FACTORY")) {
        if (*p == ')')
            add_impl(kind, i, S(""));
    } else if (*p != ',')
        return;
    else if (IS(kind, "CLASS")) {
        map_set(&classes, i, &classes);
        vec_push(&class_names, i);
    } else if (IS(kind, "OP") || IS(kind, "GET") || IS(kind, "SET")) {
        Str m = word_at(skip_ws(p + 1, e), e);
        p     = skip_ws(m.p + m.n, e);
        if (m.n && p < e && *p == ')')
            add_impl(kind, i, m);
    }
}

/**
 * Collect the implementations declared by WEB_* in src/web, wherever it stands on a line.
 * @return (void)
 */
static void scan(void) {
    StrVec files = gen_list("src/web", ".c");
    for (size_t i = 0; i < files.n; i++) {
        Buf b = {0};
        if (str_ends(files.p[i], S("idl_gen.c")) ||
            !file_read(F("src/web/" STR_FMT, STR_ARG(files.p[i])).p, &b))
            continue;
        Str text[] = {buf_str(&b), expand_macros(buf_str(&b))};
        for (size_t k = 0; k < ARRAY_LEN(text); k++) {
            FileScope s = {.p = text[k].p, .e = text[k].p + text[k].n};
            for (Str w; scope_word(&s, &w);)
                if (str_starts(w, S("WEB_")))
                    scan_decl(w.p, s.e);
        }
    }
    gen_sort_uniq(&class_names);
    gen_sort_uniq(&exposed_names);
}

static StrVec out, warnings, factories;
static Map memo;
static int nnamed;
static VEC(Iface*) order;
static VEC(Dict*) dict_ids;
static VEC(Enum*) enum_ids;

/**
 * Return s as a C string literal.
 * @param s (Str)
 * @return (Str)
 */
static Str cstr(Str s) {
    Buf b = {0};
    gen_put_cstr(&b, s);
    return buf_str(&b);
}

/**
 * Append a flag to an expression of flags joined by '|'.
 * @param b (Buf*)
 * @param f (const char*)
 * @return (void)
 */
static void flag(Buf* b, const char* f) {
    if (b->n)
        buf_putc(b, '|');
    buf_puts(b, str_c(f));
}

/**
 * Return the expression of flags, "0" when there are none.
 * @param b (const Buf*)
 * @return (Str)
 */
static Str flags_or_0(const Buf* b) { return b->n ? buf_str(b) : S("0"); }

/**
 * Append a separator unless the buffer is empty.
 * @param b (Buf*)
 * @param s (const char*)
 * @return (void)
 */
static void sep(Buf* b, const char* s) {
    if (b->n)
        buf_puts(b, str_c(s));
}

/**
 * Return s, or "NULL" when it is empty.
 * @param s (Str)
 * @return (Str)
 */
static Str or_null(Str s) { return s.n ? s : S("NULL"); }

/**
 * Tell whether [Exposed] names the scope; without [Exposed] only windows have it.
 * @param ext (const Exts*)
 * @param scope (const char*)
 * @return (bool)
 */
static bool on_scope(const Exts* ext, const char* scope) {
    const Ext* e = ext_get(ext, "Exposed");
    if (!e)
        return !strcmp(scope, "Window");
    if (e->k == X_FLAG)
        return true;
    for (size_t i = 0; i < (e->k == X_LIST ? e->list.n : 1); i++) {
        Str x = e->k == X_LIST ? e->list.p[i] : e->s;
        if (IS(x, "*") || str_eq(x, str_c(scope)) || (IS(x, "Worker") && strstr(scope, "Worker")) ||
            (IS(x, "Worklet") && !strcmp(scope, "AudioWorklet")))
            return true;
    }
    return false;
}

/**
 * Tell whether something is exposed in windows or in any worker or worklet we have.
 * @param ext (const Exts*)
 * @return (bool)
 */
static bool exposed(const Exts* ext) {
    return on_scope(ext, "Window") || on_scope(ext, "DedicatedWorker") ||
           on_scope(ext, "SharedWorker") || on_scope(ext, "ServiceWorker") ||
           on_scope(ext, "AudioWorklet");
}

/**
 * Return the number of a dictionary in web_dicts, assigned on first use.
 * @param d (Dict*)
 * @return (int)
 */
static int dict_id(Dict* d) {
    if (d->id < 0) {
        d->id = (int)dict_ids.n;
        vec_push(&dict_ids, d);
    }
    return d->id;
}

/**
 * Order dictionary members by name, for qsort.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int cmp_dict_member(const void* a, const void* b) {
    return str_cmp(((const DictMember*)a)->name, ((const DictMember*)b)->name);
}

/**
 * Return all members, the parents' first, each dictionary's own sorted by name.
 * @param d (const Dict*)
 * @return (DictMembers)
 */
static DictMembers dict_members(const Dict* d) {
    DictMembers all = {0}, own = {0};
    if (!d)
        return all;
    all = dict_members(d->parent.n ? map_get(&dicts, d->parent) : NULL);
    for (size_t i = 0; i < d->ms.n; i++) {
        bool dup = false;
        for (size_t k = 0; k < own.n; k++)
            dup |= str_eq(own.p[k].name, d->ms.p[i].name);
        if (!dup)
            vec_push(&own, d->ms.p[i]);
    }
    if (own.n)
        qsort(own.p, own.n, sizeof *own.p, cmp_dict_member);
    for (size_t i = 0; i < own.n; i++)
        vec_push(&all, own.p[i]);
    return all;
}

/**
 * Return a copy of t with its typedefs resolved.
 * @param t (const Type*)
 * @return (Type*)
 */
static Type* resolve(const Type* t) {
    bool null = t->null;
    Exts ext  = ext_copy(&t->ext);
    for (Type* d; !t->subs.n && (d = map_get(&typedefs, t->name));) {
        t = d;
        null |= t->null;
        for (size_t i = 0; i < t->ext.n; i++)
            ext_set(&ext, t->ext.p[i]);
    }
    Type* r = type_new(t->name);
    r->subs = t->subs;
    r->null = null;
    r->ext  = ext;
    return r;
}

/**
 * Append the flattened member types of a union to to; true when null is allowed.
 * @param t (const Type*)
 * @param to (Types*)
 * @return (bool)
 */
static bool flat_union(const Type* t, Types* to) {
    bool null = t->null;
    for (size_t i = 0; i < t->subs.n; i++) {
        Type* r = resolve(t->subs.p[i]);
        null |= r->null;
        if (IS(r->name, "union")) {
            const size_t first = to->n;
            null |= flat_union(r, to);
            for (size_t k = first; k < to->n; k++)
                for (size_t j = 0; j < r->ext.n; j++)
                    ext_set(&to->p[k]->ext, r->ext.p[j]);
        } else {
            r->null = false;
            vec_push(to, r);
        }
    }
    return null;
}

static const struct {
    const char *idl, *kind, *ref;
} simple_types[] = {
    {"byte", "BYTE", "0"},
    {"octet", "OCTET", "0"},
    {"short", "SHORT", "0"},
    {"unsigned short", "USHORT", "0"},
    {"long", "LONG", "0"},
    {"unsigned long", "ULONG", "0"},
    {"long long", "LLONG", "0"},
    {"unsigned long long", "ULLONG", "0"},
    {"float", "FLOAT", "0"},
    {"unrestricted float", "UFLOAT", "0"},
    {"double", "DOUBLE", "0"},
    {"unrestricted double", "UDOUBLE", "0"},
    {"boolean", "BOOL", "0"},
    {"any", "ANY", "0"},
    {"object", "OBJECT", "0"},
    {"symbol", "SYMBOL", "0"},
    {"undefined", "UNDEF", "0"},
    {"bigint", "BIGINT", "0"},
    {"DOMString", "STR", "0"},
    {"CSSOMString", "STR", "0"},
    {"ByteString", "BYTESTR", "0"},
    {"USVString", "USV", "0"},
    {"ArrayBuffer", "BUFFER", "0"},
    {"SharedArrayBuffer", "BUFFER", "0"},
    {"DataView", "TYPED", "JS_DATAVIEW"},
    {"Int8Array", "TYPED", "JS_I8"},
    {"Uint8Array", "TYPED", "JS_U8"},
    {"Uint8ClampedArray", "TYPED", "JS_U8C"},
    {"Int16Array", "TYPED", "JS_I16"},
    {"Uint16Array", "TYPED", "JS_U16"},
    {"Int32Array", "TYPED", "JS_I32"},
    {"Uint32Array", "TYPED", "JS_U32"},
    {"Float16Array", "TYPED", "JS_F16"},
    {"Float32Array", "TYPED", "JS_F32"},
    {"Float64Array", "TYPED", "JS_F64"},
    {"BigInt64Array", "TYPED", "JS_BI64"},
    {"BigUint64Array", "TYPED", "JS_BU64"},
    {"ArrayBufferView", "VIEW", "0"},
    {"Promise", "PROMISE", "0"},
    {"WindowProxy", "WINDOWPROXY", "WI_Window"},
};

static const struct {
    const char *ext, *flag;
} type_flags[] = {
    {"Clamp", "WTF_CLAMP"},
    {"EnforceRange", "WTF_ENFORCE"},
    {"LegacyNullToEmptyString", "WTF_NULL_EMPTY"},
    {"AllowShared", "WTF_SHARED"},
    {"AllowResizable", "WTF_RESIZABLE"},
};

/**
 * Return the name of a static array with this content, defined on first use.
 * @param ctype (const char*)
 * @param prefix (const char*)
 * @param body (Str)
 * @return (Str)
 */
static Str named(const char* ctype, const char* prefix, Str body) {
    Str key   = F("%s " STR_FMT, ctype, STR_ARG(body));
    Str* name = map_get(&memo, key);
    if (!name) {
        name  = arena_new(&mem, Str);
        *name = F("%s%d", prefix, ++nnamed);
        map_set(&memo, key, name);
        vec_push(&out, F("static const %s " STR_FMT "[] = {" STR_FMT "};", ctype, STR_ARG(*name),
                         STR_ARG(body)));
    }
    return *name;
}

static Str type_init(const Type* t);

/**
 * Return the name of a WebType array for these types.
 * @param ts (const Types*)
 * @return (Str)
 */
static Str type_array(const Types* ts) {
    Buf b = {0};
    for (size_t i = 0; i < ts->n; i++) {
        sep(&b, ", ");
        buf_puts(&b, type_init(ts->p[i]));
    }
    return named("WebType", "t", buf_str(&b));
}

/**
 * Return the name of a WebType array that holds just this type.
 * @param t (const Type*)
 * @return (Str)
 */
static Str type_ref(const Type* t) { return type_array(&(Types){.p = &(Type*){(Type*)t}, .n = 1}); }

/**
 * Return the members of the union r that the bindings can tell apart; true in null for a null one.
 * @param r (const Type*)
 * @param null (bool*)
 * @return (Types)
 */
static Types union_members(const Type* r, bool* null) {
    Types all = {0}, subs = {0};
    *null |= flat_union(r, &all);
    for (size_t i = 0; i < all.n; i++) {
        Iface* u = iface_of(all.p[i]->name);
        if (!u || u->used || u->callback)
            vec_push(&subs, all.p[i]);
    }
    return subs;
}

typedef struct TypeInit {
    const char* kind;
    Str ref, sub, name;
    int nsub;
    bool nonobj;
} TypeInit;

/**
 * Fill in the fields for a type with type arguments; false when r is none.
 * @param r (const Type*)
 * @param o (TypeInit*)
 * @return (bool)
 */
static bool generic_init(const Type* r, TypeInit* o) {
    if (IS(r->name, "sequence") || IS(r->name, "FrozenArray") || IS(r->name, "ObservableArray"))
        o->kind = "SEQ";
    else if (IS(r->name, "async_sequence"))
        o->kind = "ASYNCSEQ";
    else if (IS(r->name, "record"))
        o->kind = "RECORD";
    else
        return false;
    o->sub  = type_array(&r->subs);
    o->nsub = IS(r->name, "record") ? 2 : 1;
    return true;
}

/**
 * Fill in the fields for a type the IDL defines; an unknown name becomes any, with a warning.
 * @param n (Str)
 * @param o (TypeInit*)
 * @return (void)
 */
static void named_init(Str n, TypeInit* o) {
    Dict* d;
    Enum* en;
    Iface* f = iface_of(n);
    if ((en = map_get(&enums, n))) {
        if (en->id < 0) {
            en->id = (int)enum_ids.n;
            vec_push(&enum_ids, en);
        }
        o->kind = "ENUM";
        o->ref  = F("%d", en->id);
        return;
    }
    if ((d = map_get(&dicts, n))) {
        o->kind = "DICT";
        o->ref  = F("%d", dict_id(d));
        return;
    }
    if (map_has(&callbacks, n) || IS(n, "Function") || IS(n, "VoidFunction")) {
        Exts* x   = map_get(&callbacks, n);
        o->kind   = "CALLBACK";
        o->name   = n;
        o->nonobj = x && ext_get(x, "LegacyTreatNonObjectAsNull");
        return;
    }
    if (f && f->used && !f->callback) {
        o->kind = "IFACE";
        o->ref  = F("WI_" STR_FMT, STR_ARG(n));
        return;
    }
    o->kind = !f ? "ANY" : f->callback ? "CBIFACE" : "ABSENT";
    o->name = n;
    if (!f)
        vec_push(&warnings, F("unknown type " STR_FMT, STR_ARG(n)));
}

/**
 * Return the C initializer of the WebType for a type; may number enums and dictionaries.
 * @param t (const Type*)
 * @return (Str)
 */
static Str type_init(const Type* t) {
    Type* r       = resolve(t);
    TypeInit o    = {.ref = S("0"), .sub = S("NULL"), .name = NONE};
    bool nullable = r->null, trusted = false;
    for (size_t i = 0; i < ARRAY_LEN(simple_types); i++)
        if (str_eq(r->name, str_c(simple_types[i].idl))) {
            o.kind = simple_types[i].kind;
            o.ref  = str_c(simple_types[i].ref);
        }
    if (!o.kind && IS(r->name, "union")) {
        Types subs = union_members(r, &nullable);
        if (subs.n == 1) {
            subs.p[0]->null |= nullable;
            return type_init(subs.p[0]);
        }
        o.kind = "UNION";
        for (size_t i = 0; i < subs.n; i++)
            trusted |= str_starts(subs.p[i]->name, S("Trusted"));
        o.sub  = type_array(&subs);
        o.nsub = (int)subs.n;
    } else if (!o.kind && !generic_init(r, &o))
        named_init(r->name, &o);
    Buf fl = {0};
    if (r->null)
        flag(&fl, "WTF_NULL");
    for (size_t i = 0; i < ARRAY_LEN(type_flags); i++)
        if (ext_get(&r->ext, type_flags[i].ext))
            flag(&fl, type_flags[i].flag);
    if (IS(r->name, "SharedArrayBuffer"))
        flag(&fl, "WTF_SHARED");
    if (nullable && !r->null)
        flag(&fl, "WTF_NULL");
    if (o.nonobj)
        flag(&fl, "WTF_NONOBJ_NULL");
    if (trusted)
        flag(&fl, "WTF_TRUSTED");
    return F("{WT_%s, " STR_FMT ", " STR_FMT ", " STR_FMT ", %d, " STR_FMT "}", o.kind,
             STR_ARG(flags_or_0(&fl)), STR_ARG(o.ref), STR_ARG(o.sub), o.nsub,
             STR_ARG(o.name.n ? cstr(o.name) : S("NULL")));
}

/**
 * Return the initializer fields for a default value; a NULL Str means none.
 * @param d (Str)
 * @return (Str)
 */
static Str default_init(Str d) {
    if (!d.p)
        return S(".dk = WD_NONE");
    if (IS(d, "null"))
        return S(".dk = WD_NULL");
    if (IS(d, "true"))
        return S(".dk = WD_TRUE");
    if (IS(d, "false"))
        return S(".dk = WD_FALSE");
    if (IS(d, "{}") || IS(d, "[]"))
        return S(".dk = WD_EMPTY");
    if (IS(d, "undefined"))
        return S(".dk = WD_UNDEF");
    if (d.p[0] == '"')
        return F(".dk = WD_STR, .str = " STR_FMT, STR_ARG(d));
    if (str_ends(d, S("Infinity")))
        return F(".dk = WD_NUM, .num = %s1e999", d.p[0] == '-' ? "-" : "");
    return F(".dk = WD_NUM, .num = " STR_FMT, STR_ARG(d));
}

/**
 * Return the name of a WebArg array for these arguments, "NULL" for none.
 * @param args (const Args*)
 * @return (Str)
 */
static Str arg_array(const Args* args) {
    if (!args->n)
        return S("NULL");
    Buf b = {0};
    for (size_t i = 0; i < args->n; i++) {
        const Arg* a = &args->p[i];
        Str t        = type_ref(a->type);
        sep(&b, ", ");
        buf_printf(&b,
                   "{.name = " STR_FMT ", .t = " STR_FMT
                   ", .optional = %d, .variadic = %d, " STR_FMT "}",
                   STR_ARG(cstr(a->name)), STR_ARG(t), a->optional, a->variadic,
                   STR_ARG(default_init(a->dflt)));
    }
    return named("WebArg", "a", buf_str(&b));
}

/**
 * Return the WebSig initializer of one overload and the number of required arguments.
 * @param m (const Member*)
 * @param required (int*)
 * @return (Str)
 */
static Str sig(const Member* m, int* required) {
    int req = 0;
    while (req < (int)m->args.n && !m->args.p[req].optional && !m->args.p[req].variadic)
        req++;
    *required = req;
    Str a = arg_array(&m->args), t = m->type ? type_ref(m->type) : S("NULL");
    return F("{" STR_FMT ", %d, %d, %d, " STR_FMT "}", STR_ARG(a), (int)m->args.n, req,
             m->args.n && vec_last(&m->args).variadic, STR_ARG(t));
}

/**
 * Return the array of the overloads' signatures; length: the fewest required arguments.
 * @param ms (const Members*)
 * @param length (int*)
 * @return (Str)
 */
static Str sig_array(const Members* ms, int* length) {
    Buf b = {0};
    for (size_t i = 0; i < ms->n; i++) {
        int req;
        Str s   = sig(ms->p[i], &req);
        *length = i ? MIN(*length, req) : req;
        sep(&b, ", ");
        buf_puts(&b, s);
    }
    return named("WebSig", "g", buf_str(&b));
}

/**
 * Return the C function for a member, own or from its mixin; a NULL Str when missing.
 * @param kind (const char*)
 * @param f (const Iface*)
 * @param m (const Member*)
 * @return (Str)
 */
static Str find_impl(const char* kind, const Iface* f, const Member* m) {
    bool twin = false;
    for (size_t i = 0; m->origin.n && i < f->members.n; i++)
        twin |=
            str_eq(f->members.p[i]->name, m->name) && f->members.p[i]->is_static != m->is_static;
    const char* suffix = !strcmp(kind, "GET") ? "_get" : !strcmp(kind, "SET") ? "_set" : "";
    for (int k = twin; k < 2; k++) {
        Str i = k ? m->origin : f->name;
        if (i.n && has_impl(kind, i, m->name))
            return F("wi_" STR_FMT "_" STR_FMT "%s", STR_ARG(i), STR_ARG(m->name), suffix);
    }
    return NONE;
}

static const char* const enumerated[][2] = {
    {"referrerPolicy", "referrerpolicy"},
    {"crossOrigin", "crossorigin"},
    {"decoding", "decoding"},
    {"loading", "loading"},
    {"fetchPriority", "fetchpriority"},
    {"kind", "kind"},
    {"preload", "preload"},
    {"scope", "scope"},
    {"enctype", "enctype"},
    {"encoding", "enctype"},
    {"method", "method"},
    {"formEnctype", "formenctype"},
    {"formMethod", "formmethod"},
    {"as", "as"},
    {"dir", "dir"},
    {"enterKeyHint", "enterkeyhint"},
    {"inputMode", "inputmode"},
    {"popoverTargetAction", "popovertargetaction"},
    {"shadowRootMode", "shadowrootmode"},
    {"shadowRootSlotAssignment", "shadowrootslotassignment"},
    {"colorSpace", "colorspace"},
    {"srcdoc", "srcdoc"},
    {"src", "src"},
    {"type", "type"},
};
static const char* const reflect_kinds[][2] = {
    {"DOMString", "STR"},       {"USVString", "STR"},       {"boolean", "BOOL"},
    {"long", "LONG"},           {"unsigned long", "ULONG"}, {"double", "DOUBLE"},
    {"DOMTokenList", "TOKENS"}, {"Element", "ELEMENT"},
};

/**
 * Tell whether a type name is DOMString or USVString.
 * @param n (Str)
 * @return (bool)
 */
static bool is_str(Str n) { return IS(n, "DOMString") || IS(n, "USVString"); }

/**
 * Return the fields of a string attribute that reflects by its name alone, as DOM does, or NONE.
 * @param m (const Member*)
 * @param t (const Type*)
 * @return (Str)
 */
static Str reflect_by_name(const Member* m, const Type* t) {
    if (!ext_get(&m->ext, "CEReactions") || !(is_str(t->name) || IS(t->name, "union")))
        return NONE;
    for (size_t i = 0; i < ARRAY_LEN(enumerated); i++)
        if (str_eq(m->name, str_c(enumerated[i][0])))
            return F(".rk = WR_%s, .str = \"%s\"", t->null ? "NSTR" : "STR", enumerated[i][1]);
    return NONE;
}

/**
 * Return the WR_ kind that reflects an attribute of type t, NULL when none does.
 * @param e (const Exts*)
 * @param t (const Type*)
 * @param null (bool)
 * @return (const char*)
 */
static const char* reflect_kind(const Exts* e, const Type* t, bool null) {
    if (IS(t->name, "union")) {
        Types subs = {0};
        flat_union(t, &subs);
        t = NULL;
        for (size_t i = 0; i < subs.n && !t; i++)
            if (is_str(subs.p[i]->name))
                t = subs.p[i];
        if (!t)
            return NULL;
    }
    const char* k = NULL;
    for (size_t i = 0; i < ARRAY_LEN(reflect_kinds); i++)
        if (str_eq(t->name, str_c(reflect_kinds[i][0])))
            k = reflect_kinds[i][1];
    if (IS(t->name, "FrozenArray"))
        k = "ELEMENTS";
    else if (!k && iface_of(t->name))
        k = "ELEMENT";
    if (k && ext_get(e, "ReflectURL"))
        k = "URL";
    return k && null && !strcmp(k, "STR") ? "NSTR" : k;
}

/**
 * Return the numeric fields of a reflected attribute, from [ReflectDefault] and [ReflectRange].
 * @param m (const Member*)
 * @param fl (Buf*)
 * @return (Str)
 */
static Str reflect_numbers(const Member* m, Buf* fl) {
    Str num = S("0"), num2 = S("0"), extra = S("");
    const Ext *dflt = ext_get(&m->ext, "ReflectDefault"), *range = ext_get(&m->ext, "ReflectRange");
    if (dflt) {
        num = dflt->s;
        flag(fl, "WRF_DEFAULT");
    }
    if (range) {
        if (range->k != X_LIST || !range->list.n || (dflt && range->list.n < 2))
            panic("bad ReflectRange on " STR_FMT, STR_ARG(m->name));
        num = range->list.p[0];
        if (range->list.n > 1)
            num2 = range->list.p[1];
        flag(fl, "WRF_RANGE");
        if (dflt)
            extra = F(", .num3 = " STR_FMT, STR_ARG(dflt->s));
    }
    return F(".num = " STR_FMT ", .num2 = " STR_FMT STR_FMT,
             STR_ARG(num.n && num.p[0] == '"' ? S("0") : num), STR_ARG(num2), STR_ARG(extra));
}

/**
 * Return the C fields for the [Reflect*] family, or nothing.
 * @param m (const Member*)
 * @param setter_only (bool*)
 * @return (Str)
 */
static Str reflect(const Member* m, bool* setter_only) {
    static const char* const keys[]     = {"Reflect",         "ReflectURL",
                                           "ReflectSetter",   "ReflectNonNegative",
                                           "ReflectPositive", "ReflectPositiveWithFallback"};
    static const char* const flags[][2] = {{"ReflectNonNegative", "WRF_NONNEG"},
                                           {"ReflectPositive", "WRF_POSITIVE"},
                                           {"ReflectPositiveWithFallback", "WRF_FALLBACK"}};
    const Exts* e                       = &m->ext;
    const Ext* key                      = NULL;
    for (size_t i = 0; i < ARRAY_LEN(keys) && !key; i++)
        key = ext_get(e, keys[i]);
    *setter_only  = false;
    const Type* t = resolve(m->type);
    if (!key)
        return reflect_by_name(m, t);
    Str name = key->k == X_STR ? str_sub(key->s, 1, key->s.n - 1) : atom_str(atom_lower(m->name));
    const char* k = reflect_kind(e, t, t->null);
    if (!k)
        return NONE;
    Buf fl = {0};
    for (size_t i = 0; i < ARRAY_LEN(flags); i++)
        if (ext_get(e, flags[i][0]))
            flag(&fl, flags[i][1]);
    Str numbers  = reflect_numbers(m, &fl);
    *setter_only = ext_get(e, "ReflectSetter");
    return F(".rk = WR_%s, .str = " STR_FMT ", .rflags = " STR_FMT ", " STR_FMT, k,
             STR_ARG(cstr(name)), STR_ARG(flags_or_0(&fl)), STR_ARG(numbers));
}

/**
 * Return the init dictionary of an event interface: the type of its constructor's second argument.
 * @param f (const Iface*)
 * @return (Dict*)
 */
static Dict* event_dict(const Iface* f) {
    for (size_t i = 0; i < f->members.n; i++) {
        const Member* m = f->members.p[i];
        Dict* d =
            m->kind == M_CTOR && m->args.n > 1 ? map_get(&dicts, m->args.p[1].type->name) : NULL;
        if (d)
            return d;
    }
    return NULL;
}

/**
 * Tell whether an interface is, or inherits from, the one called from.
 * @param f (const Iface*)
 * @param from (const char*)
 * @return (bool)
 */
static bool derives(const Iface* f, const char* from) {
    for (; f; f = iface_of(f->parent))
        if (str_eq(f->name, str_c(from)))
            return true;
    return false;
}

/**
 * Return the number of an event handler type, or -1 for any other type.
 * @param type (Str)
 * @return (int)
 */
static int handler_slot(Str type) {
    static const char* const types[] = {"EventHandler", "OnErrorEventHandler",
                                        "OnBeforeUnloadEventHandler"};
    for (int i = 0; i < 3; i++)
        if (str_eq(type, str_c(types[i])))
            return i;
    return -1;
}

static const struct {
    const char *ext, *flag;
} member_flags[] = {
    {"CEReactions", "WMF_CE"},
    {"LegacyUnforgeable", "WMF_UNFORGEABLE"},
    {"LegacyLenientThis", "WMF_LENIENT_THIS"},
    {"LegacyLenientSetter", "WMF_LENIENT_SET"},
    {"Replaceable", "WMF_REPLACEABLE"},
    {"SecureContext", "WMF_SECURE"},
    {"Unscopable", "WMF_UNSCOPABLE"},
    {"SameObject", "WMF_SAME"},
    {"CrossOriginIsolated", "WMF_ISOLATED"},
};

/**
 * Tell whether the type of a member is a promise.
 * @param m (const Member*)
 * @return (bool)
 */
static bool returns_promise(const Member* m) { return IS(resolve(m->type)->name, "Promise"); }

/**
 * Append the row of an operation with all its overloads, or note it as missing.
 * @param f (Iface*)
 * @param m (const Member*)
 * @param fl (Buf*)
 * @param rows (StrVec*)
 * @return (void)
 */
static void op_row(Iface* f, const Member* m, Buf* fl, StrVec* rows) {
    Str fn = find_impl("OP", f, m);
    if (!fn.n && m->stringifier)
        for (size_t i = 0; i < f->members.n; i++)
            if (f->members.p[i]->kind == M_ATTR && f->members.p[i]->stringifier) {
                fn = find_impl("GET", f, f->members.p[i]);
                break;
            }
    if (!fn.n && ext_get(&m->ext, "Default"))
        fn = S("web_default_tojson");
    if (!fn.n) {
        vec_push(&f->missing, F(STR_FMT "()", STR_ARG(m->name)));
        return;
    }
    Members overloads = {0};
    for (size_t i = 0; i < f->members.n; i++) {
        Member* o = f->members.p[i];
        if (o->kind == M_OP && str_eq(o->name, m->name) && o->is_static == m->is_static &&
            exposed(&o->ext))
            vec_push(&overloads, o);
    }
    if (returns_promise(m))
        flag(fl, "WMF_PROMISE");
    int length = 0;
    Str sigs   = sig_array(&overloads, &length);
    vec_push(rows, F("{.name = " STR_FMT ", .kind = WM_OP, .flags = " STR_FMT ", .fn = " STR_FMT
                     ", .length = %d, .sigs = " STR_FMT ", .nsigs = %d}",
                     STR_ARG(cstr(m->name)), STR_ARG(flags_or_0(fl)), STR_ARG(fn), length,
                     STR_ARG(sigs), (int)overloads.n));
}

/**
 * Add the toString operation a stringifier attribute stands for, unless f has its own.
 * @param f (const Iface*)
 * @param m (const Member*)
 * @param get (Str)
 * @param rows (StrVec*)
 * @return (void)
 */
static void stringifier_row(const Iface* f, const Member* m, Str get, StrVec* rows) {
    for (size_t i = 0; i < f->members.n; i++)
        if (f->members.p[i]->kind == M_OP && IS(f->members.p[i]->name, "toString"))
            return;
    Str g = named("WebSig", "g", S("{NULL, 0, 0, 0, NULL}"));
    vec_push(rows, F("{.name = \"toString\", .kind = WM_OP, .flags = %s, .fn = " STR_FMT
                     ", .sigs = " STR_FMT ", .nsigs = 1}",
                     ext_get(&m->ext, "LegacyUnforgeable") ? "WMF_UNFORGEABLE" : "0", STR_ARG(get),
                     STR_ARG(g)));
}

/**
 * Tell whether an event handler attribute without code of its own is left out as missing.
 * @param f (const Iface*)
 * @param m (const Member*)
 * @return (bool)
 */
static bool quiet_handler(const Iface* f, const Member* m) {
    return m->quiet && (m->origin.n || ext_get(&f->ext, "Global") || IS(f->name, "Document") ||
                        IS(f->name, "Element"));
}

/**
 * Append the row of an attribute, or note what it lacks as missing.
 * @param f (Iface*)
 * @param m (const Member*)
 * @param event_members (const DictMembers*)
 * @param fl (Buf*)
 * @param rows (StrVec*)
 * @return (void)
 */
static void attr_row(Iface* f, const Member* m, const DictMembers* event_members, Buf* fl,
                     StrVec* rows) {
    Str get = find_impl("GET", f, m), set = find_impl("SET", f, m), extra = S("");
    const char* kind = "ATTR";
    bool setter_only;
    Str refl = reflect(m, &setter_only), t = type_ref(m->type);
    if (m->stringifier && get.n)
        stringifier_row(f, m, get, rows);
    int handler = get.n ? -1 : handler_slot(m->type->name), mirrored = -1;
    for (size_t i = 0; i < event_members->n; i++)
        if (str_eq(event_members->p[i].name, m->name))
            mirrored = (int)i;
    bool reflected = refl.n && !(get.n && (set.n || m->readonly));
    if (handler >= 0 ? quiet_handler(f, m) : !get.n && (reflected ? setter_only : mirrored < 0)) {
        vec_push(&f->missing, m->name);
        return;
    }
    if (handler >= 0) {
        kind  = "HANDLER";
        extra = F(", .slot = %d, .str = " STR_FMT, handler,
                  STR_ARG(cstr(str_sub(m->name, 2, m->name.n))));
    } else if (reflected) {
        extra = F(", " STR_FMT, STR_ARG(refl));
        if (!get.n)
            get = S("web_reflect_get");
        if (!set.n && !m->readonly)
            set = S("web_reflect_set");
    } else if (!get.n) {
        kind  = "EVSLOT";
        extra = F(", .slot = %d, .slot_src = %d", f->slots++, mirrored);
    }
    const Ext* fwd = ext_get(&m->ext, "PutForwards");
    if (fwd && !set.n)
        extra = F(STR_FMT ", .forward = " STR_FMT, STR_ARG(extra), STR_ARG(cstr(fwd->s)));
    if (!m->readonly && !set.n && !strcmp(kind, "ATTR")) {
        vec_push(&f->missing, F(STR_FMT "=", STR_ARG(m->name)));
        flag(fl, "WMF_NOSET");
    }
    if (returns_promise(m))
        flag(fl, "WMF_PROMISE");
    vec_push(rows, F("{.name = " STR_FMT ", .kind = WM_%s, .flags = " STR_FMT ", .fn = " STR_FMT
                     ", .set = " STR_FMT ", .type = " STR_FMT STR_FMT "}",
                     STR_ARG(cstr(m->name)), kind, STR_ARG(flags_or_0(fl)), STR_ARG(or_null(get)),
                     STR_ARG(or_null(set)), STR_ARG(t), STR_ARG(extra)));
}

/**
 * Append the row of an iterable, maplike or setlike declaration, or note it as missing.
 * @param f (Iface*)
 * @param m (const Member*)
 * @param rows (StrVec*)
 * @return (void)
 */
static void iter_row(Iface* f, const Member* m, StrVec* rows) {
    if (IS(m->name, "async_iterable")) {
        Str fn = find_impl("OP", f, &(Member){.kind = M_OP, .name = S("values")});
        if (!fn.n) {
            vec_push(&f->missing, S("values()"));
            return;
        }
        Args a = {0};
        vec_push(&a, (Arg){.name = S("options"), .type = type_new(S("any")), .optional = true});
        Str args = arg_array(&a),
            g    = named("WebSig", "g", F("{" STR_FMT ", 1, 0, 0, NULL}", STR_ARG(args)));
        vec_push(rows, F("{.name = \"values\", .kind = WM_ASYNCITER, .fn = " STR_FMT
                         ", .sigs = " STR_FMT ", .nsigs = 1}",
                         STR_ARG(fn), STR_ARG(g)));
        return;
    }
    bool values      = IS(m->name, "iterable") && m->subs.n != 2;
    const char* kind = values                    ? "VALUES"
                       : IS(m->name, "iterable") ? "PAIRS"
                       : IS(m->name, "setlike")  ? "SETLIKE"
                                                 : "MAPLIKE";
    if (!values && !map_has(&classes, f->name)) {
        vec_push(&f->missing, atom_str(atom_lower(str_c(kind))));
        return;
    }
    Str t = type_array(&m->subs);
    vec_push(rows, F("{.name = \"\", .kind = WM_%s, .flags = %s, .type = " STR_FMT "}", kind,
                     m->readonly ? "WMF_READONLY" : "0", STR_ARG(t)));
}

/**
 * Return the WebMember initializers of an interface, one per exposed member.
 * @param f (Iface*)
 * @return (StrVec)
 */
static StrVec member_rows(Iface* f) {
    StrVec rows = {0};
    DictMembers event_members =
        dict_members(derives(f, "Event") && !IS(f->name, "Event") ? event_dict(f) : NULL);
    Map seen = {0};
    for (size_t i = 0; i < f->members.n; i++) {
        const Member* m = f->members.p[i];
        if (!exposed(&m->ext) || m->kind == M_CTOR || (m->kind == M_OP && !m->name.n))
            continue;
        if (m->kind != M_ITER) {
            Str key = F("%d %d " STR_FMT, m->kind, m->is_static, STR_ARG(m->name));
            if (map_has(&seen, key))
                continue;
            map_set(&seen, key, f);
        }
        Buf fl = {0};
        for (size_t k = 0; k < ARRAY_LEN(member_flags); k++)
            if (ext_get(&m->ext, member_flags[k].ext))
                flag(&fl, member_flags[k].flag);
        if (m->is_static || f->is_namespace)
            flag(&fl, "WMF_STATIC");
        if (ext_get(&m->ext, "Exposed")) {
            if (!on_scope(&m->ext, "Window"))
                flag(&fl, "WMF_NOT_WINDOW");
            if (!on_scope(&m->ext, "DedicatedWorker"))
                flag(&fl, "WMF_NOT_WORKER");
            if (!on_scope(&m->ext, "ServiceWorker"))
                flag(&fl, "WMF_NOT_SERVICE");
        }
        switch (m->kind) {
        case M_CONST:
            vec_push(&rows, F("{.name = " STR_FMT ", .kind = WM_CONST, .num = " STR_FMT "}",
                              STR_ARG(cstr(m->name)), STR_ARG(m->value)));
            break;
        case M_OP:
            op_row(f, m, &fl, &rows);
            break;
        case M_ATTR:
            attr_row(f, m, &event_members, &fl, &rows);
            break;
        case M_ITER:
            iter_row(f, m, &rows);
            break;
        case M_CTOR:
            break;
        }
    }
    map_free(&seen);
    return rows;
}

typedef struct Name {
    Str name, iface;
    const char* kind;
    int factory;
} Name;

static VEC(Name) names;

/**
 * Order global names by name, interface and kind, for qsort.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int cmp_name(const void* a, const void* b) {
    const Name *x = a, *y = b;
    int c = str_cmp(x->name, y->name);
    if (!c)
        c = str_cmp(x->iface, y->iface);
    return c ? c : strcmp(x->kind, y->kind);
}

/**
 * Return the C fields for the constructor of f; one without code is noted as missing.
 * @param f (Iface*)
 * @return (Str)
 */
static Str ctor_fields(Iface* f) {
    Members ctors = {0};
    bool html     = false;
    for (size_t i = 0; i < f->members.n; i++)
        if (f->members.p[i]->kind == M_CTOR) {
            vec_push(&ctors, f->members.p[i]);
            html |= ext_get(&f->members.p[i]->ext, "HTMLConstructor") != NULL;
        }
    Str fn = html ? S("web_html_constructor") : NONE, sigs = S("NULL");
    int len = 0, n = 0;
    if (ctors.n) {
        if (!fn.n && has_impl("CTOR", f->name, S("")))
            fn = F("wi_" STR_FMT "_ctor", STR_ARG(f->name));
        if (!fn.n && event_dict(f) && derives(f, "Event"))
            fn = S("web_event_constructor");
        if (fn.n) {
            sigs = sig_array(&ctors, &len);
            n    = (int)ctors.n;
        } else {
            vec_push(&f->missing, S("constructor"));
            int req;
            for (size_t i = 0; i < ctors.n; i++)
                sig(ctors.p[i], &req);
        }
    }
    return F(".ctor = " STR_FMT ", .ctor_length = %d, .ctor_sigs = " STR_FMT ", .ctor_nsigs = %d",
             STR_ARG(or_null(fn)), len, STR_ARG(sigs), n);
}

/**
 * Return the WIF_ flags of f as C text.
 * @param f (const Iface*)
 * @return (Str)
 */
static Str iface_flags(const Iface* f) {
    static const struct {
        const char *ext, *flag;
    } by_ext[] = {
        {"Global", "WIF_GLOBAL"},
        {"LegacyNoInterfaceObject", "WIF_HIDDEN"},
        {"LegacyUnenumerableNamedProperties", "WIF_UNENUM_NAMES"},
        {"LegacyOverrideBuiltIns", "WIF_OVERRIDE"},
        {"SecureContext", "WIF_SECURE"},
    };

    Buf fl = {0};
    if (f->callback)
        flag(&fl, "WIF_CALLBACK");
    if (f->is_namespace)
        flag(&fl, "WIF_NAMESPACE");
    for (size_t i = 0; i < ARRAY_LEN(by_ext); i++)
        if (ext_get(&f->ext, by_ext[i].ext))
            flag(&fl, by_ext[i].flag);
    if (!on_scope(&f->ext, "Window"))
        flag(&fl, "WIF_NOT_WINDOW");
    if (on_scope(&f->ext, "DedicatedWorker") || on_scope(&f->ext, "SharedWorker"))
        flag(&fl, "WIF_WORKER");
    if (on_scope(&f->ext, "ServiceWorker"))
        flag(&fl, "WIF_SERVICE");
    if (on_scope(&f->ext, "AudioWorklet"))
        flag(&fl, "WIF_WORKLET");
    if (derives(f, "EventTarget"))
        flag(&fl, "WIF_TARGET");
    if (derives(f, "Event"))
        flag(&fl, "WIF_EVENT");
    return flags_or_0(&fl);
}

/**
 * Add the names under which f is a property of the global: its own, aliases and its factory.
 * @param f (const Iface*)
 * @return (void)
 */
static void global_names(const Iface* f) {
    if (!ext_get(&f->ext, "LegacyNoInterfaceObject") && !ext_get(&f->ext, "LegacyNamespace"))
        vec_push(&names, (Name){f->name, f->name, "WN_IFACE", -1});
    const Ext* alias = ext_get(&f->ext, "LegacyWindowAlias");
    if (alias && alias->k == X_STR)
        vec_push(&names, (Name){alias->s, f->name, "WN_IFACE", -1});
    for (size_t i = 0; alias && i < alias->list.n; i++)
        vec_push(&names, (Name){alias->list.p[i], f->name, "WN_IFACE", -1});
    if (IS(f->name, "Document"))
        vec_push(&names, (Name){S("HTMLDocument"), f->name, "WN_IFACE", -1});
    const Ext* fac = ext_get(&f->ext, "LegacyFactoryFunction");
    if (!fac || !has_impl("FACTORY", f->name, S("")))
        return;
    int req;
    Str b = sig(&(Member){.kind = M_CTOR, .name = fac->s, .args = fac->args}, &req);
    vec_push(&names, (Name){fac->s, f->name, "WN_FACTORY", (int)factories.n});
    vec_push(&factories, F("{wi_" STR_FMT "_factory, " STR_FMT ", %d}", STR_ARG(f->name),
                           STR_ARG(named("WebSig", "g", b)), req));
}

/**
 * Return the WebIface initializer; emits its member table and records its global names.
 * @param f (Iface*)
 * @return (Str)
 */
static Str iface_row(Iface* f) {
    StrVec ms = member_rows(f);
    Iface* p  = iface_of(f->parent);
    if (p && !p->used)
        p = NULL;
    f->slot_base     = p ? p->slot_base + p->slots : 0;
    Str ctor         = ctor_fields(f);
    const Iface* ops = f;
    while (ops && !map_has(&classes, ops->name))
        ops = iface_of(ops->parent);

    Str marr = S("NULL");
    if (ms.n) {
        Buf b = {0};
        buf_printf(&b, "static const WebMember m_" STR_FMT "[] = {\n  ", STR_ARG(f->name));
        for (size_t i = 0; i < ms.n; i++)
            buf_printf(&b, "%s" STR_FMT, i ? ",\n  " : "", STR_ARG(ms.p[i]));
        buf_puts(&b, S("};"));
        vec_push(&out, buf_str(&b));
        marr = F("m_" STR_FMT, STR_ARG(f->name));
    }
    Str row = F("{.name = \"" STR_FMT "\", .parent = WI_" STR_FMT ", .last = %d, .flags = " STR_FMT
                ", .members = " STR_FMT ", .nmembers = %d, .ops = " STR_FMT ", " STR_FMT
                ", .slot_base = %d, .nslots = %d}",
                STR_ARG(f->name), STR_ARG(p ? f->parent : S("NONE")), f->last,
                STR_ARG(iface_flags(f)), STR_ARG(marr), (int)ms.n,
                STR_ARG(ops ? F("&wc_" STR_FMT, STR_ARG(ops->name)) : S("NULL")), STR_ARG(ctor),
                f->slot_base, f->slot_base + f->slots);
    global_names(f);
    return row;
}

/**
 * Number an interface and its descendants in depth-first order.
 * @param f (Iface*)
 * @return (void)
 */
static void walk(Iface* f) {
    f->id = (int)order.n;
    vec_push(&order, f);
    for (size_t i = 0; i < f->kids.n; i++)
        walk(iface_of(f->kids.p[i]));
    f->last = (int)order.n - 1;
}

/**
 * Choose the interfaces in the browser, numbered so that descendants follow their ancestor.
 * @return (void)
 */
static void choose(void) {
    Map want_set = {0};
    StrVec roots = {0}, used = {0};
    for (size_t i = 0; i < exposed_names.n; i++) {
        Str n   = exposed_names.p[i];
        Dict* d = map_get(&dicts, n);
        if (iface_of(n))
            vec_push(&roots, n);
        else if (d)
            dict_id(d);
        else
            vec_push(&warnings, F("WEB_EXPOSE: no IDL for " STR_FMT, STR_ARG(n)));
    }
    for (size_t i = 0; i < impls.n; i++) {
        Impl x = impls.p[i];
        if (iface_of(x.iface)) {
            if (!IS(x.kind, "GET") || !IS(x.iface, "Attr"))
                vec_push(&roots, x.iface);
        } else if (!map_has(&mixins, x.iface))
            vec_push(&warnings, F("no interface or mixin " STR_FMT " (" STR_FMT " " STR_FMT ")",
                                  STR_ARG(x.iface), STR_ARG(x.kind), STR_ARG(x.name)));
    }
    for (size_t i = 0; i < class_names.n; i++)
        if (iface_of(class_names.p[i]))
            vec_push(&roots, class_names.p[i]);
    for (size_t i = 0; i < roots.n; i++)
        for (Iface* f = iface_of(roots.p[i]); f && !map_has(&want_set, f->name);
             f        = iface_of(f->parent)) {
            map_set(&want_set, f->name, f);
            if (exposed(&f->ext)) {
                f->used = true;
                vec_push(&used, f->name);
            }
        }
    gen_sort(&used);
    for (size_t i = 0; i < used.n; i++) {
        Iface* p = iface_of(iface_of(used.p[i])->parent);
        if (p && p->used)
            vec_push(&p->kids, used.p[i]);
    }
    for (size_t i = 0; i < used.n; i++) {
        Iface *f = iface_of(used.p[i]), *p = iface_of(f->parent);
        if (!p || !p->used)
            walk(f);
    }
}

/**
 * Return the WebDict initializer of a dictionary; emits its member table.
 * @param d (const Dict*)
 * @return (Str)
 */
static Str dict_row(const Dict* d) {
    DictMembers ms = dict_members(d);
    if (!ms.n)
        return F("{\"" STR_FMT "\", NULL, 0}", STR_ARG(d->name));
    Buf b = {0};
    for (size_t i = 0; i < ms.n; i++) {
        Str t = type_ref(ms.p[i].type);
        sep(&b, ", ");
        buf_printf(&b, "{.name = " STR_FMT ", .t = " STR_FMT ", .required = %d, " STR_FMT "}",
                   STR_ARG(cstr(ms.p[i].name)), STR_ARG(t), ms.p[i].required,
                   STR_ARG(default_init(ms.p[i].dflt)));
    }
    return F("{\"" STR_FMT "\", " STR_FMT ", %d}", STR_ARG(d->name),
             STR_ARG(named("WebDictMember", "d", buf_str(&b))), (int)ms.n);
}

/**
 * Append s with every character that cannot be in a C name turned into '_'.
 * @param b (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void c_name(Buf* b, Str s) {
    for (size_t i = 0; i < s.n; i++)
        buf_putc(b, gen_word_ch(s.p[i]) ? s.p[i] : '_');
}

/**
 * Append initializers separated by commas; no rows give {0}.
 * @param b (Buf*)
 * @param rows (const StrVec*)
 * @return (void)
 */
static void put_rows(Buf* b, const StrVec* rows) {
    for (size_t i = 0; i < rows->n; i++)
        buf_printf(b, "%s" STR_FMT, i ? ",\n" : "", STR_ARG(rows->p[i]));
    if (!rows->n)
        buf_puts(b, S("{0}"));
}

/**
 * Append every word that starts with wi_ to to: the C functions to declare.
 * @param text (Str)
 * @param to (StrVec*)
 * @return (void)
 */
static void collect_functions(Str text, StrVec* to) {
    for (const char *p = text.p, *e = p + text.n; p < e;) {
        Str w = word_at(p, e);
        if (str_starts(w, S("wi_")) && w.n > 3)
            vec_push(to, w);
        p += w.n ? w.n : 1;
    }
}

#define HEADER                                                                                     \
    "/* Generated by tools/gen_idl.c from third_party/wpt/interfaces and the WEB_* lines in "      \
    "src/web. Do not edit: run the tool again. */\n"

/**
 * Return the text of idl_gen.h: interface, dictionary and enum constants.
 * @return (Str)
 */
static Str header_text(void) {
    Buf b = {0};
    buf_puts(&b, S(HEADER "#ifndef WEB_IDL_GEN_H\n#define WEB_IDL_GEN_H\nenum {\n"));
    for (size_t i = 0; i < order.n; i++)
        buf_printf(&b, " WI_" STR_FMT ",", STR_ARG(order.p[i]->name));
    buf_puts(&b, S(" WI_COUNT, WI_NONE = 0xFFFF };\n"));
    for (size_t i = 0; i < dict_ids.n; i++) {
        DictMembers ms = dict_members(dict_ids.p[i]);
        for (size_t k = 0; k < ms.n; k++) {
            buf_printf(&b, "%s WD_" STR_FMT "_", k ? "," : "enum {", STR_ARG(dict_ids.p[i]->name));
            c_name(&b, ms.p[k].name);
        }
        if (ms.n)
            buf_puts(&b, S(" };\n"));
    }
    buf_puts(&b, S("enum { "));
    for (size_t i = 0; i < dict_ids.n; i++)
        buf_printf(&b, "%sWDT_" STR_FMT " = %d", i ? ", " : "", STR_ARG(dict_ids.p[i]->name),
                   (int)i);
    buf_puts(&b, S(" };\n"));
    for (size_t i = 0; i < enum_ids.n; i++) {
        const Enum* e = enum_ids.p[i];
        buf_puts(&b, S("enum {"));
        for (size_t k = 0; k < e->vals.n; k++) {
            buf_printf(&b, "%s WE_" STR_FMT "_", k ? "," : "", STR_ARG(e->name));
            c_name(&b, e->vals.p[k].n ? e->vals.p[k] : S("empty"));
        }
        buf_puts(&b, S(" };\n"));
    }
    buf_puts(&b, S("#endif\n"));
    return buf_str(&b);
}

/**
 * Return the text of idl_gen.c: declarations, member tables and the main tables.
 * @param rows (const StrVec*)
 * @param dict_rows (const StrVec*)
 * @return (Str)
 */
static Str source_text(const StrVec* rows, const StrVec* dict_rows) {
    Buf b      = {0};
    StrVec fns = {0};
    for (size_t i = 0; i < out.n; i++)
        collect_functions(out.p[i], &fns);
    for (size_t i = 0; i < rows->n; i++)
        collect_functions(rows->p[i], &fns);
    for (size_t i = 0; i < factories.n; i++)
        collect_functions(factories.p[i], &fns);
    gen_sort_uniq(&fns);
    buf_puts(
        &b,
        S(HEADER
          "#include \"internal.h\"\n#pragma clang diagnostic ignored \"-Winitializer-overrides\"\n"
          "#pragma clang diagnostic ignored \"-Wunused-const-variable\"\n"));
    for (size_t i = 0; i < fns.n; i++)
        buf_printf(&b, "JSValue " STR_FMT "(WCall *w);\n", STR_ARG(fns.p[i]));
    for (size_t i = 0; i < class_names.n; i++) {
        Iface* f = iface_of(class_names.p[i]);
        if (f && f->used)
            buf_printf(&b, "extern const WebClassOps wc_" STR_FMT ";\n", STR_ARG(f->name));
    }
    for (size_t i = 0; i < out.n; i++) {
        buf_puts(&b, out.p[i]);
        buf_putc(&b, '\n');
    }
    buf_puts(&b, S("const WebIface web_ifaces[] = {\n"));
    put_rows(&b, rows);
    buf_puts(&b, S("\n};\nconst WebName web_names[] = {\n"));
    qsort(names.p, names.n, sizeof *names.p, cmp_name);
    for (size_t i = 0; i < names.n; i++)
        buf_printf(&b, "%s{\"" STR_FMT "\", WI_" STR_FMT ", %s, %d}", i ? ",\n" : "",
                   STR_ARG(names.p[i].name), STR_ARG(names.p[i].iface), names.p[i].kind,
                   names.p[i].factory);
    buf_printf(&b, "\n};\nconst int web_nnames = %d;\nconst WebFactory web_factories[] = {",
               (int)names.n);
    for (size_t i = 0; i < factories.n; i++)
        buf_printf(&b, "%s" STR_FMT, i ? ", " : "", STR_ARG(factories.p[i]));
    if (!factories.n)
        buf_puts(&b, S("{0}"));
    buf_puts(&b, S("};\nconst WebDict web_dicts[] = {\n"));
    put_rows(&b, dict_rows);
    buf_puts(&b, S("\n};\nconst WebEnum web_enums[] = {\n"));
    for (size_t i = 0; i < enum_ids.n; i++) {
        const Enum* e = enum_ids.p[i];
        buf_printf(&b, "%s{\"" STR_FMT "\", (const char *const[]){", i ? ",\n" : "",
                   STR_ARG(e->name));
        for (size_t k = 0; k < e->vals.n; k++) {
            if (k)
                buf_puts(&b, S(", "));
            gen_put_cstr(&b, e->vals.p[k]);
        }
        buf_printf(&b, "}, %d}", (int)e->vals.n);
    }
    if (!enum_ids.n)
        buf_puts(&b, S("{0}"));
    buf_puts(&b, S("\n};\n"));
    return buf_str(&b);
}

/**
 * Print the members without implementation, of n interfaces or of all when n is 0.
 * @param n (int)
 * @param which (char**)
 * @return (void)
 */
static void print_missing(int n, char** which) {
    for (int i = 0; i < (n ? n : (int)order.n); i++) {
        Str name       = n ? str_c(which[i]) : order.p[i]->name;
        const Iface* f = iface_of(name);
        if (!f || !f->used) {
            printf(STR_FMT " is not exposed\n", STR_ARG(name));
            continue;
        }
        if (!f->missing.n)
            continue;
        printf(STR_FMT ":", STR_ARG(name));
        for (size_t k = 0; k < f->missing.n; k++)
            printf(" " STR_FMT, STR_ARG(f->missing.p[k]));
        printf("\n");
    }
}

/**
 * Print the warnings, with those for implementations that no IDL member matches.
 * @return (void)
 */
static void print_warnings(void) {
    Map known = {0};
    for (size_t i = 0; i < all_ifaces.n; i++)
        for (size_t k = 0; k < all_ifaces.p[i]->members.n; k++)
            map_set(&known,
                    F(STR_FMT " " STR_FMT, STR_ARG(all_ifaces.p[i]->name),
                      STR_ARG(all_ifaces.p[i]->members.p[k]->name)),
                    &known);
    for (size_t i = 0; i < all_mixins.n; i++)
        for (size_t k = 0; k < all_mixins.p[i]->ms.n; k++)
            map_set(&known,
                    F(STR_FMT " " STR_FMT, STR_ARG(all_mixins.p[i]->name),
                      STR_ARG(all_mixins.p[i]->ms.p[k]->name)),
                    &known);
    for (size_t i = 0; i < impls.n; i++) {
        Impl x = impls.p[i];
        if (!x.name.n ||
            map_has(&known, F(STR_FMT " " STR_FMT, STR_ARG(x.iface), STR_ARG(x.name))) ||
            (IS(x.kind, "OP") && IS(x.name, "values")))
            continue;
        vec_push(&warnings, F("WEB_" STR_FMT "(" STR_FMT ", " STR_FMT ") is not in the IDL",
                              STR_ARG(x.kind), STR_ARG(x.iface), STR_ARG(x.name)));
    }
    gen_sort_uniq(&warnings);
    for (size_t i = 0; i < warnings.n; i++)
        fprintf(stderr, "gen_idl: " STR_FMT "\n", STR_ARG(warnings.p[i]));
}

/**
 * Generate src/web/idl_gen.h and idl_gen.c from the WebIDL files, or list missing members.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    const char* dir = "src/web";
    int i           = 1;
    if (i < argc && !strncmp(argv[i], "--out=", 6))
        dir = argv[i++] + 6;
    bool missing = i < argc && !strcmp(argv[i], "--missing");
    if (i < argc && !missing) {
        fprintf(stderr, "usage: gen_idl [--out=DIR] [--missing [Interface...]]\n");
        return 2;
    }
    load();
    scan();
    choose();
    StrVec rows = {0}, dict_rows = {0};
    for (size_t k = 0; k < order.n; k++)
        vec_push(&rows, iface_row(order.p[k]));
    for (size_t k = 0; k < dict_ids.n; k++)
        vec_push(&dict_rows, dict_row(dict_ids.p[k]));
    gen_write(F("%s/idl_gen.h", dir).p, header_text());
    gen_write(F("%s/idl_gen.c", dir).p, source_text(&rows, &dict_rows));
    if (missing)
        print_missing(argc - i - 1, argv + i + 1);
    else
        print_warnings();
    return 0;
}
