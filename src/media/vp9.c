#include "vp9.h"

enum { SEG_Q, SEG_LEVEL, SEG_REF, SEG_SKIP };

enum { SYNC = 0x498342 };

static const i16 dc_q[256] = {
    4,    8,    8,    9,   10,  11,  12,  12,  13,  14,  15,  16,  17,  18,  19,   19,   20,   21,
    22,   23,   24,   25,  26,  26,  27,  28,  29,  30,  31,  32,  32,  33,  34,   35,   36,   37,
    38,   38,   39,   40,  41,  42,  43,  43,  44,  45,  46,  47,  48,  48,  49,   50,   51,   52,
    53,   53,   54,   55,  56,  57,  57,  58,  59,  60,  61,  62,  62,  63,  64,   65,   66,   66,
    67,   68,   69,   70,  70,  71,  72,  73,  74,  74,  75,  76,  77,  78,  78,   79,   80,   81,
    81,   82,   83,   84,  85,  85,  87,  88,  90,  92,  93,  95,  96,  98,  99,   101,  102,  104,
    105,  107,  108,  110, 111, 113, 114, 116, 117, 118, 120, 121, 123, 125, 127,  129,  131,  134,
    136,  138,  140,  142, 144, 146, 148, 150, 152, 154, 156, 158, 161, 164, 166,  169,  172,  174,
    177,  180,  182,  185, 187, 190, 192, 195, 199, 202, 205, 208, 211, 214, 217,  220,  223,  226,
    230,  233,  237,  240, 243, 247, 250, 253, 257, 261, 265, 269, 272, 276, 280,  284,  288,  292,
    296,  300,  304,  309, 313, 317, 322, 326, 330, 335, 340, 344, 349, 354, 359,  364,  369,  374,
    379,  384,  389,  395, 400, 406, 411, 417, 423, 429, 435, 441, 447, 454, 461,  467,  475,  482,
    489,  497,  505,  513, 522, 530, 539, 549, 559, 569, 579, 590, 602, 614, 626,  640,  654,  668,
    684,  700,  717,  736, 755, 775, 796, 819, 843, 869, 896, 925, 955, 988, 1022, 1058, 1098, 1139,
    1184, 1232, 1282, 1336};
static const i16 ac_q[256] = {
    4,    8,    9,    10,   11,   12,   13,   14,   15,   16,   17,   18,   19,   20,   21,   22,
    23,   24,   25,   26,   27,   28,   29,   30,   31,   32,   33,   34,   35,   36,   37,   38,
    39,   40,   41,   42,   43,   44,   45,   46,   47,   48,   49,   50,   51,   52,   53,   54,
    55,   56,   57,   58,   59,   60,   61,   62,   63,   64,   65,   66,   67,   68,   69,   70,
    71,   72,   73,   74,   75,   76,   77,   78,   79,   80,   81,   82,   83,   84,   85,   86,
    87,   88,   89,   90,   91,   92,   93,   94,   95,   96,   97,   98,   99,   100,  101,  102,
    104,  106,  108,  110,  112,  114,  116,  118,  120,  122,  124,  126,  128,  130,  132,  134,
    136,  138,  140,  142,  144,  146,  148,  150,  152,  155,  158,  161,  164,  167,  170,  173,
    176,  179,  182,  185,  188,  191,  194,  197,  200,  203,  207,  211,  215,  219,  223,  227,
    231,  235,  239,  243,  247,  251,  255,  260,  265,  270,  275,  280,  285,  290,  295,  300,
    305,  311,  317,  323,  329,  335,  341,  347,  353,  359,  366,  373,  380,  387,  394,  401,
    408,  416,  424,  432,  440,  448,  456,  465,  474,  483,  492,  501,  510,  520,  530,  540,
    550,  560,  571,  582,  593,  604,  615,  627,  639,  651,  663,  676,  689,  702,  715,  729,
    743,  757,  771,  786,  801,  816,  832,  848,  864,  881,  898,  915,  933,  951,  969,  988,
    1007, 1026, 1046, 1066, 1087, 1108, 1129, 1151, 1173, 1196, 1219, 1243, 1267, 1292, 1317, 1343,
    1369, 1396, 1423, 1451, 1479, 1508, 1537, 1567, 1597, 1628, 1660, 1692, 1725, 1759, 1793, 1828};

/**
 * Split a packet into its frames, which a superframe lists at its end.
 * @param packet (Str)
 * @param out (Str[VP9_FRAMES])
 * @return (int) the number of frames, or 0 when the list is damaged
 */
