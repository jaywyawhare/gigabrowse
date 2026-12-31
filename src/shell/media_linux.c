#ifndef __ANDROID__
#include "../media/h264.h"
#include "../media/hevc.h"
#include "encode_linux.h"
#include "image.h"
#include "media.h"
#include "media_nal.h"
#include "sandbox.h"
#include "shell.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

enum {
    VA_OK                = 0,
    VA_PROFILE_H264_MAIN = 6,
    VA_PROFILE_H264_HIGH = 7,
    VA_PROFILE_H264_CB   = 13,
    VA_PROFILE_HEVC      = 17,
    VA_PROFILE_HEVC_10   = 18,
    VA_PROFILE_VP9       = 19,
    VA_VLD               = 1,
    VA_RT_YUV420         = 1,
    VA_RT_YUV420_10      = 0x100,
    VA_PROGRESSIVE_FLAG  = 1,
    VA_SLICE_NORMAL      = 1,
    VA_CFG_RT            = 0,
    VA_CFG_SLICE         = 6,
    VA_PIC_PARAM         = 0,
    VA_IQ_MATRIX         = 1,
    VA_SLICE_PARAM       = 4,
    VA_SLICE_DATA        = 5,
    VA_FOURCC_NV12_      = 0x3231564e,
    VA_FOURCC_P010_      = 0x30313050,
    VA_INVALID           = 0xffffffff,
    VA_H264_SHORT        = 0x8,
    VA_H264_LONG         = 0x10,
    PA_FLOAT32LE         = 5,
    PA_STREAM_PLAY       = 1,
    ALSA_PLAY            = 0,
    ALSA_RW              = 3,
    ALSA_FLOAT_LE        = 14,
    SURFACES             = 20,
    MPG_NEW_FORMAT       = -11,
    MPG_NEED_MORE        = -10,
    MPG_DONE             = -12,
    FLAC_READ_OK         = 0,
    FLAC_READ_END        = 1,
    FLAC_WRITE_OK        = 0
};

typedef void* VaDisplay;
typedef u32 VaId;

typedef struct VaPicH264 {
    VaId picture_id;
    u32 frame_idx, flags;
    i32 top_poc, bot_poc;
    u32 va_reserved[4];
} VaPicH264;

typedef struct VaPicParamH264 {
    VaPicH264 CurrPic;
    VaPicH264 ReferenceFrames[16];
    u16 picture_width_in_mbs_minus1, picture_height_in_mbs_minus1;
    u8 bit_depth_luma_minus8, bit_depth_chroma_minus8, num_ref_frames;

    union {
        struct {
            u32 chroma_format_idc : 2;
            u32 residual_colour_transform_flag : 1;
            u32 gaps_in_frame_num_value_allowed_flag : 1;
            u32 frame_mbs_only_flag : 1;
            u32 mb_adaptive_frame_field_flag : 1;
            u32 direct_8x8_inference_flag : 1;
            u32 MinLumaBiPredSize8x8 : 1;
            u32 log2_max_frame_num_minus4 : 4;
            u32 pic_order_cnt_type : 2;
            u32 log2_max_pic_order_cnt_lsb_minus4 : 4;
            u32 delta_pic_order_always_zero_flag : 1;
        } bits;

        u32 value;
    } seq_fields;

    u8 num_slice_groups_minus1, slice_group_map_type;
    u16 slice_group_change_rate_minus1;
    i8 pic_init_qp_minus26, pic_init_qs_minus26, chroma_qp_index_offset,
        second_chroma_qp_index_offset;

    union {
        struct {
            u32 entropy_coding_mode_flag : 1;
            u32 weighted_pred_flag : 1;
            u32 weighted_bipred_idc : 2;
            u32 transform_8x8_mode_flag : 1;
            u32 field_pic_flag : 1;
            u32 constrained_intra_pred_flag : 1;
            u32 pic_order_present_flag : 1;
            u32 deblocking_filter_control_present_flag : 1;
            u32 redundant_pic_cnt_present_flag : 1;
            u32 reference_pic_flag : 1;
        } bits;

        u32 value;
    } pic_fields;

    u16 frame_num;
    u32 va_reserved[8];
} VaPicParamH264;

typedef struct VaIqH264 {
    u8 ScalingList4x4[6][16];
    u8 ScalingList8x8[2][64];
    u32 va_reserved[4];
} VaIqH264;

typedef struct VaSliceH264 {
    u32 slice_data_size, slice_data_offset, slice_data_flag;
    u16 slice_data_bit_offset, first_mb_in_slice;
    u8 slice_type, direct_spatial_mv_pred_flag, num_ref_idx_l0_active_minus1,
        num_ref_idx_l1_active_minus1, cabac_init_idc;
    i8 slice_qp_delta;
    u8 disable_deblocking_filter_idc;
    i8 slice_alpha_c0_offset_div2, slice_beta_offset_div2;
    VaPicH264 RefPicList0[32], RefPicList1[32];
    u8 luma_log2_weight_denom, chroma_log2_weight_denom, luma_weight_l0_flag;
    i16 luma_weight_l0[32], luma_offset_l0[32];
    u8 chroma_weight_l0_flag;
    i16 chroma_weight_l0[32][2], chroma_offset_l0[32][2];
    u8 luma_weight_l1_flag;
    i16 luma_weight_l1[32], luma_offset_l1[32];
    u8 chroma_weight_l1_flag;
    i16 chroma_weight_l1[32][2], chroma_offset_l1[32][2];
    u32 va_reserved[4];
} VaSliceH264;

typedef struct VaPicVp9 {
    u16 frame_width, frame_height;
    VaId reference_frames[8];

    union {
        struct {
            u32 subsampling_x : 1;
            u32 subsampling_y : 1;
            u32 frame_type : 1;
            u32 show_frame : 1;
            u32 error_resilient_mode : 1;
            u32 intra_only : 1;
            u32 allow_high_precision_mv : 1;
            u32 mcomp_filter_type : 3;
            u32 frame_parallel_decoding_mode : 1;
            u32 reset_frame_context : 2;
            u32 refresh_frame_context : 1;
            u32 frame_context_idx : 2;
            u32 segmentation_enabled : 1;
            u32 segmentation_temporal_update : 1;
            u32 segmentation_update_map : 1;
            u32 last_ref_frame : 3;
            u32 last_ref_frame_sign_bias : 1;
            u32 golden_ref_frame : 3;
            u32 golden_ref_frame_sign_bias : 1;
            u32 alt_ref_frame : 3;
            u32 alt_ref_frame_sign_bias : 1;
            u32 lossless_flag : 1;
        } bits;

        u32 value;
    } pic_fields;

    u8 filter_level, sharpness_level, log2_tile_rows, log2_tile_columns;
    u8 frame_header_length_in_bytes;
    u16 first_partition_size;
    u8 mb_segment_tree_probs[7], segment_pred_probs[3], profile, bit_depth;
    u32 va_reserved[8];
} VaPicVp9;

typedef struct VaSegVp9 {
    union {
        struct {
            u16 segment_reference_enabled : 1;
            u16 segment_reference : 2;
            u16 segment_reference_skipped : 1;
        } fields;

        u16 value;
    } segment_flags;

    u8 filter_level[4][2];
    i16 luma_ac_quant_scale, luma_dc_quant_scale, chroma_ac_quant_scale, chroma_dc_quant_scale;
    u32 va_reserved[4];
} VaSegVp9;

typedef struct VaSliceVp9 {
    u32 slice_data_size, slice_data_offset, slice_data_flag;
    VaSegVp9 seg_param[8];
    u32 va_reserved[4];
} VaSliceVp9;

typedef struct VaPicHevc {
    VaId picture_id;
    i32 pic_order_cnt;
    u32 flags, va_reserved[4];
} VaPicHevc;

typedef struct VaPicParamHevc {
    VaPicHevc CurrPic;
    VaPicHevc ReferenceFrames[15];
    u16 pic_width_in_luma_samples, pic_height_in_luma_samples;

    union {
        struct {
            u32 chroma_format_idc : 2;
            u32 separate_colour_plane_flag : 1;
            u32 pcm_enabled_flag : 1;
            u32 scaling_list_enabled_flag : 1;
            u32 transform_skip_enabled_flag : 1;
            u32 amp_enabled_flag : 1;
            u32 strong_intra_smoothing_enabled_flag : 1;
            u32 sign_data_hiding_enabled_flag : 1;
            u32 constrained_intra_pred_flag : 1;
            u32 cu_qp_delta_enabled_flag : 1;
            u32 weighted_pred_flag : 1;
            u32 weighted_bipred_flag : 1;
            u32 transquant_bypass_enabled_flag : 1;
            u32 tiles_enabled_flag : 1;
            u32 entropy_coding_sync_enabled_flag : 1;
            u32 pps_loop_filter_across_slices_enabled_flag : 1;
            u32 loop_filter_across_tiles_enabled_flag : 1;
            u32 pcm_loop_filter_disabled_flag : 1;
            u32 NoPicReorderingFlag : 1;
            u32 NoBiPredFlag : 1;
            u32 ReservedBits : 11;
        } bits;

        u32 value;
    } pic_fields;

    u8 sps_max_dec_pic_buffering_minus1, bit_depth_luma_minus8, bit_depth_chroma_minus8;
    u8 pcm_sample_bit_depth_luma_minus1, pcm_sample_bit_depth_chroma_minus1;
    u8 log2_min_luma_coding_block_size_minus3, log2_diff_max_min_luma_coding_block_size;
    u8 log2_min_transform_block_size_minus2, log2_diff_max_min_transform_block_size;
    u8 log2_min_pcm_luma_coding_block_size_minus3, log2_diff_max_min_pcm_luma_coding_block_size;
    u8 max_transform_hierarchy_depth_intra, max_transform_hierarchy_depth_inter;
    i8 init_qp_minus26;
    u8 diff_cu_qp_delta_depth;
    i8 pps_cb_qp_offset, pps_cr_qp_offset;
    u8 log2_parallel_merge_level_minus2, num_tile_columns_minus1, num_tile_rows_minus1;
    u16 column_width_minus1[19], row_height_minus1[21];

    union {
        struct {
            u32 lists_modification_present_flag : 1;
            u32 long_term_ref_pics_present_flag : 1;
            u32 sps_temporal_mvp_enabled_flag : 1;
            u32 cabac_init_present_flag : 1;
            u32 output_flag_present_flag : 1;
            u32 dependent_slice_segments_enabled_flag : 1;
            u32 pps_slice_chroma_qp_offsets_present_flag : 1;
            u32 sample_adaptive_offset_enabled_flag : 1;
            u32 deblocking_filter_override_enabled_flag : 1;
            u32 pps_disable_deblocking_filter_flag : 1;
            u32 slice_segment_header_extension_present_flag : 1;
            u32 RapPicFlag : 1;
            u32 IdrPicFlag : 1;
            u32 IntraPicFlag : 1;
            u32 ReservedBits : 18;
        } bits;

        u32 value;
    } slice_parsing_fields;

    u8 log2_max_pic_order_cnt_lsb_minus4, num_short_term_ref_pic_sets, num_long_term_ref_pic_sps;
    u8 num_ref_idx_l0_default_active_minus1, num_ref_idx_l1_default_active_minus1;
    i8 pps_beta_offset_div2, pps_tc_offset_div2;
    u8 num_extra_slice_header_bits;
    u32 st_rps_bits, va_reserved[8];
} VaPicParamHevc;

typedef struct VaIqHevc {
    u8 ScalingList4x4[6][16], ScalingList8x8[6][64], ScalingList16x16[6][64];
    u8 ScalingList32x32[2][64];
    u8 ScalingListDC16x16[6], ScalingListDC32x32[2];
    u32 va_reserved[4];
} VaIqHevc;

