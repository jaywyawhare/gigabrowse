#include "av.h"

#define RECENT_MS 5000

typedef struct AvSession {
    WebObj o;
    JSValue metadata, position;
    u8 state;
    JSValue handlers[WE_MediaSessionAction_voiceactivity + 1];
} AvSession;

typedef struct Metadata {
    WebObj o;
    Str title, artist, album;
    JSValue artwork;
} Metadata;

#define SESSION ((AvSession*)w->self)
#define META ((Metadata*)w->self)

/**
 * GC trace hook of the media session.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void session_trace(JSTracer* t, void* p) {
    AvSession* s = p;
    js_trace(t, s->metadata);
    js_trace(t, s->position);
    for (size_t i = 0; i < ARRAY_LEN(s->handlers); i++)
        js_trace(t, s->handlers[i]);
}

WEB_CLASS(MediaSession, .trace = session_trace);

WEB_GET(Navigator, mediaSession) {
    AvSession* s = web_obj_new(w->w, WI_MediaSession, sizeof *s);
    s->metadata = s->position = JS_NULL;
    w->w->session             = s;
    return s->o.self;
}

WEB_GET(MediaSession, metadata) { return SESSION->metadata; }

WEB_SET(MediaSession, metadata) {
    SESSION->metadata = js_is_object(w->a[0].v) ? w->a[0].v : JS_NULL;
    if (w->w->page)
        page_media_changed(w->w->page);
    return JS_UNDEFINED;
}

WEB_GET(MediaSession, playbackState) {
    static const char* const names[] = {"none", "paused", "playing"};
    return web_str(w->w, str_c(names[SESSION->state]));
}

WEB_SET(MediaSession, playbackState) {
    SESSION->state = (u8)w->a[0].e;
    return JS_UNDEFINED;
}

WEB_OP(MediaSession, setActionHandler) {
    SESSION->handlers[w->a[0].e] = js_is_function(w->a[1].v) ? w->a[1].v : 0;
    if (w->w->page)
        page_media_changed(w->w->page);
    return JS_UNDEFINED;
}

WEB_OP(MediaSession, setPositionState) {
    const WVal* d = w->a[0].dict;
    if (!d || !d[WD_MediaPositionState_duration].has)
        return JS_UNDEFINED;
    const f64 all = d[WD_MediaPositionState_duration].d;
    if (isnan(all) || all < 0 ||
        (d[WD_MediaPositionState_position].has &&
         (d[WD_MediaPositionState_position].d < 0 || d[WD_MediaPositionState_position].d > all)) ||
        (d[WD_MediaPositionState_playbackRate].has && d[WD_MediaPositionState_playbackRate].d == 0))
        return web_type_error(w, "The provided position state is not valid.");
    return JS_UNDEFINED;
}

/**
 * GC trace hook of MediaMetadata.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void meta_trace(JSTracer* t, void* p) { js_trace(t, ((Metadata*)p)->artwork); }

/**
 * Finalizer of MediaMetadata.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void meta_free(JSRuntime* rt, void* p) {
    Metadata* m = p;
    free((char*)m->title.p);
    free((char*)m->artist.p);
    free((char*)m->album.p);
}

WEB_CLASS(MediaMetadata, .trace = meta_trace, .finalize = meta_free);

/**
 * Replace a string that is owned.
 * @param d (Str*)
 * @param s (Str)
 * @return (void)
 */
static void set_own(Str* d, Str s) {
    free((char*)d->p);
    *d = (Str){str_dupz(s), s.n};
}

/**
 * Make the frozen list of pictures out of a sequence of MediaImage.
 * @param w (WCall*)
 * @param v (const WVal*)
 * @return (JSValue)
 */
static JSValue images(WCall* w, const WVal* v) {
    JSValue l = js_array(w->cx, NULL, 0);
    for (u32 i = 0; v->has && i < v->seq.n; i++) {
        const WVal* d = v->seq.v[i].dict;
        JSValue o     = js_object(w->cx);
        js_set(w->cx, o, S("src"), web_str(w->w, d[WD_MediaImage_src].s));
        js_set(w->cx, o, S("sizes"), web_str(w->w, d[WD_MediaImage_sizes].s));
        js_set(w->cx, o, S("type"), web_str(w->w, d[WD_MediaImage_type].s));
        js_array_push(w->cx, l, web_frozen(w->w, o));
    }
    return web_frozen(w->w, l);
}

