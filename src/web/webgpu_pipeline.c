#include "webgpu.h"

/**
 * Free a shader.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void shader_finalize(JSRuntime* rt, void* p) {
    wgsl_free(((WgShader*)p)->module);
    free((char*)((WgShader*)p)->code.p);
    wg_object_finalize(rt, p);
}

/**
 * Mark the layout of a pipeline.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void pipeline_trace(JSTracer* t, void* p) {
    wg_object_trace(t, p);
    wg_trace(t, ((WgPipeline*)p)->layout);
}

/**
 * Free a pipeline.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void pipeline_finalize(JSRuntime* rt, void* p) {
    vec_free(&((WgPipeline*)p)->needs);
    wg_object_finalize(rt, p);
}

WEB_CLASS(GPUShaderModule, .trace = wg_object_trace, .finalize = shader_finalize);
WEB_CLASS(GPUComputePipeline, .trace = pipeline_trace, .finalize = pipeline_finalize);
WEB_CLASS(GPURenderPipeline, .trace = pipeline_trace, .finalize = pipeline_finalize);

WEB_OP(GPUDevice, createShaderModule) {
    WgDevice* d         = w->self;
    const WVal* a       = w->a[0].dict;
    const Str code      = a[WD_GPUShaderModuleDescriptor_code].s;
    const WgslCaps caps = {.f16            = wg_has(d, WE_GPUFeatureName_shader_f16),
                           .dual_source    = wg_has(d, WE_GPUFeatureName_dual_source_blending),
                           .clip_distances = wg_has(d, WE_GPUFeatureName_clip_distances)};
    WgShader* s = wg_new(d, WI_GPUShaderModule, sizeof *s, a[WD_GPUShaderModuleDescriptor_label].s);
    s->module   = wgsl_parse(code, &caps);
    s->code     = str_n(str_dupz(code), code.n);
    const WgslMessage* e = wgsl_error(s->module);
    s->o.bad             = e != NULL;
    if (e)
        wg_error(d, WG_VALIDATION, "shader '" STR_FMT "', %u:%u: " STR_FMT,
                 STR_ARG(str_cut(s->o.label, 60)), e->line, e->column, STR_ARG(e->text));
    return web_obj_js(s);
}

typedef struct WgMessage {
    WebObj o;
    WgslMessage m;
} WgMessage;

typedef struct WgMessages {
    WebObj o;
    JSValue list;
} WgMessages;

/**
 * Free a message.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void message_finalize(JSRuntime* rt, void* p) { free((char*)((WgMessage*)p)->m.text.p); }

/**
 * Mark the list of messages.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void messages_trace(JSTracer* t, void* p) { js_trace(t, ((WgMessages*)p)->list); }

WEB_CLASS(GPUCompilationMessage, .finalize = message_finalize);
WEB_CLASS(GPUCompilationInfo, .trace = messages_trace);

#define MESSAGE (((WgMessage*)w->self)->m)

WEB_GET(GPUCompilationMessage, message) { return web_str(w->w, MESSAGE.text); }

WEB_GET(GPUCompilationMessage, type) { return web_str(w->w, S("error")); }

WEB_GET(GPUCompilationMessage, lineNum) { return js_number(MESSAGE.line); }

WEB_GET(GPUCompilationMessage, linePos) { return js_number(MESSAGE.column); }

WEB_GET(GPUCompilationMessage, offset) { return js_number(MESSAGE.offset); }

WEB_GET(GPUCompilationMessage, length) { return js_number(MESSAGE.length); }

WEB_GET(GPUCompilationInfo, messages) { return ((WgMessages*)w->self)->list; }

WEB_OP(GPUShaderModule, getCompilationInfo) {
    WgShader* s          = w->self;
    const WgslMessage* e = wgsl_error(s->module);
    WgMessages* all      = web_obj_new(w->w, WI_GPUCompilationInfo, sizeof *all);
    const JSValue p      = js_promise_new(w->cx);
    JSValue one          = JS_UNDEFINED;
    if (e) {
        WgMessage* m    = web_obj_new(w->w, WI_GPUCompilationMessage, sizeof *m);
        const u32 start = e->offset - (e->column - 1);
        m->m            = *e;
        m->m.text       = str_n(str_dupz(e->text), e->text.n);
        m->m.offset     = (u32)utf8_to_utf16_len(str_sub(s->code, 0, e->offset));
        m->m.column     = 1 + (u32)utf8_to_utf16_len(str_sub(s->code, start, e->offset));
        m->m.length = (u32)utf8_to_utf16_len(str_sub(s->code, e->offset, e->offset + e->length));
        one         = m->o.self;
    }
    all->list = web_frozen(w->w, js_array(w->cx, &one, e ? 1 : 0));
    js_resolve(w->cx, p, all->o.self);
    return p;
}

typedef struct Stage {
    const WgShader* shader;
    const WgslEntry* entry;
    const WVal* constants;
} Stage;

typedef struct Plan {
    WgDevice* d;
    WgPipeline* p;
    Stage stage[2];
    GpuPipeline g;
    VEC(WgslFetch) fetch;
    u32 mask;
    Buf descs;
    char wrong[600];
} Plan;

/**
 * Note what is wrong with a pipeline, the first thing only.
 * @param k (Plan*)
 * @param fmt (const char*)
 * @return (bool) false
 */
PRINTF_LIKE(2, 3) static bool wrong(Plan* k, const char* fmt, ...) {
    va_list ap;
    if (*k->wrong)
        return false;
    va_start(ap, fmt);
    vsnprintf(k->wrong, sizeof k->wrong, fmt, ap);
    va_end(ap);
    return false;
}

/**
 * Find the entry point of a stage.
 * @param k (Plan*)
 * @param at (int)
 * @param stage (WgslStage)
 * @param shader (const WVal*)
 * @param name (const WVal*)
 * @param constants (const WVal*)
 * @return (bool)
 */
