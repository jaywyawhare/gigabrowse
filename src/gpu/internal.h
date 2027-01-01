#ifndef GPU_INTERNAL_H
#define GPU_INTERNAL_H
#include "gpu.h"

#define GPU_ROOM_MAX (2ull << 30)

enum { DRAW_WORK_MAX = 1 << 27, SUBMIT_WORK_MAX = 1 << 29 };

enum { GPU_SAY_MAX = 8192, GPU_START_MS = SANDBOX_START_MS + 5000, GPU_ANSWER_MS = 20000 };

enum {
    GPU_MSG_ROOM,
    GPU_MSG_RUN,
    GPU_MSG_DONE,
    GPU_MSG_ALIVE,
    GPU_MSG_COUNT,
    GPU_MSG_WANT = GPU_MSG_COUNT
};

typedef struct GpuRoom {
    bool out;
    IpcShared memory;
} GpuRoom;

typedef struct GpuRun {
    u64 bytes;
    bool wait;
} GpuRun;

typedef struct GpuAlive {
    bool yes;
} GpuAlive;

typedef struct GpuDone {
    bool lost, slow, rough;
    Str say;
} GpuDone;

typedef struct GpuWant {
    bool out;
    u64 bytes;
} GpuWant;

extern const IpcProtocol gpu_relay_protocol;
#endif
