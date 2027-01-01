#include "internal.h"
#include <stdio.h>

#define ONLY_FRAGMENT (1u << WGSL_FRAGMENT)
#define ONLY_COMPUTE (1u << WGSL_COMPUTE)

/* clang-format off */
static const Builtin builtins[] = {
    {"abs", "N:N", FN_PLAIN, "w_abs"},          {"acos", "F:F", FN_PLAIN, "acos"},
    {"acosh", "F:F", FN_PLAIN, "acosh"},        {"all", "b:B", FN_ALL, NULL},
    {"any", "b:B", FN_ANY, NULL},               {"arrayLength", "", FN_LENGTH_ARRAY, NULL},
    {"asin", "F:F", FN_PLAIN, "asin"},          {"asinh", "F:F", FN_PLAIN, "asinh"},
    {"atan", "F:F", FN_PLAIN, "atan"},          {"atan2", "F:FF", FN_PLAIN, "atan2"},
    {"atanh", "F:F", FN_PLAIN, "atanh"},
    {"atomicAdd", "", FN_ATOMIC_RMW, "atomic_fetch_add_explicit"},
    {"atomicAnd", "", FN_ATOMIC_RMW, "atomic_fetch_and_explicit"},
    {"atomicCompareExchangeWeak", "", FN_ATOMIC_SWAP_IF, NULL},
    {"atomicExchange", "", FN_ATOMIC_RMW, "atomic_exchange_explicit"},
    {"atomicLoad", "", FN_ATOMIC_LOAD, NULL},
    {"atomicMax", "", FN_ATOMIC_RMW, "atomic_fetch_max_explicit"},
    {"atomicMin", "", FN_ATOMIC_RMW, "atomic_fetch_min_explicit"},
    {"atomicOr", "", FN_ATOMIC_RMW, "atomic_fetch_or_explicit"},
    {"atomicStore", "", FN_ATOMIC_STORE, NULL},
    {"atomicSub", "", FN_ATOMIC_RMW, "atomic_fetch_sub_explicit"},
    {"atomicXor", "", FN_ATOMIC_RMW, "atomic_fetch_xor_explicit"},
    {"bitcast", "", FN_BITCAST, NULL},          {"ceil", "F:F", FN_PLAIN, "ceil"},
    {"clamp", "N:NNN", FN_PLAIN, "w_clamp"},    {"cos", "F:F", FN_PLAIN, "cos"},
    {"cosh", "F:F", FN_PLAIN, "cosh"},          {"countLeadingZeros", "I:I", FN_PLAIN, "clz"},
    {"countOneBits", "I:I", FN_PLAIN, "popcount"},
    {"countTrailingZeros", "I:I", FN_PLAIN, "ctz"},
    {"cross", "W:WW", FN_PLAIN, "cross"},       {"degrees", "F:F", FN_PLAIN, "w_degrees"},
    {"determinant", "e:M", FN_PLAIN, "determinant"},
    {"distance", "e:FF", FN_PLAIN, "w_distance"},
    {"dot", "e:YY", FN_PLAIN, "w_dot"},
    {"dot4I8Packed", "h:uu", FN_PLAIN, "w_dot4i"},
    {"dot4U8Packed", "u:uu", FN_PLAIN, "w_dot4u"},
    {"dpdx", "D:D", FN_DERIVATIVE, "dfdx"},     {"dpdxCoarse", "D:D", FN_DERIVATIVE, "dfdx"},
    {"dpdxFine", "D:D", FN_DERIVATIVE, "dfdx"}, {"dpdy", "D:D", FN_DERIVATIVE, "dfdy"},
    {"dpdyCoarse", "D:D", FN_DERIVATIVE, "dfdy"},
    {"dpdyFine", "D:D", FN_DERIVATIVE, "dfdy"},
    {"exp", "F:F", FN_PLAIN, "exp"},            {"exp2", "F:F", FN_PLAIN, "exp2"},
    {"extractBits", "I:Iuu", FN_PLAIN, "w_extract"},
    {"faceForward", "V:VVV", FN_PLAIN, "faceforward"},
    {"firstLeadingBit", "I:I", FN_PLAIN, "w_first_leading"},
    {"firstTrailingBit", "I:I", FN_PLAIN, "w_first_trailing"},
    {"floor", "F:F", FN_PLAIN, "floor"},        {"fma", "F:FFF", FN_PLAIN, "fma"},
    {"fract", "F:F", FN_PLAIN, "fract"},        {"frexp", "F:F", FN_FREXP, NULL},
    {"fwidth", "D:D", FN_DERIVATIVE, "fwidth"}, {"fwidthCoarse", "D:D", FN_DERIVATIVE, "fwidth"},
    {"fwidthFine", "D:D", FN_DERIVATIVE, "fwidth"},
    {"insertBits", "I:IIuu", FN_PLAIN, "w_insert"},
    {"inverseSqrt", "F:F", FN_PLAIN, "rsqrt"},  {"ldexp", "F:Fk", FN_PLAIN, "ldexp"},
    {"length", "e:F", FN_PLAIN, "w_length"},    {"log", "F:F", FN_PLAIN, "log"},
    {"log2", "F:F", FN_PLAIN, "log2"},          {"max", "N:NN", FN_PLAIN, "max"},
    {"min", "N:NN", FN_PLAIN, "min"},           {"mix", "F:FFF", FN_PLAIN, "mix"},
    {"mix", "V:VVe", FN_PLAIN, "w_mix"},        {"modf", "F:F", FN_MODF, NULL},
    {"normalize", "V:V", FN_PLAIN, "normalize"},
    {"pack2x16float", "u:2", FN_PLAIN, "w_pack2h"},
    {"pack2x16snorm", "u:2", FN_PLAIN, "pack_float_to_snorm2x16"},
    {"pack2x16unorm", "u:2", FN_PLAIN, "pack_float_to_unorm2x16"},
    {"pack4x8snorm", "u:4", FN_PLAIN, "pack_float_to_snorm4x8"},
    {"pack4x8unorm", "u:4", FN_PLAIN, "pack_float_to_unorm4x8"},
    {"pack4xI8", "u:s", FN_PLAIN, "w_pack4i"},  {"pack4xI8Clamp", "u:s", FN_PLAIN, "w_pack4ic"},
    {"pack4xU8", "u:x", FN_PLAIN, "w_pack4u"},  {"pack4xU8Clamp", "u:x", FN_PLAIN, "w_pack4uc"},
    {"pow", "F:FF", FN_PLAIN, "pow"},           {"quantizeToF16", "D:D", FN_PLAIN, "w_quantize"},
    {"radians", "F:F", FN_PLAIN, "w_radians"},  {"reflect", "V:VV", FN_PLAIN, "reflect"},
    {"refract", "V:VVe", FN_PLAIN, "refract"},  {"reverseBits", "I:I", FN_PLAIN, "reverse_bits"},
    {"round", "F:F", FN_PLAIN, "rint"},         {"saturate", "F:F", FN_PLAIN, "saturate"},
    {"select", "A:AAb", FN_SELECT, NULL},       {"select", "A:AAo", FN_SELECT, NULL},
    {"sign", "Q:Q", FN_PLAIN, "w_sign"},        {"sin", "F:F", FN_PLAIN, "sin"},
    {"sinh", "F:F", FN_PLAIN, "sinh"},          {"smoothstep", "F:FFF", FN_PLAIN, "w_smoothstep"},
    {"sqrt", "F:F", FN_PLAIN, "sqrt"},          {"step", "F:FF", FN_PLAIN, "step"},
    {"storageBarrier", "0:", FN_BARRIER, "mem_flags::mem_device"},
    {"tan", "F:F", FN_PLAIN, "tan"},            {"tanh", "F:F", FN_PLAIN, "w_tanh"},
    {"textureBarrier", "0:", FN_BARRIER, "mem_flags::mem_texture"},
    {"textureDimensions", "", FN_TEX_DIMENSIONS, NULL},
    {"textureGather", "", FN_TEX_GATHER, NULL},
    {"textureGatherCompare", "", FN_TEX_GATHER_COMPARE, NULL},
    {"textureLoad", "", FN_TEX_LOAD, NULL},     {"textureNumLayers", "", FN_TEX_LAYERS, NULL},
    {"textureNumLevels", "", FN_TEX_LEVELS, NULL},
    {"textureNumSamples", "", FN_TEX_SAMPLES, NULL},
    {"textureSample", "", FN_TEX_SAMPLE, NULL}, {"textureSampleBaseClampToEdge", "", FN_TEX_EDGE, NULL},
    {"textureSampleBias", "", FN_TEX_BIAS, NULL},
    {"textureSampleCompare", "", FN_TEX_COMPARE, NULL},
    {"textureSampleCompareLevel", "", FN_TEX_COMPARE_LEVEL, NULL},
    {"textureSampleGrad", "", FN_TEX_GRAD, NULL},
    {"textureSampleLevel", "", FN_TEX_LEVEL, NULL},
    {"textureStore", "", FN_TEX_STORE, NULL},   {"transpose", "T:M", FN_PLAIN, "transpose"},
    {"trunc", "F:F", FN_PLAIN, "trunc"},
    {"unpack2x16float", "2:u", FN_PLAIN, "w_unpack2h"},
    {"unpack2x16snorm", "2:u", FN_PLAIN, "unpack_snorm2x16_to_float"},
    {"unpack2x16unorm", "2:u", FN_PLAIN, "unpack_unorm2x16_to_float"},
    {"unpack4x8snorm", "4:u", FN_PLAIN, "unpack_snorm4x8_to_float"},
    {"unpack4x8unorm", "4:u", FN_PLAIN, "unpack_unorm4x8_to_float"},
    {"unpack4xI8", "s:u", FN_PLAIN, "w_unpack4i"},
    {"unpack4xU8", "x:u", FN_PLAIN, "w_unpack4u"},
    {"workgroupBarrier", "0:", FN_BARRIER, "mem_flags::mem_threadgroup"},
    {"workgroupUniformLoad", "", FN_UNIFORM_LOAD, NULL}};
