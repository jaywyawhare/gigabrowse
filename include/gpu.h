#ifndef GPU_H
#define GPU_H
#include "glsl.h"
#include "sandbox.h"
#include "wgsl.h"

typedef struct Gpu Gpu;

typedef struct GpuKind {
    const char *vendor, *architecture;
    bool etc2, f16, bgra_storage;
    u64 most_storage;
} GpuKind;

const GpuKind* gpu_kind(void);
bool gpu_shade(const WgslModule* m, const WgslEntry* e, const WgslEmitIn* in, Buf* code,
               WgslEmitOut* out, Buf* log);

Gpu* gpu_open(void);
Gpu* gpu_open_webgpu(void);
void gpu_open_by(Gpu* (*open)(bool webgpu));
Gpu* gpu_join(IpcHandle h);
bool gpu_relay(IpcHandle* out, bool webgpu);
void gpu_allow_webgpu(bool on);
void gpu_end(Gpu* g);
void gpu_close(Gpu* g);
void gpu_patient(Gpu* g);
bool gpu_lost(const Gpu* g);
bool gpu_slow(const Gpu* g);
bool gpu_smooth(const Gpu* g);

enum {
    GPU_NO_FLOAT_TARGETS = 1,
    GPU_NO_HALF_TARGETS  = 2,
    GPU_NO_FLOAT_BLEND   = 4,
    GPU_NO_FLOAT_LINEAR  = 8,
    GPU_NO_ANISOTROPY    = 16,
    GPU_NO_S3TC          = 32,
    GPU_NO_S3TC_SRGB     = 64,
    GPU_NO_RGTC          = 128,
    GPU_NO_BPTC          = 256,
    GPU_NO_ALL           = 511
};

u32 gpu_lacks(const Gpu* g);
u32 gpu_new_id(Gpu* g);
void gpu_drop_id(Gpu* g, u32 id);
void gpu_put(Gpu* g, u32 op, void* fixed, size_t n, const void* data, size_t ndata);
void gpu_append(Buf* to, u32 op, void* fixed, size_t n, const void* data, size_t ndata);
void gpu_flush(Gpu* g);
const u8* gpu_wait(Gpu* g, size_t room);
void gpu_ask(Gpu* g, size_t room);
bool gpu_ready(Gpu* g, int ms);
const u8* gpu_answer(const Gpu* g);
u64 gpu_footprint(const Gpu* g);

extern const IpcProtocol gpu_protocol;
void gpu_before(void);
void gpu_run(IpcChannel* c);
void webgpu_before(void);
void webgpu_run(IpcChannel* c);

typedef enum GpuOp {
    GPU_BUFFER_NEW,
    GPU_BUFFER_PUT,
    GPU_BUFFER_COPY,
    GPU_BUFFER_READ,
    GPU_FREE,
    GPU_TEXTURE_NEW,
    GPU_TEXTURE_PUT,
    GPU_TEXTURE_READ,
    GPU_TEXTURE_COPY,
    GPU_TEXTURE_DRAW,
    GPU_MIPMAPS,
    GPU_RESOLVE,
    GPU_PROGRAM_NEW,
    GPU_TARGET,
    GPU_RASTER,
    GPU_TEXTURES,
    GPU_UNIFORMS,
    GPU_BLOCKS,
    GPU_ARRAYS,
    GPU_CLEAR,
    GPU_DRAW,
    GPU_QUERY,
    GPU_QUERY_READ,
    GPU_WORK,
    GPU_VIEW_NEW,
    GPU_SAMPLER_NEW,
    GPU_PIPELINE_NEW,
    GPU_STATUS,
    GPU_PASS,
    GPU_COMPUTE,
    GPU_END,
    GPU_STATE,
    GPU_USE,
    GPU_BIND,
    GPU_SHAPES,
    GPU_DISPATCH,
    GPU_PICTURE,
    GPU_FILL,
    GPU_LIMIT,
    GPU_OPS
} GpuOp;

typedef struct GpuHead {
    u32 op, bytes;
    u32 fixed, ndata;
} GpuHead;

typedef struct GpuBuffer {
    GpuHead h;
    u32 id, from;
    u64 at, from_at, size;
    u64 room;
} GpuBuffer;

typedef struct GpuFree {
    GpuHead h;
    u32 id;
    u32 levels;
} GpuFree;

