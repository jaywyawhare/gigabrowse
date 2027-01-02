#include "../../src/engine/far_media.h"
#include "liar.h"
#include "../test.h"
#include <pthread.h>
#include <sys/mman.h>
#include <sys/wait.h>

static struct {
    _Atomic int opened, closed, sinks, heard, wrong, named;
}* both;

typedef struct Fake {
    void (*out)(void* ud, MediaFrame* f);
    void (*pull)(void* ud, f32* out, int n);
    void* ud;
    int w, h, channels;
    pthread_t th;
    atomic_bool stop;
} Fake;

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool f_can(MediaCodec c) { return c == CODEC_H264 || c == CODEC_AAC; }

/**
 * MediaPlatform.video_open.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* f_video(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    if (f->w < 1 || f->h < 1 || f->w > 200 || f->h > 200)
        return NULL;
    Fake* k = xcalloc(1, sizeof *k);
    k->out  = out;
    k->ud   = ud;
    k->w    = f->w;
    k->h    = f->h;
    atomic_fetch_add(&both->opened, 1);
    return k;
}

/**
 * MediaFrame.release.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void f_release(MediaFrame* f) {
    surface_free(f->s);
    free(f);
}

/**
 * MediaPlatform.video_decode: a picture whose pixels are the sum of the bytes.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool f_decode(void* dec, const MediaPacket* p, bool show) {
    const Fake* k = dec;
    u32 sum       = 0;
    for (size_t i = 0; i < p->n; i++)
        sum += (u8)p->data[i];
    if (!p->n)
        return false;
    if (!show && p->n > 1)
        usleep(500);
    if (!show)
        return true;
    MediaFrame* f = xcalloc(1, sizeof *f);
    *f            = (MediaFrame){.refs    = 1,
                                 .s       = surface_new(k->w, k->h),
                                 .w       = k->w * 2,
                                 .h       = k->h * 2,
                                 .pts     = p->pts,
                                 .dur     = p->dur,
                                 .release = f_release};
    for (int i = 0; i < f->s->stride * k->h; i++)
        f->s->px[i] = sum;
    k->out(k->ud, f);
    return true;
}

/**
 * MediaPlatform.video_size.
 * @param dec (void*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
static void f_size(void* dec, int w, int h) {
    Fake* k = dec;
    k->w    = CLAMP(w, 1, 200);
    k->h    = CLAMP(h, 1, 200);
}

/**
 * MediaPlatform.video_wait: nothing is under way here.
 * @param dec (void*)
 * @return (void)
 */
static void f_wait(void* dec) { UNUSED(dec); }

/**
 * MediaPlatform.video_close and audio_close.
 * @param dec (void*)
 * @return (void)
 */
static void f_close(void* dec) {
    free(dec);
    atomic_fetch_add(&both->closed, 1);
}

/**
 * MediaPlatform.audio_open.
 * @param f (const MediaFormat*)
 * @return (void*)
 */
static void* f_audio(const MediaFormat* f) {
    Fake* k     = xcalloc(1, sizeof *k);
    k->channels = f->channels;
    atomic_fetch_add(&both->opened, 1);
    return k;
}

/**
 * MediaPlatform.audio_decode: as many frames as there are bytes, each sample its byte.
 * @param dec (void*)
 * @param s (Str)
 * @param out (f32*)
 * @param cap (int)
 * @return (int)
 */
static int f_samples(void* dec, Str s, f32* out, int cap) {
    const int c = ((const Fake*)dec)->channels;
    if (!s.n || (int)s.n > cap)
        return -1;
    for (size_t i = 0; i < s.n * (size_t)c; i++)
        out[i] = (f32)(u8)s.p[i / (size_t)c];
    return (int)s.n;
}

/**
 * The speakers: they take a piece every few milliseconds, and count what does not go on from the
 * one before.
 * @param ud (void*) Fake
 * @return (void*)
 */
