#ifndef JIT_ASM_H
#define JIT_ASM_H
#include "base.h"

typedef enum {
    CC_EQ,
    CC_NE,
    CC_HS,
    CC_LO,
    CC_MI,
    CC_PL,
    CC_VS,
    CC_VC,
    CC_HI,
    CC_LS,
    CC_GE,
    CC_LT,
    CC_GT,
    CC_LE
} Cond;

enum { XZR = 31, SP = 31 };

typedef u32 Label;

typedef struct Fixup {
    u32 at;
    Label to;
    u8 kind;
} Fixup;

typedef struct Asm {
    VEC(u32) code;
    VEC(u32) labels;
    VEC(Fixup) fixups;
    bool unfit;
    bool far;
} Asm;

/**
 * Append one instruction word.
 * @param a (Asm*)
 * @param w (u32)
 * @return (void)
 */
static inline void ins(Asm* a, u32 w) { vec_push(&a->code, w); }

/**
 * Make a label that is bound later.
 * @param a (Asm*)
 * @return (Label)
 */
static inline Label label_new(Asm* a) {
    vec_push(&a->labels, UINT32_MAX);
    return (Label)a->labels.n - 1;
}

/**
 * Bind a label to the current position.
 * @param a (Asm*)
 * @param l (Label)
 * @return (void)
 */
static inline void bind(Asm* a, Label l) { a->labels.p[l] = (u32)a->code.n; }

/**
 * Make a label at the current position.
 * @param a (Asm*)
 * @return (Label)
 */
static inline Label label_here(Asm* a) {
    Label l = label_new(a);
    bind(a, l);
    return l;
}

/**
 * Append a word whose distance to a label is filled in later.
 * @param a (Asm*)
 * @param w (u32)
 * @param l (Label)
 * @param kind (u8)
 * @return (void)
 */
static inline void ins_to(Asm* a, u32 w, Label l, u8 kind) {
    bool on_flags = w >> 24 == 0x54, on_reg = (w >> 24 & 0x7E) == 0x34;
    if (a->far && (on_flags || on_reg)) {
        ins(a, (w ^ (on_flags ? 1u : 1u << 24)) | 2 << 5);
        w    = 0x14000000;
        kind = 26;
    }
    vec_push(&a->fixups, ((Fixup){(u32)a->code.n, l, kind}));
    ins(a, w);
}

/**
 * An immediate of 12 bits; the code is given up when v needs more.
 * @param a (Asm*)
 * @param v (u32)
 * @return (u32)
 */
static inline u32 imm12(Asm* a, u32 v) {
    a->unfit |= v > 4095;
    return v & 4095;
}

#define JUMP(name, bits)                                                                           \
    static inline void name(Asm* a, Label l) { ins_to(a, (bits), l, 26); }
JUMP(a_b, 0x14000000)
JUMP(a_bl, 0x94000000)
#undef JUMP

#define TEST_JUMP(name, bits)                                                                      \
    static inline void name(Asm* a, u32 x, u32 r, Label l) {                                       \
        ins_to(a, (bits) | x << 31 | r, l, 19);                                                    \
    }
TEST_JUMP(a_cbz, 0x34000000)
TEST_JUMP(a_cbnz, 0x35000000)
#undef TEST_JUMP

#define REG_JUMP(name, bits)                                                                       \
    static inline void name(Asm* a, u32 r) { ins(a, (bits) | r << 5); }
REG_JUMP(a_br, 0xD61F0000)
REG_JUMP(a_blr, 0xD63F0000)
#undef REG_JUMP

#define HALFWORD(name, bits)                                                                       \
    static inline void name(Asm* a, u32 d, u32 imm16, u32 hw) {                                    \
        ins(a, (bits) | hw << 21 | imm16 << 5 | d);                                                \
    }
HALFWORD(a_movz, 0xD2800000)
HALFWORD(a_movk, 0xF2800000)
#undef HALFWORD

#define ALU(name, bits)                                                                            \
    static inline void name(Asm* a, u32 x, u32 d, u32 n, u32 m) {                                  \
        ins(a, (bits) | x << 31 | m << 16 | n << 5 | d);                                           \
    }
ALU(a_add, 0x0B000000)
ALU(a_adds, 0x2B000000)
ALU(a_sub, 0x4B000000)
ALU(a_subs, 0x6B000000)
ALU(a_and, 0x0A000000)
ALU(a_orr, 0x2A000000)
ALU(a_eor, 0x4A000000)
ALU(a_lslv, 0x1AC02000)
ALU(a_lsrv, 0x1AC02400)
ALU(a_asrv, 0x1AC02800)
ALU(a_mul, 0x1B007C00)
ALU(a_sdiv, 0x1AC00C00)
#undef ALU

