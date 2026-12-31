#include "internal.h"

/**
 * Run a child: 0 once the broker is gone, 2 when there is no sandbox, 3 for a kind that this
 * program has no work for.
 * @param argc (int)
 * @param argv (char**)
 * @param works (const SbWork*)
 * @param nworks (int)
 * @return (int)
 */
int sandbox_child_main(int argc, char** argv, const SbWork* works, int nworks) {
    const IpcHandle h  = argc == 2 ? sb_sys_child_end(argv[1]) : IPC_NO_HANDLE;
    const SbWork* work = NULL;
    IpcIncoming in;
    if (h == IPC_NO_HANDLE)
        return 1;
    IpcChannel* c = ipc_open(h, IPC_CHILD, &sandbox_control_protocol);
    if (ipc_recv(c, &in, -1) != IPC_GOT || in.id != SB_MSG_ENTER)
        return 2;
    const SbEnter* e = in.body;
    for (int i = 0; i < nworks; i++)
        if (works[i].kind == e->kind)
            work = &works[i];
    if (!work)
        return 3;
    sb_sys_before((SbKind)e->kind);
    if (work->before)
        work->before();
    SbEntered done = {0};
    if (!sb_sys_enter(e, &done.layers) || !ipc_send(c, SB_MSG_ENTERED, 0, &done))
        return 2;
    ipc_set_protocol(c, work->protocol);
    work->run(c);
    return 0;
}
