#define WIN32_LEAN_AND_MEAN
#define CERT_CHAIN_PARA_HAS_EXTRA_FIELDS
#define Point WinPoint
#define Rect WinRect
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <mswsock.h>
#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#include <knownfolders.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <winioctl.h>
#undef Point
#undef Rect
#undef min
#undef max
#include "appinfo.h"
#include "os_addr.h"
#include "tz_win.h"
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>

static void (*WINAPI unbiased_time)(PULONGLONG);
static f64 ticks_per_ms;

/**
 * Let a function of the C library that got a wrong argument return its error, as on other systems;
 * without this Windows ends the program.
 * @param what (const wchar_t*)
 * @param function (const wchar_t*)
 * @param file (const wchar_t*)
 * @param line (unsigned)
 * @param unused (uintptr_t)
 * @return (void)
 */
static void wrong_argument(const wchar_t* what, const wchar_t* function, const wchar_t* file,
                           unsigned line, uintptr_t unused) {
    UNUSED(what);
    UNUSED(function);
    UNUSED(file);
    UNUSED(line);
    UNUSED(unused);
}

/**
 * Set what has to be so before anything else runs: files are bytes and their names UTF-8 for the C
 * library too, and a missing disk is an error, not a dialog.
 * @return (void)
 */
__attribute__((constructor)) static void os_setup(void) {
    _set_invalid_parameter_handler(wrong_argument);
    _set_fmode(_O_BINARY);
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
    _setmode(2, _O_BINARY);
    setlocale(LC_CTYPE, ".UTF8");
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    FARPROC f =
        GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "QueryUnbiasedInterruptTimePrecise");
    memcpy(&unbiased_time, &f, sizeof f);
    LARGE_INTEGER hz;
    QueryPerformanceFrequency(&hz);
    ticks_per_ms = (f64)hz.QuadPart / 1000;
}

/**
 * Convert UTF-16 to allocated UTF-8.
 * @param w (const wchar_t*)
 * @return (char*)
 */
