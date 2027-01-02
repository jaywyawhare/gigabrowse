#include "jit.h"

#ifdef JIT_X86
#include "jit_emit.h"

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };

enum { T0 = RAX, T1 = R11, F0 = 14, F1 = 15 };

enum { W64 = 1, P66 = 2, PF2 = 4, PF3 = 8, BYTE_REG = 16 };

enum { SLOT_BASE = 256, SAVE_SLOT = XZR, FRAME_BYTES = SLOT_BASE + 32 * 8 + 8 };

_Static_assert(JIT_STACK <= SLOT_BASE, "the slots lie above the calls of compiled code");

enum { LINK = 30, ARG5 = 4, ARG6 = 5 };

enum { X_O, X_NO, X_B, X_AE, X_E, X_NE, X_BE, X_A, X_S, X_NS, X_P, X_NP, X_L, X_GE, X_LE, X_G };

static const u8 home[32] = {[0] = RDI + 1,  [1] = RSI + 1,  [2] = RDX + 1,  [3] = RCX + 1,
                            [8] = R10 + 1,  [9] = R8 + 1,   [10] = R9 + 1,  [19] = RBX + 1,
                            [20] = R13 + 1, [21] = R12 + 1, [23] = RBP + 1, [24] = R14 + 1,
                            [25] = R15 + 1};

typedef struct Operand {
    bool mem;
    u8 r, index, scale;
    i32 disp;
} Operand;

#define NOINDEX RSP

/**
 * A machine register as an operand.
 * @param r (u32)
 * @return (Operand)
 */
static Operand reg(u32 r) { return (Operand){.r = (u8)r}; }

/**
 * The memory at base + index << scale + disp.
 * @param base (u32)
 * @param index (u32) NOINDEX for none
 * @param scale (u32)
 * @param disp (i32)
 * @return (Operand)
 */
static Operand at(u32 base, u32 index, u32 scale, i32 disp) {
    return (Operand){true, (u8)base, (u8)index, (u8)scale, disp};
}

/**
 * Where a register of the emitters is: a machine register or a slot of the stack.
 * @param v (u32)
 * @return (Operand)
 */
static Operand loc(u32 v) {
    return home[v] ? reg(home[v] - 1u) : at(RSP, NOINDEX, 0, SLOT_BASE + (i32)v * 8);
}

/**
 * Append a byte.
 * @param a (Asm*)
 * @param b (u32)
 * @return (void)
 */
static void byte(Asm* a, u32 b) { vec_push(&a->code, (u8)b); }

/**
 * Append a number, low byte first.
 * @param a (Asm*)
 * @param v (u64)
 * @param n (u32) how many bytes
 * @return (void)
 */
static void bytes(Asm* a, u64 v, u32 n) {
    for (u32 i = 0; i < n; i++)
        byte(a, (u32)(v >> (8 * i)) & 0xFF);
}

/**
 * Append the byte that names the operands, and what follows it.
 * @param a (Asm*)
 * @param r (u32) the register, or the extension of the opcode
 * @param m (Operand)
 * @return (void)
 */
static void modrm(Asm* a, u32 r, Operand m) {
    if (!m.mem) {
        byte(a, 0xC0 | (r & 7) << 3 | (m.r & 7));
        return;
    }
    u32 mod  = !m.disp && (m.r & 7) != RBP ? 0 : m.disp >= -128 && m.disp < 128 ? 1 : 2;
    bool sib = m.index != NOINDEX || (m.r & 7) == RSP;
    byte(a, mod << 6 | (r & 7) << 3 | (sib ? RSP : m.r & 7));
    if (sib)
        byte(a, (u32)m.scale << 6 | (m.index & 7) << 3 | (m.r & 7));
    if (mod)
        bytes(a, (u32)m.disp, mod == 1 ? 1 : 4);
}

/**
 * Append the prefixes of an instruction.
 * @param a (Asm*)
 * @param how (u32)
 * @param r (u32)
 * @param index (u32)
 * @param base (u32)
 * @return (void)
 */
static void prefixes(Asm* a, u32 how, u32 r, u32 index, u32 base) {
    if (how & P66)
        byte(a, 0x66);
    if (how & PF2)
        byte(a, 0xF2);
    if (how & PF3)
        byte(a, 0xF3);
    u32 rex = (how & W64 ? 8u : 0) | (r >> 3) << 2 | (index >> 3) << 1 | base >> 3;
    if (rex || how & BYTE_REG)
        byte(a, 0x40 | rex);
}

/**
 * Append an instruction with a register and an operand.
 * @param a (Asm*)
 * @param how (u32) W64, a prefix, BYTE_REG
 * @param op (u32) the opcode of up to three bytes, the first highest
 * @param r (u32)
 * @param m (Operand)
 * @return (void)
 */
static void x(Asm* a, u32 how, u32 op, u32 r, Operand m) {
    prefixes(a, how, r, m.mem && m.index != NOINDEX ? m.index : 0, m.r);
    for (int shift = 16; shift >= 0; shift -= 8)
        if (op >> shift)
            byte(a, (op >> shift) & 0xFF);
    modrm(a, r, m);
}

/**
 * The width prefix for an instruction of 32 or 64 bits.
 * @param wide (u32)
 * @return (u32)
 */
static u32 width(u32 wide) { return wide ? W64 : 0; }

/**
 * machine register = a constant; leaves the flags alone.
 * @param a (Asm*)
 * @param r (u32)
 * @param v (u64)
 * @return (void)
 */
static void constant(Asm* a, u32 r, u64 v) {
    bool wide = v > UINT32_MAX;
    prefixes(a, wide ? W64 : 0, 0, 0, r);
    byte(a, 0xB8 | (r & 7));
    bytes(a, v, wide ? 8 : 4);
}

/**
 * machine register = a register of the emitters, 32 or 64 bits; XZR is zero.
 * @param a (Asm*)
 * @param r (u32)
 * @param v (u32)
 * @param wide (u32)
 * @return (void)
 */
static void get(Asm* a, u32 r, u32 v, u32 wide) {
    if (v == XZR)
        constant(a, r, 0);
    else if (!wide || loc(v).mem || loc(v).r != r)
        x(a, width(wide), 0x8B, r, loc(v));
}

/**
 * A register of the emitters = all 64 bits of a machine register.
 * @param a (Asm*)
 * @param v (u32)
 * @param r (u32)
 * @return (void)
 */
