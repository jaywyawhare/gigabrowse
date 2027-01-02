#include "webgpu.h"
#include "event.h"
#include <stdatomic.h>

enum { LOSSES_MAX = 3, MESSAGES_MAX = 32, PROCESSES_MAX = 32, DEVICES_MAX = 64, HOLD_MS = 5000 };

#define BYTES_MAX (3ull << 30)

static atomic_int g_processes;
static _Thread_local VEC(WgShare*) g_shares;

typedef struct Limit {
    const char* name;
    u64 usual, best;
} Limit;

static const Limit limits[WGL_COUNT] = {
    [WGL_TEXTURE_1D]                = {"maxTextureDimension1D", 8192, 16384},
    [WGL_TEXTURE_2D]                = {"maxTextureDimension2D", 8192, 16384},
    [WGL_TEXTURE_3D]                = {"maxTextureDimension3D", 2048, 2048},
    [WGL_LAYERS]                    = {"maxTextureArrayLayers", 256, 2048},
    [WGL_GROUPS]                    = {"maxBindGroups", 4, 4},
    [WGL_GROUPS_AND_BUFFERS]        = {"maxBindGroupsPlusVertexBuffers", 24, 24},
    [WGL_BINDINGS]                  = {"maxBindingsPerBindGroup", 1000, 1000},
    [WGL_DYNAMIC_UNIFORM]           = {"maxDynamicUniformBuffersPerPipelineLayout", 8, 8},
    [WGL_DYNAMIC_STORAGE]           = {"maxDynamicStorageBuffersPerPipelineLayout", 4, 4},
    [WGL_SAMPLED]                   = {"maxSampledTexturesPerShaderStage", 16, 16},
    [WGL_SAMPLERS]                  = {"maxSamplersPerShaderStage", 16, 16},
    [WGL_STORAGE_BUFFERS]           = {"maxStorageBuffersPerShaderStage", 8, 10},
    [WGL_STORAGE_BUFFERS_VERTEX]    = {"maxStorageBuffersInVertexStage", 8, 10},
    [WGL_STORAGE_BUFFERS_FRAGMENT]  = {"maxStorageBuffersInFragmentStage", 8, 10},
    [WGL_STORAGE_TEXTURES]          = {"maxStorageTexturesPerShaderStage", 4, 8},
    [WGL_STORAGE_TEXTURES_VERTEX]   = {"maxStorageTexturesInVertexStage", 4, 8},
    [WGL_STORAGE_TEXTURES_FRAGMENT] = {"maxStorageTexturesInFragmentStage", 4, 8},
    [WGL_UNIFORM_BUFFERS]           = {"maxUniformBuffersPerShaderStage", 12, 12},
    [WGL_UNIFORM_SIZE]              = {"maxUniformBufferBindingSize", 65536, 65536},
    [WGL_STORAGE_SIZE]              = {"maxStorageBufferBindingSize", 134217728, 1073741824},
    [WGL_UNIFORM_ALIGN]             = {"minUniformBufferOffsetAlignment", 256, 256},
    [WGL_STORAGE_ALIGN]             = {"minStorageBufferOffsetAlignment", 256, 256},
    [WGL_VERTEX_BUFFERS]            = {"maxVertexBuffers", 8, 8},
    [WGL_BUFFER_SIZE]               = {"maxBufferSize", 268435456, 1073741824},
    [WGL_ATTRIBUTES]                = {"maxVertexAttributes", 16, 16},
    [WGL_STRIDE]                    = {"maxVertexBufferArrayStride", 2048, 2048},
    [WGL_VARYINGS]                  = {"maxInterStageShaderVariables", 16, 16},
    [WGL_COLORS]                    = {"maxColorAttachments", 8, 8},
    [WGL_COLOR_BYTES]               = {"maxColorAttachmentBytesPerSample", 32, 64},
    [WGL_WORKGROUP_STORAGE]         = {"maxComputeWorkgroupStorageSize", 16384, 32768},
    [WGL_INVOCATIONS]               = {"maxComputeInvocationsPerWorkgroup", 256, 1024},
    [WGL_SIZE_X]                    = {"maxComputeWorkgroupSizeX", 256, 1024},
    [WGL_SIZE_Y]                    = {"maxComputeWorkgroupSizeY", 256, 1024},
    [WGL_SIZE_Z]                    = {"maxComputeWorkgroupSizeZ", 64, 64},
    [WGL_DISPATCH]                  = {"maxComputeWorkgroupsPerDimension", 65535, 65535},
};

static const u8 offered[] = {WE_GPUFeatureName_core_features_and_limits,
                             WE_GPUFeatureName_depth_clip_control,
                             WE_GPUFeatureName_depth32float_stencil8,
                             WE_GPUFeatureName_texture_compression_bc,
                             WE_GPUFeatureName_texture_compression_etc2,
                             WE_GPUFeatureName_indirect_first_instance,
                             WE_GPUFeatureName_shader_f16,
                             WE_GPUFeatureName_rg11b10ufloat_renderable,
                             WE_GPUFeatureName_bgra8unorm_storage,
                             WE_GPUFeatureName_float32_filterable,
                             WE_GPUFeatureName_float32_blendable,
                             WE_GPUFeatureName_clip_distances,
                             WE_GPUFeatureName_dual_source_blending};

/**
 * Return an enumeration of the interfaces by its name.
 * @param name (const char*)
 * @return (const WebEnum*)
 */
const WebEnum* wg_enum(const char* name) {
    const WebEnum* e = web_enums;
    while (strcmp(e->name, name))
        e++;
    return e;
}

WEB_EXPOSE(GPUBufferUsage, GPUMapMode, GPUTextureUsage, GPUShaderStage, GPUColorWrite)
WEB_EXPOSE(VideoFrame, GPUExternalTexture)

