#include "h264.h"

static const int aac_rates[16] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                  22050, 16000, 12000, 11025, 8000,  7350};

bool media_absent;

/**
 * Read an AudioSpecificConfig; false when it is damaged.
 * @param asc (Str)
 * @param rate (int*) of the output, SBR included when it says so
 * @param channels (int*)
 * @param frames (int*)
 * @return (bool)
 */
bool aac_config(Str asc, int* rate, int* channels, int* frames) {
    Bits b     = {(const u8*)asc.p, asc.n, 0};
    u32 object = bits_get(&b, 5);
    if (object == 31)
        object = 32 + bits_get(&b, 6);
    u32 index = bits_get(&b, 4);
    int r     = index == 15 ? (int)bits_get(&b, 24) : aac_rates[index];
    int ch    = (int)bits_get(&b, 4);
    if (object == 5 || object == 29) {
        index = bits_get(&b, 4);
        r     = index == 15 ? (int)bits_get(&b, 24) : aac_rates[index];
    }
    if (asc.n < 2 || r < 4000 || r > 192000 || ch > 7)
        return false;
    *rate     = r;
    *channels = ch == 7 ? 8 : ch ? ch : 2;
    *frames   = object == 5 || object == 29 ? 2048 : 1024;
    return true;
}

/**
 * Read the header of an ADTS frame.
 * @param p (const u8*) 7 bytes
 * @param out (AdtsHead*)
 * @return (bool)
 */
bool adts_parse(const u8* p, AdtsHead* out) {
    if (p[0] != 0xFF || (p[1] & 0xF6) != 0xF0)
        return false;
    const int index = p[2] >> 2 & 15, ch = (p[2] & 1) << 2 | p[3] >> 6, type = p[2] >> 6;
    *out        = (AdtsHead){.size     = (p[3] & 3) << 11 | p[4] << 3 | p[5] >> 5,
                             .header   = p[1] & 1 ? 7 : 9,
                             .rate     = aac_rates[index],
                             .channels = ch == 7 ? 8
                                         : ch    ? ch
                                                 : 2,
                             .samples  = 1024 * ((p[6] & 3) + 1)};
    out->asc[0] = (u8)((type + 1) << 3 | index >> 1);
    out->asc[1] = (u8)((index & 1) << 7 | ch << 3);
    return out->rate && out->size > out->header;
}

/**
 * Read the header of an MPEG audio frame.
 * @param p (const u8*) 4 bytes
 * @param out (Mp3Head*)
 * @return (bool)
 */
