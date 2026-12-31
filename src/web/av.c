#include "av.h"

#define TIME_EVENT_MS 250

static const char media_key;

/**
 * Make what other threads tell a player its news by.
 * @param w (Web*)
 * @param m (Media*)
 * @return (AvLink*)
 */
AvLink* av_link(Web* w, Media* m) {
    AvLink* l = xcalloc(1, sizeof *l);
    *l        = (AvLink){.refs = 1, .in = web_inbox_ref(web_inbox(w)), .m = m};
    return l;
}

/**
 * Give a reference back.
 * @param link (void*)
 * @return (void)
 */
void av_link_unref(void* link) {
    AvLink* l = link;
    if (!l || __atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL))
        return;
    web_inbox_unref(l->in);
    free(l);
}

/**
 * Handle news on the thread of the window.
 * @param w (Web*)
 * @param data (void*) the AvLink
 * @return (void)
 */
static void on_news(Web* w, void* data) {
    AvLink* l = data;
    __atomic_store_n(&l->queued, 0, __ATOMIC_SEQ_CST);
    if (l->m && l->m->w == w && js_is_live(w->rt->rt, l->m->s.self)) {
        JSValue hold = l->m->s.self;
        av_update(l->m);
        HOLD(hold);
    }
    av_link_unref(l);
}

/**
 * Say that there is news; once is enough until it was handled.
 * @param link (void*)
 * @return (void)
 */
void av_link_news(void* link) {
    AvLink* l = link;
    if (__atomic_exchange_n(&l->queued, 1, __ATOMIC_SEQ_CST))
        return;
    __atomic_add_fetch(&l->refs, 1, __ATOMIC_ACQ_REL);
    web_inbox_post(l->in, 0, on_news, av_link_unref, l);
}

typedef struct MediaErr {
    WebObj o;
    int code;
    Str msg;
} MediaErr;

WEB_CLASS(MediaError, .trace = NULL);

WEB_GET(MediaError, code) { return js_int(((MediaErr*)w->self)->code); }

WEB_GET(MediaError, message) { return web_str(w->w, ((MediaErr*)w->self)->msg); }

typedef struct Ranges {
    WebObj o;
    MediaSpans s;
} Ranges;

/**
 * Finalizer of TimeRanges.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void ranges_free(JSRuntime* rt, void* p) { vec_free(&((Ranges*)p)->s); }

WEB_CLASS(TimeRanges, .finalize = ranges_free);

/**
 * Make a TimeRanges object.
 * @param w (Web*)
 * @param s (const MediaSpans*)
 * @return (JSValue)
 */
JSValue av_ranges(Web* w, const MediaSpans* s) {
    Ranges* r = web_obj_new(w, WI_TimeRanges, sizeof *r);
    for (size_t i = 0; i < s->n; i++)
        vec_push(&r->s, s->p[i]);
    return r->o.self;
}

/**
 * Return one end of a range, or throw.
 * @param w (WCall*)
 * @param end (bool)
 * @return (JSValue)
 */
static JSValue range_end(WCall* w, bool end) {
    const Ranges* r = w->self;
    const u32 i     = w->a[0].u;
    if (i >= r->s.n)
        return web_fail(w, "IndexSizeError",
                        "The index provided (%u) is greater than or equal to the maximum bound "
                        "(%u).",
                        i, (u32)r->s.n);
    return js_number(end ? r->s.p[i].to : r->s.p[i].from);
}

WEB_GET(TimeRanges, length) { return js_number((f64)((Ranges*)w->self)->s.n); }

WEB_OP(TimeRanges, start) { return range_end(w, false); }

WEB_OP(TimeRanges, end) { return range_end(w, true); }

/**
 * GC trace hook of the media state.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void media_trace(JSTracer* t, void* p) {
    Media* m = p;
    js_trace(t, m->el);
    js_trace(t, m->error);
    js_trace(t, m->src_object);
    js_trace(t, m->plays);
    js_trace(t, m->source);
    js_trace(t, m->cand);
    js_trace(t, m->pip);
    for (size_t i = 0; i < m->calls.n; i++)
        js_trace(t, m->calls.p[i].fn);
}

/**
 * Take a player off the list of its window.
 * @param m (Media*)
 * @return (void)
 */
static void unlist(Media* m) {
    if (!m->spot)
        return;
    *m->spot = m->next;
    if (m->next)
        m->next->spot = m->spot;
    m->spot = NULL;
}

/**
 * Finalizer of the media state.
 * @param p (void*)
 * @return (void)
 */
static void media_free(void* p) {
    Media* m = p;
    unlist(m);
    m->source = JS_NULL;
    av_close(m);
    if (m->link)
        m->link->m = NULL;
    av_link_unref(m->link);
    media_tap_unref(m->tap);
    vec_free(&m->played);
    vec_free(&m->calls);
    free((char*)m->src.p);
}

/**
 * Return the media state of an element, or NULL when it has none yet.
 * @param e (Element*)
 * @return (Media*)
 */
Media* av_peek(Element* e) {
    NodeX* x = nodex_get(&e->n);
    if (x)
        for (size_t i = 0; i < x->same.n; i++)
            if (x->same.p[i].key == &media_key)
                return OP(x->same.p[i].v);
    return NULL;
}

/**
 * Return the media state of an element, created on first use.
 * @param w (Web*) the window, or a world over its document
 * @param e (Element*)
 * @return (Media*)
 */
