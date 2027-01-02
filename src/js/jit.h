#ifndef JIT_H
#define JIT_H
#include "internal.h"

#if defined(__x86_64__) && !defined(NO_JIT)
#define JIT_X86
#endif

enum { FB_DOUBLE = 1, FB_OTHER = 2 };

enum { FB_ELEM_STRING = 0x40, FB_ELEM_ANY = 0xFF };

enum { FB_CALL_ANY = 0xFF };

enum { FOR_SET = 17, FOR_DEFINE = 34 };

typedef enum {
    JI_NONE,
    JI_SQRT,
    JI_ABS,
    JI_FLOOR,
    JI_CEIL,
    JI_TRUNC,
    JI_MAX,
    JI_MIN,
    JI_IMUL,
    JI_CHAR_CODE_AT,
    JI_CHAR_CODE_ANY,
    JI_CHAR_AT,
    JI_PUSH,
    JI_NATIVE,
    JI_COUNT
} JitIntrinsic;

typedef enum { JX_RUN, JX_STEP, JX_BAIL, JX_LEAVE, JX_RETURN, JX_THROW } JitReason;

enum { ITER_INDEX = 0x22 };

typedef struct JitExit {
    u64 reason;
    JSValue v;
} JitExit;

typedef struct JitEntry {
    u32 pc, at;
} JitEntry;

typedef struct JitCode {
    u8* mem;
    u32 size, nentries;
    JitEntry* entries;
    u32 shapes, nshapes;
    FnCode** codes;
    u32 ncodes;
    struct JitCode* next;
} JitCode;

typedef struct JitCall {
    u64 kind, v;
} JitCall;

extern int jit_threshold;
extern u32 jit_window;
extern _Thread_local int jit_melts;
extern _Thread_local u32 jit_melted;

bool jit_mem_init(void);
u8* jit_mem_new(const u32* code, u32 nwords);
u8* jit_mem_new_wasm(const u32* code, u32 nwords);
bool jit_mem_is_wasm(u64 pc);
void jit_mem_free(u8* p, u32 size);
void jit_mem_write(u64* p, u64 v);
void jit_trace(JSTracer* t, const FnCode* c);
void jit_sweep(JSRuntime* rt, FnCode* c);
void jit_free(FnCode* c);
u32 jit_mem_used(void);

enum {
    JIT_TRIES   = 8,
    JIT_SHAPES  = 4,
    JIT_INLINES = 6,
    JIT_PINS    = 5,
    JIT_UNSEEN  = 4,
    JIT_MELTS   = 4
};

#define JIT_THRESHOLD 750
#define JIT_WINDOW 400
void jit_init(void);
bool jit_compile(FnCode* c);
void* jit_entry_at(const FnCode* c, u32 pc);
extern JitExit (*jit_enter)(JSRuntime* rt, void* code, JSValue v);

CallSite vm_site_target(JSRuntime* rt, const u16* pc);
JSValue jh_get_field(JSContext* cx, IC* ic, JSValue v);
i64 jh_put_field(JSContext* cx, IC* ic, JSValue v, JSValue val, u64 strict);
i64 jh_init_field(JSContext* cx, IC* ic, JSValue o, JSValue val);
JSValue jh_get_len(JSContext* cx, IC* ic, JSValue v);
JSValue jh_get_elem(JSContext* cx, JSValue o, JSValue k);
i64 jh_put_elem(JSContext* cx, JSValue o, JSValue k, JSValue v, u64 strict);
JSValue jh_get_global(JSContext* cx, IC* ic, u64 is_typeof);
i64 jh_put_global(JSContext* cx, IC* ic, JSValue v, u64 strict);
JSValue jh_arith(JSContext* cx, u64 op, JSValue a, JSValue b);
i64 jh_compare(JSContext* cx, u64 op, JSValue a, JSValue b);
JSValue jh_new_env(JSContext* cx, Env* parent, u64 n, u64 undefined);
JSValue jh_to_piece(JSContext* cx, JSValue v, u64 how);
JSValue jh_copy_env(JSContext* cx, const Env* o);
JSValue jh_closure(JSContext* cx, FnCode* code, Env* env);
JSValue jh_new_object(JSContext* cx, u64 n);
JSValue jh_new_array(JSContext* cx, u64 n);
i64 jh_array_push(JSContext* cx, JSValue a, JSValue v);
i64 jh_get_iter(JSContext* cx, JSValue v, u64 async, JSValue* b);
i64 jh_iter_next(JSContext* cx, JSValue* b, JSValue* out);
i64 jh_forin_next(JSContext* cx, JSValue it, JSValue* out);
i64 jh_iter_close(JSContext* cx, JSValue* b, u64 throwing);
JSValue jh_get_priv(JSContext* cx, IC* ic, JSValue o, JSValue key);
i64 jh_put_priv(JSContext* cx, IC* ic, JSValue o, JSValue key, JSValue v);
i64 jh_def_priv_field(JSContext* cx, IC* ic, JSValue o, JSValue key, JSValue v, u64 kind);
i64 jh_def_priv(JSContext* cx, JSValue o, JSValue key, JSValue v, u64 kind);
JitCall jh_call(JSContext* cx, JSValue* window, u64 argc, void* ret);
JitCall jh_new(JSContext* cx, JSValue* window, u64 argc, void* ret, u64 has_target);
JSValue jh_push(JSContext* cx, JSValue* window);
JitCall jh_call_spread(JSContext* cx, JSValue* window, void* ret);
JitCall jh_new_spread(JSContext* cx, JSValue* window, void* ret, u64 has_target);
JSValue jh_derived_result(JSContext* cx, JSValue v, JSValue self);
JSValue jh_async_result(JSContext* cx, JSValue v);
JSValue jh_construct_result(JSContext* cx, JSValue v);
JSValue jh_char_code(JSContext* cx, JSValue s, JSValue i);
JSValue jh_char_at(JSContext* cx, JSValue s, JSValue i);
void jh_flatten(JSContext* cx, JSValue s);
i64 jh_strict_equal(JSContext* cx, JSValue a, JSValue b);
i64 jh_loose_equal(JSContext* cx, JSValue a, JSValue b);
i64 jh_truthy(JSContext* cx, JSValue v);
i64 jh_instanceof(JSContext* cx, JSValue v, JSValue c);
JSValue jh_typeof(JSContext* cx, JSValue v);
JSValue jh_to_numeric(JSContext* cx, JSValue v);
void* jh_instruction(u8 op);
#endif
