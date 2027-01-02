#include "wasm.h"
#include "wasm_ops.h"

/**
 * Where an access of n bytes goes in any memory; NULL when it does not fit, also when the sum of
 * address and offset does not fit 64 bits.
 * @param in (WInst*)
 * @param mem (u32)
 * @param s (WSlot) the address
 * @param offset (u64)
 * @param n (u32)
 * @return (u8*)
 */
static u8* reach(WInst* in, u32 mem, WSlot s, u64 offset, u32 n) {
    WMemory* m = in->mems[mem];
    u64 addr = in->mod->mems[mem].is64 ? s.u : s.w, len = wasm_memory_len(m), ea;
    if (__builtin_add_overflow(addr, offset, &ea) || n > len || ea > len - n)
        return NULL;
    return m->base + ea;
}

/**
 * A load of a number from p.
 * @param op (u16) the instruction for the first memory
 * @param p (const u8*)
 * @param n (u32) bytes
 * @return (u64) as the slot gets it
 */
static u64 load(u16 op, const u8* p, u32 n) {
    u64 v = 0;
    memcpy(&v, p, n);
    switch (op) {
    case WI_I32_LOAD8_S:
        return (u32)(i8)v;
    case WI_I32_LOAD16_S:
        return (u32)(i16)v;
    case WI_I64_LOAD8_S:
        return (u64)(i64)(i8)v;
    case WI_I64_LOAD16_S:
        return (u64)(i64)(i16)v;
    case WI_I64_LOAD32_S:
        return (u64)(i64)(i32)v;
    default:
        return v;
    }
}

/**
 * A load or store of a number.
 * @param in (WInst*)
 * @param i (const WIns*) a: value, b: address, c: the instruction for the first memory
 * @param fp (WSlot*)
 * @return (const char*) NULL, or the trap
 */
static const char* number(WInst* in, const WIns* i, WSlot* fp) {
    static const u8 bytes[] = {1, 2, 4, 8, 1, 2, 1, 2, 4, 1, 2, 4, 8, 0, 4, 8, 4, 8};
    _Static_assert(WI_FSTORE64 - WI_LOAD8_U + 1 == ARRAY_LEN(bytes), "one size for each access");
    u32 n = bytes[i->c - WI_LOAD8_U];
    u8* p = reach(in, i[1].lo, fp[i->b], i[2].u, n);
    if (!p)
        return "memory access out of bounds";
    if ((i->c >= WI_STORE8 && i->c <= WI_STORE64) || i->c >= WI_FSTORE32)
        memcpy(p, &fp[i->a].u, n);
    else
        fp[i->a].u = load(i->c, p, n);
    return NULL;
}

/**
 * The loads, stores and atomic instructions of a memory that is not the first, or has 64-bit
 * addresses. Behind the instruction are the memory and the offset.
 * @param in (WInst*)
 * @param i (const WIns*)
 * @param fp (WSlot*)
 * @return (const char*) NULL, a trap, or "" when the script is stopped
 */
const char* wasm_far_access(WInst* in, const WIns* i, WSlot* fp) {
    if (i->op == WI_FAR_ACCESS)
        return number(in, i, fp);
    if (i->op == WI_FAR_ATOMIC)
        return wasm_atomic(in, i->c, i[1].lo, i[2].u, fp + i->a);
    u8* p = reach(in, i[1].lo, fp[i->a], i[2].u, wasm_simd_bytes(i->c));
    if (!p)
        return "memory access out of bounds";
    wasm_simd_mem(i->c, fp + i->a, p, i->b);
    return NULL;
}
