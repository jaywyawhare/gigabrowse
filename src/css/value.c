#include "css_int.h"
#include "os.h"
#include <math.h>

static struct {
    u16* slot;
    u32 cap;
    VEC(Str) names;
    Arena a;
} kwt;

/**
 * Hash a keyword, ignoring case.
 * @param p (const char*)
 * @param n (size_t)
 * @return (u32)
 */
static u32 kw_hash(const char* p, size_t n) {
    u32 h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (u32)ch_lower((u8)p[i])) * 16777619u;
    return h ^ h >> 15;
}

/**
 * Return the id of a keyword, adding it when it is new.
 * @param s (Str)
 * @return (u16)
 */
static u16 kw_add(Str s) {
    u16 id = kw_id(s);
    if (id)
        return id;
    if ((kwt.names.n + 1) * 2 > kwt.cap) {
        u32 cap = kwt.cap ? kwt.cap * 2 : 16384;
        u16* t  = xcalloc(cap, sizeof *t);
        for (u16 i = 1; i < kwt.names.n; i++) {
            u32 h = kw_hash(kwt.names.p[i].p, kwt.names.p[i].n) & (cap - 1);
            while (t[h])
                h = (h + 1) & (cap - 1);
            t[h] = i;
        }
        free(kwt.slot);
        kwt.slot = t;
        kwt.cap  = cap;
    }
    id = (u16)kwt.names.n;
    vec_push(&kwt.names, arena_str(&kwt.a, s));
    u32 h = kw_hash(s.p, s.n) & (kwt.cap - 1);
    while (kwt.slot[h])
        h = (h + 1) & (kwt.cap - 1);
    kwt.slot[h] = id;
    return id;
}

/**
 * Return the id of a keyword, ignoring case, or 0 when it is not one.
 * @param s (Str)
 * @return (u16)
 */
u16 kw_id(Str s) {
    if (!kwt.cap || !s.n || s.n > 48)
        return 0;
    for (u32 h = kw_hash(s.p, s.n) & (kwt.cap - 1); kwt.slot[h]; h = (h + 1) & (kwt.cap - 1))
        if (str_ieq(kwt.names.p[kwt.slot[h]], s))
            return kwt.slot[h];
    return 0;
}

/**
 * Return the text of a keyword id, or an empty string when it is unknown.
 * @param kw (u16)
 * @return (Str)
 */
Str kw_str(u16 kw) { return kw < kwt.names.n ? kwt.names.p[kw] : (Str){"", 0}; }

/**
 * Enter the keywords of CSS_KEYWORDS under the ids of their KW_* constants.
 * @return (void)
 */
static void init_keywords(void) {
    static const char* const names[] = {"",
#define X(k) #k,
                                        CSS_KEYWORDS(X)
#undef X
    };
    vec_reserve(&kwt.names, 8192);
    vec_push(&kwt.names, (Str){"", 0});
    for (size_t i = 1; i < ARRAY_LEN(names); i++) {
        char t[64];
        size_t n = strlen(names[i]);
        for (size_t j = 0; j < n; j++)
            t[j] = names[i][j] == '_' ? '-' : (char)ch_lower(names[i][j]);
        while (n && t[n - 1] == '-')
            n--;
        if (kw_add(str_n(t, n)) != i)
            panic("css keyword listed twice: %s", names[i]);
    }
}

const UnitDef css_units[U_COUNT] = {{"", CAT_NUM, 1},
                                    {"%", CAT_PCT, 1},
#define X(u, c, f) {#u, CAT_##c, f},
                                    CSS_UNITS(X)
#undef X
};

/**
 * Return the U_* of a unit name, ignoring case, or -1.
 * @param s (Str)
 * @return (int)
 */
int unit_id(Str s) {
    if (s.n == 2 && ch_lower(s.p[0]) == 'p' && ch_lower(s.p[1]) == 'x')
        return U_px;
    if (!s.n || s.n > 5)
        return -1;
    for (int i = U_px; i < U_COUNT; i++)
        if (ch_lower(s.p[0]) == css_units[i].name[0] && str_ieq(s, str_c(css_units[i].name)))
            return i;
    return -1;
}

/**
 * Return the canonical unit of a numeric category CAT_*.
 * @param cat (u8)
 * @return (u8)
 */
u8 cat_unit(u8 cat) {
    static const u8 u[] = {U_NUM, U_px, U_PCT, U_deg, U_s, U_hz, U_dppx, U_fr};
    return u[cat];
}

/**
 * Allocate a value of a type.
 * @param a (Arena*)
 * @param t (u8)
 * @return (Val*)
 */
static Val* val_new(Arena* a, u8 t) {
    Val* v = arena_new(a, Val);
    v->t   = t;
    return v;
}

/**
 * Keyword and small-integer values are immutable, so they are shared.
 * @param a (Arena*)
 * @param kw (u16)
 * @return (const Val*)
 */
const Val* val_new_kw(Arena* a, u16 kw) {
    static Val cache[2048];
    UNUSED(a);
    if (kw < ARRAY_LEN(cache)) {
        cache[kw] = (Val){.t = VT_KW, .kw = kw};
        return &cache[kw];
    }
    Val* v = val_new(a, VT_KW);
    v->kw  = kw;
    return v;
}

/**
 * Make a number value, which notes whether it is an integer.
 * @param a (Arena*)
 * @param n (f64)
 * @return (Val*)
 */
Val* val_new_num(Arena* a, f64 n) {
    Val* v  = val_new(a, VT_NUM);
    v->num  = n;
    v->unit = n == floor(n);
    return v;
}

/**
 * Make a value with a unit; U_NUM and U_PCT give a number and a percentage.
 * @param a (Arena*)
 * @param n (f64)
 * @param unit (u8)
 * @return (Val*)
 */
Val* val_new_dim(Arena* a, f64 n, u8 unit) {
    Val* v  = val_new(a, unit == U_PCT ? VT_PCT : unit == U_NUM ? VT_NUM : VT_DIM);
    v->num  = n;
    v->unit = unit;
    return v;
}

/**
 * Make a value of a list type from `n` items, copying the array but not the items.
 * @param a (Arena*)
 * @param t (u8)
 * @param kw (u16)
 * @param k (const Val**)
 * @param n (int)
 * @return (Val*)
 */
Val* val_new_list(Arena* a, u8 t, u16 kw, const Val** k, int n) {
    Val* v = val_new(a, t);
    v->kw  = kw;
    v->n   = (u32)n;
    v->v   = arena_array(a, const Val*, MAX(n, 1));
    if (n)
        memcpy(v->v, k, sizeof *k * (size_t)n);
    return v;
}

/**
 * Make a string or identifier value that borrows `s`.
 * @param a (Arena*)
 * @param t (u8)
 * @param s (Str)
 * @return (Val*)
 */
static Val* val_new_str(Arena* a, u8 t, Str s) {
    Val* v = val_new(a, t);
    v->s   = s.p ? s.p : "";
    v->n   = (u32)s.n;
    return v;
}

/**
 * Report whether two specified values are equal.
 * @param a (const Val*)
 * @param b (const Val*)
 * @return (bool)
 */
bool val_eq(const Val* a, const Val* b) {
    if (a == b)
        return true;
    if (!a || !b || a->t != b->t || a->unit != b->unit || a->kw != b->kw || a->n != b->n)
        return false;
    switch (a->t) {
    case VT_KW:
    case VT_WIDE:
    case VT_DELIM:
        return true;
    case VT_NUM:
    case VT_PCT:
    case VT_DIM:
        return a->num == b->num;
    case VT_STR:
    case VT_IDENT:
        return str_eq(val_str(a), val_str(b));
    case VT_URL:
        return str_eq(a->url->raw, b->url->raw) && str_eq(a->url->mods, b->url->mods);
    case VT_COLOR:
        return color_eq(a->col, b->col);
    case VT_FN:
    case VT_SEQ:
    case VT_LIST:
    case VT_COMMA:
        for (u32 i = 0; i < a->n; i++)
            if (!val_eq(a->v[i], b->v[i]))
                return false;
        return true;
    case VT_RAW:
    case VT_PENDING:
        return a->raw == b->raw || str_eq(a->raw->text, b->raw->text);
    default: {
        Buf x = {0}, y = {0};
        val_put(&x, a);
        val_put(&y, b);
        bool r = str_eq(buf_str(&x), buf_str(&y));
        buf_free(&x);
        buf_free(&y);
        return r;
    }
    }
}

/**
 * Report whether a value stands for nothing: NULL or a list of such.
 * @param v (const Val*)
 * @return (bool)
 */
static bool val_blank(const Val* v) {
    if (!v)
        return true;
    if (v->t != VT_SEQ && v->t != VT_LIST)
        return false;
    for (u32 i = 0; i < v->n; i++)
        if (!val_blank(v->v[i]))
            return false;
    return true;
}

/**
 * Report whether the text of a value starts with a comma.
 * @param v (const Val*)
 * @return (bool)
 */
bool val_leads_with_comma(const Val* v) {
    for (;;) {
        if (v->t == VT_DELIM)
            return v->kw == ',';
        if (v->t != VT_SEQ && v->t != VT_LIST)
            return false;
        u32 i = 0;
        while (i < v->n && val_blank(v->v[i]))
            i++;
        if (i == v->n)
            return false;
        v = v->v[i];
    }
}

/**
 * WPT wants these in mixed case, and the scale and skew ones in lowercase.
 * @param kw (u16)
 * @return (Str)
 */
