#include "jit_emit.h"

/**
 * Second operand of an instruction as a double: a register or its immediate, in d5.
 * @param j (Jit*)
 * @param imm (bool)
 * @param r (u32)
 * @param k (i32)
 * @return (u32)
 */
static u32 second_f64(Jit* j, bool imm, u32 r, i32 k) {
    if (!imm)
        return use_f64(j, r);
    f64 d = k;
    u64 bits;
    memcpy(&bits, &d, 8);
    a_imm(&j->a, 16, bits);
    a_fmov_dx(&j->a, 5, 16);
    return 5;
}

/**
 * Leave when a product of integers is -0: zero with a negative factor. dst is the product.
 * @param j (Jit*)
 * @param dst (u32)
 * @param x (u32)
 * @param y (u32)
 * @return (void)
 */
static void check_minus_zero(Jit* j, u32 dst, u32 x, u32 y) {
    Asm* a   = &j->a;
    Label ok = label_new(a);
    a_cbnz(a, 0, dst, ok);
    a_orr(a, 0, 0, x, y);
    a_cmpi(a, 0, 0, 0);
    a_bcc(a, CC_LT, bail(j));
    bind(a, ok);
}

/**
 * Remainder of integers, the first not negative and the second positive; others go to `out`.
 * @param j (Jit*)
 * @param dst (u32)
 * @param x (u32)
 * @param y (u32)
 * @param out (Label)
 * @return (void)
 */
static void int_mod(Jit* j, u32 dst, u32 x, u32 y, Label out) {
    Asm* a = &j->a;
    a_cmpi(a, 0, x, 0);
    a_bcc(a, CC_LT, out);
    a_cmpi(a, 0, y, 0);
    a_bcc(a, CC_LE, out);
    a_sdiv(a, 0, 1, x, y);
    a_msub(a, 0, dst, 1, y, x);
}

/**
 * Remainder of an integer that is not negative and a positive constant; other integers go to `out`.
 * @param j (Jit*)
 * @param dst (u32)
 * @param x (u32)
 * @param k (u32)
 * @param out (Label)
 * @return (void)
 */
static void int_mod_const(Jit* j, u32 dst, u32 x, u32 k, Label out) {
    Asm* a = &j->a;
    if (j->positive != j->i.p[2]) {
        a_cmpi(a, 0, x, 0);
        a_bcc(a, CC_LT, out);
    }
    if (!(k & (k - 1))) {
        a_andi(a, dst, x, k - 1, 0);
        return;
    }
    u32 s = 63 - (u32)__builtin_clz(k - 1);
    a_imm(a, 0, ((u64)1 << s) / k + 1);
    a_umull(a, 0, x, 0);
    a_lsri(a, 0, 0, s);
    a_imm(a, 1, k);
    a_msub(a, 0, dst, 0, 1, x);
}

/**
 * Tell whether a register is known to have an integer constant.
 * @param j (Jit*)
 * @param r (u32)
 * @param k (i32*)
 * @return (bool)
 */
static bool known_int(Jit* j, u32 r, i32* k) {
    const Held* v = held(j, r);
    if (!v || !v->known || !js_is_int(v->k))
        return false;
    *k = js_as_int(v->k);
    return true;
}

/**
 * Add or subtract integers; an overflow goes to `out`.
 * @param j (Jit*)
 * @param dst (u32)
 * @param x (u32)
 * @param imm (bool)
 * @param y (u32)
 * @param k (i32)
 * @param out (Label)
 * @return (void)
 */
static void int_add(Jit* j, u32 dst, u32 x, bool imm, u32 y, i32 k, Label out) {
    Asm* a = &j->a;
    if (imm && k >= 0 && k < 4096)
        a_addsi(a, 0, dst, x, (u32)k);
    else if (imm && k < 0 && k > -4096)
        a_subsi(a, 0, dst, x, (u32)-k);
    else {
        if (imm) {
            a_imm(a, 0, (u32)k);
            y = 0;
        }
        a_adds(a, 0, dst, x, y);
    }
    a_bcc(a, CC_VS, out);
}

enum { LOW_ON = 1, LOW_END = 2, LOW_IMM = 4 };

static const u8 low_reads[256] = {
    [OP_ADD]   = LOW_ON,
    [OP_SUB]   = LOW_ON,
    [OP_ADDI]  = LOW_ON | LOW_IMM,
    [OP_SUBI]  = LOW_ON | LOW_IMM,
    [OP_BAND]  = LOW_END,
    [OP_BOR]   = LOW_END,
    [OP_BXOR]  = LOW_END,
    [OP_BANDI] = LOW_END | LOW_IMM,
    [OP_BORI]  = LOW_END | LOW_IMM,
    [OP_SHLI]  = LOW_END | LOW_IMM,
    [OP_SHRI]  = LOW_END | LOW_IMM,
};

typedef enum { LOW_NO, LOW_YES, LOW_WIDE } LowBits;

/**
 * Go past the instructions that have nothing to do with a register.
 * @param j (const Jit*)
 * @param i (JitIns*) becomes the first that has, or one that ends this
 * @param live (const u64**) the registers live after it
 * @param t (Types*) the types before it
 * @param r (u32)
 * @return (bool) whether there was one that may leave
 */
static bool skip_others(const Jit* j, JitIns* i, const u64** live, Types* t, u32 r) {
    bool may_leave = false;
    for (u32 n = 0; n < 16; n++) {
        u32 pc = i->pc + i->len;
        if (jflow_mentions(*i, r) || pc >= j->block->end)
            break;
        may_leave |= i->op != OP_LOADK && i->op != OP_LOADI;
        jflow_step(&j->f, *i, t);
        *i = jit_ins(&j->f, pc);
        *live += j->f.words;
    }
    return may_leave;
}

/**
 * Tell whether everything that will read the result of an addition takes only its low 32 bits, as
 * in (a + b + c) | 0; then the overflow of the integers does not matter.
 * @param j (const Jit*)
 * @param i (JitIns)
 * @param live (const u64*) after the instruction
 * @return (LowBits)
 */
static LowBits low_bits(const Jit* j, JitIns i, const u64* live) {
    LowBits res = LOW_YES;
    Types t[JIT_MAX_REGS + 1];
    memcpy(t, j->t, j->f.nregs * sizeof(Types));
    for (u32 depth = 0; depth < 8; depth++) {
        u32 r = i.p[1], pc = i.pc + i.len;
        if (pc >= j->block->end)
            return LOW_NO;
        if (depth)
            jflow_step(&j->f, i, t);
        t[r] = TY_INT;
        i    = jit_ins(&j->f, pc);
        live += j->f.words;
        if (skip_others(j, &i, &live, t, r) && !depth)
            res = LOW_WIDE;
        u32 how = low_reads[i.op];
        if (!how || i.x & FB_OTHER || (reg_in(live, r) && i.p[1] != r))
            return LOW_NO;
        u32 x = i.p[2];
        if (!(how & LOW_IMM)) {
            u32 y = i.p[3], other = x == r ? y : x;
            if (x == y || (x != r && y != r) || t[other] & ~TY_INT)
                return LOW_NO;
        } else if (x != r)
            return LOW_NO;
        if (how & LOW_END)
            return res;
    }
    return LOW_NO;
}

