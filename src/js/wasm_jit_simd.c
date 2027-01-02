#include "jit.h"
#include "wasm_jit.h"

#ifndef JIT_X86

typedef enum {
    V_NONE,
    V_ONE,
    V_TWO,
    V_SWAP,
    V_NOT,
    V_THEN,
    V_NARROW,
    V_LEFT,
    V_RIGHT_S,
    V_RIGHT_U
} VKind;

typedef struct VOp {
    u32 bits, bits2;
    u8 kind;
} VOp;

#define SIZE(n) ((u32)(n) << 22)
#define COMPARE(at, n)                                                                             \
    [(at) + 0] = {0x6E208C00 | SIZE(n), 0, V_TWO}, [(at) + 1] = {0x6E208C00 | SIZE(n), 0, V_NOT},  \
            [(at) + 2] = {0x4E203400 | SIZE(n), 0, V_SWAP},                                        \
            [(at) + 3] = {0x6E203400 | SIZE(n), 0, V_SWAP},                                        \
            [(at) + 4] = {0x4E203400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 5] = {0x6E203400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 6] = {0x4E203C00 | SIZE(n), 0, V_SWAP},                                        \
            [(at) + 7] = {0x6E203C00 | SIZE(n), 0, V_SWAP},                                        \
            [(at) + 8] = {0x4E203C00 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 9] = {0x6E203C00 | SIZE(n), 0, V_TWO}
#define FCOMPARE(at, n)                                                                            \
    [(at) + 0] = {0x4E20E400 | SIZE(n), 0, V_TWO}, [(at) + 1] = {0x4E20E400 | SIZE(n), 0, V_NOT},  \
            [(at) + 2] = {0x6EA0E400 | SIZE(n), 0, V_SWAP},                                        \
            [(at) + 3] = {0x6EA0E400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 4] = {0x6E20E400 | SIZE(n), 0, V_SWAP},                                        \
            [(at) + 5] = {0x6E20E400 | SIZE(n), 0, V_TWO}
#define SHIFTS(at)                                                                                 \
    [(at) + 0] = {0, 0, V_LEFT}, [(at) + 1] = {0, 0, V_RIGHT_S}, [(at) + 2] = {0, 0, V_RIGHT_U}
#define MINMAX(at, n)                                                                              \
    [(at) + 0] = {0x4E206C00 | SIZE(n), 0, V_TWO}, [(at) + 1] = {0x6E206C00 | SIZE(n), 0, V_TWO},  \
            [(at) + 2] = {0x4E206400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 3] = {0x6E206400 | SIZE(n), 0, V_TWO}
#define EXTEND(at, n)                                                                              \
    [(at) + 0]         = {0x0F00A400 | 0x80000u << (n), 0, V_ONE},                                 \
            [(at) + 1] = {0x4F00A400 | 0x80000u << (n), 0, V_ONE},                                 \
            [(at) + 2] = {0x2F00A400 | 0x80000u << (n), 0, V_ONE},                                 \
            [(at) + 3] = {0x6F00A400 | 0x80000u << (n), 0, V_ONE}
#define EXTMUL(at, n)                                                                              \
    [(at) + 0] = {0x0E20C000 | SIZE(n), 0, V_TWO}, [(at) + 1] = {0x4E20C000 | SIZE(n), 0, V_TWO},  \
            [(at) + 2] = {0x2E20C000 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 3] = {0x6E20C000 | SIZE(n), 0, V_TWO}
#define ABS_NEG(at, n)                                                                             \
    [(at) + 0] = {0x4E20B800 | SIZE(n), 0, V_ONE}, [(at) + 1] = {0x6E20B800 | SIZE(n), 0, V_ONE}
#define NARROW(at, n)                                                                              \
    [(at) + 0]         = {0x0E214800 | SIZE(n), 0x4E214800 | SIZE(n), V_NARROW},                   \
            [(at) + 1] = {0x2E212800 | SIZE(n), 0x6E212800 | SIZE(n), V_NARROW}
#define FLOAT_OPS(at, n)                                                                           \
    [(at) + 0] = {0x4EA0F800 | SIZE(n), 0, V_ONE}, [(at) + 1] = {0x6EA0F800 | SIZE(n), 0, V_ONE},  \
            [(at) + 3] = {0x6EA1F800 | SIZE(n), 0, V_ONE},                                         \
            [(at) + 4] = {0x4E20D400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 5] = {0x4EA0D400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 6] = {0x6E20DC00 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 7] = {0x6E20FC00 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 8] = {0x4EA0F400 | SIZE(n), 0, V_TWO},                                         \
            [(at) + 9] = {0x4E20F400 | SIZE(n), 0, V_TWO}

