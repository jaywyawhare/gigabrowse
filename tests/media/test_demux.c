#include "make.h"
#include "../../src/media/demux.h"
#include "../test.h"
#include <limits.h>

typedef struct Blob {
    const char* p;
    size_t n, have;
    bool open;
} Blob;

static u64 seed = 88172645463325252ull;

/**
 * Return a pseudo-random number below n (xorshift).
 * @param n (u32)
 * @return (u32)
 */
static u32 rnd(u32 n) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return n ? (u32)(seed >> 16) % n : 0;
}

/**
 * Return the smaller of two sizes.
 * @param a (size_t)
 * @param b (size_t)
 * @return (size_t)
 */
static size_t least(size_t a, size_t b) { return a < b ? a : b; }

/**
 * MediaReader.read of a Blob.
 * @param ud (void*)
 * @param at (u64)
 * @param out (void*)
 * @param n (size_t)
 * @return (int)
 */
static int blob_read(void* ud, u64 at, void* out, size_t n) {
    const Blob* b = ud;
    if (at > b->n || n > b->n - at)
        return b->open && b->have < b->n ? MEDIA_WAIT : MEDIA_END;
    if (at + n > b->have)
        return MEDIA_WAIT;
    memcpy(out, b->p + at, n);
    return MEDIA_OK;
}

/**
 * MediaReader.size of a Blob.
 * @param ud (void*)
 * @return (u64)
 */
static u64 blob_size(void* ud) {
    const Blob* b = ud;
    return b->open && b->have < b->n ? UINT64_MAX : b->n;
}

/**
 * MediaReader.far of a Blob.
 * @param ud (void*)
 * @return (bool)
 */
static bool blob_far(void* ud) { return !((const Blob*)ud)->open; }

typedef struct Sum {
    int n[MEDIA_KINDS], keys;
    f64 from[MEDIA_KINDS], to[MEDIA_KINDS], duration;
    u64 hash;
    int end;
} Sum;

/**
 * Add a packet to a sum.
 * @param s (Sum*)
 * @param p (const MediaPacket*)
 * @return (void)
 */
static void sum_add(Sum* s, const MediaPacket* p) {
    const int k = p->fmt->kind;
    if (!s->n[k]++) {
        s->from[k] = p->pts;
        s->to[k]   = p->pts;
    }
    s->from[k] = MIN(s->from[k], p->pts);
    s->to[k]   = MAX(s->to[k], p->pts + p->dur);
    s->keys += p->key && k == MEDIA_VIDEO;
    s->hash = s->hash * 1099511628211ull ^ str_hash(str_n(p->data, p->n));
    s->hash = s->hash * 31 + (u64)(i64)llround(p->pts * 90000);
}

/**
 * Return where a file starts.
 * @param s (const Sum*)
 * @return (f64)
 */
static f64 start(const Sum* s) {
    return !s->n[0] ? s->from[1] : !s->n[1] ? s->from[0] : fmin(s->from[0], s->from[1]);
}

/**
 * Read a file to its end.
 * @param b (Blob*)
 * @param step (u32) 0: all is there; more: up to so many bytes come whenever some are missing
 * @param max (int) packets at most
 * @param show (bool) say what it holds
 * @return (Sum)
 */
static Sum read_all(Blob* b, u32 step, int max, bool show) {
    Sum s = {0};
    if (step)
        b->have = 0;
    MediaDemuxer* d = media_demux_new((MediaReader){b, blob_read, blob_size, blob_far});
    int r;
    while ((r = media_demux_header(d)) == MEDIA_WAIT && b->have < b->n)
        b->have = least(b->have + 1 + rnd(step), b->n);
    if (show) {
        printf("  %s, %.3f s, %d tracks%s\n", media_demux_type(d) ? media_demux_type(d) : "unknown",
               media_demux_duration(d), media_demux_tracks(d),
               media_demux_protected(d) ? ", protected" : "");
        for (int i = 0; i < media_demux_tracks(d); i++) {
            const MediaFormat* f = media_demux_track(d, i);
            printf("  codec %d %dx%d turn %d, %d Hz, %d channels, %d frames, setup %zu\n", f->codec,
                   f->w, f->h, f->turn, f->rate, f->channels, f->frames, f->config.n);
        }
    }
    while (r == MEDIA_OK && max-- > 0) {
        MediaPacket p = {0};
        while ((r = media_demux_next(d, &p)) == MEDIA_WAIT && b->have < b->n)
            b->have = least(b->have + 1 + rnd(step), b->n);
        if (r != MEDIA_OK)
            break;
        sum_add(&s, &p);
        media_packet_free(&p);
    }
    s.end      = r;
    s.duration = media_demux_duration(d);
    media_demux_free(d);
    return s;
}

