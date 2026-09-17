/* spike_importcache — S exit criterion 4.
 * Quantifies import-once-reuse-N vs re-import-per-frame (the B1 cache policy).
 * Uses many surfaces (simulating decoder pool) cycled K frames each. */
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
__global__ void touch(unsigned char *p, int pitch, int w, int h)
{
    int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x < w && y < h)
        p[y * pitch + x]++;
}
int main(int argc, char **argv)
{
    VaCtx vc;
    va_ctx_open(&vc, argc > 1 ? argv[1] : "/dev/dri/renderD128");
    enum { NS = 16, K = 50, W = 1920, H = 1080 };
    SurfDesc s[NS];
    for (int i = 0; i < NS; i++) {
        surf_create(&vc, W, H, 1, &s[i]);
        surf_export(&vc, &s[i]);
    }

    /* A: import once per surface, reuse */
    hipExternalMemory *ext[NS];
    void *ptr[NS];
    double t0 = now_ms();
    for (int i = 0; i < NS; i++) {
        hipExternalMemoryHandleDesc hd = {};
        hd.type = hipExternalMemoryHandleTypeOpaqueFd;
        hd.fd = dup(s[i].fds[0]);
        hd.size = s[i].sizes[0] + s[i].offsets[1] + s[i].sizes[1];
        CHECK_HIP(hipImportExternalMemory(&ext[i], &hd));
        hipExternalMemoryBufferDesc bd = {};
        bd.offset = s[i].offsets[0];
        bd.size = s[i].sizes[0];
        CHECK_HIP(hipExternalMemoryGetMappedBuffer(&ptr[i], ext[i], &bd));
    }
    double import_time = now_ms() - t0;
    t0 = now_ms();
    for (int k = 0; k < K; k++)
        for (int i = 0; i < NS; i++) {
            touch<<<dim3((W + 15) / 16, (H + 15) / 16), dim3(16, 16)>>>((unsigned char *)ptr[i],
                                                                        s[i].pitches[0], W, H);
            CHECK_HIP(hipDeviceSynchronize());
        }
    double cached = (now_ms() - t0) / (NS * K);
    for (int i = 0; i < NS; i++)
        CHECK_HIP(hipDestroyExternalMemory(ext[i]));

    /* B: re-import each frame (destroy after use) for a subset */
    double reimport = 0;
    for (int k = 0; k < 10; k++)
        for (int i = 0; i < NS; i++) {
            double a = now_ms();
            hipExternalMemoryHandleDesc hd = {};
            hd.type = hipExternalMemoryHandleTypeOpaqueFd;
            hd.fd = dup(s[i].fds[0]);
            hd.size = s[i].sizes[0] + s[i].offsets[1] + s[i].sizes[1];
            hipExternalMemory *e2;
            CHECK_HIP(hipImportExternalMemory(&e2, &hd));
            hipExternalMemoryBufferDesc bd = {};
            bd.offset = s[i].offsets[0];
            bd.size = s[i].sizes[0];
            void *p2;
            CHECK_HIP(hipExternalMemoryGetMappedBuffer(&p2, e2, &bd));
            reimport += now_ms() - a;
            CHECK_HIP(hipDestroyExternalMemory(e2));
        }
    printf("import-once: pool import %.2f ms total, steady %.3f ms/frame\n", import_time, cached);
    printf("re-import:   %.3f ms/frame avg (import+map+destroy only)\n", reimport / (10 * NS));
    printf("verdict: cache %s\n",
           reimport / (10 * NS) > 0.05 ? "REQUIRED (policy: import-once)" : "optional");
    for (int i = 0; i < NS; i++)
        surf_destroy(&vc, &s[i]);
    va_ctx_close(&vc);
    return 0;
}