int vp9_split(Str packet, Str out[VP9_FRAMES]) {
    if (!packet.n)
        return 0;
    const u8* b     = (const u8*)packet.p;
    const u8 mark   = b[packet.n - 1];
    const u32 bytes = (mark >> 3 & 3) + 1, frames = (mark & 7) + 1;
    const size_t index = 2 + (size_t)bytes * frames;
    if (mark >> 5 != 6 || packet.n < index || b[packet.n - index] != mark) {
        out[0] = packet;
        return 1;
    }
    const size_t room = packet.n - index;
    size_t off        = 0;
    for (u32 i = 0; i < frames; i++) {
        u32 size = 0;
        for (u32 k = 0; k < bytes; k++)
            size |= (u32)b[room + 1 + i * bytes + k] << (8 * k);
        if (!size || size > room - off)
            return 0;
        out[i] = str_n(packet.p + off, size);
        off += size;
    }
    return (int)frames;
}

/**
 * Read the colour config of a key or intra frame.
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (void)
 */
static void colour(Bits* b, Vp9Frame* f) {
    const bool odd = f->profile & 1;
    if (f->profile >= 2)
        f->depth = bits_get(b, 1) ? 12 : 10;
    if (bits_get(b, 3) != 7) {
        bits_get(b, 1);
        if (odd) {
            f->sub_x = (u8)bits_get(b, 1);
            f->sub_y = (u8)bits_get(b, 1);
            bits_get(b, 1);
        }
    } else {
        f->sub_x = f->sub_y = 0;
        if (odd)
            bits_get(b, 1);
    }
}

/**
 * Read the size of a frame.
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (void)
 */
static void size(Bits* b, Vp9Frame* f) {
    f->w = (u16)(bits_get(b, 16) + 1);
    f->h = (u16)(bits_get(b, 16) + 1);
}

/**
 * Skip the size a frame is to be shown at.
 * @param b (Bits*)
 * @return (void)
 */
static void render_size(Bits* b) {
    if (bits_get(b, 1))
        bits_get(b, 32);
}

/**
 * Read what an inter frame says of its references; each has to be there and of a usable size.
 * @param s (const Vp9*)
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (bool)
 */
static bool inter(const Vp9* s, Bits* b, Vp9Frame* f) {
    for (int i = 0; i < 3; i++) {
        f->ref[i]  = (u8)bits_get(b, 3);
        f->bias[i] = (u8)bits_get(b, 1);
    }
    int from = -1;
    for (int i = 0; i < 3 && from < 0; i++)
        if (bits_get(b, 1))
            from = f->ref[i];
    if (from < 0)
        size(b, f);
    else {
        f->w = s->w[from];
        f->h = s->h[from];
    }
    render_size(b);
    f->precise                 = bits_get(b, 1);
    static const u8 filters[4] = {VP9_SMOOTH, VP9_REGULAR, VP9_SHARP, VP9_BILINEAR};
    f->filter                  = bits_get(b, 1) ? VP9_SWITCHABLE : filters[bits_get(b, 2)];
    for (int i = 0; i < 3; i++) {
        const u32 w = s->w[f->ref[i]], h = s->h[f->ref[i]];
        if (!w || 2u * f->w < w || 2u * f->h < h || f->w > 16 * w || f->h > 16 * h)
            return false;
    }
    return true;
}

/**
 * Read the header of a frame up to its references and size.
 * @param s (const Vp9*)
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (bool)
 */
static bool start(const Vp9* s, Bits* b, Vp9Frame* f) {
    if (bits_get(b, 2) != 2)
        return false;
    const u32 low = bits_get(b, 1), high = bits_get(b, 1);
    f->profile = (u8)(high << 1 | low);
    if (f->profile == 3)
        bits_get(b, 1);
    if (bits_get(b, 1)) {
        f->existing = (int)bits_get(b, 3);
        return true;
    }
    f->key       = !bits_get(b, 1);
    f->show      = bits_get(b, 1);
    f->resilient = bits_get(b, 1);
    if (f->key) {
        if (bits_get(b, 24) != SYNC)
            return false;
        colour(b, f);
        size(b, f);
        render_size(b);
        f->refresh = 0xff;
        return true;
    }
    f->intra         = f->show ? 0 : bits_get(b, 1);
    f->reset_context = f->resilient ? 0 : (u8)bits_get(b, 2);
    if (!f->intra) {
        f->refresh = (u8)bits_get(b, 8);
        return inter(s, b, f);
    }
    if (bits_get(b, 24) != SYNC)
        return false;
    if (f->profile)
        colour(b, f);
    f->refresh = (u8)bits_get(b, 8);
    size(b, f);
    render_size(b);
    return true;
}

