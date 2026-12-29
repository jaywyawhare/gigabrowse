#include "metal.h"

enum {
    LOAD_LOAD           = 1,
    LOAD_CLEAR          = 2,
    STORE_STORE         = 1,
    STORE_RESOLVE       = 3,
    TYPE_UINT           = 33,
    FORMAT_DEPTH        = 250,
    FORMAT_BOTH         = 260,
    FORMAT_STENCIL      = 253,
    FORMAT_STENCIL_VIEW = 261,
    PIPELINES_MAX       = 4096,
    SEEN_ANY            = 1,
    RESOURCE_WRITE      = 2,
    FACE_CLOCKWISE      = 0,
    FACE_COUNTER        = 1
};

typedef struct PipelineKey {
    u32 format[GLSL_ATTRIBS];
    u32 captures;
    u32 color[GPU_TARGETS];
    u32 depth, stencil, samples;
    u8 write[GPU_TARGETS];
    u8 blend[7], coverage;
} PipelineKey;

typedef struct ToolKey {
    u32 color[GPU_TARGETS];
    u8 base[GPU_TARGETS], write[GPU_TARGETS];
    u32 depth, stencil, samples;
    u8 copy, look;
    u8 to_depth, to_stencil;
} ToolKey;

/**
 * Let go of what was made for a key.
 * @param p (Pipeline*)
 * @return (void)
 */
void chip_forget_pipeline(Pipeline* p) {
    if (p->state)
        ASK(void, p->state, "release");
    free(p->key);
}

/**
 * Find what was made for a key; NULL: a new empty place for it.
 * @param list (void*)
 * @param key (const void*)
 * @param n (size_t)
 * @param found (bool*)
 * @return (id*)
 */
static id* cached(void* list, const void* key, size_t n, bool* found) {
    VEC(Pipeline)* v = list;
    const u64 hash   = str_hash(str_n(key, n));
    *found           = true;
    for (size_t i = v->n; i-- > 0;)
        if (v->p[i].hash == hash && !memcmp(v->p[i].key, key, n))
            return &v->p[i].state;
    *found = false;
    if (v->n >= PIPELINES_MAX) {
        for (size_t i = 0; i < v->n; i++)
            chip_forget_pipeline(&v->p[i]);
        v->n = 0;
    }
    vec_push(v, (Pipeline){.hash = hash, .key = memcpy(xmalloc(n), key, n)});
    return &vec_last(v).state;
}

/**
 * Compile Metal source in the system's default version, the only one that needs no files.
 * @param c (Chip*)
 * @param text (const char*)
 * @param n (size_t)
 * @param invariant (bool)
 * @param strict (bool)
 * @return (id)
 */
id chip_compile(Chip* c, const char* text, size_t n, bool invariant, bool strict) {
    id error = NULL, source = cf_text(text, n);
    id how = NEW("MTLCompileOptions");
    SEND(void, (BOOL), how, "setPreserveInvariance:", invariant);
    if (strict)
        SEND(void, (BOOL), how, "setFastMathEnabled:", NO);
    id lib = SEND(id, (id, id, id*), c->device, "newLibraryWithSource:options:error:", source, how,
                  &error);
    if (!lib)
        chip_say_error(c, "a program does not compile", error);
    ASK(void, how, "release");
    CFRelease(source);
    return lib;
}

/**
 * Take a program in.
 * @param c (Chip*)
 * @param g (const GpuProgram*)
 * @param text (const char*)
 * @return (void)
 */
void chip_program_new(Chip* c, const GpuProgram* g, const char* text) {
    Thing* t = chip_new_thing(c, g->id, THING_PROGRAM);
    if (!t)
        return;
    t->main   = chip_compile(c, text, g->h.ndata, g->invariant, g->strict);
    t->failed = !t->main;
}

/**
 * Return the format of an attachment, 0 when there is none.
 * @param c (Chip*)
 * @param a (const GpuAttachment*)
 * @return (u32)
 */
static u32 format_of(Chip* c, const GpuAttachment* a) {
    const Thing* t = chip_thing(c, a->id, THING_TEXTURE);
    return t && t->main ? t->t.format : 0;
}

/**
 * Describe an attachment to a pass.
 * @param c (Chip*)
 * @param at (id)
 * @param a (const GpuAttachment*)
 * @param clear (bool)
 * @return (void)
 */
static void attach(Chip* c, id at, const GpuAttachment* a, bool clear) {
    const Thing* t = chip_thing(c, a->id, THING_TEXTURE);
    if (!t || !t->main)
        return;
    const bool deep = t->t.shape == GLSL_3D;
    SEND(void, (id), at, "setTexture:", t->main);
    SEND(void, (NSUInt), at, "setLevel:", MIN(a->level, t->t.levels - 1u));
    if (deep)
        SEND(void, (NSUInt), at, "setDepthPlane:", a->z);
    else if (t->t.shape != GLSL_2D)
        SEND(void, (NSUInt), at, "setSlice:", a->z);
    SEND(void, (NSUInt), at, "setLoadAction:", clear ? LOAD_CLEAR : LOAD_LOAD);
    SEND(void, (NSUInt), at, "setStoreAction:", STORE_STORE);
}

