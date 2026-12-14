/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Public-contract hardware check for NvBufSurfaceMapEglImage. Run with
 * MAINSTREAM_REQUIRE_EGL_HARDWARE=1 when both AMD devices must pass.
 */
#include "nvbufsurface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int check_surface(uint32_t gpu, NvBufSurfaceColorFormat format, uint32_t batch)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    p.gpuId = gpu;
    p.width = 128;
    p.height = 128;
    p.colorFormat = format;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, batch, &p) != 0) {
        fprintf(stderr, "gpu %u: VA device surface creation failed (format=%d, batch=%u)\n", gpu,
                format, batch);
        return 1;
    }
    int failed = 0;
    for (uint32_t i = 0; i < batch; i++)
        failed |= s->surfaceList[i].mappedAddr.eglImage != NULL;
    if (NvBufSurfaceMapEglImage(s, -1) != 0) {
        fprintf(stderr, "gpu %u: real DMABUF EGL batch import failed (format=%d)\n", gpu, format);
        failed = 1;
    }
    else {
        for (uint32_t i = 0; i < batch; i++)
            failed |= s->surfaceList[i].mappedAddr.eglImage == NULL;
        failed |= NvBufSurfaceMapEglImage(s, -1) != 0;
        failed |= NvBufSurfaceUnMapEglImage(s, -1) != 0;
        for (uint32_t i = 0; i < batch; i++)
            failed |= s->surfaceList[i].mappedAddr.eglImage != NULL;
        failed |= NvBufSurfaceUnMapEglImage(s, -1) != -1;
    }
    failed |= NvBufSurfaceDestroy(s) != 0;
    if (failed)
        fprintf(stderr, "gpu %u: EGL image lifecycle contract failed (format=%d)\n", gpu, format);
    return failed;
}

static int check_host_fallback(void)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    p.width = 32;
    p.height = 32;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return 1;
    int failed = NvBufSurfaceMapEglImage(NULL, 0) != -1 ||
                 NvBufSurfaceUnMapEglImage(NULL, 0) != -1 || NvBufSurfaceMapEglImage(s, 99) != -1 ||
                 NvBufSurfaceUnMapEglImage(s, 99) != -1 || NvBufSurfaceMapEglImage(s, 0) != -1 ||
                 NvBufSurfaceUnMapEglImage(s, 0) != -1 ||
                 s->surfaceList[0].mappedAddr.eglImage != NULL;
    failed |= NvBufSurfaceDestroy(s) != 0;
    if (failed)
        fputs("SYSTEM EGL fallback contract failed\n", stderr);
    return failed;
}

int main(int argc, char **argv)
{
    if (check_host_fallback() != 0)
        return 1;
    if (argc == 2 && strcmp(argv[1], "--host-only") == 0) {
        puts("SYSTEM EGL fallback passed");
        return 0;
    }
    if (access("/dev/dri/renderD128", R_OK | W_OK) != 0 &&
        access("/dev/dri/renderD129", R_OK | W_OK) != 0) {
        if (!getenv("MAINSTREAM_REQUIRE_EGL_HARDWARE")) {
            puts("SKIP: no AMD render node");
            return 77;
        }
        fputs("required AMD render nodes unavailable\n", stderr);
        return 1;
    }
    int failed = 0;
    uint32_t gpu_count = getenv("MAINSTREAM_REQUIRE_EGL_HARDWARE") ? 2 : 1;
    for (uint32_t gpu = 0; gpu < gpu_count; gpu++) {
        int gpu_failed = check_surface(gpu, NVBUF_COLOR_FORMAT_NV12, 2);
        gpu_failed |= check_surface(gpu, NVBUF_COLOR_FORMAT_RGBA, 1);
        /* Exercise additional DRM fourcc mappings whenever VA creates those formats. */
        static const NvBufSurfaceColorFormat extra_formats[] = {
            NVBUF_COLOR_FORMAT_BGRA,   NVBUF_COLOR_FORMAT_BGRx,      NVBUF_COLOR_FORMAT_GRAY8,
            NVBUF_COLOR_FORMAT_YUV420, NVBUF_COLOR_FORMAT_NV12_10LE,
        };
        for (size_t fi = 0; fi < sizeof(extra_formats) / sizeof(extra_formats[0]); fi++) {
            NvBufSurfaceCreateParams ep = {0};
            NvBufSurface *es = NULL;
            ep.gpuId = gpu;
            ep.width = 64;
            ep.height = 64;
            ep.colorFormat = extra_formats[fi];
            ep.layout = NVBUF_LAYOUT_PITCH;
            ep.memType = NVBUF_MEM_CUDA_DEVICE;
            if (NvBufSurfaceCreate(&es, 1, &ep) == 0) {
                if (NvBufSurfaceMapEglImage(es, 0) == 0) {
                    gpu_failed |= es->surfaceList[0].mappedAddr.eglImage == NULL;
                    gpu_failed |= NvBufSurfaceUnMapEglImage(es, 0) != 0;
                }
                gpu_failed |= NvBufSurfaceDestroy(es) != 0;
            }
        }
        if (!gpu_failed)
            printf("GPU ID %u: NV12 batch and RGBA EGL imports passed\n", gpu);
        failed |= gpu_failed;
    }
    if (!failed)
        printf("%u GPU(s): VA/DMABUF EGL imports passed\n", gpu_count);
    return failed ? 1 : 0;
}