Str fn_name(u16 kw) {
    static const struct {
        u16 kw;
        const char* s;
    } t[] = {{KW_translatex, "translateX"}, {KW_translatey, "translateY"},
             {KW_translatez, "translateZ"}, {KW_rotatex, "rotateX"},
             {KW_rotatey, "rotateY"},       {KW_rotatez, "rotateZ"}};

    for (size_t i = 0; i < ARRAY_LEN(t); i++)
        if (t[i].kw == kw)
            return str_c(t[i].s);
    return kw_str(kw);
}

/**
 * `[]` before a track says nothing; in a subgrid's list it stands for a line.
 * @param v (const Val*)
 * @return (bool)
 */
bool val_no_names(const Val* v) { return v->t == VT_FN && !v->kw && !v->n; }

/**
 * Append the items of a list, separated by spaces, leaving out empty ones.
 * @param b (Buf*)
 * @param v (const Val*)
 * @return (void)
 */
static void put_children(Buf* b, const Val* v) {
    bool first = true;
    for (u32 i = 0; i < v->n; i++) {
        const Val* k = v->v[i];
        if (val_blank(k) || (v->t != VT_LIST && val_no_names(k)))
            continue;
        if (!first && !val_leads_with_comma(k))
            buf_putc(b, ' ');
        val_put(b, k);
        first = false;
    }
}

/**
 * The `, decimal` of a counter(): it is the initial value.
 * @param v (const Val*)
 * @return (bool)
 */
static bool decimal(const Val* v) {
    return v && v->t == VT_SEQ && v->n == 2 && v->v[1] && v->v[1]->t == VT_IDENT &&
           str_ieq(val_str(v->v[1]), S("decimal"));
}

/**
 * Append the serialization of a specified value; NULL appends nothing.
 * @param b (Buf*)
 * @param v (const Val*)
 * @return (void)
 */
void val_put(Buf* b, const Val* v) {
    if (!v)
        return;
    switch (v->t) {
    case VT_KW:
    case VT_WIDE:
        buf_puts(b, kw_str(v->kw));
        break;
    case VT_FN:
        if (v->kw != KW_calc_size)
            goto other;
        buf_puts(b, S("calc-size("));
        val_put(b, v->v[0]);
        buf_puts(b, S(", "));
        calc_put_bare(b, v->v[1]->calc);
        buf_putc(b, ')');
        break;
    case VT_NUM:
        css_put_num(b, v->num);
        break;
    case VT_PCT:
        css_put_num(b, v->num);
        buf_putc(b, '%');
        break;
    case VT_DIM:
        css_put_num(b, v->num);
        buf_puts(b, v->unit == U_q ? S("q") : str_c(css_units[v->unit].name));
        break;
    case VT_CALC:
        calc_put(b, v->calc, false);
        break;
    case VT_STR:
        css_put_string(b, val_str(v));
        break;
    case VT_IDENT:
        css_put_ident(b, val_str(v));
        break;
    case VT_URL:
        buf_puts(b, S("url("));
        css_put_string(b, v->url->raw);
        buf_puts(b, v->url->mods);
        buf_putc(b, ')');
        break;
    case VT_COLOR:
        color_put(b, v->col);
        break;
    case VT_DELIM:
        buf_putc(b, (char)v->kw);
        break;
    other:
        buf_puts(b, fn_name(v->kw));
        buf_putc(b, v->kw ? '(' : '[');
        if ((v->kw == KW_counter || v->kw == KW_counters) && v->n > 1 && decimal(v->v[v->n - 1])) {
            Val w = *v;
            w.n--;
            put_children(b, &w);
        } else
            put_children(b, v);
        buf_putc(b, v->kw ? ')' : ']');
        break;
    case VT_SEQ:
    case VT_LIST:
        put_children(b, v);
        break;
    case VT_COMMA:
        for (u32 i = 0; i < v->n; i++) {
            if (i)
                buf_puts(b, S(", "));
            val_put(b, v->v[i]);
        }
        break;
    case VT_RAW:
    case VT_PENDING:
        buf_puts(b, v->raw->text);
        break;
    case VT_URANGE:
        buf_printf(b, (u32)v->num == v->n ? "U+%X" : "U+%X-%X", (u32)v->num, v->n);
        break;
    default:
        break;
    }
}

typedef enum { G_KWS, G_TYPE, G_REF, G_SEQ, G_ALT, G_AND, G_OR, G_REP, G_FN, G_DELIM } GOp;

typedef bool (*TypeFn)(PS* p, int arg, const Val** out);

struct G {
    u8 op, comma, bang;
    u8 min;
    u16 max;
    u16 kw;
    int arg;
    TypeFn fn;
    int n;
    const G** k;
    u16* kws;
    u16 lo, hi;
};

static Arena garena;
static const G* named_rule(Str name);
static TypeFn type_fn(Str name, int* arg);

typedef struct GC {
    const char *p, *e;
    Arena* a;
    bool ok;
} GC;

/**
 * Skip whitespace in a grammar.
 * @param c (GC*)
 * @return (void)
 */
static void gws(GC* c) {
    while (c->p < c->e && ch_ws((u8)*c->p))
        c->p++;
}

/**
 * Report whether a literal comes next in a grammar.
 * @param c (GC*)
 * @param lit (const char*)
 * @return (bool)
 */
static bool gat(GC* c, const char* lit) {
    gws(c);
    size_t n = strlen(lit);
    return (size_t)(c->e - c->p) >= n && !memcmp(c->p, lit, n);
}

/**
 * Consume a literal in a grammar; false when it does not come next.
 * @param c (GC*)
 * @param lit (const char*)
 * @return (bool)
 */
static bool gtake(GC* c, const char* lit) {
    if (!gat(c, lit))
        return false;
    c->p += strlen(lit);
    return true;
}

/**
 * Allocate a grammar node.
 * @param c (GC*)
 * @param op (u8)
 * @return (G*)
 */
static G* gnew(GC* c, u8 op) {
    G* g  = arena_new(c->a, G);
    g->op = op;
    return g;
}

static const G* galt(GC* c);

/**
 * Consume a decimal integer in a grammar.
 * @param c (GC*)
 * @return (int)
 */
static int gint(GC* c) {
    int v = 0;
    while (c->p < c->e && ch_digit(*c->p))
        v = v * 10 + (*c->p++ - '0');
    return v;
}

/**
 * Parse the multipliers after a term, such as `?`, `*`, `#` and {1,4}.
 * @param c (GC*)
 * @param g (const G*)
 * @return (const G*)
 */
static const G* gmult(GC* c, const G* g) {
    for (;;) {
        int min, max, comma = 0;
        if (c->p >= c->e)
            return g;
        char ch = *c->p;
        if (ch == '?') {
            min = 0;
            max = 1;
        } else if (ch == '*') {
            min = 0;
            max = 0xFFFF;
        } else if (ch == '+') {
            min = 1;
            max = 0xFFFF;
        } else if (ch == '#') {
            min   = 1;
            max   = 0xFFFF;
            comma = 1;
        } else if (ch == '{') {
            min = 0;
            max = 0;
        } else
            return g;
        c->p++;
        if (ch == '{' || (ch == '#' && c->p < c->e && *c->p == '{')) {
            if (ch == '#')
                c->p++;
            min = max = gint(c);
            if (c->p < c->e && *c->p == ',') {
                c->p++;
                max = ch_digit(*c->p) ? gint(c) : 0xFFFF;
            }
            if (c->p < c->e)
                c->p++;
        }
        G* r     = gnew(c, G_REP);
        r->min   = (u8)min;
        r->max   = (u16)max;
        r->comma = (u8)comma;
        r->n     = 1;
        r->k     = arena_array(c->a, const G*, 1);
        r->k[0]  = g;
        g        = r;
    }
}

/**
 * Report whether another term of a sequence follows.
 * @param c (GC*)
 * @return (bool)
 */
static bool gterm_start(GC* c) {
    gws(c);
    return c->p < c->e && *c->p != ']' && *c->p != ')' && *c->p != '|' && *c->p != '&';
}

/**
 * Parse a grammar term: a group, type, literal, keyword or function, with multipliers.
 * @param c (GC*)
 * @return (const G*)
 */
static const G* gterm(GC* c) {
    const G* g;
    if (gtake(c, "[")) {
        g = galt(c);
        if (!gtake(c, "]"))
            c->ok = false;
    } else if (gtake(c, "<")) {
        const char* s = c->p;
        while (c->p < c->e && *c->p != '>')
            c->p++;
        Str name = str_n(s, (size_t)(c->p - s));
        c->p++;
        int arg  = 0;
        TypeFn f = type_fn(name, &arg);
        if (f) {
            G* t   = gnew(c, G_TYPE);
            t->fn  = f;
            t->arg = arg;
            g      = t;
        } else {
            g = named_rule(name);
            if (!g)
                panic("css grammar: unknown type <" STR_FMT ">", STR_ARG(name));
        }
    } else if (*c->p == ',' || *c->p == '/') {
        G* t  = gnew(c, G_DELIM);
        t->kw = (u8)*c->p++;
        g     = t;
    } else {
        const char* s = c->p;
        while (c->p < c->e && (ch_alpha(*c->p) || ch_digit(*c->p) || *c->p == '-'))
            c->p++;
        if (c->p == s) {
            c->ok = false;
            c->p  = c->e;
            return gnew(c, G_KWS);
        }
        u16 kw = kw_add(str_n(s, (size_t)(c->p - s)));
        if (c->p < c->e && *c->p == '(') {
            c->p++;
            G* t    = gnew(c, G_FN);
            t->kw   = kw;
            t->n    = 1;
            t->k    = arena_array(c->a, const G*, 1);
            t->k[0] = galt(c);
            if (!gtake(c, ")"))
                c->ok = false;
            g = t;
        } else {
            G* t      = gnew(c, G_KWS);
            t->n      = 1;
            t->kws    = arena_array(c->a, u16, 1);
            t->kws[0] = t->lo = t->hi = kw;
            g                         = t;
        }
    }
    return gmult(c, g);
}

