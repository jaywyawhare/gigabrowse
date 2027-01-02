#include "far_media.h"
#include "gpu.h"
#include "livemedia.h"
#include "net.h"
#include "os.h"
#include "rtc.h"
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>

enum { LIVE_SLOTS = 4, ENC_SIDE = 8192, OBJECTS_MOST = 64, SIDE_MOST = 16384, FLUSH_MS = 2000 };

#define BITS(T, m) IPC_NUM(T, m, UINT32_MAX)
#define TIME(T, m) IPC_NUM(T, m, UINT64_MAX)

static const IpcMessage messages[] = {
    [MM_OPEN] = IPC_MESSAGE(
        MmOpen, IPC_CHILD, IPC_NUM(MmOpen, kind, MEDIA_KINDS - 1),
        IPC_NUM(MmOpen, codec, CODEC_COUNT - 1), IPC_NUM(MmOpen, w, SIDE_MOST),
        IPC_NUM(MmOpen, h, SIDE_MOST), IPC_NUM(MmOpen, turn, 3), IPC_NUM(MmOpen, primaries, 255),
        IPC_NUM(MmOpen, transfer, 255), IPC_NUM(MmOpen, matrix, 255), IPC_NUM(MmOpen, full, 1),
        IPC_NUM(MmOpen, rate, 768000), IPC_NUM(MmOpen, channels, 8),
        IPC_NUM(MmOpen, frames, SAMPLES_MOST), IPC_BLOB(MmOpen, config, 64 << 10)),
    [MM_PACKET] = IPC_MESSAGE(MmPacket, IPC_CHILD, TIME(MmPacket, pts), TIME(MmPacket, dts),
                              TIME(MmPacket, dur), IPC_NUM(MmPacket, cap, SAMPLES_MOST),
                              IPC_NUM(MmPacket, key, 1), IPC_NUM(MmPacket, show, 1),
                              IPC_BLOB(MmPacket, data, PACKET_PART)),
    [MM_SIZE]   = IPC_MESSAGE(MmSize, IPC_CHILD, IPC_NUM(MmSize, w, SIDE_MOST),
                              IPC_NUM(MmSize, h, SIDE_MOST)),
    [MM_WAIT]   = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, 0)),
    [MM_CLOSE]  = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, 0)),
    [MM_FREE]   = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, MEDIA_SLOTS - 1)),
    [MM_SINK] =
        IPC_MESSAGE(MmSink, IPC_CHILD, IPC_NUM(MmSink, rate, 768000), IPC_NUM(MmSink, channels, 8),
                    IPC_NUM(MmSink, latency, 1000), IPC_STR(MmSink, device, 80)),
    [MM_PART]       = IPC_MESSAGE(MmSamples, IPC_CHILD | IPC_BROKER, IPC_NUM(MmSamples, n, 0),
                                  IPC_BLOB(MmSamples, data, PACKET_PART)),
    [MM_GPU]        = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, 1)),
    [MM_ENCODE]     = IPC_MESSAGE(MmEncode, IPC_CHILD, IPC_NUM(MmEncode, kind, MEDIA_KINDS - 1),
                                  IPC_NUM(MmEncode, codec, CODEC_COUNT - 1),
                                  IPC_NUM(MmEncode, w, ENC_SIDE), IPC_NUM(MmEncode, h, ENC_SIDE),
                                  IPC_NUM(MmEncode, bits, 1 << 28), IPC_NUM(MmEncode, rate, 48000),
                                  IPC_NUM(MmEncode, channels, 2), IPC_NUM(MmEncode, live, 1)),
    [MM_ENC_SHOW]   = IPC_MESSAGE(MmEncShow, IPC_CHILD, IPC_NUM(MmEncShow, slot, ENC_SLOTS - 1),
                                  TIME(MmEncShow, at), IPC_NUM(MmEncShow, key, 1)),
    [MM_ENC_BITS]   = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, 1 << 28)),
    [MM_ENC_SOUND]  = IPC_MESSAGE(MmSamples, IPC_CHILD, IPC_NUM(MmSamples, n, 0),
                                  IPC_BLOB(MmSamples, data, PACKET_PART)),
    [MM_ENC_FINISH] = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, 0)),
    [MM_CALLS]      = IPC_MESSAGE(MmSlot, IPC_CHILD, IPC_NUM(MmSlot, slot, 0)),
    [MM_ROOM]       = IPC_MESSAGE(MmRoom, IPC_BROKER, IPC_NUM(MmRoom, slot, ENC_SLOTS - 1),
                                  IPC_MEMORY(MmRoom, pixels, 1ull << 31)),
    [MM_ENC_FREE]   = IPC_MESSAGE(MmSlot, IPC_BROKER, IPC_NUM(MmSlot, slot, ENC_SLOTS - 1)),
    [MM_FORMAT] =
        IPC_MESSAGE(MmFormat, IPC_BROKER, IPC_NUM(MmFormat, ok, 1),
                    IPC_NUM(MmFormat, codec, CODEC_COUNT - 1), IPC_NUM(MmFormat, w, SIDE_MOST),
                    IPC_NUM(MmFormat, h, SIDE_MOST), IPC_NUM(MmFormat, rate, 768000),
                    IPC_NUM(MmFormat, channels, 8), IPC_NUM(MmFormat, frames, SAMPLES_MOST),
                    IPC_NUM(MmFormat, primaries, 255), IPC_NUM(MmFormat, transfer, 255),
                    IPC_NUM(MmFormat, matrix, 255), IPC_NUM(MmFormat, full, 1),
                    IPC_BLOB(MmFormat, config, 64 << 10)),
    [MM_CODED] = IPC_MESSAGE(MmCoded, IPC_BROKER, TIME(MmCoded, pts), TIME(MmCoded, dts),
                             TIME(MmCoded, dur), IPC_NUM(MmCoded, key, 1), IPC_NUM(MmCoded, ok, 1),
                             IPC_BLOB(MmCoded, data, PACKET_PART)),
    [MM_LIVE]  = IPC_MESSAGE(MmLive, IPC_CHILD, TIME(MmLive, token)),
    [MM_OVER]  = IPC_MESSAGE(MmSlot, IPC_BROKER, IPC_NUM(MmSlot, slot, 0)),
    [MM_HEARD] = IPC_MESSAGE(MmHeard, IPC_BROKER, IPC_NUM(MmHeard, n, SAMPLES_MOST),
                             IPC_NUM(MmHeard, channels, 8), IPC_BLOB(MmHeard, data, PACKET_PART)),
    [MM_CHIP]  = IPC_MESSAGE(MmChip, IPC_BROKER, IPC_MEMORY(MmChip, relay, 1)),
    [MM_READY] = IPC_MESSAGE(MmReady, IPC_BROKER, IPC_NUM(MmReady, ok, 1)),
    [MM_PICTURE] =
        IPC_MESSAGE(MmPicture, IPC_BROKER, IPC_NUM(MmPicture, slot, MEDIA_SLOTS - 1),
                    IPC_NUM(MmPicture, w, SIDE_MOST), IPC_NUM(MmPicture, h, SIDE_MOST),
                    BITS(MmPicture, full_w), BITS(MmPicture, full_h), TIME(MmPicture, pts),
                    TIME(MmPicture, dur), IPC_MEMORY(MmPicture, pixels, 1ull << 31)),
    [MM_SAMPLES] = IPC_MESSAGE(MmSamples, IPC_BROKER, IPC_NUM(MmSamples, n, SAMPLES_MOST + 1),
                               IPC_BLOB(MmSamples, data, 1000 << 10)),
    [MM_RING]    = IPC_MESSAGE(MmRing, IPC_BROKER, IPC_NUM(MmRing, latency, 10000),
                               IPC_MEMORY(MmRing, ring, 1ull << 20)),
};