static char* narrow(const wchar_t* w) {
    int n   = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char* s = xcalloc(1, (size_t)n + 1);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

/**
 * Convert UTF-8 to allocated UTF-16.
 * @param s (const char*)
 * @return (wchar_t*)
 */
static wchar_t* widen(const char* s) {
    int n      = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t* w = xcalloc((size_t)n + 1, sizeof *w);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

/**
 * Copy a path of the system with "/" between the names, cut when it does not fit.
 * @param w (const wchar_t*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
static void path_out(const wchar_t* w, char* out, size_t cap) {
    char* s = narrow(w);
    snprintf(out, cap, "%s", s);
    free(s);
    for (char* c = out; *c; c++)
        if (*c == '\\')
            *c = '/';
}

/**
 * Set errno from the last error of the system and return false.
 * @return (bool)
 */
static bool failed(void) {
    static const struct {
        u16 win, c;
    } map[] = {{ERROR_FILE_NOT_FOUND, ENOENT},      {ERROR_PATH_NOT_FOUND, ENOENT},
               {ERROR_INVALID_NAME, ENOENT},        {ERROR_BAD_NETPATH, ENOENT},
               {ERROR_ACCESS_DENIED, EACCES},       {ERROR_SHARING_VIOLATION, EBUSY},
               {ERROR_LOCK_VIOLATION, EBUSY},       {ERROR_ALREADY_EXISTS, EEXIST},
               {ERROR_FILE_EXISTS, EEXIST},         {ERROR_DISK_FULL, ENOSPC},
               {ERROR_HANDLE_DISK_FULL, ENOSPC},    {ERROR_DIR_NOT_EMPTY, ENOTEMPTY},
               {ERROR_DIRECTORY, ENOTDIR},          {ERROR_WRITE_PROTECT, EROFS},
               {ERROR_NOT_SAME_DEVICE, EXDEV},      {ERROR_CANT_RESOLVE_FILENAME, ELOOP},
               {ERROR_TOO_MANY_OPEN_FILES, EMFILE}, {ERROR_NOT_ENOUGH_MEMORY, ENOMEM}};

    DWORD e = GetLastError();
    errno   = EIO;
    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        if (map[i].win == e)
            errno = map[i].c;
    return false;
}

/**
 * Convert a path for the system; allocated.
 * @param path (const char*)
 * @return (wchar_t*)
 */
static wchar_t* wide(const char* path) {
    path = path ? path : "";
    if (path[0] == '/' && path[1] && path[2] == ':' && (path[3] == '/' || path[3] == '\\'))
        path++;
    if ((path[0] == '/' || path[0] == '\\') && (path[1] == '/' || path[1] == '\\')) {
        const char* home = os_folder(OS_HOME);
        if (home[0] != '/' || strncmp(path, home, strlen(home)))
            path = "";
    }
    wchar_t* w = widen(path);
    for (wchar_t* c = w; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    DWORD n = GetFullPathNameW(w, 0, NULL, NULL);
    if (n < 240)
        return w;
    wchar_t *full = xcalloc((size_t)n + 16, sizeof *full), *at = full + 8;
    GetFullPathNameW(w, n + 1, at, NULL);
    bool unc = at[0] == L'\\' && at[1] == L'\\';

    wchar_t* start = unc ? at - 6 : at - 4;
    memcpy(start, unc ? L"\\\\?\\UNC" : L"\\\\?\\", (unc ? 7 : 4) * sizeof *start);
    memmove(full, start, (wcslen(start) + 1) * sizeof *full);
    free(w);
    return full;
}

/**
 * Convert a time of the file system to milliseconds since 1970.
 * @param t (FILETIME)
 * @return (f64)
 */
static f64 file_ms(FILETIME t) {
    return (f64)((u64)t.dwHighDateTime << 32 | t.dwLowDateTime) / 1e4 - 11644473600000.0;
}

/**
 * Describe the file behind a handle.
 * @param h (HANDLE)
 * @param out (OsStat*)
 * @return (bool)
 */
static bool handle_stat(HANDLE h, OsStat* out) {
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(h, &i))
        return failed();
    bool dir = i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    *out     = (OsStat){.size  = (u64)i.nFileSizeHigh << 32 | i.nFileSizeLow,
                        .mtime = file_ms(i.ftLastWriteTime),
                        .file  = !dir,
                        .dir   = dir,
                        .id    = (u64)i.dwVolumeSerialNumber << 48 ^
                                 ((u64)i.nFileIndexHigh << 32 | i.nFileIndexLow)};
    return true;
}

/**
 * Open a file or directory; INVALID_HANDLE_VALUE when it fails.
 * @param path (const char*)
 * @param access (DWORD)
 * @param how (DWORD) what to do when it is there or not
 * @param flags (DWORD)
 * @return (HANDLE)
 */
static HANDLE handle_open(const char* path, DWORD access, DWORD how, DWORD flags) {
    wchar_t* w = wide(path);
    HANDLE h = CreateFileW(w, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           how, flags, NULL);
    DWORD e  = GetLastError();
    free(w);
    SetLastError(e);
    return h;
}

/**
 * Describe a file or directory, following links; false when there is none.
 * @param path (const char*)
 * @param out (OsStat*)
 * @return (bool)
 */
bool os_stat(const char* path, OsStat* out) {
    HANDLE h = handle_open(path, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS);
    if (h != INVALID_HANDLE_VALUE) {
        const bool ok = handle_stat(h, out);
        CloseHandle(h);
        return ok;
    }
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t* w = wide(path);
    bool ok    = GetFileAttributesExW(w, GetFileExInfoStandard, &d) || failed();
    free(w);
    if (!ok || d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        return false;
    bool dir = d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    *out     = (OsStat){.size  = (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow,
                        .mtime = file_ms(d.ftLastWriteTime),
                        .file  = !dir,
                        .dir   = dir};
    return true;
}

/**
 * Describe an open file.
 * @param fd (int)
 * @param out (OsStat*)
 * @return (bool)
 */
bool os_stat_fd(int fd, OsStat* out) { return handle_stat((HANDLE)_get_osfhandle(fd), out); }

/**
 * Tell whether a name is taken, be it by a link that leads nowhere.
 * @param path (const char*)
 * @return (bool)
 */
bool os_exists(const char* path) {
    wchar_t* w = wide(path);
    bool ok    = GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
    free(w);
    return ok;
}

/**
 * Tell whether this process may read a file.
 * @param path (const char*)
 * @return (bool)
 */
bool os_readable(const char* path) {
    HANDLE h = handle_open(path, GENERIC_READ, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS);
    if (h == INVALID_HANDLE_VALUE)
        return failed();
    CloseHandle(h);
    return true;
}

/**
 * Open a file; -1 with errno when it fails.
 * @param path (const char*)
 * @param how (u32) OS_READ and so on
 * @return (int)
 */
int os_open(const char* path, u32 how) {
    DWORD access = how & OS_READ || !(how & OS_WRITE) ? GENERIC_READ : 0;
    if (how & OS_APPEND)
        access |= FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE;
    else if (how & OS_WRITE)
        access |= GENERIC_WRITE;
    DWORD make = how & OS_CREATE  ? (how & OS_NEW     ? CREATE_NEW
                                     : how & OS_EMPTY ? CREATE_ALWAYS
                                                      : OPEN_ALWAYS)
                 : how & OS_EMPTY ? TRUNCATE_EXISTING
                                  : OPEN_EXISTING;
    HANDLE h =
        handle_open(path, access, make,
                    FILE_ATTRIBUTE_NORMAL | (how & OS_NOFOLLOW ? FILE_FLAG_OPEN_REPARSE_POINT : 0));
    if (h == INVALID_HANDLE_VALUE) {
        failed();
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION i = {0};
    bool link                    = how & OS_NOFOLLOW && GetFileInformationByHandle(h, &i) &&
                                   i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
    if (link || GetFileType(h) != FILE_TYPE_DISK) {
        CloseHandle(h);
        errno = link ? ELOOP : EINVAL;
        return -1;
    }
    int fd =
        _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT | (how & OS_WRITE ? 0 : _O_RDONLY) |
                                         (how & OS_APPEND ? _O_APPEND : 0));
    if (fd < 0)
        CloseHandle(h);
    return fd;
}

/**
 * Close a file; false when what was written did not reach it.
 * @param fd (int)
 * @return (bool)
 */
bool os_close(int fd) { return _close(fd) == 0; }

/**
 * Open a stream like fopen, with a path in UTF-8 and without the changes of text mode.
 * @param path (const char*)
 * @param mode (const char*)
 * @return (FILE*)
 */
FILE* fopen_utf8(const char* path, const char* mode) {
    bool both = strchr(mode, '+') != NULL;
    u32 how   = *mode == 'r' ? OS_READ | (both ? OS_WRITE : 0)
                : *mode == 'w'
                    ? OS_WRITE | OS_CREATE | OS_PUBLIC | (strchr(mode, 'x') ? OS_NEW : OS_EMPTY)
                    : OS_WRITE | OS_CREATE | OS_APPEND | OS_PUBLIC;
    int fd    = os_open(path, how | (both ? OS_READ : 0));
    if (fd < 0)
        return NULL;
    char kind[4] = {*mode, 'b', both ? '+' : 0, 0};
    FILE* f      = _fdopen(fd, kind);
    if (!f)
        os_close(fd);
    return f;
}

/**
 * Read up to n bytes: how many, 0 at the end, -1 on error.
 * @param fd (int)
 * @param p (void*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_read(int fd, void* p, size_t n) { return _read(fd, p, (unsigned)MIN(n, 1u << 30)); }

/**
 * Read up to n bytes from a place in a file: how many, 0 at the end, -1 on error.
 * @param fd (int)
 * @param p (void*)
 * @param n (size_t)
 * @param at (u64)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_read_at(int fd, void* p, size_t n, u64 at) {
    DWORD k      = 0;
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
    if (ReadFile((HANDLE)_get_osfhandle(fd), p, (DWORD)MIN(n, 1u << 30), &k, &o))
        return (ptrdiff_t)k;
    return GetLastError() == ERROR_HANDLE_EOF ? 0 : (failed(), -1);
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
        int k = _write(fd, p, (unsigned)MIN(n, 1u << 30));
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
        DWORD k      = 0;
        OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
        if (!WriteFile((HANDLE)_get_osfhandle(fd), p, (DWORD)MIN(n, 1u << 30), &k, &o) || !k) {
            failed();
            return false;
        }
        p = (const char*)p + k;
        n -= k;
        at += k;
    }
    return true;
}

/**
 * Tell whether a file may have holes, and let it have them: else what is skipped is filled with
 * zeros at the first write behind it.
 * @param fd (int)
 * @return (bool)
 */
bool os_can_leave_holes(int fd) {
    DWORD n;
    return DeviceIoControl((HANDLE)_get_osfhandle(fd), FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &n,
                           NULL);
}

/**
 * Drop what is in a file behind some place.
 * @param fd (int)
 * @param size (u64)
 * @return (bool)
 */
bool os_cut(int fd, u64 size) {
    if (!_chsize_s(fd, (i64)size))
        return true;
    HANDLE h               = ReOpenFile((HANDLE)_get_osfhandle(fd), GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    const LARGE_INTEGER at = {.QuadPart = (i64)size};
    bool ok =
        h != INVALID_HANDLE_VALUE && SetFilePointerEx(h, at, NULL, FILE_BEGIN) && SetEndOfFile(h);
    if (!ok)
        failed();
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    return ok;
}

/**
 * Drop what is in a file and go on at its start.
 * @param fd (int)
 * @return (bool)
 */
bool os_empty(int fd) { return os_cut(fd, 0) && _lseeki64(fd, 0, SEEK_SET) == 0; }

/**
 * Wait until what was written is on the disk.
 * @param fd (int)
 * @return (bool)
 */
bool os_sync(int fd) { return _commit(fd) == 0; }

/**
 * Lock a file against other processes until it is closed; false when one of them has it. The lock
 * is on a byte that no file has, for a locked one cannot be read either.
 * @param fd (int)
 * @return (bool)
 */
bool os_lock(int fd) {
    OVERLAPPED at = {.Offset = 0, .OffsetHigh = 0x7FFFFFFF};
    return LockFileEx((HANDLE)_get_osfhandle(fd),
                      LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at);
}

/**
 * Map the first n bytes of a file for reading; NULL when that fails.
 * @param fd (int)
 * @param n (size_t)
 * @return (const void*)
 */
const void* os_map(int fd, size_t n) {
    HANDLE m = CreateFileMappingW((HANDLE)_get_osfhandle(fd), NULL, PAGE_READONLY, 0, 0, NULL);
    void* p  = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, n) : NULL;
    if (m)
        CloseHandle(m);
    return p;
}

/**
 * Take back a mapping of os_map.
 * @param p (const void*)
 * @param n (size_t)
 * @return (void)
 */
void os_unmap(const void* p, size_t n) {
    UNUSED(n);
    UnmapViewOfFile(p);
}

/**
 * Rename as POSIX has it, over a file that others have open; false when this Windows cannot.
 * @param from (const char*)
 * @param to (const wchar_t*)
 * @return (bool)
 */
static bool rename_over(const char* from, const wchar_t* to) {
    enum { REPLACE = 1, POSIX = 2, INFO_EX = 22 };

    HANDLE h = handle_open(from, DELETE | SYNCHRONIZE, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD len           = GetFullPathNameW(to, 0, NULL, NULL);
    size_t size         = sizeof(FILE_RENAME_INFO) + ((size_t)len + 1) * sizeof(wchar_t);
    FILE_RENAME_INFO* i = xcalloc(1, size);
    DWORD flags         = REPLACE | POSIX;
    memcpy(i, &flags, sizeof flags);
    len               = GetFullPathNameW(to, len + 1, i->FileName, NULL);
    i->FileNameLength = len * (DWORD)sizeof(wchar_t);
    bool ok           = SetFileInformationByHandle(h, INFO_EX, i, (DWORD)size);
    free(i);
    CloseHandle(h);
    return ok;
}

/**
 * Give a file another name, replacing what has it, so that there is always one or the other.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_rename(const char* from, const char* to) {
    wchar_t *a = wide(from), *b = wide(to);
    bool ok = rename_over(from, b);
    for (int i = 0; !ok && i < 10; i++) {
        ok = MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
        if (ok ||
            (GetLastError() != ERROR_ACCESS_DENIED && GetLastError() != ERROR_SHARING_VIOLATION))
            break;
        Sleep(50);
    }
    if (!ok)
        failed();
    free(a);
    free(b);
    return ok;
}

/**
 * Rename a file unless something has the new name; false with errno EEXIST then.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_rename_new(const char* from, const char* to) {
    wchar_t *a = wide(from), *b = wide(to);
    bool ok = MoveFileExW(a, b, 0) || failed();
    free(a);
    free(b);
    return ok;
}

/**
 * Delete a file.
 * @param path (const char*)
 * @return (bool)
 */
bool os_remove(const char* path) {
    wchar_t* w = wide(path);
    bool ok    = DeleteFileW(w) || failed();
    free(w);
    return ok;
}

/**
 * Delete an empty directory.
 * @param path (const char*)
 * @return (bool)
 */
bool os_remove_dir(const char* path) {
    wchar_t* w = wide(path);
    bool ok    = RemoveDirectoryW(w) || failed();
    free(w);
    return ok;
}

/**
 * Make a directory, which is as private as the one it is in; true when there is one in the end.
 * @param path (const char*)
 * @return (bool)
 */
bool os_make_dir(const char* path) {
    OsStat st;
    wchar_t* w = wide(path);
    bool ok    = CreateDirectoryW(w, NULL) || failed();
    free(w);
    return ok || (os_stat(path, &st) && st.dir);
}

/**
 * Make a directory with those above it.
 * @param path (const char*)
 * @return (bool)
 */
bool os_make_dirs(const char* path) {
    char* d = str_dupz(str_c(path));
    for (char* s = d + 1; *s; s++)
        if (*s == '/' && s[-1] != ':') {
            *s = 0;
            if (!os_exists(d))
                os_make_dir(d);
            *s = '/';
        }
    bool ok = os_make_dir(d);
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
    wchar_t w[MAX_PATH + 2];
    char base[1024];
    u64 r;
    if (!GetTempPathW(ARRAY_LEN(w), w))
        return failed();
    path_out(w, base, sizeof base);
    os_random(&r, sizeof r);
    buf_printf(out, "%s%s%016llx", base, name, (unsigned long long)r);
    buf_putc(out, 0);
    return !os_exists(out->p) && os_make_dir(out->p);
}

/**
 * Tell whether a text looks like a path from the root of a disk.
 * @param s (Str)
 * @return (bool)
 */
bool os_is_path(Str s) {
    return s.n > 2 && ch_alpha(s.p[0]) && s.p[1] == ':' && (s.p[2] == '/' || s.p[2] == '\\');
}

/**
 * Write the absolute path of something that exists, without links and dots.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
bool os_full_path(const char* path, Buf* out) {
    HANDLE h = handle_open(path, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS);
    if (h == INVALID_HANDLE_VALUE)
        return failed();
    DWORD n    = GetFinalPathNameByHandleW(h, NULL, 0, 0);
    wchar_t* w = xcalloc((size_t)n + 2, sizeof *w);
    bool ok    = n && GetFinalPathNameByHandleW(h, w, n + 1, 0);
    size_t cap = (size_t)n * 3 + 4;
    char* s    = xcalloc(1, cap);
    path_out(w, s, cap);
    CloseHandle(h);
    if (ok && str_starts(str_c(s), S("//?/UNC/")))
        buf_printf(out, "//%s", s + 8);
    else if (ok)
        buf_puts(out, str_c(str_starts(str_c(s), S("//?/")) ? s + 4 : s));
    if (ok)
        buf_putc(out, 0);
    free(w);
    free(s);
    return ok;
}

/**
 * Return the attributes of what has a path, of a link itself; INVALID_FILE_ATTRIBUTES: nothing has.
 * @param path (const char*)
 * @return (DWORD)
 */
static DWORD attributes(const char* path) {
    wchar_t* w = wide(path);
    DWORD a    = GetFileAttributesW(w);
    free(w);
    return a;
}

/**
 * Open a plain file below a folder without following any link; -1 when there is none.
 * @param folder (const char*)
 * @param name (const char*)
 * @return (int)
 */
int os_open_inside(const char* folder, const char* name) {
    Buf at    = {0};
    bool ok   = !strpbrk(name, ":\\");
    Str names = str_c(name);
    buf_puts(&at, str_c(folder));
    for (size_t a = 0, b; ok && a < names.n; a = b + 1) {
        for (b = a; b < names.n && names.p[b] != '/';)
            b++;
        buf_putc(&at, '/');
        buf_puts(&at, str_sub(names, a, b));
        buf_putc(&at, 0);
        at.n--;
        const DWORD kind = attributes(at.p);
        ok = kind != INVALID_FILE_ATTRIBUTES && !(kind & FILE_ATTRIBUTE_REPARSE_POINT) &&
             !(kind & FILE_ATTRIBUTE_DIRECTORY) == (b == names.n);
    }
    const int fd = ok && names.n ? os_open(at.p, OS_READ | OS_NOFOLLOW) : -1;
    buf_free(&at);
    return fd;
}

/**
 * Tell whether a path is a folder and no link.
 * @param path (const char*)
 * @return (bool)
 */
bool os_dir_mine(const char* path) {
    const DWORD a = attributes(path);
    return a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY &&
           !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

/**
 * Tell whether files of one folder can be renamed into another: both are on the same disk.
 * @param from (const char*)
 * @param to (const char*)
 * @return (bool)
 */
bool os_can_move(const char* from, const char* to) {
    wchar_t *a = wide(from), *b = wide(to), va[MAX_PATH], vb[MAX_PATH];
    const bool ok = GetVolumePathNameW(a, va, MAX_PATH) && GetVolumePathNameW(b, vb, MAX_PATH) &&
                    !_wcsicmp(va, vb);
    free(a);
    free(b);
    return ok;
}

/**
 * Set the time of a file to now.
 * @param path (const char*)
 * @return (void)
 */
void os_touch(const char* path) {
    HANDLE h = handle_open(path, FILE_WRITE_ATTRIBUTES, OPEN_EXISTING, 0);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    if (h == INVALID_HANDLE_VALUE)
        return;
    SetFileTime(h, NULL, NULL, &now);
    CloseHandle(h);
}

/**
 * Write the stream of a file that tells where it came from.
 * @param path (const char*)
 * @param url (Str) may be empty
 * @return (bool)
 */
static bool zone_write(const char* path, Str url) {
    Buf p = {0}, mark = {0};
    buf_printf(&p, "%s:Zone.Identifier", path);
    buf_putc(&p, 0);
    buf_puts(&mark, S("[ZoneTransfer]\r\nZoneId=3\r\n"));
    if (url.n)
        buf_printf(&mark, "HostUrl=" STR_FMT "\r\n", STR_ARG(url));
    int fd  = os_open(p.p, OS_WRITE | OS_CREATE | OS_EMPTY);
    bool ok = fd >= 0 && os_write(fd, mark.p, mark.n);
    if (fd >= 0)
        os_close(fd);
    buf_free(&p);
    buf_free(&mark);
    return ok;
}

/**
 * Tell whether a text is one of a list, or ends with one of it, in either case.
 * @param s (Str)
 * @param list (const char* const*) ends with NULL
 * @param end (bool) only the end has to match
 * @return (bool)
 */
static bool listed(Str s, const char* const* list, bool end) {
    for (; *list; list++) {
        Str l = str_c(*list);
        if (str_ieq(end && s.n > l.n ? str_sub(s, s.n - l.n, s.n) : s, l))
            return true;
    }
    return false;
}

/**
 * Change a new file's name into one that Windows takes and gives no special meaning.
 * @param name (Buf*) UTF-8 without "/"
 * @return (void)
 */
void os_safe_name(Buf* name) {
    static const char *const
        devices[]      = {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$", NULL},
        *const ports[] = {"com", "lpt", NULL}, *const numbers[] = {"0",        "1",
                                                                   "2",        "3",
                                                                   "4",        "5",
                                                                   "6",        "7",
                                                                   "8",        "9",
                                                                   "\xC2\xB9", "\xC2\xB2",
                                                                   "\xC2\xB3", NULL},
        *const settings[] = {"desktop.ini", "thumbs.db", "autorun.inf", NULL},
        *const loaders[]  = {
            ".lnk", ".url", ".scf", ".local", ".library-ms", ".search-ms", ".searchconnector-ms",
            NULL};
    for (size_t i = 0; i < name->n; i++)
        if ((u8)name->p[i] < 32 || strchr("<>:\"/\\|?*", name->p[i]))
            name->p[i] = '_';
    while (name->n && (name->p[name->n - 1] == '.' || name->p[name->n - 1] == ' '))
        name->n--;
    Str s         = buf_str(name);
    ptrdiff_t dot = str_find(s, S("."));
    Str stem      = str_trim(dot < 0 ? s : str_sub(s, 0, (size_t)dot));
    bool device   = listed(stem, devices, false) || listed(s, settings, false) ||
                    (stem.n > 3 && listed(str_sub(stem, 0, 3), ports, false) &&
                     listed(str_sub(stem, 3, stem.n), numbers, false));
    bool loader   = listed(s, loaders, true) || (str_ends(s, S("}")) && str_find(s, S(".{")) >= 0);
    if (!device && !loader)
        return;
    Buf b = {0};
    buf_puts(&b, device ? S("_") : S(""));
    buf_puts(&b, s);
    buf_puts(&b, loader ? S(".download") : S(""));
    buf_free(name);
    *name = b;
}

/**
 * Mark a file as downloaded: SmartScreen checks programs before their first run, and Office opens
 * documents for reading only.
 * @param fd (int)
 * @param path (const char*)
 * @param program (const char*)
 * @return (bool)
 */
bool os_from_network(int fd, const char* path, const char* program) {
    UNUSED(fd);
    UNUSED(program);
    return zone_write(path, S(""));
}

/**
 * Note where a file came from.
 * @param path (const char*)
 * @param url (Str)
 * @return (void)
 */
void os_came_from(const char* path, Str url) { zone_write(path, url); }

/**
 * Copy an open file to a new one at path, which goes once it is closed; -1 when that fails.
 * @param from (int)
 * @param path (const char*)
 * @return (int) opened for reading
 */
int os_copy_nameless(int from, const char* path) {
    HANDLE h = handle_open(path, GENERIC_READ | GENERIC_WRITE | DELETE, CREATE_NEW,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE);
    if (h == INVALID_HANDLE_VALUE) {
        failed();
        return -1;
    }
    int fd      = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT);
    i64 at      = _lseeki64(from, 0, SEEK_CUR);
    char* chunk = xmalloc(1 << 18);
    ptrdiff_t k = _lseeki64(from, 0, SEEK_SET) == 0 ? 1 : -1;
    while (k > 0 && (k = os_read(from, chunk, 1 << 18)) > 0)
        if (!os_write(fd, chunk, (size_t)k))
            k = -1;
    free(chunk);
    _lseeki64(from, at, SEEK_SET);
    if (k == 0 && _lseeki64(fd, 0, SEEK_SET) == 0)
        return fd;
    os_close(fd);
    return -1;
}

struct OsDir {
    HANDLE h;
    WIN32_FIND_DATAW d;
    bool begun;
    char name[MAX_PATH * 3 + 1];
};

/**
 * Start listing a directory; NULL when it cannot be read.
 * @param path (const char*)
 * @return (OsDir*)
 */
OsDir* os_dir_open(const char* path) {
    OsDir* d = xcalloc(1, sizeof *d);
    Buf all  = {0};
    buf_printf(&all, "%s/*", path);
    buf_putc(&all, 0);
    wchar_t* w = wide(all.p);
    d->h       = FindFirstFileExW(w, FindExInfoBasic, &d->d, FindExSearchNameMatch, NULL,
                                  FIND_FIRST_EX_LARGE_FETCH);
    bool ok    = d->h != INVALID_HANDLE_VALUE || failed();
    free(w);
    buf_free(&all);
    if (ok)
        return d;
    free(d);
    return NULL;
}

/**
 * Return the next name in a directory, valid until the next call, or NULL.
 * @param d (OsDir*)
 * @return (const char*)
 */
const char* os_dir_next(OsDir* d) {
    while (d && (!d->begun || FindNextFileW(d->h, &d->d))) {
        d->begun = true;
        if (!wcscmp(d->d.cFileName, L".") || !wcscmp(d->d.cFileName, L".."))
            continue;
        char* s = narrow(d->d.cFileName);
        snprintf(d->name, sizeof d->name, "%s", s);
        free(s);
        return d->name;
    }
    return NULL;
}

/**
 * End a listing.
 * @param d (OsDir*)
 * @return (void)
 */
void os_dir_close(OsDir* d) {
    if (d)
        FindClose(d->h);
    free(d);
}

/**
 * Write the path of a folder that the user may have moved.
 * @param id (const KNOWNFOLDERID*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool known_folder(const KNOWNFOLDERID* id, char* out, size_t cap) {
    wchar_t* w = NULL;
    bool ok    = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, NULL, &w));
    if (ok)
        path_out(w, out, cap);
    CoTaskMemFree(w);
    return ok;
}

/**
 * Return a standard folder of the user; HOME can put them all below another one.
 * @param f (OsFolder)
 * @return (const char*) valid until this thread asks for the same one
 */
const char* os_folder(OsFolder f) {
    static _Thread_local char out[OS_DOWNLOADS + 1][1024];
    static const char* const below[] = {[OS_HOME]      = "",
                                        [OS_DATA]      = "/AppData/Local/" APP_FOLDER,
                                        [OS_CACHE]     = "/AppData/Local/" APP_FOLDER "/Cache",
                                        [OS_DOWNLOADS] = "/Downloads"};
    char *o                          = out[f], base[900];
    const wchar_t* home              = _wgetenv(L"HOME");
    wchar_t full[600];
    const DWORD n = home && (*home == L'/' || (*home && home[1] == L':'))
                        ? GetFullPathNameW(home, ARRAY_LEN(full), full, NULL)
                        : 0;
    if (n && n < ARRAY_LEN(full)) {
        path_out(full, base, sizeof base);
        snprintf(o, sizeof out[f], "%s%s", base, below[f]);
        return o;
    }
    if (*o)
        return o;
    bool local = f == OS_DATA || f == OS_CACHE;
    if (known_folder(local               ? &FOLDERID_LocalAppData
                     : f == OS_DOWNLOADS ? &FOLDERID_Downloads
                                         : &FOLDERID_Profile,
                     base, sizeof base))
        snprintf(o, sizeof out[f], "%s%s", base, local ? below[f] + 14 : "");
    else
        snprintf(o, sizeof out[f], "C:/Users/Public%s", below[f]);
    return o;
}

/**
 * Return where another browser keeps its files, below the home folder; NULL when it has no place.
 * @param program (const char*)
 * @return (const char*)
 */
const char* os_app_folder(const char* program) {
    static const char* const places[][2] = {
        {"Arc", "AppData/Local/Packages/TheBrowserCompany.Arc_ttt1ap7aakyb4/LocalCache/Local/"
                "Arc"},
        {"Brave", "AppData/Local/BraveSoftware/Brave-Browser/User Data"},
        {"Chrome", "AppData/Local/Google/Chrome/User Data"},
        {"Edge", "AppData/Local/Microsoft/Edge/User Data"},
        {"Firefox", "AppData/Roaming/Mozilla/Firefox"},
        {"Helium", "AppData/Local/imput/Helium/User Data"},
        {"Vivaldi", "AppData/Local/Vivaldi/User Data"},
        {"Zen", "AppData/Roaming/zen"},
    };
    for (size_t i = 0; i < ARRAY_LEN(places); i++)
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
 * Allocate n bytes at a multiple of align, a power of two; NULL when that fails.
 * @param n (size_t)
 * @param align (size_t)
 * @return (void*)
 */
void* os_block_new(size_t n, size_t align) { return _aligned_malloc(n, align); }

/**
 * Free memory of os_block_new.
 * @param p (void*)
 * @return (void)
 */
void os_block_free(void* p) { _aligned_free(p); }

/**
 * Get n bytes of zeroed pages at a multiple of align, a power of two; NULL when that fails.
 * @param n (size_t)
 * @param align (size_t)
 * @return (void*)
 */
void* os_mem_new(size_t n, size_t align) {
    if (align <= 65536)
        return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    for (int i = 0; i < 100; i++) {
        char* m = VirtualAlloc(NULL, n + align, MEM_RESERVE, PAGE_NOACCESS);
        if (!m)
            return NULL;
        char* at = (char*)(((uintptr_t)m + align - 1) & ~(uintptr_t)(align - 1));
        VirtualFree(m, 0, MEM_RELEASE);
        if ((at = VirtualAlloc(at, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))
            return at;
    }
    return NULL;
}

/**
 * Give back memory of os_mem_new or os_mem_reserve.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_free(void* p, size_t n) {
    UNUSED(n);
    VirtualFree(p, 0, MEM_RELEASE);
}

/**
 * Let the system take the pages of a block, which keeps its addresses.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_idle(void* p, size_t n) { DiscardVirtualMemory(p, n); }

/**
 * Pages come back by themselves.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_mem_use(void* p, size_t n) {
    UNUSED(p);
    UNUSED(n);
}

/**
 * Reserve addresses without memory behind them; NULL when that fails.
 * @param n (size_t)
 * @return (void*)
 */
void* os_mem_reserve(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_NOACCESS); }

/**
 * Put zeroed memory behind reserved addresses.
 * @param p (void*)
 * @param n (size_t)
 * @return (bool)
 */
bool os_mem_commit(void* p, size_t n) {
    return !n || VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE);
}

/**
 * Return pages of freed memory to the system.
 * @return (void)
 */
void os_mem_trim(void) { _heapmin(); }

/**
 * There is no memory for machine code to round to.
 * @return (size_t)
 */
size_t os_code_unit(void) { return 64; }

/**
 * Return NULL: machine code is made on macOS only so far.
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

/**
 * Refuse: there is no such memory.
 * @param f (u64 (*)(u64 pc, const u64* regs, u64 at))
 * @return (bool)
 */
bool os_code_faults(u64 (*f)(u64 pc, const u64* regs, u64 at)) { return false; }

typedef struct Warning {
    HANDLE low;
    void (*f)(void* ud);
} Warning;

/**
 * Thread: pass on when the system runs low on memory, and wait until that is over.
 * @param arg (void*) a Warning
 * @return (void*)
 */
static void* watch_memory(void* arg) {
    enum { LOOK_MS = 5000 };

    const Warning* w = arg;
    while (WaitForSingleObject(w->low, INFINITE) == WAIT_OBJECT_0) {
        w->f(NULL);
        for (BOOL low = TRUE; low;) {
            Sleep(LOOK_MS);
            if (!QueryMemoryResourceNotification(w->low, &low))
                return NULL;
        }
    }
    return NULL;
}

/**
 * Have a function called whenever the system runs low on memory.
 * @param f (void (*)(void* ud))
 * @return (void)
 */
void os_mem_warn(void (*f)(void* ud)) {
    static Warning w;
    w = (Warning){CreateMemoryResourceNotification(LowMemoryResourceNotification), f};
    if (w.low)
        os_thread(watch_memory, &w, 0);
}

/**
 * Return the memory that this process has for itself.
 * @return (u64)
 */
u64 os_mem_used(void) {
    PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof m))
        return 0;
    return m.PrivateUsage ? m.PrivateUsage : m.WorkingSetSize;
}

/**
 * Sealed processes may name their threads on this system: nothing to do.
 * @return (void)
 */
void os_threads_unnamed(void) {}

/**
 * Name the calling thread for debuggers.
 * @param name (const char*)
 * @return (void)
 */
void os_thread_name(const char* name) { pthread_setname_np(pthread_self(), name); }

/**
 * Make a timer that is exact; NULL when this Windows has none.
 * @return (HANDLE)
 */
static HANDLE timer_new(void) {
    enum { HIGH_RESOLUTION = 2 };

    return CreateWaitableTimerExW(NULL, NULL, HIGH_RESOLUTION, TIMER_ALL_ACCESS);
}

/**
 * Wait for an object.
 * @param h (HANDLE) or NULL to wait for the time alone
 * @param ms (f64)
 * @return (bool) whether the object was ready
 */
static bool wait_for(HANDLE h, f64 ms) {
    static _Thread_local HANDLE timer;
    if (h && (ms <= 0 || WaitForSingleObject(h, 0) == WAIT_OBJECT_0))
        return WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    if (!timer && ms > 0 && ms < 100)
        timer = timer_new();
    LARGE_INTEGER due = {.QuadPart = ms < 100 ? -(i64)(ms * 1e4) : 0};
    if (ms > 0 && ms < 100 && timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
        HANDLE both[2] = {timer, h};
        return WaitForMultipleObjects(h ? 2 : 1, both, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
    }
    DWORD limit = ms < 3600e3 ? (DWORD)MAX(0, ceil(ms)) : INFINITE;
    if (!h) {
        Sleep(limit);
        return false;
    }
    return WaitForSingleObject(h, limit) == WAIT_OBJECT_0;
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
 * Return the ends of the stack of the calling thread, without the pages that catch its overflow.
 * @param low (char**)
 * @param high (char**)
 * @return (void)
 */
void os_stack_bounds(char** low, char** high) {
    ULONG_PTR a, b;
    GetCurrentThreadStackLimits(&a, &b);
    *low  = (char*)a + 32768;
    *high = (char*)b;
}

/**
 * Let the calling thread sleep.
 * @param ms (f64)
 * @return (void)
 */
void os_sleep(f64 ms) {
    const f64 end = now_ms() + ms;
    do
        wait_for(NULL, ms);
    while ((ms = end - now_ms()) > 0);
}

/**
 * Return how many processors are in use, at least 1.
 * @return (int)
 */
int os_cpus(void) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (int)n : 1;
}

/**
 * Return how many processors run at full speed: those of the best class of efficiency.
 * @return (int)
 */
int os_fast_cpus(void) {
    DWORD size = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &size);
    u8* all  = xmalloc(size + 1);
    int fast = 0, best = -1;
    typedef SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Info;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, (Info*)(void*)all, &size))
        for (DWORD i = 0; i < size; i += ((Info*)(void*)(all + i))->Size) {
            int class = ((Info*)(void*)(all + i))->Processor.EfficiencyClass;
            fast      = class > best ? 1 : fast + (class == best);
            best      = MAX(best, class);
        }
    free(all);
    return fast ? fast : os_cpus();
}

/**
 * Do nothing: the scheduler favors the program in front by itself.
 * @return (void)
 */
void os_thread_urgent(void) {}

/**
 * Do nothing: there is no fork().
 * @param in_child (void (*)(void))
 * @return (void)
 */
void os_forked(void (*in_child)(void)) { UNUSED(in_child); }

/**
 * Return a monotonic time in milliseconds that goes on while the machine sleeps.
 * @return (f64)
 */
f64 os_clock_awake(void) { return (f64)GetTickCount64(); }

/**
 * Return a monotonic time in milliseconds; it stands still while the machine sleeps.
 * @return (f64)
 */
f64 os_clock(void) {
    if (unbiased_time) {
        ULONGLONG t;
        unbiased_time(&t);
        return (f64)t / 1e4;
    }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (f64)t.QuadPart / ticks_per_ms;
}

/**
 * Split a time into the fields of local time.
 * @param t (time_t)
 * @param out (struct tm*)
 * @return (bool)
 */
bool os_local_time(time_t t, struct tm* out) {
    const i64 age = 146097LL * 86400;
    i64 ages      = 0;
    if (t < 86400 || t >= 2 * age) {
        ages = (t - 86400) / age - (t < 86400);
        t -= ages * age;
    }
    if (ages < -10000000 / 400 || ages > 10000000 / 400 || localtime_s(out, &t))
        return false;
    out->tm_year += (int)ages * 400;
    return true;
}

/**
 * Find the IANA name of the system's time zone, for its zone as Windows calls it.
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
bool os_zone_name(char* out, size_t cap) {
    DYNAMIC_TIME_ZONE_INFORMATION z;
    char key[256];
    *out = 0;
    if (GetDynamicTimeZoneInformation(&z) == TIME_ZONE_ID_INVALID)
        return false;
    path_out(z.TimeZoneKeyName, key, sizeof key);
    for (const TzWindows* w = tz_windows; w->windows; w++)
        if (!strcmp(w->windows, key))
            snprintf(out, cap, "%s", w->iana);
    return *out;
}

/**
 * Give out the TZif data of a zone, which Windows does not have, or read a file with it.
 * @param zone (const char*) a name without "..", or an absolute path
 * @param out (Buf*)
 * @return (bool)
 */
bool os_zone_file(const char* zone, Buf* out) {
    if (*zone == '/' || (*zone && zone[1] == ':'))
        return !strstr(zone, "..") && file_read(zone, out);
    for (const TzZone* z = tz_zones; z->name; z++)
        if (!strcmp(z->name, zone)) {
            buf_put(out, (const char*)tz_data + z->at, z->size);
            return true;
        }
    return false;
}

/**
 * Fill memory with random bytes fit for secrets.
 * @param p (void*)
 * @param n (size_t)
 * @return (void)
 */
void os_random(void* p, size_t n) {
    for (u8* at = p; n;) {
        ULONG k = (ULONG)MIN(n, 1u << 30);
        if (BCryptGenRandom(NULL, at, k, BCRYPT_USE_SYSTEM_PREFERRED_RNG))
            panic("no random numbers");
        at += k, n -= k;
    }
}

/**
 * Start the network functions of Windows.
 * @return (void)
 */
static void net_start(void) {
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
}

/**
 * Start the network functions at their first use.
 * @return (void)
 */
static void net_ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, net_start);
}

