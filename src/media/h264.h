#ifndef MEDIA_H264_H
#define MEDIA_H264_H
#include "demux.h"

enum { H264_REFS = 16, H264_LIST = 32 };

enum { H264_FRAME, H264_TOP, H264_BOTTOM };

typedef struct H264Lists {
    u8 four[6][16], eight[2][64];
} H264Lists;

typedef struct H264Sps {
    u8 profile, chroma, separate, depth_luma, depth_chroma, log2_frame_num, poc_type, log2_poc;
    u8 delta_zero, refs, gaps, frame_only, mbaff, direct8, scaled;
    u32 mb_w, mb_h, crop[4], cycle;
    i32 non_ref, top_bottom, cycles[256];
    H264Lists lists;
} H264Sps;

typedef struct H264Pps {
    u8 cabac, pic_order, weighted, bipred, t8, deblock, constrained, redundant, refs[2];
    i8 qp, qs, cq, cq2;
    H264Lists lists;
} H264Pps;

typedef struct H264Op {
    u32 op, a, b;
} H264Op;

typedef struct H264Weight {
    i16 luma, luma_offset, chroma[2], chroma_offset[2];
} H264Weight;

typedef struct H264Slice {
    u32 first_mb, frame_num, poc_lsb, header_bits;
    i32 delta_bottom, delta[2];
    u8 field;
    u8 type, ref, idr, direct_spatial, cabac_idc, deblock, keep_long, adaptive;
    i8 qp_delta, alpha, beta;
    u8 active[2], luma_denom, chroma_denom, weighted, luma_flag[2], chroma_flag[2];
    int nmods[2], nmarks;
    H264Op mods[2][H264_LIST + 1], marks[H264_LIST + 1];
    H264Weight weight[2][H264_LIST];
} H264Slice;

typedef struct H264Ref {
    u32 surface, frame_num;
    int top, bottom, long_idx;
    bool longterm;
    u8 fields;
} H264Ref;

typedef struct H264Dpb {
    H264Ref ref[H264_REFS];
    int n, max_long, poc_msb, poc_lsb;
    u32 frame_num, frame_offset;
    H264Ref held;
    u8 half;
} H264Dpb;

void h264_unescape(Str s, Buf* out);
bool h264_sps(Str nal, H264Sps* out);
bool h264_pps(Str nal, const H264Sps* sps, H264Pps* out);
bool h264_slice(Str nal, const H264Sps* sps, const H264Pps* pps, H264Slice* out);
bool h264_second(const H264Dpb* d, const H264Slice* s);
void h264_order(H264Dpb* d, const H264Sps* sps, const H264Slice* s, H264Ref* current);
void h264_ref_lists(const H264Dpb* d, const H264Sps* sps, const H264Slice* s,
                    const H264Ref* current, int list[2][H264_LIST]);
void h264_mark(H264Dpb* d, const H264Sps* sps, const H264Slice* s, const H264Ref* current);
#endif
