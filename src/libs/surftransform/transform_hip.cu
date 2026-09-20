/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "transform_hip.h"

#include <hip/hip_runtime.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static __device__ __host__ inline int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static __device__ inline uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static __device__ void map_flip(int ox, int oy, int dw, int dh, int flip, int *mx, int *my)
{
    switch (flip) {
        case 1: /* Rotate90 CW */
            *mx = oy;
            *my = dw - 1 - ox;
            return;
        case 2: /* 180 */
            *mx = dw - 1 - ox;
            *my = dh - 1 - oy;
            return;
        case 3: /* 270 CW */
            *mx = dh - 1 - oy;
            *my = ox;
            return;
        case 4: /* FlipX = vertical */
            *mx = ox;
            *my = dh - 1 - oy;
            return;
        case 5: /* FlipY = horizontal */
            *mx = dw - 1 - ox;
            *my = oy;
            return;
        case 6: /* Transpose */
            *mx = oy;
            *my = ox;
            return;
        case 7: /* InvTranspose */
            *mx = dh - 1 - oy;
            *my = dw - 1 - ox;
            return;
        default:
            *mx = ox;
            *my = oy;
            return;
    }
}

static __device__ void sample_rgba(const uint8_t *s0, const uint8_t *s1, int pitch0, int pitch1,
                                   int w, int h, int fmt, int x, int y, uint8_t *r, uint8_t *g,
                                   uint8_t *b, uint8_t *a)
{
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    *a = 255;
    if (fmt == NVBST_FMT_NV12) {
        int Y = s0[y * pitch0 + x];
        int uvx = x & ~1;
        int uvy = y / 2;
        int U = s1[uvy * pitch1 + uvx];
        int V = s1[uvy * pitch1 + uvx + 1];
        int c = Y - 16;
        int d = U - 128;
        int e = V - 128;
        *r = clampu8((298 * c + 409 * e + 128) >> 8);
        *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
        *b = clampu8((298 * c + 516 * d + 128) >> 8);
        return;
    }
    if (fmt == NVBST_FMT_GRAY8) {
        uint8_t Y = s0[y * pitch0 + x];
        *r = *g = *b = Y;
        return;
    }
    int bpp = (fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR) ? 3 : 4;
    const uint8_t *px = s0 + y * pitch0 + x * bpp;
    if (fmt == NVBST_FMT_RGBA || fmt == NVBST_FMT_RGBX) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        if (fmt == NVBST_FMT_RGBA)
            *a = px[3];
    }
    else if (fmt == NVBST_FMT_BGRA || fmt == NVBST_FMT_BGRX) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
        if (fmt == NVBST_FMT_BGRA)
            *a = px[3];
    }
    else if (fmt == NVBST_FMT_RGB) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
    }
    else if (fmt == NVBST_FMT_BGR) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
    }
    else {
        *r = *g = *b = 0;
    }
}

static __device__ void store_rgba(uint8_t *d0, uint8_t *d1, int pitch0, int pitch1, int w, int h,
                                  int fmt, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (x < 0 || y < 0 || x >= w || y >= h)
        return;
    if (fmt == NVBST_FMT_NV12) {
        int Yv = clampu8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        int Uv = clampu8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
        int Vv = clampu8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        d0[y * pitch0 + x] = (uint8_t)Yv;
        if (((x | y) & 1) == 0) {
            d1[(y / 2) * pitch1 + x] = (uint8_t)Uv;
            d1[(y / 2) * pitch1 + x + 1] = (uint8_t)Vv;
        }
        return;
    }
    if (fmt == NVBST_FMT_GRAY8) {
        d0[y * pitch0 + x] = r;
        return;
    }
    int bpp = (fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR) ? 3 : 4;
    uint8_t *px = d0 + y * pitch0 + x * bpp;
    if (fmt == NVBST_FMT_RGBA || fmt == NVBST_FMT_RGBX) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        if (bpp == 4)
            px[3] = (fmt == NVBST_FMT_RGBA) ? a : 255;
    }
    else if (fmt == NVBST_FMT_BGRA || fmt == NVBST_FMT_BGRX) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
        if (bpp == 4)
            px[3] = (fmt == NVBST_FMT_BGRA) ? a : 255;
    }
    else if (fmt == NVBST_FMT_RGB) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
    }
    else if (fmt == NVBST_FMT_BGR) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
    }
}