static void put(Asm* a, u32 v, u32 r) {
    Operand m = loc(v);
    if (v != XZR && (m.mem || m.r != r))
        x(a, W64, 0x89, r, m);
}

/**
 * Find a register of the emitters in a machine register, loading it into tmp when it has none.
 * @param a (Asm*)
 * @param v (u32)
 * @param tmp (u32)
 * @return (u32)
 */
static u32 in_reg(Asm* a, u32 v, u32 tmp) {
    if (home[v])
        return home[v] - 1u;
    get(a, tmp, v, 1);
    return tmp;
}

/**
 * The operand for reading a register of the emitters; XZR goes through T1.
 * @param a (Asm*)
 * @param v (u32)
 * @return (Operand)
 */
static Operand src(Asm* a, u32 v) {
    if (v != XZR)
        return loc(v);
    constant(a, T1, 0);
    return reg(T1);
}

/**
 * What is known of the flags where two ways meet; a way that has not arrived tells nothing.
 * @param a (u8)
 * @param b (u8)
 * @return (u8)
 */
static u8 merged(u8 a, u8 b) {
    return a == b || b == FLAGS_UNSEEN ? a : a == FLAGS_UNSEEN ? b : FLAGS_MIXED;
}

/**
 * Make a label that is bound later.
 * @param a (Asm*)
 * @return (Label)
 */
Label label_new(Asm* a) {
    vec_push(&a->labels, UINT32_MAX);
    vec_push(&a->arriving, FLAGS_UNSEEN);
    return (Label)a->labels.n - 1;
}

/**
 * Bind a label to the current position.
 * @param a (Asm*)
 * @param l (Label)
 * @return (void)
 */
void asm_bind(Asm* a, Label l) {
    a->labels.p[l] = (u32)a->code.n;
    const u8 in    = a->dead ? a->arriving.p[l] : merged(a->flags, a->arriving.p[l]);
    a->flags       = in == FLAGS_UNSEEN ? FLAGS_NONE : in;
    a->dead        = false;
}

/**
 * Make a label at the current position.
 * @param a (Asm*)
 * @return (Label)
 */
Label label_here(Asm* a) {
    Label l = label_new(a);
    bind(a, l);
    return l;
}

/**
 * Append the four bytes of a distance to a label, filled in later.
 * @param a (Asm*)
 * @param l (Label)
 * @return (void)
 */
static void distance(Asm* a, Label l) {
    vec_push(&a->fixups, ((Fixup){(u32)a->code.n, l, 0}));
    bytes(a, 0, 4);
    a->arriving.p[l] = merged(a->arriving.p[l], a->flags);
}

/**
 * Jump to a label.
 * @param a (Asm*)
 * @param l (Label)
 * @return (void)
 */
void a_b(Asm* a, Label l) {
    byte(a, 0xE9);
    distance(a, l);
    a->dead = true;
}

/**
 * Jump to a label on a condition of the machine.
 * @param a (Asm*)
 * @param cc (u32)
 * @param l (Label)
 * @return (void)
 */
static void jcc(Asm* a, u32 cc, Label l) {
    byte(a, 0x0F);
    byte(a, 0x80 | cc);
    distance(a, l);
}

/**
 * Jump over the next conditional jump when two doubles were unordered.
 * @param a (Asm*)
 * @return (void)
 */
static void unless_ordered(Asm* a) {
    byte(a, 0x70 | X_P);
    byte(a, 6);
}

enum { UNORD_NOTHING, UNORD_TAKEN, UNORD_NOT };

typedef struct FloatCond {
    u8 unordered, cc;
} FloatCond;

/**
 * Jump to a label when the condition holds after the compare of two doubles.
 * @param a (Asm*)
 * @param c (Cond)
 * @param l (Label)
 * @return (void)
 */
static void float_jump(Asm* a, Cond c, Label l) {
    static const FloatCond how[] = {
        [CC_EQ] = {UNORD_NOT, X_E},     [CC_NE] = {UNORD_TAKEN, X_NE},
        [CC_HS] = {UNORD_TAKEN, X_AE},  [CC_LO] = {UNORD_NOT, X_B},
        [CC_MI] = {UNORD_NOT, X_B},     [CC_PL] = {UNORD_TAKEN, X_AE},
        [CC_VS] = {UNORD_NOTHING, X_P}, [CC_VC] = {UNORD_NOTHING, X_NP},
        [CC_HI] = {UNORD_TAKEN, X_A},   [CC_LS] = {UNORD_NOT, X_BE},
        [CC_GE] = {UNORD_NOT, X_AE},    [CC_LT] = {UNORD_TAKEN, X_B},
        [CC_GT] = {UNORD_NOTHING, X_A}, [CC_LE] = {UNORD_NOTHING, X_BE}};
    if (how[c].unordered == UNORD_TAKEN)
        jcc(a, X_P, l);
    else if (how[c].unordered == UNORD_NOT)
        unless_ordered(a);
    jcc(a, how[c].cc, l);
}

/**
 * Jump to a label when the condition holds. Code that no compare leads to is not to be run.
 * @param a (Asm*)
 * @param c (Cond)
 * @param l (Label)
 * @return (void)
 */
void a_bcc(Asm* a, Cond c, Label l) {
    static const u8 plain[] = {X_E,  X_NE, X_AE, X_B,  X_S, X_NS, X_O,
                               X_NO, X_A,  X_BE, X_GE, X_L, X_G,  X_LE};
    if (a->flags == FLAGS_INT)
        jcc(a, plain[c], l);
    else if (a->flags == FLAGS_FLOAT)
        float_jump(a, c, l);
    else
        a->unfit = true;
}

/**
 * Jump when a register is zero or when it is not, leaving the flags as they are: with jrcxz.
 * @param a (Asm*)
 * @param wide (u32)
 * @param r (u32)
 * @param l (Label)
 * @param zero (bool)
 * @return (void)
 */
static void keeping_jump(Asm* a, u32 wide, u32 r, Label l, bool zero) {
    x(a, W64, 0x8B, T1, reg(RCX));
    get(a, RCX, r, wide);
    byte(a, 0xE3);
    byte(a, 0);
    size_t from = a->code.n;
    x(a, W64, 0x8B, RCX, reg(T1));
    byte(a, zero ? 0xEB : 0xE9);
    size_t over = a->code.n;
    if (zero)
        byte(a, 0);
    else
        distance(a, l);
    a->code.p[from - 1] = (u8)(a->code.n - from);
    x(a, W64, 0x8B, RCX, reg(T1));
    if (zero) {
        byte(a, 0xE9);
        distance(a, l);
        a->code.p[over] = (u8)(a->code.n - over - 1);
    }
}

