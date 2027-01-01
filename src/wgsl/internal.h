#ifndef WGSL_INTERNAL_H
#define WGSL_INTERNAL_H
#include "wgsl.h"
#include <setjmp.h>

typedef enum TokKind { TOK_END, TOK_NAME, TOK_NUMBER, TOK_OP, TOK_OPEN, TOK_CLOSE } TokKind;

#define OP2(a, b) ((u32)(a) | (u32)(b) << 8)
#define OP3(a, b, c) (OP2(a, b) | (u32)(c) << 16)

typedef struct Tok {
    u8 kind;
    bool is_float, is_hex;
    char suffix;
    u32 op;
    u32 at, n;

    union {
        i64 i;
        f64 f;
    };
} Tok;

typedef enum TypeKind {
    TY_VOID,
    TY_BOOL,
    TY_AINT,
    TY_AFLOAT,
    TY_I32,
    TY_U32,
    TY_F32,
    TY_F16,
    TY_VEC,
    TY_MAT,
    TY_ARRAY,
    TY_STRUCT,
    TY_ATOMIC,
    TY_PTR,
    TY_REF,
    TY_SAMPLER,
    TY_TEXTURE,
    TY_STORAGE_TEXTURE,
    TY_EXTERNAL
} TypeKind;

typedef enum Space {
    SP_NONE,
    SP_FUNCTION,
    SP_PRIVATE,
    SP_WORKGROUP,
    SP_UNIFORM,
    SP_STORAGE,
    SP_HANDLE
} Space;

typedef struct Expr Expr;
typedef struct Decl Decl;
typedef struct Stmt Stmt;
typedef struct Type Type;

typedef struct Member {
    Str name;
    const Type* t;
    Expr* type;
    struct Attrs* attrs;
    u32 offset, size, align;
    u32 tok;
} Member;

typedef struct Struct {
    u32 id;
    Str name;
    Member* m;
    u32 n;
} Struct;

struct Type {
    u8 kind;
    u8 n, rows;
    u8 space, access;
    u8 dim, texel;
    bool depth, multisampled, compare;
    bool constructible, shareable;
    bool has_atomic, has_bool, endless, sized_late;
    u8 nesting;
    const Type* of;
    u32 count;
    Expr* late;
    Struct* s;
    u64 size, align;
};

typedef struct Texel {
    const char* name;
    u8 base;
    bool both;
} Texel;

extern const Texel wgsl_texels[];
extern const size_t wgsl_ntexels;

typedef union Num {
    f64 f;
    i64 i;
} Num;

typedef enum ExprKind {
    EX_NUMBER,
    EX_BOOL,
    EX_NAME,
    EX_CALL,
    EX_BINARY,
    EX_NEG,
    EX_NOT,
    EX_BITNOT,
    EX_DEREF,
    EX_ADDRESS,
    EX_INDEX,
    EX_MEMBER
} ExprKind;

typedef enum CallKind { CALL_NONE, CALL_FN, CALL_BUILTIN, CALL_MAKE } CallKind;

struct Expr {
    u8 kind, call;
    bool checked;
    bool late;
    u16 height;
    u32 tok;
    u32 op;
    const Type* t;
    Num* v;
    Expr *a, *b;
    Expr** args;
    Expr** targs;
    u32 nargs, ntargs;
    bool templated;
    Str name;
    Decl* d;
    const struct Builtin* fn;
    const Type* make;
    u8 swizzle[4], nswizzle;
    u32 member;
};

typedef struct Attrs {
    Expr *align, *size, *location, *binding, *group, *id, *blend_src;
    Expr* workgroup[3];
    Str builtin, interpolation, sampling;
    i8 stage;
    bool must_use, invariant, compute;
    u32 tok;
} Attrs;

typedef enum DeclKind {
    D_STRUCT,
    D_ALIAS,
    D_CONST,
    D_OVERRIDE,
    D_VAR,
    D_FN,
    D_LET,
    D_LOCAL,
    D_PARAM,
    D_ASSERT
} DeclKind;

