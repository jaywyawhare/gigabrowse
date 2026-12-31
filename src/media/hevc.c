#include "h264.h"
#include "hevc.h"

enum {
    NUT_RADL      = 6,
    NUT_RASL      = 8,
    NUT_BLA       = 16,
    NUT_IDR       = 19,
    NUT_IDR_LP    = 20,
    NUT_IRAP_LAST = 23,
    NUT_SPS       = 33,
    NUT_PPS       = 34,
    HEADER_BYTES  = 16384,
    ENTRY_POINTS  = 4096,
    MAX_SIDE_HEVC = 8192
};

/**
 * Unescape what follows the two header bytes of a NAL unit and set a reader on it.
 * @param nal (Str)
 * @param raw (Buf*)
 * @return (Bits)
 */
static Bits open_nal(Str nal, Buf* raw) {
    h264_unescape(str_sub(nal, 2, MIN(nal.n, HEADER_BYTES)), raw);
    return (Bits){(const u8*)raw->p, raw->n, 0};
}

/**
 * Count the bits it takes to tell n values apart.
 * @param n (u32)
 * @return (int)
 */
static int bits_for(u32 n) {
    int bits = 0;
    while (bits < 31 && 1u << bits < n)
        bits++;
    return bits;
}

/**
 * Read an unsigned number, noting when the standard does not allow it.
 * @param b (Bits*)
 * @param most (u32)
 * @param ok (bool*)
 * @return (u32) 0 when it is too large
 */
static u32 ue_in(Bits* b, u32 most, bool* ok) {
    const u32 v = bits_ue(b);
    *ok         = *ok && v <= most;
    return v <= most ? v : 0;
}

/**
 * The same for a signed number.
 * @param b (Bits*)
 * @param least (i32)
 * @param most (i32)
 * @param ok (bool*)
 * @return (i8)
 */
static i8 se_in(Bits* b, i32 least, i32 most, bool* ok) {
    const i32 v = bits_se(b);
    *ok         = *ok && v >= least && v <= most;
    return v >= least && v <= most ? (i8)v : 0;
}

/**
 * Put a list that is in up-right diagonal order into raster order.
 * @param scan (const u8*)
 * @param side (int) 4 or 8
 * @param out (u8*)
 * @return (void)
 */
static void diagonal(const u8* scan, int side, u8* out) {
    int at = 0;
    for (int sum = 0; sum < 2 * side - 1; sum++)
        for (int y = MIN(sum, side - 1); y >= MAX(sum - side + 1, 0); y--)
            out[y * side + sum - y] = scan[at++];
}

static const u8 coarse_intra[64] = {
    16, 16, 16, 16, 17, 18, 21, 24, 16, 16, 16, 16, 17, 19, 22, 25, 16, 16, 17, 18, 20, 22,
    25, 29, 16, 16, 18, 21, 24, 27, 31, 36, 17, 17, 20, 24, 30, 35, 41, 47, 18, 19, 22, 27,
    35, 44, 54, 65, 21, 22, 25, 31, 41, 54, 70, 88, 24, 25, 29, 36, 47, 65, 88, 115};
static const u8 coarse_inter[64] = {16, 16, 16, 16, 17, 18, 20, 24, 16, 16, 16, 17, 18, 20, 24, 25,
                                    16, 16, 17, 18, 20, 24, 25, 28, 16, 17, 18, 20, 24, 25, 28, 33,
                                    17, 18, 20, 24, 25, 28, 33, 41, 18, 20, 24, 25, 28, 33, 41, 54,
                                    20, 24, 25, 28, 33, 41, 54, 71, 24, 25, 28, 33, 41, 54, 71, 91};

/**
 * Find one scaling matrix of a set of lists.
 * @param l (HevcLists*)
 * @param size (int) 0..3 for sides of 4 to 32
 * @param id (int) matrix, 0..5, for size 3 only 0 and 3
 * @param dc (u8**) where its DC value lies, NULL: it has none
 * @return (u8*)
 */
static u8* matrix(HevcLists* l, int size, int id, u8** dc) {
    *dc = size == 2 ? &l->dc16[id] : size == 3 ? &l->dc32[id / 3] : NULL;
    return size == 0 ? l->l4[id] : size == 1 ? l->l8[id] : size == 2 ? l->l16[id] : l->l32[id / 3];
}

/**
 * Fill one scaling matrix with its default.
 * @param l (HevcLists*)
 * @param size (int)
 * @param id (int)
 * @return (void)
 */
static void default_matrix(HevcLists* l, int size, int id) {
    u8* dc;
    u8* m = matrix(l, size, id, &dc);
    if (size)
        memcpy(m, id < 3 ? coarse_intra : coarse_inter, 64);
    else
        memset(m, 16, 16);
    if (dc)
        *dc = 16;
}

/**
 * Read one scaling matrix, or copy the one it names.
 * @param b (Bits*)
 * @param l (HevcLists*)
 * @param size (int)
 * @param id (int)
 * @return (void)
 */
