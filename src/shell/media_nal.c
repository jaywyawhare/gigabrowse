#include "media_nal.h"
#include "../image/imgutil.h"
#include <math.h>
#include "image.h"

/**
 * MediaFrame.release.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void frame_release(MediaFrame* f) {
    surface_free(f->s);
    free(f);
}

/**
 * Turn a decoded picture into a frame the painter can show.
 * @param s (Surface*) taken
 * @param w (int)
 * @param h (int)
 * @param pts (f64)
 * @param dur (f64)
 * @return (MediaFrame*)
 */
MediaFrame* media_frame_make(Surface* s, int w, int h, f64 pts, f64 dur) {
    static u64 serial = 0x9e3779b97f4a7c15;
    if (!s)
        return NULL;
    MediaFrame* f = xcalloc(1, sizeof *f);
    *f            = (MediaFrame){
        .refs = 1, .s = s, .w = w, .h = h, .pts = pts, .dur = dur, .release = frame_release};
    s->frozen = true;
    s->sum    = __atomic_add_fetch(&serial, 2, __ATOMIC_RELAXED);
    return f;
}

/**
 * Tell whether a packet is Annex B rather than length-prefixed.
 * @param s (Str)
 * @return (bool)
 */
bool media_is_annexb(Str s) {
    return s.n >= 3 && !s.p[0] && !s.p[1] &&
           ((u8)s.p[2] == 1 || (s.n >= 4 && !s.p[2] && (u8)s.p[3] == 1));
}

/**
 * Walk the next NAL of a packet, in the framing the caller names.
 * @param s (Str)
 * @param at (size_t*)
 * @param nal_len (int) bytes of the length before each NAL, 0: Annex B
 * @param out (Str*)
 * @return (bool)
 */
bool media_next_nal(Str s, size_t* at, int nal_len, Str* out) {
    if (!nal_len) {
        size_t i = *at;
        while (i + 3 <= s.n && !(s.p[i] == 0 && s.p[i + 1] == 0 && (u8)s.p[i + 2] == 1) &&
               !(i + 4 <= s.n && !s.p[i] && !s.p[i + 1] && !s.p[i + 2] && (u8)s.p[i + 3] == 1))
            i++;
        if (i + 3 > s.n)
            return false;
        size_t from = i + ((u8)s.p[i + 2] == 1 ? 3 : 4), to = from;
        while (to + 3 <= s.n &&
               !(s.p[to] == 0 && s.p[to + 1] == 0 &&
                 ((u8)s.p[to + 2] == 1 || (to + 4 <= s.n && !s.p[to + 2] && (u8)s.p[to + 3] == 1))))
            to++;
        if (to + 3 > s.n)
            to = s.n;
        *at  = to;
        *out = str_n(s.p + from, to - from);
        return out->n > 0;
    }
    if (*at + (size_t)nal_len > s.n)
        return false;
    u32 n = 0;
    for (int i = 0; i < nal_len; i++)
        n = n << 8 | (u8)s.p[*at + (size_t)i];
    *at += (size_t)nal_len;
    if (!n || n > s.n - *at)
        return false;
    *out = str_n(s.p + *at, n);
    *at += n;
    return true;
}

/**
 * Append one NAL as Annex B.
 * @param out (Buf*)
 * @param nal (Str)
 * @return (void)
 */
void media_put_annexb(Buf* out, Str nal) {
    buf_puts(out, S("\0\0\0\1"));
    buf_puts(out, nal);
}

/**
 * Decode a packet with a decoder of ours.
 * @param soft (SbVideo*)
 * @param fmt (MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool) false: there is no picture
 */
bool media_soft_decode(SbVideo* soft, MediaFormat* fmt, void (*out)(void* ud, MediaFrame* f),
                       void* ud, const MediaPacket* p, bool show) {
    const Str config = buf_str(&fmt->config);
    Str data         = str_n(p->data, p->n);
    Buf both         = {0};
    Image* im        = NULL;
    if (fmt->codec == CODEC_AV1 && p->key && config.n > 4) {
        buf_puts(&both, str_sub(config, 4, config.n));
        buf_puts(&both, data);
        data = buf_str(&both);
    }
    const bool ok = decoder_video_next(soft, data, show, &im);
    buf_free(&both);
    if (!show || !im)
        return ok && !show;
    Surface* s      = im->frames[0].s;
    im->frames[0].s = NULL;
    MediaFrame* f   = media_frame_make(s, im->w, im->h, p->pts, p->dur);
    image_free(im);
    out(ud, f);
    return f != NULL;
}

