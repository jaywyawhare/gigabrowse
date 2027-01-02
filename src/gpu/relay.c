#include "internal.h"
#include "os.h"
#include <pthread.h>
#include <stdatomic.h>

enum { RELAYS_MAX = 32 };

static const IpcMessage messages[] = {
    [GPU_MSG_ROOM]  = IPC_MESSAGE(GpuRoom, IPC_BROKER, IPC_NUM(GpuRoom, out, 1),
                                  IPC_MEMORY(GpuRoom, memory, GPU_ROOM_MAX)),
    [GPU_MSG_RUN]   = IPC_MESSAGE(GpuRun, IPC_CHILD, IPC_NUM(GpuRun, bytes, GPU_ROOM_MAX),
                                  IPC_NUM(GpuRun, wait, 1)),
    [GPU_MSG_ALIVE] = IPC_MESSAGE(GpuAlive, IPC_BROKER, IPC_NUM(GpuAlive, yes, 1)),
    [GPU_MSG_DONE] =
        IPC_MESSAGE(GpuDone, IPC_BROKER, IPC_NUM(GpuDone, lost, 1), IPC_NUM(GpuDone, slow, 1),
                    IPC_NUM(GpuDone, rough, 1), IPC_NUM(GpuDone, lacks, GPU_NO_ALL),
                    IPC_STR(GpuDone, say, GPU_SAY_MAX)),
    [GPU_MSG_WANT] = IPC_MESSAGE(GpuWant, IPC_CHILD, IPC_NUM(GpuWant, out, 1),
                                 IPC_NUM(GpuWant, bytes, GPU_ROOM_MAX))};

const IpcProtocol gpu_relay_protocol = {"graphics", messages, ARRAY_LEN(messages)};

static atomic_bool g_webgpu;

/**
 * Let pages that ask be given a process for WebGPU, or no longer.
 * @param on (bool)
 * @return (void)
 */
void gpu_allow_webgpu(bool on) { atomic_store(&g_webgpu, on); }

typedef struct Relay {
    IpcChannel* page;
    SbProcess* chip;
    SbKind kind;
    IpcShm rooms[2];
} Relay;

static atomic_int g_relays;

/**
 * Make memory that a page asks for, and give it to both sides.
 * @param r (Relay*)
 * @param m (const GpuWant*)
 * @return (bool)
 */
static bool room(Relay* r, const GpuWant* m) {
    IpcShm* s = &r->rooms[m->out];
    ipc_shm_free(s);
    if (!ipc_shm_new(s, m->bytes, true))
        return false;
    const GpuRoom given = {.out = m->out, .memory = ipc_shm_share(s)};
    return ipc_send(sandbox_channel(r->chip), GPU_MSG_ROOM, 0, &given) &&
           ipc_send(r->page, GPU_MSG_ROOM, 0, &given);
}

/**
 * Have a batch done and say that it is.
 * @param r (Relay*)
 * @param m (const GpuRun*)
 * @return (bool)
 */
static bool batch(Relay* r, const GpuRun* m) {
    IpcIncoming in;
    IpcChannel* c = sandbox_channel(r->chip);
    if (m->bytes > r->rooms[false].n || !ipc_send(c, GPU_MSG_RUN, 0, m))
        return false;
    do
        if (ipc_recv(c, &in, GPU_ANSWER_MS) != IPC_GOT || !ipc_send(r->page, in.id, 0, in.body))
            return false;
    while (in.id == GPU_MSG_ALIVE);
    return in.id == GPU_MSG_DONE;
}

/**
 * Thread: serve a page until it, or the process for it, is gone.
 * @param ud (void*) Relay
 * @return (void*)
 */
static void* serve(void* ud) {
    Relay* r = ud;
    r->chip  = sandbox_start_ready(r->kind);
    bool ok  = r->chip != NULL;
    if (ok) {
        ipc_set_protocol(sandbox_channel(r->chip), &gpu_protocol);
        ok = ipc_send(r->page, GPU_MSG_DONE, 0, &(GpuDone){0});
    }
    while (ok) {
        IpcIncoming in;
        ok = ipc_recv(r->page, &in, -1) == IPC_GOT &&
             (in.id == GPU_MSG_WANT ? room(r, in.body) : batch(r, in.body));
    }
    sandbox_end(r->chip);
    ipc_free(r->page);
    ipc_shm_free(&r->rooms[0]);
    ipc_shm_free(&r->rooms[1]);
    free(r);
    atomic_fetch_sub(&g_relays, 1);
    return NULL;
}

/**
 * Give a page in a renderer a process for the chip, in the background.
 * @param out (IpcHandle*) gets what the renderer is to call gpu_join with, the caller's
 * @param webgpu (bool) for WebGPU, else for WebGL
 * @return (bool) false: there are too many
 */
bool gpu_relay(IpcHandle* out, bool webgpu) {
    IpcHandle ends[2];
    pthread_t th;
    const SbKind kind = webgpu ? SB_WEBGPU : SB_GPU;
    if ((webgpu && !atomic_load(&g_webgpu)) || !sandbox_can_start(kind))
        return false;
    if (atomic_fetch_add(&g_relays, 1) >= RELAYS_MAX || !ipc_pair(ends)) {
        atomic_fetch_sub(&g_relays, 1);
        return false;
    }
    Relay* r         = xcalloc(1, sizeof *r);
    r->page          = ipc_open(ends[0], IPC_BROKER, &gpu_relay_protocol);
    r->rooms[0].peer = r->rooms[1].peer = IPC_NO_HANDLE;
    r->kind                             = kind;
    if (pthread_create(&th, NULL, serve, r)) {
        ipc_free(r->page);
        free(r);
        os_sock_close((int)ends[1]);
        atomic_fetch_sub(&g_relays, 1);
        return false;
    }
    pthread_detach(th);
    *out = ends[1];
    return true;
}
