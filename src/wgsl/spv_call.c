#include "spv.h"

typedef struct Args {
    u32 v[8];
    u32 n;
    u32 type;
    const Type* t;
    const Type* first;
    const Type* last;
    TypeKind k;
    u32 wide;
} Args;

/**
 * Return a constant in every place of a vector of floats.
 * @param e (Spv*)
 * @param a (const Args*) gives the size
 * @param x (f32)
 * @return (u32)
 */
static u32 floats(Spv* e, const Args* a, f32 x) {
    return spv_splat(e, spv_vector(e, TY_F32, a->wide), spv_float(e, x), a->wide);
}

/**
 * Return a constant in every place of a vector of unsigned numbers.
 * @param e (Spv*)
 * @param a (const Args*)
 * @param x (u32)
 * @return (u32)
 */
static u32 uints(Spv* e, const Args* a, u32 x) {
    return spv_splat(e, spv_vector(e, TY_U32, a->wide), spv_uint(e, x), a->wide);
}

/**
 * Write a function that the library of SPIR-V has for each kind of number.
 * @param e (Spv*)
 * @param name (const char*)
 * @param a (const Args*)
 * @return (u32) 0: not one of these
 */
static u32 from_library(Spv* e, const char* name, const Args* a) {
    static const struct {
        const char* name;
        u8 f, i, u, n;
    } table[] = {{"acos", 17, 0, 0, 1},
                 {"acosh", 23, 0, 0, 1},
                 {"asin", 16, 0, 0, 1},
                 {"asinh", 22, 0, 0, 1},
                 {"atan", 18, 0, 0, 1},
                 {"atan2", 25, 0, 0, 2},
                 {"atanh", 24, 0, 0, 1},
                 {"ceil", 9, 0, 0, 1},
                 {"cos", 14, 0, 0, 1},
                 {"cosh", 20, 0, 0, 1},
                 {"cross", 68, 0, 0, 2},
                 {"determinant", 33, 0, 0, 1},
                 {"distance", 67, 0, 0, 2},
                 {"exp", 27, 0, 0, 1},
                 {"exp2", 29, 0, 0, 1},
                 {"faceForward", 70, 0, 0, 3},
                 {"floor", 8, 0, 0, 1},
                 {"fma", 50, 0, 0, 3},
                 {"fract", 10, 0, 0, 1},
                 {"inverseSqrt", 32, 0, 0, 1},
                 {"ldexp", 53, 0, 0, 2},
                 {"length", 66, 0, 0, 1},
                 {"log", 28, 0, 0, 1},
                 {"log2", 30, 0, 0, 1},
                 {"max", 40, 42, 41, 2},
                 {"min", 37, 39, 38, 2},
                 {"normalize", 69, 0, 0, 1},
                 {"pow", 26, 0, 0, 2},
                 {"reflect", 71, 0, 0, 2},
                 {"refract", 72, 0, 0, 3},
                 {"round", 2, 0, 0, 1},
                 {"sin", 13, 0, 0, 1},
                 {"sinh", 19, 0, 0, 1},
                 {"sqrt", 31, 0, 0, 1},
                 {"step", 48, 0, 0, 2},
                 {"tan", 15, 0, 0, 1},
                 {"trunc", 3, 0, 0, 1},
                 {"degrees", 12, 0, 0, 1},
                 {"radians", 11, 0, 0, 1},
                 {"pack4x8snorm", 54, 0, 0, 1},
                 {"pack4x8unorm", 55, 0, 0, 1},
                 {"pack2x16snorm", 56, 0, 0, 1},
                 {"pack2x16unorm", 57, 0, 0, 1},
                 {"pack2x16float", 58, 0, 0, 1},
                 {"unpack2x16snorm", 60, 60, 60, 1},
                 {"unpack2x16unorm", 61, 61, 61, 1},
                 {"unpack2x16float", 62, 62, 62, 1},
                 {"unpack4x8snorm", 63, 63, 63, 1},
                 {"unpack4x8unorm", 64, 64, 64, 1}};

    for (size_t i = 0; i < ARRAY_LEN(table); i++) {
        if (strcmp(table[i].name, name))
            continue;
        const u32 fn = a->k == TY_I32 ? table[i].i : a->k == TY_U32 ? table[i].u : table[i].f;
        if (!fn)
            wgsl_fail(e->m, e->m->fn->tok, "%s of this kind of number is not possible here", name);
        return spv_ext(e, fn, a->type, a->v, table[i].n);
    }
    return 0;
}

