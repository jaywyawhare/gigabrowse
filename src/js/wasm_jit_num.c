#include "jit.h"
#include "wasm_jit.h"

#ifndef JIT_X86

static const u8 g_int_cond[]   = {CC_EQ, CC_NE, CC_LT, CC_GE, CC_LO,
                                  CC_HS, CC_GT, CC_LE, CC_HI, CC_LS};
static const u8 g_float_cond[] = {CC_EQ, CC_NE, CC_MI, CC_GT, CC_LS, CC_GE};

/**
 * Put an integer constant into a register.
 * @param j (WJit*)
 * @param r (u32)
 * @param x (u32) 64 bits
 * @param k (i64)
 * @return (void)
 */
static void small_constant(WJit* j, u32 r, u32 x, i64 k) {
    WWeb w = {.k = x ? (u64)k : (u32)k, .loc = LOC_K};
    wj_use2(j, &w, RC_G, r);
}

/**
 * Whether the condition that the current instruction makes is read once, by an instruction that can
 * take it from the flags: nothing in between changes them.
 * @param j (WJit*)
 * @return (bool)
 */
static bool flags_suffice(WJit* j) {
    const WFlow* f = &j->f;
    const WWeb* w  = &f->webs.p[f->refs.p[j->ref]];
    u32 slot = j->i->a, pc = j->pc + 1;
    if (w->global || w->alias != WEB_NONE)
        return false;
    for (int k = 0; k < 6 && !f->lead.p[pc]; k++, pc += wflow_len(&f->c->ins[pc])) {
        const WIns* i = &f->c->ins[pc];
        if (i->op >= WI_MOV && i->op <= WI_CONST2) {
            if (i->a == slot || ((i->op == WI_MOV || i->op == WI_MOV2) && i->b == slot))
                return false;
            continue;
        }
        bool taken = ((i->op == WI_BRZ || i->op == WI_BRNZ) && i->b == slot) ||
                     ((i->op == WI_SELECT || i->op == WI_SELECT2) && i[1].lo == slot &&
                      i->b != slot && i->c != slot);
        return taken && w->uses == 1;
    }
    return false;
}

/**
 * Hand a condition in the flags to whoever wants it, or make it 0 or 1.
 * @param j (WJit*)
 * @param c (Cond)
 * @return (void)
 */
static void condition(WJit* j, Cond c) {
    if (flags_suffice(j)) {
        j->flags = true;
        j->cond  = c;
        j->ref++;
        return;
    }
    u32 d = wj_def(j, RC_G, X_T0);
    a_cset(&j->a, d, c);
    wj_done(j, RC_G, d);
}

/**
 * Compare the operands of an instruction with an integer comparison.
 * @param j (WJit*)
 * @param x (u32) 64 bits
 * @param imm (bool)
 * @return (void)
 */
static void compare(WJit* j, u32 x, bool imm) {
    Asm* a = &j->a;
    u32 n  = wj_use(j, RC_G, X_T0);
    i32 k  = (i16)j->i->c;
    if (!imm) {
        a_cmp(a, x, n, wj_use(j, RC_G, X_T1));
    } else if (k >= 0 && k < 4096) {
        a_cmpi(a, x, n, (u32)k);
    } else if (k < 0 && k > -4096) {
        a_addsi(a, x, XZR, n, (u32)-k);
    } else {
        small_constant(j, X_T1, x, k);
        a_cmp(a, x, n, X_T1);
    }
}

/**
 * The label of the block that a branch goes to.
 * @param j (const WJit*)
 * @param word (const WIns*) that has the distance
 * @return (Label)
 */
Label wj_target(const WJit* j, const WIns* word) {
    return j->labels.p[j->block_at.p[(u32)(word - j->f.c->ins) + (u32)word->d]];
}

/**
 * Compile the integer comparisons and the branches on them.
 * @param j (WJit*)
 * @param op (u32)
 * @return (void)
 */
static void int_compare(WJit* j, u32 op) {
    bool branch = op >= WI_BR_CMP;
    u32 n = op % WI_BR_CMP, x = n >= WI_I64_EQ, k = (n - (x ? WI_I64_EQ : 0)) / 2;
    if (branch && k < 2 && n % 2 && !j->i->c) {
        u32 r = wj_use(j, RC_G, X_T0);
        (k ? a_cbnz : a_cbz)(&j->a, x, r, wj_target(j, j->i + 1));
        return;
    }
    compare(j, x, n % 2);
    if (branch)
        a_bcc(&j->a, (Cond)g_int_cond[k], wj_target(j, j->i + 1));
    else
        condition(j, (Cond)g_int_cond[k]);
}

