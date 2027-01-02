#include "os.h"
#include "wasm_x86.h"
#include <stdatomic.h>

#ifdef JIT_X86

#define MAX_BYTES (1u << 27)
#define STUB_BYTES 17u

struct WNative {
    u8* mem;
    u32 size, n;
    u32* at;
    WObj* objs;
    _Atomic u64 bytes;
};

typedef u32 (*XFn)(WInst* in, WSlot* fp);

int wasm_compiler = 1;

/**
 * Throw the error of a trap; an empty one stands for an exception that is there already.
 * @param in (WInst*)
 * @param msg (const char*) NULL: none
 * @return (u32) status
 */
static u32 trapped(WInst* in, const char* msg) {
    if (!msg)
        return XST_OK;
    if (*msg)
        wasm_trap(in->cx, msg);
    return XST_TRAPPED;
}

/**
 * Run a function of any kind on the arguments at args.
 * @param in (WInst*) the caller
 * @param f (const WFunc*)
 * @param args (WSlot*)
 * @param top (WSlot*) the end of what the caller still needs
 * @return (u32) status
 */
static u32 invoke(WInst* in, const WFunc* f, WSlot* args, WSlot* top) {
    volatile JSValue keep = f->inst->obj;
    in->st->top           = MAX(top, args + MAX(f->sig->pslots, f->sig->rslots));
    u32 status;
    if (f->code && f->code->mc) {
        f->inst->c_limit = in->c_limit;
        f->inst->s_limit = in->s_limit;
        status           = ((XFn)(uintptr_t)f->code->mc)(f->inst, args);
    } else {
        status = wasm_run(in->cx, f, args) ? XST_OK : XST_THROWN;
    }
    (void)keep;
    return status;
}

/**
 * Call a function by its number: an import, or one without machine code.
 * @param in (WInst*)
 * @param args (WSlot*)
 * @param func (u32)
 * @return (u32) status
 */
u32 wx_call(WInst* in, WSlot* args, u32 func) { return invoke(in, &in->funcs[func], args, args); }

/**
 * The function in a table, if it has the signature; NULL with the trap thrown.
 * @param in (WInst*)
 * @param table (u32)
 * @param index (u32)
 * @param canon (u32)
 * @param top (WSlot*)
 * @return (const WFunc*)
 */
static const WFunc* element(WInst* in, u32 table, u32 index, u32 canon, WSlot* top) {
    const WTable* t = in->tables[table];
    const WFunc* f  = index < t->n ? t->e[index].f : NULL;
    if (f && f->sig->canon == canon)
        return f;
    in->st->top = top;
    wasm_trap(in->cx, wasm_trap_text(index < t->n ? WTRAP_SIGNATURE : WTRAP_TABLE));
    return NULL;
}

/**
 * call_indirect.
 * @param in (WInst*)
 * @param args (WSlot*)
 * @param table (u32)
 * @param index (u32)
 * @param canon (u32)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_indirect(WInst* in, WSlot* args, u32 table, u32 index, u32 canon, WSlot* top) {
    const WFunc* f = element(in, table, index, canon, top);
    return f ? invoke(in, f, args, top) : XST_TRAPPED;
}

/**
 * return_call_indirect: a function of the same instance is left to the caller to jump to.
 * @param in (WInst*)
 * @param args (WSlot*)
 * @param table (u32)
 * @param index (u32)
 * @param canon (u32)
 * @param fp (WSlot*)
 * @return (XPair) where to jump, or 0 and the status
 */
XPair wx_tail_indirect(WInst* in, WSlot* args, u32 table, u32 index, u32 canon, WSlot* fp) {
    const WFunc* f = element(in, table, index, canon, args);
    if (!f)
        return (XPair){0, XST_TRAPPED};
    memmove(fp, args, f->sig->pslots * sizeof *fp);
    if (f->inst == in && f->code && f->code->mc)
        return (XPair){(u64)(uintptr_t)f->code->mc, 0};
    return (XPair){0, invoke(in, f, fp, fp)};
}

/**
 * Raise a trap that compiled code found itself.
 * @param in (WInst*)
 * @param kind (u32)
 * @param top (WSlot*)
 * @return (void)
 */
void wx_trap(WInst* in, u32 kind, WSlot* top) {
    in->st->top = top;
    wasm_trap(in->cx, wasm_trap_text(kind));
}

/**
 * The stack is full.
 * @param in (WInst*)
 * @param top (WSlot*)
 * @return (void)
 */
void wx_overflow(WInst* in, WSlot* top) {
    in->st->top = MIN(top, in->st->stack_end);
    jerr_range(in->cx, "Maximum call stack size exceeded");
}

/**
 * Look at the interrupt.
 * @param in (WInst*)
 * @param top (WSlot*)
 * @return (u32) 0: stop
 */
