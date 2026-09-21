/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <hip/hip_runtime.h>

__global__ void nvinfer_test_plugin_scale_kernel(float *x, int n, float s)
{
    int i = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    if (i < n)
        x[i] = x[i] * s;
}

extern "C" int nvinfer_test_plugin_hip_enqueue(float *dev, int n, float scale, void *stream)
{
    if (!dev || n <= 0)
        return -1;
    int threads = 256;
    int blocks = (n + threads - 1) / threads;
    if (blocks < 1)
        blocks = 1;
    hipStream_t st = (hipStream_t)stream;
    hipLaunchKernelGGL(nvinfer_test_plugin_scale_kernel, dim3((unsigned)blocks),
                       dim3((unsigned)threads), 0, st, dev, n, scale);
    if (st)
        return hipStreamSynchronize(st) == hipSuccess ? 0 : -1;
    return hipDeviceSynchronize() == hipSuccess ? 0 : -1;
}

extern "C" int nvinfer_test_plugin_hip_present(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return 0;
    return 1;
}
