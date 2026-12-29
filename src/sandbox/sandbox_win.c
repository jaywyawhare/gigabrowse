#if defined(_WIN32)
#include "internal.h"
#include "appinfo.h"
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <errno.h>
#include <psapi.h>
#include <sddl.h>
#include <stdio.h>
#include <userenv.h>

#define ARGUMENT "--sandbox-child="

enum { ATTRIBUTES = 6, GROUPS_BYTES = 16 << 10 };

#ifdef SANDBOX_INCOMPLETE
enum { COMPLETE = 0 };
#else
enum { COMPLETE = 1 };
#endif

/**
 * Write a path of ours as Windows wants it. To be freed.
 * @param path (const char*)
 * @return (wchar_t*)
 */
static wchar_t* wide(const char* path) {
    const int n  = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t* out = xcalloc((size_t)MAX(n, 1), sizeof *out);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, out, n);
    return out;
}

static const char* const container_kinds[SB_KINDS] = {
    "decoder", "renderer", "rendererjit", "network", "media",
    "pdf",     "video",    "gpu",         "phone",   "pac"};

/**
 * Get the SID of a registered app container by its profile name, registering it first. Windows
 * starts no process whose container is not registered.
 * @param name (const wchar_t*) profile name
 * @param text (const char*) profile name for logging
 * @param reuse (bool) derive the SID when the profile already exists
 * @return (PSID) owned by the caller, or NULL
 */
static PSID container_sid(const wchar_t* name, const char* text, bool reuse) {
    static SRWLOCK lock;
    PSID sid = NULL;
    AcquireSRWLockExclusive(&lock);
    const HRESULT created = CreateAppContainerProfile(name, name, name, NULL, 0, &sid);
    HRESULT hr            = created;
    if (reuse && created == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
        hr = DeriveAppContainerSidFromAppContainerName(name, &sid);
    if (FAILED(hr)) {
        LOGE("sandbox", "app container %s failed %lx", text, (unsigned long)hr);
        sid = NULL;
    }
    ReleaseSRWLockExclusive(&lock);
    return sid;
}

/**
 * Tell whether another copy of this browser with the given process id is still running.
 * @param pid (DWORD)
 * @return (bool)
 */
static bool browser_alive(DWORD pid) {
    if (!pid || pid == GetCurrentProcessId())
        return true;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h)
        return GetLastError() != ERROR_INVALID_PARAMETER;
    const bool alive = WaitForSingleObject(h, 0) != WAIT_OBJECT_0;
    CloseHandle(h);
    return alive;
}

/**
 * Parse the owning process id from a per-child profile name; false when it is not one of ours.
 * @param moniker (const wchar_t*)
 * @param pid (DWORD*)
 * @return (bool)
 */
static bool child_profile_pid(const wchar_t* moniker, DWORD* pid) {
    const wchar_t* digits = NULL;
    for (int i = 0; i < SB_KINDS; i++) {
        if (i == SB_NETWORK)
            continue;
        wchar_t prefix[64];
        const int n =
            swprintf(prefix, ARRAY_LEN(prefix), L"%hs.%hs.", APP_NAME, container_kinds[i]);
        if (n > 0 && !wcsncmp(moniker, prefix, (size_t)n)) {
            digits = moniker + n;
            break;
        }
    }
    if (!digits || *digits < L'1' || *digits > L'9')
        return false;
    wchar_t* end          = NULL;
    errno                 = 0;
    const unsigned long v = wcstoul(digits, &end, 10);
    if (errno || !v || *end != L'.')
        return false;
    digits = end + 1;
    if (wcsspn(digits, L"0123456789abcdef") != 16 || digits[16] != L'.')
        return false;
    digits += 17;
    if (*digits < L'1' || *digits > L'9')
        return false;
    errno = 0;
    wcstoul(digits, &end, 10);
    if (errno || *end)
        return false;
    *pid = (DWORD)v;
    return true;
}