/**
 * Combine parsed nodes under an operator; a single one is returned as it is.
 * @param c (GC*)
 * @param op (u8)
 * @param k (const G**)
 * @param n (size_t)
 * @return (const G*)
 */
static const G* gjoin(GC* c, u8 op, const G** k, size_t n) {
    if (n == 1)
        return k[0];
    G* g = gnew(c, op);
    g->n = (int)n;
    g->k = arena_array(c->a, const G*, n);
    memcpy(g->k, k, n * sizeof *k);
    return g;
}

/**
 * Parse grammar terms that must match in order.
 * @param c (GC*)
 * @return (const G*)
 */
static const G* gseq(GC* c) {
    VEC(const G*) v = {0};
    while (gterm_start(c))
        vec_push(&v, gterm(c));
    if (!v.n) {
        c->ok = false;
        vec_push(&v, gnew(c, G_KWS));
    }
    const G* g = gjoin(c, G_SEQ, v.p, v.n);
    vec_free(&v);
    return g;
}

/**
 * Parse grammar parts joined by `&&`: all of them, in any order.
 * @param c (GC*)
 * @return (const G*)
 */
static const G* gand(GC* c) {
    VEC(const G*) v = {0};
    do
        vec_push(&v, gseq(c));
    while (gtake(c, "&&"));
    const G* g = gjoin(c, G_AND, v.p, v.n);
    vec_free(&v);
    return g;
}

/**
 * Parse grammar parts joined by `||`: one or more of them, in any order.
 * @param c (GC*)
 * @return (const G*)
 */
static const G* gor(GC* c) {
    VEC(const G*) v = {0};
    do
        vec_push(&v, gand(c));
    while (gtake(c, "||"));
    const G* g = gjoin(c, G_OR, v.p, v.n);
    vec_free(&v);
    return g;
}

/**
 * Runs of single keywords in an alternation collapse into one set, tried first.
 * @param c (GC*)
 * @return (const G*)
 */
static const G* galt(GC* c) {
    VEC(const G*) v = {0};
    VEC(u16) kws    = {0};
    do {
        gws(c);
        const G* g = gor(c);
        if (g->op == G_KWS)
            for (int i = 0; i < g->n; i++)
                vec_push(&kws, g->kws[i]);
        else
            vec_push(&v, g);
    } while (!gat(c, "||") && gtake(c, "|"));
    if (kws.n) {
        G* g   = gnew(c, G_KWS);
        g->n   = (int)kws.n;
        g->kws = arena_array(c->a, u16, kws.n);
        memcpy(g->kws, kws.p, kws.n * sizeof(u16));
        g->lo = 0xFFFF;
        for (size_t i = 0; i < kws.n; i++) {
            g->lo = MIN(g->lo, kws.p[i]);
            g->hi = MAX(g->hi, kws.p[i]);
        }
        vec_insert(&v, 0, g);
    }
    const G* g = gjoin(c, G_ALT, v.p, v.n);
    vec_free(&v);
    vec_free(&kws);
    return g;
}

static pthread_mutex_t compiling = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

/**
 * Compile a grammar in the value definition syntax; a mistake in it is a panic.
 * @param s (Str)
 * @return (const G*)
 */
static const G* compile(Str s) {
    GC c       = {s.p, s.p + s.n, &garena, true};
    const G* g = galt(&c);
    gws(&c);
    if (!c.ok || c.p != c.e)
        panic("css grammar: bad syntax: " STR_FMT, STR_ARG(s));
    return g;
}

/**
 * Compile a built-in grammar, safe from any thread; it lives as long as the process.
 * @param s (Str)
 * @return (const G*)
 */
const G* grammar_compile(Str s) {
    pthread_mutex_lock(&compiling);
    const G* g = compile(s);
    pthread_mutex_unlock(&compiling);
    return g;
}

/**
 * Return keyword `i` of a grammar that is a list of keywords, or 0.
 * @param g (const G*)
 * @param i (int)
 * @return (u16)
 */
u16 grammar_kw_at(const G* g, int i) {
    if (g->op == G_ALT)
        g = g->k[0];
    return g->op == G_KWS && i >= 0 && i < g->n ? g->kws[i] : 0;
}

/**
 * Return the position of a keyword in a grammar that is a list of keywords, or -1.
 * @param g (const G*)
 * @param kw (u16)
 * @return (int)
 */
int grammar_kw_index(const G* g, u16 kw) {
    if (g->op == G_ALT)
        g = g->k[0];
    if (g->op != G_KWS)
        return -1;
    for (int i = 0; i < g->n; i++)
        if (g->kws[i] == kw)
            return i;
    return -1;
}

/**
 * Return a parser for the inside of the block at p and move p behind the block.
 * @param p (PS*)
 * @return (PS)
 */
PS ps_enter(PS* p) {
    const Tok* o = &p->t[p->i];
    u32 m        = MIN(o->match, (u32)p->n);
    PS q         = *p;
    q.i          = p->i + 1;
    q.n          = (int)m;
    q.depth++;
    p->i = MIN((int)m + 1, p->n);
    return q;
}

static bool gm(const G* g, PS* p, const Val** out);

/**
 * Match a repeated term as often as possible; false below its minimum.
 * @param g (const G*)
 * @param p (PS*)
 * @param out (const Val**)
 * @return (bool)
 */
static bool gm_rep(const G* g, PS* p, const Val** out) {
    const Val *buf[16], **v = buf;
    size_t cap = ARRAY_LEN(buf);
    int n      = 0;
    while (n < g->max) {
        int save     = p->i;
        const Val* k = NULL;
        if (g->comma && n) {
            const Tok* t = ps_peek(p);
            if (!t || t->type != TK_COMMA)
                break;
            p->i++;
        }
        int before = p->i;
        if (!gm(g->k[0], p, &k) || p->i == before) {
            p->i = save;
            break;
        }
        if ((size_t)n == cap) {
            const Val** w = arena_array(p->a, const Val*, cap * 2);
            memcpy(w, v, cap * sizeof *v);
            v = w;
            cap *= 2;
        }
        v[n++] = k;
    }
    if (n < g->min)
        return false;
    if (g->max == 1) {
        *out = n ? v[0] : NULL;
        return true;
    }
    *out = n ? val_new_list(p->a, g->comma ? VT_COMMA : VT_LIST, 0, v, n) : NULL;
    return true;
}

/**
 * Match parts in any order, all of them for `&&`, at least one for `||`.
 * @param g (const G*)
 * @param p (PS*)
 * @param out (const Val**)
 * @return (bool)
 */
static bool gm_any(const G* g, PS* p, const Val** out) {
    const Val* v[12] = {0};
    u32 done         = 0;
    int start        = p->i;
    for (;;) {
        bool hit = false;
        for (int i = 0; i < g->n; i++) {
            if (done & 1u << i)
                continue;
            int before   = p->i;
            const Val* k = NULL;
            if (gm(g->k[i], p, &k) && p->i > before) {
                v[i] = k;
                done |= 1u << i;
                hit = true;
                break;
            }
            p->i = before;
        }
        if (!hit)
            break;
    }
    if (g->op == G_OR) {
        if (!done)
            return false;
    } else
        for (int i = 0; i < g->n; i++) {
            if (done & 1u << i)
                continue;
            int before   = p->i;
            const Val* k = NULL;
            if (!gm(g->k[i], p, &k) || p->i != before) {
                p->i = start;
                return false;
            }
        }
    *out = val_new_list(p->a, VT_SEQ, 0, v, g->n);
    return true;
}

/**
 * Match a grammar node at p; `*out` may be NULL on success.
 * @param g (const G*)
 * @param p (PS*)
 * @param out (const Val**)
 * @return (bool) false restores the position
 */
