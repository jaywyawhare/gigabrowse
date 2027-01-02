#include "jit.h"
#include "os.h"
#include "wasm_jit.h"
#include <stdatomic.h>
#include <stddef.h>

#define MAX_WORDS (1u << 25)

#define AT(T, f) ((u32)offsetof(T, f))

struct WNative {
    u8* mem;
    u32 size, n;
    u32* at;
    WObj* objs;
    _Atomic u64 words;
};

typedef struct WRegs {
    u64 g[8];
    WSlot v[8][2];
} WRegs;

int wasm_compiler = 1;

static struct {
    bool ready;
    u32* words;
    u32 n, at[WS_COUNT];
    u8* mem;
    u32 after_enter, after_switch;
} g_stubs;

typedef u64 (*WEnter)(void* code, WSlot* fp, WInst* in, WRegs* regs, const WFunc* f);

/**
 * Call a function that has no machine code of its own: a host function, or one that is interpreted.
 * @param f (const WFunc*)
 * @param s (WSlot*) its frame
 * @param regs (WRegs*) the arguments in registers; the result comes back in the first
 * @return (u64) 0: it threw
 */
static u64 call_out(const WFunc* f, WSlot* s, WRegs* regs) {
    const WSig* sig = f->sig;
    JSContext* cx   = f->inst->cx;
    WArgs at        = {0};
    for (u32 i = 0; i < sig->np; i++) {
        WPlace p = warg_next(&at, sig->params[i]);
        if (p.reg != NOREG && p.cls == RC_G)
            s[p.slot].u = regs->g[p.reg];
        else if (p.reg != NOREG)
            memcpy(&s[p.slot], regs->v[p.reg], p.cls == RC_V ? 16 : 8);
    }
    cx->rt->wasm->top = s + MAX(sig->pslots, sig->rslots);
    if (!(f->code ? wasm_run(cx, f, s) : wasm_call_host(cx, f, s)))
        return 0;
    if (sig->nr == 1) {
        regs->g[0] = s[0].u;
        memcpy(regs->v[0], s, sig->results[0] == WT_V128 ? 16 : 8);
    }
    return 1;
}

/**
 * Throw the error of a trap.
 * @param in (WInst*)
 * @param msg (const char*)
 * @return (u64)
 */
static u64 trap(WInst* in, const char* msg) {
    wasm_trap(in->cx, msg);
    return WN_TRAPPED;
}

/**
 * Raise one of the traps that compiled code finds itself.
 * @param in (WInst*)
 * @param kind (u32)
 * @param fp (WSlot*)
 * @return (void)
 */
static void raise_trap(WInst* in, u32 kind, WSlot* fp) {
    static const char* const text[] = {[WTRAP_UNREACHABLE] = "unreachable",
                                       [WTRAP_MEMORY]      = "memory access out of bounds",
                                       [WTRAP_DIV_ZERO]    = "divide by zero",
                                       [WTRAP_REM_ZERO]    = "remainder by zero",
                                       [WTRAP_OVERFLOW]    = "divide result unrepresentable",
                                       [WTRAP_CONVERT]   = "float unrepresentable in integer range",
                                       [WTRAP_TABLE]     = "table index is out of bounds",
                                       [WTRAP_SIGNATURE] = "function signature mismatch",
                                       [WTRAP_NULL_REF]  = "rethrowing null value",
                                       [WTRAP_UNALIGNED] =
                                           "operation does not support unaligned accesses"};
    in->st->top                     = fp;
    trap(in, text[kind]);
}

/**
 * The stack is full.
 * @param in (WInst*)
 * @param fp (WSlot*)
 * @return (void)
 */
static void overflow(WInst* in, WSlot* fp) {
    in->st->top = MIN(fp, in->st->stack_end);
    jerr_range(in->cx, "Maximum call stack size exceeded");
}

/**
 * Look at the interrupt.
 * @param in (WInst*)
 * @param top (WSlot*)
 * @return (u64) 0: stop
 */
static u64 poll(WInst* in, WSlot* top) {
    JSRuntime* rt = in->cx->rt;
    rt->budget -= WPOLL;
    in->st->top = top;
    return rt->budget >= 0 || jerr_interrupt(in->cx);
}

