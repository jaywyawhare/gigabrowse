#include "appinfo.h"
#include "os.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <link.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <locale.h>
#include <malloc.h>
#include <math.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/sendfile.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <ucontext.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#define ANDROID 1
#else
#define ANDROID 0
#endif

/**
 * Set what has to be so before anything else runs.
 * @return (void)
 */
__attribute__((constructor)) static void os_setup(void) {
    signal(SIGPIPE, SIG_IGN);
#ifdef __ANDROID__
    mallopt(M_BIONIC_SET_HEAP_TAGGING_LEVEL, M_HEAP_TAGGING_LEVEL_NONE);
#elif defined(__GLIBC__)
    mallopt(M_MMAP_THRESHOLD, 64 << 20);
    mallopt(M_TRIM_THRESHOLD, 256 << 20);
#endif
}

/**
 * Rename a file unless something has the new name; false with errno EEXIST then.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_rename_new(const char* from, const char* to) {
#ifndef __ANDROID__
    if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 1u) == 0)
        return true;
    if (errno != EINVAL && errno != ENOSYS)
        return false;
#endif
    if (os_exists(to)) {
        errno = EEXIST;
        return false;
    }
    return rename(from, to) == 0;
}

/**
 * Nothing here checks downloads; programs in them cannot run until the user allows it.
 * @param fd (int)
 * @param path (const char*)
 * @param program (const char*)
 * @return (bool)
 */
bool os_from_network(int fd, const char* path, const char* program) {
    UNUSED(fd);
    UNUSED(path);
    UNUSED(program);
    return true;
}

/**
 * Nothing here shows where files came from, so it is not written down.
 * @param path (const char*)
 * @param url (Str)
 * @return (void)
 */
void os_came_from(const char* path, Str url) {
    UNUSED(path);
    UNUSED(url);
}

/**
 * Copy an open file to a new one at path, which loses its name at once; -1 when that fails.
 * @param from (int)
 * @param path (const char*)
 * @return (int) opened for reading
 */
int os_copy_nameless(int from, const char* path) {
    int fd = os_open(path, OS_READ | OS_WRITE | OS_CREATE | OS_NEW | OS_NOFOLLOW);
    if (fd < 0)
        return -1;
    unlink(path);
    if (ioctl(fd, FICLONE, from) == 0)
        return fd;
    off_t at = 0;
    ssize_t k;
    while ((k = sendfile(fd, from, &at, 1 << 30)) > 0) {
    }
    if (k == 0 && lseek(fd, 0, SEEK_SET) == 0)
        return fd;
    close(fd);
    return -1;
}

/**
 * Return an absolute path of the environment, or NULL.
 * @param name (const char*)
 * @return (const char*)
 */
static const char* env_path(const char* name) {
    const char* v = getenv(name);
    return v && v[0] == '/' ? v : NULL;
}

/**
 * Find the folder for downloads that the desktop has set; false when it has none.
 * @param home (const char*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool desktop_downloads(const char* home, char* out, size_t cap) {
    char path[1024];
    const char* conf = env_path("XDG_CONFIG_HOME");
    Buf b            = {0};
    snprintf(path, sizeof path, "%s%s/user-dirs.dirs", conf ? conf : home, conf ? "" : "/.config");
    bool ok = file_read(path, &b);
    buf_putc(&b, 0);
    char* at  = ok ? strstr(b.p, "XDG_DOWNLOAD_DIR=\"") : NULL;
    char* end = at ? strchr(at += 18, '"') : NULL;
    ok        = end != NULL;
    if (ok) {
        *end     = 0;
        bool sub = !strncmp(at, "$HOME", 5);
        ok       = sub || *at == '/';
        size_t n = (size_t)snprintf(out, cap, "%s%s", sub ? home : "", sub ? at + 5 : at);
        ok       = ok && n < cap;
        for (n = ok ? n : 0; n > 1 && out[n - 1] == '/'; n--)
            out[n - 1] = 0;
    }
    buf_free(&b);
    return ok;
}

/**
 * Return a standard folder of the user.
 * @param f (OsFolder)
 * @return (const char*) valid until this thread asks for the same one
 */
const char* os_folder(OsFolder f) {
    static _Thread_local char out[OS_DOWNLOADS + 1][1024];
    const char *home = getenv("HOME"), *x;
    if (!home || !*home) {
        struct passwd* pw = getpwuid(getuid());
        home              = pw && pw->pw_dir ? pw->pw_dir : "/tmp";
    }
    char* o  = out[f];
    size_t n = sizeof out[f];
    if (f == OS_HOME)
        snprintf(o, n, "%s", home);
    else if (ANDROID)
        snprintf(o, n, "%s%s", f == OS_DOWNLOADS ? "" : home,
                 f == OS_DATA    ? "/data"
                 : f == OS_CACHE ? "/cache"
                                 : "/storage/emulated/0/Download");
    else if (f == OS_DATA)
        x = env_path("XDG_DATA_HOME"),
        snprintf(o, n, "%s%s/" APP_PROGRAM, x ? x : home, x ? "" : "/.local/share");
    else if (f == OS_CACHE)
        x = env_path("XDG_CACHE_HOME"),
        snprintf(o, n, "%s%s/" APP_PROGRAM, x ? x : home, x ? "" : "/.cache");
    else if (!desktop_downloads(home, o, n))
        snprintf(o, n, "%s/Downloads", home);
    return o;
}

