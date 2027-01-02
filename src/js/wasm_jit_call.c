#include "jit.h"
#include "wasm_jit.h"
#include <stddef.h>

#ifndef JIT_X86

#define AT(T, f) ((u32)offsetof(T, f))

/**
 * Save or restore the registers that the caller wants back.
 * @param j (WJit*)
 * @param load (bool)
 * @return (void)
 */
static void kept(WJit* j, bool load) {
    Asm* a  = &j->a;
    i32 off = j->f.c->nhandlers ? 32 : 16;
    if (off == 32 && !load)
        a_stp(a, X_FP, X_INST, SP, 16);
    for (int v = 0; v < 2; v++) {
        u32 left = v ? j->kept_f : j->kept_g;
        while (left) {
            u32 r = (u32)__builtin_ctz(left), r2;
            left &= left - 1;
            r2 = left ? (u32)__builtin_ctz(left) : r;
            left &= left - (left != 0);
            if (r2 == r)
                a_mem_imm(a, (v ? 0xFC000000u : 0xF8000000u) | (u32)load << 22, r, SP, off, 3);
            else if (v)
                (load ? a_ldpd : a_stpd)(a, r, r2, SP, off);
            else
                (load ? a_ldp : a_stp)(a, r, r2, SP, off);
            off += r2 == r ? 8 : 16;
        }
    }
}

/**
 * Give up the frame of the function, and return if ret.
 * @param j (WJit*)
 * @param ret (bool)
 * @return (void)
 */
void wj_leave(WJit* j, bool ret) {
    if (j->framed) {
        kept(j, true);
        ins(&j->a, 0xA8C07BFD | (j->frame / 8) << 15);
    }
    if (ret)
        a_ret(&j->a);
}

/**
 * Bring the parameters to their places and clear the other locals that are read.
 * @param j (WJit*)
 * @return (void)
 */
static void place_locals(WJit* j) {
    const WFlow* f = &j->f;
    WArgs at       = {0};
    for (u32 k = 0; k < f->sig->np; k++) {
        WPlace p      = warg_next(&at, f->sig->params[k]);
        const WWeb* w = wflow_enters(f, p.slot);
        if (!w)
            continue;
        u8 loc  = p.reg == NOREG ? LOC_MEM : p.cls == RC_G ? LOC_G : LOC_F;
        WMove m = {.from = {.loc = loc, .reg = p.reg, .slot = (u16)p.slot},
                   .cls  = p.cls,
                   .loc  = w->loc,
                   .reg  = w->reg,
                   .slot = p.slot};
        vec_push(&j->moves, m);
    }
    wj_shuffle(j);
    for (u32 slot = f->c->pslots; slot < f->c->lslots; slot++) {
        const WWeb* w = wflow_enters(f, slot);
        if (!w)
            continue;
        if (w->loc == LOC_G)
            a_movz(&j->a, w->reg, 0, 0);
        else if (w->loc == LOC_F)
            ins(&j->a, A_MOVI0 | w->reg);
        else
            wj_slot(j, true, RC_G, XZR, slot);
        if (w->loc == LOC_MEM && w->cls == RC_V)
            wj_slot(j, true, RC_G, XZR, slot + 1);
    }
}

/**
 * Emit the start of the function.
 * @param j (WJit*)
 * @return (void)
 */