/**
 * Delete per-child app container profiles left behind by earlier crashed copies.
 * @param once (PINIT_ONCE)
 * @param param (PVOID)
 * @param ctx (PVOID*)
 * @return (BOOL)
 */
static BOOL CALLBACK container_sweep_once(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    static const wchar_t mappings[] =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\"
        L"AppContainer\\Mappings";
    HKEY root = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, mappings, 0, KEY_READ, &root) != ERROR_SUCCESS)
        return TRUE;
    wchar_t** stale = NULL;
    size_t nstale = 0, cap = 0;
    for (DWORD i = 0;; i++) {
        wchar_t sub[128], moniker[128];
        DWORD sub_n = ARRAY_LEN(sub), mon_n = sizeof moniker;
        const LONG enumerated = RegEnumKeyExW(root, i, sub, &sub_n, NULL, NULL, NULL, NULL);
        if (enumerated == ERROR_MORE_DATA)
            continue;
        if (enumerated != ERROR_SUCCESS)
            break;
        if (RegGetValueW(root, sub, L"Moniker", RRF_RT_REG_SZ, NULL, moniker, &mon_n) !=
            ERROR_SUCCESS)
            continue;
        DWORD pid = 0;
        if (!child_profile_pid(moniker, &pid) || browser_alive(pid))
            continue;
        if (nstale == cap) {
            cap   = cap ? cap * 2 : 16;
            stale = xreallocarray(stale, cap, sizeof *stale);
        }
        const size_t len = wcslen(moniker) + 1;
        stale[nstale]    = xmalloc(len * sizeof *moniker);
        memcpy(stale[nstale++], moniker, len * sizeof *moniker);
    }
    RegCloseKey(root);
    for (size_t i = 0; i < nstale; i++) {
        DeleteAppContainerProfile(stale[i]);
        free(stale[i]);
    }
    free(stale);
    return TRUE;
}

/**
 * Get the SID of the shared registered app container of a kind: the same for every child of that
 * kind, so that a directory let in for a kind admits its children. Used for the network process,
 * whose directory lets that name in, and by the policy that grants it.
 * @param kind (SbKind)
 * @return (PSID) owned by the caller, or NULL
 */
static PSID container_name(SbKind kind) {
    char text[64];
    wchar_t name[64];
    snprintf(text, sizeof text, APP_NAME ".%s", container_kinds[kind]);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, name, (int)ARRAY_LEN(name));
    return container_sid(name, text, true);
}

/**
 * Register a new app container for one child, so two children of one kind cannot reach each other.
 * @param kind (SbKind)
 * @param text (char*) gets the profile name, deleted when the child ends
 * @param cap (size_t) size of the buffer at text
 * @return (PSID) owned by the caller, or NULL
 */