/* clang-format on */

/**
 * Return a function of the language, the first one of its name, or NULL.
 * @param name (Str)
 * @return (const Builtin*)
 */
const Builtin* bi_find(Str name) {
    size_t lo = 0, hi = ARRAY_LEN(builtins);
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const int c      = str_cmp(str_c(builtins[mid].name), name);
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < ARRAY_LEN(builtins) && str_eq(str_c(builtins[lo].name), name) ? &builtins[lo]
                                                                              : NULL;
}

/**
 * Fail because the arguments do not fit.
 * @param m (WgslModule*)
 * @param e (const Expr*)
 * @return (void)
 */
static _Noreturn void no_match(WgslModule* m, const Expr* e) {
    Buf b = {0};
    char text[300];
    for (u32 i = 0; i < e->nargs && b.n < 200; i++) {
        if (i)
            buf_puts(&b, S(", "));
        ty_name(e->args[i]->t, &b);
    }
    snprintf(text, sizeof text, STR_FMT, STR_ARG(buf_str(&b)));
    buf_free(&b);
    wgsl_fail(m, e->tok, "%s does not take (%s)", e->fn->name, text);
}

/**
 * Tell whether a type is among those that a capital letter stands for.
 * @param c (char)
 * @param t (const Type*)
 * @return (bool)
 */