void wj_enter(WJit* j) {
    const WFlow* f = &j->f;
    Asm* a         = &j->a;
    bool calls = f->calls.n, tail = false, loops = false;
    for (u32 b = 0; b < f->blocks.n; b++)
        loops |= f->blocks.p[b].loops;
    for (u32 pc = 0; pc < f->c->nins; pc += wflow_len(&f->c->ins[pc]))
        tail |= f->c->ins[pc].op == WI_TAIL_CALL || f->c->ins[pc].op == WI_TAIL_INDIRECT;
    bool all   = f->c->nhandlers;
    j->kept_g  = all ? 0x1F800000u : f->used_g & 0x1F800000u;
    j->kept_f  = all ? 0xFF00u : f->used_f & 0xFF00u;
    j->framed  = calls || tail || loops || j->kept_g || j->kept_f;
    j->checked = calls || tail;
    u32 n      = (u32)(__builtin_popcount(j->kept_g) + __builtin_popcount(j->kept_f));
    j->frame   = ((all ? 32 : 16) + n * 8 + 15) & ~15u;
    if (j->framed) {
        ins(a, 0xA9807BFD | ((0u - j->frame / 8) & 127) << 15);
        ins(a, 0x910003FD);
        kept(j, false);
    }
    if (j->checked) {
        _Static_assert(offsetof(WInst, s_limit) == offsetof(WInst, c_limit) + 8, "a pair");
        a_ldp(a, X_T0, X_T1, X_INST, (i32)offsetof(WInst, c_limit));
        ins(a, 0xEB3063FF);
        ins(a, 0xFA402000 | X_FP << 16 | X_T1 << 5);
        a_bcc(a, CC_LO, j->overflow);
        Label late = label_new(a), back = label_new(a);
        a_subsi(a, 0, X_TICKS, X_TICKS, 1);
        a_bcc(a, CC_MI, late);
        bind(a, back);
        vec_push(&j->polls, ((WLate){late, back}));
    }
    place_locals(j);
}

/**
 * x[d] = the address of a slot.
 * @param j (WJit*)
 * @param d (u32)
 * @param slot (u32)
 * @return (void)
 */
static void slot_address(WJit* j, u32 d, u32 slot) {
    u32 off = slot * 8;
    if (off >> 12) {
        a_addhi(&j->a, d, X_FP, off >> 12);
        a_addi(&j->a, 1, d, d, off & 4095);
    } else {
        a_addi(&j->a, 1, d, X_FP, off);
    }
}

/**
 * d = a pointer in the arrays of globals and tables that the instance ends with.
 * @param j (WJit*)
 * @param d (u32)
 * @param n (u32)
 * @return (void)
 */
static void instance_pointer(WJit* j, u32 d, u32 n) {
    u32 off = AT(WInst, g) + n * 8;
    if (off < 32760) {
        a_ldr(&j->a, 3, d, X_INST, off);
        return;
    }
    a_imm(&j->a, d, off);
    a_mem_reg(&j->a, 0xF8400000, d, X_INST, d);
}

/**
 * Put the WFunc that an indirect call goes to into x16 and its code into x17, or trap.
 * @param j (WJit*)
 * @param w (const WWeb*) the index
 * @return (void)
 */
static void find_target(WJit* j, const WWeb* w) {
    Asm* a = &j->a;
    u32 i  = wj_use2(j, w, RC_G, X_T0);
    instance_pointer(j, X_T1, j->f.m->nglobals + j->i->b);
    a_ldr(a, 2, X_FAR, X_T1, AT(WTable, n));
    a_cmp(a, 0, i, X_FAR);
    a_bcc(a, CC_HS, wj_trap(j, WTRAP_TABLE));
    a_ldr(a, 3, X_T1, X_T1, AT(WTable, e));
    _Static_assert(sizeof(WTabEnt) == 16, "shifted by 4");
    a_add_lsl(a, X_T1, X_T1, i, 4);
    a_ldr(a, 3, X_T0, X_T1, AT(WTabEnt, f));
    a_cbz(a, 1, X_T0, wj_trap(j, WTRAP_SIGNATURE));
    a_ldr(a, 2, X_T1, X_T0, AT(WFunc, canon));
    a_imm(a, X_FAR, j->i[1].lo);
    a_cmp(a, 0, X_T1, X_FAR);
    a_bcc(a, CC_NE, wj_trap(j, WTRAP_SIGNATURE));
    a_ldr(a, 3, X_T1, X_T0, AT(WFunc, inst));
    a_cmp(a, 1, X_T1, X_INST);
    a_ldr(a, 3, X_T1, X_T0, AT(WFunc, own));
    a_ldr(a, 3, X_FAR, X_INST, AT(WInst, switcher));
    a_csel(a, 1, X_T1, X_T1, X_FAR, CC_EQ);
}

