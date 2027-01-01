#include "fuzz.h"
#if __has_include("media.h")
#include "../src/media/demux.h"
#include "../src/media/h264.h"
#include "../src/media/hevc.h"
#include "../src/media/vp9.h"
#include "../tests/media/make.h"

enum { PACKETS = 3000, SOUND_CAP = 8192, REAL_MAX = 60000 };

static const char* const real[] = {
    "third_party/wpt/images/pattern.mp4",
    "third_party/wpt/images/pattern.webm",
    "third_party/wpt/css/css-contain/support/white.webm",
    "third_party/wpt/fetch/api/request/destination/resources/dummy_audio.oga",
    "third_party/wpt/fetch/api/request/destination/resources/dummy_audio.mp3",
    "third_party/wpt/html/semantics/embedded-content/the-video-element/resources/solid-blue.mp4",
};

typedef struct Part {
    Str all;
    size_t have;
    bool far;
} Part;

/**
 * MediaReader.read of a Part.
 * @param ud (void*)
 * @param at (u64)
 * @param out (void*)
 * @param n (size_t)
 * @return (int)
 */
static int part_read(void* ud, u64 at, void* out, size_t n) {
    const Part* p = ud;
    if (at > p->all.n || n > p->all.n - at)
        return p->have < p->all.n ? MEDIA_WAIT : MEDIA_END;
    if (at + n > p->have)
        return MEDIA_WAIT;
    memcpy(out, p->all.p + at, n);
    return MEDIA_OK;
}

/**
 * MediaReader.size of a Part.
 * @param ud (void*)
 * @return (u64)
 */
static u64 part_size(void* ud) {
    const Part* p = ud;
    return p->have < p->all.n && !p->far ? UINT64_MAX : p->all.n;
}

/**
 * MediaReader.far of a Part.
 * @param ud (void*)
 * @return (bool)
 */
static bool part_far(void* ud) { return ((const Part*)ud)->far; }

/**
 * Look at a packet and give it back.
 * @param d (const MediaDemuxer*)
 * @param p (MediaPacket*)
 * @return (void)
 */
static void look_at(const MediaDemuxer* d, MediaPacket* p) {
    if (!p->fmt || p->track < 0 || p->track >= media_demux_tracks(d) ||
        p->fmt->kind >= MEDIA_KINDS || p->fmt->codec >= CODEC_COUNT || p->n > MAX_PACKET)
        panic("a packet of track %d of %d", p->track, media_demux_tracks(d));
    if (isnan(p->pts) || isnan(p->dts) || isnan(p->dur))
        panic("a packet without a time");
    str_hash(str_n(p->data, p->n));
    media_packet_free(p);
}

/**
 * Read a file, more of which comes whenever something is missing; then seek in it.
 * @param in (Str) a byte for how much comes at once, then the file
 * @return (void)
 */
static void run_demux(Str in) {
    const u8 how    = fuzz_byte(&in);
    Part f          = {.all = in, .have = how & 1 ? 0 : in.n, .far = how & 2};
    const size_t by = 1 + (size_t)(how >> 2) * 97;
    MediaDemuxer* d = media_demux_new((MediaReader){&f, part_read, part_size, part_far});
    int r;
    while ((r = media_demux_header(d)) == MEDIA_WAIT && f.have < in.n)
        f.have = MIN(f.have + by, in.n);
    for (int i = 0; r == MEDIA_OK && i < PACKETS; i++) {
        MediaPacket p = {0};
        while ((r = media_demux_next(d, &p)) == MEDIA_WAIT && f.have < in.n)
            f.have = MIN(f.have + by, in.n);
        if (r == MEDIA_OK)
            look_at(d, &p);
    }
    const f64 all = media_demux_duration(d), to[] = {0, all / 2, all, 1e300, 1e9, 0.04};
    for (size_t i = 0; r != MEDIA_WAIT && media_demux_tracks(d) && i < ARRAY_LEN(to); i++) {
        MediaPacket p = {0};
        if (isfinite(to[i]) && media_demux_seek(d, to[i]) == MEDIA_OK &&
            media_demux_next(d, &p) == MEDIA_OK)
            look_at(d, &p);
    }
    media_demux_free(d);
}

/**
 * Fill a buffer as scripts do, and take the packets out again.
 * @param in (Str) a byte for the size of the pieces, then the segments
 * @return (void)
 */
