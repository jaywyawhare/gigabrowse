#include "../test.h"
#ifdef __linux__
#include "../../src/gpu/vk_linux.c"

enum { BUFFER = 1, TEXTURE, VIEW, SAMPLER, PIPE, OTHER, SIDE = 16 };

typedef struct Seen {
    u64 handles, sizes[4096];
    u32 graphics, computes, samplers, views, view_type, view_layers;
    u32 dispatches, unfilled, destroyed, copies, copies_outside;
    u32 draws, transfers, overlapping, passes, cleared;
    VcViewport viewport;
    VcDescriptorBufferInfo written[64];
    u32 nwritten;
} Seen;

static Seen g_seen;
static u8 g_map[(1 << 22) + 4096];

/**
 * Pretend to make an object.
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult made(VcHandle* out) {
    *out = ++g_seen.handles;
    return 0;
}

/**
 * Stand in for a buffer and remember its size.
 * @param d (VcDevice)
 * @param i (const VcBufferCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_buffer(VcDevice d, const VcBufferCreateInfo* i, const void* a, VcHandle* out) {
    made(out);
    g_seen.sizes[*out % ARRAY_LEN(g_seen.sizes)] = i->size;
    return 0;
}

/**
 * Stand in for an image.
 * @param d (VcDevice)
 * @param i (const VcImageCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_image(VcDevice d, const VcImageCreateInfo* i, const void* a, VcHandle* out) {
    return made(out);
}

/**
 * Stand in for a view and remember what was asked.
 * @param d (VcDevice)
 * @param i (const VcImageViewCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_view(VcDevice d, const VcImageViewCreateInfo* i, const void* a,
                          VcHandle* out) {
    g_seen.views++;
    g_seen.view_type   = i->viewType;
    g_seen.view_layers = i->subresourceRange.layerCount;
    return made(out);
}

/**
 * Stand in for a sampler.
 * @param d (VcDevice)
 * @param i (const VcSamplerCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_sampler(VcDevice d, const VcSamplerCreateInfo* i, const void* a,
                             VcHandle* out) {
    g_seen.samplers++;
    return made(out);
}

/**
 * Stand in for a program.
 * @param d (VcDevice)
 * @param i (const VcShaderModuleCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_module(VcDevice d, const VcShaderModuleCreateInfo* i, const void* a,
                            VcHandle* out) {
    return made(out);
}

/**
 * Stand in for the layout of a set.
 * @param d (VcDevice)
 * @param i (const VcDescriptorSetLayoutCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_set_layout(VcDevice d, const VcDescriptorSetLayoutCreateInfo* i, const void* a,
                                VcHandle* out) {
    return made(out);
}

/**
 * Stand in for the layout of a pipeline.
 * @param d (VcDevice)
 * @param i (const VcPipelineLayoutCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_layout(VcDevice d, const VcPipelineLayoutCreateInfo* i, const void* a,
                            VcHandle* out) {
    return made(out);
}

/**
 * Stand in for a pipeline that draws.
 * @param d (VcDevice)
 * @param cache (VcHandle)
 * @param n (u32)
 * @param i (const VcGraphicsPipelineCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_graphics(VcDevice d, VcHandle cache, u32 n,
                              const VcGraphicsPipelineCreateInfo* i, const void* a, VcHandle* out) {
    g_seen.graphics++;
    return made(out);
}

/**
 * Stand in for a pipeline that computes.
 * @param d (VcDevice)
 * @param cache (VcHandle)
 * @param n (u32)
 * @param i (const VcComputePipelineCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_compute(VcDevice d, VcHandle cache, u32 n,
                             const VcComputePipelineCreateInfo* i, const void* a, VcHandle* out) {
    g_seen.computes++;
    return made(out);
}

/**
 * Stand in for a pool of sets.
 * @param d (VcDevice)
 * @param i (const VcDescriptorPoolCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_pool(VcDevice d, const VcDescriptorPoolCreateInfo* i, const void* a,
                          VcHandle* out) {
    return made(out);
}

/**
 * Stand in for a set.
 * @param d (VcDevice)
 * @param i (const VcDescriptorSetAllocateInfo*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_set(VcDevice d, const VcDescriptorSetAllocateInfo* i, VcHandle* out) {
    return made(out);
}

/**
 * Count the bindings that are written without what their type takes.
 * @param d (VcDevice)
 * @param n (u32)
 * @param w (const VcWriteDescriptorSet*)
 * @param copies (u32)
 * @param c (const void*)
 * @return (void)
 */
static void fake_update(VcDevice d, u32 n, const VcWriteDescriptorSet* w, u32 copies,
                        const void* c) {
    for (u32 i = 0; i < n; i++) {
        const u32 t = w[i].descriptorType;
        if (t == VC_DESCRIPTOR_UNIFORM_BUFFER || t == VC_DESCRIPTOR_STORAGE_BUFFER) {
            g_seen.unfilled += !w[i].pBufferInfo->buffer;
            if (n == 4 && g_seen.nwritten < ARRAY_LEN(g_seen.written))
                g_seen.written[g_seen.nwritten++] = *w[i].pBufferInfo;
        } else if (t == VC_DESCRIPTOR_SAMPLER)
            g_seen.unfilled += !w[i].pImageInfo->sampler;
        else
            g_seen.unfilled += !w[i].pImageInfo->imageView;
    }
}

/**
 * Stand in for memory.
 * @param d (VcDevice)
 * @param i (const VcMemoryAllocateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_memory(VcDevice d, const VcMemoryAllocateInfo* i, const void* a,
                            VcHandle* out) {
    return made(out);
}

/**
 * Give what memory looks like from here.
 * @param d (VcDevice)
 * @param m (VcHandle)
 * @param at (u64)
 * @param n (u64)
 * @param f (VcFlags)
 * @param out (void**)
 * @return (VcResult)
 */
static VcResult fake_map(VcDevice d, VcHandle m, u64 at, u64 n, VcFlags f, void** out) {
    *out = g_map;
    return n <= sizeof g_map ? 0 : 1;
}

/**
 * Say what a buffer needs.
 * @param d (VcDevice)
 * @param b (VcHandle)
 * @param out (VcMemoryRequirements*)
 * @return (void)
 */
static void fake_buffer_needs(VcDevice d, VcHandle b, VcMemoryRequirements* out) {
    *out = (VcMemoryRequirements){.size = 256, .alignment = 256, .memoryTypeBits = 1};
}

/**
 * Bind memory.
 * @param d (VcDevice)
 * @param o (VcHandle)
 * @param m (VcHandle)
 * @param at (u64)
 * @return (VcResult)
 */
static VcResult fake_bind_memory(VcDevice d, VcHandle o, VcHandle m, u64 at) { return 0; }