/**
 * Return the errno value for an error of Winsock.
 * @param e (int)
 * @return (int)
 */
static int net_errno(int e) {
    static const struct {
        u16 win, c;
    } map[] = {{WSAEWOULDBLOCK, EAGAIN},
               {WSAEINPROGRESS, EINPROGRESS},
               {WSAECONNREFUSED, ECONNREFUSED},
               {WSAECONNRESET, ECONNRESET},
               {WSAECONNABORTED, ECONNABORTED},
               {WSAETIMEDOUT, ETIMEDOUT},
               {WSAEHOSTUNREACH, EHOSTUNREACH},
               {WSAENETUNREACH, ENETUNREACH},
               {WSAENETDOWN, ENETDOWN},
               {WSAEADDRINUSE, EADDRINUSE},
               {WSAEADDRNOTAVAIL, EADDRNOTAVAIL},
               {WSAENOTCONN, ENOTCONN},
               {WSAESHUTDOWN, EPIPE},
               {WSAEACCES, EACCES},
               {WSAEAFNOSUPPORT, EAFNOSUPPORT},
               {WSAENOBUFS, ENOBUFS},
               {WSAEMFILE, EMFILE},
               {WSAEINTR, EINTR}};

    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        if (map[i].win == e)
            return map[i].c;
    return e ? EIO : 0;
}

