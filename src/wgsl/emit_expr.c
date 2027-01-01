#include "emit.h"

/**
 * Return the slot of a variable that is bound from outside.
 * @param e (const Emit*)
 * @param d (const Decl*)
 * @return (u32)
 */
u32 em_slot(const Emit* e, const Decl* d) {
    for (size_t i = 0; i < e->in->nslots; i++)
        if (e->in->slots[i].group == d->group && e->in->slots[i].binding == d->binding)
            return e->in->slots[i].slot;
    wgsl_fail(e->m, d->tok, "this variable is not in the layout of the pipeline");
}

/**
 * Tell whether a parameter of this type comes with the size of its memory.
 * @param t (const Type*)
 * @return (bool)
 */
bool em_measured(const Type* t) { return t->kind == TY_PTR && t->of->endless; }

/**
 * Tell whether an expression calls a function of the shader, so that it must run only once.
 * @param x (const Expr*)
 * @return (bool)
 */
bool em_calls(const Expr* x) {
    if (!x || x->v)
        return false;
    bool any = x->kind == EX_CALL && (x->call == CALL_FN || x->call == CALL_BUILTIN);
    for (u32 i = 0; !any && i < x->nargs; i++)
        any = em_calls(x->args[i]);
    return any || em_calls(x->a) || em_calls(x->b);
}

/**
 * Tell whether what em_ref writes for an expression is packed.
 * @param x (const Expr*)
 * @return (bool)
 */
static bool is_packed(const Expr* x) {
    if (!em_packs(ty_loaded(x->t)))
        return false;
    switch ((ExprKind)x->kind) {
    case EX_MEMBER:
        return !x->nswizzle;
    case EX_DEREF:
        return true;
    case EX_NAME:
        return x->d->kind == D_VAR && x->d->space != SP_PRIVATE;
    default:
        return false;
    }
}

/**
 * Write what has elements or members: memory, what a pointer points to, or a value.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
static void whole(Emit* e, Buf* b, const Expr* x) {
    if (x->t->kind == TY_PTR) {
        if (x->t->of->kind == TY_ARRAY && x->t->of->endless) {
            em_val(e, b, x);
            return;
        }
        buf_puts(b, S("(*"));
        em_val(e, b, x);
        buf_putc(b, ')');
    } else if (x->v || x->late || x->kind == EX_CALL || x->kind == EX_BINARY || x->kind == EX_NEG ||
               x->kind == EX_NOT || x->kind == EX_BITNOT || (x->kind == EX_MEMBER && x->nswizzle)) {
        buf_putc(b, '(');
        em_val(e, b, x);
        buf_putc(b, ')');
    } else {
        em_ref(e, b, x);
    }
}

/**
 * Write an index that is inside whatever it is.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*) a[i]
 * @return (void)
 */
static void index_text(Emit* e, Buf* b, const Expr* x) {
    const Type* t   = x->a->t->kind == TY_PTR || x->a->t->kind == TY_REF ? x->a->t->of : x->a->t;
    const Expr* i   = x->b;
    const bool many = t->kind == TY_ARRAY && t->endless;
    const u32 n     = many ? 0 : t->kind == TY_ARRAY ? wgsl_count(e->m, t) : t->n;
    if (i->v && !many) {
        buf_printf(b, "%u", (u32)MIN((u64)i->v->i, n - 1));
        return;
    }
    buf_puts(b, S("min(uint("));
    em_val(e, b, i);
    if (many) {
        const u64 stride = (t->of->size + t->of->align - 1) / t->of->align * t->of->align;
        buf_puts(b, S("),"));
        em_extent(e, b, x->a);
        buf_printf(b, "/%lluu-1u)", (unsigned long long)stride);
    } else {
        buf_printf(b, "),%uu)", n - 1);
    }
}

/**
 * Write a name.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param d (const Decl*)
 * @return (void)
 */
