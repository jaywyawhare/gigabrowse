#include "spv.h"

/**
 * Append one instruction to a section. One too long to say its length leaves a word of no length,
 * which spv_whole finds.
 * @param to (Words*)
 * @param op (u32)
 * @param words (const u32*) its operands
 * @param n (size_t)
 * @return (void)
 */
void spv_put(Words* to, u32 op, const u32* words, size_t n) {
    if (n >= UINT16_MAX) {
        vec_push(to, 0);
        return;
    }
    vec_push(to, (u32)(n + 1) << 16 | op);
    for (size_t i = 0; i < n; i++)
        vec_push(to, words[i]);
}

/**
 * Tell whether every instruction of a section could say its length.
 * @param of (const Words*)
 * @return (bool)
 */
bool spv_whole(const Words* of) {
    for (size_t at = 0; at < of->n; at += of->p[at] >> 16)
        if (!(of->p[at] >> 16))
            return false;
    return true;
}

/**
 * Tell whether a value is a constant, which every function can name.
 * @param e (const Spv*)
 * @param id (u32)
 * @return (bool)
 */
bool spv_known(const Spv* e, u32 id) {
    const u32 key[2] = {0x6B, id};
    return map_has(&e->seen, str_n((const char*)key, sizeof key));
}

/**
 * Return a number that nothing has.
 * @param e (Spv*)
 * @return (u32)
 */
u32 spv_new(Spv* e) { return ++e->ids; }

/**
 * Note something that the program needs of the chip.
 * @param e (Spv*)
 * @param cap (u32)
 * @return (void)
 */
void spv_cap(Spv* e, u32 cap) {
    for (size_t i = 1; i < e->caps.n; i += 2)
        if (e->caps.p[i] == cap)
            return;
    spv_put(&e->caps, OP_CAPABILITY, IDS(cap));
}

/**
 * Append one instruction to the function that is being written.
 * @param e (Spv*)
 * @param op (u32)
 * @param words (const u32*)
 * @param n (size_t)
 * @return (void)
 */
void spv_code(Spv* e, u32 op, const u32* words, size_t n) {
    e->cut |= e->body.n + e->funcs.n + e->globals.n > SPV_WORDS_MAX;
    if (!e->cut)
        spv_put(&e->body, op, words, n);
}

/**
 * Append an instruction that gives a value, and return its number.
 * @param e (Spv*)
 * @param op (u32)
 * @param type (u32)
 * @param words (const u32*) the operands
 * @param n (size_t)
 * @return (u32)
 */
u32 spv_value(Spv* e, u32 op, u32 type, const u32* words, size_t n) {
    u32 all[SPV_OPERANDS];
    const u32 id = spv_new(e);
    if (n > SPV_OPERANDS - 2)
        wgsl_fail(e->m, e->m->fn->tok, "too many values at once");
    all[0] = type;
    all[1] = id;
    if (n)
        memcpy(all + 2, words, n * sizeof *words);
    spv_code(e, op, all, n + 2);
    return id;
}

/**
 * Begin a block.
 * @param e (Spv*)
 * @param label (u32)
 * @return (void)
 */
void spv_label(Spv* e, u32 label) {
    spv_code(e, OP_LABEL, IDS(label));
    e->dead = false;
}

/**
 * End the block with a jump, unless it has ended.
 * @param e (Spv*)
 * @param label (u32)
 * @return (void)
 */
void spv_branch(Spv* e, u32 label) {
    if (!e->dead)
        spv_code(e, OP_BRANCH, IDS(label));
    e->dead = true;
}

/**
 * Say something about an object.
 * @param e (Spv*)
 * @param id (u32)
 * @param what (u32)
 * @param words (const u32*)
 * @param n (size_t)
 * @return (void)
 */
void spv_decorate(Spv* e, u32 id, u32 what, const u32* words, size_t n) {
    u32 all[4] = {id, what};
    if (n)
        memcpy(all + 2, words, n * sizeof *words);
    spv_put(&e->decor, OP_DECORATE, all, n + 2);
}