/**
 * Jump on whether a register is zero.
 * @param a (Asm*)
 * @param wide (u32)
 * @param r (u32)
 * @param l (Label)
 * @param zero (bool)
 * @return (void)
 */
static void zero_jump(Asm* a, u32 wide, u32 r, Label l, bool zero) {
    if (a->flags != FLAGS_NONE) {
        keeping_jump(a, wide, r, l, zero);
        return;
    }
    u32 m = in_reg(a, r, T0);
    x(a, width(wide), 0x85, m, reg(m));
    jcc(a, zero ? X_E : X_NE, l);
}

/**
 * Jump when a register is zero.
 * @param a (Asm*)
 * @param wide (u32) 64 bits
 * @param r (u32)
 * @param l (Label)
 * @return (void)
 */
void a_cbz(Asm* a, u32 wide, u32 r, Label l) { zero_jump(a, wide, r, l, true); }

/**
 * Jump when a register is not zero.
 * @param a (Asm*)
 * @param wide (u32)
 * @param r (u32)
 * @param l (Label)
 * @return (void)
 */
void a_cbnz(Asm* a, u32 wide, u32 r, Label l) { zero_jump(a, wide, r, l, false); }

/**
 * machine register = the address of a label, or the eight bytes there.
 * @param a (Asm*)
 * @param op (u32) lea or mov
 * @param r (u32)
 * @param l (Label)
 * @return (void)
 */
static void rip(Asm* a, u32 op, u32 r, Label l) {
    prefixes(a, W64, r, 0, 0);
    byte(a, op);
    byte(a, (r & 7) << 3 | 5);
    vec_push(&a->fixups, ((Fixup){(u32)a->code.n, l, 0}));
    bytes(a, 0, 4);
}

/**
 * d = the address of a label.
 * @param a (Asm*)
 * @param d (u32)
 * @param l (Label)
 * @return (void)
 */
void a_adr(Asm* a, u32 d, Label l) {
    rip(a, 0x8D, T0, l);
    put(a, d, T0);
}

/**
 * t = the 8 bytes at a label.
 * @param a (Asm*)
 * @param t (u32)
 * @param l (Label)
 * @return (void)
 */
void a_ldr_at(Asm* a, u32 t, Label l) {
    rip(a, 0x8B, T0, l);
    put(a, t, T0);
}

/**
 * Jump to the address in a register.
 * @param a (Asm*)
 * @param r (u32)
 * @return (void)
 */
void a_br(Asm* a, u32 r) {
    x(a, 0, 0xFF, 4, loc(r));
    a->dead = true;
}

/**
 * Run compiled code that comes back by a_ret: the way back goes where x30 has it, as the stack
 * must not grow with the calls of JavaScript.
 * @param a (Asm*)
 * @param to (Label) or the register r when to is UINT32_MAX
 * @param r (u32)
 * @return (void)
 */
static void enter(Asm* a, Label to, u32 r) {
    Label back = label_new(a);
    a_adr(a, LINK, back);
    a->flags = FLAGS_NONE;
    if (to == UINT32_MAX)
        a_br(a, r);
    else
        a_b(a, to);
    bind(a, back);
}

/**
 * Run the subroutine at a label.
 * @param a (Asm*)
 * @param l (Label)
 * @return (void)
 */
void a_bl(Asm* a, Label l) { enter(a, l, 0); }

/**
 * Run the compiled code whose address is in a register.
 * @param a (Asm*)
 * @param r (u32)
 * @return (void)
 */
void a_blr(Asm* a, u32 r) { enter(a, UINT32_MAX, r); }

/**
 * Go back to the address in x30.
 * @param a (Asm*)
 * @return (void)
 */
void a_ret(Asm* a) { a_br(a, LINK); }

/**
 * Call a C function: the first six registers of the emitters are its arguments, the first two its
 * result.
 * @param a (Asm*)
 * @param r (u32) has the address
 * @return (void)
 */
void a_call(Asm* a, u32 r) {
    get(a, R8, ARG5, 1);
    get(a, R9, ARG6, 1);
    x(a, 0, 0xFF, 2, loc(r));
    x(a, W64, 0x89, RAX, reg(RDI));
    x(a, W64, 0x89, RDX, reg(RSI));
    a->flags = FLAGS_NONE;
}

/**
 * Fill the first result with the bool that a C function returned: it sets the lowest byte only.
 * @param a (Asm*)
 * @return (void)
 */
void a_bool_result(Asm* a) { x(a, BYTE_REG, 0x0FB6, RDI, reg(RDI)); }

/**
 * d = n op m with an instruction of two operands.
 * @param a (Asm*)
 * @param op (u32) that reads its second operand
 * @param wide (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param flags (u8) what is known of the flags after it
 * @return (void)
 */
static void alu(Asm* a, u32 op, u32 wide, u32 d, u32 n, u32 m, u8 flags) {
    Operand right = src(a, m);
    get(a, T0, n, wide);
    x(a, width(wide), op, T0, right);
    put(a, d, T0);
    a->flags = flags;
}

#define ALU(name, op, flags)                                                                       \
    void name(Asm* a, u32 w, u32 d, u32 n, u32 m) { alu(a, op, w, d, n, m, flags); }
ALU(a_adds, 0x03, FLAGS_INT)
ALU(a_and, 0x23, FLAGS_NONE)
ALU(a_orr, 0x0B, FLAGS_NONE)
ALU(a_eor, 0x33, FLAGS_NONE)
ALU(a_mul, 0x0FAF, FLAGS_NONE)
#undef ALU

/**
 * Flags of n - m, and d = n - m.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32) XZR for a compare
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_subs(Asm* a, u32 w, u32 d, u32 n, u32 m) {
    alu(a, d == XZR ? 0x3B : 0x2B, w, d, n, m, FLAGS_INT);
}

/**
 * d = n + m, leaving the flags alone.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_add(Asm* a, u32 w, u32 d, u32 n, u32 m) {
    get(a, T1, m, 1);
    get(a, T0, n, 1);
    x(a, width(w), 0x8D, T0, at(T0, T1, 0, 0));
    put(a, d, T0);
}

/**
 * d = n - m, leaving the flags alone.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_sub(Asm* a, u32 w, u32 d, u32 n, u32 m) {
    get(a, T0, m, w);
    x(a, width(w), 0xF7, 2, reg(T0));
    get(a, T1, n, 1);
    x(a, width(w), 0x8D, T0, at(T0, T1, 0, 1));
    put(a, d, T0);
}

/**
 * d = n + v by lea, which leaves the flags alone.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param v (i32)
 * @return (void)
 */
