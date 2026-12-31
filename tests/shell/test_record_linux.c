#include "../../src/shell/permit.h"
#include "../../src/shell/shell.h"
#include "../test.h"
#include "livemedia.h"
#include <unistd.h>

typedef struct File {
    Buf b;
    int pieces;
    bool failed;
} File;

/**
 * RecordOptions.piece: keep the bytes.
 * @param ud (void*) File
 * @param bytes (Str)
 * @param at (f64)
 * @param last (bool)
 * @return (void)
 */
static void piece(void* ud, Str bytes, f64 at, bool last) {
    File* f = ud;
    UNUSED(at);
    UNUSED(last);
    buf_puts(&f->b, bytes);
    f->pieces++;
}

/**
 * RecordOptions.failed.
 * @param ud (void*) File
 * @return (void)
 */
static void failed(void* ud) { ((File*)ud)->failed = true; }

/**
 * Fill a picture with one colour.
 * @param s (Surface*)
 * @param c (u32)
 * @return (void)
 */
static void fill(Surface* s, u32 c) {
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++)
            s->px[(size_t)y * (size_t)s->stride + (size_t)x] = c;
}

/**
 * Check that a missing camera is refused and that made-up pictures record when an encoder is there.
 * @return (void)
 */
static void record_made(void) {
    LiveSource* film = live_new(MEDIA_VIDEO, NULL, NULL);
    LiveSource* tone = live_new(MEDIA_AUDIO, NULL, NULL);
    File out         = {0};
    CaptureWish miss = {.what = PERM_CAMERA, .w = 64, .h = 48, .fps = 30};
    snprintf(miss.device, sizeof miss.device, "/dev/video-none");
    CHECK(services.record(&miss, film) == NULL);
    LiveRecorder* r = live_record(film, tone,
                                  &(RecordOptions){.type       = RECORD_WEBM,
                                                   .video_bits = 200000,
                                                   .audio_bits = 32000,
                                                   .slice      = 0.2,
                                                   .piece      = piece,
                                                   .failed     = failed,
                                                   .ud         = &out});
    if (!r) {
        CHECK(!media_platform()->picture_encoder || !media_platform()->sound_encoder);
        live_unref(film);
        live_unref(tone);
        return;
    }
    for (int i = 0; i < 20; i++) {
        Surface* s    = surface_new(64, 48);
        MediaFrame* f = live_frame_new(s, i / 30.);
        f32 pcm[960];
        fill(s, 0xff336699);
        live_picture(film, f);
        media_frame_unref(f);
        for (int k = 0; k < 960; k++)
            pcm[k] = 0.1f;
        live_sound(tone, pcm, 960, 1);
        usleep(20000);
    }
    live_record_stop(r);
    live_record_free(r);
    CHECK(!out.failed && out.pieces > 0 && out.b.n > 32);
    buf_free(&out.b);
    live_unref(film);
    live_unref(tone);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
#ifdef __ANDROID__
    TEST_DONE();
#else
    plat_media_init();
    media_set_silent(true);
    services_linux();
    record_made();
    TEST_DONE();
#endif
}
