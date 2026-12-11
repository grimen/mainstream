/* SPDX-License-Identifier: Apache-2.0 */
/* Frozen nvbufsurftransform.h contract: separate batch-one inputs are scaled,
 * stitched and optionally blended into one output in input order. */
#include "nvbufsurftransform.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef MULTI_TEST_HIP
#include <hip/hip_runtime_api.h>
#endif

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                                   \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static NvBufSurface *make_fmt(unsigned w, unsigned h, NvBufSurfaceColorFormat fmt)
{
    NvBufSurfaceCreateParams p = {.width = w,
                                  .height = h,
                                  .colorFormat = fmt,
                                  .layout = NVBUF_LAYOUT_PITCH,
                                  .memType = NVBUF_MEM_SYSTEM};
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0);
    if (s)
        s->numFilled = 1; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}
static NvBufSurface *make(unsigned w, unsigned h)
{
    return make_fmt(w, h, NVBUF_COLOR_FORMAT_RGBA);
}
static unsigned char *px(NvBufSurface *s, unsigned x, unsigned y)
{
    NvBufSurfaceParams *p = &s->surfaceList[0];
    return (unsigned char *)p->dataPtr + p->planeParams.offset[0] + y * p->planeParams.pitch[0] +
           4 * x;
}
static void fill(NvBufSurface *s, unsigned char r, unsigned char g, unsigned char b)
{
    for (unsigned y = 0; y < s->surfaceList[0].height; ++y)
        for (unsigned x = 0; x < s->surfaceList[0].width; ++x) {
            unsigned char *p = px(s, x, y);
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = 255;
        }
}
static NvBufSurfTransformRect rect(unsigned l, unsigned t, unsigned w, unsigned h)
{
    return (NvBufSurfTransformRect){.left = l, .top = t, .width = w, .height = h};
}
#ifdef MULTI_TEST_HIP
static NvBufSurface device_view(NvBufSurface *host, int gpu)
{
    NvBufSurface s = *host;
    s.surfaceList = calloc(1, sizeof(*s.surfaceList));
    CHECK(s.surfaceList);
    s.surfaceList[0] = host->surfaceList[0];
    memset(&s.surfaceList[0].mappedAddr, 0, sizeof(s.surfaceList[0].mappedAddr));
    s.memType = NVBUF_MEM_CUDA_DEVICE;
    s.gpuId = (unsigned)gpu;
    CHECK(hipMalloc(&s.surfaceList[0].dataPtr, s.surfaceList[0].dataSize) == hipSuccess);
    CHECK(hipMemcpy(s.surfaceList[0].dataPtr, host->surfaceList[0].dataPtr,
                    s.surfaceList[0].dataSize, hipMemcpyHostToDevice) == hipSuccess);
    return s;
}
static void release_view(NvBufSurface *view, NvBufSurface *host, int copy_back)
{
    if (copy_back)
        CHECK(hipMemcpy(host->surfaceList[0].dataPtr, view->surfaceList[0].dataPtr,
                        view->surfaceList[0].dataSize, hipMemcpyDeviceToHost) == hipSuccess);
    CHECK(hipFree(view->surfaceList[0].dataPtr) == hipSuccess);
    free(view->surfaceList);
}
#endif

static void exercise(int gpu)
{
    NvBufSurface *s[3] = {make(4, 4), make(2, 2), make(2, 2)}, *d = make(4, 4);
    fill(s[0], 100, 0, 0);
    fill(s[1], 0, 0, 200);
    fill(s[2], 0, 80, 0);
    fill(d, 10, 10, 10);
    NvBufSurfTransformRect sr[3] = {rect(0, 0, 4, 4), rect(0, 0, 2, 2), rect(0, 0, 2, 2)};
    NvBufSurfTransformRect dr[3] = {rect(0, 0, 4, 4), rect(1, 1, 2, 2), rect(2, 0, 2, 2)};
    NvBufSurfTransform_Inter filters[3] = {NvBufSurfTransformInter_Nearest,
                                           NvBufSurfTransformInter_Nearest,
                                           NvBufSurfTransformInter_Nearest};
    float alpha[3] = {1.0f, 0.5f, 0.25f};
    uint32_t blend[3] = {0, 1, 0};
    NvBufSurfTransformCompositeBlendParamsEx p = {0};
    p.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND;
    p.params.input_buf_count = 3;
    p.params.perform_blending = blend;
    p.src_comp_rect = sr;
    p.dst_comp_rect = dr;
    p.composite_blend_filter = filters;
    p.alpha = alpha;
    NvBufSurface *in[3] = {s[0], s[1], s[2]};
#ifdef MULTI_TEST_HIP
    NvBufSurface views[4];
    NvBufSurface *gpu_in[3];
    if (gpu >= 0) {
        for (int i = 0; i < 3; ++i) {
            views[i] = device_view(s[i], gpu);
            gpu_in[i] = &views[i];
        }
        views[3] = device_view(d, gpu);
        for (int i = 0; i < 3; ++i)
            in[i] = gpu_in[i];
    }
#else
    (void)gpu;
#endif
    NvBufSurfTransformSyncObj_t sync = NULL;
#ifdef MULTI_TEST_HIP
    NvBufSurface *out = gpu >= 0 ? &views[3] : d;
#else
    NvBufSurface *out = d;
#endif
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlendAsync(in, out, &p, &sync) == 0);
    CHECK(sync != NULL);
    CHECK(NvBufSurfTransformSyncObjWait(sync, UINT32_MAX) == 0);
    CHECK(NvBufSurfTransformSyncObjDestroy(&sync) == 0 && sync == NULL);
