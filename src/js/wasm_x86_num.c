#include "wasm_x86.h"

#ifdef JIT_X86

#define TRUNCATE(name, F, U, least, lo, hi, cast)                                                  \
    static XPair name(u64 bits) {                                                                  \
        F v;                                                                                       \
        U u = (U)bits;                                                                             \
        memcpy(&v, &u, sizeof v);                                                                  \
        if (!(v least lo && v < hi))                                                               \
            return (XPair){0, 0};                                                                  \
        return (XPair){(u64)cast v, 1};                                                            \
    }
#define SATURATE(name, F, U, lo, hi, min, max, cast, I)                                            \
    static XPair name(u64 bits) {                                                                  \
        F v;                                                                                       \
        U u = (U)bits;                                                                             \
        memcpy(&v, &u, sizeof v);                                                                  \
        return (XPair){(u64)cast(v != v ? (I)0 : v <= lo ? min : v >= hi ? max : (I)v), 1};        \
    }

TRUNCATE(trunc_i32_f32_s, f32, u32, >=, -0x1p31f, 0x1p31f, (u32)(i32))
TRUNCATE(trunc_i32_f32_u, f32, u32, >, -1.0f, 0x1p32f, (u32))
TRUNCATE(trunc_i32_f64_s, f64, u64, >, -0x1.00000002p31, 0x1p31, (u32)(i32))
TRUNCATE(trunc_i32_f64_u, f64, u64, >, -1.0, 0x1p32, (u32))
TRUNCATE(trunc_i64_f32_s, f32, u32, >=, -0x1p63f, 0x1p63f, (i64))
TRUNCATE(trunc_i64_f32_u, f32, u32, >, -1.0f, 0x1p64f, (u64))
TRUNCATE(trunc_i64_f64_s, f64, u64, >=, -0x1p63, 0x1p63, (i64))
TRUNCATE(trunc_i64_f64_u, f64, u64, >, -1.0, 0x1p64, (u64))
SATURATE(sat_i32_f32_s, f32, u32, -0x1p31f, 0x1p31f, INT32_MIN, INT32_MAX, (u32), i32)
SATURATE(sat_i32_f32_u, f32, u32, 0, 0x1p32f, 0, UINT32_MAX, (u32), u32)
SATURATE(sat_i32_f64_s, f64, u64, -0x1p31, 0x1p31, INT32_MIN, INT32_MAX, (u32), i32)
SATURATE(sat_i32_f64_u, f64, u64, 0, 0x1p32, 0, UINT32_MAX, (u32), u32)
SATURATE(sat_i64_f32_s, f32, u32, -0x1p63f, 0x1p63f, INT64_MIN, INT64_MAX, (u64), i64)
SATURATE(sat_i64_f32_u, f32, u32, 0, 0x1p64f, 0, UINT64_MAX, (u64), u64)
SATURATE(sat_i64_f64_s, f64, u64, -0x1p63, 0x1p63, INT64_MIN, INT64_MAX, (u64), i64)
SATURATE(sat_i64_f64_u, f64, u64, 0, 0x1p64, 0, UINT64_MAX, (u64), u64)

/**
 * u64 to f32, as bits.
 * @param v (u64)
 * @return (XPair)
 */
static XPair f32_of_u64(u64 v) {
    f32 f = (f32)v;
    u32 u;
    memcpy(&u, &f, 4);
    return (XPair){u, 1};
}

/**
 * u64 to f64, as bits.
 * @param v (u64)
 * @return (XPair)
 */
static XPair f64_of_u64(u64 v) {
    f64 f = (f64)v;
    u64 u;
    memcpy(&u, &f, 8);
    return (XPair){u, 1};
}

typedef XPair (*XConvert)(u64);

/**
 * Compare two integers, and set a slot or branch.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void compare(X86* x, const WIns* i) {
    static const u8 cc[] = {XCC_E,  XCC_NE, XCC_L,  XCC_GE, XCC_B,
                            XCC_AE, XCC_G,  XCC_LE, XCC_A,  XCC_BE};
    u32 op = i->op % 20u, wide = (i->op / 20u) & 1, how = wide ? XW : 0;
    x_get(x, wide, XAX, i->b);
    if (op & 1) {
        x_rr(x, how, 0x81, 7, XAX);
        x_bytes(x, (u32)(i32)(i16)i->c, 4);
    } else {
        x_slot(x, how, 0x3B, XAX, i->c);
    }
    if (i->op >= WI_BR_CMP) {
        x_jump(x, cc[op / 2], x->pc + 1 + (u32)i[1].d);
        return;
    }
    x_rr(x, 0, 0x0F90 | cc[op / 2], 0, XAX);
    x_rr(x, 0, 0x0FB6, XAX, XAX);
    x_put(x, i->a, XAX);
}

/**
 * Add, subtract, multiply and the bit operations.
 * @param x (X86*)
 * @param i (const WIns*)
 * @param kind (u32) ADD SUB MUL AND OR XOR
 * @param wide (u32)
 * @param imm (bool)
 * @return (void)
 */
