#include "metal.h"

enum {
    LOAD_LOAD       = 1,
    LOAD_CLEAR      = 2,
    STORE_NOT       = 0,
    STORE_STORE     = 1,
    STORE_RESOLVE   = 2,
    STORE_BOTH      = 3,
    SEEN_COUNTS     = 2,
    SIZES_SLOT      = 30,
    FORMAT_STENCILS = 253,
};

/**
 * Give up because a command cannot be right: the browser's side checks all that pages can do.
 * @param c (Chip*)
 * @param what (const char*)
 * @return (void)
 */
static void damaged(Chip* c, const char* what) {
    chip_say(c, "damaged work: %s", what);
    c->lost = true;
}

/**
 * Make a view of a texture.
 * @param c (Chip*)
 * @param g (const GpuView*)
 * @return (void)
 */
static void view_new(Chip* c, const GpuView* g) {
    Thing* v = chip_new_thing(c, g->id, THING_VIEW);
    Thing* t = chip_thing(c, g->texture, THING_TEXTURE);
    if (!v || !t || !t->main) {
        damaged(c, "a view of nothing");
        return;
    }
    v->main = SEND(id, (NSUInt, NSUInt, NSRange_, NSRange_), t->main,
                   "newTextureViewWithPixelFormat:textureType:levels:slices:", g->format, g->type,
                   ((NSRange_){g->level, g->levels}), ((NSRange_){g->layer, g->layers}));
    if (!v->main) {
        damaged(c, "a view that is not possible");
        return;
    }
    v->of   = g->texture;
    v->next = t->next;
    if (v->next)
        c->things.p[v->next].prev = g->id;
    t->next = g->id;
}

/**
 * Make a sampler.
 * @param c (Chip*)
 * @param g (const GpuSamplerNew*)
 * @return (void)
 */
static void sampler_new(Chip* c, const GpuSamplerNew* g) {
    static const char* const sides[] = {"setSAddressMode:", "setTAddressMode:", "setRAddressMode:"};
    Thing* s                         = chip_new_thing(c, g->id, THING_SAMPLER);
    if (!s)
        return;
    id d = NEW("MTLSamplerDescriptor");
    SEND(void, (NSUInt), d, "setMinFilter:", g->min);
    SEND(void, (NSUInt), d, "setMagFilter:", g->mag);
    SEND(void, (NSUInt), d, "setMipFilter:", g->mip);
    for (int i = 0; i < 3; i++)
        MSG(void, d, sides[i], (NSUInt)g->wrap[i]);
    SEND(void, (f32), d, "setLodMinClamp:", g->lod_min);
    SEND(void, (f32), d, "setLodMaxClamp:", g->lod_max);
    SEND(void, (NSUInt), d, "setMaxAnisotropy:", CLAMP(g->anisotropy, 1, 16));
    if (g->compare)
        SEND(void, (NSUInt), d, "setCompareFunction:", g->compare - 1);
    s->main = SEND(id, (id), c->device, "newSamplerStateWithDescriptor:", d);
    ASK(void, d, "release");
}

/**
 * Make the state for depth and stencil.
 * @param c (Chip*)
 * @param g (const GpuPipeline*)
 * @return (id)
 */
static id depth_state(Chip* c, const GpuPipeline* g) {
    id d = NEW("MTLDepthStencilDescriptor");
    SEND(void, (NSUInt), d, "setDepthCompareFunction:", g->depth_func);
    SEND(void, (BOOL), d, "setDepthWriteEnabled:", g->depth_write);
    for (int i = 0; g->stencil && i < 2; i++) {
        const GpuFace* f = &g->face[i];
        id s             = NEW("MTLStencilDescriptor");
        SEND(void, (NSUInt), s, "setStencilCompareFunction:", f->func);
        SEND(void, (NSUInt), s, "setStencilFailureOperation:", f->fail);
        SEND(void, (NSUInt), s, "setDepthFailureOperation:", f->zfail);
        SEND(void, (NSUInt), s, "setDepthStencilPassOperation:", f->pass);
        SEND(void, (u32), s, "setReadMask:", f->read);
        SEND(void, (u32), s, "setWriteMask:", f->write);
        if (i)
            SEND(void, (id), d, "setBackFaceStencil:", s);
        else
            SEND(void, (id), d, "setFrontFaceStencil:", s);
        ASK(void, s, "release");
    }
    id state = SEND(id, (id), c->device, "newDepthStencilStateWithDescriptor:", d);
    ASK(void, d, "release");
    return state;
}

