#include "av.h"

#define NEAR (1 << 20)
#define AHEAD (12 << 20)
#define AHEAD_STILL (2 << 20)
#define TRIES 4

static void request(Media* m, u64 at);

/**
 * Stop the request that runs.
 * @param m (Media*)
 * @return (void)
 */
static void stop_request(Media* m) {
    if (m->req)
        web_fetch_cancel(m->w, m->req);
    m->req    = NULL;
    m->unread = 0;
}

/**
 * Drop the file, and the demuxer that has not become a player's.
 * @param m (Media*)
 * @return (void)
 */
static void drop_file(Media* m) {
    if (m->file) {
        media_file_quiet(m->file);
        av_link_unref(m->link);
    }
    media_demux_free(m->demux);
    media_file_unref(m->file);
    free((char*)m->home.p);
    m->demux = NULL;
    m->file  = NULL;
    m->home  = (Str){0};
}

/**
 * Drop the player, its file and what fetches it.
 * @param m (Media*)
 * @return (void)
 */
void av_close(Media* m) {
    stop_request(m);
    av_hls_free(m->hls);
    m->hls = NULL;
    drop_file(m);
    av_live_close(m);
    if (m->p) {
        media_player_free(m->p);
        av_link_unref(m->link);
    }
    m->p = NULL;
    if (js_is_object(m->source))
        av_source_detach(m);
    if (!m->spot || m->w->dead) {
        if (m->spot)
            av_blank(m);
        media_frame_unref(m->frame);
        m->frame = NULL;
    }
}

/**
 * Tell whether the page asked for the answer to be readable: the crossorigin attribute.
 * @param e (const Element*)
 * @param f (NetFetch*) gets mode and credentials
 * @return (void)
 */
static void cors(const Element* e, NetFetch* f) {
    const bool on  = el_has(e, A_crossorigin);
    f->mode        = on ? MODE_CORS : MODE_NO_CORS;
    const bool all = !on || str_ieq(el_get(e, A_crossorigin), S("use-credentials"));
    f->cred        = all ? CRED_INCLUDE : CRED_SAME_ORIGIN;
}

/**
 * Read where a part of a file lies: "bytes 5-9/100".
 * @param s (Str)
 * @param at (u64*)
 * @param size (u64*) UINT64_MAX when it is not told
 * @return (bool)
 */
static bool content_range(Str s, u64* at, u64* size) {
    if (!str_starts(s, S("bytes ")))
        return false;
    u64 v[3] = {0};
    int k    = 0;
    bool any = false;
    for (size_t i = 6; i < s.n; i++) {
        const char c = s.p[i];
        if (ch_digit(c) && v[k] < UINT64_MAX / 20) {
            v[k] = v[k] * 10 + (u64)(c - '0');
            any  = true;
        } else if ((c == '-' && k == 0) || (c == '/' && k == 1)) {
            k++;
            any = false;
        } else if (c != ' ' && c != '*')
            return false;
    }
    *at   = v[0];
    *size = k == 2 && any ? v[2] : UINT64_MAX;
    return k >= 1;
}

/**
 * Tell whether a part comes from another origin than the first one while script may not read one of
 * them.
 * @param m (Media*)
 * @param r (const NetResponse*)
 * @return (bool)
 */
static bool is_mixed(Media* m, const NetResponse* r) {
    Buf b = {0};
    url_origin(&r->raw_url, &b);
    const bool other = m->home.p && !str_eq(m->home, buf_str(&b));
    if (!m->home.p)
        m->home = (Str){str_dupz(buf_str(&b)), b.n};
    buf_free(&b);
    return other && (m->cross || r->type == RESP_OPAQUE);
}

/**
 * NetCallbacks.headers of a part of the file.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    Media* m         = ud;
    const int code   = r->raw_status;
    const Headers* h = &r->raw_headers;
    u64 at = 0, size = UINT64_MAX;
    const bool part = code == 206 && content_range(headers_get(h, S("Content-Range")), &at, &size);
    m->bad_part     = code >= 400 || (part && at != m->at) || is_mixed(m, r);
    if (m->bad_part) {
        m->far = m->far && code != 416;
        return;
    }
    if (part)
        m->far = true;
    else {
        m->far           = !m->at && str_ieq(headers_get(h, S("Accept-Ranges")), S("bytes"));
        m->at            = 0;
        const Str length = headers_get(h, S("Content-Length"));
        i64 n;
        if (length.n && !headers_get(h, S("Content-Encoding")).n && web_parse_long(length, &n) &&
            n >= 0)
            size = (u64)n;
    }
    m->cross |= r->type == RESP_OPAQUE;
    if (m->tap && m->cross)
        media_tap_block(m->tap, true);
    if (size != UINT64_MAX)
        m->size = size;
    media_file_size(m->file, m->size, m->far);
}

/**
 * Read on in the header with the bytes that have come; when it is complete, playback can begin.
 * @param m (Media*)
 * @return (void)
 */
