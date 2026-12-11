/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvinfer_preproc_hip.h"

#include <hip/hip_runtime.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

static __device__ inline int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

extern "C" int nvinfer_preproc_hip_pointer_device(const void *ptr, int *gpu_id)
{
    if (!ptr)
        return -1;
    hipPointerAttribute_t attr;
    if (hipPointerGetAttributes(&attr, ptr) != hipSuccess) {
        (void)hipGetLastError();
        return 0;
    }
    if (attr.type == hipMemoryTypeDevice) {
        if (gpu_id)
            *gpu_id = attr.device;
        return 1;
    }
    return 0;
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
                                   uint8_t *b, int format)
{
    sx = clampi(sx, 0, src_w > 0 ? src_w - 1 : 0);
    sy = clampi(sy, 0, src_h > 0 ? src_h - 1 : 0);
    if (format == 1) {
        const uint8_t *px = ypl + sy * ypitch + sx * 4;
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return;
    }
    int Y = ypl[sy * ypitch + sx];
    int uvx = sx & ~1;
    int U = uvpl[(sy / 2) * uvpitch + uvx];
    int V = uvpl[(sy / 2) * uvpitch + uvx + 1];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

/* GRAY8 as DS feeds it (gstnvinfer.cpp converts to NVBUF_COLOR_FORMAT_GRAY8):
 * the luma plane of NV12, BT.601 luma of RGBA. */
static __device__ float sample_gray(const uint8_t *ypl, const uint8_t *uvpl, int ypitch,
                                    int uvpitch, int src_w, int src_h, int sx, int sy, int format)
{
    if (format == 1) {
        uint8_t r, g, b;
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, sx, sy, &r, &g, &b, format);
        return (float)((77 * (int)r + 150 * (int)g + 29 * (int)b + 128) >> 8);
    }
    sx = clampi(sx, 0, src_w > 0 ? src_w - 1 : 0);
    sy = clampi(sy, 0, src_h > 0 ? src_h - 1 : 0);
    return (float)ypl[sy * ypitch + sx];
}

static __device__ void store_px(float *dst, int C, int H, int W, int x, int y, int gray, int nhwc,
                                float v0, float v1, float v2)
{
    if (gray) {
        dst[y * W + x] = v0;
        return;
    }
    if (nhwc) {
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

__global__ void nv12_preproc_kernel(const uint8_t *ypl, const uint8_t *uvpl, int ypitch,
                                    int uvpitch, int src_w, int src_h, int roi_x, int roi_y,
                                    int roi_w, int roi_h, float *dst, int C, int H, int W,
                                    int maintain, float letter, float pad_x, float pad_y,
                                    float scale, float off0, float off1, float off2, int bgr,
                                    int gray, int nhwc, int format, int filter)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= W || y >= H)
        return;
    int sx, sy;
    float fx, fy;
    if (maintain && letter > 0.f) {
        fx = ((float)x - pad_x) / letter;
        fy = ((float)y - pad_y) / letter;
        if (fx < 0.f || fy < 0.f || fx >= (float)roi_w || fy >= (float)roi_h) {
            /* Black padding, normalized like any other pixel (DS). */
            store_px(dst, C, H, W, x, y, gray, nhwc, -off0 * scale, -off1 * scale, -off2 * scale);
            return;
        }
        sx = (int)fx;
        sy = (int)fy;
    }
    else if (filter == 1) {
        fx = W > 0 ? ((float)x + 0.5f) * (float)roi_w / (float)W - 0.5f : 0.f;
        fy = H > 0 ? ((float)y + 0.5f) * (float)roi_h / (float)H - 0.5f : 0.f;
        sx = (int)fx;
        sy = (int)fy;
    }
    else {
        fx = 0.f;
        fy = 0.f;
        sx = W > 0 ? x * roi_w / W : 0;
        sy = H > 0 ? y * roi_h / H : 0;
    }
    if (gray) {
        float v;
        if (filter == 1) {
            int x0 = (int)floorf(fx);
            int y0 = (int)floorf(fy);
            float tx = fx - (float)x0;
            float ty = fy - (float)y0;
            v = (float)(uint8_t)((1.f - tx) * (1.f - ty) *
                                     sample_gray(ypl, uvpl, ypitch, uvpitch, src_w, src_h,
                                                 roi_x + x0, roi_y + y0, format) +
                                 tx * (1.f - ty) *
                                     sample_gray(ypl, uvpl, ypitch, uvpitch, src_w, src_h,
                                                 roi_x + x0 + 1, roi_y + y0, format) +
                                 (1.f - tx) * ty *
                                     sample_gray(ypl, uvpl, ypitch, uvpitch, src_w, src_h,
                                                 roi_x + x0, roi_y + y0 + 1, format) +
                                 tx * ty *
                                     sample_gray(ypl, uvpl, ypitch, uvpitch, src_w, src_h,
                                                 roi_x + x0 + 1, roi_y + y0 + 1, format));
        }
        else
            v = sample_gray(ypl, uvpl, ypitch, uvpitch, src_w, src_h, roi_x + sx, roi_y + sy,
                            format);
        store_px(dst, C, H, W, x, y, 1, nhwc, (v - off0) * scale, 0.f, 0.f);
        return;
    }
    uint8_t r, g, b;
    if (filter == 1) {
        int x0 = (int)floorf(fx);
        int y0 = (int)floorf(fy);
        float tx = fx - (float)x0;
        float ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, roi_x + x0, roi_y + y0, &r00, &g00,
                    &b00, format);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, roi_x + x0 + 1, roi_y + y0, &r10,
                    &g10, &b10, format);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, roi_x + x0, roi_y + y0 + 1, &r01,
                    &g01, &b01, format);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, roi_x + x0 + 1, roi_y + y0 + 1, &r11,
                    &g11, &b11, format);
        r = (uint8_t)((1.f - tx) * (1.f - ty) * r00 + tx * (1.f - ty) * r10 +
                      (1.f - tx) * ty * r01 + tx * ty * r11);
        g = (uint8_t)((1.f - tx) * (1.f - ty) * g00 + tx * (1.f - ty) * g10 +
                      (1.f - tx) * ty * g01 + tx * ty * g11);
        b = (uint8_t)((1.f - tx) * (1.f - ty) * b00 + tx * (1.f - ty) * b10 +
                      (1.f - tx) * ty * b01 + tx * ty * b11);
    }
    else
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, roi_x + sx, roi_y + sy, &r, &g, &b,
                    format);
    float ch0, ch1, ch2;
    if (bgr) {
        ch0 = (float)b;
        ch1 = (float)g;
        ch2 = (float)r;
    }
    else {
        ch0 = (float)r;
        ch1 = (float)g;
        ch2 = (float)b;
    }
    store_px(dst, C, H, W, x, y, 0, nhwc, (ch0 - off0) * scale, (ch1 - off1) * scale,
             (ch2 - off2) * scale);
}

