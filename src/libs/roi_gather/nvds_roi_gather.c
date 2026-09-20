/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Packed ROI gather (crop+resize) for secondary inference.
 * Contract: docs/research/ROI-SECONDARY-DESIGN.md; API nvds_roi_gather.h
 */
#include "nvds_roi_gather.h"

#include <string.h>

#ifdef MAINSTREAM_HAVE_HIP
int nvds_roi_gather_hip(const uint8_t *src, int src_pitch, int src_w, int src_h, int left, int top,
                        int crop_w, int crop_h, uint8_t *dst, int dst_pitch, int dst_w, int dst_h,
                        int bilinear);
#endif

static uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static void gather_host(const uint8_t *src, int src_pitch, int src_w, int src_h, NvDsRoiBox box,
                        uint8_t *dst, int dst_pitch, int dst_w, int dst_h, int bilinear)
{
    for (int y = 0; y < dst_h; y++) {
        for (int x = 0; x < dst_w; x++) {
            uint8_t *px = dst + y * dst_pitch + x * 4;
            if (!bilinear) {
                int sx = (int)box.left + (x * (int)box.width) / (dst_w > 0 ? dst_w : 1);
                int sy = (int)box.top + (y * (int)box.height) / (dst_h > 0 ? dst_h : 1);
                if (sx < 0)
                    sx = 0;
                if (sy < 0)
                    sy = 0;
                if (sx >= src_w)
                    sx = src_w - 1;
                if (sy >= src_h)
                    sy = src_h - 1;
                const uint8_t *s = src + sy * src_pitch + sx * 4;
                memcpy(px, s, 4);
            }
            else {
                float fx = (float)box.left +
                           ((float)x + 0.5f) * (float)box.width / (float)(dst_w > 0 ? dst_w : 1) -
                           0.5f;
                float fy = (float)box.top +
                           ((float)y + 0.5f) * (float)box.height / (float)(dst_h > 0 ? dst_h : 1) -
                           0.5f;
                int x0 = (int)fx;
                int y0 = (int)fy;
                float tx = fx - (float)x0;
                float ty = fy - (float)y0;
                int x1 = x0 + 1;
                int y1 = y0 + 1;
                if (x0 < 0)
                    x0 = 0;
                if (y0 < 0)
                    y0 = 0;
                if (x1 < 0)
                    x1 = 0;
                if (y1 < 0)
                    y1 = 0;
                if (x0 >= src_w)
                    x0 = src_w - 1;
                if (x1 >= src_w)
                    x1 = src_w - 1;
                if (y0 >= src_h)
                    y0 = src_h - 1;
                if (y1 >= src_h)
                    y1 = src_h - 1;
                const uint8_t *s00 = src + y0 * src_pitch + x0 * 4;
                const uint8_t *s10 = src + y0 * src_pitch + x1 * 4;
                const uint8_t *s01 = src + y1 * src_pitch + x0 * 4;
                const uint8_t *s11 = src + y1 * src_pitch + x1 * 4;
                for (int c = 0; c < 4; c++)
                    px[c] = clampu8((int)((1 - tx) * (1 - ty) * s00[c] + tx * (1 - ty) * s10[c] +
                                          (1 - tx) * ty * s01[c] + tx * ty * s11[c]));
            }
        }
    }
}

int nvds_roi_gather(NvBufSurface *src, uint32_t src_index, const NvDsRoiBox *rois,
                    uint32_t num_rois, NvBufSurface *dst, int bilinear)
{
    if (!src || !dst || !src->surfaceList || !dst->surfaceList)
        return -1;
    if (num_rois == 0 || !rois)
        return -1;
    if (src_index >= src->batchSize || num_rois > dst->batchSize)
        return -1;
    if (src->surfaceList[src_index].colorFormat != NVBUF_COLOR_FORMAT_RGBA)
        return -1;
    if (NvBufSurfaceMap(src, (int)src_index, 0, NVBUF_MAP_READ) != 0)
        return -1;
    if (NvBufSurfaceMap(dst, -1, 0, NVBUF_MAP_READ_WRITE) != 0) {
        NvBufSurfaceUnMap(src, (int)src_index, 0);
        return -1;
    }
    const NvBufSurfaceParams *sp = &src->surfaceList[src_index];
    const uint8_t *s0 = (const uint8_t *)sp->mappedAddr.addr[0];
    int src_pitch = (int)sp->planeParams.pitch[0];
    int src_w = (int)sp->width;
    int src_h = (int)sp->height;
    for (uint32_t i = 0; i < num_rois; i++) {
        if (dst->surfaceList[i].colorFormat != NVBUF_COLOR_FORMAT_RGBA) {
            NvBufSurfaceUnMap(src, (int)src_index, 0);
            NvBufSurfaceUnMap(dst, -1, 0);
            return -1;
        }
        NvDsRoiBox box = rois[i];
        if (box.width == 0 || box.height == 0 || box.left + box.width > sp->width ||
            box.top + box.height > sp->height) {
            NvBufSurfaceUnMap(src, (int)src_index, 0);
            NvBufSurfaceUnMap(dst, -1, 0);
            return -1;
        }
        uint8_t *d0 = (uint8_t *)dst->surfaceList[i].mappedAddr.addr[0];
        int dst_pitch = (int)dst->surfaceList[i].planeParams.pitch[0];
        int dw = (int)dst->surfaceList[i].width;
        int dh = (int)dst->surfaceList[i].height;
        int used_hip = 0;
#ifdef MAINSTREAM_HAVE_HIP
        if (nvds_roi_gather_hip(s0, src_pitch, src_w, src_h, (int)box.left, (int)box.top,
                                (int)box.width, (int)box.height, d0, dst_pitch, dw, dh,
                                bilinear) == 0)
            used_hip = 1;
#endif
        if (!used_hip)
            gather_host(s0, src_pitch, src_w, src_h, box, d0, dst_pitch, dw, dh, bilinear);
    }
    NvBufSurfaceUnMap(src, (int)src_index, 0);
    NvBufSurfaceUnMap(dst, -1, 0);
    return 0;
}
