#include "../../src/sandbox/sandbox_win.c"
#include "../test.h"

/**
 * Check that stale-profile cleanup recognizes only the per-child names this browser creates.
 * @return (void)
 */
static void test_profile_names(void) {
    DWORD pid = 0;
    CHECK(child_profile_pid(L"GigaBrowse.renderer.1234.0123456789abcdef.2", &pid));
    CHECK(pid == 1234);
    CHECK(!child_profile_pid(L"GigaBrowse.network.1234.0123456789abcdef.2", &pid));
    CHECK(!child_profile_pid(L"GigaBrowse.other.1234.0123456789abcdef.2", &pid));
    CHECK(!child_profile_pid(L"GigaBrowse.renderer.1234.data", &pid));
    CHECK(!child_profile_pid(L"GigaBrowse.renderer.4294967296.0123456789abcdef.2", &pid));
    CHECK(!child_profile_pid(L"GigaBrowse.renderer.1234.0123456789abcdef.2.more", &pid));
    CHECK(!child_profile_pid(L"GigaBrowse.renderer.-1.0123456789abcdef.2", &pid));
    CHECK(browser_alive(GetCurrentProcessId()));
}

/**
 * Check the double NUL at the end of a Unicode environment block and its capacity boundary.
 * @return (void)
 */
static void test_environment(void) {
    wchar_t block[10] = {0};
    block[9]          = L'X';
    size_t used       = 0;
    CHECK(env_entry(block, 9, &used, L"A", L"B"));
    CHECK(used == 4 && !block[3] && !block[4]);
    CHECK(!env_entry(block, 8, &used, L"C", L"D"));
    CHECK(used == 4 && !block[4]);
    CHECK(env_entry(block, 9, &used, L"C", L"D"));
    CHECK(used == 8 && !block[7] && !block[8] && block[9] == L'X');
    CHECK(!env_entry(block, 9, &used, L"E", L"F"));
}

/**
 * Check that a Windows executable suffix follows its sandbox kind instead of preceding it.
 * @return (void)
 */
static void test_program_names(void) {
    char temp[MAX_PATH], base[MAX_PATH], child[MAX_PATH + 16], jit[MAX_PATH + 16];
    const DWORD len = GetTempPathA(ARRAY_LEN(temp), temp);
    if (!len || len >= ARRAY_LEN(temp) || !GetTempFileNameA(temp, "gbr", 0, base)) {
        CHECK(false);
        return;
    }
    snprintf(child, sizeof child, "%s.exe", base);
    snprintf(jit, sizeof jit, "%s-jit.exe", base);
    CHECK(file_write(child, S("child")));
    CHECK(file_write(jit, S("jit")));
    sandbox_set_program(child);
    CHECK(sandbox_can_start(SB_DECODER));
    CHECK(sandbox_can_start(SB_RENDERER_JIT));
    sandbox_set_program("");
    DeleteFileA(jit);
    DeleteFileA(child);
    DeleteFileA(base);
}

/**
 * Verify that a per-child app container profile is registered and removed when the child ends.
 * @return (void)
 */
static void test_profile_lifecycle(void) {
    SbProcess p = {0};
    p.appcontainer_sid =
        container_child(SB_RENDERER, p.appcontainer_name, sizeof p.appcontainer_name);
    CHECK(p.appcontainer_sid != NULL && p.appcontainer_name[0] != 0);
    if (!p.appcontainer_sid)
        return;
    wchar_t* name = wide(p.appcontainer_name);
    DWORD pid     = 0;
    CHECK(child_profile_pid(name, &pid) && pid == GetCurrentProcessId());
    PSID dup = NULL;
    CHECK(CreateAppContainerProfile(name, name, name, NULL, 0, &dup) ==
          HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
    if (dup)
        FreeSid(dup);
    container_delete(&p);
    CHECK(p.appcontainer_sid == NULL && p.appcontainer_name[0] == 0);
    PSID fresh = NULL;
    CHECK(SUCCEEDED(CreateAppContainerProfile(name, name, name, NULL, 0, &fresh)));
    if (fresh)
        FreeSid(fresh);
    DeleteAppContainerProfile(name);
    free(name);
}

/**
 * Start a suspended process in an app container and return its token to check token attributes.
 * @param sid (PSID)
 * @param lpac (bool) opt out of ALL APPLICATION PACKAGES when true
 * @return (HANDLE) token or NULL
 */
static HANDLE container_token(PSID sid, bool lpac) {
    wchar_t cmd[MAX_PATH];
    const UINT n = GetSystemDirectoryW(cmd, ARRAY_LEN(cmd));
    if (!n || n + 9 >= ARRAY_LEN(cmd))
        return NULL;
    wcscpy(cmd + n, L"\\cmd.exe");
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, lpac ? 2 : 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST list = xcalloc(1, size);
    SECURITY_CAPABILITIES caps        = {.AppContainerSid = sid};
    DWORD policy                      = PROCESS_CREATION_ALL_APPLICATION_PACKAGES_OPT_OUT;
    STARTUPINFOEXW si                 = {.StartupInfo = {.cb = sizeof si}, .lpAttributeList = list};
    PROCESS_INFORMATION pi            = {0};
    HANDLE token                      = NULL;
    if (InitializeProcThreadAttributeList(list, lpac ? 2 : 1, 0, &size) &&
        UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &caps,
                                  sizeof caps, NULL, NULL) &&
        (!lpac ||
         UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY,
                                   &policy, sizeof policy, NULL, NULL)) &&
        CreateProcessW(cmd, NULL, NULL, NULL, FALSE,
                       EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, NULL, NULL, &si.StartupInfo,
                       &pi)) {
        OpenProcessToken(pi.hProcess, TOKEN_QUERY | TOKEN_DUPLICATE, &token);
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    DeleteProcThreadAttributeList(list);
    free(list);
    return token;
}

/**
 * Verify that denied_all_packages and appcontainer_token distinguish classic and LPAC tokens.
 * @return (void)
 */
static void test_lpac_check(void) {
    SbProcess p = {0};
    p.appcontainer_sid =
        container_child(SB_DECODER, p.appcontainer_name, sizeof p.appcontainer_name);
    CHECK(p.appcontainer_sid != NULL);
    if (!p.appcontainer_sid)
        return;
    HANDLE classic = container_token(p.appcontainer_sid, false);
    HANDLE lpac    = container_token(p.appcontainer_sid, true);
    CHECK(classic != NULL && lpac != NULL);
    if (classic) {
        CHECK(!denied_all_packages(classic));
        CHECK(!appcontainer_token(classic));
        CloseHandle(classic);
    }
    if (lpac) {
        CHECK(denied_all_packages(lpac));
        CHECK(appcontainer_token(lpac));
        CloseHandle(lpac);
    }
    container_delete(&p);
}

/**
 * Run regression checks for Windows sandbox startup.
 * @return (int)
 */
int main(void) {
    test_profile_names();
    test_environment();
    test_program_names();
    test_profile_lifecycle();
    test_lpac_check();
    TEST_DONE();
}
