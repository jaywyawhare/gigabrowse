#include "appinfo.h"
#include "os.h"
#define Point MacPoint
#define Rect MacRect
#include <CoreFoundation/CoreFoundation.h>
#undef Point
#undef Rect
#include <copyfile.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <math.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/clonefile.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <sys/xattr.h>
#include <unistd.h>

/**
 * Rename a file unless something has the new name; false with errno EEXIST then.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_rename_new(const char* from, const char* to) {
    if (renamex_np(from, to, RENAME_EXCL) == 0)
        return true;
    return (errno == ENOTSUP || errno == EINVAL) && !os_exists(to) && rename(from, to) == 0;
}

/**
 * Mark a file as downloaded: Gatekeeper checks programs before their first run.
 * @param fd (int)
 * @param path (const char*)
 * @param program (const char*) who loaded it
 * @return (bool)
 */
bool os_from_network(int fd, const char* path, const char* program) {
    UNUSED(path);
    char q[96];
    snprintf(q, sizeof q, "0081;%08lx;%s;", (unsigned long)time(NULL), program);
    return fsetxattr(fd, "com.apple.quarantine", q, strlen(q), 0, 0) == 0;
}

/**
 * Note where a file came from, as the Finder shows it.
 * @param path (const char*)
 * @param url (Str)
 * @return (void)
 */
void os_came_from(const char* path, Str url) {
    CFStringRef s = CFStringCreateWithBytes(NULL, (const u8*)url.p, (CFIndex)url.n,
                                            kCFStringEncodingUTF8, false);
    if (!s)
        return;
    CFArrayRef all = CFArrayCreate(NULL, (const void**)&s, 1, &kCFTypeArrayCallBacks);
    CFDataRef d    = CFPropertyListCreateData(NULL, all, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    if (d) {
        setxattr(path, "com.apple.metadata:kMDItemWhereFroms", CFDataGetBytePtr(d),
                 (size_t)CFDataGetLength(d), 0, 0);
        CFRelease(d);
    }
    CFRelease(all);
    CFRelease(s);
}

/**
 * Copy an open file to a new one at path, which loses its name at once; -1 when that fails.
 * @param from (int)
 * @param path (const char*)
 * @return (int) opened for reading
 */
int os_copy_nameless(int from, const char* path) {
    int fd;
    if (fclonefileat(from, AT_FDCWD, path, CLONE_NOFOLLOW | CLONE_NOOWNERCOPY) == 0)
        fd = os_open(path, OS_READ | OS_NOFOLLOW);
    else {
        fd = os_open(path, OS_READ | OS_WRITE | OS_CREATE | OS_NEW | OS_NOFOLLOW);
        if (fd >= 0 && fcopyfile(from, fd, NULL, COPYFILE_DATA) != 0) {
            close(fd);
            fd = -1;
        }
    }
    unlink(path);
    return fd;
}

/**
 * Return a standard folder of the user.
 * @param f (OsFolder)
 * @return (const char*) valid until this thread asks for the same one
 */
const char* os_folder(OsFolder f) {
    static const char* const below[] = {[OS_HOME]      = "",
                                        [OS_DATA]      = "/Library/Application Support/" APP_FOLDER,
                                        [OS_CACHE]     = "/Library/Caches/" APP_FOLDER,
                                        [OS_DOWNLOADS] = "/Downloads"};
    static _Thread_local char out[ARRAY_LEN(below)][1024];
    const char* home = getenv("HOME");
    if (!home || !*home) {
        struct passwd* pw = getpwuid(getuid());
        home              = pw ? pw->pw_dir : "/tmp";
    }
    snprintf(out[f], sizeof out[f], "%s%s", home, below[f]);
    return out[f];
}

/**
 * Return where another browser keeps its files, below the home folder; NULL when it has no place.
 * @param program (const char*)
 * @return (const char*)
 */
const char* os_app_folder(const char* program) {
    static const char* const places[][2] = {
        {"Arc", "Library/Application Support/Arc"},
        {"Brave", "Library/Application Support/BraveSoftware/Brave-Browser"},
        {"Chrome", "Library/Application Support/Google/Chrome"},
        {"Edge", "Library/Application Support/Microsoft Edge"},
        {"Firefox", "Library/Application Support/Firefox"},
        {"Helium", "Library/Application Support/net.imput.helium"},
        {"Safari", "Library/Safari"},
        {"Vivaldi", "Library/Application Support/Vivaldi"},
        {"Zen", "Library/Application Support/zen"},
    };
    for (size_t i = 0; i < ARRAY_LEN(places); i++)
        if (!strcmp(places[i][0], program))
            return places[i][1];
    return NULL;
}

/**
 * Write the path of the folder that macOS has for temporary files of this user.
 * @param out (Buf*)
 * @return (bool)
 */
bool os_user_temp(Buf* out) {
    char dir[1024];
    const size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir);
    if (n < 2 || n > sizeof dir)
        return false;
    buf_put(out, dir, n - 2);
    buf_putc(out, 0);
    return true;
}