static void name(Emit* e, Buf* b, const Decl* d) {
    UNUSED(e);
    if (d->kind != D_VAR)
        buf_printf(b, "v%u", d->id);
    else if (d->space == SP_PRIVATE || d->space == SP_HANDLE ||
             (d->t->kind == TY_ARRAY && d->t->endless))
        buf_printf(b, "g.v%u", d->id);
    else
        buf_printf(b, "(*g.v%u)", d->id);
}

/**
 * Write memory: something that can be assigned to, or a part of a value.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
void em_ref(Emit* e, Buf* b, const Expr* x) {
    if (x == e->twice) {
        buf_puts(b, S("(*p)"));
        return;
    }
    switch ((ExprKind)x->kind) {
    case EX_NAME:
        name(e, b, x->d);
        break;
    case EX_DEREF:
        whole(e, b, x->a);
        break;
    case EX_MEMBER:
        whole(e, b, x->a);
        if (x->nswizzle)
            buf_printf(b, "[%u]", x->swizzle[0]);
        else
            buf_printf(b, ".m%u", x->member);
        break;
    case EX_INDEX: {
        const Type* t = x->a->t->kind == TY_PTR || x->a->t->kind == TY_REF ? x->a->t->of : x->a->t;
        whole(e, b, x->a);
        buf_puts(b, t->kind == TY_ARRAY && !t->endless ? S(".e[") : S("["));
        index_text(e, b, x);
        buf_putc(b, ']');
        break;
    }
    default:
        em_val(e, b, x);
        break;
    }
}

/**
 * Write a pointer to memory.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*) the memory
 * @return (void)
 */
void em_address(Emit* e, Buf* b, const Expr* x) {
    const Type* t = x->t;
    if (t->of->kind == TY_ARRAY && t->of->endless) {
        em_ref(e, b, x);
        return;
    }
    buf_puts(b, S("(("));
    em_type(e, b, ty_pointer(e->m, false, t->of, (Space)t->space, (WgslAccess)t->access));
    buf_puts(b, S(")&"));
    em_ref(e, b, x);
    buf_putc(b, ')');
}

/**
 * Write a value as an operand of a type that may have more numbers.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @param t (const Type*)
 * @return (void)
 */
static void operand(Emit* e, Buf* b, const Expr* x, const Type* t) {
    const bool wider = t->kind == TY_VEC && ty_is_scalar(x->t);
    if (wider)
        em_type(e, b, t);
    if (wider)
        buf_putc(b, '(');
    em_val(e, b, x);
    if (wider)
        buf_putc(b, ')');
}

/**
 * Write a call of a function with both operands.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param f (const char*)
 * @param x (const Expr*)
 * @return (void)
 */
static void both(Emit* e, Buf* b, const char* f, const Expr* x) {
    buf_printf(b, "%s(", f);
    operand(e, b, x->a, x->t);
    buf_putc(b, ',');
    operand(e, b, x->b, x->t);
    buf_putc(b, ')');
}