/**
 * Return the process of a page, a new one if there is none that lives.
 * @param w (Web*)
 * @return (WgShare*) NULL: none can be had
 */
WgShare* wg_share_of(Web* w) {
    for (size_t i = 0; i < g_shares.n; i++)
        if (g_shares.p[i]->w == w && !gpu_lost(g_shares.p[i]->gpu)) {
            g_shares.p[i]->refs++;
            return g_shares.p[i];
        }
    if (w->gpu_losses >= LOSSES_MAX || w->dead)
        return NULL;
    const bool room = atomic_fetch_add(&g_processes, 1) < PROCESSES_MAX;
    Gpu* gpu        = room ? gpu_open_webgpu() : NULL;
    if (gpu && !gpu_wait(gpu, 1)) {
        gpu_close(gpu);
        gpu = NULL;
    }
    if (!gpu) {
        atomic_fetch_sub(&g_processes, 1);
        return NULL;
    }
    gpu_patient(gpu);
    WgShare* s = xcalloc(1, sizeof *s);
    *s         = (WgShare){.refs = 1, .gpu = gpu, .w = w};
    vec_push(&g_shares, s);
    return s;
}

/**
 * Let go of a process; the last one ends it.
 * @param s (WgShare*)
 * @return (void)
 */
void wg_share_drop(WgShare* s) {
    if (--s->refs)
        return;
    for (size_t i = 0; i < g_shares.n; i++)
        if (g_shares.p[i] == s) {
            vec_remove(&g_shares, i);
            break;
        }
    if (!g_shares.n)
        vec_free(&g_shares);
    gpu_close(s->gpu);
    atomic_fetch_sub(&g_processes, 1);
    vec_free(&s->waiting);
    vec_free(&s->sent);
    vec_free(&s->devices);
    vec_free(&s->mapped);
    free(s);
}

/**
 * Make an object of a device.
 * @param d (WgDevice*)
 * @param iface (WebIfaceId)
 * @param size (size_t)
 * @param label (Str)
 * @return (void*)
 */
void* wg_new(WgDevice* d, WebIfaceId iface, size_t size, Str label) {
    WgObject* o = web_obj_new(d->o.t.o.w, iface, size);
    o->device   = d;
    o->share    = d->o.share;
    o->share->refs++;
    o->label = label.n ? str_n(str_dupz(label), label.n) : (Str){0};
    return o;
}

/**
 * Append a command for the child, unless the device is lost.
 * @param d (WgDevice*)
 * @param op (u32)
 * @param fixed (void*)
 * @param n (size_t)
 * @param data (const void*)
 * @param ndata (size_t)
 * @return (void)
 */
void wg_put(WgDevice* d, u32 op, void* fixed, size_t n, const void* data, size_t ndata) {
    if (d->lost)
        return;
    gpu_put(d->o.share->gpu, op, fixed, n, data, ndata);
    d->o.share->unsent = true;
}

/**
 * Take the number of an object back, and what it stands for.
 * @param object (void*)
 * @return (void)
 */
void wg_free(void* object) {
    WgObject* o = object;
    if (o->id) {
        gpu_put(o->share->gpu, GPU_FREE, &(GpuFree){.id = o->id}, sizeof(GpuFree), NULL, 0);
        gpu_drop_id(o->share->gpu, o->id);
    }
    o->id = 0;
    o->share->bytes -= o->bytes;
    o->bytes = 0;
}

/**
 * Note how much memory an object takes.
 * @param o (WgObject*)
 * @param bytes (u64)
 * @return (bool)
 */
bool wg_charge(WgObject* o, u64 bytes) {
    if (bytes > BYTES_MAX || o->share->bytes + bytes > BYTES_MAX) {
        wg_error(o->device, WG_MEMORY, "too much memory for one page");
        o->bad = true;
        return false;
    }
    o->bytes = bytes;
    o->share->bytes += bytes;
    js_external(o->t.o.w->rt->rt, bytes);
    return true;
}

/**
 * Mark an object of WebGPU; NULL is fine.
 * @param t (JSTracer*)
 * @param object (const void*)
 * @return (void)
 */
void wg_trace(JSTracer* t, const void* object) {
    if (object)
        js_trace(t, ((const WebObj*)object)->self);
}

/**
 * Mark what every object refers to.
 * @param t (JSTracer*)
 * @param object (void*)
 * @return (void)
 */
void wg_object_trace(JSTracer* t, void* object) { wg_trace(t, ((WgObject*)object)->device); }

/**
 * Free what every object has.
 * @param rt (JSRuntime*)
 * @param object (void*)
 * @return (void)
 */
void wg_object_finalize(JSRuntime* rt, void* object) {
    WgObject* o = object;
    if (!o->share)
        return;
    wg_free(o);
    free((char*)o->label.p);
    wg_share_drop(o->share);
    o->share = NULL;
}

/**
 * Tell whether an object belongs to a device; NULL does.
 * @param d (const WgDevice*)
 * @param object (const void*)
 * @return (bool)
 */
bool wg_same(const WgDevice* d, const void* object) {
    return !object || ((const WgObject*)object)->device == d;
}

/**
 * Tell whether an object can be used with a device; if not, that is reported.
 * @param d (WgDevice*)
 * @param object (const void*)
 * @param what (const char*)
 * @return (bool)
 */
bool wg_usable(WgDevice* d, const void* object, const char* what) {
    const WgObject* o = object;
    if (!wg_same(d, object))
        wg_error(d, WG_VALIDATION, "the %s belongs to another device", what);
    else if (o && o->bad)
        wg_error(d, WG_VALIDATION, "the %s is not valid", what);
    else
        return true;
    return false;
}

