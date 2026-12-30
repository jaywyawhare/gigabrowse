#include "av.h"

#define AHEAD_S 30.0
#define KEEP_S 20.0
#define LARGE (80u << 20)
#define TRIES 4
#define FIRST_GUESS 4000

typedef struct Lane {
    AvHls* h;
    Str url;
    HlsList list;
    bool listed, listing, mapped, ended, failed;
    MediaBuffer* b;
    MediaAppend how;
    NetRequest* req;
    Buf body;
    int status, tries, missed;
    HlsSegment seg;
    bool is_map;
    f64 shift, reload_at, retry_at, t0;
    Str map;
    f64 end;
} Lane;

struct AvHls {
    Media* m;
    Str url;
    HlsList master;
    Lane lane[2];
    int lanes, variant;
    f64 speed, offset;
    int group;
    bool started, busy;
};

/**
 * hls_parse's way to make addresses absolute.
 * @param mem (Arena*)
 * @param base (Str)
 * @param url (Str)
 * @return (Str) NULL when that fails
 */
static Str absolute(Arena* mem, Str base, Str url) {
    Url b, u;
    Str out = {0};
    if (!url_parse(base, NULL, &b))
        return out;
    if (url_parse(url, &b, &u)) {
        if (str_starts(u.href, S("http")))
            out = arena_str(mem, u.href);
        url_free(&u);
    }
    url_free(&b);
    return out;
}

/**
 * Tell whether the codecs of a variant can be played here.
 * @param v (const HlsVariant*)
 * @return (bool)
 */
static bool playable(const HlsVariant* v) {
    if (!v->codecs.n)
        return true;
    Buf type = {0};
    buf_printf(&type, "video/mp4; codecs=\"" STR_FMT "\"", STR_ARG(v->codecs));
    const bool ok = media_can_play(buf_str(&type), false) > 0;
    buf_free(&type);
    return ok;
}

/**
 * Choose the variant that fits the connection and the size on the screen; -1 when none can be
 * played.
 * @param h (const AvHls*)
 * @return (int)
 */
static int choose(const AvHls* h) {
    const Element* e = av_el(h->m);
    int best = -1, least = -1, w = 0, tall = 0;
    if (e && h->m->w->page)
        page_video_box(h->m->w->page, (Element*)e, &w, &tall);
    const int most = MAX(tall * 5 / 4, 480);
    for (size_t i = 0; i < h->master.variants.n; i++) {
        const HlsVariant* v = &h->master.variants.p[i];
        if (!playable(v))
            continue;
        if (least < 0 || v->bandwidth < h->master.variants.p[least].bandwidth)
            least = (int)i;
        if (v->bandwidth > h->speed * 1000 * 0.7 || v->h > most)
            continue;
        if (best < 0 || v->bandwidth > h->master.variants.p[best].bandwidth)
            best = (int)i;
    }
    return best >= 0 ? best : least;
}

static void fetch(Lane* l, Str url, u64 at, u64 n);

/**
 * Ask for the playlist of a lane.
 * @param l (Lane*)
 * @return (void)
 */
static void fetch_list(Lane* l) {
    l->listing = true;
    fetch(l, l->url, 0, 0);
}

/**
 * Say that a stream cannot be played.
 * @param h (AvHls*)
 * @return (void)
 */
static void give_up(AvHls* h) {
    h->m->unreached = true;
    if (h->m->p)
        av_fail(h->m, ERR_NETWORK, "MEDIA_ELEMENT_ERROR: The stream could not be loaded.");
    else
        av_no_source(h->m);
}

/**
 * Say where the last segment of a playlist ends; a live one has no duration to tell.
 * @param l (const HlsList*)
 * @return (f64) 0 without segments
 */
static f64 listed_end(const HlsList* l) {
    const HlsSegment* s = l->segments.n ? &l->segments.p[l->segments.n - 1] : NULL;
    return s ? s->start + s->dur : 0;
}

/**
 * Take over a playlist that has come; one that is live goes on where the last one was.
 * @param l (Lane*)
 * @param text (Str)
 * @return (bool)
 */