static bool find_stage(Plan* k, int at, WgslStage stage, const WVal* shader, const WVal* name,
                       const WVal* constants) {
    const WgShader* s = shader->p;
    size_t n;
    if (!wg_same(k->d, s) || s->o.bad)
        return wrong(k, "a shader is not valid, or belongs to another device");
    const WgslEntry* e = wgsl_entries(s->module, &n);
    int found          = 0;
    for (size_t i = 0; i < n; i++)
        if (e[i].stage == stage && (!name->has || str_eq(e[i].name, name->s))) {
            k->stage[at] = (Stage){s, &e[i], constants};
            found++;
        }
    return found == 1 || wrong(k, found ? "the shader has several entry points, and none is named"
                                        : "the shader has no such entry point for this stage");
}

/**
 * Turn the constants of script into values of overrides.
 * @param k (Plan*)
 * @param s (const Stage*)
 * @param out (WgslConstant*) one for each constant
 * @return (size_t) how many
 */
static size_t constants_of(Plan* k, const Stage* s, WgslConstant* out) {
    size_t n;
    const WgslOverride* all = wgsl_overrides(s->shader->module, &n);
    const WSeq c            = s->constants->has ? s->constants->seq : (WSeq){0};
    size_t many             = 0;
    for (u32 i = 0; i < c.n; i++) {
        const Str name = c.v[i * 2].s;
        char number[16];
        size_t at = n;
        for (size_t o = 0; o < n; o++) {
            snprintf(number, sizeof number, "%d", all[o].id);
            if (all[o].id >= 0 ? str_eq(name, str_c(number)) : str_eq(name, all[o].name))
                at = o;
        }
        if (at == n)
            wrong(k, "the shader has no constant '" STR_FMT "'", STR_ARG(str_cut(name, 60)));
        else
            out[many++] = (WgslConstant){(u32)at, c.v[i * 2 + 1].d};
    }
    return many;
}

/**
 * Describe a binding of a shader as an entry of a layout.
 * @param s (const Stage*)
 * @param at (size_t)
 * @return (WgEntry)
 */
static WgEntry entry_of(const Stage* s, size_t at) {
    static const u8 gives[] = {[WGSL_I32] = WE_GPUTextureSampleType_sint,
                               [WGSL_U32] = WE_GPUTextureSampleType_uint,
                               [WGSL_F32] = WE_GPUTextureSampleType_unfilterable_float};
    const WgslBinding* b    = &s->entry->bindings.p[at];
    WgEntry e;
    memset(&e, 0, sizeof e);
    e.binding    = b->binding;
    e.visibility = (u8)(1u << s->entry->stage);
    e.kind       = b->kind;
    if (b->kind <= WGSL_BIND_STORAGE_READ) {
        e.min_size = b->min_size;
    } else if (b->kind == WGSL_BIND_SAMPLER) {
        e.sample =
            b->compare ? WE_GPUSamplerBindingType_comparison : WE_GPUSamplerBindingType_filtering;
    } else {
        e.dim          = b->dim;
        e.multisampled = b->multisampled;
        e.sample       = b->depth ? WE_GPUTextureSampleType_depth : gives[b->gives];
        for (size_t i = 0; b->gives == WGSL_F32 && !b->depth && i < s->entry->pairs.n; i++)
            if (s->entry->pairs.p[i].texture == at)
                e.sample = WE_GPUTextureSampleType_float;
        if (b->kind == WGSL_BIND_STORAGE_TEXTURE) {
            e.sample = 0;
            e.access = b->access;
            e.format = wg_format_named(b->texel);
        }
    }
    return e;
}

/**
 * Join what two stages say of one binding; false: they do not agree.
 * @param a (WgEntry*)
 * @param b (const WgEntry*)
 * @return (bool)
 */
static bool join(WgEntry* a, const WgEntry* b) {
    WgEntry x = *a, y = *b;
    const u8 soft = WE_GPUTextureSampleType_unfilterable_float;
    x.visibility  = y.visibility;
    x.min_size    = y.min_size;
    if (x.kind == WGSL_BIND_TEXTURE && x.sample != y.sample && x.sample <= soft && y.sample <= soft)
        x.sample = y.sample = WE_GPUTextureSampleType_float;
    if (memcmp(&x, &y, sizeof x))
        return false;
    a->sample = x.sample;
    a->visibility |= b->visibility;
    a->min_size = MAX(a->min_size, b->min_size);
    return true;
}

/**
 * Make the layout that the shaders ask for.
 * @param k (Plan*)
 * @return (WgLayout*) or NULL
 */
static WgLayout* own_layout(Plan* k) {
    VEC(WgEntry) all[WG_GROUPS]     = {0};
    WgGroupLayout* group[WG_GROUPS] = {0};
    u32 n                           = 0;
    bool ok                         = true;
    for (int s = 0; s < 2 && k->stage[s].entry; s++)
        for (size_t i = 0; i < k->stage[s].entry->bindings.n; i++) {
            const u32 g     = k->stage[s].entry->bindings.p[i].group;
            const WgEntry e = entry_of(&k->stage[s], i);
            size_t at       = 0;
            if (g >= WG_GROUPS || e.kind == WGSL_BIND_EXTERNAL) {
                ok = wrong(k, "a binding of the shader is not possible here");
                continue;
            }
            while (at < all[g].n && all[g].p[at].binding != e.binding)
                at++;
            if (at == all[g].n)
                vec_push(&all[g], e);
            else if (!join(&all[g].p[at], &e))
                ok = wrong(k, "the stages do not agree on what binding %u is", e.binding);
            n = MAX(n, g + 1);
        }
    const u32 own = ++k->d->layouts;
    for (u32 g = 0; g < WG_GROUPS; g++) {
        if (ok && g < n) {
            const char* why = NULL;
            group[g]        = wg_group_layout(k->d, all[g].p, all[g].n, (Str){0}, &why);
            group[g]->own   = own;
            if (why)
                ok = wrong(k, "%s", why);
        }
        vec_free(&all[g]);
    }
    const char* why = NULL;
    WgLayout* l     = ok ? wg_layout(k->d, group, n, (Str){0}, &why) : NULL;
    if (why)
        wrong(k, "%s", why);
    return l;
}

