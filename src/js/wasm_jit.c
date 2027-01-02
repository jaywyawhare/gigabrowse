#include "jit.h"
#include "wasm_jit.h"

#ifndef JIT_X86

/**
 * Load or store a value in a slot of the frame.
 * @param j (WJit*)
 * @param store (bool)
 * @param c (RegClass)
 * @param r (u32)
 * @param slot (u32)
 * @return (void)
 */
void wj_slot(WJit* j, bool store, RegClass c, u32 r, u32 slot) {
    static const u32 bits[3][2] = {
        {0xF8400000, 0xF8000000}, {0xFC400000, 0xFC000000}, {0x3CC00000, 0x3C800000}};
    Asm* a = &j->a;
    if (a_mem_imm(a, bits[c][store], r, X_FP, slot * 8, c == RC_V ? 4 : 3))
        return;
    a_imm(a, X_FAR, slot * 8);
    a_mem_reg(a, bits[c][store], r, X_FP, X_FAR);
}

/**
 * Put 8 or 16 bytes that lie behind the function into v register r.
 * @param j (WJit*)
 * @param c (RegClass)
 * @param r (u32)
 * @param k (u64)
 * @param k2 (u64)
 * @return (void)
 */
void wj_literal(WJit* j, RegClass c, u32 r, u64 k, u64 k2) {
    bool wide = c == RC_V;
    if (!k && (!wide || !k2)) {
        ins(&j->a, A_MOVI0 | r);
        return;
    }
    if (j->a.far) {
        a_imm(&j->a, X_FAR, k);
        a_dn(&j->a, A_FMOV_XD, r, X_FAR);
        if (wide) {
            a_imm(&j->a, X_FAR, k2);
            a_dn(&j->a, 0x4E181C00, r, X_FAR);
        }
        return;
    }
    WLit* l = NULL;
    for (size_t n = j->lits.n; n && n + 8 > j->lits.n && !l; n--)
        if (j->lits.p[n - 1].k == k && j->lits.p[n - 1].k2 == k2 && j->lits.p[n - 1].wide == wide)
            l = &j->lits.p[n - 1];
    if (!l) {
        vec_push(&j->lits, ((WLit){label_new(&j->a), k, k2, wide}));
        l = &vec_last(&j->lits);
    }
    ins_to(&j->a, (wide ? 0x9C000000u : 0x5C000000u) | r, l->at, 19);
}

/**
 * Put a constant into an x register, one that is mostly ones by its complement.
 * @param j (WJit*)
 * @param r (u32)
 * @param k (u64)
 * @return (void)
 */
static void constant(WJit* j, u32 r, u64 k) {
    Asm* a = &j->a;
    if (k <= UINT32_MAX && (u32)~k <= 0xFFFF)
        ins(a, 0x12800000 | (u32)~k << 5 | r);
    else if (~k <= 0xFFFF)
        ins(a, 0x92800000 | (u32)~k << 5 | r);
    else
        a_imm(a, r, k);
}

/**
 * The register that has the value of a web; tmp when it is not in one of that class.
 * @param j (WJit*)
 * @param w (const WWeb*)
 * @param c (RegClass)
 * @param tmp (u32)
 * @return (u32)
 */
u32 wj_use2(WJit* j, const WWeb* w, RegClass c, u32 tmp) {
    switch (w->loc) {
    case LOC_G:
        if (c == RC_G)
            return w->reg;
        a_dn(&j->a, A_FMOV_XD, tmp, w->reg);
        return tmp;
    case LOC_F:
        if (c != RC_G)
            return w->reg;
        a_dn(&j->a, A_FMOV_DX, tmp, w->reg);
        return tmp;
    case LOC_K:
        if (c == RC_G)
            constant(j, tmp, w->k);
        else
            wj_literal(j, c, tmp, w->k, w->k2);
        return tmp;
    default:
        wj_slot(j, false, c, tmp, w->slot);
        return tmp;
    }
}

/**
 * The web of the next operand, or the one whose place it shares.
 * @param j (WJit*)
 * @return (WWeb*)
 */
WWeb* wj_next(WJit* j) {
    WWeb* w = &j->f.webs.p[j->f.refs.p[j->ref++]];
    while (w->alias != WEB_NONE)
        w = &j->f.webs.p[w->alias];
    return w;
}

/**
 * The register that has the next operand.
 * @param j (WJit*)
 * @param c (RegClass)
 * @param tmp (u32)
 * @return (u32)
 */
