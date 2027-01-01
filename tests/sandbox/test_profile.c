#include "children.h"
#include "../test.h"
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <unistd.h>

int sandbox_check(int pid, const char* operation, int filter, ...);

enum { QUIETLY = 0x40000000, NAME_MOST = 80 };

static const struct {
    SbKind kind;
    const char* operation;
} open[] = {
    {SB_DECODER, "process-exec-update-label"},
    {SB_RENDERER, "process-exec-update-label"},
    {SB_NETWORK, "process-exec-update-label"},
    {SB_VIDEO, "process-exec-update-label"},
    {SB_RENDERER, "system-fcntl"},
    {SB_MEDIA, "process-exec-update-label"},
    {SB_PDF, "process-exec-update-label"},
    {SB_PHONE, "process-exec-update-label"},
    {SB_PDF, "system-fcntl"},
    {SB_PAC, "process-exec-update-label"},
    {SB_PAC, "system-fcntl"},
    {SB_NETWORK, "system-fcntl"},
    {SB_NETWORK, "necp-client-open"},
    {SB_NETWORK, "socket-ioctl"},
    {SB_NETWORK, "socket-option-get"},
    {SB_NETWORK, "socket-option-set"},
    {SB_NETWORK, "syscall-mach"},
    {SB_NETWORK, "system-necp-client-action"},
};

/**
 * Tell whether a kind is meant to be able to do something.
 * @param kind (SbKind)
 * @param operation (const char*)
 * @return (bool)
 */
static bool meant(SbKind kind, const char* operation) {
    for (size_t i = 0; i < ARRAY_LEN(open); i++)
        if (open[i].kind == kind && !strcmp(open[i].operation, operation))
            return true;
    return false;
}

/**
 * Tell whether a string can be the name of an operation.
 * @param s (const char*)
 * @param n (size_t)
 * @return (bool)
 */
static bool name_like(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!(s[i] >= 'a' && s[i] <= 'z') && !strchr("-*0123456789", s[i]))
            return false;
    return n > 3 && n < NAME_MOST;
}

/**
 * Ask about every string of the library that is the name of an operation, which it is when this
 * process, which nothing holds, may do it.
 * @param children (SbProcess* const*)
 * @param strings (const char*)
 * @param n (size_t)
 * @return (int) how many there were
 */
static int check_all(SbProcess* const* children, const char* strings, size_t n) {
    int known = 0;
    for (size_t at = 0; at < n; at += strnlen(strings + at, n - at) + 1) {
        const char* name = strings + at;
        if (!name_like(name, strnlen(name, n - at)) || sandbox_check(getpid(), name, QUIETLY))
            continue;
        known++;
        for (int k = 0; k < SB_KINDS; k++)
            if (children[k] && !meant((SbKind)k, name) &&
                sandbox_check((int)sandbox_pid(children[k]), name, QUIETLY) != 1) {
                fprintf(stderr, "%s: open to a %s\n", name, sandbox_kind_names[k]);
                CHECK(!"an operation is open");
            }
    }
    return known;
}

/**
 * Run the test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbKind kinds[]   = {SB_DECODER, SB_RENDERER, SB_NETWORK, SB_MEDIA,
                                     SB_PDF,     SB_VIDEO,    SB_PHONE,   SB_PAC};
    SbProcess* children[SB_KINDS] = {0};
    int known                     = 0;
    use_program(argv[0], "sandbox-probe-child");
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++) {
        children[kinds[i]] = sandbox_start(kinds[i], S(""));
        CHECK(children[kinds[i]] && sandbox_ready(children[kinds[i]], SANDBOX_START_MS));
    }
    for (u32 i = 0; i < _dyld_image_count(); i++) {
        const struct mach_header_64* h = (const void*)_dyld_get_image_header(i);
        unsigned long n                = 0;
        if (!strstr(_dyld_get_image_name(i), "/libsandbox."))
            continue;
        const char* strings = (const char*)getsectiondata(h, "__TEXT", "__cstring", &n);
        known += strings ? check_all(children, strings, n) : 0;
    }
    CHECK(known > 100);
    for (int k = 0; k < SB_KINDS; k++)
        sandbox_end(children[k]);
    TEST_DONE();
}
#else
/**
 * Other systems have no such list.
 * @return (int)
 */
int main(void) { TEST_DONE(); }
#endif