static void run_mse(Str in) {
    const u8 mode   = fuzz_byte(&in);
    const size_t by = 1 + in.n / 200 + (size_t)(mode >> 1) * 61;
    MediaAppend how = {.to = INFINITY, .sequence = mode & 1, .offset = mode & 2 ? 0.5 : 0};
    MediaBuffer* b  = media_buffer_new();
    for (size_t at = 0; at < in.n; at += by)
        if (media_buffer_append(b, str_sub(in, at, MIN(at + by, in.n)), &how) != MEDIA_OK)
            break;
    media_buffer_flush(b, &how);
    media_buffer_remove(b, 0.1, 0.3);
    media_buffer_ended(b, true);
    MediaSpans spans = {0};
    media_buffer_spans(b, &spans);
    for (size_t i = 0; i < spans.n; i++)
        if (!(spans.p[i].from <= spans.p[i].to) || (i && spans.p[i].from < spans.p[i - 1].to))
            panic("spans that are not in order: %g to %g", spans.p[i].from, spans.p[i].to);
    MediaFeed f = media_buffer_feed(&b, 1);
    f.seek(f.ud, spans.n ? spans.p[spans.n - 1].from : 0);
    for (int k = 0; k < MEDIA_KINDS; k++) {
        MediaPacket p = {0};
        for (int i = 0; i < PACKETS && f.next(f.ud, k, &p) == MEDIA_OK; i++)
            media_packet_free(&p);
    }
    f.free(f.ud);
    media_buffer_unref(b);
    vec_free(&spans);
}

/**
 * Decode all sound of a file.
 * @param in (Str)
 * @return (void)
 */
static void run_sound(Str in) {
    f32* out = NULL;
    int rate = 0, channels = 0;
    const i64 n = media_decode_audio(in, &out, &rate, &channels);
    if (n > 0 && (rate <= 0 || channels <= 0))
        panic("%lld frames at %d Hz in %d channels", (long long)n, rate, channels);
    for (i64 i = 0; i < n * channels; i++)
        if (!isfinite(out[i]))
            panic("sample %lld is no number", (long long)i);
    free(out);
}

/**
 * Decode Vorbis packets.
 * @param in (Str) the length of the setup in two bytes, the setup, then packets with their lengths
 * @return (void)
 */
static void run_vorbis(Str in) {
    const size_t n = in.n < 2 ? 0 : (size_t)be(in.p, 2);
    Vorbis *v = vorbis_new(str_sub(in, 2, 2 + n)), *count = vorbis_new(str_sub(in, 2, 2 + n));
    in = str_sub(in, 2 + n, in.n);
    if (!v || !count) {
        if (v || count)
            panic("the same setup is good and bad");
        return;
    }
    const size_t room = SOUND_CAP * (size_t)vorbis_channels(v);
    f32* out          = xcalloc(room, sizeof *out);
    while (in.n >= 2) {
        const size_t k = (size_t)be(in.p, 2);
        Str packet     = str_sub(in, 2, 2 + k);
        in             = str_sub(in, 2 + k, in.n);
        vorbis_samples(count, packet);
        if (vorbis_decode(v, packet, out, SOUND_CAP) > SOUND_CAP)
            panic("more came out than fits");
    }
    free(out);
    vorbis_free(v);
    vorbis_free(count);
}

/**
 * Put the two parts of an address together.
 * @param mem (Arena*)
 * @param base (Str)
 * @param url (Str)
 * @return (Str)
 */
static Str join(Arena* mem, Str base, Str url) {
    char* p = arena_alloc(mem, base.n + url.n + 1);
    memcpy(p, base.p, base.n);
    memcpy(p + base.n, url.p, url.n);
    return str_n(p, base.n + url.n);
}

/**
 * Read a playlist.
 * @param in (Str)
 * @return (void)
 */
static void run_hls(Str in) {
    HlsList l = {0};
    if (hls_parse(in, S("https://a.test/"), join, &l))
        for (size_t i = 0; i < l.segments.n; i++) {
            const HlsSegment* s = &l.segments.p[i];
            if (!(s->dur >= 0) || !isfinite(s->start))
                panic("segment %zu lasts %g from %g", i, s->dur, s->start);
            str_hash(s->url);
        }
    hls_free(&l);
}

/**
 * Read a stream of HEVC units as the decoder reads them.
 * @param in (Str)
 * @return (void)
 */