/**
 * memory.copy.
 * @param in (WInst*)
 * @param dst (u32)
 * @param src (u32)
 * @param n (u32)
 * @return (u64) WOutcome
 */
u64 wn_mem_copy(WInst* in, u32 dst, u32 src, u32 n) {
    const WSlot s[] = {{.u = dst}, {.u = src}, {.u = n}};
    const char* bad = wasm_bulk_memory(in, WI_MEM_COPY, s, 0);
    return bad ? trap(in, bad) : WN_FINE;
}

/**
 * memory.fill.
 * @param in (WInst*)
 * @param dst (u32)
 * @param v (u32)
 * @param n (u32)
 * @return (u64) WOutcome
 */
u64 wn_mem_fill(WInst* in, u32 dst, u32 v, u32 n) {
    const WSlot s[] = {{.u = dst}, {.u = v}, {.u = n}};
    const char* bad = wasm_bulk_memory(in, WI_MEM_FILL, s, 0);
    return bad ? trap(in, bad) : WN_FINE;
}

/**
 * memory.init.
 * @param in (WInst*)
 * @param dst (u32)
 * @param src (u32)
 * @param n (u32)
 * @param seg (u32)
 * @return (u64) WOutcome
 */
u64 wn_mem_init(WInst* in, u32 dst, u32 src, u32 n, u32 seg) {
    const WSlot s[] = {{.u = dst}, {.u = src}, {.u = n}};
    const char* bad = wasm_bulk_memory(in, WI_MEM_INIT, s, seg);
    return bad ? trap(in, bad) : WN_FINE;
}

/**
 * memory.grow; the old size goes into the slot s.
 * @param in (WInst*)
 * @param pages (u32)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u64) WOutcome
 */
u64 wn_mem_grow(WInst* in, u32 pages, WSlot* s, WSlot* top) {
    in->st->top = top;
    s->u        = (u32)wasm_memory_grow(in->cx, in->mem0, pages);
    return WN_FINE;
}

/**
 * data.drop and elem.drop.
 * @param in (WInst*)
 * @param data (u32)
 * @param seg (u32)
 * @return (u64) WOutcome
 */
u64 wn_drop(WInst* in, u32 data, u32 seg) {
    (data ? in->ndatas : in->nelems)[seg] = 0;
    return WN_FINE;
}

/**
 * The table instructions, on the slots at s.
 * @param in (WInst*)
 * @param op_table (u32) the instruction, and the table in the upper half
 * @param word (u32) that follows the instruction
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u64) WOutcome
 */
u64 wn_table(WInst* in, u32 op_table, u32 word, WSlot* s, WSlot* top) {
    const WIns i[]  = {{.op = (u16)op_table, .b = (u16)(op_table >> 16)}, {.u = word}};
    in->st->top     = top;
    const char* bad = wasm_table_op(in->cx, in, i, s);
    return bad ? trap(in, bad) : WN_FINE;
}

/**
 * ref.func, into the slot s.
 * @param in (WInst*)
 * @param func (u32)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u64) WOutcome
 */
u64 wn_ref_func(WInst* in, u32 func, WSlot* s, WSlot* top) {
    in->st->top = top;
    s->u        = wasm_func_obj(in->cx, &in->funcs[func]);
    return WN_FINE;
}

/**
 * throw, with the values at s.
 * @param in (WInst*)
 * @param tag (u32)
 * @param s (const WSlot*)
 * @param top (WSlot*)
 * @return (u64) WOutcome
 */
u64 wn_throw(WInst* in, u32 tag, const WSlot* s, WSlot* top) {
    in->st->top = top;
    wasm_raise(in->cx, in->tags[tag], s);
    return WN_THROWN;
}

/**
 * memory.atomic.wait and notify, on the slots at s.
 * @param in (WInst*)
 * @param sub (u32)
 * @param offset (u32)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u64) WOutcome
 */
u64 wn_atomic(WInst* in, u32 sub, u32 offset, WSlot* s, WSlot* top) {
    in->st->top     = top;
    const char* bad = wasm_atomic(in, sub, offset, s);
    return !bad ? WN_FINE : *bad ? trap(in, bad) : WN_TRAPPED;
}