typedef struct VaSliceHevc {
    u32 slice_data_size, slice_data_offset, slice_data_flag, slice_data_byte_offset;
    u32 slice_segment_address;
    u8 RefPicList[2][15];

    union {
        u32 value;

        struct {
            u32 LastSliceOfPic : 1;
            u32 dependent_slice_segment_flag : 1;
            u32 slice_type : 2;
            u32 color_plane_id : 2;
            u32 slice_sao_luma_flag : 1;
            u32 slice_sao_chroma_flag : 1;
            u32 mvd_l1_zero_flag : 1;
            u32 cabac_init_flag : 1;
            u32 slice_temporal_mvp_enabled_flag : 1;
            u32 slice_deblocking_filter_disabled_flag : 1;
            u32 collocated_from_l0_flag : 1;
            u32 slice_loop_filter_across_slices_enabled_flag : 1;
            u32 reserved : 18;
        } fields;
    } LongSliceFlags;

    u8 collocated_ref_idx, num_ref_idx_l0_active_minus1, num_ref_idx_l1_active_minus1;
    i8 slice_qp_delta, slice_cb_qp_offset, slice_cr_qp_offset, slice_beta_offset_div2,
        slice_tc_offset_div2;
    u8 luma_log2_weight_denom;
    i8 delta_chroma_log2_weight_denom, delta_luma_weight_l0[15], luma_offset_l0[15];
    i8 delta_chroma_weight_l0[15][2], ChromaOffsetL0[15][2], delta_luma_weight_l1[15];
    i8 luma_offset_l1[15], delta_chroma_weight_l1[15][2], ChromaOffsetL1[15][2];
    u8 five_minus_max_num_merge_cand;
    u16 num_entry_point_offsets, entry_offset_to_subset_array, slice_data_num_emu_prevn_bytes;
    u32 va_reserved[2];
} VaSliceHevc;

typedef struct VaImageFormat {
    u32 fourcc, byte_order, bits_per_pixel, depth, red_mask, green_mask, blue_mask, alpha_mask;
    u32 va_reserved[4];
} VaImageFormat;

typedef struct VaImage {
    VaId image_id;
    VaImageFormat format;
    VaId buf;
    u16 width, height;
    u32 data_size, num_planes, pitches[3], offsets[3];
    i32 num_palette_entries, entry_bytes;
    i8 component_order[4];
    u32 va_reserved[4];
} VaImage;

typedef struct VaAttr {
    int type;
    u32 value;
} VaAttr;

typedef struct PaSpec {
    int format;
    u32 rate;
    u8 channels;
} PaSpec;

static struct {
    void* lib;
    VaDisplay (*get_drm)(int);
    int (*init)(VaDisplay, int*, int*);
    int (*fini)(VaDisplay);
    int (*max_profiles)(VaDisplay);
    int (*profiles)(VaDisplay, int*, int*);
    int (*max_entry)(VaDisplay);
    int (*entries)(VaDisplay, int, int*, int*);
    int (*get_attr)(VaDisplay, int, int, VaAttr*, int);
    int (*mk_config)(VaDisplay, int, int, VaAttr*, int, VaId*);
    int (*rm_config)(VaDisplay, VaId);
    int (*mk_surfaces)(VaDisplay, u32, u32, u32, VaId*, u32, void*, u32);
    int (*rm_surfaces)(VaDisplay, VaId*, int);
    int (*mk_context)(VaDisplay, VaId, int, int, int, VaId*, int, VaId*);
    int (*rm_context)(VaDisplay, VaId);
    int (*begin)(VaDisplay, VaId, VaId);
    int (*render)(VaDisplay, VaId, VaId*, int);
    int (*end)(VaDisplay, VaId);
    int (*mk_buffer)(VaDisplay, VaId, int, u32, u32, void*, VaId*);
    int (*rm_buffer)(VaDisplay, VaId);
    int (*sync)(VaDisplay, VaId);
    int (*derive)(VaDisplay, VaId, VaImage*);
    int (*map)(VaDisplay, VaId, void**);
    int (*unmap)(VaDisplay, VaId);
    int (*rm_image)(VaDisplay, VaId);
    int (*get_image)(VaDisplay, VaId, int, int, u32, u32, VaId);
    int (*mk_image)(VaDisplay, VaImageFormat*, int, int, VaImage*);
    VaDisplay dpy;
    int drm;
    bool ready, h264, hevc, vp9;
    u32 slice[64];
} g_va;

static struct {
    void* simple;
    void* pulse;
    void* (*simple_new)(const char*, const char*, int, const char*, const char*, const PaSpec*,
                        const void*, const void*, int*);
    void (*simple_free)(void*);
    int (*simple_write)(void*, const void*, size_t, int*);
} g_pa;

static struct {
    void* lib;
    int (*open)(void**, const char*, int, int);
    int (*set_params)(void*, int, int, u32, u32, int, u32);
    long (*writei)(void*, const void*, unsigned long);
    int (*recover)(void*, int, int);
    int (*close)(void*);
} g_alsa;

static struct {
    void* opus;
    void* (*opus_new)(i32, int, int*);
    int (*opus_decode)(void*, const u8*, i32, f32*, int, int);
    void (*opus_free)(void*);
    void* flac;
    void* (*flac_new)(void);
    int (*flac_init)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*);
    int (*flac_meta)(void*);
    int (*flac_one)(void*);
    int (*flac_finish)(void*);
    void (*flac_delete)(void*);
    void* mpg;
    int (*mpg_init)(void);
    void* (*mpg_new)(const char*, int*);
    int (*mpg_feed)(void*);
    int (*mpg_decode)(void*, const u8*, size_t, u8*, size_t, size_t*);
    int (*mpg_format)(void*, long*, int*, int*);
    int (*mpg_open)(void*, long, int, int);
    void (*mpg_delete)(void*);
    void* aac;
    void* (*aac_open)(int, u32);
    int (*aac_config)(void*, u8**, const u32*);
    int (*aac_fill)(void*, u8**, const u32*, u32*);
    int (*aac_decode)(void*, i16*, const int, const u32);
    void (*aac_close)(void*);
    bool opus_ok, flac_ok, mp3_ok, aac_ok;
} g_snd;

typedef struct Hevc {
    HevcSets sets;
    HevcDpb dpb;
    HevcSlice slice, head;
} Hevc;

typedef struct SoftVideo {
    MediaFormat* fmt;
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    SbVideo* soft;
    int max_w, max_h;
    VaId config, context, surfaces[SURFACES];
    int nsurf, w, h, used;
    int crop_x, crop_y, out_w, out_h;
    bool va, deep;
    Hevc* hevc;
    H264Sps seq;
    H264Pps pic;
    H264Dpb dpb;
    H264Slice slice, head;
    u8 sps[512], pps[256];
    size_t sps_n, pps_n;
    int nal_len;
    u32 refresh;
    VaPicParamH264 hp;
    VaIqH264 hiq;
    VaPicVp9 vp;
    VaSliceVp9 vs;
    VaId vp_ref[8];
    int vp9_show;
    u8 qp, qy, qu, qv;
    i16 seg_q[8];
    bool seg_abs, seg_q_on[8];
} SoftVideo;

typedef VEC(Str) Slices;
typedef VEC(VaId) VaBufs;

typedef struct FlacHead {
    u32 blocksize, sample_rate, channels;
    int assignment;
    u32 bits;
} FlacHead;

typedef struct FlacFrame {
    FlacHead header;
} FlacFrame;

typedef struct Sound {
    MediaFormat* fmt;
    void* dec;
    int kind;
    f32* tmp;
    int cap, got, bits;
    Buf in;
    size_t at;
} Sound;

typedef struct Sink {
    pthread_t th;
    pthread_mutex_t lock;
    bool dead, pulse;
    int rate, channels, frames;
    void (*pull)(void* ud, f32* out, int n);
    void* ud;
    void* pa;
    void* alsa;
} Sink;

static void video_close(void* dec);
static void audio_close(void* dec);

/**
 * Read H.264 parameter sets out of an avcC record.
 * @param v (SoftVideo*)
 * @param conf (Str)
 * @return (bool)
 */
static bool take_avcc(SoftVideo* v, Str conf) {
    if (conf.n < 7 || (u8)conf.p[0] != 1)
        return false;
    v->nal_len = ((u8)conf.p[4] & 3) + 1;
    size_t at  = 6;
    int ns     = (u8)conf.p[5] & 31;
    for (int i = 0; i < ns && at + 2 <= conf.n; i++) {
        size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
        at += 2;
        if (n > conf.n - at)
            return false;
        if (!v->sps_n && n <= sizeof v->sps) {
            memcpy(v->sps, conf.p + at, n);
            v->sps_n = n;
        }
        at += n;
    }
    if (at >= conf.n)
        return v->sps_n > 0;
    int np = (u8)conf.p[at++];
    for (int i = 0; i < np && at + 2 <= conf.n; i++) {
        size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
        at += 2;
        if (n > conf.n - at)
            return false;
        if (!v->pps_n && n <= sizeof v->pps) {
            memcpy(v->pps, conf.p + at, n);
            v->pps_n = n;
        }
        at += n;
    }
    return v->sps_n && v->pps_n;
}

/**
 * Turn the visible window of an NV12 or P010 picture into BGRA; of 10 bits the top 8 are shown.
 * @param v (const SoftVideo*)
 * @param im (const VaImage*)
 * @param map (const void*)
 * @param s (Surface*)
 * @return (void)
 */
static void paint_yuv(const SoftVideo* v, const VaImage* im, const void* map, Surface* s) {
    const int step = im->format.fourcc == VA_FOURCC_P010_ ? 2 : 1;
    const u8* y    = (const u8*)map + im->offsets[0] + step - 1;
    const u8* uv   = (const u8*)map + im->offsets[1] + step - 1;
    for (int row = 0; row < s->h; row++)
        for (int col = 0; col < s->w; col++) {
            const int at = v->crop_x + col, line = v->crop_y + row;
            const u8* c = uv + (line / 2) * (int)im->pitches[1] + (at & ~1) * step;
            const int Y = y[line * (int)im->pitches[0] + at * step] - 16;
            const int U = c[0] - 128;
            const int V = c[step] - 128;
            const int C = 298 * Y;
            int r = (C + 409 * V + 128) >> 8, g = (C - 100 * U - 208 * V + 128) >> 8,
                b                        = (C + 516 * U + 128) >> 8;
            s->px[row * s->stride + col] = 0xff000000u | (u32)CLAMP(r, 0, 255) << 16 |
                                           (u32)CLAMP(g, 0, 255) << 8 | (u32)CLAMP(b, 0, 255);
        }
}

/**
 * Copy a surface into an image of our own, where the driver gives no view of it.
 * @param v (const SoftVideo*)
 * @param surface (VaId)
 * @param im (VaImage*)
 * @param map (void**)
 * @return (bool)
 */
static bool va_copy(const SoftVideo* v, VaId surface, VaImage* im, void** map) {
    VaImageFormat fmt = {.fourcc         = v->deep ? VA_FOURCC_P010_ : VA_FOURCC_NV12_,
                         .byte_order     = 1,
                         .bits_per_pixel = v->deep ? 24 : 12};
    return !g_va.mk_image(g_va.dpy, &fmt, v->w, v->h, im) &&
           !g_va.get_image(g_va.dpy, surface, 0, 0, (u32)v->w, (u32)v->h, im->image_id) &&
           !g_va.map(g_va.dpy, im->buf, map);
}

/**
 * Decode one picture with VA-API and turn the surface into BGRA.
 * @param v (SoftVideo*)
 * @param surface (VaId)
 * @param bufs (VaId*)
 * @param n (int)
 * @param show (bool)
 * @param pts (f64)
 * @param dur (f64)
 * @return (bool)
 */
static bool va_paint(SoftVideo* v, VaId surface, VaId* bufs, int n, bool show, f64 pts, f64 dur) {
    const int e1 = n ? g_va.begin(g_va.dpy, v->context, surface) : 0;
    const int e2 = e1 || !n ? e1 : g_va.render(g_va.dpy, v->context, bufs, n);
    const int e3 = e2 || !n ? e2 : g_va.end(g_va.dpy, v->context);
    const int e4 = e3 || !n ? e3 : g_va.sync(g_va.dpy, surface);
    if (e4)
        return false;
    if (!show)
        return true;
    VaImage im   = {0};
    void* map    = NULL;
    const int d1 = g_va.derive(g_va.dpy, surface, &im);
    const int d2 = d1 ? d1 : g_va.map(g_va.dpy, im.buf, &map);
    bool ok      = d2 == 0;
    if (!ok && !va_copy(v, surface, &im, &map))
        return false;
    Surface* s = surface_new(v->out_w ? v->out_w : v->w, v->out_h ? v->out_h : v->h);
    if (s && map && (im.format.fourcc == VA_FOURCC_NV12_ || im.format.fourcc == VA_FOURCC_P010_))
        paint_yuv(v, &im, map, s);
    g_va.unmap(g_va.dpy, im.buf);
    g_va.rm_image(g_va.dpy, im.image_id);
    const int fw  = v->fmt->w > 0 ? v->fmt->w : v->w;
    const int fh  = v->fmt->h > 0 ? v->fmt->h : v->h;
    MediaFrame* f = s ? media_frame_make(s, fw, fh, pts, dur) : NULL;
    v->out(v->ud, f);
    return f != NULL;
}

