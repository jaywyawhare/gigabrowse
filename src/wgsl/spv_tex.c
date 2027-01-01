#include "spv.h"

enum { LOD_BIAS = 1, LOD_LEVEL = 2, LOD_GRAD = 4, LOD_OFFSET = 8, LOD_SAMPLE = 0x40 };

typedef struct Image {
    const Type* t;
    u32 var, type, value;
    TypeKind texel;
    u32 coords;
    bool layers;
} Image;

/**
 * Return the code of a format of a storage texture.
 * @param e (Spv*)
 * @param t (const Type*)
 * @return (u32)
 */
static u32 format_of(Spv* e, const Type* t) {
    static const u8 codes[] = {4,  5,  32, 23, 10, 16, 31, 22, 2,  13, 18, 37, 27, 12,
                               17, 36, 26, 7,  33, 24, 3,  35, 25, 6,  30, 21, 1,  0,
                               15, 20, 39, 29, 14, 19, 38, 28, 9,  11, 34, 8};
    const u32 code          = t->texel < ARRAY_LEN(codes) ? codes[t->texel] : 0;
    if (!code)
        wgsl_fail(e->m, e->m->fn->tok, "a storage texture of this format is not possible here");
    const bool basic =
        (code >= 1 && code <= 5) || (code >= 21 && code <= 24) || (code >= 30 && code <= 33);
    if (!basic)
        spv_cap(e, CAP_STORAGE_FORMATS);
    return code;
}

/**
 * Return the type of a texture.
 * @param e (Spv*)
 * @param t (const Type*)
 * @return (u32)
 */
u32 spv_image_type(Spv* e, const Type* t) {
    static const u8 dims[] = {[WGSL_1D] = 0,   [WGSL_2D] = 1,         [WGSL_2D_ARRAY] = 1,
                              [WGSL_CUBE] = 3, [WGSL_CUBE_ARRAY] = 3, [WGSL_3D] = 2};
    const bool storage     = t->kind == TY_STORAGE_TEXTURE;
    const u32 of           = spv_scalar(e, (TypeKind)t->of->kind);
    if (t->kind == TY_EXTERNAL)
        wgsl_fail(e->m, e->m->fn->tok, "an external texture is not possible here");
    if (t->dim == WGSL_1D)
        spv_cap(e, storage ? CAP_IMAGE_1D : CAP_SAMPLED_1D);
    if (t->dim == WGSL_CUBE_ARRAY)
        spv_cap(e, CAP_SAMPLED_CUBE_ARRAY);
    return spv_global(e, OP_TYPE_IMAGE,
                      IDS(of, dims[t->dim], t->depth, tx_layers(t), t->multisampled,
                          storage ? 2 : 1, storage ? format_of(e, t) : 0));
}

/**
 * Return the variable that a texture or sampler is bound to.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
u32 spv_handle(Spv* e, const Expr* x) {
    if (x->kind == EX_NAME && e->locals[x->d->id].var)
        return e->locals[x->d->id].var;
    if (x->kind == EX_NAME && e->shared[x->d->id].base)
        return e->shared[x->d->id].base;
    wgsl_fail(e->m, x->tok, "this texture or sampler is not there here");
}

/**
 * Load a texture.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (Image)
 */
static Image image_of(Spv* e, const Expr* x) {
    const Type* t = x->t->kind == TY_REF ? x->t->of : x->t;
    Image i       = {.t      = t,
                     .var    = spv_handle(e, x),
                     .type   = spv_image_type(e, t),
                     .texel  = (TypeKind)t->of->kind,
                     .coords = (u32)(t->dim == WGSL_1D                              ? 1
                                     : t->dim == WGSL_2D || t->dim == WGSL_2D_ARRAY ? 2
                                                                                    : 3),
                     .layers = tx_layers(t)};
    i.value       = spv_value(e, OP_LOAD, i.type, IDS(i.var));
    return i;
}

/**
 * Put a texture and a sampler together, right before they are used.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param sampler (u32) its variable
 * @return (u32)
 */
static u32 sampled(Spv* e, const Image* i, u32 sampler) {
    const u32 kind = spv_global(e, OP_TYPE_SAMPLER, NULL, 0);
    const u32 both = spv_global(e, OP_TYPE_SAMPLED_IMAGE, IDS(i->type));
    const u32 s    = spv_value(e, OP_LOAD, kind, IDS(sampler));
    return spv_value(e, OP_SAMPLED_IMAGE, both, IDS(i->value, s));
}

