#include "wasm_jit.h"
#include <math.h>

typedef enum {
    SH_NONE,
    SH_G_GG,
    SH_G_G,
    SH_G,
    SH_F,
    SH_V,
    SH_F_FF,
    SH_F_F,
    SH_G_FF,
    SH_G_F,
    SH_F_G,
    SH_V_V,
    SH_BC,
    SH_B,
    SH_A_IS_GG,
    SH_A_IS_FG,
    SH_AA,
    SH_READ_A,
    SH_GGG,
    SH_MOV,
    SH_SELECT,
    SH_SELECT2,
    SH_GLOBAL,
    SH_RET1,
    SH_RET,
    SH_CALL,
    SH_TABLE,
    SH_THROW,
    SH_SIMD,
    SH_SIMD_MEM,
    SH_ATOMIC
} OpShape;

#define WORDS(n) ((n) << 5)
#define ALU(from, to) [from... to] = SH_G_GG
#define COLD(op) [op] = SH_TABLE

static const u8 g_shape[WI_COUNT] = {
    ALU(WI_I32_EQ, WI_I64_LE_U_I),
    [WI_BR_I32_EQ... WI_BR_I64_LE_U_I] = SH_BC | WORDS(1),
    ALU(WI_I32_ADD, WI_I64_REM_U),
    [WI_I32_CLZ... WI_WRAP]                  = SH_G_G,
    [WI_F32_EQ... WI_F64_GE]                 = SH_G_FF,
    [WI_F32_ABS... WI_F32_SQRT]              = SH_F_F,
    [WI_F32_ADD... WI_F32_COPYSIGN]          = SH_F_FF,
    [WI_F64_ABS... WI_F64_SQRT]              = SH_F_F,
    [WI_F64_ADD... WI_F64_COPYSIGN]          = SH_F_FF,
    [WI_I32_TRUNC_F32_S... WI_I64_SAT_F64_U] = SH_G_F,
    [WI_F32_I32_S... WI_F32_I64_U]           = SH_F_G,
    [WI_F32_F64]                             = SH_F_F,
    [WI_F64_I32_S... WI_F64_I64_U]           = SH_F_G,
    [WI_F64_F32]                             = SH_F_F,
    [WI_LOAD8_U... WI_I64_LOAD32_S]          = SH_G_G,
    [WI_STORE8... WI_STORE64]                = SH_A_IS_GG,
    [WI_ADDR]                                = SH_G_G | WORDS(1),
    [WI_FLOAD32... WI_FLOAD64]               = SH_F_G,
    [WI_FSTORE32... WI_FSTORE64]             = SH_A_IS_FG,
    [WI_MOV]                                 = SH_MOV,
    [WI_MOV2]                                = SH_V_V,
    [WI_CONST]                               = SH_G | WORDS(1),
    [WI_CONST32]                             = SH_G,
    [WI_FCONST]                              = SH_F | WORDS(1),
    [WI_FCONST32]                            = SH_F,
    [WI_CONST2]                              = SH_V | WORDS(2),
    [WI_SELECT]                              = SH_SELECT | WORDS(1),
    [WI_SELECT2]                             = SH_SELECT2 | WORDS(1),
    [WI_GLOBAL_GET]                          = SH_GLOBAL,
    [WI_GLOBAL_SET]                          = SH_GLOBAL,
    [WI_GLOBAL_GET2]                         = SH_V,
    [WI_GLOBAL_SET2]                         = SH_GLOBAL,
    [WI_BRZ]                                 = SH_B | WORDS(1),
    [WI_BRNZ]                                = SH_B | WORDS(1),
    [WI_BR_TABLE]                            = SH_B,
    [WI_RET1]                                = SH_RET1,
    [WI_RET]                                 = SH_RET,
    [WI_CALL]                                = SH_CALL,
    [WI_CALL_IMPORT]                         = SH_CALL,
    [WI_CALL_INDIRECT]                       = SH_CALL | WORDS(1),
    [WI_TAIL_CALL]                           = SH_CALL,
    [WI_TAIL_INDIRECT]                       = SH_CALL | WORDS(1),
    [WI_MEM_SIZE]                            = SH_G,
    [WI_MEM_GROW]                            = SH_AA,
    [WI_MEM_FILL]                            = SH_GGG | WORDS(1),
    [WI_MEM_COPY]                            = SH_GGG | WORDS(1),
    [WI_MEM_INIT]                            = SH_GGG | WORDS(1),
    [WI_DATA_DROP]                           = SH_NONE | WORDS(1),
    [WI_ELEM_DROP]                           = SH_NONE | WORDS(1),
    [WI_TABLE_SIZE]                          = SH_G,
    [WI_TABLE_INIT]                          = SH_TABLE | WORDS(1),
    [WI_TABLE_COPY]                          = SH_TABLE | WORDS(1),
    COLD(WI_TABLE_GET),
    COLD(WI_TABLE_SET),
    COLD(WI_TABLE_GROW),
    COLD(WI_TABLE_FILL),
    [WI_REF_FUNC]  = SH_TABLE,
    [WI_THROW]     = SH_THROW,
    [WI_THROW_REF] = SH_B,
    [WI_SIMD]      = SH_SIMD,
    [WI_SIMD_MEM]  = SH_SIMD_MEM | WORDS(1),
    [WI_ATOMIC]    = SH_ATOMIC | WORDS(1),
};

/**
 * How many words the instruction takes.
 * @param i (const WIns*)
 * @return (u32)
 */
u32 wflow_len(const WIns* i) {
    return i->op == WI_BR_TABLE ? 2u + i->c : 1u + (g_shape[i->op] >> 5);
}

/**
 * Add an operand to the list.
 * @param f (WFlow*)
 * @param slot (u32)
 * @param cls (RegClass)
 * @param def (bool)
 * @return (void)
 */
static void operand(WFlow* f, u32 slot, RegClass cls, bool def) {
    vec_push(&f->ops, ((WRef){.slot = (u16)slot, .cls = (u8)cls, .def = def}));
}

/**
 * Add an operand that has to be in memory.
 * @param f (WFlow*)
 * @param slot (u32)
 * @param type (u8)
 * @param def (bool)
 * @return (void)
 */
static void in_memory(WFlow* f, u32 slot, u8 type, bool def) {
    RegClass c = type == WT_V128 ? RC_V : wasm_is_float(type) ? RC_F : RC_G;
    vec_push(&f->ops, ((WRef){.slot = (u16)slot, .cls = (u8)c, .mem = true, .def = def}));
}

