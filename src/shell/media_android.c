#include "encode_android.h"
#include "image.h"
#include "media.h"
#include "media_nal.h"
#include "sandbox.h"
#include "shell.h"
#include <aaudio/AAudio.h>
#include <dlfcn.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <pthread.h>
#include <unistd.h>

typedef struct Bits {
    const u8* p;
    size_t n, at;
} Bits;

static struct {
    void* lib;
    aaudio_result_t (*create)(AAudioStreamBuilder**);
    void (*set_rate)(AAudioStreamBuilder*, int32_t);
    void (*set_channels)(AAudioStreamBuilder*, int32_t);
    void (*set_format)(AAudioStreamBuilder*, aaudio_format_t);
    void (*set_callback)(AAudioStreamBuilder*, AAudioStream_dataCallback, void*);
    aaudio_result_t (*open)(AAudioStreamBuilder*, AAudioStream**);
    aaudio_result_t (*drop_builder)(AAudioStreamBuilder*);
    aaudio_result_t (*start)(AAudioStream*);
    aaudio_result_t (*close)(AAudioStream*);
    int32_t (*burst)(AAudioStream*);
    int32_t (*xruns)(AAudioStream*);
} g_aa;

static struct {
    void* lib;
    AMediaCodec* (*by_type)(const char*);
    AMediaCodec* (*by_name)(const char*);
    media_status_t (*configure)(AMediaCodec*, const AMediaFormat*, ANativeWindow*, AMediaCrypto*,
                                uint32_t);
    media_status_t (*start)(AMediaCodec*);
    media_status_t (*stop)(AMediaCodec*);
    media_status_t (*flush)(AMediaCodec*);
    media_status_t (*drop)(AMediaCodec*);
    uint8_t* (*in_buf)(AMediaCodec*, size_t, size_t*);
    uint8_t* (*out_buf)(AMediaCodec*, size_t, size_t*);
    ssize_t (*in_ix)(AMediaCodec*, int64_t);
    media_status_t (*queue)(AMediaCodec*, size_t, off_t, size_t, uint64_t, uint32_t);
    ssize_t (*out_ix)(AMediaCodec*, AMediaCodecBufferInfo*, int64_t);
    AMediaFormat* (*out_fmt)(AMediaCodec*);
    media_status_t (*release)(AMediaCodec*, size_t, bool);
    AMediaFormat* (*fmt_new)(void);
    media_status_t (*fmt_drop)(AMediaFormat*);
    bool (*fmt_i32)(AMediaFormat*, const char*, int32_t*);
    void (*fmt_set_i32)(AMediaFormat*, const char*, int32_t);
    void (*fmt_set_str)(AMediaFormat*, const char*, const char*);
    void (*fmt_set_buf)(AMediaFormat*, const char*, const void*, size_t);
    bool ready;
} g_mc;

static struct {
    media_status_t (*make)(int32_t, int32_t, int32_t, int32_t, AImageReader**);
    void (*drop)(AImageReader*);
    media_status_t (*window)(AImageReader*, ANativeWindow**);
    media_status_t (*next)(AImageReader*, AImage**);
    void (*image_drop)(AImage*);
    media_status_t (*width)(const AImage*, int32_t*);
    media_status_t (*height)(const AImage*, int32_t*);
    media_status_t (*pix_stride)(const AImage*, int, int32_t*);
    media_status_t (*row_stride)(const AImage*, int, int32_t*);
    media_status_t (*plane)(const AImage*, int, uint8_t**, int*);
    bool ready;
} g_im;

typedef const void* SlId;
typedef u32 SlResult;

typedef struct SlObject_ {
    SlResult (*Realize)(void*, u32);
    SlResult (*Resume)(void*, u32);
    SlResult (*GetState)(void*, u32*);
    SlResult (*GetInterface)(void*, SlId, void*);
    SlResult (*RegisterCallback)(void*, void*, void*);
    void (*AbortAsyncOperation)(void*);
    void (*Destroy)(void*);
}* SlObject;

typedef struct SlEngine_ {
    void* led;
    void* vibra;
    SlResult (*CreateAudioPlayer)(void*, SlObject*, void*, void*, u32, const SlId*, const u32*);
    void* recorder;
    void* midi;
    void* listener;
    void* group;
    SlResult (*CreateOutputMix)(void*, SlObject*, u32, const SlId*, const u32*);
}* SlEngine;

typedef struct SlPlay_ {
    SlResult (*SetPlayState)(void*, u32);
}* SlPlay;

typedef struct SlQueue_ {
    SlResult (*Enqueue)(void*, const void*, u32);
    SlResult (*Clear)(void*);
    SlResult (*GetState)(void*, void*);
    SlResult (*RegisterCallback)(void*, void (*)(void*, void*), void*);
}* SlQueue;

typedef struct SlPcm {
    u32 format, channels, rate, bits, container, mask, endian;
} SlPcm;

