#include "play.h"
#include <pthread.h>
#include <time.h>

enum { MAX_PICTURES = 24, AHEAD = 5, HELD = 16 };

#define RING_S 1.0
#define PRIME_S 0.12
#define REFILL_S 0.35

typedef struct Lane {
    bool on, end, wait;
    f64 fed;
    f64 had;
    MediaFormat* fmt;
} Lane;

struct MediaPlayer {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    int refs;
    void (*news)(void* ud);
    void* ud;
    MediaFeed feed;
    bool dead, play, seen, resized, keep_pitch, seek;
    f64 rate, volume, seek_to, length;
    int view_w, view_h;
    bool fed;
    bool running, stalled;
    f64 base, base_at, pulled, pulled_at, latency;
    f32* ring;
    size_t cap, at, n;
    f64 ring_t;
    int hz, channels;
    void* sink;
    MediaTap* tap;
    bool tapped;
    bool null_sink, joined;
    f32 *piece, *input;
    size_t piece_at, piece_n;
    Stretch stretch;
    f64 fraction;
    MediaFrame* q[MAX_PICTURES];
    int nq, flying;
    MediaFrame* shown;
    bool shown_seen;
    f64 until;
    u32 drawn, dropped;
    int w, h;
    Lane lane[MEDIA_KINDS];
    void* video;
    SoundDecoder* sound;
    bool rejoin, restart, ready, ended, failed;
    int refused;
    MediaState told;
};

/**
 * Return when the sound in the ring ends.
 * @param p (const MediaPlayer*)
 * @return (f64)
 */
static f64 ring_end(const MediaPlayer* p) { return p->ring_t + (p->hz ? (f64)p->n / p->hz : 0); }

/**
 * Return how far the time may go with what is there.
 * @param p (const MediaPlayer*)
 * @return (f64)
 */
static f64 limit(const MediaPlayer* p) {
    const Lane *v = &p->lane[MEDIA_VIDEO], *a = &p->lane[MEDIA_AUDIO];
    f64 t = INFINITY;
    if (v->on && v->wait && !v->end)
        t = p->until;
    if (a->on && !a->end && p->joined)
        t = MIN(t, ring_end(p));
    if ((v->on || a->on) && (!v->on || v->end) && (!a->on || a->end))
        t = MAX(v->on ? p->until : -INFINITY, a->on ? ring_end(p) : -INFINITY);
    return p->length > 0 ? MIN(t, p->length) : t;
}

/**
 * Return the time of playback; the lock is held.
 * @param p (const MediaPlayer*)
 * @param now (f64)
 * @return (f64)
 */
static f64 time_at(const MediaPlayer* p, f64 now) {
    if (!p->running)
        return p->base;
    f64 t;
    if (p->joined && p->sink && !(p->lane[MEDIA_AUDIO].end && !p->n))
        t = p->pulled + (now - p->pulled_at - p->latency) / 1000 * p->rate;
    else
        t = p->base + (now - p->base_at) / 1000 * p->rate;
    return MAX(p->base, MIN(t, MAX(limit(p), p->base)));
}

/**
 * Let the time stand still, or go on from where it is; the lock is held.
 * @param p (MediaPlayer*)
 * @param on (bool)
 * @return (void)
 */
static void run(MediaPlayer* p, bool on) {
    const f64 now = now_ms();
    p->base       = time_at(p, now);
    p->base_at    = now;
    p->pulled     = p->base;
    p->pulled_at  = now;
    p->running    = on;
}

/**
 * Take frames out of the ring; the lock is held.
 * @param p (MediaPlayer*)
 * @param out (f32*) NULL: to throw them away
 * @param want (size_t)
 * @return (size_t) how many there were
 */
static size_t ring_take(MediaPlayer* p, f32* out, size_t want) {
    const size_t n = MIN(want, p->n), c = (size_t)p->channels, first = MIN(n, p->cap - p->at);
    if (out && n) {
        memcpy(out, p->ring + p->at * c, first * c * sizeof *out);
        memcpy(out + first * c, p->ring, (n - first) * c * sizeof *out);
    }
    p->at = p->cap ? (p->at + n) % p->cap : 0;
    p->n -= n;
    p->ring_t += (f64)n / p->hz;
    return n;
}

/**
 * Copy frames from the start of the ring and leave them there; the lock is held.
 * @param p (const MediaPlayer*)
 * @param out (f32*)
 * @param n (size_t) not more than there are
 * @return (void)
 */
static void ring_peek(const MediaPlayer* p, f32* out, size_t n) {
    const size_t c = (size_t)p->channels, first = MIN(n, p->cap - p->at);
    memcpy(out, p->ring + p->at * c, first * c * sizeof *out);
    memcpy(out + first * c, p->ring, (n - first) * c * sizeof *out);
}

/**
 * Fill with sound at another rate and the same pitch; the lock is held.
 * @param p (MediaPlayer*)
 * @param out (f32*)
 * @param want (size_t)
 * @return (size_t)
 */
