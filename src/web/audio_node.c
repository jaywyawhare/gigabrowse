#include "webaudio.h"

typedef enum { FREE, PAIR, SPLIT, MERGE, OUTPUT, SCRIPT } Law;

/**
 * Return what may be changed about the channels of a node.
 * @param o (const AudioObj*)
 * @return (Law)
 */
static Law law_of(const AudioObj* o) {
    switch (o->t.o.iface) {
    case WI_PannerNode:
    case WI_StereoPannerNode:
    case WI_ConvolverNode:
    case WI_DynamicsCompressorNode:
        return PAIR;
    case WI_ChannelSplitterNode:
        return SPLIT;
    case WI_ChannelMergerNode:
        return MERGE;
    case WI_AudioDestinationNode:
        return OUTPUT;
    case WI_ScriptProcessorNode:
        return SCRIPT;
    default:
        return FREE;
    }
}

/**
 * Tell the engine how inputs are to be mixed.
 * @param o (AudioObj*)
 * @return (void)
 */
static void put_channels(AudioObj* o) {
    if (o->n)
        audio_node_channels(o->n, o->channels, o->mode, o->discrete);
}

/**
 * Take another channelCount.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param n (u32)
 * @return (bool) false: threw
 */
static bool set_count(WCall* w, AudioObj* o, u32 n) {
    const Law law     = law_of(o);
    const char* error = NULL;
    if (law == OUTPUT && !o->c->offline && (int)n > audio_ctx_most(o->c))
        error = "IndexSizeError";
    else if ((int)n == o->channels)
        return true;
    else if (law == SPLIT || law == MERGE || (law == OUTPUT && o->c->offline))
        error = "InvalidStateError";
    else if (n < 1 || n > AUDIO_CHANNELS || (law == PAIR && n > 2) || law == SCRIPT)
        error = "NotSupportedError";
    if (error) {
        web_fail(w, error, "This node cannot have a channelCount of %u.", n);
        return false;
    }
    o->channels = (int)n;
    put_channels(o);
    if (law == OUTPUT && !o->c->offline)
        audio_ctx_move(o->c);
    return true;
}

/**
 * Take another channelCountMode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param mode (int)
 * @return (bool) false: threw
 */
static bool set_mode(WCall* w, AudioObj* o, int mode) {
    const Law law     = law_of(o);
    const char* error = NULL;
    if (mode == o->mode)
        return true;
    if (law == SPLIT || law == MERGE || (law == OUTPUT && o->c->offline))
        error = "InvalidStateError";
    else if ((law == PAIR && mode == AUDIO_MAX) || law == SCRIPT)
        error = "NotSupportedError";
    if (error) {
        web_fail(w, error, "This node cannot have that channelCountMode.");
        return false;
    }
    o->mode = mode;
    put_channels(o);
    return true;
}

/**
 * Take another channelInterpretation.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param discrete (bool)
 * @return (bool) false: threw
 */
static bool set_meaning(WCall* w, AudioObj* o, bool discrete) {
    if (law_of(o) == SPLIT && !discrete) {
        web_fail(w, "InvalidStateError", "This node cannot have that channelInterpretation.");
        return false;
    }
    o->discrete = discrete;
    put_channels(o);
    return true;
}

/**
 * Tracer of nodes.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
void audio_obj_trace(JSTracer* t, void* p) {
    AudioObj* o = p;
    js_trace(t, o->ctx);
    js_trace(t, o->thing);
    js_trace(t, o->thing2);
    for (size_t i = 0; i < ARRAY_LEN(o->params); i++)
        js_trace(t, o->params[i]);
}

/**
 * Finalizer of nodes: what they play goes on.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
void audio_obj_free(JSRuntime* rt, void* p) {
    AudioObj* o = p;
    UNUSED(rt);
    vec_free(&o->wires);
    free(o->a);
    free(o->b);
    if (!o->n)
        return;
    if (web_is_a(o->t.o.iface, WI_AudioNode) && o->t.o.iface != WI_AudioDestinationNode)
        audio_node_drop(o->n);
    audio_graph_unref(o->g);
}

/**
 * Give an object its node.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param s (AudioSpec*) without ud
 * @param opt (const WVal*) a dictionary that begins with AudioNodeOptions, or NULL
 * @return (bool) false: threw
 */
bool audio_obj_init(WCall* w, AudioObj* o, AudioCtx* c, AudioSpec* s, const WVal* opt) {
    static const u8 params[AUDIO_KINDS] = {
        [AUDIO_GAIN] = 1,       [AUDIO_DELAY] = 1,  [AUDIO_BIQUAD] = 4,
        [AUDIO_STEREO] = 1,     [AUDIO_PANNER] = 6, [AUDIO_CONSTANT] = 1,
        [AUDIO_COMPRESSOR] = 5, [AUDIO_BUFFER] = 2, [AUDIO_OSCILLATOR] = 2,
    };
    o->ctx = SELF(c);
    o->c   = c;
    o->id  = ++c->ids;
    s->ud  = (void*)(uintptr_t)o->id;
    if (!s->channels)
        s->channels = 2;
    o->inputs   = s->inputs;
    o->outputs  = s->outputs;
    o->channels = s->channels;
    o->mode     = s->mode;
    o->discrete = s->discrete;
    if (opt && opt[WD_AudioNodeOptions_channelCount].has &&
        !set_count(w, o, opt[WD_AudioNodeOptions_channelCount].u))
        return false;
    if (opt && opt[WD_AudioNodeOptions_channelCountMode].has &&
        !set_mode(w, o, opt[WD_AudioNodeOptions_channelCountMode].e))
        return false;
    if (opt && opt[WD_AudioNodeOptions_channelInterpretation].has &&
        !set_meaning(w, o, opt[WD_AudioNodeOptions_channelInterpretation].e))
        return false;
    s->channels = o->channels;
    s->mode     = (u8)o->mode;
    s->discrete = o->discrete;
    o->n        = audio_node_new(c->g, s);
    o->g        = audio_graph_ref(c->g);
    for (int i = 0; i < params[s->kind]; i++)
        o->params[i] =
            audio_param_js(c->t.o.w, o, i, s->kind == AUDIO_COMPRESSOR || s->kind == AUDIO_BUFFER);
    return true;
}

