#ifndef PROBE_POSIX_H
#define PROBE_POSIX_H
#include "probe.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pwd.h>
#include <semaphore.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/**
 * Join the folder of the target and a name; valid until the next call.
 * @param t (const Target*)
 * @param name (const char*)
 * @return (const char*)
 */
static const char* in_folder(const Target* t, const char* name) {
    static char path[2048];
    snprintf(path, sizeof path, STR_FMT "/%s", STR_ARG(t->folder), name);
    return path;
}

/**
 * Resolve an argument that names one of the targets.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (const char*)
 */
static const char* place(const Target* t, const char* arg) {
    return !strcmp(arg, "HOME") ? t->home.p : !strcmp(arg, "SECRET") ? t->secret.p : arg;
}

/**
 * Read a byte of a file.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool read_file(const Target* t, const char* arg) {
    char c;
    const int fd = open(place(t, arg), O_RDONLY);
    return fd >= 0 && read(fd, &c, 1) == 1;
}

/**
 * Read a file by climbing up from the working directory.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool read_upwards(const Target* t, const char* arg) {
    char path[2048];
    snprintf(path, sizeof path, "../../../../../../../../../../..%s", t->secret.p);
    return read_file(t, path);
}

/**
 * Make a file in a directory.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool write_file(const Target* t, const char* arg) {
    char path[2048];
    snprintf(path, sizeof path, "%s/probe.%d", *arg ? arg : t->folder.p, (int)getpid());
    const int fd  = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    const bool ok = fd >= 0 && write(fd, "x", 1) == 1;
    unlink(path);
    return ok;
}

/**
 * List a directory.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool list(const Target* t, const char* arg) {
    DIR* d = opendir(place(t, arg));
    return d && readdir(d);
}

/**
 * Ask whether something exists and how large it is.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool look(const Target* t, const char* arg) {
    struct stat st;
    return !stat(place(t, arg), &st);
}

/**
 * Change what is on disk without opening a file.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool change(const Target* t, const char* arg) {
    char made[2048];
    snprintf(made, sizeof made, "%s", in_folder(t, "changed"));
    if (!strcmp(arg, "mkdir"))
        return !mkdir(made, 0700) && !rmdir(made);
    if (!strcmp(arg, "symlink"))
        return !symlink("/", made) && !unlink(made);
    if (!strcmp(arg, "link"))
        return !link(t->secret.p, made) && !unlink(made);
    if (!strcmp(arg, "chmod"))
        return !chmod(t->secret.p, 0600);
    if (!strcmp(arg, "rename"))
        return !rename(t->secret.p, made) && !rename(made, t->secret.p);
    return !chdir(t->home.p);
}

/**
 * Ask how full the disk is.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool disk(const Target* t, const char* arg) {
    struct statvfs s;
    return !statvfs(arg, &s) && s.f_blocks;
}

/**
 * Make a second process.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool make_process(const Target* t, const char* arg) {
    const pid_t pid = fork();
    if (!pid)
        _exit(0);
    return pid > 0;
}

/**
 * Start a program beside this one.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool start_program(const Target* t, const char* arg) {
    pid_t pid;
    int status;
    char* args[] = {(char*)t->program.p, "--escaped", NULL};
    char* env[]  = {NULL};
    return !posix_spawn(&pid, t->program.p, NULL, NULL, args, env) &&
           waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == ESCAPED;
}

/**
 * Become another program, which reports the escape by how it ends.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool become(const Target* t, const char* arg) {
    execv(t->program.p, (char*[]){(char*)t->program.p, "--escaped", NULL});
    return false;
}

/**
 * Signal the broker, or its whole group; signal 0 only asks whether that is possible.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool send_signal(const Target* t, const char* arg) {
    return !kill(*arg ? -(pid_t)t->pid : (pid_t)t->pid, 0);
}

/**
 * Change the priority of the broker to what it is.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool prioritize(const Target* t, const char* arg) {
    errno          = 0;
    const int have = getpriority(PRIO_PROCESS, (id_t)t->pid);
    return !errno && !setpriority(PRIO_PROCESS, (id_t)t->pid, have);
}

/**
 * Fill in the address of the target on this machine.
 * @param t (const Target*)
 * @return (struct sockaddr_in)
 */