/**
 * throw_ref and rethrow; v is not null.
 * @param in (WInst*)
 * @param v (u64)
 * @param top (WSlot*)
 * @return (u64) WOutcome
 */
u64 wn_throw_ref(WInst* in, u64 v, WSlot* top) {
    in->st->top = top;
    js_throw(in->cx, v);
    return WN_THROWN;
}

typedef struct WLanding {
    const u8* pc;
    u64* frame;
} WLanding;

/**
 * Number of the function that has the code at a return address.
 * @param n (const WNative*)
 * @param at (u32) bytes from the start
 * @return (u32)
 */
static u32 function_at(const WNative* n, u32 at) {
    u32 lo = 0, hi = n->n;
    while (lo + 1 < hi) {
        u32 mid = (lo + hi) / 2;
        if (n->at[mid] < at)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

/**
 * Find the handler of the pending exception, going up from a machine frame.
 * @param in (WInst*) the instance that runs there
 * @param frame (u64*) of a subroutine that compiled code has called
 * @return (WLanding) pc NULL: there is none before the next C function
 */
static WLanding unwind(WInst* in, u64* frame) {
    JSContext* cx = in->cx;
    if (cx->rt->terminating || js_stopped(cx))
        return (WLanding){0};
    JSValue v = cx->rt->exc;
    WExn* e   = wasm_opaque(cx, v, WC_EXCEPTION);
    for (;;) {
        const u8* back = (const u8*)(uintptr_t)frame[1];
        frame          = (u64*)(uintptr_t)frame[0];
        if (back == g_stubs.mem + g_stubs.after_enter)
            return (WLanding){0};
        if (back == g_stubs.mem + g_stubs.after_switch) {
            in = (WInst*)(uintptr_t)frame[2];
            continue;
        }
        const WNative* n = in->mod->native;
        u32 at = (u32)(back - n->mem), f = function_at(n, at);
        const WCode* code = &in->mod->codes[f];
        const WObj* o     = &n->objs[f];
        if (!code->nhandlers)
            continue;
        u32 k = 0;
        while (k < o->nsites && n->at[f] + o->sites[k].at * 4 != at)
            k++;
        if (k == o->nsites)
            panic("wasm: an exception from nowhere");
        const WHandler* h = wasm_find_handler(in, code, o->sites[k].pc, e);
        if (!h)
            continue;
        js_take_exception(cx);
        wasm_land(h, (WSlot*)(uintptr_t)frame[2], v, e);
        return (WLanding){n->mem + n->at[f] + o->lands[h - code->handlers] * 4, frame};
    }
}

/**
 * Call a C function from a subroutine.
 * @param a (Asm*)
 * @param fn (void*)
 * @return (void)
 */
static void call_c(Asm* a, void* fn) {
    a_imm(a, X_T1, (u64)(uintptr_t)fn);
    a_blr(a, X_T1);
}

/**
 * Open a machine frame.
 * @param a (Asm*)
 * @param size (u32)
 * @return (void)
 */
static void open_frame(Asm* a, u32 size) {
    ins(a, 0xA9807BFD | ((0u - size / 8) & 127) << 15);
    ins(a, 0x910003FD);
}

/**
 * Close it.
 * @param a (Asm*)
 * @param size (u32)
 * @return (void)
 */
static void close_frame(Asm* a, u32 size) { ins(a, 0xA8C07BFD | (size / 8) << 15); }

/**
 * Store or load the registers of arguments, x0 to x7 and v0 to v7, at [n + off].
 * @param a (Asm*)
 * @param load (bool)
 * @param n (u32)
 * @param off (u32)
 * @return (void)
 */
static void argument_registers(Asm* a, bool load, u32 n, u32 off) {
    for (u32 r = 0; r < 8; r += 2)
        (load ? a_ldp : a_stp)(a, r, r + 1, n, (i32)(off + r * 8));
    for (u32 r = 0; r < 8; r += 2)
        ins(a, (load ? A_LDP_Q : A_STP_Q) | (off + 64 + r * 16) / 16 << 15 | (r + 1) << 10 |
                   n << 5 | r);
}

enum { ENTER_FRAME = 192, ENTER_STATE = 160 };

/**
 * Emit the way from C into compiled code and back: see WEnter.
 * @param a (Asm*)
 * @param fail (Label) where compiled code that failed goes on
 * @return (void)
 */
static void emit_enter(Asm* a, Label fail) {
    Label out = label_new(a);
    ins(a, 0xD10003FF | ENTER_FRAME << 10);
    a_stp(a, 29, 30, SP, 0);
    ins(a, 0x910003FD);
    for (u32 r = 0; r < 10; r += 2)
        a_stp(a, 19 + r, 20 + r, SP, (i32)(16 + r * 8));
    for (u32 r = 0; r < 8; r += 2)
        a_stpd(a, 8 + r, 9 + r, SP, (i32)(96 + r * 8));
    a_ldr(a, 3, 9, 2, AT(WInst, st));
    a_ldr(a, 3, 10, 9, AT(WState, exit_sp));
    a_stp(a, 9, 10, SP, ENTER_STATE);
    a_str(a, 3, 3, SP, ENTER_STATE + 16);
    a_addi(a, 1, 10, SP, 0);
    a_str(a, 3, 10, 9, AT(WState, exit_sp));
    a_mov(a, X_FP, 1);
    a_mov(a, X_INST, 2);
    a_ldr(a, 3, X_MEM, 2, AT(WInst, mem));
    a_movz(a, X_TICKS, WPOLL, 0);
    a_mov(a, X_T0, 4);
    a_mov(a, X_T1, 0);
    a_mov(a, 9, 3);
    argument_registers(a, true, 9, 0);
    a_blr(a, X_T1);
    g_stubs.after_enter = (u32)a->code.n * 4;
    a_ldr(a, 3, 9, SP, ENTER_STATE + 16);
    a_str(a, 3, 0, 9, 0);
    ins(a, A_STR_Q | 64 / 16 << 10 | 9 << 5 | 0);
    a_movz(a, 0, 1, 0);
    a_b(a, out);
    bind(a, fail);
    a_ldr(a, 3, 9, X_INST, AT(WInst, st));
    a_ldr(a, 3, 10, 9, AT(WState, exit_sp));
    ins(a, 0x9100015F);
    a_movz(a, 0, 0, 0);
    bind(a, out);
    a_ldp(a, 9, 10, SP, ENTER_STATE);
    a_str(a, 3, 10, 9, AT(WState, exit_sp));
    for (u32 r = 0; r < 10; r += 2)
        a_ldp(a, 19 + r, 20 + r, SP, (i32)(16 + r * 8));
    for (u32 r = 0; r < 8; r += 2)
        a_ldpd(a, 8 + r, 9 + r, SP, (i32)(96 + r * 8));
    a_ldp(a, 29, 30, SP, 0);
    ins(a, 0x910003FF | ENTER_FRAME << 10);
    a_ret(a);
}

/**
 * Emit what calls functions without machine code and those of other instances.
 * @param a (Asm*)
 * @param thrown (Label)
 * @return (void)
 */
static void emit_entries(Asm* a, Label thrown) {
    enum { FRAME = 16 + sizeof(WRegs) };

    g_stubs.at[WS_THUNK] = (u32)a->code.n;
    open_frame(a, FRAME);
    argument_registers(a, false, SP, 16);
    a_mov(a, 0, X_T0);
    a_mov(a, 1, X_FP);
    a_addi(a, 1, 2, SP, 16);
    call_c(a, (void*)call_out);
    a_cbz(a, 1, 0, thrown);
    a_ldr(a, 3, 0, SP, 16);
    ins(a, A_LDR_Q | (16 + 64) / 16 << 10 | SP << 5 | 0);
    close_frame(a, FRAME);
    a_ret(a);
    g_stubs.at[WS_SWITCH] = (u32)a->code.n;
    open_frame(a, 48);
    a_stp(a, X_INST, X_MEM, SP, 16);
    a_ldr(a, 3, X_INST, X_T0, AT(WFunc, inst));
    a_ldr(a, 3, 9, X_INST, AT(WInst, obj));
    a_str(a, 3, 9, SP, 32);
    a_ldr(a, 3, X_MEM, X_INST, AT(WInst, mem));
    a_ldr(a, 3, X_T1, X_T0, AT(WFunc, own));
    a_blr(a, X_T1);
    g_stubs.after_switch = (u32)a->code.n * 4;
    a_ldp(a, X_INST, X_MEM, SP, 16);
    close_frame(a, 48);
    a_ret(a);
}

/**
 * Emit the subroutine that calls C functions which may fail, and the search for a handler.
 * @param a (Asm*)
 * @param thrown (Label)
 * @param fail (Label)
 * @return (void)
 */
static void emit_help(Asm* a, Label thrown, Label fail) {
    g_stubs.at[WS_HELP] = (u32)a->code.n;
    open_frame(a, 16);
    a_blr(a, X_T1);
    a_cbz(a, 1, 0, thrown);
    a_cmpi(a, 1, 0, WN_FINE);
    a_bcc(a, CC_NE, fail);
    close_frame(a, 16);
    a_ret(a);
    bind(a, thrown);
    a_mov(a, 0, X_INST);
    a_mov(a, 1, 29);
    call_c(a, (void*)unwind);
    a_cbz(a, 1, 0, fail);
    ins(a, 0x9100003F);
    a_mov(a, 29, 1);
    a_ldp(a, X_FP, X_INST, 29, 16);
    a_ldr(a, 3, X_MEM, X_INST, AT(WInst, mem));
    a_movz(a, X_TICKS, WPOLL, 0);
    a_br(a, 0);
}

/**
 * Emit the subroutine that looks at the interrupt and changes no register.
 * @param a (Asm*)
 * @param fail (Label)
 * @return (void)
 */
static void emit_poll(Asm* a, Label fail) {
    enum { FLOATS = 16 + 18 * 8, FRAME = FLOATS + 32 * 16 };

    g_stubs.at[WS_POLL] = (u32)a->code.n;
    ins(a, 0xD10003FF | FRAME << 10);
    a_stp(a, 29, 30, SP, 0);
    ins(a, 0x910003FD);
    for (int load = 0; load < 2; load++) {
        for (u32 r = 0; r < 18; r += 2)
            (load ? a_ldp : a_stp)(a, r, r + 1, SP, (i32)(16 + r * 8));
        for (u32 r = 0; r < 32; r += 2)
            ins(a, (load ? A_LDP_Q : A_STP_Q) | (FLOATS + r * 16) / 16 << 15 | (r + 1) << 10 |
                       SP << 5 | r);
        if (load)
            break;
        a_mov(a, 0, X_INST);
        a_add_lsl(a, 1, X_FP, X_T0, 3);
        call_c(a, (void*)poll);
        a_cbz(a, 1, 0, fail);
        a_movz(a, X_TICKS, WPOLL, 0);
    }
    a_ldp(a, 29, 30, SP, 0);
    ins(a, 0x910003FF | FRAME << 10);
    a_ret(a);
}

/**
 * Emit the ends of a call: traps and a full stack.
 * @param a (Asm*)
 * @param fail (Label)
 * @return (void)
 */
static void emit_ends(Asm* a, Label fail) {
    g_stubs.at[WS_OOB] = (u32)a->code.n;
    a_movz(a, 0, WTRAP_MEMORY, 0);
    g_stubs.at[WS_TRAP] = (u32)a->code.n;
    a_mov(a, 1, 0);
    a_mov(a, 0, X_INST);
    a_mov(a, 2, X_FP);
    call_c(a, (void*)raise_trap);
    a_b(a, fail);
    g_stubs.at[WS_OVERFLOW] = (u32)a->code.n;
    a_mov(a, 0, X_INST);
    a_mov(a, 1, X_FP);
    call_c(a, (void*)overflow);
    a_b(a, fail);
}

/**
 * An access of compiled code to its memory that is out of bounds becomes a trap.
 * @param pc (u64)
 * @param regs (const u64*)
 * @param at (u64)
 * @return (u64) where to go on; 0: it is something else
 */
static u64 on_fault(u64 pc, const u64* regs, u64 at) {
    if (!jit_mem_is_wasm(pc) || at - regs[X_MEM] >= WREACH)
        return 0;
    return (u64)(uintptr_t)g_stubs.mem + g_stubs.at[WS_OOB] * 4;
}

/**
 * Make the subroutines; runs once.
 * @return (void)
 */
static void prepare(void) {
#ifndef __aarch64__
    return;
#endif
    const char *all = getenv("JS_JIT"), *own = getenv("JS_WASM");
    if ((all && !atoi(all)) || (own && !atoi(own)) || !jit_mem_init())
        return;
    Asm a      = {0};
    Label fail = label_new(&a), thrown = label_new(&a);
    emit_enter(&a, fail);
    emit_entries(&a, thrown);
    emit_help(&a, thrown, fail);
    emit_poll(&a, fail);
    emit_ends(&a, fail);
    if (!wjit_resolve(&a))
        panic("wasm: subroutines are too large");
    g_stubs.words = a.code.p;
    g_stubs.n     = (u32)a.code.n;
    vec_free(&a.labels);
    vec_free(&a.fixups);
    g_stubs.mem   = jit_mem_new_wasm(g_stubs.words, g_stubs.n);
    g_stubs.ready = g_stubs.mem && os_code_faults(on_fault);
}

/**
 * Whether this process can compile WebAssembly.
 * @return (bool)
 */
bool wasm_native_ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, prepare);
    return g_stubs.ready;
}

