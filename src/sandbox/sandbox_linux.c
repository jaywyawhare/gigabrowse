#if defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "internal.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/securebits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

enum { CHILD_FD = 3, STACK_BYTES = 64 << 10, IDS_BYTES = 64 };

typedef struct Launch {
    const char* program;
    int channel;
    int flags, refused;
    bool namespaces, done;
    pid_t pid;
    char uids[IDS_BYTES], gids[IDS_BYTES];
} Launch;

static pthread_mutex_t g_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_change = PTHREAD_COND_INITIALIZER;
static Launch* g_next;
static bool g_has_thread;

/**
 * Write a short text to a file of /proc; in the new process, so without the C library's state.
 * @param path (const char*)
 * @param text (const char*)
 * @return (bool)
 */
static bool put_text(const char* path, const char* text) {
    const int fd  = open(path, O_WRONLY | O_CLOEXEC);
    const bool ok = fd >= 0 && write(fd, text, strlen(text)) > 0;
    if (fd >= 0)
        close(fd);
    return ok;
}

/**
 * Close every descriptor from one on, at the latest when a program is started: that may be one of
 * them, see kept_linux.c.
 * @param first (int)
 * @return (bool)
 */
static bool close_from(int first) {
#ifdef __ANDROID__
    _Alignas(struct dirent64) char room[2048];
    long n;
    const int list = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    while ((n = syscall(SYS_getdents64, list, room, sizeof room)) > 0)
        for (long at = 0; at < n;) {
            const struct dirent64* d = (const struct dirent64*)(room + at);
            const int fd             = atoi(d->d_name);
            if (fd >= first && fd != list)
                syscall(SYS_close, fd);
            at += d->d_reclen;
        }
    return n == 0;
#else
    return !syscall(SYS_close_range, first, ~0u, 1u << 2) ||
           !syscall(SYS_close_range, first, ~0u, 0);
#endif
}

/**
 * Become the child's program. Runs in the memory of the browser, whose thread waits meanwhile.
 * @param arg (void*)
 * @return (int)
 */
static int launch(void* arg) {
    Launch* l = arg;
    sigset_t none;
    char zone[256];
    char* env[]    = {NULL, NULL};
    const char* tz = getenv("TZ");
    if (tz && strlen(tz) + 4 <= sizeof zone) {
        snprintf(zone, sizeof zone, "TZ=%s", tz);
        env[0] = zone;
    }
    if (l->namespaces) {
        if (put_text("/proc/self/setgroups", "deny") && put_text("/proc/self/uid_map", l->uids))
            put_text("/proc/self/gid_map", l->gids);
    }
    for (int i = 1; i < NSIG; i++)
        signal(i, SIG_DFL);
    setsid();
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    const int channel = fcntl(l->channel, F_DUPFD, 16);
    const int nothing = open("/dev/null", O_RDWR);
    for (int fd = 0; fd < CHILD_FD; fd++)
        dup2(nothing, fd);
    if (dup2(channel, CHILD_FD) != CHILD_FD || !close_from(CHILD_FD + 1))
        _exit(1);
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    execve(l->program, (char* const[]){(char*)l->program, "--sandbox-child", NULL}, env);
    l->refused = errno;
    _exit(1);
}

/**
 * Make the process, in new namespaces if the system lets us. Without one for mounts where a held
 * program cannot be run from there: AppArmor then loses its path and refuses, and mounts as well.
 * @param l (Launch*)
 * @param stack (u8*)
 * @return (void)
 */
static void make_process(Launch* l, u8* stack) {
    const int borrow = CLONE_VM | CLONE_VFORK | SIGCHLD;
    l->namespaces    = true;
    l->pid           = clone(launch, stack + STACK_BYTES, borrow | l->flags, l);
    if (l->pid < 0) {
        l->namespaces = false;
        l->pid        = clone(launch, stack + STACK_BYTES, borrow, l);
    } else if (l->refused == EACCES) {
        waitpid(l->pid, NULL, 0);
        l->pid = clone(launch, stack + STACK_BYTES, borrow | (l->flags & ~CLONE_NEWNS), l);
    }
}

/**
 * Thread that starts every child and never ends: the system kills a child with the thread that
 * made it, which is what we want for the browser and nothing less.
 * @param arg (void*)
 * @return (void*)
 */
static void* starter(void* arg) {
    pthread_mutex_lock(&g_lock);
    for (;;) {
        while (!g_next || g_next->done)
            pthread_cond_wait(&g_change, &g_lock);
        make_process(g_next, arg);
        g_next->done = true;
        pthread_cond_broadcast(&g_change);
    }
}

