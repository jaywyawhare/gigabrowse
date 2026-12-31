#include "make.h"
#include "../../src/media/play.h"
#include "../test.h"
#include "standin.h"
#include <unistd.h>

static int wanted;

/**
 * A reader waits for bytes, or the player has news: count it.
 * @param ud (void*)
 * @return (void)
 */
static void count(void* ud) { __atomic_add_fetch((int*)ud, 1, __ATOMIC_SEQ_CST); }

/**
 * Start a player for bytes that have come whole.
 * @param s (Str)
 * @param news (int*)
 * @return (MediaPlayer*)
 */
static MediaPlayer* player(Str s, int* news) {
    MediaFile* f = media_file_new(count, &wanted);
    media_file_size(f, s.n, true);
    media_file_put(f, 0, s);
    MediaDemuxer* d = media_demux_new(media_file_reader(f));
    CHECK(media_demux_header(d) == MEDIA_OK);
    const f64 dur  = media_demux_duration(d);
    MediaPlayer* p = media_player_new(media_file_feed(f, d), count, news);
    if (isfinite(dur))
        media_player_length(p, dur);
    media_file_unref(f);
    return p;
}

/**
 * Wait until a state is reached; false when it takes too long.
 * @param p (MediaPlayer*)
 * @param what (char) r: ready, e: ended, n: neither
 * @param ms (int) at most
 * @param s (MediaState*)
 * @return (bool)
 */
static bool await(MediaPlayer* p, char what, int ms, MediaState* s) {
    for (int i = 0; i < ms; i += 5) {
        media_player_state(p, s);
        if (what == 'r' ? s->ready && !s->seeking : what == 'e' && s->ended)
            return true;
        usleep(5000);
    }
    printf(
        "  waited in vain for %c: %.3f s, ready %d, ended %d, seeking %d, waiting %d, failed %d\n",
        what, s->time, s->ready, s->ended, s->seeking, s->waiting, s->failed);
    return false;
}

/**
 * Play, pause, seek and end, with pictures.
 * @param what (int) MAKE_*
 * @return (void)
 */
static void test_pictures(int what) {
    Buf b    = {0};
    int news = 0;
    make_file(&b, what, 50);
    MediaPlayer* p = player(buf_str(&b), &news);
    MediaState s;
    CHECK(await(p, 'r', 2000, &s) && s.time == 0 && !s.ended && s.w == 320);
    f64 next;
    MediaFrame* f = media_player_frame(p, &next);
    CHECK(f && f->s->px[0] == 0 && next == INFINITY);
    media_frame_unref(f);
    const int idle = decoded;
    usleep(100000);
    CHECK(decoded == idle);
    const f64 from = now_ms();
    media_player_play(p, true);
    int shown = 0;
    u32 last  = 0;
    while (now_ms() - from < 400) {
        f = media_player_frame(p, &next);
        if (f) {
            CHECK(f->s->px[0] >= last);
            shown += f->s->px[0] != last;
            last = f->s->px[0];
        }
        media_frame_unref(f);
        usleep(4000);
    }
    media_player_state(p, &s);
    CHECK(s.time > 0.2 && s.time < 0.45 && shown >= 4);
    media_player_play(p, false);
    media_player_state(p, &s);
    const f64 stood = s.time;
    usleep(50000);
    media_player_state(p, &s);
    CHECK(fabs(s.time - stood) < 0.02);
    media_player_seek(p, 1.5);
    CHECK(await(p, 'r', 2000, &s) && s.time == 1.5);
    f = media_player_frame(p, &next);
    if (f && f->s->px[0] != 37)
        printf("  picture %u\n", f->s->px[0]);
    CHECK(f && f->s->px[0] == 37);
    media_frame_unref(f);
    media_player_view(p, false, 0, 0);
    usleep(20000);
    media_player_rate(p, 2, true);
    media_player_play(p, true);
    CHECK(await(p, 'e', 1500, &s));
    if (fabs(s.time - 2) >= 0.001 || news <= 1)
        printf("  %.4f s, news %d\n", s.time, news);
    CHECK(fabs(s.time - 2) < 0.001 && !s.failed && news > 1);
    media_player_free(p);
    buf_free(&b);
}