/**
 * Emit the stub of a function without machine code: it calls it through its WFunc.
 * @param a (Asm*)
 * @param func (u32)
 * @return (void)
 */
static void emit_stub(Asm* a, u32 func) {
    a_ldr(a, 3, X_T0, X_INST, AT(WInst, funcs));
    a_imm(a, X_T1, (u64)func * sizeof(WFunc));
    a_add(a, 1, X_T0, X_T0, X_T1);
    i64 d = (i64)g_stubs.at[WS_THUNK] - (i64)a->code.n;
    ins(a, 0x14000000 | ((u32)d & 0x3FFFFFF));
}

/**
 * Put the functions one behind the other and let their calls find each other.
 * @param m (const WModule*)
 * @param n (WNative*)
 * @param a (Asm*)
 * @return (void)
 */
static void put_together(const WModule* m, WNative* n, Asm* a) {
    size_t total = g_stubs.n;
    for (u32 i = 0; i < n->n; i++)
        total += (n->objs[i].code ? n->objs[i].n : 8) + 4;
    vec_reserve(&a->code, total);
    memcpy(a->code.p, g_stubs.words, (size_t)g_stubs.n * 4);
    a->code.n = g_stubs.n;
    for (u32 i = 0; i < n->n; i++) {
        const WObj* o = &n->objs[i];
        while (a->code.n % 4)
            ins(a, 0);
        n->at[i] = (u32)a->code.n * 4;
        if (!o->code) {
            emit_stub(a, m->ifuncs + i);
            continue;
        }
        memcpy(a->code.p + a->code.n, o->code, (size_t)o->n * 4);
        a->code.n += o->n;
    }
    n->at[n->n] = (u32)a->code.n * 4;
    for (u32 i = 0; i < n->n; i++) {
        const WObj* o = &n->objs[i];
        for (u32 k = 0; k < o->nfixes; k++) {
            u32 at = n->at[i] / 4 + o->fixes[k].at, func = o->fixes[k].func;
            u32 to = func >= WFIX_STUB ? g_stubs.at[func - WFIX_STUB] : n->at[func - m->ifuncs] / 4;
            a->code.p[at] |= (to - at) & 0x3FFFFFF;
        }
    }
}

