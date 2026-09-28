/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "preprocess_hip.h"

#include <hip/hip_runtime.h>
#include <stdint.h>
#include <string.h>

static uint64_t g_hits;

static __device__ inline int clampi(int v, int lo, int hi)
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

static __device__ void sample_nv12(const uint8_t *ypl, const uint8_t *uvpl, int ypitch, int uvpitch,
                                   int src_w, int src_h, int sx, int sy, uint8_t *r, uint8_t *g,
                                   uint8_t *b)
{
    sx = clampi(sx, 0, src_w > 0 ? src_w - 1 : 0);
    sy = clampi(sy, 0, src_h > 0 ? src_h - 1 : 0);
    int Y = ypl[(size_t)sy * ypitch + (size_t)sx];
    int uvx = sx & ~1;
    int U = uvpl[(size_t)(sy / 2) * uvpitch + (size_t)uvx];
    int V = uvpl[(size_t)(sy / 2) * uvpitch + (size_t)uvx + 1];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

static __device__ void sample_rgba(const uint8_t *p, int pitch, int src_w, int src_h, int sx,
                                   int sy, uint8_t *r, uint8_t *g, uint8_t *b)
{
    sx = clampi(sx, 0, src_w > 0 ? src_w - 1 : 0);
    sy = clampi(sy, 0, src_h > 0 ? src_h - 1 : 0);
    const uint8_t *px = p + (size_t)sy * pitch + (size_t)sx * 4;
    *r = px[0];
    *g = px[1];
    *b = px[2];
}

static __device__ void store_px(float *dst, int C, int H, int W, int x, int y, int gray, int nchw,
                                float v0, float v1, float v2)
{
    if (gray) {
        dst[y * W + x] = v0;
        return;
    }
    if (!nchw) {
        int base = (y * W + x) * C;
        if (C > 0)
            dst[base + 0] = v0;
        if (C > 1)
            dst[base + 1] = v1;
        if (C > 2)
            dst[base + 2] = v2;
        for (int c = 3; c < C; c++)
            dst[base + c] = 0.f;
        return;
    }
    if (C > 0)
        dst[(0 * H + y) * W + x] = v0;
    if (C > 1)
        dst[(1 * H + y) * W + x] = v1;
    if (C > 2)
        dst[(2 * H + y) * W + x] = v2;
    for (int c = 3; c < C; c++)
        dst[(c * H + y) * W + x] = 0.f;
}

__global__ void roi_to_tensor_kernel(const uint8_t *src0, int pitch0, const uint8_t *src1,
                                     int pitch1, int src_w, int src_h, int roi_x, int roi_y,
                                     int roi_w, int roi_h, float *dst, int C, int H, int W,
                                     int nchw, int bgr, int gray, int maintain, float letter,
                                     float pad_x, float pad_y, float scale, float off0, float off1,
                                     float off2, int fmt)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= W || y >= H)
        return;
    int sx, sy;
    if (maintain && letter > 0.f) {
        float fx = ((float)x - pad_x) / letter;
        float fy = ((float)y - pad_y) / letter;
        if (fx < 0.f || fy < 0.f || fx >= (float)roi_w || fy >= (float)roi_h) {
            store_px(dst, C, H, W, x, y, gray, nchw, 0.f, 0.f, 0.f);
            return;
        }
        sx = roi_x + (int)fx;
        sy = roi_y + (int)fy;
    }
    else {
        sx = roi_x + (W > 0 ? (int)((int64_t)x * roi_w / W) : 0);
        sy = roi_y + (H > 0 ? (int)((int64_t)y * roi_h / H) : 0);
    }
    uint8_t r = 0, g = 0, b = 0;
    if (fmt == NVDSPREPROCESS_FMT_RGBA)
        sample_rgba(src0, pitch0, src_w, src_h, sx, sy, &r, &g, &b);
    else
        sample_nv12(src0, src1, pitch0, pitch1, src_w, src_h, sx, sy, &r, &g, &b);
    float v0, v1, v2;
    if (gray) {
        v0 = (0.299f * r + 0.587f * g + 0.114f * b - off0) * scale;
        v1 = v2 = 0.f;
    }
    else if (bgr) {
        v0 = ((float)b - off0) * scale;
        v1 = ((float)g - off1) * scale;
        v2 = ((float)r - off2) * scale;
    }
    else {
        v0 = ((float)r - off0) * scale;
        v1 = ((float)g - off1) * scale;
        v2 = ((float)b - off2) * scale;
    }
    store_px(dst, C, H, W, x, y, gray, nchw, v0, v1, v2);
}

extern "C" int nvdspreprocess_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return 0;
    return 1;
}

extern "C" int nvdspreprocess_hip_select_device(uint32_t gpu_id)
{
    int count = 0;
    if (gpu_id > INT32_MAX || hipGetDeviceCount(&count) != hipSuccess || gpu_id >= (uint32_t)count)
        return -1;
    return hipSetDevice((int)gpu_id) == hipSuccess ? 0 : -1;
}

extern "C" uint64_t nvdspreprocess_hip_hits(void)
{
    return g_hits;
}

extern "C" void nvdspreprocess_hip_reset_hits(void)
{
    g_hits = 0;
}

