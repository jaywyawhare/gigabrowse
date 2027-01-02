#include "jit_emit.h"

enum {
    MAX_NEAR   = 4000,
    MAX_FILLED = 8,
};

/**
 * Add a stub for the current instruction, with what is held now.
 * @param j (Jit*)
 * @param emit (void (*)(Jit*, const Stub*))
 * @return (Stub*)
 */
Stub* new_stub(Jit* j, void (*emit)(Jit*, const Stub*)) {
    Stub s = {.emit   = emit,
              .at     = label_new(&j->a),
              .back   = label_new(&j->a),
              .pc     = j->i.pc,
              .live   = j->live_in,
              .before = j->h,
              .a      = NOREG,
              .b      = NOREG,
              .probe  = NOREG};
    vec_push(&j->stubs, s);
    return &vec_last(&j->stubs);
}

/**
 * Load a number that takes several instructions to make, from behind the code if that is in reach.
 * @param j (Jit*)
 * @param g (u32)
 * @param v (u64)
 * @return (void)
 */
void load_number(Jit* j, u32 g, u64 v) {
    if (j->f.nbc > MAX_NEAR) {
        a_imm(&j->a, g, v);
        return;
    }
    size_t i = 0;
    while (i < j->numbers.n && j->numbers.p[i].v != v)
        i++;
    if (i == j->numbers.n)
        vec_push(&j->numbers, ((NumberAt){label_new(&j->a), v}));
    a_ldr_at(&j->a, g, j->numbers.p[i].at);
}

/**
 * Store the position in the frame, for whoever looks at the stack.
 * @param j (Jit*)
 * @param pc (u32)
 * @return (void)
 */
void save_pc(Jit* j, u32 pc) {
    a_imm(&j->a, 16, (u64)(uintptr_t)(j->c->bc + jit_origin(&j->f, pc)));
    a_str(&j->a, 3, 16, X_FRAME, OFF(Frame, pc));
}

/**
 * Load the arguments of a helper.
 * @param j (Jit*)
 * @param h (const Holding*)
 * @param c (const Call*)
 * @return (void)
 */
static void load_args(Jit* j, const Holding* h, const Call* c) {
    Asm* a = &j->a;
    for (u32 k = 0; k < ARRAY_LEN(c->args) && c->args[k].kind; k++) {
        u32 r = (u32)c->args[k].v;
        if (c->args[k].kind == ARG_WORD) {
            a_imm(a, k, c->args[k].v);
            continue;
        }
        if (c->args[k].kind == ARG_PLACE) {
            a_addi(a, 1, k, X_REGS, MEM(r));
            continue;
        }
        const Held* v = NULL;
        for (u32 i = 0; i < h->n && !v; i++)
            if (h->v[i].reg == r && h->v[i].g != NOREG)
                v = &h->v[i];
        if (!v)
            a_ldr(a, 3, k, X_REGS, MEM(r));
        else if (v->raw)
            a_tag_int(a, k, v->g);
        else
            a_mov(a, k, v->g);
    }
}

/**
 * Call a helper and go to the handler of exceptions if it reports one.
 * @param j (Jit*)
 * @param c (const Call*)
 * @return (void)
 */
static void emit_call(Jit* j, const Call* c) {
    Asm* a = &j->a;
    a_imm(a, 16, (u64)(uintptr_t)c->fn);
    a_call(a, 16);
    switch (c->res) {
    case RES_VALUE:
    case RES_CALM:
        a_cmpi(a, 1, 0, (u32)JS_EXCEPTION);
        a_bcc(a, CC_EQ, j->tail_throw);
        return;
    case RES_NEGATIVE:
        a_cmpi(a, 1, 0, 0);
        a_bcc(a, CC_LT, j->tail_throw);
        return;
    case RES_ZERO:
        a_bool_result(a);
        a_cbz(a, 1, 0, j->tail_throw);
        return;
    case RES_PLAIN:
        return;
    }
}

/**
 * Call a helper in line; its result is in x0.
 * @param j (Jit*)
 * @param call (Call)
 * @return (void)
 */
void call_helper(Jit* j, Call call) {
    if (j->i.fallback) {
        a_b(&j->a, give_up(j, true));
        forget_scratch(j);
        j->bail_ok = false;
        return;
    }
    if (j->i.calm && call.res != RES_PLAIN && call.res != RES_CALM) {
        a_b(&j->a, bail(j));
        forget_scratch(j);
        j->bail_ok = false;
        return;
    }
    write_back(j, j->live_in);
    load_args(j, &j->h, &call);
    save_pc(j, j->i.pc);
    emit_call(j, &call);
    forget_scratch(j);
    j->bail_ok = false;
}