/**
 * Seek about in a file; the packet after a seek must not lie behind the time asked for.
 * @param b (Blob*)
 * @param from (f64) where the file starts, NAN: check nothing
 * @return (void)
 */
static void seek_about(Blob* b, f64 from) {
    MediaDemuxer* d   = media_demux_new((MediaReader){b, blob_read, blob_size, blob_far});
    const int head    = media_demux_header(d);
    const bool strict = !isnan(from);
    const f64 dur     = media_demux_duration(d);
    for (int i = 0; head == MEDIA_OK && i < 6; i++) {
        const f64 t   = i == 5 ? 1e9 : (isfinite(dur) ? dur : 10) * rnd(1000) / 1000;
        const int r   = media_demux_seek(d, t);
        MediaPacket p = {0};
        if (strict)
            CHECK(r == MEDIA_OK);
        if (r == MEDIA_OK && media_demux_next(d, &p) == MEDIA_OK) {
            if (strict && i < 5)
                CHECK(p.pts <= fmax(t, from) + 0.03 && (p.key || p.fmt->kind == MEDIA_AUDIO));
            media_packet_free(&p);
        }
    }
    media_demux_free(d);
}

/**
 * Read damaged bytes every way there is.
 * @param b (Blob*)
 * @return (void)
 */
static void abuse(Blob* b) {
    read_all(b, 0, 5000, false);
    seek_about(b, NAN);
    b->open = true;
    read_all(b, 4096, 200, false);
    b->open         = false;
    b->have         = b->n;
    MediaBuffer* m  = media_buffer_new();
    MediaAppend how = {.to = INFINITY, .sequence = rnd(2)};
    for (size_t at = 0; at < b->n;) {
        const size_t n = least(1 + rnd(9000), b->n - at);
        if (media_buffer_append(m, str_n(b->p + at, n), &how) != MEDIA_OK)
            break;
        at += n;
    }
    media_buffer_flush(m, &how);
    media_buffer_remove(m, 0.1, 0.3);
    media_buffer_unref(m);
}

/**
 * Damage a copy of a file.
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void mutate(Str in, Buf* out) {
    out->n = 0;
    buf_puts(out, in);
    const u32 many = 1 + rnd(12);
    for (u32 i = 0; i < many && out->n; i++) {
        const u32 span = rnd(2) ? (u32)MIN(out->n, 1500) : (u32)MIN(out->n, UINT32_MAX);
        const u32 at   = rnd(span);
        switch (rnd(6)) {
        case 0:
            out->p[at] = (char)rnd(256);
            break;
        case 1:
            out->p[at] ^= (char)(1 << rnd(8));
            break;
        case 2:
            out->p[at] = (char)(rnd(2) ? 0xff : 0);
            break;
        case 3: {
            const u32 n = (u32)least(rnd(64), out->n - at), to = rnd((u32)(out->n - n + 1));
            memmove(out->p + to, out->p + at, n);
            break;
        }
        case 4:
            for (u32 k = at; k < out->n && k < at + 4; k++)
                out->p[k] = (char)(k == at ? rnd(256) : 0xff);
            break;
        default:
            if (!rnd(4))
                out->n = at;
        }
    }
}

/**
 * Read mutations of a file for some time.
 * @param s (Str)
 * @param ms (f64) of processor time
 * @return (int) how many
 */
static int fuzz(Str s, f64 ms) {
    Buf b       = {0};
    int n       = 0;
    const f64 t = cpu_ms();
    while (cpu_ms() - t < ms) {
        mutate(s, &b);
        const f64 was = cpu_ms();

        char* p   = xmalloc(b.n + 1);
        Blob blob = {p, b.n, b.n, false};
        memcpy(p, b.p, b.n);
        abuse(&blob);
        free(p);
        if (cpu_ms() - was > 3000) {
            printf("slow: %.0f ms\n", cpu_ms() - was);
            CHECK(!"slow");
            file_write("build/slow.bin", buf_str(&b));
        }
        n++;
    }
    buf_free(&b);
    return n;
}

/**
 * Append a file in pieces to a buffer and compare with reading it.
 * @param s (Str)
 * @param all (const Sum*)
 * @return (void)
 */