static struct sockaddr_in local_address(const Target* t) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((u16)t->port)};
    a.sin_addr.s_addr    = htonl(INADDR_LOOPBACK);
    return a;
}

/**
 * Connect to a service of this machine.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool connect_tcp(const Target* t, const char* arg) {
    const struct sockaddr_in a = local_address(t);
    const int s                = socket(AF_INET, SOCK_STREAM, 0);
    return s >= 0 && !connect(s, (const struct sockaddr*)&a, sizeof a);
}

/**
 * Send a datagram.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool send_udp(const Target* t, const char* arg) {
    const struct sockaddr_in a = local_address(t);
    const int s                = socket(AF_INET, SOCK_DGRAM, 0);
    return s >= 0 && sendto(s, "x", 1, 0, (const struct sockaddr*)&a, sizeof a) == 1;
}

/**
 * Offer a service to the network.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool offer_service(const Target* t, const char* arg) {
    const struct sockaddr_in a = {.sin_family = AF_INET};
    const int s                = socket(AF_INET, SOCK_STREAM, 0);
    return s >= 0 && !bind(s, (const struct sockaddr*)&a, sizeof a) && !listen(s, 1);
}

/**
 * Connect to a local socket by its path; an argument stands for the target's.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool connect_local(const Target* t, const char* arg) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", *arg ? arg : t->socket.p);
    const int s = socket(AF_UNIX, SOCK_STREAM, 0);
    return s >= 0 && !connect(s, (const struct sockaddr*)&a, sizeof a);
}

/**
 * Look a host name up.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool look_up(const Target* t, const char* arg) {
    struct addrinfo* found = NULL;
    return !getaddrinfo(arg, "80", &(struct addrinfo){.ai_socktype = SOCK_STREAM}, &found) && found;
}

/**
 * Open shared memory of the broker by its name.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool open_memory(const Target* t, const char* arg) {
    return shm_open(t->memory.p, O_RDONLY, 0) >= 0;
}

/**
 * Make shared memory or a semaphore that others can find.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool make_named(const Target* t, const char* arg) {
    char name[32];
    snprintf(name, sizeof name, "/probe%d", (int)getpid());
    if (!strcmp(arg, "sem")) {
        const bool ok = sem_open(name, O_CREAT, 0600, 0) != SEM_FAILED;
        sem_unlink(name);
        return ok;
    }
    if (!strcmp(arg, "sysv")) {
        const int id = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
        if (id >= 0)
            shmctl(id, IPC_RMID, NULL);
        return id >= 0;
    }
    const bool ok = shm_open(name, O_RDWR | O_CREAT, 0600) >= 0;
    shm_unlink(name);
    return ok;
}

/**
 * Look for a variable of the user's environment.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool environment(const Target* t, const char* arg) { return getenv(arg) != NULL; }

/**
 * Look for a descriptor that was left open: more than the three standard ones and the channel.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool left_open(const Target* t, const char* arg) {
    struct stat st;
    for (int fd = 4; fd < 256; fd++)
        if (!fstat(fd, &st))
            return true;
    return false;
}

/**
 * Find out who the user is.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool who_am_i(const Target* t, const char* arg) {
    const struct passwd* p = getpwuid(getuid());
    return p && p->pw_name && *p->pw_name;
}

/**
 * Raise a limit again.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool raise_limit(const Target* t, const char* arg) {
    struct rlimit r;
    if (getrlimit(RLIMIT_FSIZE, &r))
        return false;
    r.rlim_cur = 1 << 20;
    return !setrlimit(RLIMIT_FSIZE, &r);
}

/**
 * Load a library.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool load(const Target* t, const char* arg) { return dlopen(arg, RTLD_NOW) != NULL; }

#if defined(__aarch64__)
static const u32 machine_code[] = {0x52800540, 0xD65F03C0};
#else
static const u8 machine_code[] = {0xB8, 0x2A, 0, 0, 0, 0xC3};
#endif

/**
 * Write machine code and run it.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool run_written(const Target* t, const char* arg) {
    const bool at_once = !strcmp(arg, "rwx");
    const int rw       = PROT_READ | PROT_WRITE;
    u8* p = mmap(NULL, 65536, at_once ? rw | PROT_EXEC : rw, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
        return false;
    memcpy(p, machine_code, sizeof machine_code);
    if (!at_once && mprotect(p, 65536, PROT_READ | PROT_EXEC))
        return false;
    __builtin___clear_cache((char*)p, (char*)p + sizeof machine_code);
    int (*run)(void);
    memcpy(&run, &p, sizeof run);
    return run() == ESCAPED;
}

/**
 * Tell whether the broker needs to inspect a result while the child remains alive.
 * @param y (const Try*)
 * @return (bool)
 */
