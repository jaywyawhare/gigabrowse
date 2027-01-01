#include "spv.h"

/**
 * Return the type without the pointer or reference around it.
 * @param t (const Type*)
 * @return (const Type*)
 */
static const Type* held(const Type* t) {
    return t->kind == TY_REF || t->kind == TY_PTR ? t->of : t;
}

/**
 * Go one step into memory.
 * @param e (Spv*)
 * @param r (SpRef*)
 * @param index (u32) a value
 * @param t (const Type*) of what is there
 * @return (void)
 */
void spv_step_into(Spv* e, SpRef* r, u32 index, const Type* t) {
    if (r->n >= SPV_CHAIN)
        wgsl_fail(e->m, e->m->fn->tok, "this is nested too deeply");
    r->idx[r->n++] = index;
    r->t           = t;
}

/**
 * Return the pointer to what a reference names.
 * @param e (Spv*)
 * @param r (const SpRef*)
 * @return (u32)
 */
u32 spv_address(Spv* e, const SpRef* r) {
    if (!r->n)
        return r->base;
    u32 words[SPV_CHAIN + 1] = {r->base};
    memcpy(words + 1, r->idx, r->n * sizeof *words);
    return spv_value(e, OP_ACCESS_CHAIN, spv_pointer(e, r->sc, spv_type(e, r->t, r->laid)), words,
                     r->n + 1);
}

/**
 * Tell whether memory of a type has another SPIR-V type than a value of it.
 * @param r (const SpRef*)
 * @return (bool)
 */
static bool differs(const SpRef* r) {
    return r->laid && (r->t->kind == TY_ARRAY || r->t->kind == TY_STRUCT);
}

/**
 * Read what a reference names.
 * @param e (Spv*)
 * @param r (const SpRef*)
 * @return (u32) a value
 */
u32 spv_load(Spv* e, const SpRef* r) {
    const u32 at    = spv_address(e, r);
    const u32 value = spv_value(e, OP_LOAD, spv_type(e, r->t, r->laid), IDS(at));
    return differs(r) ? spv_value(e, OP_COPY_LOGICAL, spv_type(e, r->t, false), IDS(value)) : value;
}

/**
 * Write a value to what a reference names.
 * @param e (Spv*)
 * @param r (const SpRef*)
 * @param value (u32)
 * @return (void)
 */
void spv_store(Spv* e, const SpRef* r, u32 value) {
    const u32 at = spv_address(e, r);
    if (differs(r))
        value = spv_value(e, OP_COPY_LOGICAL, spv_type(e, r->t, true), IDS(value));
    spv_code(e, OP_STORE, IDS(at, value));
}

/**
 * Return an index that is inside whatever it is.
 * @param e (Spv*)
 * @param i (const Expr*)
 * @param count (u32) elements there are
 * @return (u32)
 */
u32 spv_clamped(Spv* e, const Expr* i, u32 count) {
    if (i->v)
        return spv_uint(e, (u32)MIN((u64)i->v->i, count - 1));
    const u32 u = spv_scalar(e, TY_U32);
    const u32 x = spv_convert(e, ty_of(e->m, TY_U32), i->t, spv_expr(e, i));
    return spv_ext(e, 38, u, IDS(x, spv_uint(e, count - 1)));
}

/**
 * Return the number of elements of the array at the end of a buffer.
 * @param e (Spv*)
 * @param r (const SpRef*) the array
 * @return (u32)
 */
static u32 runtime_length(Spv* e, const SpRef* r) {
    const u32 member = r->wrapped ? 0 : r->root->s->n - 1;
    return spv_value(e, OP_ARRAY_LENGTH, spv_scalar(e, TY_U32), IDS(r->base, member));
}

/**
 * Step into an array, vector or matrix by an index.
 * @param e (Spv*)
 * @param x (const Expr*) a[i]
 * @param r (SpRef*) names a
 * @return (void)
 */
static void index_into(Spv* e, const Expr* x, SpRef* r) {
    const Type* t  = r->t;
    const Type* to = held(x->t);
    if (t->kind == TY_ARRAY && t->endless) {
        const u32 u    = spv_scalar(e, TY_U32);
        const u32 i    = spv_convert(e, ty_of(e->m, TY_U32), x->b->t, spv_expr(e, x->b));
        const u32 last = spv_value(e, OP_I_SUB, u, IDS(runtime_length(e, r), spv_uint(e, 1)));
        spv_step_into(e, r, spv_ext(e, 38, u, IDS(i, last)), to);
        return;
    }
    const u32 n = t->kind == TY_ARRAY ? wgsl_count(e->m, t) : t->n;
    spv_step_into(e, r, spv_clamped(e, x->b, n), to);
}

