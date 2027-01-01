#include "av.h"
#include "tracks.h"

typedef struct Recorder Recorder;

typedef struct RecLink {
    int refs;
    WebInbox* in;
    Recorder* r;
} RecLink;

struct Recorder {
    WebTarget t;
    JSValue stream;
    LiveRecorder* rec;
    RecLink* link;
    char mime[80];
    RecordType type;
    bool pictures, sounds;
    u32 video_bits, audio_bits;
    u8 state;
    u32 ending;
    LiveSource* src[MEDIA_KINDS];
    u32 ear[MEDIA_KINDS];
};

enum { REC_INACTIVE, REC_RECORDING, REC_PAUSED };

enum { NEWS_PIECE, NEWS_FAILED, NEWS_OVER };

typedef struct RecNews {
    RecLink* link;
    u8 what;
    bool last;
    Buf bytes;
    f64 at;
} RecNews;

/**
 * Drop a reference to a link.
 * @param l (RecLink*)
 * @return (void)
 */
static void link_unref(RecLink* l) {
    if (__atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL))
        return;
    web_inbox_unref(l->in);
    free(l);
}

/**
 * Free news that nobody hears.
 * @param data (void*) RecNews
 * @return (void)
 */
static void news_drop(void* data) {
    RecNews* n = data;
    buf_free(&n->bytes);
    link_unref(n->link);
    free(n);
}

/**
 * Let go of the tracks and of what records them.
 * @param r (Recorder*)
 * @return (void)
 */
static void let_go(Recorder* r) {
    for (int k = 0; k < MEDIA_KINDS; k++)
        if (r->src[k]) {
            live_unlisten(r->src[k], r->ear[k]);
            live_unref(r->src[k]);
            r->src[k] = NULL;
        }
    live_record_free(r->rec);
    r->rec = NULL;
}

/**
 * Tracer of MediaRecorder.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void recorder_trace(JSTracer* t, void* p) {
    web_listeners_trace(t, &((WebTarget*)p)->ls);
    js_trace(t, ((Recorder*)p)->stream);
}

/**
 * Finalizer of MediaRecorder.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void recorder_done(JSRuntime* rt, void* p) {
    Recorder* r = p;
    web_listeners_free(&r->t.ls);
    let_go(r);
    if (r->link) {
        r->link->r = NULL;
        link_unref(r->link);
    }
}

WEB_CLASS(MediaRecorder, .trace = recorder_trace, .finalize = recorder_done);
#define RECORDER ((Recorder*)w->self)

/**
 * Fire dataavailable with a piece of the file.
 * @param w (Web*)
 * @param r (Recorder*)
 * @param n (RecNews*)
 * @return (void)
 */
static void fire_piece(Web* w, Recorder* r, RecNews* n) {
    WebEvent* e  = web_event_new(w, WI_BlobEvent, S("dataavailable"), (EventInit){0});
    JSValue self = SELF(e);
    web_event_set(e, "data", web_blob(w, &n->bytes, str_c(r->mime)));
    web_event_set(e, "timecode", js_number(n->at * 1000));
    web_dispatch(w, SELF(r), e);
    HOLD(self);
}

/**
 * End the recording; the events come as news.
 * @param r (Recorder*)
 * @return (void)
 */
static void finish(Recorder* r) {
    r->state = REC_INACTIVE;
    r->ending++;
    live_record_stop(r->rec);
}

/**
 * Task: something came from the threads that record.
 * @param w (Web*)
 * @param data (void*) RecNews
 * @return (void)
 */
