#include "internal.h"

enum {
    BATCH_FULL    = 32 << 20,
    BATCH_PATIENT = 512 << 20,
    ALIVE_MAX     = 300,
    BATCH_GOOD    = 1 << 20,
    ROOM_STEP     = 1 << 20
};

struct Gpu {
    SbProcess* process;
    IpcChannel* relay;
    IpcShm in, out;
    Buf batch;
    bool lost, busy, slow, rough;
    u32 lacks;
    bool patient;
    bool waits, idle;
    f64 sent;
    int alive;
    u32 next_id;
    VEC(u32) free_ids;
};

const IpcProtocol gpu_protocol = {
    "gpu",
    (const IpcMessage[]){
        [GPU_MSG_ROOM]  = IPC_MESSAGE(GpuRoom, IPC_BROKER, IPC_NUM(GpuRoom, out, 1),
                                      IPC_MEMORY(GpuRoom, memory, GPU_ROOM_MAX)),
        [GPU_MSG_RUN]   = IPC_MESSAGE(GpuRun, IPC_BROKER, IPC_NUM(GpuRun, bytes, GPU_ROOM_MAX),
                                      IPC_NUM(GpuRun, wait, 1)),
        [GPU_MSG_ALIVE] = IPC_MESSAGE(GpuAlive, IPC_CHILD, IPC_NUM(GpuAlive, yes, 1)),
        [GPU_MSG_DONE] =
            IPC_MESSAGE(GpuDone, IPC_CHILD, IPC_NUM(GpuDone, lost, 1), IPC_NUM(GpuDone, slow, 1),
                        IPC_NUM(GpuDone, rough, 1), IPC_NUM(GpuDone, lacks, GPU_NO_ALL),
                        IPC_STR(GpuDone, say, GPU_SAY_MAX))},
    GPU_MSG_COUNT};

static Gpu* (*g_open)(bool webgpu);

/**
 * Get processes in another way.
 * @param open (Gpu* (*)(bool webgpu))
 * @return (void)
 */
void gpu_open_by(Gpu* (*open)(bool webgpu)) { g_open = open; }

/**
 * Return the channel to where the commands go.
 * @param g (const Gpu*)
 * @return (IpcChannel*)
 */
static IpcChannel* channel(const Gpu* g) {
    return g->relay ? g->relay : sandbox_channel(g->process);
}

/**
 * Let go of whoever is behind the channel.
 * @param g (Gpu*)
 * @return (void)
 */
static void part(Gpu* g) {
    sandbox_end(g->process);
    ipc_free(g->relay);
    g->process = NULL;
    g->relay   = NULL;
}

/**
 * Use a process that the browser has started.
 * @param h (IpcHandle) taken
 * @return (Gpu*)
 */
Gpu* gpu_join(IpcHandle h) {
    IpcIncoming in;
    IpcChannel* c = ipc_open(h, IPC_CHILD, &gpu_relay_protocol);
    if (ipc_recv(c, &in, GPU_START_MS) != IPC_GOT || in.id != GPU_MSG_DONE) {
        ipc_free(c);
        return NULL;
    }
    Gpu* g      = xcalloc(1, sizeof *g);
    g->relay    = c;
    g->in.peer  = IPC_NO_HANDLE;
    g->out.peer = IPC_NO_HANDLE;
    return g;
}

/**
 * Start a process for the chip.
 * @param webgpu (bool) for WebGPU, else for WebGL
 * @return (Gpu*)
 */
static Gpu* start(bool webgpu) {
    if (g_open)
        return g_open(webgpu);
    SbProcess* p = sandbox_start_ready(webgpu ? SB_WEBGPU : SB_GPU);
    if (!p)
        return NULL;
    ipc_set_protocol(sandbox_channel(p), &gpu_protocol);
    Gpu* g      = xcalloc(1, sizeof *g);
    g->process  = p;
    g->in.peer  = IPC_NO_HANDLE;
    g->out.peer = IPC_NO_HANDLE;
    return g;
}

/**
 * Start a process for the chip, to draw for WebGL.
 * @return (Gpu*)
 */
Gpu* gpu_open(void) { return start(false); }

/**
 * Start a process for the chip that does what WebGPU asks.
 * @return (Gpu*)
 */
Gpu* gpu_open_webgpu(void) { return start(true); }

/**
 * End the process; what is done with it from now on has no effect.
 * @param g (Gpu*)
 * @return (void)
 */
void gpu_end(Gpu* g) {
    part(g);
    ipc_shm_free(&g->in);
    ipc_shm_free(&g->out);
    buf_free(&g->batch);
    g->lost = true;
    g->busy = false;
}