static bool gm(const G* g, PS* p, const Val** out) {
    *out         = NULL;
    const Tok* t = ps_peek(p);
    switch (g->op) {
    case G_KWS:
        if (!t || t->type != TK_IDENT || !t->kw || t->kw < g->lo || t->kw > g->hi)
            return false;
        for (int i = 0; i < g->n; i++)
            if (g->kws[i] == t->kw) {
                p->i++;
                *out = val_new_kw(p->a, t->kw);
                return true;
            }
        return false;
    case G_TYPE: {
        if (!t)
            return false;
        int s = p->i;
        if (g->fn(p, g->arg, out))
            return true;
        p->i = s;
        return false;
    }
    case G_DELIM:
        if (!t ||
            !(g->kw == ',' ? t->type == TK_COMMA : t->type == TK_DELIM && t->s.p[0] == (char)g->kw))
            return false;
        p->i++;
        Val* d = val_new(p->a, VT_DELIM);
        d->kw  = g->kw;
        *out   = d;
        return true;
    case G_FN: {
        if (!t || t->type != TK_FUNC || t->kw != g->kw || p->depth > 32)
            return false;
        int s          = p->i;
        PS q           = ps_enter(p);
        const Val* arg = NULL;
        if (!gm(g->k[0], &q, &arg) || q.i != q.n) {
            p->i = s;
            return false;
        }
        if (arg && (arg->t == VT_SEQ || arg->t == VT_LIST))
            *out = val_new_list(p->a, VT_FN, g->kw, arg->v, (int)arg->n);
        else
            *out = val_new_list(p->a, VT_FN, g->kw, &arg, arg ? 1 : 0);
        return true;
    }
    case G_SEQ: {
        const Val* v[12] = {0};
        int s            = p->i;
        for (int i = 0; i < g->n; i++)
            if (!gm(g->k[i], p, &v[i])) {
                p->i = s;
                return false;
            }
        *out = val_new_list(p->a, VT_SEQ, 0, v, g->n);
        return true;
    }
    case G_ALT: {
        int s = p->i, best = -1;
        const Val* bv = NULL;
        for (int i = 0; i < g->n; i++) {
            const Val* v = NULL;
            p->i         = s;
            if (gm(g->k[i], p, &v) && p->i > best) {
                best = p->i;
                bv   = v;
                if (best == p->n)
                    break;
            }
        }
        p->i = best < 0 ? s : best;
        *out = bv;
        return best >= 0;
    }
    case G_AND:
    case G_OR:
        return gm_any(g, p, out);
    case G_REP:
        return gm_rep(g, p, out);
    default:
        return false;
    }
}

/**
 * Match a grammar at p, which moves behind the match; false when it does not fit.
 * @param g (const G*)
 * @param p (PS*)
 * @param out (const Val**)
 * @return (bool)
 */
bool grammar_match(const G* g, PS* p, const Val** out) { return gm(g, p, out); }

/**
 * Match a grammar against all remaining tokens; false when any are left.
 * @param g (const G*)
 * @param p (PS*)
 * @param out (const Val**)
 * @return (bool)
 */
bool grammar_match_all(const G* g, PS* p, const Val** out) {
    return p->i < p->n && gm(g, p, out) && p->i == p->n;
}

/**
 * Report whether a keyword is CSS-wide, such as inherit or unset.
 * @param kw (u16)
 * @return (bool)
 */
bool css_is_wide(u16 kw) {
    return kw == KW_inherit || kw == KW_initial || kw == KW_unset || kw == KW_revert ||
           kw == KW_revert_layer || kw == KW_revert_rule;
}

/**
 * Report whether a keyword can be a custom identifier in any property.
 * @param kw (u16)
 * @return (bool)
 */
bool css_valid_custom_ident(u16 kw) { return !css_is_wide(kw) && kw != KW_default; }

/**
 * Report whether a number satisfies a range CR_*.
 * @param r (u16)
 * @param v (f64)
 * @return (bool)
 */
static bool in_range(u16 r, f64 v) {
    switch (r) {
    case CR_NONNEG:
    case CR_INT0:
        return v >= 0;
    case CR_INT1:
        return v >= 1;
    default:
        return true;
    }
}

enum { TA_PCT = 256, TA_ZERO = 512, TA_SVG = 1024 };

/**
 * arg: Cat | flags | CR_* << 12
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_numeric(PS* p, int arg, const Val** out) {
    const Tok* t = &p->t[p->i];
    u8 cat       = (u8)arg;
    u16 r        = (u16)(arg >> 12);
    if (t->type == TK_FUNC)
        return calc_is_math_fn(t->kw) && parse_math(p, cat, arg & TA_PCT, r, out);
    if (t->type == TK_NUM) {
        if (cat == CAT_NUM) {
            if (r >= CR_INT && r != CR_01 && !(t->flags & TF_INT))
                return false;
            if (!in_range(r, t->num))
                return false;
            p->i++;
            Val* v  = val_new(p->a, VT_NUM);
            v->num  = t->num;
            v->unit = (t->flags & TF_INT) != 0;
            *out    = v;
            return true;
        }
        bool unitless = cat == CAT_LEN && (((p->flags & PF_QUIRK_LEN) && !(arg & TA_SVG)) ||
                                           (p->flags & PF_SVG) || (arg & TA_SVG));
        if (!(t->num == 0 && (cat == CAT_LEN || (cat == CAT_ANGLE && (arg & TA_ZERO)))) &&
            !unitless)
            return false;
        if (!in_range(r, t->num))
            return false;
        p->i++;
        *out = val_new_dim(p->a, t->num, cat_unit(cat));
        return true;
    }
    if (t->type == TK_PCT) {
        if (!(arg & TA_PCT) && cat != CAT_PCT)
            return false;
        if (!in_range(r, t->num))
            return false;
        p->i++;
        *out = val_new_dim(p->a, t->num, U_PCT);
        return true;
    }
    if (t->type != TK_DIM)
        return false;
    int u = unit_id(t->s);
    if (u < 0 || css_units[u].cat != cat || !in_range(r, t->num))
        return false;
    p->i++;
    *out = val_new_dim(p->a, t->num, (u8)u);
    return true;
}

/**
 * Match a number or a percentage in the range given by `arg`.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_numpct(PS* p, int arg, const Val** out) {
    int s = p->i;
    if (ty_numeric(p, arg | CAT_NUM, out))
        return true;
    p->i = s;
    return ty_numeric(p, arg | CAT_PCT, out);
}

/**
 * Match a font weight from 1 to 1000.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_weight(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    const Tok* t = &p->t[p->i];
    if (t->type == TK_NUM && (t->num < 1 || t->num > 1000))
        return false;
    return ty_numeric(p, CAT_NUM, out);
}

/**
 * Match a string.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_string(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    const Tok* t = &p->t[p->i];
    if (t->type != TK_STR)
        return false;
    p->i++;
    *out = val_new_str(p->a, VT_STR, t->s);
    return true;
}

/**
 * Match a custom identifier; `arg` 1 wants dashes, 2 is a container name, 3 bars `none`.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_ident(PS* p, int arg, const Val** out) {
    const Tok* t = &p->t[p->i];
    if (t->type != TK_IDENT || !css_valid_custom_ident(t->kw))
        return false;
    if (arg == 1 && !str_starts(t->s, S("--")))
        return false;
    if (arg == 2 && (t->kw == KW_and || t->kw == KW_or || t->kw == KW_not || t->kw == KW_none))
        return false;
    if (arg == 3 && t->kw == KW_none)
        return false;
    p->i++;
    *out = val_new_str(p->a, VT_IDENT, t->s);
    return true;
}

/**
 * Parse url() modifiers, each at most once, and return their text; false when invalid.
 * @param p (PS*)
 * @param out (Str*)
 * @return (bool)
 */
bool css_url_modifiers(PS* p, Str* out) {
    static const u16 fn[]             = {KW_cross_origin, KW_integrity, KW_referrer_policy};
    static const char* const policy[] = {"no-referrer",
                                         "no-referrer-when-downgrade",
                                         "same-origin",
                                         "origin",
                                         "strict-origin",
                                         "origin-when-cross-origin",
                                         "strict-origin-when-cross-origin",
                                         "unsafe-url"};
    const Tok* arg[3]                 = {0};
    *out                              = (Str){0};
    while (p->i < p->n) {
        const Tok* t = &p->t[p->i];
        int k        = 0;
        while (k < 3 && (t->type != TK_FUNC || t->kw != fn[k]))
            k++;
        if (k == 3 || arg[k])
            return false;
        PS q = ps_enter(p);
        if (q.i + 1 != q.n)
            return false;
        const Tok* a = arg[k] = &q.t[q.i];
        bool ok               = k == 1 ? a->type == TK_STR
                                       : a->type == TK_IDENT &&
                               (k == 2 || a->kw == KW_anonymous || a->kw == KW_use_credentials);
        if (ok && k == 2) {
            ok = false;
            for (size_t i = 0; i < ARRAY_LEN(policy); i++)
                ok |= str_ieq(a->s, str_c(policy[i]));
        }
        if (!ok)
            return false;
    }
    Buf b = {0};
    for (int k = 0; k < 3; k++)
        if (arg[k]) {
            buf_putc(&b, ' ');
            buf_puts(&b, kw_str(fn[k]));
            buf_putc(&b, '(');
            if (k == 1)
                css_put_string(&b, arg[k]->s);
            else
                for (size_t i = 0; i < arg[k]->s.n; i++)
                    buf_putc(&b, (char)ch_lower((u8)arg[k]->s.p[i]));
            buf_putc(&b, ')');
        }
    if (b.n)
        *out = arena_str(p->a, buf_str(&b));
    buf_free(&b);
    return true;
}

/**
 * Does the URL stand in the value as it was written, outside other functions? Then no attribute had
 * a hand in it.
 * @param p (const PS*)
 * @param url (Str)
 * @return (bool)
 */
static bool url_written(const PS* p, Str url) {
    Toks t   = {0};
    bool yes = false;
    toks_collect(p->written, p->a, false, &t);
    for (size_t i = 0; i < t.n && !yes; i++) {
        if (t.p[i].type == TK_FUNC && t.p[i].kw != KW_url && t.p[i].kw != KW_src)
            i = MAX(i, (size_t)t.p[i].match);
        else
            yes = (t.p[i].type == TK_URL || t.p[i].type == TK_STR) && str_eq(t.p[i].s, url);
    }
    vec_free(&t);
    return yes;
}