static void scaling_matrix(Bits* b, HevcLists* l, int size, int id) {
    u8 *dc, *from_dc;
    u8* m       = matrix(l, size, id, &dc);
    const int n = size ? 64 : 16;
    if (!bits_get(b, 1)) {
        const u32 back = bits_ue(b) * (size == 3 ? 3 : 1);
        if (!back || back > (u32)id) {
            default_matrix(l, size, id);
            return;
        }
        const u8* from = matrix(l, size, id - (int)back, &from_dc);
        memcpy(m, from, (size_t)n);
        if (dc)
            *dc = *from_dc;
        return;
    }
    u8 scan[64];
    u32 next = 8;
    if (dc) {
        next = (u32)bits_se(b) + 8;
        *dc  = (u8)next;
    }
    for (int i = 0; i < n; i++) {
        next    = (next + (u32)bits_se(b)) & 255;
        scan[i] = (u8)next;
    }
    diagonal(scan, size ? 8 : 4, m);
}

/**
 * Give every scaling matrix its default.
 * @param l (HevcLists*)
 * @return (void)
 */
static void default_lists(HevcLists* l) {
    for (int size = 0; size < 4; size++)
        for (int id = 0; id < 6; id += size == 3 ? 3 : 1)
            default_matrix(l, size, id);
}

/**
 * Read scaling_list_data.
 * @param b (Bits*)
 * @param l (HevcLists*)
 * @return (void)
 */
static void scaling_data(Bits* b, HevcLists* l) {
    for (int size = 0; size < 4; size++)
        for (int id = 0; id < 6; id += size == 3 ? 3 : 1)
            scaling_matrix(b, l, size, id);
}

/**
 * Add a picture to a reference picture set.
 * @param r (HevcRps*)
 * @param delta (i32)
 * @param used (bool)
 * @return (void)
 */
static void rps_add(HevcRps* r, i32 delta, bool used) {
    if (r->n >= HEVC_DELTAS)
        return;
    r->used |= (u16)(used << r->n);
    r->delta[r->n++] = delta;
}

/**
 * Read a reference picture set that is predicted from an earlier one.
 * @param b (Bits*)
 * @param from (const HevcRps*)
 * @param r (HevcRps*)
 * @return (void)
 */
static void rps_predicted(Bits* b, const HevcRps* from, HevcRps* r) {
    const bool minus = bits_get(b, 1);
    const i32 by = (i32)(bits_ue(b) & 0x7fff) + 1, shift = minus ? -by : by;
    bool used[HEVC_DELTAS + 1], take[HEVC_DELTAS + 1];
    for (int j = 0; j <= from->n; j++) {
        used[j] = bits_get(b, 1);
        take[j] = used[j] || bits_get(b, 1);
    }
    for (int side = -1; side <= 1; side += 2) {
        const int near = side < 0 ? from->neg : 0, far = side < 0 ? from->n : from->neg;
        for (int j = far - 1; j >= near; j--)
            if ((from->delta[j] + shift) * side > 0 && take[j])
                rps_add(r, from->delta[j] + shift, used[j]);
        if (shift * side > 0 && take[from->n])
            rps_add(r, shift, used[from->n]);
        const int first = side < 0 ? 0 : from->neg, last = side < 0 ? from->neg : from->n;
        for (int j = first; j < last; j++)
            if ((from->delta[j] + shift) * side > 0 && take[j])
                rps_add(r, from->delta[j] + shift, used[j]);
        if (side < 0)
            r->neg = r->n;
    }
}

/**
 * Read st_ref_pic_set.
 * @param b (Bits*)
 * @param sets (const HevcRps*) those of the sequence
 * @param at (int) index of this one
 * @param in_slice (bool) it lies in a slice header, after all of the sequence's
 * @param r (HevcRps*)
 * @return (bool)
 */
static bool rps_read(Bits* b, const HevcRps* sets, int at, bool in_slice, HevcRps* r) {
    memset(r, 0, sizeof *r);
    if (at && bits_get(b, 1)) {
        const u32 back = in_slice ? bits_ue(b) + 1 : 1;
        if (back > (u32)at)
            return false;
        rps_predicted(b, &sets[at - (int)back], r);
        return true;
    }
    const u32 neg = bits_ue(b), pos = bits_ue(b);
    if (neg > HEVC_DELTAS || pos > HEVC_DELTAS - neg)
        return false;
    i32 poc = 0;
    for (u32 i = 0; i < neg + pos; i++) {
        if (i == neg)
            poc = 0;
        const i32 step = (i32)(bits_ue(b) & 0x7fff) + 1;
        poc += i < neg ? -step : step;
        rps_add(r, poc, bits_get(b, 1));
    }
    r->neg = (u8)neg;
    return true;
}

/**
 * Read profile_tier_level and tell whether the profile is Main or Main 10.
 * @param b (Bits*)
 * @param subs (int) sub-layers beyond the first
 * @return (bool)
 */
static bool profile_tier_level(Bits* b, int subs) {
    bits_get(b, 3);
    const u32 idc = bits_get(b, 5), compatible = bits_get(b, 32);
    bits_get(b, 56);
    u32 profile = 0, level = 0;
    for (int i = 0; i < subs; i++) {
        profile |= bits_get(b, 1) << i;
        level |= bits_get(b, 1) << i;
    }
    if (subs)
        bits_get(b, 2 * (8 - subs));
    for (int i = 0; i < subs; i++) {
        if (profile >> i & 1) {
            bits_get(b, 56);
            bits_get(b, 32);
        }
        if (level >> i & 1)
            bits_get(b, 8);
    }
    return (idc >= 1 && idc <= 3) || compatible & 0x60000000u;
}

