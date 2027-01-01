#include "../../src/image/imgutil.h"
#include "../../src/shell/media_nal.h"
#include "../../src/shell/shell.h"
#include "../image/vp8_samples.h"
#include "../media/h264_samples.h"
#include "../media/hevc_samples.h"
#include "../media/make.h"
#include "../test.h"
#include "audio.h"
#include "media.h"
#include <math.h>
#include <stdatomic.h>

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
    MediaFile* f;
    MediaDemuxer* d = demux_bytes(buf_str(b), &f);
    MediaPlayer* p  = NULL;
    if (d) {
        p = media_player_new(media_file_feed(f, d), NULL, NULL);
        media_player_length(p, media_demux_duration(d));
    }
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

typedef struct Seen {
    const u32* sums;
    int n, got, wrong;
} Seen;

/**
 * Compare a decoded picture with the one ffmpeg's decoder gave for its time.
 * @param ud (void*) Seen
 * @param f (MediaFrame*)
 * @return (void)
 */
static void compare(void* ud, MediaFrame* f) {
    Seen* seen  = ud;
    const int i = f ? (int)lround(f->pts * 30) : -1;
    u32 sum     = 2166136261u;
    for (int y = 0; f && y < f->s->h; y++)
        for (int x = 0; x < f->s->w; x++)
            sum = (sum ^ f->s->px[y * f->s->stride + x]) * 16777619u;
    seen->got++;
    seen->wrong += i < 0 || i >= seen->n || f->s->w != 98 || f->s->h != 66 || sum != seen->sums[i];
    media_frame_unref(f);
}

/**
 * VA-API pictures are those of the reference decoder, from the start and after a seek.
 * @param codec (MediaCodec)
 * @param bytes (Str) of pictures shown 98x66 out of larger coded ones
 * @param sums (const u32*) of the pictures in the order they are shown
 * @param n (int)
 * @return (void)
 */
static void test_coded(MediaCodec codec, Str bytes, const u32* sums, int n) {
    if (!media_can(codec))
        return;
    const MediaPlatform* m = media_platform();
    Seen seen              = {sums, n, 0, 0};
    void* dec              = NULL;
    for (int key = 0; key < 2; key++) {
        MediaFile* f;
        MediaDemuxer* d = demux_bytes(bytes, &f);
        CHECK(d);
        if (d && !dec)
            dec = m->video_open(media_demux_track(d, 0), compare, &seen);
        CHECK(dec);
        int failed    = 0;
        MediaPacket p = {0};
        for (int keys = 0; d && dec && media_demux_next(d, &p) == MEDIA_OK; media_packet_free(&p)) {
            keys += p.key;
            if (keys > key)
                failed += !m->video_decode(dec, &p, true);
        }
        CHECK(key ? failed <= 3 : !failed && seen.got == n);
        if (dec)
            m->video_wait(dec);
        media_demux_free(d);
        media_file_unref(f);
    }
    CHECK(seen.got >= n && !seen.wrong);
    if (dec)
        m->video_close(dec);
}

/**
 * A NAL of 256 to 511 bytes has a length that looks like a start code, and is read as a length.
 * @return (void)
 */