static uint64_t g_tensor_d2h_count;

extern "C" uint64_t nvinfer_preproc_hip_tensor_d2h_count(void)
{
    return g_tensor_d2h_count;
}

extern "C" int nvinfer_preproc_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return 0;
    return 1;
}

static int preproc_nv12_hip_ex(const NvInferPreprocHipJob *job, int synchronize)
{
    int n = 0;
    if (!job || !job->y || !job->dst || job->src_format < 0 || job->src_format > 1)
        return -1;
    if (job->src_format != 1 && (!job->uv || job->uv_pitch <= 0))
        return -1;
    if (job->src_format != 0 && !job->src_device)
        return -1;
    if (job->C <= 0 || job->H <= 0 || job->W <= 0 || job->src_w <= 0 || job->src_h <= 0)
        return -1;
    if (job->y_pitch <= 0)
        return -1;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return -1;
    (void)hipGetLastError();
    if (!synchronize && (!job->src_device || !job->dst_device))
        return -1;

    int roi_x = job->roi_x;
    int roi_y = job->roi_y;
    int roi_w = job->roi_w;
    int roi_h = job->roi_h;
    if (roi_w <= 0 || roi_h <= 0) {
        roi_x = 0;
        roi_y = 0;
        roi_w = job->src_w;
        roi_h = job->src_h;
    }
    if (roi_x < 0) {
        roi_w += roi_x;
        roi_x = 0;
    }
    if (roi_y < 0) {
        roi_h += roi_y;
        roi_y = 0;
    }
    if (roi_x >= job->src_w)
        roi_x = job->src_w - 1;
    if (roi_y >= job->src_h)
        roi_y = job->src_h - 1;
    if (roi_x + roi_w > job->src_w)
        roi_w = job->src_w - roi_x;
    if (roi_y + roi_h > job->src_h)
        roi_h = job->src_h - roi_y;
    if (roi_w < 1)
        roi_w = 1;
    if (roi_h < 1)
        roi_h = 1;

    float letter = 1.f, pad_x = 0.f, pad_y = 0.f;
    int maintain = job->maintain_aspect && roi_w > 0 && roi_h > 0;
    if (maintain) {
        letter = fminf((float)job->W / (float)roi_w, (float)job->H / (float)roi_h);
        if (letter <= 0.f)
            maintain = 0;
        else if (job->symmetric_padding) {
            pad_x = ((float)job->W - (float)roi_w * letter) * 0.5f;
            pad_y = ((float)job->H - (float)roi_h * letter) * 0.5f;
        }
    }

    int uv_h = job->uv_h > 0 ? job->uv_h : (job->src_h + 1) / 2;
    size_t y_bytes = (size_t)job->y_pitch * (size_t)job->src_h;
    size_t uv_bytes = (size_t)job->uv_pitch * (size_t)uv_h;
    size_t dst_bytes = sizeof(float) * (size_t)job->C * (size_t)job->H * (size_t)job->W;
    void *dy = NULL, *duv = NULL, *dd = NULL;
    int own_src = 0, own_dst = 0;

    if (job->src_device) {
        dy = (void *)(uintptr_t)job->y;
        duv = (void *)(uintptr_t)job->uv;
    }
    else {
        if (hipMalloc(&dy, y_bytes) != hipSuccess)
            return -1;
        if (hipMalloc(&duv, uv_bytes) != hipSuccess) {
            (void)hipFree(dy);
            return -1;
        }
        own_src = 1;
        if (hipMemcpy(dy, job->y, y_bytes, hipMemcpyHostToDevice) != hipSuccess)
            goto fail;
        if (hipMemcpy(duv, job->uv, uv_bytes, hipMemcpyHostToDevice) != hipSuccess)
            goto fail;
    }

    if (job->dst_device) {
        dd = job->dst;
        if (!dd)
            goto fail;
    }
    else {
        if (hipMalloc(&dd, dst_bytes) != hipSuccess)
            goto fail;
        own_dst = 1;
    }

    {
        dim3 block(16, 16);
        dim3 grid((unsigned)((job->W + 15) / 16), (unsigned)((job->H + 15) / 16));
        if (grid.x == 0)
            grid.x = 1;
        if (grid.y == 0)
            grid.y = 1;
        hipLaunchKernelGGL(nv12_preproc_kernel, grid, block, 0, 0, (const uint8_t *)dy,
                           (const uint8_t *)duv, job->y_pitch, job->uv_pitch, job->src_w,
                           job->src_h, roi_x, roi_y, roi_w, roi_h, (float *)dd, job->C, job->H,
                           job->W, maintain, letter, pad_x, pad_y, job->scale, job->off[0],
                           job->off[1], job->off[2], job->bgr, job->gray, job->nhwc,
                           job->src_format, job->filter);
    }
    if (synchronize && hipStreamSynchronize(0) != hipSuccess)
        goto fail;
    if (!job->dst_device) {
        if (hipMemcpy(job->dst, dd, dst_bytes, hipMemcpyDeviceToHost) != hipSuccess)
            goto fail;
        g_tensor_d2h_count++;
    }
    if (own_src) {
        (void)hipFree(dy);
        (void)hipFree(duv);
    }
    if (own_dst)
        (void)hipFree(dd);
    return 0;
fail:
    if (own_src) {
        if (dy)
            (void)hipFree(dy);
        if (duv)
            (void)hipFree(duv);
    }
    if (own_dst && dd)
        (void)hipFree(dd);
    return -1;
}

