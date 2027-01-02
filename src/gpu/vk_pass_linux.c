#include "vk_chip.h"

enum { CHECK_INDEXED = 5, CHECK_PLAIN = 4, CHECK_WORKGROUPS = 3, CHECK_BYTES = 20 };

/**
 * Return a set with the bindings of a pipeline, new from a pool.
 * @param c (Chip*)
 * @param layout (VcHandle)
 * @return (VcHandle) 0: none can be had
 */
static VcHandle new_set(Chip* c, VcHandle layout) {
    static const VcDescriptorPoolSize sizes[] = {{VC_DESCRIPTOR_UNIFORM_BUFFER, 1024},
                                                 {VC_DESCRIPTOR_STORAGE_BUFFER, 1024},
                                                 {VC_DESCRIPTOR_SAMPLED_IMAGE, 1024},
                                                 {VC_DESCRIPTOR_STORAGE_IMAGE, 512},
                                                 {VC_DESCRIPTOR_SAMPLER, 1024}};
    for (; c->pool < VK_POOLS_MAX; c->pool++) {
        if (c->pool == c->pools.n) {
            const VcDescriptorPoolCreateInfo info = {.sType         = VC_S_DESCRIPTOR_POOL,
                                                     .maxSets       = 256,
                                                     .poolSizeCount = ARRAY_LEN(sizes),
                                                     .pPoolSizes    = sizes};
            VcHandle pool                         = 0;
            if (vc.CreateDescriptorPool(c->device, &info, NULL, &pool))
                break;
            vec_push(&c->pools, pool);
        }
        const VcDescriptorSetAllocateInfo info = {.sType              = VC_S_SET_ALLOCATE,
                                                  .descriptorPool     = c->pools.p[c->pool],
                                                  .descriptorSetCount = 1,
                                                  .pSetLayouts        = &layout};
        VcHandle set                           = 0;
        const VcResult r                       = vc.AllocateDescriptorSets(c->device, &info, &set);
        if (!r)
            return set;
        if (r != VC_POOL_EXHAUSTED && r != VC_POOL_FRAGMENTED)
            break;
    }
    vk_say(c, "no room for bindings");
    c->lost = true;
    return 0;
}

/**
 * Tell whether a part of a buffer can be bound as a program declares it.
 * @param c (const Chip*)
 * @param uniform (bool)
 * @param b (const VkBound*)
 * @param size (u64) of the buffer
 * @return (bool)
 */
static bool bound_range(const Chip* c, bool uniform, const VkBound* b, u64 size) {
    const VcPhysicalDeviceLimits* l = &c->limits;
    const u64 align =
        uniform ? l->minUniformBufferOffsetAlignment : l->minStorageBufferOffsetAlignment;
    const u64 most = uniform ? l->maxUniformBufferRange : l->maxStorageBufferRange;
    return b->size && b->size <= most && b->at % align == 0 && b->at <= size &&
           b->size <= size - b->at;
}

/**
 * Fill in what one binding of a set points to, from what was bound last.
 * @param c (Chip*)
 * @param d (WgslDesc)
 * @param buffer (VcDescriptorBufferInfo*)
 * @param image (VcDescriptorImageInfo*)
 * @return (bool)
 */
static bool bound_to(Chip* c, WgslDesc d, VcDescriptorBufferInfo* buffer,
                     VcDescriptorImageInfo* image) {
    const u32 stage = c->pass.compute ? GPU_STAGE_COMPUTE : d.binding / WGSL_VK_STAGE;
    const u32 local = d.binding % WGSL_VK_STAGE;
    const u32 kind  = local >= WGSL_VK_SAMPLER   ? GPU_BIND_SAMPLER
                      : local >= WGSL_VK_TEXTURE ? GPU_BIND_TEXTURE
                                                 : GPU_BIND_BUFFER;
    const u32 slot  = local - (kind == GPU_BIND_SAMPLER   ? WGSL_VK_SAMPLER
                               : kind == GPU_BIND_TEXTURE ? WGSL_VK_TEXTURE
                                                          : 0);
    if (slot >= VK_SLOTS)
        return false;
    const VkBound* b = &c->bound[stage][kind][slot];
    if (kind == GPU_BIND_BUFFER) {
        const VkThing* t = vk_thing(c, b->id, VK_BUFFER);
        if (!t || !bound_range(c, d.kind == WGSL_DESC_UNIFORM, b, t->mem.size))
            return false;
        *buffer = (VcDescriptorBufferInfo){t->mem.buffer, b->at, b->size};
        return true;
    }
    const VkThing* t = vk_thing(c, b->id, kind == GPU_BIND_TEXTURE ? VK_VIEW : VK_SAMPLER);
    if (!t || (d.kind == WGSL_DESC_IMAGE && !t->storage))
        return false;
    *image =
        (VcDescriptorImageInfo){.sampler     = t->sampler,
                                .imageView   = t->view,
                                .imageLayout = kind == GPU_BIND_TEXTURE ? VC_LAYOUT_GENERAL : 0};
    return true;
}

