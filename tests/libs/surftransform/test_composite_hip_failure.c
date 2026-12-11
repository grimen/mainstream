/* SPDX-License-Identifier: Apache-2.0 */
/* Real-HIP fault injection: a failed allocation/copy/sync cannot become a
 * successful CPU fallback and every temporary allocation must be released. */
#include "nvbufsurftransform.h"
#include <hip/hip_runtime_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x);                                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
static int kind, nth, calls, live;
hipError_t __real_hipMalloc(void **ptr, size_t size);
hipError_t __real_hipFree(void *ptr);
hipError_t __real_hipMemcpyAsync(void *dst, const void *src, size_t size, hipMemcpyKind type,
                                 hipStream_t stream);
hipError_t __real_hipStreamSynchronize(hipStream_t stream);
hipError_t __wrap_hipMalloc(void **ptr, size_t size)
{
    if (kind == 1 && ++calls == nth)
        return hipErrorOutOfMemory;
    hipError_t e = __real_hipMalloc(ptr, size);
    if (e == hipSuccess)
        ++live;
    return e;
}
hipError_t __wrap_hipFree(void *ptr)
{
    hipError_t e = __real_hipFree(ptr);
    if (ptr && e == hipSuccess)
        --live;
    return e;
}
hipError_t __wrap_hipMemcpyAsync(void *dst, const void *src, size_t size, hipMemcpyKind type,
                                 hipStream_t stream)
{
    if (kind == 2 && ++calls == nth)
        return hipErrorInvalidValue;
    return __real_hipMemcpyAsync(dst, src, size, type, stream);
}
hipError_t __wrap_hipStreamSynchronize(hipStream_t stream)
{
    hipError_t e = __real_hipStreamSynchronize(stream);
    if (kind == 3 && ++calls == nth)
        return hipErrorUnknown;
    return e;
}
int main(void)
{
    int devices = 0;
    CHECK(hipGetDeviceCount(&devices) == hipSuccess && devices > 0);
    for (int gpu = 0; gpu < devices; ++gpu) {
        CHECK(hipSetDevice(gpu) == hipSuccess);
        hipStream_t st;
        CHECK(hipStreamCreateWithFlags(&st, hipStreamNonBlocking) == hipSuccess);
        NvBufSurfTransformConfigParams cfg = {.compute_mode = NvBufSurfTransformCompute_GPU,
                                              .gpu_id = gpu,
                                              .cuda_stream = (cudaStream_t)st};
        CHECK(NvBufSurfTransformSetSessionParams(&cfg) == 0);
        NvBufSurfaceCreateParams p = {.width = 16,
                                      .height = 16,
                                      .colorFormat = NVBUF_COLOR_FORMAT_NV12,
                                      .layout = NVBUF_LAYOUT_PITCH,
                                      .memType = NVBUF_MEM_SYSTEM};
        NvBufSurface *s = NULL, *d = NULL, *multi_src = NULL;
        CHECK(NvBufSurfaceCreate(&s, 2, &p) == 0 && NvBufSurfaceCreate(&d, 1, &p) == 0 &&
              NvBufSurfaceCreate(&multi_src, 1, &p) == 0);
        s->numFilled = 2; /* created surfaces start empty (nvbufsurface.h) */
        d->numFilled = multi_src->numFilled = 1;
        NvBufSurfTransformRect r[2] = {{.width = 16, .height = 16}, {.width = 16, .height = 16}};
        NvBufSurfTransformCompositeParams c = {.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE,
                                               .input_buf_count = 2,
                                               .src_comp_rect = r,
                                               .dst_comp_rect = r};
        NvBufSurface *multi_input[] = {multi_src};
        float half = 0.5f;
        NvBufSurfTransformCompositeBlendParamsEx m = {0};
        m.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND;
        m.params.input_buf_count = 1;
        m.src_comp_rect = r;
        m.dst_comp_rect = r;
        m.alpha = &half;
        int tested = 0;
        for (int mode = 0; mode < 2; ++mode)
            for (kind = 1; kind <= 3; ++kind)
                for (nth = 1; nth < 64; ++nth) {
                    calls = 0;
                    memset(d->surfaceList[0].dataPtr, 0xA5, d->surfaceList[0].dataSize);
                    NvBufSurfTransformSyncObj_t sync = NULL;
                    NvBufSurfTransform_Error e =
                        mode ? NvBufSurfTransformMultiInputBufCompositeBlendAsync(multi_input, d,
                                                                                  &m, &sync)
                             : NvBufSurfTransformCompositeAsync(s, d, &c, &sync);
                    CHECK(live == 0);
                    if (calls < nth) {
                        CHECK(e == 0 && sync != NULL);
                        CHECK(NvBufSurfTransformSyncObjDestroy(&sync) == 0);
                        break;
                    }
                    CHECK(e == NvBufSurfTransformError_Execution_Error && sync == NULL);
                    ++tested;
                }
        kind = 0;
        /* Invalid devices and streams belonging to another device must fail
         * before allocation or output writes, and preserve caller selection. */
        int before = -1, after = -1;
        CHECK(hipGetDevice(&before) == hipSuccess);
        cfg.gpu_id = devices;
        CHECK(NvBufSurfTransformSetSessionParams(&cfg) == 0);
        CHECK(NvBufSurfTransformComposite(s, d, &c) == NvBufSurfTransformError_Execution_Error);
        CHECK(hipGetDevice(&after) == hipSuccess && after == before);
        if (devices > 1) {
            cfg.gpu_id = (gpu + 1) % devices;
            CHECK(NvBufSurfTransformSetSessionParams(&cfg) == 0);
            CHECK(NvBufSurfTransformComposite(s, d, &c) == NvBufSurfTransformError_Execution_Error);
            CHECK(hipGetDevice(&after) == hipSuccess && after == before);
        }
        CHECK(live == 0);
        CHECK(NvBufSurfaceDestroy(s) == 0 && NvBufSurfaceDestroy(d) == 0 &&
              NvBufSurfaceDestroy(multi_src) == 0);
        CHECK(hipStreamDestroy(st) == hipSuccess);
        printf("device %d: %d allocation/copy/sync faults propagated without leaks\n", gpu, tested);
    }
    return 0;
}