/**
 * Call the helper of a stub, with everything in memory.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_do_call(Jit* j, const Stub* s) {
    emit_store_all(j, &s->before, s->live);
    load_args(j, &s->before, &s->call);
    save_pc(j, s->pc);
    emit_call(j, &s->call);
}

/**
 * Restore what was held before the helper and go back to the fast path's end.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_rejoin(Jit* j, const Stub* s) {
    for (u32 i = 0; i < s->after.n; i++) {
        Held v          = s->after.v[i];
        const Held* was = NULL;
        if (!reg_in(s->live, v.reg))
            continue;
        for (u32 k = 0; k < s->before.n; k++)
            if (s->before.v[k].reg == v.reg)
                was = &s->before.v[k];
        if (was && was->g == v.g && v.g != NOREG && GPRS_KEPT >> v.g & 1 && (!was->raw || v.raw))
            v.g = NOREG;
        if (was && was->f == v.f && v.f != NOREG && FPRS_KEPT >> v.f & 1)
            v.f = NOREG;
        load_held(j, &v, TY_NUMBER);
    }
    a_b(&j->a, s->back);
}

/**
 * Count down to the point where the function should learn other shapes, and leave there.
 * @param j (Jit*)
 * @param s (const Stub*) what is held
 * @return (void)
 */
void emit_count_miss(Jit* j, const Stub* s) {
    Stub leave = *s;
    leave.emit = stub_bail;
    leave.at   = label_new(&j->a);
    vec_push(&j->stubs, leave);
    a_imm(&j->a, 0, (u64)(uintptr_t)&j->c->jit_misses);
    a_ldr(&j->a, 2, 1, 0, 0);
    a_subsi(&j->a, 0, 1, 1, 1);
    a_str(&j->a, 2, 1, 0, 0);
    a_bcc(&j->a, CC_MI, leave.at);
}

/**
 * Stub: call a helper, put its result where the fast path has it and restore what is held.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_slow_call(Jit* j, const Stub* s) {
    if (s->counts)
        emit_count_miss(j, s);
    if (s->probe != NOREG) {
        a_imm(&j->a, 1, s->call.args[1].v);
        a_mov(&j->a, 0, s->probe);
        a_bl(&j->a, s->b == NOREG ? j->tail_lookup : j->tail_place);
        Label missed = label_new(&j->a);
        a_cbz(&j->a, 1, 0, missed);
        if (s->b == NOREG)
            a_mov(&j->a, s->a, 0);
        else
            a_str(&j->a, 3, s->b, 0, 0);
        a_b(&j->a, s->back);
        bind(&j->a, missed);
    }
    stub_do_call(j, s);
    if (s->a != NOREG)
        a_mov(&j->a, s->a, 0);
    stub_rejoin(j, s);
}

/**
 * Stub: a helper does the step of an iteration. a gets the value, b the state.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_next(Jit* j, const Stub* s) {
    Asm* a   = &j->a;
    JitIns i = jit_ins(&j->f, s->pc);
    stub_do_call(j, s);
    if (i.op == OP_FORNEXT) {
        u32 target;
        Holding none = {0};
        Label more   = label_new(a);
        jflow_jump(i, &target);
        a_cbnz(a, 1, 0, more);
        emit_edge(j, &none, j->f.block_at[target] - 1);
        a_b(a, j->blocks[j->f.block_at[target] - 1].label);
        bind(a, more);
    }
    a_ldr(a, 3, s->a, X_REGS, MEM(i.p[1]));
    a_ldr(a, 3, s->b, X_REGS, MEM(i.p[2] + 1));
    stub_rejoin(j, s);
}

/**
 * Make the stub for what is no element of an array in FORNEXT and ITERSTEP.
 * @param j (Jit*)
 * @param dst (u32)
 * @param next (u32)
 * @return (u32)
 */
u32 next_call(Jit* j, u32 dst, u32 next) {
    const u16* p = j->i.p;
    Arg cx       = WORD(j->c->script->cx);
    Call call    = {
        jh_instruction(OP_ITERSTEP), {cx, WORD(j->c->bc + jit_origin(&j->f, j->i.pc))}, RES_ZERO};
    if (j->i.op == OP_FORNEXT) {
        u32 target;
        jflow_jump(j->i, &target);
        hold_at(j, j->f.block_at[target] - 1);
        call = (Call){jh_iter_next, {cx, PLACE(p[2]), PLACE(p[1])}, RES_NEGATIVE};
    }
    Stub* s = new_stub(j, stub_next);
    s->call = call;
    s->a    = dst;
    s->b    = next;
    return (u32)j->stubs.n - 1;
}