Media* av_of(Web* w, Element* e) {
    Media* m = av_peek(e);
    if (m)
        return m;
    WebRT* rt = w->rt;
    Web* was  = web_world_set(rt, NULL);
    Web* home = web_home_of(&e->n);
    w         = home ? home : w;
    m         = web_state_new(w, sizeof *m, media_trace, media_free);
    JSValue v = m->s.self;
    m->w      = w;
    m->paused = m->pitch = m->autoplaying = true;
    m->volume = m->rate = m->def_rate = 1;
    m->duration                       = NAN;
    m->play_from                      = NAN;
    m->stopped                        = NAN;
    m->muted                          = el_has(e, A_muted);
    m->error = m->src_object = m->source = m->pip = m->cand = JS_NULL;
    m->el                                                   = web_wrap_node(w, &e->n);
    m->link                                                 = av_link(w, m);
    m->next                                                 = w->avs;
    m->spot                                                 = &w->avs;
    if (m->next)
        m->next->spot = &m->next;
    w->avs                       = m;
    *web_state(w, e, &media_key) = v;
    HOLD(v);
    rt->world = was;
    return m;
}

/**
 * Return the element of a player; NULL when it went with the document it was moved to.
 * @param m (const Media*)
 * @return (Element*)
 */
Element* av_el(const Media* m) { return (Element*)web_unwrap_node(m->el); }

/**
 * Tell whether n is a video or audio element.
 * @param n (const Node*)
 * @return (bool)
 */
static bool is_media(const Node* n) { return el_is(n, T_video) || el_is(n, T_audio); }

/**
 * Task: fire the event named by ud at an element.
 * @param w (Web*)
 * @param el (JSValue)
 * @param ud (void*)
 * @return (void)
 */
void av_tell(Web* w, JSValue el, void* ud) { web_fire(w, el, str_c(ud), (EventInit){0}); }

/**
 * Queue a task that fires an event at the element of a player.
 * @param m (Media*)
 * @param type (const char*) a static string
 * @return (void)
 */
void av_soon(Media* m, const char* type) {
    web_post_task(m->w, av_tell, m->el, (void*)(uintptr_t)type, 0);
}

/**
 * Reject every pending play() promise, or resolve them.
 * @param m (Media*)
 * @param name (const char*) DOMException name; NULL resolves
 * @param msg (const char*)
 * @return (void)
 */
static void settle_plays(Media* m, const char* name, const char* msg) {
    JSContext* cx = m->w->cx;
    JSValue l     = m->plays;
    m->plays      = 0;
    if (!l)
        return;
    JSValue err = name ? web_dom_exception(m->w, str_c(name), str_c(msg)) : JS_UNDEFINED;
    for (u32 i = 0, n = (u32)js_length(cx, l); i < n; i++) {
        if (name)
            js_reject(cx, js_get_index(cx, l, i), err);
        else
            js_resolve(cx, js_get_index(cx, l, i), JS_UNDEFINED);
    }
}

/**
 * The window goes away: stop, without a word to script.
 * @param op (WebOp*)
 * @return (void)
 */
static void media_kill(WebOp* op) {
    Media* m = (Media*)((char*)op - offsetof(Media, op));
    m->held  = false;
    av_close(m);
}

/**
 * Keep the element alive while it plays, loads or is about to, and only then.
 * @param m (Media*)
 * @return (void)
 */
void av_hold(Media* m) {
    const bool on = m->req || m->picking || m->seeking || js_is_object(m->pip) || m->hls ||
                    (!m->paused && !m->ended && m->network != NET_EMPTY && js_is_null(m->error));
    if (on == m->held)
        return;
    m->held = on;
    if (on)
        web_op_add(m->w, &m->op, m->s.self, media_kill);
    else
        web_op_remove(&m->op);
}

/**
 * Have the page forget the picture of an element that lives on in another document than its own:
 * the frame is about to be freed.
 * @param m (Media*)
 * @return (void)
 */
void av_blank(Media* m) {
    Element* e = av_el(m);
    if (e && m->frame && e->n.doc != m->w->doc)
        page_set_video(m->w->page, e, NULL, m->w_now, m->h_now);
}

/**
 * Stop all players of a window that ends.
 * @param w (Web*)
 * @return (void)
 */
void web_av_shutdown(Web* w) {
    const bool any = w->avs != NULL;
    av_source_shutdown(w);
    while (w->avs) {
        Media* m = w->avs;
        if (js_is_object(m->pip) && w->page)
            page_pip(w->page, av_el(m), NULL);
        av_blank(m);
        unlist(m);
        av_close(m);
    }
    if (any && w->page)
        page_media_changed(w->page);
}

/**
 * An element is about to be freed with the document it was moved to: what plays in it stops, and
 * the small window lets go of it.
 * @param rt (WebRT*)
 * @param e (Element*)
 * @return (void)
 */
void web_av_gone(WebRT* rt, Element* e) {
    for (size_t i = 0; i < rt->webs.n; i++)
        for (Media* m = rt->webs.p[i]->avs; m; m = m->next)
            if (js_is_live(rt->rt, m->s.self) && av_el(m) == e) {
                if (js_is_object(m->pip) && m->w->page)
                    page_pip(m->w->page, e, NULL);
                m->pip = JS_NULL;
                av_close(m);
                m->paused  = true;
                m->seeking = m->picking = false;
                av_hold(m);
                return;
            }
}

/**
 * Task: look at a player anew, if this was the last call for it.
 * @param w (Web*)
 * @param el (JSValue)
 * @param ud (void*) number of the call
 * @return (void)
 */
static void on_tick(Web* w, JSValue el, void* ud) {
    Element* e = (Element*)web_unwrap_node(el);
    Media* m   = e ? av_peek(e) : NULL;
    if (m && m->w == w && m->tick == (u32)(uintptr_t)ud)
        av_update(m);
}

/**
 * Have a player looked at after some time, and not at the time asked for before.
 * @param m (Media*)
 * @param ms (f64)
 * @return (void)
 */
void av_poke(Media* m, f64 ms) {
    web_post_task(m->w, on_tick, m->el, (void*)(uintptr_t)++m->tick, ms);
}

/**
 * Have the players in a subtree that was taken out looked at: they stop, unless they come back.
 * @param w (Web*)
 * @param root (Node*)
 * @return (void)
 */
