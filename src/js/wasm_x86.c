#include "wasm_x86.h"
#include <stddef.h>

#ifdef JIT_X86

#define AT(T, f) ((i32)offsetof(T, f))
#define MAX_INS (1u << 20)

/**
 * Give up the frame of the function; what is in eax stays.
 * @param x (X86*)
 * @return (void)
 */
static void drop_frame(X86* x) {
    x_byte(x, 0x41);
    x_byte(x, 0x5C);
    x_byte(x, 0x5B);
    x_byte(x, 0x5D);
}

/**
 * Leave the function with a status.
 * @param x (X86*)
 * @param status (u32)
 * @return (void)
 */
static void leave_with(X86* x, u32 status) {
    x_imm(x, XAX, status);
    x_jump(x, XCC_ALWAYS, XTO_LEAVE);
}

/**
 * Go on only when what was called returned XST_OK.
 * @param x (X86*)
 * @return (void)
 */
static void check_status(X86* x) {
    x_rr(x, 0, 0x83, 7, XAX);
    x_byte(x, XST_OK);
    vec_push(&x->late, ((XLate){x_branch(x, XCC_NE), 0, x->pc, XR_OK_NOT}));
}

/**
 * Call a C function that returns a status; its arguments but the first are in place.
 * @param x (X86*)
 * @param fn (const void*)
 * @return (void)
 */
static void helper(X86* x, const void* fn) {
    x_instance(x);
    x_call_c(x, fn);
    check_status(x);
}

/**
 * r = fp + nslots, the end of the frame.
 * @param x (X86*)
 * @param r (u32) 8 to 9 are reached too
 * @return (void)
 */
static void frame_end(X86* x, u32 r) { x_address(x, r, x->c->nslots); }

/**
 * Count down to the next look at the interrupt.
 * @param x (X86*)
 * @return (void)
 */
static void tick(X86* x) {
    x_rm(x, 0, 0xFF, 1, XIN, AT(WInst, ticks));
    u32 from = x_branch(x, XCC_LE);
    vec_push(&x->late, ((XLate){from, (u32)x->code.n, x->pc, XR_POLL}));
}

/**
 * Check that n bytes at the address in rax fit into the memory, and turn rax into the place of
 * their end. The sum cannot wrap unnoticed and the size of the memory is read anew.
 * @param x (X86*)
 * @param n (u64) offset and bytes
 * @param start (u32) of the access, to which it comes back when a shared memory has grown
 * @return (void)
 */
static void bounds(X86* x, u64 n, u32 start) {
    x_imm(x, XCX, n);
    x_rr(x, XW, 0x01, XCX, XAX);
    x_trap_if(x, XCC_B, WTRAP_MEMORY);
    x_rm(x, XW, 0x8B, XCX, XIN, AT(WInst, mems));
    x_rm(x, XW, 0x8B, XCX, XCX, 0);
    x_rm(x, XW, 0x3B, XAX, XCX, AT(WMemory, len));
    vec_push(&x->late, ((XLate){x_branch(x, XCC_A), start, x->pc, XR_REACH}));
    x_rm(x, XW, 0x03, XAX, XCX, AT(WMemory, base));
}

/**
 * Loads and stores of numbers.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void access_memory(X86* x, const WIns* i) {
    static const struct {
        u8 size, how;
        u32 op;
    } m[] = {{1, 0, 0x0FB6}, {2, 0, 0x0FB7},  {4, 0, 0x8B},    {8, XW, 0x8B}, {1, 0, 0x0FBE},
             {2, 0, 0x0FBF}, {1, XW, 0x0FBE}, {2, XW, 0x0FBF}, {4, XW, 0x63}, {1, 0, 0x88},
             {2, X66, 0x89}, {4, 0, 0x89},    {8, XW, 0x89}};

    bool real = i->op >= WI_FLOAD32;
    u32 k     = !real                  ? i->op - WI_LOAD8_U
                : i->op == WI_FLOAD32  ? 2
                : i->op == WI_FLOAD64  ? 3
                : i->op == WI_FSTORE32 ? 11
                                       : 12;
    u32 start = (u32)x->code.n;
    x_get(x, 1, XAX, i->b);
    bounds(x, (u64)i->c + m[k].size, start);
    if (k >= 9)
        x_get(x, 1, XDX, i->a);
    x_rm(x, m[k].how, m[k].op, k >= 9 ? XDX : XAX, XAX, -(i32)m[k].size);
    if (k < 9)
        x_put(x, i->a, XAX);
}

/**
 * Vector instructions: C does them as it does them for the interpreter.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void vector(X86* x, const WIns* i) {
    if (i->op == WI_SIMD) {
        x_imm(x, XDI, i->c);
        x_address(x, XSI, i->a);
        x_imm(x, XDX, i->b);
        x_call_c(x, (const void*)wasm_simd);
        return;
    }
    u32 start = (u32)x->code.n, n = wasm_simd_bytes(i->c);
    x_get(x, 0, XAX, i->a);
    bounds(x, (u64)i[1].lo + n, start);
    x_rm(x, XW, 0x8D, XDX, XAX, -(i32)n);
    x_imm(x, XDI, i->c);
    x_address(x, XSI, i->a);
    x_imm(x, XCX, i->b);
    x_call_c(x, (const void*)wasm_simd_mem);
}

/**
 * Moves, constants, selections and globals.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (bool) false: it is none of these
 */