typedef struct SlLocator {
    u32 type, id;
} SlLocator;

typedef struct SlQueueLoc {
    u32 type, n;
} SlQueueLoc;

typedef struct SlSource {
    void* locator;
    void* format;
} SlSource;

typedef struct SlSink {
    void* locator;
    void* format;
} SlSinkOut;

static struct {
    void* lib;
    SlResult (*create)(SlObject*, u32, const void*, u32, const SlId*, const u32*);
    SlId *engine_id, *play_id, *queue_id;
} g_sl;

typedef struct SoftVideo {
    MediaFormat* fmt;
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    SbVideo* soft;
    AMediaCodec* codec;
    AImageReader* reader;
    bool surface;
    int w, h, stride, slice, color, nal_len;
    u8 sps[512], pps[256], vps[256];
    size_t sps_n, pps_n, vps_n;
    bool started;
} SoftVideo;

typedef struct Sound {
    MediaFormat* fmt;
    AMediaCodec* codec;
    int channels;
} Sound;

typedef struct Sink {
    AAudioStream* stream;
    int channels, frames;
    void (*pull)(void* ud, f32* out, int n);
    void* ud;
    SlObject engine, mix, player;
    SlEngine eng;
    SlPlay play;
    SlQueue queue;
    f32* fbuf;
    i16* sbuf;
} Sink;

/**
 * Turn a packet into Annex B, with parameter sets on a key frame.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param out (Buf*)
 * @return (void)
 */
static void as_annexb(SoftVideo* v, const MediaPacket* p, Buf* out) {
    Str data = str_n(p->data, p->n), nal;
    if (p->key && v->vps_n)
        media_put_annexb(out, str_n((char*)v->vps, v->vps_n));
    if (p->key && v->sps_n)
        media_put_annexb(out, str_n((char*)v->sps, v->sps_n));
    if (p->key && v->pps_n)
        media_put_annexb(out, str_n((char*)v->pps, v->pps_n));
    if (v->fmt->codec == CODEC_VP8 || v->fmt->codec == CODEC_VP9 || v->fmt->codec == CODEC_AV1) {
        buf_puts(out, data);
        return;
    }
    if (media_is_annexb(data)) {
        buf_puts(out, data);
        return;
    }
    for (size_t at = 0; media_next_nal(data, &at, v->nal_len, &nal);)
        media_put_annexb(out, nal);
}

/**
 * Read H.264 parameter sets out of avcC.
 * @param v (SoftVideo*)
 * @param conf (Str)
 * @return (void)
 */
static void take_avcc(SoftVideo* v, Str conf) {
    if (conf.n < 7 || (u8)conf.p[0] != 1)
        return;
    v->nal_len = ((u8)conf.p[4] & 3) + 1;
    size_t at  = 6;
    int ns     = (u8)conf.p[5] & 31;
    for (int i = 0; i < ns && at + 2 <= conf.n; i++) {
        size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
        at += 2;
        if (n > conf.n - at)
            return;
        if (!v->sps_n && n <= sizeof v->sps) {
            memcpy(v->sps, conf.p + at, n);
            v->sps_n = n;
        }
        at += n;
    }
    if (at >= conf.n)
        return;
    int np = (u8)conf.p[at++];
    for (int i = 0; i < np && at + 2 <= conf.n; i++) {
        size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
        at += 2;
        if (n > conf.n - at)
            return;
        if (!v->pps_n && n <= sizeof v->pps) {
            memcpy(v->pps, conf.p + at, n);
            v->pps_n = n;
        }
        at += n;
    }
}

/**
 * Read HEVC parameter sets out of hvcC.
 * @param v (SoftVideo*)
 * @param conf (Str)
 * @return (void)
 */
static void take_hvcc(SoftVideo* v, Str conf) {
    if (conf.n < 23)
        return;
    v->nal_len   = ((u8)conf.p[21] & 3) + 1;
    const int na = (u8)conf.p[22];
    size_t at    = 23;
    for (int i = 0; i < na && at + 3 <= conf.n; i++) {
        const int type = (u8)conf.p[at] & 63;
        int nn         = (u8)conf.p[at + 1] << 8 | (u8)conf.p[at + 2];
        at += 3;
        for (int k = 0; k < nn && at + 2 <= conf.n; k++) {
            size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
            at += 2;
            if (n > conf.n - at)
                return;
            if (type == 32 && !v->vps_n && n <= sizeof v->vps) {
                memcpy(v->vps, conf.p + at, n);
                v->vps_n = n;
            } else if (type == 33 && !v->sps_n && n <= sizeof v->sps) {
                memcpy(v->sps, conf.p + at, n);
                v->sps_n = n;
            } else if (type == 34 && !v->pps_n && n <= sizeof v->pps) {
                memcpy(v->pps, conf.p + at, n);
                v->pps_n = n;
            }
            at += n;
        }
    }
}

