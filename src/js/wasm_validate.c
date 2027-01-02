#include "wasm_fn.h"

#define FAIL(...) wdec_fail(f->d, __VA_ARGS__)
#define TOP_CTL (&vec_last(&f->ctl))

static const u8 g_single[] = {WT_I32,  WT_I64,     WT_F32,       WT_F64,
                              WT_V128, WT_FUNCREF, WT_EXTERNREF, WT_EXNREF};

typedef struct WNum {
    u8 in, n, out;
    u16 op;
} WNum;

// clang-format off
#define I WT_I32
#define L WT_I64
#define F WT_F32
#define D WT_F64
static const WNum g_num[] = {
    {I,1,I,WI_I32_EQ}, {I,2,I,WI_I32_EQ}, {I,2,I,WI_I32_NE}, {I,2,I,WI_I32_LT_S}, {I,2,I,WI_I32_LT_U}, {I,2,I,WI_I32_GT_S}, {I,2,I,WI_I32_GT_U},
    {I,2,I,WI_I32_LE_S}, {I,2,I,WI_I32_LE_U}, {I,2,I,WI_I32_GE_S}, {I,2,I,WI_I32_GE_U},
    {L,1,I,WI_I64_EQ}, {L,2,I,WI_I64_EQ}, {L,2,I,WI_I64_NE}, {L,2,I,WI_I64_LT_S}, {L,2,I,WI_I64_LT_U}, {L,2,I,WI_I64_GT_S}, {L,2,I,WI_I64_GT_U},
    {L,2,I,WI_I64_LE_S}, {L,2,I,WI_I64_LE_U}, {L,2,I,WI_I64_GE_S}, {L,2,I,WI_I64_GE_U},
    {F,2,I,WI_F32_EQ}, {F,2,I,WI_F32_NE}, {F,2,I,WI_F32_LT}, {F,2,I,WI_F32_GT}, {F,2,I,WI_F32_LE}, {F,2,I,WI_F32_GE},
    {D,2,I,WI_F64_EQ}, {D,2,I,WI_F64_NE}, {D,2,I,WI_F64_LT}, {D,2,I,WI_F64_GT}, {D,2,I,WI_F64_LE}, {D,2,I,WI_F64_GE},
    {I,1,I,WI_I32_CLZ}, {I,1,I,WI_I32_CTZ}, {I,1,I,WI_I32_POPCNT}, {I,2,I,WI_I32_ADD}, {I,2,I,WI_I32_SUB}, {I,2,I,WI_I32_MUL},
    {I,2,I,WI_I32_DIV_S}, {I,2,I,WI_I32_DIV_U}, {I,2,I,WI_I32_REM_S}, {I,2,I,WI_I32_REM_U}, {I,2,I,WI_I32_AND}, {I,2,I,WI_I32_OR}, {I,2,I,WI_I32_XOR},
    {I,2,I,WI_I32_SHL}, {I,2,I,WI_I32_SHR_S}, {I,2,I,WI_I32_SHR_U}, {I,2,I,WI_I32_ROTL}, {I,2,I,WI_I32_ROTR},
    {L,1,L,WI_I64_CLZ}, {L,1,L,WI_I64_CTZ}, {L,1,L,WI_I64_POPCNT}, {L,2,L,WI_I64_ADD}, {L,2,L,WI_I64_SUB}, {L,2,L,WI_I64_MUL},
    {L,2,L,WI_I64_DIV_S}, {L,2,L,WI_I64_DIV_U}, {L,2,L,WI_I64_REM_S}, {L,2,L,WI_I64_REM_U}, {L,2,L,WI_I64_AND}, {L,2,L,WI_I64_OR}, {L,2,L,WI_I64_XOR},
    {L,2,L,WI_I64_SHL}, {L,2,L,WI_I64_SHR_S}, {L,2,L,WI_I64_SHR_U}, {L,2,L,WI_I64_ROTL}, {L,2,L,WI_I64_ROTR},
    {F,1,F,WI_F32_ABS}, {F,1,F,WI_F32_NEG}, {F,1,F,WI_F32_CEIL}, {F,1,F,WI_F32_FLOOR}, {F,1,F,WI_F32_TRUNC}, {F,1,F,WI_F32_NEAREST}, {F,1,F,WI_F32_SQRT},
    {F,2,F,WI_F32_ADD}, {F,2,F,WI_F32_SUB}, {F,2,F,WI_F32_MUL}, {F,2,F,WI_F32_DIV}, {F,2,F,WI_F32_MIN}, {F,2,F,WI_F32_MAX}, {F,2,F,WI_F32_COPYSIGN},
    {D,1,D,WI_F64_ABS}, {D,1,D,WI_F64_NEG}, {D,1,D,WI_F64_CEIL}, {D,1,D,WI_F64_FLOOR}, {D,1,D,WI_F64_TRUNC}, {D,1,D,WI_F64_NEAREST}, {D,1,D,WI_F64_SQRT},
    {D,2,D,WI_F64_ADD}, {D,2,D,WI_F64_SUB}, {D,2,D,WI_F64_MUL}, {D,2,D,WI_F64_DIV}, {D,2,D,WI_F64_MIN}, {D,2,D,WI_F64_MAX}, {D,2,D,WI_F64_COPYSIGN},
    {L,1,I,WI_WRAP}, {F,1,I,WI_I32_TRUNC_F32_S}, {F,1,I,WI_I32_TRUNC_F32_U}, {D,1,I,WI_I32_TRUNC_F64_S}, {D,1,I,WI_I32_TRUNC_F64_U},
    {I,1,L,WI_I64_EXT32}, {I,1,L,WI_MOV}, {F,1,L,WI_I64_TRUNC_F32_S}, {F,1,L,WI_I64_TRUNC_F32_U}, {D,1,L,WI_I64_TRUNC_F64_S}, {D,1,L,WI_I64_TRUNC_F64_U},
    {I,1,F,WI_F32_I32_S}, {I,1,F,WI_F32_I32_U}, {L,1,F,WI_F32_I64_S}, {L,1,F,WI_F32_I64_U}, {D,1,F,WI_F32_F64},
    {I,1,D,WI_F64_I32_S}, {I,1,D,WI_F64_I32_U}, {L,1,D,WI_F64_I64_S}, {L,1,D,WI_F64_I64_U}, {F,1,D,WI_F64_F32},
    {F,1,I,WI_MOV}, {D,1,L,WI_MOV}, {I,1,F,WI_MOV}, {L,1,D,WI_MOV},
    {I,1,I,WI_I32_EXT8}, {I,1,I,WI_I32_EXT16}, {L,1,L,WI_I64_EXT8}, {L,1,L,WI_I64_EXT16}, {L,1,L,WI_I64_EXT32},
};

static const WNum g_sat[] = {
    {F,1,I,WI_I32_SAT_F32_S}, {F,1,I,WI_I32_SAT_F32_U}, {D,1,I,WI_I32_SAT_F64_S}, {D,1,I,WI_I32_SAT_F64_U},
    {F,1,L,WI_I64_SAT_F32_S}, {F,1,L,WI_I64_SAT_F32_U}, {D,1,L,WI_I64_SAT_F64_S}, {D,1,L,WI_I64_SAT_F64_U},
};