/**
 * Tell whether an entry of a layout gives a shader what it wants.
 * @param e (const WgEntry*) of the layout
 * @param want (const WgEntry*)
 * @param b (const WgslBinding*)
 * @return (bool)
 */
static bool fits(const WgEntry* e, const WgEntry* want, const WgslBinding* b) {
    const u8 soft = WE_GPUTextureSampleType_unfilterable_float;
    if (e->kind != want->kind || !(e->visibility & want->visibility))
        return false;
    switch ((WgslBindKind)e->kind) {
    case WGSL_BIND_UNIFORM:
    case WGSL_BIND_STORAGE:
    case WGSL_BIND_STORAGE_READ:
        return !e->min_size || e->min_size >= want->min_size;
    case WGSL_BIND_SAMPLER:
        return (e->sample == WE_GPUSamplerBindingType_comparison) == b->compare;
    case WGSL_BIND_TEXTURE:
        return e->dim == want->dim && e->multisampled == want->multisampled &&
               (e->sample == want->sample || (e->sample <= soft && want->sample <= soft) ||
                (e->sample == WE_GPUTextureSampleType_depth && want->sample <= soft));
    default:
        return e->dim == want->dim && e->format == want->format &&
               (e->access == want->access ||
                (e->access == WGSL_READ_WRITE && want->access == WGSL_WRITE));
    }
}

/**
 * Check the bindings of a stage against the layout, and find their slots.
 * @param k (Plan*)
 * @param s (const Stage*)
 * @param out (WgslSlot*) one for each binding
 * @return (bool)
 */
static bool place(Plan* k, const Stage* s, WgslSlot* out) {
    const WgLayout* l = k->p->layout;
    const WgEntry* at[256];
    for (size_t i = 0; i < s->entry->bindings.n; i++) {
        const WgslBinding* b   = &s->entry->bindings.p[i];
        const WgEntry want     = entry_of(s, i);
        const WgGroupLayout* g = b->group < l->ngroups ? l->group[b->group] : NULL;
        u32 e                  = 0;
        while (g && e < g->entries.n && g->entries.p[e].binding != b->binding)
            e++;
        if (i >= ARRAY_LEN(at) || !g || e == g->entries.n || !fits(&g->entries.p[e], &want, b))
            return wrong(k, "binding %u of group %u is not in the layout as the shader has it",
                         b->binding, b->group);
        at[i] = &g->entries.p[e];
        out[i] =
            (WgslSlot){b->group, b->binding, l->slots[b->group][e * WG_STAGES + s->entry->stage]};
        if (b->kind <= WGSL_BIND_STORAGE_READ)
            vec_push(&k->p->needs, (WgNeed){b->group, e, b->min_size});
    }
    for (size_t i = 0; i < s->entry->pairs.n; i++) {
        const WgEntry *t = at[s->entry->pairs.p[i].texture], *p = at[s->entry->pairs.p[i].sampler];
        if (t->sample != WE_GPUTextureSampleType_float &&
            p->sample == WE_GPUSamplerBindingType_filtering)
            return wrong(k, "a texture that cannot be filtered is read with a sampler that does");
    }
    return true;
}

/**
 * Give a pipeline its layout.
 * @param k (Plan*)
 * @param v (const WVal*)
 * @return (bool)
 */
static bool take_layout(Plan* k, const WVal* v) {
    if (v->kind != WT_IFACE) {
        k->p->layout = own_layout(k);
        return k->p->layout && !*k->wrong;
    }
    k->p->layout = v->p;
    return (wg_same(k->d, k->p->layout) && !k->p->layout->o.bad) ||
           wrong(k, "the layout is not valid, or belongs to another device");
}

/**
 * Write the program of a stage behind what is there; false: it is not possible.
 * @param k (Plan*)
 * @param at (int) the stage of the pipeline
 * @param code (Buf*)
 * @return (bool)
 */
static bool write_program(Plan* k, int at, Buf* code) {
    const Stage* s      = &k->stage[at];
    const size_t before = code->n, nb = s->entry->bindings.n;
    const u32 nc      = s->constants->has ? s->constants->seq.n : 0;
    WgslSlot* slots   = xcalloc(nb + 1, sizeof *slots);
    WgslConstant* all = xcalloc(nc + 1, sizeof *all);
    WgslEmitOut out;
    Buf log       = {0};
    u8 colors     = 0;
    const u64* lm = k->d->limit;
    for (int i = 0; i < GPU_TARGETS; i++)
        colors |= (u8)((k->g.color[i].format != 0) << i);
    WgslEmitIn in = {.slots           = slots,
                     .nslots          = nb,
                     .constants       = all,
                     .fetch           = k->fetch.p,
                     .nfetch          = k->fetch.n,
                     .points          = k->p->draws && k->g.primitive == 0,
                     .mask            = k->mask,
                     .colors          = colors,
                     .max_invocations = (u32)lm[WGL_INVOCATIONS],
                     .max_size    = {(u32)lm[WGL_SIZE_X], (u32)lm[WGL_SIZE_Y], (u32)lm[WGL_SIZE_Z]},
                     .max_storage = (u32)lm[WGL_WORKGROUP_STORAGE]};
    in.nconstants = constants_of(k, s, all);
    bool ok       = place(k, s, slots) && !*k->wrong;
    if (ok && !gpu_shade(s->shader->module, s->entry, &in, code, &out, &log))
        ok = wrong(k, STR_FMT, STR_ARG(str_cut(buf_str(&log), 500)));
    if (ok && s->entry->stage == WGSL_COMPUTE)
        memcpy(k->g.workgroup, out.workgroup, sizeof out.workgroup);
    k->g.bytes[at] = (u32)(code->n - before);
    if (ok) {
        k->g.ndesc[at] = out.ndesc;
        buf_put(&k->descs, out.desc, (size_t)out.ndesc * sizeof *out.desc);
    }
    buf_free(&log);
    free(slots);
    free(all);
    return ok;
}

