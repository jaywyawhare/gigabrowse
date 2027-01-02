#include "spv.h"

typedef struct SpvJob {
    Spv e;
    Buf* out;
} SpvJob;

/**
 * Make a variable of the module that the program declares.
 * @param e (Spv*)
 * @param sc (u32) where it is
 * @param type (u32) of what it holds
 * @param init (u32) 0: none
 * @return (u32)
 */
static u32 module_variable(Spv* e, u32 sc, u32 type, u32 init) {
    const u32 pointer = spv_pointer(e, sc, type);
    const u32 id      = spv_new(e);
    if (init)
        spv_put(&e->globals, OP_VARIABLE, IDS(pointer, id, sc, init));
    else
        spv_put(&e->globals, OP_VARIABLE, IDS(pointer, id, sc));
    vec_push(&e->iface, id);
    return id;
}

/**
 * Say which number a bound variable has, and note what kind of thing it is.
 * @param e (Spv*)
 * @param d (const Decl*)
 * @param id (u32)
 * @param kind (WgslDescriptor)
 * @return (void)
 */
static void bind(Spv* e, const Decl* d, u32 id, WgslDescriptor kind) {
    static const u16 base[] = {[WGSL_DESC_UNIFORM] = 0,
                               [WGSL_DESC_STORAGE] = 0,
                               [WGSL_DESC_TEXTURE] = WGSL_VK_TEXTURE,
                               [WGSL_DESC_IMAGE]   = WGSL_VK_TEXTURE,
                               [WGSL_DESC_SAMPLER] = WGSL_VK_SAMPLER};
    size_t i                = 0;
    while (i < e->in->nslots &&
           (e->in->slots[i].group != d->group || e->in->slots[i].binding != d->binding))
        i++;
    if (i == e->in->nslots)
        wgsl_fail(e->m, d->tok, "this variable is not in the layout of the pipeline");
    if (e->out->ndesc >= WGSL_DESCS)
        wgsl_fail(e->m, d->tok, "this shader uses too many bindings");
    const u32 number =
        (e->stage == WGSL_FRAGMENT ? WGSL_VK_STAGE : 0) + base[kind] + e->in->slots[i].slot;
    spv_decorate(e, id, DEC_SET, IDS(0));
    spv_decorate(e, id, DEC_BINDING, IDS(number));
    e->out->desc[e->out->ndesc++] = (WgslDesc){(u16)number, (u16)kind};
}

/**
 * Declare the memory of a buffer: one block, which wraps what cannot be a block itself.
 * @param e (Spv*)
 * @param d (const Decl*)
 * @return (void)
 */
static void buffer(Spv* e, const Decl* d) {
    const bool own  = d->t->kind == TY_STRUCT && d->t->endless;
    const bool read = d->space == SP_STORAGE && d->access == WGSL_READ;
    const u32 sc    = d->space == SP_UNIFORM ? SC_UNIFORM : SC_BUFFER;
    u32 block       = 0;
    if (own) {
        block = spv_struct(e, d->t, true, true);
    } else {
        const u32 inner = spv_type(e, d->t, true);
        block           = spv_new(e);
        spv_put(&e->globals, OP_TYPE_STRUCT, IDS(block, inner));
        spv_put(&e->decor, OP_MEMBER_DECORATE, IDS(block, 0, DEC_OFFSET, 0));
        const Type* t = d->t;
        while (t->kind == TY_ARRAY)
            t = t->of;
        if (t->kind == TY_MAT) {
            spv_put(&e->decor, OP_MEMBER_DECORATE, IDS(block, 0, DEC_COL_MAJOR));
            spv_put(&e->decor, OP_MEMBER_DECORATE,
                    IDS(block, 0, DEC_MATRIX_STRIDE, (u32)(t->size / (u64)t->n)));
        }
        spv_decorate(e, block, DEC_BLOCK, NULL, 0);
    }
    const u32 id = module_variable(e, sc, block, 0);
    bind(e, d, id, sc == SC_UNIFORM ? WGSL_DESC_UNIFORM : WGSL_DESC_STORAGE);
    if (read)
        spv_decorate(e, id, DEC_NON_WRITABLE, NULL, 0);
    SpRef* r = &e->shared[d->id];
    *r = (SpRef){.base = id, .sc = (u8)sc, .laid = true, .wrapped = !own, .t = d->t, .root = d->t};
    if (!own)
        r->idx[r->n++] = spv_uint(e, 0);
}