/**
 * Write a new set for the pipeline and use it.
 * @param c (Chip*)
 * @param p (const VkPipe*)
 * @return (bool) false: something is not bound
 */
static bool use_bindings(Chip* c, const VkPipe* p) {
    VcWriteDescriptorSet writes[2 * WGSL_DESCS];
    VcDescriptorBufferInfo buffers[2 * WGSL_DESCS];
    VcDescriptorImageInfo images[2 * WGSL_DESCS];
    if (!p->ndesc)
        return true;
    const VcHandle set = new_set(c, p->set_layout);
    if (!set)
        return false;
    for (u32 i = 0; i < p->ndesc; i++) {
        const WgslDesc d        = p->desc[i];
        static const u8 types[] = {VC_DESCRIPTOR_UNIFORM_BUFFER, VC_DESCRIPTOR_STORAGE_BUFFER,
                                   VC_DESCRIPTOR_SAMPLED_IMAGE, VC_DESCRIPTOR_STORAGE_IMAGE,
                                   VC_DESCRIPTOR_SAMPLER};
        writes[i]               = (VcWriteDescriptorSet){.sType           = VC_S_WRITE_SET,
                                                         .dstSet          = set,
                                                         .dstBinding      = d.binding,
                                                         .descriptorCount = 1,
                                                         .descriptorType  = types[d.kind],
                                                         .pImageInfo      = &images[i],
                                                         .pBufferInfo     = &buffers[i]};
        if (!bound_to(c, d, &buffers[i], &images[i])) {
            vk_damaged(c, "a program without one of its bindings");
            return false;
        }
    }
    vc.UpdateDescriptorSets(c->device, p->ndesc, writes, 0, NULL);
    vc.CmdBindDescriptorSets(c->commands, c->pass.compute ? VC_BIND_COMPUTE : VC_BIND_GRAPHICS,
                             p->layout, 0, 1, &set, 0, NULL);
    return true;
}

/**
 * Append the check of some numbers, which runs before what uses them.
 * @param c (Chip*)
 * @param from (u32) buffer
 * @param at (u64)
 * @param n (u32) CHECK_INDEXED, CHECK_PLAIN or CHECK_WORKGROUPS
 * @param most (u32) indices there are, or workgroups there may be on a side
 * @param each (u32) invocations of one workgroup, else 1
 * @return (VkSlice) where the numbers are then
 */
static VkSlice check_numbers(Chip* c, u32 from, u64 at, u32 n, u32 most, u32 each) {
    const VkThing* b = vk_thing(c, from, VK_BUFFER);
    if (!b || at & 3 || at > b->mem.size || n * 4ull > b->mem.size - at) {
        vk_damaged(c, "numbers that are not there");
        return (VkSlice){0};
    }
    const VkSlice to     = vk_stream(c, CHECK_BYTES);
    const VkSlice params = vk_stream(c, 24);
    if (!c->tally.p && !vk_mem_new(c, &c->tally, 4))
        return (VkSlice){0};
    const VcHandle set = new_set(c, c->checker->set_layout);
    if (!to.p || !params.p || !set)
        return (VkSlice){0};
    const u64 base  = at & ~(u64)255;
    const u64 range = MIN(((b->mem.size + 3) & ~(u64)3) - base, c->limits.maxStorageBufferRange);
    const u32 p[6]  = {
        n, most, (u32)c->most_draw, (u32)c->most_submit, each, (u32)((at - base) / 4)};
    memcpy(params.p, p, sizeof p);
    const VcDescriptorBufferInfo all[] = {{b->mem.buffer, base, range},
                                          {to.buffer, to.at, CHECK_BYTES},
                                          {params.buffer, params.at, sizeof p},
                                          {c->tally.buffer, 0, 4}};
    VcWriteDescriptorSet writes[4];
    for (u32 i = 0; i < 4; i++)
        writes[i] = (VcWriteDescriptorSet){.sType           = VC_S_WRITE_SET,
                                           .dstSet          = set,
                                           .dstBinding      = i,
                                           .descriptorCount = 1,
                                           .descriptorType  = VC_DESCRIPTOR_STORAGE_BUFFER,
                                           .pBufferInfo     = &all[i]};
    vc.UpdateDescriptorSets(c->device, 4, writes, 0, NULL);
    vk_barrier(c);
    vc.CmdBindPipeline(c->commands, VC_BIND_COMPUTE, c->checker->pipeline);
    vc.CmdBindDescriptorSets(c->commands, VC_BIND_COMPUTE, c->checker->layout, 0, 1, &set, 0, NULL);
    vc.CmdDispatch(c->commands, 1, 1, 1);
    vk_barrier(c);
    c->dirty_pipeline = c->dirty_set = true;
    return to;
}