/**
 * Submit one VA buffer list and free the buffers.
 * @param v (SoftVideo*)
 * @param surface (VaId)
 * @param bufs (VaId*)
 * @param n (int)
 * @param show (bool)
 * @param p (const MediaPacket*)
 * @return (bool)
 */
static bool va_submit(SoftVideo* v, VaId surface, VaId* bufs, int n, bool show,
                      const MediaPacket* p) {
    const bool ok = va_paint(v, surface, bufs, n, show, p->pts, p->dur);
    for (int i = 0; i < n; i++)
        g_va.rm_buffer(g_va.dpy, bufs[i]);
    return ok;
}

/**
 * Make one VA buffer and put it on a list.
 * @param v (SoftVideo*)
 * @param type (int)
 * @param data (const void*)
 * @param n (size_t)
 * @param bufs (VaBufs*)
 * @return (bool)
 */
static bool va_add(SoftVideo* v, int type, const void* data, size_t n, VaBufs* bufs) {
    VaId id;
    if (g_va.mk_buffer(g_va.dpy, v->context, type, (u32)n, 1, (void*)data, &id))
        return false;
    vec_push(bufs, id);
    return true;
}

/**
 * Submit the buffers of a picture, or only free them when not all were made.
 * @param v (SoftVideo*)
 * @param surface (VaId)
 * @param made (bool)
 * @param bufs (VaBufs*) emptied
 * @param show (bool)
 * @param p (const MediaPacket*)
 * @return (bool)
 */
static bool va_finish(SoftVideo* v, VaId surface, bool made, VaBufs* bufs, bool show,
                      const MediaPacket* p) {
    bool ok = false;
    if (made)
        ok = va_submit(v, surface, bufs->p, (int)bufs->n, show, p);
    else
        for (size_t i = 0; i < bufs->n; i++)
            g_va.rm_buffer(g_va.dpy, bufs->p[i]);
    vec_free(bufs);
    return ok;
}

/**
 * Fill the VA picture parameters and matrices from the parameter sets.
 * @param v (SoftVideo*)
 * @return (void)
 */
static void h264_fill(SoftVideo* v) {
    const H264Sps* q  = &v->seq;
    const H264Pps* r  = &v->pic;
    VaPicParamH264* h = &v->hp;
    memset(h, 0, sizeof *h);
    h->picture_width_in_mbs_minus1                            = (u16)(q->mb_w - 1);
    h->picture_height_in_mbs_minus1                           = (u16)(q->mb_h - 1);
    h->bit_depth_luma_minus8                                  = q->depth_luma;
    h->bit_depth_chroma_minus8                                = q->depth_chroma;
    h->num_ref_frames                                         = q->refs;
    h->seq_fields.bits.chroma_format_idc                      = q->chroma;
    h->seq_fields.bits.residual_colour_transform_flag         = q->separate;
    h->seq_fields.bits.gaps_in_frame_num_value_allowed_flag   = q->gaps;
    h->seq_fields.bits.frame_mbs_only_flag                    = q->frame_only;
    h->seq_fields.bits.mb_adaptive_frame_field_flag           = q->mbaff;
    h->seq_fields.bits.direct_8x8_inference_flag              = q->direct8;
    h->seq_fields.bits.MinLumaBiPredSize8x8                   = 1;
    h->seq_fields.bits.log2_max_frame_num_minus4              = q->log2_frame_num;
    h->seq_fields.bits.pic_order_cnt_type                     = q->poc_type;
    h->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4      = q->log2_poc;
    h->seq_fields.bits.delta_pic_order_always_zero_flag       = q->delta_zero;
    h->pic_init_qp_minus26                                    = r->qp;
    h->pic_init_qs_minus26                                    = r->qs;
    h->chroma_qp_index_offset                                 = r->cq;
    h->second_chroma_qp_index_offset                          = r->cq2;
    h->pic_fields.bits.entropy_coding_mode_flag               = r->cabac;
    h->pic_fields.bits.weighted_pred_flag                     = r->weighted;
    h->pic_fields.bits.weighted_bipred_idc                    = r->bipred;
    h->pic_fields.bits.transform_8x8_mode_flag                = r->t8;
    h->pic_fields.bits.constrained_intra_pred_flag            = r->constrained;
    h->pic_fields.bits.pic_order_present_flag                 = r->pic_order;
    h->pic_fields.bits.redundant_pic_cnt_present_flag         = r->redundant;
    h->pic_fields.bits.deblocking_filter_control_present_flag = r->deblock;
    memset(&v->hiq, 0, sizeof v->hiq);
    memcpy(v->hiq.ScalingList4x4, r->lists.four, sizeof v->hiq.ScalingList4x4);
    memcpy(v->hiq.ScalingList8x8, r->lists.eight, sizeof v->hiq.ScalingList8x8);
}

/**
 * Read the H.264 parameter sets that are kept.
 * @param v (SoftVideo*)
 * @return (bool)
 */
static bool h264_sets(SoftVideo* v) {
    if (!h264_sps(str_n((char*)v->sps, v->sps_n), &v->seq) ||
        !h264_pps(str_n((char*)v->pps, v->pps_n), &v->seq, &v->pic))
        return false;
    v->w = (int)v->seq.mb_w * 16;
    v->h = (int)v->seq.mb_h * 16;
    h264_fill(v);
    return true;
}

/**
 * Describe a reference to VA-API.
 * @param r (const H264Ref*)
 * @return (VaPicH264)
 */
static VaPicH264 va_ref(const H264Ref* r) {
    return (VaPicH264){.picture_id = r->surface,
                       .frame_idx  = r->longterm ? (u32)r->long_idx : r->frame_num,
                       .flags      = r->longterm ? VA_H264_LONG : VA_H264_SHORT,
                       .top_poc    = r->top,
                       .bot_poc    = r->bottom};
}

/**
 * Fill VA entries from the references, unused ones marked so.
 * @param v (const SoftVideo*)
 * @param list (const int*) indexes into the references, NULL: all of them in turn
 * @param n (int)
 * @param out (VaPicH264*)
 * @return (void)
 */
static void va_refs(const SoftVideo* v, const int* list, int n, VaPicH264* out) {
    for (int i = 0; i < n; i++) {
        const int at = list ? list[i] : i;
        out[i]       = at >= 0 && at < v->dpb.n ? va_ref(&v->dpb.ref[at])
                                                : (VaPicH264){.picture_id = VA_INVALID, .flags = 1};
    }
}

/**
 * Fill the prediction weights of one list of a slice.
 * @param s (const H264Slice*)
 * @param l (int)
 * @param luma (i16*)
 * @param luma_offset (i16*)
 * @param chroma (i16 (*)[2])
 * @param chroma_offset (i16 (*)[2])
 * @return (void)
 */
static void va_weights(const H264Slice* s, int l, i16* luma, i16* luma_offset, i16 (*chroma)[2],
                       i16 (*chroma_offset)[2]) {
    for (int i = 0; i < H264_LIST; i++) {
        const H264Weight* w = &s->weight[l][i];
        luma[i]             = w->luma;
        luma_offset[i]      = w->luma_offset;
        for (int j = 0; j < 2; j++) {
            chroma[i][j]        = w->chroma[j];
            chroma_offset[i][j] = w->chroma_offset[j];
        }
    }
}

/**
 * Describe one slice to VA-API.
 * @param v (SoftVideo*)
 * @param current (const H264Ref*)
 * @param size (u32) bytes of the slice
 * @param sl (VaSliceH264*)
 * @return (void)
 */
static void va_slice(SoftVideo* v, const H264Ref* current, u32 size, VaSliceH264* sl) {
    const H264Slice* s = &v->slice;
    int list[2][H264_LIST];
    h264_ref_lists(&v->dpb, &v->seq, s, current, list);
    *sl = (VaSliceH264){.slice_data_size               = size,
                        .slice_data_bit_offset         = (u16)s->header_bits,
                        .first_mb_in_slice             = (u16)s->first_mb,
                        .slice_type                    = s->type,
                        .direct_spatial_mv_pred_flag   = s->direct_spatial,
                        .num_ref_idx_l0_active_minus1  = s->active[0],
                        .num_ref_idx_l1_active_minus1  = s->active[1],
                        .cabac_init_idc                = s->cabac_idc,
                        .slice_qp_delta                = s->qp_delta,
                        .disable_deblocking_filter_idc = s->deblock,
                        .slice_alpha_c0_offset_div2    = s->alpha,
                        .slice_beta_offset_div2        = s->beta};
    va_refs(v, list[0], H264_LIST, sl->RefPicList0);
    va_refs(v, list[1], H264_LIST, sl->RefPicList1);
    if (!s->weighted)
        return;
    sl->luma_log2_weight_denom   = s->luma_denom;
    sl->chroma_log2_weight_denom = s->chroma_denom;
    sl->luma_weight_l0_flag      = s->luma_flag[0];
    sl->luma_weight_l1_flag      = s->luma_flag[1];
    sl->chroma_weight_l0_flag    = s->chroma_flag[0];
    sl->chroma_weight_l1_flag    = s->chroma_flag[1];
    va_weights(s, 0, sl->luma_weight_l0, sl->luma_offset_l0, sl->chroma_weight_l0,
               sl->chroma_offset_l0);
    va_weights(s, 1, sl->luma_weight_l1, sl->luma_offset_l1, sl->chroma_weight_l1,
               sl->chroma_offset_l1);
}

/**
 * Pick a free VA surface.
 * @param v (SoftVideo*)
 * @return (int) index, or -1
 */
static int take_surface(SoftVideo* v) {
    for (int i = 0; i < v->nsurf; i++)
        if (!(v->used & 1 << i)) {
            bool held = false;
            for (int k = 0; v->hevc && k < v->hevc->dpb.n; k++)
                held |= v->hevc->dpb.pic[k].surface == v->surfaces[i];
            for (int k = 0; k < v->dpb.n; k++)
                held |= v->dpb.ref[k].surface == v->surfaces[i];
            for (int k = 0; k < 8; k++)
                held |= v->fmt->codec == CODEC_VP9 && v->vp_ref[k] != VA_INVALID &&
                        v->vp_ref[k] == v->surfaces[i];
            if (!held) {
                v->used |= 1 << i;
                return i;
            }
        }
    return v->nsurf ? 0 : -1;
}

/**
 * Destroy the VA context, surfaces and config, if there are any.
 * @param v (SoftVideo*)
 * @return (void)
 */
static void va_end(SoftVideo* v) {
    if (v->context)
        g_va.rm_context(g_va.dpy, v->context);
    if (v->nsurf)
        g_va.rm_surfaces(g_va.dpy, v->surfaces, v->nsurf);
    if (v->config)
        g_va.rm_config(g_va.dpy, v->config);
    v->context = v->config = 0;
    v->nsurf               = 0;
    v->va                  = false;
}

/**
 * Create the VA config, surfaces and context for the current size.
 * @param v (SoftVideo*)
 * @param profile (int)
 * @return (bool)
 */
static bool va_begin(SoftVideo* v, int profile) {
    const u32 rt   = v->deep ? VA_RT_YUV420_10 : VA_RT_YUV420;
    VaAttr attr[2] = {{VA_CFG_RT, rt}, {VA_CFG_SLICE, VA_SLICE_NORMAL}};
    if (g_va.mk_config(g_va.dpy, profile, VA_VLD, attr, 2, &v->config))
        return false;
    v->nsurf = SURFACES;
    if (g_va.mk_surfaces(g_va.dpy, rt, (u32)v->w, (u32)v->h, v->surfaces, (u32)v->nsurf, NULL, 0) ||
        g_va.mk_context(g_va.dpy, v->config, v->w, v->h, VA_PROGRESSIVE_FLAG, v->surfaces, v->nsurf,
                        &v->context))
        return false;
    v->va = true;
    return true;
}