/**
 * Return four numbers as a colour to clear with, whatever they stand for.
 * @param g (const GpuClear*)
 * @param i (int)
 * @return (CGRect)
 */
static CGRect clear_color(const GpuClear* g, int i) {
    f64 v[4];
    for (int k = 0; k < 4; k++) {
        const u32 bits = g->color[i][k];
        f32 f;
        memcpy(&f, &bits, 4);
        v[k] = g->base[i] == GL_BASE_FLOAT ? (f64)f
               : g->base[i] == GL_BASE_INT ? (f64)(i32)bits
                                           : (f64)bits;
    }
    return CGRectMake(v[0], v[1], v[2], v[3]);
}

/**
 * Begin to draw into the target, with the clear that waits.
 * @param c (Chip*)
 * @return (id)
 */
static id begin(Chip* c) {
    if (c->render)
        return c->render;
    const GpuClear none = {0};
    const GpuClear* g   = c->has_pending ? &c->pending : &none;
    c->has_pending      = false;
    chip_end_encoder(c);
    id pass   = ASK(id, CLS("MTLRenderPassDescriptor"), "renderPassDescriptor");
    id colors = ASK(id, pass, "colorAttachments");
    for (int i = 0; i < GPU_TARGETS; i++)
        if (format_of(c, &c->target.color[i])) {
            attach(c, AT(colors, i), &c->target.color[i], g->base[i]);
            if (g->base[i])
                SEND(void, (CGRect), AT(colors, i), "setClearColor:", clear_color(g, i));
        }
    if (format_of(c, &c->target.depth)) {
        id at = ASK(id, pass, "depthAttachment");
        attach(c, at, &c->target.depth, g->depth);
        SEND(void, (f64), at, "setClearDepth:", (f64)g->to_depth);
    }
    if (format_of(c, &c->target.stencil)) {
        id at = ASK(id, pass, "stencilAttachment");
        attach(c, at, &c->target.stencil, g->stencil);
        SEND(void, (u32), at, "setClearStencil:", g->to_stencil);
    }
    if (!c->seen)
        c->seen = SEND(id, (NSUInt, NSUInt), c->device,
                       "newBufferWithLength:options:", QUERY_SLOTS * 8, 0);
    SEND(void, (id), pass, "setVisibilityResultBuffer:", c->seen);
    c->render = SEND(id, (id), chip_commands(c), "renderCommandEncoderWithDescriptor:", pass);
    if (!c->render) {
        c->lost = true;
        return NULL;
    }
    ASK(id, c->render, "retain");
    c->dirty = DIRTY_ALL;
    return c->render;
}

/**
 * Do a clear that waits, also when nothing is drawn after it.
 * @param c (Chip*)
 * @return (void)
 */
void chip_flush_clear(Chip* c) {
    if (c->has_pending)
        begin(c);
}

/**
 * Choose what is drawn into.
 * @param c (Chip*)
 * @param g (const GpuTarget*)
 * @return (void)
 */
void chip_target(Chip* c, const GpuTarget* g) {
    if (c->target_known &&
        !memcmp(c->target.color, g->color, sizeof *g - offsetof(GpuTarget, color)))
        return;
    chip_flush_clear(c);
    chip_end_encoder(c);
    c->target       = *g;
    c->target_known = true;
}

/**
 * Write and compile the program of a tool: a rectangle that is filled, or shows a texture.
 * @param c (Chip*)
 * @param k (const ToolKey*)
 * @return (id)
 */
static id tool_library(Chip* c, const ToolKey* k) {
    static const char* const names[] = {"", "", "int", "uint", "float"};
    Buf b                            = {0};
    buf_puts(&b, S("#include <metal_stdlib>\nusing namespace metal;\n"
                   "struct P{float4 to,from;float z;uint level;};struct V{float4 p [[position]];"
                   "float2 t;};\nvertex V vs(uint i [[vertex_id]],constant P& a [[buffer(0)]]){"
                   "float2 c=float2(i&1,i>>1);V o;o.p=float4(mix(a.to.xy,a.to.zw,c),a.z,1);\n"
                   "o.t=mix(a.from.xy,a.from.zw,c);return o;}\nstruct O{"));
    for (int i = 0; i < GPU_TARGETS; i++)
        if (k->base[i])
            buf_printf(&b, "%s4 c%d [[color(%d)]];", names[k->base[i]], i, i);
    if (k->to_depth)
        buf_puts(&b, S("float d [[depth(any)]];"));
    if (k->to_stencil)
        buf_puts(&b, S("uint d [[stencil]];"));
    bool any = k->to_depth || k->to_stencil;
    for (int i = 0; i < GPU_TARGETS; i++)
        any |= k->base[i] != 0;
    buf_printf(&b, "};\nfragment %s fs(V in [[stage_in]]", any ? "O" : "void");
    if (k->copy)
        buf_printf(&b,
                   ",texture2d<%s> t [[texture(0)]],sampler s [[sampler(0)]]){%s4 v="
                   "t.sample(s,in.t,level(0));",
                   names[k->copy], names[k->copy]);
    else
        buf_puts(&b, S(",constant uint4* v [[buffer(0)]]){"));
    static const char* const looks[] = {"", "v.a=1;", "v=v.aaaa;", "v.g=v.a;"};
    if (k->copy)
        buf_puts(&b, str_c(looks[k->look & 3]));
    if (any)
        buf_puts(&b, S("O o;"));
    for (int i = 0; i < GPU_TARGETS; i++)
        if (k->base[i] && k->copy)
            buf_printf(&b, "o.c%d=%s4(v);", i, names[k->base[i]]);
        else if (k->base[i])
            buf_printf(&b, "o.c%d=as_type<%s4>(v[%d]);", i, names[k->base[i]], i);
    if (k->to_depth || k->to_stencil)
        buf_puts(&b, S("o.d=v.x;"));
    buf_puts(&b, any ? S("return o;}\n") : S("}\n"));
    id lib = chip_compile(c, b.p, b.n, false, false);
    buf_free(&b);
    return lib;
}