static const struct { u8 type, align; u16 op; } g_mem[] = {
    {I,2,WI_LOAD32_U}, {L,3,WI_LOAD64}, {F,2,WI_FLOAD32}, {D,3,WI_FLOAD64},
    {I,0,WI_I32_LOAD8_S}, {I,0,WI_LOAD8_U}, {I,1,WI_I32_LOAD16_S}, {I,1,WI_LOAD16_U},
    {L,0,WI_I64_LOAD8_S}, {L,0,WI_LOAD8_U}, {L,1,WI_I64_LOAD16_S}, {L,1,WI_LOAD16_U}, {L,2,WI_I64_LOAD32_S}, {L,2,WI_LOAD32_U},
    {I,2,WI_STORE32}, {L,3,WI_STORE64}, {F,2,WI_FSTORE32}, {D,3,WI_FSTORE64},
    {I,0,WI_STORE8}, {I,1,WI_STORE16}, {L,0,WI_STORE8}, {L,1,WI_STORE16}, {L,2,WI_STORE32},
};
#undef I
#undef L
#undef F
#undef D
// clang-format on

/**
 * Pop an operand of type want; WT_ANY takes any.
 * @param f (WFn*)
 * @param want (u8)
 * @return (WOpnd)
 */
static WOpnd pop(WFn* f, u8 want) {
    WCtl* c = TOP_CTL;
    if (f->st.n == c->height) {
        if (!c->unreachable)
            FAIL("not enough arguments on the stack (need more, got 0)");
        return (WOpnd){.type = want, .slot = (u16)f->sp};
    }
    WOpnd o = we_pop(f);
    if (o.type != want && want != WT_ANY && o.type != WT_ANY)
        FAIL("type error: expected type %s, found type %s", wasm_type_name(want),
             wasm_type_name(o.type));
    return o;
}

/**
 * Pop n operands of the given types, the last one first.
 * @param f (WFn*)
 * @param types (const u8*)
 * @param n (u32)
 * @return (void)
 */
static void pop_all(WFn* f, const u8* types, u32 n) {
    while (n)
        pop(f, types[--n]);
}

/**
 * Push n operands that are in their slots.
 * @param f (WFn*)
 * @param types (const u8*)
 * @param n (u32)
 * @return (void)
 */
static void push_all(WFn* f, const u8* types, u32 n) {
    for (u32 i = 0; i < n; i++)
        we_push(f, types[i]);
}

/**
 * Check that the top operands have the given types and leave them there, typed.
 * @param f (WFn*)
 * @param types (const u8*)
 * @param n (u32)
 * @return (void)
 */
static void expect(WFn* f, const u8* types, u32 n) {
    WCtl* c = TOP_CTL;
    if (!c->unreachable) {
        if (f->st.n - c->height < n)
            FAIL("expected %u elements on the stack, found %zu", n, f->st.n - c->height);
        for (u32 i = 0; i < n; i++) {
            u8 t = f->st.p[f->st.n - n + i].type;
            if (t != types[i])
                FAIL("type error in branch[%u] (expected %s, got %s)", i, wasm_type_name(types[i]),
                     wasm_type_name(t));
        }
        return;
    }
    pop_all(f, types, n);
    push_all(f, types, n);
}

/**
 * The rest of the block cannot be reached: drop its operands and stop emitting.
 * @param f (WFn*)
 * @return (void)
 */
static void set_unreachable(WFn* f) {
    WCtl* c = TOP_CTL;
    while (f->st.n > c->height)
        we_pop(f);
    c->unreachable = true;
    f->dead        = true;
    f->last        = -1;
}

/**
 * Read a block type into c.
 * @param f (WFn*)
 * @param c (WCtl*)
 * @return (void)
 */
static void block_type(WFn* f, WCtl* c) {
    WDec* d = f->d;
    i64 t   = wdec_i33(d);
    if (t == -64)
        return;
    if (t >= 0) {
        if (t >= d->m->ntypes)
            FAIL("block type index %lld is not a signature definition", (long long)t);
        const WSig* s = &d->m->types[t];
        c->pt         = s->params;
        c->np         = s->np;
        c->rt         = s->results;
        c->nr         = s->nr;
        return;
    }
    const u8* p = t >= -64 ? memchr(g_single, (int)(t & 0x7F), sizeof g_single) : NULL;
    if (!p)
        FAIL("invalid block type");
    c->rt = p;
    c->nr = 1;
}

/**
 * Enter a block whose type is in c: its parameters move from outside to inside.
 * @param f (WFn*)
 * @param c (WCtl)
 * @return (void)
 */
static void enter(WFn* f, WCtl c) {
    if (f->ctl.n > 100000)
        FAIL("blocks are nested too deeply");
    pop_all(f, c.pt, c.np);
    c.dead_entry = f->dead;
    c.height     = (u32)f->st.n;
    c.sp         = f->sp;
    c.chain = c.hchain = c.else_at = -1;
    c.start                        = (u32)f->out.n;
    c.label                        = (i32)f->out.n;
    bool is_try                    = c.kind == WB_TRY || c.kind == WB_TRY_TABLE;
    c.seq                          = f->ntry += is_try;
    if (c.kind == WB_TRY) {
        for (u32 i = c.np, at = c.sp + wasm_slots(c.pt, c.np); i--;) {
            at -= wasm_width(c.pt[i]);
            we_move(f, c.pt[i], at + 1, at);
        }
        f->max_sp = MAX(f->max_sp, ++f->sp);
    }
    vec_push(&f->ctl, c);
    push_all(f, c.pt, c.np);
}

/**
 * Read the label of a branch.
 * @param f (WFn*)
 * @return (WCtl*)
 */
static WCtl* label(WFn* f) {
    u32 n = wdec_u32(f->d);
    if (n >= f->ctl.n)
        FAIL("invalid branch depth: %u", n);
    return &f->ctl.p[f->ctl.n - 1 - n];
}

/**
 * Bind what goes to the end of block c, and let handlers that end up there find their label.
 * @param f (WFn*)
 * @param c (WCtl*)
 * @return (void)
 */
static void bind_end(WFn* f, WCtl* c) {
    we_bind(f, &c->chain);
    for (i32 h = c->hchain; h >= 0;) {
        i32 next          = (i32)f->hs.p[h].target;
        f->hs.p[h].target = (u32)f->out.n;
        h                 = next;
    }
}

/**
 * Read the catch clauses of a try_table; they wait in pend until the block ends.
 * @param f (WFn*)
 * @return (void)
 */
static void catch_clauses(WFn* f) {
    WDec* d = f->d;
    u32 n   = wdec_u32(d);
    if (n > (size_t)(d->end - d->p))
        FAIL("too many catch clauses");
    for (u32 i = 0; i < n; i++) {
        WPend p = {.h = {.tag = WCATCH_ALL, .save = WNO_SLOT}};
        u8 kind = wdec_u8(d);
        u32 np  = 0;
        if (kind > 3)
            FAIL("invalid catch kind in try table");
        const u8* pt = NULL;
        if (kind < 2) {
            p.h.tag = wdec_u32(d);
            if (p.h.tag >= d->m->ntags)
                FAIL("Invalid tag index: %u", p.h.tag);
            pt = d->m->tags[p.h.tag]->params;
            np = d->m->tags[p.h.tag]->np;
        }
        p.h.ref = kind & 1;
        WCtl* c = label(f);
        u32 want;
        const u8* lt = we_label(c, &want);
        if (want != np + p.h.ref || (np && memcmp(lt, pt, np)) || (p.h.ref && lt[np] != WT_EXNREF))
            FAIL("catch clause does not match the types of its label");
        p.h.dst = (u16)c->sp;
        p.ctl   = (u32)(c - f->ctl.p);
        vec_push(&f->pend, p);
    }
}

