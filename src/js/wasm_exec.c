#include "wasm.h"
#include "wasm_ops.h"

typedef struct WRun {
    JSContext* cx;
    WState* st;
    u32 entry;
    const char* trap;
} WRun;

/**
 * Call an imported JavaScript function with the arguments at s; results replace them.
 * @param cx (JSContext*)
 * @param f (const WFunc*)
 * @param s (WSlot*)
 * @return (bool)
 */
bool wasm_call_host(JSContext* cx, const WFunc* f, WSlot* s) {
    CHECK_STACK(cx, false);
    const WSig* sig = f->sig;
    JSValue args[sig->np + 1];
    const WSlot* at = s;
    for (u32 i = 0; i < sig->np; at += wasm_width(sig->params[i]), i++) {
        args[i] = wasm_to_js(cx, sig->params[i], at);
        if (args[i] == JS_EXCEPTION)
            return false;
    }
    JSValue r = jv_call(cx, f->host, JS_UNDEFINED, sig->np, args);
    if (r == JS_EXCEPTION)
        return false;
    if (!sig->nr)
        return true;
    if (sig->nr == 1)
        return wasm_from_js(cx, r, sig->results[0], s);
    JList l = {0};
    if (!v_obj(r)) {
        jerr_type(cx, "multi-return value must be iterable");
        return false;
    }
    if (!iter_to_list(cx, r, &l))
        return false;
    if (l.n != sig->nr) {
        jerr_type(cx, "multi-return length mismatch");
        return false;
    }
    for (u32 i = 0; i < sig->nr; s += wasm_width(sig->results[i]), i++)
        if (!wasm_from_js(cx, l.a->v[i], sig->results[i], s))
            return false;
    return true;
}

/**
 * Call a function of any kind out of the interpreter loop.
 * @param r (WRun*)
 * @param f (const WFunc*)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (bool)
 */
static bool call_out(WRun* r, const WFunc* f, WSlot* s, WSlot* top) {
    r->st->top = MAX(top, s + MAX(f->sig->pslots, f->sig->rslots));
    if (f->code)
        return wasm_run(r->cx, f, s);
    return wasm_call_host(r->cx, f, s);
}

/**
 * Find the handler of code for an exception raised at pc.
 * @param in (const WInst*)
 * @param code (const WCode*)
 * @param pc (u32)
 * @param e (const WExn*) NULL for a value that script threw
 * @return (const WHandler*)
 */
const WHandler* wasm_find_handler(const WInst* in, const WCode* code, u32 pc, const WExn* e) {
    u32 limit = UINT32_MAX;
    for (u32 i = 0; i < code->nhandlers; i++) {
        const WHandler* h = &code->handlers[i];
        if (pc < h->start || pc >= h->end || h->seq > limit)
            continue;
        if (h->tag == WCATCH_DELEGATE)
            limit = h->target;
        else if (h->tag == WCATCH_ALL || (e ? in->tags[h->tag] == e->tag : in->tags[h->tag]->is_js))
            return h;
    }
    return NULL;
}

/**
 * Store the exception where the handler wants it.
 * @param h (const WHandler*)
 * @param fp (WSlot*)
 * @param v (JSValue)
 * @param e (const WExn*)
 * @return (void)
 */
void wasm_land(const WHandler* h, WSlot* fp, JSValue v, const WExn* e) {
    WSlot* dst = fp + h->dst;
    if (h->save != WNO_SLOT)
        fp[h->save].u = v;
    if (h->tag != WCATCH_ALL && e) {
        memcpy(dst, e->v, e->n * sizeof *dst);
        dst += e->n;
    } else if (h->tag != WCATCH_ALL) {
        (dst++)->u = v;
    }
    if (h->ref)
        dst->u = v;
}

/**
 * Unwind to the handler of the pending exception. false: no frame of this activation has one.
 * @param r (WRun*)
 * @param at (WFrame*)
 * @return (bool)
 */
static bool unwind(WRun* r, WFrame* at) {
    JSRuntime* rt = r->cx->rt;
    if (rt->terminating || js_stopped(r->cx))
        return false;
    JSValue v = rt->exc;
    WExn* e   = wasm_opaque(r->cx, v, WC_EXCEPTION);
    for (;;) {
        u32 pc            = (u32)(at->pc - at->code->ins) - 1;
        const WHandler* h = wasm_find_handler(at->inst, at->code, pc, e);
        if (h) {
            js_take_exception(r->cx);
            wasm_land(h, at->fp, v, e);
            at->pc = at->code->ins + h->target;
            return true;
        }
        if (r->st->nframes == r->entry)
            return false;
        *at = r->st->frames[--r->st->nframes];
    }
}

/**
 * Raise a new exception with the tag and the values at s; with JSTag, the value itself.
 * @param cx (JSContext*)
 * @param tag (WTag*)
 * @param s (const WSlot*)
 * @return (void)
 */
void wasm_raise(JSContext* cx, WTag* tag, const WSlot* s) {
    if (tag->is_js) {
        js_throw(cx, s->u);
        return;
    }
    WExn* e = wasm_exn_new(cx, tag);
    memcpy(e->v, s, e->n * sizeof *s);
    js_throw(cx, e->obj);
}