static PSID container_child(SbKind kind, char* text, size_t cap) {
    static INIT_ONCE swept = INIT_ONCE_STATIC_INIT;
    static volatile LONG serial;
    InitOnceExecuteOnce(&swept, container_sweep_once, NULL, NULL);
    u32 rnd[2] = {0, 0};
    if (BCryptGenRandom(NULL, (PUCHAR)rnd, sizeof rnd, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return NULL;
    const DWORD n = (DWORD)InterlockedIncrement(&serial);
    wchar_t name[80];
    snprintf(text, cap, "%s.%s.%lu.%08x%08x.%lu", APP_NAME, container_kinds[kind],
             (unsigned long)GetCurrentProcessId(), rnd[0], rnd[1], (unsigned long)n);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, name, (int)ARRAY_LEN(name));
    return container_sid(name, text, false);
}

/**
 * Delete the app container of a child that has ended.
 * @param p (SbProcess*)
 * @return (void)
 */
static void container_delete(SbProcess* p) {
    if (!p->appcontainer_sid)
        return;
    wchar_t* name         = wide(p->appcontainer_name);
    const HRESULT deleted = DeleteAppContainerProfile(name);
    if (FAILED(deleted))
        LOGE("sandbox", "app container %s delete failed %lx", p->appcontainer_name,
             (unsigned long)deleted);
    free(name);
    FreeSid(p->appcontainer_sid);
    p->appcontainer_sid     = NULL;
    p->appcontainer_name[0] = 0;
}

/**
 * Let somebody at a file or directory of ours, beside those who are let in already.
 * @param path (const char*)
 * @param who (PSID)
 * @param rights (DWORD)
 * @return (bool)
 */
static bool let_in(const char* path, PSID who, DWORD rights) {
    PACL before = NULL, after = NULL;
    PSECURITY_DESCRIPTOR d = NULL;
    wchar_t* name          = wide(path);
    EXPLICIT_ACCESS_W more = {.grfAccessPermissions = rights,
                              .grfAccessMode        = GRANT_ACCESS,
                              .grfInheritance       = SUB_CONTAINERS_AND_OBJECTS_INHERIT,
                              .Trustee = {.TrusteeForm = TRUSTEE_IS_SID, .ptstrName = (LPWSTR)who}};
    const bool ok = !GetNamedSecurityInfoW(name, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL,
                                           NULL, &before, NULL, &d) &&
                    !SetEntriesInAclW(1, &more, before, &after) &&
                    !SetNamedSecurityInfoW(name, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL,
                                           NULL, after, NULL);
    LocalFree(after);
    LocalFree(d);
    free(name);
    return ok;
}

/**
 * Let app containers of the least privileged kind run a program, which the folder of a program
 * installed for one user does not.
 * @param program (const char*)
 * @return (void)
 */
static void let_run(const char* program) {
    PSID packages = NULL;
    if (ConvertStringSidToSidA("S-1-15-2-2", &packages))
        let_in(program, packages, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE);
    LocalFree(packages);
}

/**
 * Let a child at its own token and at the objects it makes.
 * @param token (HANDLE)
 * @param container (PSID)
 * @return (bool)
 */
static bool let_itself(HANDLE token, PSID container) {
    _Alignas(TOKEN_USER) u8 room[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    EXPLICIT_ACCESS_W who[2];
    TOKEN_DEFAULT_DACL made = {0};
    DWORD n;
    if (!container || !GetTokenInformation(token, TokenUser, room, sizeof room, &n))
        return false;
    const PSID sids[2] = {((TOKEN_USER*)room)->User.Sid, container};
    for (int i = 0; i < 2; i++)
        who[i] = (EXPLICIT_ACCESS_W){
            .grfAccessPermissions = GENERIC_ALL,
            .grfAccessMode        = GRANT_ACCESS,
            .Trustee              = {.TrusteeForm = TRUSTEE_IS_SID, .ptstrName = (LPWSTR)sids[i]}};
    const bool ok = !SetEntriesInAclW(2, who, NULL, &made.DefaultDacl) &&
                    SetTokenInformation(token, TokenDefaultDacl, &made, sizeof made) &&
                    !SetSecurityInfo(token, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL,
                                     made.DefaultDacl, NULL);
    LocalFree(made.DefaultDacl);
    return ok;
}

/**
 * Make a copy of our token without privileges, whose groups can only forbid.
 * @return (HANDLE)
 */
static HANDLE weak_token(void) {
    static const WELL_KNOWN_SID_TYPE kept[] = {WinWorldSid, WinBuiltinUsersSid};
    _Alignas(TOKEN_GROUPS) u8 room[GROUPS_BYTES];
    TOKEN_GROUPS* all = (TOKEN_GROUPS*)room;
    HANDLE own = NULL, weak = NULL;
    DWORD n, ngone          = 0;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY |
                              TOKEN_ADJUST_DEFAULT | WRITE_DAC,
                          &own))
        return NULL;
    if (GetTokenInformation(own, TokenGroups, room, sizeof room, &n)) {
        SID_AND_ATTRIBUTES* gone = xcalloc(all->GroupCount + 1, sizeof *gone);
        for (DWORD i = 0; i < all->GroupCount; i++) {
            const DWORD flags = all->Groups[i].Attributes;
            bool keep         = (flags & SE_GROUP_LOGON_ID) || (flags & SE_GROUP_INTEGRITY);
            for (size_t k = 0; k < ARRAY_LEN(kept); k++)
                keep |= IsWellKnownSid(all->Groups[i].Sid, kept[k]) != 0;
            if (!keep)
                gone[ngone++].Sid = all->Groups[i].Sid;
        }
        if (!CreateRestrictedToken(own, DISABLE_MAX_PRIVILEGE, ngone, gone, 0, NULL, 0, NULL,
                                   &weak))
            weak = NULL;
        free(gone);
    }
    CloseHandle(own);
    return weak;
}

