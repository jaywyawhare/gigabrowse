#include "webaudio.h"
#include <pthread.h>

/**
 * Add a reference.
 * @param l (AudioLink*)
 * @return (AudioLink*)
 */
AudioLink* audio_link_ref(AudioLink* l) {
    atomic_fetch_add(&l->refs, 1);
    return l;
}

/**
 * Drop a reference; the last one lets go of the graph.
 * @param p (void*) AudioLink
 * @return (void)
 */
void audio_link_unref(void* p) {
    AudioLink* l = p;
    if (atomic_fetch_sub(&l->refs, 1) != 1)
        return;
    web_inbox_unref(l->in);
    audio_graph_unref(l->g);
    free(l);
}

typedef struct Call {
    AudioLink* l;
    AudioCall fn;
    u64 id;
    void* data;
    void (*drop)(void* data);
} Call;

/**
 * Free a call that was made or that nobody takes.
 * @param p (void*) Call
 * @return (void)
 */
static void call_free(void* p) {
    Call* k = p;
    if (k->data && k->drop)
        k->drop(k->data);
    audio_link_unref(k->l);
    free(k);
}

/**
 * Message to the page: make a call.
 * @param w (Web*)
 * @param p (void*) Call
 * @return (void)
 */
static void call_run(Web* w, void* p) {
    Call* k     = p;
    AudioCtx* c = k->l->c;
    if (c && !w->dead && js_is_live(w->rt->rt, SELF(c))) {
        JSValue hold = SELF(c);
        web_enter(w);
        k->fn(c, k->id, k->data);
        web_leave(w);
        HOLD(hold);
    }
    call_free(k);
}

/**
 * Call a function on the thread of the page, if the context is still there. Any thread.
 * @param l (AudioLink*)
 * @param fn (AudioCall)
 * @param id (u64)
 * @param data (void*)
 * @param drop (void (*)(void* data)) frees data afterwards, called or not; may be NULL
 * @return (void)
 */
void audio_tell(AudioLink* l, AudioCall fn, u64 id, void* data, void (*drop)(void* data)) {
    Call* k = xmalloc(sizeof *k);
    *k      = (Call){audio_link_ref(l), fn, id, data, drop};
    web_inbox_post(l->in, 0, call_run, call_free, k);
}

/**
 * Keep a context, or let it go when it has nothing more to tell.
 * @param c (AudioCtx*)
 * @return (void)
 */
void audio_ctx_keep(AudioCtx* c) {
    const bool on =
        c->decodes.n || c->closes.n || c->loading ||
        (c->state != CTX_CLOSED && (c->busy.n || c->resumes.n || c->suspends.n || c->closes.n ||
                                    c->waits.n || (c->offline && c->started)));
    if (on != c->kept)
        (on ? web_keep : web_unkeep)(c->t.o.w, c);
    c->kept = on;
}

/**
 * Return a node that waits for news.
 * @param c (AudioCtx*)
 * @param id (u64)
 * @return (AudioObj*) or NULL
 */
AudioObj* audio_ctx_find(AudioCtx* c, u64 id) {
    for (size_t i = 0; i < c->busy.n; i++)
        if (c->busy.p[i]->id == id)
            return c->busy.p[i];
    return NULL;
}

/**
 * Keep a node, and with it its context, as long as there may be news of it.
 * @param o (AudioObj*)
 * @param on (bool)
 * @return (void)
 */
void audio_obj_busy(AudioObj* o, bool on) {
    AudioCtx* c = o->c;
    if (o->busy == on)
        return;
    o->busy = on;
    if (on)
        vec_push(&c->busy, o);
    for (size_t i = 0; !on && i < c->busy.n; i++)
        if (c->busy.p[i] == o) {
            c->busy.p[i] = vec_last(&c->busy);
            c->busy.n--;
        }
    audio_ctx_keep(c);
}

/**
 * The task that fires statechange.
 * @param w (Web*)
 * @param ctx (JSValue)
 * @param type (void*)
 * @return (void)
 */