u32 wj_use(WJit* j, RegClass c, u32 tmp) { return wj_use2(j, wj_next(j), c, tmp); }

/**
 * The register to put the next operand into, which is a result; wj_done has to follow.
 * @param j (WJit*)
 * @param c (RegClass)
 * @param tmp (u32)
 * @return (u32)
 */
u32 wj_def(WJit* j, RegClass c, u32 tmp) {
    const WWeb* w = wj_next(j);
    j->ref--;
    return w->loc == (c == RC_G ? LOC_G : LOC_F) ? w->reg : tmp;
}

/**
 * Bring a result from register r to its place.
 * @param j (WJit*)
 * @param c (RegClass)
 * @param r (u32)
 * @return (void)
 */
void wj_done(WJit* j, RegClass c, u32 r) {
    const WWeb* w = wj_next(j);
    if ((u32)(w - j->f.webs.p) == j->addr_web)
        j->addr_web = WEB_NONE;
    if (w->loc == LOC_G && c == RC_G)
        a_mov(&j->a, w->reg, r);
    else if (w->loc == LOC_G)
        a_dn(&j->a, A_FMOV_DX, w->reg, r);
    else if (w->loc == LOC_F && c == RC_G)
        a_dn(&j->a, A_FMOV_XD, w->reg, r);
    else if (w->loc == LOC_F && c == RC_V)
        a_movv(&j->a, w->reg, r);
    else if (w->loc == LOC_F)
        a_fmov(&j->a, w->reg, r);
    else if (w->loc == LOC_MEM)
        wj_slot(j, true, c, r, w->slot);
}

/**
 * Make the slot of an operand hold its value.
 * @param j (WJit*)
 * @param r (const WRef*)
 * @return (void)
 */
void wj_to_memory(WJit* j, const WRef* r) {
    const WWeb* w = wj_next(j);
    if (w->loc == LOC_MEM && w->slot == r->slot)
        return;
    RegClass c = (RegClass)r->cls;
    wj_slot(j, true, c, wj_use2(j, w, c, c == RC_G ? X_ADDR : V_T2), r->slot);
}

/**
 * Do one move.
 * @param j (WJit*)
 * @param m (const WMove*)
 * @return (void)
 */
static void move_one(WJit* j, const WMove* m) {
    RegClass c = (RegClass)m->cls;
    if (m->loc == LOC_MEM) {
        if (m->from.loc != LOC_MEM || m->from.slot != m->slot)
            wj_slot(j, true, c, wj_use2(j, &m->from, c, c == RC_G ? X_ADDR : V_T2), m->slot);
        return;
    }
    RegClass to = m->loc == LOC_G ? RC_G : c == RC_G ? RC_F : c;
    u32 r       = wj_use2(j, &m->from, to, m->reg);
    if (to == RC_G)
        a_mov(&j->a, m->reg, r);
    else if (to == RC_V)
        a_movv(&j->a, m->reg, r);
    else
        a_fmov(&j->a, m->reg, r);
}

/**
 * Do all of j->moves as if at the same time: those first whose target nobody else reads any more.
 * x15 and v31 are lost.
 * @param j (WJit*)
 * @return (void)
 */
void wj_shuffle(WJit* j) {
    WMove* m   = j->moves.p;
    u32 n      = (u32)j->moves.n;
    j->moves.n = 0;
    while (n) {
        bool moved = false;
        for (u32 k = 0; k < n;) {
            bool wanted = false;
            for (u32 o = 0; o < n && !wanted && m[k].loc != LOC_MEM; o++)
                wanted = o != k && m[o].from.loc == m[k].loc && m[o].from.reg == m[k].reg;
            if (wanted) {
                k++;
                continue;
            }
            move_one(j, &m[k]);
            m[k]  = m[--n];
            moved = true;
        }
        if (moved || !n)
            continue;
        u32 r = m[0].from.reg, tmp = m[0].from.loc == LOC_G ? X_ADDR : V_T2;
        u8 loc = m[0].from.loc;
        if (loc == LOC_G)
            a_mov(&j->a, tmp, r);
        else
            a_movv(&j->a, tmp, r);
        for (u32 k = 0; k < n; k++)
            if (m[k].from.loc == loc && m[k].from.reg == r)
                m[k].from.reg = (u8)tmp;
    }
}