/**
 * Check the numbers of all indirect draws of the pass that begins, whose commands are ahead.
 * @param c (Chip*)
 * @return (void)
 */
static void check_ahead(Chip* c) {
    c->checked.n    = 0;
    c->next_checked = 0;
    const u64 bytes = (u64)(c->ahead_end - c->ahead);
    for (u64 at = 0; at + sizeof(GpuHead) <= bytes && !c->lost;) {
        const GpuHead* h = gpu_next(c->ahead, bytes, at, true);
        if (!h || h->op == GPU_END)
            break;
        const GpuShapes* g = (const GpuShapes*)(const void*)h;
        at += h->bytes;
        if (h->op != GPU_SHAPES || !g->indirect)
            continue;
        const VkThing* i = g->index_bytes ? vk_thing(c, g->index_buffer, VK_BUFFER) : NULL;
        if (g->index_bytes && (!i || g->index_at > i->mem.size)) {
            vk_damaged(c, "indices that are not there");
            break;
        }
        const u64 most = i ? MIN((i->mem.size - g->index_at) / g->index_bytes, UINT32_MAX) : 0;
        const u32 n    = g->index_bytes ? CHECK_INDEXED : CHECK_PLAIN;
        vec_push(&c->checked, check_numbers(c, g->indirect, g->indirect_at, n, (u32)most, 1));
    }
}

typedef struct Drawn {
    const VkThing* view;
    const VkFormat* format;
    u32 w, h, samples;
} Drawn;

/**
 * Make the view that a pass draws into: one level and one layer or plane.
 * @param c (Chip*)
 * @param id (u32) a view of the texture
 * @param plane (u32)
 * @param d (Drawn*) gets what it is a view of
 * @return (VcHandle) 0: there is none
 */
static VcHandle attachment(Chip* c, u32 id, u32 plane, Drawn* d) {
    const VkThing* v  = vk_thing(c, id, VK_VIEW);
    const VkThing* t  = v ? vk_thing(c, v->v.texture, VK_TEXTURE) : NULL;
    const VkFormat* f = v ? vk_format(v->v.format) : NULL;
    if (!t || !t->image || !f || !t->t.renderable || t->t.line) {
        vk_damaged(c, "a pass into nothing");
        return 0;
    }
    const bool deep   = t->t.shape == GLSL_3D;
    const u32 level   = v->v.level;
    const u32 layer   = deep ? plane : v->v.layer;
    const u32 aspects = vk_aspects(f);
    if (plane >= (deep ? MAX(t->t.d >> level, 1) : 1)) {
        vk_damaged(c, "a plane that is not there");
        return 0;
    }
    *d         = (Drawn){.view    = v,
                         .format  = f,
                         .w       = MAX(t->t.w >> level, 1),
                         .h       = MAX(t->t.h_ >> level, 1),
                         .samples = MAX(t->t.samples, 1)};
    VkTemp own = {0};
    own.view = vk_image_view(c, t, f->format, 1, (VcSubresourceRange){aspects, level, 1, layer, 1},
                             aspects == VC_ASPECT_COLOR ? VC_IMAGE_COLOR : VC_IMAGE_DEPTH);
    if (own.view)
        vec_push(&c->temps, own);
    return own.view;
}

/**
 * Note that what a pass drew into an attachment is to be zero after it.
 * @param p (VkPass*)
 * @param place (u32) a color, GPU_TARGETS the depth, one more the stencil
 * @param a (const VcRenderingAttachmentInfo*)
 * @return (void)
 */
static void discards(VkPass* p, u32 place, const VcRenderingAttachmentInfo* a) {
    p->wipe[place] = (VcRenderingAttachmentInfo){.sType       = VC_S_RENDERING_ATTACHMENT,
                                                 .imageView   = a->imageView,
                                                 .imageLayout = VC_LAYOUT_GENERAL,
                                                 .loadOp      = VC_LOAD_CLEAR,
                                                 .storeOp     = VC_STORE_STORE};
}

/**
 * Make what a pass discarded zero, by a pass that only clears it.
 * @param c (Chip*)
 * @return (void)
 */