/**
 * Return a function of a library, to be released.
 * @param lib (id)
 * @param name (const char*)
 * @return (id)
 */
id chip_function(id lib, const char* name) {
    CFStringRef s = (CFStringRef)cf_text(name, strlen(name));
    id f          = SEND(id, (id), lib, "newFunctionWithName:", (id)s);
    CFRelease(s);
    return f;
}

/**
 * Set the formats of the target in the description of a pipeline.
 * @param d (id)
 * @param color (const u32[GPU_TARGETS])
 * @param write (const u8[GPU_TARGETS])
 * @param depth (u32)
 * @param stencil (u32)
 * @param samples (u32)
 * @return (void)
 */
static void set_formats(id d, const u32 color[GPU_TARGETS], const u8 write[GPU_TARGETS], u32 depth,
                        u32 stencil, u32 samples) {
    id colors = ASK(id, d, "colorAttachments");
    for (int i = 0; i < GPU_TARGETS; i++) {
        SEND(void, (NSUInt), AT(colors, i), "setPixelFormat:", color[i]);
        const u8 w = write[i];
        SEND(void, (NSUInt), AT(colors, i),
             "setWriteMask:", (w & 1u) << 3 | (w & 2u) << 1 | (w & 4u) >> 1 | (w & 8u) >> 3);
    }
    SEND(void, (NSUInt), d, "setDepthAttachmentPixelFormat:", depth);
    SEND(void, (NSUInt), d, "setStencilAttachmentPixelFormat:", stencil);
    SEND(void, (NSUInt), d, "setRasterSampleCount:", MAX(samples, 1));
}

/**
 * Make a pipeline from its description, which goes.
 * @param c (Chip*)
 * @param d (id)
 * @return (id)
 */
static id finish_pipeline(Chip* c, id d) {
    id error = NULL;
    id state =
        SEND(id, (id, id*), c->device, "newRenderPipelineStateWithDescriptor:error:", d, &error);
    if (!state)
        chip_say_error(c, "a pipeline cannot be made", error);
    ASK(void, d, "release");
    return state;
}

/**
 * Return the pipeline of a tool.
 * @param c (Chip*)
 * @param k (const ToolKey*)
 * @return (id)
 */
static id tool(Chip* c, const ToolKey* k) {
    bool found;
    id* at = cached(&c->tools, k, sizeof *k, &found);
    if (found)
        return *at;
    id lib = tool_library(c, k);
    if (!lib)
        return NULL;
    id d = NEW("MTLRenderPipelineDescriptor"), vs = chip_function(lib, "vs"),
       fs = chip_function(lib, "fs");
    SEND(void, (id), d, "setVertexFunction:", vs);
    SEND(void, (id), d, "setFragmentFunction:", fs);
    set_formats(d, k->color, k->write, k->depth, k->stencil, k->samples);
    ASK(void, vs, "release");
    ASK(void, fs, "release");
    ASK(void, lib, "release");
    return *at = finish_pipeline(c, d);
}

typedef struct DepthKey {
    GpuFace face[2];
    u8 func, write, stencil, pad;
} DepthKey;

/**
 * Return the state for depth and stencil.
 * @param c (Chip*)
 * @param k (const DepthKey*)
 * @return (id)
 */
