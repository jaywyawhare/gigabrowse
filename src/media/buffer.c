#include "demux.h"
#include <pthread.h>

typedef struct Lane {
    VEC(MediaPacket) f;
    MediaFormat* fmt;
    f64 last_dts, last_dur, longest;
    f64 high;
    bool need_key;
    int track;
} Lane;

struct MediaBuffer {
    int refs;
    pthread_mutex_t lock;
    Buf in;
    u64 base;
    MediaDemuxer* d;
    u32 headers;
    Lane lane[MEDIA_KINDS];
    f64 group_start, group_end;
    size_t bytes;
    bool ended, final, protected;
    u64 version, spans_of;
    MediaSpans spans;
};

/**
 * MediaReader.read of the bytes appended so far.
 * @param ud (void*)
 * @param at (u64)
 * @param out (void*)
 * @param n (size_t)
 * @return (int)
 */
static int appended(void* ud, u64 at, void* out, size_t n) {
    const MediaBuffer* b = ud;
    if (at < b->base)
        return MEDIA_BAD;
    if (at - b->base > b->in.n || n > b->in.n - (size_t)(at - b->base))
        return b->final ? MEDIA_END : MEDIA_WAIT;
    memcpy(out, b->in.p + (at - b->base), n);
    return MEDIA_OK;
}

/**
 * Make an empty buffer with one reference.
 * @return (MediaBuffer*)
 */
MediaBuffer* media_buffer_new(void) {
    MediaBuffer* b = xcalloc(1, sizeof *b);
    b->refs        = 1;
    b->group_start = NAN;
    b->version     = 1;
    pthread_mutex_init(&b->lock, NULL);
    b->d = media_demux_new((MediaReader){.ud = b, .read = appended});
    for (int i = 0; i < MEDIA_KINDS; i++)
        b->lane[i] = (Lane){.last_dts = NAN, .high = NAN, .need_key = true, .track = -1};
    return b;
}

/**
 * Add a reference and return the buffer.
 * @param b (MediaBuffer*)
 * @return (MediaBuffer*)
 */
MediaBuffer* media_buffer_ref(MediaBuffer* b) {
    __atomic_add_fetch(&b->refs, 1, __ATOMIC_RELAXED);
    return b;
}

/**
 * Drop a reference; NULL is allowed.
 * @param b (MediaBuffer*)
 * @return (void)
 */
void media_buffer_unref(MediaBuffer* b) {
    if (!b || __atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL))
        return;
    for (int i = 0; i < MEDIA_KINDS; i++) {
        for (size_t k = 0; k < b->lane[i].f.n; k++)
            media_packet_free(&b->lane[i].f.p[k]);
        vec_free(&b->lane[i].f);
        media_format_unref(b->lane[i].fmt);
    }
    media_demux_free(b->d);
    buf_free(&b->in);
    vec_free(&b->spans);
    pthread_mutex_destroy(&b->lock);
    free(b);
}

/**
 * Return the first frame that is decoded at or after a time.
 * @param l (const Lane*)
 * @param dts (f64)
 * @return (size_t)
 */
