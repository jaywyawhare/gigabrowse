#include "emit.h"
#include <stdio.h>

typedef struct MslJob {
    Emit e;
    Buf* msl;
    WgslEmitOut* out;
} MslJob;

/**
 * Tell whether a variable is memory that others see.
 * @param d (const Decl*)
 * @return (bool)
 */
static bool is_buffer(const Decl* d) { return d->space == SP_UNIFORM || d->space == SP_STORAGE; }

/**
 * Write the struct that holds the variables of the module.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param vars (const Decls*)
 * @return (void)
 */
static void shared(Emit* e, Buf* b, const Decls* vars) {
    buf_puts(b, S("struct G{uint turns;constant uint* z;\n"));
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->kind != D_VAR)
            continue;
        if (is_buffer(d) || d->space == SP_WORKGROUP)
            em_memory(e, b, d);
        else
            em_type(e, b, d->t);
        buf_printf(b, " v%u;\n", d->id);
    }
    buf_puts(b, S("};\n"));
}

/**
 * Write a comma before every parameter but the first.
 * @param b (Buf*)
 * @param any (bool*)
 * @return (void)
 */
static void comma(Buf* b, bool* any) {
    if (*any)
        buf_puts(b, S(",\n"));
    *any = true;
}

/**
 * Write what is bound as parameters of the entry point.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param vars (const Decls*)
 * @param any (bool*)
 * @return (void)
 */
static void bound(Emit* e, Buf* b, const Decls* vars, bool* any) {
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->kind != D_VAR || (!is_buffer(d) && d->space != SP_HANDLE))
            continue;
        comma(b, any);
        if (is_buffer(d))
            em_memory(e, b, d);
        else
            em_type(e, b, d->t);
        buf_printf(b, " v%u [[%s(%u)]]", d->id,
                   is_buffer(d)               ? "buffer"
                   : d->t->kind == TY_SAMPLER ? "sampler"
                                              : "texture",
                   em_slot(e, d));
    }
    comma(b, any);
    buf_printf(b, "constant uint* z [[buffer(%d)]]", WGSL_SIZES_SLOT);
}

/**
 * Write how memory of a workgroup becomes zero when a part of it is atomic, or it is large.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @param path (Str)
 * @return (void)
 */
static void clear(Emit* e, Buf* b, const Type* t, Str path) {
    Buf at = {0};
    if (t->kind == TY_ATOMIC) {
        buf_printf(b, "atomic_store_explicit(&" STR_FMT ",0,memory_order_relaxed);\n",
                   STR_ARG(path));
    } else if (t->kind == TY_ARRAY) {
        const u32 id = ++e->ids;
        buf_printf(b, "for(uint i%u=0;i%u<%u;i%u++){\n", id, id, wgsl_count(e->m, t), id);
        buf_printf(&at, STR_FMT ".e[i%u]", STR_ARG(path), id);
        clear(e, b, t->of, buf_str(&at));
        buf_puts(b, S("}\n"));
    } else if (t->kind == TY_STRUCT && t->has_atomic) {
        for (u32 i = 0; i < t->s->n; i++) {
            at.n = 0;
            buf_printf(&at, STR_FMT ".m%u", STR_ARG(path), i);
            clear(e, b, t->s->m[i].t, buf_str(&at));
        }
    } else {
        buf_printf(b, STR_FMT "=", STR_ARG(path));
        em_type(e, b, t);
        buf_puts(b, S("{};\n"));
    }
    buf_free(&at);
}

/**
 * Write the beginning of the entry point: the shared variables get what they begin with.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param vars (const Decls*)
 * @return (void)
 */
static void begin(Emit* e, Buf* b, const Decls* vars) {
    bool workgroup = false;
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->space != SP_WORKGROUP || d->kind != D_VAR)
            continue;
        workgroup = true;
        buf_puts(b, S("threadgroup "));
        em_member(e, b, d->t);
        buf_printf(b, " w%u;\n", d->id);
    }
    buf_puts(b, S("G g;g.turns=0;g.z=z;\n"));
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->kind != D_VAR)
            continue;
        if (d->space == SP_WORKGROUP) {
            buf_printf(b, "g.v%u=&w%u;\n", d->id, d->id);
        } else if (d->space != SP_PRIVATE) {
            buf_printf(b, "g.v%u=v%u;\n", d->id, d->id);
        } else {
            buf_printf(b, "g.v%u=", d->id);
            if (d->init) {
                em_val(e, b, d->init);
            } else {
                em_type(e, b, d->t);
                buf_puts(b, S("{}"));
            }
            buf_puts(b, S(";\n"));
        }
    }
    if (!workgroup)
        return;
    buf_puts(b, S("if(li==0u){\n"));
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->space != SP_WORKGROUP || d->kind != D_VAR)
            continue;
        const Str path = arena_printf(&e->m->mem, "w%u", d->id);
        clear(e, b, d->t, path);
    }
    buf_puts(b, S("}\nthreadgroup_barrier(mem_flags::mem_threadgroup);\n"));
}