static id depth_state(Chip* c, const DepthKey* k) {
    bool found;
    id* at = cached(&c->depths, k, sizeof *k, &found);
    if (found)
        return *at;
    id d = NEW("MTLDepthStencilDescriptor");
    SEND(void, (NSUInt), d, "setDepthCompareFunction:", k->func);
    SEND(void, (BOOL), d, "setDepthWriteEnabled:", k->write);
    for (int i = 0; k->stencil && i < 2; i++) {
        id s = NEW("MTLStencilDescriptor");
        SEND(void, (NSUInt), s, "setStencilCompareFunction:", k->face[i].func);
        SEND(void, (NSUInt), s, "setStencilFailureOperation:", k->face[i].fail);
        SEND(void, (NSUInt), s, "setDepthFailureOperation:", k->face[i].zfail);
        SEND(void, (NSUInt), s, "setDepthStencilPassOperation:", k->face[i].pass);
        SEND(void, (u32), s, "setReadMask:", k->face[i].read);
        SEND(void, (u32), s, "setWriteMask:", k->face[i].write);
        if (i)
            SEND(void, (id), d, "setBackFaceStencil:", s);
        else
            SEND(void, (id), d, "setFrontFaceStencil:", s);
        ASK(void, s, "release");
    }
    *at = SEND(id, (id), c->device, "newDepthStencilStateWithDescriptor:", d);
    ASK(void, d, "release");
    return *at;
}

typedef struct ToolArgs {
    f32 to[4], from[4];
    f32 z;
    u32 level, pad[2];
} ToolArgs;

typedef struct Viewport {
    f64 x, y, w, h, near_z, far_z;
} Viewport;

/**
 * Draw the rectangle of a tool.
 * @param c (Chip*)
 * @param e (id)
 * @param a (const ToolArgs*)
 * @param w (u32)
 * @param h (u32)
 * @param clip (const u32[4])
 * @return (void)
 */
static void draw_tool(Chip* c, id e, const ToolArgs* a, u32 w, u32 h, const u32 clip[4]) {
    SEND(void, (Viewport), e, "setViewport:", ((Viewport){0, 0, w, h, 0, 1}));

    typedef struct Clip {
        NSUInt x, y, w, h;
    } Clip;

    SEND(void, (Clip), e, "setScissorRect:", ((Clip){clip[0], clip[1], clip[2], clip[3]}));
    SEND(void, (const void*, NSUInt, NSUInt), e, "setVertexBytes:length:atIndex:", a, sizeof *a, 0);
    SEND(void, (NSUInt), e, "setCullMode:", 0);
    SEND(void, (f32, f32, f32), e, "setDepthBias:slopeScale:clamp:", 0, 0, 0);
    SEND(void, (NSUInt, NSUInt, NSUInt), e, "drawPrimitives:vertexStart:vertexCount:", 4, 0, 4);
}

/**
 * Clear a part of the target, or some channels or bits, by drawing.
 * @param c (Chip*)
 * @param g (const GpuClear*)
 * @return (void)
 */
static void clear_by_drawing(Chip* c, const GpuClear* g) {
    id e      = begin(c);
    ToolKey k = {.samples = MAX(c->target.samples, 1),
                 .depth   = format_of(c, &c->target.depth),
                 .stencil = format_of(c, &c->target.stencil)};
    for (int i = 0; i < GPU_TARGETS; i++) {
        k.color[i] = format_of(c, &c->target.color[i]);
        k.base[i]  = k.color[i] ? g->base[i] : 0;
        k.write[i] = k.base[i] ? g->write[i] : 0;
    }
    DepthKey d = {.func = 7, .write = g->depth && k.depth, .stencil = g->stencil && k.stencil};
    for (int i = 0; i < 2; i++)
        d.face[i] = (GpuFace){
            .func = 7, .fail = 2, .zfail = 2, .pass = 2, .read = 255, .write = g->stencil_mask};
    id p = e ? tool(c, &k) : NULL;
    if (!p)
        return;
    const ToolArgs a = {.to = {-1, -1, 1, 1}, .z = g->to_depth};
    SEND(void, (id), e, "setRenderPipelineState:", p);
    SEND(void, (id), e, "setDepthStencilState:", depth_state(c, &d));
    SEND(void, (u32), e, "setStencilReferenceValue:", g->to_stencil);
    SEND(void, (const void*, NSUInt, NSUInt), e, "setFragmentBytes:length:atIndex:", g->color,
         sizeof g->color, 0);
    if (c->slot_query)
        SEND(void, (NSUInt, NSUInt), e, "setVisibilityResultMode:offset:", 0, 0);
    c->slot_query = 0;
    draw_tool(c, e, &a, c->target.w, c->target.h_, g->scissor);
    c->last_pipeline = c->last_depth = NULL;
    c->dirty                         = DIRTY_ALL;
}

/**
 * Clear. All of the target at once is done by the next pass, for nothing.
 * @param c (Chip*)
 * @param g (const GpuClear*)
 * @return (void)
 */