static void* f_play(void* ud) {
    Fake* k  = ud;
    f32 last = 0, some[8 * 256];
    while (!atomic_load(&k->stop)) {
        k->pull(k->ud, some, 256);
        for (int i = 0; i < 256 * k->channels; i += k->channels) {
            const f32 v = some[i];
            if (v == 0)
                continue;
            f32 next = last + 1.0f / 1024;
            next     = next > 3 ? 1.0f / 1024 : next;
            if (last != 0 && fabsf(v - next) > 1e-4f)
                atomic_fetch_add(&both->wrong, 1);
            last = v;
            atomic_fetch_add(&both->heard, 1);
        }
        usleep(4000);
    }
    return NULL;
}

/**
 * MediaPlatform.sink_open.
 * @param rate (int)
 * @param channels (int)
 * @param device (const char*) empty: the system's own choice
 * @param pull (void (*)(void* ud, f32* out, int n))
 * @param ud (void*)
 * @param latency (f64*)
 * @return (void*)
 */
static void* f_sink(int rate, int channels, const char* device,
                    void (*pull)(void* ud, f32* out, int n), void* ud, f64* latency) {
    UNUSED(rate);
    Fake* k     = xcalloc(1, sizeof *k);
    k->pull     = pull;
    k->ud       = ud;
    k->channels = channels;
    *latency    = 30;
    atomic_fetch_add(&both->named, !strcmp(device, "the card"));
    pthread_create(&k->th, NULL, f_play, k);
    atomic_fetch_add(&both->sinks, 1);
    return k;
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void f_unsink(void* sink) {
    Fake* k = sink;
    atomic_store(&k->stop, true);
    pthread_join(k->th, NULL);
    free(k);
    atomic_fetch_add(&both->sinks, -1);
}

static struct {
    pthread_mutex_t lock;
    MediaFrame* f[64];
    int n, none;
} got = {.lock = PTHREAD_MUTEX_INITIALIZER};

/**
 * Take a picture.
 * @param ud (void*)
 * @param f (MediaFrame*)
 * @return (void)
 */
static void take(void* ud, MediaFrame* f) {
    UNUSED(ud);
    pthread_mutex_lock(&got.lock);
    if (f && got.n < 64)
        got.f[got.n++] = f;
    else
        got.none++;
    pthread_mutex_unlock(&got.lock);
}

/**
 * Decode pictures in turns, more than there are places for, in two sizes and with a long packet.
 * @return (bool)
 */
static bool pictures(void) {
    const MediaPlatform* p = media_platform();
    MediaFormat* f         = media_format_new(MEDIA_VIDEO, CODEC_H264);
    f->w                   = 40;
    f->h                   = 30;
    static char big[3 << 20];
    memset(big, 1, sizeof big);
    void* d = p->video_open(f, take, NULL);
    bool ok = d != NULL && p->can(CODEC_H264) && !p->can(CODEC_VP9);
    for (int turn = 0; ok && turn < 20; turn++) {
        if (turn == 10)
            p->video_size(d, 20, 10);
        for (int i = 0; i < 10; i++) {
            char byte     = (char)(turn + i);
            MediaPacket k = {.pts = turn + i / 10.0, .dur = 0.1, .key = !i, .data = &byte, .n = 1};
            if (i == 9)
                k.data = big, k.n = sizeof big;
            ok &= p->video_decode(d, &k, i != 8);
        }
        MediaPacket bad = {.pts = 1};
        p->video_decode(d, &bad, true);
        p->video_wait(d);
        ok &= got.n == 9 && got.none == turn + 1;
        for (int i = 0; ok && i < got.n; i++) {
            const MediaFrame* m = got.f[i];
            const int w = turn < 10 ? 40 : 20, h = turn < 10 ? 30 : 10;
            const u32 px = i == 8 ? (u32)sizeof big : (u32)(turn + i);
            ok = m->s->w == w && m->s->h == h && m->w == 2 * w && m->s->px[0] == px &&
                 m->s->px[w * h - 1] == px && fabs(m->pts - turn - (i == 8 ? 9 : i) / 10.0) < 1e-9;
        }
        for (int i = 0; i < got.n - (turn == 19); i++)
            media_frame_unref(got.f[i]);
        if (turn < 19)
            got.n = 0;
    }
    p->video_close(d);
    ok &= got.f[8]->s->px[5] == sizeof big;
    media_frame_unref(got.f[8]);
    f->w = 1000;
    ok &= !p->video_open(f, take, NULL);
    media_format_unref(f);
    return ok;
}

/**
 * After a jump into the middle of a large film many pictures come at once that are only decoded.
 * @return (bool)
 */
static bool burst(void) {
    static char some[60 << 10] = {1};
    const MediaPlatform* p     = media_platform();
    MediaFormat* f             = media_format_new(MEDIA_VIDEO, CODEC_H264);
    f->w = f->h = 8;
    void* d     = p->video_open(f, take, NULL);
    got.n       = 0;
    for (int i = 0; d && i < 205; i++) {
        const MediaPacket k = {.pts = i, .dur = 1, .key = !i, .data = some, .n = sizeof some};
        p->video_decode(d, &k, i >= 200);
    }
    int came = 0;
    for (int i = 0; i < 400 && came < 5; i++) {
        usleep(10000);
        pthread_mutex_lock(&got.lock);
        came = got.n;
        pthread_mutex_unlock(&got.lock);
    }
    for (int i = 0; i < came; i++)
        media_frame_unref(got.f[i]);
    if (d)
        p->video_close(d);
    media_format_unref(f);
    return came == 5;
}

/**
 * Decode sound.
 * @return (bool)
 */
static bool sounds(void) {
    const MediaPlatform* p = media_platform();
    MediaFormat* f         = media_format_new(MEDIA_AUDIO, CODEC_AAC);
    f->rate                = 48000;
    f->channels            = 2;
    f32 out[200]           = {0};
    void* d                = p->audio_open(f);
    bool ok = d && p->audio_decode(d, S("abc"), out, 100) == 3 && out[0] == 'a' && out[5] == 'c' &&
              p->audio_decode(d, S("abc"), out, 2) == -1 &&
              p->audio_decode(d, S(""), out, 100) == -1 &&
              p->audio_decode(d, S("x"), out, 100) == 1 && out[1] == 'x';
    if (d)
        p->audio_close(d);
    media_format_unref(f);
    return ok;
}

/**
 * Give samples that go up in steps.
 * @param ud (void*) f32, the last one
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void ramp(void* ud, f32* out, int n) {
    f32* at = ud;
    for (int i = 0; i < n; i++) {
        *at += 1.0f / 1024;
        if (*at > 3)
            *at = 1.0f / 1024;
        out[2 * i] = out[2 * i + 1] = *at;
    }
}

/**
 * Be the process of a page that plays.
 * @param h (IpcHandle)
 * @return (int) what is wrong, 0: nothing
 */
static int player(IpcHandle h) {
    far_media_join(h, 1u << CODEC_H264 | 1u << CODEC_AAC);
    if (!pictures())
        return 1;
    if (!burst())
        return 5;
    if (!sounds())
        return 2;
    f32 at      = 0;
    f64 latency = 0;
    void* sink  = media_platform()->sink_open(48000, 2, "a name", ramp, &at, &latency);
    if (!sink || latency < 30)
        return 3;
    usleep(400000);
    media_platform()->sink_close(sink);
    void* left = media_platform()->sink_open(48000, 2, "", ramp, &at, &latency);
    return left ? 0 : 4;
}

/**
 * Return a block for a field of a lie.
 * @param name (const char*)
 * @param n (u32)
 * @return (Str)
 */
static Str likely(const char* name, u32 n) {
    UNUSED(name);
    static const char zeros[8];
    return str_n(zeros, n);
}

/**
 * Be a process that says anything.
 * @param h (IpcHandle)
 * @return (int)
 */
static int liar(IpcHandle h) {
    static _Alignas(16) u8 body[IPC_BODY_MAX];
    IpcChannel* c = ipc_open(h, IPC_CHILD, &far_media_protocol);
    char junk[4096];
    arc4random_buf(&liar_seed, sizeof liar_seed);
    arc4random_buf(junk, sizeof junk);
    for (int i = 0; i < 400; i++) {
        IpcIncoming in;
        const u32 id = liar_rnd(MM_PART + 1);
        lie(&far_media_protocol.messages[id], body, str_n(junk, sizeof junk));
        if (id == MM_OPEN && liar_rnd(4))
            *(MmOpen*)(void*)body = (MmOpen){.kind     = liar_rnd(2),
                                             .codec    = CODEC_H264,
                                             .w        = liar_rnd(300),
                                             .h        = 5,
                                             .rate     = 48000,
                                             .channels = liar_rnd(9)};
        if (!ipc_send(c, id, liar_rnd(5), body) || ipc_recv(c, &in, 0) > IPC_NOTHING)
            break;
    }
    return 0;
}

/**
 * Run a second process with one end of a channel, and serve it.
 * @param run (int (*)(IpcHandle h))
 * @return (int) what it returned
 */
static int with(int (*run)(IpcHandle h)) {
    IpcHandle ends[2];
    int how = -1;
    CHECK(ipc_pair(ends));
    const pid_t child = fork();
    if (!child) {
        close((int)ends[0]);
        alarm(60);
        _exit(run(ends[1]));
    }
    close((int)ends[1]);
    CHECK(far_media_serve(ends[0], NULL));
    waitpid(child, &how, 0);
    return WIFEXITED(how) ? WEXITSTATUS(how) : 1000 + how;
}

/**
 * Test both sides, and this one against lies.
 * @return (int)
 */
int main(void) {
    static const MediaPlatform fake = {.can          = f_can,
                                       .video_open   = f_video,
                                       .video_decode = f_decode,
                                       .video_size   = f_size,
                                       .video_wait   = f_wait,
                                       .video_close  = f_close,
                                       .audio_open   = f_audio,
                                       .audio_decode = f_samples,
                                       .audio_close  = f_close,
                                       .sink_open    = f_sink,
                                       .sink_close   = f_unsink};
    log_level                       = LOG_ERROR;
    both          = mmap(NULL, sizeof *both, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    liar_protocol = &far_media_protocol;
    liar_block    = likely;
    media_set_platform(&fake);
    far_media_output_named("a name", "the card");
    CHECK(far_media_codecs() == (1u << CODEC_H264 | 1u << CODEC_AAC));
    const int fault = with(player);
    if (fault)
        printf("  the player ends with %d\n", fault);
    CHECK(fault == 0);
    for (int i = 0; i < 200 && atomic_load(&both->sinks); i++)
        usleep(10000);
    CHECK(atomic_load(&both->sinks) == 0);
    CHECK(atomic_load(&both->wrong) == 0);
    CHECK(atomic_load(&both->named) == 1);
    CHECK(atomic_load(&both->heard) > 5000);
    CHECK(atomic_load(&both->opened) == atomic_load(&both->closed));
    const f64 end = now_ms() + 5000;
    int rounds    = 0;
    for (; rounds < 100 && now_ms() < end; rounds++)
        with(liar);
    for (int i = 0; i < 200 && (atomic_load(&both->opened) > atomic_load(&both->closed) ||
                                atomic_load(&both->sinks));
         i++)
        usleep(10000);
    printf("  %d liars, %d decoders\n", rounds, atomic_load(&both->opened));
    CHECK(atomic_load(&both->opened) == atomic_load(&both->closed));
    CHECK(atomic_load(&both->sinks) == 0);
    TEST_DONE();
}
