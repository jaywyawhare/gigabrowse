#include "jit.h"
#include "wasm_jit.h"

/**
 * What an instruction behind the prefix 0xFE does.
 * @param sub (u32)
 * @return (WAtomic) type 0: there is no such instruction
 */
WAtomic wasm_atomic_info(u32 sub) {
    static const u8 types[] = {WT_I32, WT_I64, WT_I32, WT_I32, WT_I64, WT_I64, WT_I64};
    static const u8 sizes[] = {2, 3, 0, 1, 0, 1, 2};
    if (sub == 0)
        return (WAtomic){WA_NOTIFY, WT_I32, 2};
    if (sub <= 2)
        return (WAtomic){WA_WAIT, sub == 1 ? WT_I32 : WT_I64, (u8)(sub + 1)};
    if (sub == 3)
        return (WAtomic){WA_FENCE, WT_I32, 0};
    if (sub < 0x10 || sub > 0x4E)
        return (WAtomic){0};
    u32 k = sub - 0x10;
    return (WAtomic){(u8)(WA_LOAD + k / 7), types[k % 7], sizes[k % 7]};
}

#define CHANGE(T)                                                                                  \
    static u64 change_##T(u8 kind, T* p, u64 v, u64 next) {                                        \
        T old = (T)v;                                                                              \
        switch (kind) {                                                                            \
        case WA_LOAD:                                                                              \
            return __atomic_load_n(p, __ATOMIC_SEQ_CST);                                           \
        case WA_STORE:                                                                             \
            __atomic_store_n(p, (T)v, __ATOMIC_SEQ_CST);                                           \
            return 0;                                                                              \
        case WA_ADD:                                                                               \
            return __atomic_fetch_add(p, (T)v, __ATOMIC_SEQ_CST);                                  \
        case WA_SUB:                                                                               \
            return __atomic_fetch_sub(p, (T)v, __ATOMIC_SEQ_CST);                                  \
        case WA_AND:                                                                               \
            return __atomic_fetch_and(p, (T)v, __ATOMIC_SEQ_CST);                                  \
        case WA_OR:                                                                                \
            return __atomic_fetch_or(p, (T)v, __ATOMIC_SEQ_CST);                                   \
        case WA_XOR:                                                                               \
            return __atomic_fetch_xor(p, (T)v, __ATOMIC_SEQ_CST);                                  \
        case WA_XCHG:                                                                              \
            return __atomic_exchange_n(p, (T)v, __ATOMIC_SEQ_CST);                                 \
        default:                                                                                   \
            if (v != old)                                                                          \
                return __atomic_load_n(p, __ATOMIC_SEQ_CST);                                       \
            __atomic_compare_exchange_n(p, &old, (T)next, false, __ATOMIC_SEQ_CST,                 \
                                        __ATOMIC_SEQ_CST);                                         \
            return old;                                                                            \
        }                                                                                          \
    }
CHANGE(u8)
CHANGE(u16)
CHANGE(u32)
CHANGE(u64)

/**
 * memory.atomic.wait and notify.
 * @param in (WInst*)
 * @param at (WAtomic)
 * @param shared (bool)
 * @param p (const u8*)
 * @param s (WSlot*)
 * @return (const char*) as wasm_atomic
 */
static const char* wait_or_notify(WInst* in, WAtomic at, bool shared, const u8* p, WSlot* s) {
    if (at.kind == WA_NOTIFY) {
        s[0].u = shared ? jatomics_notify(p, s[1].w) : 0;
        return NULL;
    }
    if (!shared)
        return "atomic operations require shared memory";
    if (!in->cx->rt->can_block)
        return "Atomics.wait cannot be called in this context";
    f64 ms = s[2].s < 0 ? INFINITY : (f64)s[2].s / 1e6;
    int r  = jatomics_wait(in->cx, p, at.size == 3, at.size == 3 ? s[1].s : s[1].i, ms);
    if (r < 0)
        return "";
    s[0].u = (u32)r;
    return NULL;
}

/**
 * Do an atomic instruction on the operands from s on; the result replaces them.
 * @param in (WInst*)
 * @param sub (u32)
 * @param mem (u32)
 * @param offset (u64)
 * @param s (WSlot*)
 * @return (const char*) NULL, a trap, or "" when the script is stopped
 */