void chip_clear(Chip* c, const GpuClear* g) {
    if (!c->target_known || !g->scissor[2] || !g->scissor[3])
        return;
    bool whole = !g->scissor[0] && !g->scissor[1] && g->scissor[2] == c->target.w &&
                 g->scissor[3] == c->target.h_ && (!g->stencil || (g->stencil_mask & 255) == 255);
    for (int i = 0; i < GPU_TARGETS; i++)
        whole &= !g->base[i] || g->write[i] == 15;
    if (!whole) {
        clear_by_drawing(c, g);
        return;
    }
    if (!c->has_pending) {
        chip_end_encoder(c);
        c->pending     = *g;
        c->has_pending = true;
        return;
    }
    for (int i = 0; i < GPU_TARGETS; i++)
        if (g->base[i]) {
            c->pending.base[i] = g->base[i];
            memcpy(c->pending.color[i], g->color[i], sizeof g->color[i]);
        }
    if (g->depth)
        c->pending.to_depth = g->to_depth;
    if (g->stencil)
        c->pending.to_stencil = g->to_stencil;
    c->pending.depth |= g->depth;
    c->pending.stencil |= g->stencil;
}

/**
 * Make the pipeline for a program and the state it is used in.
 * @param c (Chip*)
 * @param t (const Thing*)
 * @param k (const PipelineKey*)
 * @return (id)
 */
static id make_pipeline(Chip* c, const Thing* t, const PipelineKey* k) {
    id values = NEW("MTLFunctionConstantValues"), error = NULL;
    for (int i = 0; i <= GLSL_ATTRIBS; i++)
        SEND(void, (const void*, NSUInt, NSUInt), values,
             "setConstantValue:type:atIndex:", i < GLSL_ATTRIBS ? &k->format[i] : &k->captures,
             TYPE_UINT, i);
    CFStringRef name = (CFStringRef)cf_text("vs", 2);
    id vs = SEND(id, (id, id, id*), t->main, "newFunctionWithName:constantValues:error:", (id)name,
                 values, &error);
    CFRelease(name);
    ASK(void, values, "release");
    if (!vs) {
        chip_say_error(c, "a vertex function cannot be made", error);
        return NULL;
    }
    id d = NEW("MTLRenderPipelineDescriptor"), fs = chip_function(t->main, "fs");
    SEND(void, (id), d, "setVertexFunction:", vs);
    SEND(void, (id), d, "setFragmentFunction:", fs);
    set_formats(d, k->color, k->write, k->depth, k->stencil, k->samples);
    id colors = ASK(id, d, "colorAttachments");
    for (int i = 0; k->blend[0] && i < GPU_TARGETS; i++) {
        id at = AT(colors, i);
        if (!k->color[i])
            continue;
        SEND(void, (BOOL), at, "setBlendingEnabled:", YES);
        SEND(void, (NSUInt), at, "setRgbBlendOperation:", k->blend[1]);
        SEND(void, (NSUInt), at, "setAlphaBlendOperation:", k->blend[2]);
        SEND(void, (NSUInt), at, "setSourceRGBBlendFactor:", k->blend[3]);
        SEND(void, (NSUInt), at, "setDestinationRGBBlendFactor:", k->blend[4]);
        SEND(void, (NSUInt), at, "setSourceAlphaBlendFactor:", k->blend[5]);
        SEND(void, (NSUInt), at, "setDestinationAlphaBlendFactor:", k->blend[6]);
    }
    SEND(void, (BOOL), d, "setAlphaToCoverageEnabled:", k->coverage);
    ASK(void, vs, "release");
    if (fs)
        ASK(void, fs, "release");
    return finish_pipeline(c, d);
}

/**
 * Return the pipeline for a draw.
 * @param c (Chip*)
 * @param t (Thing*)
 * @param g (const GpuDraw*)
 * @return (id)
 */
static id pipeline(Chip* c, Thing* t, const GpuDraw* g) {
    const GpuRaster* r = &c->raster;
    PipelineKey k      = {.captures =
                              (g->captures ? GLSL_CAPTURES : 0) | (r->discard ? GLSL_NOTHING : 0),
                          .depth    = format_of(c, &c->target.depth),
                          .stencil  = format_of(c, &c->target.stencil),
                          .samples  = MAX(c->target.samples, 1),
                          .coverage = r->coverage};
    memcpy(k.format, c->arrays.format, sizeof k.format);
    if (r->blend) {
        const u8 blend[7] = {1,          r->blend_rgb, r->blend_alpha, r->src_rgb,
                             r->dst_rgb, r->src_alpha, r->dst_alpha};
        memcpy(k.blend, blend, sizeof blend);
    }
    for (int i = 0; i < GPU_TARGETS; i++) {
        k.color[i] = format_of(c, &c->target.color[i]);
        k.write[i] = k.color[i] ? r->write[i] : 0;
    }
    bool found;
    id* at = cached(&t->pipelines, &k, sizeof k, &found);
    return found ? *at : (*at = make_pipeline(c, t, &k));
}

/**
 * Return the state of a sampler.
 * @param c (Chip*)
 * @param s (const GpuSampler*)
 * @return (id)
 */
