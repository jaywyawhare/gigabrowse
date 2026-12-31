#ifndef __ANDROID__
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

typedef struct Bits {
    const u8* p;
    size_t n, at;
} Bits;

u32 bits_get(Bits* b, int n);
u32 bits_ue(Bits* b);
i32 bits_se(Bits* b);

enum {
    VA_OK                = 0,
    VA_PROFILE_H264_MAIN = 6,
    VA_PROFILE_H264_HIGH = 7,
    VA_PROFILE_H264_CB   = 13,
    VA_PROFILE_HEVC      = 17,
    VA_PROFILE_VP9       = 19,
    VA_VLD               = 1,
    VA_RT_YUV420         = 1,
    VA_PROGRESSIVE_FLAG  = 1,
    VA_SLICE_NORMAL      = 1,
    VA_SLICE_BASE        = 2,
    VA_CFG_RT            = 0,
    VA_CFG_SLICE         = 6,
    VA_PIC_PARAM         = 0,
    VA_IQ_MATRIX         = 1,
    VA_SLICE_PARAM       = 4,
    VA_SLICE_DATA        = 5,
    VA_FOURCC_NV12_      = 0x3231564e,
    VA_INVALID           = 0xffffffff,
    VA_H264_SHORT        = 0x8,
    VA_H264_LONG         = 0x10,
    VA_HEVC_RPS          = 0x10,
    VA_HEVC_LONG         = 0x20,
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

typedef struct Ref {
    VaId surface;
    int frame_num, poc, idx;
    bool used, longterm;
} Ref;

typedef struct SoftVideo {
    MediaFormat* fmt;
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    SbVideo* soft;
    int max_w, max_h;
    VaId config, context, surfaces[SURFACES];
    int nsurf, w, h, used;
    bool va, base;
    Ref refs[16];
    int nrefs, poc_msb, poc_lsb, frame_num;
    u8 sps[512], pps[256];
    size_t sps_n, pps_n;
    int nal_len;
    u32 refresh;
    VaPicParamH264 hp;
    VaIqH264 hiq;
    VaPicParamHevc ep;
    VaIqHevc eiq;
    VaPicVp9 vp;
    VaSliceVp9 vs;
    VaId vp_ref[8];
    int last_poc, vp9_show;
    u8 qp, qy, qu, qv;
    i16 seg_q[8];
    bool seg_abs, seg_q_on[8];
} SoftVideo;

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
 * Copy a NAL unit without its emulation prevention bytes.
 * @param s (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void unescape(Str s, Buf* out) {
    int zeros = 0;
    buf_reserve(out, s.n);
    for (size_t i = 0; i < s.n; i++) {
        if (zeros >= 2 && (u8)s.p[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = s.p[i] ? 0 : zeros + 1;
        buf_putc(out, s.p[i]);
    }
}

/**
 * Fill a packet as Annex B, optionally with parameter sets first.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param sets (bool)
 * @param out (Buf*)
 * @return (void)
 */
static void as_annexb(SoftVideo* v, const MediaPacket* p, bool sets, Buf* out) {
    Str data = str_n(p->data, p->n), nal;
    if (sets && v->sps_n)
        media_put_annexb(out, str_n((char*)v->sps, v->sps_n));
    if (sets && v->pps_n)
        media_put_annexb(out, str_n((char*)v->pps, v->pps_n));
    if (media_is_annexb(data)) {
        buf_puts(out, data);
        return;
    }
    for (size_t at = 0; media_next_nal(data, &at, v->nal_len, &nal);)
        media_put_annexb(out, nal);
}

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
 * Skip a scaling list.
 * @param b (Bits*)
 * @param n (int)
 * @return (void)
 */
static void skip_scaling(Bits* b, int n) {
    int last = 8, next = 8;
    for (int i = 0; i < n; i++) {
        if (next)
            next = (int)(((u32)last + (u32)bits_se(b)) & 255);
        last = next ? next : last;
    }
}

/**
 * Tell whether an H.264 profile has the extra chroma fields.
 * @param prof (u32)
 * @return (bool)
 */
static bool high_profile(u32 prof) {
    return prof == 100 || prof == 110 || prof == 122 || prof == 244 || prof == 44 || prof == 83 ||
           prof == 86 || prof == 118 || prof == 128 || prof >= 134;
}

/**
 * Skip the chroma and scaling fields of a high profile SPS.
 * @param b (Bits*)
 * @param chroma (u32*)
 * @param depth_l (u32*)
 * @param depth_c (u32*)
 * @return (void)
 */
static void read_high(Bits* b, u32* chroma, u32* depth_l, u32* depth_c) {
    *chroma = bits_ue(b);
    if (*chroma == 3)
        bits_get(b, 1);
    *depth_l = bits_ue(b);
    *depth_c = bits_ue(b);
    bits_get(b, 1);
    if (!bits_get(b, 1))
        return;
    for (int i = 0; i < (*chroma == 3 ? 12 : 8); i++)
        if (bits_get(b, 1))
            skip_scaling(b, i < 6 ? 16 : 64);
}

/**
 * Read the picture order fields of an SPS.
 * @param b (Bits*)
 * @param poc (u32)
 * @param log2_poc (u32*)
 * @param always0 (u32*)
 * @return (void)
 */
static void read_poc(Bits* b, u32 poc, u32* log2_poc, u32* always0) {
    if (poc == 0)
        *log2_poc = bits_ue(b);
    else if (poc == 1) {
        *always0 = bits_get(b, 1);
        bits_se(b);
        bits_se(b);
        for (u32 i = bits_ue(b) & 255; i > 0; i--)
            bits_se(b);
    }
}

/**
 * Read an H.264 sequence parameter set into the picture parameters.
 * @param v (SoftVideo*)
 * @return (bool)
 */
static bool parse_sps(SoftVideo* v) {
    Buf raw = {0};
    unescape(str_n((char*)v->sps + 1, v->sps_n > 1 ? v->sps_n - 1 : 0), &raw);
    if (raw.n < 4) {
        buf_free(&raw);
        return false;
    }
    Bits b         = {(const u8*)raw.p, raw.n, 0};
    const u32 prof = bits_get(&b, 8);
    bits_get(&b, 16);
    bits_ue(&b);
    u32 chroma = 1, depth_l = 0, depth_c = 0;
    if (high_profile(prof))
        read_high(&b, &chroma, &depth_l, &depth_c);
    const u32 log2_fn = bits_ue(&b);
    const u32 poc     = bits_ue(&b);
    u32 log2_poc = 0, always0 = 0;
    read_poc(&b, poc, &log2_poc, &always0);
    const u32 refs = bits_ue(&b);
    const u32 gaps = bits_get(&b, 1);
    const u32 mw = bits_ue(&b) + 1, mh = bits_ue(&b) + 1;
    const u32 frame = bits_get(&b, 1);
    u32 mbaff       = 0;
    if (!frame)
        mbaff = bits_get(&b, 1);
    const u32 d8 = bits_get(&b, 1);
    bits_get(&b, 1);
    buf_free(&raw);
    if (mw < 1 || mh < 1 || mw > 1024 || mh > 1024 || log2_fn > 12 || log2_poc > 12)
        return false;
    v->w = (int)mw * 16;
    v->h = (int)mh * 16 * (int)(2 - frame);
    memset(&v->hp, 0, sizeof v->hp);
    v->hp.picture_width_in_mbs_minus1                          = (u16)(mw - 1);
    v->hp.picture_height_in_mbs_minus1                         = (u16)(mh * (2 - frame) - 1);
    v->hp.bit_depth_luma_minus8                                = (u8)depth_l;
    v->hp.bit_depth_chroma_minus8                              = (u8)depth_c;
    v->hp.num_ref_frames                                       = (u8)MIN(refs, 16);
    v->hp.seq_fields.bits.chroma_format_idc                    = chroma;
    v->hp.seq_fields.bits.gaps_in_frame_num_value_allowed_flag = gaps;
    v->hp.seq_fields.bits.frame_mbs_only_flag                  = frame;
    v->hp.seq_fields.bits.mb_adaptive_frame_field_flag         = mbaff;
    v->hp.seq_fields.bits.direct_8x8_inference_flag            = d8;
    v->hp.seq_fields.bits.MinLumaBiPredSize8x8                 = 1;
    v->hp.seq_fields.bits.log2_max_frame_num_minus4            = log2_fn;
    v->hp.seq_fields.bits.pic_order_cnt_type                   = poc;
    v->hp.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4    = log2_poc;
    v->hp.seq_fields.bits.delta_pic_order_always_zero_flag     = always0;
    memset(&v->hiq, 16, sizeof v->hiq);
    memset(v->hiq.va_reserved, 0, sizeof v->hiq.va_reserved);
    return true;
}

/**
 * Read an H.264 picture parameter set into the picture parameters.
 * @param v (SoftVideo*)
 * @return (bool)
 */
static bool parse_pps(SoftVideo* v) {
    Buf raw = {0};
    unescape(str_n((char*)v->pps + 1, v->pps_n > 1 ? v->pps_n - 1 : 0), &raw);
    if (raw.n < 1) {
        buf_free(&raw);
        return false;
    }
    Bits b = {(const u8*)raw.p, raw.n, 0};
    bits_ue(&b);
    bits_ue(&b);
    const u32 cabac = bits_get(&b, 1);
    const u32 pop   = bits_get(&b, 1);
    if (bits_ue(&b)) {
        buf_free(&raw);
        return false;
    }
    bits_ue(&b);
    bits_ue(&b);
    const u32 wp = bits_get(&b, 1);
    const u32 wb = bits_get(&b, 2);
    const i32 qp = bits_se(&b);
    bits_se(&b);
    const i32 cq  = bits_se(&b);
    const u32 dbf = bits_get(&b, 1);
    const u32 cip = bits_get(&b, 1);
    bits_get(&b, 1);
    u32 t8  = 0;
    i32 cq2 = cq;
    if (b.at < b.n * 8) {
        t8 = bits_get(&b, 1);
        if (bits_get(&b, 1)) {
            for (int i = 0; i < 6; i++)
                if (bits_get(&b, 1))
                    skip_scaling(&b, 16);
            if (t8)
                for (int i = 0; i < 2; i++)
                    if (bits_get(&b, 1))
                        skip_scaling(&b, 64);
        }
        cq2 = bits_se(&b);
    }
    buf_free(&raw);
    v->hp.pic_init_qp_minus26                                    = (i8)qp;
    v->hp.chroma_qp_index_offset                                 = (i8)cq;
    v->hp.second_chroma_qp_index_offset                          = (i8)cq2;
    v->hp.pic_fields.bits.entropy_coding_mode_flag               = cabac;
    v->hp.pic_fields.bits.weighted_pred_flag                     = wp;
    v->hp.pic_fields.bits.weighted_bipred_idc                    = wb;
    v->hp.pic_fields.bits.transform_8x8_mode_flag                = t8;
    v->hp.pic_fields.bits.constrained_intra_pred_flag            = cip;
    v->hp.pic_fields.bits.pic_order_present_flag                 = pop;
    v->hp.pic_fields.bits.deblocking_filter_control_present_flag = dbf;
    return true;
}

/**
 * Fill a VA picture from a stored reference.
 * @param r (const Ref*)
 * @return (VaPicH264)
 */
static VaPicH264 href(const Ref* r) {
    return (VaPicH264){.picture_id = r->surface,
                       .frame_idx  = (u32)r->idx,
                       .flags      = r->longterm ? VA_H264_LONG : VA_H264_SHORT,
                       .top_poc    = r->poc,
                       .bot_poc    = r->poc};
}

/**
 * Sort references for an H.264 P or B list.
 * @param v (SoftVideo*)
 * @param list (VaPicH264*)
 * @param poc (int)
 * @param after (bool)
 * @return (int) how many were written
 */
static int make_list(SoftVideo* v, VaPicH264* list, int poc, bool after) {
    int n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < v->nrefs; i++) {
            const bool later = v->refs[i].poc > poc;
            if (!v->refs[i].used || later != (after ^ (pass == 1)))
                continue;
            list[n++] = href(&v->refs[i]);
        }
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            const bool swap = after ? list[j].top_poc < list[i].top_poc
                                    : list[j].frame_idx > list[i].frame_idx && !after;
            if ((after && list[j].top_poc < list[i].top_poc) ||
                (!after && ((list[i].top_poc <= poc && list[j].top_poc <= poc &&
                             list[j].top_poc > list[i].top_poc) ||
                            (list[i].top_poc > poc && list[j].top_poc <= poc)))) {
                VaPicH264 t = list[i];
                list[i]     = list[j];
                list[j]     = t;
            }
            UNUSED(swap);
        }
    return n;
}

/**
 * Drop the oldest short-term reference when the DPB is full.
 * @param v (SoftVideo*)
 * @return (void)
 */
static void dpb_trim(SoftVideo* v) {
    const int cap = MAX(v->hp.num_ref_frames, 1);
    while (v->nrefs > cap) {
        int best = 0;
        for (int i = 1; i < v->nrefs; i++)
            if (v->refs[i].frame_num < v->refs[best].frame_num)
                best = i;
        memmove(v->refs + best, v->refs + best + 1,
                (size_t)(v->nrefs - best - 1) * sizeof *v->refs);
        v->nrefs--;
    }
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
    int e4       = e3 || !n ? e3 : g_va.sync(g_va.dpy, surface);
    for (int t = 0; e4 && t < 50; t++) {
        usleep(1000);
        e4 = g_va.sync(g_va.dpy, surface);
    }
    if (e4)
        return false;
    if (!show)
        return true;
    VaImage im   = {0};
    void* map    = NULL;
    const int d1 = g_va.derive(g_va.dpy, surface, &im);
    const int d2 = d1 ? d1 : g_va.map(g_va.dpy, im.buf, &map);
    bool ok      = d2 == 0;
    if (!ok) {
        VaImageFormat fmt = {.fourcc = VA_FOURCC_NV12_, .byte_order = 1, .bits_per_pixel = 12};
        const int g1      = g_va.mk_image(g_va.dpy, &fmt, v->w, v->h, &im);
        const int g2 =
            g1 ? g1 : g_va.get_image(g_va.dpy, surface, 0, 0, (u32)v->w, (u32)v->h, im.image_id);
        const int g3 = g2 ? g2 : g_va.map(g_va.dpy, im.buf, &map);
        if (g3)
            return false;
    }
    Surface* s = surface_new(v->w, v->h);
    if (s && map && im.format.fourcc == VA_FOURCC_NV12_) {
        const u8* y  = (const u8*)map + im.offsets[0];
        const u8* uv = (const u8*)map + im.offsets[1];
        for (int row = 0; row < v->h; row++)
            for (int col = 0; col < v->w; col++) {
                const int Y = y[row * (int)im.pitches[0] + col] - 16;
                const int U = uv[(row / 2) * (int)im.pitches[1] + (col & ~1)] - 128;
                const int V = uv[(row / 2) * (int)im.pitches[1] + (col & ~1) + 1] - 128;
                const int C = 298 * Y;
                int r = (C + 409 * V + 128) >> 8, g = (C - 100 * U - 208 * V + 128) >> 8,
                    b                        = (C + 516 * U + 128) >> 8;
                s->px[row * s->stride + col] = 0xff000000u | (u32)CLAMP(r, 0, 255) << 16 |
                                               (u32)CLAMP(g, 0, 255) << 8 | (u32)CLAMP(b, 0, 255);
            }
    }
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
 * Pick a free VA surface.
 * @param v (SoftVideo*)
 * @return (int) index, or -1
 */
static int take_surface(SoftVideo* v) {
    for (int i = 0; i < v->nsurf; i++)
        if (!(v->used & 1 << i)) {
            bool held = false;
            for (int k = 0; k < v->nrefs; k++)
                held |= v->refs[k].surface == v->surfaces[i];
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
 * Create the VA config, surfaces and context for the current size.
 * @param v (SoftVideo*)
 * @param profile (int)
 * @return (bool)
 */
static bool va_begin(SoftVideo* v, int profile) {
    VaAttr attr[2] = {{VA_CFG_RT, VA_RT_YUV420},
                      {VA_CFG_SLICE, v->base ? VA_SLICE_BASE : VA_SLICE_NORMAL}};
    if (g_va.mk_config(g_va.dpy, profile, VA_VLD, attr, 2, &v->config))
        return false;
    v->nsurf = SURFACES;
    if (g_va.mk_surfaces(g_va.dpy, VA_RT_YUV420, (u32)v->w, (u32)v->h, v->surfaces, (u32)v->nsurf,
                         NULL, 0) ||
        g_va.mk_context(g_va.dpy, v->config, v->w, v->h, VA_PROGRESSIVE_FLAG, v->surfaces, v->nsurf,
                        &v->context))
        return false;
    v->va = true;
    return true;
}

/**
 * Decode an H.264 packet in short format.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool h264_short(SoftVideo* v, const MediaPacket* p, bool show) {
    Buf annex = {0};
    as_annexb(v, p, p->key, &annex);
    const int si = take_surface(v);
    VaId bufs[1];
    const int be = si >= 0 && annex.n ? g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_DATA,
                                                       (u32)annex.n, 1, annex.p, bufs)
                                      : -1;
    bool ok      = be == 0;
    ok           = ok && va_submit(v, v->surfaces[si], bufs, 1, show, p);
    buf_free(&annex);
    if (si >= 0)
        v->used &= ~(1 << si);
    return ok;
}

/**
 * Parse one H.264 slice header far enough for VA-API.
 * @param v (SoftVideo*)
 * @param nal (Str)
 * @param sl (VaSliceH264*)
 * @param idr (bool*)
 * @param ref (bool*)
 * @return (bool)
 */
static bool parse_slice(SoftVideo* v, Str nal, VaSliceH264* sl, bool* idr, bool* ref) {
    Buf raw = {0};
    unescape(nal, &raw);
    if (raw.n < 2) {
        buf_free(&raw);
        return false;
    }
    Bits b                = {(const u8*)raw.p, raw.n, 8};
    const u32 nal_ref     = (u8)nal.p[0] >> 5 & 3;
    const u32 type        = (u8)nal.p[0] & 31;
    *idr                  = type == 5;
    *ref                  = nal_ref != 0;
    sl->first_mb_in_slice = (u16)bits_ue(&b);
    sl->slice_type        = (u8)(bits_ue(&b) % 5);
    bits_ue(&b);
    const int log2_fn = (int)v->hp.seq_fields.bits.log2_max_frame_num_minus4 + 4;
    v->hp.frame_num   = (u16)bits_get(&b, log2_fn);
    if (!v->hp.seq_fields.bits.frame_mbs_only_flag && bits_get(&b, 1))
        bits_get(&b, 1);
    if (*idr)
        bits_ue(&b);
    int poc = v->last_poc;
    if (v->hp.seq_fields.bits.pic_order_cnt_type == 0) {
        const int bits = (int)v->hp.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 + 4;
        const int lsb  = (int)bits_get(&b, bits);
        const int max  = 1 << bits;
        if (*idr)
            v->poc_msb = 0;
        else if (lsb < v->poc_lsb && v->poc_lsb - lsb >= max / 2)
            v->poc_msb += max;
        else if (lsb > v->poc_lsb && lsb - v->poc_lsb > max / 2)
            v->poc_msb -= max;
        v->poc_lsb = lsb;
        poc        = v->poc_msb + lsb;
        if (v->hp.pic_fields.bits.pic_order_present_flag)
            bits_se(&b);
    }
    v->last_poc = poc;
    if (v->hp.pic_fields.bits.redundant_pic_cnt_present_flag)
        bits_ue(&b);
    sl->direct_spatial_mv_pred_flag  = sl->slice_type == 1 ? (u8)bits_get(&b, 1) : 0;
    sl->num_ref_idx_l0_active_minus1 = 0;
    sl->num_ref_idx_l1_active_minus1 = 0;
    if (sl->slice_type != 2 && sl->slice_type != 4) {
        if (bits_get(&b, 1)) {
            sl->num_ref_idx_l0_active_minus1 = (u8)bits_ue(&b);
            if (sl->slice_type == 1)
                sl->num_ref_idx_l1_active_minus1 = (u8)bits_ue(&b);
        }
    }
    sl->slice_data_bit_offset = (u16)b.at;
    buf_free(&raw);
    v->hp.CurrPic.top_poc = v->hp.CurrPic.bot_poc = poc;
    v->hp.pic_fields.bits.reference_pic_flag      = *ref;
    v->hp.pic_fields.bits.field_pic_flag          = 0;
    return true;
}

/**
 * Decode an H.264 packet in long format.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool h264_long(SoftVideo* v, const MediaPacket* p, bool show) {
    Str data       = str_n(p->data, p->n), nal;
    VaSliceH264 sl = {0};
    bool idr = false, ref = false, got = false;
    Buf payload = {0};
    for (size_t at = 0; media_next_nal(data, &at, v->nal_len, &nal);) {
        const int type = nal.n ? (u8)nal.p[0] & 31 : 0;
        if (type == 7 && nal.n <= sizeof v->sps) {
            memcpy(v->sps, nal.p, nal.n);
            v->sps_n = nal.n;
            parse_sps(v);
        } else if (type == 8 && nal.n <= sizeof v->pps) {
            memcpy(v->pps, nal.p, nal.n);
            v->pps_n = nal.n;
            parse_pps(v);
        } else if (type == 1 || type == 5) {
            if (!got)
                got = parse_slice(v, nal, &sl, &idr, &ref);
            media_put_annexb(&payload, nal);
        }
    }
    if (!got || !payload.n) {
        buf_free(&payload);
        return false;
    }
    if (idr)
        v->nrefs = 0;
    const int si = take_surface(v);
    if (si < 0) {
        buf_free(&payload);
        return false;
    }
    v->hp.CurrPic.picture_id = v->surfaces[si];
    v->hp.CurrPic.flags      = ref ? VA_H264_SHORT : 0;
    v->hp.CurrPic.frame_idx  = v->hp.frame_num;
    for (int i = 0; i < 16; i++)
        v->hp.ReferenceFrames[i] =
            i < v->nrefs ? href(&v->refs[i]) : (VaPicH264){.picture_id = VA_INVALID, .flags = 1};
    make_list(v, sl.RefPicList0, v->last_poc, false);
    if (sl.slice_type == 1)
        make_list(v, sl.RefPicList1, v->last_poc, true);
    sl.slice_data_size   = (u32)payload.n;
    sl.slice_data_offset = 0;
    sl.slice_data_flag   = 0;
    VaId bufs[4];
    int n = 0;
    bool ok =
        !g_va.mk_buffer(g_va.dpy, v->context, VA_PIC_PARAM, sizeof v->hp, 1, &v->hp, &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_IQ_MATRIX, sizeof v->hiq, 1, &v->hiq,
                        &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_PARAM, sizeof sl, 1, &sl, &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_DATA, (u32)payload.n, 1, payload.p,
                        &bufs[n++]);
    ok = ok && va_submit(v, v->surfaces[si], bufs, n, show, p);
    if (ok && ref) {
        v->refs[v->nrefs++] = (Ref){.surface   = v->surfaces[si],
                                    .frame_num = v->hp.frame_num,
                                    .poc       = v->last_poc,
                                    .idx       = v->hp.frame_num,
                                    .used      = true};
        dpb_trim(v);
    }
    v->used &= ~(1 << si);
    buf_free(&payload);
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
    int n   = 0;
    bool ok = true;
    if (!v->base) {
        ok = !g_va.mk_buffer(g_va.dpy, v->context, VA_PIC_PARAM, sizeof v->vp, 1, &v->vp,
                             &bufs[n++]) &&
             !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_PARAM, sizeof v->vs, 1, &v->vs,
                             &bufs[n++]);
    }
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
 * Pull VPS, SPS and PPS out of an hvcC record.
 * @param v (SoftVideo*)
 * @param conf (Str)
 * @return (bool)
 */
static bool take_hvcc(SoftVideo* v, Str conf) {
    if (conf.n < 23)
        return false;
    v->nal_len   = ((u8)conf.p[21] & 3) + 1;
    const int na = (u8)conf.p[22];
    size_t at    = 23;
    for (int i = 0; i < na && at + 3 <= conf.n; i++) {
        const int type = (u8)conf.p[at] & 63;
        int nn         = (u8)conf.p[at + 1] << 8 | (u8)conf.p[at + 2];
        at += 3;
        for (int k = 0; k < nn && at + 2 <= conf.n; k++) {
            size_t n = (u8)conf.p[at] << 8 | (u8)conf.p[at + 1];
            at += 2;
            if (n > conf.n - at)
                return false;
            if (type == 33 && !v->sps_n && n <= sizeof v->sps) {
                memcpy(v->sps, conf.p + at, n);
                v->sps_n = n;
            } else if (type == 34 && !v->pps_n && n <= sizeof v->pps) {
                memcpy(v->pps, conf.p + at, n);
                v->pps_n = n;
            }
            at += n;
        }
    }
    return v->sps_n && v->pps_n;
}

/**
 * Skip an HEVC profile_tier_level.
 * @param b (Bits*)
 * @param max_sub (int)
 * @return (void)
 */
static void skip_ptl(Bits* b, int max_sub) {
    bits_get(b, 96);
    u8 profile[8] = {0}, level[8] = {0};
    for (int i = 0; i < max_sub; i++) {
        profile[i] = (u8)bits_get(b, 1);
        level[i]   = (u8)bits_get(b, 1);
    }
    if (max_sub)
        for (int i = max_sub; i < 8; i++)
            bits_get(b, 2);
    for (int i = 0; i < max_sub; i++) {
        if (profile[i])
            bits_get(b, 88);
        if (level[i])
            bits_get(b, 8);
    }
}

/**
 * Read an HEVC sequence parameter set.
 * @param v (SoftVideo*)
 * @return (bool)
 */
static bool parse_hevc_sps(SoftVideo* v) {
    Buf raw = {0};
    unescape(str_n((char*)v->sps + 2, v->sps_n > 2 ? v->sps_n - 2 : 0), &raw);
    if (raw.n < 8) {
        buf_free(&raw);
        return false;
    }
    Bits b = {(const u8*)raw.p, raw.n, 0};
    bits_get(&b, 4);
    const int max_sub = (int)bits_get(&b, 3);
    bits_get(&b, 1);
    skip_ptl(&b, max_sub);
    bits_ue(&b);
    const u32 chroma = bits_ue(&b);
    if (chroma == 3)
        bits_get(&b, 1);
    const u32 w = bits_ue(&b), h = bits_ue(&b);
    if (bits_get(&b, 1)) {
        bits_ue(&b);
        bits_ue(&b);
        bits_ue(&b);
        bits_ue(&b);
    }
    const u32 depth_l = bits_ue(&b), depth_c = bits_ue(&b);
    const u32 log2_poc = bits_ue(&b) + 4;
    const u32 sub      = bits_get(&b, 1);
    for (u32 i = sub ? 0 : (u32)max_sub; i <= (u32)max_sub; i++) {
        bits_ue(&b);
        bits_ue(&b);
        bits_ue(&b);
    }
    const u32 min_cb  = bits_ue(&b) + 3;
    const u32 diff_cb = bits_ue(&b);
    const u32 min_tb  = bits_ue(&b) + 2;
    const u32 diff_tb = bits_ue(&b);
    const u32 hier_i = bits_ue(&b), hier_p = bits_ue(&b);
    u32 scaling = 0;
    if (bits_get(&b, 1) && bits_get(&b, 1))
        scaling = 1;
    const u32 amp = bits_get(&b, 1), sao = bits_get(&b, 1);
    u32 pcm = bits_get(&b, 1), pcm_l = 0, pcm_c = 0, pcm_min = 0, pcm_diff = 0, pcm_lf = 0;
    if (pcm) {
        pcm_l    = bits_get(&b, 4);
        pcm_c    = bits_get(&b, 4);
        pcm_min  = bits_ue(&b);
        pcm_diff = bits_ue(&b);
        pcm_lf   = bits_get(&b, 1);
    }
    buf_free(&raw);
    if (w < 16 || h < 16 || w > 8192 || h > 8192)
        return false;
    v->w = (int)w;
    v->h = (int)h;
    memset(&v->ep, 0, sizeof v->ep);
    v->ep.pic_width_in_luma_samples                                     = (u16)w;
    v->ep.pic_height_in_luma_samples                                    = (u16)h;
    v->ep.pic_fields.bits.chroma_format_idc                             = chroma;
    v->ep.pic_fields.bits.amp_enabled_flag                              = amp;
    v->ep.pic_fields.bits.scaling_list_enabled_flag                     = scaling;
    v->ep.pic_fields.bits.pcm_enabled_flag                              = pcm;
    v->ep.slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag = sao;
    v->ep.pic_fields.bits.pcm_loop_filter_disabled_flag                 = pcm_lf;
    v->ep.bit_depth_luma_minus8                                         = (u8)depth_l;
    v->ep.bit_depth_chroma_minus8                                       = (u8)depth_c;
    v->ep.log2_max_pic_order_cnt_lsb_minus4                             = (u8)(log2_poc - 4);
    v->ep.log2_min_luma_coding_block_size_minus3                        = (u8)(min_cb - 3);
    v->ep.log2_diff_max_min_luma_coding_block_size                      = (u8)diff_cb;
    v->ep.log2_min_transform_block_size_minus2                          = (u8)(min_tb - 2);
    v->ep.log2_diff_max_min_transform_block_size                        = (u8)diff_tb;
    v->ep.max_transform_hierarchy_depth_intra                           = (u8)hier_i;
    v->ep.max_transform_hierarchy_depth_inter                           = (u8)hier_p;
    v->ep.pcm_sample_bit_depth_luma_minus1                              = (u8)pcm_l;
    v->ep.pcm_sample_bit_depth_chroma_minus1                            = (u8)pcm_c;
    v->ep.log2_min_pcm_luma_coding_block_size_minus3                    = (u8)pcm_min;
    v->ep.log2_diff_max_min_pcm_luma_coding_block_size                  = (u8)pcm_diff;
    v->ep.sps_max_dec_pic_buffering_minus1                              = 5;
    memset(&v->eiq, 16, sizeof v->eiq);
    memset(v->eiq.va_reserved, 0, sizeof v->eiq.va_reserved);
    return true;
}

/**
 * Read an HEVC picture parameter set.
 * @param v (SoftVideo*)
 * @return (bool)
 */
static bool parse_hevc_pps(SoftVideo* v) {
    Buf raw = {0};
    unescape(str_n((char*)v->pps + 2, v->pps_n > 2 ? v->pps_n - 2 : 0), &raw);
    if (raw.n < 2) {
        buf_free(&raw);
        return false;
    }
    Bits b = {(const u8*)raw.p, raw.n, 0};
    bits_ue(&b);
    bits_ue(&b);
    v->ep.slice_parsing_fields.bits.dependent_slice_segments_enabled_flag = bits_get(&b, 1);
    v->ep.slice_parsing_fields.bits.output_flag_present_flag              = bits_get(&b, 1);
    v->ep.num_extra_slice_header_bits                                     = (u8)bits_get(&b, 3);
    v->ep.pic_fields.bits.sign_data_hiding_enabled_flag                   = bits_get(&b, 1);
    v->ep.slice_parsing_fields.bits.cabac_init_present_flag               = bits_get(&b, 1);
    v->ep.num_ref_idx_l0_default_active_minus1                            = (u8)bits_ue(&b);
    v->ep.num_ref_idx_l1_default_active_minus1                            = (u8)bits_ue(&b);
    v->ep.init_qp_minus26                                                 = (i8)bits_se(&b);
    v->ep.pic_fields.bits.constrained_intra_pred_flag                     = bits_get(&b, 1);
    v->ep.pic_fields.bits.transform_skip_enabled_flag                     = bits_get(&b, 1);
    if (bits_get(&b, 1)) {
        v->ep.pic_fields.bits.cu_qp_delta_enabled_flag = 1;
        v->ep.diff_cu_qp_delta_depth                   = (u8)bits_ue(&b);
    }
    v->ep.pps_cb_qp_offset                                                   = (i8)bits_se(&b);
    v->ep.pps_cr_qp_offset                                                   = (i8)bits_se(&b);
    v->ep.slice_parsing_fields.bits.pps_slice_chroma_qp_offsets_present_flag = bits_get(&b, 1);
    v->ep.pic_fields.bits.weighted_pred_flag                                 = bits_get(&b, 1);
    v->ep.pic_fields.bits.weighted_bipred_flag                               = bits_get(&b, 1);
    v->ep.pic_fields.bits.transquant_bypass_enabled_flag                     = bits_get(&b, 1);
    v->ep.pic_fields.bits.tiles_enabled_flag                                 = bits_get(&b, 1);
    v->ep.pic_fields.bits.entropy_coding_sync_enabled_flag                   = bits_get(&b, 1);
    buf_free(&raw);
    return true;
}

/**
 * Collect HEVC parameter sets and slice NALs from a packet.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param payload (Buf*)
 * @return (int) the last slice NAL type, or -1
 */
static int gather_hevc(SoftVideo* v, const MediaPacket* p, Buf* payload) {
    Str data = str_n(p->data, p->n), nal;
    int nut  = -1;
    for (size_t at = 0; media_next_nal(data, &at, v->nal_len, &nal);) {
        const int type = nal.n > 1 ? (u8)nal.p[0] >> 1 & 63 : 0;
        if (type == 33 && nal.n <= sizeof v->sps) {
            memcpy(v->sps, nal.p, nal.n);
            v->sps_n = nal.n;
        } else if (type == 34 && nal.n <= sizeof v->pps) {
            memcpy(v->pps, nal.p, nal.n);
            v->pps_n = nal.n;
        } else if (type < 32) {
            media_put_annexb(payload, nal);
            nut = type;
        }
    }
    return nut;
}

/**
 * Decode an HEVC packet.
 * @param v (SoftVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool hevc_decode(SoftVideo* v, const MediaPacket* p, bool show) {
    if (p->key && v->fmt->config.n)
        take_hvcc(v, buf_str(&v->fmt->config));
    if (!v->sps_n || !parse_hevc_sps(v) || !parse_hevc_pps(v))
        return false;
    if (!v->va && !va_begin(v, VA_PROFILE_HEVC))
        return false;
    Buf payload   = {0};
    const int nut = gather_hevc(v, p, &payload);
    if (!payload.n) {
        buf_free(&payload);
        return false;
    }
    const int si = take_surface(v);
    if (si < 0) {
        buf_free(&payload);
        return false;
    }
    const bool idr = nut >= 16 && nut <= 21;
    if (idr)
        v->nrefs = 0;
    v->ep.CurrPic.picture_id                     = v->surfaces[si];
    v->ep.CurrPic.pic_order_cnt                  = ++v->last_poc;
    v->ep.slice_parsing_fields.bits.IdrPicFlag   = nut == 19 || nut == 20;
    v->ep.slice_parsing_fields.bits.RapPicFlag   = idr;
    v->ep.slice_parsing_fields.bits.IntraPicFlag = nut >= 16;
    for (int i = 0; i < 15; i++)
        v->ep.ReferenceFrames[i] = i < v->nrefs ? (VaPicHevc){.picture_id    = v->refs[i].surface,
                                                              .pic_order_cnt = v->refs[i].poc,
                                                              .flags         = VA_HEVC_RPS}
                                                : (VaPicHevc){.picture_id = VA_INVALID, .flags = 1};
    VaSliceHevc sl = {.slice_data_size = (u32)payload.n, .slice_data_byte_offset = 6};
    sl.LongSliceFlags.fields.LastSliceOfPic = 1;
    sl.LongSliceFlags.fields.slice_type     = nut >= 16 ? 2 : 1;
    sl.collocated_ref_idx                   = 0xff;
    memset(sl.RefPicList, 0xff, sizeof sl.RefPicList);
    VaId bufs[4];
    int n = 0;
    bool ok =
        !g_va.mk_buffer(g_va.dpy, v->context, VA_PIC_PARAM, sizeof v->ep, 1, &v->ep, &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_IQ_MATRIX, sizeof v->eiq, 1, &v->eiq,
                        &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_PARAM, sizeof sl, 1, &sl, &bufs[n++]) &&
        !g_va.mk_buffer(g_va.dpy, v->context, VA_SLICE_DATA, (u32)payload.n, 1, payload.p,
                        &bufs[n++]);
    ok = ok && va_submit(v, v->surfaces[si], bufs, n, show, p);
    if (ok) {
        v->refs[v->nrefs++] = (Ref){.surface = v->surfaces[si], .poc = v->last_poc, .used = true};
        if (v->nrefs > 8)
            memmove(v->refs, v->refs + 1, (size_t)--v->nrefs * sizeof *v->refs);
    }
    v->used &= ~(1 << si);
    buf_free(&payload);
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
        v->base           = false;
        if (f->codec == CODEC_H264) {
            take_avcc(v, buf_str(&f->config));
            parse_sps(v);
            parse_pps(v);
            if (!v->base && !va_begin(v, profile) && !va_begin(v, VA_PROFILE_H264_MAIN) &&
                !va_begin(v, VA_PROFILE_H264_CB)) {
                video_close(v);
                return NULL;
            }
            if (v->base && !va_begin(v, profile) && !va_begin(v, VA_PROFILE_H264_MAIN)) {
                video_close(v);
                return NULL;
            }
        } else if (f->codec == CODEC_HEVC) {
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
    return v->base ? h264_short(v, p, show) : h264_long(v, p, show);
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
 * MediaPlatform.video_wait.
 * @param dec (void*)
 * @return (void)
 */
static void video_wait(void* dec) { UNUSED(dec); }

/**
 * MediaPlatform.video_close.
 * @param dec (void*)
 * @return (void)
 */
static void video_close(void* dec) {
    SoftVideo* v = dec;
    if (!v)
        return;
    if (v->context)
        g_va.rm_context(g_va.dpy, v->context);
    if (v->nsurf)
        g_va.rm_surfaces(g_va.dpy, v->surfaces, v->nsurf);
    if (v->config)
        g_va.rm_config(g_va.dpy, v->config);
    decoder_video_close(v->soft);
    media_format_unref(v->fmt);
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
        g_va.hevc |= profiles[i] == VA_PROFILE_HEVC;
        g_va.vp9 |= profiles[i] == VA_PROFILE_VP9;
    }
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