/**
 * End the process and forget all its objects; NULL is fine.
 * @param g (Gpu*)
 * @return (void)
 */
void gpu_close(Gpu* g) {
    if (!g)
        return;
    gpu_end(g);
    vec_free(&g->free_ids);
    free(g);
}

/**
 * Tell whether the process or the chip is gone.
 * @param g (const Gpu*)
 * @return (bool)
 */
bool gpu_lost(const Gpu* g) { return g->lost; }

/**
 * Tell whether it is gone because work took too long.
 * @param g (const Gpu*)
 * @return (bool)
 */
bool gpu_slow(const Gpu* g) { return g->slow; }

/**
 * Tell whether the chip smooths edges, as its last answer said.
 * @param g (const Gpu*)
 * @return (bool)
 */
bool gpu_smooth(const Gpu* g) { return !g->rough; }

/**
 * Tell what the chip cannot do, as its last answer said.
 * @param g (const Gpu*)
 * @return (u32) GPU_NO_ flags
 */
u32 gpu_lacks(const Gpu* g) { return g->lacks; }

/**
 * Return the memory of the child.
 * @param g (const Gpu*)
 * @return (u64)
 */
u64 gpu_footprint(const Gpu* g) { return g->process ? sandbox_footprint(g->process) : 0; }

/**
 * Return a number that no object has.
 * @param g (Gpu*)
 * @return (u32)
 */
u32 gpu_new_id(Gpu* g) { return g->free_ids.n ? vec_pop(&g->free_ids) : ++g->next_id; }

/**
 * Give a number back.
 * @param g (Gpu*)
 * @param id (u32)
 * @return (void)
 */
void gpu_drop_id(Gpu* g, u32 id) {
    if (id)
        vec_push(&g->free_ids, id);
}

/**
 * Give up: whoever is behind the channel is not to be trusted or not there.
 * @param g (Gpu*)
 * @param why (const char*)
 * @return (void)
 */
static void lose(Gpu* g, const char* why) {
    if (!g->lost)
        LOGW("gpu", "lost: %s", why);
    g->lost = true;
    g->busy = false;
    buf_free(&g->batch);
    part(g);
}

/**
 * Take the answer to the last batch, if it comes within so many milliseconds.
 * @param g (Gpu*)
 * @param ms (int)
 * @return (void)
 */
static void settle(Gpu* g, int ms) {
    IpcIncoming in;
    if (g->lost || !g->busy)
        return;
    IpcChannel* c     = channel(g);
    const IpcResult r = ipc_recv(c, &in, ms);
    if (r == IPC_NOTHING && now_ms() - g->sent < GPU_ANSWER_MS)
        return;
    if (r == IPC_GOT && in.id == GPU_MSG_ALIVE) {
        g->sent = now_ms();
        g->alive++;
        if (g->alive < ALIVE_MAX)
            return;
    }
    if (r != IPC_GOT || in.id != GPU_MSG_DONE) {
        lose(g, r == IPC_NOTHING ? "no answer" : ipc_why(c)[0] ? ipc_why(c) : "the process ended");
        return;
    }
    const GpuDone* d = in.body;
    g->busy          = false;
    g->alive         = 0;
    g->idle          = g->waits && !g->batch.n;
    if (d->say.n)
        LOGE("gpu", STR_FMT, STR_ARG(d->say));
    g->slow  = d->slow;
    g->rough = d->rough;
    g->lacks = d->lacks;
    if (d->lost)
        lose(g, "the chip gave up");
}

/**
 * Wait for the answer to the last batch.
 * @param g (Gpu*)
 * @return (void)
 */
static void finish(Gpu* g) {
    const f64 until = now_ms() + GPU_ANSWER_MS;
    while (g->busy && now_ms() < until)
        settle(g, GPU_ANSWER_MS);
    if (g->busy)
        lose(g, "no answer in time");
}

/**
 * See to it that a room has so many bytes.
 * @param g (Gpu*)
 * @param s (IpcShm*)
 * @param bytes (size_t)
 * @param out (bool)
 * @return (bool)
 */