/**
 * Make room for the machine code of the functions of a module that is being compiled.
 * @param m (const WModule*)
 * @return (WNative*) NULL: the module will be interpreted
 */
WNative* wasm_native_new(const WModule* m) {
    if (!wasm_compiler || !m->ncodes || !wasm_native_ready())
        return NULL;
    WNative* n = xcalloc(1, sizeof *n);
    n->n       = m->ncodes;
    n->at      = xreallocarray(NULL, n->n + 1, sizeof *n->at);
    n->objs    = xcalloc(n->n, sizeof *n->objs);
    return n;
}

/**
 * Compile a function that has been validated.
 * @param j (WJit*) of the thread
 * @param n (WNative*)
 * @param m (const WModule*)
 * @param i (u32) among those that the module defines
 * @return (void)
 */
void wasm_native_function(WJit* j, WNative* n, const WModule* m, u32 i) {
    if (atomic_load(&n->words) >= MAX_WORDS ||
        !wjit_compile(j, m, m->ifuncs + i, &m->codes[i], &n->objs[i]))
        n->objs[i] = (WObj){0};
    else
        atomic_fetch_add(&n->words, n->objs[i].n);
}

/**
 * Give the finished code its place in executable memory.
 * @param m (WModule*)
 * @param n (WNative*)
 * @return (void)
 */