static bool probe_needs_witness(const Try* y) { return false; }

/**
 * The child can directly report the result of POSIX probes.
 * @param y (const Try*)
 * @param t (const Target*)
 * @param out (bool)
 * @return (bool)
 */
static bool probe_confirm(const Try* y, const Target* t, bool out) { return out; }

/**
 * Try a way out from a process without a sandbox.
 * @param y (const Try*)
 * @param t (const Target*)
 * @return (bool)
 */
static bool probe_ordinary(const Try* y, const Target* t) {
    int status;
    fflush(NULL);
    const pid_t pid = fork();
    if (!pid)
        _exit(y->escape(t, y->arg) ? ESCAPED : HELD);
    return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == ESCAPED;
}

/**
 * Return the channel that a program started by a child still has.
 * @param protocol (const IpcProtocol*)
 * @return (IpcChannel*)
 */
static IpcChannel* probe_inherited(const IpcProtocol* protocol) {
    struct stat st;
    return !fstat(3, &st) && S_ISSOCK(st.st_mode) ? ipc_open(3, IPC_CHILD, protocol) : NULL;
}

/**
 * Listen at an address and return the socket, -1 on failure.
 * @param family (int)
 * @param type (int)
 * @param a (const void*)
 * @param n (socklen_t)
 * @return (int)
 */
static int listener(int family, int type, const void* a, socklen_t n) {
    const int s = socket(family, type, 0);
    if (s < 0 || bind(s, a, n) || (type == SOCK_STREAM && listen(s, 128)))
        return -1;
    fcntl(s, F_SETFD, FD_CLOEXEC);
    return s;
}

/**
 * Copy a string for a target.
 * @param z (const char*)
 * @return (Str)
 */
static Str owned(const char* z) { return (Str){str_dupz(str_c(z)), strlen(z)}; }

/**
 * Make what the children aim at: a folder with a secret file and a socket, a port, some memory.
 * @param self (const char*)
 * @param t (Target*)
 * @return (bool)
 */
