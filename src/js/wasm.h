#ifndef JS_WASM_H
#define JS_WASM_H
#include "internal.h"
#include "typed.h"
#include <setjmp.h>
#include <stdatomic.h>

enum {
    WT_ANY       = 0,
    WT_I32       = 0x7F,
    WT_I64       = 0x7E,
    WT_F32       = 0x7D,
    WT_F64       = 0x7C,
    WT_V128      = 0x7B,
    WT_FUNCREF   = 0x70,
    WT_EXTERNREF = 0x6F,
    WT_EXNREF    = 0x69
};

enum { WK_FUNC, WK_TABLE, WK_MEMORY, WK_GLOBAL, WK_TAG };

#define WPAGE 65536u
#define WMODULE_COST(n) ((n) * 5)
#define WMAX_MODULE ((size_t)1 << 28)
#define WMAX_PAGES 65536u
#define WMAX_PAGES64 (1ull << 48)
#define WMAX_TABLE 10000000u
#define WMAX_MEMORIES 100u
#define WMAX_ARITY 1000u

typedef union WSlot {
    u64 u;
    i64 s;
    u32 w;
    i32 i;
    f32 f;
    f64 d;
    u8 b[8];
} WSlot;

typedef union WIns {
    struct {
        u16 op, a, b, c;
    };

    struct {
        u16 op_, a_;
        i32 d;
    };

    struct {
        u32 lo, hi;
    };

    u64 u;
} WIns;

typedef struct WSig {
    const u8* params;
    const u8* results;
    u16 np, nr, pslots, rslots;
    Atom canon;
} WSig;

typedef struct WLimits {
    u64 min, max;
    bool has_max, shared, is64;
} WLimits;

typedef struct WGlobalType {
    u8 type;
    bool mut;
} WGlobalType;

typedef struct WTableType {
    u8 type;
    WLimits lim;
    Str init;
} WTableType;

typedef struct WImport {
    Str module, name;
    u8 kind;
    u32 index;
} WImport;

typedef struct WExport {
    Str name;
    u8 kind;
    u32 index;
} WExport;

typedef struct WGlobalDef {
    WGlobalType t;
    Str init;
} WGlobalDef;

enum { WSEG_ACTIVE, WSEG_PASSIVE, WSEG_DECLARED };

typedef struct WElem {
    u8 mode, type;
    u32 table, n;
    Str offset;
    u32* funcs;
    Str* exprs;
} WElem;

typedef struct WData {
    u8 mode;
    u32 mem;
    Str offset, bytes;
} WData;

typedef struct WHandler {
    u32 start, end, tag, target, seq;
    u16 dst, save;
    bool ref;
} WHandler;

#define WCATCH_ALL 0xFFFFFFFFu
#define WCATCH_DELEGATE 0xFFFFFFFEu
#define WNO_SLOT 0xFFFFu

struct WNative;

typedef struct WCode {
    WIns* ins;
    const u8* mc;
    WHandler* handlers;
    u32 nins, nhandlers;
    u16 nslots, pslots, lslots, rslots;
} WCode;

typedef struct WCustom {
    Str name, bytes;
} WCustom;

typedef struct WModule {
    _Atomic u32 refs;
    Arena arena;
    u8* bytes;
    size_t nbytes;
    bool fed;
    WSig* types;
    WImport* imports;
    WExport* exports;
    WSig** funcs;
    WTableType* tables;
    WLimits* mems;
    WGlobalDef* globals;
    WSig** tags;
    WElem* elems;
    WData* datas;
    WCode* codes;
    WCustom* customs;
    u32 ntypes, nimports, nexports, nfuncs, ntables, nmems, nglobals, ntags, nelems, ndatas, ncodes,
        ncustoms, start;
    u32 ifuncs, itables, imems, iglobals, itags;
    bool has_start;
    struct WNative* native;
} WModule;

typedef struct WDec {
    const u8 *p, *end, *base;
    WModule* m;
    jmp_buf out;
    char err[256];
    size_t err_at;
    Map seen;
    u8* declared;
    u32 data_count;
    bool has_dcount;
    u32 body;
    bool in_body;
    u32 cap[8];
    struct WFn* fn;
    JSWasmFeed* feed;
    size_t limit;
    struct WTeam* team;
} WDec;

typedef struct WInst WInst;

typedef struct WFunc {
    JSValue obj;
    WInst* inst;
    WSig* sig;
    const WCode* code;
    JSValue host;
    void* entry;
    void* own;
    u32 canon;
} WFunc;

typedef struct WMemory {
    JSValue obj;
    u8* base;
    u64 len;
    u32 max;
    WLimits lim;
    JSValue buffer;
    size_t reserved;
    SharedMem* shared;
} WMemory;

typedef struct WTabEnt {
    JSValue v;
    WFunc* f;
} WTabEnt;

typedef struct WTable {
    JSValue obj;
    WTabEnt* e;
    u32 n, cap;
    u8 type;
    WLimits lim;
} WTable;

typedef struct WGlobal {
    JSValue obj;
    WGlobalType t;
    WSlot v[2];
} WGlobal;

