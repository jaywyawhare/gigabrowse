#include "av.h"

#define VIDEO_QUOTA (120u << 20)
#define AUDIO_QUOTA (12u << 20)
#define KEEP_BEHIND 8

enum { SRC_CLOSED, SRC_OPEN, SRC_ENDED };

struct AvSource {
    WebTarget t;
    u8 state;
    f64 duration, live_from, live_to;
    JSValue all, active, el;
    Media* m;
};

typedef struct SrcList {
    WebTarget t;
    JSValue items;
} SrcList;

typedef struct SrcBuf {
    WebTarget t;
    MediaBuffer* b;
    MediaAppend how;
    JSValue parent;
    Buf in;
    f64 cut_from, cut_to;
    u32 job;
    bool updating, ready, video;
} SrcBuf;

typedef struct SrcUrl {
    Web* w;
    JSValue* root;
} SrcUrl;

static Map urls;

#define SOURCE ((AvSource*)w->self)
#define SRCBUF ((SrcBuf*)w->self)

/**
 * GC trace hook of a MediaSource.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void source_trace(JSTracer* t, void* p) {
    AvSource* s = p;
    web_listeners_trace(t, &s->t.ls);
    js_trace(t, s->all);
    js_trace(t, s->active);
    js_trace(t, s->el);
}

/**
 * Finalizer of a MediaSource.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void source_free(JSRuntime* rt, void* p) { web_listeners_free(&((AvSource*)p)->t.ls); }

WEB_CLASS(MediaSource, .trace = source_trace, .finalize = source_free);

/**
 * GC trace hook of a SourceBufferList.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void list_trace(JSTracer* t, void* p) {
    web_listeners_trace(t, &((SrcList*)p)->t.ls);
    js_trace(t, ((SrcList*)p)->items);
}

/**
 * Finalizer of a SourceBufferList.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void list_free(JSRuntime* rt, void* p) { web_listeners_free(&((SrcList*)p)->t.ls); }

/**
 * Return the number of buffers in a list.
 * @param w (Web*)
 * @param p (void*) SrcList
 * @return (u32)
 */
static u32 list_n(Web* w, void* p) { return (u32)js_length(w->cx, ((SrcList*)p)->items); }

/**
 * Return a buffer of a list, JS_EMPTY out of range.
 * @param w (Web*)
 * @param p (void*)
 * @param i (u32)
 * @return (JSValue)
 */
static JSValue list_item(Web* w, void* p, u32 i) {
    return i < list_n(w, p) ? js_get_index(w->cx, ((SrcList*)p)->items, i) : JS_EMPTY;
}

static const WebLegacy list_legacy = {.length = list_n, .item = list_item};

WEB_CLASS(SourceBufferList, .trace = list_trace, .finalize = list_free, .legacy = &list_legacy);

WEB_GET(SourceBufferList, length) { return js_number(list_n(w->w, w->self)); }

/**
 * GC trace hook of a SourceBuffer.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void buf_trace(JSTracer* t, void* p) {
    web_listeners_trace(t, &((SrcBuf*)p)->t.ls);
    js_trace(t, ((SrcBuf*)p)->parent);
}

/**
 * Finalizer of a SourceBuffer.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void buf_done(JSRuntime* rt, void* p) {
    SrcBuf* b = p;
    web_listeners_free(&b->t.ls);
    media_buffer_unref(b->b);
    buf_free(&b->in);
}

WEB_CLASS(SourceBuffer, .trace = buf_trace, .finalize = buf_done);

/**
 * Queue an event at an object of this file.
 * @param w (Web*)
 * @param obj (void*)
 * @param type (const char*) static
 * @return (void)
 */
static void soon(Web* w, void* obj, const char* type) {
    web_post_task(w, av_tell, SELF(obj), (void*)(uintptr_t)type, 0);
}

/**
 * Return buffer i of a source, or NULL.
 * @param s (AvSource*)
 * @param i (u32)
 * @return (SrcBuf*)
 */
