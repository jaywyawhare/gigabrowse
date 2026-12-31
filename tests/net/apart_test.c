#include "apart.h"
#include <spawn.h>
#include <sys/wait.h>

/**
 * Run a test that lies beside this one; true when it passed.
 * @param self (const char*)
 * @param name (const char*)
 * @return (bool)
 */
static bool passes(const char* self, const char* name) {
    extern char** environ;
    char path[1100];
    char* argv[] = {path, NULL};
    int status   = 1;
    pid_t pid;
    snprintf(path, sizeof path, "%.*s%s", (int)(strrchr(self, '/') + 1 - self), self, name);
    return !posix_spawn(&pid, path, NULL, NULL, argv, environ) && waitpid(pid, &status, 0) == pid &&
           status == 0;
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    static const char* const names[] = {"http_test", "http_h2_test", "h3_test",      "ws_test",
                                        "tap_test",  "guard_test",   "signals_test", "hello_test",
                                        "doh_test",  "issuer_test",  "proxy_test",   "wt_test"};
    char self[1024];
    CHECK(sb_sys_self(self, sizeof self));
    setenv("NET_APART", "1", 1);
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        if (!passes(self, names[i])) {
            fprintf(stderr, "%s, with the process\n", names[i]);
            CHECK(!"it passes");
        }
    TEST_DONE();
}