/**
 * The signature of the function that the instruction calls.
 * @param f (const WFlow*)
 * @param i (const WIns*)
 * @return (const WSig*)
 */
const WSig* wflow_callee(const WFlow* f, const WIns* i) {
    const WModule* m = f->m;
    if (i->op == WI_CALL)
        return m->funcs[m->ifuncs + (u32)i->d];
    if (i->op == WI_CALL_IMPORT || i->op == WI_TAIL_CALL)
        return m->funcs[i->d];
    return &m->types[i[1].hi];
}

/**
 * Operands of calls: the arguments, the index, the results.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @return (void)
 */
static void call_ops(WFlow* f, const WIns* i) {
    const WSig* s = wflow_callee(f, i);
    bool tail     = i->op == WI_TAIL_CALL || i->op == WI_TAIL_INDIRECT;
    WArgs at      = {0};
    for (u32 k = 0; k < s->np; k++) {
        WPlace p = warg_next(&at, s->params[k]);
        if (p.reg == NOREG || tail)
            in_memory(f, i->a + p.slot, s->params[k], false);
        else
            operand(f, i->a + p.slot, (RegClass)p.cls, false);
    }
    if (i->op == WI_CALL_INDIRECT || i->op == WI_TAIL_INDIRECT)
        operand(f, i->c, RC_G, false);
    if (tail)
        return;
    for (u32 k = 0, slot = i->a; k < s->nr; slot += wasm_width(s->results[k]), k++) {
        if (s->nr > 1)
            in_memory(f, slot, s->results[k], true);
        else
            operand(f, slot,
                    s->results[0] == WT_V128       ? RC_V
                    : wasm_is_float(s->results[0]) ? RC_F
                                                   : RC_G,
                    true);
    }
}

/**
 * Operands of the table instructions and ref.func, which work on slots in memory.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @return (void)
 */
static void table_ops(WFlow* f, const WIns* i) {
    u32 n = i->op == WI_REF_FUNC ? 0 : i->op == WI_TABLE_GET ? 1 : i->op == WI_TABLE_SET ? 2 : 3;
    if (i->op == WI_TABLE_GROW)
        n = 2;
    for (u32 k = 0; k < n; k++)
        in_memory(f, i->a + k, WT_I64, false);
    if (i->op == WI_REF_FUNC || i->op == WI_TABLE_GET || i->op == WI_TABLE_GROW)
        in_memory(f, i->a, WT_I64, true);
}

/**
 * Operands of the vector instructions.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @return (void)
 */
static void simd_ops(WFlow* f, const WIns* i) {
    static const char kinds[] = "ilfdILFD1234";
    char k                    = wasm_simd_shape(i->c);
    const char* at            = strchr(kinds, k);
    u32 number                = at ? (u32)(at - kinds) : 0;
    RegClass scalar           = number % 4 < 2 ? RC_G : RC_F;
    if (at && number < 4) {
        operand(f, i->a, scalar, false);
        operand(f, i->a, RC_V, true);
        return;
    }
    operand(f, i->a, RC_V, false);
    if (k == 'b' || k == 't' || k == 'x')
        operand(f, i->a + 2u, RC_V, false);
    if (k == 't' || k == 'x')
        operand(f, i->a + 4u, RC_V, false);
    if (k == 's')
        operand(f, i->a + 2u, RC_G, false);
    if (at && number >= 8)
        operand(f, i->a + 2u, scalar, false);
    operand(f, i->a, k == 'q' ? RC_G : at && number < 8 ? scalar : RC_V, true);
}

/**
 * Operands of vector loads and stores: the address, then the vector.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @return (void)
 */
static void simd_mem_ops(WFlow* f, const WIns* i) {
    bool store = i->c == 11 || (i->c >= 88 && i->c <= 91);
    operand(f, i->a, RC_G, false);
    if (store || (i->c >= 84 && i->c <= 87))
        operand(f, i->a + 1u, RC_V, false);
    if (!store)
        operand(f, i->a, RC_V, true);
}

/**
 * Operands of the atomic instructions; those that wait or notify are a C function's.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @return (void)
 */
static void atomic_ops(WFlow* f, const WIns* i) {
    WAtomic at = wasm_atomic_info(i->c);
    if (at.kind == WA_FENCE)
        return;
    bool far = at.kind == WA_WAIT || at.kind == WA_NOTIFY;
    u32 n    = at.kind == WA_LOAD ? 1 : at.kind == WA_CMPXCHG || at.kind == WA_WAIT ? 3 : 2;
    for (u32 k = 0; k < n; k++)
        if (far)
            in_memory(f, i->a + k, WT_I64, false);
        else
            operand(f, i->a + k, RC_G, false);
    if (far)
        in_memory(f, i->a, WT_I64, true);
    else if (at.kind != WA_STORE)
        operand(f, i->a, RC_G, true);
}

/**
 * Operands of the instructions whose types are written elsewhere.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @param shape (u32)
 * @return (void)
 */
static void typed_ops(WFlow* f, const WIns* i, u32 shape) {
    switch (shape) {
    case SH_GLOBAL: {
        u8 t       = f->m->globals[i->d].t.type;
        RegClass c = t == WT_V128 ? RC_V : wasm_is_float(t) ? RC_F : RC_G;
        operand(f, i->a, c, i->op == WI_GLOBAL_GET);
        return;
    }
    case SH_RET1:
        operand(f, i->b, wasm_is_float(f->sig->results[0]) ? RC_F : RC_G, false);
        return;
    case SH_RET:
        for (u32 k = 0, slot = i->b; k < f->sig->nr; slot += wasm_width(f->sig->results[k]), k++)
            if (f->sig->nr == 1)
                operand(f, slot, RC_V, false);
            else
                in_memory(f, slot, f->sig->results[k], false);
        return;
    case SH_THROW: {
        const WSig* s = f->m->tags[i->d];
        for (u32 k = 0, slot = i->a; k < s->np; slot += wasm_width(s->params[k]), k++)
            in_memory(f, slot, s->params[k], false);
        return;
    }
    case SH_CALL:
        call_ops(f, i);
        return;
    case SH_TABLE:
        table_ops(f, i);
        return;
    case SH_SIMD:
        simd_ops(f, i);
        return;
    case SH_ATOMIC:
        atomic_ops(f, i);
        return;
    default:
        simd_mem_ops(f, i);
        return;
    }
}

