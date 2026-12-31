#include "internal.h"
#include <stdio.h>

struct Scope {
    Scope* up;
    Map names;
    bool of_function;
};

typedef struct Symbol {
    GVar* var;
    GStruct* st;
} Symbol;

typedef struct Quals {
    bool constant, invariant, flat, smooth, centroid, layout_std140, row_major, column_major, any;
    bool has_layout;
    u8 precision;
    i32 location;
    Str storage;
} Quals;

/**
 * Return the token that is next.
 * @param c (const Compiler*)
 * @return (const Tok*)
 */
const Tok* tok(const Compiler* c) { return &c->toks.p[c->at]; }

/**
 * Tell whether the next token has this text.
 * @param c (const Compiler*)
 * @param s (const char*)
 * @return (bool)
 */
bool tok_is(const Compiler* c, const char* s) { return str_eq(tok(c)->s, str_c(s)); }

/**
 * Take the next token if it has this text.
 * @param c (Compiler*)
 * @param s (const char*)
 * @return (bool)
 */
bool tok_take(Compiler* c, const char* s) {
    if (!tok_is(c, s) || tok(c)->kind == TK_END)
        return false;
    c->at++;
    return true;
}

/**
 * Take the next token, which has to have this text.
 * @param c (Compiler*)
 * @param s (const char*)
 * @return (void)
 */
void tok_need(Compiler* c, const char* s) {
    if (!tok_take(c, s))
        glsl_fail(c, tok(c)->line, tok(c)->s, "syntax error: '%s' expected", s);
}

/**
 * Tell whether a word belongs to the language, or is kept for later versions.
 * @param c (const Compiler*)
 * @param s (Str)
 * @return (bool)
 */
static bool reserved(const Compiler* c, Str s) {
    static const char both[] =
        " const uniform break continue do for while if else in out inout float int void bool true "
        "false discard return struct precision highp mediump lowp invariant asm class union enum "
        "typedef template this goto inline noinline volatile public static extern external "
        "interface long short double half fixed unsigned input output hvec2 hvec3 hvec4 dvec2 "
        "dvec3 "
        "dvec4 fvec2 fvec3 fvec4 sampler1D sampler1DShadow sampler2DRect sampler3DRect "
        "sampler2DRectShadow sizeof cast namespace using switch default ";
    static const char old[] = " attribute varying packed flat superp sampler3D sampler2DShadow ";
    static const char es3[] = " attribute varying layout centroid flat smooth case uint coherent "
                              "restrict readonly writeonly resource atomic_uint noperspective "
                              "patch sample subroutine common partition active filter image1D "
                              "image2D image3D imageCube iimage1D iimage2D iimage3D iimageCube "
                              "uimage1D uimage2D uimage3D uimageCube sampler1DArray "
                              "sampler1DArrayShadow isampler1D isampler1DArray usampler1D "
                              "usampler1DArray sampler2DMS isampler2DMS usampler2DMS "
                              "samplerBuffer isamplerBuffer usamplerBuffer ";
    char word[40];
    if (s.n > 30)
        return false;
    snprintf(word, sizeof word, " " STR_FMT " ", STR_ARG(s));
    GType t;
    return strstr(both, word) || strstr(c->s->es3 ? es3 : old, word) ||
           (type_name(c, s, &t) && t.base != GL_BASE_STRUCT);
}

/**
 * Take a name that a shader may give to something of its own.
 * @param c (Compiler*)
 * @return (Str)
 */
Str tok_new_name(Compiler* c) {
    const Tok* t = tok(c);
    if (t->kind != TK_WORD || reserved(c, t->s))
        glsl_fail(c, t->line, t->s, "syntax error: a name is expected");
    if (str_starts(t->s, S("gl_")) || str_starts(t->s, S("webgl_")) ||
        str_starts(t->s, S("_webgl_")) || str_starts(t->s, S("__")))
        glsl_fail(c, t->line, t->s, "reserved built-in name");
    if (t->s.n > (c->s->caps.webgl2 ? 1024u : 256u))
        glsl_fail(c, t->line, str_cut(t->s, 30), "the name is too long");
    c->at++;
    return t->s;
}

/**
 * Open a scope.
 * @param c (Compiler*)
 * @param of_function (bool)
 * @return (void)
 */
static void push_scope(Compiler* c, bool of_function) {
    Scope* s       = arena_new(c->mem, Scope);
    s->up          = c->scope;
    s->of_function = of_function;
    c->scope       = s;
}

/**
 * Leave a scope.
 * @param c (Compiler*)
 * @return (void)
 */
static void pop_scope(Compiler* c) {
    map_free(&c->scope->names);
    c->scope = c->scope->up;
}

/**
 * Return what a name stands for, or NULL.
 * @param c (const Compiler*)
 * @param name (Str)
 * @return (Symbol*)
 */
static Symbol* lookup(const Compiler* c, Str name) {
    for (const Scope* s = c->scope; s; s = s->up) {
        Symbol* y = map_get(&s->names, name);
        if (y)
            return y;
    }
    return NULL;
}

/**
 * Return the variable of a name, or NULL.
 * @param c (const Compiler*)
 * @param name (Str)
 * @return (GVar*)
 */
GVar* scope_var(const Compiler* c, Str name) {
    const Symbol* y = lookup(c, name);
    if (y)
        return y->var;
    for (int i = 0; str_starts(name, S("gl_")) && i < c->s->nbuiltin_vars; i++)
        if (str_eq(c->s->builtin_vars[i].name, name))
            return &c->s->builtin_vars[i];
    return NULL;
}

/**
 * Return the struct of a name, or NULL.
 * @param c (const Compiler*)
 * @param name (Str)
 * @return (GStruct*)
 */
GStruct* scope_struct(const Compiler* c, Str name) {
    const Symbol* y = lookup(c, name);
    return y ? y->st : NULL;
}

/**
 * Tell whether a variable or type of this name hides functions of the same name.
 * @param c (const Compiler*)
 * @param name (Str)
 * @return (bool)
 */
bool scope_hides_functions(const Compiler* c, Str name) { return lookup(c, name) != NULL; }

/**
 * Find the function of the shader that takes these arguments.
 * @param c (Compiler*)
 * @param name (Str)
 * @param args (Expr**)
 * @param n (int)
 * @param any (bool*)
 * @return (GFunc*)
 */
GFunc* scope_overload(Compiler* c, Str name, Expr** args, int n, bool* any) {
    for (size_t i = 0; i < c->s->funcs.n; i++) {
        GFunc* f = c->s->funcs.p[i];
        if (!str_eq(f->name, name))
            continue;
        *any     = true;
        bool fit = f->nparams == n;
        for (int k = 0; fit && k < n; k++)
            fit = type_eq(f->params[k]->t, args[k]->t);
        if (fit)
            return f;
    }
    return NULL;
}

/**
 * Give a name to a variable or a struct in the scope here.
 * @param c (Compiler*)
 * @param name (Str)
 * @param var (GVar*)
 * @param st (GStruct*)
 * @param line (i32)
 * @return (void)
 */
static void declare(Compiler* c, Str name, GVar* var, GStruct* st, i32 line) {
    if (map_has(&c->scope->names, name) ||
        (c->scope->up && c->scope->up->of_function && map_has(&c->scope->up->names, name)))
        glsl_fail(c, line, name, "redefinition");
    bool any = false;
    if (!c->scope->up)
        for (size_t i = 0; i < c->s->funcs.n; i++)
            any |= str_eq(c->s->funcs.p[i]->name, name);
    if (any || (!c->scope->up && c->s->es3 && builtin_exists(c, name)))
        glsl_fail(c, line, name, "redefinition of a function");
    Symbol* y = arena_new(c->mem, Symbol);
    *y        = (Symbol){.var = var, .st = st};
    map_set(&c->scope->names, name, y);
}

