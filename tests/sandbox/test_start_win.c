#include "children.h"
#include "os.h"
#include "../../src/sandbox/internal.h"
#include "../test.h"
#include <windows.h>
#include <userenv.h>
#include <stdio.h>
#include <string.h>

enum { NAMED = 16, NAME_CHARS = 64, NOT_NAMED = 2 };

static wchar_t names[NAMED][NAME_CHARS];
static int asked, failures;

/**
 * Find a function of the system's own library of app containers.
 * @param name (const char*)
 * @return (FARPROC)
 */
static FARPROC real(const char* name) { return GetProcAddress(LoadLibraryW(L"userenv.dll"), name); }

/**
 * Make up the container of a name where the system, as Wine, has none.
 * @param sid (PSID*)
 * @return (HRESULT)
 */
static HRESULT made_up(PSID* sid) {
    SID_IDENTIFIER_AUTHORITY apps = SECURITY_APP_PACKAGE_AUTHORITY;
    return AllocateAndInitializeSid(&apps, 8, 2, 1, 2, 3, 4, 5, 6, (DWORD)asked, sid) ? S_OK
                                                                                      : E_FAIL;
}

/**
 * Stand in for CreateAppContainerProfile: note the name, and fail as often as the test says.
 * @param name (PCWSTR)
 * @param shown (PCWSTR)
 * @param about (PCWSTR)
 * @param can (PSID_AND_ATTRIBUTES)
 * @param n (DWORD)
 * @param sid (PSID*)
 * @return (HRESULT)
 */
static HRESULT WINAPI create(PCWSTR name, PCWSTR shown, PCWSTR about, PSID_AND_ATTRIBUTES can,
                             DWORD n, PSID* sid) {
    if (failures) {
        failures--;
        return E_UNEXPECTED;
    }
    if (asked < NAMED)
        wcsncpy(names[asked++], name, NAME_CHARS - 1);
    __typeof__(&CreateAppContainerProfile) f = (void*)real("CreateAppContainerProfile");
    const HRESULT done                       = f(name, shown, about, can, n, sid);
    return done == E_NOTIMPL ? made_up(sid) : done;
}

__typeof__(&CreateAppContainerProfile) __imp_CreateAppContainerProfile = create;

/**
 * Stand in for GetTokenInformation as a real system answers it in a plain app container.
 * @param token (HANDLE)
 * @param what (TOKEN_INFORMATION_CLASS)
 * @param out (LPVOID)
 * @param cap (DWORD)
 * @param n (PDWORD)
 * @return (BOOL)
 */
static BOOL WINAPI information(HANDLE token, TOKEN_INFORMATION_CLASS what, LPVOID out, DWORD cap,
                               PDWORD n) {
    if (what == TokenIsAppContainer) {
        *(DWORD*)out = 1;
        return TRUE;
    }
    if (what == TokenIsLessPrivilegedAppContainer) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    __typeof__(&GetTokenInformation) f =
        (void*)GetProcAddress(LoadLibraryW(L"advapi32.dll"), "GetTokenInformation");
    return f(token, what, out, cap, n);
}

__typeof__(&GetTokenInformation) __imp_GetTokenInformation = information;

/**
 * Stand in for UpdateProcThreadAttribute: Wine knows no app containers, so let those pass there.
 * @param list (LPPROC_THREAD_ATTRIBUTE_LIST)
 * @param flags (DWORD)
 * @param what (DWORD_PTR)
 * @param value (PVOID)
 * @param bytes (SIZE_T)
 * @param before (PVOID)
 * @param size (PSIZE_T)
 * @return (BOOL)
 */
static BOOL WINAPI attribute(LPPROC_THREAD_ATTRIBUTE_LIST list, DWORD flags, DWORD_PTR what,
                             PVOID value, SIZE_T bytes, PVOID before, PSIZE_T size) {
    __typeof__(&UpdateProcThreadAttribute) f =
        (void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "UpdateProcThreadAttribute");
    return f(list, flags, what, value, bytes, before, size) ||
           GetLastError() == ERROR_NOT_SUPPORTED;
}

__typeof__(&UpdateProcThreadAttribute) __imp_UpdateProcThreadAttribute = attribute;

/**
 * Start this program as a child.
 * @param p (SbProcess*)
 * @param kind (SbKind)
 * @return (bool)
 */
static bool start(SbProcess* p, SbKind kind) {
    char program[1024];
    IpcHandle ends[2];
    *p = (SbProcess){.kind = kind, .process = IPC_NO_HANDLE, .job = IPC_NO_HANDLE};
    if (!sb_sys_self(program, sizeof program) || !ipc_pair(ends))
        return false;
    const bool ok = sb_sys_start(p, program, ends[1]);
    CloseHandle((HANDLE)ends[0]);
    return ok;
}

/**
 * A child finds the folders of application data named, which Windows asks for.
 * @return (void)
 */
static void test_environment(void) {
    SbProcess p;
    DWORD code = 1;
    CHECK(start(&p, SB_DECODER));
    WaitForSingleObject((HANDLE)p.process, 20000);
    CHECK(GetExitCodeProcess((HANDLE)p.process, &code));
    CHECK(code == 0);
    sb_sys_end(&p);
}

/**
 * Children have registered containers of their own, whose names are used again.
 * @return (void)
 */
static void test_containers(void) {
    SbProcess a, b;
    asked = 0;
    CHECK(start(&a, SB_DECODER));
    CHECK(start(&b, SB_DECODER));
    CHECK(asked == 2);
    CHECK(wcscmp(names[0], names[1]) != 0);
    sb_sys_end(&a);
    CHECK(start(&a, SB_DECODER));
    CHECK(!wcscmp(names[0], names[2]));
    sb_sys_end(&a);
    sb_sys_end(&b);
}

/**
 * A registration that fails once is tried again.
 * @return (void)
 */
static void test_again(void) {
    SbProcess p;
    asked    = 0;
    failures = 1;
    CHECK(start(&p, SB_DECODER));
    CHECK(asked == 1);
    CHECK(failures == 0);
    sb_sys_end(&p);
}

/**
 * A container that the system calls no less privileged one is still seen to be a container.
 * @return (void)
 */
static void test_entered(void) {
    u32 layers = 0;
    CHECK(sb_sys_enter(&(SbEnter){.kind = SB_DECODER}, &layers));
    CHECK(layers & SB_LAYER_APPCONTAINER);
}

/**
 * As a child, tell by the exit code what is missing; else run the tests.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    if (argc > 1 && sb_sys_child_end(argv[1]) != IPC_NO_HANDLE)
        return GetEnvironmentVariableW(L"APPDATA", NULL, 0) &&
                       GetEnvironmentVariableW(L"LOCALAPPDATA", NULL, 0)
                   ? 0
                   : NOT_NAMED;
    test_environment();
    test_containers();
    test_again();
    test_entered();
    TEST_DONE();
}