/**
 * Begin block, loop, if, try or try_table.
 * @param f (WFn*)
 * @param op (u8)
 * @return (void)
 */
static void begin(WFn* f, u8 op) {
    static const u8 kinds[] = {WB_BLOCK, WB_LOOP, WB_IF, 0, WB_TRY};
    WCtl c                  = {.kind = op == 0x1F ? WB_TRY_TABLE : kinds[op - 2]};
    block_type(f, &c);
    c.pend = (u32)f->pend.n;
    if (c.kind == WB_TRY_TABLE)
        catch_clauses(f);
    i32 skip = -1;
    if (c.kind == WB_IF) {
        WOpnd cond = pop(f, WT_I32);
        if (f->lazy) {
            u16 r = we_use(f, &cond);
            we_flush(f, (u32)f->st.n);
            cond = (WOpnd){.type = WT_I32, .kind = WO_SLOT, .slot = r};
        }
        skip = we_cond(f, &cond, false);
    } else {
        we_flush(f, (u32)f->st.n);
        f->last = -1;
    }
    enter(f, c);
    if (c.kind == WB_IF && skip >= 0) {
        f->out.p[skip].d = -1;
        TOP_CTL->else_at = skip;
    }
}

/**
 * Check that the block ends with exactly its results, and put them into its first slots.
 * @param f (WFn*)
 * @param c (WCtl*)
 * @return (void)
 */
static void finish_arm(WFn* f, WCtl* c) {
    expect(f, c->rt, c->nr);
    if (f->st.n - c->height != c->nr)
        FAIL("expected %u elements on the stack for fallthru, found %zu", c->nr,
             f->st.n - c->height);
    we_settle(f, c, c->rt, c->nr);
}

/**
 * Drop what is left of the operands of block c and start its next arm.
 * @param f (WFn*)
 * @param c (WCtl*)
 * @return (void)
 */
static void next_arm(WFn* f, WCtl* c) {
    while (f->st.n > c->height)
        we_pop(f);
    f->sp          = c->sp;
    c->unreachable = false;
    f->dead        = c->dead_entry;
    f->last        = -1;
}

/**
 * else: the first arm jumps over the second one.
 * @param f (WFn*)
 * @return (void)
 */
static void op_else(WFn* f) {
    WCtl* c = TOP_CTL;
    if (c->kind != WB_IF)
        FAIL("else does not match an if");
    finish_arm(f, c);
    we_link(f, c, we_emit(f, WI_BR, 0, 0, 0));
    next_arm(f, c);
    we_bind(f, &c->else_at);
    c->kind = WB_ELSE;
    push_all(f, c->pt, c->np);
}

/**
 * End the protected part of a legacy try; returns where it ended.
 * @param f (WFn*)
 * @param c (WCtl*)
 * @return (void)
 */
static void end_arm_of_try(WFn* f, WCtl* c) {
    if (c->kind != WB_TRY && c->kind != WB_CATCH)
        FAIL("catch does not match a try");
    if (c->kind == WB_TRY)
        c->body_end = (u32)f->out.n;
    finish_arm(f, c);
    we_link(f, c, we_emit(f, WI_BR, 0, 0, 0));
    next_arm(f, c);
    f->sp = c->sp + 1;
}

/**
 * catch and catch_all of a legacy try.
 * @param f (WFn*)
 * @param all (bool)
 * @return (void)
 */
static void op_catch(WFn* f, bool all) {
    WCtl* c = TOP_CTL;
    u32 tag = WCATCH_ALL;
    if (!all) {
        tag = wdec_u32(f->d);
        if (tag >= f->d->m->ntags)
            FAIL("Invalid tag index: %u", tag);
    }
    end_arm_of_try(f, c);
    c->kind    = all ? WB_CATCH_ALL : WB_CATCH;
    WHandler h = {.start  = c->start,
                  .end    = c->body_end,
                  .tag    = tag,
                  .target = (u32)f->out.n,
                  .dst    = (u16)f->sp,
                  .save   = (u16)c->sp,
                  .seq    = c->seq};
    if (!f->dead)
        vec_push(&f->hs, h);
    if (!all)
        push_all(f, f->d->m->tags[tag]->params, f->d->m->tags[tag]->np);
}

/**
 * Leave the innermost block: its results become operands outside.
 * @param f (WFn*)
 * @return (void)
 */
static void leave(WFn* f) {
    WCtl c = vec_pop(&f->ctl);
    while (f->st.n > c.height)
        we_pop(f);
    f->sp   = c.sp;
    f->dead = c.dead_entry;
    bind_end(f, &c);
    push_all(f, c.rt, c.nr);
}

/**
 * delegate: exceptions of the try go to the handlers around a label.
 * @param f (WFn*)
 * @return (void)
 */
static void op_delegate(WFn* f) {
    WCtl* c = TOP_CTL;
    if (c->kind != WB_TRY)
        FAIL("delegate does not match a try");
    u32 depth = wdec_u32(f->d);
    if (depth >= f->ctl.n - 1)
        FAIL("invalid branch depth: %u", depth);
    WCtl* to   = &f->ctl.p[f->ctl.n - 2 - depth];
    WHandler h = {.start  = c->start,
                  .end    = (u32)f->out.n,
                  .tag    = WCATCH_DELEGATE,
                  .target = to->kind == WB_FUNC ? 0 : to->seq,
                  .seq    = c->seq};
    finish_arm(f, c);
    if (!c->dead_entry)
        vec_push(&f->hs, h);
    leave(f);
}

/**
 * Move the catch clauses of a try_table that ends to the handlers of the function.
 * @param f (WFn*)
 * @param c (const WCtl*)
 * @return (void)
 */
static void end_try_table(WFn* f, const WCtl* c) {
    for (size_t i = c->pend; i < f->pend.n; i++) {
        WHandler h = f->pend.p[i].h;
        WCtl* to   = &f->ctl.p[f->pend.p[i].ctl];
        h.start    = c->start;
        h.end      = (u32)f->out.n;
        h.seq      = c->seq;
        if (c->dead_entry)
            break;
        if (to->kind == WB_LOOP) {
            h.target = (u32)to->label;
        } else {
            h.target   = (u32)to->hchain;
            to->hchain = (i32)f->hs.n;
        }
        vec_push(&f->hs, h);
    }
    f->pend.n = c->pend;
}

/**
 * end of a block, or of the function.
 * @param f (WFn*)
 * @return (bool)
 */
static bool op_end(WFn* f) {
    WCtl* c = TOP_CTL;
    if (c->kind == WB_IF && (c->np != c->nr || (c->np && memcmp(c->pt, c->rt, c->np))))
        FAIL("type error in fallthru: if without else needs equal parameters and results");
    if (c->kind == WB_TRY_TABLE)
        end_try_table(f, c);
    if (c->kind == WB_FUNC) {
        expect(f, c->rt, c->nr);
        if (f->st.n != c->nr)
            FAIL("expected %u elements on the stack for fallthru, found %zu", c->nr, f->st.n);
        if (c->hchain < 0) {
            we_return(f, c);
            return true;
        }
        we_settle(f, c, c->rt, c->nr);
        bind_end(f, c);
        f->dead = false;
        f->sp   = c->sp + wasm_slots(c->rt, c->nr);
        we_return(f, c);
        return true;
    }
    finish_arm(f, c);
    i32 else_at = c->else_at;
    leave(f);
    if (else_at >= 0)
        we_bind(f, &else_at);
    return false;
}