/**
 * The label of the code behind the function that raises a trap.
 * @param j (WJit*)
 * @param k (WTrapKind)
 * @return (Label)
 */
Label wj_trap(WJit* j, WTrapKind k) {
    if (!(j->trapped >> k & 1)) {
        j->trapped |= 1u << k;
        j->traps[k] = label_new(&j->a);
    }
    return j->traps[k];
}

/**
 * Put the memory plus the next operand into x15, unless it is there.
 * @param j (WJit*)
 * @param w (const WWeb*)
 * @return (void)
 */
static void base_address(WJit* j, const WWeb* w) {
    u32 web = (u32)(w - j->f.webs.p);
    if (j->addr_web == web)
        return;
    a_add(&j->a, 1, X_ADDR, X_MEM, wj_use2(j, w, RC_G, X_T0));
    j->addr_web = web;
}

/**
 * The address of the next operand plus offset in the memory: a register, x15 or x16.
 * @param j (WJit*)
 * @param offset (u32)
 * @return (u32)
 */
u32 wj_address(WJit* j, u32 offset) {
    base_address(j, wj_next(j));
    if (!offset)
        return X_ADDR;
    if (offset < 4096) {
        a_addi(&j->a, 1, X_T0, X_ADDR, offset);
    } else {
        a_imm(&j->a, X_T0, offset);
        a_add(&j->a, 1, X_T0, X_ADDR, X_T0);
    }
    return X_T0;
}

/**
 * Load or store register t at the next operand plus offset in the memory.
 * @param j (WJit*)
 * @param bits (u32) see a_mem_imm
 * @param t (u32)
 * @param size (u32) log2 of the bytes
 * @param offset (u32)
 * @return (void)
 */
void wj_access(WJit* j, u32 bits, u32 t, u32 size, u32 offset) {
    const WWeb* w = wj_next(j);
    if (!offset && (u32)(w - j->f.webs.p) != j->addr_web) {
        a_mem_reg(&j->a, bits, t, X_MEM, wj_use2(j, w, RC_G, X_T0));
        return;
    }
    base_address(j, w);
    if (a_mem_imm(&j->a, bits, t, X_ADDR, offset, size))
        return;
    a_imm(&j->a, X_T0, offset);
    a_mem_reg(&j->a, bits, t, X_ADDR, X_T0);
}

/**
 * Call a subroutine of the module.
 * @param j (WJit*)
 * @param s (WStub)
 * @return (void)
 */
void wj_call_stub(WJit* j, WStub s) {
    vec_push(&j->fixes, ((WCallFix){(u32)j->a.code.n, WFIX_STUB + s}));
    ins(&j->a, 0x94000000);
}

/**
 * Jump to a subroutine of the module.
 * @param j (WJit*)
 * @param s (WStub)
 * @return (void)
 */
static void jump_stub(WJit* j, WStub s) {
    vec_push(&j->fixes, ((WCallFix){(u32)j->a.code.n, WFIX_STUB + s}));
    ins(&j->a, 0x14000000);
}

/**
 * Call a C function that returns false when it threw; its arguments but the first, the instance,
 * are in place.
 * @param j (WJit*)
 * @param fn (void*)
 * @return (void)
 */
void wj_helper(WJit* j, void* fn) {
    a_imm(&j->a, X_T1, (u64)(uintptr_t)fn);
    wj_call_stub(j, WS_HELP);
    if (j->f.c->nhandlers)
        vec_push(&j->sites, ((WSite){(u32)j->a.code.n, j->pc}));
}

/**
 * Save, or load again, the registers that the call at hand loses.
 * @param j (WJit*)
 * @param load (bool)
 * @return (void)
 */
static void around_call(WJit* j, bool load) {
    for (u32 k = j->save; k < j->f.saves.n && j->f.saves.p[k].at == j->pc; k++) {
        const WWeb* w = &j->f.webs.p[j->f.saves.p[k].web];
        wj_slot(j, !load, (RegClass)w->cls, w->reg, w->slot);
        if (load)
            j->save = k + 1;
    }
}

/**
 * Save the registers that the call at hand loses.
 * @param j (WJit*)
 * @return (void)
 */
void wj_save(WJit* j) {
    around_call(j, false);
    j->addr_web = WEB_NONE;
}

/**
 * Load the registers that the call at hand has lost.
 * @param j (WJit*)
 * @return (void)
 */
void wj_restore(WJit* j) { around_call(j, true); }