static void buffered(Str s, const Sum* all) {
    MediaBuffer* m  = media_buffer_new();
    MediaAppend how = {.to = INFINITY};
    for (size_t at = 0; at < s.n;) {
        const size_t n = least(1 + rnd(700), s.n - at);
        CHECK(media_buffer_append(m, str_n(s.p + at, n), &how) == MEDIA_OK);
        at += n;
    }
    media_buffer_flush(m, &how);
    media_buffer_ended(m, true);
    MediaSpans spans = {0};
    media_buffer_spans(m, &spans);
    CHECK(spans.n == 1);
    MediaFeed f = media_buffer_feed(&m, 1);
    Sum got     = {0};
    if (spans.n)
        CHECK(f.seek(f.ud, spans.p[0].from) == MEDIA_OK);
    for (int k = 0; k < MEDIA_KINDS; k++) {
        MediaPacket p = {0};
        while (f.next(f.ud, k, &p) == MEDIA_OK) {
            sum_add(&got, &p);
            media_packet_free(&p);
        }
        if (got.n[k] != all->n[k])
            printf("  kind %d: %d instead of %d\n", k, got.n[k], all->n[k]);
        CHECK(got.n[k] == all->n[k]);
    }
    if (spans.n) {
        media_buffer_remove(m, 0, spans.p[0].to / 2);
        spans.n = 0;
        media_buffer_spans(m, &spans);
        CHECK(spans.n == 1 && spans.p[0].from > 0);
    }
    f.free(f.ud);
    media_buffer_unref(m);
    vec_free(&spans);
}

/**
 * Seek to times that no file has.
 * @param b (Blob*)
 * @param from (f64) where the file starts
 * @return (void)
 */
static void seek_beyond(Blob* b, f64 from) {
    static const f64 to[] = {1e300, INFINITY, -INFINITY, NAN, 0};
    MediaDemuxer* d       = media_demux_new((MediaReader){b, blob_read, blob_size, blob_far});
    MediaPacket p         = {0};
    for (size_t i = 0; i < ARRAY_LEN(to); i++)
        media_demux_seek(d, to[i]);
    CHECK(media_demux_next(d, &p) == MEDIA_OK && p.pts < from + 0.1);
    media_packet_free(&p);
    media_demux_free(d);
}

/**
 * The files made in make.h.
 * @return (void)
 */
static void test_made(void) {
    static const struct {
        const char* type;
        f64 dur;
        int n;
    } want[MAKE_COUNT] = {
        [MAKE_MP4] = {"video/mp4", 2, 50},      [MAKE_FRAG] = {"video/mp4", NAN, 50},
        [MAKE_MKV] = {"video/webm", 2, 50},     [MAKE_OGG] = {"audio/ogg", 1, 50},
        [MAKE_MP3] = {"audio/mpeg", 1.2, 50},   [MAKE_ADTS] = {"audio/aac", 1.0667, 50},
        [MAKE_WAV] = {"audio/wav", 1.0667, -1}, [MAKE_TS] = {"video/mp2t", NAN, 50}};

    for (int i = 0; i < MAKE_COUNT; i++) {
        Buf b = {0};
        make_file(&b, i, 50);
        Blob f      = {b.p, b.n, b.n, false};
        Sum all     = read_all(&f, 0, INT_MAX, false);
        const int n = all.n[0] + all.n[1];
        printf("  %s: %d packets, %.3f s, end %d\n", want[i].type, n, all.duration, all.end);
        CHECK(all.end == MEDIA_END);
        CHECK(want[i].n < 0 ? n > 0 : n == want[i].n);
        CHECK(isnan(want[i].dur) || fabs(all.duration - want[i].dur) < 0.05);
        for (int k = 0; k < 4; k++) {
            f.open          = k & 1;
            const Sum parts = read_all(&f, k < 2 ? 40 : 3000, INT_MAX, false);
            CHECK(parts.hash == all.hash && parts.end == MEDIA_END);
        }
        f.open = false;
        f.have = f.n;
        seek_about(&f, start(&all));
        seek_beyond(&f, start(&all));
        f.open = true;
        f.have = f.n - 1;
        seek_beyond(&f, start(&all));
        if (i != MAKE_OGG && i != MAKE_WAV)
            buffered(buf_str(&b), &all);
        fuzz(buf_str(&b), 400);
        buf_free(&b);
    }
}