const IpcProtocol far_media_protocol = {"media", messages, MM_COUNT};

typedef struct Slot {
    IpcShm shared;
    bool busy;
} Slot;

typedef struct FarMedia Serving;

typedef struct Object {
    Serving* s;
    u32 number;
    MediaFormat* fmt;
    void* dec;
    Slot slots[MEDIA_SLOTS];
    IpcShm ring;
    int channels;
    u64 live;
    void* enc;
    bool enc_sound;
    IpcShm rooms[ENC_SLOTS];
    int enc_w, enc_h, enc_bytes;
    const MediaFormat* said;
} Object;

struct FarMedia {
    atomic_int refs;
    atomic_bool calls;
    struct NetGate* gate;
    IpcChannel* c;
    OsBell bell;
    pthread_mutex_t lock;
    Object* objects[OBJECTS_MOST];
    int n;
    Buf parts;
};

/**
 * Wait until a channel has something or the bell rings, or a moment for room again for what
 * is unsent.
 * @param bell (const OsBell*)
 * @param c (const IpcChannel*)
 * @param unsent (bool)
 * @return (void)
 */
void far_media_wait(const OsBell* bell, const IpcChannel* c, bool unsent) {
    const int both[] = {(int)ipc_waits(c), bell->fd};
    if (unsent)
        os_sock_wait(both[0], true, 20);
    else if (os_bells_wait(both, 2, -1))
        os_bell_quiet(bell);
}

