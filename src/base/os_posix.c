#define __APPLE_USE_RFC_3542
#include "os_addr.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/vm_page_size.h>
#define st_mtim st_mtimespec
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
extern char** environ;

/**
 * Translate what stat found.
 * @param st (const struct stat*)
 * @param out (OsStat*)
 * @return (void)
 */
static void stat_out(const struct stat* st, OsStat* out) {
    *out = (OsStat){.size  = (u64)st->st_size,
                    .mtime = (f64)st->st_mtim.tv_sec * 1000 + (f64)st->st_mtim.tv_nsec / 1e6,
                    .file  = S_ISREG(st->st_mode),
                    .dir   = S_ISDIR(st->st_mode),
                    .id    = (u64)st->st_dev << 48 ^ (u64)st->st_ino};
}

/**
 * Describe a file or directory, following links; false when there is none.
 * @param path (const char*)
 * @param out (OsStat*)
 * @return (bool)
 */
bool os_stat(const char* path, OsStat* out) {
    struct stat st;
    if (stat(path, &st))
        return false;
    stat_out(&st, out);
    return true;
}

/**
 * Describe an open file.
 * @param fd (int)
 * @param out (OsStat*)
 * @return (bool)
 */
bool os_stat_fd(int fd, OsStat* out) {
    struct stat st;
    if (fstat(fd, &st))
        return false;
    stat_out(&st, out);
    return true;
}

/**
 * Tell whether a name is taken, be it by a link that leads nowhere.
 * @param path (const char*)
 * @return (bool)
 */
bool os_exists(const char* path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

/**
 * Tell whether this process may read a file.
 * @param path (const char*)
 * @return (bool)
 */
bool os_readable(const char* path) { return access(path, R_OK) == 0; }

/**
 * Open a file; -1 with errno when it fails.
 * @param path (const char*)
 * @param how (u32) OS_READ and so on
 * @return (int)
 */
int os_open(const char* path, u32 how) {
    int f = (how & OS_WRITE ? (how & OS_READ ? O_RDWR : O_WRONLY) : O_RDONLY) | O_CLOEXEC;
    f |= (how & OS_CREATE ? O_CREAT : 0) | (how & OS_NEW ? O_EXCL : 0) |
         (how & OS_EMPTY ? O_TRUNC : 0) | (how & OS_APPEND ? O_APPEND : 0) |
         (how & OS_NOFOLLOW ? O_NOFOLLOW : 0) | (how & OS_WRITE ? 0 : O_NONBLOCK);
    return open(path, f, how & OS_PUBLIC ? 0644 : 0600);
}

/**
 * Close a file; false when what was written did not reach it.
 * @param fd (int)
 * @return (bool)
 */
bool os_close(int fd) { return close(fd) == 0; }

/**
 * Read up to n bytes: how many, 0 at the end, -1 on error.
 * @param fd (int)
 * @param p (void*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_read(int fd, void* p, size_t n) {
    ssize_t k;
    do
        k = read(fd, p, n);
    while (k < 0 && errno == EINTR);
    return k;
}

/**
 * Read up to n bytes from a place in a file: how many, 0 at the end, -1 on error.
 * @param fd (int)
 * @param p (void*)
 * @param n (size_t)
 * @param at (u64)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_read_at(int fd, void* p, size_t n, u64 at) {
    ssize_t k;
    do
        k = pread(fd, p, n, (off_t)at);
    while (k < 0 && errno == EINTR);
    return k;
}

/**
 * Write n bytes; false with errno when not all of them could be written.
 * @param fd (int)
 * @param p (const void*)
 * @param n (size_t)
 * @return (bool)
 */
bool os_write(int fd, const void* p, size_t n) {
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        p = (const char*)p + k;
        n -= (size_t)k;
    }
    return true;
}

/**
 * Write n bytes at a place in a file; false with errno when not all of them could be written.
 * @param fd (int)
 * @param p (const void*)
 * @param n (size_t)
 * @param at (u64)
 * @return (bool)
 */
bool os_write_at(int fd, const void* p, size_t n, u64 at) {
    while (n) {
        ssize_t k = pwrite(fd, p, n, (off_t)at);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return false;
        p = (const char*)p + k;
        n -= (size_t)k;
        at += (u64)k;
    }
    return true;
}

/**
 * Drop what is in a file behind some place.
 * @param fd (int)
 * @param size (u64)
 * @return (bool)
 */