void audio_ctx_fire(Web* w, JSValue ctx, void* type) {
    web_fire(w, ctx, str_c(type), (EventInit){0});
}

/**
 * Note a state and have the page told of it.
 * @param c (AudioCtx*)
 * @param state (u8)
 * @return (void)
 */
static void enter_state(AudioCtx* c, u8 state) {
    if (c->state == state)
        return;
    c->state = state;
    web_post_task(c->t.o.w, audio_ctx_fire, SELF(c), "statechange", 0);
    if (c->t.o.w->page && !c->offline)
        page_media_changed(c->t.o.w->page);
}

/**
 * Resolve all promises of a list.
 * @param c (AudioCtx*)
 * @param list (JSValue*)
 * @param n (size_t*) 0 afterwards
 * @return (void)
 */
static void settle(AudioCtx* c, JSValue* list, size_t* n) {
    const size_t count = *n;
    JSContext* cx      = c->t.o.w->cx;
    JSValue all        = js_array(cx, list, (u32)count);
    *n                 = 0;
    for (u32 i = 0; i < count; i++)
        js_resolve(cx, js_get_index(cx, all, i), JS_UNDEFINED);
}

/**
 * The output does what it was told last.
 * @param c (AudioCtx*)
 * @param on (u64)
 * @param data (void*)
 * @return (void)
 */
static void now_runs(AudioCtx* c, u64 on, void* data) {
    UNUSED(data);
    if (c->state == CTX_CLOSED)
        return;
    settle(c, c->resumes.p, &c->resumes.n);
    if (!on)
        settle(c, c->suspends.p, &c->suspends.n);
    enter_state(c, on ? CTX_RUNNING : CTX_SUSPENDED);
    audio_ctx_keep(c);
}

/**
 * The output is closed.
 * @param c (AudioCtx*)
 * @param id (u64)
 * @param data (void*)
 * @return (void)
 */
static void now_closed(AudioCtx* c, u64 id, void* data) {
    UNUSED(id);
    UNUSED(data);
    settle(c, c->closes.p, &c->closes.n);
    enter_state(c, CTX_CLOSED);
    while (c->busy.n)
        audio_obj_busy(vec_last(&c->busy), false);
    audio_ctx_keep(c);
}

/**
 * MediaMixer.state.
 * @param ud (void*) AudioLink
 * @param on (bool)
 * @return (void)
 */
static void out_state(void* ud, bool on) { audio_tell(ud, now_runs, on, NULL, NULL); }

/**
 * MediaMixer.over: the last call of an output.
 * @param ud (void*) AudioLink
 * @return (void)
 */
static void out_over(void* ud) {
    audio_tell(ud, now_closed, 0, NULL, NULL);
    audio_link_unref(ud);
}

/**
 * MediaMixer.idle.
 * @param ud (void*) AudioLink
 * @return (bool)
 */
static bool out_idle(void* ud) { return audio_graph_idle(((AudioLink*)ud)->g); }

/**
 * The context began to be heard, or has been silent for a while.
 * @param c (AudioCtx*)
 * @param on (u64)
 * @param data (void*)
 * @return (void)
 */
static void now_loud(AudioCtx* c, u64 on, void* data) {
    UNUSED(data);
    c->loud = on;
    if (c->t.o.w->page)
        page_media_changed(c->t.o.w->page);
}

/**
 * Listen whether there is something to be heard, for the page's sake: from another thread.
 * @param l (AudioLink*)
 * @param v (const f32*) one channel after the other
 * @return (void)
 */
static void listen(AudioLink* l, const f32* v) {
    f32 most = 0;
    for (int i = 0; i < AUDIO_SINK_MOST * AUDIO_BLOCK; i++)
        most = MAX(most, fabsf(v[i]));
    l->quiet        = most > 1e-4f ? 0 : l->quiet + AUDIO_BLOCK;
    const bool loud = l->quiet < (u64)(3 * audio_graph_rate(l->g)) && (l->loud || !l->quiet);
    if (loud != l->loud)
        audio_tell(l, now_loud, loud, NULL, NULL);
    l->loud = loud;
}