/**
 * Return which codecs the system decodes, a bit for each.
 * @return (u32)
 */
u32 far_media_codecs(void) {
    const MediaPlatform* p = media_platform();
    u32 mask               = 0;
    if (media_absent)
        return 1u << CAN_NOTHING;
    for (int c = 1; c < CODEC_COUNT && p->can; c++)
        mask |= (u32)p->can((MediaCodec)c) << c;
    mask |= (u32)media_encodes(CODEC_H264) << CAN_H264;
    mask |= (u32)media_encodes(CODEC_AAC) << CAN_AAC;
    mask |= (u32)media_encodes(CODEC_OPUS) << CAN_OPUS;
    mask |= (u32)p->holds << CAN_HOLD;
    return mask;
}

/**
 * Send a message, from any thread.
 * @param o (const Object*)
 * @param id (u32)
 * @param body (const void*)
 * @return (void)
 */
static void say(const Object* o, u32 id, const void* body) {
    pthread_mutex_lock(&o->s->lock);
    ipc_send(o->s->c, id, o->number, body);
    if (ipc_unsent(o->s->c))
        os_bell_ring(&o->s->bell);
    pthread_mutex_unlock(&o->s->lock);
}

/**
 * Find memory for a picture that the renderer does not look at.
 * @param o (Object*)
 * @param n (size_t) bytes
 * @param fresh (bool*) the renderer does not have it yet
 * @return (int) -1: there is none
 */
static int free_slot(Object* o, size_t n, bool* fresh) {
    int at = -1;
    pthread_mutex_lock(&o->s->lock);
    for (int i = 0; i < MEDIA_SLOTS && (at < 0 || o->slots[at].shared.n != n); i++)
        if (!o->slots[i].busy && (at < 0 || o->slots[i].shared.n == n))
            at = i;
    if (at >= 0)
        o->slots[at].busy = true;
    pthread_mutex_unlock(&o->s->lock);
    *fresh = at >= 0 && o->slots[at].shared.n != n;
    if (*fresh) {
        ipc_shm_free(&o->slots[at].shared);
        if (!ipc_shm_new(&o->slots[at].shared, n, false)) {
            o->slots[at].busy = false;
            return -1;
        }
    }
    return at;
}

/**
 * MediaPlatform.video_open's `out`: copy the picture to where the renderer sees it.
 * @param ud (void*) Object
 * @param f (MediaFrame*) taken; NULL: damaged
 * @return (void)
 */
static void picture(void* ud, MediaFrame* f) {
    Object* o          = ud;
    const Surface* s   = f ? f->s : NULL;
    bool fresh         = false;
    const bool fits    = s && s->w > 0 && s->h > 0 && s->w <= SIDE_MOST && s->h <= SIDE_MOST;
    const size_t bytes = fits ? (size_t)s->w * (size_t)s->h * 4 : 0;
    const int slot     = fits ? free_slot(o, bytes, &fresh) : -1;
    MmPicture m        = {.pixels.h = IPC_NO_HANDLE};
    if (slot >= 0) {
        const IpcShm* to = &o->slots[slot].shared;
        for (int y = 0; y < s->h; y++)
            memcpy(to->p + (size_t)y * (size_t)s->w * 4, s->px + (size_t)y * (size_t)s->stride,
                   (size_t)s->w * 4);
        m = (MmPicture){.slot   = (u32)slot,
                        .w      = (u32)s->w,
                        .h      = (u32)s->h,
                        .full_w = (u32)f->w,
                        .full_h = (u32)f->h,
                        .pts    = time_bits(f->pts),
                        .dur    = time_bits(f->dur),
                        .pixels = fresh ? ipc_shm_share(to) : m.pixels};
    }
    media_frame_unref(f);
    say(o, MM_PICTURE, &m);
}

/**
 * LiveListener: a camera has another picture.
 * @param ud (void*) Object
 * @param f (MediaFrame*) borrowed
 * @return (void)
 */