/**
 * Ask the resolver of the system for the addresses of a host, in its order; may block for long.
 * @param host (const char*)
 * @param out (OsAddr*)
 * @param max (size_t)
 * @param n (size_t*)
 * @return (OsLookup)
 */
OsLookup os_lookup(const char* host, OsAddr* out, size_t max, size_t* n) {
    net_ready();
    ADDRINFOW hints = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_ADDRCONFIG}, *res = NULL;
    wchar_t* w = widen(host);
    int e      = GetAddrInfoW(w, NULL, &hints, &res);
    if (e == WSANO_DATA || e == WSAHOST_NOT_FOUND) {
        hints.ai_flags = 0;
        if (!strcmp(host, "localhost"))
            e = GetAddrInfoW(w, NULL, &hints, &res);
    }
    free(w);
    *n = 0;
    for (ADDRINFOW* a = e ? NULL : res; a && *n < max; a = a->ai_next)
        *n += os_addr_out(a->ai_addr, &out[*n]);
    if (res)
        FreeAddrInfoW(res);
    return !e ? OS_LOOKUP_OK : e == WSATRY_AGAIN ? OS_LOOKUP_AGAIN : OS_LOOKUP_NONE;
}

/**
 * Make a socket that child processes do not get; INVALID_SOCKET when it fails.
 * @param family (int)
 * @return (SOCKET)
 */