static SrcBuf* buf_at(AvSource* s, u32 i) {
    JSValue v = list_item(s->t.o.w, OP(s->all), i);
    return v ? OP(v) : NULL;
}

/**
 * Note that a blob: URL stands for a media source.
 * @param w (WCall*)
 * @param source (JSValue)
 * @param url (Str)
 * @return (void)
 */
void av_source_url(WCall* w, JSValue source, Str url) {
    SrcUrl* u = xcalloc(1, sizeof *u);
    *u        = (SrcUrl){w->w, js_root(w->w->rt->rt, source)};
    map_set(&urls, url, u);
}

/**
 * Forget such a URL.
 * @param url (Str)
 * @return (void)
 */
void av_source_revoke(Str url) {
    SrcUrl* u = map_get(&urls, url);
    if (!u)
        return;
    js_unroot(u->w->rt->rt, u->root);
    map_del(&urls, url);
    free(u);
}

/**
 * Forget the URLs of a window that ends.
 * @param w (const Web*)
 * @return (void)
 */
void av_source_shutdown(const Web* w) {
    for (size_t i = 0; i < urls.cap; i++) {
        const SrcUrl* u = urls.ents[i].used ? urls.ents[i].val : NULL;
        if (!u || u->w != w)
            continue;
        av_source_revoke(urls.ents[i].key);
        i = SIZE_MAX;
    }
}

/**
 * Tell whether a URL stands for a media source of a window.
 * @param w (Web*)
 * @param url (Str)
 * @return (bool)
 */
bool av_source_is(Web* w, Str url) {
    const SrcUrl* u = map_get(&urls, url);
    return u && u->w == w;
}

WEB_CTOR(MediaSource) {
    if (w->w->worker)
        return web_fail(w, "NotSupportedError", "Media sources are only made in windows.");
    AvSource* s = web_obj_new_ctor(w, sizeof *s);
    if (!s)
        return JS_EXCEPTION;
    JSValue v    = SELF(s);
    s->duration  = NAN;
    s->live_from = s->live_to = NAN;
    for (int i = 0; i < 2; i++) {
        SrcList* l                  = web_obj_new(w->w, WI_SourceBufferList, sizeof *l);
        *(i ? &s->active : &s->all) = SELF(l);
        JSValue a                   = js_array(w->cx, NULL, 0);
        l->items                    = a;
    }
    HOLD(v);
    return v;
}

WEB_GET(MediaSource, sourceBuffers) { return SOURCE->all; }

WEB_GET(MediaSource, activeSourceBuffers) { return SOURCE->active; }

WEB_GET(MediaSource, readyState) {
    static const char* const names[] = {"closed", "open", "ended"};
    return web_str(w->w, str_c(names[SOURCE->state]));
}

WEB_GET(MediaSource, canConstructInDedicatedWorker) { return JS_FALSE; }

WEB_OP(MediaSource, isTypeSupported) { return js_bool(media_can_play(w->a[0].s, true)); }

/**
 * Attach the media source that a URL or srcObject names to a media element.
 * @param m (Media*)
 * @param url (Str)
 * @param object (JSValue) or null
 * @return (void)
 */
void av_source_attach(Media* m, Str url, JSValue object) {
    const SrcUrl* u = map_get(&urls, url);
    JSValue v       = js_is_object(object) ? object : u ? *u->root : JS_NULL;
    AvSource* s     = web_unwrap(v, WI_MediaSource);
    if (!s || s->state != SRC_CLOSED) {
        av_no_source(m);
        return;
    }
    m->source   = v;
    m->locked   = false;
    s->m        = m;
    s->el       = m->s.self;
    s->state    = SRC_OPEN;
    s->duration = NAN;
    soon(m->w, s, "sourceopen");
}

/**
 * Take a buffer off a list, with the event.
 * @param w (Web*)
 * @param list (JSValue)
 * @param b (SrcBuf*)
 * @return (void)
 */
