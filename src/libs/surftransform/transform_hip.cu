/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <hip/hip_runtime.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NVBST_CONTRACT_IMPL
#include "transform_hip.h"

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
    (void)hipGetLastError();
    hipLaunchKernelGGL(nvbst_kernel, grid, block, 0, st, *job);
    if (hipGetLastError() != hipSuccess)
        return -1;
    return hipStreamSynchronize(st) == hipSuccess ? 0 : -1;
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

int nvbst_hip_device_valid(int gpu_id)
{
    int n = 0;
    if (gpu_id < 0 || hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return gpu_id < n;
}

int nvbst_hip_memcpy(int gpu_id, void *dst, const void *src, size_t n)
{
    if (!n)
        return 0;
    if (!dst || !src || hipSetDevice(gpu_id) != hipSuccess)
        return -1;
    return hipMemcpy(dst, src, n, hipMemcpyDeviceToDevice) == hipSuccess ? 0 : -1;
}

__global__ void nvbst_contract_kernel(NvbstHipJob j)
{
    int ox = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int oy = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    nvbst_contract_pixel(&j, ox, oy);
}

/* hipMemcpy routes by the allocation's recorded device id. ROCm 7.2 leaves that
 * id at 0 for hipExternalMemoryGetMappedBuffer, so a memcpy of a VA/DMABUF
 * import runs on ordinal 0. Copy on the caller stream instead. */
__global__ void nvbst_copy_plane_kernel(uint8_t *dst, const uint8_t *src, int row_bytes,
                                        int dst_pitch, int src_pitch, int rows)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)blockIdx.y;
    if (y >= rows || x >= row_bytes)
        return;
    dst[(size_t)y * (size_t)dst_pitch + (size_t)x] = src[(size_t)y * (size_t)src_pitch + (size_t)x];
}

static int contract_identity_hip(const NvbstHipJob *job, hipStream_t st)
{
    int row_bytes[3], rows[3], sp[3], dp[3], p;
    const uint8_t *src[3];
    uint8_t *dst[3];
    nvbst_row_layout(job->src_fmt, job->src_w, job->src_h, row_bytes, rows);
    src[0] = job->src0;
    src[1] = job->src1;
    src[2] = job->src2;
    dst[0] = job->dst0;
    dst[1] = job->dst1;
    dst[2] = job->dst2;
    sp[0] = job->src_pitch0;
    sp[1] = job->src_pitch1;
    sp[2] = job->src_pitch2;
    dp[0] = job->dst_pitch0;
    dp[1] = job->dst_pitch1;
    dp[2] = job->dst_pitch2;
    for (p = 0; p < 3; p++) {
        dim3 block(256);
        dim3 grid;
        if (!rows[p] || !row_bytes[p])
            continue;
        if (!src[p] || !dst[p] || sp[p] < row_bytes[p] || dp[p] < row_bytes[p])
            return -1;
        grid.x = (unsigned)((row_bytes[p] + 255) / 256);
        grid.y = (unsigned)rows[p];
        (void)hipGetLastError();
        hipLaunchKernelGGL(nvbst_copy_plane_kernel, grid, block, 0, st, dst[p], src[p],
                           row_bytes[p], dp[p], sp[p], rows[p]);
        if (hipGetLastError() != hipSuccess)
            return -1;
    }
    return hipStreamSynchronize(st) == hipSuccess ? 0 : -1;
}

int nvbst_hip_run_contract(const NvbstHipJob *job)
{
    hipStream_t st;
    hipDevice_t stream_device;
    dim3 block(16, 16);
    dim3 grid;
    if (!job || !job->src0 || !job->dst0)
        return -1;
    if (hipSetDevice(job->gpu_id) != hipSuccess)
        return -1;
    st = (hipStream_t)job->stream;
    if (st &&
        (hipStreamGetDevice(st, &stream_device) != hipSuccess || stream_device != job->gpu_id))
        return -1;
    if (nvbst_contract_identity(job))
        return contract_identity_hip(job, st);
    grid.x = (unsigned)((job->dst_crop_w + 15) / 16);
    grid.y = (unsigned)((job->dst_crop_h + 15) / 16);
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    (void)hipGetLastError();
    hipLaunchKernelGGL(nvbst_contract_kernel, grid, block, 0, st, *job);
    if (hipGetLastError() != hipSuccess)
        return -1;
    return hipStreamSynchronize(st) == hipSuccess ? 0 : -1;
}