/**
 * Write the parameters of the entry point that hold what is built in.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param ios (const Ios*)
 * @param any (bool*)
 * @return (void)
 */
static void built_in(Emit* e, Buf* b, const Ios* ios, bool* any) {
    const u8 stage = (u8)(e->m->fn->attrs->stage);
    bool local     = false;
    for (size_t i = 0; i < ios->n; i++) {
        const Io* io = &ios->p[i];
        if (!io->builtin || io->param < 0)
            continue;
        const bool index = !strcmp(io->builtin->name, "local_invocation_index");
        const bool other = stage == WGSL_VERTEX;
        local |= index;
        if (other)
            continue;
        comma(b, any);
        buf_printf(b, "%s %s%zu [[%s]]", io->builtin->type, index ? "li" : "i", index ? 0 : i,
                   io->builtin->attribute);
    }
    if (stage == WGSL_COMPUTE && !local) {
        comma(b, any);
        buf_puts(b, S("uint li0 [[thread_index_in_threadgroup]]"));
    }
    if (stage == WGSL_VERTEX) {
        comma(b, any);
        buf_puts(b, S("uint vi [[vertex_id]],uint ii [[instance_id]]"));
    }
}

/**
 * Write how a location of the vertex stage is read from its buffer.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param io (const Io*)
 * @return (void)
 */
static void fetch(Emit* e, Buf* b, const Io* io) {
    static const char* const scale[] = {[1] = "255.0f", [2] = "65535.0f"};
    static const char* const half[]  = {[1] = "127.0f", [2] = "32767.0f"};
    const WgslFetch* f               = NULL;
    const Type* s                    = ty_scalar(io->t);
    const u8 want                    = io->t->kind == TY_VEC ? io->t->n : 1;
    const char* cut[]                = {"", ".x", ".xy", ".xyz", ""};
    for (size_t i = 0; i < e->in->nfetch; i++)
        if (e->in->fetch[i].location == io->location)
            f = &e->in->fetch[i];
    if (!f)
        wgsl_fail(e->m, io->a->tok, "no vertex attribute has location %u", io->location);
    char raw[160];
    const u32 parts = f->kind == WGSL_FETCH_UNORM10 || f->kind == WGSL_FETCH_SNORM10 ? 1 : f->n;
    snprintf(raw, sizeof raw, "w_raw(b%u,z[%u],%s*%uu+%uu,%uu,%uu)", f->slot, f->slot,
             f->instance ? "ii" : "vi", f->stride, f->offset, f->bytes, parts);
    const u32 up = 32 - f->bytes * 8;
    em_type(e, b, io->t);
    buf_putc(b, '(');
    const bool whole = ty_is_int(s);
    const u8 have    = f->n;
    if (want > have)
        buf_printf(b, "%s4(", whole ? (s->kind == TY_I32 ? "int" : "uint") : "float");
    switch ((WgslFetchKind)f->kind) {
    case WGSL_FETCH_UINT:
        buf_printf(b, "%s", raw);
        break;
    case WGSL_FETCH_SINT:
        buf_printf(b, "(as_type<int4>(%s<<%uu)>>%u)", raw, up, up);
        break;
    case WGSL_FETCH_UNORM:
        buf_printf(b, "(float4(%s)/%s)", raw, scale[f->bytes & 3]);
        break;
    case WGSL_FETCH_SNORM:
        buf_printf(b, "max(float4(as_type<int4>(%s<<%uu)>>%u)/%s,-1.0f)", raw, up, up,
                   half[f->bytes & 3]);
        break;
    case WGSL_FETCH_FLOAT:
        if (f->bytes == 2)
            buf_printf(b, "float4(as_type<half4>(ushort4(%s)))", raw);
        else
            buf_printf(b, "as_type<float4>(%s)", raw);
        break;
    case WGSL_FETCH_UNORM10:
        buf_printf(b, "unpack_unorm10a2_to_float(%s.x)", raw);
        break;
    case WGSL_FETCH_SNORM10:
        buf_printf(b,
                   "max(float4(as_type<int4>(uint4(%s.x)<<uint4(22,12,2,0))>>int4(22,22,22,30))/"
                   "float4(511,511,511,1),-1.0f)",
                   raw);
        break;
    case WGSL_FETCH_BGRA:
        buf_printf(b, "(float4(%s)/255.0f).zyxw", raw);
        break;
    }
    if (want > have)
        buf_printf(b, "%s%s)%s", cut[have],
                   have == 1   ? ",0,0,1"
                   : have == 2 ? ",0,1"
                               : ",1",
                   cut[want]);
    else
        buf_puts(b, str_c(cut[want]));
    buf_putc(b, ')');
}