static const VOp g_ops[256] = {
    [14] = {0x4E000000, 0, V_TWO},
    COMPARE(35, 0),
    COMPARE(45, 1),
    COMPARE(55, 2),
    FCOMPARE(65, 0),
    FCOMPARE(71, 1),
    [77] = {0x6E205800, 0, V_ONE},
    [78] = {0x4E201C00, 0, V_TWO},
    [79] = {0x4E601C00, 0, V_TWO},
    [80] = {0x4EA01C00, 0, V_TWO},
    [81] = {0x6E201C00, 0, V_TWO},
    [94] = {0x0E616800, 0, V_ONE},
    [95] = {0x0E617800, 0, V_ONE},
    ABS_NEG(96, 0),
    [98] = {0x4E205800, 0, V_ONE},
    NARROW(101, 0),
    [103] = {0x4EA18800, 0, V_ONE},
    [104] = {0x4E219800, 0, V_ONE},
    [105] = {0x4EA19800, 0, V_ONE},
    [106] = {0x4E218800, 0, V_ONE},
    SHIFTS(107),
    [110] = {0x4E208400, 0, V_TWO},
    [111] = {0x4E200C00, 0, V_TWO},
    [112] = {0x6E200C00, 0, V_TWO},
    [113] = {0x6E208400, 0, V_TWO},
    [114] = {0x4E202C00, 0, V_TWO},
    [115] = {0x6E202C00, 0, V_TWO},
    [116] = {0x4EE18800, 0, V_ONE},
    [117] = {0x4E619800, 0, V_ONE},
    MINMAX(118, 0),
    [122] = {0x4EE19800, 0, V_ONE},
    [123] = {0x6E201400, 0, V_TWO},
    [124] = {0x4E202800, 0, V_ONE},
    [125] = {0x6E202800, 0, V_ONE},
    [126] = {0x4E602800, 0, V_ONE},
    [127] = {0x6E602800, 0, V_ONE},
    ABS_NEG(128, 1),
    [130] = {0x6E60B400, 0, V_TWO},
    NARROW(133, 1),
    EXTEND(135, 0),
    SHIFTS(139),
    [142] = {0x4E608400, 0, V_TWO},
    [143] = {0x4E600C00, 0, V_TWO},
    [144] = {0x6E600C00, 0, V_TWO},
    [145] = {0x6E608400, 0, V_TWO},
    [146] = {0x4E602C00, 0, V_TWO},
    [147] = {0x6E602C00, 0, V_TWO},
    [148] = {0x4E618800, 0, V_ONE},
    [149] = {0x4E609C00, 0, V_TWO},
    MINMAX(150, 1),
    [155] = {0x6E601400, 0, V_TWO},
    EXTMUL(156, 0),
    ABS_NEG(160, 2),
    EXTEND(167, 1),
    SHIFTS(171),
    [174] = {0x4EA08400, 0, V_TWO},
    [177] = {0x6EA08400, 0, V_TWO},
    [181] = {0x4EA09C00, 0, V_TWO},
    MINMAX(182, 2),
    EXTMUL(188, 1),
    ABS_NEG(192, 3),
    EXTEND(199, 2),
    SHIFTS(203),
    [206] = {0x4EE08400, 0, V_TWO},
    [209] = {0x6EE08400, 0, V_TWO},
    [214] = {0x6EE08C00, 0, V_TWO},
    [215] = {0x6EE08C00, 0, V_NOT},
    [216] = {0x4EE03400, 0, V_SWAP},
    [217] = {0x4EE03400, 0, V_TWO},
    [218] = {0x4EE03C00, 0, V_SWAP},
    [219] = {0x4EE03C00, 0, V_TWO},
    EXTMUL(220, 2),
    FLOAT_OPS(224, 0),
    FLOAT_OPS(236, 1),
    [248] = {0x4EA1B800, 0, V_ONE},
    [249] = {0x6EA1B800, 0, V_ONE},
    [250] = {0x4E21D800, 0, V_ONE},
    [251] = {0x6E21D800, 0, V_ONE},
    [252] = {0x4EE1B800, 0x0EA14800, V_THEN},
    [253] = {0x6EE1B800, 0x2EA14800, V_THEN},
    [254] = {0x0F20A400, 0x4E61D800, V_THEN},
    [255] = {0x2F20A400, 0x6E61D800, V_THEN},
};