/**
 * Compile BRZ and BRNZ.
 * @param j (WJit*)
 * @param when (bool)
 * @return (void)
 */
static void branch_on(WJit* j, bool when) {
    Label to = wj_target(j, j->i + 1);
    if (j->flags) {
        j->flags = false;
        j->ref++;
        a_bcc(&j->a, when ? j->cond : j->cond ^ 1, to);
        return;
    }
    u32 r = wj_use(j, RC_G, X_T0);
    (when ? a_cbnz : a_cbz)(&j->a, 0, r, to);
}

enum {
    OP_ADD_,
    OP_SUB_,
    OP_MUL_,
    OP_AND_,
    OP_OR_,
    OP_XOR_,
    OP_SHL_,
    OP_ASR_,
    OP_LSR_,
    OP_ROL_,
    OP_ROR_
};

static const u32 g_alu[] = {0x0B000000, 0x4B000000, 0x1B007C00, 0x0A000000, 0x2A000000, 0x4A000000,
                            0x1AC02000, 0x1AC02800, 0x1AC02400, A_RORV,     A_RORV};

/**
 * Compile d = n op k when one instruction can do that.
 * @param j (WJit*)
 * @param op (u32)
 * @param x (u32) 64 bits
 * @param d (u32)
 * @param n (u32)
 * @param k (i32)
 * @return (bool)
 */
static bool alu_constant(WJit* j, u32 op, u32 x, u32 d, u32 n, i32 k) {
    Asm* a    = &j->a;
    u32 width = x ? 64 : 32, s = (u32)k & (width - 1);
    switch (op) {
    case OP_ADD_:
    case OP_SUB_:
        if (k <= -4096 || k >= 4096)
            return false;
        ((op == OP_ADD_) == (k >= 0) ? a_addi : a_subi)(a, x, d, n, (u32)abs(k));
        return true;
    case OP_MUL_:
        if (k > 2 && !((k - 1) & (k - 2))) {
            a_dnm(a, 0x0B000000 | x << 31 | (u32)__builtin_ctz((u32)k - 1) << 10, d, n, n);
            return true;
        }
        if (k <= 0 || k & (k - 1))
            return false;
        s = (u32)__builtin_ctz((u32)k);
        a_bfm(a, x, false, d, n, (width - s) & (width - 1), width - 1 - s);
        return true;
    case OP_AND_:
    case OP_OR_:
    case OP_XOR_: {
        u32 mask = x ? mask_bits64((u64)(i64)k) : mask_bits((u32)k);
        if (mask)
            a_dn(a, mask + (op - OP_AND_) * 0x20000000, d, n);
        return mask;
    }
    case OP_SHL_:
        a_bfm(a, x, false, d, n, (width - s) & (width - 1), width - 1 - s);
        return true;
    case OP_ASR_:
    case OP_LSR_:
        a_bfm(a, x, op == OP_ASR_, d, n, s, width - 1);
        return true;
    default:
        a_rori(a, x, d, n, op == OP_ROL_ ? (width - s) & (width - 1) : s);
        return true;
    }
}

/**
 * Compile an integer operation with two operands that cannot trap.
 * @param j (WJit*)
 * @param op (u32)
 * @param x (u32) 64 bits
 * @param imm (bool)
 * @return (void)
 */
static void int_binary(WJit* j, u32 op, u32 x, bool imm) {
    Asm* a = &j->a;
    u32 n = wj_use(j, RC_G, X_T0), m = X_T1, d;
    if (imm) {
        d = wj_def(j, RC_G, X_T0);
        if (alu_constant(j, op, x, d, n, (i16)j->i->c)) {
            wj_done(j, RC_G, d);
            return;
        }
        small_constant(j, X_T1, x, (i16)j->i->c);
    } else {
        m = wj_use(j, RC_G, X_T1);
        d = wj_def(j, RC_G, X_T0);
    }
    if (op == OP_ROL_) {
        a_sub(a, x, X_T1, XZR, m);
        m = X_T1;
    }
    a_dnm(a, g_alu[op] | x << 31, d, n, m);
    wj_done(j, RC_G, d);
}

/**
 * Compile divisions and remainders: div_s div_u rem_s rem_u.
 * @param j (WJit*)
 * @param op (u32)
 * @param x (u32) 64 bits
 * @return (void)
 */