/**
 * Fill f->ops with the operands of the instruction, those that are read first.
 * @param f (WFlow*)
 * @param i (const WIns*)
 * @return (void)
 */
void wflow_ops(WFlow* f, const WIns* i) {
    static const char* const plain[] = {
        [SH_NONE] = "",     [SH_G_GG] = "bc>a", [SH_G_G] = "b>a",    [SH_G] = ">a",
        [SH_F] = ">A",      [SH_V] = ">u",      [SH_F_FF] = "BC>A",  [SH_F_F] = "B>A",
        [SH_G_FF] = "BC>a", [SH_G_F] = "B>a",   [SH_F_G] = "b>A",    [SH_V_V] = "v>u",
        [SH_BC] = "bc",     [SH_B] = "b",       [SH_A_IS_GG] = "ab", [SH_A_IS_FG] = "Ab",
        [SH_AA] = "a>a",    [SH_READ_A] = "a",  [SH_GGG] = "axy",
    };
    u32 shape = g_shape[i->op] & 31;
    f->ops.n  = 0;
    if (shape == SH_MOV)
        shape = i->c ? SH_F_F : SH_G_G;
    if (shape == SH_SELECT || shape == SH_SELECT2) {
        RegClass c = shape == SH_SELECT2 ? RC_V : i[1].hi ? RC_F : RC_G;
        operand(f, i[1].lo, RC_G, false);
        operand(f, i->b, c, false);
        operand(f, i->c, c, false);
        operand(f, i->a, c, true);
        return;
    }
    if (shape > SH_MOV) {
        typed_ops(f, i, shape);
        return;
    }
    bool def = false,
         imm = (shape == SH_G_GG || shape == SH_BC) && i->op <= WI_I64_ROTR_I && i->op & 1;
    for (const char* p = plain[shape]; *p; p++) {
        const u32 slots[] = {i->a, i->b, i->c};
        if (*p == '>')
            def = true;
        else if (*p == 'u' || *p == 'v')
            operand(f, slots[*p - 'u'], RC_V, def);
        else if (*p == 'x' || *p == 'y')
            operand(f, i->a + 1u + (u32)(*p - 'x'), RC_G, def);
        else if (*p != 'c' || !imm)
            operand(f, slots[(*p | 32) - 'a'], *p & 32 ? RC_G : RC_F, def);
    }
}

/**
 * Whether the instruction calls something, which loses the registers that C may change.
 * @param i (const WIns*)
 * @return (bool)
 */
bool wflow_is_call(const WIns* i) {
    if (i->op >= WI_CALL && i->op <= WI_CALL_INDIRECT)
        return true;
    if (i->op == WI_ATOMIC) {
        u8 kind = wasm_atomic_info(i->c).kind;
        return kind == WA_WAIT || kind == WA_NOTIFY;
    }
    return (i->op >= WI_MEM_GROW && i->op <= WI_THROW_REF && i->op != WI_TABLE_SIZE);
}

enum { LEAD = 1, LEAD_LOOP = 2, LEAD_HANDLER = 4 };

/**
 * The first and last word with a distance of a branch; false when it is none.
 * @param i (const WIns*)
 * @param n (u32*)
 * @return (const WIns*) NULL when it does not branch
 */
static const WIns* targets(const WIns* i, u32* n) {
    *n = 1;
    if (i->op == WI_BR)
        return i;
    if (i->op == WI_BR_TABLE) {
        *n = i->c + 1u;
        return i + 1;
    }
    bool cond =
        i->op == WI_BRZ || i->op == WI_BRNZ || (i->op >= WI_BR_I32_EQ && i->op <= WI_BR_I64_LE_U_I);
    return cond ? i + 1 : NULL;
}

/**
 * Whether what follows the instruction is not reached from it.
 * @param op (u16)
 * @return (bool)
 */
static bool ends(u16 op) {
    return op == WI_BR || op == WI_BR_TABLE || (op >= WI_RET0 && op <= WI_RET) ||
           op == WI_TAIL_CALL || op == WI_TAIL_INDIRECT || op == WI_UNREACHABLE || op == WI_THROW ||
           op == WI_THROW_REF;
}

/**
 * Find the blocks, and how often each is likely to run.
 * @param f (WFlow*)
 * @return (void)
 */
static void find_blocks(WFlow* f) {
    const WCode* c = f->c;
    u32 n          = c->nins;
    vec_reserve(&f->lead, n + 1);
    memset(f->lead.p, 0, n + 1);
    vec_reserve(&f->open, n + 1);
    memset(f->open.p, 0, (n + 1) * sizeof(u32));
    f->lead.p[0] = LEAD;
    for (u32 pc = 0; pc < n; pc += wflow_len(&c->ins[pc])) {
        const WIns* i = &c->ins[pc];
        u32 nto;
        const WIns* to = targets(i, &nto);
        for (u32 k = 0; to && k < nto; k++) {
            u32 at = (u32)(to + k - c->ins) + (u32)to[k].d;
            f->lead.p[at] |= LEAD;
            if (at <= pc) {
                f->lead.p[at] |= LEAD_LOOP;
                f->open.p[at] = MAX(f->open.p[at], pc);
            }
        }
        if (to || ends(i->op))
            f->lead.p[pc + wflow_len(i)] |= LEAD;
    }
    for (u32 k = 0; k < c->nhandlers; k++) {
        const WHandler* h = &c->handlers[k];
        if (h->tag == WCATCH_DELEGATE)
            continue;
        f->lead.p[h->target] |= LEAD | LEAD_HANDLER;
        if (h->target <= h->start) {
            f->lead.p[h->target] |= LEAD_LOOP;
            f->open.p[h->target] = MAX(f->open.p[h->target], h->end);
        }
    }
    f->blocks.n = f->order.n = 0;
    for (u32 pc = 0; pc < n; pc += wflow_len(&c->ins[pc])) {
        if (!f->lead.p[pc])
            continue;
        while (f->order.n && vec_last(&f->order) < pc)
            f->order.n--;
        bool loops = f->lead.p[pc] & LEAD_LOOP;
        if (loops)
            vec_push(&f->order, f->open.p[pc]);
        if (f->blocks.n)
            vec_last(&f->blocks).end = pc;
        WBlk b = {.start = pc, .weight = (f32)(1u << 3 * MIN(f->order.n, 6)), .loops = loops};
        vec_push(&f->blocks, b);
    }
    vec_last(&f->blocks).end = n;
}