#ifdef MULTI_TEST_HIP
    if (gpu >= 0) {
        release_view(&views[3], d, 1);
        for (int i = 0; i < 3; ++i)
            release_view(&views[i], s[i], 0);
    }
#endif
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) {
            unsigned char *v = px(d, x, y);
            if (x >= 2 && y < 2)
                CHECK(v[0] == 0 && v[1] == 80 && v[2] == 0);
            else if (x >= 1 && x < 3 && y >= 1 && y < 3)
                CHECK(v[0] == 50 && v[1] == 0 && v[2] == 100);
            else
                CHECK(v[0] == 100 && v[1] == 0 && v[2] == 0);
        }
    for (int i = 0; i < 3; ++i)
        NvBufSurfaceDestroy(s[i]);
    NvBufSurfaceDestroy(d);
}

static void invalid(void)
{
    NvBufSurface *s = make(2, 2), *d = make(4, 4), *in[1] = {s};
    fill(d, 17, 18, 19);
    NvBufSurfTransformRect sr = rect(0, 0, 2, 2), dr = rect(0, 0, 4, 4);
    NvBufSurfTransformCompositeBlendParamsEx p = {0};
    p.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
    p.params.input_buf_count = 1;
    p.src_comp_rect = &sr;
    p.dst_comp_rect = &dr;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(NULL, d, &p) ==
          NvBufSurfTransformError_Invalid_Params);
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, NULL) ==
          NvBufSurfTransformError_Invalid_Params);
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) == 0);
    fill(d, 17, 18, 19);
    dr.left = 1;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) ==
          NvBufSurfTransformError_ROI_Error);
    dr.left = 0;
    p.params.input_buf_count = 0;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) ==
          NvBufSurfTransformError_Invalid_Params);
    p.params.input_buf_count = 1;
    p.params.composite_blend_flag = 0x8000;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) ==
          NvBufSurfTransformError_Unsupported);
    p.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND;
    float alpha = NAN;
    p.alpha = &alpha;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) ==
          NvBufSurfTransformError_Invalid_Params);
    alpha = 1.2f;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) ==
          NvBufSurfTransformError_Invalid_Params);
    /* The alpha pointer is inactive when BLEND is not requested. */
    p.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
    alpha = NAN;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) == 0);
    fill(d, 17, 18, 19);
    /* A bad later input must not allow the first blit to change the output. */
    NvBufSurface *s2 = make(2, 2), *two[2] = {s, s2};
    NvBufSurfTransformRect src_rects[2] = {sr, rect(1, 0, 2, 2)};
    NvBufSurfTransformRect dst_rects[2] = {dr, dr};
    p.params.input_buf_count = 2;
    p.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
    p.src_comp_rect = src_rects;
    p.dst_comp_rect = dst_rects;
    p.alpha = NULL;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(two, d, &p) ==
          NvBufSurfTransformError_ROI_Error);
    CHECK(px(d, 3, 3)[0] == 17 && px(d, 3, 3)[1] == 18 && px(d, 3, 3)[2] == 19);
    CHECK(px(d, 0, 0)[0] == 17 && px(d, 0, 0)[1] == 18 && px(d, 0, 0)[2] == 19);
    NvBufSurfaceDestroy(s2);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
}
static void filters_and_background(void)
{
    NvBufSurface *s = make(2, 2), *d = make(4, 4), *in[1] = {s};
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 2; ++x) {
            unsigned char *v = px(s, x, y);
            v[0] = x ? 100 : 0;
            v[1] = v[2] = 0;
            v[3] = 255;
        }
    fill(d, 0, 0, 0);
    NvBufSurfTransformRect sr = rect(0, 0, 2, 2), dr = rect(0, 0, 4, 4);
    NvBufSurfTransform_Inter filter = NvBufSurfTransformInter_Bilinear;
    NvBufSurfTransformCompositeBlendParamsEx p = {0};
    p.params.composite_blend_flag =
        NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
    p.params.input_buf_count = 1;
    p.src_comp_rect = &sr;
    p.dst_comp_rect = &dr;
    p.composite_blend_filter = &filter;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) == 0);
    CHECK(px(d, 1, 0)[0] == 25 && px(d, 2, 0)[0] == 75);
    /* With a static background the preexisting destination is not the blend base. */
    fill(s, 100, 0, 0);
    fill(d, 0, 0, 255);
    NvBufSurfTransform_ColorParams bg = {.red = 0, .green = 1, .blue = 0, .alpha = 1};
    float alpha = 0.5f;
    p.params.composite_blend_flag |= NVBUFSURF_TRANSFORM_BLEND;
    p.params.color_bg = &bg;
    p.alpha = &alpha;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) == 0);
    CHECK(px(d, 0, 0)[0] == 50 && px(d, 0, 0)[1] == 128 && px(d, 0, 0)[2] == 0);
    p.params.color_bg = NULL;
    alpha = 0.0f;
    fill(d, 0, 0, 255);
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) == 0);
    CHECK(px(d, 0, 0)[0] == 0 && px(d, 0, 0)[1] == 0 && px(d, 0, 0)[2] == 255);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
}
static void nv12_blend(void)
{
    NvBufSurface *s = make(2, 2), *d = make_fmt(2, 2, NVBUF_COLOR_FORMAT_NV12), *in[1] = {s};
    fill(s, 0, 0, 0);
    px(s, 0, 0)[0] = 255;
    NvBufSurfaceParams *dp = &d->surfaceList[0];
    unsigned char *base = dp->dataPtr;
    memset(base, 16, dp->planeParams.psize[0]);
    base[dp->planeParams.offset[1]] = 128;
    base[dp->planeParams.offset[1] + 1] = 128;
    NvBufSurfTransformRect r = rect(0, 0, 2, 2);
    float alpha = 0.5f;
    NvBufSurfTransformCompositeBlendParamsEx p = {0};
    p.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND;
    p.params.input_buf_count = 1;
    p.src_comp_rect = &r;
    p.dst_comp_rect = &r;
    p.alpha = &alpha;
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(in, d, &p) == 0);
    CHECK(abs((int)base[0] - 49) <= 2);
    CHECK(abs((int)base[1] - 16) <= 2 && abs((int)base[dp->planeParams.pitch[0]] - 16) <= 2);
    CHECK(abs((int)base[dp->planeParams.offset[1]] - 123) <= 2);
    CHECK(abs((int)base[dp->planeParams.offset[1] + 1] - 142) <= 2);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
}
int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--gpu") == 0) {
#ifdef MULTI_TEST_HIP
        int gpu;
        int n = 0;
        CHECK(hipGetDeviceCount(&n) == hipSuccess && n > 0);
        for (gpu = 0; gpu < n; ++gpu) {
            CHECK(hipSetDevice(gpu) == hipSuccess);
            hipDeviceProp_t prop;
            CHECK(hipGetDeviceProperties(&prop, gpu) == hipSuccess);
            printf("multi composite device %d: %s (%s)\n", gpu, prop.name, prop.gcnArchName);
            hipStream_t stream;
            CHECK(hipStreamCreateWithFlags(&stream, hipStreamNonBlocking) == hipSuccess);
            NvBufSurfTransformConfigParams cfg = {.compute_mode = NvBufSurfTransformCompute_GPU,
                                                  .gpu_id = gpu,
                                                  .cuda_stream = (cudaStream_t)stream};
            CHECK(NvBufSurfTransformSetSessionParams(&cfg) == 0);
            exercise(gpu);
            filters_and_background();
            nv12_blend();
            CHECK(hipStreamDestroy(stream) == hipSuccess);
        }
#else
        CHECK(!"HIP build required");
#endif
    }
    else {
        invalid();
        exercise(-1);
        filters_and_background();
        nv12_blend();
    }
    puts("multi composite contract: PASS");
    return 0;
}