static bool in_class(char c, const Type* t) {
    const Type* s     = t->kind == TY_VEC ? t->of : t;
    const bool vector = t->kind == TY_VEC;
    switch (c) {
    case 'A':
        return ty_is_scalar(s);
    case 'N':
        return ty_is_number(s);
    case 'Q':
        return ty_is_number(s) && s->kind != TY_U32;
    case 'I':
        return ty_is_int(s);
    case 'F':
        return ty_is_float(s);
    case 'D':
        return s->kind == TY_F32 || s->kind == TY_AFLOAT;
    case 'V':
        return vector && ty_is_float(s);
    case 'W':
        return vector && t->n == 3 && ty_is_float(s);
    case 'Y':
        return vector && ty_is_number(s);
    case 'M':
        return t->kind == TY_MAT;
    default:
        return s->kind == TY_BOOL;
    }
}

/**
 * Return the type of a letter that is no capital, or that goes with the one of the capital.
 * @param m (WgslModule*)
 * @param c (char)
 * @param g (const Type*) of the capital, or NULL
 * @return (const Type*)
 */
static const Type* letter_type(WgslModule* m, char c, const Type* g) {
    switch (c) {
    case 'e':
        return g->of ? g->of : g;
    case 'o':
        return ty_shape(m, g, ty_of(m, TY_BOOL));
    case 'k':
        return ty_shape(m, g, ty_of(m, TY_I32));
    case 'u':
        return ty_of(m, TY_U32);
    case 'b':
        return ty_of(m, TY_BOOL);
    case 'f':
        return ty_of(m, TY_F32);
    case 'h':
        return ty_of(m, TY_I32);
    case '2':
        return ty_vec(m, ty_of(m, TY_F32), 2);
    case '4':
        return ty_vec(m, ty_of(m, TY_F32), 4);
    case 's':
        return ty_vec(m, ty_of(m, TY_I32), 4);
    case 'x':
        return ty_vec(m, ty_of(m, TY_U32), 4);
    case 'T':
        return ty_mat(m, g->of, g->rows, g->n);
    case '0':
        return ty_of(m, TY_VOID);
    default:
        return g;
    }
}

