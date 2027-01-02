#include "vk_chip.h"
#include <dlfcn.h>
#include <stdarg.h>

Vc vc;

static VcResult (*g_create_instance)(const VcInstanceCreateInfo*, const void*, VcInstance*);
static void* (*g_lookup)(VcInstance, const char*);
static Chip g_chip;

/**
 * Load the loader of Vulkan, which finds the driver of the chip.
 * @return (bool)
 */
bool vk_load(void) {
    static const char* const names[] = {"libvulkan.so.1", "libvulkan.so", NULL};
    void* lib                        = NULL;
    for (size_t i = 0; !lib && names[i]; i++)
        lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (lib)
        *(void**)&g_lookup = dlsym(lib, "vkGetInstanceProcAddr");
    if (g_lookup)
        *(void**)&g_create_instance = g_lookup(NULL, "vkCreateInstance");
    return g_create_instance != NULL;
}

/**
 * Load every call that is used, by way of an instance.
 * @param instance (VcInstance)
 * @return (bool)
 */
static bool load_calls(VcInstance instance) {
    bool all = true;
#define VC_LOAD(gives, name, takes)                                                                \
    *(void**)&vc.name = g_lookup(instance, "vk" #name);                                            \
    all &= vc.name != NULL;
    VC_CALLS(VC_LOAD)
#undef VC_LOAD
    return all;
}

/**
 * Note something for the log of the browser.
 * @param c (Chip*)
 * @param fmt (const char*)
 * @return (void)
 */
void vk_say(Chip* c, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    gpu_note(&c->say, fmt, ap);
    va_end(ap);
}

/**
 * Tell whether a call of Vulkan went well; one that did not ends the work.
 * @param c (Chip*)
 * @param r (VcResult)
 * @param what (const char*)
 * @return (bool)
 */
bool vk_ok(Chip* c, VcResult r, const char* what) {
    if (!r)
        return true;
    vk_say(c, "%s: Vulkan says %d", what, r);
    c->lost = true;
    return false;
}

/**
 * Give up because a command cannot be right: the browser's side checks all that pages can do.
 * @param c (Chip*)
 * @param what (const char*)
 * @return (void)
 */
void vk_damaged(Chip* c, const char* what) {
    vk_say(c, "damaged work: %s", what);
    c->lost = true;
}

/**
 * Tell whether a chip has what WebGPU needs of it.
 * @param d (VcPhysicalDevice)
 * @param on (VcFeatures2*) gets the ones to switch on
 * @param on12 (VcFeatures12*)
 * @param on13 (VcFeatures13*)
 * @return (bool)
 */
static bool has_features(VcPhysicalDevice d, VcFeatures2* on, VcFeatures12* on12,
                         VcFeatures13* on13) {
    VcFeatures13 has13 = {.sType = VC_S_FEATURES_1_3};
    VcFeatures12 has12 = {.sType = VC_S_FEATURES_1_2, .pNext = &has13};
    VcFeatures2 has    = {.sType = VC_S_FEATURES_2, .pNext = &has12};
    vc.GetPhysicalDeviceFeatures2(d, &has);
    const VcPhysicalDeviceFeatures* f = &has.features;
#define NEED(name) ((on->features.name = 1), f->name != 0)
    bool ok = NEED(robustBufferAccess) && NEED(fullDrawIndexUint32) && NEED(imageCubeArray) &&
              NEED(independentBlend) && NEED(sampleRateShading) && NEED(dualSrcBlend) &&
              NEED(drawIndirectFirstInstance) && NEED(depthClamp) && NEED(depthBiasClamp) &&
              NEED(samplerAnisotropy) && NEED(textureCompressionBC) &&
              NEED(fragmentStoresAndAtomics) && NEED(vertexPipelineStoresAndAtomics) &&
              NEED(shaderStorageImageExtendedFormats) && NEED(shaderClipDistance);
#undef NEED
    static const u8 wanted13[] = {VC_13_ROBUST_IMAGE_ACCESS, VC_13_DEMOTE, VC_13_DYNAMIC_RENDERING,
                                  VC_13_ZERO_WORKGROUP};
    for (size_t i = 0; i < ARRAY_LEN(wanted13); i++) {
        ok &= has13.on[wanted13[i]] != 0;
        on13->on[wanted13[i]] = 1;
    }
    on12->on[VC_12_SCALAR_BLOCK_LAYOUT] = 1;
    return ok && has12.on[VC_12_SCALAR_BLOCK_LAYOUT];
}

/**
 * Tell whether the limits of a chip are at least those that every page is told.
 * @param l (const VcPhysicalDeviceLimits*)
 * @return (bool)
 */
static bool large_enough(const VcPhysicalDeviceLimits* l) {
    return l->maxImageDimension1D >= 16384 && l->maxImageDimension2D >= 16384 &&
           l->maxImageDimension3D >= 2048 && l->maxImageArrayLayers >= 2048 &&
           l->maxColorAttachments >= 8 && l->maxComputeWorkGroupInvocations >= 1024 &&
           l->maxComputeWorkGroupSize[0] >= 1024 && l->maxComputeWorkGroupSize[1] >= 1024 &&
           l->maxComputeWorkGroupSize[2] >= 64 && l->maxComputeSharedMemorySize >= 32768 &&
           l->maxPerStageDescriptorStorageBuffers >= 14 &&
           l->maxPerStageDescriptorUniformBuffers >= 12 &&
           l->maxPerStageDescriptorSampledImages >= 16 &&
           l->maxPerStageDescriptorStorageImages >= 8 && l->maxPerStageDescriptorSamplers >= 16 &&
           l->maxVertexInputBindings >= 8 && l->maxVertexInputAttributes >= 16 &&
           l->maxVertexInputBindingStride >= 2048 && l->maxUniformBufferRange >= 65536 &&
           l->maxStorageBufferRange >= 1u << 27 && l->maxClipDistances >= 8 &&
           l->maxFragmentDualSrcAttachments >= 1 && l->maxDrawIndirectCount >= 1 &&
           l->minStorageBufferOffsetAlignment <= 256 && l->minUniformBufferOffsetAlignment <= 256;
}

/**
 * Tell whether the formats that not every driver has are there.
 * @param d (VcPhysicalDevice)
 * @return (bool)
 */
static bool has_formats(VcPhysicalDevice d) {
    static const u32 depth[] = {127, 130};
    bool ok                  = true;
    for (size_t i = 0; i < ARRAY_LEN(depth); i++) {
        VcFormatProperties p;
        vc.GetPhysicalDeviceFormatProperties(d, depth[i], &p);
        ok &= (p.optimalTilingFeatures & (VC_FORMAT_DEPTH | VC_FORMAT_SAMPLED)) ==
              (VC_FORMAT_DEPTH | VC_FORMAT_SAMPLED);
    }
    return ok;
}

/**
 * Return a queue family that draws and computes, or -1.
 * @param d (VcPhysicalDevice)
 * @return (int)
 */
static int queue_family(VcPhysicalDevice d) {
    VcQueueFamilyProperties all[16];
    u32 n = ARRAY_LEN(all);
    vc.GetPhysicalDeviceQueueFamilyProperties(d, &n, all);
    const VcFlags both = VC_QUEUE_GRAPHICS | VC_QUEUE_COMPUTE;
    for (u32 i = 0; i < n; i++)
        if ((all[i].queueFlags & both) == both)
            return (int)i;
    return -1;
}

/**
 * Make a device of a chip if it can do WebGPU. A driver that draws on the processor makes code
 * while it runs, which the sandbox does not allow.
 * @param c (Chip*)
 * @param d (VcPhysicalDevice)
 * @return (bool)
 */
static bool try_device(Chip* c, VcPhysicalDevice d) {
    VcPhysicalDeviceProperties props;
    vc.GetPhysicalDeviceProperties(d, &props);
    VcFeatures13 on13 = {.sType = VC_S_FEATURES_1_3};
    VcFeatures12 on12 = {.sType = VC_S_FEATURES_1_2, .pNext = &on13};
    VcFeatures2 on    = {.sType = VC_S_FEATURES_2, .pNext = &on12};
    const int family  = queue_family(d);
    if (props.apiVersion < VC_API_1_3 || props.deviceType == VC_DEVICE_CPU || family < 0 ||
        !large_enough(&props.limits) || !has_features(d, &on, &on12, &on13) || !has_formats(d))
        return false;
    const f32 priority                  = 0.5f;
    const VcDeviceQueueCreateInfo queue = {.sType            = VC_S_QUEUE,
                                           .queueFamilyIndex = (u32)family,
                                           .queueCount       = 1,
                                           .pQueuePriorities = &priority};
    const VcDeviceCreateInfo info       = {
        .sType = VC_S_DEVICE, .pNext = &on, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue};
    if (vc.CreateDevice(d, &info, NULL, &c->device))
        return false;
    c->physical = d;
    c->limits   = props.limits;
    vc.GetDeviceQueue(c->device, (u32)family, 0, &c->queue);
    vc.GetPhysicalDeviceMemoryProperties(d, &c->memory);
    const VcCommandPoolCreateInfo pool = {
        .sType = VC_S_COMMAND_POOL, .flags = 2, .queueFamilyIndex = (u32)family};
    const VcFenceCreateInfo fence = {.sType = VC_S_FENCE};
    if (vc.CreateCommandPool(c->device, &pool, NULL, &c->command_pool) ||
        vc.CreateFence(c->device, &fence, NULL, &c->fence))
        return false;
    const VcCommandBufferAllocateInfo buffer = {
        .sType = VC_S_COMMAND_ALLOCATE, .commandPool = c->command_pool, .commandBufferCount = 1};
    return !vc.AllocateCommandBuffers(c->device, &buffer, &c->commands);
}

/**
 * Open the chip: an integrated one first, which takes less power.
 * @param c (Chip*)
 * @return (bool) false: there is no chip that can do WebGPU
 */
bool vk_open(Chip* c) {
    const VcApplicationInfo app     = {.sType = VC_S_APPLICATION_INFO, .apiVersion = VC_API_1_3};
    const VcInstanceCreateInfo info = {.sType = VC_S_INSTANCE, .pApplicationInfo = &app};
    VcPhysicalDevice all[8];
    u32 n = ARRAY_LEN(all);
    if (!vk_load() || g_create_instance(&info, NULL, &c->instance) || !load_calls(c->instance) ||
        vc.EnumeratePhysicalDevices(c->instance, &n, all) < 0)
        return false;
    for (int turn = 0; turn < 2; turn++)
        for (u32 i = 0; i < n; i++) {
            VcPhysicalDeviceProperties props;
            vc.GetPhysicalDeviceProperties(all[i], &props);
            if ((props.deviceType == VC_DEVICE_INTEGRATED) == !turn && try_device(c, all[i]))
                return true;
        }
    return false;
}

/**
 * Return the list that commands are written into.
 * @param c (Chip*)
 * @return (VcCommandBuffer)
 */
VcCommandBuffer vk_commands(Chip* c) {
    if (!c->recording) {
        const VcCommandBufferBeginInfo begin = {.sType = VC_S_COMMAND_BEGIN, .flags = 1};
        vk_ok(c, vc.BeginCommandBuffer(c->commands, &begin), "no commands can be written");
        c->recording = true;
    }
    return c->commands;
}

/**
 * Have all that was written before end before what is written next begins.
 * @param c (Chip*)
 * @return (void)
 */
void vk_barrier(Chip* c) {
    const VcMemoryBarrier all = {.sType         = VC_S_MEMORY_BARRIER,
                                 .srcAccessMask = VC_ACCESS_MEMORY,
                                 .dstAccessMask = VC_ACCESS_MEMORY | VC_ACCESS_HOST_READ};
    vc.CmdPipelineBarrier(vk_commands(c), VC_STAGE_ALL, VC_STAGE_ALL | VC_STAGE_HOST, 0, 1, &all, 0,
                          NULL, 0, NULL);
}

/**
 * Let go of what was only for the commands that have run, and hand out what they read.
 * @param c (Chip*)
 * @return (void)
 */
static void collect(Chip* c) {
    for (size_t i = 0; i < c->reads.n; i++)
        memcpy(c->out.p + c->reads.p[i].to, c->reads.p[i].from, (size_t)c->reads.p[i].n);
    c->reads.n = 0;
    for (size_t i = 0; i < c->temps.n; i++) {
        VkTemp* t = &c->temps.p[i];
        vk_mem_free(c, &t->mem);
        if (t->view)
            vc.DestroyImageView(c->device, t->view, NULL);
        if (t->queries)
            vc.DestroyQueryPool(c->device, t->queries, NULL);
    }
    c->temps.n = 0;
    for (u32 i = 0; i < c->pools.n; i++)
        vc.ResetDescriptorPool(c->device, c->pools.p[i], 0);
    c->pool = c->piece = 0;
    c->piece_used      = 0;
    c->dirty_set       = true;
}

/**
 * Give the chip what was written.
 * @param ud (void*) Chip
 * @return (void*) NULL: nothing was written
 */
static void* timed_commit(void* ud) {
    Chip* c = ud;
    if (!c->recording || c->lost)
        return NULL;
    vk_pass_end(c);
    vk_barrier(c);
    c->recording              = false;
    const VcSubmitInfo submit = {
        .sType = VC_S_SUBMIT, .commandBufferCount = 1, .pCommandBuffers = &c->commands};
    if (!vk_ok(c, vc.EndCommandBuffer(c->commands), "the commands cannot be ended") ||
        !vk_ok(c, vc.QueueSubmit(c->queue, 1, &submit, c->fence), "the chip takes no work"))
        return NULL;
    return c;
}

/**
 * Ask whether the chip has ended the work.
 * @param ud (void*) Chip
 * @param piece (void*)
 * @return (GpuPiece)
 */
static GpuPiece timed_look(void* ud, void* piece) {
    Chip* c          = ud;
    const VcResult r = vc.WaitForFences(c->device, 1, &c->fence, 1, 1000000);
    if (r == VC_TIMEOUT)
        return GPU_PIECE_RUNS;
    if (!vk_ok(c, r, "the chip stopped") ||
        !vk_ok(c, vc.ResetFences(c->device, 1, &c->fence), "the chip stopped"))
        return GPU_PIECE_FAILED;
    collect(c);
    return GPU_PIECE_DONE;
}

/**
 * Return the time for a budget.
 * @param ud (void*)
 * @return (f64) ms
 */
static f64 timed_now(void* ud) { return now_ms(); }

/**
 * Tell the browser that this process still works while the chip does.
 * @param ud (void*) Chip
 * @return (void)
 */
static void timed_nap(void* ud) {
    Chip* c = ud;
    gpu_alive(c->channel, &c->told);
}

/**
 * Run what was written and wait for it, no longer than it may take.
 * @param c (Chip*)
 * @return (void)
 */
void vk_wait(Chip* c) {
    const GpuTimed timed = {c, timed_now, timed_commit, timed_look, timed_nap};
    GpuBudget own;
    GpuBudget* b = c->budget;
    if (!b) {
        gpu_budget_start(&own, &timed, c->most_ms);
        b = &own;
    }
    if (!gpu_budget_piece(b) && b->late) {
        vk_say(c, "a submission took too long");
        c->lost = c->slow = true;
    }
}

/**
 * Return n bytes that are the chip's until the commands have run.
 * @param c (Chip*)
 * @param n (u64)
 * @return (VkSlice) p NULL: there is no memory
 */
VkSlice vk_stream(Chip* c, u64 n) {
    const u64 step = (n + 255) & ~(u64)255;
    if (step > VK_STREAM_PIECE / 4) {
        VkTemp t = {0};
        if (!vk_mem_new(c, &t.mem, step))
            return (VkSlice){0};
        vec_push(&c->temps, t);
        return (VkSlice){t.mem.buffer, 0, t.mem.p};
    }
    if (c->piece_used + step > VK_STREAM_PIECE) {
        c->piece++;
        c->piece_used = 0;
    }
    if (c->piece >= c->stream.n) {
        VkMem m = {0};
        if (!vk_mem_new(c, &m, VK_STREAM_PIECE))
            return (VkSlice){0};
        vec_push(&c->stream, m);
        c->piece = (u32)c->stream.n - 1;
    }
    const VkMem* m  = &c->stream.p[c->piece];
    const VkSlice s = {m->buffer, c->piece_used, m->p + c->piece_used};
    c->piece_used += step;
    return s;
}

/**
 * Tell whether a pipeline can be used.
 * @param c (Chip*)
 * @param g (const GpuStatus*)
 * @return (void)
 */
static void status(Chip* c, const GpuStatus* g) {
    const VkThing* t = vk_thing(c, g->id, VK_PIPELINE);
    const u32 ok     = t && t->pipe && t->pipe->pipeline;
    ipc_shm_write(&c->out, g->room, &ok, sizeof ok);
}

/**
 * Do a command that the browser may send at any time, or else inside a submission.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (bool) false: it is one of a pass
 */
static bool resource_command(Chip* c, const GpuHead* h, const u8* data) {
    const void* g = h;
    switch ((GpuOp)h->op) {
    case GPU_BUFFER_NEW:
        vk_buffer_new(c, g, data);
        break;
    case GPU_BUFFER_PUT:
        vk_buffer_put(c, g, data);
        break;
    case GPU_BUFFER_COPY:
    case GPU_BUFFER_READ:
        vk_buffer_copy(c, g, h->op == GPU_BUFFER_READ);
        break;
    case GPU_FREE:
        vk_new_thing(c, ((const GpuFree*)g)->id, VK_NONE);
        break;
    case GPU_TEXTURE_NEW:
        vk_texture_new(c, g);
        break;
    case GPU_TEXTURE_PUT:
        vk_texture_put(c, g, data);
        break;
    case GPU_TEXTURE_READ:
        vk_texture_read(c, g);
        break;
    case GPU_TEXTURE_COPY:
        vk_texture_copy(c, g);
        break;
    case GPU_TEXTURE_DRAW:
        vk_texture_draw(c, g);
        break;
    case GPU_PICTURE:
        vk_picture(c, g);
        break;
    case GPU_FILL:
        vk_fill(c, g);
        break;
    case GPU_VIEW_NEW:
        vk_view_new(c, g);
        break;
    case GPU_SAMPLER_NEW:
        vk_sampler_new(c, g);
        break;
    case GPU_STATUS:
        status(c, g);
        break;
    case GPU_PIPELINE_NEW:
        gpu_alive(c->channel, &c->told);
        vk_pipeline_new(c, g, data);
        break;
    default:
        return false;
    }
    return true;
}

/**
 * Do a command of a pass.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (void)
 */
static void pass_command(Chip* c, const GpuHead* h, const u8* data) {
    const void* g = h;
    switch ((GpuOp)h->op) {
    case GPU_PASS:
        vk_pass_begin(c, g);
        break;
    case GPU_COMPUTE:
        vk_compute_begin(c);
        break;
    case GPU_END:
        vk_pass_end(c);
        break;
    case GPU_STATE:
        vk_state(c, g);
        break;
    case GPU_USE:
        vk_use(c, ((const GpuUse*)g)->id);
        break;
    case GPU_BIND:
        for (size_t i = 0; i < h->ndata / sizeof(GpuBind) && !c->lost; i++)
            vk_bind(c, (const GpuBind*)(const void*)data + i);
        break;
    case GPU_SHAPES:
        vk_shapes(c, g);
        break;
    case GPU_DISPATCH:
        vk_dispatch(c, g);
        break;
    default:
        vk_say(c, "command %u", h->op);
        vk_damaged(c, "a command that this chip does not know");
        break;
    }
}

static void run_commands(Chip* c, const u8* p, u64 bytes, bool inside);

/**
 * Start to count work anew, while the chip does none.
 * @param c (Chip*)
 * @return (void)
 */
static void new_count(Chip* c) {
    c->spent = 0;
    if (c->tally.p)
        memset(c->tally.p, 0, 4);
}

/**
 * Do the commands of one submit, and wait after each of its passes.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (void)
 */
static void run_work(Chip* c, const GpuHead* h, const u8* data) {
    const GpuTimed timed = {c, timed_now, timed_commit, timed_look, timed_nap};
    GpuBudget budget;
    vk_wait(c);
    gpu_budget_start(&budget, &timed, c->most_ms);
    c->budget = &budget;
    new_count(c);
    run_commands(c, data, h->ndata, true);
    if (!c->lost)
        vk_wait(c);
    c->budget = NULL;
}

/**
 * Tell whether a command may come while a pass is open: any other could replace or destroy what the
 * pass was told to use, or write where Vulkan allows only drawing.
 * @param op (u32)
 * @return (bool)
 */
static bool of_a_pass(u32 op) {
    return op == GPU_PASS || op == GPU_COMPUTE || op == GPU_END || op == GPU_STATE ||
           op == GPU_USE || op == GPU_BIND || op == GPU_SHAPES || op == GPU_DISPATCH;
}

/**
 * Do one command.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @param next (const u8*) the commands after it
 * @param end (const u8*)
 * @return (void)
 */
static void perform(Chip* c, const GpuHead* h, const u8* data, const u8* next, const u8* end) {
    c->ahead     = next;
    c->ahead_end = end;
    if (h->op == GPU_LIMIT) {
        const GpuLimit* g = (const void*)h;
        c->most_draw      = MIN(c->most_draw, g->draw);
        c->most_submit    = MIN(c->most_submit, g->submit);
        if (g->ms)
            c->most_ms = MIN(c->most_ms, (f64)g->ms);
    } else if (h->op == GPU_WORK) {
        run_work(c, h, data);
    } else if ((c->pass.render || c->pass.compute) && !of_a_pass(h->op)) {
        vk_damaged(c, "a command that a pass cannot have");
    } else if (!resource_command(c, h, data)) {
        pass_command(c, h, data);
    }
    if (c->budget && h->op == GPU_END && next < end && !c->lost) {
        vk_wait(c);
        new_count(c);
    }
}

/**
 * Do commands that lie one after the other.
 * @param c (Chip*)
 * @param p (const u8*)
 * @param bytes (u64)
 * @param inside (bool) they are inside another one
 * @return (void)
 */
static void run_commands(Chip* c, const u8* p, u64 bytes, bool inside) {
    for (u64 at = 0; at + sizeof(GpuHead) <= bytes && !c->lost;) {
        const GpuHead* h = gpu_next(p, bytes, at, inside);
        if (!h) {
            vk_damaged(c, "a command of no size");
            break;
        }
        at += h->bytes;
        perform(c, h, (const u8*)h + h->fixed, p + at, p + bytes);
    }
}

/**
 * Take the room for work or for answers.
 * @param ud (void*) Chip
 * @param m (const GpuRoom*)
 * @return (void)
 */
static void take_room(void* ud, const GpuRoom* m) {
    Chip* c   = ud;
    IpcShm* s = m->out ? &c->out : &c->in;
    if (c->lost)
        return;
    ipc_shm_free(s);
    if (!ipc_shm_open(s, &m->memory, m->out)) {
        vk_say(c, "no room for %s", m->out ? "answers" : "work");
        c->lost = true;
    }
}

/**
 * Do a batch of commands and say how it went.
 * @param ud (void*) Chip
 * @param run (const GpuRun*)
 * @param done (GpuDone*)
 * @return (void)
 */
static void batch(void* ud, const GpuRun* run, GpuDone* done) {
    Chip* c = ud;
    c->told = now_ms();
    if (!c->lost) {
        const size_t n = (size_t)MIN(run->bytes, c->in.n);
        c->own.n       = 0;
        buf_put(&c->own, c->in.p, n);
        run_commands(c, (const u8*)c->own.p, n, false);
    }
    if (!c->lost)
        vk_wait(c);
    *done = (GpuDone){.lost = c->lost, .slow = c->slow, .say = buf_str(&c->say)};
}

/**
 * Open the chip before the sandbox closes; drivers are told to write no files, and the loader to
 * load no layers, which look for a desktop.
 * @return (void)
 */
void webgpu_before(void) {
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    setenv("VK_LOADER_LAYERS_DISABLE", "~all~", 1);
    setenv("NODEVICE_SELECT", "1", 1);
    g_chip.ready = vk_open(&g_chip);
}

/**
 * Compile a program, take memory and give the chip work, all inside the sandbox: a driver that
 * needs more than it allows ends this process here, and the page is told there is no adapter.
 * @param c (Chip*)
 * @return (bool)
 */
static bool try_out(Chip* c) {
    if (!vk_checker(c) || !vk_stream(c, 4).p)
        return false;
    vk_barrier(c);
    vk_wait(c);
    return !c->lost;
}

/**
 * Do what the browser asks for WebGPU until it goes away.
 * @param channel (IpcChannel*)
 * @return (void)
 */
void webgpu_run(IpcChannel* channel) {
    Chip* c        = &g_chip;
    c->channel     = channel;
    c->most_draw   = DRAW_WORK_MAX;
    c->most_submit = SUBMIT_WORK_MAX;
    c->most_ms     = SUBMIT_MS_MAX;
    c->in.peer     = IPC_NO_HANDLE;
    c->out.peer    = IPC_NO_HANDLE;
    c->lost        = !c->ready || !try_out(c);
    if (c->lost)
        vk_say(c, "there is no chip for WebGPU");
    gpu_serve(channel, &(GpuDriver){c, take_room, batch, &c->say});
}