/**
 * MediaMixer.render: blocks, cut to what the output asks for.
 * @param ud (void*) AudioLink
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void out_render(void* ud, f32* out, int n) {
    AudioLink* l = ud;
    f32* planar[AUDIO_SINK_MOST];
    for (int c = 0; c < AUDIO_SINK_MOST; c++)
        planar[c] = l->rest[c];
    atomic_store(&l->heard, now_ms());
    for (int i = 0; i < n;) {
        if (!l->left) {
            memset(l->rest, 0, sizeof l->rest);
            audio_graph_render(l->g, planar);
            listen(l, l->rest[0]);
            l->left = AUDIO_BLOCK;
        }
        const int part = MIN(n - i, l->left), from = AUDIO_BLOCK - l->left;
        for (int k = 0; k < l->channels * part; k++) {
            const f32 v              = l->rest[k % l->channels][from + k / l->channels];
            out[l->channels * i + k] = v == v ? CLAMP(v, -1, 1) : 0;
        }
        l->left -= part;
        i += part;
    }
}

/**
 * MediaMixer.opens.
 * @param ud (void*) AudioLink
 * @param channels (int)
 * @return (void)
 */
static void out_opens(void* ud, int channels) { ((AudioLink*)ud)->channels = channels; }

/**
 * Return how many channels the output of a context is to have.
 * @param c (const AudioCtx*)
 * @return (int)
 */
static int heard_channels(const AudioCtx* c) {
    return MAX(2, ((const AudioObj*)js_opaque_any(c->dest, NULL))->channels);
}

/**
 * Bring the output of a context to its device and channels.
 * @param c (AudioCtx*)
 * @return (void)
 */
void audio_ctx_move(AudioCtx* c) {
    const int n = heard_channels(c);
    audio_graph_set_channels(c->g, n);
    if (c->out)
        media_out_move(c->out, c->sink, n, c->nowhere);
}

/**
 * Tell whether a context of a window runs that may still have something to tell.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_audio_runs(const Web* w) {
    for (const AudioCtx* c = w->audio; c; c = c->next)
        if (c->sent && c->kept && !c->closing)
            return true;
    return false;
}

/**
 * Tell whether a context of a window has an output that runs: an echo needs no source to go on.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_audio_open(const Web* w) {
    for (const AudioCtx* c = w->audio; c; c = c->next)
        if (c->sent && !c->closing)
            return true;
    return false;
}

/**
 * Let a context run if the page wants that and may.
 * @param c (AudioCtx*)
 * @return (void)
 */
void audio_ctx_nudge(AudioCtx* c) {
    if (c->offline || c->closing || c->held || !c->wish || c->sent || !web_may_sound(c->t.o.w))
        return;
    if (!c->out) {
        c->link->channels  = heard_channels(c);
        const MediaMixer m = {audio_link_ref(c->link),
                              (int)c->rate,
                              c->link->channels,
                              out_render,
                              out_idle,
                              out_state,
                              out_over,
                              out_opens};
        c->out             = media_out_new(&m, c->wish_ms);
        if (!c->out) {
            audio_link_unref(c->link);
            return;
        }
        if (*c->sink || c->nowhere)
            media_out_move(c->out, c->sink, c->link->channels, c->nowhere);
    }
    c->sent = true;
    media_out_run(c->out, true);
}

static void graph_news(void* ud, AudioNews what, void* node);

/**
 * Give a new context its graph.
 * @param w (Web*)
 * @param c (AudioCtx*)
 * @param rate (f32)
 * @param channels (int)
 * @return (void)
 */
static void ctx_init(Web* w, AudioCtx* c, f32 rate, int channels) {
    AudioLink* l = xcalloc(1, sizeof *l);
    l->refs      = 1;
    l->in        = web_inbox_ref(web_inbox(w));
    l->c         = c;
    l->g         = audio_graph_new(rate, channels, (AudioOwner){l, graph_news});
    c->link      = l;
    c->g         = l->g;
    c->rate      = rate;
    c->channels  = channels;
    c->next      = w->audio;
    c->spot      = &w->audio;
    if (c->next)
        c->next->spot = &c->next;
    w->audio = c;
    c->dest  = audio_dest_new(w, c);
}