/**
 * Make a job for one process that ends with us, and that can neither touch a window, the clipboard
 * nor a setting of the system.
 * @param kind (SbKind)
 * @return (HANDLE)
 */
static HANDLE new_job(SbKind kind) {
    const SbLimits* most                   = &sandbox_limits[kind];
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION l = {
        .BasicLimitInformation = {.LimitFlags =
                                      JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                      JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                      JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION |
                                      JOB_OBJECT_LIMIT_PROCESS_MEMORY |
                                      (most->cpu_seconds ? JOB_OBJECT_LIMIT_PROCESS_TIME : 0),
                                  .ActiveProcessLimit = 1},
        .ProcessMemoryLimit    = (SIZE_T)most->memory};
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui = {
        JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
        JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
        JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
        JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD};
    l.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = most->cpu_seconds * 10000000ll;
    const HANDLE job                                         = CreateJobObjectW(NULL, NULL);
    if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &l, sizeof l) &&
        SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof ui))
        return job;
    if (job)
        CloseHandle(job);
    return NULL;
}

/**
 * Write the mitigation policies of a kind.
 * @param kind (SbKind)
 * @param out (DWORD64[2])
 * @return (void)
 */
static void mitigations(SbKind kind, DWORD64 out[2]) {
    out[0] = PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE |
             PROCESS_CREATION_MITIGATION_POLICY_FORCE_RELOCATE_IMAGES_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_BLOCK_NON_MICROSOFT_BINARIES_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_FONT_DISABLE_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON;
    if (kind != SB_RENDERER_JIT)
        out[0] |= PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON;
    out[1] = PROCESS_CREATION_MITIGATION_POLICY2_LOADER_INTEGRITY_CONTINUITY_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY2_MODULE_TAMPERING_PROTECTION_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY2_RESTRICT_INDIRECT_BRANCH_PREDICTION_ALWAYS_ON |
             PROCESS_CREATION_MITIGATION_POLICY2_SPECULATIVE_STORE_BYPASS_DISABLE_ALWAYS_ON;
}

typedef struct Launch {
    HANDLE channel, job, token;
    SECURITY_CAPABILITIES container;
    SID_AND_ATTRIBUTES internet;
    u8 internet_sid[SECURITY_MAX_SID_SIZE];
    DWORD64 mitigations[2];
    DWORD alone, least;
    wchar_t *program, *line;
} Launch;

/**
 * Fill the list of what goes with a new process.
 * @param l (Launch*)
 * @param list (LPPROC_THREAD_ATTRIBUTE_LIST)
 * @param policy_bytes (size_t)
 * @return (bool)
 */
