/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for libnvbufsurftransform.
 * Derived from includes/nvbufsurftransform.h BEFORE implementation.
 * Host path always; VIC / Jetson-only multi-input blend → Unsupported.
 * NvBufSurfTransformCompositeBlend: dst = (src0*alpha + src1*(255-alpha))/255.
 * NvBufSurfTransformSyncObjFromFile: one sync object per sync-point FD
 * (portable reading: a pollable fence FD, signalled when readable).
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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

_Static_assert(NvBufSurfTransformCompute_Default == 0, "Default=0");
_Static_assert(NvBufSurfTransformCompute_GPU == 1, "GPU=1");
_Static_assert(NvBufSurfTransformCompute_VIC == 2, "VIC=2");
_Static_assert(NvBufSurfTransform_None == 0, "flip none");
_Static_assert(NvBufSurfTransformInter_Nearest == 0, "nearest");
_Static_assert(NvBufSurfTransformInter_Bilinear == 1, "bilinear");
_Static_assert(NvBufSurfTransformError_Success == 0, "success=0");
_Static_assert(NvBufSurfTransformError_Unsupported == -1, "unsupported");
_Static_assert(NvBufSurfTransformError_Invalid_Params == -3, "invalid");
_Static_assert(NvBufSurfTransformError_ROI_Error == -4, "roi");
_Static_assert(NVBUFSURF_TRANSFORM_CROP_SRC == 1, "crop src flag");
_Static_assert(NVBUFSURF_TRANSFORM_CROP_DST == 2, "crop dst flag");
_Static_assert(NVBUFSURF_MAX_SYNCOBJ == 5, "max syncobj");

static NvBufSurfaceCreateParams sys_fmt(uint32_t w, uint32_t h, NvBufSurfaceColorFormat fmt)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    return p;
}

static NvBufSurface *make_sys(uint32_t w, uint32_t h, NvBufSurfaceColorFormat fmt, uint32_t batch)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = sys_fmt(w, h, fmt);
    if (NvBufSurfaceCreate(&s, batch, &p) != 0)
        return NULL;
    s->numFilled = batch; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}

static uint8_t *plane0(NvBufSurface *s, uint32_t idx)
{
    return (uint8_t *)s->surfaceList[idx].mappedAddr.addr[0];
}