static SOCKET sock_new(int family) {
    net_ready();
    SOCKET s = WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    BOOL one = TRUE;
    if (s != INVALID_SOCKET)
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
    return s;
}

/**
 * Have the system look now and then whether the other side of a connection is still there.
 * @param s (int)
 * @return (void)
 */
void os_sock_keep(int s) {
    struct tcp_keepalive kal = {1, 45000, 5000};
    DWORD got;
    WSAIoctl((SOCKET)s, SIO_KEEPALIVE_VALS, &kal, sizeof kal, NULL, 0, &got, NULL, NULL);
}

/**
 * Open a socket for datagrams of anybody; -1 when that fails.
 * @param a (const OsAddr*)
 * @return (int)
 */
int os_open_udp(const OsAddr* a) {
    SockAddr sa;
    const int len = os_addr_in(a, &sa);
    net_ready();
    const SOCKET s = WSASocketW(sa.any.sa_family, SOCK_DGRAM, IPPROTO_UDP, NULL, 0,
                                WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    const BOOL one = TRUE;
    BOOL off       = FALSE;
    DWORD got;
    if (s == INVALID_SOCKET)
        return -1;
    os_sock_no_wait((int)s);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&one, sizeof one);
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &got, NULL, NULL);
    if (bind(s, &sa.any, len)) {
        closesocket(s);
        return -1;
    }
    return (int)s;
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
    int len = sizeof sa;
    int k   = recvfrom((SOCKET)s, p, (int)MIN(n, 65536u), 0, &sa.any, &len);
    if (k < 0 && WSAGetLastError() == WSAEMSGSIZE)
        k = (int)MIN(n, 65536u);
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
    const int len = os_addr_in(to, &sa);
    return sendto((SOCKET)s, p, (int)MIN(n, 65536u), 0, &sa.any, len);
}

/**
 * Tell which address of this computer a socket has.
 * @param s (int)
 * @param out (OsAddr*)
 * @return (bool)
 */
bool os_sock_own(int s, OsAddr* out) {
    SockAddr sa;
    int len = sizeof sa;
    return getsockname((SOCKET)s, &sa.any, &len) == 0 && os_addr_out(&sa.any, out);
}

/**
 * Tell who is at the other end of a connection.
 * @param s (int)
 * @param out (OsAddr*)
 * @return (bool)
 */
bool os_sock_peer(int s, OsAddr* out) {
    SockAddr sa;
    int len = sizeof sa;
    return getpeername((SOCKET)s, &sa.any, &len) == 0 && os_addr_out(&sa.any, out);
}

/**
 * Take the network of an adapter, when it is one that reaches others nearby through a router.
 * @param a (const IP_ADAPTER_ADDRESSES*)
 * @param out (OsNear*)
 * @return (bool)
 */
static bool adapter_near(const IP_ADAPTER_ADDRESSES* a, OsNear* out) {
    MIB_IPNET_ROW2 row = {0};
    const bool nearby  = a->IfType == IF_TYPE_ETHERNET_CSMACD || a->IfType == IF_TYPE_IEEE80211;
    if (!nearby || a->OperStatus != IfOperStatusUp || !a->FirstGatewayAddress ||
        !a->FirstUnicastAddress ||
        !os_addr_out(a->FirstGatewayAddress->Address.lpSockaddr, &out->router) ||
        !os_addr_out(a->FirstUnicastAddress->Address.lpSockaddr, &out->me) || out->me.v6 ||
        out->router.v6)
        return false;
    out->me.port = out->router.port = 0;
    out->all                        = out->me;
    for (int bit = a->FirstUnicastAddress->OnLinkPrefixLength; bit < 32; bit++)
        out->all.ip[bit / 8] |= (u8)(0x80 >> bit % 8);
    out->bits                   = a->FirstUnicastAddress->OnLinkPrefixLength;
    row.InterfaceLuid           = a->Luid;
    row.Address.Ipv4.sin_family = AF_INET;
    memcpy(&row.Address.Ipv4.sin_addr, out->router.ip, 4);
    if (GetIpNetEntry2(&row) != NO_ERROR || row.PhysicalAddressLength != 6)
        return false;
    memcpy(out->mac, row.PhysicalAddress, 6);
    return true;
}

/**
 * Tell which local network this computer is in, passing over a VPN.
 * @param out (OsNear*)
 * @return (bool)
 */
bool os_near(OsNear* out) {
    const ULONG flags          = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST |
                                 GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG n                    = 64 << 10;
    IP_ADAPTER_ADDRESSES* list = xmalloc(n);
    ULONG e                    = GetAdaptersAddresses(AF_INET, flags, NULL, list, &n);
    bool found                 = false;
    if (e == ERROR_BUFFER_OVERFLOW) {
        list = xrealloc(list, n);
        e    = GetAdaptersAddresses(AF_INET, flags, NULL, list, &n);
    }
    for (const IP_ADAPTER_ADDRESSES* a = e ? NULL : list; a && !found; a = a->Next) {
        *out  = (OsNear){0};
        found = adapter_near(a, out);
    }
    free(list);
    return found;
}

/**
 * Begin a connection that is told of by a loop; -1 with an errno value in *error.
 * @param a (const OsAddr*)
 * @param error (int*)
 * @return (int)
 */
int os_connect(const OsAddr* a, int* error) {
    SockAddr sa;
    int len  = os_addr_in(a, &sa);
    SOCKET s = sock_new(sa.any.sa_family);
    if (s == INVALID_SOCKET) {
        *error = os_net_error();
        return -1;
    }
    u_long on = 1;
    ioctlsocket(s, (long)FIONBIO, &on);
    os_sock_keep((int)s);
    if (connect(s, &sa.any, len) && WSAGetLastError() != WSAEWOULDBLOCK) {
        *error = os_net_error();
        closesocket(s);
        return -1;
    }
    return (int)s;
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
    int len = os_addr_in(a, &sa);
    net_ready();
    SOCKET s  = WSASocketW(sa.any.sa_family, SOCK_DGRAM, IPPROTO_UDP, NULL, 0,
                           WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    DWORD one = 1;
    int room  = 2 << 20;
    u_long on = 1;
    if (s == INVALID_SOCKET) {
        *error = os_net_error();
        return -1;
    }
    ioctlsocket(s, (long)FIONBIO, &on);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&room, sizeof room);
    setsockopt(s, a->v6 ? IPPROTO_IPV6 : IPPROTO_IP, a->v6 ? IPV6_DONTFRAG : IP_DONTFRAGMENT,
               (const char*)&one, sizeof one);
    if (connect(s, &sa.any, len)) {
        *error = os_net_error();
        closesocket(s);
        return -1;
    }
    return (int)s;
}

/**
 * Tell what became of os_connect after an event of the socket.
 * @param ev (const OsEvent*)
 * @return (int) 0: connected, EINPROGRESS: not yet, else the errno value of the failure
 */
int os_connect_result(const OsEvent* ev) {
    SockAddr peer;
    int len = sizeof peer;
    if (ev->error)
        return ev->error;
    return getpeername((SOCKET)ev->s, &peer.any, &len) ? EINPROGRESS : 0;
}

/**
 * Listen for connections; -1 with errno when that fails.
 * @param a (OsAddr*) with port 0 it gets the one that was chosen
 * @return (int)
 */
int os_listen(OsAddr* a) {
    SockAddr sa;
    int len  = os_addr_in(a, &sa);
    SOCKET s = sock_new(sa.any.sa_family);
    if (s == INVALID_SOCKET)
        return -1;
    if (bind(s, &sa.any, len) || listen(s, 128) || getsockname(s, &sa.any, &len)) {
        errno = os_net_error();
        closesocket(s);
        return -1;
    }
    os_addr_out(&sa.any, a);
    return (int)s;
}

/**
 * Wait for a connection to a listening socket; -1 when that was closed.
 * @param s (int)
 * @return (int)
 */
int os_accept(int s) {
    SOCKET c = accept((SOCKET)s, NULL, NULL);
    BOOL one = TRUE;
    if (c == INVALID_SOCKET)
        return -1;
    SetHandleInformation((HANDLE)c, HANDLE_FLAG_INHERIT, 0);
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
    return (int)c;
}

/**
 * Have a socket never wait: what would is -1 with EAGAIN.
 * @param s (int)
 * @return (void)
 */
void os_sock_no_wait(int s) {
    u_long on = 1;
    ioctlsocket((SOCKET)s, (long)FIONBIO, &on);
}

/**
 * Receive up to n bytes: how many, 0 when the other side has ended, -1: see os_net_error.
 * @param s (int)
 * @param p (void*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_recv(int s, void* p, size_t n) { return recv((SOCKET)s, p, (int)MIN(n, 1u << 30), 0); }

/**
 * Send up to n bytes: how many were taken, -1: see os_net_error.
 * @param s (int)
 * @param p (const void*)
 * @param n (size_t)
 * @return (ptrdiff_t)
 */
ptrdiff_t os_send(int s, const void* p, size_t n) {
    return send((SOCKET)s, p, (int)MIN(n, 1u << 30), 0);
}

/**
 * Wait until a socket has input or takes output.
 * @param s (int)
 * @param write (bool)
 * @param ms (f64) negative: for ever
 * @return (bool) false when the time ran out
 */
bool os_sock_wait(int s, bool write, f64 ms) {
    WSAPOLLFD f = {.fd = (SOCKET)s, .events = write ? POLLWRNORM : POLLRDNORM};
    return WSAPoll(&f, 1, ms < 0 ? -1 : (int)ceil(MIN(ms, 1e9))) > 0;
}

/**
 * Tell the other side that nothing more will be sent; it can still send.
 * @param s (int)
 * @return (void)
 */
void os_sock_finish(int s) { shutdown((SOCKET)s, SD_SEND); }

/**
 * Close a socket.
 * @param s (int)
 * @return (void)
 */
void os_sock_close(int s) { closesocket((SOCKET)s); }

/**
 * Return why the last network call of this thread failed, as an errno value.
 * @return (int)
 */
int os_net_error(void) { return net_errno(WSAGetLastError()); }

/**
 * Forget the last error, for calls that leave it alone when they succeed.
 * @return (void)
 */
void os_net_error_clear(void) { WSASetLastError(0); }

typedef struct Watched {
    int s;
    void* ud;
} Watched;

struct OsLoop {
    HANDLE news;
    atomic_bool woken;
    VEC(Watched) all;
    size_t next;
};

/**
 * Make an event loop; NULL when the system refuses.
 * @return (OsLoop*)
 */
OsLoop* os_loop_new(void) {
    HANDLE h = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!h)
        return NULL;
    OsLoop* l = xcalloc(1, sizeof *l);
    l->news   = h;
    return l;
}

/**
 * Free a loop.
 * @param l (OsLoop*)
 * @return (void)
 */