/**
 * Make a pipeline that draws.
 * @param c (Chip*)
 * @param g (const GpuPipeline*)
 * @param vs (id)
 * @param fs (id) or NULL
 * @return (id)
 */
static id render_state(Chip* c, const GpuPipeline* g, id vs, id fs) {
    id d = NEW("MTLRenderPipelineDescriptor"), error = NULL;
    SEND(void, (id), d, "setVertexFunction:", vs);
    SEND(void, (id), d, "setFragmentFunction:", fs);
    SEND(void, (NSUInt), d, "setInputPrimitiveTopology:", g->shape);
    SEND(void, (NSUInt), d, "setRasterSampleCount:", MAX(g->samples, 1));
    SEND(void, (NSUInt), d, "setDepthAttachmentPixelFormat:", g->depth);
    SEND(void, (NSUInt), d, "setStencilAttachmentPixelFormat:", g->stencil);
    SEND(void, (BOOL), d, "setAlphaToCoverageEnabled:", g->coverage);
    id colors = ASK(id, d, "colorAttachments");
    for (int i = 0; i < GPU_TARGETS; i++) {
        const GpuBlend* b = &g->color[i];
        id at             = AT(colors, i);
        if (!b->format)
            continue;
        SEND(void, (NSUInt), at, "setPixelFormat:", b->format);
        SEND(void, (NSUInt), at, "setWriteMask:", b->write);
        if (!b->on)
            continue;
        SEND(void, (BOOL), at, "setBlendingEnabled:", YES);
        SEND(void, (NSUInt), at, "setRgbBlendOperation:", b->op[0]);
        SEND(void, (NSUInt), at, "setAlphaBlendOperation:", b->op[1]);
        SEND(void, (NSUInt), at, "setSourceRGBBlendFactor:", b->from[0]);
        SEND(void, (NSUInt), at, "setSourceAlphaBlendFactor:", b->from[1]);
        SEND(void, (NSUInt), at, "setDestinationRGBBlendFactor:", b->to[0]);
        SEND(void, (NSUInt), at, "setDestinationAlphaBlendFactor:", b->to[1]);
    }
    id state =
        SEND(id, (id, id*), c->device, "newRenderPipelineStateWithDescriptor:error:", d, &error);
    ASK(void, d, "release");
    if (!state)
        chip_say_error(c, "a pipeline cannot be made", error);
    return state;
}

/**
 * Compile one program and return its function, or NULL.
 * @param c (Chip*)
 * @param text (const char*)
 * @param n (size_t)
 * @return (id)
 */
static id program(Chip* c, const char* text, size_t n) {
    id library = chip_compile(c, text, n, true, false);
    if (!library)
        return NULL;
    id f = chip_function(library, "main0");
    ASK(void, library, "release");
    return f;
}

/**
 * Make a pipeline.
 * @param c (Chip*)
 * @param g (const GpuPipeline*)
 * @param text (const char*)
 * @return (void)
 */
static void pipeline_new(Chip* c, const GpuPipeline* g, const char* text) {
    Thing* t = chip_new_thing(c, g->id, THING_PIPELINE);
    chip_alive(c);
    if (!t || (u64)g->bytes[0] + g->bytes[1] > g->h.ndata) {
        damaged(c, "a pipeline without its text");
        return;
    }
    t->pipeline  = xmalloc(sizeof *g);
    *t->pipeline = *g;
    id first     = program(c, text, g->bytes[0]);
    id second    = g->bytes[1] ? program(c, text + g->bytes[0], g->bytes[1]) : NULL;
    id error     = NULL;
    if (first && g->workgroup[0]) {
        t->main = SEND(id, (id, id*), c->device,
                       "newComputePipelineStateWithFunction:error:", first, &error);
        if (!t->main)
            chip_say_error(c, "a pipeline cannot be made", error);
    } else if (first && (second || !g->bytes[1])) {
        t->main  = render_state(c, g, first, second);
        t->depth = depth_state(c, g);
    }
    if (first)
        ASK(void, first, "release");
    if (second)
        ASK(void, second, "release");
    t->failed = !t->main;
}

