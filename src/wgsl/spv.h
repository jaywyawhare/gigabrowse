#ifndef WGSL_SPV_H
#define WGSL_SPV_H
#include "internal.h"

enum {
    SPV_CHAIN     = 24,
    SPV_TURNS     = 4000000,
    SPV_INSTANCES = 256,
    SPV_WORDS_MAX = WGSL_MSL_MAX / 4,
    SPV_ARGS_MAX  = 255,
    SPV_OPERANDS  = 260
};

enum {
    SC_CONSTANT  = 0,
    SC_INPUT     = 1,
    SC_UNIFORM   = 2,
    SC_OUTPUT    = 3,
    SC_WORKGROUP = 4,
    SC_PRIVATE   = 6,
    SC_FUNCTION  = 7,
    SC_PUSH      = 9,
    SC_BUFFER    = 12
};

enum {
    OP_EXT_INST_IMPORT     = 11,
    OP_EXT_INST            = 12,
    OP_MEMORY_MODEL        = 14,
    OP_ENTRY_POINT         = 15,
    OP_EXECUTION_MODE      = 16,
    OP_CAPABILITY          = 17,
    OP_TYPE_VOID           = 19,
    OP_TYPE_BOOL           = 20,
    OP_TYPE_INT            = 21,
    OP_TYPE_FLOAT          = 22,
    OP_TYPE_VECTOR         = 23,
    OP_TYPE_MATRIX         = 24,
    OP_TYPE_IMAGE          = 25,
    OP_TYPE_SAMPLER        = 26,
    OP_TYPE_SAMPLED_IMAGE  = 27,
    OP_TYPE_ARRAY          = 28,
    OP_TYPE_RUNTIME_ARRAY  = 29,
    OP_TYPE_STRUCT         = 30,
    OP_TYPE_POINTER        = 32,
    OP_TYPE_FUNCTION       = 33,
    OP_CONSTANT_TRUE       = 41,
    OP_CONSTANT_FALSE      = 42,
    OP_CONSTANT            = 43,
    OP_CONSTANT_COMPOSITE  = 44,
    OP_CONSTANT_NULL       = 46,
    OP_FUNCTION            = 54,
    OP_FUNCTION_PARAMETER  = 55,
    OP_FUNCTION_END        = 56,
    OP_FUNCTION_CALL       = 57,
    OP_VARIABLE            = 59,
    OP_LOAD                = 61,
    OP_STORE               = 62,
    OP_ACCESS_CHAIN        = 65,
    OP_ARRAY_LENGTH        = 68,
    OP_DECORATE            = 71,
    OP_MEMBER_DECORATE     = 72,
    OP_VECTOR_EXTRACT      = 77,
    OP_VECTOR_SHUFFLE      = 79,
    OP_COMPOSITE_CONSTRUCT = 80,
    OP_COMPOSITE_EXTRACT   = 81,
    OP_TRANSPOSE           = 84,
    OP_SAMPLED_IMAGE       = 86,
    OP_SAMPLE              = 87,
    OP_SAMPLE_LOD          = 88,
    OP_SAMPLE_DREF         = 89,
    OP_SAMPLE_DREF_LOD     = 90,
    OP_IMAGE_FETCH         = 95,
    OP_IMAGE_GATHER        = 96,
    OP_IMAGE_DREF_GATHER   = 97,
    OP_IMAGE_READ          = 98,
    OP_IMAGE_WRITE         = 99,
    OP_QUERY_SIZE_LOD      = 103,
    OP_QUERY_SIZE          = 104,
    OP_QUERY_LEVELS        = 106,
    OP_QUERY_SAMPLES       = 107,
    OP_F_TO_U              = 109,
    OP_F_TO_S              = 110,
    OP_S_TO_F              = 111,
    OP_U_TO_F              = 112,
    OP_QUANTIZE            = 116,
    OP_BITCAST             = 124,
    OP_S_NEGATE            = 126,
    OP_F_NEGATE            = 127,
    OP_I_ADD               = 128,
    OP_F_ADD               = 129,
    OP_I_SUB               = 130,
    OP_F_SUB               = 131,
    OP_I_MUL               = 132,
    OP_F_MUL               = 133,
    OP_U_DIV               = 134,
    OP_S_DIV               = 135,
    OP_F_DIV               = 136,
    OP_U_MOD               = 137,
    OP_S_REM               = 138,
    OP_F_REM               = 140,
    OP_VECTOR_TIMES_SCALAR = 142,
    OP_MATRIX_TIMES_SCALAR = 143,
    OP_VECTOR_TIMES_MATRIX = 144,
    OP_MATRIX_TIMES_VECTOR = 145,
    OP_MATRIX_TIMES_MATRIX = 146,
    OP_ANY                 = 154,
    OP_ALL                 = 155,
    OP_LOGICAL_EQUAL       = 164,
    OP_LOGICAL_NOT_EQUAL   = 165,
    OP_LOGICAL_OR          = 166,
    OP_LOGICAL_AND         = 167,
    OP_LOGICAL_NOT         = 168,
    OP_SELECT              = 169,
    OP_I_EQUAL             = 170,
    OP_I_NOT_EQUAL         = 171,
    OP_U_GREATER           = 172,
    OP_S_GREATER           = 173,
    OP_U_GREATER_EQUAL     = 174,
    OP_S_GREATER_EQUAL     = 175,
    OP_U_LESS              = 176,
    OP_S_LESS              = 177,
    OP_U_LESS_EQUAL        = 178,
    OP_S_LESS_EQUAL        = 179,
    OP_F_EQUAL             = 180,
    OP_F_NOT_EQUAL         = 183,
    OP_F_LESS              = 184,
    OP_F_GREATER           = 186,
    OP_F_LESS_EQUAL        = 188,
    OP_F_GREATER_EQUAL     = 190,
    OP_SHIFT_RIGHT_LOGICAL = 194,
    OP_SHIFT_RIGHT         = 195,
    OP_SHIFT_LEFT          = 196,
    OP_BIT_OR              = 197,
    OP_BIT_XOR             = 198,
    OP_BIT_AND             = 199,
    OP_NOT                 = 200,
    OP_BIT_INSERT          = 201,
    OP_BIT_S_EXTRACT       = 202,
    OP_BIT_U_EXTRACT       = 203,
    OP_BIT_REVERSE         = 204,
    OP_BIT_COUNT           = 205,
    OP_DPDX                = 207,
    OP_DPDY                = 208,
    OP_FWIDTH              = 209,
    OP_CONTROL_BARRIER     = 224,
    OP_ATOMIC_LOAD         = 227,
    OP_ATOMIC_STORE        = 228,
    OP_ATOMIC_EXCHANGE     = 229,
    OP_ATOMIC_SWAP_IF      = 230,
    OP_ATOMIC_ADD          = 234,
    OP_ATOMIC_SUB          = 235,
    OP_ATOMIC_S_MIN        = 236,
    OP_ATOMIC_U_MIN        = 237,
    OP_ATOMIC_S_MAX        = 238,
    OP_ATOMIC_U_MAX        = 239,
    OP_ATOMIC_AND          = 240,
    OP_ATOMIC_OR           = 241,
    OP_ATOMIC_XOR          = 242,
    OP_LOOP_MERGE          = 246,
    OP_SELECTION_MERGE     = 247,
    OP_LABEL               = 248,
    OP_BRANCH              = 249,
    OP_BRANCH_IF           = 250,
    OP_SWITCH              = 251,
    OP_RETURN              = 253,
    OP_RETURN_VALUE        = 254,
    OP_COPY_LOGICAL        = 400,
    OP_DEMOTE              = 5380
};

