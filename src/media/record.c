#include "mux.h"
#include "play.h"
#include <math.h>
#include <pthread.h>

enum { MAX_WAITING = 64 << 20, MAX_CODED = 4096 };

#define FRAGMENT_S 1.0
#define CLOSE_S 0.004
#define HOLE_S 0.15

struct LiveRecorder {
    pthread_mutex_t lock;
    RecordOptions o;
    LiveSource* src[MEDIA_KINDS];
    u32 ear[MEDIA_KINDS];
    void *pictures, *sound;
    Muxer mux;
    Samples have[MEDIA_KINDS];
    Buf out;
    size_t waiting;
    bool started, paused, stopped, failed;
    f64 begun, held, paused_at;
    f64 piece_at, cluster_at;
    f64 fragment;
    bool key_due;
    f64 seen;
    f32* pcm;
    int npcm, frames;
    f64 heard;
};

/**
 * Return the time in the recording; r is locked.
 * @param r (const LiveRecorder*)
 * @return (f64) seconds
 */
static f64 time_of(const LiveRecorder* r) { return (now_ms() - r->begun - r->held) / 1000; }

/**
 * Write what there is into the piece.
 * @param r (LiveRecorder*) locked
 * @return (void)
 */
static void write_out(LiveRecorder* r) {
    const bool needs = r->src[MEDIA_VIDEO] && !r->mux.fmt[MEDIA_VIDEO];
    if (needs || (!r->have[0].n && !r->have[1].n))
        return;
    if (!r->started)
        mux_header(&r->mux, &r->out);
    r->started = true;
    mux_samples(&r->mux, r->have, &r->out);
    for (int k = 0; k < MEDIA_KINDS; k++) {
        for (size_t i = 0; i < r->have[k].n; i++)
            free(r->have[k].p[i].data);
        r->have[k].n = 0;
    }
    r->waiting = 0;
}

/**
 * Hand the piece over.
 * @param r (LiveRecorder*) locked
 * @param last (bool)
 * @return (void)
 */
static void hand_over(LiveRecorder* r, bool last) {
    write_out(r);
    r->o.piece(r->o.ud, buf_str(&r->out), r->piece_at, last);
    r->out.n    = 0;
    r->piece_at = time_of(r);
}

/**
 * Stop because something cannot be coded, or nothing can be written.
 * @param r (LiveRecorder*) locked
 * @return (void)
 */
static void fail(LiveRecorder* r) {
    if (!r->failed)
        r->o.failed(r->o.ud);
    r->failed = true;
}

/**
 * Keep a coded picture or packet, and write when enough has come.
 * @param r (LiveRecorder*) locked
 * @param k (MediaKind)
 * @param s (Sample) the bytes are borrowed
 * @return (void)
 */
static void keep(LiveRecorder* r, MediaKind k, Sample s) {
    const bool full = s.at - r->cluster_at >= r->fragment && (k == MEDIA_VIDEO || !r->src[0]);
    if (r->failed)
        return;
    if (full || r->have[k].n >= MAX_CODED) {
        write_out(r);
        r->cluster_at = s.at;
    }
    char* copy = xmalloc(MAX(s.n, 1));
    memcpy(copy, s.data, s.n);
    s.data = copy;
    vec_push(&r->have[k], s);
    r->waiting += s.n;
    if (r->waiting > MAX_WAITING)
        fail(r);
    if (r->o.slice > 0 && time_of(r) - r->piece_at >= r->o.slice && (r->started || full))
        hand_over(r, false);
}

/**
 * The encoder has made a picture.
 * @param ud (void*) LiveRecorder
 * @param p (const MediaPacket*)
 * @return (void)
 */
static void on_coded(void* ud, const MediaPacket* p) {
    LiveRecorder* r = ud;
    pthread_mutex_lock(&r->lock);
    if (!r->mux.fmt[MEDIA_VIDEO] && p->key) {
        r->mux.fmt[MEDIA_VIDEO] = media_format_ref(p->fmt);
        r->cluster_at           = p->pts;
    }
    if (r->mux.fmt[MEDIA_VIDEO])
        keep(r, MEDIA_VIDEO, (Sample){p->pts, 1.0 / 30, p->key, p->data, p->n});
    pthread_mutex_unlock(&r->lock);
}