/**
 * Make a stub that calls a helper instead of the fast path.
 * @param j (Jit*)
 * @param call (Call)
 * @param dst (u32)
 * @return (u32)
 */
u32 slow_call(Jit* j, Call call, u32 dst) {
    if (j->i.fallback && call.fn != (void*)jh_truthy) {
        give_up(j, call.res != RES_PLAIN || call.fn == (void*)jh_strict_equal);
        return (u32)j->stubs.n - 1;
    }
    if (j->i.calm && call.res != RES_PLAIN && call.res != RES_CALM) {
        new_stub(j, stub_bail);
        return (u32)j->stubs.n - 1;
    }
    Stub* s = new_stub(j, stub_slow_call);
    s->call = call;
    s->a    = dst;
    return (u32)j->stubs.n - 1;
}

/**
 * Label of a stub.
 * @param j (Jit*)
 * @param stub (u32)
 * @return (Label)
 */
Label slow_label(Jit* j, u32 stub) { return j->stubs.p[stub].at; }

/**
 * Let a stub of jh_get_field or jh_put_field try the lookup cache of the runtime first.
 * @param j (Jit*)
 * @param stub (u32)
 * @param o (u32)
 * @param v (u32) what to store, or NOREG for reading
 * @return (void)
 */
void probe_lookup(Jit* j, u32 stub, u32 o, u32 v) {
    if (j->i.fallback)
        return;
    j->stubs.p[stub].probe = o;
    j->stubs.p[stub].b     = v;
}

/**
 * Have a stub count how often it runs, so that the function is compiled again when it is often.
 * @param j (Jit*)
 * @param stub (u32)
 * @return (void)
 */
void count_misses(Jit* j, u32 stub) { j->stubs.p[stub].counts = true; }

/**
 * Let a stub made by slow_call come back here.
 * @param j (Jit*)
 * @param stub (u32)
 * @return (void)
 */
void rejoin(Jit* j, u32 stub) {
    j->stubs.p[stub].after = j->h;
    bind(&j->a, j->stubs.p[stub].back);
}

/**
 * After jh_call or jh_new: go on with the value, into the new frame, or to the interpreter.
 * @param j (Jit*)
 * @param back (Label)
 * @return (void)
 */