static void unlist(Web* w, JSValue list, SrcBuf* b) {
    SrcList* l   = OP(list);
    JSValue left = js_array(w->cx, NULL, 0);
    const u32 n  = list_n(w, l);
    for (u32 i = 0; i < n; i++) {
        JSValue v = js_get_index(w->cx, l->items, i);
        if (OP(v) != b)
            js_array_push(w->cx, left, v);
    }
    l->items = left;
    if (js_length(w->cx, left) < n)
        soon(w, l, "removesourcebuffer");
}

/**
 * End what a buffer is doing.
 * @param b (SrcBuf*)
 * @param tell (bool) with the events of abort
 * @return (void)
 */
static void stop_update(SrcBuf* b, bool tell) {
    Web* w = b->t.o.w;
    if (!b->updating)
        return;
    b->updating = false;
    b->job++;
    b->in.n = 0;
    if (tell) {
        soon(w, b, "abort");
        soon(w, b, "updateend");
    }
}

/**
 * Take the media source off its element.
 * @param m (Media*)
 * @return (void)
 */
void av_source_detach(Media* m) {
    AvSource* s = OP(m->source);
    m->source   = JS_NULL;
    Web* w      = m->w;
    s->state    = SRC_CLOSED;
    s->m        = NULL;
    s->el       = 0;
    s->duration = NAN;
    if (w->dead)
        return;
    for (SrcBuf* b; (b = buf_at(s, 0));) {
        stop_update(b, true);
        b->parent = 0;
        unlist(w, s->active, b);
        unlist(w, s->all, b);
    }
    soon(w, s, "sourceclose");
}

/**
 * Tell whether some buffer of a source is busy.
 * @param s (AvSource*)
 * @return (bool)
 */
static bool busy(AvSource* s) {
    const SrcBuf* b;
    for (u32 i = 0; (b = buf_at(s, i)); i++)
        if (b->updating)
            return true;
    return false;
}

/**
 * Return the highest end time of what is buffered.
 * @param s (AvSource*)
 * @return (f64)
 */
static f64 highest(AvSource* s) {
    f64 end = 0;
    const SrcBuf* b;
    for (u32 i = 0; (b = buf_at(s, i)); i++)
        end = MAX(end, media_buffer_end(b->b));
    return end;
}

/**
 * Run "duration change".
 * @param s (AvSource*)
 * @param d (f64)
 * @return (void)
 */
static void set_duration(AvSource* s, f64 d) {
    s->duration = d;
    if (s->m)
        av_duration(s->m, d);
}

WEB_GET(MediaSource, duration) {
    AvSource* s = SOURCE;
    return js_number(s->state == SRC_CLOSED ? NAN : s->duration);
}

WEB_SET(MediaSource, duration) {
    AvSource* s = SOURCE;
    const f64 d = w->a[0].d;
    if (isnan(d) || d < 0)
        return web_type_error(w, "The duration provided is not a positive number.");
    if (s->state != SRC_OPEN || busy(s))
        return web_fail(w, "InvalidStateError", "The MediaSource is not open or is updating.");
    if (d < highest(s) - 0.001)
        return web_fail(w, "InvalidStateError",
                        "The duration is less than the highest presentation timestamp.");
    set_duration(s, d);
    return JS_UNDEFINED;
}

/**
 * Say to all buffers whether more will come.
 * @param s (AvSource*)
 * @param ended (bool)
 * @return (void)
 */
static void say_ended(AvSource* s, bool ended) {
    const SrcBuf* b;
    for (u32 i = 0; (b = buf_at(s, i)); i++)
        media_buffer_ended(b->b, ended);
    if (s->m && s->m->p) {
        media_player_fed(s->m->p);
        av_poke(s->m, 0);
    }
}

/**
 * Go on with a source that had ended.
 * @param s (AvSource*)
 * @return (void)
 */
static void reopen(AvSource* s) {
    if (s->state != SRC_ENDED)
        return;
    s->state = SRC_OPEN;
    say_ended(s, false);
    soon(s->t.o.w, s, "sourceopen");
}