/**
 * Take the first numbers of what a texture gives, if fewer than four are wanted.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param t (const Type*) wanted
 * @param value (u32) four numbers
 * @return (u32)
 */
static u32 given(Spv* e, const Image* i, const Type* t, u32 value) {
    return t->kind == TY_VEC
               ? value
               : spv_value(e, OP_COMPOSITE_EXTRACT, spv_scalar(e, i->texel), IDS(value, 0));
}

/**
 * Return the point to sample at, with the layer where there are layers.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param x (const Expr*)
 * @param at (u32*) the next argument
 * @return (u32)
 */
static u32 sample_point(Spv* e, const Image* i, const Expr* x, u32* at) {
    u32 point = spv_expr(e, x->args[(*at)++]);
    if (!i->layers)
        return point;
    const Expr* layer = x->args[(*at)++];
    const u32 n       = spv_convert(e, ty_of(e->m, TY_F32), layer->t, spv_expr(e, layer));
    return spv_value(e, OP_COMPOSITE_CONSTRUCT, spv_vector(e, TY_F32, i->coords + 1),
                     IDS(point, n));
}

/**
 * Keep the point of textureSampleBaseClampToEdge half a texel away from the edges.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param point (u32)
 * @return (u32)
 */
static u32 inside_edges(Spv* e, const Image* i, u32 point) {
    const u32 ints = spv_vector(e, TY_I32, 2), real = spv_vector(e, TY_F32, 2);
    spv_cap(e, CAP_IMAGE_QUERY);
    const u32 size = spv_value(e, OP_QUERY_SIZE_LOD, ints, IDS(i->value, spv_int(e, 0)));
    const u32 side = spv_value(e, OP_S_TO_F, real, IDS(size));
    const u32 half = spv_splat(e, real, spv_float(e, 0.5f), 2);
    const u32 low  = spv_value(e, OP_F_DIV, real, IDS(half, side));
    const u32 one  = spv_splat(e, real, spv_float(e, 1), 2);
    const u32 high = spv_value(e, OP_F_SUB, real, IDS(one, low));
    return spv_ext(e, 43, real, IDS(point, low, high));
}

/**
 * Write the operands that say how a texture is sampled.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @param at (u32) the next argument
 * @param words (u32*) gets the mask and the values
 * @return (u32) how many words, 0: none
 */
static u32 sample_operands(Spv* e, const Expr* x, u32 at, u32* words) {
    const FnOp op = (FnOp)x->fn->op;
    u32 mask = 0, n = 1;
    if (op == FN_TEX_BIAS) {
        mask |= LOD_BIAS;
        words[n++] = spv_expr(e, x->args[at++]);
    } else if (op == FN_TEX_LEVEL) {
        const Expr* level = x->args[at++];
        mask |= LOD_LEVEL;
        words[n++] = spv_convert(e, ty_of(e->m, TY_F32), level->t, spv_expr(e, level));
    } else if (op == FN_TEX_COMPARE_LEVEL || op == FN_TEX_EDGE) {
        mask |= LOD_LEVEL;
        words[n++] = spv_float(e, 0);
    } else if (op == FN_TEX_GRAD) {
        mask |= LOD_GRAD;
        words[n++] = spv_expr(e, x->args[at++]);
        words[n++] = spv_expr(e, x->args[at++]);
    }
    if (at < x->nargs) {
        mask |= LOD_OFFSET;
        words[n++] = spv_constant(e, x->args[at]->t, x->args[at]->v);
    }
    words[0] = mask;
    return mask ? n : 0;
}