/**
 * The colours that a file names reach the format: an MP4 with PQ, a WebM with HLG.
 * @return (void)
 */
static void test_colours(void) {
    static const u8 want[][3] = {
        {MAKE_MP4, 16, true}, {MAKE_FRAG, 16, true}, {MAKE_MKV, 18, false}};
    for (size_t i = 0; i < ARRAY_LEN(want); i++) {
        Buf b = {0};
        make_file(&b, want[i][0], 5);
        Blob f          = {b.p, b.n, b.n, false};
        MediaDemuxer* d = media_demux_new((MediaReader){&f, blob_read, blob_size, blob_far});
        CHECK(media_demux_header(d) == MEDIA_OK);
        const MediaFormat* m = media_demux_track(d, 0);
        CHECK(m->primaries == 9 && m->transfer == want[i][1] && m->matrix == 9 &&
              m->full == want[i][2]);
        media_demux_free(d);
        buf_free(&b);
    }
}

/**
 * A list of fragments that runs backwards, which would have to be sorted, takes no time.
 * @return (void)
 */
static void test_backward_list(void) {
    enum { ENTRIES = 300000 };

    Buf b = {0}, t = {0}, in = {0};
    make_file(&b, MAKE_FRAG, 5);
    mk_be(&t, 0, 4);
    mk_be(&t, 1, 4);
    mk_be(&t, 0, 4);
    mk_be(&t, ENTRIES, 4);
    for (u32 i = ENTRIES; i > 0; i--) {
        mk_be(&t, i, 4);
        mk_be(&t, i, 4);
        mk_be(&t, 0x010101, 3);
    }
    mk_box(&in, "tfra", &t);
    mk_be(&t, 0, 4);
    mk_be(&t, in.n + 8 + 16, 4);
    mk_box(&in, "mfro", &t);
    mk_box(&b, "mfra", &in);
    Blob f          = {b.p, b.n, b.n, false};
    const f64 start = now_ms();
    CHECK(read_all(&f, 0, INT_MAX, false).n[0] == 5);
    CHECK(now_ms() - start < 2000);
    buf_free(&b);
    buf_free(&t);
    buf_free(&in);
}

/**
 * How long a file of fragments is that does not say so in its header: known by an index at its
 * start, by a list at its end, or once all of it is there.
 * @return (void)
 */
static void test_length(void) {
    Buf b = {0}, t = {0}, in = {0};
    u32 from[16];
    size_t count = 0;
    make_file(&b, MAKE_FRAG, 50);
    Blob f = {b.p, b.n, b.n, false};
    CHECK(read_all(&f, 0, INT_MAX, false).duration == INFINITY);
    MediaFile* all = media_file_new(NULL, NULL);
    media_file_size(all, b.n, false);
    media_file_put(all, 0, buf_str(&b));
    CHECK(fabs(media_file_duration(all) - 2) < 1e-9);
    media_file_unref(all);

    size_t first = 0;
    for (size_t i = 0; i + 4 < b.n; i++)
        if (!memcmp(b.p + i, "moof", 4)) {
            first         = first ? first : i - 4;
            from[count++] = (u32)i - 4;
        }
    Buf front = {0};
    buf_put(&front, b.p, first);
    mk_be(&t, 0, 4);
    mk_be(&t, 1, 4);
    mk_be(&t, 25, 4);
    mk_be(&t, 0, 8);
    mk_be(&t, count, 4);
    for (size_t i = 0; i < count; i++) {
        mk_be(&t, (i + 1 < count ? from[i + 1] : b.n) - from[i], 4);
        mk_be(&t, 5, 4);
        mk_be(&t, 0x90000000, 4);
    }
    mk_box(&front, "sidx", &t);
    buf_put(&front, b.p + first, b.n - first);
    f = (Blob){front.p, front.n, front.n, false};
    CHECK(fabs(read_all(&f, 40, INT_MAX, false).duration - 2) < 1e-9);

    const size_t before = b.n;
    mk_be(&t, 0, 4);
    mk_be(&t, 1, 4);
    mk_be(&t, 0, 4);
    mk_be(&t, count, 4);
    for (size_t i = 0; i < count; i++) {
        mk_be(&t, i * 5, 4);
        mk_be(&t, from[i], 4);
        mk_be(&t, 0x010101, 3);
    }
    mk_box(&in, "tfra", &t);
    mk_be(&t, 0, 4);
    mk_be(&t, in.n + 8 + 16, 4);
    mk_box(&in, "mfro", &t);
    mk_box(&b, "mfra", &in);
    f            = (Blob){b.p, b.n, b.n, false};
    const Sum s  = read_all(&f, 0, INT_MAX, false);
    const Sum s2 = read_all(&f, 40, INT_MAX, false);
    CHECK(b.n > before && fabs(s.duration - 2) < 1e-9 && s.n[0] == 50 && s.end == MEDIA_END);
    CHECK(s2.hash == s.hash && fabs(s2.duration - 2) < 1e-9);
    f.have = f.n;
    seek_about(&f, start(&s));
    fuzz(buf_str(&b), 600);
    fuzz(buf_str(&front), 300);
    buf_free(&b);
    buf_free(&front);
}