/**
 * Get an integer as 64 bits.
 * @param j (Jit*)
 * @param r (u32)
 * @param tmp (u32)
 * @return (u32)
 */
static u32 use_wide(Jit* j, u32 r, u32 tmp) {
    u32 g = use_int(j, r);
    if (held(j, r)->wide)
        return g;
    a_sxtw(&j->a, tmp, g);
    return tmp;
}

/**
 * Compile an addition or subtraction of integers, or a product with a small number, of which only
 * the low 32 bits count.
 * @param j (Jit*)
 * @param op (u32)
 * @param imm (bool)
 * @param k (i32)
 * @param wide (bool)
 * @return (void)
 */
static void emit_wrapping(Jit* j, u32 op, bool imm, i32 k, bool wide) {
    Asm* a = &j->a;
    u32 rx = j->i.p[2], ry = j->i.p[3], x = wide ? use_wide(j, rx, 1) : use_int(j, rx);
    u32 y = imm ? 2 : wide ? use_wide(j, ry, 2) : use_int(j, ry), dst = new_g(j);
    if (imm)
        a_imm(a, 2, wide ? (u64)(i64)k : (u32)k);
    if (op == OP_ADD)
        a_add(a, wide, dst, x, y);
    else if (op == OP_SUB)
        a_sub(a, wide, dst, x, y);
    else
        a_mul(a, wide, dst, x, y);
    if (wide)
        def_wide(j, j->i.p[1], dst);
    else
        def_int(j, j->i.p[1], dst);
}

/**
 * Compile arithmetic on integers; what does not fit or is not one leaves.
 * @param j (Jit*)
 * @param op (u32)
 * @param imm (bool)
 * @param k (i32)
 * @return (void)
 */
static void emit_int_arith(Jit* j, u32 op, bool imm, i32 k) {
    Asm* a = &j->a;
    if (!imm && op != OP_NEG && known_int(j, j->i.p[3], &k))
        imm = k != INT32_MIN && (op != OP_MOD || k > 0);
    if (op == OP_SUB && imm) {
        op = OP_ADD;
        k  = -k;
    }
    bool single = imm || op == OP_NEG;
    u32 x = use_int(j, j->i.p[2]), y = single ? 0 : use_int(j, j->i.p[3]), dst = new_g(j);
    Label out = bail(j);
    switch (op) {
    case OP_ADD:
        int_add(j, dst, x, imm, y, k, out);
        break;
    case OP_SUB:
        a_subs(a, 0, dst, x, y);
        a_bcc(a, CC_VS, out);
        break;
    case OP_NEG:
        a_subs(a, 0, dst, XZR, x);
        a_bcc(a, CC_VS, out);
        a_cbz(a, 0, dst, out);
        break;
    case OP_MOD:
        if (imm)
            int_mod_const(j, dst, x, (u32)k, out);
        else
            int_mod(j, dst, x, y, out);
        break;
    default:
        if (imm) {
            a_imm(a, 2, (u32)k);
            y = 2;
        }
        a_smull(a, dst, x, y);
        a_cmp_sxtw(a, dst, dst);
        a_bcc(a, CC_NE, out);
        a_movw(a, dst, dst);
        if ((!imm || k <= 0) && low_bits(j, j->i, j->live_out) != LOW_YES)
            check_minus_zero(j, dst, x, y);
    }
    def_int(j, j->i.p[1], dst);
}

/**
 * Leave unless a register has a number, in whatever form it is held.
 * @param j (Jit*)
 * @param r (u32)
 * @return (void)
 */
static void check_number(Jit* j, u32 r) {
    if (!(j->t[r] & ~TY_NUMBER))
        return;
    a_lsri(&j->a, 0, use_box(j, r), 49);
    a_cbz(&j->a, 1, 0, bail(j));
}

/**
 * Leave to `out` unless f is a finite double.
 * @param j (Jit*)
 * @param f (u32)
 * @param out (Label)
 * @return (void)
 */
static void check_finite(Jit* j, u32 f, Label out) {
    Asm* a = &j->a;
    a_fabs(a, 6, f);
    a_imm(a, 16, 0x7FF0000000000000ull);
    a_fmov_dx(a, 7, 16);
    a_fcmp(a, 6, 7);
    a_bcc(a, CC_PL, out);
}

/**
 * Convert a boxed number in g to a double in f.
 * @param a (Asm*)
 * @param f (u32)
 * @param g (u32)
 * @return (void)
 */
static void box_to_f64(Asm* a, u32 f, u32 g) {
    Label is_int = label_new(a), done = label_new(a);
    a_cmp(a, 1, g, X_TAG);
    a_bcc(a, CC_HS, is_int);
    a_add(a, 1, 16, g, X_TAG);
    a_fmov_dx(a, f, 16);
    a_b(a, done);
    bind(a, is_int);
    a_scvtf_w(a, f, g);
    bind(a, done);
}

/**
 * Remainder of finite doubles whose quotient fits in 53 bits; others go to `out`.
 * @param j (Jit*)
 * @param dst (u32)
 * @param x (u32)
 * @param y (u32)
 * @param out (Label)
 * @return (void)
 */
static void f64_mod(Jit* j, u32 dst, u32 x, u32 y, Label out) {
    Asm* a   = &j->a;
    Label nz = label_new(a), done = label_new(a);
    check_finite(j, x, out);
    check_finite(j, y, out);
    a_fcmp0(a, y);
    a_bcc(a, CC_EQ, out);
    a_bcc(a, CC_VS, out);
    a_fdiv(a, 6, x, y);
    a_fabs(a, 7, 6);
    a_imm(a, 16, 0x4340000000000000ull);
    a_fmov_dx(a, 5, 16);
    a_fcmp(a, 7, 5);
    a_bcc(a, CC_HI, out);
    a_bcc(a, CC_VS, out);
    a_frintz(a, 6, 6);
    a_fmsub(a, dst, 6, y, x);
    a_fcmp(a, dst, dst);
    a_bcc(a, CC_VS, out);
    a_fcmp0(a, dst);
    a_bcc(a, CC_NE, nz);
    a_fmov_xd(a, 16, x);
    a_imm(a, 17, 1ull << 63);
    a_and(a, 1, 16, 16, 17);
    a_fmov_dx(a, dst, 16);
    a_b(a, done);
    bind(a, nz);
    a_fabs(a, 6, dst);
    a_fabs(a, 7, y);
    a_fcmp(a, 6, 7);
    a_bcc(a, CC_HS, out);
    a_fmul(a, 6, dst, x);
    a_fcmp0(a, 6);
    a_bcc(a, CC_LT, out);
    bind(a, done);
}