/**
 * Read the picture size, its window and depth; only 4:2:0 of 8 or 10 bits is taken.
 * @param b (Bits*)
 * @param s (HevcSps*)
 * @return (bool)
 */
static bool sps_format(Bits* b, HevcSps* s) {
    const u32 chroma = bits_ue(b);
    s->w             = bits_ue(b);
    s->h             = bits_ue(b);
    if (bits_get(b, 1))
        for (int i = 0; i < 4; i++) {
            const u32 side = bits_ue(b);
            s->crop[i]     = MIN(side, MAX_SIDE_HEVC) * 2;
        }
    const u32 luma = bits_ue(b), color = bits_ue(b);
    s->depth = (u8)luma;
    return chroma == 1 && luma == color && (luma == 0 || luma == 2) && s->w >= 16 && s->h >= 16 &&
           s->w <= MAX_SIDE_HEVC && s->h <= MAX_SIDE_HEVC && s->crop[0] + s->crop[1] < s->w &&
           s->crop[2] + s->crop[3] < s->h;
}

/**
 * Read the sizes of coding and transform blocks.
 * @param b (Bits*)
 * @param s (HevcSps*)
 * @return (bool)
 */
static bool sps_blocks(Bits* b, HevcSps* s) {
    bool ok      = true;
    const u32 cb = ue_in(b, 3, &ok) + 3, diff_cb = ue_in(b, 3, &ok);
    const u32 tb = ue_in(b, 3, &ok) + 2, diff_tb = ue_in(b, 3, &ok);
    const u32 ctb = cb + diff_cb;
    s->hier_inter = (u8)ue_in(b, 4, &ok);
    s->hier_intra = (u8)ue_in(b, 4, &ok);
    if (!ok || ctb < 4 || ctb > 6 || tb >= cb || tb + diff_tb > MIN(ctb, 5))
        return false;
    s->log2_min_cb = (u8)cb;
    s->diff_cb     = (u8)diff_cb;
    s->log2_min_tb = (u8)tb;
    s->diff_tb     = (u8)diff_tb;
    return s->hier_inter <= ctb - tb && s->hier_intra <= ctb - tb && !(s->w & ((1u << cb) - 1)) &&
           !(s->h & ((1u << cb) - 1));
}

/**
 * Read the coding tools of a sequence.
 * @param b (Bits*)
 * @param s (HevcSps*)
 * @return (bool)
 */
static bool sps_tools(Bits* b, HevcSps* s) {
    s->scaled = (u8)bits_get(b, 1);
    default_lists(&s->lists);
    if (s->scaled && bits_get(b, 1))
        scaling_data(b, &s->lists);
    s->amp = (u8)bits_get(b, 1);
    s->sao = (u8)bits_get(b, 1);
    s->pcm = (u8)bits_get(b, 1);
    if (s->pcm) {
        s->pcm_luma     = (u8)bits_get(b, 4);
        s->pcm_chroma   = (u8)bits_get(b, 4);
        bool ok         = true;
        const u32 least = ue_in(b, 2, &ok) + 3, more = ue_in(b, 2, &ok);
        s->log2_min_pcm   = (u8)least;
        s->diff_pcm       = (u8)more;
        s->pcm_unfiltered = (u8)bits_get(b, 1);
        return ok && least >= MIN(s->log2_min_cb, 5) &&
               least + more <= MIN(s->log2_min_cb + s->diff_cb, 5) && s->pcm_luma <= s->depth + 7 &&
               s->pcm_chroma <= s->depth + 7;
    }
    return true;
}

/**
 * Read the reference sets of a sequence and the flags that follow.
 * @param b (Bits*)
 * @param s (HevcSps*)
 * @return (bool)
 */
static bool sps_refs(Bits* b, HevcSps* s) {
    const u32 n = bits_ue(b);
    if (n >= HEVC_SETS)
        return false;
    s->nsets = (u8)n;
    for (u32 i = 0; i < n; i++)
        if (!rps_read(b, s->sets, (int)i, false, &s->sets[i]))
            return false;
    s->long_present = (u8)bits_get(b, 1);
    if (s->long_present) {
        const u32 count = bits_ue(b);
        if (count > HEVC_LT)
            return false;
        s->nlong = (u8)count;
        for (u32 i = 0; i < count; i++) {
            s->long_lsb[i] = (u16)bits_get(b, s->log2_poc);
            s->long_used |= bits_get(b, 1) << i;
        }
    }
    s->tmvp      = (u8)bits_get(b, 1);
    s->smoothing = (u8)bits_get(b, 1);
    return true;
}

/**
 * Read a sequence parameter set into its place.
 * @param b (Bits*)
 * @param sets (HevcSets*)
 * @return (bool)
 */
