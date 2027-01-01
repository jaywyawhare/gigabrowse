#include "../test.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include "../../src/gpu/gl.h"
#include <sys/wait.h>
#include <unistd.h>

/**
 * Open a software chip in a process of its own and check that it claims no more than it does.
 * @param driver (const char*) of Gallium
 * @return (bool)
 */
static bool sound_choice(const char* driver) {
    const pid_t child = fork();
    if (!child) {
        setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
        gl_open_chip(driver);
        const Chip* c = chip_open();
        if (c->lost)
            _exit(0);
        const char* name = (const char*)gl.get_string(GL_RENDERER_);
        _exit(!name || strstr(name, "llvmpipe") || (strstr(name, "softpipe") && chip_smooth()));
    }
    int status = 1;
    return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

/**
 * Run the tests of the choice of a chip that draws in software.
 * @return (int)
 */
int main(void) {
    CHECK(sound_choice("softpipe"));
    CHECK(sound_choice("llvmpipe"));
    TEST_DONE();
}
#else
/**
 * Only Mesa on Linux has a driver to choose.
 * @return (int)
 */
int main(void) { TEST_DONE(); }
#endif