static bool fill_attributes(Launch* l, LPPROC_THREAD_ATTRIBUTE_LIST list, size_t policy_bytes) {
    const struct {
        DWORD_PTR what;
        void* p;
        size_t n;
    } rows[ATTRIBUTES] = {
        {PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &l->channel, sizeof l->channel},
        {PROC_THREAD_ATTRIBUTE_JOB_LIST, &l->job, sizeof l->job},
        {PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &l->container, sizeof l->container},
        {PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY, &l->least, sizeof l->least},
        {PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &l->alone, sizeof l->alone},
        {PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, l->mitigations, policy_bytes},
    };

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        if (!UpdateProcThreadAttribute(list, 0, rows[i].what, rows[i].p, rows[i].n, NULL, NULL) &&
            COMPLETE)
            return false;
    return true;
}

/**
 * Append one required variable, reserving the final NUL that ends the environment block.
 * @param block (wchar_t*)
 * @param cap (size_t)
 * @param used (size_t*)
 * @param name (const wchar_t*)
 * @param value (const wchar_t*)
 * @return (bool)
 */
static bool env_entry(wchar_t* block, size_t cap, size_t* used, const wchar_t* name,
                      const wchar_t* value) {
    const size_t key = wcslen(name), len = wcslen(value);
    if (*used >= cap || key >= cap - *used || len >= cap - *used - key ||
        cap - *used - key - len < 3)
        return false;
    memcpy(block + *used, name, key * sizeof *block);
    *used += key;
    block[(*used)++] = L'=';
    memcpy(block + *used, value, (len + 1) * sizeof *block);
    *used += len + 1;
    block[*used] = L'\0';
    return true;
}

/**
 * Start the process with the system directory and the two AppData variables Windows requires.
 * @param l (Launch*)
 * @param policy_bytes (size_t)
 * @param out (PROCESS_INFORMATION*)
 * @return (bool)
 */
static bool launch(Launch* l, size_t policy_bytes, PROCESS_INFORMATION* out) {
    static const wchar_t* const folders[] = {L"APPDATA", L"LOCALAPPDATA"};
    SIZE_T n                              = 0;
    STARTUPINFOEXW s                      = {.StartupInfo.cb = sizeof s};
    wchar_t block[1024], system[1024];
    const UINT got_system = GetWindowsDirectoryW(system, (UINT)ARRAY_LEN(system));
    if (!got_system || got_system >= ARRAY_LEN(system))
        return false;
    size_t used = 0;
    for (size_t i = 0; i < ARRAY_LEN(folders); i++) {
        wchar_t value[1024];
        const DWORD got = GetEnvironmentVariableW(folders[i], value, (DWORD)ARRAY_LEN(value));
        if (!got || got >= ARRAY_LEN(value) ||
            !env_entry(block, ARRAY_LEN(block), &used, folders[i], value))
            return false;
    }
    if (!env_entry(block, ARRAY_LEN(block), &used, L"SystemRoot", system))
        return false;
    InitializeProcThreadAttributeList(NULL, ATTRIBUTES, 0, &n);
    s.lpAttributeList = xmalloc(n);
    bool ok           = InitializeProcThreadAttributeList(s.lpAttributeList, ATTRIBUTES, 0, &n);
    if (ok) {
        ok = fill_attributes(l, s.lpAttributeList, policy_bytes) &&
             CreateProcessAsUserW(l->token, l->program, l->line, NULL, NULL, TRUE,
                                  EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT |
                                      DETACHED_PROCESS,
                                  block, system, &s.StartupInfo, out);
        if (!ok)
            LOGE("sandbox", "create failed %lu bytes %zu", (unsigned long)GetLastError(),
                 policy_bytes);
        DeleteProcThreadAttributeList(s.lpAttributeList);
    } else {
        LOGE("sandbox", "attrlist init failed %lu", (unsigned long)GetLastError());
    }
    free(s.lpAttributeList);
    return ok;
}

/**
 * Start a child.
 * @param p (SbProcess*)
 * @param program (const char*)
 * @param child_end (IpcHandle)
 * @return (bool)
 */