void os_loop_free(OsLoop* l) {
    CloseHandle(l->news);
    vec_free(&l->all);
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
    vec_push(&l->all, ((Watched){s, ud}));
    WSAEventSelect((SOCKET)s, l->news, FD_READ | FD_WRITE | FD_CONNECT | FD_ACCEPT | FD_CLOSE);
}

/**
 * Watch a socket no longer.
 * @param l (OsLoop*)
 * @param s (int)
 * @return (void)
 */
void os_loop_remove(OsLoop* l, int s) {
    for (size_t i = 0; i < l->all.n; i++)
        if (l->all.p[i].s == s) {
            l->all.p[i] = l->all.p[--l->all.n];
            WSAEventSelect((SOCKET)s, NULL, 0);
            return;
        }
}

/**
 * Make os_loop_wait return, from any thread.
 * @param l (OsLoop*)
 * @return (void)
 */
void os_loop_wake(OsLoop* l) {
    atomic_store(&l->woken, true);
    SetEvent(l->news);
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
    if (!wait_for(l->news, ms))
        return 0;
    int n = 0;
    ResetEvent(l->news);
    if (atomic_exchange(&l->woken, false))
        out[n++] = (OsEvent){.s = -1};
    size_t asked = 0;
    for (; asked < l->all.n && n < max; asked++) {
        const Watched* w = &l->all.p[(l->next + asked) % l->all.n];
        WSANETWORKEVENTS e;
        if (WSAEnumNetworkEvents((SOCKET)w->s, NULL, &e) || !e.lNetworkEvents)
            continue;
        int bad = e.lNetworkEvents & FD_CONNECT ? e.iErrorCode[FD_CONNECT_BIT] : 0;
        out[n++] =
            (OsEvent){.ud       = w->ud,
                      .s        = w->s,
                      .readable = bad || (e.lNetworkEvents & (FD_READ | FD_ACCEPT | FD_CLOSE)),
                      .writable = bad || (e.lNetworkEvents & (FD_WRITE | FD_CONNECT | FD_CLOSE)),
                      .error    = net_errno(bad)};
    }
    l->next = l->all.n ? (l->next + asked) % l->all.n : 0;
    if (asked < l->all.n)
        SetEvent(l->news);
    return n;
}

/**
 * Make a bell, which is an event object here.
 * @param b (OsBell*)
 * @return (bool)
 */
bool os_bell_new(OsBell* b) {
    int h = (int)(intptr_t)CreateEventW(NULL, TRUE, FALSE, NULL);
    *b    = (OsBell){h, h};
    return h != 0;
}

/**
 * Free a bell that nobody waits for any more.
 * @param b (OsBell*)
 * @return (void)
 */
void os_bell_free(OsBell* b) { CloseHandle((HANDLE)(intptr_t)b->fd); }

/**
 * Ring a bell from any thread; it rings on until os_bell_quiet.
 * @param b (const OsBell*)
 * @return (void)
 */
void os_bell_ring(const OsBell* b) { SetEvent((HANDLE)(intptr_t)b->ring_fd); }

/**
 * Silence a bell.
 * @param b (const OsBell*)
 * @return (void)
 */
void os_bell_quiet(const OsBell* b) { ResetEvent((HANDLE)(intptr_t)b->fd); }

/**
 * Wait for one of several bells.
 * @param fds (const int*)
 * @param n (int) 8 at most
 * @param ms (f64)
 * @return (bool) whether one rang
 */
bool os_bells_wait(const int* fds, int n, f64 ms) {
    HANDLE h[8];
    for (int i = 0; i < n; i++)
        h[i] = (HANDLE)(intptr_t)fds[i];
    return WaitForMultipleObjects((DWORD)n, h, FALSE,
                                  ms < 0 || ms > 1e9 ? INFINITE : (DWORD)ceil(ms)) <
           WAIT_OBJECT_0 + (DWORD)n;
}

/**
 * Wait for a bell.
 * @param fd (int)
 * @param ms (f64)
 * @return (bool) whether it rang
 */
bool os_bell_wait(int fd, f64 ms) { return wait_for((HANDLE)(intptr_t)fd, ms); }

/**
 * Tell whether a list of the proxy settings leaves a host out.
 * @param list (Str) names with "*", separated by ";" or a space; <local>: names without a dot
 * @param host (Str)
 * @return (bool)
 */
static bool proxy_exception(Str list, Str host) {
    for (size_t i = 0; i < list.n;) {
        size_t end = i;
        while (end < list.n && list.p[end] != ';' && list.p[end] != ' ')
            end++;
        Str r = str_sub(list, i, end);
        i     = end + 1;
        if (str_ieq(r, S("<local>")) && str_find(host, S(".")) < 0)
            return true;
        ptrdiff_t star = str_find(r, S("*"));
        Str a          = star < 0 ? r : str_sub(r, 0, (size_t)star),
            b          = star < 0 ? S("") : str_sub(r, (size_t)star + 1, r.n);
        if (r.n && (star < 0 ? str_ieq(host, r) || os_proxy_within(r, host)
                             : host.n >= a.n + b.n && str_ieq(str_sub(host, 0, a.n), a) &&
                                   str_ieq(str_sub(host, host.n - b.n, host.n), b)))
            return true;
    }
    return false;
}

/**
 * Find the entry for a kind of address in the proxy setting: one for all, or "http=a:1;https=b:2".
 * @param s (Str)
 * @param key (Str) with "="
 * @return (Str) empty when there is none
 */
static Str proxy_entry(Str s, Str key) {
    if (str_find(s, S("=")) < 0)
        return str_eq(key, S("socks=")) ? S("") : s;
    ptrdiff_t at = str_find(s, key);
    if (at < 0 || (at && s.p[at - 1] != ';' && s.p[at - 1] != ' '))
        return S("");
    s          = str_sub(s, (size_t)at + key.n, s.n);
    size_t end = 0;
    while (end < s.n && s.p[end] != ';' && s.p[end] != ' ')
        end++;
    return str_sub(s, 0, end);
}

enum { SEARCH_MS = 10000, SEARCH_HOLDS_MS = 300000, SEARCH_AGAIN_MS = 5000 };

static struct {
    SRWLOCK lock;
    bool runs, known, late;
    bool script;
    f64 since, until;
    u32 round;
    char url[1024];
    HANDLE watch;
} g_search = {.lock = SRWLOCK_INIT};

/**
 * Thread: have Windows ask DHCP and the name server for a script.
 * @param ud (void*)
 * @return (void*)
 */
static void* search_main(void* ud) {
    LPWSTR url       = NULL;
    const bool found = WinHttpDetectAutoProxyConfigUrl(
        WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A, &url);
    const bool none = !found && GetLastError() == ERROR_WINHTTP_AUTODETECTION_FAILED;
    char* at        = found && url ? narrow(url) : NULL;
    GlobalFree(url);
    AcquireSRWLockExclusive(&g_search.lock);
    g_search.round += g_search.known && strcmp(g_search.url, at ? at : "") != 0;
    snprintf(g_search.url, sizeof g_search.url, "%s", at ? at : "");
    g_search.round += g_search.late || (g_search.known && g_search.script == none);
    g_search.script = !none;
    g_search.known  = true;
    free(at);
    g_search.runs = g_search.late = false;
    g_search.until                = now_ms() + (found || none ? SEARCH_HOLDS_MS : SEARCH_AGAIN_MS);
    ReleaseSRWLockExclusive(&g_search.lock);
    return NULL;
}

/**
 * This computer has a new address, perhaps in another network: what the last one said is void.
 * @param ud (PVOID)
 * @param row (PMIB_UNICASTIPADDRESS_ROW)
 * @param what (MIB_NOTIFICATION_TYPE)
 * @return (void)
 */
static void WINAPI on_address(PVOID ud, PMIB_UNICASTIPADDRESS_ROW row, MIB_NOTIFICATION_TYPE what) {
    if (what != MibAddInstance)
        return;
    AcquireSRWLockExclusive(&g_search.lock);
    g_search.until = 0;
    if (!g_search.script)
        g_search.known = false;
    ReleaseSRWLockExclusive(&g_search.lock);
}

/**
 * Tell what the network says without waiting, and have it asked when that is nothing or old.
 * @param out (OsProxy*) gets script and pending
 * @return (void)
 */
static void search(OsProxy* out) {
    const f64 now = now_ms();
    AcquireSRWLockExclusive(&g_search.lock);
    if (!g_search.watch)
        NotifyUnicastIpAddressChange(AF_UNSPEC, on_address, NULL, FALSE, &g_search.watch);
    if (!g_search.runs && now >= g_search.until) {
        g_search.since = now;
        g_search.runs  = os_thread(search_main, NULL, 0);
    }
    out->script  = !g_search.known || g_search.script;
    out->pending = !g_search.known && g_search.runs && now - g_search.since < SEARCH_MS;
    if (g_search.known && g_search.script)
        memcpy(out->url, g_search.url, sizeof out->url);
    g_search.late |= !g_search.known && !out->pending;
    ReleaseSRWLockExclusive(&g_search.lock);
}

/**
 * Read the address of a proxy, with or without a scheme and a port.
 * @param e (Str)
 * @param socks (bool) it is one of SOCKS
 * @param out (OsProxy*) gets it, or script when it cannot be read
 * @return (void)
 */
static void read_proxy(Str e, bool socks, OsProxy* out) {
    const ptrdiff_t scheme = str_find(e, S("://"));
    if (scheme >= 0)
        e = str_sub(e, (size_t)scheme + 3, e.n);
    size_t colon = e.n;
    while (colon && e.p[colon - 1] != ':' && e.p[colon - 1] != ']')
        colon--;
    const bool port = colon && e.p[colon - 1] == ':';
    const Str name  = port ? str_sub(e, 0, colon - 1) : e;
    out->script     = true;
    if (!name.n || name.n >= sizeof out->host)
        return;
    memcpy(out->host, name.p, name.n);
    out->port   = port ? atoi(e.p + colon) : socks ? 1080 : 80;
    out->script = out->port <= 0 || out->port > 65535;
    if (!out->script)
        out->kind = socks ? OS_PROXY_SOCKS5 : OS_PROXY_HTTP;
}

/**
 * Find the proxy that the settings of the system name for a host.
 * @param tls (bool)
 * @param host (const char*)
 * @param out (OsProxy*)
 * @return (void)
 */
void os_proxy(bool tls, const char* host, OsProxy* out) {
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG c = {0};
    *out                                   = (OsProxy){0};
    if (!WinHttpGetIEProxyConfigForCurrentUser(&c))
        return;
    char *all        = c.lpszProxy ? narrow(c.lpszProxy) : NULL,
         *not_for    = c.lpszProxyBypass ? narrow(c.lpszProxyBypass) : NULL;
    Str e            = proxy_entry(str_c(all), tls ? S("https=") : S("http="));
    const bool socks = !e.n;
    if (socks)
        e = proxy_entry(str_c(all), S("socks="));
    if (e.n && !proxy_exception(str_c(not_for), str_c(host)))
        read_proxy(e, socks, out);
    if (!out->kind && !out->script) {
        char* at    = c.lpszAutoConfigUrl ? narrow(c.lpszAutoConfigUrl) : NULL;
        out->script = at && *at;
        snprintf(out->url, sizeof out->url, "%s", at ? at : "");
        free(at);
        if (!out->script && c.fAutoDetect)
            search(out);
    }
    free(all);
    free(not_for);
    GlobalFree(c.lpszProxy);
    GlobalFree(c.lpszProxyBypass);
    GlobalFree(c.lpszAutoConfigUrl);
}