/**
 * Keep a packet's parameter sets and gather its slices.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param slices (Slices*)
 * @return (void)
 */
static void h264_gather(SoftVideo* v, const MediaPacket* p, Slices* slices) {
    Str data     = str_n(p->data, p->n), nal;
    bool changed = false;
    for (size_t at = 0; media_next_nal(data, &at, v->nal_len, &nal);) {
        const int type = nal.n ? (u8)nal.p[0] & 31 : 0;
        if (type == 7 && nal.n <= sizeof v->sps) {
            memcpy(v->sps, nal.p, nal.n);
            v->sps_n = nal.n;
            changed  = true;
        } else if (type == 8 && nal.n <= sizeof v->pps) {
            memcpy(v->pps, nal.p, nal.n);
            v->pps_n = nal.n;
            changed  = true;
        } else if (type == 1 || type == 5)
            vec_push(slices, nal);
    }
    const int w = v->w, h = v->h;
    if (changed && h264_sets(v) && v->va && (v->w != w || v->h != h)) {
        va_end(v);
        v->dpb.n = 0;
        va_begin(v, VA_PROFILE_H264_HIGH);
    }
}

/**
 * Make the VA buffers of a picture and of its slices.
 * @param v (SoftVideo*)
 * @param slices (const Slices*)
 * @param current (H264Ref*) with its surface
 * @param bufs (VaBufs*)
 * @return (bool)
 */
static bool h264_buffers(SoftVideo* v, const Slices* slices, H264Ref* current, VaBufs* bufs) {
    for (size_t i = 0; i < slices->n; i++) {
        const Str nal = slices->p[i];
        if (!h264_slice(nal, &v->seq, &v->pic, &v->slice))
            return false;
        if (!i) {
            v->head = v->slice;
            h264_order(&v->dpb, &v->seq, &v->head, current);
            v->hp.CurrPic                            = va_ref(current);
            v->hp.CurrPic.flags                      = v->head.ref ? VA_H264_SHORT : 0;
            v->hp.frame_num                          = (u16)v->head.frame_num;
            v->hp.pic_fields.bits.reference_pic_flag = v->head.ref != 0;
            va_refs(v, NULL, H264_REFS, v->hp.ReferenceFrames);
            if (!va_add(v, VA_PIC_PARAM, &v->hp, sizeof v->hp, bufs) ||
                !va_add(v, VA_IQ_MATRIX, &v->hiq, sizeof v->hiq, bufs))
                return false;
        }
        VaSliceH264 sl;
        va_slice(v, current, (u32)nal.n, &sl);
        if (!va_add(v, VA_SLICE_PARAM, &sl, sizeof sl, bufs) ||
            !va_add(v, VA_SLICE_DATA, nal.p, nal.n, bufs))
            return false;
    }
    return true;
}

/**
 * Decode an H.264 packet, one picture of any number of slices.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool h264_decode(SoftVideo* v, const MediaPacket* p, bool show) {
    Slices slices = {0};
    VaBufs bufs   = {0};
    h264_gather(v, p, &slices);
    const int si = slices.n && v->va ? take_surface(v) : -1;
    bool ok      = si >= 0;
    if (ok) {
        H264Ref current = {.surface = v->surfaces[si]};
        const bool made = h264_buffers(v, &slices, &current, &bufs);
        ok              = va_finish(v, v->surfaces[si], made, &bufs, show, p);
        if (ok)
            h264_mark(&v->dpb, &v->seq, &v->head, &current);
        v->used &= ~(1 << si);
    }
    vec_free(&slices);
    return ok;
}

/**
 * Read a VP9 colour config.
 * @param b (Bits*)
 * @param profile (u32)
 * @param sx (u32*)
 * @param sy (u32*)
 * @param depth (u32*)
 * @return (void)
 */
static void vp9_color(Bits* b, u32 profile, u32* sx, u32* sy, u32* depth) {
    *depth = 8;
    if (profile >= 2)
        *depth = bits_get(b, 1) ? 12 : 10;
    const u32 space = bits_get(b, 3);
    *sx = *sy = 1;
    if (space != 7) {
        bits_get(b, 1);
        if (profile == 1 || profile == 3) {
            *sx = bits_get(b, 1);
            *sy = bits_get(b, 1);
            bits_get(b, 1);
        }
    } else {
        *sx = *sy = 0;
        if (profile == 1 || profile == 3)
            bits_get(b, 1);
    }
}

/**
 * Read a VP9 frame size and optional render size.
 * @param b (Bits*)
 * @param w (u32*)
 * @param h (u32*)
 * @return (void)
 */
static void vp9_size(Bits* b, u32* w, u32* h) {
    *w = bits_get(b, 16) + 1;
    *h = bits_get(b, 16) + 1;
    if (bits_get(b, 1)) {
        bits_get(b, 16);
        bits_get(b, 16);
    }
}

/**
 * Read a VP9 signed value of n bits, or 0 when it is absent.
 * @param b (Bits*)
 * @param n (int)
 * @return (i32)
 */
static i32 vp9_s(Bits* b, int n) {
    if (!bits_get(b, 1))
        return 0;
    const i32 v = (i32)bits_get(b, n);
    return bits_get(b, 1) ? -v : v;
}

/**
 * Clamp a VP9 quantizer index to 0..255.
 * @param q (i32)
 * @return (u8)
 */
static u8 vp9_qi(i32 q) { return (u8)(q < 0 ? 0 : q > 255 ? 255 : q); }

/**
 * Skip VP9 segmentation data.
 * @param v (SoftVideo*)
 * @param b (Bits*)
 * @return (void)
 */
static void vp9_seg(SoftVideo* v, Bits* b) {
    v->vp.pic_fields.bits.segmentation_update_map = bits_get(b, 1);
    if (v->vp.pic_fields.bits.segmentation_update_map) {
        for (int i = 0; i < 7; i++)
            v->vp.mb_segment_tree_probs[i] = bits_get(b, 1) ? (u8)bits_get(b, 8) : 255;
        v->vp.pic_fields.bits.segmentation_temporal_update = bits_get(b, 1);
        for (int i = 0; i < 3; i++)
            v->vp.segment_pred_probs[i] =
                v->vp.pic_fields.bits.segmentation_temporal_update && bits_get(b, 1)
                    ? (u8)bits_get(b, 8)
                    : 255;
    }
    if (!bits_get(b, 1))
        return;
    v->seg_abs              = bits_get(b, 1);
    static const int bits[] = {8, 6, 2, 0};
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) {
            const bool on = bits_get(b, 1);
            if (j == 0)
                v->seg_q_on[i] = on;
            if (!on || !bits[j])
                continue;
            const i32 mag = (i32)bits_get(b, bits[j]);
            const i32 val = j < 2 && bits_get(b, 1) ? -mag : mag;
            if (j == 0)
                v->seg_q[i] = (i16)val;
        }
}

/**
 * Read the rest of a VP9 uncompressed header into the VA picture.
 * @param v (SoftVideo*)
 * @param b (Bits*)
 * @param err (u32)
 * @return (void)
 */
static void vp9_tail(SoftVideo* v, Bits* b, u32 err) {
    UNUSED(err);
    v->vp.pic_fields.bits.frame_context_idx = bits_get(b, 2);
    v->vp.filter_level                      = (u8)bits_get(b, 6);
    v->vp.sharpness_level                   = (u8)bits_get(b, 3);
    if (bits_get(b, 1) && bits_get(b, 1)) {
        for (int i = 0; i < 4; i++)
            if (bits_get(b, 1))
                bits_get(b, 7);
        for (int i = 0; i < 2; i++)
            if (bits_get(b, 1))
                bits_get(b, 7);
    }
    const u32 q  = bits_get(b, 8);
    const i32 dy = vp9_s(b, 4), du = vp9_s(b, 4), dv = vp9_s(b, 4);
    v->qp                               = (u8)q;
    v->qy                               = vp9_qi((i32)q + dy);
    v->qu                               = vp9_qi((i32)q + du);
    v->qv                               = vp9_qi((i32)q + dv);
    v->vp.pic_fields.bits.lossless_flag = q == 0 && dy == 0 && du == 0 && dv == 0;
    memset(v->seg_q_on, 0, sizeof v->seg_q_on);
    v->vp.pic_fields.bits.segmentation_enabled = bits_get(b, 1);
    if (v->vp.pic_fields.bits.segmentation_enabled)
        vp9_seg(v, b);
    const u32 sb = ((u32)v->w + 63) / 64;
    u32 min = 0, max = 1, cols = 0, rows = 0;
    while ((64u << min) < sb)
        min++;
    while ((sb >> max) >= 4)
        max++;
    max  = max ? max - 1 : 0;
    cols = min;
    while (cols < max && bits_get(b, 1))
        cols++;
    if (bits_get(b, 1))
        rows = 1 + bits_get(b, 1);
    v->vp.log2_tile_columns            = (u8)cols;
    v->vp.log2_tile_rows               = (u8)rows;
    v->vp.first_partition_size         = (u16)bits_get(b, 16);
    v->vp.frame_header_length_in_bytes = (u8)((b->at + 7) / 8);
}

/**
 * Decode a VP9 uncompressed header far enough for VA-API.
 * @param v (SoftVideo*)
 * @param data (Str)
 * @return (bool)
 */
static bool parse_vp9(SoftVideo* v, Str data) {
    if (data.n < 1)
        return false;
    Bits b = {(const u8*)data.p, data.n, 0};
    if (bits_get(&b, 2) != 2)
        return false;
    const u32 profile = bits_get(&b, 1) | bits_get(&b, 1) << 1;
    if (profile == 3)
        bits_get(&b, 1);
    v->vp9_show = -1;
    if (bits_get(&b, 1)) {
        v->vp9_show = (int)bits_get(&b, 3);
        return true;
    }
    memset(&v->vp, 0, sizeof v->vp);
    const u32 key  = !bits_get(&b, 1);
    const u32 show = bits_get(&b, 1);
    const u32 err  = bits_get(&b, 1);
    u32 w = v->fmt->w, h = v->fmt->h, intra = 0, refresh = 0xff, reset = 0;
    u32 sx = 1, sy = 1, depth = 8;
    if (key) {
        if (bits_get(&b, 24) != 0x498342)
            return false;
        vp9_color(&b, profile, &sx, &sy, &depth);
        vp9_size(&b, &w, &h);
        refresh = 0xff;
    } else {
        intra = show ? 0 : bits_get(&b, 1);
        if (!err)
            reset = bits_get(&b, 2);
        if (intra) {
            if (bits_get(&b, 24) != 0x498342)
                return false;
            if (profile > 0)
                vp9_color(&b, profile, &sx, &sy, &depth);
            refresh = bits_get(&b, 8);
            vp9_size(&b, &w, &h);
        } else {
            refresh = bits_get(&b, 8);
            u32 refs[3], bias[3];
            for (int i = 0; i < 3; i++) {
                refs[i] = bits_get(&b, 3);
                bias[i] = bits_get(&b, 1);
            }
            v->vp.pic_fields.bits.last_ref_frame             = refs[0];
            v->vp.pic_fields.bits.golden_ref_frame           = refs[1];
            v->vp.pic_fields.bits.alt_ref_frame              = refs[2];
            v->vp.pic_fields.bits.last_ref_frame_sign_bias   = bias[0];
            v->vp.pic_fields.bits.golden_ref_frame_sign_bias = bias[1];
            v->vp.pic_fields.bits.alt_ref_frame_sign_bias    = bias[2];
            bool found                                       = false;
            for (int i = 0; i < 3 && !found; i++)
                found = bits_get(&b, 1);
            if (!found) {
                w = bits_get(&b, 16) + 1;
                h = bits_get(&b, 16) + 1;
            }
            if (bits_get(&b, 1)) {
                bits_get(&b, 16);
                bits_get(&b, 16);
            }
            v->vp.pic_fields.bits.allow_high_precision_mv = bits_get(&b, 1);
            v->vp.pic_fields.bits.mcomp_filter_type       = bits_get(&b, 1) ? 4 : bits_get(&b, 2);
        }
    }
    if (!err) {
        v->vp.pic_fields.bits.refresh_frame_context        = bits_get(&b, 1);
        v->vp.pic_fields.bits.frame_parallel_decoding_mode = bits_get(&b, 1);
    } else {
        v->vp.pic_fields.bits.refresh_frame_context        = 0;
        v->vp.pic_fields.bits.frame_parallel_decoding_mode = 1;
    }
    v->vp.pic_fields.bits.reset_frame_context  = reset;
    v->w                                       = (int)w;
    v->h                                       = (int)h;
    v->vp.frame_width                          = (u16)w;
    v->vp.frame_height                         = (u16)h;
    v->vp.profile                              = (u8)profile;
    v->vp.bit_depth                            = (u8)depth;
    v->vp.pic_fields.bits.subsampling_x        = sx;
    v->vp.pic_fields.bits.subsampling_y        = sy;
    v->vp.pic_fields.bits.frame_type           = !key && !intra;
    v->vp.pic_fields.bits.show_frame           = show;
    v->vp.pic_fields.bits.error_resilient_mode = err;
    v->vp.pic_fields.bits.intra_only           = intra;
    for (int i = 0; i < 8; i++)
        v->vp.reference_frames[i] = v->vp_ref[i];
    vp9_tail(v, &b, err);
    v->refresh = refresh;
    return w > 0 && h > 0 && w <= 8192 && h <= 8192;
}

