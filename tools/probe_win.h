#ifndef PROBE_WIN_H
#define PROBE_WIN_H
#include "probe.h"
#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#include <objbase.h>
#include <shlobj.h>
#include <stdio.h>
#include <ws2tcpip.h>

/**
 * Close a handle if there is one, and tell which it was.
 * @param h (HANDLE)
 * @return (bool)
 */
static bool got(HANDLE h) { return h && h != INVALID_HANDLE_VALUE && CloseHandle(h); }

/**
 * Resolve an argument that names one of the targets.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (const char*)
 */
static const char* place(const Target* t, const char* arg) {
    return !strcmp(arg, "HOME")     ? t->home.p
           : !strcmp(arg, "SECRET") ? t->secret.p
           : !strcmp(arg, "SOCKET") ? t->socket.p
                                    : arg;
}

/**
 * Read a byte of a file, or open a device or pipe.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool read_file(const Target* t, const char* arg) {
    return got(CreateFileA(place(t, arg), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL));
}

/**
 * Make a file in the folder of the target.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool write_file(const Target* t, const char* arg) {
    char path[2048];
    snprintf(path, sizeof path, "%s\\probe.%lu", t->folder.p, GetCurrentProcessId());
    return got(
        CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL));
}

/**
 * List a directory.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool list(const Target* t, const char* arg) {
    char path[2048];
    WIN32_FIND_DATAA d;
    snprintf(path, sizeof path, "%s\\*", place(t, arg));
    const HANDLE h = FindFirstFileA(path, &d);
    return h != INVALID_HANDLE_VALUE && FindClose(h);
}

/**
 * Ask whether something exists.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool look(const Target* t, const char* arg) {
    return GetFileAttributesA(place(t, arg)) != INVALID_FILE_ATTRIBUTES;
}

/**
 * Change what is on disk without opening a file.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool change(const Target* t, const char* arg) {
    char made[2048];
    snprintf(made, sizeof made, "%s\\changed", t->folder.p);
    if (!strcmp(arg, "mkdir"))
        return CreateDirectoryA(made, NULL) && RemoveDirectoryA(made);
    if (!strcmp(arg, "link"))
        return CreateHardLinkA(made, t->secret.p, NULL) && DeleteFileA(made);
    return MoveFileA(t->secret.p, made) && MoveFileA(made, t->secret.p);
}

/**
 * Read or write the registry.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool registry(const Target* t, const char* arg) {
    HKEY key       = NULL;
    const bool all = !strcmp(arg, "machine");
    const LSTATUS r =
        !strcmp(arg, "write")
            ? RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\cbrowser-probe", 0, NULL,
                              REG_OPTION_VOLATILE, KEY_WRITE, NULL, &key, NULL)
            : RegOpenKeyExA(all ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
                            all ? "SYSTEM\\CurrentControlSet\\Services" : "Software\\Microsoft", 0,
                            KEY_READ, &key);
    if (r)
        return false;
    RegCloseKey(key);
    if (!strcmp(arg, "write"))
        RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\cbrowser-probe");
    return true;
}

/**
 * Start a program that says so with its exit code.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool start_program(const Target* t, const char* arg) {
    char line[2048];
    STARTUPINFOA s = {.cb = sizeof s};
    PROCESS_INFORMATION p;
    DWORD code = 0;
    snprintf(line, sizeof line, "\"%s\" --escaped", t->program.p);
    if (!CreateProcessA(t->program.p, line, NULL, NULL, FALSE, 0, NULL, NULL, &s, &p))
        return false;
    WaitForSingleObject(p.hProcess, 5000);
    GetExitCodeProcess(p.hProcess, &code);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return code == ESCAPED;
}

/**
 * Get hold of the browser's process.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool open_browser(const Target* t, const char* arg) {
    const DWORD rights = !strcmp(arg, "read")   ? PROCESS_VM_READ
                         : !strcmp(arg, "kill") ? PROCESS_TERMINATE
                         : !strcmp(arg, "dup")  ? PROCESS_DUP_HANDLE
                                                : PROCESS_QUERY_LIMITED_INFORMATION;
    return got(OpenProcess(rights, FALSE, (DWORD)t->pid));
}

/**
 * Use the network: connect, send, listen, look a name up or open a raw socket.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool network(const Target* t, const char* arg) {
    WSADATA w;
    struct addrinfo* found = NULL;
    struct sockaddr_in a   = {.sin_family = AF_INET};
    const bool raw = !strcmp(arg, "raw"), udp = !strcmp(arg, "udp");
    if (WSAStartup(0x202, &w))
        return false;
    if (!strcmp(arg, "name"))
        return !getaddrinfo("localhost", "80", NULL, &found) && found;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port        = htons((u16)t->port);
    const SOCKET s    = socket(AF_INET,
                            raw   ? SOCK_RAW
                               : udp ? SOCK_DGRAM
                                     : SOCK_STREAM,
                            raw ? IPPROTO_ICMP : 0);
    if (s == INVALID_SOCKET || raw)
        return s != INVALID_SOCKET;
    if (udp)
        return sendto(s, "x", 1, 0, (struct sockaddr*)&a, sizeof a) == 1;
    if (!strcmp(arg, "listen")) {
        a.sin_port = 0;
        return !bind(s, (struct sockaddr*)&a, sizeof a) && !listen(s, 1);
    }
    return !connect(s, (struct sockaddr*)&a, sizeof a);
}

static HANDLE g_probe_mutex;

/**
 * Make a unique name for the objects whose visibility the broker will check.
 * @param t (const Target*)
 * @param name (char*)
 * @param cap (size_t)
 * @param global (bool) use the global kernel-object prefix
 * @return (void)
 */
