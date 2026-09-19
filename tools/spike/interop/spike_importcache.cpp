/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * spike_importcache — S exit criterion 4.
 * Import-once-reuse-N vs re-import-per-frame. B1 cache policy input.
 */
#include "va_hip_common.h"

#include <hip/hip_runtime.h>

__global__ void touch(unsigned char *p, int pitch, int w, int h)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x < w && y < h)
        p[y * pitch + x]++;
}

int main(int argc, char **argv)
{
    const char *node = argc > 1 ? argv[1] : "/dev/dri/renderD128";
    enum { NS = 16, K = 50, W = 1920, H = 1080 };

    VaCtx vc;
    va_ctx_open(&vc, node);

    SurfDesc s[NS];
    HipImport im[NS];
    memset(im, 0, sizeof(im));
    for (int i = 0; i < NS; i++) {
        int st = surf_create(&vc, W, H, 1, &s[i]);
        if (st != VA_STATUS_SUCCESS)
            CHECK_VA((VAStatus)surf_create(&vc, W, H, 0, &s[i]), "create");
        CHECK(surf_export(&vc, &s[i]) == 0, "export");
    }

    dim3 block(16, 16);
    dim3 grid((unsigned)((W + 15) / 16), (unsigned)((H + 15) / 16));

    double t0 = now_ms();
    for (int i = 0; i < NS; i++)
        CHECK(hip_import_surface(&s[i], &im[i]) == 0, "import-once");
    double import_time = now_ms() - t0;

    /* warmup */
    for (int i = 0; i < NS; i++) {
        touch<<<grid, block>>>((unsigned char *)im[i].plane_ptr[0], (int)s[i].pitches[0], W, H);
    }
    CHECK_HIP(hipDeviceSynchronize());

    t0 = now_ms();
    for (int k = 0; k < K; k++) {
        for (int i = 0; i < NS; i++) {
            touch<<<grid, block>>>((unsigned char *)im[i].plane_ptr[0], (int)s[i].pitches[0], W, H);
        }
        CHECK_HIP(hipDeviceSynchronize());
    }
    double cached = (now_ms() - t0) / (NS * K);
    for (int i = 0; i < NS; i++)
        hip_import_destroy(&im[i]);

    double reimport = 0;
    const int RK = 10;
    for (int k = 0; k < RK; k++) {
        for (int i = 0; i < NS; i++) {
            double a = now_ms();
            HipImport tmp;
            CHECK(hip_import_surface(&s[i], &tmp) == 0, "re-import");
            hip_import_destroy(&tmp);
            reimport += now_ms() - a;
        }
    }
    double re_ms = reimport / (RK * NS);

    printf("import-once: pool import %.2f ms total (n=%d), steady %.3f ms/frame\n", import_time, NS,
           cached);
    printf("re-import:   %.3f ms/frame avg (import+map+destroy only, no kernel)\n", re_ms);
    printf("verdict: cache %s\n", re_ms > 0.05 ? "REQUIRED (policy: import-once)" : "optional");

    for (int i = 0; i < NS; i++)
        surf_destroy(&vc, &s[i]);
    va_ctx_close(&vc);
    return 0;
}