static void arithmetic(X86* x, const WIns* i, u32 kind, u32 wide, bool imm) {
    static const u32 op[] = {0x03, 0x2B, 0x0FAF, 0x23, 0x0B, 0x33};
    static const u8 ext[] = {0, 5, 0, 4, 1, 6};
    u32 how               = wide ? XW : 0;
    x_get(x, wide, XAX, i->b);
    if (!imm)
        x_slot(x, how, op[kind], XAX, i->c);
    else if (kind == 2)
        x_rr(x, how, 0x69, XAX, XAX);
    else
        x_rr(x, how, 0x81, ext[kind], XAX);
    if (imm)
        x_bytes(x, (u32)(i32)(i16)i->c, 4);
    x_put(x, i->a, XAX);
}

/**
 * Shifts and rotations; the machine takes the count modulo the width, as WebAssembly does.
 * @param x (X86*)
 * @param i (const WIns*)
 * @param kind (u32) SHL SHR_S SHR_U ROTL ROTR
 * @param wide (u32)
 * @param imm (bool)
 * @return (void)
 */
static void shift(X86* x, const WIns* i, u32 kind, u32 wide, bool imm) {
    static const u8 ext[] = {4, 7, 5, 0, 1};
    u32 how               = wide ? XW : 0;
    x_get(x, wide, XAX, i->b);
    if (imm) {
        x_rr(x, how, 0xC1, ext[kind], XAX);
        x_byte(x, i->c & (wide ? 63 : 31));
    } else {
        x_get(x, 0, XCX, i->c);
        x_rr(x, how, 0xD3, ext[kind], XAX);
    }
    x_put(x, i->a, XAX);
}

/**
 * Division and remainder, which trap.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void divide(X86* x, const WIns* i) {
    u32 k = i->op - WI_I32_DIV_S, wide = k / 4, how = wide ? XW : 0;
    bool sign = !(k & 1), rem = k & 2;
    x_get(x, wide, XAX, i->b);
    x_get(x, wide, XCX, i->c);
    x_rr(x, how, 0x85, XCX, XCX);
    x_trap_if(x, XCC_E, rem ? WTRAP_REM_ZERO : WTRAP_DIV_ZERO);
    u32 done = 0;
    if (sign) {
        x_rr(x, how, 0x83, 7, XCX);
        x_byte(x, 0xFF);
        u32 plain = x_branch(x, XCC_NE);
        if (rem) {
            x_rr(x, 0, 0x31, XDX, XDX);
            done = x_branch(x, XCC_ALWAYS);
        } else {
            x_imm(x, XDX, wide ? 1ull << 63 : 0x80000000u);
            x_rr(x, how, 0x39, XDX, XAX);
            x_trap_if(x, XCC_E, WTRAP_OVERFLOW);
        }
        x_land(x, plain, (u32)x->code.n);
        if (wide)
            x_byte(x, 0x48);
        x_byte(x, 0x99);
    } else {
        x_rr(x, 0, 0x31, XDX, XDX);
    }
    x_rr(x, how, 0xF7, sign ? 7 : 6, XCX);
    if (done)
        x_land(x, done, (u32)x->code.n);
    x_put(x, i->a, rem ? XDX : XAX);
}

/**
 * Counting bits and extending signs.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void bits(X86* x, const WIns* i) {
    u32 op = i->op, wide = op >= WI_I64_CLZ && op <= WI_I64_POPCNT, how = wide ? XW : 0;
    if (op == WI_I32_CLZ || op == WI_I64_CLZ) {
        x_slot(x, how, 0x0FBD, XAX, i->b);
        x_imm(x, XDX, wide ? 127 : 63);
        x_rr(x, 0, 0x0F44, XAX, XDX);
        x_rr(x, 0, 0x83, 6, XAX);
        x_byte(x, wide ? 63 : 31);
    } else if (op == WI_I32_CTZ || op == WI_I64_CTZ) {
        x_slot(x, how, 0x0FBC, XAX, i->b);
        x_imm(x, XDX, wide ? 64 : 32);
        x_rr(x, 0, 0x0F44, XAX, XDX);
    } else if (op == WI_I32_POPCNT || op == WI_I64_POPCNT) {
        x_slot(x, how | XF3, 0x0FB8, XAX, i->b);
    } else if (op == WI_WRAP) {
        x_get(x, 0, XAX, i->b);
    } else {
        static const u32 ext[] = {0x0FBE, 0x0FBF, 0x0FBE, 0x0FBF, 0x63};
        x_slot(x, op >= WI_I64_EXT8 ? XW : 0, ext[op - WI_I32_EXT8], XAX, i->b);
    }
    x_put(x, i->a, XAX);
}

/**
 * Store xmm0 in a slot as the interpreter does: a f32 has zeros above it.
 * @param x (X86*)
 * @param wide (u32)
 * @param slot (u32)
 * @return (void)
 */