static void fill_rgba(NvBufSurface *s, uint32_t idx, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    uint8_t *p = (uint8_t *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    for (uint32_t y = 0; y < sp->height; y++) {
        for (uint32_t x = 0; x < sp->width; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = a;
        }
    }
}

static void fill_gray8(NvBufSurface *s, uint32_t idx, uint8_t v)
{
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    uint8_t *p = (uint8_t *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    for (uint32_t y = 0; y < sp->height; y++)
        memset(p + y * pitch, v, sp->width);
}

/* Header: dst = (src0 * alpha + src1 * (255.0 - alpha)) / 255.0 */
static uint8_t blend_u8(uint8_t src0, uint8_t src1, uint8_t alpha)
{
    return (uint8_t)(((unsigned)src0 * alpha + (unsigned)src1 * (255u - alpha)) / 255u);
}

/* GRAY8 is luma. GStreamer negotiates GRAY8 as full range with the BT.601 matrix
 * (videoconvert caps colorimetry=1:4:0:0), so Y = 0.299 R + 0.587 G + 0.114 B. */
static int near_luma(uint8_t got, uint8_t r, uint8_t g, uint8_t b)
{
    double y = 0.299 * r + 0.587 * g + 0.114 * b;
    return got >= y - 1.0 && got <= y + 1.0;
}

/* A colour source composited into a GRAY8 destination stores luma, not red, on
 * both the blend path and the perform_blending = 0 copy path. */
static void test_composite_blend_gray8_luma(void)
{
    static const uint8_t colours[][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {40, 200, 90}};
    NvBufSurface *src0 = make_sys(4, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *alpha = make_sys(4, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    NvBufSurface *dst = make_sys(4, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    NvBufSurfTransform_ColorParams bg;
    NvBufSurfTransformCompositeBlendParams bp;
    CHECK(src0 && alpha && dst, "gray8 blend alloc");
    if (!src0 || !alpha || !dst)
        return;
    memset(&bg, 0, sizeof(bg));
    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map gray8 alpha");
    fill_gray8(alpha, 0, 255);
    NvBufSurfaceUnMap(alpha, -1, -1);
    for (size_t c = 0; c < sizeof(colours) / sizeof(colours[0]); c++) {
        uint8_t r = colours[c][0], g = colours[c][1], b = colours[c][2];
        for (uint32_t skip = 0; skip < 2; skip++) {
            uint32_t perform = skip ? 0 : 1;
            char msg[80];
            CHECK(NvBufSurfaceMap(src0, -1, -1, NVBUF_MAP_READ_WRITE) == 0 &&
                      NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ_WRITE) == 0,
                  "map gray8 inputs");
            fill_rgba(src0, 0, r, g, b, 255);
            fill_gray8(dst, 0, 7);
            NvBufSurfaceUnMap(src0, -1, -1);
            NvBufSurfaceUnMap(dst, -1, -1);
            memset(&bp, 0, sizeof(bp));
            bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
            bp.color_bg = &bg;
            bp.perform_blending = &perform;
            CHECK(NvBufSurfTransformCompositeBlend(src0, NULL, alpha, dst, &bp) ==
                      NvBufSurfTransformError_Success,
                  "gray8 blend");
            snprintf(msg, sizeof msg, "RGB %u,%u,%u -> GRAY8 luma (%s path)", r, g, b,
                     skip ? "copy" : "blend");
            CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map gray8 dst");
            CHECK(near_luma(plane0(dst, 0)[0], r, g, b) &&
                      near_luma(plane0(dst, 0)[dst->surfaceList[0].planeParams.pitch[0] + 3], r, g,
                                b),
                  msg);
            NvBufSurfaceUnMap(dst, -1, -1);
        }
    }
    NvBufSurfaceDestroy(src0);
    NvBufSurfaceDestroy(alpha);
    NvBufSurfaceDestroy(dst);
}

static void test_null_and_session(void)
{
    CHECK(NvBufSurfTransformSetSessionParams(NULL) == NvBufSurfTransformError_Invalid_Params,
          "set NULL");
    CHECK(NvBufSurfTransformGetSessionParams(NULL) == NvBufSurfTransformError_Invalid_Params,
          "get NULL");
    CHECK(NvBufSurfTransform(NULL, NULL, NULL) == NvBufSurfTransformError_Invalid_Params,
          "xform NULL");

    NvBufSurfTransformConfigParams cfg;
    memset(&cfg, 0, sizeof(cfg));
    CHECK(NvBufSurfTransformSetDefaultSession() == NvBufSurfTransformError_Success, "default");
    CHECK(NvBufSurfTransformGetSessionParams(&cfg) == NvBufSurfTransformError_Success, "get");
    CHECK(cfg.compute_mode == NvBufSurfTransformCompute_Default, "mode default");
    CHECK(cfg.gpu_id == 0, "gpu 0");
    CHECK(cfg.cuda_stream == NULL, "default stream");

    cfg.compute_mode = NvBufSurfTransformCompute_GPU;
    cfg.gpu_id = 0;
    CHECK(NvBufSurfTransformSetSessionParams(&cfg) == NvBufSurfTransformError_Success, "set GPU");
    memset(&cfg, 0, sizeof(cfg));
    CHECK(NvBufSurfTransformGetSessionParams(&cfg) == NvBufSurfTransformError_Success, "get2");
    CHECK(cfg.compute_mode == NvBufSurfTransformCompute_GPU, "stayed GPU");

    cfg.compute_mode = NvBufSurfTransformCompute_VIC;
    CHECK(NvBufSurfTransformSetSessionParams(&cfg) == NvBufSurfTransformError_Success,
          "set VIC recorded");
    NvBufSurface *src = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Unsupported, "VIC xform");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    CHECK(NvBufSurfTransformSetDefaultSession() == NvBufSurfTransformError_Success, "reset");
}

static void test_identity_rgba(void)
{
    NvBufSurface *src = make_sys(16, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(16, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map src");
    fill_rgba(src, 0, 200, 10, 20, 255);
    plane0(src, 0)[4] = 1;
    plane0(src, 0)[5] = 2;
    plane0(src, 0)[6] = 3;
    plane0(src, 0)[7] = 255; /* pixel (1,0) */
    CHECK(NvBufSurfaceUnMap(src, -1, -1) == 0, "unmap src");

    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "identity");

    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst");
    uint8_t *p = plane0(dst, 0);
    CHECK(p[0] == 200 && p[1] == 10 && p[2] == 20 && p[3] == 255, "px0");
    CHECK(p[4] == 1 && p[5] == 2 && p[6] == 3, "px1");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_scale_nearest_and_crop(void)
{
    NvBufSurface *src = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
    uint8_t *p = plane0(src, 0);
    /* checker: TL red, TR green, BL blue, BR white */
    p[0] = 255;
    p[1] = 0;
    p[2] = 0;
    p[3] = 255;
    p[4] = 0;
    p[5] = 255;
    p[6] = 0;
    p[7] = 255;
    p[pitch + 0] = 0;
    p[pitch + 1] = 0;
    p[pitch + 2] = 255;
    p[pitch + 3] = 255;
    p[pitch + 4] = 255;
    p[pitch + 5] = 255;
    p[pitch + 6] = 255;
    p[pitch + 7] = 255;
    NvBufSurfaceUnMap(src, -1, -1);

    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
    tp.transform_filter = NvBufSurfTransformInter_Nearest;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "scale");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst");
    uint32_t dp = dst->surfaceList[0].planeParams.pitch[0];
    uint8_t *d = plane0(dst, 0);
    CHECK(d[0] == 255 && d[1] == 0, "TL red");
    CHECK(d[2 * 4] == 0 && d[2 * 4 + 1] == 255, "TR green");
    CHECK(d[2 * dp] == 0 && d[2 * dp + 2] == 255, "BL blue");
    NvBufSurfaceUnMap(dst, -1, -1);

    NvBufSurface *cropped = make_sys(1, 1, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurfTransformRect sr = {.top = 0, .left = 1, .width = 1, .height = 1};
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_FILTER;
    tp.transform_filter = NvBufSurfTransformInter_Nearest;
    tp.src_rect = &sr;
    CHECK(NvBufSurfTransform(src, cropped, &tp) == NvBufSurfTransformError_Success, "crop src");
    CHECK(NvBufSurfaceMap(cropped, 0, 0, NVBUF_MAP_READ) == 0, "map crop");
    uint8_t *c = plane0(cropped, 0);
    CHECK(c[0] == 0 && c[1] == 255 && c[2] == 0, "cropped green");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    NvBufSurfaceDestroy(cropped);
}

static void test_roi_error_and_flip(void)
{
    NvBufSurface *src = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    fill_rgba(src, 0, 9, 9, 9, 255);
    /* mark top-left vs bottom-left */
    plane0(src, 0)[0] = 50;
    plane0(src, 0)[1] = 0;
    plane0(src, 0)[2] = 0;
    plane0(src, 0)[3] = 255;
    uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
    plane0(src, 0)[7 * pitch + 0] = 0;
    plane0(src, 0)[7 * pitch + 1] = 60;
    plane0(src, 0)[7 * pitch + 2] = 0;
    plane0(src, 0)[7 * pitch + 3] = 255;
    NvBufSurfaceUnMap(src, -1, -1);

    NvBufSurfTransformRect bad = {.top = 0, .left = 0, .width = 99, .height = 8};
    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_CROP_SRC;
    tp.src_rect = &bad;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_ROI_Error, "roi");

    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_FLIP;
    tp.transform_flip = NvBufSurfTransform_FlipX; /* vertical? header: FlipX = flip wrt X-axis */
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "flipX");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst");
    uint32_t dp = dst->surfaceList[0].planeParams.pitch[0];
    /* Flip wrt X-axis = vertical flip: top row was red-ish 50, becomes bottom */
    uint8_t *d = plane0(dst, 0);
    CHECK(d[7 * dp + 0] == 50, "bottom now former top");
    CHECK(d[0] == 0 && d[1] == 60, "top now former bottom");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_nv12_to_rgba(void)
{
    NvBufSurface *src = make_sys(8, 8, NVBUF_COLOR_FORMAT_NV12, 1);
    NvBufSurface *dst = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map nv12");
    /* Y=16, U=128, V=128 → BT.601 limited black */
    uint32_t yp = src->surfaceList[0].planeParams.pitch[0];
    uint32_t uvp = src->surfaceList[0].planeParams.pitch[1];
    uint8_t *Y = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    uint8_t *UV = (uint8_t *)src->surfaceList[0].mappedAddr.addr[1];
    for (uint32_t y = 0; y < 8; y++)
        memset(Y + y * yp, 16, 8);
    for (uint32_t y = 0; y < 4; y++) {
        for (uint32_t x = 0; x < 8; x += 2) {
            UV[y * uvp + x] = 128;
            UV[y * uvp + x + 1] = 128;
        }
    }
    NvBufSurfaceUnMap(src, -1, -1);
    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "nv12→rgba");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map rgba");
    uint8_t *p = plane0(dst, 0);
    CHECK(p[0] < 8 && p[1] < 8 && p[2] < 8, "near black");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_rgba_to_rgb_and_batch(void)
{
    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurface *dst = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGB, 2);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    fill_rgba(src, 0, 11, 22, 33, 255);
    fill_rgba(src, 1, 44, 55, 66, 255);
    NvBufSurfaceUnMap(src, -1, -1);
    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "batch rgb");
    CHECK(NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ) == 0, "map dst");
    uint8_t *a = plane0(dst, 0);
    uint8_t *b = plane0(dst, 1);
    CHECK(a[0] == 11 && a[1] == 22 && a[2] == 33, "frame0 rgb");
    CHECK(b[0] == 44 && b[1] == 55 && b[2] == 66, "frame1 rgb");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_composite_blend_host(void)
{
    NvBufSurface *src0 = make_sys(8, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *src1 = make_sys(8, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *alpha = make_sys(8, 4, NVBUF_COLOR_FORMAT_GRAY8, 1);
    NvBufSurface *dst = make_sys(8, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurfTransformCompositeBlendParams bp;
    uint32_t skip = 0;
    NvBufSurfTransform_ColorParams bg;
    uint8_t *p;
    uint32_t pitch;
    CHECK(src0 && src1 && alpha && dst, "blend alloc");

    memset(&bp, 0, sizeof(bp));
    CHECK(NvBufSurfTransformCompositeBlend(NULL, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Invalid_Params,
          "blend NULL src0");
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, NULL) ==
              NvBufSurfTransformError_Invalid_Params,
          "blend NULL params");

    CHECK(NvBufSurfaceMap(src0, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map src0");
    CHECK(NvBufSurfaceMap(src1, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map src1");
    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map alpha");
    fill_rgba(src0, 0, 255, 0, 0, 255);
    fill_rgba(src1, 0, 0, 0, 255, 255);
    fill_gray8(alpha, 0, 128);
    NvBufSurfaceUnMap(src0, -1, -1);
    NvBufSurfaceUnMap(src1, -1, -1);
    NvBufSurfaceUnMap(alpha, -1, -1);

    memset(&bp, 0, sizeof(bp));
    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
    bp.input_buf_count = 2;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "blend 128");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map blend dst");
    p = plane0(dst, 0);
    pitch = dst->surfaceList[0].planeParams.pitch[0];
    CHECK(p[0] == blend_u8(255, 0, 128) && p[1] == 0 && p[2] == blend_u8(0, 255, 128) &&
              p[3] == 255,
          "px0 mixed red/blue @128");
    CHECK(p[pitch + 4] == blend_u8(255, 0, 128) && p[pitch + 6] == blend_u8(0, 255, 128),
          "interior mixed");
    NvBufSurfaceUnMap(dst, -1, -1);

    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "remap alpha 255");
    fill_gray8(alpha, 0, 255);
    NvBufSurfaceUnMap(alpha, -1, -1);
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "blend 255");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst 255");
    p = plane0(dst, 0);
    CHECK(p[0] == 255 && p[1] == 0 && p[2] == 0 && p[3] == 255, "alpha 255 → src0");
    NvBufSurfaceUnMap(dst, -1, -1);

    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "remap alpha 0");
    fill_gray8(alpha, 0, 0);
    NvBufSurfaceUnMap(alpha, -1, -1);
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "blend 0");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst 0");
    p = plane0(dst, 0);
    CHECK(p[0] == 0 && p[1] == 0 && p[2] == 255, "alpha 0 → src1");
    NvBufSurfaceUnMap(dst, -1, -1);

    skip = 0;
    bp.perform_blending = &skip;
    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "remap alpha skip");
    fill_gray8(alpha, 0, 0);
    NvBufSurfaceUnMap(alpha, -1, -1);
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "skip blend");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map skip dst");
    p = plane0(dst, 0);
    CHECK(p[0] == 255 && p[1] == 0 && p[2] == 0, "perform_blending 0 copies src0");
    NvBufSurfaceUnMap(dst, -1, -1);
    bp.perform_blending = NULL;

    memset(&bg, 0, sizeof(bg));
    bg.blue = 1.0;
    bg.alpha = 1.0;
    bp.color_bg = &bg;
    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "remap alpha bg");
    fill_gray8(alpha, 0, 0);
    NvBufSurfaceUnMap(alpha, -1, -1);
    CHECK(NvBufSurfTransformCompositeBlend(src0, NULL, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "color_bg");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map bg dst");
    p = plane0(dst, 0);
    CHECK(p[0] == 0 && p[2] == 255, "alpha 0 + color_bg blue");
    NvBufSurfaceUnMap(dst, -1, -1);

    {
        NvBufSurfTransformConfigParams cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.compute_mode = NvBufSurfTransformCompute_VIC;
        CHECK(NvBufSurfTransformSetSessionParams(&cfg) == NvBufSurfTransformError_Success,
              "set VIC");
        CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
                  NvBufSurfTransformError_Unsupported,
              "VIC blend");
        CHECK(NvBufSurfTransformSetDefaultSession() == NvBufSurfTransformError_Success,
              "reset after VIC");
    }

    NvBufSurfaceDestroy(src0);
    NvBufSurfaceDestroy(src1);
    NvBufSurfaceDestroy(alpha);
    NvBufSurfaceDestroy(dst);
}