/**
 * Write a sum, difference or product of i32, which wraps around: in Metal only that of u32 does.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
static void wrapping(Emit* e, Buf* b, const Expr* x) {
    const Type* u = ty_shape(e->m, x->t, ty_of(e->m, TY_U32));
    buf_puts(b, S("as_type<"));
    em_type(e, b, x->t);
    buf_puts(b, S(">("));
    for (int side = 0; side < 2; side++) {
        buf_puts(b, S("as_type<"));
        em_type(e, b, u);
        buf_puts(b, S(">("));
        operand(e, b, side ? x->b : x->a, x->t);
        buf_putc(b, ')');
        if (!side)
            buf_putc(b, (char)x->op);
    }
    buf_putc(b, ')');
}

/**
 * Write a shift.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
static void shift(Emit* e, Buf* b, const Expr* x) {
    const bool wraps = x->op == OP2('<', '<') && ty_scalar(x->t)->kind == TY_I32;
    if (wraps) {
        buf_puts(b, S("as_type<"));
        em_type(e, b, x->t);
        buf_puts(b, S(">(as_type<"));
        em_type(e, b, ty_shape(e->m, x->t, ty_of(e->m, TY_U32)));
        buf_puts(b, S(">("));
    } else {
        buf_puts(b, S("(("));
    }
    em_val(e, b, x->a);
    buf_puts(b, x->op == OP2('<', '<') ? S(")<<((") : S(")>>(("));
    em_val(e, b, x->b);
    buf_puts(b, S(")&31u))"));
}

/**
 * Write an operator between two values.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
static void binary(Emit* e, Buf* b, const Expr* x) {
    const u32 op    = x->op;
    const Type* s   = ty_scalar(x->a->t);
    const bool grid = x->a->t->kind == TY_MAT || x->b->t->kind == TY_MAT;
    const bool bits = op == '&' || op == '|';
    if (op == OP2('<', '<') || op == OP2('>', '>')) {
        shift(e, b, x);
    } else if ((op == '/' || op == '%') && ty_is_int(s)) {
        both(e, b, op == '/' ? "w_div" : "w_mod", x);
    } else if (op == '%') {
        both(e, b, "fmod", x);
    } else if ((op == '+' || op == '-' || op == '*') && s->kind == TY_I32) {
        wrapping(e, b, x);
    } else {
        const char text[4] = {(char)op, (char)(op >> 8                      ? op >> 8
                                               : bits && s->kind == TY_BOOL ? op
                                                                            : 0)};
        buf_putc(b, '(');
        if (grid)
            em_val(e, b, x->a);
        else
            operand(e, b, x->a, op < 256 ? x->t : x->a->t);
        buf_puts(b, str_c(text));
        if (grid)
            em_val(e, b, x->b);
        else
            operand(e, b, x->b, op < 256 && x->t->kind == TY_VEC ? x->t : x->b->t);
        buf_putc(b, ')');
    }
}

/**
 * Write an operator before a value.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
static void unary(Emit* e, Buf* b, const Expr* x) {
    if (x->kind == EX_NEG && ty_scalar(x->t)->kind == TY_I32) {
        buf_puts(b, S("as_type<"));
        em_type(e, b, x->t);
        buf_puts(b, S(">(0u-as_type<"));
        em_type(e, b, ty_shape(e->m, x->t, ty_of(e->m, TY_U32)));
        buf_puts(b, S(">("));
        em_val(e, b, x->a);
        buf_puts(b, S("))"));
        return;
    }
    buf_puts(b, x->kind == EX_NEG ? S("(-") : x->kind == EX_NOT ? S("(!") : S("(~"));
    em_val(e, b, x->a);
    buf_putc(b, ')');
}

/**
 * Write a part of a vector with several numbers.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
static void swizzle(Emit* e, Buf* b, const Expr* x) {
    const Expr* a = x->a;
    if (a->t->kind == TY_PTR) {
        em_type(e, b, a->t->of);
        whole(e, b, a);
    } else {
        em_val(e, b, a);
    }
    buf_putc(b, '.');
    for (int i = 0; i < x->nswizzle; i++)
        buf_putc(b, "xyzw"[x->swizzle[i]]);
}

/**
 * Write a value.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param x (const Expr*)
 * @return (void)
 */
void em_val(Emit* e, Buf* b, const Expr* x) {
    e->cut |= b->n > WGSL_MSL_MAX;
    if (e->cut)
        return;
    const Num* v = x->v ? x->v : x->late ? ex_late(e->m, (Expr*)x) : NULL;
    if (v) {
        em_value(e, b, x->t, v);
        return;
    }
    switch ((ExprKind)x->kind) {
    case EX_CALL:
        em_call(e, b, x);
        break;
    case EX_BINARY:
        binary(e, b, x);
        break;
    case EX_NEG:
    case EX_NOT:
    case EX_BITNOT:
        unary(e, b, x);
        break;
    case EX_ADDRESS:
        em_address(e, b, x->a);
        break;
    default:
        if (x->kind == EX_MEMBER && x->nswizzle > 1) {
            swizzle(e, b, x);
        } else if (is_packed(x) || x == e->twice) {
            em_type(e, b, ty_loaded(x->t));
            buf_putc(b, '(');
            em_ref(e, b, x);
            buf_putc(b, ')');
        } else {
            em_ref(e, b, x);
        }
        break;
    }
}