static size_t lane_find(const Lane* l, f64 dts) {
    size_t lo = 0, hi = l->f.n;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (l->f.p[mid].dts < dts)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/**
 * Remove frames [from, to) of a lane.
 * @param b (MediaBuffer*)
 * @param l (Lane*)
 * @param from (size_t)
 * @param to (size_t)
 * @return (void)
 */
static void lane_drop(MediaBuffer* b, Lane* l, size_t from, size_t to) {
    if (from >= to)
        return;
    for (size_t i = from; i < to; i++) {
        b->bytes -= l->f.p[i].n;
        media_packet_free(&l->f.p[i]);
    }
    memmove(l->f.p + from, l->f.p + to, (l->f.n - to) * sizeof *l->f.p);
    l->f.n -= to - from;
    b->version++;
}

/**
 * Remove the frames shown in [from, to), and those that need them to be decoded.
 * @param b (MediaBuffer*)
 * @param l (Lane*)
 * @param from (f64)
 * @param to (f64)
 * @return (void)
 */
static void lane_cut(MediaBuffer* b, Lane* l, f64 from, f64 to) {
    size_t i = lane_find(l, from);
    i        = i > 32 ? i - 32 : 0;
    while (i < l->f.n && l->f.p[i].dts < to) {
        const MediaPacket* p = &l->f.p[i];
        if (p->pts < from - 1e-6 || p->pts >= to - 1e-6) {
            i++;
            continue;
        }
        size_t end = i + 1;
        while (end < l->f.n && ((!l->f.p[end].key && l->fmt && l->fmt->kind == MEDIA_VIDEO) ||
                                (l->f.p[end].pts >= from - 1e-6 && l->f.p[end].pts < to - 1e-6)))
            end++;
        lane_drop(b, l, i, end);
    }
}

/**
 * Start a new group of frames: what comes next need not follow what came.
 * @param b (MediaBuffer*)
 * @return (void)
 */
static void new_group(MediaBuffer* b) {
    for (int i = 0; i < MEDIA_KINDS; i++) {
        b->lane[i].last_dts = b->lane[i].high = NAN;
        b->lane[i].need_key                   = true;
    }
}

/**
 * Put a frame in its place, removing what it takes the time of.
 * @param b (MediaBuffer*)
 * @param l (Lane*)
 * @param p (MediaPacket*) taken
 * @return (void)
 */
static void insert(MediaBuffer* b, Lane* l, MediaPacket* p) {
    const f64 end  = p->pts + p->dur;
    const f64 from = isnan(l->high) ? p->pts : l->high;
    if (from < end)
        lane_cut(b, l, from, end);
    size_t at = l->f.n;
    if (at && l->f.p[at - 1].dts > p->dts)
        at = lane_find(l, p->dts);
    l->longest = MAX(l->longest, MIN(p->dur, 1));
    b->bytes += p->n;
    vec_insert(&l->f, at, *p);
    *p = (MediaPacket){0};
    b->version++;
}

/**
 * Give a frame without a duration one, and the frame before it the real one.
 * @param l (Lane*)
 * @param p (MediaPacket*)
 * @return (void)
 */
static void guess_duration(Lane* l, MediaPacket* p) {
    if (p->dur > 0)
        return;
    const f64 step = p->dts - l->last_dts;
    if (step > 0 && step < 1) {
        const size_t i = lane_find(l, l->last_dts);
        if (i < l->f.n)
            l->f.p[i].dur = step;
        l->last_dur = step;
    }
    p->dur = l->last_dur > 0 ? l->last_dur : 1.0 / 30;
}

/**
 * Process one coded frame as the standard has it.
 * @param b (MediaBuffer*)
 * @param p (MediaPacket*) taken
 * @param how (MediaAppend*)
 * @return (void)
 */
static void process(MediaBuffer* b, MediaPacket* p, MediaAppend* how) {
    const bool video = p->fmt->kind == MEDIA_VIDEO;
    Lane* l          = &b->lane[p->fmt->kind];
    if (l->track < 0)
        l->track = p->track;
    if (l->track != p->track) {
        media_packet_free(p);
        return;
    }
    const f64 pts = p->pts, dts = p->dts;
    for (int again = 0; again < 2; again++) {
        if (how->sequence && !isnan(b->group_start)) {
            how->offset    = b->group_start - pts;
            b->group_end   = b->group_start;
            b->group_start = NAN;
            new_group(b);
        }
        p->pts       = pts + how->offset;
        p->dts       = dts + how->offset;
        const f64 by = p->dts - l->last_dts;
        if (isnan(by) || (by >= 0 && by <= MAX(2 * l->last_dur, 0.25)))
            break;
        if (how->sequence)
            b->group_start = b->group_end;
        else
            b->group_end = p->pts;
        new_group(b);
    }
    guess_duration(l, p);
    const bool out = video ? p->pts < how->from - 1e-6 || p->pts + p->dur > how->to + 1e-3
                           : p->pts + p->dur <= how->from || p->pts >= how->to;
    if (out)
        l->need_key = true;
    if (out || !isfinite(p->pts) || !isfinite(p->dts) || (l->need_key && !p->key)) {
        media_packet_free(p);
        return;
    }
    l->need_key = false;
    if (!media_format_same(l->fmt, p->fmt)) {
        media_format_unref(l->fmt);
        l->fmt = media_format_ref(p->fmt);
    }
    l->last_dts   = p->dts;
    l->last_dur   = p->dur;
    const f64 end = p->pts + p->dur;
    insert(b, l, p);
    l->high      = isnan(l->high) ? end : MAX(l->high, end);
    b->group_end = MAX(b->group_end, end);
}

/**
 * Hand all whole frames of what was appended over to their lanes.
 * @param b (MediaBuffer*)
 * @param how (MediaAppend*)
 * @return (int) MEDIA_BAD when the bytes make no sense
 */
static int pump(MediaBuffer* b, MediaAppend* how) {
    int st;
    MediaPacket p;
    while ((st = media_demux_next(b->d, &p)) == MEDIA_OK) {
        if (p.fmt)
            process(b, &p, how);
    }
    if (b->headers != media_demux_headers(b->d)) {
        b->headers = media_demux_headers(b->d);
        for (int i = 0; i < media_demux_tracks(b->d); i++) {
            MediaFormat* f = media_demux_track(b->d, i);
            Lane* l        = &b->lane[f->kind];
            if (!l->fmt)
                l->fmt = media_format_ref(f);
        }
    }
    b->protected |= media_demux_protected(b->d);
    const u64 done = media_demux_done(b->d);
    if (done > b->base) {
        const size_t n = (size_t)MIN(done - b->base, b->in.n);
        memmove(b->in.p, b->in.p + n, b->in.n - n);
        b->in.n -= n;
        b->base += n;
    }
    return st == MEDIA_BAD ? st : MEDIA_OK;
}

/**
 * Append bytes of a segment, in pieces of any size.
 * @param b (MediaBuffer*)
 * @param bytes (Str)
 * @param how (MediaAppend*)
 * @return (int) MEDIA_OK, or MEDIA_BAD when they make no sense
 */
int media_buffer_append(MediaBuffer* b, Str bytes, MediaAppend* how) {
    pthread_mutex_lock(&b->lock);
    buf_puts(&b->in, bytes);
    const int st = pump(b, how);
    pthread_mutex_unlock(&b->lock);
    return st;
}

/**
 * Use what only the end of a file completes, and be ready for the next file.
 * @param b (MediaBuffer*)
 * @param how (MediaAppend*) as for the bytes before
 * @return (void)
 */
void media_buffer_flush(MediaBuffer* b, MediaAppend* how) {
    pthread_mutex_lock(&b->lock);
    b->final = true;
    pump(b, how);
    b->final = false;
    b->base += b->in.n;
    b->in.n = 0;
    media_demux_jump(b->d, b->base);
    pthread_mutex_unlock(&b->lock);
}

/**
 * Drop a segment that was cut short; the next bytes start a new one.
 * @param b (MediaBuffer*)
 * @return (void)
 */
void media_buffer_abort(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    b->base += b->in.n;
    b->in.n = 0;
    media_demux_jump(b->d, b->base);
    new_group(b);
    pthread_mutex_unlock(&b->lock);
}

/**
 * Let the next frame start at a time, for appends with `sequence`.
 * @param b (MediaBuffer*)
 * @param at (f64)
 * @return (void)
 */
void media_buffer_restart(MediaBuffer* b, f64 at) {
    pthread_mutex_lock(&b->lock);
    b->group_start = at;
    pthread_mutex_unlock(&b->lock);
}

/**
 * Expect another kind of container from now on.
 * @param b (MediaBuffer*)
 * @return (void)
 */
void media_buffer_reset(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    media_demux_free(b->d);
    b->in.n    = 0;
    b->base    = 0;
    b->headers = 0;
    b->d       = media_demux_new((MediaReader){.ud = b, .read = appended});
    for (int i = 0; i < MEDIA_KINDS; i++)
        b->lane[i].track = -1;
    new_group(b);
    pthread_mutex_unlock(&b->lock);
}

/**
 * Remove a stretch of time, up to the key frame after it.
 * @param b (MediaBuffer*)
 * @param from (f64)
 * @param to (f64)
 * @return (void)
 */
void media_buffer_remove(MediaBuffer* b, f64 from, f64 to) {
    pthread_mutex_lock(&b->lock);
    for (int i = 0; i < MEDIA_KINDS; i++)
        lane_cut(b, &b->lane[i], from, to);
    pthread_mutex_unlock(&b->lock);
}

/**
 * Remove whole groups of pictures from the start: the group that holds a time stays, however long
 * it is.
 * @param b (MediaBuffer*)
 * @param before (f64)
 * @return (void)
 */
void media_buffer_evict(MediaBuffer* b, f64 before) {
    pthread_mutex_lock(&b->lock);
    f64 to = before;
    for (int i = 0; i < MEDIA_KINDS; i++) {
        const Lane* l = &b->lane[i];
        if (!l->f.n || !l->fmt || l->fmt->kind != MEDIA_VIDEO)
            continue;
        f64 key = 0;
        for (size_t k = 0; k < l->f.n && l->f.p[k].dts <= before; k++)
            if (l->f.p[k].key && l->f.p[k].pts <= before)
                key = l->f.p[k].pts;
        to = MIN(to, key);
    }
    for (int i = 0; i < MEDIA_KINDS && to > 0; i++)
        lane_cut(b, &b->lane[i], 0, to);
    pthread_mutex_unlock(&b->lock);
}

/**
 * Say whether the last frame is the end of it all.
 * @param b (MediaBuffer*)
 * @param ended (bool)
 * @return (void)
 */
void media_buffer_ended(MediaBuffer* b, bool ended) {
    pthread_mutex_lock(&b->lock);
    b->ended = ended;
    b->version++;
    pthread_mutex_unlock(&b->lock);
}

/**
 * Return how long a hole between frames still counts as none.
 * @param l (const Lane*)
 * @return (f64)
 */
static f64 lane_gap(const Lane* l) { return MAX(2 * l->longest, 0.05); }

/**
 * Bring b->spans up to date; the lock is held.
 * @param b (MediaBuffer*)
 * @return (void)
 */
static void measure(MediaBuffer* b) {
    if (b->spans_of == b->version)
        return;
    b->spans_of               = b->version;
    b->spans.n                = 0;
    f64 last                  = 0;
    bool first                = true;
    MediaSpans s[MEDIA_KINDS] = {0};
    for (int i = 0; i < MEDIA_KINDS; i++) {
        const Lane* l = &b->lane[i];
        for (size_t k = 0; k < l->f.n; k++)
            media_spans_add(&s[i], l->f.p[k].pts, l->f.p[k].pts + l->f.p[k].dur, lane_gap(l));
        if (s[i].n)
            last = MAX(last, vec_last(&s[i]).to);
    }
    for (int i = 0; i < MEDIA_KINDS; i++) {
        if (!b->lane[i].fmt)
            continue;
        if (b->ended && s[i].n)
            vec_last(&s[i]).to = last;
        if (first) {
            for (size_t k = 0; k < s[i].n; k++)
                vec_push(&b->spans, s[i].p[k]);
        } else
            media_spans_cut(&b->spans, &s[i]);
        first = false;
    }
    for (int i = 0; i < MEDIA_KINDS; i++)
        vec_free(&s[i]);
}

/**
 * Copy the stretches of time that can be played.
 * @param b (MediaBuffer*)
 * @param out (MediaSpans*)
 * @return (void)
 */
void media_buffer_spans(MediaBuffer* b, MediaSpans* out) {
    pthread_mutex_lock(&b->lock);
    measure(b);
    out->n = 0;
    for (size_t i = 0; i < b->spans.n; i++)
        vec_push(out, b->spans.p[i]);
    pthread_mutex_unlock(&b->lock);
}

/**
 * Return the size of all frames.
 * @param b (MediaBuffer*)
 * @return (size_t)
 */
size_t media_buffer_bytes(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    const size_t n = b->bytes + b->in.n;
    pthread_mutex_unlock(&b->lock);
    return n;
}

/**
 * Return when the last frame ends, 0 without one.
 * @param b (MediaBuffer*)
 * @return (f64)
 */
f64 media_buffer_end(MediaBuffer* b) {
    f64 end = 0;
    pthread_mutex_lock(&b->lock);
    for (int i = 0; i < MEDIA_KINDS; i++) {
        const Lane* l = &b->lane[i];
        for (size_t k = l->f.n > 32 ? l->f.n - 32 : 0; k < l->f.n; k++)
            end = MAX(end, l->f.p[k].pts + l->f.p[k].dur);
    }
    pthread_mutex_unlock(&b->lock);
    return end;
}

/**
 * Tell whether a header was read.
 * @param b (MediaBuffer*)
 * @return (bool)
 */
bool media_buffer_ready(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    const bool yes = b->headers > 0;
    pthread_mutex_unlock(&b->lock);
    return yes;
}

/**
 * Tell whether a segment has begun and not ended.
 * @param b (MediaBuffer*)
 * @return (bool)
 */
bool media_buffer_open(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    const bool yes = b->in.n > 0;
    pthread_mutex_unlock(&b->lock);
    return yes;
}

/**
 * Tell whether something in it is encrypted for a DRM system.
 * @param b (MediaBuffer*)
 * @return (bool)
 */
bool media_buffer_protected(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    const bool yes = b->protected;
    pthread_mutex_unlock(&b->lock);
    return yes;
}

/**
 * Return the duration that the header names, NAN when it does not.
 * @param b (MediaBuffer*)
 * @return (f64)
 */
f64 media_buffer_duration(MediaBuffer* b) {
    pthread_mutex_lock(&b->lock);
    const f64 t = media_demux_duration(b->d);
    pthread_mutex_unlock(&b->lock);
    return t;
}

/**
 * Return the format of the pictures or the sound, borrowed; NULL when there is none.
 * @param b (MediaBuffer*)
 * @param k (MediaKind)
 * @return (MediaFormat*)
 */
MediaFormat* media_buffer_format(MediaBuffer* b, MediaKind k) {
    pthread_mutex_lock(&b->lock);
    MediaFormat* f = b->lane[k].fmt;
    pthread_mutex_unlock(&b->lock);
    return f;
}

enum { MAX_BUFFERS = 16 };

typedef struct Cursor {
    f64 dts, end;
    f64 want;
    MediaFormat* fmt;
} Cursor;

typedef struct BufferFeed {
    MediaBuffer* b[MAX_BUFFERS];
    int n;
    Cursor c[MEDIA_KINDS];
} BufferFeed;

/**
 * Return the buffer with the pictures or the sound, NULL when none has them.
 * @param f (const BufferFeed*)
 * @param k (MediaKind)
 * @return (MediaBuffer*)
 */
static MediaBuffer* source_of(const BufferFeed* f, MediaKind k) {
    for (int i = 0; i < f->n; i++)
        if (media_buffer_format(f->b[i], k))
            return f->b[i];
    return NULL;
}

/**
 * Return the frame to start with after a jump; the number of frames when it is not there yet.
 * @param l (const Lane*)
 * @param t (f64)
 * @return (size_t)
 */
static size_t entry(const Lane* l, f64 t) {
    const f64 gap = lane_gap(l);
    size_t i = lane_find(l, t + 1e-6), best = l->f.n;
    for (size_t k = MIN(i + 32, l->f.n); k-- > 0;) {
        const MediaPacket* p = &l->f.p[k];
        if (p->pts <= t + 1e-6 && (p->pts + p->dur > t || p->pts + p->dur + gap >= t)) {
            best = k;
            break;
        }
        if (p->dts < t - 2)
            break;
    }
    if (best == l->f.n) {
        if (l->f.n && l->f.p[0].pts > t && l->f.p[0].pts - t < MEDIA_START_GAP)
            best = 0;
        else if (i < l->f.n && l->f.p[i].pts - t < gap)
            best = i;
        else
            return best;
    }
    while (best > 0 && !l->f.p[best].key)
        best--;
    return best;
}

/**
 * Return which frame follows the last one read; the number of frames when it is not there.
 * @param l (const Lane*)
 * @param c (const Cursor*)
 * @return (size_t)
 */
static size_t following(const Lane* l, const Cursor* c) {
    if (isnan(c->dts))
        return entry(l, c->want);
    size_t i = lane_find(l, c->dts + 1e-7);
    if (i == l->f.n || l->f.p[i].dts - c->end > lane_gap(l))
        return l->f.n;
    if (!l->f.p[i].key && !media_format_same(l->f.p[i].fmt, c->fmt))
        while (i > 0 && !l->f.p[i].key)
            i--;
    return i;
}

/**
 * MediaFeed.next: a copy of the next frame.
 * @param ud (void*)
 * @param k (MediaKind)
 * @param out (MediaPacket*)
 * @return (int)
 */
static int feed_next(void* ud, MediaKind k, MediaPacket* out) {
    BufferFeed* f  = ud;
    Cursor* c      = &f->c[k];
    MediaBuffer* b = source_of(f, k);
    if (!b)
        return MEDIA_WAIT;
    pthread_mutex_lock(&b->lock);
    const Lane* l  = &b->lane[k];
    const size_t i = following(l, c);
    int st         = MEDIA_OK;
    if (i == l->f.n) {
        const f64 end   = l->f.n ? l->f.p[l->f.n - 1].dts : -INFINITY;
        const bool past = isnan(c->dts) ? c->want > end : c->dts >= end;
        st              = b->ended && past ? MEDIA_END : MEDIA_WAIT;
    } else {
        const MediaPacket* p = &l->f.p[i];
        *out                 = *p;
        out->data            = xmalloc(p->n + 1);
        memcpy(out->data, p->data, p->n);
        media_format_ref(out->fmt);
        c->dts = p->dts;
        c->end = p->dts + p->dur;
        media_format_unref(c->fmt);
        c->fmt = media_format_ref(p->fmt);
    }
    pthread_mutex_unlock(&b->lock);
    return st;
}

/**
 * MediaFeed.seek.
 * @param ud (void*)
 * @param t (f64)
 * @return (int)
 */
static int feed_seek(void* ud, f64 t) {
    BufferFeed* f = ud;
    for (int i = 0; i < MEDIA_KINDS; i++) {
        f->c[i].dts  = NAN;
        f->c[i].want = t;
    }
    return MEDIA_OK;
}

/**
 * MediaFeed.has.
 * @param ud (void*)
 * @param k (MediaKind)
 * @return (bool)
 */
static bool feed_has(void* ud, MediaKind k) { return source_of(ud, k) != NULL; }

/**
 * MediaFeed.skip: nothing is kept for a player anyway.
 * @param ud (void*)
 * @param k (MediaKind)
 * @param on (bool)
 * @return (void)
 */
static void feed_skip(void* ud, MediaKind k, bool on) {
    UNUSED(ud);
    UNUSED(k);
    UNUSED(on);
}

/**
 * MediaFeed.free.
 * @param ud (void*)
 * @return (void)
 */
static void feed_free(void* ud) {
    BufferFeed* f = ud;
    for (int i = 0; i < f->n; i++)
        media_buffer_unref(f->b[i]);
    for (int i = 0; i < MEDIA_KINDS; i++)
        media_format_unref(f->c[i].fmt);
    free(f);
}

/**
 * Make a feed of buffers, of which it holds references.
 * @param b (MediaBuffer* const*)
 * @param n (int)
 * @return (MediaFeed)
 */
MediaFeed media_buffer_feed(MediaBuffer* const* b, int n) {
    BufferFeed* f = xcalloc(1, sizeof *f);
    f->n          = MIN(n, MAX_BUFFERS);
    for (int i = 0; i < f->n; i++)
        f->b[i] = media_buffer_ref(b[i]);
    feed_seek(f, 0);
    return (MediaFeed){f, feed_next, feed_seek, feed_has, feed_skip, feed_free};
}