/**
 * Tell whether a letter stands for one type in the whole signature.
 * @param c (char)
 * @return (bool)
 */
static bool is_group(char c) { return c >= 'A' && c <= 'Z' && c != 'T'; }

/**
 * Try to give the arguments of a call the types of a signature.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @param sig (const char*)
 * @return (bool)
 */
static bool match(WgslModule* m, Expr* e, const char* sig) {
    const char* takes = sig + 2;
    const Type* g     = NULL;
    char group        = 0;
    if (strlen(takes) != e->nargs)
        return false;
    for (u32 i = 0; i < e->nargs; i++) {
        if (!is_group(takes[i]))
            continue;
        group = takes[i];
        g     = g ? ty_common(g, e->args[i]->t) : e->args[i]->t;
        if (!g)
            return false;
    }
    if (g && ty_scalar(g)->kind == TY_AINT && strchr("FDVW", group) && g->kind <= TY_VEC)
        g = ty_shape(m, g, ty_of(m, TY_AFLOAT));
    if (g && !in_class(group, g))
        return false;
    for (u32 i = 0; g && i < e->nargs; i++)
        if (!e->args[i]->v || group == 'D' || group == 'I')
            g = ty_concrete(m, g);
    for (u32 i = 0; i < e->nargs; i++)
        if (!ty_becomes(e->args[i]->t, letter_type(m, takes[i], g)))
            return false;
    for (u32 i = 0; i < e->nargs; i++)
        ex_to(m, e->args[i], letter_type(m, takes[i], g));
    e->t = letter_type(m, sig[0], g);
    return true;
}

/**
 * Note that the function being checked works only in some stages.
 * @param m (WgslModule*)
 * @param e (const Expr*)
 * @param stages (u32)
 * @return (void)
 */
static void only_in(WgslModule* m, const Expr* e, u32 stages) {
    if (!m->fn)
        wgsl_fail(m, e->tok, "%s cannot be used outside a function", e->fn->name);
    m->fn->only &= stages;
}

/**
 * Return the type that a pointer in the first argument points to.
 * @param m (WgslModule*)
 * @param e (const Expr*)
 * @param n (u32) how many arguments there have to be
 * @return (const Type*)
 */
static const Type* pointee(WgslModule* m, const Expr* e, u32 n) {
    if (e->nargs != n || e->args[0]->t->kind != TY_PTR)
        no_match(m, e);
    return e->args[0]->t->of;
}