static void seen(void* ud, MediaFrame* f) {
    Object* o = ud;
    int free  = 0;
    pthread_mutex_lock(&o->s->lock);
    for (int i = 0; i < MEDIA_SLOTS; i++)
        free += !o->slots[i].busy;
    pthread_mutex_unlock(&o->s->lock);
    if (free > MEDIA_SLOTS - LIVE_SLOTS && f->s)
        picture(o, media_frame_ref(f));
}

/**
 * LiveListener: a microphone has heard something.
 * @param ud (void*) Object
 * @param pcm (const f32*)
 * @param n (int) frames
 * @param channels (int)
 * @return (void)
 */
static void heard(void* ud, const f32* pcm, int n, int channels) {
    if (n <= 0 || channels < 1 || channels > 8 ||
        (size_t)n * (size_t)channels * sizeof *pcm > PACKET_PART)
        return;
    say(ud, MM_HEARD,
        &(MmHeard){(u32)n, (u32)channels,
                   str_n((const char*)pcm, (size_t)n * (size_t)channels * sizeof *pcm)});
}

/**
 * LiveListener: a device is gone.
 * @param ud (void*) Object
 * @return (void)
 */
static void gone(void* ud) { say(ud, MM_OVER, &(MmSlot){0}); }

/**
 * Send what a device makes to a renderer that shows its number.
 * @param o (Object*)
 * @param token (u64)
 * @return (void)
 */
static void open_live(Object* o, u64 token) {
    bool sound;
    const LiveListener l = {o, seen, heard, gone};
    say(o, MM_READY, &(MmReady){true});
    if (token && far_lent_take(token, &l, &sound))
        o->live = token;
    else
        gone(o);
}

/**
 * Fill a piece for the speakers with what the renderer has put into the ring.
 * @param ud (void*) Object
 * @param out (f32*)
 * @param n (int) frames
 * @return (void)
 */
static void hear(void* ud, f32* out, int n) {
    const Object* o = ud;
    MediaRing* r    = (MediaRing*)(void*)o->ring.p;
    const f32* from = (const f32*)(const void*)(o->ring.p + RING_HEAD);
    const u32 at    = atomic_load_explicit(&r->taken, memory_order_relaxed);
    const u32 there = atomic_load_explicit(&r->put, memory_order_acquire) - at;
    const u32 take  = MIN(MIN(there, (u32)RING_FRAMES), (u32)n);
    const u32 c     = (u32)o->channels;
    for (u32 i = 0; i < take * c; i++) {
        const f32 v = from[((at * c) + i) % (RING_FRAMES * c)];
        out[i]      = v > -4 && v < 4 ? v : 0;
    }
    memset(out + take * c, 0, ((size_t)n - take) * c * sizeof *out);
    atomic_store_explicit(&r->taken, at + take, memory_order_release);
}

enum { OUTPUTS_NAMED = 32 };

static struct {
    char name[80], id[80];
} g_outputs[OUTPUTS_NAMED];

static pthread_mutex_t g_outputs_lock = PTHREAD_MUTEX_INITIALIZER;

/**
 * Note the name by which renderers were told of a device that plays.
 * @param name (const char*)
 * @param id (const char*) by which the system knows it
 * @return (void)
 */
void far_media_output_named(const char* name, const char* id) {
    static size_t next;
    pthread_mutex_lock(&g_outputs_lock);
    size_t i = 0;
    while (i < OUTPUTS_NAMED && strcmp(g_outputs[i].name, name) != 0)
        i++;
    if (i == OUTPUTS_NAMED)
        i = next++ % OUTPUTS_NAMED;
    snprintf(g_outputs[i].name, sizeof g_outputs[i].name, "%s", name);
    snprintf(g_outputs[i].id, sizeof g_outputs[i].id, "%s", id);
    pthread_mutex_unlock(&g_outputs_lock);
}

/**
 * Find the device that a renderer names; one it was never told of is the system's choice.
 * @param name (Str)
 * @param out (char[80])
 * @return (void)
 */
static void output_named(Str name, char out[80]) {
    out[0] = 0;
    pthread_mutex_lock(&g_outputs_lock);
    for (size_t i = 0; name.n && i < OUTPUTS_NAMED; i++)
        if (str_eq(name, str_c(g_outputs[i].name)))
            memcpy(out, g_outputs[i].id, sizeof g_outputs[i].id);
    pthread_mutex_unlock(&g_outputs_lock);
}