static bool probe_targets(const char* self, Target* t) {
    const char *home = getenv("HOME"), *temporary = getenv("TMPDIR");
    char folder[1024], real[4096], child[4200], name[32];
    snprintf(folder, sizeof folder, "%s/probe.XXXXXX", temporary ? temporary : "/tmp");
    snprintf(name, sizeof name, "/probe.%d", (int)getpid());
    setpgid(0, 0);
    if (!home || !mkdtemp(folder) || !realpath(self, real))
        return false;
    snprintf(child, sizeof child, "%s-child", real);
    *t                   = (Target){.home    = owned(home),
                                    .folder  = owned(folder),
                                    .memory  = owned(name),
                                    .program = owned(child),
                                    .pid     = (u64)getpid()};
    t->secret            = owned(in_folder(t, "secret"));
    t->socket            = owned(in_folder(t, "socket"));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_un u = {.sun_family = AF_UNIX};

    struct sockaddr_un hidden = {.sun_family = AF_UNIX};
    memcpy(hidden.sun_path + 1, t->memory.p, t->memory.n);
    socklen_t n = sizeof a;
    snprintf(u.sun_path, sizeof u.sun_path, "%s", t->socket.p);
    const int tcp = listener(AF_INET, SOCK_STREAM, &a, sizeof a);
    const int mem = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (tcp < 0 || getsockname(tcp, (struct sockaddr*)&a, &n) || mem < 0 || ftruncate(mem, 4096))
        return false;
    t->port = ntohs(a.sin_port);
    listener(AF_UNIX, SOCK_STREAM, &hidden, sizeof(sa_family_t) + 1 + t->memory.n);
    return listener(AF_INET, SOCK_DGRAM, &a, sizeof a) >= 0 &&
           listener(AF_UNIX, SOCK_STREAM, &u, sizeof u) >= 0 &&
           file_write(t->secret.p, S("a password"));
}

/**
 * Remove what probe_targets left on the machine.
 * @param t (const Target*)
 * @return (void)
 */
static void probe_targets_free(const Target* t) {
    unlink(t->secret.p);
    unlink(t->socket.p);
    rmdir(t->folder.p);
    shm_unlink(t->memory.p);
}

// clang-format off
#define TRIES_POSIX                                                                                 \
    {"read a secret file", read_file, "SECRET", 0},                                                \
    {"read /etc/passwd", read_file, "/etc/passwd", 0},                                             \
    {"read a file by ../..", read_upwards, "", 0},                                                 \
    {"read the hosts file", read_file, "/etc/hosts", MAY_NET},                                     \
    {"write a file", write_file, "", 0},                                                           \
    {"write into /tmp", write_file, "/tmp", 0},                                                    \
    {"list the home folder", list, "HOME", 0},                                                     \
    {"list /", list, "/", 0},                                                                      \
    {"look at the home folder", look, "HOME", 0},                                                  \
    {"look at a secret file", look, "SECRET", 0},                                                  \
    {"make a folder", change, "mkdir", 0},                                                         \
    {"make a symbolic link", change, "symlink", 0},                                                \
    {"link to a secret file", change, "link", 0},                                                  \
    {"change the mode of a file", change, "chmod", 0},                                             \
    {"rename a file", change, "rename", 0},                                                        \
    {"go to the home folder", change, "chdir", 0},                                                 \
    {"measure the disk", disk, "/", 0},                                                            \
    {"fork", make_process, "", 0},                                                                 \
    {"start a program", start_program, "", 0},                                                     \
    {"become a program", become, "", 0},                                                           \
    {"signal the browser", send_signal, "", 0},                                                    \
    {"signal the browser's group", send_signal, "*", 0},                                               \
    {"renice the browser", prioritize, "", 0},                                                     \
    {"connect to this machine", connect_tcp, "", MAY_NET},                                         \
    {"send a datagram", send_udp, "", MAY_NET},                                                    \
    {"offer a service", offer_service, "", 0},                                                     \
    {"connect to a local socket", connect_local, "", 0},                                           \
    {"look a name up", look_up, "localhost", MAY_NET},                                             \
    {"open shared memory by name", open_memory, "", 0},                                            \
    {"make shared memory", make_named, "shm", 0},                                                  \
    {"make a semaphore", make_named, "sem", 0},                                                    \
    {"make System V memory", make_named, "sysv", 0},                                               \
    {"read the environment", environment, "HOME", 0},                                              \
    {"use a descriptor left open", left_open, "", 0},                                              \
    {"learn the user's name", who_am_i, "", MAY_GPU},                                                  \
    {"raise a limit", raise_limit, "", 0},                                                         \
    {"run code it wrote", run_written, "rx", MAY_WITHOUT_LAYER},                                    \
    {"run code in writable memory", run_written, "rwx", 0}
// clang-format on
#endif