/**
 * Number of the block that starts at pc.
 * @param f (const WFlow*)
 * @param pc (u32)
 * @return (u32)
 */
static u32 block_at(const WFlow* f, u32 pc) {
    u32 lo = 0, hi = (u32)f->blocks.n;
    while (lo + 1 < hi) {
        u32 mid = (lo + hi) / 2;
        if (f->blocks.p[mid].start <= pc)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

#define MAX_EFFORT ((u64)1 << 28)
#define MAX_RANGES ((size_t)1 << 22)
#define MAX_OPERANDS ((size_t)1 << 22)

enum { FORM_ONE = 1, FORM_LOW = 2, FORM_HIGH = 4, FORM_HOME = 8 };

enum { SET_READ, SET_WRITTEN, SET_IN, SET_OUT, SETS };

/**
 * One of the sets of a block.
 * @param f (const WFlow*)
 * @param block (u32)
 * @param which (u32)
 * @return (u64*)
 */
static u64* set_of(const WFlow* f, u32 block, u32 which) {
    return f->sets.p + ((size_t)block * SETS + which) * f->words;
}

/**
 * Whether the slot is in a set; slots that never cross a block are in none.
 * @param f (const WFlow*)
 * @param set (const u64*)
 * @param slot (u32)
 * @return (bool)
 */
static bool has(const WFlow* f, const u64* set, u32 slot) {
    u32 bit = f->dense.p[slot];
    return bit != WEB_NONE && set[bit / 64] >> bit % 64 & 1;
}

/**
 * Note that a value of the slot comes from another block, and how it is used.
 * @param f (WFlow*)
 * @param slot (u32)
 * @param form (u8)
 * @return (void)
 */
static void crosses(WFlow* f, u32 slot, u8 form) {
    if (f->dense.p[slot] == WEB_NONE) {
        f->dense.p[slot] = (u32)f->slots.n;
        vec_push(&f->slots, slot);
        vec_push(&f->form, 0);
    }
    f->form.p[f->dense.p[slot]] |= form;
}

/**
 * Give the slots that are read before they are written in some block a bit each.
 * @param f (WFlow*)
 * @return (bool) false: there are too many operands
 */
static bool find_crossing(WFlow* f) {
    const WCode* c  = f->c;
    size_t operands = 0;
    f->slots.n = f->form.n = 0;
    vec_reserve(&f->dense, c->nslots + 2u);
    memset(f->dense.p, 0xFF, (c->nslots + 2u) * sizeof(u32));
    vec_reserve(&f->cur, c->nslots + 2u);
    memset(f->cur.p, 0, (c->nslots + 2u) * sizeof(WCur));
    for (u32 b = 0; b < f->blocks.n; b++)
        for (u32 pc = f->blocks.p[b].start; pc < f->blocks.p[b].end; pc += wflow_len(&c->ins[pc])) {
            wflow_ops(f, &c->ins[pc]);
            if ((operands += f->ops.n) > MAX_OPERANDS)
                return false;
            for (size_t k = 0; k < f->ops.n; k++) {
                WRef r    = f->ops.p[k];
                bool wide = r.cls == RC_V;
                for (u32 h = 0; h <= wide; h++) {
                    WCur* at = &f->cur.p[r.slot + h];
                    if (r.def)
                        at->stamp = b + 1;
                    else if (at->stamp != b + 1)
                        crosses(f, r.slot + h, !wide ? FORM_ONE : h ? FORM_HIGH : FORM_LOW);
                }
            }
        }
    return true;
}

/**
 * Fill the sets of what each block reads first and writes.
 * @param f (WFlow*)
 * @return (void)
 */
static void read_blocks(WFlow* f) {
    const WCode* c = f->c;
    for (u32 b = 0; b < f->blocks.n; b++) {
        u64 *rd = set_of(f, b, SET_READ), *wr = set_of(f, b, SET_WRITTEN);
        for (u32 pc = f->blocks.p[b].start; pc < f->blocks.p[b].end; pc += wflow_len(&c->ins[pc])) {
            wflow_ops(f, &c->ins[pc]);
            for (size_t k = 0; k < f->ops.n; k++) {
                WRef r = f->ops.p[k];
                for (u32 h = 0; h <= (r.cls == RC_V); h++) {
                    u32 bit = f->dense.p[r.slot + h];
                    if (bit == WEB_NONE)
                        continue;
                    u64 one = 1ull << bit % 64;
                    if (r.def)
                        wr[bit / 64] |= one;
                    else if (!(wr[bit / 64] & one))
                        rd[bit / 64] |= one;
                }
            }
        }
    }
}

/**
 * Add what is alive at the start of block `to` to the end of block b.
 * @param f (WFlow*)
 * @param b (u32)
 * @param to (u32)
 * @return (void)
 */
static void flows(WFlow* f, u32 b, u32 to) {
    u64* out      = set_of(f, b, SET_OUT);
    const u64* in = set_of(f, to, SET_IN);
    for (u32 w = 0; w < f->words; w++)
        out[w] |= in[w];
}

/**
 * Bring a block up to date with those that follow it; whether that changed what it needs.
 * @param f (WFlow*)
 * @param b (u32)
 * @return (bool)
 */
static bool update_block(WFlow* f, u32 b) {
    const WCode* c = f->c;
    u32 pc         = f->blocks.p[b].start, last;
    do {
        last = pc;
        pc += wflow_len(&c->ins[pc]);
    } while (pc < f->blocks.p[b].end);
    u32 n;
    const WIns* to = targets(&c->ins[last], &n);
    for (u32 k = 0; to && k < n; k++)
        flows(f, b, block_at(f, (u32)(to + k - c->ins) + (u32)to[k].d));
    if (!ends(c->ins[last].op) && b + 1 < f->blocks.n)
        flows(f, b, b + 1);
    u64 *in = set_of(f, b, SET_IN), *out = set_of(f, b, SET_OUT);
    const u64 *rd = set_of(f, b, SET_READ), *wr = set_of(f, b, SET_WRITTEN);
    bool changed = false;
    f->effort += c->nhandlers + f->words * (n + 2);
    for (u32 k = 0; k < c->nhandlers; k++) {
        const WHandler* h = &c->handlers[k];
        if (h->tag == WCATCH_DELEGATE || h->end <= f->blocks.p[b].start ||
            h->start >= f->blocks.p[b].end)
            continue;
        const u64* need = set_of(f, block_at(f, h->target), SET_IN);
        f->effort += f->words;
        for (u32 w = 0; w < f->words; w++) {
            changed |= need[w] & ~in[w];
            in[w] |= need[w];
            out[w] |= need[w];
        }
    }
    for (u32 w = 0; w < f->words; w++) {
        u64 now = rd[w] | (out[w] & ~wr[w]) | in[w];
        changed |= now != in[w];
        in[w] = now;
    }
    return changed;
}

/**
 * Keep in memory what handlers read, and slots that are half of a vector here and something else
 * there.
 * @param f (WFlow*)
 * @return (void)
 */
static void find_homes(WFlow* f) {
    const WCode* c = f->c;
    for (u32 k = 0; k < c->nhandlers; k++) {
        if (c->handlers[k].tag == WCATCH_DELEGATE)
            continue;
        const u64* in = set_of(f, block_at(f, c->handlers[k].target), SET_IN);
        for (u32 bit = 0; bit < f->slots.n; bit++)
            if (in[bit / 64] >> bit % 64 & 1)
                f->form.p[bit] |= FORM_HOME;
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (u32 bit = 0; bit < f->slots.n; bit++) {
            u8* form = &f->form.p[bit];
            if (*form & FORM_LOW) {
                u8* high = &f->form.p[f->dense.p[f->slots.p[bit] + 1]];
                bool bad = *form != FORM_LOW || *high != FORM_HIGH;
                if (bad && !(*form & *high & FORM_HOME)) {
                    *form |= FORM_HOME;
                    *high |= FORM_HOME;
                    changed = true;
                }
            }
        }
    }
}

/**
 * Add a web.
 * @param f (WFlow*)
 * @param slot (u32)
 * @param cls (RegClass)
 * @return (u32)
 */
static u32 web_new(WFlow* f, u32 slot, RegClass cls) {
    WWeb w = {.slot  = (u16)slot,
              .cls   = (u8)cls,
              .alias = WEB_NONE,
              .range = WEB_NONE,
              .hint  = WEB_NONE,
              .hreg  = NOREG};
    vec_push(&f->webs, w);
    return (u32)f->webs.n - 1;
}

/**
 * The web whose place w has.
 * @param f (const WFlow*)
 * @param w (u32)
 * @return (u32)
 */
static u32 root_of(const WFlow* f, u32 w) {
    while (f->webs.p[w].alias != WEB_NONE)
        w = f->webs.p[w].alias;
    return w;
}

/**
 * The web of a slot between blocks.
 * @param f (WFlow*)
 * @param slot (u32)
 * @param cls (RegClass)
 * @return (u32)
 */
static u32 global_web(WFlow* f, u32 slot, RegClass cls) {
    u32 bit = f->dense.p[slot];
    if (f->web_of.p[bit] == WEB_NONE) {
        u32 w               = web_new(f, slot, cls);
        f->web_of.p[bit]    = w;
        f->webs.p[w].global = true;
        f->webs.p[w].home   = f->form.p[bit] & FORM_HOME;
        if (cls == RC_V && f->dense.p[slot + 1] != WEB_NONE)
            f->webs.p[w].home |= f->form.p[f->dense.p[slot + 1]] & FORM_HOME;
    }
    return f->web_of.p[bit];
}

/**
 * Add the instructions from `from` to `to` to the life of a global web.
 * @param f (WFlow*)
 * @param w (u32)
 * @param from (u32)
 * @param to (u32)
 * @return (void)
 */
static void add_range(WFlow* f, u32 w, u32 from, u32 to) {
    WWeb* web = &f->webs.p[w];
    if (web->range != WEB_NONE && f->ranges.p[web->to].to + 1 >= from) {
        WRange* last = &f->ranges.p[web->to];
        last->to     = MAX(last->to, to);
        return;
    }
    vec_push(&f->ranges, ((WRange){from, to, WEB_NONE}));
    u32 n = (u32)f->ranges.n - 1;
    if (web->range == WEB_NONE)
        web->range = n;
    else
        f->ranges.p[web->to].next = n;
    web->to = n;
}

typedef struct WRead {
    WFlow* f;
    u32 b, pc;
    f32 weight;
    const u64 *in, *out;
} WRead;

/**
 * Let a web live up to the current instruction.
 * @param r (WRead*)
 * @param w (u32)
 * @return (void)
 */
static void extend(WRead* r, u32 w) {
    WWeb* web = &r->f->webs.p[w];
    if (web->global)
        add_range(r->f, w, r->f->open.p[r->f->dense.p[web->slot]], r->pc);
    else
        web->to = MAX(web->to, r->pc);
}

/**
 * The slots of a web that is copied have not changed since its copy was made.
 * @param f (const WFlow*)
 * @param root (const WWeb*)
 * @param version (u32)
 * @return (bool)
 */
static bool unchanged(const WFlow* f, const WWeb* root, u32 version) {
    return f->cur.p[root->slot].version +
               (root->cls == RC_V ? f->cur.p[root->slot + 1].version : 0) ==
           version;
}

/**
 * An operand is read.
 * @param r (WRead*)
 * @param o (WRef)
 * @return (void)
 */
static void read_operand(WRead* r, WRef o) {
    WFlow* f  = r->f;
    WCur* cur = &f->cur.p[o.slot];
    u32 w     = cur->stamp == r->b + 1 ? cur->web : global_web(f, o.slot, (RegClass)o.cls);
    WWeb* web = &f->webs.p[w];
    if (web->alias != WEB_NONE) {
        u32 root = root_of(f, w);
        if (unchanged(f, &f->webs.p[root], web->hint))
            extend(r, root);
        else
            web->alias = web->hint = WEB_NONE;
    }
    web->weight += r->weight;
    web->uses++;
    extend(r, w);
    vec_push(&f->refs, w);
}

/**
 * Note a constant that a web has for its whole life.
 * @param web (WWeb*)
 * @param i (const WIns*)
 * @return (void)
 */
static void note_constant(WWeb* web, const WIns* i) {
    switch (i->op) {
    case WI_CONST:
    case WI_FCONST:
        web->k = i[1].u;
        break;
    case WI_CONST2:
        web->k  = i[1].u;
        web->k2 = i[2].u;
        break;
    case WI_CONST32:
    case WI_FCONST32:
        web->k = i->hi;
        break;
    default:
        return;
    }
    web->konst = true;
}

/**
 * Let the web that a copy makes share the place of the one it is made from, as long as that keeps
 * its value.
 * @param f (WFlow*)
 * @param w (u32)
 * @param i (const WIns*)
 * @return (void)
 */
static void note_copy(WFlow* f, u32 w, const WIns* i) {
    if (i->op != WI_MOV && i->op != WI_MOV2)
        return;
    u32 from = vec_last(&f->refs), root = root_of(f, from);
    WWeb *web = &f->webs.p[w], *src = &f->webs.p[root];
    if (!web->global && src->slot < web->slot && src->cls == web->cls && !src->konst) {
        web->alias = root;
        web->hint =
            f->cur.p[src->slot].version + (src->cls == RC_V ? f->cur.p[src->slot + 1].version : 0);
        return;
    }
    web->hint = root;
    if (!src->global && src->hint == WEB_NONE)
        src->hint = w;
}

/**
 * An operand is written.
 * @param r (WRead*)
 * @param o (WRef)
 * @return (void)
 */
static void write_operand(WRead* r, WRef o) {
    WFlow* f      = r->f;
    WCur* cur     = &f->cur.p[o.slot];
    bool wide     = o.cls == RC_V;
    bool home     = f->dense.p[o.slot] != WEB_NONE && f->form.p[f->dense.p[o.slot]] & FORM_HOME;
    bool last     = cur->last_def == r->pc && cur->def_stamp == r->b + 1;
    bool crossed  = has(f, r->out, o.slot);
    const WIns* i = &f->c->ins[r->pc];
    u32 w;
    if (home || (last && crossed)) {
        w                             = global_web(f, o.slot, (RegClass)o.cls);
        f->open.p[f->dense.p[o.slot]] = r->pc + 1;
        add_range(f, w, r->pc + 1, r->pc + 1);
    } else {
        w                 = web_new(f, o.slot, (RegClass)o.cls);
        f->webs.p[w].from = f->webs.p[w].to = r->pc + 1;
        note_constant(&f->webs.p[w], i);
    }
    f->webs.p[w].weight += r->weight;
    note_copy(f, w, i);
    for (u32 h = 0; h <= wide; h++) {
        cur[h].stamp = r->b + 1;
        cur[h].web   = w;
        cur[h].version++;
    }
    vec_push(&f->refs, w);
}

/**
 * Find the last instruction of a block that writes each slot.
 * @param f (WFlow*)
 * @param b (u32)
 * @return (void)
 */
static void find_last_writes(WFlow* f, u32 b) {
    for (u32 pc = f->blocks.p[b].start; pc < f->blocks.p[b].end; pc += wflow_len(&f->c->ins[pc])) {
        wflow_ops(f, &f->c->ins[pc]);
        for (size_t k = 0; k < f->ops.n; k++)
            if (f->ops.p[k].def)
                for (u32 h = 0; h <= (f->ops.p[k].cls == RC_V); h++) {
                    WCur* cur      = &f->cur.p[f->ops.p[k].slot + h];
                    cur->last_def  = pc;
                    cur->def_stamp = b + 1;
                }
    }
}

/**
 * Prefer the registers in which a call or a return wants its values.
 * @param r (WRead*)
 * @return (void)
 */
static void hint_registers(WRead* r) {
    WFlow* f      = r->f;
    const WIns* i = &f->c->ins[r->pc];
    size_t first  = f->refs.n - f->ops.n;
    if (i->op == WI_RET1 || i->op == WI_RET) {
        if (f->sig->nr == 1)
            f->webs.p[root_of(f, f->refs.p[first])].hreg = 0;
        return;
    }
    if (!(i->op >= WI_CALL && i->op <= WI_CALL_INDIRECT))
        return;
    u32 g = 0, v = 0;
    for (size_t k = 0; k < f->ops.n; k++) {
        const WRef* o = &f->ops.p[k];
        bool index    = i->op == WI_CALL_INDIRECT && o->slot == i->c && !o->def &&
                        (k + 1 == f->ops.n || f->ops.p[k + 1].def);
        if (o->mem || index)
            continue;
        u32 reg   = o->def ? 0 : o->cls == RC_G ? g++ : v++;
        WWeb* web = &f->webs.p[root_of(f, f->refs.p[first + k])];
        if (web->hreg == NOREG)
            web->hreg = (u8)reg;
    }
}

/**
 * Find the webs of a block.
 * @param f (WFlow*)
 * @param b (u32)
 * @return (void)
 */
static void read_webs(WFlow* f, u32 b) {
    WBlk* at = &f->blocks.p[b];
    WRead r  = {f, b, at->start, at->weight, set_of(f, b, SET_IN), set_of(f, b, SET_OUT)};
    for (u32 bit = 0; bit < f->slots.n; bit++)
        f->open.p[bit] = at->start;
    find_last_writes(f, b);
    u32 last = at->start;
    for (; r.pc < at->end; r.pc += wflow_len(&f->c->ins[r.pc])) {
        last = r.pc;
        wflow_ops(f, &f->c->ins[r.pc]);
        for (size_t k = 0; k < f->ops.n; k++)
            if (f->ops.p[k].def)
                write_operand(&r, f->ops.p[k]);
            else
                read_operand(&r, f->ops.p[k]);
        hint_registers(&r);
        if (wflow_is_call(&f->c->ins[r.pc]))
            vec_push(&f->calls, ((WCallAt){r.pc, at->weight}));
    }
    for (u32 bit = 0; bit < f->slots.n; bit++) {
        if (!(r.out[bit / 64] >> bit % 64 & 1) || f->form.p[bit] & FORM_HIGH)
            continue;
        RegClass c = f->form.p[bit] & FORM_LOW ? RC_V : RC_G;
        u32 w      = global_web(f, f->slots.p[bit], c);
        add_range(f, w, f->open.p[bit], MAX(last + 1, f->open.p[bit]));
    }
}

#define KEPT_G 0x1F800000u
#define SPARE_G 0x00003FFFu
#define KEPT_F 0x0000FF00u
#define SPARE_F 0x1FFF00FFu

/**
 * Sum of the weights of the calls between two instructions.
 * @param f (const WFlow*)
 * @param from (u32)
 * @param to (u32) this one is left out
 * @return (f32)
 */
static f32 calls_between(const WFlow* f, u32 from, u32 to) {
    f64 at[2];
    const u32 pcs[] = {from, to};
    for (int k = 0; k < 2; k++) {
        size_t lo = 0, hi = f->calls.n;
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (f->calls.p[mid].at < pcs[k])
                lo = mid + 1;
            else
                hi = mid;
        }
        at[k] = f->calls.p[lo].sum;
    }
    return (f32)(at[1] - at[0]);
}

/**
 * Look at, or take, the bits from `from` to `to` of a register.
 * @param f (WFlow*)
 * @param reg (u32) 32 and up: v0 to v31
 * @param from (u32)
 * @param to (u32)
 * @param take (bool)
 * @return (bool) whether they are free
 */
static bool span(WFlow* f, u32 reg, u32 from, u32 to, bool take) {
    u64* bits = f->taken.p + (size_t)reg * f->taken_words;
    for (u32 w = from / 64; w <= to / 64; w++, f->effort++) {
        u64 mask = ~0ull;
        if (w == from / 64)
            mask &= ~0ull << from % 64;
        if (w == to / 64)
            mask &= ~0ull >> (63 - to % 64);
        if (take)
            bits[w] |= mask;
        else if (bits[w] & mask)
            return false;
    }
    return true;
}

/**
 * The same for the whole life of a web.
 * @param f (WFlow*)
 * @param w (const WWeb*)
 * @param reg (u32)
 * @param take (bool)
 * @return (bool)
 */
static bool fits(WFlow* f, const WWeb* w, u32 reg, bool take) {
    if (w->range == WEB_NONE)
        return span(f, reg, w->from, w->to, take);
    for (u32 r = w->range; r != WEB_NONE; r = f->ranges.p[r].next)
        if (!span(f, reg, f->ranges.p[r].from, f->ranges.p[r].to, take))
            return false;
    return true;
}

/**
 * Look for a register of a set that is free for the web, those that save a move first.
 * @param f (WFlow*)
 * @param w (const WWeb*)
 * @param set (u32)
 * @return (u32) or NOREG
 */
static u32 find_register(WFlow* f, const WWeb* w, u32 set) {
    if (f->effort > MAX_EFFORT)
        return NOREG;
    u32 file    = w->cls == RC_G ? 0 : 32;
    u32 wish[2] = {w->hreg, NOREG};
    if (w->hint != WEB_NONE && w->alias == WEB_NONE) {
        const WWeb* other = &f->webs.p[root_of(f, w->hint)];
        if (other->loc == (file ? LOC_F : LOC_G))
            wish[1] = other->reg;
        else if (wish[0] == NOREG)
            wish[0] = other->hreg;
    }
    for (int k = 0; k < 2; k++)
        if (wish[k] != NOREG && set >> wish[k] & 1 && fits(f, w, file + wish[k], false))
            return wish[k];
    for (u32 left = set; left;) {
        u32 reg = 31 - (u32)__builtin_clz(left);
        left &= ~(1u << reg);
        if (fits(f, w, file + reg, false))
            return reg;
    }
    return NOREG;
}

/**
 * Note that a register has to be saved around every call that the web survives.
 * @param f (WFlow*)
 * @param n (u32)
 * @return (void)
 */
static void save_around(WFlow* f, u32 n) {
    const WWeb* w = &f->webs.p[n];
    WRange one    = {w->from, w->to, WEB_NONE};
    for (const WRange* r = w->range == WEB_NONE ? &one : &f->ranges.p[w->range];;
         r               = &f->ranges.p[r->next]) {
        size_t lo = 0, hi = f->calls.n;
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (f->calls.p[mid].at < r->from)
                lo = mid + 1;
            else
                hi = mid;
        }
        for (; lo < f->calls.n && f->calls.p[lo].at < r->to; lo++)
            vec_push(&f->saves, ((WSave){f->calls.p[lo].at, n}));
        if (r->next == WEB_NONE)
            break;
    }
}