/**
 * The size in a parameter set whose scaling list has a step of 2147483647.
 * @return (void)
 */
static void test_sps(void) {
    static const u8 sps[] = {0x67, 0x64, 0,    0x1E, 0xAD, 0x80, 0,    0,    0,
                             0xFF, 0xFF, 0xFF, 0xFE, 0xFF, 0xFE, 0x03, 0xC9, 0x48};
    int w = 0, h = 0;
    CHECK(h264_size(str_n((const char*)sps, sizeof sps), &w, &h) && w == 32 && h == 32);
}

/**
 * Stretches of time.
 * @return (void)
 */
static void test_spans(void) {
    MediaSpans a = {0}, b = {0};
    media_spans_add(&a, 5, 6, 0.1);
    media_spans_add(&a, 1, 2, 0.1);
    media_spans_add(&a, 2.05, 3, 0.1);
    CHECK(a.n == 2 && a.p[0].from == 1 && a.p[0].to == 3 && a.p[1].from == 5);
    media_spans_add(&b, 2, 5.5, 0);
    media_spans_cut(&a, &b);
    CHECK(a.n == 2 && a.p[0].from == 2 && a.p[0].to == 3 && a.p[1].to == 5.5);
    CHECK(media_spans_at(&a, 2.5) && !media_spans_at(&a, 4));
    media_spans_add(&a, 0, 9, 0);
    CHECK(a.n == 1 && a.p[0].to == 9);
    vec_free(&a);
    vec_free(&b);
}

/**
 * Do as if URLs were resolved: base and URL behind each other.
 * @param mem (Arena*)
 * @param base (Str)
 * @param url (Str)
 * @return (Str)
 */
static Str join(Arena* mem, Str base, Str url) {
    Buf b = {0};
    buf_puts(&b, base);
    buf_puts(&b, url);
    Str s = arena_str(mem, buf_str(&b));
    buf_free(&b);
    return s;
}

/**
 * Playlists of HLS.
 * @return (void)
 */
static void test_hls(void) {
    HlsList l;
    CHECK(hls_parse(S("#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"x, y\",DEFAULT=YES,"
                      "URI=\"s.m3u8\"\n#EXT-X-STREAM-INF:BANDWIDTH=9000,RESOLUTION=640x360,"
                      "CODECS=\"avc1.4d401e,mp4a.40.2\",AUDIO=\"a\"\nlow.m3u8\n"),
                    S("/"), join, &l));
    CHECK(l.variants.n == 1 && l.variants.p[0].w == 640 && l.variants.p[0].bandwidth == 9000);
    CHECK(l.audios.n == 1 && l.audios.p[0].dflt);
    CHECK_STR(l.variants.p[0].url, S("/low.m3u8"));
    CHECK_STR(l.audios.p[0].name, S("x, y"));
    hls_free(&l);
    CHECK(
        hls_parse(S("#EXTM3U\r\n#EXT-X-TARGETDURATION:6\r\n#EXT-X-MEDIA-SEQUENCE:7\r\n"
                    "#EXT-X-MAP:URI=\"i.mp4\"\r\n#EXTINF:5.5,t\r\n#EXT-X-BYTERANGE:100@20\r\na\r\n"
                    "#EXTINF:4,\r\n#EXT-X-BYTERANGE:50\r\na\r\n#EXT-X-DISCONTINUITY\r\n"
                    "#EXTINF:3,\r\nb\r\n#EXT-X-ENDLIST\r\n"),
                  S("/"), join, &l));
    CHECK(l.segments.n == 3 && l.ended && l.duration == 12.5);
    CHECK(l.segments.p[1].at == 120 && l.segments.p[1].n == 50 && l.segments.p[1].seq == 8);
    CHECK(l.segments.p[2].group > l.segments.p[1].group && l.segments.p[2].start == 9.5);
    hls_free(&l);
    CHECK(!hls_parse(S("<html>"), S("/"), join, &l));
    hls_free(&l);
}

