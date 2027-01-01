#ifndef MEDIA_VP9_H
#define MEDIA_VP9_H
#include "demux.h"

enum { VP9_SLOTS = 8, VP9_SEGMENTS = 8, VP9_FRAMES = 8, VP9_MAX_SIDE = 8192 };

enum { VP9_REGULAR, VP9_SMOOTH, VP9_SHARP, VP9_BILINEAR, VP9_SWITCHABLE };

typedef struct Vp9Segment {
    u8 level[4][2];
    i16 y_ac, y_dc, uv_ac, uv_dc;
    bool ref_on, skip;
    u8 ref;
} Vp9Segment;

typedef struct Vp9Frame {
    int existing;
    bool key, intra, show, resilient, precise, refresh_context, parallel, lossless;
    bool segmented, map_update, map_temporal;
    u8 profile, depth, sub_x, sub_y, reset_context, context, refresh, filter;
    u8 ref[3], bias[3], level, sharpness, tile_cols, tile_rows, header_bytes;
    u8 tree_probs[7], pred_probs[3];
    u16 w, h, first_partition;
    Vp9Segment seg[VP9_SEGMENTS];
} Vp9Frame;

typedef struct Vp9 {
    u16 w[VP9_SLOTS], h[VP9_SLOTS];
    i8 ref_delta[4], mode_delta[2];
    u8 depth;
    bool seg_abs;
    u8 seg_on[VP9_SEGMENTS];
    i16 seg_data[VP9_SEGMENTS][4];
} Vp9;

int vp9_split(Str packet, Str out[VP9_FRAMES]);
bool vp9_parse(Vp9* s, Str data, Vp9Frame* f);
void vp9_keep(Vp9* s, const Vp9Frame* f);

#endif