WEB_GET(GPUObjectBase, label) { return web_str(w->w, ((WgObject*)w->self)->label); }

WEB_SET(GPUObjectBase, label) {
    WgObject* o = w->self;
    const Str s = w->a[0].s;
    free((char*)o->label.p);
    o->label = s.n ? str_n(str_dupz(s), s.n) : (Str){0};
    return JS_UNDEFINED;
}

/**
 * Return the interface of an error.
 * @param kind (WgKind)
 * @return (WebIfaceId)
 */
static WebIfaceId error_iface(WgKind kind) {
    return kind == WG_VALIDATION ? WI_GPUValidationError
           : kind == WG_MEMORY   ? WI_GPUOutOfMemoryError
                                 : WI_GPUInternalError;
}

typedef struct WgError {
    WebObj o;
    Str message;
} WgError;

/**
 * Make an error object.
 * @param w (Web*)
 * @param kind (WgKind)
 * @param message (Str)
 * @return (JSValue)
 */
static JSValue error_new(Web* w, WgKind kind, Str message) {
    WgError* e = web_obj_new(w, error_iface(kind), sizeof *e);
    e->message = str_n(str_dupz(message), message.n);
    return e->o.self;
}

/**
 * Free an error.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void error_finalize(JSRuntime* rt, void* p) { free((char*)((WgError*)p)->message.p); }

WEB_CLASS(GPUError, .finalize = error_finalize);

WEB_GET(GPUError, message) { return web_str(w->w, ((WgError*)w->self)->message); }

/**
 * Make an error that script asked for.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue error_made(WCall* w) {
    WgError* e = web_obj_new_ctor(w, sizeof *e);
    if (!e)
        return JS_EXCEPTION;
    e->message = str_n(str_dupz(w->a[0].s), w->a[0].s.n);
    return e->o.self;
}

WEB_CTOR(GPUValidationError) { return error_made(w); }

WEB_CTOR(GPUOutOfMemoryError) { return error_made(w); }

WEB_CTOR(GPUInternalError) { return error_made(w); }

WEB_CTOR(GPUUncapturedErrorEvent) { return web_event_constructor(w); }

/**
 * Tell script of an error that no scope has caught. data: the device and the error.
 * @param w (Web*)
 * @param data (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void uncaught(Web* w, JSValue data, void* ud) {
    const JSValue device = js_get_index(w->cx, data, 0), error = js_get_index(w->cx, data, 1);
    WebEvent* e = web_event_new(w, WI_GPUUncapturedErrorEvent, S("uncapturederror"),
                                (EventInit){.cancelable = true});
    web_event_set(e, "error", error);
    web_enter(w);
    web_dispatch(w, device, e);
    web_leave(w);
}

/**
 * Report an error to the scope that wants it, or to everybody.
 * @param d (WgDevice*)
 * @param kind (WgKind)
 * @param fmt (const char*)
 * @return (void)
 */
void wg_error(WgDevice* d, WgKind kind, const char* fmt, ...) {
    char text[600];
    va_list ap;
    if (d->lost)
        return;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    for (size_t i = d->scopes.n; i-- > 0;) {
        WgScope* s = &d->scopes.p[i];
        if (s->filter != kind)
            continue;
        if (!s->caught)
            s->message = str_n(str_dupz(str_c(text)), strlen(text));
        s->caught = true;
        s->kind   = (u8)kind;
        return;
    }
    Web* w = d->o.t.o.w;
    if (d->told++ < MESSAGES_MAX) {
        Buf b = {0};
        buf_printf(&b, "WebGPU: %s", text);
        web_console_out(w, 1, buf_str(&b), S(""), 0);
        buf_free(&b);
    }
    const JSValue two[2] = {d->o.t.o.self, error_new(w, kind, str_c(text))};
    web_post_task(w, uncaught, js_array(w->cx, two, 2), NULL, 0);
}

WEB_OP(GPUDevice, pushErrorScope) {
    WgDevice* d = w->self;
    vec_push(&d->scopes, (WgScope){.filter = (u8)w->a[0].e});
    return JS_UNDEFINED;
}

/**
 * Settle a promise: data is the promise and what it gets. ud: reject it.
 * @param w (Web*)
 * @param data (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void settle_later(Web* w, JSValue data, void* ud) {
    const JSValue p = js_get_index(w->cx, data, 0), v = js_get_index(w->cx, data, 1);
    web_enter(w);
    if (ud)
        js_reject(w->cx, p, v);
    else
        js_resolve(w->cx, p, v);
    web_leave(w);
}

/**
 * Return a promise that gets a value soon.
 * @param w (Web*)
 * @param v (JSValue)
 * @param reject (bool)
 * @return (JSValue)
 */
static JSValue soon(Web* w, JSValue v, bool reject) {
    const JSValue two[2] = {js_promise_new(w->cx), v};
    web_post_task(w, settle_later, js_array(w->cx, two, 2), reject ? w : NULL, 0);
    return two[0];
}

WEB_OP(GPUDevice, popErrorScope) {
    WgDevice* d = w->self;
    if (d->lost)
        return soon(w->w, JS_NULL, false);
    if (!d->scopes.n)
        return soon(w->w,
                    web_dom_exception(w->w, S("OperationError"), S("There is no error scope.")),
                    true);
    const WgScope s = vec_pop(&d->scopes);
    const JSValue v = s.caught ? error_new(w->w, (WgKind)s.kind, s.message) : JS_NULL;
    free((char*)s.message.p);
    return soon(w->w, v, false);
}

static void poll_later(WgShare* s);

