/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Scale/convert contract for NvBufSurfTransform.
 * Fixtures are hand-calculated from the frozen header and the v1 matrix:
 * BT.601/709 limited and full range, channel order, odd 4:2:0 crops,
 * and nearest / bilinear / Catmull-Rom / area / Lanczos samples.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvbufsurface.h"
#include "nvbufsurftransform.h"

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int near8(int got, int exp)
{
    int d = got - exp;
    return d <= 2 && d >= -2;
}

static NvBufSurface *make_sys(uint32_t w, uint32_t h, NvBufSurfaceColorFormat fmt, uint32_t batch)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, batch, &p) != 0)
        return NULL;
    s->numFilled = batch; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}

static uint8_t *plane(NvBufSurface *s, uint32_t idx, uint32_t p)
{
    return (uint8_t *)s->surfaceList[idx].dataPtr + s->surfaceList[idx].planeParams.offset[p];
}

static void fill_u8(NvBufSurface *s, uint32_t idx, uint8_t v)
{
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    uint32_t p;
    for (p = 0; p < sp->planeParams.num_planes; p++) {
        uint8_t *row = plane(s, idx, p);
        uint32_t y;
        for (y = 0; y < sp->planeParams.height[p]; y++)
            memset(row + (size_t)y * sp->planeParams.pitch[p], v,
                   (size_t)sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p]);
    }
}

static void put_rgba(NvBufSurface *s, uint32_t idx, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    uint8_t *base = plane(s, idx, 0);
    uint32_t pitch = sp->planeParams.pitch[0];
    uint32_t y, x;
    for (y = 0; y < sp->height; y++) {
        for (x = 0; x < sp->width; x++) {
            uint8_t *px = base + (size_t)y * pitch + (size_t)x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = a;
        }
    }
}

static NvBufSurfTransform_Error run(NvBufSurface *src, NvBufSurface *dst, uint32_t flags,
                                    NvBufSurfTransform_Inter filter, NvBufSurfTransform_Flip flip,
                                    NvBufSurfTransformRect *sr, NvBufSurfTransformRect *dr)
{
    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = flags;
    tp.transform_filter = filter;
    tp.transform_flip = flip;
    tp.src_rect = sr;
    tp.dst_rect = dr;
    return NvBufSurfTransform(src, dst, &tp);
}

static int planes_match(const NvBufSurface *a, const NvBufSurface *b)
{
    const NvBufSurfaceParams *sa = &a->surfaceList[0];
    const NvBufSurfaceParams *sb = &b->surfaceList[0];
    uint32_t p;
    if (sa->planeParams.num_planes != sb->planeParams.num_planes)
        return 0;
    for (p = 0; p < sa->planeParams.num_planes; p++) {
        const uint8_t *pa = (const uint8_t *)sa->dataPtr + sa->planeParams.offset[p];
        const uint8_t *pb = (const uint8_t *)sb->dataPtr + sb->planeParams.offset[p];
        uint32_t nbytes = sa->planeParams.width[p] * sa->planeParams.bytesPerPix[p];
        uint32_t y;
        if (sa->planeParams.width[p] != sb->planeParams.width[p] ||
            sa->planeParams.height[p] != sb->planeParams.height[p])
            return 0;
        for (y = 0; y < sa->planeParams.height[p]; y++) {
            if (memcmp(pa + (size_t)y * sa->planeParams.pitch[p],
                       pb + (size_t)y * sb->planeParams.pitch[p], nbytes) != 0)
                return 0;
        }
    }
    return 1;
}

static void fill_pattern(NvBufSurface *s)
{
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    uint32_t p;
    for (p = 0; p < sp->planeParams.num_planes; p++) {
        uint8_t *row = plane(s, 0, p);
        uint32_t nbytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
        uint32_t y, x;
        for (y = 0; y < sp->planeParams.height[p]; y++)
            for (x = 0; x < nbytes; x++)
                row[(size_t)y * sp->planeParams.pitch[p] + x] =
                    (uint8_t)(17u + p * 40u + x * 3u + y * 5u);
    }
}