/**
 * Compile a remainder of numbers, with integers and then doubles inlined.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_f64_mod(Jit* j) {
    Asm* a = &j->a;
    u32 ra = j->i.p[2], rb = j->i.p[3];
    check_number(j, ra);
    check_number(j, rb);
    u32 x = use_box(j, ra), y = use_box(j, rb), dst = new_g(j);
    Call call  = {jh_arith, {WORD(j->c->script->cx), WORD(OP_MOD), VALUE(ra), VALUE(rb)}, RES_CALM};
    u32 st     = slow_call(j, call, dst);
    Label slow = slow_label(j, st), f64s = label_new(a), done = label_new(a);
    i32 by    = 0;
    bool easy = known_int(j, rb, &by) && by > 0;
    a_and(a, 1, 0, x, easy ? x : y);
    a_cmp(a, 1, 0, X_TAG);
    a_bcc(a, CC_LO, f64s);
    if (easy)
        int_mod_const(j, dst, x, (u32)by, f64s);
    else
        int_mod(j, dst, x, y, f64s);
    a_tag_int(a, dst, dst);
    a_b(a, done);
    bind(a, f64s);
    u32 fx = new_f(j), fy = new_f(j), fr = new_f(j);
    box_to_f64(a, fx, x);
    box_to_f64(a, fy, y);
    f64_mod(j, fr, fx, fy, slow);
    box_f64(a, dst, fr);
    bind(a, done);
    rejoin(j, st);
    def_box(j, j->i.p[1], dst);
}

/**
 * Compile arithmetic on numbers as doubles.
 * @param j (Jit*)
 * @param op (u32)
 * @param imm (bool)
 * @param k (i32)
 * @return (void)
 */
static void emit_f64_arith(Jit* j, u32 op, bool imm, i32 k) {
    Asm* a = &j->a;
    if (op == OP_MOD) {
        emit_f64_mod(j);
        return;
    }
    u32 x = use_f64(j, j->i.p[2]);
    u32 y = op == OP_NEG ? 0 : second_f64(j, imm, j->i.p[3], k), f = new_f(j);
    if (op == OP_ADD)
        a_fadd(a, f, x, y);
    else if (op == OP_SUB)
        a_fsub(a, f, x, y);
    else if (op == OP_MUL)
        a_fmul(a, f, x, y);
    else if (op == OP_DIV)
        a_fdiv(a, f, x, y);
    else
        a_fneg(a, f, x);
    def_f64(j, j->i.p[1], f);
}

/**
 * Compile arithmetic that has seen operands other than numbers; additions still try integers.
 * @param j (Jit*)
 * @param op (u32)
 * @param imm (bool)
 * @param k (i32)
 * @return (void)
 */
static void emit_any_arith(Jit* j, u32 op, bool imm, i32 k) {
    Asm* a     = &j->a;
    bool unary = op == OP_INC || op == OP_DEC || op == OP_NEG;
    u32 ra = j->i.p[2], rb = imm || unary ? ra : j->i.p[3], dst;
    Call call = {
        jh_arith,
        {WORD(j->c->script->cx), WORD(op), VALUE(ra), imm || unary ? WORD(js_int(k)) : VALUE(rb)},
        RES_VALUE};
    if (op == OP_ADD && j->t[ra] & TY_INT && j->t[rb] & TY_INT) {
        u32 x = use_box(j, ra), y = use_box(j, rb);
        dst       = new_g(j);
        u32 st    = slow_call(j, call, dst);
        Label out = slow_label(j, st);
        a_and(a, 1, 0, x, y);
        a_cmp(a, 1, 0, X_TAG);
        a_bcc(a, CC_LO, out);
        int_add(j, dst, x, imm, y, k, out);
        a_tag_int(a, dst, dst);
        rejoin(j, st);
    } else {
        call_helper(j, call);
        dst = new_g(j);
        a_mov(a, dst, 0);
    }
    def_box(j, j->i.p[1], dst);
}

/**
 * Compile ADD, SUB, MUL, DIV, MOD and NEG with the forms that have an immediate operand.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_arith(Jit* j) {
    static const struct {
        u8 op, base;
    } forms[] = {{OP_ADDI, OP_ADD}, {OP_SUBI, OP_SUB}, {OP_MULI, OP_MUL}};

    u32 op   = j->i.op;
    bool imm = false;
    for (u32 i = 0; i < ARRAY_LEN(forms); i++)
        if (forms[i].op == j->i.op) {
            op  = forms[i].base;
            imm = true;
        }
    bool step = op == OP_INC || op == OP_DEC;
    i32 k     = imm ? (i16)j->i.p[3] : 0;
    Types ta = j->t[j->i.p[2]], tb = imm || step || op == OP_NEG ? TY_INT : j->t[j->i.p[3]];
    if (jflow_generic(j->i.x, ta, tb)) {
        emit_any_arith(j, op, imm, k);
        return;
    }
    if (step) {
        k   = op == OP_INC ? 1 : -1;
        op  = OP_ADD;
        imm = true;
    }
    bool sums   = op == OP_ADD || op == OP_SUB || (op == OP_MUL && imm);
    LowBits low = sums && !((ta | tb) & ~TY_INT) ? low_bits(j, j->i, j->live_out) : LOW_NO;
    if (low != LOW_NO) {
        emit_wrapping(j, op, imm, k, low == LOW_WIDE);
        return;
    }
    if (jflow_doubles(j->i.x, ta, tb) || op == OP_DIV) {
        emit_f64_arith(j, op, imm, k);
        return;
    }
    emit_int_arith(j, op, imm, k);
}

/**
 * Compile the shifts, with the amount in a register or known.
 * @param j (Jit*)
 * @param op (u32)
 * @param dst (u32)
 * @param x (u32)
 * @param y (u32)
 * @param imm (bool)
 * @param k (u32)
 * @return (void)
 */
static void emit_shift(Jit* j, u32 op, u32 dst, u32 x, u32 y, bool imm, u32 k) {
    Asm* a = &j->a;
    if (op == OP_SHL && imm)
        a_lsli32(a, dst, x, k);
    else if (op == OP_SHL)
        a_lslv(a, 0, dst, x, y);
    else if (op == OP_SHR && imm)
        a_asri32(a, dst, x, k);
    else if (op == OP_SHR)
        a_asrv(a, 0, dst, x, y);
    else if (imm)
        a_lsri32(a, dst, x, k);
    else
        a_lsrv(a, 0, dst, x, y);
}

/**
 * Compile &, | and ^ of 32-bit integers.
 * @param a (Asm*)
 * @param op (u32)
 * @param dst (u32)
 * @param x (u32)
 * @param y (u32) the second operand, unless it is k
 * @param imm (bool)
 * @param k (u32)
 * @return (void)
 */
static void emit_mask(Asm* a, u32 op, u32 dst, u32 x, u32 y, bool imm, u32 k) {
    if (op == OP_BAND && imm)
        a_andi(a, dst, x, k, 2);
    else if (op == OP_BAND)
        a_and(a, 0, dst, x, y);
    else if (op == OP_BOR && imm && !k)
        a_movw(a, dst, x);
    else if (op == OP_BOR && imm)
        a_orri(a, dst, x, k, 2);
    else if (op == OP_BOR)
        a_orr(a, 0, dst, x, y);
    else if (imm)
        a_eori(a, dst, x, k, 2);
    else
        a_eor(a, 0, dst, x, y);
}

