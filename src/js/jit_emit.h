#ifndef JIT_EMIT_H
#define JIT_EMIT_H
#include "jit_flow.h"
#ifdef JIT_X86
#include "jit_asm_x86.h"
#else
#include "jit_asm.h"
#endif

enum { X_REGS = 19, X_FRAME, X_RT, X_TAG, X_ICS };

enum { NOREG = 0xFF, JIT_CACHE = 28 };

enum { JIT_CALL_AREA = 160, JIT_STACK = JIT_CALL_AREA + sizeof(JSCall) };

#define GPRS 0x1F00FF00u
#define GPRS_KEPT 0x1F000000u
#ifdef JIT_X86
#define FPRS 0x00003F00u
#define FPRS_KEPT 0u
#define GATE_ROOM 16u
#else
#define FPRS 0xFFFFFF00u
#define FPRS_KEPT 0x0000FF00u
#define GATE_ROOM 0u
#endif

bool asm_resolve(Asm* a);
u32 asm_offset(const Asm* a, Label l);
u32 asm_size(const Asm* a);
void asm_align(Asm* a);
void asm_data64(Asm* a, u64 v);
u32 asm_gates(Asm* a);

typedef struct Held {
    JSValue k;
    u8 reg, g, f;
    bool raw, known, dirty;
    bool wide;
} Held;

typedef struct Holding {
    u32 n;
    Held v[JIT_CACHE];
} Holding;

typedef struct Jit Jit;
typedef struct Stub Stub;

typedef enum { ARG_NONE, ARG_WORD, ARG_VALUE, ARG_PLACE } ArgKind;

typedef struct Arg {
    ArgKind kind;
    u64 v;
} Arg;

#define WORD(x) ((Arg){ARG_WORD, (u64)(uintptr_t)(x)})
#define VALUE(r) ((Arg){ARG_VALUE, (r)})
#define PLACE(r) ((Arg){ARG_PLACE, (r)})

typedef enum { RES_VALUE, RES_CALM, RES_NEGATIVE, RES_ZERO, RES_PLAIN } ResKind;

typedef struct Call {
    void* fn;
    Arg args[6];
    ResKind res;
} Call;

struct Stub {
    void (*emit)(Jit* j, const Stub* s);
    Label at, back;
    u32 pc;
    const u64* live;
    Holding before, after;
    Call call;
    u32 a, b;
    u32 probe;
    bool counts;
};

typedef struct ShapeAt {
    Label at;
    const void* cell;
} ShapeAt;

typedef struct NumberAt {
    Label at;
    u64 v;
} NumberAt;

typedef struct BlockCode {
    Label label;
    bool set;
    Holding hold;
} BlockCode;

typedef struct Literal {
    u32 reg, next, count;
    bool list;
} Literal;

struct Jit {
    JitFlow f;
    FnCode* c;
    Asm a;
    Holding h;
    Types t[JIT_MAX_REGS + 1];
    JitIns i;
    const JitBlock* block;
    bool made_int;
    Literal lit;
    u32 positive;
    const u64 *live_in, *live_out;
    u32 pinned_g, pinned_f;
    Label bail;
    bool bail_ok;
    BlockCode* blocks;
    VEC(Stub) stubs;
    VEC(ShapeAt) shapes;
    VEC(NumberAt) numbers;
    VEC(JitEntry) entries;
    Label tail_bail, tail_exit, tail_throw, tail_return, tail_lookup, tail_place;
};

void store_only(Jit* j, const Holding* h, u32 first, u32 n);
Held* held(Jit* j, u32 r);
u32 new_g(Jit* j);
u32 new_f(Jit* j);
u32 use_any(Jit* j, u32 r);
u32 use_box(Jit* j, u32 r);
u32 use_int(Jit* j, u32 r);
u32 use_f64(Jit* j, u32 r);
u32 use_i32(Jit* j, u32 r, u32 tmp);
void use_ptr(Jit* j, u32 g, u32 r);
void def_box(Jit* j, u32 r, u32 g);
void def_int(Jit* j, u32 r, u32 g);
void def_wide(Jit* j, u32 r, u32 g);
void def_f64(Jit* j, u32 r, u32 f);
void def_const(Jit* j, u32 r, JSValue v);
void def_copy(Jit* j, u32 r, u32 from);
void forget(Jit* j, u32 r);
void forget_all(Jit* j);
void forget_dead(Jit* j);
void forget_scratch(Jit* j);
void write_back(Jit* j, const u64* live);
void box_f64(Asm* a, u32 g, u32 f);
void stub_bail(Jit* j, const Stub* s);
Label bail(Jit* j);

