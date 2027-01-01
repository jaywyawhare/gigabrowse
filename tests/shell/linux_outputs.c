#include "../../src/shell/linux_app.c"
#define FAKE_ENGINE_NO_MAIN
#include "fake_engine.c"
#include "../test.h"
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

/**
 * Start a compositor with a screen that is smaller than a new window wants to be.
 * @param dir (const char*) for its socket
 * @return (pid_t)
 */
static pid_t compositor(const char* dir) {
    char socket[80];
    const pid_t pid = fork();
    if (!pid) {
        execlp("weston", "weston", "--backend=headless", "--width=800", "--height=600",
               "--socket=wl-test", "--log=/dev/null", (char*)NULL);
        _exit(1);
    }
    snprintf(socket, sizeof socket, "%s/wl-test", dir);
    for (int i = 0; pid > 0 && i < 500 && access(socket, F_OK) != 0; i++)
        usleep(10000);
    return access(socket, F_OK) ? 0 : pid;
}

/**
 * Check that a new window on a Wayland server is no larger than its screen.
 * @return (int)
 */
int main(void) {
    alarm(60);
    char dir[] = "/tmp/cbwlXXXXXX";
    bool busy;
    if (!mkdtemp(dir))
        return 1;
    setenv("XDG_RUNTIME_DIR", dir, 1);
    setenv("WAYLAND_DISPLAY", "wl-test", 1);
    unsetenv("DBUS_SESSION_BUS_ADDRESS");
    const pid_t weston = compositor(dir);
    if (!weston) {
        fprintf(stderr, "no weston: window sizes were not tested\n");
        TEST_DONE();
    }
    CHECK(app_init(NULL, false, &busy));
    CHECK(screen_wayland.start());
    g_screen = &screen_wayland;
    running  = true;
    app_open_initial(NULL, 0);
    for (f64 end = now_ms() + 2000; now_ms() < end;)
        app_round();
    CHECK(app.wins.n == 1);
    if (app.wins.n) {
        const Win* w = app.wins.p[0];
        CHECK(w->w > 0 && w->w <= 800 && w->h > 0 && w->h <= 600);
    }
    running = false;
    for (size_t i = 0; i < app.wins.n; i++)
        drop(app.wins.p[i]);
    app_free();
    in_free();
    screen_wayland.stop();
    kill(weston, SIGTERM);
    waitpid(weston, NULL, 0);
    TEST_DONE();
}