/**
 * Look a name up among the types; structs too.
 * @param c (const Compiler*)
 * @param s (Str)
 * @param out (GType*)
 * @return (bool)
 */
bool type_name(const Compiler* c, Str s, GType* out) {
    static const struct {
        const char* name;
        u8 base, rows, cols, es3;
    } plain[] = {{"float", GL_BASE_FLOAT, 1, 1, 0},  {"vec2", GL_BASE_FLOAT, 2, 1, 0},
                 {"vec3", GL_BASE_FLOAT, 3, 1, 0},   {"vec4", GL_BASE_FLOAT, 4, 1, 0},
                 {"mat2", GL_BASE_FLOAT, 2, 2, 0},   {"mat3", GL_BASE_FLOAT, 3, 3, 0},
                 {"mat4", GL_BASE_FLOAT, 4, 4, 0},   {"int", GL_BASE_INT, 1, 1, 0},
                 {"ivec2", GL_BASE_INT, 2, 1, 0},    {"ivec3", GL_BASE_INT, 3, 1, 0},
                 {"ivec4", GL_BASE_INT, 4, 1, 0},    {"bool", GL_BASE_BOOL, 1, 1, 0},
                 {"bvec2", GL_BASE_BOOL, 2, 1, 0},   {"bvec3", GL_BASE_BOOL, 3, 1, 0},
                 {"bvec4", GL_BASE_BOOL, 4, 1, 0},   {"void", GL_BASE_VOID, 0, 0, 0},
                 {"uint", GL_BASE_UINT, 1, 1, 1},    {"uvec2", GL_BASE_UINT, 2, 1, 1},
                 {"uvec3", GL_BASE_UINT, 3, 1, 1},   {"uvec4", GL_BASE_UINT, 4, 1, 1},
                 {"mat2x2", GL_BASE_FLOAT, 2, 2, 1}, {"mat2x3", GL_BASE_FLOAT, 3, 2, 1},
                 {"mat2x4", GL_BASE_FLOAT, 4, 2, 1}, {"mat3x2", GL_BASE_FLOAT, 2, 3, 1},
                 {"mat3x3", GL_BASE_FLOAT, 3, 3, 1}, {"mat3x4", GL_BASE_FLOAT, 4, 3, 1},
                 {"mat4x2", GL_BASE_FLOAT, 2, 4, 1}, {"mat4x3", GL_BASE_FLOAT, 3, 4, 1},
                 {"mat4x4", GL_BASE_FLOAT, 4, 4, 1}};

    static const char* const shapes[] = {
        "sampler2D",       "samplerCube",       "sampler3D", "sampler2DArray",
        "sampler2DShadow", "samplerCubeShadow", "",          "sampler2DArrayShadow"};
    for (size_t i = 0; i < ARRAY_LEN(plain); i++)
        if (str_eq(s, str_c(plain[i].name)) && (!plain[i].es3 || c->s->es3)) {
            *out = TYPE(plain[i].base, plain[i].rows, plain[i].cols);
            return true;
        }
    const u8 gives = s.n && s.p[0] == 'i'   ? GL_BASE_INT
                     : s.n && s.p[0] == 'u' ? GL_BASE_UINT
                                            : GL_BASE_FLOAT;
    const Str rest = gives == GL_BASE_FLOAT ? s : str_sub(s, 1, s.n);
    for (size_t i = 0; i < ARRAY_LEN(shapes); i++)
        if (rest.n && str_eq(rest, str_c(shapes[i])) &&
            (c->s->es3 || (gives == GL_BASE_FLOAT && i < 2)) && (i < 4 || gives == GL_BASE_FLOAT)) {
            *out = (GType){.base = GL_BASE_SAMPLER,
                           .rows = 1,
                           .cols = 1,
                           .smp  = {.shape = (u8)(i % 4), .gives = gives, .shadow = i >= 4}};
            return true;
        }
    GStruct* st = scope_struct(c, s);
    if (st)
        *out = (GType){.base = GL_BASE_STRUCT, .st = st};
    return st != NULL;
}

/**
 * Read the length of an array and ']'; '[' was taken.
 * @param c (Compiler*)
 * @return (i32)
 */
i32 glsl_array_length(Compiler* c) {
    const i32 line = tok(c)->line;
    Expr* e        = glsl_conditional(c);
    tok_need(c, "]");
    if (!e->constant || !e->value || !type_scalar(e->t) ||
        (e->t.base != GL_BASE_INT && e->t.base != GL_BASE_UINT))
        glsl_fail(c, line, S("[]"), "array size must be a constant integer expression");
    if (e->value->i <= 0 || e->value->i > ARRAY_MAX)
        glsl_fail(c, line, S("[]"), "array size must be between 1 and %d", ARRAY_MAX);
    return e->value->i;
}

/**
 * Read [N] after a type or name, if it is there. empty: [] is fine.
 * @param c (Compiler*)
 * @param t (GType*)
 * @param empty (bool)
 * @return (void)
 */
static void array_suffix(Compiler* c, GType* t, bool empty) {
    if (!tok_take(c, "["))
        return;
    if (t->len)
        glsl_fail(c, tok(c)->line, S("["), "arrays of arrays are not supported");
    if (empty && tok_take(c, "]"))
        t->len = -1;
    else
        t->len = glsl_array_length(c);
    if (type_cells(*t) > 1 << 20)
        glsl_fail(c, tok(c)->line, S("["), "the array is too large");
}

/**
 * Read lowp, mediump or highp.
 * @param c (Compiler*)
 * @return (Precision)
 */
static Precision precision(Compiler* c) {
    return tok_take(c, "highp")     ? PREC_HIGH
           : tok_take(c, "mediump") ? PREC_MEDIUM
           : tok_take(c, "lowp")    ? PREC_LOW
                                    : PREC_NONE;
}

/**
 * Tell whether a precision comes next.
 * @param c (const Compiler*)
 * @return (bool)
 */
static bool tok_precision(const Compiler* c) {
    return tok_is(c, "highp") || tok_is(c, "mediump") || tok_is(c, "lowp");
}

/**
 * Return where the precision of a type without one is kept, or NULL when it has none.
 * @param c (Compiler*)
 * @param t (GType)
 * @return (u8*)
 */
static u8* default_of(Compiler* c, GType t) {
    if (t.base == GL_BASE_FLOAT)
        return &c->precision.real;
    if (t.base == GL_BASE_INT || t.base == GL_BASE_UINT)
        return &c->precision.whole;
    const int gives = t.smp.gives == GL_BASE_FLOAT ? 0 : t.smp.gives == GL_BASE_INT ? 1 : 2;
    return t.base == GL_BASE_SAMPLER
               ? &c->precision.sampler[8 * gives + 4 * t.smp.shadow + t.smp.shape]
               : NULL;
}

/**
 * Read layout(...).
 * @param c (Compiler*)
 * @param q (Quals*)
 * @return (void)
 */