/**
 * Find a place for a web.
 * @param f (WFlow*)
 * @param n (u32)
 * @return (void)
 */
static void place(WFlow* f, u32 n) {
    WWeb* w = &f->webs.p[n];
    bool g  = w->cls == RC_G;
    if (w->konst && w->weight <= 2 * f->blocks.p[block_at(f, w->from - 1)].weight) {
        w->loc = LOC_K;
        return;
    }
    u32 spare = g ? SPARE_G : SPARE_F, kept = g ? KEPT_G : w->cls == RC_F ? KEPT_F : 0;
    u32 used = g ? f->used_g : f->used_f;

    u32 dear = w->weight > 2 ? kept : kept & used;
    u32 reg  = find_register(f, w, w->cross > 0 ? dear : spare);
    if (reg == NOREG && w->cross == 0)
        reg = find_register(f, w, dear);
    if (reg == NOREG && w->cross > 0 && w->weight > 2 * w->cross) {
        reg = find_register(f, w, spare);
        if (reg != NOREG)
            save_around(f, n);
    }
    if (reg == NOREG) {
        w->loc = w->konst ? LOC_K : LOC_MEM;
        return;
    }
    fits(f, w, reg + (g ? 0 : 32), true);
    w->loc = g ? LOC_G : LOC_F;
    w->reg = (u8)reg;
    *(g ? &f->used_g : &f->used_f) |= 1u << reg;
}