const char* wasm_atomic(WInst* in, u32 sub, u32 mem, u64 offset, WSlot* s) {
    WAtomic at = wasm_atomic_info(sub);
    if (at.kind == WA_FENCE) {
        atomic_thread_fence(memory_order_seq_cst);
        return NULL;
    }
    WMemory* m = in->mems[mem];
    u64 addr   = in->mod->mems[mem].is64 ? s[0].u : s[0].w;
    u64 ea     = addr + offset;
    if (ea < addr)
        return "memory access out of bounds";
    if (ea & ((1u << at.size) - 1))
        return "operation does not support unaligned accesses";
    u64 len = wasm_memory_len(m);
    if (len < (1u << at.size) || ea > len - (1u << at.size))
        return "memory access out of bounds";
    void* p = m->base + ea;
    if (at.kind >= WA_NOTIFY)
        return wait_or_notify(in, at, m->shared, p, s);
    u64 v = s[1].u, next = s[2].u;
    u64 r = at.size == 0   ? change_u8(at.kind, p, v, next)
            : at.size == 1 ? change_u16(at.kind, p, v, next)
            : at.size == 2 ? change_u32(at.kind, p, v, next)
                           : change_u64(at.kind, p, v, next);
    if (at.kind != WA_STORE)
        s[0].u = r;
    return NULL;
}

#ifndef JIT_X86
/**
 * Compile a comparison and exchange: at the address p, x17 becomes what was there.
 * @param j (WJit*)
 * @param size (u32)
 * @param p (u32)
 * @param want (u32)
 * @param next (u32)
 * @return (void)
 */
static void compare_exchange(WJit* j, u32 size, u32 p, u32 want, u32 next) {
    Asm* a     = &j->a;
    Label done = label_new(a), never = label_new(a);
    if (size < 3) {
        a_lsri(a, X_FAR, want, 8u << size);
        a_cbnz(a, 1, X_FAR, never);
    }
    a_mov(a, X_T1, want);
    a_dnm(a, 0x08E0FC00 | size << 30, next, p, X_T1);
    if (size < 3) {
        a_b(a, done);
        bind(a, never);
        a_dn(a, 0x08DFFC00 | size << 30, X_T1, p);
        bind(a, done);
    }
}

/**
 * Compile an atomic instruction.
 * @param j (WJit*)
 * @return (void)
 */
void wj_atomic(WJit* j) {
    static const u32 bits[] = {0x38E00000, 0x38E00000, 0x38E01000,
                               0x38E03000, 0x38E02000, 0x38E08000};
    Asm* a                  = &j->a;
    WAtomic at              = wasm_atomic_info(j->i->c);
    u32 size                = at.size;
    if (at.kind == WA_FENCE) {
        ins(a, 0xD5033BBF);
        return;
    }
    if (at.kind >= WA_NOTIFY) {
        wj_by_slots(j, (void*)wn_atomic, "kkst", j->i->c, j->i[1].lo);
        return;
    }
    u32 p = wj_address(j, j->i[1].lo);
    if (size) {
        ins(a, 0xF240001F | (size - 1) << 10 | p << 5);
        a_bcc(a, CC_NE, wj_trap(j, WTRAP_UNALIGNED));
    }
    if (at.kind == WA_STORE) {
        a_dn(a, 0x089FFC00 | size << 30, wj_use(j, RC_G, X_T1), p);
        return;
    }
    u32 r = X_T1;
    if (at.kind == WA_CMPXCHG) {
        u32 want      = wj_use(j, RC_G, X_T1);
        const WWeb* w = wj_next(j);

        u32 next    = wj_use2(j, w, RC_G, p == X_ADDR ? X_T0 : X_ADDR);
        j->addr_web = next == X_ADDR ? WEB_NONE : j->addr_web;
        compare_exchange(j, size, p, want, next);
    } else if (at.kind == WA_LOAD) {
        r = wj_def(j, RC_G, X_T1);
        a_dn(a, 0x08DFFC00 | size << 30, r, p);
    } else {
        u32 v = wj_use(j, RC_G, X_T1);
        r     = wj_def(j, RC_G, X_T1);
        if (at.kind == WA_SUB || at.kind == WA_AND) {
            if (at.kind == WA_SUB)
                a_sub(a, 1, X_T1, XZR, v);
            else
                a_mvn(a, 1, X_T1, v);
            v = X_T1;
        }
        a_dnm(a, bits[at.kind - WA_ADD] | size << 30, r, p, v);
    }
    wj_done(j, RC_G, r);
}
#endif