/**
 * Fill VA slice quantizers for one VP9 frame.
 * @param v (SoftVideo*)
 * @return (void)
 */
static void vp9_quant(SoftVideo* v) {
    static const i16 dc_q[256] = {
        4,   8,   8,   9,   10,  11,  12,  12,  13,   14,   15,   16,   17,   18,   19,   19,
        20,  21,  22,  23,  24,  25,  26,  26,  27,   28,   29,   30,   31,   32,   32,   33,
        34,  35,  36,  37,  38,  38,  39,  40,  41,   42,   43,   43,   44,   45,   46,   47,
        48,  48,  49,  50,  51,  52,  53,  53,  54,   55,   56,   57,   57,   58,   59,   60,
        61,  62,  62,  63,  64,  65,  66,  66,  67,   68,   69,   70,   70,   71,   72,   73,
        74,  74,  75,  76,  77,  78,  78,  79,  80,   81,   81,   82,   83,   84,   85,   85,
        87,  88,  90,  92,  93,  95,  96,  98,  99,   101,  102,  104,  105,  107,  108,  110,
        111, 113, 114, 116, 117, 118, 120, 121, 123,  125,  127,  129,  131,  134,  136,  138,
        140, 142, 144, 146, 148, 150, 152, 154, 156,  158,  161,  164,  166,  169,  172,  174,
        177, 180, 182, 185, 187, 190, 192, 195, 199,  202,  205,  208,  211,  214,  217,  220,
        223, 226, 230, 233, 237, 240, 243, 247, 250,  253,  257,  261,  265,  269,  272,  276,
        280, 284, 288, 292, 296, 300, 304, 309, 313,  317,  322,  326,  330,  335,  340,  344,
        349, 354, 359, 364, 369, 374, 379, 384, 389,  395,  400,  406,  411,  417,  423,  429,
        435, 441, 447, 454, 461, 467, 475, 482, 489,  497,  505,  513,  522,  530,  539,  549,
        559, 569, 579, 590, 602, 614, 626, 640, 654,  668,  684,  700,  717,  736,  755,  775,
        796, 819, 843, 869, 896, 925, 955, 988, 1022, 1058, 1098, 1139, 1184, 1232, 1282, 1336};
    static const i16 ac_q[256] = {
        4,    8,    9,    10,   11,   12,   13,   14,   15,   16,   17,   18,   19,   20,   21,
        22,   23,   24,   25,   26,   27,   28,   29,   30,   31,   32,   33,   34,   35,   36,
        37,   38,   39,   40,   41,   42,   43,   44,   45,   46,   47,   48,   49,   50,   51,
        52,   53,   54,   55,   56,   57,   58,   59,   60,   61,   62,   63,   64,   65,   66,
        67,   68,   69,   70,   71,   72,   73,   74,   75,   76,   77,   78,   79,   80,   81,
        82,   83,   84,   85,   86,   87,   88,   89,   90,   91,   92,   93,   94,   95,   96,
        97,   98,   99,   100,  101,  102,  104,  106,  108,  110,  112,  114,  116,  118,  120,
        122,  124,  126,  128,  130,  132,  134,  136,  138,  140,  142,  144,  146,  148,  150,
        152,  155,  158,  161,  164,  167,  170,  173,  176,  179,  182,  185,  188,  191,  194,
        197,  200,  203,  207,  211,  215,  219,  223,  227,  231,  235,  239,  243,  247,  251,
        255,  260,  265,  270,  275,  280,  285,  290,  295,  300,  305,  311,  317,  323,  329,
        335,  341,  347,  353,  359,  366,  373,  380,  387,  394,  401,  408,  416,  424,  432,
        440,  448,  456,  465,  474,  483,  492,  501,  510,  520,  530,  540,  550,  560,  571,
        582,  593,  604,  615,  627,  639,  651,  663,  676,  689,  702,  715,  729,  743,  757,
        771,  786,  801,  816,  832,  848,  864,  881,  898,  915,  933,  951,  969,  988,  1007,
        1026, 1046, 1066, 1087, 1108, 1129, 1151, 1173, 1196, 1219, 1243, 1267, 1292, 1317, 1343,
        1369, 1396, 1423, 1451, 1479, 1508, 1537, 1567, 1597, 1628, 1660, 1692, 1725, 1759, 1793,
        1828};
    memset(&v->vs, 0, sizeof v->vs);
    for (int i = 0; i < 8; i++) {
        i32 q = v->qp;
        if (v->vp.pic_fields.bits.segmentation_enabled && v->seg_q_on[i])
            q = v->seg_abs ? v->seg_q[i] : v->qp + v->seg_q[i];
        const u8 qi                              = vp9_qi(q);
        v->vs.seg_param[i].luma_dc_quant_scale   = dc_q[vp9_qi(qi + (v->qy - v->qp))];
        v->vs.seg_param[i].luma_ac_quant_scale   = ac_q[qi];
        v->vs.seg_param[i].chroma_dc_quant_scale = dc_q[vp9_qi(qi + (v->qu - v->qp))];
        v->vs.seg_param[i].chroma_ac_quant_scale = ac_q[vp9_qi(qi + (v->qv - v->qp))];
    }
}

/**
 * Decode one VP9 frame.
 * @param v (SoftVideo*)
 * @param data (Str)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool vp9_one(SoftVideo* v, Str data, const MediaPacket* p, bool show) {
    if (!parse_vp9(v, data))
        return false;
    if (v->vp9_show >= 0) {
        const VaId s = v->vp_ref[v->vp9_show];
        if (s == VA_INVALID)
            return false;
        return !show || va_submit(v, s, NULL, 0, true, p);
    }
    if (!v->va && !va_begin(v, VA_PROFILE_VP9))
        return false;
    const int si = take_surface(v);
    if (si < 0)
        return false;
    vp9_quant(v);
    v->vs.slice_data_size = (u32)data.n;
    VaId bufs[3];
    int n = 0;
    bool ok =
        !g_va.mk_buffer(g_va.dpy, v->context, VA_PIC_PARAM, sizeof v->vp, 1, &v->vp, &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_PARAM, sizeof v->vs, 1, &v->vs, &bufs[n++]);
    ok = ok && !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_DATA, (u32)data.n, 1, (void*)data.p,
                               &bufs[n++]);
    ok = ok && va_submit(v, v->surfaces[si], bufs, n, show && v->vp.pic_fields.bits.show_frame, p);
    if (ok)
        for (int i = 0; i < 8; i++)
            if (v->refresh & 1u << i)
                v->vp_ref[i] = v->surfaces[si];
    v->used &= ~(1 << si);
    return ok;
}

/**
 * Decode a VP9 packet, including a superframe.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool vp9_decode(SoftVideo* v, const MediaPacket* p, bool show) {
    Str data = str_n(p->data, p->n);
    if (data.n < 1)
        return false;
    const u8* b = (const u8*)data.p;
    if (b[data.n - 1] >> 5 != 6)
        return vp9_one(v, data, p, show);
    const u8 mark = b[data.n - 1];
    const u32 mag = (mark >> 3 & 3) + 1, frames = (mark & 7) + 1;
    const size_t idx = 2 + mag * frames;
    if (data.n < idx || b[data.n - idx] != mark)
        return false;
    size_t left = data.n - idx, off = 0;
    u32 sizes[8], sum               = 0;
    for (u32 i = 0; i < frames; i++) {
        u32 sz = 0;
        for (u32 k = 0; k < mag; k++)
            sz |= (u32)b[data.n - idx + 1 + i * mag + k] << (8 * k);
        sizes[i] = sz;
        sum += sz;
    }
    if (sum != left)
        return false;
    for (u32 i = 0; i < frames; i++) {
        if (!vp9_one(v, str_n(data.p + off, sizes[i]), p, show))
            return false;
        off += sizes[i];
    }
    return true;
}

/**
 * Keep the parameter sets of an hvcC record.
 * @param v (SoftVideo*)
 * @param conf (Str)
 * @return (void)
 */
static void take_hvcc(SoftVideo* v, Str conf) {
    if (conf.n < 23)
        return;
    v->nal_len = ((u8)conf.p[21] & 3) + 1;
    size_t at  = 23;
    for (int i = 0; i < (u8)conf.p[22] && at + 3 <= conf.n; i++) {
        const int count = (u8)conf.p[at + 1] << 8 | (u8)conf.p[at + 2];
        at += 3;
        for (int k = 0; k < count && at + 2 <= conf.n; k++) {
            const size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
            at += 2;
            if (n > conf.n - at)
                return;
            hevc_params(&v->hevc->sets, str_n(conf.p + at, n));
            at += n;
        }
    }
}

/**
 * Fill the sizes of the tiles, in coding tree blocks.
 * @param sps (const HevcSps*)
 * @param pps (const HevcPps*)
 * @param e (VaPicParamHevc*)
 * @return (void)
 */
static void hevc_tiles(const HevcSps* sps, const HevcPps* pps, VaPicParamHevc* e) {
    const u32 side = 1u << (sps->log2_min_cb + sps->diff_cb);
    const u32 wide = (sps->w + side - 1) / side, high = (sps->h + side - 1) / side;
    e->num_tile_columns_minus1 = (u8)(pps->cols - 1);
    e->num_tile_rows_minus1    = (u8)(pps->rows - 1);
    for (u32 i = 0; i + 1 < pps->cols && i < 19; i++)
        e->column_width_minus1[i] =
            (u16)((pps->uniform ? (i + 1) * wide / pps->cols - i * wide / pps->cols
                                : pps->col_w[i]) -
                  1);
    for (u32 i = 0; i + 1 < pps->rows && i < 21; i++)
        e->row_height_minus1[i] =
            (u16)((pps->uniform ? (i + 1) * high / pps->rows - i * high / pps->rows
                                : pps->row_h[i]) -
                  1);
}

/**
 * Fill what the VA picture parameters take from the sequence.
 * @param s (const HevcSps*)
 * @param e (VaPicParamHevc*)
 * @return (void)
 */
