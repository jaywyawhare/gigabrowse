#include "children.h"
#include "image.h"
#include "../test.h"
#include "../image/vp8_samples.h"
#include <pthread.h>

/**
 * Make a file with a picture of noise and gradients.
 * @param w (int)
 * @param h (int)
 * @param jpeg (bool)
 * @return (Buf)
 */
static Buf picture(int w, int h, bool jpeg) {
    Surface* s = surface_new(w, h);
    Buf b      = {0};
    u32 noise  = 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            noise = noise * 1664525 + 1013904223;
            s->px[(size_t)y * (size_t)s->stride + (size_t)x] =
                0xFF000000u | (u32)(x * 255 / w) << 16 | (u32)(y * 255 / h) << 8 | noise >> 27;
        }
    CHECK(jpeg ? jpeg_encode(s, 85, &b) : png_encode(s, &b));
    surface_free(s);
    return b;
}

/**
 * Tell whether two images are the same in every number and pixel.
 * @param a (const Image*)
 * @param b (const Image*)
 * @return (bool)
 */
static bool same(const Image* a, const Image* b) {
    if (!a || !b)
        return a == b;
    if (a->w != b->w || a->h != b->h || a->nframes != b->nframes || a->loops != b->loops ||
        a->density != b->density || a->orientation != b->orientation || a->lossy != b->lossy)
        return false;
    for (int i = 0; i < a->nframes; i++) {
        const Surface *p = a->frames[i].s, *q = b->frames[i].s;
        if (a->frames[i].delay_ms != b->frames[i].delay_ms)
            return false;
        for (int y = 0; y < a->h; y++)
            if (memcmp(p->px + (size_t)y * (size_t)p->stride, q->px + (size_t)y * (size_t)q->stride,
                       (size_t)a->w * 4))
                return false;
    }
    return true;
}

/**
 * Decode a file in both ways and compare.
 * @param file (Str)
 * @param owner (u64)
 * @return (bool)
 */
static bool agrees(Str file, u64 owner) {
    Image *here = image_decode(file), *there = decoder_decode(file, owner, false);
    const bool ok = same(here, there);
    if (here)
        image_free(here);
    if (there)
        image_free(there);
    return ok;
}

/**
 * Compare pictures of all paths: beside the message, in shared memory, larger than what is kept.
 * @return (void)
 */
static void test_same(void) {
    static const int sizes[][2] = {{1, 1},     {16, 16},     {300, 200},
                                   {32767, 1}, {1500, 1000}, {3000, 2000}};
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++)
        for (int jpeg = 0; jpeg < 2; jpeg++) {
            Buf b = picture(sizes[i][0], sizes[i][1], jpeg);
            CHECK(agrees(buf_str(&b), 7));
            CHECK(agrees(buf_str(&b), 0));
            buf_free(&b);
        }
    static const u8 gif[] = "GIF89a\2\0\2\0\200\0\0\377\0\0\0\0\377!\377\13NETSCAPE2.0\3\1\5\0\0"
                            "!\371\4\0\12\0\0\0,\0\0\0\0\2\0\2\0\0\2\2\204Q\0"
                            "!\371\4\0\24\0\0\0,\0\0\0\0\1\0\1\0\0\2\2D\1\0;";
    CHECK(agrees(str_n((const char*)gif, sizeof gif - 1), 7));
    static const char webp[] = "RIFF\042\000\000\000WEBPVP\070 "
                               "\026\000\000\000\060\001\000\235\001*\001\000\001\000\016\300\376%"
                               "\244\000\003p\000\000\000\000";
    Image* im                = decoder_decode(str_n(webp, sizeof webp - 1), 7, false);
    CHECK(im && im->lossy && agrees(str_n(webp, sizeof webp - 1), 7));
    if (im)
        image_free(im);
}

/**
 * Feed files that are none, or no longer.
 * @return (void)
 */
static void test_damaged(void) {
    CHECK(!decoder_decode(S(""), 3, false));
    CHECK(!decoder_decode(S("hello"), 3, false));
    CHECK(!image_decode_for(S("<svg xmlns='http://www.w3.org/2000/svg'/>"), 3, false));
    Buf b  = picture(200, 100, false);
    u32 at = 77;
    for (int i = 0; i < 300; i++) {
        at             = at * 1664525 + 1013904223;
        char* p        = &b.p[(at >> 8) % b.n];
        const char was = *p;
        *p             = (char)at;
        CHECK(agrees(str_n(b.p, i % 3 ? b.n : at % b.n), 3));
        *p = was;
    }
    CHECK(agrees(buf_str(&b), 3));
    buf_free(&b);
}

/**
 * Decode a picture many times.
 * @param arg (void*)
 * @return (void*)
 */
static void* many(void* arg) {
    const Buf* b  = arg;
    intptr_t good = 0;
    for (int i = 0; i < 50; i++)
        good += agrees(buf_str(b), (u64)i % 5 + 1);
    return (void*)good;
}

/**
 * Use the decoders from more threads than there are places for idle ones.
 * @return (void)
 */
static void test_threads(void) {
    Buf b = picture(120, 90, false);
    pthread_t threads[6];
    for (size_t i = 0; i < ARRAY_LEN(threads); i++)
        pthread_create(&threads[i], NULL, many, &b);
    for (size_t i = 0; i < ARRAY_LEN(threads); i++) {
        void* good = NULL;
        pthread_join(threads[i], &good);
        CHECK((intptr_t)good == 50);
    }
    buf_free(&b);
}