static size_t pull_stretched(MediaPlayer* p, f32* out, size_t want) {
    size_t done    = 0;
    const size_t c = (size_t)p->channels, needs = stretch_needs(&p->stretch);
    while (done < want) {
        if (p->piece_at == p->piece_n) {
            if (p->n < needs) {
                if (!p->lane[MEDIA_AUDIO].end || !p->n)
                    break;
                memset(p->input, 0, needs * c * sizeof *p->input);
            }
            ring_peek(p, p->input, MIN(needs, p->n));
            ring_take(p, NULL, stretch_run(&p->stretch, p->input, p->rate, p->piece));
            p->piece_at = 0;
            p->piece_n  = stretch_gives(&p->stretch);
        }
        const size_t n = MIN(want - done, p->piece_n - p->piece_at);
        memcpy(out + done * c, p->piece + p->piece_at * c, n * c * sizeof *out);
        p->piece_at += n;
        done += n;
    }
    return done;
}

/**
 * Fill with sound at another rate and pitch; the lock is held.
 * @param p (MediaPlayer*)
 * @param out (f32*)
 * @param want (size_t)
 * @return (size_t)
 */
static size_t pull_resampled(MediaPlayer* p, f32* out, size_t want) {
    const size_t c = (size_t)p->channels;
    size_t i       = 0;
    for (; i < want && p->n > 1; i++) {
        const f32 *a = p->ring + p->at * c, *b = p->ring + (p->at + 1) % p->cap * c;
        for (size_t k = 0; k < c; k++)
            out[i * c + k] = a[k] + (b[k] - a[k]) * (f32)p->fraction;
        p->fraction += p->rate;
        const f64 whole = floor(p->fraction);
        p->fraction -= whole;
        ring_take(p, NULL, (size_t)whole);
    }
    return i;
}

/**
 * MediaPlatform.sink_open's pull: fill n frames, with silence where there is nothing.
 * @param ud (void*)
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void pull(void* ud, f32* out, int n) {
    MediaPlayer* p = ud;
    size_t done    = 0;
    pthread_mutex_lock(&p->lock);
    const size_t c = (size_t)p->channels;
    if (p->running && p->joined) {
        const f64 pending = p->rate * (f64)(p->piece_n - p->piece_at) / p->hz;
        p->pulled         = p->ring_t - (p->rate == 1 || !p->keep_pitch ? 0 : pending);
        p->pulled_at      = now_ms();
        if (p->rate == 1) {
            done = ring_take(p, out, (size_t)n);
            stretch_reset(&p->stretch);
            p->piece_at = p->piece_n = 0;
        } else if (p->keep_pitch)
            done = pull_stretched(p, out, (size_t)n);
        else
            done = pull_resampled(p, out, (size_t)n);
        const f32 v = p->rate > 4 || p->rate < 0.25 ? 0 : (f32)p->volume;
        for (size_t i = 0; v != 1 && i < done * c; i++)
            out[i] *= v;
        if ((f64)p->n < p->hz * RING_S / 2)
            pthread_cond_signal(&p->wake);
    }
    pthread_mutex_unlock(&p->lock);
    memset(out + done * c, 0, ((size_t)n - done) * c * sizeof *out);
}

/**
 * Drop the pictures that wait to be shown; the lock is held.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void drop_pictures(MediaPlayer* p) {
    for (int i = 0; i < p->nq; i++)
        media_frame_unref(p->q[i]);
    p->nq = 0;
}

/**
 * MediaPlatform.video_open's out: put a picture where its time has it, on a thread of the decoder.
 * @param ud (void*)
 * @param f (MediaFrame*) taken; NULL: it could not be decoded
 * @return (void)
 */
static void decoded(void* ud, MediaFrame* f) {
    MediaPlayer* p = ud;
    pthread_mutex_lock(&p->lock);
    p->flying--;
    p->refused = f ? 0 : p->refused + 1;
    if (f && p->nq == MAX_PICTURES) {
        media_frame_unref(p->q[0]);
        memmove(p->q, p->q + 1, (size_t)--p->nq * sizeof *p->q);
    }
    if (f) {
        int i = p->nq;
        while (i > 0 && p->q[i - 1]->pts > f->pts)
            i--;
        memmove(p->q + i + 1, p->q + i, (size_t)(p->nq - i) * sizeof *p->q);
        p->q[i] = f;
        p->nq++;
        p->until = MAX(p->until, f->pts + f->dur);
    }
    pthread_cond_signal(&p->wake);
    pthread_mutex_unlock(&p->lock);
}

/**
 * Close the decoder of pictures; without the lock, as it may wait for pictures under way.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void close_video(MediaPlayer* p) {
    if (!p->video)
        return;
    media_platform()->video_wait(p->video);
    media_platform()->video_close(p->video);
    p->video = NULL;
}

/**
 * Note that the media cannot be played; without the lock.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void fail(MediaPlayer* p) {
    pthread_mutex_lock(&p->lock);
    p->failed = true;
    pthread_mutex_unlock(&p->lock);
}

/**
 * Have a decoder for the format of a packet.
 * @param p (MediaPlayer*)
 * @param k (const MediaPacket*)
 * @return (bool)
 */