static void read_layout(Compiler* c, Quals* q) {
    tok_need(c, "(");
    q->has_layout = true;
    do {
        const Tok* t = tok(c);
        if (tok_take(c, "std140")) {
            q->layout_std140 = true;
        } else if (tok_take(c, "row_major")) {
            q->row_major    = true;
            q->column_major = false;
        } else if (tok_take(c, "column_major")) {
            q->column_major = true;
            q->row_major    = false;
        } else if (tok_take(c, "location")) {
            tok_need(c, "=");
            Expr* e = glsl_conditional(c);
            if (!e->value || !type_scalar(e->t) || e->t.base == GL_BASE_FLOAT ||
                e->kind != EX_LIT || e->value->i < 0)
                glsl_fail(c, t->line, S("location"), "bad location");
            q->location = e->value->i;
        } else {
            glsl_fail(c, t->line, t->s, "unknown layout qualifier");
        }
    } while (tok_take(c, ","));
    tok_need(c, ")");
}

/**
 * Read what stands before a type.
 * @param c (Compiler*)
 * @return (Quals)
 */
static Quals qualifiers(Compiler* c) {
    static const char* const storages[] = {"attribute", "varying", "uniform", "in", "out", "inout"};
    Quals q                             = {.location = -1};
    for (;;) {
        const Tok* t = tok(c);
        bool ok      = true, hit;
        if ((hit = tok_take(c, "const")))
            q.constant = true;
        else if ((hit = tok_take(c, "invariant")))
            q.invariant = true;
        else if (c->s->es3 && (hit = tok_take(c, "flat")))
            q.flat = true;
        else if (c->s->es3 && (hit = tok_take(c, "smooth")))
            q.smooth = true;
        else if (c->s->es3 && (hit = tok_take(c, "centroid")))
            q.centroid = true;
        else if (c->s->es3 && (hit = tok_take(c, "layout")))
            read_layout(c, &q);
        else if ((hit = tok_precision(c)))
            q.precision = (u8)precision(c);
        for (size_t i = 0; !hit && i < ARRAY_LEN(storages); i++)
            if ((i > 1 || !c->s->es3) && (hit = tok_take(c, storages[i]))) {
                ok        = !q.storage.n;
                q.storage = t->s;
            }
        if (!ok)
            glsl_fail(c, t->line, t->s, "conflicting qualifiers");
        if (!hit)
            return q;
        q.any = true;
    }
}

static GType read_type(Compiler* c, u8 level);

/**
 * Read the fields of a struct or block up to '}'.
 * @param c (Compiler*)
 * @param st (GStruct*)
 * @param block (bool)
 * @param row_major (bool)
 * @return (void)
 */
static void fields(Compiler* c, GStruct* st, bool block, bool row_major) {
    const i32 line = tok(c)->line;
    bool bad       = false;
    int cap        = 0;
    tok_need(c, "{");
    while (!tok_is(c, "}") && !bad) {
        const Quals q = qualifiers(c);
        if (tok_is(c, "struct"))
            glsl_fail(c, tok(c)->line, S("struct"), "a struct cannot be defined in another");
        GType base = read_type(c, q.precision);
        if (base.base == GL_BASE_VOID || (q.any && !block && !q.precision) || q.constant ||
            (block && type_has_sampler(base)) || (base.base == GL_BASE_STRUCT && !base.st->id))
            bad = true;
        array_suffix(c, &base, false);
        do {
            GField f = {.name      = tok_new_name(c),
                        .t         = base,
                        .row_major = q.row_major || (row_major && !q.column_major)};
            array_suffix(c, &f.t, false);
            for (int i = 0; i < st->n; i++)
                bad |= str_eq(st->f[i].name, f.name);
            if (st->n == cap) {
                GField* more = arena_array(c->mem, GField, cap = cap * 2 + 8);
                if (st->n)
                    memcpy(more, st->f, (size_t)st->n * sizeof *more);
                st->f = more;
            }
            st->f[st->n++] = f;
            st->has_sampler |= type_has_sampler(f.t);
        } while (tok_take(c, ",") && !bad && st->n < 4096);
        tok_need(c, ";");
    }
    if (!st->n || bad || st->n >= 4096)
        glsl_fail(c, line, st->name, "bad fields");
    tok_need(c, "}");
}

/**
 * Return how deeply structs are nested.
 * @param st (const GStruct*)
 * @return (int)
 */
static int struct_depth(const GStruct* st) {
    int deepest = 0;
    for (int i = 0; i < st->n; i++)
        if (st->f[i].t.base == GL_BASE_STRUCT)
            deepest = MAX(deepest, struct_depth(st->f[i].t.st));
    return deepest + 1;
}

/**
 * Read a struct; the word was taken.
 * @param c (Compiler*)
 * @return (GType)
 */
static GType read_struct(Compiler* c) {
    GStruct* st    = arena_new(c->mem, GStruct);
    const i32 line = tok(c)->line;
    st->name       = tok_is(c, "{") ? S("") : tok_new_name(c);
    fields(c, st, false, false);
    st->id = ++c->s->next_id;
    if (struct_depth(st) > 4)
        glsl_fail(c, line, st->name, "structs are nested too deeply");
    if (st->name.n)
        declare(c, st->name, NULL, st, line);
    vec_push(&c->s->structs, st);
    return (GType){.base = GL_BASE_STRUCT, .st = st};
}

/**
 * Read a type, with its [N] in ES 3.00.
 * @param c (Compiler*)
 * @param level (u8) the Precision that was read before it
 * @return (GType)
 */
static GType read_type(Compiler* c, u8 level) {
    GType t              = {0};
    const Tok* at        = tok(c);
    const Precision here = precision(c);
    if (here)
        level = (u8)here;
    if (tok_take(c, "struct")) {
        t = read_struct(c);
    } else {
        if (tok(c)->kind != TK_WORD || !type_name(c, tok(c)->s, &t))
            glsl_fail(c, tok(c)->line, tok(c)->s, "syntax error");
        c->at++;
    }
    const u8* usual = default_of(c, t);
    if (level && !usual)
        glsl_fail(c, at->line, at->s, "illegal type for precision qualifier");
    t.precision = level ? level : usual ? *usual : PREC_NONE;
    if (usual && !t.precision)
        glsl_fail(c, at->line, at->s, "No precision specified for (%s)",
                  t.base == GL_BASE_FLOAT ? "float" : "sampler");
    return t;
}

/**
 * Tell whether a type begins at the next token.
 * @param c (const Compiler*)
 * @return (bool)
 */
bool tok_type(const Compiler* c) {
    GType t;
    const Tok* k = tok(c);
    return k->kind == TK_WORD &&
           (type_name(c, k->s, &t) || tok_is(c, "struct") || tok_is(c, "const") ||
            tok_precision(c) || tok_is(c, "invariant") || tok_is(c, "in") || tok_is(c, "out") ||
            tok_is(c, "uniform") || tok_is(c, "attribute") || tok_is(c, "varying") ||
            (c->s->es3 && (tok_is(c, "layout") || tok_is(c, "flat") || tok_is(c, "smooth"))));
}

/**
 * Read "precision highp float;"; the first word was taken.
 * @param c (Compiler*)
 * @return (void)
 */
static void default_precision(Compiler* c) {
    GType t;
    const Tok* at         = tok(c);
    const Precision level = precision(c);
    if (!level || !type_name(c, tok(c)->s, &t) || t.base == GL_BASE_UINT ||
        !(t.base == GL_BASE_SAMPLER ||
          (type_scalar(t) && (t.base == GL_BASE_FLOAT || t.base == GL_BASE_INT))))
        glsl_fail(c, at->line, at->s, "illegal default precision");
    c->at++;
    tok_need(c, ";");
    *default_of(c, t) = (u8)level;
}