/**
 * A decoder that holds pictures back still gets ready and plays to the end.
 * @param n (int) pictures in the file
 * @return (void)
 */
static void test_held(int n) {
    static MediaPlatform late;
    Buf b      = {0};
    int news   = 0;
    late       = fake;
    late.holds = true;
    fake_holds = 9;
    media_set_platform(&late);
    make_file(&b, MAKE_MP4, n);
    MediaPlayer* p = player(buf_str(&b), &news);
    MediaState s;
    CHECK(await(p, 'r', 2000, &s));
    media_player_play(p, true);
    CHECK(await(p, 'e', 4000, &s) && !s.failed);
    f64 next;
    MediaFrame* f = media_player_frame(p, &next);
    CHECK(f && f->s->px[0] == (u32)n - 1);
    media_frame_unref(f);
    media_player_free(p);
    buf_free(&b);
    fake_holds = 0;
    media_set_platform(&fake);
}

/**
 * Sound alone: the time follows the output.
 * @return (void)
 */
static void test_sound(void) {
    Buf b    = {0};
    int news = 0;
    make_file(&b, MAKE_WAV, 40);
    MediaPlayer* p = player(buf_str(&b), &news);
    MediaState s;
    CHECK(await(p, 'r', 2000, &s));
    const f64 from = now_ms();
    media_player_play(p, true);
    CHECK(await(p, 'e', 3000, &s));
    const f64 took = now_ms() - from;
    printf("  0.853 s of sound took %.0f ms\n", took);
    CHECK(took > 780 && took < 1300 && s.audible == false);
    media_player_free(p);
    f32* pcm;
    int rate, channels;
    const i64 n = media_decode_audio(buf_str(&b), &pcm, &rate, &channels);
    CHECK(n == 40960 && rate == 48000 && channels == 2);
    if (n > 100)
        CHECK(fabsf(pcm[200] - (f32)(sin(100 * 0.05) * 12000 / 32768)) < 1e-3f);
    free(pcm);
    buf_free(&b);
}

/**
 * A player that ran out of bytes goes on when there are more, at any number of pictures a second.
 * @param fps (int)
 * @return (void)
 */
static void test_waiting(int fps) {
    Buf b    = {0};
    int news = 0;
    make_file(&b, MAKE_FRAG, 2 * fps);
    const ptrdiff_t clock = str_find(buf_str(&b), S("mdhd")) + 16;
    CHECK(be(b.p + clock, 4) == 25);
    b.p[clock + 3]    = (char)fps;
    MediaBuffer* m    = media_buffer_new();
    MediaAppend how   = {.to = INFINITY};
    const size_t part = b.n * 3 / 10;
    media_buffer_append(m, str_n(b.p, part), &how);
    MediaPlayer* p = media_player_new(media_buffer_feed(&m, 1), count, &news);
    media_player_play(p, true);
    MediaState s;
    f64 t = now_ms();
    do
        media_player_state(p, &s);
    while (!s.waiting && now_ms() - t < 2500 && !usleep(5000));
    CHECK(s.waiting && s.time > 0.2 && s.time < 0.7);
    media_buffer_append(m, str_n(b.p + part, b.n - part), &how);
    media_buffer_ended(m, true);
    media_player_fed(p);
    CHECK(await(p, 'e', 3000, &s));
    CHECK(fabs(s.time - 2) < 0.05);
    media_player_free(p);
    media_buffer_unref(m);
    buf_free(&b);
}

/**
 * Another quality that takes the place of all that was buffered, in the middle of a group of
 * pictures, is decoded from its key frame on and with a decoder of its own.
 * @return (void)
 */
