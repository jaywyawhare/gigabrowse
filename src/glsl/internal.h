#ifndef GLSL_INTERNAL_H
#define GLSL_INTERNAL_H
#include "glsl.h"
#include <setjmp.h>

enum {
    SOURCE_MAX    = 4 << 20,
    TOKENS_MAX    = 1 << 20,
    DEPTH_MAX     = 200,
    ARRAY_MAX     = 65536,
    GLSL_TEXT_MAX = 8 << 20,
    STATIC_TURNS  = 4096
};

typedef enum TokKind { TK_END, TK_WORD, TK_INT, TK_UINT, TK_FLOAT, TK_PUNCT, TK_BAD } TokKind;

typedef struct Tok {
    Str s;
    i32 line;
    u8 kind;
    bool first;
    bool plain;
    bool gap;
} Tok;

typedef VEC(Tok) Toks;

typedef struct GStruct GStruct;

typedef enum Precision { PREC_NONE, PREC_LOW, PREC_MEDIUM, PREC_HIGH } Precision;

typedef struct GType {
    u8 base, rows, cols;
    u8 precision;
    GlslSampler smp;
    i32 len;
    GStruct* st;
} GType;

typedef struct GField {
    Str name;
    GType t;
    bool row_major;
} GField;

struct GStruct {
    Str name;
    int id, n;
    GField* f;
    bool has_sampler;
    bool block;
};

typedef enum Storage {
    IN_LOCAL,
    IN_GLOBAL,
    IN_CONST,
    IN_PARAM,
    IN_ATTRIB,
    IN_VARYING,
    IN_OUTPUT,
    IN_UNIFORM,
    IN_BUILTIN
} Storage;

enum { PASS_IN, PASS_OUT, PASS_INOUT };

typedef struct Expr Expr;
typedef struct GBlock GBlock;

typedef union Cell {
    f32 f;
    i32 i;
    u32 u;
} Cell;

typedef struct GVar {
    Str name;
    int id;
    GType t;
    u8 storage, pass;
    bool readonly, flat, centroid, invariant, used, written, in_context;
    i32 location;
    Expr* init;
    Cell* value;
    GBlock* block;
    int field;
    const char* msl;
} GVar;

struct GBlock {
    Str name, instance;
    GStruct* st;
    bool used, row_major;
    i32 len;
};

typedef struct GStmt GStmt;

typedef struct GFunc {
    Str name;
    int id;
    GType ret;
    GVar** params;
    int nparams;
    GStmt* body;
    bool defined, proto;
    VEC(struct GFunc*) calls;
    u8 mark;
} GFunc;

typedef struct Builtin {
    const char *name, *sig;
    u8 versions;
    u8 needs;
    const char* msl;
} Builtin;

enum { NEED_NOTHING, NEED_FRAGMENT, NEED_DERIVATIVES, NEED_LOD, NEED_VERTEX };

typedef enum ExprKind {
    EX_LIT,
    EX_VAR,
    EX_UNARY,
    EX_BINARY,
    EX_ASSIGN,
    EX_COND,
    EX_COMMA,
    EX_CALL,
    EX_BUILTIN,
    EX_CTOR,
    EX_FIELD,
    EX_SWIZZLE,
    EX_INDEX,
    EX_LENGTH
} ExprKind;

typedef enum Op {
    OP_NONE,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_MOD,
    OP_SHL,
    OP_SHR,
    OP_AND,
    OP_OR,
    OP_XOR,
    OP_LT,
    OP_GT,
    OP_LE,
    OP_GE,
    OP_EQ,
    OP_NE,
    OP_LAND,
    OP_LOR,
    OP_LXOR,
    OP_NEG,
    OP_POS,
    OP_NOT,
    OP_BITNOT,
    OP_PREINC,
    OP_PREDEC,
    OP_POSTINC,
    OP_POSTDEC
} Op;

struct Expr {
    u8 kind, op;
    bool lvalue, constant;
    u8 swizzle[4];
    int field, nargs;
    i32 line;
    GType t;
    Expr *a, *b, *c;
    Expr** args;
    GVar* var;
    GFunc* fn;
    const Builtin* builtin;
    Cell* value;
};

typedef enum StmtKind {
    SM_EXPR,
    SM_DECL,
    SM_BLOCK,
    SM_IF,
    SM_FOR,
    SM_WHILE,
    SM_DO,
    SM_SWITCH,
    SM_CASE,
    SM_DEFAULT,
    SM_BREAK,
    SM_CONTINUE,
    SM_RETURN,
    SM_DISCARD
} StmtKind;