static void wipe(Chip* c) {
    VkPass* p = &c->pass;
    bool any  = false;
    for (u32 i = 0; i < GPU_TARGETS + 2; i++) {
        any |= p->wipe[i].imageView != 0;
        p->wipe[i].sType = VC_S_RENDERING_ATTACHMENT;
    }
    if (!any)
        return;
    const VcRenderingInfo info = {
        .sType                = VC_S_RENDERING,
        .renderArea           = {{0, 0}, {p->w, p->h}},
        .layerCount           = 1,
        .colorAttachmentCount = p->ncolors,
        .pColorAttachments    = p->wipe,
        .pDepthAttachment     = p->wipe[GPU_TARGETS].imageView ? &p->wipe[GPU_TARGETS] : NULL,
        .pStencilAttachment =
            p->wipe[GPU_TARGETS + 1].imageView ? &p->wipe[GPU_TARGETS + 1] : NULL};
    vk_barrier(c);
    vc.CmdBeginRendering(c->commands, &info);
    vc.CmdEndRendering(c->commands);
}

/**
 * Write the color that a target begins with, in the numbers of its format.
 * @param value (VkValue)
 * @param from (const f64*)
 * @return (VcClearValue)
 */
static VcClearValue clear_color(VkValue value, const f64* from) {
    VcClearValue v;
    for (int i = 0; i < 4; i++) {
        if (value == VK_UINTS)
            v.uint32[i] = from[i] > 0 ? (u32)MIN(from[i], 4294967295.0) : 0;
        else if (value == VK_SINTS)
            v.int32[i] = from[i] == from[i] ? (i32)CLAMP(from[i], -2147483648.0, 2147483647.0) : 0;
        else
            v.float32[i] = (f32)from[i];
    }
    return v;
}

/**
 * Fill in one attachment of a pass.
 * @param c (Chip*)
 * @param t (const GpuPassTarget*)
 * @param aspect (u32) that its format has to have
 * @param a (VcRenderingAttachmentInfo*)
 * @param d (Drawn*) gets what is drawn into
 * @return (bool)
 */
static bool attach(Chip* c, const GpuPassTarget* t, u32 aspect, VcRenderingAttachmentInfo* a,
                   Drawn* d) {
    *a = (VcRenderingAttachmentInfo){.sType       = VC_S_RENDERING_ATTACHMENT,
                                     .imageView   = attachment(c, t->view, t->plane, d),
                                     .imageLayout = VC_LAYOUT_GENERAL,
                                     .loadOp      = t->load ? VC_LOAD_LOAD : VC_LOAD_CLEAR,
                                     .storeOp     = VC_STORE_STORE};
    if (!a->imageView || !(vk_aspects(d->format) & aspect)) {
        vk_damaged(c, "a pass into what it cannot draw into");
        return false;
    }
    if (!t->resolve)
        return true;
    Drawn other;
    a->resolveMode        = VC_RESOLVE_AVERAGE;
    a->resolveImageView   = attachment(c, t->resolve, 0, &other);
    a->resolveImageLayout = VC_LAYOUT_GENERAL;
    const bool fits       = a->resolveImageView && aspect == VC_ASPECT_COLOR &&
                            d->format->value == VK_FLOATS && d->samples > 1 && other.samples == 1 &&
                            other.format->format == d->format->format && other.w == d->w &&
                            other.h == d->h;
    if (!fits)
        vk_damaged(c, "samples that cannot be resolved");
    return fits;
}

/**
 * Take the size and samples of an attachment; all of a pass have the same.
 * @param c (Chip*)
 * @param d (const Drawn*)
 * @return (bool)
 */
static bool same_shape(Chip* c, const Drawn* d) {
    VkPass* p = &c->pass;
    if (!p->w) {
        p->w       = d->w;
        p->h       = d->h;
        p->samples = d->samples;
    }
    if (p->w == d->w && p->h == d->h && p->samples == d->samples)
        return true;
    vk_damaged(c, "attachments of different shapes");
    return false;
}

/**
 * Fill in the colors of a pass.
 * @param c (Chip*)
 * @param g (const GpuPass*)
 * @param color (VcRenderingAttachmentInfo*) GPU_TARGETS of them
 * @param n (u32*) gets how many there are
 * @return (bool)
 */
static bool colors(Chip* c, const GpuPass* g, VcRenderingAttachmentInfo* color, u32* n) {
    for (u32 i = 0; i < GPU_TARGETS; i++) {
        color[i] = (VcRenderingAttachmentInfo){.sType = VC_S_RENDERING_ATTACHMENT};
        Drawn d;
        if (!g->color[i].view)
            continue;
        if (!attach(c, &g->color[i], VC_ASPECT_COLOR, &color[i], &d) || !same_shape(c, &d))
            return false;
        color[i].clearValue = clear_color((VkValue)d.format->value, g->color[i].clear);
        c->pass.colors[i]   = d.format->format;
        *n                  = i + 1;
        if (!g->color[i].store)
            discards(&c->pass, i, &color[i]);
    }
    return true;
}