/**
 * The number in a slot that is an address of a memory.
 * @param in (const WInst*)
 * @param mem (u32)
 * @param s (WSlot)
 * @return (u64)
 */
static u64 address_in(const WInst* in, u32 mem, WSlot s) {
    return in->mod->mems[mem].is64 ? s.u : s.w;
}

/**
 * memory.fill, memory.copy and memory.init on the operands at s. NULL, or the trap.
 * @param in (WInst*)
 * @param i (const WIns*) b: the memory; c: the one copied from; behind it the segment
 * @param s (const WSlot*)
 * @return (const char*)
 */
const char* wasm_bulk_memory(WInst* in, const WIns* i, const WSlot* s) {
    static const char* const oob = "memory access out of bounds";
    WMemory* m                   = in->mems[i->b];
    u64 dst                      = address_in(in, i->b, s[0]);
    if (i->op == WI_MEM_INIT) {
        const char* trap = NULL;
        return wasm_data_init(in, i->b, i[1].lo, dst, s[1].w, s[2].w, &trap) ? NULL : trap;
    }
    u64 len = wasm_memory_len(m);
    if (i->op == WI_MEM_FILL) {
        u64 n = address_in(in, i->b, s[2]);
        if (n > len || dst > len - n)
            return oob;
        memset(m->base + dst, s[1].b[0], n);
        return NULL;
    }
    WMemory* from = in->mems[i->c];
    u64 src       = address_in(in, i->c, s[1]);
    u64 n = in->mod->mems[i->b].is64 && in->mod->mems[i->c].is64 ? s[2].u : s[2].w;
    u64 has = wasm_memory_len(from);
    if (n > len || dst > len - n || n > has || src > has - n)
        return oob;
    memmove(m->base + dst, from->base + src, n);
    return NULL;
}

/**
 * The table instructions but call_indirect, on the operands at s. NULL, or the trap.
 * @param cx (JSContext*)
 * @param in (WInst*)
 * @param i (const WIns*)
 * @param s (WSlot*)
 * @return (const char*)
 */
const char* wasm_table_op(JSContext* cx, WInst* in, const WIns* i, WSlot* s) {
    static const char* const oob = "table index is out of bounds";
    WTable* t                    = in->tables[i->b];
    switch (i->op) {
    case WI_TABLE_GET:
        if (s[0].w >= t->n)
            return oob;
        s[0].u = wasm_table_get(cx, t, s[0].w);
        return NULL;
    case WI_TABLE_SET:
        if (s[0].w >= t->n)
            return oob;
        wasm_table_put(t, s[0].w, s[1].u);
        return NULL;
    case WI_TABLE_GROW:
        s[0].u = (u32)wasm_table_grow(cx, t, s[1].w, s[0].u);
        return NULL;
    case WI_TABLE_FILL:
        if ((u64)s[0].w + s[2].w > t->n)
            return oob;
        for (u32 k = 0; k < s[2].w; k++)
            wasm_table_put(t, s[0].w + k, s[1].u);
        return NULL;
    case WI_TABLE_COPY: {
        WTable* from = in->tables[i[1].u];
        if ((u64)s[0].w + s[2].w > t->n || (u64)s[1].w + s[2].w > from->n)
            return oob;
        memmove(t->e + s[0].w, from->e + s[1].w, s[2].w * sizeof *t->e);
        return NULL;
    }
    default: {
        const char* trap = NULL;
        return wasm_table_init(cx, in, i->b, i[1].lo, s[0].w, s[1].w, s[2].w, &trap) ? NULL : trap;
    }
    }
}

#define RU(x) (fp[x].u)
#define RS(x) (fp[x].s)
#define RW(x) (fp[x].w)
#define RI(x) (fp[x].i)
#define RF(x) (fp[x].f)
#define RD(x) (fp[x].d)
#define SETW(x, val) (fp[x].u = (u32)(val))
#define SETF(x, val)                                                                               \
    (fp[x].u = (union {                                                                            \
                   f32 f;                                                                          \
                   u32 u;                                                                          \
               }){.f = (val)}                                                                      \
                   .u)
#define NEXT(n)                                                                                    \
    do {                                                                                           \
        pc += (n);                                                                                 \
        goto* labels[pc->op];                                                                      \
    } while (0)
#define TRAP(msg)                                                                                  \
    do {                                                                                           \
        run.trap = (msg);                                                                          \
        goto trap;                                                                                 \
    } while (0)
#define JUMP(w)                                                                                    \
    do {                                                                                           \
        const WIns* w_ = (w);                                                                      \
        pc             = w_ + w_->d;                                                               \
        if (UNLIKELY(--ticks < 0))                                                                 \
            goto poll;                                                                             \
        goto* labels[pc->op];                                                                      \
    } while (0)

#define LAND()                                                                                     \
    do {                                                                                           \
        LOAD_MEM();                                                                                \
        if (UNLIKELY(--ticks < 0))                                                                 \
            goto poll;                                                                             \
        goto* labels[pc->op];                                                                      \
    } while (0)