bool sb_sys_start(SbProcess* p, const char* program, IpcHandle child_end) {
    Launch l             = {.channel = (HANDLE)child_end,
                            .job     = new_job(p->kind),
                            .token   = weak_token(),
                            .program = wide(program)};
    const bool per_child = p->kind != SB_NETWORK;
    if (per_child) {
        l.container.AppContainerSid =
            container_child(p->kind, p->appcontainer_name, sizeof p->appcontainer_name);
        p->appcontainer_sid = l.container.AppContainerSid;
    } else
        l.container.AppContainerSid = container_name(p->kind);
    DWORD n                  = sizeof l.internet_sid;
    PROCESS_INFORMATION made = {0};
    Buf line                 = {0};
    buf_printf(&line, "\"%s\" " ARGUMENT "%llu", program, (unsigned long long)child_end);
    buf_putc(&line, 0);
    l.line = wide(line.p);
    if (p->kind == SB_NETWORK &&
        CreateWellKnownSid(WinCapabilityInternetClientSid, NULL, l.internet_sid, &n)) {
        l.internet                  = (SID_AND_ATTRIBUTES){l.internet_sid, SE_GROUP_ENABLED};
        l.container.Capabilities    = &l.internet;
        l.container.CapabilityCount = 1;
    }
    l.alone = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    l.least = PROCESS_CREATION_ALL_APPLICATION_PACKAGES_OPT_OUT;
    mitigations(p->kind, l.mitigations);
    let_run(program);
    if (!l.job || !l.token || !l.container.AppContainerSid)
        LOGE("sandbox", "start prep job %p token %p sid %p err %lu", (void*)l.job, (void*)l.token,
             (void*)l.container.AppContainerSid, (unsigned long)GetLastError());
    const bool itself =
        l.token && l.container.AppContainerSid && let_itself(l.token, l.container.AppContainerSid);
    if (!itself)
        LOGE("sandbox", "let_itself failed %lu", (unsigned long)GetLastError());
    const bool ok =
        l.job && itself &&
        (launch(&l, sizeof l.mitigations, &made) || launch(&l, sizeof l.mitigations[0], &made));
    if (ok) {
        CloseHandle(made.hThread);
        p->process = (IpcHandle)made.hProcess;
        p->job     = (IpcHandle)l.job;
        p->pid     = made.dwProcessId;
    } else if (l.job) {
        CloseHandle(l.job);
    }
    if (l.token)
        CloseHandle(l.token);
    if (!per_child && l.container.AppContainerSid)
        FreeSid(l.container.AppContainerSid);
    CloseHandle(l.channel);
    free(l.program);
    free(l.line);
    buf_free(&line);
    return ok;
}

/**
 * Let the network process at its directory; the others need nothing made ahead of time.
 * @param kind (SbKind)
 * @param store (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool sb_sys_policy(SbKind kind, Str store, Buf* out) {
    if (!store.n)
        return true;
    char* path    = str_dupz(store);
    PSID who      = container_name(kind);
    const bool ok = who && let_in(path, who, FILE_GENERIC_READ | FILE_GENERIC_WRITE | DELETE);
    if (who)
        FreeSid(who);
    free(path);
    return ok;
}

/**
 * Return the pipe that the browser has named in the argument.
 * @param argument (const char*)
 * @return (IpcHandle)
 */
IpcHandle sb_sys_child_end(const char* argument) {
    const size_t n = sizeof ARGUMENT - 1;
    return strncmp(argument, ARGUMENT, n) ? IPC_NO_HANDLE
                                          : (IpcHandle)strtoull(argument + n, NULL, 10);
}

/**
 * Read one number about the token of this process; false when Windows does not answer.
 * @param token (HANDLE)
 * @param what (TOKEN_INFORMATION_CLASS)
 * @param out (DWORD*)
 * @return (bool)
 */
static bool token_dword(HANDLE token, TOKEN_INFORMATION_CLASS what, DWORD* out) {
    DWORD n = 0;
    *out    = 0;
    return GetTokenInformation(token, what, out, sizeof *out, &n) != 0;
}