enum { GPU_TARGETS = 8, GPU_LEVELS = 15 };

typedef struct GpuTexture {
    GpuHead h;
    u32 id;
    u32 format;
    u8 shape;
    u8 samples, levels, target;
    u8 swizzle[4];
    u32 w, h_, d;
    bool keep;
    bool zero;
    bool renderable;
    bool far;
    bool line;
    bool writable;
    bool viewed;
    u8 pad[1];
} GpuTexture;

typedef struct GpuRegion {
    GpuHead h;
    u32 id, level, x, y, z, w, h_, d;
    u32 row_bytes, image_bytes;
    u8 part;
    u8 pad[7];
    u64 room;
} GpuRegion;

typedef struct GpuCopy {
    GpuHead h;
    u32 from, from_level, from_z, to, to_level, to_z;
    i32 sx, sy, x, y;
    u32 w, h_;
    f32 rect[8];
    u32 clip[4];
    bool smooth;
    u8 base;
    u8 mask;
    u8 look;
    u32 pad;
} GpuCopy;

typedef struct GpuProgram {
    GpuHead h;
    u32 id;
    bool invariant, strict;
    u8 pad[2];
} GpuProgram;

typedef struct GpuAttachment {
    u32 id, level, z, pad;
} GpuAttachment;

typedef struct GpuTarget {
    GpuHead h;
    GpuAttachment color[GPU_TARGETS], depth, stencil;
    u32 w, h_, samples, pad;
} GpuTarget;

typedef struct GpuFace {
    u8 func, fail, zfail, pass;
    u32 read, write;
} GpuFace;

typedef struct GpuRaster {
    GpuHead h;
    f64 viewport[4];
    f64 near_z, far_z;
    u32 scissor[4];
    f32 blend_color[4];
    f32 bias, slope;
    u32 ref_front, ref_back;
    GpuFace face[2];
    u8 blend, blend_rgb, blend_alpha;
    u8 src_rgb, dst_rgb, src_alpha, dst_alpha;
    u8 write[GPU_TARGETS];
    u8 depth_test, depth_write, depth_func, stencil_test;
    u8 cull;
    u8 clockwise;
    u8 discard, coverage;
    u8 pad[1];
} GpuRaster;

typedef struct GpuSampler {
    u32 texture;
    u8 min, mag, mip;
    u8 wrap[3];
    u8 compare;
    u8 base, top;
    u8 anisotropy;
    u8 stencil;
    u8 pad;
    f32 lod_min, lod_max;
} GpuSampler;

typedef struct GpuTextures {
    GpuHead h;
    GpuSampler s[2][GLSL_SAMPLERS];
} GpuTextures;

typedef struct GpuUniforms {
    GpuHead h;
    u32 stage, pad;
} GpuUniforms;

typedef struct GpuBlocks {
    GpuHead h;

    struct {
        u32 buffer, pad;
        u64 at;
    } b[2][GLSL_BLOCKS];
} GpuBlocks;

typedef struct GpuArrays {
    GpuHead h;
    u32 format[GLSL_ATTRIBS];
    u32 buffer[GLSL_ATTRIBS];
    GlslFetchAttrib a[GLSL_ATTRIBS];
} GpuArrays;

typedef struct GpuClear {
    GpuHead h;
    u32 color[GPU_TARGETS][4];
    u8 base[GPU_TARGETS];
    u8 write[GPU_TARGETS];
    bool depth, stencil;
    u8 pad[2];
    f32 to_depth;
    u32 to_stencil, stencil_mask;
    u32 scissor[4];
} GpuClear;

typedef struct GpuLimit {
    GpuHead h;
    u32 draw, submit, ms, pad;
} GpuLimit;

typedef struct GpuDraw {
    GpuHead h;
    u32 program;
    u32 primitive;
    u32 first, count, instances;
    u32 index_buffer, index_bytes;
    u32 query;
    u64 index_at;
    u32 capture[GLSL_FEEDBACKS];
    u64 capture_at[GLSL_FEEDBACKS];
    bool captures;
    u8 pad[3];
    u32 number;
} GpuDraw;

typedef struct GpuQuery {
    GpuHead h;
    u32 id, pad;
    u64 room;
} GpuQuery;
#endif