#define ALU_IMM(name, bits)                                                                        \
    static inline void name(Asm* a, u32 x, u32 d, u32 n, u32 v) {                                  \
        ins(a, (bits) | x << 31 | imm12(a, v) << 10 | n << 5 | d);                                 \
    }
ALU_IMM(a_addi, 0x11000000)
ALU_IMM(a_addsi, 0x31000000)
ALU_IMM(a_subi, 0x51000000)
ALU_IMM(a_subsi, 0x71000000)
#undef ALU_IMM

#define SHIFT(name, bits)                                                                          \
    static inline void name(Asm* a, u32 d, u32 n, u32 s) { ins(a, (bits) | s << 16 | n << 5 | d); }
SHIFT(a_lsri32, 0x53007C00)
SHIFT(a_asri32, 0x13007C00)
SHIFT(a_lsri, 0xD340FC00)
#undef SHIFT

#define THREE(name, bits)                                                                          \
    static inline void name(Asm* a, u32 d, u32 n, u32 m) { ins(a, (bits) | m << 16 | n << 5 | d); }
THREE(a_smull, 0x9B207C00)
THREE(a_umull, 0x9BA07C00)
THREE(a_fadd, 0x1E602800)
THREE(a_fsub, 0x1E603800)
THREE(a_fmul, 0x1E600800)
THREE(a_fdiv, 0x1E601800)
THREE(a_fmax, 0x1E604800)
THREE(a_fmin, 0x1E605800)
#undef THREE

#define TWO(name, bits)                                                                            \
    static inline void name(Asm* a, u32 d, u32 n) { ins(a, (bits) | n << 5 | d); }
TWO(a_clz32, 0x5AC01000)
TWO(a_tag_int, 0xB24F3800)
TWO(a_fmov_dx, 0x9E670000)
TWO(a_fmov_xd, 0x9E660000)
TWO(a_fneg, 0x1E614000)
TWO(a_fabs, 0x1E60C000)
TWO(a_fsqrt, 0x1E61C000)
TWO(a_frintm, 0x1E654000)
TWO(a_frintp, 0x1E64C000)
TWO(a_frintz, 0x1E65C000)
TWO(a_scvtf_w, 0x1E620000)
TWO(a_ucvtf_w, 0x1E630000)
TWO(a_fcvtzs_w, 0x1E780000)
TWO(a_fcvtns_w, 0x1E600000)
TWO(a_fjcvtzs, 0x1E7E0000)
TWO(a_scvtf_x, 0x9E620000)
TWO(a_fcvtzs_x, 0x9E780000)
TWO(a_sxtw, 0x93407C00)
TWO(a_fcvt_ds, 0x1E22C000)
TWO(a_fcvt_sd, 0x1E624000)
#undef TWO

#define COMPARE(name, bits)                                                                        \
    static inline void name(Asm* a, u32 n, u32 m) { ins(a, (bits) | m << 16 | n << 5); }
COMPARE(a_cmp_sxtw, 0xEB20C01F)
COMPARE(a_fcmp, 0x1E602000)
#undef COMPARE

#define MEM_IMM(name, bits)                                                                        \
    static inline void name(Asm* a, u32 size, u32 t, u32 n, u32 off) {                             \
        ins(a, (bits) | size << 30 | imm12(a, off >> size) << 10 | n << 5 | t);                    \
    }
MEM_IMM(a_ldr, 0x39400000)
MEM_IMM(a_str, 0x39000000)
MEM_IMM(a_ldrs, 0x39C00000)
#undef MEM_IMM

#define MEM_INDEX(name, bits)                                                                      \
    static inline void name(Asm* a, u32 size, u32 t, u32 n, u32 m) {                               \
        ins(a, (bits) | size << 30 | m << 16 | n << 5 | t);                                        \
    }
MEM_INDEX(a_ldrx, 0x38605800)
MEM_INDEX(a_strx, 0x38205800)
MEM_INDEX(a_ldrsx, 0x38E05800)
#undef MEM_INDEX

#define MEM_PAIR(name, bits)                                                                       \
    static inline void name(Asm* a, u32 t, u32 t2, u32 n, i32 off) {                               \
        a->unfit |= off < -512 || off > 504;                                                       \
        ins(a, (bits) | ((u32)(off / 8) & 127) << 15 | t2 << 10 | n << 5 | t);                     \
    }