WEB_CTOR(MediaMetadata) {
    Metadata* m = web_obj_new_ctor(w, sizeof *m);
    if (!m)
        return JS_EXCEPTION;
    JSValue v     = SELF(m);
    const WVal* d = w->a[0].dict;
    set_own(&m->title, d ? d[WD_MediaMetadataInit_title].s : S(""));
    set_own(&m->artist, d ? d[WD_MediaMetadataInit_artist].s : S(""));
    set_own(&m->album, d ? d[WD_MediaMetadataInit_album].s : S(""));
    JSValue art = d ? images(w, &d[WD_MediaMetadataInit_artwork])
                    : web_frozen(w->w, js_array(w->cx, NULL, 0));
    m->artwork  = art;
    HOLD(v);
    return v;
}

#define META_TEXT(name)                                                                            \
    WEB_GET(MediaMetadata, name) { return web_str(w->w, META->name); }                             \
    WEB_SET(MediaMetadata, name) {                                                                 \
        set_own(&META->name, w->a[0].s);                                                           \
        if (w->w->page)                                                                            \
            page_media_changed(w->w->page);                                                        \
        return JS_UNDEFINED;                                                                       \
    }

// clang-format off
META_TEXT(title)
META_TEXT(artist)
META_TEXT(album)
// clang-format on

WEB_GET(MediaMetadata, artwork) { return META->artwork; }

WEB_SET(MediaMetadata, artwork) {
    META->artwork = w->a[0].v;
    return JS_UNDEFINED;
}

/**
 * Run the handler that the page has set for an action; false when it has none.
 * @param w (Web*)
 * @param action (int) WE_MediaSessionAction_
 * @param name (const char*) of it
 * @param key (const char*) of a number that goes with it, or NULL
 * @param v (f64) that number
 * @return (bool)
 */
static bool act(Web* w, int action, const char* name, const char* key, f64 v) {
    AvSession* s = w->session;
    if (!s || !s->handlers[action])
        return false;
    JSValue d = js_object(w->cx);
    js_set(w->cx, d, S("action"), web_str(w, str_c(name)));
    if (key)
        js_set(w->cx, d, str_c(key), js_number(v));
    web_call_report(w, s->handlers[action], JS_UNDEFINED, 1, &d);
    HOLD(d);
    return true;
}

typedef struct PipWindow {
    WebTarget t;
    int w, h;
} PipWindow;

/**
 * GC trace hook of PictureInPictureWindow.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void pip_trace(JSTracer* t, void* p) { web_listeners_trace(t, &((PipWindow*)p)->t.ls); }

/**
 * Finalizer of PictureInPictureWindow.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void pip_free(JSRuntime* rt, void* p) { web_listeners_free(&((PipWindow*)p)->t.ls); }

WEB_CLASS(PictureInPictureWindow, .trace = pip_trace, .finalize = pip_free);

WEB_GET(PictureInPictureWindow, width) { return js_int(((PipWindow*)w->self)->w); }

WEB_GET(PictureInPictureWindow, height) { return js_int(((PipWindow*)w->self)->h); }

WEB_CTOR(PictureInPictureEvent) { return web_event_constructor(w); }

/**
 * Tell whether a video may be shown in the small window.
 * @param m (Media*)
 * @return (bool)
 */
bool av_pip_allowed(Media* m) {
    const Element* e = av_el(m);
    return e && e->tag == T_video && m->pictures && m->ready >= HAVE_METADATA && m->w->page &&
           !el_has(e, ATOM("disablepictureinpicture"));
}

/**
 * Task: fire enterpictureinpicture or leavepictureinpicture.
 * @param w (Web*)
 * @param data (JSValue) the element and the window
 * @param ud (void*) type of the event
 * @return (void)
 */
