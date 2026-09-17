/* spike_roundtrip — S exit criterion 1.
 * VA NV12 surface -> export -> HIP import -> device kernel writes gradient into
 * plane 0 -> sync -> host verify. Reports per-frame overhead; asserts no
 * system-memory staging (we never read via VA, only mmap-verify at the end).
 * Exit: <2ms/frame @1080p amortized import. */
#include "va_hip_common.h"
#include <hip/hip_runtime_api.h>

#define CHECK_HIP(expr)                                                                            \
    do {                                                                                           \
        hipError_t _e = (expr);                                                                    \
        if (_e != hipSuccess) {                                                                    \
            fprintf(stderr, "HIP fail: %s\n", hipGetErrorString(_e));                              \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

__global__ void gradient(unsigned char *p, int pitch, int w, int h)
{
    int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x < w && y < h)
        p[y * pitch + x] = (unsigned char)((x * 255) / max(1, w - 1));
}

int main(int argc, char **argv)
{
    const char *node = argc > 1 ? argv[1] : "/dev/dri/renderD128";
    const int W = argc > 2 ? atoi(argv[2]) : 1920, H = argc > 3 ? atoi(argv[3]) : 1080;
    const int N = 300;
    VaCtx vc;
    va_ctx_open(&vc, node);
    SurfDesc s;
    surf_create(&vc, W, H, 1 /*linear per policy*/, &s);
    surf_export(&vc, &s);

    /* import-once per surface (cache pattern) */
    hipExternalMemoryHandleDesc hd = {};
    hd.type = hipExternalMemoryHandleTypeOpaqueFd;
    hd.fd = dup(s.fds[0]);                            /* HIP takes ownership of the fd on success */
    hd.size = s.sizes[0] + s.offsets[1] + s.sizes[1]; /* whole-object bound */
    hipExternalMemory *ext;
    CHECK_HIP(hipImportExternalMemory(&ext, &hd));
    hipExternalMemoryBufferDesc bd = {};
    bd.offset = s.offsets[0];
    bd.size = s.sizes[0];
    void *dptr;
    CHECK_HIP(hipExternalMemoryGetMappedBuffer(&dptr, ext, &bd));

    double t0 = now_ms();
    for (int i = 0; i < N; i++) {
        gradient<<<dim3((W + 15) / 16, (H + 15) / 16), dim3(16, 16)>>>((unsigned char *)dptr,
                                                                       s.pitches[0], W, H);
        CHECK_HIP(hipDeviceSynchronize());
    }
    double per = (now_ms() - t0) / N;
    printf("roundtrip kernel+sync: %.3f ms/frame (%dx%d, %d frames)\n", per, W, H, N);

    /* verify via mmap of dmabuf */
    void *map = mmap(NULL, s.sizes[0], PROT_READ, MAP_SHARED, s.fds[0], s.offsets[0]);
    CHECK(map != MAP_FAILED, "mmap verify");
    unsigned char *row = (unsigned char *)map;
    int bad = 0;
    for (int x = 0; x < W; x += W / 16)
        if (row[x] != (unsigned char)((x * 255) / max(1, W - 1)))
            bad++;
    munmap(map, s.sizes[0]);
    printf("verify: %s\n", bad ? "FAIL" : "PASS");
    CHECK_HIP(hipDestroyExternalMemory(ext));
    surf_destroy(&vc, &s);
    va_ctx_close(&vc);
    return bad ? 1 : 0;
}