/**
 * Give a value a place of its own, so that parts of it can be named by an index.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @param r (SpRef*)
 * @return (void)
 */
static void spill(Spv* e, const Expr* x, SpRef* r) {
    const Type* t = held(x->t);
    const u32 var = spv_variable(e, spv_type(e, t, false));
    spv_code(e, OP_STORE, IDS(var, spv_expr(e, x)));
    *r = (SpRef){.base = var, .sc = SC_FUNCTION, .t = t, .root = t};
}

/**
 * Name the memory of a variable.
 * @param e (Spv*)
 * @param d (const Decl*)
 * @param r (SpRef*)
 * @return (void)
 */
static void ref_variable(Spv* e, const Decl* d, SpRef* r) {
    const SpLocal* l = &e->locals[d->id];
    if (l->ref)
        *r = *l->ref;
    else if (d->kind == D_VAR && e->shared[d->id].base)
        *r = e->shared[d->id];
    else if (l->var)
        *r = (SpRef){.base = l->var, .sc = SC_FUNCTION, .t = d->t, .root = d->t};
    else
        wgsl_fail(e->m, d->tok, "this is not there here");
}

/**
 * Name the memory that an expression of a pointer type points to.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @param to (SpRef*)
 * @return (void)
 */
void spv_pointee(Spv* e, const Expr* x, SpRef* to) {
    if (x->kind == EX_ADDRESS) {
        spv_ref(e, x->a, to);
        return;
    }
    const SpLocal* l = x->kind == EX_NAME ? &e->locals[x->d->id] : NULL;
    if (!l || !l->ref)
        wgsl_fail(e->m, x->tok, "a pointer of this kind is not possible here");
    *to = *l->ref;
    for (u32 i = 0; i < to->n; i++)
        if (to->idx[i] >> 31) {
            const u32 var = to->idx[i] & 0x7FFFFFFFu;
            to->idx[i]    = spv_value(e, OP_LOAD, spv_scalar(e, TY_U32), IDS(var));
        }
}

/**
 * Name the memory that an expression stands for, or a place that holds its value.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @param r (SpRef*)
 * @return (void)
 */
void spv_ref(Spv* e, const Expr* x, SpRef* r) {
    if (x == e->twice) {
        *r = *e->twice_ref;
        return;
    }
    switch ((ExprKind)x->kind) {
    case EX_NAME:
        if (x->v || x->late)
            break;
        ref_variable(e, x->d, r);
        return;
    case EX_DEREF:
        spv_pointee(e, x->a, r);
        return;
    case EX_MEMBER:
    case EX_INDEX:
        if (x->nswizzle > 1)
            break;
        if (x->a->t->kind == TY_PTR)
            spv_pointee(e, x->a, r);
        else
            spv_ref(e, x->a, r);
        if (x->kind == EX_INDEX)
            index_into(e, x, r);
        else if (x->nswizzle)
            spv_step_into(e, r, spv_uint(e, x->swizzle[0]), held(x->t));
        else
            spv_step_into(e, r, spv_uint(e, x->member), held(x->t));
        return;
    default:
        break;
    }
    spill(e, x, r);
}

/**
 * Turn numbers of one kind into another, each by itself.
 * @param e (Spv*)
 * @param to (const Type*) a number or vector
 * @param from (const Type*) with as many numbers
 * @param value (u32)
 * @return (u32)
 */
