#include "../../src/shell/linux_app.h"
#include "../test.h"
#include <fcntl.h>
#include <linux/uinput.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static struct {
    int fd, played;
    u16 strong, weak;
    volatile bool stop;
} g_dev;

/**
 * Send an event of the made-up controller.
 * @param type (int)
 * @param code (int)
 * @param value (int)
 * @return (void)
 */
static void send_event(int type, int code, int value) {
    const struct input_event e = {.type = (u16)type, .code = (u16)code, .value = value};
    CHECK(write(g_dev.fd, &e, sizeof e) == sizeof e);
}

/**
 * Serve what the kernel asks of the made-up controller: effects and their starts.
 * @param ud (void*)
 * @return (void*)
 */
static void* serve(void* ud) {
    while (!g_dev.stop) {
        struct input_event e;
        if (read(g_dev.fd, &e, sizeof e) != sizeof e) {
            os_sleep(2);
            continue;
        }
        if (e.type == EV_UINPUT && e.code == UI_FF_UPLOAD) {
            struct uinput_ff_upload up = {.request_id = (u32)e.value};
            ioctl(g_dev.fd, UI_BEGIN_FF_UPLOAD, &up);
            g_dev.strong = up.effect.u.rumble.strong_magnitude;
            g_dev.weak   = up.effect.u.rumble.weak_magnitude;
            up.retval    = 0;
            ioctl(g_dev.fd, UI_END_FF_UPLOAD, &up);
        } else if (e.type == EV_FF)
            g_dev.played += e.value;
    }
    return ud;
}

/**
 * Make a controller that only the kernel sees.
 * @return (bool) false: this account may not
 */
static bool plug(void) {
    static const int keys[] = {BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_START};
    static const int axes[] = {ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y};
    g_dev.fd                = open("/dev/uinput", O_RDWR | O_NONBLOCK);
    if (g_dev.fd < 0)
        return false;
    ioctl(g_dev.fd, UI_SET_EVBIT, EV_KEY);
    ioctl(g_dev.fd, UI_SET_EVBIT, EV_ABS);
    ioctl(g_dev.fd, UI_SET_EVBIT, EV_FF);
    ioctl(g_dev.fd, UI_SET_FFBIT, FF_RUMBLE);
    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        ioctl(g_dev.fd, UI_SET_KEYBIT, keys[i]);
    for (size_t i = 0; i < ARRAY_LEN(axes); i++) {
        const bool stick          = axes[i] != ABS_Z && axes[i] != ABS_RZ;
        struct uinput_abs_setup a = {.code    = (u16)axes[i],
                                     .absinfo = {.minimum = stick ? -100 : 0, .maximum = 100}};
        if (axes[i] >= ABS_HAT0X)
            a.absinfo = (struct input_absinfo){.minimum = -1, .maximum = 1};
        ioctl(g_dev.fd, UI_ABS_SETUP, &a);
    }
    struct uinput_setup u = {.id             = {.bustype = BUS_USB, .vendor = 1, .product = 2},
                             .ff_effects_max = 4};
    snprintf(u.name, sizeof u.name, "test controller");
    return !ioctl(g_dev.fd, UI_DEV_SETUP, &u) && !ioctl(g_dev.fd, UI_DEV_CREATE);
}

/**
 * Read and shake a controller of the kernel. Without /dev/uinput nothing is checked.
 * @return (int)
 */
int main(void) {
    PadState s[PADS];
    pthread_t th;
    if (!plug()) {
        printf("%s: no /dev/uinput, nothing checked\n", __FILE__);
        return 0;
    }
    os_sleep(500);
    CHECK(plat_pads(s) == 1 && s[0].rumbles && !s[0].pressed);
    send_event(EV_KEY, BTN_SOUTH, 1);
    send_event(EV_ABS, ABS_X, -100);
    send_event(EV_ABS, ABS_RY, 100);
    send_event(EV_ABS, ABS_RZ, 100);
    send_event(EV_ABS, ABS_HAT0Y, -1);
    send_event(EV_SYN, SYN_REPORT, 0);
    os_sleep(100);
    CHECK(plat_pads(s) == 1);
    CHECK(s[0].pressed == (1u | 1u << 7 | 1u << 12));
    CHECK(s[0].axis[0] == -1 && s[0].axis[3] == 1);
    CHECK(!pthread_create(&th, NULL, serve, NULL));
    plat_rumble(0, 1, .5f, 200);
    os_sleep(100);
    CHECK(g_dev.played == 1 && g_dev.strong == 0xffff && g_dev.weak == 0x7fff);
    g_dev.stop = true;
    pthread_join(th, NULL);
    ioctl(g_dev.fd, UI_DEV_DESTROY);
    os_sleep(300);
    CHECK(plat_pads(s) == 0);
    TEST_DONE();
}
