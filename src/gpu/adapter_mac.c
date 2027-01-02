#include "gpu.h"

static const GpuKind kind = {.vendor       = "apple",
                             .architecture = "metal-3",
                             .etc2         = true,
                             .f16          = true,
                             .bgra_storage = true,
                             .most_storage = 1ull << 30};

/**
 * Return what every page is told of the chips of this system.
 * @return (const GpuKind*)
 */
const GpuKind* gpu_kind(void) { return &kind; }

/**
 * Write one entry point of a shader as the chips of this system take it.
 * @param m (const WgslModule*)
 * @param e (const WgslEntry*)
 * @param in (const WgslEmitIn*)
 * @param code (Buf*)
 * @param out (WgslEmitOut*)
 * @param log (Buf*)
 * @return (bool)
 */
bool gpu_shade(const WgslModule* m, const WgslEntry* e, const WgslEmitIn* in, Buf* code,
               WgslEmitOut* out, Buf* log) {
    return wgsl_emit(m, e, in, code, out, log);
}

/**
 * Open Metal before the sandbox closes; WebGPU and WebGL use the same.
 * @return (void)
 */
void webgpu_before(void) { gpu_before(); }

/**
 * Do what the browser asks for WebGPU until it goes away.
 * @param c (IpcChannel*)
 * @return (void)
 */
void webgpu_run(IpcChannel* c) { gpu_run(c); }
