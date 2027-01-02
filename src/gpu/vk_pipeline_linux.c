#include "vk_chip.h"

/**
 * Let go of a pipeline; NULL is fine.
 * @param c (Chip*)
 * @param p (VkPipe*)
 * @return (void)
 */
void vk_pipe_free(Chip* c, VkPipe* p) {
    if (!p)
        return;
    if (p->pipeline)
        vc.DestroyPipeline(c->device, p->pipeline, NULL);
    if (p->layout)
        vc.DestroyPipelineLayout(c->device, p->layout, NULL);
    if (p->set_layout)
        vc.DestroyDescriptorSetLayout(c->device, p->set_layout, NULL);
    free(p);
}

/**
 * Make the layout of the bindings that the programs of a pipeline declare.
 * @param c (Chip*)
 * @param p (VkPipe*)
 * @return (bool)
 */
static bool make_layout(Chip* c, VkPipe* p) {
    static const u8 types[] = {[WGSL_DESC_UNIFORM] = VC_DESCRIPTOR_UNIFORM_BUFFER,
                               [WGSL_DESC_STORAGE] = VC_DESCRIPTOR_STORAGE_BUFFER,
                               [WGSL_DESC_TEXTURE] = VC_DESCRIPTOR_SAMPLED_IMAGE,
                               [WGSL_DESC_IMAGE]   = VC_DESCRIPTOR_STORAGE_IMAGE,
                               [WGSL_DESC_SAMPLER] = VC_DESCRIPTOR_SAMPLER};
    const bool compute      = p->g.workgroup[0] != 0;
    VcDescriptorSetLayoutBinding all[2 * WGSL_DESCS];
    for (u32 i = 0; i < p->ndesc; i++)
        all[i] = (VcDescriptorSetLayoutBinding){.binding         = p->desc[i].binding,
                                                .descriptorType  = types[p->desc[i].kind],
                                                .descriptorCount = 1,
                                                .stageFlags = compute ? VC_SHADER_COMPUTE
                                                              : p->desc[i].binding >= WGSL_VK_STAGE
                                                                  ? VC_SHADER_FRAGMENT
                                                                  : VC_SHADER_VERTEX};
    const VcDescriptorSetLayoutCreateInfo set = {
        .sType = VC_S_SET_LAYOUT, .bindingCount = p->ndesc, .pBindings = all};
    if (!vk_ok(c, vc.CreateDescriptorSetLayout(c->device, &set, NULL, &p->set_layout),
               "a layout cannot be made"))
        return false;
    const VcPushConstantRange depths      = {.stageFlags = VC_SHADER_FRAGMENT, .size = 8};
    const VcPipelineLayoutCreateInfo info = {.sType                  = VC_S_PIPELINE_LAYOUT,
                                             .setLayoutCount         = 1,
                                             .pSetLayouts            = &p->set_layout,
                                             .pushConstantRangeCount = !compute,
                                             .pPushConstantRanges    = &depths};
    return vk_ok(c, vc.CreatePipelineLayout(c->device, &info, NULL, &p->layout),
                 "a layout cannot be made");
}

/**
 * Give the chip one program; the bytes are copied to where words can be read.
 * @param c (Chip*)
 * @param code (const u8*)
 * @param n (u32)
 * @return (VcHandle) 0: it cannot be
 */
static VcHandle shader(Chip* c, const u8* code, u32 n) {
    u32* words = xmalloc((size_t)n + 4);
    memcpy(words, code, n);
    const VcShaderModuleCreateInfo info = {
        .sType = VC_S_SHADER_MODULE, .codeSize = n, .pCode = words};
    VcHandle module = 0;
    if (n < 20 || n % 4 || words[0] != 0x07230203 ||
        vc.CreateShaderModule(c->device, &info, NULL, &module))
        module = 0;
    free(words);
    return module;
}

/**
 * Return the format of Vulkan of a vertex attribute, or 0.
 * @param f (const WgslFetch*)
 * @return (u32)
 */