static bool move(X86* x, const WIns* i) {
    switch (i->op) {
    case WI_MOV:
        x_get(x, 1, XAX, i->b);
        break;
    case WI_MOV2:
        x_get(x, 1, XAX, i->b);
        x_get(x, 1, XCX, i->b + 1u);
        x_put(x, i->a + 1u, XCX);
        break;
    case WI_ADDR:
        x_get(x, 0, XAX, i->b);
        x_imm(x, XCX, i[1].lo);
        x_rr(x, XW, 0x01, XCX, XAX);
        break;
    case WI_CONST32:
    case WI_FCONST32:
        x_imm(x, XAX, i->hi);
        break;
    case WI_CONST:
    case WI_FCONST:
        x_imm(x, XAX, i[1].u);
        break;
    case WI_CONST2:
        x_imm(x, XAX, i[2].u);
        x_put(x, i->a + 1u, XAX);
        x_imm(x, XAX, i[1].u);
        break;
    case WI_SELECT:
        x_get(x, 1, XAX, i->b);
        x_get(x, 1, XCX, i->c);
        x_slot(x, 0, 0x83, 7, i[1].lo);
        x_byte(x, 0);
        x_rr(x, XW, 0x0F44, XAX, XCX);
        break;
    default:
        return false;
    }
    x_put(x, i->a, XAX);
    return true;
}

/**
 * select of vectors and the globals.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (bool)
 */
static bool wide_move(X86* x, const WIns* i) {
    if (i->op == WI_SELECT2) {
        x_address(x, XAX, i->b);
        x_address(x, XCX, i->c);
        x_slot(x, 0, 0x83, 7, i[1].lo);
        x_byte(x, 0);
        x_rr(x, XW, 0x0F44, XAX, XCX);
        x_rm(x, 0, 0x0F10, 0, XAX, 0);
        x_slot(x, 0, 0x0F11, 0, i->a);
        return true;
    }
    if (i->op < WI_GLOBAL_GET || i->op > WI_GLOBAL_SET2)
        return false;
    bool set = i->op == WI_GLOBAL_SET || i->op == WI_GLOBAL_SET2, two = i->op >= WI_GLOBAL_GET2;
    x_rm(x, XW, 0x8B, XAX, XIN, AT(WInst, globals));
    x_rm(x, XW, 0x8B, XAX, XAX, i->d * 8);
    for (u32 k = 0; k < (two ? 2u : 1u); k++) {
        i32 at = AT(WGlobal, v) + (i32)k * 8;
        if (set) {
            x_get(x, 1, XCX, i->a + k);
            x_rm(x, XW, 0x89, XCX, XAX, at);
        } else {
            x_rm(x, XW, 0x8B, XCX, XAX, at);
            x_put(x, i->a + k, XCX);
        }
    }
    return true;
}

/**
 * br_table: a table of distances behind an indirect jump.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void branch_table(X86* x, const WIns* i) {
    u32 n = i->c;
    x_get(x, 0, XAX, i->b);
    x_imm(x, XCX, n);
    x_rr(x, 0, 0x39, XCX, XAX);
    x_rr(x, 0, 0x0F47, XAX, XCX);
    x_byte(x, 0x48);
    x_byte(x, 0x8D);
    x_byte(x, 0x15);
    x_bytes(x, 9, 4);
    static const u8 go[] = {0x48, 0x63, 0x04, 0x82, 0x48, 0x01, 0xD0, 0xFF, 0xE0};
    for (u32 k = 0; k < sizeof go; k++)
        x_byte(x, go[k]);
    u32 table = (u32)x->code.n;
    for (u32 k = 0; k <= n; k++) {
        vec_push(&x->jumps, ((XFix){(u32)x->code.n, x->pc + 1 + k + (u32)i[1 + k].d, table}));
        x_bytes(x, 0, 4);
    }
}

/**
 * Branches and returns.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (bool) false: it is none of these
 */
