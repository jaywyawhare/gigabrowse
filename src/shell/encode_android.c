#include "encode_android.h"
#include "media_nal.h"
#include <dlfcn.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

enum { ENC_FLAG = 1, COLOR_NV12 = 21, CFG_FLAG = 2, KEY_FLAG = 1 };

static struct {
    void* lib;
    AMediaCodec* (*by_type)(const char*);
    media_status_t (*configure)(AMediaCodec*, const AMediaFormat*, ANativeWindow*, AMediaCrypto*,
                                uint32_t);
    media_status_t (*start)(AMediaCodec*);
    media_status_t (*stop)(AMediaCodec*);
    media_status_t (*drop)(AMediaCodec*);
    uint8_t* (*in_buf)(AMediaCodec*, size_t, size_t*);
    uint8_t* (*out_buf)(AMediaCodec*, size_t, size_t*);
    ssize_t (*in_ix)(AMediaCodec*, int64_t);
    media_status_t (*queue)(AMediaCodec*, size_t, off_t, size_t, uint64_t, uint32_t);
    ssize_t (*out_ix)(AMediaCodec*, AMediaCodecBufferInfo*, int64_t);
    media_status_t (*release)(AMediaCodec*, size_t, bool);
    AMediaFormat* (*fmt_new)(void);
    media_status_t (*fmt_drop)(AMediaFormat*);
    void (*fmt_set_i32)(AMediaFormat*, const char*, int32_t);
    void (*fmt_set_str)(AMediaFormat*, const char*, const char*);
    bool ready;
} g_enc;

typedef struct PictureEnc {
    void (*out)(void* ud, const MediaPacket* p);
    void* ud;
    MediaFormat* fmt;
    AMediaCodec* codec;
    int w, h, bits;
    f64 last;
    u8* nv;
} PictureEnc;

typedef struct SoundEnc {
    MediaFormat* fmt;
    AMediaCodec* codec;
    i16* pcm;
} SoundEnc;

/**
 * Load MediaCodec for coding.
 * @return (void)
 */
void encode_android_load(void) {
    static const char* const names[] = {"AMediaCodec_createEncoderByType",
                                        "AMediaCodec_configure",
                                        "AMediaCodec_start",
                                        "AMediaCodec_stop",
                                        "AMediaCodec_delete",
                                        "AMediaCodec_getInputBuffer",
                                        "AMediaCodec_getOutputBuffer",
                                        "AMediaCodec_dequeueInputBuffer",
                                        "AMediaCodec_queueInputBuffer",
                                        "AMediaCodec_dequeueOutputBuffer",
                                        "AMediaCodec_releaseOutputBuffer",
                                        "AMediaFormat_new",
                                        "AMediaFormat_delete",
                                        "AMediaFormat_setInt32",
                                        "AMediaFormat_setString",
                                        NULL};
    if (!g_enc.lib)
        g_enc.lib = media_dlopen("libmediandk.so", (void**)&g_enc.by_type, names);
    g_enc.ready = g_enc.lib != NULL;
}

/**
 * Tell whether a codec can be coded here.
 * @param c (MediaCodec)
 * @return (bool)
 */
bool android_encode_ready(MediaCodec c) {
    const char* mime = c == CODEC_H264   ? "video/avc"
                       : c == CODEC_OPUS ? "audio/opus"
                       : c == CODEC_AAC  ? "audio/mp4a-latm"
                                         : NULL;
    AMediaCodec* d;
    encode_android_load();
    if (!g_enc.ready || !mime)
        return false;
    d = g_enc.by_type(mime);
    if (!d)
        return false;
    g_enc.drop(d);
    return true;
}

/**
 * Turn a picture into NV12 of the size of the encoder.
 * @param e (PictureEnc*)
 * @param s (const Surface*)
 * @return (void)
 */
