#include "../../src/shell/media_nal.h"
#include "../test.h"

/**
 * A planar and a semi-planar picture come out the same when each is read by its own description,
 * and a description that points past the buffer is not followed.
 * @return (int)
 */
int main(void) {
    const u8 planar[] = {81, 81, 81, 81, 90, 240}, woven[] = {81, 81, 81, 81, 90, 240};
    const u8 apart[] = {81, 81, 81, 81, 90, 0, 240, 0};
    u32 layout[26]   = {1, 3, 2, 2, 8, 8, 0, 1, 2, 1, 1, 4, 1, 1, 2, 2, 5, 1, 1, 2, 2};
    const Str said   = str_n((const char*)layout, sizeof layout);
    Surface* a       = media_laid_surface(planar, sizeof planar, said, 2, 2);
    CHECK(a && (a->px[0] & 0xf0f0f0) == 0xf00000);
    layout[12] = layout[17] = 2;
    layout[16]              = 5;
    Surface* b              = media_laid_surface(woven, sizeof woven, said, 2, 2);
    CHECK(b && a && b->px[0] == a->px[0]);
    layout[16] = 6;
    Surface* c = media_laid_surface(apart, sizeof apart, said, 2, 2);
    CHECK(c && a && c->px[0] == a->px[0]);
    CHECK(!media_laid_surface(planar, sizeof planar, said, 2, 2));
    CHECK(!media_laid_surface(planar, sizeof planar, str_n(said.p, 40), 2, 2));
    surface_free(a);
    surface_free(b);
    surface_free(c);
    TEST_DONE();
}