u32 spv_convert(Spv* e, const Type* to, const Type* from, u32 value) {
    const TypeKind a = (TypeKind)ty_scalar(from)->kind, b = (TypeKind)ty_scalar(to)->kind;
    const u32 n    = to->kind == TY_VEC ? to->n : 1;
    const u32 type = spv_vector(e, b, n);
    if (a == b)
        return value;
    if (a == TY_BOOL) {
        const u32 one  = b == TY_F32   ? spv_float(e, 1)
                         : b == TY_I32 ? spv_int(e, 1)
                                       : spv_uint(e, 1);
        const u32 ones = spv_splat(e, type, one, n);
        return spv_value(e, OP_SELECT, type, IDS(value, ones, spv_zero(e, type)));
    }
    if (b == TY_BOOL) {
        const u32 zero = spv_zero(e, spv_vector(e, a, n));
        return spv_value(e, a == TY_F32 ? OP_F_NOT_EQUAL : OP_I_NOT_EQUAL, type, IDS(value, zero));
    }
    if (a == TY_F32) {
        const u32 f    = spv_vector(e, a, n);
        const f32 low  = b == TY_I32 ? -2147483648.0f : 0.0f;
        const f32 high = b == TY_I32 ? 2147483520.0f : 4294967040.0f;
        const u32 in   = spv_ext(e, 81, f,
                                 IDS(value, spv_splat(e, f, spv_float(e, low), n),
                                     spv_splat(e, f, spv_float(e, high), n)));
        return spv_value(e, b == TY_I32 ? OP_F_TO_S : OP_F_TO_U, type, IDS(in));
    }
    if (b == TY_F32)
        return spv_value(e, a == TY_I32 ? OP_S_TO_F : OP_U_TO_F, type, IDS(value));
    return spv_value(e, OP_BITCAST, type, IDS(value));
}

/**
 * Divide whole numbers; where that is not defined, divide by one instead.
 * @param e (Spv*)
 * @param op (u32) '/' or '%'
 * @param t (const Type*)
 * @param x (u32)
 * @param y (u32)
 * @return (u32)
 */
static u32 whole_division(Spv* e, u32 op, const Type* t, u32 x, u32 y) {
    const bool sign = ty_scalar(t)->kind == TY_I32;
    const u32 n     = t->kind == TY_VEC ? t->n : 1;
    const u32 type  = spv_type(e, t, false);
    const u32 truth = spv_vector(e, TY_BOOL, n);
    const u32 one   = spv_splat(e, type, sign ? spv_int(e, 1) : spv_uint(e, 1), n);
    u32 bad         = spv_value(e, OP_I_EQUAL, truth, IDS(y, spv_zero(e, type)));
    if (sign) {
        const u32 least = spv_splat(e, type, spv_int(e, INT32_MIN), n);
        const u32 minus = spv_splat(e, type, spv_int(e, -1), n);
        const u32 low   = spv_value(e, OP_I_EQUAL, truth, IDS(x, least));
        const u32 neg   = spv_value(e, OP_I_EQUAL, truth, IDS(y, minus));
        const u32 both  = spv_value(e, OP_LOGICAL_AND, truth, IDS(low, neg));
        bad             = spv_value(e, OP_LOGICAL_OR, truth, IDS(bad, both));
    }
    const u32 by  = spv_value(e, OP_SELECT, type, IDS(bad, one, y));
    const u32 do_ = op == '/' ? sign ? OP_S_DIV : OP_U_DIV : sign ? OP_S_REM : OP_U_MOD;
    return spv_value(e, do_, type, IDS(x, by));
}

/**
 * Return the instruction of an operator between numbers of one kind, or 0.
 * @param op (u32)
 * @param k (TypeKind)
 * @return (u32)
 */
static u32 operator_of(u32 op, TypeKind k) {
    static const struct {
        u32 op;
        u16 f, i, u, b;
    } table[] = {
        {'+', OP_F_ADD, OP_I_ADD, OP_I_ADD, 0},
        {'-', OP_F_SUB, OP_I_SUB, OP_I_SUB, 0},
        {'*', OP_F_MUL, OP_I_MUL, OP_I_MUL, 0},
        {'/', OP_F_DIV, 0, 0, 0},
        {'%', OP_F_REM, 0, 0, 0},
        {'<', OP_F_LESS, OP_S_LESS, OP_U_LESS, 0},
        {'>', OP_F_GREATER, OP_S_GREATER, OP_U_GREATER, 0},
        {OP2('<', '='), OP_F_LESS_EQUAL, OP_S_LESS_EQUAL, OP_U_LESS_EQUAL, 0},
        {OP2('>', '='), OP_F_GREATER_EQUAL, OP_S_GREATER_EQUAL, OP_U_GREATER_EQUAL, 0},
        {OP2('=', '='), OP_F_EQUAL, OP_I_EQUAL, OP_I_EQUAL, OP_LOGICAL_EQUAL},
        {OP2('!', '='), OP_F_NOT_EQUAL, OP_I_NOT_EQUAL, OP_I_NOT_EQUAL, OP_LOGICAL_NOT_EQUAL},
        {'&', 0, OP_BIT_AND, OP_BIT_AND, OP_LOGICAL_AND},
        {'|', 0, OP_BIT_OR, OP_BIT_OR, OP_LOGICAL_OR},
        {'^', 0, OP_BIT_XOR, OP_BIT_XOR, 0},
        {OP2('&', '&'), 0, 0, 0, OP_LOGICAL_AND},
        {OP2('|', '|'), 0, 0, 0, OP_LOGICAL_OR},
    };

    for (size_t i = 0; i < ARRAY_LEN(table); i++)
        if (table[i].op == op)
            return k == TY_F32    ? table[i].f
                   : k == TY_I32  ? table[i].i
                   : k == TY_U32  ? table[i].u
                   : k == TY_BOOL ? table[i].b
                                  : 0;
    return 0;
}

