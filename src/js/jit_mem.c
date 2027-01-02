#include "jit.h"
#include "os.h"

#if (defined(__aarch64__) || defined(__x86_64__)) && !defined(NO_JIT)

#define SCRIPT_SIZE ((u32)64 << 20)
#define POOL_SIZE ((u32)768 << 20)
#define PAGE ((u32)16 << 10)
#define IDLE_SIZE ((u32)1 << 20)

typedef struct FreeRange {
    u32 at, size;
} FreeRange;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static u8* g_pool;
static _Atomic u32 g_used;
static u32 g_unit;

typedef VEC(FreeRange) FreeList;

static FreeList g_free[2];

/**
 * Reserve the address space; false when the system does not allow executable memory.
 * @return (bool)
 */
bool jit_mem_init(void) {
    pthread_mutex_lock(&g_lock);
    if (!g_pool) {
        g_unit = (u32)os_code_unit();
        g_pool = os_code_reserve(POOL_SIZE);
        if (g_pool) {
            vec_push(&g_free[0], ((FreeRange){0, SCRIPT_SIZE}));
            vec_push(&g_free[1], ((FreeRange){SCRIPT_SIZE, POOL_SIZE - SCRIPT_SIZE}));
        }
    }
    pthread_mutex_unlock(&g_lock);
    return g_pool != NULL;
}

/**
 * Copy finished machine code to one of the parts of executable memory; NULL when that is full.
 * @param free_list (FreeList*)
 * @param code (const u32*)
 * @param nwords (u32)
 * @return (u8*)
 */
static u8* copy_code(FreeList* free_list, const u32* code, u32 nwords) {
    u32 size = (nwords * 4 + g_unit - 1) & ~(g_unit - 1);
    u8* p    = NULL;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < free_list->n && !p; i++) {
        FreeRange* f = &free_list->p[i];
        if (f->size < size)
            continue;
        p = g_pool + f->at;
        f->at += size;
        f->size -= size;
        if (!f->size)
            vec_remove(free_list, i);
    }
    pthread_mutex_unlock(&g_lock);
    if (!p)
        return NULL;
    g_used += size;
    if (size >= IDLE_SIZE)
        os_mem_use(p, size);
    os_code_put(p, code, (size_t)nwords * 4);
    return p;
}

/**
 * Copy finished machine code to executable memory; NULL when the pool is full.
 * @param code (const u32*)
 * @param nwords (u32)
 * @return (u8*)
 */
u8* jit_mem_new(const u32* code, u32 nwords) { return copy_code(&g_free[0], code, nwords); }

/**
 * The same for the code of a WebAssembly module.
 * @param code (const u32*)
 * @param nwords (u32)
 * @return (u8*)
 */
u8* jit_mem_new_wasm(const u32* code, u32 nwords) { return copy_code(&g_free[1], code, nwords); }

/**
 * Whether an address is in the part that WebAssembly has.
 * @param pc (u64)
 * @return (bool)
 */
bool jit_mem_is_wasm(u64 pc) {
    u64 pool = (u64)(uintptr_t)g_pool;
    return pool && pc >= pool + SCRIPT_SIZE && pc < pool + POOL_SIZE;
}

/**
 * Give back what jit_mem_new returned for code of size bytes.
 * @param p (u8*)
 * @param size (u32)
 * @return (void)
 */
