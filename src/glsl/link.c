#include "internal.h"
#include <stdarg.h>
#include <stdio.h>

typedef struct Linker {
    const GlslShader* s[2];
    const GlslLinkIn* in;
    GlslProgram* p;
    Buf* log;
    bool bad;
    Emit emit[2];
} Linker;

/**
 * Note that the program cannot be linked, and why.
 * @param l (Linker*)
 * @param fmt (const char*)
 * @return (void)
 */
PRINTF_LIKE(2, 3) static void refuse(Linker* l, const char* fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (!l->bad)
        buf_printf(l->log, "ERROR: %s\n", text);
    l->bad = true;
}

/**
 * Say where a value of a type goes in std140 when the bytes before at are taken.
 * @param t (GType)
 * @param row_major (bool)
 * @param at (i32)
 * @return (Layout)
 */
Layout layout_of(GType t, bool row_major, i32 at) {
    static const u8 aligns[] = {0, 4, 8, 16, 16};
    Layout l                 = {0};
    i32 align                = 16;
    if (t.base == GL_BASE_SAMPLER)
        return (Layout){.offset = at};
    if (t.base == GL_BASE_STRUCT) {
        i32 end = 0;
        for (int i = 0; i < t.st->n; i++) {
            const Layout f = layout_of(t.st->f[i].t, t.st->f[i].row_major || row_major, end);
            end            = MIN(f.offset + f.size, 1 << 26);
        }
        l.size = (end + 15) & ~15;
    } else if (t.cols > 1) {
        l.matrix_stride = 16;
        l.size          = 16 * (row_major ? t.rows : t.cols);
    } else {
        l.size = 4 * t.rows;
        align  = t.len ? 16 : aligns[t.rows];
    }
    if (t.len) {
        l.array_stride = (l.size + 15) & ~15;
        l.size         = (i32)MIN((i64)l.array_stride * t.len, 1 << 26);
    }
    l.offset = (at + align - 1) & ~(align - 1);
    return l;
}

typedef struct Walk {
    Linker* l;
    int stage;
    i32 block;
    i32 sampler;
    bool in_block;
} Walk;

/**
 * Add a leaf to the list, or to the one of the same name from the other stage.
 * @param w (Walk*)
 * @param name (Str)
 * @param t (GType)
 * @param row_major (bool)
 * @param offset (i32)
 * @return (void)
 */
static void add_leaf(Walk* w, Str name, GType t, bool row_major, i32 offset) {
    GlslProgram* p = w->l->p;
    const Layout a = layout_of(t, row_major, offset);
    if (t.len)
        name = arena_printf(&p->mem, STR_FMT "[0]", STR_ARG(name));
    GlslUniform u = {.name          = name,
                     .type          = type_enum(t),
                     .base          = t.base,
                     .rows          = t.rows,
                     .cols          = t.cols,
                     .array         = t.len != 0,
                     .row_major     = row_major && t.cols > 1,
                     .size          = MAX(t.len, 1),
                     .at            = {-1, -1},
                     .block         = w->block,
                     .offset        = w->in_block ? a.offset : -1,
                     .array_stride  = !w->in_block ? -1 : a.array_stride,
                     .matrix_stride = !w->in_block ? -1 : a.matrix_stride};
    if (t.base == GL_BASE_SAMPLER) {
        u.at[w->stage] = w->sampler;
        for (int i = 0; i < u.size; i++)
            if (w->sampler + i < GLSL_SAMPLERS)
                p->samplers[w->stage][w->sampler + i] = t.smp;
        w->sampler += u.size;
    } else if (!w->in_block) {
        u.at[w->stage] = a.offset;
    }
    for (size_t i = 0; i < p->uniforms.n; i++) {
        GlslUniform* o = &p->uniforms.p[i];
        if (!str_eq(o->name, name) || o->block != u.block)
            continue;
        if (o->type != u.type || o->size != u.size)
            refuse(w->l, "uniform '" STR_FMT "' differs between the two shaders", STR_ARG(name));
        o->at[w->stage] = u.at[w->stage];
        return;
    }
    vec_push(&p->uniforms, u);
}

/**
 * Walk through a uniform; false: too many leaves.
 * @param w (Walk*)
 * @param name (Str)
 * @param t (GType)
 * @param row_major (bool)
 * @param offset (i32)
 * @return (bool)
 */
static bool walk(Walk* w, Str name, GType t, bool row_major, i32 offset) {
    Arena* mem = &w->l->p->mem;
    if (w->l->p->uniforms.n > 20000 || w->sampler > GLSL_SAMPLERS)
        return false;
    if (t.base != GL_BASE_STRUCT) {
        add_leaf(w, name, t, row_major, offset);
        return true;
    }
    const Layout l = layout_of(t, row_major, offset);
    for (int k = 0; k < MAX(t.len, 1); k++) {
        i32 at         = 0;
        const Str base = t.len ? arena_printf(mem, STR_FMT "[%d]", STR_ARG(name), k) : name;
        for (int i = 0; i < t.st->n; i++) {
            const GField* f = &t.st->f[i];
            const bool rows = f->row_major || row_major;
            const Layout in = layout_of(f->t, rows, at);
            if (!walk(w, arena_printf(mem, STR_FMT "." STR_FMT, STR_ARG(base), STR_ARG(f->name)),
                      f->t, rows, l.offset + k * l.array_stride + in.offset))
                return false;
            at = in.offset + in.size;
        }
    }
    return true;
}

/**
 * Lay out the uniforms outside of blocks of one stage.
 * @param l (Linker*)
 * @param stage (int)
 * @return (void)
 */