typedef struct VertexFormat {
    u8 kind, bytes, n;
} VertexFormat;

static const VertexFormat vertex_formats[] = {
    {WGSL_FETCH_UINT, 1, 1},    {WGSL_FETCH_UINT, 1, 2},  {WGSL_FETCH_UINT, 1, 4},
    {WGSL_FETCH_SINT, 1, 1},    {WGSL_FETCH_SINT, 1, 2},  {WGSL_FETCH_SINT, 1, 4},
    {WGSL_FETCH_UNORM, 1, 1},   {WGSL_FETCH_UNORM, 1, 2}, {WGSL_FETCH_UNORM, 1, 4},
    {WGSL_FETCH_SNORM, 1, 1},   {WGSL_FETCH_SNORM, 1, 2}, {WGSL_FETCH_SNORM, 1, 4},
    {WGSL_FETCH_UINT, 2, 1},    {WGSL_FETCH_UINT, 2, 2},  {WGSL_FETCH_UINT, 2, 4},
    {WGSL_FETCH_SINT, 2, 1},    {WGSL_FETCH_SINT, 2, 2},  {WGSL_FETCH_SINT, 2, 4},
    {WGSL_FETCH_UNORM, 2, 1},   {WGSL_FETCH_UNORM, 2, 2}, {WGSL_FETCH_UNORM, 2, 4},
    {WGSL_FETCH_SNORM, 2, 1},   {WGSL_FETCH_SNORM, 2, 2}, {WGSL_FETCH_SNORM, 2, 4},
    {WGSL_FETCH_FLOAT, 2, 1},   {WGSL_FETCH_FLOAT, 2, 2}, {WGSL_FETCH_FLOAT, 2, 4},
    {WGSL_FETCH_FLOAT, 4, 1},   {WGSL_FETCH_FLOAT, 4, 2}, {WGSL_FETCH_FLOAT, 4, 3},
    {WGSL_FETCH_FLOAT, 4, 4},   {WGSL_FETCH_UINT, 4, 1},  {WGSL_FETCH_UINT, 4, 2},
    {WGSL_FETCH_UINT, 4, 3},    {WGSL_FETCH_UINT, 4, 4},  {WGSL_FETCH_SINT, 4, 1},
    {WGSL_FETCH_SINT, 4, 2},    {WGSL_FETCH_SINT, 4, 3},  {WGSL_FETCH_SINT, 4, 4},
    {WGSL_FETCH_UNORM10, 4, 4}, {WGSL_FETCH_BGRA, 1, 4},  {WGSL_FETCH_SNORM10, 4, 4}};

/**
 * Read one attribute of a vertex buffer.
 * @param k (Plan*)
 * @param a (const WVal*)
 * @param slot (u32)
 * @param b (WgVertexBuffer*)
 * @return (bool)
 */
static bool take_attribute(Plan* k, const WVal* a, u32 slot, WgVertexBuffer* b) {
    const VertexFormat f = vertex_formats[a[WD_GPUVertexAttribute_format].e];
    const u64 at         = a[WD_GPUVertexAttribute_offset].ul;
    const u32 location   = a[WD_GPUVertexAttribute_shaderLocation].u;
    const bool packed    = f.kind == WGSL_FETCH_UNORM10 || f.kind == WGSL_FETCH_SNORM10;
    const u64 size       = packed ? 4 : (u64)f.bytes * f.n;
    const u64 most       = b->stride ? b->stride : k->d->limit[WGL_STRIDE];
    if (location >= k->d->limit[WGL_ATTRIBUTES] || at > most || size > most - at ||
        at % MIN(size, 4))
        return wrong(k, "a vertex attribute is not possible at this place");
    for (size_t i = 0; i < k->fetch.n; i++)
        if (k->fetch.p[i].location == location)
            return wrong(k, "two vertex attributes have the same location");
    if (k->fetch.n >= k->d->limit[WGL_ATTRIBUTES])
        return wrong(k, "there are too many vertex attributes");
    b->last = MAX(b->last, at + size);
    vec_push(&k->fetch, (WgslFetch){.location = location,
                                    .kind     = f.kind,
                                    .bytes    = f.bytes,
                                    .n        = f.n,
                                    .slot     = (u8)(WG_VERTEX_SLOT - slot),
                                    .instance = b->instance,
                                    .offset   = (u32)at,
                                    .stride   = (u32)b->stride});
    return true;
}

/**
 * Read the vertex buffers, and check that the shader finds its inputs.
 * @param k (Plan*)
 * @param all (WSeq)
 * @return (bool)
 */
