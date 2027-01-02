#include "../../src/media/h264.h"
#include "../test.h"
#include "golomb.h"

/**
 * Parameter sets as an encoder for calls writes them.
 * @return (void)
 */
static void real_sets(void) {
    static const u8 sps_bytes[] = {0x67, 0x42, 0xc0, 0x1e, 0xda, 0x02, 0x80, 0xbf,
                                   0xe5, 0x84, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00,
                                   0x00, 0x03, 0x00, 0xf2, 0x3c, 0x58, 0xba, 0x80};
    static const u8 pps_bytes[] = {0x68, 0xce, 0x3c, 0x80};
    H264Sps s;
    H264Pps p;
    int w = 0, h = 0;
    const Str sps = str_n((const char*)sps_bytes, sizeof sps_bytes);
    CHECK(h264_sps(sps, &s) && h264_pps(str_n((const char*)pps_bytes, sizeof pps_bytes), &s, &p));
    CHECK(s.mb_w == 40 && s.mb_h == 23 && s.poc_type == 2 && s.frame_only && s.refs == 1);
    CHECK(!p.cabac && !p.t8 && !p.weighted && p.deblock && p.refs[0] == 0);
    CHECK(h264_size(sps, &w, &h) && w == 640 && h == 360);
    CHECK(!s.crop[0] && !s.crop[1] && !s.crop[2] && s.crop[3] == 8);
}

/**
 * Read a set of 112x80 in coded macroblocks with a cropping window.
 * @param crop (const u32[4]) left, right, top, bottom as coded, in units of two samples
 * @param s (H264Sps*)
 * @return (bool)
 */
static bool cropped(const u32 crop[4], H264Sps* s) {
    Out o = {0};
    put(&o, 0x6742001E, 32);
    ue(&o, 0);
    ue(&o, 0);
    ue(&o, 2);
    ue(&o, 1);
    put(&o, 0, 1);
    ue(&o, 6);
    ue(&o, 4);
    put(&o, 7, 3);
    for (int i = 0; i < 4; i++)
        ue(&o, crop[i]);
    put(&o, 0, 1);
    const bool ok = h264_sps(done(&o), s);
    buf_free(&o.b);
    return ok;
}

/**
 * The window is given in luma samples, and one that leaves no picture is refused.
 * @return (void)
 */
static void window(void) {
    H264Sps s;
    CHECK(cropped((const u32[]){3, 4, 2, 5}, &s));
    CHECK(s.crop[0] == 6 && s.crop[1] == 8 && s.crop[2] == 4 && s.crop[3] == 10);
    CHECK(!cropped((const u32[]){28, 28, 0, 0}, &s));
    CHECK(!cropped((const u32[]){0, 0, 0, 40}, &s));
    CHECK(!cropped((const u32[]){0x40000000, 0x40000000, 0, 0}, &s));
}

/**
 * A slice with reordering, weights and marking: where its data begins, and what was asked for.
 * @return (void)
 */
static void slice_header(void) {
    const H264Sps sps = {
        .chroma = 1, .poc_type = 2, .frame_only = 1, .refs = 4, .mb_w = 2, .mb_h = 2};
    const H264Pps pps = {.cabac = 1, .weighted = 1, .deblock = 1};
    Out o             = {0};
    put(&o, 0x41, 8);
    ue(&o, 3);
    ue(&o, 5);
    ue(&o, 0);
    put(&o, 9, 4);
    put(&o, 1, 1);
    ue(&o, 1);
    put(&o, 1, 1);
    ue(&o, 0);
    ue(&o, 2);
    ue(&o, 3);
    ue(&o, 5);
    ue(&o, 0);
    put(&o, 1, 1);
    ue(&o, 4);
    ue(&o, 3);
    put(&o, 0, 1);
    put(&o, 0, 1);
    put(&o, 0, 1);
    put(&o, 1, 1);
    ue(&o, 1);
    ue(&o, 2);
    ue(&o, 0);
    ue(&o, 0);
    ue(&o, 2);
    ue(&o, 2);
    ue(&o, 2);
    ue(&o, 1);
    const u32 bits = (u32)o.n;
    put(&o, 0x5a, 8);
    H264Slice s;
    CHECK(h264_slice(done(&o), &sps, &pps, &s));
    CHECK(s.first_mb == 3 && s.type == 0 && s.frame_num == 9 && s.ref && !s.idr);
    CHECK(s.active[0] == 1 && s.nmods[0] == 1 && s.mods[0][0].a == 2);
    CHECK(s.weighted && s.luma_denom == 5 && s.weight[0][0].luma == -2);
    CHECK(s.weight[0][1].luma == 32 && s.weight[0][1].chroma[0] == 1);
    CHECK(s.nmarks == 1 && s.marks[0].op == 1 && s.marks[0].a == 2);
    CHECK(s.cabac_idc == 0 && s.qp_delta == -1 && s.deblock == 2 && s.alpha == -1 && s.beta == 1);
    CHECK(s.header_bits == bits);
    buf_free(&o.b);
}

/**
 * Make a short-term reference.
 * @param id (u32) surface, and frame number
 * @param poc (int)
 * @return (H264Ref)
 */
static H264Ref ref(u32 id, int poc) {
    return (H264Ref){.surface = id, .frame_num = id, .top = poc, .bottom = poc};
}

/**
 * Lists of P and B slices, reordering, the sliding window and marking.
 * @return (void)
 */