static void pip_event(Web* w, JSValue data, void* ud) {
    WebEvent* ev =
        web_event_new(w, WI_PictureInPictureEvent, str_c(ud), (EventInit){.bubbles = true});
    web_event_set(ev, "pictureInPictureWindow", js_get_index(w->cx, data, 1));
    web_dispatch(w, js_get_index(w->cx, data, 0), ev);
}

/**
 * Queue one of these events.
 * @param m (Media*)
 * @param type (const char*)
 * @return (void)
 */
static void pip_soon(Media* m, const char* type) {
    JSValue pair[] = {m->el, m->pip};
    web_post_task(m->w, pip_event, js_array(m->w->cx, pair, 2), (void*)(uintptr_t)type, 0);
}

/**
 * Show a video in the small window; another one of this window goes back to its place.
 * @param m (Media*)
 * @return (void)
 */
static void pip_enter(Media* m) {
    if (js_is_object(m->pip))
        return;
    for (Media* o = m->w->avs; o; o = o->next)
        av_pip_leave(o);
    PipWindow* p = web_obj_new(m->w, WI_PictureInPictureWindow, sizeof *p);
    m->pip       = SELF(p);
    p->w         = 360;
    p->h         = m->w_now > 0 ? 360 * m->h_now / m->w_now : 202;
    pip_soon(m, "enterpictureinpicture");
    av_hold(m);
    av_pip_frame(m);
    av_changed(m);
    av_poke(m, 0);
    page_canvas_changed(m->w->page, av_el(m));
}

/**
 * Take a video back into its page.
 * @param m (Media*)
 * @return (void)
 */
void av_pip_leave(Media* m) {
    if (!js_is_object(m->pip))
        return;
    Element* e = av_el(m);
    pip_soon(m, "leavepictureinpicture");
    m->pip = JS_NULL;
    if (m->w->page && e) {
        page_pip(m->w->page, e, NULL);
        page_canvas_changed(m->w->page, e);
    }
    av_hold(m);
    av_changed(m);
    av_poke(m, 0);
}

/**
 * Give the picture of now to the small window.
 * @param m (Media*)
 * @return (void)
 */
void av_pip_frame(Media* m) {
    if (m->frame && m->w->page)
        page_pip(m->w->page, av_el(m), m->frame);
}

WEB_GET(Document, pictureInPictureEnabled) {
    Page* p = web_of_node(NODE)->page;
    return js_bool(p && page_feature_open(p, S("picture-in-picture")));
}

WEB_GET(HTMLVideoElement, disablePictureInPicture) {
    return js_bool(el_has(ELEM, ATOM("disablepictureinpicture")));
}

WEB_SET(HTMLVideoElement, disablePictureInPicture) {
    if (w->a[0].b) {
        el_set(ELEM, ATOM("disablepictureinpicture"), S(""));
        av_pip_leave(MEDIA);
    } else
        el_remove_attr(ELEM, ATOM("disablepictureinpicture"));
    return JS_UNDEFINED;
}

/**
 * Return the video of a window that is in the small window, as an object of script, or null.
 * @param w (const Web*)
 * @return (JSValue)
 */
static JSValue pip_now(const Web* w) {
    for (const Media* m = w->avs; m; m = m->next)
        if (js_is_object(m->pip))
            return m->el;
    return JS_NULL;
}

WEB_GET(DocumentOrShadowRoot, pictureInPictureElement) { return pip_now(web_of_node(NODE)); }

WEB_OP(HTMLVideoElement, requestPictureInPicture) {
    Media* m   = MEDIA;
    Page* page = m->w->page;
    if (!page)
        return web_fail(w, "NotSupportedError", "Picture-in-Picture is not available.");
    if (!page_feature_open(page, S("picture-in-picture")))
        return web_fail(w, "SecurityError",
                        "The page's Permissions Policy does not allow Picture-in-Picture here.");
    if (el_has(ELEM, ATOM("disablepictureinpicture")))
        return web_fail(w, "InvalidStateError",
                        "\"disablePictureInPicture\" attribute is present.");
    if (m->ready < HAVE_METADATA)
        return web_fail(w, "InvalidStateError",
                        "Metadata for the video element are not loaded "
                        "yet.");
    if (!m->pictures)
        return web_fail(w, "InvalidStateError", "The video element has no video track.");
    if (js_is_null(pip_now(m->w)) && now_ms() - page_last_activation(page) > RECENT_MS)
        return web_fail(w, "NotAllowedError",
                        "Must be handling a user gesture if there isn't already an element in "
                        "Picture-in-Picture.");
    pip_enter(m);
    return web_resolved(w->w, m->pip);
}