static void test_quality(void) {
    Buf b    = {0};
    int news = 0;
    make_file(&b, MAKE_FRAG, 50);
    MediaBuffer* m  = media_buffer_new();
    MediaAppend how = {.to = INFINITY};
    media_buffer_append(m, buf_str(&b), &how);
    media_buffer_ended(m, true);
    MediaPlayer* p = media_player_new(media_buffer_feed(&m, 1), count, &news);
    MediaState s;
    CHECK(await(p, 'r', 2000, &s) && s.w == 320);
    usleep(50000);
    const ptrdiff_t size = str_find(buf_str(&b), S("avc1\0\0\0\0\0\0\0\1")) + 28;
    CHECK(be(b.p + size, 2) == 320);
    b.p[size] = 2;
    astray    = 0;
    media_buffer_reset(m);
    media_buffer_remove(m, 0, 10);
    media_buffer_append(m, buf_str(&b), &how);
    media_player_fed(p);
    media_player_play(p, true);
    CHECK(await(p, 'e', 4000, &s) && !s.failed && fabs(s.time - 2) < 0.05);
    f64 next;
    MediaFrame* f = media_player_frame(p, &next);
    CHECK(f && f->w == 576 && !astray);
    media_frame_unref(f);
    media_player_free(p);
    media_buffer_unref(m);
    buf_free(&b);
}

/**
 * Sound played faster has the same pitch: its waves cross zero as often in a second as before.
 * @return (void)
 */
static void test_stretch(void) {
    Stretch s = {0};
    stretch_init(&s, 48000, 1);
    const size_t needs = stretch_needs(&s), gives = stretch_gives(&s);
    f32 *in = xcalloc(480000, sizeof *in), *out = xcalloc(480000, sizeof *out);
    for (int i = 0; i < 480000; i++)
        in[i] = (f32)sin(i * 2 * M_PI * 440 / 48000);
    size_t at = 0, n = 0;
    while (at + needs < 480000 && n + gives < 480000) {
        at += stretch_run(&s, in + at, 2, out + n);
        n += gives;
    }
    int crossed = 0;
    for (size_t i = 1; i < n; i++)
        crossed += (out[i] >= 0) != (out[i - 1] >= 0);
    const f64 hz = crossed / 2.0 / ((f64)n / 48000);
    printf("  at double speed 440 Hz sounds as %.1f Hz, %.2f s became %.2f s\n", hz,
           (f64)at / 48000, (f64)n / 48000);
    CHECK(fabs(hz - 440) < 6 && fabs((f64)at / (f64)n - 2) < 0.05);
    stretch_free(&s);
    free(in);
    free(out);
}

/**
 * Compare a decoded file with raw samples (f32, interleaved) that another decoder made of it.
 * @param path (const char*)
 * @param raw (const char*)
 * @return (int)
 */
static int compare(const char* path, const char* raw) {
    Buf a = {0}, b = {0};
    f32* pcm = NULL;
    int rate, channels;
    if (!file_read(path, &a) || !file_read(raw, &b))
        return 1;
    const f64 t   = cpu_ms();
    const i64 n   = media_decode_audio(buf_str(&a), &pcm, &rate, &channels);
    const f64 ms  = cpu_ms() - t;
    const f32* r  = (const f32*)(const void*)b.p;
    const i64 all = MIN(n * channels, (i64)(b.n / 4));
    f64 worst = 0, sum = 0, power = 0;
    for (i64 i = 0; i < all; i++) {
        const f64 d = fabs((f64)pcm[i] - r[i]);
        worst       = fmax(worst, d);
        sum += d * d;
        power += (f64)r[i] * r[i];
    }
    printf(
        "  %lld frames at %d Hz, %d channels (%zu), %.0f ms; worst %.6f, signal to noise %.1f dB\n",
        (long long)n, rate, channels, b.n / 4 / (size_t)MAX(channels, 1), ms, worst,
        10 * log10(power / fmax(sum, 1e-30)));
    CHECK(n > 0 && power / fmax(sum, 1e-30) > 1e4);
    free(pcm);
    buf_free(&a);
    buf_free(&b);
    TEST_DONE();
}