struct GStmt {
    u8 kind;
    bool counted;
    Expr *e, *step;
    GVar** vars;
    int nvars;
    GStmt *init, *body, *other, *next;
};

struct GlslShader {
    Arena mem;
    GlslCaps caps;
    Str source;
    bool fragment, ok, es3, strict;
    bool all_invariant;
    bool draw_id;
    bool broadcast;
    int next_id;
    VEC(GVar*) globals;
    VEC(GFunc*) funcs;
    VEC(GBlock*) blocks;
    VEC(GStruct*) structs;
    GVar* builtin_vars;
    int nbuiltin_vars;
};

typedef struct Precisions {
    u8 real, whole;
    u8 sampler[24];
} Precisions;

typedef struct Scope Scope;

typedef struct Compiler {
    GlslShader* s;
    Arena* mem;
    Buf* log;
    jmp_buf out;
    Toks toks;
    size_t at;
    Map macros;
    int depth;
    Scope* scope;
    GFunc* fn;
    int loops, switches, nesting;
    int labels;
    u32 on_extensions;
    Precisions precision;
} Compiler;

enum {
    EXT_DERIVATIVES  = 1,
    EXT_DRAW_BUFFERS = 2,
    EXT_FRAG_DEPTH   = 4,
    EXT_LOD          = 8,
    EXT_MULTI_DRAW   = 16
};

_Noreturn void glsl_fail(Compiler* c, i32 line, Str near, const char* fmt, ...) PRINTF_LIKE(4, 5);
void glsl_warn(Compiler* c, i32 line, Str near, const char* text);
void glsl_preprocess(Compiler* c, Str source);
void glsl_parse(Compiler* c);
Expr* glsl_expression(Compiler* c);
Expr* glsl_assignment(Compiler* c);
Expr* glsl_conditional(Compiler* c);

const Tok* tok(const Compiler* c);
bool tok_is(const Compiler* c, const char* s);
bool tok_take(Compiler* c, const char* s);
void tok_need(Compiler* c, const char* s);
Str tok_new_name(Compiler* c);
bool tok_type(const Compiler* c);
GVar* scope_var(const Compiler* c, Str name);
GStruct* scope_struct(const Compiler* c, Str name);
GFunc* scope_overload(Compiler* c, Str name, Expr** args, int n, bool* any);
bool scope_hides_functions(const Compiler* c, Str name);
bool type_name(const Compiler* c, Str s, GType* out);
i32 glsl_array_length(Compiler* c);

#define TYPE(b, r, k) ((GType){.base = (b), .rows = (r), .cols = (k)})
bool type_eq(GType a, GType b);
bool type_scalar(GType t);
bool type_plain(GType t);
bool type_has_sampler(GType t);
bool type_has_array(GType t);
int type_cells(GType t);
GType type_element(GType t);
u32 type_enum(GType t);
Str type_str(Compiler* c, GType t);
Expr* expr_new(Compiler* c, ExprKind kind, GType t, i32 line);
Expr* check_binary(Compiler* c, Op op, Expr* a, Expr* b, i32 line);
Expr* check_unary(Compiler* c, Op op, Expr* a, i32 line);
Expr* check_assign(Compiler* c, Op op, Expr* a, Expr* b, i32 line);
Expr* check_cond(Compiler* c, Expr* q, Expr* a, Expr* b, i32 line);
Expr* check_ctor(Compiler* c, GType t, Expr** args, int n, i32 line);
Expr* check_index(Compiler* c, Expr* a, Expr* i, i32 line);
Expr* check_member(Compiler* c, Expr* a, Str name, i32 line);
Expr* check_builtin(Compiler* c, Str name, Expr** args, int n, i32 line);
void check_writable(Compiler* c, Expr* e, i32 line);
extern const Builtin glsl_builtins[];
extern const int glsl_nbuiltins;
bool builtin_exists(const Compiler* c, Str name);
void builtin_vars(Compiler* c);
void glsl_write_prelude(Buf* out, Str text);
void glsl_fold(Compiler* c, Expr* e);

typedef struct Layout {
    i32 offset, size, array_stride, matrix_stride;
} Layout;

typedef struct Emit {
    const GlslShader* s;
    GlslProgram* p;
    Buf* out;
    Buf helpers;
    Map made;
    int nhelpers, stage;
    char prefix;
    VEC(i32) uniform_at;
    VEC(i32) sampler_at;
    GFunc* fn;
    bool in_main;
    bool cut;
} Emit;

void emit_stage(Emit* e);
void emit_type(Emit* e, Buf* b, GType t);
void emit_name(Emit* e, Buf* b, const GVar* v);
Layout layout_of(GType t, bool row_major, i32 at);
#endif