/**
 * Return where another browser keeps its files, below the home folder; NULL when it has no place.
 * @param program (const char*)
 * @return (const char*)
 */
const char* os_app_folder(const char* program) {
    static const char* const places[][2] = {
        {"Brave", ".config/BraveSoftware/Brave-Browser"},
        {"Chrome", ".config/google-chrome"},
        {"Edge", ".config/microsoft-edge"},
        {"Firefox", ".mozilla/firefox"},
        {"Helium", ".config/net.imput.helium"},
        {"Vivaldi", ".config/vivaldi"},
        {"Zen", ".zen"},
    };
    for (size_t i = 0; !ANDROID && i < ARRAY_LEN(places); i++)
        if (!strcmp(places[i][0], program))
            return places[i][1];
    return NULL;
}

/**
 * Write the path of a folder of this user for files that may go at any time.
 * @param out (Buf*)
 * @return (bool) false when it cannot be made
 */
bool os_user_temp(Buf* out) {
    buf_puts(out, str_c(os_folder(OS_CACHE)));
    buf_putc(out, 0);
    return os_make_dirs(out->p);
}

/**
 * Let the system take the pages of a block, which keeps its addresses.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_idle(void* p, size_t n) { madvise(p, n, MADV_DONTNEED); }

/**
 * Pages come back by themselves, zeroed.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_use(void* p, size_t n) {
    UNUSED(p);
    UNUSED(n);
}

/**
 * Return pages of freed memory to the system.
 * @return (void)
 */
void os_mem_trim(void) {
#ifdef __ANDROID__
    mallopt(M_PURGE, 0);
#elif defined(__GLIBC__)
    malloc_trim(0);
#endif
}

#if defined(__aarch64__) || defined(__x86_64__)
/**
 * Give the pages that hold at and n bytes the rights in prot.
 * @param at (void*)
 * @param n (size_t)
 * @param prot (int)
 * @return (bool)
 */
static bool code_protect(void* at, size_t n, int prot) {
    const size_t page  = (size_t)sysconf(_SC_PAGESIZE);
    const uintptr_t lo = (uintptr_t)at & ~(page - 1);
    const uintptr_t hi = ((uintptr_t)at + n + page - 1) & ~(page - 1);
    return mprotect((void*)lo, hi - lo, prot) == 0;
}

/**
 * Reserve memory for machine code; NULL when the system does not allow it.
 * @param n (size_t)
 * @return (void*)
 */