/**
 * Declare a texture or sampler.
 * @param e (Spv*)
 * @param d (const Decl*)
 * @return (void)
 */
static void handle(Spv* e, const Decl* d) {
    const bool sampler = d->t->kind == TY_SAMPLER;
    const bool image   = d->t->kind == TY_STORAGE_TEXTURE;
    const u32 type = sampler ? spv_global(e, OP_TYPE_SAMPLER, NULL, 0) : spv_image_type(e, d->t);
    const u32 id   = module_variable(e, SC_CONSTANT, type, 0);
    bind(e, d, id, sampler ? WGSL_DESC_SAMPLER : image ? WGSL_DESC_IMAGE : WGSL_DESC_TEXTURE);
    if (image && !(d->t->access & WGSL_WRITE))
        spv_decorate(e, id, DEC_NON_WRITABLE, NULL, 0);
    if (image && !(d->t->access & WGSL_READ))
        spv_decorate(e, id, DEC_NON_READABLE, NULL, 0);
    e->shared[d->id] = (SpRef){.base = id, .sc = SC_CONSTANT, .t = d->t, .root = d->t};
}

/**
 * Declare the variables that the entry point and its functions use.
 * @param e (Spv*)
 * @return (void)
 */
static void variables(Spv* e) {
    const Decls* vars = &e->m->vars;
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->kind != D_VAR)
            continue;
        if (d->space == SP_UNIFORM || d->space == SP_STORAGE) {
            buffer(e, d);
        } else if (d->space == SP_HANDLE) {
            handle(e, d);
        } else {
            const u32 sc     = d->space == SP_WORKGROUP ? SC_WORKGROUP : SC_PRIVATE;
            const u32 type   = spv_type(e, d->t, false);
            const u32 init   = sc == SC_WORKGROUP ? spv_zero(e, type) : 0;
            const u32 id     = module_variable(e, sc, type, init);
            e->shared[d->id] = (SpRef){.base = id, .sc = (u8)sc, .t = d->t, .root = d->t};
        }
    }
}

/**
 * Give the private variables what they begin with.
 * @param e (Spv*)
 * @return (void)
 */
static void begin_private(Spv* e) {
    const Decls* vars = &e->m->vars;
    spv_code(e, OP_STORE, IDS(e->turns, spv_uint(e, 0)));
    for (size_t i = 0; i < vars->n; i++) {
        const Decl* d = vars->p[i];
        if (d->kind != D_VAR || d->space != SP_PRIVATE)
            continue;
        const u32 value = d->init ? spv_expr(e, d->init) : spv_zero(e, spv_type(e, d->t, false));
        spv_code(e, OP_STORE, IDS(e->shared[d->id].base, value));
    }
}

/**
 * Return the builtin of SPIR-V that a builtin of the language is.
 * @param name (const char*)
 * @param stage (u8)
 * @param out (bool)
 * @return (u32)
 */
static u32 builtin_of(const char* name, u8 stage, bool out) {
    static const struct {
        const char* name;
        u32 built;
    } table[] = {{"vertex_index", BUILT_VERTEX_INDEX},
                 {"instance_index", BUILT_INSTANCE_INDEX},
                 {"clip_distances", BUILT_CLIP_DISTANCE},
                 {"front_facing", BUILT_FRONT_FACING},
                 {"sample_index", BUILT_SAMPLE_ID},
                 {"sample_mask", BUILT_SAMPLE_MASK},
                 {"frag_depth", BUILT_FRAG_DEPTH},
                 {"local_invocation_id", BUILT_LOCAL_ID},
                 {"local_invocation_index", BUILT_LOCAL_INDEX},
                 {"global_invocation_id", BUILT_GLOBAL_ID},
                 {"workgroup_id", BUILT_WORKGROUP_ID},
                 {"num_workgroups", BUILT_NUM_WORKGROUPS}};

    UNUSED(out);
    if (!strcmp(name, "position"))
        return stage == WGSL_FRAGMENT ? BUILT_FRAG_COORD : BUILT_POSITION;
    for (size_t i = 0; i < ARRAY_LEN(table); i++)
        if (!strcmp(table[i].name, name))
            return table[i].built;
    return BUILT_POSITION;
}

