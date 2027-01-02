#ifndef GPU_VK_CHIP_H
#define GPU_VK_CHIP_H
#include "vk.h"
#include <stdio.h>

enum {
    VK_STREAM_PIECE = 4 << 20,
    VK_QUERIES_MAX  = 4096,
    VK_POOLS_MAX    = 64,
    VK_SLOTS        = 128,
    VK_STENCILS     = 261,
    VK_DEPTH_BOTH   = 260
};

typedef struct VkMem {
    VcHandle buffer, memory;
    u8* p;
    u64 size;
} VkMem;

typedef struct VkSlice {
    VcHandle buffer;
    u64 at;
    u8* p;
} VkSlice;

typedef enum VkKind { VK_NONE, VK_BUFFER, VK_TEXTURE, VK_VIEW, VK_SAMPLER, VK_PIPELINE } VkKind;

typedef enum VkValue { VK_FLOATS, VK_UINTS, VK_SINTS, VK_DEPTH, VK_STENCIL, VK_BOTH } VkValue;

typedef struct VkFormat {
    u16 wire, format;
    u8 bytes, block, value;
} VkFormat;

typedef struct VkPipe {
    GpuPipeline g;
    VcHandle set_layout, layout, pipeline;
    u32 ndesc, nattribs, vertex_buffers;
    WgslDesc desc[2 * WGSL_DESCS];
} VkPipe;

typedef struct VkThing {
    VkKind kind;
    VkMem mem;
    VcHandle image, memory, view, sampler;
    GpuTexture t;
    GpuView v;
    VkPipe* pipe;
    bool storage;
} VkThing;

typedef struct VkBound {
    u32 id;
    u64 at, size;
} VkBound;

typedef struct VkTemp {
    VkMem mem;
    VcHandle view, queries;
} VkTemp;

typedef struct VkRead {
    const u8* from;
    u64 to, n;
} VkRead;

typedef struct VkPass {
    bool render, compute, degenerate, depth_dirty;
    u32 w, h;
    u32 seen;
    VcHandle queries;
    u32 nqueries;
    i32 query;
    u8 asked[VK_QUERIES_MAX / 8];
    VcRect2D scissor;
    f32 depth_range[2];
    u32 colors[GPU_TARGETS], depth, stencil, samples;
    VcRenderingAttachmentInfo wipe[GPU_TARGETS + 2];
    u32 ncolors;
} VkPass;

typedef struct Chip {
    VcInstance instance;
    VcPhysicalDevice physical;
    VcDevice device;
    VcQueue queue;
    VcHandle command_pool, fence;
    VcCommandBuffer commands;
    VcMemoryProperties memory;
    VcPhysicalDeviceLimits limits;
    bool ready, recording, lost, slow;
    IpcChannel* channel;
    Buf say, own;
    f64 told, most_ms;
    u64 most_draw, most_submit, spent;
    GpuBudget* budget;
    IpcShm in, out;
    VEC(VkThing) things;
    VEC(VkMem) stream;
    u32 piece;
    u64 piece_used;
    VEC(VkTemp) temps;
    VEC(VkRead) reads;
    VEC(VcHandle) pools;
    u32 pool;
    VkPass pass;
    VkBound bound[3][3][VK_SLOTS];
    u32 pipeline;
    bool dirty_set, dirty_pipeline;
    VkMem tally;
    u32 samplers, allocations;
    VEC(VkSlice) checked;
    size_t next_checked;
    const u8 *ahead, *ahead_end;
    VkPipe* checker;
} Chip;

PRINTF_LIKE(2, 3) void vk_say(Chip* c, const char* fmt, ...);
bool vk_ok(Chip* c, VcResult r, const char* what);
void vk_damaged(Chip* c, const char* what);
bool vk_open(Chip* c);
VcCommandBuffer vk_commands(Chip* c);
void vk_barrier(Chip* c);
void vk_wait(Chip* c);
VkSlice vk_stream(Chip* c, u64 n);

bool vk_mem_new(Chip* c, VkMem* to, u64 size);
void vk_mem_free(Chip* c, VkMem* m);
bool vk_memory(Chip* c, const VcMemoryRequirements* need, VcFlags want, VcHandle* out);
VkThing* vk_thing(Chip* c, u32 id, VkKind kind);
VkThing* vk_new_thing(Chip* c, u32 id, VkKind kind);
void vk_drop(Chip* c, u32 id);
const VkFormat* vk_format(u32 wire);
VcFlags vk_features(Chip* c, u32 format);
u32 vk_aspects(const VkFormat* f);
VcHandle vk_image_view(Chip* c, const VkThing* t, u32 format, u32 type, VcSubresourceRange range,
                       VcFlags usage);

void vk_buffer_new(Chip* c, const GpuBuffer* g, const u8* data);
void vk_buffer_put(Chip* c, const GpuBuffer* g, const u8* data);
void vk_buffer_copy(Chip* c, const GpuBuffer* g, bool out);
void vk_texture_new(Chip* c, const GpuTexture* g);
void vk_texture_put(Chip* c, const GpuRegion* g, const u8* data);
void vk_texture_read(Chip* c, const GpuRegion* g);
void vk_texture_copy(Chip* c, const GpuCopy* g);
void vk_texture_draw(Chip* c, const GpuCopy* g);
void vk_picture(Chip* c, const GpuPicture* g);
void vk_fill(Chip* c, const GpuFill* g);
void vk_view_new(Chip* c, const GpuView* g);
void vk_sampler_new(Chip* c, const GpuSamplerNew* g);

void vk_pipeline_new(Chip* c, const GpuPipeline* g, const u8* data);
void vk_pipe_free(Chip* c, VkPipe* p);
bool vk_checker(Chip* c);

void vk_pass_begin(Chip* c, const GpuPass* g);
void vk_compute_begin(Chip* c);
void vk_pass_end(Chip* c);
void vk_state(Chip* c, const GpuState* g);
void vk_use(Chip* c, u32 id);
void vk_bind(Chip* c, const GpuBind* b);
void vk_shapes(Chip* c, const GpuShapes* g);
void vk_dispatch(Chip* c, const GpuDispatch* g);
#endif
