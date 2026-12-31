#ifndef __ANDROID__
#include "encode_linux.h"
#include "media_nal.h"
#include <dlfcn.h>
#include <stdio.h>
#if __has_include(<x264.h>)
#include <x264.h>
#define HAS_X264 1
#else
#define HAS_X264 0
#endif
#if __has_include(<fdk-aac/aacenc_lib.h>)
#include <fdk-aac/aacenc_lib.h>
#define HAS_AAC 1
#else
#define HAS_AAC 0
#endif

enum { OPUS_VOIP = 2048, OPUS_SET_BITRATE = 4002 };

static struct {
    void* opus;
    void* (*opus_new)(i32, int, int, int*);
    int (*opus_encode)(void*, const f32*, int, u8*, i32);
    int (*opus_ctl)(void*, int, ...);
    void (*opus_free)(void*);
    void* x264;
#if HAS_X264
    void (*param_preset)(x264_param_t*, const char*, const char*);
    int (*param_profile)(x264_param_t*, const char*);
    int (*headers)(x264_t*, x264_nal_t**, int*);
    int (*encode)(x264_t*, x264_nal_t**, int*, x264_picture_t*, x264_picture_t*);
    void (*close)(x264_t*);
    void (*picture_init)(x264_picture_t*);
    int (*reconfig)(x264_t*, x264_param_t*);
    x264_t* (*open)(x264_param_t*);
#endif
    void* aac;
#if HAS_AAC
    AACENC_ERROR (*aac_open)(HANDLE_AACENCODER*, UINT, UINT);
    AACENC_ERROR (*aac_set)(HANDLE_AACENCODER, AACENC_PARAM, UINT);
    AACENC_ERROR (*aac_encode)(HANDLE_AACENCODER, AACENC_BufDesc*, AACENC_BufDesc*, AACENC_InArgs*,
                               AACENC_OutArgs*);
    AACENC_ERROR (*aac_info)(HANDLE_AACENCODER, AACENC_InfoStruct*);
    AACENC_ERROR (*aac_close)(HANDLE_AACENCODER*);
#endif
} g_enc;

typedef struct PictureEnc {
    void (*out)(void* ud, const MediaPacket* p);
    void* ud;
    MediaFormat* fmt;
    int w, h, bits;
    f64 last;
    u8* yuv;
#if HAS_X264
    x264_t* x;
    x264_param_t p;
#endif
} PictureEnc;

typedef struct SoundEnc {
    MediaFormat* fmt;
    void* opus;
#if HAS_AAC
    HANDLE_AACENCODER aac;
#endif
    i16* pcm;
} SoundEnc;

/**
 * Load the libraries that code pictures and sound, when they are there.
 * @return (void)
 */
void encode_linux_load(void) {
    static const char* const opus[] = {"opus_encoder_create", "opus_encode_float",
                                       "opus_encoder_ctl", "opus_encoder_destroy", NULL};
#if HAS_X264
    static const char* const x264[] = {"x264_param_default_preset", "x264_param_apply_profile",
                                       "x264_encoder_headers",      "x264_encoder_encode",
                                       "x264_encoder_close",        "x264_picture_init",
                                       "x264_encoder_reconfig",     NULL};
#endif
#if HAS_AAC
    static const char* const aac[] = {"aacEncOpen", "aacEncoder_SetParam", "aacEncEncode",
                                      "aacEncInfo", "aacEncClose",         NULL};
#endif
    if (!g_enc.opus)
        g_enc.opus = media_dlopen("libopus.so.0", (void**)&g_enc.opus_new, opus);
#if HAS_X264
    if (!g_enc.x264)
        g_enc.x264 = media_dlopen("libx264.so.165", (void**)&g_enc.param_preset, x264);
    if (!g_enc.x264)
        g_enc.x264 = media_dlopen("libx264.so", (void**)&g_enc.param_preset, x264);
    if (g_enc.x264 && !g_enc.open) {
        char open[40];
        snprintf(open, sizeof open, "x264_encoder_open_%d", X264_BUILD);
        g_enc.open = dlsym(g_enc.x264, open);
        if (!g_enc.open)
            g_enc.open = dlsym(g_enc.x264, "x264_encoder_open");
        if (!g_enc.open) {
            dlclose(g_enc.x264);
            g_enc.x264 = NULL;
        }
    }
#endif
#if HAS_AAC
    if (!g_enc.aac)
        g_enc.aac = media_dlopen("libfdk-aac.so.2", (void**)&g_enc.aac_open, aac);
    if (!g_enc.aac)
        g_enc.aac = media_dlopen("libfdk-aac.so.1", (void**)&g_enc.aac_open, aac);
#endif
}

