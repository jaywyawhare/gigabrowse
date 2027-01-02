#include "tracks.h"
#include "webaudio.h"
#include "engine.h"
#include <stdio.h>
#include <string.h>

enum { SINK_DEVICES = 32 };

typedef struct SinkInfo {
    WebObj o;
} SinkInfo;

WEB_CLASS(AudioSinkInfo, .trace = NULL);

WEB_GET(AudioSinkInfo, type) { return web_str(w->w, S("none")); }

/**
 * Find a device that plays, by the name that the page's site knows it by.
 * @param w (Web*)
 * @param id (Str) empty: the system's own choice, which is listed first
 * @param out (CaptureDevice*)
 * @return (bool)
 */
static bool output_of(Web* w, Str id, CaptureDevice* out) {
    CaptureDevice all[SINK_DEVICES];
    const int n = page_devices(w->page, all, SINK_DEVICES);
    char known[40];
    for (int i = 0; i < n; i++) {
        if (!all[i].output)
            continue;
        web_site_device(w, all[i].id, known);
        if (id.n && !str_eq(id, str_c(known)))
            continue;
        *out = all[i];
        return true;
    }
    return false;
}

/**
 * Return how many channels the destination of a context that is heard may have.
 * @param c (AudioCtx*)
 * @return (int) 2 to AUDIO_SINK_MOST
 */
int audio_ctx_most(AudioCtx* c) {
    CaptureDevice d;
    if (!c->most)
        c->most = !c->nowhere && output_of(c->t.o.w, str_c(c->sink_id), &d)
                      ? CLAMP(d.channels, 2, AUDIO_SINK_MOST)
                      : 2;
    return c->most;
}

/**
 * Take a sinkId: a name that enumerateDevices gave, "" or {type: "none"}.
 * @param w (WCall*)
 * @param c (AudioCtx*)
 * @param v (const WVal*)
 * @return (bool) false: threw
 */
bool audio_ctx_sink(WCall* w, AudioCtx* c, const WVal* v) {
    const bool nowhere = v->kind == WT_DICT;
    const Str id       = nowhere ? S("") : v->s;
    CaptureDevice d    = {0};
    if (id.n && (id.n >= sizeof c->sink_id || !output_of(c->t.o.w, id, &d))) {
        web_fail(w, "NotFoundError", "There is no such device to play on.");
        return false;
    }
    c->nowhere = nowhere;
    c->most    = 0;
    snprintf(c->sink_id, sizeof c->sink_id, STR_FMT, STR_ARG(id));
    snprintf(c->sink, sizeof c->sink, "%s", d.id);
    return true;
}

WEB_GET(AudioContext, sinkId) {
    AudioCtx* c = (AudioCtx*)w->self;
    if (!c->nowhere)
        return web_str(w->w, str_c(c->sink_id));
    if (!c->sink_info)
        c->sink_info = ((WebObj*)web_obj_new(w->w, WI_AudioSinkInfo, sizeof(SinkInfo)))->self;
    return c->sink_info;
}

WEB_OP(AudioContext, setSinkId) {
    AudioCtx* c    = (AudioCtx*)w->self;
    const WVal* v  = &w->a[0];
    const bool was = c->nowhere;
    char before[40];
    if (!audio_ctx_alive(w, c))
        return JS_EXCEPTION;
    if (c->closing)
        return web_rejected(
            w->w, web_dom_exception(w->w, S("InvalidStateError"), S("The context is closed.")));
    memcpy(before, c->sink_id, sizeof before);
    if (was == (v->kind == WT_DICT) && (was || str_eq(v->s, str_c(before))))
        return web_resolved(w->w, JS_UNDEFINED);
    if (!audio_ctx_sink(w, c, v))
        return JS_EXCEPTION;
    AudioObj* dest = js_opaque_any(c->dest, NULL);
    if (dest->channels > audio_ctx_most(c)) {
        dest->channels = audio_ctx_most(c);
        audio_node_channels(dest->n, dest->channels, dest->mode, dest->discrete);
    }
    audio_ctx_move(c);
    web_post_task(c->t.o.w, audio_ctx_fire, SELF(c), "sinkchange", 0);
    return web_resolved(w->w, JS_UNDEFINED);
}