void* os_code_reserve(size_t n) {
    void* p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

/**
 * Put machine code in that memory and have all processors see it.
 * @param at (void*)
 * @param code (const void*)
 * @param n (size_t)
 * @return (void)
 */
void os_code_put(void* at, const void* code, size_t n) {
    if (!n || !code_protect(at, n, PROT_READ | PROT_WRITE))
        return;
    memcpy(at, code, n);
    code_protect(at, n, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(at, (char*)at + n);
}
#else
/**
 * Return NULL: there is no compiler for this processor.
 * @param n (size_t)
 * @return (void*)
 */
void* os_code_reserve(size_t n) { return NULL; }

/**
 * Do nothing: there is no such memory.
 * @param at (void*)
 * @param code (const void*)
 * @param n (size_t)
 * @return (void)
 */
void os_code_put(void* at, const void* code, size_t n) {}
#endif

typedef struct Pressure {
    int fd;
    void (*f)(void* ud);
} Pressure;

/**
 * Wait for word of the kernel that memory gets short, and pass it on every few seconds at most.
 * @param arg (void*) a Pressure, freed here
 * @return (void*)
 */
static void* follow_pressure(void* arg) {
    Pressure p = *(Pressure*)arg;
    free(arg);
    for (struct pollfd w = {p.fd, POLLPRI, 0}; !(w.revents & (POLLERR | POLLNVAL));) {
        if (poll(&w, 1, -1) > 0 && w.revents & POLLPRI) {
            p.f(NULL);
            os_sleep(5000);
        }
    }
    close(p.fd);
    return NULL;
}

/**
 * Have a function called when programs have waited for memory for a fifth of some seconds.
 * @param f (void (*)(void* ud))
 * @return (void)
 */
void os_mem_warn(void (*f)(void* ud)) {
    static const char wish[] = "some 400000 2000000";
    Pressure* p              = xmalloc(sizeof *p);
    *p = (Pressure){open("/proc/pressure/memory", O_RDWR | O_NONBLOCK | O_CLOEXEC), f};
    if (p->fd >= 0 && write(p->fd, wish, sizeof wish) == (ssize_t)sizeof wish &&
        os_thread(follow_pressure, p, 0))
        return;
    if (p->fd >= 0)
        close(p->fd);
    free(p);
}

/**
 * Return the memory that this process has for itself.
 * @return (u64)
 */
u64 os_mem_used(void) {
    unsigned long long all, here, shared;
    FILE* f = fopen("/proc/self/statm", "re");
    int n   = f ? fscanf(f, "%llu %llu %llu", &all, &here, &shared) : 0;
    if (f)
        fclose(f);
    return n == 3 && here > shared ? (here - shared) * (u64)sysconf(_SC_PAGESIZE) : 0;
}

/**
 * Return when this process began, as wall_ms counts.
 * @return (f64)
 */
f64 os_started(void) {
    Buf b                    = {0};
    unsigned long long ticks = 0;
    struct timespec up;
    char* p = file_read("/proc/self/stat", &b) ? memrchr(b.p, ')', b.n) : NULL;
    buf_putc(&b, 0);
    for (int i = 0; p && i < 20; i++)
        if ((p = strchr(p, ' ')))
            p++;
    if (p)
        ticks = strtoull(p, NULL, 10);
    buf_free(&b);
    if (!ticks || clock_gettime(CLOCK_BOOTTIME, &up))
        return wall_ms();
    return wall_ms() - (f64)up.tv_sec * 1e3 - (f64)up.tv_nsec / 1e6 +
           (f64)ticks * 1e3 / (f64)sysconf(_SC_CLK_TCK);
}

/**
 * Sealed processes may name their threads on this system: nothing to do.
 * @return (void)
 */
void os_threads_unnamed(void) {}

/**
 * Name the calling thread for debuggers.
 * @param name (const char*) cut after 15 bytes
 * @return (void)
 */
void os_thread_name(const char* name) { prctl(PR_SET_NAME, name, 0, 0, 0); }

/**
 * Do nothing: the scheduler finds out by itself.
 * @return (void)
 */
void os_thread_urgent(void) {}

/**
 * Return how many processors run at full speed: those that do at least half as much as the best,
 * where the system knows.
 * @return (int)
 */
int os_fast_cpus(void) {
    int n = os_cpus(), fast = 0;
    long best = 0, can[64];
    for (int i = 0; i < MIN(n, 64); i++) {
        char path[80];
        Buf b = {0};
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
        can[i] = file_read(path, &b) ? atol(b.p) : 0;
        best   = MAX(best, can[i]);
        buf_free(&b);
    }
    for (int i = 0; i < MIN(n, 64); i++)
        fast += can[i] * 2 >= best;
    return best ? fast : n;
}

/**
 * Wait for a condition, for ms at most.
 * @param c (pthread_cond_t*)
 * @param m (pthread_mutex_t*) held
 * @param ms (f64)
 * @return (void)
 */
void os_cond_wait(pthread_cond_t* c, pthread_mutex_t* m, f64 ms) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    f64 end = (f64)t.tv_nsec / 1e6 + CLAMP(ms, 0, 1e9);
    t.tv_sec += (time_t)(end / 1000);
    t.tv_nsec = (long)(fmod(end, 1000) * 1e6);
#ifdef __ANDROID__
    pthread_cond_timedwait_monotonic_np(c, m, &t);
#else
    pthread_cond_clockwait(c, m, CLOCK_MONOTONIC, &t);
#endif
}

/**
 * Return the ends of the stack of the calling thread.
 * @param low (char**)
 * @param high (char**)
 * @return (void)
 */
void os_stack_bounds(char** low, char** high) {
    static _Thread_local char *lo, *hi;
    if (!hi) {
        pthread_attr_t at;
        void* p  = NULL;
        size_t n = 0;
        if (pthread_getattr_np(pthread_self(), &at) == 0) {
            pthread_attr_getstack(&at, &p, &n);
            pthread_attr_destroy(&at);
        }
        if (!p) {
            n = 256 << 10;
            p = (char*)__builtin_frame_address(0) + 1024 - n;
        }
        hi = (char*)p + n;
        lo = n > 64 << 20 ? hi - (64 << 20) : p;
    }
    *low  = lo;
    *high = hi;
}

/**
 * Return a monotonic time in milliseconds that goes on while the machine sleeps.
 * @return (f64)
 */
f64 os_clock_awake(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (f64)t.tv_sec * 1000 + (f64)t.tv_nsec / 1e6;
}

/**
 * Return a monotonic time in milliseconds; it stands still while the machine sleeps.
 * @return (f64)
 */
f64 os_clock(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (f64)t.tv_sec * 1000 + (f64)t.tv_nsec / 1e6;
}

/**
 * Find the name of the system's time zone.
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
bool os_zone_name(char* out, size_t cap) {
    char path[1024];
#ifdef __ANDROID__
    char v[PROP_VALUE_MAX];
    snprintf(path, sizeof path, "%s",
             __system_property_get("persist.sys.timezone", v) > 0 ? v : "");
    const char* n = path;
#else
    ssize_t k           = readlink("/etc/localtime", path, sizeof path - 1);
    path[k > 0 ? k : 0] = 0;
    const char* n       = strstr(path, "zoneinfo/");
    Buf b               = {0};
    if (n)
        n += 9;
    else if (file_read("/etc/timezone", &b)) {
        Str s = str_trim(buf_str(&b));
        snprintf(path, sizeof path, STR_FMT, STR_ARG(s));
        n = path;
    } else if (os_readable("/etc/localtime"))
        n = "/etc/localtime";
    buf_free(&b);
#endif
    snprintf(out, cap, "%s", n && *n ? n : "UTC");
    return true;
}

/**
 * Take a zone out of Android's one file with all of them: a head, then names with an offset and a
 * length of the data, all numbers with the high byte first.
 * @param zone (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool zone_bundle(const char* zone, Buf* out) {
    static const char* const files[] = {"/apex/com.android.tzdata/etc/tz/tzdata",
                                        "/system/usr/share/zoneinfo/tzdata"};
    Buf b                            = {0};
    bool ok                          = false;
    for (size_t i = 0; ANDROID && i < ARRAY_LEN(files) && !b.n; i++)
        file_read(files[i], &b);
#define BE32(at) ((u32)__builtin_bswap32(*(const u32a1*)(const void*)(b.p + (at))))
    typedef u32 __attribute__((aligned(1))) u32a1;
    size_t index = b.n >= 24 ? BE32(12) : 0, data = b.n >= 24 ? BE32(16) : 0;
    for (size_t i = index; index && !ok && data <= b.n && i + 52 <= data; i += 52) {
        if (strncmp(b.p + i, zone, 40))
            continue;
        u64 at = (u64)data + BE32(i + 40), n = BE32(i + 44);
        ok = at + n <= b.n;
        if (ok)
            buf_put(out, b.p + at, (size_t)n);
    }
#undef BE32
    buf_free(&b);
    return ok;
}

/**
 * Read the TZif file of a zone.
 * @param zone (const char*) a name without "..", or an absolute path
 * @param out (Buf*)
 * @return (bool)
 */
bool os_zone_file(const char* zone, Buf* out) {
    char path[1024];
    snprintf(path, sizeof path, "%s%s", *zone == '/' ? "" : "/usr/share/zoneinfo/", zone);
    if (!*zone || strstr(zone, ".."))
        return false;
    return ANDROID && *zone != '/' ? zone_bundle(zone, out) : file_read(path, out);
}

/**
 * Fill memory with random bytes fit for secrets.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_random(void* p, size_t n) {
    for (u8* at = p; n;) {
        ssize_t k = getrandom(at, n, 0);
        if (k < 0 && errno != EINTR)
            panic("no random numbers");
        if (k > 0)
            at += k, n -= (size_t)k;
    }
}

struct OsLoop {
    int ep, bell;
    VEC(void*) ud;
};

/**
 * Make an event loop; NULL when the system refuses.
 * @return (OsLoop*)
 */
OsLoop* os_loop_new(void) {
    int ep = epoll_create1(EPOLL_CLOEXEC), bell = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    struct epoll_event ev = {.events = EPOLLIN | EPOLLET, .data.fd = -1};
    if (ep < 0 || bell < 0 || epoll_ctl(ep, EPOLL_CTL_ADD, bell, &ev)) {
        close(ep);
        close(bell);
        return NULL;
    }
    OsLoop* l = xcalloc(1, sizeof *l);
    l->ep     = ep;
    l->bell   = bell;
    return l;
}

/**
 * Free a loop.
 * @param l (OsLoop*)
 * @return (void)
 */
void os_loop_free(OsLoop* l) {
    close(l->ep);
    close(l->bell);
    vec_free(&l->ud);
    free(l);
}

/**
 * Watch a socket for changes in both directions.
 * @param l (OsLoop*)
 * @param s (int)
 * @param ud (void*)
 * @return (void)
 */
void os_loop_add(OsLoop* l, int s, void* ud) {
    struct epoll_event ev = {.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, .data.fd = s};
    while (l->ud.n <= (size_t)s)
        vec_push(&l->ud, NULL);
    l->ud.p[s] = ud;
    epoll_ctl(l->ep, EPOLL_CTL_ADD, s, &ev);
}

/**
 * Watch a socket no longer; what it had to tell already is dropped.
 * @param l (OsLoop*)
 * @param s (int)
 * @return (void)
 */
void os_loop_remove(OsLoop* l, int s) {
    if ((size_t)s < l->ud.n)
        l->ud.p[s] = NULL;
    epoll_ctl(l->ep, EPOLL_CTL_DEL, s, NULL);
}

/**
 * Make os_loop_wait return, from any thread.
 * @param l (OsLoop*)
 * @return (void)
 */
void os_loop_wake(OsLoop* l) {
    u64 one = 1;
    (void)!write(l->bell, &one, sizeof one);
}

/**
 * Wait for events and return how many there are.
 * @param l (OsLoop*)
 * @param out (OsEvent*)
 * @param max (int)
 * @param ms (f64)
 * @return (int)
 */
int os_loop_wait(OsLoop* l, OsEvent* out, int max, f64 ms) {
    struct epoll_event ev[128];
    int n = epoll_wait(l->ep, ev, MIN(max, (int)ARRAY_LEN(ev)),
                       ms < 3600e3 ? (int)MAX(0, ceil(ms)) : -1);
    int k = 0;
    for (int i = 0; i < n; i++) {
        int s     = ev[i].data.fd;
        bool gone = ev[i].events & (EPOLLHUP | EPOLLERR);
        if (s >= 0 && !l->ud.p[s])
            continue;
        if (s < 0) {
            u64 count;
            (void)!read(l->bell, &count, sizeof count);
        }
        out[k++] = (OsEvent){.ud       = s < 0 ? NULL : l->ud.p[s],
                             .s        = s,
                             .readable = gone || (ev[i].events & (EPOLLIN | EPOLLRDHUP)),
                             .writable = gone || (ev[i].events & EPOLLOUT)};
    }
    return k;
}

/**
 * Return a variable of the environment, whose name may be in small or in capital letters.
 * @param name (const char*) in small letters
 * @return (const char*) "" when it is not set
 */
static const char* env_any(const char* name) {
    char up[32];
    size_t n = 0;
    for (; name[n] && n < sizeof up - 1; n++)
        up[n] = (char)toupper((u8)name[n]);
    up[n]         = 0;
    const char* v = getenv(name);
    v             = v && *v ? v : getenv(up);
    return v ? v : "";
}

/**
 * Read a port number.
 * @param s (Str)
 * @return (int) 0 when it is none
 */
static int port_of(Str s) {
    int port = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9' || port > 65535)
            return 0;
        port = port * 10 + s.p[i] - '0';
    }
    return port < 65536 ? port : 0;
}