static u32 attribute_format(const WgslFetch* f) {
    static const u8 formats[][3][5] = {
        [WGSL_FETCH_UINT]  = {{0, 13, 20, 0, 41}, {0, 74, 81, 0, 95}, {0, 98, 101, 104, 107}},
        [WGSL_FETCH_SINT]  = {{0, 14, 21, 0, 42}, {0, 75, 82, 0, 96}, {0, 99, 102, 105, 108}},
        [WGSL_FETCH_UNORM] = {{0, 9, 16, 0, 37}, {0, 70, 77, 0, 91}},
        [WGSL_FETCH_SNORM] = {{0, 10, 17, 0, 38}, {0, 71, 78, 0, 92}},
        [WGSL_FETCH_FLOAT] = {{0}, {0, 76, 83, 0, 97}, {0, 100, 103, 106, 109}}};
    if (f->kind == WGSL_FETCH_UNORM10)
        return 64;
    if (f->kind == WGSL_FETCH_SNORM10)
        return 65;
    if (f->kind == WGSL_FETCH_BGRA)
        return 44;
    const u32 width = f->bytes == 1 ? 0 : f->bytes == 2 ? 1 : 2;
    return f->kind < ARRAY_LEN(formats) && f->n <= 4 ? formats[f->kind][width][f->n] : 0;
}

typedef struct Inputs {
    VcVertexBinding bindings[GPU_VERTEX_BUFFERS];
    VcVertexAttribute attributes[32];
    VcVertexInputState state;
} Inputs;

/**
 * Tell whether an attribute reads whole components from aligned places.
 * @param f (const WgslFetch*)
 * @return (bool)
 */
static bool attribute_aligned(const WgslFetch* f) {
    u32 unit = f->bytes;
    if (f->kind == WGSL_FETCH_UNORM10 || f->kind == WGSL_FETCH_SNORM10)
        unit = 4;
    else if (f->kind == WGSL_FETCH_BGRA)
        unit = 1;
    else if (unit != 1 && unit != 2 && unit != 4)
        return false;
    return f->offset % unit == 0 && f->stride % unit == 0;
}

/**
 * Say how the vertex buffers are read.
 * @param c (Chip*)
 * @param p (VkPipe*)
 * @param fetch (const u8*) the attributes, not aligned
 * @param in (Inputs*)
 * @return (bool)
 */
static bool vertex_inputs(Chip* c, VkPipe* p, const u8* fetch, Inputs* in) {
    u32 nbindings = 0;
    u64 taken     = 0;
    for (u32 i = 0; i < p->nattribs; i++) {
        const u8* at = fetch + (size_t)i * sizeof(WgslFetch);
        WgslFetch f;
        if (at[offsetof(WgslFetch, instance)] > 1)
            return false;
        memcpy(&f, at, sizeof f);
        const u32 format       = attribute_format(&f);
        const u32 buffer       = (u32)(GPU_VERTEX_SLOT - f.slot);
        VcFormatProperties has = {0};
        if (format)
            vc.GetPhysicalDeviceFormatProperties(c->physical, format, &has);
        if (!(has.bufferFeatures & VC_FORMAT_VERTEX) || buffer >= GPU_VERTEX_BUFFERS ||
            f.location >= c->limits.maxVertexInputAttributes ||
            f.offset > c->limits.maxVertexInputAttributeOffset ||
            f.stride > c->limits.maxVertexInputBindingStride || !attribute_aligned(&f) ||
            f.location >= 64 || taken >> f.location & 1)
            return false;
        taken |= 1ull << f.location;
        if (!(p->vertex_buffers >> buffer & 1))
            in->bindings[nbindings++] = (VcVertexBinding){buffer, f.stride, f.instance};
        p->vertex_buffers |= 1u << buffer;
        in->attributes[i] = (VcVertexAttribute){f.location, buffer, format, f.offset};
    }
    in->state = (VcVertexInputState){.sType                           = VC_S_VERTEX_INPUT,
                                     .vertexBindingDescriptionCount   = nbindings,
                                     .pVertexBindingDescriptions      = in->bindings,
                                     .vertexAttributeDescriptionCount = p->nattribs,
                                     .pVertexAttributeDescriptions    = in->attributes};
    return true;
}

/**
 * Return a factor of blending of Vulkan for the number that the standard's table has.
 * @param f (u8)
 * @return (u32)
 */
static u32 factor(u8 f) {
    static const u8 factors[] = {0, 1, 2, 3, 6, 7, 4, 5, 8, 9, 14, 10, 11, 12, 13, 15, 16, 17, 18};
    return f < ARRAY_LEN(factors) ? factors[f] : 0;
}