/**
 * br_if.
 * @param f (WFn*)
 * @return (void)
 */
static void op_br_if(WFn* f) {
    WOpnd cond = pop(f, WT_I32);
    WCtl* c    = label(f);
    u32 n;
    const u8* types = we_label(c, &n);
    expect(f, types, n);
    if (f->dead)
        return;
    if (n && f->lazy) {
        u16 r = we_use(f, &cond);
        we_flush(f, n);
        cond = (WOpnd){.type = WT_I32, .kind = WO_SLOT, .slot = r};
    }
    if (c->kind != WB_FUNC && (!n || f->sp - wasm_slots(types, n) == c->sp)) {
        we_link(f, c, (u32)we_cond(f, &cond, true));
        return;
    }
    i32 over         = we_cond(f, &cond, false);
    f->out.p[over].d = -1;
    we_branch(f, c);
    we_bind(f, &over);
}

/**
 * Check the operands of a br_table in unreachable code.
 * @param f (WFn*)
 * @param types (const u8*)
 * @param n (u32)
 * @return (void)
 */
static void expect_dead(WFn* f, const u8* types, u32 n) {
    u32 have = MIN(n, (u32)(f->st.n - TOP_CTL->height));
    for (u32 i = 1; i <= have; i++) {
        u8 t = f->st.p[f->st.n - i].type;
        if (t != types[n - i] && t != WT_ANY)
            FAIL("type error in branch[%u] (expected %s, got %s)", n - i,
                 wasm_type_name(types[n - i]), wasm_type_name(t));
    }
}

/**
 * br_table. Labels with values get a stub that moves them.
 * @param f (WFn*)
 * @return (void)
 */
static void op_br_table(WFn* f) {
    WDec* d    = f->d;
    WOpnd idx  = pop(f, WT_I32);
    u32 n      = wdec_u32(d);
    u32 arity0 = 0;
    if (n >= (size_t)(d->end - d->p) || n > 65520)
        FAIL("invalid table count (> max br_table size): %u", n);
    u16 r = f->dead ? 0 : we_use(f, &idx);
    if (!f->dead)
        we_flush(f, (u32)f->st.n);
    u32 at = we_emit(f, WI_BR_TABLE, 0, r, n);
    for (u32 i = 0; i <= n; i++)
        we_word(f, 0);
    for (u32 i = 0; i <= n; i++) {
        WCtl* c = label(f);
        u32 k;
        const u8* types = we_label(c, &k);
        if (!i)
            arity0 = k;
        if (k != arity0)
            FAIL("br_table: label arity inconsistent with previous %u", arity0);
        if (TOP_CTL->unreachable)
            expect_dead(f, types, k);
        else
            expect(f, types, k);
        if (f->dead)
            continue;
        if (!k && c->kind != WB_FUNC) {
            we_link(f, c, at + 1 + i);
            continue;
        }
        f->out.p[at + 1 + i].d = (i32)(f->out.n - (at + 1 + i));
        we_branch(f, c);
    }
    set_unreachable(f);
}

/**
 * Put the arguments of a call into place and exchange them for the results.
 * @param f (WFn*)
 * @param s (const WSig*)
 * @return (u32)
 */
static u32 call_args(WFn* f, const WSig* s) {
    expect(f, s->params, s->np);
    we_flush(f, s->np);
    u32 base = f->sp - s->pslots;
    if (base + s->rslots > f->max_sp)
        f->max_sp = base + s->rslots;
    return base;
}

/**
 * Finish a call instruction: results replace arguments, or a tail call ends the block.
 * @param f (WFn*)
 * @param s (const WSig*)
 * @param tail (bool)
 * @return (void)
 */
static void call_done(WFn* f, const WSig* s, bool tail) {
    if (tail) {
        const WCtl* fn = &f->ctl.p[0];
        if (s->nr != fn->nr || (s->nr && memcmp(s->results, fn->rt, s->nr)))
            FAIL("tail call type error");
        set_unreachable(f);
        return;
    }
    pop_all(f, s->params, s->np);
    push_all(f, s->results, s->nr);
}

/**
 * call and return_call.
 * @param f (WFn*)
 * @param tail (bool)
 * @return (void)
 */
static void op_call(WFn* f, bool tail) {
    WModule* m = f->d->m;
    u32 i      = wdec_u32(f->d);
    if (i >= m->nfuncs)
        FAIL("function index #%u is out of bounds", i);
    const WSig* s = m->funcs[i];
    u32 base      = call_args(f, s);
    bool own      = i >= m->ifuncs;
    u32 at        = we_emit(f, tail ? WI_TAIL_CALL : own ? WI_CALL : WI_CALL_IMPORT, base, 0, 0);
    if (!f->dead)
        f->out.p[at].d = (i32)(own && !tail ? i - m->ifuncs : i);
    call_done(f, s, tail);
}

/**
 * call_indirect and return_call_indirect.
 * @param f (WFn*)
 * @param tail (bool)
 * @return (void)
 */
static void op_call_indirect(WFn* f, bool tail) {
    WModule* m = f->d->m;
    u32 ti     = wdec_u32(f->d);
    u32 table  = wdec_u32(f->d);
    if (ti >= m->ntypes)
        FAIL("no signature at index %u (%u types)", ti, m->ntypes);
    if (table >= m->ntables)
        FAIL("table index %u out of range", table);
    if (m->tables[table].type != WT_FUNCREF)
        FAIL("call_indirect: immediate table #%u is not of function type", table);
    const WSig* s = &m->types[ti];
    WOpnd idx     = pop(f, WT_I32);
    u16 r         = f->dead ? 0 : we_use(f, &idx);
    u32 base      = call_args(f, s);
    we_emit(f, tail ? WI_TAIL_INDIRECT : WI_CALL_INDIRECT, base, table, r);
    we_word(f, s->canon | (u64)ti << 32);
    call_done(f, s, tail);
}

/**
 * Read the index of a local.
 * @param f (WFn*)
 * @return (u32)
 */
static u32 local_index(WFn* f) {
    u32 i = wdec_u32(f->d);
    if (i >= f->lt.n)
        FAIL("invalid local index: %u", i);
    return i;
}

/**
 * local.get, local.set, local.tee, global.get and global.set.
 * @param f (WFn*)
 * @param op (u8)
 * @return (void)
 */
static void op_variable(WFn* f, u8 op) {
    if (op == 0x20) {
        we_push_local(f, local_index(f));
        return;
    }
    if (op <= 0x22) {
        u32 i   = local_index(f);
        WOpnd o = pop(f, f->lt.p[i]);
        we_set_local(f, i, o);
        if (op == 0x22)
            we_push_local(f, i);
        return;
    }
    u32 i = wdec_u32(f->d);
    if (i >= f->d->m->nglobals)
        FAIL("Invalid global index: %u", i);
    WGlobalType t = f->d->m->globals[i].t;
    bool wide     = t.type == WT_V128;
    u32 at;
    if (op == 0x23) {
        we_op(f, wide ? WI_GLOBAL_GET2 : WI_GLOBAL_GET, t.type, 0, 0);
        at = (u32)f->out.n - 1;
    } else {
        if (!t.mut)
            FAIL("immutable global #%u cannot be assigned", i);
        WOpnd o = pop(f, t.type);
        at = f->dead ? 0 : we_emit(f, wide ? WI_GLOBAL_SET2 : WI_GLOBAL_SET, we_use(f, &o), 0, 0);
    }
    if (!f->dead)
        f->out.p[at].d = (i32)i;
}