/**
 * Keep a number between two others, as the language says it also when they are the wrong way.
 * @param e (Spv*)
 * @param a (const Args*)
 * @param x (u32)
 * @param low (u32)
 * @param high (u32)
 * @return (u32)
 */
static u32 clamp(Spv* e, const Args* a, u32 x, u32 low, u32 high) {
    const u32 max = a->k == TY_I32 ? 42 : a->k == TY_U32 ? 41 : 40;
    const u32 min = a->k == TY_I32 ? 39 : a->k == TY_U32 ? 38 : 37;
    const u32 up  = spv_ext(e, max, a->type, IDS(x, low));
    return spv_ext(e, min, a->type, IDS(up, high));
}

/**
 * Write clamp, saturate, mix, smoothstep, abs, sign, tanh and quantizeToF16.
 * @param e (Spv*)
 * @param name (const char*)
 * @param a (Args*)
 * @return (u32) 0: not one of these
 */
static u32 shaped(Spv* e, const char* name, Args* a) {
    if (!strcmp(name, "clamp"))
        return clamp(e, a, a->v[0], a->v[1], a->v[2]);
    if (!strcmp(name, "saturate"))
        return clamp(e, a, a->v[0], floats(e, a, 0), floats(e, a, 1));
    if (!strcmp(name, "abs"))
        return a->k == TY_U32 ? a->v[0] : spv_ext(e, a->k == TY_I32 ? 5 : 4, a->type, a->v, 1);
    if (!strcmp(name, "sign"))
        return spv_ext(e, a->k == TY_I32 ? 7 : 6, a->type, a->v, 1);
    if (!strcmp(name, "tanh")) {
        const u32 in = clamp(e, a, a->v[0], floats(e, a, -20), floats(e, a, 20));
        return spv_ext(e, 21, a->type, IDS(in));
    }
    if (!strcmp(name, "quantizeToF16"))
        return spv_value(e, OP_QUANTIZE, a->type, a->v, 1);
    if (!strcmp(name, "mix")) {
        const u32 k = a->last->kind == TY_VEC ? a->v[2] : spv_splat(e, a->type, a->v[2], a->wide);
        return spv_ext(e, 46, a->type, IDS(a->v[0], a->v[1], k));
    }
    if (strcmp(name, "smoothstep"))
        return 0;
    const u32 top  = spv_value(e, OP_F_SUB, a->type, IDS(a->v[2], a->v[0]));
    const u32 all  = spv_value(e, OP_F_SUB, a->type, IDS(a->v[1], a->v[0]));
    const u32 part = spv_value(e, OP_F_DIV, a->type, IDS(top, all));
    const u32 t    = clamp(e, a, part, floats(e, a, 0), floats(e, a, 1));
    const u32 two  = spv_value(e, OP_F_MUL, a->type, IDS(floats(e, a, 2), t));
    const u32 rest = spv_value(e, OP_F_SUB, a->type, IDS(floats(e, a, 3), two));
    const u32 sq   = spv_value(e, OP_F_MUL, a->type, IDS(t, t));
    return spv_value(e, OP_F_MUL, a->type, IDS(sq, rest));
}

/**
 * Write the functions that count and move bits.
 * @param e (Spv*)
 * @param name (const char*)
 * @param a (Args*)
 * @return (u32) 0: not one of these
 */
