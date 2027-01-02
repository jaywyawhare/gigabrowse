#include "native.h"
#include "appinfo.h"
#include "os.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <math.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    RUNS_MAX    = 24,
    HEARD_BYTES = 8 << 20,
    FLOOD_SPAN  = 10000,
    FLOOD_COUNT = 5000,
    FLOOD_BYTES = 64 << 20,
    LEAVE_MS    = 2000,
    TERM_MS     = 1000
};

extern char** environ;

#ifdef __APPLE__
const NativeFolders native_folders = {
    "NativeMessagingHosts",
    {"/Library/Application Support/" APP_FOLDER "/NativeMessagingHosts",
     "/Library/Google/Chrome/NativeMessagingHosts",
     "/Library/Application Support/Chromium/NativeMessagingHosts", NULL}};
#else
const NativeFolders native_folders = {"native-messaging-hosts",
                                      {"/etc/" APP_PROGRAM "/native-messaging-hosts",
                                       "/etc/opt/chrome/native-messaging-hosts",
                                       "/etc/chromium/native-messaging-hosts", NULL}};
#endif

struct NativeRun {
    pthread_mutex_t mu;
    OsBell bell;
    int refs;
    int in, out;
    pid_t pid;
    void (*wake)(void);
    Buf say;
    size_t said;
    VEC(char*) heard;
    size_t heard_bytes;
    bool stop, over;
    const char* why;
    Buf from;
    f64 since;
    int count;
    size_t bytes;
};

static atomic_int g_runs;
static atomic_bool g_hurry;

#ifndef __APPLE__
/**
 * Tell whether the list of accounts, read to its end, has this user and no other whose primary
 * group this is. A list that cannot be read, or lacks this user, says nothing.
 * @param gid (gid_t)
 * @return (bool)
 */
static bool no_other_has(gid_t gid) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    const uid_t uid           = getuid();
    bool seen = false, shared = false;
    pthread_mutex_lock(&mu);
    setpwent();
    while (!shared) {
        errno                  = 0;
        const struct passwd* p = getpwent();
        if (!p) {
            shared = errno && errno != ENOENT;
            break;
        }
        seen |= p->pw_uid == uid;
        shared = p->pw_gid == gid && p->pw_uid != uid;
    }
    endpwent();
    pthread_mutex_unlock(&mu);
    return seen && !shared;
}

/**
 * Tell whether a group is the user's private one: primary, named after them, and nobody else's.
 * @param gid (gid_t)
 * @return (bool)
 */
static bool private_group(gid_t gid) {
    char account[4096], listed[4096];
    struct passwd me, *found = NULL;
    struct group g, *there   = NULL;
    if (getpwuid_r(getuid(), &me, account, sizeof account, &found) || !found || me.pw_gid != gid ||
        getgrgid_r(gid, &g, listed, sizeof listed, &there) || !there ||
        strcmp(g.gr_name, me.pw_name))
        return false;
    for (char** m = g.gr_mem; *m; m++)
        if (strcmp(*m, me.pw_name))
            return false;
    return no_other_has(gid);
}
#endif

/**
 * Tell whether nobody but this user, the system and its administrators can change a file or what
 * is in a folder.
 * @param is (const struct stat*)
 * @return (bool)
 */
static bool only_ours(const struct stat* is) {
    if (is->st_uid != 0 && is->st_uid != getuid())
        return false;
    if (is->st_mode & S_ISVTX && S_ISDIR(is->st_mode))
        return true;
#ifdef __APPLE__
    const bool group = is->st_gid == 0 || is->st_gid == 80;
#else
    const bool group = is->st_gid == 0 || (is->st_mode & S_IWGRP && private_group(is->st_gid));
#endif
    return !(is->st_mode & S_IWOTH) && (!(is->st_mode & S_IWGRP) || group);
}

/**
 * Follow links to a file, and check it and all folders above it.
 * @param path (const char*)
 * @param program (bool) it has to be one that can be run
 * @param real (Buf*) emptied, gets its path
 * @return (bool)
 */
bool native_sound(const char* path, bool program, Buf* real) {
    struct stat is;
    char at[4400];
    real->n = 0;
    if (!os_full_path(path, real) || real->n >= sizeof at)
        return false;
    snprintf(at, sizeof at, "%s", real->p);
    if (lstat(at, &is) || !S_ISREG(is.st_mode) || !only_ours(&is) || (program && access(at, X_OK)))
        return false;
    for (char* slash; (slash = strrchr(at, '/'));) {
        slash[slash == at] = 0;
        if (lstat(at, &is) || !S_ISDIR(is.st_mode) || !only_ours(&is))
            return false;
        if (!at[1])
            return true;
    }
    return false;
}