static bool take_buffers(Plan* k, WSeq all) {
    if (all.n > k->d->limit[WGL_VERTEX_BUFFERS])
        return wrong(k, "there are too many vertex buffers");
    for (u32 i = 0; i < all.n; i++) {
        if (all.v[i].kind != WT_DICT)
            continue;
        const WVal* a     = all.v[i].dict;
        const WSeq attrs  = a[WD_GPUVertexBufferLayout_attributes].seq;
        WgVertexBuffer* b = &k->p->buffers[i];
        b->stride         = a[WD_GPUVertexBufferLayout_arrayStride].ul;
        b->instance       = a[WD_GPUVertexBufferLayout_stepMode].e == WE_GPUVertexStepMode_instance;
        k->p->nbuffers |= 1u << i;
        if (b->stride > k->d->limit[WGL_STRIDE] || b->stride % 4)
            return wrong(k, "the stride of a vertex buffer is not possible");
        for (u32 n = 0; n < attrs.n; n++)
            if (!take_attribute(k, attrs.v[n].dict, i, b))
                return false;
    }
    const WgslEntry* e = k->stage[0].entry;
    const u64 clips    = (e->clip_distances + 3) / 4;
    const u64 most     = k->d->limit[WGL_VARYINGS];
    if (e->out.n + clips + (k->g.primitive == 0) > most)
        return wrong(k, "the vertex shader gives more than the limit");
    for (size_t i = 0; i < e->out.n; i++)
        if (e->out.p[i].location + clips >= most)
            return wrong(k, "location %u of the vertex shader is above the limit",
                         e->out.p[i].location);
    for (size_t i = 0; i < e->in.n; i++) {
        const WgslVary* v  = &e->in.p[i];
        const WgslFetch* f = NULL;
        for (size_t n = 0; n < k->fetch.n; n++)
            if (k->fetch.p[n].location == v->location)
                f = &k->fetch.p[n];
        const u8 base = !f                           ? WGSL_NONE
                        : f->kind == WGSL_FETCH_UINT ? WGSL_U32
                        : f->kind == WGSL_FETCH_SINT ? WGSL_I32
                                                     : WGSL_F32;
        if (base != (v->base == WGSL_F16 ? WGSL_F32 : v->base))
            return wrong(k, "the vertex shader wants another type at location %u", v->location);
    }
    return true;
}

/**
 * Tell whether a factor of blending uses a second color.
 * @param f (i32)
 * @return (bool)
 */
static bool second_color(i32 f) { return f >= WE_GPUBlendFactor_src1; }

/**
 * Read one half of how a color is blended.
 * @param k (Plan*)
 * @param a (const WVal*)
 * @param b (GpuBlend*)
 * @param half (int) 0: colors, 1: alpha
 * @return (void)
 */
static void take_blend(Plan* k, const WVal* a, GpuBlend* b, int half) {
    const i32 op = a[WD_GPUBlendComponent_operation].e, from = a[WD_GPUBlendComponent_srcFactor].e,
              to  = a[WD_GPUBlendComponent_dstFactor].e;
    b->op[half]   = (u8)op;
    b->from[half] = (u8)(from + (second_color(from) ? 2 : 0));
    b->to[half]   = (u8)(to + (second_color(to) ? 2 : 0));
    if (op >= WE_GPUBlendOperation_min &&
        (from != WE_GPUBlendFactor_one || to != WE_GPUBlendFactor_one))
        wrong(k, "min and max take the factors one");
    if ((second_color(from) || second_color(to)) &&
        !wg_has(k->d, WE_GPUFeatureName_dual_source_blending))
        wrong(k, "two colors for blending need the feature dual-source-blending");
}

/**
 * Tell whether a format can be blended with a device.
 * @param d (const WgDevice*)
 * @param f (const WgFormat*)
 * @param format (i32)
 * @return (u32) flags it has with the features of the device
 */
static u32 flags_of(const WgDevice* d, const WgFormat* f, i32 format) {
    u32 flags = f->flags;
    if (format == WE_GPUTextureFormat_rg11b10ufloat &&
        wg_has(d, WE_GPUFeatureName_rg11b10ufloat_renderable))
        flags |= WGF_RENDER | WGF_BLEND | WGF_MSAA | WGF_RESOLVE;
    if ((f->mtl == 55 || f->mtl == 105 || f->mtl == 125) &&
        wg_has(d, WE_GPUFeatureName_float32_blendable))
        flags |= WGF_BLEND;
    return flags;
}

/**
 * Read one target of the fragment stage.
 * @param k (Plan*)
 * @param a (const WVal*)
 * @param i (u32)
 * @return (bool)
 */
static bool take_target(Plan* k, const WVal* a, u32 i) {
    const i32 format  = a[WD_GPUColorTargetState_format].e;
    const WVal* blend = &a[WD_GPUColorTargetState_blend];
    const u32 mask    = a[WD_GPUColorTargetState_writeMask].u;
    const WgFormat* f = wg_format(format);
    const u32 flags   = f ? flags_of(k->d, f, format) : 0;
    GpuBlend* b       = &k->g.color[i];
    const WgslVary* v = NULL;
    if (!(flags & WGF_RENDER) || (flags & (WGF_DEPTH | WGF_STENCIL)) || mask > 15 ||
        (blend->has && !(flags & WGF_BLEND)) || (k->p->samples > 1 && !(flags & WGF_MSAA)))
        return wrong(k, "the format of target %u cannot be used that way", i);
    k->p->color[i] = format;
    b->format      = f->mtl;
    b->write       = (u8)((mask & 1) << 3 | (mask & 2) << 1 | (mask & 4) >> 1 | (mask & 8) >> 3);
    b->on          = blend->has;
    if (blend->has) {
        take_blend(k, blend->dict[WD_GPUBlendState_color].dict, b, 0);
        take_blend(k, blend->dict[WD_GPUBlendState_alpha].dict, b, 1);
    }
    for (size_t n = 0; n < k->stage[1].entry->out.n; n++)
        if (k->stage[1].entry->out.p[n].location == i)
            v = &k->stage[1].entry->out.p[n];
    if (!v && mask)
        return wrong(k, "the fragment shader gives nothing for target %u", i);
    if (v &&
        ((v->base == WGSL_F16 ? WGSL_F32 : v->base) != f->gives || (v->n < f->channels && mask)))
        return wrong(k, "the fragment shader gives another type for target %u", i);
    return true;
}