static void to_nv12(PictureEnc* e, const Surface* s) {
    u8 *y = e->nv, *uv = y + e->w * e->h;
    for (int row = 0; row < e->h; row++) {
        const int sy = s->h ? row * s->h / e->h : 0;
        for (int col = 0; col < e->w; col++) {
            const int sx = s->w ? col * s->w / e->w : 0;
            const u32 p  = s->px[(size_t)sy * (size_t)s->stride + (size_t)sx];
            const int r = (int)(p >> 16 & 255), g = (int)(p >> 8 & 255), b = (int)(p & 255);
            y[row * e->w + col] = (u8)CLAMP(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16, 0, 255);
            if (!(row & 1) && !(col & 1)) {
                const int i = (row / 2) * e->w + (col & ~1);
                uv[i]       = (u8)CLAMP(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128, 0, 255);
                uv[i + 1]   = (u8)CLAMP(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128, 0, 255);
            }
        }
    }
}

/**
 * Append a NAL behind a length of 4 bytes.
 * @param out (Buf*)
 * @param nal (Str)
 * @return (void)
 */
static void wr_len(Buf* out, Str nal) {
    const u8 n[4] = {(u8)(nal.n >> 24), (u8)(nal.n >> 16), (u8)(nal.n >> 8), (u8)nal.n};
    buf_put(out, n, 4);
    buf_puts(out, nal);
}

/**
 * Turn a coded packet into length-prefixed NAL units.
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void as_avc(Str in, Buf* out) {
    size_t at = 0;
    Str nal;
    if (!media_is_annexb(in)) {
        buf_puts(out, in);
        return;
    }
    while (media_next_nal(in, &at, 4, &nal)) {
        const int type = nal.n ? nal.p[0] & 31 : 0;
        if (!nal.n || type == 7 || type == 8 || type == 9)
            continue;
        wr_len(out, nal);
    }
}

/**
 * Take what the encoder has ready.
 * @param e (PictureEnc*)
 * @param at (f64)
 * @return (void)
 */
static void drain_picture(PictureEnc* e, f64 at) {
    for (;;) {
        AMediaCodecBufferInfo info;
        const ssize_t ix = g_enc.out_ix(e->codec, &info, 0);
        size_t cap       = 0;
        uint8_t* buf;
        Buf annex = {0}, avc = {0};
        if (ix < 0)
            return;
        buf = g_enc.out_buf(e->codec, (size_t)ix, &cap);
        if (buf && info.size > 0)
            buf_put(&annex, buf + info.offset, (size_t)info.size);
        if (info.flags & CFG_FLAG) {
            int w = 0, h = 0;
            MediaFormat* f = media_format_new(MEDIA_VIDEO, CODEC_H264);
            if (h264_config(buf_str(&annex), &f->config, &w, &h)) {
                f->w = e->w;
                f->h = e->h;
                media_format_unref(e->fmt);
                e->fmt = f;
            } else
                media_format_unref(f);
        } else if (annex.n) {
            const bool key = (info.flags & KEY_FLAG) != 0;
            MediaPacket p;
            if (key && !e->fmt) {
                int w = 0, h = 0;
                MediaFormat* f = media_format_new(MEDIA_VIDEO, CODEC_H264);
                if (h264_config(buf_str(&annex), &f->config, &w, &h)) {
                    f->w   = e->w;
                    f->h   = e->h;
                    e->fmt = f;
                } else
                    media_format_unref(f);
            }
            as_avc(buf_str(&annex), &avc);
            p = (MediaPacket){
                .fmt = e->fmt, .pts = at, .dts = at, .key = key, .data = avc.p, .n = avc.n};
            if (e->fmt && avc.n)
                e->out(e->ud, &p);
        }
        g_enc.release(e->codec, (size_t)ix, false);
        buf_free(&annex);
        buf_free(&avc);
    }
}

/**
 * MediaPlatform.picture_encoder.
 * @param want (const MediaEncode*)
 * @param out (void (*)(void* ud, const MediaPacket* p))
 * @param ud (void*)
 * @return (void*) NULL when it cannot
 */