static bool read_sps(Bits* b, HevcSets* sets) {
    bits_get(b, 4);
    const int subs = (int)bits_get(b, 3);
    bits_get(b, 1);
    const bool taken = profile_tier_level(b, subs);
    const u32 id     = bits_ue(b);
    if (id >= HEVC_SPS_IDS)
        return false;
    HevcSps* s = &sets->sps[id];
    memset(s, 0, sizeof *s);
    if (!taken || !sps_format(b, s))
        return false;
    bool ok     = true;
    s->log2_poc = (u8)(ue_in(b, 12, &ok) + 4);
    if (!ok)
        return false;
    const bool all = bits_get(b, 1);
    for (int i = all ? 0 : subs; i <= subs; i++) {
        const u32 kept = bits_ue(b);
        s->dpb         = (u8)MIN(kept, HEVC_DELTAS - 1);
        bits_ue(b);
        bits_ue(b);
    }
    if (!sps_blocks(b, s) || !sps_tools(b, s))
        return false;
    s->ok = sps_refs(b, s) && b->at <= b->n * 8;
    return s->ok;
}

/**
 * Read the tiles of a picture parameter set.
 * @param b (Bits*)
 * @param p (HevcPps*)
 * @return (bool)
 */
static bool pps_tiles(Bits* b, HevcPps* p) {
    const u32 cols = bits_ue(b) + 1, rows = bits_ue(b) + 1;
    if (cols > HEVC_COLS || rows > HEVC_ROWS)
        return false;
    p->cols    = (u8)cols;
    p->rows    = (u8)rows;
    p->uniform = (u8)bits_get(b, 1);
    if (!p->uniform) {
        bool ok = true;
        for (u32 i = 0; i + 1 < cols; i++)
            p->col_w[i] = (u16)(ue_in(b, MAX_SIDE_HEVC / 16, &ok) + 1);
        for (u32 i = 0; i + 1 < rows; i++)
            p->row_h[i] = (u16)(ue_in(b, MAX_SIDE_HEVC / 16, &ok) + 1);
        if (!ok)
            return false;
    }
    p->tiles_filtered = (u8)bits_get(b, 1);
    return true;
}

/**
 * Read the quantizer and prediction fields of a picture parameter set.
 * @param b (Bits*)
 * @param p (HevcPps*)
 * @param ok (bool*)
 * @return (void)
 */
static void pps_quant(Bits* b, HevcPps* p, bool* ok) {
    p->qp             = se_in(b, -38, 25, ok);
    p->constrained    = (u8)bits_get(b, 1);
    p->transform_skip = (u8)bits_get(b, 1);
    p->cu_qp          = (u8)bits_get(b, 1);
    if (p->cu_qp)
        p->cu_qp_depth = (u8)ue_in(b, 3, ok);
    p->cb             = se_in(b, -12, 12, ok);
    p->cr             = se_in(b, -12, 12, ok);
    p->chroma_offsets = (u8)bits_get(b, 1);
    p->weighted       = (u8)bits_get(b, 1);
    p->bipred         = (u8)bits_get(b, 1);
    p->bypass         = (u8)bits_get(b, 1);
}

/**
 * Read the loop filter, scaling and extension fields that end a picture parameter set.
 * @param b (Bits*)
 * @param p (HevcPps*)
 * @param ok (bool*)
 * @return (void)
 */
static void pps_filters(Bits* b, HevcPps* p, bool* ok) {
    p->slices_filtered = (u8)bits_get(b, 1);
    if (bits_get(b, 1)) {
        p->deblock_override = (u8)bits_get(b, 1);
        p->deblock_off      = (u8)bits_get(b, 1);
        if (!p->deblock_off) {
            p->beta = se_in(b, -6, 6, ok);
            p->tc   = se_in(b, -6, 6, ok);
        }
    }
    p->scaled = (u8)bits_get(b, 1);
    if (p->scaled) {
        default_lists(&p->lists);
        scaling_data(b, &p->lists);
    }
    p->list_mods   = (u8)bits_get(b, 1);
    p->merge_level = (u8)ue_in(b, 4, ok);
    p->extension   = (u8)bits_get(b, 1);
}

/**
 * Read a picture parameter set into its place.
 * @param b (Bits*)
 * @param sets (HevcSets*)
 * @return (bool)
 */
static bool read_pps(Bits* b, HevcSets* sets) {
    const u32 id = bits_ue(b), sps = bits_ue(b);
    if (id >= HEVC_PPS_IDS || sps >= HEVC_SPS_IDS)
        return false;
    HevcPps* p = &sets->pps[id];
    memset(p, 0, sizeof *p);
    p->sps_id      = (u8)sps;
    p->dependent   = (u8)bits_get(b, 1);
    p->output_flag = (u8)bits_get(b, 1);
    p->extra_bits  = (u8)bits_get(b, 3);
    p->sign_hiding = (u8)bits_get(b, 1);
    p->cabac_init  = (u8)bits_get(b, 1);
    for (int i = 0; i < 2; i++) {
        const u32 refs = bits_ue(b) + 1;
        if (refs > HEVC_REFS)
            return false;
        p->refs[i] = (u8)refs;
    }
    bool ok = true;
    pps_quant(b, p, &ok);
    p->tiles   = (u8)bits_get(b, 1);
    p->entropy = (u8)bits_get(b, 1);
    p->cols = p->rows = p->uniform = p->tiles_filtered = 1;
    if (p->tiles && !pps_tiles(b, p))
        return false;
    pps_filters(b, p, &ok);
    p->ok = ok && b->at <= b->n * 8;
    return p->ok;
}