void web_av_removed(Web* w, Node* root) {
    for (Node* n = root; n; n = node_walk(n, root, true)) {
        Media* m = el_is(n, T_video) || el_is(n, T_audio) ? av_peek((Element*)n) : NULL;
        if (m && m->w == w)
            av_poke(m, 0);
    }
}

static bool g_unasked;

/**
 * Let pages make sounds although the user has not done anything in them, for tests.
 * @param on (bool)
 * @return (void)
 */
void web_sound_unasked(bool on) { g_unasked = on; }

/**
 * Tell whether the user has done something in this page, so that it may make sounds.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_may_sound(const Web* w) {
    return w->page && (g_unasked || page_last_activation(w->page) != 0);
}

/**
 * Tell whether an element may make sounds.
 * @param m (const Media*)
 * @return (bool)
 */
bool av_may_sound(const Media* m) { return m->user || web_may_sound(m->w); }

/**
 * Tell whether starting now would make a sound that nobody asked for.
 * @param m (const Media*)
 * @return (bool)
 */
static bool refused(const Media* m) {
    if (m->muted || m->volume <= 0 || av_may_sound(m) || av_live_quiet(m))
        return false;
    return m->ready < HAVE_METADATA || m->sounds;
}

/**
 * Return the position of playback.
 * @param m (Media*)
 * @return (f64)
 */
f64 av_time(Media* m) {
    if (m->live)
        return m->live_from > 0 ? (now_ms() - m->live_from) / 1000 : 0;
    if (!m->p)
        return m->start;
    MediaState s;
    media_player_state(m->p, &s);
    return isfinite(m->duration) ? MIN(s.time, m->duration) : s.time;
}

/**
 * Note what has been played since the last time.
 * @param m (Media*)
 * @param t (f64) position
 * @param on (bool) it goes on from here
 * @return (void)
 */
static void note_played(Media* m, f64 t, bool on) {
    if (!isnan(m->play_from) && t > m->play_from)
        media_spans_add(&m->played, m->play_from, t, 0.01);
    m->play_from = on ? t : NAN;
}

/**
 * Give the player the volume that counts.
 * @param m (Media*)
 * @return (void)
 */
static void apply_volume(Media* m) {
    av_live_steer(m);
    if (m->p)
        media_player_volume(m->p, m->muted ? 0 : m->volume);
}

/**
 * Change the length, with the event.
 * @param m (Media*)
 * @param duration (f64)
 * @return (void)
 */
void av_duration(Media* m, f64 duration) {
    if (duration == m->duration || (isnan(duration) && isnan(m->duration)))
        return;
    m->duration = duration;
    if (m->p)
        media_player_length(m->p, duration);
    if (m->ready >= HAVE_METADATA)
        av_soon(m, "durationchange");
}

/**
 * Go to another position.
 * @param m (Media*)
 * @param t (f64)
 * @return (void)
 */
void av_seek(Media* m, f64 t) {
    if (!m->p) {
        m->start = MAX(t, 0);
        return;
    }
    if (isnan(t))
        return;
    t = CLAMP(t, 0, isnan(m->duration) ? INFINITY : m->duration);
    note_played(m, av_time(m), false);
    m->seeking = true;
    m->ended   = false;
    m->delayed = false;
    media_player_seek(m->p, t);
    if (m->ready > HAVE_METADATA) {
        const bool going = m->ready >= HAVE_FUTURE && !m->paused;
        m->ready         = HAVE_METADATA;
        if (going)
            av_soon(m, "waiting");
    }
    av_soon(m, "seeking");
    av_soon(m, "timeupdate");
    av_hold(m);
    av_poke(m, 0);
}

/**
 * It plays now, or goes on after a wait: say so to those who called play().
 * @param m (Media*)
 * @return (void)
 */
static void playing(Media* m) {
    av_soon(m, "playing");
    m->started   = true;
    m->last_play = now_ms();
    settle_plays(m, NULL, NULL);
    note_played(m, av_time(m), true);
}

/**
 * Let it play; the caller has checked that it may.
 * @param m (Media*)
 * @return (void)
 */
void av_play(Media* m) {
    m->autoplaying = false;
    m->delayed     = false;
    if (m->ended)
        av_seek(m, 0);
    if (!m->paused)
        return;
    m->paused = false;
    av_soon(m, "play");
    if (m->ready <= HAVE_CURRENT)
        av_soon(m, "waiting");
    else
        playing(m);
    if (m->p)
        media_player_play(m->p, true);
    av_live_steer(m);
    av_changed(m);
    av_hold(m);
    av_poke(m, 0);
}

/**
 * Let it stand still.
 * @param m (Media*)
 * @return (void)
 */
void av_pause(Media* m) {
    m->autoplaying = false;
    if (m->paused)
        return;
    m->paused = true;
    if (m->p)
        media_player_play(m->p, false);
    av_live_steer(m);
    note_played(m, av_time(m), false);
    av_soon(m, "timeupdate");
    av_soon(m, "pause");
    settle_plays(m, "AbortError", "The play() request was interrupted by a call to pause().");
    av_changed(m);
    av_hold(m);
    av_poke(m, 0);
}

/**
 * Move to another readyState, with the events that belong to the way there.
 * @param m (Media*)
 * @param to (int)
 * @return (void)
 */
void av_ready(Media* m, int to) {
    const int was = m->ready;
    if (to == was)
        return;
    m->ready = (u8)to;
    if (to >= HAVE_CURRENT && !m->loaded) {
        m->loaded = true;
        av_soon(m, "loadeddata");
    }
    if (was >= HAVE_FUTURE && to < HAVE_FUTURE && !m->paused && !m->ended && !m->seeking) {
        av_soon(m, "timeupdate");
        av_soon(m, "waiting");
    }
    if (to >= HAVE_FUTURE && was < HAVE_FUTURE) {
        av_soon(m, "canplay");
        if (!m->paused)
            playing(m);
    }
    if (to < HAVE_ENOUGH || was == HAVE_ENOUGH)
        return;
    av_soon(m, "canplaythrough");
    Element* e = av_el(m);
    if (e && m->autoplaying && m->paused && el_has(e, A_autoplay) && !refused(m)) {
        av_play(m);
        m->autoplaying = true;
    }
}