/**
 * Return the best time of a decoding function for a file, in milliseconds.
 * @param file (Str)
 * @param elsewhere (bool)
 * @return (f64)
 */
static f64 best_time(Str file, bool elsewhere) {
    f64 best = 1e9;
    for (int i = 0; i < 30; i++) {
        const f64 t = now_ms();
        Image* im   = elsewhere ? decoder_decode(file, 9, false) : image_decode(file);
        if (im)
            best = MIN(best, now_ms() - t);
        else
            printf("a picture did not come out\n");
        image_free(im);
    }
    return best;
}

/**
 * Return the next packet of an IVF file, empty at the end.
 * @param file (Str)
 * @param at (size_t*) 32 at the start
 * @return (Str)
 */
static Str packet(Str file, size_t* at) {
    u32 n;
    if (*at + 12 > file.n)
        return S("");
    memcpy(&n, file.p + *at, 4);
    *at += 12 + n;
    return *at > file.n ? S("") : str_n(file.p + *at - n, n);
}

/**
 * Decode videos in a child of their own: the same pictures as here, damage that ends neither the
 * video nor the browser, and a child that is killed while it plays.
 * @return (void)
 */
static void test_video(void) {
    for (size_t i = 0; i < ARRAY_LEN(vp8_samples); i++) {
        const Str file   = str_n((const char*)vp8_samples[i].data, vp8_samples[i].n);
        ImageVideo* here = image_video_new(IMAGE_VP8);
        SbVideo* there   = decoder_video_open(IMAGE_VP8);
        size_t at        = 32;
        int n            = 0;
        for (Str s; (s = packet(file, &at)).n; n++) {
            Image *a = NULL, *b = NULL;
            const bool show = n % 5 != 3;
            CHECK(image_video_next(here, s, &a) && decoder_video_next(there, s, show, &b));
            CHECK(show ? same(a, b) : !b);
            if (a)
                image_free(a);
            if (b)
                image_free(b);
        }
        Image* im;
        CHECK(n > 8 && !decoder_video_next(there, S("no video"), true, &im) && !im);
        at = 32;
        CHECK(decoder_video_next(there, packet(file, &at), true, &im) && im);
        if (im)
            image_free(im);
        image_video_free(here);
        decoder_video_close(there);
    }
    SbVideo* av1 = decoder_video_open(IMAGE_AV1);
    Image* im;
    CHECK(!decoder_video_next(av1, S("\12\3abc"), true, &im) && !im);
    decoder_video_close(av1);
    decoder_video_close(NULL);
}

/**
 * Videos beyond a number play without a picture, and get one when another has ended.
 * @return (void)
 */
static void test_many_videos(void) {
    enum { MANY = 66, MOST = 64 };

    const Str file = str_n((const char*)vp8_samples[0].data, vp8_samples[0].n);
    SbVideo* v[MANY];
    Image* im;
    size_t at     = 32;
    const Str key = packet(file, &at);
    int shown     = 0;
    for (int i = 0; i < MANY; i++) {
        v[i] = decoder_video_open(IMAGE_VP8);
        shown += decoder_video_next(v[i], key, true, &im);
        if (im)
            image_free(im);
    }
    CHECK(shown == MOST);
    decoder_video_close(v[0]);
    CHECK(decoder_video_next(v[MANY - 1], key, true, &im) && im);
    if (im)
        image_free(im);
    for (int i = 1; i < MANY; i++)
        decoder_video_close(v[i]);
}

/**
 * Print what confinement costs: starting a child, its memory, and decoding pictures there.
 * @return (int)
 */
static int measure(void) {
    static const int sizes[][2] = {{16, 16},   {64, 64},     {240, 240},
                                   {800, 600}, {1920, 1080}, {4000, 3000}};
    f64 best[2]                 = {1e9, 1e9};
    u64 memory                  = 0;
    for (int i = 0; i < 40; i++) {
        const f64 t   = now_ms();
        SbProcess* p  = sandbox_start(SB_DECODER, S(""));
        const f64 t1  = now_ms();
        const bool ok = p && sandbox_ready(p, SANDBOX_START_MS);
        const f64 t2  = now_ms();
        if (!ok)
            return 1;
        memory  = sandbox_footprint(p);
        best[0] = MIN(best[0], t1 - t);
        best[1] = MIN(best[1], t2 - t);
        sandbox_end(p);
    }
    printf("start: %.2f ms in the broker, ready after %.2f ms; %.2f MB of its own\n", best[0],
           best[1], (f64)memory / 1048576);
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++)
        for (int jpeg = 0; jpeg < 2; jpeg++) {
            Buf b = picture(sizes[i][0], sizes[i][1], jpeg);
            printf("%4d x %-4d %s %8zu bytes: %8.3f ms here, %8.3f ms in a child\n", sizes[i][0],
                   sizes[i][1], jpeg ? "jpeg" : "png ", b.n, best_time(buf_str(&b), false),
                   best_time(buf_str(&b), true));
            buf_free(&b);
        }
    decoder_uninstall();
    return 0;
}

/**
 * Run the tests, or measure.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    use_program(argv[0], "browser-child");
    if (argc > 1 && !strcmp(argv[1], "--measure"))
        return measure();
    CHECK(decoder_install());
    test_same();
    test_damaged();
    test_threads();
    test_video();
    test_many_videos();
    decoder_uninstall();
    TEST_DONE();
}
