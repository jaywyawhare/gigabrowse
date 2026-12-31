#ifndef MEDIA_STANDIN_H
#define MEDIA_STANDIN_H
#include <math.h>
#include "media.h"

enum { HELD_MOST = 32 };

typedef struct Fake {
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    int w, h;
    f64 next;
    MediaFrame* held[HELD_MOST];
    int n;
} Fake;

static int decoders, frames, decoded;
static int astray, broken;
static void* fake_native;
static int fake_holds;

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool fake_can(MediaCodec c) { return c == CODEC_H264 || c == CODEC_VP9; }

/**
 * MediaPlatform.video_open.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* fake_open(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    Fake* d = xcalloc(1, sizeof *d);
    *d      = (Fake){.out = out, .ud = ud, .w = f->w, .h = f->h, .next = INFINITY};
    __atomic_add_fetch(&decoders, 1, __ATOMIC_SEQ_CST);
    return d;
}

/**
 * MediaFrame.release.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void fake_release(MediaFrame* f) {
    surface_free(f->s);
    free(f);
    __atomic_sub_fetch(&frames, 1, __ATOMIC_SEQ_CST);
}

/**
 * Hand out the oldest pictures until no more than some are held back.
 * @param d (Fake*)
 * @param keep (int)
 * @return (void)
 */
static void fake_give(Fake* d, int keep) {
    while (d->n > keep) {
        MediaFrame* f = d->held[0];
        memmove(d->held, d->held + 1, (size_t)--d->n * sizeof *d->held);
        d->out(d->ud, f);
    }
}

/**
 * MediaPlatform.video_decode.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool fake_decode(void* dec, const MediaPacket* p, bool show) {
    Fake* d = dec;
    if (__atomic_load_n(&broken, __ATOMIC_SEQ_CST))
        return false;
    __atomic_add_fetch(&decoded, 1, __ATOMIC_SEQ_CST);
    if (p->fmt->w != d->w || (!p->key && fabs(p->dts - d->next) > 1e-6))
        __atomic_add_fetch(&astray, 1, __ATOMIC_SEQ_CST);
    d->next = p->dts + p->dur;
    if (!show)
        return true;
    MediaFrame* f = xcalloc(1, sizeof *f);
    *f            = (MediaFrame){.refs    = 1,
                                 .s       = surface_new(8, 6),
                                 .w       = d->w,
                                 .h       = d->h,
                                 .pts     = p->pts,
                                 .dur     = p->dur,
                                 .native  = fake_native,
                                 .release = fake_release};
    for (int i = 0; fake_native && i < 6 * f->s->stride; i++)
        f->s->px[i] = 0xff000000u | (u32)(i * 0x050b1d) | (u32)lround(p->pts * 25);
    f->s->px[0] = (fake_native ? 0xff000000u : 0) | (u32)lround(p->pts * 25);
    __atomic_add_fetch(&frames, 1, __ATOMIC_SEQ_CST);
    d->held[d->n++] = f;
    fake_give(d, fake_holds);
    return true;
}

/**
 * MediaPlatform.video_wait.
 * @param dec (void*)
 * @return (void)
 */
static void fake_wait(void* dec) { fake_give(dec, 0); }

/**
 * MediaPlatform.video_close.
 * @param dec (void*)
 * @return (void)
 */
static void fake_close(void* dec) {
    free(dec);
    __atomic_sub_fetch(&decoders, 1, __ATOMIC_SEQ_CST);
}

static const MediaPlatform fake = {.can          = fake_can,
                                   .video_open   = fake_open,
                                   .video_decode = fake_decode,
                                   .video_wait   = fake_wait,
                                   .video_close  = fake_close};
#endif
