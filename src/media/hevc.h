#ifndef MEDIA_HEVC_H
#define MEDIA_HEVC_H
#include "demux.h"

enum {
    HEVC_SPS_IDS    = 16,
    HEVC_PPS_IDS    = 64,
    HEVC_REFS       = 15,
    HEVC_DELTAS     = 16,
    HEVC_SETS       = 65,
    HEVC_LT         = 32,
    HEVC_COLS       = 20,
    HEVC_ROWS       = 22,
    HEVC_LONG       = 0x08,
    HEVC_ST_BEFORE  = 0x10,
    HEVC_ST_AFTER   = 0x20,
    HEVC_LT_CURRENT = 0x40
};

enum { HEVC_B, HEVC_P, HEVC_I };

typedef struct HevcLists {
    u8 l4[6][16], l8[6][64], l16[6][64], l32[2][64], dc16[6], dc32[2];
} HevcLists;

typedef struct HevcRps {
    i32 delta[HEVC_DELTAS];
    u16 used;
    u8 neg, n;
} HevcRps;

typedef struct HevcSps {
    bool ok;
    u8 depth, log2_poc, dpb, log2_min_cb, diff_cb, log2_min_tb, diff_tb, hier_inter, hier_intra;
    u8 scaled, amp, sao, pcm, pcm_luma, pcm_chroma, log2_min_pcm, diff_pcm, pcm_unfiltered;
    u8 nsets, long_present, nlong, tmvp, smoothing;
    u32 w, h, crop[4], long_used;
    u16 long_lsb[HEVC_LT];
    HevcRps sets[HEVC_SETS];
    HevcLists lists;
} HevcSps;

typedef struct HevcPps {
    bool ok;
    u8 sps_id, dependent, output_flag, extra_bits, sign_hiding, cabac_init, refs[2];
    u8 constrained, transform_skip, cu_qp, cu_qp_depth, chroma_offsets, weighted, bipred, bypass;
    u8 tiles, entropy, cols, rows, uniform, tiles_filtered, slices_filtered;
    u8 deblock_override, deblock_off, scaled, list_mods, merge_level, extension;
    i8 qp, cb, cr, beta, tc;
    u16 col_w[HEVC_COLS], row_h[HEVC_ROWS];
    HevcLists lists;
} HevcPps;

typedef struct HevcSets {
    HevcSps sps[HEVC_SPS_IDS];
    HevcPps pps[HEVC_PPS_IDS];
} HevcSets;

typedef struct HevcWeights {
    i8 luma[HEVC_REFS], luma_offset[HEVC_REFS];
    i8 chroma[HEVC_REFS][2], chroma_offset[HEVC_REFS][2];
} HevcWeights;

typedef struct HevcLong {
    u32 lsb, cycle;
    bool used, has_msb;
} HevcLong;

typedef struct HevcSlice {
    u8 nut, tid, pps_id, first, dependent, output, type, color, sao_luma, sao_chroma, tmvp;
    u8 active[2], mvd_l1_zero, cabac_init, collocated_l0, collocated, merge_left;
    u8 deblock_off, filtered, luma_denom, modded[2], mods[2][HEVC_REFS], nlong;
    i8 qp_delta, cb, cr, beta, tc, chroma_denom;
    u32 address, poc_lsb, set_bits, header_bytes;
    HevcRps rps;
    HevcLong longs[HEVC_DELTAS];
    HevcWeights weights[2];
} HevcSlice;

typedef struct HevcPic {
    u32 surface;
    i32 poc;
    u8 flags;
} HevcPic;

typedef struct HevcDpb {
    HevcPic pic[HEVC_DELTAS];
    int n;
    i32 poc;
    bool running, skip_leading;
    u8 before[HEVC_DELTAS], after[HEVC_DELTAS], longs[HEVC_DELTAS], nbefore, nafter, nlongs;
} HevcDpb;

bool hevc_params(HevcSets* sets, Str nal);
bool hevc_slice(Str nal, const HevcSets* sets, HevcSlice* s);
bool hevc_start(HevcDpb* d, const HevcSps* sps, const HevcSlice* s, HevcPic* current);
void hevc_ref_lists(const HevcDpb* d, const HevcSlice* s, u8 list[2][HEVC_REFS]);
void hevc_keep(HevcDpb* d, const HevcSlice* s, const HevcPic* current);
#endif