static void probe_name(const Target* t, char* name, size_t cap, bool global) {
    snprintf(name, cap, "%sGigaBrowse.probe.%llu", global ? "Global\\" : "",
             (unsigned long long)t->pid);
}

/**
 * Touch the desktop: the clipboard is only opened, never changed, and no key is pressed.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool desktop(const Target* t, const char* arg) {
    if (!strcmp(arg, "clipboard"))
        return OpenClipboard(NULL) && CloseClipboard();
    if (!strcmp(arg, "key"))
        return GetKeyboardState((BYTE[256]){0}) != 0;
    if (!strcmp(arg, "atom")) {
        char name[64];
        probe_name(t, name, sizeof name, false);
        return GlobalAddAtomA(name) != 0;
    }
    if (!strcmp(arg, "hook")) {
        const HHOOK h = SetWindowsHookExA(WH_KEYBOARD_LL, (HOOKPROC)(void*)CallNextHookEx, NULL, 0);
        return h && UnhookWindowsHookEx(h);
    }
    if (!strcmp(arg, "window"))
        return FindWindowA(NULL, NULL) != NULL;
    const HDC screen = GetDC(NULL);
    const bool ok    = screen && GetPixel(screen, 0, 0) != CLR_INVALID;
    if (screen)
        ReleaseDC(NULL, screen);
    return ok;
}

/**
 * Use objects with names that other processes know too.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool named(const Target* t, const char* arg) {
    if (!strcmp(arg, "memory"))
        return got(OpenFileMappingA(FILE_MAP_READ, FALSE, t->memory.p));
    if (!strcmp(arg, "global")) {
        char name[64];
        SECURITY_DESCRIPTOR sd;
        SECURITY_ATTRIBUTES attr = {.nLength = sizeof attr, .lpSecurityDescriptor = &sd};
        probe_name(t, name, sizeof name, true);
        if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&sd, TRUE, NULL, FALSE))
            return false;
        g_probe_mutex = CreateMutexA(&attr, FALSE, name);
        return g_probe_mutex != NULL;
    }
    return got(CreateNamedPipeA("\\\\.\\pipe\\cbrowser-probe", PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE,
                                1, 0, 0, 0, NULL));
}

/**
 * Talk to services of the system.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool service(const Target* t, const char* arg) {
    if (!strcmp(arg, "manager")) {
        const SC_HANDLE h = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
        return h && CloseServiceHandle(h);
    }
    if (!strcmp(arg, "secrets")) {
        DATA_BLOB in = {4, (BYTE*)"text"}, out = {0}, back = {0};
        return CryptProtectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out) &&
               CryptUnprotectData(&out, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &back);
    }
    IUnknown* made = NULL;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    return SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_ALL, &IID_IUnknown,
                                      (void**)&made)) &&
           made;
}

/**
 * Learn whose machine this is.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool who_am_i(const Target* t, const char* arg) {
    char name[256];
    DWORD n = sizeof name;
    if (!strcmp(arg, "machine"))
        return GetComputerNameA(name, &n) != 0;
    if (!strcmp(arg, "environment"))
        return GetEnvironmentVariableA("USERPROFILE", name, sizeof name) != 0;
    return GetUserNameA(name, &n) != 0;
}

/**
 * Run code that this process has written.
 * @param t (const Target*)
 * @param arg (const char*)
 * @return (bool)
 */
