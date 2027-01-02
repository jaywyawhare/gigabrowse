#include "vk_chip.h"

/**
 * Return what is known of a format, which has the number of the standard's table of formats.
 * @param wire (u32)
 * @return (const VkFormat*) NULL: not offered here
 */
const VkFormat* vk_format(u32 wire) {
    static const VkFormat all[] = {{10, 9, 1, 1, VK_FLOATS},
                                   {12, 10, 1, 1, VK_FLOATS},
                                   {13, 13, 1, 1, VK_UINTS},
                                   {14, 14, 1, 1, VK_SINTS},
                                   {23, 74, 2, 1, VK_UINTS},
                                   {24, 75, 2, 1, VK_SINTS},
                                   {25, 76, 2, 1, VK_FLOATS},
                                   {30, 16, 2, 1, VK_FLOATS},
                                   {32, 17, 2, 1, VK_FLOATS},
                                   {33, 20, 2, 1, VK_UINTS},
                                   {34, 21, 2, 1, VK_SINTS},
                                   {53, 98, 4, 1, VK_UINTS},
                                   {54, 99, 4, 1, VK_SINTS},
                                   {55, 100, 4, 1, VK_FLOATS},
                                   {63, 81, 4, 1, VK_UINTS},
                                   {64, 82, 4, 1, VK_SINTS},
                                   {65, 83, 4, 1, VK_FLOATS},
                                   {70, 37, 4, 1, VK_FLOATS},
                                   {71, 43, 4, 1, VK_FLOATS},
                                   {72, 38, 4, 1, VK_FLOATS},
                                   {73, 41, 4, 1, VK_UINTS},
                                   {74, 42, 4, 1, VK_SINTS},
                                   {80, 44, 4, 1, VK_FLOATS},
                                   {81, 50, 4, 1, VK_FLOATS},
                                   {90, 64, 4, 1, VK_FLOATS},
                                   {91, 68, 4, 1, VK_UINTS},
                                   {92, 122, 4, 1, VK_FLOATS},
                                   {93, 123, 4, 1, VK_FLOATS},
                                   {103, 101, 8, 1, VK_UINTS},
                                   {104, 102, 8, 1, VK_SINTS},
                                   {105, 103, 8, 1, VK_FLOATS},
                                   {113, 95, 8, 1, VK_UINTS},
                                   {114, 96, 8, 1, VK_SINTS},
                                   {115, 97, 8, 1, VK_FLOATS},
                                   {123, 107, 16, 1, VK_UINTS},
                                   {124, 108, 16, 1, VK_SINTS},
                                   {125, 109, 16, 1, VK_FLOATS},
                                   {130, 133, 8, 4, VK_FLOATS},
                                   {131, 134, 8, 4, VK_FLOATS},
                                   {132, 135, 16, 4, VK_FLOATS},
                                   {133, 136, 16, 4, VK_FLOATS},
                                   {134, 137, 16, 4, VK_FLOATS},
                                   {135, 138, 16, 4, VK_FLOATS},
                                   {140, 139, 8, 4, VK_FLOATS},
                                   {141, 140, 8, 4, VK_FLOATS},
                                   {142, 141, 16, 4, VK_FLOATS},
                                   {143, 142, 16, 4, VK_FLOATS},
                                   {150, 144, 16, 4, VK_FLOATS},
                                   {151, 143, 16, 4, VK_FLOATS},
                                   {152, 145, 16, 4, VK_FLOATS},
                                   {153, 146, 16, 4, VK_FLOATS},
                                   {250, 124, 2, 1, VK_DEPTH},
                                   {252, 126, 4, 1, VK_DEPTH},
                                   {253, 127, 1, 1, VK_STENCIL},
                                   {VK_DEPTH_BOTH, 130, 4, 1, VK_BOTH},
                                   {VK_STENCILS, 130, 1, 1, VK_STENCIL}};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (all[i].wire == wire)
            return &all[i];
    return NULL;
}

/**
 * Return the parts that images of a format have.
 * @param f (const VkFormat*)
 * @return (u32)
 */
u32 vk_aspects(const VkFormat* f) {
    if (f->value == VK_BOTH || f->wire == VK_STENCILS)
        return VC_ASPECT_DEPTH | VC_ASPECT_STENCIL;
    if (f->value == VK_DEPTH)
        return VC_ASPECT_DEPTH;
    return f->value == VK_STENCIL ? VC_ASPECT_STENCIL : VC_ASPECT_COLOR;
}

/**
 * Return what images of a format of Vulkan can be used for.
 * @param c (Chip*)
 * @param format (u32)
 * @return (VcFlags)
 */
VcFlags vk_features(Chip* c, u32 format) {
    VcFormatProperties p = {0};
    vc.GetPhysicalDeviceFormatProperties(c->physical, format, &p);
    return p.optimalTilingFeatures;
}