/**
 * Return the type or constant that an instruction makes; each one is made once.
 * @param e (Spv*)
 * @param op (u32) a constant has its type first, a type has none
 * @param words (const u32*) the operands without the result
 * @param n (size_t)
 * @return (u32)
 */
u32 spv_global(Spv* e, u32 op, const u32* words, size_t n) {
    const bool typed = op >= OP_CONSTANT_TRUE && op <= OP_CONSTANT_NULL;
    Words key        = {0};
    spv_put(&key, op, words, n);
    const Str k = {(const char*)key.p, key.n * sizeof *key.p};
    u32 id      = (u32)(uintptr_t)map_get(&e->seen, k);
    if (!id) {
        id = spv_new(e);
        map_set(&e->seen, k, (void*)(uintptr_t)id);
        if (n + 1 >= UINT16_MAX) {
            vec_push(&e->globals, 0);
        } else {
            vec_push(&e->globals, (u32)(n + 2) << 16 | op);
            if (typed)
                vec_push(&e->globals, words[0]);
            vec_push(&e->globals, id);
            for (size_t i = typed; i < n; i++)
                vec_push(&e->globals, words[i]);
        }
        if (typed)
            map_set(&e->seen, str_n((const char*)(const u32[]){0x6B, id}, 8), e);
    }
    vec_free(&key);
    return id;
}

/**
 * Call a function of the standard library of the shading language.
 * @param e (Spv*)
 * @param fn (u32)
 * @param type (u32)
 * @param words (const u32*)
 * @param n (size_t) at most 3
 * @return (u32)
 */
u32 spv_ext(Spv* e, u32 fn, u32 type, const u32* words, size_t n) {
    u32 all[5] = {e->glsl, fn};
    memcpy(all + 2, words, MIN(n, 3) * sizeof *words);
    return spv_value(e, OP_EXT_INST, type, all, MIN(n, 3) + 2);
}

/**
 * Return a number type or bool.
 * @param e (Spv*)
 * @param k (TypeKind)
 * @return (u32)
 */
u32 spv_scalar(Spv* e, TypeKind k) {
    if (k == TY_BOOL)
        return spv_global(e, OP_TYPE_BOOL, NULL, 0);
    if (k == TY_F32)
        return spv_global(e, OP_TYPE_FLOAT, IDS(32));
    if (k == TY_VOID)
        return spv_global(e, OP_TYPE_VOID, NULL, 0);
    if (k != TY_I32 && k != TY_U32)
        wgsl_fail(e->m, e->m->fn->tok, "a number of this kind is not possible here");
    return spv_global(e, OP_TYPE_INT, IDS(32, k == TY_I32));
}

/**
 * Return a vector type, or the number type for one.
 * @param e (Spv*)
 * @param k (TypeKind)
 * @param n (u32)
 * @return (u32)
 */
u32 spv_vector(Spv* e, TypeKind k, u32 n) {
    const u32 of = spv_scalar(e, k);
    return n < 2 ? of : spv_global(e, OP_TYPE_VECTOR, IDS(of, n));
}

/**
 * Return an array type; one with a stride is another type than one without.
 * @param e (Spv*)
 * @param of (u32)
 * @param count (u32) 0: as long as the memory
 * @param stride (u32) 0: not in memory that has a layout
 * @return (u32)
 */
u32 spv_array(Spv* e, u32 of, u32 count, u32 stride) {
    const u32 len    = count ? spv_uint(e, count) : 0;
    const u32 key[4] = {0xA77A11u, of, count, stride};
    const Str k      = {(const char*)key, sizeof key};
    u32 id           = (u32)(uintptr_t)map_get(&e->seen, k);
    if (id)
        return id;
    id = spv_new(e);
    map_set(&e->seen, k, (void*)(uintptr_t)id);
    if (count)
        spv_put(&e->globals, OP_TYPE_ARRAY, IDS(id, of, len));
    else
        spv_put(&e->globals, OP_TYPE_RUNTIME_ARRAY, IDS(id, of));
    if (stride)
        spv_decorate(e, id, DEC_ARRAY_STRIDE, IDS(stride));
    return id;
}