WEB_OP(Document, exitPictureInPicture) {
    for (Media* m = web_of_node(NODE)->avs; m; m = m->next)
        if (js_is_object(m->pip)) {
            av_pip_leave(m);
            return web_resolved(w->w, JS_UNDEFINED);
        }
    return web_fail(w, "InvalidStateError",
                    "There is no Picture-in-Picture element in this "
                    "document.");
}

/**
 * The user has changed the size of the small window: the page hears of it.
 * @param e (Element*)
 * @param width (int) CSS px
 * @param height (int)
 * @return (void)
 */
void web_av_pip_size(Element* e, int width, int height) {
    Media* m = av_peek(e);
    if (!m || !js_is_object(m->pip))
        return;
    PipWindow* p = OP(m->pip);
    if (p->w == width && p->h == height)
        return;
    p->w = width;
    p->h = height;
    web_post_task(m->w, av_tell, m->pip, (void*)(uintptr_t)"resize", 0);
}

/**
 * Something that is shown about a player has changed.
 * @param m (Media*)
 * @return (void)
 */
void av_changed(Media* m) {
    Element* e = av_el(m);
    if (!m->w->page || m->w->dead)
        return;
    page_media_changed(m->w->page);
    if (e && e->n.in_document)
        page_canvas_changed(m->w->page, e);
}

/**
 * Add what the page has said about what it plays.
 * @param w (const Web*)
 * @param out (AvInfo*)
 * @return (void)
 */
void av_session_info(const Web* w, AvInfo* out) {
    const AvSession* s = w->session;
    if (!s)
        return;
    const Metadata* d = web_unwrap(s->metadata, WI_MediaMetadata);
    if (d) {
        out->title  = d->title;
        out->artist = d->artist;
        out->album  = d->album;
    }
    out->next     = s->handlers[WE_MediaSessionAction_nexttrack] != 0;
    out->previous = s->handlers[WE_MediaSessionAction_previoustrack] != 0;
}

/**
 * Say all that controls show about an element; false when there is nothing to play in it.
 * @param e (Element*)
 * @param out (AvInfo*)
 * @return (bool)
 */
bool web_av_info(Element* e, AvInfo* out) {
    Media* m = av_peek(e);
    if (!m || (m->network == NET_EMPTY && !m->picking))
        return false;
    MediaState s = {0};
    if (m->p)
        media_player_state(m->p, &s);
    const bool playing = !m->paused && !m->ended, broken = !js_is_null(m->error),
               sourceless = m->network == NET_NO_SOURCE && !m->picking && !js_is_object(m->source);

    *out            = (AvInfo){.video    = m->pictures && !m->live,
                               .audio    = m->sounds,
                               .paused   = m->paused,
                               .ended    = m->ended,
                               .waiting  = !m->paused && m->ready < HAVE_FUTURE && !broken,
                               .muted    = m->muted,
                               .failed   = broken || sourceless,
                               .again    = (broken && !isnan(m->stopped)) || av_lost(m),
                               .locked   = m->locked,
                               .started  = m->started,
                               .audible  = playing && m->sounds && !m->muted && m->volume > 0,
                               .pip      = js_is_object(m->pip),
                               .may_pip  = av_pip_allowed(m),
                               .live     = m->duration == INFINITY && !m->unsaid,
                               .loop     = el_has(e, A_loop),
                               .time     = av_time(m),
                               .duration = m->duration,
                               .volume   = m->volume,
                               .rate     = m->rate,
                               .w        = m->w_now,
                               .h        = m->h_now};
    MediaSpans have = {0};
    if (m->hls)
        av_hls_spans(m->hls, &have);
    else if (m->file)
        av_file_spans(m, &have);
    else
        av_source_spans(m, &have);
    const MediaSpan* at = media_spans_at(&have, out->time);
    out->buffered       = at ? at->to : out->time;
    vec_free(&have);
    out->captions = (u8)av_captions(m->w, e, false);
    av_session_info(m->w, out);
    return true;
}