/**
 * End a context: nothing of it runs any more, and nobody is told.
 * @param w (Web*)
 * @param c (AudioCtx*)
 * @return (void)
 */
static void ctx_end(Web* w, AudioCtx* c) {
    if (!c->spot)
        return;
    *c->spot = c->next;
    if (c->next)
        c->next->spot = c->spot;
    c->spot = NULL;
    audio_graph_quiet(c->g);
    c->link->c = NULL;
    audio_world_free(w, c);
    if (c->out)
        media_out_free(c->out);
    c->out     = NULL;
    c->state   = CTX_CLOSED;
    c->closing = true;
}

/**
 * End all contexts of a window that goes away.
 * @param w (Web*)
 * @return (void)
 */
void web_audio_shutdown(Web* w) {
    while (w->audio)
        ctx_end(w, w->audio);
}

/**
 * Finalizer of contexts.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void ctx_free(JSRuntime* rt, void* p) {
    AudioCtx* c = p;
    UNUSED(rt);
    if (!c->link)
        return;
    ctx_end(c->t.o.w, c);
    audio_link_unref(c->link);
    audio_data_unref(c->result);
    vec_free(&c->busy);
    vec_free(&c->decodes);
    vec_free(&c->resumes);
    vec_free(&c->suspends);
    vec_free(&c->closes);
    vec_free(&c->waits);
}

/**
 * Tracer of contexts.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void ctx_trace(JSTracer* t, void* p) {
    AudioCtx* c = p;
    js_trace(t, c->dest);
    js_trace(t, c->listener);
    js_trace(t, c->sink_info);
    js_trace(t, c->worklet);
    js_trace(t, c->promise);
    for (size_t i = 0; i < c->busy.n; i++)
        js_trace(t, SELF(c->busy.p[i]));
    for (size_t i = 0; i < c->resumes.n; i++)
        js_trace(t, c->resumes.p[i]);
    for (size_t i = 0; i < c->suspends.n; i++)
        js_trace(t, c->suspends.p[i]);
    for (size_t i = 0; i < c->closes.n; i++)
        js_trace(t, c->closes.p[i]);
    for (size_t i = 0; i < c->waits.n; i++)
        js_trace(t, c->waits.p[i].promise);
    for (size_t i = 0; i < c->decodes.n; i++) {
        js_trace(t, c->decodes.p[i].promise);
        js_trace(t, c->decodes.p[i].ok);
        js_trace(t, c->decodes.p[i].bad);
    }
    audio_world_trace(t, c);
}

WEB_CLASS(BaseAudioContext, .trace = ctx_trace, .finalize = ctx_free);
WEB_CLASS(AudioContext, .trace = ctx_trace, .finalize = ctx_free);
WEB_CLASS(OfflineAudioContext, .trace = ctx_trace, .finalize = ctx_free);

/**
 * Tell whether something of a window's contexts is heard now.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_audio_loud(const Web* w) {
    for (const AudioCtx* c = w->audio; c; c = c->next)
        if (c->loud && c->state == CTX_RUNNING)
            return true;
    return false;
}

/**
 * Say what is to be heard of a window's contexts.
 * @param w (const Web*)
 * @param out (AvInfo*)
 * @return (bool) false: nothing is, and the user has not paused anything
 */
bool web_audio_info(const Web* w, AvInfo* out) {
    bool held = false;
    for (const AudioCtx* c = w->audio; c; c = c->next)
        held |= c->held && c->wish && !c->closing;
    const bool loud = web_audio_loud(w);
    if (!held && !loud)
        return false;
    *out = (AvInfo){.audio    = true,
                    .paused   = !loud,
                    .started  = true,
                    .audible  = loud,
                    .live     = true,
                    .duration = INFINITY,
                    .volume   = 1,
                    .rate     = 1};
    av_session_info(w, out);
    return true;
}

