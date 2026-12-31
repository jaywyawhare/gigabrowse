#include "../../src/shell/shell.h"
#include "../test.h"
#include "media.h"

/**
 * Decode some packets of silence and count the frames that come out.
 * @param codec (MediaCodec) at 44100 Hz, mono
 * @param config (Str)
 * @param packet (Str)
 * @param n (int) packets
 * @return (int) frames, -1 when the decoder does not open or refuses a packet
 */
static int silence(MediaCodec codec, Str config, Str packet, int n) {
    MediaFormat* f = media_format_new(MEDIA_AUDIO, codec);
    f->rate        = 44100;
    f->channels    = 1;
    buf_puts(&f->config, config);
    void* dec = media_platform()->audio_open(f);
    static f32 out[1 << 16];
    int all = dec ? 0 : -1;
    for (int i = 0; dec && all >= 0 && i < n; i++) {
        const int got = media_platform()->audio_decode(dec, packet, out, (int)ARRAY_LEN(out));
        for (int k = 0; k < got; k++)
            CHECK(fabsf(out[k]) < .01f);
        all = got < 0 ? -1 : all + got;
    }
    if (dec)
        media_platform()->audio_close(dec);
    media_format_unref(f);
    return all;
}

/**
 * MP3 frames of silence come out as samples.
 * @return (void)
 */
static void test_mp3(void) {
    static char frame[417] = {(char)0xFF, (char)0xFB, (char)0x90, (char)0xC0};
    CHECK(media_can(CODEC_MP3));
    if (media_can(CODEC_MP3))
        CHECK(silence(CODEC_MP3, S(""), str_n(frame, sizeof frame), 12) >= 8 * 1152);
}

/**
 * FLAC opens with its STREAMINFO, and a block of one constant sample comes out.
 * @return (void)
 */
static void test_flac(void) {
    static const u8 info[34] = {0x10, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0x0A, 0xC4, 0x40, 0xF0};
    u8 frame[11]             = {0xFF, 0xF8, 0xC9, 0x08, 0};
    u8 crc8                  = 0;
    u16 crc16                = 0;
    if (!media_can(CODEC_FLAC)) {
        printf("  no FLAC decoder in this system: not checked\n");
        return;
    }
    for (int i = 0; i < 5; i++) {
        crc8 ^= frame[i];
        for (int b = 0; b < 8; b++)
            crc8 = (u8)(crc8 << 1 ^ (crc8 & 128 ? 7 : 0));
    }
    frame[5] = crc8;
    for (int i = 0; i < 9; i++) {
        crc16 ^= (u16)(frame[i] << 8);
        for (int b = 0; b < 8; b++)
            crc16 = (u16)(crc16 << 1 ^ (crc16 & 0x8000 ? 0x8005 : 0));
    }
    frame[9]  = (u8)(crc16 >> 8);
    frame[10] = (u8)crc16;
    CHECK(silence(CODEC_FLAC, str_n((const char*)info, sizeof info),
                  str_n((const char*)frame, sizeof frame), 8) >= 4 * 4096);
}

/**
 * Windows has a platform for media, with the decoders that are ours in any case.
 * @return (int)
 */
int main(void) {
    plat_media_init();
    CHECK(!media_absent);
    CHECK(media_platform()->video_open && media_platform()->sink_open);
    CHECK(media_platform()->holds);
    CHECK(media_can(CODEC_VP8) && media_can(CODEC_AV1));
    CHECK(media_can_play(S("video/webm; codecs=\"vp8\""), false) == 2);
    test_mp3();
    test_flac();
    TEST_DONE();
}