/**
 * Give one that waited its answer.
 * @param s (WgShare*)
 * @param a (const WgAsk*)
 * @param p (const u8*) NULL: lost
 * @return (void)
 */
static void answer(WgShare* s, const WgAsk* a, const u8* p) {
    Web* w      = s->w;
    const u8* q = p ? p + a->room : NULL;
    switch ((WgAskKind)a->kind) {
    case WG_ASK_MAP: {
        WgBuffer* b = js_opaque_any(a->object, NULL);
        if (b->promise == a->promise)
            wg_buffer_mapped(b, q);
        break;
    }
    case WG_ASK_DONE:
        js_resolve(w->cx, a->promise, JS_UNDEFINED);
        break;
    case WG_ASK_PIPELINE:
        wg_pipeline_made(js_opaque_any(a->object, NULL), a->promise, q);
        break;
    case WG_ASK_PICTURE:
        wg_canvas_taken(js_opaque_any(a->object, NULL), js_opaque_any(a->promise, NULL), q);
        break;
    }
}

/**
 * Lose all devices of a process that is gone.
 * @param s (WgShare*)
 * @return (void)
 */
static void lose_all(WgShare* s) {
    if (!s->counted)
        s->w->gpu_losses++;
    s->counted = true;
    for (size_t i = 0; i < s->devices.n; i++)
        wg_lose(s->devices.p[i], false,
                gpu_slow(s->gpu) ? "The submitted work took too long."
                                 : "The graphics process has ended.");
}

/**
 * Tell whether somebody still waits for a device.
 * @param s (const WgShare*)
 * @param d (const WgDevice*)
 * @return (bool)
 */
static bool awaited(const WgShare* s, const WgDevice* d) {
    for (size_t i = 0; i < s->waiting.n; i++)
        if (s->waiting.p[i].device == d)
            return true;
    for (size_t i = 0; i < s->sent.n; i++)
        if (s->sent.p[i].device == d)
            return true;
    return false;
}

/**
 * Let the collector have the devices that are lost and that nobody waits for.
 * @param s (WgShare*)
 * @return (void)
 */
static void tidy(WgShare* s) {
    for (size_t i = s->devices.n; i-- > 0;) {
        WgDevice* d = s->devices.p[i];
        if (!d->lost || awaited(s, d))
            continue;
        vec_remove(&s->devices, i);
        web_unkeep(s->w, d);
    }
}

/**
 * Take the answers that were asked for, if they come within so many milliseconds.
 * @param s (WgShare*)
 * @param ms (int)
 * @return (void)
 */
static void take_answers(WgShare* s, int ms) {
    if (!s->asked || !gpu_ready(s->gpu, ms))
        return;
    const u8* p = gpu_answer(s->gpu);
    s->asked    = false;
    s->refs++;
    s->answering = true;
    web_enter(s->w);
    for (size_t i = 0; i < s->sent.n; i++) {
        const WgAsk a = s->sent.p[i];
        answer(s, &a, p);
    }
    s->sent.n = 0;
    if (gpu_lost(s->gpu))
        lose_all(s);
    s->answering = false;
    web_leave(s->w);
    wg_share_drop(s);
}

/**
 * Write the commands that bring the answers which are waited for.
 * @param s (WgShare*)
 * @return (void)
 */
static void send_asks(WgShare* s) {
    u64 room = 0;
    for (size_t i = 0; i < s->waiting.n; i++) {
        WgAsk* a  = &s->waiting.p[i];
        void* o   = a->object ? js_opaque_any(a->object, NULL) : NULL;
        a->room   = room;
        u64 bytes = 0;
        if (a->kind == WG_ASK_MAP) {
            const WgBuffer* b = o;
            if (b->promise != a->promise || !b->o.id)
                continue;
            bytes = b->map_size;
            gpu_put(
                s->gpu, GPU_BUFFER_READ,
                &(GpuBuffer){.from = b->o.id, .from_at = b->map_at, .size = bytes, .room = room},
                sizeof(GpuBuffer), NULL, 0);
        } else if (a->kind == WG_ASK_PIPELINE) {
            bytes = 4;
            gpu_put(s->gpu, GPU_STATUS, &(GpuStatus){.id = ((WgPipeline*)o)->o.id, .room = room},
                    sizeof(GpuStatus), NULL, 0);
        } else if (a->kind == WG_ASK_PICTURE) {
            bytes = wg_canvas_ask(o, js_opaque_any(a->promise, NULL), room);
        }
        room += (bytes + 255) & ~(u64)255;
    }
    for (size_t i = 0; i < s->waiting.n; i++)
        vec_push(&s->sent, s->waiting.p[i]);
    s->waiting.n = 0;
    gpu_ask(s->gpu, MAX(room, 1));
    s->asked  = true;
    s->unsent = false;
}

/**
 * Take answers that have come, and send what waits if the child has nothing to do.
 * @param s (WgShare*)
 * @param ms (int) how long to wait for answers
 * @return (void)
 */
void wg_settle(WgShare* s, int ms) {
    if (s->answering)
        return;
    s->refs++;
    take_answers(s, ms);
    if (!s->asked && gpu_ready(s->gpu, 0)) {
        if (s->waiting.n) {
            send_asks(s);
            take_answers(s, 0);
        } else if (s->unsent) {
            gpu_flush(s->gpu);
            s->unsent = false;
        }
    }
    if (gpu_lost(s->gpu)) {
        s->asked     = false;
        s->answering = true;
        for (size_t i = 0; i < s->waiting.n; i++)
            vec_push(&s->sent, s->waiting.p[i]);
        s->waiting.n = 0;
        web_enter(s->w);
        for (size_t i = 0; i < s->sent.n; i++) {
            const WgAsk a = s->sent.p[i];
            answer(s, &a, NULL);
        }
        s->sent.n = 0;
        lose_all(s);
        s->answering = false;
        web_leave(s->w);
    }
    tidy(s);
    if (s->asked || s->waiting.n || s->unsent)
        poll_later(s);
    wg_share_drop(s);
}