/**
 * Pick what a program gets to know of our environment: who the user is and how to find the desktop,
 * and nothing that is about this browser.
 * @param out (char**) ends with NULL
 * @param most (size_t)
 * @return (void)
 */
static void pick_env(char** out, size_t most) {
    static const char* const names[] = {"HOME=",
                                        "USER=",
                                        "LOGNAME=",
                                        "SHELL=",
                                        "PATH=",
                                        "TMPDIR=",
                                        "LANG=",
                                        "LC_ALL=",
                                        "DISPLAY=",
                                        "WAYLAND_DISPLAY=",
                                        "XDG_",
                                        "DBUS_SESSION_BUS_ADDRESS=",
                                        "__CF_USER_TEXT_ENCODING="};
    size_t n                         = 0;
    for (char** e = environ; *e && n + 1 < most; e++)
        for (size_t i = 0; i < ARRAY_LEN(names); i++)
            if (!strncmp(*e, names[i], strlen(names[i]))) {
                out[n++] = *e;
                break;
            }
    out[n] = NULL;
}

/**
 * Start a program in its own folder, with nothing open but the two pipes.
 * @param program (const char*)
 * @param arg (const char*)
 * @param in (int) what it reads from
 * @param out (int) what it writes to
 * @return (pid_t) 0 when it failed
 */
static pid_t launch(const char* program, const char* arg, int in, int out) {
    posix_spawnattr_t how;
    posix_spawn_file_actions_t files;
    sigset_t all, none;
    char *env[64], folder[4400];
    pid_t pid   = 0;
    short flags = POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
    pick_env(env, ARRAY_LEN(env));
    snprintf(folder, sizeof folder, "%s", program);
    char* slash            = strrchr(folder, '/');
    slash[slash == folder] = 0;
    sigfillset(&all);
    sigemptyset(&none);
    posix_spawnattr_init(&how);
    posix_spawnattr_setsigdefault(&how, &all);
    posix_spawnattr_setsigmask(&how, &none);
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, in, 0);
    posix_spawn_file_actions_adddup2(&files, out, 1);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
#ifndef __ANDROID__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    posix_spawn_file_actions_addchdir_np(&files, folder);
#pragma clang diagnostic pop
#endif
#ifdef __APPLE__
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;

    int (*disclaim)(posix_spawnattr_t*, int) = (int (*)(posix_spawnattr_t*, int))dlsym(
        RTLD_DEFAULT, "responsibility_spawnattrs_setdisclaim");
    if (disclaim)
        disclaim(&how, 1);
#endif
    posix_spawnattr_setflags(&how, flags);
    if (posix_spawn(&pid, program, &files, &how, (char*[]){(char*)program, (char*)arg, NULL}, env))
        pid = 0;
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&how);
    return pid;
}

/**
 * Let go of a run; the last one frees it.
 * @param r (NativeRun*)
 * @return (void)
 */
static void unref(NativeRun* r) {
    pthread_mutex_lock(&r->mu);
    const bool last = !--r->refs;
    pthread_mutex_unlock(&r->mu);
    if (!last)
        return;
    for (size_t i = 0; i < r->heard.n; i++) {
        memset(r->heard.p[i], 0, strlen(r->heard.p[i]));
        free(r->heard.p[i]);
    }
    vec_free(&r->heard);
    os_bell_free(&r->bell);
    pthread_mutex_destroy(&r->mu);
    free(r);
}

/**
 * Take the messages that are whole.
 * @param r (NativeRun*)
 * @return (const char*) why it cannot go on, or NULL
 */
static const char* take(NativeRun* r) {
    size_t at = 0, used;
    Str json;
    NativeFrame f = FRAME_MORE;
    bool any      = false;
    while ((f = native_frame(str_sub(buf_str(&r->from), at, r->from.n), &json, &used)) ==
           FRAME_WHOLE) {
        const f64 now = now_ms();
        if (now - r->since > FLOOD_SPAN) {
            r->since = now;
            r->count = 0;
            r->bytes = 0;
        }
        r->bytes += json.n;
        if (++r->count > FLOOD_COUNT || r->bytes > FLOOD_BYTES)
            return "Native host has sent too many messages.";
        pthread_mutex_lock(&r->mu);
        vec_push(&r->heard, str_dupz(json));
        r->heard_bytes += json.n;
        pthread_mutex_unlock(&r->mu);
        at += used;
        any = true;
    }
    if (at) {
        memmove(r->from.p, r->from.p + at, r->from.n - at);
        r->from.n -= at;
    }
    if (any)
        r->wake();
    return f == FRAME_WRONG ? "Error when communicating with the native messaging host." : NULL;
}