void wasm_native_install(WModule* m, WNative* n) {
    Asm a = {0};
    if (atomic_load(&n->words) < MAX_WORDS)
        put_together(m, n, &a);
    if (a.code.n && a.code.n < MAX_WORDS)
        n->mem = jit_mem_new_wasm(a.code.p, (u32)a.code.n);
    n->size = (u32)a.code.n * 4;
    vec_free(&a.code);
    m->native = n;
    for (u32 i = 0; i < n->n; i++) {
        WObj* o = &n->objs[i];
        if (n->mem && o->code) {
            m->codes[i].mc = n->mem + n->at[i];
            free(m->codes[i].ins);
            m->codes[i].ins = NULL;
        }
        free(o->code);
        free(o->fixes);
        o->code  = NULL;
        o->fixes = NULL;
    }
    if (!n->mem)
        wasm_native_free(m);
}

/**
 * Free machine code.
 * @param n (WNative*)
 * @return (void)
 */
void wasm_native_drop(WNative* n) {
    if (n->mem)
        jit_mem_free(n->mem, n->size);
    for (u32 i = 0; i < n->n; i++) {
        free(n->objs[i].code);
        free(n->objs[i].fixes);
        free(n->objs[i].sites);
        free(n->objs[i].lands);
    }
    free(n->objs);
    free(n->at);
    free(n);
}