bool mp3_parse(const u8* p, Mp3Head* out) {
    static const u16 kbits[2][3][15] = {
        {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
         {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
         {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}},
        {{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
         {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
         {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}}};
    static const int rates[3] = {44100, 48000, 32000};
    const int version = p[1] >> 3 & 3, layer = 4 - (p[1] >> 1 & 3), rate = p[2] >> 2 & 3,
              bits = p[2] >> 4, pad = p[2] >> 1 & 1;
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0 || version == 1 || layer == 4 || rate == 3 ||
        bits == 0 || bits == 15)
        return false;
    const int low = version != 3;
    out->rate     = rates[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    out->version  = version;
    out->channels = p[3] >> 6 == 3 ? 1 : 2;
    out->bitrate  = kbits[low][layer - 1][bits] * 1000;
    out->samples  = layer == 1 ? 384 : layer == 3 && low ? 576 : 1152;
    out->size     = layer == 1 ? (12 * out->bitrate / out->rate + pad) * 4
                               : out->samples / 8 * out->bitrate / out->rate + pad;
    return out->size > 4;
}

/**
 * Return how many samples at 48 kHz an Opus packet holds; 0 when it is damaged.
 * @param p (Str)
 * @return (int)
 */
int opus_packet_samples(Str p) {
    static const u16 silk[4] = {480, 960, 1920, 2880};
    if (!p.n)
        return 0;
    const u8 toc = (u8)p.p[0];
    const int c  = toc >> 3;
    const int n  = c < 12 ? silk[c & 3] : c < 16 ? 480 << (c & 1) : 120 << (c & 3);
    const int k  = (toc & 3) == 0 ? 1 : (toc & 3) < 3 ? 2 : p.n > 1 ? p.p[1] & 63 : 0;
    return n * k <= 5760 ? n * k : 0;
}

/**
 * Read the size of the pictures from an H.264 sequence parameter set.
 * @param sps (Str) with its header byte
 * @param w (int*)
 * @param h (int*)
 * @return (bool)
 */
bool h264_size(Str sps, int* w, int* h) {
    H264Sps s;
    if (!h264_sps(sps, &s))
        return false;
    *w = (int)(s.mb_w * 16 - s.crop[0] - s.crop[1]);
    *h = (int)(s.mb_h * 16 - s.crop[2] - s.crop[3]);
    return true;
}

/**
 * Find the next NAL unit of an Annex B stream at or after *at, which moves behind it.
 * @param s (Str)
 * @param at (size_t*)
 * @param out (Str*)
 * @return (bool)
 */
static bool next_nal(Str s, size_t* at, Str* out) {
    size_t i = *at;
    while (i + 3 <= s.n && !(s.p[i] == 0 && s.p[i + 1] == 0 && s.p[i + 2] == 1))
        i++;
    if (i + 3 >= s.n)
        return false;
    size_t from = i + 3, to = from;
    while (to + 3 <= s.n && !(s.p[to] == 0 && s.p[to + 1] == 0 && (u8)s.p[to + 2] <= 1))
        to++;
    if (to + 3 > s.n)
        to = s.n;
    *at  = to;
    *out = str_n(s.p + from, to - from);
    return true;
}

/**
 * Turn an Annex B access unit into length-prefixed units, without parameter sets and delimiters.
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
void annexb_to_lengths(Str in, Buf* out) {
    size_t at = 0;
    Str u;
    while (next_nal(in, &at, &u)) {
        const int type = u.n ? u.p[0] & 31 : 0;
        if (!u.n || type == 7 || type == 8 || type == 9)
            continue;
        const u8 n[4] = {(u8)(u.n >> 24), (u8)(u.n >> 16), (u8)(u.n >> 8), (u8)u.n};
        buf_put(out, n, 4);
        buf_puts(out, u);
    }
}

/**
 * Make an avcC record of the first parameter sets in an Annex B stream; false when they are not
 * there.
 * @param in (Str)
 * @param avcc (Buf*)
 * @param w (int*)
 * @param h (int*)
 * @return (bool)
 */
bool h264_config(Str in, Buf* avcc, int* w, int* h) {
    Str u, sps = {0}, pps = {0};
    for (size_t at = 0; (!sps.n || !pps.n) && next_nal(in, &at, &u);) {
        if (u.n > 3 && (u.p[0] & 31) == 7 && !sps.n)
            sps = u;
        else if (u.n && (u.p[0] & 31) == 8 && !pps.n)
            pps = u;
    }
    if (!sps.n || !pps.n || sps.n > 65535 || pps.n > 65535 || !h264_size(sps, w, h))
        return false;
    const u8 head[] = {1,    (u8)sps.p[1], (u8)sps.p[2],     (u8)sps.p[3],
                       0xFF, 0xE1,         (u8)(sps.n >> 8), (u8)sps.n};
    avcc->n         = 0;
    buf_put(avcc, head, sizeof head);
    buf_puts(avcc, sps);
    const u8 mid[] = {1, (u8)(pps.n >> 8), (u8)pps.n};
    buf_put(avcc, mid, sizeof mid);
    buf_puts(avcc, pps);
    return true;
}

/**
 * Name the codec behind an entry of the codecs parameter; CODEC_NONE when it is not played.
 * @param s (Str)
 * @return (MediaCodec)
 */
static MediaCodec codec_named(Str s) {
    static const struct {
        const char* start;
        u8 codec;
    } known[] = {{"avc1.", CODEC_H264},  {"avc3.", CODEC_H264},  {"hvc1.", CODEC_HEVC},
                 {"hev1.", CODEC_HEVC},  {"vp09.", CODEC_VP9},   {"vp9", CODEC_VP9},
                 {"vp08.", CODEC_VP8},   {"vp8", CODEC_VP8},     {"mp4a.40", CODEC_AAC},
                 {"mp4a.67", CODEC_AAC}, {"mp4a.69", CODEC_MP3}, {"mp4a.6B", CODEC_MP3},
                 {"mp3", CODEC_MP3},     {"opus", CODEC_OPUS},   {"Opus", CODEC_OPUS},
                 {"flac", CODEC_FLAC},   {"fLaC", CODEC_FLAC},   {"vorbis", CODEC_VORBIS},
                 {"1", CODEC_PCM}};

    for (size_t i = 0; i < ARRAY_LEN(known); i++)
        if (str_starts(s, str_c(known[i].start)))
            return known[i].codec;
    return CODEC_NONE;
}

/**
 * Tell whether a container takes a codec, as pages are told.
 * @param sub (Str) subtype
 * @param c (MediaCodec)
 * @param for_source (bool)
 * @return (bool)
 */
static bool fits(Str sub, MediaCodec c, bool for_source) {
    const bool webm = str_ieq(sub, S("webm")), ogg = str_ieq(sub, S("ogg"));
    if (webm)
        return c == CODEC_VP9 || c == CODEC_VP8 || c == CODEC_OPUS ||
               (c == CODEC_VORBIS && !for_source);
    if (ogg)
        return c == CODEC_OPUS || c == CODEC_FLAC || c == CODEC_VORBIS;
    if (str_ieq(sub, S("wav")) || str_ieq(sub, S("x-wav")) || str_ieq(sub, S("wave")))
        return c == CODEC_PCM;
    if (str_ieq(sub, S("mpeg")) || str_ieq(sub, S("mp3")))
        return c == CODEC_MP3;
    if (str_ieq(sub, S("aac")))
        return c == CODEC_AAC;
    if (str_ieq(sub, S("flac")))
        return c == CODEC_FLAC;
    return c != CODEC_NONE && c != CODEC_PCM && c != CODEC_VORBIS && c != CODEC_VP8;
}

/**
 * Tell how a type without codecs is answered: 0 no, 1 maybe, 2 when it can only mean one codec.
 * @param kind (Str) audio, video or application
 * @param sub (Str)
 * @param for_source (bool)
 * @return (int)
 */
static int bare(Str kind, Str sub, bool for_source) {
    static const char* const maybe[] = {"mp4", "webm", "ogg", "x-m4a", "x-m4v", "m4a", "quicktime"};
    static const char* const sure[]  = {"mpeg", "mp3", "aac", "wav", "wave", "x-wav", "flac"};
    if (str_eq(kind, S("application")))
        return !for_source &&
               (str_ieq(sub, S("vnd.apple.mpegurl")) || str_ieq(sub, S("x-mpegurl")));
    for (size_t i = 0; i < ARRAY_LEN(maybe); i++)
        if (str_ieq(sub, str_c(maybe[i])))
            return for_source && i > 1 ? 0 : 1;
    if (str_eq(kind, S("video")))
        return 0;
    for (size_t i = 0; i < ARRAY_LEN(sure); i++)
        if (str_ieq(sub, str_c(sure[i])))
            return !for_source || i < 3 ? 2 : 0;
    return !for_source && (str_ieq(sub, S("mpegurl")) || str_ieq(sub, S("x-mpegurl")));
}

/**
 * Find a parameter of a MIME type, without quotes; false when it is not there.
 * @param rest (Str) what follows the subtype
 * @param name (Str)
 * @param out (Str*)
 * @return (bool)
 */
static bool param(Str rest, Str name, Str* out) {
    while (rest.n) {
        ptrdiff_t end = -1;
        bool quoted   = false;
        for (size_t i = 0; i < rest.n && end < 0; i++) {
            if (rest.p[i] == '"')
                quoted = !quoted;
            else if (rest.p[i] == ';' && !quoted)
                end = (ptrdiff_t)i;
        }
        Str one      = str_trim(end < 0 ? rest : str_sub(rest, 0, (size_t)end));
        rest         = end < 0 ? S("") : str_sub(rest, (size_t)end + 1, rest.n);
        ptrdiff_t eq = str_find_ch(one, '=');
        if (eq < 0 || !str_ieq(str_trim(str_sub(one, 0, (size_t)eq)), name))
            continue;
        Str v = str_trim(str_sub(one, (size_t)eq + 1, one.n));
        if (v.n > 1 && v.p[0] == '"' && v.p[v.n - 1] == '"')
            v = str_sub(v, 1, v.n - 1);
        *out = v;
        return true;
    }
    return false;
}

/**
 * Tell whether the system, if there is one to ask, decodes what a VP9 codecs entry names.
 * @param s (Str)
 * @return (bool)
 */
static bool vp9_played(Str s) {
    if (!media_platform()->can)
        return true;
    if (!str_starts(s, S("vp09.")) || str_starts(s, S("vp09.00.")))
        return media_can(CODEC_VP9);
    const bool ten =
        str_starts(s, S("vp09.02.")) && s.n >= 13 && str_eq(str_sub(s, 11, 13), S("10"));
    return media_can(ten ? CODEC_VP9_10 : CODEC_VP9_REST);
}

/**
 * Tell whether H.264, AAC or Opus can be coded here.
 * @param c (MediaCodec)
 * @return (bool)
 */
bool media_encodes(MediaCodec c) {
    const MediaPlatform* m = media_platform();
    const bool there = c == CODEC_H264 ? m->picture_encoder != NULL : m->sound_encoder != NULL;
    return !media_absent && there && (!m->encodes || m->encodes(c));
}

/**
 * Answer canPlayType and its relatives: 0 no, 1 maybe, 2 probably.
 * @param type (Str) a MIME type with parameters
 * @param for_source (bool) for Media Source Extensions
 * @return (int)
 */
int media_can_play(Str type, bool for_source) {
    if (media_absent)
        return 0;
    type            = str_trim(type);
    ptrdiff_t semi  = str_find_ch(type, ';');
    Str essence     = str_trim(semi < 0 ? type : str_sub(type, 0, (size_t)semi)), codecs;
    ptrdiff_t slash = str_find_ch(essence, '/');
    if (slash < 0)
        return 0;
    char low[16] = {0};
    for (ptrdiff_t i = 0; i < slash && i < 15; i++)
        low[i] = (char)ch_lower(essence.p[i]);
    const Str kind = str_c(low), sub = str_sub(essence, (size_t)slash + 1, essence.n);
    const bool sound = str_eq(kind, S("audio"));
    if (!sound && !str_eq(kind, S("video")) && !str_eq(kind, S("application")))
        return 0;
    const int plain = bare(kind, sub, for_source);
    if (!plain || semi < 0 ||
        !param(str_sub(type, (size_t)semi + 1, type.n), S("codecs"), &codecs) || !codecs.n)
        return plain;
    while (codecs.n) {
        ptrdiff_t comma    = str_find_ch(codecs, ',');
        Str one            = str_trim(comma < 0 ? codecs : str_sub(codecs, 0, (size_t)comma));
        codecs             = comma < 0 ? S("") : str_sub(codecs, (size_t)comma + 1, codecs.n);
        const MediaCodec c = codec_named(one);
        const bool lacks   = c == CODEC_VP9 && !vp9_played(one);
        if (!plain || c == CODEC_NONE || lacks || (sound && c < CODEC_AAC) ||
            (str_eq(kind, S("application")) ? c == CODEC_PCM : !fits(sub, c, for_source)))
            return 0;
    }
    return 2;
}