static void divide(WJit* j, u32 op, u32 x) {
    Asm* a        = &j->a;
    u32 n         = wj_use(j, RC_G, X_T0);
    const WWeb* w = wj_next(j);
    u32 m         = wj_use2(j, w, RC_G, X_T1);
    bool known = w->konst && (x ? w->k : (u32)w->k), rem = op >= 2, sign = !(op & 1);
    if (!known)
        a_cbz(a, x, m, wj_trap(j, rem ? WTRAP_REM_ZERO : WTRAP_DIV_ZERO));
    if (sign && !rem && !(known && (x ? w->k != ~0ull : (u32)w->k != ~0u))) {
        a_addsi(a, x, XZR, m, 1);
        ins(a, 0x7A400800 | x << 31 | 1 << 16 | CC_EQ << 12 | n << 5);
        a_bcc(a, CC_VS, wj_trap(j, WTRAP_OVERFLOW));
    }
    u32 d = wj_def(j, RC_G, X_T0), q = rem ? X_FAR : d;
    a_dnm(a, (sign ? 0x1AC00C00u : A_UDIV) | x << 31, q, n, m);
    if (rem)
        a_msub(a, x, d, q, m, n);
    wj_done(j, RC_G, d);
}

/**
 * Compile the integer operations with one operand.
 * @param j (WJit*)
 * @param op (u32)
 * @return (void)
 */
static void int_unary(WJit* j, u32 op) {
    static const u8 ext[][3] = {{0, 7}, {0, 15}, {1, 7}, {1, 15}, {1, 31}};
    Asm* a                   = &j->a;
    u32 n = wj_use(j, RC_G, X_T0), d = wj_def(j, RC_G, X_T0);
    u32 x = op >= WI_I64_CLZ && op <= WI_I64_POPCNT;
    if (op >= WI_I32_EXT8 && op <= WI_I64_EXT32) {
        const u8* e = ext[op - WI_I32_EXT8];
        a_bfm(a, e[0], true, d, n, 0, e[1]);
    } else if (op == WI_WRAP) {
        a_movw(a, d, n);
    } else if (op == WI_I32_POPCNT || op == WI_I64_POPCNT) {
        a_dn(a, x ? A_FMOV_XD : A_FMOV_WS, V_T0, n);
        a_dn(a, A_CNT_8B, V_T0, V_T0);
        a_dn(a, A_ADDV_8B, V_T0, V_T0);
        a_dn(a, A_FMOV_SW, d, V_T0);
    } else {
        if (op == WI_I32_CTZ || op == WI_I64_CTZ) {
            a_dn(a, A_RBIT | x << 31, d, n);
            n = d;
        }
        a_dn(a, A_CLZ | x << 31, d, n);
    }
    wj_done(j, RC_G, d);
}

/**
 * Compile copysign: the sign of the second operand joins the first.
 * @param j (WJit*)
 * @param wide (bool)
 * @return (void)
 */
static void copysign_op(WJit* j, bool wide) {
    Asm* a = &j->a;
    u32 n = wj_use(j, RC_F, V_T0), m = wj_use(j, RC_F, V_T1), d = wj_def(j, RC_F, V_T0);
    ins(a, A_MOVI0 | V_T2);
    a_dn(a, wide ? 0x6EE0F800 : 0x6EA0F800, V_T2, V_T2);
    a_dnm(a, A_BSL, V_T2, m, n);
    a_fmov(a, d, V_T2);
    wj_done(j, RC_F, d);
}

/**
 * Compile the operations on floats, but conversions. false: it is none.
 * @param j (WJit*)
 * @param op (u32)
 * @return (bool)
 */
