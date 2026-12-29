#include "internal.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { FIRST_FILE = 16 };

static const char* const suffixes[] = {"", "-jit", "-gpu", "-net"};

static char g_base[1000];
static int g_file[ARRAY_LEN(suffixes)];
static bool g_told[ARRAY_LEN(suffixes)];

/**
 * Open the programs that are there now.
 * @param base (const char*)
 * @return (void)
 */
static void open_all(const char* base) {
    char path[1024];
    sb_sys_again(0, -1, NULL, 0);
    for (size_t i = 0; i < ARRAY_LEN(suffixes); i++) {
        if (g_base[0] && g_file[i] >= 0)
            close(g_file[i]);
        snprintf(path, sizeof path, "%s%s", base, suffixes[i]);
        const int file = open(path, O_RDONLY | O_CLOEXEC);
        g_file[i]      = file < 0 ? -1 : fcntl(file, F_DUPFD_CLOEXEC, FIRST_FILE);
        if (file >= 0)
            close(file);
    }
    snprintf(g_base, sizeof g_base, "%s", base);
}

/**
 * Build the path of a child program from its base path and kind suffix.
 * @param base (const char*)
 * @param suffix (const char*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void sb_sys_program(const char* base, const char* suffix, char* out, size_t cap) {
    snprintf(out, cap, "%s%s", base, suffix);
}

/**
 * Change the path of a program to one of ours, if the file there was replaced; under the lock of
 * process.c.
 * @param base (const char*) path of the programs without the end that tells them apart
 * @param path (char*) one of them
 * @param cap (size_t)
 * @return (void)
 */
void sb_sys_kept(const char* base, char* path, size_t cap) {
    struct stat now, ours;
    size_t i = 0;
    if (strcmp(base, g_base))
        open_all(base);
    while (i < ARRAY_LEN(suffixes) && strcmp(path + strlen(base), suffixes[i]))
        i++;
    if (i == ARRAY_LEN(suffixes) || g_file[i] < 0 || fstat(g_file[i], &ours) ||
        (!stat(path, &now) && now.st_ino == ours.st_ino && now.st_dev == ours.st_dev))
        return;
    if (!g_told[i])
        LOGI("sandbox", "%s was replaced: going on with ours", path);
    g_told[i] = true;
    sb_sys_again(i, g_file[i], path, cap);
}

/**
 * Tell whether a child has ended, and forget it then.
 * @param p (SbProcess*)
 * @return (bool)
 */
bool sb_sys_ended(SbProcess* p) {
    int status;
    const pid_t r = waitpid((pid_t)p->pid, &status, WNOHANG);
    if (r == p->pid)
        LOGI("sandbox", "a %s ended by itself: signal %d, exit %d", sandbox_kind_names[p->kind],
             WTERMSIG(status), WEXITSTATUS(status));
    return r == p->pid || (r < 0 && errno == ECHILD);
}

/**
 * Kill a child and collect it.
 * @param p (SbProcess*)
 * @return (void)
 */
void sb_sys_end(SbProcess* p) {
    int status;
    if (p->ended)
        return;
    kill((pid_t)p->pid, SIGKILL);
    while (waitpid((pid_t)p->pid, &status, 0) < 0 && errno == EINTR)
        ;
}