static void link_uniforms(Linker* l, int stage) {
    const GlslShader* s = l->s[stage];
    Emit* e             = &l->emit[stage];
    Walk w              = {.l = l, .stage = stage, .block = -1};
    i32 at              = 16;
    for (size_t i = 0; i < s->globals.n; i++) {
        const GVar* v  = s->globals.p[i];
        const bool on  = v->storage == IN_UNIFORM && v->used;
        const Layout u = on ? layout_of(v->t, false, at) : (Layout){0};
        vec_push(&e->uniform_at, on ? u.offset : -1);
        vec_push(&e->sampler_at, w.sampler);
        if (!on)
            continue;
        if (!walk(&w, v->name, v->t, false, u.offset))
            refuse(l, "too many samplers or uniforms");
        at = MIN(u.offset + u.size, 1 << 27);
    }
    if (w.sampler > GLSL_SAMPLERS)
        refuse(l, "too many samplers");
    if (at - 16 > 16 * (stage ? GLSL_FRAGMENT_VECTORS : GLSL_VERTEX_VECTORS))
        refuse(l, "too many uniforms");
    l->p->uniform_bytes[stage] = (at + 15) & ~15;
    l->p->nsamplers[stage]     = MIN(w.sampler, GLSL_SAMPLERS);
}

/**
 * Tell whether two shaders declare a struct the same way.
 * @param a (const GStruct*)
 * @param b (const GStruct*)
 * @param exact (bool) with the same precisions
 * @return (bool)
 */
static bool same_struct(const GStruct* a, const GStruct* b, bool exact) {
    if (a->n != b->n || !str_eq(a->name, b->name))
        return false;
    for (int i = 0; i < a->n; i++) {
        const GField *x = &a->f[i], *y = &b->f[i];
        GType s = x->t, t = y->t;
        if (s.base != t.base || !str_eq(x->name, y->name) || x->row_major != y->row_major ||
            (exact && s.precision != t.precision))
            return false;
        if (s.base == GL_BASE_STRUCT && (s.len != t.len || !same_struct(s.st, t.st, exact)))
            return false;
        if (s.base != GL_BASE_STRUCT && !type_eq(s, t))
            return false;
    }
    return true;
}

/**
 * Tell whether two types from two shaders are the same.
 * @param a (GType)
 * @param b (GType)
 * @param exact (bool) with the same precision
 * @return (bool)
 */
static bool same_type(GType a, GType b, bool exact) {
    return a.base == GL_BASE_STRUCT
               ? b.base == GL_BASE_STRUCT && a.len == b.len && same_struct(a.st, b.st, exact)
               : type_eq(a, b) && (!exact || a.precision == b.precision);
}

/**
 * Give the uniform blocks of one stage their places.
 * @param l (Linker*)
 * @param stage (int)
 * @return (void)
 */
static void link_blocks(Linker* l, int stage) {
    int slot = 0;
    for (size_t i = 0; i < l->s[stage]->blocks.n; i++) {
        const GBlock* b = l->s[stage]->blocks.p[i];
        const GType t   = {.base = GL_BASE_STRUCT, .st = b->st};
        for (int k = 0; k < MAX(b->len, 1); k++) {
            const Str name =
                b->len ? arena_printf(&l->p->mem, STR_FMT "[%d]", STR_ARG(b->name), k) : b->name;
            size_t at = 0;
            while (at < l->p->blocks.n && !str_eq(l->p->blocks.p[at].name, name))
                at++;
            const bool known = at < l->p->blocks.n;
            if (!known)
                vec_push(&l->p->blocks, (GlslBlock){.name = name,
                                                    .size = layout_of(t, false, 0).size,
                                                    .slot = {-1, -1}});
            l->p->blocks.p[at].slot[stage] = slot++;
            if (slot > GLSL_BLOCKS || l->p->blocks.p[at].size > GLSL_BLOCK_BYTES) {
                refuse(l, "too many or too large uniform blocks");
                return;
            }
            if (known || k)
                continue;
            Walk w         = {.l = l, .stage = stage, .block = (i32)at, .in_block = true};
            const Str base = b->instance.n ? b->name : S("");
            i32 end        = 0;
            for (int f = 0; f < b->st->n; f++) {
                const GField* g = &b->st->f[f];
                const Layout in = layout_of(g->t, g->row_major, end);
                const Str full  = base.n ? arena_printf(&l->p->mem, STR_FMT "." STR_FMT,
                                                        STR_ARG(base), STR_ARG(g->name))
                                         : g->name;
                if (!walk(&w, full, g->t, g->row_major, in.offset))
                    refuse(l, "too many uniforms");
                end = in.offset + in.size;
            }
        }
    }
}

/**
 * Check that what both shaders declare is the same.
 * @param l (Linker*)
 * @return (void)
 */
static void check_same(Linker* l) {
    for (size_t i = 0; i < l->s[0]->blocks.n; i++)
        for (size_t k = 0; k < l->s[1]->blocks.n; k++) {
            const GBlock *a = l->s[0]->blocks.p[i], *b = l->s[1]->blocks.p[k];
            if (str_eq(a->name, b->name) && (a->len != b->len || !same_struct(a->st, b->st, true) ||
                                             !a->instance.n != !b->instance.n))
                refuse(l, "block '" STR_FMT "' differs between the two shaders", STR_ARG(a->name));
        }
    for (size_t i = 0; i < l->s[0]->globals.n; i++)
        for (size_t k = 0; k < l->s[1]->globals.n; k++) {
            const GVar *a = l->s[0]->globals.p[i], *b = l->s[1]->globals.p[k];
            if (a->storage == IN_UNIFORM && b->storage == IN_UNIFORM && str_eq(a->name, b->name) &&
                !same_type(a->t, b->t, a->used && b->used))
                refuse(l, "uniform '" STR_FMT "' differs between the two shaders",
                       STR_ARG(a->name));
        }
}

/**
 * Mark the places of an attribute as taken; false when they are not free, or not there.
 * @param taken (u32*)
 * @param at (i32)
 * @param n (int)
 * @return (bool)
 */
static bool take_places(u32* taken, i32 at, int n) {
    if (at < 0 || at > GLSL_ATTRIBS - n)
        return false;
    const u32 mask = ((1u << n) - 1) << (u32)at;
    if (*taken & mask)
        return false;
    *taken |= mask;
    return true;
}

/**
 * Return the place that the shader or script asked for, or -1.
 * @param l (const Linker*)
 * @param v (const GVar*)
 * @return (i32)
 */
static i32 wanted_place(const Linker* l, const GVar* v) {
    for (size_t k = 0; v->location < 0 && k < l->in->nattribs; k++)
        if (str_eq(l->in->attribs[k].name, v->name))
            return (i32)l->in->attribs[k].index;
    return v->location;
}

