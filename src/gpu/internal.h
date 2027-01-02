#ifndef GPU_INTERNAL_H
#define GPU_INTERNAL_H
#include "gpu.h"
#include <stdarg.h>

#define GPU_ROOM_MAX (2ull << 30)

enum { GPU_IDS_MAX = 1 << 20 };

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
    u32 lacks;
    Str say;
} GpuDone;

typedef struct GpuWant {
    bool out;
    u64 bytes;
} GpuWant;

extern const IpcProtocol gpu_relay_protocol;

typedef struct GpuDriver {
    void* ud;
    void (*room)(void* ud, const GpuRoom* m);
    void (*batch)(void* ud, const GpuRun* run, GpuDone* done);
    Buf* say;
} GpuDriver;

void gpu_serve(IpcChannel* channel, const GpuDriver* d);
const GpuHead* gpu_next(const u8* p, u64 bytes, u64 at, bool inside);
void gpu_note(Buf* say, const char* fmt, va_list ap);
void gpu_alive(IpcChannel* channel, f64* told);
bool gpu_fits(u64 work, u64 most_draw, u64 most_submit, u64* spent);
u32 chip_slices(const GpuTexture* g);
bool chip_inside(const GpuTexture* g, u32 level, const u32 o[3], const u32 s[3]);
#endif