/**
 * Return the readyState that belongs to the state of the player.
 * @param m (Media*)
 * @param s (const MediaState*)
 * @return (int)
 */
static int ready_for(Media* m, const MediaState* s) {
    if (!s->ready || s->seeking)
        return HAVE_METADATA;
    if (s->waiting)
        return HAVE_CURRENT;
    if (m->file || s->ended)
        return HAVE_ENOUGH;
    MediaSpans have = {0};
    if (m->hls)
        av_hls_spans(m->hls, &have);
    else
        av_source_spans(m, &have);
    const MediaSpan* at = media_spans_at(&have, s->time);
    if (!at && have.n && have.p[0].from > s->time && have.p[0].from - s->time < MEDIA_START_GAP)
        at = have.p;
    const f64 left = at ? at->to - s->time : 0;
    const bool all = at && at->to >= m->duration - 0.2;
    vec_free(&have);
    return all || left > 1 ? HAVE_ENOUGH : left > 0.1 ? HAVE_FUTURE : HAVE_CURRENT;
}

/**
 * The end is reached: from the start again, or that was it.
 * @param m (Media*)
 * @param e (Element*)
 * @param t (f64) position
 * @return (void)
 */
static void at_end(Media* m, Element* e, f64 t) {
    if (!isfinite(m->duration) && !js_is_object(m->source))
        av_duration(m, t);
    if (el_has(e, A_loop) && !m->paused) {
        av_seek(m, 0);
        return;
    }
    note_played(m, t, false);
    m->ended = true;
    av_soon(m, "timeupdate");
    if (!m->paused) {
        m->paused = true;
        media_player_play(m->p, false);
        av_soon(m, "pause");
        settle_plays(m, "AbortError",
                     "The play() request was interrupted because the media ended.");
    }
    av_soon(m, "ended");
    av_changed(m);
}

/**
 * Pause an element that was taken out of its document and has not come back.
 * @param m (Media*)
 * @param e (const Element*)
 * @return (void)
 */
static void check_place(Media* m, const Element* e) {
    if (m->was_in && !e->n.in_document) {
        av_pause(m);
        av_pip_leave(m);
    }
    m->was_in = e->n.in_document;
}

/**
 * Look at the state of the player and turn what has changed into events; then say when to look
 * again.
 * @param m (Media*)
 * @return (void)
 */
void av_update(Media* m) {
    Element* e = av_el(m);
    if (!e)
        return;
    check_place(m, e);
    av_steer(m);
    if (m->live)
        av_live_update(m);
    if (!m->p) {
        av_hold(m);
        return;
    }
    MediaState s;
    media_player_state(m->p, &s);
    if (s.failed) {
        av_fail(m, ERR_DECODE, "PIPELINE_ERROR_DECODE: the media could not be decoded.");
        return;
    }
    if (m->seeking && s.ready && !s.seeking) {
        m->seeking = false;
        av_soon(m, "timeupdate");
        av_soon(m, "seeked");
    }
    av_ready(m, ready_for(m, &s));
    if (s.ended && !m->ended && !m->seeking)
        at_end(m, e, s.time);
    const f64 now  = now_ms();
    const bool run = !m->paused && !m->ended && m->ready >= HAVE_FUTURE;
    if (run && now - m->told >= TIME_EVENT_MS - 5) {
        m->told = now;
        av_soon(m, "timeupdate");
        note_played(m, s.time, true);
        if (el_has(e, A_controls) && m->w->page)
            page_canvas_changed(m->w->page, e);
    }
    av_tracks_tick(m->w, e, s.time);
    av_show(m);
    av_hold(m);
}

/**
 * Tell whoever asked with requestVideoFrameCallback about the picture that is shown now.
 * @param m (Media*)
 * @return (void)
 */
static void frame_calls(Media* m) {
    if (!m->calls.n)
        return;
    Web* w        = m->w;
    JSContext* cx = w->cx;
    JSValue fns = js_array(cx, NULL, 0), info = js_object(cx);
    for (size_t i = 0; i < m->calls.n; i++)
        js_array_push(cx, fns, m->calls.p[i].fn);
    m->calls.n    = 0;
    const f64 now = now_ms() - w->time_origin;
    js_set(cx, info, S("presentationTime"), js_number(now));
    js_set(cx, info, S("expectedDisplayTime"), js_number(now + 16));
    js_set(cx, info, S("width"), js_number(m->frame->w));
    js_set(cx, info, S("height"), js_number(m->frame->h));
    js_set(cx, info, S("mediaTime"), js_number(m->frame->pts));
    js_set(cx, info, S("presentedFrames"), js_number(m->presented));
    JSValue argv[] = {js_number(now), info};
    for (u32 i = 0, n = (u32)js_length(cx, fns); i < n && !w->dead; i++)
        web_call_report(w, js_get_index(cx, fns, i), JS_UNDEFINED, 2, argv);
    HOLD(info);
    HOLD(fns);
}

/**
 * Take over the size that a video says it has.
 * @param m (Media*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void av_size(Media* m, int w, int h) {
    if (w < 1 || h < 1 || (w == m->w_now && h == m->h_now))
        return;
    m->w_now   = w;
    m->h_now   = h;
    Element* e = av_el(m);
    if (e && m->w->page)
        page_set_video(m->w->page, e, m->frame, w, h);
    av_soon(m, "resize");
}

/**
 * Show another picture.
 * @param m (Media*) in a page
 * @param f (MediaFrame*) takes the reference
 * @return (void)
 */
void av_frame(Media* m, MediaFrame* f) {
    MediaFrame* old = m->frame;
    m->frame        = f;
    m->presented++;
    av_size(m, f->w, f->h);
    page_set_video(m->w->page, av_el(m), f, f->w, f->h);
    media_frame_unref(old);
    if (js_is_object(m->pip))
        av_pip_frame(m);
    frame_calls(m);
}