/**
 * Read the fragment stage.
 * @param k (Plan*)
 * @param a (const WVal*)
 * @return (bool)
 */
static bool take_fragment(Plan* k, const WVal* a) {
    const WSeq all = a[WD_GPUFragmentState_targets].seq;
    if (!find_stage(k, 1, WGSL_FRAGMENT, &a[WD_GPUFragmentState_module],
                    &a[WD_GPUFragmentState_entryPoint], &a[WD_GPUFragmentState_constants]))
        return false;
    if (all.n > k->d->limit[WGL_COLORS])
        return wrong(k, "there are too many targets");
    for (u32 i = 0; i < all.n; i++) {
        if (all.v[i].kind != WT_DICT)
            continue;
        if (!take_target(k, all.v[i].dict, i))
            return false;
    }
    if (wg_color_bytes(k->p->color) > k->d->limit[WGL_COLOR_BYTES])
        return wrong(k, "the targets take more bytes than the limit");
    const WgslEntry *vs = k->stage[0].entry, *fs = k->stage[1].entry;
    if (fs->in.n + fs->reads_facing + fs->reads_sample + fs->reads_mask > k->d->limit[WGL_VARYINGS])
        return wrong(k, "the fragment shader gets more from the vertices than the limit");
    for (size_t i = 0; i < fs->in.n; i++) {
        const WgslVary *in = &fs->in.p[i], *out = NULL;
        for (size_t n = 0; n < vs->out.n; n++)
            if (vs->out.p[n].location == in->location)
                out = &vs->out.p[n];
        if (!out || out->base != in->base || out->n != in->n ||
            out->interpolation != in->interpolation || out->sampling != in->sampling)
            return wrong(k, "the stages do not agree on location %u", in->location);
    }
    return true;
}

/**
 * Read what is done with the stencil on one side.
 * @param a (const WVal*)
 * @param f (GpuFace*)
 * @param writes (bool*) set if it changes the stencil
 * @return (bool) whether it does anything
 */
static bool take_face(const WVal* a, GpuFace* f, bool* writes) {
    static const u8 ops[] = {0, 1, 2, 5, 3, 4, 6, 7};
    const i32 fail        = a[WD_GPUStencilFaceState_failOp].e,
              zfail       = a[WD_GPUStencilFaceState_depthFailOp].e,
              pass        = a[WD_GPUStencilFaceState_passOp].e;
    f->func               = (u8)a[WD_GPUStencilFaceState_compare].e;
    f->fail               = ops[fail];
    f->zfail              = ops[zfail];
    f->pass               = ops[pass];
    *writes |= fail || zfail || pass;
    return f->func != WE_GPUCompareFunction_always || fail || zfail || pass;
}

/**
 * Tell whether the state for depth and stencil goes with its format.
 * @param k (Plan*)
 * @param stencil (bool) something is done with the stencil
 * @param writes (bool) depthWriteEnabled was given
 * @param compares (bool) depthCompare was given
 * @return (bool)
 */
static bool depth_fits(Plan* k, bool stencil, bool writes, bool compares) {
    const GpuPipeline* g = &k->g;
    if (stencil && !g->stencil)
        return wrong(k, "the format has no stencil");
    if ((g->depth_write || g->depth_func != WE_GPUCompareFunction_always) && !g->depth)
        return wrong(k, "the format has no depth");
    if (g->depth &&
        (!writes || (!compares && (g->depth_write || g->face[0].zfail || g->face[1].zfail))))
        return wrong(k, "depthWriteEnabled or depthCompare is missing");
    if ((g->bias != 0 || g->slope != 0 || g->clamp != 0) && g->shape != 3)
        return wrong(k, "only triangles have a depth bias");
    return true;
}

/**
 * Read the state for depth and stencil.
 * @param k (Plan*)
 * @param a (const WVal*)
 * @return (bool)
 */
static bool take_depth(Plan* k, const WVal* a) {
    const i32 format  = a[WD_GPUDepthStencilState_format].e;
    const WVal* write = &a[WD_GPUDepthStencilState_depthWriteEnabled];
    const WVal* func  = &a[WD_GPUDepthStencilState_depthCompare];
    const WgFormat* f = wg_format(format);
    GpuPipeline* g    = &k->g;
    if (!f || !(f->flags & (WGF_DEPTH | WGF_STENCIL)))
        return wrong(k, "this is no format for depth or stencil");
    bool writes[2] = {0};
    const bool front =
        take_face(a[WD_GPUDepthStencilState_stencilFront].dict, &g->face[0], &writes[0]);
    const bool back =
        take_face(a[WD_GPUDepthStencilState_stencilBack].dict, &g->face[1], &writes[1]);
    const u32 mask = a[WD_GPUDepthStencilState_stencilWriteMask].u;
    k->p->depth    = format;
    g->depth_func  = func->has ? (u8)func->e : WE_GPUCompareFunction_always;
    g->depth_write = write->has && write->b;
    g->depth       = f->flags & WGF_DEPTH ? f->mtl : 0;
    g->stencil     = f->flags & WGF_STENCIL ? f->mtl : 0;
    g->bias        = (f32)a[WD_GPUDepthStencilState_depthBias].i;
    g->slope       = (f32)a[WD_GPUDepthStencilState_depthBiasSlopeScale].d;
    g->clamp       = (f32)a[WD_GPUDepthStencilState_depthBiasClamp].d;
    for (int i = 0; i < 2; i++) {
        g->face[i].read  = a[WD_GPUDepthStencilState_stencilReadMask].u;
        g->face[i].write = mask;
    }
    k->p->writes_depth   = g->depth_write;
    k->p->writes_stencil = mask && ((writes[0] && g->cull != WE_GPUCullMode_front) ||
                                    (writes[1] && g->cull != WE_GPUCullMode_back));
    return depth_fits(k, front || back, write->has, func->has);
}

