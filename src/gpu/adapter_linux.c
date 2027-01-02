#include "gpu.h"

static const GpuKind kind = {.vendor = "", .architecture = "vulkan", .most_storage = 1ull << 27};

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
    return wgsl_spirv(m, e, in, code, out, log);
}