static void offset(Asm* a, u32 w, u32 d, u32 n, i32 v) {
    u32 base = n == SP ? RSP : in_reg(a, n, T0);
    x(a, width(w), 0x8D, T0, at(base, NOINDEX, 0, v));
    put(a, d, T0);
}

/**
 * d = n + v.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32) SP is the stack
 * @param v (u32)
 * @return (void)
 */
void a_addi(Asm* a, u32 w, u32 d, u32 n, u32 v) { offset(a, w, d, n, (i32)v); }

/**
 * d = n - v.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param v (u32)
 * @return (void)
 */
void a_subi(Asm* a, u32 w, u32 d, u32 n, u32 v) { offset(a, w, d, n, -(i32)v); }

/**
 * d = n op a constant with an instruction of group 1.
 * @param a (Asm*)
 * @param ext (u32) which of them
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param v (u32)
 * @return (void)
 */
static void group1(Asm* a, u32 ext, u32 w, u32 d, u32 n, u32 v) {
    get(a, T0, n, w);
    x(a, width(w), 0x81, ext, reg(T0));
    bytes(a, v, 4);
    put(a, d, T0);
}

/**
 * Flags of n + v, and d = n + v.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param v (u32)
 * @return (void)
 */
void a_addsi(Asm* a, u32 w, u32 d, u32 n, u32 v) {
    group1(a, 0, w, d, n, v);
    a->flags = FLAGS_INT;
}

/**
 * Flags of n - v, and d = n - v.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32) XZR for a compare
 * @param n (u32)
 * @param v (u32)
 * @return (void)
 */
void a_subsi(Asm* a, u32 w, u32 d, u32 n, u32 v) {
    group1(a, d == XZR ? 7 : 5, w, d, n, v);
    a->flags = FLAGS_INT;
}

#define MASK(name, ext)                                                                            \
    void name(Asm* a, u32 d, u32 n, u32 v, u32 t) {                                                \
        group1(a, ext, 0, d, n, v);                                                                \
        a->flags = FLAGS_NONE;                                                                     \
    }
MASK(a_andi, 4)
MASK(a_orri, 1)
MASK(a_eori, 6)
#undef MASK

/**
 * Shift a machine register by a constant.
 * @param a (Asm*)
 * @param ext (u32) which shift
 * @param w (u32)
 * @param r (u32)
 * @param s (u32)
 * @return (void)
 */
static void shift_by(Asm* a, u32 ext, u32 w, u32 r, u32 s) {
    x(a, width(w), 0xC1, ext, reg(r));
    byte(a, s);
    a->flags = FLAGS_NONE;
}

/**
 * d = n shifted by a constant.
 * @param a (Asm*)
 * @param ext (u32)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param s (u32)
 * @return (void)
 */
static void shifted(Asm* a, u32 ext, u32 w, u32 d, u32 n, u32 s) {
    get(a, T0, n, w);
    shift_by(a, ext, w, T0, s);
    put(a, d, T0);
}

enum { SHL = 4, SHR = 5, SAR = 7 };

/**
 * d = n >> s, 32 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param s (u32)
 * @return (void)
 */
void a_lsri32(Asm* a, u32 d, u32 n, u32 s) { shifted(a, SHR, 0, d, n, s); }

/**
 * d = n >> s with its sign, 32 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param s (u32)
 * @return (void)
 */
void a_asri32(Asm* a, u32 d, u32 n, u32 s) { shifted(a, SAR, 0, d, n, s); }

/**
 * d = n >> s, 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param s (u32)
 * @return (void)
 */
void a_lsri(Asm* a, u32 d, u32 n, u32 s) { shifted(a, SHR, 1, d, n, s); }

/**
 * d = n << s, 32 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param s (u32)
 * @return (void)
 */
void a_lsli32(Asm* a, u32 d, u32 n, u32 s) { shifted(a, SHL, 0, d, n, s); }

/**
 * d = the w bits of n from lsb.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param lsb (u32)
 * @param w (u32)
 * @return (void)
 */
void a_ubfx(Asm* a, u32 d, u32 n, u32 lsb, u32 w) {
    get(a, T0, n, 1);
    shift_by(a, SHL, 1, T0, 64 - lsb - w);
    shift_by(a, SHR, 1, T0, 64 - w);
    put(a, d, T0);
}

/**
 * d = n shifted by m, 32 or 64 bits: rcx is kept.
 * @param a (Asm*)
 * @param ext (u32)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
static void shift_var(Asm* a, u32 ext, u32 w, u32 d, u32 n, u32 m) {
    get(a, T0, n, w);
    x(a, W64, 0x8B, T1, reg(RCX));
    get(a, RCX, m, 0);
    x(a, width(w), 0xD3, ext, reg(T0));
    x(a, W64, 0x8B, RCX, reg(T1));
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * d = n << m.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_lslv(Asm* a, u32 w, u32 d, u32 n, u32 m) { shift_var(a, SHL, w, d, n, m); }

/**
 * d = n >> m.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_lsrv(Asm* a, u32 w, u32 d, u32 n, u32 m) { shift_var(a, SHR, w, d, n, m); }

/**
 * d = n >> m with its sign.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_asrv(Asm* a, u32 w, u32 d, u32 n, u32 m) { shift_var(a, SAR, w, d, n, m); }

/**
 * d = n / m toward zero; 0 for m 0 and n negated for m -1, where the machine would trap. rdx is
 * kept.
 * @param a (Asm*)
 * @param w (u32) only 32 bits are divided
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_sdiv(Asm* a, u32 w, u32 d, u32 n, u32 m) {
    Label zero = label_new(a), minus = label_new(a), done = label_new(a);
    a->unfit |= w != 0;
    get(a, T1, m, 0);
    get(a, T0, n, 0);
    x(a, W64, 0x89, RDX, loc(SAVE_SLOT));
    x(a, 0, 0x85, T1, reg(T1));
    jcc(a, X_E, zero);
    x(a, 0, 0x83, 7, reg(T1));
    byte(a, 0xFF);
    jcc(a, X_E, minus);
    byte(a, 0x99);
    x(a, 0, 0xF7, 7, reg(T1));
    a_b(a, done);
    bind(a, zero);
    constant(a, T0, 0);
    a_b(a, done);
    bind(a, minus);
    x(a, 0, 0xF7, 3, reg(T0));
    bind(a, done);
    x(a, W64, 0x8B, RDX, loc(SAVE_SLOT));
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * d = the 64-bit product of two 32-bit integers.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_smull(Asm* a, u32 d, u32 n, u32 m) {
    x(a, W64, 0x63, T0, src(a, n));
    x(a, W64, 0x63, T1, src(a, m));
    x(a, W64, 0x0FAF, T0, reg(T1));
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * The same for two unsigned ones.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_umull(Asm* a, u32 d, u32 n, u32 m) {
    get(a, T0, n, 0);
    get(a, T1, m, 0);
    x(a, W64, 0x0FAF, T0, reg(T1));
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * d = ra - n * m.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param ra (u32)
 * @return (void)
 */