/**
 * Make sure of the thread above, which takes no signals. Called with the lock held.
 * @return (bool)
 */
static bool have_starter(void) {
    sigset_t all, before;
    pthread_t t;
    if (g_has_thread)
        return true;
    u8* stack = mmap(NULL, STACK_BYTES, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (stack == MAP_FAILED)
        return false;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);
    g_has_thread = !pthread_create(&t, NULL, starter, stack);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (g_has_thread)
        pthread_detach(t);
    else
        munmap(stack, STACK_BYTES);
    return g_has_thread;
}

/**
 * Start a child.
 * @param p (SbProcess*)
 * @param program (const char*)
 * @param child_end (IpcHandle)
 * @return (bool)
 */
bool sb_sys_start(SbProcess* p, const char* program, IpcHandle child_end) {
    Launch l = {.program = program,
                .channel = (int)child_end,
                .flags = CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNS | CLONE_NEWIPC | CLONE_NEWUTS |
                         CLONE_NEWCGROUP | (p->kind == SB_NETWORK ? 0 : CLONE_NEWNET)};
    snprintf(l.uids, sizeof l.uids, "0 %u 1", (unsigned)geteuid());
    snprintf(l.gids, sizeof l.gids, "0 %u 1", (unsigned)getegid());
    pthread_mutex_lock(&g_lock);
    while (g_next)
        pthread_cond_wait(&g_change, &g_lock);
    if (have_starter()) {
        g_next = &l;
        pthread_cond_broadcast(&g_change);
        while (!l.done)
            pthread_cond_wait(&g_change, &g_lock);
        g_next = NULL;
        pthread_cond_broadcast(&g_change);
    }
    pthread_mutex_unlock(&g_lock);
    close((int)child_end);
    p->pid = l.pid;
    return p->pid > 0;
}

/**
 * Nothing has to be made ahead of time.
 * @param kind (SbKind)
 * @param store (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool sb_sys_policy(SbKind kind, Str store, Buf* out) { return true; }

/**
 * Return the descriptor of the channel in a child.
 * @param argument (const char*)
 * @return (IpcHandle)
 */
IpcHandle sb_sys_child_end(const char* argument) {
    return strcmp(argument, "--sandbox-child") ? IPC_NO_HANDLE : CHILD_FD;
}

typedef enum Check {
    ANY,
    NEVER,
    NOT_THERE,
    BY_OPENING,
    OPEN,
    OPEN_AT,
    NO_CODE,
    NO_LIVE_CODE,
    THREAD,
    OWN_PROCESS,
    INTERNET,
    PLAIN_FCNTL,
    NAME_A_THREAD,
} Check;

typedef struct Call {
    int number;
    Check check;
} Call;

#define THREAD_FLAGS                                                                               \
    (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM |            \
     CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID)

static const Call calls_base[] = {
    {SYS_read, ANY},
    {SYS_write, ANY},
    {SYS_recvmsg, ANY},
    {SYS_sendmsg, ANY},
    {SYS_ppoll, ANY},
    {SYS_close, ANY},
    {SYS_munmap, ANY},
    {SYS_mremap, ANY},
    {SYS_madvise, ANY},
    {SYS_brk, ANY},
    {SYS_futex, ANY},
    {SYS_getrandom, ANY},
    {SYS_clock_gettime, ANY},
    {SYS_exit, ANY},
    {SYS_exit_group, ANY},
    {SYS_sched_yield, ANY},
    {SYS_rt_sigreturn, ANY},
    {SYS_restart_syscall, ANY},
#ifdef SYS_poll
    {SYS_poll, ANY},
#endif
#ifdef __ANDROID__
    {SYS_prctl, NAME_A_THREAD},
#endif
};

static const Call calls_no_code[] = {{SYS_mmap, NO_CODE}, {SYS_mprotect, NO_CODE}};
static const Call calls_jit[]     = {{SYS_mmap, NO_LIVE_CODE}, {SYS_mprotect, NO_LIVE_CODE}};