/**
 * Keep a sequence or picture parameter set; other NAL units are passed over.
 * @param sets (HevcSets*)
 * @param nal (Str) with its two header bytes
 * @return (bool) false: a set that cannot be decoded
 */
bool hevc_params(HevcSets* sets, Str nal) {
    if (nal.n < 3)
        return false;
    const int type = (u8)nal.p[0] >> 1 & 63;
    if (type != NUT_SPS && type != NUT_PPS)
        return true;
    Buf raw       = {0};
    Bits b        = open_nal(nal, &raw);
    const bool ok = type == NUT_SPS ? read_sps(&b, sets) : read_pps(&b, sets);
    buf_free(&raw);
    return ok;
}

/**
 * Count the pictures a slice may predict from.
 * @param s (const HevcSlice*)
 * @return (u32)
 */
static u32 used_refs(const HevcSlice* s) {
    u32 n = 0;
    for (int i = 0; i < s->rps.n; i++)
        n += s->rps.used >> i & 1;
    for (int i = 0; i < s->nlong; i++)
        n += s->longs[i].used;
    return n;
}

/**
 * Read the long-term pictures a slice names.
 * @param b (Bits*)
 * @param sps (const HevcSps*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_longs(Bits* b, const HevcSps* sps, HevcSlice* s) {
    const u32 kept = sps->nlong ? bits_ue(b) : 0, own = bits_ue(b);
    if (kept > sps->nlong || own > HEVC_DELTAS || kept + own > HEVC_DELTAS)
        return false;
    s->nlong = (u8)(kept + own);
    for (u32 i = 0, cycle = 0; i < s->nlong; i++) {
        HevcLong* l = &s->longs[i];
        if (i < kept) {
            const u32 at = bits_get(b, bits_for(sps->nlong));
            if (at >= sps->nlong)
                return false;
            l->lsb  = sps->long_lsb[at];
            l->used = sps->long_used >> at & 1;
        } else {
            l->lsb  = bits_get(b, sps->log2_poc);
            l->used = bits_get(b, 1);
        }
        if (i == kept)
            cycle = 0;
        l->has_msb = bits_get(b, 1);
        cycle += l->has_msb ? bits_ue(b) : 0;
        l->cycle = cycle;
    }
    return true;
}

/**
 * Read where the picture of a slice stands and what it refers to.
 * @param b (Bits*)
 * @param sps (const HevcSps*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_order(Bits* b, const HevcSps* sps, HevcSlice* s) {
    memset(&s->rps, 0, sizeof s->rps);
    s->poc_lsb = s->set_bits = 0;
    s->nlong = s->tmvp = 0;
    if (s->nut == NUT_IDR || s->nut == NUT_IDR_LP)
        return true;
    s->poc_lsb = bits_get(b, sps->log2_poc);
    if (!bits_get(b, 1)) {
        const size_t from = b->at;
        if (!rps_read(b, sps->sets, sps->nsets, true, &s->rps))
            return false;
        s->set_bits = (u32)(b->at - from);
    } else {
        const u32 at = sps->nsets > 1 ? bits_get(b, bits_for(sps->nsets)) : 0;
        if (at >= sps->nsets)
            return false;
        s->rps = sps->sets[at];
    }
    if (sps->long_present && !slice_longs(b, sps, s))
        return false;
    if (sps->tmvp)
        s->tmvp = (u8)bits_get(b, 1);
    return true;
}

/**
 * Read one entry of the weight table of a list.
 * @param b (Bits*)
 * @param s (const HevcSlice*)
 * @param w (HevcWeights*)
 * @param i (int)
 * @param flags (u32) 1: luma is there, 2: chroma is there
 * @return (void)
 */
static void weight(Bits* b, const HevcSlice* s, HevcWeights* w, int i, u32 flags) {
    if (flags & 1) {
        w->luma[i]        = (i8)bits_se(b);
        w->luma_offset[i] = (i8)bits_se(b);
    }
    for (int j = 0; j < 2 && flags & 2; j++) {
        const int delta = (i8)bits_se(b), read = bits_se(b), offset = CLAMP(read, -1024, 1024);
        const int scale        = (1 << s->chroma_denom) + delta;
        const int moved        = offset - ((128 * scale) >> s->chroma_denom) + 128;
        w->chroma[i][j]        = (i8)delta;
        w->chroma_offset[i][j] = (i8)CLAMP(moved, -128, 127);
    }
}