/**
 * Look again whether answers have come.
 * @param w (Web*)
 * @param data (JSValue)
 * @param ud (void*) the process, which has one use for this
 * @return (void)
 */
static void poll(Web* w, JSValue data, void* ud) {
    WgShare* s = ud;
    if (w->dead)
        return;
    s->posted = false;
    wg_settle(s, 0);
    wg_share_drop(s);
}

/**
 * Let go of a process that was started for an adapter; its devices have it by now.
 * @param w (Web*)
 * @param data (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void let_go(Web* w, JSValue data, void* ud) {
    WgShare* s = ud;
    if (w->dead)
        return;
    s->held = false;
    wg_share_drop(s);
}

/**
 * See to it that somebody looks for answers.
 * @param s (WgShare*)
 * @return (void)
 */
static void poll_later(WgShare* s) {
    if (s->posted || s->w->dead)
        return;
    s->posted = true;
    s->refs++;
    web_post_task(s->w, poll, JS_UNDEFINED, s, 1);
}

/**
 * Ask the child for something, once all that was sent before is done.
 * @param d (WgDevice*)
 * @param kind (WgAskKind)
 * @param object (JSValue)
 * @param promise (JSValue)
 * @return (void)
 */
void wg_ask(WgDevice* d, WgAskKind kind, JSValue object, JSValue promise) {
    vec_push(&d->o.share->waiting,
             (WgAsk){.kind = (u8)kind, .device = d, .object = object, .promise = promise});
    poll_later(d->o.share);
}

/**
 * Have the child begin with what was sent to it, if it has nothing else to do.
 * @param d (WgDevice*)
 * @return (void)
 */
void wg_flush(WgDevice* d) {
    WgShare* s = d->o.share;
    if (!s->asked && !s->answering && s->unsent && gpu_ready(s->gpu, 0)) {
        gpu_flush(s->gpu);
        s->unsent = false;
    } else if (s->unsent) {
        poll_later(s);
    }
    if (gpu_lost(s->gpu))
        poll_later(s);
}

/**
 * End the process of a page that goes.
 * @param w (Web*)
 * @return (void)
 */
void web_webgpu_shutdown(Web* w) {
    for (size_t i = g_shares.n; i-- > 0;) {
        WgShare* s = g_shares.p[i];
        if (s->w != w)
            continue;
        const int tasks = s->posted + s->held;
        s->asked = s->posted = s->held = false;
        s->waiting.n = s->sent.n = 0;
        gpu_end(s->gpu);
        for (int k = 0; k < tasks; k++)
            wg_share_drop(s);
    }
}

static bool g_on;

/**
 * Offer WebGPU to pages that are opened from now on, or no longer.
 * @param on (bool)
 * @return (void)
 */
void web_use_webgpu(bool on) {
    g_on = on;
    gpu_allow_webgpu(on);
}

/**
 * Tell whether pages have WebGPU.
 * @return (bool)
 */
bool wg_on(void) { return g_on; }

/**
 * The same for others, that start processes for pages.
 * @return (bool)
 */
bool web_uses_webgpu(void) { return g_on; }

typedef struct WgLimits {
    WebObj o;
    u64 limit[WGL_COUNT];
} WgLimits;

/**
 * Return the most there is of a limit here.
 * @param i (int)
 * @return (u64)
 */
static u64 most_of(int i) {
    return i == WGL_STORAGE_SIZE ? gpu_kind()->most_storage : limits[i].best;
}

/**
 * Make the object that says the limits.
 * @param w (Web*)
 * @param from (const u64*) NULL: the best there are
 * @return (JSValue)
 */
static JSValue limits_new(Web* w, const u64* from) {
    WgLimits* l = web_obj_new(w, WI_GPUSupportedLimits, sizeof *l);
    for (int i = 0; i < WGL_COUNT; i++)
        l->limit[i] = from ? from[i] : most_of(i);
    return l->o.self;
}

/**
 * Return a limit for script.
 * @param w (WCall*)
 * @param i (WgLimit)
 * @return (JSValue)
 */
static JSValue limit_of(WCall* w, WgLimit i) {
    return js_number((f64)((WgLimits*)w->self)->limit[i]);
}

WEB_GET(GPUSupportedLimits, maxTextureDimension1D) { return limit_of(w, WGL_TEXTURE_1D); }

WEB_GET(GPUSupportedLimits, maxTextureDimension2D) { return limit_of(w, WGL_TEXTURE_2D); }

WEB_GET(GPUSupportedLimits, maxTextureDimension3D) { return limit_of(w, WGL_TEXTURE_3D); }

WEB_GET(GPUSupportedLimits, maxTextureArrayLayers) { return limit_of(w, WGL_LAYERS); }

WEB_GET(GPUSupportedLimits, maxBindGroups) { return limit_of(w, WGL_GROUPS); }

WEB_GET(GPUSupportedLimits, maxBindGroupsPlusVertexBuffers) {
    return limit_of(w, WGL_GROUPS_AND_BUFFERS);
}

WEB_GET(GPUSupportedLimits, maxBindingsPerBindGroup) { return limit_of(w, WGL_BINDINGS); }

WEB_GET(GPUSupportedLimits, maxDynamicUniformBuffersPerPipelineLayout) {
    return limit_of(w, WGL_DYNAMIC_UNIFORM);
}

WEB_GET(GPUSupportedLimits, maxDynamicStorageBuffersPerPipelineLayout) {
    return limit_of(w, WGL_DYNAMIC_STORAGE);
}