/**
 * Return the MIME type of a codec, or NULL.
 * @param c (MediaCodec)
 * @return (const char*)
 */
static const char* mime_of(MediaCodec c) {
    switch (c) {
    case CODEC_H264:
        return "video/avc";
    case CODEC_HEVC:
        return "video/hevc";
    case CODEC_VP8:
        return "video/x-vnd.on2.vp8";
    case CODEC_VP9:
        return "video/x-vnd.on2.vp9";
    case CODEC_AV1:
        return "video/av01";
    case CODEC_AAC:
        return "audio/mp4a-latm";
    case CODEC_MP3:
        return "audio/mpeg";
    case CODEC_OPUS:
        return "audio/opus";
    case CODEC_VORBIS:
        return "audio/vorbis";
    case CODEC_FLAC:
        return "audio/flac";
    default:
        return NULL;
    }
}

/**
 * Make a decoder of a codec, by type or by a software name.
 * @param c (MediaCodec)
 * @param soft (bool)
 * @return (AMediaCodec*)
 */
static AMediaCodec* make_codec(MediaCodec c, bool soft) {
    const char* mime = mime_of(c);
    if (!g_mc.ready || !mime)
        return NULL;
    if (!soft)
        return g_mc.by_type(mime);
    if (c != CODEC_VP9 || !g_mc.by_name)
        return NULL;
    AMediaCodec* d = g_mc.by_name("c2.android.vp9.decoder");
    return d ? d : g_mc.by_name("OMX.google.vp9.decoder");
}

/**
 * Tell whether MediaCodec can make a decoder for a codec.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool codec_has(MediaCodec c) {
    AMediaCodec* d = make_codec(c, false);
    if (!d && c == CODEC_VP9)
        d = make_codec(c, true);
    if (!d)
        return false;
    g_mc.drop(d);
    return true;
}

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool can(MediaCodec c) {
    if (c == CODEC_VP8 || c == CODEC_AV1)
        return true;
    return codec_has(c);
}

/**
 * Write a VP9 vpcC box for a stream that came without one.
 * @param out (Buf*)
 * @return (void)
 */
static void vp9_csd(Buf* out) {
    const u8 box[12] = {1, 0, 0, 0, 0, 41, (u8)(8 << 4 | 1 << 1), 1, 1, 1, 0, 0};
    buf_put(out, box, sizeof box);
}

/**
 * Convert a YUV 4:2:0 picture with separate planes to BGRA.
 * @param y (const u8*)
 * @param u (const u8*)
 * @param v (const u8*)
 * @param w (int)
 * @param h (int)
 * @param ys (int)
 * @param us (int)
 * @param vs (int)
 * @param up (int)
 * @param vp (int)
 * @return (Surface*)
 */
static Surface* yuv_planes(const u8* y, const u8* u, const u8* v, int w, int h, int ys, int us,
                           int vs, int up, int vp) {
    Surface* s = surface_new(w, h);
    if (!s || !y || !u || !v)
        return s;
    if (ys < w)
        ys = w;
    if (up < 1)
        up = 1;
    if (vp < 1)
        vp = 1;
    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++) {
            const int Y = y[row * ys + col] - 16;
            const int U = u[(row / 2) * us + (col / 2) * up] - 128;
            const int V = v[(row / 2) * vs + (col / 2) * vp] - 128;
            const int C = 298 * Y;
            int r = (C + 409 * V + 128) >> 8, g = (C - 100 * U - 208 * V + 128) >> 8,
                b                        = (C + 516 * U + 128) >> 8;
            s->px[row * s->stride + col] = 0xff000000u | (u32)CLAMP(r, 0, 255) << 16 |
                                           (u32)CLAMP(g, 0, 255) << 8 | (u32)CLAMP(b, 0, 255);
        }
    return s;
}

/**
 * Turn one AImage of YUV 4:2:0 into a BGRA surface.
 * @param im (AImage*)
 * @return (Surface*)
 */
static Surface* yuv_image(AImage* im) {
    uint8_t *y = NULL, *u = NULL, *v = NULL;
    int yn = 0, un = 0, vn = 0;
    int32_t w = 0, h = 0, ys = 0, us = 0, vs = 0, up = 1, vp = 1;
    if (!g_im.ready || g_im.width(im, &w) || g_im.height(im, &h) || w < 1 || h < 1)
        return NULL;
    if (g_im.plane(im, 0, &y, &yn) || g_im.plane(im, 1, &u, &un) || g_im.plane(im, 2, &v, &vn))
        return NULL;
    if (g_im.row_stride(im, 0, &ys) || g_im.row_stride(im, 1, &us) || g_im.row_stride(im, 2, &vs))
        return NULL;
    g_im.pix_stride(im, 1, &up);
    g_im.pix_stride(im, 2, &vp);
    return yuv_planes(y, u, v, w, h, ys, us, vs, up, vp);
}