static bool ready_video(MediaPlayer* p, const MediaPacket* k) {
    Lane* l = &p->lane[MEDIA_VIDEO];
    if (p->video && media_format_same(l->fmt, k->fmt))
        return true;
    const MediaPlatform* m = media_platform();
    if (!k->key)
        return false;
    close_video(p);
    media_format_unref(l->fmt);
    l->fmt   = media_format_ref(k->fmt);
    p->video = m->video_open && !k->fmt->encrypted ? m->video_open(k->fmt, decoded, p) : NULL;
    if (p->video && m->video_size)
        m->video_size(p->video, p->view_w, p->view_h);
    return p->video != NULL;
}

/**
 * Drop pictures that nobody fetched while they were to be seen; the lock is held.
 * @param p (MediaPlayer*)
 * @param now (f64) time of playback
 * @return (void)
 */
static void drop_late(MediaPlayer* p, f64 now) {
    int n = 0;
    while (n + 1 < p->nq && p->q[n + 1]->pts <= now)
        media_frame_unref(p->q[n++]);
    p->dropped += (u32)n;
    p->nq -= n;
    memmove(p->q, p->q + n, (size_t)p->nq * sizeof *p->q);
}

/**
 * Tell whether as many pictures as are ever decoded ahead are there; the lock is held.
 * @param p (const MediaPlayer*)
 * @param now (f64) time of playback
 * @param coming (int) those that count as if they were
 * @return (bool)
 */
static bool far_enough(const MediaPlayer* p, f64 now, int coming) {
    int ahead = coming;
    for (int i = 0; i < p->nq; i++)
        ahead += p->q[i]->pts > now;
    return ahead >= (p->w > 3000 ? AHEAD - 1 : AHEAD);
}

/**
 * Tell whether another picture is wanted now; the lock is held.
 * @param p (const MediaPlayer*)
 * @param now (f64) time of playback
 * @return (bool)
 */
static bool wants_picture(const MediaPlayer* p, f64 now) {
    const Lane* l = &p->lane[MEDIA_VIDEO];
    if (!l->on || l->end || p->failed || p->nq + p->flying >= MAX_PICTURES - 2)
        return false;
    return !far_enough(p, now, media_platform()->holds ? MAX(p->flying - HELD, 0) : p->flying);
}

/**
 * Read and decode the next picture when one is wanted.
 * @param p (MediaPlayer*)
 * @return (bool) false when there is nothing to do
 */
static bool video_step(MediaPlayer* p) {
    Lane* l = &p->lane[MEDIA_VIDEO];
    MediaPacket k;
    pthread_mutex_lock(&p->lock);
    const f64 now = time_at(p, now_ms());
    drop_late(p, now);
    const bool want = wants_picture(p, now), fresh = !p->ready;
    const bool size = p->resized;
    p->resized      = false;
    pthread_mutex_unlock(&p->lock);
    if (size && p->video && media_platform()->video_size)
        media_platform()->video_size(p->video, p->view_w, p->view_h);
    if (!want || l->wait)
        return false;
    const int st = p->feed.next(p->feed.ud, MEDIA_VIDEO, &k);
    pthread_mutex_lock(&p->lock);
    l->wait = st == MEDIA_WAIT;
    l->end  = st == MEDIA_END || st == MEDIA_BAD;
    pthread_mutex_unlock(&p->lock);
    if ((st == MEDIA_END || st == MEDIA_BAD) && p->video && media_platform()->holds)
        media_platform()->video_wait(p->video);
    if (st != MEDIA_OK)
        return st != MEDIA_WAIT;
    const bool again = k.dts <= l->fed;
    if (again && media_format_same(l->fmt, k.fmt)) {
        media_packet_free(&k);
        return true;
    }
    if (again)
        l->had = MAX(l->had, l->fed);
    l->fed = k.dts;
    if (!ready_video(p, &k)) {
        if (k.key)
            fail(p);
        media_packet_free(&k);
        return !p->failed;
    }
    const bool show = k.dts > l->had && (k.pts + k.dur > now - 1e-6 || (fresh && k.dur <= 0));
    pthread_mutex_lock(&p->lock);
    p->flying += show;
    p->dropped += !show && !fresh && k.dts > l->had;
    pthread_mutex_unlock(&p->lock);
    if (!media_platform()->video_decode(p->video, &k, show) && show)
        decoded(p, NULL);
    media_packet_free(&k);
    if (p->refused > 30)
        fail(p);
    return true;
}