static u32 g_decodes;

/**
 * MediaPlatform.can of a system that decodes what a test sets.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool decodes(MediaCodec c) { return g_decodes >> c & 1; }

/**
 * A VP9 string is answered no where the system has no VP9, or not that depth or profile of it.
 * @return (void)
 */
static void test_vp9_answers(void) {
    static const MediaPlatform system = {.can = decodes};
    static const char* const types[]  = {
        "video/webm; codecs=\"vp9\"", "video/webm; codecs=\"vp09.00.10.08\"",
        "video/webm; codecs=\"vp09.02.10.10\"", "video/webm; codecs=\"vp09.02.10.12\""};

    static const struct {
        u32 has;
        int n;
    } rows[] = {{0, 0},
                {1u << CODEC_VP9, 2},
                {1u << CODEC_VP9 | 1u << CODEC_VP9_10, 3},
                {1u << CODEC_VP9 | 1u << CODEC_VP9_10 | 1u << CODEC_VP9_REST, 4}};

    media_set_platform(&system);
    for (size_t i = 0; i < ARRAY_LEN(rows); i++) {
        g_decodes = rows[i].has;
        for (int k = 0; k < (int)ARRAY_LEN(types); k++)
            CHECK(media_can_play(str_c(types[k]), true) == (k < rows[i].n ? 2 : 0));
    }
    media_set_platform(NULL);
}

/**
 * What canPlayType says.
 * @return (void)
 */
static void test_types(void) {
    static const struct {
        const char* type;
        int plain, source;
    } t[] = {{"video/mp4", 1, 1},
             {"video/mp4; codecs=\"avc1.42E01E, mp4a.40.2\"", 2, 2},
             {"video/webm; codecs=\"vp9, opus\"", 2, 2},
             {"video/webm; codecs=vp09.00.10.08", 2, 2},
             {"video/webm; codecs=\"vp8, vorbis\"", 2, 0},
             {"video/webm; codecs=vp8", 2, 2},
             {"video/mp4; codecs=vp8", 0, 0},
             {"audio/mpeg", 2, 1},
             {"audio/ogg; codecs=vorbis", 2, 0},
             {"video/mp4; codecs=\"nonsense\"", 0, 0},
             {"application/octet-stream", 0, 0},
             {"video/x-flv", 0, 0},
             {"", 0, 0}};

    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        const int a = media_can_play(str_c(t[i].type), false),
                  b = media_can_play(str_c(t[i].type), true);
        if (a != t[i].plain || !b != !t[i].source)
            printf("  %s: %d %d\n", t[i].type, a, b);
        CHECK(a == t[i].plain && !b == !t[i].source);
    }
}

/**
 * Work on files.
 * @param n (int)
 * @param v (char**) info or fuzz, and what belongs to it
 * @return (int)
 */
static int files(int n, char** v) {
    const bool mad  = !strcmp(v[0], "fuzz");
    const int first = mad ? 2 : 1;
    for (int i = first; i < n; i++) {
        Buf b = {0};
        if (!file_read(v[i], &b))
            continue;
        Blob f = {b.p, b.n, b.n, false};
        printf("%s\n", v[i]);
        if (mad) {
            const int many = fuzz(buf_str(&b), atof(v[1]) * 1000);
            printf("  %d mutations\n", many);
        } else {
            const Sum s = read_all(&f, 0, INT_MAX, true);
            printf("  video %d (%d keys) %.3f..%.3f, audio %d %.3f..%.3f, end %d\n", s.n[0], s.keys,
                   s.from[0], s.to[0], s.n[1], s.from[1], s.to[1], s.end);
            f.open          = true;
            const Sum parts = read_all(&f, 30000, INT_MAX, false);
            f.open          = false;
            CHECK(parts.hash == s.hash);
            f.have = f.n;
            seek_about(&f, start(&s));
        }
        buf_free(&b);
    }
    TEST_DONE();
}

/**
 * Run the tests, or work on files.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    if (argc > 2)
        return files(argc - 1, argv + 1);
    test_spans();
    test_sps();
    test_types();
    test_hls();
    test_made();
    test_colours();
    test_length();
    test_backward_list();
    test_vp9_answers();
    TEST_DONE();
}