static const Call calls_threads[] = {
#ifdef __ANDROID__
    {SYS_set_tid_address, ANY},
#endif
    {SYS_clone, THREAD},        {SYS_clone3, NEVER},
    {SYS_set_robust_list, ANY}, {SYS_rseq, ANY},
    {SYS_rt_sigprocmask, ANY},  {SYS_rt_sigaction, ANY},
    {SYS_sigaltstack, ANY},     {SYS_gettid, ANY},
    {SYS_getpid, ANY},          {SYS_tgkill, OWN_PROCESS},
    {SYS_clock_nanosleep, ANY}, {SYS_nanosleep, ANY},
    {SYS_clock_getres, ANY},    {SYS_sched_getaffinity, ANY},
    {SYS_prctl, NAME_A_THREAD}, {SYS_pipe2, ANY},
    {SYS_eventfd2, ANY},        {SYS_epoll_create1, ANY},
    {SYS_epoll_ctl, ANY},       {SYS_epoll_pwait, ANY},
    {SYS_fcntl, PLAIN_FCNTL},   {SYS_getrusage, ANY},
#ifdef SYS_epoll_wait
    {SYS_epoll_wait, ANY},
#endif
};

static const Call calls_open[] = {
    {SYS_readlinkat, NOT_THERE},
    {SYS_openat, OPEN_AT},
#ifdef SYS_readlink
    {SYS_readlink, NOT_THERE},
#endif
#ifdef SYS_open
    {SYS_open, OPEN},
#endif
};

static const Call calls_phone[] = {{SYS_getpid, ANY}};

static const Call calls_gpu[] = {{SYS_ioctl, ANY},      {SYS_fcntl, ANY}, {SYS_fstat, ANY},
                                 {SYS_lseek, ANY},      {SYS_uname, ANY},
#ifdef SYS_newfstatat
                                 {SYS_newfstatat, ANY},
#endif
#ifdef SYS_poll
                                 {SYS_poll, ANY},
#endif
                                 {SYS_getdents64, ANY}};

static const Call calls_vulkan[] = {
    {SYS_ioctl, ANY}, {SYS_openat, NOT_THERE}, {SYS_setpriority, NEVER}};

static const Call calls_network[] = {
    {SYS_socket, INTERNET},
    {SYS_connect, ANY},
    {SYS_getsockname, ANY},
    {SYS_getpeername, ANY},
    {SYS_getsockopt, ANY},
    {SYS_setsockopt, ANY},
    {SYS_shutdown, ANY},
    {SYS_sendto, ANY},
    {SYS_recvfrom, ANY},
    {SYS_sendmmsg, ANY},
    {SYS_recvmmsg, ANY},
    {SYS_bind, NEVER},
    {SYS_listen, NEVER},
    {SYS_accept4, NEVER},
    {SYS_ioctl, NEVER},
    {SYS_openat, OPEN_AT},
    {SYS_newfstatat, BY_OPENING},
    {SYS_fstat, ANY},
    {SYS_statx, NOT_THERE},
    {SYS_lseek, ANY},
    {SYS_pread64, ANY},
    {SYS_pwrite64, ANY},
    {SYS_ftruncate, ANY},
    {SYS_fsync, ANY},
    {SYS_fdatasync, ANY},
    {SYS_renameat2, ANY},
    {SYS_unlinkat, ANY},
    {SYS_mkdirat, ANY},
    {SYS_getdents64, ANY},
    {SYS_faccessat, NOT_THERE},
    {SYS_faccessat2, NOT_THERE},
    {SYS_readlinkat, NOT_THERE},
    {SYS_getuid, ANY},
    {SYS_geteuid, ANY},
    {SYS_getgid, ANY},
    {SYS_getegid, ANY},
    {SYS_uname, ANY},
    {SYS_umask, ANY},
    {SYS_socketpair, NEVER},
    {SYS_getcwd, ANY},
    {SYS_getrlimit, ANY},
    {SYS_prlimit64, NEVER},
#ifdef SYS_renameat
    {SYS_renameat, ANY},
#endif
#ifdef SYS_open
    {SYS_open, OPEN},
    {SYS_stat, NOT_THERE},
    {SYS_lstat, NOT_THERE},
    {SYS_access, NOT_THERE},
    {SYS_rename, ANY},
    {SYS_unlink, ANY},
    {SYS_mkdir, ANY},
    {SYS_rmdir, ANY},
    {SYS_readlink, NOT_THERE},
#endif
};

typedef struct CallList {
    const Call* calls;
    size_t n;
} CallList;

#define LIST(a) {a, ARRAY_LEN(a)}

