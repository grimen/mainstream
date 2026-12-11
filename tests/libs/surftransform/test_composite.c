/* SPDX-License-Identifier: Apache-2.0 */
/* Contract: frozen nvbufsurftransform.h: batch scale/stitch, source/destination
 * rectangles, interpolation enum, GPU session/stream, and documented errors.
 * Expected pixels below are hand-derived; no implementation helpers are used.
 * --gpu requires real HIP allocations on every visible GPU; never skips. */
#include "nvbufsurftransform.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef COMPOSITE_TEST_HIP
#include <hip/hip_runtime_api.h>
#endif

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                                   \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static NvBufSurface *make(unsigned w, unsigned h, NvBufSurfaceColorFormat f, unsigned n)
{
    NvBufSurfaceCreateParams p = {.width = w,
                                  .height = h,
                                  .colorFormat = f,
                                  .layout = NVBUF_LAYOUT_PITCH,
                                  .memType = NVBUF_MEM_SYSTEM};
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, n, &p) == 0);
    if (s)
        s->numFilled = n; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}
static unsigned char *pixel(NvBufSurface *s, unsigned i, unsigned x, unsigned y)
{
    NvBufSurfaceParams *p = &s->surfaceList[i];
    return (unsigned char *)p->dataPtr + p->planeParams.offset[0] + y * p->planeParams.pitch[0] +
           x * p->planeParams.bytesPerPix[0];
}
static NvBufSurfTransformRect rect(unsigned x, unsigned y, unsigned w, unsigned h)
{
    return (NvBufSurfTransformRect){.left = x, .top = y, .width = w, .height = h};
}
static NvBufSurfTransformCompositeParams params(unsigned n, NvBufSurfTransformRect *sr,
                                                NvBufSurfTransformRect *dr, int f)
{
    return (NvBufSurfTransformCompositeParams){
        .composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER,
        .input_buf_count = n,
        .src_comp_rect = sr,
        .dst_comp_rect = dr,
        .composite_filter = f};
}

/* Turn allocated host descriptors into public, externally owned HIP views.
 * This deliberately does not depend on the surface allocator's HIP/VA path. */
#ifdef COMPOSITE_TEST_HIP
static int gpu = -1;
static NvBufSurfTransform_Error on_device(NvBufSurface *src, NvBufSurface *dst,
                                          NvBufSurfTransformCompositeParams *p, int async)
{
    NvBufSurface s = *src, d = *dst;
    s.surfaceList = calloc(s.batchSize, sizeof(*s.surfaceList));
    d.surfaceList = calloc(d.batchSize, sizeof(*d.surfaceList));
    CHECK(s.surfaceList && d.surfaceList);
    s.memType = d.memType = NVBUF_MEM_CUDA_DEVICE;
    s.gpuId = d.gpuId = (unsigned)gpu;
    for (unsigned i = 0; i < s.batchSize; ++i) {
        s.surfaceList[i] = src->surfaceList[i];
        memset(&s.surfaceList[i].mappedAddr, 0, sizeof(s.surfaceList[i].mappedAddr));
        CHECK(hipMalloc(&s.surfaceList[i].dataPtr, s.surfaceList[i].dataSize) == hipSuccess);
        CHECK(hipMemcpy(s.surfaceList[i].dataPtr, src->surfaceList[i].dataPtr,
                        s.surfaceList[i].dataSize, hipMemcpyHostToDevice) == hipSuccess);
    }
    for (unsigned i = 0; i < d.batchSize; ++i) {
        d.surfaceList[i] = dst->surfaceList[i];
        memset(&d.surfaceList[i].mappedAddr, 0, sizeof(d.surfaceList[i].mappedAddr));
        CHECK(hipMalloc(&d.surfaceList[i].dataPtr, d.surfaceList[i].dataSize) == hipSuccess);
        CHECK(hipMemcpy(d.surfaceList[i].dataPtr, dst->surfaceList[i].dataPtr,
                        d.surfaceList[i].dataSize, hipMemcpyHostToDevice) == hipSuccess);
    }
    NvBufSurfTransformSyncObj_t sync = NULL;
    NvBufSurfTransform_Error e = async ? NvBufSurfTransformCompositeAsync(&s, &d, p, &sync)
                                       : NvBufSurfTransformComposite(&s, &d, p);
    if (async && e == 0) {
        CHECK(sync != NULL);
        CHECK(NvBufSurfTransformSyncObjWait(sync, UINT32_MAX) == 0);
        CHECK(NvBufSurfTransformSyncObjDestroy(&sync) == 0 && sync == NULL);
    }
    for (unsigned i = 0; i < d.batchSize; ++i) {
        CHECK(hipMemcpy(dst->surfaceList[i].dataPtr, d.surfaceList[i].dataPtr,
                        d.surfaceList[i].dataSize, hipMemcpyDeviceToHost) == hipSuccess);
        CHECK(hipFree(d.surfaceList[i].dataPtr) == hipSuccess);
    }
    for (unsigned i = 0; i < s.batchSize; ++i)
        CHECK(hipFree(s.surfaceList[i].dataPtr) == hipSuccess);
    free(s.surfaceList);
    free(d.surfaceList);
    return e;
}
#endif
static NvBufSurfTransform_Error run(NvBufSurface *s, NvBufSurface *d,
                                    NvBufSurfTransformCompositeParams *p)
{
#ifdef COMPOSITE_TEST_HIP
    if (gpu >= 0)
        return on_device(s, d, p, 1);
#endif
    return NvBufSurfTransformComposite(s, d, p);
}