/**
 * Compile the bitwise instructions.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_bits(Jit* j) {
    static const struct {
        u8 op, base;
    } forms[] = {{OP_BANDI, OP_BAND}, {OP_BORI, OP_BOR},   {OP_SHLI, OP_SHL},
                 {OP_SHRI, OP_SHR},   {OP_USHRI, OP_USHR}, {OP_BNOT, OP_BNOT}};

    Asm* a = &j->a;
    u32 op = j->i.op, ra = j->i.p[2];
    bool imm = false;
    for (u32 i = 0; i < ARRAY_LEN(forms); i++)
        if (forms[i].op == op) {
            op  = forms[i].base;
            imm = true;
            break;
        }
    i32 k    = imm && op != OP_BNOT ? (i16)j->i.p[3] : 0;
    u32 rb   = imm ? NOREG : j->i.p[3];
    Types tb = imm ? TY_INT : j->t[rb];
    if (jflow_generic(j->i.x, j->t[ra], tb)) {
        Call call = {
            jh_arith,
            {WORD(j->c->script->cx), WORD(op), VALUE(ra), imm ? WORD(js_int(k)) : VALUE(rb)},
            RES_VALUE};
        call_helper(j, call);
        u32 dst = new_g(j);
        a_mov(a, dst, 0);
        def_box(j, j->i.p[1], dst);
        return;
    }
    if (!imm && known_int(j, rb, &k))
        imm = true;
    else if (!imm && op <= OP_BXOR && known_int(j, ra, &k)) {
        ra  = rb;
        imm = true;
    }
    u32 x = use_i32(j, ra, 1), y = imm ? 2 : use_i32(j, rb, 2), dst = new_g(j);
    if (op <= OP_BXOR)
        emit_mask(a, op, dst, x, y, imm, (u32)k);
    else if (op == OP_BNOT)
        a_mvn(a, 0, dst, x);
    else
        emit_shift(j, op, dst, x, y, imm, (u32)k & 31);
    if (op != OP_USHR) {
        def_int(j, j->i.p[1], dst);
        if (op == OP_BAND && imm && k >= 0)
            j->positive = j->i.p[1];
        return;
    }
    if (j->i.x & FB_DOUBLE) {
        u32 f = new_f(j);
        a_ucvtf_w(a, f, dst);
        def_f64(j, j->i.p[1], f);
        return;
    }
    if (!imm || !(k & 31)) {
        a_cmpi(a, 0, dst, 0);
        a_bcc(a, CC_LT, bail(j));
    }
    def_int(j, j->i.p[1], dst);
}

/**
 * Set a register to true or false by the flags.
 * @param j (Jit*)
 * @param c (Cond)
 * @return (void)
 */
static void def_condition(Jit* j, Cond c) {
    a_movz(&j->a, 0, (u32)JS_FALSE, 0);
    a_cinc(&j->a, 0, 0, c);
    u32 g = new_g(j);
    a_mov(&j->a, g, 0);
    def_box(j, j->i.p[1], g);
}

/**
 * Jump to where the current instruction jumps when the condition holds.
 * @param j (Jit*)
 * @param c (Cond)
 * @return (void)
 */
static void jump_if(Jit* j, Cond c) {
    u32 target;
    jflow_jump(j->i, &target);
    if (target > j->i.pc) {
        a_bcc(&j->a, c, edge(j, target));
        return;
    }
    Label on = label_new(&j->a);
    hold_at(j, j->f.block_at[target] - 1);
    a_bcc(&j->a, (Cond)(c ^ 1), on);
    emit_edge(j, &j->h, j->f.block_at[target] - 1);
    a_b(&j->a, j->blocks[j->f.block_at[target] - 1].label);
    bind(&j->a, on);
}

typedef struct Order {
    u8 op, form;
    bool negate;
    Cond ints, doubles;
} Order;