static bool float_op(WJit* j, u32 op) {
    static const u32 unary[]  = {0x1E20C000, 0x1E214000, 0x1E24C000, 0x1E254000,
                                 0x1E25C000, 0x1E244000, 0x1E21C000};
    static const u32 binary[] = {0x1E202800, 0x1E203800, 0x1E200800,
                                 0x1E201800, 0x1E205800, 0x1E204800};
    if (op < WI_F32_EQ || op > WI_F64_COPYSIGN)
        return false;
    if (op <= WI_F64_GE) {
        bool wide = op >= WI_F64_EQ;
        u32 n = wj_use(j, RC_F, V_T0), m = wj_use(j, RC_F, V_T1);
        a_dnm(&j->a, 0x1E202000 | (u32)wide << 22, 0, n, m);
        condition(j, (Cond)g_float_cond[op - (wide ? WI_F64_EQ : WI_F32_EQ)]);
        return true;
    }
    bool wide = op >= WI_F64_ABS;
    u32 k     = op - (wide ? WI_F64_ABS : WI_F32_ABS);
    if (op == WI_F32_COPYSIGN || op == WI_F64_COPYSIGN) {
        copysign_op(j, wide);
        return true;
    }
    u32 n = wj_use(j, RC_F, V_T0), d;
    if (k < ARRAY_LEN(unary)) {
        d = wj_def(j, RC_F, V_T0);
        a_dn(&j->a, unary[k] | (u32)wide << 22, d, n);
    } else {
        u32 m = wj_use(j, RC_F, V_T1);
        d     = wj_def(j, RC_F, V_T0);
        a_dnm(&j->a, binary[k - ARRAY_LEN(unary)] | (u32)wide << 22, d, n, m);
    }
    wj_done(j, RC_F, d);
    return true;
}

/**
 * Compile a conversion from float to integer that traps when the result does not fit.
 * @param j (WJit*)
 * @param op (u32) 0 to 7: i32 or i64, from f32 or f64, signed or not
 * @return (void)
 */
static void trunc_or_trap(WJit* j, u32 op) {
    Asm* a   = &j->a;
    u32 wide = op >> 1 & 1, n = wj_use(j, RC_F, V_T0), d = wj_def(j, RC_G, X_T0);
    bool sign = !(op & 1);
    u32 cmp   = 0x1E202000 | wide << 22;
    Label bad = wj_trap(j, WTRAP_CONVERT);
    if (op < 4) {
        a_dnm(a, cmp, 0, n, n);
        a_bcc(a, CC_VS, bad);
        a_dn(a, 0x9E380000 | wide << 22, X_T0, n);
        a_dnm(a, sign ? 0xEB20C000 : 0xEB204000, XZR, X_T0, X_T0);
        a_bcc(a, CC_NE, bad);
        a_movw(a, d, X_T0);
    } else {
        static const u64 lo[] = {0xDF000000, 0xBF800000, 0xC3E0000000000000, 0xBFF0000000000000};
        static const u64 hi[] = {0x5F000000, 0x5F800000, 0x43E0000000000000, 0x43F0000000000000};
        wj_literal(j, RC_F, V_T1, lo[op - 4], 0);
        a_dnm(a, cmp, 0, n, V_T1);
        a_bcc(a, sign ? CC_LT : CC_LE, bad);
        wj_literal(j, RC_F, V_T1, hi[op - 4], 0);
        a_dnm(a, cmp, 0, n, V_T1);
        a_bcc(a, CC_PL, bad);
        a_dn(a, (sign ? 0x9E380000u : 0x9E390000u) | wide << 22, d, n);
    }
    wj_done(j, RC_G, d);
}

/**
 * Compile the conversions. false: it is none.
 * @param j (WJit*)
 * @param op (u32)
 * @return (bool)
 */
static bool convert(WJit* j, u32 op) {
    static const u32 bits[] = {0x1E220000, 0x1E230000, 0x9E220000, 0x9E230000, 0x1E624000,
                               0x1E620000, 0x1E630000, 0x9E620000, 0x9E630000, 0x1E22C000};
    if (op < WI_I32_TRUNC_F32_S || op > WI_F64_F32)
        return false;
    if (op <= WI_I64_TRUNC_F64_U) {
        trunc_or_trap(j, op - WI_I32_TRUNC_F32_S);
        return true;
    }
    if (op <= WI_I64_SAT_F64_U) {
        u32 k = op - WI_I32_SAT_F32_S, n = wj_use(j, RC_F, V_T0), d = wj_def(j, RC_G, X_T0);
        a_dn(&j->a, 0x1E380000 | (k >> 2) << 31 | (k >> 1 & 1) << 22 | (k & 1) << 16, d, n);
        wj_done(j, RC_G, d);
        return true;
    }
    bool from_float = op == WI_F32_F64 || op == WI_F64_F32;
    u32 n           = wj_use(j, from_float ? RC_F : RC_G, from_float ? V_T0 : X_T0);
    u32 d           = wj_def(j, RC_F, V_T0);
    a_dn(&j->a, bits[op - WI_F32_I32_S], d, n);
    wj_done(j, RC_F, d);
    return true;
}

typedef struct WAccess {
    u32 bits;
    u8 size;
} WAccess;