/**
 * Match a URL and resolve it; `string_ok` accepts a plain string too.
 * @param p (PS*)
 * @param string_ok (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_url(PS* p, int string_ok, const Val** out) {
    const Tok* t = &p->t[p->i];
    Str raw, mods = {0};
    if (t->type == TK_URL || (string_ok && t->type == TK_STR)) {
        raw = t->s;
        p->i++;
    } else if (t->type == TK_FUNC && (t->kw == KW_url || t->kw == KW_src)) {
        PS q         = ps_enter(p);
        const Tok* s = ps_peek(&q);
        if (!s || s->type != TK_STR)
            return false;
        raw = s->s;
        q.i++;
        if (!css_url_modifiers(&q, &mods))
            return false;
    } else
        return false;
    if (p->flags & PF_TAINTED && !url_written(p, raw))
        return false;
    UrlVal* u = arena_new(p->a, UrlVal);
    u->raw    = raw;
    u->mods   = mods;
    u->abs    = !raw.n || raw.p[0] == '#' ? raw : css_url_join(p->base_url, raw, p->a);
    Val* v    = val_new(p->a, VT_URL);
    v->url    = u;
    *out      = v;
    return true;
}

/**
 * Match a colour.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_color(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    return parse_color(p, out);
}

/**
 * Match a <position>.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_position(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    return parse_position(p, false, out);
}

/**
 * <pos2>: the one or two value form of transform-origin
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_pos2(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    PS q = *p;

    int end = p->i, n = 0;
    while (end < p->n && n < 2) {
        const Tok* t = &p->t[end];
        if (n == 1 && !(t->type == TK_IDENT || t->type == TK_NUM || t->type == TK_DIM ||
                        t->type == TK_PCT || t->type == TK_FUNC))
            break;
        end = t->type == TK_FUNC ? (int)MIN(t->match + 1, (u32)p->n) : end + 1;
        n++;
    }
    q.n = end;
    if (!parse_position(&q, false, out) || q.i != end)
        return false;
    p->i = end;
    return true;
}

/**
 * Match a font family name, given as a string or as identifiers.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_family(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    const Tok* t = &p->t[p->i];
    const Val* v[16];
    int n = 0;
    if (t->type == TK_STR) {
        ty_string(p, 0, out);
        size_t words = 1;
        for (size_t i = 0; i < t->s.n; i++)
            words += t->s.p[i] == ' ';
        if (words < 2 || words > ARRAY_LEN(v) || !css_ident_sequence(t->s))
            return true;
        for (size_t at = 0; at < t->s.n;) {
            size_t e = at;
            while (e < t->s.n && t->s.p[e] != ' ')
                e++;
            v[n++] = val_new_str(p->a, VT_IDENT, str_sub(t->s, at, e));
            at     = e + 1;
        }
        *out = val_new_list(p->a, VT_LIST, 0, v, n);
        return true;
    }
    while (p->i < p->n && p->t[p->i].type == TK_IDENT && n < 16) {
        t = &p->t[p->i++];
        if (!css_valid_custom_ident(t->kw) && n == 0 &&
            (p->i >= p->n || p->t[p->i].type != TK_IDENT))
            return false;
        v[n++] = val_new_str(p->a, VT_IDENT, t->s);
    }
    if (!n)
        return false;
    static const u16 generic[] = {KW_serif,    KW_sans_serif,    KW_monospace,    KW_cursive,
                                  KW_fantasy,  KW_system_ui,     KW_math,         KW_emoji,
                                  KW_ui_serif, KW_ui_sans_serif, KW_ui_monospace, KW_ui_rounded,
                                  KW_fangsong};
    if (n > 1) {
        int g = 0;
        for (int k = 0; k < n; k++)
            for (size_t i = 0; i < ARRAY_LEN(generic); i++)
                g += str_ieq(val_str(v[k]), kw_str(generic[i]));
        if (g == n)
            return false;
    }
    if (n == 1) {
        for (size_t i = 0; i < ARRAY_LEN(generic); i++)
            if (t->kw == generic[i])
                v[0] = val_new_str(p->a, VT_IDENT, kw_str(t->kw));
        *out = v[0];
    } else
        *out = val_new_list(p->a, VT_LIST, 0, v, n);
    return true;
}

/**
 * [name name]: a function value without a name, printed with square brackets
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_lines(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    if (p->t[p->i].type != TK_LBRACK)
        return false;
    PS q              = ps_enter(p);
    VEC(const Val*) v = {0};
    bool ok           = true;
    while (ok && q.i < q.n) {
        const Tok* t = &q.t[q.i++];
        ok           = t->type == TK_IDENT && css_valid_custom_ident(t->kw) && t->kw != KW_auto &&
             t->kw != KW_span;
        vec_push(&v, val_new_str(p->a, VT_IDENT, t->s));
    }
    if (ok)
        *out = val_new_list(p->a, VT_FN, 0, v.p, (int)v.n);
    vec_free(&v);
    return ok;
}

/**
 * Transition hints may not come first, last, or twice in a row.
 * @param v (const Val*)
 * @return (const Val*)
 */
const Val* image_check(const Val* v) {
    if (!v || !VT_IS_LIST(v->t))
        return v;
    if (v->t == VT_FN && v->kw == KW_image)
        return v;
    if (v->t != VT_FN || v->kw == KW_image_set || v->kw == KW__webkit_image_set ||
        v->kw == KW_light_dark) {
        for (u32 i = 0; i < v->n; i++)
            if (v->v[i] && !image_check(v->v[i]))
                return NULL;
        return v;
    }
    const Val* stops = v->v[v->n - 1];
    if (stops->t != VT_COMMA)
        return v;
    bool prev_hint = true;
    for (u32 i = 0; i < stops->n; i++) {
        const Val* k = stops->v[i];
        bool hint    = !(k->t == VT_SEQ && k->v[0] && k->v[0]->t == VT_COLOR);
        if (hint && (prev_hint || i + 1 == stops->n))
            return NULL;
        prev_hint = hint;
    }
    return v;
}

/**
 * Match an image and check what the grammar cannot express.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_image(PS* p, int arg, const Val** out) {
    static const G* g;
    if (!g)
        g = named_rule(S("image-raw"));
    UNUSED(arg);
    return gm(g, p, out) && image_check(*out);
}

/**
 * Match an easing function in range; step-start and step-end become steps().
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_easing(PS* p, int arg, const Val** out) {
    static const G* g;
    if (!g)
        g = named_rule(S("easing-raw"));
    UNUSED(arg);
    if (!gm(g, p, out))
        return false;
    const Val* v = *out;
    if (val_kw(v, KW_step_start) || val_kw(v, KW_step_end)) {
        const Val *c[2] = {NULL, val_new_kw(p->a, KW_start)}, *k[2] = {val_new_num(p->a, 1), NULL};
        Val* d = val_new(p->a, VT_DELIM);
        d->kw  = ',';
        c[0]   = d;
        if (v->kw == KW_step_start)
            k[1] = val_new_list(p->a, VT_SEQ, 0, c, 2);
        *out = val_new_list(p->a, VT_FN, KW_steps, k, k[1] ? 2 : 1);
        return true;
    }
    if (v->t != VT_FN)
        return true;
    if (v->kw == KW_cubic_bezier) {
        for (int i = 0; i < 4; i += 2) {
            const Val* k = v->v[0]->v[i];
            if (k->t == VT_NUM && (k->num < 0 || k->num > 1))
                return false;
        }
    } else if (v->kw == KW_steps) {
        const Val* j = v->n > 1 && v->v[1] ? v->v[1]->v[1] : NULL;
        if (v->v[0]->t == VT_NUM && v->v[0]->num < (val_kw(j, KW_jump_none) ? 2 : 1))
            return false;
        if (j && (j->kw == KW_end || j->kw == KW_jump_end))
            *out = val_new_list(p->a, VT_FN, KW_steps, v->v, 1);
    } else if (v->v[0]->n < 2)
        return false;
    return true;
}

/**
 * Match a <bg-position>, which also has a form with three values.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_bgpos(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    return parse_position(p, true, out);
}

/**
 * <alpha>: a percentage is stored as the number it stands for
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_alpha(PS* p, int arg, const Val** out) {
    if (!ty_numpct(p, arg, out))
        return false;
    const Val* v = *out;
    if (v->t == VT_PCT)
        *out = val_new_num(p->a, v->num / 100);
    else if (v->t == VT_CALC && v->unit == CAT_PCT) {
        f64 r;
        if (!calc_eval(v->calc, &(CalcEnv){.raw_pct = true}, &r))
            return true;
        CalcNode* c = arena_new(p->a, CalcNode);
        *c          = (CalcNode){.op = CO_LEAF, .unit = U_PCT, .v = r};
        Val* n      = val_new(p->a, VT_CALC);
        *n          = *v;
        n->calc     = c;
        *out        = n;
    }
    return true;
}

/**
 * Make a delimiter value.
 * @param p (PS*)
 * @param c (u16)
 * @return (const Val*)
 */
static const Val* delim(PS* p, u16 c) {
    Val* d = val_new(p->a, VT_DELIM);
    d->kw  = c;
    return d;
}

/**
 * palette-mix( [ in <space> , ]? [ <palette> <percentage>? ]# ): missing percentages share what is
 * left, and equal shares are not written.
 * @param a (Arena*)
 * @param in (const Val*)
 * @param pal (const Val**)
 * @param pc (const Val**)
 * @param n (int)
 * @return (const Val*)
 */