/**
 * Convert a decoded YUV picture to BGRA.
 * @param src (const u8*)
 * @param w (int)
 * @param h (int)
 * @param stride (int)
 * @param slice (int)
 * @param color (int)
 * @return (Surface*)
 */
static Surface* yuv_surface(const u8* src, int w, int h, int stride, int slice, int color) {
    if (stride < w)
        stride = w;
    if (slice < h)
        slice = h;
    if (!src)
        return surface_new(w, h);
    const u8* y  = src;
    const u8* uv = src + stride * slice;
    if (color == 21 || color == 0x7f420888 || color == 39)
        return yuv_planes(y, uv, uv + 1, w, h, stride, stride, stride, 2, 2);
    return yuv_planes(y, uv, uv + (stride / 2) * (slice / 2), w, h, stride, stride / 2, stride / 2,
                      1, 1);
}

/**
 * Read the output format of a video decoder.
 * @param v (SoftVideo*)
 * @return (void)
 */
static void read_video_format(SoftVideo* v) {
    AMediaFormat* f = g_mc.out_fmt(v->codec);
    int32_t x       = 0;
    if (g_mc.fmt_i32(f, "width", &x) && x > 0)
        v->w = x;
    if (g_mc.fmt_i32(f, "height", &x) && x > 0)
        v->h = x;
    v->stride = g_mc.fmt_i32(f, "stride", &x) && x > 0 ? x : v->w;
    v->slice  = g_mc.fmt_i32(f, "slice-height", &x) && x > 0 ? x : v->h;
    v->color  = g_mc.fmt_i32(f, "color-format", &x) ? x : 21;
    g_mc.fmt_drop(f);
}

/**
 * Take one decoded picture from MediaCodec, if one is ready.
 * @param v (SoftVideo*)
 * @param show (bool)
 * @param pts (f64)
 * @param dur (f64)
 * @return (bool) true when a picture was taken or none was ready
 */