typedef VEC(Decl*) Decls;

struct Decl {
    u8 kind, state;
    u8 space, access;
    bool writable_seen;
    bool skipped;
    Str name;
    u32 tok, id;
    Expr *type, *init;
    Attrs* attrs;
    const Type* t;
    Num* v;
    u32 group, binding;
    i32 number;
    i32 given_id;
    Struct* s;
    Expr* space_arg;
    Expr* access_arg;
    Decl** params;
    u32 nparams;
    Expr* gives_type;
    const Type* gives;
    Attrs* gives_attrs;
    Stmt* body;
    Decls uses, calls;
    VEC(WgslPair) pairs_seen;
    u32 only;
};

typedef enum StmtKind {
    ST_BLOCK,
    ST_DECL,
    ST_ASSIGN,
    ST_CALL,
    ST_IF,
    ST_SWITCH,
    ST_CASE,
    ST_LOOP,
    ST_WHILE,
    ST_FOR,
    ST_BREAK,
    ST_BREAK_IF,
    ST_CONTINUE,
    ST_RETURN,
    ST_DISCARD,
    ST_STEP,
    ST_ASSERT
} StmtKind;

struct Stmt {
    u8 kind;
    bool is_default, counted;
    u32 tok, op;
    Expr *a, *b;
    Decl* d;
    Stmt *body, *other, *init, *step;
    Expr** sel;
    u32 nsel;
    Stmt* next;
};

typedef struct Io {
    const Type* t;
    const Attrs* a;
    i32 param;
    i32 member;
    const struct IoName* builtin;
    u32 location;
} Io;

typedef struct IoName {
    const char* name;
    u8 stage;
    bool out;
    u8 kind, n;
    const char *type, *attribute;
} IoName;

typedef VEC(Io) Ios;

struct WgslModule {
    Arena mem;
    Str src;
    WgslCaps caps;
    VEC(Tok) toks;
    WgslMessage error;
    bool failed;
    jmp_buf out;
    u32 at;
    int depth;
    Decls decls;
    Map names;
    u32 ids;
    VEC(const Type*) types;
    bool f16, dual_source, clip_distances;
    Decls scope;
    size_t scope_base;
    size_t scope_floor;
    Decl* fn;
    int loops, switches, continuing;
    u64 work;
    VEC(WgslOverride) overrides;
    Decls override_decls;
    VEC(WgslEntry) entries;
    Decls entry_decls;
    Decls fns, vars, bound;
    Ios ios;
    const Num* const* late_values;
};

enum { DEPTH_MAX = 200, LEAVES_MAX = 1 << 16, WORK_MAX = 1 << 24 };

_Noreturn void wgsl_fail(WgslModule* m, u32 tok, const char* fmt, ...) PRINTF_LIKE(3, 4);
void wgsl_lex(WgslModule* m);
void wgsl_parse_all(WgslModule* m);
const Type* ty_of(WgslModule* m, TypeKind k);
const Type* ty_vec(WgslModule* m, const Type* of, int n);
const Type* ty_mat(WgslModule* m, const Type* of, int cols, int rows);
const Type* ty_shape(WgslModule* m, const Type* like, const Type* of);
const Type* ty_array(WgslModule* m, const Type* of, u32 count, Expr* late, u32 tok);
const Type* ty_atomic(WgslModule* m, const Type* of);
const Type* ty_pointer(WgslModule* m, bool ref, const Type* of, Space space, WgslAccess access);
const Type* ty_struct(WgslModule* m, Struct* s, u32 tok);
const Type* ty_struct_of(WgslModule* m, const char* name, const Type* a, const char* an,
                         const Type* b, const char* bn);