/**
 * Return a number that is another one after the settings for proxies have changed; they are looked
 * at once a second at most.
 * @return (u32)
 */
u32 os_proxy_round(void) {
    static SRWLOCK lock = SRWLOCK_INIT;
    static f64 looked;
    static u64 last;
    static u32 round;
    AcquireSRWLockExclusive(&lock);
    if (!looked || now_ms() - looked >= 1000) {
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG c = {0};
        u64 now                                = 0;
        if (WinHttpGetIEProxyConfigForCurrentUser(&c)) {
            now                        = c.fAutoDetect;
            const wchar_t* const all[] = {c.lpszProxy, c.lpszProxyBypass, c.lpszAutoConfigUrl};
            for (size_t i = 0; i < ARRAY_LEN(all); i++)
                now = now * 31 +
                      (all[i] ? str_hash(str_n((const char*)all[i], wcslen(all[i]) * 2)) : 1);
            GlobalFree(c.lpszProxy);
            GlobalFree(c.lpszProxyBypass);
            GlobalFree(c.lpszAutoConfigUrl);
        }
        round += now != last;
        last   = now;
        looked = now_ms();
    }
    AcquireSRWLockShared(&g_search.lock);
    const u32 r = round + g_search.round;
    ReleaseSRWLockShared(&g_search.lock);
    ReleaseSRWLockExclusive(&lock);
    return r;
}

/**
 * Tell of the root certificates in the store of Windows, those of the user and of the company.
 * @param file (void (*)(void* ud, const char* path))
 * @param der (bool (*)(void* ud, Str cert))
 * @param ud (void*)
 * @return (void)
 */
void os_roots(void (*file)(void* ud, const char* path), bool (*der)(void* ud, Str cert), void* ud) {
    UNUSED(file);
    HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
    PCCERT_CONTEXT c = NULL;
    while (store && (c = CertEnumCertificatesInStore(store, c)))
        der(ud, str_n((const char*)c->pbCertEncoded, c->cbCertEncoded));
    if (store)
        CertCloseStore(store, 0);
}

typedef struct TrustJob {
    Str chain[10];
    size_t n;
    wchar_t* host;
    HANDLE done;
    bool ok;
    atomic_int users;
} TrustJob;

/**
 * Let go of a question.
 * @param j (TrustJob*)
 * @return (void)
 */
static void trust_leave(TrustJob* j) {
    if (atomic_fetch_sub(&j->users, 1) > 1)
        return;
    for (size_t i = 0; i < j->n; i++)
        free((char*)(uintptr_t)j->chain[i].p);
    free(j->host);
    CloseHandle(j->done);
    free(j);
}

/**
 * Ask Windows about a chain of certificates.
 * @param j (const TrustJob*)
 * @return (bool)
 */
static bool trust_ask(const TrustJob* j) {
    static char usage[]    = szOID_PKIX_KP_SERVER_AUTH;
    char* usages[]         = {usage};
    HCERTSTORE more        = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    PCCERT_CONTEXT leaf    = NULL;
    PCCERT_CHAIN_CONTEXT c = NULL;
    for (size_t i = 0; more && i < j->n; i++)
        CertAddEncodedCertificateToStore(more, X509_ASN_ENCODING, (const BYTE*)j->chain[i].p,
                                         (DWORD)j->chain[i].n, CERT_STORE_ADD_USE_EXISTING,
                                         i ? NULL : &leaf);
    CERT_CHAIN_PARA para = {.cbSize                = sizeof para,
                            .RequestedUsage        = {USAGE_MATCH_TYPE_AND, {1, usages}},
                            .dwUrlRetrievalTimeout = 3000};
    bool ok = leaf &&
              CertGetCertificateChain(NULL, leaf, NULL, more, &para, CERT_CHAIN_DISABLE_AIA, 0, &c);
    if (ok) {
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA x = {
            .cbSize = sizeof x, .dwAuthType = AUTHTYPE_SERVER, .pwszServerName = j->host};
        CERT_CHAIN_POLICY_PARA p    = {.cbSize = sizeof p, .pvExtraPolicyPara = &x};
        CERT_CHAIN_POLICY_STATUS st = {.cbSize = sizeof st};

        ok = !c->TrustStatus.dwErrorStatus &&
             CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, c, &p, &st) && !st.dwError;
        CertFreeCertificateChain(c);
    }
    if (leaf)
        CertFreeCertificateContext(leaf);
    if (more)
        CertCloseStore(more, 0);
    return ok;
}

/**
 * Answer a question on a thread of its own.
 * @param arg (void*) a TrustJob*
 * @return (void*)
 */
static void* trust_thread(void* arg) {
    TrustJob* j = arg;
    j->ok       = trust_ask(j);
    SetEvent(j->done);
    trust_leave(j);
    return NULL;
}

/**
 * Ask Windows whether it trusts a chain of certificates.
 * @param chain (const Str*) in DER, that of the server first
 * @param n (size_t)
 * @param host (const char*)
 * @return (bool)
 */
bool os_trusts(const Str* chain, size_t n, const char* host) {
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!done)
        return false;
    TrustJob* j = xcalloc(1, sizeof *j);
    *j          = (TrustJob){.n = MIN(n, ARRAY_LEN(j->chain)), .host = widen(host), .done = done};
    for (size_t i = 0; i < j->n; i++) {
        char* der   = xmalloc(chain[i].n);
        j->chain[i] = str_n(memcpy(der, chain[i].p, chain[i].n), chain[i].n);
    }
    atomic_store(&j->users, 2);
    const bool asked = os_thread(trust_thread, j, 0), ok = asked && wait_for(done, 4000) && j->ok;
    if (!asked)
        trust_leave(j);
    trust_leave(j);
    return ok;
}

/**
 * Tell how the user writes, as the settings of Windows say.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void os_locale(char* out, size_t cap) {
    static const char* const days[]     = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
    wchar_t tag[LOCALE_NAME_MAX_LENGTH] = L"en-US", form[80] = L"", first[8] = L"0";
    GetUserDefaultLocaleName(tag, LOCALE_NAME_MAX_LENGTH);
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STIMEFORMAT, form, ARRAY_LEN(form));
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK, first, ARRAY_LEN(first));
    char* name = narrow(tag);
    snprintf(out, cap, "%s-u-fw-%s-hc-%s", name,
             days[first[0] >= L'0' && first[0] <= L'6' ? first[0] - L'0' : 0],
             wcschr(form, L'h') ? "h12" : "h23");
    free(name);
}

/**
 * Append the languages that the user reads.
 * @param out (Buf*) tags with commas between them
 * @return (void)
 */
void os_languages(Buf* out) {
    wchar_t tags[512];
    ULONG n = 0, cap = ARRAY_LEN(tags);
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &n, tags, &cap))
        return;
    for (const wchar_t* t = tags; *t; t += wcslen(t) + 1) {
        char* name = narrow(t);
        buf_printf(out, "%s%s", out->n ? "," : "", name);
        free(name);
    }
}

/**
 * Find the section of constants that has a literal.
 * @param literal (const char*)
 * @param from (const char**)
 * @param to (const char**)
 * @return (bool)
 */
bool os_constants(const char* literal, const char** from, const char** to) {
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(literal, &m, sizeof m) || m.Protect != PAGE_READONLY)
        return false;
    *from = m.BaseAddress;
    *to   = *from + m.RegionSize;
    return true;
}

/**
 * Return the directory with the fonts of the system, or NULL after it.
 * @param i (int)
 * @return (const char*)
 */
const char* os_font_dir(int i) {
    static _Thread_local char out[1024];
    if (i)
        return NULL;
    wchar_t w[MAX_PATH + 1];
    UINT n = GetWindowsDirectoryW(w, MAX_PATH);
    path_out(n ? w : L"C:/Windows", out, sizeof out - 8);
    strcat(out, "/Fonts");
    return out;
}

#define SERIF "Times New Roman|Liberation Serif|DejaVu Serif"
#define SANS "Arial|Liberation Sans|Tahoma|DejaVu Sans"
#define MONO "Consolas|Courier New|Liberation Mono|DejaVu Sans Mono"
#define UI "Segoe UI Variable Text|Segoe UI|" SANS

static const OsGenericFont generics[] = {
    {"serif",
     {SERIF, "Yu Mincho|MS PMincho|Yu Gothic", "SimSun|Microsoft YaHei",
      "PMingLiU|Microsoft JhengHei", "Batang|Malgun Gothic", "Nirmala UI|Mangal"}},
    {"sans-serif",
     {SANS, "Yu Gothic|Meiryo|MS PGothic", "Microsoft YaHei|SimSun", "Microsoft JhengHei|PMingLiU",
      "Malgun Gothic|Gulim", "Nirmala UI|Mangal"}},
    {"monospace", {MONO}},
    {"cursive", {"Comic Sans MS|" SANS}},
    {"fantasy", {"Impact|" SANS}},
    {"math", {"Cambria Math"}},
    {"emoji", {"Segoe UI Emoji"}},
    {"system-ui", {UI}},
    {"blinkmacsystemfont", {UI}},
    {"ui-monospace", {"Cascadia Mono|" MONO}},
    {"arial", {SANS}},
    {"helvetica", {"Helvetica|" SANS}},
    {"times", {"Times|" SERIF}},
    {"times new roman", {SERIF}},
    {"courier", {"Courier New|" MONO}},
    {"courier new", {"Courier New|" MONO}},
    {0},
};

#define BOTH(tag, names)                                                                           \
    {                                                                                              \
        tag, {names}, { names }                                                                    \
    }
#define INDIC "Nirmala UI|Nirmala Text|Mangal"