static bool take_picture(SoftVideo* v, bool show, f64 pts, f64 dur) {
    AMediaCodecBufferInfo info;
    const ssize_t ix = g_mc.out_ix(v->codec, &info, 20000);
    if (ix == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
        return true;
    if (ix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        read_video_format(v);
        return take_picture(v, show, pts, dur);
    }
    if (ix < 0)
        return false;
    const int fw = v->fmt->w > 0 ? v->fmt->w : v->w;
    const int fh = v->fmt->h > 0 ? v->fmt->h : v->h;
    if (v->surface) {
        g_mc.release(v->codec, (size_t)ix, true);
        AImage* im = NULL;
        for (int i = 0; i < 40; i++) {
            if (!g_im.next(v->reader, &im))
                break;
            im = NULL;
            usleep(1000);
        }
        if (im) {
            if (show) {
                Surface* s    = yuv_image(im);
                MediaFrame* f = media_frame_make(s, fw, fh, pts, dur);
                v->out(v->ud, f);
            }
            g_im.image_drop(im);
        }
        return true;
    }
    size_t n     = 0;
    uint8_t* buf = g_mc.out_buf(v->codec, (size_t)ix, &n);
    if (show && buf && info.size > 0) {
        Surface* s    = yuv_surface(buf + info.offset, v->w, v->h, v->stride, v->slice, v->color);
        MediaFrame* f = media_frame_make(s, fw, fh, pts, dur);
        v->out(v->ud, f);
    }
    g_mc.release(v->codec, (size_t)ix, false);
    return true;
}

/**
 * Stop and free the MediaCodec of a video, and its image reader.
 * @param v (SoftVideo*)
 * @return (void)
 */
static void drop_codec(SoftVideo* v) {
    if (v->codec) {
        if (v->started)
            g_mc.stop(v->codec);
        g_mc.drop(v->codec);
        v->codec = NULL;
    }
    if (v->reader && g_im.drop) {
        g_im.drop(v->reader);
        v->reader = NULL;
    }
    v->started = false;
    v->surface = false;
}

/**
 * Fill a format and start one decoder, to a buffer or to an image reader.
 * @param v (SoftVideo*)
 * @param window (ANativeWindow*)
 * @return (bool)
 */
static bool configure_video(SoftVideo* v, ANativeWindow* window) {
    const char* mime = mime_of(v->fmt->codec);
    AMediaFormat* f  = g_mc.fmt_new();
    g_mc.fmt_set_str(f, "mime", mime);
    g_mc.fmt_set_i32(f, "width", v->fmt->w);
    g_mc.fmt_set_i32(f, "height", v->fmt->h);
    if (!window)
        g_mc.fmt_set_i32(f, "color-format", 0x7f420888);
    Buf csd0 = {0}, csd1 = {0};
    if (v->sps_n) {
        media_put_annexb(&csd0, str_n((char*)v->sps, v->sps_n));
        g_mc.fmt_set_buf(f, "csd-0", csd0.p, csd0.n);
    } else if (v->fmt->codec == CODEC_VP9) {
        if (v->fmt->config.n)
            g_mc.fmt_set_buf(f, "csd-0", v->fmt->config.p, v->fmt->config.n);
        else {
            vp9_csd(&csd0);
            g_mc.fmt_set_buf(f, "csd-0", csd0.p, csd0.n);
        }
    } else if (v->fmt->config.n)
        g_mc.fmt_set_buf(f, "csd-0", v->fmt->config.p, v->fmt->config.n);
    if (v->pps_n) {
        media_put_annexb(&csd1, str_n((char*)v->pps, v->pps_n));
        g_mc.fmt_set_buf(f, "csd-1", csd1.p, csd1.n);
    }
    const bool ok = !g_mc.configure(v->codec, f, window, NULL, 0) && !g_mc.start(v->codec);
    g_mc.fmt_drop(f);
    buf_free(&csd0);
    buf_free(&csd1);
    return ok;
}

/**
 * Start one decoder, to a buffer or to an image reader.
 * @param v (SoftVideo*)
 * @param soft (bool)
 * @param surface (bool)
 * @return (bool)
 */
static bool start_with(SoftVideo* v, bool soft, bool surface) {
    ANativeWindow* window = NULL;
    drop_codec(v);
    v->codec = make_codec(v->fmt->codec, soft);
    if (!v->codec)
        return false;
    if (surface) {
        if (!g_im.ready || g_im.make(v->fmt->w, v->fmt->h, 0x23, 4, &v->reader) ||
            g_im.window(v->reader, &window) || !window) {
            drop_codec(v);
            return false;
        }
    }
    if (!configure_video(v, window)) {
        drop_codec(v);
        return false;
    }
    v->started = true;
    v->surface = surface;
    v->w       = v->fmt->w;
    v->h       = v->fmt->h;
    v->stride  = v->w;
    v->slice   = v->h;
    v->color   = 21;
    return true;
}

/**
 * Start a MediaCodec video decoder.
 * @param v (SoftVideo*)
 * @return (bool)
 */
static bool start_video(SoftVideo* v) {
    if (start_with(v, false, false) || start_with(v, false, true))
        return true;
    return v->fmt->codec == CODEC_VP9 && (start_with(v, true, false) || start_with(v, true, true));
}

/**
 * MediaPlatform.video_open.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* video_open(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    if (!can(f->codec) || f->w < 1 || f->h < 1)
        return NULL;
    SoftVideo* v = xcalloc(1, sizeof *v);
    v->fmt       = media_format_ref((MediaFormat*)f);
    v->out       = out;
    v->ud        = ud;
    v->nal_len   = 4;
    if (f->codec == CODEC_H264)
        take_avcc(v, buf_str(&f->config));
    else if (f->codec == CODEC_HEVC)
        take_hvcc(v, buf_str(&f->config));
    if ((f->codec == CODEC_VP8 || f->codec == CODEC_AV1) && !codec_has(f->codec))
        v->soft = decoder_video_open(f->codec == CODEC_VP8 ? IMAGE_VP8 : IMAGE_AV1);
    else if (!start_video(v)) {
        if (f->codec == CODEC_VP8 || f->codec == CODEC_AV1)
            v->soft = decoder_video_open(f->codec == CODEC_VP8 ? IMAGE_VP8 : IMAGE_AV1);
        else {
            media_format_unref(v->fmt);
            drop_codec(v);
            free(v);
            return NULL;
        }
    }
    if (!v->soft && !v->started) {
        media_format_unref(v->fmt);
        drop_codec(v);
        free(v);
        return NULL;
    }
    return v;
}

/**
 * MediaPlatform.video_decode.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool video_decode(void* dec, const MediaPacket* p, bool show) {
    SoftVideo* v = dec;
    if (v->soft)
        return media_soft_decode(v->soft, v->fmt, v->out, v->ud, p, show);
    Buf annex = {0};
    as_annexb(v, p, &annex);
    const ssize_t ix = g_mc.in_ix(v->codec, 8000);
    if (ix < 0 || !annex.n) {
        buf_free(&annex);
        return false;
    }
    size_t cap   = 0;
    uint8_t* buf = g_mc.in_buf(v->codec, (size_t)ix, &cap);
    if (!buf || cap < annex.n) {
        buf_free(&annex);
        return false;
    }
    memcpy(buf, annex.p, annex.n);
    const uint64_t ts = (uint64_t)(p->pts * 1e6);
    bool ok           = !g_mc.queue(v->codec, (size_t)ix, 0, annex.n, ts, p->key ? 1 : 0);
    for (int i = 0; ok && i < 8; i++)
        ok = take_picture(v, show, p->pts, p->dur);
    buf_free(&annex);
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
    UNUSED(dec);
    UNUSED(w);
    UNUSED(h);
}

/**
 * MediaPlatform.video_wait.
 * @param dec (void*)
 * @return (void)
 */
static void video_wait(void* dec) { UNUSED(dec); }

/**
 * MediaPlatform.video_close.
 * @param dec (void*)
 * @return (void)
 */
static void video_close(void* dec) {
    SoftVideo* v = dec;
    drop_codec(v);
    decoder_video_close(v->soft);
    media_format_unref(v->fmt);
    free(v);
}

/**
 * Start a MediaCodec sound decoder.
 * @param a (Sound*)
 * @return (bool)
 */
static bool start_sound(Sound* a) {
    const char* mime = mime_of(a->fmt->codec);
    a->codec         = mime ? g_mc.by_type(mime) : NULL;
    if (!a->codec)
        return false;
    AMediaFormat* f = g_mc.fmt_new();
    g_mc.fmt_set_str(f, "mime", mime);
    g_mc.fmt_set_i32(f, "sample-rate", a->fmt->rate);
    g_mc.fmt_set_i32(f, "channel-count", a->fmt->channels);
    if (a->fmt->config.n)
        g_mc.fmt_set_buf(f, "csd-0", a->fmt->config.p, a->fmt->config.n);
    const bool ok = !g_mc.configure(a->codec, f, NULL, NULL, 0) && !g_mc.start(a->codec);
    g_mc.fmt_drop(f);
    a->channels = a->fmt->channels;
    return ok;
}

/**
 * MediaPlatform.audio_open.
 * @param f (const MediaFormat*)
 * @return (void*)
 */
static void* audio_open(const MediaFormat* f) {
    if (!can(f->codec) || f->codec < CODEC_AAC)
        return NULL;
    Sound* a = xcalloc(1, sizeof *a);
    a->fmt   = media_format_ref((MediaFormat*)f);
    if (!start_sound(a)) {
        if (a->codec)
            g_mc.drop(a->codec);
        media_format_unref(a->fmt);
        free(a);
        return NULL;
    }
    return a;
}

/**
 * MediaPlatform.audio_decode.
 * @param dec (void*)
 * @param packet (Str)
 * @param out (f32*)
 * @param cap (int)
 * @return (int)
 */
static int audio_decode(void* dec, Str packet, f32* out, int cap) {
    Sound* a         = dec;
    const ssize_t ix = g_mc.in_ix(a->codec, 20000);
    if (ix < 0 || !packet.n)
        return -1;
    size_t n     = 0;
    uint8_t* buf = g_mc.in_buf(a->codec, (size_t)ix, &n);
    if (!buf || n < packet.n)
        return -1;
    memcpy(buf, packet.p, packet.n);
    if (g_mc.queue(a->codec, (size_t)ix, 0, packet.n, 0, 0))
        return -1;
    AMediaCodecBufferInfo info;
    ssize_t ox = g_mc.out_ix(a->codec, &info, 20000);
    if (ox == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        AMediaFormat* f = g_mc.out_fmt(a->codec);
        int32_t ch      = 0;
        if (g_mc.fmt_i32(f, "channel-count", &ch) && ch > 0)
            a->channels = ch;
        g_mc.fmt_drop(f);
        ox = g_mc.out_ix(a->codec, &info, 20000);
    }
    if (ox < 0)
        return 0;
    size_t got   = 0;
    uint8_t* pcm = g_mc.out_buf(a->codec, (size_t)ox, &got);
    int frames   = 0;
    if (pcm && info.size > 0 && a->channels > 0) {
        frames        = MIN(cap, info.size / (int)(sizeof(i16) * (size_t)a->channels));
        const i16* in = (const i16*)(pcm + info.offset);
        for (int i = 0; i < frames * a->channels; i++)
            out[i] = (f32)in[i] / 32768.f;
    }
    g_mc.release(a->codec, (size_t)ox, false);
    return frames;
}

/**
 * MediaPlatform.audio_close.
 * @param dec (void*)
 * @return (void)
 */
static void audio_close(void* dec) {
    Sound* a = dec;
    if (a->codec) {
        g_mc.stop(a->codec);
        g_mc.drop(a->codec);
    }
    media_format_unref(a->fmt);
    free(a);
}

/**
 * Fill an AAudio buffer from the player.
 * @param stream (AAudioStream*)
 * @param ud (void*)
 * @param audio (void*)
 * @param frames (int32_t)
 * @return (aaudio_data_callback_result_t)
 */
static aaudio_data_callback_result_t on_audio(AAudioStream* stream, void* ud, void* audio,
                                              int32_t frames) {
    UNUSED(stream);
    Sink* s = ud;
    s->pull(s->ud, audio, frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void sink_close(void* sink) {
    Sink* s = sink;
    if (s->stream)
        g_aa.close(s->stream);
    if (s->player)
        s->player->Destroy(s->player);
    if (s->mix)
        s->mix->Destroy(s->mix);
    if (s->engine)
        s->engine->Destroy(s->engine);
    free(s->fbuf);
    free(s->sbuf);
    free(s);
}

/**
 * Fill the next OpenSL buffer from the player.
 * @param q (void*)
 * @param ud (void*)
 * @return (void)
 */
static void on_queue(void* q, void* ud) {
    Sink* s = ud;
    UNUSED(q);
    s->pull(s->ud, s->fbuf, s->frames);
    for (int i = 0; i < s->frames * s->channels; i++)
        s->sbuf[i] = (i16)CLAMP(s->fbuf[i] * 32767.f, -32768.f, 32767.f);
    s->queue->Enqueue(s->queue, s->sbuf, (u32)(s->frames * s->channels * (int)sizeof(i16)));
}

/**
 * Open an OpenSL ES player when AAudio is missing.
 * @param s (Sink*)
 * @param rate (int)
 * @return (bool)
 */
static bool open_sl(Sink* s, int rate) {
    if (!g_sl.lib || !g_sl.engine_id || !g_sl.play_id || !g_sl.queue_id)
        return false;
    if (g_sl.create(&s->engine, 0, NULL, 0, NULL, NULL) || s->engine->Realize(s->engine, 0) ||
        s->engine->GetInterface(s->engine, *g_sl.engine_id, &s->eng))
        return false;
    if (s->eng->CreateOutputMix(s->eng, &s->mix, 0, NULL, NULL) || s->mix->Realize(s->mix, 0))
        return false;
    SlQueueLoc qloc = {2, 2};
    SlLocator oloc  = {4, 3};
    SlPcm pcm       = {2, (u32)s->channels, (u32)rate * 1000, 16, 16, s->channels == 1 ? 4 : 3, 2};
    SlSource src    = {&qloc, &pcm};
    SlSinkOut snk   = {&oloc, NULL};
    const SlId ids[2] = {*g_sl.play_id, *g_sl.queue_id};
    const u32 req[2]  = {1, 1};
    if (s->eng->CreateAudioPlayer(s->eng, &s->player, &src, &snk, 2, ids, req) ||
        s->player->Realize(s->player, 0) ||
        s->player->GetInterface(s->player, *g_sl.play_id, &s->play) ||
        s->player->GetInterface(s->player, *g_sl.queue_id, &s->queue))
        return false;
    s->frames = 256;
    s->fbuf   = xcalloc((size_t)s->frames * (size_t)s->channels, sizeof(f32));
    s->sbuf   = xcalloc((size_t)s->frames * (size_t)s->channels, sizeof(i16));
    s->queue->RegisterCallback(s->queue, on_queue, s);
    on_queue(s->queue, s);
    on_queue(s->queue, s);
    return !s->play->SetPlayState(s->play, 3);
}

/**
 * MediaPlatform.sink_open.
 * @param rate (int)
 * @param channels (int)
 * @param pull (void (*)(void* ud, f32* out, int n))
 * @param ud (void*)
 * @param latency (f64*)
 * @return (void*)
 */
static void* sink_open(int rate, int channels, void (*pull)(void* ud, f32* out, int n), void* ud,
                       f64* latency) {
    if (rate < 1 || channels < 1)
        return NULL;
    Sink* s     = xcalloc(1, sizeof *s);
    s->channels = channels;
    s->pull     = pull;
    s->ud       = ud;
    if (g_aa.lib) {
        AAudioStreamBuilder* b = NULL;
        if (!g_aa.create(&b) && b) {
            g_aa.set_rate(b, rate);
            g_aa.set_channels(b, channels);
            g_aa.set_format(b, AAUDIO_FORMAT_PCM_FLOAT);
            g_aa.set_callback(b, on_audio, s);
            if (!g_aa.open(b, &s->stream) && !g_aa.start(s->stream)) {
                g_aa.drop_builder(b);
                const int burst = g_aa.burst ? g_aa.burst(s->stream) : 192;
                *latency        = 1000.0 * MAX(burst, 1) * 2 / rate + 8;
                return s;
            }
            g_aa.drop_builder(b);
            if (s->stream)
                g_aa.close(s->stream);
            s->stream = NULL;
        }
    }
    if (!open_sl(s, rate)) {
        sink_close(s);
        return NULL;
    }
    *latency = 1000.0 * 256 * 2 / rate + 8;
    return s;
}

/**
 * Load AAudio and MediaCodec.
 * @return (void)
 */
static void load_android(void) {
    static const char* const aa[] = {"AAudio_createStreamBuilder",
                                     "AAudioStreamBuilder_setSampleRate",
                                     "AAudioStreamBuilder_setChannelCount",
                                     "AAudioStreamBuilder_setFormat",
                                     "AAudioStreamBuilder_setDataCallback",
                                     "AAudioStreamBuilder_openStream",
                                     "AAudioStreamBuilder_delete",
                                     "AAudioStream_requestStart",
                                     "AAudioStream_close",
                                     "AAudioStream_getFramesPerBurst",
                                     "AAudioStream_getXRunCount",
                                     NULL};
    static const char* const mc[] = {"AMediaCodec_createDecoderByType",
                                     "AMediaCodec_createCodecByName",
                                     "AMediaCodec_configure",
                                     "AMediaCodec_start",
                                     "AMediaCodec_stop",
                                     "AMediaCodec_flush",
                                     "AMediaCodec_delete",
                                     "AMediaCodec_getInputBuffer",
                                     "AMediaCodec_getOutputBuffer",
                                     "AMediaCodec_dequeueInputBuffer",
                                     "AMediaCodec_queueInputBuffer",
                                     "AMediaCodec_dequeueOutputBuffer",
                                     "AMediaCodec_getOutputFormat",
                                     "AMediaCodec_releaseOutputBuffer",
                                     "AMediaFormat_new",
                                     "AMediaFormat_delete",
                                     "AMediaFormat_getInt32",
                                     "AMediaFormat_setInt32",
                                     "AMediaFormat_setString",
                                     "AMediaFormat_setBuffer",
                                     NULL};
    g_aa.lib                      = media_dlopen("libaaudio.so", (void**)&g_aa.create, aa);
    g_mc.lib                      = media_dlopen("libmediandk.so", (void**)&g_mc.by_type, mc);
    g_mc.ready                    = g_mc.lib != NULL;
    if (g_mc.lib) {
        g_im.make       = dlsym(g_mc.lib, "AImageReader_new");
        g_im.drop       = dlsym(g_mc.lib, "AImageReader_delete");
        g_im.window     = dlsym(g_mc.lib, "AImageReader_getWindow");
        g_im.next       = dlsym(g_mc.lib, "AImageReader_acquireNextImage");
        g_im.image_drop = dlsym(g_mc.lib, "AImage_delete");
        g_im.width      = dlsym(g_mc.lib, "AImage_getWidth");
        g_im.height     = dlsym(g_mc.lib, "AImage_getHeight");
        g_im.pix_stride = dlsym(g_mc.lib, "AImage_getPlanePixelStride");
        g_im.row_stride = dlsym(g_mc.lib, "AImage_getPlaneRowStride");
        g_im.plane      = dlsym(g_mc.lib, "AImage_getPlaneData");
        g_im.ready = g_im.make && g_im.drop && g_im.window && g_im.next && g_im.image_drop &&
                     g_im.width && g_im.height && g_im.pix_stride && g_im.row_stride && g_im.plane;
    }
    g_sl.lib = dlopen("libOpenSLES.so", RTLD_NOW | RTLD_LOCAL);
    if (g_sl.lib) {
        g_sl.create    = dlsym(g_sl.lib, "slCreateEngine");
        g_sl.engine_id = dlsym(g_sl.lib, "SL_IID_ENGINE");
        g_sl.play_id   = dlsym(g_sl.lib, "SL_IID_PLAY");
        g_sl.queue_id  = dlsym(g_sl.lib, "SL_IID_ANDROIDSIMPLEBUFFERQUEUE");
        if (!g_sl.create || !g_sl.engine_id)
            g_sl.lib = NULL;
    }
}

/**
 * Fill a buffer with silence, for the probe of the sink.
 * @param ud (void*)
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void hush(void* ud, f32* out, int n) {
    UNUSED(ud);
    memset(out, 0, (size_t)n * 2 * sizeof(f32));
}

/**
 * Give the playback of video and sound the means of this system.
 * @return (void)
 */
void plat_media_init(void) {
    static MediaPlatform phone = {.can          = can,
                                  .video_open   = video_open,
                                  .video_decode = video_decode,
                                  .video_size   = video_size,
                                  .video_wait   = video_wait,
                                  .video_close  = video_close,
                                  .audio_open   = audio_open,
                                  .audio_decode = audio_decode,
                                  .audio_close  = audio_close,
                                  .sink_open    = sink_open,
                                  .sink_close   = sink_close};
    load_android();
    encode_android_load();
    if (android_encode_ready(CODEC_H264)) {
        phone.picture_encoder       = android_picture_encoder;
        phone.picture_encode        = android_picture_encode;
        phone.picture_encoder_bits  = android_picture_encoder_bits;
        phone.picture_encoder_close = android_picture_encoder_close;
    }
    if (android_encode_ready(CODEC_OPUS) || android_encode_ready(CODEC_AAC)) {
        phone.sound_encoder        = android_sound_encoder;
        phone.sound_encoder_format = android_sound_encoder_format;
        phone.sound_encode         = android_sound_encode;
        phone.sound_encoder_close  = android_sound_encoder_close;
    }
    f64 latency    = 20;
    void* sink     = sink_open(48000, 2, hush, NULL, &latency);
    const bool snd = sink != NULL;
    if (snd)
        sink_close(sink);
    if (!snd && !can(CODEC_VP8) && !codec_has(CODEC_H264)) {
        media_absent = true;
        return;
    }
    media_absent = false;
    media_set_platform(&phone);
}
