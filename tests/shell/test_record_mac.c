#include "../../src/shell/capture_mac.h"
#include "../../src/shell/shell.h"
#include "../test.h"
#include "livemedia.h"
#include <math.h>
#include <pthread.h>
#include <unistd.h>

typedef struct File {
    pthread_mutex_t lock;
    Buf b;
    int pieces;
    bool last, failed;
} File;

/**
 * RecordOptions.piece: append it to the file.
 * @param ud (void*) File
 * @param bytes (Str)
 * @param at (f64)
 * @param last (bool)
 * @return (void)
 */
static void piece(void* ud, Str bytes, f64 at, bool last) {
    File* f = ud;
    UNUSED(at);
    pthread_mutex_lock(&f->lock);
    buf_puts(&f->b, bytes);
    f->pieces++;
    f->last = last;
    pthread_mutex_unlock(&f->lock);
}

/**
 * RecordOptions.failed.
 * @param ud (void*) File
 * @return (void)
 */
static void failed(void* ud) { ((File*)ud)->failed = true; }

/**
 * Open a stand-in.
 * @param what (Permission)
 * @param w (int)
 * @param h (int)
 * @param to (LiveSource**) gets where it sends to
 * @return (void*)
 */
static void* standin(Permission what, int w, int h, LiveSource** to) {
    const CaptureWish wish = {.what = what, .w = w, .h = h, .fps = 30};
    *to = live_new(what == PERM_MICROPHONE ? MEDIA_AUDIO : MEDIA_VIDEO, NULL, NULL);
    return services.record(&wish, *to);
}

typedef struct Found {
    int packets[MEDIA_KINDS], keys;
    f64 end[MEDIA_KINDS];
    f64 loud, hole;
    int tone;
} Found;

/**
 * Read a file from start to end.
 * @param b (Str)
 * @param out (Found*)
 * @return (MediaFormat*) of the pictures, with a reference, or NULL
 */
static MediaFormat* read_file(Str b, Found* out) {
    MediaFile* f = media_file_new(NULL, NULL);
    media_file_size(f, b.n, true);
    media_file_put(f, 0, b);
    MediaDemuxer* d    = media_demux_new(media_file_reader(f));
    MediaFormat* video = NULL;
    MediaPacket p;
    f64 last = -1;
    *out     = (Found){0};
    CHECK(media_demux_header(d) == MEDIA_OK);
    while (media_demux_next(d, &p) == MEDIA_OK) {
        const int k = p.fmt->kind;
        out->packets[k]++;
        out->end[k] = p.pts;
        out->keys += k == MEDIA_VIDEO && p.key;
        if (k == MEDIA_VIDEO) {
            CHECK(p.pts > last);
            last = p.pts;
            if (!video)
                video = media_format_ref(p.fmt);
        }
        media_packet_free(&p);
    }
    media_demux_free(d);
    media_file_unref(f);
    f32* pcm;
    int rate, channels, crossings = 0;
    const i64 n = media_decode_audio(b, &pcm, &rate, &channels);
    for (i64 i = rate / 2; i + 1 < n && i < rate * 3 / 2; i++) {
        out->loud = MAX(out->loud, (f64)fabsf(pcm[i * channels]));
        crossings += (pcm[i * channels] < 0) != (pcm[(i + 1) * channels] < 0);
    }
    out->tone = crossings / 2;
    i64 still = 0;
    for (i64 i = 0; i < n - rate / 10; i++) {
        still     = fabsf(pcm[i * channels]) < .05f ? still + 1 : 0;
        out->hole = MAX(out->hole, (f64)still / rate);
    }
    if (n > 0)
        free(pcm);
    return video;
}

/**
 * Record two seconds with a pause in the middle and read them again.
 * @param type (RecordType)
 * @param video (bool)
 * @param slice (f64)
 * @return (void)
 */