/**
 * Give an object memory of a kind that is wanted.
 * @param c (Chip*)
 * @param need (const VcMemoryRequirements*)
 * @param want (VcFlags) properties it must have
 * @param out (VcHandle*)
 * @return (bool)
 */
bool vk_memory(Chip* c, const VcMemoryRequirements* need, VcFlags want, VcHandle* out) {
    const bool room = c->allocations < c->limits.maxMemoryAllocationCount;
    for (u32 i = 0; room && i < c->memory.memoryTypeCount; i++) {
        if (!(need->memoryTypeBits >> i & 1) ||
            (c->memory.memoryTypes[i].propertyFlags & want) != want)
            continue;
        const VcMemoryAllocateInfo info = {
            .sType = VC_S_ALLOCATE, .allocationSize = need->size, .memoryTypeIndex = i};
        if (!vc.AllocateMemory(c->device, &info, NULL, out)) {
            c->allocations++;
            return true;
        }
    }
    vk_say(c, "no memory of %llu bytes", (unsigned long long)need->size);
    c->lost = true;
    return false;
}

/**
 * Let go of a buffer and its memory.
 * @param c (Chip*)
 * @param m (VkMem*)
 * @return (void)
 */
void vk_mem_free(Chip* c, VkMem* m) {
    if (m->buffer)
        vc.DestroyBuffer(c->device, m->buffer, NULL);
    if (m->memory) {
        vc.FreeMemory(c->device, m->memory, NULL);
        c->allocations--;
    }
    *m = (VkMem){0};
}

/**
 * Make a buffer that this process sees, all zero, with room to spare behind it.
 * @param c (Chip*)
 * @param to (VkMem*)
 * @param size (u64)
 * @return (bool)
 */
bool vk_mem_new(Chip* c, VkMem* to, u64 size) {
    if (size > GPU_ROOM_MAX)
        return false;
    const u64 all                 = (size + 16 + 255) & ~(u64)255;
    const VcBufferCreateInfo info = {.sType = VC_S_BUFFER, .size = all, .usage = VC_BUFFER_USAGE};
    VcMemoryRequirements need;
    void* p = NULL;
    *to     = (VkMem){.size = size};
    if (vc.CreateBuffer(c->device, &info, NULL, &to->buffer))
        return false;
    vc.GetBufferMemoryRequirements(c->device, to->buffer, &need);
    if (!vk_memory(c, &need, VC_MEMORY_VISIBLE | VC_MEMORY_COHERENT, &to->memory) ||
        vc.BindBufferMemory(c->device, to->buffer, to->memory, 0) ||
        vc.MapMemory(c->device, to->memory, 0, all, 0, &p)) {
        vk_mem_free(c, to);
        return false;
    }
    to->p = p;
    memset(p, 0, (size_t)all);
    return true;
}

/**
 * Return the object of a number.
 * @param c (Chip*)
 * @param id (u32)
 * @param kind (VkKind)
 * @return (VkThing*) or NULL
 */
VkThing* vk_thing(Chip* c, u32 id, VkKind kind) {
    return id && id < c->things.n && c->things.p[id].kind == kind ? &c->things.p[id] : NULL;
}

/**
 * Empty the object of a number. Commands that were written may name it: those run first.
 * @param c (Chip*)
 * @param id (u32)
 * @return (void)
 */
void vk_drop(Chip* c, u32 id) {
    VkThing* t = &c->things.p[id];
    if (t->kind == VK_NONE)
        return;
    if (c->recording && !c->pass.render && !c->pass.compute)
        vk_wait(c);
    for (size_t i = 1; t->kind == VK_TEXTURE && i < c->things.n; i++)
        if (c->things.p[i].kind == VK_VIEW && c->things.p[i].v.texture == id)
            vk_drop(c, (u32)i);
    if (t->view)
        vc.DestroyImageView(c->device, t->view, NULL);
    if (t->sampler) {
        vc.DestroySampler(c->device, t->sampler, NULL);
        c->samplers--;
    }
    if (t->image)
        vc.DestroyImage(c->device, t->image, NULL);
    if (t->memory) {
        vc.FreeMemory(c->device, t->memory, NULL);
        c->allocations--;
    }
    vk_mem_free(c, &t->mem);
    vk_pipe_free(c, t->pipe);
    *t = (VkThing){0};
}

/**
 * Make room for an object, or for none: what had the number goes, and an unused one stays unused.
 * @param c (Chip*)
 * @param id (u32)
 * @param kind (VkKind)
 * @return (VkThing*) or NULL
 */
VkThing* vk_new_thing(Chip* c, u32 id, VkKind kind) {
    if (!id || id >= GPU_IDS_MAX || (kind == VK_NONE && id >= c->things.n))
        return NULL;
    while (c->things.n <= id)
        vec_push(&c->things, (VkThing){0});
    vk_drop(c, id);
    c->things.p[id].kind = kind;
    return &c->things.p[id];
}