/**
 * Tell whether a pipeline draws into something, and the fragment shader gives what that needs.
 * @param k (Plan*)
 * @return (bool)
 */
static bool outputs_fit(Plan* k) {
    const WgslEntry* fs   = k->stage[1].entry;
    const WgFormat* first = wg_format(k->p->color[0]);
    bool any              = k->p->depth >= 0;
    for (int i = 0; i < GPU_TARGETS; i++)
        any |= k->p->color[i] >= 0;
    if (!any)
        return wrong(k, "a pipeline draws into nothing");
    if (fs && fs->writes_depth && !k->g.depth)
        return wrong(k, "the fragment shader gives a depth, and there is none");
    if (k->g.coverage && (k->p->samples == 1 || !first || !(first->flags & WGF_BLEND) ||
                          first->channels < 4 || !fs || fs->writes_mask))
        return wrong(k, "alphaToCoverageEnabled needs samples and a target with alpha");
    return true;
}

/**
 * Read all that a pipeline draws with.
 * @param k (Plan*)
 * @param a (const WVal*)
 * @return (bool)
 */
static bool take_render(Plan* k, const WVal* a) {
    static const u8 shapes[] = {1, 2, 2, 3, 3};
    const WVal* v            = a[WD_GPURenderPipelineDescriptor_vertex].dict;
    const WVal* p            = a[WD_GPURenderPipelineDescriptor_primitive].dict;
    const WVal* m            = a[WD_GPURenderPipelineDescriptor_multisample].dict;
    const WVal *fs           = &a[WD_GPURenderPipelineDescriptor_fragment],
               *depth        = &a[WD_GPURenderPipelineDescriptor_depthStencil];
    const i32 shape          = p[WD_GPUPrimitiveState_topology].e;
    const WVal* strip        = &p[WD_GPUPrimitiveState_stripIndexFormat];
    GpuPipeline* g           = &k->g;
    k->p->samples            = m[WD_GPUMultisampleState_count].u;
    k->p->strip              = shape == WE_GPUPrimitiveTopology_line_strip ||
                               shape == WE_GPUPrimitiveTopology_triangle_strip;
    k->p->strip_index        = strip->has ? strip->e : -1;
    g->shape                 = shapes[shape];
    g->primitive             = (u8)shape;
    g->cull                  = (u8)p[WD_GPUPrimitiveState_cullMode].e;
    g->front                 = p[WD_GPUPrimitiveState_frontFace].e == WE_GPUFrontFace_ccw;
    g->unclipped             = p[WD_GPUPrimitiveState_unclippedDepth].b;
    g->samples               = (u8)k->p->samples;
    g->coverage              = m[WD_GPUMultisampleState_alphaToCoverageEnabled].b;
    g->depth_func            = WE_GPUCompareFunction_always;
    k->mask                  = m[WD_GPUMultisampleState_mask].u;
    if (k->p->samples != 1 && k->p->samples != 4)
        return wrong(k, "a pipeline has 1 sample or 4");
    if (strip->has && !k->p->strip)
        return wrong(k, "stripIndexFormat is for strips");
    if (g->unclipped && !wg_has(k->d, WE_GPUFeatureName_depth_clip_control))
        return wrong(k, "unclippedDepth needs the feature depth-clip-control");
    if (!find_stage(k, 0, WGSL_VERTEX, &v[WD_GPUVertexState_module],
                    &v[WD_GPUVertexState_entryPoint], &v[WD_GPUVertexState_constants]) ||
        !take_buffers(k, v[WD_GPUVertexState_buffers].seq))
        return false;
    if ((fs->has && !take_fragment(k, fs->dict)) || (depth->has && !take_depth(k, depth->dict)))
        return false;
    return outputs_fit(k);
}

/**
 * Make a pipeline.
 * @param w (WCall*)
 * @param draws (bool)
 * @param log (Buf*)
 * @return (WgPipeline*)
 */
static WgPipeline* make(WCall* w, bool draws, Buf* log) {
    WgDevice* d   = w->self;
    const WVal* a = w->a[0].dict;
    Plan k        = {.d = d};
    Buf code      = {0};
    k.p           = wg_new(
        d, draws ? WI_GPURenderPipeline : WI_GPUComputePipeline, sizeof *k.p,
        a[draws ? WD_GPURenderPipelineDescriptor_label : WD_GPUComputePipelineDescriptor_label].s);
    k.p->draws = draws;
    k.p->depth = k.p->strip_index = -1;
    memset(k.p->color, -1, sizeof k.p->color);
    bool ok;
    if (draws) {
        ok = take_render(&k, a) && take_layout(&k, &a[WD_GPURenderPipelineDescriptor_layout]);
    } else {
        const WVal* c = a[WD_GPUComputePipelineDescriptor_compute].dict;
        ok            = find_stage(&k, 0, WGSL_COMPUTE, &c[WD_GPUProgrammableStage_module],
                                   &c[WD_GPUProgrammableStage_entryPoint],
                                   &c[WD_GPUProgrammableStage_constants]) &&
                        take_layout(&k, &a[WD_GPUComputePipelineDescriptor_layout]);
    }
    ok = ok && write_program(&k, 0, &code) && (!k.stage[1].entry || write_program(&k, 1, &code));
    ok = ok && !*k.wrong;
    k.p->o.bad = !ok;
    if (ok && !d->lost) {
        k.g.id = k.p->o.id = gpu_new_id(d->o.share->gpu);
        LOGD("webgpu", "a pipeline with %zu bytes of programs", code.n);
        buf_put(&code, k.descs.p, k.descs.n);
        k.g.nattribs = (u32)k.fetch.n;
        buf_put(&code, k.fetch.p, k.fetch.n * sizeof *k.fetch.p);
        wg_put(d, GPU_PIPELINE_NEW, &k.g, sizeof k.g, code.p, code.n);
    }
    if (!ok)
        buf_printf(log, "%s", k.wrong);
    buf_free(&code);
    buf_free(&k.descs);
    vec_free(&k.fetch);
    return k.p;
}