static void on_news(Web* w, void* data) {
    RecNews* n  = data;
    Recorder* r = n->link->r;
    bool over   = true;
    if (r && !js_is_live(w->rt->rt, SELF(r)))
        r = NULL;
    if (r && r->ending && n->what != NEWS_PIECE)
        r = NULL;
    if (r && n->what == NEWS_OVER && r->state != REC_INACTIVE) {
        for (int k = 0; k < MEDIA_KINDS; k++)
            over &= !r->src[k] || live_is_over(r->src[k]);
        if (over)
            finish(r);
    }
    if (r && n->what == NEWS_PIECE) {
        JSValue self = SELF(r);
        web_enter(w);
        fire_piece(w, r, n);
        if (n->last) {
            r->ending--;
            if (r->state == REC_INACTIVE && !r->ending)
                let_go(r);
            web_fire(w, self, S("stop"), (EventInit){0});
            if (r->state == REC_INACTIVE && !r->ending)
                web_unkeep(w, r);
        }
        web_leave(w);
        HOLD(self);
    }
    if (r && n->what == NEWS_FAILED && r->state != REC_INACTIVE) {
        web_enter(w);
        web_fire(w, SELF(r), S("error"), (EventInit){0});
        if (r->state != REC_INACTIVE)
            finish(r);
        web_leave(w);
    }
    news_drop(n);
}

/**
 * Send news to the thread of the page.
 * @param l (RecLink*)
 * @param n (RecNews) without its link
 * @return (void)
 */
static void send(RecLink* l, RecNews n) {
    RecNews* copy = xmalloc(sizeof *copy);
    *copy         = n;
    copy->link    = l;
    __atomic_add_fetch(&l->refs, 1, __ATOMIC_ACQ_REL);
    web_inbox_post(l->in, 0, on_news, news_drop, copy);
}

/**
 * RecordOptions.piece.
 * @param ud (void*) RecLink
 * @param bytes (Str)
 * @param at (f64)
 * @param last (bool)
 * @return (void)
 */
static void on_piece(void* ud, Str bytes, f64 at, bool last) {
    RecNews n = {.what = NEWS_PIECE, .at = at, .last = last};
    buf_puts(&n.bytes, bytes);
    send(ud, n);
}

/**
 * RecordOptions.failed.
 * @param ud (void*) RecLink
 * @return (void)
 */
static void on_failed(void* ud) { send(ud, (RecNews){.what = NEWS_FAILED}); }

/**
 * LiveListener.over: a track has ended.
 * @param ud (void*) RecLink
 * @return (void)
 */
static void on_over(void* ud) { send(ud, (RecNews){.what = NEWS_OVER}); }

WEB_CTOR(BlobEvent) { return web_event_constructor(w); }

typedef struct RecType {
    RecordType type;
    bool pictures;
} RecType;

/**
 * Read the list of codecs of a type.
 * @param rest (Str) in quotation marks or not
 * @param webm (bool)
 * @param out (RecType*)
 * @return (bool) false when one of them cannot be made
 */
static bool read_codecs(Str rest, bool webm, RecType* out) {
    if (rest.n > 1 && rest.p[0] == '"' && rest.p[rest.n - 1] == '"')
        rest = str_sub(rest, 1, rest.n - 1);
    while (rest.n) {
        const ptrdiff_t comma = str_find_ch(rest, ',');
        const Str one         = str_trim(comma < 0 ? rest : str_sub(rest, 0, (size_t)comma));
        rest                  = comma < 0 ? S("") : str_sub(rest, (size_t)comma + 1, rest.n);
        const Str name        = str_sub(one, 0, 4);
        const bool film =
            str_ieq(name, S("avc1")) || str_ieq(name, S("avc3")) || str_ieq(one, S("h264"));
        const bool tone = webm ? str_ieq(one, S("opus"))
                               : str_ieq(one, S("mp4a.40.2")) || str_ieq(one, S("mp4a"));
        if ((!film && !tone) || (film && !out->pictures) ||
            !media_encodes(film   ? CODEC_H264
                           : webm ? CODEC_OPUS
                                  : CODEC_AAC))
            return false;
    }
    return true;
}

/**
 * Read a MIME type of a file that could be recorded.
 * @param s (Str)
 * @param out (RecType*)
 * @return (bool) false when it cannot be made
 */
