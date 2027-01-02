#include "far_media.h"
#include "livemedia.h"
#include "rtc.h"
#include "gpu.h"
#include <pthread.h>
#include <time.h>

enum { ANSWER_MS = 5000, FLUSH_MS = 5000, PIECE_MS = 10, AHEAD_MS = 50 };

typedef struct Remote {
    u32 number;
    int refs;
    bool answered, ok, closed;
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    IpcShm slots[MEDIA_SLOTS];
    int channels;
    f32* samples;
    int cap, n;
    IpcHandle chip;
    IpcShm ring;
    int rate;
    u32 latency;
    void (*pull)(void* ud, f32* out, int n);
    pthread_t feeder;
    atomic_bool stop;
    LiveSource* live;
    bool using;
    void (*coded)(void* ud, const MediaPacket* p);
    IpcShm rooms[ENC_SLOTS];
    bool taken[ENC_SLOTS];
    int w, h;
    MediaFormat* fmt;
    u8* bytes;
} Remote;

typedef struct Picture {
    MediaFrame f;
    Remote* r;
    u32 slot;
} Picture;

static struct {
    IpcChannel* c;
    OsBell bell;
    pthread_mutex_t lock;
    pthread_cond_t news;
    pthread_t reader;
    Buf parts;
    VEC(Remote*) remotes;
    u32 last, codecs;
    bool over;
} far = {.lock = PTHREAD_MUTEX_INITIALIZER, .news = PTHREAD_COND_INITIALIZER};

/**
 * Drop a reference. The lock is held.
 * @param r (Remote*)
 * @return (void)
 */
static void remote_unref(Remote* r) {
    if (--r->refs)
        return;
    for (int i = 0; i < MEDIA_SLOTS; i++)
        ipc_shm_free(&r->slots[i]);
    for (int i = 0; i < ENC_SLOTS; i++)
        ipc_shm_free(&r->rooms[i]);
    media_format_unref(r->fmt);
    ipc_shm_free(&r->ring);
    free(r);
}

/**
 * Send a message. The lock is held.
 * @param r (const Remote*)
 * @param id (u32)
 * @param body (const void*)
 * @return (void)
 */
static void say(const Remote* r, u32 id, const void* body) {
    if (!far.over && !ipc_send(far.c, id, r->number, body))
        far.over = true;
    if (!far.over && ipc_unsent(far.c))
        os_bell_ring(&far.bell);
}

/**
 * Wait for the answer to what was just sent. The lock is held.
 * @param r (Remote*)
 * @return (bool) false: there is none, or it is no
 */
static bool wait_answer(Remote* r) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ANSWER_MS / 1000;
    int gone = 0;
    while (!r->answered && !far.over && !gone)
        gone = pthread_cond_timedwait(&far.news, &far.lock, &until);
    const bool ok = r->answered && r->ok;
    r->answered   = false;
    return ok;
}

/**
 * Make an object with a number of its own. The lock is held.
 * @return (Remote*)
 */
static Remote* remote_new(void) {
    Remote* r = xcalloc(1, sizeof *r);
    r->refs   = 1;
    r->number = ++far.last;
    r->ring   = (IpcShm){.peer = IPC_NO_HANDLE};
    for (int i = 0; i < MEDIA_SLOTS; i++)
        r->slots[i].peer = IPC_NO_HANDLE;
    for (int i = 0; i < ENC_SLOTS; i++)
        r->rooms[i].peer = IPC_NO_HANDLE;
    vec_push(&far.remotes, r);
    return r;
}

/**
 * Hear nothing more of an object. The lock is held.
 * @param r (Remote*)
 * @return (void)
 */
static void remote_gone(Remote* r) {
    r->closed = true;
    for (size_t i = 0; i < far.remotes.n; i++)
        if (far.remotes.p[i] == r) {
            vec_remove(&far.remotes, i);
            break;
        }
    remote_unref(r);
}