static void round_trip(RecordType type, bool video, f64 slice) {
    LiveSource *film      = NULL, *tone;
    void* camera          = video ? standin(PERM_CAMERA, 640, 360, &film) : NULL;
    void* mic             = standin(PERM_MICROPHONE, 0, 0, &tone);
    File f                = {.lock = PTHREAD_MUTEX_INITIALIZER};
    const RecordOptions o = {
        .type = type, .slice = slice, .piece = piece, .failed = failed, .ud = &f};
    const f64 asked = now_ms();
    LiveRecorder* r = live_record(film, tone, &o);
    CHECK(r != NULL);
    if (!r)
        return;
    const f64 begun = now_ms();
    usleep(1000000);
    live_record_pause(r, true);
    const f64 paused = now_ms();
    usleep(500000);
    const f64 resumed = now_ms();
    live_record_pause(r, false);
    usleep(1000000);
    const f64 stopped = now_ms();
    live_record_stop(r);
    CHECK(f.last && !f.failed);
    CHECK(slice > 0 ? f.pieces >= 4 : f.pieces == 1);
    Found x;
    MediaFormat* fmt = read_file(buf_str(&f.b), &x);
    CHECK(video ? fmt && fmt->w == 640 && fmt->h == 360 && fmt->codec == CODEC_H264 : !fmt);
    CHECK(!video || (x.packets[MEDIA_VIDEO] >= 30 && x.keys >= 1));
    CHECK(x.packets[MEDIA_AUDIO] >= 60);
    CHECK(x.end[MEDIA_AUDIO] > (paused - begun + stopped - resumed) / 1000 - .5);
    CHECK(x.end[MEDIA_AUDIO] < (paused - asked + stopped - resumed) / 1000 + .1);
    CHECK(x.hole < .3);
    CHECK(x.loud > .2 && x.loud < .45);
    CHECK(abs(x.tone - 440) < 25);
    printf("%s: %zu bytes, %d pictures (%d key), %d packets of sound to %.2f s, %d Hz, %.2f loud\n",
           type == RECORD_WEBM ? "webm" : "mp4", f.b.n, x.packets[0], x.keys, x.packets[1],
           x.end[1], x.tone, x.loud);
    char name[64];
    snprintf(name, sizeof name, "build/t/rec%d%d.%s", video, slice > 0,
             type == RECORD_WEBM ? "webm" : "mp4");
    if (getenv("KEEP"))
        file_write(name, buf_str(&f.b));
    media_format_unref(fmt);
    live_record_free(r);
    if (camera)
        services.stop(camera);
    services.stop(mic);
    live_unref(film);
    live_unref(tone);
    buf_free(&f.b);
}

static MediaPlatform slow_encoders;
static const MediaPlatform* real_encoders;

/**
 * MediaPlatform.sound_encoder that takes its time, as on a busy machine.
 * @param want (const MediaEncode*)
 * @return (void*)
 */
static void* slow_sound(const MediaEncode* want) {
    usleep(400000);
    return real_encoders->sound_encoder(want);
}

/**
 * MediaPlatform.picture_encoder that takes its time, as on a busy machine.
 * @param want (const MediaEncode*)
 * @param out (void (*)(void*, const MediaPacket*))
 * @param ud (void*)
 * @return (void*)
 */
static void* slow_pictures(const MediaEncode* want, void (*out)(void*, const MediaPacket*),
                           void* ud) {
    usleep(400000);
    return real_encoders->picture_encoder(want, out, ud);
}

/**
 * Encoders that are slow to start put neither time before the recording nor silence into it.
 * @return (void)
 */
static void slow_start(void) {
    real_encoders                 = media_platform();
    slow_encoders                 = *real_encoders;
    slow_encoders.sound_encoder   = slow_sound;
    slow_encoders.picture_encoder = slow_pictures;
    media_set_platform(&slow_encoders);
    round_trip(RECORD_WEBM, true, 0);
    media_set_platform(real_encoders);
}

/**
 * Check sizes, rates, black pictures and what follows a source that is replaced.
 * @return (void)
 */
static void fitting(void) {
    LiveSource *film, *other;
    void* camera  = standin(PERM_CAMERA, 640, 480, &film);
    void* second  = standin(PERM_CAMERA, 320, 240, &other);
    LiveSource* s = live_fitted(film, &(LiveFit){320, 180, 10}, NULL, NULL);
    LivePlayer* p = live_player_new((void (*)(void*))free, NULL);
    live_player_add(p, s);
    live_player_play(p, true);
    usleep(500000);
    MediaFrame* f = live_player_frame(p);
    int w, h;
    f64 rate;
    live_size(s, &w, &h, &rate);
    CHECK(f && f->w == 320 && f->h == 180 && w == 320 && h == 180);
    CHECK(rate > 6 && rate < 15);
    CHECK(f && f->s->px[90 * f->s->stride + 5] == 0xffe8e8e8);
    media_frame_unref(f);
    live_shut(s, true);
    usleep(300000);
    f = live_player_frame(p);
    CHECK(f && f->w == 640 && f->s->px[1000] == 0xff000000);
    media_frame_unref(f);
    live_shut(s, false);
    live_refit(s, other, &(LiveFit){0});
    usleep(200000);
    f = live_player_frame(p);
    CHECK(f && f->w == 320 && f->h == 240);
    media_frame_unref(f);
    live_player_free(p);
    live_unref(s);
    services.stop(camera);
    services.stop(second);
    live_unref(film);
    live_unref(other);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    plat_media_init();
    media_set_silent(true);
    services_pretend();
    CHECK(mac_record_missing() == 0);
    fitting();
    round_trip(RECORD_WEBM, true, .5);
    round_trip(RECORD_MP4, true, 0);
    round_trip(RECORD_WEBM, false, 0);
    round_trip(RECORD_MP4, false, .4);
    slow_start();
    CHECK(!pretended.recording);
    TEST_DONE();
}
