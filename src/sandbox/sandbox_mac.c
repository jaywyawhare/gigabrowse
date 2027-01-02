#if defined(__APPLE__)
#include "internal.h"
#include "os.h"
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct SandboxProfile {
    char* builtin;
    const void* data;
    size_t size;
} SandboxProfile;

void* sandbox_create_params(void);
int sandbox_set_param(void* params, const char* key, const char* value);
void sandbox_free_params(void* params);
SandboxProfile* sandbox_compile_string(const char* text, void* params, char** error);
void sandbox_free_profile(SandboxProfile* p);
void sandbox_free_error(char* error);
int sandbox_apply(SandboxProfile* p);
int csops(pid_t pid, unsigned int op, void* out, size_t n);

enum {
    CHILD_FD         = 3,
    SIGNING_STATUS   = 0,
    HARDENED_RUNTIME = 0x10000,
};

static const char rules_base[] = "(version 1)\n(deny default (with no-log))\n";

static const char* const open_by_default[] = {"consume-extension",
                                              "darwin-notification-post",
                                              "dynamic-code-generation",
                                              "exception-entitlement",
                                              "file-clone",
                                              "file-graft",
                                              "file-link",
                                              "file-lock",
                                              "file-map-executable",
                                              "file-read-metadata",
                                              "file-test-existence",
                                              "file-ungraft",
                                              "fs-quota*",
                                              "fs-snapshot-mount",
                                              "iokit-get-properties",
                                              "iokit-open-service",
                                              "mach-bootstrap",
                                              "mach-cross-domain-lookup",
                                              "mach-derive-port",
                                              "mach-task-exception-port-set",
                                              "mach-task-name",
                                              "mach-task-special-port*",
                                              "necp-client-open",
                                              "nvram*",
                                              "process-codesigning",
                                              "process-info*",
                                              "process-info-codesignature",
                                              "process-info-sandbox-container",
                                              "process-iopolicy*",
                                              "sandbox-check",
                                              "signal",
                                              "socket-ioctl",
                                              "socket-option-get",
                                              "socket-option-set",
                                              "system-fcntl",
                                              "system-mac-syscall",
                                              "system-memorystatus-control",
                                              "system-necp-client-action",
                                              "system-privilege"};

static const char rules_end[]    = "(deny syscall-unix (with send-signal SIGKILL))\n"
                                   "(deny syscall-mach (with send-signal SIGKILL))\n"
                                   "(deny syscall-mig (with send-signal SIGKILL))\n";
static const char rules_refuse[] = "(deny syscall-unix)\n(deny syscall-mach)\n(deny syscall-mig)\n";

static const char rules_calls[] =
    "(allow syscall-unix (syscall-number\n"
    "  SYS_read SYS_read_nocancel SYS_write SYS_write_nocancel SYS_close SYS_close_nocancel\n"
    "  SYS_recvmsg SYS_recvmsg_nocancel SYS_sendmsg SYS_sendmsg_nocancel SYS_poll\n"
    "  SYS_poll_nocancel SYS_mmap SYS_munmap SYS_mprotect SYS_madvise SYS_exit\n"
    "  SYS_getentropy SYS_gettimeofday SYS_thread_selfid SYS_ulock_wait SYS_ulock_wait2\n"
    "  SYS_ulock_wake SYS___pthread_canceled))\n"
    "(allow syscall-mach (machtrap-number\n"
    "  MSC__kernelrpc_mach_vm_allocate_trap MSC__kernelrpc_mach_vm_deallocate_trap\n"
    "  MSC__kernelrpc_mach_vm_map_trap MSC__kernelrpc_mach_vm_protect_trap\n"
    "  MSC__kernelrpc_mach_vm_purgable_control_trap MSC_mach_timebase_info_trap\n"
    "  MSC_syscall_thread_switch))\n"
    "(when (defined? 'MSC_mach_vm_reclaim_update_kernel_accounting_trap)\n"
    "  (allow syscall-mach (machtrap-number\n"
    "    MSC_mach_vm_reclaim_update_kernel_accounting_trap)))\n";

