/* spike_modifiers — S exit criterion 2.
 * A/B: default (possibly tiled) vs forced-linear surfaces — creation success,
 * reported modifiers, and per-frame HIP-kernel throughput on imported memory.
 * Output table feeds the modifier-policy decision. */
#include "va_hip_common.h"
#include <hip/hip_runtime_api.h>
#define CHECK_HIP(expr)                                                                            \
    do {                                                                                           \
        hipError_t _e = (expr);                                                                    \
        if (_e != hipSuccess) {                                                                    \
            fprintf(stderr, "HIP: %s\n", hipGetErrorString(_e));                                   \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
__global__ void sweep(unsigned char *p, int pitch, int w, int h)
{
    int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x < w && y < h)
        p[y * pitch + x] ^= 0xAA;
}
static void run_case(VaCtx *vc, int linear, const char *name, int W, int H)
{
    SurfDesc s;
    surf_create(vc, W, H, linear, &s);
    surf_export(vc, &s);
    printf("%-14s fmt=%4.4s mod[0]=0x%lx planes=%d\n", name, (char *)&s.drm_format,
           (unsigned long)s.modifiers[0], s.n_planes);
    hipExternalMemoryHandleDesc hd = {};
    hd.type = hipExternalMemoryHandleTypeOpaqueFd;
    hd.fd = dup(s.fds[0]);
    hd.size = s.sizes[0] + s.offsets[1] + s.sizes[1];
    hipExternalMemory *ext;
    CHECK_HIP(hipImportExternalMemory(&ext, &hd));
    hipExternalMemoryBufferDesc bd = {};
    bd.offset = s.offsets[0];
    bd.size = s.sizes[0];
    void *dptr;
    CHECK_HIP(hipExternalMemoryGetMappedBuffer(&dptr, ext, &bd));
    const int N = 500;
    double t0 = now_ms();
    for (int i = 0; i < N; i++) {
        sweep<<<dim3((W + 15) / 16, (H + 15) / 16), dim3(16, 16)>>>((unsigned char *)dptr,
                                                                    s.pitches[0], W, H);
        CHECK_HIP(hipDeviceSynchronize());
    }
    printf("  -> %.3f ms/frame\n", (now_ms() - t0) / N);
    CHECK_HIP(hipDestroyExternalMemory(ext));
    surf_destroy(vc, &s);
}
int main(int argc, char **argv)
{
    VaCtx vc;
    va_ctx_open(&vc, argc > 1 ? argv[1] : "/dev/dri/renderD128");
    run_case(&vc, 0, "default", 1920, 1080);
    run_case(&vc, 1, "forced-linear", 1920, 1080);
    run_case(&vc, 0, "default-4K", 3840, 2160);
    run_case(&vc, 1, "forced-linear-4K", 3840, 2160);
    va_ctx_close(&vc);
    return 0;
}
