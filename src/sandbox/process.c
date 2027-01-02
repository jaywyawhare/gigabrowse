#include "internal.h"
#include "appinfo.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

const char* const sandbox_kind_names[SB_KINDS] = {
    "decoder",       "renderer", "renderer with JIT", "network",      "media reader", "PDF reader",
    "video decoder", "gpu",      "phone link",        "proxy script", "webgpu"};

const SbLimits sandbox_limits[SB_KINDS] = {
    [SB_DECODER]      = {.memory = 3ull << 30, .cpu_seconds = 60, .open_handles = 16},
    [SB_RENDERER]     = {.memory = 8ull << 30, .open_handles = 256},
    [SB_RENDERER_JIT] = {.memory = 8ull << 30, .open_handles = 256},
    [SB_NETWORK]      = {.memory = 2ull << 30, .open_handles = 1024},
    [SB_MEDIA]        = {.memory = 1ull << 30, .open_handles = 16},
    [SB_PDF]          = {.memory = 3ull << 30, .open_handles = 64},
    [SB_GPU]          = {.memory = 6ull << 30, .open_handles = 256},
    [SB_WEBGPU]       = {.memory = 6ull << 30, .open_handles = 256},
    [SB_VIDEO]        = {.memory = 3ull << 30, .open_handles = 16},
    [SB_PHONE]        = {.memory = 256ull << 20, .open_handles = 16},
    [SB_PAC]          = {.memory = 512ull << 20, .open_handles = 16},
};

static const IpcMessage control_messages[] = {
    [SB_MSG_ENTER] =
        IPC_MESSAGE(SbEnter, IPC_BROKER, IPC_NUM(SbEnter, kind, SB_KINDS - 1),
                    IPC_BLOB(SbEnter, policy, 256 << 10), IPC_STR(SbEnter, store, 4096)),
    [SB_MSG_ENTERED] = IPC_MESSAGE(SbEntered, IPC_CHILD, IPC_NUM(SbEntered, layers, 0xFFFF)),
};

const IpcProtocol sandbox_control_protocol = {"control", control_messages,
                                              ARRAY_LEN(control_messages)};

enum { READY_MS = SANDBOX_START_MS / 2, SPARES_MAX = 3 };

static const u8 spares_wanted[SB_KINDS] = {
    [SB_DECODER] = 3, [SB_RENDERER] = 1, [SB_RENDERER_JIT] = 1, [SB_MEDIA] = 1, [SB_PDF] = 1};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_program[1000];
static SbProcess* g_spare[SB_KINDS][SPARES_MAX];
static int g_nspare[SB_KINDS];
static int g_starting[SB_KINDS];
static u64 g_cool_gen[SB_KINDS];

typedef struct SpareJob {
    SbKind kind;
    u64 gen;
} SpareJob;

/**
 * Start children from this program instead of the one beside the browser.
 * @param path (const char*)
 * @return (void)
 */
void sandbox_set_program(const char* path) {
    pthread_mutex_lock(&g_lock);
    snprintf(g_program, sizeof g_program, "%s", path);
    pthread_mutex_unlock(&g_lock);
}

/**
 * Write the path of a child program from the base and the end that tells kinds apart.
 * @param base (const char*)
 * @param suffix (const char*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void sb_child_path(const char* base, const char* suffix, char* out, size_t cap) {
    const size_t n = strlen(base);
    if (n > 3 && !strcmp(base + n - 3, ".so"))
        snprintf(out, cap, "%.*s%s.so", (int)(n - 3), base, suffix);
    else
        snprintf(out, cap, "%s%s", base, suffix);
}

/**
 * Find the program children are started from: beside this one, or where an app bundle has it.
 * @param kind (SbKind)
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool find_program(SbKind kind, char* out, size_t cap) {
    static const char* const places[] = {"browser-child", "../Helpers/browser-child",
                                         "../lib/" APP_PROGRAM "/browser-child",
                                         "browser-child.exe"};
    pthread_mutex_lock(&g_lock);
    if (!g_program[0]) {
        char self[1024] = "";
        const char* end = sb_sys_self(self, sizeof self) ? strrchr(self, '/') : NULL;
        const char* alt = strrchr(self, '\\');
        end             = alt > end ? alt : end;
        for (size_t i = 0; end && i < ARRAY_LEN(places); i++) {
            snprintf(out, cap, "%.*s%s", (int)(end + 1 - self), self, places[i]);
            FILE* f = fopen(out, "rb");
            if (f) {
                fclose(f);
                snprintf(g_program, sizeof g_program, "%s", out);
                break;
            }
        }
    }
    const char* suffix = kind == SB_RENDERER_JIT ? "-jit"
                         : kind == SB_GPU        ? "-gpu"
                         : kind == SB_WEBGPU     ? "-gpu"
                         : kind == SB_NETWORK    ? "-net"
                         : kind == SB_PHONE      ? "-net"
                                                 : "";
    if (g_program[0])
        sb_child_path(g_program, suffix, out, cap);
    else
        out[0] = 0;
    if (out[0])
        sb_sys_kept(g_program, out, cap);
    pthread_mutex_unlock(&g_lock);
    return out[0] != 0;
}

/**
 * Tell whether there is a program to start children of a kind from.
 * @param kind (SbKind)
 * @return (bool)
 */