/**
 * Write a function that samples or gathers.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 sample(Spv* e, const Expr* x) {
    const FnOp op       = (FnOp)x->fn->op;
    const bool gathers  = op == FN_TEX_GATHER || op == FN_TEX_GATHER_COMPARE;
    const bool compares = op == FN_TEX_COMPARE || op == FN_TEX_COMPARE_LEVEL;
    u32 at              = ty_is_int(x->args[0]->t);
    const u32 component = at ? (u32)x->args[0]->v[0].i & 3 : 0;
    const Image i       = image_of(e, x->args[at++]);
    const u32 sampler   = spv_handle(e, x->args[at++]);
    u32 point           = sample_point(e, &i, x, &at);
    if (op == FN_TEX_EDGE)
        point = inside_edges(e, &i, point);
    u32 words[8] = {0};
    u32 n        = 2;
    if (compares || op == FN_TEX_GATHER_COMPARE)
        words[n++] = spv_expr(e, x->args[at++]);
    else if (op == FN_TEX_GATHER)
        words[n++] = spv_int(e, (i32)component);
    n += sample_operands(e, x, at, words + n);
    words[0] = sampled(e, &i, sampler);
    words[1] = point;
    if (compares)
        return spv_value(e, op == FN_TEX_COMPARE ? OP_SAMPLE_DREF : OP_SAMPLE_DREF_LOD,
                         spv_scalar(e, TY_F32), words, n);
    const u32 four = spv_vector(e, i.texel, 4);
    if (gathers)
        return spv_value(e, op == FN_TEX_GATHER ? OP_IMAGE_GATHER : OP_IMAGE_DREF_GATHER, four,
                         words, n);
    const bool chosen = op == FN_TEX_LEVEL || op == FN_TEX_GRAD || op == FN_TEX_EDGE;
    const u32 value   = spv_value(e, chosen ? OP_SAMPLE_LOD : OP_SAMPLE, four, words, n);
    return given(e, &i, x->t, value);
}

/**
 * Return how many levels a texture has.
 * @param e (Spv*)
 * @param i (const Image*)
 * @return (u32) a u32
 */
static u32 levels_of(Spv* e, const Image* i) {
    spv_cap(e, CAP_IMAGE_QUERY);
    const u32 n = spv_value(e, OP_QUERY_LEVELS, spv_scalar(e, TY_I32), IDS(i->value));
    return spv_value(e, OP_BITCAST, spv_scalar(e, TY_U32), IDS(n));
}

/**
 * Return a level that the texture has.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param x (const Expr*) the level that is asked for
 * @return (u32)
 */
static u32 level_inside(Spv* e, const Image* i, const Expr* x) {
    const u32 u    = spv_scalar(e, TY_U32);
    const u32 at   = spv_convert(e, ty_of(e->m, TY_U32), x->t, spv_expr(e, x));
    const u32 last = spv_value(e, OP_I_SUB, u, IDS(levels_of(e, i), spv_uint(e, 1)));
    return spv_ext(e, 38, u, IDS(at, last));
}

/**
 * Return the size of a level, and the number of layers behind it.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param level (u32) 0 for a texture without levels
 * @param n (u32*) gets how many numbers
 * @return (u32) as u32
 */
static u32 size_of(Spv* e, const Image* i, u32 level, u32* n) {
    const bool cube = i->t->dim == WGSL_CUBE || i->t->dim == WGSL_CUBE_ARRAY;
    *n              = (cube ? 2 : i->coords) + i->layers;
    const u32 ints  = spv_vector(e, TY_I32, *n);
    spv_cap(e, CAP_IMAGE_QUERY);
    const u32 size = level ? spv_value(e, OP_QUERY_SIZE_LOD, ints, IDS(i->value, level))
                           : spv_value(e, OP_QUERY_SIZE, ints, IDS(i->value));
    return spv_value(e, OP_BITCAST, spv_vector(e, TY_U32, *n), IDS(size));
}

/**
 * Return the point of textureLoad or textureStore as unsigned numbers, layer included.
 * @param e (Spv*)
 * @param i (const Image*)
 * @param x (const Expr*)
 * @param at (u32*) the next argument
 * @return (u32)
 */
static u32 texel_point(Spv* e, const Image* i, const Expr* x, u32* at) {
    const Expr* p   = x->args[(*at)++];
    const Type* u   = ty_shape(e->m, p->t, ty_of(e->m, TY_U32));
    const u32 point = spv_convert(e, u, p->t, spv_expr(e, p));
    if (!i->layers)
        return point;
    const Expr* l   = x->args[(*at)++];
    const u32 layer = spv_convert(e, ty_of(e->m, TY_U32), l->t, spv_expr(e, l));
    return spv_value(e, OP_COMPOSITE_CONSTRUCT, spv_vector(e, TY_U32, i->coords + 1),
                     IDS(point, layer));
}