/**
 * A source whose first picture comes a little late plays from there; a hole further on is waited
 * for.
 * @param offset (f64) seconds that all of it is late
 * @param late (int) pictures between decoding and showing one
 * @return (void)
 */
static void test_late_start(f64 offset, int late) {
    Buf b    = {0};
    int news = 0;
    mk_late  = late;
    make_file(&b, MAKE_FRAG, 50);
    mk_late         = 0;
    MediaBuffer* m  = media_buffer_new();
    MediaAppend how = {.to = INFINITY, .offset = offset};
    media_buffer_append(m, buf_str(&b), &how);
    media_buffer_remove(m, 1.4, 2);
    MediaPlayer* p = media_player_new(media_buffer_feed(&m, 1), count, &news);
    MediaState s;
    CHECK(await(p, 'r', 2000, &s) && s.time == 0);
    media_player_play(p, true);
    const f64 t = now_ms();
    do
        media_player_state(p, &s);
    while (!s.waiting && now_ms() - t < 4000 && !usleep(5000));
    CHECK(s.waiting && s.time > 0.9 && s.time < 1.6);
    media_player_free(p);
    media_buffer_unref(m);
    buf_free(&b);
}

/**
 * Making room removes whole groups of pictures and never the one that holds the time asked for.
 * @return (void)
 */
static void test_evict(void) {
    Buf b = {0};
    make_file(&b, MAKE_FRAG, 50);
    MediaBuffer* m  = media_buffer_new();
    MediaAppend how = {.to = INFINITY};
    media_buffer_append(m, buf_str(&b), &how);
    MediaSpans have = {0};
    media_buffer_evict(m, 0.5);
    media_buffer_spans(m, &have);
    CHECK(have.n == 1 && fabs(have.p[0].from - 0.4) < 0.01 && fabs(have.p[0].to - 2) < 0.05);
    media_buffer_evict(m, 0.1);
    media_buffer_spans(m, &have);
    CHECK(have.n == 1 && fabs(have.p[0].from - 0.4) < 0.01);
    vec_free(&have);
    media_buffer_unref(m);
    buf_free(&b);
}

/**
 * Fill with one value.
 * @param ud (void*) f32*
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void steady(void* ud, f32* out, int n) {
    for (int i = 0; i < n; i++)
        out[i] = *(f32*)ud;
}

/**
 * Check that a player which goes late does not cut off the one that took its place in a mixer.
 * @return (void)
 */
static void test_tap(void) {
    f32 one = .25f, two = .5f, l[128], r[128];
    f32* const out[2] = {l, r};
    MediaTap* t       = media_tap_new(48000);
    CHECK(!media_tap_read(t, out, 128));
    tap_join(t, 48000, 1, steady, &one);
    tap_join(t, 48000, 1, steady, &two);
    tap_join(t, 0, 0, NULL, &one);
    CHECK(media_tap_read(t, out, 128) == 1 && l[127] == .5f && r[127] == .5f);
    media_tap_block(t, true);
    CHECK(media_tap_read(t, out, 128) == 1 && l[127] == 0);
    tap_join(t, 0, 0, NULL, &two);
    CHECK(!media_tap_read(t, out, 128));
    media_tap_unref(t);
}

/**
 * Run the tests, or compare a file with samples.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    if (argc == 3)
        return compare(argv[1], argv[2]);
    media_set_platform(&fake);
    media_set_silent(true);
    test_stretch();
    test_tap();
    test_sound();
    test_pictures(MAKE_MP4);
    test_pictures(MAKE_FRAG);
    test_evict();
    test_pictures(MAKE_MKV);
    test_waiting(25);
    test_waiting(30);
    test_waiting(60);
    test_quality();
    test_held(50);
    test_held(5);
    test_late_start(0.5, 0);
    test_late_start(0, 3);
    for (int i = 0; i < 400 && (decoders || frames); i++)
        usleep(5000);
    CHECK(!decoders && !frames);
    TEST_DONE();
}