/**
 * select, with or without a type.
 * @param f (WFn*)
 * @param typed (bool)
 * @return (void)
 */
static void op_select(WFn* f, bool typed) {
    u8 want = WT_ANY;
    if (typed) {
        if (wdec_u32(f->d) != 1)
            FAIL("Invalid number of types. Select accepts exactly one type");
        want = wdec_valtype(f->d);
    }
    WOpnd cond = pop(f, WT_I32), b = pop(f, want), a = pop(f, want);
    u8 t = want ? want : a.type ? a.type : b.type;
    if (a.type && b.type && a.type != b.type)
        FAIL("type error in select: %s and %s", wasm_type_name(a.type), wasm_type_name(b.type));
    if (!typed && wasm_is_ref(t))
        FAIL("select without type is restricted to number and simd types");
    if (f->dead) {
        we_push(f, t);
        return;
    }
    u16 rc = we_use(f, &cond), rb = we_use(f, &b), ra = we_use(f, &a);
    we_op(f, t == WT_V128 ? WI_SELECT2 : WI_SELECT, t, ra, rb);
    i32 at = f->last;
    we_word(f, rc | (u64)wasm_is_float(t) << 32);
    f->last = at;
}

/**
 * Does o hold a constant that fits the 16 bits of an immediate form?
 * @param o (const WOpnd*)
 * @param k (i32*)
 * @return (bool)
 */
static bool small_const(const WOpnd* o, i32* k) {
    if (o->kind != WO_CONST)
        return false;
    i64 v = o->type == WT_I32 ? (i32)(u32)o->k : (i64)o->k;
    *k    = (i32)v;
    return v == (i16)v;
}

/**
 * Has the binary operation a form with an immediate, and is it commutative?
 * @param op (u16)
 * @param comm (bool*)
 * @return (bool)
 */
static bool has_imm(u16 op, bool* comm) {
    static const u16 commutative[] = {WI_I32_ADD, WI_I32_MUL, WI_I32_AND, WI_I32_OR,  WI_I32_XOR,
                                      WI_I32_EQ,  WI_I32_NE,  WI_I64_ADD, WI_I64_MUL, WI_I64_AND,
                                      WI_I64_OR,  WI_I64_XOR, WI_I64_EQ,  WI_I64_NE};
    *comm                          = false;
    for (size_t i = 0; i < ARRAY_LEN(commutative); i++)
        *comm |= commutative[i] == op;
    return op < WI_CMP_COUNT || (op >= WI_I32_ADD && op <= WI_I64_ROTR_I);
}

/**
 * Numeric instructions, by table.
 * @param f (WFn*)
 * @param n (WNum)
 * @param eqz (bool)
 * @return (void)
 */
static void op_numeric(WFn* f, WNum n, bool eqz) {
    WOpnd b = n.n == 2 ? pop(f, n.in) : (WOpnd){0};
    WOpnd a = pop(f, n.in);
    if (f->dead) {
        we_push(f, n.out);
        return;
    }
    i32 k;
    bool comm;
    if (eqz) {
        WIns* cmp = f->last >= 0 ? &f->out.p[f->last] : NULL;
        if (cmp && a.kind == WO_SLOT && cmp->a == a.slot && cmp->op < WI_CMP_COUNT) {
            i32 at = f->last;
            cmp->op ^= 2;
            we_push(f, n.out);
            f->last = at;
            return;
        }
        we_op(f, n.op + 1, n.out, we_use(f, &a), 0);
        return;
    }
    if (n.op == WI_MOV) {
        we_retype(f, a, n.out);
        return;
    }
    if (n.n == 1) {
        we_op(f, n.op, n.out, we_use(f, &a), 0);
        return;
    }
    if (has_imm(n.op, &comm)) {
        if (small_const(&b, &k)) {
            we_op(f, n.op + 1, n.out, we_use(f, &a), (u16)k);
            return;
        }
        if (comm && small_const(&a, &k)) {
            we_op(f, n.op + 1, n.out, we_use(f, &b), (u16)k);
            return;
        }
    }
    u16 ra = we_use(f, &a), rb = we_use(f, &b);
    we_op(f, n.op, n.out, ra, rb);
}

/**
 * The type of the addresses of a memory.
 * @param f (const WFn*)
 * @param mem (u32)
 * @return (u8)
 */
static u8 address_of(const WFn* f, u32 mem) { return f->d->m->mems[mem].is64 ? WT_I64 : WT_I32; }

/**
 * Whether an access to a memory needs the instructions for any memory.
 * @param f (const WFn*)
 * @param mem (u32)
 * @return (bool)
 */
static bool is_far(const WFn* f, u32 mem) { return mem || f->d->m->mems[mem].is64; }

typedef struct WMemArg {
    u64 offset;
    u32 mem;
    u8 addr;
    bool far;
} WMemArg;

/**
 * Check a memory index.
 * @param f (WFn*)
 * @param mem (u32)
 * @return (u32)
 */
static u32 known_memory(WFn* f, u32 mem) {
    if (mem >= f->d->m->nmems)
        FAIL("memory index %u exceeds number of declared memories (%u)", mem, f->d->m->nmems);
    return mem;
}

/**
 * Read alignment, memory and offset of a memory access; bit 6 of the alignment says that the
 * memory is named.
 * @param f (WFn*)
 * @param max_align (u32)
 * @param exact (bool) the alignment of an atomic access is the only one allowed
 * @return (WMemArg)
 */
static WMemArg memarg(WFn* f, u32 max_align, bool exact) {
    u32 align  = wdec_u32(f->d);
    bool named = align >= 64 && align < 128;
    if (named)
        align -= 64;
    if (exact && align != max_align)
        FAIL("invalid alignment for atomic operation; expected alignment is %u, actual "
             "alignment is %u",
             max_align, align);
    if (align > max_align)
        FAIL("invalid alignment; expected maximum alignment is %u, actual alignment is %u",
             max_align, align);
    WMemArg a = {.mem = known_memory(f, named ? wdec_u32(f->d) : 0)};
    a.addr    = address_of(f, a.mem);
    a.far     = is_far(f, a.mem);
    a.offset  = wdec_u64(f->d);
    if (a.addr == WT_I32 && a.offset > UINT32_MAX)
        FAIL("memory offset is out of range");
    return a;
}

/**
 * Append the words of a far instruction: the memory and the offset.
 * @param f (WFn*)
 * @param a (WMemArg)
 * @return (void)
 */
static void far_words(WFn* f, WMemArg a) {
    we_word(f, a.mem);
    we_word(f, a.offset);
}

/**
 * The slot that holds the address, with an offset that does not fit the instruction added.
 * @param f (WFn*)
 * @param addr (WOpnd*)
 * @param offset (u32*)
 * @return (u16)
 */
static u16 address(WFn* f, WOpnd* addr, u32* offset) {
    u16 r = we_use(f, addr);
    if (*offset <= UINT16_MAX)
        return r;
    we_emit(f, WI_ADDR, addr->slot, r, 0);
    we_word(f, *offset);
    *offset = 0;
    return addr->slot;
}