void emit_store_all(Jit* j, const Holding* h, const u64* live);
void hold_at(Jit* j, u32 block);
void emit_edge(Jit* j, const Holding* from, u32 block);
Label edge(Jit* j, u32 pc);
Label give_up(Jit* j, bool counts);
void emit_inline_guard(Jit* j);
void emit_jump_to(Jit* j, u32 block);
void emit_entries(Jit* j);
void load_held(Jit* j, const Held* v, Types t);

Stub* new_stub(Jit* j, void (*emit)(Jit*, const Stub*));
u32 slow_call(Jit* j, Call call, u32 dst);
Label slow_label(Jit* j, u32 stub);
void probe_lookup(Jit* j, u32 stub, u32 o, u32 v);
void count_misses(Jit* j, u32 stub);
void emit_count_miss(Jit* j, const Stub* s);
void check_class(Jit* j, u32 g, bool known, ObjClass cls, Label out);
void rejoin(Jit* j, u32 stub);
u32 next_call(Jit* j, u32 dst, u32 next);
void call_helper(Jit* j, Call call);
void save_pc(Jit* j, u32 pc);
void load_number(Jit* j, u32 g, u64 v);
void emit_js_call(Jit* j);
void emit_js_new(Jit* j);
void emit_js_spread(Jit* j, bool construct);
void emit_return(Jit* j);
bool emit_intrinsic(Jit* j);
Label shape_at(Jit* j, const void* cell);

void emit_run_fields(Jit* j);
void emit_fits(Asm* a, u32 o, Label out);

bool emit_new_cell(Jit* j);
void emit_array_push(Jit* j);
void emit_push(Jit* j);
void emit_copy_env(Jit* j);
bool emit_literal_field(Jit* j);
void emit_ctor_this(Jit* j, u32 f, u32 code, u32 d, Label out);

void emit_pin(Jit* j);
void emit_hoist(Jit* j);
void emit_hoisted(Jit* j);
void emit_round(Jit* j);
void emit_typed_length(Asm* a, const IC* ic, u32 o, u32 n, Label none);
void emit_pinned(Jit* j);
void emit_entry_pins(Jit* j, u32 pc, const u64* live);

void emit_character(Jit* j, u32 self, u32 index, JitIntrinsic id);
void emit_to_piece(Jit* j);
i32 known_character(Jit* j, u32 r);
void compare_character(Jit* j, u32 r, u32 c, Cond holds, bool equality, Label slow);
void emit_pinned_character(Jit* j, JitIntrinsic id, u32 index, u32 at_reg);
void pin_flatten(Asm* a, u32 o, Label rope);
void pin_characters(Asm* a, JSContext* cx, const JitPin* pin, u32 o, u32 at, u32 n, Label none);

void stub_leave(Jit* j, const Stub* s);
void emit_leave(Jit* j);
void emit_ins(Jit* j);

void emit_property_get(Jit* j);
void emit_property_put(Jit* j);
void emit_element_get(Jit* j);
void emit_element_put(Jit* j);
void emit_private(Jit* j);
void emit_length(Jit* j);
void emit_typed_load(Jit* j, u32 type, u32 base, u32 k);
u32 use_typed_value(Jit* j, u32 type, u32 r);
void emit_typed_store(Jit* j, u32 type, u32 base, u32 k, u32 v);
void emit_global(Jit* j);
void emit_captured(Jit* j);

#define MEM(r) ((r) * 8)
#define OFF(T, f) ((u32)offsetof(T, f))
#endif
