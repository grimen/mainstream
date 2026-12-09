/* SPDX-License-Identifier: Apache-2.0 */
/* Bounded ordering fixture, independent of production kernels and image code. */
#include <hip/hip_runtime.h>

__global__ static void held_work(int *release, unsigned long long limit)
{
    const unsigned long long started = (unsigned long long)wall_clock64();
    while (atomicAdd(release, 0) == 0 && (unsigned long long)wall_clock64() - started < limit)
        __builtin_amdgcn_s_sleep(1);
}
__global__ static void release_work(int *release)
{
    atomicExch(release, 1);
}
extern "C" int stream_wait_hold(int *release, unsigned long long limit, void *stream)
{
    (void)hipGetLastError();
    hipLaunchKernelGGL(held_work, dim3(1), dim3(1), 0, (hipStream_t)stream, release, limit);
    return (int)hipGetLastError();
}
extern "C" int stream_wait_release(int *release, void *stream)
{
    (void)hipGetLastError();
    hipLaunchKernelGGL(release_work, dim3(1), dim3(1), 0, (hipStream_t)stream, release);
    return (int)hipGetLastError();
}