/**
 * Read pred_weight_table.
 * @param b (Bits*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_weights(Bits* b, HevcSlice* s) {
    const u32 luma   = bits_ue(b);
    const int chroma = (int)luma + bits_se(b);
    if (luma > 7 || chroma < 0 || chroma > 7)
        return false;
    s->luma_denom   = (u8)luma;
    s->chroma_denom = (i8)chroma;
    for (int l = 0; l < (s->type == HEVC_B ? 2 : 1); l++) {
        u32 ys = 0, cs = 0;
        for (int i = 0; i < s->active[l]; i++)
            ys |= bits_get(b, 1) << i;
        for (int i = 0; i < s->active[l]; i++)
            cs |= bits_get(b, 1) << i;
        for (int i = 0; i < s->active[l]; i++)
            weight(b, s, &s->weights[l], i, (ys >> i & 1) | (cs >> i & 1) << 1);
    }
    s->chroma_denom = (i8)(chroma - (int)luma);
    return true;
}

/**
 * Read how many references each list has and how they are reordered.
 * @param b (Bits*)
 * @param pps (const HevcPps*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_lists(Bits* b, const HevcPps* pps, HevcSlice* s) {
    const int lists = s->type == HEVC_B ? 2 : 1;
    const u32 total = used_refs(s);
    for (int l = 0; l < lists; l++)
        s->active[l] = pps->refs[l];
    if (bits_get(b, 1))
        for (int l = 0; l < lists; l++) {
            const u32 n = bits_ue(b) + 1;
            if (n > HEVC_REFS)
                return false;
            s->active[l] = (u8)n;
        }
    if (!total || total > HEVC_REFS)
        return false;
    if (!pps->list_mods || total < 2)
        return true;
    for (int l = 0; l < lists; l++) {
        s->modded[l] = (u8)bits_get(b, 1);
        for (int i = 0; s->modded[l] && i < s->active[l]; i++) {
            s->mods[l][i] = (u8)bits_get(b, bits_for(total));
            if (s->mods[l][i] >= total)
                return false;
        }
    }
    return true;
}

/**
 * Read what only P and B slices have.
 * @param b (Bits*)
 * @param pps (const HevcPps*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_inter(Bits* b, const HevcPps* pps, HevcSlice* s) {
    const bool two = s->type == HEVC_B;
    if (!slice_lists(b, pps, s))
        return false;
    if (two)
        s->mvd_l1_zero = (u8)bits_get(b, 1);
    if (pps->cabac_init)
        s->cabac_init = (u8)bits_get(b, 1);
    if (s->tmvp) {
        s->collocated_l0 = two ? (u8)bits_get(b, 1) : 1;
        s->collocated    = 0;
        const u32 at     = s->active[!s->collocated_l0] > 1 ? bits_ue(b) : 0;
        if (at >= s->active[!s->collocated_l0])
            return false;
        s->collocated = (u8)at;
    }
    if ((pps->weighted && !two) || (pps->bipred && two))
        if (!slice_weights(b, s))
            return false;
    const u32 fewer = bits_ue(b);
    s->merge_left   = (u8)fewer;
    return fewer < 5;
}

/**
 * Read the quantizer and loop filter fields of a slice.
 * @param b (Bits*)
 * @param pps (const HevcPps*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_filters(Bits* b, const HevcPps* pps, HevcSlice* s) {
    bool ok     = true;
    s->qp_delta = se_in(b, -101, 101, &ok);
    if (pps->chroma_offsets) {
        s->cb = se_in(b, -12, 12, &ok);
        s->cr = se_in(b, -12, 12, &ok);
    }
    s->deblock_off = pps->deblock_off;
    s->beta        = pps->beta;
    s->tc          = pps->tc;
    if (pps->deblock_override && bits_get(b, 1)) {
        s->deblock_off = (u8)bits_get(b, 1);
        if (!s->deblock_off) {
            s->beta = se_in(b, -6, 6, &ok);
            s->tc   = se_in(b, -6, 6, &ok);
        }
    }
    s->filtered = pps->slices_filtered;
    if (pps->slices_filtered && (s->sao_luma || s->sao_chroma || !s->deblock_off))
        s->filtered = (u8)bits_get(b, 1);
    return ok;
}

/**
 * Read what an independent slice segment says; dependent ones share it.
 * @param b (Bits*)
 * @param sps (const HevcSps*)
 * @param pps (const HevcPps*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
static bool slice_body(Bits* b, const HevcSps* sps, const HevcPps* pps, HevcSlice* s) {
    bits_get(b, pps->extra_bits);
    const u32 type = bits_ue(b);
    if (type > HEVC_I)
        return false;
    s->type   = (u8)type;
    s->output = pps->output_flag ? (u8)bits_get(b, 1) : 1;
    if (!slice_order(b, sps, s))
        return false;
    s->sao_luma = s->sao_chroma = 0;
    if (sps->sao) {
        s->sao_luma   = (u8)bits_get(b, 1);
        s->sao_chroma = (u8)bits_get(b, 1);
    }
    s->active[0] = s->active[1] = s->modded[0] = s->modded[1] = 0;
    s->mvd_l1_zero = s->cabac_init = s->merge_left = s->luma_denom = 0;
    s->collocated_l0                                               = 1;
    s->collocated                                                  = 0xff;
    s->chroma_denom                                                = 0;
    s->cb = s->cr = 0;
    memset(s->weights, 0, sizeof s->weights);
    if (type != HEVC_I && !slice_inter(b, pps, s))
        return false;
    return slice_filters(b, pps, s);
}

/**
 * Tell whether a picture parameter set fits the sequence it is used with.
 * @param sps (const HevcSps*)
 * @param pps (const HevcPps*)
 * @return (bool)
 */