WEB_GET(GPUSupportedLimits, maxSampledTexturesPerShaderStage) { return limit_of(w, WGL_SAMPLED); }

WEB_GET(GPUSupportedLimits, maxSamplersPerShaderStage) { return limit_of(w, WGL_SAMPLERS); }

WEB_GET(GPUSupportedLimits, maxStorageBuffersPerShaderStage) {
    return limit_of(w, WGL_STORAGE_BUFFERS);
}

WEB_GET(GPUSupportedLimits, maxStorageBuffersInVertexStage) {
    return limit_of(w, WGL_STORAGE_BUFFERS_VERTEX);
}

WEB_GET(GPUSupportedLimits, maxStorageBuffersInFragmentStage) {
    return limit_of(w, WGL_STORAGE_BUFFERS_FRAGMENT);
}

WEB_GET(GPUSupportedLimits, maxStorageTexturesPerShaderStage) {
    return limit_of(w, WGL_STORAGE_TEXTURES);
}

WEB_GET(GPUSupportedLimits, maxStorageTexturesInVertexStage) {
    return limit_of(w, WGL_STORAGE_TEXTURES_VERTEX);
}

WEB_GET(GPUSupportedLimits, maxStorageTexturesInFragmentStage) {
    return limit_of(w, WGL_STORAGE_TEXTURES_FRAGMENT);
}

WEB_GET(GPUSupportedLimits, maxUniformBuffersPerShaderStage) {
    return limit_of(w, WGL_UNIFORM_BUFFERS);
}

WEB_GET(GPUSupportedLimits, maxUniformBufferBindingSize) { return limit_of(w, WGL_UNIFORM_SIZE); }

WEB_GET(GPUSupportedLimits, maxStorageBufferBindingSize) { return limit_of(w, WGL_STORAGE_SIZE); }

WEB_GET(GPUSupportedLimits, minUniformBufferOffsetAlignment) {
    return limit_of(w, WGL_UNIFORM_ALIGN);
}

WEB_GET(GPUSupportedLimits, minStorageBufferOffsetAlignment) {
    return limit_of(w, WGL_STORAGE_ALIGN);
}

WEB_GET(GPUSupportedLimits, maxVertexBuffers) { return limit_of(w, WGL_VERTEX_BUFFERS); }

WEB_GET(GPUSupportedLimits, maxBufferSize) { return limit_of(w, WGL_BUFFER_SIZE); }

WEB_GET(GPUSupportedLimits, maxVertexAttributes) { return limit_of(w, WGL_ATTRIBUTES); }

WEB_GET(GPUSupportedLimits, maxVertexBufferArrayStride) { return limit_of(w, WGL_STRIDE); }

WEB_GET(GPUSupportedLimits, maxInterStageShaderVariables) { return limit_of(w, WGL_VARYINGS); }

WEB_GET(GPUSupportedLimits, maxColorAttachments) { return limit_of(w, WGL_COLORS); }

WEB_GET(GPUSupportedLimits, maxColorAttachmentBytesPerSample) {
    return limit_of(w, WGL_COLOR_BYTES);
}

WEB_GET(GPUSupportedLimits, maxComputeWorkgroupStorageSize) {
    return limit_of(w, WGL_WORKGROUP_STORAGE);
}

WEB_GET(GPUSupportedLimits, maxComputeInvocationsPerWorkgroup) {
    return limit_of(w, WGL_INVOCATIONS);
}

WEB_GET(GPUSupportedLimits, maxComputeWorkgroupSizeX) { return limit_of(w, WGL_SIZE_X); }

WEB_GET(GPUSupportedLimits, maxComputeWorkgroupSizeY) { return limit_of(w, WGL_SIZE_Y); }

WEB_GET(GPUSupportedLimits, maxComputeWorkgroupSizeZ) { return limit_of(w, WGL_SIZE_Z); }

WEB_GET(GPUSupportedLimits, maxComputeWorkgroupsPerDimension) { return limit_of(w, WGL_DISPATCH); }

typedef struct WgFeatures {
    WebObj o;
    JSValue set;
} WgFeatures;

/**
 * Return the set behind an object of features.
 * @param p (void*)
 * @return (JSValue*)
 */
static JSValue* features_backing(void* p) { return &((WgFeatures*)p)->set; }

/**
 * Mark the set behind an object of features.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void features_trace(JSTracer* t, void* p) { js_trace(t, ((WgFeatures*)p)->set); }

WEB_CLASS(GPUSupportedFeatures, .trace = features_trace, .backing = features_backing);
WEB_CLASS(WGSLLanguageFeatures, .trace = features_trace, .backing = features_backing);

/**
 * Make the object that says the features.
 * @param w (Web*)
 * @param features (u64) bits
 * @return (JSValue)
 */
static JSValue features_new(Web* w, u64 features) {
    WgFeatures* f    = web_obj_new(w, WI_GPUSupportedFeatures, sizeof *f);
    const WebEnum* e = wg_enum("GPUFeatureName");
    f->set           = js_map_new(w->cx, true);
    for (int i = 0; i < e->n; i++)
        if (features >> i & 1)
            js_map_put(w->cx, f->set, js_string(w->cx, str_c(e->v[i])), JS_UNDEFINED);
    return f->o.self;
}

WEB_GET(GPU, wgslLanguageFeatures) {
    static const char* const names[] = {
        "readonly_and_readwrite_storage_textures", "packed_4x8_integer_dot_product",
        "unrestricted_pointer_parameters", "pointer_composite_access"};
    WgFeatures* f = web_obj_new(w->w, WI_WGSLLanguageFeatures, sizeof *f);
    f->set        = js_map_new(w->cx, true);
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        js_map_put(w->cx, f->set, js_string(w->cx, str_c(names[i])), JS_UNDEFINED);
    return f->o.self;
}

