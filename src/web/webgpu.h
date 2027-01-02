#ifndef WEB_WEBGPU_H
#define WEB_WEBGPU_H
#include "canvas.h"
#include "gpu_work.h"
#include "wgsl.h"

enum {
    WG_GROUPS         = 4,
    WG_VERTEX_BUFFERS = GPU_VERTEX_BUFFERS,
    WG_ATTRIBUTES     = 16,
    WG_VERTEX_SLOT    = GPU_VERTEX_SLOT,
    WG_STAGES         = 3
};

typedef enum WgKind { WG_VALIDATION, WG_MEMORY, WG_INTERNAL } WgKind;

typedef struct WgDevice WgDevice;

typedef enum WgAskKind { WG_ASK_MAP, WG_ASK_DONE, WG_ASK_PIPELINE, WG_ASK_PICTURE } WgAskKind;

typedef struct WgAsk {
    u8 kind;
    WgDevice* device;
    JSValue object, promise;
    u64 room;
} WgAsk;

typedef struct WgShare {
    int refs;
    Gpu* gpu;
    Web* w;
    u64 bytes;
    VEC(WgAsk) waiting, sent;
    VEC(WgDevice*) devices;
    VEC(struct WgBuffer*) mapped;
    bool asked, posted, unsent;
    bool answering;
    bool held;
    bool counted;
} WgShare;

typedef struct WgObject {
    WebTarget t;
    WgShare* share;
    WgDevice* device;
    Str label;
    u32 id;
    u64 bytes;
    bool bad;
    bool destroyed;
} WgObject;

typedef enum WgLimit {
    WGL_TEXTURE_1D,
    WGL_TEXTURE_2D,
    WGL_TEXTURE_3D,
    WGL_LAYERS,
    WGL_GROUPS,
    WGL_GROUPS_AND_BUFFERS,
    WGL_BINDINGS,
    WGL_DYNAMIC_UNIFORM,
    WGL_DYNAMIC_STORAGE,
    WGL_SAMPLED,
    WGL_SAMPLERS,
    WGL_STORAGE_BUFFERS,
    WGL_STORAGE_BUFFERS_VERTEX,
    WGL_STORAGE_BUFFERS_FRAGMENT,
    WGL_STORAGE_TEXTURES,
    WGL_STORAGE_TEXTURES_VERTEX,
    WGL_STORAGE_TEXTURES_FRAGMENT,
    WGL_UNIFORM_BUFFERS,
    WGL_UNIFORM_SIZE,
    WGL_STORAGE_SIZE,
    WGL_UNIFORM_ALIGN,
    WGL_STORAGE_ALIGN,
    WGL_VERTEX_BUFFERS,
    WGL_BUFFER_SIZE,
    WGL_ATTRIBUTES,
    WGL_STRIDE,
    WGL_VARYINGS,
    WGL_COLORS,
    WGL_COLOR_BYTES,
    WGL_WORKGROUP_STORAGE,
    WGL_INVOCATIONS,
    WGL_SIZE_X,
    WGL_SIZE_Y,
    WGL_SIZE_Z,
    WGL_DISPATCH,
    WGL_COUNT
} WgLimit;

typedef struct WgScope {
    u8 filter;
    bool caught;
    u8 kind;
    Str message;
} WgScope;

struct WgDevice {
    WgObject o;
    u64 limit[WGL_COUNT];
    u64 features;
    VEC(WgScope) scopes;
    JSValue lost_promise, queue;
    bool lost;
    int told;
    u32 layouts;
};

typedef struct WgQueue {
    WgObject o;
} WgQueue;

enum {
    WGF_RENDER  = 1,
    WGF_BLEND   = 2,
    WGF_MSAA    = 4,
    WGF_RESOLVE = 8,
    WGF_WRITE   = 16,
    WGF_READ    = 32,
    WGF_BOTH    = 64,
    WGF_DEPTH   = 128,
    WGF_STENCIL = 256,
    WGF_FILTER  = 512,
    WGF_BLOCKS  = 1024,
    WGF_SRGB    = 2048
};

typedef struct WgFormat {
    u16 mtl;
    u8 bytes;
    u8 gives;
    u8 channels;
    u8 cost, align;
    u16 flags;
    i8 feature;
} WgFormat;