int nvbst_hip_run_contract_from_host(const NvbstHipJob *job, const size_t src_bytes[3],
                                     const size_t dst_bytes[3])
{
    NvbstHipJob d;
    hipStream_t st;
    void *sd[3] = {NULL, NULL, NULL};
    void *dd[3] = {NULL, NULL, NULL};
    const uint8_t *sp[3];
    uint8_t *dp[3];
    int p;
    if (!job || !src_bytes || !dst_bytes || !job->src0 || !job->dst0)
        return -1;
    if (hipSetDevice(job->gpu_id) != hipSuccess)
        return -1;
    st = (hipStream_t)job->stream;
    sp[0] = job->src0;
    sp[1] = job->src1;
    sp[2] = job->src2;
    dp[0] = job->dst0;
    dp[1] = job->dst1;
    dp[2] = job->dst2;
    for (p = 0; p < 3; p++) {
        if (src_bytes[p]) {
            void *tmp = NULL;
            if (!sp[p] || hipMalloc(&tmp, src_bytes[p]) != hipSuccess)
                goto fail;
            sd[p] = tmp;
            if (hipMemcpyAsync(sd[p], sp[p], src_bytes[p], hipMemcpyHostToDevice, st) != hipSuccess)
                goto fail;
        }
        if (dst_bytes[p]) {
            void *tmp = NULL;
            if (!dp[p] || hipMalloc(&tmp, dst_bytes[p]) != hipSuccess)
                goto fail;
            dd[p] = tmp;
            if (hipMemcpyAsync(dd[p], dp[p], dst_bytes[p], hipMemcpyHostToDevice, st) != hipSuccess)
                goto fail;
        }
    }
    d = *job;
    d.src0 = (const uint8_t *)sd[0];
    d.src1 = (const uint8_t *)sd[1];
    d.src2 = (const uint8_t *)sd[2];
    d.dst0 = (uint8_t *)dd[0];
    d.dst1 = (uint8_t *)dd[1];
    d.dst2 = (uint8_t *)dd[2];
    if (nvbst_hip_run_contract(&d) != 0)
        goto fail;
    for (p = 0; p < 3; p++) {
        if (!dst_bytes[p])
            continue;
        if (hipMemcpyAsync(dp[p], dd[p], dst_bytes[p], hipMemcpyDeviceToHost, st) != hipSuccess)
            goto fail;
    }
    if (hipStreamSynchronize(st) != hipSuccess)
        goto fail;
    for (p = 0; p < 3; p++) {
        (void)hipFree(sd[p]);
        (void)hipFree(dd[p]);
    }
    return 0;
fail:
    for (p = 0; p < 3; p++) {
        (void)hipFree(sd[p]);
        (void)hipFree(dd[p]);
    }
    return -1;
}

static __device__ uint8_t sample_alpha(const uint8_t *s0, const uint8_t *s1, int pitch0, int pitch1,
                                       int w, int h, int fmt, int x, int y)
{
    uint8_t r, g, b, a;
    if (fmt == NVBST_FMT_GRAY8) {
        x = clampi(x, 0, w - 1);
        y = clampi(y, 0, h - 1);
        return s0[y * pitch0 + x];
    }
    sample_rgba(s0, s1, pitch0, pitch1, w, h, fmt, x, y, &r, &g, &b, &a);
    return a;
}