void* android_picture_encoder(const MediaEncode* want, void (*out)(void* ud, const MediaPacket* p),
                              void* ud) {
    PictureEnc* e;
    AMediaFormat* fmt;
    if (!android_encode_ready(CODEC_H264) || want->codec != CODEC_H264 || want->w < 16 ||
        want->h < 16)
        return NULL;
    e        = xcalloc(1, sizeof *e);
    e->out   = out;
    e->ud    = ud;
    e->w     = want->w & ~1;
    e->h     = want->h & ~1;
    e->bits  = want->bits > 0 ? want->bits : 800000;
    e->last  = -1;
    e->nv    = xcalloc((size_t)e->w * (size_t)e->h * 3 / 2, 1);
    e->codec = g_enc.by_type("video/avc");
    fmt      = e->codec ? g_enc.fmt_new() : NULL;
    if (!fmt) {
        android_picture_encoder_close(e);
        return NULL;
    }
    g_enc.fmt_set_str(fmt, "mime", "video/avc");
    g_enc.fmt_set_i32(fmt, "width", e->w);
    g_enc.fmt_set_i32(fmt, "height", e->h);
    g_enc.fmt_set_i32(fmt, "color-format", COLOR_NV12);
    g_enc.fmt_set_i32(fmt, "bitrate", e->bits);
    g_enc.fmt_set_i32(fmt, "frame-rate", 30);
    g_enc.fmt_set_i32(fmt, "i-frame-interval", want->live ? 2 : 1);
    if (g_enc.configure(e->codec, fmt, NULL, NULL, ENC_FLAG) || g_enc.start(e->codec)) {
        g_enc.fmt_drop(fmt);
        android_picture_encoder_close(e);
        return NULL;
    }
    g_enc.fmt_drop(fmt);
    return e;
}

/**
 * MediaPlatform.picture_encode.
 * @param enc (void*)
 * @param f (MediaFrame*)
 * @param at (f64) seconds
 * @param key (bool)
 * @return (bool)
 */
bool android_picture_encode(void* enc, MediaFrame* f, f64 at, bool key) {
    PictureEnc* e = enc;
    ssize_t ix;
    size_t cap = 0;
    uint8_t* buf;
    const size_t n = (size_t)e->w * (size_t)e->h * 3 / 2;
    if (!e || !e->codec || !f || !f->s)
        return false;
    if (at <= e->last)
        at = e->last + .001;
    to_nv12(e, f->s);
    ix = g_enc.in_ix(e->codec, 8000);
    if (ix < 0)
        return false;
    buf = g_enc.in_buf(e->codec, (size_t)ix, &cap);
    if (!buf || cap < n)
        return false;
    memcpy(buf, e->nv, n);
    if (g_enc.queue(e->codec, (size_t)ix, 0, n, (uint64_t)(at * 1e6), key ? KEY_FLAG : 0))
        return false;
    drain_picture(e, at);
    e->last = at;
    UNUSED(key);
    return true;
}

/**
 * MediaPlatform.picture_encoder_bits: a running encoder keeps its rate.
 * @param enc (void*)
 * @param bits (int)
 * @return (void)
 */
void android_picture_encoder_bits(void* enc, int bits) {
    UNUSED(enc);
    UNUSED(bits);
}

/**
 * MediaPlatform.picture_encoder_close.
 * @param enc (void*)
 * @return (void)
 */
void android_picture_encoder_close(void* enc) {
    PictureEnc* e = enc;
    if (!e)
        return;
    if (e->codec) {
        g_enc.stop(e->codec);
        g_enc.drop(e->codec);
    }
    media_format_unref(e->fmt);
    free(e->nv);
    free(e);
}

/**
 * Write OpusHead.
 * @param f (MediaFormat*)
 * @return (void)
 */
static void opus_head(MediaFormat* f) {
    const u8 ch = (u8)f->channels;
    buf_puts(&f->config, S("OpusHead"));
    const u8 rest[] = {1, ch, 0x38, 1, 0x80, 0xbb, 0, 0, 0, 0, 0};
    buf_put(&f->config, rest, sizeof rest);
}

/**
 * MediaPlatform.sound_encoder.
 * @param want (const MediaEncode*)
 * @return (void*) NULL when it cannot
 */
