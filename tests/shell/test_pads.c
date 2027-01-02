#include "../../src/shell/shell.h"
#include "../test.h"

/**
 * What a controller sends on Android lands in the standard layout.
 * @return (int)
 */
int main(void) {
    PadState s = {0};
    pad_android_key(&s, 96, true);
    pad_android_key(&s, 100, true);
    pad_android_key(&s, 110, true);
    CHECK(s.pressed == (1u | 1u << 3 | 1u << 16) && s.button[3] == 1);
    pad_android_key(&s, 96, false);
    CHECK(s.pressed == (1u << 3 | 1u << 16) && s.button[0] == 0);
    s = (PadState){0};
    pad_android_axis(&s, 0, -2);
    pad_android_axis(&s, 14, .5f);
    CHECK(s.axis[0] == -1 && s.axis[3] == .5f);
    pad_android_axis(&s, 15, -1);
    pad_android_axis(&s, 16, 1);
    CHECK(s.pressed == (1u << 14 | 1u << 13));
    pad_android_axis(&s, 15, 0);
    pad_android_axis(&s, 16, 0);
    pad_android_axis(&s, 17, .4f);
    pad_android_axis(&s, 22, .9f);
    CHECK(s.pressed == 1u << 7 && s.button[6] == .4f && s.button[7] == .9f);
    TEST_DONE();
}