/**
 * Run "end of stream".
 * @param s (AvSource*)
 * @param why (int) 0, or ERR_
 * @return (void)
 */
static void end_stream(AvSource* s, int why) {
    s->state = SRC_ENDED;
    soon(s->t.o.w, s, "sourceended");
    if (why && s->m) {
        if (s->m->ready == HAVE_NOTHING)
            av_no_source(s->m);
        else
            av_fail(s->m, why, "CHUNK_DEMUXER_ERROR_APPEND_FAILED: the media source gave up.");
        return;
    }
    const f64 end = highest(s);
    if (end > 0 && !(s->duration == end))
        set_duration(s, end);
    say_ended(s, true);
}

WEB_OP(MediaSource, endOfStream) {
    AvSource* s = SOURCE;
    if (s->state != SRC_OPEN || busy(s))
        return web_fail(w, "InvalidStateError", "The MediaSource is not open or is updating.");
    end_stream(s, !w->a[0].has                               ? 0
                  : w->a[0].e == WE_EndOfStreamError_network ? ERR_NETWORK
                                                             : ERR_DECODE);
    return JS_UNDEFINED;
}

WEB_OP(MediaSource, setLiveSeekableRange) {
    AvSource* s = SOURCE;
    if (s->state != SRC_OPEN)
        return web_fail(w, "InvalidStateError", "The MediaSource is not open.");
    if (w->a[0].d < 0 || w->a[0].d > w->a[1].d)
        return web_type_error(w, "The range is not valid.");
    s->live_from = w->a[0].d;
    s->live_to   = w->a[1].d;
    return JS_UNDEFINED;
}

WEB_OP(MediaSource, clearLiveSeekableRange) {
    AvSource* s = SOURCE;
    if (s->state != SRC_OPEN)
        return web_fail(w, "InvalidStateError", "The MediaSource is not open.");
    s->live_from = s->live_to = NAN;
    return JS_UNDEFINED;
}

/**
 * Say what of all buffers together has come.
 * @param m (Media*)
 * @param out (MediaSpans*)
 * @return (void)
 */
void av_source_spans(Media* m, MediaSpans* out) {
    AvSource* s = web_unwrap(m->source, WI_MediaSource);
    if (!s)
        return;
    const f64 end = s->state == SRC_ENDED ? highest(s) : 0;
    SrcBuf* b;
    int k = 0;
    for (u32 i = 0; (b = buf_at(s, i)); i++) {
        MediaSpans one = {0};
        if (!b->ready)
            continue;
        media_buffer_spans(b->b, &one);
        if (one.n && end > one.p[one.n - 1].to)
            one.p[one.n - 1].to = end;
        if (!k++) {
            vec_free(out);
            *out = one;
            continue;
        }
        media_spans_cut(out, &one);
        vec_free(&one);
    }
}

/**
 * Say where script may seek to.
 * @param m (Media*)
 * @param out (MediaSpans*)
 * @return (void)
 */
void av_source_seekable(Media* m, MediaSpans* out) {
    const AvSource* s = OP(m->source);
    if (isnan(s->duration) || s->duration == 0)
        return;
    if (isfinite(s->duration)) {
        media_spans_add(out, 0, s->duration, 0);
        return;
    }
    av_source_spans(m, out);
    const f64 end = out->n ? out->p[out->n - 1].to : NAN;
    out->n        = 0;
    if (!isnan(s->live_from))
        media_spans_add(out, isnan(end) ? s->live_from : MIN(s->live_from, out->n ? 0 : INFINITY),
                        isnan(end) ? s->live_to : MAX(s->live_to, end), 0);
    else if (!isnan(end))
        media_spans_add(out, 0, end, 0);
}