/**
 * Count a buffer that goes.
 * @param d (VcDevice)
 * @param o (VcHandle)
 * @param a (const void*)
 * @return (void)
 */
static void fake_destroy_buffer(VcDevice d, VcHandle o, const void* a) { g_seen.destroyed++; }

/**
 * Let an object go.
 * @param d (VcDevice)
 * @param o (VcHandle)
 * @param a (const void*)
 * @return (void)
 */
static void fake_destroy(VcDevice d, VcHandle o, const void* a) {}

/**
 * Say that every format can be read as vertices.
 * @param d (VcPhysicalDevice)
 * @param f (u32)
 * @param out (VcFormatProperties*)
 * @return (void)
 */
static void fake_format(VcPhysicalDevice d, u32 f, VcFormatProperties* out) {
    *out = (VcFormatProperties){.optimalTilingFeatures = ~0u, .bufferFeatures = VC_FORMAT_VERTEX};
}

/**
 * Begin to write commands.
 * @param b (VcCommandBuffer)
 * @param i (const VcCommandBufferBeginInfo*)
 * @return (VcResult)
 */
static VcResult fake_begin(VcCommandBuffer b, const VcCommandBufferBeginInfo* i) { return 0; }

/**
 * End the commands.
 * @param b (VcCommandBuffer)
 * @return (VcResult)
 */
static VcResult fake_end(VcCommandBuffer b) { return 0; }

/**
 * Take work.
 * @param q (VcQueue)
 * @param n (u32)
 * @param i (const VcSubmitInfo*)
 * @param f (VcHandle)
 * @return (VcResult)
 */
static VcResult fake_submit(VcQueue q, u32 n, const VcSubmitInfo* i, VcHandle f) { return 0; }

/**
 * Say that the work has ended.
 * @param d (VcDevice)
 * @param n (u32)
 * @param f (const VcHandle*)
 * @param all (VcBool32)
 * @param ns (u64)
 * @return (VcResult)
 */
static VcResult fake_wait(VcDevice d, u32 n, const VcHandle* f, VcBool32 all, u64 ns) { return 0; }

/**
 * Reset the fence.
 * @param d (VcDevice)
 * @param n (u32)
 * @param f (const VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_reset(VcDevice d, u32 n, const VcHandle* f) { return 0; }

/**
 * Reset a pool.
 * @param d (VcDevice)
 * @param p (VcHandle)
 * @param f (VcFlags)
 * @return (VcResult)
 */
static VcResult fake_reset_pool(VcDevice d, VcHandle p, VcFlags f) { return 0; }

/**
 * Make room for queries.
 * @param d (VcDevice)
 * @param i (const VcQueryPoolCreateInfo*)
 * @param a (const void*)
 * @param out (VcHandle*)
 * @return (VcResult)
 */
static VcResult fake_queries(VcDevice d, const VcQueryPoolCreateInfo* i, const void* a,
                             VcHandle* out) {
    return made(out);
}

/**
 * Note whether what queries counted is written inside its buffer.
 * @param b (VcCommandBuffer)
 * @param pool (VcHandle)
 * @param first (u32)
 * @param n (u32)
 * @param to (VcHandle)
 * @param at (u64)
 * @param stride (u64)
 * @param f (VcFlags)
 * @return (void)
 */
static void fake_results(VcCommandBuffer b, VcHandle pool, u32 first, u32 n, VcHandle to, u64 at,
                         u64 stride, VcFlags f) {
    g_seen.copies++;
    g_seen.copies_outside += at + 8 > g_seen.sizes[to % ARRAY_LEN(g_seen.sizes)];
}

/**
 * Count a dispatch.
 * @param b (VcCommandBuffer)
 * @param x (u32)
 * @param y (u32)
 * @param z (u32)
 * @return (void)
 */
static void fake_dispatch(VcCommandBuffer b, u32 x, u32 y, u32 z) { g_seen.dispatches++; }

/**
 * Take commands that the checks do not look at.
 * @param b (VcCommandBuffer)
 * @param from (VcFlags)
 * @param to (VcFlags)
 * @param by (VcFlags)
 * @param n (u32)
 * @param m (const VcMemoryBarrier*)
 * @param nb (u32)
 * @param bm (const void*)
 * @param ni (u32)
 * @param im (const VcImageMemoryBarrier*)
 * @return (void)
 */
static void fake_barrier(VcCommandBuffer b, VcFlags from, VcFlags to, VcFlags by, u32 n,
                         const VcMemoryBarrier* m, u32 nb, const void* bm, u32 ni,
                         const VcImageMemoryBarrier* im) {}

/**
 * Clear an image.
 * @param b (VcCommandBuffer)
 * @param i (VcHandle)
 * @param layout (u32)
 * @param v (const VcClearValue*)
 * @param n (u32)
 * @param r (const VcSubresourceRange*)
 * @return (void)
 */
static void fake_clear(VcCommandBuffer b, VcHandle i, u32 layout, const VcClearValue* v, u32 n,
                       const VcSubresourceRange* r) {}

/**
 * Begin a pass.
 * @param b (VcCommandBuffer)
 * @param i (const VcRenderingInfo*)
 * @return (void)
 */
static void fake_pass(VcCommandBuffer b, const VcRenderingInfo* i) {
    g_seen.passes++;
    g_seen.cleared = i->colorAttachmentCount && i->pColorAttachments[0].loadOp == VC_LOAD_CLEAR &&
                     i->pColorAttachments[0].storeOp == VC_STORE_STORE;
}

/**
 * End a pass.
 * @param b (VcCommandBuffer)
 * @return (void)
 */
static void fake_pass_end(VcCommandBuffer b) {}

/**
 * Set the viewport.
 * @param b (VcCommandBuffer)
 * @param at (u32)
 * @param n (u32)
 * @param v (const VcViewport*)
 * @return (void)
 */
static void fake_viewport(VcCommandBuffer b, u32 at, u32 n, const VcViewport* v) {
    g_seen.viewport = *v;
}

/**
 * Set the scissor.
 * @param b (VcCommandBuffer)
 * @param at (u32)
 * @param n (u32)
 * @param r (const VcRect2D*)
 * @return (void)
 */
static void fake_scissor(VcCommandBuffer b, u32 at, u32 n, const VcRect2D* r) {}

/**
 * Set the blend constants.
 * @param b (VcCommandBuffer)
 * @param c (const f32*)
 * @return (void)
 */
static void fake_blend(VcCommandBuffer b, const f32* c) {}

/**
 * Set the stencil reference.
 * @param b (VcCommandBuffer)
 * @param faces (VcFlags)
 * @param v (u32)
 * @return (void)
 */
static void fake_stencil(VcCommandBuffer b, VcFlags faces, u32 v) {}

/**
 * Reset queries.
 * @param b (VcCommandBuffer)
 * @param p (VcHandle)
 * @param first (u32)
 * @param n (u32)
 * @return (void)
 */