/**
 * Say how a location is blended between vertices.
 * @param e (Spv*)
 * @param id (u32)
 * @param a (const Attrs*)
 * @return (void)
 */
static void interpolation(Spv* e, u32 id, const Attrs* a) {
    if (SAME(a->interpolation, "flat")) {
        spv_decorate(e, id, DEC_FLAT, NULL, 0);
        return;
    }
    if (SAME(a->interpolation, "linear"))
        spv_decorate(e, id, DEC_NO_PERSPECTIVE, NULL, 0);
    if (SAME(a->sampling, "centroid"))
        spv_decorate(e, id, DEC_CENTROID, NULL, 0);
    if (SAME(a->sampling, "sample")) {
        spv_cap(e, CAP_SAMPLE_SHADING);
        spv_decorate(e, id, DEC_SAMPLE, NULL, 0);
    }
}

/**
 * Declare the variable of one input or output.
 * @param e (Spv*)
 * @param io (const Io*)
 * @param out (bool)
 * @return (u32)
 */
static u32 io_variable(Spv* e, const Io* io, bool out) {
    const u32 sc    = out ? SC_OUTPUT : SC_INPUT;
    const bool mask = io->builtin && !strcmp(io->builtin->name, "sample_mask");
    const u32 type  = mask ? spv_array(e, spv_scalar(e, TY_U32), 1, 0) : spv_type(e, io->t, false);
    const u32 id    = module_variable(e, sc, type, 0);
    if (!io->builtin) {
        spv_decorate(e, id, DEC_LOCATION, IDS(io->location));
        if (e->stage == WGSL_FRAGMENT && out && io->a->blend_src)
            spv_decorate(e, id, DEC_INDEX, IDS((u32)io->a->blend_src->v[0].i));
        if (e->stage == (out ? WGSL_VERTEX : WGSL_FRAGMENT))
            interpolation(e, id, io->a);
        return id;
    }
    const u32 built = builtin_of(io->builtin->name, e->stage, out);
    spv_decorate(e, id, DEC_BUILTIN, IDS(built));
    if (built == BUILT_CLIP_DISTANCE)
        spv_cap(e, CAP_CLIP_DISTANCE);
    if (built == BUILT_SAMPLE_ID)
        spv_cap(e, CAP_SAMPLE_SHADING);
    if (e->stage == WGSL_FRAGMENT && !out && (built == BUILT_SAMPLE_ID || mask))
        spv_decorate(e, id, DEC_FLAT, NULL, 0);
    if (out && io->a->invariant)
        spv_decorate(e, id, DEC_INVARIANT, NULL, 0);
    return id;
}

/**
 * Read one input into the place of a parameter.
 * @param e (Spv*)
 * @param io (const Io*)
 * @return (u32) its value
 */
static u32 input(Spv* e, const Io* io) {
    const u32 id   = io_variable(e, io, false);
    const u32 type = spv_type(e, io->t, false);
    if (!io->builtin || strcmp(io->builtin->name, "sample_mask"))
        return spv_value(e, OP_LOAD, type, IDS(id));
    const u32 at =
        spv_value(e, OP_ACCESS_CHAIN, spv_pointer(e, SC_INPUT, type), IDS(id, spv_uint(e, 0)));
    return spv_value(e, OP_LOAD, type, IDS(at));
}

/**
 * Read all inputs, and put structs together from them.
 * @param e (Spv*)
 * @param ios (const Ios*)
 * @param words (u32*) gets the value of each parameter
 * @return (void)
 */