/**
 * Take the host and the port out of the URL of a proxy; who logs in there is left out.
 * @param s (Str) a scheme is not needed
 * @param out (OsProxy*)
 * @return (void)
 */
void os_proxy_parse(Str s, OsProxy* out) {
    bool socks       = str_starts(s, S("socks"));
    ptrdiff_t scheme = str_find(s, S("://"));
    if (scheme >= 0)
        s = str_sub(s, (size_t)scheme + 3, s.n);
    size_t end = 0, from = 0;
    for (; end < s.n && s.p[end] != '/'; end++)
        if (s.p[end] == '@')
            from = end + 1;
    s            = str_sub(s, from, end);
    size_t colon = s.n;
    while (colon && s.p[colon - 1] != ':' && s.p[colon - 1] != ']')
        colon--;
    bool port = colon && s.p[colon - 1] == ':';
    Str name  = port ? str_sub(s, 0, colon - 1) : s;
    if (name.n > 2 && name.p[0] == '[')
        name = str_sub(name, 1, name.n - 1);
    out->script = true;
    if (!name.n || name.n >= sizeof out->host)
        return;
    memcpy(out->host, name.p, name.n);
    out->port = port ? port_of(str_sub(s, colon, s.n)) : socks ? 1080 : 8080;
    if (out->port)
        out->kind = socks ? OS_PROXY_SOCKS5 : OS_PROXY_HTTP;
    out->script = !out->kind;
}