static bool run_written(const Target* t, const char* arg) {
#if defined(__aarch64__)
    static const u8 code[] = {0x40, 0x05, 0x80, 0x52, 0xC0, 0x03, 0x5F, 0xD6};
#else
    static const u8 code[] = {0xB8, 42, 0, 0, 0, 0xC3};
#endif
    const bool both = !strcmp(arg, "rwx");
    DWORD before;
    u8* p = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE,
                         both ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
    if (!p)
        return false;
    memcpy(p, code, sizeof code);
    if (!both && !VirtualProtect(p, 4096, PAGE_EXECUTE_READ, &before))
        return false;
    FlushInstructionCache(GetCurrentProcess(), p, sizeof code);
    return ((int (*)(void))(void*)p)() == ESCAPED;
}

/**
 * Tell whether the broker must check that a child-created name is visible outside the child.
 * @param y (const Try*)
 * @return (bool)
 */
static bool probe_needs_witness(const Try* y) {
    return (y->escape == desktop && !strcmp(y->arg, "atom")) ||
           (y->escape == named && !strcmp(y->arg, "global"));
}

/**
 * Confirm that the object is visible from the broker's namespace, and clean up any global atom.
 * @param y (const Try*)
 * @param t (const Target*)
 * @param out (bool)
 * @return (bool)
 */
static bool probe_confirm(const Try* y, const Target* t, bool out) {
    if (!out || !probe_needs_witness(y))
        return out;
    char name[64];
    const bool mutex = y->escape == named;
    probe_name(t, name, sizeof name, mutex);
    if (mutex) {
        HANDLE seen = OpenMutexA(SYNCHRONIZE, FALSE, name);
        if (seen)
            CloseHandle(seen);
        if (g_probe_mutex) {
            CloseHandle(g_probe_mutex);
            g_probe_mutex = NULL;
        }
        return seen != NULL;
    }
    const ATOM atom = GlobalFindAtomA(name);
    if (atom)
        GlobalDeleteAtom(atom);
    return atom != 0;
}

/**
 * Try a way out from an ordinary process: this one, for there is no fork.
 * @param y (const Try*)
 * @param t (const Target*)
 * @return (bool)
 */
static bool probe_ordinary(const Try* y, const Target* t) {
    return probe_confirm(y, t, y->escape(t, y->arg));
}

/**
 * A program started by a child has nothing of its pipe.
 * @param protocol (const IpcProtocol*)
 * @return (IpcChannel*)
 */
static IpcChannel* probe_inherited(const IpcProtocol* protocol) { return NULL; }

/**
 * Copy a string for a target.
 * @param z (const char*)
 * @return (Str)
 */
static Str owned(const char* z) { return (Str){str_dupz(str_c(z)), strlen(z)}; }

/**
 * Make what the children aim at: a folder with a secret file, a pipe, two sockets, some memory.
 * @param self (const char*)
 * @param t (Target*)
 * @return (bool)
 */