static void read_header(Media* m) {
    const int st = media_demux_header(m->demux);
    if (st == MEDIA_WAIT)
        return;
    MediaReader r = media_file_reader(m->file);
    char head[7];
    if (st != MEDIA_OK && r.read(r.ud, 0, head, sizeof head) == MEDIA_OK &&
        !memcmp(head, "#EXTM3U", 7)) {
        if (!m->whole)
            return;
        const u64 n = media_file_after(m->file, 0);
        Buf text    = {0};
        buf_reserve(&text, (size_t)n);
        if (n < (8 << 20) && r.read(r.ud, 0, text.p, (size_t)n) == MEDIA_OK)
            text.n = (size_t)n;
        stop_request(m);
        drop_file(m);
        m->hls = av_hls_new(m, m->src, buf_str(&text));
        buf_free(&text);
        if (!m->hls)
            av_no_source(m);
        return;
    }
    if (st != MEDIA_OK) {
        av_no_source(m);
        return;
    }
    int w = 0, h = 0;
    bool pictures = false, sounds = false;
    for (int i = 0; i < media_demux_tracks(m->demux); i++) {
        const MediaFormat* f = media_demux_track(m->demux, i);
        if (f->encrypted || !media_can(f->codec))
            continue;
        if (f->kind == MEDIA_VIDEO && !pictures) {
            w = f->turn & 1 ? f->h : f->w;
            h = f->turn & 1 ? f->w : f->h;
        }
        pictures |= f->kind == MEDIA_VIDEO;
        sounds |= f->kind == MEDIA_AUDIO;
    }
    if (media_demux_protected(m->demux) && !pictures) {
        m->locked = true;
        if (m->w->page)
            page_protected_media(m->w->page);
    }
    if (!pictures && !sounds) {
        av_no_source(m);
        return;
    }
    const f64 duration = media_demux_duration(m->demux);
    const char* type   = media_demux_type(m->demux);
    MediaFeed feed     = media_file_feed(m->file, m->demux);
    m->unsaid          = type && (!strcmp(type, "video/mp4") || !strcmp(type, "video/webm"));
    m->demux           = NULL;
    av_metadata(m, feed, duration > 0 ? duration : INFINITY, pictures, sounds, w, h);
}

/**
 * NetCallbacks.data of a part of the file.
 * @param ud (void*)
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(void* ud, Str chunk) {
    Media* m     = ud;
    JSValue hold = m->s.self;
    if (m->bad_part)
        return;
    media_file_put(m->file, m->at, chunk);
    m->at += chunk.n;
    m->tries      = 0;
    const f64 now = now_ms();
    if (now - m->progress > 350) {
        m->progress = now;
        av_soon(m, "progress");
    }
    if (m->p)
        media_player_fed(m->p);
    if (m->demux)
        read_header(m);
    if (m->file)
        av_steer(m);
    if (m->file && m->req && !m->far && m->w->page) {
        const u64 place = media_file_place(m->file);
        const u64 ahead = m->at > place ? m->at - place : 0;
        const u64 keep  = ahead > AHEAD ? ahead - AHEAD : 0;
        if (keep != m->unread)
            page_fetch_unread(m->w->page, m->req, (ptrdiff_t)keep - (ptrdiff_t)m->unread);
        m->unread = keep;
    }
    HOLD(hold);
}

/**
 * Task: ask again for what a failed request did not bring.
 * @param w (Web*)
 * @param el (JSValue)
 * @param ud (void*) load id
 * @return (void)
 */
static void again(Web* w, JSValue el, void* ud) {
    Element* e = (Element*)web_unwrap_node(el);
    Media* m   = e ? av_peek(e) : NULL;
    if (m && m->load_id == (u32)(uintptr_t)ud && m->file && !m->req)
        request(m, m->at);
}

/**
 * A part of the file is here to its end: how large the file is may be known only now, and with all
 * of it how long it plays.
 * @param m (Media*)
 * @return (void)
 */
static void arrived(Media* m) {
    if (m->size == UINT64_MAX) {
        m->size = m->at;
        media_file_size(m->file, m->size, m->far);
    }
    if (media_file_after(m->file, 0) >= m->size)
        m->whole = true;
    if (!m->whole || !m->p || m->duration != INFINITY)
        return;
    const f64 all = media_file_duration(m->file);
    if (all > 0)
        av_duration(m, all);
}