WEB_OP(MediaSource, addSourceBuffer) {
    AvSource* s = SOURCE;
    if (!str_trim(w->a[0].s).n)
        return web_type_error(w, "The type provided is empty.");
    if (!media_can_play(w->a[0].s, true))
        return web_fail(w, "NotSupportedError", "The type provided ('" STR_FMT "') is unsupported.",
                        STR_ARG(w->a[0].s));
    if (s->state != SRC_OPEN)
        return web_fail(w, "InvalidStateError", "The MediaSource's readyState is not 'open'.");
    if (list_n(w->w, OP(s->all)) >= 8)
        return web_fail(w, "QuotaExceededError", "There are too many source buffers.");
    SrcBuf* b  = web_obj_new(w->w, WI_SourceBuffer, sizeof *b);
    JSValue v  = SELF(b);
    SrcList* l = OP(s->all);
    b->b       = media_buffer_new();
    b->how     = (MediaAppend){.to = INFINITY};
    b->parent  = SELF(s);
    b->video   = !str_ieq(str_sub(str_trim(w->a[0].s), 0, 6), S("audio/"));
    js_array_push(w->cx, l->items, v);
    soon(w->w, l, "addsourcebuffer");
    return v;
}

WEB_OP(MediaSource, removeSourceBuffer) {
    AvSource* s = SOURCE;
    SrcBuf* b   = w->a[0].p;
    if (!b->parent || OP(b->parent) != s)
        return web_fail(w, "NotFoundError", "The SourceBuffer is not of this MediaSource.");
    stop_update(b, true);
    b->parent = 0;
    unlist(w->w, s->active, b);
    unlist(w->w, s->all, b);
    return JS_UNDEFINED;
}

/**
 * Throw when a buffer was removed or is busy.
 * @param w (WCall*)
 * @return (bool) true when it threw
 */
static bool blocked(WCall* w) {
    const SrcBuf* b = w->self;
    if (!b->parent)
        web_fail(w, "InvalidStateError",
                 "This SourceBuffer has been removed from the parent media source.");
    else if (b->updating)
        web_fail(w, "InvalidStateError", "This SourceBuffer is still processing.");
    return !b->parent || b->updating;
}

WEB_GET(SourceBuffer, updating) { return js_bool(SRCBUF->updating); }

WEB_GET(SourceBuffer, mode) {
    return web_str(w->w, SRCBUF->how.sequence ? S("sequence") : S("segments"));
}

WEB_SET(SourceBuffer, mode) {
    if (blocked(w))
        return JS_EXCEPTION;
    SrcBuf* b = SRCBUF;
    if (media_buffer_open(b->b))
        return web_fail(w, "InvalidStateError", "A media segment is being parsed.");
    reopen(OP(b->parent));
    b->how.sequence = w->a[0].e == WE_AppendMode_sequence;
    return JS_UNDEFINED;
}

WEB_GET(SourceBuffer, timestampOffset) { return js_number(SRCBUF->how.offset); }

WEB_SET(SourceBuffer, timestampOffset) {
    if (blocked(w))
        return JS_EXCEPTION;
    SrcBuf* b = SRCBUF;
    if (media_buffer_open(b->b))
        return web_fail(w, "InvalidStateError", "A media segment is being parsed.");
    reopen(OP(b->parent));
    b->how.offset = w->a[0].d;
    if (b->how.sequence)
        media_buffer_restart(b->b, b->how.offset);
    return JS_UNDEFINED;
}

WEB_GET(SourceBuffer, buffered) {
    MediaSpans s = {0};
    if (!SRCBUF->parent)
        return web_fail(w, "InvalidStateError",
                        "This SourceBuffer has been removed from the parent media source.");
    media_buffer_spans(SRCBUF->b, &s);
    JSValue v = av_ranges(w->w, &s);
    vec_free(&s);
    return v;
}

WEB_GET(SourceBuffer, appendWindowStart) { return js_number(SRCBUF->how.from); }

WEB_SET(SourceBuffer, appendWindowStart) {
    if (blocked(w))
        return JS_EXCEPTION;
    if (!(w->a[0].d >= 0 && w->a[0].d < SRCBUF->how.to))
        return web_type_error(w, "The value provided is outside the range.");
    SRCBUF->how.from = w->a[0].d;
    return JS_UNDEFINED;
}