/**
 * Open the speakers for a renderer.
 * @param o (Object*)
 * @param m (const MmSink*)
 * @return (void)
 */
static void open_sink(Object* o, const MmSink* m) {
    const MediaPlatform* p = media_platform();
    const size_t bytes     = RING_HEAD + (size_t)RING_FRAMES * m->channels * sizeof(f32);
    f64 latency            = m->latency;
    o->channels            = (int)m->channels;
    if (m->channels && m->rate >= 3000 && !media_silent() && p->sink_open &&
        ipc_shm_new(&o->ring, bytes, true)) {
        char device[80];
        output_named(m->device, device);
        o->dec = p->sink_open((int)m->rate, o->channels, device, hear, o, &latency);
    }
    MmRing a = {.latency = (u32)CLAMP(latency, 0, 10000), .ring.h = IPC_NO_HANDLE};
    if (o->dec)
        a.ring = ipc_shm_share(&o->ring);
    say(o, MM_RING, &a);
}

/**
 * Decode a packet of sound and send what comes of it.
 * @param o (Object*)
 * @param data (Str)
 * @param cap (u32)
 * @return (void)
 */
static void samples(Object* o, Str data, u32 cap) {
    const size_t frame = (size_t)o->channels * sizeof(f32);
    cap                = (u32)MIN(cap, (1000u << 10) / frame);
    f32* out           = xcalloc(cap + 1u, frame);
    const int n        = cap ? media_platform()->audio_decode(o->dec, data, out, (int)cap) : -1;
    const bool ok      = n >= 0 && n <= (int)cap;
    say(o, MM_SAMPLES,
        &(MmSamples){.n    = ok ? (u32)n + 1 : 0,
                     .data = str_n((const char*)out, ok ? (size_t)n * frame : 0)});
    free(out);
}

/**
 * Say what an encoder makes is like, once for each format.
 * @param o (Object*)
 * @param f (const MediaFormat*) or NULL
 * @return (void)
 */
static void tell_format(Object* o, const MediaFormat* f) {
    MmFormat m = {.ok = f != NULL};
    if (f)
        m = (MmFormat){.ok        = true,
                       .codec     = f->codec,
                       .w         = (u32)f->w,
                       .h         = (u32)f->h,
                       .rate      = (u32)f->rate,
                       .channels  = (u32)f->channels,
                       .frames    = (u32)f->frames,
                       .primaries = f->primaries,
                       .transfer  = f->transfer,
                       .matrix    = f->matrix,
                       .full      = f->full,
                       .config    = buf_str(&f->config)};
    o->said = f;
    say(o, MM_FORMAT, &m);
}

/**
 * Send something coded, a long one in parts.
 * @param o (Object*)
 * @param m (MmCoded) without its data
 * @param data (Str)
 * @return (void)
 */
static void send_coded(Object* o, MmCoded m, Str data) {
    pthread_mutex_lock(&o->s->lock);
    for (; data.n > PACKET_PART; data = str_sub(data, PACKET_PART, data.n))
        ipc_send(o->s->c, MM_PART, o->number, &(MmSamples){.data = str_sub(data, 0, PACKET_PART)});
    m.data = data;
    ipc_send(o->s->c, MM_CODED, o->number, &m);
    if (ipc_unsent(o->s->c))
        os_bell_ring(&o->s->bell);
    pthread_mutex_unlock(&o->s->lock);
}

/**
 * MediaPlatform.picture_encoder's `out`: a picture is coded.
 * @param ud (void*) Object
 * @param k (const MediaPacket*)
 * @return (void)
 */
static void coded(void* ud, const MediaPacket* k) {
    Object* o = ud;
    if (k->fmt != o->said)
        tell_format(o, k->fmt);
    send_coded(o,
               (MmCoded){.pts = time_bits(k->pts),
                         .dts = time_bits(k->dts),
                         .dur = time_bits(k->dur),
                         .key = k->key,
                         .ok  = true},
               str_n(k->data, k->n));
}

/**
 * Open an encoder for a renderer.
 * @param o (Object*)
 * @param m (const MmEncode*)
 * @return (void)
 */
