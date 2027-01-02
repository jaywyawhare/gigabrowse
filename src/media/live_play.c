#include "livemedia.h"
#include "play.h"
#include <math.h>
#include <pthread.h>

enum { STORE = LIVE_RATE / 2, PRIME = LIVE_RATE / 25, TOO_MANY = LIVE_RATE / 6, CROSSFADE = 240 };

typedef struct Voice {
    struct LivePlayer* p;
    LiveSource* src;
    u32 ear;
    bool primed;
    size_t at, n;
    f32 ring[STORE * 2];
} Voice;

struct LivePlayer {
    void (*news)(void* ud);
    void* ud;
    pthread_mutex_t lock;
    VEC(Voice*) voices;
    MediaFrame* frame;
    f64 volume;
    bool playing, null_sink;
    void* sink;
};

/**
 * Make a player without sources.
 * @param news (void (*)(void* ud)) from any thread
 * @param ud (void*)
 * @return (LivePlayer*)
 */
LivePlayer* live_player_new(void (*news)(void* ud), void* ud) {
    LivePlayer* p = xcalloc(1, sizeof *p);
    p->news       = news;
    p->ud         = ud;
    p->volume     = 1;
    pthread_mutex_init(&p->lock, NULL);
    return p;
}

/**
 * LiveListener.picture: keep the newest one.
 * @param ud (void*) Voice
 * @param f (MediaFrame*)
 * @return (void)
 */
static void on_picture(void* ud, MediaFrame* f) {
    LivePlayer* p = ((Voice*)ud)->p;
    pthread_mutex_lock(&p->lock);
    MediaFrame* old = p->playing || !p->frame ? p->frame : NULL;
    const bool take = p->playing || !p->frame;
    if (take)
        p->frame = media_frame_ref(f);
    pthread_mutex_unlock(&p->lock);
    media_frame_unref(old);
    if (take)
        p->news(p->ud);
}

/**
 * Leave out the oldest sound of a voice that lags behind, with a short crossfade over the seam.
 * @param v (Voice*)
 * @return (void)
 */
static void catch_up(Voice* v) {
    const size_t skip = v->n - PRIME;
    for (size_t i = 0; i < CROSSFADE; i++)
        for (size_t c = 0; c < 2; c++) {
            const size_t old = ((v->at + i) % STORE) * 2 + c,
                         new = ((v->at + skip + i) % STORE) * 2 + c;
            const f32 k      = (f32)i / CROSSFADE;
            v->ring[new]     = v->ring[old] * (1 - k) + v->ring[new] * k;
        }
    v->at = (v->at + skip) % STORE;
    v->n -= skip;
}

/**
 * LiveListener.sound: put it into the store.
 * @param ud (void*) Voice
 * @param pcm (const f32*)
 * @param n (int)
 * @param channels (int)
 * @return (void)
 */
static void on_sound(void* ud, const f32* pcm, int n, int channels) {
    Voice* v      = ud;
    LivePlayer* p = v->p;
    pthread_mutex_lock(&p->lock);
    for (int i = 0; p->sink && i < n; i++) {
        if (v->n == STORE)
            catch_up(v);
        const size_t to = (v->at + v->n++) % STORE * 2;
        v->ring[to]     = pcm[i * channels];
        v->ring[to + 1] = pcm[i * channels + channels - 1];
    }
    if (v->n > TOO_MANY)
        catch_up(v);
    pthread_mutex_unlock(&p->lock);
}

/**
 * LiveListener.over.
 * @param ud (void*) Voice
 * @return (void)
 */
static void on_over(void* ud) {
    const LivePlayer* p = ((Voice*)ud)->p;
    p->news(p->ud);
}