static bool take_list(Lane* l, Str text) {
    HlsList next;
    if (!hls_parse(text, l->url, absolute, &next) || !next.segments.n || next.encrypted) {
        hls_free(&next);
        return false;
    }
    if (l->listed && l->list.segments.n) {
        const HlsSegment *a = &l->list.segments.p[0], *b = &next.segments.p[0];
        const i64 k = b->seq - a->seq;
        if (k >= 0 && (size_t)k < l->list.segments.n)
            l->shift += l->list.segments.p[k].start - b->start;
        else if (k > 0)
            l->shift += listed_end(&l->list);
    }
    hls_free(&l->list);
    l->list      = next;
    l->listed    = true;
    l->reload_at = next.ended ? INFINITY : now_ms() + 1000 * CLAMP(next.target * 0.6, 1, 20);
    return true;
}

/**
 * Both kinds of header are there, or the only one: playback can begin.
 * @param h (AvHls*)
 * @return (void)
 */
static void begin(AvHls* h) {
    MediaBuffer* b[2];
    bool pictures = false, sounds = false;
    int w = 0, tall = 0;
    for (int i = 0; i < h->lanes; i++) {
        b[i] = h->lane[i].b;
        if (!media_buffer_ready(b[i]))
            return;
        const MediaFormat *v = media_buffer_format(b[i], MEDIA_VIDEO),
                          *a = media_buffer_format(b[i], MEDIA_AUDIO);
        if (v && media_can(v->codec)) {
            pictures = true;
            w        = v->w;
            tall     = v->h;
        }
        sounds |= a && media_can(a->codec);
    }
    h->started       = true;
    const Lane* l    = &h->lane[0];
    const bool ended = l->list.ended;
    if (!ended && h->m->start == 0) {
        MediaSpans s = {0};
        media_buffer_spans(l->b, &s);
        h->m->start = s.n ? s.p[0].from : 0;
        vec_free(&s);
    }
    av_metadata(h->m, media_buffer_feed(b, h->lanes), ended ? l->list.duration : INFINITY, pictures,
                sounds, w, tall);
}

/**
 * Use a header or a segment that has come.
 * @param l (Lane*)
 * @return (bool) false when it makes no sense
 */
static bool take_segment(Lane* l) {
    AvHls* h = l->h;
    if (l->is_map) {
        free((char*)l->map.p);
        l->map = (Str){str_dupz(l->seg.map), l->seg.map.n};
        return media_buffer_append(l->b, buf_str(&l->body), &l->how) == MEDIA_OK;
    }
    const f64 start = l->seg.start + l->shift, took = now_ms() - l->t0;
    const f64 bits = (f64)l->body.n * 8;
    if (took > 1 && l->body.n > 20000)
        h->speed = h->speed * 0.6 + bits / took * 0.4;
    l->how.sequence = h->group != l->seg.group;
    if (l->how.sequence)
        media_buffer_restart(l->b, start);
    else
        l->how.offset = h->offset;
    if (media_buffer_append(l->b, buf_str(&l->body), &l->how) != MEDIA_OK)
        return false;
    media_buffer_flush(l->b, &l->how);
    if (l->how.sequence) {
        h->group  = l->seg.group;
        h->offset = l->how.offset;
    }
    l->end      = start + l->seg.dur;
    const f64 t = av_time(h->m);
    if (media_buffer_bytes(l->b) > LARGE && t > KEEP_S)
        media_buffer_remove(l->b, 0, t - KEEP_S);
    return true;
}

/**
 * NetCallbacks.headers.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    Lane* l   = ud;
    l->status = r->raw_status;
    l->h->m->cross |= r->type == RESP_OPAQUE;
    if (l->h->m->tap && l->h->m->cross)
        media_tap_block(l->h->m->tap, true);
}

/**
 * NetCallbacks.data.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void on_data(void* ud, Str s) {
    Lane* l = ud;
    if (l->body.n + s.n < (64u << 20))
        buf_puts(&l->body, s);
}

/**
 * Task: ask again for what did not come.
 * @param w (Web*)
 * @param el (JSValue)
 * @param ud (void*) load id
 * @return (void)
 */
static void again(Web* w, JSValue el, void* ud) {
    Element* e = (Element*)web_unwrap_node(el);
    Media* m   = e ? av_peek(e) : NULL;
    if (m && m->w == w && m->load_id == (u32)(uintptr_t)ud && m->hls)
        av_hls_steer(m->hls);
}

/**
 * Note a failed playlist or segment, and come back for it later each time.
 * @param l (Lane*)
 * @param listing (bool) it was the playlist
 * @return (bool) true: it was tried often enough
 */