static const char rules_threads[] =
    "(allow syscall-unix (syscall-number\n"
    "  SYS_bsdthread_create SYS_bsdthread_terminate SYS_bsdthread_ctl SYS___disable_threadsignal\n"
    "  SYS___pthread_kill SYS___pthread_sigmask SYS_sigprocmask SYS_sigaltstack\n"
    "  SYS_psynch_mutexwait\n"
    "  SYS_psynch_mutexdrop SYS_psynch_cvwait SYS_psynch_cvsignal SYS_psynch_cvbroad\n"
    "  SYS_psynch_cvclrprepost SYS_psynch_rw_rdlock SYS_psynch_rw_wrlock SYS_psynch_rw_unlock\n"
    "  SYS___semwait_signal SYS___semwait_signal_nocancel SYS_getrusage SYS_getrlimit SYS_pipe\n"
    "  SYS_fcntl SYS_fcntl_nocancel SYS_getpid SYS_sigreturn))\n"
    "(allow syscall-mach (machtrap-number\n"
    "  MSC_mach_msg2_trap MSC_mach_reply_port MSC_thread_get_special_reply_port\n"
    "  MSC_task_self_trap MSC_thread_self_trap MSC_semaphore_wait_trap MSC_semaphore_signal_trap\n"
    "  MSC_semaphore_timedwait_trap MSC__kernelrpc_mach_port_deallocate_trap\n"
    "  MSC__kernelrpc_mach_port_mod_refs_trap MSC__kernelrpc_mach_port_allocate_trap\n"
    "  MSC__kernelrpc_mach_port_construct_trap MSC__kernelrpc_mach_port_destruct_trap))\n"
    "(allow syscall-mig (kernel-mig-routine semaphore_create semaphore_destroy thread_policy_set\n"
    "  thread_policy))\n"
    "(when (defined? 'mach_vm_copy) (allow syscall-mig (kernel-mig-routine mach_vm_copy)))\n"
    "(when (defined? 'mach_vm_deferred_reclamation_buffer_resize)\n"
    "  (allow syscall-mig (kernel-mig-routine mach_vm_deferred_reclamation_buffer_resize\n"
    "    mach_vm_deferred_reclamation_buffer_flush mach_vm_deferred_reclamation_buffer_query)))\n"
    "(when (defined? 'system-fcntl) (allow system-fcntl))\n";

static const char rules_jit[] =
    "(allow dynamic-code-generation)\n"
    "(allow syscall-unix (syscall-number SYS_sigaction SYS_sigreturn))\n";