extern "C" int nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job)
{
    return preproc_nv12_hip_ex(job, 1);
}

extern "C" int nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *job)
{
    return preproc_nv12_hip_ex(job, 0);
}

extern "C" int nvinfer_preproc_hip_synchronize(void)
{
    return hipStreamSynchronize(0) == hipSuccess ? 0 : -1;
}

__global__ void subtract_mean_kernel(float *dst, const float *mean, int C, int H, int W, int nhwc)
{
    size_t n = (size_t)C * (size_t)H * (size_t)W;
    size_t i = (size_t)blockIdx.x * blockDim.x + (size_t)threadIdx.x;
    int hw, c, rem, y, x;
    if (i >= n)
        return;
    if (!nhwc) {
        dst[i] -= mean[i];
        return;
    }
    hw = H * W;
    c = hw > 0 ? (int)(i / (size_t)hw) : 0;
    rem = hw > 0 ? (int)(i % (size_t)hw) : 0;
    y = W > 0 ? rem / W : 0;
    x = W > 0 ? rem % W : 0;
    dst[((size_t)y * (size_t)W + (size_t)x) * (size_t)C + (size_t)c] -= mean[i];
}

extern "C" int nvinfer_preproc_hip_subtract_mean(float *dst_device, const float *mean_nchw, int C,
                                                 int H, int W, int nhwc)
{
    size_t n;
    float *dmean = NULL;
    unsigned blocks;
    hipError_t err;
    if (!dst_device || !mean_nchw || C <= 0 || H <= 0 || W <= 0)
        return -1;
    n = (size_t)C * (size_t)H * (size_t)W;
    if (n == 0 || hipMalloc(&dmean, n * sizeof(float)) != hipSuccess)
        return -1;
    if (hipMemcpy(dmean, mean_nchw, n * sizeof(float), hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(dmean);
        return -1;
    }
    blocks = (unsigned)((n + 255) / 256);
    if (blocks == 0)
        blocks = 1;
    hipLaunchKernelGGL(subtract_mean_kernel, dim3(blocks), dim3(256), 0, 0, dst_device, dmean, C, H,
                       W, nhwc);
    err = hipDeviceSynchronize();
    (void)hipFree(dmean);
    return err == hipSuccess ? 0 : -1;
}