/**
 * Show the picture of now, if there is a new one, and come back in time for the next.
 * @param m (Media*)
 * @return (void)
 */
void av_show(Media* m) {
    Element* e = av_el(m);
    Page* page = m->w->page;
    f64 next   = INFINITY;
    int w = 0, h = 0;
    const bool pip = js_is_object(m->pip), going = !m->paused && !m->ended && m->network;
    if (!m->p || !e || !page)
        return;
    if (m->pictures) {
        const bool box = page_video_box(page, e, &w, &h);
        m->seen        = box || pip || m->calls.n || m->full;
        const bool all = pip || m->calls.n || m->full;
        media_player_view(m->p, m->seen, all ? 0 : w, all ? 0 : h);
        MediaFrame* f = media_player_frame(m->p, &next);
        if (f && f != m->frame)
            av_frame(m, f);
        else
            media_frame_unref(f);
    }
    const f64 now = now_ms();
    if (going && m->p && !m->w->dead)
        av_poke(m, CLAMP(MIN(m->seen ? next - now : INFINITY, m->told + TIME_EVENT_MS - now), 1,
                         TIME_EVENT_MS));
}

/**
 * The header was read: a player is made, and the element says what it will play.
 * @param m (Media*)
 * @param feed (MediaFeed) taken
 * @param duration (f64)
 * @param pictures (bool)
 * @param sounds (bool)
 * @param w (int) size of the pictures as they are to be seen
 * @param h (int)
 * @return (void)
 */
void av_metadata(Media* m, MediaFeed feed, f64 duration, bool pictures, bool sounds, int w, int h) {
    m->pictures = pictures;
    m->sounds   = sounds;
    m->p        = media_player_new(feed, av_link_news, m->link);
    __atomic_add_fetch(&m->link->refs, 1, __ATOMIC_ACQ_REL);
    media_player_rate(m->p, m->rate, m->pitch);
    apply_volume(m);
    if (m->tap) {
        media_tap_block(m->tap, m->cross);
        media_player_tap(m->p, m->tap);
    }
    m->duration = m->stopped = NAN;
    m->ready                 = HAVE_METADATA;
    av_duration(m, duration);
    av_size(m, w, h);
    av_soon(m, "loadedmetadata");
    if (m->start > 0) {
        const f64 t = m->start;
        m->start    = 0;
        av_seek(m, t);
    }
    media_player_play(m->p, !m->paused);
    av_changed(m);
    av_poke(m, 0);
}

/**
 * Replace the address of the current resource with a copy of s.
 * @param m (Media*)
 * @param s (Str)
 * @return (void)
 */
static void set_src(Media* m, Str s) {
    free((char*)m->src.p);
    m->src = (Str){str_dupz(s), s.n};
}

/**
 * Drop everything of the resource that plays.
 * @param m (Media*)
 * @return (void)
 */
static void unload(Media* m) {
    Element* e = av_el(m);
    av_close(m);
    if (e && m->w->page && (m->frame || m->w_now))
        page_set_video(m->w->page, e, NULL, 0, 0);
    media_frame_unref(m->frame);
    m->frame = NULL;
    m->w_now = m->h_now = 0;
    m->ready            = HAVE_NOTHING;
    m->loaded = m->started = m->seeking = m->ended = m->locked = false;
    m->pictures = m->sounds = m->unsaid = m->unreached = false;
    m->duration = m->play_from = m->stopped = NAN;
    m->played.n                             = 0;
}

/**
 * Report that the resource cannot be played, or not to its end.
 * @param m (Media*)
 * @param code (int) ERR_
 * @param msg (const char*) static
 * @return (void)
 */
void av_fail(Media* m, int code, const char* msg) {
    MediaErr* x     = web_obj_new(m->w, WI_MediaError, sizeof *x);
    x->code         = code;
    x->msg          = str_c(msg);
    m->error        = x->o.self;
    const f64 retry = m->stopped;
    m->stopped      = code != ERR_SOURCE && (m->file || m->hls) ? av_time(m) : retry;
    av_close(m);
    if (!isnan(m->stopped))
        m->start = m->stopped;
    if (code == ERR_SOURCE) {
        m->network = NET_NO_SOURCE;
        m->ready   = HAVE_NOTHING;
    } else
        m->network = NET_IDLE;
    settle_plays(m, "NotSupportedError", "The element has no supported sources.");
    av_soon(m, "error");
    av_changed(m);
    av_hold(m);
    Element* e = av_el(m);
    if (e && m->w->page)
        page_canvas_changed(m->w->page, e);
}

/**
 * Return the first <source> child of a media element behind `after`, or NULL.
 * @param e (Element*)
 * @param after (Node*)
 * @return (Element*)
 */
static Element* next_source(Element* e, Node* after) {
    for (Node* n = after ? after->next : e->n.first; n; n = n->next)
        if (el_is(n, T_source))
            return (Element*)n;
    return NULL;
}

/**
 * Tell whether nothing is left to load because an address could not be fetched.
 * @param m (const Media*)
 * @return (bool)
 */
bool av_lost(const Media* m) {
    return m->unreached && m->network == NET_NO_SOURCE && !m->picking && !m->req && !m->hls &&
           !js_is_object(m->source);
}

/**
 * Start to load the resource at url.
 * @param m (Media*)
 * @param url (Str) absolute
 * @return (void)
 */
static void start(Media* m, Str url) {
    set_src(m, url);
    if (av_source_is(m->w, url))
        av_source_attach(m, m->src, JS_NULL);
    else
        av_open(m, m->src);
    av_hold(m);
}

/**
 * Try the <source> children behind the last one that was tried.
 * @param m (Media*)
 * @param e (Element*)
 * @return (void)
 */
