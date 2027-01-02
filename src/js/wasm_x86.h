#ifndef JS_WASM_X86_H
#define JS_WASM_X86_H
#include "jit.h"
#include "wasm_jit.h"

enum { XAX, XCX, XDX, XBX, XSP, XBP, XSI, XDI, XIN = 12 };

enum { XW = 1, X66 = 2, XF2 = 4, XF3 = 8 };

enum { XCC_B = 2, XCC_AE, XCC_E, XCC_NE, XCC_BE, XCC_A, XCC_P = 10, XCC_NP, XCC_L, XCC_GE };

enum { XCC_LE = 14, XCC_G, XCC_ALWAYS };

typedef enum { XR_OK_NOT, XR_POLL, XR_REACH } XLateKind;

#define XTO_TRAP 0xFFFF0000u
#define XTO_LEAVE 0xFFFFFFFEu

typedef struct XFix {
    u32 at, to, from;
} XFix;

typedef struct XLate {
    u32 from, back, pc;
    u8 kind;
} XLate;

typedef struct X86 {
    VEC(u8) code;
    VEC(u32) at;
    VEC(u8) polled;
    VEC(XFix) jumps;
    VEC(XLate) late;
    VEC(WCallFix) calls;
    const WModule* m;
    const WCode* c;
    u32 func, pc, trapped, leave;
} X86;

enum { XST_THROWN, XST_OK, XST_TRAPPED };

typedef struct XPair {
    u64 v, ok;
} XPair;

bool wx_compile(X86* x, const WModule* m, u32 i, WObj* o);
void wx_free(X86* x);
bool wx_number(X86* x, const WIns* i);

u32 wx_call(WInst* in, WSlot* args, u32 func);
u32 wx_indirect(WInst* in, WSlot* args, u32 table, u32 index, u32 canon, WSlot* top);
XPair wx_tail_indirect(WInst* in, WSlot* args, u32 table, u32 index, u32 canon, WSlot* fp);
void wx_trap(WInst* in, u32 kind, WSlot* top);
void wx_overflow(WInst* in, WSlot* top);
u32 wx_poll(WInst* in, WSlot* top);
u32 wx_reaches(WInst* in, u64 end);
const u8* wx_catch(WInst* in, u32 func, u32 pc, WSlot* fp);
u64 wx_memory_size(WInst* in);
u32 wx_memory_grow(WInst* in, WSlot* s, WSlot* top);
u32 wx_bulk(WInst* in, u32 op, WSlot* s, u32 seg, WSlot* top);
u32 wx_drop(WInst* in, u32 data, u32 seg);
u32 wx_table(WInst* in, u32 op_table, u32 word, WSlot* s, WSlot* top);
u32 wx_table_size(WInst* in, u32 table, WSlot* s);
u32 wx_ref_func(WInst* in, u32 func, WSlot* s, WSlot* top);
u32 wx_throw(WInst* in, u32 tag, WSlot* s, WSlot* top);
u32 wx_throw_ref(WInst* in, u64 v, WSlot* top);
u32 wx_atomic(WInst* in, u32 sub, u32 offset, WSlot* s, WSlot* top);

/**
 * Append one byte.
 * @param x (X86*)
 * @param b (u32)
 * @return (void)
 */
static inline void x_byte(X86* x, u32 b) { vec_push(&x->code, (u8)b); }

/**
 * Append a number, low byte first.
 * @param x (X86*)
 * @param v (u64)
 * @param n (u32) bytes
 * @return (void)
 */
static inline void x_bytes(X86* x, u64 v, u32 n) {
    for (u32 k = 0; k < n; k++)
        x_byte(x, (u32)(v >> (8 * k)) & 0xFF);
}

/**
 * Append the prefixes and the opcode, whose bytes are the higher ones first.
 * @param x (X86*)
 * @param how (u32) XW and a prefix
 * @param op (u32)
 * @param r (u32)
 * @param base (u32)
 * @return (void)
 */
static inline void x_head(X86* x, u32 how, u32 op, u32 r, u32 base) {
    if (how & X66)
        x_byte(x, 0x66);
    if (how & XF2)
        x_byte(x, 0xF2);
    if (how & XF3)
        x_byte(x, 0xF3);
    u32 rex = (how & XW ? 8u : 0) | (r >> 3) << 2 | base >> 3;
    if (rex)
        x_byte(x, 0x40 | rex);
    for (int shift = 16; shift >= 0; shift -= 8)
        if (op >> shift)
            x_byte(x, (op >> shift) & 0xFF);
}

/**
 * An instruction on two registers.
 * @param x (X86*)
 * @param how (u32)
 * @param op (u32)
 * @param r (u32)
 * @param rm (u32)
 * @return (void)
 */