/**
 * The same for an imported function.
 * @param j (WJit*)
 * @param func (u32)
 * @return (void)
 */
static void find_import(WJit* j, u32 func) {
    Asm* a = &j->a;
    a_ldr(a, 3, X_T0, X_INST, AT(WInst, funcs));
    if (func) {
        a_imm(a, X_T1, (u64)func * sizeof(WFunc));
        a_add(a, 1, X_T0, X_T0, X_T1);
    }
    a_ldr(a, 3, X_T1, X_T0, AT(WFunc, entry));
}

/**
 * Take a result out of the slot where the callee has put it.
 * @param j (WJit*)
 * @param r (const WRef*)
 * @return (void)
 */
static void from_memory(WJit* j, const WRef* r) {
    const WWeb* w = wj_next(j);
    if (w->loc == LOC_MEM && w->slot == r->slot)
        return;
    j->ref--;
    RegClass c = (RegClass)r->cls;
    u32 d      = wj_def(j, c, c == RC_G ? X_T0 : V_T0);
    wj_slot(j, false, c, d, r->slot);
    wj_done(j, c, d);
}

/**
 * Compile the calls that come back.
 * @param j (WJit*)
 * @return (void)
 */
static void call_op(WJit* j) {
    Asm* a        = &j->a;
    const WIns* i = j->i;
    const WSig* s = wflow_callee(&j->f, i);
    WArgs at      = {0};
    wflow_ops(&j->f, i);
    u32 index = j->ref + s->np;
    if (i->op == WI_CALL_INDIRECT) {
        const WWeb* w = &j->f.webs.p[j->f.refs.p[index]];
        while (w->alias != WEB_NONE)
            w = &j->f.webs.p[w->alias];
        find_target(j, w);
    } else if (i->op == WI_CALL_IMPORT) {
        find_import(j, (u32)i->d);
    }
    wj_save(j);
    for (u32 k = 0; k < s->np; k++) {
        WPlace p = warg_next(&at, s->params[k]);
        if (p.reg == NOREG) {
            wj_to_memory(j, &j->f.ops.p[k]);
            continue;
        }
        WMove m = {
            .from = *wj_next(j), .cls = p.cls, .loc = p.cls == RC_G ? LOC_G : LOC_F, .reg = p.reg};
        vec_push(&j->moves, m);
    }
    wj_shuffle(j);
    j->ref += i->op == WI_CALL_INDIRECT;
    if (i->a)
        slot_address(j, X_FP, i->a);
    if (i->op == WI_CALL) {
        vec_push(&j->fixes, ((WCallFix){(u32)a->code.n, j->f.m->ifuncs + (u32)i->d}));
        ins(a, 0x94000000);
    } else {
        a_blr(a, X_T1);
    }
    if (j->f.c->nhandlers)
        vec_push(&j->sites, ((WSite){(u32)a->code.n, j->pc}));
    if (i->a >> 9)
        ins(a, 0xD1400000 | (u32)(i->a >> 9) << 10 | X_FP << 5 | X_FP);
    if (i->a & 511)
        a_subi(a, 1, X_FP, X_FP, (i->a & 511u) * 8);
    if (s->nr == 1)
        wj_done(j, (RegClass)vec_last(&j->f.ops).cls, 0);
    else
        for (size_t k = j->f.ops.n - s->nr; k < j->f.ops.n; k++)
            from_memory(j, &j->f.ops.p[k]);
    wj_restore(j);
}

/**
 * Copy a value between slots.
 * @param j (WJit*)
 * @param type (u8)
 * @param to (u32)
 * @param from (u32)
 * @return (void)
 */
static void copy_slot(WJit* j, u8 type, u32 to, u32 from) {
    RegClass c = type == WT_V128 ? RC_V : RC_G;
    u32 r      = c == RC_V ? V_T2 : X_ADDR;
    wj_slot(j, false, c, r, from);
    wj_slot(j, true, c, r, to);
}

/**
 * Compile the calls that take the place of the function.
 * @param j (WJit*)
 * @return (void)
 */