static void try_sources(Media* m, Element* e) {
    Node* last = web_unwrap_node(m->cand);
    if (last && last->parent != &e->n)
        last = NULL;
    for (Element* s = next_source(e, last); s; s = next_source(e, &s->n)) {
        Buf b          = {0};
        const Str type = el_get(s, A_type);
        MediaEnv env;
        m->cand         = web_wrap_node(m->w, &s->n);
        const bool fits = (!type.n || media_can_play(type, false)) &&
                          (!el_has(s, A_media) ||
                           (web_media_env(m->w, &env) && media_matches(el_get(s, A_media), &env)));
        if (fits && el_get(s, A_src).n && web_resolve_url(e->n.doc, el_get(s, A_src), &b)) {
            start(m, buf_str(&b));
            buf_free(&b);
            return;
        }
        buf_free(&b);
        web_post_task(m->w, av_tell, m->cand, (void*)(uintptr_t)"error", 0);
    }
    m->network = NET_NO_SOURCE;
    if (e->n.in_document)
        page_canvas_changed(m->w->page, e);
}

/**
 * This resource cannot be played: go on to the next, or say so.
 * @param m (Media*)
 * @return (void)
 */
void av_no_source(Media* m) {
    Element* e = av_el(m);
    av_close(m);
    if (!e)
        return;
    if (js_is_object(m->src_object) || el_has(e, A_src) || m->locked) {
        av_fail(m, ERR_SOURCE,
                m->locked ? "MEDIA_ELEMENT_ERROR: This video is protected (DRM)."
                          : "MEDIA_ELEMENT_ERROR: No supported source was found.");
        return;
    }
    if (js_is_object(m->cand))
        web_post_task(m->w, av_tell, m->cand, (void*)(uintptr_t)"error", 0);
    try_sources(m, e);
    av_hold(m);
}

/**
 * Task: "resource selection algorithm" from the wait for a stable state on.
 * @param w (Web*)
 * @param el (JSValue)
 * @param ud (void*) load id
 * @return (void)
 */
static void media_pick(Web* w, JSValue el, void* ud) {
    Element* e = (Element*)web_unwrap_node(el);
    if (!e)
        return;
    Media* m = av_of(w, e);
    if (m->load_id != (u32)(uintptr_t)ud)
        return;
    m->picking        = false;
    const bool object = js_is_object(m->src_object), attr = el_has(e, A_src);
    if (!object && !attr && !next_source(e, NULL)) {
        m->network = NET_EMPTY;
        av_hold(m);
        return;
    }
    m->network = NET_LOADING;
    av_soon(m, "loadstart");
    if (str_ieq(el_get(e, ATOM("preload")), S("none")) && m->paused && !el_has(e, A_autoplay) &&
        !m->delayed && !object) {
        m->delayed = true;
        m->network = NET_IDLE;
        av_soon(m, "suspend");
        av_hold(m);
        return;
    }
    m->delayed = false;
    Buf b      = {0};
    if (object) {
        set_src(m, S(""));
        if (!av_live_open(m))
            av_source_attach(m, m->src, m->src_object);
    } else if (!attr)
        try_sources(m, e);
    else if (el_get(e, A_src).n && web_resolve_url(e->n.doc, el_get(e, A_src), &b))
        start(m, buf_str(&b));
    else
        av_no_source(m);
    buf_free(&b);
    av_hold(m);
}

/**
 * Run "resource selection algorithm": go on in media_pick as a task.
 * @param m (Media*)
 * @return (void)
 */
static void media_select(Media* m) {
    m->network = NET_NO_SOURCE;
    m->picking = true;
    m->cand    = JS_NULL;
    web_post_task(m->w, media_pick, m->el, (void*)(uintptr_t)++m->load_id, 0);
    av_hold(m);
}

/**
 * Run "media element load algorithm": abort, empty, and select a resource again.
 * @param w (Web*)
 * @param e (Element*)
 * @return (void)
 */
static void media_load(Web* w, Element* e) {
    Media* m = av_of(w, e);
    if (m->network == NET_LOADING || m->network == NET_IDLE)
        av_soon(m, "abort");
    unload(m);
    if (m->network != NET_EMPTY) {
        av_soon(m, "emptied");
        if (!m->paused) {
            m->paused = true;
            settle_plays(m, "AbortError",
                         "The play() request was interrupted by a new load request.");
        }
    }
    m->autoplaying = true;
    m->delayed     = false;
    m->start       = 0;
    m->rate        = m->def_rate;
    m->error       = JS_NULL;
    media_select(m);
}

/**
 * React to a src attribute that was set: the element loads again.
 * @param w (Web*)
 * @param e (Element*)
 * @return (void)
 */
void web_media_src_changed(Web* w, Element* e) { media_load(w, e); }

/**
 * Start resource selection when a <source> or a media element came into a tree.
 * @param w (Web*)
 * @param n (Node*)
 * @return (void)
 */
void web_media_inserted(Web* w, Node* n) {
    Node* e = el_is(n, T_source) ? n->parent : n;
    if (!e || !is_media(e))
        return;
    Media* m = av_peek((Element*)e);
    if (!m || m->network == NET_EMPTY) {
        if (!el_has((Element*)e, A_src) && !next_source((Element*)e, NULL))
            return;
        if (!m || !m->picking)
            media_select(av_of(w, (Element*)e));
    } else if (n != e && m->network == NET_NO_SOURCE && !m->picking &&
               !el_has((Element*)e, A_src) && !js_is_object(m->src_object))
        try_sources(m, (Element*)e);
}

/**
 * Tell whether an object was made in the world that asks for it: a page and an extension never get
 * hold of an object of each other.
 * @param w (const WCall*)
 * @param v (JSValue)
 * @param id (WebIfaceId) what it may be, not a node; other values are of every world
 * @return (bool)
 */
static bool of_world(const WCall* w, JSValue v, WebIfaceId id) {
    const WebObj* o = js_is_object(v) ? web_unwrap(v, id) : NULL;
    return !o || o->w->world_key == w->w->world_key;
}