static const CallList kind_calls[SB_KINDS][4] = {
    [SB_DECODER]  = {LIST(calls_base), LIST(calls_no_code)},
    [SB_RENDERER] = {LIST(calls_base), LIST(calls_no_code), LIST(calls_threads), LIST(calls_open)},
    [SB_RENDERER_JIT] = {LIST(calls_base), LIST(calls_jit), LIST(calls_threads), LIST(calls_open)},
    [SB_NETWORK]      = {LIST(calls_base), LIST(calls_no_code), LIST(calls_threads),
                         LIST(calls_network)},
    [SB_MEDIA]        = {LIST(calls_base), LIST(calls_no_code)},
    [SB_PDF]          = {LIST(calls_base), LIST(calls_no_code), LIST(calls_threads)},
    [SB_GPU]    = {LIST(calls_base), LIST(calls_no_code), LIST(calls_threads), LIST(calls_gpu)},
    [SB_WEBGPU] = {LIST(calls_base), LIST(calls_no_code), LIST(calls_threads), LIST(calls_vulkan)},
    [SB_VIDEO]  = {LIST(calls_base), LIST(calls_no_code)},
    [SB_PHONE]  = {LIST(calls_base), LIST(calls_no_code), LIST(calls_phone)},
    [SB_PAC]    = {LIST(calls_base), LIST(calls_no_code), LIST(calls_threads)},
};

#if defined(__aarch64__)
#define THIS_ARCH AUDIT_ARCH_AARCH64
#define ARGUMENT(c, i) (c)->uc_mcontext.regs[i]
#define RESULT(c) (c)->uc_mcontext.regs[0]
#elif defined(__x86_64__)
#define THIS_ARCH AUDIT_ARCH_X86_64
#define ARGUMENT(c, i) (c)->uc_mcontext.gregs[(const int[]){REG_RDI, REG_RSI, REG_RDX, REG_R10}[i]]
#define RESULT(c) (c)->uc_mcontext.gregs[REG_RAX]
#else
#error "no list of system calls for this processor"
#endif

/**
 * fstat without the C library: older ones make newfstatat of it, which would end us in the handler.
 * @param fd (int)
 * @param to (struct stat*)
 * @return (long) 0, or -1 with errno
 */
static long look_at(int fd, struct stat* to) { return syscall(SYS_fstat, fd, to); }

/**
 * Answer a call of newfstatat that the filter stopped, by opening the file: that asks Landlock.
 * @param sig (int)
 * @param info (siginfo_t*)
 * @param context (void*) where the call's arguments are and its result goes
 * @return (void)
 */
static void answer_stat(int sig, siginfo_t* info, void* context) {
    ucontext_t* c = context;
    if (info->si_syscall != SYS_newfstatat)
        _exit(128 + sig);
    const int before = errno;
    const int dir    = (int)ARGUMENT(c, 0);
    const char* path = (const char*)ARGUMENT(c, 1);
    struct stat* to  = (struct stat*)ARGUMENT(c, 2);
    const int flags  = (int)ARGUMENT(c, 3);
    long result;
    if (path && *path) {
        const int no_link = flags & AT_SYMLINK_NOFOLLOW ? O_NOFOLLOW : 0;
        const int fd      = openat(dir, path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | no_link);
        result            = fd < 0 || look_at(fd, to) ? -errno : 0;
        if (fd >= 0)
            close(fd);
    } else {
        result = flags & AT_EMPTY_PATH && !look_at(dir, to) ? 0 : -EBADF;
    }
    RESULT(c) = (u64)result;
    errno     = before;
}

typedef VEC(struct sock_filter) Filter;

/**
 * Add one instruction.
 * @param f (Filter*)
 * @param code (u16)
 * @param k (u32)
 * @param yes (u8)
 * @param no (u8)
 * @return (void)
 */
static void add(Filter* f, u16 code, u32 k, u8 yes, u8 no) {
    vec_push(f, (struct sock_filter){.code = code, .k = k, .jt = yes, .jf = no});
}

/**
 * Add an instruction that ends the filter with a decision.
 * @param f (Filter*)
 * @param action (u32)
 * @return (void)
 */
static void decide(Filter* f, u32 action) { add(f, BPF_RET | BPF_K, action, 0, 0); }

/**
 * Load an argument of the call, and end the process when it does not fit into 32 bits.
 * @param f (Filter*)
 * @param i (int)
 * @return (void)
 */
static void load_argument(Filter* f, int i) {
    const u32 at = (u32)offsetof(struct seccomp_data, args) + (u32)i * 8;
    add(f, BPF_LD | BPF_W | BPF_ABS, at + 4, 0, 0);
    add(f, BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0);
    decide(f, SECCOMP_RET_KILL_PROCESS);
    add(f, BPF_LD | BPF_W | BPF_ABS, at, 0, 0);
}