static void tail_op(WJit* j) {
    Asm* a        = &j->a;
    const WIns* i = j->i;
    const WSig* s = wflow_callee(&j->f, i);
    bool own      = i->op == WI_TAIL_CALL && (u32)i->d >= j->f.m->ifuncs;
    j->addr_web   = WEB_NONE;
    wflow_ops(&j->f, i);
    for (u32 k = 0; k < s->np; k++)
        wj_to_memory(j, &j->f.ops.p[k]);
    if (i->op == WI_TAIL_INDIRECT)
        find_target(j, wj_next(j));
    else if (!own)
        find_import(j, (u32)i->d);
    for (int in_slots = 0; in_slots < 2; in_slots++) {
        WArgs at = {0};
        for (u32 k = 0; k < s->np; k++) {
            WPlace p = warg_next(&at, s->params[k]);
            if ((p.reg == NOREG) != in_slots)
                continue;
            if (in_slots)
                copy_slot(j, s->params[k], p.slot, i->a + p.slot);
            else
                wj_slot(j, false, (RegClass)p.cls, p.reg, i->a + p.slot);
        }
    }
    wj_leave(j, false);
    if (own) {
        vec_push(&j->fixes, ((WCallFix){(u32)a->code.n, (u32)i->d}));
        ins(a, 0x14000000);
    } else {
        a_br(a, X_T1);
    }
}

/**
 * Compile the returns.
 * @param j (WJit*)
 * @return (void)
 */
static void return_op(WJit* j) {
    const WIns* i = j->i;
    const WSig* s = j->f.sig;
    if (s->nr == 1) {
        wflow_ops(&j->f, i);
        RegClass c = (RegClass)j->f.ops.p[0].cls;
        u32 r      = wj_use(j, c, 0);
        if (c == RC_G)
            a_mov(&j->a, 0, r);
        else if (c == RC_F)
            a_fmov(&j->a, 0, r);
        else
            a_movv(&j->a, 0, r);
    } else if (s->nr) {
        wflow_ops(&j->f, i);
        for (size_t k = 0; k < j->f.ops.n; k++)
            wj_to_memory(j, &j->f.ops.p[k]);
        for (u32 k = 0, at = 0; i->b && k < s->nr; at += wasm_width(s->results[k]), k++)
            copy_slot(j, s->results[k], at, i->b + at);
    }
    if (j->pc + 1 == j->f.c->nins || !j->framed || !(j->kept_g | j->kept_f)) {
        wj_leave(j, true);
        return;
    }
    j->leaves = true;
    a_b(&j->a, j->leave);
}

/**
 * Compile BR_TABLE: a few comparisons, or a table of distances.
 * @param j (WJit*)
 * @return (void)
 */
static void table_branch(WJit* j) {
    Asm* a        = &j->a;
    const WIns* i = j->i;
    u32 n = i->c, r = wj_use(j, RC_G, X_T0);
    if (n <= 4) {
        for (u32 k = 0; k < n; k++) {
            a_cmpi(a, 0, r, k);
            a_bcc(a, CC_EQ, wj_target(j, i + 1 + k));
        }
        a_b(a, wj_target(j, i + 1 + n));
        return;
    }
    Label table = label_new(a);
    a_imm(a, X_T1, n);
    a_cmp(a, 0, r, X_T1);
    a_csel(a, 0, X_T0, r, X_T1, CC_LO);
    a_adr(a, X_T1, table);
    ins(a, 0xB8A07800 | X_T0 << 16 | X_T1 << 5 | X_T0);
    a_add(a, 1, X_T1, X_T1, X_T0);
    a_br(a, X_T1);
    bind(a, table);
    u32 start = (u32)a->code.n;
    for (u32 k = 0; k <= n; k++)
        ins_to(a, start, wj_target(j, i + 1 + k), 32);
}

/**
 * Compile the access to globals.
 * @param j (WJit*)
 * @return (void)
 */