const Val* css_palette_mix(Arena* a, const Val* in, const Val** pal, const Val** pc, int n) {
    f64 sum     = 0;
    int missing = 0;
    bool known = true, even = true;
    for (int i = 0; i < n; i++) {
        if (!pc[i])
            missing++;
        else if (pc[i]->t == VT_PCT)
            sum += pc[i]->num;
        else
            known = false;
    }
    if (known && missing < n)
        for (int i = 0; i < n; i++)
            if (!pc[i])
                pc[i] = val_new_dim(a, MAX(100 - sum, 0) / missing, U_PCT);
    for (int i = 0; i < n; i++)
        even &= !pc[i] || (pc[i]->t == VT_PCT && fabs(pc[i]->num - 100.0 / n) < 1e-6);
    const Val* k[2 * PALETTES_MAX];
    Val* comma = val_new(a, VT_DELIM);
    comma->kw  = ',';
    k[0]       = in;
    for (int i = 0; i < n; i++) {
        const Val* x[2] = {pal[i], even ? NULL : pc[i]};
        if (i)
            k[2 * i] = comma;
        k[2 * i + 1] = val_new_list(a, VT_SEQ, 0, x, 2);
    }
    return val_new_list(a, VT_FN, KW_palette_mix, k, (u32)(2 * n));
}

/**
 * Match a font palette: a keyword, a dashed name or palette-mix().
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_palette(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    const Tok* t = ps_peek(p);
    if (t && t->type == TK_IDENT) {
        if (t->kw == KW_normal || t->kw == KW_light || t->kw == KW_dark) {
            p->i++;
            *out = val_new_kw(p->a, t->kw);
            return true;
        }
        return ty_ident(p, 1, out);
    }
    if (!t || t->type != TK_FUNC || t->kw != KW_palette_mix || p->depth > 24)
        return false;
    PS q          = ps_enter(p);
    const Val *in = NULL, *it[PALETTES_MAX], *pc[PALETTES_MAX];
    if (ps_peek(&q) && ps_peek(&q)->type == TK_IDENT && ps_peek(&q)->kw == KW_in) {
        q.i++;
        if (!gm(named_rule(S("interp")), &q, &in) || !ps_peek(&q) || ps_peek(&q)->type != TK_COMMA)
            return false;
        q.i++;
    }
    int n = 0;
    for (;; q.i++) {
        if (n == PALETTES_MAX || !ps_peek(&q))
            return false;
        const bool first = ty_numeric(&q, CAT_PCT, &pc[n]);
        if (!first)
            pc[n] = NULL;
        if (!ty_palette(&q, 0, &it[n]))
            return false;
        if (!first && ps_peek(&q) && ps_peek(&q)->type != TK_COMMA &&
            !ty_numeric(&q, CAT_PCT, &pc[n]))
            return false;
        if (pc[n] && pc[n]->t == VT_PCT && (pc[n]->num < 0 || pc[n]->num > 100))
            return false;
        n++;
        if (!ps_peek(&q))
            break;
        if (ps_peek(&q)->type != TK_COMMA)
            return false;
    }
    if (in && val_kw(in, KW_oklab))
        in = NULL;
    if (in && val_kw(in, KW_xyz))
        in = val_new_kw(p->a, KW_xyz_d65);
    if (in && VT_IS_LIST(in->t) && in->n == 2 && in->v[1] && VT_IS_LIST(in->v[1]->t) &&
        val_kw(in->v[1]->v[0], KW_shorter))
        in = in->v[0];
    const Val* pre[3] = {val_new_kw(p->a, KW_in), in, delim(p, ',')};
    *out = css_palette_mix(p->a, in ? val_new_list(p->a, VT_SEQ, 0, pre, 3) : NULL, it, pc, n);
    return true;
}

/**
 * first || [ force-end | allow-end ] || last, kept in the order written
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_hanging(PS* p, int arg, const Val** out) {
    static const G* g;
    if (!g)
        g = named_rule(S("hanging-raw"));
    UNUSED(arg);
    if (!gm(g, p, out))
        return false;
    const Val* l = *out;
    for (u32 i = 0; i < l->n; i++)
        for (u32 j = 0; j < i; j++) {
            bool e = l->v[i]->kw == KW_force_end || l->v[i]->kw == KW_allow_end,
                 f = l->v[j]->kw == KW_force_end || l->v[j]->kw == KW_allow_end;
            if (l->v[i]->kw == l->v[j]->kw || (e && f))
                return false;
        }
    return true;
}

/**
 * calc-size( <basis> , <calculation> ): a function of the basis, a keyword or a length, and the
 * calculation. arg: 1 max-*, no auto; 2 flex-basis
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_calc_size(PS* p, int arg, const Val** out) {
    const Tok* t = &p->t[p->i];
    if (t->type != TK_FUNC || t->kw != KW_calc_size || p->depth > 20)
        return false;
    PS q = ps_enter(p);
    const Val* k[2];
    if (!(t = ps_peek(&q)))
        return false;
    const bool any = t->type == TK_IDENT && t->kw == KW_any;
    if (t->type == TK_IDENT) {
        const u16 w = t->kw;
        if (!any && !(w == KW_auto && arg != 1) && w != KW_min_content && w != KW_max_content &&
            w != KW_fit_content && w != KW_stretch && !(w == KW_content && arg == 2))
            return false;
        k[0] = val_new_kw(p->a, w);
        q.i++;
    } else if (t->type == TK_NUM)
        return false;
    else if (!ty_calc_size(&q, arg, &k[0]) && !ty_numeric(&q, CAT_LEN | TA_PCT, &k[0]))
        return false;
    if (k[0]->t == VT_DIM && css_units[k[0]->unit].factor != 0)
        k[0] = val_new_dim(p->a, k[0]->num * css_units[k[0]->unit].factor, U_px);
    if (!(t = ps_peek(&q)) || t->type != TK_COMMA)
        return false;
    q.i++;
    const CalcNode* n;
    if (!parse_calc_size_sum(&q, !any, &n))
        return false;
    Val* c  = val_new(p->a, VT_CALC);
    c->unit = CAT_LEN;
    c->kw   = CR_NONNEG;
    c->calc = n;
    k[1]    = c;
    *out    = val_new_list(p->a, VT_FN, KW_calc_size, k, 2);
    return true;
}

/**
 * TypeFn: a <position-area>.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_area(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    return css_parse_area(p, out);
}

/**
 * TypeFn: an option of position-try-fallbacks.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_try(PS* p, int arg, const Val** out) {
    UNUSED(arg);
    return css_parse_try(p, out);
}

static const struct {
    const char* name;
    TypeFn fn;
    int arg;
} types[] = {
    {"area", ty_area, 0},
    {"try", ty_try, 0},
    {"calc-size", ty_calc_size, 0},
    {"max-calc-size", ty_calc_size, 1},
    {"basis-calc-size", ty_calc_size, 2},
    {"length", ty_numeric, CAT_LEN},
    {"length+", ty_numeric, CAT_LEN | CR_NONNEG << 12},
    {"lp", ty_numeric, CAT_LEN | TA_PCT},
    {"lp+", ty_numeric, CAT_LEN | TA_PCT | CR_NONNEG << 12},
    {"svg-lp", ty_numeric, CAT_LEN | TA_PCT | TA_SVG},
    {"svg-lp+", ty_numeric, CAT_LEN | TA_PCT | TA_SVG | CR_NONNEG << 12},
    {"num", ty_numeric, CAT_NUM},
    {"num+", ty_numeric, CAT_NUM | CR_NONNEG << 12},
    {"int", ty_numeric, CAT_NUM | CR_INT << 12},
    {"int1", ty_numeric, CAT_NUM | CR_INT1 << 12},
    {"int0", ty_numeric, CAT_NUM | CR_INT0 << 12},
    {"pct", ty_numeric, CAT_PCT},
    {"pct+", ty_numeric, CAT_PCT | CR_NONNEG << 12},
    {"numpct", ty_numpct, 0},
    {"numpct+", ty_numpct, CR_NONNEG << 12},
    {"alpha", ty_alpha, 0},
    {"angle", ty_numeric, CAT_ANGLE},
    {"angle0", ty_numeric, CAT_ANGLE | TA_ZERO},
    {"anglepct", ty_numeric, CAT_ANGLE | TA_ZERO | TA_PCT},
    {"time", ty_numeric, CAT_TIME},
    {"time+", ty_numeric, CAT_TIME | CR_NONNEG << 12},
    {"res", ty_numeric, CAT_RES | CR_NONNEG << 12},
    {"flex+", ty_numeric, CAT_FLEX | CR_NONNEG << 12},
    {"weight", ty_weight, 0},
    {"string", ty_string, 0},
    {"ident", ty_ident, 0},
    {"dashed", ty_ident, 1},
    {"container-ident", ty_ident, 2},
    {"ident-not-none", ty_ident, 3},
    {"url", ty_url, 0},
    {"url-or-string", ty_url, 1},
    {"color", ty_color, 0},
    {"position", ty_position, 0},
    {"pos2", ty_pos2, 0},
    {"family", ty_family, 0},
    {"lines", ty_lines, 0},
    {"image", ty_image, 0},
    {"easing", ty_easing, 0},
    {"bgpos", ty_bgpos, 0},
    {"palette", ty_palette, 0},
    {"hanging", ty_hanging, 0},
};

/**
 * Look up the matcher and argument of a basic type by name, or NULL.
 * @param name (Str)
 * @param arg (int*)
 * @return (TypeFn)
 */