typedef struct Outputs {
    VcBlendAttachment blend[GPU_TARGETS];
    u32 formats[GPU_TARGETS];
    VcColorBlendState state;
    VcPipelineRenderingCreateInfo rendering;
    VcDepthStencilState depth;
} Outputs;

/**
 * Tell whether one color of a pipeline can be drawn and blended as it says.
 * @param c (Chip*)
 * @param b (const GpuBlend*)
 * @param f (const VkFormat*)
 * @param only (bool) it is the only color, at the first place
 * @return (bool)
 */
static bool color_fits(Chip* c, const GpuBlend* b, const VkFormat* f, bool only) {
    const VcFlags has = vk_features(c, f->format);
    bool dual         = false;
    for (int i = 0; i < 2; i++)
        dual |= factor(b->from[i]) >= 15 || factor(b->to[i]) >= 15;
    if (!(has & VC_FORMAT_COLOR) || vk_aspects(f) != VC_ASPECT_COLOR)
        return false;
    return !b->on || (has & VC_FORMAT_BLEND && f->value == VK_FLOATS && (only || !dual));
}

/**
 * Tell whether the formats for depth and stencil of a pipeline are such, and one image.
 * @param d (const VkFormat*) or NULL
 * @param s (const VkFormat*) or NULL
 * @return (bool)
 */
static bool depth_formats(const VkFormat* d, const VkFormat* s) {
    return (!d || vk_aspects(d) & VC_ASPECT_DEPTH) && (!s || vk_aspects(s) & VC_ASPECT_STENCIL) &&
           (!d || !s || d->format == s->format);
}

/**
 * Say what is done with what the fragment program gives.
 * @param c (Chip*)
 * @param g (const GpuPipeline*)
 * @param out (Outputs*)
 * @return (bool)
 */
static bool targets(Chip* c, const GpuPipeline* g, Outputs* out) {
    u32 n = 0, used = 0;
    for (u32 i = 0; i < GPU_TARGETS; i++)
        used |= (u32)(g->color[i].format != 0) << i;
    for (u32 i = 0; i < GPU_TARGETS; i++) {
        const GpuBlend* b = &g->color[i];
        if (!b->format)
            continue;
        const VkFormat* f = vk_format(b->format);
        if (!f || !color_fits(c, b, f, used == 1))
            return false;
        n               = i + 1;
        out->formats[i] = f->format;
        const u8 w      = b->write;
        out->blend[i]   = (VcBlendAttachment){
            .blendEnable         = b->on,
            .srcColorBlendFactor = factor(b->from[0]),
            .dstColorBlendFactor = factor(b->to[0]),
            .colorBlendOp        = b->op[0],
            .srcAlphaBlendFactor = factor(b->from[1]),
            .dstAlphaBlendFactor = factor(b->to[1]),
            .alphaBlendOp        = b->op[1],
            .colorWriteMask = (u32)((w & 8) >> 3 | (w & 4) >> 1 | (w & 2) << 1 | (w & 1) << 3)};
    }
    out->state = (VcColorBlendState){
        .sType = VC_S_COLOR_BLEND, .attachmentCount = n, .pAttachments = out->blend};
    const VkFormat* d = vk_format(g->depth);
    const VkFormat* s = vk_format(g->stencil);
    if ((g->depth && !d) || (g->stencil && !s) || !depth_formats(d, s))
        return false;
    out->rendering = (VcPipelineRenderingCreateInfo){.sType = VC_S_PIPELINE_RENDERING,
                                                     .colorAttachmentCount    = n,
                                                     .pColorAttachmentFormats = out->formats,
                                                     .depthAttachmentFormat   = d ? d->format : 0,
                                                     .stencilAttachmentFormat = s ? s->format : 0};
    out->depth     = (VcDepthStencilState){.sType             = VC_S_DEPTH_STENCIL,
                                           .depthTestEnable   = g->depth != 0,
                                           .depthWriteEnable  = g->depth && g->depth_write,
                                           .depthCompareOp    = g->depth_func,
                                           .stencilTestEnable = g->stencil != 0};
    VcStencilOpState* faces[] = {&out->depth.front, &out->depth.back};
    for (int i = 0; i < 2; i++)
        *faces[i] = (VcStencilOpState){.failOp      = g->face[i].fail,
                                       .passOp      = g->face[i].pass,
                                       .depthFailOp = g->face[i].zfail,
                                       .compareOp   = g->face[i].func,
                                       .compareMask = g->face[i].read,
                                       .writeMask   = g->face[i].write};
    return true;
}