static const WAccess g_access[] = {
    {0x38400000, 0}, {0x78400000, 1}, {0xB8400000, 2}, {0xF8400000, 3}, {0x38C00000, 0},
    {0x78C00000, 1}, {0x38800000, 0}, {0x78800000, 1}, {0xB8800000, 2}, {0x38000000, 0},
    {0x78000000, 1}, {0xB8000000, 2}, {0xF8000000, 3}, {0, 0},          {0xBC400000, 2},
    {0xFC400000, 3}, {0xBC000000, 2}, {0xFC000000, 3}};

/**
 * Compile loads, stores and the addition of a large offset. false: it is none.
 * @param j (WJit*)
 * @param op (u32)
 * @return (bool)
 */
static bool memory_op(WJit* j, u32 op) {
    if (op < WI_LOAD8_U || op > WI_FSTORE64)
        return false;
    WAccess at = g_access[op - WI_LOAD8_U];
    if (op == WI_ADDR) {
        u32 n = wj_use(j, RC_G, X_T0), d = wj_def(j, RC_G, X_T0);
        a_imm(&j->a, X_T1, j->i[1].lo);
        a_add(&j->a, 1, d, n, X_T1);
        wj_done(j, RC_G, d);
        return true;
    }
    RegClass c = op >= WI_FLOAD32 ? RC_F : RC_G;
    if ((op >= WI_STORE8 && op <= WI_STORE64) || op >= WI_FSTORE32) {
        const WWeb* w = wj_next(j);
        bool zero     = w->loc == LOC_K && !w->k && c == RC_G;
        u32 r         = zero ? XZR : wj_use2(j, w, c, c == RC_G ? X_T1 : V_T0);
        wj_access(j, at.bits, r, at.size, j->i->c);
        return true;
    }
    j->ref++;
    u32 d = wj_def(j, c, c == RC_G ? X_T1 : V_T0);
    j->ref--;
    wj_access(j, at.bits, d, at.size, j->i->c);
    wj_done(j, c, d);
    return true;
}

/**
 * Compile SELECT and SELECT2.
 * @param j (WJit*)
 * @return (void)
 */
static void select_op(WJit* j) {
    Asm* a     = &j->a;
    RegClass c = j->i->op == WI_SELECT2 ? RC_V : j->i[1].hi ? RC_F : RC_G;
    Cond cond  = j->flags ? j->cond : CC_NE;
    if (j->flags)
        j->ref++;
    else
        a_cmpi(a, 0, wj_use(j, RC_G, X_T0), 0);
    j->flags = false;
    u32 n    = wj_use(j, c, c == RC_G ? X_T0 : V_T0);
    u32 m    = wj_use(j, c, c == RC_G ? X_T1 : V_T1);
    u32 d    = wj_def(j, c, c == RC_G ? X_T0 : V_T0);
    if (c == RC_G) {
        a_csel(a, 1, d, n, m, cond);
    } else if (c == RC_F) {
        ins(a, 0x1E600C00 | m << 16 | (u32)cond << 12 | n << 5 | d);
    } else {
        a_csetm(a, X_T0, cond);
        a_dn(a, 0x4E080C00, V_T2, X_T0);
        a_dnm(a, A_BSL, V_T2, n, m);
        a_movv(a, d, V_T2);
    }
    wj_done(j, c, d);
}

/**
 * Compile the instructions of this file. false: it is none of them.
 * @param j (WJit*)
 * @return (bool)
 */
bool wj_number(WJit* j) {
    u32 op = j->i->op;
    if (op <= WI_BR_I64_LE_U_I)
        int_compare(j, op);
    else if (op <= WI_I32_ROTR_I)
        int_binary(j, (op - WI_I32_ADD) / 2, 0, op & 1);
    else if (op <= WI_I64_ROTR_I)
        int_binary(j, (op - WI_I64_ADD) / 2, 1, op & 1);
    else if (op <= WI_I64_REM_U)
        divide(j, (op - WI_I32_DIV_S) % 4, op >= WI_I64_DIV_S);
    else if (op <= WI_WRAP)
        int_unary(j, op);
    else if (op == WI_BRZ || op == WI_BRNZ)
        branch_on(j, op == WI_BRNZ);
    else if (op == WI_SELECT || op == WI_SELECT2)
        select_op(j);
    else
        return float_op(j, op) || convert(j, op) || memory_op(j, op);
    return true;
}
#endif