WEB_GET(SourceBuffer, appendWindowEnd) { return js_number(SRCBUF->how.to); }

WEB_SET(SourceBuffer, appendWindowEnd) {
    if (blocked(w))
        return JS_EXCEPTION;
    if (!(w->a[0].d > SRCBUF->how.from))
        return web_type_error(w, "The value provided is outside the range.");
    SRCBUF->how.to = w->a[0].d;
    return JS_UNDEFINED;
}

/**
 * Make room for more bytes: what was played long ago goes.
 * @param s (AvSource*)
 * @param b (SrcBuf*)
 * @param n (size_t)
 * @return (bool) false when there is still no room
 */
static bool make_room(AvSource* s, SrcBuf* b, size_t n) {
    const size_t quota = b->video ? VIDEO_QUOTA : AUDIO_QUOTA;
    if (media_buffer_bytes(b->b) + n <= quota)
        return true;
    const f64 t = s->m ? av_time(s->m) : 0;
    if (t > KEEP_BEHIND)
        media_buffer_evict(b->b, t - KEEP_BEHIND);
    return media_buffer_bytes(b->b) + n <= quota;
}

/**
 * The headers of all buffers are there: the element knows now what it plays.
 * @param s (AvSource*)
 * @return (void)
 */
static void headers_done(AvSource* s) {
    MediaBuffer* bufs[8];
    int n = 0, w = 0, h = 0;
    bool pictures = false, sounds = false;
    const SrcBuf* b;
    for (u32 i = 0; (b = buf_at(s, i)) && n < 8; i++) {
        if (!b->ready)
            return;
        bufs[n++]            = b->b;
        const MediaFormat *v = media_buffer_format(b->b, MEDIA_VIDEO),
                          *a = media_buffer_format(b->b, MEDIA_AUDIO);
        if (v && !v->encrypted && media_can(v->codec)) {
            pictures = true;
            w        = v->w;
            h        = v->h;
        }
        sounds |= a && !a->encrypted && media_can(a->codec);
    }
    if (pictures || sounds) {
        av_metadata(s->m, media_buffer_feed(bufs, n), s->duration, pictures, sounds, w, h);
        return;
    }
    end_stream(s, ERR_DECODE);
}

/**
 * Look at what an append has brought: headers, a new length, protection.
 * @param s (AvSource*)
 * @param b (SrcBuf*)
 * @return (void)
 */
static void appended(AvSource* s, SrcBuf* b) {
    Web* w = s->t.o.w;
    if (!b->ready && media_buffer_ready(b->b)) {
        b->ready   = true;
        SrcList* l = OP(s->active);
        js_array_push(w->cx, l->items, SELF(b));
        soon(w, l, "addsourcebuffer");
        if (isnan(s->duration)) {
            const f64 d = media_buffer_duration(b->b);
            set_duration(s, isnan(d) ? INFINITY : d);
        }
        if (media_buffer_protected(b->b) && s->m && !s->m->locked) {
            s->m->locked = true;
            if (w->page)
                page_protected_media(w->page);
        }
        if (s->m && s->m->ready == HAVE_NOTHING)
            headers_done(s);
    }
    const f64 end = media_buffer_end(b->b);
    if (end > s->duration)
        set_duration(s, end);
    if (s->m && s->m->p) {
        media_player_fed(s->m->p);
        av_poke(s->m, 0);
    }
    if (s->m && s->m->network == NET_LOADING)
        av_soon(s->m, "progress");
}

/**
 * Task: do what appendBuffer or remove asked for.
 * @param w (Web*)
 * @param v (JSValue) the buffer
 * @param ud (void*) number of the job
 * @return (void)
 */
