#include "../../src/media/vp9.h"
#include "../test.h"
#include "golomb.h"

typedef struct Head {
    u32 w, h, filter, level, q, refs;
    i32 y_dc;
    bool key, intra, hidden, deltas, features, deep, sized;
} Head;

/**
 * Append the loop filter, quantizers and segmentation of a header.
 * @param o (Out*)
 * @param t (const Head*)
 * @return (void)
 */
static void tail(Out* o, const Head* t) {
    put(o, t->level, 6);
    put(o, 0, 3);
    put(o, 1, 1);
    put(o, t->deltas, 1);
    if (t->deltas) {
        put(o, 0, 4);
        put(o, 1, 1);
        put(o, 5, 6);
        put(o, 1, 1);
        put(o, 0, 1);
    }
    put(o, t->q, 8);
    put(o, t->y_dc != 0, 1);
    if (t->y_dc) {
        put(o, (u32)abs(t->y_dc), 4);
        put(o, t->y_dc < 0, 1);
    }
    put(o, 0, 2);
    put(o, t->features, 1);
    if (!t->features)
        return;
    put(o, 0, 1);
    put(o, 1, 1);
    put(o, 0, 1);
    put(o, 1, 1);
    put(o, 100, 8);
    put(o, 0, 2);
    put(o, 1, 1);
    put(o, 2, 2);
    put(o, 1, 1);
    put(o, 0, 28);
}

/**
 * Write the uncompressed header of a frame of profile 0, or 2 at 10 bits, with a byte of data after
 * it.
 * @param o (Out*) empty
 * @param t (const Head*)
 * @return (Str)
 */
static Str frame(Out* o, const Head* t) {
    put(o, 2, 2);
    put(o, t->deep ? 2 : 0, 3);
    put(o, !t->key, 1);
    put(o, !t->hidden, 1);
    put(o, 0, 1);
    if (t->key) {
        put(o, 0x498342, 24);
        if (t->deep)
            put(o, 0, 1);
        put(o, 2, 3);
        put(o, 0, 1);
    } else {
        if (t->hidden)
            put(o, t->intra, 1);
        put(o, 0, 2);
        if (t->intra)
            put(o, 0x498342, 24);
        put(o, 2, 8);
    }
    if (t->key || t->intra) {
        put(o, t->w - 1, 16);
        put(o, t->h - 1, 16);
        put(o, 0, 1);
    } else {
        put(o, t->refs, 12);
        if (t->sized) {
            put(o, 0, 3);
            put(o, t->w - 1, 16);
            put(o, t->h - 1, 16);
        } else
            put(o, 1, 1);
        put(o, 0, 2);
        put(o, t->filter > 3, 1);
        if (t->filter <= 3)
            put(o, t->filter, 2);
    }
    put(o, 1, 2);
    put(o, 1, 2);
    tail(o, t);
    const u32 sb = (t->w + 63) / 64;
    if (sb >= 8)
        put(o, 0, 1);
    put(o, 0, 1);
    put(o, 1, 16);
    while (o->n % 8)
        put(o, 0, 1);
    buf_putc(&o->b, 0);
    return buf_str(&o->b);
}

/**
 * Parse one frame and keep its size as a decoder would.
 * @param s (Vp9*)
 * @param t (Head)
 * @param f (Vp9Frame*)
 * @return (bool)
 */
static bool take(Vp9* s, Head t, Vp9Frame* f) {
    Out o         = {0};
    const bool ok = vp9_parse(s, frame(&o, &t), f);
    if (ok)
        vp9_keep(s, f);
    buf_free(&o.b);
    return ok;
}

/**
 * Loop filter deltas last between frames and double by the level of the frame, not the segment.
 * @return (void)
 */
static void test_levels(void) {
    Vp9 s = {0};
    Vp9Frame f;
    Head t = {.w = 64, .h = 64, .level = 10, .q = 50, .key = true, .deltas = true};
    CHECK(take(&s, t, &f) && f.key && f.level == 10 && f.context == 0);
    CHECK(f.seg[0].level[0][0] == 11 && f.seg[0].level[1][0] == 5 && f.seg[7].level[3][1] == 9);
    t.key = t.deltas = false;
    t.level          = 40;
    CHECK(take(&s, t, &f) && !f.key && !f.intra && f.context == 1);
    CHECK(f.seg[0].level[0][0] == 42 && f.seg[0].level[1][0] == 30 && f.seg[0].level[2][1] == 38);
    t.level    = 10;
    t.features = true;
    CHECK(take(&s, t, &f) && f.segmented && !f.map_update);
    CHECK(f.seg[0].level[0][0] == 11 && f.seg[0].ref_on && f.seg[0].ref == 2 && f.seg[0].skip);
    CHECK(!f.seg[1].ref_on && !f.seg[1].skip);
}

