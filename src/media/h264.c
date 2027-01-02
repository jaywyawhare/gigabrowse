#include "h264.h"

enum { HEADER_BYTES = 4096 };

/**
 * Copy a NAL unit without its emulation prevention bytes.
 * @param s (Str)
 * @param out (Buf*)
 * @return (void)
 */
void h264_unescape(Str s, Buf* out) {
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
 * Unescape what follows the header byte of a NAL unit and set a reader on it.
 * @param nal (Str)
 * @param raw (Buf*)
 * @return (Bits)
 */
static Bits open_nal(Str nal, Buf* raw) {
    h264_unescape(str_sub(nal, 1, MIN(nal.n, HEADER_BYTES)), raw);
    return (Bits){(const u8*)raw->p, raw->n, 0};
}

/**
 * Read an unsigned Exp-Golomb number that may not exceed a bound.
 * @param b (Bits*)
 * @param most (u32)
 * @return (u32)
 */
static u32 ue_upto(Bits* b, u32 most) {
    const u32 v = bits_ue(b);
    return MIN(v, most);
}

/**
 * Put a list that is in scan order into raster order.
 * @param scan (const u8*)
 * @param side (int) 4 or 8
 * @param out (u8*)
 * @return (void)
 */
static void raster(const u8* scan, int side, u8* out) {
    int at = 0;
    for (int sum = 0; sum < 2 * side - 1; sum++) {
        const int low = MAX(sum - side + 1, 0), high = MIN(sum, side - 1);
        for (int i = low; i <= high; i++) {
            const int x               = sum & 1 ? high + low - i : i;
            out[(sum - x) * side + x] = scan[at++];
        }
    }
}

static const u8 four_intra[16]  = {6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42};
static const u8 four_inter[16]  = {10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34};
static const u8 eight_intra[64] = {6,  10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23,
                                   23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27,
                                   27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
                                   31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42};
static const u8 eight_inter[64] = {9,  13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21,
                                   21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24,
                                   24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
                                   27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35};

/**
 * Read one scaling list, or fill it from where it falls back to.
 * @param b (Bits*)
 * @param side (int) 4 or 8
 * @param fall (const u8*) in raster order, when the list is absent
 * @param normal (const u8*) in scan order, when the list asks for the default
 * @param out (u8*) in raster order
 * @return (void)
 */
static void scaling_list(Bits* b, int side, const u8* fall, const u8* normal, u8* out) {
    if (!bits_get(b, 1)) {
        memmove(out, fall, (size_t)(side * side));
        return;
    }
    u8 scan[64];
    int last = 8, next = 8;
    for (int i = 0; i < side * side; i++) {
        if (next)
            next = (int)(((u32)last + (u32)bits_se(b)) & 255);
        if (!i && !next) {
            raster(normal, side, out);
            return;
        }
        last    = next ? next : last;
        scan[i] = (u8)last;
    }
    raster(scan, side, out);
}

/**
 * Read the scaling lists of a parameter set.
 * @param b (Bits*)
 * @param eights (int) how many lists of 64 the set has
 * @param base (const H264Lists*) of the sequence, NULL: there are none to fall back to
 * @param out (H264Lists*)
 * @return (void)
 */
static void scaling(Bits* b, int eights, const H264Lists* base, H264Lists* out) {
    u8 intra4[16], inter4[16], intra8[64], inter8[64], spare[64];
    raster(four_intra, 4, intra4);
    raster(four_inter, 4, inter4);
    raster(eight_intra, 8, intra8);
    raster(eight_inter, 8, inter8);
    for (int i = 0; i < 6; i++) {
        const u8* fall = i % 3 ? out->four[i - 1] : base ? base->four[i] : i ? inter4 : intra4;
        scaling_list(b, 4, fall, i < 3 ? four_intra : four_inter, out->four[i]);
    }
    for (int i = 0; i < 2; i++) {
        const u8* fall = base ? base->eight[i] : i ? inter8 : intra8;
        if (i < eights)
            scaling_list(b, 8, fall, i ? eight_inter : eight_intra, out->eight[i]);
        else if (!base)
            memcpy(out->eight[i], fall, 64);
    }
    for (int i = 2; i < eights; i++)
        scaling_list(b, 8, out->eight[i & 1], i & 1 ? eight_inter : eight_intra, spare);
}

/**
 * Read the part of a sequence parameter set that only the high profiles have.
 * @param b (Bits*)
 * @param s (H264Sps*)
 * @return (void)
 */
static void sps_high(Bits* b, H264Sps* s) {
    s->chroma = (u8)ue_upto(b, 3);
    if (s->chroma == 3)
        s->separate = (u8)bits_get(b, 1);
    s->depth_luma   = (u8)ue_upto(b, 8);
    s->depth_chroma = (u8)ue_upto(b, 8);
    bits_get(b, 1);
    s->scaled = (u8)bits_get(b, 1);
    if (s->scaled)
        scaling(b, s->chroma == 3 ? 6 : 2, NULL, &s->lists);
}

/**
 * Read what a sequence parameter set says about the order of pictures.
 * @param b (Bits*)
 * @param s (H264Sps*)
 * @return (void)
 */
static void sps_order(Bits* b, H264Sps* s) {
    s->poc_type = (u8)ue_upto(b, 3);
    if (s->poc_type == 0)
        s->log2_poc = (u8)ue_upto(b, 13);
    if (s->poc_type != 1)
        return;
    s->delta_zero = (u8)bits_get(b, 1);
    s->non_ref    = bits_se(b);
    s->top_bottom = bits_se(b);
    s->cycle      = bits_ue(b) & 255;
    for (u32 i = 0; i < s->cycle; i++)
        s->cycles[i] = bits_se(b);
}

/**
 * Read the cropping window of a set and turn it into luma samples.
 * @param b (Bits*)
 * @param s (H264Sps*) with its chroma format and frame_only
 * @return (void)
 */
static void sps_window(Bits* b, H264Sps* s) {
    const u32 unit_x = s->chroma == 1 || s->chroma == 2 ? 2 : 1;
    const u32 unit_y = (s->chroma == 1 ? 2 : 1) * (2u - s->frame_only);
    if (!bits_get(b, 1))
        return;
    for (int i = 0; i < 4; i++) {
        const u32 side = bits_ue(b);
        s->crop[i]     = MIN(side, 16384) * (i < 2 ? unit_x : unit_y);
    }
}

/**
 * Read an H.264 sequence parameter set.
 * @param nal (Str) with its header byte
 * @param s (H264Sps*)
 * @return (bool)
 */
bool h264_sps(Str nal, H264Sps* s) {
    Buf raw = {0};
    Bits b  = open_nal(nal, &raw);
    memset(s, 0, sizeof *s);
    memset(&s->lists, 16, sizeof s->lists);
    s->chroma  = 1;
    s->profile = (u8)bits_get(&b, 8);
    bits_get(&b, 16);
    bits_ue(&b);
    if (s->profile == 100 || s->profile == 110 || s->profile == 122 || s->profile == 244 ||
        s->profile == 44 || s->profile == 83 || s->profile == 86 || s->profile == 118 ||
        s->profile == 128 || s->profile >= 134)
        sps_high(&b, s);
    const u32 log2_frame = bits_ue(&b);
    s->log2_frame_num    = (u8)MIN(log2_frame, 13);
    sps_order(&b, s);
    s->refs       = (u8)ue_upto(&b, H264_REFS);
    s->gaps       = (u8)bits_get(&b, 1);
    s->mb_w       = bits_ue(&b) + 1;
    s->mb_h       = bits_ue(&b) + 1;
    s->frame_only = (u8)bits_get(&b, 1);
    if (!s->frame_only)
        s->mbaff = (u8)bits_get(&b, 1);
    s->direct8 = (u8)bits_get(&b, 1);
    sps_window(&b, s);
    const bool ok = raw.n >= 4 && log2_frame <= 12 && s->log2_poc <= 12 && s->poc_type < 3 &&
                    s->mb_w >= 1 && s->mb_w <= 1024 && s->mb_h >= 1 && s->mb_h <= 1024;
    buf_free(&raw);
    s->mb_h *= 2u - s->frame_only;
    return ok && s->crop[0] + s->crop[1] < s->mb_w * 16 && s->crop[2] + s->crop[3] < s->mb_h * 16;
}

/**
 * Tell whether a parameter set goes on before its stop bit.
 * @param b (const Bits*)
 * @return (bool)
 */
static bool more_data(const Bits* b) {
    size_t n = b->n;
    while (n && !b->p[n - 1])
        n--;
    if (!n)
        return false;
    int low = 0;
    while (!(b->p[n - 1] >> low & 1))
        low++;
    return b->at < n * 8 - (size_t)low - 1;
}

/**
 * Read an H.264 picture parameter set. Slice groups are refused.
 * @param nal (Str) with its header byte
 * @param sps (const H264Sps*)
 * @param p (H264Pps*)
 * @return (bool)
 */
bool h264_pps(Str nal, const H264Sps* sps, H264Pps* p) {
    Buf raw = {0};
    Bits b  = open_nal(nal, &raw);
    memset(p, 0, sizeof *p);
    p->lists = sps->lists;
    bits_ue(&b);
    bits_ue(&b);
    p->cabac          = (u8)bits_get(&b, 1);
    p->pic_order      = (u8)bits_get(&b, 1);
    const bool groups = bits_ue(&b) != 0;
    for (int i = 0; i < 2; i++)
        p->refs[i] = (u8)ue_upto(&b, H264_LIST - 1);
    p->weighted    = (u8)bits_get(&b, 1);
    p->bipred      = (u8)bits_get(&b, 2);
    p->qp          = (i8)bits_se(&b);
    p->qs          = (i8)bits_se(&b);
    p->cq          = (i8)bits_se(&b);
    p->deblock     = (u8)bits_get(&b, 1);
    p->constrained = (u8)bits_get(&b, 1);
    p->redundant   = (u8)bits_get(&b, 1);
    p->cq2         = p->cq;
    if (more_data(&b)) {
        p->t8 = (u8)bits_get(&b, 1);
        if (bits_get(&b, 1))
            scaling(&b, p->t8 ? (sps->chroma == 3 ? 6 : 2) : 0, sps->scaled ? &sps->lists : NULL,
                    &p->lists);
        p->cq2 = (i8)bits_se(&b);
    }
    const bool ok = raw.n && !groups;
    buf_free(&raw);
    return ok;
}

/**
 * Read the fields of a slice header that say where its picture stands.
 * @param b (Bits*)
 * @param sps (const H264Sps*)
 * @param pps (const H264Pps*)
 * @param s (H264Slice*)
 * @return (bool)
 */
static bool slice_order(Bits* b, const H264Sps* sps, const H264Pps* pps, H264Slice* s) {
    s->frame_num = bits_get(b, sps->log2_frame_num + 4);
    if (!sps->frame_only && bits_get(b, 1))
        s->field = bits_get(b, 1) ? H264_BOTTOM : H264_TOP;
    if (s->idr)
        bits_ue(b);
    if (sps->poc_type == 0) {
        s->poc_lsb = bits_get(b, sps->log2_poc + 4);
        if (pps->pic_order && !s->field)
            s->delta_bottom = bits_se(b);
    }
    if (sps->poc_type == 1 && !sps->delta_zero) {
        s->delta[0] = bits_se(b);
        if (pps->pic_order && !s->field)
            s->delta[1] = bits_se(b);
    }
    if (pps->redundant)
        bits_ue(b);
    return true;
}

/**
 * Read how a slice reorders one reference list.
 * @param b (Bits*)
 * @param s (H264Slice*)
 * @param l (int)
 * @return (bool)
 */
static bool slice_mods(Bits* b, H264Slice* s, int l) {
    if (!bits_get(b, 1))
        return true;
    for (;;) {
        const u32 op = bits_ue(b);
        if (op == 3)
            return true;
        if (op > 3 || s->nmods[l] > H264_LIST || b->at >= b->n * 8)
            return false;
        s->mods[l][s->nmods[l]++] = (H264Op){op, bits_ue(b), 0};
    }
}

/**
 * Read the weights for one reference of a list.
 * @param b (Bits*)
 * @param chroma (bool) the stream has color
 * @param s (H264Slice*)
 * @param l (int)
 * @param i (int)
 * @return (void)
 */
static void slice_weight(Bits* b, bool chroma, H264Slice* s, int l, int i) {
    H264Weight* w = &s->weight[l][i];
    w->luma       = (i16)(1 << s->luma_denom);
    w->chroma[0] = w->chroma[1] = (i16)(1 << s->chroma_denom);
    if (bits_get(b, 1)) {
        w->luma         = (i16)bits_se(b);
        w->luma_offset  = (i16)bits_se(b);
        s->luma_flag[l] = 1;
    }
    if (!chroma || !bits_get(b, 1))
        return;
    for (int j = 0; j < 2; j++) {
        w->chroma[j]        = (i16)bits_se(b);
        w->chroma_offset[j] = (i16)bits_se(b);
    }
    s->chroma_flag[l] = 1;
}

/**
 * Read the prediction weight table of a slice.
 * @param b (Bits*)
 * @param sps (const H264Sps*)
 * @param s (H264Slice*)
 * @return (void)
 */
static void slice_weights(Bits* b, const H264Sps* sps, H264Slice* s) {
    const bool chroma = sps->chroma && !sps->separate;
    s->weighted       = 1;
    s->luma_denom     = (u8)ue_upto(b, 7);
    if (chroma)
        s->chroma_denom = (u8)ue_upto(b, 7);
    for (int l = 0; l < (s->type == 1 ? 2 : 1); l++)
        for (int i = 0; i <= s->active[l]; i++)
            slice_weight(b, chroma, s, l, i);
}

/**
 * Read how a slice marks the references once its picture is decoded.
 * @param b (Bits*)
 * @param s (H264Slice*)
 * @return (bool)
 */
static bool slice_marks(Bits* b, H264Slice* s) {
    if (s->idr) {
        bits_get(b, 1);
        s->keep_long = (u8)bits_get(b, 1);
        return true;
    }
    s->adaptive = (u8)bits_get(b, 1);
    while (s->adaptive) {
        H264Op m = {bits_ue(b), 0, 0};
        if (!m.op)
            break;
        if (m.op > 6 || s->nmarks > H264_LIST || b->at >= b->n * 8)
            return false;
        if (m.op != 5)
            m.a = bits_ue(b);
        if (m.op == 3)
            m.b = bits_ue(b);
        s->marks[s->nmarks++] = m;
    }
    return true;
}

/**
 * Read the lists, weights and marks of a slice header.
 * @param b (Bits*)
 * @param sps (const H264Sps*)
 * @param pps (const H264Pps*)
 * @param s (H264Slice*)
 * @return (bool)
 */
static bool slice_refs(Bits* b, const H264Sps* sps, const H264Pps* pps, H264Slice* s) {
    const bool inter = s->type != 2 && s->type != 4;
    if (s->type == 1)
        s->direct_spatial = (u8)bits_get(b, 1);
    if (inter) {
        s->active[0] = pps->refs[0];
        s->active[1] = s->type == 1 ? pps->refs[1] : 0;
        if (bits_get(b, 1))
            for (int l = 0; l < (s->type == 1 ? 2 : 1); l++)
                s->active[l] = (u8)ue_upto(b, H264_LIST - 1);
        for (int l = 0; l < (s->type == 1 ? 2 : 1); l++)
            if (!slice_mods(b, s, l))
                return false;
    }
    if ((pps->weighted && (s->type == 0 || s->type == 3)) || (pps->bipred == 1 && s->type == 1))
        slice_weights(b, sps, s);
    return !s->ref || slice_marks(b, s);
}

/**
 * Read the quantizer and filter fields that end a slice header.
 * @param b (Bits*)
 * @param pps (const H264Pps*)
 * @param s (H264Slice*)
 * @return (void)
 */
static void slice_tail(Bits* b, const H264Pps* pps, H264Slice* s) {
    if (pps->cabac && s->type != 2 && s->type != 4)
        s->cabac_idc = (u8)ue_upto(b, 2);
    s->qp_delta = (i8)bits_se(b);
    if (s->type == 3)
        bits_get(b, 1);
    if (s->type == 3 || s->type == 4)
        bits_se(b);
    if (!pps->deblock)
        return;
    s->deblock = (u8)ue_upto(b, 2);
    if (s->deblock != 1) {
        s->alpha = (i8)bits_se(b);
        s->beta  = (i8)bits_se(b);
    }
}

/**
 * Read a slice header; header_bits counts from the NAL header byte, without emulation prevention.
 * @param nal (Str) with its header byte
 * @param sps (const H264Sps*)
 * @param pps (const H264Pps*)
 * @param s (H264Slice*)
 * @return (bool)
 */
bool h264_slice(Str nal, const H264Sps* sps, const H264Pps* pps, H264Slice* s) {
    if (nal.n < 2)
        return false;
    Buf raw = {0};
    Bits b  = open_nal(nal, &raw);
    memset(s, 0, sizeof *s);
    s->ref      = (u8)nal.p[0] >> 5 & 3;
    s->idr      = ((u8)nal.p[0] & 31) == 5;
    s->first_mb = bits_ue(&b);
    s->type     = (u8)(bits_ue(&b) % 5);
    bits_ue(&b);
    if (sps->separate)
        bits_get(&b, 2);
    bool ok = slice_order(&b, sps, pps, s) && slice_refs(&b, sps, pps, s);
    if (ok)
        slice_tail(&b, pps, s);
    ok             = ok && b.at < b.n * 8;
    s->header_bits = (u32)b.at + 8;
    buf_free(&raw);
    return ok;
}

/**
 * Count the frame numbers that have gone by, for the order types that count them.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @return (u32) FrameNumOffset + frame_num
 */
static u32 frames_by(H264Dpb* d, const H264Sps* sps, const H264Slice* s) {
    const u32 max = 1u << (sps->log2_frame_num + 4);
    if (s->idr)
        d->frame_offset = 0;
    else if (d->frame_num > s->frame_num)
        d->frame_offset += max;
    d->frame_num = s->frame_num;
    return d->frame_offset + s->frame_num;
}

/**
 * Work out the order of a picture whose order follows a cycle of frame numbers.
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param count (u32)
 * @param current (H264Ref*)
 * @return (void)
 */
static void order_cycle(const H264Sps* sps, const H264Slice* s, u32 count, H264Ref* current) {
    u32 n = sps->cycle ? count : 0, expected = 0;
    if (!s->ref && n)
        n--;
    if (n) {
        u32 whole = 0;
        for (u32 i = 0; i < sps->cycle; i++)
            whole += (u32)sps->cycles[i];
        expected = (n - 1) / sps->cycle * whole;
        for (u32 i = 0; i <= (n - 1) % sps->cycle; i++)
            expected += (u32)sps->cycles[i];
    }
    if (!s->ref)
        expected += (u32)sps->non_ref;
    current->top    = (int)(expected + (u32)s->delta[0]);
    current->bottom = (int)((u32)current->top + (u32)sps->top_bottom + (u32)s->delta[1]);
}

/**
 * Work out the order counts of a picture from its header.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (H264Ref*)
 * @return (void)
 */
static void count_order(H264Dpb* d, const H264Sps* sps, const H264Slice* s, H264Ref* current) {
    if (s->idr) {
        d->n       = 0;
        d->poc_msb = d->poc_lsb = 0;
    }
    current->frame_num = s->frame_num;
    const u32 count    = frames_by(d, sps, s);
    if (sps->poc_type == 1) {
        order_cycle(sps, s, count, current);
        return;
    }
    if (sps->poc_type == 2) {
        current->top = current->bottom = s->idr ? 0 : (int)(2 * count - !s->ref);
        return;
    }
    const int max = 1 << (sps->log2_poc + 4), lsb = (int)s->poc_lsb;
    int msb = d->poc_msb;
    if (lsb < d->poc_lsb && d->poc_lsb - lsb >= max / 2)
        msb = (int)((u32)msb + (u32)max);
    else if (lsb > d->poc_lsb && lsb - d->poc_lsb > max / 2)
        msb = (int)((u32)msb - (u32)max);
    current->top    = (int)((u32)msb + (u32)lsb);
    current->bottom = (int)((u32)current->top + (u32)s->delta_bottom);
    if (s->ref) {
        d->poc_msb = msb;
        d->poc_lsb = lsb;
    }
}

/**
 * Tell whether a picture is the second field of the frame whose first field was the last one.
 * @param d (const H264Dpb*)
 * @param s (const H264Slice*)
 * @return (bool)
 */
bool h264_second(const H264Dpb* d, const H264Slice* s) {
    return d->half && s->field && s->field != d->half && !s->idr &&
           s->frame_num == d->held.frame_num;
}

/**
 * Start a picture: give it its frame number and order count. The second field of a frame gets
 * the surface of the first, and adds its own order count.
 * @param d (H264Dpb*) emptied by an IDR picture
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*) the first of the picture
 * @param current (H264Ref*) with a surface for a new frame
 * @return (void)
 */
void h264_order(H264Dpb* d, const H264Sps* sps, const H264Slice* s, H264Ref* current) {
    const bool second = h264_second(d, s);
    count_order(d, sps, s, current);
    current->fields = s->field ? (u8)s->field : H264_TOP | H264_BOTTOM;
    if (!second)
        return;
    H264Ref whole = d->held;
    if (s->field == H264_TOP)
        whole.top = current->top;
    else
        whole.bottom = current->bottom;
    whole.fields = (u8)s->field;
    *current     = whole;
}

/**
 * The number a short-term reference has as seen from the current picture.
 * @param r (const H264Ref*)
 * @param sps (const H264Sps*)
 * @param now (u32) frame_num of the current picture
 * @return (int)
 */
static int pic_num(const H264Ref* r, const H264Sps* sps, u32 now) {
    return (int)r->frame_num - (r->frame_num > now ? 1 << (sps->log2_frame_num + 4) : 0);
}

/**
 * The key that sorts a reference into a list: smaller comes first.
 * @param r (const H264Ref*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @param l (int)
 * @return (i64)
 */
static i64 place(const H264Ref* r, const H264Sps* sps, const H264Slice* s, const H264Ref* current,
                 int l) {
    const i64 last = (i64)1 << 40;
    if (r->longterm)
        return 2 * last + r->long_idx;
    if (s->type != 1)
        return -(i64)pic_num(r, sps, current->frame_num);
    const int poc = MIN(r->top, r->bottom), now = MIN(current->top, current->bottom);
    const bool later = poc > now;
    return (later != (l == 1) ? last : 0) + (later ? (i64)poc : -(i64)poc);
}

/**
 * Sort all references into the order a list starts in.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @param l (int)
 * @param list (int*) indexes into the references, -1 where there is none
 * @return (void)
 */
static void first_list(const H264Dpb* d, const H264Sps* sps, const H264Slice* s,
                       const H264Ref* current, int l, int* list) {
    i64 keys[H264_REFS];
    for (int i = 0; i < H264_LIST; i++)
        list[i] = -1;
    for (int i = 0; i < d->n; i++) {
        const i64 key = place(&d->ref[i], sps, s, current, l);
        int at        = i;
        for (; at > 0 && keys[at - 1] > key; at--) {
            keys[at] = keys[at - 1];
            list[at] = list[at - 1];
        }
        keys[at] = key;
        list[at] = i;
    }
}

/**
 * The key that sorts a frame of references before a list of fields is made of it.
 * @param r (const H264Ref*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @param l (int)
 * @return (i64)
 */
static i64 frame_place(const H264Ref* r, const H264Sps* sps, const H264Slice* s,
                       const H264Ref* current, int l) {
    const i64 last = (i64)1 << 40;
    if (r->longterm)
        return r->long_idx;
    if (s->type != 1)
        return -(i64)pic_num(r, sps, current->frame_num);
    const int poc    = r->fields == H264_TOP      ? r->top
                       : r->fields == H264_BOTTOM ? r->bottom
                                                  : MIN(r->top, r->bottom);
    const int now    = s->field == H264_TOP ? current->top : current->bottom;
    const bool later = poc > now;
    return (later != (l == 1) ? last : 0) + (later ? (i64)poc : -(i64)poc);
}

/**
 * Return the next frame of a sorted list that has a field of one kind, and step over it.
 * @param d (const H264Dpb*)
 * @param frames (const int*)
 * @param n (int)
 * @param at (int*)
 * @param field (int) H264_TOP or H264_BOTTOM
 * @return (int) the field as a list has it, or -1
 */
static int next_field(const H264Dpb* d, const int* frames, int n, int* at, int field) {
    while (*at < n) {
        const int i = frames[(*at)++];
        if (d->ref[i].fields & field)
            return i * 2 + (field == H264_BOTTOM);
    }
    return -1;
}

/**
 * Append the fields of short or long frames to a list, the kinds in turn, the own kind first.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @param l (int)
 * @param longterm (bool)
 * @param list (int*)
 * @param used (int) entries that are there
 * @return (int) entries that are there then
 */
static int add_fields(const H264Dpb* d, const H264Sps* sps, const H264Slice* s,
                      const H264Ref* current, int l, bool longterm, int* list, int used) {
    int frames[H264_REFS], n = 0;
    i64 keys[H264_REFS];
    for (int i = 0; i < d->n; i++) {
        if (d->ref[i].longterm != longterm)
            continue;
        const i64 key = frame_place(&d->ref[i], sps, s, current, l);
        int at        = n++;
        for (; at > 0 && keys[at - 1] > key; at--) {
            keys[at]   = keys[at - 1];
            frames[at] = frames[at - 1];
        }
        keys[at]   = key;
        frames[at] = i;
    }
    int field = s->field, same = 0, other = 0;
    while (used < H264_LIST) {
        int* at = field == s->field ? &same : &other;
        int f   = next_field(d, frames, n, at, field);
        if (f < 0) {
            field ^= H264_TOP | H264_BOTTOM;
            f = next_field(d, frames, n, field == s->field ? &same : &other, field);
            if (f < 0)
                break;
        }
        list[used++] = f;
        field ^= H264_TOP | H264_BOTTOM;
    }
    return used;
}

/**
 * Sort all reference fields into the order a list starts in.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @param l (int)
 * @param list (int*) twice the index into the references, and 1 for a bottom field; -1: none
 * @return (void)
 */
static void first_fields(const H264Dpb* d, const H264Sps* sps, const H264Slice* s,
                         const H264Ref* current, int l, int* list) {
    for (int i = 0; i < H264_LIST; i++)
        list[i] = -1;
    const int used = add_fields(d, sps, s, current, l, false, list, 0);
    add_fields(d, sps, s, current, l, true, list, used);
}

/**
 * Return the number that a field reference has as seen from the current field.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param i (int) index of its frame
 * @param field (int) H264_TOP or H264_BOTTOM
 * @return (int)
 */
static int field_num(const H264Dpb* d, const H264Sps* sps, const H264Slice* s, int i, int field) {
    const H264Ref* r = &d->ref[i];
    const int frame  = r->longterm ? r->long_idx : pic_num(r, sps, s->frame_num);
    return 2 * frame + (field == s->field);
}

/**
 * Find the field that a number names.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param longterm (bool)
 * @param num (int)
 * @return (int) as a list has it, or -1
 */
static int find_field(const H264Dpb* d, const H264Sps* sps, const H264Slice* s, bool longterm,
                      int num) {
    for (int i = 0; i < d->n; i++)
        for (int field = H264_TOP; field <= H264_BOTTOM; field++)
            if (d->ref[i].longterm == longterm && d->ref[i].fields & field &&
                field_num(d, sps, s, i, field) == num)
                return i * 2 + (field == H264_BOTTOM);
    return -1;
}

/**
 * Find the reference that a reordering step names.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param now (u32)
 * @param longterm (bool)
 * @param num (int)
 * @return (int) index, or -1
 */
static int find_ref(const H264Dpb* d, const H264Sps* sps, u32 now, bool longterm, int num) {
    for (int i = 0; i < d->n; i++)
        if (d->ref[i].longterm == longterm &&
            (longterm ? d->ref[i].long_idx : pic_num(&d->ref[i], sps, now)) == num)
            return i;
    return -1;
}

/**
 * Move what a slice asks for to the front of a list.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param l (int)
 * @param list (int*)
 * @return (void)
 */
static void reorder(const H264Dpb* d, const H264Sps* sps, const H264Slice* s, int l, int* list) {
    const u32 max = (1u << (sps->log2_frame_num + 4)) << (s->field != 0);
    const u32 now = s->field ? 2 * s->frame_num + 1 : s->frame_num;
    u32 predicted = now;
    for (int i = 0; i < s->nmods[l] && i <= s->active[l]; i++) {
        const H264Op m = s->mods[l][i];
        if (m.op < 2)
            predicted = (m.op ? predicted + m.a + 1 : predicted - m.a - 1) & (max - 1);
        const int num   = m.op == 2 ? (int)m.a : (int)predicted - (predicted > now ? (int)max : 0);
        const int found = s->field ? find_field(d, sps, s, m.op == 2, num)
                                   : find_ref(d, sps, s->frame_num, m.op == 2, num);
        int at          = i;
        while (at < H264_LIST - 1 && list[at] != found)
            at++;
        memmove(list + i + 1, list + i, (size_t)(at - i) * sizeof *list);
        list[i] = found;
    }
}

/**
 * Make the reference lists of a slice.
 * @param d (const H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @param list (int[2][H264_LIST]) indexes into the references, for a field picture twice that and
 * 1 for a bottom field, -1 where there is none
 * @return (void)
 */
void h264_ref_lists(const H264Dpb* d, const H264Sps* sps, const H264Slice* s,
                    const H264Ref* current, int list[2][H264_LIST]) {
    const int lists = s->type == 1 ? 2 : s->type == 0 || s->type == 3;
    for (int l = 0; l < 2; l++)
        (s->field ? first_fields : first_list)(d, sps, s, current, l, list[l]);
    if (lists == 2 && list[1][1] >= 0 && !memcmp(list[0], list[1], sizeof list[0])) {
        const int first = list[1][0];
        list[1][0]      = list[1][1];
        list[1][1]      = first;
    }
    for (int l = 0; l < 2; l++) {
        const int keep = l < lists ? s->active[l] + 1 : 0;
        for (int i = keep; i < H264_LIST; i++)
            list[l][i] = -1;
        if (keep)
            reorder(d, sps, s, l, list[l]);
        for (int i = keep; i < H264_LIST; i++)
            list[l][i] = -1;
    }
}

/**
 * Forget a reference.
 * @param d (H264Dpb*)
 * @param at (int) index, -1: none
 * @return (void)
 */
static void drop(H264Dpb* d, int at) {
    if (at < 0)
        return;
    memmove(d->ref + at, d->ref + at + 1, (size_t)(--d->n - at) * sizeof *d->ref);
}

/**
 * Forget the oldest references until there is room for one more.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param now (u32)
 * @return (void)
 */
static void slide(H264Dpb* d, const H264Sps* sps, u32 now) {
    while (d->n >= MAX(sps->refs, 1)) {
        int oldest = -1;
        for (int i = 0; i < d->n; i++)
            if (!d->ref[i].longterm &&
                (oldest < 0 || pic_num(&d->ref[i], sps, now) < pic_num(&d->ref[oldest], sps, now)))
                oldest = i;
        drop(d, MAX(oldest, 0));
    }
}

/**
 * Take one field out of the references.
 * @param d (H264Dpb*)
 * @param f (int) as a list has it, -1: none
 * @return (void)
 */
static void drop_field(H264Dpb* d, int f) {
    if (f < 0)
        return;
    d->ref[f / 2].fields &= (u8) ~(f % 2 ? H264_BOTTOM : H264_TOP);
    if (!d->ref[f / 2].fields)
        drop(d, f / 2);
}

/**
 * Carry out one marking step of a field picture.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param m (H264Op)
 * @param current (H264Ref*)
 * @return (bool) false: it is one that frames do the same way
 */
static bool mark_field(H264Dpb* d, const H264Sps* sps, const H264Slice* s, H264Op m,
                       H264Ref* current) {
    const int num = (int)(2 * s->frame_num + 1 - m.a - 1);
    if (m.op == 1) {
        drop_field(d, find_field(d, sps, s, false, num));
    } else if (m.op == 2) {
        drop_field(d, find_field(d, sps, s, true, (int)m.a));
    } else if (m.op == 3) {
        const int f = find_field(d, sps, s, false, num);
        for (int i = d->n - 1; f >= 0 && i >= 0; i--)
            if (i != f / 2 && d->ref[i].longterm && d->ref[i].long_idx == (int)m.b)
                drop(d, i);
        const int at = find_field(d, sps, s, false, num);
        if (at >= 0) {
            d->ref[at / 2].longterm = true;
            d->ref[at / 2].long_idx = (int)m.b;
        }
    } else
        return false;
    return true;
}

/**
 * Carry out one marking step.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param m (H264Op)
 * @param current (H264Ref*)
 * @return (void)
 */
static void mark_one(H264Dpb* d, const H264Sps* sps, H264Op m, H264Ref* current) {
    const u32 now = current->frame_num;
    const int num = (int)(now - m.a - 1);
    switch (m.op) {
    case 1:
        drop(d, find_ref(d, sps, now, false, num));
        break;
    case 2:
        drop(d, find_ref(d, sps, now, true, (int)m.a));
        break;
    case 3: {
        drop(d, find_ref(d, sps, now, true, (int)m.b));
        const int at = find_ref(d, sps, now, false, num);
        if (at >= 0) {
            d->ref[at].longterm = true;
            d->ref[at].long_idx = (int)m.b;
        }
        break;
    }
    case 4:
        d->max_long = (int)(m.a - 1u);
        for (int i = d->n - 1; i >= 0; i--)
            if (d->ref[i].longterm && d->ref[i].long_idx > d->max_long)
                drop(d, i);
        break;
    case 5:
        d->n               = 0;
        current->frame_num = 0;
        d->frame_num = d->frame_offset = 0;
        d->poc_msb = d->poc_lsb = 0;
        current->bottom = (int)((u32)current->bottom - (u32)MIN(current->top, current->bottom));
        current->top    = 0;
        break;
    default:
        drop(d, find_ref(d, sps, now, true, (int)m.a));
        current->longterm = true;
        current->long_idx = (int)m.a;
    }
}

/**
 * Carry out the marking steps of a picture.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (H264Ref*)
 * @return (void)
 */
static void mark_all(H264Dpb* d, const H264Sps* sps, const H264Slice* s, H264Ref* current) {
    for (int i = 0; i < s->nmarks; i++)
        if (!s->field || !mark_field(d, sps, s, s->marks[i], current))
            mark_one(d, sps, s->marks[i], current);
}

/**
 * Add a second field to its frame among the references.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*)
 * @param current (const H264Ref*)
 * @return (bool) false: its first field is not one
 */
static bool mark_second(H264Dpb* d, const H264Sps* sps, const H264Slice* s,
                        const H264Ref* current) {
    H264Ref kept = *current;
    mark_all(d, sps, s, &kept);
    for (int i = 0; i < d->n; i++) {
        H264Ref* r = &d->ref[i];
        if (r->surface != current->surface)
            continue;
        r->top    = current->top;
        r->bottom = current->bottom;
        r->fields |= (u8)s->field;
        if (kept.longterm) {
            r->longterm = true;
            r->long_idx = kept.long_idx;
        }
        return true;
    }
    return false;
}

/**
 * Keep a decoded reference picture and let go of those it replaces; a first field is remembered
 * for the second one.
 * @param d (H264Dpb*)
 * @param sps (const H264Sps*)
 * @param s (const H264Slice*) the first of the picture
 * @param current (const H264Ref*)
 * @return (void)
 */
void h264_mark(H264Dpb* d, const H264Sps* sps, const H264Slice* s, const H264Ref* current) {
    H264Ref kept      = *current;
    const bool second = h264_second(d, s);
    d->half           = second ? 0 : s->field;
    d->held           = *current;
    if (!s->ref || (second && mark_second(d, sps, s, current)))
        return;
    kept.longterm = s->idr && s->keep_long;
    kept.long_idx = 0;
    mark_all(d, sps, s, &kept);
    slide(d, sps, kept.frame_num);
    d->ref[d->n++] = kept;
}