/**
 * Compile a move or a constant; nothing is left of a copy that shares the place of its source.
 * @param j (WJit*)
 * @return (bool) false: it is none
 */
static bool plain_move(WJit* j) {
    const WIns* i = j->i;
    RegClass c;
    if (i->op == WI_MOV || i->op == WI_MOV2) {
        c               = i->op == WI_MOV2 ? RC_V : i->c ? RC_F : RC_G;
        const WWeb* src = wj_next(j);
        if (wj_next(j) == src)
            return true;
        j->ref--;
        u32 d = wj_def(j, c, c == RC_G ? X_T0 : V_T0);
        wj_done(j, c, wj_use2(j, src, c, d));
        return true;
    }
    if (i->op < WI_CONST || i->op > WI_CONST2)
        return false;
    const WWeb* w = wj_next(j);
    if (w->loc == LOC_K)
        return true;
    j->ref--;
    WWeb k = {.loc = LOC_K};
    k.k    = i->op == WI_CONST32 || i->op == WI_FCONST32 ? i->hi : i[1].u;
    k.k2   = i->op == WI_CONST2 ? i[2].u : 0;
    c      = i->op == WI_CONST2 ? RC_V : i->op <= WI_CONST32 ? RC_G : RC_F;
    wj_done(j, c, wj_use2(j, &k, c, wj_def(j, c, c == RC_G ? X_T0 : V_T0)));
    return true;
}

/**
 * Compile one instruction.
 * @param j (WJit*)
 * @return (void)
 */
static void instruction(WJit* j) {
    if (plain_move(j) || wj_number(j) || wj_control(j))
        return;
    if (j->i->op == WI_SIMD)
        wj_simd(j);
    else if (j->i->op == WI_SIMD_MEM)
        wj_simd_mem(j);
    else if (j->i->op == WI_ATOMIC)
        wj_atomic(j);
    else
        panic("wasm: instruction %u is not compiled", j->i->op);
}

/**
 * Emit what lies behind the function: rare ways, traps and constants.
 * @param j (WJit*)
 * @return (void)
 */
static void finish(WJit* j) {
    Asm* a = &j->a;
    if (j->leaves) {
        bind(a, j->leave);
        wj_leave(j, true);
    }
    for (size_t k = 0; k < j->polls.n; k++) {
        bind(a, j->polls.p[k].at);
        a_imm(a, X_T0, j->f.c->nslots);
        wj_call_stub(j, WS_POLL);
        a_b(a, j->polls.p[k].back);
    }
    if (j->checked) {
        bind(a, j->overflow);
        jump_stub(j, WS_OVERFLOW);
    }
    for (u32 k = 0; k < WTRAP_COUNT; k++) {
        if (!(j->trapped >> k & 1))
            continue;
        bind(a, j->traps[k]);
        a_movz(a, 0, k, 0);
        jump_stub(j, WS_TRAP);
    }
    for (int wide = 1; wide >= 0; wide--) {
        while (j->lits.n && a->code.n % (wide ? 4 : 2))
            ins(a, 0);
        for (size_t k = 0; k < j->lits.n; k++) {
            const WLit* l = &j->lits.p[k];
            if (l->wide != wide)
                continue;
            bind(a, l->at);
            ins(a, (u32)l->k);
            ins(a, (u32)(l->k >> 32));
            if (wide) {
                ins(a, (u32)l->k2);
                ins(a, (u32)(l->k2 >> 32));
            }
        }
    }
}

/**
 * Fill in the distances of all branches; false when one is out of reach or an immediate was.
 * @param a (Asm*)
 * @return (bool)
 */
bool wjit_resolve(Asm* a) {
    for (size_t i = 0; i < a->fixups.n; i++) {
        Fixup f = a->fixups.p[i];
        i64 d   = (i64)a->labels.p[f.to] - f.at;
        if (f.kind == 26)
            a->code.p[f.at] |= (u32)d & 0x3FFFFFF;
        else if (f.kind == 32)
            a->code.p[f.at] = (u32)(((i64)a->labels.p[f.to] - a->code.p[f.at]) * 4);
        else if (d < 1 << 18 && d >= -(1 << 18))
            a->code.p[f.at] |= ((u32)d & 0x7FFFF) << 5;
        else
            return false;
    }
    return !a->unfit;
}

/**
 * Forget the function before.
 * @param j (WJit*)
 * @return (void)
 */