static TypeFn type_fn(Str name, int* arg) {
    for (size_t i = 0; i < ARRAY_LEN(types); i++)
        if (str_eq(name, str_c(types[i].name))) {
            *arg = types[i].arg;
            return types[i].fn;
        }
    return NULL;
}

#define STOPS "[ <color> && <lp>{0,2} | <lp> ]#"
#define ANGLE_STOPS "[ <color> && <anglepct>{0,2} | <anglepct> ]#"
#define INTERP "[ in <interp> ]"
#define RADIAL                                                                                     \
    "[ [ [ [ [ circle | ellipse ] || [ closest-side | farthest-side | closest-corner | "           \
    "farthest-corner | <length+> | <lp+>{2} ] ]? [ at <position> ]? ] || " INTERP " ] , ]? " STOPS
#define CONIC "[ [ [ [ from <angle0> ]? [ at <position> ]? ] || " INTERP " ] , ]? " ANGLE_STOPS
#define LINEAR                                                                                     \
    "[ [ [ <angle0> | to [ [ left | right ] || [ top | bottom ] ] ] || " INTERP " ] , ]? " STOPS

static struct {
    const char *name, *def;
    const G* g;
    bool busy;
} rules[] = {
    {"line-width", "thin | medium | thick | <length+>", 0, 0},
    {"size",
     "auto | min-content | max-content | fit-content | stretch | <lp+> | fit-content( <lp+> ) | "
     "stretch( <lp+> ) | <calc-size>",
     0, 0},
    {"max-size",
     "none | min-content | max-content | fit-content | stretch | <lp+> | fit-content( <lp+> ) | "
     "stretch( <lp+> ) | <max-calc-size>",
     0, 0},
    {"interp",
     "srgb | srgb-linear | display-p3 | display-p3-linear | a98-rgb | prophoto-rgb | rec2020 | lab "
     "| oklab | xyz | xyz-d50 | xyz-d65 | [ hsl | hwb | lch | oklch ] [ [ shorter | longer | "
     "increasing | decreasing ] hue ]?",
     0, 0},
    {"gradient",
     "linear-gradient( " LINEAR " ) | repeating-linear-gradient( " LINEAR
     " ) | radial-gradient( " RADIAL " ) | repeating-radial-gradient( " RADIAL
     " ) | conic-gradient( " CONIC " ) | repeating-conic-gradient( " CONIC " )"
     " | -webkit-linear-gradient( [ [ <angle0> | [ left | right ] || [ top | bottom ] ] , ]? " STOPS
     " )",
     0, 0},
    {"image-set-arg", "[ <url-or-string> | <gradient> ] [ <res> || type( <string> ) ]?", 0, 0},
    {"image-inner",
     "<url> | <gradient> | image-set( <image-set-arg># ) | -webkit-image-set( <image-set-arg># ) | "
     "image( <color> )",
     0, 0},
    {"image-raw",
     "<url> | <gradient> | image-set( <image-set-arg># ) | -webkit-image-set( <image-set-arg># ) | "
     "image( <color> ) | light-dark( [ none | <image-inner> ] , [ none | <image-inner> ] )",
     0, 0},
    {"hanging-raw", "[ first | last | force-end | allow-end ]{1,3}", 0, 0},
    {"ratio", "<num+> [ / <num+> ]?", 0, 0},
    {"easing-raw",
     "linear | ease | ease-in | ease-out | ease-in-out | step-start | step-end | cubic-bezier( "
     "<num>#{4} ) | steps( <int1> [ , [ jump-start | jump-end | jump-none | jump-both | start | "
     "end ] ]? ) | linear( [ <num> && <pct>{0,2} ]# )",
     0, 0},
    {"counter",
     "counter( <ident-not-none> [ , <ident-not-none> ]? ) | counters( <ident-not-none> , <string> "
     "[ , <ident-not-none> ]? )",
     0, 0},
    {"transform-fn",
     "translate( <lp> [ , <lp> ]? ) | translatex( <lp> ) | translatey( <lp> ) | translatez( "
     "<length> ) | translate3d( <lp> , <lp> , <length> )"
     " | scale( <alpha> [ , <alpha> ]? ) | scalex( <alpha> ) | scaley( <alpha> ) | scalez( <alpha> "
     ") | scale3d( <alpha> , <alpha> , <alpha> )"
     " | rotate( <angle0> ) | rotatex( <angle0> ) | rotatey( <angle0> ) | rotatez( <angle0> ) | "
     "rotate3d( <num> , <num> , <num> , <angle0> )"
     " | skew( <angle0> [ , <angle0> ]? ) | skewx( <angle0> ) | skewy( <angle0> ) | matrix( "
     "<num>#{6} ) | matrix3d( <num>#{16} ) | perspective( [ none | <length+> ] )",
     0, 0},
    {"filter-fn",
     "blur( <length+>? ) | brightness( <numpct+>? ) | contrast( <numpct+>? ) | grayscale( "
     "<numpct+>? ) | invert( <numpct+>? ) | opacity( <numpct+>? ) | saturate( <numpct+>? )"
     " | sepia( <numpct+>? ) | hue-rotate( <angle0>? ) | drop-shadow( <color>? && [ <length>{2} "
     "<length+>? ] )",
     0, 0},
    {"radii", "<lp+>{1,4} [ / <lp+>{1,4} ]?", 0, 0},
    {"basic-shape",
     "inset( <lp>{1,4} [ round <radii> ]? ) | circle( [ closest-side | farthest-side | "
     "closest-corner | farthest-corner | <lp+> ]? [ at <position> ]? ) | ellipse( [ [ closest-side "
     "| farthest-side | closest-corner | farthest-corner | <lp+> ]{1,2} ]? [ at <position> ]? )"
     " | rect( [ auto | <lp> ]{4} [ round <radii> ]? ) | xywh( [ <lp>{2} <lp+>{2} ] [ round "
     "<radii> ]? )"
     " | polygon( [ [ nonzero | evenodd ] , ]? [ <lp> <lp> ]# ) | path( [ [ nonzero | evenodd ] , "
     "]? <string> )"
     " | shape( [ nonzero | evenodd ]? from <position> , <shape-cmd># )",
     0, 0},
    {"ray",
     "ray( <angle> && [ closest-side | closest-corner | farthest-side | farthest-corner | sides ]? "
     "&& contain? && [ at <position> ]? )",
     0, 0},
    {"shape-end", "to <position> | by <lp>{2}", 0, 0},
    {"shape-ctl", "[ <lp>{2} from [ start | end | origin ] ] | <position>", 0, 0},
    {"shape-cmd",
     "[ move | line ] <shape-end> | hline [ to [ <lp> | left | center | right | x-start | x-end ] "
     "| by <lp> ] | vline [ to [ <lp> | top | center | bottom | y-start | y-end ] | by <lp> ]"
     " | curve <shape-end> with <shape-ctl> [ / <shape-ctl> ]? | smooth <shape-end> [ with "
     "<shape-ctl> ]? | arc <shape-end> of <lp>{1,2} [ [ cw | ccw ] || [ large | small ] || [ "
     "rotate <angle0> ] ]? | close",
     0, 0},
    {"track-breadth", "auto | min-content | max-content | <lp+> | <flex+>", 0, 0},
    {"inflexible-breadth", "auto | min-content | max-content | <lp+>", 0, 0},
    {"track-size",
     "<track-breadth> | minmax( <inflexible-breadth> , <track-breadth> ) | fit-content( <lp+> )", 0,
     0},
    {"track-repeat",
     "repeat( [ auto-fill | auto-fit | <int1> ] , [ <lines>? <track-size> ]+ <lines>? )", 0, 0},
    {"grid-template",
     "none | subgrid [ <lines> | repeat( [ auto-fill | <int1> ] , <lines>+ ) ]* | [ <lines>? [ "
     "<track-repeat> | <track-size> ] ]+ <lines>?",
     0, 0},
    {"grid-line",
     "auto | [ span && [ <int1> || <grid-ident> ] ] | <int> && <grid-ident>? | <grid-ident>", 0, 0},
    {"grid-ident", NULL, 0, 0},
};

/**
 * Match a custom identifier that a grid line can use, so not `auto` or `span`.
 * @param p (PS*)
 * @param arg (int)
 * @param out (const Val**)
 * @return (bool)
 */
static bool ty_grid_ident(PS* p, int arg, const Val** out) {
    const Tok* t = &p->t[p->i];
    return t->kw != KW_auto && t->kw != KW_span && ty_ident(p, arg, out);
}

/**
 * A word gets its keyword id when the first grammar with it is compiled, and tokens made before
 * that would not match.
 * @return (void)
 */
void grammar_compile_rules(void) {
    for (size_t i = 0; i < ARRAY_LEN(rules); i++)
        if (rules[i].def && !rules[i].g)
            rules[i].g = grammar_compile(str_c(rules[i].def));
}

/**
 * Return a named grammar rule, compiled on first use, or NULL when it is unknown.
 * @param name (Str)
 * @return (const G*)
 */
static const G* named_rule(Str name) {
    for (size_t i = 0; i < ARRAY_LEN(rules); i++) {
        if (!str_eq(name, str_c(rules[i].name)))
            continue;
        if (!rules[i].def) {
            G* g  = arena_new(&garena, G);
            g->op = G_TYPE;
            g->fn = ty_grid_ident;
            return g;
        }
        if (rules[i].busy)
            panic("css grammar: recursive rule %s", rules[i].name);
        if (!rules[i].g) {
            rules[i].busy = true;
            rules[i].g    = compile(str_c(rules[i].def));
            rules[i].busy = false;
        }
        return rules[i].g;
    }
    return NULL;
}