static bool pps_fits(const HevcSps* sps, const HevcPps* pps) {
    const u32 ctb = sps->log2_min_cb + sps->diff_cb, side = 1u << ctb;
    const u32 wide = (sps->w + side - 1) / side, high = (sps->h + side - 1) / side;
    u32 used_w = 0, used_h = 0;
    for (u32 i = 0; !pps->uniform && i + 1 < pps->cols; i++)
        used_w += pps->col_w[i];
    for (u32 i = 0; !pps->uniform && i + 1 < pps->rows; i++)
        used_h += pps->row_h[i];
    return pps->cols <= wide && pps->rows <= high && used_w < wide && used_h < high &&
           pps->cu_qp_depth <= sps->diff_cb && pps->merge_level <= ctb - 2 &&
           pps->qp >= -26 - 6 * sps->depth;
}

/**
 * Pass over entry points, header extension and alignment.
 * @param b (Bits*)
 * @param pps (const HevcPps*)
 * @return (bool)
 */
static bool slice_end(Bits* b, const HevcPps* pps) {
    if (pps->tiles || pps->entropy) {
        const u32 n = bits_ue(b);
        if (n > ENTRY_POINTS)
            return false;
        const u32 len = n ? bits_ue(b) + 1 : 0;
        if (len > 32)
            return false;
        for (u32 i = 0; i < n; i++)
            bits_get(b, (int)len);
    }
    if (pps->extension) {
        const u32 n = bits_ue(b);
        if (n > 256)
            return false;
        for (u32 i = 0; i < n; i++)
            bits_get(b, 8);
    }
    const bool one = bits_get(b, 1);
    b->at          = (b->at + 7) / 8 * 8;
    return one && b->at < b->n * 8;
}

/**
 * Count the coding tree blocks of a picture.
 * @param sps (const HevcSps*)
 * @return (u32)
 */
static u32 blocks(const HevcSps* sps) {
    const u32 side = 1u << (sps->log2_min_cb + sps->diff_cb);
    return ((sps->w + side - 1) / side) * ((sps->h + side - 1) / side);
}

/**
 * Read a slice segment header. A dependent segment keeps what the one before it left in s.
 * @param nal (Str) with its two header bytes
 * @param sets (const HevcSets*)
 * @param s (HevcSlice*)
 * @return (bool)
 */
bool hevc_slice(Str nal, const HevcSets* sets, HevcSlice* s) {
    if (nal.n < 3 || !((u8)nal.p[1] & 7))
        return false;
    Buf raw  = {0};
    Bits b   = open_nal(nal, &raw);
    s->nut   = (u8)nal.p[0] >> 1 & 63;
    s->tid   = (u8)(((u8)nal.p[1] & 7) - 1);
    s->first = (u8)bits_get(&b, 1);
    if (s->nut >= NUT_BLA && s->nut <= NUT_IRAP_LAST)
        bits_get(&b, 1);
    const u32 id       = bits_ue(&b);
    const HevcPps* pps = id < HEVC_PPS_IDS ? &sets->pps[id] : NULL;
    bool ok = pps && pps->ok && sets->sps[pps->sps_id].ok && pps_fits(&sets->sps[pps->sps_id], pps);
    if (ok) {
        const HevcSps* sps = &sets->sps[pps->sps_id];
        s->pps_id          = (u8)id;
        s->dependent       = 0;
        s->address         = 0;
        if (!s->first) {
            s->dependent = pps->dependent ? (u8)bits_get(&b, 1) : 0;
            s->address   = bits_get(&b, bits_for(blocks(sps)));
        }
        ok = s->address < blocks(sps) && (s->dependent || slice_body(&b, sps, pps, s)) &&
             slice_end(&b, pps);
    }
    s->header_bytes = (u32)(b.at / 8) + 2;
    buf_free(&raw);
    return ok;
}

/**
 * Tell whether a picture of this type is one the order counts of later pictures build on.
 * @param s (const HevcSlice*)
 * @return (bool)
 */
static bool anchors(const HevcSlice* s) {
    return !s->tid && !(s->nut >= NUT_RADL && s->nut <= NUT_RASL + 1) &&
           !(s->nut < NUT_BLA && !(s->nut & 1));
}

/**
 * Find a kept picture by its order count, or by its low bits only.
 * @param d (const HevcDpb*)
 * @param poc (i32)
 * @param mask (i32) -1: all bits
 * @return (int) index, or -1
 */
static int find_pic(const HevcDpb* d, i32 poc, i32 mask) {
    for (int i = 0; i < d->n; i++)
        if ((d->pic[i].poc & mask) == poc)
            return i;
    return -1;
}

/**
 * Note that a kept picture is in the current reference set.
 * @param d (HevcDpb*)
 * @param at (int) index, -1: there is no such picture
 * @param flags (u8)
 * @param used (bool) the current picture predicts from it
 * @param list (u8*)
 * @param n (u8*)
 * @return (bool) false: a picture that is needed is missing
 */
static bool mark(HevcDpb* d, int at, u8 flags, bool used, u8* list, u8* n) {
    if (at < 0)
        return !used;
    d->pic[at].flags = (u8)(0x80 | flags);
    if (used)
        list[(*n)++] = (u8)at;
    return true;
}

/**
 * Apply the reference set of a picture: mark what it names and forget the rest.
 * @param d (HevcDpb*)
 * @param sps (const HevcSps*)
 * @param s (const HevcSlice*)
 * @param poc (i32) of the current picture
 * @return (bool) false: a picture that is needed is missing
 */