typedef struct WTag {
    JSValue obj;
    JSValue mod_obj;
    WSig* sig;
    WSig own;
    bool is_js;
    u8 types[];
} WTag;

typedef struct WExn {
    JSValue obj;
    WTag* tag;
    u32 n;
    WSlot v[];
} WExn;

struct WInst {
    JSValue obj;
    JSContext* cx;
    WModule* mod;
    JSValue mod_obj, exports;
    WFunc* funcs;
    WMemory** mems;
    WTable** tables;
    WGlobal** globals;
    WTag** tags;
    u32* nelems;
    u32* ndatas;
    struct WState* st;
    u8* mem;
    WMemory* mem0;
    void* switcher;
    char* c_limit;
    WSlot* s_limit;
    i32 ticks;
    WGlobal* g[];
};

typedef struct WFrame {
    const WIns* pc;
    WSlot* fp;
    WInst* inst;
    const WCode* code;
} WFrame;

typedef struct WState {
    WSlot *stack, *stack_end, *top;
    WFrame* frames;
    u32 nframes;
    u32 cls[7], njobs;
    void* exit_sp;
} WState;

enum { WC_MODULE, WC_INSTANCE, WC_MEMORY, WC_TABLE, WC_GLOBAL, WC_TAG, WC_EXCEPTION };

#define WSTACK_SLOTS (1u << 20)
#define WSTACK_BYTES ((WSTACK_SLOTS + 2 * 65536u) * sizeof(WSlot))
#define WMAX_FRAMES 40000u

WModule* wasm_module_new(const u8* p, size_t n, char* err, size_t errn);
WModule* wasm_module_take(u8* p, size_t n, char* err, size_t errn);
WModule* wasm_module_stream(JSWasmFeed* f, char* err, size_t errn);
void wasm_module_ref(WModule* m);
void wasm_module_unref(WModule* m);
_Noreturn void wdec_fail(WDec* d, const char* fmt, ...) PRINTF_LIKE(2, 3);
u8 wdec_u8(WDec* d);
u32 wdec_u32(WDec* d);
i32 wdec_i32(WDec* d);
i64 wdec_i64(WDec* d);
u64 wdec_u64(WDec* d);
i64 wdec_i33(WDec* d);
const u8* wdec_bytes(WDec* d, size_t n);
u8 wdec_valtype(WDec* d);
u8 wdec_reftype(WDec* d);
const char* wasm_type_name(u8 t);
u32 wasm_slots(const u8* types, u32 n);
void wasm_const_expr(WDec* d, WInst* inst, u8 want, WSlot out[2]);

/**
 * Slots that a value takes.
 * @param t (u8)
 * @return (u32)
 */
static inline u32 wasm_width(u8 t) { return t == WT_V128 ? 2 : 1; }

/**
 * Is t the type of a floating-point number?
 * @param t (u8)
 * @return (bool)
 */
static inline bool wasm_is_float(u8 t) { return t == WT_F32 || t == WT_F64; }

/**
 * Is t a reference type?
 * @param t (u8)
 * @return (bool)
 */
static inline bool wasm_is_ref(u8 t) {
    return t == WT_FUNCREF || t == WT_EXTERNREF || t == WT_EXNREF;
}

void wasm_team_prepare(void);
void wasm_team_start(WDec* d, const Str* bodies, u32 n, size_t bytes);
void wasm_team_ready(struct WTeam* t, u32 ready);
void wasm_team_finish(WDec* d);
void wasm_team_drop(WDec* d);

JSWasmFeed* wasm_feed_new(void);
void wasm_feed_unref(JSWasmFeed* f);
size_t wasm_feed_wait(JSWasmFeed* f, size_t n);
bool wasm_feed_whole(JSWasmFeed* f);
u8* wasm_feed_bytes(const JSWasmFeed* f);
void wasm_feed_give(JSWasmFeed* f, WModule* m);

void wasm_compile_body(WDec* d, const WSig* sig, WCode* code);
void wasm_fn_free(struct WFn* f);
char wasm_simd_shape(u32 sub);

bool wasm_run(JSContext* cx, const WFunc* f, WSlot* base);
const char* wasm_atomic(WInst* in, u32 sub, u32 mem, u64 offset, WSlot* s);
const char* wasm_far_access(WInst* in, const WIns* i, WSlot* fp);

typedef enum {
    WA_LOAD,
    WA_STORE,
    WA_ADD,
    WA_SUB,
    WA_AND,
    WA_OR,
    WA_XOR,
    WA_XCHG,
    WA_CMPXCHG,
    WA_NOTIFY,
    WA_WAIT,
    WA_FENCE
} WAtomicKind;

typedef struct WAtomic {
    u8 kind, type, size;
} WAtomic;

WAtomic wasm_atomic_info(u32 sub);
bool wasm_call_host(JSContext* cx, const WFunc* f, WSlot* s);
const WHandler* wasm_find_handler(const WInst* in, const WCode* code, u32 pc, const WExn* e);
void wasm_land(const WHandler* h, WSlot* fp, JSValue v, const WExn* e);
void wasm_raise(JSContext* cx, WTag* tag, const WSlot* s);
const char* wasm_bulk_memory(WInst* in, const WIns* i, const WSlot* s);
const char* wasm_table_op(JSContext* cx, WInst* in, const WIns* i, WSlot* s);
#define WPOLL 2048
const char* wasm_trap_text(u32 kind);

