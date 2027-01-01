#include "children.h"
#include "../test.h"
#include <unistd.h>

static const char* const suffixes[] = {"", "-jit", "-net"};
static const SbKind kinds[]         = {SB_DECODER, SB_RENDERER_JIT, SB_NETWORK};

/**
 * Wait for the browser to go.
 * @param c (IpcChannel*)
 * @return (void)
 */
static void idle(IpcChannel* c) {
    IpcIncoming in;
    while (ipc_recv(c, &in, -1) == IPC_GOT) {
    }
}

/**
 * Start one child of each kind and count those that get into their sandboxes.
 * @return (int)
 */
static int count_ready(void) {
    int n = 0;
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++) {
        SbProcess* p = sandbox_start(kinds[i], S(""));
        n += sandbox_can_start(kinds[i]) && p && sandbox_ready(p, SANDBOX_START_MS);
        sandbox_end(p);
    }
    return n;
}

/**
 * Replace the programs, as an installer does, or only remove them.
 * @param test (const char*)
 * @param other (bool) something else takes their place
 * @return (void)
 */
static void replace(const char* test, bool other) {
    char path[1024], fresh[1100];
    for (size_t i = 0; i < ARRAY_LEN(suffixes); i++) {
        snprintf(path, sizeof path, "%s.child%s", test, suffixes[i]);
        snprintf(fresh, sizeof fresh, "%s.new", path);
        if (other)
            CHECK(file_write(fresh, S("#!/usr/bin/false\n")) && !chmod(fresh, 0755) &&
                  !rename(fresh, path));
        else
            CHECK(!remove(path));
    }
}

/**
 * Be a child, or test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbWork works[] = {{SB_DECODER, &decoder_protocol, idle, NULL},
                                   {SB_RENDERER_JIT, &decoder_protocol, idle, NULL},
                                   {SB_NETWORK, &decoder_protocol, idle, NULL}};
    if (argc == 2 && !strncmp(argv[1], "--sandbox", 9))
        return sandbox_child_main(argc, argv, works, ARRAY_LEN(works));
    close(3);
    CHECK(use_own_copy(argv[0]));
    CHECK(count_ready() == 3);
    replace(argv[0], true);
    CHECK(count_ready() == 3);
    CHECK(count_ready() == 3);
    replace(argv[0], false);
    CHECK(count_ready() == 3);
    CHECK(use_own_copy(argv[0]));
    CHECK(count_ready() == 3);
    use_program(argv[0], "browser-child");
    CHECK(count_ready() == 3);
    TEST_DONE();
}