/**
 * Tell whether a pipeline can be used.
 * @param c (Chip*)
 * @param g (const GpuStatus*)
 * @return (void)
 */
static void status(Chip* c, const GpuStatus* g) {
    const Thing* t = chip_thing(c, g->id, THING_PIPELINE);
    const u32 ok   = t && !t->failed;
    ipc_shm_write(&c->out, g->room, &ok, sizeof ok);
}

/**
 * Fill in one attachment of a pass.
 * @param c (Chip*)
 * @param at (id)
 * @param t (const GpuPassTarget*)
 * @return (void)
 */
static void attach(Chip* c, id at, const GpuPassTarget* t) {
    const Thing* v = chip_thing(c, t->view, THING_VIEW);
    const Thing* r = t->resolve ? chip_thing(c, t->resolve, THING_VIEW) : NULL;
    if (!v || (t->resolve && !r)) {
        damaged(c, "a pass into nothing");
        return;
    }
    SEND(void, (id), at, "setTexture:", v->main);
    SEND(void, (NSUInt), at, "setDepthPlane:", t->plane);
    SEND(void, (NSUInt), at, "setLoadAction:", t->load ? LOAD_LOAD : LOAD_CLEAR);
    SEND(void, (NSUInt), at, "setStoreAction:",
         r          ? t->store ? STORE_BOTH : STORE_RESOLVE
         : t->store ? STORE_STORE
                    : STORE_NOT);
    if (r)
        SEND(void, (id), at, "setResolveTexture:", r->main);
}

/**
 * Note in the pass that is run after one, that a discarded attachment is to be zero.
 * @param c (Chip*)
 * @param at (id) of that later pass
 * @param t (const GpuPassTarget*)
 * @return (bool) it was discarded
 */
static bool wipes(Chip* c, id at, const GpuPassTarget* t) {
    const Thing* v = t->view ? chip_thing(c, t->view, THING_VIEW) : NULL;
    if (!v || t->store)
        return false;
    SEND(void, (id), at, "setTexture:", v->main);
    SEND(void, (NSUInt), at, "setDepthPlane:", t->plane);
    SEND(void, (NSUInt), at, "setLoadAction:", LOAD_CLEAR);
    SEND(void, (NSUInt), at, "setStoreAction:", STORE_STORE);
    return true;
}

/**
 * Keep a pass that clears what the one that begins discards.
 * @param c (Chip*)
 * @param g (const GpuPass*)
 * @return (void)
 */
static void note_discards(Chip* c, const GpuPass* g) {
    typedef struct Clear {
        f64 v[4];
    } Clear;

    id pass   = ASK(id, CLS("MTLRenderPassDescriptor"), "renderPassDescriptor");
    id colors = ASK(id, pass, "colorAttachments");
    bool any  = false;
    for (int i = 0; i < GPU_TARGETS; i++)
        if (wipes(c, AT(colors, i), &g->color[i])) {
            SEND(void, (Clear), AT(colors, i), "setClearColor:", (Clear){{0}});
            any = true;
        }
    id depth = ASK(id, pass, "depthAttachment"), stencil = ASK(id, pass, "stencilAttachment");
    if (wipes(c, depth, &g->depth)) {
        SEND(void, (f64), depth, "setClearDepth:", 0.0);
        any = true;
    }
    if (wipes(c, stencil, &g->stencil)) {
        SEND(void, (u32), stencil, "setClearStencil:", 0u);
        any = true;
    }
    if (any)
        c->wipe = ASK(id, pass, "retain");
}

/**
 * Tell fragment programs between what a depth that they give has to be: the chip only keeps to it
 * for the depth of what is drawn.
 * @param c (Chip*)
 * @param near_z (f32)
 * @param far_z (f32)
 * @return (void)
 */
static void depth_range(Chip* c, f32 near_z, f32 far_z) {
    memcpy(&c->sizes[GPU_STAGE_FRAGMENT][SIZES_SLOT], &near_z, 4);
    memcpy(&c->sizes[GPU_STAGE_FRAGMENT][SIZES_SLOT + 1], &far_z, 4);
    c->sizes_new[GPU_STAGE_FRAGMENT] = true;
}