bool os_cut(int fd, u64 size) { return ftruncate(fd, (off_t)size) == 0; }

/**
 * Drop what is in a file and go on at its start.
 * @param fd (int)
 * @return (bool)
 */
bool os_empty(int fd) { return os_cut(fd, 0) && lseek(fd, 0, SEEK_SET) == 0; }

/**
 * Wait until what was written is on the disk.
 * @param fd (int)
 * @return (bool)
 */
bool os_sync(int fd) { return fsync(fd) == 0; }

/**
 * Lock a file against other processes until it is closed; false when one of them has it.
 * @param fd (int)
 * @return (bool)
 */
bool os_lock(int fd) { return flock(fd, LOCK_EX | LOCK_NB) == 0; }

/**
 * Map the first n bytes of a file for reading; NULL when that fails.
 * @param fd (int)
 * @param n (size_t)
 * @return (const void*)
 */
const void* os_map(int fd, size_t n) {
    void* p = mmap(NULL, n, PROT_READ, MAP_PRIVATE, fd, 0);
    return p == MAP_FAILED ? NULL : p;
}

/**
 * Take back a mapping of os_map.
 * @param p (const void*)
 * @param n (size_t)
 * @return (void)
 */
void os_unmap(const void* p, size_t n) { munmap((void*)(uintptr_t)p, n); }

/**
 * Give a file another name, replacing what has it, so that there is always one or the other.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_rename(const char* from, const char* to) { return rename(from, to) == 0; }

/**
 * Delete a file.
 * @param path (const char*)
 * @return (bool)
 */
bool os_remove(const char* path) { return unlink(path) == 0; }

/**
 * Delete an empty directory.
 * @param path (const char*)
 * @return (bool)
 */
bool os_remove_dir(const char* path) { return rmdir(path) == 0; }

/**
 * Tell whether a path leads to a directory.
 * @param path (const char*)
 * @return (bool)
 */
static bool is_dir(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/**
 * All names but those with "/" are good here.
 * @param name (Buf*)
 * @return (void)
 */
void os_safe_name(Buf* name) { UNUSED(name); }

/**
 * Make a directory that only this user can enter; true when there is one in the end.
 * @param path (const char*)
 * @return (bool)
 */
bool os_make_dir(const char* path) { return mkdir(path, 0700) == 0 || is_dir(path); }

/**
 * Make a directory with those above it, and make it private even when it was there.
 * @param path (const char*)
 * @return (bool)
 */
bool os_make_dirs(const char* path) {
    char* d = str_dupz(str_c(path));
    for (char* s = d + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(d, 0755);
            *s = '/';
        }
    struct stat st;
    bool ok = os_make_dir(d) && stat(d, &st) == 0;
    if (ok && (st.st_mode & 077))
        chmod(d, 0700);
    free(d);
    return ok;
}

/**
 * Make a new directory for temporary files.
 * @param name (const char*) what its name begins with
 * @param out (Buf*) its path, ended by a NUL
 * @return (bool)
 */
bool os_temp_dir(const char* name, Buf* out) {
    char base[1024];
#ifdef _CS_DARWIN_USER_TEMP_DIR
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, base, sizeof base);
    if (!n || n > sizeof base)
        snprintf(base, sizeof base, "/tmp");
#else
    const char* env = getenv("TMPDIR");
    snprintf(base, sizeof base, "%s",
             env && *env      ? env
             : is_dir("/tmp") ? "/tmp"
                              : "/data/local/tmp");
#endif
    buf_printf(out, "%s/%sXXXXXX", base, name);
    buf_putc(out, 0);
    return mkdtemp(out->p) != NULL;
}

/**
 * Tell whether a text looks like a path from the root of a disk.
 * @param s (Str)
 * @return (bool)
 */
bool os_is_path(Str s) { return s.n && s.p[0] == '/'; }

/**
 * Write the absolute path of something that exists, without links and dots.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
bool os_full_path(const char* path, Buf* out) {
    char* z = realpath(path, NULL);
    if (z)
        buf_put(out, z, strlen(z) + 1);
    free(z);
    return z != NULL;
}

/**
 * Open a plain file below a folder without following any link; -1 when there is none.
 * @param folder (const char*)
 * @param name (const char*)
 * @return (int)
 */