/**
 * Let the system take the pages of a block, which keeps its addresses.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_idle(void* p, size_t n) { madvise(p, n, MADV_FREE_REUSABLE); }

/**
 * Claim a block again after os_mem_idle; what was in it may be lost.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_use(void* p, size_t n) { madvise(p, n, MADV_FREE_REUSE); }

/**
 * Return pages of freed memory to the system.
 * @return (void)
 */
void os_mem_trim(void) { malloc_zone_pressure_relief(NULL, 0); }

/**
 * Reserve memory for machine code; NULL when the system does not allow it.
 * @param n (size_t)
 * @return (void*)
 */
void* os_code_reserve(size_t n) {
    void* p =
        mmap(NULL, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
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
    pthread_jit_write_protect_np(0);
    memcpy(at, code, n);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(at, n);
}

/**
 * Have a function called when memory gets short, at both levels the system knows.
 * @param f (void (*)(void* ud))
 * @return (void)
 */
void os_mem_warn(void (*f)(void* ud)) {
    dispatch_source_t s =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
                               DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL,
                               dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (!s)
        return;
    dispatch_source_set_event_handler_f(s, f);
    dispatch_resume(s);
}

/**
 * Return the memory footprint of this process, as Activity Monitor shows it.
 * @return (u64)
 */
u64 os_mem_used(void) {
    task_vm_info_data_t i;
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&i, &n) == KERN_SUCCESS
               ? i.phys_footprint
               : 0;
}

/**
 * Return when this process began, as wall_ms counts.
 * @return (f64)
 */
f64 os_started(void) {
    struct kinfo_proc k = {0};
    size_t n            = sizeof k;
    int what[]          = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    if (sysctl(what, 4, &k, &n, NULL, 0) != 0)
        return wall_ms();
    struct timeval t = k.kp_proc.p_starttime;
    return (f64)t.tv_sec * 1e3 + (f64)t.tv_usec / 1e3;
}

static bool unnamed;

/**
 * Give threads no names from now on: a sealed process that asks for one is ended.
 * @return (void)
 */
void os_threads_unnamed(void) { unnamed = true; }

/**
 * Name the calling thread for debuggers.
 * @param name (const char*)
 * @return (void)
 */
void os_thread_name(const char* name) {
    if (!unnamed)
        pthread_setname_np(name);
}

/**
 * Tell the scheduler that the user waits for the calling thread.
 * @return (void)
 */
void os_thread_urgent(void) { pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); }

/**
 * Return how many processors run at full speed.
 * @return (int)
 */
int os_fast_cpus(void) {
    int n = 1, slow = 0;
    size_t size = sizeof n, len = 31;
    char name[32] = "";
    if (sysctlbyname("hw.physicalcpu", &n, &size, NULL, 0))
        n = 1;
    if (!sysctlbyname("hw.perflevel1.name", name, &len, NULL, 0) && !strcmp(name, "Efficiency"))
        sysctlbyname("hw.perflevel1.physicalcpu", &slow, &size, NULL, 0);
    return MAX(n - slow, 1);
}