/**
 * Close the output of sound; without the lock.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void close_sink(MediaPlayer* p) {
    void* s = p->sink;
    if (!s)
        return;
    if (p->tapped)
        tap_join(s, 0, 0, NULL, p);
    else if (p->null_sink)
        null_sink_close(s);
    else
        media_platform()->sink_close(s);
    pthread_mutex_lock(&p->lock);
    run(p, p->running);
    p->sink = NULL;
    pthread_mutex_unlock(&p->lock);
}

/**
 * Open the output of sound; the player goes on without one when there is none.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void open_sink(MediaPlayer* p) {
    const MediaPlatform* m = media_platform();
    f64 latency            = 0;
    void* s                = NULL;
    pthread_mutex_lock(&p->lock);
    MediaTap* tap = p->tap;
    pthread_mutex_unlock(&p->lock);
    if (tap)
        s = tap;
    else if (!media_silent() && m->sink_open)
        s = m->sink_open(p->hz, p->channels, "", pull, p, &latency);
    const bool none = !s;
    if (none)
        s = null_sink_open(p->hz, p->channels, pull, p);
    pthread_mutex_lock(&p->lock);
    p->null_sink = none;
    p->tapped    = tap != NULL;
    p->latency   = latency;
    run(p, p->running);
    p->sink = s;
    pthread_mutex_unlock(&p->lock);
    if (tap)
        tap_join(tap, p->hz, p->channels, pull, p);
}

/**
 * Have a decoder and a ring for the format of a packet.
 * @param p (MediaPlayer*)
 * @param f (MediaFormat*)
 * @return (bool)
 */
static bool ready_sound(MediaPlayer* p, MediaFormat* f) {
    Lane* l = &p->lane[MEDIA_AUDIO];
    if (p->sound && media_format_same(l->fmt, f))
        return true;
    sound_decoder_free(p->sound);
    p->sound = sound_decoder_new(f);
    media_format_unref(l->fmt);
    l->fmt = media_format_ref(f);
    if (!p->sound)
        return false;
    const int channels = MIN(f->channels, 2);
    if (p->ring && f->rate == p->hz && channels == p->channels)
        return true;
    close_sink(p);
    pthread_mutex_lock(&p->lock);
    p->ring_t   = ring_end(p);
    p->hz       = f->rate;
    p->channels = channels;
    p->cap      = (size_t)(f->rate * (RING_S + 0.5));
    p->at = p->n = 0;
    free(p->ring);
    free(p->piece);
    free(p->input);
    stretch_init(&p->stretch, p->hz, channels);
    p->ring     = xcalloc(p->cap * (size_t)channels, sizeof(f32));
    p->piece    = xcalloc(stretch_gives(&p->stretch) * (size_t)channels, sizeof(f32));
    p->input    = xcalloc(stretch_needs(&p->stretch) * (size_t)channels, sizeof(f32));
    p->piece_at = p->piece_n = 0;
    pthread_mutex_unlock(&p->lock);
    return true;
}

/**
 * Append frames to the ring, or silence; the lock is held.
 * @param p (MediaPlayer*)
 * @param in (const f32*) NULL: silence
 * @param n (size_t)
 * @return (void)
 */
static void ring_put(MediaPlayer* p, const f32* in, size_t n) {
    const size_t c = (size_t)p->channels;
    n              = MIN(n, p->cap - p->n);
    while (n) {
        const size_t at = (p->at + p->n) % p->cap, part = MIN(n, p->cap - at);
        if (in) {
            memcpy(p->ring + at * c, in, part * c * sizeof *in);
            in += part * c;
        } else
            memset(p->ring + at * c, 0, part * c * sizeof *p->ring);
        p->n += part;
        n -= part;
    }
}

/**
 * Put decoded sound where its time has it: what is over is cut, a hole is filled with silence.
 * @param p (MediaPlayer*)
 * @param t (f64) of the first frame
 * @param in (const f32*)
 * @param n (int)
 * @return (void)
 */
static void place_sound(MediaPlayer* p, f64 t, const f32* in, int n) {
    pthread_mutex_lock(&p->lock);
    if (p->restart) {
        const f64 now = time_at(p, now_ms());
        if (t + (f64)n / p->hz <= now) {
            pthread_mutex_unlock(&p->lock);
            return;
        }
        p->restart = false;
        p->at = p->n = 0;
        p->ring_t    = MAX(t, now);
        if (t > now && t - now < RING_S / 2)
            p->ring_t = now;
    }
    const f64 hole = t - ring_end(p);
    i64 skip       = 0;
    if (hole > 0.02 && hole < 60)
        ring_put(p, NULL, (size_t)(hole * p->hz));
    else if (hole >= 60)
        p->ring_t += hole;
    else if (hole < -0.02)
        skip = (i64)(-hole * p->hz);
    if (skip < n)
        ring_put(p, in + skip * p->channels, (size_t)(n - skip));
    pthread_mutex_unlock(&p->lock);
}

/**
 * Read and decode the next stretch of sound when there is room.
 * @param p (MediaPlayer*)
 * @return (bool) false when there is nothing to do
 */
