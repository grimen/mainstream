/* SPDX-License-Identifier: Apache-2.0 */
/* Public host-memory APIs: RGBA allocation/copy, GRAY8 raw planes, 32x24, batch one. */
#include "nvbufsurface.h"
#include <assert.h>
#include <string.h>
static const char *perf_names[] = {"NvBufSurfaceCreate",  "NvBufSurfaceAllocate",
                                   "NvBufSurfaceDestroy", "NvBufSurfaceCopy",
                                   "NvBufSurface2Raw",    "Raw2NvBufSurface",
                                   "NvBufSurfaceMemSet",  "NvBufSurfaceGetMapParams"};
static const int perf_serial = 0;
struct perf_fixture {
    NvBufSurface *src, *dst, *out;
    NvBufSurfaceCreateParams params;
    NvBufSurfaceAllocateParams extended;
    NvBufSurfaceMapParams map;
    unsigned char raw[32 * 24 * 4];
    unsigned row_bytes;
    int rc;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
}
/* Position-dependent bytes: a copy with the wrong pitch, offset or plane
 * cannot reproduce them, unlike a uniform fill. */
static unsigned char pattern(unsigned x, unsigned y)
{
    return (unsigned char)(x * 7u + y * 13u + 1u);
}
static unsigned char *row(NvBufSurface *surface, unsigned y)
{
    return (unsigned char *)surface->surfaceList[0].dataPtr + y * surface->surfaceList[0].pitch;
}
/* nvbufsurface.h: a created single-plane pitch-linear host surface. */
static void check_surface(const NvBufSurface *s, NvBufSurfaceColorFormat format, unsigned row_bytes)
{
    const NvBufSurfaceParams *p = &s->surfaceList[0];
    assert(s->batchSize == 1 && s->memType == NVBUF_MEM_SYSTEM);
    assert(p->width == 32 && p->height == 24 && p->dataPtr);
    assert(p->colorFormat == format && p->layout == NVBUF_LAYOUT_PITCH);
    assert(p->pitch >= row_bytes && p->dataSize >= p->pitch * 24);
    assert(p->planeParams.num_planes == 1 && p->planeParams.width[0] == 32 &&
           p->planeParams.height[0] == 24 && p->planeParams.pitch[0] == p->pitch &&
           p->planeParams.bytesPerPix[0] == row_bytes / 32);
}
static NvBufSurface *create(NvBufSurfaceCreateParams *params)
{
    NvBufSurface *surface = NULL;
    assert(!NvBufSurfaceCreate(&surface, 1, params) && surface);
    surface->numFilled = 1;
    return surface;
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    (void)which;
    memset(f, 0, sizeof(*f));
    f->params.width = 32;
    f->params.height = 24;
    f->params.colorFormat =
        (which == 4 || which == 5) ? NVBUF_COLOR_FORMAT_GRAY8 : NVBUF_COLOR_FORMAT_RGBA;
    f->row_bytes = (which == 4 || which == 5) ? 32 : 128;
    f->params.layout = NVBUF_LAYOUT_PITCH;
    f->params.memType = NVBUF_MEM_SYSTEM;
    f->extended.params = f->params;
    f->src = create(&f->params);
    f->dst = create(&f->params);
    assert(f->src->surfaceList[0].dataPtr && f->dst->surfaceList[0].dataPtr);
    for (unsigned y = 0; y < 24; ++y)
        for (unsigned x = 0; x < f->row_bytes; ++x) {
            row(f->src, y)[x] = pattern(x, y);
            row(f->dst, y)[x] = 0;
        }
    if (which == 5)
        for (unsigned y = 0; y < 24; ++y)
            for (unsigned x = 0; x < 32; ++x)
                f->raw[y * 32 + x] = pattern(x, y);
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->rc = NvBufSurfaceCreate(&f->out, 1, &f->params);
            break;
        case 1:
            f->rc = NvBufSurfaceAllocate(&f->out, 1, &f->extended);
            break;
        case 2:
            f->rc = NvBufSurfaceDestroy(f->src);
            f->src = NULL;
            break;
        case 3:
            f->rc = NvBufSurfaceCopy(f->src, f->dst);
            break;
        case 4:
            f->rc = NvBufSurface2Raw(f->src, 0, 0, 32, 24, f->raw);
            break;
        case 5:
            f->rc = Raw2NvBufSurface(f->raw, 0, 0, 32, 24, f->dst);
            break;
        case 6:
            f->rc = NvBufSurfaceMemSet(f->dst, 0, 0, 0x5a);
            break;
        case 7:
            f->rc = NvBufSurfaceGetMapParams(f->src, 0, &f->map);
            break;
    }
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    assert(f->rc == 0);
    if (which < 2) {
        assert(f->out && f->out != f->src && f->out != f->dst);
        check_surface(f->out, NVBUF_COLOR_FORMAT_RGBA, 128);
    }
    if (which == 7) {
        assert(f->map.memType == NVBUF_MEM_SYSTEM && f->map.num_planes == 1);
        assert(f->map.layout == NVBUF_LAYOUT_PITCH &&
               f->map.colorFormat == NVBUF_COLOR_FORMAT_RGBA);
        assert(f->map.planes[0].width == 32 && f->map.planes[0].height == 24);
        assert(f->map.planes[0].pitch == f->src->surfaceList[0].pitch &&
               f->map.planes[0].pitch >= 128 && f->map.totalSize >= 32 * 24 * 4);
    }
    if (which == 4) {
        /* Raw plane rows are packed at the requested 32-byte width. */
        for (unsigned y = 0; y < 24; ++y)
            for (unsigned x = 0; x < 32; ++x)
                assert(f->raw[y * 32 + x] == pattern(x, y));
    }
    if (which == 3 || which == 5) {
        for (unsigned y = 0; y < 24; ++y)
            for (unsigned x = 0; x < f->row_bytes; ++x)
                assert(row(f->dst, y)[x] == pattern(x, y));
    }
    if (which == 6) {
        for (unsigned y = 0; y < 24; ++y)
            for (unsigned x = 0; x < f->row_bytes; ++x)
                assert(row(f->dst, y)[x] == 0x5a);
    }
    if (which >= 3) {
        /* Content operations leave the surface descriptions unchanged. */
        NvBufSurfaceColorFormat format = f->params.colorFormat;
        if (f->src)
            check_surface(f->src, format, f->row_bytes);
        check_surface(f->dst, format, f->row_bytes);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    if (f->out)
        assert(!NvBufSurfaceDestroy(f->out));
    if (f->src)
        assert(!NvBufSurfaceDestroy(f->src));
    if (f->dst)
        assert(!NvBufSurfaceDestroy(f->dst));
}
#include "bench_driver.h"