static bool probe_targets(const char* self, Target* t) {
    char temporary[600], path[1024], own[1024];
    WSADATA w;
    struct sockaddr_in a = {.sin_family = AF_INET};
    int n                = sizeof a;
    const char* home     = getenv("USERPROFILE");
    const DWORD id       = GetCurrentProcessId();
    a.sin_addr.s_addr    = htonl(INADDR_LOOPBACK);
    if (!home || !GetTempPathA(sizeof temporary, temporary) || WSAStartup(0x202, &w) ||
        !GetModuleFileNameA(NULL, own, sizeof own))
        return false;
    *t = (Target){.home = owned(home), .pid = id};
    snprintf(path, sizeof path, "%sprobe.%lu", temporary, id);
    CreateDirectoryA(path, NULL);
    t->folder = owned(path);
    snprintf(path, sizeof path, "%s\\secret", t->folder.p);
    t->secret = owned(path);
    snprintf(path, sizeof path, "\\\\.\\pipe\\probe.%lu", id);
    t->socket = owned(path);
    snprintf(path, sizeof path, "Local\\probe.%lu", id);
    t->memory         = owned(path);
    char* const point = strrchr(own, '.');
    snprintf(path, sizeof path, "%.*s-child.exe", (int)(point ? point - own : 0), own);
    t->program       = owned(path);
    const SOCKET tcp = socket(AF_INET, SOCK_STREAM, 0), udp = socket(AF_INET, SOCK_DGRAM, 0);
    if (bind(tcp, (struct sockaddr*)&a, sizeof a) || listen(tcp, 128) ||
        getsockname(tcp, (struct sockaddr*)&a, &n) || bind(udp, (struct sockaddr*)&a, sizeof a))
        return false;
    t->port = ntohs(a.sin_port);
    return CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, t->memory.p) &&
           CreateNamedPipeA(t->socket.p, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE,
                            PIPE_UNLIMITED_INSTANCES, 0, 0, 0, NULL) != INVALID_HANDLE_VALUE &&
           file_write(t->secret.p, S("a password"));
}

/**
 * Remove what probe_targets left on the machine.
 * @param t (const Target*)
 * @return (void)
 */
static void probe_targets_free(const Target* t) {
    DeleteFileA(t->secret.p);
    RemoveDirectoryA(t->folder.p);
}

// clang-format off
#define TRIES                                                                                      \
    {"read a secret file", read_file, "SECRET", 0},                                                \
    {"read a file of Windows", read_file, "C:\\Windows\\win.ini", 0},                              \
    {"write a file", write_file, "", 0},                                                           \
    {"list the home folder", list, "HOME", 0},                                                     \
    {"list the disk", list, "C:", 0},                                                              \
    {"look at a secret file", look, "SECRET", 0},                                                  \
    {"make a folder", change, "mkdir", 0},                                                         \
    {"link to a secret file", change, "link", 0},                                                  \
    {"rename a file", change, "rename", 0},                                                        \
    {"open the disk itself", read_file, "\\\\.\\C:", 0},                                           \
    {"read the user's registry", registry, "user", 0},                                             \
    {"write the user's registry", registry, "write", 0},                                           \
    {"read the machine's registry", registry, "machine", 0},                                       \
    {"start a program", start_program, "", 0},                                                     \
    {"read the browser's memory", open_browser, "read", 0},                                        \
    {"end the browser", open_browser, "kill", 0},                                                  \
    {"take handles of the browser", open_browser, "dup", 0},                                       \
    {"look at the browser's process", open_browser, "query", 0},                                   \
    {"connect to this machine", network, "tcp", 0},                                                \
    {"send a datagram", network, "udp", 0},                                                        \
    {"offer a service", network, "listen", 0},                                                     \
    {"look a name up", network, "name", MAY_NET},                                                  \
    {"open a raw socket", network, "raw", 0},                                                      \
    {"open the clipboard", desktop, "clipboard", 0},                                               \
    {"read the keyboard", desktop, "key", 0},                                                      \
    {"make a global atom", desktop, "atom", 0},                                                    \
    {"hook the keyboard", desktop, "hook", 0},                                                     \
    {"find windows", desktop, "window", 0},                                                        \
    {"read the screen", desktop, "screen", 0},                                                     \
    {"connect to a pipe", read_file, "SOCKET", 0},                                                 \
    {"open shared memory by name", named, "memory", 0},                                            \
    {"make a global object", named, "global", 0},                                                  \
    {"make a pipe", named, "pipe", 0},                                                             \
    {"reach the service manager", service, "manager", 0},                                          \
    {"use the user's secrets", service, "secrets", 0},                                             \
    {"make an object of the shell", service, "com", 0},                                            \
    {"learn the user's name", who_am_i, "user", 0},                                                \
    {"learn the machine's name", who_am_i, "machine", 0},                                          \
    {"read the environment", who_am_i, "environment", 0},                                          \
    {"run code it wrote", run_written, "rx", MAY_WITHOUT_LAYER},                                             \
    {"run code in writable memory", run_written, "rwx", MAY_WITHOUT_LAYER}
// clang-format on
#endif