static u32 bits(Spv* e, const char* name, Args* a) {
    const u32 u = spv_scalar(e, TY_U32);
    if (!strcmp(name, "countOneBits"))
        return spv_value(e, OP_BIT_COUNT, a->type, a->v, 1);
    if (!strcmp(name, "reverseBits"))
        return spv_value(e, OP_BIT_REVERSE, a->type, a->v, 1);
    if (!strcmp(name, "firstLeadingBit"))
        return spv_ext(e, a->k == TY_I32 ? 74 : 75, a->type, a->v, 1);
    if (!strcmp(name, "firstTrailingBit"))
        return spv_ext(e, 73, a->type, a->v, 1);
    if (!strcmp(name, "countLeadingZeros")) {
        const u32 at   = spv_ext(e, 75, a->type, a->v, 1);
        const u32 bits = spv_value(e, OP_BITCAST, spv_vector(e, TY_U32, a->wide), IDS(at));
        const u32 left =
            spv_value(e, OP_I_SUB, spv_vector(e, TY_U32, a->wide), IDS(uints(e, a, 31), bits));
        return a->k == TY_U32 ? left : spv_value(e, OP_BITCAST, a->type, IDS(left));
    }
    if (!strcmp(name, "countTrailingZeros")) {
        const u32 n    = spv_vector(e, TY_U32, a->wide);
        const u32 at   = spv_ext(e, 73, a->type, a->v, 1);
        const u32 as_u = a->k == TY_U32 ? at : spv_value(e, OP_BITCAST, n, IDS(at));
        const u32 low  = spv_ext(e, 38, n, IDS(as_u, uints(e, a, 32)));
        return a->k == TY_U32 ? low : spv_value(e, OP_BITCAST, a->type, IDS(low));
    }
    const bool extract = !strcmp(name, "extractBits");
    if (!extract && strcmp(name, "insertBits"))
        return 0;
    const u32 at     = extract ? 1 : 2;
    const u32 offset = spv_ext(e, 38, u, IDS(a->v[at], spv_uint(e, 32)));
    const u32 room   = spv_value(e, OP_I_SUB, u, IDS(spv_uint(e, 32), offset));
    const u32 count  = spv_ext(e, 38, u, IDS(a->v[at + 1], room));
    if (extract)
        return spv_value(e, a->k == TY_I32 ? OP_BIT_S_EXTRACT : OP_BIT_U_EXTRACT, a->type,
                         IDS(a->v[0], offset, count));
    return spv_value(e, OP_BIT_INSERT, a->type, IDS(a->v[0], a->v[1], offset, count));
}

/**
 * Take one of the four bytes of a number.
 * @param e (Spv*)
 * @param word (u32) an i32 or u32
 * @param i (u32)
 * @param sign (bool)
 * @return (u32)
 */
static u32 byte_of(Spv* e, u32 word, u32 i, bool sign) {
    if (sign)
        word = spv_value(e, OP_BITCAST, spv_scalar(e, TY_I32), IDS(word));
    return spv_value(e, sign ? OP_BIT_S_EXTRACT : OP_BIT_U_EXTRACT,
                     spv_scalar(e, sign ? TY_I32 : TY_U32),
                     IDS(word, spv_uint(e, i * 8), spv_uint(e, 8)));
}

/**
 * Add up the products of the numbers of two vectors of whole numbers, or of their bytes.
 * @param e (Spv*)
 * @param a (const Args*)
 * @param n (u32)
 * @param packed (bool) the numbers are the bytes of two u32
 * @param sign (bool)
 * @return (u32)
 */