static void test_identities(void)
{
    static const NvBufSurfaceColorFormat fmts[] = {
        NVBUF_COLOR_FORMAT_RGBA,        NVBUF_COLOR_FORMAT_BGRA,    NVBUF_COLOR_FORMAT_ARGB,
        NVBUF_COLOR_FORMAT_ABGR,        NVBUF_COLOR_FORMAT_RGBx,    NVBUF_COLOR_FORMAT_BGRx,
        NVBUF_COLOR_FORMAT_RGB,         NVBUF_COLOR_FORMAT_BGR,     NVBUF_COLOR_FORMAT_GRAY8,
        NVBUF_COLOR_FORMAT_NV12,        NVBUF_COLOR_FORMAT_NV12_ER, NVBUF_COLOR_FORMAT_NV12_709,
        NVBUF_COLOR_FORMAT_NV12_709_ER, NVBUF_COLOR_FORMAT_YUV420,  NVBUF_COLOR_FORMAT_YUV420_ER};
    size_t i;
    for (i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        NvBufSurface *src = make_sys(6, 4, fmts[i], 1);
        NvBufSurface *dst = make_sys(6, 4, fmts[i], 1);
        CHECK(src && dst, "identity alloc");
        if (!src || !dst) {
            NvBufSurfaceDestroy(src);
            NvBufSurfaceDestroy(dst);
            continue;
        }
        fill_pattern(src);
        fill_u8(dst, 0, 0);
        CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == NvBufSurfTransformError_Success, "identity");
        CHECK(planes_match(src, dst), "identity bytes");
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
    }

    {
        NvBufSurface *src = make_sys(5, 3, NVBUF_COLOR_FORMAT_NV12_709, 1);
        NvBufSurface *dst = make_sys(5, 3, NVBUF_COLOR_FORMAT_NV12_709, 1);
        CHECK(src && dst, "odd nv12 alloc");
        fill_pattern(src);
        fill_u8(dst, 0, 0);
        CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == NvBufSurfTransformError_Success,
              "odd nv12 identity");
        CHECK(planes_match(src, dst), "odd nv12 bytes");
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
    }
}

static void read4(NvBufSurface *s, uint32_t x, uint32_t y, uint8_t out[4])
{
    uint32_t pitch = s->surfaceList[0].planeParams.pitch[0];
    uint32_t bpp = s->surfaceList[0].planeParams.bytesPerPix[0];
    uint8_t *px = plane(s, 0, 0) + (size_t)y * pitch + (size_t)x * bpp;
    out[0] = px[0];
    out[1] = bpp > 1 ? px[1] : 0;
    out[2] = bpp > 2 ? px[2] : 0;
    out[3] = bpp > 3 ? px[3] : 0;
}