/**
 * Write one value that the entry point gets.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param ios (const Ios*)
 * @param i (size_t)
 * @return (void)
 */
static void input(Emit* e, Buf* b, const Ios* ios, size_t i) {
    const Io* io = &ios->p[i];
    if (!io->builtin && e->m->fn->attrs->stage == WGSL_VERTEX)
        fetch(e, b, io);
    else if (!io->builtin)
        buf_printf(b, "in.l%u", io->location);
    else if (!strcmp(io->builtin->name, "local_invocation_index"))
        buf_puts(b, S("li"));
    else if (e->m->fn->attrs->stage == WGSL_VERTEX)
        buf_puts(b, io->builtin->name[0] == 'v' ? S("vi") : S("ii"));
    else
        buf_printf(b, "i%zu", i);
}

/**
 * Write the parameters of the shader's function: values, and structs that are put together.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param ios (const Ios*)
 * @return (void)
 */
static void arguments(Emit* e, Buf* b, const Ios* ios) {
    const Decl* d = e->m->fn;
    for (u32 p = 0; p < d->nparams; p++) {
        const Type* t = d->params[p]->t;
        em_type(e, b, t);
        buf_printf(b, " a%u{};\n", p);
        for (size_t i = 0; i < ios->n; i++) {
            if (ios->p[i].param != (i32)p)
                continue;
            buf_printf(b, "a%u", p);
            if (ios->p[i].member >= 0)
                buf_printf(b, ".m%d", ios->p[i].member);
            buf_putc(b, '=');
            input(e, b, ios, i);
            buf_puts(b, S(";\n"));
        }
    }
}

/**
 * Write how a location is blended between vertices.
 * @param b (Buf*)
 * @param a (const Attrs*)
 * @return (void)
 */
static void interpolation(Buf* b, const Attrs* a) {
    if (SAME(a->interpolation, "flat")) {
        buf_puts(b, S(" [[flat]]"));
        return;
    }
    const bool centroid = SAME(a->sampling, "centroid"), sample = SAME(a->sampling, "sample");
    buf_printf(b, " [[%s_%s]]",
               centroid ? "centroid"
               : sample ? "sample"
                        : "center",
               SAME(a->interpolation, "linear") ? "no_perspective" : "perspective");
}

/**
 * Tell whether an output is written: colors only if the pipeline has a target for them.
 * @param e (const Emit*)
 * @param io (const Io*)
 * @return (bool)
 */
static bool wanted(const Emit* e, const Io* io) {
    return io->param < 0 && (io->builtin || e->m->fn->attrs->stage != WGSL_FRAGMENT ||
                             (io->location < WGSL_OUTPUTS && e->in->colors >> io->location & 1));
}

/**
 * Write the structs of what goes in and out by location.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param ios (const Ios*)
 * @param masked (bool) the pipeline leaves samples out
 * @return (bool) whether anything comes out
 */