/**
 * Have the browser close an object. The lock is held.
 * @param r (Remote*)
 * @return (void)
 */
static void remote_close(Remote* r) {
    say(r, MM_CLOSE, &(MmSlot){0});
    remote_gone(r);
}

/**
 * Open a decoder.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f)) for pictures
 * @param ud (void*)
 * @return (Remote*) NULL: the browser has none
 */
static Remote* open_decoder(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    if (!(far.codecs >> f->codec & 1) || f->config.n > 64 << 10 || f->channels > 8 ||
        f->frames < 0 || f->frames > SAMPLES_MOST || f->w < 0 || f->h < 0 || f->w > 16384 ||
        f->h > 16384 || f->rate < 0 || f->rate > 768000 || f->channels < 0)
        return NULL;
    pthread_mutex_lock(&far.lock);
    Remote* r   = remote_new();
    r->out      = out;
    r->ud       = ud;
    r->channels = f->channels;
    say(r, MM_OPEN,
        &(MmOpen){.kind      = f->kind,
                  .codec     = f->codec,
                  .w         = (u32)f->w,
                  .h         = (u32)f->h,
                  .turn      = (u32)f->turn & 3,
                  .primaries = f->primaries,
                  .transfer  = f->transfer,
                  .matrix    = f->matrix,
                  .full      = f->full,
                  .rate      = (u32)f->rate,
                  .channels  = (u32)f->channels,
                  .frames    = (u32)f->frames,
                  .config    = buf_str(&f->config)});
    if (!wait_answer(r)) {
        remote_close(r);
        r = NULL;
    }
    pthread_mutex_unlock(&far.lock);
    return r;
}

/**
 * Send a packet, the long ones in parts. The lock is held.
 * @param r (const Remote*)
 * @param m (MmPacket) without its data
 * @param data (Str)
 * @return (bool)
 */
static bool send_packet(const Remote* r, MmPacket m, Str data) {
    if (data.n >= PACKET_MOST)
        return false;
    for (;;) {
        if (!far.over && ipc_unsent(far.c) > IPC_QUEUE_MAX / 2)
            ipc_flush(far.c, FLUSH_MS);
        if (data.n <= PACKET_PART)
            break;
        say(r, MM_PART, &(MmSamples){.data = str_sub(data, 0, PACKET_PART)});
        data = str_sub(data, PACKET_PART, data.n);
    }
    m.data = data;
    say(r, MM_PACKET, &m);
    return !far.over;
}

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool can(MediaCodec c) { return far.codecs >> c & 1; }

/**
 * MediaPlatform.video_open.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* video_open(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    return open_decoder(f, out, ud);
}

/**
 * MediaPlatform.video_decode.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool video_decode(void* dec, const MediaPacket* p, bool show) {
    const MmPacket m = {.pts  = time_bits(p->pts),
                        .dts  = time_bits(p->dts),
                        .dur  = time_bits(p->dur),
                        .key  = p->key,
                        .show = show};
    pthread_mutex_lock(&far.lock);
    const bool ok = send_packet(dec, m, str_n(p->data, p->n));
    pthread_mutex_unlock(&far.lock);
    return ok;
}

/**
 * MediaPlatform.video_size.
 * @param dec (void*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
static void video_size(void* dec, int w, int h) {
    pthread_mutex_lock(&far.lock);
    say(dec, MM_SIZE, &(MmSize){(u32)CLAMP(w, 0, 16384), (u32)CLAMP(h, 0, 16384)});
    pthread_mutex_unlock(&far.lock);
}

/**
 * MediaPlatform.video_wait: pictures come before the answer.
 * @param dec (void*)
 * @return (void)
 */
static void video_wait(void* dec) {
    pthread_mutex_lock(&far.lock);
    say(dec, MM_WAIT, &(MmSlot){0});
    wait_answer(dec);
    pthread_mutex_unlock(&far.lock);
}