static id sampler(Chip* c, const GpuSampler* s) {
    GpuSampler k = *s;
    k.texture = k.base = k.top = k.stencil = 0;
    bool found;
    id* at = cached(&c->samplers, &k, sizeof k, &found);
    if (found)
        return *at;
    id d = NEW("MTLSamplerDescriptor");
    SEND(void, (NSUInt), d, "setMinFilter:", s->min);
    SEND(void, (NSUInt), d, "setMagFilter:", s->mag);
    SEND(void, (NSUInt), d, "setMipFilter:", s->mip);
    SEND(void, (NSUInt), d, "setSAddressMode:", s->wrap[0]);
    SEND(void, (NSUInt), d, "setTAddressMode:", s->wrap[1]);
    SEND(void, (NSUInt), d, "setRAddressMode:", s->wrap[2]);
    SEND(void, (NSUInt), d, "setMaxAnisotropy:", MAX(s->anisotropy, 1));
    SEND(void, (f32), d, "setLodMinClamp:", MAX(s->lod_min, 0));
    SEND(void, (f32), d, "setLodMaxClamp:", MAX(s->lod_max, MAX(s->lod_min, 0)));
    if (s->compare)
        SEND(void, (NSUInt), d, "setCompareFunction:", s->compare - 1u);
    *at = SEND(id, (id), c->device, "newSamplerStateWithDescriptor:", d);
    ASK(void, d, "release");
    return *at;
}

/* clang-format off */
#define BIND_BUFFER(e, stage, ...) ((stage) \
    ? SEND(void, (id, NSUInt, NSUInt), e, "setFragmentBuffer:offset:atIndex:", __VA_ARGS__) \
    : SEND(void, (id, NSUInt, NSUInt), e, "setVertexBuffer:offset:atIndex:", __VA_ARGS__))
/* clang-format on */

/**
 * Give a draw its textures.
 * @param c (Chip*)
 * @param e (id)
 * @return (void)
 */
static void bind_textures(Chip* c, id e) {
    for (int stage = 0; stage < 2; stage++)
        for (int i = 0; i < GLSL_SAMPLERS; i++) {
            const GpuSampler* s = &c->textures.s[stage][i];
            if (!s->texture && !s->top)
                continue;
            Thing* t = chip_thing(c, s->texture, THING_TEXTURE);
            id v     = t && t->main ? chip_view(c, t, s->base, s->top, s->stencil) : NULL;
            if (t)
                t->used = c->batch;
            if (!v)
                v = chip_empty(c, (GlslSampler){.shape  = s->base & 3,
                                                .shadow = s->base >> 2 & 1,
                                                .gives  = s->top});
            if (c->render != e)
                return;
            if (stage) {
                SEND(void, (id, NSUInt), e, "setFragmentTexture:atIndex:", v, i);
                SEND(void, (id, NSUInt), e, "setFragmentSamplerState:atIndex:", sampler(c, s), i);
            } else {
                SEND(void, (id, NSUInt), e, "setVertexTexture:atIndex:", v, i);
                SEND(void, (id, NSUInt), e, "setVertexSamplerState:atIndex:", sampler(c, s), i);
            }
        }
}

/**
 * Give a draw its uniforms and uniform blocks.
 * @param c (Chip*)
 * @param e (id)
 * @return (void)
 */
static void bind_uniforms(Chip* c, id e) {
    for (int stage = 0; stage < 2; stage++) {
        if (c->dirty & DIRTY_UNIFORMS && c->uniforms[stage].n) {
            const Slice s = chip_stream(c, c->uniforms[stage].p, c->uniforms[stage].n);
            BIND_BUFFER(e, stage, s.buffer, s.at, GLSL_BUFFER_UNIFORMS);
        }
        for (int i = 0; c->dirty & DIRTY_BLOCKS && i < GLSL_BLOCKS; i++) {
            Thing* t = chip_thing(c, c->blocks.b[stage][i].buffer, THING_BUFFER);
            if (!t || !t->main)
                continue;
            BIND_BUFFER(e, stage, t->main, c->blocks.b[stage][i].at, GLSL_BUFFER_BLOCKS + i);
            t->used = c->batch;
        }
    }
}

/**
 * Give a draw its attributes.
 * @param c (Chip*)
 * @param e (id)
 * @param g (const GpuDraw*)
 * @return (void)
 */
static void bind_arrays(Chip* c, id e, const GpuDraw* g) {
    GlslFetch f = {.first = g->first, .count = g->count, .number = g->number};
    memcpy(f.a, c->arrays.a, sizeof f.a);
    for (int i = 0; i < GLSL_FEEDBACKS && g->captures; i++) {
        Thing* t = chip_thing(c, g->capture[i], THING_BUFFER);
        if (!t || !t->main)
            continue;
        f.feedback[i] = ASK(u64, t->main, "gpuAddress") + g->capture_at[i];
        SEND(void, (id, NSUInt, NSUInt), e, "useResource:usage:stages:", t->main, RESOURCE_WRITE,
             1);
        t->used = t->written = c->batch;
    }
    SEND(void, (const void*, NSUInt, NSUInt), e, "setVertexBytes:length:atIndex:", &f, sizeof f,
         GLSL_BUFFER_FETCH);
    for (int i = 0; c->dirty & DIRTY_ARRAYS && i < GLSL_ATTRIBS; i++) {
        Thing* t = chip_thing(c, c->arrays.buffer[i], THING_BUFFER);
        if (!t || !t->main)
            continue;
        BIND_BUFFER(e, 0, t->main, 0, GLSL_BUFFER_ATTRIBS + i);
        t->used = c->batch;
    }
}