void a_msub(Asm* a, u32 w, u32 d, u32 n, u32 m, u32 ra) {
    Operand right = src(a, m);
    get(a, T0, n, w);
    x(a, width(w), 0x0FAF, T0, right);
    get(a, T1, ra, w);
    x(a, width(w), 0x2B, T1, reg(T0));
    put(a, d, T1);
    a->flags = FLAGS_NONE;
}

/**
 * d = how many zero bits n begins with, of 32.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_clz32(Asm* a, u32 d, u32 n) {
    get(a, T0, n, 0);
    constant(a, T1, 63);
    x(a, 0, 0x0FBD, T0, reg(T0));
    x(a, 0, 0x0F44, T0, reg(T1));
    x(a, 0, 0x83, 6, reg(T0));
    byte(a, 31);
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * d = n with the tag of an integer.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_tag_int(Asm* a, u32 d, u32 n) {
    get(a, T0, n, 1);
    constant(a, T1, JS_TAG_INT);
    x(a, W64, 0x0B, T0, reg(T1));
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * d = the low half of n with its sign.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_sxtw(Asm* a, u32 d, u32 n) {
    x(a, W64, 0x63, T0, src(a, n));
    put(a, d, T0);
}

/**
 * d = ~m.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param m (u32)
 * @return (void)
 */
void a_mvn(Asm* a, u32 w, u32 d, u32 m) {
    get(a, T0, m, w);
    x(a, width(w), 0xF7, 2, reg(T0));
    put(a, d, T0);
}

/**
 * d = s, 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param s (u32)
 * @return (void)
 */
void a_mov(Asm* a, u32 d, u32 s) {
    if (d != s)
        put(a, d, in_reg(a, s, T0));
}

/**
 * d = the low half of s.
 * @param a (Asm*)
 * @param d (u32)
 * @param s (u32)
 * @return (void)
 */
void a_movw(Asm* a, u32 d, u32 s) {
    get(a, T0, s, 0);
    put(a, d, T0);
}

/**
 * d = a 64-bit constant.
 * @param a (Asm*)
 * @param d (u32)
 * @param v (u64)
 * @return (void)
 */
void a_imm(Asm* a, u32 d, u64 v) {
    u32 r = home[d] ? home[d] - 1u : T0;
    constant(a, r, v);
    put(a, d, r);
}

/**
 * d = 16 bits at one of the four places of a word, the rest zero.
 * @param a (Asm*)
 * @param d (u32)
 * @param imm16 (u32)
 * @param hw (u32)
 * @return (void)
 */
void a_movz(Asm* a, u32 d, u32 imm16, u32 hw) { a_imm(a, d, (u64)imm16 << (16 * hw)); }

/**
 * d = n + (m << sh), 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param sh (u32)
 * @return (void)
 */
void a_add_lsl(Asm* a, u32 d, u32 n, u32 m, u32 sh) {
    get(a, T1, m, 1);
    if (sh > 3)
        shift_by(a, SHL, 1, T1, sh);
    get(a, T0, n, 1);
    x(a, W64, 0x8D, T0, at(T0, T1, sh > 3 ? 0 : sh, 0));
    put(a, d, T0);
}

/**
 * d = n + (v << 12), 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param v (u32)
 * @return (void)
 */
void a_addhi(Asm* a, u32 d, u32 n, u32 v) { offset(a, 1, d, n, (i32)(v << 12)); }

/**
 * Flags of n - the low half of m with its sign.
 * @param a (Asm*)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_cmp_sxtw(Asm* a, u32 n, u32 m) {
    x(a, W64, 0x63, T1, src(a, m));
    get(a, T0, n, 1);
    x(a, W64, 0x3B, T0, reg(T1));
    a->flags = FLAGS_INT;
}

/**
 * d = c ? n : m.
 * @param a (Asm*)
 * @param w (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param c (Cond)
 * @return (void)
 */
void a_csel(Asm* a, u32 w, u32 d, u32 n, u32 m, Cond c) {
    Label yes = label_new(a), done = label_new(a);
    u8 flags = a->flags;
    a_bcc(a, c, yes);
    get(a, T0, m, w);
    a_b(a, done);
    bind(a, yes);
    get(a, T0, n, w);
    bind(a, done);
    put(a, d, T0);
    a->flags = flags;
}

/**
 * d = c ? n + 1 : n, 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param c (Cond)
 * @return (void)
 */
void a_cinc(Asm* a, u32 d, u32 n, Cond c) {
    Label yes = label_new(a), done = label_new(a);
    u8 flags = a->flags;
    get(a, T0, n, 1);
    a_bcc(a, c, yes);
    a_b(a, done);
    bind(a, yes);
    x(a, W64, 0x8D, T0, at(T0, NOINDEX, 0, 1));
    bind(a, done);
    put(a, d, T0);
    a->flags = flags;
}

/**
 * Load 1, 2, 4 or 8 bytes into a register of the emitters, zeros above them.
 * @param a (Asm*)
 * @param size (u32) as a power of two
 * @param t (u32)
 * @param m (Operand)
 * @return (void)
 */