/**
 * MediaPlatform.video_close and audio_close.
 * @param dec (void*)
 * @return (void)
 */
static void decoder_close(void* dec) {
    pthread_mutex_lock(&far.lock);
    remote_close(dec);
    pthread_mutex_unlock(&far.lock);
}

/**
 * MediaPlatform.audio_open.
 * @param f (const MediaFormat*)
 * @return (void*)
 */
static void* audio_open(const MediaFormat* f) { return open_decoder(f, NULL, NULL); }

/**
 * MediaPlatform.audio_decode.
 * @param dec (void*)
 * @param packet (Str)
 * @param out (f32*)
 * @param cap (int)
 * @return (int)
 */
static int audio_decode(void* dec, Str packet, f32* out, int cap) {
    Remote* r = dec;
    pthread_mutex_lock(&far.lock);
    r->samples = out;
    r->cap     = MIN(cap, SAMPLES_MOST);
    r->n       = -1;
    if (send_packet(r, (MmPacket){.cap = (u32)MAX(r->cap, 0)}, packet))
        wait_answer(r);
    r->samples  = NULL;
    const int n = r->n;
    pthread_mutex_unlock(&far.lock);
    return n;
}

/**
 * The thread of an output: it keeps the ring filled for some hundredths of a second.
 * @param ud (void*) Remote
 * @return (void*)
 */
static void* feed(void* ud) {
    Remote* r       = ud;
    MediaRing* ring = (MediaRing*)(void*)r->ring.p;
    f32* to         = (f32*)(void*)(r->ring.p + RING_HEAD);
    const u32 c     = (u32)r->channels;
    const u32 piece = MIN((u32)r->rate * PIECE_MS / 1000, RING_FRAMES / 4),
              want  = MIN((u32)r->rate * AHEAD_MS / 1000, RING_FRAMES / 2);
    f32* some       = xcalloc(piece, c * sizeof(f32));
    while (!atomic_load(&r->stop)) {
        const u32 put  = atomic_load_explicit(&ring->put, memory_order_relaxed);
        const u32 left = put - atomic_load_explicit(&ring->taken, memory_order_acquire);
        if (left >= want) {
            nanosleep(&(struct timespec){.tv_nsec = PIECE_MS / 2 * 1000000}, NULL);
            continue;
        }
        r->pull(r->ud, some, (int)piece);
        for (u32 i = 0; i < piece * c; i++)
            to[(put * c + i) % (RING_FRAMES * c)] = some[i];
        atomic_store_explicit(&ring->put, put + piece, memory_order_release);
    }
    free(some);
    return NULL;
}

/**
 * MediaPlatform.sink_open.
 * @param rate (int)
 * @param channels (int)
 * @param device (const char*) as enumerateDevices was given it; empty: the system's choice
 * @param pull (void (*)(void* ud, f32* out, int n))
 * @param ud (void*)
 * @param latency (f64*)
 * @return (void*)
 */
