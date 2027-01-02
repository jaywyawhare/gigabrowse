#include "window_priv.h"

static struct {
    u32 there;
    PadState state[PADS];
    int rumbles;
    f32 strong, weak;
    u32 ms;
} g_script;

/**
 * Page host: the state of the controllers now.
 * @param ud (void*) the tab
 * @param out (PadState*) PADS of them
 * @return (u32) a bit for each that is there
 */
u32 pads_host(void* ud, PadState* out) {
    const Tab* t = ud;
    if (!t->win || win_tab(t->win) != t || !t->win->key)
        return 0;
    if (!drive_asks())
        return plat_pads(out);
    memcpy(out, g_script.state, sizeof g_script.state);
    return g_script.there;
}

/**
 * A controller has come or gone: the pages that wait for one look.
 * @return (void)
 */
void pads_changed(void) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Tab* t = win_tab(app.wins.p[i]);
        if (t && t->page)
            page_pads_look(t->page);
    }
}

/**
 * Put a controller there for a hidden run.
 * @param i (int) which; its buttons are up when pressed is 0
 * @param there (bool)
 * @param pressed (u32) bits
 * @param x (f32) of the left stick
 * @param y (f32)
 * @return (void)
 */
void pads_script(int i, bool there, u32 pressed, f32 x, f32 y) {
    i          = CLAMP(i, 0, PADS - 1);
    PadState s = {.pressed = pressed, .axis = {x, y}, .rumbles = true};
    for (int k = 0; k < PAD_BUTTONS; k++)
        s.button[k] = (f32)(pressed >> k & 1);
    g_script.state[i] = s;
    g_script.there    = (g_script.there & ~(1u << i)) | (u32)there << i;
    pads_changed();
}

/**
 * Page host: shake a controller of the tab in front.
 * @param ud (void*) the tab
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
void pads_rumble(void* ud, int pad, f32 strong, f32 weak, u32 ms) {
    const Tab* t = ud;
    if (!t->win || win_tab(t->win) != t || !t->win->key)
        return;
    if (!drive_asks()) {
        plat_rumble(pad, strong, weak, ms);
        return;
    }
    g_script.rumbles++;
    g_script.strong = strong;
    g_script.weak   = weak;
    g_script.ms     = ms;
}

/**
 * Say what a hidden run was asked to shake.
 * @param times (int*) how often
 * @param strong (f32*) the last time
 * @param weak (f32*)
 * @param ms (u32*)
 * @return (void)
 */
void pads_rumbled(int* times, f32* strong, f32* weak, u32* ms) {
    *times  = g_script.rumbles;
    *strong = g_script.strong;
    *weak   = g_script.weak;
    *ms     = g_script.ms;
}

/**
 * Take a key that a controller sent on Android.
 * @param s (PadState*)
 * @param key (int) AKEYCODE_
 * @param down (bool)
 * @return (void)
 */
void pad_android_key(PadState* s, int key, bool down) {
    static const struct {
        int key, at;
    } map[] = {{96, 0},  {97, 1},  {99, 2},  {100, 3}, {102, 4},  {103, 5},
               {104, 6}, {105, 7}, {109, 8}, {108, 9}, {106, 10}, {107, 11},
               {19, 12}, {20, 13}, {21, 14}, {22, 15}, {110, 16}};

    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        if (map[i].key == key) {
            s->pressed           = (s->pressed & ~(1u << map[i].at)) | (u32)down << map[i].at;
            s->button[map[i].at] = down ? 1 : 0;
        }
}

/**
 * Give a button that moves its place.
 * @param s (PadState*)
 * @param i (int)
 * @param v (f32) 0 to 1
 * @return (void)
 */
static void pad_pull(PadState* s, int i, f32 v) {
    s->button[i] = CLAMP(v, 0, 1);
    s->pressed   = (s->pressed & ~(1u << i)) | (u32)(v > .5f) << i;
}

/**
 * Take an axis of a controller on Android: sticks, triggers and the cross.
 * @param s (PadState*)
 * @param axis (int) AMOTION_EVENT_AXIS_
 * @param v (f32)
 * @return (void)
 */
void pad_android_axis(PadState* s, int axis, f32 v) {
    static const int sticks[PAD_AXES] = {0, 1, 11, 14};
    for (int i = 0; i < PAD_AXES; i++)
        if (axis == sticks[i])
            s->axis[i] = CLAMP(v, -1, 1);
    if (axis == 15 || axis == 16) {
        const int low = axis == 15 ? 14 : 12;
        pad_pull(s, low, v < -.5f);
        pad_pull(s, low + 1, v > .5f);
    } else if (axis == 17 || axis == 23)
        pad_pull(s, 6, v);
    else if (axis == 18 || axis == 22)
        pad_pull(s, 7, v);
}