static const char rules_network[] =
    "(allow syscall-unix (syscall-number\n"
    "  SYS_socket SYS_connect SYS_connect_nocancel SYS_connectx SYS_bind SYS_getsockname\n"
    "  SYS_getpeername SYS_getsockopt SYS_setsockopt SYS_shutdown SYS_sendto\n"
    "  SYS_sendto_nocancel SYS_recvfrom SYS_recvfrom_nocancel SYS_select SYS_select_nocancel\n"
    "  SYS_kqueue SYS_kevent SYS_kevent64 SYS_kevent_qos SYS_kevent_id SYS_ioctl SYS_open\n"
    "  SYS_open_nocancel SYS_openat SYS_openat_nocancel SYS_lseek SYS_pread SYS_pread_nocancel\n"
    "  SYS_pwrite SYS_pwrite_nocancel SYS_fstat64 SYS_fsync SYS_ftruncate SYS_rename SYS_unlink "
    "SYS_mkdir\n"
    "  SYS_rmdir SYS_stat64 SYS_lstat64 SYS_fstatfs64 SYS_getdirentries64 SYS_access\n"
    "  SYS_issetugid SYS_geteuid SYS_getegid SYS_sysctl SYS_sysctlbyname SYS_workq_open\n"
    "  SYS_workq_kernreturn SYS_getfsstat64 SYS_shm_open SYS_kdebug_trace64 SYS_kdebug_trace\n"
    "  SYS_kdebug_typefilter SYS_proc_info SYS_necp_open SYS_necp_client_action "
    "SYS_guarded_open_np\n"
    "  SYS_guarded_close_np SYS_change_fdguard_np SYS_getattrlist SYS_fgetattrlist SYS_umask\n"
    "  SYS_dup SYS_abort_with_payload SYS_gettid SYS_socketpair))\n"
    "(allow syscall-mach)\n"
    "(allow syscall-mig (kernel-mig-routine host_info semaphore_create semaphore_destroy))\n"
    "(when (defined? 'socket-ioctl) (allow socket-ioctl socket-option-get socket-option-set))\n"
    "(when (defined? 'necp-client-open) (allow necp-client-open system-necp-client-action))\n"
    "(allow process-info-pidinfo (target self))\n"
    "(allow network-outbound (remote ip) (literal \"/private/var/run/mDNSResponder\"))\n"
    "(allow system-socket (socket-domain AF_INET) (socket-domain AF_INET6)\n"
    "  (socket-domain AF_UNIX))\n"
    "(allow file-read* (literal \"/private/etc/hosts\") (literal \"/private/etc/resolv.conf\")\n"
    "  (literal \"/private/var/run/resolv.conf\") (literal \"/private/etc/ssl/cert.pem\")\n"
    "  (literal \"/System/Library/Keychains/SystemRootCertificates.keychain\"))\n"
    "(allow file-test-existence file-read-metadata (literal \"/etc/hosts\")\n"
    "  (literal \"/private/etc/hosts\") (literal \"/private/etc/resolv.conf\")\n"
    "  (literal \"/etc/resolv.conf\") (literal \"/var/run/mDNSResponder\")\n"
    "  (literal \"/etc/ssl/cert.pem\") (literal \"/private/etc/ssl/cert.pem\")\n"
    "  (literal \"/System/Library/Keychains/SystemRootCertificates.keychain\")\n"
    "  (literal \"/private/var/run/mDNSResponder\"))\n"
    "(allow sysctl-read (sysctl-name-prefix \"net.routetable\"))\n"
    "(allow file-read-metadata (literal \"/\") (literal \"/etc\") (literal \"/var\")\n"
    "  (literal \"/private\") (literal \"/private/etc\") (literal \"/private/var\")\n"
    "  (literal \"/private/var/run\") (literal \"/private/etc/ssl\"))\n"
    "(when (string? (param \"STORE\"))\n"
    "  (allow file-read* file-read-metadata file-test-existence file-write* (subpath (param "
    "\"STORE\")))\n"
    "  (deny file-write-create (vnode-type SYMLINK) (vnode-type FIFO) (vnode-type SOCKET)))\n";

static const char rules_gpu[] =
    "(allow syscall-unix (syscall-number\n"
    "  SYS_kqueue SYS_kevent SYS_kevent64 SYS_kevent_qos SYS_kevent_id SYS_workq_open\n"
    "  SYS_workq_kernreturn SYS_sysctl SYS_sysctlbyname SYS_issetugid SYS_geteuid SYS_getegid\n"
    "  SYS_kdebug_trace64 SYS_kdebug_trace SYS_kdebug_typefilter SYS_proc_info SYS_gettid\n"
    "  SYS_access SYS_open SYS_open_nocancel SYS_stat64 SYS_fstat64 SYS_csops\n"
    "  SYS_csops_audittoken SYS_guarded_close_np SYS_abort_with_payload SYS_iopolicysys))\n"
    "(allow syscall-mach)\n"
    "(allow syscall-mig (kernel-mig-routine host_info semaphore_create semaphore_destroy\n"
    "  thread_policy_set thread_policy io_connect_method io_connect_method_var_output\n"
    "  io_connect_async_method io_connect_map_memory_into_task\n"
    "  _mach_make_memory_entry mach_vm_map_external mach_port_get_context_from_user\n"
    "  mach_port_get_refs mach_port_is_connection_for_service mach_port_request_notification\n"
    "  mach_port_set_attributes))\n"
    "(allow sysctl-read (sysctl-name \"hw.perflevel0.logicalcpu\")\n"
    "  (sysctl-name \"hw.perflevel1.logicalcpu\"))\n"
    "(allow mach-lookup (xpc-service-name \"com.apple.MTLCompilerService\"))\n"
    "(when (defined? 'mach-derive-port)\n"
    "  (allow mach-derive-port (xpc-service-name \"com.apple.MTLCompilerService\")))\n";