static bool miss(Lane* l, bool listing) {
    int* n         = listing ? &l->missed : &l->tries;
    const f64 wait = 500 * (1 << MIN(*n, TRIES));
    l->retry_at    = now_ms() + wait;
    if (++*n > TRIES)
        return true;
    web_post_task(l->h->m->w, again, l->h->m->el, (void*)(uintptr_t)l->h->m->load_id, wait + 20);
    return false;
}

/**
 * NetCallbacks.done: use what has come and ask for the next.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* error) {
    Lane* l            = ud;
    AvHls* h           = l->h;
    Media* m           = h->m;
    JSValue hold       = m->s.self;
    const bool listing = l->listing;
    bool ok            = !error && l->status < 400;
    l->req             = NULL;
    l->listing         = false;
    if (ok)
        ok = listing ? take_list(l, buf_str(&l->body)) : take_segment(l);
    l->body.n = 0;
    if (!ok && miss(l, listing)) {
        give_up(h);
        HOLD(hold);
        return;
    }
    if (ok)
        *(listing ? &l->missed : &l->tries) = 0;
    if (ok && !listing && !l->is_map) {
        av_soon(m, "progress");
        if (!h->started)
            begin(h);
        if (m->p)
            media_player_fed(m->p);
    }
    if (m->hls)
        av_hls_steer(m->hls);
    av_poke(m, 0);
    HOLD(hold);
}

/**
 * Ask for a playlist, a header or a segment.
 * @param l (Lane*)
 * @param url (Str)
 * @param at (u64)
 * @param n (u64) 0: all of it
 * @return (void)
 */
static void fetch(Lane* l, Str url, u64 at, u64 n) {
    Media* m  = l->h->m;
    Headers h = {0};
    char range[64];
    if (n) {
        snprintf(range, sizeof range, "bytes=%llu-%llu", (unsigned long long)at,
                 (unsigned long long)(at + n - 1));
        headers_add(&h, S("Range"), str_c(range));
    }
    const NetFetch f = {.method   = S("GET"),
                        .url      = url,
                        .headers  = &h,
                        .mode     = MODE_NO_CORS,
                        .cred     = CRED_INCLUDE,
                        .priority = -1,
                        .cache    = l->listing ? CACHE_NO_CACHE : CACHE_DEFAULT,
                        .dest     = S("video")};
    l->body.n        = 0;
    l->status        = 0;
    l->t0            = now_ms();
    l->req           = web_fetch(m->w, &f, &(NetCallbacks){l, on_headers, on_data, on_done, NULL});
    headers_free(&h);
    if (!l->req) {
        l->failed  = miss(l, l->listing);
        l->listing = false;
    }
    av_hold(m);
}

/**
 * Return the segment to fetch for a time, or NULL when there is none (yet).
 * @param l (const Lane*)
 * @param t (f64)
 * @return (const HlsSegment*)
 */
static const HlsSegment* segment_at(const Lane* l, f64 t) {
    for (size_t i = 0; i < l->list.segments.n; i++) {
        const HlsSegment* s = &l->list.segments.p[i];
        if (s->start + l->shift + s->dur > t + 0.05)
            return s;
    }
    return NULL;
}

/**
 * Take another variant when the connection or the size has changed enough.
 * @param h (AvHls*)
 * @return (bool) true: its playlist comes first
 */
static bool adapt(AvHls* h) {
    const int v = h->master.variants.n > 1 ? choose(h) : h->variant;
    if (v == h->variant || v < 0)
        return false;
    h->variant      = v;
    h->lane[0].url  = h->master.variants.p[v].url;
    const f64 shift = h->lane[0].shift;
    fetch_list(&h->lane[0]);
    h->lane[0].shift = shift;
    return true;
}

/**
 * Fetch what a lane needs next.
 * @param l (Lane*)
 * @param t (f64) position of playback
 * @return (void)
 */
static void steer(Lane* l, f64 t) {
    AvHls* h = l->h;
    if (l->req || l->failed || ((l->tries || l->missed) && now_ms() < l->retry_at))
        return;
    if (!l->listed || (now_ms() >= l->reload_at && !l->list.ended)) {
        fetch_list(l);
        return;
    }
    MediaSpans s = {0};
    media_buffer_spans(l->b, &s);
    const MediaSpan* in = media_spans_at(&s, t + 0.05);
    f64 end             = in ? in->to : t;
    vec_free(&s);
    if (!isnan(l->end) && fabs(l->end - end) < 1)
        end = l->end;
    if (end - t > AHEAD_S)
        return;
    if (l == &h->lane[0] && h->started && !l->tries && !l->missed && adapt(h))
        return;
    const HlsSegment* g = segment_at(l, end);
    if (!g) {
        if (l->list.ended && !l->ended) {
            l->ended = true;
            media_buffer_ended(l->b, true);
            if (h->m->p)
                media_player_fed(h->m->p);
        }
        return;
    }
    if (l->ended) {
        l->ended = false;
        media_buffer_ended(l->b, false);
    }
    l->seg    = *g;
    l->is_map = g->map.n && !str_eq(g->map, l->map);
    if (l->is_map)
        fetch(l, g->map, g->map_at, g->map_n);
    else
        fetch(l, g->url, g->at, g->n);
}

