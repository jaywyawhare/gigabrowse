#if defined(_WIN32)
#include "internal.h"
#include <windows.h>
#include <aclapi.h>
#include <psapi.h>
#include <sddl.h>
#include <stdio.h>
#include <userenv.h>

#define ARGUMENT "--sandbox-child="

enum { ATTRIBUTES = 6, GROUPS_BYTES = 16 << 10, CONTAINER_SLOTS = 1024, CONTAINER_TRIES = 5 };

enum { NAME_CHARS = 64 };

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

/**
 * Give the app container of a name. Windows starts processes only in registered ones.
 * @param name (const wchar_t*)
 * @return (PSID) to be freed with FreeSid, NULL when it cannot be registered
 */
static PSID registered(const wchar_t* name) {
    static SRWLOCK one = SRWLOCK_INIT;
    PSID sid           = NULL;
    HRESULT done       = E_FAIL;
    AcquireSRWLockExclusive(&one);
    for (int i = 0; i < CONTAINER_TRIES && FAILED(done) && done != E_NOTIMPL; i++) {
        Sleep(i ? 10u << i : 0);
        done = CreateAppContainerProfile(name, name, name, NULL, 0, &sid);
        if (done == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
            done = DeriveAppContainerSidFromAppContainerName(name, &sid);
    }
    ReleaseSRWLockExclusive(&one);
    if (SUCCEEDED(done))
        return sid;
    SID_IDENTIFIER_AUTHORITY apps = SECURITY_APP_PACKAGE_AUTHORITY;
    if (!COMPLETE && done == E_NOTIMPL &&
        AllocateAndInitializeSid(&apps, 8, 2, 1, 2, 3, 4, 5, 6, 7, &sid))
        return sid;
    LOGE("sandbox", "no app container: error %lx", (unsigned long)done);
    return NULL;
}

/**
 * Give a new child an app container that no other child has now; the network process always gets
 * the same one, which its directory lets in.
 * @param kind (SbKind)
 * @param held (HANDLE*) keeps the container the child's until it is closed
 * @return (PSID)
 */
static PSID container_of(SbKind kind, HANDLE* held) {
    wchar_t name[NAME_CHARS] = L"GigaBrowse.network", lock[NAME_CHARS];
    *held                    = NULL;
    for (int i = 0; kind != SB_NETWORK && !*held; i++) {
        if (i == CONTAINER_SLOTS)
            return NULL;
        swprintf(name, NAME_CHARS, L"GigaBrowse.%d.%d", (int)kind, i);
        swprintf(lock, NAME_CHARS, L"Global\\%ls", name);
        *held = CreateMutexW(NULL, FALSE, lock);
        if (*held && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(*held);
            *held = NULL;
        }
    }
    return registered(name);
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
 * Start the process with an environment that names only the system's directory, also as app data.
 * @param l (Launch*)
 * @param policy_bytes (size_t)
 * @param out (PROCESS_INFORMATION*)
 * @return (bool)
 */
static bool launch(Launch* l, size_t policy_bytes, PROCESS_INFORMATION* out) {
    SIZE_T n         = 0;
    STARTUPINFOEXW s = {.StartupInfo.cb = sizeof s};
    wchar_t system[MAX_PATH], names[4 * MAX_PATH];
    const UINT length = GetWindowsDirectoryW(system, ARRAY_LEN(system));
    if (!length || length >= ARRAY_LEN(system))
        return false;
    static const wchar_t* const named[] = {L"APPDATA", L"LOCALAPPDATA", L"SystemRoot"};
    size_t end                          = 0;
    for (size_t i = 0; i < ARRAY_LEN(named); i++)
        end +=
            (size_t)swprintf(names + end, ARRAY_LEN(names) - end, L"%ls=%ls", named[i], system) + 1;
    names[end] = 0;
    InitializeProcThreadAttributeList(NULL, ATTRIBUTES, 0, &n);
    s.lpAttributeList = xmalloc(n);
    bool ok           = InitializeProcThreadAttributeList(s.lpAttributeList, ATTRIBUTES, 0, &n);
    if (ok) {
        ok = fill_attributes(l, s.lpAttributeList, policy_bytes) &&
             CreateProcessAsUserW(l->token, l->program, l->line, NULL, NULL, TRUE,
                                  EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT |
                                      DETACHED_PROCESS,
                                  names, system, &s.StartupInfo, out);
        DeleteProcThreadAttributeList(s.lpAttributeList);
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
    HANDLE held              = NULL;
    Launch l                 = {.channel                   = (HANDLE)child_end,
                                .job                       = new_job(p->kind),
                                .token                     = weak_token(),
                                .container.AppContainerSid = container_of(p->kind, &held),
                                .program                   = wide(program)};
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
    const bool ok =
        l.job && l.token && let_itself(l.token, l.container.AppContainerSid) &&
        (launch(&l, sizeof l.mitigations, &made) || launch(&l, sizeof l.mitigations[0], &made));
    if (ok) {
        CloseHandle(made.hThread);
        p->process = (IpcHandle)made.hProcess;
        p->job     = (IpcHandle)l.job;
        p->slot    = (IpcHandle)held;
        p->pid     = made.dwProcessId;
    } else {
        if (l.job)
            CloseHandle(l.job);
        if (held)
            CloseHandle(held);
    }
    if (l.token)
        CloseHandle(l.token);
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
    char* path = str_dupz(store);
    HANDLE held;
    PSID who      = container_of(kind, &held);
    const bool ok = who && let_in(path, who, FILE_GENERIC_READ | FILE_GENERIC_WRITE | DELETE);
    FreeSid(who);
    if (held)
        CloseHandle(held);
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
 * Read one number about the token of this process, 0 when there is none.
 * @param token (HANDLE)
 * @param what (TOKEN_INFORMATION_CLASS)
 * @return (DWORD)
 */
static DWORD token_number(HANDLE token, TOKEN_INFORMATION_CLASS what) {
    DWORD value = 0, n;
    return GetTokenInformation(token, what, &value, sizeof value, &n) ? value : 0;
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
 * Nothing: this system has no compiler.
 * @param kind (SbKind)
 * @return (void)
 */
void sb_sys_before(SbKind kind) { UNUSED(kind); }

/**
 * Take the last rights away and see what holds.
 * @param e (const SbEnter*)
 * @param layers (u32*)
 * @return (bool)
 */
bool sb_sys_enter(const SbEnter* e, u32* layers) {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES | TOKEN_ADJUST_DEFAULT, &token))
        return false;
    *layers = layers_in_force();
    if (token_number(token, TokenIsAppContainer))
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
    if (p->process == IPC_NO_HANDLE)
        return;
    if (!p->ended)
        TerminateProcess((HANDLE)p->process, 1);
    CloseHandle((HANDLE)p->process);
    CloseHandle((HANDLE)p->job);
    if (p->slot)
        CloseHandle((HANDLE)p->slot);
    p->process = p->job = IPC_NO_HANDLE;
    p->slot             = 0;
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
