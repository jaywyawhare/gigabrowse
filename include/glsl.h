#ifndef GLSL_H
#define GLSL_H
#include "base.h"

typedef enum GlslBase {
    GL_BASE_VOID,
    GL_BASE_BOOL,
    GL_BASE_INT,
    GL_BASE_UINT,
    GL_BASE_FLOAT,
    GL_BASE_STRUCT,
    GL_BASE_SAMPLER
} GlslBase;

typedef enum GlslShape { GLSL_2D, GLSL_CUBE, GLSL_3D, GLSL_2D_ARRAY, GLSL_SHAPES } GlslShape;

typedef struct GlslSampler {
    u8 shape;
    u8 gives;
    bool shadow;
} GlslSampler;

typedef struct GlslCaps {
    bool webgl2, derivatives, draw_buffers, frag_depth, texture_lod, multi_draw;
} GlslCaps;

typedef struct GlslShader GlslShader;

GlslShader* glsl_compile(Str source, bool fragment, const GlslCaps* caps, Buf* log);
bool glsl_ok(const GlslShader* s);
void glsl_free(GlslShader* s);

enum {
    GLSL_ATTRIBS          = 16,
    GLSL_VARYING_VECTORS  = 15,
    GLSL_VERTEX_VECTORS   = 1024,
    GLSL_FRAGMENT_VECTORS = 1024,
    GLSL_SAMPLERS         = 16,
    GLSL_BLOCKS           = 12,
    GLSL_BLOCK_BYTES      = 65536,
    GLSL_OUTPUTS          = 8,
    GLSL_FEEDBACKS        = 4,
    GLSL_FEEDBACK_VECTORS = 16
};

typedef struct GlslUniform {
    Str name;
    u32 type;
    u8 base, rows, cols;
    bool array, row_major;
    i32 size;
    i32 at[2];
    i32 block;
    i32 offset, array_stride, matrix_stride;
} GlslUniform;

typedef struct GlslBlock {
    Str name;
    i32 size;
    i32 slot[2];
} GlslBlock;

typedef struct GlslAttrib {
    Str name;
    u32 type;
    i32 size, location;
    u8 base, rows, cols;
} GlslAttrib;

typedef struct GlslFeedback {
    Str name;
    u32 type;
    i32 size;
    i32 words;
} GlslFeedback;

typedef struct GlslBind {
    Str name;
    u32 index;
} GlslBind;

typedef struct GlslLinkIn {
    const GlslBind* attribs;
    size_t nattribs;
    const Str* feedback;
    size_t nfeedback;
    bool interleaved;
} GlslLinkIn;

typedef struct GlslProgram {
    Arena mem;
    VEC(GlslUniform) uniforms;
    VEC(GlslBlock) blocks;
    VEC(GlslAttrib) attribs;
    VEC(GlslFeedback) feedback;
    bool interleaved;
    VEC(GlslBind) outputs;
    GlslSampler samplers[2][GLSL_SAMPLERS];
    i32 nsamplers[2];
    i32 uniform_bytes[2];
    u8 out_base[GLSL_OUTPUTS];
    bool uses_vertex_id;
    bool invariant;
    bool strict;
    Buf msl;
    Buf glsl;
} GlslProgram;

GlslProgram* glsl_link(const GlslShader* vs, const GlslShader* fs, const GlslLinkIn* in, Buf* log);
void glsl_program_free(GlslProgram* p);
const Buf* glsl_chip_text(const GlslProgram* p);

enum {
    GLSL_BUFFER_UNIFORMS = 0,
    GLSL_BUFFER_FETCH    = 1,
    GLSL_BUFFER_BLOCKS   = 2,
    GLSL_BUFFER_ATTRIBS  = 14
};

typedef struct GlslFetchAttrib {
    u32 offset, stride, divisor, limit;
    u32 value[4];
} GlslFetchAttrib;

typedef struct GlslFetch {
    GlslFetchAttrib a[GLSL_ATTRIBS];
    u64 feedback[GLSL_FEEDBACKS];
    u32 first, count;
    u32 number, pad;
} GlslFetch;

typedef enum GlslFetchType {
    GLSL_FETCH_VALUE,
    GLSL_FETCH_I8,
    GLSL_FETCH_U8,
    GLSL_FETCH_I16,
    GLSL_FETCH_U16,
    GLSL_FETCH_I32,
    GLSL_FETCH_U32,
    GLSL_FETCH_F32,
    GLSL_FETCH_F16,
    GLSL_FETCH_I2101010,
    GLSL_FETCH_U2101010
} GlslFetchType;

#define GLSL_CAPTURES 1u
#define GLSL_NOTHING 2u
#define GLSL_FETCH_NORMALIZED 0x10000u
#define GLSL_FETCH_ALIGNED 0x20000u
#endif