/**
 * Allow the call when argument i is one of the values, else decide otherwise.
 * @param f (Filter*)
 * @param i (int)
 * @param values (const u32*)
 * @param n (int)
 * @param otherwise (u32)
 * @return (void)
 */
static void argument_among(Filter* f, int i, const u32* values, int n, u32 otherwise) {
    load_argument(f, i);
    for (int k = 0; k < n; k++)
        add(f, BPF_JMP | BPF_JEQ | BPF_K, values[k], (u8)(n - k), 0);
    decide(f, otherwise);
    decide(f, SECCOMP_RET_ALLOW);
}

/**
 * Allow the opening of a file unless it is only for a name.
 * @param f (Filter*)
 * @param i (int) the argument with the flags
 * @return (void)
 */
static void refuse_names(Filter* f, int i) {
    load_argument(f, i);
    add(f, BPF_JMP | BPF_JSET | BPF_K, O_PATH, 0, 1);
    decide(f, SECCOMP_RET_ERRNO | EPERM);
    decide(f, SECCOMP_RET_ALLOW);
}

/**
 * Add the decision for one call, which the filter has already recognized.
 * @param f (Filter*)
 * @param check (Check)
 * @return (void)
 */
static void add_check(Filter* f, Check check) {
    static const u32 flags[] = {F_GETFD, F_SETFD, F_GETFL, F_SETFL, F_DUPFD_CLOEXEC};
    const u32 refused        = SECCOMP_RET_ERRNO | EPERM;
    switch (check) {
    case ANY:
        decide(f, SECCOMP_RET_ALLOW);
        break;
    case NEVER:
        decide(f, SECCOMP_RET_ERRNO | ENOSYS);
        break;
    case NOT_THERE:
        decide(f, SECCOMP_RET_ERRNO | ENOENT);
        break;
    case BY_OPENING:
        decide(f, SECCOMP_RET_TRAP);
        break;
    case OPEN:
    case OPEN_AT:
        refuse_names(f, check == OPEN ? 1 : 2);
        break;
    case NO_CODE:
        load_argument(f, 2);
        add(f, BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 0, 1);
        decide(f, SECCOMP_RET_KILL_PROCESS);
        decide(f, SECCOMP_RET_ALLOW);
        break;
    case NO_LIVE_CODE:
        load_argument(f, 2);
        add(f, BPF_ALU | BPF_AND | BPF_K, PROT_WRITE | PROT_EXEC, 0, 0);
        add(f, BPF_JMP | BPF_JEQ | BPF_K, PROT_WRITE | PROT_EXEC, 0, 1);
        decide(f, SECCOMP_RET_KILL_PROCESS);
        decide(f, SECCOMP_RET_ALLOW);
        break;
    case THREAD:
        argument_among(f, 0, (const u32[]){THREAD_FLAGS}, 1, SECCOMP_RET_KILL_PROCESS);
        break;
    case OWN_PROCESS:
        argument_among(f, 0, (const u32[]){(u32)getpid()}, 1, SECCOMP_RET_KILL_PROCESS);
        break;
    case INTERNET:
#ifdef __ANDROID__
        argument_among(f, 0, (const u32[]){AF_INET, AF_INET6, AF_UNIX}, 3, refused);
#else
        argument_among(f, 0, (const u32[]){AF_INET, AF_INET6}, 2, refused);
#endif
        break;
    case PLAIN_FCNTL:
        argument_among(f, 1, flags, ARRAY_LEN(flags), refused);
        break;
    case NAME_A_THREAD:
        argument_among(f, 0, (const u32[]){PR_SET_NAME}, 1, refused);
        break;
    }
}

/**
 * Install the filter for a kind on all threads.
 * @param kind (SbKind)
 * @return (bool)
 */
static bool limit_calls(SbKind kind) {
    Filter f = {0};
    add(&f, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch), 0, 0);
    add(&f, BPF_JMP | BPF_JEQ | BPF_K, THIS_ARCH, 1, 0);
    decide(&f, SECCOMP_RET_KILL_PROCESS);
    add(&f, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr), 0, 0);
    for (size_t i = 0; i < ARRAY_LEN(kind_calls[0]) && kind_calls[kind][i].calls; i++)
        for (size_t k = 0; k < kind_calls[kind][i].n; k++) {
            const Call* c   = &kind_calls[kind][i].calls[k];
            const size_t at = f.n;
            add(&f, BPF_JMP | BPF_JEQ | BPF_K, (u32)c->number, 0, 0);
            add_check(&f, c->check);
            f.p[at].jf = (u8)(f.n - at - 1);
        }
    decide(&f, SECCOMP_RET_KILL_PROCESS);
    struct sigaction stopped = {.sa_sigaction = answer_stat, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaction(SIGSYS, &stopped, NULL);
    const struct sock_fprog program = {.len = (unsigned short)f.n, .filter = f.p};
    const bool ok =
        !syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &program);
    return ok;
}

