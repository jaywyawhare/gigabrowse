#include "../../src/shell/linux_app.h"
#include "../test.h"
#include "media.h"
#include <math.h>

/**
 * Without a desktop window the small window stays shut and the calls do nothing.
 * @return (void)
 */
static void refuse(void) {
    MediaFrame f = {.w = 32, .h = 18};
    CHECK(!g_screen);
    plat_pip_open((Rect){10, 20, 400, 225}, true);
    plat_pip_shape(16.f / 9);
    plat_pip_frame(&f);
    plat_pip_dirty();
    CHECK(pip_due() == INFINITY);
    pip_tick();
    plat_pip_close();
    CHECK(!g_screen);
}

/**
 * Open the small window on a screen that starts, show a frame, then close it.
 * @param s (const Screen*)
 * @return (void)
 */
static void open_on(const Screen* s) {
    Surface* pic;
    MediaFrame f;
    if (!s->start())
        return;
    g_screen = s;
    pic      = surface_new(32, 18);
    CHECK(pic);
    f = (MediaFrame){.s = pic, .w = 32, .h = 18};
    plat_pip_open((Rect){0, 0, 320, 180}, false);
    plat_pip_shape(32.f / 18);
    plat_pip_frame(&f);
    plat_pip_dirty();
    for (int i = 0; i < 20; i++)
        s->pump();
    pip_tick();
    plat_pip_close();
    surface_free(pic);
    s->stop();
    g_screen = NULL;
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    refuse();
    open_on(&screen_wayland);
    open_on(&screen_x11);
    TEST_DONE();
}
