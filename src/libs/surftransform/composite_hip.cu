/* SPDX-License-Identifier: Apache-2.0 */
#include <hip/hip_runtime.h>
#include "composite_pixel.h"
#include <stdlib.h>

__global__ static void composite_kernel(CompositeJob job)
{
    unsigned x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x < job.dr.width && y < job.dr.height)
        cp_pixel(&job, x, y);
}
/* Stage host planes once, before launching any blits. All work and copy-back
 * uses the caller's stream; synchronous and current completed-syncobj wrappers
 * only return after that stream is complete. No failed GPU work falls back. */
static int prepare(CompositeImage *image, int gpu, hipStream_t stream, void **owned)
{
    int planes = cp_nv12(image->format) ? 2 : 1;
    for (int p = 0; p < planes; ++p) {
        if (image->device) {
            /* ROCm may report ordinal zero for external-memory mappings on
             * HawkPoint. Registered VA imports were bound to the surface's
             * gpuId at allocation; ordinary HIP pointers must match here. */
            hipPointerAttribute_t attr;
            if (hipPointerGetAttributes(&attr, image->plane[p]) != hipSuccess ||
                (!attr.isManaged &&
                 (attr.type != hipMemoryTypeDevice || (image->device == 1 && attr.device != gpu))))
                return -1;
        }
        else {
            if (hipMalloc(&owned[p], image->bytes[p]) != hipSuccess ||
                hipMemcpyAsync(owned[p], image->plane[p], image->bytes[p], hipMemcpyHostToDevice,
                               stream) != hipSuccess)
                return -1;
            image->plane[p] = (unsigned char *)owned[p];
        }
    }
    return 0;
}
int nvbst_composite_hip(CompositeJob *jobs, unsigned n, int gpu, void *stream)
{
    int previous, result = -1;
    if (hipGetDevice(&previous) != hipSuccess)
        return -1;
    if (hipSetDevice(gpu) != hipSuccess) {
        (void)hipSetDevice(previous);
        return -1;
    }
    hipStream_t st = (hipStream_t)stream;
    hipDevice_t stream_device;
    if (st && (hipStreamGetDevice(st, &stream_device) != hipSuccess || stream_device != gpu)) {
        (void)hipSetDevice(previous);
        return -1;
    }
    CompositeImage original = jobs[0].dst, output = original;
    void **owned = (void **)calloc((size_t)n * 2 + 4, sizeof(void *));
    if (!owned) {
        (void)hipSetDevice(previous);
        return -1;
    }
    if (prepare(&output, gpu, st, owned + (size_t)2 * n) != 0)
        goto done;
    for (unsigned i = 0; i < n; ++i) {
        if (prepare(&jobs[i].src, gpu, st, owned + (size_t)2 * i) != 0)
            goto done;
        jobs[i].dst = output;
    }
    if (cp_nv12(output.format))
        for (unsigned i = 0; i < n; ++i)
            if (jobs[i].blend && jobs[i].alpha < 1.0f && !jobs[i].has_color_bg) {
                for (int p = 0; p < 2; ++p)
                    if (hipMalloc(&owned[(size_t)2 * n + 2 + p], output.bytes[p]) != hipSuccess)
                        goto done;
                break;
            }
    /* Successful HIP calls need not clear a preceding caller error (for
     * example an invalid device request). Attribute only our launch errors
     * to this operation; every earlier API result above was checked directly. */
    (void)hipGetLastError();
    for (unsigned i = 0; i < n; ++i) {
        if (owned[(size_t)2 * n + 2] && jobs[i].blend && jobs[i].alpha < 1.0f &&
            !jobs[i].has_color_bg) {
            jobs[i].background = output;
            for (int p = 0; p < 2; ++p) {
                jobs[i].background.plane[p] = (unsigned char *)owned[(size_t)2 * n + 2 + p];
                if (hipMemcpyAsync(jobs[i].background.plane[p], output.plane[p], output.bytes[p],
                                   hipMemcpyDeviceToDevice, st) != hipSuccess)
                    goto done;
            }
        }
        dim3 block(16, 16), grid((jobs[i].dr.width + 15) / 16, (jobs[i].dr.height + 15) / 16);
        hipLaunchKernelGGL(composite_kernel, grid, block, 0, st, jobs[i]);
        if (hipGetLastError() != hipSuccess)
            goto done;
    }
    if (!original.device)
        for (int p = 0; p < (cp_nv12(original.format) ? 2 : 1); ++p)
            if (hipMemcpyAsync(original.plane[p], output.plane[p], original.bytes[p],
                               hipMemcpyDeviceToHost, st) != hipSuccess)
                goto done;
    if (hipStreamSynchronize(st) != hipSuccess)
        goto done;
    result = 0;
done:
    /* Even an enqueue failure can leave earlier copies in flight. */
    if (hipStreamSynchronize(st) != hipSuccess)
        result = -1;
    for (size_t i = 0; i < (size_t)n * 2 + 4; ++i)
        if (owned[i] && hipFree(owned[i]) != hipSuccess)
            result = -1;
    free(owned);
    if (hipSetDevice(previous) != hipSuccess)
        result = -1;
    return result;
}