static const char* const network_files[] = {"/etc/resolv.conf",
                                            "/etc/hosts",
                                            "/etc/nsswitch.conf",
                                            "/etc/host.conf",
                                            "/etc/gai.conf",
                                            "/etc/services",
                                            "/etc/ssl",
                                            "/etc/pki",
                                            "/etc/ca-certificates",
                                            "/run/systemd/resolve",
                                            "/usr/share/ca-certificates",
                                            "/var/lib/ca-certificates",
#ifdef __ANDROID__
                                            "/system/etc/hosts",
                                            "/system/etc/security/cacerts",
                                            "/apex/com.android.conscrypt/cacerts",
                                            "/dev/socket/dnsproxyd"
#endif
};

/**
 * Add what a file says to a number, without its comments.
 * @param path (const char*)
 * @param sum (u64)
 * @return (u64)
 */
static u64 add_lines(const char* path, u64 sum) {
    Buf text = {0};
    file_read(path, &text);
    for (Str left = buf_str(&text), line; left.n;) {
        const char* end = memchr(left.p, '\n', left.n);
        line            = str_n(left.p, end ? (size_t)(end - left.p) : left.n);
        left            = str_sub(left, MIN(line.n + 1, left.n), left.n);
        if (line.n && line.p[0] != '#' && line.p[0] != ';')
            sum = sum * 31 + str_hash(line);
    }
    buf_free(&text);
    return sum;
}

const bool sb_sys_may_fail   = true;
const bool sb_sys_finds_less = true;

/**
 * Return a number that changes with the files that say how names are looked up.
 * @return (u64)
 */
u64 sb_sys_settings(void) {
    static const char* const files[] = {"/etc/hosts", "/etc/nsswitch.conf", "/etc/host.conf",
                                        "/etc/gai.conf"};
    u64 sum                          = add_lines("/etc/resolv.conf", 1);
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        struct stat st;
        if (stat(files[i], &st))
            memset(&st, 0, sizeof st);
        const u64 parts[] = {(u64)st.st_ino, (u64)st.st_size, (u64)st.st_mtim.tv_sec,
                             (u64)st.st_mtim.tv_nsec};
        for (size_t k = 0; k < ARRAY_LEN(parts); k++)
            sum = sum * 31 + parts[k];
    }
    return sum;
}

typedef struct LandlockRules {
    u64 files, ports, scopes;
} LandlockRules;

typedef struct LandlockPath {
    u64 allowed;
    i32 parent;
} __attribute__((packed)) LandlockPath;

enum {
    LANDLOCK_WRITE_FILE = 1 << 1,
    LANDLOCK_READ_FILE  = 1 << 2,
    LANDLOCK_READ_DIR   = 1 << 3,

    LANDLOCK_KEEP    = 1 << 1 | 1 << 2 | 1 << 3 | 1 << 4 | 1 << 5 | 1 << 7 | 1 << 8 | 1 << 14,
    LANDLOCK_BIND    = 1 << 0,
    LANDLOCK_CONNECT = 1 << 1,
    LANDLOCK_SCOPES  = 1 << 0 | 1 << 1
};

/**
 * Allow a path in a set of rules; one that does not exist needs no rule.
 * @param rules (int)
 * @param path (const char*)
 * @param allowed (u64)
 * @return (void)
 */
static void allow_path(int rules, const char* path, u64 allowed) {
    struct stat st;
    LandlockPath r = {.allowed = allowed, .parent = open(path, O_PATH | O_CLOEXEC)};
    if (r.parent < 0)
        return;
    if (!fstat(r.parent, &st)) {
        if (S_ISDIR(st.st_mode))
            r.allowed |= LANDLOCK_READ_DIR;
        else if (S_ISSOCK(st.st_mode))
            r.allowed |= LANDLOCK_WRITE_FILE;
    }
    syscall(SYS_landlock_add_rule, rules, 1, &r, 0);
    close(r.parent);
}

#ifdef __ANDROID__
/**
 * Take SIGSYS so a blocked Landlock call fails instead of ending the child.
 * @param sig (int)
 * @return (void)
 */
static void leave_sys(int sig) { (void)sig; }
#endif

