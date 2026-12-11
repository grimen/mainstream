/* SPDX-License-Identifier: Apache-2.0 */
/* GPU execution errors must propagate, never fall back to a successful host blit. */
#include "nvbufsurftransform.h"
#include <stdio.h>
#include <string.h>
static int called;
int __wrap_nvbst_composite_hip(void *jobs, unsigned count, int gpu, void *stream)
{
    (void)jobs;
    (void)count;
    (void)gpu;
    (void)stream;
    ++called;
    return -1;
}
int main(void)
{
    NvBufSurfaceCreateParams p = {.width = 8,
                                  .height = 8,
                                  .colorFormat = NVBUF_COLOR_FORMAT_RGBA,
                                  .layout = NVBUF_LAYOUT_PITCH,
                                  .memType = NVBUF_MEM_SYSTEM};
    NvBufSurface *s = NULL, *d = NULL;
    if (NvBufSurfaceCreate(&s, 2, &p) || NvBufSurfaceCreate(&d, 1, &p))
        return 1;
    s->numFilled = 2; /* created surfaces start empty (nvbufsurface.h) */
    d->numFilled = 1;
    memset(d->surfaceList[0].dataPtr, 0xA5, d->surfaceList[0].dataSize);
    NvBufSurfTransformRect r[2] = {{.width = 8, .height = 8}, {.width = 8, .height = 8}};
    NvBufSurfTransformCompositeParams c = {.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE,
                                           .input_buf_count = 2,
                                           .src_comp_rect = r,
                                           .dst_comp_rect = r};
    NvBufSurfTransformConfigParams cfg = {.compute_mode = NvBufSurfTransformCompute_GPU};
    NvBufSurfTransformSetSessionParams(&cfg);
    NvBufSurfTransformSyncObj_t sync = NULL;
    if (NvBufSurfTransformCompositeAsync(s, d, &c, &sync) !=
            NvBufSurfTransformError_Execution_Error ||
        called != 1 || sync != NULL)
        return 2;
    const unsigned char *out = d->surfaceList[0].dataPtr;
    for (unsigned i = 0; i < d->surfaceList[0].dataSize; ++i)
        if (out[i] != 0xA5)
            return 3;
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
    puts("composite execution failure: PASS");
    return 0;
}