static void arguments(Spv* e, const Ios* ios, u32* words) {
    const Decl* d = e->m->fn;
    for (u32 p = 0; p < d->nparams; p++) {
        const Type* t = d->params[p]->t;
        if (t->kind != TY_STRUCT) {
            for (size_t i = 0; i < ios->n; i++)
                if (ios->p[i].param == (i32)p)
                    words[p] = input(e, &ios->p[i]);
            continue;
        }
        const u32 type = spv_type(e, t, false);
        const u32 var  = spv_variable(e, type);
        for (size_t i = 0; i < ios->n; i++) {
            const Io* io = &ios->p[i];
            if (io->param != (i32)p)
                continue;
            const u32 value = input(e, io);
            const u32 at    = spv_value(e, OP_ACCESS_CHAIN,
                                        spv_pointer(e, SC_FUNCTION, spv_type(e, io->t, false)),
                                        IDS(var, spv_uint(e, (u32)io->member)));
            spv_code(e, OP_STORE, IDS(at, value));
        }
        words[p] = spv_value(e, OP_LOAD, type, IDS(var));
    }
}

/**
 * Declare the block of push constants: the depths that may be given.
 * @param e (Spv*)
 * @return (void)
 */
static void depth_range(Spv* e) {
    const u32 f     = spv_scalar(e, TY_F32);
    const u32 block = spv_new(e);
    spv_put(&e->globals, OP_TYPE_STRUCT, IDS(block, f, f));
    spv_put(&e->decor, OP_MEMBER_DECORATE, IDS(block, 0, DEC_OFFSET, 0));
    spv_put(&e->decor, OP_MEMBER_DECORATE, IDS(block, 1, DEC_OFFSET, 4));
    spv_decorate(e, block, DEC_BLOCK, NULL, 0);
    e->push = module_variable(e, SC_PUSH, block, 0);
}

/**
 * Keep a depth that the shader gives inside the range of the viewport.
 * @param e (Spv*)
 * @param value (u32)
 * @return (u32)
 */
static u32 depth_inside(Spv* e, u32 value) {
    const u32 f = spv_scalar(e, TY_F32);
    u32 ends[2];
    depth_range(e);
    for (u32 i = 0; i < 2; i++) {
        const u32 at =
            spv_value(e, OP_ACCESS_CHAIN, spv_pointer(e, SC_PUSH, f), IDS(e->push, spv_uint(e, i)));
        ends[i] = spv_value(e, OP_LOAD, f, IDS(at));
    }
    return spv_ext(e, 43, f, IDS(value, ends[0], ends[1]));
}

/**
 * Write one output.
 * @param e (Spv*)
 * @param io (const Io*)
 * @param value (u32)
 * @return (void)
 */
static void output(Spv* e, const Io* io, u32 value) {
    const u32 id     = io_variable(e, io, true);
    const char* name = io->builtin ? io->builtin->name : "";
    if (!strcmp(name, "frag_depth"))
        value = depth_inside(e, value);
    if (!strcmp(name, "sample_mask")) {
        const u32 u = spv_scalar(e, TY_U32);
        value       = spv_value(e, OP_BIT_AND, u, IDS(value, spv_uint(e, e->in->mask)));
        const u32 at =
            spv_value(e, OP_ACCESS_CHAIN, spv_pointer(e, SC_OUTPUT, u), IDS(id, spv_uint(e, 0)));
        spv_code(e, OP_STORE, IDS(at, value));
        return;
    }
    spv_code(e, OP_STORE, IDS(id, value));
}

/**
 * Tell whether an output is written: colors only if the pipeline has a target for them.
 * @param e (const Spv*)
 * @param io (const Io*)
 * @return (bool)
 */
static bool wanted(const Spv* e, const Io* io) {
    return io->param < 0 && (io->builtin || e->stage != WGSL_FRAGMENT ||
                             (io->location < WGSL_OUTPUTS && e->in->colors >> io->location & 1));
}

/**
 * Write what the pipeline gives besides what the shader gives.
 * @param e (Spv*)
 * @param ios (const Ios*)
 * @return (void)
 */