static bool in_and_out(Emit* e, Buf* b, const Ios* ios, bool masked) {
    const u8 stage = (u8)e->m->fn->attrs->stage;
    bool any       = false;
    if (stage == WGSL_FRAGMENT) {
        for (size_t i = 0; i < ios->n; i++) {
            const Io* io = &ios->p[i];
            if (io->builtin || io->param < 0)
                continue;
            buf_puts(b, any ? S("") : S("struct In{\n"));
            em_type(e, b, io->t);
            buf_printf(b, " l%u [[user(l%u)]]", io->location, io->location);
            interpolation(b, io->a);
            buf_puts(b, S(";\n"));
            any = true;
        }
        if (any)
            buf_puts(b, S("};\n"));
    }
    any = masked;
    for (size_t i = 0; i < ios->n; i++)
        any |= wanted(e, &ios->p[i]);
    if (!any)
        return false;
    buf_puts(b, S("struct Out{\n"));
    for (size_t i = 0; i < ios->n; i++) {
        const Io* io = &ios->p[i];
        if (!wanted(e, io))
            continue;
        if (io->builtin && io->t->kind == TY_ARRAY) {
            buf_printf(b, "float o%zu [[clip_distance]][%u];\n", i, io->t->count);
            continue;
        }
        em_type(e, b, io->t);
        if (io->builtin)
            buf_printf(b, " o%zu [[%s%s]];\n", i, io->builtin->attribute,
                       io->a->invariant ? ",invariant" : "");
        else if (stage == WGSL_VERTEX)
            buf_printf(b, " o%zu [[user(l%u)]];\n", i, io->location);
        else if (io->a->blend_src)
            buf_printf(b, " o%zu [[color(0),index(%d)]];\n", i, (int)io->a->blend_src->v[0].i);
        else
            buf_printf(b, " o%zu [[color(%u)]];\n", i, io->location);
    }
    if (stage == WGSL_VERTEX && e->in->points)
        buf_puts(b, S("float size [[point_size]];\n"));
    if (masked)
        buf_puts(b, S("uint mask [[sample_mask]];\n"));
    buf_puts(b, S("};\n"));
    return true;
}

/**
 * Write the call of the shader's function, and what comes out of it.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param ios (const Ios*)
 * @param out (bool)
 * @param masked (bool)
 * @return (void)
 */
static void finish(Emit* e, Buf* b, const Ios* ios, bool out, bool masked) {
    const Decl* d = e->m->fn;
    if (d->gives)
        buf_puts(b, S("auto r="));
    buf_printf(b, "f%u(g", d->id);
    for (u32 i = 0; i < d->nparams; i++)
        buf_printf(b, ",a%u", i);
    buf_puts(b, S(");\n"));
    if (!out) {
        buf_puts(b, S("}\n"));
        return;
    }
    buf_puts(b, S("Out o;\n"));
    if (masked)
        buf_printf(b, "o.mask=%uu;\n", e->in->mask);
    for (size_t i = 0; i < ios->n; i++) {
        const Io* io = &ios->p[i];
        char from[32];
        if (!wanted(e, io))
            continue;
        snprintf(from, sizeof from, io->member < 0 ? "r" : "r.m%d", io->member);
        if (io->builtin && io->t->kind == TY_ARRAY) {
            for (u32 k = 0; k < io->t->count; k++)
                buf_printf(b, "o.o%zu[%u]=%s.e[%u];\n", i, k, from, k);
            continue;
        }
        const bool mask = io->builtin && !strcmp(io->builtin->name, "sample_mask");
        const bool deep = io->builtin && !strcmp(io->builtin->name, "frag_depth");
        if (deep)
            buf_printf(b, "o.o%zu=clamp(%s,as_type<float>(z[%d]),as_type<float>(z[%d]));\n", i,
                       from, WGSL_SIZES_SLOT, WGSL_SIZES_SLOT + 1);
        else
            buf_printf(b, mask ? "o.o%zu=%s&%uu;\n" : "o.o%zu=%s;\n", i, from, e->in->mask);
    }
    if (d->attrs->stage == WGSL_VERTEX && e->in->points)
        buf_puts(b, S("o.size=1.0f;\n"));
    buf_puts(b, S("return o;\n}\n"));
}

/**
 * Write the entry point itself.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param out (const WgslEmitOut*)
 * @return (void)
 */
static void entry_point(Emit* e, Buf* b, const WgslEmitOut* out) {
    const Ios* ios    = &e->m->ios;
    const u8 stage    = (u8)e->m->fn->attrs->stage;
    bool any          = false;
    bool own_mask     = false;
    u32 slots         = 0;
    bool any_location = false;
    for (size_t i = 0; i < ios->n; i++) {
        const Io* io = &ios->p[i];
        own_mask |= io->param < 0 && io->builtin && !strcmp(io->builtin->name, "sample_mask");
        any_location |= io->param >= 0 && !io->builtin;
    }
    const bool masked = stage == WGSL_FRAGMENT && e->in->mask != UINT32_MAX && !own_mask;
    const bool gives  = in_and_out(e, b, ios, masked);
    if (stage == WGSL_COMPUTE)
        buf_printf(b, "[[max_total_threads_per_threadgroup(%u)]] ",
                   out->workgroup[0] * out->workgroup[1] * out->workgroup[2]);
    buf_printf(b, "%s %s main0(",
               stage == WGSL_VERTEX     ? "vertex"
               : stage == WGSL_FRAGMENT ? "fragment"
                                        : "kernel",
               gives ? "Out" : "void");
    if (stage == WGSL_FRAGMENT && any_location) {
        comma(b, &any);
        buf_puts(b, S("In in [[stage_in]]"));
    }
    built_in(e, b, ios, &any);
    for (size_t i = 0; stage == WGSL_VERTEX && i < e->in->nfetch; i++) {
        const u8 slot = e->in->fetch[i].slot;
        if (slots >> slot & 1)
            continue;
        slots |= 1u << slot;
        comma(b, &any);
        buf_printf(b, "device const uchar* b%u [[buffer(%u)]]", slot, slot);
    }
    bound(e, b, &e->m->vars, &any);
    buf_puts(b, S("){\n"));
    if (stage == WGSL_COMPUTE)
        buf_puts(b, S("uint li=li0;\n"));
    begin(e, b, &e->m->vars);
    arguments(e, b, ios);
    finish(e, b, ios, gives, masked);
}

