/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvds_roi_gather — from ROI-SECONDARY-DESIGN.md
 * (crop + resize packed batch) BEFORE implementation.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvbufsurface.h"
#include "nvds_roi_gather.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvBufSurface *make_rgba(uint32_t w, uint32_t h, uint32_t batch)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, batch, &p) != 0)
        return NULL;
    return s;
}

static void fill(NvBufSurface *s, uint32_t idx, uint8_t r, uint8_t g, uint8_t b)
{
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    uint8_t *p = (uint8_t *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    for (uint32_t y = 0; y < sp->height; y++)
        for (uint32_t x = 0; x < sp->width; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = 255;
        }
}

static void fill_rect(NvBufSurface *s, uint32_t idx, uint32_t l, uint32_t t, uint32_t w, uint32_t h,
                      uint8_t r, uint8_t g, uint8_t b)
{
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    uint8_t *p = (uint8_t *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    for (uint32_t y = t; y < t + h && y < sp->height; y++)
        for (uint32_t x = l; x < l + w && x < sp->width; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = 255;
        }
}

static void test_rejects(void)
{
    CHECK(nvds_roi_gather(NULL, 0, NULL, 0, NULL, 1) == -1, "null");

    NvBufSurface *src = make_rgba(8, 8, 1);
    NvBufSurface *dst = make_rgba(4, 4, 1);
    NvBufSurface *nv12 = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof p);
    p.width = 8;
    p.height = 8;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&nv12, 1, &p) == 0, "nv12 alloc");
    CHECK(src && dst && nv12, "reject surfaces");
    if (src && dst && nv12) {
        NvDsRoiBox box = {0, 0, 4, 4};
        CHECK(nvds_roi_gather(src, 0, &box, 0, dst, 1) == -1, "num_rois 0");
        CHECK(nvds_roi_gather(src, 0, NULL, 1, dst, 1) == -1, "null rois");
        CHECK(nvds_roi_gather(src, 1, &box, 1, dst, 1) == -1, "src_index OOB");
        CHECK(nvds_roi_gather(nv12, 0, &box, 1, dst, 1) == -1, "non-RGBA src rejected");
        CHECK(nvds_roi_gather(src, 0, &box, 1, nv12, 1) == -1, "non-RGBA dst rejected");

        /* Simulated device surfaces with mismatched or overflowing gpuId. */
        NvBufSurface dev_src = *src;
        NvBufSurface dev_dst = *dst;
        dev_src.memType = NVBUF_MEM_CUDA_DEVICE;
        dev_dst.memType = NVBUF_MEM_CUDA_DEVICE;
        dev_src.gpuId = 0;
        dev_dst.gpuId = 1;
        CHECK(nvds_roi_gather(&dev_src, 0, &box, 1, &dev_dst, 1) == -1,
              "mismatched device gpuId rejected");
        dev_dst.gpuId = 0;
        dev_src.gpuId = UINT32_MAX;
        CHECK(nvds_roi_gather(&dev_src, 0, &box, 1, &dev_dst, 1) == -1,
              "overflowing gpuId rejected");
    }
    if (nv12)
        NvBufSurfaceDestroy(nv12);
    if (src)
        NvBufSurfaceDestroy(src);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