/**
 * Wait for a condition, for ms at most.
 * @param c (pthread_cond_t*)
 * @param m (pthread_mutex_t*) held
 * @param ms (f64)
 * @return (void)
 */
void os_cond_wait(pthread_cond_t* c, pthread_mutex_t* m, f64 ms) {
    ms                = CLAMP(ms, 0, 1e9);
    struct timespec t = {(time_t)(ms / 1000), (long)(fmod(ms, 1000) * 1e6)};
    pthread_cond_timedwait_relative_np(c, m, &t);
}

/**
 * Return the ends of the stack of the calling thread.
 * @param low (char**)
 * @param high (char**)
 * @return (void)
 */
void os_stack_bounds(char** low, char** high) {
    *high = pthread_get_stackaddr_np(pthread_self());
    *low  = *high - pthread_get_stacksize_np(pthread_self());
}

/**
 * Return a monotonic time in milliseconds that goes on while the machine sleeps.
 * @return (f64)
 */
f64 os_clock_awake(void) { return (f64)clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1e6; }

/**
 * Return a monotonic time in milliseconds; it stands still while the machine sleeps.
 * @return (f64)
 */
f64 os_clock(void) { return (f64)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }

/**
 * Find the name of the system's time zone.
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
bool os_zone_name(char* out, size_t cap) {
    char path[1024];
    ssize_t k           = readlink("/etc/localtime", path, sizeof path - 1);
    path[k > 0 ? k : 0] = 0;
    const char* n       = strstr(path, "zoneinfo/");
    snprintf(out, cap, "%s", n ? n + 9 : "");
    return *out;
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
    return *zone && !strstr(zone, "..") && file_read(path, out);
}

/**
 * Fill memory with random bytes fit for secrets.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_random(void* p, size_t n) { arc4random_buf(p, n); }

/**
 * Make an event loop; NULL when the system refuses.
 * @return (OsLoop*)
 */