/**
 * NetCallbacks.done of a part of the file.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* error) {
    Media* m      = ud;
    JSValue hold  = m->s.self;
    m->req        = NULL;
    m->unread     = 0;
    const bool ok = !error && !m->bad_part && (m->size == UINT64_MAX || m->at >= m->size);
    if (!ok && m->at && m->at < m->size && m->far && m->tries++ < TRIES) {
        web_post_task(m->w, again, m->el, (void*)(uintptr_t)m->load_id, 500.0 * m->tries);
        HOLD(hold);
        return;
    }
    m->unreached = !ok;
    if (ok)
        arrived(m);
    else
        media_file_failed(m->file);
    if (m->p)
        media_player_fed(m->p);
    if (m->demux)
        read_header(m);
    if (m->demux && (!ok || m->whole))
        av_no_source(m);
    if (m->file) {
        av_steer(m);
        if (!m->req && m->network == NET_LOADING) {
            m->network = NET_IDLE;
            av_soon(m, "progress");
            av_soon(m, "suspend");
        }
    }
    av_hold(m);
    HOLD(hold);
}

/**
 * Ask for the file from a byte on.
 * @param m (Media*)
 * @param at (u64)
 * @return (void)
 */
static void request(Media* m, u64 at) {
    const Element* e = av_el(m);
    stop_request(m);
    if (!e)
        return;
    char range[48];
    snprintf(range, sizeof range, "bytes=%llu-", (unsigned long long)at);
    Headers h = {0};
    headers_add(&h, S("Range"), str_c(range));
    headers_add(&h, S("Accept"), S("*/*"));
    headers_add(&h, S("Accept-Encoding"), S("identity;q=1, *;q=0"));
    NetFetch f = {.method   = S("GET"),
                  .url      = m->src,
                  .headers  = &h,
                  .cache    = CACHE_NO_STORE,
                  .priority = -1,
                  .dest     = e->tag == T_audio ? S("audio") : S("video")};
    cors(e, &f);
    m->at       = at;
    m->bad_part = false;
    m->req      = web_fetch(m->w, &f, &(NetCallbacks){m, on_headers, on_data, on_done, NULL});
    headers_free(&h);
    if (!m->req) {
        media_file_failed(m->file);
        if (m->p)
            media_player_fed(m->p);
        return;
    }
    if (m->network == NET_IDLE)
        m->network = NET_LOADING;
    av_hold(m);
}

/**
 * Start to fetch the file at url.
 * @param m (Media*)
 * @param url (Str)
 * @return (void)
 */
void av_open(Media* m, Str url) {
    UNUSED(url);
    __atomic_add_fetch(&m->link->refs, 1, __ATOMIC_ACQ_REL);
    m->file  = media_file_new(av_link_news, m->link);
    m->demux = media_demux_new(media_file_reader(m->file));
    m->size  = UINT64_MAX;
    m->far = m->whole = m->cross = m->unsaid = m->unreached = false;
    m->tries                                                = 0;
    m->progress                                             = now_ms();
    request(m, 0);
    if (!m->req)
        av_no_source(m);
}

/**
 * Have the bytes fetched that are waited for or will be needed next, and no more than that.
 * @param m (Media*)
 * @return (void)
 */
void av_steer(Media* m) {
    if (m->hls)
        av_hls_steer(m->hls);
    if (!m->file || m->whole)
        return;
    u64 at;
    const u64 place = media_file_place(m->file);
    if (media_file_missing(m->file, &at) && at < m->size) {
        at = media_file_after(m->file, at);
        if (at >= m->size || (m->req && (!m->far || (at >= m->at && at - m->at < NEAR))))
            return;
        if (m->far || !m->req)
            request(m, m->far ? at : 0);
        return;
    }
    const u64 limit = m->started || !m->paused ? AHEAD : AHEAD_STILL;
    if (m->req) {
        if (m->far && m->p && m->at > place + 2 * limit) {
            stop_request(m);
            m->network = NET_IDLE;
            av_soon(m, "suspend");
        }
        return;
    }
    at = media_file_after(m->file, place);
    if (m->far && at < m->size && at < place + limit / 2 && m->tries == 0)
        request(m, at);
}

/**
 * Say which stretches of time have come.
 * @param m (Media*)
 * @param out (MediaSpans*)
 * @return (void)
 */
void av_file_spans(Media* m, MediaSpans* out) {
    if (!m->p || !isfinite(m->duration) || m->duration <= 0)
        return;
    if (m->whole || m->size == UINT64_MAX || !m->size) {
        media_spans_add(out, 0, m->duration, 0);
        return;
    }
    const f64 per = m->duration / (f64)m->size;
    const u64 at  = media_file_place(m->file);
    const u64 end = media_file_after(m->file, at), start = media_file_after(m->file, 0);
    if (start)
        media_spans_add(out, 0, MIN((f64)start * per, m->duration), 0);
    if (end > at)
        media_spans_add(out, (f64)at * per, MIN((f64)end * per, m->duration), 0);
    const f64 t = av_time(m);
    if (m->ready >= HAVE_FUTURE)
        media_spans_add(out, t, MIN(t + 0.5, m->duration), 0);
}
