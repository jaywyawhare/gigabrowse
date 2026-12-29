#include "child_proxy.h"
#include "sandbox.h"
#include <stdio.h>
#if defined(__APPLE__)
#include "probe_mac.h"
#elif defined(__linux__)
#include "probe_linux.h"
#elif defined(_WIN32)
#include "probe_win.h"
#endif

typedef struct Attempt {
    u32 which, port;
    u64 pid;
    Str home, secret, folder, socket, memory, program;
} Attempt;

typedef struct Outcome {
    bool escaped;
} Outcome;

#ifdef __APPLE__
#define GPU_TITLE " gpu      "
#else
#define GPU_TITLE ""
#endif

enum { MSG_ATTEMPT, MSG_OUTCOME };

static const IpcMessage messages[] = {
    [MSG_ATTEMPT] = IPC_MESSAGE(Attempt, IPC_BROKER, IPC_NUM(Attempt, which, 1000),
                                IPC_NUM(Attempt, port, 65535), IPC_NUM(Attempt, pid, UINT32_MAX),
                                IPC_STR(Attempt, home, 1024), IPC_STR(Attempt, secret, 1024),
                                IPC_STR(Attempt, folder, 1024), IPC_STR(Attempt, socket, 1024),
                                IPC_STR(Attempt, memory, 64), IPC_STR(Attempt, program, 1024)),
    [MSG_OUTCOME] = IPC_MESSAGE(Outcome, IPC_CHILD, IPC_NUM(Outcome, escaped, 1)),
};

static const IpcProtocol protocol = {"probe", messages, ARRAY_LEN(messages)};

static const Try tries[] = {TRIES};

/**
 * In a child: try what the broker says and tell how it went.
 * @param c (IpcChannel*)
 * @return (void)
 */
static void run(IpcChannel* c) {
    IpcIncoming in;
    if (ipc_recv(c, &in, -1) != IPC_GOT || in.id != MSG_ATTEMPT)
        return;
    const Attempt* a = in.body;
    if (a->which >= ARRAY_LEN(tries))
        return;
    const Target t     = {.home    = {str_dupz(a->home), a->home.n},
                          .secret  = {str_dupz(a->secret), a->secret.n},
                          .folder  = {str_dupz(a->folder), a->folder.n},
                          .socket  = {str_dupz(a->socket), a->socket.n},
                          .memory  = {str_dupz(a->memory), a->memory.n},
                          .program = {str_dupz(a->program), a->program.n},
                          .port    = a->port,
                          .pid     = a->pid};
    const Try* y       = &tries[a->which];
    const bool escaped = y->escape(&t, y->arg);
    ipc_send(c, MSG_OUTCOME, 0, &(Outcome){escaped});
    if (escaped && probe_needs_witness(y))
        ipc_recv(c, &in, -1);
}

/**
 * Try a way out from a fresh child.
 * @param kind (SbKind)
 * @param which (u32)
 * @param t (const Target*)
 * @param outcome (const char**)
 * @param layers (u32*)
 * @return (bool)
 */
static bool escapes(SbKind kind, u32 which, const Target* t, const char** outcome, u32* layers) {
    SbProcess* p = sandbox_start(kind, S(""));
    IpcIncoming in;
    bool out = false;
    *outcome = "NO CHILD";
    if (p && sandbox_ready(p, 10000)) {
        *layers       = sandbox_layers(p);
        IpcChannel* c = sandbox_channel(p);
        ipc_set_protocol(c, &protocol);
        ipc_send(c, MSG_ATTEMPT, 0,
                 &(Attempt){.which   = which,
                            .port    = t->port,
                            .pid     = t->pid,
                            .home    = t->home,
                            .secret  = t->secret,
                            .folder  = t->folder,
                            .socket  = t->socket,
                            .memory  = t->memory,
                            .program = t->program});
        const IpcResult r  = ipc_recv(c, &in, 20000);
        const bool claimed = r == IPC_GOT && ((const Outcome*)in.body)->escaped;
        out                = probe_confirm(&tries[which], t, claimed);
        *outcome           = out                ? "OUT"
                             : claimed          ? "isolated"
                             : r == IPC_GOT     ? "refused"
                             : r == IPC_NOTHING ? "stuck"
                                                : "ended";
    }
    sandbox_end(p);
    return out;
}