/**
 * Pause all contexts that run, or let those go on that the user has paused.
 * @param w (Web*)
 * @param on (bool)
 * @return (void)
 */
void web_audio_hold(Web* w, bool on) {
    for (AudioCtx* c = w->audio; c; c = c->next) {
        if (c->offline || c->closing || c->held == on || (on && !c->sent))
            continue;
        c->held = on;
        if (on) {
            c->sent = false;
            media_out_run(c->out, false);
        } else
            audio_ctx_nudge(c);
    }
    if (w->page)
        page_media_changed(w->page);
}

/**
 * Tell whether the document of a context is still there.
 * @param w (WCall*)
 * @param c (const AudioCtx*)
 * @return (bool) false: threw
 */
bool audio_ctx_alive(WCall* w, const AudioCtx* c) {
    if (c->spot && web_active(c->t.o.w))
        return true;
    web_fail(w, "InvalidStateError", "The document of the context is not active any more.");
    return false;
}

WEB_GET(BaseAudioContext, destination) { return CTX->dest; }

WEB_GET(BaseAudioContext, sampleRate) { return js_number(CTX->rate); }

WEB_GET(BaseAudioContext, currentTime) {
    return js_number((f64)audio_graph_frame(CTX->g) / CTX->rate);
}

WEB_GET(BaseAudioContext, renderQuantumSize) { return js_int(AUDIO_BLOCK); }

WEB_GET(BaseAudioContext, state) {
    static const char* const names[] = {"suspended", "running", "closed"};
    return web_str(w->w, str_c(names[web_active(CTX->t.o.w) ? CTX->state : CTX_CLOSED]));
}

/**
 * Return a promise rejected with a DOMException.
 * @param w (WCall*)
 * @param name (Str)
 * @param msg (Str)
 * @return (JSValue)
 */
static JSValue refuse(WCall* w, Str name, Str msg) {
    return web_rejected(w->w, web_dom_exception(w->w, name, msg));
}

/**
 * Tell whether a new context would belong to a document that is to be seen.
 * @param w (WCall*)
 * @return (bool) false: threw
 */
static bool in_page(WCall* w) {
    const Web* own = w->w->home ? w->w->home : w->w;
    if (web_active(w->w) && page_web(w->w->page) == own)
        return true;
    web_fail(w, "InvalidStateError", "The document is not active.");
    return false;
}

WEB_CTOR(AudioContext) {
    const WVal* opt  = w->a[0].dict;
    const WVal *rate = &opt[WD_AudioContextOptions_sampleRate],
               *hint = &opt[WD_AudioContextOptions_latencyHint];
    const f64 hz     = rate->has ? rate->d : AUDIO_RATE;
    if (!in_page(w))
        return JS_EXCEPTION;
    if (!audio_rate_ok(hz))
        return web_fail(w, "NotSupportedError", "The sample rate %g is outside the range [%g, %g].",
                        hz, AUDIO_RATE_MIN, AUDIO_RATE_MAX);
    AudioCtx* c = web_obj_new_ctor(w, sizeof *c);
    if (!c)
        return JS_EXCEPTION;
    JSValue self = SELF(c);
    ctx_init(w->w, c, (f32)hz, 2);
    c->wish = true;
    if (opt[WD_AudioContextOptions_sinkId].has &&
        !audio_ctx_sink(w, c, &opt[WD_AudioContextOptions_sinkId]))
        return JS_EXCEPTION;
    c->wish_ms = hint->kind == WT_DOUBLE ? CLAMP(hint->d * 1000 / 3, 5, 40)
                 : hint->e == WE_AudioContextLatencyCategory_playback ? 40
                 : hint->e == WE_AudioContextLatencyCategory_balanced ? 20
                                                                      : 8;
    audio_ctx_nudge(c);
    HOLD(self);
    return self;
}

WEB_GET(AudioContext, baseLatency) { return js_number(AUDIO_BASE_LATENCY); }

WEB_GET(AudioContext, outputLatency) {
    return js_number(CTX->state == CTX_RUNNING ? AUDIO_OUTPUT_LATENCY : 0);
}