extern int wasm_compiler;
bool wasm_native_ready(void);
void wasm_native_free(WModule* m);
void wasm_native_link(WInst* in);
bool wasm_native_run(const WFunc* f, WSlot* base);
#define WREACH ((8ull << 30) + WPAGE)
void wasm_simd(u32 sub, WSlot* s, u32 lane);
u32 wasm_simd_bytes(u32 sub);
void wasm_simd_mem(u32 sub, WSlot* s, u8* p, u32 lane);

/**
 * The smaller number; NaN if either is, and -0 is less than 0.
 * @param a (f32)
 * @param b (f32)
 * @return (f32)
 */
static inline f32 wasm_f32_min(f32 a, f32 b) {
#ifdef __aarch64__
    f32 r;
    __asm__("fmin %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    if (a != a || b != b)
        return a + b;
    return a < b || (a == b && signbit(a)) ? a : b;
#endif
}

/**
 * The larger number; NaN if either is, and -0 is less than 0.
 * @param a (f32)
 * @param b (f32)
 * @return (f32)
 */
static inline f32 wasm_f32_max(f32 a, f32 b) {
#ifdef __aarch64__
    f32 r;
    __asm__("fmax %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    if (a != a || b != b)
        return a + b;
    return a > b || (a == b && !signbit(a)) ? a : b;
#endif
}

/**
 * The smaller number; NaN if either is, and -0 is less than 0.
 * @param a (f64)
 * @param b (f64)
 * @return (f64)
 */
static inline f64 wasm_f64_min(f64 a, f64 b) {
#ifdef __aarch64__
    f64 r;
    __asm__("fmin %d0, %d1, %d2" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    if (a != a || b != b)
        return a + b;
    return a < b || (a == b && signbit(a)) ? a : b;
#endif
}

/**
 * The larger number; NaN if either is, and -0 is less than 0.
 * @param a (f64)
 * @param b (f64)
 * @return (f64)
 */
static inline f64 wasm_f64_max(f64 a, f64 b) {
#ifdef __aarch64__
    f64 r;
    __asm__("fmax %d0, %d1, %d2" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    if (a != a || b != b)
        return a + b;
    return a > b || (a == b && !signbit(a)) ? a : b;
#endif
}

WState* wasm_state(JSRuntime* rt);
void wasm_state_free(JSRuntime* rt);
JSValue wasm_trap(JSContext* cx, const char* msg);
JSValue wasm_throw(JSContext* cx, Intrinsic proto, const char* fmt, ...) PRINTF_LIKE(3, 4);
void wasm_space_free(void* p, size_t n);
/**
 * Whether compiled code can run a module: it knows one memory, of 32 bits.
 * @param m (const WModule*)
 * @return (bool)
 */
static inline bool wasm_plain_memory(const WModule* m) {
    return !m->nmems || (m->nmems == 1 && !m->mems[0].is64);
}

WMemory* wasm_memory_new(JSContext* cx, WLimits lim);
WMemory* wasm_memory_adopt(JSContext* cx, SharedMem* s, WLimits lim);
u64 wasm_memory_len(WMemory* m);
i64 wasm_memory_grow(JSContext* cx, WMemory* m, u32 pages);
JSValue wasm_memory_buffer(JSContext* cx, WMemory* m);
JSValue wasm_memory_view(JSContext* cx, WMemory* m, bool resizable);
WTable* wasm_table_new(JSContext* cx, u8 type, WLimits lim, JSValue init);
i64 wasm_table_grow(JSContext* cx, WTable* t, u32 n, JSValue init);
JSValue wasm_table_get(JSContext* cx, WTable* t, u32 i);
void wasm_table_put(WTable* t, u32 i, JSValue v);
WGlobal* wasm_global_new(JSContext* cx, WGlobalType t);
WTag* wasm_tag_new(JSContext* cx, WSig* sig, JSValue mod_obj, const u8* types, u32 n);
WExn* wasm_exn_new(JSContext* cx, WTag* tag);
JSValue wasm_func_obj(JSContext* cx, WFunc* f);
WFunc* wasm_func_of(JSValue v);
bool wasm_from_js(JSContext* cx, JSValue v, u8 type, WSlot* out);
JSValue wasm_to_js(JSContext* cx, u8 type, const WSlot* s);
bool wasm_table_init(JSContext* cx, WInst* in, u32 table, u32 seg, u32 dst, u32 src, u32 n,
                     const char** trap);
bool wasm_data_init(WInst* in, u32 mem, u32 seg, u64 dst, u32 src, u32 n, const char** trap);
JSValue wasm_instantiate(JSContext* cx, JSValue mod_obj, JSValue imports, const char* who,
                         JSValue proto);
void* wasm_opaque(JSContext* cx, JSValue v, int wc);
JSValue wasm_object(JSContext* cx, int wc, void* p, JSValue proto);
#endif