const WgFormat* wg_format(i32 format);
bool wg_format_on(const WgDevice* d, i32 format);
i32 wg_format_named(Str name);
i32 wg_format_plain(i32 format);
u64 wg_color_bytes(const i32* color);

typedef struct WgRange {
    JSValue buffer;
    u64 at, size;
} WgRange;

typedef struct WgBuffer {
    WgObject o;
    u64 size;
    u32 usage;
    u8 state;
    bool writes;
    bool fails;
    bool noted;
    u64 map_at, map_size;
    u8* memory;
    JSValue promise;

    VEC(WgRange) ranges;
} WgBuffer;

typedef struct WgTexture {
    WgObject o;
    u32 w, h, d, levels, samples, usage;
    i32 format;
    u8 dim;
    u32 viewable;
    VEC(i32) also;
    JSValue whole;
} WgTexture;

typedef struct WgView {
    WgObject o;
    WgTexture* texture;
    i32 format;
    u8 dim, aspect;
    u32 level, levels, layer, layers;
    u32 usage;
    u32 w, h;
    u32 stencil;
} WgView;

typedef struct WgSampler {
    WgObject o;
    bool filters, compares;
} WgSampler;

typedef struct WgEntry {
    u32 binding;
    u8 visibility;
    u8 kind;
    u8 dim;
    u8 sample;
    u8 access;
    bool dynamic, multisampled;
    i32 format;
    u64 min_size;
} WgEntry;

typedef struct WgGroupLayout {
    WgObject o;
    VEC(WgEntry) entries;
    u32 dynamic;
    u32 own;
} WgGroupLayout;

typedef struct WgLayout {
    WgObject o;
    WgGroupLayout* group[WG_GROUPS];
    u32 ngroups;
    u8* slots[WG_GROUPS];
} WgLayout;

typedef struct WgBound {
    WgObject* object;
    u64 at, size;
} WgBound;

typedef struct WgGroup {
    WgObject o;
    WgGroupLayout* layout;
    WgBound* bound;
} WgGroup;

typedef struct WgShader {
    WgObject o;
    WgslModule* module;
    Str code;
} WgShader;

typedef struct WgNeed {
    u32 group, entry;
    u64 size;
} WgNeed;

typedef struct WgVertexBuffer {
    u64 stride, last;
    bool instance;
} WgVertexBuffer;

typedef struct WgPipeline {
    WgObject o;
    WgLayout* layout;
    VEC(WgNeed) needs;
    bool draws;
    WgVertexBuffer buffers[WG_VERTEX_BUFFERS];
    u32 nbuffers;
    i32 color[GPU_TARGETS];
    i32 depth;
    u32 samples;
    bool strip, writes_depth, writes_stencil;
    i32 strip_index;
} WgPipeline;

typedef struct WgQuerySet {
    WgObject o;
    u32 count;
} WgQuerySet;

typedef struct WgUse {
    WgObject* object;
    u32 level, levels, layer, layers;
    u8 aspects;
    u8 writes;
    bool only;
    u32 next;
} WgUse;

enum { WG_BUCKETS = 128 };

typedef struct WgWork {
    Buf commands;
    VEC(WgObject*) objects;
    WgObject* last[64];
} WgWork;

typedef struct WgPassState {
    bool draws;
    WgPipeline* pipeline;
    WgGroup* group[WG_GROUPS];
    u32* offsets[WG_GROUPS];
    u32 dirty_groups, dirty_buffers;
    bool dirty_pipeline;
    WgBuffer* vertex[WG_VERTEX_BUFFERS];
    u64 vertex_at[WG_VERTEX_BUFFERS], vertex_size[WG_VERTEX_BUFFERS];
    WgBuffer* index;
    u64 index_at, index_size;
    u8 index_bytes;
    i32 color[GPU_TARGETS], depth;
    u32 samples, w, h;
    bool keeps_depth, keeps_stencil;
    WgQuerySet* seen;
    i64 counting;
    VEC(u32) counted;
    VEC(WgUse) uses;
    u32 bucket[WG_BUCKETS];
    bool empty;
    Buf binds;
    u64 left;
} WgPassState;