/**
 * Give a draw the state that rarely changes.
 * @param c (Chip*)
 * @param e (id)
 * @return (void)
 */
static void bind_raster(Chip* c, id e) {
    const GpuRaster* r = &c->raster;
    const bool depth   = format_of(c, &c->target.depth) && r->depth_test;
    DepthKey k         = {.func    = depth ? r->depth_func : 7,
                          .write   = depth && r->depth_write,
                          .stencil = r->stencil_test && format_of(c, &c->target.stencil)};
    if (k.stencil)
        memcpy(k.face, r->face, sizeof k.face);

    typedef struct Clip {
        NSUInt x, y, w, h;
    } Clip;

    const Viewport v = {r->viewport[0], r->viewport[1], r->viewport[2],
                        r->viewport[3], r->near_z,      r->far_z};
    SEND(void, (Viewport), e, "setViewport:", v);
    SEND(void, (Clip), e,
         "setScissorRect:", ((Clip){r->scissor[0], r->scissor[1], r->scissor[2], r->scissor[3]}));
    SEND(void, (id), e, "setDepthStencilState:", depth_state(c, &k));
    SEND(void, (u32, u32), e, "setStencilFrontReferenceValue:backReferenceValue:", r->ref_front,
         r->ref_back);
    SEND(void, (f32, f32, f32, f32), e, "setBlendColorRed:green:blue:alpha:", r->blend_color[0],
         r->blend_color[1], r->blend_color[2], r->blend_color[3]);
    SEND(void, (f32, f32, f32), e, "setDepthBias:slopeScale:clamp:", r->bias, r->slope, 0);
    SEND(void, (NSUInt), e, "setCullMode:", r->cull);
    SEND(void, (NSUInt), e, "setFrontFacingWinding:", r->clockwise ? FACE_COUNTER : FACE_CLOCKWISE);
}

/**
 * Have the chip count what is seen, for the query of this draw or none.
 * @param c (Chip*)
 * @param e (id)
 * @param query (u32)
 * @return (void)
 */
static void bind_query(Chip* c, id e, u32 query) {
    if (c->slot_query == query)
        return;
    Thing* t      = chip_thing(c, query, THING_QUERY);
    c->slot_query = query;
    if (!t) {
        SEND(void, (NSUInt, NSUInt), e, "setVisibilityResultMode:offset:", 0, 0);
        return;
    }
    c->slot = c->next_slot++ % QUERY_SLOTS;
    vec_push(&t->slots, c->slot);
    SEND(void, (NSUInt, NSUInt), e, "setVisibilityResultMode:offset:", SEEN_ANY, c->slot * 8ul);
}

/**
 * Draw.
 * @param c (Chip*)
 * @param g (const GpuDraw*)
 * @param indices (const u8*)
 * @return (void)
 */
void chip_draw(Chip* c, const GpuDraw* g, const u8* indices) {
    Thing* t = chip_thing(c, g->program, THING_PROGRAM);
    if (!t || t->failed || !c->target_known || !chip_spend(c, (u64)g->count * g->instances))
        return;
    id e = begin(c), p = e ? pipeline(c, t, g) : NULL;
    if (!p)
        return;
    if (c->dirty & DIRTY_TEXTURES) {
        bind_textures(c, e);
        for (int i = 0; c->render != e && i < GLSL_SAMPLERS * 2; i++) {
            e = begin(c);
            bind_textures(c, e);
        }
        if (c->render != e)
            return;
    }
    if (c->last_pipeline != p)
        SEND(void, (id), e, "setRenderPipelineState:", p);
    c->last_pipeline = p;
    if (c->dirty & DIRTY_RASTER)
        bind_raster(c, e);
    if (c->dirty & (DIRTY_UNIFORMS | DIRTY_BLOCKS))
        bind_uniforms(c, e);
    bind_arrays(c, e, g);
    bind_query(c, e, g->query);
    c->dirty = 0;
    if (!g->index_bytes) {
        SEND(void, (NSUInt, NSUInt, NSUInt, NSUInt), e,
             "drawPrimitives:vertexStart:vertexCount:instanceCount:", g->primitive, g->first,
             g->count, g->instances);
        return;
    }
    Thing* b      = chip_thing(c, g->index_buffer, THING_BUFFER);
    const u64 n   = (u64)g->count * g->index_bytes;
    const Slice s = g->index_buffer ? (Slice){.buffer = b ? b->main : NULL, .at = g->index_at}
                                    : chip_stream(c, indices, MIN(n, g->h.ndata));
    if (!s.buffer || (b ? s.at > b->size || n > b->size - s.at : n > g->h.ndata))
        return;
    if (b)
        b->used = c->batch;
    SEND(void, (NSUInt, NSUInt, NSUInt, id, NSUInt, NSUInt), e,
         "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:instanceCount:",
         g->primitive, g->count, g->index_bytes == 4, s.buffer, s.at, g->instances);
}