static void open_encoder(Object* o, const MmEncode* m) {
    const MediaPlatform* p = media_platform();
    const MediaEncode want = {.codec    = (MediaCodec)m->codec,
                              .w        = (int)m->w,
                              .h        = (int)m->h,
                              .bits     = (int)m->bits,
                              .rate     = (int)m->rate,
                              .channels = (int)m->channels,
                              .live     = m->live};
    o->enc_sound           = m->kind == MEDIA_AUDIO;
    if (o->enc_sound) {
        o->enc               = p->sound_encoder ? p->sound_encoder(&want) : NULL;
        const MediaFormat* f = o->enc ? p->sound_encoder_format(o->enc) : NULL;
        o->enc_bytes         = f ? f->frames * f->channels * (int)sizeof(f32) : 0;
        tell_format(o, f);
        return;
    }
    const size_t bytes = (size_t)m->w * m->h * 4;
    bool ok            = p->picture_encoder && m->w >= 16 && m->h >= 16;
    for (int i = 0; ok && i < ENC_SLOTS; i++)
        ok = ipc_shm_new(&o->rooms[i], bytes, true);
    o->enc_w = (int)m->w;
    o->enc_h = (int)m->h;
    if (ok)
        o->enc = p->picture_encoder(&want, coded, o);
    for (int i = 0; o->enc && i < ENC_SLOTS; i++)
        say(o, MM_ROOM, &(MmRoom){(u32)i, ipc_shm_share(&o->rooms[i])});
    say(o, MM_READY, &(MmReady){o->enc != NULL});
}

/**
 * Close an encoder; its last pictures come out first.
 * @param o (Object*)
 * @return (void)
 */
static void encoder_close(Object* o) {
    if (o->enc && o->enc_sound)
        media_platform()->sound_encoder_close(o->enc);
    else if (o->enc)
        media_platform()->picture_encoder_close(o->enc);
    o->enc = NULL;
}

/**
 * Do what a renderer wants of an encoder.
 * @param o (Object*) with one
 * @param in (const IpcIncoming*)
 * @return (bool) false: that makes no sense
 */
static bool encode(Object* o, const IpcIncoming* in) {
    const MediaPlatform* p = media_platform();
    if (in->id == MM_ENC_FINISH) {
        encoder_close(o);
        say(o, MM_READY, &(MmReady){true});
        return true;
    }
    if (o->enc_sound) {
        const Str pcm = in->id == MM_ENC_SOUND ? ((const MmSamples*)in->body)->data : S("");
        u8 out[8192];
        f32 in_place[4096];
        if (!pcm.n || (int)pcm.n != o->enc_bytes || pcm.n > sizeof in_place)
            return false;
        memcpy(in_place, pcm.p, pcm.n);
        const int n = p->sound_encode(o->enc, in_place, out, sizeof out);
        send_coded(o, (MmCoded){.ok = n >= 0},
                   str_n((const char*)out, (size_t)CLAMP(n, 0, (int)sizeof out)));
        return true;
    }
    if (in->id == MM_ENC_BITS) {
        p->picture_encoder_bits(o->enc, (int)((const MmSlot*)in->body)->slot);
        return true;
    }
    if (in->id != MM_ENC_SHOW)
        return false;
    const MmEncShow* m = in->body;
    Surface s          = {0};
    s.px               = (u32*)(void*)o->rooms[m->slot].p;
    s.w = s.stride = o->enc_w;
    s.h            = o->enc_h;
    MediaFrame f   = {.refs = 1, .s = &s, .w = s.w, .h = s.h};
    p->picture_encode(o->enc, &f, time_of(m->at), m->key);
    say(o, MM_ENC_FREE, &(MmSlot){m->slot});
    return true;
}

/**
 * Close a decoder or an output.
 * @param o (Object*) freed
 * @return (void)
 */
static void object_free(Object* o) {
    const MediaPlatform* p = media_platform();
    if (o->live)
        far_lent_end(o->live);
    if (o->dec && !o->fmt) {
        p->sink_close(o->dec);
    } else if (o->dec && o->fmt->kind == MEDIA_VIDEO) {
        p->video_wait(o->dec);
        p->video_close(o->dec);
    } else if (o->dec) {
        p->audio_close(o->dec);
    }
    encoder_close(o);
    for (int i = 0; i < MEDIA_SLOTS; i++)
        ipc_shm_free(&o->slots[i].shared);
    for (int i = 0; i < ENC_SLOTS; i++)
        ipc_shm_free(&o->rooms[i]);
    ipc_shm_free(&o->ring);
    media_format_unref(o->fmt);
    free(o);
}

/**
 * Find a decoder or an output.
 * @param s (const Serving*)
 * @param number (u32)
 * @return (int) -1: there is none
 */