/**
 * Make a pipeline that draws.
 * @param c (Chip*)
 * @param p (VkPipe*)
 * @param modules (const VcHandle*) vertex, and fragment or 0
 * @param in (const Inputs*)
 * @return (bool)
 */
static bool render_pipeline(Chip* c, VkPipe* p, const VcHandle* modules, const Inputs* in) {
    const GpuPipeline* g = &p->g;
    Outputs out          = {0};
    if (!targets(c, g, &out))
        return false;
    const VcShaderStageCreateInfo stages[] = {{.sType  = VC_S_SHADER_STAGE,
                                               .stage  = VC_SHADER_VERTEX,
                                               .module = modules[0],
                                               .pName  = "main"},
                                              {.sType  = VC_S_SHADER_STAGE,
                                               .stage  = VC_SHADER_FRAGMENT,
                                               .module = modules[1],
                                               .pName  = "main"}};
    const VcInputAssemblyState assembly    = {.sType    = VC_S_INPUT_ASSEMBLY,
                                              .topology = g->primitive,
                                              .primitiveRestartEnable =
                                                  g->primitive == 2 || g->primitive == 4};
    const VcViewportState viewport         = {
        .sType = VC_S_VIEWPORT_STATE, .viewportCount = 1, .scissorCount = 1};
    const VcRasterizationState raster = {.sType                   = VC_S_RASTERIZATION,
                                         .depthClampEnable        = g->unclipped,
                                         .cullMode                = g->cull,
                                         .frontFace               = g->front ? 0 : 1,
                                         .depthBiasEnable         = g->bias != 0 || g->slope != 0,
                                         .depthBiasConstantFactor = g->bias,
                                         .depthBiasClamp          = g->clamp,
                                         .depthBiasSlopeFactor    = g->slope,
                                         .lineWidth               = 1};
    const VcMultisampleState samples  = {.sType                 = VC_S_MULTISAMPLE,
                                         .rasterizationSamples  = MAX(g->samples, 1),
                                         .alphaToCoverageEnable = g->coverage != 0};
    static const u32 changing[]       = {VC_DYNAMIC_VIEWPORT, VC_DYNAMIC_SCISSOR, VC_DYNAMIC_BLEND,
                                         VC_DYNAMIC_STENCIL_REFERENCE};
    const VcDynamicState dynamic      = {.sType             = VC_S_DYNAMIC_STATE,
                                         .dynamicStateCount = ARRAY_LEN(changing),
                                         .pDynamicStates    = changing};
    const VcGraphicsPipelineCreateInfo info = {.sType               = VC_S_GRAPHICS_PIPELINE,
                                               .pNext               = &out.rendering,
                                               .stageCount          = modules[1] ? 2 : 1,
                                               .pStages             = stages,
                                               .pVertexInputState   = &in->state,
                                               .pInputAssemblyState = &assembly,
                                               .pViewportState      = &viewport,
                                               .pRasterizationState = &raster,
                                               .pMultisampleState   = &samples,
                                               .pDepthStencilState  = &out.depth,
                                               .pColorBlendState    = &out.state,
                                               .pDynamicState       = &dynamic,
                                               .layout              = p->layout};
    return !vc.CreateGraphicsPipelines(c->device, 0, 1, &info, NULL, &p->pipeline);
}

/**
 * Tell whether the bindings of a pipeline are each at a number that is for their kind, no two
 * at one, and no stage has more of a kind than the chip takes: a binding is filled in by its number
 * and handed to the driver by its kind.
 * @param c (const Chip*)
 * @param p (const VkPipe*)
 * @return (bool)
 */