/**
 * LiveListener.picture.
 * @param ud (void*) LiveRecorder
 * @param f (MediaFrame*)
 * @return (void)
 */
static void on_picture(void* ud, MediaFrame* f) {
    LiveRecorder* r        = ud;
    const MediaPlatform* m = media_platform();
    pthread_mutex_lock(&r->lock);
    const f64 at     = time_of(r);
    const bool going = !r->paused && !r->stopped && !r->failed && at > r->seen + CLOSE_S;
    const bool key   = r->key_due;
    const bool first = going && !r->pictures;
    r->key_due &= !going;
    r->seen   = going ? at : r->seen;
    void* enc = going ? r->pictures : NULL;
    pthread_mutex_unlock(&r->lock);
    if (first) {
        MediaEncode want = {.codec = CODEC_H264, .w = MAX(f->w & ~1, 16), .h = MAX(f->h & ~1, 16)};
        want.bits =
            r->o.video_bits ? r->o.video_bits : (int)CLAMP((f64)want.w * want.h * 3.5, 4e5, 1.2e7);
        enc = m->picture_encoder(&want, on_coded, r);
        pthread_mutex_lock(&r->lock);
        r->pictures = enc;
        if (!enc)
            fail(r);
        pthread_mutex_unlock(&r->lock);
    }
    if (enc)
        m->picture_encode(enc, f, MAX(at, 0), key);
}

/**
 * Code the samples that have come, as far as they fill packets.
 * @param r (LiveRecorder*) locked
 * @return (void)
 */
static void code_sound(LiveRecorder* r) {
    u8 out[8192];
    int used = 0;
    for (; r->npcm - used >= r->frames; used += r->frames) {
        const int n = media_platform()->sound_encode(r->sound, r->pcm + used * 2, out, sizeof out);
        if (n < 0)
            fail(r);
        if (n > 0)
            keep(r, MEDIA_AUDIO,
                 (Sample){r->heard, (f64)r->frames / LIVE_RATE, true, (char*)out, (size_t)n});
        r->heard += (f64)r->frames / LIVE_RATE;
    }
    r->npcm -= used;
    memmove(r->pcm, r->pcm + used * 2, (size_t)r->npcm * 2 * sizeof *r->pcm);
}

/**
 * LiveListener.sound.
 * @param ud (void*) LiveRecorder
 * @param pcm (const f32*)
 * @param n (int)
 * @param channels (int)
 * @return (void)
 */
static void on_sound(void* ud, const f32* pcm, int n, int channels) {
    LiveRecorder* r = ud;
    pthread_mutex_lock(&r->lock);
    if (!r->paused && !r->stopped && !r->failed) {
        const f64 from = r->heard + (f64)r->npcm / LIVE_RATE,
                  gap  = time_of(r) - (f64)n / LIVE_RATE - from;
        const int hole = gap > HOLE_S ? (int)(MIN(gap, 3600) * LIVE_RATE) : 0;
        for (int done = 0; done < hole; done += LIVE_RATE) {
            const int part = MIN(hole - done, LIVE_RATE);
            r->pcm         = xreallocarray(r->pcm, (size_t)(r->npcm + part), 2 * sizeof *r->pcm);
            memset(r->pcm + r->npcm * 2, 0, (size_t)part * 2 * sizeof *r->pcm);
            r->npcm += part;
            code_sound(r);
        }
        r->pcm = xreallocarray(r->pcm, (size_t)(r->npcm + n), 2 * sizeof *r->pcm);
        for (int i = 0; i < n; i++) {
            r->pcm[(r->npcm + i) * 2]     = pcm[i * channels];
            r->pcm[(r->npcm + i) * 2 + 1] = pcm[i * channels + channels - 1];
        }
        r->npcm += n;
        code_sound(r);
    }
    pthread_mutex_unlock(&r->lock);
}

/**
 * Begin to record.
 * @param video (LiveSource*) or NULL
 * @param audio (LiveSource*) or NULL
 * @param o (const RecordOptions*) copied
 * @return (LiveRecorder*) NULL when this computer cannot encode them
 */