static bool audio_step(MediaPlayer* p) {
    Lane* l = &p->lane[MEDIA_AUDIO];
    pthread_mutex_lock(&p->lock);
    const bool want = l->on && !l->end && !l->wait && !p->failed && (f64)p->n <= p->hz * RING_S;
    pthread_mutex_unlock(&p->lock);
    if (!want)
        return false;
    MediaPacket k;
    const int st = p->feed.next(p->feed.ud, MEDIA_AUDIO, &k);
    pthread_mutex_lock(&p->lock);
    l->wait = st == MEDIA_WAIT;
    l->end  = st == MEDIA_END || st == MEDIA_BAD;
    pthread_mutex_unlock(&p->lock);
    if (st != MEDIA_OK)
        return st != MEDIA_WAIT;
    if (k.dts > l->fed) {
        l->fed = k.dts;
        if (ready_sound(p, k.fmt)) {
            const int n = sound_decode(p->sound, str_n(k.data, k.n));
            if (n > 0) {
                sound_mix(p->sound->out, k.fmt->channels, n, p->sound->out);
                place_sound(p, k.pts, p->sound->out, n);
            }
        } else {
            pthread_mutex_lock(&p->lock);
            l->end = true;
            pthread_mutex_unlock(&p->lock);
        }
    }
    media_packet_free(&k);
    return true;
}

/**
 * Start over at another time.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void do_seek(MediaPlayer* p) {
    if (p->video)
        media_platform()->video_wait(p->video);
    sound_decoder_free(p->sound);
    p->sound = NULL;
    pthread_mutex_lock(&p->lock);
    drop_pictures(p);
    p->seek    = false;
    p->running = false;
    p->base    = p->length > 0 ? MIN(p->seek_to, p->length) : p->seek_to;
    p->base_at = now_ms();
    p->ready = p->ended = p->stalled = p->joined = false;
    p->restart                                   = true;
    p->rejoin                                    = true;
    p->told                                      = (MediaState){.seeking = true};
    p->at = p->n = 0;
    p->ring_t    = p->base;
    p->until     = p->base;
    p->piece_at = p->piece_n = 0;
    stretch_reset(&p->stretch);
    for (int i = 0; i < MEDIA_KINDS; i++)
        p->lane[i] = (Lane){.on = false, .fed = -INFINITY, .had = -INFINITY, .fmt = p->lane[i].fmt};
    pthread_mutex_unlock(&p->lock);
}

/**
 * Tell whether only the pictures say when a file is over.
 * @param p (const MediaPlayer*)
 * @return (bool)
 */
static bool only_clue(const MediaPlayer* p) { return p->length <= 0 && !p->lane[MEDIA_AUDIO].on; }

/**
 * Turn the reading of a kind on or off by what is asked for.
 * @param p (MediaPlayer*)
 * @param k (MediaKind)
 * @return (void)
 */
static void turn(MediaPlayer* p, MediaKind k) {
    Lane* l        = &p->lane[k];
    const bool has = p->feed.has(p->feed.ud, k);
    pthread_mutex_lock(&p->lock);
    const bool on = has && (k == MEDIA_AUDIO ? p->volume > 0 && p->rate > 0
                                             : p->seen || !p->ready || only_clue(p));
    if (on == l->on) {
        pthread_mutex_unlock(&p->lock);
        return;
    }
    const f64 now = time_at(p, now_ms());
    if (k == MEDIA_AUDIO) {
        run(p, p->running);
        p->joined  = false;
        p->restart = true;
        p->at = p->n = 0;
        p->ring_t    = now;
    }
    l->on = on;
    if (on) {
        l->end  = false;
        l->wait = false;
        l->fed = l->had = -INFINITY;
        p->rejoin       = true;
        if (k == MEDIA_VIDEO)
            p->until = now;
    }
    pthread_mutex_unlock(&p->lock);
    p->feed.skip(p->feed.ud, k, !on);
    if (on || k == MEDIA_VIDEO)
        return;
    close_sink(p);
    sound_decoder_free(p->sound);
    p->sound = NULL;
}

/**
 * Bring the feed to the present after a jump, or when a kind came back.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void do_rejoin(MediaPlayer* p) {
    pthread_mutex_lock(&p->lock);
    const f64 now = time_at(p, now_ms());
    pthread_mutex_unlock(&p->lock);
    const int st = p->feed.seek(p->feed.ud, now);
    if (st == MEDIA_WAIT) {
        pthread_mutex_lock(&p->lock);
        for (int i = 0; i < MEDIA_KINDS; i++)
            p->lane[i].wait |= p->lane[i].on;
        pthread_mutex_unlock(&p->lock);
        return;
    }
    p->rejoin = false;
    pthread_mutex_lock(&p->lock);
    for (int i = 0; i < MEDIA_KINDS; i++)
        p->lane[i].wait = false;
    pthread_mutex_unlock(&p->lock);
    if (st != MEDIA_OK)
        fail(p);
}

/**
 * Tell whether there is enough to start at a time; the lock is held.
 * @param p (const MediaPlayer*)
 * @param t (f64)
 * @param sound (f64) seconds that are wanted
 * @return (bool)
 */
