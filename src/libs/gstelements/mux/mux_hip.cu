/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP batch-compose: copy/scale each sink frame into a CUDA_DEVICE batch slot.
 * D2D when the input already has a CUDA_DEVICE NvBufSurface; H2D only for
 * host-mapped inputs. Dest is never NvBufSurfaceMap'd for a host memcpy.
 */
#include "mux_hip.h"
#include "mux_blit.h"
#include "../../surftransform/composite_pixel.h"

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
static guint64 g_gpu0_compose;

extern "C" guint64 gst_nv_mux_hip_h2d_count(void)
{
    return g_h2d;
}

extern "C" guint64 gst_nv_mux_hip_d2h_count(void)
{
    return g_d2h;
}

extern "C" guint64 gst_nv_mux_hip_compose_gpu0_count(void)
{
    return __atomic_load_n(&g_gpu0_compose, __ATOMIC_RELAXED);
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

__device__ static float mux_sample(const uint8_t *src, int pitch, int sw, int sh, int bpp,
                                   int channel, float fx, float fy, float scale_x, float scale_y,
                                   int method)
{
    if (method == NvBufSurfTransformInter_Nearest || method == NvBufSurfTransformInter_Default ||
        method == NvBufSurfTransformInter_Algo4) {
        int x = (int)floorf(fx + 0.5f), y = (int)floorf(fy + 0.5f);
        x = max(0, min(sw - 1, x));
        y = max(0, min(sh - 1, y));
        return src[y * pitch + x * bpp + channel];
    }
    float value = 0.0f, total = 0.0f;
    if (method == NvBufSurfTransformInter_Algo2) {
        float left = fx + 0.5f - scale_x / 2.0f;
        float top = fy + 0.5f - scale_y / 2.0f;
        float right = left + scale_x, bottom = top + scale_y;
        for (int y = (int)floorf(top); y < (int)ceilf(bottom); ++y)
            for (int x = (int)floorf(left); x < (int)ceilf(right); ++x) {
                float w = (fminf(right, x + 1.0f) - fmaxf(left, (float)x)) *
                          (fminf(bottom, y + 1.0f) - fmaxf(top, (float)y));
                x = max(0, min(sw - 1, x));
                y = max(0, min(sh - 1, y));
                value += w * src[y * pitch + x * bpp + channel];
                total += w;
            }
    }
    else {
        float cx = fx + 0.5f, cy = fy + 0.5f;
        int radius = method == NvBufSurfTransformInter_Algo1   ? 2
                     : method == NvBufSurfTransformInter_Algo3 ? 3
                                                               : 1;
        int ix = (int)floorf(fx), iy = (int)floorf(fy);
        for (int y = iy - radius + 1; y <= iy + radius; ++y)
            for (int x = ix - radius + 1; x <= ix + radius; ++x) {
                float w = cp_weight(cx - (x + 0.5f), method) * cp_weight(cy - (y + 0.5f), method);
                int sx = max(0, min(sw - 1, x));
                int sy = max(0, min(sh - 1, y));
                value += w * src[sy * pitch + sx * bpp + channel];
                total += w;
            }
    }
    return total != 0.0f ? value / total : 0.0f;
}

__global__ void mux_scale_plane(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst,
                                int dpitch, int dw, int dh, int bpp, int method)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dw || y >= dh)
        return;
    float sx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
    float sy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
    for (int c = 0; c < bpp; c++) {
        float v = mux_sample(src, spitch, sw, sh, bpp, c, sx, sy, (float)sw / (float)dw,
                             (float)sh / (float)dh, method);
        dst[y * dpitch + x * bpp + c] = (uint8_t)fminf(255.0f, fmaxf(0.0f, v + 0.5f));
    }
}

__global__ void mux_pad_plane(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst,
                              int dpitch, int dw, int dh, int bpp, int fit_w, int fit_h, int left,
                              int top, int plane, int rgba, int method)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dw || y >= dh)
        return;
    uint8_t *d = dst + y * dpitch + x * bpp;
    int px = left / (plane ? 2 : 1), py = top / (plane ? 2 : 1);
    int fw = fit_w / (plane ? 2 : 1), fh = fit_h / (plane ? 2 : 1);
    if (x < px || x >= px + fw || y < py || y >= py + fh) {
        for (int c = 0; c < bpp; c++)
            d[c] = rgba ? (c == 3 ? 255 : 0) : (plane ? 128 : 16);
        return;
    }
    float sx = ((float)(x - px) + 0.5f) * (float)sw / (float)fw - 0.5f;
    float sy = ((float)(y - py) + 0.5f) * (float)sh / (float)fh - 0.5f;
    for (int c = 0; c < bpp; c++) {
        float v = mux_sample(src, spitch, sw, sh, bpp, c, sx, sy, (float)sw / (float)fw,
                             (float)sh / (float)fh, method);
        d[c] = (uint8_t)fminf(255.0f, fmaxf(0.0f, v + 0.5f));
    }
}

