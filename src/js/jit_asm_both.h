#ifndef JIT_ASM_BOTH_H
#define JIT_ASM_BOTH_H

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
#endif