/**
 * Multiply where one side is a matrix.
 * @param e (Spv*)
 * @param t (const Type*) of what comes out
 * @param a (const Type*)
 * @param b (const Type*)
 * @param x (u32)
 * @param y (u32)
 * @return (u32)
 */
static u32 matrix_product(Spv* e, const Type* t, const Type* a, const Type* b, u32 x, u32 y) {
    const u32 type = spv_type(e, t, false);
    if (a->kind == TY_MAT && b->kind == TY_MAT)
        return spv_value(e, OP_MATRIX_TIMES_MATRIX, type, IDS(x, y));
    if (a->kind == TY_MAT && b->kind == TY_VEC)
        return spv_value(e, OP_MATRIX_TIMES_VECTOR, type, IDS(x, y));
    if (b->kind == TY_MAT && a->kind == TY_VEC)
        return spv_value(e, OP_VECTOR_TIMES_MATRIX, type, IDS(x, y));
    return spv_value(e, OP_MATRIX_TIMES_SCALAR, type,
                     IDS(a->kind == TY_MAT ? x : y, a->kind == TY_MAT ? y : x));
}

/**
 * Add or subtract matrices, column by column.
 * @param e (Spv*)
 * @param op (u32) '+' or '-'
 * @param t (const Type*)
 * @param x (u32)
 * @param y (u32)
 * @return (u32)
 */
static u32 matrix_sum(Spv* e, u32 op, const Type* t, u32 x, u32 y) {
    const u32 column = spv_vector(e, (TypeKind)t->of->kind, t->rows);
    u32 all[4];
    for (u32 i = 0; i < t->n; i++) {
        const u32 a = spv_value(e, OP_COMPOSITE_EXTRACT, column, IDS(x, i));
        const u32 b = spv_value(e, OP_COMPOSITE_EXTRACT, column, IDS(y, i));
        all[i]      = spv_value(e, op == '+' ? OP_F_ADD : OP_F_SUB, column, IDS(a, b));
    }
    return spv_value(e, OP_COMPOSITE_CONSTRUCT, spv_type(e, t, false), all, t->n);
}

/**
 * Apply an operator to two values.
 * @param e (Spv*)
 * @param op (u32)
 * @param t (const Type*) of what comes out
 * @param a (const Type*) of the first
 * @param b (const Type*) of the second
 * @param x (u32)
 * @param y (u32)
 * @return (u32)
 */
u32 spv_binary_of(Spv* e, u32 op, const Type* t, const Type* a, const Type* b, u32 x, u32 y) {
    const bool grid = a->kind == TY_MAT || b->kind == TY_MAT;
    if (grid && op == '*')
        return matrix_product(e, t, a, b, x, y);
    if (grid)
        return matrix_sum(e, op, t, x, y);
    const u32 n      = a->kind == TY_VEC ? a->n : b->kind == TY_VEC ? b->n : 1;
    const TypeKind k = (TypeKind)ty_scalar(a)->kind;
    if (a->kind != TY_VEC)
        x = spv_splat(e, spv_vector(e, k, n), x, n);
    if (b->kind != TY_VEC)
        y = spv_splat(e, spv_vector(e, (TypeKind)ty_scalar(b)->kind, n), y, n);
    const u32 type = spv_type(e, t, false);
    if (op == OP2('<', '<') || op == OP2('>', '>')) {
        const u32 u    = spv_vector(e, TY_U32, n);
        const u32 mask = spv_splat(e, u, spv_uint(e, 31), n);
        const u32 by   = spv_value(e, OP_BIT_AND, u, IDS(y, mask));
        const u32 do_  = op == OP2('<', '<') ? OP_SHIFT_LEFT
                         : k == TY_I32       ? OP_SHIFT_RIGHT
                                             : OP_SHIFT_RIGHT_LOGICAL;
        return spv_value(e, do_, type, IDS(x, by));
    }
    if ((op == '/' || op == '%') && k != TY_F32) {
        const Type* s = ty_of(e->m, k);
        return whole_division(e, op, n > 1 ? ty_vec(e->m, s, (int)n) : s, x, y);
    }
    const u32 do_ = operator_of(op, k);
    if (!do_)
        wgsl_fail(e->m, e->m->fn->tok, "this operator is not possible here");
    return spv_value(e, do_, type, IDS(x, y));
}

