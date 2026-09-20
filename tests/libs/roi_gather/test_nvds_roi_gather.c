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

int main(void)
{
    test_rejects();
    test_crop_resize_color();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_roi_gather host: ok\n");
    return 0;
}