/**
 * Give the attributes that are used their places.
 * @param l (Linker*)
 * @return (void)
 */
static void link_attribs(Linker* l) {
    u32 taken           = 0;
    const GlslShader* s = l->s[0];
    u32 bound           = 0;
    for (size_t i = 0; i < s->globals.n && s->es3; i++) {
        const GVar* v = s->globals.p[i];
        const i32 at  = v->storage == IN_ATTRIB ? wanted_place(l, v) : -1;
        if (at >= 0 && at + v->t.cols <= GLSL_ATTRIBS && !take_places(&bound, at, v->t.cols))
            refuse(l, "attribute '" STR_FMT "' overlaps another", STR_ARG(v->name));
    }
    for (int round = 0; round < 2; round++)
        for (size_t i = 0; i < s->globals.n; i++) {
            const GVar* v = s->globals.p[i];
            if (v->storage != IN_ATTRIB || !v->used)
                continue;
            i32 at = wanted_place(l, v);
            if ((at < 0) != (round == 1))
                continue;
            if (at < 0)
                while (++at < GLSL_ATTRIBS && !take_places(&taken, at, v->t.cols))
                    ;
            else if (!take_places(&taken, at, v->t.cols))
                refuse(l, "attribute '" STR_FMT "' overlaps another", STR_ARG(v->name));
            if (at >= GLSL_ATTRIBS) {
                refuse(l, "too many attributes");
                return;
            }
            vec_push(&l->p->attribs, (GlslAttrib){.name     = v->name,
                                                  .type     = type_enum(v->t),
                                                  .size     = 1,
                                                  .location = at,
                                                  .base     = v->t.base,
                                                  .rows     = v->t.rows,
                                                  .cols     = v->t.cols});
        }
}

/**
 * Return the variable of the other shader that has the same name, or NULL.
 * @param s (const GlslShader*)
 * @param name (Str)
 * @return (const GVar*)
 */
static const GVar* varying_of(const GlslShader* s, Str name) {
    for (size_t i = 0; i < s->globals.n; i++)
        if (s->globals.p[i]->storage == IN_VARYING && str_eq(s->globals.p[i]->name, name))
            return s->globals.p[i];
    return NULL;
}

/**
 * Count the vectors by their number of components.
 * @param t (GType)
 * @param rows (int[5])
 * @return (void)
 */
static void count_rows(GType t, int rows[5]) {
    for (int i = 0; t.base == GL_BASE_STRUCT && i < t.st->n; i++)
        count_rows(t.st->f[i].t, rows);
    const int n = MAX(t.len, 1) * t.cols;
    if (t.base != GL_BASE_STRUCT)
        rows[n > GLSL_VARYING_VECTORS || (t.rows == 2 && t.cols == 2) ? 4 : t.rows] += n;
}

/**
 * Tell whether a built-in variable was made invariant.
 * @param s (const GlslShader*)
 * @param name (const char*)
 * @return (bool)
 */
static bool fixed(const GlslShader* s, const char* name) {
    for (int i = 0; i < s->nbuiltin_vars; i++)
        if (str_eq(s->builtin_vars[i].name, str_c(name)))
            return s->builtin_vars[i].invariant || (s->all_invariant && !s->fragment);
    return false;
}

/**
 * Check what the vertex stage passes on against what the fragment stage takes.
 * @param l (Linker*)
 * @return (void)
 */
static void link_varyings(Linker* l) {
    int rows[5] = {0};
    for (size_t i = 0; i < l->s[1]->globals.n; i++) {
        const GVar* f = l->s[1]->globals.p[i];
        const GVar* v = f->storage == IN_VARYING ? varying_of(l->s[0], f->name) : NULL;
        if (f->storage != IN_VARYING)
            continue;
        if (!v && f->used)
            refuse(l, "varying '" STR_FMT "' is not declared in the vertex shader",
                   STR_ARG(f->name));
        if (v && (!same_type(v->t, f->t, false) || (l->s[0]->es3 && v->flat != f->flat)))
            refuse(l, "varying '" STR_FMT "' differs between the two shaders", STR_ARG(f->name));
        if (v && !l->s[0]->es3 && v->invariant != f->invariant)
            refuse(l, "invariance of '" STR_FMT "' differs", STR_ARG(f->name));
        if (f->used)
            count_rows(f->t, rows);
    }
    static const char* const pairs[][2] = {{"gl_Position", "gl_FragCoord"},
                                           {"gl_PointSize", "gl_PointCoord"}};
    for (size_t i = 0; i < ARRAY_LEN(pairs) && !l->s[0]->es3; i++)
        if (fixed(l->s[1], pairs[i][1]) && !fixed(l->s[0], pairs[i][0]))
            refuse(l, "'%s' is invariant and '%s' is not", pairs[i][1], pairs[i][0]);
    const int ones = MAX(rows[1] - rows[3], 0), twos = rows[2] + (ones + 1) / 2;
    if (rows[4] + rows[3] + (twos + 1) / 2 > GLSL_VARYING_VECTORS)
        refuse(l, "too many varyings");
}

/**
 * Give the outputs of the fragment stage their places.
 * @param l (Linker*)
 * @return (void)
 */
