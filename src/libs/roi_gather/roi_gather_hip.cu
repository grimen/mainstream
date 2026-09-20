/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <hip/hip_runtime.h>
#include <stdint.h>

static __device__ inline uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

__global__ void roi_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h, int left,
                           int top, int crop_w, int crop_h, uint8_t *dst, int dst_pitch, int dst_w,
                           int dst_h, int bilinear)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_w || y >= dst_h)
        return;
    uint8_t *px = dst + y * dst_pitch + x * 4;
    if (!bilinear) {
        int sx = left + (x * crop_w) / (dst_w > 0 ? dst_w : 1);
        int sy = top + (y * crop_h) / (dst_h > 0 ? dst_h : 1);
        if (sx < 0)
            sx = 0;
        if (sy < 0)
            sy = 0;
        if (sx >= src_w)
            sx = src_w - 1;
        if (sy >= src_h)
            sy = src_h - 1;
        const uint8_t *s = src + sy * src_pitch + sx * 4;
        px[0] = s[0];
        px[1] = s[1];
        px[2] = s[2];
        px[3] = s[3];
        return;
    }
    float fx =
        (float)left + ((float)x + 0.5f) * (float)crop_w / (float)(dst_w > 0 ? dst_w : 1) - 0.5f;
    float fy =
        (float)top + ((float)y + 0.5f) * (float)crop_h / (float)(dst_h > 0 ? dst_h : 1) - 0.5f;
    int x0 = (int)fx;
    int y0 = (int)fy;
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    int x1 = x0 + 1;
    int y1 = y0 + 1;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 < 0)
        x1 = 0;
    if (y1 < 0)
        y1 = 0;
    if (x0 >= src_w)
        x0 = src_w - 1;
    if (x1 >= src_w)
        x1 = src_w - 1;
    if (y0 >= src_h)
        y0 = src_h - 1;
    if (y1 >= src_h)
        y1 = src_h - 1;
    const uint8_t *s00 = src + y0 * src_pitch + x0 * 4;
    const uint8_t *s10 = src + y0 * src_pitch + x1 * 4;
    const uint8_t *s01 = src + y1 * src_pitch + x0 * 4;
    const uint8_t *s11 = src + y1 * src_pitch + x1 * 4;
    for (int c = 0; c < 4; c++)
        px[c] = clampu8((int)((1 - tx) * (1 - ty) * s00[c] + tx * (1 - ty) * s10[c] +
                              (1 - tx) * ty * s01[c] + tx * ty * s11[c]));
}

extern "C" int nvds_roi_gather_hip(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                   int left, int top, int crop_w, int crop_h, uint8_t *dst,
                                   int dst_pitch, int dst_w, int dst_h, int bilinear)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return -1;
    size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
    size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
    void *ds = NULL, *dd = NULL;
    if (hipMalloc(&ds, src_bytes) != hipSuccess)
        return -1;
    if (hipMalloc(&dd, dst_bytes) != hipSuccess) {
        (void)hipFree(ds);
        return -1;
    }
    if (hipMemcpy(ds, src, src_bytes, hipMemcpyHostToDevice) != hipSuccess)
        goto fail;
    {
        dim3 block(16, 16);
        dim3 grid((unsigned)((dst_w + 15) / 16), (unsigned)((dst_h + 15) / 16));
        if (grid.x == 0)
            grid.x = 1;
        if (grid.y == 0)
            grid.y = 1;
        hipLaunchKernelGGL(roi_kernel, grid, block, 0, 0, (const uint8_t *)ds, src_pitch, src_w,
                           src_h, left, top, crop_w, crop_h, (uint8_t *)dd, dst_pitch, dst_w, dst_h,
                           bilinear);
    }
    if (hipDeviceSynchronize() != hipSuccess)
        goto fail;
    if (hipMemcpy(dst, dd, dst_bytes, hipMemcpyDeviceToHost) != hipSuccess)
        goto fail;
    (void)hipFree(ds);
    (void)hipFree(dd);
    return 0;
fail:
    (void)hipFree(ds);
    (void)hipFree(dd);
    return -1;
}
