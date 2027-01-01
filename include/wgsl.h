#ifndef WGSL_H
#define WGSL_H
#include "base.h"

typedef struct WgslModule WgslModule;

typedef struct WgslMessage {
    u32 line, column, offset, length;
    Str text;
} WgslMessage;

typedef struct WgslCaps {
    bool f16, dual_source, clip_distances;
} WgslCaps;

WgslModule* wgsl_parse(Str source, const WgslCaps* caps);
const WgslMessage* wgsl_error(const WgslModule* m);
void wgsl_free(WgslModule* m);

typedef enum WgslStage { WGSL_VERTEX, WGSL_FRAGMENT, WGSL_COMPUTE, WGSL_STAGES } WgslStage;

typedef enum WgslScalar { WGSL_NONE, WGSL_BOOL, WGSL_I32, WGSL_U32, WGSL_F32, WGSL_F16 } WgslScalar;

typedef enum WgslBindKind {
    WGSL_BIND_UNIFORM,
    WGSL_BIND_STORAGE,
    WGSL_BIND_STORAGE_READ,
    WGSL_BIND_SAMPLER,
    WGSL_BIND_TEXTURE,
    WGSL_BIND_STORAGE_TEXTURE,
    WGSL_BIND_EXTERNAL
} WgslBindKind;

typedef enum WgslDim {
    WGSL_1D,
    WGSL_2D,
    WGSL_2D_ARRAY,
    WGSL_CUBE,
    WGSL_CUBE_ARRAY,
    WGSL_3D
} WgslDim;

typedef enum WgslAccess { WGSL_READ = 1, WGSL_WRITE = 2, WGSL_READ_WRITE = 3 } WgslAccess;

typedef struct WgslBinding {
    u32 group, binding;
    u8 kind, dim;
    u8 gives;
    bool depth, multisampled, compare;
    u8 access;
    bool filtered;
    Str texel;
    u64 min_size;
} WgslBinding;

typedef struct WgslVary {
    u32 location;
    u8 base, n;
    u8 interpolation, sampling;
    u8 blend_src;
} WgslVary;

enum { WGSL_PERSPECTIVE, WGSL_LINEAR, WGSL_FLAT };

enum { WGSL_CENTER, WGSL_CENTROID, WGSL_SAMPLE, WGSL_FIRST, WGSL_EITHER };

typedef struct WgslPair {
    u32 texture, sampler;
} WgslPair;

typedef struct WgslOverride {
    Str name;
    i32 id;
    u8 type;
    bool has_value;
} WgslOverride;

typedef struct WgslEntry {
    Str name;
    u8 stage;
    VEC(WgslBinding) bindings;
    VEC(WgslVary) in;
    VEC(WgslVary) out;
    VEC(WgslPair) pairs;
    VEC(u32) overrides;
    bool writes_depth, writes_mask, reads_mask, reads_sample, reads_facing, reads_vertex;
    bool dual_source;
    u32 clip_distances;
} WgslEntry;

const WgslEntry* wgsl_entries(const WgslModule* m, size_t* n);
const WgslOverride* wgsl_overrides(const WgslModule* m, size_t* n);

typedef struct WgslSlot {
    u32 group, binding;
    u8 slot;
} WgslSlot;

typedef enum WgslFetchKind {
    WGSL_FETCH_UINT,
    WGSL_FETCH_SINT,
    WGSL_FETCH_UNORM,
    WGSL_FETCH_SNORM,
    WGSL_FETCH_FLOAT,
    WGSL_FETCH_UNORM10,
    WGSL_FETCH_SNORM10,
    WGSL_FETCH_BGRA
} WgslFetchKind;

typedef struct WgslFetch {
    u32 location;
    u8 kind, bytes, n;
    u8 slot;
    bool instance;
    u32 offset, stride;
} WgslFetch;

typedef struct WgslConstant {
    u32 override;
    f64 value;
} WgslConstant;

enum { WGSL_SIZES_SLOT = 30, WGSL_OUTPUTS = 8, WGSL_MSL_MAX = 8 << 20 };

typedef struct WgslEmitIn {
    const WgslSlot* slots;
    size_t nslots;
    const WgslConstant* constants;
    size_t nconstants;
    const WgslFetch* fetch;
    size_t nfetch;
    bool points;
    u32 mask;
    u8 colors;
    u32 max_invocations, max_size[3], max_storage;
} WgslEmitIn;

typedef enum WgslDescriptor {
    WGSL_DESC_UNIFORM,
    WGSL_DESC_STORAGE,
    WGSL_DESC_TEXTURE,
    WGSL_DESC_IMAGE,
    WGSL_DESC_SAMPLER
} WgslDescriptor;

enum { WGSL_VK_TEXTURE = 32, WGSL_VK_SAMPLER = 160, WGSL_VK_STAGE = 192, WGSL_DESCS = 64 };

typedef struct WgslDesc {
    u16 binding, kind;
} WgslDesc;

typedef struct WgslEmitOut {
    u32 workgroup[3];
    u32 ndesc;
    WgslDesc desc[WGSL_DESCS];
} WgslEmitOut;

bool wgsl_emit(const WgslModule* m, const WgslEntry* e, const WgslEmitIn* in, Buf* msl,
               WgslEmitOut* out, Buf* log);
bool wgsl_spirv(const WgslModule* m, const WgslEntry* e, const WgslEmitIn* in, Buf* spirv,
                WgslEmitOut* out, Buf* log);
#endif