WEB_OP(AudioContext, getOutputTimestamp) {
    const AudioCtx* c = CTX;
    const f64 heard   = atomic_load(&c->link->heard);
    const f64 at      = (f64)audio_graph_frame(c->g) / c->rate - AUDIO_OUTPUT_LATENCY;
    const bool on     = heard > 0 && at > 0;
    JSValue o         = js_object(w->cx);
    js_set(w->cx, o, S("contextTime"), js_number(on ? at : 0));
    js_set(w->cx, o, S("performanceTime"), js_number(on ? web_perf_now(w->w) : 0));
    return o;
}

WEB_OP(AudioContext, resume) {
    AudioCtx* c = CTX;
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->closing)
        return refuse(w, S("InvalidStateError"), S("The context is closed."));
    c->wish = true;
    if (c->state == CTX_RUNNING && c->sent)
        return web_resolved(w->w, JS_UNDEFINED);
    JSValue p = js_promise_new(w->cx);
    vec_push(&c->resumes, p);
    audio_ctx_nudge(c);
    audio_ctx_keep(c);
    return p;
}

WEB_OP(AudioContext, suspend) {
    AudioCtx* c = CTX;
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->closing)
        return refuse(w, S("InvalidStateError"), S("The context is closed."));
    c->wish = false;
    if (!c->sent && (c->state == CTX_SUSPENDED || c->held))
        return web_resolved(w->w, JS_UNDEFINED);
    JSValue p = js_promise_new(w->cx);
    vec_push(&c->suspends, p);
    c->sent = false;
    media_out_run(c->out, false);
    audio_ctx_keep(c);
    return p;
}

WEB_OP(AudioContext, close) {
    AudioCtx* c = CTX;
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->closing)
        return refuse(w, S("InvalidStateError"), S("The context is closed already."));
    JSValue p  = js_promise_new(w->cx);
    c->closing = true;
    vec_push(&c->closes, p);
    if (c->out) {
        media_out_free(c->out);
        c->out = NULL;
    } else
        audio_tell(c->link, now_closed, 0, NULL, NULL);
    audio_ctx_keep(c);
    return p;
}

/**
 * Make one.
 * @param w (WCall*)
 * @param channels (f64)
 * @param length (f64)
 * @param rate (f64)
 * @return (JSValue)
 */
static JSValue offline_new(WCall* w, f64 channels, f64 length, f64 rate) {
    if (!in_page(w))
        return JS_EXCEPTION;
    if (channels < 1 || channels > AUDIO_CHANNELS)
        return web_fail(w, "NotSupportedError", "The number of channels (%g) is not from 1 to %d.",
                        channels, AUDIO_CHANNELS);
    if (length != INFINITY &&
        (length < 1 || length * channels * sizeof(f32) > (f64)AUDIO_BYTES_MAX))
        return web_fail(w, "NotSupportedError", "%g frames cannot be rendered.", length);
    if (!audio_rate_ok(rate))
        return web_fail(w, "NotSupportedError", "The sample rate %g is outside the range [%g, %g].",
                        rate, AUDIO_RATE_MIN, AUDIO_RATE_MAX);
    AudioCtx* c = web_obj_new_ctor(w, sizeof *c);
    if (!c)
        return JS_EXCEPTION;
    JSValue self = SELF(c);
    c->offline   = true;
    c->length    = length == INFINITY ? 0 : (size_t)length;
    ctx_init(w->w, c, (f32)rate, (int)channels);
    HOLD(self);
    return self;
}

WEB_CTOR(OfflineAudioContext) {
    if (w->overload == 1)
        return offline_new(w, w->a[0].u, w->a[1].u, w->a[2].d);
    const WVal* d = w->a[0].dict;
    const WVal* n = &d[WD_OfflineAudioContextOptions_length];
    return offline_new(w, d[WD_OfflineAudioContextOptions_numberOfChannels].u,
                       n->has && n->kind != WT_UNDEF ? n->u : INFINITY,
                       d[WD_OfflineAudioContextOptions_sampleRate].d);
}

