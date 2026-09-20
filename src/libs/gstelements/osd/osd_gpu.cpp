/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host wrapper around A3 HIP drawBoundingBox kernels. Does not edit
 * src/utils/nvll_osd_hip/.
 */
#include "osd_gpu.h"

#include "drawBbox.h"

#include <hip/hip_runtime.h>
#include <stdlib.h>
#include <string.h>

int osd_gpu_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n > 0;
}

int osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                      const OsdGpuRect *rects, int n)
{
    uint8_t *dev = NULL;
    size_t pitch = (size_t)w * 4;
    unsigned char *packed = NULL;
    int need_pack = stride != (int)pitch;

    if (!rgba || w <= 0 || h <= 0 || !rects || n <= 0)
        return -1;
    if (hipSetDevice(gpu_id) != hipSuccess)
        return -1;

    if (need_pack) {
        packed = (unsigned char *)malloc(pitch * (size_t)h);
        if (!packed)
            return -1;
        for (int y = 0; y < h; y++)
            memcpy(packed + (size_t)y * pitch, rgba + (size_t)y * (size_t)stride, pitch);
    }

    if (hipMalloc((void **)&dev, pitch * (size_t)h) != hipSuccess) {
        free(packed);
        return -1;
    }
    const unsigned char *src = packed ? packed : rgba;
    if (hipMemcpy(dev, src, pitch * (size_t)h, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }

    hipStream_t stream = 0;
    for (int i = 0; i < n; i++) {
        const OsdGpuRect *r = &rects[i];
        if (r->has_fill)
            bboxAlphaFill_cuda(dev, w, h, (int)pitch, r->x0, r->y0, r->x1, r->y1, r->fr, r->fg,
                               r->fb, r->fa, stream);
        if (r->border_width == 0)
            continue;
        if (r->a >= 0.999f)
            drawBoundingBox_cuda_unit_alpha(dev, w, h, (int)pitch, r->x0, r->y0, r->x1, r->y1,
                                            stream, r->r, r->g, r->b, r->border_width);
        else
            drawBoundingBox_cuda(dev, w, h, (int)pitch, r->x0, r->y0, r->x1, r->y1, stream, r->r,
                                 r->g, r->b, r->a, r->border_width);
    }
    if (hipDeviceSynchronize() != hipSuccess) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    unsigned char *dst = packed ? packed : rgba;
    if (hipMemcpy(dst, dev, pitch * (size_t)h, hipMemcpyDeviceToHost) != hipSuccess) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    (void)hipFree(dev);
    if (packed) {
        for (int y = 0; y < h; y++)
            memcpy(rgba + (size_t)y * (size_t)stride, packed + (size_t)y * pitch, pitch);
        free(packed);
    }
    return 0;
}
