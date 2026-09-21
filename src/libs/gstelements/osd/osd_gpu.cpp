/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host wrapper around A3 HIP drawBoundingBox kernels plus a HIP glyph
 * atlas blit. Does not edit src/utils/nvll_osd_hip/.
 */
#include "osd_gpu.h"
#include "osd_gpu_text.h"
#include "osd_text.h"

#include "drawBbox.h"

#include <hip/hip_runtime.h>
#include <stdlib.h>
#include <string.h>

#define OSD_GPU_MAX_BLITS 1024

int osd_gpu_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n > 0;
}

static uint8_t *g_atlas_dev;
static int g_atlas_w;
static int g_atlas_h;

static int ensure_atlas(void)
{
    unsigned char host[OSD_ATLAS_WIDTH * OSD_ATLAS_HEIGHT];
    int w = 0, h = 0;
    if (g_atlas_dev)
        return 0;
    osd_text_atlas_a8(host, &w, &h);
    if (w <= 0 || h <= 0)
        return -1;
    if (hipMalloc((void **)&g_atlas_dev, (size_t)w * (size_t)h) != hipSuccess) {
        g_atlas_dev = NULL;
        return -1;
    }
    if (hipMemcpy(g_atlas_dev, host, (size_t)w * (size_t)h, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(g_atlas_dev);
        g_atlas_dev = NULL;
        return -1;
    }
    g_atlas_w = w;
    g_atlas_h = h;
    return 0;
}

int osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                      const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    uint8_t *dev = NULL;
    size_t pitch = (size_t)w * 4;
    unsigned char *packed = NULL;
    int need_pack = stride != (int)pitch;
    OsdTextBlit blits[OSD_GPU_MAX_BLITS];
    int nblits = 0;
    OsdTextBlit *dev_blits = NULL;

    if (!rgba || w <= 0 || h <= 0)
        return -1;
    if ((n <= 0 || !rects) && (nt <= 0 || !texts))
        return 0;
    if (n < 0)
        n = 0;
    if (nt < 0)
        nt = 0;
    if (hipSetDevice(gpu_id) != hipSuccess)
        return -1;

    if (need_pack) {
        packed = (unsigned char *)malloc(pitch * (size_t)h);
        if (!packed)
            return -1;
        for (int y = 0; y < h; y++)
            memcpy(packed + (size_t)y * pitch, rgba + (size_t)y * (size_t)stride, pitch);
    }

    if (hipMalloc((void **)&dev, pitch * (size_t)h) != hipSuccess) {
        free(packed);
        return -1;
    }
    const unsigned char *src = packed ? packed : rgba;
    if (hipMemcpy(dev, src, pitch * (size_t)h, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }

    hipStream_t stream = 0;
    for (int i = 0; i < n && rects; i++) {
        const OsdGpuRect *r = &rects[i];
        if (r->has_fill)
            bboxAlphaFill_cuda(dev, w, h, (int)pitch, r->x0, r->y0, r->x1, r->y1, r->fr, r->fg,
                               r->fb, r->fa, stream);
        if (r->border_width == 0)
            continue;
        if (r->a >= 0.999f)
            drawBoundingBox_cuda_unit_alpha(dev, w, h, (int)pitch, r->x0, r->y0, r->x1, r->y1,
                                            stream, r->r, r->g, r->b, r->border_width);
        else
            drawBoundingBox_cuda(dev, w, h, (int)pitch, r->x0, r->y0, r->x1, r->y1, stream, r->r,
                                 r->g, r->b, r->a, r->border_width);
    }

    if (nt > 0 && texts) {
        if (ensure_atlas() != 0) {
            (void)hipFree(dev);
            free(packed);
            return -1;
        }
        for (int i = 0; i < nt; i++) {
            const OsdGpuText *tp = &texts[i];
            OsdTextSpec spec;
            memset(&spec, 0, sizeof(spec));
            spec.x = tp->x;
            spec.y = tp->y;
            spec.text = tp->text;
            spec.font_size = tp->font_size;
            spec.r = tp->r;
            spec.g = tp->g;
            spec.b = tp->b;
            spec.a = tp->a;
            spec.has_bg = tp->has_bg;
            spec.br = tp->br;
            spec.bg = tp->bg;
            spec.bb = tp->bb;
            spec.ba = tp->ba;
            if (tp->has_bg) {
                int x0, y0, x1, y1;
                osd_text_bounds(&spec, &x0, &y0, &x1, &y1);
                bboxAlphaFill_cuda(dev, w, h, (int)pitch, x0, y0, x1, y1, tp->br, tp->bg, tp->bb,
                                   tp->ba, stream);
            }
            nblits += osd_text_layout(&spec, blits + nblits, OSD_GPU_MAX_BLITS - nblits);
        }
        if (nblits > 0) {
            if (hipMalloc((void **)&dev_blits, sizeof(OsdTextBlit) * (size_t)nblits) !=
                hipSuccess) {
                (void)hipFree(dev);
                free(packed);
                return -1;
            }
            if (hipMemcpy(dev_blits, blits, sizeof(OsdTextBlit) * (size_t)nblits,
                          hipMemcpyHostToDevice) != hipSuccess) {
                (void)hipFree(dev_blits);
                (void)hipFree(dev);
                free(packed);
                return -1;
            }
            osd_gpu_blit_glyphs(dev, w, h, (int)pitch, g_atlas_dev, g_atlas_w, g_atlas_h, dev_blits,
                                nblits, stream);
        }
    }

    if (hipDeviceSynchronize() != hipSuccess) {
        (void)hipFree(dev_blits);
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    unsigned char *dst = packed ? packed : rgba;
    if (hipMemcpy(dst, dev, pitch * (size_t)h, hipMemcpyDeviceToHost) != hipSuccess) {
        (void)hipFree(dev_blits);
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    (void)hipFree(dev_blits);
    (void)hipFree(dev);
    if (packed) {
        for (int y = 0; y < h; y++)
            memcpy(rgba + (size_t)y * (size_t)stride, packed + (size_t)y * pitch, pitch);
        free(packed);
    }
    return 0;
}