u32 wx_poll(WInst* in, WSlot* top) {
    JSRuntime* rt = in->cx->rt;
    rt->budget -= WPOLL;
    in->ticks   = WPOLL;
    in->st->top = top;
    return rt->budget >= 0 || jerr_interrupt(in->cx);
}

/**
 * Whether the memory reaches to end now: another thread may have made a shared one larger.
 * @param in (WInst*)
 * @param end (u64)
 * @return (u32)
 */
u32 wx_reaches(WInst* in, u64 end) { return end <= wasm_memory_len(in->mems[0]); }

/**
 * Find the handler of the pending exception in a compiled function, and hand it over.
 * @param in (WInst*)
 * @param func (u32) among those that the module defines
 * @param pc (u32) the instruction that failed
 * @param fp (WSlot*)
 * @return (const u8*) where to go on; NULL: it has none
 */
const u8* wx_catch(WInst* in, u32 func, u32 pc, WSlot* fp) {
    JSContext* cx = in->cx;
    if (cx->rt->terminating || js_stopped(cx))
        return NULL;
    JSValue v         = cx->rt->exc;
    WExn* e           = wasm_opaque(cx, v, WC_EXCEPTION);
    const WCode* code = &in->mod->codes[func];
    const WHandler* h = wasm_find_handler(in, code, pc, e);
    if (!h)
        return NULL;
    js_take_exception(cx);
    wasm_land(h, fp, v, e);
    const WNative* n = in->mod->native;
    return n->mem + n->at[func] + n->objs[func].lands[h - code->handlers];
}

/**
 * memory.size.
 * @param in (WInst*)
 * @return (u64)
 */
u64 wx_memory_size(WInst* in) { return wasm_memory_len(in->mems[0]) / WPAGE; }

/**
 * memory.grow of the pages in the slot s, which gets the old size.
 * @param in (WInst*)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_memory_grow(WInst* in, WSlot* s, WSlot* top) {
    in->st->top = top;
    s->u        = (u32)wasm_memory_grow(in->cx, in->mems[0], s->w);
    return XST_OK;
}

/**
 * memory.fill, memory.copy and memory.init.
 * @param in (WInst*)
 * @param op (u32)
 * @param s (WSlot*)
 * @param seg (u32)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_bulk(WInst* in, u32 op, WSlot* s, u32 seg, WSlot* top) {
    in->st->top = top;
    const WIns i[] = {{.op = (u16)op}, {.u = seg}};
    return trapped(in, wasm_bulk_memory(in, i, s));
}

/**
 * data.drop and elem.drop.
 * @param in (WInst*)
 * @param data (u32)
 * @param seg (u32)
 * @return (u32) status
 */
u32 wx_drop(WInst* in, u32 data, u32 seg) {
    (data ? in->ndatas : in->nelems)[seg] = 0;
    return XST_OK;
}

/**
 * The table instructions, on the slots at s.
 * @param in (WInst*)
 * @param op_table (u32) the instruction, and the table in the upper half
 * @param word (u32) that follows the instruction
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_table(WInst* in, u32 op_table, u32 word, WSlot* s, WSlot* top) {
    const WIns i[] = {{.op = (u16)op_table, .b = (u16)(op_table >> 16)}, {.u = word}};
    in->st->top    = top;
    return trapped(in, wasm_table_op(in->cx, in, i, s));
}

/**
 * table.size.
 * @param in (WInst*)
 * @param table (u32)
 * @param s (WSlot*)
 * @return (u32) status
 */
u32 wx_table_size(WInst* in, u32 table, WSlot* s) {
    s->u = in->tables[table]->n;
    return XST_OK;
}

/**
 * ref.func, into the slot s.
 * @param in (WInst*)
 * @param func (u32)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_ref_func(WInst* in, u32 func, WSlot* s, WSlot* top) {
    in->st->top = top;
    s->u        = wasm_func_obj(in->cx, &in->funcs[func]);
    return XST_OK;
}

/**
 * throw, with the values at s.
 * @param in (WInst*)
 * @param tag (u32)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_throw(WInst* in, u32 tag, WSlot* s, WSlot* top) {
    in->st->top = top;
    wasm_raise(in->cx, in->tags[tag], s);
    return XST_THROWN;
}

/**
 * throw_ref and rethrow; v is not null.
 * @param in (WInst*)
 * @param v (u64)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_throw_ref(WInst* in, u64 v, WSlot* top) {
    in->st->top = top;
    js_throw(in->cx, v);
    return XST_THROWN;
}

/**
 * The atomic instructions, on the slots at s.
 * @param in (WInst*)
 * @param sub (u32)
 * @param offset (u32)
 * @param s (WSlot*)
 * @param top (WSlot*)
 * @return (u32) status
 */
u32 wx_atomic(WInst* in, u32 sub, u32 offset, WSlot* s, WSlot* top) {
    in->st->top = top;
    return trapped(in, wasm_atomic(in, sub, 0, offset, s));
}