WEB_GET(GPUAdapterInfo, vendor) { return web_str(w->w, str_c(gpu_kind()->vendor)); }

WEB_GET(GPUAdapterInfo, architecture) { return web_str(w->w, str_c(gpu_kind()->architecture)); }

WEB_GET(GPUAdapterInfo, device) { return web_str(w->w, S("")); }

WEB_GET(GPUAdapterInfo, description) { return web_str(w->w, S("")); }

WEB_GET(GPUAdapterInfo, subgroupMinSize) { return js_int(4); }

WEB_GET(GPUAdapterInfo, subgroupMaxSize) { return js_int(64); }

WEB_GET(GPUAdapterInfo, isFallbackAdapter) { return JS_FALSE; }

typedef struct WgAdapter {
    WebObj o;
    bool used;
} WgAdapter;

/**
 * Return the bits of all features there are.
 * @return (u64)
 */
static u64 all_features(void) {
    const GpuKind* k = gpu_kind();
    u64 all          = 0;
    for (size_t i = 0; i < ARRAY_LEN(offered); i++)
        all |= 1ull << offered[i];
    if (!k->etc2)
        all &= ~(1ull << WE_GPUFeatureName_texture_compression_etc2);
    if (!k->f16)
        all &= ~(1ull << WE_GPUFeatureName_shader_f16);
    if (!k->bgra_storage)
        all &= ~(1ull << WE_GPUFeatureName_bgra8unorm_storage);
    return all;
}

WEB_GET(NavigatorGPU, gpu) {
    WebObj* o = web_obj_new(w->w, WI_GPU, sizeof *o);
    return o->self;
}

WEB_OP(GPU, requestAdapter) {
    const WVal* d   = w->a[0].dict;
    const Str level = d[WD_GPURequestAdapterOptions_featureLevel].s;
    const bool ok   = str_eq(level, S("core")) || str_eq(level, S("compatibility"));
    WgShare* s      = ok && !d[WD_GPURequestAdapterOptions_forceFallbackAdapter].b &&
                              !d[WD_GPURequestAdapterOptions_xrCompatible].b
                          ? wg_share_of(w->w)
                          : NULL;
    if (!s)
        return soon(w->w, JS_NULL, false);
    WgAdapter* a = web_obj_new(w->w, WI_GPUAdapter, sizeof *a);
    if (s->held) {
        wg_share_drop(s);
    } else {
        s->held = true;
        web_post_task(w->w, let_go, JS_UNDEFINED, s, HOLD_MS);
    }
    return soon(w->w, a->o.self, false);
}

WEB_OP(GPU, getPreferredCanvasFormat) { return web_str(w->w, S("bgra8unorm")); }

WEB_GET(GPUAdapter, features) { return features_new(w->w, all_features()); }

WEB_GET(GPUAdapter, limits) { return limits_new(w->w, NULL); }

/**
 * Make the object that says which chip it is.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue info_new(Web* w) {
    WebObj* o = web_obj_new(w, WI_GPUAdapterInfo, sizeof *o);
    return o->self;
}

WEB_GET(GPUAdapter, info) { return info_new(w->w); }

/**
 * Mark what a device refers to, and what its page waits for.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void device_trace(JSTracer* t, void* p) {
    WgDevice* d = p;
    if (d->lost_promise)
        js_trace(t, d->lost_promise);
    if (d->queue)
        js_trace(t, d->queue);
    for (int list = 0; list < 2; list++) {
        const WgShare* s = d->o.share;
        const size_t n   = list ? s->sent.n : s->waiting.n;
        for (size_t i = 0; i < n; i++) {
            const WgAsk* a = list ? &s->sent.p[i] : &s->waiting.p[i];
            if (a->device != d)
                continue;
            if (a->object)
                js_trace(t, a->object);
            if (a->promise)
                js_trace(t, a->promise);
        }
    }
}

/**
 * Free a device.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void device_finalize(JSRuntime* rt, void* p) {
    WgDevice* d = p;
    for (size_t i = 0; i < d->scopes.n; i++)
        free((char*)d->scopes.p[i].message.p);
    vec_free(&d->scopes);
    wg_object_finalize(rt, p);
}

WEB_CLASS(GPUDevice, .trace = device_trace, .finalize = device_finalize);
WEB_CLASS(GPUQueue, .trace = wg_object_trace, .finalize = wg_object_finalize);

typedef struct WgLostInfo {
    WebObj o;
    bool by_script;
    const char* why;
} WgLostInfo;

WEB_GET(GPUDeviceLostInfo, reason) {
    return web_str(w->w, ((WgLostInfo*)w->self)->by_script ? S("destroyed") : S("unknown"));
}

WEB_GET(GPUDeviceLostInfo, message) { return web_str(w->w, str_c(((WgLostInfo*)w->self)->why)); }

/**
 * Lose a device: from now on it does nothing, and script is told.
 * @param d (WgDevice*)
 * @param by_script (bool)
 * @param why (const char*) static
 * @return (void)
 */
void wg_lose(WgDevice* d, bool by_script, const char* why) {
    Web* w = d->o.t.o.w;
    if (d->lost)
        return;
    for (size_t i = d->o.share->mapped.n; i-- > 0;) {
        WgBuffer* b = d->o.share->mapped.p[i];
        if (js_is_live(w->rt->rt, b->o.t.o.self) && b->o.device == d)
            wg_buffer_unmap(b);
    }
    d->lost          = true;
    WgLostInfo* info = web_obj_new(w, WI_GPUDeviceLostInfo, sizeof *info);
    info->by_script  = by_script;
    info->why        = why;
    if (!w->dead)
        js_resolve(w->cx, d->lost_promise, info->o.self);
    poll_later(d->o.share);
}