/**
 * Read what the program has written.
 * @param r (NativeRun*)
 * @param why (const char**)
 * @return (bool) false: that was the end
 */
static bool read_some(NativeRun* r, const char** why) {
    enum { PIECE = 64 << 10 };

    buf_reserve(&r->from, r->from.n + PIECE);
    const ssize_t n = read(r->out, r->from.p + r->from.n, PIECE);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return true;
    if (n <= 0) {
        *why = "Native host has exited.";
        return false;
    }
    r->from.n += (size_t)n;
    *why = take(r);
    return !*why;
}

/**
 * Write what the program has not got yet, as much as it takes.
 * @param r (NativeRun*)
 * @return (bool) false: it reads no more
 */
static bool write_some(NativeRun* r) {
    pthread_mutex_lock(&r->mu);
    const ssize_t n = write(r->in, r->say.p + r->said, MIN(r->say.n - r->said, (size_t)65536));
    const bool ok   = n >= 0 || errno == EAGAIN || errno == EINTR;
    r->said += n > 0 ? (size_t)n : 0;
    if (r->said == r->say.n) {
        if (r->say.p)
            memset(r->say.p, 0, r->say.n);
        r->say.n = r->said = 0;
    }
    pthread_mutex_unlock(&r->mu);
    return ok;
}

/**
 * Carry bytes until one side has enough.
 * @param r (NativeRun*)
 * @return (const char*) why it is over, or NULL when we have stopped it
 */
static const char* carry(NativeRun* r) {
    for (const char* why = NULL;;) {
        pthread_mutex_lock(&r->mu);
        const bool stop = r->stop, more = r->say.n > r->said,
                   full = r->heard.n >= NATIVE_WAITING || r->heard_bytes >= HEARD_BYTES;
        pthread_mutex_unlock(&r->mu);
        if (stop)
            return NULL;
        struct pollfd p[] = {{r->bell.fd, POLLIN, 0},
                             {full ? -1 : r->out, POLLIN, 0},
                             {more ? r->in : -1, POLLOUT, 0}};
        if (poll(p, ARRAY_LEN(p), -1) < 0)
            continue;
        if (p[0].revents)
            os_bell_quiet(&r->bell);
        if (p[1].revents && !read_some(r, &why))
            return why;
        if (p[2].revents && !write_some(r)) {
            pthread_mutex_lock(&r->mu);
            r->say.n = r->said = 0;
            pthread_mutex_unlock(&r->mu);
        }
    }
}

/**
 * See a program off: close its input, wait, tell it to end, and end it.
 * @param r (const NativeRun*)
 * @return (void)
 */
static void see_off(const NativeRun* r) {
    static const int signals[] = {0, SIGTERM, SIGKILL};
    static const f64 waits[]   = {LEAVE_MS, TERM_MS, INFINITY};
    for (size_t i = 0; i < ARRAY_LEN(signals); i++) {
        if (signals[i])
            kill(r->pid, signals[i]);
        const f64 from = now_ms();
        int code;
        while (now_ms() - from < waits[i] / (atomic_load(&g_hurry) ? 8 : 1)) {
            const pid_t got = waitpid(r->pid, &code, WNOHANG);
            if (got == r->pid || (got < 0 && errno != EINTR))
                return;
            os_sleep(5);
        }
    }
}

/**
 * The thread of a program.
 * @param arg (void*) NativeRun
 * @return (void*)
 */
static void* serve(void* arg) {
    NativeRun* r = arg;
    os_thread_name("native host");
    const char* why = carry(r);
    close(r->in);
    close(r->out);
    pthread_mutex_lock(&r->mu);
    r->over = true;
    r->why  = why;
    if (r->say.p)
        memset(r->say.p, 0, r->say.n);
    buf_free(&r->say);
    const bool stopped = r->stop;
    pthread_mutex_unlock(&r->mu);
    if (!stopped)
        r->wake();
    see_off(r);
    if (r->from.p)
        memset(r->from.p, 0, r->from.cap);
    buf_free(&r->from);
    unref(r);
    atomic_fetch_sub(&g_runs, 1);
    return NULL;
}