/**
 * Loads and stores of numbers.
 * @param f (WFn*)
 * @param op (u8)
 * @return (void)
 */
static void op_memory(WFn* f, u8 op) {
    u8 type   = g_mem[op - 0x28].type;
    WMemArg m = memarg(f, g_mem[op - 0x28].align, false);
    WOp wi    = (WOp)g_mem[op - 0x28].op;
    u32 off   = (u32)m.offset;
    if (op < 0x36) {
        WOpnd addr = pop(f, m.addr);
        if (m.far) {
            we_op(f, WI_FAR_ACCESS, type, f->dead ? 0 : we_use(f, &addr), wi);
            far_words(f, m);
            return;
        }
        u16 r = f->dead ? 0 : address(f, &addr, &off);
        we_op(f, wi, type, r, off);
        return;
    }
    WOpnd v = pop(f, type), addr = pop(f, m.addr);
    if (f->dead)
        return;
    u16 rv = we_use(f, &v);
    if (m.far) {
        we_emit(f, WI_FAR_ACCESS, rv, we_use(f, &addr), wi);
        far_words(f, m);
        return;
    }
    u16 ra = address(f, &addr, &off);
    we_emit(f, wi, rv, ra, off);
}

/**
 * Pop n operands of a rare instruction that works on consecutive slots; returns the first slot.
 * @param f (WFn*)
 * @param types (const u8*)
 * @param n (u32)
 * @return (u32)
 */
static u32 cold_args(WFn* f, const u8* types, u32 n) {
    expect(f, types, n);
    we_flush(f, n);
    pop_all(f, types, n);
    return f->sp;
}

/**
 * Read a table index.
 * @param f (WFn*)
 * @return (u32)
 */
static u32 table_index(WFn* f) {
    u32 i = wdec_u32(f->d);
    if (i >= f->d->m->ntables)
        FAIL("table index %u out of range", i);
    return i;
}

/**
 * table.get and table.set.
 * @param f (WFn*)
 * @param set (bool)
 * @return (void)
 */
static void op_table_access(WFn* f, bool set) {
    u32 t           = table_index(f);
    const u8 args[] = {WT_I32, f->d->m->tables[t].type};
    u32 base        = cold_args(f, args, set ? 2 : 1);
    we_emit(f, set ? WI_TABLE_SET : WI_TABLE_GET, base, t, 0);
    if (!set)
        we_push(f, args[1]);
}

/**
 * Read a data segment index; modules that use them have a data count section.
 * @param f (WFn*)
 * @return (u32)
 */
static u32 data_index(WFn* f) {
    u32 i = wdec_u32(f->d);
    if (!f->d->has_dcount)
        FAIL("data count section required");
    if (i >= f->d->data_count)
        FAIL("invalid data segment index: %u", i);
    return i;
}

/**
 * Read an element segment index.
 * @param f (WFn*)
 * @return (u32)
 */
static u32 elem_index(WFn* f) {
    u32 i = wdec_u32(f->d);
    if (i >= f->d->m->nelems)
        FAIL("invalid element segment index: %u", i);
    return i;
}

/**
 * Read the memory index of an instruction.
 * @param f (WFn*)
 * @return (u32)
 */
static u32 memory_index(WFn* f) { return known_memory(f, wdec_u32(f->d)); }

/**
 * Instructions behind the 0xFC prefix: saturating conversions and bulk operations.
 * @param f (WFn*)
 * @return (void)
 */
static void op_misc(WFn* f) {
    u8 i3[]    = {WT_I32, WT_I32, WT_I32};
    WModule* m = f->d->m;
    u32 sub              = wdec_u32(f->d);
    if (sub < ARRAY_LEN(g_sat)) {
        op_numeric(f, g_sat[sub], false);
        return;
    }
    u32 x = 0, y = 0, z = 0;
    WOp op;
    switch (sub) {
    case 8:
        x     = data_index(f);
        y     = memory_index(f);
        i3[0] = address_of(f, y);
        op    = WI_MEM_INIT;
        break;
    case 9:
        x = data_index(f);
        we_emit(f, WI_DATA_DROP, 0, 0, 0);
        we_word(f, x);
        return;
    case 10:
        y     = memory_index(f);
        z     = memory_index(f);
        i3[0] = address_of(f, y);
        i3[1] = address_of(f, z);
        i3[2] = i3[0] == WT_I64 && i3[1] == WT_I64 ? WT_I64 : WT_I32;
        op    = WI_MEM_COPY;
        break;
    case 11:
        y     = memory_index(f);
        i3[0] = i3[2] = address_of(f, y);
        op            = WI_MEM_FILL;
        break;
    case 12:
        x = elem_index(f);
        y = table_index(f);
        if (m->elems[x].type != m->tables[y].type)
            FAIL("table %u is not a super-type of the element segment %u", y, x);
        op = WI_TABLE_INIT;
        break;
    case 13:
        x = elem_index(f);
        we_emit(f, WI_ELEM_DROP, 0, 0, 0);
        we_word(f, x);
        return;
    case 14:
        y = table_index(f);
        x = table_index(f);
        if (m->tables[x].type != m->tables[y].type)
            FAIL("table %u is not a super-type of %u", y, x);
        op = WI_TABLE_COPY;
        break;
    case 15:
    case 17: {
        y               = table_index(f);
        const u8 grow[] = {m->tables[y].type, WT_I32};
        const u8 fill[] = {WT_I32, m->tables[y].type, WT_I32};
        bool g          = sub == 15;
        u32 base        = cold_args(f, g ? grow : fill, g ? 2 : 3);
        we_emit(f, g ? WI_TABLE_GROW : WI_TABLE_FILL, base, y, 0);
        if (g)
            we_push(f, WT_I32);
        return;
    }
    case 16:
        we_op(f, WI_TABLE_SIZE, WT_I32, table_index(f), 0);
        return;
    default:
        FAIL("invalid numeric opcode 0xfc%02x", sub);
    }
    we_emit(f, op, cold_args(f, i3, 3), y, z);
    we_word(f, x);
}

/**
 * throw: the values of the tag become an exception.
 * @param f (WFn*)
 * @return (void)
 */
static void op_throw(WFn* f) {
    u32 tag = wdec_u32(f->d);
    if (tag >= f->d->m->ntags)
        FAIL("Invalid tag index: %u", tag);
    const WSig* s = f->d->m->tags[tag];
    u32 base      = cold_args(f, s->params, s->np);
    u32 at        = we_emit(f, WI_THROW, base, 0, 0);
    if (!f->dead)
        f->out.p[at].d = (i32)tag;
    set_unreachable(f);
}

/**
 * rethrow: only inside the catch part of the try that the label names.
 * @param f (WFn*)
 * @return (void)
 */
static void op_rethrow(WFn* f) {
    WCtl* c = label(f);
    if (c->kind != WB_CATCH && c->kind != WB_CATCH_ALL)
        FAIL("rethrow not targeting catch or catch-all");
    we_emit(f, WI_THROW_REF, 0, c->sp, 0);
    set_unreachable(f);
}

/**
 * References: ref.null, ref.is_null, ref.func.
 * @param f (WFn*)
 * @param op (u8)
 * @return (void)
 */