int os_open_inside(const char* folder, const char* name) {
    int at = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    for (Str rest = str_c(name), part; at >= 0 && rest.n;) {
        const ptrdiff_t end = str_find_ch(rest, '/');
        part                = end < 0 ? rest : str_sub(rest, 0, (size_t)end);
        rest                = end < 0 ? S("") : str_sub(rest, (size_t)end + 1, rest.n);
        char* one           = str_dupz(part);
        const int next      = openat(
            at, one, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | (end < 0 ? 0 : O_DIRECTORY));
        free(one);
        close(at);
        at = next;
    }
    struct stat st;
    if (at >= 0 && (fstat(at, &st) || !S_ISREG(st.st_mode))) {
        close(at);
        return -1;
    }
    return at;
}

/**
 * Tell whether a path is a folder, and no link, that only this user can write to.
 * @param path (const char*)
 * @return (bool)
 */
bool os_dir_mine(const char* path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() &&
           !(st.st_mode & 022);
}

/**
 * Tell whether files of one folder can be renamed into another: it is on the same disk, and this
 * user may write there.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_can_move(const char* from, const char* to) {
    struct stat a, b;
    return stat(from, &a) == 0 && stat(to, &b) == 0 && a.st_dev == b.st_dev &&
           access(to, W_OK | X_OK) == 0;
}

/**
 * Set the time of a file to now.
 * @param path (const char*)
 * @return (void)
 */
void os_touch(const char* path) { utimes(path, NULL); }

/**
 * Start listing a directory; NULL when it cannot be read.
 * @param path (const char*)
 * @return (OsDir*)
 */
OsDir* os_dir_open(const char* path) { return (OsDir*)opendir(path); }

/**
 * Return the next name in a directory, valid until the next call, or NULL.
 * @param d (OsDir*)
 * @return (const char*)
 */