WEB_GET(HTMLMediaElement, error) {
    JSValue v = MEDIA->error;
    if (of_world(w, v, WI_MediaError))
        return v;
    const MediaErr* from = OP(v);
    MediaErr* x          = web_obj_new(w->w, WI_MediaError, sizeof *x);
    x->code              = from->code;
    x->msg               = from->msg;
    return x->o.self;
}

WEB_GET(HTMLMediaElement, networkState) { return js_int(MEDIA->network); }

WEB_GET(HTMLMediaElement, readyState) { return js_int(MEDIA->ready); }

WEB_GET(HTMLMediaElement, currentSrc) { return web_empty_str(w->w, MEDIA->src); }

WEB_GET(HTMLMediaElement, srcObject) {
    JSValue v = MEDIA->src_object;
    return of_world(w, v, WI_MediaSource) && of_world(w, v, WI_MediaStream) ? v : JS_NULL;
}

WEB_SET(HTMLMediaElement, srcObject) {
    MEDIA->src_object = js_is_object(w->a[0].v) ? w->a[0].v : JS_NULL;
    media_load(w->w, ELEM);
    return JS_UNDEFINED;
}

WEB_OP(HTMLMediaElement, load) {
    media_load(w->w, ELEM);
    return JS_UNDEFINED;
}

WEB_OP(HTMLMediaElement, canPlayType) {
    static const char* const answers[] = {"", "maybe", "probably"};
    return web_str(w->w, str_c(answers[media_can_play(w->a[0].s, false)]));
}

WEB_GET(HTMLMediaElement, seeking) { return js_bool(MEDIA->seeking); }

WEB_GET(HTMLMediaElement, ended) { return js_bool(MEDIA->ended); }

WEB_GET(HTMLMediaElement, duration) { return js_number(MEDIA->duration); }

WEB_GET(HTMLMediaElement, paused) { return js_bool(MEDIA->paused); }

WEB_GET(HTMLMediaElement, currentTime) { return js_number(av_time(MEDIA)); }

WEB_SET(HTMLMediaElement, currentTime) {
    av_seek(MEDIA, w->a[0].d);
    return JS_UNDEFINED;
}

WEB_OP(HTMLMediaElement, fastSeek) {
    av_seek(MEDIA, w->a[0].d);
    return JS_UNDEFINED;
}

WEB_GET(HTMLMediaElement, buffered) {
    Media* m     = MEDIA;
    MediaSpans s = {0};
    if (m->hls)
        av_hls_spans(m->hls, &s);
    else if (m->file)
        av_file_spans(m, &s);
    else
        av_source_spans(m, &s);
    JSValue v = av_ranges(w->w, &s);
    vec_free(&s);
    return v;
}

WEB_GET(HTMLMediaElement, played) {
    Media* m = MEDIA;
    if (!m->paused && m->p)
        note_played(m, av_time(m), !isnan(m->play_from));
    return av_ranges(w->w, &m->played);
}

WEB_GET(HTMLMediaElement, seekable) {
    Media* m     = MEDIA;
    MediaSpans s = {0};
    if (m->hls)
        av_hls_seekable(m->hls, &s);
    else if (js_is_object(m->source))
        av_source_seekable(m, &s);
    else if (m->ready && m->duration > 0)
        media_spans_add(&s, 0, m->duration, 0);
    JSValue v = av_ranges(w->w, &s);
    vec_free(&s);
    return v;
}

/**
 * Set playbackRate or defaultPlaybackRate; throws for a rate that is out of range.
 * @param w (WCall*)
 * @param deflt (bool)
 * @return (JSValue)
 */
static JSValue set_rate(WCall* w, bool deflt) {
    f64 v = w->a[0].d;
    if (!deflt && v != 0 && (fabs(v) < 0.0625 || fabs(v) > 16))
        return web_fail(w, "NotSupportedError",
                        "The provided playback rate (%g) is not in the supported playback range.",
                        v);
    Media* m = MEDIA;
    if (!deflt)
        av_rate(m, v);
    else if (m->def_rate != v) {
        m->def_rate = v;
        av_soon(m, "ratechange");
    }
    return JS_UNDEFINED;
}

/**
 * Set how fast it plays; a rate the element would refuse is left alone.
 * @param m (Media*)
 * @param v (f64)
 * @return (void)
 */
void av_rate(Media* m, f64 v) {
    if (v != 0 && (fabs(v) < 0.0625 || fabs(v) > 16))
        return;
    if (m->rate == v)
        return;
    m->rate = v;
    av_soon(m, "ratechange");
    if (m->p)
        media_player_rate(m->p, m->rate, m->pitch);
    if (!m->paused)
        av_poke(m, 0);
}

WEB_GET(HTMLMediaElement, playbackRate) { return js_number(MEDIA->rate); }

WEB_SET(HTMLMediaElement, playbackRate) { return set_rate(w, false); }

WEB_GET(HTMLMediaElement, defaultPlaybackRate) { return js_number(MEDIA->def_rate); }

WEB_SET(HTMLMediaElement, defaultPlaybackRate) { return set_rate(w, true); }

WEB_GET(HTMLMediaElement, preservesPitch) { return js_bool(MEDIA->pitch); }

WEB_SET(HTMLMediaElement, preservesPitch) {
    Media* m = MEDIA;
    m->pitch = w->a[0].b;
    if (m->p)
        media_player_rate(m->p, m->rate, m->pitch);
    return JS_UNDEFINED;
}

/**
 * The volume changed: say so, and stop what was allowed to play only because it was silent.
 * @param m (Media*)
 * @return (void)
 */
static void volume_changed(Media* m) {
    av_soon(m, "volumechange");
    if (!m->paused && refused(m))
        av_pause(m);
    apply_volume(m);
    av_changed(m);
}

/**
 * Set volume and muting as the user wants them.
 * @param m (Media*)
 * @param v (f64)
 * @param muted (bool)
 * @return (void)
 */