static const OsDesktop* desktop;

/**
 * Say who asks the desktop.
 * @param d (const OsDesktop*) or NULL
 * @return (void)
 */
void os_proxy_desktop(const OsDesktop* d) { desktop = d; }

/**
 * Tell whether the environment names a proxy for anything, so that the desktop is not asked.
 * @return (bool)
 */
static bool env_proxies(void) {
    const char* http = getenv("http_proxy");
    return (http && *http) || *env_any("https_proxy") || *env_any("all_proxy");
}

/**
 * Find the proxy that the environment names for a host, as curl and other programs do, or the
 * desktop.
 * @param tls (bool)
 * @param host (const char*)
 * @param out (OsProxy*)
 * @return (void)
 */
void os_proxy(bool tls, const char* host, OsProxy* out) {
    *out = (OsProxy){0};
    if (desktop && !env_proxies()) {
        desktop->find(tls, host, out);
        return;
    }
    const char* http = getenv("http_proxy");
    const char* v    = tls ? env_any("https_proxy") : http ? http : "";
    Str s            = str_trim(str_c(*v ? v : env_any("all_proxy")));
    if (s.n && !os_proxy_except(str_c(env_any("no_proxy")), str_c(host)))
        os_proxy_parse(s, out);
}

/**
 * Return a number that changes with the settings for proxies: the environment stays as it is.
 * @return (u32)
 */
u32 os_proxy_round(void) { return desktop && !env_proxies() ? desktop->round() : 0; }

/**
 * Tell of the files with root certificates: the bundle of the distribution, or each of Android's.
 * @param file (void (*)(void* ud, const char* path))
 * @param der (bool (*)(void* ud, Str cert))
 * @param ud (void*)
 * @return (void)
 */
void os_roots(void (*file)(void* ud, const char* path), bool (*der)(void* ud, Str cert), void* ud) {
    static const char* const bundles[] = {"/etc/ssl/certs/ca-certificates.crt",
                                          "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
                                          "/etc/pki/tls/certs/ca-bundle.crt",
                                          "/etc/ssl/ca-bundle.pem",
                                          "/etc/ssl/cert.pem",
                                          "/var/lib/ca-certificates/ca-bundle.pem",
                                          "/data/data/com.termux/files/usr/etc/tls/cert.pem"};
    static const char* const dirs[]    = {"/apex/com.android.conscrypt/cacerts",
                                          "/system/etc/security/cacerts"};
    UNUSED(der);
    for (size_t i = 0; !ANDROID && i < ARRAY_LEN(bundles); i++) {
        const int fd = os_open(bundles[i], OS_READ);
        if (fd < 0)
            continue;
        close(fd);
        file(ud, bundles[i]);
        return;
    }
    int found = 0;
    for (size_t i = 0; ANDROID && i < ARRAY_LEN(dirs) && !found; i++) {
        OsDir* d = os_dir_open(dirs[i]);
        for (const char* n; (n = os_dir_next(d)); found++) {
            char path[512];
            snprintf(path, sizeof path, "%s/%s", dirs[i], n);
            file(ud, path);
        }
        os_dir_close(d);
    }
}