static void test_channels_and_gray(void)
{
    NvBufSurface *src = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst;
    uint8_t px[4];
    CHECK(src != NULL, "rgba src");
    put_rgba(src, 0, 10, 20, 30, 37);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_BGRA, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to bgra");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 30 && px[1] == 20 && px[2] == 10 && px[3] == 37, "bgra order");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_ARGB, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to argb");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 37 && px[1] == 10 && px[2] == 20 && px[3] == 30, "argb order");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_ABGR, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to abgr");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 37 && px[1] == 30 && px[2] == 20 && px[3] == 10, "abgr order");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBx, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to rgbx");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 10 && px[1] == 20 && px[2] == 30 && px[3] == 255, "rgbx pad");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_BGRx, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to bgrx");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 30 && px[1] == 20 && px[2] == 10 && px[3] == 255, "bgrx pad");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGB, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to rgb");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 10 && px[1] == 20 && px[2] == 30, "rgb order");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_BGR, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to bgr");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 30 && px[1] == 20 && px[2] == 10, "bgr order");
    NvBufSurfaceDestroy(dst);

    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "to gray");
    CHECK(near8(plane(dst, 0, 0)[0], 18), "gray of 10,20,30");
    NvBufSurfaceDestroy(dst);
    NvBufSurfaceDestroy(src);

    src = make_sys(1, 1, NVBUF_COLOR_FORMAT_RGBA, 1);
    dst = make_sys(1, 1, NVBUF_COLOR_FORMAT_GRAY8, 1);
    put_rgba(src, 0, 255, 0, 0, 255);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "red gray");
    CHECK(near8(plane(dst, 0, 0)[0], 76), "red luma 76");
    put_rgba(src, 0, 0, 0, 255, 255);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "blue gray");
    CHECK(near8(plane(dst, 0, 0)[0], 29), "blue luma 29");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_sys(1, 1, NVBUF_COLOR_FORMAT_GRAY8, 1);
    dst = make_sys(1, 1, NVBUF_COLOR_FORMAT_RGBA, 1);
    plane(src, 0, 0)[0] = 40;
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "gray to rgba");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 40 && px[1] == 40 && px[2] == 40 && px[3] == 255, "gray replicates");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_sys(1, 1, NVBUF_COLOR_FORMAT_RGB, 1);
    dst = make_sys(1, 1, NVBUF_COLOR_FORMAT_RGBA, 1);
    {
        uint8_t *p = plane(src, 0, 0);
        p[0] = 9;
        p[1] = 8;
        p[2] = 7;
    }
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "rgb to rgba");
    read4(dst, 0, 0, px);
    CHECK(px[0] == 9 && px[1] == 8 && px[2] == 7 && px[3] == 255, "missing alpha is opaque");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void put_nv12(NvBufSurface *s, uint8_t y, uint8_t u, uint8_t v)
{
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    uint8_t *Y = plane(s, 0, 0);
    uint8_t *UV = plane(s, 0, 1);
    uint32_t yp = sp->planeParams.pitch[0];
    uint32_t up = sp->planeParams.pitch[1];
    uint32_t row, x;
    for (row = 0; row < sp->planeParams.height[0]; row++)
        memset(Y + (size_t)row * yp, y, sp->width);
    for (row = 0; row < sp->planeParams.height[1]; row++) {
        for (x = 0; x < sp->planeParams.width[1]; x++) {
            UV[(size_t)row * up + x * 2] = u;
            UV[(size_t)row * up + x * 2 + 1] = v;
        }
    }
}

static void expect_nv12(NvBufSurface *s, int y, int u, int v, const char *msg)
{
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    uint8_t *Y = plane(s, 0, 0);
    uint8_t *UV = plane(s, 0, 1);
    CHECK(near8(Y[0], y), msg);
    CHECK(near8(UV[0], u), msg);
    CHECK(near8(UV[1], v), msg);
    (void)sp;
}

static void expect_i420(NvBufSurface *s, int y, int u, int v, const char *msg)
{
    CHECK(near8(plane(s, 0, 0)[0], y), msg);
    CHECK(near8(plane(s, 0, 1)[0], u), msg);
    CHECK(near8(plane(s, 0, 2)[0], v), msg);
}