WEB_GET(OfflineAudioContext, length) { return CTX->length ? js_number((f64)CTX->length) : JS_NULL; }

/**
 * Close a context that renders no more.
 * @param c (AudioCtx*)
 * @return (void)
 */
static void offline_close(AudioCtx* c) {
    enter_state(c, CTX_CLOSED);
    c->closing = true;
    while (c->busy.n)
        audio_obj_busy(vec_last(&c->busy), false);
}

/**
 * What startRendering() asked for is there: the promise first, then the event if it was the last.
 * @param c (AudioCtx*)
 * @param id (u64)
 * @param data (void*)
 * @return (void)
 */
static void offline_done(AudioCtx* c, u64 id, void* data) {
    Web* w = c->t.o.w;
    if (!c->result)
        return;
    JSValue buffer = audio_buffer_js(w, audio_data_ref(c->result)), self = SELF(c);
    UNUSED(id);
    UNUSED(data);
    web_background(w, -1);
    c->rendered += c->result->n;
    audio_data_unref(c->result);
    c->result       = NULL;
    c->started      = false;
    const bool last = c->length && c->rendered >= c->length;
    if (last)
        offline_close(c);
    else
        enter_state(c, CTX_SUSPENDED);
    audio_ctx_keep(c);
    js_resolve(w->cx, c->promise, buffer);
    if (last) {
        WebEvent* e =
            web_event_new(w, WI_OfflineAudioCompletionEvent, S("complete"), (EventInit){0});
        web_event_set(e, "renderedBuffer", buffer);
        web_dispatch(w, self, e);
    }
    HOLD(self);
}

/**
 * Rendering has stopped where suspend() said.
 * @param c (AudioCtx*)
 * @param id (u64)
 * @param data (void*)
 * @return (void)
 */
static void offline_halted(AudioCtx* c, u64 id, void* data) {
    const u64 frame = audio_graph_frame(c->g);
    UNUSED(id);
    UNUSED(data);
    enter_state(c, CTX_SUSPENDED);
    for (size_t i = c->waits.n; i-- > 0;)
        if (c->waits.p[i].frame <= frame) {
            JSValue p = c->waits.p[i].promise;
            vec_remove(&c->waits, i);
            js_resolve(c->t.o.w->cx, p, JS_UNDEFINED);
        }
}

/**
 * A source has come to its end.
 * @param c (AudioCtx*)
 * @param id (u64)
 * @param data (void*)
 * @return (void)
 */
static void node_ended(AudioCtx* c, u64 id, void* data) {
    AudioObj* o = audio_ctx_find(c, id);
    UNUSED(data);
    if (!o)
        return;
    JSValue self = SELF(o);
    audio_obj_busy(o, false);
    web_fire(c->t.o.w, self, S("ended"), (EventInit){0});
    HOLD(self);
}

/**
 * AudioGraph's news, from its thread.
 * @param ud (void*) AudioLink
 * @param what (AudioNews)
 * @param node (void*) its number
 * @return (void)
 */
static void graph_news(void* ud, AudioNews what, void* node) {
    static const AudioCall calls[] = {[AUDIO_ENDED]     = node_ended,
                                      [AUDIO_SUSPENDED] = offline_halted,
                                      [AUDIO_DONE]      = offline_done};
    if (what != AUDIO_ENDED || node)
        audio_tell(ud, calls[what], (u64)(uintptr_t)node, NULL, NULL);
}

typedef struct Render {
    AudioLink* l;
    AudioData* d;
} Render;

/**
 * The thread that renders without speakers.
 * @param p (void*) Render
 * @return (void*)
 */
static void* render(void* p) {
    Render* r = p;
    audio_graph_run(r->l->g, r->d);
    audio_data_unref(r->d);
    audio_link_unref(r->l);
    free(r);
    return NULL;
}