bool sandbox_can_start(SbKind kind) {
    char program[1024];
    FILE* f = find_program(kind, program, sizeof program) ? fopen(program, "rb") : NULL;
    if (f)
        fclose(f);
    return f != NULL;
}

/**
 * Tell whether a child of a kind can start and, where the sandbox may fail, enters its sandbox.
 * @param kind (SbKind)
 * @return (bool)
 */
bool sandbox_can_confine(SbKind kind) {
    if (!sandbox_can_start(kind))
        return false;
    if (!sb_sys_may_fail)
        return true;
    SbProcess* ready = sandbox_start_ready(kind);
    const bool ok    = ready != NULL;
    sandbox_end(ready);
    return ok;
}

/**
 * Start a child and tell it which sandbox to enter.
 * @param kind (SbKind)
 * @param store (Str)
 * @return (SbProcess*)
 */
SbProcess* sandbox_start(SbKind kind, Str store) {
    char program[1024];
    IpcHandle ends[2];
    Buf policy = {0};
    if (!find_program(kind, program, sizeof program) || !sb_sys_policy(kind, store, &policy) ||
        !ipc_pair(ends)) {
        LOGE("sandbox", "no program or policy for a %s", sandbox_kind_names[kind]);
        buf_free(&policy);
        return NULL;
    }
    SbProcess* p = xcalloc(1, sizeof *p);
    *p           = (SbProcess){.kind = kind, .process = IPC_NO_HANDLE, .job = IPC_NO_HANDLE};
    p->channel   = ipc_open(ends[0], IPC_BROKER, &sandbox_control_protocol);
    if (!sb_sys_start(p, program, ends[1])) {
        LOGE("sandbox", "cannot start %s", program);
        p->ended = true;
        sandbox_end(p);
        p = NULL;
    } else {
        ipc_set_peer(p->channel, p->process);
        ipc_send(p->channel, SB_MSG_ENTER, 0,
                 &(SbEnter){.kind = kind, .policy = buf_str(&policy), .store = store});
    }
    buf_free(&policy);
    return p;
}

/**
 * Wait for the child's word that it is inside, and hold it to what its system must provide. The
 * child has seen nothing but our own message until then, so that word can be trusted.
 * @param p (SbProcess*)
 * @param timeout_ms (int)
 * @return (bool)
 */
bool sandbox_ready(SbProcess* p, int timeout_ms) {
    if (p->ready)
        return true;
    IpcIncoming in;
    if (ipc_recv(p->channel, &in, timeout_ms) != IPC_GOT || in.id != SB_MSG_ENTERED)
        return false;
    p->layers          = ((const SbEntered*)in.body)->layers;
    const u32 required = sb_sys_required(p->kind);
    p->ready           = (p->layers & required) == required;
    if (!p->ready)
        LOGE("sandbox", "a %s has layers %x of %x", sandbox_kind_names[p->kind], p->layers,
             required);
    return p->ready;
}

/**
 * Return the channel to a child; it is the process's own.
 * @param p (SbProcess*)
 * @return (IpcChannel*)
 */
IpcChannel* sandbox_channel(SbProcess* p) { return p->channel; }

/**
 * Return the layers that hold a ready child.
 * @param p (const SbProcess*)
 * @return (u32)
 */
u32 sandbox_layers(const SbProcess* p) { return p->layers; }

/**
 * Return the number of a child's process.
 * @param p (const SbProcess*)
 * @return (i64)
 */
i64 sandbox_pid(const SbProcess* p) { return p->pid; }

/**
 * Return how much memory belongs to a child alone, 0 when that cannot be told.
 * @param p (const SbProcess*)
 * @return (u64)
 */