static void fake_reset_queries(VcCommandBuffer b, VcHandle p, u32 first, u32 n) {}

/**
 * Begin a query.
 * @param b (VcCommandBuffer)
 * @param p (VcHandle)
 * @param i (u32)
 * @param f (VcFlags)
 * @return (void)
 */
static void fake_query(VcCommandBuffer b, VcHandle p, u32 i, VcFlags f) {}

/**
 * End a query.
 * @param b (VcCommandBuffer)
 * @param p (VcHandle)
 * @param i (u32)
 * @return (void)
 */
static void fake_query_end(VcCommandBuffer b, VcHandle p, u32 i) {}

/**
 * Use a pipeline.
 * @param b (VcCommandBuffer)
 * @param where (u32)
 * @param p (VcHandle)
 * @return (void)
 */
static void fake_use(VcCommandBuffer b, u32 where, VcHandle p) {}

/**
 * Use sets.
 * @param b (VcCommandBuffer)
 * @param where (u32)
 * @param l (VcHandle)
 * @param first (u32)
 * @param n (u32)
 * @param sets (const VcHandle*)
 * @param no (u32)
 * @param offsets (const u32*)
 * @return (void)
 */
static void fake_sets(VcCommandBuffer b, u32 where, VcHandle l, u32 first, u32 n,
                      const VcHandle* sets, u32 no, const u32* offsets) {}

/**
 * Say that any image up to a large size can be made.
 * @param d (VcPhysicalDevice)
 * @param f (u32)
 * @param type (u32)
 * @param tiling (u32)
 * @param usage (VcFlags)
 * @param flags (VcFlags)
 * @param out (VcImageFormatProperties*)
 * @return (VcResult)
 */
static VcResult fake_image_formats(VcPhysicalDevice d, u32 f, u32 type, u32 tiling, VcFlags usage,
                                   VcFlags flags, VcImageFormatProperties* out) {
    *out = (VcImageFormatProperties){.maxExtent      = {16384, 16384, 2048},
                                     .maxMipLevels   = 15,
                                     .maxArrayLayers = 2048,
                                     .sampleCounts   = 5};
    return 0;
}

/**
 * Count a draw.
 * @param b (VcCommandBuffer)
 * @param count (u32)
 * @param instances (u32)
 * @param first (u32)
 * @param one (u32)
 * @return (void)
 */
static void fake_draw(VcCommandBuffer b, u32 count, u32 instances, u32 first, u32 one) {
    g_seen.draws++;
}

/**
 * Take the numbers that a program gets.
 * @param b (VcCommandBuffer)
 * @param l (VcHandle)
 * @param stages (VcFlags)
 * @param at (u32)
 * @param n (u32)
 * @param from (const void*)
 * @return (void)
 */
static void fake_push(VcCommandBuffer b, VcHandle l, VcFlags stages, u32 at, u32 n,
                      const void* from) {}

/**
 * Take an indirect dispatch.
 * @param b (VcCommandBuffer)
 * @param from (VcHandle)
 * @param at (u64)
 * @return (void)
 */
static void fake_dispatch_from(VcCommandBuffer b, VcHandle from, u64 at) { g_seen.dispatches++; }

/**
 * Count a copy into an image.
 * @param b (VcCommandBuffer)
 * @param from (VcHandle)
 * @param to (VcHandle)
 * @param layout (u32)
 * @param n (u32)
 * @param r (const VcBufferImageCopy*)
 * @return (void)
 */
static void fake_to_image(VcCommandBuffer b, VcHandle from, VcHandle to, u32 layout, u32 n,
                          const VcBufferImageCopy* r) {
    g_seen.transfers++;
}

/**
 * Note a copy of a buffer onto itself.
 * @param b (VcCommandBuffer)
 * @param from (VcHandle)
 * @param to (VcHandle)
 * @param n (u32)
 * @param r (const VcBufferCopy*)
 * @return (void)
 */
static void fake_copy(VcCommandBuffer b, VcHandle from, VcHandle to, u32 n, const VcBufferCopy* r) {
    g_seen.overlapping += from == to;
}

/**
 * Clear an image of depth or stencil.
 * @param b (VcCommandBuffer)
 * @param i (VcHandle)
 * @param layout (u32)
 * @param v (const void*)
 * @param n (u32)
 * @param r (const VcSubresourceRange*)
 * @return (void)
 */
static void fake_clear_depth(VcCommandBuffer b, VcHandle i, u32 layout, const void* v, u32 n,
                             const VcSubresourceRange* r) {}

/**
 * Put the fake calls where those of a driver go. Those that are left NULL are not reached.
 * @return (void)
 */
static void fake_calls(void) {
    vc = (Vc){.CreateBuffer                           = fake_buffer,
              .CreateImage                            = fake_image,
              .CreateImageView                        = fake_view,
              .CreateSampler                          = fake_sampler,
              .CreateShaderModule                     = fake_module,
              .CreateDescriptorSetLayout              = fake_set_layout,
              .CreatePipelineLayout                   = fake_layout,
              .CreateGraphicsPipelines                = fake_graphics,
              .CreateComputePipelines                 = fake_compute,
              .CreateDescriptorPool                   = fake_pool,
              .AllocateDescriptorSets                 = fake_set,
              .UpdateDescriptorSets                   = fake_update,
              .AllocateMemory                         = fake_memory,
              .MapMemory                              = fake_map,
              .GetBufferMemoryRequirements            = fake_buffer_needs,
              .GetImageMemoryRequirements             = fake_buffer_needs,
              .BindBufferMemory                       = fake_bind_memory,
              .BindImageMemory                        = fake_bind_memory,
              .DestroyBuffer                          = fake_destroy_buffer,
              .DestroyImage                           = fake_destroy,
              .FreeMemory                             = fake_destroy,
              .DestroyImageView                       = fake_destroy,
              .DestroySampler                         = fake_destroy,
              .DestroyShaderModule                    = fake_destroy,
              .DestroyDescriptorSetLayout             = fake_destroy,
              .DestroyPipelineLayout                  = fake_destroy,
              .DestroyPipeline                        = fake_destroy,
              .DestroyQueryPool                       = fake_destroy,
              .GetPhysicalDeviceFormatProperties      = fake_format,
              .BeginCommandBuffer                     = fake_begin,
              .EndCommandBuffer                       = fake_end,
              .QueueSubmit                            = fake_submit,
              .WaitForFences                          = fake_wait,
              .ResetFences                            = fake_reset,
              .ResetDescriptorPool                    = fake_reset_pool,
              .CreateQueryPool                        = fake_queries,
              .CmdCopyQueryPoolResults                = fake_results,
              .CmdDispatch                            = fake_dispatch,
              .CmdPipelineBarrier                     = fake_barrier,
              .CmdClearColorImage                     = fake_clear,
              .CmdBeginRendering                      = fake_pass,
              .CmdEndRendering                        = fake_pass_end,
              .CmdSetViewport                         = fake_viewport,
              .CmdSetScissor                          = fake_scissor,
              .CmdSetBlendConstants                   = fake_blend,
              .CmdSetStencilReference                 = fake_stencil,
              .CmdResetQueryPool                      = fake_reset_queries,
              .CmdBeginQuery                          = fake_query,
              .CmdEndQuery                            = fake_query_end,
              .CmdBindPipeline                        = fake_use,
              .CmdBindDescriptorSets                  = fake_sets,
              .CmdClearDepthStencilImage              = fake_clear_depth,
              .CmdDraw                                = fake_draw,
              .CmdPushConstants                       = fake_push,
              .CmdDispatchIndirect                    = fake_dispatch_from,
              .CmdCopyBufferToImage                   = fake_to_image,
              .CmdCopyBuffer                          = fake_copy,
              .GetPhysicalDeviceImageFormatProperties = fake_image_formats};
}