const Type* ty_texture(WgslModule* m, const Type* like);
void ty_name(const Type* t, Buf* b);
u64 ty_leaves(const Type* t);
bool ty_is_scalar(const Type* t);
bool ty_is_number(const Type* t);
bool ty_is_float(const Type* t);
bool ty_is_int(const Type* t);
bool ty_is_abstract(const Type* t);
const Type* ty_scalar(const Type* t);
const Type* ty_concrete(WgslModule* m, const Type* t);
const Type* ty_common(const Type* a, const Type* b);
bool ty_becomes(const Type* from, const Type* to);
Num* val_new(WgslModule* m, const Type* t);
Num* val_convert(WgslModule* m, const Num* v, const Type* from, const Type* to, u32 tok,
                 bool explicit);
Num* val_binary(WgslModule* m, const Expr* e);
Num* val_unary(WgslModule* m, const Expr* e);
Num* val_part(WgslModule* m, const Type* t, const Num* v, u64 i);
f64 val_round(const Type* t, f64 x);
Num val_check(WgslModule* m, const Type* t, Num x, u32 tok);
Num* val_call(WgslModule* m, const Expr* e);
Num* val_bits(WgslModule* m, const Expr* e);
void ex_check(WgslModule* m, Expr* e);
const Type* ex_value(WgslModule* m, Expr* e);
void ex_to(WgslModule* m, Expr* e, const Type* t);
void ex_settle(WgslModule* m, Expr* e);
const Type* ex_type(WgslModule* m, Expr* e);
i64 ex_count(WgslModule* m, Expr* e, const char* what);
Decl* ex_find(WgslModule* m, Str name);
Num* ex_late(WgslModule* m, Expr* e);
Decl* ex_root(const Expr* e);
const Type* ty_loaded(const Type* t);
WgslAccess ex_access(WgslModule* m, const Expr* e);
Space ex_space(WgslModule* m, const Expr* e);

typedef struct Builtin {
    const char* name;
    const char* sig;
    u8 op;
    const char* msl;
} Builtin;

const Builtin* bi_find(Str name);
void bi_check(WgslModule* m, Expr* e);

typedef enum FnOp {
    FN_PLAIN,
    FN_ALL,
    FN_ANY,
    FN_SELECT,
    FN_BITCAST,
    FN_LENGTH_ARRAY,
    FN_FREXP,
    FN_MODF,
    FN_ATOMIC_LOAD,
    FN_ATOMIC_STORE,
    FN_ATOMIC_RMW,
    FN_ATOMIC_SWAP_IF,
    FN_BARRIER,
    FN_UNIFORM_LOAD,
    FN_DERIVATIVE,
    FN_TEX_DIMENSIONS,
    FN_TEX_LAYERS,
    FN_TEX_LEVELS,
    FN_TEX_SAMPLES,
    FN_TEX_LOAD,
    FN_TEX_STORE,
    FN_TEX_SAMPLE,
    FN_TEX_BIAS,
    FN_TEX_LEVEL,
    FN_TEX_GRAD,
    FN_TEX_COMPARE,
    FN_TEX_COMPARE_LEVEL,
    FN_TEX_EDGE,
    FN_TEX_GATHER,
    FN_TEX_GATHER_COMPARE
} FnOp;

bool tx_check(WgslModule* m, Expr* e);
int tx_coords(const Type* t);
bool tx_layers(const Type* t);
void wgsl_check_all(WgslModule* m);
void ck_resolve(WgslModule* m, Decl* d);
void ck_use(WgslModule* m, Decl* d);
bool ck_steady(const Expr* e);
void wgsl_reflect(WgslModule* m);
void rf_closure(Decl* entry, Decls* fns, Decls* vars);
void rf_ios(WgslModule* m, const Decl* entry, Ios* out);

typedef void WgslWrite(WgslModule* m, const WgslEntry* entry, void* ud);

bool wgsl_run(const WgslModule* from, const WgslEntry* entry, const WgslEmitIn* in,
              WgslEmitOut* out, WgslWrite* write, void* ud, Buf* log);
u32 wgsl_count(WgslModule* m, const Type* t);

#define SAME(s, lit) str_eq((s), S(lit))
#endif