/**
 * Say where a variable with these qualifiers lives, or fail.
 * @param c (Compiler*)
 * @param q (const Quals*)
 * @param line (i32)
 * @return (Storage)
 */
static Storage storage_of(Compiler* c, const Quals* q, i32 line) {
    const bool vertex = !c->s->fragment;
    const Str s       = q->storage;
    if (q->constant && s.n)
        glsl_fail(c, line, s, "conflicting qualifiers");
    if (q->constant)
        return IN_CONST;
    if (!s.n)
        return c->fn ? IN_LOCAL : IN_GLOBAL;
    if (c->fn || str_eq(s, S("inout")))
        glsl_fail(c, line, s, "only allowed at global scope");
    if (str_eq(s, S("uniform")))
        return IN_UNIFORM;
    if (str_eq(s, S("varying")))
        return IN_VARYING;
    if (str_eq(s, S("attribute")) && !vertex)
        glsl_fail(c, line, s, "only allowed in vertex shaders");
    if (str_eq(s, S("attribute")))
        return IN_ATTRIB;
    if (!c->s->es3)
        glsl_fail(c, line, s, "only allowed for parameters");
    return str_eq(s, S("in")) == vertex ? (vertex ? IN_ATTRIB : IN_OUTPUT) : IN_VARYING;
}

/**
 * Tell whether a type consists of numbers.
 * @param base (u8)
 * @return (bool)
 */
static bool numbers(u8 base) {
    return base == GL_BASE_FLOAT || base == GL_BASE_INT || base == GL_BASE_UINT;
}

/**
 * Return why a type cannot go from one stage to the next, or NULL.
 * @param t (GType)
 * @param es3 (bool)
 * @param flat (bool)
 * @return (const char*)
 */
static const char* bad_varying(GType t, bool es3, bool flat) {
    const bool whole = t.base == GL_BASE_STRUCT && es3;
    if ((!whole && t.base != GL_BASE_FLOAT && !(numbers(t.base) && es3)) || type_has_sampler(t))
        return "this type cannot be passed on";
    if (!whole)
        return t.base != GL_BASE_FLOAT && !flat ? "integers have to be flat" : NULL;
    for (int i = 0; i < t.st->n; i++) {
        const GType in = t.st->f[i].t;
        if (t.len || !type_plain(in) || !numbers(in.base) || (in.base != GL_BASE_FLOAT && !flat))
            return "this type cannot be passed on";
    }
    return NULL;
}

/**
 * Tell whether a variable may be called invariant.
 * @param c (const Compiler*)
 * @param v (const GVar*)
 * @return (bool)
 */
static bool may_be_invariant(const Compiler* c, const GVar* v) {
    return (v->storage == IN_VARYING && !(c->s->es3 && c->s->fragment)) ||
           (v->storage == IN_OUTPUT && c->s->es3);
}

/**
 * Check that a type may go through this door between the stages.
 * @param c (Compiler*)
 * @param v (const GVar*)
 * @param q (const Quals*)
 * @param line (i32)
 * @return (void)
 */
static void check_interface(Compiler* c, const GVar* v, const Quals* q, i32 line) {
    const GType t   = v->t;
    const char* bad = v->storage == IN_VARYING ? bad_varying(t, c->s->es3, q->flat) : NULL;
    if (v->storage == IN_ATTRIB &&
        (!type_plain(t) || t.base == GL_BASE_BOOL || (!c->s->es3 && t.base != GL_BASE_FLOAT)))
        bad = "this type cannot be an attribute";
    if (v->storage == IN_OUTPUT && (!numbers(t.base) || t.cols > 1))
        bad = "this type cannot be an output";
    if (type_has_sampler(t) && v->storage != IN_UNIFORM)
        bad = "samplers have to be uniforms or parameters";
    if ((q->flat || q->smooth || q->centroid) && v->storage != IN_VARYING)
        bad = "interpolation is only for what is passed on";
    if (q->invariant && !may_be_invariant(c, v))
        bad = "cannot be invariant";
    if (q->has_layout &&
        !(q->location >= 0 && (v->storage == IN_ATTRIB || v->storage == IN_OUTPUT)))
        bad = "this layout is not allowed here";
    if (bad)
        glsl_fail(c, line, v->name, "%s", bad);
}

/**
 * Tell whether an initializer can be written as a constant outside of all functions.
 * @param e (const Expr*)
 * @return (bool)
 */
static bool simple(const Expr* e) {
    if (e->value || e->kind == EX_LIT)
        return true;
    if (e->kind != EX_CTOR)
        return false;
    for (int i = 0; i < e->nargs; i++)
        if (!simple(e->args[i]))
            return false;
    return true;
}

/**
 * Tell whether an expression does not depend on when it is worked out: constants, and, as in all
 * browsers, uniforms and other global variables.
 * @param e (const Expr*)
 * @return (bool)
 */
static bool settled(const Expr* e) {
    if (e->constant || e->value)
        return true;
    if (e->kind == EX_VAR)
        return e->var->storage == IN_GLOBAL || e->var->storage == IN_UNIFORM;
    if (e->kind == EX_CALL || e->kind == EX_ASSIGN || (e->kind == EX_UNARY && e->op >= OP_PREINC) ||
        (e->kind == EX_BUILTIN && str_starts(str_c(e->builtin->name), S("texture"))))
        return false;
    const Expr* const parts[] = {e->a, e->b, e->c};
    for (size_t i = 0; i < ARRAY_LEN(parts); i++)
        if (parts[i] && !settled(parts[i]))
            return false;
    for (int i = 0; i < e->nargs; i++)
        if (!settled(e->args[i]))
            return false;
    return true;
}

/**
 * Read "= value" of a variable.
 * @param c (Compiler*)
 * @param v (GVar*)
 * @param line (i32)
 * @return (void)
 */
static void initializer(Compiler* c, GVar* v, i32 line) {
    if (v->storage != IN_CONST && v->storage != IN_LOCAL && v->storage != IN_GLOBAL)
        glsl_fail(c, line, v->name, "cannot initialize this kind of variable");
    Expr* e = glsl_assignment(c);
    if (v->t.len < 0 && e->t.len > 0)
        v->t.len = e->t.len;
    if (!type_eq(v->t, e->t))
        glsl_fail(c, line, v->name, "cannot convert from '" STR_FMT "' to '" STR_FMT "'",
                  STR_ARG(type_str(c, e->t)), STR_ARG(type_str(c, v->t)));
    if (!c->s->es3 && type_has_array(v->t))
        glsl_fail(c, line, v->name, "arrays cannot be initialized");
    if (v->storage == IN_GLOBAL && !c->s->es3 && !settled(e))
        glsl_fail(c, line, v->name, "global variable initializers must be constant expressions");
    if (!e->constant && (v->storage == IN_CONST || (v->storage == IN_GLOBAL && c->s->es3)))
        glsl_fail(c, line, v->name, "assigning non-constant to a constant or global variable");
    v->init = e;
    if (v->storage == IN_CONST) {
        v->value      = e->value;
        v->in_context = !c->fn && !simple(e);
    }
}

/**
 * Read one name of a declaration with what follows it.
 * @param c (Compiler*)
 * @param t (GType)
 * @param q (const Quals*)
 * @return (GVar*)
 */