enum {
    DEC_BLOCK          = 2,
    DEC_COL_MAJOR      = 5,
    DEC_ARRAY_STRIDE   = 6,
    DEC_MATRIX_STRIDE  = 7,
    DEC_BUILTIN        = 11,
    DEC_NO_PERSPECTIVE = 13,
    DEC_FLAT           = 14,
    DEC_CENTROID       = 16,
    DEC_SAMPLE         = 17,
    DEC_INVARIANT      = 18,
    DEC_NON_WRITABLE   = 24,
    DEC_NON_READABLE   = 25,
    DEC_LOCATION       = 30,
    DEC_INDEX          = 32,
    DEC_BINDING        = 33,
    DEC_SET            = 34,
    DEC_OFFSET         = 35
};

enum {
    BUILT_POSITION       = 0,
    BUILT_POINT_SIZE     = 1,
    BUILT_CLIP_DISTANCE  = 3,
    BUILT_FRAG_COORD     = 15,
    BUILT_FRONT_FACING   = 17,
    BUILT_SAMPLE_ID      = 18,
    BUILT_SAMPLE_MASK    = 20,
    BUILT_FRAG_DEPTH     = 22,
    BUILT_NUM_WORKGROUPS = 24,
    BUILT_WORKGROUP_ID   = 26,
    BUILT_LOCAL_ID       = 27,
    BUILT_GLOBAL_ID      = 28,
    BUILT_LOCAL_INDEX    = 29,
    BUILT_VERTEX_INDEX   = 42,
    BUILT_INSTANCE_INDEX = 43
};