static void link_outputs(Linker* l) {
    const GlslShader* s = l->s[1];
    int found = 0, placed = 0;
    for (size_t i = 0; i < s->globals.n; i++) {
        const GVar* v = s->globals.p[i];
        if (v->storage != IN_OUTPUT)
            continue;
        found++;
        placed += v->location >= 0;
        const i32 at = MAX(v->location, 0), n = MAX(v->t.len, 1);
        for (i32 k = at; k < at + n; k++) {
            if (k >= GLSL_OUTPUTS || l->p->out_base[k]) {
                refuse(l, "output '" STR_FMT "' has a place that is taken or not there",
                       STR_ARG(v->name));
                return;
            }
            l->p->out_base[k] = v->t.base;
            vec_push(&l->p->outputs, (GlslBind){.name  = arena_printf(&l->p->mem, STR_FMT "[%d]",
                                                                      STR_ARG(v->name), k - at),
                                                .index = (u32)k});
        }
        vec_push(&l->p->outputs, (GlslBind){.name = v->name, .index = (u32)at});
    }
    if (found > 1 && placed < found)
        refuse(l, "outputs need a location when there are several");
    for (int i = 0; i < s->nbuiltin_vars; i++) {
        const GVar* v = &s->builtin_vars[i];
        if (!v->written)
            continue;
        if (str_eq(v->name, S("gl_FragColor")))
            for (int k = 0; k < (s->broadcast ? GLSL_OUTPUTS : 1); k++)
                l->p->out_base[k] = GL_BASE_FLOAT;
        if (str_eq(v->name, S("gl_FragData")))
            for (int k = 0; k < v->t.len; k++)
                l->p->out_base[k] = GL_BASE_FLOAT;
    }
}

typedef void (*Vector)(Linker* l, Buf* b, const GVar* v, Str path, GType t, int* n);

/**
 * Go through a varying, vector by vector. path: how it is written from the variable on.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param v (const GVar*)
 * @param path (Str)
 * @param t (GType)
 * @param n (int*)
 * @param f (Vector)
 * @return (void)
 */
static void vectors(Linker* l, Buf* b, const GVar* v, Str path, GType t, int* n, Vector f) {
    Arena* mem = &l->p->mem;
    if (t.len) {
        for (int i = 0; i < t.len; i++)
            vectors(l, b, v, arena_printf(mem, STR_FMT ".v[%d]", STR_ARG(path), i), type_element(t),
                    n, f);
    } else if (t.base == GL_BASE_STRUCT) {
        for (int i = 0; i < t.st->n; i++)
            vectors(
                l, b, v,
                arena_printf(mem, STR_FMT ".m_" STR_FMT, STR_ARG(path), STR_ARG(t.st->f[i].name)),
                t.st->f[i].t, n, f);
    } else if (t.cols > 1) {
        for (int i = 0; i < t.cols; i++)
            f(l, b, v, arena_printf(mem, STR_FMT "[%d]", STR_ARG(path), i), type_element(t), n);
    } else {
        f(l, b, v, path, t, n);
    }
}

/**
 * Declare a vector in the struct between the stages.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param v (const GVar*)
 * @param path (Str)
 * @param t (GType)
 * @param n (int*)
 * @return (void)
 */
static void declare_vector(Linker* l, Buf* b, const GVar* v, Str path, GType t, int* n) {
    emit_type(&l->emit[0], b, t);
    buf_printf(b, " x%d [[user(x%d)%s]];", *n, *n,
               v->flat       ? ",flat"
               : v->centroid ? ",centroid_perspective"
                             : "");
    ++*n;
}

/**
 * Copy a vector out of the vertex stage.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param v (const GVar*)
 * @param path (Str)
 * @param t (GType)
 * @param n (int*)
 * @return (void)
 */
static void write_vector(Linker* l, Buf* b, const GVar* v, Str path, GType t, int* n) {
    buf_printf(b, "o.x%d=", *n);
    emit_name(&l->emit[0], b, v);
    buf_puts(b, path);
    buf_puts(b, S(";"));
    ++*n;
}

/**
 * Copy a vector into the fragment stage.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param v (const GVar*)
 * @param path (Str)
 * @param t (GType)
 * @param n (int*)
 * @return (void)
 */
static void read_vector(Linker* l, Buf* b, const GVar* v, Str path, GType t, int* n) {
    emit_name(&l->emit[1], b, v);
    buf_puts(b, path);
    buf_printf(b, "=in.x%d;", *n);
    ++*n;
}

/**
 * Do f for every vector that goes from one stage to the other; the names are those of a stage.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param stage (int)
 * @param f (Vector)
 * @return (void)
 */
static void each_vector(Linker* l, Buf* b, int stage, Vector f) {
    int n = 0;
    for (size_t i = 0; i < l->s[1]->globals.n; i++) {
        const GVar* in = l->s[1]->globals.p[i];
        if (in->storage != IN_VARYING || !in->used)
            continue;
        const GVar* v = stage ? in : varying_of(l->s[0], in->name);
        vectors(l, b, v, S(""), v->t, &n, f);
    }
}

/**
 * Declare the parameters that both stages have: uniforms, blocks and samplers.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param stage (int)
 * @return (void)
 */
static void emit_params(Linker* l, Buf* b, int stage) {
    buf_printf(b, "constant uchar* u [[buffer(%d)]]", GLSL_BUFFER_UNIFORMS);
    for (size_t i = 0; i < l->p->blocks.n; i++) {
        const int slot = l->p->blocks.p[i].slot[stage];
        if (slot >= 0)
            buf_printf(b, ",constant uchar* b%d [[buffer(%d)]]", slot, GLSL_BUFFER_BLOCKS + slot);
    }
    for (int i = 0; i < l->p->nsamplers[stage]; i++) {
        Buf t = {0};
        emit_type(&l->emit[stage], &t,
                  (GType){.base = GL_BASE_SAMPLER, .smp = l->p->samplers[stage][i]});
        const Str inner = str_sub(buf_str(&t), 4, t.n - 1);
        buf_printf(b, "," STR_FMT " t%d [[texture(%d)]],sampler s%d [[sampler(%d)]]",
                   STR_ARG(inner), i, i, i, i);
        buf_free(&t);
    }
}

/**
 * Fill the struct of globals of a stage.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param stage (int)
 * @return (void)
 */
static void emit_setup(Linker* l, Buf* b, int stage) {
    buf_printf(b, "%cC g{};g.u=u;", l->emit[stage].prefix);
    for (size_t i = 0; i < l->p->blocks.n; i++) {
        const int slot = l->p->blocks.p[i].slot[stage];
        if (slot >= 0)
            buf_printf(b, "g.b%d=b%d;", slot, slot);
    }
    for (int i = 0; i < l->p->nsamplers[stage]; i++)
        buf_printf(b, "g.t%d={t%d,s%d};", i, i, i);
    buf_puts(b, S("{constant float* r=(constant float*)u;g.gl_DepthRange.m_near=r[0];"
                  "g.gl_DepthRange.m_far=r[1];g.gl_DepthRange.m_diff=r[2];}\n"));
}

