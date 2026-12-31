#include "../../src/shell/linux_app.h"
#include "../../src/shell/linux_wayland.h"
#include "../../src/shell/linux_xlib.h"
#include "../test.h"
#include "media.h"
#include "web.h"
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
    CHECK(!pip_x11_ours(1));
    CHECK(!pip_x11_event(&(XEvent){.any = {.window = 1}}));
    pip_x11_xi(1, XI_TouchBegin, 4, 5, 0);
    CHECK(!pip_wl_owns(1));
    CHECK(!pip_wl_over(1));
    pip_wl_pointer(PIP_DOWN, 4, 5, true);
    pip_wl_touch(TOUCH_START, 4, 5);
    CHECK(!g_screen);
}

/**
 * Find the X11 small window under w and return its place on the screen.
 * @param w (Window)
 * @param out (Rect*)
 * @return (Window) 0 when there is none
 */
static Window x_find(Window w, Rect* out) {
    Window root, parent, *kids = NULL, found = 0;
    unsigned n = 0;
    int x = 0, y = 0;
    Window child;
    if (pip_x11_ours(w)) {
        g_x.XTranslateCoordinates(g_x.d, w, g_x.root, 0, 0, &x, &y, &child);
        *out = (Rect){(f32)x, (f32)y, 0, 0};
        return w;
    }
    if (!g_x.XQueryTree(g_x.d, w, &root, &parent, &kids, &n))
        return 0;
    for (unsigned i = 0; i < n && !found; i++)
        found = x_find(kids[i], out);
    if (kids)
        g_x.XFree(kids);
    return found;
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
 * Open the small window at a given place, take a finger, and check the X11 place.
 * @return (void)
 */
static void place_x11(void) {
    Surface* pic;
    MediaFrame f;
    Rect at = {0};
    Window id;
    if (!screen_x11.start())
        return;
    g_screen = &screen_x11;
    pic      = surface_new(32, 18);
    CHECK(pic);
    f = (MediaFrame){.s = pic, .w = 32, .h = 18};
    plat_pip_open((Rect){48, 64, 320, 180}, true);
    plat_pip_frame(&f);
    for (int i = 0; i < 20; i++)
        screen_x11.pump();
    id = x_find(g_x.root, &at);
    CHECK(id);
    CHECK(fabsf(at.x - 48) < 48 && fabsf(at.y - 64) < 48);
    pip_x11_xi(id, XI_TouchBegin, 20, 20, 1);
    pip_x11_xi(id, XI_TouchUpdate, 28, 24, 1);
    pip_x11_xi(id, XI_TouchEnd, 28, 24, 1);
    plat_pip_close();
    CHECK(!pip_x11_ours(id));
    surface_free(pic);
    screen_x11.stop();
    g_screen = NULL;
}

/**
 * Open the small window at a given place on Wayland, take a finger, then close it.
 * @return (void)
 */
static void place_wayland(void) {
    Surface* pic;
    MediaFrame f;
    if (!screen_wayland.start())
        return;
    g_screen = &screen_wayland;
    pic      = surface_new(32, 18);
    CHECK(pic);
    f = (MediaFrame){.s = pic, .w = 32, .h = 18};
    plat_pip_open((Rect){48, 64, 320, 180}, true);
    plat_pip_frame(&f);
    for (int i = 0; i < 20; i++)
        screen_wayland.pump();
    pip_wl_touch(TOUCH_START, 20, 20);
    pip_wl_touch(TOUCH_MOVE, 28, 24);
    pip_wl_touch(TOUCH_END, 28, 24);
    CHECK(g_wl.layer_shell);
    plat_pip_close();
    surface_free(pic);
    screen_wayland.stop();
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
    place_wayland();
    place_x11();
    TEST_DONE();
}