/**
 * Return a new child of the chip, with the limits that every chip has at least.
 * @return (Chip*)
 */
static Chip* new_child(void) {
    static Chip c;
    c                            = (Chip){0};
    g_seen                       = (Seen){0};
    c.told                       = 1e300;
    c.most_draw                  = DRAW_WORK_MAX;
    c.most_submit                = SUBMIT_WORK_MAX;
    c.most_ms                    = SUBMIT_MS_MAX;
    c.memory.memoryTypeCount     = 1;
    c.memory.memoryTypes[0]      = (__typeof__(c.memory.memoryTypes[0])){.propertyFlags = ~0u};
    VcPhysicalDeviceLimits* l    = &c.limits;
    l->maxSamplerAnisotropy      = 16;
    l->maxMemoryAllocationCount  = 4096;
    l->maxSamplerAllocationCount = 4000;
    l->maxViewportDimensions[0] = l->maxViewportDimensions[1] = 16384;
    l->viewportBoundsRange[0]                                 = -32768;
    l->viewportBoundsRange[1]                                 = 32767;
    l->minUniformBufferOffsetAlignment = l->minStorageBufferOffsetAlignment = 256;
    l->maxUniformBufferRange                                                = 65536;
    l->maxStorageBufferRange                                                = 1 << 27;
    l->maxPerStageDescriptorUniformBuffers = l->maxPerStageDescriptorStorageBuffers = 64;
    l->maxPerStageDescriptorSampledImages = l->maxPerStageDescriptorStorageImages = 64;
    l->maxPerStageDescriptorSamplers                                              = 64;
    l->maxComputeWorkGroupCount[0] = l->maxComputeWorkGroupCount[1] = UINT32_MAX;
    l->maxComputeWorkGroupCount[2]                                  = UINT32_MAX;
    l->maxComputeWorkGroupSize[0] = l->maxComputeWorkGroupSize[1] = 1024;
    l->maxComputeWorkGroupSize[2]                                 = 64;
    l->maxComputeWorkGroupInvocations                             = 1024;
    l->maxVertexInputAttributes                                   = 16;
    l->maxVertexInputAttributeOffset                              = 2047;
    l->maxVertexInputBindingStride                                = 2048;
    return &c;
}

/**
 * Append a command to a list, as the browser writes them.
 * @param to (Buf*)
 * @param op (u32)
 * @param fixed (void*) begins with a GpuHead
 * @param n (size_t)
 * @param data (const void*)
 * @param ndata (size_t)
 * @return (void)
 */
static void put(Buf* to, u32 op, void* fixed, size_t n, const void* data, size_t ndata) {
    static const u8 zeros[8];
    GpuHead* h = fixed;
    *h         = (GpuHead){.op = op, .fixed = (u32)n, .ndata = (u32)ndata};
    h->bytes   = (u32)((n + ndata + 7) & ~(size_t)7);
    buf_put(to, fixed, n);
    buf_put(to, data, ndata);
    buf_put(to, zeros, h->bytes - n - ndata);
}

/**
 * Run a list of commands and empty it.
 * @param c (Chip*)
 * @param list (Buf*)
 * @return (void)
 */
static void run(Chip* c, Buf* list) {
    run_commands(c, (const u8*)list->p, list->n, false);
    list->n = 0;
}

/**
 * Make a pipeline out of a program that is only a header, as the fake driver takes it.
 * @param c (Chip*)
 * @param g (GpuPipeline) with its state
 * @param desc (const WgslDesc*)
 * @param n (u32)
 * @param fetch (const WgslFetch*) or NULL
 * @return (bool) it can be used
 */
static bool pipeline(Chip* c, GpuPipeline g, const WgslDesc* desc, u32 n, const WgslFetch* fetch) {
    static const u32 code[5] = {0x07230203};
    Buf data = {0}, list = {0};
    g.id       = PIPE;
    g.bytes[0] = sizeof code;
    g.ndesc[0] = n;
    g.nattribs = fetch != NULL;
    buf_put(&data, code, sizeof code);
    buf_put(&data, desc, n * sizeof *desc);
    buf_put(&data, fetch, fetch ? sizeof *fetch : 0);
    put(&list, GPU_PIPELINE_NEW, &g, sizeof g, data.p, data.n);
    run(c, &list);
    const VkThing* t = vk_thing(c, PIPE, VK_PIPELINE);
    const bool ok    = t && t->pipe && t->pipe->pipeline;
    buf_free(&data);
    buf_free(&list);
    return ok;
}

/**
 * Bindings whose number is for another kind than they say make no pipeline.
 * @return (void)
 */
static void test_binding_kinds(void) {
    const GpuPipeline compute      = {.workgroup = {1, 1, 1}};
    static const WgslDesc bad[][2] = {
        {{WGSL_VK_TEXTURE, WGSL_DESC_UNIFORM}},
        {{WGSL_VK_SAMPLER, WGSL_DESC_STORAGE}},
        {{0, WGSL_DESC_TEXTURE}},
        {{1, WGSL_DESC_SAMPLER}},
        {{WGSL_VK_STAGE, WGSL_DESC_IMAGE}},
        {{WGSL_VK_SAMPLER, WGSL_DESC_TEXTURE}},
        {{0, WGSL_DESC_STORAGE}, {0, WGSL_DESC_STORAGE}},
    };
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        Chip* c = new_child();
        CHECK(!pipeline(c, compute, bad[i], bad[i][1].kind ? 2 : 1, NULL));
        CHECK(!g_seen.computes);
    }
    static const WgslDesc good[] = {{0, WGSL_DESC_UNIFORM},
                                    {1, WGSL_DESC_STORAGE},
                                    {WGSL_VK_TEXTURE, WGSL_DESC_IMAGE},
                                    {WGSL_VK_SAMPLER, WGSL_DESC_SAMPLER}};
    CHECK(pipeline(new_child(), compute, good, ARRAY_LEN(good), NULL));
}