static void run_hevc(Str in) {
    static HevcSets sets;
    static HevcDpb dpb;
    static HevcSlice slice;
    memset(&sets, 0, sizeof sets);
    memset(&dpb, 0, sizeof dpb);
    memset(&slice, 0, sizeof slice);
    for (size_t at = 0; at + 2 <= in.n;) {
        const size_t n = (size_t)(u8)in.p[at] << 8 | (u8)in.p[at + 1];
        const Str nal  = str_sub(in, at + 2, MIN(in.n, at + 2 + n));
        at += 2 + n;
        HevcPic current = {0};
        u8 list[2][HEVC_REFS];
        hevc_params(&sets, nal);
        if (!hevc_slice(nal, &sets, &slice) ||
            !hevc_start(&dpb, &sets.sps[sets.pps[slice.pps_id].sps_id], &slice, &current))
            continue;
        hevc_ref_lists(&dpb, &slice, list);
        hevc_keep(&dpb, &slice, &current);
    }
}

/**
 * Read the input as a packet of VP9 and keep what its frames leave behind.
 * @param in (Str)
 * @return (void)
 */
static void run_vp9(Str in) {
    Str part[VP9_FRAMES];
    Vp9 state   = {0};
    const int n = vp9_split(in, part);
    for (int i = 0; i < n; i++) {
        Vp9Frame f;
        if (vp9_parse(&state, part[i], &f) && f.existing < 0)
            vp9_keep(&state, &f);
    }
}

/**
 * Read what the headers of codecs say, and MIME types.
 * @param in (Str)
 * @return (void)
 */
static void run_codec(Str in) {
    int a = 0, b = 0, c = 0;
    Buf out = {0};
    AdtsHead adts;
    Mp3Head mp3;
    aac_config(in, &a, &b, &c);
    if (opus_packet_samples(in) < 0)
        panic("a negative length");
    h264_config(in, &out, &a, &b);
    if (in.n)
        h264_size(in, &a, &b);
    annexb_to_lengths(in, &out);
    run_hevc(in);
    run_vp9(in);
    if (in.n >= 7 && adts_parse((const u8*)in.p, &adts) && adts.size < adts.header)
        panic("a frame of %d bytes", adts.size);
    if (in.n >= 4 && mp3_parse((const u8*)in.p, &mp3) && (mp3.size <= 0 || mp3.rate <= 0))
        panic("a frame of %d bytes at %d Hz", mp3.size, mp3.rate);
    media_can_play(in, true);
    media_can_play(in, false);
    buf_free(&out);
}

/**
 * Read H.264 NAL units and keep references as the player does.
 * @param in (Str) NAL units, each behind its length in two bytes
 * @return (void)
 */
static void run_h264(Str in) {
    H264Sps sps = {0};
    H264Pps pps = {0};
    H264Dpb dpb = {0};
    while (in.n >= 2) {
        const size_t n = MIN((size_t)be(in.p, 2), in.n - 2);
        char* copy     = xmalloc(n + !n);
        memcpy(copy, in.p + 2, n);
        in             = str_sub(in, 2 + n, in.n);
        const Str nal  = str_n(copy, n);
        const int type = n ? copy[0] & 31 : 0;
        H264Slice s;
        if (type == 7) {
            h264_sps(nal, &sps);
        } else if (type == 8) {
            h264_pps(nal, &sps, &pps);
        } else if (h264_slice(nal, &sps, &pps, &s)) {
            H264Ref current = {0};
            int list[2][H264_LIST];
            h264_order(&dpb, &sps, &s, &current);
            h264_ref_lists(&dpb, &sps, &s, &current, list);
            for (int l = 0; l < 2; l++)
                for (int i = 0; i < H264_LIST; i++)
                    if (list[l][i] < -1 || list[l][i] >= dpb.n)
                        panic("reference %d of %d", list[l][i], dpb.n);
            h264_mark(&dpb, &sps, &s, &current);
            if (dpb.n > H264_REFS)
                panic("%d references are kept", dpb.n);
        }
        free(copy);
    }
}

/**
 * Give out small files of every container and real ones.
 * @param give (void (*)(Str seed))
 * @param modes (Str) the bytes one of which goes before each; empty: none does
 * @return (void)
 */
static void give_files(void (*give)(Str seed), Str modes) {
    Buf b = {0};
    for (size_t i = 0; i < MAKE_COUNT + ARRAY_LEN(real); i++) {
        b.n = 0;
        if (modes.n)
            buf_putc(&b, modes.p[i % modes.n]);
        if (i < MAKE_COUNT)
            make_file(&b, (int)i, 12);
        else {
            Buf file = {0};
            if (file_read(real[i - MAKE_COUNT], &file))
                buf_puts(&b, str_sub(buf_str(&file), 0, REAL_MAX));
            buf_free(&file);
        }
        if (b.n > 1)
            give(buf_str(&b));
    }
    buf_free(&b);
}