static int find(const Serving* s, u32 number) {
    for (int i = 0; i < s->n; i++)
        if (s->objects[i]->number == number)
            return i;
    return -1;
}

/**
 * Make a decoder or an output, as a renderer wants.
 * @param s (Serving*)
 * @param in (const IpcIncoming*)
 * @return (bool) false: there are too many, or one has that number
 */
static bool make(Serving* s, const IpcIncoming* in) {
    const MediaPlatform* p = media_platform();
    if (s->n == OBJECTS_MOST || find(s, in->serial) >= 0)
        return false;
    Object* o = xcalloc(1, sizeof *o);
    o->s      = s;
    o->number = in->serial;
    o->ring   = (IpcShm){.peer = IPC_NO_HANDLE};
    for (int i = 0; i < MEDIA_SLOTS; i++)
        o->slots[i].shared.peer = IPC_NO_HANDLE;
    for (int i = 0; i < ENC_SLOTS; i++)
        o->rooms[i].peer = IPC_NO_HANDLE;
    s->objects[s->n++] = o;
    if (in->id == MM_SINK) {
        open_sink(o, in->body);
        return true;
    }
    if (in->id == MM_LIVE) {
        open_live(o, ((const MmLive*)in->body)->token);
        return true;
    }
    if (in->id == MM_ENCODE) {
        open_encoder(o, in->body);
        return true;
    }
    const MmOpen* m = in->body;
    MediaFormat* f  = media_format_new((MediaKind)m->kind, (MediaCodec)m->codec);
    f->w            = (int)m->w;
    f->h            = (int)m->h;
    f->turn         = (int)m->turn;
    f->primaries    = (u8)m->primaries;
    f->transfer     = (u8)m->transfer;
    f->matrix       = (u8)m->matrix;
    f->full         = m->full;
    f->rate         = (int)m->rate;
    f->channels     = (int)m->channels;
    f->frames       = (int)m->frames;
    buf_puts(&f->config, m->config);
    o->fmt      = f;
    o->channels = f->channels;
    if (m->kind == MEDIA_VIDEO)
        o->dec = p->video_open ? p->video_open(f, picture, o) : NULL;
    else if (p->audio_open && f->rate >= 3000 && f->channels > 0)
        o->dec = p->audio_open(f);
    say(o, MM_READY, &(MmReady){o->dec != NULL});
    return true;
}

/**
 * Give a packet to its decoder.
 * @param o (Object*)
 * @param m (const MmPacket*)
 * @param data (Str) all of it
 * @return (void)
 */
static void packet(Object* o, const MmPacket* m, Str data) {
    if (o->fmt->kind == MEDIA_AUDIO) {
        samples(o, data, m->cap);
        return;
    }
    const MediaPacket k = {.fmt  = o->fmt,
                           .pts  = time_of(m->pts),
                           .dts  = time_of(m->dts),
                           .dur  = MAX(time_of(m->dur), 0),
                           .key  = m->key,
                           .data = (char*)data.p,
                           .n    = data.n};
    if (!media_platform()->video_decode(o->dec, &k, m->show) && m->show)
        picture(o, NULL);
}

/**
 * Do what a renderer wants of something it has opened.
 * @param o (Object*)
 * @param in (const IpcIncoming*)
 * @return (bool) false: that makes no sense
 */
static bool use(Object* o, const IpcIncoming* in) {
    const MediaPlatform* p = media_platform();
    Serving* s             = o->s;
    const bool video       = o->dec && o->fmt && o->fmt->kind == MEDIA_VIDEO;
    if (o->enc)
        return encode(o, in);
    if (in->id == MM_PACKET && o->dec && o->fmt) {
        const MmPacket* m = in->body;
        buf_puts(&s->parts, m->data);
        packet(o, m, buf_str(&s->parts));
        s->parts.n = 0;
        return true;
    }
    if (in->id == MM_FREE) {
        pthread_mutex_lock(&s->lock);
        o->slots[((const MmSlot*)in->body)->slot].busy = false;
        pthread_mutex_unlock(&s->lock);
        return true;
    }
    if (in->id == MM_SIZE && video) {
        if (p->video_size)
            p->video_size(o->dec, (int)((const MmSize*)in->body)->w,
                          (int)((const MmSize*)in->body)->h);
        return true;
    }
    if (in->id != MM_WAIT || !video)
        return false;
    p->video_wait(o->dec);
    say(o, MM_READY, &(MmReady){true});
    return true;
}