static void global_op(WJit* j) {
    static const u32 bits[3] = {0xF8000000, 0xFC000000, 0x3C800000};
    static const u32 load[3] = {0xF8400000, 0xFC400000, 0x3CC00000};
    const WIns* i            = j->i;
    u8 type                  = j->f.m->globals[i->d].t.type;
    RegClass c               = type == WT_V128 ? RC_V : wasm_is_float(type) ? RC_F : RC_G;
    u32 tmp                  = c == RC_G ? X_T1 : V_T0;
    bool get                 = i->op == WI_GLOBAL_GET || i->op == WI_GLOBAL_GET2;
    u32 r                    = get ? wj_def(j, c, tmp) : wj_use(j, c, tmp);
    instance_pointer(j, X_T0, (u32)i->d);
    a_mem_imm(&j->a, get ? load[c] : bits[c], r, X_T0, AT(WGlobal, v), c == RC_V ? 4 : 3);
    if (get)
        wj_done(j, c, r);
}

/**
 * Put constants and addresses into the registers from x1 on for a C function: the letters say
 * what. k: the next number, s: the address of the slot a, t: the end of the frame.
 * @param j (WJit*)
 * @param what (const char*)
 * @param from (u32) the first register
 * @param k1 (u32)
 * @param k2 (u32)
 * @return (void)
 */
static void c_args(WJit* j, const char* what, u32 from, u32 k1, u32 k2) {
    const u32 k[] = {k1, k2};
    u32 n         = 0;
    for (u32 r = from; *what; what++, r++)
        if (*what == 'k')
            a_imm(&j->a, r, k[n++]);
        else
            slot_address(j, r, *what == 's' ? j->i->a : j->f.c->nslots);
    a_mov(&j->a, 0, X_INST);
}

/**
 * Compile an instruction that a C function does on values in registers.
 * @param j (WJit*)
 * @param n (u32) operands that are read
 * @param fn (void*)
 * @param what (const char*) see c_args
 * @param k1 (u32)
 * @param k2 (u32)
 * @return (void)
 */
static void by_values(WJit* j, u32 n, void* fn, const char* what, u32 k1, u32 k2) {
    wj_save(j);
    for (u32 k = 0; k < n; k++)
        vec_push(&j->moves,
                 ((WMove){.from = *wj_next(j), .cls = RC_G, .loc = LOC_G, .reg = (u8)(k + 1)}));
    wj_shuffle(j);
    c_args(j, what, n + 1, k1, k2);
    wj_helper(j, fn);
}

/**
 * Compile an instruction that a C function does on slots in memory, where its result comes back.
 * @param j (WJit*)
 * @param fn (void*)
 * @param what (const char*) see c_args
 * @param k1 (u32)
 * @param k2 (u32)
 * @return (void)
 */
void wj_by_slots(WJit* j, void* fn, const char* what, u32 k1, u32 k2) {
    wflow_ops(&j->f, j->i);
    wj_save(j);
    for (size_t k = 0; k < j->f.ops.n && !j->f.ops.p[k].def; k++)
        wj_to_memory(j, &j->f.ops.p[k]);
    c_args(j, what, 1, k1, k2);
    wj_helper(j, fn);
    if (j->f.ops.n && vec_last(&j->f.ops).def)
        from_memory(j, &vec_last(&j->f.ops));
    wj_restore(j);
}

/**
 * Compile memory.size, table.size and memory.grow.
 * @param j (WJit*)
 * @return (void)
 */
static void size_op(WJit* j) {
    Asm* a = &j->a;
    u32 d;
    switch (j->i->op) {
    case WI_MEM_SIZE:
        d = wj_def(j, RC_G, X_T0);
        a_ldr(a, 3, X_T0, X_INST, AT(WInst, mem0));
        if (j->f.m->mems[0].shared) {
            a_ldr(a, 3, X_T0, X_T0, AT(WMemory, shared));
            a_addi(a, 1, X_T0, X_T0, AT(SharedMem, len));
            a_dn(a, 0xC8DFFC00, X_T0, X_T0);
        } else {
            a_ldr(a, 3, X_T0, X_T0, AT(WMemory, len));
        }
        a_lsri(a, d, X_T0, 16);
        wj_done(j, RC_G, d);
        return;
    case WI_TABLE_SIZE:
        d = wj_def(j, RC_G, X_T0);
        instance_pointer(j, X_T0, j->f.m->nglobals + j->i->b);
        a_ldr(a, 2, d, X_T0, AT(WTable, n));
        wj_done(j, RC_G, d);
        return;
    default:
        by_values(j, 1, (void*)wn_mem_grow, "st", 0, 0);
        from_memory(j, &(WRef){.slot = j->i->a, .cls = RC_G});
        wj_restore(j);
        return;
    }
}