void* android_sound_encoder(const MediaEncode* want) {
    SoundEnc* a;
    AMediaFormat* fmt;
    const char* mime;
    encode_android_load();
    if (!g_enc.ready || want->channels < 1 || want->channels > 2)
        return NULL;
    mime = want->codec == CODEC_OPUS  ? "audio/opus"
           : want->codec == CODEC_AAC ? "audio/mp4a-latm"
                                      : NULL;
    if (!mime)
        return NULL;
    a                = xcalloc(1, sizeof *a);
    a->fmt           = media_format_new(MEDIA_AUDIO, want->codec);
    a->fmt->rate     = want->rate;
    a->fmt->channels = want->channels;
    a->fmt->frames   = want->codec == CODEC_OPUS ? 960 : 1024;
    a->codec         = g_enc.by_type(mime);
    fmt              = a->codec ? g_enc.fmt_new() : NULL;
    if (!fmt) {
        android_sound_encoder_close(a);
        return NULL;
    }
    g_enc.fmt_set_str(fmt, "mime", mime);
    g_enc.fmt_set_i32(fmt, "sample-rate", want->rate);
    g_enc.fmt_set_i32(fmt, "channel-count", want->channels);
    g_enc.fmt_set_i32(fmt, "bitrate", want->bits > 0 ? want->bits : 64000);
    if (g_enc.configure(a->codec, fmt, NULL, NULL, ENC_FLAG) || g_enc.start(a->codec)) {
        g_enc.fmt_drop(fmt);
        android_sound_encoder_close(a);
        return NULL;
    }
    g_enc.fmt_drop(fmt);
    if (want->codec == CODEC_OPUS)
        opus_head(a->fmt);
    a->pcm = xcalloc((size_t)a->fmt->frames * (size_t)want->channels, sizeof(i16));
    return a;
}

/**
 * MediaPlatform.sound_encoder_format.
 * @param enc (void*)
 * @return (MediaFormat*) borrowed
 */
MediaFormat* android_sound_encoder_format(void* enc) { return ((SoundEnc*)enc)->fmt; }

/**
 * MediaPlatform.sound_encode.
 * @param enc (void*)
 * @param pcm (const f32*) one packet
 * @param out (u8*)
 * @param cap (int)
 * @return (int)
 */
int android_sound_encode(void* enc, const f32* pcm, u8* out, int cap) {
    SoundEnc* a  = enc;
    const int n  = a->fmt->frames * a->fmt->channels;
    ssize_t ix   = g_enc.in_ix(a->codec, 8000);
    size_t room  = 0;
    uint8_t* buf = ix >= 0 ? g_enc.in_buf(a->codec, (size_t)ix, &room) : NULL;
    if (!buf || room < (size_t)n * sizeof(i16))
        return -1;
    for (int i = 0; i < n; i++)
        a->pcm[i] = (i16)CLAMP(pcm[i] * 32767.f, -32768.f, 32767.f);
    memcpy(buf, a->pcm, (size_t)n * sizeof(i16));
    if (g_enc.queue(a->codec, (size_t)ix, 0, (size_t)n * sizeof(i16), 0, 0))
        return -1;
    for (;;) {
        AMediaCodecBufferInfo info;
        const ssize_t ox = g_enc.out_ix(a->codec, &info, 8000);
        uint8_t* got;
        size_t capb = 0;
        if (ox < 0)
            return 0;
        got = g_enc.out_buf(a->codec, (size_t)ox, &capb);
        if (info.flags & CFG_FLAG) {
            if (got && info.size > 0 && !a->fmt->config.n)
                buf_put(&a->fmt->config, got + info.offset, (size_t)info.size);
            g_enc.release(a->codec, (size_t)ox, false);
            continue;
        }
        if (got && info.size > 0 && info.size <= cap)
            memcpy(out, got + info.offset, (size_t)info.size);
        g_enc.release(a->codec, (size_t)ox, false);
        return info.size > 0 && info.size <= cap ? info.size : -1;
    }
}

/**
 * MediaPlatform.sound_encoder_close.
 * @param enc (void*)
 * @return (void)
 */
void android_sound_encoder_close(void* enc) {
    SoundEnc* a = enc;
    if (!a)
        return;
    if (a->codec) {
        g_enc.stop(a->codec);
        g_enc.drop(a->codec);
    }
    media_format_unref(a->fmt);
    free(a->pcm);
    free(a);
}
