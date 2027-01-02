#include "../test.h"
#include <string.h>
#if defined(__linux__) || defined(__APPLE__)
#ifdef __APPLE__
#include "../../src/gpu/metal.h"
#else
#include "../../src/gpu/gl.h"
#endif

/**
 * A number that no page reaches takes no table, and freeing an unused one takes none either.
 * @return (void)
 */
static void test_numbers(void) {
    static Chip c;
    CHECK(!chip_new_thing(&c, 1 << 23, THING_BUFFER));
    CHECK(!chip_new_thing(&c, 1 << 20, THING_BUFFER));
    CHECK(!chip_new_thing(&c, 5000, THING_NONE));
    CHECK(c.things.n == 0);
}

#ifdef __linux__
/**
 * What a driver does not list is not offered; a name that only begins like another is not it.
 * @return (void)
 */
static void test_lacks(void) {
    CHECK(gl_lacks("") == GPU_NO_ALL);
    CHECK(gl_lacks("GL_EXT_color_buffer_float") ==
          (GPU_NO_ALL & ~(GPU_NO_FLOAT_TARGETS | GPU_NO_HALF_TARGETS)));
    CHECK(gl_lacks("GL_A GL_EXT_texture_compression_s3tc_srgb") ==
          (GPU_NO_ALL & ~GPU_NO_S3TC_SRGB));
    CHECK(gl_lacks("GL_EXT_texture_compression_s3tc GL_B") == (GPU_NO_ALL & ~GPU_NO_S3TC));
}

static u32 g_masks[GPU_TARGETS];

/**
 * Make a mark that the chip never reaches.
 * @param what (GlEnum)
 * @param flags (GlBit)
 * @return (void*)
 */
static void* never_mark(GlEnum what, GlBit flags) { return &g_masks; }

/**
 * Say that the chip is still at work.
 * @param mark (void*)
 * @param flags (GlBit)
 * @param ns (u64)
 * @return (GlEnum)
 */
static GlEnum never_there(void* mark, GlBit flags, u64 ns) { return GL_TIMEOUT_EXPIRED_; }

/**
 * Give no work.
 * @return (void)
 */
static void no_flush(void) {}

/**
 * Let a mark go.
 * @param mark (void*)
 * @return (void)
 */
static void no_delete(void* mark) {}

/**
 * A chip that does not end its work in time ends the context.
 * @return (void)
 */
static void test_time_limit(void) {
    gl = (Gl){.fence_sync       = never_mark,
              .client_wait_sync = never_there,
              .flush            = no_flush,
              .delete_sync      = no_delete};
    static Chip c;
    c.most_ms        = 5;
    c.told           = 1e300;
    const GpuClear g = {.h = {.op = GPU_CLEAR, .bytes = sizeof g, .fixed = sizeof g}};
    for (int i = 0; i < 64 && !c.lost; i++)
        chip_perform(&c, &g.h, NULL, NULL, NULL);
    CHECK(c.lost && c.slow);
}
#endif

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    test_numbers();
#ifdef __linux__
    test_lacks();
    test_time_limit();
#endif
    TEST_DONE();
}
#else
/**
 * There is no chip of this kind on this system.
 * @return (int)
 */
int main(void) { TEST_DONE(); }
#endif