/**
 * Tell whether a line of the prelude is wanted: it defines no function, or one that is called in
 * the shader or by a later line that is wanted.
 * @param e (const Emit*)
 * @param line (Str)
 * @param later (const Buf*)
 * @return (bool)
 */
static bool line_wanted(const Emit* e, Str line, const Buf* later) {
    const ptrdiff_t at = str_find(line, S(" w_"));
    if (at < 0)
        return true;
    const Str rest = str_sub(line, (size_t)at + 1, line.n);
    const Str name = str_sub(rest, 0, (size_t)str_find_ch(rest, '(') + 1);
    return str_find(buf_str(&e->code), name) >= 0 || str_find(buf_str(later), name) >= 0;
}

/**
 * Write the functions that the shader needs.
 * @param e (Emit*)
 * @param msl (Buf*)
 * @return (void)
 */
static void prelude(Emit* e, Buf* msl) {
    enum { LINES_MAX = 128 };

    Str lines[LINES_MAX];
    bool wanted[LINES_MAX];
    int n     = 0;
    Buf later = {0};
    for (int part = 0; part < 1 + e->m->f16; part++) {
        Str all = str_c(part ? wgsl_prelude_half : wgsl_prelude);
        for (ptrdiff_t end; (end = str_find_ch(all, '\n')) >= 0 && n < LINES_MAX; n++) {
            lines[n] = str_sub(all, 0, (size_t)end + 1);
            all      = str_sub(all, (size_t)end + 1, all.n);
        }
    }
    for (int i = n; i-- > 0;) {
        wanted[i] = line_wanted(e, lines[i], &later);
        if (wanted[i])
            buf_puts(&later, lines[i]);
    }
    for (int i = 0; i < n; i++)
        if (wanted[i])
            buf_puts(msl, lines[i]);
    buf_free(&later);
}

/**
 * Write everything.
 * @param m (WgslModule*) ready to be written
 * @param entry (const WgslEntry*)
 * @param ud (void*) MslJob
 * @return (void)
 */
static void write_all(WgslModule* m, const WgslEntry* entry, void* ud) {
    MslJob* job = ud;
    Emit* e     = &job->e;
    e->m        = m;
    shared(e, &e->code, &m->vars);
    for (size_t i = 0; i < m->fns.n; i++)
        em_function(e, &e->code, m->fns.p[i]);
    entry_point(e, &e->code, job->out);
    if (e->cut)
        wgsl_fail(m, m->fn->tok, "this shader is too long");
    prelude(e, job->msl);
    buf_puts(job->msl, buf_str(&e->types));
    buf_puts(job->msl, buf_str(&e->code));
}

/**
 * Write one entry point in Metal's language.
 * @param from (const WgslModule*)
 * @param entry (const WgslEntry*)
 * @param in (const WgslEmitIn*)
 * @param msl (Buf*)
 * @param out (WgslEmitOut*)
 * @param log (Buf*)
 * @return (bool)
 */
bool wgsl_emit(const WgslModule* from, const WgslEntry* entry, const WgslEmitIn* in, Buf* msl,
               WgslEmitOut* out, Buf* log) {
    MslJob* job   = xcalloc(1, sizeof *job);
    job->e.in     = in;
    job->msl      = msl;
    job->out      = out;
    const bool ok = wgsl_run(from, entry, in, out, write_all, job, log);
    buf_free(&job->e.types);
    buf_free(&job->e.code);
    vec_free(&job->e.structs);
    vec_free(&job->e.tables);
    free(job);
    return ok;
}