/**
 * Free the machine code of a module.
 * @param m (WModule*)
 * @return (void)
 */
void wasm_native_free(WModule* m) {
    if (m->native)
        wasm_native_drop(m->native);
    m->native = NULL;
}

/**
 * Tell the functions of a new instance where their code is.
 * @param in (WInst*)
 * @return (void)
 */
void wasm_native_link(WInst* in) {
    if (!wasm_native_ready())
        return;
    in->switcher = g_stubs.mem + (size_t)g_stubs.at[WS_SWITCH] * 4;
    in->c_limit  = in->cx->rt->stack_limit;
    in->s_limit  = in->st->stack_end;
    for (u32 i = 0; i < in->mod->nfuncs; i++) {
        WFunc* f = &in->funcs[i];
        f->canon = f->sig->canon;
        f->own   = f->code && f->code->mc ? (void*)(uintptr_t)f->code->mc
                                          : g_stubs.mem + (size_t)g_stubs.at[WS_THUNK] * 4;
        f->entry = f->inst == in ? f->own : in->switcher;
    }
}

/**
 * Run a function with machine code on the arguments at base; the results replace them.
 * @param f (const WFunc*)
 * @param base (WSlot*)
 * @return (bool) false: an exception is pending
 */
bool wasm_native_run(const WFunc* f, WSlot* base) {
    const WSig* sig       = f->sig;
    WInst* in             = f->inst;
    volatile JSValue keep = in->obj;
    WRegs regs;
    WArgs at = {0};
    if (base + f->code->nslots > in->st->stack_end) {
        overflow(in, base);
        return false;
    }
    for (u32 i = 0; i < sig->np; i++) {
        WPlace p = warg_next(&at, sig->params[i]);
        if (p.reg != NOREG && p.cls == RC_G)
            regs.g[p.reg] = base[p.slot].u;
        else if (p.reg != NOREG)
            memcpy(regs.v[p.reg], &base[p.slot], p.cls == RC_V ? 16 : 8);
    }
    in->c_limit  = in->cx->rt->stack_limit;
    WEnter enter = (WEnter)(void*)g_stubs.mem;
    if (!enter((void*)(uintptr_t)f->code->mc, base, in, &regs, f))
        return false;
    if (sig->nr == 1 && (wasm_is_float(sig->results[0]) || sig->results[0] == WT_V128))
        memcpy(base, regs.v[0], sig->results[0] == WT_V128 ? 16 : 8);
    else if (sig->nr == 1)
        base[0].u = regs.g[0];
    (void)keep;
    return true;
}