static bool bindings_agree(const Chip* c, const VkPipe* p) {
    const VcPhysicalDeviceLimits* l = &c->limits;
    const u32 most[]                = {[WGSL_DESC_UNIFORM] = l->maxPerStageDescriptorUniformBuffers,
                                       [WGSL_DESC_STORAGE] = l->maxPerStageDescriptorStorageBuffers,
                                       [WGSL_DESC_TEXTURE] = l->maxPerStageDescriptorSampledImages,
                                       [WGSL_DESC_IMAGE]   = l->maxPerStageDescriptorStorageImages,
                                       [WGSL_DESC_SAMPLER] = l->maxPerStageDescriptorSamplers};
    u32 count[2][ARRAY_LEN(most)]   = {0};
    u8 taken[2 * WGSL_VK_STAGE]     = {0};
    for (u32 i = 0; i < p->ndesc; i++) {
        const WgslDesc d = p->desc[i];
        if (d.binding >= 2 * WGSL_VK_STAGE || taken[d.binding]++)
            return false;
        const u32 local = d.binding % WGSL_VK_STAGE;
        if (local >= WGSL_VK_SAMPLER   ? d.kind != WGSL_DESC_SAMPLER
            : local >= WGSL_VK_TEXTURE ? d.kind != WGSL_DESC_TEXTURE && d.kind != WGSL_DESC_IMAGE
                                       : d.kind != WGSL_DESC_UNIFORM && d.kind != WGSL_DESC_STORAGE)
            return false;
        if (++count[d.binding / WGSL_VK_STAGE][d.kind] > most[d.kind])
            return false;
    }
    return true;
}

/**
 * Tell whether the numbers of a pipeline that go to the driver as they are can be right.
 * @param c (const Chip*)
 * @param g (const GpuPipeline*)
 * @return (bool)
 */
static bool states_known(const Chip* c, const GpuPipeline* g) {
    const VcPhysicalDeviceLimits* l = &c->limits;
    if (g->workgroup[0]) {
        u64 all = 1;
        for (int i = 0; i < 3; i++) {
            if (!g->workgroup[i] || g->workgroup[i] > l->maxComputeWorkGroupSize[i])
                return false;
            all *= g->workgroup[i];
            if (all > l->maxComputeWorkGroupInvocations)
                return false;
        }
        return true;
    }
    bool ok = g->primitive <= 4 && g->cull <= 2 && g->depth_func <= 7 &&
              (g->samples <= 1 || g->samples == 4) && __builtin_isfinite(g->bias) &&
              __builtin_isfinite(g->slope) && __builtin_isfinite(g->clamp);
    for (int i = 0; i < 2; i++) {
        const GpuFace* f = &g->face[i];
        ok &= f->func <= 7 && f->fail <= 7 && f->zfail <= 7 && f->pass <= 7;
    }
    for (int i = 0; i < GPU_TARGETS; i++)
        ok &= g->color[i].op[0] <= 4 && g->color[i].op[1] <= 4;
    return ok;
}

/**
 * Build a pipeline from its description and programs.
 * @param c (Chip*)
 * @param p (VkPipe*) with its description
 * @param data (const u8*) the programs, the bindings and the vertex attributes
 * @return (bool)
 */
static bool build(Chip* c, VkPipe* p, const u8* data) {
    const u8* code[2]   = {data, data + p->g.bytes[0]};
    const u8* desc      = code[1] + p->g.bytes[1];
    const u8* fetch     = desc + (size_t)p->ndesc * sizeof(WgslDesc);
    VcHandle modules[2] = {0};
    Inputs in           = {0};
    memcpy(p->desc, desc, (size_t)p->ndesc * sizeof(WgslDesc));
    if (!bindings_agree(c, p) || !states_known(c, &p->g))
        return false;
    bool ok = make_layout(c, p);
    for (int i = 0; ok && i < 2; i++)
        if (p->g.bytes[i])
            ok = (modules[i] = shader(c, code[i], p->g.bytes[i])) != 0;
    ok = ok && modules[0];
    if (ok && p->g.workgroup[0]) {
        const VcComputePipelineCreateInfo info = {.sType  = VC_S_COMPUTE_PIPELINE,
                                                  .stage  = {.sType  = VC_S_SHADER_STAGE,
                                                             .stage  = VC_SHADER_COMPUTE,
                                                             .module = modules[0],
                                                             .pName  = "main"},
                                                  .layout = p->layout};
        ok = !vc.CreateComputePipelines(c->device, 0, 1, &info, NULL, &p->pipeline);
    } else if (ok) {
        ok = vertex_inputs(c, p, fetch, &in) && render_pipeline(c, p, modules, &in);
    }
    for (int i = 0; i < 2; i++)
        if (modules[i])
            vc.DestroyShaderModule(c->device, modules[i], NULL);
    return ok;
}

