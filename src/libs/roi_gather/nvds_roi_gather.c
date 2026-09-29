/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Packed ROI gather (crop+resize) for secondary inference.
 * Contract: docs/research/ROI-SECONDARY-DESIGN.md; API nvds_roi_gather.h
 */
#include "nvds_roi_gather.h"

#include <limits.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_HIP
int nvds_roi_gather_hip(const uint8_t *src, int src_pitch, int src_w, int src_h, int left, int top,
                        int crop_w, int crop_h, uint8_t *dst, int dst_pitch, int dst_w, int dst_h,
                        int bilinear, int src_device, int dst_device, int gpu_id);
#endif

static uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static void gather_host(const uint8_t *src, int src_pitch, NvDsRoiBox box, uint8_t *dst,
                        int dst_pitch, int dst_w, int dst_h, int bilinear)
{
    for (int y = 0; y < dst_h; y++) {
        for (int x = 0; x < dst_w; x++) {
            uint8_t *px = dst + (size_t)y * dst_pitch + x * 4;
            if (!bilinear) {
                int sx = (int)box.left + (int)(((int64_t)x * box.width) / dst_w);
                int sy = (int)box.top + (int)(((int64_t)y * box.height) / dst_h);
                if (sx >= (int)(box.left + box.width))
                    sx = (int)(box.left + box.width - 1);
                if (sy >= (int)(box.top + box.height))
                    sy = (int)(box.top + box.height - 1);
                const uint8_t *s = src + (size_t)sy * src_pitch + sx * 4;
                memcpy(px, s, 4);
            }
            else {
                float fx =
                    (float)box.left + ((float)x + 0.5f) * (float)box.width / (float)dst_w - 0.5f;
                float fy =
                    (float)box.top + ((float)y + 0.5f) * (float)box.height / (float)dst_h - 0.5f;
                if (fx < (float)box.left)
                    fx = (float)box.left;
                if (fy < (float)box.top)
                    fy = (float)box.top;
                if (fx > (float)(box.left + box.width - 1))
                    fx = (float)(box.left + box.width - 1);
                if (fy > (float)(box.top + box.height - 1))
                    fy = (float)(box.top + box.height - 1);
                int x0 = (int)fx;
                int y0 = (int)fy;
                float tx = fx - (float)x0;
                float ty = fy - (float)y0;
                int x1 = x0 + 1;
                int y1 = y0 + 1;
                if (x1 >= (int)(box.left + box.width))
                    x1 = (int)(box.left + box.width - 1);
                if (y1 >= (int)(box.top + box.height))
                    y1 = (int)(box.top + box.height - 1);
                const uint8_t *s00 = src + (size_t)y0 * src_pitch + x0 * 4;
                const uint8_t *s10 = src + (size_t)y0 * src_pitch + x1 * 4;
                const uint8_t *s01 = src + (size_t)y1 * src_pitch + x0 * 4;
                const uint8_t *s11 = src + (size_t)y1 * src_pitch + x1 * 4;
                for (int c = 0; c < 4; c++)
                    px[c] = clampu8((int)((1 - tx) * (1 - ty) * s00[c] + tx * (1 - ty) * s10[c] +
                                          (1 - tx) * ty * s01[c] + tx * ty * s11[c]));
            }
        }
    }
}

static int valid_rgba_plane(const NvBufSurfaceParams *p)
{
    return p->colorFormat == NVBUF_COLOR_FORMAT_RGBA && p->layout == NVBUF_LAYOUT_PITCH &&
           p->width > 0 && p->height > 0 && p->width <= INT_MAX && p->height <= INT_MAX &&
           p->planeParams.num_planes == 1 && p->planeParams.pitch[0] <= INT_MAX &&
           (uint64_t)p->planeParams.pitch[0] >= (uint64_t)p->width * 4 &&
           (uint64_t)p->dataSize >= (uint64_t)p->planeParams.pitch[0] * p->height;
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
    const NvBufSurfaceParams *sp = &src->surfaceList[src_index];
    if (!valid_rgba_plane(sp))
        return -1;
    for (uint32_t i = 0; i < num_rois; i++) {
        const NvBufSurfaceParams *dp = &dst->surfaceList[i];
        const NvDsRoiBox box = rois[i];
        if (!valid_rgba_plane(dp) || box.width == 0 || box.height == 0 || box.left >= sp->width ||
            box.top >= sp->height || box.width > sp->width - box.left ||
            box.height > sp->height - box.top)
            return -1;
    }
    const int src_device = src->memType == NVBUF_MEM_CUDA_DEVICE;
    const int dst_device = dst->memType == NVBUF_MEM_CUDA_DEVICE;
#ifndef MAINSTREAM_HAVE_HIP
    if (src_device || dst_device)
        return -1;
#endif
    if ((src_device && src->gpuId > INT_MAX) || (dst_device && dst->gpuId > INT_MAX) ||
        (src_device && dst_device && src->gpuId != dst->gpuId))
        return -1;
    if ((src_device ? NvBufSurfaceMapCudaBuffer(src, (int)src_index)
                    : NvBufSurfaceMap(src, (int)src_index, 0, NVBUF_MAP_READ)) != 0)
        return -1;
    if ((dst_device ? NvBufSurfaceMapCudaBuffer(dst, -1)
                    : NvBufSurfaceMap(dst, -1, 0, NVBUF_MAP_READ_WRITE)) != 0) {
        if (src_device)
            NvBufSurfaceUnMapCudaBuffer(src, (int)src_index);
        else
            NvBufSurfaceUnMap(src, (int)src_index, 0);
        return -1;
    }
    const uint8_t *s0 =
        (const uint8_t *)(src_device ? sp->mappedAddr.cudaPtr : sp->mappedAddr.addr[0]);
    int src_pitch = (int)sp->planeParams.pitch[0];
#ifdef MAINSTREAM_HAVE_HIP
    int src_w = (int)sp->width;
    int src_h = (int)sp->height;
#endif
    int rc = 0;
    for (uint32_t i = 0; i < num_rois; i++) {
        NvDsRoiBox box = rois[i];
        uint8_t *d0 = (uint8_t *)(dst_device ? dst->surfaceList[i].mappedAddr.cudaPtr
                                             : dst->surfaceList[i].mappedAddr.addr[0]);
        int dst_pitch = (int)dst->surfaceList[i].planeParams.pitch[0];
        int dw = (int)dst->surfaceList[i].width;
        int dh = (int)dst->surfaceList[i].height;
        if (!s0 || !d0) {
            rc = -1;
            break;
        }
        int used_hip = 0;
#ifdef MAINSTREAM_HAVE_HIP
        if (nvds_roi_gather_hip(s0, src_pitch, src_w, src_h, (int)box.left, (int)box.top,
                                (int)box.width, (int)box.height, d0, dst_pitch, dw, dh, bilinear,
                                src_device, dst_device,
                                (int)(dst_device ? dst->gpuId : src->gpuId)) == 0)
            used_hip = 1;
#endif
        if (!used_hip && (src_device || dst_device)) {
            rc = -1;
            break;
        }
        if (!used_hip)
            gather_host(s0, src_pitch, box, d0, dst_pitch, dw, dh, bilinear);
    }
    if ((src_device ? NvBufSurfaceUnMapCudaBuffer(src, (int)src_index)
                    : NvBufSurfaceUnMap(src, (int)src_index, 0)) != 0)
        rc = -1;
    if ((dst_device ? NvBufSurfaceUnMapCudaBuffer(dst, -1) : NvBufSurfaceUnMap(dst, -1, 0)) != 0)
        rc = -1;
    return rc;
}