static void reset(WJit* j) {
    j->a.code.n = j->a.labels.n = j->a.fixups.n = 0;
    j->a.unfit                                  = false;
    j->fixes.n = j->sites.n = j->lits.n = j->polls.n = 0;
    j->ref = j->save = j->trapped = 0;
    j->framed = j->checked = j->leaves = j->flags = false;
    j->addr_web                                   = WEB_NONE;
}

/**
 * Copy the finished code out of the buffers that the next function uses.
 * @param j (WJit*)
 * @param o (WObj*)
 * @return (void)
 */
static void hand_over(WJit* j, WObj* o) {
    const WCode* c = j->f.c;
    *o       = (WObj){.n = (u32)j->a.code.n, .nfixes = (u32)j->fixes.n, .nsites = (u32)j->sites.n};
    o->code  = xreallocarray(NULL, o->n, 4);
    o->fixes = xreallocarray(NULL, o->nfixes + 1, sizeof *o->fixes);
    o->sites = xreallocarray(NULL, o->nsites + 1, sizeof *o->sites);
    o->lands = xreallocarray(NULL, c->nhandlers + 1, 4);
    memcpy(o->code, j->a.code.p, (size_t)o->n * 4);
    if (o->nfixes)
        memcpy(o->fixes, j->fixes.p, o->nfixes * sizeof *o->fixes);
    if (o->nsites)
        memcpy(o->sites, j->sites.p, o->nsites * sizeof *o->sites);
    for (u32 k = 0; k < c->nhandlers; k++)
        o->lands[k] = c->handlers[k].tag == WCATCH_DELEGATE
                          ? 0
                          : j->a.labels.p[j->labels.p[j->block_at.p[c->handlers[k].target]]];
}

/**
 * Emit the code of the function whose webs have their places; false when a jump does not reach.
 * @param j (WJit*)
 * @param far (bool) take jumps that always do
 * @return (bool)
 */
static bool emit(WJit* j, bool far) {
    const WFlow* f = &j->f;
    const WCode* c = f->c;
    reset(j);
    j->a.far    = far;
    j->leave    = label_new(&j->a);
    j->overflow = label_new(&j->a);
    for (u32 b = 0; b < f->blocks.n; b++) {
        j->labels.p[b]                      = label_new(&j->a);
        j->block_at.p[f->blocks.p[b].start] = b;
    }
    wj_enter(j);
    for (u32 b = 0; b < f->blocks.n; b++) {
        j->addr_web = WEB_NONE;
        j->flags    = false;
        bind(&j->a, j->labels.p[b]);
        if (f->blocks.p[b].loops) {
            Label late = label_new(&j->a), back = label_new(&j->a);
            a_subsi(&j->a, 0, X_TICKS, X_TICKS, 1);
            a_bcc(&j->a, CC_MI, late);
            bind(&j->a, back);
            vec_push(&j->polls, ((WLate){late, back}));
        }
        for (j->pc = f->blocks.p[b].start; j->pc < f->blocks.p[b].end; j->pc += wflow_len(j->i)) {
            j->i = &c->ins[j->pc];
            instruction(j);
        }
    }
    finish(j);
    return wjit_resolve(&j->a);
}

/**
 * Compile a function.
 * @param j (WJit*)
 * @param m (const WModule*)
 * @param func (u32)
 * @param c (const WCode*)
 * @param o (WObj*)
 * @return (bool) false: it is too large
 */
bool wjit_compile(WJit* j, const WModule* m, u32 func, const WCode* c, WObj* o) {
    if (!wflow_build(&j->f, m, m->funcs[func], c))
        return false;
    vec_reserve(&j->labels, j->f.blocks.n);
    vec_reserve(&j->block_at, c->nins + 1);
    if (!emit(j, false) && !emit(j, true))
        return false;
    hand_over(j, o);
    return true;
}

/**
 * Free the buffers.
 * @param j (WJit*)
 * @return (void)
 */
void wjit_free(WJit* j) {
    wflow_free(&j->f);
    vec_free(&j->a.code);
    vec_free(&j->a.labels);
    vec_free(&j->a.fixups);
    vec_free(&j->labels);
    vec_free(&j->block_at);
    vec_free(&j->fixes);
    vec_free(&j->sites);
    vec_free(&j->lits);
    vec_free(&j->polls);
    vec_free(&j->moves);
}
#endif