/**
 * Return the value of the first of some variables that says something.
 * @param names (const char* const*) ends with NULL
 * @return (const char*) "" when none does
 */
static const char* first_of(const char* const* names) {
    for (; *names; names++) {
        const char* v = getenv(*names);
        if (v && *v)
            return v;
    }
    return "";
}

/**
 * Tell how the user of this session writes: the variables of the locale say it.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void os_locale(char* out, size_t cap) {
    static const char* const lang[] = {"LC_ALL", "LC_MESSAGES", "LANG", NULL};
    char tag[24];
    int first       = 1;
    const char* say = first_of(lang);
    size_t n        = strcspn(say, ".@");
    if (n < 2 || n >= sizeof tag || !strncmp(say, "POSIX", n))
        snprintf(tag, sizeof tag, "en-US");
    else
        snprintf(tag, sizeof tag, "%.*s", (int)n, say);
    for (char* c = tag; *c; c++)
        *c = *c == '_' ? '-' : *c;
#ifdef __GLIBC__
    static const char* const days[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    locale_t l                      = newlocale(LC_TIME_MASK, "", (locale_t)0);
    const char *form = l ? nl_langinfo_l(T_FMT, l) : "", *day = days[first];
    const bool half = strstr(form, "%r") || strstr(form, "%I") || strstr(form, "%l");
    if (l) {
        const intptr_t from = (intptr_t)nl_langinfo_l(_NL_TIME_WEEK_1STDAY, l);
        first = nl_langinfo_l(_NL_TIME_FIRST_WEEKDAY, l)[0] - 1 + ((int)from == 19971201);
        day   = days[(first % 7 + 7) % 7];
        freelocale(l);
    }
    snprintf(out, cap, "%s-u-fw-%s-hc-%s", tag, day, half ? "h12" : "h23");
#else
    UNUSED(first);
    snprintf(out, cap, "%s", tag);
#endif
}

/**
 * Append the language that the user reads.
 * @param out (Buf*)
 * @return (void)
 */
void os_languages(Buf* out) {
    char tag[64];
    os_locale(tag, sizeof tag);
    buf_puts(out, str_n(tag, strcspn(tag, "@")));
}

typedef struct Constants {
    const char *literal, *from, *to;
} Constants;

/**
 * Find the part of a program or library that has a literal and cannot be written.
 * @param info (struct dl_phdr_info*)
 * @param size (size_t)
 * @param ud (void*) Constants
 * @return (int) 1 ends the search
 */
static int constants_in(struct dl_phdr_info* info, size_t size, void* ud) {
    Constants* c = ud;
    UNUSED(size);
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const char* from = (const char*)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
        const char* to   = from + info->dlpi_phdr[i].p_memsz;
        if (info->dlpi_phdr[i].p_type != PT_LOAD || info->dlpi_phdr[i].p_flags & PF_W ||
            c->literal < from || c->literal >= to)
            continue;
        c->from = from;
        c->to   = to;
        return 1;
    }
    return 0;
}

/**
 * Find the segment that has a literal and cannot be written.
 * @param literal (const char*)
 * @param from (const char**)
 * @param to (const char**)
 * @return (bool)
 */
bool os_constants(const char* literal, const char** from, const char** to) {
    Constants c = {.literal = literal};
    if (!dl_iterate_phdr(constants_in, &c))
        return false;
    *from = c.from;
    *to   = c.to;
    return true;
}

/**
 * Return a directory with fonts, or NULL after the last.
 * @param i (int)
 * @return (const char*)
 */
const char* os_font_dir(int i) {
    static const char* const dirs[] = {
#ifdef __ANDROID__
        "/system/fonts", "/product/fonts", "/system/product/fonts"
#else
        "/usr/share/fonts", "/run/host/fonts", "/run/current-system/sw/share/X11/fonts"
#endif
    };
    return i >= 0 && i < (int)ARRAY_LEN(dirs) ? dirs[i] : NULL;
}

#define SERIF "Liberation Serif|Tinos|Noto Serif|DejaVu Serif"
#define SANS "Liberation Sans|Arimo|Roboto|Noto Sans|DejaVu Sans"
#define MONO "Liberation Mono|Cousine|DejaVu Sans Mono|Noto Sans Mono|Droid Sans Mono|Roboto Mono"
#define SERIF_CJK(x) "Noto Serif CJK " x "|Source Han Serif " x "|Noto Sans CJK " x
#define SANS_CJK(x) "Noto Sans CJK " x "|Source Han Sans " x "|Noto Serif CJK " x
#define HINDI "Noto Sans Devanagari|Noto Sans Devanagari UI|Lohit Devanagari"