static void load(Asm* a, u32 size, u32 t, Operand m) {
    static const u32 op[] = {0x0FB6, 0x0FB7, 0x8B, 0x8B};
    u32 r                 = home[t] ? home[t] - 1u : T1;
    x(a, size == 3 ? W64 : 0, op[size], r, m);
    put(a, t, r);
}

/**
 * Store the low 1, 2, 4 or 8 bytes of a register of the emitters.
 * @param a (Asm*)
 * @param size (u32) as a power of two
 * @param t (u32)
 * @param m (Operand)
 * @return (void)
 */
static void store(Asm* a, u32 size, u32 t, Operand m) {
    static const u32 how[] = {BYTE_REG, P66, 0, W64};
    u32 r                  = in_reg(a, t, T1);
    x(a, how[size], size ? 0x89 : 0x88, r, m);
}

/**
 * The memory at a register of the emitters plus off; SP is the stack. May use T0.
 * @param a (Asm*)
 * @param n (u32)
 * @param off (i32)
 * @return (Operand)
 */
static Operand based(Asm* a, u32 n, i32 off) {
    return at(n == SP ? RSP : in_reg(a, n, T0), NOINDEX, 0, off);
}

/**
 * The memory at n + the low half of m, shifted; uses T0 and T1.
 * @param a (Asm*)
 * @param n (u32)
 * @param m (u32)
 * @param scale (u32)
 * @return (Operand)
 */
static Operand indexed(Asm* a, u32 n, u32 m, u32 scale) {
    get(a, T1, m, 0);
    get(a, T0, n, 1);
    x(a, W64, 0x8D, T0, at(T0, T1, scale, 0));
    return at(T0, NOINDEX, 0, 0);
}

/**
 * Load 1, 2, 4 or 8 bytes at n + off.
 * @param a (Asm*)
 * @param size (u32)
 * @param t (u32)
 * @param n (u32)
 * @param off (u32)
 * @return (void)
 */
void a_ldr(Asm* a, u32 size, u32 t, u32 n, u32 off) { load(a, size, t, based(a, n, (i32)off)); }

/**
 * Store 1, 2, 4 or 8 bytes at n + off.
 * @param a (Asm*)
 * @param size (u32)
 * @param t (u32)
 * @param n (u32)
 * @param off (u32)
 * @return (void)
 */
void a_str(Asm* a, u32 size, u32 t, u32 n, u32 off) { store(a, size, t, based(a, n, (i32)off)); }

/**
 * Load from n + (m << size).
 * @param a (Asm*)
 * @param size (u32)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_ldrx(Asm* a, u32 size, u32 t, u32 n, u32 m) { load(a, size, t, indexed(a, n, m, size)); }

/**
 * Store to n + (m << size).
 * @param a (Asm*)
 * @param size (u32)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_strx(Asm* a, u32 size, u32 t, u32 n, u32 m) { store(a, size, t, indexed(a, n, m, size)); }

/**
 * Load 1 or 2 bytes with their sign into 32 bits.
 * @param a (Asm*)
 * @param size (u32)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_ldrsx(Asm* a, u32 size, u32 t, u32 n, u32 m) {
    Operand from = indexed(a, n, m, size);
    x(a, 0, size ? 0x0FBF : 0x0FBE, T1, from);
    put(a, t, T1);
}

/**
 * Load two words.
 * @param a (Asm*)
 * @param t (u32)
 * @param t2 (u32)
 * @param n (u32)
 * @param off (i32)
 * @return (void)
 */
void a_ldp(Asm* a, u32 t, u32 t2, u32 n, i32 off) {
    get(a, T0, n, 1);
    load(a, 3, t, at(T0, NOINDEX, 0, off));
    load(a, 3, t2, at(T0, NOINDEX, 0, off + 8));
}

/**
 * Store two words.
 * @param a (Asm*)
 * @param t (u32)
 * @param t2 (u32)
 * @param n (u32)
 * @param off (i32)
 * @return (void)
 */
void a_stp(Asm* a, u32 t, u32 t2, u32 n, i32 off) {
    Operand to = based(a, n, off);
    store(a, 3, t, to);
    to.disp += 8;
    store(a, 3, t2, to);
}

/**
 * An instruction on two floating point registers.
 * @param a (Asm*)
 * @param how (u32)
 * @param op (u32)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
static void sse(Asm* a, u32 how, u32 op, u32 d, u32 n) { x(a, how, op, d, reg(n)); }

/**
 * d = n for doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fmov(Asm* a, u32 d, u32 n) {
    if (d != n)
        sse(a, 0, 0x0F28, d, n);
}

/**
 * The bits of a general register, as a double.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fmov_dx(Asm* a, u32 d, u32 n) { x(a, P66 | W64, 0x0F6E, d, src(a, n)); }

/**
 * The bits of a double, in a general register.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fmov_xd(Asm* a, u32 d, u32 n) { x(a, P66 | W64, 0x0F7E, n, loc(d)); }

/**
 * d = n op m for doubles.
 * @param a (Asm*)
 * @param op (u32)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
static void f64_op(Asm* a, u32 op, u32 d, u32 n, u32 m) {
    a_fmov(a, F1, n);
    sse(a, PF2, op, F1, m);
    a_fmov(a, d, F1);
}

/**
 * d = n + m for doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fadd(Asm* a, u32 d, u32 n, u32 m) { f64_op(a, 0x0F58, d, n, m); }

/**
 * d = n - m for doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fsub(Asm* a, u32 d, u32 n, u32 m) { f64_op(a, 0x0F5C, d, n, m); }

/**
 * d = n * m for doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fmul(Asm* a, u32 d, u32 n, u32 m) { f64_op(a, 0x0F59, d, n, m); }

/**
 * d = n / m for doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fdiv(Asm* a, u32 d, u32 n, u32 m) { f64_op(a, 0x0F5E, d, n, m); }

/**
 * The larger or smaller of two doubles, NaN when one is, with -0 below +0.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param max (bool)
 * @return (void)
 */
static void extreme(Asm* a, u32 d, u32 n, u32 m, bool max) {
    Label nan = label_new(a), equal = label_new(a), done = label_new(a);
    a_fmov(a, F1, n);
    sse(a, P66, 0x0F2E, F1, m);
    jcc(a, X_P, nan);
    jcc(a, X_E, equal);
    sse(a, PF2, max ? 0x0F5F : 0x0F5D, F1, m);
    a_b(a, done);
    bind(a, equal);
    sse(a, P66, max ? 0x0F54 : 0x0F56, F1, m);
    a_b(a, done);
    bind(a, nan);
    sse(a, PF2, 0x0F58, F1, m);
    bind(a, done);
    a_fmov(a, d, F1);
    a->flags = FLAGS_NONE;
}