static GVar* declarator(Compiler* c, GType t, const Quals* q) {
    const i32 line = tok(c)->line;
    GVar* v        = arena_new(c->mem, GVar);
    v->name        = tok_new_name(c);
    v->id          = ++c->s->next_id;
    v->t           = t;
    v->storage     = (u8)storage_of(c, q, line);
    v->flat        = q->flat;
    v->centroid    = q->centroid;
    v->invariant   = q->invariant || (c->s->all_invariant && !c->s->fragment &&
                                    (v->storage == IN_VARYING || v->storage == IN_OUTPUT));
    v->location    = q->location;
    v->readonly = v->storage == IN_UNIFORM || v->storage == IN_ATTRIB || v->storage == IN_CONST ||
                  (v->storage == IN_VARYING && c->s->fragment);
    v->in_context = !c->fn && v->storage != IN_CONST;
    array_suffix(c, &v->t, c->s->es3);
    if (v->t.base == GL_BASE_VOID)
        glsl_fail(c, line, v->name, "illegal use of type 'void'");
    if (v->storage == IN_ATTRIB || v->storage == IN_VARYING || v->storage == IN_OUTPUT || q->any ||
        type_has_sampler(v->t))
        check_interface(c, v, q, line);
    if (tok_take(c, "="))
        initializer(c, v, line);
    else if (v->storage == IN_CONST || v->t.len < 0)
        glsl_fail(c, line, v->name, "an initializer is missing");
    declare(c, v->name, v, NULL, line);
    if (!c->fn)
        vec_push(&c->s->globals, v);
    return v;
}

static GStmt* statement(Compiler* c, bool scoped);

/**
 * Make a statement.
 * @param c (Compiler*)
 * @param kind (StmtKind)
 * @return (GStmt*)
 */
static GStmt* stmt_new(Compiler* c, StmtKind kind) {
    GStmt* s = arena_new(c->mem, GStmt);
    s->kind  = (u8)kind;
    return s;
}

/**
 * Read the names of a declaration up to ';', as a statement.
 * @param c (Compiler*)
 * @param t (GType)
 * @param q (const Quals*)
 * @return (GStmt*)
 */
static GStmt* declarators(Compiler* c, GType t, const Quals* q) {
    GStmt* s        = stmt_new(c, SM_DECL);
    VEC(GVar*) vars = {0};
    if (tok_is(c, ","))
        c->at++;
    if (!tok_is(c, ";"))
        do {
            GVar* v     = declarator(c, t, q);
            GVar** more = arena_array(c->mem, GVar*, vars.n + 1);
            if (vars.n)
                memcpy(more, vars.p, vars.n * sizeof *more);
            more[vars.n++] = v;
            vars.p         = more;
        } while (tok_take(c, ",") && vars.n < 1000);
    tok_need(c, ";");
    s->vars  = vars.p;
    s->nvars = (int)vars.n;
    return s;
}

/**
 * Read a condition in parentheses; '(' was taken.
 * @param c (Compiler*)
 * @return (Expr*)
 */
static Expr* read_condition(Compiler* c) {
    const i32 line = tok(c)->line;
    Expr* e        = glsl_expression(c);
    if (!type_eq(e->t, TYPE(GL_BASE_BOOL, 1, 1)))
        glsl_fail(c, line, S("condition"), "boolean expression expected");
    return e;
}

/**
 * Read the body of a loop.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* loop_body(Compiler* c) {
    const int switches = c->switches;
    c->switches        = 0;
    c->loops++;
    GStmt* s = statement(c, true);
    c->loops--;
    c->switches = switches;
    return s;
}

/**
 * Tell whether a loop has one index that begins with a constant, is compared with one, and changes
 * by one.
 * @param f (const GStmt*)
 * @return (bool)
 */
static bool simple_loop(const GStmt* f) {
    if (!f->init || f->init->kind != SM_DECL || f->init->nvars != 1 || !f->e || !f->step ||
        f->e->kind != EX_BINARY || f->e->op < OP_LT || f->e->op > OP_NE)
        return false;
    const GVar* v    = f->init->vars[0];
    const Expr* step = f->step;
    if (!v->init || !v->init->value || !type_scalar(v->t) || v->t.base == GL_BASE_BOOL ||
        f->e->a->kind != EX_VAR || f->e->a->var != v || !f->e->b->value)
        return false;
    if (!step->a || step->a->kind != EX_VAR || step->a->var != v)
        return false;
    if (step->kind == EX_ASSIGN)
        return (step->op == OP_ADD || step->op == OP_SUB) && step->b->value;
    return step->kind == EX_UNARY && step->op >= OP_PREINC;
}

/**
 * Return how often a loop over a counter runs, or -1 when that cannot be told: the counter starts
 * at a constant, is compared with one and moves by one, as ES 1.00 wants it.
 * @param f (const GStmt*)
 * @return (i64)
 */
static i64 turns(const GStmt* f) {
    if (!simple_loop(f))
        return -1;
    const GVar* v    = f->init->vars[0];
    const Expr* step = f->step;
    const Expr* by   = step->kind == EX_ASSIGN ? step->b : NULL;
    const bool whole = v->t.base != GL_BASE_FLOAT;
    const f64 from   = whole ? v->init->value->i : (f64)v->init->value->f;
    const f64 to     = whole ? f->e->b->value->i : (f64)f->e->b->value->f;
    f64 move         = by ? (whole ? by->value->i : (f64)by->value->f) : 1;
    if (step->op == OP_SUB || step->op == OP_PREDEC || step->op == OP_POSTDEC)
        move = -move;
    const f64 n = move ? (to - from) / move : -1;
    if (f->e->op == OP_NE && (n < 0 || n != (f64)(i64)n))
        return INT32_MAX;
    return n >= 0 && n < INT32_MAX ? (i64)n + 1 : move ? 1 : INT32_MAX;
}

/**
 * Read a for loop; the word was taken.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* read_for(Compiler* c) {
    GStmt* f       = stmt_new(c, SM_FOR);
    const i32 line = tok(c)->line;
    tok_need(c, "(");
    push_scope(c, false);
    f->init               = statement(c, false);
    c->scope->of_function = true;
    if (f->init->kind != SM_DECL && f->init->kind != SM_EXPR)
        glsl_fail(c, line, S("for"), "bad loop");
    if (!tok_is(c, ";")) {
        if (tok_type(c) && c->toks.p[c->at + 1].kind == TK_WORD)
            glsl_fail(c, line, S("for"), "declarations in conditions are not supported");
        f->e = read_condition(c);
    }
    tok_need(c, ";");
    if (!tok_is(c, ")"))
        f->step = glsl_expression(c);
    tok_need(c, ")");
    GVar* v = f->init->kind == SM_DECL && f->init->nvars ? f->init->vars[0] : NULL;
    if (v)
        v->written = false;
    f->body       = loop_body(c);
    const i64 n   = turns(f);
    const bool ok = n >= 0 && !v->written;
    if (!c->s->es3 && !ok)
        glsl_fail(c, line, S("for"),
                  "loop index has to begin with a constant, be compared with one, change by one, "
                  "and not be changed in the loop");
    f->counted = !ok || c->loops > 1 || n > (str_eq(c->fn->name, S("main")) ? STATIC_TURNS : 64);
    pop_scope(c);
    return f;
}

/**
 * Read while or do; the word was taken.
 * @param c (Compiler*)
 * @param is_do (bool)
 * @return (GStmt*)
 */