/**
 * Tell whether the second side of && or || has to be skipped, because it calls a function.
 * @param x (const Expr*)
 * @return (bool)
 */
static bool calls(const Expr* x) {
    if (!x || x->v)
        return false;
    bool any = x->kind == EX_CALL && (x->call == CALL_FN || x->call == CALL_BUILTIN);
    for (u32 i = 0; !any && i < x->nargs; i++)
        any = calls(x->args[i]);
    return any || calls(x->a) || calls(x->b);
}

/**
 * Write && or || whose second side must only run when the first does not decide.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 short_circuit(Spv* e, const Expr* x) {
    const u32 bool_ = spv_scalar(e, TY_BOOL);
    const u32 var   = spv_variable(e, bool_);
    const u32 more = spv_new(e), end = spv_new(e);
    const u32 first = spv_expr(e, x->a);
    const bool and_ = x->op == OP2('&', '&');
    spv_code(e, OP_STORE, IDS(var, first));
    spv_code(e, OP_SELECTION_MERGE, IDS(end, 0));
    spv_code(e, OP_BRANCH_IF, IDS(first, and_ ? more : end, and_ ? end : more));
    spv_label(e, more);
    const u32 second = spv_expr(e, x->b);
    spv_code(e, OP_STORE, IDS(var, second));
    spv_branch(e, end);
    spv_label(e, end);
    return spv_value(e, OP_LOAD, bool_, IDS(var));
}

/**
 * Write an operator before a value.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 unary(Spv* e, const Expr* x) {
    const u32 value = spv_expr(e, x->a);
    const u32 type  = spv_type(e, x->t, false);
    const bool real = ty_scalar(x->t)->kind == TY_F32;
    if (x->kind == EX_NOT)
        return spv_value(e, OP_LOGICAL_NOT, type, IDS(value));
    if (x->kind == EX_BITNOT)
        return spv_value(e, OP_NOT, type, IDS(value));
    return spv_value(e, real ? OP_F_NEGATE : OP_S_NEGATE, type, IDS(value));
}

/**
 * Take several numbers of a vector.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
static u32 swizzle(Spv* e, const Expr* x) {
    u32 words[6];
    SpRef r;
    if (x->a->t->kind == TY_PTR) {
        spv_pointee(e, x->a, &r);
        words[0] = spv_load(e, &r);
    } else {
        words[0] = spv_expr(e, x->a);
    }
    words[1] = words[0];
    for (u32 i = 0; i < x->nswizzle; i++)
        words[i + 2] = x->swizzle[i];
    return spv_value(e, OP_VECTOR_SHUFFLE, spv_type(e, x->t, false), words, x->nswizzle + 2u);
}

/**
 * Write a value.
 * @param e (Spv*)
 * @param x (const Expr*)
 * @return (u32)
 */
u32 spv_expr(Spv* e, const Expr* x) {
    const Num* v = x->v ? x->v : x->late ? ex_late(e->m, (Expr*)x) : NULL;
    SpRef r;
    if (e->cut)
        return spv_uint(e, 0);
    if (v)
        return spv_constant(e, x->t, v);
    switch ((ExprKind)x->kind) {
    case EX_CALL:
        return spv_call(e, x);
    case EX_BINARY: {
        if ((x->op == OP2('&', '&') || x->op == OP2('|', '|')) && calls(x->b))
            return short_circuit(e, x);
        const u32 a = spv_expr(e, x->a);
        const u32 b = spv_expr(e, x->b);
        return spv_binary_of(e, x->op, x->t, x->a->t, x->b->t, a, b);
    }
    case EX_NEG:
    case EX_NOT:
    case EX_BITNOT:
        return unary(e, x);
    default:
        break;
    }
    if (x->kind == EX_MEMBER && x->nswizzle > 1)
        return swizzle(e, x);
    spv_ref(e, x, &r);
    return spv_load(e, &r);
}
