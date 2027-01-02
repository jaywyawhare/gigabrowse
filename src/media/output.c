#include "play.h"
#include "audio.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

enum { NOTHING, NOBODY, SPEAKERS };

#define DOZE_S 20

struct MediaOut {
    MediaMixer m;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    f64 wish;
    bool run, dead;
    u32 asked;
    bool doze;
    size_t quiet;
    char device[80];
    int channels;
    bool nowhere;
    u32 moved;
};

/**
 * MediaPlatform.sink_open's pull.
 * @param ud (void*) MediaOut
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void out_pull(void* ud, f32* out, int n) {
    MediaOut* o     = ud;
    const bool idle = o->m.idle(o->m.ud);
    pthread_mutex_lock(&o->lock);
    o->quiet       = idle ? o->quiet + (size_t)n : 0;
    const bool was = o->doze, stop = !o->run || o->dead;
    o->doze = o->quiet > (size_t)o->m.rate * DOZE_S;
    if (was != o->doze)
        pthread_cond_signal(&o->wake);
    pthread_mutex_unlock(&o->lock);
    if (stop || (was && !idle)) {
        memset(out, 0, (size_t)n * (size_t)o->m.channels * sizeof *out);
        return;
    }
    o->m.render(o->m.ud, out, n);
}

/**
 * Close what an output plays to.
 * @param kind (int)
 * @param sink (void*) NULL: nothing is open
 * @return (void)
 */
static void close_kind(int kind, void* sink) {
    if (!sink)
        return;
    if (kind == SPEAKERS)
        media_platform()->sink_close(sink);
    else
        null_sink_close(sink);
}

/**
 * The thread of an output: it opens and closes the speakers, which may take long.
 * @param ud (void*) MediaOut
 * @return (void*)
 */
static void* out_run(void* ud) {
    MediaOut* o            = ud;
    const MediaPlatform* p = media_platform();
    void* sink             = NULL;
    int have               = NOTHING;
    u32 told = 0, moved = 0;
    const bool never = media_silent() || !p->sink_open;
    bool refused     = never;
    char device[80]  = "";
    pthread_mutex_lock(&o->lock);
    while (!o->dead) {
        const bool move = moved != o->moved;
        refused         = move ? never : refused;
        const int want  = !o->run ? NOTHING : o->doze || o->nowhere || refused ? NOBODY : SPEAKERS;
        const u32 asked = o->asked;
        if (want == have && told == asked && !move) {
            pthread_cond_wait(&o->wake, &o->lock);
            continue;
        }
        const int channels = o->channels;
        moved              = o->moved;
        memcpy(device, o->device, sizeof device);
        pthread_mutex_unlock(&o->lock);
        if (want == have && !move) {
            told = asked;
            o->m.state(o->m.ud, have != NOTHING);
            pthread_mutex_lock(&o->lock);
            continue;
        }
        f64 latency = o->wish;
        close_kind(have, sink);
        o->m.channels = channels;
        if (o->m.opens)
            o->m.opens(o->m.ud, channels);
        sink = want == SPEAKERS
                   ? p->sink_open(o->m.rate, o->m.channels, device, out_pull, o, &latency)
               : want == NOBODY ? null_sink_open(o->m.rate, o->m.channels, out_pull, o)
                                : NULL;
        refused |= want == SPEAKERS && !sink;
        have = want == SPEAKERS && !sink ? NOTHING : want;
        pthread_mutex_lock(&o->lock);
    }
    pthread_mutex_unlock(&o->lock);
    close_kind(have, sink);
    o->m.over(o->m.ud);
    pthread_cond_destroy(&o->wake);
    pthread_mutex_destroy(&o->lock);
    free(o);
    return NULL;
}

/**
 * Make an output; it plays when media_out_run says so.
 * @param m (const MediaMixer*)
 * @param wish (f64) ms of sound that are asked for at once
 * @return (MediaOut*) NULL when there can be no thread for it
 */
MediaOut* media_out_new(const MediaMixer* m, f64 wish) {
    MediaOut* o = xcalloc(1, sizeof *o);
    pthread_t th;
    o->m        = *m;
    o->channels = m->channels;
    o->wish     = wish;
    pthread_mutex_init(&o->lock, NULL);
    pthread_cond_init(&o->wake, NULL);
    if (pthread_create(&th, NULL, out_run, o)) {
        pthread_cond_destroy(&o->wake);
        pthread_mutex_destroy(&o->lock);
        free(o);
        return NULL;
    }
    pthread_detach(th);
    return o;
}

/**
 * Let an output play, or give the speakers back.
 * @param o (MediaOut*)
 * @param on (bool)
 * @return (void)
 */
void media_out_run(MediaOut* o, bool on) {
    pthread_mutex_lock(&o->lock);
    o->run = on;
    o->asked++;
    o->doze  = false;
    o->quiet = 0;
    pthread_cond_signal(&o->wake);
    pthread_mutex_unlock(&o->lock);
}