static void stitching(void)
{
    NvBufSurface *s = make(4, 4, NVBUF_COLOR_FORMAT_RGBA, 3);
    NvBufSurface *d = make(8, 6, NVBUF_COLOR_FORMAT_BGRA, 2);
    /* Only two active inputs; untouched allocation slots must not be consumed. */
    s->numFilled = 2;
    for (unsigned i = 0; i < 2; ++i)
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < 4; ++x) {
                unsigned char *v = pixel(s, i, x, y);
                v[0] = (unsigned char)(20 + 40 * i + x);
                v[1] = (unsigned char)(70 + y);
                v[2] = 90;
                v[3] = 123;
            }
    memset(d->surfaceList[0].dataPtr, 0xA5, d->surfaceList[0].dataSize);
    memset(d->surfaceList[1].dataPtr, 0xA5, d->surfaceList[1].dataSize);
    NvBufSurfTransformRect sr[] = {rect(1, 1, 2, 2), rect(0, 0, 4, 4)};
    NvBufSurfTransformRect dr[] = {rect(1, 1, 4, 4), rect(3, 2, 4, 4)};
    NvBufSurfTransformCompositeParams p = params(2, sr, dr, NvBufSurfTransformInter_Nearest);
    CHECK(run(s, d, &p) == 0);
    for (unsigned y = 0; y < 6; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            unsigned char *v = pixel(d, 0, x, y);
            if (x >= 3 && x < 7 && y >= 2) {
                CHECK(v[0] == 90 && v[1] == 70 + y - 2 && v[2] == 60 + x - 3 && v[3] == 123);
            }
            else if (x >= 1 && x < 5 && y >= 1 && y < 5) {
                CHECK(v[0] == 90 && v[1] == 71 + (y - 1) / 2 && v[2] == 21 + (x - 1) / 2 &&
                      v[3] == 123);
            }
            else
                CHECK(v[0] == 0xA5 && v[1] == 0xA5 && v[2] == 0xA5 && v[3] == 0xA5);
        }
    unsigned char *base = d->surfaceList[1].dataPtr;
    for (unsigned i = 0; i < d->surfaceList[1].dataSize; ++i)
        CHECK(base[i] == 0xA5);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
}
static void filtering(void)
{
    NvBufSurface *s = make(4, 2, NVBUF_COLOR_FORMAT_RGBA, 1),
                 *d = make(4, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 4; ++x) {
            unsigned char *v = pixel(s, 0, x, y);
            v[0] = v[1] = v[2] = (x == 1 ? 40 : x == 2 ? 120 : 250);
            v[3] = (x == 1 ? 20 : x == 2 ? 100 : 255);
        }
    NvBufSurfTransformRect sr = rect(1, 0, 2, 2), dr = rect(0, 0, 4, 2);
    NvBufSurfTransformCompositeParams p = params(1, &sr, &dr, NvBufSurfTransformInter_Bilinear);
    CHECK(run(s, d, &p) == 0);
    const unsigned char rgb[] = {40, 60, 100, 120}, alpha[] = {20, 40, 80, 100};
    for (unsigned x = 0; x < 4; ++x) {
        CHECK(pixel(d, 0, x, 0)[0] == rgb[x]);
        CHECK(pixel(d, 0, x, 0)[3] == alpha[x]);
    }
    /* Every supported filter preserves a constant, including alpha and edges. */
    memset(s->surfaceList[0].dataPtr, 77, s->surfaceList[0].dataSize);
    for (int f = 0; f <= NvBufSurfTransformInter_Default; ++f) {
        p.composite_filter = f;
        CHECK(run(s, d, &p) == 0);
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < 4; ++x)
                for (unsigned c = 0; c < 4; ++c)
                    CHECK(abs((int)pixel(d, 0, x, y)[c] - 77) <= 1);
    }
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
    s = make(4, 4, NVBUF_COLOR_FORMAT_GRAY8, 1);
    d = make(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            *pixel(s, 0, x, y) = x * 20 + y * 40;
    sr = rect(0, 0, 4, 4);
    dr = rect(0, 0, 2, 2);
    p = params(1, &sr, &dr, NvBufSurfTransformInter_Algo2);
    CHECK(run(s, d, &p) == 0);
    CHECK(*pixel(d, 0, 0, 0) == 30 && *pixel(d, 0, 1, 0) == 70 && *pixel(d, 0, 0, 1) == 110);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
    s = make(4, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    d = make(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    *pixel(s, 0, 1, 0) = *pixel(s, 0, 1, 1) = 64;
    sr = rect(0, 0, 4, 2);
    dr = rect(0, 0, 2, 2);
    p = params(1, &sr, &dr, NvBufSurfTransformInter_Algo1);
    CHECK(run(s, d, &p) == 0);
    CHECK(*pixel(d, 0, 0, 0) == 36 && *pixel(d, 0, 1, 0) == 0);
    p.composite_filter = NvBufSurfTransformInter_Algo3;
    CHECK(run(s, d, &p) == 0);
    CHECK(*pixel(d, 0, 0, 0) == 39 && *pixel(d, 0, 1, 0) == 0);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
}
static void formats(void)
{
    const NvBufSurfaceColorFormat fmts[] = {
        NVBUF_COLOR_FORMAT_RGBA,     NVBUF_COLOR_FORMAT_BGRA,       NVBUF_COLOR_FORMAT_RGBx,
        NVBUF_COLOR_FORMAT_BGRx,     NVBUF_COLOR_FORMAT_RGB,        NVBUF_COLOR_FORMAT_BGR,
        NVBUF_COLOR_FORMAT_GRAY8,    NVBUF_COLOR_FORMAT_NV12,       NVBUF_COLOR_FORMAT_NV12_ER,
        NVBUF_COLOR_FORMAT_NV12_709, NVBUF_COLOR_FORMAT_NV12_709_ER};
    for (unsigned f = 0; f < sizeof(fmts) / sizeof(fmts[0]); ++f) {
        NvBufSurface *s = make(4, 4, fmts[f], 2), *d = make(8, 4, fmts[f], 1);
        for (unsigned i = 0; i < 2; ++i)
            memset(s->surfaceList[i].dataPtr, 40 + 50 * i, s->surfaceList[i].dataSize);
        NvBufSurfTransformRect sr[] = {rect(0, 0, 4, 4), rect(0, 0, 4, 4)},
                               dr[] = {rect(0, 0, 4, 4), rect(4, 0, 4, 4)};
        NvBufSurfTransformCompositeParams p = params(2, sr, dr, 0);
        CHECK(run(s, d, &p) == 0);
        for (unsigned plane = 0; plane < d->surfaceList[0].planeParams.num_planes; ++plane) {
            NvBufSurfacePlaneParams *pp = &d->surfaceList[0].planeParams;
            unsigned char *out = (unsigned char *)d->surfaceList[0].dataPtr + pp->offset[plane];
            unsigned bytes = pp->width[plane] * pp->bytesPerPix[plane];
            for (unsigned y = 0; y < pp->height[plane]; ++y)
                for (unsigned x = 0; x < bytes; ++x) {
                    int expected = (x < bytes / 2 ? 40 : 90);
                    if ((f == 2 || f == 3) && x % 4 == 3)
                        expected = 255;
                    CHECK(out[y * pp->pitch[plane] + x] == expected);
                }
        }
        NvBufSurfaceDestroy(s);
        NvBufSurfaceDestroy(d);
    }
}
static void color_conversion(void)
{
    const NvBufSurfaceColorFormat formats[] = {NVBUF_COLOR_FORMAT_NV12, NVBUF_COLOR_FORMAT_NV12_ER,
                                               NVBUF_COLOR_FORMAT_NV12_709,
                                               NVBUF_COLOR_FORMAT_NV12_709_ER};
    /* Full red, public format names select BT.601/709 and studio/full range. */
    const unsigned char expected[][3] = {
        {81, 90, 240}, {76, 85, 255}, {63, 102, 240}, {54, 99, 255}};
    for (unsigned f = 0; f < 4; ++f) {
        NvBufSurface *s = make(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1), *d = make(4, 4, formats[f], 1);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < 4; ++x) {
                unsigned char *v = pixel(s, 0, x, y);
                v[0] = 255;
                v[1] = v[2] = 0;
                v[3] = 255;
            }
        NvBufSurfTransformRect r = rect(0, 0, 4, 4);
        NvBufSurfTransformCompositeParams p = params(1, &r, &r, 0);
        CHECK(run(s, d, &p) == 0);
        NvBufSurfacePlaneParams *pp = &d->surfaceList[0].planeParams;
        unsigned char *base = d->surfaceList[0].dataPtr;
        CHECK(abs(base[0] - expected[f][0]) <= 1);
        CHECK(abs(base[pp->offset[1]] - expected[f][1]) <= 1);
        CHECK(abs(base[pp->offset[1] + 1] - expected[f][2]) <= 1);
        memset(s->surfaceList[0].dataPtr, 0, s->surfaceList[0].dataSize);
        CHECK(run(d, s, &p) == 0);
        CHECK(pixel(s, 0, 0, 0)[0] >= 253 && pixel(s, 0, 0, 0)[1] <= 2 &&
              pixel(s, 0, 0, 0)[2] <= 2);
        NvBufSurfaceDestroy(s);
        NvBufSurfaceDestroy(d);
    }
}
static void invalid_inputs(void)
{
    NvBufSurface *s = make(4, 4, NVBUF_COLOR_FORMAT_RGBA, 2),
                 *d = make(8, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurfTransformRect sr[] = {rect(0, 0, 4, 4), rect(0, 0, 4, 4)},
                           dr[] = {rect(0, 0, 4, 4), rect(4, 0, 4, 4)};
    NvBufSurfTransformCompositeParams p = params(2, sr, dr, 0);
    memset(d->surfaceList[0].dataPtr, 0xA5, d->surfaceList[0].dataSize);
    sr[1].left = UINT32_MAX - 1;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_ROI_Error);
    sr[1] = rect(0, 0, 0, 4);
    CHECK(run(s, d, &p) == NvBufSurfTransformError_ROI_Error);
    sr[1] = rect(0, 0, 4, 4);
    dr[1].left = 7;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_ROI_Error);
    dr[1] = rect(4, 0, 4, 4);
    s->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_INVALID;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Unsupported);
    s->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    s->numFilled = 1;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Invalid_Params);
    s->numFilled = 2;
    s->surfaceList[1].planeParams.pitch[0] = 1;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Invalid_Params);
    s->surfaceList[1].planeParams.pitch[0] = s->surfaceList[0].planeParams.pitch[0];
    p.composite_filter = 99;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Invalid_Params);
    p.composite_filter = 0;
    p.input_buf_count = 0;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Invalid_Params);
    p.input_buf_count = 3;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Invalid_Params);
    p.input_buf_count = 2;
    s->surfaceList[1].planeParams.psize[0] = 1;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Invalid_Params);
    s->surfaceList[1].planeParams.psize[0] = s->surfaceList[0].planeParams.psize[0];
    s->surfaceList[1].layout = NVBUF_LAYOUT_BLOCK_LINEAR;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Unsupported);
    s->surfaceList[1].layout = NVBUF_LAYOUT_PITCH;
    p.composite_flag |= NVBUFSURF_TRANSFORM_BLEND;
    CHECK(run(s, d, &p) == NvBufSurfTransformError_Unsupported);
    unsigned char *out = d->surfaceList[0].dataPtr;
    for (unsigned i = 0; i < d->surfaceList[0].dataSize; ++i)
        CHECK(out[i] == 0xA5);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
    s = make(4, 4, NVBUF_COLOR_FORMAT_NV12, 1);
    d = make(4, 4, NVBUF_COLOR_FORMAT_NV12, 1);
    sr[0] = rect(1, 0, 2, 4);
    dr[0] = rect(0, 0, 2, 4);
    p = params(1, sr, dr, 0);
    CHECK(run(s, d, &p) == NvBufSurfTransformError_ROI_Error);
    sr[0] = rect(0, 0, 2, 4);
    dr[0] = rect(1, 0, 2, 4);
    CHECK(run(s, d, &p) == NvBufSurfTransformError_ROI_Error);
    dr[0] = sr[0];
    CHECK(NvBufSurfTransformComposite(s, s, &p) == NvBufSurfTransformError_Invalid_Params);
    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
}
#ifdef COMPOSITE_TEST_HIP
static void allocated_surfaces(void)
{
    const NvBufSurfaceMemType types[] = {NVBUF_MEM_SYSTEM, NVBUF_MEM_CUDA_DEVICE,
                                         NVBUF_MEM_CUDA_PINNED, NVBUF_MEM_CUDA_UNIFIED};
    const NvBufSurfaceColorFormat fmts[] = {NVBUF_COLOR_FORMAT_RGBA, NVBUF_COLOR_FORMAT_NV12};
    for (unsigned f = 0; f < 2; ++f)
        for (unsigned a = 0; a < 4; ++a)
            for (unsigned b = 0; b < 4; ++b) {
                NvBufSurfaceCreateParams p = {.gpuId = (unsigned)gpu,
                                              .width = 32,
                                              .height = 16,
                                              .colorFormat = fmts[f],
                                              .layout = NVBUF_LAYOUT_PITCH,
                                              .memType = types[a]};
                NvBufSurface *s = NULL, *d = NULL;
                CHECK(NvBufSurfaceCreate(&s, 2, &p) == 0);
                p.width = 64;
                p.memType = types[b];
                CHECK(NvBufSurfaceCreate(&d, 1, &p) == 0);
                s->numFilled = 2;
                d->numFilled = 1;
                CHECK(NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_WRITE) == 0);
                for (unsigned i = 0; i < 2; ++i)
                    for (unsigned k = 0; k < s->surfaceList[i].planeParams.num_planes; ++k)
                        memset(s->surfaceList[i].mappedAddr.addr[k], 40 + 50 * i,
                               s->surfaceList[i].planeParams.psize[k]);
                CHECK(NvBufSurfaceSyncForDevice(s, -1, -1) == 0);
                CHECK(NvBufSurfaceUnMap(s, -1, -1) == 0);
                CHECK(NvBufSurfaceMemSet(d, 0, -1, 0xA5) == 0);
                NvBufSurfTransformRect sr[] = {rect(0, 0, 32, 16), rect(0, 0, 32, 16)};
                NvBufSurfTransformRect dr[] = {rect(0, 0, 32, 16), rect(32, 0, 32, 16)};
                NvBufSurfTransformCompositeParams c = params(2, sr, dr, 0);
                int count = 0, after = -1;
                CHECK(hipGetDeviceCount(&count) == hipSuccess);
                int caller = (gpu + 1) % count;
                CHECK(hipSetDevice(caller) == hipSuccess);
                NvBufSurfTransform_Error e = NvBufSurfTransformComposite(s, d, &c);
                CHECK(hipGetDevice(&after) == hipSuccess && after == caller);
                CHECK(hipSetDevice(gpu) == hipSuccess);
                if (e) {
                    hipPointerAttribute_t a0 = {0};
                    hipError_t he = hipPointerGetAttributes(&a0, d->surfaceList[0].dataPtr);
                    fprintf(stderr, "dst attr error=%d type=%d device=%d managed=%d\n", he, a0.type,
                            a0.device, a0.isManaged);
                }
                if (e)
                    fprintf(stderr,
                            "allocated failure gpu=%d format=%d src_mem=%d dst_mem=%d error=%d\n",
                            gpu, fmts[f], types[a], types[b], e);
                CHECK(e == 0);
                CHECK(NvBufSurfaceMap(d, 0, -1, NVBUF_MAP_READ) == 0);
                CHECK(NvBufSurfaceSyncForCpu(d, 0, -1) == 0);
                for (unsigned k = 0; k < d->surfaceList[0].planeParams.num_planes; ++k) {
                    NvBufSurfacePlaneParams *pp = &d->surfaceList[0].planeParams;
                    const unsigned char *v = d->surfaceList[0].mappedAddr.addr[k];
                    unsigned bytes = pp->width[k] * pp->bytesPerPix[k];
                    for (unsigned y = 0; y < pp->height[k]; ++y)
                        for (unsigned x = 0; x < bytes; ++x)
                            CHECK(v[y * pp->pitch[k] + x] == (x < bytes / 2 ? 40 : 90));
                }
                CHECK(NvBufSurfaceUnMap(d, 0, -1) == 0);
                CHECK(NvBufSurfaceDestroy(s) == 0);
                CHECK(NvBufSurfaceDestroy(d) == 0);
            }
    printf("device %d: 32 allocated SYSTEM/device/pinned/managed combinations passed\n", gpu);
}
#endif
static void suite(void)
{
    invalid_inputs();
    stitching();
    filtering();
    formats();
    color_conversion();
}
int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--gpu") == 0) {
#ifdef COMPOSITE_TEST_HIP
        int n = 0;
        CHECK(hipGetDeviceCount(&n) == hipSuccess && n > 0);
        for (gpu = 0; gpu < n; ++gpu) {
            CHECK(hipSetDevice(gpu) == hipSuccess);
            hipDeviceProp_t prop;
            CHECK(hipGetDeviceProperties(&prop, gpu) == hipSuccess);
            printf("Composite device %d: %s (%s)\n", gpu, prop.name, prop.gcnArchName);
            fflush(stdout);
            hipStream_t st;
            CHECK(hipStreamCreateWithFlags(&st, hipStreamNonBlocking) == hipSuccess);
            NvBufSurfTransformConfigParams ses = {.compute_mode = NvBufSurfTransformCompute_GPU,
                                                  .gpu_id = gpu,
                                                  .cuda_stream = (cudaStream_t)st};
            CHECK(NvBufSurfTransformSetSessionParams(&ses) == 0);
            suite();
            allocated_surfaces();
            CHECK(hipStreamDestroy(st) == hipSuccess);
        }
#else
        CHECK(!"HIP build required");
#endif
    }
    else
        suite();
    puts("composite contract: PASS");
    return 0;
}
