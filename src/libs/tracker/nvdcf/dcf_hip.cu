/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP crop-to-gray + NCC for NvDCF (batched per-object patches). */
#include "dcf_hip.h"

#include <hip/hip_runtime.h>
#include <string.h>

static unsigned long long g_hits;
static int g_gpu;

extern "C" unsigned long long nvdcf_hip_hits(void)
{
    return g_hits;
}

extern "C" void nvdcf_hip_set_gpu(int gpu_id)
{
    g_gpu = gpu_id;
}

extern "C" int nvdcf_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return 0;
    return 1;
}

static int set_dev(void)
{
    return hipSetDevice(g_gpu) == hipSuccess;
}

extern "C" int nvdcf_hip_ptr_is_device(const void *ptr)
{
    if (!ptr)
        return 0;
    hipPointerAttribute_t attr{};
    if (hipPointerGetAttributes(&attr, ptr) != hipSuccess)
        return 0;
    return attr.type == hipMemoryTypeDevice || attr.type == hipMemoryTypeArray;
}

extern "C" int nvdcf_hip_d2h(const void *dev, void *host, size_t bytes)
{
    if (!dev || !host || bytes == 0 || !set_dev())
        return 0;
    return hipMemcpy(host, dev, bytes, hipMemcpyDeviceToHost) == hipSuccess;
}

__global__ void nvdcf_crop_gray_kernel(const unsigned char *rgba, int pitch, int fw, int fh,
                                       const float *boxes, int ndet, int feat, float *crops)
{
    int d = (int)blockIdx.z;
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (d >= ndet || x >= feat || y >= feat)
        return;
    float bx = boxes[d * 4 + 0];
    float by = boxes[d * 4 + 1];
    float bw = boxes[d * 4 + 2];
    float bh = boxes[d * 4 + 3];
    if (bw < 1.f)
        bw = 1.f;
    if (bh < 1.f)
        bh = 1.f;
    int ix = (int)(bx + ((float)x + 0.5f) * bw / (float)feat);
    int iy = (int)(by + ((float)y + 0.5f) * bh / (float)feat);
    if (ix < 0)
        ix = 0;
    if (iy < 0)
        iy = 0;
    if (ix >= fw)
        ix = fw - 1;
    if (iy >= fh)
        iy = fh - 1;
    const unsigned char *p = rgba + (size_t)iy * (size_t)pitch + (size_t)ix * 4u;
    float g = 0.299f * (float)p[0] + 0.587f * (float)p[1] + 0.114f * (float)p[2];
    crops[(size_t)d * (size_t)feat * (size_t)feat + (size_t)y * (size_t)feat + (size_t)x] = g;
}

__global__ void nvdcf_ncc_kernel(const float *templates, int ntrack, const float *crops, int ndet,
                                 int n, float *scores)
{
    int idx = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int npair = ntrack * ndet;
    if (idx >= npair)
        return;
    int i = idx / ndet;
    int j = idx - i * ndet;
    const float *a = templates + (size_t)i * (size_t)n;
    const float *b = crops + (size_t)j * (size_t)n;
    float ma = 0.f, mb = 0.f;
    for (int k = 0; k < n; k++) {
        ma += a[k];
        mb += b[k];
    }
    float inv = 1.f / (float)n;
    ma *= inv;
    mb *= inv;
    float num = 0.f, va = 0.f, vb = 0.f;
    for (int k = 0; k < n; k++) {
        float da = a[k] - ma, db = b[k] - mb;
        num += da * db;
        va += da * da;
        vb += db * db;
    }
    float den = sqrtf(va * vb);
    float s = 0.f;
    if (den > 1e-6f)
        s = num / den;
    if (s < 0.f)
        s = 0.f;
    if (s > 1.f)
        s = 1.f;
    scores[idx] = s;
}