static __device__ void sample_blend(const uint8_t *s0, const uint8_t *s1, int pitch0, int pitch1,
                                    int sw, int sh, int fmt, int x, int y, int dw, int dh,
                                    int nearest, int alpha_only, uint8_t out[4])
{
    if (nearest) {
        int sx = (int)((long long)x * sw / dw), sy = (int)((long long)y * sh / dh);
        if (alpha_only)
            out[0] = sample_alpha(s0, s1, pitch0, pitch1, sw, sh, fmt, sx, sy);
        else
            sample_rgba(s0, s1, pitch0, pitch1, sw, sh, fmt, sx, sy, &out[0], &out[1], &out[2],
                        &out[3]);
        return;
    }
    float fx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
    float fy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - x0, ty = fy - y0;
    uint8_t p[4][4] = {{0}};
    for (int k = 0; k < 4; ++k) {
        int sx = x0 + (k & 1), sy = y0 + (k >> 1);
        if (alpha_only)
            p[k][0] = sample_alpha(s0, s1, pitch0, pitch1, sw, sh, fmt, sx, sy);
        else
            sample_rgba(s0, s1, pitch0, pitch1, sw, sh, fmt, sx, sy, &p[k][0], &p[k][1], &p[k][2],
                        &p[k][3]);
    }
    for (int c = 0; c < (alpha_only ? 1 : 4); ++c)
        out[c] = clampu8((int)((1 - tx) * (1 - ty) * p[0][c] + tx * (1 - ty) * p[1][c] +
                               (1 - tx) * ty * p[2][c] + tx * ty * p[3][c]));
}

__global__ void nvbst_blend_kernel(NvbstHipBlendJob j)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    uint8_t r0, g0, b0, a0, r1, g1, b1, a1, a, ia;
    if (x >= j.w || y >= j.h)
        return;
    uint8_t p[4] = {0};
    sample_blend(j.src0_0, j.src0_1, j.src0_pitch0, j.src0_pitch1, j.src0_w, j.src0_h, j.src0_fmt,
                 x, y, j.w, j.h, j.nearest, 0, p);
    r0 = p[0];
    g0 = p[1];
    b0 = p[2];
    a0 = p[3];
    if (j.has_bg) {
        r1 = j.bg_r;
        g1 = j.bg_g;
        b1 = j.bg_b;
        a1 = j.bg_a;
    }
    else {
        sample_blend(j.src1_0, j.src1_1, j.src1_pitch0, j.src1_pitch1, j.src1_w, j.src1_h,
                     j.src1_fmt, x, y, j.w, j.h, j.nearest, 0, p);
        r1 = p[0];
        g1 = p[1];
        b1 = p[2];
        a1 = p[3];
    }
    sample_blend(j.alpha0, j.alpha1, j.alpha_pitch0, j.alpha_pitch1, j.alpha_w, j.alpha_h,
                 j.alpha_fmt, x, y, j.w, j.h, j.nearest, 1, p);
    a = p[0];
    ia = (uint8_t)(255 - a);
    store_rgba(j.dst0, j.dst1, j.dst_pitch0, j.dst_pitch1, j.dst_w, j.dst_h, j.dst_fmt, x, y,
               (uint8_t)(((unsigned)r0 * a + (unsigned)r1 * ia) / 255u),
               (uint8_t)(((unsigned)g0 * a + (unsigned)g1 * ia) / 255u),
               (uint8_t)(((unsigned)b0 * a + (unsigned)b1 * ia) / 255u),
               (uint8_t)(((unsigned)a0 * a + (unsigned)a1 * ia) / 255u));
}

int nvbst_hip_run_blend(const NvbstHipBlendJob *job)
{
    hipStream_t st;
    hipDevice_t stream_device;
    dim3 block(16, 16);
    dim3 grid;
    if (!job || !job->src0_0 || !job->dst0 || !job->alpha0)
        return -1;
    if (!job->has_bg && !job->src1_0)
        return -1;
    if (job->alpha_fmt == NVBST_FMT_NV12 && !job->alpha1)
        return -1;
    if (hipSetDevice(job->gpu_id) != hipSuccess)
        return -1;
    st = (hipStream_t)job->stream;
    if (st &&
        (hipStreamGetDevice(st, &stream_device) != hipSuccess || stream_device != job->gpu_id))
        return -1;
    grid.x = (unsigned)((job->w + 15) / 16);
    grid.y = (unsigned)((job->h + 15) / 16);
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    /* A previous caller failure, such as an invalid GPU ordinal, must not be
     * mistaken for this kernel's launch result. */
    (void)hipGetLastError();
    hipLaunchKernelGGL(nvbst_blend_kernel, grid, block, 0, st, *job);
    if (hipGetLastError() != hipSuccess)
        return -1;
    /* The public API is synchronous. A caller stream must finish before
     * mapped host memory is exposed or temporary staging is freed. */
    return hipStreamSynchronize(st) == hipSuccess ? 0 : -1;
}