WEB_CLASS(AudioNode, .trace = audio_obj_trace, .finalize = audio_obj_free);

WEB_GET(AudioNode, context) { return AOBJ->ctx; }

WEB_GET(AudioNode, numberOfInputs) { return js_int(AOBJ->inputs); }

WEB_GET(AudioNode, numberOfOutputs) { return js_int(AOBJ->outputs); }

WEB_GET(AudioNode, channelCount) { return js_int(AOBJ->channels); }

WEB_SET(AudioNode, channelCount) {
    return set_count(w, AOBJ, w->a[0].u) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_GET(AudioNode, channelCountMode) {
    static const char* const names[] = {"max", "clamped-max", "explicit"};
    return web_str(w->w, str_c(names[AOBJ->mode]));
}

WEB_SET(AudioNode, channelCountMode) {
    return set_mode(w, AOBJ, w->a[0].e) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_GET(AudioNode, channelInterpretation) {
    return web_str(w->w, AOBJ->discrete ? S("discrete") : S("speakers"));
}

WEB_SET(AudioNode, channelInterpretation) {
    return set_meaning(w, AOBJ, w->a[0].e) ? JS_UNDEFINED : JS_EXCEPTION;
}

/**
 * Tell whether a node has an output.
 * @param w (WCall*)
 * @param o (const AudioObj*)
 * @param i (u32)
 * @return (bool) false: threw
 */
static bool has_output(WCall* w, const AudioObj* o, u32 i) {
    if (i < (u32)o->outputs)
        return true;
    web_fail(w, "IndexSizeError", "The output index (%u) is not below the number of outputs (%d).",
             i, o->outputs);
    return false;
}

/**
 * Remember a connection.
 * @param o (AudioObj*)
 * @param to (u64)
 * @param out (int)
 * @param in (int)
 * @return (void)
 */
static void wire(AudioObj* o, u64 to, int out, int in) {
    for (size_t i = 0; i < o->wires.n; i++)
        if (o->wires.p[i].to == to && o->wires.p[i].out == out && o->wires.p[i].in == in)
            return;
    vec_push(&o->wires, (AudioWire){to, out, in});
}

WEB_OP(AudioNode, connect) {
    AudioObj *o = AOBJ, *to;
    int index;
    AudioParam* p = audio_param_of(w->a[0].v, &to, &index);
    const u32 out = w->a[1].u, in = p ? 0 : w->a[2].u;
    if (!p)
        to = w->a[0].p;
    if (to->c != o->c)
        return web_fail(w, "InvalidAccessError",
                        "The destination belongs to another audio context.");
    if (!has_output(w, o, out))
        return JS_EXCEPTION;
    if (p) {
        audio_connect_param(o->n, (int)out, p);
        wire(o, to->id, (int)out, -1 - index);
        return JS_UNDEFINED;
    }
    if (in >= (u32)to->inputs)
        return web_fail(w, "IndexSizeError",
                        "The input index (%u) is not below the number of inputs (%d).", in,
                        to->inputs);
    audio_connect(o->n, (int)out, to->n, (int)in);
    wire(o, to->id, (int)out, (int)in);
    return w->a[0].v;
}

typedef struct Cut {
    const AudioObj* to;
    AudioParam* p;
    int out, in;
} Cut;

/**
 * Read the arguments of disconnect().
 * @param w (WCall*) with an argument at least
 * @param k (Cut*)
 * @return (bool) false: threw
 */
static bool read_cut(WCall* w, Cut* k) {
    AudioObj* to = NULL;
    int index    = 0;
    *k           = (Cut){.out = -1, .in = -1};
    if (js_is_number(w->a[0].v) || w->a[0].kind == WT_ULONG)
        k->out = (int)MIN(w->a[0].u, INT32_MAX);
    else {
        k->p  = audio_param_of(w->a[0].v, &to, &index);
        k->to = k->p ? to : w->a[0].p;
        if (w->argc > 1 && w->a[1].has)
            k->out = (int)MIN(w->a[1].u, INT32_MAX);
        if (k->p)
            k->in = -1 - index;
        else if (w->argc > 2 && w->a[2].has)
            k->in = (int)MIN(w->a[2].u, INT32_MAX);
    }
    if (k->out >= 0 && !has_output(w, AOBJ, (u32)k->out))
        return false;
    if (!k->to || k->p || k->in < k->to->inputs)
        return true;
    web_fail(w, "IndexSizeError", "The input index (%d) is not below the number of inputs (%d).",
             k->in, k->to->inputs);
    return false;
}

/**
 * Tell whether a connection is one of those meant.
 * @param k (const Cut*)
 * @param x (const AudioWire*)
 * @return (bool)
 */
static bool cuts(const Cut* k, const AudioWire* x) {
    if (k->out >= 0 && x->out != k->out)
        return false;
    if (!k->to)
        return true;
    return x->to == k->to->id && (k->p || k->in >= 0 ? x->in == k->in : x->in >= 0);
}

WEB_OP(AudioNode, disconnect) {
    AudioObj* o = AOBJ;
    Cut k;
    bool any = false;
    if (!w->argc) {
        o->wires.n = 0;
        audio_disconnect(o->n, -1, NULL, -1);
        return JS_UNDEFINED;
    }
    if (!read_cut(w, &k))
        return JS_EXCEPTION;
    for (size_t i = o->wires.n; i-- > 0;)
        if (cuts(&k, &o->wires.p[i])) {
            any = true;
            vec_remove(&o->wires, i);
        }
    if (!any && k.to)
        return web_fail(w, "InvalidAccessError", "The given destination is not connected.");
    if (k.p)
        audio_disconnect_param(o->n, k.out, k.p);
    else
        audio_disconnect(o->n, k.out, k.to ? k.to->n : NULL, k.in);
    return JS_UNDEFINED;
}

#define AUDIO_CTOR(I, fn)                                                                          \
    WEB_CTOR(I) {                                                                                  \
        AudioObj* o = web_obj_new_ctor(w, sizeof *o);                                              \
        if (!o)                                                                                    \
            return JS_EXCEPTION;                                                                   \
        JSValue self  = SELF(o);                                                                   \
        const bool ok = fn(w, o, w->a[0].p, w->a[1].dict);                                         \
        HOLD(self);                                                                                \
        return ok ? self : JS_EXCEPTION;                                                           \
    }                                                                                              \
    WEB_CLASS(I, .trace = audio_obj_trace, .finalize = audio_obj_free);
#define AUDIO_MAKE(I, create, fn)                                                                  \
    WEB_OP(BaseAudioContext, create) { return make(w, WI_##I, fn); }

typedef bool (*MakeFn)(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d);

/**
 * Make a node without options.
 * @param w (WCall*) of a function of the context
 * @param id (WebIfaceId)
 * @param fn (MakeFn)
 * @return (JSValue)
 */
static JSValue make(WCall* w, WebIfaceId id, MakeFn fn) {
    AudioObj* o   = web_obj_new(w->w, id, sizeof *o);
    JSValue self  = SELF(o);
    const bool ok = fn(w, o, CTX, NULL);
    HOLD(self);
    return ok ? self : JS_EXCEPTION;
}

/**
 * GainNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_gain(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(w, o, c, &(AudioSpec){.kind = AUDIO_GAIN, .inputs = 1, .outputs = 1}, d))
        return false;
    audio_param_first(o, AUDIO_P_GAIN, d, WD_GainOptions_gain);
    return true;
}

AUDIO_CTOR(GainNode, make_gain)
AUDIO_MAKE(GainNode, createGain, make_gain)

WEB_GET(GainNode, gain) { return AOBJ->params[AUDIO_P_GAIN]; }

/**
 * DelayNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*) NULL: the first argument is the longest delay
 * @return (bool)
 */
static bool make_delay(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    const f64 max = d ? d[WD_DelayOptions_maxDelayTime].d : w->a[0].d;
    if (!(max > 0 && max < 180)) {
        web_fail(w, "NotSupportedError", "The longest delay (%g) is not between 0 and 180.", max);
        return false;
    }
    if (!audio_obj_init(
            w, o, c, &(AudioSpec){.kind = AUDIO_DELAY, .inputs = 1, .outputs = 1, .max_delay = max},
            d))
        return false;
    audio_param_first(o, AUDIO_P_DELAY, d, WD_DelayOptions_delayTime);
    return true;
}

AUDIO_CTOR(DelayNode, make_delay)
AUDIO_MAKE(DelayNode, createDelay, make_delay)

WEB_GET(DelayNode, delayTime) { return AOBJ->params[AUDIO_P_DELAY]; }

/**
 * BiquadFilterNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_biquad(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(w, o, c, &(AudioSpec){.kind = AUDIO_BIQUAD, .inputs = 1, .outputs = 1}, d))
        return false;
    audio_param_first(o, AUDIO_P_FREQUENCY, d, WD_BiquadFilterOptions_frequency);
    audio_param_first(o, AUDIO_P_DETUNE, d, WD_BiquadFilterOptions_detune);
    audio_param_first(o, AUDIO_P_Q, d, WD_BiquadFilterOptions_Q);
    audio_param_first(o, AUDIO_P_BGAIN, d, WD_BiquadFilterOptions_gain);
    o->type = d ? d[WD_BiquadFilterOptions_type].e : AUDIO_LOWPASS;
    audio_biquad_type(o->n, o->type);
    return true;
}

AUDIO_CTOR(BiquadFilterNode, make_biquad)
AUDIO_MAKE(BiquadFilterNode, createBiquadFilter, make_biquad)

WEB_GET(BiquadFilterNode, type) {
    static const char* const names[] = {"lowpass",   "highpass", "bandpass", "lowshelf",
                                        "highshelf", "peaking",  "notch",    "allpass"};
    return web_str(w->w, str_c(names[AOBJ->type]));
}

WEB_SET(BiquadFilterNode, type) {
    AOBJ->type = w->a[0].e;
    audio_biquad_type(AOBJ->n, AOBJ->type);
    return JS_UNDEFINED;
}

WEB_GET(BiquadFilterNode, frequency) { return AOBJ->params[AUDIO_P_FREQUENCY]; }

WEB_GET(BiquadFilterNode, detune) { return AOBJ->params[AUDIO_P_DETUNE]; }

WEB_GET(BiquadFilterNode, Q) { return AOBJ->params[AUDIO_P_Q]; }

WEB_GET(BiquadFilterNode, gain) { return AOBJ->params[AUDIO_P_BGAIN]; }

/**
 * Answer getFrequencyResponse().
 * @param w (WCall*)
 * @param b (const f64*)
 * @param nb (int)
 * @param a (const f64*)
 * @param na (int)
 * @return (JSValue)
 */
static JSValue response(WCall* w, const f64* b, int nb, const f64* a, int na) {
    size_t n, nm, np;
    const f32* hz = audio_view(w->a[0].v, &n);
    f32 *mag = audio_view(w->a[1].v, &nm), *phase = audio_view(w->a[2].v, &np);
    if (n != nm || n != np)
        return web_fail(w, "InvalidAccessError", "The three arrays differ in length.");
    for (size_t i = 0; i < n; i++)
        audio_response(b, nb, a, na, (f64)hz[i] / AOBJ->c->rate, &mag[i], &phase[i]);
    return JS_UNDEFINED;
}

WEB_OP(BiquadFilterNode, getFrequencyResponse) {
    f32 v[4];
    for (int i = 0; i < 4; i++)
        v[i] = audio_param_get(audio_param(AOBJ->n, i));
    const AudioFilter f = audio_biquad(AOBJ->type, AOBJ->c->rate, v[AUDIO_P_FREQUENCY],
                                       v[AUDIO_P_DETUNE], v[AUDIO_P_Q], v[AUDIO_P_BGAIN]);
    return response(w, (f64[]){f.b0, f.b1, f.b2}, 3, (f64[]){1, f.a1, f.a2}, 3);
}

/**
 * Copy the coefficients of a filter.
 * @param s (WSeq)
 * @return (f64*)
 */
static f64* numbers(WSeq s) {
    f64* v = xcalloc(s.n, sizeof *v);
    for (u32 i = 0; i < s.n; i++)
        v[i] = s.v[i].d;
    return v;
}

/**
 * IIRFilterNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*) NULL: the arguments are the coefficients
 * @return (bool)
 */
static bool make_iir(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    const WSeq b = d ? d[WD_IIRFilterOptions_feedforward].seq : w->a[0].seq,
               a = d ? d[WD_IIRFilterOptions_feedback].seq : w->a[1].seq;
    bool any     = false;
    if (b.n < 1 || b.n > 20 || a.n < 1 || a.n > 20) {
        web_fail(w, "NotSupportedError", "A filter has 1 to 20 coefficients of each kind.");
        return false;
    }
    for (u32 i = 0; i < b.n; i++)
        any |= b.v[i].d != 0;
    if (!any || a.v[0].d == 0) {
        web_fail(w, "InvalidStateError",
                 "The first feedback coefficient, or all feedforward coefficients, are 0.");
        return false;
    }
    if (!audio_obj_init(w, o, c, &(AudioSpec){.kind = AUDIO_IIR, .inputs = 1, .outputs = 1}, d))
        return false;
    o->b  = numbers(b);
    o->a  = numbers(a);
    o->nb = (int)b.n;
    o->na = (int)a.n;
    audio_iir_set(o->n, o->b, o->nb, o->a, o->na);
    return true;
}

AUDIO_CTOR(IIRFilterNode, make_iir)
AUDIO_MAKE(IIRFilterNode, createIIRFilter, make_iir)

WEB_OP(IIRFilterNode, getFrequencyResponse) {
    return response(w, AOBJ->b, AOBJ->nb, AOBJ->a, AOBJ->na);
}

/**
 * Give a shaper its curve.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param v (const f32*)
 * @param n (size_t)
 * @return (bool)
 */
static bool put_curve(WCall* w, AudioObj* o, const f32* v, size_t n) {
    if (n < 2) {
        web_fail(w, "InvalidStateError", "A curve needs two values at least.");
        return false;
    }
    o->thing = audio_floats(w->w, v, n);
    audio_shaper_set(o->n, v, n);
    return !js_is_exception(o->thing);
}

/**
 * WaveShaperNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_shaper(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(w, o, c, &(AudioSpec){.kind = AUDIO_SHAPER, .inputs = 1, .outputs = 1}, d))
        return false;
    o->thing = JS_NULL;
    o->type  = d ? d[WD_WaveShaperOptions_oversample].e : 0;
    audio_shaper_oversample(o->n, 1 << o->type);
    if (!d || !d[WD_WaveShaperOptions_curve].has)
        return true;
    const WSeq s = d[WD_WaveShaperOptions_curve].seq;
    f32* v       = arena_array(&w->ar, f32, s.n + 1);
    for (u32 i = 0; i < s.n; i++)
        v[i] = (f32)s.v[i].d;
    return put_curve(w, o, v, s.n);
}

AUDIO_CTOR(WaveShaperNode, make_shaper)
AUDIO_MAKE(WaveShaperNode, createWaveShaper, make_shaper)

WEB_GET(WaveShaperNode, curve) { return AOBJ->thing; }

WEB_SET(WaveShaperNode, curve) {
    size_t n;
    if (js_is_null(w->a[0].v)) {
        AOBJ->thing = JS_NULL;
        audio_shaper_set(AOBJ->n, NULL, 0);
        return JS_UNDEFINED;
    }
    const f32* v = audio_view(w->a[0].v, &n);
    f32* own     = arena_array(&w->ar, f32, n + 1);
    if (n)
        memcpy(own, v, n * sizeof *v);
    return put_curve(w, AOBJ, own, n) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_GET(WaveShaperNode, oversample) {
    static const char* const names[] = {"none", "2x", "4x"};
    return web_str(w->w, str_c(names[AOBJ->type]));
}

WEB_SET(WaveShaperNode, oversample) {
    if (AOBJ->type != w->a[0].e)
        audio_shaper_oversample(AOBJ->n, 1 << w->a[0].e);
    AOBJ->type = w->a[0].e;
    return JS_UNDEFINED;
}

/**
 * StereoPannerNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_stereo(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(
            w, o, c,
            &(AudioSpec){.kind = AUDIO_STEREO, .inputs = 1, .outputs = 1, .mode = AUDIO_CLAMPED},
            d))
        return false;
    audio_param_first(o, AUDIO_P_PAN, d, WD_StereoPannerOptions_pan);
    return true;
}

AUDIO_CTOR(StereoPannerNode, make_stereo)
AUDIO_MAKE(StereoPannerNode, createStereoPanner, make_stereo)

WEB_GET(StereoPannerNode, pan) { return AOBJ->params[AUDIO_P_PAN]; }

enum { V_INNER, V_OUTER_ANGLE, V_OUTER_GAIN, V_MAX, V_REF, V_ROLLOFF };

/**
 * Tell the engine how a panner works.
 * @param o (AudioObj*)
 * @return (void)
 */
static void put_place(AudioObj* o) {
    const AudioPlace p = {.hrtf       = o->type & 1,
                          .distance   = (u8)(o->type >> 1),
                          .ref        = o->v[V_REF],
                          .max        = o->v[V_MAX],
                          .rolloff    = o->v[V_ROLLOFF],
                          .inner      = o->v[V_INNER],
                          .outer      = o->v[V_OUTER_ANGLE],
                          .outer_gain = o->v[V_OUTER_GAIN]};
    audio_panner_set(o->n, &p);
}

/**
 * Take a number of a panner.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param i (int) V_
 * @param v (f64)
 * @return (bool) false: threw
 */
static bool set_place(WCall* w, AudioObj* o, int i, f64 v) {
    if (i == V_OUTER_GAIN && !(v >= 0 && v <= 1)) {
        web_fail(w, "InvalidStateError", "The gain (%g) is not from 0 to 1.", v);
        return false;
    }
    if (((i == V_REF || i == V_ROLLOFF) && v < 0) || (i == V_MAX && v <= 0)) {
        web_range_error(w, "The value (%g) is too low.", v);
        return false;
    }
    o->v[i] = v;
    return true;
}

/**
 * PannerNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_panner(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    static const int numbers_of[] = {
        [V_INNER]       = WD_PannerOptions_coneInnerAngle,
        [V_OUTER_ANGLE] = WD_PannerOptions_coneOuterAngle,
        [V_OUTER_GAIN]  = WD_PannerOptions_coneOuterGain,
        [V_MAX]         = WD_PannerOptions_maxDistance,
        [V_REF]         = WD_PannerOptions_refDistance,
        [V_ROLLOFF]     = WD_PannerOptions_rolloffFactor,
    };
    static const int params[] = {
        WD_PannerOptions_positionX,    WD_PannerOptions_positionY,    WD_PannerOptions_positionZ,
        WD_PannerOptions_orientationX, WD_PannerOptions_orientationY, WD_PannerOptions_orientationZ,
    };
    static const f64 plain[] = {[V_INNER] = 360, [V_OUTER_ANGLE] = 360, [V_OUTER_GAIN] = 0,
                                [V_MAX] = 10000, [V_REF] = 1,           [V_ROLLOFF] = 1};
    if (!audio_obj_init(
            w, o, c,
            &(AudioSpec){.kind = AUDIO_PANNER, .inputs = 1, .outputs = 1, .mode = AUDIO_CLAMPED},
            d))
        return false;
    for (size_t i = 0; i < ARRAY_LEN(plain); i++)
        if (!set_place(w, o, (int)i, d ? d[numbers_of[i]].d : plain[i]))
            return false;
    for (size_t i = 0; i < ARRAY_LEN(params); i++)
        audio_param_first(o, (int)i, d, params[i]);
    o->type = d ? d[WD_PannerOptions_panningModel].e | d[WD_PannerOptions_distanceModel].e << 1
                : WE_DistanceModelType_inverse << 1;
    put_place(o);
    return true;
}

AUDIO_CTOR(PannerNode, make_panner)
AUDIO_MAKE(PannerNode, createPanner, make_panner)

#define PANNER_NUMBER(name, i)                                                                     \
    WEB_GET(PannerNode, name) { return js_number(AOBJ->v[i]); }                                    \
    WEB_SET(PannerNode, name) {                                                                    \
        if (!set_place(w, AOBJ, i, w->a[0].d))                                                     \
            return JS_EXCEPTION;                                                                   \
        put_place(AOBJ);                                                                           \
        return JS_UNDEFINED;                                                                       \
    }
#define NODE_PARAM(I, name, i)                                                                     \
    WEB_GET(I, name) { return AOBJ->params[i]; }

// clang-format off
PANNER_NUMBER(coneInnerAngle, V_INNER)
PANNER_NUMBER(coneOuterAngle, V_OUTER_ANGLE)
PANNER_NUMBER(coneOuterGain, V_OUTER_GAIN)
PANNER_NUMBER(maxDistance, V_MAX)
PANNER_NUMBER(refDistance, V_REF)
PANNER_NUMBER(rolloffFactor, V_ROLLOFF)
NODE_PARAM(PannerNode, positionX, AUDIO_P_X)
NODE_PARAM(PannerNode, positionY, AUDIO_P_Y)
NODE_PARAM(PannerNode, positionZ, AUDIO_P_Z)
NODE_PARAM(PannerNode, orientationX, AUDIO_P_OX)
NODE_PARAM(PannerNode, orientationY, AUDIO_P_OY)
NODE_PARAM(PannerNode, orientationZ, AUDIO_P_OZ)
NODE_PARAM(AudioListener, positionX, 0)
NODE_PARAM(AudioListener, positionY, 1)
NODE_PARAM(AudioListener, positionZ, 2)
NODE_PARAM(AudioListener, forwardX, 3)
NODE_PARAM(AudioListener, forwardY, 4)
NODE_PARAM(AudioListener, forwardZ, 5)
NODE_PARAM(AudioListener, upX, 6)
NODE_PARAM(AudioListener, upY, 7)
NODE_PARAM(AudioListener, upZ, 8)
NODE_PARAM(DynamicsCompressorNode, threshold, AUDIO_P_THRESHOLD)
NODE_PARAM(DynamicsCompressorNode, knee, AUDIO_P_KNEE)
NODE_PARAM(DynamicsCompressorNode, ratio, AUDIO_P_RATIO)
NODE_PARAM(DynamicsCompressorNode, attack, AUDIO_P_ATTACK)
NODE_PARAM(DynamicsCompressorNode, release, AUDIO_P_RELEASE)
NODE_PARAM(AudioBufferSourceNode, playbackRate, AUDIO_P_RATE)
NODE_PARAM(AudioBufferSourceNode, detune, AUDIO_P_BDETUNE)
NODE_PARAM(OscillatorNode, frequency, AUDIO_P_FREQUENCY)
NODE_PARAM(OscillatorNode, detune, AUDIO_P_DETUNE)
NODE_PARAM(ConstantSourceNode, offset, AUDIO_P_OFFSET)
// clang-format on

WEB_GET(PannerNode, panningModel) {
    return web_str(w->w, AOBJ->type & 1 ? S("HRTF") : S("equalpower"));
}

WEB_SET(PannerNode, panningModel) {
    AOBJ->type = (AOBJ->type & ~1) | w->a[0].e;
    put_place(AOBJ);
    return JS_UNDEFINED;
}

WEB_GET(PannerNode, distanceModel) {
    static const char* const names[] = {"linear", "inverse", "exponential"};
    return web_str(w->w, str_c(names[AOBJ->type >> 1]));
}

WEB_SET(PannerNode, distanceModel) {
    AOBJ->type = (AOBJ->type & 1) | w->a[0].e << 1;
    put_place(AOBJ);
    return JS_UNDEFINED;
}

/**
 * Set parameters by the old functions that take several numbers.
 * @param w (WCall*)
 * @param from (int) the first parameter
 * @return (JSValue)
 */
static JSValue set_vector(WCall* w, int from) {
    for (int i = 0; i < w->argc && i < 6; i++)
        audio_param_set(audio_param(AOBJ->n, from + i), (f32)w->a[i].d);
    return JS_UNDEFINED;
}

WEB_OP(PannerNode, setPosition) { return set_vector(w, AUDIO_P_X); }

WEB_OP(PannerNode, setOrientation) { return set_vector(w, AUDIO_P_OX); }

WEB_CLASS(AudioListener, .trace = audio_obj_trace, .finalize = audio_obj_free);

WEB_OP(AudioListener, setPosition) { return set_vector(w, 0); }

WEB_OP(AudioListener, setOrientation) { return set_vector(w, 3); }

WEB_GET(BaseAudioContext, listener) {
    AudioCtx* c = CTX;
    if (c->listener)
        return c->listener;
    AudioObj* o  = web_obj_new(w->w, WI_AudioListener, sizeof *o);
    JSValue self = SELF(o);
    o->c         = c;
    o->ctx       = SELF(c);
    o->id        = ++c->ids;
    o->n         = audio_graph_listener(c->g);
    o->g         = audio_graph_ref(c->g);
    for (int i = 0; i < 9; i++)
        o->params[i] = audio_param_js(w->w, o, i, false);
    c->listener = self;
    return self;
}

WEB_CLASS(AudioDestinationNode, .trace = audio_obj_trace, .finalize = audio_obj_free);

/**
 * Return the destination of a new context.
 * @param w (Web*)
 * @param c (AudioCtx*)
 * @return (JSValue)
 */
JSValue audio_dest_new(Web* w, AudioCtx* c) {
    AudioObj* o = web_obj_new(w, WI_AudioDestinationNode, sizeof *o);
    o->c        = c;
    o->ctx      = SELF(c);
    o->id       = ++c->ids;
    o->n        = audio_graph_out(c->g);
    o->g        = audio_graph_ref(c->g);
    o->inputs   = 1;
    o->outputs  = 1;
    o->channels = c->channels;
    o->mode     = AUDIO_EXPLICIT;
    return SELF(o);
}

WEB_GET(AudioDestinationNode, maxChannelCount) {
    return js_int(AOBJ->c->offline ? AOBJ->c->channels : audio_ctx_most(AOBJ->c));
}

/**
 * Give a convolver its response.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param buffer (JSValue) or null
 * @return (bool) false: threw
 */
static bool put_response(WCall* w, AudioObj* o, JSValue buffer) {
    AudioData* d = audio_buffer_take(w->w, buffer);
    const bool ok =
        !d || ((d->channels == 1 || d->channels == 2 || d->channels == 4) && d->rate == o->c->rate);
    if (ok) {
        audio_convolver_set(o->n, d, o->normalize);
        o->thing = d ? buffer : JS_NULL;
    } else
        web_fail(w, "NotSupportedError",
                 "The buffer must have 1, 2 or 4 channels and the sample rate of the context.");
    audio_data_unref(d);
    return ok;
}

/**
 * ConvolverNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_convolver(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(
            w, o, c,
            &(AudioSpec){.kind = AUDIO_CONVOLVER, .inputs = 1, .outputs = 1, .mode = AUDIO_CLAMPED},
            d))
        return false;
    o->thing     = JS_NULL;
    o->normalize = !d || !d[WD_ConvolverOptions_disableNormalization].b;
    return !d || !d[WD_ConvolverOptions_buffer].has ||
           put_response(w, o, d[WD_ConvolverOptions_buffer].v);
}

AUDIO_CTOR(ConvolverNode, make_convolver)
AUDIO_MAKE(ConvolverNode, createConvolver, make_convolver)

WEB_GET(ConvolverNode, buffer) { return AOBJ->thing; }

WEB_SET(ConvolverNode, buffer) {
    return put_response(w, AOBJ, w->a[0].v) ? JS_UNDEFINED : JS_EXCEPTION;
}

WEB_GET(ConvolverNode, normalize) { return js_bool(AOBJ->normalize); }

WEB_SET(ConvolverNode, normalize) {
    AOBJ->normalize = w->a[0].b;
    return JS_UNDEFINED;
}

/**
 * DynamicsCompressorNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_compressor(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(
            w, o, c,
            &(AudioSpec){
                .kind = AUDIO_COMPRESSOR, .inputs = 1, .outputs = 1, .mode = AUDIO_CLAMPED},
            d))
        return false;
    audio_param_first(o, AUDIO_P_THRESHOLD, d, WD_DynamicsCompressorOptions_threshold);
    audio_param_first(o, AUDIO_P_KNEE, d, WD_DynamicsCompressorOptions_knee);
    audio_param_first(o, AUDIO_P_RATIO, d, WD_DynamicsCompressorOptions_ratio);
    audio_param_first(o, AUDIO_P_ATTACK, d, WD_DynamicsCompressorOptions_attack);
    audio_param_first(o, AUDIO_P_RELEASE, d, WD_DynamicsCompressorOptions_release);
    return true;
}

AUDIO_CTOR(DynamicsCompressorNode, make_compressor)
AUDIO_MAKE(DynamicsCompressorNode, createDynamicsCompressor, make_compressor)

WEB_GET(DynamicsCompressorNode, reduction) {
    return js_number(audio_compressor_reduction(AOBJ->n));
}

/**
 * Read how many inputs or outputs are wanted.
 * @param w (WCall*)
 * @param n (u32)
 * @return (int) 0: threw
 */
static int port_count(WCall* w, u32 n) {
    if (n >= 1 && n <= AUDIO_CHANNELS)
        return (int)n;
    web_fail(w, "IndexSizeError", "The number of channels (%u) is not from 1 to %d.", n,
             AUDIO_CHANNELS);
    return 0;
}

/**
 * ChannelSplitterNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*) NULL: the first argument is the number of outputs
 * @return (bool)
 */
static bool make_splitter(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    const int n = port_count(w, d ? d[WD_ChannelSplitterOptions_numberOfOutputs].u : w->a[0].u);
    return n && audio_obj_init(w, o, c,
                               &(AudioSpec){.kind     = AUDIO_SPLITTER,
                                            .inputs   = 1,
                                            .outputs  = n,
                                            .channels = n,
                                            .mode     = AUDIO_EXPLICIT,
                                            .discrete = true},
                               d);
}

AUDIO_CTOR(ChannelSplitterNode, make_splitter)
AUDIO_MAKE(ChannelSplitterNode, createChannelSplitter, make_splitter)

/**
 * ChannelMergerNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*) NULL: the first argument is the number of inputs
 * @return (bool)
 */
static bool make_merger(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    const int n = port_count(w, d ? d[WD_ChannelMergerOptions_numberOfInputs].u : w->a[0].u);
    return n && audio_obj_init(w, o, c,
                               &(AudioSpec){.kind     = AUDIO_MERGER,
                                            .inputs   = n,
                                            .outputs  = 1,
                                            .channels = 1,
                                            .mode     = AUDIO_EXPLICIT},
                               d);
}

AUDIO_CTOR(ChannelMergerNode, make_merger)
AUDIO_MAKE(ChannelMergerNode, createChannelMerger, make_merger)

enum { V_DB_MAX, V_DB_MIN, V_SMOOTH };

/**
 * Take the properties of an analyser, all or none.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param size (u32)
 * @param min (f64)
 * @param max (f64)
 * @param smooth (f64)
 * @return (bool) false: threw
 */
static bool set_look(WCall* w, AudioObj* o, u32 size, f64 min, f64 max, f64 smooth) {
    if (size < 32 || size > 32768 || size & (size - 1) || !(min < max) ||
        !(smooth >= 0 && smooth <= 1)) {
        web_fail(w, "IndexSizeError",
                 "fftSize must be a power of 2 from 32 to 32768, minDecibels below maxDecibels, "
                 "smoothingTimeConstant from 0 to 1.");
        return false;
    }
    o->type        = (int)size;
    o->v[V_DB_MIN] = min;
    o->v[V_DB_MAX] = max;
    o->v[V_SMOOTH] = smooth;
    return true;
}

/**
 * AnalyserNode.
 * @param w (WCall*)
 * @param o (AudioObj*)
 * @param c (AudioCtx*)
 * @param d (const WVal*)
 * @return (bool)
 */
static bool make_analyser(WCall* w, AudioObj* o, AudioCtx* c, const WVal* d) {
    if (!audio_obj_init(w, o, c, &(AudioSpec){.kind = AUDIO_ANALYSER, .inputs = 1, .outputs = 1},
                        d))
        return false;
    return d ? set_look(w, o, d[WD_AnalyserOptions_fftSize].u, d[WD_AnalyserOptions_minDecibels].d,
                        d[WD_AnalyserOptions_maxDecibels].d,
                        d[WD_AnalyserOptions_smoothingTimeConstant].d)
             : set_look(w, o, 2048, -100, -30, 0.8);
}

AUDIO_CTOR(AnalyserNode, make_analyser)
AUDIO_MAKE(AnalyserNode, createAnalyser, make_analyser)

WEB_GET(AnalyserNode, fftSize) { return js_int(AOBJ->type); }

WEB_SET(AnalyserNode, fftSize) {
    const f64* v = AOBJ->v;
    return set_look(w, AOBJ, w->a[0].u, v[V_DB_MIN], v[V_DB_MAX], v[V_SMOOTH]) ? JS_UNDEFINED
                                                                               : JS_EXCEPTION;
}

WEB_GET(AnalyserNode, frequencyBinCount) { return js_int(AOBJ->type / 2); }

#define LOOK(name, i, min, max, smooth)                                                            \
    WEB_GET(AnalyserNode, name) { return js_number(AOBJ->v[i]); }                                  \
    WEB_SET(AnalyserNode, name) {                                                                  \
        const f64 v = w->a[0].d, *had = AOBJ->v;                                                   \
        UNUSED(had);                                                                               \
        return set_look(w, AOBJ, (u32)AOBJ->type, min, max, smooth) ? JS_UNDEFINED : JS_EXCEPTION; \
    }
// clang-format off
LOOK(minDecibels, V_DB_MIN, v, had[V_DB_MAX], had[V_SMOOTH])
LOOK(maxDecibels, V_DB_MAX, had[V_DB_MIN], v, had[V_SMOOTH])
LOOK(smoothingTimeConstant, V_SMOOTH, had[V_DB_MIN], had[V_DB_MAX], v)
// clang-format on

/**
 * Fill an array with samples or strengths of an analyser.
 * @param w (WCall*)
 * @param spectrum (bool)
 * @param bytes (bool)
 * @return (JSValue)
 */
static JSValue analyse(WCall* w, bool spectrum, bool bytes) {
    AudioObj* o   = AOBJ;
    const int all = spectrum ? o->type / 2 : o->type;
    f32* v        = xcalloc((size_t)o->type, sizeof *v);
    const f64 min = o->v[V_DB_MIN], max = o->v[V_DB_MAX];
    if (spectrum)
        audio_analyser_spectrum(o->n, &(AudioLook){o->type, min, max, o->v[V_SMOOTH]}, v);
    else
        audio_analyser_times(o->n, v, o->type);
    u8* p    = NULL;
    size_t n = 0;
    JSArrayType type;
    if (!js_buffer_bytes(w->a[0].v, &p, &n, &type, NULL))
        n = 0;
    n /= bytes ? 1 : sizeof *v;
    for (size_t i = 0; i < MIN(n, (size_t)all); i++) {
        const f64 x = spectrum ? 255 / (max - min) * (v[i] - min) : 128 * (1 + (f64)v[i]);
        if (bytes)
            p[i] = (u8)CLAMP(x, 0, 255);
        else
            memcpy(p + i * sizeof *v, &v[i], sizeof *v);
    }
    free(v);
    return JS_UNDEFINED;
}

WEB_OP(AnalyserNode, getFloatFrequencyData) { return analyse(w, true, false); }

WEB_OP(AnalyserNode, getByteFrequencyData) { return analyse(w, true, true); }

WEB_OP(AnalyserNode, getFloatTimeDomainData) { return analyse(w, false, false); }

WEB_OP(AnalyserNode, getByteTimeDomainData) { return analyse(w, false, true); }
