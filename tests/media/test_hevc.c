#include "../../src/media/hevc.h"
#include "../test.h"
#include "golomb.h"
#include "hevc_samples.h"

typedef struct Walk {
    HevcSets sets;
    HevcDpb dpb;
    HevcSlice slice;
    int decoded, refused, out_of_order, slices, predicted;
} Walk;

/**
 * Keep the parameter sets of the hvcC record of the samples.
 * @param w (Walk*)
 * @param conf (Str)
 * @return (void)
 */
static void walk_config(Walk* w, Str conf) {
    size_t at = 23;
    for (int i = 0; i < (u8)conf.p[22]; i++) {
        const int count = (u8)conf.p[at + 2];
        at += 3;
        for (int k = 0; k < count; k++) {
            const size_t n = (size_t)(u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
            CHECK(hevc_params(&w->sets, str_n(conf.p + at + 2, n)));
            at += 2 + n;
        }
    }
}

/**
 * Read the slices of one packet and keep its picture as a decoder would.
 * @param w (Walk*)
 * @param p (const MediaPacket*)
 * @return (void)
 */
static void walk_packet(Walk* w, const MediaPacket* p) {
    HevcPic current = {0};
    HevcSlice first = {0};
    bool begun      = false;
    for (size_t at = 0; at + 4 < p->n;) {
        const u8* len  = (const u8*)p->data + at;
        const size_t n = (size_t)len[0] << 24 | (size_t)len[1] << 16 | (size_t)len[2] << 8 | len[3];
        const Str nal  = str_n(p->data + at + 4, n);
        at += 4 + n;
        if (((u8)nal.p[0] >> 1 & 63) >= 32)
            continue;
        CHECK(hevc_slice(nal, &w->sets, &w->slice));
        CHECK(w->slice.header_bytes > 2 && w->slice.header_bytes < nal.n);
        w->slices++;
        if (!begun) {
            first = w->slice;
            if (!hevc_start(&w->dpb, &w->sets.sps[0], &first, &current)) {
                w->refused++;
                return;
            }
            begun = true;
        }
        u8 list[2][HEVC_REFS];
        hevc_ref_lists(&w->dpb, &w->slice, list);
        for (int l = 0; l < 2; l++)
            for (int i = 0; i < w->slice.active[l]; i++) {
                CHECK(list[l][i] < w->dpb.n);
                w->predicted++;
            }
    }
    w->decoded++;
    w->out_of_order += current.poc != (int)lround(p->pts * 30);
    hevc_keep(&w->dpb, &first, &current);
}

/**
 * Walk a sample from one of its key pictures on.
 * @param bytes (Str)
 * @param key (int) which key picture to start at, from 0
 * @param w (Walk*)
 * @return (void)
 */
static void walk(Str bytes, int key, Walk* w) {
    MediaFile* f;
    MediaDemuxer* d = demux_bytes(bytes, &f);
    CHECK(d);
    if (d) {
        walk_config(w, buf_str(&media_demux_track(d, 0)->config));
        MediaPacket p = {0};
        for (int keys = 0; media_demux_next(d, &p) == MEDIA_OK; media_packet_free(&p)) {
            keys += p.key;
            if (keys > key)
                walk_packet(w, &p);
        }
        media_demux_free(d);
    }
    media_file_unref(f);
}

/**
 * Sizes, the window and the order counts are those the stream means.
 * @param bytes (Str)
 * @param pictures (int)
 * @param depth (int) bits beyond 8
 * @return (void)
 */
static void test_sample(Str bytes, int pictures, int depth) {
    Walk* w = xcalloc(1, sizeof *w);
    walk(bytes, 0, w);
    const HevcSps* s = &w->sets.sps[0];
    CHECK(s->ok && s->depth == depth && s->tmvp && s->sao && s->log2_min_cb + s->diff_cb == 5);
    CHECK(s->w - s->crop[0] - s->crop[1] == 98 && s->h - s->crop[2] - s->crop[3] == 66);
    CHECK(w->decoded == pictures && !w->refused && !w->out_of_order);
    CHECK(w->slices == 2 * pictures && w->predicted > pictures);
    free(w);
}

/**
 * From a later key picture the leading pictures, which need what came before, are refused.
 * @return (void)
 */
static void test_seek(void) {
    Walk* w = xcalloc(1, sizeof *w);
    walk(str_n((const char*)hevc8_data, sizeof hevc8_data), 1, w);
    CHECK(w->refused > 0 && w->refused <= 3 && w->decoded >= 8 && !w->out_of_order);
    free(w);
}

/**
 * Cut and damaged units are refused or read without harm.
 * @return (void)
 */
static void test_damaged(void) {
    HevcSets* sets = xcalloc(1, sizeof *sets);
    HevcSlice s    = {0};
    char junk[64];
    memset(junk, 0xff, sizeof junk);
    for (int type = 0; type < 48; type++)
        for (size_t n = 0; n <= sizeof junk; n += 8) {
            junk[0] = (char)(type << 1);
            junk[1] = 1;
            hevc_params(sets, str_n(junk, n));
            CHECK(!hevc_slice(str_n(junk, n), sets, &s));
        }
    free(sets);
}

/**
 * Give a sequence set with these block and order count fields to the reader.
 * @param sets (HevcSets*)
 * @param cb (u32) log2 of the smallest coding block, less 3
 * @param poc (u32) log2 of the order count, less 4
 * @return (bool)
 */
static bool sequence(HevcSets* sets, u32 cb, u32 poc) {
    Out o = {0};
    put(&o, 0x4201, 16);
    put(&o, 1, 8);
    put(&o, 1, 8);
    for (int i = 0; i < 11; i++)
        put(&o, 0, 8);
    const u32 head[] = {0, 1, 64, 64};
    for (int i = 0; i < 4; i++)
        ue(&o, head[i]);
    put(&o, 0, 1);
    ue(&o, 0);
    ue(&o, 0);
    ue(&o, poc);
    put(&o, 0, 1);
    const u32 rest[] = {4, 2, 5, cb, 3 - MIN(cb, 3), 0, 3, 0, 0};
    for (int i = 0; i < 9; i++)
        ue(&o, rest[i]);
    put(&o, 0, 4);
    ue(&o, 0);
    put(&o, 0, 3);
    const bool ok = hevc_params(sets, done(&o));
    buf_free(&o.b);
    return ok;
}

/**
 * Numbers that wrap or leave the standard's range are not passed on to a decoder.
 * @return (void)
 */
static void test_ranges(void) {
    HevcSets* sets = xcalloc(1, sizeof *sets);
    CHECK(sequence(sets, 0, 4));
    CHECK(!sequence(sets, 0xfffffffe, 4));
    CHECK(!sequence(sets, 0, 0xfffffffe));
    CHECK(!sequence(sets, 0, 13));
    free(sets);
}

/**
 * Run the tests of the HEVC bitstream reader.
 * @return (int)
 */
int main(void) {
    test_sample(str_n((const char*)hevc8_data, sizeof hevc8_data), 20, 0);
    test_sample(str_n((const char*)hevc10_data, sizeof hevc10_data), 6, 2);
    test_seek();
    test_damaged();
    test_ranges();
    TEST_DONE();
}