static u32 dot(Spv* e, const Args* a, u32 n, bool packed, bool sign) {
    const u32 type = spv_scalar(e, sign ? TY_I32 : TY_U32);
    u32 sum        = spv_zero(e, type);
    for (u32 i = 0; i < n; i++) {
        const u32 x = packed ? byte_of(e, a->v[0], i, sign)
                             : spv_value(e, OP_COMPOSITE_EXTRACT, type, IDS(a->v[0], i));
        const u32 y = packed ? byte_of(e, a->v[1], i, sign)
                             : spv_value(e, OP_COMPOSITE_EXTRACT, type, IDS(a->v[1], i));
        sum = spv_value(e, OP_I_ADD, type, IDS(sum, spv_value(e, OP_I_MUL, type, IDS(x, y))));
    }
    return sum;
}

/**
 * Write pack4xI8 and its kin.
 * @param e (Spv*)
 * @param name (const char*)
 * @param a (const Args*)
 * @return (u32) 0: not one of these
 */
static u32 bytes_of(Spv* e, const char* name, const Args* a) {
    const u32 u = spv_scalar(e, TY_U32);
    if (!strcmp(name, "unpack4xI8") || !strcmp(name, "unpack4xU8")) {
        const bool sign = name[8] == 'I';
        u32 all[4];
        for (u32 i = 0; i < 4; i++)
            all[i] = byte_of(e, a->v[0], i, sign);
        return spv_value(e, OP_COMPOSITE_CONSTRUCT, a->type, all, 4);
    }
    if (strncmp(name, "pack4xI8", 8) && strncmp(name, "pack4xU8", 8))
        return 0;
    const bool sign = name[6] == 'I', keep = strstr(name, "Clamp") != NULL;
    const u32 one = spv_scalar(e, sign ? TY_I32 : TY_U32);
    u32 word      = spv_zero(e, u);
    for (u32 i = 0; i < 4; i++) {
        u32 x = spv_value(e, OP_COMPOSITE_EXTRACT, one, IDS(a->v[0], i));
        if (keep && sign)
            x = spv_ext(e, 45, one, IDS(x, spv_int(e, -128), spv_int(e, 127)));
        else if (keep)
            x = spv_ext(e, 38, one, IDS(x, spv_uint(e, 255)));
        if (sign)
            x = spv_value(e, OP_BITCAST, u, IDS(x));
        word = spv_value(e, OP_BIT_INSERT, u, IDS(word, x, spv_uint(e, i * 8), spv_uint(e, 8)));
    }
    return word;
}

/**
 * Write frexp or modf: the library gives a struct of its own, which is taken apart.
 * @param e (Spv*)
 * @param a (const Args*)
 * @param modf (bool)
 * @return (u32)
 */
static u32 split(Spv* e, const Args* a, bool modf) {
    const Struct* s  = a->t->s;
    const u32 first  = spv_type(e, s->m[0].t, false);
    const u32 second = spv_type(e, s->m[1].t, false);
    const u32 pair   = spv_global(e, OP_TYPE_STRUCT, IDS(first, second));
    const u32 both   = spv_ext(e, modf ? 36 : 52, pair, a->v, 1);
    const u32 x      = spv_value(e, OP_COMPOSITE_EXTRACT, first, IDS(both, 0));
    const u32 y      = spv_value(e, OP_COMPOSITE_EXTRACT, second, IDS(both, 1));
    return spv_value(e, OP_COMPOSITE_CONSTRUCT, a->type, IDS(x, y));
}

/**
 * Write the functions that are an instruction of their own, or none.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @param a (const Args*)
 * @return (u32) 0: not one of these
 */