__global__ void nvbst_kernel(NvbstHipJob j)
{
    int ox = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int oy = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (ox >= j.dst_crop_w || oy >= j.dst_crop_h)
        return;
    int mx, my;
    map_flip(ox, oy, j.dst_crop_w, j.dst_crop_h, j.flip, &mx, &my);
    uint8_t r, g, b, a;
    if (j.nearest) {
        int sx = j.src_left + (mx * j.src_crop_w) / (j.dst_crop_w > 0 ? j.dst_crop_w : 1);
        int sy = j.src_top + (my * j.src_crop_h) / (j.dst_crop_h > 0 ? j.dst_crop_h : 1);
        sample_rgba(j.src0, j.src1, j.src_pitch0, j.src_pitch1, j.src_w, j.src_h, j.src_fmt, sx, sy,
                    &r, &g, &b, &a);
    }
    else {
        float fx = (float)j.src_left +
                   ((float)mx + 0.5f) * (float)j.src_crop_w /
                       (float)(j.dst_crop_w > 0 ? j.dst_crop_w : 1) -
                   0.5f;
        float fy = (float)j.src_top +
                   ((float)my + 0.5f) * (float)j.src_crop_h /
                       (float)(j.dst_crop_h > 0 ? j.dst_crop_h : 1) -
                   0.5f;
        int x0 = (int)fx;
        int y0 = (int)fy;
        float tx = fx - (float)x0;
        float ty = fy - (float)y0;
        uint8_t r00, g00, b00, a00, r10, g10, b10, a10, r01, g01, b01, a01, r11, g11, b11, a11;
        sample_rgba(j.src0, j.src1, j.src_pitch0, j.src_pitch1, j.src_w, j.src_h, j.src_fmt, x0, y0,
                    &r00, &g00, &b00, &a00);
        sample_rgba(j.src0, j.src1, j.src_pitch0, j.src_pitch1, j.src_w, j.src_h, j.src_fmt, x0 + 1,
                    y0, &r10, &g10, &b10, &a10);
        sample_rgba(j.src0, j.src1, j.src_pitch0, j.src_pitch1, j.src_w, j.src_h, j.src_fmt, x0,
                    y0 + 1, &r01, &g01, &b01, &a01);
        sample_rgba(j.src0, j.src1, j.src_pitch0, j.src_pitch1, j.src_w, j.src_h, j.src_fmt, x0 + 1,
                    y0 + 1, &r11, &g11, &b11, &a11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
        a = 255;
    }
    store_rgba(j.dst0, j.dst1, j.dst_pitch0, j.dst_pitch1, j.dst_w, j.dst_h, j.dst_fmt,
               j.dst_left + ox, j.dst_top + oy, r, g, b, a);
}

int nvbst_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n > 0;
}

int nvbst_hip_run(const NvbstHipJob *job)
{
    if (!job || !job->src0 || !job->dst0)
        return -1;
    if (hipSetDevice(job->gpu_id) != hipSuccess)
        return -1;
    hipStream_t st = (hipStream_t)job->stream;
    dim3 block(16, 16);
    dim3 grid((unsigned)((job->dst_crop_w + 15) / 16), (unsigned)((job->dst_crop_h + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(nvbst_kernel, grid, block, 0, st, *job);
    if (hipGetLastError() != hipSuccess)
        return -1;
    if (!st) {
        if (hipDeviceSynchronize() != hipSuccess)
            return -1;
    }
    return 0;
}

int nvbst_hip_run_from_host(const NvbstHipJob *job, size_t src0_bytes, size_t src1_bytes,
                            size_t dst0_bytes, size_t dst1_bytes)
{
    if (!job || !job->src0 || !job->dst0)
        return -1;
    if (hipSetDevice(job->gpu_id) != hipSuccess)
        return -1;
    NvbstHipJob d = *job;
    void *ds0 = NULL, *ds1 = NULL, *dd0 = NULL, *dd1 = NULL;
    if (hipMalloc(&ds0, src0_bytes ? src0_bytes : 1) != hipSuccess)
        return -1;
    if (hipMalloc(&dd0, dst0_bytes ? dst0_bytes : 1) != hipSuccess) {
        (void)hipFree(ds0);
        return -1;
    }
    if (src1_bytes && hipMalloc(&ds1, src1_bytes) != hipSuccess)
        goto fail;
    if (dst1_bytes && hipMalloc(&dd1, dst1_bytes) != hipSuccess)
        goto fail;
    if (hipMemcpy(ds0, job->src0, src0_bytes, hipMemcpyHostToDevice) != hipSuccess)
        goto fail;
    if (src1_bytes && job->src1 &&
        hipMemcpy(ds1, job->src1, src1_bytes, hipMemcpyHostToDevice) != hipSuccess)
        goto fail;
    if (hipMemcpy(dd0, job->dst0, dst0_bytes, hipMemcpyHostToDevice) != hipSuccess)
        goto fail;
    if (dst1_bytes && job->dst1 &&
        hipMemcpy(dd1, job->dst1, dst1_bytes, hipMemcpyHostToDevice) != hipSuccess)
        goto fail;
    d.src0 = (const uint8_t *)ds0;
    d.src1 = (const uint8_t *)ds1;
    d.dst0 = (uint8_t *)dd0;
    d.dst1 = (uint8_t *)dd1;
    if (nvbst_hip_run(&d) != 0)
        goto fail;
    if (hipMemcpy((void *)job->dst0, dd0, dst0_bytes, hipMemcpyDeviceToHost) != hipSuccess)
        goto fail;
    if (dst1_bytes && job->dst1 &&
        hipMemcpy(job->dst1, dd1, dst1_bytes, hipMemcpyDeviceToHost) != hipSuccess)
        goto fail;
    (void)hipFree(ds0);
    (void)hipFree(dd0);
    (void)hipFree(ds1);
    (void)hipFree(dd1);
    return 0;
fail:
    (void)hipFree(ds0);
    (void)hipFree(dd0);
    (void)hipFree(ds1);
    (void)hipFree(dd1);
    return -1;
}