WEB_OP(OfflineAudioContext, startRendering) {
    AudioCtx* c = CTX;
    pthread_t th;
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->started || c->state == CTX_CLOSED)
        return refuse(w, S("InvalidStateError"), S("It is being rendered, or was already."));
    const bool whole  = !w->argc || !w->a[0].has || w->a[0].kind == WT_UNDEF;
    const size_t left = c->length ? c->length - c->rendered : SIZE_MAX;
    const size_t part = ((size_t)(whole ? 0 : w->a[0].u) + AUDIO_BLOCK - 1) / AUDIO_BLOCK;
    const size_t want = whole && c->length ? left : MIN(MAX(part, 1) * AUDIO_BLOCK, left);
    if (want > AUDIO_BYTES_MAX / sizeof(f32) / (size_t)c->channels)
        return refuse(w, S("NotSupportedError"), S("That is too much at once."));
    c->result  = audio_data_new(c->channels, want, c->rate);
    c->promise = js_promise_new(w->cx);
    Render* r  = xmalloc(sizeof *r);
    *r         = (Render){audio_link_ref(c->link), audio_data_ref(c->result)};
    if (pthread_create(&th, NULL, render, r)) {
        audio_link_unref(r->l);
        audio_data_unref(r->d);
        free(r);
        return refuse(w, S("OperationError"), S("There is no thread for it."));
    }
    pthread_detach(th);
    c->started = true;
    web_background(w->w, 1);
    enter_state(c, CTX_RUNNING);
    audio_ctx_keep(c);
    return c->promise;
}

WEB_OP(OfflineAudioContext, suspend) {
    AudioCtx* c     = CTX;
    const f64 t     = w->a[0].d;
    const u64 now   = audio_graph_frame(c->g);
    const f64 block = ceil(t * c->rate / AUDIO_BLOCK - 1e-9);
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->state == CTX_CLOSED || !(t >= 0) ||
        (c->length && block * AUDIO_BLOCK >= (f64)c->length) ||
        (c->started && block * AUDIO_BLOCK <= (f64)now &&
         (c->state == CTX_RUNNING || block * AUDIO_BLOCK < (f64)now)))
        return refuse(w, S("InvalidStateError"),
                      S("The time to suspend at is over, or not a part of the rendering."));
    const u64 frame = (u64)block * AUDIO_BLOCK;
    for (size_t i = 0; i < c->waits.n; i++)
        if (c->waits.p[i].frame == frame)
            return refuse(w, S("InvalidStateError"),
                          S("There is one suspend at this time already."));
    JSValue p = js_promise_new(w->cx);
    vec_push(&c->waits, (AudioWait){frame, p});
    audio_graph_halt(c->g, frame);
    audio_ctx_keep(c);
    return p;
}

WEB_OP(OfflineAudioContext, resume) {
    AudioCtx* c = CTX;
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->state == CTX_CLOSED || !c->started)
        return refuse(w, S("InvalidStateError"), S("It is not being rendered."));
    if (c->state == CTX_SUSPENDED) {
        enter_state(c, CTX_RUNNING);
        audio_graph_go(c->g);
    }
    return web_resolved(w->w, JS_UNDEFINED);
}

WEB_OP(OfflineAudioContext, close) {
    AudioCtx* c = CTX;
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->state == CTX_CLOSED)
        return refuse(w, S("InvalidStateError"), S("It is closed already."));
    JSValue self = SELF(c);
    if (c->started) {
        audio_graph_quiet(c->g);
        web_background(w->w, -1);
        c->started = false;
        audio_data_unref(c->result);
        c->result = NULL;
        js_reject(w->cx, c->promise,
                  web_dom_exception(w->w, S("AbortError"), S("The context was closed.")));
    }
    while (c->waits.n)
        js_reject(w->cx, vec_pop(&c->waits).promise,
                  web_dom_exception(w->w, S("InvalidStateError"), S("The context was closed.")));
    offline_close(c);
    audio_ctx_keep(c);
    HOLD(self);
    return web_resolved(w->w, JS_UNDEFINED);
}

WEB_CTOR(OfflineAudioCompletionEvent) { return web_event_constructor(w); }

WEB_CTOR(AudioProcessingEvent) { return web_event_constructor(w); }