static const OsScriptFont scripts[] = {
    BOTH("Arab", "Segoe UI|Arial|Tahoma"),
    BOTH("Hebr", "Segoe UI|Arial|Tahoma"),
    BOTH("Deva", INDIC),
    BOTH("Beng", INDIC),
    BOTH("Guru", INDIC),
    BOTH("Gujr", INDIC),
    BOTH("Orya", INDIC),
    BOTH("Taml", INDIC),
    BOTH("Telu", INDIC),
    BOTH("Knda", INDIC),
    BOTH("Mlym", INDIC),
    BOTH("Sinh", INDIC),
    BOTH("Thai", "Leelawadee UI|Tahoma"),
    BOTH("Laoo", "Leelawadee UI|Lao UI"),
    BOTH("Khmr", "Leelawadee UI|Khmer UI"),
    BOTH("Mymr", "Myanmar Text"),
    BOTH("Tibt", "Microsoft Himalaya"),
    BOTH("Ethi", "Ebrima|Nyala"),
    BOTH("Armn", "Segoe UI|Sylfaen"),
    BOTH("Geor", "Segoe UI|Sylfaen"),
    {"Hani",
     {"SimSun", "Microsoft YaHei", "Yu Mincho"},
     {"Microsoft YaHei", "SimSun", "Yu Gothic"}},
    BOTH("Bopo", "Microsoft JhengHei|PMingLiU|Microsoft YaHei"),
    {"Hira", {"Yu Mincho|MS PMincho", "Yu Gothic"}, {"Yu Gothic|Meiryo|MS PGothic|MS Gothic"}},
    {"Kana", {"Yu Mincho|MS PMincho", "Yu Gothic"}, {"Yu Gothic|Meiryo|MS PGothic|MS Gothic"}},
    {"Hang", {"Batang", "Malgun Gothic"}, {"Malgun Gothic", "Gulim"}},
    BOTH("Mong", "Mongolian Baiti"),
    BOTH("Cher", "Gadugi|Plantagenet Cherokee"),
    BOTH("Cans", "Gadugi|Euphemia"),
    BOTH("Yiii", "Microsoft Yi Baiti"),
    BOTH("Brai", "Segoe UI Symbol"),
    {"Latn", {SERIF, "Segoe UI"}, {SANS, "Segoe UI"}},
    {"Grek", {SERIF, "Segoe UI"}, {SANS, "Segoe UI"}},
    {"Cyrl", {SERIF, "Segoe UI"}, {SANS, "Segoe UI"}},
    {{0}, {0}, {0}},
};

const OsFonts os_fonts = {
    .deep          = true,
    .generics      = generics,
    .scripts       = scripts,
    .standard      = {SERIF, SANS},
    .symbols_serif = {SERIF, "", "Segoe UI Symbol", "Segoe UI", "Cambria Math", "Microsoft YaHei",
                      "DejaVu Sans"},
    .symbols_sans  = {SANS, "", "Segoe UI Symbol", "Segoe UI", "Cambria Math", "Microsoft YaHei",
                      "DejaVu Sans"},
    .math          = "Cambria Math",
    .emoji         = "Segoe UI Emoji|Noto Color Emoji",
    .dingbats      = "Segoe UI Symbol|DejaVu Sans",
    .numbers       = {"Segoe UI Symbol|Microsoft YaHei", "Segoe UI Symbol|Yu Gothic"},
    .cjk           = {NULL, "Yu Gothic|Meiryo|MS PGothic", "Microsoft YaHei|SimSun",
                      "Microsoft JhengHei|PMingLiU", "Malgun Gothic|Gulim", NULL},
};

const int os_wheel_step = 100;

/**
 * Append an argument to a command line, quoted as CommandLineToArgvW reads it.
 * @param out (Buf*)
 * @param a (const char*)
 * @return (void)
 */
static void quote(Buf* out, const char* a) {
    size_t slashes = 0;
    buf_putc(out, '"');
    for (; *a; a++) {
        slashes = *a == '\\' ? slashes + 1 : 0;
        if (*a == '"')
            buf_putc(out, '\\');
        buf_putc(out, *a);
        for (size_t back = 1; a[1] == '"' && back <= slashes; back++)
            buf_putc(out, '\\');
    }
    for (; slashes; slashes--)
        buf_putc(out, '\\');
    buf_putc(out, '"');
    buf_putc(out, ' ');
}

/**
 * Start a program, looked for in PATH, with nothing to read and its messages on our stderr.
 * @param argv (const char* const*)
 * @param read_out (bool) c->out gives what it prints
 * @param c (OsChild*)
 * @return (bool)
 */
bool os_spawn(const char* const* argv, bool read_out, OsChild* c) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd = NULL, wr = NULL, err = NULL, self = GetCurrentProcess(), nul;
    nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                      OPEN_EXISTING, 0, NULL);
    if (read_out && CreatePipe(&rd, &wr, &sa, 0))
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    else
        DuplicateHandle(self, GetStdHandle(STD_OUTPUT_HANDLE), self, &wr, 0, TRUE,
                        DUPLICATE_SAME_ACCESS);
    DuplicateHandle(self, GetStdHandle(STD_ERROR_HANDLE), self, &err, 0, TRUE,
                    DUPLICATE_SAME_ACCESS);
    HANDLE give[]     = {nul, wr ? wr : nul, err ? err : nul};
    STARTUPINFOEXW si = {.StartupInfo = {.cb         = sizeof si,
                                         .dwFlags    = STARTF_USESTDHANDLES,
                                         .hStdInput  = give[0],
                                         .hStdOutput = give[1],
                                         .hStdError  = give[2]}};
    size_t room = 0, count = !wr ? 1 : !err ? 2 : 3;
    if (!wr)
        give[1] = give[2], count = err ? 2 : 1;
    InitializeProcThreadAttributeList(NULL, 1, 0, &room);
    si.lpAttributeList = xmalloc(room);
    InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &room);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give,
                              count * sizeof *give, NULL, NULL);
    Buf line = {0};
    for (; *argv; argv++)
        quote(&line, *argv);
    buf_putc(&line, 0);
    wchar_t* w              = widen(line.p);
    PROCESS_INFORMATION out = {0};
    bool ok =
        CreateProcessW(NULL, w, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                       NULL, NULL, &si.StartupInfo, &out) ||
        failed();
    DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    free(w);
    buf_free(&line);
    CloseHandle(nul);
    if (wr)
        CloseHandle(wr);
    if (err)
        CloseHandle(err);
    if (!ok) {
        if (rd)
            CloseHandle(rd);
        return false;
    }
    CloseHandle(out.hThread);
    *c = (OsChild){(intptr_t)out.hProcess,
                   rd ? _open_osfhandle((intptr_t)rd, _O_BINARY | _O_RDONLY | _O_NOINHERIT) : -1};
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
    HANDLE h = (HANDLE)c->id;
    DWORD st = 0;
    if (!wait_for(h, ms))
        return false;
    GetExitCodeProcess(h, &st);
    *code = (int)st;
    CloseHandle(h);
    if (c->out >= 0)
        os_close(c->out);
    c->out = -1;
    return true;
}

/**
 * End a child at once; os_child_done has to be called all the same.
 * @param c (OsChild*)
 * @return (void)
 */
void os_child_kill(OsChild* c) { TerminateProcess((HANDLE)c->id, (UINT)-9); }

/**
 * Return the number of this process.
 * @return (int)
 */
int os_pid(void) { return (int)GetCurrentProcessId(); }

/**
 * Return when this process began, as wall_ms counts.
 * @return (f64)
 */
f64 os_started(void) {
    FILETIME born, end, sys, user;
    if (!GetProcessTimes(GetCurrentProcess(), &born, &end, &sys, &user))
        return wall_ms();
    return file_ms(born);
}

/**
 * Return the processor time that all threads of this process have used.
 * @return (f64)
 */
f64 os_cpu_time(void) {
    FILETIME born, end, sys, user;
    if (!GetProcessTimes(GetCurrentProcess(), &born, &end, &sys, &user))
        return 0;
    return (f64)((u64)sys.dwHighDateTime << 32 | sys.dwLowDateTime) / 1e4 +
           (f64)((u64)user.dwHighDateTime << 32 | user.dwLowDateTime) / 1e4;
}

/**
 * Tell whether this computer is in a network.
 * @return (bool) true
 */
bool os_net_up(void) { return true; }

/**
 * Append the name of the computer.
 * @param out (Buf*)
 * @return (void)
 */
void os_computer(Buf* out) {
    char name[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = sizeof name;
    buf_puts(out, GetComputerNameA(name, &n) ? str_n(name, n) : S("Computer"));
}

/**
 * Append the name and version of the system and the kind of machine.
 * @param out (Buf*)
 * @return (void)
 */
void os_describe(Buf* out) {
    typedef LONG(WINAPI * GetVersion)(OSVERSIONINFOW*);
    GetVersion get;
    OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof v};
    FARPROC f        = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    memcpy(&get, &f, sizeof f);
    if (get)
        get(&v);
#ifdef __aarch64__
    const char* cpu = "arm64";
#else
    const char* cpu = "x86_64";
#endif
    buf_printf(out, "Windows %lu.%lu.%lu (%s)", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber,
               cpu);
}

/**
 * Take the arguments again, in UTF-8, and have the console show it.
 * @param argc (int*)
 * @param argv (char***)
 * @return (void)
 */
void os_args(int* argc, char*** argv) {
    int n;
    wchar_t** w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!w)
        return;
    char** out = xcalloc((size_t)n + 1, sizeof *out);
    for (int i = 0; i < n; i++)
        out[i] = narrow(w[i]);
    LocalFree(w);
    *argc = n;
    *argv = out;
    if (!GetStdHandle(STD_OUTPUT_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
    SetConsoleOutputCP(CP_UTF8);
}

const OsBrand os_brand = {"Windows NT 10.0; Win64; x64",
                          "Win32",
                          "Windows",
                          "Show in Explorer",
                          "encrypted by Windows for your account",
                          "Windows Hello or your password",
                          false,
                          false,
                          "windows-" OS_MACHINE};

static OsDeath on_death;

/**
 * Tell it, once.
 * @param sig (int)
 * @param null (bool)
 * @param context (void*) CONTEXT
 * @return (void)
 */
static void died(int sig, bool null, void* context) {
    static atomic_flag once = ATOMIC_FLAG_INIT;
    if (on_death && !atomic_flag_test_and_set(&once))
        on_death(sig, null, context);
}

/**
 * Take an exception that nobody has handled; the system ends the program after it.
 * @param e (EXCEPTION_POINTERS*)
 * @return (LONG)
 */
static CALLBACK LONG on_exception(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    bool memory               = r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION;
    int sig                   = SIGSEGV;
    if (r->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION ||
        r->ExceptionCode == EXCEPTION_BREAKPOINT)
        sig = SIGILL;
    else if (r->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO ||
             r->ExceptionCode == EXCEPTION_FLT_INVALID_OPERATION)
        sig = SIGFPE;
    died(sig, memory && r->NumberParameters > 1 && r->ExceptionInformation[1] < 4096,
         e->ContextRecord);
    return EXCEPTION_CONTINUE_SEARCH;
}

/**
 * Take abort(), which is no exception.
 * @param sig (int)
 * @return (void)
 */
static void on_abort(int sig) {
    CONTEXT c;
    RtlCaptureContext(&c);
    died(sig, false, &c);
}

/**
 * Tell what kind of end a signal stands for.
 * @param sig (int)
 * @return (OsEnd)
 */
OsEnd os_death_kind(int sig) {
    return sig == SIGSEGV   ? OS_END_MEMORY
           : sig == SIGABRT ? OS_END_ABORT
           : sig == SIGFPE  ? OS_END_MATHS
                            : OS_END_TRAP;
}

/**
 * Have a function called when the program does what ends it.
 * @param f (OsDeath) NULL: no longer
 * @return (void)
 */
void os_death_watch(OsDeath f) {
    ULONG room = 65536;
    on_death   = f;
    if (f)
        SetThreadStackGuarantee(&room);
    SetUnhandledExceptionFilter(f ? on_exception : NULL);
    signal(SIGABRT, f ? on_abort : SIG_DFL);
}