/**
 * Return a buffer that a command reads from, or NULL.
 * @param c (Chip*)
 * @param number (u32)
 * @param at (u64)
 * @param size (u64)
 * @return (id)
 */
static id reads(Chip* c, u32 number, u64 at, u64 size) {
    Thing* t = chip_thing(c, number, THING_BUFFER);
    if (!t || at > t->size || size > t->size - at) {
        damaged(c, "a buffer that is too short");
        return NULL;
    }
    t->used = c->batch;
    return t->main;
}

enum {
    CHECK_SPENT = 26,
    CHECK_FROM  = 27,
    CHECK_TO    = 28,
    CHECK_LIMIT = 29,
    INDEXED     = 5,
    PLAIN       = 4,
    WORKGROUPS  = 3
};

/**
 * Return the pipeline that checks numbers, made at its first use.
 * @param c (Chip*)
 * @return (id)
 */
static id checker(Chip* c) {
    static const char text[] =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void main0(device const uint* from [[buffer(27)]],device uint* to [[buffer(28)]],"
        "constant uint* p [[buffer(29)]],device atomic_uint* spent [[buffer(26)]]){"
        "uint n=p[0],most=p[1],v[5];for(uint i=0;i<n;i++)v[i]=from[i];"
        "bool ok=n==5u?v[2]<=most&&v[0]<=most-v[2]:n==4u||(v[0]<=most&&v[1]<=most&&v[2]<=most);"
        "uint f[4]={v[0],v[1],n==3u?v[2]:1u,p[4]},w=1u;"
        "for(uint i=0;i<4u;i++){ok=ok&&(f[i]==0u||w<=p[2]/f[i]);w=ok?w*f[i]:0u;}"
        "uint s=atomic_load_explicit(spent,memory_order_relaxed);ok=ok&&s<=p[3]&&w<=p[3]-s;"
        "if(ok)atomic_fetch_add_explicit(spent,w,memory_order_relaxed);"
        "for(uint i=0;i<n;i++)to[i]=ok?v[i]:0u;}";
    id error = NULL;
    if (c->checker)
        return c->checker;
    id f = program(c, text, sizeof text - 1);
    if (f) {
        c->checker =
            SEND(id, (id, id*), c->device, "newComputePipelineStateWithFunction:error:", f, &error);
        ASK(void, f, "release");
    }
    if (!c->checker)
        damaged(c, "the check of numbers cannot be made");
    return c->checker;
}

/**
 * Append the check of some numbers to a pass that computes.
 * @param c (Chip*)
 * @param e (id) the pass
 * @param from (id)
 * @param at (u64)
 * @param n (u32) INDEXED, PLAIN or WORKGROUPS
 * @param most (u32) indices there are, or workgroups there may be on a side
 * @param each (u32) invocations of one workgroup, else 1
 * @return (Slice) where the numbers are then
 */
static Slice check_numbers(Chip* c, id e, id from, u64 at, u32 n, u32 most, u32 each) {
    const u32 p[] = {n, most, (u32)c->most_draw, (u32)c->most_submit, each}, zero = 0;
    const MtlSize one = {1, 1, 1};
    const Slice to    = chip_room(c, 5 * sizeof(u32));
    id check          = checker(c);
    if (!c->tally.p)
        c->tally = chip_stream(c, &zero, sizeof zero);
    if (!check || !to.p || !c->tally.p)
        return to;
    SEND(void, (id), e, "setComputePipelineState:", check);
    SEND(void, (id, NSUInt, NSUInt), e, "setBuffer:offset:atIndex:", from, at, CHECK_FROM);
    SEND(void, (id, NSUInt, NSUInt), e, "setBuffer:offset:atIndex:", to.buffer, to.at, CHECK_TO);
    SEND(void, (id, NSUInt, NSUInt), e, "setBuffer:offset:atIndex:", c->tally.buffer, c->tally.at,
         CHECK_SPENT);
    SEND(void, (const void*, NSUInt, NSUInt), e, "setBytes:length:atIndex:", p, sizeof p,
         CHECK_LIMIT);
    SEND(void, (MtlSize, MtlSize), e, "dispatchThreadgroups:threadsPerThreadgroup:", one, one);
    return to;
}

/**
 * Check the numbers of all indirect draws of the pass that begins, whose commands are ahead.
 * @param c (Chip*)
 * @return (void)
 */
static void check_ahead(Chip* c) {
    id e            = NULL;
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
        const Thing* indices = g->index_bytes ? chip_thing(c, g->index_buffer, THING_BUFFER) : NULL;
        const u32 n          = g->index_bytes ? INDEXED : PLAIN;
        id from              = reads(c, g->indirect, g->indirect_at, n * 4);
        if (!from || (g->index_bytes && (!indices || g->index_at > indices->size))) {
            damaged(c, "numbers or indices that are not there");
            break;
        }
        const u64 most =
            indices ? MIN((indices->size - g->index_at) / g->index_bytes, UINT32_MAX) : 0;
        if (!e)
            e = ASK(id, chip_commands(c), "computeCommandEncoder");
        vec_push(&c->checked, check_numbers(c, e, from, g->indirect_at, n, (u32)most, 1));
    }
    if (e)
        ASK(void, e, "endEncoding");
}