static bool read_type(Str s, RecType* out) {
    const ptrdiff_t semi = str_find_ch(s, ';');
    const Str base       = str_trim(semi < 0 ? s : str_sub(s, 0, (size_t)semi));
    Str rest             = semi < 0 ? S("") : str_trim(str_sub(s, (size_t)semi + 1, s.n));
    const ptrdiff_t cut  = str_find_ch(base, '/');
    const Str sub        = cut < 0 ? S("") : str_sub(base, (size_t)cut + 1, base.n);
    *out                 = (RecType){.pictures = str_ieq(str_sub(base, 0, 5), S("video"))};
    const bool webm = str_ieq(sub, S("webm")) || (out->pictures && str_ieq(sub, S("x-matroska")));
    if ((!out->pictures && !str_ieq(str_sub(base, 0, 5), S("audio"))) ||
        (!webm && !str_ieq(sub, S("mp4"))))
        return false;
    out->type = webm ? RECORD_WEBM : RECORD_MP4;
    if (!rest.n)
        return (!out->pictures || media_encodes(CODEC_H264)) &&
               media_encodes(webm ? CODEC_OPUS : CODEC_AAC);
    if (!str_ieq(str_sub(rest, 0, 7), S("codecs=")))
        return false;
    return read_codecs(str_sub(rest, 7, rest.n), webm, out);
}

/**
 * Write the full type of the file that will be recorded.
 * @param r (Recorder*)
 * @param film (bool) there are pictures
 * @param tone (bool) there is sound
 * @return (void)
 */
static void write_type(Recorder* r, bool film, bool tone) {
    const bool webm = r->type == RECORD_WEBM;
    snprintf(r->mime, sizeof r->mime, "%s/%s;codecs=%s%s%s", r->pictures ? "video" : "audio",
             webm ? "webm" : "mp4", film ? (webm ? "h264" : "avc1.640028") : "",
             film && tone ? "," : "", tone ? (webm ? "opus" : "mp4a.40.2") : "");
}

WEB_OP(MediaRecorder, isTypeSupported) {
    RecType t;
    return js_bool(!w->a[0].s.n || read_type(w->a[0].s, &t));
}

WEB_CTOR(MediaRecorder) {
    const WVal* d  = w->a[1].dict;
    const Str mime = d[WD_MediaRecorderOptions_mimeType].s;
    RecType type   = {.pictures = true};
    if (mime.n && !read_type(mime, &type))
        return web_fail(w, "NotSupportedError", "The type (" STR_FMT ") is not supported.",
                        STR_ARG(mime));
    if (!mime.n && !media_encodes(CODEC_OPUS) && media_encodes(CODEC_AAC))
        type.type = RECORD_MP4;
    Recorder* r = web_obj_new_ctor(w, sizeof *r);
    if (!r)
        return JS_EXCEPTION;
    const WVal *all  = &d[WD_MediaRecorderOptions_bitsPerSecond],
               *film = &d[WD_MediaRecorderOptions_videoBitsPerSecond],
               *tone = &d[WD_MediaRecorderOptions_audioBitsPerSecond];
    r->stream        = SELF(w->a[0].p);
    r->type          = type.type;
    r->pictures      = type.pictures;
    r->audio_bits    = tone->has ? tone->u : all->has ? CLAMP(all->u / 10, 16000, 128000) : 128000;
    r->video_bits = film->has ? film->u : all->has ? all->u - MIN(r->audio_bits, all->u) : 2500000;
    snprintf(r->mime, sizeof r->mime, STR_FMT, STR_ARG(mime));
    r->link  = xcalloc(1, sizeof *r->link);
    *r->link = (RecLink){.refs = 1, .in = web_inbox_ref(web_inbox(w->w)), .r = r};
    return SELF(r);
}

WEB_GET(MediaRecorder, stream) { return RECORDER->stream; }

WEB_GET(MediaRecorder, mimeType) { return web_str(w->w, str_c(RECORDER->mime)); }

