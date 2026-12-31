#include "../../src/image/imgutil.h"
#include "../../src/shell/shell.h"
#include "../image/vp8_samples.h"
#include "../media/make.h"
#include "../test.h"
#include "media.h"

/**
 * Append the pictures of an IVF file of VP8 as WebM, 40 ms each.
 * @param out (Buf*)
 * @param ivf (Str)
 * @return (void)
 */
static void vp8_webm(Buf* out, Str ivf) {
    Buf head = {0}, seg = {0}, t = {0}, e = {0}, v = {0};
    mk_text(&head, 0x4282, S("webm"));
    mk_el(out, 0x1A45DFA3, &head);
    mk_num(&t, 0x2AD7B1, 1000000);
    mk_el(&seg, 0x1549A966, &t);
    mk_num(&e, 0xD7, 1);
    mk_num(&e, 0x83, 1);
    mk_text(&e, 0x86, S("V_VP8"));
    mk_num(&v, 0xB0, rd16le((const u8*)ivf.p + 12));
    mk_num(&v, 0xBA, rd16le((const u8*)ivf.p + 14));
    mk_el(&e, 0xE0, &v);
    mk_el(&t, 0xAE, &e);
    mk_el(&seg, 0x1654AE6B, &t);
    mk_num(&t, 0xE7, 0);
    size_t at = 32;
    for (u64 i = 0; at + 12 <= ivf.n; i++) {
        const size_t n = rd32le((const u8*)ivf.p + at);
        if (n > ivf.n - at - 12)
            break;
        buf_putc(&e, (char)0x81);
        mk_be(&e, i * 40, 2);
        buf_putc(&e, (char)(ivf.p[at + 12] & 1 ? 0 : 0x80));
        buf_put(&e, ivf.p + at + 12, n);
        mk_el(&t, 0xA3, &e);
        at += 12 + n;
    }
    mk_el(&seg, 0x1F43B675, &t);
    mk_el(out, 0x18538067, &seg);
}

/**
 * Read the header of a file that is there whole and make a player for it.
 * @param b (Buf*)
 * @return (MediaPlayer*)
 */
static MediaPlayer* open_bytes(Buf* b) {
    MediaFile* f = media_file_new(NULL, NULL);
    media_file_size(f, b->n, true);
    media_file_put(f, 0, buf_str(b));
    MediaDemuxer* d = media_demux_new(media_file_reader(f));
    MediaPlayer* p  = NULL;
    if (media_demux_header(d) == MEDIA_OK) {
        p = media_player_new(media_file_feed(f, d), NULL, NULL);
        media_player_length(p, media_demux_duration(d));
    } else
        media_demux_free(d);
    media_file_unref(f);
    return p;
}

/**
 * Wait until a player is ready or over.
 * @param p (MediaPlayer*)
 * @param over (bool)
 * @param s (MediaState*)
 * @return (bool)
 */
static bool await(MediaPlayer* p, bool over, MediaState* s) {
    f64 next;
    for (int i = 0; i < 4000; i++) {
        media_player_state(p, s);
        media_frame_unref(media_player_frame(p, &next));
        if (s->failed || (over ? s->ended : s->ready && !s->seeking))
            return !s->failed;
        os_sleep(4);
    }
    return false;
}

/**
 * VP8 plays through the platform decoder of this system.
 * @return (void)
 */
static void test_vp8(void) {
    CHECK(media_can(CODEC_VP8) && media_can(CODEC_AV1) && media_can(CODEC_VORBIS) &&
          media_can(CODEC_PCM) && !media_can(CODEC_NONE));
    for (size_t i = 0; i < ARRAY_LEN(vp8_samples); i++) {
        Buf b = {0};
        vp8_webm(&b, str_n((const char*)vp8_samples[i].data, vp8_samples[i].n));
        MediaPlayer* p = open_bytes(&b);
        MediaState s   = {0};
        CHECK(p && await(p, false, &s));
        if (p) {
            media_player_play(p, true);
            CHECK(await(p, true, &s) && s.shown > 1 && s.w > 0 && s.h > 0);
            media_player_free(p);
        }
        buf_free(&b);
    }
}

/**
 * Fill a buffer with silence.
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
 * VP9 is claimed only when VA-API has it; otherwise the decoder is refused.
 * @return (void)
 */
static void test_vp9(void) {
    const MediaPlatform* m = media_platform();
    MediaFormat* f         = media_format_new(MEDIA_VIDEO, CODEC_VP9);
    f->w                   = 64;
    f->h                   = 64;
    void* d                = m->video_open(f, NULL, NULL);
    CHECK(media_can(CODEC_VP9) == (d != NULL));
    if (d)
        m->video_close(d);
    media_format_unref(f);
}

/**
 * A sink can be opened, or the player still runs with a silent one.
 * @return (void)
 */
static void test_sink(void) {
    const MediaPlatform* m = media_platform();
    CHECK(m->video_open && m->sink_open);
    f64 latency = 20;
    void* sink  = m->sink_open(48000, 2, hush, NULL, &latency);
    if (sink)
        m->sink_close(sink);
}

/**
 * Play a file to its end.
 * @param path (const char*)
 * @return (void)
 */
static void play_file(const char* path) {
    Buf b = {0};
    CHECK(file_read(path, &b));
    MediaPlayer* p = b.n ? open_bytes(&b) : NULL;
    MediaState s   = {0};
    CHECK(p && await(p, false, &s));
    if (p) {
        media_player_play(p, true);
        CHECK(await(p, true, &s) && !s.failed);
        CHECK(s.shown > 0 && s.w > 0 && s.h > 0);
        media_player_free(p);
    }
    buf_free(&b);
}

/**
 * Run the tests of playback on this system.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    plat_media_init();
    media_set_silent(true);
    CHECK(!media_absent);
    test_vp8();
    test_vp9();
    test_sink();
    for (int i = 1; i < argc; i++)
        play_file(argv[i]);
    TEST_DONE();
}