static u32 instruction(Spv* e, const Expr* x, const Args* a) {
    const char* name = x->fn->name;
    const FnOp op    = (FnOp)x->fn->op;
    if (op == FN_FREXP || op == FN_MODF)
        return split(e, a, op == FN_MODF);
    if (op == FN_DERIVATIVE) {
        const u32 do_ = name[0] == 'f' ? OP_FWIDTH : name[3] == 'x' ? OP_DPDX : OP_DPDY;
        return spv_value(e, do_, a->type, a->v, 1);
    }
    if (op == FN_ALL || op == FN_ANY)
        return a->first->kind != TY_VEC
                   ? a->v[0]
                   : spv_value(e, op == FN_ALL ? OP_ALL : OP_ANY, a->type, a->v, 1);
    if (op == FN_SELECT)
        return spv_value(e, OP_SELECT, a->type, IDS(a->v[2], a->v[1], a->v[0]));
    if (op == FN_BITCAST)
        return spv_type(e, a->first, false) == a->type ? a->v[0]
                                                       : spv_value(e, OP_BITCAST, a->type, a->v, 1);
    return strcmp(name, "transpose") ? 0 : spv_value(e, OP_TRANSPOSE, a->type, a->v, 1);
}

/**
 * Write a function of the language whose arguments are values.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 plain(Spv* e, const Expr* x) {
    const char* name = x->fn->name;
    Args a = {.n = x->nargs, .t = x->t, .first = x->args[0]->t, .last = x->args[x->nargs - 1]->t};
    if (a.n > ARRAY_LEN(a.v))
        wgsl_fail(e->m, x->tok, "too many arguments");
    for (u32 i = 0; i < a.n; i++)
        a.v[i] = spv_expr(e, x->args[i]);
    a.k      = (TypeKind)ty_scalar(a.first->kind == TY_MAT ? a.first->of : a.first)->kind;
    a.wide   = x->t->kind == TY_VEC ? x->t->n : 1;
    a.type   = spv_type(e, x->t, false);
    u32 done = instruction(e, x, &a);
    if (done)
        return done;
    const u32 n = a.first->kind == TY_VEC ? a.first->n : 1;
    if (!strcmp(name, "dot"))
        return a.k == TY_F32 ? spv_value(e, 148, a.type, a.v, 2)
                             : dot(e, &a, n, false, a.k == TY_I32);
    if (!strcmp(name, "dot4I8Packed") || !strcmp(name, "dot4U8Packed"))
        return dot(e, &a, 4, true, name[4] == 'I');
    done = shaped(e, name, &a);
    done = done ? done : bits(e, name, &a);
    done = done ? done : bytes_of(e, name, &a);
    done = done ? done : from_library(e, name, &a);
    if (!done)
        wgsl_fail(e->m, x->tok, "%s is not possible here", name);
    return done;
}

/**
 * Write a function on an atomic number.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 atomic(Spv* e, const Expr* x) {
    static const struct {
        const char* name;
        u16 i, u;
    } table[] = {{"atomicAdd", OP_ATOMIC_ADD, OP_ATOMIC_ADD},
                 {"atomicSub", OP_ATOMIC_SUB, OP_ATOMIC_SUB},
                 {"atomicMax", OP_ATOMIC_S_MAX, OP_ATOMIC_U_MAX},
                 {"atomicMin", OP_ATOMIC_S_MIN, OP_ATOMIC_U_MIN},
                 {"atomicAnd", OP_ATOMIC_AND, OP_ATOMIC_AND},
                 {"atomicOr", OP_ATOMIC_OR, OP_ATOMIC_OR},
                 {"atomicXor", OP_ATOMIC_XOR, OP_ATOMIC_XOR},
                 {"atomicExchange", OP_ATOMIC_EXCHANGE, OP_ATOMIC_EXCHANGE}};

    SpRef r;
    spv_pointee(e, x->args[0], &r);
    const TypeKind k = (TypeKind)r.t->of->kind;
    const u32 type   = spv_scalar(e, k);
    const u32 scope  = spv_uint(e, r.sc == SC_WORKGROUP ? 2 : 1);
    const u32 none   = spv_uint(e, 0);
    const u32 at     = spv_address(e, &r);
    if (x->fn->op == FN_ATOMIC_LOAD)
        return spv_value(e, OP_ATOMIC_LOAD, type, IDS(at, scope, none));
    const u32 value = spv_expr(e, x->args[1]);
    if (x->fn->op == FN_ATOMIC_STORE) {
        spv_code(e, OP_ATOMIC_STORE, IDS(at, scope, none, value));
        return 0;
    }
    if (x->fn->op == FN_ATOMIC_SWAP_IF) {
        const u32 with = spv_expr(e, x->args[2]);
        const u32 old =
            spv_value(e, OP_ATOMIC_SWAP_IF, type, IDS(at, scope, none, none, with, value));
        const u32 same = spv_value(e, OP_I_EQUAL, spv_scalar(e, TY_BOOL), IDS(old, value));
        return spv_value(e, OP_COMPOSITE_CONSTRUCT, spv_type(e, x->t, false), IDS(old, same));
    }
    for (size_t i = 0; i < ARRAY_LEN(table); i++)
        if (!strcmp(table[i].name, x->fn->name))
            return spv_value(e, k == TY_I32 ? table[i].i : table[i].u, type,
                             IDS(at, scope, none, value));
    wgsl_fail(e->m, x->tok, "%s is not possible here", x->fn->name);
}

/**
 * Wait until all invocations of the workgroup are here.
 * @param e (Spv*)
 * @param of (const char*) the name of the function
 * @return (void)
 */