/**
 * Fill in the depth and the stencil of a pass, which are one image when both are there.
 * @param c (Chip*)
 * @param g (const GpuPass*)
 * @param depth (VcRenderingAttachmentInfo*)
 * @param stencil (VcRenderingAttachmentInfo*)
 * @return (bool)
 */
static bool depths(Chip* c, const GpuPass* g, VcRenderingAttachmentInfo* depth,
                   VcRenderingAttachmentInfo* stencil) {
    Drawn d = {0}, s = {0};
    if (g->depth.view) {
        const f64 to = g->depth.clear[0];
        if (g->depth.resolve || !attach(c, &g->depth, VC_ASPECT_DEPTH, depth, &d) ||
            !same_shape(c, &d) || !(g->depth.load || (to >= 0 && to <= 1))) {
            vk_damaged(c, "a depth that cannot be");
            return false;
        }
        depth->clearValue.depthStencil.depth = g->depth.load ? 0 : (f32)to;
        c->pass.depth                        = d.format->format;
        if (!g->depth.store)
            discards(&c->pass, GPU_TARGETS, depth);
    }
    if (!g->stencil.view)
        return true;
    if (g->stencil.resolve || !attach(c, &g->stencil, VC_ASPECT_STENCIL, stencil, &s) ||
        !same_shape(c, &s) ||
        (g->depth.view &&
         (s.view->v.texture != d.view->v.texture || s.view->v.level != d.view->v.level ||
          s.view->v.layer != d.view->v.layer))) {
        vk_damaged(c, "a stencil that cannot be");
        return false;
    }
    if (g->depth.view)
        stencil->imageView = depth->imageView;
    const f64 to                             = g->stencil.clear[0];
    stencil->clearValue.depthStencil.stencil = to >= 0 && to <= 255 ? (u32)to : 0;
    c->pass.stencil                          = s.format->format;
    if (!g->stencil.store)
        discards(&c->pass, GPU_TARGETS + 1, stencil);
    return true;
}

/**
 * Put a number between two others; one that is no number becomes the lower.
 * @param x (f32)
 * @param lo (f32)
 * @param hi (f32)
 * @return (f32)
 */
static f32 held(f32 x, f32 lo, f32 hi) { return !(x > lo) ? lo : x < hi ? x : hi; }

/**
 * Write the viewport and what is drawn outside of which, upside down as the standard has it.
 * The numbers are held to what the chip takes.
 * @param c (Chip*)
 * @param v (const f32*) x, y, width, height, near, far
 * @return (void)
 */
static void set_viewport(Chip* c, const f32* v) {
    VkPass* p           = &c->pass;
    const f32* bounds   = c->limits.viewportBoundsRange;
    const u32* most     = c->limits.maxViewportDimensions;
    const f32 x         = held(v[0], bounds[0], bounds[1] - 1);
    const f32 y         = held(v[1], bounds[0], bounds[1] - 1);
    const f32 w         = held(v[2], 0, MIN((f32)most[0], bounds[1] - x));
    const f32 h         = held(v[3], 0, MIN((f32)most[1], bounds[1] - y));
    const f32 near      = held(v[4], 0, 1);
    const f32 far       = held(v[5], 0, 1);
    p->degenerate       = !(w > 0 && h > 0);
    const VcViewport to = p->degenerate ? (VcViewport){0, 1, 1, -1, near, far}
                                        : (VcViewport){x, y + h, w, -h, near, far};
    vc.CmdSetViewport(c->commands, 0, 1, &to);
    const VcRect2D nothing = {{0, 0}, {0, 0}};
    vc.CmdSetScissor(c->commands, 0, 1, p->degenerate ? &nothing : &p->scissor);
    p->depth_range[0] = near;
    p->depth_range[1] = far;
    p->depth_dirty    = true;
}

/**
 * Make room for what the queries of a pass count.
 * @param c (Chip*)
 * @param seen (u32) buffer
 * @return (void)
 */
static void new_queries(Chip* c, u32 seen) {
    const VkThing* t = vk_thing(c, seen, VK_BUFFER);
    const u32 n      = t ? (u32)MIN(t->mem.size / 8, VK_QUERIES_MAX) : 0;
    if (!n)
        return;
    const VcQueryPoolCreateInfo info = {
        .sType = VC_S_QUERY_POOL, .queryType = VC_QUERY_OCCLUSION, .queryCount = n};
    VkTemp own = {0};
    if (!vk_ok(c, vc.CreateQueryPool(c->device, &info, NULL, &own.queries),
               "queries cannot be made"))
        return;
    vec_push(&c->temps, own);
    vc.CmdResetQueryPool(vk_commands(c), own.queries, 0, n);
    c->pass.queries  = own.queries;
    c->pass.nqueries = n;
    c->pass.seen     = seen;
}