static void run_update(Web* w, JSValue v, void* ud) {
    SrcBuf* b = OP(v);
    if (b->job != (u32)(uintptr_t)ud || !b->updating || !b->parent)
        return;
    const JSValue hold = b->parent;
    AvSource* s        = OP(hold);
    bool ok            = true;
    if (b->cut_to > b->cut_from)
        media_buffer_remove(b->b, b->cut_from, b->cut_to);
    else
        ok = media_buffer_append(b->b, buf_str(&b->in), &b->how) == MEDIA_OK;
    b->cut_from = b->cut_to = 0;
    b->in.n                 = 0;
    if (b->in.cap > (4 << 20))
        buf_free(&b->in);
    if (ok)
        appended(s, b);
    b->updating = false;
    b->job++;
    if (!ok) {
        media_buffer_abort(b->b);
        web_fire(w, v, S("error"), (EventInit){0});
        web_fire(w, v, S("updateend"), (EventInit){0});
        if (s->state == SRC_OPEN)
            end_stream(s, ERR_DECODE);
        HOLD(hold);
        return;
    }
    web_fire(w, v, S("update"), (EventInit){0});
    web_fire(w, v, S("updateend"), (EventInit){0});
}

/**
 * Begin an update.
 * @param w (Web*)
 * @param b (SrcBuf*)
 * @return (void)
 */
static void begin(Web* w, SrcBuf* b) {
    b->updating = true;
    soon(w, b, "updatestart");
    web_post_task(w, run_update, SELF(b), (void*)(uintptr_t)++b->job, 0);
}

WEB_OP(SourceBuffer, appendBuffer) {
    if (blocked(w))
        return JS_EXCEPTION;
    SrcBuf* b       = SRCBUF;
    AvSource* s     = OP(b->parent);
    const Str bytes = web_buffer_arg(&w->a[0]);
    if (s->m && !js_is_null(s->m->error))
        return web_fail(w, "InvalidStateError",
                        "The HTMLMediaElement.error attribute is not null.");
    reopen(s);
    if (!make_room(s, b, bytes.n))
        return web_fail(w, "QuotaExceededError",
                        "The SourceBuffer is full, and cannot free space to append additional "
                        "buffers.");
    b->in.n = 0;
    buf_puts(&b->in, bytes);
    begin(w->w, b);
    return JS_UNDEFINED;
}

WEB_OP(SourceBuffer, abort) {
    SrcBuf* b = SRCBUF;
    if (!b->parent || ((AvSource*)OP(b->parent))->state != SRC_OPEN)
        return web_fail(w, "InvalidStateError", "The MediaSource's readyState is not 'open'.");
    if (b->updating && b->cut_to > b->cut_from)
        return web_fail(w, "InvalidStateError", "Asynchronous removal can not be aborted.");
    stop_update(b, true);
    media_buffer_abort(b->b);
    b->how.from = 0;
    b->how.to   = INFINITY;
    return JS_UNDEFINED;
}

WEB_OP(SourceBuffer, changeType) {
    if (!str_trim(w->a[0].s).n)
        return web_type_error(w, "The type provided is empty.");
    if (blocked(w))
        return JS_EXCEPTION;
    if (!media_can_play(w->a[0].s, true))
        return web_fail(w, "NotSupportedError", "The type provided ('" STR_FMT "') is unsupported.",
                        STR_ARG(w->a[0].s));
    reopen(OP(SRCBUF->parent));
    media_buffer_reset(SRCBUF->b);
    return JS_UNDEFINED;
}

WEB_OP(SourceBuffer, remove) {
    if (blocked(w))
        return JS_EXCEPTION;
    SrcBuf* b      = SRCBUF;
    AvSource* s    = OP(b->parent);
    const f64 from = w->a[0].d, to = w->a[1].d;
    if (isnan(s->duration))
        return web_type_error(w, "The MediaSource's duration is NaN.");
    if (!(from >= 0 && from <= s->duration) || !(to > from))
        return web_type_error(w, "The range provided is not valid.");
    reopen(s);
    b->cut_from = from;
    b->cut_to   = to;
    begin(w->w, b);
    return JS_UNDEFINED;
}