/**
 * Begin a compute pass that uses a pipeline with one storage buffer of 64 bytes.
 * @param c (Chip*)
 * @param list (Buf*)
 * @return (void)
 */
static void computing(Chip* c, Buf* list) {
    static const WgslDesc one = {0, WGSL_DESC_STORAGE};
    const GpuBind bind        = {.stage = GPU_STAGE_COMPUTE, .id = BUFFER, .size = 64};
    CHECK(pipeline(c, (GpuPipeline){.workgroup = {1, 1, 1}}, &one, 1, NULL));
    put(list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 64}, sizeof(GpuBuffer), NULL, 0);
    put(list, GPU_COMPUTE, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
    put(list, GPU_USE, &(GpuUse){.id = PIPE}, sizeof(GpuUse), NULL, 0);
    put(list, GPU_BIND, &(GpuBinds){0}, sizeof(GpuBinds), &bind, sizeof bind);
}

/**
 * A buffer that a pass uses cannot be freed or made anew while the pass is open.
 * @return (void)
 */
static void test_changed_in_pass(void) {
    Buf list = {0};
    for (int i = 0; i < 2; i++) {
        Chip* c = new_child();
        computing(c, &list);
        if (i)
            put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 4}, sizeof(GpuBuffer),
                NULL, 0);
        else
            put(&list, GPU_FREE, &(GpuFree){.id = BUFFER}, sizeof(GpuFree), NULL, 0);
        put(&list, GPU_DISPATCH, &(GpuDispatch){.n = {1, 1, 1}}, sizeof(GpuDispatch), NULL, 0);
        run(c, &list);
        const VkThing* t = vk_thing(c, BUFFER, VK_BUFFER);
        CHECK(c->lost && !g_seen.destroyed && !g_seen.dispatches);
        CHECK(t && t->mem.size == 64);
    }
    buf_free(&list);
}

/**
 * The buffer that gets what queries counted cannot become smaller under the pass.
 * @return (void)
 */
static void test_queries(void) {
    Buf list = {0};
    for (int smaller = 0; smaller < 2; smaller++) {
        Chip* c = new_child();
        put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 64}, sizeof(GpuBuffer), NULL,
            0);
        put(&list, GPU_TEXTURE_NEW,
            &(GpuTexture){.id         = TEXTURE,
                          .format     = 70,
                          .levels     = 1,
                          .w          = SIDE,
                          .h_         = SIDE,
                          .d          = 1,
                          .renderable = true},
            sizeof(GpuTexture), NULL, 0);
        put(&list, GPU_VIEW_NEW,
            &(GpuView){
                .id = VIEW, .texture = TEXTURE, .format = 70, .type = 2, .levels = 1, .layers = 1},
            sizeof(GpuView), NULL, 0);
        put(&list, GPU_PASS, &(GpuPass){.color[0].view = VIEW, .seen = BUFFER}, sizeof(GpuPass),
            NULL, 0);
        put(&list, GPU_STATE, &(GpuState){.kind = GPU_STATE_SEEN, .u = {8}}, sizeof(GpuState), NULL,
            0);
        if (smaller)
            put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 8}, sizeof(GpuBuffer),
                NULL, 0);
        put(&list, GPU_END, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
        run(c, &list);
        CHECK(!g_seen.copies_outside);
        CHECK(c->lost == smaller && g_seen.copies == (u32)!smaller);
    }
    buf_free(&list);
}

/**
 * Counts of workgroups that wrap their product, or are more than there may be, compute nothing.
 * @return (void)
 */
static void test_dispatch(void) {
    static const u32 bad[][3] = {{1u << 31, 1u << 31, 4}, {70000, 1, 1}, {1, 65536, 1}};
    Buf list                  = {0};
    for (size_t i = 0; i <= ARRAY_LEN(bad); i++) {
        Chip* c       = new_child();
        GpuDispatch d = {.n = {2, 3, 4}};
        if (i < ARRAY_LEN(bad))
            memcpy(d.n, bad[i], sizeof d.n);
        computing(c, &list);
        put(&list, GPU_DISPATCH, &d, sizeof d, NULL, 0);
        run(c, &list);
        CHECK(c->lost == (i < ARRAY_LEN(bad)));
        CHECK(g_seen.dispatches == (u32)(i == ARRAY_LEN(bad)) && !g_seen.unfilled);
    }
    buf_free(&list);
}

/**
 * Return a pipeline that draws, with states that a page can ask for.
 * @return (GpuPipeline)
 */
static GpuPipeline drawing(void) {
    GpuPipeline g = {.samples = 4, .primitive = 3, .cull = 2, .depth_func = 7};
    g.color[0]    = (GpuBlend){.format = 70, .write = 15, .on = true, .op = {4, 4}};
    return g;
}

/**
 * Numbers that the driver takes as they are, and which mean nothing, make no pipeline.
 * @return (void)
 */
static void test_states(void) {
    const WgslFetch fine = {
        .kind = WGSL_FETCH_FLOAT, .bytes = 4, .n = 2, .slot = GPU_VERTEX_SLOT, .stride = 8};
    GpuPipeline bad[8];
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        bad[i] = drawing();
    bad[0].primitive      = 11;
    bad[1].cull           = 7;
    bad[2].depth_func     = 200;
    bad[3].color[0].op[1] = 9;
    bad[4].face[1].func   = 99;
    bad[5].face[0].pass   = 99;
    bad[6].samples        = 3;
    bad[7].workgroup[0]   = 4096;
    bad[7].workgroup[1] = bad[7].workgroup[2] = 1;
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        CHECK(!pipeline(new_child(), bad[i], NULL, 0, NULL));
        CHECK(!g_seen.graphics && !g_seen.computes);
    }
    WgslFetch far[3] = {fine, fine, fine};
    far[0].location  = 99;
    far[1].offset    = 4000;
    far[2].stride    = 5000;
    for (size_t i = 0; i < ARRAY_LEN(far); i++)
        CHECK(!pipeline(new_child(), drawing(), NULL, 0, &far[i]) && !g_seen.graphics);
    CHECK(pipeline(new_child(), drawing(), NULL, 0, &fine));
}

/**
 * Samplers with a comparison or levels that mean nothing are not made.
 * @return (void)
 */
static void test_samplers(void) {
    const GpuSamplerNew bad[] = {{.id = SAMPLER, .compare = 200},
                                 {.id = SAMPLER, .lod_min = 2, .lod_max = 1},
                                 {.id = SAMPLER, .lod_max = __builtin_nanf("")}};
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        Chip* c = new_child();
        vk_sampler_new(c, &bad[i]);
        CHECK(c->lost && !g_seen.samplers);
    }
    Chip* c = new_child();
    vk_sampler_new(c, &(GpuSamplerNew){.id = SAMPLER, .compare = 8, .lod_max = 32});
    CHECK(!c->lost && g_seen.samplers == 1);
}