enum {
    CAP_SHADER             = 1,
    CAP_CLIP_DISTANCE      = 32,
    CAP_IMAGE_CUBE_ARRAY   = 34,
    CAP_SAMPLE_SHADING     = 35,
    CAP_SAMPLED_1D         = 43,
    CAP_IMAGE_1D           = 44,
    CAP_SAMPLED_CUBE_ARRAY = 45,
    CAP_STORAGE_FORMATS    = 49,
    CAP_IMAGE_QUERY        = 50,
    CAP_DEMOTE             = 5379
};

typedef VEC(u32) Words;

typedef struct SpRef {
    u32 base;
    u8 sc;
    bool laid, wrapped;
    const Type* t;
    const Type* root;
    u32 n;
    u32 idx[SPV_CHAIN];
} SpRef;

typedef struct SpLocal {
    u32 var;
    SpRef* ref;
} SpLocal;

typedef struct SpStruct {
    const Struct* s;
    bool laid, block;
    u32 id;
} SpStruct;

typedef struct SpParam {
    u8 sc;
    bool laid, wrapped, local;
    u32 base;
    const Type* root;
    u32 n;
    u32 idx[SPV_CHAIN];
} SpParam;

typedef struct SpFunction {
    const Decl* d;
    u32 id;
    SpParam* params;
} SpFunction;

typedef struct Spv {
    WgslModule* m;
    const WgslEmitIn* in;
    WgslEmitOut* out;
    Words caps, names, decor, globals, funcs, head, vars, body;
    Map seen;
    u32 ids, glsl;
    u8 stage;
    VEC(SpStruct) structs;
    VEC(SpFunction) made;
    VEC(u32) iface;
    SpLocal* locals;
    SpRef* shared;
    const Expr* twice;
    const SpRef* twice_ref;
    u32 turns, push, brk, cont, result;
    bool dead, cut;
} Spv;

#define IDS(...) (const u32[]){__VA_ARGS__}, ARRAY_LEN(((const u32[]){__VA_ARGS__}))

bool spv_whole(const Words* of);
void spv_put(Words* to, u32 op, const u32* words, size_t n);
u32 spv_new(Spv* e);
bool spv_known(const Spv* e, u32 id);
void spv_cap(Spv* e, u32 cap);
void spv_code(Spv* e, u32 op, const u32* words, size_t n);
u32 spv_value(Spv* e, u32 op, u32 type, const u32* words, size_t n);
void spv_label(Spv* e, u32 label);
void spv_branch(Spv* e, u32 label);
void spv_decorate(Spv* e, u32 id, u32 what, const u32* words, size_t n);
u32 spv_global(Spv* e, u32 op, const u32* words, size_t n);
u32 spv_ext(Spv* e, u32 fn, u32 type, const u32* words, size_t n);

u32 spv_scalar(Spv* e, TypeKind k);
u32 spv_vector(Spv* e, TypeKind k, u32 n);
u32 spv_type(Spv* e, const Type* t, bool laid);
u32 spv_struct(Spv* e, const Type* t, bool laid, bool block);
u32 spv_array(Spv* e, u32 of, u32 count, u32 stride);
u32 spv_pointer(Spv* e, u32 sc, u32 type);
u32 spv_uint(Spv* e, u32 x);
u32 spv_int(Spv* e, i32 x);
u32 spv_float(Spv* e, f32 x);
u32 spv_bool(Spv* e, bool x);
u32 spv_zero(Spv* e, u32 type);
u32 spv_splat(Spv* e, u32 type, u32 value, u32 n);
u32 spv_constant(Spv* e, const Type* t, const Num* v);
u32 spv_variable(Spv* e, u32 type);

u32 spv_expr(Spv* e, const Expr* x);
void spv_ref(Spv* e, const Expr* x, SpRef* to);
void spv_pointee(Spv* e, const Expr* x, SpRef* to);
u32 spv_address(Spv* e, const SpRef* r);
u32 spv_load(Spv* e, const SpRef* r);
void spv_store(Spv* e, const SpRef* r, u32 value);
void spv_step_into(Spv* e, SpRef* r, u32 index, const Type* t);
u32 spv_clamped(Spv* e, const Expr* i, u32 count);
u32 spv_convert(Spv* e, const Type* to, const Type* from, u32 value);
u32 spv_binary_of(Spv* e, u32 op, const Type* t, const Type* a, const Type* b, u32 x, u32 y);

u32 spv_call(Spv* e, const Expr* x);
u32 spv_texture(Spv* e, const Expr* x);
u32 spv_image_type(Spv* e, const Type* t);
u32 spv_handle(Spv* e, const Expr* x);
u32 spv_length(Spv* e, const Expr* x);

u32 spv_function(Spv* e, const Decl* d, SpParam* params);
void spv_write_function(Spv* e, const SpFunction* f);
void spv_block(Spv* e, const Stmt* s);
#endif