/**
 * Quantizer changes apply to each segment's own index, also where the frame's was clamped.
 * @return (void)
 */
static void test_quantizers(void) {
    Vp9 s = {0};
    Vp9Frame f;
    const Head t = {.w = 64, .h = 64, .q = 2, .y_dc = -5, .key = true, .features = true};
    CHECK(take(&s, t, &f));
    CHECK(f.seg[0].y_ac == 116 && f.seg[0].y_dc == 88 && f.seg[1].y_ac == 9 && f.seg[1].y_dc == 4);
}

/**
 * The interpolation filter is named as drivers number it, and an intra-only frame is no key frame.
 * @return (void)
 */
static void test_kinds(void) {
    Vp9 s = {0};
    Vp9Frame f;
    Head t = {.w = 640, .h = 64, .q = 50, .key = true};
    CHECK(take(&s, t, &f) && f.filter == VP9_REGULAR && f.tile_cols == 0);
    t.key                  = false;
    static const u8 want[] = {VP9_SMOOTH, VP9_REGULAR, VP9_SHARP, VP9_BILINEAR, VP9_SWITCHABLE};
    for (t.filter = 0; t.filter < ARRAY_LEN(want); t.filter++)
        CHECK(take(&s, t, &f) && f.filter == want[t.filter] && f.w == 640 && f.h == 64);
    t.intra = t.hidden = true;
    CHECK(take(&s, t, &f) && f.intra && !f.key && !f.show && f.refresh == 2);
}

/**
 * An inter frame needs references that are there and of a usable size; one may be shown again.
 * @return (void)
 */
static void test_references(void) {
    Vp9 s = {0};
    Vp9Frame f;
    const Head inter = {.w = 64, .h = 64, .q = 50};
    CHECK(!take(&s, inter, &f) && !vp9_parse(&s, S("\x88"), &f));
    Head key = inter;
    key.key  = true;
    CHECK(take(&s, key, &f) && take(&s, inter, &f) && f.w == 64);
    CHECK(vp9_parse(&s, S("\x88"), &f) && f.existing == 0);
    CHECK(!vp9_parse(&s, S(""), &f) && !vp9_parse(&s, S("\x82\x49\x83\x42"), &f));
}

/**
 * A reference of an unusable size may stay in a slot, as long as one of the three can be used.
 * @return (void)
 */
static void test_scaled(void) {
    Vp9 s = {0};
    Vp9Frame f;
    Head t = {.w = 64, .h = 64, .q = 50, .key = true};
    CHECK(take(&s, t, &f));
    t.key   = false;
    t.intra = t.hidden = true;
    t.w = t.h = 16;
    CHECK(take(&s, t, &f) && f.refresh == 2);
    t.intra = t.hidden = false;
    t.refs             = 0x200;
    CHECK(take(&s, t, &f) && f.w == 16 && f.h == 16);
    t.sized = true;
    t.refs  = 0;
    t.w = t.h = 16;
    CHECK(!take(&s, t, &f));
}

/**
 * A stream of 10 bits keeps its depth between key frames and has quantizers of its own.
 * @return (void)
 */
static void test_deep(void) {
    Vp9 s = {0};
    Vp9Frame f;
    Head t = {.w = 64, .h = 64, .q = 50, .key = true, .deep = true};
    CHECK(take(&s, t, &f) && f.profile == 2 && f.depth == 10);
    CHECK(f.seg[0].y_ac == 204 && f.seg[0].y_dc == 178);
    t.key = false;
    CHECK(take(&s, t, &f) && f.depth == 10 && f.seg[0].y_ac == 204 && f.seg[0].uv_dc == 178);
}

/**
 * A superframe is split where its index says; an index that does not fit is refused.
 * @return (void)
 */
static void test_split(void) {
    Str out[VP9_FRAMES];
    CHECK(vp9_split(S("abc"), out) == 1 && out[0].n == 3 && !vp9_split(S(""), out));
    CHECK(vp9_split(S("aab\xc1\x02\x01\xc1"), out) == 2 && out[0].n == 2 && out[1].n == 1);
    CHECK(!vp9_split(S("aab\xc1\x02\x02\xc1"), out));
    CHECK(!vp9_split(S("ab\xd9\xff\xff\xff\xff\x03\0\0\0\xd9"), out));
}

/**
 * Run the tests of the VP9 headers.
 * @return (int)
 */
int main(void) {
    test_levels();
    test_quantizers();
    test_kinds();
    test_references();
    test_scaled();
    test_deep();
    test_split();
    TEST_DONE();
}