/**
 * Read H.264 parameter sets out of avcC.
 * @param s (MediaSets*)
 * @param conf (Str)
 * @return (void)
 */
static void take_avcc(MediaSets* s, Str conf) {
    if (conf.n < 7 || (u8)conf.p[0] != 1)
        return;
    s->nal_len = ((u8)conf.p[4] & 3) + 1;
    size_t at  = 6;
    int ns     = (u8)conf.p[5] & 31;
    for (int i = 0; i < ns && at + 2 <= conf.n; i++) {
        size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
        at += 2;
        if (n > conf.n - at)
            return;
        if (!s->sps_n && n <= sizeof s->sps) {
            memcpy(s->sps, conf.p + at, n);
            s->sps_n = n;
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
        if (!s->pps_n && n <= sizeof s->pps) {
            memcpy(s->pps, conf.p + at, n);
            s->pps_n = n;
        }
        at += n;
    }
}

/**
 * Walk the parameter sets of an hvcC record.
 * @param conf (Str)
 * @param set (MediaHvccSet) called for each, with the type its array names
 * @param ud (void*)
 * @return (int) bytes of the length before each NAL, 0: the record is too short
 */
int media_hvcc_each(Str conf, MediaHvccSet set, void* ud) {
    if (conf.n < 23)
        return 0;
    const int len = ((u8)conf.p[21] & 3) + 1;
    const int na  = (u8)conf.p[22];
    size_t at     = 23;
    for (int i = 0; i < na && at + 3 <= conf.n; i++) {
        const int type = (u8)conf.p[at] & 63;
        const int nn   = (u8)conf.p[at + 1] << 8 | (u8)conf.p[at + 2];
        at += 3;
        for (int k = 0; k < nn && at + 2 <= conf.n; k++) {
            const size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
            at += 2;
            if (n > conf.n - at)
                return len;
            set(ud, type, str_n(conf.p + at, n));
            at += n;
        }
    }
    return len;
}

/**
 * Keep the first set of each type; MediaHvccSet.
 * @param ud (void*) the MediaSets
 * @param type (int)
 * @param nal (Str)
 * @return (void)
 */
static void keep_hevc(void* ud, int type, Str nal) {
    MediaSets* s = ud;
    if (type == 32 && !s->vps_n && nal.n <= sizeof s->vps) {
        memcpy(s->vps, nal.p, nal.n);
        s->vps_n = nal.n;
    } else if (type == 33 && !s->sps_n && nal.n <= sizeof s->sps) {
        memcpy(s->sps, nal.p, nal.n);
        s->sps_n = nal.n;
    } else if (type == 34 && !s->pps_n && nal.n <= sizeof s->pps) {
        memcpy(s->pps, nal.p, nal.n);
        s->pps_n = nal.n;
    }
}

/**
 * Read the parameter sets and the NAL length out of the configuration of an H.264 or HEVC track.
 * @param s (MediaSets*)
 * @param f (const MediaFormat*)
 * @return (void)
 */
void media_sets_take(MediaSets* s, const MediaFormat* f) {
    s->nal_len = 4;
    if (f->codec == CODEC_H264)
        take_avcc(s, buf_str(&f->config));
    else if (f->codec == CODEC_HEVC) {
        const int len = media_hvcc_each(buf_str(&f->config), keep_hevc, s);
        if (len)
            s->nal_len = len;
    }
}

/**
 * Turn a packet into Annex B, with parameter sets on a key frame.
 * @param s (const MediaSets*)
 * @param codec (int) MediaCodec
 * @param p (const MediaPacket*)
 * @param out (Buf*)
 * @return (void)
 */
void media_sets_annexb(const MediaSets* s, int codec, const MediaPacket* p, Buf* out) {
    Str data = str_n(p->data, p->n), nal;
    if (p->key && s->vps_n)
        media_put_annexb(out, str_n((const char*)s->vps, s->vps_n));
    if (p->key && s->sps_n)
        media_put_annexb(out, str_n((const char*)s->sps, s->sps_n));
    if (p->key && s->pps_n)
        media_put_annexb(out, str_n((const char*)s->pps, s->pps_n));
    if (codec == CODEC_VP8 || codec == CODEC_VP9 || codec == CODEC_AV1) {
        buf_puts(out, data);
        return;
    }
    for (size_t at = 0; media_next_nal(data, &at, s->nal_len, &nal);)
        media_put_annexb(out, nal);
}

/**
 * Convert a YUV 4:2:0 picture to BGRA; the chroma planes may be interleaved.
 * @param y (const u8*)
 * @param u (const u8*)
 * @param v (const u8*)
 * @param w (int)
 * @param h (int)
 * @param ys (int)
 * @param us (int)
 * @param vs (int)
 * @param yp (int) bytes from one luma sample to the next
 * @param up (int)
 * @param vp (int)
 * @return (Surface*)
 */
Surface* media_yuv_surface(const u8* y, const u8* u, const u8* v, int w, int h, int ys, int us,
                           int vs, int yp, int up, int vp) {
    Surface* s = surface_new(w, h);
    if (!s || !y || !u || !v)
        return s;
    if (ys < w * yp)
        ys = w * yp;
    if (up < 1)
        up = 1;
    if (vp < 1)
        vp = 1;
    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++) {
            const int Y = y[row * ys + col * yp] - 16;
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

enum { HDR_CODES = 1024, HDR_OUT = 4096 };

typedef struct Hdr {
    f32 light[HDR_CODES];
    u8 shown[HDR_OUT];
} Hdr;

/**
 * Return the light that a coded value of an HDR picture stands for, 1 being the white of paper.
 * @param transfer (int) MEDIA_PQ or MEDIA_HLG
 * @param e (f32) 0..1
 * @return (f32)
 */
static f32 hdr_light(int transfer, f32 e) {
    const f32 white = 203;
    if (transfer == MEDIA_HLG) {
        const f32 scene =
            e <= 0.5f ? e * e / 3 : (expf((e - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12;
        return 1000 * powf(scene, 1.2f) / white;
    }
    const f32 root = powf(e, 1 / 78.84375f);
    const f32 top  = MAX(root - 0.8359375f, 0);
    return 10000 * powf(top / (18.8515625f - 18.6875f * root), 1 / 0.1593017578125f) / white;
}

/**
 * Fill the tables of a way of coding.
 * @param t (Hdr*)
 * @param transfer (int)
 * @return (void)
 */
static void hdr_tables(Hdr* t, int transfer) {
    for (int i = 0; i < HDR_CODES; i++)
        t->light[i] = hdr_light(transfer, (f32)i / (HDR_CODES - 1));
    for (int i = 0; i < HDR_OUT; i++) {
        const f32 x = (f32)i / (HDR_OUT - 1);
        const f32 e = x <= 0.0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - 0.055f;
        t->shown[i] = (u8)(e * 255 + 0.5f);
    }
}

/**
 * Bring one pixel of linear BT.2020 light to what a screen of BT.709 shows: highlights are
 * pressed below white, colors that it has not are cut.
 * @param t (const Hdr*)
 * @param in (const f32*) red, green, blue
 * @return (u32) BGRA
 */
static u32 hdr_pixel(const Hdr* t, const f32* in) {
    const f32 knee = 0.75f, peak = (1000.0f / 203 - 0.75f) / 0.25f;
    f32 c[3]       = {1.6605f * in[0] - 0.5876f * in[1] - 0.0728f * in[2],
                      -0.1246f * in[0] + 1.1329f * in[1] - 0.0083f * in[2],
                      -0.0182f * in[0] - 0.1006f * in[1] + 1.1187f * in[2]};
    const f32 most = MAX(c[0], MAX(c[1], c[2]));
    f32 scale      = 1;
    if (most > knee) {
        const f32 x = (most - knee) / (1 - knee);
        scale       = (knee + (1 - knee) * MIN(x * (1 + x / (peak * peak)) / (1 + x), 1)) / most;
    }
    u32 out = 0xff000000u;
    for (int i = 0; i < 3; i++) {
        const f32 x = CLAMP(c[i] * scale, 0, 1);
        out |= (u32)t->shown[(int)(x * (HDR_OUT - 1) + 0.5f)] << (16 - 8 * i);
    }
    return out;
}

/**
 * Convert an HDR picture of 10 bits, 4:2:0 in the top bits of 16 as P010 has them, with the
 * colors of BT.2020, to what an ordinary screen shows.
 * @param y (const u8*)
 * @param uv (const u8*) the two chroma samples in turn
 * @param w (int)
 * @param h (int)
 * @param ys (int) bytes of a row
 * @param cs (int)
 * @param transfer (int) MEDIA_PQ or MEDIA_HLG
 * @param full (bool) the samples use all of their range
 * @return (Surface*)
 */
Surface* media_hdr_surface(const u8* y, const u8* uv, int w, int h, int ys, int cs, int transfer,
                           bool full) {
    Surface* s = surface_new(w, h);
    if (!s || !y || !uv)
        return s;
    Hdr* t = xmalloc(sizeof *t);
    hdr_tables(t, transfer);
    const f32 zero = full ? 0 : 64, span = full ? 1023 : 876, wide = full ? 1023 : 896;
    for (int row = 0; row < h; row++)
        for (int col = 0; col < w; col++) {
            const u8* luma   = y + (ptrdiff_t)row * ys + col * 2;
            const u8* chroma = uv + (ptrdiff_t)(row / 2) * cs + (col / 2) * 4;
            const f32 l      = ((f32)(rd16le(luma) >> 6) - zero) / span;
            const f32 u      = ((f32)(rd16le(chroma) >> 6) - 512) / wide;
            const f32 v      = ((f32)(rd16le(chroma + 2) >> 6) - 512) / wide;
            const f32 rgb[3] = {l + 1.4746f * v, l - 0.16455f * u - 0.57135f * v, l + 1.8814f * u};
            f32 light[3];
            for (int i = 0; i < 3; i++)
                light[i] = t->light[(int)(CLAMP(rgb[i], 0, 1) * (HDR_CODES - 1) + 0.5f)];
            s->px[row * s->stride + col] = hdr_pixel(t, light);
        }
    free(t);
    return s;
}

/**
 * Read a number of Android's description of a decoded picture.
 * @param layout (Str)
 * @param at (size_t)
 * @return (u32)
 */
static u32 laid(Str layout, size_t at) {
    u32 x;
    memcpy(&x, layout.p + at, sizeof x);
    return x;
}

/**
 * Convert a picture that a MediaCodec describes as "image-data": where each of its three planes
 * begins and how far apart its samples and rows are.
 * @param src (const u8*) the decoder's buffer
 * @param size (size_t)
 * @param layout (Str) a MediaImage2
 * @param w (int)
 * @param h (int)
 * @return (Surface*) NULL when the description is not of 8-bit 4:2:0 that lies inside the buffer
 */
Surface* media_laid_surface(const u8* src, size_t size, Str layout, int w, int h) {
    enum { HEAD = 24, PLANE = 20, YUV = 1 };

    const u8* at[3];
    int row[3], col[3];
    if (!src || layout.n < HEAD + 3 * PLANE || w < 1 || h < 1 || laid(layout, 0) != YUV ||
        laid(layout, 4) < 3 || laid(layout, 20) != 8)
        return NULL;
    for (size_t i = 0; i < 3; i++) {
        const size_t p   = HEAD + i * PLANE;
        const u32 offset = laid(layout, p), sub = i ? 2 : 1;
        col[i]             = (int)laid(layout, p + 4);
        row[i]             = (int)laid(layout, p + 8);
        const u64 last_row = (u32)(h - 1) / sub, last_col = (u32)(w - 1) / sub;
        if (laid(layout, p + 12) != sub || laid(layout, p + 16) != sub || col[i] < 1 ||
            row[i] < 1 || offset + last_row * (u32)row[i] + last_col * (u32)col[i] >= size)
            return NULL;
        at[i] = src + offset;
    }
    return media_yuv_surface(at[0], at[1], at[2], w, h, row[0], row[1], row[2], col[0], col[1],
                             col[2]);
}

/**
 * Convert 16-bit PCM to float.
 * @param in (const i16*)
 * @param n (int)
 * @param out (f32*)
 * @return (void)
 */
void media_from_s16(const i16* in, int n, f32* out) {
    for (int i = 0; i < n; i++)
        out[i] = (f32)in[i] / 32768.f;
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
 * Tell whether an output for sound opens, and close it again.
 * @param p (const MediaPlatform*)
 * @return (bool)
 */
bool media_sink_works(const MediaPlatform* p) {
    f64 latency = 20;
    void* sink  = p->sink_open(48000, 2, "", hush, NULL, &latency);
    if (sink)
        p->sink_close(sink);
    return sink != NULL;
}
