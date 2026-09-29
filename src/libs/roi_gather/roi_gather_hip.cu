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

__global__ void roi_kernel(const uint8_t *src, int src_pitch, int left, int top, int crop_w,
                           int crop_h, uint8_t *dst, int dst_pitch, int dst_w, int dst_h,
                           int bilinear)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_w || y >= dst_h)
        return;
    uint8_t *px = dst + (size_t)y * dst_pitch + x * 4;
    if (!bilinear) {
        int sx = left + (int)(((int64_t)x * crop_w) / dst_w);
        int sy = top + (int)(((int64_t)y * crop_h) / dst_h);
        if (sx >= left + crop_w)
            sx = left + crop_w - 1;
        if (sy >= top + crop_h)
            sy = top + crop_h - 1;
        const uint8_t *s = src + (size_t)sy * src_pitch + sx * 4;
        px[0] = s[0];
        px[1] = s[1];
        px[2] = s[2];
        px[3] = s[3];
        return;
    }
    float fx = (float)left + ((float)x + 0.5f) * (float)crop_w / (float)dst_w - 0.5f;
    float fy = (float)top + ((float)y + 0.5f) * (float)crop_h / (float)dst_h - 0.5f;
    if (fx < (float)left)
        fx = (float)left;
    if (fy < (float)top)
        fy = (float)top;
    if (fx > (float)(left + crop_w - 1))
        fx = (float)(left + crop_w - 1);
    if (fy > (float)(top + crop_h - 1))
        fy = (float)(top + crop_h - 1);
    int x0 = (int)fx;
    int y0 = (int)fy;
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    int x1 = x0 + 1;
    int y1 = y0 + 1;
    if (x1 >= left + crop_w)
        x1 = left + crop_w - 1;
    if (y1 >= top + crop_h)
        y1 = top + crop_h - 1;
    const uint8_t *s00 = src + (size_t)y0 * src_pitch + x0 * 4;
    const uint8_t *s10 = src + (size_t)y0 * src_pitch + x1 * 4;
    const uint8_t *s01 = src + (size_t)y1 * src_pitch + x0 * 4;
    const uint8_t *s11 = src + (size_t)y1 * src_pitch + x1 * 4;
    for (int c = 0; c < 4; c++)
        px[c] = clampu8((int)((1 - tx) * (1 - ty) * s00[c] + tx * (1 - ty) * s10[c] +
                              (1 - tx) * ty * s01[c] + tx * ty * s11[c]));
}

extern "C" int nvds_roi_gather_hip(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                   int left, int top, int crop_w, int crop_h, uint8_t *dst,
                                   int dst_pitch, int dst_w, int dst_h, int bilinear,
                                   int src_device, int dst_device, int gpu_id)
{
    int previous = -1;
    if (hipGetDevice(&previous) != hipSuccess || hipSetDevice(gpu_id) != hipSuccess)
        return -1;
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || gpu_id < 0 || gpu_id >= n) {
        (void)hipSetDevice(previous);
        return -1;
    }
    size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
    size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
    void *ds = src_device ? (void *)src : NULL;
    void *dd = dst_device ? (void *)dst : NULL;
    if (!src_device && hipMalloc(&ds, src_bytes) != hipSuccess)
        goto fail;
    if (!dst_device && hipMalloc(&dd, dst_bytes) != hipSuccess)
        goto fail;
    if (!src_device && hipMemcpy2D(ds, src_pitch, src, src_pitch, (size_t)src_w * 4, src_h,
                                   hipMemcpyHostToDevice) != hipSuccess)
        goto fail;
    {
        dim3 block(16, 16);
        dim3 grid((unsigned)((dst_w + 15) / 16), (unsigned)((dst_h + 15) / 16));
        hipLaunchKernelGGL(roi_kernel, grid, block, 0, 0, (const uint8_t *)ds, src_pitch, left, top,
                           crop_w, crop_h, (uint8_t *)dd, dst_pitch, dst_w, dst_h, bilinear);
    }
    if (hipGetLastError() != hipSuccess || hipDeviceSynchronize() != hipSuccess)
        goto fail;
    if (!dst_device && hipMemcpy2D(dst, dst_pitch, dd, dst_pitch, (size_t)dst_w * 4, dst_h,
                                   hipMemcpyDeviceToHost) != hipSuccess)
        goto fail;
    if (!src_device)
        (void)hipFree(ds);
    if (!dst_device)
        (void)hipFree(dd);
    (void)hipSetDevice(previous);
    return 0;
fail:
    if (!src_device)
        (void)hipFree(ds);
    if (!dst_device)
        (void)hipFree(dd);
    (void)hipSetDevice(previous);
    return -1;
}
