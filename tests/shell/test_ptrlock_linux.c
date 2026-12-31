#include "../../src/shell/linux_app.h"
#include "../../src/shell/linux_wayland.h"
#include "../test.h"

/**
 * Give a window a picture so the display will map it.
 * @param s (const Screen*)
 * @param p (PWin*)
 * @return (void)
 */
static void map_window(const Screen* s, PWin* p) {
    for (int i = 0; i < 40; i++) {
        s->pump();
        os_sleep(10);
    }
    int w, h;
    pwin_size(p, &w, &h);
    Frame* f = s->frame(p, w, h);
    if (!f)
        return;
    for (int i = 0; i < w * h; i++)
        f->s.px[i] = 0xff303038;
    s->show(p, f, (Rect){0, 0, (f32)w, (f32)h});
    for (int i = 0; i < 20; i++) {
        s->pump();
        os_sleep(10);
    }
}

/**
 * Hold the pointer of a mapped window, then let it go.
 * @param s (const Screen*)
 * @param want (bool) whether the display must keep it
 * @return (void)
 */
static void hold_on(const Screen* s, bool want) {
    Win* w    = xcalloc(1, sizeof *w);
    PWin* p   = xcalloc(1, sizeof *p);
    w->dpr    = 1;
    w->w      = 640;
    w->h      = 480;
    w->cursor = CUR_DEFAULT;
    p->w      = w;
    p->id     = 1;
    p->frame  = (Rect){40, 40, 640, 480};
    w->plat   = p;
    s->open(p, &p->frame);
    map_window(s, p);
    bool got = s->hold(p, true);
    CHECK(got == want);
    if (got)
        CHECK(s->hold(p, false));
    CHECK(s->hold(p, false));
    s->close(p);
    s->pump();
    free(p);
    free(w);
}

/**
 * Start a display if it is there, then try to hold the pointer.
 * @param s (const Screen*)
 * @param wayland (bool)
 * @return (void)
 */
static void try_screen(const Screen* s, bool wayland) {
    if (!s->start())
        return;
    g_screen  = s;
    bool want = !wayland || (g_wl.constraints && g_wl.relative);
    hold_on(s, want);
    s->stop();
    g_screen = NULL;
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    CHECK(plat_hold_pointer(NULL, true));
    CHECK(plat_hold_pointer(NULL, false));
    try_screen(&screen_wayland, true);
    try_screen(&screen_x11, false);
    TEST_DONE();
}
