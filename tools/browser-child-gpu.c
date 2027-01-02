#include "gpu.h"

/**
 * Do the work the broker started this process for.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbWork works[] = {{SB_GPU, &gpu_protocol, gpu_run, gpu_before},
                                   {SB_WEBGPU, &gpu_protocol, webgpu_run, webgpu_before}};
    return sandbox_child_main(argc, argv, works, ARRAY_LEN(works));
}