/**
 * Return the version of Landlock, on Android too where its call may be stopped.
 * @return (long) below 1: there is none
 */
static long landlock_version(void) {
#ifdef __ANDROID__
    struct sigaction before;
    const struct sigaction held = {.sa_handler = leave_sys};
    sigaction(SIGSYS, &held, &before);
#endif
    const long version = syscall(SYS_landlock_create_ruleset, NULL, 0, 1);
#ifdef __ANDROID__
    sigaction(SIGSYS, &before, NULL);
#endif
    return version;
}

/**
 * Forbid all files, but for the network process those it needs, and all listening and connecting
 * that the kernel can forbid.
 * @param kind (SbKind)
 * @param store (Str)
 * @return (bool)
 */
static bool limit_files(SbKind kind, Str store) {
    static const u64 file_rights[] = {0, 13, 14, 15, 15, 16};
    const long version             = landlock_version();
    if (version < 1)
        return false;
    const u64 rights    = (1ull << file_rights[MIN(version, 5)]) - 1;
    LandlockRules rules = {.files  = rights,
                           .ports  = version < 4          ? 0
                                     : kind == SB_NETWORK ? LANDLOCK_BIND
                                                          : LANDLOCK_BIND | LANDLOCK_CONNECT,
                           .scopes = version < 6 ? 0 : LANDLOCK_SCOPES};
    const size_t size   = version < 4 ? 8 : version < 6 ? 16 : 24;
#ifdef __ANDROID__
    struct sigaction before;
    const struct sigaction held = {.sa_handler = leave_sys};
    sigaction(SIGSYS, &held, &before);
#endif
    const int fd = (int)syscall(SYS_landlock_create_ruleset, &rules, size, 0);
    if (fd < 0) {
#ifdef __ANDROID__
        sigaction(SIGSYS, &before, NULL);
#endif
        return false;
    }
    for (size_t i = 0; kind == SB_NETWORK && i < ARRAY_LEN(network_files); i++)
        allow_path(fd, network_files[i], LANDLOCK_READ_FILE);
    if (store.n) {
        char* z = str_dupz(store);
        allow_path(fd, z, LANDLOCK_KEEP & rights);
        free(z);
    }
    const bool ok = !syscall(SYS_landlock_restrict_self, fd, 0);
    close(fd);
#ifdef __ANDROID__
    sigaction(SIGSYS, &before, NULL);
#endif
    return ok;
}

#define NEW_ROOT "/proc"

enum { MOUNT_FLAGS = MS_NOSUID | MS_NODEV | MS_NOEXEC };

/**
 * Show a file or folder at the same place of the new root; nothing when it does not exist.
 * @param path (const char*)
 * @param read_only (bool)
 * @return (bool)
 */
static bool show(const char* path, bool read_only) {
    char to[4200];
    struct stat st;
    if (stat(path, &st))
        return true;
    snprintf(to, sizeof to, NEW_ROOT "%s", path);
    for (char* at = to + sizeof NEW_ROOT; (at = strchr(at, '/')); *at++ = '/') {
        *at = 0;
        mkdir(to, 0700);
    }
    if (S_ISDIR(st.st_mode))
        mkdir(to, 0700);
    else
        close(open(to, O_WRONLY | O_CREAT | O_CLOEXEC, 0600));
    return !mount(path, to, NULL, MS_BIND | MS_REC, NULL) &&
           !mount(NULL, to, NULL, MS_REMOUNT | MS_BIND | MOUNT_FLAGS | (read_only ? MS_RDONLY : 0),
                  NULL);
}

/**
 * Leave the file system for one that is empty and cannot be written, but for what the network
 * process needs.
 * @param kind (SbKind)
 * @param store (Str)
 * @return (bool)
 */
static bool leave_files(SbKind kind, Str store) {
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) ||
        mount("nothing", NEW_ROOT, "tmpfs", MOUNT_FLAGS, "size=256k,mode=700"))
        return false;
    for (size_t i = 0; kind == SB_NETWORK && i < ARRAY_LEN(network_files); i++)
        if (!show(network_files[i], true))
            return false;
    if (store.n) {
        char* z       = str_dupz(store);
        const bool ok = show(z, false);
        free(z);
        if (!ok)
            return false;
    }
    return !chmod(NEW_ROOT, 0100) && !chdir(NEW_ROOT) && !syscall(SYS_pivot_root, ".", ".") &&
           !umount2(".", MNT_DETACH) && !chdir("/") &&
           !mount(NULL, "/", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | MOUNT_FLAGS, NULL);
}