static void op_reference(WFn* f, u8 op) {
    if (op == 0xD0) {
        we_push_const(f, wdec_reftype(f->d), JS_NULL);
        return;
    }
    if (op == 0xD1) {
        WOpnd o = pop(f, WT_ANY);
        if (o.type && !wasm_is_ref(o.type))
            FAIL("ref.is_null[0] expected reference type, found %s", wasm_type_name(o.type));
        u16 r = f->dead ? 0 : we_use(f, &o);
        we_op(f, WI_I64_EQ_I, WT_I32, r, JS_NULL);
        return;
    }
    u32 i = wdec_u32(f->d);
    if (i >= f->d->m->nfuncs)
        FAIL("function index #%u is out of bounds", i);
    if (!f->d->declared[i])
        FAIL("undeclared reference to function #%u", i);
    u32 at = we_emit(f, WI_REF_FUNC, we_push(f, WT_FUNCREF), 0, 0);
    if (!f->dead)
        f->out.p[at].d = (i32)i;
}

static const char g_simd[] = "mmmmmmmmmmmmkxbiiilfdII1II1I1L2F"
                             "3D4bbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
                             "bbbbbbbbbbbbbubbbbtqmmmmmmmmmmuu"
                             "uuuqqbbuuuusssbbbbbbuubbbbubuuuu"
                             "uubqqbbuuuusssbbbbbbubbbbb.bbbbb"
                             "uu.qq..uuuusssb..b...bbbbbb.bbbb"
                             "uu.qq..uuuusssb..b...bbbbbbbbbbb"
                             "uu.ubbbbbbbbuu.ubbbbbbbbuuuuuuuu";
_Static_assert(sizeof g_simd == 257, "one letter for each instruction");

/**
 * The letter in the table above of a vector instruction that exists.
 * @param sub (u32)
 * @return (char)
 */
char wasm_simd_shape(u32 sub) { return g_simd[sub]; }

/**
 * Vector loads and stores.
 * @param f (WFn*)
 * @param sub (u32)
 * @return (void)
 */
static void simd_memory(WFn* f, u32 sub) {
    u32 bytes = wasm_simd_bytes(sub), lane = 0;
    WMemArg m    = memarg(f, (u32)__builtin_ctz(bytes), false);
    u8 args[]    = {m.addr, WT_V128};
    bool by_lane = sub >= 84 && sub <= 91;
    bool store   = sub == 11 || (sub >= 88 && sub <= 91);
    if (by_lane && (lane = wdec_u8(f->d)) >= 16 / bytes)
        FAIL("invalid lane index");
    u32 base = cold_args(f, args, store || by_lane ? 2 : 1);
    we_emit(f, m.far ? WI_FAR_SIMD : WI_SIMD_MEM, base, lane, sub);
    if (m.far)
        far_words(f, m);
    else
        we_word(f, m.offset);
    if (!store)
        we_push(f, WT_V128);
}

/**
 * v128.const and i8x16.shuffle, which hold 16 bytes.
 * @param f (WFn*)
 * @param shuffle (bool)
 * @return (void)
 */
static void simd_immediate(WFn* f, bool shuffle) {
    static const u8 vv[] = {WT_V128, WT_V128};
    const u8* bytes      = wdec_bytes(f->d, 16);
    u32 base             = shuffle ? cold_args(f, vv, 2) : f->sp;
    u32 at               = base + (shuffle ? 4 : 0);
    for (int i = 0; shuffle && i < 16; i++)
        if (bytes[i] >= 32)
            FAIL("invalid shuffle mask");
    if (at + 2 > f->max_sp)
        f->max_sp = at + 2;
    we_emit(f, WI_CONST2, at, 0, 0);
    for (u32 i = 0; i < 2; i++) {
        u64 half;
        memcpy(&half, bytes + 8 * i, 8);
        we_word(f, half);
    }
    if (shuffle)
        we_emit(f, WI_SIMD, base, 0, 13);
    we_push(f, WT_V128);
}

/**
 * How many lanes the vectors of an extraction or replacement have.
 * @param sub (u32)
 * @return (u32)
 */
static u32 lane_count(u32 sub) {
    if (sub <= 26)
        return sub <= 23 ? 16 : 8;
    return sub == 27 || sub == 28 || sub == 31 || sub == 32 ? 4 : 2;
}

/**
 * Instructions behind the 0xFD prefix.
 * @param f (WFn*)
 * @return (void)
 */
static void op_simd(WFn* f) {
    static const char letters[] = "ilfdILFD1234";
    static const u8 types[]     = {WT_I32, WT_I64, WT_F32, WT_F64};
    u32 sub                     = wdec_u32(f->d);
    char k                      = sub < 256 ? g_simd[sub] : '.';
    u8 args[]                   = {WT_V128, WT_V128, WT_V128};
    if (k == '.')
        FAIL("invalid simd opcode 0xfd%02x", sub);
    if (k == 'm') {
        simd_memory(f, sub);
        return;
    }
    if (k == 'k' || k == 'x') {
        simd_immediate(f, k == 'x');
        return;
    }
    u32 n = k == 't' ? 3 : k == 'b' || k == 's' ? 2 : 1, lane = 0;
    u8 out         = k == 'q' ? WT_I32 : WT_V128;
    const char* at = strchr(letters, k);
    if (k == 's')
        args[1] = WT_I32;
    if (at) {
        u8 number = types[(at - letters) % 4];
        int form  = (int)(at - letters) / 4;
        if (form == 0)
            args[0] = number;
        if (form == 1)
            out = number;
        if (form == 2) {
            args[1] = number;
            n       = 2;
        }
        if (form && (lane = wdec_u8(f->d)) >= lane_count(sub))
            FAIL("invalid lane index");
    }
    we_emit(f, WI_SIMD, cold_args(f, args, n), lane, sub);
    we_push(f, out);
}

/**
 * Instructions behind the 0xFE prefix: atomic memory access.
 * @param f (WFn*)
 * @return (void)
 */
static void op_atomic(WFn* f) {
    u32 sub    = wdec_u32(f->d);
    WAtomic at = wasm_atomic_info(sub);
    WMemArg m  = {.addr = WT_I32};
    if (!at.type)
        FAIL("invalid opcode 0xfe%02x", sub);
    if (at.kind == WA_FENCE) {
        if (wdec_u8(f->d))
            FAIL("invalid atomic operand");
    } else {
        m = memarg(f, at.size, true);
    }
    u8 args[] = {m.addr, at.type, at.type};
    u32 n     = at.kind == WA_FENCE ? 0 : at.kind == WA_LOAD ? 1 : at.kind == WA_CMPXCHG ? 3 : 2;
    if (at.kind == WA_WAIT) {
        n       = 3;
        args[2] = WT_I64;
    }
    we_emit(f, m.far ? WI_FAR_ATOMIC : WI_ATOMIC, cold_args(f, args, n), 0, sub);
    if (m.far)
        far_words(f, m);
    else
        we_word(f, m.offset);
    if (at.kind != WA_FENCE && at.kind != WA_STORE)
        we_push(f, at.kind == WA_WAIT || at.kind == WA_NOTIFY ? WT_I32 : at.type);
}

/**
 * The instructions that open, split and close blocks. false: not one of them.
 * @param f (WFn*)
 * @param op (u8)
 * @return (bool)
 */