#define FAR_STEP()                                                                                 \
    do {                                                                                           \
        st->top  = fp + code->nslots;                                                              \
        run.trap = wasm_far_access(inst, pc, fp);                                                  \
        if (run.trap)                                                                              \
            goto trap;                                                                             \
        NEXT(3);                                                                                   \
    } while (0)
#define BIN32(name, expr)                                                                          \
    L_I32_##name : {                                                                               \
        u32 x = RW(pc->b), y = RW(pc->c);                                                          \
        SETW(pc->a, expr);                                                                         \
        NEXT(1);                                                                                   \
    }                                                                                              \
    L_I32_##name##_I : {                                                                           \
        u32 x = RW(pc->b), y = (u32)(i16)pc->c;                                                    \
        SETW(pc->a, expr);                                                                         \
        NEXT(1);                                                                                   \
    }
#define BIN64(name, expr)                                                                          \
    L_I64_##name : {                                                                               \
        u64 x = RU(pc->b), y = RU(pc->c);                                                          \
        RU(pc->a) = expr;                                                                          \
        NEXT(1);                                                                                   \
    }                                                                                              \
    L_I64_##name##_I : {                                                                           \
        u64 x = RU(pc->b), y = (u64)(i16)pc->c;                                                    \
        RU(pc->a) = expr;                                                                          \
        NEXT(1);                                                                                   \
    }
#define CMP(T, U, I, name, op, cast)                                                               \
    L_##T##_##name : {                                                                             \
        RU(pc->a) = (cast)(U)fp[pc->b].u op(cast)(U) fp[pc->c].u;                                  \
        NEXT(1);                                                                                   \
    }                                                                                              \
    L_##T##_##name##_I : {                                                                         \
        RU(pc->a) = (cast)(U)fp[pc->b].u op(cast)(U)(I)(i16)pc->c;                                 \
        NEXT(1);                                                                                   \
    }                                                                                              \
    L_BR_##T##_##name : {                                                                          \
        if ((cast)(U)fp[pc->b].u op(cast)(U) fp[pc->c].u)                                          \
            JUMP(pc + 1);                                                                          \
        NEXT(2);                                                                                   \
    }                                                                                              \
    L_BR_##T##_##name##_I : {                                                                      \
        if ((cast)(U)fp[pc->b].u op(cast)(U)(I)(i16)pc->c)                                         \
            JUMP(pc + 1);                                                                          \
        NEXT(2);                                                                                   \
    }
#define CMP_ALL(T, U, I)                                                                           \
    CMP(T, U, I, EQ, ==, U)                                                                        \
    CMP(T, U, I, NE, !=, U)                                                                        \
    CMP(T, U, I, LT_S, <, I)                                                                       \
    CMP(T, U, I, GE_S, >=, I)                                                                      \
    CMP(T, U, I, LT_U, <, U)                                                                       \
    CMP(T, U, I, GE_U, >=, U)                                                                      \
    CMP(T, U, I, GT_S, >, I)                                                                       \
    CMP(T, U, I, LE_S, <=, I)                                                                      \
    CMP(T, U, I, GT_U, >, U)                                                                       \
    CMP(T, U, I, LE_U, <=, U)
#define FCMP(T, R, name, op)                                                                       \
    L_##T##_##name : {                                                                             \
        RU(pc->a) = R(pc->b) op R(pc->c);                                                          \
        NEXT(1);                                                                                   \
    }
#define F32_BIN(name, expr)                                                                        \
    L_F32_##name : {                                                                               \
        f32 x = RF(pc->b), y = RF(pc->c);                                                          \
        SETF(pc->a, expr);                                                                         \
        NEXT(1);                                                                                   \
    }
#define F64_BIN(name, expr)                                                                        \
    L_F64_##name : {                                                                               \
        f64 x = RD(pc->b), y = RD(pc->c);                                                          \
        RD(pc->a) = expr;                                                                          \
        NEXT(1);                                                                                   \
    }
#define UN(name, stmt)                                                                             \
    L_##name : {                                                                                   \
        stmt;                                                                                      \
        NEXT(1);                                                                                   \
    }
#define TRUNC(name, R, F, least, lo, hi, cast)                                                     \
    L_##name : {                                                                                   \
        F x = R(pc->b);                                                                            \
        if (UNLIKELY(!(x least lo && x < hi)))                                                     \
            TRAP("float unrepresentable in integer range");                                        \
        RU(pc->a) = (u64)cast x;                                                                   \
        NEXT(1);                                                                                   \
    }
#define SAT(name, R, F, lo, hi, min, max, cast, I)                                                 \
    L_##name : {                                                                                   \
        F x       = R(pc->b);                                                                      \
        RU(pc->a) = (u64)cast(x != x ? (I)0 : x <= lo ? min : x >= hi ? max : (I)x);               \
        NEXT(1);                                                                                   \
    }
#define EA(n)                                                                                      \
    u64 ea = RU(pc->b) + pc->c;                                                                    \
    if (UNLIKELY(!reaches(inst, ea + (n), &mem_len)))                                              \
        TRAP("memory access out of bounds");