/**
 * Tell whether a codec can be coded here.
 * @param c (MediaCodec)
 * @return (bool)
 */
bool linux_encode_ready(MediaCodec c) {
    encode_linux_load();
    if (c == CODEC_OPUS)
        return g_enc.opus != NULL;
    if (c == CODEC_H264)
        return HAS_X264 && g_enc.x264 != NULL;
    if (c == CODEC_AAC)
        return HAS_AAC && g_enc.aac != NULL;
    return false;
}

/**
 * Turn a picture into I420 of the size of the encoder.
 * @param e (PictureEnc*)
 * @param s (const Surface*)
 * @return (void)
 */
static void to_i420(PictureEnc* e, const Surface* s) {
    u8 *y = e->yuv, *u = y + e->w * e->h, *v = u + e->w * e->h / 4;
    const bool same = s->w == e->w && s->h == e->h;
    for (int row = 0; row < e->h; row++) {
        const int sy   = same ? row : s->h ? row * s->h / e->h : 0;
        const u32* src = s->px + (size_t)sy * (size_t)s->stride;
        for (int col = 0; col < e->w; col++) {
            const int sx = same ? col : s->w ? col * s->w / e->w : 0;
            const u32 p  = src[sx];
            const int r = (int)(p >> 16 & 255), g = (int)(p >> 8 & 255), b = (int)(p & 255);
            y[row * e->w + col] = (u8)CLAMP(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16, 0, 255);
            if (!(row & 1) && !(col & 1)) {
                const int i = (row / 2) * (e->w / 2) + col / 2;
                u[i]        = (u8)CLAMP(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128, 0, 255);
                v[i]        = (u8)CLAMP(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128, 0, 255);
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
 * Turn Annex B into length-prefixed NAL units, without parameter sets.
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void as_avc(Str in, Buf* out) {
    size_t at = 0;
    Str nal;
    while (media_next_nal(in, &at, 4, &nal)) {
        const int type = nal.n ? nal.p[0] & 31 : 0;
        if (!nal.n || type == 7 || type == 8 || type == 9)
            continue;
        wr_len(out, nal);
    }
}

/**
 * Hand one coded picture on.
 * @param e (PictureEnc*)
 * @param data (Str)
 * @param at (f64)
 * @param key (bool)
 * @return (void)
 */
static void give_picture(PictureEnc* e, Str data, f64 at, bool key) {
    Buf annex = {0}, avc = {0};
    MediaPacket p;
    buf_puts(&annex, data);
    if (key) {
        int w = 0, h = 0;
        MediaFormat* f = media_format_new(MEDIA_VIDEO, CODEC_H264);
        if (h264_config(buf_str(&annex), &f->config, &w, &h)) {
            f->w = e->w;
            f->h = e->h;
            media_format_unref(e->fmt);
            e->fmt = f;
        } else
            media_format_unref(f);
    }
    as_avc(buf_str(&annex), &avc);
    p = (MediaPacket){.fmt = e->fmt, .pts = at, .dts = at, .key = key, .data = avc.p, .n = avc.n};
    if (e->fmt && avc.n)
        e->out(e->ud, &p);
    buf_free(&annex);
    buf_free(&avc);
}

/**
 * MediaPlatform.picture_encoder.
 * @param want (const MediaEncode*)
 * @param out (void (*)(void* ud, const MediaPacket* p))
 * @param ud (void*)
 * @return (void*) NULL when it cannot
 */
void* linux_picture_encoder(const MediaEncode* want, void (*out)(void* ud, const MediaPacket* p),
                            void* ud) {
#if HAS_X264
    PictureEnc* e;
    if (!linux_encode_ready(CODEC_H264) || want->codec != CODEC_H264 || want->w < 16 ||
        want->h < 16 || want->w > 8192 || want->h > 8192)
        return NULL;
    e       = xcalloc(1, sizeof *e);
    e->out  = out;
    e->ud   = ud;
    e->w    = want->w & ~1;
    e->h    = want->h & ~1;
    e->bits = want->bits > 0 ? want->bits : 800000;
    e->last = -1;
    e->yuv  = xcalloc((size_t)e->w * (size_t)e->h * 3 / 2, 1);
    g_enc.param_preset(&e->p, "veryfast", "zerolatency");
    g_enc.param_profile(&e->p, want->live ? "baseline" : "high");
    e->p.i_width          = e->w;
    e->p.i_height         = e->h;
    e->p.i_csp            = X264_CSP_I420;
    e->p.i_fps_num        = 30;
    e->p.i_fps_den        = 1;
    e->p.i_keyint_max     = want->live ? 3000 : 90;
    e->p.i_log_level      = X264_LOG_NONE;
    e->p.b_annexb         = 1;
    e->p.b_repeat_headers = 1;
    e->p.rc.i_rc_method   = X264_RC_ABR;
    e->p.rc.i_bitrate     = MAX(e->bits / 1000, 60);
    e->x                  = g_enc.open(&e->p);
    if (!e->x) {
        linux_picture_encoder_close(e);
        return NULL;
    }
    return e;
#else
    UNUSED(want);
    UNUSED(out);
    UNUSED(ud);
    return NULL;
#endif
}

/**
 * MediaPlatform.picture_encode.
 * @param enc (void*)
 * @param f (MediaFrame*)
 * @param at (f64) seconds
 * @param key (bool)
 * @return (bool)
 */
bool linux_picture_encode(void* enc, MediaFrame* f, f64 at, bool key) {
#if HAS_X264
    PictureEnc* e = enc;
    x264_picture_t in, out;
    x264_nal_t* nal = NULL;
    int nnal        = 0;
    Buf annex       = {0};
    if (!e || !e->x || !f || !f->s)
        return false;
    if (at <= e->last)
        at = e->last + .001;
    to_i420(e, f->s);
    g_enc.picture_init(&in);
    in.img.i_csp       = X264_CSP_I420;
    in.img.i_plane     = 3;
    in.img.i_stride[0] = e->w;
    in.img.i_stride[1] = e->w / 2;
    in.img.i_stride[2] = e->w / 2;
    in.img.plane[0]    = e->yuv;
    in.img.plane[1]    = e->yuv + e->w * e->h;
    in.img.plane[2]    = in.img.plane[1] + e->w * e->h / 4;
    in.i_pts           = (i64)(at * 90000);
    in.i_type          = key ? X264_TYPE_IDR : X264_TYPE_AUTO;
    if (g_enc.encode(e->x, &nal, &nnal, &in, &out) < 0)
        return false;
    for (int i = 0; i < nnal; i++)
        buf_put(&annex, nal[i].p_payload, (size_t)nal[i].i_payload);
    if (annex.n)
        give_picture(e, buf_str(&annex), at, key || out.b_keyframe);
    buf_free(&annex);
    e->last = at;
    return true;
#else
    UNUSED(enc);
    UNUSED(f);
    UNUSED(at);
    UNUSED(key);
    return false;
#endif
}

/**
 * MediaPlatform.picture_encoder_bits.
 * @param enc (void*)
 * @param bits (int)
 * @return (void)
 */
void linux_picture_encoder_bits(void* enc, int bits) {
#if HAS_X264
    PictureEnc* e = enc;
    if (!e || !e->x || bits < 1)
        return;
    e->bits           = bits;
    e->p.rc.i_bitrate = MAX(bits / 1000, 60);
    g_enc.reconfig(e->x, &e->p);
#else
    UNUSED(enc);
    UNUSED(bits);
#endif
}

/**
 * MediaPlatform.picture_encoder_close.
 * @param enc (void*)
 * @return (void)
 */
void linux_picture_encoder_close(void* enc) {
    PictureEnc* e = enc;
    if (!e)
        return;
#if HAS_X264
    if (e->x)
        g_enc.close(e->x);
#endif
    media_format_unref(e->fmt);
    free(e->yuv);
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
void* linux_sound_encoder(const MediaEncode* want) {
    SoundEnc* a;
    int err = 0;
    encode_linux_load();
    if (want->channels < 1 || want->channels > 2)
        return NULL;
    a                = xcalloc(1, sizeof *a);
    a->fmt           = media_format_new(MEDIA_AUDIO, want->codec);
    a->fmt->rate     = want->rate;
    a->fmt->channels = want->channels;
    if (want->codec == CODEC_OPUS && g_enc.opus && want->rate == 48000) {
        a->fmt->frames = 960;
        opus_head(a->fmt);
        a->opus = g_enc.opus_new(want->rate, want->channels, OPUS_VOIP, &err);
        if (a->opus)
            g_enc.opus_ctl(a->opus, OPUS_SET_BITRATE, want->bits > 0 ? want->bits : 40000);
    }
#if HAS_AAC
    else if (want->codec == CODEC_AAC && g_enc.aac &&
             (want->rate == 48000 || want->rate == 44100) &&
             !g_enc.aac_open(&a->aac, 0, (UINT)want->channels)) {
        a->fmt->frames = 1024;
        g_enc.aac_set(a->aac, AACENC_AOT, 2);
        g_enc.aac_set(a->aac, AACENC_SAMPLERATE, (UINT)want->rate);
        g_enc.aac_set(a->aac, AACENC_CHANNELMODE, want->channels == 2 ? MODE_2 : MODE_1);
        g_enc.aac_set(a->aac, AACENC_BITRATE, (UINT)(want->bits > 0 ? want->bits : 128000));
        g_enc.aac_set(a->aac, AACENC_TRANSMUX, TT_MP4_RAW);
        g_enc.aac_set(a->aac, AACENC_AFTERBURNER, 1);
        if (!g_enc.aac_encode(a->aac, NULL, NULL, NULL, NULL)) {
            AACENC_InfoStruct info = {0};
            if (!g_enc.aac_info(a->aac, &info) && info.confSize)
                buf_put(&a->fmt->config, info.confBuf, info.confSize);
        } else {
            g_enc.aac_close(&a->aac);
            a->aac = NULL;
        }
        a->pcm = xcalloc((size_t)a->fmt->frames * (size_t)want->channels, sizeof(i16));
    }
#endif
    if (!a->opus
#if HAS_AAC
        && !a->aac
#endif
    ) {
        linux_sound_encoder_close(a);
        return NULL;
    }
    return a;
}

/**
 * MediaPlatform.sound_encoder_format.
 * @param enc (void*)
 * @return (MediaFormat*) borrowed
 */
MediaFormat* linux_sound_encoder_format(void* enc) { return ((SoundEnc*)enc)->fmt; }

/**
 * MediaPlatform.sound_encode.
 * @param enc (void*)
 * @param pcm (const f32*) one packet
 * @param out (u8*)
 * @param cap (int)
 * @return (int)
 */
int linux_sound_encode(void* enc, const f32* pcm, u8* out, int cap) {
    SoundEnc* a = enc;
    if (a->opus)
        return g_enc.opus_encode(a->opus, pcm, a->fmt->frames, out, cap);
#if HAS_AAC
    if (a->aac) {
        AACENC_BufDesc in = {0}, coded = {0};
        AACENC_InArgs ia  = {0};
        AACENC_OutArgs oa = {0};
        void *ip = a->pcm, *op = out;
        int isz = a->fmt->frames * a->fmt->channels * (int)sizeof(i16), osz = cap;
        int iel = 2, oel = 1, ib = IN_AUDIO_DATA, ob = OUT_BITSTREAM_DATA;
        for (int i = 0; i < a->fmt->frames * a->fmt->channels; i++)
            a->pcm[i] = (i16)CLAMP(pcm[i] * 32767.f, -32768.f, 32767.f);
        in.numBufs = coded.numBufs = 1;
        in.bufs                    = &ip;
        coded.bufs                 = &op;
        in.bufSizes                = &isz;
        coded.bufSizes             = &osz;
        in.bufElSizes              = &iel;
        coded.bufElSizes           = &oel;
        in.bufferIdentifiers       = &ib;
        coded.bufferIdentifiers    = &ob;
        ia.numInSamples            = a->fmt->frames * a->fmt->channels;
        if (g_enc.aac_encode(a->aac, &in, &coded, &ia, &oa))
            return -1;
        return oa.numOutBytes;
    }
#endif
    UNUSED(pcm);
    UNUSED(out);
    UNUSED(cap);
    return -1;
}

/**
 * MediaPlatform.sound_encoder_close.
 * @param enc (void*)
 * @return (void)
 */
void linux_sound_encoder_close(void* enc) {
    SoundEnc* a = enc;
    if (!a)
        return;
    if (a->opus)
        g_enc.opus_free(a->opus);
#if HAS_AAC
    if (a->aac)
        g_enc.aac_close(&a->aac);
#endif
    media_format_unref(a->fmt);
    free(a->pcm);
    free(a);
}
#endif