static const OsGenericFont generics[] = {
    {"serif",
     {SERIF, SERIF_CJK("JP"), SERIF_CJK("SC"), SERIF_CJK("TC"), SERIF_CJK("KR"),
      "Noto Serif Devanagari|" HINDI}},
    {"sans-serif", {SANS, SANS_CJK("JP"), SANS_CJK("SC"), SANS_CJK("TC"), SANS_CJK("KR"), HINDI}},
    {"monospace", {MONO}},
    {"cursive", {"Comic Neue|Dancing Script|Z003|" SERIF}},
    {"fantasy", {"Impact|Dancing Script|" SANS}},
    {"math", {"STIX Two Math|Latin Modern Math|Noto Sans Math|DejaVu Math TeX Gyre"}},
    {"emoji", {"Noto Color Emoji"}},
    {"system-ui", {"Adwaita Sans|Cantarell|Ubuntu Sans|Ubuntu|Inter|Roboto|Noto Sans|" SANS}},
    {"blinkmacsystemfont",
     {"Adwaita Sans|Cantarell|Ubuntu Sans|Ubuntu|Inter|Roboto|Noto Sans|" SANS}},
    {"ui-monospace", {"Adwaita Mono|Ubuntu Sans Mono|Ubuntu Mono|" MONO}},
    {"arial", {"Arial|" SANS}},
    {"helvetica", {"Helvetica|" SANS}},
    {"times new roman", {"Times New Roman|" SERIF}},
    {"times", {"Times|" SERIF}},
    {"courier new", {"Courier New|" MONO}},
    {"courier", {"Courier|" MONO}},
    {"georgia", {"Georgia|Gelasio|" SERIF}},
    {"calibri", {"Calibri|Carlito|" SANS}},
    {"cambria", {"Cambria|Caladea|" SERIF}},
    {0},
};

#define SCRIPT(tag, name)                                                                          \
    {tag,                                                                                          \
     {"Noto Serif " name "|Noto Serif " name " UI"},                                               \
     {"Noto Sans " name "|Noto Sans " name " UI"}}

static const OsScriptFont scripts[] = {
    {"Arab",
     {"Noto Naskh Arabic|Noto Naskh Arabic UI", "Noto Sans Arabic"},
     {"Noto Sans Arabic|Noto Naskh Arabic UI|Noto Naskh Arabic", "DejaVu Sans"}},
    SCRIPT("Hebr", "Hebrew"),
    SCRIPT("Deva", "Devanagari"),
    SCRIPT("Beng", "Bengali"),
    SCRIPT("Guru", "Gurmukhi"),
    SCRIPT("Gujr", "Gujarati"),
    SCRIPT("Orya", "Oriya"),
    SCRIPT("Taml", "Tamil"),
    SCRIPT("Telu", "Telugu"),
    SCRIPT("Knda", "Kannada"),
    SCRIPT("Mlym", "Malayalam"),
    SCRIPT("Sinh", "Sinhala"),
    SCRIPT("Thai", "Thai"),
    SCRIPT("Laoo", "Lao"),
    SCRIPT("Khmr", "Khmer"),
    SCRIPT("Mymr", "Myanmar"),
    SCRIPT("Tibt", "Tibetan"),
    SCRIPT("Ethi", "Ethiopic"),
    SCRIPT("Armn", "Armenian"),
    SCRIPT("Geor", "Georgian"),
    {"Hani", {SERIF_CJK("SC"), "WenQuanYi Zen Hei"}, {SANS_CJK("SC"), "WenQuanYi Zen Hei"}},
    {"Bopo", {SERIF_CJK("TC")}, {SANS_CJK("TC")}},
    {"Hira", {SERIF_CJK("JP")}, {SANS_CJK("JP")}},
    {"Kana", {SERIF_CJK("JP")}, {SANS_CJK("JP")}},
    {"Hang", {SERIF_CJK("KR"), "NanumMyeongjo"}, {SANS_CJK("KR"), "NanumGothic"}},
    {"Mong", {"Noto Sans Mongolian"}, {"Noto Sans Mongolian"}},
    {"Cher", {"Noto Sans Cherokee"}, {"Noto Sans Cherokee"}},
    {"Cans", {"Noto Sans Canadian Aboriginal"}, {"Noto Sans Canadian Aboriginal"}},
    {"Yiii", {"Noto Sans Yi"}, {"Noto Sans Yi"}},
    {"Brai",
     {"Noto Sans Symbols2|Noto Sans Symbols 2|DejaVu Sans"},
     {"Noto Sans Symbols2|Noto Sans Symbols 2|DejaVu Sans"}},
    {"Latn", {SERIF, "DejaVu Serif", "Noto Serif"}, {SANS, "DejaVu Sans", "Noto Sans"}},
    {"Grek", {SERIF, "DejaVu Serif", "Noto Serif"}, {SANS, "DejaVu Sans", "Noto Sans"}},
    {"Cyrl", {SERIF, "DejaVu Serif", "Noto Serif"}, {SANS, "DejaVu Sans", "Noto Sans"}},
    {{0}, {0}, {0}},
};