/**
 * Write the call of main.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param stage (int)
 * @return (void)
 */
static void emit_main(Linker* l, Buf* b, int stage) {
    for (size_t i = 0; i < l->s[stage]->funcs.n; i++)
        if (str_eq(l->s[stage]->funcs.p[i]->name, S("main")))
            buf_printf(b, "%c_init(g);%cf%d(g);\n", l->emit[stage].prefix, l->emit[stage].prefix,
                       l->s[stage]->funcs.p[i]->id);
}

static const char fetch_text[] =
    "struct FA{uint offset,stride,divisor,limit;uint4 value;};\n"
    "struct FE{FA a[16];ulong fb[4];uint first,count,number,pad;};\n"
    "static uint fr(device const uchar* p,uint n){uint v=0;\n"
    "for(uint i=0;i<n;i++)v|=uint(p[i])<<(8*i);return v;}\n"
    "static uint fc(device const uchar* p,uint t,bool al){\n"
    "if(t<=2)return p[0];\n"
    "if(t<=4||t==8)return al?uint(*(device const ushort*)p):fr(p,2);\n"
    "return al?*(device const uint*)p:fr(p,4);}\n"
    "static device const uchar* fp(device const uchar* b,constant FA& a,uint v,uint i){\n"
    "uint k=a.divisor?i/a.divisor:v;return b+a.offset+ulong(min(k,a.limit))*a.stride;}\n"
    "static float4 ff(device const uchar* b,constant FA& a,uint fmt,uint v,uint i){\n"
    "uint t=fmt&255,n=(fmt>>8)&255;bool norm=fmt&0x10000,al=fmt&0x20000;\n"
    "if(t==0)return as_type<float4>(a.value);\n"
    "device const uchar* p=fp(b,a,v,i);float4 r=float4(0,0,0,1);\n"
    "if(t>=9){uint w=fc(p,5,al);uint4 u=uint4(w&1023,(w>>10)&1023,(w>>20)&1023,w>>30);\n"
    "if(t==10)return norm?float4(u)/float4(1023,1023,1023,3):float4(u);\n"
    "float4 s=float4(int4(u<<uint4(22,22,22,30))>>int4(22,22,22,30));\n"
    "return norm?max(s/float4(511,511,511,1),-1.0f):s;}\n"
    "uint z=t<=2?1:(t<=4||t==8)?2:4;\n"
    "for(uint c=0;c<n;c++){uint w=fc(p+c*z,t,al);float f=0;\n"
    "if(t==1){f=float(int(w<<24)>>24);if(norm)f=max(f/127.0f,-1.0f);}\n"
    "else if(t==2){f=float(w);if(norm)f/=255.0f;}\n"
    "else if(t==3){f=float(int(w<<16)>>16);if(norm)f=max(f/32767.0f,-1.0f);}\n"
    "else if(t==4){f=float(w);if(norm)f/=65535.0f;}\n"
    "else if(t==5){f=float(int(w));if(norm)f=max(f/2147483647.0f,-1.0f);}\n"
    "else if(t==6){f=float(w);if(norm)f/=4294967295.0f;}\n"
    "else if(t==7)f=as_type<float>(w);else f=float(as_type<half2>(w).x);\n"
    "r[c]=f;}return r;}\n"
    "static uint4 fi(device const uchar* b,constant FA& a,uint fmt,uint v,uint i){\n"
    "uint t=fmt&255,n=(fmt>>8)&255;bool al=fmt&0x20000;\n"
    "if(t==0)return a.value;device const uchar* p=fp(b,a,v,i);uint4 r=uint4(0,0,0,1);\n"
    "uint z=t<=2?1:t<=4?2:4;for(uint c=0;c<n;c++){uint w=fc(p+c*z,t,al);\n"
    "if(t==1)w=uint(int(w<<24)>>24);if(t==3)w=uint(int(w<<16)>>16);r[c]=w;}return r;}\n";

/**
 * Write the reading of all attributes.
 * @param l (Linker*)
 * @param b (Buf*)
 * @return (void)
 */
static void emit_fetches(Linker* l, Buf* b) {
    static const char letters[] = "xyzw";
    for (size_t i = 0; i < l->p->attribs.n; i++) {
        const GlslAttrib* a = &l->p->attribs.p[i];
        const GVar* v       = NULL;
        for (size_t k = 0; k < l->s[0]->globals.n; k++)
            if (l->s[0]->globals.p[k]->storage == IN_ATTRIB &&
                str_eq(l->s[0]->globals.p[k]->name, a->name))
                v = l->s[0]->globals.p[k];
        for (int c = 0; c < a->cols; c++) {
            const int at = a->location + c;
            emit_name(&l->emit[0], b, v);
            if (a->cols > 1)
                buf_printf(b, "[%d]", c);
            buf_putc(b, '=');
            emit_type(&l->emit[0], b, TYPE(a->base, a->rows, 1));
            buf_printf(b, "(%s(a%d,f.a[%d],fmt%d,vid,iid).%.*s);\n",
                       a->base == GL_BASE_FLOAT ? "ff" : "fi", at, at, at, a->rows, letters);
        }
    }
}

/**
 * Find what a name of transform feedback stands for: how it is written, and its type.
 * @param l (Linker*)
 * @param name (Str)
 * @param text (Buf*)
 * @param t (GType*)
 * @return (bool)
 */
