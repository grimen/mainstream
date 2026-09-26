/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP batch-compose: copy/scale each sink frame into a CUDA_DEVICE batch slot.
 * D2D when the input already has a CUDA_DEVICE NvBufSurface; H2D only for
 * host-mapped inputs. Dest is never NvBufSurfaceMap'd for a host memcpy.
 */
#include "mux_hip.h"
#include "mux_blit.h"

#include <hip/hip_runtime.h>
#include <stdlib.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_VA
#ifdef __cplusplus
extern "C" {
#endif
#include "nvbufsurface_priv.h"
#ifdef __cplusplus
}
#endif
#endif

static guint64 g_h2d;
static guint64 g_d2h;

extern "C" guint64 gst_nv_mux_hip_h2d_count(void)
{
    return g_h2d;
}

extern "C" guint64 gst_nv_mux_hip_d2h_count(void)
{
    return g_d2h;
}

extern "C" gboolean gst_nv_mux_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

static hipError_t counted_memcpy2d(void *dst, size_t dpitch, const void *src, size_t spitch,
                                   size_t width, size_t height, hipMemcpyKind k)
{
    if (k == hipMemcpyHostToDevice)
        g_h2d++;
    else if (k == hipMemcpyDeviceToHost)
        g_d2h++;
    return hipMemcpy2D(dst, dpitch, src, spitch, width, height, k);
}

/* Nearest-neighbor plane scale (same integer map as host mux_blit). */
__global__ void mux_nn_plane(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst,
                             int dpitch, int dw, int dh, int bpp)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dw || y >= dh)
        return;
    int sx = (dw > 0) ? (x * sw / dw) : 0;
    int sy = (dh > 0) ? (y * sh / dh) : 0;
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= sw)
        sx = sw - 1;
    if (sy >= sh)
        sy = sh - 1;
    const uint8_t *s = src + sy * spitch + sx * bpp;
    uint8_t *d = dst + y * dpitch + x * bpp;
    for (int i = 0; i < bpp; i++)
        d[i] = s[i];
}