static gboolean launch_nn(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst, int dpitch,
                          int dw, int dh, int bpp, int method)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || bpp <= 0)
        return FALSE;
    dim3 block(16, 16);
    dim3 grid((unsigned)((dw + 15) / 16), (unsigned)((dh + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(mux_scale_plane, grid, block, 0, 0, src, spitch, sw, sh, dst, dpitch, dw, dh,
                       bpp, method);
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
                                    int dpitch, int dw, int dh, int bpp, hipMemcpyKind kind,
                                    int method)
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
        return launch_nn(src, spitch, sw, sh, dst, dpitch, dw, dh, bpp, method);
    /* Host src, scaled: H2D into scratch then D2D kernel. */
    void *tmp = NULL;
    size_t bytes = (size_t)spitch * (size_t)sh;
    if (!scratch_buf(bytes, 0, &tmp))
        return FALSE;
    if (counted_memcpy2d(tmp, (size_t)spitch, src, (size_t)spitch, row, (size_t)sh,
                         hipMemcpyHostToDevice) != hipSuccess)
        return FALSE;
    return launch_nn((const uint8_t *)tmp, spitch, sw, sh, dst, dpitch, dw, dh, bpp, method);
}

static void fit_rect(guint sw, guint sh, guint dw, guint dh, gboolean yuv, guint *fit_w,
                     guint *fit_h, guint *left, guint *top)
{
    *fit_w = dw;
    *fit_h = dh;
    if ((guint64)dw * sh <= (guint64)dh * sw)
        *fit_h = MAX(1u, (guint)((guint64)dw * sh / sw));
    else
        *fit_w = MAX(1u, (guint)((guint64)dh * sw / sh));
    if (yuv) {
        *fit_w &= ~1u;
        *fit_h &= ~1u;
        *fit_w = MAX(2u, *fit_w);
        *fit_h = MAX(2u, *fit_h);
    }
    *left = (dw - *fit_w) / 2;
    *top = (dh - *fit_h) / 2;
    if (yuv) {
        *left &= ~1u;
        *top &= ~1u;
    }
}

static gboolean launch_pad_plane(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst,
                                 int dpitch, int dw, int dh, int bpp, int fit_w, int fit_h,
                                 int left, int top, int plane, gboolean rgba, int method)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || bpp <= 0)
        return FALSE;
    dim3 block(16, 16);
    dim3 grid((unsigned)((dw + 15) / 16), (unsigned)((dh + 15) / 16));
    hipLaunchKernelGGL(mux_pad_plane, grid, block, 0, 0, src, spitch, sw, sh, dst, dpitch, dw, dh,
                       bpp, fit_w, fit_h, left, top, plane, rgba, method);
    return hipGetLastError() == hipSuccess;
}