/**
 * Copy a rectangle to another size or format by drawing it.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_texture_draw(Chip* c, const GpuCopy* g) {
    Thing* from = chip_thing(c, g->from, THING_TEXTURE);
    Thing* to   = chip_thing(c, g->to, THING_TEXTURE);
    if (!from || !to || !from->main || !to->main || !g->clip[2] || !g->clip[3])
        return;
    chip_flush_clear(c);
    chip_end_encoder(c);
    const bool depth = g->mask == 16, stencil = g->mask == 32;
    const u32 tw = MAX(to->t.w >> g->to_level, 1), th = MAX(to->t.h_ >> g->to_level, 1);
    const u32 fw = MAX(from->t.w >> g->from_level, 1), fh = MAX(from->t.h_ >> g->from_level, 1);
    ToolKey k = {
        .samples = 1, .copy = g->base, .look = g->look, .to_depth = depth, .to_stencil = stencil};
    if (depth) {
        k.depth = to->t.format;
    } else if (stencil) {
        k.stencil = to->t.format;
    } else {
        k.color[0] = to->t.format;
        k.base[0]  = g->base;
        k.write[0] = g->mask;
    }
    id view = SEND(id, (NSUInt, NSUInt, NSRange_, NSRange_), from->main,
                   "newTextureViewWithPixelFormat:textureType:levels:slices:",
                   stencil ? FORMAT_STENCIL_VIEW : from->t.format, 2,
                   ((NSRange_){g->from_level, 1}), ((NSRange_){g->from_z, 1}));
    id p    = view ? tool(c, &k) : NULL;
    if (p) {
        id pass = ASK(id, CLS("MTLRenderPassDescriptor"), "renderPassDescriptor");
        attach(c,
               depth     ? ASK(id, pass, "depthAttachment")
               : stencil ? ASK(id, pass, "stencilAttachment")
                         : AT(ASK(id, pass, "colorAttachments"), 0),
               &(GpuAttachment){.id = g->to, .level = g->to_level, .z = g->to_z}, false);
        id e = SEND(id, (id), chip_commands(c), "renderCommandEncoderWithDescriptor:", pass);

        const f32* r     = g->rect;
        const ToolArgs a = {
            .to   = {r[4] / (f32)tw * 2 - 1, 1 - r[5] / (f32)th * 2, r[6] / (f32)tw * 2 - 1,
                     1 - r[7] / (f32)th * 2},
            .from = {r[0] / (f32)fw, r[1] / (f32)fh, r[2] / (f32)fw, r[3] / (f32)fh}};
        const GpuFace put = {
            .func = 7, .fail = 2, .zfail = 2, .pass = 2, .read = 255, .write = 255};
        DepthKey d = {.func = 7, .write = depth, .stencil = stencil};
        d.face[0] = d.face[1] = stencil ? put : (GpuFace){0};
        const GpuSampler sm   = {.min = g->smooth, .mag = g->smooth, .lod_max = 1};
        SEND(void, (id), e, "setRenderPipelineState:", p);
        SEND(void, (id), e, "setDepthStencilState:", depth_state(c, &d));
        SEND(void, (id, NSUInt), e, "setFragmentTexture:atIndex:", view, 0);
        SEND(void, (id, NSUInt), e, "setFragmentSamplerState:atIndex:", sampler(c, &sm), 0);
        draw_tool(c, e, &a, tw, th, g->clip);
        ASK(void, e, "endEncoding");
    }
    if (view)
        ASK(void, view, "release");
}

/**
 * Make one sample out of several.
 * @param c (Chip*)
 * @param g (const GpuCopy*)
 * @return (void)
 */
void chip_resolve(Chip* c, const GpuCopy* g) {
    const Thing* from = chip_thing(c, g->from, THING_TEXTURE);
    const Thing* to   = chip_thing(c, g->to, THING_TEXTURE);
    if (!from || !to || !from->main || !to->main)
        return;
    chip_flush_clear(c);
    chip_end_encoder(c);
    id pass = ASK(id, CLS("MTLRenderPassDescriptor"), "renderPassDescriptor");
    id at   = g->mask == 16   ? ASK(id, pass, "depthAttachment")
              : g->mask == 32 ? ASK(id, pass, "stencilAttachment")
                              : AT(ASK(id, pass, "colorAttachments"), 0);
    attach(c, at, &(GpuAttachment){.id = g->from}, false);
    SEND(void, (id), at, "setResolveTexture:", to->main);
    SEND(void, (NSUInt), at, "setStoreAction:", STORE_RESOLVE);
    id e = SEND(id, (id), chip_commands(c), "renderCommandEncoderWithDescriptor:", pass);
    ASK(void, e, "endEncoding");
}
