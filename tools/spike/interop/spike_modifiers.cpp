/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * spike_modifiers — S exit criterion 2.
 * A/B: default (driver-picked, possibly tiled) vs forced-linear surfaces.
 * Reports exported modifier + HIP kernel throughput. Feeds B1 policy.
 */
#include "va_hip_common.h"

#include <hip/hip_runtime.h>

__global__ void sweep(unsigned char *p, int pitch, int w, int h)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x < w && y < h)
        p[y * pitch + x] ^= 0xAA;
}

static int run_case(VaCtx *vc, int linear, const char *name, int W, int H)
{
    SurfDesc s;
    int st = surf_create(vc, (uint32_t)W, (uint32_t)H, linear, &s);
    if (st != VA_STATUS_SUCCESS) {
        printf("%-18s CREATE_FAIL %s\n", name, vaErrorStr((VAStatus)st));
        return (int)st;
    }
    if (surf_export(vc, &s) != 0) {
        printf("%-18s EXPORT_FAIL\n", name);
        surf_destroy(vc, &s);
        return 1;
    }
    char m0[80];
    mod_name(s.modifiers[0], m0, sizeof(m0));
    printf("%-18s fmt=0x%08x mod[0]=0x%lx (%s) planes=%d objects=%d pitch0=%u\n", name,
           s.drm_format, (unsigned long)s.modifiers[0], m0, s.n_planes, s.n_objects, s.pitches[0]);

    HipImport im;
    int irc = hip_import_surface(&s, &im);
    if (irc != 0) {
        printf("  -> HIP import FAIL (%d) — unusable as compute source without memcpy\n", irc);
        surf_destroy(vc, &s);
        return irc;
    }

    dim3 block(16, 16);
    dim3 grid((unsigned)((W + 15) / 16), (unsigned)((H + 15) / 16));
    sweep<<<grid, block>>>((unsigned char *)im.plane_ptr[0], (int)s.pitches[0], W, H);
    CHECK_HIP(hipDeviceSynchronize());

    const int N = 500;
    double t0 = now_ms();
    for (int i = 0; i < N; i++) {
        sweep<<<grid, block>>>((unsigned char *)im.plane_ptr[0], (int)s.pitches[0], W, H);
        CHECK_HIP(hipDeviceSynchronize());
    }
    printf("  -> %.3f ms/frame (HIP kernel+sync, %d iters)\n", (now_ms() - t0) / N, N);

    hip_import_destroy(&im);
    surf_destroy(vc, &s);
    return 0;
}

int main(int argc, char **argv)
{
    const char *node = argc > 1 ? argv[1] : "/dev/dri/renderD128";
    VaCtx vc;
    va_ctx_open(&vc, node);
    int rc = 0;
    rc |= run_case(&vc, 0, "default-1080p", 1920, 1080);
    rc |= run_case(&vc, 1, "forced-linear-1080p", 1920, 1080);
    rc |= run_case(&vc, 0, "default-4K", 3840, 2160);
    rc |= run_case(&vc, 1, "forced-linear-4K", 3840, 2160);
    va_ctx_close(&vc);
    return rc ? 1 : 0;
}