static GStmt* read_while(Compiler* c, bool is_do) {
    GStmt* s   = stmt_new(c, is_do ? SM_DO : SM_WHILE);
    s->counted = true;
    if (!c->s->es3)
        glsl_fail(c, tok(c)->line, is_do ? S("do") : S("while"),
                  "this kind of loop is not allowed in WebGL 1");
    if (is_do) {
        s->body = loop_body(c);
        tok_need(c, "while");
        tok_need(c, "(");
        s->e = read_condition(c);
        tok_need(c, ")");
        tok_need(c, ";");
        return s;
    }
    tok_need(c, "(");
    s->e = read_condition(c);
    tok_need(c, ")");
    s->body = loop_body(c);
    return s;
}

/**
 * Read statements up to '}'; the scope is the caller's.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* block(Compiler* c) {
    GStmt* s     = stmt_new(c, SM_BLOCK);
    GStmt** last = &s->body;
    while (!tok_take(c, "}")) {
        *last = statement(c, false);
        last  = &(*last)->next;
    }
    return s;
}

/**
 * Read a switch; the word was taken.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* read_switch(Compiler* c) {
    GStmt* s       = stmt_new(c, SM_SWITCH);
    const i32 line = tok(c)->line;
    tok_need(c, "(");
    s->e = glsl_expression(c);
    if (!type_scalar(s->e->t) || (s->e->t.base != GL_BASE_INT && s->e->t.base != GL_BASE_UINT))
        glsl_fail(c, line, S("switch"), "integer expression required");
    tok_need(c, ")");
    tok_need(c, "{");
    push_scope(c, false);
    const int labels = c->labels;
    c->labels        = c->nesting + 1;
    c->switches++;
    s->body = block(c);
    c->switches--;
    c->labels = labels;
    pop_scope(c);
    const GStmt* last = NULL;
    int defaults      = 0;
    for (const GStmt* i = s->body->body; i; i = i->next) {
        if (!last && i->kind != SM_CASE && i->kind != SM_DEFAULT)
            glsl_fail(c, line, S("switch"), "statement before the first label");
        defaults += i->kind == SM_DEFAULT;
        if (i->kind == SM_CASE) {
            if (!type_eq(i->e->t, s->e->t))
                glsl_fail(c, line, S("case"), "label has another type than the switch");
            for (const GStmt* k = s->body->body; k != i; k = k->next)
                if (k->kind == SM_CASE && k->e->value->u == i->e->value->u)
                    glsl_fail(c, line, S("case"), "duplicate label");
        }
        last = i;
    }
    if (defaults > 1 || (last && (last->kind == SM_CASE || last->kind == SM_DEFAULT)))
        glsl_fail(c, line, S("switch"), "a label without a statement, or two defaults");
    return s;
}

/**
 * Read case X: or default:, or return NULL.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* read_label(Compiler* c) {
    const Tok* t   = tok(c);
    const bool def = c->s->es3 && tok_is(c, "default");
    if (!def && !(c->s->es3 && tok_is(c, "case")))
        return NULL;
    c->at++;
    GStmt* s = stmt_new(c, def ? SM_DEFAULT : SM_CASE);
    if (!c->switches || c->nesting != c->labels)
        glsl_fail(c, t->line, t->s, "label outside of a switch");
    if (!def) {
        s->e = glsl_expression(c);
        if (!s->e->value || !type_scalar(s->e->t) || s->e->t.base == GL_BASE_FLOAT ||
            s->e->t.base == GL_BASE_BOOL)
            glsl_fail(c, t->line, t->s, "label has to be a constant integer");
    }
    tok_need(c, ":");
    return s;
}

/**
 * Read return, break, continue or discard, or return NULL.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* read_jump(Compiler* c) {
    const Tok* t = tok(c);
    GStmt* s     = NULL;
    if (tok_take(c, "return")) {
        s = stmt_new(c, SM_RETURN);
        if (!tok_is(c, ";"))
            s->e = glsl_expression(c);
        if (!type_eq(s->e ? s->e->t : (GType){0}, c->fn->ret) ||
            (s->e && s->e->t.base == GL_BASE_VOID))
            glsl_fail(c, t->line, t->s, "function return is not matching type");
    } else if (tok_take(c, "break")) {
        s = stmt_new(c, SM_BREAK);
        if (!c->loops && !c->switches)
            glsl_fail(c, t->line, t->s, "break is only allowed in loops and switches");
    } else if (tok_take(c, "continue")) {
        s = stmt_new(c, SM_CONTINUE);
        if (!c->loops)
            glsl_fail(c, t->line, t->s, "continue is only allowed in loops");
    } else if (tok_take(c, "discard")) {
        s = stmt_new(c, SM_DISCARD);
        if (!c->s->fragment)
            glsl_fail(c, t->line, t->s, "discard is only allowed in fragment shaders");
    }
    if (s)
        tok_need(c, ";");
    return s;
}

/**
 * Tell whether a declaration begins here: a type that is no constructor.
 * @param c (const Compiler*)
 * @return (bool)
 */
static bool declaration_here(const Compiler* c) {
    const Tok* n = &c->toks.p[c->at + 1];
    return tok_type(c) && !(n->kind == TK_PUNCT && n->s.p[0] == '(' && !tok_is(c, "layout")) &&
           !(n->kind == TK_PUNCT && n->s.p[0] == '[' && c->s->es3 &&
             c->toks.p[c->at + 2].kind != TK_END && c->toks.p[c->at + 3].s.p[0] == ']' &&
             c->toks.p[c->at + 4].s.p[0] == '(') &&
           !(n->kind == TK_PUNCT && n->s.p[0] == '[' && c->toks.p[c->at + 2].s.p[0] == ']' &&
             c->toks.p[c->at + 3].s.p[0] == '(');
}

/**
 * Read an if; the word was taken.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* read_if(Compiler* c) {
    GStmt* s = stmt_new(c, SM_IF);
    tok_need(c, "(");
    s->e = read_condition(c);
    tok_need(c, ")");
    s->body = statement(c, true);
    if (tok_take(c, "else"))
        s->other = statement(c, true);
    return s;
}

/**
 * Read a statement that is no block.
 * @param c (Compiler*)
 * @return (GStmt*)
 */
static GStmt* simple_statement(Compiler* c) {
    GStmt* s;
    if (tok_take(c, "if"))
        return read_if(c);
    if (tok_take(c, "for"))
        return read_for(c);
    if (tok_take(c, "while"))
        return read_while(c, false);
    if (tok_take(c, "do"))
        return read_while(c, true);
    if (c->s->es3 && tok_take(c, "switch"))
        return read_switch(c);
    if ((s = read_jump(c)) || (s = read_label(c)))
        return s;
    if (tok_take(c, "precision")) {
        default_precision(c);
        return stmt_new(c, SM_BLOCK);
    }
    if (declaration_here(c)) {
        const Quals q = qualifiers(c);
        GType t       = read_type(c, q.precision);
        if (c->s->es3)
            array_suffix(c, &t, true);
        return declarators(c, t, &q);
    }
    s = stmt_new(c, SM_EXPR);
    if (!tok_is(c, ";"))
        s->e = glsl_expression(c);
    tok_need(c, ";");
    return s;
}

/**
 * Read a statement; scoped: names in it end with it.
 * @param c (Compiler*)
 * @param scoped (bool)
 * @return (GStmt*)
 */