/**
 * Fetch what is needed next.
 * @param h (AvHls*)
 * @return (void)
 */
void av_hls_steer(AvHls* h) {
    if (h->busy)
        return;
    h->busy = true;
    f64 t   = av_time(h->m);
    if (!h->started && h->lane[0].listed && !h->lane[0].list.ended)
        t = MAX(0, listed_end(&h->lane[0].list) - 3 * h->lane[0].list.target);
    for (int i = 0; i < h->lanes; i++)
        if (i == 0 || h->lane[0].listed)
            steer(&h->lane[i], t);
    h->busy = false;
    if (h->lane[0].failed || h->lane[1].failed)
        give_up(h);
}

/**
 * Start to play a stream.
 * @param m (Media*)
 * @param url (Str) of the playlist
 * @param text (Str) its content
 * @return (AvHls*) NULL when it cannot be played
 */
AvHls* av_hls_new(Media* m, Str url, Str text) {
    AvHls* h = xcalloc(1, sizeof *h);
    h->m     = m;
    h->url   = (Str){str_dupz(url), url.n};
    h->speed = FIRST_GUESS;
    h->group = -1;
    h->lanes = 1;
    for (int i = 0; i < 2; i++)
        h->lane[i] = (Lane){.h = h, .b = media_buffer_new(), .how = {.to = INFINITY}, .end = NAN};
    h->lane[0].url = h->url;
    if (!hls_parse(text, h->url, absolute, &h->master)) {
        av_hls_free(h);
        return NULL;
    }
    if (h->master.variants.n) {
        h->variant = choose(h);
        if (h->variant < 0) {
            av_hls_free(h);
            return NULL;
        }
        const HlsVariant* v = &h->master.variants.p[h->variant];
        h->lane[0].url      = v->url;
        for (size_t i = 0; i < h->master.audios.n && v->audio.n; i++) {
            const HlsAudio* a = &h->master.audios.p[i];
            if (str_eq(a->group, v->audio) && a->url.n && (a->dflt || h->lanes == 1)) {
                h->lane[1].url = a->url;
                h->lanes       = 2;
            }
        }
    } else if (!take_list(&h->lane[0], text)) {
        av_hls_free(h);
        return NULL;
    }
    h->m->hls = h;
    av_hls_steer(h);
    return h;
}

/**
 * Stop a stream and free it; NULL is allowed.
 * @param h (AvHls*)
 * @return (void)
 */
void av_hls_free(AvHls* h) {
    if (!h)
        return;
    for (int i = 0; i < 2; i++) {
        Lane* l = &h->lane[i];
        if (l->req)
            web_fetch_cancel(h->m->w, l->req);
        hls_free(&l->list);
        media_buffer_unref(l->b);
        buf_free(&l->body);
        free((char*)l->map.p);
    }
    hls_free(&h->master);
    free((char*)h->url.p);
    free(h);
}

/**
 * Say what of all lanes together has come.
 * @param h (AvHls*)
 * @param out (MediaSpans*)
 * @return (void)
 */
void av_hls_spans(AvHls* h, MediaSpans* out) {
    media_buffer_spans(h->lane[0].b, out);
    if (h->lanes < 2)
        return;
    MediaSpans s = {0};
    media_buffer_spans(h->lane[1].b, &s);
    media_spans_cut(out, &s);
    vec_free(&s);
}

/**
 * Say where one can seek to: everything, or what a live playlist still has.
 * @param h (AvHls*)
 * @param out (MediaSpans*)
 * @return (void)
 */
void av_hls_seekable(AvHls* h, MediaSpans* out) {
    const Lane* l = &h->lane[0];
    if (l->listed && l->list.segments.n)
        media_spans_add(out, l->list.segments.p[0].start + l->shift,
                        listed_end(&l->list) + l->shift, 0);
}