/**
 * Tell whether a device has a feature.
 * @param d (const WgDevice*)
 * @param feature (int)
 * @return (bool)
 */
bool wg_has(const WgDevice* d, int feature) { return d->features >> feature & 1; }

WEB_GET(GPUDevice, lost) { return ((WgDevice*)w->self)->lost_promise; }

WEB_GET(GPUDevice, queue) { return ((WgDevice*)w->self)->queue; }

WEB_GET(GPUDevice, limits) { return limits_new(w->w, ((WgDevice*)w->self)->limit); }

WEB_GET(GPUDevice, features) { return features_new(w->w, ((WgDevice*)w->self)->features); }

WEB_GET(GPUDevice, adapterInfo) { return info_new(w->w); }

WEB_OP(GPUDevice, destroy) {
    WgDevice* d = w->self;
    wg_lose(d, true, "The device was destroyed.");
    return JS_UNDEFINED;
}

/**
 * Take the limits that script wants.
 * @param asked (const WVal*) a record
 * @param out (u64*)
 * @return (bool) false: there is no such limit, or not that much of it
 */
static bool take_limits(const WVal* asked, u64* out) {
    for (int i = 0; i < WGL_COUNT; i++)
        out[i] = limits[i].usual;
    for (u32 k = 0; asked->has && k < asked->seq.n; k++) {
        const WVal *name = &asked->seq.v[k * 2], *v = name + 1;
        int i = 0;
        while (i < WGL_COUNT && !str_eq(name->s, str_c(limits[i].name)))
            i++;
        if (v->kind == WT_UNDEF)
            continue;
        if (i == WGL_COUNT)
            return false;
        const bool least = i == WGL_UNIFORM_ALIGN || i == WGL_STORAGE_ALIGN;
        if (least ? v->ul < most_of(i) || (v->ul & (v->ul - 1)) || v->ul > UINT32_MAX
                  : v->ul > most_of(i))
            return false;
        out[i] = least ? MIN(out[i], v->ul) : MAX(out[i], v->ul);
    }
    const u64 buffers        = MAX(MAX(out[WGL_STORAGE_BUFFERS], out[WGL_STORAGE_BUFFERS_VERTEX]),
                                   out[WGL_STORAGE_BUFFERS_FRAGMENT]);
    const u64 textures       = MAX(MAX(out[WGL_STORAGE_TEXTURES], out[WGL_STORAGE_TEXTURES_VERTEX]),
                                   out[WGL_STORAGE_TEXTURES_FRAGMENT]);
    out[WGL_STORAGE_BUFFERS] = out[WGL_STORAGE_BUFFERS_VERTEX] = buffers;
    out[WGL_STORAGE_BUFFERS_FRAGMENT]                          = buffers;
    out[WGL_STORAGE_TEXTURES] = out[WGL_STORAGE_TEXTURES_VERTEX] = textures;
    out[WGL_STORAGE_TEXTURES_FRAGMENT]                           = textures;
    return true;
}

WEB_OP(GPUAdapter, requestDevice) {
    WgAdapter* a      = w->self;
    const WVal* d     = w->a[0].dict;
    const WVal* names = &d[WD_GPUDeviceDescriptor_requiredFeatures];
    u64 limit[WGL_COUNT], features = 1ull << WE_GPUFeatureName_core_features_and_limits;
    for (u32 i = 0; i < names->seq.n; i++)
        features |= 1ull << names->seq.v[i].e;
    if (features & ~all_features())
        return web_type_error(w, "A feature is not supported.");
    if (!take_limits(&d[WD_GPUDeviceDescriptor_requiredLimits], limit))
        return soon(w->w,
                    web_dom_exception(w->w, S("OperationError"),
                                      S("A limit is unknown, or more than there is.")),
                    true);
    if (a->used)
        return soon(w->w,
                    web_dom_exception(w->w, S("OperationError"),
                                      S("The adapter has given its device already.")),
                    true);
    a->used    = true;
    WgShare* s = wg_share_of(w->w);
    if (s && s->devices.n >= DEVICES_MAX) {
        wg_share_drop(s);
        s = NULL;
    }
    if (!s)
        return soon(
            w->w, web_dom_exception(w->w, S("OperationError"), S("There is no device now.")), true);
    WgDevice* v   = web_obj_new(w->w, WI_GPUDevice, sizeof *v);
    const Str lbl = d[WD_GPUDeviceDescriptor_label].s;
    v->o.share    = s;
    v->o.device   = v;
    v->o.label    = lbl.n ? str_n(str_dupz(lbl), lbl.n) : (Str){0};
    v->features   = features;
    memcpy(v->limit, limit, sizeof limit);
    v->lost_promise = js_promise_new(w->cx);
    const WVal* q   = &d[WD_GPUDeviceDescriptor_defaultQueue];
    v->queue =
        web_obj_js(wg_new(v, WI_GPUQueue, sizeof(WgQueue),
                          q->has && q->dict ? q->dict[WD_GPUQueueDescriptor_label].s : (Str){0}));
    vec_push(&s->devices, v);
    web_keep(w->w, v);
    return soon(w->w, v->o.t.o.self, false);
}

WEB_OP(GPUQueue, onSubmittedWorkDone) {
    WgDevice* d     = ((WgObject*)w->self)->device;
    const JSValue p = js_promise_new(w->cx);
    if (d->lost)
        return soon(w->w, JS_UNDEFINED, false);
    wg_ask(d, WG_ASK_DONE, 0, p);
    return p;
}