void jit_mem_free(u8* p, u32 size) {
    size        = (size + g_unit - 1) & ~(g_unit - 1);
    u32 at      = (u32)(p - g_pool);
    FreeList* l = &g_free[at >= SCRIPT_SIZE];
    if (size >= IDLE_SIZE) {
        u32 from = (at + PAGE - 1) & ~(PAGE - 1), to = (at + size) & ~(PAGE - 1);
        os_mem_idle(g_pool + from, to - from);
    }
    g_used -= size;
    pthread_mutex_lock(&g_lock);
    size_t lo = 0, hi = l->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (l->p[mid].at < at)
            lo = mid + 1;
        else
            hi = mid;
    }
    bool after  = lo < l->n && l->p[lo].at == at + size;
    bool before = lo > 0 && l->p[lo - 1].at + l->p[lo - 1].size == at;
    if (before) {
        l->p[lo - 1].size += size;
        if (after) {
            l->p[lo - 1].size += l->p[lo].size;
            vec_remove(l, lo);
        }
    } else if (after) {
        l->p[lo].at = at;
        l->p[lo].size += size;
    } else {
        vec_insert(l, lo, (FreeRange){at, size});
    }
    pthread_mutex_unlock(&g_lock);
}

/**
 * Change one word of data that lies between the code. Only the thread that runs the code may.
 * @param p (u64*)
 * @param v (u64)
 * @return (void)
 */
void jit_mem_write(u64* p, u64 v) { os_code_put(p, &v, sizeof v); }

/**
 * How many bytes of machine code there are in the process.
 * @return (u32)
 */
u32 jit_mem_used(void) { return g_used; }

#else
/**
 * There is no machine code for this processor.
 * @return (bool)
 */
bool jit_mem_init(void) { return false; }

/**
 * How many bytes of machine code there are in the process.
 * @return (u32)
 */
u32 jit_mem_used(void) { return 0; }

/**
 * Never called: see jit_mem_init.
 * @param code (const u32*)
 * @param nwords (u32)
 * @return (u8*)
 */
u8* jit_mem_new(const u32* code, u32 nwords) { return NULL; }

/**
 * Never called: see jit_mem_init.
 * @param code (const u32*)
 * @param nwords (u32)
 * @return (u8*)
 */
u8* jit_mem_new_wasm(const u32* code, u32 nwords) { return NULL; }

/**
 * There is no such code.
 * @param pc (u64)
 * @return (bool)
 */
bool jit_mem_is_wasm(u64 pc) { return false; }

/**
 * Never called: see jit_mem_init.
 * @param p (u8*)
 * @param size (u32)
 * @return (void)
 */
void jit_mem_free(u8* p, u32 size) {}

/**
 * Never called: see jit_mem_init.
 * @param p (u64*)
 * @param v (u64)
 * @return (void)
 */
void jit_mem_write(u64* p, u64 v) {}
#endif

/**
 * Mark the functions whose bytecode is part of compiled code.
 * @param t (JSTracer*)
 * @param c (const FnCode*)
 * @return (void)
 */
void jit_trace(JSTracer* t, const FnCode* c) {
    for (const JitCode* j = c->jit; j; j = j->next)
        for (u32 i = 0; i < j->ncodes; i++)
            gc_mark_cell(t, j->codes[i]);
}

/**
 * Blot out the shapes in compiled code that a collection found dead, before their memory holds
 * another one.
 * @param rt (JSRuntime*)
 * @param c (FnCode*)
 * @return (void)
 */
void jit_sweep(JSRuntime* rt, FnCode* c) {
    for (const JitCode* j = c->jit; j; j = j->next) {
        u64* s = (u64*)(void*)(j->mem + j->shapes);
        for (u32 i = 0; i < j->nshapes; i++)
            if (s[i] != (u64)(uintptr_t)IC_DEAD && !gc_is_marked(rt, (const void*)(uintptr_t)s[i]))
                jit_mem_write(&s[i], (u64)(uintptr_t)IC_DEAD);
    }
}

/**
 * Free the compiled code of a function, older versions included.
 * @param c (FnCode*)
 * @return (void)
 */
void jit_free(FnCode* c) {
    for (JitCode *j = c->jit, *n; j; j = n) {
        n = j->next;
        jit_mem_free(j->mem, j->size);
        free(j->entries);
        free(j->codes);
        free(j);
    }
    c->jit       = NULL;
    c->jit_entry = NULL;
}