/* Frozen header: the compositer scales each one-to-one source and alpha image
 * to the destination, with the filter selected by COMPOSITE_FILTER. */
static void test_composite_blend_scale_and_validation(void)
{
    NvBufSurface *src0 = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *src1 = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *alpha = make_sys(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 1);
    NvBufSurface *dst = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurfTransformCompositeBlendParams bp = {0};
    CHECK(src0 && src1 && alpha && dst, "scale alloc");
    if (!src0 || !src1 || !alpha || !dst)
        goto done;
    CHECK(NvBufSurfaceMap(src0, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map scaled src0");
    CHECK(NvBufSurfaceMap(src1, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map scaled src1");
    CHECK(NvBufSurfaceMap(alpha, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map scaled alpha");
    fill_rgba(src0, 0, 0, 0, 0, 255);
    fill_rgba(src1, 0, 0, 0, 0, 255);
    fill_gray8(alpha, 0, 255);
    uint8_t *s = plane0(src0, 0);
    uint32_t sp = src0->surfaceList[0].planeParams.pitch[0];
    s[4] = 100;
    s[sp] = 200;
    s[sp + 4] = 255;
    NvBufSurfaceUnMap(src0, 0, -1);
    NvBufSurfaceUnMap(src1, 0, -1);
    NvBufSurfaceUnMap(alpha, 0, -1);

    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
    bp.input_buf_count = 1;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "nearest scale");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map nearest result");
    uint8_t *d = plane0(dst, 0);
    uint32_t dp = dst->surfaceList[0].planeParams.pitch[0];
    CHECK(d[0] == 0 && d[2 * 4] == 100 && d[2 * dp] == 200 && d[3 * dp + 3 * 4] == 255,
          "nearest quadrants");
    NvBufSurfaceUnMap(dst, 0, -1);

    bp.composite_blend_flag |= NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
    bp.composite_blend_filter = NvBufSurfTransformInter_Bilinear;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "bilinear scale");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map bilinear result");
    d = plane0(dst, 0);
    CHECK(d[dp + 4] >= 71 && d[dp + 4] <= 73, "bilinear interior");
    NvBufSurfaceUnMap(dst, 0, -1);

    CHECK(NvBufSurfaceMap(src0, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map alpha-scale src0");
    CHECK(NvBufSurfaceMap(alpha, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map alpha-scale weights");
    fill_rgba(src0, 0, 255, 0, 0, 255);
    fill_gray8(alpha, 0, 0);
    uint8_t *weights = plane0(alpha, 0);
    uint32_t ap = alpha->surfaceList[0].planeParams.pitch[0];
    weights[1] = weights[ap] = weights[ap + 1] = 255;
    NvBufSurfaceUnMap(src0, 0, -1);
    NvBufSurfaceUnMap(alpha, 0, -1);
    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "scale weight image");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map scaled weights");
    d = plane0(dst, 0);
    CHECK(d[0] == 0 && d[2 * 4] == 255 && d[2 * dp] == 255, "alpha weight quadrants");
    NvBufSurfaceUnMap(dst, 0, -1);

    NvBufSurface *rgba_alpha = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(rgba_alpha != NULL, "RGBA weight allocation");
    if (rgba_alpha) {
        CHECK(NvBufSurfaceMap(rgba_alpha, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map RGBA weights");
        fill_rgba(rgba_alpha, 0, 9, 8, 7, 128);
        NvBufSurfaceUnMap(rgba_alpha, 0, -1);
        CHECK(NvBufSurfTransformCompositeBlend(src0, src1, rgba_alpha, dst, &bp) ==
                  NvBufSurfTransformError_Success,
              "RGBA alpha channel weights");
        CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map RGBA weight result");
        d = plane0(dst, 0);
        CHECK(d[0] == blend_u8(255, 0, 128), "RGBA alpha, not RGB, is weight");
        NvBufSurfaceUnMap(dst, 0, -1);
        NvBufSurfaceDestroy(rgba_alpha);
    }

    NvBufSurface *nv12_alpha = make_sys(2, 2, NVBUF_COLOR_FORMAT_NV12, 1);
    CHECK(nv12_alpha != NULL, "NV12 weight allocation");
    if (nv12_alpha) {
        CHECK(NvBufSurfaceMap(nv12_alpha, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map NV12 weights");
        NvBufSurfaceParams *np = &nv12_alpha->surfaceList[0];
        memset(np->mappedAddr.addr[0], 16, np->planeParams.psize[0]);
        memset(np->mappedAddr.addr[1], 128, np->planeParams.psize[1]);
        NvBufSurfaceUnMap(nv12_alpha, 0, -1);
        CHECK(NvBufSurfTransformCompositeBlend(src0, src1, nv12_alpha, dst, &bp) ==
                  NvBufSurfTransformError_Success,
              "legacy opaque NV12 weights");
        CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map NV12 weight result");
        d = plane0(dst, 0);
        CHECK(d[0] == 255, "NV12 without alpha uses opaque weight");
        NvBufSurfaceUnMap(dst, 0, -1);
        NvBufSurfaceDestroy(nv12_alpha);
    }

    bp.composite_blend_flag = 0;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "legacy zero-flag blend");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map zero-flag result");
    d = plane0(dst, 0);
    CHECK(d[0] == 0 && d[2 * 4] == 255, "zero-flag nearest weights");
    NvBufSurfaceUnMap(dst, 0, -1);

    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
    bp.composite_blend_filter = NvBufSurfTransformInter_Bilinear;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "filter-only legacy blend");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map filter-only result");
    d = plane0(dst, 0);
    CHECK(d[dp + 4] >= 110 && d[dp + 4] <= 112, "filter-only bilinear weight");
    NvBufSurfaceUnMap(dst, 0, -1);

    bp.composite_blend_filter = NvBufSurfTransformInter_Algo4;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "GPU ignored filter");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map ignored-filter result");
    d = plane0(dst, 0);
    CHECK(d[dp + 4] == 0, "ignored filter uses nearest");
    NvBufSurfaceUnMap(dst, 0, -1);
    for (int filter = NvBufSurfTransformInter_Algo1; filter <= NvBufSurfTransformInter_Algo3;
         ++filter) {
        bp.composite_blend_filter = (NvBufSurfTransform_Inter)filter;
        CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
                  NvBufSurfTransformError_Unsupported,
              "unimplemented blend filter");
    }
    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND | 0x80000000u;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Unsupported,
          "unknown blend flag");
    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
    bp.composite_blend_filter = (NvBufSurfTransform_Inter)99;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Invalid_Params,
          "invalid blend filter");
done:
    if (src0)
        NvBufSurfaceDestroy(src0);
    if (src1)
        NvBufSurfaceDestroy(src1);
    if (alpha)
        NvBufSurfaceDestroy(alpha);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

static void test_composite_blend_batch_selection(void)
{
    NvBufSurface *src0 = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurface *src1 = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurface *alpha = make_sys(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 2);
    NvBufSurface *dst = make_sys(2, 2, NVBUF_COLOR_FORMAT_RGBA, 2);
    uint32_t enabled[2] = {0, 1};
    NvBufSurfTransformCompositeBlendParams bp = {0};
    CHECK(src0 && src1 && alpha && dst, "blend batch alloc");
    if (!src0 || !src1 || !alpha || !dst)
        goto done;
    CHECK(NvBufSurfaceMap(src0, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map batch src0");
    CHECK(NvBufSurfaceMap(src1, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map batch src1");
    CHECK(NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map batch alpha");
    fill_rgba(src0, 0, 255, 0, 0, 255);
    fill_rgba(src0, 1, 0, 255, 0, 255);
    fill_rgba(src1, 0, 0, 0, 255, 255);
    fill_rgba(src1, 1, 0, 0, 255, 255);
    fill_gray8(alpha, 0, 0);
    fill_gray8(alpha, 1, 128);
    NvBufSurfaceUnMap(src0, -1, -1);
    NvBufSurfaceUnMap(src1, -1, -1);
    NvBufSurfaceUnMap(alpha, -1, -1);

    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
    bp.input_buf_count = 2;
    bp.perform_blending = enabled;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "batch blend");
    CHECK(NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ) == 0, "map batch result");
    uint8_t *a = plane0(dst, 0), *b = plane0(dst, 1);
    CHECK(a[0] == 255 && a[2] == 0, "batch 0 skips blend");
    CHECK(b[1] == blend_u8(255, 0, 128) && b[2] == blend_u8(0, 255, 128),
          "batch 1 blends independently");
    NvBufSurfaceUnMap(dst, -1, -1);
    src0->numFilled = src0->batchSize + 1;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Invalid_Params,
          "overfilled source batch");
    src0->numFilled = src0->batchSize;
done:
    if (src0)
        NvBufSurfaceDestroy(src0);
    if (src1)
        NvBufSurfaceDestroy(src1);
    if (alpha)
        NvBufSurfaceDestroy(alpha);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

static void test_unsupported_and_async(void)
{
    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurface *dst = make_sys(8, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfTransformCompositeBlend(src, src, src, dst, NULL) ==
              NvBufSurfTransformError_Invalid_Params,
          "blend NULL params");
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(NULL, dst, NULL) ==
              NvBufSurfTransformError_Invalid_Params,
          "multi blend NULL arguments");
    CHECK(NvBufSurfTransformSyncObjFromFile(-1, NULL, NULL) ==
              NvBufSurfTransformError_Invalid_Params,
          "from file: bad fd + NULL outs");

    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    fill_rgba(src, 0, 7, 8, 9, 255);
    fill_rgba(src, 1, 1, 2, 3, 255);
    NvBufSurfaceUnMap(src, -1, -1);

    NvBufSurfTransformRect sr[2];
    NvBufSurfTransformRect dr[2];
    memset(sr, 0, sizeof sr);
    memset(dr, 0, sizeof dr);
    sr[0].width = sr[0].height = 4;
    sr[1].width = sr[1].height = 4;
    dr[0].width = dr[0].height = 4;
    dr[1].left = 4;
    dr[1].width = dr[1].height = 4;
    NvBufSurfTransformCompositeParams cp;
    memset(&cp, 0, sizeof(cp));
    cp.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
    cp.input_buf_count = 2;
    cp.src_comp_rect = sr;
    cp.dst_comp_rect = dr;
    CHECK(NvBufSurfTransformComposite(src, dst, &cp) == NvBufSurfTransformError_Success,
          "composite");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map canvas");
    uint32_t pitch = dst->surfaceList[0].planeParams.pitch[0];
    uint8_t *c = plane0(dst, 0);
    CHECK(c[0] == 7 && c[1] == 8, "left tile");
    CHECK(c[4 * 4] == 1 && c[4 * 4 + 1] == 2, "right tile");
    (void)pitch;
    NvBufSurfaceUnMap(dst, -1, -1);

    NvBufSurfTransformSyncObj_t so = NULL;
    NvBufSurface *one_src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *one = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(one_src && one, "async pair");
    CHECK(NvBufSurfaceMap(one_src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map one");
    fill_rgba(one_src, 0, 7, 8, 9, 255);
    NvBufSurfaceUnMap(one_src, -1, -1);
    CHECK(NvBufSurfTransformAsync(one_src, one, &tp, &so) == NvBufSurfTransformError_Success,
          "async");
    CHECK(so != NULL, "sync obj");
    CHECK(NvBufSurfTransformSyncObjWait(so, 0) == NvBufSurfTransformError_Success, "wait");
    CHECK(NvBufSurfTransformSyncObjDestroy(&so) == NvBufSurfTransformError_Success, "destroy");
    CHECK(so == NULL, "cleared");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    NvBufSurfaceDestroy(one_src);
    NvBufSurfaceDestroy(one);
}

static void test_normalize_unsupported(void)
{
    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_NORMALIZE;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Unsupported, "normalize");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* Lowest free descriptor number right now (POSIX: dup returns the lowest). */
static int lowest_free_fd(int any_open_fd)
{
    int d = dup(any_open_fd);
    if (d >= 0)
        close(d);
    return d;
}

/* PORTING-MATRIX row: NvBufSurfTransformSyncObjFromFile — argument contract. */
static void test_syncobj_from_file_params(void)
{
    int p[2];
    CHECK(pipe(p) == 0, "pipe");
    NvBufSurfTransformSyncObj_t so = NULL;
    unsigned int n = 77;

    CHECK(NvBufSurfTransformSyncObjFromFile(-1, &so, &n) == NvBufSurfTransformError_Invalid_Params,
          "from file: fd -1");
    CHECK(so == NULL && n == 77, "from file: outs untouched on fd -1");
    CHECK(NvBufSurfTransformSyncObjFromFile(p[0], NULL, &n) ==
              NvBufSurfTransformError_Invalid_Params,
          "from file: NULL sync_obj");
    CHECK(NvBufSurfTransformSyncObjFromFile(p[0], &so, NULL) ==
              NvBufSurfTransformError_Invalid_Params,
          "from file: NULL num_sync_objs");
    CHECK(so == NULL, "from file: sync_obj untouched on NULL num");

    /* A descriptor number that is not open. */
    int closed_fd = p[1];
    close(p[1]);
    CHECK(NvBufSurfTransformSyncObjFromFile(closed_fd, &so, &n) ==
              NvBufSurfTransformError_Invalid_Params,
          "from file: closed fd");
    CHECK(so == NULL, "from file: sync_obj untouched on closed fd");
    close(p[0]);
}

/* FromFile → Wait (timeout honoured, then signalled) → Destroy; caller keeps its FD. */
static void test_syncobj_from_file_wait(void)
{
    int p[2];
    CHECK(pipe(p) == 0, "pipe");
    NvBufSurfTransformSyncObj_t so = NULL;
    unsigned int n = 0;
    CHECK(NvBufSurfTransformSyncObjFromFile(p[0], &so, &n) == NvBufSurfTransformError_Success,
          "from file: pipe fd");
    CHECK(so != NULL, "from file: object allocated");
    CHECK(n == 1, "from file: one sync object per fd");
    if (!so) {
        close(p[0]);
        close(p[1]);
        return;
    }

    /* Not signalled yet: a bounded wait must not report success. */
    CHECK(NvBufSurfTransformSyncObjWait(so, 0) != NvBufSurfTransformError_Success,
          "wait 0 on unsignalled fence");
    double t0 = now_ms();
    NvBufSurfTransform_Error e = NvBufSurfTransformSyncObjWait(so, 40);
    double dt = now_ms() - t0;
    CHECK(e != NvBufSurfTransformError_Success, "wait 40ms on unsignalled fence");
    CHECK(dt >= 30.0, "wait honours time_out (did not return early)");
    CHECK(dt < 5000.0, "wait honours time_out (did not hang)");

    /* Signal. */
    CHECK(write(p[1], "x", 1) == 1, "signal");
    CHECK(NvBufSurfTransformSyncObjWait(so, 0) == NvBufSurfTransformError_Success,
          "wait 0 after signal");
    CHECK(NvBufSurfTransformSyncObjWait(so, (uint32_t)-1) == NvBufSurfTransformError_Success,
          "wait infinite after signal");
    CHECK(NvBufSurfTransformSyncObjWait(so, (uint32_t)-1) == NvBufSurfTransformError_Success,
          "wait is repeatable");

    CHECK(NvBufSurfTransformSyncObjDestroy(&so) == NvBufSurfTransformError_Success, "destroy");
    CHECK(so == NULL, "destroy clears handle");

    /* The caller's descriptor is still theirs and still works. */
    CHECK(fcntl(p[0], F_GETFD) != -1, "caller fd still open after destroy");
    char c = 0;
    CHECK(read(p[0], &c, 1) == 1 && c == 'x', "caller fd still readable");
    close(p[0]);
    close(p[1]);
}

struct signal_later {
    int fd;
    int delay_ms;
};

static void *signal_later_fn(void *arg)
{
    struct signal_later *s = arg;
    struct timespec ts = {s->delay_ms / 1000, (long)(s->delay_ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
    if (write(s->fd, "y", 1) != 1)
        return (void *)1;
    return NULL;
}

/* An infinite wait (the (uint32_t)-1 DS call sites pass) blocks until the fence signals. */
static void test_syncobj_from_file_blocking_wait(void)
{
    int p[2];
    CHECK(pipe(p) == 0, "pipe");
    NvBufSurfTransformSyncObj_t so = NULL;
    unsigned int n = 0;
    CHECK(NvBufSurfTransformSyncObjFromFile(p[0], &so, &n) == NvBufSurfTransformError_Success,
          "from file");
    struct signal_later s = {p[1], 60};
    pthread_t th;
    CHECK(pthread_create(&th, NULL, signal_later_fn, &s) == 0, "thread");
    double t0 = now_ms();
    CHECK(NvBufSurfTransformSyncObjWait(so, (uint32_t)-1) == NvBufSurfTransformError_Success,
          "infinite wait returns success once signalled");
    CHECK(now_ms() - t0 >= 40.0, "infinite wait actually blocked until the signal");
    void *rv = NULL;
    pthread_join(th, &rv);
    CHECK(rv == NULL, "signaller wrote");
    CHECK(NvBufSurfTransformSyncObjDestroy(&so) == NvBufSurfTransformError_Success, "destroy");
    close(p[0]);
    close(p[1]);
}

/* FromFile + Destroy must not leak descriptors (or anything else observable). */
static void test_syncobj_from_file_no_fd_leak(void)
{
    int p[2];
    CHECK(pipe(p) == 0, "pipe");
    int before = lowest_free_fd(p[0]);
    int bad = 0;
    for (int i = 0; i < 64; i++) {
        NvBufSurfTransformSyncObj_t so = NULL;
        unsigned int n = 0;
        if (NvBufSurfTransformSyncObjFromFile(p[0], &so, &n) != NvBufSurfTransformError_Success)
            bad++;
        if (NvBufSurfTransformSyncObjDestroy(&so) != NvBufSurfTransformError_Success)
            bad++;
    }
    CHECK(bad == 0, "64x FromFile/Destroy succeed");
    CHECK(lowest_free_fd(p[0]) == before, "no fd leaked across 64 FromFile/Destroy");
    close(p[0]);
    close(p[1]);
}

/* Neighbouring sync-object contract on the host path. */
static void test_syncobj_host_async(void)
{
    CHECK(NvBufSurfTransformSyncObjWait(NULL, 0) == NvBufSurfTransformError_Invalid_Params,
          "wait NULL");
    CHECK(NvBufSurfTransformSyncObjDestroy(NULL) == NvBufSurfTransformError_Invalid_Params,
          "destroy NULL");
    NvBufSurfTransformSyncObj_t none = NULL;
    CHECK(NvBufSurfTransformSyncObjDestroy(&none) == NvBufSurfTransformError_Success,
          "destroy &NULL is a no-op");

    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    fill_rgba(src, 0, 11, 22, 33, 255);
    NvBufSurfaceUnMap(src, -1, -1);

    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    NvBufSurfTransformSyncObj_t so = NULL;
    CHECK(NvBufSurfTransformAsync(src, dst, &tp, &so) == NvBufSurfTransformError_Success, "async");
    CHECK(so != NULL, "async sync obj");
    CHECK(NvBufSurfTransformSyncObjWait(so, (uint32_t)-1) == NvBufSurfTransformError_Success,
          "async wait infinite");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst");
    uint8_t *d = plane0(dst, 0);
    CHECK(d[0] == 11 && d[1] == 22 && d[2] == 33, "async result visible after wait");
    NvBufSurfaceUnMap(dst, 0, 0);
    CHECK(NvBufSurfTransformSyncObjDestroy(&so) == NvBufSurfTransformError_Success,
          "async destroy");
    CHECK(so == NULL, "async destroy clears");

    NvBufSurfTransformRect sr;
    NvBufSurfTransformRect dr;
    memset(&sr, 0, sizeof(sr));
    memset(&dr, 0, sizeof(dr));
    sr.width = sr.height = dr.width = dr.height = 4;
    NvBufSurfTransformCompositeParams cp;
    memset(&cp, 0, sizeof(cp));
    cp.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
    cp.input_buf_count = 1;
    cp.src_comp_rect = &sr;
    cp.dst_comp_rect = &dr;
    CHECK(NvBufSurfTransformCompositeAsync(src, dst, &cp, &so) == NvBufSurfTransformError_Success,
          "composite async");
    CHECK(so != NULL, "composite async sync obj");
    CHECK(NvBufSurfTransformSyncObjWait(so, (uint32_t)-1) == NvBufSurfTransformError_Success,
          "composite async wait");
    CHECK(NvBufSurfTransformSyncObjDestroy(&so) == NvBufSurfTransformError_Success,
          "composite async destroy");
    CHECK(NvBufSurfTransformCompositeAsync(src, dst, &cp, NULL) == NvBufSurfTransformError_Success,
          "composite async null sync obj");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_composite_blend_extra_formats_and_edges(void)
{
    /* Exercise host blend with color_bg clamping (<0, >1), RGBA alpha channel,
     * bilinear vs nearest scaling, perform_blending=0 skip, and multiple color formats. */
    NvBufSurface *s0 = make_sys(4, 4, NVBUF_COLOR_FORMAT_BGR, 1);
    NvBufSurface *al = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    NvBufSurface *dst = make_sys(6, 6, NVBUF_COLOR_FORMAT_BGRA, 1);
    CHECK(s0 && al && dst, "extra blend surfaces");
    if (s0 && al && dst) {
        CHECK(NvBufSurfaceMap(s0, -1, -1, NVBUF_MAP_WRITE) == 0, "map s0");
        CHECK(NvBufSurfaceMap(al, -1, -1, NVBUF_MAP_WRITE) == 0, "map al");
        uint8_t *p0 = (uint8_t *)s0->surfaceList[0].mappedAddr.addr[0];
        uint32_t pitch0 = s0->surfaceList[0].planeParams.pitch[0];
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 4; x++) {
                uint8_t *px = p0 + y * pitch0 + x * 3;
                px[0] = 20;  /* B */
                px[1] = 100; /* G */
                px[2] = 200; /* R */
            }
        uint8_t *pa = (uint8_t *)al->surfaceList[0].mappedAddr.addr[0];
        uint32_t pitcha = al->surfaceList[0].planeParams.pitch[0];
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 4; x++) {
                uint8_t *px = pa + y * pitcha + x * 4;
                px[0] = 0;
                px[1] = 0;
                px[2] = 0;
                px[3] = 128; /* ~50% alpha from RGBA alpha channel */
            }
        NvBufSurfaceUnMap(s0, -1, -1);
        NvBufSurfaceUnMap(al, -1, -1);

        NvBufSurfTransform_ColorParams bg;
        memset(&bg, 0, sizeof bg);
        bg.red = -0.5;
        bg.green = 0.5;
        bg.blue = 1.5;
        bg.alpha = 1.0;
        NvBufSurfTransformCompositeBlendParams bp;
        memset(&bp, 0, sizeof bp);
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        bp.composite_blend_filter = NvBufSurfTransformInter_Bilinear;
        bp.input_buf_count = 1;
        bp.color_bg = &bg;
        CHECK(NvBufSurfTransformCompositeBlend(s0, NULL, al, dst, &bp) ==
                  NvBufSurfTransformError_Success,
              "blend BGR+RGBA-alpha+color_bg -> BGRA bilinear");
        CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map bgra dst");
        uint8_t *pd = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
        /* R=(200*128+0*127)/255=100, G=(100*128+128*127)/255=113, B=(20*128+255*127)/255=137 */
        CHECK(pd[2] >= 98 && pd[2] <= 102, "blended R clamped bg 0");
        CHECK(pd[1] >= 111 && pd[1] <= 116, "blended G");
        CHECK(pd[0] >= 135 && pd[0] <= 139, "blended B clamped bg 255");
        NvBufSurfaceUnMap(dst, 0, 0);

        /* Nearest filter + perform_blending=0 skip path copies s0 -> dst. */
        uint32_t no_blend[1] = {0};
        bp.composite_blend_filter = NvBufSurfTransformInter_Nearest;
        bp.perform_blending = no_blend;
        CHECK(NvBufSurfTransformCompositeBlend(s0, NULL, al, dst, &bp) ==
                  NvBufSurfTransformError_Success,
              "blend perform_blending=0 skip path");
        CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map skip dst");
        pd = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
        CHECK(pd[0] == 20 && pd[1] == 100 && pd[2] == 200, "skip path copied BGR->BGRA");
        NvBufSurfaceUnMap(dst, 0, 0);
    }
    if (s0)
        NvBufSurfaceDestroy(s0);
    if (al)
        NvBufSurfaceDestroy(al);
    if (dst)
        NvBufSurfaceDestroy(dst);

    /* NV12 + RGB + RGBx + BGRx host blend round-trip. */
    NvBufSurface *nv12 = make_sys(4, 4, NVBUF_COLOR_FORMAT_NV12, 1);
    NvBufSurface *rgb = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGB, 1);
    NvBufSurface *rgbx = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBx, 1);
    NvBufSurface *bgrx = make_sys(4, 4, NVBUF_COLOR_FORMAT_BGRx, 1);
    NvBufSurface *g8 = make_sys(4, 4, NVBUF_COLOR_FORMAT_GRAY8, 1);
    CHECK(nv12 && rgb && rgbx && bgrx && g8, "format blend surfaces");
    if (nv12 && rgb && rgbx && bgrx && g8) {
        CHECK(NvBufSurfaceMap(g8, 0, 0, NVBUF_MAP_WRITE) == 0, "map g8");
        memset(g8->surfaceList[0].mappedAddr.addr[0], 128, g8->surfaceList[0].dataSize);
        NvBufSurfaceUnMap(g8, 0, 0);
        NvBufSurfTransformCompositeBlendParams bp;
        memset(&bp, 0, sizeof bp);
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
        bp.input_buf_count = 1;
        CHECK(NvBufSurfTransformCompositeBlend(rgb, rgbx, g8, nv12, &bp) ==
                  NvBufSurfTransformError_Success,
              "blend RGB+RGBx -> NV12");
        CHECK(NvBufSurfTransformCompositeBlend(nv12, bgrx, g8, rgb, &bp) ==
                  NvBufSurfTransformError_Success,
              "blend NV12+BGRx -> RGB");
        CHECK(NvBufSurfTransformCompositeBlend(rgb, bgrx, g8, rgbx, &bp) ==
                  NvBufSurfTransformError_Success,
              "blend RGB+BGRx -> RGBx");
        CHECK(NvBufSurfTransformCompositeBlend(rgbx, rgb, g8, bgrx, &bp) ==
                  NvBufSurfTransformError_Success,
              "blend RGBx+RGB -> BGRx");
    }
    /* Packed 4-channel BGRA, ARGB, and ABGR -> RGBA conversions. */
    {
        const NvBufSurfaceColorFormat fmts[3] = {
            NVBUF_COLOR_FORMAT_BGRA,
            NVBUF_COLOR_FORMAT_ARGB,
            NVBUF_COLOR_FORMAT_ABGR,
        };
        NvBufSurface *dst = make_sys(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1);
        for (int i = 0; i < 3; i++) {
            NvBufSurface *s = make_sys(8, 8, fmts[i], 1);
            CHECK(s && dst, "alloc packed 4ch format");
            if (s && dst) {
                if (NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ_WRITE) == 0) {
                    uint8_t *p = plane0(s, 0);
                    uint32_t pitch = s->surfaceList[0].planeParams.pitch[0];
                    for (uint32_t y = 0; y < 8; y++)
                        for (uint32_t x = 0; x < 8; x++) {
                            p[y * pitch + x * 4 + 0] = 10;
                            p[y * pitch + x * 4 + 1] = 20;
                            p[y * pitch + x * 4 + 2] = 30;
                            p[y * pitch + x * 4 + 3] = 255;
                        }
                    NvBufSurfaceUnMap(s, -1, -1);
                }
                NvBufSurfTransformParams tp;
                memset(&tp, 0, sizeof tp);
                CHECK(NvBufSurfTransform(s, dst, &tp) == NvBufSurfTransformError_Success,
                      "packed 4ch -> RGBA transform");
            }
            if (s)
                NvBufSurfaceDestroy(s);
        }
        if (dst)
            NvBufSurfaceDestroy(dst);
    }

    if (nv12)
        NvBufSurfaceDestroy(nv12);
    if (rgb)
        NvBufSurfaceDestroy(rgb);
    if (rgbx)
        NvBufSurfaceDestroy(rgbx);
    if (bgrx)
        NvBufSurfaceDestroy(bgrx);
    if (g8)
        NvBufSurfaceDestroy(g8);
}

int main(void)
{
    test_null_and_session();
    test_identity_rgba();
    test_scale_nearest_and_crop();
    test_roi_error_and_flip();
    test_nv12_to_rgba();
    test_rgba_to_rgb_and_batch();
    test_composite_blend_host();
    test_composite_blend_gray8_luma();
    test_composite_blend_scale_and_validation();
    test_composite_blend_batch_selection();
    test_unsupported_and_async();
    test_normalize_unsupported();
    test_syncobj_from_file_params();
    test_syncobj_from_file_wait();
    test_syncobj_from_file_blocking_wait();
    test_syncobj_from_file_no_fd_leak();
    test_syncobj_host_async();
    test_composite_blend_extra_formats_and_edges();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbufsurftransform host: ok\n");
    return 0;
}