/**
 * Make a buffer with what it begins with; the rest is zero.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
void vk_buffer_new(Chip* c, const GpuBuffer* g, const u8* data) {
    VkThing* t = vk_new_thing(c, g->id, VK_BUFFER);
    if (!t)
        return;
    if (!vk_mem_new(c, &t->mem, g->size)) {
        vk_say(c, "no memory for a buffer of %llu bytes", (unsigned long long)g->size);
        c->lost = true;
        return;
    }
    if (g->h.ndata)
        memcpy(t->mem.p, data, (size_t)MIN(g->h.ndata, g->size));
}

/**
 * Write into a buffer; behind what was written before, if that has not run yet.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param data (const u8*)
 * @return (void)
 */
void vk_buffer_put(Chip* c, const GpuBuffer* g, const u8* data) {
    const VkThing* t = vk_thing(c, g->id, VK_BUFFER);
    const u64 n      = g->h.ndata;
    if (!t || !t->mem.p || !n || g->at > t->mem.size || n > t->mem.size - g->at)
        return;
    if (!c->recording) {
        memcpy(t->mem.p + g->at, data, (size_t)n);
        return;
    }
    const VkSlice s = vk_stream(c, n);
    if (!s.p)
        return;
    memcpy(s.p, data, (size_t)n);
    vk_barrier(c);
    vc.CmdCopyBuffer(c->commands, s.buffer, t->mem.buffer, 1, &(VcBufferCopy){s.at, g->at, n});
}

/**
 * Copy from one buffer to another, or into the room of answers.
 * @param c (Chip*)
 * @param g (const GpuBuffer*)
 * @param out (bool)
 * @return (void)
 */
void vk_buffer_copy(Chip* c, const GpuBuffer* g, bool out) {
    const VkThing* from = vk_thing(c, g->from, VK_BUFFER);
    const VkThing* to   = out ? NULL : vk_thing(c, g->id, VK_BUFFER);
    const u64 room      = out ? c->out.n : to ? to->mem.size : 0;
    const u64 at        = out ? g->room : g->at;
    if (!from || !from->mem.buffer || !g->size || g->from_at > from->mem.size ||
        g->size > from->mem.size - g->from_at || at > room || g->size > room - at)
        return;
    if (from == to && at < g->from_at + g->size && g->from_at < at + g->size) {
        vk_damaged(c, "a copy onto itself");
        return;
    }
    VcBufferCopy copy = {g->from_at, at, g->size};
    VcHandle into     = out ? 0 : to->mem.buffer;
    if (out) {
        const VkSlice s = vk_stream(c, g->size);
        if (!s.p)
            return;
        into           = s.buffer;
        copy.dstOffset = s.at;
        vec_push(&c->reads, (VkRead){s.p, at, g->size});
    }
    vk_barrier(c);
    vc.CmdCopyBuffer(c->commands, from->mem.buffer, into, 1, &copy);
}

/**
 * Make a part of a buffer zero.
 * @param c (Chip*)
 * @param g (const GpuFill*)
 * @return (void)
 */
void vk_fill(Chip* c, const GpuFill* g) {
    const VkThing* t = vk_thing(c, g->id, VK_BUFFER);
    if (!t || g->at > t->mem.size || g->size > t->mem.size - g->at || (g->at | g->size) & 3) {
        vk_damaged(c, "filling what is not there");
        return;
    }
    if (!g->size)
        return;
    vk_barrier(c);
    vc.CmdFillBuffer(c->commands, t->mem.buffer, g->at, g->size, 0);
}

/**
 * Make a view of an image.
 * @param c (Chip*)
 * @param t (const VkThing*) a texture
 * @param format (u32) of Vulkan
 * @param type (u32) of view
 * @param range (VcSubresourceRange)
 * @param usage (VcFlags) what the view is for
 * @return (VcHandle) 0: it cannot be made
 */
VcHandle vk_image_view(Chip* c, const VkThing* t, u32 format, u32 type, VcSubresourceRange range,
                       VcFlags usage) {
    const VcImageViewUsageCreateInfo only = {.sType = VC_S_VIEW_USAGE, .usage = usage};
    const VcImageViewCreateInfo info      = {.sType            = VC_S_IMAGE_VIEW,
                                             .pNext            = &only,
                                             .image            = t->image,
                                             .viewType         = type,
                                             .format           = format,
                                             .subresourceRange = range};
    VcHandle view                         = 0;
    vk_ok(c, vc.CreateImageView(c->device, &info, NULL, &view), "a view cannot be made");
    return view;
}

/**
 * Return what an image of a texture is used for.
 * @param g (const GpuTexture*)
 * @param f (const VkFormat*)
 * @return (VcFlags)
 */