void av_volume(Media* m, f64 v, bool muted) {
    if (m->volume == v && m->muted == muted)
        return;
    m->volume = v;
    m->muted  = muted;
    volume_changed(m);
}

WEB_GET(HTMLMediaElement, volume) { return js_number(MEDIA->volume); }

WEB_SET(HTMLMediaElement, volume) {
    f64 v = w->a[0].d;
    if (!(v >= 0 && v <= 1))
        return web_fail(w, "IndexSizeError",
                        "The volume provided (%g) is outside the range [0, 1].", v);
    Media* m = MEDIA;
    if (m->volume != v) {
        m->volume = v;
        volume_changed(m);
    }
    return JS_UNDEFINED;
}

WEB_GET(HTMLMediaElement, muted) { return js_bool(MEDIA->muted); }

WEB_SET(HTMLMediaElement, muted) {
    Media* m = MEDIA;
    if (m->muted != w->a[0].b) {
        m->muted = w->a[0].b;
        volume_changed(m);
    }
    return JS_UNDEFINED;
}

WEB_OP(HTMLMediaElement, play) {
    Media* m = MEDIA;
    if (refused(m))
        return web_fail(w, "NotAllowedError",
                        "play() failed because the user didn't interact with the document first.");
    if (!js_is_null(m->error))
        return web_fail(w, "NotSupportedError", "The element has no supported sources.");
    JSValue p = js_promise_new(w->cx);
    if (!m->plays) {
        JSValue l = js_array(w->cx, NULL, 0);
        m->plays  = l;
    }
    js_array_push(w->cx, m->plays, p);
    const bool delayed = m->delayed, going = !m->paused;
    av_play(m);
    if (going && m->ready >= HAVE_FUTURE)
        settle_plays(m, NULL, NULL);
    if ((m->network == NET_EMPTY || delayed) && !m->picking) {
        m->delayed = delayed;
        media_select(m);
    }
    return p;
}

/**
 * Play because the user wants it, also what has not been loaded yet.
 * @param m (Media*)
 * @return (void)
 */
void av_start(Media* m) {
    const f64 at    = m->stopped;
    const bool lost = av_lost(m);
    Element* e      = av_el(m);
    if (!js_is_null(m->error) || lost) {
        if ((isnan(at) && !lost) || !e)
            return;
        media_load(m->w, e);
        if (!isnan(at))
            m->start = m->stopped = at;
    }
    const bool delayed = m->delayed;
    av_play(m);
    if ((m->network == NET_EMPTY || delayed) && !m->picking) {
        m->delayed = delayed;
        media_select(m);
    }
}

WEB_OP(HTMLMediaElement, pause) {
    Media* m = MEDIA;
    if (m->network == NET_EMPTY && !m->picking)
        media_select(m);
    av_pause(m);
    return JS_UNDEFINED;
}

WEB_GET(HTMLVideoElement, videoWidth) { return js_int(MEDIA->w_now); }

WEB_GET(HTMLVideoElement, videoHeight) { return js_int(MEDIA->h_now); }

WEB_OP(HTMLVideoElement, requestVideoFrameCallback) {
    Media* m = MEDIA;
    vec_push(&m->calls, (FrameCall){++m->call_id, w->a[0].v});
    av_poke(m, 0);
    return js_number(m->call_id);
}

WEB_OP(HTMLVideoElement, cancelVideoFrameCallback) {
    Media* m = MEDIA;
    for (size_t i = 0; i < m->calls.n; i++)
        if (m->calls.p[i].id == w->a[0].u) {
            vec_remove(&m->calls, i);
            break;
        }
    return JS_UNDEFINED;
}

typedef struct Quality {
    WebObj o;
    f64 at;
    u32 shown, dropped;
} Quality;

WEB_CLASS(VideoPlaybackQuality, .trace = NULL);

WEB_OP(HTMLVideoElement, getVideoPlaybackQuality) {
    Quality* q   = web_obj_new(w->w, WI_VideoPlaybackQuality, sizeof *q);
    Media* m     = MEDIA;
    MediaState s = {0};
    if (m->p)
        media_player_state(m->p, &s);
    q->at      = now_ms() - w->w->time_origin;
    q->shown   = s.shown + s.dropped;
    q->dropped = s.dropped;
    return q->o.self;
}

WEB_GET(VideoPlaybackQuality, creationTime) { return js_number(((Quality*)w->self)->at); }

WEB_GET(VideoPlaybackQuality, droppedVideoFrames) {
    return js_number(((Quality*)w->self)->dropped);
}

WEB_GET(VideoPlaybackQuality, totalVideoFrames) { return js_number(((Quality*)w->self)->shown); }

WEB_GET(VideoPlaybackQuality, corruptedVideoFrames) { return js_int(0); }

/**
 * Return the picture that a video shows now, for a canvas; from then on it is decoded in full
 * size.
 * @param e (Element*)
 * @param w (int*)
 * @param h (int*)
 * @param clean (bool*) script may read it
 * @return (const Surface*) NULL when there is none
 */
const Surface* web_av_picture(Element* e, int* w, int* h, bool* clean) {
    Media* m = av_peek(e);
    if (!m || !m->frame || m->ready < HAVE_CURRENT)
        return NULL;
    if (!m->full) {
        m->full = true;
        av_poke(m, 0);
    }
    *w     = m->frame->w;
    *h     = m->frame->h;
    *clean = !m->cross;
    return m->frame->s;
}

/**
 * Have an element play into Web Audio from now on, whatever it plays.
 * @param w (Web*)
 * @param e (Element*)
 * @param rate (f64) of the context
 * @return (MediaTap*) borrowed; NULL when it does so already
 */
MediaTap* web_av_tap(Web* w, Element* e, f64 rate) {
    Media* m = av_of(w, e);
    if (m->tap)
        return NULL;
    m->tap = media_tap_new(rate);
    media_tap_block(m->tap, m->cross);
    if (m->p)
        media_player_tap(m->p, m->tap);
    return m->tap;
}