static bool primed(const MediaPlayer* p, f64 t, f64 sound) {
    const Lane *v = &p->lane[MEDIA_VIDEO], *a = &p->lane[MEDIA_AUDIO];
    if (p->rejoin)
        return false;
    if (v->on && !v->end) {
        const bool covers = p->nq && (p->q[p->nq - 1]->pts + p->q[p->nq - 1]->dur > t || p->nq > 6);
        const bool stays  = !p->stalled && p->shown && p->shown->pts <= t &&
                            p->shown->pts + p->shown->dur > t && p->ready;
        if (!covers && !stays)
            return false;
        if (p->stalled && p->until < t + 0.2 * MIN(p->rate, 1) && !far_enough(p, t, 0))
            return false;
    }
    return !a->on || a->end || (p->hz && (f64)p->n >= p->hz * sound);
}

/**
 * Note that everything was played; the lock is held.
 * @param p (MediaPlayer*)
 * @param t (f64) now
 * @param end (f64) up to where there is something
 * @return (void)
 */
static void note_end(MediaPlayer* p, f64 t, f64 end) {
    const Lane *v = &p->lane[MEDIA_VIDEO], *a = &p->lane[MEDIA_AUDIO];
    const bool over = (!v->on || v->end) && (!a->on || a->end) && !p->flying && !p->rejoin;
    const bool late = p->length > 0 && t >= p->length - 1e-4;
    if (!p->ready || p->ended || !isfinite(end) || t < end - 1e-4 || !(over || late))
        return;
    run(p, false);
    p->base  = t;
    p->ended = true;
}

/**
 * Stop the time when the next part has not come yet, and let it go on once enough is there; the
 * lock is held.
 * @param p (MediaPlayer*)
 * @param t (f64) now
 * @param end (f64) up to where there is something
 * @return (void)
 */
static void note_stall(MediaPlayer* p, f64 t, f64 end) {
    const Lane *v = &p->lane[MEDIA_VIDEO], *a = &p->lane[MEDIA_AUDIO];
    const bool dry = (v->on && v->wait) || (a->on && a->wait && p->joined && !p->n);
    if (!p->stalled && p->ready && !p->ended && t >= end - 0.005 && dry) {
        p->stalled = true;
        run(p, false);
    }
    if (p->stalled && primed(p, t, REFILL_S))
        p->stalled = false;
}

/**
 * Have the sound set in at the present; the lock is held.
 * @param p (MediaPlayer*)
 * @param t (f64) now
 * @return (void)
 */
static void join_sound(MediaPlayer* p, f64 t) {
    if (p->joined || !p->hz || (!p->lane[MEDIA_AUDIO].end && (f64)p->n < p->hz * PRIME_S))
        return;
    if (t > p->ring_t)
        ring_take(p, NULL, (size_t)((t - p->ring_t) * p->hz));
    run(p, p->running);
    if (!p->n)
        return;
    p->joined    = true;
    p->pulled    = p->base;
    p->pulled_at = now_ms() + p->latency;
}

/**
 * Decide whether the time runs; the lock is held.
 * @param p (MediaPlayer*)
 * @return (bool) the output of sound has to be opened first
 */
static bool decide(MediaPlayer* p) {
    const f64 t = time_at(p, now_ms()), end = limit(p);
    const Lane *v = &p->lane[MEDIA_VIDEO], *a = &p->lane[MEDIA_AUDIO];
    if (!p->ready && primed(p, t, PRIME_S) && (v->on || a->on || p->length > 0))
        p->ready = true;
    note_end(p, t, end);
    note_stall(p, t, end);
    const bool go = p->play && p->ready && !p->ended && !p->stalled && p->rate > 0 && !p->seek;
    if (go && a->on && p->hz && !p->sink)
        return true;
    if (go && a->on)
        join_sound(p, t);
    if (go != p->running)
        run(p, go);
    return false;
}

/**
 * Tell the owner when something it should know has changed; without the lock.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void tell(MediaPlayer* p) {
    MediaState s;
    media_player_state(p, &s);
    pthread_mutex_lock(&p->lock);
    const MediaState* o = &p->told;
    const bool same     = s.ready == o->ready && s.ended == o->ended && s.waiting == o->waiting &&
                          s.failed == o->failed && s.seeking == o->seeking && s.w == o->w &&
                          s.h == o->h && s.audible == o->audible;
    p->told             = s;
    if (!same && p->news && !p->dead)
        p->news(p->ud);
    pthread_mutex_unlock(&p->lock);
}

/**
 * Return for how long the thread may sleep: until sound or pictures run short, or the end.
 * @param p (const MediaPlayer*)
 * @return (f64) ms, INFINITY when only news can wake it
 */
static f64 idle_time(const MediaPlayer* p) {
    if (!p->running)
        return INFINITY;
    const f64 t = time_at(p, now_ms()), end = limit(p);
    f64 wait = isfinite(end) ? end - t : INFINITY;
    if (p->lane[MEDIA_VIDEO].on && !p->lane[MEDIA_VIDEO].end && !p->lane[MEDIA_VIDEO].wait)
        for (int i = 0; i < p->nq; i++)
            if (p->q[i]->pts > t) {
                wait = MIN(wait, p->q[i]->pts - t);
                break;
            }
    if (p->joined && !p->lane[MEDIA_AUDIO].end)
        wait = MIN(wait, MAX(ring_end(p) - t - RING_S / 2, 0.02));
    return MAX(wait / p->rate * 1000, 1);
}