typedef struct WgEncoder {
    WgObject o;
    WgWork work;
    WgPassState pass;
    struct WgEncoder* parent;
    bool ended, broken;
    bool busy;
    int debug;
    Str why;
} WgEncoder;

typedef struct WgCommands {
    WgObject o;
    WgWork work;
    bool used;
    i32 color[GPU_TARGETS], depth;
    u32 samples;
    bool keeps_depth, keeps_stencil;
    VEC(WgUse) uses;
} WgCommands;

const WebEnum* wg_enum(const char* name);
WgShare* wg_share_of(Web* w);
void wg_share_drop(WgShare* s);
void* wg_new(WgDevice* d, WebIfaceId iface, size_t size, Str label);
void wg_free(void* object);
void wg_trace(JSTracer* t, const void* object);
void wg_object_trace(JSTracer* t, void* object);
void wg_object_finalize(JSRuntime* rt, void* object);
void wg_error(WgDevice* d, WgKind kind, const char* fmt, ...) PRINTF_LIKE(3, 4);
void wg_put(WgDevice* d, u32 op, void* fixed, size_t n, const void* data, size_t ndata);
bool wg_charge(WgObject* o, u64 bytes);
bool wg_usable(WgDevice* d, const void* object, const char* what);
bool wg_same(const WgDevice* d, const void* object);
void wg_ask(WgDevice* d, WgAskKind kind, JSValue object, JSValue promise);
void wg_flush(WgDevice* d);
void wg_lose(WgDevice* d, bool by_script, const char* why);
bool wg_has(const WgDevice* d, int feature);
void wg_settle(WgShare* s, int ms);
void wg_buffer_mapped(WgBuffer* b, const u8* p);
void wg_buffer_unmap(WgBuffer* b);
bool wg_bytes(WCall* w, const WVal* data, u64 from, const WVal* size, const u8** p, size_t* n);
WgView* wg_view_of(WgDevice* d, const WVal* v);
WgTexture* wg_texture_new(WgDevice* d, const WgTexture* like, Str label);
void wg_texture_destroy(WgTexture* t);
void wg_level_size(const WgTexture* t, u32 level, u32 out[3]);

typedef struct WgSpot {
    WgTexture* t;
    u32 level, x, y, z;
    u8 aspect;
    u32 w, h, d;
} WgSpot;

typedef struct WgLines {
    u64 at;
    u32 row, rows;
    bool has_row, has_rows;
} WgLines;

bool wg_spot(WCall* w, const WVal* info, const WVal* size, WgSpot* out);
const char* wg_spot_wrong(const WgDevice* d, const WgSpot* s, u32 usage);
const char* wg_lines_wrong(const WgSpot* s, WgLines* l, u64 bytes, bool out, u8* part);
WgLines wg_lines(const WVal* d, int at, int row, int rows);
bool wg_layout_same(const WgGroupLayout* a, const WgGroupLayout* b);
WgGroupLayout* wg_group_layout(WgDevice* d, const WgEntry* entries, size_t n, Str label,
                               const char** wrong);
WgLayout* wg_layout(WgDevice* d, WgGroupLayout* const* groups, u32 n, Str label,
                    const char** wrong);
void wg_pipeline_made(WgPipeline* p, JSValue promise, const u8* p_ok);
void wg_work_put(WgWork* k, u32 op, void* fixed, size_t n, const void* data, size_t ndata);
void wg_work_note(WgWork* k, void* object);
void wg_work_free(WgWork* k);
void wg_broken(WgEncoder* e, const char* fmt, ...) PRINTF_LIKE(2, 3);
bool wg_encoding(WgEncoder* e);
void wg_encoder_trace(JSTracer* t, void* p);
void wg_encoder_finalize(JSRuntime* rt, void* p);
void wg_pass_forget(WgPassState* s);
void wg_pass_free(WgPassState* s);
bool wg_uses_add(WgPassState* s, WgUse u);
JSValue wg_pass_render(WCall* w, WgEncoder* e);
JSValue wg_pass_compute(WCall* w, WgEncoder* e);
WgEncoder* wg_root(WgEncoder* e);
WgWork* wg_work_of(WgEncoder* e);
void wg_canvas_taken(CanvasCtx* c, const WgTexture* t, const u8* p);
u64 wg_canvas_ask(CanvasCtx* c, WgTexture* t, u64 room);
#endif