/**
 * Say where a member of a struct with a layout is.
 * @param e (Spv*)
 * @param id (u32) of the struct
 * @param i (u32)
 * @param at (u32) offset
 * @param t (const Type*) of the member
 * @return (void)
 */
static void place_member(Spv* e, u32 id, u32 i, u32 at, const Type* t) {
    spv_put(&e->decor, OP_MEMBER_DECORATE, IDS(id, i, DEC_OFFSET, at));
    while (t->kind == TY_ARRAY)
        t = t->of;
    if (t->kind != TY_MAT)
        return;
    spv_put(&e->decor, OP_MEMBER_DECORATE, IDS(id, i, DEC_COL_MAJOR));
    spv_put(&e->decor, OP_MEMBER_DECORATE,
            IDS(id, i, DEC_MATRIX_STRIDE, (u32)(t->size / (u64)t->n)));
}

/**
 * Return a struct type of the shader.
 * @param e (Spv*)
 * @param t (const Type*)
 * @param laid (bool) in memory that has a layout
 * @param block (bool) it is all of a buffer
 * @return (u32)
 */
u32 spv_struct(Spv* e, const Type* t, bool laid, bool block) {
    const Struct* s = t->s;
    for (size_t i = 0; i < e->structs.n; i++)
        if (e->structs.p[i].s == s && e->structs.p[i].laid == laid &&
            e->structs.p[i].block == block)
            return e->structs.p[i].id;
    if (s->n >= SPV_ARGS_MAX)
        wgsl_fail(e->m, e->m->fn->tok, "a struct has too many members");
    u32 words[SPV_ARGS_MAX + 1];
    for (u32 i = 0; i < s->n; i++)
        words[i + 1] = spv_type(e, s->m[i].t, laid);
    const u32 id = words[0] = spv_new(e);
    spv_put(&e->globals, OP_TYPE_STRUCT, words, s->n + 1);
    for (u32 i = 0; laid && i < s->n; i++)
        place_member(e, id, i, s->m[i].offset, s->m[i].t);
    if (block)
        spv_decorate(e, id, DEC_BLOCK, NULL, 0);
    vec_push(&e->structs, (SpStruct){s, laid, block, id});
    return id;
}

/**
 * Return the type of a value or of memory.
 * @param e (Spv*)
 * @param t (const Type*)
 * @param laid (bool) in memory that has a layout
 * @return (u32)
 */
u32 spv_type(Spv* e, const Type* t, bool laid) {
    switch ((TypeKind)t->kind) {
    case TY_VEC:
        return spv_vector(e, (TypeKind)t->of->kind, t->n);
    case TY_MAT:
        return spv_global(e, OP_TYPE_MATRIX,
                          IDS(spv_vector(e, (TypeKind)t->of->kind, t->rows), t->n));
    case TY_ARRAY: {
        const u64 stride = (t->of->size + t->of->align - 1) / t->of->align * t->of->align;
        const u32 count  = t->endless ? 0 : wgsl_count(e->m, t);
        return spv_array(e, spv_type(e, t->of, laid), count, laid ? (u32)stride : 0);
    }
    case TY_STRUCT:
        return spv_struct(e, t, laid, false);
    case TY_ATOMIC:
        return spv_scalar(e, (TypeKind)t->of->kind);
    default:
        return spv_scalar(e, (TypeKind)t->kind);
    }
}

/**
 * Return a pointer type.
 * @param e (Spv*)
 * @param sc (u32) where the memory is
 * @param type (u32)
 * @return (u32)
 */
u32 spv_pointer(Spv* e, u32 sc, u32 type) { return spv_global(e, OP_TYPE_POINTER, IDS(sc, type)); }

/**
 * Return an unsigned constant.
 * @param e (Spv*)
 * @param x (u32)
 * @return (u32)
 */