/**
 * Seeds of the targets `demux` and `mse`.
 * @param give (void (*)(Str seed))
 * @return (void)
 */
static void part_seeds(void (*give)(Str seed)) { give_files(give, S("\0\x91\xFF")); }

/**
 * Seeds of the target `sound`.
 * @param give (void (*)(Str seed))
 * @return (void)
 */
static void sound_seeds(void (*give)(Str seed)) { give_files(give, S("")); }

/**
 * Seeds of the target `vorbis`: the setup and the first packets of a real file.
 * @param give (void (*)(Str seed))
 * @return (void)
 */
static void vorbis_seeds(void (*give)(Str seed)) {
    Buf file = {0}, b = {0};
    if (!file_read(real[3], &file))
        return;
    Part f          = {.all = buf_str(&file), .have = file.n, .far = true};
    MediaDemuxer* d = media_demux_new((MediaReader){&f, part_read, part_size, part_far});
    MediaPacket p   = {0};
    for (int i = 0; i < 12 && media_demux_next(d, &p) == MEDIA_OK; i++) {
        if (!b.n) {
            mk_be(&b, p.fmt->config.n, 2);
            buf_puts(&b, buf_str(&p.fmt->config));
        }
        mk_be(&b, p.n, 2);
        buf_puts(&b, str_n(p.data, p.n));
        media_packet_free(&p);
    }
    if (b.n)
        give(buf_str(&b));
    media_demux_free(d);
    buf_free(&file);
    buf_free(&b);
}

static const Str h264_seeds[] = {
    S("\0\x18\x67\x42\xC0\x1E\xDA\x02\x80\xBF\xE5\x84\0\0\x03\0\x04\0\0\x03\0\xF2\x3C\x58"
      "\xBA\x80\0\x04\x68\xCE\x3C\x80\0\x08\x65\x88\x84\0\x2B\xFF\xFE\xF5\0\x06\x41\x9A\x21\x6C"
      "\x42\xFF"),
    S("\0\x0C\x67\x64\0\x28\xAC\x2B\x40\x50\x1E\xD0\x0F\x14\0\x05\x68\xEE\x3C\xB0\x80"),
};

static const Str hls_seeds[] = {
    S("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1280000,CODECS=\"avc1.4d401f,mp4a.40.2\",RESOLUTION="
      "1280x720,AUDIO=\"a\"\nhigh/i.m3u8\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"En\","
      "DEFAULT=YES,LANGUAGE=\"en\",URI=\"en.m3u8\"\n"),
    S("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:18\n#EXT-X-MAP:"
      "URI=\"init.mp4\",BYTERANGE=\"720@0\"\n#EXTINF:5.005,title\n#EXT-X-BYTERANGE:1000@720\n"
      "all.mp4\n#EXT-X-DISCONTINUITY\n#EXTINF:4,\n#EXT-X-BYTERANGE:2000\nall.mp4\n#EXT-X-KEY:"
      "METHOD=AES-128,URI=\"k\",IV=0x1\n#EXTINF:3.0\r\nb.ts\r\n#EXT-X-ENDLIST\n"),
};
static const Str codec_seeds[] = {
    S("\x12\x10"),
    S("\x2B\x92\x08\0"),
    S("\xFF\xF1\x50\x80\x02\x1F\xFC\x21"),
    S("\xFF\xFB\x90\x64\0"),
    S("\xFC\xFF\xFE"),
    S("\0\0\0\1\x67\x42\xC0\x1E\xD9\0\xA0\x47\xFE\xC8\0\0\0\1\x68\xCE\x3C\x80\0\0\1\x65\x88"),
    S("\x67\x64\0\x28\xAC\xD9\x40\x78\x02\x27\xE5\xC0\x44\0\0\3\0\4\0\0\3\0\xF0\x3C\x60\xC6\x58"),
    S("video/mp4; codecs=\"avc1.64001F, mp4a.40.2\""),
    S("video/webm;codecs=\"vp09.00.10.08,opus\""),
};

#define TARGET(name) {#name, run_##name, name##_seeds, ARRAY_LEN(name##_seeds), NULL}

const FuzzTarget fuzz_targets[] = {{"demux", run_demux, NULL, 0, part_seeds},
                                   {"mse", run_mse, NULL, 0, part_seeds},
                                   {"sound", run_sound, NULL, 0, sound_seeds},
                                   {"vorbis", run_vorbis, NULL, 0, vorbis_seeds},
                                   TARGET(hls),
                                   TARGET(h264),
                                   TARGET(codec),
                                   {0}};
#else
const FuzzTarget fuzz_targets[] = {{0}};
#endif