static gboolean launch_nn(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst, int dpitch,
                          int dw, int dh, int bpp)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || bpp <= 0)
        return FALSE;
    dim3 block(16, 16);
    dim3 grid((unsigned)((dw + 15) / 16), (unsigned)((dh + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(mux_nn_plane, grid, block, 0, 0, src, spitch, sw, sh, dst, dpitch, dw, dh,
                       bpp);
    return hipGetLastError() == hipSuccess;
}

#define MUX_HIP_SCRATCH 4

typedef struct {
    void *ptr[MUX_HIP_SCRATCH];
    size_t cap[MUX_HIP_SCRATCH];
} MuxHipScratch;

static MuxHipScratch *scratch_get(void)
{
    static MuxHipScratch s;
    return &s;
}

static gboolean scratch_buf(size_t bytes, int slot, void **out)
{
    MuxHipScratch *s = scratch_get();
    if (!out || slot < 0 || slot >= MUX_HIP_SCRATCH)
        return FALSE;
    if (bytes == 0)
        bytes = 1;
    if (s->ptr[slot] && s->cap[slot] >= bytes) {
        *out = s->ptr[slot];
        return TRUE;
    }
    if (s->ptr[slot]) {
        (void)hipFree(s->ptr[slot]);
        s->ptr[slot] = NULL;
        s->cap[slot] = 0;
    }
    if (hipMalloc(&s->ptr[slot], bytes) != hipSuccess) {
        s->ptr[slot] = NULL;
        s->cap[slot] = 0;
        return FALSE;
    }
    s->cap[slot] = bytes;
    *out = s->ptr[slot];
    return TRUE;
}

static gboolean hip_acquire_planes(NvBufSurface *surf, guint idx, void **p0, void **p1, void **p2)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (p0)
        *p0 = NULL;
    if (p1)
        *p1 = NULL;
    if (p2)
        *p2 = NULL;
    if (!surf || !surf->surfaceList || idx >= surf->batchSize || !p0)
        return FALSE;
    sp = &surf->surfaceList[idx];
#ifdef MAINSTREAM_HAVE_VA
    {
        NvBufBatch *b = nvbuf_batch_from_pub(surf);
        if (b && idx < b->nitem && b->items[idx].va) {
            NvVaSurface *va = b->items[idx].va;
            if (nv_va_surface_hip_acquire(va, p0, 0) != NV_VA_OK || !*p0)
                return FALSE;
            if (sp->planeParams.num_planes > 1 && p1)
                (void)nv_va_surface_hip_acquire(va, p1, 1);
            if (sp->planeParams.num_planes > 2 && p2)
                (void)nv_va_surface_hip_acquire(va, p2, 2);
            return TRUE;
        }
    }
#endif
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(surf, (int)idx) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return FALSE;
    *p0 = base + sp->planeParams.offset[0];
    if (sp->planeParams.num_planes > 1 && p1)
        *p1 = base + sp->planeParams.offset[1];
    if (sp->planeParams.num_planes > 2 && p2)
        *p2 = base + sp->planeParams.offset[2];
    return TRUE;
}

static GstVideoFormat gst_fmt_from_nv(NvBufSurfaceColorFormat f)
{
    switch (f) {
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return GST_VIDEO_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_YUV420:
        case NVBUF_COLOR_FORMAT_YUV420_ER:
            return GST_VIDEO_FORMAT_I420;
        case NVBUF_COLOR_FORMAT_RGBA:
            return GST_VIDEO_FORMAT_RGBA;
        default:
            return GST_VIDEO_FORMAT_UNKNOWN;
    }
}

static gboolean copy_or_scale_plane(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst,
                                    int dpitch, int dw, int dh, int bpp, hipMemcpyKind kind)
{
    size_t row = (size_t)sw * (size_t)bpp;
    if (sw == dw && sh == dh) {
        if ((size_t)spitch < row || (size_t)dpitch < row)
            return FALSE;
        if (counted_memcpy2d(dst, (size_t)dpitch, src, (size_t)spitch, row, (size_t)sh, kind) ==
            hipSuccess)
            return TRUE;
        if (kind != hipMemcpyDeviceToDevice)
            return FALSE;
        for (int y = 0; y < sh; y++) {
            if (hipMemcpy(dst + (size_t)y * dpitch, src + (size_t)y * spitch, row,
                          hipMemcpyDeviceToDevice) != hipSuccess)
                return FALSE;
        }
        return TRUE;
    }
    if (kind == hipMemcpyDeviceToDevice)
        return launch_nn(src, spitch, sw, sh, dst, dpitch, dw, dh, bpp);
    /* Host src, scaled: H2D into scratch then D2D kernel. */
    void *tmp = NULL;
    size_t bytes = (size_t)spitch * (size_t)sh;
    if (!scratch_buf(bytes, 0, &tmp))
        return FALSE;
    if (counted_memcpy2d(tmp, (size_t)spitch, src, (size_t)spitch, row, (size_t)sh,
                         hipMemcpyHostToDevice) != hipSuccess)
        return FALSE;
    return launch_nn((const uint8_t *)tmp, spitch, sw, sh, dst, dpitch, dw, dh, bpp);
}

static gboolean compose_device(NvBufSurface *src, guint src_idx, NvBufSurface *dst, guint dst_idx)
{
    NvBufSurfaceParams *ss, *ds;
    void *s0 = NULL, *s1 = NULL, *s2 = NULL;
    void *d0 = NULL, *d1 = NULL, *d2 = NULL;
    guint n;
    if (!src || !dst || src_idx >= src->batchSize || dst_idx >= dst->batchSize)
        return FALSE;
    ss = &src->surfaceList[src_idx];
    ds = &dst->surfaceList[dst_idx];
    if (ss->colorFormat != ds->colorFormat)
        return FALSE;
    if (!hip_acquire_planes(src, src_idx, &s0, &s1, &s2))
        return FALSE;
    if (!hip_acquire_planes(dst, dst_idx, &d0, &d1, &d2))
        return FALSE;
    n = ss->planeParams.num_planes < ds->planeParams.num_planes ? ss->planeParams.num_planes
                                                                : ds->planeParams.num_planes;
    void *sptrs[3] = {s0, s1, s2};
    void *dptrs[3] = {d0, d1, d2};
    for (guint p = 0; p < n; p++) {
        int bpp = (int)ss->planeParams.bytesPerPix[p];
        if (bpp <= 0)
            bpp = 1;
        if (!sptrs[p] || !dptrs[p])
            return FALSE;
        if (!copy_or_scale_plane((const uint8_t *)sptrs[p], (int)ss->planeParams.pitch[p],
                                 (int)ss->planeParams.width[p], (int)ss->planeParams.height[p],
                                 (uint8_t *)dptrs[p], (int)ds->planeParams.pitch[p],
                                 (int)ds->planeParams.width[p], (int)ds->planeParams.height[p], bpp,
                                 hipMemcpyDeviceToDevice))
            return FALSE;
    }
    return hipDeviceSynchronize() == hipSuccess;
}

static void host_plane_geom(const GstVideoFrame *vf, guint p, int *sw, int *sh)
{
    GstVideoFormat f = GST_VIDEO_FRAME_FORMAT(vf);
    int w = (int)GST_VIDEO_FRAME_WIDTH(vf);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    if (p == 0) {
        *sw = w;
        *sh = h;
        return;
    }
    if (f == GST_VIDEO_FORMAT_NV12 || f == GST_VIDEO_FORMAT_I420) {
        *sw = w / 2;
        *sh = h / 2;
        return;
    }
    *sw = w;
    *sh = h;
}

static gboolean compose_host(const GstVideoFrame *vf, NvBufSurface *dst, guint dst_idx)
{
    NvBufSurfaceParams *ds;
    void *d0 = NULL, *d1 = NULL, *d2 = NULL;
    guint n;
    GstVideoFormat sfmt;
    NvBufSurfaceColorFormat want;
    if (!vf || !dst || dst_idx >= dst->batchSize)
        return FALSE;
    ds = &dst->surfaceList[dst_idx];
    sfmt = GST_VIDEO_FRAME_FORMAT(vf);
    if (!gst_nv_mux_format_to_nvbuf(sfmt, &want) || want != ds->colorFormat)
        return FALSE;
    if (!hip_acquire_planes(dst, dst_idx, &d0, &d1, &d2))
        return FALSE;
    n = GST_VIDEO_FRAME_N_PLANES(vf);
    if (n > ds->planeParams.num_planes)
        n = ds->planeParams.num_planes;
    void *dptrs[3] = {d0, d1, d2};
    for (guint p = 0; p < n; p++) {
        const uint8_t *s = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, p);
        int spitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, p);
        int sw = 0, sh = 0;
        int bpp = (int)ds->planeParams.bytesPerPix[p];
        if (bpp <= 0)
            bpp = 1;
        host_plane_geom(vf, p, &sw, &sh);
        if (!s || !dptrs[p])
            return FALSE;
        if (!copy_or_scale_plane(s, spitch, sw, sh, (uint8_t *)dptrs[p],
                                 (int)ds->planeParams.pitch[p], (int)ds->planeParams.width[p],
                                 (int)ds->planeParams.height[p], bpp, hipMemcpyHostToDevice))
            return FALSE;
    }
    return hipDeviceSynchronize() == hipSuccess;
}