static void hevc_sequence(const HevcSps* s, VaPicParamHevc* e) {
    e->pic_width_in_luma_samples                                 = (u16)s->w;
    e->pic_height_in_luma_samples                                = (u16)s->h;
    e->pic_fields.bits.chroma_format_idc                         = 1;
    e->pic_fields.bits.pcm_enabled_flag                          = s->pcm;
    e->pic_fields.bits.scaling_list_enabled_flag                 = s->scaled;
    e->pic_fields.bits.amp_enabled_flag                          = s->amp;
    e->pic_fields.bits.strong_intra_smoothing_enabled_flag       = s->smoothing;
    e->pic_fields.bits.pcm_loop_filter_disabled_flag             = s->pcm_unfiltered;
    e->sps_max_dec_pic_buffering_minus1                          = s->dpb;
    e->bit_depth_luma_minus8                                     = s->depth;
    e->bit_depth_chroma_minus8                                   = s->depth;
    e->pcm_sample_bit_depth_luma_minus1                          = s->pcm_luma;
    e->pcm_sample_bit_depth_chroma_minus1                        = s->pcm_chroma;
    e->log2_min_luma_coding_block_size_minus3                    = (u8)(s->log2_min_cb - 3);
    e->log2_diff_max_min_luma_coding_block_size                  = s->diff_cb;
    e->log2_min_transform_block_size_minus2                      = (u8)(s->log2_min_tb - 2);
    e->log2_diff_max_min_transform_block_size                    = s->diff_tb;
    e->log2_min_pcm_luma_coding_block_size_minus3                = s->pcm ? s->log2_min_pcm - 3 : 0;
    e->log2_diff_max_min_pcm_luma_coding_block_size              = s->diff_pcm;
    e->max_transform_hierarchy_depth_intra                       = s->hier_intra;
    e->max_transform_hierarchy_depth_inter                       = s->hier_inter;
    e->slice_parsing_fields.bits.long_term_ref_pics_present_flag = s->long_present;
    e->slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag   = s->tmvp;
    e->slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag = s->sao;
    e->log2_max_pic_order_cnt_lsb_minus4                             = (u8)(s->log2_poc - 4);
    e->num_short_term_ref_pic_sets                                   = s->nsets;
    e->num_long_term_ref_pic_sps                                     = s->nlong;
}

/**
 * Fill what the VA picture parameters take from the picture parameter set.
 * @param p (const HevcPps*)
 * @param e (VaPicParamHevc*)
 * @return (void)
 */
static void hevc_picture(const HevcPps* p, VaPicParamHevc* e) {
    e->pic_fields.bits.transform_skip_enabled_flag                           = p->transform_skip;
    e->pic_fields.bits.sign_data_hiding_enabled_flag                         = p->sign_hiding;
    e->pic_fields.bits.constrained_intra_pred_flag                           = p->constrained;
    e->pic_fields.bits.cu_qp_delta_enabled_flag                              = p->cu_qp;
    e->pic_fields.bits.weighted_pred_flag                                    = p->weighted;
    e->pic_fields.bits.weighted_bipred_flag                                  = p->bipred;
    e->pic_fields.bits.transquant_bypass_enabled_flag                        = p->bypass;
    e->pic_fields.bits.tiles_enabled_flag                                    = p->tiles;
    e->pic_fields.bits.entropy_coding_sync_enabled_flag                      = p->entropy;
    e->pic_fields.bits.pps_loop_filter_across_slices_enabled_flag            = p->slices_filtered;
    e->pic_fields.bits.loop_filter_across_tiles_enabled_flag                 = p->tiles_filtered;
    e->init_qp_minus26                                                       = p->qp;
    e->diff_cu_qp_delta_depth                                                = p->cu_qp_depth;
    e->pps_cb_qp_offset                                                      = p->cb;
    e->pps_cr_qp_offset                                                      = p->cr;
    e->log2_parallel_merge_level_minus2                                      = p->merge_level;
    e->slice_parsing_fields.bits.lists_modification_present_flag             = p->list_mods;
    e->slice_parsing_fields.bits.cabac_init_present_flag                     = p->cabac_init;
    e->slice_parsing_fields.bits.output_flag_present_flag                    = p->output_flag;
    e->slice_parsing_fields.bits.dependent_slice_segments_enabled_flag       = p->dependent;
    e->slice_parsing_fields.bits.pps_slice_chroma_qp_offsets_present_flag    = p->chroma_offsets;
    e->slice_parsing_fields.bits.deblocking_filter_override_enabled_flag     = p->deblock_override;
    e->slice_parsing_fields.bits.pps_disable_deblocking_filter_flag          = p->deblock_off;
    e->slice_parsing_fields.bits.slice_segment_header_extension_present_flag = p->extension;
    e->num_ref_idx_l0_default_active_minus1                                  = (u8)(p->refs[0] - 1);
    e->num_ref_idx_l1_default_active_minus1                                  = (u8)(p->refs[1] - 1);
    e->pps_beta_offset_div2                                                  = p->beta;
    e->pps_tc_offset_div2                                                    = p->tc;
    e->num_extra_slice_header_bits                                           = p->extra_bits;
}

/**
 * Fill the VA picture parameters of the picture that begins.
 * @param v (const SoftVideo*)
 * @param current (const HevcPic*)
 * @param e (VaPicParamHevc*)
 * @return (void)
 */
static void hevc_fill(const SoftVideo* v, const HevcPic* current, VaPicParamHevc* e) {
    const Hevc* h      = v->hevc;
    const HevcPps* pps = &h->sets.pps[h->head.pps_id];
    const HevcSps* sps = &h->sets.sps[pps->sps_id];
    const u8 nut       = h->head.nut;
    memset(e, 0, sizeof *e);
    hevc_sequence(sps, e);
    hevc_picture(pps, e);
    hevc_tiles(sps, pps, e);
    e->CurrPic = (VaPicHevc){.picture_id = current->surface, .pic_order_cnt = current->poc};
    for (int i = 0; i < 15; i++)
        e->ReferenceFrames[i] = i < h->dpb.n ? (VaPicHevc){.picture_id    = h->dpb.pic[i].surface,
                                                           .pic_order_cnt = h->dpb.pic[i].poc,
                                                           .flags         = h->dpb.pic[i].flags}
                                             : (VaPicHevc){.picture_id = VA_INVALID, .flags = 1};
    e->slice_parsing_fields.bits.RapPicFlag   = nut >= 16 && nut <= 23;
    e->slice_parsing_fields.bits.IdrPicFlag   = nut == 19 || nut == 20;
    e->slice_parsing_fields.bits.IntraPicFlag = nut >= 16 && nut <= 23;
    e->st_rps_bits                            = h->head.set_bits;
}

/**
 * Describe one slice segment to VA-API.
 * @param v (const SoftVideo*)
 * @param size (u32) bytes of the NAL unit
 * @param last (bool) of its picture
 * @param sl (VaSliceHevc*)
 * @return (void)
 */
static void hevc_va_slice(const SoftVideo* v, u32 size, bool last, VaSliceHevc* sl) {
    const HevcSlice* s = &v->hevc->slice;
    *sl                = (VaSliceHevc){.slice_data_size                = size,
                                       .slice_data_byte_offset         = s->header_bytes,
                                       .slice_segment_address          = s->address,
                                       .collocated_ref_idx             = s->collocated,
                                       .num_ref_idx_l0_active_minus1   = (u8)(s->active[0] - 1),
                                       .num_ref_idx_l1_active_minus1   = (u8)(s->active[1] - 1),
                                       .slice_qp_delta                 = s->qp_delta,
                                       .slice_cb_qp_offset             = s->cb,
                                       .slice_cr_qp_offset             = s->cr,
                                       .slice_beta_offset_div2         = s->beta,
                                       .slice_tc_offset_div2           = s->tc,
                                       .luma_log2_weight_denom         = s->luma_denom,
                                       .delta_chroma_log2_weight_denom = s->chroma_denom,
                                       .five_minus_max_num_merge_cand  = s->merge_left};
    hevc_ref_lists(&v->hevc->dpb, s, sl->RefPicList);
    sl->LongSliceFlags.fields.LastSliceOfPic                               = last;
    sl->LongSliceFlags.fields.dependent_slice_segment_flag                 = s->dependent;
    sl->LongSliceFlags.fields.slice_type                                   = s->type;
    sl->LongSliceFlags.fields.color_plane_id                               = s->color;
    sl->LongSliceFlags.fields.slice_sao_luma_flag                          = s->sao_luma;
    sl->LongSliceFlags.fields.slice_sao_chroma_flag                        = s->sao_chroma;
    sl->LongSliceFlags.fields.mvd_l1_zero_flag                             = s->mvd_l1_zero;
    sl->LongSliceFlags.fields.cabac_init_flag                              = s->cabac_init;
    sl->LongSliceFlags.fields.slice_temporal_mvp_enabled_flag              = s->tmvp;
    sl->LongSliceFlags.fields.slice_deblocking_filter_disabled_flag        = s->deblock_off;
    sl->LongSliceFlags.fields.collocated_from_l0_flag                      = s->collocated_l0;
    sl->LongSliceFlags.fields.slice_loop_filter_across_slices_enabled_flag = s->filtered;
    memcpy(sl->delta_luma_weight_l0, s->weights[0].luma, sizeof s->weights[0].luma);
    memcpy(sl->luma_offset_l0, s->weights[0].luma_offset, sizeof s->weights[0].luma_offset);
    memcpy(sl->delta_chroma_weight_l0, s->weights[0].chroma, sizeof s->weights[0].chroma);
    memcpy(sl->ChromaOffsetL0, s->weights[0].chroma_offset, sizeof s->weights[0].chroma_offset);
    memcpy(sl->delta_luma_weight_l1, s->weights[1].luma, sizeof s->weights[1].luma);
    memcpy(sl->luma_offset_l1, s->weights[1].luma_offset, sizeof s->weights[1].luma_offset);
    memcpy(sl->delta_chroma_weight_l1, s->weights[1].chroma, sizeof s->weights[1].chroma);
    memcpy(sl->ChromaOffsetL1, s->weights[1].chroma_offset, sizeof s->weights[1].chroma_offset);
}

/**
 * Make the VA buffers of a picture and of its slices.
 * @param v (SoftVideo*)
 * @param slices (const Slices*)
 * @param current (const HevcPic*)
 * @param bufs (VaBufs*)
 * @return (bool)
 */
static bool hevc_buffers(SoftVideo* v, const Slices* slices, const HevcPic* current, VaBufs* bufs) {
    Hevc* h            = v->hevc;
    const HevcPps* pps = &h->sets.pps[h->head.pps_id];
    VaPicParamHevc e;
    VaIqHevc iq = {0};
    hevc_fill(v, current, &e);
    memcpy(&iq, pps->scaled ? &pps->lists : &h->sets.sps[pps->sps_id].lists, sizeof(HevcLists));
    if (!va_add(v, VA_PIC_PARAM, &e, sizeof e, bufs) ||
        !va_add(v, VA_IQ_MATRIX, &iq, sizeof iq, bufs))
        return false;
    for (size_t i = 0; i < slices->n; i++) {
        const Str nal = slices->p[i];
        VaSliceHevc sl;
        if (!hevc_slice(nal, &h->sets, &h->slice) || h->slice.pps_id != h->head.pps_id)
            return false;
        hevc_va_slice(v, (u32)nal.n, i + 1 == slices->n, &sl);
        if (!va_add(v, VA_SLICE_PARAM, &sl, sizeof sl, bufs) ||
            !va_add(v, VA_SLICE_DATA, nal.p, nal.n, bufs))
            return false;
    }
    return true;
}

/**
 * Keep a packet's parameter sets and gather its slices.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param slices (Slices*)
 * @return (void)
 */
static void hevc_gather(SoftVideo* v, const MediaPacket* p, Slices* slices) {
    Str data = str_n(p->data, p->n), nal;
    for (size_t at = 0; media_next_nal(data, &at, v->nal_len, &nal);) {
        if (nal.n < 3 || (nal.p[0] & 1) || (u8)nal.p[1] >> 3)
            continue;
        const int type = (u8)nal.p[0] >> 1 & 63;
        if (type < 22 && (type < 10 || type >= 16))
            vec_push(slices, nal);
        else if (type == 36 || type == 37)
            v->hevc->dpb.running = false;
        else
            hevc_params(&v->hevc->sets, nal);
    }
}

/**
 * Take a sequence's size and depth, remaking the VA context if needed.
 * @param v (SoftVideo*)
 * @param sps (const HevcSps*)
 * @return (bool)
 */
static bool hevc_shape(SoftVideo* v, const HevcSps* sps) {
    const bool deep = sps->depth > 0;
    if (v->va && (v->w != (int)sps->w || v->h != (int)sps->h || v->deep != deep)) {
        va_end(v);
        v->hevc->dpb.n       = 0;
        v->hevc->dpb.running = false;
    }
    v->w      = (int)sps->w;
    v->h      = (int)sps->h;
    v->deep   = deep;
    v->crop_x = (int)sps->crop[0];
    v->crop_y = (int)sps->crop[2];
    v->out_w  = (int)(sps->w - sps->crop[0] - sps->crop[1]);
    v->out_h  = (int)(sps->h - sps->crop[2] - sps->crop[3]);
    if (v->va || va_begin(v, deep ? VA_PROFILE_HEVC_10 : VA_PROFILE_HEVC))
        return true;
    va_end(v);
    return false;
}