LiveRecorder* live_record(LiveSource* video, LiveSource* audio, const RecordOptions* o) {
    const MediaPlatform* m = media_platform();
    if ((video && !m->picture_encoder) || (audio && !m->sound_encoder))
        return NULL;
    LiveRecorder* r  = xcalloc(1, sizeof *r);
    r->o             = *o;
    r->mux.type      = o->type;
    r->key_due       = true;
    r->seen          = -1;
    r->fragment      = o->slice > 0 ? MIN(o->slice, FRAGMENT_S) : FRAGMENT_S;
    LiveSource* s[2] = {video, audio};
    if (audio) {
        r->sound = m->sound_encoder(
            &(MediaEncode){.codec    = o->type == RECORD_MP4 ? CODEC_AAC : CODEC_OPUS,
                           .rate     = LIVE_RATE,
                           .channels = 2,
                           .bits = o->audio_bits ? CLAMP(o->audio_bits, 16000, 256000) : 128000});
        if (!r->sound) {
            free(r);
            return NULL;
        }
        r->mux.fmt[MEDIA_AUDIO] = media_format_ref(m->sound_encoder_format(r->sound));
        r->frames               = r->mux.fmt[MEDIA_AUDIO]->frames;
    }
    pthread_mutex_init(&r->lock, NULL);
    r->begun = now_ms();
    for (int k = 0; k < MEDIA_KINDS; k++)
        r->src[k] = s[k] ? live_ref(s[k]) : NULL;
    for (int k = MEDIA_KINDS; k-- > 0;)
        if (s[k])
            r->ear[k] = live_listen(s[k], &(LiveListener){r, on_picture, on_sound, NULL});
    return r;
}

/**
 * Pause, or go on; the time of the pause is not in the file.
 * @param r (LiveRecorder*)
 * @param on (bool)
 * @return (void)
 */
void live_record_pause(LiveRecorder* r, bool on) {
    pthread_mutex_lock(&r->lock);
    if (on && !r->paused)
        r->paused_at = now_ms();
    if (!on && r->paused) {
        r->held += now_ms() - r->paused_at;
        r->key_due = true;
    }
    r->paused = on;
    pthread_mutex_unlock(&r->lock);
}

/**
 * Hand over what there is now.
 * @param r (LiveRecorder*)
 * @return (void)
 */
void live_record_flush(LiveRecorder* r) {
    pthread_mutex_lock(&r->lock);
    if (!r->stopped)
        hand_over(r, false);
    pthread_mutex_unlock(&r->lock);
}

/**
 * End the recording: the last piece is handed over from inside of this call.
 * @param r (LiveRecorder*)
 * @return (void)
 */
void live_record_stop(LiveRecorder* r) {
    pthread_mutex_lock(&r->lock);
    const bool was = r->stopped;
    r->stopped     = true;
    pthread_mutex_unlock(&r->lock);
    if (was)
        return;
    for (int k = 0; k < MEDIA_KINDS; k++)
        if (r->src[k])
            live_unlisten(r->src[k], r->ear[k]);
    if (r->pictures)
        media_platform()->picture_encoder_close(r->pictures);
    r->pictures = NULL;
    pthread_mutex_lock(&r->lock);
    hand_over(r, true);
    pthread_mutex_unlock(&r->lock);
}

/**
 * Free a recorder.
 * @param r (LiveRecorder*) NULL is allowed
 * @return (void)
 */
void live_record_free(LiveRecorder* r) {
    if (!r)
        return;
    pthread_mutex_lock(&r->lock);
    r->failed = true;
    pthread_mutex_unlock(&r->lock);
    if (!r->stopped) {
        r->stopped = true;
        for (int k = 0; k < MEDIA_KINDS; k++)
            if (r->src[k])
                live_unlisten(r->src[k], r->ear[k]);
        if (r->pictures)
            media_platform()->picture_encoder_close(r->pictures);
    }
    if (r->sound)
        media_platform()->sound_encoder_close(r->sound);
    for (int k = 0; k < MEDIA_KINDS; k++) {
        live_unref(r->src[k]);
        media_format_unref(r->mux.fmt[k]);
        for (size_t i = 0; i < r->have[k].n; i++)
            free(r->have[k].p[i].data);
        vec_free(&r->have[k]);
    }
    buf_free(&r->out);
    free(r->pcm);
    pthread_mutex_destroy(&r->lock);
    free(r);
}