static bool make_room(Gpu* g, IpcShm* s, size_t bytes, bool out) {
    if (s->n >= bytes)
        return true;
    const size_t size = (MAX(bytes, s->n * 2) + ROOM_STEP - 1) / ROOM_STEP * ROOM_STEP;
    ipc_shm_free(s);
    if (size > GPU_ROOM_MAX)
        return false;
    if (g->relay) {
        IpcIncoming in;
        return ipc_send(g->relay, GPU_MSG_WANT, 0, &(GpuWant){.out = out, .bytes = size}) &&
               ipc_recv(g->relay, &in, GPU_ANSWER_MS) == IPC_GOT && in.id == GPU_MSG_ROOM &&
               ipc_shm_open(s, &((const GpuRoom*)in.body)->memory, !out) && s->n >= size;
    }
    if (!ipc_shm_new(s, size, out))
        return false;
    return ipc_send(channel(g), GPU_MSG_ROOM, 0,
                    &(GpuRoom){.out = out, .memory = ipc_shm_share(s)});
}

/**
 * Send what is waiting.
 * @param g (Gpu*)
 * @param wait (bool)
 * @return (void)
 */
static void send(Gpu* g, bool wait) {
    finish(g);
    if (g->lost)
        return;
    if (!make_room(g, &g->in, g->batch.n, false) ||
        !ipc_shm_write(&g->in, 0, g->batch.p, g->batch.n) ||
        !ipc_send(channel(g), GPU_MSG_RUN, 0, &(GpuRun){.bytes = g->batch.n, .wait = wait})) {
        lose(g, "nothing can be sent");
        return;
    }
    g->batch.n = 0;
    g->busy    = true;
    g->waits   = wait;
    g->sent    = now_ms();
}

/**
 * Do not send by yourself.
 * @param g (Gpu*)
 * @return (void)
 */
void gpu_patient(Gpu* g) { g->patient = true; }

/**
 * Append a command to a list of them.
 * @param to (Buf*)
 * @param op (u32)
 * @param fixed (void*)
 * @param n (size_t)
 * @param data (const void*)
 * @param ndata (size_t)
 * @return (void)
 */
void gpu_append(Buf* to, u32 op, void* fixed, size_t n, const void* data, size_t ndata) {
    static const char zeros[8];
    const size_t bytes = (n + ndata + 7) & ~(size_t)7;
    GpuHead* h         = fixed;
    *h = (GpuHead){.op = op, .bytes = (u32)bytes, .fixed = (u32)n, .ndata = (u32)ndata};
    buf_put(to, fixed, n);
    if (ndata)
        buf_put(to, data, ndata);
    buf_put(to, zeros, bytes - n - ndata);
}

/**
 * Append a command; what the child can begin with is sent.
 * @param g (Gpu*)
 * @param op (u32)
 * @param fixed (void*)
 * @param n (size_t)
 * @param data (const void*)
 * @param ndata (size_t)
 * @return (void)
 */
void gpu_put(Gpu* g, u32 op, void* fixed, size_t n, const void* data, size_t ndata) {
    if (g->lost || ndata > GPU_ROOM_MAX / 2)
        return;
    g->idle           = false;
    const size_t most = g->patient ? BATCH_PATIENT : BATCH_FULL;
    if (g->batch.n && g->batch.n + n + ndata > most)
        send(g, false);
    gpu_append(&g->batch, op, fixed, n, data, ndata);
    if (g->batch.n > BATCH_GOOD && !g->patient) {
        settle(g, 0);
        if (!g->busy)
            send(g, false);
    }
}

/**
 * Send what was appended, also if there is little of it.
 * @param g (Gpu*)
 * @return (void)
 */
void gpu_flush(Gpu* g) {
    if (g->batch.n)
        send(g, false);
}

/**
 * Have everything run, and what the commands that read have read brought here.
 * @param g (Gpu*)
 * @param room (size_t)
 * @return (void)
 */
void gpu_ask(Gpu* g, size_t room) {
    finish(g);
    if (g->lost || (g->idle && !room))
        return;
    if (make_room(g, &g->out, MAX(room, 1), true))
        send(g, true);
    else
        lose(g, "no memory for an answer");
}

/**
 * Tell whether the answer is there, or none will come.
 * @param g (Gpu*)
 * @param ms (int)
 * @return (bool)
 */
bool gpu_ready(Gpu* g, int ms) {
    settle(g, ms);
    return !g->busy;
}

/**
 * Return what was read; NULL: lost.
 * @param g (const Gpu*)
 * @return (const u8*)
 */
const u8* gpu_answer(const Gpu* g) { return g->lost ? NULL : g->out.p; }

/**
 * Run everything, and return what the commands that read have read.
 * @param g (Gpu*)
 * @param room (size_t)
 * @return (const u8*)
 */
const u8* gpu_wait(Gpu* g, size_t room) {
    gpu_ask(g, room);
    finish(g);
    return gpu_answer(g);
}
