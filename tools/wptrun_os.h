#ifndef WPTRUN_OS_H
#define WPTRUN_OS_H
#include "os.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/ucontext.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach-o/dyld.h>
#include <sys/resource.h>
#include <unistd.h>

/**
 * Start this program anew with a setting that must be there from the start: the frameworks that
 * decode video end a process whose parent had threads when it forked, as ours has.
 * @param argv (char**)
 * @return (void)
 */
static void allow_forks(char** argv) {
    static const char name[] = "OBJC_DISABLE_INITIALIZE_FORK_SAFETY";
    char self[PATH_MAX];
    uint32_t n = sizeof self;
    if (getenv(name) || _NSGetExecutablePath(self, &n))
        return;
    setenv(name, "YES", 1);
    execv(self, argv);
}

/**
 * Let what crash_stack needs be loaded before anything crashes.
 * @return (void)
 */
static void crash_stack_setup(void) {}

/**
 * Collect the stack of a signal, from its handler. backtrace() does not see the interrupted stack
 * from an alternate one, so follow the frame pointers, which arm64 always keeps.
 * @param uc (void*)
 * @param v (u64*)
 * @param cap (size_t)
 * @return (size_t) how many addresses, the first where the signal came
 */
static size_t crash_stack(void* uc, u64* v, size_t cap) {
    ucontext_t* u = uc;
#if defined(__arm64__)
    u64 pc = u->uc_mcontext->__ss.__pc, lr = u->uc_mcontext->__ss.__lr,
        fp = u->uc_mcontext->__ss.__fp;
#else
    u64 pc = u->uc_mcontext->__ss.__rip, lr = 0, fp = u->uc_mcontext->__ss.__rbp;
#endif
    u64 hi = (u64)(uintptr_t)pthread_get_stackaddr_np(pthread_self()),
        lo = hi - pthread_get_stacksize_np(pthread_self()), first = 0;
    size_t n = 0;
#define CODE(x) ((x) & 0x7fffffffffffull)
    v[n++] = CODE(pc);
    if (fp >= lo && fp + 16 <= hi && !(fp & 7))
        memcpy(&first, (void*)(uintptr_t)(fp + 8), 8);
    if (lr && CODE(lr) != CODE(first))
        v[n++] = CODE(lr);
    while (n < cap && fp >= lo && fp + 16 <= hi && !(fp & 7)) {
        u64 f[2];
        memcpy(f, (void*)(uintptr_t)fp, 16);
        if (!f[1])
            break;
        v[n++] = CODE(f[1]);
        if (f[0] <= fp)
            break;
        fp = f[0];
    }
#undef CODE
    return n;
}

/**
 * Return the memory that a child process has for itself, or 0.
 * @param pid (pid_t)
 * @return (u64)
 */
static u64 child_memory(pid_t pid) {
    struct rusage_info_v2 ru;
    return proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t*)&ru) ? 0 : ru.ri_phys_footprint;
}

/**
 * Write the command that prints a name and a line for each address in a file.
 * @param cmd (char*)
 * @param cap (size_t)
 * @param base (const void*) where this program was loaded
 * @param file (const char*) addresses that are told as they are in memory
 * @return (bool)
 */
static bool symbols_command(char* cmd, size_t cap, const void* base, const char* file) {
    char exe[PATH_MAX];
    u32 size = sizeof exe;
    if (_NSGetExecutablePath(exe, &size) || strchr(exe, '\''))
        return false;
    snprintf(cmd, cap, "atos -o '%s' -l %p -f '%s' 2>/dev/null", exe, base, file);
    return true;
}
#else
#include <pthread.h>
#ifndef __ANDROID__
#include <execinfo.h>
#endif

/**
 * Do nothing: any program may fork here.
 * @param argv (char**)
 * @return (void)
 */
static void allow_forks(char** argv) {}

/**
 * Let what crash_stack needs be loaded before anything crashes.
 * @return (void)
 */
static void crash_stack_setup(void) {
#ifndef __ANDROID__
    void* one[1];
    backtrace(one, 1);
#endif
}

/**
 * Collect the stack of a signal, from its handler.
 * @param uc (void*)
 * @param v (u64*)
 * @param cap (size_t)
 * @return (size_t) how many addresses, the first where the signal came
 */
static size_t crash_stack(void* uc, u64* v, size_t cap) {
    ucontext_t* u = uc;
#if defined(__aarch64__)
    u64 pc = u->uc_mcontext.pc;
#else
    u64 pc = (u64)u->uc_mcontext.gregs[REG_RIP];
#endif
#ifdef __ANDROID__
#if defined(__aarch64__)
    u64 lr = u->uc_mcontext.regs[30], fp = u->uc_mcontext.regs[29];
#else
    u64 lr = 0, fp = (u64)u->uc_mcontext.gregs[REG_RBP];
#endif
    pthread_attr_t attr;
    void* addr  = NULL;
    size_t size = 0, n = 0;
    u64 lo = 0, hi = 0, first = 0;
    if (!pthread_getattr_np(pthread_self(), &attr)) {
        pthread_attr_getstack(&attr, &addr, &size);
        pthread_attr_destroy(&attr);
        lo = (u64)(uintptr_t)addr;
        hi = lo + size;
    }
    v[n++] = pc;
    if (fp >= lo && fp + 16 <= hi && !(fp & 7))
        memcpy(&first, (void*)(uintptr_t)(fp + 8), 8);
    if (lr && lr != first && n < cap)
        v[n++] = lr;
    while (n < cap && fp >= lo && fp + 16 <= hi && !(fp & 7)) {
        u64 f[2];
        memcpy(f, (void*)(uintptr_t)fp, 16);
        if (!f[1])
            break;
        v[n++] = f[1];
        if (f[0] <= fp)
            break;
        fp = f[0];
    }
    return n;
#else
    void* p[64];
    int n = backtrace(p, ARRAY_LEN(p)), i = 0;
    while (i < n && (u64)(uintptr_t)p[i] != pc)
        i++;
    size_t k = 0;
    v[k++]   = pc;
    for (i++; i < n && k < cap; i++)
        v[k++] = (u64)(uintptr_t)p[i];
    return k;
#endif
}

/**
 * Return the memory that a child process has for itself, or 0.
 * @param pid (pid_t)
 * @return (u64)
 */
static u64 child_memory(pid_t pid) {
    char path[64];
    unsigned long long all, here, shared;
    snprintf(path, sizeof path, "/proc/%d/statm", (int)pid);
    FILE* f = fopen(path, "re");
    int n   = f ? fscanf(f, "%llu %llu %llu", &all, &here, &shared) : 0;
    if (f)
        fclose(f);
    return n == 3 && here > shared ? (here - shared) * (u64)sysconf(_SC_PAGESIZE) : 0;
}

/**
 * Write the command that prints a name and a line for each address in a file, as atos does.
 * @param cmd (char*)
 * @param cap (size_t)
 * @param base (const void*) where this program was loaded
 * @param file (const char*) addresses that are told as they are in memory
 * @return (bool)
 */
static bool symbols_command(char* cmd, size_t cap, const void* base, const char* file) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0 || memchr(exe, '\'', (size_t)n))
        return false;
    exe[n] = 0;
    snprintf(cmd, cap,
             "llvm-symbolizer -s -p --no-inlines --adjust-vma=%p -e '%s' < '%s' 2>/dev/null | "
             "sed '/^$/d; s/ at \\([^ ]*\\):[0-9]*$/ (in it) (\\1)/'",
             base, exe, file);
    return true;
}
#endif

#endif