#define LOAD(name, T, stmt)                                                                        \
    L_##name : {                                                                                   \
        EA(sizeof(T))                                                                              \
        T x;                                                                                       \
        memcpy(&x, mem + ea, sizeof x);                                                            \
        stmt;                                                                                      \
        NEXT(1);                                                                                   \
    }
#define STORE(name, T)                                                                             \
    L_##name : {                                                                                   \
        EA(sizeof(T))                                                                              \
        T x = (T)RU(pc->a);                                                                        \
        memcpy(mem + ea, &x, sizeof x);                                                            \
        NEXT(1);                                                                                   \
    }
#define LOAD_MEM()                                                                                 \
    do {                                                                                           \
        mem     = inst->mod->nmems ? inst->mems[0]->base : NULL;                                   \
        mem_len = inst->mod->nmems ? inst->mems[0]->len : 0;                                       \
    } while (0)

/**
 * memory.grow of the number of pages in the slot s, which gets the old size or -1.
 * @param cx (JSContext*)
 * @param in (WInst*)
 * @param mem (u32)
 * @param s (WSlot*)
 * @return (void)
 */
static void grow_by(JSContext* cx, WInst* in, u32 mem, WSlot* s) {
    u64 pages = address_in(in, mem, *s);
    i64 old   = pages > UINT32_MAX ? -1 : wasm_memory_grow(cx, in->mems[mem], (u32)pages);
    s->u      = in->mod->mems[mem].is64 ? (u64)old : (u32)old;
}

/**
 * Whether the memory reaches to `end`: another thread may have made a shared one larger.
 * @param in (const WInst*)
 * @param end (u64)
 * @param len (u64*) the size known so far
 * @return (bool)
 */
static inline bool reaches(const WInst* in, u64 end, u64* len) {
    if (LIKELY(end <= *len))
        return true;
    *len = wasm_memory_len(in->mems[0]);
    return end <= *len;
}

/**
 * Whether a function has code for the interpreter.
 * @param f (const WFunc*)
 * @return (bool)
 */
static inline bool interpreted(const WFunc* f) { return f->code && f->code->ins; }

/**
 * Throw the error of a trap; an empty one stands for an exception that is there already.
 * @param cx (JSContext*)
 * @param trap (const char*)
 * @return (void)
 */
static void throw_trap(JSContext* cx, const char* trap) {
    if (*trap)
        wasm_trap(cx, trap);
}

/**
 * Run f, a function with code, on the arguments at base; the results replace them. false: an
 * exception is pending.
 * @param cx (JSContext*)
 * @param f (const WFunc*)
 * @param base (WSlot*)
 * @return (bool)
 */