#define ORDER(N, INT, DBL)                                                                         \
    [OP_##N] = {OP_##N, 0, false, INT, DBL}, [OP_J##N] = {OP_##N, 1, false, INT, DBL},             \
    [OP_JN##N] = {OP_##N, 1, true, INT, DBL}, [OP_J##N##I] = {OP_##N, 2, false, INT, DBL},         \
    [OP_JN##N##I] = {OP_##N, 2, true, INT, DBL}
static const Order orders[256] = {
    ORDER(LT, CC_LT, CC_MI),
    ORDER(LE, CC_LE, CC_LS),
    ORDER(GT, CC_GT, CC_GT),
    ORDER(GE, CC_GE, CC_GE),
};

/**
 * Compare a register with a small constant, as 32-bit numbers.
 * @param a (Asm*)
 * @param x (u32)
 * @param k (i32)
 * @return (void)
 */
static void compare_int(Asm* a, u32 x, i32 k) {
    if (k >= 0 && k < 4096)
        a_cmpi(a, 0, x, (u32)k);
    else {
        a_imm(a, 0, (u32)k);
        a_cmp(a, 0, x, 0);
    }
}

/**
 * Compare the characters of two strings when one is a constant of one character: x0 becomes 1 when
 * the order holds.
 * @param j (Jit*)
 * @param o (Order)
 * @param ra (u32)
 * @param rb (u32)
 * @param call (Call) for all others
 * @return (bool) false: there is no such constant
 */
static bool order_characters(Jit* j, Order o, u32 ra, u32 rb, Call call) {
    static const Cond holds[][2] = {{CC_LO, CC_HI}, {CC_LS, CC_HS}, {CC_HI, CC_LO}, {CC_HS, CC_LS}};
    i32 a = known_character(j, ra), b = known_character(j, rb);
    u32 r = b < 0 ? rb : ra;
    if ((a < 0 && b < 0) || !(j->t[r] & TY_STRING))
        return false;
    use_box(j, r);
    u32 st = slow_call(j, call, 0);
    compare_character(j, r, (u32)(b < 0 ? a : b), holds[o.op - OP_LT][b < 0], false,
                      slow_label(j, st));
    rejoin(j, st);
    return true;
}

/**
 * Compile <, <=, >, >= and the jumps made of them.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_order(Jit* j) {
    Asm* a   = &j->a;
    Order o  = orders[j->i.op];
    bool imm = o.form == 2;
    u32 ra = j->i.p[o.form ? 1 : 2], rb = imm ? 0 : j->i.p[o.form ? 2 : 3];
    i32 k    = imm ? (i16)j->i.p[2] : 0;
    Types ta = j->t[ra], tb = imm ? TY_INT : j->t[rb];
    Cond c;
    if (jflow_generic(j->i.x, ta, tb)) {
        Call call = {
            jh_compare,
            {WORD(j->c->script->cx), WORD(o.op), VALUE(ra), imm ? WORD(js_int(k)) : VALUE(rb)},
            RES_NEGATIVE};
        if (imm || !order_characters(j, o, ra, rb, call))
            call_helper(j, call);
        a_cmpi(a, 1, 0, 0);
        c = CC_NE;
    } else if (jflow_doubles(j->i.x, ta, tb)) {
        u32 x = use_f64(j, ra);
        a_fcmp(a, x, second_f64(j, imm, rb, k));
        c = o.doubles;
    } else {
        u32 x = use_int(j, ra);
        if (imm)
            compare_int(a, x, k);
        else
            a_cmp(a, 0, x, use_int(j, rb));
        c = o.ints;
    }
    if (o.negate)
        c = (Cond)(c ^ 1);
    if (o.form)
        jump_if(j, c);
    else
        def_condition(j, c);
}

/**
 * Compare anything with null and undefined, which document.all equals too; EQ when it is one.
 * @param j (Jit*)
 * @param r (u32)
 * @return (void)
 */
static void compare_nullish(Jit* j, u32 r) {
    Asm* a     = &j->a;
    u32 v      = use_box(j, r);
    Label done = label_new(a);
    a_movz(a, 1, 8, 0);
    a_orr(a, 1, 1, v, 1);
    a_cmpi(a, 1, 1, (u32)JS_UNDEFINED);
    if (!(j->t[r] & TY_OBJECT))
        return;
    a_bcc(a, CC_EQ, done);
    a_not_cell(a, 1, v);
    a_cmpi(a, 1, 1, 0);
    a_movz(a, 0, 0, 0);
    Label compare = label_new(a);
    a_bcc(a, CC_NE, compare);
    a_ldr(a, 2, 0, v, 0);
    bind(a, compare);
    a_imm(a, 1, (u32)OF_HTMLDDA << 24 | 0xFF);
    a_and(a, 0, 0, 0, 1);
    a_imm(a, 1, (u32)OF_HTMLDDA << 24 | T_OBJECT);
    a_cmp(a, 0, 0, 1);
    bind(a, done);
}

/**
 * After a comparison of the words: x0 becomes 1 when they are equal and 0 when they are two
 * interned strings; everything else goes to `out`.
 * @param j (Jit*)
 * @param v (u32) anything
 * @param s (u32) a string
 * @param out (Label)
 * @return (void)
 */
static void different_names(Jit* j, u32 v, u32 s, Label out) {
    Asm* a     = &j->a;
    Label done = label_new(a);
    a_movz(a, 0, 1, 0);
    a_bcc(a, CC_EQ, done);
    a_not_cell(a, 1, v);
    a_cbnz(a, 1, 1, out);
    a_ldr(a, 2, 1, v, 0);
    a_ldr(a, 2, 2, s, 0);
    a_imm(a, 3, SF_ATOM << 24 | 0xFF);
    a_and(a, 0, 1, 1, 2);
    a_and(a, 0, 1, 1, 3);
    a_imm(a, 3, SF_ATOM << 24 | T_STRING);
    a_cmp(a, 0, 1, 3);
    a_bcc(a, CC_NE, out);
    a_movz(a, 0, 0, 0);
    bind(a, done);
}

/**
 * Compare two values for equality; the condition that holds when they are equal.
 * @param j (Jit*)
 * @param ra (u32)
 * @param rb (u32)
 * @param strict (bool)
 * @return (Cond)
 */
static Cond emit_equal(Jit* j, u32 ra, u32 rb, bool strict) {
    Asm* a   = &j->a;
    Types ta = j->t[ra], tb = j->t[rb], both = ta | tb;
    if (!(both & ~TY_INT)) {
        a_cmp(a, 0, use_any(j, ra), use_any(j, rb));
        return CC_EQ;
    }
    if (!(both & ~TY_NUMBER)) {
        u32 x = use_f64(j, ra);
        a_fcmp(a, x, use_f64(j, rb));
        return CC_EQ;
    }
    if (!strict) {
        bool na = !(ta & ~(TY_UNDEF | TY_NULL)), nb = !(tb & ~(TY_UNDEF | TY_NULL));
        if (na || nb) {
            compare_nullish(j, nb ? ra : rb);
            return CC_EQ;
        }
        call_helper(
            j,
            (Call){jh_loose_equal, {WORD(j->c->script->cx), VALUE(ra), VALUE(rb)}, RES_NEGATIVE});
        a_cmpi(a, 1, 0, 0);
        return CC_NE;
    }
    u32 x = use_box(j, ra), y = use_box(j, rb);
    Types simple = TY_UNDEF | TY_NULL | TY_BOOL | TY_EMPTY;
    if (!(ta & ~simple) || !(tb & ~simple)) {
        a_cmp(a, 1, x, y);
        return CC_EQ;
    }
    u32 st = slow_call(
        j, (Call){jh_strict_equal, {WORD(j->c->script->cx), VALUE(ra), VALUE(rb)}, RES_PLAIN}, 0);
    i32 ca = known_character(j, ra), cb = known_character(j, rb);
    if (ca >= 0 || cb >= 0) {
        compare_character(j, cb < 0 ? rb : ra, (u32)(cb < 0 ? ca : cb), CC_EQ, true,
                          slow_label(j, st));
        rejoin(j, st);
        a_cmpi(a, 1, 0, 0);
        return CC_NE;
    }
    a_cmp(a, 1, x, y);
    if (ta == TY_STRING || tb == TY_STRING) {
        different_names(j, ta == TY_STRING ? y : x, ta == TY_STRING ? x : y, slow_label(j, st));
        rejoin(j, st);
        a_cmpi(a, 1, 0, 0);
        return CC_NE;
    }
    a_bcc(a, CC_NE, slow_label(j, st));
    if (ta & tb & TY_DOUBLE) {
        a_lsri(a, 0, x, 49);
        a_cbnz(a, 1, 0, slow_label(j, st));
    }
    a_movz(a, 0, 1, 0);
    rejoin(j, st);
    a_cmpi(a, 1, 0, 0);
    return CC_NE;
}

/**
 * Compile ==, !=, ===, !== and the jumps made of them.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_equality(Jit* j) {
    u32 op      = j->i.op;
    bool jump   = op == OP_JEQ || op == OP_JNE || op == OP_JSEQ || op == OP_JSNE;
    bool strict = op == OP_SEQ || op == OP_SNE || op == OP_JSEQ || op == OP_JSNE;
    bool negate = op == OP_NE || op == OP_SNE || op == OP_JNE || op == OP_JSNE;
    u32 at      = jump ? 1 : 2;
    Cond c      = emit_equal(j, j->i.p[at], j->i.p[at + 1], strict);
    if (negate)
        c = (Cond)(c ^ 1);
    if (jump)
        jump_if(j, c);
    else
        def_condition(j, c);
}

/**
 * Compile the jumps that compare strictly with a small integer or with undefined, null, true or
 * false.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_jump_constant(Jit* j) {
    Asm* a = &j->a;
    u32 r = j->i.p[1], op = j->i.op;
    bool negate = op == OP_JSNEI || op == OP_JSNEV;
    if (op == OP_JSEQV || op == OP_JSNEV)
        a_cmpi(a, 1, use_box(j, r), j->i.p[2]);
    else if (!(j->t[r] & ~TY_INT))
        compare_int(a, use_any(j, r), (i16)j->i.p[2]);
    else if (!(j->t[r] & ~TY_NUMBER)) {
        u32 x = use_f64(j, r);
        a_fcmp(a, x, second_f64(j, true, 0, (i16)j->i.p[2]));
    } else {
        u32 v      = use_box(j, r);
        Label done = label_new(a);
        a_imm(a, 1, js_int((i16)j->i.p[2]));
        a_cmp(a, 1, v, 1);
        a_bcc(a, CC_EQ, done);
        a_bcc(a, CC_HI, done);
        a_lsri(a, 0, v, 49);
        a_cmpi(a, 1, 0, 0);
        Label no = label_new(a);
        a_bcc(a, CC_EQ, no);
        a_cmp(a, 1, v, X_TAG);
        a_bcc(a, CC_HS, no);
        a_add(a, 1, 0, v, X_TAG);
        a_fmov_dx(a, 4, 0);
        a_fcmp(a, 4, second_f64(j, true, 0, (i16)j->i.p[2]));
        a_equality_flags(a);
        a_b(a, done);
        bind(a, no);
        a_cmpi(a, 1, X_TAG, 0);
        bind(a, done);
    }
    jump_if(j, negate ? CC_NE : CC_EQ);
}

/**
 * Test ToBoolean; the condition that holds when the value is true.
 * @param j (Jit*)
 * @param r (u32)
 * @return (Cond)
 */
static Cond emit_truth(Jit* j, u32 r) {
    Asm* a  = &j->a;
    Types t = j->t[r];
    if (!(t & ~TY_INT)) {
        a_cmpi(a, 0, use_any(j, r), 0);
        return CC_NE;
    }
    u32 v = use_box(j, r);
    if (!(t & ~TY_BOOL)) {
        a_cmpi(a, 1, v, (u32)JS_TRUE);
        return CC_EQ;
    }
    u32 st = slow_call(j, (Call){jh_truthy, {WORD(j->c->script->cx), VALUE(r)}, RES_PLAIN}, 0);
    a_subi(a, 1, 0, v, (u32)JS_FALSE);
    a_cmpi(a, 1, 0, 1);
    a_bcc(a, CC_HI, slow_label(j, st));
    rejoin(j, st);
    a_cmpi(a, 1, 0, 0);
    return CC_NE;
}

/**
 * Compile JT, JF, NOT and the jumps on nullish, undefined and missing values.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_test(Jit* j) {
    Asm* a = &j->a;
    u32 r  = j->i.p[1];
    Cond c;
    switch (j->i.op) {
    case OP_NOT:
        def_condition(j, (Cond)(emit_truth(j, j->i.p[2]) ^ 1));
        return;
    case OP_JT:
        c = emit_truth(j, r);
        break;
    case OP_JF:
        c = (Cond)(emit_truth(j, r) ^ 1);
        break;
    case OP_JNULLISH:
    case OP_JNNULLISH: {
        u32 v = use_box(j, r);
        a_movz(a, 1, 8, 0);
        a_orr(a, 1, 1, v, 1);
        a_cmpi(a, 1, 1, (u32)JS_UNDEFINED);
        c = j->i.op == OP_JNULLISH ? CC_EQ : CC_NE;
        break;
    }
    case OP_JEMPTY:
        a_cmpi(a, 1, use_box(j, r), 0);
        c = CC_EQ;
        break;
    default:
        a_cmpi(a, 1, use_box(j, r), (u32)JS_UNDEFINED);
        c = j->i.op == OP_JUNDEF ? CC_EQ : CC_NE;
    }
    jump_if(j, c);
}

/**
 * Go to a block, unless its code comes next.
 * @param j (Jit*)
 * @param block (u32)
 * @return (void)
 */
void emit_jump_to(Jit* j, u32 block) {
    u32 next = (u32)(j->block - j->f.blocks) + 1;
    hold_at(j, block);
    emit_edge(j, &j->h, block);
    if (j->block->cold || next >= block || !j->f.blocks[next].cold || next + 1 != block)
        a_b(&j->a, j->blocks[block].label);
}

/**
 * Compile an unconditional jump.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_jump(Jit* j) {
    u32 target;
    jflow_jump(j->i, &target);
    emit_jump_to(j, j->f.block_at[target] - 1);
}

/**
 * Stub: the interpreter goes on here, though nothing went wrong.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
void stub_leave(Jit* j, const Stub* s) {
    emit_store_all(j, &s->before, s->live);
    save_pc(j, s->pc);
    a_movz(&j->a, 0, JX_RUN, 0);
    a_b(&j->a, j->tail_exit);
}

/**
 * Let the interpreter go on behind the current instruction.
 * @param j (Jit*)
 * @return (void)
 */
void emit_leave(Jit* j) {
    write_back(j, j->live_out);
    save_pc(j, j->i.pc + j->i.len);
    a_movz(&j->a, 0, JX_RUN, 0);
    a_b(&j->a, j->tail_exit);
}

/**
 * Compile LOOP: count down to the next look at the clock, which is the interpreter's.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_loop(Jit* j) {
    Asm* a = &j->a;
    if (jflow_unseen(&j->f, j->i.pc)) {
        write_back(j, j->live_in);
        save_pc(j, j->i.pc);
        a_movz(a, 0, JX_RUN, 0);
        a_b(a, j->tail_exit);
    }
    Stub* s = new_stub(j, stub_leave);
    a_ldr(a, 2, 0, X_RT, OFF(JSRuntime, budget));
    a_subsi(a, 0, 0, 0, 1);
    a_bcc(a, CC_MI, s->at);
    a_str(a, 2, 0, X_RT, OFF(JSRuntime, budget));
}

/**
 * Compile THIS, NEWTARGET, CALLEE, HOME, FNENV and CATCH.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_frame(Jit* j) {
    Asm* a = &j->a;
    u32 f  = j->i.op == JOP_ENVOF ? use_box(j, j->i.p[2]) : 0;
    u32 g  = new_g(j);
    switch (j->i.op) {
    case OP_THIS:
        a_ldr(a, 3, g, X_FRAME, OFF(Frame, this_val));
        break;
    case OP_NEWTARGET:
        a_ldr(a, 3, g, X_FRAME, OFF(Frame, new_target));
        break;
    case JOP_ENVOF:
        a_ldr(a, 3, g, f, OFF(JSFunction, env));
        break;
    case OP_CATCH:
        a_ldr(a, 3, g, X_RT, OFF(JSRuntime, exc));
        a_movz(a, 0, (u32)JS_UNDEFINED, 0);
        a_str(a, 3, 0, X_RT, OFF(JSRuntime, exc));
        a_str(a, 0, XZR, X_RT, OFF(JSRuntime, has_exc));
        break;
    default:
        a_ldr(a, 3, g, X_FRAME, OFF(Frame, fn));
        if (j->i.op == OP_HOME)
            a_ldr(a, 3, g, g, OFF(JSFunction, home));
        else if (j->i.op == OP_FNENV)
            a_ldr(a, 3, g, g, OFF(JSFunction, env));
    }
    def_box(j, j->i.p[1], g);
}

/**
 * Compile MOVE, LOADK, LOADI, LOADV, FILLUNDEF and CHECKTDZ.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_move(Jit* j) {
    const u16* p = j->i.p;
    switch (j->i.op) {
    case OP_MOVE:
        def_copy(j, p[1], p[2]);
        return;
    case OP_LOADK:
        def_const(j, p[1], j->i.c->consts[(u32)j->i.x << 16 | p[2]]);
        return;
    case OP_LOADI:
        def_const(j, p[1], js_int((i16)p[2]));
        return;
    case OP_LOADV:
        def_const(j, p[1], p[2]);
        return;
    case OP_CHECKTDZ:
        if (j->t[p[1]] & TY_EMPTY)
            a_cbz(&j->a, 1, use_box(j, p[1]), bail(j));
        return;
    default:
        for (u32 k = 0; k < p[2]; k++)
            def_const(j, p[1] + k, JS_UNDEFINED);
    }
}

/**
 * Compile what the interpreter has a function for as a call of that function.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_shared(Jit* j) {
    JitRegs r;
    call_helper(j, (Call){jh_instruction(j->i.op),
                          {WORD(j->c->script->cx), WORD(j->c->bc + jit_origin(&j->f, j->i.pc))},
                          RES_ZERO});
    jflow_regs(j->i, &r);
    for (u32 k = 0; k < r.nwrites; k++)
        forget(j, r.writes[k]);
}

/**
 * Compile FORNEXT and ITERSTEP: the next element of an array in place.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_next(Jit* j) {
    Asm* a       = &j->a;
    const u16* p = j->i.p;
    u32 b        = p[2];
    if (j->i.op == OP_ITERSTEP)
        write_back(j, j->live_in);
    u32 o = use_box(j, b), at = use_box(j, b + 1), dst = new_g(j), next = new_g(j);
    u32 st    = next_call(j, dst, next);
    Label out = slow_label(j, st);
    if (j->i.op == OP_ITERSTEP) {
        a_ldr(a, 3, 0, X_REGS, MEM(b + 2));
        a_cmpi(a, 1, 0, (u32)JS_TRUE);
        a_bcc(a, CC_EQ, out);
    }
    a_ubfx(a, 0, at, 0, 8);
    a_cmpi(a, 0, 0, ITER_INDEX);
    a_bcc(a, CC_NE, out);
    a_lsri(a, 1, at, 8);
    a_lsri(a, 0, 1, 32);
    a_cbnz(a, 1, 0, out);
    a_ldr(a, 0, 2, o, OFF(Cell, flags));
    a_ldr(a, 2, 0, o, OFF(JSObject, nelems));
    a_ldr(a, 3, 3, o, OFF(JSObject, elems));
    _Static_assert(OF_SPARSE == 1 << 2, "tested as a bit");
    a_ubfx(a, 2, 2, 2, 1);
    a_cbnz(a, 0, 2, out);
    a_cmp(a, 0, 1, 0);
    a_bcc(a, CC_HS, out);
    a_ldrx(a, 3, 4, 3, 1);
    a_cbz(a, 1, 4, out);
    a_mov(a, dst, 4);
    a_addi(a, 1, next, at, 1 << 8);
    if (j->i.op == OP_ITERSTEP)
        forget(j, b + 2);
    rejoin(j, st);
    def_box(j, p[1], dst);
    def_box(j, b + 1, next);
}

/**
 * Compile the iteration of for-of.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_iteration(Jit* j) {
    const u16* p = j->i.p;
    Arg cx       = WORD(j->c->script->cx);
    if (j->i.op == OP_GETITER) {
        call_helper(j, (Call){jh_get_iter, {cx, VALUE(p[2]), WORD(j->i.x), PLACE(p[1])}, RES_ZERO});
        forget(j, p[1]);
        forget(j, p[1] + 1u);
        return;
    }
    if (j->i.op == OP_FORINNEXT) {
        call_helper(j, (Call){jh_forin_next, {cx, VALUE(p[2]), PLACE(p[1])}, RES_NEGATIVE});
        forget(j, p[1]);
        a_cmpi(&j->a, 1, 0, 0);
        jump_if(j, CC_EQ);
        return;
    }
    call_helper(j, (Call){jh_iter_close, {cx, PLACE(p[1]), WORD(j->i.x)}, RES_ZERO});
}

/**
 * Compile what a helper does completely.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_helped(Jit* j) {
    if (emit_new_cell(j))
        return;
    const u16* p = j->i.p;
    Arg cx       = WORD(j->c->script->cx);
    Call c;
    switch (j->i.op) {
    case OP_NEWENV:
        c = (Call){jh_new_env,
                   {cx, p[2] == 0xFFFF ? WORD(0) : VALUE(p[2]), WORD(p[3]), WORD(j->i.x)},
                   RES_PLAIN};
        break;
    case OP_CLOSURE:
        c = (Call){jh_closure,
                   {cx, WORD(j->i.c->consts[(u32)j->i.x << 16 | p[3]]),
                    p[2] == 0xFFFF ? WORD(0) : VALUE(p[2])},
                   RES_PLAIN};
        break;
    case OP_NEWOBJ:
        c = (Call){jh_new_object, {cx, WORD(p[2])}, RES_PLAIN};
        break;
    case OP_NEWARR:
        c = (Call){jh_new_array, {cx, WORD(p[2])}, RES_PLAIN};
        break;
    case OP_JOIN:
        c = (Call){jstr_join_all, {cx, PLACE(p[2]), WORD(p[3])}, RES_VALUE};
        break;
    case OP_TYPEOF:
        c = (Call){jh_typeof, {cx, VALUE(p[2])}, RES_PLAIN};
        break;
    default:
        if (!(j->t[p[2]] & ~TY_NUMBER)) {
            def_copy(j, p[1], p[2]);
            return;
        }
        c = (Call){jh_to_numeric, {cx, VALUE(p[2])}, RES_VALUE};
    }
    call_helper(j, c);
    u32 g = new_g(j);
    a_mov(&j->a, g, 0);
    def_box(j, p[1], g);
}

/**
 * Compile INSTANCEOF.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_instanceof(Jit* j) {
    const u16* p = j->i.p;
    call_helper(
        j, (Call){jh_instanceof, {WORD(j->c->script->cx), VALUE(p[2]), VALUE(p[3])}, RES_NEGATIVE});
    a_cmpi(&j->a, 1, 0, 0);
    def_condition(j, CC_NE);
}

/**
 * Compile CALL.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_call_ins(Jit* j) {
    if (!emit_intrinsic(j))
        emit_js_call(j);
}

/**
 * Compile CALLSPREAD and NEWSPREAD.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_spread(Jit* j) { emit_js_spread(j, j->i.op == OP_NEWSPREAD); }

/**
 * Compile RETD: mostly the value is undefined and `this` the result, with room for its properties.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_derived_ret(Jit* j) {
    Asm* a       = &j->a;
    const u16* p = j->i.p;
    u32 v = use_box(j, p[1]), self = use_box(j, p[2]), g = new_g(j);
    u32 st = slow_call(
        j, (Call){jh_derived_result, {WORD(j->c->script->cx), VALUE(p[1]), VALUE(p[2])}, RES_VALUE},
        g);
    Label out = slow_label(j, st);
    a_cmpi(a, 1, v, (u32)JS_UNDEFINED);
    a_bcc(a, CC_NE, out);
    a_cbz(a, 1, self, out);
    emit_fits(a, self, out);
    a_mov(a, g, self);
    rejoin(j, st);
    a_mov(a, 0, g);
    emit_return(j);
}

/**
 * Compile RET, RETU and RETD.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_ret(Jit* j) {
    const u16* p = j->i.p;
    if ((j->c->fflags & (FN_ASYNC | FN_GEN)) == FN_ASYNC) {
        Arg v = j->i.op == OP_RETU ? WORD(JS_UNDEFINED) : VALUE(p[1]);
        call_helper(j, (Call){jh_async_result, {WORD(j->c->script->cx), v}, RES_PLAIN});
        emit_return(j);
        return;
    }
    if (j->i.op == OP_RETD) {
        emit_derived_ret(j);
        return;
    }
    if (j->i.op == OP_RETU)
        a_movz(&j->a, 0, (u32)JS_UNDEFINED, 0);
    else
        a_mov(&j->a, 0, use_box(j, p[1]));
    emit_return(j);
}

/**
 * Compile NOP.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_nothing(Jit* j) {}

// clang-format off
#define EACH4(F, N) [OP_##N] = F, [OP_J##N] = F, [OP_JN##N] = F, [OP_J##N##I] = F, [OP_JN##N##I] = F
static void (*const emitters[256])(Jit*) = {
    [OP_NOP] = emit_nothing,
    [OP_MOVE] = emit_move, [OP_LOADK] = emit_move, [OP_LOADI] = emit_move, [OP_LOADV] = emit_move,
    [OP_FILLUNDEF] = emit_move, [OP_CHECKTDZ] = emit_move,
    [OP_GETENV] = emit_captured, [OP_GETENVC] = emit_captured, [OP_PUTENV] = emit_captured, [OP_PUTENVC] = emit_captured,
    [OP_GETGLOBAL] = emit_global, [OP_PUTGLOBAL] = emit_global,
    [OP_GETFIELD] = emit_property_get, [OP_GETFIELD1] = emit_property_get, [OP_GETFIELD2] = emit_property_get,
    [OP_GETMETH] = emit_property_get, [OP_GETMETH1] = emit_property_get, [OP_GETMETH2] = emit_property_get,
    [OP_GETMETH3] = emit_property_get, [OP_GETLEN] = emit_length,
    [OP_PUTFIELD] = emit_property_put, [OP_PUTFIELD1] = emit_property_put, [OP_PUTFIELD2] = emit_property_put,
    [OP_INITFIELD] = emit_property_put, [OP_GETELEM] = emit_element_get, [OP_PUTELEM] = emit_element_put,
    [OP_ADD] = emit_arith, [OP_SUB] = emit_arith, [OP_MUL] = emit_arith, [OP_DIV] = emit_arith, [OP_MOD] = emit_arith,
    [OP_ADDI] = emit_arith, [OP_SUBI] = emit_arith, [OP_MULI] = emit_arith, [OP_INC] = emit_arith, [OP_DEC] = emit_arith,
    [OP_NEG] = emit_arith,
    [OP_BAND] = emit_bits, [OP_BOR] = emit_bits, [OP_BXOR] = emit_bits, [OP_SHL] = emit_bits, [OP_SHR] = emit_bits,
    [OP_USHR] = emit_bits, [OP_BANDI] = emit_bits, [OP_BORI] = emit_bits, [OP_SHLI] = emit_bits, [OP_SHRI] = emit_bits,
    [OP_USHRI] = emit_bits, [OP_BNOT] = emit_bits,
    EACH4(emit_order, LT), EACH4(emit_order, LE), EACH4(emit_order, GT), EACH4(emit_order, GE),
    [OP_EQ] = emit_equality, [OP_NE] = emit_equality, [OP_SEQ] = emit_equality, [OP_SNE] = emit_equality,
    [OP_JEQ] = emit_equality, [OP_JNE] = emit_equality, [OP_JSEQ] = emit_equality, [OP_JSNE] = emit_equality,
    [OP_JSEQI] = emit_jump_constant, [OP_JSNEI] = emit_jump_constant, [OP_JSEQV] = emit_jump_constant,
    [OP_JSNEV] = emit_jump_constant,
    [OP_JT] = emit_test, [OP_JF] = emit_test, [OP_NOT] = emit_test, [OP_JNULLISH] = emit_test, [OP_JNNULLISH] = emit_test,
    [OP_JUNDEF] = emit_test, [OP_JNUNDEF] = emit_test, [OP_JEMPTY] = emit_test,
    [OP_JMP] = emit_jump, [OP_LOOP] = emit_loop,
    [OP_THIS] = emit_frame, [OP_NEWTARGET] = emit_frame, [OP_CALLEE] = emit_frame, [OP_HOME] = emit_frame,
    [OP_FNENV] = emit_frame, [JOP_ENVOF] = emit_frame, [JOP_INLINE] = emit_inline_guard, [JOP_PIN] = emit_pin, [JOP_HOIST] = emit_hoist,
    [JOP_GETPIN] = emit_pinned, [JOP_PUTPIN] = emit_pinned, [JOP_LENPIN] = emit_pinned, [JOP_HOISTED] = emit_hoisted, [JOP_ROUND] = emit_round, [JOP_CHARPIN] = emit_pinned, [OP_CATCH] = emit_frame,
    [OP_GETITER] = emit_iteration, [OP_FORNEXT] = emit_next, [OP_ITERSTEP] = emit_next, [OP_ITERCLOSE] = emit_iteration,
    [OP_COPYENV] = emit_copy_env, [OP_NEWENV] = emit_helped, [OP_CLOSURE] = emit_helped, [OP_NEWOBJ] = emit_helped, [OP_NEWARR] = emit_helped,
    [OP_TONUMERIC] = emit_helped, [OP_TOSTR] = emit_to_piece, [OP_JOIN] = emit_helped,
    [OP_ARRPUSH] = emit_array_push, [OP_RUNFIELDS] = emit_run_fields, [OP_GETPRIV] = emit_private, [OP_PUTPRIV] = emit_private, [OP_DEFPRIV] = emit_private, [OP_INSTANCEOF] = emit_instanceof,
    [OP_CALL] = emit_call_ins, [OP_NEW] = emit_js_new, [OP_RET] = emit_ret, [OP_RETU] = emit_ret, [OP_RETD] = emit_ret,
    [OP_CALLSPREAD] = emit_spread, [OP_NEWSPREAD] = emit_spread, [OP_FORINNEXT] = emit_iteration, [OP_TYPEOFGLOBAL] = emit_global,
    [OP_TYPEOF] = emit_helped,
};
// clang-format on

/**
 * Emit the code of the current instruction; one the compiler does not know is left to the
 * interpreter, which comes back after it.
 * @param j (Jit*)
 * @return (void)
 */
void emit_ins(Jit* j) {
    if (jflow_known(j->i.op)) {
        if (emitters[j->i.op])
            emitters[j->i.op](j);
        else
            emit_shared(j);
        return;
    }
    write_back(j, j->live_in);
    forget_all(j);
    save_pc(j, j->i.pc);
    a_movz(&j->a, 0, JX_STEP, 0);
    a_b(&j->a, j->tail_exit);
}