static gboolean compose_device(NvBufSurface *src, guint src_idx, NvBufSurface *dst, guint dst_idx,
                               gboolean padding, guint method)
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
    guint fit_w = ds->width, fit_h = ds->height, left = 0, top = 0;
    gboolean yuv =
        ds->colorFormat == NVBUF_COLOR_FORMAT_NV12 || ds->colorFormat == NVBUF_COLOR_FORMAT_YUV420;
    if (padding)
        fit_rect(ss->width, ss->height, ds->width, ds->height, yuv, &fit_w, &fit_h, &left, &top);
    for (guint p = 0; p < n; p++) {
        int bpp = (int)ss->planeParams.bytesPerPix[p];
        if (bpp <= 0)
            bpp = 1;
        if (!sptrs[p] || !dptrs[p])
            return FALSE;
        gboolean ok =
            padding
                ? launch_pad_plane((const uint8_t *)sptrs[p], (int)ss->planeParams.pitch[p],
                                   (int)ss->planeParams.width[p], (int)ss->planeParams.height[p],
                                   (uint8_t *)dptrs[p], (int)ds->planeParams.pitch[p],
                                   (int)ds->planeParams.width[p], (int)ds->planeParams.height[p],
                                   bpp, (int)fit_w, (int)fit_h, (int)left, (int)top, p,
                                   ds->colorFormat == NVBUF_COLOR_FORMAT_RGBA, (int)method)
                : copy_or_scale_plane((const uint8_t *)sptrs[p], (int)ss->planeParams.pitch[p],
                                      (int)ss->planeParams.width[p], (int)ss->planeParams.height[p],
                                      (uint8_t *)dptrs[p], (int)ds->planeParams.pitch[p],
                                      (int)ds->planeParams.width[p], (int)ds->planeParams.height[p],
                                      bpp, hipMemcpyDeviceToDevice, (int)method);
        if (!ok)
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

static gboolean compose_host(const GstVideoFrame *vf, NvBufSurface *dst, guint dst_idx,
                             gboolean padding, guint method)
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
    guint fit_w = ds->width, fit_h = ds->height, left = 0, top = 0;
    gboolean yuv =
        ds->colorFormat == NVBUF_COLOR_FORMAT_NV12 || ds->colorFormat == NVBUF_COLOR_FORMAT_YUV420;
    if (padding)
        fit_rect(GST_VIDEO_FRAME_WIDTH(vf), GST_VIDEO_FRAME_HEIGHT(vf), ds->width, ds->height, yuv,
                 &fit_w, &fit_h, &left, &top);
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
        gboolean ok = FALSE;
        if (padding) {
            void *tmp = NULL;
            size_t bytes = (size_t)spitch * sh;
            if (scratch_buf(bytes, (int)p, &tmp) &&
                counted_memcpy2d(tmp, (size_t)spitch, s, (size_t)spitch, (size_t)sw * (size_t)bpp,
                                 (size_t)sh, hipMemcpyHostToDevice) == hipSuccess)
                ok = launch_pad_plane((const uint8_t *)tmp, spitch, sw, sh, (uint8_t *)dptrs[p],
                                      (int)ds->planeParams.pitch[p], (int)ds->planeParams.width[p],
                                      (int)ds->planeParams.height[p], bpp, (int)fit_w, (int)fit_h,
                                      (int)left, (int)top, p,
                                      ds->colorFormat == NVBUF_COLOR_FORMAT_RGBA, (int)method);
        }
        else
            ok = copy_or_scale_plane(s, spitch, sw, sh, (uint8_t *)dptrs[p],
                                     (int)ds->planeParams.pitch[p], (int)ds->planeParams.width[p],
                                     (int)ds->planeParams.height[p], bpp, hipMemcpyHostToDevice,
                                     (int)method);
        if (!ok)
            return FALSE;
    }
    return hipDeviceSynchronize() == hipSuccess;
}

extern "C" gboolean gst_nv_mux_hip_compose_frame(GstBuffer *in, const GstVideoInfo *in_info,
                                                 NvBufSurface *dst, guint index,
                                                 gboolean enable_padding,
                                                 guint interpolation_method)
{
    NvBufSurface *src;
    GstVideoInfo vi;
    GstVideoFrame vf;
    gboolean ok;
    if (!in || !dst || dst->memType != NVBUF_MEM_CUDA_DEVICE || index >= dst->batchSize)
        return FALSE;
    if (!gst_nv_mux_hip_available())
        return FALSE;
    /* A recoverable error from an earlier HIP API call must not make this
     * frame's kernel launch appear to fail. Synchronization below still
     * reports an actual compose failure. */
    (void)hipGetLastError();
    src = gst_nv_mux_buffer_device_surface(in);
    /* Host-backed imported decoder buffers retain the file-loop fallback.
     * An imported surface on an empty GstBuffer has no host pixels to upload. */
    if (src && (!src->isImportedBuf || gst_buffer_get_size(in) == 0)) {
        GstVideoFormat dfmt = gst_fmt_from_nv(dst->surfaceList[index].colorFormat);
        GstVideoFormat sfmt = gst_fmt_from_nv(src->surfaceList[0].colorFormat);
        if (dfmt == GST_VIDEO_FORMAT_UNKNOWN || sfmt != dfmt)
            return FALSE;
        ok = compose_device(src, 0, dst, index, enable_padding, interpolation_method);
        goto composed;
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
    ok = compose_host(&vf, dst, index, enable_padding, interpolation_method);
    gst_video_frame_unmap(&vf);
composed:
    /* compose_device/compose_host synchronize before reporting success. A
     * recovered HIP API error (for example a 2D copy retried by rows) can
     * otherwise poison the next element's hipGetLastError launch check. */
    if (ok)
        (void)hipGetLastError();
    int active_device = -1;
    if (ok && dst->gpuId == 0 && hipGetDevice(&active_device) == hipSuccess && active_device == 0)
        __atomic_fetch_add(&g_gpu0_compose, 1, __ATOMIC_RELAXED);
    return ok;
}