OsLoop* os_loop_new(void) {
    int kq = kqueue();
    if (kq < 0)
        return NULL;
    fcntl(kq, F_SETFD, FD_CLOEXEC);
    struct kevent ev;
    EV_SET(&ev, 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
    kevent(kq, &ev, 1, NULL, 0, NULL);
    return (OsLoop*)((intptr_t)kq + 1);
}

/**
 * Return the kqueue of a loop.
 * @param l (const OsLoop*)
 * @return (int)
 */
static int kq_of(const OsLoop* l) { return (int)((intptr_t)l - 1); }

/**
 * Free a loop.
 * @param l (OsLoop*)
 * @return (void)
 */
void os_loop_free(OsLoop* l) { close(kq_of(l)); }

/**
 * Watch a socket for changes in both directions.
 * @param l (OsLoop*)
 * @param s (int)
 * @param ud (void*)
 * @return (void)
 */
void os_loop_add(OsLoop* l, int s, void* ud) {
    struct kevent ev[2];
    EV_SET(&ev[0], s, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, ud);
    EV_SET(&ev[1], s, EVFILT_WRITE, EV_ADD | EV_CLEAR, 0, 0, ud);
    kevent(kq_of(l), ev, 2, NULL, 0, NULL);
}

/**
 * Closing a socket is enough to end its events.
 * @param l (OsLoop*)
 * @param s (int)
 * @return (void)
 */
void os_loop_remove(OsLoop* l, int s) {
    UNUSED(l);
    UNUSED(s);
}

/**
 * Make os_loop_wait return, from any thread.
 * @param l (OsLoop*)
 * @return (void)
 */
void os_loop_wake(OsLoop* l) {
    struct kevent ev;
    EV_SET(&ev, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    kevent(kq_of(l), &ev, 1, NULL, 0, NULL);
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
    struct kevent ev[128];
    struct timespec ts = {0};
    if (ms < 3600e3) {
        ms         = MAX(0, ceil(ms));
        ts.tv_sec  = (time_t)(ms / 1000);
        ts.tv_nsec = (long)(fmod(ms, 1000) * 1e6);
    }
    int n = kevent(kq_of(l), NULL, 0, ev, MIN(max, (int)ARRAY_LEN(ev)), ms < 3600e3 ? &ts : NULL);
    for (int i = 0; i < n; i++) {
        bool wake = ev[i].filter == EVFILT_USER;
        out[i]    = (OsEvent){.ud       = wake ? NULL : ev[i].udata,
                              .s        = wake ? -1 : (int)ev[i].ident,
                              .readable = ev[i].filter == EVFILT_READ,
                              .writable = ev[i].filter == EVFILT_WRITE};
    }
    return MAX(n, 0);
}

/**
 * Tell of the root certificates. macOS updates its own roots more often than /etc/ssl/cert.pem, but
 * has them in a keychain file only.
 * @param file (void (*)(void* ud, const char* path))
 * @param der (bool (*)(void* ud, Str cert))
 * @param ud (void*)
 * @return (void)
 */
void os_roots(void (*file)(void* ud, const char* path), bool (*der)(void* ud, Str cert), void* ud) {
    static const char* const files[] = {"/etc/ssl/cert.pem",
                                        "/opt/homebrew/etc/ca-certificates/cert.pem",
                                        "/usr/local/etc/ca-certificates/cert.pem"};
    for (size_t i = 0; i < ARRAY_LEN(files); i++)
        if (os_readable(files[i])) {
            file(ud, files[i]);
            break;
        }
    Buf f = {0};
    file_read("/System/Library/Keychains/SystemRootCertificates.keychain", &f);
    for (size_t i = 0; i + 4 < f.n;) {
        const u8* p = (const u8*)f.p + i;
        size_t len  = p[0] == 0x30 && p[1] == 0x82 ? ((size_t)p[2] << 8 | p[3]) + 4 : 0;
        bool whole  = len >= 256 && len <= f.n - i && p[4] == 0x30 && der(ud, str_n(f.p + i, len));
        i += whole ? len : 1;
    }
    buf_free(&f);
}

/**
 * Copy a string of CoreFoundation, or an empty one when it does not fit.
 * @param s (CFStringRef) or NULL
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool copy_text(CFStringRef s, char* out, size_t cap) {
    const bool ok = s && CFStringGetCString(s, out, (CFIndex)cap, kCFStringEncodingUTF8);
    if (!ok)
        *out = 0;
    return ok;
}

/**
 * Write the language that the user reads first, his region, the first day of his week and his kind
 * of clock as a tag of BCP 47.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void os_locale(char* out, size_t cap) {
    static const char* const days[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    char lang[40]                   = "en", form[80];
    CFArrayRef langs                = CFLocaleCopyPreferredLanguages();
    if (langs && CFArrayGetCount(langs))
        copy_text(CFArrayGetValueAtIndex(langs, 0), lang, sizeof lang);
    CFLocaleRef here  = CFLocaleCopyCurrent();
    CFCalendarRef cal = CFCalendarCopyCurrent();
    CFStringRef hours = CFDateFormatterCreateDateFormatFromTemplate(NULL, CFSTR("j"), 0, here);
    copy_text(hours, form, sizeof form);
    const CFIndex first = cal ? CFCalendarGetFirstWeekday(cal) : 0;
    snprintf(out, cap, "%s-u-fw-%s-hc-%s", *lang ? lang : "en",
             first >= 1 && first <= 7 ? days[first - 1] : "mon",
             strchr(form, 'h') || strchr(form, 'K') ? "h12" : "h23");
    if (langs)
        CFRelease(langs);
    if (hours)
        CFRelease(hours);
    if (cal)
        CFRelease(cal);
    CFRelease(here);
}

/**
 * Append the languages that the user reads.
 * @param out (Buf*) tags with commas between them
 * @return (void)
 */
void os_languages(Buf* out) {
    CFArrayRef langs = CFLocaleCopyPreferredLanguages();
    char tag[40];
    for (CFIndex i = 0; langs && i < CFArrayGetCount(langs); i++)
        if (copy_text(CFArrayGetValueAtIndex(langs, i), tag, sizeof tag))
            buf_printf(out, "%s%s", out->n ? "," : "", tag);
    if (langs)
        CFRelease(langs);
}

/**
 * Find the text segment of the program or library that has a literal.
 * @param literal (const char*)
 * @param from (const char**)
 * @param to (const char**)
 * @return (bool)
 */
bool os_constants(const char* literal, const char** from, const char** to) {
    Dl_info at;
    unsigned long n = 0;
    if (!dladdr(literal, &at) || !at.dli_fbase)
        return false;
    *from = (const char*)getsegmentdata(at.dli_fbase, "__TEXT", &n);
    *to   = *from + n;
    return *from && literal >= *from && literal < *to;
}

/**
 * Return a directory with fonts, or NULL after the last.
 * @param i (int)
 * @return (const char*)
 */
const char* os_font_dir(int i) {
    static const char* const dirs[] = {
        "/System/Library/Fonts", "/System/Library/Fonts/Supplemental",
        "/System/Library/PrivateFrameworks/FontServices.framework/Resources/Reserved"};
    return i >= 0 && i < (int)ARRAY_LEN(dirs) ? dirs[i] : NULL;
}

static const OsGenericFont generics[] = {
    {"serif",
     {"Times", "Hiragino Mincho ProN", "Songti SC", "Songti TC", "AppleMyungjo",
      "Times New Roman"}},
    {"sans-serif",
     {"Helvetica", "Hiragino Kaku Gothic ProN", "PingFang SC", "PingFang TC", "Apple SD Gothic Neo",
      "Kohinoor Devanagari"}},
    {"monospace", {"Menlo"}},
    {"cursive", {"Apple Chancery"}},
    {"fantasy", {"Papyrus"}},
    {"math", {"STIX Two Math"}},
    {"emoji", {"Apple Color Emoji"}},
    {"system-ui", {".SF NS"}},
    {"blinkmacsystemfont", {".SF NS"}},
    {"ui-monospace", {".SF NS Mono"}},
    {0},
};

static const OsScriptFont scripts[] = {
    {"Arab", {"Geeza Pro"}, {"Geeza Pro"}},
    {"Hebr", {"Times New Roman"}, {"Lucida Grande", "Arial Hebrew"}},
    {"Deva", {"ITF Devanagari", "Kohinoor Devanagari"}, {"Kohinoor Devanagari"}},
    {"Beng", {"Kohinoor Bangla"}, {"Kohinoor Bangla"}},
    {"Guru", {"MuktaMahee Regular", "Mukta Mahee"}, {"MuktaMahee Regular", "Mukta Mahee"}},
    {"Gujr", {"Kohinoor Gujarati"}, {"Kohinoor Gujarati"}},
    {"Orya", {"Oriya MN"}, {"Noto Sans Oriya"}},
    {"Taml", {"Tamil Sangam MN"}, {"Tamil Sangam MN"}},
    {"Telu", {"Kohinoor Telugu"}, {"Kohinoor Telugu"}},
    {"Knda", {"Kannada MN"}, {"Noto Sans Kannada"}},
    {"Mlym", {"Malayalam MN"}, {"Malayalam Sangam MN"}},
    {"Sinh", {"Sinhala MN"}, {"Sinhala Sangam MN"}},
    {"Thai", {"Thonburi"}, {"Thonburi"}},
    {"Laoo", {"Lao MN"}, {"Lao Sangam MN"}},
    {"Khmr", {"Khmer MN"}, {"Khmer Sangam MN"}},
    {"Mymr", {"Noto Serif Myanmar"}, {"Noto Sans Myanmar"}},
    {"Tibt", {"Kokonor"}, {"Kailasa"}},
    {"Ethi", {"Kefa III"}, {"Kefa III"}},
    {"Armn", {"Noto Sans Armenian"}, {"Noto Sans Armenian"}},
    {"Geor", {"Helvetica"}, {"Helvetica"}},
    {"Hani",
     {"Songti SC", "PingFang SC", "Hiragino Mincho ProN"},
     {"PingFang SC", "Hiragino Sans GB", "Hiragino Sans"}},
    {"Bopo", {"Songti SC", "PingFang SC"}, {"PingFang SC", "Hiragino Sans GB"}},
    {"Hira", {"Songti SC", "Hiragino Mincho ProN"}, {"Hiragino Sans"}},
    {"Kana", {"Songti SC", "Hiragino Mincho ProN"}, {"Hiragino Sans"}},
    {"Hang", {"AppleMyungjo", "Apple SD Gothic Neo"}, {"Apple SD Gothic Neo"}},
    {"Mong", {"Songti SC", "Noto Sans Mongolian"}, {"Noto Sans Mongolian"}},
    {"Cher", {"Galvji"}, {"Galvji"}},
    {"Cans", {"Euphemia UCAS"}, {"Euphemia UCAS"}},
    {"Yiii", {"Songti SC", "Noto Sans Yi"}, {"Noto Sans Yi"}},
    {"Brai", {"Apple Braille"}, {"Apple Braille"}},
    {"Latn", {"Times New Roman", "Lucida Grande"}, {"Lucida Grande", "Helvetica"}},
    {"Grek", {"Times New Roman", "Lucida Grande"}, {"Lucida Grande", "Helvetica"}},
    {"Cyrl", {"Times New Roman", "Lucida Grande"}, {"Lucida Grande", "Helvetica"}},
    {{0}, {0}, {0}},
};

const OsFonts os_fonts = {
    .generics      = generics,
    .scripts       = scripts,
    .standard      = {"Times", "Times New Roman", "Helvetica", "Arial", ".SF NS"},
    .symbols_serif = {"Times New Roman", "Lucida Grande", "", "Hiragino Mincho ProN", "Songti SC",
                      "Zapf Dingbats", "Menlo", "Apple Symbols", ".New York", "STIX Two Math"},
    .symbols_sans  = {"Lucida Grande", "", "Hiragino Sans", "PingFang SC", "Zapf Dingbats", "Menlo",
                      "Apple Symbols", ".New York", "STIX Two Math", ".SF NS"},
    .math          = "Apple Symbols",
    .emoji         = "Apple Color Emoji",
    .dingbats      = "Zapf Dingbats",
    .numbers       = {"Songti SC", "Hiragino Sans"},
    .cjk = {NULL, "Hiragino Kaku Gothic ProN", "PingFang SC", "PingFang TC", "Apple SD Gothic Neo",
            NULL},
};

/**
 * Tell whether a file may have holes: HFS+, FAT and disks on the network fill them with zeros.
 * @param fd (int)
 * @return (bool)
 */
bool os_can_leave_holes(int fd) {
    struct statfs s;
    return fstatfs(fd, &s) == 0 && !strcmp(s.f_fstypename, "apfs");
}

/**
 * Read a list of routes from the kernel.
 * @param flag (int) RTF_GATEWAY, or RTF_LLINFO for the hardware addresses of neighbours
 * @param out (Buf*)
 * @return (bool)
 */
static bool routes_read(int flag, Buf* out) {
    int mib[6] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, flag};
    size_t n   = 0;
    if (sysctl(mib, 6, NULL, &n, NULL, 0))
        return false;
    n += 4096;
    buf_reserve(out, n);
    if (sysctl(mib, 6, out->p, &n, NULL, 0))
        return false;
    out->n = n;
    return true;
}

/**
 * Take a route apart.
 * @param list (const Buf*)
 * @param at (size_t*) goes on to the next one
 * @param m (struct rt_msghdr*)
 * @param to (u32*) the address it leads to
 * @param by (struct sockaddr_storage*) its second address, the router or the hardware
 * @return (bool) false at the end
 */
static bool route_next(const Buf* list, size_t* at, struct rt_msghdr* m, u32* to,
                       struct sockaddr_storage* by) {
    struct sockaddr_in a = {0};
    memset(by, 0, sizeof *by);
    if (list->n - *at < sizeof *m)
        return false;
    memcpy(m, list->p + *at, sizeof *m);
    const size_t len = m->rtm_msglen;
    if (len < sizeof *m || len > list->n - *at)
        return false;
    const u8* p    = (const u8*)list->p + *at + sizeof *m;
    const size_t n = len - sizeof *m;
    *at += len;
    if ((m->rtm_addrs & (RTA_DST | RTA_GATEWAY)) != (RTA_DST | RTA_GATEWAY) || !n)
        return true;
    const size_t first = MAX((size_t)(p[0] + 3) & ~(size_t)3, (size_t)4);
    memcpy(&a, p, MIN(MIN((size_t)p[0], n), sizeof a));
    *to = a.sin_addr.s_addr;
    if (first < n)
        memcpy(by, p + first, MIN(MIN((size_t)p[first], n - first), sizeof *by));
    return true;
}

/**
 * Find the address that this computer has on an interface which reaches others by broadcast.
 * @param index (u32) of the interface
 * @param out (OsNear*) gets me, all and bits
 * @return (bool)
 */
static bool own_address(u32 index, OsNear* out) {
    struct ifaddrs* all = NULL;
    bool found          = false;
    if (getifaddrs(&all))
        return false;
    for (const struct ifaddrs* a = all; a && !found; a = a->ifa_next) {
        const u32 want = IFF_UP | IFF_RUNNING | IFF_BROADCAST;
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_broadaddr ||
            !a->ifa_netmask || (a->ifa_flags & want) != want ||
            if_nametoindex(a->ifa_name) != index)
            continue;
        memcpy(out->me.ip, &((const struct sockaddr_in*)(const void*)a->ifa_addr)->sin_addr, 4);
        memcpy(out->all.ip, &((const struct sockaddr_in*)(const void*)a->ifa_broadaddr)->sin_addr,
               4);
        const u32 mask =
            ntohl(((const struct sockaddr_in*)(const void*)a->ifa_netmask)->sin_addr.s_addr);
        out->bits = __builtin_popcount(mask);
        found     = true;
    }
    freeifaddrs(all);
    return found;
}