/**
 * d = the larger of two doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fmax(Asm* a, u32 d, u32 n, u32 m) { extreme(a, d, n, m, true); }

/**
 * d = the smaller of two doubles.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fmin(Asm* a, u32 d, u32 n, u32 m) { extreme(a, d, n, m, false); }

/**
 * d = ra - n * m, rounded once. A processor without FMA leaves such a function interpreted.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param m (u32)
 * @param ra (u32)
 * @return (void)
 */
void a_fmsub(Asm* a, u32 d, u32 n, u32 m, u32 ra) {
    a->unfit |= !__builtin_cpu_supports("fma");
    a_fmov(a, F1, ra);
    a_fmov(a, F0, n);
    byte(a, 0xC4);
    byte(a, 0x42 | (m < 8 ? 0x20u : 0));
    byte(a, 0x80 | (~F0 & 15u) << 3 | 1);
    byte(a, 0xBD);
    modrm(a, F1, reg(m));
    a_fmov(a, d, F1);
}

/**
 * Change the sign bit of a double as the mask says.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param mask (u64)
 * @param op (u32) and or xor
 * @return (void)
 */
static void sign_op(Asm* a, u32 d, u32 n, u64 mask, u32 op) {
    constant(a, T0, mask);
    x(a, P66 | W64, 0x0F6E, F0, reg(T0));
    a_fmov(a, F1, n);
    sse(a, P66, op, F1, F0);
    a_fmov(a, d, F1);
}

/**
 * d = -n.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fneg(Asm* a, u32 d, u32 n) { sign_op(a, d, n, 1ull << 63, 0x0F57); }

/**
 * d = n without its sign.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fabs(Asm* a, u32 d, u32 n) { sign_op(a, d, n, ~(1ull << 63), 0x0F54); }

/**
 * d = the square root of n.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fsqrt(Asm* a, u32 d, u32 n) { sse(a, PF2, 0x0F51, d, n); }

/**
 * Round a double to an integer.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @param mode (u32)
 * @return (void)
 */
static void round_to(Asm* a, u32 d, u32 n, u32 mode) {
    sse(a, P66, 0x0F3A0B, d, n);
    byte(a, mode);
}

/**
 * Round down.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_frintm(Asm* a, u32 d, u32 n) { round_to(a, d, n, 9); }

/**
 * Round up.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_frintp(Asm* a, u32 d, u32 n) { round_to(a, d, n, 10); }

/**
 * Round toward zero.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_frintz(Asm* a, u32 d, u32 n) { round_to(a, d, n, 11); }

/**
 * d = a 32-bit integer as a double.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_scvtf_w(Asm* a, u32 d, u32 n) { x(a, PF2, 0x0F2A, d, src(a, n)); }

/**
 * d = a 64-bit integer as a double.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_scvtf_x(Asm* a, u32 d, u32 n) { x(a, PF2 | W64, 0x0F2A, d, src(a, n)); }

/**
 * d = an unsigned 32-bit integer as a double.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_ucvtf_w(Asm* a, u32 d, u32 n) {
    get(a, T0, n, 0);
    x(a, PF2 | W64, 0x0F2A, d, reg(T0));
}

/**
 * d = a double truncated to an integer. One that does not fit gives the lowest integer.
 * @param a (Asm*)
 * @param how (u32) W64 or nothing
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
static void truncate_to(Asm* a, u32 how, u32 d, u32 n) {
    x(a, PF2 | how, 0x0F2C, T0, reg(n));
    put(a, d, T0);
}

/**
 * d = n truncated to 32 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fcvtzs_w(Asm* a, u32 d, u32 n) { truncate_to(a, 0, d, n); }

/**
 * d = n truncated to 64 bits.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fcvtzs_x(Asm* a, u32 d, u32 n) { truncate_to(a, W64, d, n); }

/**
 * d = a double rounded to the nearest integer, even for a half, as far as 32 bits reach; 0 for
 * NaN.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fcvtns_w(Asm* a, u32 d, u32 n) {
    static const f64 ends[2] = {-2147483648.0, 2147483647.0};
    Label nan = label_new(a), done = label_new(a);
    sse(a, P66, 0x0F2E, n, n);
    jcc(a, X_P, nan);
    a_fmov(a, F1, n);
    for (u32 i = 0; i < 2; i++) {
        u64 bits;
        memcpy(&bits, &ends[i], 8);
        constant(a, T0, bits);
        x(a, P66 | W64, 0x0F6E, F0, reg(T0));
        sse(a, PF2, i ? 0x0F5D : 0x0F5F, F1, F0);
    }
    x(a, PF2, 0x0F2D, T0, reg(F1));
    a_b(a, done);
    bind(a, nan);
    constant(a, T0, 0);
    bind(a, done);
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * ToInt32 of a double. Beyond 63 bits the mantissa is shifted by hand; rcx is kept.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fjcvtzs(Asm* a, u32 d, u32 n) {
    Label done = label_new(a), zero = label_new(a), positive = label_new(a);
    x(a, PF2 | W64, 0x0F2C, T0, reg(n));
    x(a, W64, 0x83, 7, reg(T0));
    byte(a, 1);
    jcc(a, X_NO, done);
    x(a, W64, 0x89, RCX, loc(SAVE_SLOT));
    x(a, P66 | W64, 0x0F7E, n, reg(T1));
    x(a, W64, 0x8B, RCX, reg(T1));
    shift_by(a, SHR, 1, RCX, 52);
    x(a, 0, 0x81, 4, reg(RCX));
    bytes(a, 0x7FF, 4);
    x(a, 0, 0x81, 5, reg(RCX));
    bytes(a, 1075, 4);
    x(a, 0, 0x83, 7, reg(RCX));
    byte(a, 32);
    jcc(a, X_AE, zero);
    x(a, W64, 0x8B, T0, reg(T1));
    x(a, W64, 0xD3, SHL, reg(T0));
    x(a, W64, 0x85, T1, reg(T1));
    jcc(a, X_NS, positive);
    x(a, 0, 0xF7, 3, reg(T0));
    a_b(a, positive);
    bind(a, zero);
    constant(a, T0, 0);
    bind(a, positive);
    x(a, W64, 0x8B, RCX, loc(SAVE_SLOT));
    bind(a, done);
    x(a, 0, 0x8B, T0, reg(T0));
    put(a, d, T0);
    a->flags = FLAGS_NONE;
}

/**
 * A float as a double.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fcvt_ds(Asm* a, u32 d, u32 n) { sse(a, PF3, 0x0F5A, d, n); }

/**
 * A double as a float.
 * @param a (Asm*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
void a_fcvt_sd(Asm* a, u32 d, u32 n) { sse(a, PF2, 0x0F5A, d, n); }

/**
 * Flags of n - m for doubles.
 * @param a (Asm*)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_fcmp(Asm* a, u32 n, u32 m) {
    sse(a, P66, 0x0F2E, n, m);
    a->flags = FLAGS_FLOAT;
}

/**
 * Compare a double with zero.
 * @param a (Asm*)
 * @param n (u32)
 * @return (void)
 */