/**
 * Begin a pass that draws.
 * @param c (Chip*)
 * @param g (const GpuPass*)
 * @return (void)
 */
void vk_pass_begin(Chip* c, const GpuPass* g) {
    VcRenderingAttachmentInfo color[GPU_TARGETS] = {0}, depth = {0}, stencil = {0};
    u32 n = 0;
    vk_pass_end(c);
    memset(&c->pass, 0, sizeof c->pass);
    memset(c->bound, 0, sizeof c->bound);
    c->pipeline   = 0;
    c->pass.query = -1;
    vk_commands(c);
    if (g->seen)
        new_queries(c, g->seen);
    check_ahead(c);
    if (!colors(c, g, color, &n) || !depths(c, g, &depth, &stencil) || c->lost || !c->pass.w)
        return;
    const u32 size[2]          = {c->pass.w, c->pass.h};
    const VcRenderingInfo info = {.sType                = VC_S_RENDERING,
                                  .renderArea           = {{0, 0}, {size[0], size[1]}},
                                  .layerCount           = 1,
                                  .colorAttachmentCount = n,
                                  .pColorAttachments    = color,
                                  .pDepthAttachment     = g->depth.view ? &depth : NULL,
                                  .pStencilAttachment   = g->stencil.view ? &stencil : NULL};
    vk_barrier(c);
    vc.CmdBeginRendering(c->commands, &info);
    c->pass.render  = true;
    c->pass.ncolors = n;
    c->pass.scissor = info.renderArea;
    set_viewport(c, (const f32[]){0, 0, (f32)size[0], (f32)size[1], 0, 1});
    static const f32 none[4] = {0};
    vc.CmdSetBlendConstants(c->commands, none);
    vc.CmdSetStencilReference(c->commands, 3, 0);
    c->dirty_pipeline = c->dirty_set = true;
}

/**
 * Begin a pass that computes.
 * @param c (Chip*)
 * @return (void)
 */
void vk_compute_begin(Chip* c) {
    vk_pass_end(c);
    memset(&c->pass, 0, sizeof c->pass);
    memset(c->bound, 0, sizeof c->bound);
    vk_commands(c);
    c->pipeline       = 0;
    c->pass.query     = -1;
    c->pass.compute   = true;
    c->dirty_pipeline = c->dirty_set = true;
}

/**
 * Stop counting what passes.
 * @param c (Chip*)
 * @return (void)
 */
static void end_query(Chip* c) {
    if (c->pass.query >= 0)
        vc.CmdEndQuery(c->commands, c->pass.queries, (u32)c->pass.query);
    c->pass.query = -1;
}

/**
 * End the pass, if one is open; what its queries counted goes into their buffer.
 * @param c (Chip*)
 * @return (void)
 */
void vk_pass_end(Chip* c) {
    VkPass* p = &c->pass;
    if (p->render) {
        end_query(c);
        vc.CmdEndRendering(c->commands);
        wipe(c);
    }
    const VkThing* t = p->render && p->seen ? vk_thing(c, p->seen, VK_BUFFER) : NULL;
    for (u32 i = 0; t && i < p->nqueries; i++)
        if (p->asked[i / 8] >> i % 8 & 1)
            vc.CmdCopyQueryPoolResults(c->commands, p->queries, i, 1, t->mem.buffer, i * 8ull, 8,
                                       VC_QUERY_RESULT_64 | VC_QUERY_RESULT_WAIT);
    p->render = p->compute = false;
}

/**
 * Begin to count what passes, into a place that was not counted into yet.
 * @param c (Chip*)
 * @param place (u32) 1 more than it, 0: stop
 * @return (void)
 */
static void count_seen(Chip* c, u32 place) {
    VkPass* p = &c->pass;
    end_query(c);
    const u32 i = place - 1;
    if (!place || i >= p->nqueries || p->asked[i / 8] >> i % 8 & 1)
        return;
    p->asked[i / 8] |= (u8)(1 << i % 8);
    vc.CmdBeginQuery(c->commands, p->queries, i, 0);
    p->query = (i32)i;
}

/**
 * Set what is fixed for a while in a pass.
 * @param c (Chip*)
 * @param g (const GpuState*)
 * @return (void)
 */