/**
 * Tell whether the features for all formats of a pipeline are on; false: threw.
 * @param w (WCall*)
 * @return (bool)
 */
static bool formats_on(WCall* w) {
    const WgDevice* d = w->self;
    const WVal* a     = w->a[0].dict;
    const WVal* fs    = &a[WD_GPURenderPipelineDescriptor_fragment];
    const WVal* depth = &a[WD_GPURenderPipelineDescriptor_depthStencil];
    const WSeq all    = fs->has ? fs->dict[WD_GPUFragmentState_targets].seq : (WSeq){0};
    bool ok = !depth->has || wg_format_on(d, depth->dict[WD_GPUDepthStencilState_format].e);
    for (u32 i = 0; i < all.n; i++)
        ok &= all.v[i].kind != WT_DICT ||
              wg_format_on(d, all.v[i].dict[WD_GPUColorTargetState_format].e);
    if (!ok)
        web_type_error(w, "The feature for a format is not on.");
    return ok;
}

/**
 * Make a pipeline for script.
 * @param w (WCall*)
 * @param draws (bool)
 * @return (JSValue)
 */
static JSValue pipeline_now(WCall* w, bool draws) {
    WgDevice* d = w->self;
    Buf log     = {0};
    if (draws && !formats_on(w))
        return JS_EXCEPTION;
    WgPipeline* p = make(w, draws, &log);
    if (p->o.bad)
        wg_error(d, WG_VALIDATION, STR_FMT, STR_ARG(buf_str(&log)));
    else if (!d->lost)
        wg_ask(d, WG_ASK_PIPELINE, p->o.t.o.self, 0);
    buf_free(&log);
    return web_obj_js(p);
}

WEB_OP(GPUDevice, createComputePipeline) { return pipeline_now(w, false); }

WEB_OP(GPUDevice, createRenderPipeline) { return pipeline_now(w, true); }

/**
 * Make the error that a promise of a pipeline is rejected with.
 * @param w (Web*)
 * @param internal (bool)
 * @param why (Str)
 * @return (JSValue)
 */
static JSValue pipeline_error(Web* w, bool internal, Str why) {
    const JSValue e = web_dom_exception(w, S("GPUPipelineError"), why);
    js_set_proto(w->cx, e, web_proto(w, WI_GPUPipelineError));
    js_define(w->cx, e, S("reason"), js_string(w->cx, internal ? S("internal") : S("validation")),
              JS_CONFIGURABLE);
    return e;
}

WEB_CTOR(GPUPipelineError) {
    const bool internal = w->a[1].dict[WD_GPUPipelineErrorInit_reason].e;
    return pipeline_error(w->w, internal, w->a[0].s);
}

/**
 * Tell script how a pipeline has turned out.
 * @param p (WgPipeline*)
 * @param promise (JSValue) 0: nobody waits for it
 * @param ok (const u8*) NULL: lost
 * @return (void)
 */
void wg_pipeline_made(WgPipeline* p, JSValue promise, const u8* ok) {
    Web* w   = p->o.t.o.w;
    u32 made = 0;
    if (ok)
        memcpy(&made, ok, sizeof made);
    if (ok && !made)
        wg_error(p->o.device, WG_INTERNAL, "the system cannot make this pipeline");
    if (!promise)
        return;
    if (made || !ok)
        js_resolve(w->cx, promise, p->o.t.o.self);
    else
        js_reject(w->cx, promise,
                  pipeline_error(w, true, S("The system cannot make this pipeline.")));
}

/**
 * Make a pipeline and return a promise for it.
 * @param w (WCall*)
 * @param draws (bool)
 * @return (JSValue)
 */
static JSValue pipeline_later(WCall* w, bool draws) {
    WgDevice* d = w->self;
    Buf log     = {0};
    if (draws && !formats_on(w))
        return JS_EXCEPTION;
    const JSValue promise = js_promise_new(w->cx);
    WgPipeline* p         = make(w, draws, &log);
    if (p->o.bad && !d->lost)
        js_reject(w->cx, promise, pipeline_error(w->w, false, buf_str(&log)));
    else if (d->lost)
        js_resolve(w->cx, promise, p->o.t.o.self);
    else
        wg_ask(d, WG_ASK_PIPELINE, p->o.t.o.self, promise);
    buf_free(&log);
    return promise;
}

WEB_OP(GPUDevice, createComputePipelineAsync) { return pipeline_later(w, false); }

WEB_OP(GPUDevice, createRenderPipelineAsync) { return pipeline_later(w, true); }

WEB_OP(GPUPipelineBase, getBindGroupLayout) {
    WgPipeline* p = w->self;
    WgDevice* d   = p->o.device;
    const u32 i   = w->a[0].u;
    if (p->o.bad || i >= d->limit[WGL_GROUPS]) {
        WgGroupLayout* none = wg_group_layout(d, NULL, 0, (Str){0}, NULL);
        none->o.bad         = true;
        wg_error(d, WG_VALIDATION, "there is no such group, or the pipeline is not valid");
        return web_obj_js(none);
    }
    const WgGroupLayout* own = i < p->layout->ngroups ? p->layout->group[i] : NULL;
    if (own) {
        WgGroupLayout* l = wg_group_layout(d, own->entries.p, own->entries.n, own->o.label, NULL);
        l->own           = own->own;
        return web_obj_js(l);
    }
    return web_obj_js(wg_group_layout(d, NULL, 0, (Str){0}, NULL));
}