static bool run_code(JSContext* cx, const WFunc* f, WSlot* base) {
    static const void* const labels[] = {
#define X(n) &&L_##n,
        WASM_OPS(X)
#undef X
    };
    WState* st        = cx->rt->wasm;
    WRun run          = {.cx = cx, .st = st, .entry = st->nframes};
    WInst* inst       = f->inst;
    const WCode* code = f->code;
    WSlot* fp         = base;
    const WIns* pc    = code->ins;
    u8* mem;
    u64 mem_len;
    int ticks = WPOLL;
    const WFunc* target;
    WSlot* args;

    if (UNLIKELY(fp + code->nslots > st->stack_end))
        goto overflow;
    memset(fp + code->pslots, 0, (size_t)(code->lslots - code->pslots) * sizeof *fp);
    LOAD_MEM();
    goto* labels[pc->op];

    CMP_ALL(I32, u32, i32)
    CMP_ALL(I64, u64, i64)
    BIN32(ADD, x + y)
    BIN32(SUB, x - y)
    BIN32(MUL, x * y)
    BIN32(AND, x & y)
    BIN32(OR, x | y)
    BIN32(XOR, x ^ y)
    BIN32(SHL, x << (y & 31))
    BIN32(SHR_S, (i32)x >> (y & 31))
    BIN32(SHR_U, x >> (y & 31))
    BIN32(ROTL, (x << (y & 31)) | (x >> (-y & 31)))
    BIN32(ROTR, (x >> (y & 31)) | (x << (-y & 31)))
    BIN64(ADD, x + y)
    BIN64(SUB, x - y)
    BIN64(MUL, x * y)
    BIN64(AND, x & y)
    BIN64(OR, x | y)
    BIN64(XOR, x ^ y)
    BIN64(SHL, x << (y & 63))
    BIN64(SHR_S, (u64)((i64)x >> (y & 63)))
    BIN64(SHR_U, x >> (y & 63))
    BIN64(ROTL, (x << (y & 63)) | (x >> (-y & 63)))
    BIN64(ROTR, (x >> (y & 63)) | (x << (-y & 63)))

L_I32_DIV_S: {
    i32 x = RI(pc->b), y = RI(pc->c);
    if (UNLIKELY(!y))
        TRAP("divide by zero");
    if (UNLIKELY(y == -1 && x == INT32_MIN))
        TRAP("divide result unrepresentable");
    SETW(pc->a, x / y);
    NEXT(1);
}
L_I32_DIV_U: {
    u32 x = RW(pc->b), y = RW(pc->c);
    if (UNLIKELY(!y))
        TRAP("divide by zero");
    SETW(pc->a, x / y);
    NEXT(1);
}
L_I32_REM_S: {
    i32 x = RI(pc->b), y = RI(pc->c);
    if (UNLIKELY(!y))
        TRAP("remainder by zero");
    SETW(pc->a, y == -1 ? 0 : x % y);
    NEXT(1);
}
L_I32_REM_U: {
    u32 x = RW(pc->b), y = RW(pc->c);
    if (UNLIKELY(!y))
        TRAP("remainder by zero");
    SETW(pc->a, x % y);
    NEXT(1);
}
L_I64_DIV_S: {
    i64 x = RS(pc->b), y = RS(pc->c);
    if (UNLIKELY(!y))
        TRAP("divide by zero");
    if (UNLIKELY(y == -1 && x == INT64_MIN))
        TRAP("divide result unrepresentable");
    RS(pc->a) = x / y;
    NEXT(1);
}
L_I64_DIV_U: {
    u64 x = RU(pc->b), y = RU(pc->c);
    if (UNLIKELY(!y))
        TRAP("divide by zero");
    RU(pc->a) = x / y;
    NEXT(1);
}
L_I64_REM_S: {
    i64 x = RS(pc->b), y = RS(pc->c);
    if (UNLIKELY(!y))
        TRAP("remainder by zero");
    RS(pc->a) = y == -1 ? 0 : x % y;
    NEXT(1);
}
L_I64_REM_U: {
    u64 x = RU(pc->b), y = RU(pc->c);
    if (UNLIKELY(!y))
        TRAP("remainder by zero");
    RU(pc->a) = x % y;
    NEXT(1);
}

    UN(I32_CLZ, SETW(pc->a, RW(pc->b) ? __builtin_clz(RW(pc->b)) : 32))
    UN(I32_CTZ, SETW(pc->a, RW(pc->b) ? __builtin_ctz(RW(pc->b)) : 32))
    UN(I32_POPCNT, SETW(pc->a, __builtin_popcount(RW(pc->b))))
    UN(I64_CLZ, RU(pc->a) = RU(pc->b) ? (u64)__builtin_clzll(RU(pc->b)) : 64)
    UN(I64_CTZ, RU(pc->a) = RU(pc->b) ? (u64)__builtin_ctzll(RU(pc->b)) : 64)
    UN(I64_POPCNT, RU(pc->a) = (u64)__builtin_popcountll(RU(pc->b)))
    UN(I32_EXT8, SETW(pc->a, (i8)RW(pc->b)))
    UN(I32_EXT16, SETW(pc->a, (i16)RW(pc->b)))
    UN(I64_EXT8, RS(pc->a) = (i8)RU(pc->b))
    UN(I64_EXT16, RS(pc->a) = (i16)RU(pc->b))
    UN(I64_EXT32, RS(pc->a) = (i32)RU(pc->b))
    UN(WRAP, RU(pc->a) = RW(pc->b))

    FCMP(F32, RF, EQ, ==)
    FCMP(F32, RF, NE, !=)
    FCMP(F32, RF, LT, <)
    FCMP(F32, RF, GT, >)
    FCMP(F32, RF, LE, <=)
    FCMP(F32, RF, GE, >=)
    FCMP(F64, RD, EQ, ==)
    FCMP(F64, RD, NE, !=)
    FCMP(F64, RD, LT, <)
    FCMP(F64, RD, GT, >)
    FCMP(F64, RD, LE, <=)
    FCMP(F64, RD, GE, >=)
    UN(F32_ABS, RU(pc->a) = RW(pc->b) & 0x7FFFFFFFu)
    UN(F32_NEG, RU(pc->a) = RW(pc->b) ^ 0x80000000u)
    UN(F32_CEIL, SETF(pc->a, __builtin_ceilf(RF(pc->b))))
    UN(F32_FLOOR, SETF(pc->a, __builtin_floorf(RF(pc->b))))
    UN(F32_TRUNC, SETF(pc->a, __builtin_truncf(RF(pc->b))))
    UN(F32_NEAREST, SETF(pc->a, __builtin_rintf(RF(pc->b))))
    UN(F32_SQRT, SETF(pc->a, __builtin_sqrtf(RF(pc->b))))
    F32_BIN(ADD, x + y)
    F32_BIN(SUB, x - y)
    F32_BIN(MUL, x * y)
    F32_BIN(DIV, x / y)
    F32_BIN(MIN, wasm_f32_min(x, y))
    F32_BIN(MAX, wasm_f32_max(x, y))
    UN(F32_COPYSIGN, RU(pc->a) = (RW(pc->b) & 0x7FFFFFFFu) | (RW(pc->c) & 0x80000000u))
    UN(F64_ABS, RU(pc->a) = RU(pc->b) & ~(1ull << 63))
    UN(F64_NEG, RU(pc->a) = RU(pc->b) ^ (1ull << 63))
    UN(F64_CEIL, RD(pc->a) = __builtin_ceil(RD(pc->b)))
    UN(F64_FLOOR, RD(pc->a) = __builtin_floor(RD(pc->b)))
    UN(F64_TRUNC, RD(pc->a) = __builtin_trunc(RD(pc->b)))
    UN(F64_NEAREST, RD(pc->a) = __builtin_rint(RD(pc->b)))
    UN(F64_SQRT, RD(pc->a) = __builtin_sqrt(RD(pc->b)))
    F64_BIN(ADD, x + y)
    F64_BIN(SUB, x - y)
    F64_BIN(MUL, x * y)
    F64_BIN(DIV, x / y)
    F64_BIN(MIN, wasm_f64_min(x, y))
    F64_BIN(MAX, wasm_f64_max(x, y))
    UN(F64_COPYSIGN, RU(pc->a) = (RU(pc->b) & ~(1ull << 63)) | (RU(pc->c) & (1ull << 63)))

    TRUNC(I32_TRUNC_F32_S, RF, f32, >=, -0x1p31f, 0x1p31f, (u32)(i32))
    TRUNC(I32_TRUNC_F32_U, RF, f32, >, -1.0f, 0x1p32f, (u32))
    TRUNC(I32_TRUNC_F64_S, RD, f64, >, -0x1.00000002p31, 0x1p31, (u32)(i32))
    TRUNC(I32_TRUNC_F64_U, RD, f64, >, -1.0, 0x1p32, (u32))
    TRUNC(I64_TRUNC_F32_S, RF, f32, >=, -0x1p63f, 0x1p63f, (i64))
    TRUNC(I64_TRUNC_F32_U, RF, f32, >, -1.0f, 0x1p64f, (u64))
    TRUNC(I64_TRUNC_F64_S, RD, f64, >=, -0x1p63, 0x1p63, (i64))
    TRUNC(I64_TRUNC_F64_U, RD, f64, >, -1.0, 0x1p64, (u64))
    UN(F32_I32_S, SETF(pc->a, (f32)RI(pc->b)))
    UN(F32_I32_U, SETF(pc->a, (f32)RW(pc->b)))
    UN(F32_I64_S, SETF(pc->a, (f32)RS(pc->b)))
    UN(F32_I64_U, SETF(pc->a, (f32)RU(pc->b)))
    UN(F32_F64, SETF(pc->a, (f32)RD(pc->b)))
    UN(F64_I32_S, RD(pc->a) = RI(pc->b))
    UN(F64_I32_U, RD(pc->a) = RW(pc->b))
    UN(F64_I64_S, RD(pc->a) = (f64)RS(pc->b))
    UN(F64_I64_U, RD(pc->a) = (f64)RU(pc->b))
    UN(F64_F32, RD(pc->a) = (f64)RF(pc->b))
    SAT(I32_SAT_F32_S, RF, f32, -0x1p31f, 0x1p31f, INT32_MIN, INT32_MAX, (u32), i32)
    SAT(I32_SAT_F32_U, RF, f32, 0, 0x1p32f, 0, UINT32_MAX, (u32), u32)
    SAT(I32_SAT_F64_S, RD, f64, -0x1p31, 0x1p31, INT32_MIN, INT32_MAX, (u32), i32)
    SAT(I32_SAT_F64_U, RD, f64, 0, 0x1p32, 0, UINT32_MAX, (u32), u32)
    SAT(I64_SAT_F32_S, RF, f32, -0x1p63f, 0x1p63f, INT64_MIN, INT64_MAX, (u64), i64)
    SAT(I64_SAT_F32_U, RF, f32, 0, 0x1p64f, 0, UINT64_MAX, (u64), u64)
    SAT(I64_SAT_F64_S, RD, f64, -0x1p63, 0x1p63, INT64_MIN, INT64_MAX, (u64), i64)
    SAT(I64_SAT_F64_U, RD, f64, 0, 0x1p64, 0, UINT64_MAX, (u64), u64)

    LOAD(LOAD8_U, u8, RU(pc->a) = x)
    LOAD(LOAD16_U, u16, RU(pc->a) = x)
    LOAD(LOAD32_U, u32, RU(pc->a) = x)
    LOAD(LOAD64, u64, RU(pc->a) = x)
    LOAD(FLOAD32, u32, RU(pc->a) = x)
    LOAD(FLOAD64, u64, RU(pc->a) = x)
    LOAD(I32_LOAD8_S, i8, SETW(pc->a, x))
    LOAD(I32_LOAD16_S, i16, SETW(pc->a, x))
    LOAD(I64_LOAD8_S, i8, RS(pc->a) = x)
    LOAD(I64_LOAD16_S, i16, RS(pc->a) = x)
    LOAD(I64_LOAD32_S, i32, RS(pc->a) = x)
    STORE(STORE8, u8)
    STORE(STORE16, u16)
    STORE(STORE32, u32)
    STORE(STORE64, u64)
    STORE(FSTORE32, u32)
    STORE(FSTORE64, u64)

L_ADDR:
    RU(pc->a) = (u64)RW(pc->b) + pc[1].lo;
    NEXT(2);
L_MOV:
    RU(pc->a) = RU(pc->b);
    NEXT(1);
L_MOV2: {
    WSlot lo = fp[pc->b], hi = fp[pc->b + 1];
    fp[pc->a]     = lo;
    fp[pc->a + 1] = hi;
    NEXT(1);
}
L_CONST2:
    fp[pc->a].u     = pc[1].u;
    fp[pc->a + 1].u = pc[2].u;
    NEXT(3);
L_CONST:
L_FCONST:
    RU(pc->a) = pc[1].u;
    NEXT(2);
L_CONST32:
L_FCONST32:
    RU(pc->a) = pc->hi;
    NEXT(1);
L_SELECT:
    RU(pc->a) = RW(pc[1].lo) ? RU(pc->b) : RU(pc->c);
    NEXT(2);
L_SELECT2: {
    const WSlot* from = fp + (RW(pc[1].lo) ? pc->b : pc->c);
    WSlot lo = from[0], hi = from[1];
    fp[pc->a]     = lo;
    fp[pc->a + 1] = hi;
    NEXT(2);
}
L_GLOBAL_GET:
    fp[pc->a] = inst->globals[pc->d]->v[0];
    NEXT(1);
L_GLOBAL_SET:
    inst->globals[pc->d]->v[0] = fp[pc->a];
    NEXT(1);
L_GLOBAL_GET2:
    memcpy(fp + pc->a, inst->globals[pc->d]->v, 16);
    NEXT(1);
L_GLOBAL_SET2:
    memcpy(inst->globals[pc->d]->v, fp + pc->a, 16);
    NEXT(1);

L_BR:
    JUMP(pc);
L_BRZ:
    if (!RW(pc->b))
        JUMP(pc + 1);
    NEXT(2);
L_BRNZ:
    if (RW(pc->b))
        JUMP(pc + 1);
    NEXT(2);
L_BR_TABLE: {
    u32 i = RW(pc->b);
    JUMP(pc + 1 + MIN(i, pc->c));
}
L_RET:
    memmove(fp, fp + pc->b, pc->c * sizeof *fp);
    goto ret;
L_RET1:
    fp[0] = fp[pc->b];
    goto ret;
L_RET0:
ret: {
    if (st->nframes == run.entry)
        return true;
    const WFrame* up = &st->frames[--st->nframes];
    pc               = up->pc;
    fp               = up->fp;
    code             = up->code;
    if (up->inst != inst) {
        inst = up->inst;
        LOAD_MEM();
    }
    goto* labels[pc->op];
}

L_CALL: {
    const WCode* to = &inst->mod->codes[pc->d];
    WSlot* nfp      = fp + pc->a;
    if (UNLIKELY(!to->ins)) {
        target = &inst->funcs[inst->mod->ifuncs + (u32)pc->d];
        args   = nfp;
        pc += 1;
        goto call;
    }
    if (UNLIKELY(nfp + to->nslots > st->stack_end || st->nframes == WMAX_FRAMES))
        goto overflow;
    st->frames[st->nframes++] = (WFrame){pc + 1, fp, inst, code};
    fp                        = nfp;
    code                      = to;
    for (u32 i = to->pslots; i < to->lslots; i++)
        fp[i].u = 0;
    pc = to->ins;
    if (UNLIKELY(--ticks < 0))
        goto poll;
    goto* labels[pc->op];
}

L_CALL_IMPORT:
    target = &inst->funcs[pc->d];
    args   = fp + pc->a;
    pc += 1;
    goto call;
L_CALL_INDIRECT: {
    const WTable* t = inst->tables[pc->b];
    u32 i           = RW(pc->c);
    if (UNLIKELY(i >= t->n))
        TRAP("table index is out of bounds");
    target = t->e[i].f;
    if (UNLIKELY(!target || target->sig->canon != pc[1].lo))
        TRAP("function signature mismatch");
    args = fp + pc->a;
    pc += 2;
}
call:
    if (interpreted(target)) {
        if (UNLIKELY(args + target->code->nslots > st->stack_end || st->nframes == WMAX_FRAMES))
            goto overflow;
        st->frames[st->nframes++] = (WFrame){pc, fp, inst, code};
        fp                        = args;
        goto enter;
    }
    if (!call_out(&run, target, args, fp + code->nslots))
        goto raise;
    LOAD_MEM();
    goto* labels[pc->op];

enter:
    code = target->code;
    if (inst != target->inst) {
        inst = target->inst;
        LOAD_MEM();
    }
    for (u32 i = code->pslots; i < code->lslots; i++)
        fp[i].u = 0;
    pc = code->ins;
    if (UNLIKELY(--ticks < 0))
        goto poll;
    goto* labels[pc->op];

L_TAIL_CALL:
    target = &inst->funcs[pc->d];
    args   = fp + pc->a;
    goto tail;
L_TAIL_INDIRECT: {
    const WTable* t = inst->tables[pc->b];
    u32 i           = RW(pc->c);
    if (UNLIKELY(i >= t->n))
        TRAP("table index is out of bounds");
    target = t->e[i].f;
    if (UNLIKELY(!target || target->sig->canon != pc[1].lo))
        TRAP("function signature mismatch");
    args = fp + pc->a;
}
tail:
    memmove(fp, args, target->sig->pslots * sizeof *fp);
    if (!interpreted(target)) {
        if (!call_out(&run, target, fp, fp + code->nslots))
            goto raise_above;
        LOAD_MEM();
        goto ret;
    }
    if (UNLIKELY(fp + target->code->nslots > st->stack_end))
        goto overflow;
    goto enter;

L_UNREACHABLE:
    TRAP("unreachable");
L_MEM_SIZE:
    RU(pc->a) = wasm_memory_len(inst->mems[pc->b]) / WPAGE;
    NEXT(1);
L_MEM_GROW:
    st->top = fp + code->nslots;
    grow_by(cx, inst, pc->b, fp + pc->a);
    LOAD_MEM();
    NEXT(1);
L_MEM_FILL:
L_MEM_COPY:
L_MEM_INIT:
    run.trap = wasm_bulk_memory(inst, pc, fp + pc->a);
check_long:
    if (run.trap)
        goto trap;
    NEXT(2);
L_DATA_DROP:
    inst->ndatas[pc[1].lo] = 0;
    NEXT(2);
L_ELEM_DROP:
    inst->nelems[pc[1].lo] = 0;
    NEXT(2);
L_TABLE_SIZE:
    RU(pc->a) = inst->tables[pc->b]->n;
    NEXT(1);
L_TABLE_GET:
L_TABLE_SET:
L_TABLE_GROW:
L_TABLE_FILL:
    st->top  = fp + code->nslots;
    run.trap = wasm_table_op(cx, inst, pc, fp + pc->a);
    if (run.trap)
        goto trap;
    NEXT(1);
L_TABLE_COPY:
L_TABLE_INIT:
    st->top  = fp + code->nslots;
    run.trap = wasm_table_op(cx, inst, pc, fp + pc->a);
    goto check_long;
L_REF_FUNC:
    st->top   = fp + code->nslots;
    RU(pc->a) = wasm_func_obj(cx, &inst->funcs[pc->d]);
    NEXT(1);

L_SIMD:
    wasm_simd(pc->c, fp + pc->a, pc->b);
    NEXT(1);
L_SIMD_MEM: {
    u64 ea = (u64)RW(pc->a) + pc[1].lo;
    if (UNLIKELY(!reaches(inst, ea + wasm_simd_bytes(pc->c), &mem_len)))
        TRAP("memory access out of bounds");
    wasm_simd_mem(pc->c, fp + pc->a, mem + ea, pc->b);
    NEXT(2);
}

L_ATOMIC:
    st->top  = fp + code->nslots;
    run.trap = wasm_atomic(inst, pc->c, 0, pc[1].lo, fp + pc->a);
    goto check_long;
L_FAR_ACCESS:
L_FAR_SIMD:
L_FAR_ATOMIC:
    FAR_STEP();

L_THROW:
    st->top = fp + code->nslots;
    wasm_raise(cx, inst->tags[pc->d], fp + pc->a);
    pc += 1;
    goto raise;
L_THROW_REF:
    if (RU(pc->b) == JS_NULL)
        TRAP("rethrowing null value");
    js_throw(cx, RU(pc->b));
    pc += 1;
raise: {
    WFrame at = {pc, fp, inst, code};
    if (!unwind(&run, &at))
        goto fail;
    pc   = at.pc;
    fp   = at.fp;
    inst = at.inst;
    code = at.code;
    LAND();
}
raise_above: {
    if (st->nframes == run.entry)
        goto fail;
    WFrame at = st->frames[--st->nframes];
    if (!unwind(&run, &at))
        goto fail;
    pc   = at.pc;
    fp   = at.fp;
    inst = at.inst;
    code = at.code;
    LAND();
}
poll:
    ticks = WPOLL;
    cx->rt->budget -= WPOLL;
    if (cx->rt->budget < 0) {
        st->top = fp + code->nslots;
        if (!jerr_interrupt(cx))
            goto fail;
    }
    goto* labels[pc->op];
overflow:
    st->top = MIN(fp + code->nslots, st->stack_end);
    jerr_range(cx, "Maximum call stack size exceeded");
    goto fail;
trap:
    st->top = fp + code->nslots;
    throw_trap(cx, run.trap);
fail:
    st->nframes = run.entry;
    return false;
}

/**
 * Call f with the arguments at base; the results replace them. false: an exception is pending.
 * @param cx (JSContext*)
 * @param f (const WFunc*)
 * @param base (WSlot*)
 * @return (bool)
 */
bool wasm_run(JSContext* cx, const WFunc* f, WSlot* base) {
    WState* st = cx->rt->wasm;
    WSlot* top = st->top;
    CHECK_STACK(cx, false);
    bool ok = f->code && f->code->mc ? wasm_native_run(f, base)
              : f->code              ? run_code(f->inst->cx, f, base)
                                     : wasm_call_host(cx, f, base);
    st->top = top;
    return ok;
}