static bool apply_set(HevcDpb* d, const HevcSps* sps, const HevcSlice* s, i32 poc) {
    const i32 max = 1 << sps->log2_poc;
    bool ok       = true;
    d->nbefore = d->nafter = d->nlongs = 0;
    for (int i = 0; i < d->n; i++)
        d->pic[i].flags = 0;
    for (int i = 0; i < s->nlong; i++) {
        const HevcLong* l = &s->longs[i];
        const i32 whole   = (i32)((u32)poc - l->cycle * (u32)max - (u32)(poc & (max - 1)) + l->lsb);
        const int at      = l->has_msb ? find_pic(d, whole, -1) : find_pic(d, (i32)l->lsb, max - 1);
        ok &= mark(d, at, (u8)(HEVC_LONG | (l->used ? HEVC_LT_CURRENT : 0)), l->used, d->longs,
                   &d->nlongs);
    }
    for (int i = 0; i < s->rps.n; i++) {
        const bool used = s->rps.used >> i & 1, before = i < s->rps.neg;
        const u8 flags = !used ? 0 : before ? HEVC_ST_BEFORE : HEVC_ST_AFTER;
        ok &= mark(d, find_pic(d, (i32)((u32)poc + (u32)s->rps.delta[i]), -1), flags, used,
                   before ? d->before : d->after, before ? &d->nbefore : &d->nafter);
    }
    int kept = 0;
    u8 moved[HEVC_DELTAS];
    for (int i = 0; i < d->n; i++)
        if (d->pic[i].flags) {
            moved[i]     = (u8)kept;
            d->pic[kept] = d->pic[i];
            d->pic[kept++].flags &= 0x7f;
        }
    d->n = kept;
    for (int i = 0; i < d->nbefore; i++)
        d->before[i] = moved[d->before[i]];
    for (int i = 0; i < d->nafter; i++)
        d->after[i] = moved[d->after[i]];
    for (int i = 0; i < d->nlongs; i++)
        d->longs[i] = moved[d->longs[i]];
    return ok;
}

/**
 * Start a picture: give it its order count and settle the references.
 * @param d (HevcDpb*) running false: nothing has been decoded since the start or a seek
 * @param sps (const HevcSps*)
 * @param s (const HevcSlice*) the first of the picture
 * @param current (HevcPic*)
 * @return (bool) false: the picture cannot be decoded from what there is
 */
bool hevc_start(HevcDpb* d, const HevcSps* sps, const HevcSlice* s, HevcPic* current) {
    const bool irap  = s->nut >= NUT_BLA && s->nut <= NUT_IRAP_LAST;
    const bool fresh = irap && (s->nut <= NUT_IDR_LP || !d->running);
    if (!irap && (!d->running || (d->skip_leading && (s->nut == NUT_RASL || s->nut == 9))))
        return false;
    if (irap)
        d->skip_leading = fresh;
    if (fresh) {
        d->n   = 0;
        d->poc = 0;
    }
    const i32 max = 1 << sps->log2_poc, lsb = (i32)s->poc_lsb;
    const i32 last = d->poc & (max - 1);
    i32 msb        = d->poc - last;
    if (lsb < last && last - lsb >= max / 2)
        msb = (i32)((u32)msb + (u32)max);
    else if (lsb > last && lsb - last > max / 2)
        msb = (i32)((u32)msb - (u32)max);
    current->poc   = (i32)((u32)(fresh ? 0 : msb) + (u32)lsb);
    current->flags = 0;
    if (!apply_set(d, sps, s, current->poc))
        return false;
    d->running = true;
    return true;
}

/**
 * Make the reference lists of a slice.
 * @param d (const HevcDpb*) as hevc_start left it
 * @param s (const HevcSlice*)
 * @param list (u8[2][HEVC_REFS]) indexes into the kept pictures, 0xff where there is none
 * @return (void)
 */
void hevc_ref_lists(const HevcDpb* d, const HevcSlice* s, u8 list[2][HEVC_REFS]) {
    memset(list, 0xff, 2 * HEVC_REFS);
    for (int l = 0; l < (s->type == HEVC_B ? 2 : s->type == HEVC_P); l++) {
        u8 all[3 * HEVC_DELTAS];
        int n           = 0;
        const u8* first = l ? d->after : d->before;
        const u8* next  = l ? d->before : d->after;
        const int nf = l ? d->nafter : d->nbefore, nn = l ? d->nbefore : d->nafter;
        memcpy(all, first, (size_t)nf);
        memcpy(all + nf, next, (size_t)nn);
        memcpy(all + nf + nn, d->longs, d->nlongs);
        n = nf + nn + d->nlongs;
        for (int i = 0; n && i < s->active[l]; i++)
            list[l][i] = all[(s->modded[l] ? s->mods[l][i] : i) % n];
    }
}

/**
 * Keep a decoded picture for those that follow.
 * @param d (HevcDpb*)
 * @param s (const HevcSlice*) the first of the picture
 * @param current (const HevcPic*)
 * @return (void)
 */
void hevc_keep(HevcDpb* d, const HevcSlice* s, const HevcPic* current) {
    if (d->n == HEVC_REFS)
        memmove(d->pic, d->pic + 1, (size_t)--d->n * sizeof *d->pic);
    d->pic[d->n++] = *current;
    if (anchors(s))
        d->poc = current->poc;
}
