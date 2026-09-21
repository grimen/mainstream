/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP pairwise mask IoU on canonical MASKTRACKER_FEAT grids. */
#include "mask_hip.h"

#include <hip/hip_runtime.h>
#include <string.h>

static unsigned long long g_hits;
static int g_gpu;

extern "C" unsigned long long masktracker_hip_hits(void)
{
    return g_hits;
}

extern "C" void masktracker_hip_set_gpu(int gpu_id)
{
    g_gpu = gpu_id;
}

extern "C" int masktracker_hip_available(void)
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

__global__ void masktracker_iou_kernel(const float *a, int ntrack, const float *b, int ndet, int n,
                                       float *scores)
{
    int idx = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int npair = ntrack * ndet;
    if (idx >= npair)
        return;
    int i = idx / ndet;
    int j = idx - i * ndet;
    const float *pa = a + (size_t)i * (size_t)n;
    const float *pb = b + (size_t)j * (size_t)n;
    float inter = 0.f, uni = 0.f;
    for (int k = 0; k < n; k++) {
        int oa = pa[k] > 0.5f;
        int ob = pb[k] > 0.5f;
        if (oa && ob)
            inter += 1.f;
        if (oa || ob)
            uni += 1.f;
    }
    scores[idx] = uni > 0.f ? inter / uni : 0.f;
}

extern "C" int masktracker_hip_iou(const float *a, int ntrack, const float *b, int ndet, int feat,
                                   float *scores)
{
    if (!a || !b || !scores || ntrack <= 0 || ndet <= 0 || feat <= 0)
        return 0;
    if (!set_dev())
        return 0;
    int n = feat * feat;
    size_t a_bytes = (size_t)ntrack * (size_t)n * sizeof(float);
    size_t b_bytes = (size_t)ndet * (size_t)n * sizeof(float);
    size_t s_bytes = (size_t)ntrack * (size_t)ndet * sizeof(float);
    float *d_a = nullptr, *d_b = nullptr, *d_s = nullptr;
    if (hipMalloc(&d_a, a_bytes) != hipSuccess)
        return 0;
    if (hipMalloc(&d_b, b_bytes) != hipSuccess) {
        (void)hipFree(d_a);
        return 0;
    }
    if (hipMalloc(&d_s, s_bytes) != hipSuccess) {
        (void)hipFree(d_b);
        (void)hipFree(d_a);
        return 0;
    }
    if (hipMemcpy(d_a, a, a_bytes, hipMemcpyHostToDevice) != hipSuccess ||
        hipMemcpy(d_b, b, b_bytes, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(d_s);
        (void)hipFree(d_b);
        (void)hipFree(d_a);
        return 0;
    }
    int npair = ntrack * ndet;
    int block = 64;
    int grid = (npair + block - 1) / block;
    hipLaunchKernelGGL(masktracker_iou_kernel, dim3((unsigned)grid), dim3((unsigned)block), 0, 0,
                       d_a, ntrack, d_b, ndet, n, d_s);
    hipError_t e = hipMemcpy(scores, d_s, s_bytes, hipMemcpyDeviceToHost);
    (void)hipFree(d_s);
    (void)hipFree(d_b);
    (void)hipFree(d_a);
    if (e != hipSuccess)
        return 0;
    g_hits++;
    return 1;
}