/**
 * Look up the hardware address of a router among the neighbours that the system knows.
 * @param out (OsNear*) with router; gets mac
 * @return (bool)
 */
static bool router_mac(OsNear* out) {
    Buf list = {0};
    struct rt_msghdr m;
    struct sockaddr_storage by;
    bool found = false;
    u32 to     = 0;
    if (routes_read(RTF_LLINFO, &list))
        for (size_t at = 0; !found && route_next(&list, &at, &m, &to, &by);) {
            const struct sockaddr_dl* l = (const struct sockaddr_dl*)&by;
            if (by.ss_family != AF_LINK || memcmp(&to, out->router.ip, 4) || l->sdl_alen != 6 ||
                l->sdl_nlen > 16)
                continue;
            memcpy(out->mac, LLADDR(l), 6);
            found = true;
        }
    buf_free(&list);
    return found;
}

/**
 * Tell which local network this computer is in, passing over a VPN.
 * @param out (OsNear*)
 * @return (bool)
 */
bool os_near(OsNear* out) {
    Buf list = {0};
    struct rt_msghdr m;
    struct sockaddr_storage by;
    bool found = false;
    u32 to     = 1;
    *out       = (OsNear){0};
    if (routes_read(RTF_GATEWAY, &list))
        for (size_t at = 0; !found && route_next(&list, &at, &m, &to, &by); to = 1) {
            if (to || by.ss_family != AF_INET || !own_address(m.rtm_index, out))
                continue;
            memcpy(out->router.ip, &((const struct sockaddr_in*)&by)->sin_addr, 4);
            found = router_mac(out);
        }
    buf_free(&list);
    return found;
}

const int os_wheel_step = 40;

const OsBrand os_brand = {"Macintosh; Intel Mac OS X 10_15_7",
                          "MacIntel",
                          "macOS",
                          "Show in Finder",
                          "in the keychain of this Mac",
                          "Touch ID or your Mac password",
                          false,
                          true,
                          "macos-" OS_MACHINE};