static const char* const kind_rules[SB_KINDS][4] = {
    [SB_DECODER]      = {rules_end, rules_calls},
    [SB_RENDERER]     = {rules_end, rules_calls, rules_threads},
    [SB_RENDERER_JIT] = {rules_end, rules_calls, rules_threads, rules_jit},
    [SB_NETWORK]      = {rules_refuse, rules_calls, rules_threads, rules_network},
    [SB_MEDIA]        = {rules_end, rules_calls},
    [SB_PDF]          = {rules_end, rules_calls, rules_threads},
    [SB_GPU]          = {rules_refuse, rules_calls, rules_threads, rules_gpu},
    [SB_WEBGPU]       = {rules_refuse, rules_calls, rules_threads, rules_gpu},
    [SB_VIDEO]        = {rules_end, rules_calls},
    [SB_PHONE]        = {rules_end, rules_calls},
    [SB_PAC]          = {rules_end, rules_calls, rules_threads},
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Buf g_compiled[SB_KINDS];

/**
 * Compile the profile of a kind.
 * @param kind (SbKind)
 * @param store (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool compile(SbKind kind, const char* store, Buf* out) {
    Buf text     = {0};
    char* error  = NULL;
    void* params = sandbox_create_params();
    buf_puts(&text, str_c(rules_base));
    for (size_t i = 0; i < ARRAY_LEN(open_by_default); i++)
        buf_printf(&text, "(when (defined? '%s) (deny %s (with no-log)))\n", open_by_default[i],
                   open_by_default[i]);
    for (size_t i = 0; i < ARRAY_LEN(kind_rules[0]) && kind_rules[kind][i]; i++)
        buf_puts(&text, str_c(kind_rules[kind][i]));
    buf_putc(&text, 0);
    if (*store && params)
        sandbox_set_param(params, "STORE", store);
    SandboxProfile* p = params ? sandbox_compile_string(text.p, params, &error) : NULL;
    if (p) {
        buf_put(out, p->data, p->size);
        sandbox_free_profile(p);
    } else {
        LOGE("sandbox", "profile of a %s: %s", sandbox_kind_names[kind], error ? error : "?");
        sandbox_free_error(error);
    }
    if (params)
        sandbox_free_params(params);
    buf_free(&text);
    return p != NULL;
}

/**
 * Append the compiled profile of a kind, from memory if it was needed before.
 * @param kind (SbKind)
 * @param store (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool sb_sys_policy(SbKind kind, Str store, Buf* out) {
    char real[PATH_MAX] = "";
    if (store.n) {
        char* z       = str_dupz(store);
        const bool ok = realpath(z, real) != NULL;
        free(z);
        return ok && compile(kind, real, out);
    }
    pthread_mutex_lock(&g_lock);
    Buf* known    = &g_compiled[kind];
    const bool ok = known->n || compile(kind, "", known);
    buf_puts(out, buf_str(known));
    pthread_mutex_unlock(&g_lock);
    return ok;
}

/**
 * Return the descriptor of the channel in a child.
 * @param argument (const char*)
 * @return (IpcHandle)
 */
IpcHandle sb_sys_child_end(const char* argument) {
    return strcmp(argument, "--sandbox-child") ? IPC_NO_HANDLE : CHILD_FD;
}

/**
 * Start a child in a session of its own with the channel as its only descriptor beside /dev/null.
 * @param p (SbProcess*)
 * @param program (const char*)
 * @param child_end (IpcHandle)
 * @return (bool)
 */
bool sb_sys_start(SbProcess* p, const char* program, IpcHandle child_end) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t how;
    sigset_t none, all;
    pid_t pid;
    char* argv[] = {(char*)program, "--sandbox-child", NULL};
    char* env[]  = {NULL, NULL};
    Buf zone     = {0};
    if (getenv("TZ")) {
        buf_printf(&zone, "TZ=%s", getenv("TZ"));
        env[0] = zone.p;
    }
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&how);
    posix_spawnattr_setflags(&how, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSID |
                                       POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setsigdefault(&how, &all);
    posix_spawnattr_setsigmask(&how, &none);
    for (int fd = 0; fd < 3; fd++)
        posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    if (child_end == CHILD_FD)
        posix_spawn_file_actions_addinherit_np(&files, CHILD_FD);
    else
        posix_spawn_file_actions_adddup2(&files, (int)child_end, CHILD_FD);
    const int failed = posix_spawn(&pid, program, &files, &how, argv, env);
    buf_free(&zone);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&how);
    close((int)child_end);
    p->pid = failed ? 0 : pid;
    return !failed;
}