static bool branch(X86* x, const WIns* i) {
    switch (i->op) {
    case WI_BR:
        x_jump(x, XCC_ALWAYS, x->pc + (u32)i->d);
        return true;
    case WI_BRZ:
    case WI_BRNZ:
        x_slot(x, 0, 0x83, 7, i->b);
        x_byte(x, 0);
        x_jump(x, i->op == WI_BRZ ? XCC_E : XCC_NE, x->pc + 1 + (u32)i[1].d);
        return true;
    case WI_BR_TABLE:
        branch_table(x, i);
        return true;
    case WI_RET:
        for (u32 k = 0; k < i->c; k++) {
            x_get(x, 1, XAX, i->b + k);
            x_put(x, k, XAX);
        }
        leave_with(x, XST_OK);
        return true;
    case WI_RET1:
        x_get(x, 1, XAX, i->b);
        x_put(x, 0, XAX);
        leave_with(x, XST_OK);
        return true;
    case WI_RET0:
        leave_with(x, XST_OK);
        return true;
    default:
        return false;
    }
}

/**
 * Move the arguments of a tail call to the start of the frame.
 * @param x (X86*)
 * @param from (u32)
 * @param n (u32) slots
 * @return (void)
 */
static void tail_arguments(X86* x, u32 from, u32 n) {
    for (u32 k = 0; k < n; k++) {
        x_get(x, 1, XAX, from + k);
        x_put(x, k, XAX);
    }
}

/**
 * Jump to or call a function that the module defines.
 * @param x (X86*)
 * @param op (u32) 0xE8 or 0xE9
 * @param func (u32) among those that the module defines
 * @return (void)
 */
static void to_own(X86* x, u32 op, u32 func) {
    x_byte(x, op);
    vec_push(&x->calls, ((WCallFix){(u32)x->code.n, func}));
    x_bytes(x, 0, 4);
}

/**
 * The argument registers of wx_indirect and wx_tail_indirect but the first two and the last.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void indirect_arguments(X86* x, const WIns* i) {
    x_imm(x, XDX, i->b);
    x_get(x, 0, XCX, i->c);
    x_byte(x, 0x41);
    x_byte(x, 0xB8);
    x_bytes(x, i[1].lo, 4);
}

/**
 * return_call and return_call_indirect.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void tail_call(X86* x, const WIns* i) {
    const WModule* m = x->m;
    if (i->op == WI_TAIL_CALL) {
        u32 f = (u32)i->d;
        tail_arguments(x, i->a, m->funcs[f]->pslots);
        x_instance(x);
        x_rr(x, XW, 0x89, XBX, XSI);
        if (f >= m->ifuncs) {
            drop_frame(x);
            to_own(x, 0xE9, f - m->ifuncs);
            return;
        }
        x_imm(x, XDX, f);
        x_call_c(x, (const void*)wx_call);
        x_jump(x, XCC_ALWAYS, XTO_LEAVE);
        return;
    }
    x_instance(x);
    x_address(x, XSI, i->a);
    indirect_arguments(x, i);
    x_byte(x, 0x49);
    x_byte(x, 0x89);
    x_byte(x, 0xD9);
    x_call_c(x, (const void*)wx_tail_indirect);
    x_rr(x, XW, 0x85, XAX, XAX);
    u32 done = x_branch(x, XCC_E);
    x_instance(x);
    x_rr(x, XW, 0x89, XBX, XSI);
    drop_frame(x);
    x_rr(x, 0, 0xFF, 4, XAX);
    x_land(x, done, (u32)x->code.n);
    x_rr(x, 0, 0x89, XDX, XAX);
    x_jump(x, XCC_ALWAYS, XTO_LEAVE);
}

/**
 * Calls.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (bool) false: it is none
 */