/**
 * Make a texture and one view of it.
 * @param t (GpuTexture)
 * @param v (GpuView)
 * @return (bool) the view was made
 */
static bool view(GpuTexture t, GpuView v) {
    Chip* c   = new_child();
    t.id      = TEXTURE;
    t.format  = 70;
    v.id      = VIEW;
    v.texture = TEXTURE;
    v.format  = 70;
    vk_texture_new(c, &t);
    vk_view_new(c, &v);
    return g_seen.views == 1 && !c->lost;
}

/**
 * Views of layers that are not there, or of a type that the image cannot have, are not made.
 * @return (void)
 */
static void test_views(void) {
    const GpuTexture array = {.levels = 1, .w = SIDE, .h_ = SIDE, .d = 6, .shape = GLSL_2D_ARRAY};
    const GpuTexture flat  = {.levels = 1, .w = SIDE, .h_ = 8, .d = 6, .shape = GLSL_2D_ARRAY};
    CHECK(!view(array, (GpuView){.type = 3, .levels = 1, .layer = UINT32_MAX, .layers = 2}));
    CHECK(!view(array, (GpuView){.type = 3, .levels = 1, .layer = 2, .layers = UINT32_MAX}));
    CHECK(!view(array, (GpuView){.type = 250, .levels = 1, .layers = 1}));
    CHECK(!view(array, (GpuView){.type = 7, .levels = 1, .layers = 1}));
    CHECK(!view(array, (GpuView){.type = 2, .levels = 1, .layers = 6}));
    CHECK(!view(array, (GpuView){.type = 0, .levels = 1, .layers = 1}));
    CHECK(!view(flat, (GpuView){.type = 5, .levels = 1, .layers = 6}));
    CHECK(view(array, (GpuView){.type = 5, .levels = 1, .layers = 6}) && g_seen.view_type == 3);
    CHECK(view(array, (GpuView){.type = 3, .levels = 1, .layer = 4, .layers = 2}));
    CHECK(g_seen.view_type == 5 && g_seen.view_layers == 2);
    Chip* c = new_child();
    vk_texture_new(
        c,
        &(GpuTexture){
            .id = TEXTURE, .format = 70, .levels = 1, .w = SIDE, .h_ = SIDE, .d = 1, .samples = 3});
    CHECK(c->lost && !vk_thing(c, TEXTURE, VK_TEXTURE)->image);
}

/**
 * Freeing a number that was never used, and making one of a very large number, take no table.
 * @return (void)
 */
static void test_numbers(void) {
    Buf list = {0};
    Chip* c  = new_child();
    put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = OTHER, .size = 4}, sizeof(GpuBuffer), NULL, 0);
    run(c, &list);
    const size_t n = c->things.n;
    put(&list, GPU_FREE, &(GpuFree){.id = (1 << 24) - 1}, sizeof(GpuFree), NULL, 0);
    put(&list, GPU_FREE, &(GpuFree){.id = 5000}, sizeof(GpuFree), NULL, 0);
    put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = 1 << 24, .size = 4}, sizeof(GpuBuffer), NULL, 0);
    run(c, &list);
    CHECK(c->things.n == n && !c->lost);
    put(&list, GPU_FREE, &(GpuFree){.id = OTHER}, sizeof(GpuFree), NULL, 0);
    run(c, &list);
    CHECK(!vk_thing(c, OTHER, VK_BUFFER) && g_seen.destroyed == 1);
    buf_free(&list);
}

/**
 * Put a color texture that can be drawn into and one view of all of it.
 * @param list (Buf*)
 * @param id (u32) of the texture; the view has the next
 * @param side (u32)
 * @return (void)
 */
static void drawable(Buf* list, u32 id, u32 side) {
    put(list, GPU_TEXTURE_NEW,
        &(GpuTexture){
            .id = id, .format = 70, .levels = 1, .w = side, .h_ = side, .d = 1, .renderable = true},
        sizeof(GpuTexture), NULL, 0);
    put(list, GPU_VIEW_NEW,
        &(GpuView){.id = id + 1, .texture = id, .format = 70, .type = 2, .levels = 1, .layers = 1},
        sizeof(GpuView), NULL, 0);
}

/**
 * A view has the format of its texture, or its twin with the curve of sRGB if that was said.
 * @return (void)
 */
static void test_view_formats(void) {
    static const u32 as[]   = {125, 71, 252, VK_STENCILS};
    const GpuTexture shared = {.levels = 1, .w = SIDE, .h_ = SIDE, .d = 1};
    for (size_t i = 0; i < ARRAY_LEN(as) + 1; i++) {
        Chip* c      = new_child();
        GpuTexture t = shared;
        t.id         = TEXTURE;
        t.format     = 70;
        t.viewed     = i == ARRAY_LEN(as);
        vk_texture_new(c, &t);
        vk_view_new(c, &(GpuView){.id      = VIEW,
                                  .texture = TEXTURE,
                                  .format  = t.viewed ? 71 : as[i],
                                  .type    = 2,
                                  .levels  = 1,
                                  .layers  = 1});
        CHECK(c->lost == !t.viewed && g_seen.views == (u32)t.viewed);
    }
}

/**
 * Only a view of a texture that programs may write is bound as one to write to.
 * @return (void)
 */