/**
 * Read a signed value of n bits, or 0 when it is absent.
 * @param b (Bits*)
 * @param n (int)
 * @return (i32)
 */
static i32 delta(Bits* b, int n) {
    if (!bits_get(b, 1))
        return 0;
    const i32 v = (i32)bits_get(b, n);
    return bits_get(b, 1) ? -v : v;
}

/**
 * Read the loop filter, whose deltas last from frame to frame.
 * @param s (Vp9*)
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (bool) whether the deltas are used
 */
static bool loop_filter(Vp9* s, Bits* b, Vp9Frame* f) {
    f->level          = (u8)bits_get(b, 6);
    f->sharpness      = (u8)bits_get(b, 3);
    const bool deltas = bits_get(b, 1);
    if (!deltas || !bits_get(b, 1))
        return deltas;
    for (int i = 0; i < 4; i++)
        if (bits_get(b, 1)) {
            const i32 v     = (i32)bits_get(b, 6);
            s->ref_delta[i] = (i8)(bits_get(b, 1) ? -v : v);
        }
    for (int i = 0; i < 2; i++)
        if (bits_get(b, 1)) {
            const i32 v      = (i32)bits_get(b, 6);
            s->mode_delta[i] = (i8)(bits_get(b, 1) ? -v : v);
        }
    return true;
}

/**
 * Read the segmentation map's coding and, when they change, the features of the segments.
 * @param s (Vp9*)
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (void)
 */
static void segmentation(Vp9* s, Bits* b, Vp9Frame* f) {
    f->map_update = bits_get(b, 1);
    if (f->map_update) {
        for (int i = 0; i < 7; i++)
            f->tree_probs[i] = bits_get(b, 1) ? (u8)bits_get(b, 8) : 255;
        f->map_temporal = bits_get(b, 1);
        for (int i = 0; i < 3; i++)
            f->pred_probs[i] = f->map_temporal && bits_get(b, 1) ? (u8)bits_get(b, 8) : 255;
    }
    if (!bits_get(b, 1))
        return;
    s->seg_abs                = bits_get(b, 1);
    static const u8 width[4]  = {8, 6, 2, 0};
    static const bool sign[4] = {true, true, false, false};
    for (int i = 0; i < VP9_SEGMENTS; i++) {
        s->seg_on[i] = 0;
        for (int j = 0; j < 4; j++) {
            const bool on = bits_get(b, 1);
            i32 v         = on ? (i32)bits_get(b, width[j]) : 0;
            if (on && sign[j] && bits_get(b, 1))
                v = -v;
            s->seg_on[i] |= (u8)(on << j);
            s->seg_data[i][j] = (i16)v;
        }
    }
}

/**
 * Take the base value or what a segment makes of it.
 * @param s (const Vp9*)
 * @param f (const Vp9Frame*)
 * @param i (int) segment
 * @param feature (int)
 * @param base (i32)
 * @param max (i32)
 * @return (i32)
 */
static i32 feature_value(const Vp9* s, const Vp9Frame* f, int i, int feature, i32 base, i32 max) {
    if (!f->segmented || !(s->seg_on[i] >> feature & 1))
        return base;
    const i32 v = s->seg_data[i][feature] + (s->seg_abs ? 0 : base);
    return CLAMP(v, 0, max);
}

/**
 * Work out the levels of one segment; deltas double from frame level 32 on, as in libvpx.
 * @param s (const Vp9*)
 * @param f (const Vp9Frame*)
 * @param i (int) segment
 * @param deltas (bool)
 * @param out (u8[4][2]) by reference frame, and whether the motion is zero (0) or not (1)
 * @return (void)
 */
static void levels(const Vp9* s, const Vp9Frame* f, int i, bool deltas, u8 out[4][2]) {
    const i32 base  = feature_value(s, f, i, SEG_LEVEL, f->level, 63);
    const i32 scale = 1 << (f->level >> 5);
    for (int ref = 0; ref < 4; ref++)
        for (int mode = 0; mode < 2; mode++) {
            const i32 d    = !deltas ? 0 : s->ref_delta[ref] + (ref ? s->mode_delta[mode] : 0);
            const i32 v    = base + d * scale;
            out[ref][mode] = (u8)CLAMP(v, 0, 63);
        }
}