static void test_nal_length(void) {
    Buf b = {0};
    buf_put(&b, "\0\0\1\x2c", 4);
    for (int i = 0; i < 300; i++)
        buf_putc(&b, 'e');
    size_t at = 0;
    Str nal;
    CHECK(media_next_nal(buf_str(&b), &at, 4, &nal) && nal.n == 300 && at == b.n);
    buf_free(&b);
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

typedef struct Heard {
    AudioGraph* g;
    f32 rest[2][AUDIO_BLOCK];
    int left;
    atomic_int over;
} Heard;

static const MediaPlatform* g_desk;
static MediaPlatform g_tap;
static void (*g_pull)(void* ud, f32* out, int n);
static void* g_pull_ud;
static f32 g_peak;
static int g_opens;

/**
 * Pass a block to the sink and keep its loudest sample.
 * @param ud (void*)
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void tap_pull(void* ud, f32* out, int n) {
    UNUSED(ud);
    g_pull(g_pull_ud, out, n);
    for (int i = 0; i < n * 2; i++)
        g_peak = MAX(g_peak, fabsf(out[i]));
}

/**
 * MediaPlatform.sink_open: the system's sink, with what it pulls kept.
 * @param rate (int)
 * @param channels (int)
 * @param pull (void (*)(void* ud, f32* out, int n))
 * @param ud (void*)
 * @param latency (f64*)
 * @return (void*)
 */
static void* tap_open(int rate, int channels, void (*pull)(void* ud, f32* out, int n), void* ud,
                      f64* latency) {
    g_pull    = pull;
    g_pull_ud = ud;
    g_opens++;
    return g_desk->sink_open(rate, channels, tap_pull, ud, latency);
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void tap_close(void* sink) { g_desk->sink_close(sink); }

/**
 * MediaMixer.render: blocks of the graph, cut to what the sink asks for.
 * @param ud (void*) Heard
 * @param out (f32*)
 * @param n (int)
 * @return (void)
 */
static void mix_render(void* ud, f32* out, int n) {
    Heard* h             = ud;
    f32* const planar[2] = {h->rest[0], h->rest[1]};
    for (int i = 0; i < n;) {
        if (!h->left) {
            audio_graph_render(h->g, planar);
            h->left = AUDIO_BLOCK;
        }
        const int part = MIN(n - i, h->left), from = AUDIO_BLOCK - h->left;
        for (int k = 0; k < 2 * part; k++)
            out[2 * i + k] = h->rest[k & 1][from + k / 2];
        h->left -= part;
        i += part;
    }
}

/**
 * MediaMixer.idle.
 * @param ud (void*) Heard
 * @return (bool)
 */
static bool mix_idle(void* ud) { return audio_graph_idle(((Heard*)ud)->g); }

/**
 * MediaMixer.state.
 * @param ud (void*)
 * @param on (bool)
 * @return (void)
 */
static void mix_state(void* ud, bool on) {
    UNUSED(ud);
    UNUSED(on);
}

/**
 * MediaMixer.over.
 * @param ud (void*) Heard
 * @return (void)
 */
static void mix_over(void* ud) { atomic_store(&((Heard*)ud)->over, 1); }

/**
 * An oscillator of the graph is pulled by the sink of this system.
 * @return (void)
 */
static void test_graph(void) {
    Heard h      = {0};
    AudioNode* o = NULL;
    MediaOut* out;
    h.g = audio_graph_new(48000, 2, (AudioOwner){0});
    o   = audio_node_new(h.g, &(AudioSpec){.kind = AUDIO_OSCILLATOR, .outputs = 1, .channels = 2});
    audio_connect(o, 0, audio_graph_out(h.g), 0);
    audio_start(o, 0, 0, -1);
    g_desk           = media_platform();
    g_tap            = *g_desk;
    g_tap.sink_open  = tap_open;
    g_tap.sink_close = tap_close;
    g_peak           = 0;
    g_opens          = 0;
    media_set_platform(&g_tap);
    media_set_silent(false);
    out = media_out_new(&(MediaMixer){&h, 48000, 2, mix_render, mix_idle, mix_state, mix_over}, 20);
    CHECK(out);
    if (out) {
        media_out_run(out, true);
        for (int i = 0; i < 100 && g_peak < 0.1f; i++)
            os_sleep(10);
        media_out_free(out);
        for (int i = 0; i < 200 && !atomic_load(&h.over); i++)
            os_sleep(10);
    }
    media_set_platform(g_desk);
    media_set_silent(true);
    CHECK(g_opens > 0 && g_peak > 0.1f);
    audio_graph_unref(h.g);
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
    test_nal_length();
    test_vp9();
    test_coded(CODEC_H264, str_n((const char*)h264_data, sizeof h264_data), h264_sums,
               ARRAY_LEN(h264_sums));
    test_coded(CODEC_HEVC, str_n((const char*)hevc8_data, sizeof hevc8_data), hevc8_sums,
               ARRAY_LEN(hevc8_sums));
    test_coded(CODEC_HEVC, str_n((const char*)hevc10_data, sizeof hevc10_data), hevc10_sums,
               ARRAY_LEN(hevc10_sums));
    test_sink();
    test_graph();
    for (int i = 1; i < argc; i++)
        play_file(argv[i]);
    TEST_DONE();
}
