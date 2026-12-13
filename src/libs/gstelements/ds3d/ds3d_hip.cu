/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP scale of float point clouds (optional GPU path): packed XYZ host
 * buffers, and device-resident DS3D frames in place.
 */
#include "ds3d_hip.h"

#include <hip/hip_runtime.h>
#include <stddef.h>

static guint64 g_hits;

extern "C" guint64 gst_nvds3d_hip_hits(void)
{
    return g_hits;
}

extern "C" gboolean gst_nvds3d_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

__global__ void ds3d_scale_kernel(float *xyz, unsigned n, float scale)
{
    unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n)
        xyz[i] *= scale;
}

__global__ void ds3d_scale_strided_kernel(float *points, unsigned long long n, unsigned stride,
                                          float scale)
{
    unsigned long long i = (unsigned long long)blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n) {
        float *p = points + i * stride;
        p[0] *= scale;
        p[1] *= scale;
        p[2] *= scale;
    }
}

extern "C" gboolean gst_nvds3d_hip_scale_device(float *points, size_t npoints, guint stride,
                                                float scale, gint dev_id)
{
    const unsigned long long n = npoints;
    dim3 block(256);
    dim3 grid((unsigned)((n + 255u) / 256u));
    if (hipSetDevice(dev_id) != hipSuccess)
        return FALSE;
    ds3d_scale_strided_kernel<<<grid, block>>>(points, n, stride, scale);
    if (hipGetLastError() != hipSuccess || hipStreamSynchronize(nullptr) != hipSuccess)
        return FALSE;
    g_hits++;
    return TRUE;
}

extern "C" gboolean gst_nvds3d_hip_scale(float *xyz, size_t npoints, float scale, guint gpu_id)
{
    float *dev = NULL;
    size_t n, bytes;
    unsigned n_u;
    dim3 block(256);
    dim3 grid;
    if (!xyz || npoints == 0)
        return FALSE;
    n = npoints * 3u;
    if (n > 0xffffffffu)
        return FALSE;
    n_u = (unsigned)n;
    bytes = n * sizeof(float);
    if (hipSetDevice((int)gpu_id) != hipSuccess)
        return FALSE;
    if (hipMalloc(&dev, bytes) != hipSuccess)
        return FALSE;
    if (hipMemcpy(dev, xyz, bytes, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(dev);
        return FALSE;
    }
    grid.x = (n_u + 255u) / 256u;
    if (grid.x == 0)
        grid.x = 1;
    ds3d_scale_kernel<<<grid, block>>>(dev, n_u, scale);
    if (hipGetLastError() != hipSuccess || hipDeviceSynchronize() != hipSuccess) {
        (void)hipFree(dev);
        return FALSE;
    }
    if (hipMemcpy(xyz, dev, bytes, hipMemcpyDeviceToHost) != hipSuccess) {
        (void)hipFree(dev);
        return FALSE;
    }
    (void)hipFree(dev);
    g_hits++;
    return TRUE;
}