/**
 * Make a pipeline. One that cannot be made stays, and says so when it is asked.
 * @param c (Chip*)
 * @param g (const GpuPipeline*)
 * @param data (const u8*)
 * @return (void)
 */
void vk_pipeline_new(Chip* c, const GpuPipeline* g, const u8* data) {
    VkThing* t       = vk_new_thing(c, g->id, VK_PIPELINE);
    const u64 ndesc  = (u64)g->ndesc[0] + g->ndesc[1];
    const u64 needed = (u64)g->bytes[0] + g->bytes[1] + ndesc * sizeof(WgslDesc) +
                       (u64)g->nattribs * sizeof(WgslFetch);
    if (!t || g->ndesc[0] > WGSL_DESCS || g->ndesc[1] > WGSL_DESCS || g->nattribs > 32 ||
        needed > g->h.ndata) {
        vk_damaged(c, "a pipeline without its programs");
        return;
    }
    VkPipe* p   = xcalloc(1, sizeof *p);
    p->g        = *g;
    p->ndesc    = (u32)ndesc;
    p->nattribs = g->nattribs;
    t->pipe     = p;
    if (!build(c, p, data)) {
        vk_say(c, "a pipeline cannot be made");
        if (p->pipeline)
            vc.DestroyPipeline(c->device, p->pipeline, NULL);
        p->pipeline = 0;
    }
}

/**
 * Make the program that looks at the numbers of indirect draws and dispatches before they are
 * used, so that none asks for more work than a page may.
 * @param c (Chip*)
 * @return (bool)
 */
bool vk_checker(Chip* c) {
    static const char source[] =
        "@group(0) @binding(0) var<storage, read> src: array<u32>;"
        "@group(0) @binding(1) var<storage, read_write> dst: array<u32>;"
        "@group(0) @binding(2) var<storage, read> p: array<u32>;"
        "@group(0) @binding(3) var<storage, read_write> spent: atomic<u32>;"
        "@compute @workgroup_size(1) fn main() {"
        "let n = p[0]; let most = p[1]; var v = array<u32, 5>();"
        "for (var i = 0u; i < n; i++) { v[i] = src[p[5] + i]; }"
        "var ok = n == 4u || (v[0] <= most && v[1] <= most && v[2] <= most);"
        "if n == 5u { ok = v[2] <= most && v[0] <= most - v[2]; }"
        "var f = array<u32, 4>(v[0], v[1], 1u, p[4]); if n == 3u { f[2] = v[2]; }"
        "var w = 1u; for (var i = 0u; i < 4u; i++) {"
        "if f[i] != 0u && w > p[2] / f[i] { ok = false; } if ok { w *= f[i]; } }"
        "let s = atomicLoad(&spent); ok = ok && s <= p[3] && w <= p[3] - s;"
        "if ok { atomicAdd(&spent, w); }"
        "for (var i = 0u; i < n; i++) { if ok { dst[i] = v[i]; } else { dst[i] = 0u; } } }";
    const WgslCaps caps = {0};
    WgslModule* m       = wgsl_parse(str_c(source), &caps);
    WgslSlot slots[]    = {{0, 0, 0}, {0, 1, 1}, {0, 2, 2}, {0, 3, 3}};
    const WgslEmitIn in = {
        .slots = slots, .nslots = ARRAY_LEN(slots), .max_invocations = 1, .max_size = {1, 1, 1}};
    Buf code = {0}, log = {0};
    WgslEmitOut out;
    size_t n;
    const WgslEntry* e = wgsl_entries(m, &n);
    bool ok            = n == 1 && wgsl_spirv(m, e, &in, &code, &out, &log);
    if (ok) {
        const u32 bytes = (u32)code.n;
        buf_put(&code, out.desc, (size_t)out.ndesc * sizeof *out.desc);
        VkPipe* p     = xcalloc(1, sizeof *p);
        p->g.bytes[0] = bytes;
        p->ndesc      = out.ndesc;
        p->g.ndesc[0] = out.ndesc;
        memcpy(p->g.workgroup, out.workgroup, sizeof out.workgroup);
        c->checker = p;
        ok         = build(c, p, (const u8*)code.p);
    }
    buf_free(&code);
    buf_free(&log);
    wgsl_free(m);
    return ok;
}