/**
 * Give a renderer the way to a process for the graphics chip, or to the sockets of calls.
 * @param s (Serving*)
 * @param serial (u32) of its question
 * @param calls (bool)
 * @param webgpu (bool) the chip is for WebGPU
 * @return (void)
 */
static void give_way(Serving* s, u32 serial, bool calls, bool webgpu) {
    MmChip a      = {.relay = {.h = IPC_NO_HANDLE, .size = 1}};
    const bool ok = calls ? atomic_load(&s->calls) && rtc_relay(&a.relay.h, s->gate)
                          : gpu_relay(&a.relay.h, webgpu);
    pthread_mutex_lock(&s->lock);
    ipc_send(s->c, MM_CHIP, serial, &a);
    pthread_mutex_unlock(&s->lock);
    if (ok)
        os_sock_close((int)a.relay.h);
}

/**
 * Do what a renderer wants.
 * @param s (Serving*)
 * @param in (const IpcIncoming*)
 * @return (bool) false: only one that was taken over wants that
 */
static bool handle(Serving* s, const IpcIncoming* in) {
    if (in->id == MM_PART) {
        buf_puts(&s->parts, ((const MmSamples*)in->body)->data);
        return s->parts.n < PACKET_MOST;
    }
    if (in->id == MM_OPEN || in->id == MM_SINK || in->id == MM_LIVE || in->id == MM_ENCODE)
        return make(s, in);
    if (in->id == MM_GPU || in->id == MM_CALLS) {
        give_way(s, in->serial, in->id == MM_CALLS,
                 in->id == MM_GPU && ((const MmSlot*)in->body)->slot);
        return true;
    }
    const int at = find(s, in->serial);
    if (at < 0)
        return false;
    if (in->id != MM_CLOSE)
        return use(s->objects[at], in);
    object_free(s->objects[at]);
    s->objects[at] = s->objects[--s->n];
    return true;
}

/**
 * The thread that serves a renderer, until that is gone or asks for nonsense.
 * @param ud (void*) Serving
 * @return (void*)
 */
static void* serve(void* ud) {
    Serving* s = ud;
    for (bool ok = true; ok;) {
        IpcIncoming in;
        pthread_mutex_lock(&s->lock);
        const IpcResult r = ipc_recv(s->c, &in, 0);
        const bool unsent = ipc_unsent(s->c) > 0;
        pthread_mutex_unlock(&s->lock);
        if (r == IPC_NOTHING)
            far_media_wait(&s->bell, s->c, unsent);
        else
            ok = r == IPC_GOT && handle(s, &in);
    }
    while (s->n)
        object_free(s->objects[--s->n]);
    far_media_leave(s);
    return NULL;
}

/**
 * Let go of what serves a renderer; its thread goes on until the renderer is gone.
 * @param m (FarMedia*) NULL is allowed
 * @return (void)
 */
void far_media_leave(FarMedia* m) {
    if (!m || atomic_fetch_sub(&m->refs, 1) != 1)
        return;
    net_gate_drop(m->gate);
    os_bell_free(&m->bell);
    ipc_free(m->c);
    pthread_mutex_destroy(&m->lock);
    buf_free(&m->parts);
    free(m);
}

/**
 * The user has allowed calls to a page of a renderer.
 * @param m (FarMedia*) NULL is allowed
 * @return (void)
 */
void far_media_calls(FarMedia* m) {
    if (m)
        atomic_store(&m->calls, true);
}

/**
 * Serve a channel in a thread of its own until the other end is gone.
 * @param h (IpcHandle) taken
 * @param gate (NetGate*) taken
 * @return (FarMedia*) for far_media_leave, or NULL
 */
FarMedia* far_media_serve(IpcHandle h, NetGate* gate) {
    pthread_t th;
    Serving* s = xcalloc(1, sizeof *s);
    s->c       = ipc_open(h, IPC_BROKER, &far_media_protocol);
    s->bell    = (OsBell){-1, -1};
    s->gate    = gate;
    atomic_init(&s->refs, 2);
    pthread_mutex_init(&s->lock, NULL);
    if (!os_bell_new(&s->bell) || pthread_create(&th, NULL, serve, s)) {
        far_media_leave(s);
        far_media_leave(s);
        return NULL;
    }
    pthread_detach(th);
    return s;
}
