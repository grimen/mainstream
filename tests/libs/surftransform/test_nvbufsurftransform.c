/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for libnvbufsurftransform.
 * Derived from includes/nvbufsurftransform.h BEFORE implementation.
 * Host path always; VIC / blend / Jetson-only APIs → Unsupported.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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

static void test_unsupported_and_async(void)
{
    NvBufSurface *src = make_sys(4, 4, NVBUF_COLOR_FORMAT_RGBA, 2);
    NvBufSurface *dst = make_sys(8, 4, NVBUF_COLOR_FORMAT_RGBA, 1);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfTransformCompositeBlend(src, src, src, dst, NULL) ==
              NvBufSurfTransformError_Unsupported,
          "blend");
    CHECK(NvBufSurfTransformMultiInputBufCompositeBlend(NULL, dst, NULL) ==
              NvBufSurfTransformError_Unsupported,
          "multi blend");
    CHECK(NvBufSurfTransformSyncObjFromFile(-1, NULL, NULL) == NvBufSurfTransformError_Unsupported,
          "from file");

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

int main(void)
{
    test_null_and_session();
    test_identity_rgba();
    test_scale_nearest_and_crop();
    test_roi_error_and_flip();
    test_nv12_to_rgba();
    test_rgba_to_rgb_and_batch();
    test_unsupported_and_async();
    test_normalize_unsupported();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbufsurftransform host: ok\n");
    return 0;
}