/**
 * Fill quantizers, levels and other features of every segment.
 * @param s (const Vp9*)
 * @param f (Vp9Frame*)
 * @param q (i32) base index
 * @param d (const i32*) changes for luma DC, chroma DC and chroma AC
 * @param deltas (bool)
 * @return (void)
 */
static void segments(const Vp9* s, Vp9Frame* f, i32 q, const i32* d, bool deltas) {
    for (int i = 0; i < VP9_SEGMENTS; i++) {
        Vp9Segment* g = &f->seg[i];
        const i32 qi  = feature_value(s, f, i, SEG_Q, q, 255);
        g->y_ac       = ac_q[qi];
        g->y_dc       = dc_q[CLAMP(qi + d[0], 0, 255)];
        g->uv_dc      = dc_q[CLAMP(qi + d[1], 0, 255)];
        g->uv_ac      = ac_q[CLAMP(qi + d[2], 0, 255)];
        g->ref_on     = f->segmented && s->seg_on[i] >> SEG_REF & 1;
        g->ref        = g->ref_on ? (u8)s->seg_data[i][SEG_REF] : 0;
        g->skip       = f->segmented && s->seg_on[i] >> SEG_SKIP & 1;
        levels(s, f, i, deltas, g->level);
    }
}

/**
 * Read how the frame is cut into tiles.
 * @param b (Bits*)
 * @param f (Vp9Frame*)
 * @return (void)
 */
static void tiles(Bits* b, Vp9Frame* f) {
    const u32 wide = (f->w + 63u) / 64;
    u32 cols = 0, most = 1;
    while ((64u << cols) < wide)
        cols++;
    while ((wide >> most) >= 4)
        most++;
    while (cols < most - 1 && bits_get(b, 1))
        cols++;
    f->tile_cols = (u8)cols;
    if (bits_get(b, 1))
        f->tile_rows = (u8)(1 + bits_get(b, 1));
}

/**
 * Forget what lasts from frame to frame, as intra and error resilient frames do.
 * @param s (Vp9*)
 * @return (void)
 */
static void forget(Vp9* s) {
    static const i8 refs[4] = {1, 0, -1, -1};
    memcpy(s->ref_delta, refs, sizeof refs);
    memset(s->mode_delta, 0, sizeof s->mode_delta);
    s->seg_abs = false;
    memset(s->seg_on, 0, sizeof s->seg_on);
}

/**
 * Read the uncompressed header of one frame; what lasts from frame to frame is kept in s.
 * @param s (Vp9*)
 * @param data (Str)
 * @param f (Vp9Frame*)
 * @return (bool) false: damaged, or it builds on a reference that cannot be used
 */
bool vp9_parse(Vp9* s, Str data, Vp9Frame* f) {
    Bits b = {(const u8*)data.p, data.n, 0};
    *f     = (Vp9Frame){.existing = -1, .depth = 8, .sub_x = 1, .sub_y = 1};
    if (!data.n || !start(s, &b, f))
        return false;
    if (f->existing >= 0)
        return s->w[f->existing] != 0;
    if (f->w > VP9_MAX_SIDE || f->h > VP9_MAX_SIDE || !f->w || !f->h)
        return false;
    f->parallel = true;
    if (!f->resilient) {
        f->refresh_context = bits_get(&b, 1);
        f->parallel        = bits_get(&b, 1);
    }
    f->context = (u8)bits_get(&b, 2);
    if (f->key || f->intra || f->resilient)
        forget(s);
    if (f->key || f->intra)
        f->context = 0;
    const bool deltas = loop_filter(s, &b, f);
    const i32 q       = (i32)bits_get(&b, 8);
    i32 d[3];
    for (int i = 0; i < 3; i++)
        d[i] = delta(&b, 4);
    f->lossless  = !q && !d[0] && !d[1] && !d[2];
    f->segmented = bits_get(&b, 1);
    if (f->segmented)
        segmentation(s, &b, f);
    segments(s, f, q, d, deltas);
    tiles(&b, f);
    f->first_partition = (u16)bits_get(&b, 16);
    const size_t head  = (b.at + 7) / 8;
    f->header_bytes    = (u8)head;
    return f->first_partition && head < 256 && head + f->first_partition <= data.n;
}

/**
 * Note the sizes of the references a decoded frame has replaced.
 * @param s (Vp9*)
 * @param f (const Vp9Frame*)
 * @return (void)
 */
void vp9_keep(Vp9* s, const Vp9Frame* f) {
    for (int i = 0; i < VP9_SLOTS; i++)
        if (f->refresh >> i & 1) {
            s->w[i] = f->w;
            s->h[i] = f->h;
        }
}