void vk_state(Chip* c, const GpuState* g) {
    VkPass* p = &c->pass;
    if (!p->render) {
        vk_damaged(c, "a state outside a pass");
        return;
    }
    switch ((GpuStateKind)g->kind) {
    case GPU_STATE_VIEWPORT:
        set_viewport(c, g->f);
        break;
    case GPU_STATE_SCISSOR:
        p->scissor = (VcRect2D){{(i32)MIN(g->u[0], p->w), (i32)MIN(g->u[1], p->h)},
                                {MIN(g->u[2], p->w), MIN(g->u[3], p->h)}};
        if (!p->degenerate)
            vc.CmdSetScissor(c->commands, 0, 1, &p->scissor);
        break;
    case GPU_STATE_BLEND:
        vc.CmdSetBlendConstants(c->commands, g->f);
        break;
    case GPU_STATE_STENCIL:
        vc.CmdSetStencilReference(c->commands, 3, g->u[0]);
        break;
    case GPU_STATE_SEEN:
        count_seen(c, g->u[0]);
        break;
    }
}

/**
 * Make a pipeline the one that is used from now on.
 * @param c (Chip*)
 * @param id (u32)
 * @return (void)
 */
void vk_use(Chip* c, u32 id) {
    if (!vk_thing(c, id, VK_PIPELINE) || (!c->pass.render && !c->pass.compute)) {
        vk_damaged(c, "no pipeline");
        return;
    }
    c->pipeline       = id;
    c->dirty_pipeline = c->dirty_set = true;
}

/**
 * Note what is bound to one slot of one stage.
 * @param c (Chip*)
 * @param b (const GpuBind*)
 * @return (void)
 */
void vk_bind(Chip* c, const GpuBind* b) {
    if (b->stage > GPU_STAGE_COMPUTE || b->kind > GPU_BIND_SAMPLER || b->slot >= VK_SLOTS) {
        vk_damaged(c, "a binding of no kind");
        return;
    }
    if (b->kind == GPU_BIND_BUFFER && b->id) {
        const VkThing* t = vk_thing(c, b->id, VK_BUFFER);
        if (!t || b->at > t->mem.size || b->size > t->mem.size - b->at) {
            vk_damaged(c, "a binding outside its buffer");
            return;
        }
    }
    c->bound[b->stage][b->kind][b->slot] = (VkBound){b->id, b->at, b->size};
    c->dirty_set                         = true;
}

/**
 * Tell whether a pipeline draws into the formats and samples that the pass has.
 * @param c (const Chip*)
 * @param g (const GpuPipeline*)
 * @return (bool)
 */
static bool draws_into(const Chip* c, const GpuPipeline* g) {
    const VkPass* p   = &c->pass;
    const VkFormat* d = vk_format(g->depth);
    const VkFormat* s = vk_format(g->stencil);
    bool ok           = MAX(g->samples, 1) == p->samples && (d ? d->format : 0) == p->depth &&
                        (s ? s->format : 0) == p->stencil;
    for (u32 i = 0; ok && i < GPU_TARGETS; i++) {
        const VkFormat* f = vk_format(g->color[i].format);
        ok                = (f ? f->format : 0) == p->colors[i];
    }
    return ok;
}

/**
 * Bring the pipeline and its bindings to the chip.
 * @param c (Chip*)
 * @return (const VkPipe*) NULL: nothing can be done with what is there
 */
static const VkPipe* ready(Chip* c) {
    const VkThing* t = vk_thing(c, c->pipeline, VK_PIPELINE);
    const VkPipe* p  = t ? t->pipe : NULL;
    if (!p || !p->pipeline || (p->g.workgroup[0] != 0) != c->pass.compute)
        return NULL;
    if (c->pass.render && !draws_into(c, &p->g)) {
        vk_damaged(c, "a pipeline for other attachments");
        return NULL;
    }
    if (c->dirty_pipeline)
        vc.CmdBindPipeline(c->commands, c->pass.compute ? VC_BIND_COMPUTE : VC_BIND_GRAPHICS,
                           p->pipeline);
    c->dirty_pipeline = false;
    if (c->dirty_set && !use_bindings(c, p))
        return NULL;
    c->dirty_set = false;
    if (c->pass.render)
        vc.CmdPushConstants(c->commands, p->layout, VC_SHADER_FRAGMENT, 0, 8, c->pass.depth_range);
    return p;
}

/**
 * Give the chip the vertex buffers that the pipeline reads.
 * @param c (Chip*)
 * @param p (const VkPipe*)
 * @return (bool)
 */
static bool vertex_buffers(Chip* c, const VkPipe* p) {
    for (u32 i = 0; i < GPU_VERTEX_BUFFERS; i++) {
        if (!(p->vertex_buffers >> i & 1))
            continue;
        const VkBound* b = &c->bound[GPU_STAGE_VERTEX][GPU_BIND_BUFFER][GPU_VERTEX_SLOT - i];
        const VkThing* t = vk_thing(c, b->id, VK_BUFFER);
        if (!t || b->at % 4 || b->at > t->mem.size) {
            vk_damaged(c, "a vertex buffer is missing");
            return false;
        }
        vc.CmdBindVertexBuffers(c->commands, i, 1, &t->mem.buffer, &b->at);
    }
    return true;
}

