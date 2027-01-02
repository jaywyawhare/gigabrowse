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
        if (!t || !b->size)
            return false;
        *buffer = (VcDescriptorBufferInfo){t->mem.buffer, b->at, b->size};
        return true;
    }
    const VkThing* t = vk_thing(c, b->id, kind == GPU_BIND_TEXTURE ? VK_VIEW : VK_SAMPLER);
    if (!t)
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
    if (!c->tally.p) {
        c->tally = vk_stream(c, 4);
        if (c->tally.p)
            memset(c->tally.p, 0, 4);
    }
    const VcHandle set = new_set(c, c->checker->set_layout);
    if (!to.p || !params.p || !c->tally.p || !set)
        return (VkSlice){0};
    const u32 p[6] = {n, most, (u32)c->most_draw, (u32)c->most_submit, each, (u32)(at / 4)};
    memcpy(params.p, p, sizeof p);
    const VcDescriptorBufferInfo all[] = {{b->mem.buffer, 0, (b->mem.size + 3) & ~(u64)3},
                                          {to.buffer, to.at, CHECK_BYTES},
                                          {params.buffer, params.at, sizeof p},
                                          {c->tally.buffer, c->tally.at, 4}};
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
    for (const u8* p = c->ahead; c->ahead_end - p >= (ptrdiff_t)sizeof(GpuHead) && !c->lost;) {
        const GpuHead* h = (const GpuHead*)(const void*)p;
        if (h->op == GPU_END || h->bytes < sizeof *h || h->bytes > (size_t)(c->ahead_end - p))
            break;
        const GpuShapes* g = (const GpuShapes*)(const void*)p;
        p += h->bytes;
        if (h->op != GPU_SHAPES || h->fixed != sizeof *g || !g->indirect)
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

/**
 * Make the view that a pass draws into: one level and one layer or plane.
 * @param c (Chip*)
 * @param id (u32) a view of the texture
 * @param plane (u32)
 * @param size (u32*) gets the width and height
 * @return (VcHandle) 0: there is none
 */
static VcHandle attachment(Chip* c, u32 id, u32 plane, u32* size) {
    const VkThing* v  = vk_thing(c, id, VK_VIEW);
    const VkThing* t  = v ? vk_thing(c, v->v.texture, VK_TEXTURE) : NULL;
    const VkFormat* f = v ? vk_format(v->v.format) : NULL;
    if (!t || !t->image || !f || !t->t.renderable) {
        vk_damaged(c, "a pass into nothing");
        return 0;
    }
    const bool deep   = t->t.shape == GLSL_3D;
    const u32 level   = v->v.level;
    const u32 layer   = deep ? plane : v->v.layer;
    const u32 aspects = vk_aspects(f);
    if (deep && plane >= MAX(t->t.d >> level, 1)) {
        vk_damaged(c, "a plane that is not there");
        return 0;
    }
    size[0]    = MAX(t->t.w >> level, 1);
    size[1]    = MAX(t->t.h_ >> level, 1);
    VkTemp own = {0};
    own.view = vk_image_view(c, t, f->format, 1, (VcSubresourceRange){aspects, level, 1, layer, 1},
                             aspects == VC_ASPECT_COLOR ? VC_IMAGE_COLOR : VC_IMAGE_DEPTH);
    if (own.view)
        vec_push(&c->temps, own);
    return own.view;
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
            v.uint32[i] = (u32)CLAMP(from[i], 0, 4294967295.0);
        else if (value == VK_SINTS)
            v.int32[i] = (i32)CLAMP(from[i], -2147483648.0, 2147483647.0);
        else
            v.float32[i] = (f32)from[i];
    }
    return v;
}

/**
 * Fill in one attachment of a pass.
 * @param c (Chip*)
 * @param t (const GpuPassTarget*)
 * @param a (VcRenderingAttachmentInfo*)
 * @param size (u32*) gets the width and height
 * @return (bool)
 */