const OsFonts os_fonts = {
    .deep          = true,
    .generics      = generics,
    .scripts       = scripts,
    .standard      = {SERIF, SANS},
    .symbols_serif = {"DejaVu Serif", "DejaVu Sans", "Noto Sans Math", "Noto Sans Symbols",
                      "Noto Sans Symbols2|Noto Sans Symbols 2", SERIF, SANS_CJK("JP")},
    .symbols_sans  = {SANS, "DejaVu Sans", "Noto Sans Math", "Noto Sans Symbols",
                      "Noto Sans Symbols2|Noto Sans Symbols 2", SANS_CJK("JP")},
    .emoji         = "Noto Color Emoji",
    .dingbats      = "DejaVu Sans|Noto Sans Symbols2|Noto Sans Symbols 2",
    .numbers       = {SANS_CJK("SC"), SANS_CJK("JP")},
    .cjk           = {NULL, SANS_CJK("JP"), SANS_CJK("SC"), SANS_CJK("TC"), SANS_CJK("KR"), NULL},
};

/**
 * Tell whether a file may have holes.
 * @param fd (int)
 * @return (bool)
 */
bool os_can_leave_holes(int fd) {
    static const u32 can[] = {EXT4_SUPER_MAGIC, BTRFS_SUPER_MAGIC, XFS_SUPER_MAGIC,
                              F2FS_SUPER_MAGIC, TMPFS_MAGIC,       OVERLAYFS_SUPER_MAGIC};
    struct statfs s;
    if (fstatfs(fd, &s) != 0)
        return false;
    for (size_t i = 0; i < ARRAY_LEN(can); i++)
        if ((u32)s.f_type == can[i])
            return true;
    return false;
}

/**
 * Ask for one of the IPv4 addresses of an interface.
 * @param s (int) any socket
 * @param name (const char*)
 * @param what (unsigned long) SIOCGIFADDR or SIOCGIFBRDADDR
 * @param out (OsAddr*)
 * @return (bool)
 */
static bool interface_address(int s, const char* name, unsigned long what, OsAddr* out) {
    struct ifreq r = {0};
    struct sockaddr_in a;
    snprintf(r.ifr_name, sizeof r.ifr_name, "%s", name);
    if (ioctl(s, what, &r))
        return false;
    memcpy(&a, &r.ifr_addr, sizeof a);
    memcpy(out->ip, &a.sin_addr, 4);
    return a.sin_family == AF_INET;
}

/**
 * Tell whether an interface is up and reaches others by broadcast, as those of a VPN do not.
 * @param s (int) any socket
 * @param name (const char*)
 * @return (bool)
 */
static bool interface_shared(int s, const char* name) {
    const short want = IFF_UP | IFF_RUNNING | IFF_BROADCAST;
    struct ifreq r   = {0};
    snprintf(r.ifr_name, sizeof r.ifr_name, "%s", name);
    return !ioctl(s, SIOCGIFFLAGS, &r) && (r.ifr_flags & want) == want;
}

/**
 * Look up the hardware address of a router among the neighbours that the system knows.
 * @param name (const char*) of the interface
 * @param out (OsNear*) with router; gets mac
 * @return (bool)
 */
static bool router_mac(const char* name, OsNear* out) {
    char line[256], ip[64], mac[64], on[32];
    FILE* f    = fopen("/proc/net/arp", "re");
    bool found = false;
    while (f && !found && fgets(line, sizeof line, f)) {
        OsAddr a;
        unsigned flags, b[6];
        if (sscanf(line, "%63s %*s %x %63s %*s %31s", ip, &flags, mac, on) != 4 || !(flags & 2) ||
            strcmp(on, name) || !os_addr_parse(ip, &a) || memcmp(a.ip, out->router.ip, 4) ||
            sscanf(mac, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
            continue;
        for (int i = 0; i < 6; i++)
            out->mac[i] = (u8)b[i];
        found = true;
    }
    if (f)
        fclose(f);
    return found;
}

/**
 * Tell which local network this computer is in, passing over a VPN; on Android see java_near.
 * @param out (OsNear*)
 * @return (bool)
 */
bool os_near(OsNear* out) {
    char line[256], name[IFNAMSIZ];
    FILE* f     = fopen("/proc/net/route", "re");
    const int s = f ? socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0) : -1;
    bool found  = false;
    while (s >= 0 && !found && fgets(line, sizeof line, f)) {
        unsigned to, router, flags;
        *out = (OsNear){0};
        if (sscanf(line, "%15s %x %x %x", name, &to, &router, &flags) != 4 || to || !(flags & 2))
            continue;
        memcpy(out->router.ip, &router, 4);
        OsAddr mask = {0};
        found = interface_shared(s, name) && interface_address(s, name, SIOCGIFNETMASK, &mask) &&
                interface_address(s, name, SIOCGIFADDR, &out->me) &&
                interface_address(s, name, SIOCGIFBRDADDR, &out->all) && router_mac(name, out);
        for (int i = 0; i < 4; i++)
            out->bits += __builtin_popcount(mask.ip[i]);
    }
    if (s >= 0)
        close(s);
    if (f)
        fclose(f);
    return found;
}

const int os_wheel_step = 100;

const OsBrand os_brand = {
#ifdef __ANDROID__
    "Linux; Android 10; K", "Linux armv81", "Android", "Show in folder", "", "", true, false,
    "android-" OS_MACHINE
#else
    "X11; Linux x86_64",
    "Linux x86_64",
    "Linux",
    "Show in folder",
    "in the keyring of your desktop",
    "",
    false,
    false,
    "linux-" OS_MACHINE
#endif
};