/**
 * Check a function on an atomic number.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
static void check_atomic(WgslModule* m, Expr* e) {
    const u32 n      = e->fn->op == FN_ATOMIC_LOAD ? 1 : e->fn->op == FN_ATOMIC_SWAP_IF ? 3 : 2;
    const Type* a    = pointee(m, e, n);
    const Type* in   = e->args[0]->t;
    const bool space = in->space == SP_WORKGROUP || in->space == SP_STORAGE;
    if (a->kind != TY_ATOMIC || !space || !(in->access & WGSL_WRITE))
        no_match(m, e);
    for (u32 i = 1; i < n; i++)
        ex_to(m, e->args[i], a->of);
    e->t = e->fn->op == FN_ATOMIC_STORE ? ty_of(m, TY_VOID)
           : e->fn->op == FN_ATOMIC_SWAP_IF
               ? ty_struct_of(m, "__atomic_compare_exchange_result", a->of, "old_value",
                              ty_of(m, TY_BOOL), "exchanged")
               : a->of;
    only_in(m, e, ONLY_FRAGMENT | ONLY_COMPUTE);
}

/**
 * Check bitcast<T>(x).
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
static void check_bitcast(WgslModule* m, Expr* e) {
    if (e->ntargs != 1 || e->nargs != 1)
        no_match(m, e);
    const Type* to = ex_type(m, e->targs[0]);
    ex_settle(m, e->args[0]);
    const Type* from = e->args[0]->t;
    const bool ok    = from->kind <= TY_VEC && to->kind <= TY_VEC &&
                       ty_scalar(from)->kind != TY_BOOL && ty_scalar(to)->kind != TY_BOOL &&
                       from->size == to->size;
    if (!ok || !ty_is_scalar(ty_scalar(from)) || !ty_is_scalar(ty_scalar(to)))
        no_match(m, e);
    e->make = e->t = to;
}

/**
 * Give modf or frexp its result, a struct with two parts.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
static void two_parts(WgslModule* m, Expr* e) {
    const Type* t   = e->t;
    const bool modf = e->fn->op == FN_MODF;
    const Type* i   = ty_scalar(t)->kind == TY_AFLOAT ? ty_of(m, TY_AINT) : ty_of(m, TY_I32);
    const Str name =
        arena_printf(&m->mem, "__%s_result_%d", e->fn->name, t->kind == TY_VEC ? t->n : 1);
    e->t = modf ? ty_struct_of(m, name.p, t, "fract", t, "whole")
                : ty_struct_of(m, name.p, t, "fract", ty_shape(m, t, i), "exp");
}

/**
 * Find the signature that the arguments fit, among those that a function has.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
static void choose(WgslModule* m, Expr* e) {
    const Builtin* fn = e->fn;
    while (!match(m, e, e->fn->sig)) {
        e->fn++;
        if (e->fn == builtins + ARRAY_LEN(builtins) || strcmp(e->fn->name, fn->name)) {
            e->fn = fn;
            no_match(m, e);
        }
    }
}

/**
 * Check arrayLength and workgroupUniformLoad.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
static void check_pointed(WgslModule* m, Expr* e) {
    const Type* t = pointee(m, e, 1);
    if (e->fn->op == FN_LENGTH_ARRAY) {
        if (!t->endless || t->kind != TY_ARRAY)
            no_match(m, e);
        e->t = ty_of(m, TY_U32);
        return;
    }
    e->t = t->kind == TY_ATOMIC ? t->of : t;
    if (e->args[0]->t->space != SP_WORKGROUP || !e->t->constructible)
        no_match(m, e);
    only_in(m, e, ONLY_COMPUTE);
}

/**
 * Check a function of textures.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
static void check_texture(WgslModule* m, Expr* e) {
    const FnOp op = (FnOp)e->fn->op;
    if (!tx_check(m, e))
        no_match(m, e);
    if (op == FN_TEX_SAMPLE || op == FN_TEX_BIAS || op == FN_TEX_COMPARE)
        only_in(m, e, ONLY_FRAGMENT);
}

/**
 * Check a call of a function of the language, whose arguments are checked, and give it its type.
 * @param m (WgslModule*)
 * @param e (Expr*)
 * @return (void)
 */
void bi_check(WgslModule* m, Expr* e) {
    const Builtin* fn = e->fn;
    if (e->templated && fn->op != FN_BITCAST)
        wgsl_fail(m, e->tok, "%s takes no template", fn->name);
    if (*fn->sig)
        choose(m, e);
    switch ((FnOp)fn->op) {
    case FN_DERIVATIVE:
        only_in(m, e, ONLY_FRAGMENT);
        break;
    case FN_BARRIER:
        only_in(m, e, ONLY_COMPUTE);
        break;
    case FN_FREXP:
    case FN_MODF:
        two_parts(m, e);
        break;
    case FN_BITCAST:
        check_bitcast(m, e);
        break;
    case FN_LENGTH_ARRAY:
    case FN_UNIFORM_LOAD:
        check_pointed(m, e);
        break;
    case FN_ATOMIC_LOAD:
    case FN_ATOMIC_STORE:
    case FN_ATOMIC_RMW:
    case FN_ATOMIC_SWAP_IF:
        check_atomic(m, e);
        break;
    case FN_PLAIN:
    case FN_ALL:
    case FN_ANY:
    case FN_SELECT:
        break;
    default:
        check_texture(m, e);
        break;
    }
}