extern "C" int nvdcf_hip_crop_gray(const unsigned char *rgba, int pitch, int fw, int fh,
                                   int rgba_is_device, const float *boxes, int ndet, int feat,
                                   float *crops_host)
{
    if (!rgba || !boxes || !crops_host || ndet <= 0 || feat <= 0 || fw <= 0 || fh <= 0 ||
        pitch <= 0)
        return 0;
    if (!set_dev())
        return 0;
    unsigned char *d_rgba = nullptr;
    float *d_boxes = nullptr, *d_crops = nullptr;
    size_t rgba_bytes = (size_t)pitch * (size_t)fh;
    size_t box_bytes = (size_t)ndet * 4u * sizeof(float);
    size_t crop_bytes = (size_t)ndet * (size_t)feat * (size_t)feat * sizeof(float);
    hipError_t e;
    if (rgba_is_device) {
        d_rgba = const_cast<unsigned char *>(rgba);
    }
    else {
        e = hipMalloc(&d_rgba, rgba_bytes);
        if (e != hipSuccess)
            return 0;
        e = hipMemcpy(d_rgba, rgba, rgba_bytes, hipMemcpyHostToDevice);
        if (e != hipSuccess) {
            (void)hipFree(d_rgba);
            return 0;
        }
    }
    e = hipMalloc(&d_boxes, box_bytes);
    if (e != hipSuccess) {
        if (!rgba_is_device)
            (void)hipFree(d_rgba);
        return 0;
    }
    e = hipMalloc(&d_crops, crop_bytes);
    if (e != hipSuccess) {
        (void)hipFree(d_boxes);
        if (!rgba_is_device)
            (void)hipFree(d_rgba);
        return 0;
    }
    e = hipMemcpy(d_boxes, boxes, box_bytes, hipMemcpyHostToDevice);
    if (e != hipSuccess) {
        (void)hipFree(d_crops);
        (void)hipFree(d_boxes);
        if (!rgba_is_device)
            (void)hipFree(d_rgba);
        return 0;
    }
    dim3 block(16, 16, 1);
    dim3 grid((unsigned)((feat + 15) / 16), (unsigned)((feat + 15) / 16), (unsigned)ndet);
    hipLaunchKernelGGL(nvdcf_crop_gray_kernel, grid, block, 0, 0, d_rgba, pitch, fw, fh, d_boxes,
                       ndet, feat, d_crops);
    e = hipMemcpy(crops_host, d_crops, crop_bytes, hipMemcpyDeviceToHost);
    (void)hipFree(d_crops);
    (void)hipFree(d_boxes);
    if (!rgba_is_device)
        (void)hipFree(d_rgba);
    if (e != hipSuccess)
        return 0;
    g_hits++;
    return 1;
}

extern "C" int nvdcf_hip_ncc(const float *templates, int ntrack, const float *crops, int ndet,
                             int feat, float *scores)
{
    if (!templates || !crops || !scores || ntrack <= 0 || ndet <= 0 || feat <= 0)
        return 0;
    if (!set_dev())
        return 0;
    int n = feat * feat;
    int npair = ntrack * ndet;
    float *d_t = nullptr, *d_c = nullptr, *d_s = nullptr;
    size_t tbytes = (size_t)ntrack * (size_t)n * sizeof(float);
    size_t cbytes = (size_t)ndet * (size_t)n * sizeof(float);
    size_t sbytes = (size_t)npair * sizeof(float);
    if (hipMalloc(&d_t, tbytes) != hipSuccess)
        return 0;
    if (hipMalloc(&d_c, cbytes) != hipSuccess) {
        (void)hipFree(d_t);
        return 0;
    }
    if (hipMalloc(&d_s, sbytes) != hipSuccess) {
        (void)hipFree(d_c);
        (void)hipFree(d_t);
        return 0;
    }
    if (hipMemcpy(d_t, templates, tbytes, hipMemcpyHostToDevice) != hipSuccess ||
        hipMemcpy(d_c, crops, cbytes, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(d_s);
        (void)hipFree(d_c);
        (void)hipFree(d_t);
        return 0;
    }
    int block = 64;
    int grid = (npair + block - 1) / block;
    hipLaunchKernelGGL(nvdcf_ncc_kernel, dim3(grid), dim3(block), 0, 0, d_t, ntrack, d_c, ndet, n,
                       d_s);
    hipError_t e = hipMemcpy(scores, d_s, sbytes, hipMemcpyDeviceToHost);
    (void)hipFree(d_s);
    (void)hipFree(d_c);
    (void)hipFree(d_t);
    if (e != hipSuccess)
        return 0;
    g_hits++;
    return 1;
}