static bool call(X86* x, const WIns* i) {
    switch (i->op) {
    case WI_CALL:
        x_instance(x);
        x_address(x, XSI, i->a);
        to_own(x, 0xE8, (u32)i->d);
        check_status(x);
        return true;
    case WI_CALL_IMPORT:
        x_address(x, XSI, i->a);
        x_imm(x, XDX, (u32)i->d);
        helper(x, (const void*)wx_call);
        return true;
    case WI_CALL_INDIRECT:
        x_address(x, XSI, i->a);
        indirect_arguments(x, i);
        x_byte(x, 0x49);
        x_byte(x, 0x89);
        x_byte(x, 0xD9);
        x_byte(x, 0x49);
        x_byte(x, 0x81);
        x_byte(x, 0xC1);
        x_bytes(x, x->c->nslots * 8u, 4);
        helper(x, (const void*)wx_indirect);
        return true;
    case WI_TAIL_CALL:
    case WI_TAIL_INDIRECT:
        tail_call(x, i);
        return true;
    default:
        return false;
    }
}

/**
 * memory.size, memory.grow and the bulk instructions.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (bool)
 */
static bool memory_op(X86* x, const WIns* i) {
    switch (i->op) {
    case WI_MEM_SIZE:
        x_instance(x);
        x_call_c(x, (const void*)wx_memory_size);
        x_put(x, i->a, XAX);
        return true;
    case WI_MEM_GROW:
        x_address(x, XSI, i->a);
        frame_end(x, XDX);
        helper(x, (const void*)wx_memory_grow);
        return true;
    case WI_MEM_FILL:
    case WI_MEM_COPY:
    case WI_MEM_INIT:
        x_imm(x, XSI, i->op);
        x_address(x, XDX, i->a);
        x_imm(x, XCX, i[1].lo);
        x_byte(x, 0x4C);
        x_byte(x, 0x8D);
        x_byte(x, 0x83);
        x_bytes(x, x->c->nslots * 8u, 4);
        helper(x, (const void*)wx_bulk);
        return true;
    case WI_DATA_DROP:
    case WI_ELEM_DROP:
        x_imm(x, XSI, i->op == WI_DATA_DROP);
        x_imm(x, XDX, i[1].lo);
        helper(x, (const void*)wx_drop);
        return true;
    default:
        return false;
    }
}

/**
 * The instructions on tables, references, exceptions and atomics.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void rare(X86* x, const WIns* i) {
    u32 op = i->op;
    if (op == WI_TABLE_SIZE) {
        x_imm(x, XSI, i->b);
        x_address(x, XDX, i->a);
        helper(x, (const void*)wx_table_size);
    } else if (op >= WI_TABLE_GET && op <= WI_TABLE_INIT) {
        bool word = op == WI_TABLE_COPY || op == WI_TABLE_INIT;
        x_imm(x, XSI, op | (u32)i->b << 16);
        x_imm(x, XDX, word ? i[1].lo : 0);
        x_address(x, XCX, i->a);
        x_byte(x, 0x4C);
        x_byte(x, 0x8D);
        x_byte(x, 0x83);
        x_bytes(x, x->c->nslots * 8u, 4);
        helper(x, (const void*)wx_table);
    } else if (op == WI_REF_FUNC || op == WI_THROW) {
        x_imm(x, XSI, (u32)i->d);
        x_address(x, XDX, i->a);
        frame_end(x, XCX);
        helper(x, op == WI_THROW ? (const void*)wx_throw : (const void*)wx_ref_func);
    } else if (op == WI_THROW_REF) {
        x_get(x, 1, XSI, i->b);
        x_imm(x, XAX, JS_NULL);
        x_rr(x, XW, 0x39, XAX, XSI);
        x_trap_if(x, XCC_E, WTRAP_NULL_REF);
        frame_end(x, XDX);
        helper(x, (const void*)wx_throw_ref);
    } else if (op == WI_ATOMIC) {
        x_imm(x, XSI, i->c);
        x_imm(x, XDX, i[1].lo);
        x_address(x, XCX, i->a);
        x_byte(x, 0x4C);
        x_byte(x, 0x8D);
        x_byte(x, 0x83);
        x_bytes(x, x->c->nslots * 8u, 4);
        helper(x, (const void*)wx_atomic);
    } else if (op == WI_UNREACHABLE) {
        x_trap_if(x, XCC_ALWAYS, WTRAP_UNREACHABLE);
    } else {
        panic("wasm: instruction %u is not compiled", op);
    }
}

/**
 * Compile one instruction.
 * @param x (X86*)
 * @param i (const WIns*)
 * @return (void)
 */