/**
 * What a web gains from a register, by the length of its life.
 * @param f (const WFlow*)
 * @param w (const WWeb*)
 * @return (f32)
 */
static f32 worth(const WFlow* f, const WWeb* w) {
    u32 len = w->to - w->from + 1;
    if (w->range != WEB_NONE) {
        len = 0;
        for (u32 r = w->range; r != WEB_NONE; r = f->ranges.p[r].next)
            len += f->ranges.p[r].to - f->ranges.p[r].from + 1;
    }
    return w->weight / sqrtf((f32)len);
}

typedef struct WRank {
    f32 worth;
    u32 web;
} WRank;

/**
 * Order webs by worth, for qsort.
 * @param x (const void*)
 * @param y (const void*)
 * @return (int)
 */
static int by_worth(const void* x, const void* y) {
    const WRank *a = x, *b = y;
    if (a->worth != b->worth)
        return a->worth > b->worth ? -1 : 1;
    return a->web < b->web ? -1 : a->web > b->web;
}

/**
 * Order saved registers by the call, for qsort.
 * @param x (const void*)
 * @param y (const void*)
 * @return (int)
 */
static int by_call(const void* x, const void* y) {
    const WSave *a = x, *b = y;
    if (a->at != b->at)
        return a->at < b->at ? -1 : 1;
    return a->web < b->web ? -1 : a->web > b->web;
}