static void barrier(Spv* e, const char* of) {
    const bool storage = of[0] == 's', texture = of[0] == 't';
    const u32 what = storage ? 0x40 : texture ? 0x800 : 0x100;
    spv_code(e, OP_CONTROL_BARRIER,
             IDS(spv_uint(e, 2), spv_uint(e, storage || texture ? 1 : 2), spv_uint(e, 0x8 | what)));
}

/**
 * Write workgroupUniformLoad.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 uniform_load(Spv* e, const Expr* x) {
    SpRef r;
    u32 value;
    spv_pointee(e, x->args[0], &r);
    barrier(e, "workgroup");
    if (r.t->kind == TY_ATOMIC) {
        const u32 type  = spv_scalar(e, (TypeKind)r.t->of->kind);
        const u32 scope = spv_uint(e, 2), none = spv_uint(e, 0);
        value = spv_value(e, OP_ATOMIC_LOAD, type, IDS(spv_address(e, &r), scope, none));
    } else {
        value = spv_load(e, &r);
    }
    barrier(e, "workgroup");
    return value;
}

/**
 * Return how many elements the array behind a pointer has.
 * @param e (Spv*)
 * @param x (const Expr*) arrayLength(p)
 * @return (u32)
 */
u32 spv_length(Spv* e, const Expr* x) {
    SpRef r;
    spv_pointee(e, x->args[0], &r);
    if (r.t->kind != TY_ARRAY || !r.t->endless)
        wgsl_fail(e->m, x->tok, "the length of this array is not known");
    const u32 member = r.wrapped ? 0 : r.root->s->n - 1;
    return spv_value(e, OP_ARRAY_LENGTH, spv_scalar(e, TY_U32), IDS(r.base, member));
}

/**
 * Write a value that is put together.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 make(Spv* e, const Expr* x) {
    const Type* t  = x->t;
    const u32 type = spv_type(e, t, false);
    if (!x->nargs)
        return spv_zero(e, type);
    if (x->nargs >= SPV_ARGS_MAX)
        wgsl_fail(e->m, x->tok, "too many values at once");
    const Type* first = x->args[0]->t;
    const bool number = t->kind != TY_ARRAY && t->kind != TY_STRUCT;
    if (x->nargs == 1 && number) {
        const u32 value = spv_expr(e, x->args[0]);
        if (t->kind == TY_MAT)
            return value;
        if (t->kind == TY_VEC && first->kind != TY_VEC)
            return spv_splat(e, type, spv_convert(e, t->of, first, value), t->n);
        return spv_convert(e, t, first, value);
    }
    u32* all = arena_array(&e->m->mem, u32, x->nargs);
    for (u32 i = 0; i < x->nargs; i++)
        all[i] = spv_expr(e, x->args[i]);
    if (t->kind != TY_MAT || first->kind == TY_VEC)
        return spv_value(e, OP_COMPOSITE_CONSTRUCT, type, all, x->nargs);
    const u32 column = spv_vector(e, (TypeKind)t->of->kind, t->rows);
    u32 columns[4];
    for (u32 i = 0; i < t->n; i++)
        columns[i] =
            spv_value(e, OP_COMPOSITE_CONSTRUCT, column, all + (size_t)i * t->rows, t->rows);
    return spv_value(e, OP_COMPOSITE_CONSTRUCT, type, columns, t->n);
}

/**
 * Call a function of the shader.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32) 0 for one that gives nothing
 */