/**
 * Give up for good what limits can take: files, core dumps, descriptors and, for a decoder, time.
 * @param kind (SbKind)
 * @param writes (bool) it has a directory
 * @return (bool)
 */
static bool set_limits(SbKind kind, bool writes) {
    const SbLimits* l = &sandbox_limits[kind];

    const struct {
        int what;
        rlim_t most;
    } rows[] = {{RLIMIT_CORE, 0},
                {RLIMIT_FSIZE, writes ? 1ull << 30 : 0},
                {RLIMIT_NOFILE, l->open_handles},
                {RLIMIT_MEMLOCK, 0},
                {RLIMIT_CPU, l->cpu_seconds ? l->cpu_seconds : RLIM_INFINITY}};

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        if (setrlimit(rows[i].what, &(struct rlimit){rows[i].most, rows[i].most}))
            return false;
    return true;
}

/**
 * Nothing: the system already refuses executable memory without the entitlement.
 * @param kind (SbKind)
 * @return (void)
 */
void sb_sys_before(SbKind kind) { UNUSED(kind); }

/**
 * Enter the sandbox.
 * @param e (const SbEnter*)
 * @param layers (u32*)
 * @return (bool)
 */
bool sb_sys_enter(const SbEnter* e, u32* layers) {
    os_threads_unnamed();
    unsigned signing = 0;
    csops(0, SIGNING_STATUS, &signing, sizeof signing);
    SandboxProfile p = {.data = e->policy.p, .size = e->policy.n};
    if (chdir("/") || !set_limits((SbKind)e->kind, e->store.n > 0) || sandbox_apply(&p))
        return false;
    *layers = SB_LAYER_PROFILE | SB_LAYER_SYSCALLS;
    if (signing & HARDENED_RUNTIME)
        *layers |= SB_LAYER_NO_NEW_CODE;
    return true;
}

const bool sb_sys_may_fail   = false;
const bool sb_sys_finds_less = false;

/**
 * Tell that the system itself looks names up for a network process.
 * @return (u64) always 0
 */
u64 sb_sys_settings(void) { return 0; }

/**
 * Return the layers a child has to have.
 * @param kind (SbKind)
 * @return (u32)
 */
u32 sb_sys_required(SbKind kind) {
#if __has_feature(address_sanitizer)
    return SB_LAYER_PROFILE | SB_LAYER_SYSCALLS;
#else
    return SB_LAYER_PROFILE | SB_LAYER_SYSCALLS | SB_LAYER_NO_NEW_CODE;
#endif
}

/**
 * Return the physical memory a child is charged for.
 * @param p (const SbProcess*)
 * @return (u64)
 */
u64 sb_sys_footprint(const SbProcess* p) {
    struct rusage_info_v4 r;
    return proc_pid_rusage((pid_t)p->pid, RUSAGE_INFO_V4, (rusage_info_t*)&r) ? 0
                                                                              : r.ri_phys_footprint;
}

/**
 * Write the path of this program, not that of a link to it: its children are beside the program.
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
bool sb_sys_self(char* out, size_t cap) {
    char started[PATH_MAX], real[PATH_MAX];
    uint32_t n = sizeof started;
    if (_NSGetExecutablePath(started, &n) || !realpath(started, real) || strlen(real) >= cap)
        return false;
    memcpy(out, real, strlen(real) + 1);
    return true;
}
#endif