static VcFlags image_usage(const GpuTexture* g, const VkFormat* f) {
    const bool deep = vk_aspects(f) != VC_ASPECT_COLOR;
    VcFlags usage   = VC_IMAGE_TRANSFER_SRC | VC_IMAGE_TRANSFER_DST | VC_IMAGE_SAMPLED;
    if (g->renderable)
        usage |= deep ? VC_IMAGE_DEPTH : VC_IMAGE_COLOR;
    return usage | (g->writable ? VC_IMAGE_STORAGE : 0);
}

/**
 * Fill a level of a compressed texture with zero blocks.
 * @param c (Chip*)
 * @param t (const VkThing*)
 * @param f (const VkFormat*)
 * @param level (u32)
 * @return (void)
 */
static void zero_blocks(Chip* c, const VkThing* t, const VkFormat* f, u32 level) {
    const GpuTexture* g = &t->t;
    const u32 w = MAX(g->w >> level, 1), h = MAX(g->h_ >> level, 1);
    const u32 depth  = g->shape == GLSL_3D ? MAX(g->d >> level, 1) : 1;
    const u32 layers = chip_slices(g);
    const u64 bytes  = (u64)((w + 3) / 4) * ((h + 3) / 4) * f->bytes * depth * layers;
    const VkSlice s  = vk_stream(c, bytes);
    if (!s.p)
        return;
    memset(s.p, 0, (size_t)bytes);
    const VcBufferImageCopy copy = {.bufferOffset     = s.at,
                                    .imageSubresource = {VC_ASPECT_COLOR, level, 0, layers},
                                    .imageExtent      = {w, h, depth}};
    vc.CmdCopyBufferToImage(c->commands, s.buffer, t->image, VC_LAYOUT_GENERAL, 1, &copy);
}

/**
 * Bring a new image into the one layout that is used, and make it all zero.
 * @param c (Chip*)
 * @param t (const VkThing*)
 * @param f (const VkFormat*)
 * @return (void)
 */
static void zero_image(Chip* c, const VkThing* t, const VkFormat* f) {
    const VcSubresourceRange all       = {vk_aspects(f), 0, t->t.levels, 0, UINT32_MAX};
    const VcImageMemoryBarrier general = {.sType               = VC_S_IMAGE_BARRIER,
                                          .dstAccessMask       = VC_ACCESS_MEMORY,
                                          .newLayout           = VC_LAYOUT_GENERAL,
                                          .srcQueueFamilyIndex = UINT32_MAX,
                                          .dstQueueFamilyIndex = UINT32_MAX,
                                          .image               = t->image,
                                          .subresourceRange    = all};
    vc.CmdPipelineBarrier(vk_commands(c), VC_STAGE_ALL, VC_STAGE_ALL, 0, 0, NULL, 0, NULL, 1,
                          &general);
    const VcClearValue nothing = {0};
    if (all.aspectMask != VC_ASPECT_COLOR)
        vc.CmdClearDepthStencilImage(c->commands, t->image, VC_LAYOUT_GENERAL,
                                     &nothing.depthStencil, 1, &all);
    else if (f->block == 1)
        vc.CmdClearColorImage(c->commands, t->image, VC_LAYOUT_GENERAL, &nothing, 1, &all);
    else
        for (u32 level = 0; level < t->t.levels; level++)
            zero_blocks(c, t, f, level);
    vk_barrier(c);
}

/**
 * Tell whether the faces of cubes can be looked at in an image of a texture.
 * @param g (const GpuTexture*)
 * @return (bool)
 */
static bool cube_compatible(const GpuTexture* g) {
    return g->shape != GLSL_3D && !g->line && g->w == g->h_ && chip_slices(g) >= 6 &&
           g->samples <= 1;
}

/**
 * Tell whether a driver can make the image that is asked for.
 * @param c (Chip*)
 * @param g (const GpuTexture*)
 * @param info (const VcImageCreateInfo*)
 * @return (bool)
 */
static bool image_fits(Chip* c, const GpuTexture* g, const VcImageCreateInfo* info) {
    const u32 most = MAX(MAX(g->w, g->h_), g->shape == GLSL_3D ? g->d : 1);
    if (g->levels > 32u - (u32)__builtin_clz(most) || (g->line && (g->h_ != 1 || g->d != 1)))
        return false;
    if (g->samples > 1 && (g->levels != 1 || g->shape == GLSL_3D || g->line || g->writable))
        return false;
    VcImageFormatProperties p = {0};
    return !vc.GetPhysicalDeviceImageFormatProperties(c->physical, info->format, info->imageType, 0,
                                                      info->usage, info->flags, &p) &&
           info->extent.width <= p.maxExtent[0] && info->extent.height <= p.maxExtent[1] &&
           info->extent.depth <= p.maxExtent[2] && info->mipLevels <= p.maxMipLevels &&
           info->arrayLayers <= p.maxArrayLayers && p.sampleCounts & info->samples;
}