static void extras(Spv* e, const Ios* ios) {
    bool own_mask = false;
    for (size_t i = 0; i < ios->n; i++)
        own_mask |= ios->p[i].param < 0 && ios->p[i].builtin &&
                    !strcmp(ios->p[i].builtin->name, "sample_mask");
    if (e->stage == WGSL_FRAGMENT && e->in->mask != UINT32_MAX && !own_mask) {
        const u32 u     = spv_scalar(e, TY_U32);
        const u32 array = spv_array(e, u, 1, 0);
        const u32 id    = module_variable(e, SC_OUTPUT, array, 0);
        spv_decorate(e, id, DEC_BUILTIN, IDS(BUILT_SAMPLE_MASK));
        const u32 at =
            spv_value(e, OP_ACCESS_CHAIN, spv_pointer(e, SC_OUTPUT, u), IDS(id, spv_uint(e, 0)));
        spv_code(e, OP_STORE, IDS(at, spv_uint(e, e->in->mask)));
    }
    if (e->stage == WGSL_VERTEX && e->in->points) {
        const u32 id = module_variable(e, SC_OUTPUT, spv_scalar(e, TY_F32), 0);
        spv_decorate(e, id, DEC_BUILTIN, IDS(BUILT_POINT_SIZE));
        spv_code(e, OP_STORE, IDS(id, spv_float(e, 1)));
    }
}

/**
 * Write the entry point: it reads the inputs, calls the shader's function and writes the outputs.
 * @param e (Spv*)
 * @param id (u32) of the function
 * @return (void)
 */
static void entry_function(Spv* e, u32 id) {
    const Decl* d     = e->m->fn;
    const Ios* ios    = &e->m->ios;
    const u32 nothing = spv_scalar(e, TY_VOID);
    const u32 result  = d->gives ? spv_type(e, d->gives, false) : nothing;
    u32* words        = arena_array(&e->m->mem, u32, (size_t)d->nparams + 1);
    SpParam* none     = arena_array(&e->m->mem, SpParam, (size_t)d->nparams + 1);
    memset(none, 0, ((size_t)d->nparams + 1) * sizeof *none);
    memset(e->locals, 0, ((size_t)e->m->ids + 1) * sizeof *e->locals);
    e->vars.n = e->body.n = 0;
    e->dead               = false;
    e->turns              = module_variable(e, SC_PRIVATE, spv_scalar(e, TY_U32), 0);
    begin_private(e);
    arguments(e, ios, words + 1);
    words[0]        = spv_function(e, d, none);
    const u32 value = spv_value(e, OP_FUNCTION_CALL, result, words, (size_t)d->nparams + 1);
    for (size_t i = 0; i < ios->n; i++) {
        const Io* io = &ios->p[i];
        if (!wanted(e, io))
            continue;
        const u32 part = io->member < 0
                             ? value
                             : spv_value(e, OP_COMPOSITE_EXTRACT, spv_type(e, io->t, false),
                                         IDS(value, (u32)io->member));
        output(e, io, part);
    }
    extras(e, ios);
    spv_code(e, OP_RETURN, NULL, 0);
    const u32 type  = spv_global(e, OP_TYPE_FUNCTION, IDS(nothing));
    const u32 label = spv_new(e);
    spv_put(&e->funcs, OP_FUNCTION, IDS(nothing, id, 0, type));
    spv_put(&e->funcs, OP_LABEL, IDS(label));
    for (size_t i = 0; i < e->vars.n; i++)
        vec_push(&e->funcs, e->vars.p[i]);
    for (size_t i = 0; i < e->body.n; i++)
        vec_push(&e->funcs, e->body.p[i]);
    spv_put(&e->funcs, OP_FUNCTION_END, NULL, 0);
}

/**
 * Write the parts of the module that come before its types.
 * @param e (Spv*)
 * @param main_id (u32)
 * @param out (const WgslEmitOut*)
 * @return (void)
 */