/**
 * Give the webs their places, the most useful first.
 * @param f (WFlow*)
 * @return (void)
 */
static void give_registers(WFlow* f) {
    f64 sum = 0;
    for (size_t k = 0; k < f->calls.n; k++) {
        f64 w             = f->calls.p[k].sum;
        f->calls.p[k].sum = sum;
        sum += w;
    }
    vec_push(&f->calls, ((WCallAt){UINT32_MAX, sum}));
    f->calls.n--;
    f->taken_words = f->c->nins / 64 + 2;
    vec_reserve(&f->taken, 64 * (size_t)f->taken_words);
    memset(f->taken.p, 0, 64 * (size_t)f->taken_words * 8);
    WRank* rank = xreallocarray(NULL, f->webs.n + 1, sizeof *rank);
    u32 n       = 0;
    for (u32 k = 0; k < f->webs.n; k++) {
        WWeb* w = &f->webs.p[k];
        if (w->alias != WEB_NONE)
            continue;
        if (w->home) {
            w->loc = LOC_MEM;
            continue;
        }
        if (f->calls.n && w->range == WEB_NONE)
            w->cross = calls_between(f, w->from, w->to);
        for (u32 r = w->range; f->calls.n && r != WEB_NONE; r = f->ranges.p[r].next)
            w->cross += calls_between(f, f->ranges.p[r].from, f->ranges.p[r].to);
        rank[n++] = (WRank){worth(f, w), k};
    }
    qsort(rank, n, sizeof *rank, by_worth);
    for (u32 k = 0; k < n; k++)
        place(f, rank[k].web);
    free(rank);
    qsort(f->saves.p, f->saves.n, sizeof(WSave), by_call);
}

