#include "linux_app.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PAD_DIR "/dev/input"
#define SONY 0x054c
#define HAS(bits, i) ((bits)[(i) / 8] >> (i) % 8 & 1)

typedef struct Dev {
    int fd, effect, node;
    bool sony, rx, rumbles;
} Dev;

static struct {
    Dev dev[PADS];
    int watch;
    bool begun, stale;
} g_pads = {.dev = {{.fd = -1}, {.fd = -1}, {.fd = -1}, {.fd = -1}}, .watch = -1};

/**
 * Begin to hear of devices that come and go.
 * @return (void)
 */
static void begin(void) {
    if (g_pads.begun)
        return;
    g_pads.begun = g_pads.stale = true;
    g_pads.watch                = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_pads.watch >= 0)
        inotify_add_watch(g_pads.watch, PAD_DIR, IN_CREATE | IN_DELETE | IN_ATTRIB);
}

/**
 * Forget a controller.
 * @param d (Dev*)
 * @return (void)
 */
static void unplug(Dev* d) {
    close(d->fd);
    *d = (Dev){.fd = -1};
}

/**
 * Take an event device that is a game controller into a free place.
 * @param node (int) its number
 * @return (void)
 */
static void take(int node) {
    u8 keys[KEY_CNT / 8 + 1] = {0}, axes[ABS_CNT / 8 + 1] = {0}, ff[FF_CNT / 8 + 1] = {0};
    char path[64];
    struct input_id id = {0};
    Dev* free_one      = NULL;
    for (int i = PADS; i-- > 0;) {
        if (g_pads.dev[i].fd >= 0 && g_pads.dev[i].node == node)
            return;
        if (g_pads.dev[i].fd < 0)
            free_one = &g_pads.dev[i];
    }
    snprintf(path, sizeof path, PAD_DIR "/event%d", node);
    int fd = free_one ? open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC) : -1;
    if (fd < 0 && free_one)
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0 || !HAS(keys, BTN_GAMEPAD) ||
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes) < 0 || !HAS(axes, ABS_X)) {
        close(fd);
        return;
    }
    ioctl(fd, EVIOCGID, &id);
    ioctl(fd, EVIOCGBIT(EV_FF, sizeof ff), ff);
    *free_one = (Dev){.fd      = fd,
                      .effect  = -1,
                      .node    = node,
                      .sony    = id.vendor == SONY,
                      .rx      = HAS(axes, ABS_RX),
                      .rumbles = HAS(ff, FF_RUMBLE) && (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDWR};
}

/**
 * Look for controllers that are not yet taken.
 * @return (void)
 */
static void scan(void) {
    DIR* d       = opendir(PAD_DIR);
    g_pads.stale = false;
    if (!d)
        return;
    for (const struct dirent* e; (e = readdir(d));) {
        int node;
        if (sscanf(e->d_name, "event%d", &node) == 1)
            take(node);
    }
    closedir(d);
}

/**
 * Return where an axis stands between its ends.
 * @param fd (int)
 * @param code (int)
 * @param zero_low (bool) a trigger: 0 to 1, else -1 to 1
 * @return (f32) 0 when the device has no such axis
 */
static f32 axis_at(int fd, int code, bool zero_low) {
    struct input_absinfo a = {0};
    if (ioctl(fd, EVIOCGABS(code), &a) < 0 || a.maximum <= a.minimum)
        return 0;
    const f32 part = (f32)(a.value - a.minimum) / (f32)(a.maximum - a.minimum);
    return zero_low ? part : part * 2 - 1;
}

/**
 * Put a button down or up; one that only pulls is down past the half.
 * @param s (PadState*)
 * @param i (int)
 * @param v (f32) 0 to 1
 * @return (void)
 */
static void put(PadState* s, int i, f32 v) {
    s->button[i] = MAX(s->button[i], CLAMP(v, 0, 1));
    s->pressed |= (u32)(v > .5f) << i;
}

/**
 * Read a controller into the standard layout.
 * @param d (const Dev*)
 * @param s (PadState*)
 * @return (bool) false: it is gone
 */