static void put_float(X86* x, u32 wide, u32 slot) {
    x_rr(x, X66 | (wide ? XW : 0), 0x0F7E, 0, XAX);
    x_put(x, slot, XAX);
}

/**
 * xmm0 = 0, so that an instruction which keeps a part of it does not wait for its old value.
 * @param x (X86*)
 * @return (void)
 */
static void clear_float(X86* x) { x_rr(x, 0, 0x0F57, 0, 0); }

/**
 * Comparisons of floating-point numbers; those with a NaN are false, but for !=.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void float_compare(X86* x, const WIns* i) {
    u32 k = i->op - WI_F32_EQ, wide = k >= 6, kind = k % 6;
    bool swap = kind == 2 || kind == 4;
    x_slot(x, wide ? XF2 : XF3, 0x0F10, 0, swap ? i->c : i->b);
    x_slot(x, wide ? X66 : 0, 0x0F2E, 0, swap ? i->b : i->c);
    static const u8 cc[] = {XCC_E, XCC_NE, XCC_A, XCC_A, XCC_AE, XCC_AE};
    x_rr(x, 0, 0x0F90 | cc[kind], 0, XAX);
    if (kind < 2) {
        x_rr(x, 0, 0x0F90 | (kind ? XCC_P : XCC_NP), 0, XCX);
        x_rr(x, 0, kind ? 0x08 : 0x20, XCX, XAX);
    }
    x_rr(x, 0, 0x0FB6, XAX, XAX);
    x_put(x, i->a, XAX);
}

/**
 * min and max: a NaN if either is one, and -0 is less than 0.
 * @param x (X86*)
 * @param i (const WIns*)
 * @param wide (u32)
 * @param max (bool)
 * @return (void)
 */
static void min_max(X86* x, const WIns* i, u32 wide, bool max) {
    u32 s = wide ? XF2 : XF3;
    x_slot(x, s, 0x0F10, 0, i->b);
    x_slot(x, s, 0x0F10, 1, i->c);
    x_rr(x, wide ? X66 : 0, 0x0F2E, 0, 1);
    u32 nan    = x_branch(x, XCC_P);
    u32 differ = x_branch(x, XCC_NE);
    x_rr(x, 0, max ? 0x0F54 : 0x0F56, 0, 1);
    u32 equal = x_branch(x, XCC_ALWAYS);
    x_land(x, differ, (u32)x->code.n);
    x_rr(x, s, max ? 0x0F5F : 0x0F5D, 0, 1);
    u32 ordered = x_branch(x, XCC_ALWAYS);
    x_land(x, nan, (u32)x->code.n);
    x_rr(x, s, 0x0F58, 0, 1);
    x_land(x, equal, (u32)x->code.n);
    x_land(x, ordered, (u32)x->code.n);
    put_float(x, wide, i->a);
}

/**
 * The instructions on the sign, which work on the bits.
 * @param x (X86*)
 * @param i (const WIns*)
 * @param kind (u32) 0 abs, 1 neg, 2 copysign
 * @param wide (u32)
 * @return (void)
 */
static void sign_bits(X86* x, const WIns* i, u32 kind, u32 wide) {
    u32 how = wide ? XW : 0, top = wide ? 63 : 31;
    x_get(x, wide, XAX, i->b);
    if (kind < 2) {
        x_rr(x, how, 0x0FBA, kind ? 7 : 6, XAX);
        x_byte(x, top);
    } else {
        x_get(x, wide, XCX, i->c);
        x_rr(x, how, 0xC1, 5, XCX);
        x_byte(x, top);
        x_rr(x, how, 0xC1, 4, XCX);
        x_byte(x, top);
        x_rr(x, how, 0x0FBA, 6, XAX);
        x_byte(x, top);
        x_rr(x, how, 0x09, XCX, XAX);
    }
    x_put(x, i->a, XAX);
}