u64 sandbox_footprint(const SbProcess* p) { return p->ended ? 0 : sb_sys_footprint(p); }

/**
 * Tell whether a child is no more.
 * @param p (SbProcess*)
 * @return (bool)
 */
bool sandbox_ended(SbProcess* p) {
    if (!p->ended)
        p->ended = sb_sys_ended(p);
    return p->ended;
}

/**
 * End a child and free it.
 * @param p (SbProcess*)
 * @return (void)
 */
void sandbox_end(SbProcess* p) {
    if (!p)
        return;
    sandbox_ended(p);
    sb_sys_end(p);
    ipc_free(p->channel);
    free(p);
}

/**
 * Start a child and wait until it is ready.
 * @param kind (SbKind)
 * @return (SbProcess*) or NULL
 */
SbProcess* sandbox_start_ready(SbKind kind) {
    static atomic_bool told;
    for (int tries = 0; tries < 2; tries++) {
        const f64 begun = now_ms();
        SbProcess* p    = sandbox_start(kind, S(""));
        if (p && sandbox_ready(p, READY_MS))
            return p;
        sandbox_end(p);
        if (!p || now_ms() - begun >= READY_MS)
            break;
    }
    if (!atomic_exchange(&told, true))
        LOGE("sandbox", "a %s could not start or enter its sandbox; what it is for will be missing",
             sandbox_kind_names[kind]);
    return NULL;
}

/**
 * Thread that makes one spare child of a kind in parallel with other warmers.
 * @param arg (void*)
 * @return (void*)
 */
static void* make_spare(void* arg) {
    SpareJob* j       = arg;
    const SbKind kind = j->kind;
    const u64 gen     = j->gen;
    free(j);
    pthread_mutex_lock(&g_lock);
    const bool stale = g_cool_gen[kind] != gen;
    pthread_mutex_unlock(&g_lock);
    if (stale)
        return NULL;
    SbProcess* p = sandbox_start_ready(kind);
    pthread_mutex_lock(&g_lock);
    if (g_cool_gen[kind] == gen) {
        g_starting[kind]--;
        if (p && g_nspare[kind] < spares_wanted[kind]) {
            g_spare[kind][g_nspare[kind]++] = p;
            p                               = NULL;
        }
    }
    pthread_mutex_unlock(&g_lock);
    sandbox_end(p);
    return NULL;
}

/**
 * See to it that spare children of a kind are there soon, starting missing ones in parallel.
 * @param kind (SbKind)
 * @return (void)
 */
void sandbox_warm(SbKind kind) {
    pthread_mutex_lock(&g_lock);
    while (g_nspare[kind] + g_starting[kind] < spares_wanted[kind]) {
        SpareJob* j = xmalloc(sizeof *j);
        *j          = (SpareJob){.kind = kind, .gen = g_cool_gen[kind]};
        pthread_t t;
        if (pthread_create(&t, NULL, make_spare, j)) {
            free(j);
            break;
        }
        pthread_detach(t);
        g_starting[kind]++;
    }
    pthread_mutex_unlock(&g_lock);
}

/**
 * Take a spare child of a kind, or NULL when none is left.
 * @param kind (SbKind)
 * @return (SbProcess*)
 */
static SbProcess* take_spare(SbKind kind) {
    for (;;) {
        pthread_mutex_lock(&g_lock);
        SbProcess* p = g_nspare[kind] ? g_spare[kind][--g_nspare[kind]] : NULL;
        pthread_mutex_unlock(&g_lock);
        if (!p || !sandbox_ended(p))
            return p;
        sandbox_end(p);
    }
}

/**
 * Take a spare child of a kind, or start one here if there is none, and have the next one made.
 * @param kind (SbKind)
 * @return (SbProcess*)
 */
SbProcess* sandbox_take(SbKind kind) {
    SbProcess* p = take_spare(kind);
    if (!p)
        p = sandbox_start_ready(kind);
    if (p)
        sandbox_warm(kind);
    return p;
}

/**
 * End the spare children, also those that are still being made.
 * @return (void)
 */
void sandbox_cool(void) {
    for (int i = 0; i < SB_KINDS; i++) {
        pthread_mutex_lock(&g_lock);
        g_cool_gen[i]++;
        g_starting[i] = 0;
        pthread_mutex_unlock(&g_lock);
        for (SbProcess* p; (p = take_spare((SbKind)i));)
            sandbox_end(p);
    }
}