WEB_GET(MediaRecorder, state) {
    static const char* const names[] = {"inactive", "recording", "paused"};
    return web_str(w->w, str_c(names[RECORDER->state]));
}

WEB_GET(MediaRecorder, videoBitsPerSecond) { return js_number(RECORDER->video_bits); }

WEB_GET(MediaRecorder, audioBitsPerSecond) { return js_number(RECORDER->audio_bits); }

WEB_GET(MediaRecorder, audioBitrateMode) { return web_str(w->w, S("variable")); }

WEB_OP(MediaRecorder, start) {
    Recorder* r = RECORDER;
    if (r->state != REC_INACTIVE)
        return web_fail(w, "InvalidStateError", "The recorder is not inactive.");
    const Stream* s = web_unwrap(r->stream, WI_MediaStream);
    const Track *t, *of[MEDIA_KINDS] = {NULL, NULL};
    for (u32 i = 0; (t = web_stream_track(w->w, s, i)); i++) {
        const MediaKind k = t->video ? MEDIA_VIDEO : MEDIA_AUDIO;
        if (!t->ended && !of[k] && (r->pictures || !t->video))
            of[k] = t;
    }
    if (!of[0] && !of[1])
        return web_fail(w, "NotSupportedError", "There is no track that can be recorded.");
    let_go(r);
    r->pictures           = of[MEDIA_VIDEO] != NULL;
    const RecordOptions o = {.type       = r->type,
                             .video_bits = (int)CLAMP(r->video_bits, 100000, 50000000),
                             .audio_bits = (int)MIN(r->audio_bits, 256000),
                             .slice      = w->argc && w->a[0].u ? MAX(w->a[0].u, 10) / 1000. : 0,
                             .piece      = on_piece,
                             .failed     = on_failed,
                             .ud         = r->link};
    r->rec                = live_record(of[0] ? of[0]->src : NULL, of[1] ? of[1]->src : NULL, &o);
    if (!r->rec)
        return web_fail(w, "NotSupportedError", "This computer cannot encode the tracks.");
    for (int k = 0; k < MEDIA_KINDS; k++)
        if (of[k]) {
            r->src[k] = live_ref(of[k]->src);
            r->ear[k] = live_listen(r->src[k], &(LiveListener){r->link, NULL, NULL, on_over});
        }
    write_type(r, of[0] != NULL, of[1] != NULL);
    r->state = REC_RECORDING;
    web_keep(w->w, r);
    web_post_task(w->w, av_tell, SELF(r), (void*)(uintptr_t)"start", 0);
    return JS_UNDEFINED;
}

WEB_OP(MediaRecorder, stop) {
    if (RECORDER->state != REC_INACTIVE)
        finish(RECORDER);
    return JS_UNDEFINED;
}

/**
 * Pause or go on.
 * @param w (WCall*)
 * @param on (bool) pause
 * @return (JSValue)
 */
static JSValue hold(WCall* w, bool on) {
    Recorder* r = RECORDER;
    if (r->state == REC_INACTIVE)
        return web_fail(w, "InvalidStateError", "The recorder is inactive.");
    if (r->state == (on ? REC_PAUSED : REC_RECORDING))
        return JS_UNDEFINED;
    r->state = on ? REC_PAUSED : REC_RECORDING;
    live_record_pause(r->rec, on);
    web_post_task(w->w, av_tell, SELF(r), (void*)(uintptr_t)(on ? "pause" : "resume"), 0);
    return JS_UNDEFINED;
}

WEB_OP(MediaRecorder, pause) { return hold(w, true); }

WEB_OP(MediaRecorder, resume) { return hold(w, false); }

WEB_OP(MediaRecorder, requestData) {
    if (RECORDER->state == REC_INACTIVE)
        return web_fail(w, "InvalidStateError", "The recorder is inactive.");
    live_record_flush(RECORDER->rec);
    return JS_UNDEFINED;
}