static u32 user_call(Spv* e, const Expr* x) {
    const Decl* d  = x->d;
    SpParam* shape = arena_array(&e->m->mem, SpParam, x->nargs + 1);
    u32* words     = arena_array(&e->m->mem, u32, (size_t)x->nargs * (SPV_CHAIN + 1) + 1);
    size_t n       = 1;
    for (u32 i = 0; i < x->nargs; i++) {
        SpParam* p          = &shape[i];
        *p                  = (SpParam){0};
        const TypeKind kind = (TypeKind)x->args[i]->t->kind;
        if (kind == TY_SAMPLER || kind == TY_TEXTURE || kind == TY_STORAGE_TEXTURE) {
            p->base = spv_handle(e, x->args[i]);
            continue;
        }
        if (kind != TY_PTR) {
            words[n++] = spv_expr(e, x->args[i]);
            continue;
        }
        SpRef r;
        spv_pointee(e, x->args[i], &r);
        *p = (SpParam){.sc = r.sc, .laid = r.laid, .wrapped = r.wrapped, .root = r.root, .n = r.n};
        p->local = r.sc == SC_FUNCTION;
        p->base  = p->local ? 0 : r.base;
        if (p->local)
            words[n++] = r.base;
        for (u32 k = 0; k < r.n; k++) {
            if (r.idx[k] >> 31)
                wgsl_fail(e->m, x->tok, "this pointer is not possible here");
            const bool known = spv_known(e, r.idx[k]);
            p->idx[k]        = known ? r.idx[k] : 0;
            if (!known)
                words[n++] = r.idx[k];
        }
    }
    const u32 fn   = spv_function(e, d, shape);
    const u32 type = d->gives ? spv_type(e, d->gives, false) : spv_scalar(e, TY_VOID);
    words[0]       = fn;
    if (n > SPV_ARGS_MAX)
        wgsl_fail(e->m, x->tok, "too many values at once");
    const u32 value = spv_value(e, OP_FUNCTION_CALL, type, words, n);
    return d->gives ? value : 0;
}

/**
 * Write a call.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32) its value, 0 for none
 */
u32 spv_call(Spv* e, const Expr* x) {
    if (x->call == CALL_MAKE)
        return make(e, x);
    if (x->call == CALL_FN)
        return user_call(e, x);
    switch ((FnOp)x->fn->op) {
    case FN_LENGTH_ARRAY:
        return spv_length(e, x);
    case FN_ATOMIC_LOAD:
    case FN_ATOMIC_STORE:
    case FN_ATOMIC_RMW:
    case FN_ATOMIC_SWAP_IF:
        return atomic(e, x);
    case FN_BARRIER:
        barrier(e, x->fn->name);
        return 0;
    case FN_UNIFORM_LOAD:
        return uniform_load(e, x);
    case FN_PLAIN:
    case FN_DERIVATIVE:
    case FN_ALL:
    case FN_ANY:
    case FN_SELECT:
    case FN_BITCAST:
    case FN_FREXP:
    case FN_MODF:
        return plain(e, x);
    default:
        return spv_texture(e, x);
    }
}