/**
 * Write textureLoad: a point outside reads a texel at the edge.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 load(Spv* e, const Expr* x) {
    const Image i      = image_of(e, x->args[0]);
    const bool storage = i.t->kind == TY_STORAGE_TEXTURE;
    const bool many    = i.t->multisampled;
    const u32 u        = spv_scalar(e, TY_U32);
    u32 at = 1, n = 0;
    u32 point = texel_point(e, &i, x, &at);
    u32 level = 0, which = 0;
    if (!storage && !many)
        level = level_inside(e, &i, x->args[at]);
    if (many) {
        const Expr* s = x->args[at];
        const u32 k   = spv_convert(e, ty_of(e->m, TY_U32), s->t, spv_expr(e, s));
        const u32 all = spv_value(e, OP_QUERY_SAMPLES, spv_scalar(e, TY_I32), IDS(i.value));
        const u32 last =
            spv_value(e, OP_I_SUB, u, IDS(spv_value(e, OP_BITCAST, u, IDS(all)), spv_uint(e, 1)));
        which = spv_ext(e, 38, u, IDS(k, last));
    }
    const u32 size = size_of(e, &i, level, &n);
    const u32 uv   = spv_vector(e, TY_U32, n);
    const u32 one  = spv_splat(e, uv, spv_uint(e, 1), n);
    const u32 last = spv_value(e, OP_I_SUB, uv, IDS(size, one));
    point          = spv_ext(e, 38, uv, IDS(point, last));
    const u32 four = spv_vector(e, i.texel, 4);
    u32 value;
    if (storage)
        value = spv_value(e, OP_IMAGE_READ, four, IDS(i.value, point));
    else
        value = spv_value(e, OP_IMAGE_FETCH, four,
                          IDS(i.value, point, many ? LOD_SAMPLE : LOD_LEVEL, many ? which : level));
    return given(e, &i, x->t, value);
}

/**
 * Write textureStore: a point outside writes nothing.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 store(Spv* e, const Expr* x) {
    const Image i = image_of(e, x->args[0]);
    u32 at = 1, n = 0;
    const u32 point = texel_point(e, &i, x, &at);
    const u32 value = spv_expr(e, x->args[at]);
    const u32 size  = size_of(e, &i, 0, &n);
    const u32 truth = spv_vector(e, TY_BOOL, n);
    u32 in          = spv_value(e, OP_U_LESS, truth, IDS(point, size));
    if (n > 1)
        in = spv_value(e, OP_ALL, spv_scalar(e, TY_BOOL), IDS(in));
    const u32 yes = spv_new(e), end = spv_new(e);
    spv_code(e, OP_SELECTION_MERGE, IDS(end, 0));
    spv_code(e, OP_BRANCH_IF, IDS(in, yes, end));
    spv_label(e, yes);
    spv_code(e, OP_IMAGE_WRITE, IDS(i.value, point, value));
    spv_branch(e, end);
    spv_label(e, end);
    return 0;
}

/**
 * Write the size of a texture and how many layers, levels or samples it has.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 query(Spv* e, const Expr* x) {
    const Image i      = image_of(e, x->args[0]);
    const bool storage = i.t->kind == TY_STORAGE_TEXTURE;
    const u32 u        = spv_scalar(e, TY_U32);
    const FnOp op      = (FnOp)x->fn->op;
    u32 n = 0, level = 0;
    if (op == FN_TEX_LEVELS)
        return levels_of(e, &i);
    if (op == FN_TEX_SAMPLES) {
        spv_cap(e, CAP_IMAGE_QUERY);
        const u32 all = spv_value(e, OP_QUERY_SAMPLES, spv_scalar(e, TY_I32), IDS(i.value));
        return spv_value(e, OP_BITCAST, u, IDS(all));
    }
    if (!storage && !i.t->multisampled)
        level = x->nargs == 2 ? level_inside(e, &i, x->args[1]) : spv_uint(e, 0);
    const u32 size = size_of(e, &i, level, &n);
    if (op == FN_TEX_LAYERS)
        return spv_value(e, OP_COMPOSITE_EXTRACT, u, IDS(size, n - 1));
    const u32 want = x->t->kind == TY_VEC ? x->t->n : 1;
    if (want == n)
        return size;
    if (want == 1)
        return spv_value(e, OP_COMPOSITE_EXTRACT, u, IDS(size, 0));
    u32 words[5] = {size, size, 0, 1, 2};
    return spv_value(e, OP_VECTOR_SHUFFLE, spv_vector(e, TY_U32, want), words, want + 2);
}

/**
 * Write a function on a texture.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
u32 spv_texture(Spv* e, const Expr* x) {
    switch ((FnOp)x->fn->op) {
    case FN_TEX_DIMENSIONS:
    case FN_TEX_LAYERS:
    case FN_TEX_LEVELS:
    case FN_TEX_SAMPLES:
        return query(e, x);
    case FN_TEX_LOAD:
        return load(e, x);
    case FN_TEX_STORE:
        return store(e, x);
    default:
        return sample(e, x);
    }
}