static void* sink_open(int rate, int channels, const char* device,
                       void (*pull)(void* ud, f32* out, int n), void* ud, f64* latency) {
    if (rate < 3000 || rate > 768000 || channels < 1 || channels > 8)
        return NULL;
    pthread_mutex_lock(&far.lock);
    Remote* r   = remote_new();
    r->rate     = rate;
    r->channels = channels;
    r->pull     = pull;
    r->ud       = ud;
    say(r, MM_SINK,
        &(MmSink){(u32)rate, (u32)channels, (u32)CLAMP(ceil(*latency), 0, 1000), str_c(device)});
    if (!wait_answer(r) || pthread_create(&r->feeder, NULL, feed, r)) {
        remote_close(r);
        r = NULL;
    }
    pthread_mutex_unlock(&far.lock);
    if (r)
        *latency = r->latency + AHEAD_MS;
    return r;
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void sink_close(void* sink) {
    Remote* r = sink;
    atomic_store(&r->stop, true);
    pthread_join(r->feeder, NULL);
    decoder_close(r);
}

/**
 * Open an encoder.
 * @param e (const MediaEncode*)
 * @param kind (MediaKind)
 * @param out (void (*)(void* ud, const MediaPacket* p)) for pictures
 * @param ud (void*)
 * @return (Remote*) or NULL
 */
static Remote* open_encoder(const MediaEncode* e, MediaKind kind,
                            void (*out)(void* ud, const MediaPacket* p), void* ud) {
    if (e->w < 0 || e->h < 0 || e->w > 8192 || e->h > 8192 || e->bits < 0 || e->bits > 1 << 28 ||
        e->rate < 0 || e->rate > 48000 || e->channels < 0 || e->channels > 2)
        return NULL;
    pthread_mutex_lock(&far.lock);
    Remote* r = remote_new();
    r->coded  = out;
    r->ud     = ud;
    r->w      = e->w;
    r->h      = e->h;
    say(r, MM_ENCODE,
        &(MmEncode){kind, e->codec, (u32)e->w, (u32)e->h, (u32)e->bits, (u32)e->rate,
                    (u32)e->channels, e->live});
    if (!wait_answer(r)) {
        remote_close(r);
        r = NULL;
    }
    pthread_mutex_unlock(&far.lock);
    return r;
}

/**
 * MediaPlatform.picture_encoder.
 * @param e (const MediaEncode*)
 * @param out (void (*)(void* ud, const MediaPacket* p))
 * @param ud (void*)
 * @return (void*)
 */
static void* picture_encoder(const MediaEncode* e, void (*out)(void* ud, const MediaPacket* p),
                             void* ud) {
    return open_encoder(e, MEDIA_VIDEO, out, ud);
}

/**
 * Copy a picture into the memory of an encoder, as large as fits and black around it.
 * @param r (const Remote*)
 * @param to (u32*)
 * @param s (const Surface*)
 * @return (void)
 */
static void fit_in(const Remote* r, u32* to, const Surface* s) {
    const f32 k  = MIN((f32)r->w / (f32)s->w, (f32)r->h / (f32)s->h);
    const int w  = CLAMP((int)lroundf((f32)s->w * k), 1, r->w),
              h  = CLAMP((int)lroundf((f32)s->h * k), 1, r->h);
    const int x0 = (r->w - w) / 2, y0 = (r->h - h) / 2;
    for (int y = 0; y < r->h; y++) {
        u32* row       = to + (size_t)y * (size_t)r->w;
        const bool any = y >= y0 && y < y0 + h;
        const u32* from =
            any ? s->px + (size_t)((i64)(y - y0) * s->h / h) * (size_t)s->stride : NULL;
        if (any && w == s->w && w == r->w) {
            memcpy(row, from, (size_t)w * 4);
            continue;
        }
        for (int x = 0; x < r->w; x++)
            row[x] = any && x >= x0 && x < x0 + w ? from[(i64)(x - x0) * s->w / w] : 0xff000000;
    }
}

/**
 * MediaPlatform.picture_encode.
 * @param enc (void*)
 * @param f (MediaFrame*)
 * @param at (f64)
 * @param key (bool)
 * @return (bool)
 */
static bool picture_encode(void* enc, MediaFrame* f, f64 at, bool key) {
    Remote* r = enc;
    int slot  = -1;
    if (!f->s || f->s->w < 1 || f->s->h < 1)
        return false;
    pthread_mutex_lock(&far.lock);
    for (int i = 0; i < ENC_SLOTS && slot < 0; i++)
        if (!r->taken[i] && r->rooms[i].n >= (size_t)r->w * (size_t)r->h * 4)
            slot = i;
    if (slot >= 0)
        r->taken[slot] = true;
    pthread_mutex_unlock(&far.lock);
    if (slot < 0)
        return !key;
    fit_in(r, (u32*)(void*)r->rooms[slot].p, f->s);
    pthread_mutex_lock(&far.lock);
    say(r, MM_ENC_SHOW, &(MmEncShow){(u32)slot, time_bits(at), key});
    pthread_mutex_unlock(&far.lock);
    return true;
}

/**
 * MediaPlatform.picture_encoder_bits.
 * @param enc (void*)
 * @param bits (int)
 * @return (void)
 */
static void picture_encoder_bits(void* enc, int bits) {
    pthread_mutex_lock(&far.lock);
    say(enc, MM_ENC_BITS, &(MmSlot){(u32)CLAMP(bits, 0, 1 << 28)});
    pthread_mutex_unlock(&far.lock);
}

/**
 * MediaPlatform.picture_encoder_close and sound_encoder_close: what is still on its way comes
 * before the answer.
 * @param enc (void*)
 * @return (void)
 */
static void encoder_close(void* enc) {
    Remote* r = enc;
    pthread_mutex_lock(&far.lock);
    say(r, MM_ENC_FINISH, &(MmSlot){0});
    wait_answer(r);
    remote_close(r);
    pthread_mutex_unlock(&far.lock);
}

/**
 * MediaPlatform.sound_encoder.
 * @param e (const MediaEncode*)
 * @return (void*)
 */
static void* sound_encoder(const MediaEncode* e) {
    return open_encoder(e, MEDIA_AUDIO, NULL, NULL);
}

/**
 * MediaPlatform.sound_encoder_format.
 * @param enc (void*)
 * @return (MediaFormat*) borrowed
 */
static MediaFormat* sound_encoder_format(void* enc) { return ((Remote*)enc)->fmt; }

/**
 * MediaPlatform.sound_encode.
 * @param enc (void*)
 * @param pcm (const f32*)
 * @param out (u8*)
 * @param cap (int)
 * @return (int)
 */
static int sound_encode(void* enc, const f32* pcm, u8* out, int cap) {
    Remote* r = enc;
    pthread_mutex_lock(&far.lock);
    const size_t n = (size_t)r->fmt->frames * (size_t)r->fmt->channels * sizeof *pcm;
    r->bytes       = out;
    r->cap         = cap;
    r->n           = -1;
    say(r, MM_ENC_SOUND, &(MmSamples){.data = str_n((const char*)pcm, n)});
    wait_answer(r);
    r->bytes      = NULL;
    const int got = r->n;
    pthread_mutex_unlock(&far.lock);
    return got;
}

/**
 * Take in what an encoder has made. The lock is held, but not while whoever wants it gets it.
 * @param r (Remote*)
 * @param in (const IpcIncoming*)
 * @return (bool) true: it was the answer to a question
 */
static bool encoder_hear(Remote* r, const IpcIncoming* in) {
    if (in->id == MM_ROOM) {
        const MmRoom* m = in->body;
        ipc_shm_open(&r->rooms[m->slot], &m->pixels, true);
        return false;
    }
    if (in->id == MM_ENC_FREE) {
        r->taken[((const MmSlot*)in->body)->slot] = false;
        return false;
    }
    if (in->id == MM_FORMAT) {
        const MmFormat* m = in->body;
        media_format_unref(r->fmt);
        r->fmt = m->ok
                     ? media_format_new(r->coded ? MEDIA_VIDEO : MEDIA_AUDIO, (MediaCodec)m->codec)
                     : NULL;
        r->ok  = m->ok;
        if (r->fmt) {
            r->fmt->w         = (int)m->w;
            r->fmt->h         = (int)m->h;
            r->fmt->rate      = (int)m->rate;
            r->fmt->channels  = (int)m->channels;
            r->fmt->frames    = (int)m->frames;
            r->fmt->primaries = (u8)m->primaries;
            r->fmt->transfer  = (u8)m->transfer;
            r->fmt->matrix    = (u8)m->matrix;
            r->fmt->full      = m->full;
            buf_puts(&r->fmt->config, m->config);
        }
        return !r->coded;
    }
    const MmCoded* m = in->body;
    buf_puts(&far.parts, m->data);
    if (!r->coded) {
        const bool fits = m->ok && r->bytes && far.parts.n <= (size_t)MAX(r->cap, 0);
        if (fits && far.parts.n)
            memcpy(r->bytes, far.parts.p, far.parts.n);
        r->n        = fits ? (int)far.parts.n : -1;
        r->ok       = true;
        far.parts.n = 0;
        return true;
    }
    const Buf all       = far.parts;
    const MediaPacket k = {.fmt  = r->fmt,
                           .pts  = time_of(m->pts),
                           .dts  = time_of(m->dts),
                           .dur  = time_of(m->dur),
                           .key  = m->key,
                           .data = all.p,
                           .n    = all.n};
    far.parts           = (Buf){0};
    r->refs++;
    pthread_mutex_unlock(&far.lock);
    if (r->fmt)
        r->coded(r->ud, &k);
    pthread_mutex_lock(&far.lock);
    remote_unref(r);
    Buf gone = all;
    buf_free(&gone);
    return false;
}

/**
 * MediaFrame.release: the browser may use the memory for another picture.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void picture_release(MediaFrame* f) {
    Picture* p = (Picture*)f;
    pthread_mutex_lock(&far.lock);
    if (!p->r->closed)
        say(p->r, MM_FREE, &(MmSlot){p->slot});
    remote_unref(p->r);
    pthread_mutex_unlock(&far.lock);
    surface_free(f->s);
    free(p);
}

/**
 * Make a picture out of a message. The lock is held.
 * @param r (Remote*)
 * @param m (const MmPicture*)
 * @return (MediaFrame*) NULL: it could not be decoded
 */
static MediaFrame* picture(Remote* r, const MmPicture* m) {
    static u64 serial = 0x51e3779b97f4a7c1;
    IpcShm* from      = &r->slots[m->slot];
    if (m->pixels.h != IPC_NO_HANDLE) {
        ipc_shm_free(from);
        ipc_shm_open(from, &m->pixels, false);
    }
    if (!m->w || !m->h || from->n < (size_t)m->w * m->h * 4)
        return NULL;
    Picture* p = xcalloc(1, sizeof *p);
    Surface* s = xcalloc(1, sizeof *s);
    p->r       = r;
    p->slot    = m->slot;
    *s         = (Surface){.px     = (u32*)(void*)from->p,
                           .w      = (int)m->w,
                           .h      = (int)m->h,
                           .stride = (int)m->w,
                           .frozen = true,
                           .sum    = serial += 2};
    p->f       = (MediaFrame){.refs    = 1,
                              .s       = s,
                              .w       = (int)m->full_w,
                              .h       = (int)m->full_h,
                              .pts     = time_of(m->pts),
                              .dur     = time_of(m->dur),
                              .release = picture_release};
    r->refs++;
    return &p->f;
}

/**
 * Give a device what it has made in the browser. The lock is held, but not while its listeners get
 * it.
 * @param r (Remote*)
 * @param in (const IpcIncoming*)
 * @return (void)
 */
static void live_hear(Remote* r, const IpcIncoming* in) {
    MediaFrame* f    = in->id == MM_PICTURE ? picture(r, in->body) : NULL;
    const MmHeard* m = in->body;
    if (!r->live)
        return;
    r->using = true;
    r->refs++;
    pthread_mutex_unlock(&far.lock);
    if (f)
        live_picture(r->live, f);
    else if (in->id == MM_OVER)
        live_over(r->live);
    else if (in->id == MM_HEARD && m->channels &&
             m->data.n == (size_t)m->n * m->channels * sizeof(f32))
        live_sound(r->live, (const f32*)(const void*)m->data.p, (int)m->n, (int)m->channels);
    if (f)
        media_frame_unref(f);
    pthread_mutex_lock(&far.lock);
    r->using = false;
    pthread_cond_broadcast(&far.news);
    remote_unref(r);
}

/**
 * LiveSource.unused: nobody wants what a device makes.
 * @param ud (void*) Remote
 * @return (void)
 */
static void live_unused(void* ud) {
    Remote* r = ud;
    pthread_mutex_lock(&far.lock);
    while (r->using && !pthread_equal(pthread_self(), far.reader))
        pthread_cond_wait(&far.news, &far.lock);
    r->live = NULL;
    remote_close(r);
    pthread_mutex_unlock(&far.lock);
}

/**
 * Get what a device of the browser makes.
 * @param token (u64) by which the browser knows it
 * @param sound (bool) it is a microphone
 * @return (LiveSource*) or NULL
 */
LiveSource* far_media_device(u64 token, bool sound) {
    if (!far.c)
        return NULL;
    pthread_mutex_lock(&far.lock);
    Remote* r     = remote_new();
    r->live       = live_new(sound ? MEDIA_AUDIO : MEDIA_VIDEO, live_unused, r);
    LiveSource* s = r->live;
    say(r, MM_LIVE, &(MmLive){token});
    const bool ok = wait_answer(r);
    pthread_mutex_unlock(&far.lock);
    if (ok)
        return s;
    live_unref(s);
    return NULL;
}

/**
 * Take in samples that a remote has asked for, if they are as many as it has room for.
 * @param r (Remote*)
 * @param m (const MmSamples*)
 * @return (void)
 */
static void hear_samples(Remote* r, const MmSamples* m) {
    const size_t bytes = m->n ? (size_t)(m->n - 1) * (size_t)r->channels * sizeof(f32) : 0;
    r->ok              = m->n && r->samples && (int)m->n - 1 <= r->cap && m->data.n == bytes;
    if (r->ok) {
        memcpy(r->samples, m->data.p, bytes);
        r->n = (int)m->n - 1;
    }
}

/**
 * Take in a message. The lock is held, but not while a player gets its picture.
 * @param in (const IpcIncoming*)
 * @return (void)
 */
static void hear(const IpcIncoming* in) {
    Remote* r = NULL;
    for (size_t i = 0; i < far.remotes.n && !r; i++)
        r = far.remotes.p[i]->number == in->serial ? far.remotes.p[i] : NULL;
    if (!r)
        return;
    if (in->id == MM_HEARD || in->id == MM_OVER || (in->id == MM_PICTURE && r->live)) {
        live_hear(r, in);
        return;
    }
    if (in->id == MM_PICTURE) {
        if (!r->out)
            return;
        MediaFrame* f = picture(r, in->body);
        r->refs++;
        pthread_mutex_unlock(&far.lock);
        r->out(r->ud, f);
        pthread_mutex_lock(&far.lock);
        remote_unref(r);
        return;
    }
    if (in->id == MM_PART) {
        buf_puts(&far.parts, ((const MmSamples*)in->body)->data);
        return;
    }
    if (in->id == MM_ROOM || in->id == MM_ENC_FREE || in->id == MM_FORMAT || in->id == MM_CODED) {
        if (!encoder_hear(r, in))
            return;
    } else if (in->id == MM_READY) {
        r->ok = ((const MmReady*)in->body)->ok;
    } else if (in->id == MM_SAMPLES) {
        hear_samples(r, in->body);
    } else if (in->id == MM_CHIP) {
        r->chip = ipc_claim(far.c);
        r->ok   = r->chip != IPC_NO_HANDLE;
    } else if (in->id == MM_RING) {
        const MmRing* m = in->body;
        r->latency      = m->latency;
        r->ok           = ipc_shm_open(&r->ring, &m->ring, true);
    }
    r->answered = true;
    pthread_cond_broadcast(&far.news);
}

/**
 * The thread that reads the channel.
 * @param ud (void*) not used
 * @return (void*)
 */
static void* listen_to(void* ud) {
    pthread_mutex_lock(&far.lock);
    far.reader = pthread_self();
    while (!far.over) {
        IpcIncoming in;
        const IpcResult r = ipc_recv(far.c, &in, 0);
        if (r == IPC_GOT) {
            hear(&in);
        } else if (r == IPC_NOTHING) {
            const bool unsent = ipc_unsent(far.c) > 0;
            pthread_mutex_unlock(&far.lock);
            far_media_wait(&far.bell, far.c, unsent);
            pthread_mutex_lock(&far.lock);
        } else {
            far.over = true;
        }
    }
    pthread_cond_broadcast(&far.news);
    pthread_mutex_unlock(&far.lock);
    return ud;
}

/**
 * Get a way to something from the browser.
 * @param what (MediaMessage) MM_GPU or MM_CALLS
 * @param slot (u32) for MM_GPU 1: for WebGPU
 * @return (IpcHandle) or IPC_NO_HANDLE
 */
static IpcHandle open_way(MediaMessage what, u32 slot) {
    pthread_mutex_lock(&far.lock);
    Remote* r = remote_new();
    say(r, what, &(MmSlot){slot});
    const IpcHandle h = wait_answer(r) ? r->chip : IPC_NO_HANDLE;
    remote_gone(r);
    pthread_mutex_unlock(&far.lock);
    return h;
}

/**
 * Get the graphics chip, for one page; what gpu_open does here.
 * @param webgpu (bool) for WebGPU, else for WebGL
 * @return (Gpu*)
 */
static Gpu* open_chip(bool webgpu) {
    const IpcHandle h = open_way(MM_GPU, webgpu);
    return h == IPC_NO_HANDLE ? NULL : gpu_join(h);
}

/**
 * Get the sockets of calls, once the user has allowed them.
 * @return (IpcHandle)
 */
static IpcHandle open_calls(void) { return open_way(MM_CALLS, 0); }

/**
 * MediaPlatform.encodes: what the browser said it can code.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool encodes(MediaCodec c) {
    const int bit = c == CODEC_H264 ? CAN_H264 : c == CODEC_AAC ? CAN_AAC : CAN_OPUS;
    return far.codecs >> bit & 1;
}

/**
 * Have the browser decode and play for this process from now on.
 * @param h (IpcHandle) taken
 * @param codecs (u32) that it can
 * @return (void)
 */
void far_media_join(IpcHandle h, u32 codecs) {
    static MediaPlatform there = {.can          = can,
                                  .video_open   = video_open,
                                  .video_decode = video_decode,
                                  .video_size   = video_size,
                                  .video_wait   = video_wait,
                                  .video_close  = decoder_close,
                                  .audio_open   = audio_open,
                                  .audio_decode = audio_decode,
                                  .audio_close  = decoder_close,
                                  .sink_open    = sink_open,
                                  .sink_close   = sink_close,
                                  .encodes      = encodes};
    media_absent               = codecs >> CAN_NOTHING & 1;
    if (codecs >> CAN_H264 & 1) {
        there.picture_encoder       = picture_encoder;
        there.picture_encode        = picture_encode;
        there.picture_encoder_bits  = picture_encoder_bits;
        there.picture_encoder_close = encoder_close;
    }
    if (codecs >> CAN_AAC & 1 || codecs >> CAN_OPUS & 1) {
        there.sound_encoder        = sound_encoder;
        there.sound_encoder_format = sound_encoder_format;
        there.sound_encode         = sound_encode;
        there.sound_encoder_close  = encoder_close;
    }
    there.holds = codecs >> CAN_HOLD & 1;
    pthread_t th;
    if (far.c)
        return;
    far.c      = ipc_open(h, IPC_CHILD, &far_media_protocol);
    far.codecs = codecs;
    if (!os_bell_new(&far.bell) || pthread_create(&th, NULL, listen_to, NULL))
        return;
    pthread_detach(th);
    media_set_platform(&there);
    gpu_open_by(open_chip);
    rtc_elsewhere(open_calls);
}