/**
 * Log2 of the bytes of a lane in splats, extractions, replacements and shifts.
 * @param sub (u32)
 * @return (u32)
 */
static u32 lane_size(u32 sub) {
    static const u8 low[] = {0, 1, 2, 3, 2, 3, 0, 0, 0, 1, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
    return sub < 35 ? low[sub - 15] : (sub - 107) / 32;
}

/**
 * The field that names a lane, or its size alone, in the instructions that move lanes.
 * @param size (u32)
 * @param lane (u32)
 * @return (u32)
 */
static u32 lane_field(u32 size, u32 lane) { return (lane * 2 + 1) << size << 16; }

/**
 * Compile a shift of lanes; by a constant, that is one instruction.
 * @param j (WJit*)
 * @param kind (u32)
 * @param size (u32)
 * @return (void)
 */
static void shift_op(WJit* j, u32 kind, u32 size) {
    Asm* a   = &j->a;
    u32 bits = 8u << size, n = wj_use(j, RC_V, V_T0);
    WWeb* by = wj_next(j);
    u32 d    = wj_def(j, RC_V, V_T0);
    if (by->konst) {
        u32 s = (u32)by->k & (bits - 1);
        if (!s)
            a_movv(a, d, n);
        else if (kind == V_LEFT)
            a_dn(a, 0x4F005400 | (bits + s) << 16, d, n);
        else
            a_dn(a, (kind == V_RIGHT_S ? 0x4F000400u : 0x6F000400u) | (2 * bits - s) << 16, d, n);
    } else {
        a_andi(a, X_T0, wj_use2(j, by, RC_G, X_T0), bits - 1, X_T1);
        if (kind != V_LEFT)
            a_sub(a, 0, X_T0, XZR, X_T0);
        a_dn(a, 0x4E000C00 | lane_field(size, 0), V_T2, X_T0);
        a_dnm(a, (kind == V_RIGHT_S ? 0x4E204400u : 0x6E204400u) | SIZE(size), d, n, V_T2);
    }
    wj_done(j, RC_V, d);
}

/**
 * Compile splats and replacements of a lane.
 * @param j (WJit*)
 * @param sub (u32)
 * @param lane (u32)
 * @return (void)
 */
static void lane_in(WJit* j, u32 sub, u32 lane) {
    Asm* a     = &j->a;
    u32 size   = lane_size(sub);
    bool splat = sub <= 20, real = sub == 19 || sub == 20 || sub == 32 || sub == 34;
    u32 n = splat ? 0 : wj_use(j, RC_V, V_T0);
    u32 r = wj_use(j, real ? RC_F : RC_G, real ? V_T1 : X_T0);
    u32 d = wj_def(j, RC_V, V_T0);
    if (splat) {
        a_dn(a, (real ? 0x4E000400u : 0x4E000C00u) | lane_field(size, 0), d, r);
        wj_done(j, RC_V, d);
        return;
    }
    u32 to = real && d == r ? V_T2 : d;
    a_movv(a, to, n);
    a_dn(a, (real ? 0x6E000400u : 0x4E001C00u) | lane_field(size, lane), to, r);
    a_movv(a, d, to);
    wj_done(j, RC_V, d);
}

/**
 * Compile extractions of a lane.
 * @param j (WJit*)
 * @param sub (u32)
 * @param lane (u32)
 * @return (void)
 */
static void lane_out(WJit* j, u32 sub, u32 lane) {
    u32 size = lane_size(sub), n = wj_use(j, RC_V, V_T0);
    bool real = sub == 31 || sub == 33;
    u32 d     = wj_def(j, real ? RC_F : RC_G, real ? V_T0 : X_T0);
    u32 bits  = real                     ? 0x5E000400
                : sub == 21 || sub == 24 ? 0x0E002C00
                                         : 0x0E003C00 | (u32)(size == 3) << 30;
    a_dn(&j->a, bits | lane_field(size, lane), d, n);
    wj_done(j, real ? RC_F : RC_G, d);
}

/**
 * Compile any_true, all_true and bitmask.
 * @param j (WJit*)
 * @param sub (u32)
 * @return (void)
 */
static void reduce_op(WJit* j, u32 sub) {
    static const u64 weights[3][2] = {{0x8040201008040201, 0x8040201008040201},
                                      {0x0008000400020001, 0x0080004000200010},
                                      {0x0000000200000001, 0x0000000800000004}};
    Asm* a                         = &j->a;
    u32 n = wj_use(j, RC_V, V_T0), d = wj_def(j, RC_G, X_T0), size = (sub - 99) / 32;
    if (sub == 83 || sub == 195) {
        if (sub == 83) {
            a_dnm(a, 0x6EA0A400, V_T2, n, n);
        } else {
            a_dn(a, 0x4EE09800, V_T2, n);
            a_dn(a, 0x5EF1B800, V_T2, V_T2);
        }
        a_dn(a, A_FMOV_DX, X_T0, V_T2);
        a_cmpi(a, 1, X_T0, 0);
        a_cset(a, d, sub == 83 ? CC_NE : CC_EQ);
    } else if (sub % 32 == 3) {
        a_dn(a, 0x6E31A800 | SIZE(size), V_T2, n);
        a_dn(a, A_FMOV_SW, X_T0, V_T2);
        a_cmpi(a, 0, X_T0, 0);
        a_cset(a, d, CC_NE);
    } else if (sub == 196) {
        a_dn(a, 0x4E183C00, X_T0, n);
        a_dn(a, A_FMOV_DX, X_T1, n);
        a_lsri(a, X_T0, X_T0, 63);
        a_lsri(a, X_T1, X_T1, 63);
        a_add_lsl(a, d, X_T1, X_T0, 1);
    } else {
        a_dn(a, 0x4F000400 | (8u << size) << 16, V_T2, n);
        wj_literal(j, RC_V, V_T1, weights[size][0], weights[size][1]);
        a_dnm(a, 0x4E201C00, V_T2, V_T2, V_T1);
        if (!size) {
            a_dnm(a, 0x6E004000, V_T1, V_T2, V_T2);
            a_dnm(a, 0x4E003800, V_T2, V_T2, V_T1);
        }
        a_dn(a, size == 2 ? 0x4EB1B800 : 0x4E71B800, V_T2, V_T2);
        a_dn(a, A_FMOV_SW, d, V_T2);
    }
    wj_done(j, RC_G, d);
}

/**
 * Compile the instructions with three vectors: shuffle and bitselect.
 * @param j (WJit*)
 * @param shuffle (bool)
 * @return (void)
 */
static void three_op(WJit* j, bool shuffle) {
    Asm* a = &j->a;
    u32 n = wj_use(j, RC_V, V_T0), m = wj_use(j, RC_V, V_T1);
    u32 c = wj_use(j, RC_V, V_T2), d = wj_def(j, RC_V, V_T0);
    if (shuffle) {
        a_movv(a, V_T0, n);
        a_movv(a, V_T1, m);
        a_dnm(a, 0x4E002000, d, V_T0, c);
    } else {
        a_movv(a, V_T2, c);
        a_dnm(a, A_BSL, V_T2, n, m);
        a_movv(a, d, V_T2);
    }
    wj_done(j, RC_V, d);
}

/**
 * Compile what takes a few instructions: pmin, pmax, the dot product, and 64-bit products.
 * @param j (WJit*)
 * @param sub (u32)
 * @return (void)
 */
static void few_op(WJit* j, u32 sub) {
    Asm* a = &j->a;
    u32 n = wj_use(j, RC_V, V_T0), m = wj_use(j, RC_V, V_T1), d = wj_def(j, RC_V, V_T0);
    if (sub == 186) {
        a_dnm(a, 0x0E60C000, V_T2, n, m);
        a_dnm(a, 0x4E60C000, V_T1, n, m);
        a_dnm(a, 0x4EA0BC00, d, V_T2, V_T1);
    } else if (sub == 213) {
        for (u32 lane = 0; lane < 2; lane++) {
            a_dn(a, 0x4E003C00 | lane_field(3, lane), X_T0, n);
            a_dn(a, 0x4E003C00 | lane_field(3, lane), X_T1, m);
            a_mul(a, 1, X_T0, X_T0, X_T1);
            a_dn(a, 0x4E001C00 | lane_field(3, lane), V_T2, X_T0);
        }
        a_movv(a, d, V_T2);
    } else {
        bool wide = sub >= 236, max = (sub - (wide ? 236 : 224)) == 11;
        a_dnm(a, 0x6EA0E400 | SIZE(wide), V_T2, max ? m : n, max ? n : m);
        a_dnm(a, A_BSL, V_T2, m, n);
        a_movv(a, d, V_T2);
    }
    wj_done(j, RC_V, d);
}

/**
 * Compile an instruction of the table.
 * @param j (WJit*)
 * @param op (VOp)
 * @return (void)
 */
static void table_op(WJit* j, VOp op) {
    Asm* a = &j->a;
    u32 n = wj_use(j, RC_V, V_T0), m = 0, d;
    if (op.kind != V_ONE && op.kind != V_THEN)
        m = wj_use(j, RC_V, V_T1);
    d = wj_def(j, RC_V, V_T0);
    switch (op.kind) {
    case V_ONE:
        a_dn(a, op.bits, d, n);
        break;
    case V_THEN:
        a_dn(a, op.bits, d, n);
        a_dn(a, op.bits2, d, d);
        break;
    case V_SWAP:
        a_dnm(a, op.bits, d, m, n);
        break;
    case V_NARROW:
        a_dn(a, op.bits, V_T2, n);
        a_dn(a, op.bits2, V_T2, m);
        a_movv(a, d, V_T2);
        break;
    default:
        a_dnm(a, op.bits, d, n, m);
        if (op.kind == V_NOT)
            a_dn(a, 0x6E205800, d, d);
        break;
    }
    wj_done(j, RC_V, d);
}

/**
 * Compile a vector instruction other than loads and stores.
 * @param j (WJit*)
 * @return (void)
 */
void wj_simd(WJit* j) {
    u32 sub = j->i->c, lane = j->i->b;
    VOp op = g_ops[sub];
    if (op.kind >= V_LEFT)
        shift_op(j, op.kind, lane_size(sub));
    else if (op.kind)
        table_op(j, op);
    else if (sub == 13 || sub == 82)
        three_op(j, sub == 13);
    else if (sub <= 20 || (sub <= 34 && strchr("1234", wasm_simd_shape(sub))))
        lane_in(j, sub, lane);
    else if (sub <= 34)
        lane_out(j, sub, lane);
    else if (wasm_simd_shape(sub) == 'q')
        reduce_op(j, sub);
    else
        few_op(j, sub);
}

/**
 * Compile a load or store of one lane, or a load that fills all lanes.
 * @param j (WJit*)
 * @param sub (u32)
 * @param lane (u32)
 * @param offset (u32)
 * @return (void)
 */
static void lane_memory(WJit* j, u32 sub, u32 lane, u32 offset) {
    static const u32 single[] = {0x0D000000, 0x0D004000, 0x0D008000, 0x0D008400};
    Asm* a                    = &j->a;
    u32 at                    = wj_address(j, offset);
    if (sub < 84) {
        u32 d = wj_def(j, RC_V, V_T0);
        a_dn(a, 0x4D40C000 | (sub - 7) << 10, d, at);
        wj_done(j, RC_V, d);
        return;
    }
    u32 size = (sub - 84) % 4, byte = lane << size;

    u32 bits = single[size] | (byte >> 3) << 30 |
               (size == 3 ? 0 : (byte >> 2 & 1) << 12 | (size == 2 ? 0 : (byte & 3) << 10));
    u32 v    = wj_use(j, RC_V, V_T0);
    if (sub >= 88) {
        a_dn(a, bits, v, at);
        return;
    }
    u32 d = wj_def(j, RC_V, V_T1);
    a_movv(a, d, v);
    a_dn(a, bits | 1 << 22, d, at);
    wj_done(j, RC_V, d);
}

/**
 * Compile vector loads and stores.
 * @param j (WJit*)
 * @return (void)
 */
void wj_simd_mem(WJit* j) {
    static const u32 widen[] = {0x0F08A400, 0x2F08A400, 0x0F10A400,
                                0x2F10A400, 0x0F20A400, 0x2F20A400};
    u32 sub = j->i->c, offset = j->i[1].lo;
    if ((sub >= 7 && sub <= 10) || (sub >= 84 && sub <= 91)) {
        lane_memory(j, sub, j->i->b, offset);
        return;
    }
    j->ref++;
    if (sub == 11) {
        u32 v = wj_use(j, RC_V, V_T0), after = j->ref;
        j->ref -= 2;
        wj_access(j, 0x3C800000, v, 4, offset);
        j->ref = after;
        return;
    }
    u32 d = wj_def(j, RC_V, V_T0);
    j->ref--;
    if (!sub)
        wj_access(j, 0x3CC00000, d, 4, offset);
    else if (sub == 92)
        wj_access(j, 0xBC400000, d, 2, offset);
    else
        wj_access(j, 0xFC400000, d, 3, offset);
    if (sub >= 1 && sub <= 6)
        a_dn(&j->a, widen[sub - 1], d, d);
    wj_done(j, RC_V, d);
}
#endif