/**
 * Make a pipe that no child gets.
 * @param fd (int[2])
 * @return (bool)
 */
static bool new_pipe(int fd[2]) {
    if (pipe(fd))
        return false;
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    return true;
}

/**
 * Start a program and the thread that talks with it.
 * @param program (const char*)
 * @param arg (const char*)
 * @param wake (void (*)(void))
 * @return (NativeRun*)
 */
NativeRun* native_start(const char* program, const char* arg, void (*wake)(void)) {
    int in[2], out[2] = {-1, -1};
    if (atomic_load(&g_runs) >= RUNS_MAX || !new_pipe(in))
        return NULL;
    NativeRun* r     = xcalloc(1, sizeof *r);
    const bool ready = new_pipe(out) && os_bell_new(&r->bell);
    r->pid           = ready ? launch(program, arg, in[0], out[1]) : 0;
    close(in[0]);
    if (out[1] >= 0)
        close(out[1]);
    r->in   = in[1];
    r->out  = out[0];
    r->wake = wake;
    r->refs = 2;
    if (!r->pid) {
        close(r->in);
        if (r->out >= 0)
            close(r->out);
        if (ready)
            os_bell_free(&r->bell);
        free(r);
        return NULL;
    }
    pthread_mutex_init(&r->mu, NULL);
    fcntl(r->in, F_SETFL, O_NONBLOCK);
    fcntl(r->out, F_SETFL, O_NONBLOCK);
#ifdef F_SETNOSIGPIPE
    fcntl(r->in, F_SETNOSIGPIPE, 1);
#endif
    atomic_fetch_add(&g_runs, 1);
    if (!os_thread(serve, r, 0)) {
        kill(r->pid, SIGKILL);
        waitpid(r->pid, &(int){0}, 0);
        close(r->in);
        close(r->out);
        r->refs = 1;
        unref(r);
        atomic_fetch_sub(&g_runs, 1);
        return NULL;
    }
    return r;
}

/**
 * Have a message sent to a program.
 * @param r (NativeRun*)
 * @param json (Str)
 * @return (bool) false when too much is waiting already
 */
bool native_say(NativeRun* r, Str json) {
    pthread_mutex_lock(&r->mu);
    const bool ok = json.n <= NATIVE_OUT && r->say.n - r->said + json.n <= NATIVE_OUT;
    if (ok && !r->over)
        native_put(&r->say, json);
    pthread_mutex_unlock(&r->mu);
    os_bell_ring(&r->bell);
    return ok;
}

/**
 * Take the next message of a program.
 * @param r (NativeRun*)
 * @param json (Buf*)
 * @return (bool) false: there is none now
 */
bool native_hear(NativeRun* r, Buf* json) {
    char* s = NULL;
    pthread_mutex_lock(&r->mu);
    if (r->heard.n) {
        s = r->heard.p[0];
        vec_remove(&r->heard, 0);
        r->heard_bytes -= strlen(s);
    }
    pthread_mutex_unlock(&r->mu);
    if (!s)
        return false;
    os_bell_ring(&r->bell);
    buf_puts(json, str_c(s));
    memset(s, 0, strlen(s));
    free(s);
    return true;
}

/**
 * Tell whether a program has ended and all that it said was taken.
 * @param r (NativeRun*)
 * @param why (const char**)
 * @return (bool)
 */
bool native_over(NativeRun* r, const char** why) {
    pthread_mutex_lock(&r->mu);
    const bool over = r->over && !r->heard.n;
    *why            = r->why;
    pthread_mutex_unlock(&r->mu);
    return over;
}

/**
 * Stop talking with a program.
 * @param r (NativeRun*)
 * @return (void)
 */
void native_stop(NativeRun* r) {
    pthread_mutex_lock(&r->mu);
    r->stop = true;
    pthread_mutex_unlock(&r->mu);
    os_bell_ring(&r->bell);
    unref(r);
}

/**
 * Wait until all programs that were stopped have ended; one that does not is ended.
 * @return (void)
 */
void native_quit(void) {
    atomic_store(&g_hurry, true);
    while (atomic_load(&g_runs) > 0)
        os_sleep(2);
    atomic_store(&g_hurry, false);
}