/**
 * Sleep until there is something to do; the lock is held.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void doze(MediaPlayer* p) {
    const f64 ms = idle_time(p);
    if (!isfinite(ms)) {
        pthread_cond_wait(&p->wake, &p->lock);
        return;
    }
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    const f64 at = (f64)t.tv_nsec + MIN(ms, 60000) * 1e6;
    t.tv_sec += (time_t)(at / 1e9);
    t.tv_nsec = (long)fmod(at, 1e9);
    pthread_cond_timedwait(&p->wake, &p->lock, &t);
}

/**
 * Drop a reference to a player; the last one frees it.
 * @param p (MediaPlayer*)
 * @return (void)
 */
static void unref(MediaPlayer* p) {
    if (__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL))
        return;
    drop_pictures(p);
    media_frame_unref(p->shown);
    media_tap_unref(p->tap);
    pthread_cond_destroy(&p->wake);
    pthread_mutex_destroy(&p->lock);
    free(p);
}

/**
 * The thread of a player.
 * @param ud (void*)
 * @return (void*)
 */
static void* work(void* ud) {
    MediaPlayer* p = ud;
    pthread_mutex_lock(&p->lock);
    while (!p->dead) {
        const bool seek = p->seek;
        if (p->fed) {
            p->fed = false;
            for (int i = 0; i < MEDIA_KINDS; i++)
                p->lane[i].wait = p->lane[i].end = false;
        }
        pthread_mutex_unlock(&p->lock);
        if (seek)
            do_seek(p);
        turn(p, MEDIA_VIDEO);
        turn(p, MEDIA_AUDIO);
        if (p->rejoin && !p->lane[MEDIA_VIDEO].wait && !p->lane[MEDIA_AUDIO].wait)
            do_rejoin(p);
        bool busy = !p->rejoin && audio_step(p);
        busy |= !p->rejoin && video_step(p);
        pthread_mutex_lock(&p->lock);
        const bool move = p->sink && p->tap && !p->tapped;
        const bool sink = move || decide(p);
        pthread_mutex_unlock(&p->lock);
        if (move)
            close_sink(p);
        if (sink)
            open_sink(p);
        tell(p);
        pthread_mutex_lock(&p->lock);
        if (!busy && !sink && !p->dead && !p->seek && !p->fed)
            doze(p);
    }
    pthread_mutex_unlock(&p->lock);
    close_sink(p);
    close_video(p);
    sound_decoder_free(p->sound);
    for (int i = 0; i < MEDIA_KINDS; i++)
        media_format_unref(p->lane[i].fmt);
    free(p->ring);
    free(p->piece);
    free(p->input);
    stretch_free(&p->stretch);
    p->feed.free(p->feed.ud);
    unref(p);
    return NULL;
}

/**
 * Make a player: paused at the start, at full volume, seen.
 * @param feed (MediaFeed) taken
 * @param news (void (*)(void* ud)) called from any thread when media_player_state has something new
 * @param ud (void*)
 * @return (MediaPlayer*)
 */
MediaPlayer* media_player_new(MediaFeed feed, void (*news)(void* ud), void* ud) {
    MediaPlayer* p = xcalloc(1, sizeof *p);
    p->refs        = 2;
    p->feed        = feed;
    p->news        = news;
    p->ud          = ud;
    p->rate = p->volume = 1;
    p->seen = p->keep_pitch = p->seek = true;
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->wake, NULL);
    pthread_t th;
    if (pthread_create(&th, NULL, work, p)) {
        p->failed = true;
        p->refs   = 1;
    } else
        pthread_detach(th);
    return p;
}

#define TELL(p, ...)                                                                               \
    do {                                                                                           \
        pthread_mutex_lock(&(p)->lock);                                                            \
        __VA_ARGS__;                                                                               \
        pthread_cond_signal(&(p)->wake);                                                           \
        pthread_mutex_unlock(&(p)->lock);                                                          \
    } while (0)

/**
 * Give a player up; NULL is allowed.
 * @param p (MediaPlayer*)
 * @return (void)
 */
void media_player_free(MediaPlayer* p) {
    if (!p)
        return;
    TELL(p, p->dead = true; p->news = NULL; run(p, false));
    unref(p);
}

/**
 * Play or pause.
 * @param p (MediaPlayer*)
 * @param on (bool)
 * @return (void)
 */
void media_player_play(MediaPlayer* p, bool on) { TELL(p, p->play = on; if (!on) run(p, false)); }

/**
 * Go to a time.
 * @param p (MediaPlayer*)
 * @param t (f64)
 * @return (void)
 */
void media_player_seek(MediaPlayer* p, f64 t) { TELL(p, p->seek = true; p->seek_to = MAX(t, 0)); }

