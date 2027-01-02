#include "jit_emit.h"

int jit_threshold;
u32 jit_window;
_Thread_local int jit_melts = JIT_MELTS;
_Thread_local u32 jit_melted;
JitExit (*jit_enter)(JSRuntime* rt, void* code, JSValue v);

static u8* g_exit;

/**
 * Free the buffers of an assembler.
 * @param a (Asm*)
 * @return (void)
 */
static void asm_free(Asm* a) {
    vec_free(&a->code);
    vec_free(&a->labels);
    vec_free(&a->fixups);
#ifdef JIT_X86
    vec_free(&a->arriving);
#endif
}

#ifndef JIT_X86
/**
 * Fill in the distances of all branches; false when one is out of reach or an immediate was.
 * @param a (Asm*)
 * @return (bool)
 */
bool asm_resolve(Asm* a) {
    for (size_t i = 0; i < a->fixups.n; i++) {
        Fixup f = a->fixups.p[i];
        i64 d   = (i64)a->labels.p[f.to] - f.at;
        if (a->labels.p[f.to] == UINT32_MAX)
            panic("jit: label without a place");
        if (f.kind == 26)
            a->code.p[f.at] |= (u32)d & 0x3FFFFFF;
        else if (f.kind == 19) {
            if (d >= 1 << 18 || d < -(1 << 18))
                return false;
            a->code.p[f.at] |= ((u32)d & 0x7FFFF) << 5;
        } else {
            if (d >= 1 << 18 || d < -(1 << 18))
                return false;
            a->code.p[f.at] |= ((u32)d & 0x7FFFF) << 5;
        }
    }
    return !a->unfit;
}

/**
 * How far into the code a label lies, in bytes.
 * @param a (constAsm*)
 * @param l (Label)
 * @return (u32)
 */
u32 asm_offset(const Asm* a, Label l) { return a->labels.p[l] * 4; }

/**
 * How many bytes of code there are.
 * @param a (constAsm*)
 * @return (u32)
 */
u32 asm_size(const Asm* a) { return (u32)a->code.n * 4; }

/**
 * Pad the code to where eight bytes of data may begin.
 * @param a (Asm*)
 * @return (void)
 */
void asm_align(Asm* a) {
    if (a->code.n % 2)
        ins(a, 0);
}

/**
 * Append eight bytes of data.
 * @param a (Asm*)
 * @param v (u64)
 * @return (void)
 */
void asm_data64(Asm* a, u64 v) {
    ins(a, (u32)v);
    ins(a, (u32)(v >> 32));
}

/**
 * Emit the way into compiled code and the way out of it.
 * @param a (Asm*)
 * @return (u32) where the way out begins
 */