static void test_yuv_ranges(void)
{
    static const struct {
        NvBufSurfaceColorFormat fmt;
        int y, u, v;
        int planar;
    } specs[] = {
        {NVBUF_COLOR_FORMAT_NV12, 81, 90, 240, 0},
        {NVBUF_COLOR_FORMAT_NV12_ER, 76, 85, 255, 0},
        {NVBUF_COLOR_FORMAT_NV12_709, 63, 102, 240, 0},
        {NVBUF_COLOR_FORMAT_NV12_709_ER, 54, 99, 255, 0},
        {NVBUF_COLOR_FORMAT_YUV420, 81, 90, 240, 1},
        {NVBUF_COLOR_FORMAT_YUV420_ER, 76, 85, 255, 1},
    };
    NvBufSurface *src = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    size_t i;
    put_rgba(src, 0, 255, 0, 0, 255);
    for (i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        NvBufSurface *dst = make_sys(2, 2, specs[i].fmt, 1);
        CHECK(dst != NULL, "yuv dst");
        CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "rgb to yuv");
        if (specs[i].planar)
            expect_i420(dst, specs[i].y, specs[i].u, specs[i].v, "planar red");
        else
            expect_nv12(dst, specs[i].y, specs[i].u, specs[i].v, "nv12 red");
        NvBufSurfaceDestroy(dst);
    }
    NvBufSurfaceDestroy(src);

    src = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    {
        NvBufSurface *dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_NV12, 1);
        uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
        uint8_t *p = plane(src, 0, 0);
        uint32_t x, y;
        for (y = 0; y < 2; y++) {
            for (x = 0; x < 2; x++) {
                uint8_t *px = p + y * pitch + x * 4;
                int red = ((x + y) & 1u) == 0;
                px[0] = red ? 255 : 0;
                px[1] = 0;
                px[2] = red ? 0 : 255;
                px[3] = 255;
            }
        }
        CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "checker nv12");
        CHECK(near8(plane(dst, 0, 1)[0], 165) && near8(plane(dst, 0, 1)[1], 175),
              "chroma averages the 2x2 footprint");
        NvBufSurfaceDestroy(dst);
    }
    NvBufSurfaceDestroy(src);

    src = make_sys(2, 2, NVBUF_COLOR_FORMAT_NV12, 1);
    put_nv12(src, 81, 90, 240);
    {
        NvBufSurface *mid = make_sys(2, 2, NVBUF_COLOR_FORMAT_NV12_709_ER, 1);
        NvBufSurface *back = make_sys(2, 2, NVBUF_COLOR_FORMAT_YUV420, 1);
        CHECK(run(src, mid, 0, 0, 0, NULL, NULL) == 0, "601 to 709er");
        expect_nv12(mid, 54, 99, 255, "709 full red");
        CHECK(run(mid, back, 0, 0, 0, NULL, NULL) == 0, "709er to i420");
        expect_i420(back, 81, 90, 240, "back to 601 limited");
        NvBufSurfaceDestroy(mid);
        NvBufSurfaceDestroy(back);
    }
    NvBufSurfaceDestroy(src);
}

static void fill_step(NvBufSurface *s)
{
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    uint8_t *base = plane(s, 0, 0);
    uint32_t pitch = sp->planeParams.pitch[0];
    uint32_t y, x;
    for (y = 0; y < sp->height; y++) {
        for (x = 0; x < sp->width; x++) {
            uint8_t *px = base + (size_t)y * pitch + (size_t)x * 4;
            px[0] = x < 2 ? 0 : 255;
            px[1] = 0;
            px[2] = 20;
            px[3] = x < 2 ? 37 : 200;
        }
    }
}