/**
 * Play faster or slower; 0 and less stand still.
 * @param p (MediaPlayer*)
 * @param rate (f64)
 * @param keep_pitch (bool)
 * @return (void)
 */
void media_player_rate(MediaPlayer* p, f64 rate, bool keep_pitch) {
    TELL(p, run(p, p->running && rate > 0); p->rate = MAX(rate, 0); p->keep_pitch = keep_pitch);
}

/**
 * Set how loud it is, 0 to 1.
 * @param p (MediaPlayer*)
 * @param v (f64)
 * @return (void)
 */
void media_player_volume(MediaPlayer* p, f64 v) { TELL(p, p->volume = CLAMP(v, 0, 1)); }

/**
 * Say whether anybody sees the pictures, and how large.
 * @param p (MediaPlayer*)
 * @param seen (bool)
 * @param w (int) device px, 0: as coded
 * @param h (int)
 * @return (void)
 */
void media_player_view(MediaPlayer* p, bool seen, int w, int h) {
    pthread_mutex_lock(&p->lock);
    const bool sized = p->view_w != w || p->view_h != h;
    if (sized || p->seen != seen) {
        p->resized |= sized;
        p->seen   = seen;
        p->view_w = w;
        p->view_h = h;
        pthread_cond_signal(&p->wake);
    }
    pthread_mutex_unlock(&p->lock);
}

/**
 * Say how long the media is.
 * @param p (MediaPlayer*)
 * @param duration (f64) 0 or NAN: not known
 * @return (void)
 */
void media_player_length(MediaPlayer* p, f64 duration) {
    TELL(p, p->length = isfinite(duration) && duration > 0 ? duration : 0;
         if (p->ended && !(p->length > 0 && p->base >= p->length - 1e-4)) p->ended = false);
}

/**
 * Say that there may be more to read.
 * @param p (MediaPlayer*)
 * @return (void)
 */
void media_player_fed(MediaPlayer* p) { TELL(p, p->fed = true); }

/**
 * Tell how playback stands.
 * @param p (MediaPlayer*)
 * @param out (MediaState*)
 * @return (void)
 */
void media_player_state(MediaPlayer* p, MediaState* out) {
    const f64 now = now_ms();
    pthread_mutex_lock(&p->lock);
    *out = (MediaState){.time    = p->seek ? p->seek_to : time_at(p, now),
                        .now     = now,
                        .ready   = p->ready && !p->seek,
                        .ended   = p->ended && !p->seek,
                        .waiting = p->stalled,
                        .failed  = p->failed,
                        .seeking = p->seek || !p->ready,
                        .w       = p->w,
                        .h       = p->h,
                        .audible = p->running && p->lane[MEDIA_AUDIO].on && p->joined,
                        .shown   = p->drawn,
                        .dropped = p->dropped};
    if (!p->w && p->nq) {
        out->w = p->q[0]->w;
        out->h = p->q[0]->h;
    }
    pthread_mutex_unlock(&p->lock);
}

/**
 * Return the picture to be seen now, with a reference; NULL when there is none yet.
 * @param p (MediaPlayer*)
 * @param next (f64*) now_ms() of the one after it, INFINITY when that is not known
 * @return (MediaFrame*)
 */
MediaFrame* media_player_frame(MediaPlayer* p, f64* next) {
    const f64 now = now_ms();
    *next         = INFINITY;
    pthread_mutex_lock(&p->lock);
    const f64 t = time_at(p, now);
    int pick    = -1;
    for (int i = 0; i < p->nq && !p->seek; i++)
        if (p->q[i]->pts <= t + 0.002)
            pick = i;
    if (pick < 0 && !p->shown && p->nq && p->ready)
        pick = 0;
    if (pick >= 0) {
        for (int i = 0; i < pick; i++)
            media_frame_unref(p->q[i]);
        p->dropped += (u32)pick;
        p->drawn++;
        media_frame_unref(p->shown);
        p->shown = p->q[pick];
        p->nq -= pick + 1;
        memmove(p->q, p->q + pick + 1, (size_t)p->nq * sizeof *p->q);
        p->w = p->shown->w;
        p->h = p->shown->h;
        pthread_cond_signal(&p->wake);
    }
    if (p->running && p->lane[MEDIA_VIDEO].on)
        *next = p->nq ? now + MAX((p->q[0]->pts - t) / p->rate * 1000, 1) : now + 8;
    if (p->lane[MEDIA_VIDEO].end && !p->nq && !p->flying)
        *next = INFINITY;
    MediaFrame* f = media_frame_ref(p->shown);
    pthread_mutex_unlock(&p->lock);
    return f;
}

/**
 * Have a player play into a mixer from now on instead of the speakers.
 * @param p (MediaPlayer*)
 * @param t (MediaTap*) of no other player
 * @return (void)
 */
void media_player_tap(MediaPlayer* p, MediaTap* t) {
    pthread_mutex_lock(&p->lock);
    if (!p->tap)
        p->tap = media_tap_ref(t);
    pthread_cond_signal(&p->wake);
    pthread_mutex_unlock(&p->lock);
}