u32 asm_gates(Asm* a) {
    ins(a, 0xD10003FF | JIT_STACK << 10);
    a_stp(a, 29, 30, SP, 0);
    for (u32 r = 0; r < 10; r += 2)
        a_stp(a, 19 + r, 20 + r, SP, (i32)(16 + r * 8));
    for (u32 r = 0; r < 8; r += 2)
        a_stpd(a, 8 + r, 9 + r, SP, (i32)(96 + r * 8));
    a_mov(a, X_RT, 0);
    a_mov(a, 9, 1);
    a_mov(a, 0, 2);
    a_ldr(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_ldr(a, 3, X_REGS, X_FRAME, OFF(Frame, regs));
    a_imm(a, X_TAG, JS_TAG_INT);
    a_br(a, 9);
    u32 out = asm_size(a);
    a_ldp(a, 29, 30, SP, 0);
    for (u32 r = 0; r < 10; r += 2)
        a_ldp(a, 19 + r, 20 + r, SP, (i32)(16 + r * 8));
    for (u32 r = 0; r < 8; r += 2)
        a_ldpd(a, 8 + r, 9 + r, SP, (i32)(96 + r * 8));
    ins(a, 0x910003FF | JIT_STACK << 10);
    a_ret(a);
    return out;
}
#endif

/**
 * Put finished code into executable memory; NULL when that is full.
 * @param a (const Asm*)
 * @return (u8*)
 */
static u8* place_code(const Asm* a) {
    return jit_mem_new((const u32*)(const void*)a->code.p, (asm_size(a) + 3) / 4);
}

/**
 * Make the two pieces of code between C and compiled functions; false without executable memory.
 * @return (bool)
 */
static bool make_gates(void) {
    Asm code = {0}, *a = &code;
    if (!jit_mem_init())
        return false;
    u32 out = asm_gates(a);
    u8* mem = asm_resolve(a) ? place_code(a) : NULL;
    asm_free(a);
    if (!mem)
        return false;
    g_exit    = mem + out;
    jit_enter = (JitExit (*)(JSRuntime*, void*, JSValue))(void*)(mem + GATE_ROOM);
    return true;
}

/**
 * Read JS_JIT and prepare the compiler.
 * @return (void)
 */
void jit_init(void) {
    static _Atomic int state;
    int fresh = 0;
    if (!__c11_atomic_compare_exchange_strong(&state, &fresh, 1, __ATOMIC_ACQ_REL,
                                              __ATOMIC_ACQUIRE)) {
        while (__c11_atomic_load(&state, __ATOMIC_ACQUIRE) != 2)
            ;
        return;
    }
    const char* e = getenv("JS_JIT");
    int n         = e ? atoi(e) : JIT_THRESHOLD;
    if (n > 0 && make_gates()) {
        jit_window    = e ? 0 : JIT_WINDOW;
        jit_threshold = n;
    }
    __c11_atomic_store(&state, 2, __ATOMIC_RELEASE);
}

/**
 * Emit the end of the subroutine for writing that finds a new property: x4 is the entry of the
 * cache. The object takes the next shape, and the caller stores the value at once.
 * @param a (Asm*)
 * @param miss (Label)
 * @return (void)
 */
static void emit_new_place(Asm* a, Label miss) {
    a_cmpi(a, 0, 3, IC_ADD);
    a_bcc(a, CC_NE, miss);
    a_ldr(a, 3, 3, 0, 0);
    a_ubfx(a, 5, 3, 24, 8);
    a_andi(a, 5, 5, OF_NOEXT | OF_ISPROTO | OF_INLINE, 6);
    a_cmpi(a, 0, 5, OF_INLINE);
    a_bcc(a, CC_NE, miss);
    a_ubfx(a, 3, 3, 32, 8);
    a_ldr(a, 3, 5, 0, OFF(JSObject, shape));
    a_ldr(a, 2, 2, 5, OFF(Shape, n));
    a_cmp(a, 0, 2, 3);
    a_bcc(a, CC_HS, miss);
    a_ldr(a, 3, 5, 4, OFF(IC, next));
    a_str(a, 3, 5, 0, OFF(JSObject, shape));
    a_ldr(a, 3, 0, 0, OFF(JSObject, slots));
    a_add_lsl(a, 0, 0, 2, 3);
    a_ret(a);
}

/**
 * Emit a lookup in the property cache: x0 object, x1 inline cache; x0 becomes the value, the slot's
 * address or 0; changes x1 to x6 only.
 * @param a (Asm*)
 * @param at (Label)
 * @param write (bool)
 * @return (void)
 */
static void emit_lookup(Asm* a, Label at, bool write) {
    Label miss = label_new(a), other = label_new(a);
    bind(a, at);
    a_ldr(a, 3, 2, 0, OFF(JSObject, shape));
    a_ldr(a, 3, 3, 1, OFF(IC, key));
    if (write)
        a_addi(a, 1, 3, 3, FOR_SET);
    a_imm(a, 5, LOOKUP_MUL);
    a_mul(a, 1, 4, 2, 5);
    a_lsri(a, 4, 4, 7);
    a_eor(a, 1, 4, 4, 3);
    a_mul(a, 1, 4, 4, 5);
    _Static_assert(LOOKUP_CACHE == 1 << 10, "ten bits of the hash");
    a_ubfx(a, 4, 4, 32, 10);
    a_ldr(a, 3, 5, X_RT, OFF(JSRuntime, lookup));
    a_add_lsl(a, 4, 5, 4, 5);
    _Static_assert(OFF(IC, key) == 0 && OFF(IC, shape) == 8, "loaded as a pair");
    a_ldp(a, 5, 6, 4, 0);
    a_cmp(a, 1, 6, 2);
    a_bcc(a, CC_NE, miss);
    a_cmp(a, 1, 5, 3);
    a_bcc(a, CC_NE, miss);
    a_ldr(a, 2, 5, 4, OFF(IC, epoch));
    a_ldr(a, 2, 6, X_RT, OFF(JSRuntime, epoch));
    a_cmp(a, 0, 5, 6);
    a_bcc(a, CC_NE, miss);
    a_ldr(a, 2, 2, 4, OFF(IC, epoch) - 4);
    a_lsri32(a, 3, 2, 24);
    a_ubfx(a, 2, 2, 0, 24);
    a_cmpi(a, 0, 3, IC_OWN);
    a_bcc(a, CC_NE, other);
    a_ldr(a, 3, 0, 0, OFF(JSObject, slots));
    if (write) {
        a_add_lsl(a, 0, 0, 2, 3);
        a_ret(a);
        bind(a, other);
        emit_new_place(a, miss);
    } else {
        a_ldrx(a, 3, 0, 0, 2);
        a_ret(a);
        bind(a, other);
        a_cmpi(a, 0, 3, IC_PROTO);
        a_bcc(a, CC_NE, miss);
        a_ldr(a, 3, 0, 4, OFF(IC, holder));
        a_ldr(a, 3, 0, 0, OFF(JSObject, slots));
        a_ldrx(a, 3, 0, 0, 2);
        a_ret(a);
    }
    bind(a, miss);
    a_movz(a, 0, 0, 0);
    a_ret(a);
}

/**
 * Emit the code that every way out of the function shares.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_tails(Jit* j) {
    Asm* a = &j->a;
    emit_lookup(a, j->tail_lookup, false);
    emit_lookup(a, j->tail_place, true);
    bind(a, j->tail_bail);
    a_str(a, 3, 0, X_FRAME, OFF(Frame, pc));
    a_movz(a, 0, JX_BAIL, 0);
    a_b(a, j->tail_exit);
    bind(a, j->tail_return);
    Label mixed = label_new(a);
    a_cmpi(a, 0, 1, FR_ENTRY);
    a_bcc(a, CC_NE, mixed);
    a_subi(a, 1, X_FRAME, X_FRAME, sizeof(Frame));
    a_str(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_mov(a, 1, 0);
    a_movz(a, 0, JX_RETURN, 0);
    a_b(a, j->tail_exit);
    bind(a, mixed);
    Label plain = label_new(a), inner = label_new(a), leave = label_new(a), learn = label_new(a);
    a_movz(a, 2, FR_CONSTRUCT, 0);
    a_and(a, 0, 2, 1, 2);
    a_cbz(a, 0, 2, plain);
    a_cmpi(a, 1, 0, (u32)JS_UNDEFINED);
    a_bcc(a, CC_NE, learn);
    a_ldr(a, 3, 3, X_FRAME, OFF(Frame, this_val));
    a_mov(a, 4, 1);
    emit_fits(a, 3, learn);
    a_mov(a, 1, 4);
    a_mov(a, 0, 3);
    a_b(a, plain);
    bind(a, learn);
    a_mov(a, 1, 0);
    a_imm(a, 0, (u64)(uintptr_t)j->c->script->cx);
    a_imm(a, 16, (u64)(uintptr_t)jh_construct_result);
    a_call(a, 16);
    a_ldr(a, 0, 1, X_FRAME, OFF(Frame, flags));
    a_ldr(a, 3, 16, X_FRAME, OFF(Frame, ret_native));
    bind(a, plain);
    a_movz(a, 2, FR_ENTRY, 0);
    a_and(a, 0, 2, 1, 2);
    a_mov(a, 1, 0);
    a_cbz(a, 0, 2, inner);
    a_subi(a, 1, X_FRAME, X_FRAME, sizeof(Frame));
    a_str(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_movz(a, 0, JX_RETURN, 0);
    a_b(a, j->tail_exit);
    bind(a, inner);
    a_cbz(a, 1, 16, leave);
    a_subi(a, 1, X_FRAME, X_FRAME, sizeof(Frame));
    a_str(a, 3, X_FRAME, X_RT, OFF(JSRuntime, fp));
    a_ldr(a, 3, X_REGS, X_FRAME, OFF(Frame, regs));
    a_br(a, 16);
    bind(a, leave);
    a_movz(a, 0, JX_LEAVE, 0);
    a_b(a, j->tail_exit);
    bind(a, j->tail_throw);
    a_movz(a, 0, JX_THROW, 0);
    bind(a, j->tail_exit);
    a_imm(a, 17, (u64)(uintptr_t)g_exit);
    a_br(a, 17);
}

/**
 * Put the numbers and then the shapes that the code compares with behind it.
 * @param j (Jit*)
 * @return (void)
 */
static void emit_shapes(Jit* j) {
    Asm* a = &j->a;
    asm_align(a);
    for (size_t i = 0; i < j->numbers.n; i++) {
        bind(a, j->numbers.p[i].at);
        asm_data64(a, j->numbers.p[i].v);
    }
    for (size_t i = 0; i < j->shapes.n; i++) {
        bind(a, j->shapes.p[i].at);
        asm_data64(a, (u64)(uintptr_t)j->shapes.p[i].cell);
    }
}

/**
 * Emit one block.
 * @param j (Jit*)
 * @param n (u32)
 * @param falls (bool)
 * @return (bool)
 */
static bool emit_block(Jit* j, u32 n, bool falls) {
    const JitBlock* b = &j->f.blocks[n];
    BlockCode* bc     = &j->blocks[n];
    if (!falls || b->njumps > 1 || b->external) {
        if (!falls)
            forget_all(j);
        hold_at(j, n);
        if (falls)
            emit_edge(j, &j->h, n);
        j->h = bc->hold;
    }
    bind(&j->a, bc->label);
    j->block    = b;
    j->lit      = (Literal){0};
    j->positive = NOREG;
    memcpy(j->t, b->types, j->f.nregs * sizeof(Types));
    for (u32 i = 0; i < j->h.n; i++)
        if (j->h.v[i].raw)
            j->t[j->h.v[i].reg] = TY_INT;
    u32 number = j->f.ins_at[b->start];
    for (u32 pc = b->start; pc < b->end; number++) {
        j->i        = jit_ins(&j->f, pc);
        j->live_in  = j->f.live_in + (size_t)number * j->f.words;
        j->live_out = j->f.live_out + (size_t)number * j->f.words;
        j->pinned_g = j->pinned_f = 0;
        j->bail_ok                = false;
        if (j->lit.count && j->i.op != OP_INITFIELD && j->i.op != OP_ARRPUSH &&
            jflow_mentions(j->i, j->lit.reg))
            j->lit.count = 0;
        u32 positive = j->positive;
        emit_ins(j);
        if (positive == j->positive && positive != NOREG &&
            (j->i.op == OP_FILLUNDEF || jflow_mentions(j->i, positive)))
            j->positive = NOREG;
        jflow_step(&j->f, j->i, j->t);
        if (j->made_int)
            j->t[j->i.p[1]] = TY_INT;
        j->made_int = false;
        forget_dead(j);
        pc += j->i.len;
    }
    return !jflow_ends(j->i.op) && jflow_known(j->i.op);
}

/**
 * Order entries by pc, for qsort.
 * @param x (const void*)
 * @param y (const void*)
 * @return (int)
 */
static int by_pc(const void* x, const void* y) {
    const JitEntry *a = x, *b = y;
    return a->pc < b->pc ? -1 : a->pc > b->pc;
}

/**
 * Move finished code to executable memory and hang it on the function.
 * @param j (Jit*)
 * @return (bool)
 */
static bool install(Jit* j) {
    if (!asm_resolve(&j->a))
        return false;
    u8* mem = place_code(&j->a);
    if (!mem)
        return false;
    JitCode* code  = xcalloc(1, sizeof(JitCode));
    code->mem      = mem;
    code->size     = asm_size(&j->a);
    code->nentries = (u32)j->entries.n;
    code->nshapes  = (u32)j->shapes.n;
    code->shapes   = code->size - code->nshapes * 8;
    code->entries  = j->entries.p;
    code->next     = j->c->jit;
    code->codes    = j->f.codes;
    code->ncodes   = j->f.codes ? j->f.ncodes : 0;
    j->entries.p   = NULL;
    j->f.codes     = NULL;
    for (u32 i = 0; i < code->nentries; i++)
        code->entries[i].at = asm_offset(&j->a, code->entries[i].at);
    qsort(code->entries, code->nentries, sizeof(JitEntry), by_pc);
    j->c->jit       = code;
    j->c->jit_entry = mem + code->entries[0].at;
    return true;
}

/**
 * Compile a function for what the interpreter has seen in it; false when that is not possible.
 * @param c (FnCode*)
 * @return (bool)
 */
bool jit_compile(FnCode* c) {
    Jit* j = xcalloc(1, sizeof(Jit));
    j->c   = c;
    if (!jflow_build(&j->f, c)) {
        free(j);
        return false;
    }
    Asm* a         = &j->a;
    j->blocks      = xcalloc(j->f.nblocks, sizeof(BlockCode));
    j->tail_bail   = label_new(a);
    j->tail_exit   = label_new(a);
    j->tail_throw  = label_new(a);
    j->tail_return = label_new(a);
    j->tail_lookup = label_new(a);
    j->tail_place  = label_new(a);
    for (u32 n = 0; n < j->f.nblocks; n++)
        j->blocks[n].label = label_new(a);
    bool falls = false;
    for (u32 n = 0; n < j->f.nblocks; n++)
        if (!j->f.blocks[n].cold)
            falls = j->f.blocks[n].reached && emit_block(j, n, falls);
    for (u32 n = 0; n < j->f.nblocks; n++)
        if (j->f.blocks[n].cold && j->f.blocks[n].reached && emit_block(j, n, false)) {
            if (j->i.calm)
                emit_leave(j);
            else
                emit_jump_to(j, n + 1);
        }
    for (size_t i = 0; i < j->stubs.n; i++) {
        Stub s = j->stubs.p[i];
        bind(a, s.at);
        s.emit(j, &s);
    }
    emit_entries(j);
    emit_tails(j);
    emit_shapes(j);
    bool ok = install(j);
    asm_free(a);
    vec_free(&j->stubs);
    vec_free(&j->entries);
    vec_free(&j->shapes);
    vec_free(&j->numbers);
    free(j->blocks);
    jflow_free(&j->f);
    free(j);
    return ok;
}

/**
 * Find the code that continues at pc with everything in memory; NULL when there is none.
 * @param c (const FnCode*)
 * @param pc (u32)
 * @return (void*)
 */
void* jit_entry_at(const FnCode* c, u32 pc) {
    const JitCode* code = c->jit;
    if (!code || !c->jit_entry)
        return NULL;
    u32 lo = 0, hi = code->nentries;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (code->entries[mid].pc < pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < code->nentries && code->entries[lo].pc == pc ? code->mem + code->entries[lo].at
                                                             : NULL;
}