/**
 * Play on another device or in another number of channels, or nowhere.
 * @param o (MediaOut*)
 * @param device (const char*) empty: the system's own choice
 * @param channels (int)
 * @param nowhere (bool) time goes on and nothing is heard
 * @return (void)
 */
void media_out_move(MediaOut* o, const char* device, int channels, bool nowhere) {
    pthread_mutex_lock(&o->lock);
    snprintf(o->device, sizeof o->device, "%s", device);
    o->channels = channels;
    o->nowhere  = nowhere;
    o->moved++;
    pthread_cond_signal(&o->wake);
    pthread_mutex_unlock(&o->lock);
}

/**
 * End an output; returns at once.
 * @param o (MediaOut*)
 * @return (void)
 */
void media_out_free(MediaOut* o) {
    pthread_mutex_lock(&o->lock);
    o->dead = true;
    pthread_cond_signal(&o->wake);
    pthread_mutex_unlock(&o->lock);
}

struct MediaTap {
    int refs;
    pthread_mutex_t lock;
    f64 rate;
    bool blocked;
    void (*pull)(void* ud, f32* out, int n);
    void* ud;
    int channels;
    AudioRate* change;
    f32* in;
    size_t cap;
};

/**
 * Make a tap for a mixer.
 * @param rate (f64)
 * @return (MediaTap*)
 */
MediaTap* media_tap_new(f64 rate) {
    MediaTap* t = xcalloc(1, sizeof *t);
    t->refs     = 1;
    t->rate     = rate;
    pthread_mutex_init(&t->lock, NULL);
    return t;
}

/**
 * Add a reference.
 * @param t (MediaTap*) may be NULL
 * @return (MediaTap*)
 */
MediaTap* media_tap_ref(MediaTap* t) {
    if (t)
        __atomic_add_fetch(&t->refs, 1, __ATOMIC_RELAXED);
    return t;
}

/**
 * Drop a reference.
 * @param t (MediaTap*) may be NULL
 * @return (void)
 */
void media_tap_unref(MediaTap* t) {
    if (!t || __atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL))
        return;
    pthread_mutex_destroy(&t->lock);
    audio_rate_free(t->change);
    free(t->in);
    free(t);
}

/**
 * Connect a player with a tap, or take it off: pull does not run any more afterwards.
 * @param t (MediaTap*)
 * @param rate (int)
 * @param channels (int) 1 or 2
 * @param pull (void (*)(void* ud, f32* out, int n)) NULL: off
 * @param ud (void*) of the player; one that is not on it any more changes nothing by leaving
 * @return (void)
 */
void tap_join(MediaTap* t, int rate, int channels, void (*pull)(void* ud, f32* out, int n),
              void* ud) {
    pthread_mutex_lock(&t->lock);
    if (!pull && t->ud != ud) {
        pthread_mutex_unlock(&t->lock);
        return;
    }
    if (pull) {
        audio_rate_free(t->change);
        t->change   = audio_rate_new(rate, t->rate, channels);
        t->channels = channels;
    }
    t->pull = pull;
    t->ud   = pull ? ud : NULL;
    pthread_mutex_unlock(&t->lock);
}

/**
 * Give silence instead of the sound, or the sound again.
 * @param t (MediaTap*)
 * @param on (bool)
 * @return (void)
 */
void media_tap_block(MediaTap* t, bool on) {
    pthread_mutex_lock(&t->lock);
    t->blocked = on;
    pthread_mutex_unlock(&t->lock);
}

/**
 * Take the next sound of the player; silence when there is none.
 * @param t (MediaTap*)
 * @param out (f32* const*) left and right
 * @param n (int) at most AUDIO_BLOCK
 * @return (int) 1 or 2 channels; 0: no player is connected
 */
int media_tap_read(MediaTap* t, f32* const* out, int n) {
    f32 mix[2 * AUDIO_BLOCK] = {0};
    pthread_mutex_lock(&t->lock);
    const bool on = t->pull != NULL;
    if (on) {
        const size_t needs = audio_rate_needs(t->change, (size_t)n);
        if (needs > t->cap) {
            t->cap = needs * 2;
            t->in  = xreallocarray(t->in, t->cap, 2 * sizeof *t->in);
        }
        if (needs)
            t->pull(t->ud, t->in, (int)needs);
        audio_rate_run(t->change, t->in, needs, mix, (size_t)n);
    }
    if (t->blocked)
        memset(mix, 0, sizeof mix);
    const int c = on ? t->channels : 1;
    pthread_mutex_unlock(&t->lock);
    for (int i = 0; i < n; i++) {
        out[0][i] = mix[i * c];
        out[1][i] = mix[i * c + c - 1];
    }
    return on ? c : 0;
}