static void instruction(X86* x, const WIns* i) {
    if (wx_number(x, i) || move(x, i) || wide_move(x, i) || branch(x, i) || call(x, i) ||
        memory_op(x, i))
        return;
    if (i->op >= WI_LOAD8_U && i->op <= WI_FSTORE64 && i->op != WI_ADDR)
        access_memory(x, i);
    else if (i->op == WI_SIMD || i->op == WI_SIMD_MEM)
        vector(x, i);
    else
        rare(x, i);
}

/**
 * Make a frame, see that there is room for it, and clear the locals.
 * @param x (X86*)
 * @return (void)
 */
static void enter(X86* x) {
    const WCode* c       = x->c;
    static const u8 go[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x41, 0x54};
    for (u32 k = 0; k < sizeof go; k++)
        x_byte(x, go[k]);
    x_rr(x, XW, 0x89, XDI, XIN);
    x_rr(x, XW, 0x89, XSI, XBX);
    frame_end(x, XAX);
    x_rm(x, XW, 0x3B, XSP, XIN, AT(WInst, c_limit));
    u32 deep = x_branch(x, XCC_B);
    x_rm(x, XW, 0x3B, XAX, XIN, AT(WInst, s_limit));
    u32 fits = x_branch(x, XCC_BE);
    x_land(x, deep, (u32)x->code.n);
    x_instance(x);
    frame_end(x, XSI);
    x_call_c(x, (const void*)wx_overflow);
    leave_with(x, XST_TRAPPED);
    x_land(x, fits, (u32)x->code.n);
    u32 clear = c->lslots - c->pslots;
    if (clear > 16) {
        x_address(x, XDI, c->pslots);
        x_imm(x, XCX, clear);
        x_rr(x, 0, 0x31, XAX, XAX);
        x_byte(x, 0xF3);
        x_byte(x, 0x48);
        x_byte(x, 0xAB);
    } else {
        for (u32 k = c->pslots; k < c->lslots; k++) {
            x_slot(x, XW, 0xC7, 0, k);
            x_bytes(x, 0, 4);
        }
    }
    tick(x);
}

/**
 * Emit the rare ways that lie behind the function.
 * @param x (X86*)
 * @param k (const XLate*)
 * @return (void)
 */
static void late(X86* x, const XLate* k) {
    x->pc = k->pc;
    x_land(x, k->from, (u32)x->code.n);
    if (k->kind == XR_POLL) {
        x_instance(x);
        frame_end(x, XSI);
        x_call_c(x, (const void*)wx_poll);
        x_rr(x, 0, 0x85, XAX, XAX);
        x_land(x, x_branch(x, XCC_NE), k->back);
        leave_with(x, XST_TRAPPED);
    } else if (k->kind == XR_REACH) {
        x_instance(x);
        x_rr(x, XW, 0x89, XAX, XSI);
        x_call_c(x, (const void*)wx_reaches);
        x_rr(x, 0, 0x85, XAX, XAX);
        x_trap_if(x, XCC_E, WTRAP_MEMORY);
        x_land(x, x_branch(x, XCC_ALWAYS), k->back);
    } else {
        if (x->c->nhandlers) {
            x_rr(x, 0, 0x85, XAX, XAX);
            x_jump(x, XCC_NE, XTO_LEAVE);
            x_instance(x);
            x_imm(x, XSI, x->func);
            x_imm(x, XDX, k->pc);
            x_rr(x, XW, 0x89, XBX, XCX);
            x_call_c(x, (const void*)wx_catch);
            x_rr(x, XW, 0x85, XAX, XAX);
            u32 none = x_branch(x, XCC_E);
            x_rr(x, 0, 0xFF, 4, XAX);
            x_land(x, none, (u32)x->code.n);
            x_rr(x, 0, 0x31, XAX, XAX);
        }
        x_jump(x, XCC_ALWAYS, XTO_LEAVE);
    }
}

/**
 * Emit the traps, the rare ways and the end, and make all jumps find their places.
 * @param x (X86*)
 * @return (void)
 */