/**
 * Let copies count for the web that they share the place of.
 * @param f (WFlow*)
 * @return (void)
 */
static void join_copies(WFlow* f) {
    for (u32 k = 0; k < f->webs.n; k++) {
        WWeb* w = &f->webs.p[k];
        if (w->alias == WEB_NONE)
            continue;
        WWeb* root = &f->webs.p[root_of(f, k)];
        root->weight += w->weight;
        root->uses += w->uses;
        if (root->hreg == NOREG)
            root->hreg = w->hreg;
    }
}

/**
 * Parameters arrive in registers: prefer those.
 * @param f (WFlow*)
 * @return (void)
 */
static void hint_parameters(WFlow* f) {
    WArgs at = {0};
    for (u32 k = 0; k < f->sig->np; k++) {
        WPlace p = warg_next(&at, f->sig->params[k]);
        u32 bit  = f->dense.p[p.slot];
        if (p.reg == NOREG || bit == WEB_NONE || f->web_of.p[bit] == WEB_NONE)
            continue;
        f->webs.p[f->web_of.p[bit]].hreg = p.reg;
    }
}

/**
 * The web that a slot's value has when the function starts.
 * @param f (const WFlow*)
 * @param slot (u32)
 * @return (WWeb*) NULL when nobody reads it
 */
WWeb* wflow_enters(const WFlow* f, u32 slot) {
    if (!has(f, set_of(f, 0, SET_IN), slot) || f->web_of.p[f->dense.p[slot]] == WEB_NONE)
        return NULL;
    return &f->webs.p[f->web_of.p[f->dense.p[slot]]];
}

/**
 * Find the webs of a function and places for them.
 * @param f (WFlow*)
 * @param m (const WModule*)
 * @param sig (const WSig*)
 * @param c (const WCode*)
 * @return (bool) false: it is too large
 */
bool wflow_build(WFlow* f, const WModule* m, const WSig* sig, const WCode* c) {
    f->m      = m;
    f->sig    = sig;
    f->c      = c;
    f->webs.n = f->refs.n = f->ranges.n = f->saves.n = f->calls.n = 0;
    f->used_g = f->used_f = 0;
    find_blocks(f);
    if (!find_crossing(f))
        return false;
    f->words     = (u32)(f->slots.n + 63) / 64;
    size_t total = f->blocks.n * SETS * f->words;
    if (total > (size_t)16 << 20)
        return false;
    vec_reserve(&f->sets, total + 1);
    memset(f->sets.p, 0, total * 8);
    read_blocks(f);
    f->effort = (u64)c->nhandlers * f->slots.n;
    for (bool changed = true; changed;) {
        changed = false;
        for (u32 b = (u32)f->blocks.n; b-- && f->effort <= MAX_EFFORT;)
            changed |= update_block(f, b);
        if (f->effort > MAX_EFFORT)
            return false;
    }
    find_homes(f);
    vec_reserve(&f->web_of, f->slots.n + 1);
    memset(f->web_of.p, 0xFF, f->slots.n * sizeof(u32));
    vec_reserve(&f->open, f->slots.n + 1);
    memset(f->cur.p, 0, (c->nslots + 2u) * sizeof(WCur));
    for (u32 b = 0; b < f->blocks.n; b++) {
        read_webs(f, b);
        if (f->ranges.n > MAX_RANGES)
            return false;
    }
    f->effort = 0;
    join_copies(f);
    hint_parameters(f);
    give_registers(f);
    return true;
}

/**
 * Free what the analysis has allocated.
 * @param f (WFlow*)
 * @return (void)
 */
void wflow_free(WFlow* f) {
    vec_free(&f->ops);
    vec_free(&f->lead);
    vec_free(&f->blocks);
    vec_free(&f->webs);
    vec_free(&f->refs);
    vec_free(&f->ranges);
    vec_free(&f->saves);
    vec_free(&f->calls);
    vec_free(&f->cur);
    vec_free(&f->dense);
    vec_free(&f->slots);
    vec_free(&f->web_of);
    vec_free(&f->form);
    vec_free(&f->sets);
    vec_free(&f->open);
    vec_free(&f->order);
    vec_free(&f->taken);
}