MEM_PAIR(a_ldp, 0xA9400000)
MEM_PAIR(a_stp, 0xA9000000)
MEM_PAIR(a_ldpd, 0x6D400000)
MEM_PAIR(a_stpd, 0x6D000000)
#undef MEM_PAIR

#define MEM_FP(name, bits)                                                                         \
    static inline void name(Asm* a, u32 t, u32 n, u32 m) { ins(a, (bits) | m << 16 | n << 5 | t); }
MEM_FP(a_ldrdx, 0xFC605800)
MEM_FP(a_strdx, 0xFC205800)
MEM_FP(a_ldrfx, 0xBC605800)
MEM_FP(a_strfx, 0xBC205800)
#undef MEM_FP

/**
 * Flags of n - m.
 * @param a (Asm*)
 * @param x (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
static inline void a_cmp(Asm* a, u32 x, u32 n, u32 m) { a_subs(a, x, XZR, n, m); }

/**
 * Flags of n - imm12.
 * @param a (Asm*)
 * @param x (u32)
 * @param n (u32)
 * @param imm12 (u32)
 * @return (void)
 */
static inline void a_cmpi(Asm* a, u32 x, u32 n, u32 imm12) { a_subsi(a, x, XZR, n, imm12); }

/**
 * Jump to a label when the condition holds.
 * @param a (Asm*)
 * @param c (Cond)
 * @param l (Label)
 * @return (void)
 */
static inline void a_bcc(Asm* a, Cond c, Label l) { ins_to(a, 0x54000000 | (u32)c, l, 19); }

/**
 * d = the address of a label.
 * @param a (Asm*)
 * @param d (u32)
 * @param l (Label)
 * @return (void)
 */
static inline void a_adr(Asm* a, u32 d, Label l) { ins_to(a, 0x10000000 | d, l, 21); }

/**
 * t = the 8 bytes at a label.
 * @param a (Asm*)
 * @param t (u32)
 * @param l (Label)
 * @return (void)
 */
static inline void a_ldr_at(Asm* a, u32 t, Label l) { ins_to(a, 0x58000000 | t, l, 19); }

/**
 * Return to x30.
 * @param a (Asm*)
 * @return (void)
 */
static inline void a_ret(Asm* a) { ins(a, 0xD65F03C0); }

/**
 * d = s, 64 bits; nothing when they are the same.
 * @param a (Asm*)
 * @param d (u32)
 * @param s (u32)
 * @return (void)
 */
static inline void a_mov(Asm* a, u32 d, u32 s) {
    if (d != s)
        ins(a, 0xAA0003E0 | s << 16 | d);
}

/**
 * d = the low half of s.
 * @param a (Asm*)
 * @param d (u32)
 * @param s (u32)
 * @return (void)
 */
static inline void a_movw(Asm* a, u32 d, u32 s) { ins(a, 0x2A0003E0 | s << 16 | d); }

/**
 * d = n + (m << sh), 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param sh (u32)
 * @return (void)
 */
static inline void a_add_lsl(Asm* a, u32 d, u32 n, u32 m, u32 sh) {
    ins(a, 0x8B000000 | m << 16 | sh << 10 | n << 5 | d);
}

/**
 * d = n + (v << 12), 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param v (u32)
 * @return (void)
 */
static inline void a_addhi(Asm* a, u32 d, u32 n, u32 v) {
    ins(a, 0x91400000 | imm12(a, v) << 10 | n << 5 | d);
}

/**
 * d = ~m.
 * @param a (Asm*)
 * @param x (u32)
 * @param d (u32)
 * @param m (u32)
 * @return (void)
 */
static inline void a_mvn(Asm* a, u32 x, u32 d, u32 m) {
    ins(a, 0x2A2003E0 | x << 31 | m << 16 | d);
}

/**
 * d = n << s, 32 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param s (u32)
 * @return (void)
 */
static inline void a_lsli32(Asm* a, u32 d, u32 n, u32 s) {
    ins(a, 0x53000000 | ((32 - s) & 31) << 16 | (31 - s) << 10 | n << 5 | d);
}

/**
 * Make d other than 0 when v is no cell: a number, or one of the values below 0x20.
 * @param a (Asm*)
 * @param d (u32) another register than v
 * @param v (u32)
 * @return (void)
 */
static inline void a_not_cell(Asm* a, u32 d, u32 v) {
    a_subi(a, 1, d, v, 0x20);
    a_orr(a, 1, d, d, v);
    a_lsri(a, d, d, 49);
}