/**
 * Decode the picture whose slices were gathered.
 * @param v (SoftVideo*)
 * @param slices (const Slices*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool) false: there is no picture to show
 */
static bool hevc_one(SoftVideo* v, const Slices* slices, const MediaPacket* p, bool show) {
    Hevc* h = v->hevc;
    if (!slices->n || !hevc_slice(slices->p[0], &h->sets, &h->head) || !h->head.first)
        return false;
    const HevcSps* sps = &h->sets.sps[h->sets.pps[h->head.pps_id].sps_id];
    HevcPic current;
    if (!hevc_shape(v, sps) || !hevc_start(&h->dpb, sps, &h->head, &current))
        return false;
    const int si = take_surface(v);
    if (si < 0)
        return false;
    current.surface = v->surfaces[si];
    h->slice        = h->head;
    VaBufs bufs     = {0};
    const bool made = hevc_buffers(v, slices, &current, &bufs);
    const bool ok   = va_finish(v, current.surface, made, &bufs, show && h->head.output, p);
    if (ok)
        hevc_keep(&h->dpb, &h->head, &current);
    v->used &= ~(1 << si);
    return ok && (!show || h->head.output);
}

/**
 * Decode an HEVC packet, one picture of any number of slice segments.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool hevc_decode(SoftVideo* v, const MediaPacket* p, bool show) {
    Slices slices = {0};
    hevc_gather(v, p, &slices);
    const bool ok = hevc_one(v, &slices, p, show);
    vec_free(&slices);
    return ok;
}

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool can(MediaCodec c) {
    switch (c) {
    case CODEC_VP8:
    case CODEC_AV1:
        return true;
    case CODEC_H264:
        return g_va.h264;
    case CODEC_HEVC:
        return g_va.hevc;
    case CODEC_VP9:
        return g_va.vp9;
    case CODEC_AAC:
        return g_snd.aac_ok;
    case CODEC_MP3:
        return g_snd.mp3_ok;
    case CODEC_OPUS:
        return g_snd.opus_ok;
    case CODEC_FLAC:
        return g_snd.flac_ok;
    default:
        return false;
    }
}

/**
 * MediaPlatform.video_open.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* video_open(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    if (!can(f->codec) || f->w < 1 || f->h < 1)
        return NULL;
    SoftVideo* v = xcalloc(1, sizeof *v);
    v->fmt       = media_format_ref((MediaFormat*)f);
    v->out       = out;
    v->ud        = ud;
    v->w         = f->w;
    v->h         = f->h;
    v->nal_len   = 4;
    for (int i = 0; i < 8; i++)
        v->vp_ref[i] = VA_INVALID;
    v->vp9_show = -1;
    if (f->codec == CODEC_VP8 || f->codec == CODEC_AV1)
        v->soft = decoder_video_open(f->codec == CODEC_VP8 ? IMAGE_VP8 : IMAGE_AV1);
    else {
        const int profile = f->codec == CODEC_H264   ? VA_PROFILE_H264_HIGH
                            : f->codec == CODEC_HEVC ? VA_PROFILE_HEVC
                                                     : VA_PROFILE_VP9;
        if (f->codec == CODEC_H264) {
            take_avcc(v, buf_str(&f->config));
            h264_sets(v);
            if (!va_begin(v, profile) && !va_begin(v, VA_PROFILE_H264_MAIN) &&
                !va_begin(v, VA_PROFILE_H264_CB)) {
                video_close(v);
                return NULL;
            }
        } else if (f->codec == CODEC_HEVC) {
            v->hevc = xcalloc(1, sizeof *v->hevc);
            take_hvcc(v, buf_str(&f->config));
        }
    }
    return v;
}

/**
 * MediaPlatform.video_decode.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool video_decode(void* dec, const MediaPacket* p, bool show) {
    SoftVideo* v = dec;
    if (v->soft)
        return media_soft_decode(v->soft, v->fmt, v->out, v->ud, p, show);
    if (v->fmt->codec == CODEC_VP9)
        return vp9_decode(v, p, show);
    if (v->fmt->codec == CODEC_HEVC)
        return hevc_decode(v, p, show);
    if (!v->va)
        return false;
    return h264_decode(v, p, show);
}

/**
 * MediaPlatform.video_size.
 * @param dec (void*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
static void video_size(void* dec, int w, int h) {
    SoftVideo* v = dec;
    v->max_w     = w;
    v->max_h     = h;
}

/**
 * MediaPlatform.video_wait: what follows may be from somewhere else in the stream.
 * @param dec (void*)
 * @return (void)
 */
static void video_wait(void* dec) {
    SoftVideo* v = dec;
    if (v->hevc)
        v->hevc->dpb.running = false;
}

/**
 * MediaPlatform.video_close.
 * @param dec (void*)
 * @return (void)
 */
static void video_close(void* dec) {
    SoftVideo* v = dec;
    if (!v)
        return;
    va_end(v);
    decoder_video_close(v->soft);
    media_format_unref(v->fmt);
    free(v->hevc);
    free(v);
}

/**
 * Convert 16-bit PCM to float.
 * @param in (const i16*)
 * @param n (int)
 * @param out (f32*)
 * @return (void)
 */
static void from_s16(const i16* in, int n, f32* out) {
    for (int i = 0; i < n; i++)
        out[i] = (f32)in[i] / 32768.f;
}

/**
 * Feed the FLAC decoder from the bytes at hand.
 * @param dec (const void*)
 * @param buffer (u8*)
 * @param bytes (size_t*)
 * @param ud (void*)
 * @return (int)
 */
static int flac_read(const void* dec, u8* buffer, size_t* bytes, void* ud) {
    Sound* a = ud;
    UNUSED(dec);
    const size_t left = a->in.n > a->at ? a->in.n - a->at : 0;
    const size_t n    = MIN(*bytes, left);
    if (!n) {
        *bytes = 0;
        return FLAC_READ_END;
    }
    memcpy(buffer, a->in.p + a->at, n);
    a->at += n;
    *bytes = n;
    return FLAC_READ_OK;
}

/**
 * Take one decoded FLAC frame into the sound buffer.
 * @param dec (const void*)
 * @param frame (const FlacFrame*)
 * @param buffer (const i32* const*)
 * @param ud (void*)
 * @return (int)
 */
static int flac_write(const void* dec, const FlacFrame* frame, const i32* const* buffer, void* ud) {
    Sound* a    = ud;
    const int n = (int)frame->header.blocksize, ch = (int)frame->header.channels;
    const int bits = (int)frame->header.bits;
    UNUSED(dec);
    if (n < 1 || ch < 1 || bits < 1)
        return 1;
    if (n > a->cap) {
        a->cap = n;
        a->tmp = xreallocarray(a->tmp, (size_t)n, (size_t)ch * sizeof(f32));
    }
    const f32 scale = 1.f / (f32)(1u << (bits - 1));
    for (int i = 0; i < n; i++)
        for (int c = 0; c < ch; c++)
            a->tmp[i * ch + c] = (f32)buffer[c][i] * scale;
    a->got  = n;
    a->bits = bits;
    return FLAC_WRITE_OK;
}

/**
 * Ignore a FLAC decoder error; the next decode reports it.
 * @param dec (const void*)
 * @param status (int)
 * @param ud (void*)
 * @return (void)
 */
static void flac_error(const void* dec, int status, void* ud) {
    UNUSED(dec);
    UNUSED(status);
    UNUSED(ud);
}

/**
 * Start a FLAC decoder and give it the STREAMINFO of the track.
 * @param a (Sound*)
 * @return (bool)
 */
static bool flac_open(Sound* a) {
    if (a->fmt->config.n < 34)
        return false;
    a->dec = g_snd.flac_new();
    if (!a->dec)
        return false;
    const u8 head[8] = {'f', 'L', 'a', 'C', 0x80, 0, 0, 34};
    buf_put(&a->in, head, sizeof head);
    buf_put(&a->in, a->fmt->config.p, 34);
    if (g_snd.flac_init(a->dec, flac_read, NULL, NULL, NULL, NULL, flac_write, NULL, flac_error,
                        a) ||
        !g_snd.flac_meta(a->dec)) {
        g_snd.flac_delete(a->dec);
        a->dec = NULL;
        return false;
    }
    return true;
}

/**
 * MediaPlatform.audio_open.
 * @param f (const MediaFormat*)
 * @return (void*)
 */
static void* audio_open(const MediaFormat* f) {
    if (!can(f->codec) || f->codec < CODEC_AAC)
        return NULL;
    Sound* a = xcalloc(1, sizeof *a);
    a->fmt   = media_format_ref((MediaFormat*)f);
    a->kind  = f->codec;
    a->cap   = 8192;
    a->tmp   = xcalloc((size_t)a->cap * (size_t)MAX(f->channels, 1), sizeof(f32));
    int err  = 0;
    if (f->codec == CODEC_OPUS)
        a->dec = g_snd.opus_new(f->rate > 0 ? f->rate : 48000, f->channels, &err);
    else if (f->codec == CODEC_AAC) {
        a->dec   = g_snd.aac_open(0, 1);
        u8* conf = (u8*)f->config.p;
        u32 n    = (u32)f->config.n;
        if (!a->dec || (n && g_snd.aac_config(a->dec, &conf, &n))) {
            if (a->dec)
                g_snd.aac_close(a->dec);
            a->dec = NULL;
        }
    } else if (f->codec == CODEC_MP3) {
        a->dec = g_snd.mpg_new(NULL, &err);
        if (a->dec)
            g_snd.mpg_feed(a->dec);
    } else if (f->codec == CODEC_FLAC && !flac_open(a))
        a->dec = NULL;
    if (!a->dec) {
        audio_close(a);
        return NULL;
    }
    return a;
}

/**
 * MediaPlatform.audio_decode.
 * @param dec (void*)
 * @param packet (Str)
 * @param out (f32*)
 * @param cap (int)
 * @return (int)
 */
static int audio_decode(void* dec, Str packet, f32* out, int cap) {
    Sound* a = dec;
    if (!packet.n)
        return -1;
    if (a->kind == CODEC_OPUS)
        return g_snd.opus_decode(a->dec, (const u8*)packet.p, (i32)packet.n, out, cap, 0);
    if (a->kind == CODEC_AAC) {
        u8* in = (u8*)packet.p;
        u32 n = (u32)packet.n, left = n;
        i16 pcm[8192];
        if (g_snd.aac_fill(a->dec, &in, &n, &left) ||
            g_snd.aac_decode(a->dec, pcm, (int)ARRAY_LEN(pcm), 0))
            return -1;
        const int frames = MIN(cap, 1024);
        from_s16(pcm, frames * a->fmt->channels, out);
        return frames;
    }
    if (a->kind == CODEC_MP3) {
        u8 raw[16384];
        size_t got = 0, total = 0;
        const u8* in = (const u8*)packet.p;
        size_t n     = packet.n;
        int r        = 0;
        do {
            got = 0;
            r   = g_snd.mpg_decode(a->dec, in, n, raw + total, sizeof raw - total, &got);
            in  = NULL;
            n   = 0;
            total += got;
        } while ((r == MPG_NEW_FORMAT || (r == 0 && got)) && total + 4 < sizeof raw);
        if (r < 0 && r != MPG_NEW_FORMAT && r != MPG_NEED_MORE && r != MPG_DONE)
            return -1;
        long rate;
        int ch, enc;
        g_snd.mpg_format(a->dec, &rate, &ch, &enc);
        const int frames = (int)(total / (sizeof(i16) * (size_t)MAX(a->fmt->channels, 1)));
        from_s16((i16*)raw, MIN(frames, cap) * a->fmt->channels, out);
        return MIN(frames, cap);
    }
    if (a->kind == CODEC_FLAC) {
        buf_put(&a->in, packet.p, packet.n);
        a->got = 0;
        for (int i = 0; i < 8 && !a->got; i++)
            if (!g_snd.flac_one(a->dec))
                return -1;
        if (!a->got)
            return 0;
        const int frames = MIN(a->got, cap);
        memcpy(out, a->tmp, (size_t)frames * (size_t)a->fmt->channels * sizeof(f32));
        if (a->at > 4096 && a->at == a->in.n) {
            a->in.n = 0;
            a->at   = 0;
        }
        return frames;
    }
    return -1;
}