static void finish(X86* x) {
    for (size_t k = 0; k < x->late.n; k++) {
        XLate one = x->late.p[k];
        late(x, &one);
    }
    u32 traps[WTRAP_COUNT] = {0};
    for (u32 k = 0; k < WTRAP_COUNT; k++) {
        if (!(x->trapped >> k & 1))
            continue;
        traps[k] = (u32)x->code.n;
        x_instance(x);
        x_imm(x, XSI, k);
        frame_end(x, XDX);
        x_call_c(x, (const void*)wx_trap);
        leave_with(x, XST_TRAPPED);
    }
    x->leave = (u32)x->code.n;
    drop_frame(x);
    x_byte(x, 0xC3);
    for (size_t k = 0; k < x->jumps.n; k++) {
        XFix f = x->jumps.p[k];
        u32 to = f.to == XTO_LEAVE  ? x->leave
                 : f.to >= XTO_TRAP ? traps[f.to - XTO_TRAP]
                                    : x->at.p[f.to];
        x_land(x, f.at, to + (f.at + 4 - f.from));
    }
}

/**
 * Note the instructions that a branch backwards or a handler goes to: the interrupt is looked at
 * there.
 * @param x (X86*)
 * @return (void)
 */
static void find_loops(X86* x) {
    const WCode* c = x->c;
    x->polled.n    = 0;
    for (u32 k = 0; k < c->nins; k++)
        vec_push(&x->polled, 0);
    for (u32 pc = 0; pc < c->nins; pc += wflow_len(&c->ins[pc])) {
        const WIns* i = &c->ins[pc];
        u32 from = 0, n = 0;
        if (i->op == WI_BR)
            from = pc, n = 1;
        else if (i->op == WI_BRZ || i->op == WI_BRNZ || (i->op >= WI_BR_CMP && i->op < WI_I32_ADD))
            from = pc + 1, n = 1;
        else if (i->op == WI_BR_TABLE)
            from = pc + 1, n = i->c + 1u;
        for (u32 w = from; w < from + n; w++)
            if (c->ins[w].d <= 0 && w + (u32)c->ins[w].d <= pc)
                x->polled.p[w + (u32)c->ins[w].d] = 1;
    }
    for (u32 k = 0; k < c->nhandlers; k++)
        if (c->handlers[k].tag != WCATCH_DELEGATE)
            x->polled.p[c->handlers[k].target] = 1;
}

/**
 * Copy the finished code out of the buffers that the next function uses.
 * @param x (X86*)
 * @param o (WObj*)
 * @return (void)
 */
static void hand_over(X86* x, WObj* o) {
    const WCode* c = x->c;
    while (x->code.n % 4)
        x_byte(x, 0xCC);
    *o       = (WObj){.n = (u32)(x->code.n / 4), .nfixes = (u32)x->calls.n};
    o->code  = xreallocarray(NULL, o->n, 4);
    o->fixes = xreallocarray(NULL, o->nfixes + 1, sizeof *o->fixes);
    o->lands = xreallocarray(NULL, c->nhandlers + 1, 4);
    memcpy(o->code, x->code.p, x->code.n);
    if (o->nfixes)
        memcpy(o->fixes, x->calls.p, o->nfixes * sizeof *o->fixes);
    for (u32 k = 0; k < c->nhandlers; k++)
        o->lands[k] = c->handlers[k].tag == WCATCH_DELEGATE ? 0 : x->at.p[c->handlers[k].target];
}

/**
 * Compile a function.
 * @param x (X86*)
 * @param m (const WModule*)
 * @param i (u32) among those that the module defines
 * @param o (WObj*)
 * @return (bool) false: it is too large
 */
bool wx_compile(X86* x, const WModule* m, u32 i, WObj* o) {
    const WCode* c = &m->codes[i];
    if (c->nins > MAX_INS)
        return false;
    x->m = m, x->c = c, x->func = i;
    x->code.n = x->at.n = x->jumps.n = x->late.n = x->calls.n = 0;
    x->pc = x->trapped = 0;
    find_loops(x);
    for (u32 k = 0; k <= c->nins; k++)
        vec_push(&x->at, 0);
    enter(x);
    for (u32 pc = 0; pc < c->nins; pc += wflow_len(&c->ins[pc])) {
        x->pc       = pc;
        x->at.p[pc] = (u32)x->code.n;
        if (x->polled.p[pc])
            tick(x);
        instruction(x, &c->ins[pc]);
        if (x->code.n > 1u << 26)
            return false;
    }
    finish(x);
    hand_over(x, o);
    return true;
}

/**
 * Free the buffers.
 * @param x (X86*)
 * @return (void)
 */
void wx_free(X86* x) {
    vec_free(&x->code);
    vec_free(&x->at);
    vec_free(&x->polled);
    vec_free(&x->jumps);
    vec_free(&x->late);
    vec_free(&x->calls);
}
#endif