static bool attach(Chip* c, const GpuPassTarget* t, VcRenderingAttachmentInfo* a, u32* size) {
    u32 other[2];
    *a = (VcRenderingAttachmentInfo){.sType       = VC_S_RENDERING_ATTACHMENT,
                                     .imageView   = attachment(c, t->view, t->plane, size),
                                     .imageLayout = VC_LAYOUT_GENERAL,
                                     .loadOp      = t->load ? VC_LOAD_LOAD : VC_LOAD_CLEAR,
                                     .storeOp     = VC_STORE_STORE};
    if (t->resolve) {
        a->resolveMode        = VC_RESOLVE_AVERAGE;
        a->resolveImageView   = attachment(c, t->resolve, 0, other);
        a->resolveImageLayout = VC_LAYOUT_GENERAL;
    }
    return a->imageView && (!t->resolve || a->resolveImageView);
}

/**
 * Write the viewport and what is drawn outside of which, upside down as the standard has it.
 * @param c (Chip*)
 * @param v (const f32*) x, y, width, height, near, far
 * @return (void)
 */
static void set_viewport(Chip* c, const f32* v) {
    VkPass* p          = &c->pass;
    p->degenerate      = !(v[2] > 0 && v[3] > 0);
    const VcViewport w = p->degenerate ? (VcViewport){0, 1, 1, -1, v[4], v[5]}
                                       : (VcViewport){v[0], v[1] + v[3], v[2], -v[3], v[4], v[5]};
    vc.CmdSetViewport(c->commands, 0, 1, &w);
    const VcRect2D nothing = {{0, 0}, {0, 0}};
    vc.CmdSetScissor(c->commands, 0, 1, p->degenerate ? &nothing : &p->scissor);
    p->depth_range[0] = v[4];
    p->depth_range[1] = v[5];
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
    u32 size[2] = {0}, n = 0;
    bool ok = true;
    vk_pass_end(c);
    memset(&c->pass, 0, sizeof c->pass);
    memset(c->bound, 0, sizeof c->bound);
    c->pipeline   = 0;
    c->pass.query = -1;
    vk_commands(c);
    if (g->seen)
        new_queries(c, g->seen);
    check_ahead(c);
    for (u32 i = 0; i < GPU_TARGETS; i++) {
        color[i] = (VcRenderingAttachmentInfo){.sType = VC_S_RENDERING_ATTACHMENT};
        if (!g->color[i].view)
            continue;
        ok &= attach(c, &g->color[i], &color[i], size);
        const VkThing* v    = vk_thing(c, g->color[i].view, VK_VIEW);
        const VkFormat* f   = v ? vk_format(v->v.format) : NULL;
        color[i].clearValue = clear_color(f ? (VkValue)f->value : VK_FLOATS, g->color[i].clear);
        n                   = i + 1;
    }
    if (g->depth.view) {
        ok &= attach(c, &g->depth, &depth, size);
        depth.clearValue.depthStencil.depth = (f32)g->depth.clear[0];
    }
    if (g->stencil.view) {
        ok &= attach(c, &g->stencil, &stencil, size);
        if (g->depth.view)
            stencil.imageView = depth.imageView;
        stencil.clearValue.depthStencil.stencil = (u32)g->stencil.clear[0];
    }
    if (!ok || c->lost || !size[0])
        return;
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
    c->pass.w       = size[0];
    c->pass.h       = size[1];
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
 * Bring the pipeline and its bindings to the chip.
 * @param c (Chip*)
 * @return (const VkPipe*) NULL: nothing can be done with what is there
 */
static const VkPipe* ready(Chip* c) {
    const VkThing* t = vk_thing(c, c->pipeline, VK_PIPELINE);
    const VkPipe* p  = t ? t->pipe : NULL;
    if (!p || !p->pipeline || (p->g.workgroup[0] != 0) != c->pass.compute)
        return NULL;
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
        if (!t) {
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
    if (c->lost || !ready(c))
        return;
    if (g->indirect)
        vc.CmdDispatchIndirect(c->commands, s.buffer, s.at);
    else
        vc.CmdDispatch(c->commands, g->n[0], g->n[1], g->n[2]);
}