u32 spv_uint(Spv* e, u32 x) { return spv_global(e, OP_CONSTANT, IDS(spv_scalar(e, TY_U32), x)); }

/**
 * Return a signed constant.
 * @param e (Spv*)
 * @param x (i32)
 * @return (u32)
 */
u32 spv_int(Spv* e, i32 x) {
    return spv_global(e, OP_CONSTANT, IDS(spv_scalar(e, TY_I32), (u32)x));
}

/**
 * Return a floating constant.
 * @param e (Spv*)
 * @param x (f32)
 * @return (u32)
 */
u32 spv_float(Spv* e, f32 x) {
    u32 bits;
    memcpy(&bits, &x, 4);
    return spv_global(e, OP_CONSTANT, IDS(spv_scalar(e, TY_F32), bits));
}

/**
 * Return true or false.
 * @param e (Spv*)
 * @param x (bool)
 * @return (u32)
 */
u32 spv_bool(Spv* e, bool x) {
    return spv_global(e, x ? OP_CONSTANT_TRUE : OP_CONSTANT_FALSE, IDS(spv_scalar(e, TY_BOOL)));
}

/**
 * Return the zero of a type.
 * @param e (Spv*)
 * @param type (u32)
 * @return (u32)
 */
u32 spv_zero(Spv* e, u32 type) { return spv_global(e, OP_CONSTANT_NULL, IDS(type)); }

/**
 * Return a vector with one value in every place.
 * @param e (Spv*)
 * @param type (u32) of the vector
 * @param value (u32)
 * @param n (u32) 1: the value itself
 * @return (u32)
 */
u32 spv_splat(Spv* e, u32 type, u32 value, u32 n) {
    const u32 all[4] = {value, value, value, value};
    return n < 2 ? value : spv_value(e, OP_COMPOSITE_CONSTRUCT, type, all, n);
}

/**
 * Return the constant of a value that is known.
 * @param e (Spv*)
 * @param t (const Type*)
 * @param v (const Num*) its numbers one after the other
 * @return (u32)
 */
u32 spv_constant(Spv* e, const Type* t, const Num* v) {
    if (e->globals.n > SPV_WORDS_MAX) {
        e->cut = true;
        return spv_uint(e, 0);
    }
    switch ((TypeKind)t->kind) {
    case TY_BOOL:
        return spv_bool(e, v->i != 0);
    case TY_I32:
        return spv_int(e, (i32)v->i);
    case TY_U32:
        return spv_uint(e, (u32)v->i);
    case TY_F32:
        return spv_float(e, (f32)v->f);
    default:
        break;
    }
    const u32 n = t->kind == TY_ARRAY ? wgsl_count(e->m, t) : t->kind == TY_STRUCT ? t->s->n : t->n;
    if (n > SPV_WORDS_MAX / 4)
        wgsl_fail(e->m, e->m->fn->tok, "a constant is too large");
    u32* words         = xmalloc(((size_t)n + 1) * sizeof *words);
    words[0]           = spv_type(e, t, false);
    const Type* column = t->kind == TY_MAT ? ty_vec(e->m, t->of, t->rows) : NULL;
    for (u32 i = 0; i < n; i++) {
        const Type* part = t->kind == TY_STRUCT ? t->s->m[i].t : column ? column : t->of;
        words[i + 1]     = spv_constant(e, part, v);
        v += ty_leaves(part);
    }
    const u32 id = spv_global(e, OP_CONSTANT_COMPOSITE, words, (size_t)n + 1);
    free(words);
    return id;
}

/**
 * Make a variable of the function that is being written.
 * @param e (Spv*)
 * @param type (u32) of what it holds
 * @return (u32)
 */
u32 spv_variable(Spv* e, u32 type) {
    const u32 id = spv_new(e);
    spv_put(&e->vars, OP_VARIABLE, IDS(spv_pointer(e, SC_FUNCTION, type), id, SC_FUNCTION));
    return id;
}
