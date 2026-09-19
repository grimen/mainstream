/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * spike_roundtrip — S exit criterion 1.
 * VA NV12 surface → export → HIP import → kernel gradient on plane 0 →
 * dmabuf mmap verify. Reports per-frame overhead; no hipMemcpy on the
 * zero-copy path. Exit: <2 ms/frame @1080p.
 */
#include "va_hip_common.h"

#include <hip/hip_runtime.h>

__global__ void gradient(unsigned char *p, int pitch, int w, int h)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x < w && y < h)
        p[y * pitch + x] = (unsigned char)((x * 255) / (w > 1 ? w - 1 : 1));
}

static unsigned char expected_at(int x, int w)
{
    return (unsigned char)((x * 255) / (w > 1 ? w - 1 : 1));
}

int main(int argc, char **argv)
{
    const char *node = argc > 1 ? argv[1] : "/dev/dri/renderD128";
    const int W = argc > 2 ? atoi(argv[2]) : 1920;
    const int H = argc > 3 ? atoi(argv[3]) : 1080;
    const int N = 300;

    VaCtx vc;
    va_ctx_open(&vc, node);

    SurfDesc s;
    int st = surf_create(&vc, (uint32_t)W, (uint32_t)H, 1 /* linear */, &s);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "linear create failed (%s); trying default modifier\n",
                vaErrorStr((VAStatus)st));
        CHECK_VA((VAStatus)surf_create(&vc, (uint32_t)W, (uint32_t)H, 0, &s), "vaCreateSurfaces");
    }
    CHECK(surf_export(&vc, &s) == 0, "export");

    char m0[80];
    mod_name(s.modifiers[0], m0, sizeof(m0));
    printf(
        "surface %dx%d fmt=0x%08x planes=%d objects=%d mod[0]=0x%lx (%s) pitch0=%u obj_size0=%u\n",
        W, H, s.drm_format, s.n_planes, s.n_objects, (unsigned long)s.modifiers[0], m0,
        s.pitches[0], s.obj_sizes[0]);

    HipImport im;
    int irc = hip_import_surface(&s, &im);
    if (irc != 0) {
        printf("IMPORT_FAIL status=%d\n", irc);
        printf("zero-copy: FAIL — B1 must ship a memcpy fallback "
               "(mmap dmabuf / vaMapBuffer → hipMalloc + hipMemcpy H2D, reverse on export)\n");
        surf_destroy(&vc, &s);
        va_ctx_close(&vc);
        return 2;
    }

    dim3 block(16, 16);
    dim3 grid((unsigned)((W + 15) / 16), (unsigned)((H + 15) / 16));

    /* warmup */
    gradient<<<grid, block>>>((unsigned char *)im.plane_ptr[0], (int)s.pitches[0], W, H);
    CHECK_HIP(hipDeviceSynchronize());

    double t0 = now_ms();
    for (int i = 0; i < N; i++) {
        gradient<<<grid, block>>>((unsigned char *)im.plane_ptr[0], (int)s.pitches[0], W, H);
        CHECK_HIP(hipDeviceSynchronize());
    }
    double per = (now_ms() - t0) / N;
    printf("roundtrip kernel+sync: %.3f ms/frame (%dx%d, %d frames)\n", per, W, H, N);
    printf("copies: 0 (no hipMemcpy, no vaMapBuffer on this path)\n");

    unsigned char sample[16];
    int nsample = 16;
    int obj = s.plane_object[0];
    CHECK(dmabuf_cpu_read(s.obj_fds[obj], s.obj_sizes[obj], s.offsets[0], sample,
                          (size_t)nsample) == 0,
          "dmabuf cpu read");
    int bad = 0;
    for (int x = 0; x < nsample; x++) {
        if (sample[x] != expected_at(x, W))
            bad++;
    }
    /* also check a few columns across the width via a larger read of row 0 */
    unsigned char *row = (unsigned char *)malloc((size_t)W);
    CHECK(row, "malloc row");
    CHECK(dmabuf_cpu_read(s.obj_fds[obj], s.obj_sizes[obj], s.offsets[0], row, (size_t)W) == 0,
          "dmabuf row read");
    for (int x = 0; x < W; x += W / 16) {
        if (row[x] != expected_at(x, W))
            bad++;
    }
    free(row);

    printf("verify mmap-sees-hip-write: %s (mismatches=%d)\n", bad ? "FAIL" : "PASS", bad);
    printf("budget: %s (limit 2.000 ms/frame @1080p)\n", per < 2.0 ? "PASS" : "FAIL");

    hip_import_destroy(&im);
    surf_destroy(&vc, &s);
    va_ctx_close(&vc);
    return (bad || per >= 2.0) ? 1 : 0;
}