static bool op_block(WFn* f, u8 op) {
    switch (op) {
    case 0x02:
    case 0x03:
    case 0x04:
    case 0x06:
    case 0x1F:
        begin(f, op);
        return true;
    case 0x05:
        op_else(f);
        return true;
    case 0x07:
    case 0x19:
        op_catch(f, op == 0x19);
        return true;
    case 0x08:
        op_throw(f);
        return true;
    case 0x09:
        op_rethrow(f);
        return true;
    case 0x0A: {
        WOpnd o = pop(f, WT_EXNREF);
        if (!f->dead)
            we_emit(f, WI_THROW_REF, 0, we_use(f, &o), 0);
        set_unreachable(f);
        return true;
    }
    case 0x18:
        op_delegate(f);
        return true;
    default:
        return false;
    }
}

/**
 * Branches, calls and other plain control instructions. false: not one of them.
 * @param f (WFn*)
 * @param op (u8)
 * @return (bool)
 */
static bool op_control(WFn* f, u8 op) {
    switch (op) {
    case 0x00:
        we_emit(f, WI_UNREACHABLE, 0, 0, 0);
        set_unreachable(f);
        return true;
    case 0x01:
        return true;
    case 0x0C:
    case 0x0F: {
        WCtl* c = op == 0x0C ? label(f) : &f->ctl.p[0];
        u32 n;
        const u8* types = we_label(c, &n);
        expect(f, types, n);
        we_branch(f, c);
        set_unreachable(f);
        return true;
    }
    case 0x0D:
        op_br_if(f);
        return true;
    case 0x0E:
        op_br_table(f);
        return true;
    case 0x10:
    case 0x12:
        op_call(f, op == 0x12);
        return true;
    case 0x11:
    case 0x13:
        op_call_indirect(f, op == 0x13);
        return true;
    default:
        return op_block(f, op);
    }
}

/**
 * Instructions that push a constant. false: not one of them.
 * @param f (WFn*)
 * @param op (u8)
 * @return (bool)
 */
static bool op_const(WFn* f, u8 op) {
    u64 k = 0;
    switch (op) {
    case 0x41:
        we_push_const(f, WT_I32, (u32)wdec_i32(f->d));
        return true;
    case 0x42:
        we_push_const(f, WT_I64, (u64)wdec_i64(f->d));
        return true;
    case 0x43:
        memcpy(&k, wdec_bytes(f->d, 4), 4);
        we_push_const(f, WT_F32, k);
        return true;
    case 0x44:
        memcpy(&k, wdec_bytes(f->d, 8), 8);
        we_push_const(f, WT_F64, k);
        return true;
    default:
        return false;
    }
}

/**
 * Check and translate one instruction other than end.
 * @param f (WFn*)
 * @param op (u8)
 * @return (void)
 */
static void instruction(WFn* f, u8 op) {
    if (op >= 0x45 && op <= 0xC4) {
        op_numeric(f, g_num[op - 0x45], op == 0x45 || op == 0x50);
    } else if (op >= 0x28 && op <= 0x3E) {
        op_memory(f, op);
    } else if (op >= 0x20 && op <= 0x24) {
        op_variable(f, op);
    } else if (op == 0x25 || op == 0x26) {
        op_table_access(f, op == 0x26);
    } else if (op == 0x1A) {
        pop(f, WT_ANY);
    } else if (op == 0x1B || op == 0x1C) {
        op_select(f, op == 0x1C);
    } else if (op == 0x3F) {
        u32 mem = memory_index(f);
        we_op(f, WI_MEM_SIZE, address_of(f, mem), mem, 0);
    } else if (op == 0x40) {
        u32 mem    = memory_index(f);
        u8 pages[] = {address_of(f, mem)};
        we_emit(f, WI_MEM_GROW, cold_args(f, pages, 1), mem, 0);
        we_push(f, pages[0]);
    } else if (op >= 0xD0 && op <= 0xD2) {
        op_reference(f, op);
    } else if (op == 0xFC) {
        op_misc(f);
    } else if (op == 0xFD) {
        op_simd(f);
    } else if (op == 0xFE) {
        op_atomic(f);
    } else if (!op_const(f, op) && !op_control(f, op)) {
        FAIL("invalid opcode 0x%x", op);
    }
}

/**
 * Add n locals of one type.
 * @param f (WFn*)
 * @param type (u8)
 * @param n (u32)
 * @return (void)
 */
static void add_locals(WFn* f, u8 type, u32 n) {
    if (f->lt.n + n > 50000)
        FAIL("local count too large");
    for (u32 i = 0; i < n; i++) {
        vec_push(&f->lt, type);
        vec_push(&f->lslot, (u16)f->sp);
        vec_push(&f->nalias, 0);
        f->sp += wasm_width(type);
    }
    if (f->sp >= WNO_SLOT)
        FAIL("function has too many locals and operands");
}

/**
 * Validate the body d->p up to d->end and translate it.
 * @param d (WDec*)
 * @param sig (const WSig*)
 * @param code (WCode*)
 * @return (void)
 */
void wasm_compile_body(WDec* d, const WSig* sig, WCode* code) {
    WFn* f  = d->fn ? d->fn : (d->fn = xcalloc(1, sizeof *f));
    f->d    = d;
    f->st.n = f->ctl.n = f->out.n = f->hs.n = f->pend.n = f->lt.n = f->lslot.n = f->nalias.n = 0;
    f->sp = f->lazy = f->ntry = 0;
    f->last                   = -1;
    f->dead                   = false;
    for (u32 i = 0; i < sig->np; i++)
        add_locals(f, sig->params[i], 1);
    for (u32 n = wdec_u32(d); n; n--) {
        u32 many = wdec_u32(d);
        add_locals(f, wdec_valtype(d), many);
    }
    code->lslots = (u16)f->sp;
    f->max_sp    = f->sp;
    for (u32 i = sig->np; i < f->lt.n; i++)
        if (wasm_is_ref(f->lt.p[i])) {
            we_emit(f, WI_CONST32, f->lslot.p[i], 0, 0);
            vec_last(&f->out).hi = JS_NULL;
        }
    WCtl fn = {.kind = WB_FUNC, .rt = sig->results, .nr = sig->nr};
    enter(f, fn);
    for (;;) {
        u8 op = wdec_u8(d);
        if (op != 0x0B)
            instruction(f, op);
        else if (op_end(f))
            break;
    }
    if (d->p != d->end)
        wdec_fail(d, "operators remaining after end of function");
    u32 slots = MAX(f->max_sp, sig->rslots);
    if (slots >= WNO_SLOT)
        wdec_fail(d, "function has too many locals and operands");
    code->nslots    = (u16)slots;
    code->pslots    = sig->pslots;
    code->rslots    = sig->rslots;
    code->nins      = (u32)f->out.n;
    code->nhandlers = (u32)f->hs.n;
    code->ins       = xreallocarray(NULL, f->out.n, sizeof *code->ins);
    memcpy(code->ins, f->out.p, f->out.n * sizeof *code->ins);
    if (f->hs.n) {
        code->handlers = xreallocarray(NULL, f->hs.n, sizeof *code->handlers);
        memcpy(code->handlers, f->hs.p, f->hs.n * sizeof *code->handlers);
    }
}

/**
 * Free the scratch state of the validator; f may be NULL.
 * @param f (WFn*)
 * @return (void)
 */
void wasm_fn_free(WFn* f) {
    if (!f)
        return;
    vec_free(&f->st);
    vec_free(&f->ctl);
    vec_free(&f->out);
    vec_free(&f->hs);
    vec_free(&f->pend);
    vec_free(&f->lt);
    vec_free(&f->lslot);
    vec_free(&f->nalias);
    free(f);
}