static GStmt* statement(Compiler* c, bool scoped) {
    if (++c->nesting > DEPTH_MAX)
        glsl_fail(c, tok(c)->line, tok(c)->s, "statements are nested too deeply");
    const bool braces           = tok_take(c, "{");
    const Precisions precisions = c->precision;
    if (braces || scoped)
        push_scope(c, false);
    GStmt* s = braces ? block(c) : simple_statement(c);
    if (braces || scoped)
        pop_scope(c);
    if (braces)
        c->precision = precisions;
    c->nesting--;
    return s;
}

/**
 * Read a parameter after its qualifiers.
 * @param c (Compiler*)
 * @param q (const Quals*)
 * @param line (i32)
 * @return (GVar*)
 */
static GVar* parameter(Compiler* c, const Quals* q, i32 line) {
    GVar* v        = arena_new(c->mem, GVar);
    const bool out = str_eq(q->storage, S("out")), both = str_eq(q->storage, S("inout"));
    v->t = read_type(c, q->precision);
    if (c->s->es3)
        array_suffix(c, &v->t, false);
    v->storage  = IN_PARAM;
    v->pass     = out ? PASS_OUT : both ? PASS_INOUT : PASS_IN;
    v->readonly = q->constant || type_has_sampler(v->t);
    v->id       = ++c->s->next_id;
    v->location = -1;
    if (tok(c)->kind == TK_WORD)
        v->name = tok_new_name(c);
    array_suffix(c, &v->t, false);
    if (v->t.base == GL_BASE_VOID || (q->constant && (out || both)) ||
        (q->storage.n && !out && !both && !str_eq(q->storage, S("in"))) || q->invariant ||
        q->flat || q->has_layout || (type_has_sampler(v->t) && (out || both)))
        glsl_fail(c, line, v->name, "bad parameter");
    return v;
}

/**
 * Read the parameters of a function; '(' was taken.
 * @param c (Compiler*)
 * @param f (GFunc*)
 * @return (void)
 */
static void parameters(Compiler* c, GFunc* f) {
    GVar* all[256];
    if (tok_is(c, "void") && c->toks.p[c->at + 1].s.p[0] == ')')
        c->at++;
    while (!tok_take(c, ")")) {
        const i32 line = tok(c)->line;
        if (f->nparams)
            tok_need(c, ",");
        if (f->nparams >= (int)ARRAY_LEN(all))
            glsl_fail(c, line, f->name, "too many parameters");
        const Quals q = qualifiers(c);
        if (tok_is(c, "struct"))
            glsl_fail(c, line, S("struct"), "a struct cannot be defined here");
        all[f->nparams++] = parameter(c, &q, line);
    }
    f->params = arena_array(c->mem, GVar*, f->nparams + 1);
    memcpy(f->params, all, (size_t)f->nparams * sizeof *all);
}

/**
 * Return the earlier declaration of a function with the same parameters, or NULL.
 * @param c (Compiler*)
 * @param f (const GFunc*)
 * @param line (i32)
 * @return (GFunc*)
 */
static GFunc* declared(Compiler* c, const GFunc* f, i32 line) {
    for (size_t i = 0; i < c->s->funcs.n; i++) {
        GFunc* o  = c->s->funcs.p[i];
        bool same = str_eq(o->name, f->name) && o->nparams == f->nparams;
        for (int k = 0; same && k < f->nparams; k++)
            same = type_eq(o->params[k]->t, f->params[k]->t);
        if (!same)
            continue;
        for (int k = 0; k < f->nparams; k++)
            same &= o->params[k]->pass == f->params[k]->pass;
        if (!same || !type_eq(o->ret, f->ret))
            glsl_fail(c, line, f->name, "declared before with another result or other qualifiers");
        return o;
    }
    return NULL;
}

/**
 * Read a function, from '(' on.
 * @param c (Compiler*)
 * @param ret (GType)
 * @param name (Str)
 * @param line (i32)
 * @return (void)
 */
static void function(Compiler* c, GType ret, Str name, i32 line) {
    GFunc* f = arena_new(c->mem, GFunc);
    f->name  = name;
    f->ret   = ret;
    f->id    = ++c->s->next_id;
    parameters(c, f);
    if (map_has(&c->scope->names, name) || (c->s->es3 && builtin_exists(c, name)))
        glsl_fail(c, line, name, "redefinition");
    if (str_eq(name, S("main")) && (f->nparams || ret.base != GL_BASE_VOID))
        glsl_fail(c, line, name, "main() has neither parameters nor a result");
    if (type_has_sampler(ret) || (!c->s->es3 && type_has_array(ret)))
        glsl_fail(c, line, name, "a function cannot return this type");
    GFunc* old       = declared(c, f, line);
    const bool proto = tok_is(c, ";");
    if (old && (proto ? old->proto || (c->s->es3 && old->defined) : old->defined))
        glsl_fail(c, line, name, "function already has a body or prototype");
    if (old) {
        old->params = f->params;
        f           = old;
    } else {
        vec_push(&c->s->funcs, f);
    }
    f->proto |= proto;
    if (tok_take(c, ";"))
        return;
    f->defined = true;
    tok_need(c, "{");
    push_scope(c, true);
    for (int i = 0; i < f->nparams; i++)
        if (f->params[i]->name.n)
            declare(c, f->params[i]->name, f->params[i], NULL, line);
    c->fn = f;
    push_scope(c, false);
    const Precisions precisions = c->precision;
    f->body                     = block(c);
    c->precision                = precisions;
    pop_scope(c);
    c->fn = NULL;
    pop_scope(c);
}

/**
 * Read a uniform block, from its name on.
 * @param c (Compiler*)
 * @param q (const Quals*)
 * @return (void)
 */
static void uniform_block(Compiler* c, const Quals* q) {
    const i32 line = tok(c)->line;
    GBlock* b      = arena_new(c->mem, GBlock);
    GStruct* st    = arena_new(c->mem, GStruct);
    b->name        = tok_new_name(c);
    st->name       = b->name;
    st->id         = ++c->s->next_id;
    st->block      = true;
    b->st          = st;
    if (!str_eq(q->storage, S("uniform")) || q->location >= 0 || q->invariant || q->flat)
        glsl_fail(c, line, b->name, "bad qualifiers of a block");
    fields(c, st, true, q->row_major);
    for (size_t i = 0; i < c->s->blocks.n; i++)
        if (str_eq(c->s->blocks.p[i]->name, b->name))
            glsl_fail(c, line, b->name, "redefinition");
    declare(c, b->name, NULL, NULL, line);
    if (tok_is(c, ";")) {
        for (int i = 0; i < st->n; i++) {
            GVar* v = arena_new(c->mem, GVar);
            *v      = (GVar){.name       = st->f[i].name,
                             .id         = ++c->s->next_id,
                             .t          = st->f[i].t,
                             .storage    = IN_UNIFORM,
                             .readonly   = true,
                             .in_context = true,
                             .location   = -1,
                             .block      = b,
                             .field      = i};
            declare(c, v->name, v, NULL, line);
        }
    } else {
        GVar* v = arena_new(c->mem, GVar);
        *v      = (GVar){.name       = tok_new_name(c),
                         .id         = ++c->s->next_id,
                         .t          = {.base = GL_BASE_STRUCT, .st = st},
                         .storage    = IN_UNIFORM,
                         .readonly   = true,
                         .in_context = true,
                         .location   = -1,
                         .block      = b,
                         .field      = -1};
        array_suffix(c, &v->t, false);
        b->len      = v->t.len;
        b->instance = v->name;
        declare(c, v->name, v, NULL, line);
    }
    tok_need(c, ";");
    vec_push(&c->s->blocks, b);
}