static bool read_one(const Dev* d, PadState* s) {
    static const int map[][2] = {{BTN_SOUTH, 0},      {BTN_EAST, 1},        {BTN_TL, 4},
                                 {BTN_TR, 5},         {BTN_TL2, 6},         {BTN_TR2, 7},
                                 {BTN_SELECT, 8},     {BTN_START, 9},       {BTN_THUMBL, 10},
                                 {BTN_THUMBR, 11},    {BTN_DPAD_UP, 12},    {BTN_DPAD_DOWN, 13},
                                 {BTN_DPAD_LEFT, 14}, {BTN_DPAD_RIGHT, 15}, {BTN_MODE, 16}};
    u8 keys[KEY_CNT / 8 + 1]  = {0};
    if (ioctl(d->fd, EVIOCGKEY(sizeof keys), keys) < 0)
        return false;
    *s = (PadState){.rumbles = d->rumbles};
    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        put(s, map[i][1], HAS(keys, map[i][0]) ? 1 : 0);
    put(s, d->sony ? 3 : 2, HAS(keys, BTN_NORTH) ? 1 : 0);
    put(s, d->sony ? 2 : 3, HAS(keys, BTN_WEST) ? 1 : 0);
    s->axis[0] = axis_at(d->fd, ABS_X, false);
    s->axis[1] = axis_at(d->fd, ABS_Y, false);
    s->axis[2] = axis_at(d->fd, d->rx ? ABS_RX : ABS_Z, false);
    s->axis[3] = axis_at(d->fd, d->rx ? ABS_RY : ABS_RZ, false);
    put(s, 6, axis_at(d->fd, d->rx ? ABS_Z : ABS_BRAKE, true));
    put(s, 7, axis_at(d->fd, d->rx ? ABS_RZ : ABS_GAS, true));
    const f32 x = axis_at(d->fd, ABS_HAT0X, false), y = axis_at(d->fd, ABS_HAT0Y, false);
    put(s, 12, y < -.5f ? 1 : 0);
    put(s, 13, y > .5f ? 1 : 0);
    put(s, 14, x < -.5f ? 1 : 0);
    put(s, 15, x > .5f ? 1 : 0);
    return true;
}

/**
 * Read the controllers of the kernel.
 * @param out (PadState*) PADS of them
 * @return (u32) a bit for each that is there
 */
static u32 kernel_pads(PadState* out) {
    u32 there = 0;
    begin();
    if (g_pads.stale)
        scan();
    for (int i = 0; i < PADS; i++) {
        Dev* d = &g_pads.dev[i];
        if (d->fd < 0)
            continue;
        if (read_one(d, &out[i]))
            there |= 1u << i;
        else
            unplug(d);
    }
    return there;
}

/**
 * Shake a controller of the kernel, or stop it.
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
static void kernel_rumble(int pad, f32 strong, f32 weak, u32 ms) {
    Dev* d = pad >= 0 && pad < PADS ? &g_pads.dev[pad] : NULL;
    if (!d || d->fd < 0 || !d->rumbles)
        return;
    struct ff_effect e = {.type     = FF_RUMBLE,
                          .id       = (__s16)d->effect,
                          .replay   = {.length = (__u16)MIN(ms, 0x7fffu)},
                          .u.rumble = {(__u16)(strong * 0xffff), (__u16)(weak * 0xffff)}};
    if (ioctl(d->fd, EVIOCSFF, &e) < 0)
        return;
    d->effect                   = e.id;
    const struct input_event go = {.type = EV_FF, .code = (__u16)e.id, .value = ms > 0};
    if (write(d->fd, &go, sizeof go) != sizeof go)
        d->effect = -1;
}

/**
 * Read the game controllers: those of the window system, else of the kernel.
 * @param out (PadState*) PADS of them
 * @return (u32) a bit for each that is there
 */
u32 plat_pads(PadState* out) {
    return g_screen && g_screen->pads ? g_screen->pads(out) : kernel_pads(out);
}

/**
 * Shake a controller.
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32) 0: stop
 * @return (void)
 */
void plat_rumble(int pad, f32 strong, f32 weak, u32 ms) {
    if (g_screen && g_screen->rumble)
        g_screen->rumble(pad, strong, weak, ms);
    else
        kernel_rumble(pad, strong, weak, ms);
}

/**
 * Return what tells that a device came or went, once pages have asked for controllers.
 * @return (int) -1: nothing
 */
int linux_pads_fd(void) { return g_pads.watch; }

/**
 * A device came or went: look again, and tell the pages that wait.
 * @return (void)
 */
void linux_pads_pump(void) {
    char drop[4096];
    while (read(g_pads.watch, drop, sizeof drop) > 0)
        g_pads.stale = true;
    if (g_pads.stale)
        pads_changed();
}