/**
 * Play or pause, for the user.
 * @param m (Media*)
 * @param what (AvDo) AV_TOGGLE, AV_PLAY or AV_PAUSE
 * @return (void)
 */
static void play_or_pause(Media* m, AvDo what) {
    if (what == AV_PAUSE || (what == AV_TOGGLE && !m->paused && isnan(m->stopped) &&
                             js_is_null(m->error) && !av_lost(m)))
        av_pause(m);
    else
        av_start(m);
}

/**
 * Return the window that an element plays in, or NULL.
 * @param e (Element*)
 * @return (Web*)
 */
Web* web_av_owner(Element* e) {
    const Media* m = av_peek(e);
    return m && !m->w->dead ? m->w : NULL;
}

/**
 * Give what a media key asks for to the handler that the page has set for it.
 * @param w (Web*)
 * @param what (AvDo*) a toggle becomes play or pause where the page has set either
 * @param v (f64) seconds of AV_SEEK and AV_SKIP
 * @param paused (bool) what a toggle goes by, unless the page says otherwise
 * @return (bool) false: it has none for this, so the player is to do *what
 */
bool web_session_key(Web* w, AvDo* what, f64 v, bool paused) {
    const AvSession* s = w->session;
    if (!s || w->dead)
        return false;
    if (s->state)
        paused = s->state == WE_MediaSessionPlaybackState_paused;
    AvDo todo = *what;
    if (todo == AV_TOGGLE) {
        todo = paused ? AV_PLAY : AV_PAUSE;
        if (s->handlers[WE_MediaSessionAction_play] || s->handlers[WE_MediaSessionAction_pause])
            *what = todo;
    }
    int action;
    const char *name, *key = NULL;
#define ACTION(x) action = WE_MediaSessionAction_##x, name = #x
    switch ((int)todo) {
    case AV_PLAY:
        ACTION(play);
        break;
    case AV_PAUSE:
        ACTION(pause);
        break;
    case AV_STOP:
        ACTION(stop);
        break;
    case AV_NEXT:
        ACTION(nexttrack);
        break;
    case AV_PREVIOUS:
        ACTION(previoustrack);
        break;
    case AV_SEEK:
        ACTION(seekto);
        key = "seekTime";
        break;
    case AV_SKIP:
        if (v < 0)
            ACTION(seekbackward);
        else
            ACTION(seekforward);
        key = "seekOffset";
        v   = fabs(v);
        break;
    default:
        return false;
    }
#undef ACTION
    JSValue hold = js_global(w->cx);
    web_enter(w);
    const bool did = act(w, action, name, key, v);
    web_leave(w);
    HOLD(hold);
    return did;
}

/**
 * Set the rate, or pause when it is asked to stand still.
 * @param m (Media*)
 * @param v (f64)
 * @return (void)
 */
static void do_rate(Media* m, f64 v) {
    if (v == 0)
        av_pause(m);
    else
        av_rate(m, v);
}

/**
 * Turn looping of the element on or off.
 * @param m (Media*)
 * @param v (f64)
 * @return (void)
 */
static void do_loop(Media* m, f64 v) {
    Element* el = av_el(m);
    if (v > 0)
        el_set(el, A_loop, S(""));
    else
        el_remove_attr(el, A_loop);
    av_changed(m);
}

/**
 * Enter or leave the small window as asked.
 * @param m (Media*)
 * @param v (f64) below 0: the other state
 * @return (void)
 */
static void do_pip(Media* m, f64 v) {
    const bool on = js_is_object(m->pip), want = v < 0 ? !on : v > 0;
    if (want && !on && av_pip_allowed(m))
        pip_enter(m);
    else if (!want)
        av_pip_leave(m);
}