/**
 * The other instructions on floating-point numbers of one width.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void float_op(X86* x, const WIns* i) {
    u32 wide = i->op >= WI_F64_ABS, s = wide ? XF2 : XF3;
    u32 k = i->op - (wide ? WI_F64_ABS : WI_F32_ABS);
    if (k < 2 || k == 13) {
        sign_bits(x, i, k == 13 ? 2 : k, wide);
    } else if (k < 6) {
        static const u8 mode[] = {10, 9, 11, 8};
        x_slot(x, X66, wide ? 0x0F3A0B : 0x0F3A0A, 0, i->b);
        x_byte(x, mode[k - 2]);
        put_float(x, wide, i->a);
    } else if (k == 6) {
        clear_float(x);
        x_slot(x, s, 0x0F51, 0, i->b);
        put_float(x, wide, i->a);
    } else if (k >= 11) {
        min_max(x, i, wide, k == 12);
    } else {
        static const u32 op[] = {0x0F58, 0x0F5C, 0x0F59, 0x0F5E};
        x_slot(x, s, 0x0F10, 0, i->b);
        x_slot(x, s, op[k - 7], 0, i->c);
        put_float(x, wide, i->a);
    }
}

/**
 * Conversions that C does: they are left to C, as the interpreter has them.
 * @param x (X86*)
 * @param i (const WIns*)
 * @param fn (XConvert)
 * @return (void)
 */
static void by_c(X86* x, const WIns* i, XConvert fn) {
    x_get(x, 1, XDI, i->b);
    x_call_c(x, (const void*)fn);
    x_rr(x, XW, 0x85, XDX, XDX);
    x_trap_if(x, XCC_E, WTRAP_CONVERT);
    x_put(x, i->a, XAX);
}

/**
 * Conversions between integers and floating-point numbers.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void convert(X86* x, const WIns* i) {
    static const XConvert c[] = {trunc_i32_f32_s, trunc_i32_f32_u, trunc_i32_f64_s, trunc_i32_f64_u,
                                 trunc_i64_f32_s, trunc_i64_f32_u, trunc_i64_f64_s, trunc_i64_f64_u,
                                 sat_i32_f32_s,   sat_i32_f32_u,   sat_i32_f64_s,   sat_i32_f64_u,
                                 sat_i64_f32_s,   sat_i64_f32_u,   sat_i64_f64_s,   sat_i64_f64_u};
    u32 op                    = i->op;
    if (op <= WI_I64_SAT_F64_U) {
        by_c(x, i, c[op - WI_I32_TRUNC_F32_S]);
        return;
    }
    if (op == WI_F32_I64_U || op == WI_F64_I64_U) {
        by_c(x, i, op == WI_F32_I64_U ? f32_of_u64 : f64_of_u64);
        return;
    }
    u32 wide = op >= WI_F64_I32_S, s = wide ? XF2 : XF3;
    if (op == WI_F32_F64 || op == WI_F64_F32) {
        clear_float(x);
        x_slot(x, wide ? XF3 : XF2, 0x0F5A, 0, i->b);
    } else {
        bool u32_in = op == WI_F32_I32_U || op == WI_F64_I32_U;
        bool i64_in = op == WI_F32_I64_S || op == WI_F64_I64_S;
        x_get(x, i64_in, XAX, i->b);
        clear_float(x);
        x_rr(x, s | (u32_in || i64_in ? XW : 0), 0x0F2A, 0, XAX);
    }
    put_float(x, wide, i->a);
}

/**
 * Compile an instruction on numbers.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (bool) false: it is none
 */
bool wx_number(X86* x, const WIns* i) {
    u32 op = i->op;
    if (op < WI_I32_ADD) {
        compare(x, i);
    } else if (op < WI_I32_DIV_S) {
        u32 k = (op - WI_I32_ADD) % 22, wide = (op - WI_I32_ADD) / 22;
        if (k < 12)
            arithmetic(x, i, k / 2, wide, k & 1);
        else
            shift(x, i, k / 2 - 6, wide, k & 1);
    } else if (op <= WI_I64_REM_U) {
        divide(x, i);
    } else if (op <= WI_WRAP) {
        bits(x, i);
    } else if (op <= WI_F64_GE) {
        float_compare(x, i);
    } else if (op <= WI_F64_COPYSIGN) {
        float_op(x, i);
    } else if (op <= WI_F64_F32) {
        convert(x, i);
    } else {
        return false;
    }
    return true;
}
#endif