static void test_bilinear_and_nearest_multipixel(void)
{
    NvBufSurface *src = make_rgba(8, 8, 1);
    NvBufSurface *dst = make_rgba(5, 3, 1);
    CHECK(src && dst, "multipixel surfaces");
    if (!src || !dst)
        return;
    CHECK(NvBufSurfaceMap(src, 0, 0, NVBUF_MAP_READ_WRITE) == 0, "map mp src");
    fill(src, 0, 0, 0, 0);
    uint8_t *s = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
    /* 2x2 crop at (2, 2): corners (0,40,80,120), (40,80,120,160), (80,120,160,200),
     * (120,160,200,240). */
    const uint8_t c[4][4] = {
        {0, 40, 80, 120}, {40, 80, 120, 160}, {80, 120, 160, 200}, {120, 160, 200, 240}};
    memcpy(s + 2 * pitch + 2 * 4, c[0], 4);
    memcpy(s + 2 * pitch + 3 * 4, c[1], 4);
    memcpy(s + 3 * pitch + 2 * 4, c[2], 4);
    memcpy(s + 3 * pitch + 3 * 4, c[3], 4);
    CHECK(NvBufSurfaceUnMap(src, 0, 0) == 0, "unmap mp src");

    NvDsRoiBox box = {2, 2, 2, 2};
    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 1) == 0, "bilinear 2x2->5x3");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map mp bilinear dst");
    const uint8_t *d = (const uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    uint32_t dpitch = dst->surfaceList[0].planeParams.pitch[0];
    const uint8_t center[4] = {60, 100, 140, 180};
    CHECK(memcmp(d + 1 * dpitch + 2 * 4, center, 4) == 0, "bilinear center averages 4 corners");
    CHECK(memcmp(d + 0 * dpitch + 0 * 4, c[0], 4) == 0, "bilinear top-left clamps inside crop");
    CHECK(memcmp(d + 2 * dpitch + 4 * 4, c[3], 4) == 0, "bilinear bottom-right clamps inside crop");
    CHECK(NvBufSurfaceUnMap(dst, 0, 0) == 0, "unmap mp bilinear dst");

    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 0) == 0, "nearest 2x2->5x3");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map mp nearest dst");
    d = (const uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    CHECK(memcmp(d + 0 * dpitch + 0 * 4, c[0], 4) == 0, "nearest top-left");
    CHECK(memcmp(d + 2 * dpitch + 4 * 4, c[3], 4) == 0, "nearest bottom-right");
    CHECK(NvBufSurfaceUnMap(dst, 0, 0) == 0, "unmap mp nearest dst");

    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_crop_resize_color(void)
{
    NvBufSurface *src = make_rgba(32, 32, 1);
    NvBufSurface *dst = make_rgba(8, 8, 2);
    CHECK(src && dst, "alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map src");
    fill(src, 0, 0, 0, 0);
    fill_rect(src, 0, 4, 4, 8, 8, 200, 10, 10);
    fill_rect(src, 0, 20, 4, 8, 8, 10, 200, 10);
    NvBufSurfaceUnMap(src, -1, -1);

    NvDsRoiBox rois[2];
    memset(rois, 0, sizeof rois);
    rois[0].left = 4;
    rois[0].top = 4;
    rois[0].width = 8;
    rois[0].height = 8;
    rois[1].left = 20;
    rois[1].top = 4;
    rois[1].width = 8;
    rois[1].height = 8;
    CHECK(nvds_roi_gather(src, 0, rois, 2, dst, 1) == 0, "gather");
    CHECK(NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ) == 0, "map dst");
    uint8_t *a = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    uint8_t *b = (uint8_t *)dst->surfaceList[1].mappedAddr.addr[0];
    CHECK(a[0] > 150 && a[1] < 40, "roi0 red");
    CHECK(b[1] > 150 && b[0] < 40, "roi1 green");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static void test_single_pixel_roi_and_invalid_boxes(void)
{
    NvBufSurface *src = make_rgba(4, 4, 1);
    NvBufSurface *dst = make_rgba(5, 3, 2);
    CHECK(src && dst, "single-pixel surfaces");
    if (!src || !dst)
        return;
    CHECK(NvBufSurfaceMap(src, 0, 0, NVBUF_MAP_READ_WRITE) == 0, "map single-pixel source");
    fill(src, 0, 200, 20, 30);
    uint8_t *s = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
    uint8_t *selected = s + pitch + 4;
    selected[0] = 17;
    selected[1] = 93;
    selected[2] = 151;
    selected[3] = 77;
    CHECK(NvBufSurfaceUnMap(src, 0, 0) == 0, "unmap single-pixel source");

    NvDsRoiBox box = {1, 1, 1, 1};
    for (int bilinear = 0; bilinear <= 1; bilinear++) {
        CHECK(nvds_roi_gather(src, 0, &box, 1, dst, bilinear) == 0, "single-pixel crop resize");
        CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map single-pixel result");
        const NvBufSurfaceParams *dp = &dst->surfaceList[0];
        const uint8_t *d = (const uint8_t *)dp->mappedAddr.addr[0];
        for (uint32_t y = 0; y < dp->height; y++)
            for (uint32_t x = 0; x < dp->width; x++) {
                const uint8_t *px = d + y * dp->planeParams.pitch[0] + x * 4;
                CHECK(px[0] == 17 && px[1] == 93 && px[2] == 151 && px[3] == 77,
                      "crop must not sample outside its one-pixel bounds");
            }
        CHECK(NvBufSurfaceUnMap(dst, 0, 0) == 0, "unmap single-pixel result");
    }

    const NvDsRoiBox bad[] = {
        {UINT32_MAX, 0, 2, 1}, {0, UINT32_MAX, 1, 2}, {4, 0, 1, 1}, {0, 0, 0, 1}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(nvds_roi_gather(src, 0, &bad[i], 1, dst, 1) == -1,
              "out-of-frame or wrapped ROI rejected");
    CHECK(nvds_roi_gather(src, 0, &box, 3, dst, 1) == -1, "batch capacity enforced");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

int main(void)
{
    test_rejects();
    test_crop_resize_color();
    test_single_pixel_roi_and_invalid_boxes();
    test_bilinear_and_nearest_multipixel();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_roi_gather host: ok\n");
    return 0;
}