/**
 * Remove every privilege, for good, and go down to the lowest integrity level.
 * @param token (HANDLE)
 * @param lowest (bool)
 * @return (bool)
 */
static bool drop_rights(HANDLE token, bool lowest) {
    _Alignas(TOKEN_PRIVILEGES) u8 room[2048];
    TOKEN_PRIVILEGES* all = (TOKEN_PRIVILEGES*)room;
    DWORD n;
    if (!GetTokenInformation(token, TokenPrivileges, room, sizeof room, &n))
        return false;
    for (DWORD i = 0; i < all->PrivilegeCount; i++)
        all->Privileges[i].Attributes = SE_PRIVILEGE_REMOVED;
    AdjustTokenPrivileges(token, FALSE, all, 0, NULL, NULL);
    if (!GetTokenInformation(token, TokenPrivileges, room, sizeof room, &n) || all->PrivilegeCount)
        return false;
    TOKEN_MANDATORY_LABEL level = {.Label.Attributes = SE_GROUP_INTEGRITY};
    if (!lowest)
        return true;
    if (!ConvertStringSidToSidA("S-1-16-0", &level.Label.Sid))
        return false;
    const bool ok = SetTokenInformation(token, TokenIntegrityLevel, &level, sizeof level);
    LocalFree(level.Label.Sid);
    return ok;
}

/**
 * Tell which of the mitigation policies are really in force, as layers.
 * @return (u32)
 */
static u32 layers_in_force(void) {
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY calls   = {0};
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY children      = {0};
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY ext = {0};
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY code           = {0};
    const HANDLE me                                       = GetCurrentProcess();
    BOOL in_job                                           = FALSE;
    u32 layers                                            = 0;
    GetProcessMitigationPolicy(me, ProcessSystemCallDisablePolicy, &calls, sizeof calls);
    GetProcessMitigationPolicy(me, ProcessChildProcessPolicy, &children, sizeof children);
    GetProcessMitigationPolicy(me, ProcessExtensionPointDisablePolicy, &ext, sizeof ext);
    GetProcessMitigationPolicy(me, ProcessDynamicCodePolicy, &code, sizeof code);
    if (calls.DisallowWin32kSystemCalls && children.NoChildProcessCreation &&
        ext.DisableExtensionPoints)
        layers |= SB_LAYER_MITIGATIONS;
    if (code.ProhibitDynamicCode)
        layers |= SB_LAYER_NO_NEW_CODE;
    if (IsProcessInJob(me, NULL, &in_job) && in_job)
        layers |= SB_LAYER_JOB;
    return layers;
}

/**
 * Tell whether a token is denied access to an object that only admits ALL APPLICATION PACKAGES.
 * @param token (HANDLE)
 * @return (bool)
 */
static bool denied_all_packages(HANDLE token) {
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:SYG:SYD:(A;;0x1;;;WD)(A;;0x1;;;S-1-15-2-1)", SDDL_REVISION_1, &sd, NULL))
        return false;
    HANDLE imp = NULL;
    bool ok    = false;
    if (DuplicateToken(token, SecurityIdentification, &imp)) {
        GENERIC_MAPPING map = {0x1, 0x2, 0x4, 0x7};
        PRIVILEGE_SET privs = {0};
        DWORD priv_len = sizeof privs, granted = 0;
        BOOL allowed = FALSE;
        ok = AccessCheck(sd, imp, 0x1, &map, &privs, &priv_len, &granted, &allowed) && !allowed;
        CloseHandle(imp);
    }
    LocalFree(sd);
    return ok;
}

/**
 * Tell whether a token is a less-privileged app container. Refuse when the query answers no;
 * only fall back to AccessCheck against ALL APPLICATION PACKAGES when the query itself fails.
 * @param token (HANDLE)
 * @return (bool)
 */