static void after_call_helper(Jit* j, Label back) {
    Asm* a        = &j->a;
    Label entered = label_new(a);
    a_cbnz(a, 1, 0, entered);
    a_mov(a, 0, 1);
    a_b(a, back);
    bind(a, entered);
    a_cmpi(a, 1, 0, 2);
    a_bcc(a, CC_EQ, j->tail_throw);
    a_ldr(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_ldr(a, 3, X_REGS, X_FRAME, OFF(Frame, regs));
    a_cmpi(a, 1, 0, 3);
    a_movz(a, 0, JX_RUN, 0);
    a_movz(a, 2, JX_BAIL, 0);
    a_csel(a, 1, 0, 2, 0, CC_EQ);
    a_cbz(a, 1, 1, j->tail_exit);
    a_br(a, 1);
}

/**
 * Stub: whatever the fast path for calls does not do. a: the window; b: the number of arguments;
 * call: the helper, and its last argument if it has one.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_call(Jit* j, const Stub* s) {
    Asm* a = &j->a;
    store_only(j, &s->before, s->a, 2);
    a_imm(a, 0, (u64)(uintptr_t)j->c->script->cx);
    a_addi(a, 1, 1, X_REGS, MEM(s->a));
    a_imm(a, 2, s->b);
    a_adr(a, 3, s->back);
    a_imm(a, 4, s->call.args[0].v);
    a_imm(a, 16, (u64)(uintptr_t)s->call.fn);
    a_call(a, 16);
    after_call_helper(j, s->back);
}

/**
 * Stub: the callee is a sloppy function that uses `this`, which has to be an object.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_sloppy_this(Jit* j, const Stub* s) {
    Asm* a = &j->a;
    a_cmpi(a, 0, 4, EN_CALL | EN_THIS);
    a_bcc(a, CC_NE, s->pc);
    a_not_cell(a, 6, s->a);
    a_cbnz(a, 1, 6, s->pc);
    a_ldr(a, 0, 6, s->a, OFF(Cell, type));
    a_cmpi(a, 0, 6, T_OBJECT);
    a_bcc(a, CC_NE, s->pc);
    a_b(a, s->back);
}

/**
 * Stub: missing arguments are undefined. w6 how many there are to be, x4 the arguments.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_fill_args(Jit* j, const Stub* s) {
    Asm* a = &j->a;
    a_movz(a, 7, s->a, 0);
    a_movz(a, 16, (u32)JS_UNDEFINED, 0);
    Label loop = label_here(a);
    a_strx(a, 3, 16, 4, 7);
    a_addi(a, 0, 7, 7, 1);
    a_cmp(a, 0, 7, 6);
    a_bcc(a, CC_LO, loop);
    a_b(a, s->back);
}

/**
 * Leave to `out` unless g is an object of the class; x0 and x1 are lost.
 * @param j (Jit*)
 * @param g (u32)
 * @param known (bool)
 * @param cls (ObjClass)
 * @param out (Label)
 * @return (void)
 */
void check_class(Jit* j, u32 g, bool known, ObjClass cls, Label out) {
    Asm* a = &j->a;
    if (!known) {
        a_not_cell(a, 0, g);
        a_cbnz(a, 1, 0, out);
    }
    a_ldr(a, 2, 0, g, 0);
    a_andi(a, 0, 0, 0xFF00FF, 1);
    a_imm(a, 1, (u32)cls << 16 | T_OBJECT);
    a_cmp(a, 0, 0, 1);
    a_bcc(a, CC_NE, out);
}

typedef struct Known {
    const FnCode* code;
    const JSFunction* fn;
} Known;

/**
 * Return what the CALL in hand has reached so far, if that is one script function that takes
 * nothing but a new frame.
 * @param j (const Jit*)
 * @return (Known)
 */
static Known known_callee(const Jit* j) {
    CallSite s = vm_site_target(j->c->script->cx->rt, j->c->bc + jit_origin(&j->f, j->i.pc));
    bool sure  = s.code && (s.code->entry & (EN_CALL | EN_THIS)) == EN_CALL &&
                 j->c->jit_tries < JIT_INLINES && s.code->nparams <= j->i.p[3] + MAX_FILLED;
    return sure ? (Known){s.code, s.fn} : (Known){0};
}

typedef struct Entering {
    u32 f, self, target;
    u32 first, argc, flags;
    Known to;
} Entering;

/**
 * Load the code of the function into x2 and what runs it into x3; go to `slow` if it has none.
 * @param j (Jit*)
 * @param f (u32)
 * @param known (bool) f is an object
 * @param slow (Label)
 * @return (void)
 */
static void load_code(Jit* j, u32 f, bool known, Label slow) {
    Asm* a = &j->a;
    check_class(j, f, known, C_FUNCTION, slow);
    a_ldr(a, 3, 2, f, OFF(JSFunction, code));
    a_ldr(a, 3, 3, 2, OFF(FnCode, jit_entry));
    a_cbz(a, 1, 3, slow);
}

/**
 * Check that there is room for a frame of the code in x2 and count the call. x4 becomes the
 * address of the arguments, x5 the frame.
 * @param j (Jit*)
 * @param e (const Entering*)
 * @param slow (Label)
 * @return (void)
 */
static void check_room(Jit* j, const Entering* e, Label slow) {
    Asm* a = &j->a;
    a_addi(a, 1, 5, X_FRAME, sizeof(Frame));
    a_ldr(a, 3, 6, X_RT, OFF(JSRuntime, frames_end));
    a_cmp(a, 1, 5, 6);
    a_bcc(a, CC_HS, slow);
    a_ldr(a, 2, 7, 2, OFF(FnCode, nregs));
    a_addi(a, 1, 4, X_REGS, MEM(e->first));
    a_add_lsl(a, 6, 4, 7, 3);
    a_addi(a, 1, 6, 6, MEM(e->argc + 8));
    a_ldr(a, 3, 7, X_RT, OFF(JSRuntime, stack_end));
    a_cmp(a, 1, 6, 7);
    a_bcc(a, CC_HS, slow);
    a_ldr(a, 2, 7, X_RT, OFF(JSRuntime, budget));
    a_subsi(a, 0, 7, 7, 1);
    a_bcc(a, CC_MI, slow);
    a_str(a, 2, 7, X_RT, OFF(JSRuntime, budget));
}

/**
 * Make missing arguments undefined; x2 is the code and x4 where the arguments are.
 * @param j (Jit*)
 * @param e (const Entering*)
 * @return (void)
 */
static void fill_args(Jit* j, const Entering* e) {
    Asm* a = &j->a;
    if (e->to.code) {
        if (e->argc < e->to.code->nparams)
            a_movz(a, 16, (u32)JS_UNDEFINED, 0);
        for (u32 k = e->argc; k < e->to.code->nparams; k++)
            a_str(a, 3, 16, 4, k * 8);
        return;
    }
    a_ldr(a, 2, 6, 2, OFF(FnCode, nparams));
    a_cmpi(a, 0, 6, e->argc);
    Stub* t = new_stub(j, stub_fill_args);
    t->a    = e->argc;
    a_bcc(a, CC_HI, t->at);
    bind(a, t->back);
}

/**
 * Push the frame and run the function: x2 its code, x3 what runs it, x4 the arguments, x5 the
 * frame.
 * @param j (Jit*)
 * @param e (const Entering*)
 * @param ret (Label)
 * @return (void)
 */
static void enter_script(Jit* j, const Entering* e, Label ret) {
    Asm* a = &j->a;
    fill_args(j, e);
    _Static_assert(offsetof(Frame, code) == offsetof(Frame, regs) + 8 &&
                       offsetof(Frame, co) == offsetof(Frame, fn) + 8 &&
                       offsetof(Frame, new_target) == offsetof(Frame, this_val) + 8 &&
                       offsetof(Frame, argc) == offsetof(Frame, args) + 8 &&
                       offsetof(Frame, flags) == offsetof(Frame, argc) + 6 &&
                       offsetof(Frame, ret_native) == offsetof(Frame, cx) + 8,
                   "stored in pairs");
    a_stp(a, 4, 2, 5, (i32)offsetof(Frame, regs));
    a_stp(a, e->f, XZR, 5, (i32)offsetof(Frame, fn));
    if (e->target == NOREG)
        a_movz(a, 6, (u32)JS_UNDEFINED, 0);
    a_stp(a, e->self, e->target == NOREG ? 6 : e->target, 5, (i32)offsetof(Frame, this_val));
    a_imm(a, 6, (u64)e->flags << 48 | e->argc);
    a_stp(a, 4, 6, 5, (i32)offsetof(Frame, args));
    a_ldr(a, 3, 6, 2, OFF(FnCode, cx));
    a_adr(a, 7, ret);
    a_stp(a, 6, 7, 5, (i32)offsetof(Frame, cx));
    a_str(a, 3, 5, X_RT, OFF(JSRuntime, fp));
    a_mov(a, X_FRAME, 5);
    a_mov(a, X_REGS, 4);
    a_blr(a, 3);
}

/**
 * The place where a call comes back with its value, if any, in x0; nothing is held any more.
 * @param j (Jit*)
 * @param ret (Label)
 * @return (void)
 */
static void after_js_call(Jit* j, Label ret) {
    Asm* a = &j->a;
    bind(a, ret);
    load_number(j, X_ICS, (u64)(uintptr_t)j->c->ics);
    forget_all(j);
    j->bail_ok  = false;
    j->pinned_g = 0;
    if (j->i.op != OP_RUNFIELDS && reg_in(j->live_out, j->i.p[1])) {
        u32 g = new_g(j);
        a_mov(a, g, 0);
        def_box(j, j->i.p[1], g);
    }
}

/**
 * Leave to the interpreter, which learns from it, unless f is the function that was always called;
 * x0 and x1 are lost.
 * @param j (Jit*)
 * @param e (const Entering*)
 * @param is_cell (bool)
 * @return (void)
 */
static void check_known(Jit* j, const Entering* e, bool is_cell) {
    Asm* a    = &j->a;
    Label out = bail(j);
    u32 what  = e->f;
    if (!e->to.fn) {
        check_class(j, e->f, is_cell, C_FUNCTION, out);
        a_ldr(a, 3, what = 0, e->f, OFF(JSFunction, code));
    }
    a_ldr_at(a, 1, shape_at(j, e->to.fn ? (const void*)e->to.fn : e->to.code));
    a_cmp(a, 1, what, 1);
    a_bcc(a, CC_NE, out);
}

/**
 * Load the code of a CALL's function into x2 and what runs it into x3; go to `slow` if it needs
 * more than a new frame.
 * @param j (Jit*)
 * @param e (const Entering*)
 * @param is_cell (bool) the function is an object
 * @param slow (Label)
 * @return (void)
 */
static void load_callee(Jit* j, const Entering* e, bool is_cell, Label slow) {
    Asm* a = &j->a;
    if (e->to.code) {
        a_ldr(a, 3, 2, e->f, OFF(JSFunction, code));
        a_ldr(a, 3, 3, 2, OFF(FnCode, jit_entry));
        a_cbz(a, 1, 3, slow);
        return;
    }
    load_code(j, e->f, is_cell, slow);
    a_ldr(a, 0, 4, 2, OFF(FnCode, entry));
    a_movz(a, 0, EN_CALL | EN_THIS, 0);
    a_and(a, 0, 4, 4, 0);
    a_cmpi(a, 0, 4, EN_CALL);
    Stub* t = new_stub(j, stub_sloppy_this);
    t->a    = e->self;
    t->pc   = slow;
    a_bcc(a, CC_NE, t->at);
    bind(a, t->back);
}

/**
 * Compile CALL: a script function with compiled code is entered directly.
 * @param j (Jit*)
 * @return (void)
 */
void emit_js_call(Jit* j) {
    u32 win      = j->i.p[2];
    Entering e   = {use_box(j, win), use_box(j, win + 1), NOREG, win + 2, j->i.p[3], 0,
                    known_callee(j)};
    bool is_cell = !(j->t[win] & ~TY_PTR);
    u64 args[(JIT_MAX_REGS + 63) / 64 + 1];
    if (e.to.code)
        check_known(j, &e, is_cell);
    memcpy(args, j->live_in, j->f.words * 8);
    for (u32 r = win; r < win + 2; r++)
        args[r / 64] &= ~((u64)1 << r % 64);
    write_back(j, args);
    load_number(j, 16, (u64)(uintptr_t)(j->c->bc + jit_origin(&j->f, j->i.pc)));
    a_str(&j->a, 3, 16, X_FRAME, OFF(Frame, pc));
    Stub* s    = new_stub(j, stub_call);
    s->a       = win;
    s->b       = e.argc;
    s->call.fn = jh_call;
    Label slow = s->at, ret = s->back;
    load_callee(j, &e, is_cell, slow);
    check_room(j, &e, slow);
    enter_script(j, &e, ret);
    after_js_call(j, ret);
}

/**
 * Compile NEW: like CALL, but the object is made first unless the constructor is a derived one.
 * @param j (Jit*)
 * @return (void)
 */
void emit_js_new(Jit* j) {
    Asm* a  = &j->a;
    u32 win = j->i.p[2], target = win + (j->i.x != 0);
    u32 f = use_box(j, win), nt = use_box(j, target);
    Entering e = {f, new_g(j), nt, win + 2, j->i.p[3], FR_CONSTRUCT, {0}};
    write_back(j, j->live_in);
    save_pc(j, j->i.pc);
    Stub* s         = new_stub(j, stub_call);
    s->a            = win;
    s->b            = e.argc;
    s->call.fn      = jh_new;
    s->call.args[0] = WORD(j->i.x);
    Label slow = s->at, ret = s->back, made = label_new(a);
    load_code(j, f, !(j->t[win] & ~TY_PTR), slow);
    a_ldr(a, 0, 4, 2, OFF(FnCode, entry));
    a_ubfx(a, 6, 4, 2, 1);
    a_cbz(a, 0, 6, slow);
    a_ubfx(a, 16, 4, 4, 1);
    _Static_assert(EN_NEW == 1 << 2 && EN_DERIVED == 1 << 4, "tested as bits");
    check_room(j, &e, slow);
    a_movz(a, e.self, 0, 0);
    a_cbnz(a, 0, 16, made);
    a_mov(a, 17, 2);
    if (j->i.x) {
        check_class(j, nt, false, C_FUNCTION, slow);
        a_ldr(a, 3, 17, nt, OFF(JSFunction, code));
    }
    emit_ctor_this(j, nt, 17, e.self, slow);
    bind(a, made);
    enter_script(j, &e, ret);
    after_js_call(j, ret);
}

/**
 * Stub: RUNFIELDS is left to a helper.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_run_fields(Jit* j, const Stub* s) {
    Asm* a = &j->a;
    a_imm(a, 0, (u64)(uintptr_t)j->c->script->cx);
    a_imm(a, 1, (u64)(uintptr_t)(j->c->bc + jit_origin(&j->f, s->pc)));
    a_imm(a, 16, (u64)(uintptr_t)jh_instruction(OP_RUNFIELDS));
    a_call(a, 16);
    a_bool_result(a);
    a_cbz(a, 1, 0, j->tail_throw);
    a_b(a, s->back);
}

/**
 * Compile RUNFIELDS: the function that adds a class's fields, on the stack above this one.
 * @param j (Jit*)
 * @return (void)
 */
void emit_run_fields(Jit* j) {
    Asm* a     = &j->a;
    u32 ctor   = use_box(j, j->i.p[2]);
    Entering e = {new_g(j), use_box(j, j->i.p[1]), NOREG, j->c->nregs, 0, 0, {0}};
    write_back(j, j->live_in);
    save_pc(j, j->i.pc);
    Stub* s   = new_stub(j, stub_run_fields);
    Label ret = s->back;
    a_ldr(a, 3, e.f, ctor, OFF(JSFunction, fields));
    a_cbz(a, 1, e.f, ret);
    a_ldr(a, 3, 2, e.f, OFF(JSFunction, code));
    a_ldr(a, 3, 3, 2, OFF(FnCode, jit_entry));
    a_cbz(a, 1, 3, s->at);
    check_room(j, &e, s->at);
    enter_script(j, &e, ret);
    after_js_call(j, ret);
}

/**
 * Compile a call whose arguments are in an array.
 * @param j (Jit*)
 * @param construct (bool)
 * @return (void)
 */
void emit_js_spread(Jit* j, bool construct) {
    Asm* a    = &j->a;
    Label ret = label_new(a);
    write_back(j, j->live_in);
    save_pc(j, j->i.pc);
    a_imm(a, 0, (u64)(uintptr_t)j->c->script->cx);
    a_addi(a, 1, 1, X_REGS, MEM(j->i.p[2]));
    a_adr(a, 2, ret);
    a_imm(a, 3, j->i.x);
    a_imm(a, 16, construct ? (u64)(uintptr_t)jh_new_spread : (u64)(uintptr_t)jh_call_spread);
    a_call(a, 16);
    after_call_helper(j, ret);
    after_js_call(j, ret);
}

/**
 * Go to `out` unless the properties of an object fit its inline slots: it was made with as many as
 * its constructor needs. x1 and x2 are lost.
 * @param a (Asm*)
 * @param o (u32)
 * @param out (Label)
 * @return (void)
 */
void emit_fits(Asm* a, u32 o, Label out) {
    a_ldr(a, 3, 1, o, OFF(JSObject, shape));
    a_ldr(a, 0, 2, o, OFF(Cell, inline_cap));
    a_ldr(a, 2, 1, 1, OFF(Shape, n));
    a_cmp(a, 0, 1, 2);
    a_bcc(a, CC_HI, out);
}

/**
 * Compile a return of the value in x0: go back to the code that called, or leave when it is not
 * compiled.
 * @param j (Jit*)
 * @return (void)
 */
void emit_return(Jit* j) {
    Asm* a = &j->a;
    a_ldr(a, 0, 1, X_FRAME, OFF(Frame, flags));
    a_ldr(a, 3, 16, X_FRAME, OFF(Frame, ret_native));
    a_cbnz(a, 0, 1, j->tail_return);
    a_cbz(a, 1, 16, j->tail_return);
    a_subi(a, 1, X_FRAME, X_FRAME, sizeof(Frame));
    a_str(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_ldr(a, 3, X_REGS, X_FRAME, OFF(Frame, regs));
    a_mov(a, 30, 16);
    a_ret(a);
}

/**
 * Leave unless the callee is the function the instruction was compiled for.
 * @param j (Jit*)
 * @param f (u32)
 * @param id (JitIntrinsic)
 * @return (void)
 */
static void check_intrinsic(Jit* j, u32 f, JitIntrinsic id) {
    Asm* a    = &j->a;
    Label out = bail(j);
    check_class(j, f, !(j->t[j->i.p[2]] & ~TY_PTR), C_NATIVE, out);
    if (id == JI_NATIVE) {
        a_ldr(a, 0, 0, f, OFF(JSNativeFn, kind));
        a_cmpi(a, 0, 0, NK_CTOR_ONLY);
        a_bcc(a, CC_EQ, out);
        return;
    }
    a_ldr(a, 0, 0, f, OFF(JSNativeFn, intrinsic));
    a_cmpi(a, 0, 0, id == JI_CHAR_CODE_ANY ? JI_CHAR_CODE_AT : id);
    a_bcc(a, CC_NE, out);
}

/**
 * Compile the call of a C function.
 * @param j (Jit*)
 * @param f (u32)
 * @return (void)
 */
static void emit_native(Jit* j, u32 f) {
    Asm* a  = &j->a;
    u32 win = j->i.p[2], argc = j->i.p[3];
    Stub* s = new_stub(j, stub_leave);
    a_ldr(a, 2, 0, X_RT, OFF(JSRuntime, budget));
    a_subsi(a, 0, 0, 0, 1);
    a_bcc(a, CC_MI, s->at);
    a_str(a, 2, 0, X_RT, OFF(JSRuntime, budget));
    u32 self = use_box(j, win + 1);
    write_back(j, j->live_in);
    save_pc(j, j->i.pc);
    _Static_assert(offsetof(JSCall, this_val) == 8 && offsetof(JSCall, callee) == 24 &&
                       offsetof(JSCall, argv) == 40 && offsetof(JSCall, data) == 56 &&
                       offsetof(JSNativeFn, cx) == offsetof(JSNativeFn, fn) + 8,
                   "stored in pairs");
    a_ldp(a, 16, 1, f, (i32)offsetof(JSNativeFn, fn));
    a_stp(a, 1, self, SP, JIT_CALL_AREA);
    a_movz(a, 2, (u32)JS_UNDEFINED, 0);
    a_stp(a, 2, f, SP, JIT_CALL_AREA + 16);
    a_imm(a, 3, argc);
    a_addi(a, 1, 4, X_REGS, MEM(win + 2));
    a_stp(a, 3, 4, SP, JIT_CALL_AREA + 32);
    a_ldr(a, 2, 5, f, OFF(JSNativeFn, magic));
    a_ldr(a, 3, 6, f, OFF(JSNativeFn, data));
    a_stp(a, 5, 6, SP, JIT_CALL_AREA + 48);
    a_addi(a, 1, 0, SP, JIT_CALL_AREA);
    a_call(a, 16);
    a_cmpi(a, 1, 0, (u32)JS_EXCEPTION);
    a_bcc(a, CC_EQ, j->tail_throw);
    forget_scratch(j);
    j->bail_ok = false;
    u32 g      = new_g(j);
    a_mov(a, g, 0);
    def_box(j, j->i.p[1], g);
}

/**
 * Compile Math.max or Math.min of two numbers.
 * @param j (Jit*)
 * @param arg (u32)
 * @param max (bool)
 * @return (void)
 */
static void emit_extreme(Jit* j, u32 arg, bool max) {
    Asm* a = &j->a;
    if (!(j->t[arg] & ~TY_INT) && !(j->t[arg + 1] & ~TY_INT)) {
        u32 x = use_int(j, arg), y = use_int(j, arg + 1), g = new_g(j);
        a_cmp(a, 0, x, y);
        a_csel(a, 1, g, x, y, max ? CC_GT : CC_LT);
        def_int(j, j->i.p[1], g);
        return;
    }
    u32 x = use_f64(j, arg), y = use_f64(j, arg + 1), f = new_f(j);
    if (max)
        a_fmax(a, f, x, y);
    else
        a_fmin(a, f, x, y);
    def_f64(j, j->i.p[1], f);
}

/**
 * Compile a CALL whose callee the interpreter always saw to be one of the known functions; false
 * for an ordinary call.
 * @param j (Jit*)
 * @return (bool)
 */
bool emit_intrinsic(Jit* j) {
    Asm* a          = &j->a;
    JitIntrinsic id = jflow_intrinsic(j->i);
    if (id == JI_NONE)
        return false;
    u32 arg    = j->i.p[2] + 2;
    u32 callee = use_box(j, j->i.p[2]);
    check_intrinsic(j, callee, id);
    if (id == JI_NATIVE) {
        emit_native(j, callee);
        return true;
    }
    if (id == JI_PUSH) {
        emit_push(j);
        return true;
    }
    if (id >= JI_CHAR_CODE_AT && id <= JI_CHAR_AT) {
        emit_character(j, arg - 1, arg, id);
        return true;
    }
    if (id == JI_MAX || id == JI_MIN) {
        emit_extreme(j, arg, id == JI_MAX);
        return true;
    }
    if (id == JI_IMUL) {
        u32 x = use_i32(j, arg, 2), y = use_i32(j, arg + 1, 3), g = new_g(j);
        a_mul(a, 0, g, x, y);
        def_int(j, j->i.p[1], g);
        return true;
    }
    u32 x = use_f64(j, arg), f = new_f(j);
    if (id == JI_SQRT)
        a_fsqrt(a, f, x);
    else if (id == JI_ABS)
        a_fabs(a, f, x);
    else if (id == JI_FLOOR)
        a_frintm(a, f, x);
    else if (id == JI_CEIL)
        a_frintp(a, f, x);
    else
        a_frintz(a, f, x);
    def_f64(j, j->i.p[1], f);
    return true;
}