static void test_filters(void)
{
    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurfTransform_Inter filters[6] = {
        NvBufSurfTransformInter_Nearest, NvBufSurfTransformInter_Bilinear,
        NvBufSurfTransformInter_Algo1,   NvBufSurfTransformInter_Algo2,
        NvBufSurfTransformInter_Algo3,   NvBufSurfTransformInter_Algo4};
    int expect_r[6] = {0, 64, 52, 52, -1, 0};
    int i;
    uint8_t px[4];
    CHECK(src && dst, "step alloc");
    fill_step(src);
    for (i = 0; i < 6; i++) {
        fill_u8(dst, 0, 9);
        CHECK(run(src, dst, NVBUFSURF_TRANSFORM_FILTER, filters[i], 0, NULL, NULL) == 0, "filter");
        read4(dst, 3, 0, px);
        CHECK(px[2] == 20, "blue stays 20");
        if (filters[i] == NvBufSurfTransformInter_Algo3) {
            CHECK(px[0] > 25 && px[0] < 60 && px[0] != 64, "lanczos distinct from bilinear");
        }
        else {
            CHECK(near8(px[0], expect_r[i]), "filter red");
        }
        if (filters[i] == NvBufSurfTransformInter_Bilinear)
            CHECK(near8(px[3], 78), "bilinear keeps alpha");
    }
    fill_u8(dst, 0, 9);
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "default filter");
    read4(dst, 3, 0, px);
    CHECK(px[0] == 0, "default is nearest");

    {
        NvBufSurfTransformRect sr = {.top = 1, .left = 1, .width = 1, .height = 1};
        NvBufSurface *crop = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
        CHECK(run(src, crop, NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_FILTER,
                  NvBufSurfTransformInter_Bilinear, 0, &sr, NULL) == 0,
              "1px src crop");
        read4(crop, 0, 0, px);
        CHECK(px[0] == 0 && px[2] == 20 && px[3] == 37, "bilinear clamps to the crop");
        NvBufSurfaceDestroy(crop);
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_sys(4, 4, NVBUF_COLOR_FORMAT_GRAY8, 1);
    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    {
        uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
        uint8_t *p = plane(src, 0, 0);
        uint32_t x, y;
        for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++)
                p[y * pitch + x] = ((x + y) & 1u) ? 255 : 0;
        CHECK(run(src, dst, NVBUFSURF_TRANSFORM_FILTER, NvBufSurfTransformInter_Algo2, 0, NULL,
                  NULL) == 0,
              "area");
        CHECK(near8(plane(dst, 0, 0)[0], 128), "area average");
        CHECK(near8(plane(dst, 0, 0)[1], 128), "area average x");
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    /* Pixel-center nearest: 5 source columns into 3 destination columns. */
    src = make_sys(5, 1, NVBUF_COLOR_FORMAT_GRAY8, 1);
    dst = make_sys(3, 1, NVBUF_COLOR_FORMAT_GRAY8, 1);
    CHECK(src && dst, "nearest center alloc");
    if (src && dst) {
        static const uint8_t samples[5] = {10, 20, 30, 40, 50};
        uint8_t *out;
        memcpy(plane(src, 0, 0), samples, sizeof(samples));
        CHECK(run(src, dst, NVBUFSURF_TRANSFORM_FILTER, NvBufSurfTransformInter_Nearest, 0, NULL,
                  NULL) == 0,
              "nearest 5 to 3");
        out = plane(dst, 0, 0);
        CHECK(out[0] == 10 && out[1] == 30 && out[2] == 50, "nearest samples source pixel centers");
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_odd_crop_and_flips(void)
{
    NvBufSurface *src = make_sys(5, 5, NVBUF_COLOR_FORMAT_NV12, 1);
    NvBufSurface *dst = make_sys(8, 8, NVBUF_COLOR_FORMAT_NV12, 1);
    NvBufSurfTransformRect sr = {.top = 1, .left = 1, .width = 1, .height = 1};
    NvBufSurfTransformRect dr = {.top = 4, .left = 4, .width = 1, .height = 1};
    uint32_t up, yp;
    CHECK(src && dst, "odd crop alloc");
    fill_u8(src, 0, 3);
    plane(src, 0, 0)[1 * src->surfaceList[0].planeParams.pitch[0] + 1] = 40;
    plane(src, 0, 1)[0] = 50;
    plane(src, 0, 1)[1] = 60;
    fill_u8(dst, 0, 7);
    CHECK(run(src, dst, NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_CROP_DST, 0, 0, &sr,
              &dr) == NvBufSurfTransformError_ROI_Error,
          "odd crop rejected");
    CHECK(plane(dst, 0, 0)[0] == 7, "rejected crop does not write");
    CHECK(run(src, dst,
              NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_CROP_DST |
                  NVBUFSURF_TRANSFORM_ALLOW_ODD_CROP,
              0, 0, &sr, &dr) == 0,
          "odd crop allowed");
    yp = dst->surfaceList[0].planeParams.pitch[0];
    up = dst->surfaceList[0].planeParams.pitch[1];
    CHECK(plane(dst, 0, 0)[4 * yp + 4] != 7, "odd crop luma");
    CHECK(plane(dst, 0, 0)[0] == 7 && plane(dst, 0, 0)[4 * yp + 3] == 7, "other luma stays");
    CHECK(plane(dst, 0, 1)[2 * up + 4] != 7 && plane(dst, 0, 1)[2 * up + 5] != 7,
          "intersecting uv cell changes");
    CHECK(plane(dst, 0, 1)[0] == 7 && plane(dst, 0, 1)[2 * up + 2] == 7, "other uv stays");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_sys(5, 4, NVBUF_COLOR_FORMAT_GRAY8, 1);
    dst = make_sys(6, 8, NVBUF_COLOR_FORMAT_GRAY8, 1);
    {
        static const struct {
            NvBufSurfTransform_Flip flip;
            uint8_t expect;
        } cases[] = {
            {NvBufSurfTransform_None, 10},      {NvBufSurfTransform_Rotate90, 40},
            {NvBufSurfTransform_Rotate180, 60}, {NvBufSurfTransform_Rotate270, 30},
            {NvBufSurfTransform_FlipX, 40},     {NvBufSurfTransform_FlipY, 30},
            {NvBufSurfTransform_Transpose, 10}, {NvBufSurfTransform_InvTranspose, 60},
        };
        uint32_t sp = src->surfaceList[0].planeParams.pitch[0];
        uint32_t dp = dst->surfaceList[0].planeParams.pitch[0];
        uint8_t *s = plane(src, 0, 0);
        uint32_t x, y;
        size_t i;
        NvBufSurfTransformRect csr = {.top = 1, .left = 1, .width = 3, .height = 2};
        NvBufSurfTransformRect cdr = {.top = 1, .left = 1, .width = 4, .height = 6};
        fill_u8(src, 0, 3);
        for (y = 1; y <= 2; y++)
            for (x = 1; x <= 3; x++)
                s[y * sp + x] = (uint8_t)(10 + 10 * (x - 1) + 30 * (y - 1));
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            uint8_t *d = plane(dst, 0, 0);
            fill_u8(dst, 0, 7);
            CHECK(run(src, dst,
                      NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_CROP_DST |
                          NVBUFSURF_TRANSFORM_FLIP,
                      0, cases[i].flip, &csr, &cdr) == 0,
                  "flip");
            CHECK(d[1 * dp + 1] == cases[i].expect, "flip first pixel");
            CHECK(d[0] == 7 && d[7 * dp + 5] == 7, "flip exterior");
            if (cases[i].flip == NvBufSurfTransform_Rotate90) {
                static const uint8_t rotated[6][4] = {{40, 40, 10, 10}, {40, 40, 10, 10},
                                                      {50, 50, 20, 20}, {50, 50, 20, 20},
                                                      {60, 60, 30, 30}, {60, 60, 30, 30}};
                for (y = 0; y < 6; y++)
                    for (x = 0; x < 4; x++)
                        CHECK(d[(y + 1) * dp + x + 1] == rotated[y][x],
                              "rotate90 non-square scale maps every center");
            }
        }
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

/* Pre-flip pixel shown at output (x,y), from the NvBufSurfTransform_Flip names in
 * nvbufsurftransform.h. The pre-flip image is pw x ph; the quarter turns and the
 * two transposes produce a ph x pw output. Rotations are clockwise. */
static void named_flip_source(NvBufSurfTransform_Flip f, int pw, int ph, int x, int y, int *sx,
                              int *sy)
{
    switch (f) {
        case NvBufSurfTransform_Rotate90: /* the bottom-left corner moves to the top-left */
            *sx = y, *sy = ph - 1 - x;
            break;
        case NvBufSurfTransform_Rotate180:
            *sx = pw - 1 - x, *sy = ph - 1 - y;
            break;
        case NvBufSurfTransform_Rotate270: /* the top-right corner moves to the top-left */
            *sx = pw - 1 - y, *sy = x;
            break;
        case NvBufSurfTransform_FlipX: /* mirror across the X axis: top and bottom swap */
            *sx = x, *sy = ph - 1 - y;
            break;
        case NvBufSurfTransform_FlipY: /* mirror across the Y axis: left and right swap */
            *sx = pw - 1 - x, *sy = y;
            break;
        case NvBufSurfTransform_Transpose: /* main diagonal */
            *sx = y, *sy = x;
            break;
        case NvBufSurfTransform_InvTranspose: /* anti-diagonal */
            *sx = pw - 1 - y, *sy = ph - 1 - x;
            break;
        default:
            *sx = x, *sy = y;
    }
}

/* A flip moves pixels; it must not change the scale. So, for every filter, the
 * flipped transform equals the unflipped transform into pw x ph, then flipped by
 * name. A quarter turn of a non-square region samples the source along the
 * swapped destination axes; dividing by the unswapped size stretches it. */
static void test_nonsquare_flip_scale(void)
{
    static const NvBufSurfTransform_Inter filters[] = {
        NvBufSurfTransformInter_Nearest, NvBufSurfTransformInter_Bilinear,
        NvBufSurfTransformInter_Algo1,   NvBufSurfTransformInter_Algo2,
        NvBufSurfTransformInter_Algo3,   NvBufSurfTransformInter_Algo4,
        NvBufSurfTransformInter_Default,
    };
    /* {src w, src h, pre-flip w, pre-flip h}: upscale and downscale, both non-square */
    static const int sizes[][4] = {{6, 3, 10, 4}, {9, 6, 4, 2}};
    for (size_t sz = 0; sz < sizeof(sizes) / sizeof(sizes[0]); sz++) {
        int sw = sizes[sz][0], sh = sizes[sz][1], pw = sizes[sz][2], ph = sizes[sz][3];
        NvBufSurface *src = make_sys((uint32_t)sw, (uint32_t)sh, NVBUF_COLOR_FORMAT_RGBA, 1);
        NvBufSurface *ref = make_sys((uint32_t)pw, (uint32_t)ph, NVBUF_COLOR_FORMAT_RGBA, 1);
        NvBufSurface *rot = make_sys((uint32_t)ph, (uint32_t)pw, NVBUF_COLOR_FORMAT_RGBA, 1);
        NvBufSurface *same = make_sys((uint32_t)pw, (uint32_t)ph, NVBUF_COLOR_FORMAT_RGBA, 1);
        CHECK(src && ref && rot && same, "non-square flip alloc");
        if (!src || !ref || !rot || !same)
            return;
        uint32_t sp = src->surfaceList[0].planeParams.pitch[0];
        for (int y = 0; y < sh; y++)
            for (int x = 0; x < sw; x++) {
                uint8_t *px = plane(src, 0, 0) + y * sp + x * 4;
                px[0] = (uint8_t)(10 + 25 * x);
                px[1] = (uint8_t)(10 + 40 * y);
                px[2] = (uint8_t)(7 * x + 11 * y);
                px[3] = 255;
            }
        for (size_t fi = 0; fi < sizeof(filters) / sizeof(filters[0]); fi++) {
            NvBufSurfTransform_Error e0 = run(src, ref, NVBUFSURF_TRANSFORM_FILTER, filters[fi],
                                              NvBufSurfTransform_None, NULL, NULL);
            CHECK(e0 == NvBufSurfTransformError_Success, "unflipped reference transform");
            if (e0 != NvBufSurfTransformError_Success)
                continue;
            uint32_t rp = ref->surfaceList[0].planeParams.pitch[0];
            for (int f = NvBufSurfTransform_Rotate90; f <= NvBufSurfTransform_InvTranspose; f++) {
                int swap = f == NvBufSurfTransform_Rotate90 || f == NvBufSurfTransform_Rotate270 ||
                           f == NvBufSurfTransform_Transpose ||
                           f == NvBufSurfTransform_InvTranspose;
                NvBufSurface *out = swap ? rot : same;
                int ow = swap ? ph : pw, oh = swap ? pw : ph;
                uint32_t op = out->surfaceList[0].planeParams.pitch[0];
                int bad = 0;
                fill_u8(out, 0, 0);
                CHECK(run(src, out, NVBUFSURF_TRANSFORM_FILTER | NVBUFSURF_TRANSFORM_FLIP,
                          filters[fi], (NvBufSurfTransform_Flip)f, NULL, NULL) == 0,
                      "flipped transform");
                for (int y = 0; y < oh; y++)
                    for (int x = 0; x < ow; x++) {
                        int rx, ry;
                        named_flip_source((NvBufSurfTransform_Flip)f, pw, ph, x, y, &rx, &ry);
                        if (memcmp(plane(out, 0, 0) + y * op + x * 4,
                                   plane(ref, 0, 0) + ry * rp + rx * 4, 4) != 0)
                            bad++;
                    }
                char msg[112];
                snprintf(msg, sizeof msg,
                         "flip %d filter %d: %dx%d -> %dx%d matches the flipped unflipped result",
                         f, (int)filters[fi], sw, sh, ow, oh);
                CHECK(bad == 0, msg);
            }
        }
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(ref);
        NvBufSurfaceDestroy(rot);
        NvBufSurfaceDestroy(same);
    }
}

static void test_errors(void)
{
    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurface *dst = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurfTransformParams tp;
    NvBufSurfTransformRect bad = {.top = 0, .left = UINT32_MAX, .width = 1, .height = 1};
    NvBufSurfTransformConfigParams cfg;
    CHECK(src && dst, "err alloc");
    put_rgba(src, 0, 3, 3, 3, 3);
    fill_u8(dst, 0, 4);
    src->numFilled = 0;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfTransform(src, dst, &tp) == 0, "empty batch");
    CHECK(dst->numFilled == 0, "empty count");
    CHECK(plane(dst, 0, 0)[0] == 4, "empty does not write");

    src->numFilled = src->batchSize + 1;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
          "numFilled past batch");
    CHECK(plane(dst, 0, 0)[0] == 4, "bad count does not write");
    src->numFilled = 2;

    tp.transform_flag = 1u << 20;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
          "unknown flag");
    tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
    tp.transform_filter = (NvBufSurfTransform_Inter)99;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
          "unknown filter");
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_FLIP;
    tp.transform_flip = (NvBufSurfTransform_Flip)99;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
          "unknown flip");
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_NORMALIZE;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Unsupported, "normalize");

    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_CROP_SRC;
    tp.src_rect = &bad;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_ROI_Error, "overflow roi");
    CHECK(plane(dst, 0, 0)[0] == 4, "roi does not write");

    src->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_NV12_10LE;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Unsupported, "10-bit");
    CHECK(plane(dst, 0, 0)[0] == 4, "later invalid slot does not write earlier");
    src->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_RGBA;

    src->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_NV21;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Unsupported, "nv21");
    src->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_RGBA;

    {
        NvBufSurfaceParams *sp = &src->surfaceList[0];
        uint32_t saved = sp->planeParams.pitch[0];
        sp->planeParams.pitch[0] = 1;
        CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
              "short packed row pitch");
        sp->planeParams.pitch[0] = saved;
        saved = sp->planeParams.width[0];
        sp->planeParams.width[0] = 2;
        CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
              "inconsistent plane width");
        sp->planeParams.width[0] = saved;
        saved = sp->dataSize;
        sp->dataSize = 1;
        CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Invalid_Params,
              "plane span past allocation");
        sp->dataSize = saved;
        CHECK(plane(dst, 0, 0)[0] == 4, "bad plane metadata does not write");
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.compute_mode = (NvBufSurfTransform_Compute)99;
    CHECK(NvBufSurfTransformSetSessionParams(&cfg) == NvBufSurfTransformError_Invalid_Params,
          "unknown compute mode");

    memset(&cfg, 0, sizeof(cfg));
    cfg.compute_mode = NvBufSurfTransformCompute_VIC;
    CHECK(NvBufSurfTransformSetSessionParams(&cfg) == 0, "vic session");
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Unsupported, "vic");
    cfg.compute_mode = NvBufSurfTransformCompute_GPU;
    cfg.gpu_id = 99;
    CHECK(NvBufSurfTransformSetSessionParams(&cfg) == 0, "bad gpu session");
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Execution_Error,
          "missing gpu is not host success");
    CHECK(plane(dst, 0, 0)[0] == 4, "failed gpu does not write");
    CHECK(NvBufSurfTransformSetDefaultSession() == 0, "reset session");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 2);
    dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_BGR, 2);
    put_rgba(src, 0, 90, 40, 10, 77);
    fill_u8(dst, 0, 9);
    fill_u8(dst, 1, 9);
    src->numFilled = 1;
    CHECK(run(src, dst, 0, 0, 0, NULL, NULL) == 0, "partial batch");
    CHECK(dst->numFilled == 1, "transformed count");
    CHECK(plane(dst, 0, 0)[0] == 10 && plane(dst, 0, 0)[1] == 40 && plane(dst, 0, 0)[2] == 90,
          "slot 0 bgr");
    CHECK(plane(dst, 1, 0)[0] == 9, "slot 1 untouched");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

int main(void)
{
    CHECK(NvBufSurfTransformSetDefaultSession() == 0, "default session");
    test_identities();
    test_channels_and_gray();
    test_yuv_ranges();
    test_filters();
    test_odd_crop_and_flips();
    test_nonsquare_flip_scale();
    test_errors();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("scale/convert contract: ok\n");
    return 0;
}