/**
 * Compile the instructions of this file that C functions do. false: it is none of them.
 * @param j (WJit*)
 * @return (bool)
 */
static bool cold_op(WJit* j) {
    const WIns* i = j->i;
    switch (i->op) {
    case WI_MEM_FILL:
    case WI_MEM_COPY:
        by_values(j, 3, i->op == WI_MEM_FILL ? (void*)wn_mem_fill : (void*)wn_mem_copy, "", 0, 0);
        wj_restore(j);
        return true;
    case WI_MEM_INIT:
        by_values(j, 3, (void*)wn_mem_init, "k", i[1].lo, 0);
        wj_restore(j);
        return true;
    case WI_DATA_DROP:
    case WI_ELEM_DROP:
        by_values(j, 0, (void*)wn_drop, "kk", i->op == WI_DATA_DROP, i[1].lo);
        wj_restore(j);
        return true;
    case WI_TABLE_GET:
    case WI_TABLE_SET:
    case WI_TABLE_GROW:
    case WI_TABLE_FILL:
        wj_by_slots(j, (void*)wn_table, "kkst", i->op | (u32)i->b << 16, 0);
        return true;
    case WI_TABLE_COPY:
    case WI_TABLE_INIT:
        wj_by_slots(j, (void*)wn_table, "kkst", i->op | (u32)i->b << 16, i[1].lo);
        return true;
    case WI_REF_FUNC:
        wj_by_slots(j, (void*)wn_ref_func, "kst", (u32)i->d, 0);
        return true;
    case WI_THROW:
        wj_by_slots(j, (void*)wn_throw, "kst", (u32)i->d, 0);
        return true;
    case WI_THROW_REF: {
        const WWeb* w = wj_next(j);
        a_cmpi(&j->a, 1, wj_use2(j, w, RC_G, X_T0), (u32)JS_NULL);
        a_bcc(&j->a, CC_EQ, wj_trap(j, WTRAP_NULL_REF));
        j->ref--;
        by_values(j, 1, (void*)wn_throw_ref, "t", 0, 0);
        return true;
    }
    default:
        return false;
    }
}

/**
 * Compile the instructions of this file. false: it is none of them.
 * @param j (WJit*)
 * @return (bool)
 */
bool wj_control(WJit* j) {
    const WIns* i = j->i;
    switch (i->op) {
    case WI_BR:
        if ((u32)i->d != 1)
            a_b(&j->a, wj_target(j, i));
        return true;
    case WI_BR_TABLE:
        table_branch(j);
        return true;
    case WI_RET0:
    case WI_RET1:
    case WI_RET:
        return_op(j);
        return true;
    case WI_CALL:
    case WI_CALL_IMPORT:
    case WI_CALL_INDIRECT:
        call_op(j);
        return true;
    case WI_TAIL_CALL:
    case WI_TAIL_INDIRECT:
        tail_op(j);
        return true;
    case WI_UNREACHABLE:
        a_b(&j->a, wj_trap(j, WTRAP_UNREACHABLE));
        return true;
    case WI_GLOBAL_GET:
    case WI_GLOBAL_SET:
    case WI_GLOBAL_GET2:
    case WI_GLOBAL_SET2:
        global_op(j);
        return true;
    case WI_MEM_SIZE:
    case WI_TABLE_SIZE:
    case WI_MEM_GROW:
        size_op(j);
        return true;
    default:
        return cold_op(j);
    }
}
#endif