static bool appcontainer_token(HANDLE token) {
    DWORD value = 0;
    if (!token_dword(token, TokenIsAppContainer, &value) || !value)
        return false;
    if (token_dword(token, TokenIsLessPrivilegedAppContainer, &value))
        return value != 0;
    return denied_all_packages(token);
}

/**
 * Take the last rights away and see what holds.
 * @param e (const SbEnter*)
 * @param layers (u32*)
 * @return (bool)
 */
bool sb_sys_enter(const SbEnter* e, u32* layers) {
    HANDLE token;
    if (!OpenProcessToken(
            GetCurrentProcess(),
            TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_PRIVILEGES | TOKEN_ADJUST_DEFAULT, &token))
        return false;
    *layers = layers_in_force();
    if (appcontainer_token(token))
        *layers |= SB_LAYER_APPCONTAINER;
    if (drop_rights(token, e->kind != SB_NETWORK))
        *layers |= SB_LAYER_NO_PRIVILEGES;
    CloseHandle(token);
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
 * Build the path of a child program, placing any kind suffix before a .exe extension.
 * @param base (const char*)
 * @param suffix (const char*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void sb_sys_program(const char* base, const char* suffix, char* out, size_t cap) {
    const size_t len = strlen(base);
    if (len >= 4 && str_ieq(str_n(base + len - 4, 4), S(".exe")))
        snprintf(out, cap, "%.*s%s%s", (int)(len - 4), base, suffix, base + len - 4);
    else
        snprintf(out, cap, "%s%s", base, suffix);
}

/**
 * Return the layers a child has to have.
 * @param kind (SbKind)
 * @return (u32)
 */
u32 sb_sys_required(SbKind kind) {
    if (!COMPLETE)
        return 0;
    return SB_LAYER_APPCONTAINER | SB_LAYER_JOB | SB_LAYER_MITIGATIONS | SB_LAYER_NO_PRIVILEGES |
           (kind == SB_RENDERER_JIT ? 0 : SB_LAYER_NO_NEW_CODE);
}

/**
 * Tell whether a child has ended.
 * @param p (SbProcess*)
 * @return (bool)
 */
bool sb_sys_ended(SbProcess* p) {
    return WaitForSingleObject((HANDLE)p->process, 0) != WAIT_TIMEOUT;
}

/**
 * End a child and close what we hold of it.
 * @param p (SbProcess*)
 * @return (void)
 */
void sb_sys_end(SbProcess* p) {
    if (p->process != IPC_NO_HANDLE) {
        if (!p->ended)
            TerminateProcess((HANDLE)p->process, 1);
        CloseHandle((HANDLE)p->job);
        const bool stopped = WaitForSingleObject((HANDLE)p->process, 5000) == WAIT_OBJECT_0;
        CloseHandle((HANDLE)p->process);
        if (!stopped && p->appcontainer_sid) {
            LOGE("sandbox", "child did not stop; defer app container removal");
            FreeSid(p->appcontainer_sid);
            p->appcontainer_sid = NULL;
        }
        p->process = p->job = IPC_NO_HANDLE;
    }
    container_delete(p);
}

/**
 * Return the memory of a child that it does not share.
 * @param p (const SbProcess*)
 * @return (u64)
 */
u64 sb_sys_footprint(const SbProcess* p) {
    PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
    return GetProcessMemoryInfo((HANDLE)p->process, (PROCESS_MEMORY_COUNTERS*)&m, sizeof m)
               ? m.PrivateUsage
               : 0;
}

/**
 * Write the path of this program.
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
bool sb_sys_self(char* out, size_t cap) {
    wchar_t path[1024];
    const DWORD n = GetModuleFileNameW(NULL, path, ARRAY_LEN(path));
    return n && n < ARRAY_LEN(path) &&
           WideCharToMultiByte(CP_UTF8, 0, path, -1, out, (int)cap, NULL, NULL) > 0;
}
#endif
