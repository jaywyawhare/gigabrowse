#ifndef GPU_BUDGET_H
#define GPU_BUDGET_H
#include "base.h"

enum { SUBMIT_MS_MAX = 2000 };

typedef enum GpuPiece { GPU_PIECE_RUNS, GPU_PIECE_DONE, GPU_PIECE_FAILED, GPU_PIECE_LATE } GpuPiece;

typedef struct GpuTimed {
    void* ud;
    f64 (*now)(void* ud);
    void* (*commit)(void* ud);
    GpuPiece (*look)(void* ud, void* piece);
    void (*nap)(void* ud);
} GpuTimed;

typedef struct GpuBudget {
    const GpuTimed* chip;
    f64 until;
    bool late;
} GpuBudget;

void gpu_budget_start(GpuBudget* b, const GpuTimed* chip, f64 ms);
bool gpu_budget_piece(GpuBudget* b);
#endif