/**
 * Whether this process can compile WebAssembly.
 * @return (bool)
 */
bool wasm_native_ready(void) {
    const char *all = getenv("JS_JIT"), *own = getenv("JS_WASM");
    return (!all || atoi(all)) && (!own || atoi(own)) && jit_mem_init();
}

/**
 * Make room for the machine code of the functions of a module that is being compiled.
 * @param m (const WModule*)
 * @return (WNative*) NULL: the module will be interpreted
 */
WNative* wasm_native_new(const WModule* m) {
    if (!wasm_compiler || !m->ncodes || !wasm_plain_memory(m) || !wasm_native_ready())
        return NULL;
    WNative* n = xcalloc(1, sizeof *n);
    n->n       = m->ncodes;
    n->at      = xreallocarray(NULL, n->n + 1, sizeof *n->at);
    n->objs    = xcalloc(n->n, sizeof *n->objs);
    return n;
}

/**
 * The buffers of the arm64 compiler are not used here.
 * @param j (WJit*)
 * @return (void)
 */
void wjit_free(WJit* j) {}

/**
 * Compile a function that has been validated.
 * @param j (WJit*) of the arm64 compiler, not used
 * @param n (WNative*)
 * @param m (const WModule*)
 * @param i (u32) among those that the module defines
 * @return (void)
 */
void wasm_native_function(WJit* j, WNative* n, const WModule* m, u32 i) {
    X86 x = {0};
    if (atomic_load(&n->bytes) >= MAX_BYTES || !wx_compile(&x, m, i, &n->objs[i]))
        n->objs[i] = (WObj){0};
    else
        atomic_fetch_add(&n->bytes, (u64)n->objs[i].n * 4);
    wx_free(&x);
}

/**
 * The code of a function without machine code: it calls it through its WFunc.
 * @param x (X86*)
 * @param func (u32)
 * @return (void)
 */
static void stub(X86* x, u32 func) {
    x_imm(x, XDX, func);
    x_byte(x, 0x48);
    x_byte(x, 0xB8);
    x_bytes(x, (u64)(uintptr_t)wx_call, 8);
    x_byte(x, 0xFF);
    x_byte(x, 0xE0);
}

/**
 * Put the functions one behind the other and let their calls find each other.
 * @param m (const WModule*)
 * @param n (WNative*)
 * @param x (X86*)
 * @return (void)
 */
static void put_together(const WModule* m, WNative* n, X86* x) {
    for (u32 i = 0; i < n->n; i++) {
        const WObj* o = &n->objs[i];
        while (x->code.n % 16)
            x_byte(x, 0xCC);
        n->at[i] = (u32)x->code.n;
        if (!o->code) {
            stub(x, m->ifuncs + i);
            continue;
        }
        vec_reserve(&x->code, x->code.n + (size_t)o->n * 4 + STUB_BYTES);
        memcpy(x->code.p + x->code.n, o->code, (size_t)o->n * 4);
        x->code.n += (size_t)o->n * 4;
    }
    while (x->code.n % 16)
        x_byte(x, 0xCC);
    n->at[n->n] = (u32)x->code.n;
    for (u32 i = 0; i < n->n; i++) {
        const WObj* o = &n->objs[i];
        for (u32 k = 0; k < o->nfixes; k++)
            x_land(x, n->at[i] + o->fixes[k].at, n->at[o->fixes[k].func]);
    }
}

/**
 * Give the finished code its place in executable memory.
 * @param m (WModule*)
 * @param n (WNative*)
 * @return (void)
 */
void wasm_native_install(WModule* m, WNative* n) {
    X86 x = {0};
    if (atomic_load(&n->bytes) < MAX_BYTES)
        put_together(m, n, &x);
    if (x.code.n && x.code.n < MAX_BYTES)
        n->mem = jit_mem_new_wasm((const u32*)(const void*)x.code.p, (u32)(x.code.n / 4));
    n->size   = (u32)x.code.n;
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
    wx_free(&x);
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
 * Give a new instance what compiled code reads from it.
 * @param in (WInst*)
 * @return (void)
 */
void wasm_native_link(WInst* in) {
    in->ticks   = WPOLL;
    in->s_limit = in->st->stack_end;
}

/**
 * Run a function with machine code on the arguments at base; the results replace them.
 * @param f (const WFunc*)
 * @param base (WSlot*)
 * @return (bool) false: an exception is pending
 */
bool wasm_native_run(const WFunc* f, WSlot* base) {
    WInst* in             = f->inst;
    volatile JSValue keep = in->obj;
    in->c_limit           = in->cx->rt->stack_limit;
    in->s_limit           = in->st->stack_end;
    u32 status            = ((XFn)(uintptr_t)f->code->mc)(in, base);
    (void)keep;
    return status == XST_OK;
}
#endif