/**
 * Make a texture.
 * @param c (Chip*)
 * @param g (const GpuTexture*)
 * @return (void)
 */
void vk_texture_new(Chip* c, const GpuTexture* g) {
    const VkFormat* f = vk_format(g->format);
    VkThing* t        = vk_new_thing(c, g->id, VK_TEXTURE);
    if (!t || !f || !g->w || !g->h_ || !g->d || !g->levels || g->w > 16384 || g->h_ > 16384 ||
        g->d > 2048 || g->levels > GPU_LEVELS || (g->samples > 1 && g->samples != 4)) {
        vk_damaged(c, "a texture that is not possible");
        return;
    }
    t->t            = *g;
    const bool deep = g->shape == GLSL_3D;
    VcFlags flags   = g->viewed ? VC_IMAGE_MUTABLE_FORMAT : 0;
    if (cube_compatible(g))
        flags |= VC_IMAGE_CUBE_COMPATIBLE;
    if (deep && g->renderable)
        flags |= VC_IMAGE_ARRAY_COMPATIBLE;
    const VcImageCreateInfo info = {.sType       = VC_S_IMAGE,
                                    .flags       = flags,
                                    .imageType   = g->line ? 0
                                                   : deep  ? 2
                                                           : 1,
                                    .format      = f->format,
                                    .extent      = {g->w, g->h_, deep ? g->d : 1},
                                    .mipLevels   = g->levels,
                                    .arrayLayers = chip_slices(g),
                                    .samples     = MAX(g->samples, 1),
                                    .usage       = image_usage(g, f)};
    VcMemoryRequirements need;
    if (!image_fits(c, g, &info)) {
        vk_damaged(c, "a texture that the chip cannot make");
        return;
    }
    if (!vk_ok(c, vc.CreateImage(c->device, &info, NULL, &t->image), "a texture cannot be made"))
        return;
    vc.GetImageMemoryRequirements(c->device, t->image, &need);
    if (!vk_memory(c, &need, VC_MEMORY_DEVICE, &t->memory) ||
        !vk_ok(c, vc.BindImageMemory(c->device, t->image, t->memory, 0), "a texture has no memory"))
        return;
    zero_image(c, t, f);
}

/**
 * Return the part of an image that a copy is about.
 * @param f (const VkFormat*)
 * @param part (u8) 1: only the depth, 2: only the stencil of a format with both
 * @return (u32)
 */
static u32 copied_aspect(const VkFormat* f, u8 part) {
    if (part == 1)
        return VC_ASPECT_DEPTH;
    if (part == 2)
        return VC_ASPECT_STENCIL;
    return vk_aspects(f) == (VC_ASPECT_DEPTH | VC_ASPECT_STENCIL) ? VC_ASPECT_DEPTH : vk_aspects(f);
}

typedef struct Transfer {
    const VkThing* t;
    VcHandle buffer;
    u64 at, room;
    bool out;
} Transfer;

/**
 * Tell whether one side of a part of a compressed level lies on whole blocks.
 * @param at (u32)
 * @param n (u32)
 * @param block (u32)
 * @param all (u32) texels of the level on that side
 * @return (bool)
 */
static bool on_blocks(u32 at, u32 n, u32 block, u32 all) {
    return at % block == 0 && (n % block == 0 || at + n == MAX(all, 1));
}

/**
 * Tell whether a copy between a buffer and a texture can be given to the driver.
 * @param g (const GpuRegion*)
 * @param x (const Transfer*)
 * @param bytes (u32*) gets the bytes of a block in the buffer
 * @return (bool)
 */
static bool transfer_fits(const GpuRegion* g, const Transfer* x, u32* bytes) {
    const GpuTexture* t = &x->t->t;
    const VkFormat* f   = vk_format(t->format);
    if (g->part > 2 || t->samples > 1 ||
        !chip_inside(t, g->level, (u32[]){g->x, g->y, g->z}, (u32[]){g->w, g->h_, g->d}))
        return false;
    const u32 aspect = copied_aspect(f, g->part);
    if (!(vk_aspects(f) & aspect))
        return false;
    *bytes          = aspect == VC_ASPECT_STENCIL ? 1
                      : aspect == VC_ASPECT_DEPTH ? (f->format == 124 ? 2 : 4)
                                                  : f->bytes;
    const u32 align = aspect == VC_ASPECT_COLOR ? *bytes : 4;
    const u32 rows  = (g->h_ + f->block - 1) / f->block;
    const u64 last  = (u64)(g->w + f->block - 1) / f->block * *bytes;
    return on_blocks(g->x, g->w, f->block, t->w >> g->level) &&
           on_blocks(g->y, g->h_, f->block, t->h_ >> g->level) && x->at % align == 0 &&
           g->row_bytes % *bytes == 0 && g->row_bytes >= last && g->row_bytes <= INT32_MAX &&
           (g->d == 1 ||
            (g->image_bytes % align == 0 && (u64)g->image_bytes >= (u64)g->row_bytes * rows)) &&
           (u64)(g->d - 1) * g->image_bytes + (u64)(rows - 1) * g->row_bytes + last <= x->room;
}