static bool feedback_place(Linker* l, Str name, Buf* text, GType* t) {
    const GlslShader* s = l->s[0];
    const ptrdiff_t cut = str_find_ch(name, '[');
    const ptrdiff_t dot = str_find_ch(name, '.');
    const size_t end    = dot >= 0 ? (size_t)dot : cut >= 0 ? (size_t)cut : name.n;
    const Str root      = str_sub(name, 0, end);
    const GVar* v       = varying_of(s, root);
    for (int i = 0; !v && i < s->nbuiltin_vars; i++)
        if (str_eq(root, s->builtin_vars[i].name) && !s->builtin_vars[i].readonly)
            v = &s->builtin_vars[i];
    if (!v)
        return false;
    emit_name(&l->emit[0], text, v);
    *t = v->t;
    if (dot >= 0) {
        const Str field = str_sub(name, (size_t)dot + 1, name.n);
        for (int i = 0; t->base == GL_BASE_STRUCT && i < t->st->n; i++)
            if (str_eq(t->st->f[i].name, field)) {
                buf_printf(text, ".m_" STR_FMT, STR_ARG(field));
                *t = t->st->f[i].t;
                return true;
            }
        return false;
    }
    if (cut >= 0) {
        const int k = atoi(name.p + cut + 1);
        if (t->len <= k || k < 0 || !str_ends(name, S("]")))
            return false;
        *t = type_element(*t);
        buf_printf(text, ".v[%d]", k);
    }
    return t->base != GL_BASE_STRUCT;
}

/**
 * Write the capture of what transform feedback asked for, and describe it.
 * @param l (Linker*)
 * @param b (Buf*)
 * @return (void)
 */
static void emit_feedback(Linker* l, Buf* b) {
    int before = 0, total = 0;
    Buf all = {0};
    for (size_t i = 0; i < l->in->nfeedback; i++) {
        Buf text       = {0};
        GType t        = {0};
        const Str name = arena_str(&l->p->mem, l->in->feedback[i]);
        bool ok        = feedback_place(l, name, &text, &t);
        for (size_t k = 0; k < i; k++)
            ok &= !str_eq(l->in->feedback[k], name);
        const int words = ok ? type_cells(t) : 0;
        if (!ok || (!l->in->interleaved && (words > 4 || i >= GLSL_FEEDBACKS)))
            refuse(l, "'" STR_FMT "' cannot be captured", STR_ARG(name));
        for (int k = 0; ok && k < words && words <= 256; k++) {
            const int each = t.rows * t.cols, in = k % each;
            buf_printf(&all, "fw%d[k*W%d+%d]=as_type<uint>(" STR_FMT,
                       l->in->interleaved ? 0 : (int)i, l->in->interleaved ? 0 : (int)i,
                       (l->in->interleaved ? before : 0) + k, STR_ARG(buf_str(&text)));
            if (t.len)
                buf_printf(&all, ".v[%d]", k / each);
            if (t.cols > 1)
                buf_printf(&all, "[%d]", in / t.rows);
            if (t.rows > 1)
                buf_printf(&all, "[%d]", in % t.rows);
            buf_puts(&all, S(");"));
        }
        vec_push(&l->p->feedback,
                 (GlslFeedback){
                     .name = name, .type = type_enum(t), .size = MAX(t.len, 1), .words = words});
        before += words;
        buf_free(&text);
    }
    total = before;
    if (total > GLSL_FEEDBACK_VECTORS * 4)
        refuse(l, "too much is captured");
    if (total) {
        buf_puts(b, S("if(capture){uint k=iid*f.count+(vid-f.first);\n"));
        for (size_t i = 0; i < (l->in->interleaved ? 1 : l->in->nfeedback); i++)
            buf_printf(b, "device uint* fw%zu=(device uint*)f.fb[%zu];const uint W%zu=%d;", i, i, i,
                       l->in->interleaved ? total : l->p->feedback.p[i].words);
        buf_puts(b, buf_str(&all));
        buf_puts(b, S("}\n"));
    }
    buf_free(&all);
}

/**
 * Write the function of the vertex stage.
 * @param l (Linker*)
 * @param b (Buf*)
 * @return (void)
 */
static void emit_vertex(Linker* l, Buf* b) {
    buf_puts(b, S("struct VO{float4 pos [[position"));
    buf_puts(b, l->p->invariant ? S(",invariant]];") : S("]];"));
    buf_puts(b, S("float size [[point_size]];"));
    each_vector(l, b, 0, declare_vector);
    buf_puts(b, S("};\n"));
    buf_puts(b, str_c(fetch_text));
    for (int i = 0; i < GLSL_ATTRIBS; i++)
        buf_printf(b, "constant uint fmt%d [[function_constant(%d)]];\n", i, i);
    buf_printf(b,
               "constant uint cap0 [[function_constant(%d)]];constant bool capture=(cap0&1)!=0,"
               "nothing=(cap0&2)!=0;\n",
               GLSL_ATTRIBS);
    buf_puts(b, S("vertex VO vs(uint vid [[vertex_id]],uint iid [[instance_id]],"));
    emit_params(l, b, 0);
    buf_printf(b, ",constant FE& f [[buffer(%d)]]", GLSL_BUFFER_FETCH);
    for (size_t i = 0; i < l->p->attribs.n; i++)
        for (int c = 0; c < l->p->attribs.p[i].cols; c++)
            buf_printf(b, ",device const uchar* a%d [[buffer(%d)]]",
                       l->p->attribs.p[i].location + c,
                       GLSL_BUFFER_ATTRIBS + l->p->attribs.p[i].location + c);
    buf_puts(b, S("){"));
    emit_setup(l, b, 0);
    if (l->s[0]->es3)
        buf_puts(b, S("g.gl_VertexID=int(vid);g.gl_InstanceID=int(iid);"));
    buf_puts(b, S("g.gl_PointSize=1;"));
    if (l->s[0]->draw_id)
        buf_puts(b, S("g.gl_DrawID=int(f.number);"));
    emit_fetches(l, b);
    emit_main(l, b, 0);
    emit_feedback(l, b);
    buf_puts(b, S("VO o;"));
    each_vector(l, b, 0, write_vector);
    buf_puts(b, S("o.pos=g.gl_Position;o.pos.y=-o.pos.y;o.pos.z=(o.pos.z+o.pos.w)*0.5f;"
                  "if(nothing)o.pos=float4(0,0,2,1);\n"
                  "o.size=g.gl_PointSize;return o;}\n"));
}

/**
 * Write one output of the fragment stage as four numbers.
 * @param l (Linker*)
 * @param b (Buf*)
 * @param v (const GVar*)
 * @param at (i32)
 * @param element (int)
 * @return (void)
 */