static void test_storage_views(void) {
    static const WgslDesc one = {WGSL_VK_TEXTURE, WGSL_DESC_IMAGE};
    const GpuBind bind        = {.stage = GPU_STAGE_COMPUTE, .kind = GPU_BIND_TEXTURE, .id = VIEW};
    Buf list                  = {0};
    for (int writable = 0; writable < 2; writable++) {
        Chip* c = new_child();
        CHECK(pipeline(c, (GpuPipeline){.workgroup = {1, 1, 1}}, &one, 1, NULL));
        put(&list, GPU_TEXTURE_NEW,
            &(GpuTexture){.id       = TEXTURE,
                          .format   = 70,
                          .levels   = 1,
                          .w        = SIDE,
                          .h_       = SIDE,
                          .d        = 1,
                          .writable = writable},
            sizeof(GpuTexture), NULL, 0);
        put(&list, GPU_VIEW_NEW,
            &(GpuView){
                .id = VIEW, .texture = TEXTURE, .format = 70, .type = 2, .levels = 1, .layers = 1},
            sizeof(GpuView), NULL, 0);
        put(&list, GPU_COMPUTE, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
        put(&list, GPU_USE, &(GpuUse){.id = PIPE}, sizeof(GpuUse), NULL, 0);
        put(&list, GPU_BIND, &(GpuBinds){0}, sizeof(GpuBinds), &bind, sizeof bind);
        put(&list, GPU_DISPATCH, &(GpuDispatch){.n = {1, 1, 1}}, sizeof(GpuDispatch), NULL, 0);
        run(c, &list);
        CHECK(c->lost == !writable && g_seen.dispatches == (u32)writable);
    }
    buf_free(&list);
}

/**
 * A binding that begins where the chip cannot begin one is not used.
 * @return (void)
 */
static void test_offsets(void) {
    static const WgslDesc one = {0, WGSL_DESC_STORAGE};
    Buf list                  = {0};
    for (u64 at = 0; at <= 4; at += 4) {
        Chip* c            = new_child();
        const GpuBind bind = {.stage = GPU_STAGE_COMPUTE, .id = BUFFER, .at = at, .size = 16};
        CHECK(pipeline(c, (GpuPipeline){.workgroup = {1, 1, 1}}, &one, 1, NULL));
        put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 64}, sizeof(GpuBuffer), NULL,
            0);
        put(&list, GPU_COMPUTE, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
        put(&list, GPU_USE, &(GpuUse){.id = PIPE}, sizeof(GpuUse), NULL, 0);
        put(&list, GPU_BIND, &(GpuBinds){0}, sizeof(GpuBinds), &bind, sizeof bind);
        put(&list, GPU_DISPATCH, &(GpuDispatch){.n = {1, 1, 1}}, sizeof(GpuDispatch), NULL, 0);
        run(c, &list);
        CHECK(c->lost == (at != 0) && g_seen.dispatches == (u32)(at == 0));
    }
    buf_free(&list);
}

/**
 * Numbers of a viewport that mean nothing or lie far away are held to what the chip takes.
 * @return (void)
 */
static void test_viewport(void) {
    static const f32 bad[][6] = {{__builtin_nanf(""), 0, 8, 8, 0, 1},
                                 {1e30f, -1e30f, 1e30f, 1e30f, -5, 9},
                                 {0, 0, __builtin_inff(), 8, __builtin_nanf(""), 2}};
    Buf list                  = {0};
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        Chip* c    = new_child();
        GpuState s = {.kind = GPU_STATE_VIEWPORT};
        memcpy(s.f, bad[i], sizeof bad[i]);
        drawable(&list, TEXTURE, SIDE);
        put(&list, GPU_PASS, &(GpuPass){.color[0].view = TEXTURE + 1}, sizeof(GpuPass), NULL, 0);
        put(&list, GPU_STATE, &s, sizeof s, NULL, 0);
        run(c, &list);
        const VcViewport* v = &g_seen.viewport;
        CHECK(!c->lost);
        CHECK(v->x >= -32768 && v->x + v->width <= 32767 && v->width <= 16384);
        CHECK(v->y >= -32768 && v->y <= 32767 && -v->height <= 16384);
        CHECK(v->minDepth >= 0 && v->minDepth <= 1 && v->maxDepth >= 0 && v->maxDepth <= 1);
    }
    buf_free(&list);
}

/**
 * Copies between bytes and a texture begin at places and read parts that the format has.
 * @return (void)
 */
static void test_transfers(void) {
    static const struct {
        u32 format;
        u8 samples, part;
        u64 at;
        bool fine;
    } all[] = {{70, 1, 0, 0, true},         {70, 1, 0, 2, false}, {70, 1, 1, 0, false},
               {70, 1, 7, 0, false},        {70, 4, 0, 0, false}, {VK_DEPTH_BOTH, 1, 2, 2, false},
               {VK_STENCILS, 1, 1, 0, true}};

    Buf list = {0};
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Chip* c = new_child();
        put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 4096}, sizeof(GpuBuffer),
            NULL, 0);
        put(&list, GPU_TEXTURE_NEW,
            &(GpuTexture){.id         = TEXTURE,
                          .format     = all[i].format,
                          .samples    = all[i].samples,
                          .levels     = 1,
                          .w          = 8,
                          .h_         = 8,
                          .d          = 1,
                          .renderable = true},
            sizeof(GpuTexture), NULL, 0);
        put(&list, GPU_PICTURE,
            &(GpuPicture){.r      = {.id          = TEXTURE,
                                     .w           = 8,
                                     .h_          = 8,
                                     .d           = 1,
                                     .row_bytes   = 32,
                                     .image_bytes = 256,
                                     .part        = all[i].part},
                          .buffer = BUFFER,
                          .at     = all[i].at},
            sizeof(GpuPicture), NULL, 0);
        run(c, &list);
        const bool stencil_part = all[i].format == VK_STENCILS;
        CHECK(c->lost == !all[i].fine || stencil_part);
        CHECK(stencil_part || g_seen.transfers == (u32)all[i].fine);
    }
    buf_free(&list);
}

/**
 * Textures with more levels than their size has, or lines with a height, are not made.
 * @return (void)
 */
static void test_shapes_of_images(void) {
    const GpuTexture bad[] = {
        {.levels = 6, .w = SIDE, .h_ = SIDE, .d = 1},
        {.levels = 1, .w = SIDE, .h_ = SIDE, .d = 1, .line = true},
        {.levels = 2, .w = SIDE, .h_ = SIDE, .d = 1, .samples = 4},
        {.levels = 1, .w = SIDE, .h_ = SIDE, .d = 1, .samples = 4, .writable = true}};
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        Chip* c      = new_child();
        GpuTexture t = bad[i];
        t.id         = TEXTURE;
        t.format     = 70;
        vk_texture_new(c, &t);
        CHECK(c->lost);
    }
}

/**
 * A pipeline draws only into attachments of its formats and samples, which all have one size.
 * @return (void)
 */
static void test_attachments(void) {
    Buf list = {0};
    for (int wrong = 0; wrong < 4; wrong++) {
        Chip* c       = new_child();
        GpuPipeline g = drawing();
        g.samples     = 1;
        g.color[0]    = (GpuBlend){.format = wrong == 1 ? 125 : 70, .write = 15};
        CHECK(pipeline(c, g, NULL, 0, NULL));
        drawable(&list, TEXTURE, SIDE);
        drawable(&list, OTHER + 1, wrong == 2 ? SIDE / 2 : SIDE);
        GpuPass pass = {.color[0].view = TEXTURE + 1};
        if (wrong == 2)
            pass.color[1].view = OTHER + 2;
        if (wrong == 3)
            pass.depth.view = TEXTURE + 1;
        put(&list, GPU_PASS, &pass, sizeof pass, NULL, 0);
        put(&list, GPU_USE, &(GpuUse){.id = PIPE}, sizeof(GpuUse), NULL, 0);
        put(&list, GPU_SHAPES, &(GpuShapes){.count = 3, .instances = 1}, sizeof(GpuShapes), NULL,
            0);
        run(c, &list);
        CHECK(c->lost == (wrong != 0) && g_seen.draws == (u32)(wrong == 0));
    }
    buf_free(&list);
}