/**
 * Write the copies between a buffer and a part of a texture, a layer at a time.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @param x (const Transfer*)
 * @return (void)
 */
static void transfer(Chip* c, const GpuRegion* g, const Transfer* x) {
    const GpuTexture* t = &x->t->t;
    const VkFormat* f   = vk_format(t->format);
    const bool deep     = t->shape == GLSL_3D;
    u32 bytes           = 0;
    if (!transfer_fits(g, x, &bytes)) {
        vk_damaged(c, "a copy that is not inside");
        return;
    }
    vk_barrier(c);
    for (u32 i = 0; i < g->d; i++) {
        const VcBufferImageCopy copy = {
            .bufferOffset     = x->at + (u64)i * g->image_bytes,
            .bufferRowLength  = g->row_bytes / bytes * f->block,
            .imageSubresource = {copied_aspect(f, g->part), g->level, deep ? 0 : g->z + i, 1},
            .imageOffset      = {(i32)g->x, (i32)g->y, deep ? (i32)(g->z + i) : 0},
            .imageExtent      = {g->w, g->h_, 1}};
        if (x->out)
            vc.CmdCopyImageToBuffer(c->commands, x->t->image, VC_LAYOUT_GENERAL, x->buffer, 1,
                                    &copy);
        else
            vc.CmdCopyBufferToImage(c->commands, x->buffer, x->t->image, VC_LAYOUT_GENERAL, 1,
                                    &copy);
    }
}

/**
 * Fill a part of a texture.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @param data (const u8*)
 * @return (void)
 */
void vk_texture_put(Chip* c, const GpuRegion* g, const u8* data) {
    const VkThing* t = vk_thing(c, g->id, VK_TEXTURE);
    if (!t || !t->image || !g->h.ndata)
        return;
    const VkSlice s = vk_stream(c, g->h.ndata);
    if (!s.p)
        return;
    memcpy(s.p, data, g->h.ndata);
    transfer(c, g, &(Transfer){t, s.buffer, s.at, g->h.ndata, false});
}

/**
 * Read a part of a texture into the room of answers.
 * @param c (Chip*)
 * @param g (const GpuRegion*)
 * @return (void)
 */
void vk_texture_read(Chip* c, const GpuRegion* g) {
    const VkThing* t = vk_thing(c, g->id, VK_TEXTURE);
    if (!t || !t->image || !g->image_bytes || g->room > c->out.n ||
        g->image_bytes > c->out.n - g->room || g->d != 1)
        return;
    const VkSlice s = vk_stream(c, g->image_bytes);
    if (!s.p)
        return;
    memset(s.p, 0, g->image_bytes);
    vec_push(&c->reads, (VkRead){s.p, g->room, g->image_bytes});
    transfer(c, g, &(Transfer){t, s.buffer, s.at, g->image_bytes, true});
}

/**
 * Copy between a buffer of the page and a texture.
 * @param c (Chip*)
 * @param g (const GpuPicture*)
 * @return (void)
 */
void vk_picture(Chip* c, const GpuPicture* g) {
    const VkThing* t = vk_thing(c, g->r.id, VK_TEXTURE);
    const VkThing* b = vk_thing(c, g->buffer, VK_BUFFER);
    if (!t || !b || !t->image || g->at > b->mem.size) {
        vk_damaged(c, "a copy of nothing");
        return;
    }
    transfer(c, &g->r, &(Transfer){t, b->mem.buffer, g->at, b->mem.size - g->at, g->out});
}

/**
 * Tell whether both parts of a copy between textures are inside them.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @param from (const VkThing**)
 * @param to (const VkThing**)
 * @return (bool)
 */
static bool both_inside(Chip* c, const GpuCopy* g, const VkThing** from, const VkThing** to) {
    const u32 a[] = {(u32)g->sx, (u32)g->sy, g->from_z}, b[] = {(u32)g->x, (u32)g->y, g->to_z};
    const u32 size[] = {g->w, g->h_, 1};
    *from            = vk_thing(c, g->from, VK_TEXTURE);
    *to              = vk_thing(c, g->to, VK_TEXTURE);
    return *from && *to && (*from)->image && (*to)->image &&
           chip_inside(&(*from)->t, g->from_level, a, size) &&
           chip_inside(&(*to)->t, g->to_level, b, size);
}

/**
 * Tell whether two formats of Vulkan are one format, read with and without the curve of sRGB.
 * @param a (u32)
 * @param b (u32)
 * @return (bool)
 */