static void emit_output(Linker* l, Buf* b, const GVar* v, i32 at, int element) {
    static const char* const rest[] = {"", ",0,0,1)", ",0,1)", ",1)", ")"};
    buf_printf(b, "o.c%d=", at);
    emit_type(&l->emit[1], b, TYPE(v->t.base, 4, 1));
    buf_putc(b, '(');
    emit_name(&l->emit[1], b, v);
    if (v->t.len)
        buf_printf(b, ".v[%d]", element);
    buf_printf(b, "%s;", rest[v->t.rows]);
}

/**
 * Return a variable of the language that the fragment shader writes, or NULL.
 * @param s (const GlslShader*)
 * @param name (Str)
 * @return (const GVar*)
 */
static const GVar* written(const GlslShader* s, Str name) {
    for (int i = 0; i < s->nbuiltin_vars; i++)
        if (s->builtin_vars[i].written && str_eq(s->builtin_vars[i].name, name))
            return &s->builtin_vars[i];
    return NULL;
}

/**
 * Write the function of the fragment stage.
 * @param l (Linker*)
 * @param b (Buf*)
 * @return (void)
 */
static void emit_fragment(Linker* l, Buf* b) {
    static const char* const four[] = {"", "", "int4", "uint4", "float4"};
    const GlslShader* s             = l->s[1];
    const char* depth               = written(s, S("gl_FragDepth"))      ? "gl_FragDepth"
                                      : written(s, S("gl_FragDepthEXT")) ? "gl_FragDepthEXT"
                                                                         : NULL;
    bool any                        = depth != NULL;
    buf_puts(b, S("struct FI{float4 pos [[position]];"));
    each_vector(l, b, 1, declare_vector);
    buf_puts(b, S("};\nstruct FO{"));
    for (int i = 0; i < GLSL_OUTPUTS; i++)
        if (l->p->out_base[i]) {
            buf_printf(b, "%s c%d [[color(%d)]];", four[l->p->out_base[i]], i, i);
            any = true;
        }
    if (depth)
        buf_puts(b, S("float d [[depth(any)]];"));
    buf_printf(b, "};\nfragment %s fs(FI in [[stage_in]],bool face [[front_facing]],",
               any ? "FO" : "void");
    buf_puts(b, S("float2 point [[point_coord]],"));
    emit_params(l, b, 1);
    buf_puts(b, S("){"));
    emit_setup(l, b, 1);
    buf_puts(b, S("g.gl_FragCoord=in.pos;g.gl_FrontFacing=face;"
                  "g.gl_PointCoord=float2(point.x,1.0f-point.y);"));
    if (depth)
        buf_printf(b, "g.%s=in.pos.z;", depth);
    each_vector(l, b, 1, read_vector);
    emit_main(l, b, 1);
    if (!any) {
        buf_puts(b, S("}\n"));
        return;
    }
    buf_puts(b, S("FO o;"));
    if (depth)
        buf_printf(b, "o.d=saturate(g.%s);", depth);
    const GVar *color = written(s, S("gl_FragColor")), *data = written(s, S("gl_FragData"));
    for (int i = 0; i < GLSL_OUTPUTS && l->p->out_base[i]; i++)
        if (color || data)
            emit_output(l, b, color ? color : data, i, i);
    for (size_t i = 0; i < s->globals.n; i++) {
        const GVar* v = s->globals.p[i];
        for (int k = 0; v->storage == IN_OUTPUT && k < MAX(v->t.len, 1); k++)
            emit_output(l, b, v, MAX(v->location, 0) + k, k);
    }
    buf_puts(b, S("return o;}\n"));
}

/**
 * Write both stages.
 * @param l (Linker*)
 * @return (void)
 */
static void emit_program(Linker* l) {
    GlslProgram* p = l->p;
    Buf text       = {0};
    for (int i = 0; i < 2; i++) {
        l->emit[i].out = &text;
        emit_stage(&l->emit[i]);
    }
    emit_vertex(l, &text);
    emit_fragment(l, &text);
    glsl_write_prelude(&p->msl, buf_str(&text));
    buf_puts(&p->msl, buf_str(&text));
    buf_free(&text);
}

/**
 * Put a 32-bit number into a chip blob, low byte first.
 * @param b (Buf*)
 * @param v (u32)
 * @return (void)
 */
static void put_u32(Buf* b, u32 v) {
    u8 p[4] = {(u8)v, (u8)(v >> 8), (u8)(v >> 16), (u8)(v >> 24)};
    buf_put(b, p, 4);
}

/**
 * Put a length and the bytes of a name or of a shader.
 * @param b (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void put_str(Buf* b, Str s) {
    put_u32(b, (u32)s.n);
    if (s.n)
        buf_put(b, s.p, s.n);
}

/**
 * Put a shader as a GL driver takes it, with gl_DrawID as a uniform.
 * @param b (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void put_source(Buf* b, Str s) {
    const Str directive = S("#extension"), name = S("GL_ANGLE_multi_draw"), id = S("gl_DrawID");
    for (size_t at = 0; at < s.n;) {
        size_t end = at;
        while (end < s.n && s.p[end] != '\n')
            end++;
        const Str line = str_n(s.p + at, end - at);
        if (str_find(line, directive) >= 0 && str_find(line, name) >= 0)
            buf_puts(b, S("uniform highp int webgl_DrawID_;"));
        else
            for (size_t i = 0; i < line.n; i++) {
                if (str_starts(str_n(line.p + i, line.n - i), id)) {
                    buf_puts(b, S("webgl_DrawID_"));
                    i += id.n - 1;
                } else
                    buf_putc(b, line.p[i]);
            }
        if (end < s.n)
            buf_putc(b, '\n');
        at = end + 1;
    }
}

/**
 * Write the shaders and the names a GL driver needs, after they were found to link.
 * @param l (Linker*)
 * @return (void)
 */