/**
 * @property syntax strings: component names from a fixed list, custom idents, `|`, and one trailing
 * + or #.
 * @param s (Str)
 * @param a (Arena*)
 * @return (const G*)
 */
const G* grammar_compile_syntax(Str s, Arena* a) {
    static const struct {
        const char *name, *as;
    } comp[] = {{"length", "length"},
                {"number", "num"},
                {"percentage", "pct"},
                {"length-percentage", "lp"},
                {"color", "color"},
                {"image", "image"},
                {"url", "url"},
                {"integer", "int"},
                {"angle", "angle"},
                {"time", "time"},
                {"resolution", "res"},
                {"transform-function", "transform-fn"},
                {"custom-ident", "ident"},
                {"string", "string"},
                {"transform-list", "transform-fn"}};

    s               = str_trim(s);
    VEC(const G*) v = {0};
    GC c            = {s.p, s.p + s.n, a, true};
    while (c.ok) {
        gws(&c);
        const G* g = NULL;
        bool list  = false;
        if (c.p < c.e && *c.p == '<') {
            const char* q = ++c.p;
            while (c.p < c.e && *c.p != '>')
                c.p++;
            Str name = str_n(q, (size_t)(c.p - q));
            if (c.p >= c.e)
                break;
            c.p++;
            for (size_t i = 0; i < ARRAY_LEN(comp); i++)
                if (str_eq(name, str_c(comp[i].name))) {
                    int arg  = 0;
                    TypeFn f = type_fn(str_c(comp[i].as), &arg);
                    if (f) {
                        G* t   = gnew(&c, G_TYPE);
                        t->fn  = f;
                        t->arg = arg;
                        g      = t;
                    } else
                        g = named_rule(str_c(comp[i].as));
                    list = !strcmp(comp[i].name, "transform-list");
                }
        } else {
            Lex l = lex_new(str_n(c.p, (size_t)(c.e - c.p)), a);
            Tok t;
            css_lex_next(&l, &t);
            u16 kw = t.type == TK_IDENT ? kw_id(t.s) : 0;
            if (t.type == TK_IDENT && !css_is_wide(kw) && kw != KW_default && kwt.names.n < 60000) {
                G* k      = gnew(&c, G_KWS);
                k->n      = 1;
                k->kws    = arena_array(a, u16, 1);
                k->kws[0] = k->lo = k->hi = kw_add(t.s);
                g                         = k;
                c.p                       = l.p;
            }
        }
        if (!g)
            break;
        if (list || (c.p < c.e && (*c.p == '+' || *c.p == '#'))) {
            if (list && c.p < c.e && (*c.p == '+' || *c.p == '#'))
                break;
            G* r     = gnew(&c, G_REP);
            r->min   = 1;
            r->max   = 0xFFFF;
            r->n     = 1;
            r->comma = !list && *c.p++ == '#';
            r->k     = arena_array(a, const G*, 1);
            r->k[0]  = g;
            g        = r;
        }
        vec_push(&v, g);
        gws(&c);
        if (c.p >= c.e) {
            g = gjoin(&c, G_ALT, v.p, v.n);
            vec_free(&v);
            return g;
        }
        if (*c.p++ != '|')
            break;
    }
    vec_free(&v);
    return NULL;
}

/**
 * Match a position and complete it to four parts; `three` allows three values.
 * @param p (PS*)
 * @param three (bool)
 * @param out (const Val**)
 * @return (bool)
 */
bool parse_position(PS* p, bool three, const Val** out) {
    static const G* g;
    if (!g)
        g = grammar_compile(S("[ left | right | top | bottom | center | <lp> ]{1,4}"));
    int s = p->i;
    const Val* l;
    if (!gm(g, p, &l))
        return false;
    const Val** v   = l->v;
    u32 n           = l->n;
    const Val* r[4] = {0};
#define ISX(k) ((k)->t == VT_KW && ((k)->kw == KW_left || (k)->kw == KW_right))
#define ISY(k) ((k)->t == VT_KW && ((k)->kw == KW_top || (k)->kw == KW_bottom))
#define ISC(k) ((k)->t == VT_KW && (k)->kw == KW_center)
#define ISL(k) ((k)->t != VT_KW)
    if (n == 1) {
        if (ISY(v[0])) {
            r[0] = val_new_kw(p->a, KW_center);
            r[2] = v[0];
        } else {
            if (ISL(v[0]))
                r[1] = v[0];
            else
                r[0] = v[0];
            r[2] = val_new_kw(p->a, KW_center);
        }
    } else if (n == 2) {
        const Val *x = v[0], *y = v[1];
        if ((ISY(x) || ISX(y)) && !ISL(x) && !ISL(y)) {
            x = v[1];
            y = v[0];
        }
        if (ISY(x) || ISX(y))
            goto bad;
        if (ISL(x))
            r[1] = x;
        else
            r[0] = x;
        if (ISL(y))
            r[3] = y;
        else
            r[2] = y;
    } else {
        if (n == 3 && !three)
            goto bad;
        int hx = -1, hy = -1;
        for (u32 i = 0; i < n;) {
            if (ISL(v[i]))
                goto bad;
            u32 k          = i++;
            const Val* off = i < n && ISL(v[i]) ? v[i++] : NULL;
            if (off && ISC(v[k]))
                goto bad;
            bool isx = ISX(v[k]) || (ISC(v[k]) && (hy >= 0 || (i < n && ISY(v[i]))) && hx < 0);
            if (isx) {
                if (hx >= 0)
                    goto bad;
                hx   = 1;
                r[0] = v[k];
                r[1] = off;
            } else {
                if (hy >= 0)
                    goto bad;
                hy   = 1;
                r[2] = v[k];
                r[3] = off;
            }
        }
        if (hx < 0 || hy < 0)
            goto bad;
    }
    *out = val_new_list(p->a, VT_SEQ, 0, r, 4);
    return true;
bad:
    p->i = s;
    return false;
}

/**
 * Return the length of a URL's scheme with its colon, or 0 when it has none.
 * @param s (Str)
 * @return (size_t)
 */
static size_t scheme_len(Str s) {
    if (!s.n || !ch_alpha(s.p[0]))
        return 0;
    for (size_t i = 1; i < s.n; i++) {
        if (s.p[i] == ':')
            return i + 1;
        if (!ch_alpha(s.p[i]) && !ch_digit(s.p[i]) && s.p[i] != '+' && s.p[i] != '-' &&
            s.p[i] != '.')
            return 0;
    }
    return 0;
}

/**
 * Resolve a URL against a hierarchical base, copied into arena `a`.
 * @param base (Str)
 * @param rel (Str)
 * @param a (Arena*)
 * @return (Str)
 */
Str css_url_join(Str base, Str rel, Arena* a) {
    rel       = str_trim(rel);
    size_t sc = scheme_len(base);
    if (scheme_len(rel) || !sc)
        return arena_str(a, rel);
    Buf b       = {0};
    size_t auth = sc;
    bool hier   = base.n >= sc + 2 && base.p[sc] == '/' && base.p[sc + 1] == '/';
    if (!hier)
        return arena_str(a, rel);
    for (auth = sc + 2; auth < base.n && !strchr("/?#", base.p[auth]); auth++) {
    }
    size_t path_end = auth;
    while (path_end < base.n && base.p[path_end] != '?' && base.p[path_end] != '#')
        path_end++;
    if (str_starts(rel, S("//"))) {
        buf_put(&b, base.p, sc);
        buf_puts(&b, rel);
    } else if (!rel.n || rel.p[0] == '?' || rel.p[0] == '#') {
        size_t e = path_end;
        if (!rel.n || rel.p[0] == '#')
            while (e < base.n && base.p[e] != '#')
                e++;
        buf_put(&b, base.p, e);
        buf_puts(&b, rel);
    } else {
        size_t qs = 0;
        while (qs < rel.n && rel.p[qs] != '?' && rel.p[qs] != '#')
            qs++;
        Buf m = {0};
        if (rel.p[0] != '/') {
            size_t dir = path_end;
            while (dir > auth && base.p[dir - 1] != '/')
                dir--;
            if (dir > auth)
                buf_puts(&m, str_sub(base, auth, dir));
            else
                buf_putc(&m, '/');
        }
        buf_put(&m, rel.p, qs);
        buf_put(&b, base.p, auth);
        size_t root = b.n;
        for (size_t i = 1; i <= m.n;) {
            size_t j = i;
            while (j < m.n && m.p[j] != '/')
                j++;
            Str seg   = str_n(m.p + i, j - i);
            bool last = j >= m.n, up = str_eq(seg, S("..")), dot = up || str_eq(seg, S("."));
            if (up) {
                while (b.n > root && b.p[b.n - 1] != '/')
                    b.n--;
                if (b.n > root)
                    b.n--;
            }
            if (!dot) {
                buf_putc(&b, '/');
                buf_puts(&b, seg);
            } else if (last)
                buf_putc(&b, '/');
            i = j + 1;
        }
        buf_free(&m);
        buf_puts(&b, str_sub(rel, qs, rel.n));
    }
    Str r = arena_str(a, buf_str(&b));
    buf_free(&b);
    return r;
}

void value_init(void);

/**
 * Enter all keywords and colour names; needed before anything is parsed.
 * @return (void)
 */
void value_init(void) {
    init_keywords();
    for (int i = 0; color_name_at(i).p; i++)
        kw_add(color_name_at(i));
}