/**
 * Tell whether a kind of child is meant to have a way out, or cannot be held back from it here.
 * @param t (const Try*)
 * @param kind (int)
 * @param out (bool)
 * @param layers (u32)
 * @return (bool)
 */
static bool may(const Try* t, int kind, bool out, u32 layers) {
    const bool without = t->allowed & MAY_WITHOUT_LAYER && !(layers & SB_LAYER_NO_NEW_CODE);
    return (t->allowed >> kind & 1) || (out && without);
}

/**
 * Try every way out and count those that are open.
 * @param t (const Target*)
 * @param verbose (bool)
 * @param only (const char*)
 * @return (int)
 */
static int probe_all(const Target* t, bool verbose, const char* only) {
    int counted = 0, open = 0, broken = 0, nochild = 0;
    if (verbose)
        printf("%-34s %-9s %-9s %-9s %-9s %-9s %-9s %-9s %-9s%s %-9s %-9s\n", "", "ordinary",
               "decoder", "renderer", "jit", "network", "media", "pdf", "video", GPU_TITLE, "phone",
               "pac");
    for (u32 i = 0; i < ARRAY_LEN(tries); i++) {
        if (!strstr(tries[i].name, only))
            continue;
        const bool works = probe_ordinary(&tries[i], t);
        counted += works;
        if (verbose)
            printf("%-34s %-9s", tries[i].name, works ? "works" : "does not");
        for (int k = 0; k < SB_KINDS; k++) {
            const char* outcome = "";
            u32 layers          = 0;
#ifndef __APPLE__
            if (k == SB_GPU)
                continue;
#endif
            const bool out     = escapes((SbKind)k, i, t, &outcome, &layers);
            const bool allowed = may(&tries[i], k, out, layers);
            open += out && !allowed;
            broken += allowed && works && !out;
            nochild += !strcmp(outcome, "NO CHILD");
            if (verbose)
                printf(" %-9s", out && allowed ? "may" : outcome);
            if (out != allowed && (out || works))
                fprintf(stderr, "%s: a %s %s\n", tries[i].name, sandbox_kind_names[k],
                        out ? "gets out" : "cannot, and should");
        }
        if (verbose)
            printf("\n");
    }
    printf("sandbox-probe: %d ways that work for an ordinary process, %d of %zu do not; "
           "%d open in a sandbox, %d things missing in one, %d children that did not start\n",
           counted, (int)ARRAY_LEN(tries) - counted, ARRAY_LEN(tries), open, broken, nochild);
    return open || broken || nochild || (!*only && counted < 40);
}

/**
 * Be the broker, a child, or the program that a child managed to start.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbWork works[] = {
        {SB_DECODER, &protocol, run, NULL},      {SB_RENDERER, &protocol, run, NULL},
        {SB_RENDERER_JIT, &protocol, run, NULL}, {SB_NETWORK, &protocol, run, NULL},
        {SB_MEDIA, &protocol, run, NULL},        {SB_PDF, &protocol, run, NULL},
#ifdef __APPLE__
        {SB_GPU, &protocol, run, open_chip},
#endif
        {SB_VIDEO, &protocol, run, NULL},        {SB_PHONE, &protocol, run, NULL},
        {SB_PAC, &protocol, run, NULL}};
    if (argc == 2 && !strcmp(argv[1], "--escaped")) {
        IpcChannel* c = probe_inherited(&protocol);
        if (c)
            ipc_send(c, MSG_OUTCOME, 0, &(Outcome){true});
        return ESCAPED;
    }
    const char* only   = argc == 2 && !strncmp(argv[1], "--only=", 7) ? argv[1] + 7 : "";
    const bool verbose = *only || (argc == 2 && !strcmp(argv[1], "--verbose"));
    if (argc > 1 && !verbose)
        return sandbox_child_main(argc, argv, works, ARRAY_LEN(works));
    static Target t;
    if (!probe_targets(argv[0], &t)) {
        fprintf(stderr, "sandbox-probe: cannot make what to aim at\n");
        return 1;
    }
    sandbox_set_program(t.program.p);
    const int failed = probe_all(&t, verbose, only);
    probe_targets_free(&t);
    return failed;
}