/**
 * Give up every capability and the ways to get one back.
 * @return (bool)
 */
static bool drop_privileges(void) {
    struct __user_cap_header_struct h = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct none[2];
    memset(none, 0, sizeof none);
    for (int cap = 0; cap < 64; cap++)
        prctl(PR_CAPBSET_DROP, cap, 0, 0, 0);
    prctl(PR_SET_SECUREBITS, SECURE_ALL_BITS | SECURE_ALL_LOCKS, 0, 0, 0);
    prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
    return !syscall(SYS_capset, &h, none) && !prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) &&
           !prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
}

/**
 * Give up for good what limits can take.
 * @param kind (SbKind)
 * @param writes (bool) it has a directory
 * @return (bool)
 */
static bool set_limits(SbKind kind, bool writes) {
    const SbLimits* l = &sandbox_limits[kind];
#if __has_feature(address_sanitizer)
    const rlim_t data = RLIM_INFINITY;
#else
    const rlim_t data = l->memory;
#endif
    const struct {
        int what;
        rlim_t most;
    } rows[] = {{RLIMIT_CORE, 0},
                {RLIMIT_FSIZE, writes ? 1ull << 30 : 0},
                {RLIMIT_NOFILE, l->open_handles},
                {RLIMIT_MEMLOCK, 0},
                {RLIMIT_MSGQUEUE, 0},
                {RLIMIT_DATA, data},
                {RLIMIT_CPU, l->cpu_seconds ? l->cpu_seconds : RLIM_INFINITY}};

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        if (setrlimit(rows[i].what, &(struct rlimit){rows[i].most, rows[i].most}))
            return false;
    return true;
}

/**
 * Tell whether a kind of child is held by the limits on its calls alone.
 * @param kind (SbKind)
 * @return (bool)
 */
static bool does_without(SbKind kind) {
#ifdef __ANDROID__
    return kind != SB_NETWORK || landlock_version() < 1;
#else
    return false;
#endif
}

/**
 * Keep the compiler off in a child that may not make executable memory.
 * @param kind (SbKind)
 * @return (void)
 */
void sb_sys_before(SbKind kind) {
    if (kind != SB_RENDERER_JIT)
        setenv("JS_JIT", "0", 1);
}

/**
 * Enter the sandbox.
 * @param e (const SbEnter*)
 * @param layers (u32*)
 * @return (bool)
 */
bool sb_sys_enter(const SbEnter* e, u32* layers) {
    const SbKind kind = (SbKind)e->kind;
    if (chdir("/") || !set_limits(kind, e->store.n > 0))
        return false;
    const bool apart = getpid() == 1;
    const bool empty = apart && leave_files(kind, e->store);
    if (!drop_privileges())
        return false;
    const bool held = !does_without(kind) && limit_files(kind, e->store);
    if ((!empty && !held && !does_without(kind)) || !limit_calls(kind))
        return false;
    *layers = SB_LAYER_SYSCALLS | SB_LAYER_NO_PRIVILEGES | (apart ? SB_LAYER_NAMESPACES : 0) |
              (empty ? SB_LAYER_NO_FILES : 0) | (held ? SB_LAYER_LANDLOCK : 0) |
              (kind == SB_RENDERER_JIT ? 0 : SB_LAYER_NO_NEW_CODE);
    return true;
}

/**
 * Return the layers a child has to have, beside an empty file system or Landlock.
 * @param kind (SbKind)
 * @return (u32)
 */
u32 sb_sys_required(SbKind kind) { return SB_LAYER_SYSCALLS | SB_LAYER_NO_PRIVILEGES; }

/**
 * Return the memory of a child that it does not share.
 * @param p (const SbProcess*)
 * @return (u64)
 */
u64 sb_sys_footprint(const SbProcess* p) {
    char path[64];
    Buf text = {0};
    unsigned long all, resident = 0, shared = 0;
    snprintf(path, sizeof path, "/proc/%lld/statm", (long long)p->pid);
    if (file_read(path, &text)) {
        buf_putc(&text, 0);
        if (sscanf(text.p, "%lu %lu %lu", &all, &resident, &shared) != 3)
            resident = shared = 0;
    }
    buf_free(&text);
    return (u64)(resident - shared) * (u64)sysconf(_SC_PAGESIZE);
}

/**
 * Write the path of this program.
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
bool sb_sys_self(char* out, size_t cap) {
    const ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n > 0)
        out[n] = 0;
    return n > 0;
}
#endif