/**
 * Begin a pass that draws.
 * @param c (Chip*)
 * @param g (const GpuPass*)
 * @return (void)
 */
static void begin_render(Chip* c, const GpuPass* g) {
    typedef struct Clear {
        f64 v[4];
    } Clear;

    chip_end_encoder(c);
    id pass   = ASK(id, CLS("MTLRenderPassDescriptor"), "renderPassDescriptor");
    id colors = ASK(id, pass, "colorAttachments");
    for (int i = 0; i < GPU_TARGETS; i++) {
        const GpuPassTarget* t = &g->color[i];
        if (!t->view)
            continue;
        Clear clear;
        memcpy(clear.v, t->clear, sizeof clear.v);
        attach(c, AT(colors, i), t);
        SEND(void, (Clear), AT(colors, i), "setClearColor:", clear);
    }
    if (g->depth.view) {
        id at = ASK(id, pass, "depthAttachment");
        attach(c, at, &g->depth);
        SEND(void, (f64), at, "setClearDepth:", g->depth.clear[0]);
    }
    if (g->stencil.view) {
        id at = ASK(id, pass, "stencilAttachment");
        attach(c, at, &g->stencil);
        SEND(void, (u32), at, "setClearStencil:", (u32)g->stencil.clear[0]);
    }
    Thing* seen = g->seen ? chip_thing(c, g->seen, THING_BUFFER) : NULL;
    if (seen) {
        SEND(void, (id), pass, "setVisibilityResultBuffer:", seen->main);
        seen->used = seen->written = c->batch;
    }
    check_ahead(c);
    if (c->lost)
        return;
    c->render = SEND(id, (id), chip_commands(c), "renderCommandEncoderWithDescriptor:", pass);
    ASK(id, c->render, "retain");
    note_discards(c, g);
    memset(c->sizes, 0, sizeof c->sizes);
    memset(c->sizes_new, 1, sizeof c->sizes_new);
    depth_range(c, 0, 1);
}

/**
 * Begin a pass that computes.
 * @param c (Chip*)
 * @return (void)
 */
static void begin_compute(Chip* c) {
    chip_end_encoder(c);
    c->compute = ASK(id, chip_commands(c), "computeCommandEncoder");
    ASK(id, c->compute, "retain");
    memset(c->sizes, 0, sizeof c->sizes);
    memset(c->sizes_new, 1, sizeof c->sizes_new);
}

/**
 * Set what is fixed for a while in a pass.
 * @param c (Chip*)
 * @param g (const GpuState*)
 * @return (void)
 */