extern "C" gboolean gst_nv_mux_hip_compose_frame(GstBuffer *in, const GstVideoInfo *in_info,
                                                 NvBufSurface *dst, guint index)
{
    NvBufSurface *src;
    GstVideoInfo vi;
    GstVideoFrame vf;
    gboolean ok;
    if (!in || !dst || dst->memType != NVBUF_MEM_CUDA_DEVICE || index >= dst->batchSize)
        return FALSE;
    if (!gst_nv_mux_hip_available())
        return FALSE;
    src = gst_nv_mux_buffer_device_surface(in);
    /* Imported decoder DMA-BUFs faulted under file-loop reuse on AMD.
     * Upload the mapped frame rather than importing an external-memory view. */
    if (src && !src->isImportedBuf) {
        GstVideoFormat dfmt = gst_fmt_from_nv(dst->surfaceList[index].colorFormat);
        GstVideoFormat sfmt = gst_fmt_from_nv(src->surfaceList[0].colorFormat);
        if (dfmt == GST_VIDEO_FORMAT_UNKNOWN || sfmt != dfmt)
            return FALSE;
        return compose_device(src, 0, dst, index);
    }
    if (in_info)
        vi = *in_info;
    else {
        GstVideoMeta *vm = gst_buffer_get_video_meta(in);
        if (!vm)
            return FALSE;
        gst_video_info_set_format(&vi, vm->format, (gint)vm->width, (gint)vm->height);
    }
    if (!gst_video_frame_map(&vf, &vi, in, GST_MAP_READ))
        return FALSE;
    ok = compose_host(&vf, dst, index);
    gst_video_frame_unmap(&vf);
    return ok;
}