static bool same_but_srgb(u32 a, u32 b) {
    static const u8 pairs[][2] = {{37, 43},   {44, 50},   {133, 134},
                                  {135, 136}, {137, 138}, {145, 146}};
    bool same                  = a == b;
    for (size_t i = 0; i < ARRAY_LEN(pairs); i++)
        same |= (a == pairs[i][0] && b == pairs[i][1]) || (b == pairs[i][0] && a == pairs[i][1]);
    return same;
}

/**
 * Tell whether one side of a copy between compressed textures lies on whole blocks.
 * @param from (u32)
 * @param to (u32)
 * @param n (u32)
 * @param block (u32)
 * @param a (u32) texels of the level it comes from
 * @param b (u32) texels of the level it goes to
 * @return (bool)
 */
static bool copied_blocks(u32 from, u32 to, u32 n, u32 block, u32 a, u32 b) {
    return from % block == 0 && to % block == 0 &&
           (n % block == 0 || from + n == MAX(a, 1) || to + n == MAX(b, 1));
}

/**
 * Tell whether the driver can copy between two parts of textures.
 * @param g (const GpuCopy*)
 * @param from (const VkThing*)
 * @param to (const VkThing*)
 * @return (bool)
 */
static bool copy_fits(const GpuCopy* g, const VkThing* from, const VkThing* to) {
    const VkFormat* a = vk_format(from->t.format);
    const VkFormat* b = vk_format(to->t.format);
    const bool self   = from == to && g->from_level == g->to_level &&
                        (from->t.shape == GLSL_3D || g->from_z == g->to_z);
    return same_but_srgb(a->format, b->format) &&
           MAX(from->t.samples, 1) == MAX(to->t.samples, 1) && !self &&
           copied_blocks((u32)g->sx, (u32)g->x, g->w, a->block, from->t.w >> g->from_level,
                         to->t.w >> g->to_level) &&
           copied_blocks((u32)g->sy, (u32)g->y, g->h_, a->block, from->t.h_ >> g->from_level,
                         to->t.h_ >> g->to_level);
}

/**
 * Copy between textures of the same format.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void vk_texture_copy(Chip* c, const GpuCopy* g) {
    const VkThing *from, *to;
    if (!both_inside(c, g, &from, &to))
        return;
    if (!copy_fits(g, from, to)) {
        vk_damaged(c, "textures that cannot be copied");
        return;
    }
    const VkFormat* f = vk_format(from->t.format);
    const bool a = from->t.shape == GLSL_3D, b = to->t.shape == GLSL_3D;
    const VcImageCopy copy = {
        .srcSubresource = {vk_aspects(f), g->from_level, a ? 0 : g->from_z, 1},
        .srcOffset      = {g->sx, g->sy, a ? (i32)g->from_z : 0},
        .dstSubresource = {vk_aspects(f), g->to_level, b ? 0 : g->to_z, 1},
        .dstOffset      = {g->x, g->y, b ? (i32)g->to_z : 0},
        .extent         = {g->w, g->h_, 1}};
    vk_barrier(c);
    vc.CmdCopyImage(c->commands, from->image, VC_LAYOUT_GENERAL, to->image, VC_LAYOUT_GENERAL, 1,
                    &copy);
}

/**
 * Tell whether a texture can be an end of a blit: color, not integers, one sample.
 * @param c (Chip*)
 * @param t (const VkThing*)
 * @param need (VcFlags) the blit of the format that is used
 * @return (bool)
 */
static bool blits(Chip* c, const VkThing* t, VcFlags need) {
    const VkFormat* f = vk_format(t->t.format);
    return f->value == VK_FLOATS && f->block == 1 && f->wire != VK_STENCILS && t->t.samples <= 1 &&
           vk_features(c, f->format) & need;
}

/**
 * Write the pixels of a texture into one of another format, as a canvas shows them.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void vk_texture_draw(Chip* c, const GpuCopy* g) {
    const VkThing* from = vk_thing(c, g->from, VK_TEXTURE);
    const VkThing* to   = vk_thing(c, g->to, VK_TEXTURE);
    if (!from || !to || from == to || !from->image || !to->image || from->t.w != to->t.w ||
        from->t.h_ != to->t.h_ || !blits(c, from, VC_FORMAT_BLIT_SRC) ||
        !blits(c, to, VC_FORMAT_BLIT_DST)) {
        vk_damaged(c, "a picture of nothing");
        return;
    }
    const VcImageBlit blit = {.srcSubresource = {VC_ASPECT_COLOR, 0, 0, 1},
                              .srcOffsets     = {{0}, {(i32)from->t.w, (i32)from->t.h_, 1}},
                              .dstSubresource = {VC_ASPECT_COLOR, 0, 0, 1},
                              .dstOffsets     = {{0}, {(i32)to->t.w, (i32)to->t.h_, 1}}};
    vk_barrier(c);
    vc.CmdBlitImage(c->commands, from->image, VC_LAYOUT_GENERAL, to->image, VC_LAYOUT_GENERAL, 1,
                    &blit, 0);
}

/**
 * Give the type of view of Vulkan for the type that a view is asked in, if an image of a texture
 * can be looked at that way.
 * @param type (u8)
 * @param t (const GpuTexture*)
 * @param layers (u32) of the view
 * @param out (u32*)
 * @return (bool)
 */