static void set_state(Chip* c, const GpuState* g) {
    typedef struct Viewport {
        f64 v[6];
    } Viewport;

    typedef struct Scissor {
        NSUInt x, y, w, h;
    } Scissor;

    id e = c->render;
    Viewport v;
    if (!e) {
        damaged(c, "a state outside a pass");
        return;
    }
    switch ((GpuStateKind)g->kind) {
    case GPU_STATE_VIEWPORT:
        depth_range(c, g->f[4], g->f[5]);
        for (int i = 0; i < 6; i++)
            v.v[i] = (f64)g->f[i];
        SEND(void, (Viewport), e, "setViewport:", v);
        break;
    case GPU_STATE_SCISSOR:
        SEND(void, (Scissor), e,
             "setScissorRect:", ((Scissor){g->u[0], g->u[1], g->u[2], g->u[3]}));
        break;
    case GPU_STATE_BLEND:
        SEND(void, (f32, f32, f32, f32), e, "setBlendColorRed:green:blue:alpha:", g->f[0], g->f[1],
             g->f[2], g->f[3]);
        break;
    case GPU_STATE_STENCIL:
        SEND(void, (u32), e, "setStencilReferenceValue:", g->u[0]);
        break;
    case GPU_STATE_SEEN:
        SEND(void, (NSUInt, NSUInt), e,
             "setVisibilityResultMode:offset:", g->u[0] ? SEEN_COUNTS : 0,
             g->u[0] ? (g->u[0] - 1) * 8ul : 0);
        break;
    }
}

/**
 * Make a pipeline the one that is used from now on.
 * @param c (Chip*)
 * @param number (u32)
 * @return (void)
 */
static void use(Chip* c, u32 number) {
    const Thing* t   = chip_thing(c, number, THING_PIPELINE);
    c->pass_pipeline = NULL;
    if (!t || (!c->render && !c->compute)) {
        damaged(c, "no pipeline");
        return;
    }
    if (t->failed)
        return;
    c->pass_pipeline     = t;
    const GpuPipeline* g = t->pipeline;
    if (!c->render) {
        SEND(void, (id), c->compute, "setComputePipelineState:", t->main);
        return;
    }
    SEND(void, (id), c->render, "setRenderPipelineState:", t->main);
    SEND(void, (id), c->render, "setDepthStencilState:", t->depth);
    SEND(void, (NSUInt), c->render, "setCullMode:", g->cull);
    SEND(void, (NSUInt), c->render, "setFrontFacingWinding:", g->front);
    SEND(void, (NSUInt), c->render, "setDepthClipMode:", g->unclipped);
    SEND(void, (f32, f32, f32), c->render, "setDepthBias:slopeScale:clamp:", g->bias, g->slope,
         g->clamp);
}

/**
 * Bind one thing for one stage.
 * @param c (Chip*)
 * @param b (const GpuBind*)
 * @return (void)
 */
static void bind(Chip* c, const GpuBind* b) {
    static const char* const names[3][3] = {
        {"setVertexBuffer:offset:atIndex:", "setVertexTexture:atIndex:",
         "setVertexSamplerState:atIndex:"},
        {"setFragmentBuffer:offset:atIndex:", "setFragmentTexture:atIndex:",
         "setFragmentSamplerState:atIndex:"},
        {"setBuffer:offset:atIndex:", "setTexture:atIndex:", "setSamplerState:atIndex:"}};
    static const u8 most[] = {SIZES_SLOT, 128, 16};
    id e                   = b->stage == GPU_STAGE_COMPUTE ? c->compute : c->render;
    if (!e || b->stage > GPU_STAGE_COMPUTE || b->kind > GPU_BIND_SAMPLER ||
        b->slot >= most[b->kind]) {
        damaged(c, "a binding of no kind");
        return;
    }
    const char* name = names[b->stage][b->kind];
    if (b->kind != GPU_BIND_BUFFER) {
        const Thing* t =
            chip_thing(c, b->id, b->kind == GPU_BIND_TEXTURE ? THING_VIEW : THING_SAMPLER);
        if (!t)
            damaged(c, "a binding to nothing");
        else
            MSG(void, e, name, t->main, (NSUInt)b->slot);
        return;
    }
    Thing* t = chip_thing(c, b->id, THING_BUFFER);
    if (b->id && (!t || b->at > t->size || b->size > t->size - b->at)) {
        damaged(c, "a binding outside its buffer");
        return;
    }
    c->sizes[b->stage][b->slot] = t ? (u32)MIN(b->size, UINT32_MAX) : 0;
    c->sizes_new[b->stage]      = true;
    if (!t)
        return;
    MSG(void, e, name, t->main, (NSUInt)b->at, (NSUInt)b->slot);
    t->used = c->batch;
    if (b->written)
        t->written = c->batch;
}