/**
 * Count the work of a draw or dispatch; too much ends it all.
 * @param c (Chip*)
 * @param work (u64)
 * @return (bool)
 */
static bool spend(Chip* c, u64 work) {
    if (gpu_fits(work, c->most_draw, c->most_submit, &c->spent))
        return true;
    vk_say(c, "too much work: %llu", (unsigned long long)work);
    c->lost = true;
    return false;
}

/**
 * Give the chip the indices of a draw, which must be inside their buffer.
 * @param c (Chip*)
 * @param g (const GpuShapes*)
 * @return (bool)
 */
static bool indices(Chip* c, const GpuShapes* g) {
    const VkThing* t = vk_thing(c, g->index_buffer, VK_BUFFER);
    const u64 bytes  = g->indirect ? 0 : (u64)g->count * g->index_bytes;
    if (!t || (g->index_bytes != 2 && g->index_bytes != 4) || g->index_at % g->index_bytes ||
        g->index_at > t->mem.size || bytes > t->mem.size - g->index_at) {
        vk_damaged(c, "a buffer that is too short");
        return false;
    }
    vc.CmdBindIndexBuffer(c->commands, t->mem.buffer, g->index_at, g->index_bytes == 4);
    return true;
}

/**
 * Draw.
 * @param c (Chip*)
 * @param g (const GpuShapes*)
 * @return (void)
 */
void vk_shapes(Chip* c, const GpuShapes* g) {
    const size_t which = c->next_checked;
    c->next_checked += g->indirect != 0;
    const VkPipe* p = c->pass.render ? ready(c) : NULL;
    if (!p || c->lost || !vertex_buffers(c, p) || (g->index_bytes && !indices(c, g)) ||
        (!g->indirect && !spend(c, (u64)g->count * g->instances)))
        return;
    if (g->indirect) {
        const VkSlice s = which < c->checked.n ? c->checked.p[which] : (VkSlice){0};
        if (!s.p)
            vk_damaged(c, "a draw that was not looked at");
        else if (g->index_bytes)
            vc.CmdDrawIndexedIndirect(c->commands, s.buffer, s.at, 1, CHECK_BYTES);
        else
            vc.CmdDrawIndirect(c->commands, s.buffer, s.at, 1, CHECK_BYTES);
    } else if (g->index_bytes) {
        vc.CmdDrawIndexed(c->commands, g->count, g->instances, 0, g->base, g->first_instance);
    } else {
        vc.CmdDraw(c->commands, g->count, g->instances, g->first, g->first_instance);
    }
}

/**
 * Return the most workgroups that a dispatch may have on a side.
 * @param c (const Chip*)
 * @return (u32)
 */
static u32 most_workgroups(const Chip* c) {
    const u32* n = c->limits.maxComputeWorkGroupCount;
    return MIN(MIN(n[0], n[1]), MIN(n[2], 65535));
}

/**
 * Count the work of a dispatch that says its numbers; a number too large ends it all.
 * @param c (Chip*)
 * @param n (const u32*) workgroups on the three sides
 * @param one (u64) invocations of a workgroup
 * @return (bool)
 */
static bool spend_dispatch(Chip* c, const u32* n, u64 one) {
    const u32 most = most_workgroups(c);
    u64 work       = one;
    bool over      = false;
    for (int i = 0; i < 3; i++)
        over |= n[i] > most || __builtin_mul_overflow(work, n[i], &work);
    return spend(c, over ? UINT64_MAX : work);
}

/**
 * Compute.
 * @param c (Chip*)
 * @param g (const GpuDispatch*)
 * @return (void)
 */
void vk_dispatch(Chip* c, const GpuDispatch* g) {
    const VkThing* t = vk_thing(c, c->pipeline, VK_PIPELINE);
    if (!c->pass.compute || !t || !t->pipe || !t->pipe->pipeline)
        return;
    const u32* w  = t->pipe->g.workgroup;
    const u32 one = w[0] * w[1] * w[2];
    VkSlice s     = {0};
    if (g->indirect)
        s = check_numbers(c, g->indirect, g->indirect_at, CHECK_WORKGROUPS, most_workgroups(c),
                          one);
    else if (!spend_dispatch(c, g->n, one))
        return;
    vk_barrier(c);
    if (c->lost || (g->indirect && !s.p) || !ready(c))
        return;
    if (g->indirect)
        vc.CmdDispatchIndirect(c->commands, s.buffer, s.at);
    else
        vc.CmdDispatch(c->commands, g->n[0], g->n[1], g->n[2]);
}