/**
 * d = the w bits of n from lsb.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param lsb (u32)
 * @param w (u32)
 * @return (void)
 */
static inline void a_ubfx(Asm* a, u32 d, u32 n, u32 lsb, u32 w) {
    ins(a, 0xD3400000 | lsb << 16 | (lsb + w - 1) << 10 | n << 5 | d);
}

/**
 * d = ra - n * m.
 * @param a (Asm*)
 * @param x (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param ra (u32)
 * @return (void)
 */
static inline void a_msub(Asm* a, u32 x, u32 d, u32 n, u32 m, u32 ra) {
    ins(a, 0x1B008000 | x << 31 | m << 16 | ra << 10 | n << 5 | d);
}

/**
 * d = ra - n * m for doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param ra (u32)
 * @return (void)
 */
static inline void a_fmsub(Asm* a, u32 d, u32 n, u32 m, u32 ra) {
    ins(a, 0x1F408000 | m << 16 | ra << 10 | n << 5 | d);
}

/**
 * d = c ? n : m.
 * @param a (Asm*)
 * @param x (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param c (Cond)
 * @return (void)
 */
static inline void a_csel(Asm* a, u32 x, u32 d, u32 n, u32 m, Cond c) {
    ins(a, 0x1A800000 | x << 31 | m << 16 | (u32)c << 12 | n << 5 | d);
}

/**
 * d = c ? n + 1 : n, 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param c (Cond)
 * @return (void)
 */
static inline void a_cinc(Asm* a, u32 d, u32 n, Cond c) {
    ins(a, 0x9A800400 | n << 16 | ((u32)c ^ 1) << 12 | n << 5 | d);
}

/**
 * d = n for doubles; nothing when they are the same.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
static inline void a_fmov(Asm* a, u32 d, u32 n) {
    if (d != n)
        ins(a, 0x4EA01C00 | n << 16 | n << 5 | d);
}

/**
 * Compare a double with zero.
 * @param a (Asm*)
 * @param n (u32)
 * @return (void)
 */
static inline void a_fcmp0(Asm* a, u32 n) { ins(a, 0x1E602008 | n << 5); }

/**
 * Load a 64-bit constant in as few instructions as its halfwords allow.
 * @param a (Asm*)
 * @param d (u32)
 * @param v (u64)
 * @return (void)
 */
static inline void a_imm(Asm* a, u32 d, u64 v) {
    bool first = true;
    for (u32 hw = 0; hw < 4; hw++) {
        u32 part = (u32)(v >> (16 * hw)) & 0xFFFF;
        if (!part)
            continue;
        if (first)
            a_movz(a, d, part, hw);
        else
            a_movk(a, d, part, hw);
        first = false;
    }
    if (first)
        a_movz(a, d, 0, 0);
}

/**
 * Encode a 32-bit mask for the instructions with a mask in them: a run of ones, rotated, in every
 * element of 2 to 32 bits.
 * @param v (u32)
 * @return (u32) the bits of the instruction, 0 when v has another form
 */
static inline u32 mask_bits(u32 v) {
    u32 size = 32;
    if (!v || !~v)
        return 0;
    while (size > 2 && ((v ^ v >> size / 2) & (0xFFFFFFFFu >> (32 - size / 2))) == 0)
        size /= 2;
    u32 all = 0xFFFFFFFFu >> (32 - size), one = v & all;
    u32 run = (u32)__builtin_popcount(one), ones = 0xFFFFFFFFu >> (32 - run);
    for (u32 r = 0; r < size; r++)
        if (((ones >> r | (r ? ones << (size - r) : 0)) & all) == one)
            return 0x12000000 | r << 16 | (((0u - 2 * size) & 63) | (run - 1)) << 10;
    return 0;
}

#define MASK_IMM(name, bits, reg_form)                                                             \
    static inline void name(Asm* a, u32 d, u32 n, u32 v, u32 t) {                                  \
        u32 mask = mask_bits(v);                                                                   \
        if (mask) {                                                                                \
            ins(a, (bits) | mask | n << 5 | d);                                                    \
            return;                                                                                \
        }                                                                                          \
        a_imm(a, t, v);                                                                            \
        reg_form(a, 0, d, n, t);                                                                   \
    }
MASK_IMM(a_andi, 0x12000000, a_and)
MASK_IMM(a_orri, 0x32000000, a_orr)
MASK_IMM(a_eori, 0x52000000, a_eor)
#undef MASK_IMM
#endif