static void write_gl(Linker* l) {
    GlslProgram* p = l->p;
    put_u32(&p->glsl, 0x324C4747);
    Buf text[2] = {0};
    for (int i = 0; i < 2; i++) {
        put_source(&text[i], l->s[i]->source);
        put_u32(&p->glsl, (u32)text[i].n);
    }
    put_u32(&p->glsl, (u32)p->attribs.n);
    put_u32(&p->glsl, (u32)p->uniforms.n);
    put_u32(&p->glsl, (u32)p->blocks.n);
    put_u32(&p->glsl, (u32)p->feedback.n);
    put_u32(&p->glsl, p->interleaved);
    for (size_t i = 0; i < p->attribs.n; i++) {
        put_u32(&p->glsl, (u32)p->attribs.p[i].location);
        put_u32(&p->glsl, (u32)p->attribs.p[i].base | (u32)p->attribs.p[i].cols << 8);
        put_str(&p->glsl, p->attribs.p[i].name);
    }
    for (size_t i = 0; i < p->uniforms.n; i++) {
        const GlslUniform* u = &p->uniforms.p[i];
        put_u32(&p->glsl, (u32)u->at[0]);
        put_u32(&p->glsl, (u32)u->at[1]);
        put_u32(&p->glsl, (u32)u->base | (u32)u->rows << 8 | (u32)u->cols << 16);
        put_u32(&p->glsl, (u32)u->size);
        put_str(&p->glsl, u->name);
    }
    for (size_t i = 0; i < p->blocks.n; i++) {
        put_u32(&p->glsl, (u32)p->blocks.p[i].slot[0]);
        put_u32(&p->glsl, (u32)p->blocks.p[i].slot[1]);
        put_str(&p->glsl, p->blocks.p[i].name);
    }
    for (size_t i = 0; i < p->feedback.n; i++)
        put_str(&p->glsl, p->feedback.p[i].name);
    for (int i = 0; i < 2; i++) {
        if (text[i].n)
            buf_put(&p->glsl, text[i].p, text[i].n);
        buf_free(&text[i]);
    }
}

/**
 * Note what of a program its user has to know.
 * @param l (Linker*)
 * @return (void)
 */
static void note_traits(Linker* l) {
    static const char* const range[] = {"gl_DepthRange.near", "gl_DepthRange.far",
                                        "gl_DepthRange.diff"};
    bool uses_range                  = false;
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < l->s[s]->nbuiltin_vars; i++) {
            const GVar* v = &l->s[s]->builtin_vars[i];
            uses_range |= v->used && str_eq(v->name, S("gl_DepthRange"));
        }
    for (size_t i = 0; uses_range && i < ARRAY_LEN(range); i++)
        vec_push(&l->p->uniforms, (GlslUniform){.name          = str_c(range[i]),
                                                .type          = 0x1406,
                                                .base          = GL_BASE_FLOAT,
                                                .rows          = 1,
                                                .cols          = 1,
                                                .size          = 1,
                                                .at            = {-1, -1},
                                                .block         = -1,
                                                .offset        = -1,
                                                .array_stride  = -1,
                                                .matrix_stride = -1});
    for (int i = 0; i < l->s[0]->nbuiltin_vars; i++) {
        const GVar* v = &l->s[0]->builtin_vars[i];
        l->p->invariant |= v->invariant && str_eq(v->name, S("gl_Position"));
        l->p->uses_vertex_id |= v->used && str_eq(v->name, S("gl_VertexID"));
    }
    l->p->strict      = l->s[0]->strict || l->s[1]->strict;
    l->p->interleaved = l->in->interleaved;
}

/**
 * Give everything in a program names of its own: the shaders may go before it.
 * @param p (GlslProgram*)
 * @return (void)
 */
static void own_names(GlslProgram* p) {
    for (size_t i = 0; i < p->uniforms.n; i++)
        p->uniforms.p[i].name = arena_str(&p->mem, p->uniforms.p[i].name);
    for (size_t i = 0; i < p->blocks.n; i++)
        p->blocks.p[i].name = arena_str(&p->mem, p->blocks.p[i].name);
    for (size_t i = 0; i < p->attribs.n; i++)
        p->attribs.p[i].name = arena_str(&p->mem, p->attribs.p[i].name);
    for (size_t i = 0; i < p->outputs.n; i++)
        p->outputs.p[i].name = arena_str(&p->mem, p->outputs.p[i].name);
}

/**
 * Make a program of two shaders that were right by themselves.
 * @param vs (const GlslShader*)
 * @param fs (const GlslShader*)
 * @param in (const GlslLinkIn*)
 * @param log (Buf*)
 * @return (GlslProgram*)
 */
GlslProgram* glsl_link(const GlslShader* vs, const GlslShader* fs, const GlslLinkIn* in, Buf* log) {
    Linker l = {.s = {vs, fs}, .in = in, .log = log, .p = xcalloc(1, sizeof(GlslProgram))};
    for (int i = 0; i < 2; i++)
        l.emit[i] = (Emit){.s = l.s[i], .p = l.p, .stage = i, .prefix = "VF"[i]};
    if (vs->es3 != fs->es3)
        refuse(&l, "the shaders are of different versions");
    check_same(&l);
    link_attribs(&l);
    link_varyings(&l);
    link_outputs(&l);
    for (int i = 0; i < 2 && !l.bad; i++) {
        link_uniforms(&l, i);
        link_blocks(&l, i);
    }
    note_traits(&l);
    if (!l.bad) {
        emit_program(&l);
        write_gl(&l);
    }
    if (l.emit[0].cut || l.emit[1].cut)
        refuse(&l, "the program is too large");
    own_names(l.p);
    for (int i = 0; i < 2; i++) {
        vec_free(&l.emit[i].uniform_at);
        vec_free(&l.emit[i].sampler_at);
        map_free(&l.emit[i].made);
        buf_free(&l.emit[i].helpers);
    }
    if (!l.bad)
        return l.p;
    glsl_program_free(l.p);
    return NULL;
}

/**
 * Free a program; NULL is fine.
 * @param p (GlslProgram*)
 * @return (void)
 */
void glsl_program_free(GlslProgram* p) {
    if (!p)
        return;
    vec_free(&p->uniforms);
    vec_free(&p->blocks);
    vec_free(&p->attribs);
    vec_free(&p->feedback);
    vec_free(&p->outputs);
    buf_free(&p->msl);
    buf_free(&p->glsl);
    arena_free(&p->mem);
    free(p);
}