/**
 * Tell the programs how large their buffers are, if that has changed.
 * @param c (Chip*)
 * @return (void)
 */
static void send_sizes(Chip* c) {
    static const char* const names[] = {
        "setVertexBytes:length:atIndex:", "setFragmentBytes:length:atIndex:",
        "setBytes:length:atIndex:"};
    for (int i = c->compute ? GPU_STAGE_COMPUTE : 0; i <= (c->compute ? GPU_STAGE_COMPUTE : 1);
         i++) {
        if (c->sizes_new[i])
            MSG(void, c->compute ? c->compute : c->render, names[i], (const void*)c->sizes[i],
                (NSUInt)sizeof c->sizes[i], (NSUInt)SIZES_SLOT);
        c->sizes_new[i] = false;
    }
}

/**
 * Draw.
 * @param c (Chip*)
 * @param g (const GpuShapes*)
 * @return (void)
 */
static void shapes(Chip* c, const GpuShapes* g) {
    const bool looked_at = g->indirect != 0;
    const size_t which   = c->next_checked;
    c->next_checked += looked_at;
    if (!c->render || !c->pass_pipeline)
        return;
    const NSUInt primitive = c->pass_pipeline->pipeline->primitive;
    const NSUInt type      = g->index_bytes == 4;
    const u64 bytes        = g->indirect ? 0 : (u64)g->count * g->index_bytes;
    id indices             = g->index_bytes ? reads(c, g->index_buffer, g->index_at, bytes) : NULL;
    if (c->lost || (!g->indirect && !chip_spend(c, (u64)g->count * g->instances)))
        return;
    send_sizes(c);
    if (looked_at && which >= c->checked.n) {
        damaged(c, "a draw that was not looked at");
    } else if (looked_at && indices) {
        const Slice s = c->checked.p[which];
        SEND(void, (NSUInt, NSUInt, id, NSUInt, id, NSUInt), c->render,
             "drawIndexedPrimitives:indexType:indexBuffer:indexBufferOffset:indirectBuffer:"
             "indirectBufferOffset:",
             primitive, type, indices, g->index_at, s.buffer, s.at);
    } else if (looked_at) {
        const Slice s = c->checked.p[which];
        SEND(void, (NSUInt, id, NSUInt), c->render,
             "drawPrimitives:indirectBuffer:indirectBufferOffset:", primitive, s.buffer, s.at);
    } else if (indices)
        SEND(void, (NSUInt, NSUInt, NSUInt, id, NSUInt, NSUInt, long, NSUInt), c->render,
             "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:"
             "instanceCount:baseVertex:baseInstance:",
             primitive, g->count, type, indices, g->index_at, g->instances, g->base,
             g->first_instance);
    else
        SEND(void, (NSUInt, NSUInt, NSUInt, NSUInt, NSUInt), c->render,
             "drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:", primitive,
             g->first, g->count, g->instances, g->first_instance);
}

/**
 * Compute.
 * @param c (Chip*)
 * @param g (const GpuDispatch*)
 * @return (void)
 */
static void dispatch(Chip* c, const GpuDispatch* g) {
    if (!c->compute || !c->pass_pipeline)
        return;
    const u32* w       = c->pass_pipeline->pipeline->workgroup;
    const MtlSize each = {w[0], w[1], w[2]}, all = {g->n[0], g->n[1], g->n[2]};
    id indirect   = g->indirect ? reads(c, g->indirect, g->indirect_at, 12) : NULL;
    const u32 one = w[0] * w[1] * w[2];
    if (c->lost || (!g->indirect && !chip_spend(c, (u64)g->n[0] * g->n[1] * g->n[2] * one)))
        return;
    send_sizes(c);
    if (indirect) {
        const Slice s =
            check_numbers(c, c->compute, indirect, g->indirect_at, WORKGROUPS, 65535, one);
        SEND(void, (id), c->compute, "setComputePipelineState:", c->pass_pipeline->main);
        SEND(void, (id, NSUInt, MtlSize), c->compute,
             "dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:",
             s.buffer, s.at, each);
    } else
        SEND(void, (MtlSize, MtlSize), c->compute,
             "dispatchThreadgroups:threadsPerThreadgroup:", all, each);
}