extern "C" int nvdspreprocess_hip_alloc(void **ptr, uint64_t bytes)
{
    if (!ptr || bytes == 0)
        return -1;
    if (hipMalloc(ptr, (size_t)bytes) != hipSuccess)
        return -1;
    if (hipMemset(*ptr, 0, (size_t)bytes) != hipSuccess) {
        (void)hipFree(*ptr);
        *ptr = NULL;
        return -1;
    }
    return 0;
}

extern "C" void nvdspreprocess_hip_free(void *ptr)
{
    if (ptr)
        (void)hipFree(ptr);
}

extern "C" int nvdspreprocess_hip_copy_to_host(void *dst, const void *src, uint64_t bytes)
{
    return dst && src && bytes &&
                   hipMemcpy(dst, src, (size_t)bytes, hipMemcpyDeviceToHost) == hipSuccess
               ? 0
               : -1;
}

extern "C" int nvdspreprocess_hip_copy_to_device(void *dst, const void *src, uint64_t bytes)
{
    return dst && src && bytes &&
                   hipMemcpy(dst, src, (size_t)bytes, hipMemcpyHostToDevice) == hipSuccess
               ? 0
               : -1;
}

extern "C" int nvdspreprocess_hip_copy_device(void *dst, const void *src, uint64_t bytes)
{
    return dst && src && bytes &&
                   hipMemcpy(dst, src, (size_t)bytes, hipMemcpyDeviceToDevice) == hipSuccess
               ? 0
               : -1;
}

extern "C" int nvdspreprocess_hip_roi_to_tensor(const NvDsPreprocessHipJob *job)
{
    if (!job || !job->src0 || !job->dst || job->W < 1 || job->H < 1)
        return -1;
    if (!nvdspreprocess_hip_available())
        return -1;
    int roi_w = job->roi_w > 0 ? job->roi_w : job->src_w;
    int roi_h = job->roi_h > 0 ? job->roi_h : job->src_h;
    int roi_x = job->roi_x;
    int roi_y = job->roi_y;
    float letter = 0.f, pad_x = 0.f, pad_y = 0.f;
    if (job->maintain_aspect && roi_w > 0 && roi_h > 0) {
        float sx = (float)job->W / (float)roi_w;
        float sy = (float)job->H / (float)roi_h;
        letter = sx < sy ? sx : sy;
        float used_w = letter * (float)roi_w;
        float used_h = letter * (float)roi_h;
        pad_x = ((float)job->W - used_w);
        pad_y = ((float)job->H - used_h);
        if (job->symmetric_padding) {
            pad_x *= 0.5f;
            pad_y *= 0.5f;
        }
        else {
            pad_x = 0.f;
            pad_y = 0.f;
        }
    }
    size_t src0_bytes = (size_t)job->pitch0 * (size_t)job->src_h;
    size_t src1_bytes = 0;
    if (job->fmt == NVDSPREPROCESS_FMT_NV12 && job->src1 && job->pitch1 > 0)
        src1_bytes = (size_t)job->pitch1 * (size_t)((job->src_h + 1) / 2);
    void *d0 = NULL, *d1 = NULL, *ddst = NULL;
    const uint8_t *k0 = job->src0;
    const uint8_t *k1 = job->src1;
    float *kdst = job->dst;
    if (!job->src_device) {
        if (hipMalloc(&d0, src0_bytes) != hipSuccess)
            return -1;
        if (hipMemcpy(d0, job->src0, src0_bytes, hipMemcpyHostToDevice) != hipSuccess) {
            (void)hipFree(d0);
            return -1;
        }
        k0 = (const uint8_t *)d0;
        if (src1_bytes) {
            if (hipMalloc(&d1, src1_bytes) != hipSuccess) {
                (void)hipFree(d0);
                return -1;
            }
            if (hipMemcpy(d1, job->src1, src1_bytes, hipMemcpyHostToDevice) != hipSuccess) {
                (void)hipFree(d0);
                (void)hipFree(d1);
                return -1;
            }
            k1 = (const uint8_t *)d1;
        }
    }
    if (!job->dst_device) {
        size_t nbytes = (size_t)job->C * (size_t)job->H * (size_t)job->W * sizeof(float);
        if (hipMalloc(&ddst, nbytes) != hipSuccess) {
            if (d0)
                (void)hipFree(d0);
            if (d1)
                (void)hipFree(d1);
            return -1;
        }
        kdst = (float *)ddst;
    }
    dim3 block(16, 16);
    dim3 grid((unsigned)((job->W + 15) / 16), (unsigned)((job->H + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(roi_to_tensor_kernel, grid, block, 0, 0, k0, job->pitch0, k1, job->pitch1,
                       job->src_w, job->src_h, roi_x, roi_y, roi_w, roi_h, kdst, job->C, job->H,
                       job->W, job->nchw, job->bgr, job->gray, job->maintain_aspect, letter, pad_x,
                       pad_y, job->scale, job->off[0], job->off[1], job->off[2], job->fmt);
    int ok = hipDeviceSynchronize() == hipSuccess;
    if (ok && ddst) {
        size_t nbytes = (size_t)job->C * (size_t)job->H * (size_t)job->W * sizeof(float);
        ok = hipMemcpy(job->dst, ddst, nbytes, hipMemcpyDeviceToHost) == hipSuccess;
    }
    if (d0)
        (void)hipFree(d0);
    if (d1)
        (void)hipFree(d1);
    if (ddst)
        (void)hipFree(ddst);
    if (!ok)
        return -1;
    g_hits++;
    return 0;
}