void a_fcmp0(Asm* a, u32 n) {
    sse(a, P66, 0x0F57, F0, F0);
    a_fcmp(a, n, F0);
}

/**
 * Turn the flags of a compare of doubles into those of one of integers, for equality only: where
 * the ways from both meet.
 * @param a (Asm*)
 * @return (void)
 */
void a_equality_flags(Asm* a) {
    byte(a, 0x70 | X_NP);
    byte(a, 3);
    x(a, W64, 0x85, RSP, reg(RSP));
    a->flags = FLAGS_INT;
}

/**
 * Load a double from n + (m << 3).
 * @param a (Asm*)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_ldrdx(Asm* a, u32 t, u32 n, u32 m) {
    Operand from = indexed(a, n, m, 3);
    x(a, PF2, 0x0F10, t, from);
}

/**
 * Load a float from n + (m << 2).
 * @param a (Asm*)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_ldrfx(Asm* a, u32 t, u32 n, u32 m) {
    Operand from = indexed(a, n, m, 2);
    x(a, PF3, 0x0F10, t, from);
}

/**
 * Store a double or a float, any NaN as the one that the interpreter stores: the machine's own has
 * its sign set.
 * @param a (Asm*)
 * @param how (u32) the prefix of the width
 * @param t (u32)
 * @param to (Operand)
 * @param nan (u64)
 * @return (void)
 */
static void store_float(Asm* a, u32 how, u32 t, Operand to, u64 nan) {
    Label plain = label_new(a);
    a_fmov(a, F1, t);
    sse(a, how == PF2 ? P66 : 0, 0x0F2E, t, t);
    jcc(a, X_NP, plain);
    constant(a, T1, nan);
    x(a, P66 | W64, 0x0F6E, F1, reg(T1));
    bind(a, plain);
    x(a, how, 0x0F11, F1, to);
    a->flags = FLAGS_NONE;
}

/**
 * Store a double to n + (m << 3).
 * @param a (Asm*)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_strdx(Asm* a, u32 t, u32 n, u32 m) {
    store_float(a, PF2, t, indexed(a, n, m, 3), 0x7FF8000000000000ull);
}

/**
 * Store a float to n + (m << 2).
 * @param a (Asm*)
 * @param t (u32)
 * @param n (u32)
 * @param m (u32)
 * @return (void)
 */
void a_strfx(Asm* a, u32 t, u32 n, u32 m) {
    store_float(a, PF3, t, indexed(a, n, m, 2), 0x7FC00000u);
}

/**
 * Fill in the distances of all jumps; false when the code is not to be used.
 * @param a (Asm*)
 * @return (bool)
 */
bool asm_resolve(Asm* a) {
    for (size_t i = 0; i < a->fixups.n; i++) {
        Fixup f = a->fixups.p[i];
        if (a->labels.p[f.to] == UINT32_MAX)
            panic("jit: label without a place");
        u32 d = a->labels.p[f.to] - (f.at + 4);
        memcpy(a->code.p + f.at, &d, 4);
    }
    return !a->unfit;
}

/**
 * How far into the code a label lies, in bytes.
 * @param a (constAsm*)
 * @param l (Label)
 * @return (u32)
 */
u32 asm_offset(const Asm* a, Label l) { return a->labels.p[l]; }

/**
 * How many bytes of code there are.
 * @param a (constAsm*)
 * @return (u32)
 */
u32 asm_size(const Asm* a) { return (u32)a->code.n; }

/**
 * Pad the code to where eight bytes of data may begin.
 * @param a (Asm*)
 * @return (void)
 */
void asm_align(Asm* a) {
    while (a->code.n % 8)
        byte(a, 0xCC);
}

/**
 * Append eight bytes of data.
 * @param a (Asm*)
 * @param v (u64)
 * @return (void)
 */
void asm_data64(Asm* a, u64 v) { bytes(a, v, 8); }

/**
 * Emit the way into compiled code and the way out of it.
 * @param a (Asm*)
 * @return (u32) where the way out begins
 */
u32 asm_gates(Asm* a) {
    static const u8 kept[] = {RBP, RBX, R12, R13, R14, R15};
    for (u32 i = 0; i < GATE_ROOM; i++)
        byte(a, 0xCC);
    for (u32 i = 0; i < ARRAY_LEN(kept); i++) {
        prefixes(a, 0, 0, 0, kept[i]);
        byte(a, 0x50 | (kept[i] & 7));
    }
    x(a, W64, 0x81, 5, reg(RSP));
    bytes(a, FRAME_BYTES, 4);
    a_mov(a, X_RT, 0);
    x(a, W64, 0x89, RSI, loc(9));
    x(a, W64, 0x89, RDX, loc(0));
    a_ldr(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_ldr(a, 3, X_REGS, X_FRAME, OFF(Frame, regs));
    a_imm(a, X_TAG, JS_TAG_INT);
    x(a, W64, 0x8B, T0, loc(9));
    x(a, 0, 0xFF, 4, reg(T0));
    u32 out = asm_size(a);
    get(a, T0, 0, 1);
    get(a, RDX, 1, 1);
    x(a, W64, 0x81, 0, reg(RSP));
    bytes(a, FRAME_BYTES, 4);
    for (u32 i = ARRAY_LEN(kept); i--;) {
        prefixes(a, 0, 0, 0, kept[i]);
        byte(a, 0x58 | (kept[i] & 7));
    }
    byte(a, 0xC3);
    return out;
}
#endif