static inline void x_rr(X86* x, u32 how, u32 op, u32 r, u32 rm) {
    x_head(x, how, op, r, rm);
    x_byte(x, 0xC0 | (r & 7) << 3 | (rm & 7));
}

/**
 * An instruction on a register and the memory at base + disp.
 * @param x (X86*)
 * @param how (u32)
 * @param op (u32)
 * @param r (u32)
 * @param base (u32)
 * @param disp (i32)
 * @return (void)
 */
static inline void x_rm(X86* x, u32 how, u32 op, u32 r, u32 base, i32 disp) {
    x_head(x, how, op, r, base);
    x_byte(x, 0x80 | (r & 7) << 3 | (base & 7));
    if ((base & 7) == XSP)
        x_byte(x, 0x24);
    x_bytes(x, (u32)disp, 4);
}

/**
 * The same with a slot of the frame.
 * @param x (X86*)
 * @param how (u32)
 * @param op (u32)
 * @param r (u32)
 * @param slot (u32)
 * @return (void)
 */
static inline void x_slot(X86* x, u32 how, u32 op, u32 r, u32 slot) {
    x_rm(x, how, op, r, XBX, (i32)(slot * 8));
}

/**
 * r = the slot, all of it when wide.
 * @param x (X86*)
 * @param wide (u32)
 * @param r (u32)
 * @param slot (u32)
 * @return (void)
 */
static inline void x_get(X86* x, u32 wide, u32 r, u32 slot) {
    x_slot(x, wide ? XW : 0, 0x8B, r, slot);
}

/**
 * The slot = all 64 bits of r.
 * @param x (X86*)
 * @param slot (u32)
 * @param r (u32)
 * @return (void)
 */
static inline void x_put(X86* x, u32 slot, u32 r) { x_slot(x, XW, 0x89, r, slot); }

/**
 * r = a constant.
 * @param x (X86*)
 * @param r (u32) below 8
 * @param v (u64)
 * @return (void)
 */
static inline void x_imm(X86* x, u32 r, u64 v) {
    bool wide = v > UINT32_MAX;
    if (wide)
        x_byte(x, 0x48);
    x_byte(x, 0xB8 | r);
    x_bytes(x, v, wide ? 8 : 4);
}

/**
 * r = the address of a slot.
 * @param x (X86*)
 * @param r (u32)
 * @param slot (u32)
 * @return (void)
 */
static inline void x_address(X86* x, u32 r, u32 slot) { x_slot(x, XW, 0x8D, r, slot); }

/**
 * The first argument of a helper is the instance.
 * @param x (X86*)
 * @return (void)
 */
static inline void x_instance(X86* x) { x_rr(x, XW, 0x89, XIN, XDI); }

/**
 * Call a C function.
 * @param x (X86*)
 * @param fn (const void*)
 * @return (void)
 */
static inline void x_call_c(X86* x, const void* fn) {
    x_imm(x, XAX, (u64)(uintptr_t)fn);
    x_rr(x, 0, 0xFF, 2, XAX);
}

/**
 * Jump on a condition to a distance that is filled in later; returns where that lies.
 * @param x (X86*)
 * @param cc (u32) XCC_ALWAYS: in any case
 * @return (u32)
 */
static inline u32 x_branch(X86* x, u32 cc) {
    if (cc == XCC_ALWAYS) {
        x_byte(x, 0xE9);
    } else {
        x_byte(x, 0x0F);
        x_byte(x, 0x80 | cc);
    }
    x_bytes(x, 0, 4);
    return (u32)x->code.n - 4;
}

/**
 * Make the distance at `at` go to `to`.
 * @param x (X86*)
 * @param at (u32)
 * @param to (u32)
 * @return (void)
 */
static inline void x_land(X86* x, u32 at, u32 to) {
    u32 d = to - (at + 4);
    memcpy(x->code.p + at, &d, 4);
}

/**
 * Jump to an instruction of the function, to a trap or to the end.
 * @param x (X86*)
 * @param cc (u32)
 * @param to (u32)
 * @return (void)
 */
static inline void x_jump(X86* x, u32 cc, u32 to) {
    u32 at = x_branch(x, cc);
    vec_push(&x->jumps, ((XFix){at, to, at + 4}));
}

/**
 * Trap when the condition holds.
 * @param x (X86*)
 * @param cc (u32)
 * @param k (WTrapKind)
 * @return (void)
 */
static inline void x_trap_if(X86* x, u32 cc, WTrapKind k) {
    x->trapped |= 1u << k;
    x_jump(x, cc, XTO_TRAP + k);
}
#endif