/**
 * Read "invariant a, b;": the word was taken.
 * @param c (Compiler*)
 * @return (void)
 */
static void invariance(Compiler* c) {
    do {
        const Tok* t = tok(c);
        GVar* v      = scope_var(c, t->s);
        if (!v ||
            !(v->storage == IN_VARYING || v->storage == IN_BUILTIN ||
              (v->storage == IN_OUTPUT && c->s->es3)) ||
            (c->s->fragment && c->s->es3 && v->storage == IN_VARYING) ||
            str_eq(t->s, S("gl_FrontFacing")))
            glsl_fail(c, t->line, t->s, "cannot be invariant");
        v->invariant = true;
        c->at++;
    } while (tok_take(c, ","));
    tok_need(c, ";");
}

/**
 * Tell whether the token after this one is a certain sign.
 * @param c (const Compiler*)
 * @param sign (char)
 * @return (bool)
 */
static bool next_is(const Compiler* c, char sign) {
    const Tok* n = &c->toks.p[c->at + 1];
    return n->kind == TK_PUNCT && n->s.p[0] == sign;
}

/**
 * Read a declaration outside of functions.
 * @param c (Compiler*)
 * @return (void)
 */
static void global(Compiler* c) {
    const i32 line = tok(c)->line;
    if (tok_take(c, ";")) {
        if (c->s->es3)
            return;
        glsl_fail(c, line, S(";"), "syntax error");
    }
    if (tok_take(c, "precision")) {
        default_precision(c);
        return;
    }
    if (tok_is(c, "invariant") && scope_var(c, c->toks.p[c->at + 1].s)) {
        c->at++;
        invariance(c);
        return;
    }
    const Quals q = qualifiers(c);
    if (c->s->es3 && q.has_layout && str_eq(q.storage, S("uniform")) && tok_take(c, ";"))
        return;
    if (c->s->es3 && tok(c)->kind == TK_WORD && next_is(c, '{') && !tok_is(c, "struct")) {
        uniform_block(c, &q);
        return;
    }
    const Tok* t = tok(c);
    GType type   = read_type(c, q.precision);
    if (c->s->es3)
        array_suffix(c, &type, true);
    if (tok(c)->kind == TK_WORD && next_is(c, '(')) {
        const Str name = tok_new_name(c);
        if (q.constant || q.storage.n || q.invariant || q.flat || q.has_layout)
            glsl_fail(c, t->line, name, "a function has no qualifiers");
        c->at++;
        function(c, type, name, t->line);
        return;
    }
    if (q.storage.n && type.base == GL_BASE_STRUCT && str_eq(q.storage, S("attribute")))
        glsl_fail(c, t->line, t->s, "this type cannot be an attribute");
    declarators(c, type, &q);
}

/**
 * Fail for a function that calls itself, however indirectly. mark: 1 on the way, 2 done.
 * @param c (Compiler*)
 * @param f (GFunc*)
 * @param depth (int)
 * @return (void)
 */
static void check_recursion(Compiler* c, GFunc* f, int depth) {
    if (f->mark == 1 || depth > DEPTH_MAX)
        glsl_fail(c, 0, f->name, "recursive function call");
    if (f->mark == 2)
        return;
    if (!f->defined)
        glsl_fail(c, 0, f->name, "function without a body is called");
    f->mark = 1;
    for (size_t i = 0; i < f->calls.n; i++)
        check_recursion(c, f->calls.p[i], depth + 1);
    f->mark = 2;
}

/**
 * Return how many calls main() comes to when all of them are written out, as compilers of
 * graphics chips do.
 * @param f (const GFunc*)
 * @return (f64)
 */
static f64 written_out(const GFunc* f) {
    f64 n = 1;
    for (size_t i = 0; i < f->calls.n && n < 1e6; i++)
        n += written_out(f->calls.p[i]);
    return n;
}

/**
 * Check what can only be seen at the end.
 * @param c (Compiler*)
 * @return (void)
 */
static void finish(Compiler* c) {
    GFunc* start = NULL;
    for (size_t i = 0; i < c->s->funcs.n; i++)
        if (str_eq(c->s->funcs.p[i]->name, S("main")) && c->s->funcs.p[i]->defined)
            start = c->s->funcs.p[i];
    if (!start)
        glsl_fail(c, 0, S(""), "Missing main()");
    if (c->s->es3 && c->s->fragment && c->s->all_invariant)
        glsl_fail(c, 0, S("invariant(all)"), "only allowed in vertex shaders");
    for (size_t i = 0; i < c->s->funcs.n; i++)
        if (c->s->funcs.p[i]->defined)
            check_recursion(c, c->s->funcs.p[i], 0);
    if (written_out(start) >= 1e5)
        glsl_fail(c, 0, S("main"), "the shader is too complex");
    const GVar* color = scope_var(c, S("gl_FragColor"));
    const GVar* data  = scope_var(c, S("gl_FragData"));
    if (color && data && color->written && data->written)
        glsl_fail(c, 0, S("gl_FragData"), "cannot use both gl_FragData and gl_FragColor");
    c->s->broadcast = color && color->written && (c->on_extensions & EXT_DRAW_BUFFERS);
}

/**
 * Read the whole shader.
 * @param c (Compiler*)
 * @return (void)
 */
void glsl_parse(Compiler* c) {
    push_scope(c, false);
    c->precision = (Precisions){.real    = c->s->fragment ? PREC_NONE : PREC_HIGH,
                                .whole   = c->s->fragment ? PREC_MEDIUM : PREC_HIGH,
                                .sampler = {[GLSL_2D] = PREC_LOW, [GLSL_CUBE] = PREC_LOW}};
    while (tok(c)->kind != TK_END)
        global(c);
    finish(c);
}

/**
 * Free what a compilation holds outside of its arena.
 * @param c (Compiler*)
 * @return (void)
 */
static void drop(Compiler* c) {
    while (c->scope)
        pop_scope(c);
    map_free(&c->macros);
}

/**
 * Read and check a shader.
 * @param source (Str)
 * @param fragment (bool)
 * @param caps (const GlslCaps*)
 * @param log (Buf*)
 * @return (GlslShader*)
 */
GlslShader* glsl_compile(Str source, bool fragment, const GlslCaps* caps, Buf* log) {
    GlslShader* s = xcalloc(1, sizeof *s);
    s->fragment   = fragment;
    s->caps       = *caps;
    s->source     = arena_str(&s->mem, source);
    Compiler* c   = arena_new(&s->mem, Compiler);
    c->s          = s;
    c->mem        = &s->mem;
    c->log        = log;
    if (!setjmp(c->out)) {
        glsl_preprocess(c, arena_str(&s->mem, source));
        builtin_vars(c);
        glsl_parse(c);
        s->ok = true;
    }
    drop(c);
    return s;
}

/**
 * Tell whether a shader was right.
 * @param s (const GlslShader*)
 * @return (bool)
 */
bool glsl_ok(const GlslShader* s) { return s->ok; }

/**
 * Free a shader; NULL is fine.
 * @param s (GlslShader*)
 * @return (void)
 */
void glsl_free(GlslShader* s) {
    if (!s)
        return;
    for (size_t i = 0; i < s->funcs.n; i++)
        vec_free(&s->funcs.p[i]->calls);
    vec_free(&s->globals);
    vec_free(&s->funcs);
    vec_free(&s->blocks);
    vec_free(&s->structs);
    arena_free(&s->mem);
    free(s);
}
