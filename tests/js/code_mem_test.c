#include "../../src/js/jit.h"
#include "../test.h"
#include "js.h"
#include "os.h"
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) && (defined(__linux__) || defined(__ANDROID__))
static _Atomic bool g_running, g_stop;

/**
 * Call compiled code until told to stop.
 * @param at (void*)
 * @return (void*) at when every call answered right
 */
static void* keep_running(void* at) {
    int (*fn)(void) = NULL;
    bool right      = true;
    memcpy(&fn, &at, sizeof fn);
    while (!g_stop) {
        right &= fn() == 42;
        g_running = true;
    }
    return right ? at : NULL;
}

/**
 * Put code in the pool while another thread runs code that was put there before.
 * @param code (const u32*)
 * @param nwords (u32)
 * @return (void)
 */
static void put_beside_running_code(const u32* code, u32 nwords) {
    pthread_t t;
    void* right = NULL;
    CHECK(jit_mem_init());
    u8* live = jit_mem_new(code, nwords);
    CHECK(live && !pthread_create(&t, NULL, keep_running, live));
    while (!g_running)
        ;
    for (int i = 0; i < 20000; i++) {
        u8* other = jit_mem_new(code, nwords);
        CHECK(other);
        jit_mem_free(other, nwords * 4);
    }
    g_stop = true;
    CHECK(!pthread_join(t, &right) && right == live);
    jit_mem_free(live, nwords * 4);
}
#endif

/**
 * Linux and Android on AArch64 map executable memory and turn the compiler on; others interpret.
 * @return (int)
 */
int main(void) {
#if defined(__aarch64__) && (defined(__linux__) || defined(__ANDROID__))
    static const u32 code[] = {0x52800540, 0xD65F03C0};
    void* p                 = os_code_reserve(65536);
    int (*fn)(void)         = NULL;
    CHECK(p);
    if (p) {
        os_code_put(p, code, sizeof code);
        memcpy(&fn, &p, sizeof fn);
        CHECK(fn() == 42);
    }
    put_beside_running_code(code, ARRAY_LEN(code));
    unsetenv("JS_JIT");
    JSRuntime* rt = js_runtime_new();
    CHECK(jit_threshold > 0 && jit_mem_used() > 0);
    js_runtime_free(rt);
#elif !defined(__APPLE__)
    CHECK(!os_code_reserve(65536));
    JSRuntime* rt = js_runtime_new();
    CHECK(!jit_threshold);
    js_runtime_free(rt);
#endif
    TEST_DONE();
}