/**
 * Let a player do what the user has asked for.
 * @param e (Element*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void web_av_do(Element* e, AvDo what, f64 v) {
    Media* m = av_peek(e);
    if (!m || m->w->dead)
        return;
    Web* w       = m->w;
    JSValue hold = m->s.self;
    m->user      = true;
    web_enter(w);
    switch (what) {
    case AV_TOGGLE:
    case AV_PLAY:
    case AV_PAUSE:
        play_or_pause(m, what);
        break;
    case AV_SEEK:
        av_seek(m, v);
        break;
    case AV_SKIP:
        av_seek(m, av_time(m) + v);
        break;
    case AV_VOLUME:
        av_volume(m, CLAMP(v, 0, 1), false);
        break;
    case AV_RATE:
        do_rate(m, v);
        break;
    case AV_LOOP:
        do_loop(m, v);
        break;
    case AV_MUTE:
        av_volume(m, m->volume > 0 ? m->volume : 0.5, v < 0 ? !m->muted : v > 0);
        break;
    case AV_PIP:
        do_pip(m, v);
        break;
    case AV_FULLSCREEN:
        web_fullscreen_toggle(w, e);
        break;
    case AV_NEXT:
        act(w, WE_MediaSessionAction_nexttrack, "nexttrack", NULL, 0);
        break;
    case AV_PREVIOUS:
        act(w, WE_MediaSessionAction_previoustrack, "previoustrack", NULL, 0);
        break;
    case AV_CAPTIONS:
        av_captions(w, e, true);
        av_changed(m);
        break;
    case AV_STOP:
        av_pause(m);
        break;
    case AV_BY_KEY:
        break;
    }
    web_leave(w);
    HOLD(hold);
}

/**
 * An element was painted.
 * @param e (Element*)
 * @param w (int) device px
 * @param h (int)
 * @return (void)
 */
void web_av_painted(Element* e, int w, int h) {
    Media* m = av_peek(e);
    if (!m || !m->p || !m->pictures || m->w->dead)
        return;
    if (!m->seen)
        av_poke(m, 0);
    const Surface* s = m->frame ? m->frame->s : NULL;
    const bool grown = s && w > s->w + s->w / 4 && s->w < m->frame->w && w != m->painted;
    if (!grown || !(m->paused || m->ended) || m->seeking)
        return;
    m->painted = w;
    media_player_view(m->p, true, w, h);
    media_player_seek(m->p, m->frame->pts);
    av_poke(m, 0);
}

/**
 * Tell whether an element of a window has a player.
 * @param w (const Web*)
 * @param e (const Element*) only compared: it may be gone
 * @return (bool)
 */
bool web_av_has(const Web* w, const Element* e) {
    for (const Media* m = w->avs; m; m = m->next)
        if (js_is_live(w->rt->rt, m->s.self) && av_el(m) == e)
            return true;
    return false;
}

/**
 * Tell whether anything was ever loaded for playing in a window.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_av_any(const Web* w) { return w->avs != NULL; }

/**
 * Return what plays in a window, else what played last and could go on; NULL when nothing did.
 * @param w (Web*)
 * @return (Element*)
 */
Element* web_av_current(Web* w) {
    const Media* best = NULL;
    int rank          = 0;
    for (Media* m = w->avs; m; m = m->next) {
        if (!m->p || !m->started || !js_is_null(m->error) || !js_is_live(w->rt->rt, m->s.self))
            continue;
        const bool loud  = m->sounds && !m->muted && m->volume > 0;
        const bool going = !m->paused && !m->ended;
        const int r      = js_is_object(m->pip)           ? 4
                           : !loud                        ? going && av_pip_allowed(m)
                           : going                        ? 3
                           : !m->ended && m->duration > 5 ? 2
                                                          : 0;
        if (r > rank || (r && r == rank && m->last_play > best->last_play)) {
            best = m;
            rank = r;
        }
    }
    return best ? av_el(best) : NULL;
}

/**
 * Tell whether something plays in a window that is heard, or seen above other windows: its timers
 * keep their pace, and it is not put to sleep.
 * @param w (Web*)
 * @return (bool)
 */
bool web_av_live(Web* w) {
    for (const Media* m = w->avs; m; m = m->next)
        if (m->p && ((!m->paused && !m->ended && m->sounds && !m->muted && m->volume > 0) ||
                     js_is_object(m->pip)))
            return true;
    return web_audio_loud(w);
}