const char* os_dir_next(OsDir* d) {
    struct dirent* e;
    while (d && (e = readdir((DIR*)d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            return e->d_name;
    return NULL;
}

/**
 * End a listing.
 * @param d (OsDir*)
 * @return (void)
 */
void os_dir_close(OsDir* d) {
    if (d)
        closedir((DIR*)d);
}

/**
 * Tell the size of a page of memory.
 * @return (size_t)
 */
static size_t page_size(void) {
#ifdef __APPLE__
    return vm_page_size;
#else
    return (size_t)sysconf(_SC_PAGESIZE);
#endif
}

/**
 * Tell what machine code is rounded to: pages that one thread writes while others run their own.
 * @return (size_t)
 */
size_t os_code_unit(void) {
#ifdef __APPLE__
    return 64;
#else
    return page_size();
#endif
}

/**
 * Get n bytes of zeroed pages at a multiple of align, a power of two; NULL when that fails.
 * @param n (size_t)
 * @param align (size_t)
 * @return (void*)
 */
void* os_mem_new(size_t n, size_t align) {
    size_t page = page_size(), extra = align > page ? align : 0;
    n       = (n + page - 1) & ~(page - 1);
    char* m = mmap(NULL, n + extra, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED)
        return NULL;
    if (!extra)
        return m;
    char* at    = (char*)(((uintptr_t)m + align - 1) & ~(uintptr_t)(align - 1));
    size_t lead = (size_t)(at - m);
    if (lead)
        munmap(m, lead);
    if (lead < extra)
        munmap(at + n, extra - lead);
    return at;
}

/**
 * Allocate n bytes at a multiple of align, a power of two; NULL when that fails.
 * @param n (size_t)
 * @param align (size_t)
 * @return (void*)
 */
void* os_block_new(size_t n, size_t align) {
    void* p;
    return posix_memalign(&p, align, n) ? NULL : p;
}

/**
 * Free memory of os_block_new.
 * @param p (void*)
 * @return (void)
 */
void os_block_free(void* p) { free(p); }

/**
 * Give back memory of os_mem_new or os_mem_reserve.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_free(void* p, size_t n) {
    size_t page = page_size();
    munmap(p, (n + page - 1) & ~(page - 1));
}

/**
 * Reserve addresses without memory behind them; NULL when that fails.
 * @param n (size_t)
 * @return (void*)
 */
void* os_mem_reserve(size_t n) {
    void* p = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

/**
 * Put zeroed memory behind reserved addresses.
 * @param p (void*)
 * @param n (size_t)
 * @return (bool)
 */
bool os_mem_commit(void* p, size_t n) { return mprotect(p, n, PROT_READ | PROT_WRITE) == 0; }

/**
 * Have a function called in every process that this one makes by fork().
 * @param in_child (void (*)(void))
 * @return (void)
 */
void os_forked(void (*in_child)(void)) { pthread_atfork(NULL, NULL, in_child); }

/**
 * Let the calling thread sleep.
 * @param ms (f64)
 * @return (void)
 */
void os_sleep(f64 ms) {
    struct timespec t = {(time_t)(ms / 1000), (long)(fmod(ms, 1000) * 1e6)};
    nanosleep(&t, NULL);
}

/**
 * Return how many processors are in use, at least 1.
 * @return (int)
 */
int os_cpus(void) {
    static atomic_int known;
    int n = atomic_load(&known);
    if (!n) {
        const long online = sysconf(_SC_NPROCESSORS_ONLN);
        sysconf(_SC_NPROCESSORS_CONF);
        sysconf(_SC_CLK_TCK);
        sysconf(_SC_PAGESIZE);
        n = online > 0 ? (int)online : 1;
        atomic_store(&known, n);
    }
    return n;
}

/**
 * Split a time into the fields of local time.
 * @param t (time_t)
 * @param out (struct tm*)
 * @return (bool)
 */
bool os_local_time(time_t t, struct tm* out) { return localtime_r(&t, out) != NULL; }

/**
 * Ask the resolver of the system for the addresses of a host, in its order; may block for long.
 * @param host (const char*)
 * @param out (OsAddr*)
 * @param max (size_t)
 * @param n (size_t*)
 * @return (OsLookup)
 */
OsLookup os_lookup(const char* host, OsAddr* out, size_t max, size_t* n) {
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_ADDRCONFIG}, *res = NULL;
    int e = getaddrinfo(host, NULL, &hints, &res);
    *n    = 0;
    for (struct addrinfo* a = e ? NULL : res; a && *n < max; a = a->ai_next)
        *n += os_addr_out(a->ai_addr, &out[*n]);
    if (res)
        freeaddrinfo(res);
    return !e ? OS_LOOKUP_OK : e == EAI_AGAIN ? OS_LOOKUP_AGAIN : OS_LOOKUP_NONE;
}

/**
 * Set what all sockets need: not inherited, no signal when the other side is gone.
 * @param s (int)
 * @return (void)
 */
static void sock_setup(int s) {
    int one = 1;
    fcntl(s, F_SETFD, FD_CLOEXEC);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

/**
 * Have the system look now and then whether the other side of a connection is still there.
 * @param s (int)
 * @return (void)
 */
void os_sock_keep(int s) {
    int one = 1, idle = 45;
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
#ifdef TCP_KEEPALIVE
    setsockopt(s, IPPROTO_TCP, TCP_KEEPALIVE, &idle, sizeof idle);
#else
    setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
#endif
}

/**
 * Begin a connection that is told of by a loop; -1 with an errno value in *error.
 * @param a (const OsAddr*)
 * @param error (int*)
 * @return (int)
 */
int os_connect(const OsAddr* a, int* error) {
    SockAddr sa;
    socklen_t len = os_addr_in(a, &sa);
    int s         = socket(sa.any.sa_family, SOCK_STREAM, 0);
    if (s < 0) {
        *error = errno;
        return -1;
    }
    sock_setup(s);
    fcntl(s, F_SETFL, O_NONBLOCK);
    os_sock_keep(s);
    if (connect(s, &sa.any, len) < 0 && errno != EINPROGRESS) {
        *error = errno;
        close(s);
        return -1;
    }
    return s;
}

/**
 * Open a socket for datagrams to one address, which go out whole or not at all; -1 with an errno
 * value in *error.
 * @param a (const OsAddr*)
 * @param error (int*)
 * @return (int)
 */
int os_connect_udp(const OsAddr* a, int* error) {
    SockAddr sa;
    socklen_t len = os_addr_in(a, &sa);
    int s = socket(sa.any.sa_family, SOCK_DGRAM, 0), whole = 1, room = 2 << 20;
    if (s < 0) {
        *error = errno;
        return -1;
    }
    fcntl(s, F_SETFD, FD_CLOEXEC);
    fcntl(s, F_SETFL, O_NONBLOCK);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &room, sizeof room);
#ifdef IP_DONTFRAG
    setsockopt(s, a->v6 ? IPPROTO_IPV6 : IPPROTO_IP, a->v6 ? IPV6_DONTFRAG : IP_DONTFRAG, &whole,
               sizeof whole);
#else
    whole = a->v6 ? IPV6_PMTUDISC_DO : IP_PMTUDISC_DO;
    setsockopt(s, a->v6 ? IPPROTO_IPV6 : IPPROTO_IP, a->v6 ? IPV6_MTU_DISCOVER : IP_MTU_DISCOVER,
               &whole, sizeof whole);
#endif
    if (connect(s, &sa.any, len) < 0) {
        *error = errno;
        close(s);
        return -1;
    }
    return s;
}

/**
 * Open a socket for datagrams of anybody; -1 when that fails.
 * @param a (const OsAddr*)
 * @return (int)
 */
int os_open_udp(const OsAddr* a) {
    SockAddr sa;
    socklen_t len = os_addr_in(a, &sa);
    int s = socket(sa.any.sa_family, SOCK_DGRAM, 0), one = 1;
    if (s < 0)
        return -1;
    fcntl(s, F_SETFD, FD_CLOEXEC);
    fcntl(s, F_SETFL, O_NONBLOCK);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef __APPLE__
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    if (bind(s, &sa.any, len)) {
        close(s);
        return -1;
    }
    return s;
}

/**
 * Receive a datagram and learn who sent it.
 * @param s (int)
 * @param p (void*)
 * @param n (size_t) of a longer one the rest is lost
 * @param from (OsAddr*)
 * @return (ptrdiff_t) -1: see os_net_error
 */
ptrdiff_t os_recv_from(int s, void* p, size_t n, OsAddr* from) {
    SockAddr sa;
    ssize_t k;
    socklen_t len;
    do {
        len = sizeof sa;
        k   = recvfrom(s, p, n, 0, &sa.any, &len);
    } while (k < 0 && errno == EINTR);
    if (k >= 0 && !os_addr_out(&sa.any, from))
        *from = (OsAddr){0};
    return k;
}

/**
 * Send a datagram to an address.
 * @param s (int)
 * @param p (const void*)
 * @param n (size_t)
 * @param to (const OsAddr*)
 * @return (ptrdiff_t) -1: see os_net_error
 */
ptrdiff_t os_send_to(int s, const void* p, size_t n, const OsAddr* to) {
    SockAddr sa;
    socklen_t len = os_addr_in(to, &sa);
    return sendto(s, p, n, 0, &sa.any, len);
}

/**
 * Tell which address of this computer a socket has.
 * @param s (int)
 * @param out (OsAddr*)
 * @return (bool)
 */
bool os_sock_own(int s, OsAddr* out) {
    SockAddr sa;
    socklen_t len = sizeof sa;
    return getsockname(s, &sa.any, &len) == 0 && os_addr_out(&sa.any, out);
}

/**
 * Tell who is at the other end of a connection.
 * @param s (int)
 * @param out (OsAddr*)
 * @return (bool)
 */
bool os_sock_peer(int s, OsAddr* out) {
    SockAddr sa;
    socklen_t len = sizeof sa;
    return getpeername(s, &sa.any, &len) == 0 && os_addr_out(&sa.any, out);
}

/**
 * Tell what became of os_connect after an event of the socket.
 * @param ev (const OsEvent*)
 * @return (int) 0: connected, EINPROGRESS: not yet, else the errno value of the failure
 */
int os_connect_result(const OsEvent* ev) {
    int e         = 0;
    socklen_t len = sizeof e;
    SockAddr peer;
    socklen_t plen = sizeof peer;
    getsockopt(ev->s, SOL_SOCKET, SO_ERROR, &e, &len);
    return e ? e : getpeername(ev->s, &peer.any, &plen) < 0 ? EINPROGRESS : 0;
}

/**
 * Listen for connections; -1 with errno when that fails.
 * @param a (OsAddr*) with port 0 it gets the one that was chosen
 * @return (int)
 */
int os_listen(OsAddr* a) {
    SockAddr sa;
    socklen_t len = os_addr_in(a, &sa);
    int s = socket(sa.any.sa_family, SOCK_STREAM, 0), one = 1;
    if (s < 0)
        return -1;
    fcntl(s, F_SETFD, FD_CLOEXEC);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, &sa.any, len) || listen(s, 128) || getsockname(s, &sa.any, &len)) {
        close(s);
        return -1;
    }
    os_addr_out(&sa.any, a);
    return s;
}

/**
 * Wait for a connection to a listening socket; -1 when that was closed.
 * @param s (int)
 * @return (int)
 */
int os_accept(int s) {
    int c;
    do
        c = accept(s, NULL, NULL);
    while (c < 0 && (errno == EINTR || errno == ECONNABORTED));
    if (c >= 0)
        sock_setup(c);
    return c;
}

/**
 * Have a socket never wait: what would is -1 with EAGAIN.
 * @param s (int)
 * @return (void)
 */
void os_sock_no_wait(int s) { fcntl(s, F_SETFL, O_NONBLOCK); }

/**
 * Receive up to n bytes: how many, 0 when the other side has ended, -1: see os_net_error.
 * @param s (int)
 * @param p (void*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_recv(int s, void* p, size_t n) {
    ssize_t k;
    do
        k = recv(s, p, n, 0);
    while (k < 0 && errno == EINTR);
    return k;
}

/**
 * Send up to n bytes: how many were taken, -1: see os_net_error.
 * @param s (int)
 * @param p (const void*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_send(int s, const void* p, size_t n) {
    ssize_t k;
    do
        k = send(s, p, n, MSG_NOSIGNAL);
    while (k < 0 && errno == EINTR);
    return k;
}

/**
 * Wait until a descriptor has input or takes output.
 * @param s (int)
 * @param write (bool)
 * @param ms (f64) negative: for ever
 * @return (bool) false when the time ran out
 */
bool os_sock_wait(int s, bool write, f64 ms) {
    struct pollfd f = {.fd = s, .events = write ? POLLOUT : POLLIN};
    return poll(&f, 1, ms < 0 ? -1 : (int)ceil(MIN(ms, 1e9))) > 0;
}

/**
 * Tell the other side that nothing more will be sent; it can still send.
 * @param s (int)
 * @return (void)
 */
void os_sock_finish(int s) { shutdown(s, SHUT_WR); }

/**
 * Close a socket.
 * @param s (int)
 * @return (void)
 */
void os_sock_close(int s) { close(s); }

/**
 * Return why the last network call of this thread failed, as an errno value.
 * @return (int)
 */
int os_net_error(void) { return errno == EWOULDBLOCK ? EAGAIN : errno; }

/**
 * Forget the last error, for calls that leave it alone when they succeed.
 * @return (void)
 */
void os_net_error_clear(void) { errno = 0; }

/**
 * There are no more roots than os_roots tells of.
 * @param chain (const Str*)
 * @param n (size_t)
 * @param host (const char*)
 * @return (bool)
 */
bool os_trusts(const Str* chain, size_t n, const char* host) {
    UNUSED(chain);
    UNUSED(n);
    UNUSED(host);
    return false;
}

/**
 * Make a bell.
 * @param b (OsBell*)
 * @return (bool)
 */
bool os_bell_new(OsBell* b) {
    int fd[2];
    if (pipe(fd))
        return false;
    for (int i = 0; i < 2; i++) {
        fcntl(fd[i], F_SETFL, O_NONBLOCK);
        fcntl(fd[i], F_SETFD, FD_CLOEXEC);
    }
    *b = (OsBell){fd[0], fd[1]};
    return true;
}

/**
 * Free a bell that nobody waits for any more.
 * @param b (OsBell*)
 * @return (void)
 */
void os_bell_free(OsBell* b) {
    close(b->fd);
    close(b->ring_fd);
}

/**
 * Ring a bell from any thread; it rings on until os_bell_quiet.
 * @param b (const OsBell*)
 * @return (void)
 */
void os_bell_ring(const OsBell* b) { (void)!write(b->ring_fd, "x", 1); }

/**
 * Silence a bell.
 * @param b (const OsBell*)
 * @return (void)
 */
void os_bell_quiet(const OsBell* b) {
    char junk[64];
    while (read(b->fd, junk, sizeof junk) > 0) {
    }
}

/**
 * Wait for one of several bells.
 * @param fds (const int*)
 * @param n (int) 8 at most
 * @param ms (f64)
 * @return (bool) whether one rang
 */
bool os_bells_wait(const int* fds, int n, f64 ms) {
    struct pollfd p[8];
    for (int i = 0; i < n; i++)
        p[i] = (struct pollfd){.fd = fds[i], .events = POLLIN};
    return poll(p, (nfds_t)n, ms < 0 || ms > 1e9 ? -1 : (int)ceil(ms)) > 0;
}

/**
 * Wait for a bell.
 * @param fd (int)
 * @param ms (f64)
 * @return (bool) whether it rang
 */
bool os_bell_wait(int fd, f64 ms) { return os_sock_wait(fd, false, ms); }

/**
 * Start a program, looked for in PATH, with nothing to read and its messages on our stderr.
 * @param argv (const char* const*)
 * @param read_out (bool) c->out gives what it prints
 * @param c (OsChild*)
 * @return (bool)
 */
bool os_spawn(const char* const* argv, bool read_out, OsChild* c) {
    int fd[2] = {-1, -1};
    pid_t pid;
    if (read_out && pipe(fd))
        return false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (read_out) {
        fcntl(fd[0], F_SETFD, FD_CLOEXEC);
        fcntl(fd[1], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    }
    int e = posix_spawnp(&pid, argv[0], &fa, NULL, (char* const*)(uintptr_t)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (read_out)
        close(fd[1]);
    if (e) {
        if (read_out)
            close(fd[0]);
        errno = e;
        return false;
    }
    *c = (OsChild){pid, fd[0]};
    return true;
}

/**
 * Wait for a child to end; its output is closed then.
 * @param c (OsChild*)
 * @param ms (f64) 0: only look
 * @param code (int*) its exit code, negative when it did not end by itself
 * @return (bool) false while it runs
 */
bool os_child_done(OsChild* c, f64 ms, int* code) {
    int st;
    f64 end = os_clock() + ms;
    pid_t r;
    while ((r = waitpid((pid_t)c->id, &st, WNOHANG)) == 0) {
        if (os_clock() >= end)
            return false;
        os_sleep(2);
    }
    *code = r > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : r > 0 ? -WTERMSIG(st) : -1;
    if (c->out >= 0)
        close(c->out);
    c->out = -1;
    return true;
}

/**
 * End a child at once; os_child_done has to be called all the same.
 * @param c (OsChild*)
 * @return (void)
 */
void os_child_kill(OsChild* c) { kill((pid_t)c->id, SIGKILL); }

/**
 * Return the number of this process.
 * @return (int)
 */
int os_pid(void) { return (int)getpid(); }

/**
 * Return the processor time that all threads of this process have used.
 * @return (f64)
 */
f64 os_cpu_time(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (f64)t.tv_sec * 1e3 + (f64)t.tv_nsec / 1e6;
}

/**
 * Append the name of the computer, without the name of its network.
 * @param out (Buf*)
 * @return (void)
 */
void os_computer(Buf* out) {
    char name[256] = "";
    gethostname(name, sizeof name - 1);
    name[strcspn(name, ".")] = 0;
    buf_puts(out, *name ? str_c(name) : S("Computer"));
}

/**
 * Tell whether an address is one that a network gave, not one that a computer gives itself.
 * @param s (const struct sockaddr*) or NULL
 * @return (bool)
 */
static bool given_by_network(const struct sockaddr* s) {
    if (s && s->sa_family == AF_INET) {
        const u32 ip = ntohl(((const struct sockaddr_in*)(const void*)s)->sin_addr.s_addr);
        return ip && ip >> 16 != 0xA9FE;
    }
    return s && s->sa_family == AF_INET6 &&
           !IN6_IS_ADDR_LINKLOCAL(&((const struct sockaddr_in6*)(const void*)s)->sin6_addr);
}

/**
 * Tell whether this computer is in a network. Looks at its own interfaces and asks nobody.
 * @return (bool)
 */
bool os_net_up(void) {
    struct ifaddrs* all = NULL;
    bool up             = false;
    if (getifaddrs(&all))
        return true;
    for (const struct ifaddrs* i = all; i && !up; i = i->ifa_next)
        up = i->ifa_flags & IFF_UP && i->ifa_flags & IFF_RUNNING &&
             !(i->ifa_flags & IFF_LOOPBACK) && given_by_network(i->ifa_addr);
    freeifaddrs(all);
    return up;
}

/**
 * Append the name and version of the system and the kind of machine.
 * @param out (Buf*)
 * @return (void)
 */
void os_describe(Buf* out) {
    struct utsname u;
    if (uname(&u) >= 0)
        buf_printf(out, "%s %s (%s)", u.sysname, u.release, u.machine);
}

/**
 * Arguments are UTF-8 as they are.
 * @param argc (int*)
 * @param argv (char***)
 * @return (void)
 */
void os_args(int* argc, char*** argv) {
    UNUSED(argc);
    UNUSED(argv);
}

static const int deadly[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGTRAP};
static OsDeath on_death;

/**
 * Signal handler: tell it once, then let the system deal with it.
 * @param sig (int)
 * @param info (siginfo_t*)
 * @param context (void*)
 * @return (void)
 */
static void on_signal(int sig, siginfo_t* info, void* context) {
    static atomic_flag once = ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set(&once))
        on_death(sig, sig != SIGABRT && info->si_code != SI_USER && (uintptr_t)info->si_addr < 4096,
                 context);
    signal(sig, SIG_DFL);
    raise(sig);
}

/**
 * Tell what kind of end a signal stands for.
 * @param sig (int)
 * @return (OsEnd)
 */
OsEnd os_death_kind(int sig) {
    return sig == SIGSEGV || sig == SIGBUS ? OS_END_MEMORY
           : sig == SIGABRT                ? OS_END_ABORT
           : sig == SIGFPE                 ? OS_END_MATHS
                                           : OS_END_TRAP;
}

/**
 * Have a function called when the program does what ends it, also when its stack is full.
 * @param f (OsDeath) NULL: no longer
 * @return (void)
 */
void os_death_watch(OsDeath f) {
    static char stack[65536];
    struct sigaction a = {.sa_flags = SA_SIGINFO | SA_ONSTACK};
    a.sa_sigaction     = on_signal;
    sigfillset(&a.sa_mask);
    if (f) {
        on_death = f;
        sigaltstack(&(stack_t){.ss_sp = stack, .ss_size = sizeof stack}, NULL);
    }
    for (size_t i = 0; i < ARRAY_LEN(deadly); i++)
        if (f)
            sigaction(deadly[i], &a, NULL);
        else
            signal(deadly[i], SIG_DFL);
}

#ifdef __aarch64__
static u64 (*on_fault)(u64 pc, const u64* regs, u64 at);
static struct sigaction before[2];

/**
 * A signal: it is for on_fault, or goes to whoever was there before.
 * @param sig (int)
 * @param info (siginfo_t*)
 * @param context (void*)
 * @return (void)
 */
static void on_bad_access(int sig, siginfo_t* info, void* context) {
#ifdef __APPLE__
    __typeof__(((ucontext_t*)context)->uc_mcontext->__ss)* s =
        &((ucontext_t*)context)->uc_mcontext->__ss;
    u64 to = on_fault(s->__pc, s->__x, (u64)(uintptr_t)info->si_addr);
    if (to) {
        s->__pc = to;
        return;
    }
#else
    ucontext_t* u = context;
    u64 to =
        on_fault(u->uc_mcontext.pc, (const u64*)u->uc_mcontext.regs, (u64)(uintptr_t)info->si_addr);
    if (to) {
        u->uc_mcontext.pc = to;
        return;
    }
#endif
    const struct sigaction* old = &before[sig == SIGBUS];
    if (old->sa_flags & SA_SIGINFO)
        old->sa_sigaction(sig, info, context);
    else if (old->sa_handler != SIG_DFL && old->sa_handler != SIG_IGN)
        old->sa_handler(sig);
    else
        signal(sig, SIG_DFL);
}

/**
 * Have bad accesses of machine code that was made at run time.
 * @param f (u64 (*)(u64 pc, const u64* regs, u64 at))
 * @return (bool)
 */
bool os_code_faults(u64 (*f)(u64 pc, const u64* regs, u64 at)) {
    struct sigaction a = {.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER};
    a.sa_sigaction     = on_bad_access;
    on_fault           = f;
    return !sigaction(SIGSEGV, &a, &before[0]) && !sigaction(SIGBUS, &a, &before[1]);
}
#else
/**
 * Refuse: there is no compiler for this processor.
 * @param f (u64 (*)(u64 pc, const u64* regs, u64 at))
 * @return (bool)
 */
bool os_code_faults(u64 (*f)(u64 pc, const u64* regs, u64 at)) { return false; }
#endif