static int hip_alloc_copy(void **dev, const void *host, size_t n, int h2d)
{
    *dev = NULL;
    if (!n)
        return 0;
    if (hipMalloc(dev, n) != hipSuccess)
        return -1;
    if (h2d && host && hipMemcpy(*dev, host, n, hipMemcpyHostToDevice) != hipSuccess)
        return -1;
    return 0;
}

int nvbst_hip_run_blend_from_host(const NvbstHipBlendJob *job, size_t s00, size_t s01, size_t s10,
                                  size_t s11, size_t a0, size_t a1, size_t d0, size_t d1)
{
    NvbstHipBlendJob d;
    void *p00 = NULL, *p01 = NULL, *p10 = NULL, *p11 = NULL, *pa = NULL, *pa1 = NULL;
    void *pd0 = NULL, *pd1 = NULL;
    if (!job || !job->src0_0 || !job->dst0 || !job->alpha0)
        return -1;
    if (!job->has_bg && !job->src1_0)
        return -1;
    if (a1 && !job->alpha1)
        return -1;
    if (hipSetDevice(job->gpu_id) != hipSuccess)
        return -1;
    d = *job;
    if (hip_alloc_copy(&p00, job->src0_0, s00 ? s00 : 1, 1) != 0)
        goto fail;
    if (s01 && hip_alloc_copy(&p01, job->src0_1, s01, 1) != 0)
        goto fail;
    if (!job->has_bg) {
        if (hip_alloc_copy(&p10, job->src1_0, s10 ? s10 : 1, 1) != 0)
            goto fail;
        if (s11 && hip_alloc_copy(&p11, job->src1_1, s11, 1) != 0)
            goto fail;
    }
    if (hip_alloc_copy(&pa, job->alpha0, a0 ? a0 : 1, 1) != 0)
        goto fail;
    if (a1 && hip_alloc_copy(&pa1, job->alpha1, a1, 1) != 0)
        goto fail;
    if (hip_alloc_copy(&pd0, job->dst0, d0 ? d0 : 1, 1) != 0)
        goto fail;
    if (d1 && hip_alloc_copy(&pd1, job->dst1, d1, 1) != 0)
        goto fail;
    d.src0_0 = (const uint8_t *)p00;
    d.src0_1 = (const uint8_t *)p01;
    d.src1_0 = (const uint8_t *)p10;
    d.src1_1 = (const uint8_t *)p11;
    d.alpha0 = (const uint8_t *)pa;
    d.alpha1 = (const uint8_t *)pa1;
    d.dst0 = (uint8_t *)pd0;
    d.dst1 = (uint8_t *)pd1;
    if (nvbst_hip_run_blend(&d) != 0)
        goto fail;
    if (hipMemcpy(job->dst0, pd0, d0, hipMemcpyDeviceToHost) != hipSuccess)
        goto fail;
    if (d1 && job->dst1 && hipMemcpy(job->dst1, pd1, d1, hipMemcpyDeviceToHost) != hipSuccess)
        goto fail;
    (void)hipFree(p00);
    (void)hipFree(p01);
    (void)hipFree(p10);
    (void)hipFree(p11);
    (void)hipFree(pa);
    (void)hipFree(pa1);
    (void)hipFree(pd0);
    (void)hipFree(pd1);
    return 0;
fail:
    (void)hipFree(p00);
    (void)hipFree(p01);
    (void)hipFree(p10);
    (void)hipFree(p11);
    (void)hipFree(pa);
    (void)hipFree(pa1);
    (void)hipFree(pd0);
    (void)hipFree(pd1);
    return -1;
}