static void references(void) {
    const H264Sps sps = {.refs = 3};
    H264Dpb d         = {0};
    H264Slice s       = {.ref = 1};
    for (u32 i = 14; i < 19; i++) {
        const H264Ref r = ref(i % 16, (int)i * 2);
        h264_mark(&d, &sps, &s, &r);
    }
    CHECK(d.n == 3 && d.ref[0].frame_num == 0 && d.ref[2].frame_num == 2);
    H264Ref now = ref(3, 38);
    int list[2][H264_LIST];
    s = (H264Slice){.ref = 1, .frame_num = 3, .active = {2, 0}};
    h264_ref_lists(&d, &sps, &s, &now, list);
    CHECK(list[0][0] == 2 && list[0][1] == 1 && list[0][2] == 0 && list[0][3] == -1);
    s.nmods[0]   = 1;
    s.mods[0][0] = (H264Op){0, 2, 0};
    h264_ref_lists(&d, &sps, &s, &now, list);
    CHECK(list[0][0] == 0 && list[0][1] == 2 && list[0][2] == 1 && list[0][3] == -1);
    s   = (H264Slice){.ref = 1, .type = 1, .frame_num = 3, .active = {1, 0}};
    now = ref(3, 35);
    h264_ref_lists(&d, &sps, &s, &now, list);
    CHECK(list[0][0] == 1 && list[0][1] == 0 && list[1][0] == 2 && list[1][1] == -1);
    s = (H264Slice){
        .ref = 1, .adaptive = 1, .nmarks = 3, .marks = {{4, 2, 0}, {3, 1, 1}, {1, 0, 0}}};
    now = ref(3, 38);
    h264_mark(&d, &sps, &s, &now);
    CHECK(d.n == 3 && d.ref[0].frame_num == 0 && d.ref[1].longterm && d.ref[1].long_idx == 1 &&
          d.ref[2].frame_num == 3);
}

/**
 * Order counts that wrap around, and those that follow from frame numbers.
 * @return (void)
 */
static void order(void) {
    H264Sps sps = {.log2_poc = 0};
    H264Dpb d   = {0};
    H264Ref now = {0};
    H264Slice s = {.ref = 1, .idr = 1};
    h264_order(&d, &sps, &s, &now);
    for (u32 lsb = 6; lsb <= 36; lsb += 6) {
        s = (H264Slice){.ref = 1, .poc_lsb = lsb % 16};
        h264_order(&d, &sps, &s, &now);
        CHECK(now.top == (int)lsb);
    }
    sps.poc_type = 2;
    d            = (H264Dpb){0};
    s            = (H264Slice){.ref = 1, .frame_num = 15};
    h264_order(&d, &sps, &s, &now);
    s = (H264Slice){.ref = 0, .frame_num = 1};
    h264_order(&d, &sps, &s, &now);
    CHECK(now.top == 33);
}

/**
 * Fields are listed with the kinds in turn, the own kind first, and a second field shares the
 * surface of its first.
 * @return (void)
 */
static void fields(void) {
    const H264Sps sps = {.chroma = 1, .poc_type = 0, .refs = 4, .mb_w = 2, .mb_h = 4};
    H264Dpb d         = {0};
    H264Slice s       = {.field = H264_TOP, .ref = 1, .idr = 1, .type = 2};
    H264Ref now       = {.surface = 7};
    h264_order(&d, &sps, &s, &now);
    h264_mark(&d, &sps, &s, &now);
    CHECK(d.n == 1 && d.ref[0].fields == H264_TOP);
    s = (H264Slice){.field = H264_BOTTOM, .ref = 1, .poc_lsb = 1};
    CHECK(h264_second(&d, &s));
    now = (H264Ref){.surface = 99};
    h264_order(&d, &sps, &s, &now);
    CHECK(now.surface == 7 && now.top == 0 && now.bottom == 1);
    h264_mark(&d, &sps, &s, &now);
    CHECK(d.n == 1 && d.ref[0].fields == (H264_TOP | H264_BOTTOM) && d.ref[0].bottom == 1);
    s   = (H264Slice){.field = H264_TOP, .ref = 1, .frame_num = 1, .poc_lsb = 2};
    now = (H264Ref){.surface = 8};
    CHECK(!h264_second(&d, &s));
    h264_order(&d, &sps, &s, &now);
    h264_mark(&d, &sps, &s, &now);
    s   = (H264Slice){.field = H264_BOTTOM, .ref = 1, .frame_num = 1, .poc_lsb = 3, .active = {2}};
    now = (H264Ref){0};
    h264_order(&d, &sps, &s, &now);
    int list[2][H264_LIST];
    h264_ref_lists(&d, &sps, &s, &now, list);
    CHECK(d.n == 2 && list[0][0] == 1 && list[0][1] == 2 && list[0][2] == 0 && list[0][3] == -1);
    s.nmarks   = 1;
    s.marks[0] = (H264Op){1, 0, 0};
    h264_mark(&d, &sps, &s, &now);
    CHECK(d.n == 2 && d.ref[1].fields == H264_BOTTOM && d.ref[0].fields == 3);
}

/**
 * Marking steps and order counts as large as a damaged stream can make them.
 * @return (void)
 */
static void extremes(void) {
    const H264Sps sps = {.refs = 2};
    H264Dpb d         = {0};
    H264Slice s       = {.ref = 1, .adaptive = 1, .nmarks = 1, .marks = {{4, 0x80000000u, 0}}};
    H264Ref now       = ref(1, 0);
    h264_mark(&d, &sps, &s, &now);
    CHECK(d.n == 1 && d.max_long == INT32_MAX);
    s.marks[0] = (H264Op){5, 0, 0};
    now        = (H264Ref){.frame_num = 2, .top = INT32_MIN, .bottom = 1};
    h264_mark(&d, &sps, &s, &now);
    CHECK(d.n == 1 && d.ref[0].top == 0 && d.ref[0].frame_num == 0);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    real_sets();
    window();
    slice_header();
    references();
    order();
    extremes();
    fields();
    TEST_DONE();
}