static void head(Spv* e, u32 main_id, const WgslEmitOut* out) {
    static const u32 library[] = {0x4C534C47, 0x6474732E, 0x3035342E, 0};
    static const u32 name[]    = {0x6E69616D, 0};
    static const u32 models[]  = {0, 4, 5};
    Words words                = {0};
    vec_push(&words, e->glsl);
    for (size_t i = 0; i < ARRAY_LEN(library); i++)
        vec_push(&words, library[i]);
    spv_put(&e->head, OP_EXT_INST_IMPORT, words.p, words.n);
    spv_put(&e->head, OP_MEMORY_MODEL, IDS(0, 1));
    words.n = 0;
    vec_push(&words, models[e->stage]);
    vec_push(&words, main_id);
    for (size_t i = 0; i < ARRAY_LEN(name); i++)
        vec_push(&words, name[i]);
    for (size_t i = 0; i < e->iface.n; i++)
        vec_push(&words, e->iface.p[i]);
    spv_put(&e->head, OP_ENTRY_POINT, words.p, words.n);
    vec_free(&words);
    if (e->stage == WGSL_FRAGMENT)
        spv_put(&e->head, OP_EXECUTION_MODE, IDS(main_id, 7));
    if (e->stage == WGSL_FRAGMENT && e->push)
        spv_put(&e->head, OP_EXECUTION_MODE, IDS(main_id, 12));
    if (e->stage == WGSL_COMPUTE)
        spv_put(&e->head, OP_EXECUTION_MODE,
                IDS(main_id, 17, out->workgroup[0], out->workgroup[1], out->workgroup[2]));
}

/**
 * Put the sections of the module one after the other.
 * @param e (const Spv*)
 * @param out (Buf*)
 * @return (void)
 */
static void assemble(const Spv* e, Buf* out) {
    const u32 header[] = {0x07230203, 0x00010600, 0, e->ids + 1, 0};
    const Words* all[] = {&e->caps, &e->head, &e->decor, &e->globals, &e->funcs};
    buf_put(out, header, sizeof header);
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (all[i]->n)
            buf_put(out, all[i]->p, all[i]->n * sizeof *all[i]->p);
}

/**
 * Write everything.
 * @param m (WgslModule*) ready to be written
 * @param entry (const WgslEntry*)
 * @param ud (void*) SpvJob
 * @return (void)
 */
static void write_all(WgslModule* m, const WgslEntry* entry, void* ud) {
    SpvJob* job = ud;
    Spv* e      = &job->e;
    e->m        = m;
    e->stage    = entry->stage;
    e->locals   = arena_array(&m->mem, SpLocal, (size_t)m->ids + 1);
    e->shared   = arena_array(&m->mem, SpRef, (size_t)m->ids + 1);
    memset(e->shared, 0, ((size_t)m->ids + 1) * sizeof *e->shared);
    spv_cap(e, CAP_SHADER);
    e->glsl = spv_new(e);
    variables(e);
    const u32 main_id = spv_new(e);
    entry_function(e, main_id);
    for (size_t i = 0; i < e->made.n && !e->cut; i++) {
        const SpFunction f = e->made.p[i];
        spv_write_function(e, &f);
    }
    if (e->cut)
        wgsl_fail(m, m->fn->tok, "this shader is too long");
    head(e, main_id, e->out);
    const Words* all[] = {&e->caps, &e->head, &e->decor, &e->globals, &e->funcs};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (!spv_whole(all[i]))
            wgsl_fail(m, m->fn->tok, "this shader has an instruction too long for SPIR-V");
    assemble(e, job->out);
}

/**
 * Write one entry point as SPIR-V.
 * @param from (const WgslModule*)
 * @param entry (const WgslEntry*)
 * @param in (const WgslEmitIn*)
 * @param spirv (Buf*)
 * @param out (WgslEmitOut*)
 * @param log (Buf*)
 * @return (bool)
 */
bool wgsl_spirv(const WgslModule* from, const WgslEntry* entry, const WgslEmitIn* in, Buf* spirv,
                WgslEmitOut* out, Buf* log) {
    SpvJob* job   = xcalloc(1, sizeof *job);
    Spv* e        = &job->e;
    e->in         = in;
    e->out        = out;
    job->out      = spirv;
    const bool ok = wgsl_run(from, entry, in, out, write_all, job, log);
    Words* all[]  = {&e->caps,  &e->names, &e->decor, &e->globals,
                     &e->funcs, &e->head,  &e->vars,  &e->body};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        vec_free(all[i]);
    map_free(&e->seen);
    vec_free(&e->structs);
    vec_free(&e->made);
    vec_free(&e->iface);
    free(job);
    return ok;
}