/**
 * Copy between a buffer and a texture, a layer at a time.
 * @param c (Chip*)
 * @param g (const GpuPicture*)
 * @return (void)
 */
static void picture(Chip* c, const GpuPicture* g) {
    const GpuRegion* r = &g->r;
    const Thing* t     = chip_thing(c, r->id, THING_TEXTURE);
    Thing* b           = chip_thing(c, g->buffer, THING_BUFFER);
    if (!t || !b || !t->main || g->at > b->size) {
        damaged(c, "a copy of nothing");
        return;
    }
    const bool deep = t->t.shape == GLSL_3D;
    for (u32 i = 0; i < r->d; i++) {
        const NSUInt at      = g->at + (u64)i * r->image_bytes;
        const NSUInt slice   = deep ? 0 : r->z + i;
        const MtlOrigin from = {r->x, r->y, deep ? r->z + i : 0};
        const MtlSize size   = {r->w, r->h_, 1};
        if (g->out)
            SEND(void, (id, NSUInt, NSUInt, MtlOrigin, MtlSize, id, NSUInt, NSUInt, NSUInt, NSUInt),
                 chip_blit(c),
                 "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:"
                 "destinationOffset:destinationBytesPerRow:destinationBytesPerImage:options:",
                 t->main, slice, r->level, from, size, b->main, at, r->row_bytes, r->image_bytes,
                 r->part);
        else
            SEND(void, (id, NSUInt, NSUInt, NSUInt, MtlSize, id, NSUInt, NSUInt, MtlOrigin, NSUInt),
                 chip_blit(c),
                 "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
                 "toTexture:destinationSlice:destinationLevel:destinationOrigin:options:",
                 b->main, at, r->row_bytes, r->image_bytes, size, t->main, slice, r->level, from,
                 r->part);
    }
    b->used = c->batch;
    if (g->out)
        b->written = c->batch;
}

/**
 * Make a part of a buffer zero.
 * @param c (Chip*)
 * @param g (const GpuFill*)
 * @return (void)
 */
static void fill(Chip* c, const GpuFill* g) {
    Thing* t = chip_thing(c, g->id, THING_BUFFER);
    if (!t || g->at > t->size || g->size > t->size - g->at) {
        damaged(c, "filling what is not there");
        return;
    }
    if (g->size)
        SEND(void, (id, NSRange_, u8), chip_blit(c), "fillBuffer:range:value:", t->main,
             ((NSRange_){g->at, g->size}), 0);
    t->used = t->written = c->batch;
}

/**
 * Do a command of gpu_work.h.
 * @param c (Chip*)
 * @param h (const GpuHead*)
 * @param data (const u8*)
 * @return (void)
 */
void chip_work_command(Chip* c, const GpuHead* h, const u8* data) {
    switch ((GpuOp)h->op) {
    case GPU_VIEW_NEW:
        view_new(c, (const void*)h);
        break;
    case GPU_SAMPLER_NEW:
        sampler_new(c, (const void*)h);
        break;
    case GPU_PIPELINE_NEW:
        pipeline_new(c, (const void*)h, (const char*)data);
        break;
    case GPU_STATUS:
        status(c, (const void*)h);
        break;
    case GPU_PASS:
        begin_render(c, (const void*)h);
        break;
    case GPU_COMPUTE:
        begin_compute(c);
        break;
    case GPU_END:
        chip_end_encoder(c);
        break;
    case GPU_STATE:
        set_state(c, (const void*)h);
        break;
    case GPU_USE:
        use(c, ((const GpuUse*)h)->id);
        break;
    case GPU_BIND:
        for (size_t i = 0; i < h->ndata / sizeof(GpuBind) && !c->lost; i++)
            bind(c, (const GpuBind*)(const void*)data + i);
        break;
    case GPU_SHAPES:
        shapes(c, (const void*)h);
        break;
    case GPU_DISPATCH:
        dispatch(c, (const void*)h);
        break;
    case GPU_PICTURE:
        picture(c, (const void*)h);
        break;
    case GPU_FILL:
        fill(c, (const void*)h);
        break;
    default:
        break;
    }
}