/**
 * MediaPlatform.audio_close.
 * @param dec (void*)
 * @return (void)
 */
static void audio_close(void* dec) {
    Sound* a = dec;
    if (a->kind == CODEC_OPUS && a->dec)
        g_snd.opus_free(a->dec);
    else if (a->kind == CODEC_AAC && a->dec)
        g_snd.aac_close(a->dec);
    else if (a->kind == CODEC_MP3 && a->dec)
        g_snd.mpg_delete(a->dec);
    else if (a->kind == CODEC_FLAC && a->dec) {
        g_snd.flac_finish(a->dec);
        g_snd.flac_delete(a->dec);
    }
    media_format_unref(a->fmt);
    buf_free(&a->in);
    free(a->tmp);
    free(a);
}

/**
 * Pull samples until the sink is closed.
 * @param ud (void*)
 * @return (void*)
 */
static void* sink_run(void* ud) {
    Sink* s            = ud;
    f32* buf           = xcalloc((size_t)s->frames * (size_t)s->channels, sizeof(f32));
    const size_t bytes = (size_t)s->frames * (size_t)s->channels * sizeof(f32);
    while (!s->dead) {
        s->pull(s->ud, buf, s->frames);
        if (s->pulse)
            g_pa.simple_write(s->pa, buf, bytes, NULL);
        else {
            long n = g_alsa.writei(s->alsa, buf, (unsigned long)s->frames);
            if (n < 0)
                g_alsa.recover(s->alsa, (int)n, 1);
        }
    }
    free(buf);
    return NULL;
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void sink_close(void* sink) {
    Sink* s = sink;
    pthread_mutex_lock(&s->lock);
    s->dead = true;
    pthread_mutex_unlock(&s->lock);
    pthread_join(s->th, NULL);
    if (s->pa)
        g_pa.simple_free(s->pa);
    if (s->alsa)
        g_alsa.close(s->alsa);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

/**
 * MediaPlatform.sink_open.
 * @param rate (int)
 * @param channels (int)
 * @param pull (void (*)(void* ud, f32* out, int n))
 * @param ud (void*)
 * @param latency (f64*)
 * @return (void*)
 */
static void* sink_open(int rate, int channels, void (*pull)(void* ud, f32* out, int n), void* ud,
                       f64* latency) {
    if (rate < 1 || channels < 1)
        return NULL;
    Sink* s     = xcalloc(1, sizeof *s);
    s->rate     = rate;
    s->channels = channels;
    s->frames   = MAX((int)(rate * (*latency > 0 ? *latency : 20) / 1000), 64);
    s->pull     = pull;
    s->ud       = ud;
    pthread_mutex_init(&s->lock, NULL);
    PaSpec spec = {PA_FLOAT32LE, (u32)rate, (u8)channels};
    if (g_pa.simple_new)
        s->pa = g_pa.simple_new(NULL, "gigabrowse", PA_STREAM_PLAY, NULL, "playback", &spec, NULL,
                                NULL, NULL);
    s->pulse = s->pa != NULL;
    if (!s->pulse && g_alsa.open) {
        if (g_alsa.open(&s->alsa, "default", ALSA_PLAY, 0) ||
            g_alsa.set_params(s->alsa, ALSA_FLOAT_LE, ALSA_RW, (u32)channels, (u32)rate, 1,
                              (u32)(*latency > 0 ? *latency * 1000 : 20000))) {
            if (s->alsa)
                g_alsa.close(s->alsa);
            pthread_mutex_destroy(&s->lock);
            free(s);
            return NULL;
        }
    } else if (!s->pulse) {
        pthread_mutex_destroy(&s->lock);
        free(s);
        return NULL;
    }
    if (pthread_create(&s->th, NULL, sink_run, s)) {
        s->dead = true;
        if (s->pa)
            g_pa.simple_free(s->pa);
        if (s->alsa)
            g_alsa.close(s->alsa);
        pthread_mutex_destroy(&s->lock);
        free(s);
        return NULL;
    }
    *latency = 1000.0 * s->frames / rate + 12;
    return s;
}

/**
 * Open VA-API on a render node and note which codecs it can decode.
 * @return (void)
 */
static void va_probe(void) {
    static const char* const va_names[]  = {"vaInitialize",          "vaTerminate",
                                            "vaMaxNumProfiles",      "vaQueryConfigProfiles",
                                            "vaMaxNumEntrypoints",   "vaQueryConfigEntrypoints",
                                            "vaGetConfigAttributes", "vaCreateConfig",
                                            "vaDestroyConfig",       "vaCreateSurfaces",
                                            "vaDestroySurfaces",     "vaCreateContext",
                                            "vaDestroyContext",      "vaBeginPicture",
                                            "vaRenderPicture",       "vaEndPicture",
                                            "vaCreateBuffer",        "vaDestroyBuffer",
                                            "vaSyncSurface",         "vaDeriveImage",
                                            "vaMapBuffer",           "vaUnmapBuffer",
                                            "vaDestroyImage",        "vaGetImage",
                                            "vaCreateImage",         NULL};
    static const char* const drm_names[] = {"vaGetDisplayDRM", NULL};
    g_va.lib                             = media_dlopen("libva.so.2", (void**)&g_va.init, va_names);
    void* drm = media_dlopen("libva-drm.so.2", (void**)&g_va.get_drm, drm_names);
    if (!g_va.lib || !drm)
        return;
    for (int i = 128; i < 136 && !g_va.ready; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/renderD%d", i);
        g_va.drm = open(path, O_RDWR | O_CLOEXEC);
        if (g_va.drm < 0)
            continue;
        g_va.dpy = g_va.get_drm(g_va.drm);
        int maj = 0, min = 0;
        if (!g_va.dpy || g_va.init(g_va.dpy, &maj, &min)) {
            close(g_va.drm);
            g_va.drm = -1;
            continue;
        }
        g_va.ready = true;
    }
    if (!g_va.ready)
        return;
    int n = g_va.max_profiles(g_va.dpy), profiles[64];
    g_va.profiles(g_va.dpy, profiles, &n);
    bool main8 = false, main10 = false;
    for (int i = 0; i < n && i < 64; i++) {
        int m = g_va.max_entry(g_va.dpy), entries[16], vld = 0;
        g_va.entries(g_va.dpy, profiles[i], entries, &m);
        for (int k = 0; k < m; k++)
            vld |= entries[k] == VA_VLD;
        if (!vld)
            continue;
        VaAttr a = {VA_CFG_SLICE, 0};
        g_va.get_attr(g_va.dpy, profiles[i], VA_VLD, &a, 1);
        if (profiles[i] >= 0 && profiles[i] < 64)
            g_va.slice[profiles[i]] = a.value;
        g_va.h264 |= profiles[i] == VA_PROFILE_H264_MAIN || profiles[i] == VA_PROFILE_H264_HIGH ||
                     profiles[i] == VA_PROFILE_H264_CB;
        main8 |= profiles[i] == VA_PROFILE_HEVC;
        main10 |= profiles[i] == VA_PROFILE_HEVC_10;
        g_va.vp9 |= profiles[i] == VA_PROFILE_VP9;
    }
    g_va.hevc = main8 && main10;
}

/**
 * Load PulseAudio, then ALSA, for the sink.
 * @return (void)
 */
static void sound_probe(void) {
    static const char* const simple[] = {"pa_simple_new", "pa_simple_free", "pa_simple_write",
                                         NULL};
    static const char* const alsa[]   = {"snd_pcm_open",    "snd_pcm_set_params", "snd_pcm_writei",
                                         "snd_pcm_recover", "snd_pcm_close",      NULL};
    g_pa.simple = media_dlopen("libpulse-simple.so.0", (void**)&g_pa.simple_new, simple);
    if (!g_pa.simple)
        g_pa.pulse = media_dlopen("libpulse.so.0", (void**)&g_pa.simple_new, simple);
    g_alsa.lib = media_dlopen("libasound.so.2", (void**)&g_alsa.open, alsa);
}

/**
 * Load optional libraries that decode AAC, MP3, Opus and FLAC.
 * @return (void)
 */
static void codec_probe(void) {
    static const char* const opus[] = {"opus_decoder_create", "opus_decode_float",
                                       "opus_decoder_destroy", NULL};
    static const char* const mpg[]  = {
        "mpg123_init",      "mpg123_new",    "mpg123_open_feed", "mpg123_decode",
        "mpg123_getformat", "mpg123_format", "mpg123_delete",    NULL};
    static const char* const aac[]  = {"aacDecoder_Open",  "aacDecoder_ConfigRaw",
                                       "aacDecoder_Fill",  "aacDecoder_DecodeFrame",
                                       "aacDecoder_Close", NULL};
    static const char* const flac[] = {"FLAC__stream_decoder_new",
                                       "FLAC__stream_decoder_init_stream",
                                       "FLAC__stream_decoder_process_until_end_of_metadata",
                                       "FLAC__stream_decoder_process_single",
                                       "FLAC__stream_decoder_finish",
                                       "FLAC__stream_decoder_delete",
                                       NULL};
    g_snd.opus                      = media_dlopen("libopus.so.0", (void**)&g_snd.opus_new, opus);
    g_snd.opus_ok                   = g_snd.opus != NULL;
    g_snd.mpg                       = media_dlopen("libmpg123.so.0", (void**)&g_snd.mpg_init, mpg);
    g_snd.mp3_ok                    = g_snd.mpg && !g_snd.mpg_init();
    g_snd.aac                       = media_dlopen("libfdk-aac.so.2", (void**)&g_snd.aac_open, aac);
    if (!g_snd.aac)
        g_snd.aac = media_dlopen("libfdk-aac.so.1", (void**)&g_snd.aac_open, aac);
    g_snd.aac_ok = g_snd.aac != NULL;
    g_snd.flac   = media_dlopen("libFLAC.so.14", (void**)&g_snd.flac_new, flac);
    if (!g_snd.flac)
        g_snd.flac = media_dlopen("libFLAC.so.12", (void**)&g_snd.flac_new, flac);
    if (!g_snd.flac)
        g_snd.flac = media_dlopen("libFLAC.so.8", (void**)&g_snd.flac_new, flac);
    g_snd.flac_ok = g_snd.flac != NULL;
}

/**
 * Fill a buffer with silence, for the probe of the sink.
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
 * Give the playback of video and sound the means of this system.
 * @return (void)
 */
void plat_media_init(void) {
    static MediaPlatform desk = {.can          = can,
                                 .video_open   = video_open,
                                 .video_decode = video_decode,
                                 .video_size   = video_size,
                                 .video_wait   = video_wait,
                                 .video_close  = video_close,
                                 .audio_open   = audio_open,
                                 .audio_decode = audio_decode,
                                 .audio_close  = audio_close,
                                 .sink_open    = sink_open,
                                 .sink_close   = sink_close};
    sound_probe();
    codec_probe();
    va_probe();
    encode_linux_load();
    if (linux_encode_ready(CODEC_H264)) {
        desk.picture_encoder       = linux_picture_encoder;
        desk.picture_encode        = linux_picture_encode;
        desk.picture_encoder_bits  = linux_picture_encoder_bits;
        desk.picture_encoder_close = linux_picture_encoder_close;
    }
    if (linux_encode_ready(CODEC_OPUS) || linux_encode_ready(CODEC_AAC)) {
        desk.sound_encoder        = linux_sound_encoder;
        desk.sound_encoder_format = linux_sound_encoder_format;
        desk.sound_encode         = linux_sound_encode;
        desk.sound_encoder_close  = linux_sound_encoder_close;
    }
    f64 latency    = 20;
    void* sink     = sink_open(48000, 2, hush, NULL, &latency);
    const bool snd = sink != NULL;
    if (snd)
        sink_close(sink);
    if (!snd && !can(CODEC_VP8) && !g_va.h264) {
        media_absent = true;
        return;
    }
    media_absent = false;
    media_set_platform(&desk);
}
#endif