/**
 * MediaPlatform.sink_open's pull: the sum of all voices, silence where there is none.
 * @param ud (void*) LivePlayer
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void pull(void* ud, f32* out, int n) {
    LivePlayer* p = ud;
    memset(out, 0, (size_t)n * 2 * sizeof *out);
    pthread_mutex_lock(&p->lock);
    for (size_t k = 0; k < p->voices.n; k++) {
        Voice* v = p->voices.p[k];
        v->primed |= v->n >= PRIME;
        const size_t have = v->primed && p->playing ? MIN(v->n, (size_t)n) : 0;
        for (size_t i = 0; i < have; i++)
            for (size_t c = 0; c < 2; c++)
                out[i * 2 + c] += v->ring[(v->at + i) % STORE * 2 + c] * (f32)p->volume;
        v->at = (v->at + have) % STORE;
        v->n -= have;
        v->primed &= have == (size_t)n;
    }
    pthread_mutex_unlock(&p->lock);
    for (int i = 0; i < n * 2; i++)
        out[i] = CLAMP(out[i], -1.f, 1.f);
}

/**
 * Open the output while there is something to hear, or close it.
 * @param p (LivePlayer*)
 * @return (void)
 */
static void steer(LivePlayer* p) {
    const MediaPlatform* m = media_platform();
    bool want              = p->playing && p->volume > 0;
    bool any               = false;
    for (size_t i = 0; i < p->voices.n; i++)
        any |= live_kind(p->voices.p[i]->src) == MEDIA_AUDIO;
    want &= any;
    if (want == (p->sink != NULL))
        return;
    if (want) {
        f64 late = 0;
        void* sink =
            !media_silent() && m->sink_open ? m->sink_open(LIVE_RATE, 2, "", pull, p, &late) : NULL;
        p->null_sink = !sink;
        if (!sink)
            sink = null_sink_open(LIVE_RATE, 2, pull, p);
        pthread_mutex_lock(&p->lock);
        p->sink = sink;
        pthread_mutex_unlock(&p->lock);
        return;
    }
    pthread_mutex_lock(&p->lock);
    void* sink = p->sink;
    p->sink    = NULL;
    for (size_t i = 0; i < p->voices.n; i++) {
        p->voices.p[i]->n      = 0;
        p->voices.p[i]->primed = false;
    }
    pthread_mutex_unlock(&p->lock);
    if (p->null_sink)
        null_sink_close(sink);
    else
        m->sink_close(sink);
}

/**
 * Show or play a source too.
 * @param p (LivePlayer*)
 * @param s (LiveSource*) gets a reference
 * @return (void)
 */
void live_player_add(LivePlayer* p, LiveSource* s) {
    Voice* v = xcalloc(1, sizeof *v);
    v->p     = p;
    v->src   = live_ref(s);
    pthread_mutex_lock(&p->lock);
    vec_push(&p->voices, v);
    pthread_mutex_unlock(&p->lock);
    v->ear = live_listen(s, &(LiveListener){v, on_picture, on_sound, on_over});
    steer(p);
}

/**
 * Set the volume.
 * @param p (LivePlayer*)
 * @param v (f64) 0 to 1
 * @return (void)
 */
void live_player_volume(LivePlayer* p, f64 v) {
    pthread_mutex_lock(&p->lock);
    p->volume = v;
    pthread_mutex_unlock(&p->lock);
    steer(p);
}

/**
 * Go on or pause; a paused player keeps its picture.
 * @param p (LivePlayer*)
 * @param on (bool)
 * @return (void)
 */
void live_player_play(LivePlayer* p, bool on) {
    pthread_mutex_lock(&p->lock);
    p->playing = on;
    pthread_mutex_unlock(&p->lock);
    steer(p);
}

/**
 * Return the newest picture.
 * @param p (LivePlayer*)
 * @return (MediaFrame*) with a reference, or NULL
 */
MediaFrame* live_player_frame(LivePlayer* p) {
    pthread_mutex_lock(&p->lock);
    MediaFrame* f = media_frame_ref(p->frame);
    pthread_mutex_unlock(&p->lock);
    return f;
}

/**
 * Free a player and let go of its sources.
 * @param p (LivePlayer*) NULL is allowed
 * @return (void)
 */
void live_player_free(LivePlayer* p) {
    if (!p)
        return;
    live_player_play(p, false);
    for (size_t i = 0; i < p->voices.n; i++) {
        Voice* v = p->voices.p[i];
        live_unlisten(v->src, v->ear);
        live_unref(v->src);
        free(v);
    }
    vec_free(&p->voices);
    media_frame_unref(p->frame);
    pthread_mutex_destroy(&p->lock);
    free(p);
}