/**
 * What a pass discards is cleared by a pass of its own after it; what it stores is not.
 * @return (void)
 */
static void test_discard(void) {
    Buf list = {0};
    for (int store = 0; store < 2; store++) {
        Chip* c = new_child();
        drawable(&list, TEXTURE, SIDE);
        GpuPass pass = {.color[0] = {.view = TEXTURE + 1, .load = true, .store = store}};
        put(&list, GPU_PASS, &pass, sizeof pass, NULL, 0);
        put(&list, GPU_END, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
        run(c, &list);
        CHECK(!c->lost && g_seen.passes == 2u - (u32)store && g_seen.cleared == (u32)!store);
    }
    buf_free(&list);
}

/**
 * A buffer is not copied onto the same bytes of itself.
 * @return (void)
 */
static void test_onto_itself(void) {
    Buf list = {0};
    Chip* c  = new_child();
    put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 64}, sizeof(GpuBuffer), NULL, 0);
    put(&list, GPU_BUFFER_COPY, &(GpuBuffer){.id = BUFFER, .from = BUFFER, .at = 4, .size = 32},
        sizeof(GpuBuffer), NULL, 0);
    run(c, &list);
    CHECK(c->lost && !g_seen.overlapping);
    buf_free(&list);
}

/**
 * A command with a yes or no that is neither is damaged.
 * @return (void)
 */
static void test_bools(void) {
    Buf list = {0};
    put(&list, GPU_TEXTURE_NEW, &(GpuTexture){.id = TEXTURE}, sizeof(GpuTexture), NULL, 0);
    CHECK(gpu_next((const u8*)list.p, list.n, 0, false));
    ((u8*)list.p)[offsetof(GpuTexture, writable)] = 2;
    CHECK(!gpu_next((const u8*)list.p, list.n, 0, false));
    list.n = 0;
    put(&list, GPU_PASS, &(GpuPass){0}, sizeof(GpuPass), NULL, 0);
    ((u8*)list.p)[offsetof(GpuPass, stencil.store)] = 3;
    CHECK(!gpu_next((const u8*)list.p, list.n, 0, false));
    buf_free(&list);
}

/**
 * What indirect work counts stays its own memory after a wait between passes.
 * @return (void)
 */
static void test_tally(void) {
    static const WgslDesc one = {0, WGSL_DESC_STORAGE};
    const GpuBind bind        = {.stage = GPU_STAGE_COMPUTE, .id = BUFFER, .size = 64};
    Buf work = {0}, list = {0};
    Chip* c = new_child();
    CHECK(pipeline(c, (GpuPipeline){.workgroup = {1, 1, 1}}, &one, 1, NULL));
    CHECK(vk_checker(c));
    put(&list, GPU_BUFFER_NEW, &(GpuBuffer){.id = BUFFER, .size = 64}, sizeof(GpuBuffer), NULL, 0);
    run(c, &list);
    for (int pass = 0; pass < 2; pass++) {
        put(&work, GPU_COMPUTE, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
        put(&work, GPU_USE, &(GpuUse){.id = PIPE}, sizeof(GpuUse), NULL, 0);
        put(&work, GPU_BIND, &(GpuBinds){0}, sizeof(GpuBinds), &bind, sizeof bind);
        for (int i = 0; i <= pass; i++)
            put(&work, GPU_DISPATCH, &(GpuDispatch){.indirect = BUFFER}, sizeof(GpuDispatch), NULL,
                0);
        put(&work, GPU_END, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
    }
    put(&list, GPU_WORK, &(GpuWork){0}, sizeof(GpuWork), work.p, work.n);
    run(c, &list);
    CHECK(!c->lost && g_seen.nwritten == 12);
    for (u32 i = 0; i < g_seen.nwritten; i++) {
        const VcDescriptorBufferInfo* tally = &g_seen.written[i - i % 4 + 3];
        CHECK(i % 4 == 3 || g_seen.written[i].buffer != tally->buffer ||
              g_seen.written[i].offset != tally->offset);
    }
    buf_free(&work);
    buf_free(&list);
}

/**
 * Blending that the format cannot, attributes that are not aligned or named twice, and a yes or
 * no of an attribute that is neither make no pipeline.
 * @return (void)
 */
static void test_attributes(void) {
    const WgslFetch fine = {
        .kind = WGSL_FETCH_FLOAT, .bytes = 4, .n = 2, .slot = GPU_VERTEX_SLOT, .stride = 8};
    GpuPipeline blended     = drawing();
    blended.color[0].format = 73;
    CHECK(!pipeline(new_child(), blended, NULL, 0, NULL));
    WgslFetch bad[3] = {fine, fine, fine};
    bad[0].offset    = 2;
    bad[1].stride    = 6;
    memset(&bad[2].instance, 2, 1);
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        CHECK(!pipeline(new_child(), drawing(), NULL, 0, &bad[i]));
}

/**
 * No more samplers live than the chip takes, and integers are not blitted.
 * @return (void)
 */
static void test_counts_and_blits(void) {
    Chip* c                             = new_child();
    c->limits.maxSamplerAllocationCount = 1;
    vk_sampler_new(c, &(GpuSamplerNew){.id = SAMPLER, .lod_max = 1});
    vk_sampler_new(c, &(GpuSamplerNew){.id = OTHER, .lod_max = 1});
    CHECK(c->lost && g_seen.samplers == 1);
    c        = new_child();
    Buf list = {0};
    for (u32 id = TEXTURE; id <= TEXTURE + 1; id++)
        put(&list, GPU_TEXTURE_NEW,
            &(GpuTexture){.id = id, .format = 73, .levels = 1, .w = SIDE, .h_ = SIDE, .d = 1},
            sizeof(GpuTexture), NULL, 0);
    put(&list, GPU_TEXTURE_DRAW, &(GpuCopy){.from = TEXTURE, .to = TEXTURE + 1}, sizeof(GpuCopy),
        NULL, 0);
    run(c, &list);
    CHECK(c->lost);
    buf_free(&list);
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    fake_calls();
    test_binding_kinds();
    test_changed_in_pass();
    test_queries();
    test_dispatch();
    test_states();
    test_samplers();
    test_views();
    test_numbers();
    test_view_formats();
    test_storage_views();
    test_offsets();
    test_viewport();
    test_transfers();
    test_shapes_of_images();
    test_attachments();
    test_discard();
    test_onto_itself();
    test_bools();
    test_tally();
    test_attributes();
    test_counts_and_blits();
    TEST_DONE();
}
#else
/**
 * There is no Vulkan child on this system.
 * @return (int)
 */
int main(void) { TEST_DONE(); }
#endif
