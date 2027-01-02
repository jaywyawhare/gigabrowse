#ifndef WEBGPU_CHIPS_H
#define WEBGPU_CHIPS_H
#include "webgpu_lab.h"
#include <signal.h>
#ifdef __APPLE__
#include <libproc.h>

#define SAID "apple|metal-3|||1073741824|16384|1024|13"

/**
 * Find the processes for the chip that this one has started.
 * @param all (pid_t*) room for 64
 * @return (int)
 */
static int chip_processes(pid_t* all) {
    pid_t children[64];
    int found   = 0;
    const int n = proc_listchildpids(getpid(), children, sizeof children);
    for (int i = 0; i < n; i++) {
        char path[PROC_PIDPATHINFO_MAXSIZE] = "";
        proc_pidpath(children[i], path, sizeof path);
        if (strstr(path, "browser-child-gpu"))
            all[found++] = children[i];
    }
    return found;
}

/**
 * Return the memory of a process that is its own.
 * @param pid (pid_t)
 * @return (u64)
 */
static u64 memory_of(pid_t pid) {
    struct rusage_info_v2 r = {0};
    return proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t*)&r) ? 0 : r.ri_phys_footprint;
}
#else
#include <dirent.h>

#define SAID "|vulkan|||1073741824|16384|1024|10"

/**
 * Read a file of a process.
 * @param pid (int)
 * @param name (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool of_process(int pid, const char* name, Buf* out) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/%s", pid, name);
    out->n        = 0;
    const bool ok = file_read(path, out);
    buf_putc(out, 0);
    return ok;
}

/**
 * Find the processes for the chip that this one has started. Their names do not tell them apart;
 * these tests start sandboxed children of no other kind.
 * @param all (pid_t*) room for 64
 * @return (int)
 */
static int chip_processes(pid_t* all) {
    DIR* proc = opendir("/proc");
    int found = 0;
    Buf text  = {0};
    for (const struct dirent* d; proc && (d = readdir(proc)) && found < 64;) {
        const int pid = atoi(d->d_name);
        int parent    = 0;
        if (pid <= 0 || !of_process(pid, "stat", &text) || !strrchr(text.p, ')') ||
            sscanf(strrchr(text.p, ')') + 1, " %*c %d", &parent) != 1 || parent != getpid() ||
            !of_process(pid, "cmdline", &text) || text.n < 2)
            continue;
        if (memmem(text.p, text.n, "--sandbox-child", 15))
            all[found++] = pid;
    }
    if (proc)
        closedir(proc);
    buf_free(&text);
    return found;
}

/**
 * Return the memory of a process that is its own.
 * @param pid (pid_t)
 * @return (u64)
 */
static u64 memory_of(pid_t pid) {
    Buf text               = {0};
    unsigned long resident = 0, shared = 0;
    if (!of_process(pid, "statm", &text) || sscanf(text.p, "%*u %lu %lu", &resident, &shared) != 2)
        resident = shared = 0;
    buf_free(&text);
    return (u64)(resident - shared) * (u64)sysconf(_SC_PAGESIZE);
}
#endif

/**
 * Count the processes for the chip that this one has started.
 * @param kill_them (bool)
 * @return (int)
 */
static inline int chips(bool kill_them) {
    pid_t all[64];
    const int n = chip_processes(all);
    for (int i = 0; kill_them && i < n; i++)
        kill(all[i], SIGKILL);
    return n;
}

/**
 * Return how much memory the processes for the chip have.
 * @return (u64)
 */
static inline u64 footprint(void) {
    pid_t all[64];
    u64 sum     = 0;
    const int n = chip_processes(all);
    for (int i = 0; i < n; i++)
        sum += memory_of(all[i]);
    return sum;
}

/**
 * Tell whether this machine gives pages a chip; one without is told and tests nothing of it.
 * @param b (Browser*)
 * @return (bool)
 */
static bool has_chip(Browser* b) {
    web_use_webgpu(true);
    Page* p        = open_lab(b, "localhost");
    const Str got  = wait_for(p, "navigator.gpu.requestAdapter().then(a => a ? 'chip' : 'none')");
    const bool has = str_eq(got, S("chip"));
    CHECK(has || str_eq(got, S("none")));
    page_free(p);
    if (!has)
        printf("no chip for WebGPU here: skipped\n");
    return has;
}
#endif
