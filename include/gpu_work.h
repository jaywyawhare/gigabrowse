#ifndef GPU_WORK_H
#define GPU_WORK_H
#include "gpu.h"

typedef struct GpuWork {
    GpuHead h;
} GpuWork;

typedef struct GpuView {
    GpuHead h;
    u32 id, texture, format;
    u8 type;
    u8 level, levels, pad;
    u32 layer, layers;
} GpuView;

typedef struct GpuSamplerNew {
    GpuHead h;
    u32 id;
    u8 min, mag, mip, wrap[3];
    u8 compare;
    u8 anisotropy;
    f32 lod_min, lod_max;
} GpuSamplerNew;

typedef struct GpuBlend {
    u32 format;
    u8 write;
    bool on;
    u8 op[2], from[2], to[2];
} GpuBlend;

enum { GPU_VERTEX_BUFFERS = 8, GPU_VERTEX_SLOT = 29 };

typedef struct GpuPipeline {
    GpuHead h;
    u32 id;
    u32 bytes[2];
    u32 workgroup[3];
    u32 ndesc[2], nattribs;
    GpuBlend color[GPU_TARGETS];
    u32 depth, stencil;
    u8 samples, coverage;
    u8 shape;
    u8 primitive, cull, front;
    bool unclipped;
    u8 depth_func, depth_write;
    u8 pad[3];
    GpuFace face[2];
    f32 bias, slope, clamp;
} GpuPipeline;

typedef struct GpuStatus {
    GpuHead h;
    u32 id, pad;
    u64 room;
} GpuStatus;

typedef struct GpuPassTarget {
    u32 view, resolve;
    u32 plane;
    bool load, store;
    u8 pad[2];
    f64 clear[4];
} GpuPassTarget;

typedef struct GpuPass {
    GpuHead h;
    GpuPassTarget color[GPU_TARGETS], depth, stencil;
    u32 seen;
    u32 pad;
} GpuPass;

typedef enum GpuStateKind {
    GPU_STATE_VIEWPORT,
    GPU_STATE_SCISSOR,
    GPU_STATE_BLEND,
    GPU_STATE_STENCIL,
    GPU_STATE_SEEN
} GpuStateKind;

typedef struct GpuState {
    GpuHead h;
    u32 kind;

    union {
        f32 f[6];
        u32 u[6];
    };

    u32 pad;
} GpuState;

enum { GPU_STAGE_VERTEX, GPU_STAGE_FRAGMENT, GPU_STAGE_COMPUTE };

enum { GPU_BIND_BUFFER, GPU_BIND_TEXTURE, GPU_BIND_SAMPLER };

typedef struct GpuBind {
    u8 stage, kind, slot;
    bool written;
    u32 id;
    u64 at, size;
} GpuBind;

typedef struct GpuBinds {
    GpuHead h;
} GpuBinds;

typedef struct GpuUse {
    GpuHead h;
    u32 id, pad;
} GpuUse;

typedef struct GpuShapes {
    GpuHead h;
    u32 count, instances, first, first_instance;
    i32 base;
    u32 index_buffer;
    u8 index_bytes;
    u8 pad[7];
    u32 indirect;
    u64 index_at, indirect_at;
} GpuShapes;

typedef struct GpuDispatch {
    GpuHead h;
    u32 n[3];
    u32 indirect;
    u64 indirect_at;
} GpuDispatch;

typedef struct GpuPicture {
    GpuHead h;
    GpuRegion r;
    u32 buffer;
    bool out;
    u8 pad[3];
    u64 at;
} GpuPicture;

typedef struct GpuFill {
    GpuHead h;
    u32 id, pad;
    u64 at, size;
} GpuFill;
#endif