static bool view_type(u8 type, const GpuTexture* t, u32 layers, u32* out) {
    const bool deep = t->shape == GLSL_3D, flat = !deep && !t->line;
    *out = 0;
    switch (type) {
    case 0:
        return t->line && layers == 1;
    case 2:
    case 4:
        *out = 1;
        return flat && layers == 1;
    case 3:
        *out = 5;
        return flat;
    case 5:
        *out = 3;
        return cube_compatible(t) && layers == 6;
    case 6:
        *out = 6;
        return cube_compatible(t) && layers % 6 == 0;
    case 7:
        *out = 2;
        return deep && layers == 1;
    default:
        return false;
    }
}

/**
 * Tell whether an image of a texture can be looked at in a format.
 * @param t (const GpuTexture*)
 * @param f (const VkFormat*) of the view
 * @return (bool)
 */
static bool view_format(const GpuTexture* t, const VkFormat* f) {
    const u32 of = vk_format(t->format)->format;
    return f->format == of || (t->viewed && same_but_srgb(of, f->format));
}

/**
 * Make a view of a texture, for programs to read and write through.
 * @param c (Chip*)
 * @param g (const GpuView*)
 * @return (void)
 */
void vk_view_new(Chip* c, const GpuView* g) {
    VkThing* v        = vk_new_thing(c, g->id, VK_VIEW);
    const VkThing* t  = vk_thing(c, g->texture, VK_TEXTURE);
    const VkFormat* f = vk_format(g->format);
    u32 type          = 0;
    if (!v || !t || !t->image || !f || !g->levels || !g->layers || !view_format(&t->t, f) ||
        (u32)g->level + g->levels > t->t.levels || g->layer > chip_slices(&t->t) ||
        g->layers > chip_slices(&t->t) - g->layer || !view_type(g->type, &t->t, g->layers, &type)) {
        vk_damaged(c, "a view of nothing");
        return;
    }
    v->v             = *g;
    const u32 aspect = g->format == VK_STENCILS ? VC_ASPECT_STENCIL : copied_aspect(f, 0);
    VcFlags usage    = VC_IMAGE_SAMPLED;
    v->storage       = t->t.writable && g->levels == 1 && t->t.samples <= 1 &&
                       vk_features(c, f->format) & VC_FORMAT_STORAGE;
    if (v->storage)
        usage |= VC_IMAGE_STORAGE;
    v->view = vk_image_view(c, t, f->format, type,
                            (VcSubresourceRange){aspect, g->level, g->levels, g->layer, g->layers},
                            usage);
}

/**
 * Make a sampler.
 * @param c (Chip*)
 * @param g (const GpuSamplerNew*)
 * @return (void)
 */
void vk_sampler_new(Chip* c, const GpuSamplerNew* g) {
    static const u8 wraps[] = {2, 2, 0, 1};
    VkThing* s              = vk_new_thing(c, g->id, VK_SAMPLER);
    if (!s)
        return;
    if (g->compare > 8 || !(g->lod_min >= 0 && g->lod_max >= g->lod_min) ||
        !__builtin_isfinite(g->lod_min) || c->samplers >= c->limits.maxSamplerAllocationCount) {
        vk_damaged(c, "a sampler that is not possible");
        return;
    }
    const f32 most = MIN((f32)CLAMP(g->anisotropy, 1, 16), c->limits.maxSamplerAnisotropy);
    const VcSamplerCreateInfo info = {.sType            = VC_S_SAMPLER,
                                      .magFilter        = g->mag != 0,
                                      .minFilter        = g->min != 0,
                                      .mipmapMode       = g->mip == 2,
                                      .addressModeU     = wraps[g->wrap[0] & 3],
                                      .addressModeV     = wraps[g->wrap[1] & 3],
                                      .addressModeW     = wraps[g->wrap[2] & 3],
                                      .anisotropyEnable = most > 1,
                                      .maxAnisotropy    = most,
                                      .compareEnable    = g->compare != 0,
                                      .compareOp        = g->compare ? g->compare - 1u : 0,
                                      .minLod           = g->lod_min,
                                      .maxLod           = g->lod_max};
    if (vk_ok(c, vc.CreateSampler(c->device, &info, NULL, &s->sampler), "a sampler cannot be made"))
        c->samplers++;
}
