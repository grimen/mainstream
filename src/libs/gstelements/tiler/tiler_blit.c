/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host blit of a source frame/surface into a destination tile rectangle.
 * NvBufSurfTransformComposite stays Unsupported — tiling is local.
 */
#include "tiler_blit.h"

#include <string.h>

gboolean gst_nv_tiler_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out)
{
    if (!out)
        return FALSE;
    switch (fmt) {
        case GST_VIDEO_FORMAT_NV12:
            *out = NVBUF_COLOR_FORMAT_NV12;
            return TRUE;
        case GST_VIDEO_FORMAT_RGBA:
            *out = NVBUF_COLOR_FORMAT_RGBA;
            return TRUE;
        default:
            return FALSE;
    }
}

GstVideoFormat gst_nv_tiler_nvbuf_to_format(NvBufSurfaceColorFormat fmt)
{
    switch (fmt) {
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return GST_VIDEO_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_RGBA:
            return GST_VIDEO_FORMAT_RGBA;
        default:
            return GST_VIDEO_FORMAT_UNKNOWN;
    }
}

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void nvbuf_qdata_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

NvBufSurface *gst_nv_tiler_peek_surface(GstBuffer *buf)
{
    NvBufSurface *s;
    if (!buf)
        return NULL;
    s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (s)
        return s;
    if (gst_buffer_n_memory(buf) != 1)
        return NULL;
    {
        GstMemory *mem = gst_buffer_peek_memory(buf, 0);
        gsize sz = mem ? gst_memory_get_sizes(mem, NULL, NULL) : 0;
        GstMapInfo map = GST_MAP_INFO_INIT;
        if (sz != sizeof(NvBufSurface))
            return NULL;
        if (!gst_buffer_map(buf, &map, GST_MAP_READ))
            return NULL;
        s = (map.size == sizeof(NvBufSurface)) ? (NvBufSurface *)map.data : NULL;
        gst_buffer_unmap(buf, &map);
    }
    return s;
}

void gst_nv_tiler_attach_surface(GstBuffer *buf, NvBufSurface *surf)
{
    if (!buf)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), surf,
                              surf ? nvbuf_qdata_free : NULL);
}

gboolean gst_nv_tiler_clear_frame(GstVideoFrame *dst)
{
    guint n;
    if (!dst)
        return FALSE;
    n = GST_VIDEO_FRAME_N_PLANES(dst);
    for (guint p = 0; p < n; p++) {
        guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(dst, p);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, p);
        guint rows = GST_VIDEO_FRAME_COMP_HEIGHT(dst, p == 0 ? 0 : 1);
        guint bytes;
        if (!d || stride <= 0)
            return FALSE;
        if (GST_VIDEO_FRAME_FORMAT(dst) == GST_VIDEO_FORMAT_NV12 && p == 1) {
            bytes = (guint)GST_VIDEO_FRAME_WIDTH(dst);
            rows = (guint)GST_VIDEO_FRAME_HEIGHT(dst) / 2;
            for (guint y = 0; y < rows; y++)
                memset(d + y * (guint)stride, 128, bytes);
        }
        else {
            bytes = (guint)stride;
            if (p == 0)
                rows = (guint)GST_VIDEO_FRAME_HEIGHT(dst);
            for (guint y = 0; y < rows; y++)
                memset(d + y * (guint)stride, 0, bytes);
        }
    }
    return TRUE;
}

static gint clampi(gint v, gint lo, gint hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

gboolean gst_nv_tiler_blit_frame_tile(const GstVideoFrame *src, GstVideoFrame *dst, gint ox,
                                      gint oy, gint tw, gint th)
{
    gint sw, sh, dw, dh;
    GstVideoFormat sfmt, dfmt;
    if (!src || !dst || tw <= 0 || th <= 0)
        return FALSE;
    sw = (gint)GST_VIDEO_FRAME_WIDTH(src);
    sh = (gint)GST_VIDEO_FRAME_HEIGHT(src);
    dw = (gint)GST_VIDEO_FRAME_WIDTH(dst);
    dh = (gint)GST_VIDEO_FRAME_HEIGHT(dst);
    if (sw <= 0 || sh <= 0)
        return FALSE;
    sfmt = GST_VIDEO_FRAME_FORMAT(src);
    dfmt = GST_VIDEO_FRAME_FORMAT(dst);
    if (sfmt != dfmt)
        return FALSE;
    if (ox < 0)
        ox = 0;
    if (oy < 0)
        oy = 0;
    if (ox + tw > dw)
        tw = dw - ox;
    if (oy + th > dh)
        th = dh - oy;
    if (tw <= 0 || th <= 0)
        return FALSE;

    if (dfmt == GST_VIDEO_FORMAT_RGBA) {
        guint8 *s = GST_VIDEO_FRAME_PLANE_DATA(src, 0);
        guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(dst, 0);
        gint ss = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(src, 0);
        gint ds = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, 0);
        if (!s || !d)
            return FALSE;
        for (gint y = 0; y < th; y++) {
            gint sy = y * sh / th;
            sy = clampi(sy, 0, sh - 1);
            for (gint x = 0; x < tw; x++) {
                gint sx = x * sw / tw;
                sx = clampi(sx, 0, sw - 1);
                memcpy(d + (oy + y) * ds + (ox + x) * 4, s + sy * ss + sx * 4, 4);
            }
        }
        return TRUE;
    }
    if (dfmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *sy = GST_VIDEO_FRAME_PLANE_DATA(src, 0);
        guint8 *suv = GST_VIDEO_FRAME_PLANE_DATA(src, 1);
        guint8 *dy = GST_VIDEO_FRAME_PLANE_DATA(dst, 0);
        guint8 *duv = GST_VIDEO_FRAME_PLANE_DATA(dst, 1);
        gint sys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(src, 0);
        gint suvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(src, 1);
        gint dys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, 0);
        gint duvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, 1);
        if (!sy || !suv || !dy || !duv)
            return FALSE;
        for (gint y = 0; y < th; y++) {
            gint srcy = clampi(y * sh / th, 0, sh - 1);
            for (gint x = 0; x < tw; x++) {
                gint srcx = clampi(x * sw / tw, 0, sw - 1);
                dy[(oy + y) * dys + (ox + x)] = sy[srcy * sys + srcx];
            }
        }
        for (gint y = 0; y < th / 2; y++) {
            gint srcy = clampi((y * 2) * sh / th, 0, sh - 1) / 2;
            for (gint x = 0; x < tw / 2; x++) {
                gint srcx = clampi((x * 2) * sw / tw, 0, sw - 1) & ~1;
                gint dx = ((ox & ~1) + x * 2);
                memcpy(duv + (oy / 2 + y) * duvs + dx, suv + srcy * suvs + srcx, 2);
            }
        }
        return TRUE;
    }
    return FALSE;
}

static gboolean blit_mapped_nv12(const NvBufSurfaceParams *sp, GstVideoFrame *dst, gint ox, gint oy,
                                 gint tw, gint th)
{
    guint8 *sy = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *suv = (guint8 *)sp->mappedAddr.addr[1];
    guint8 *dy = GST_VIDEO_FRAME_PLANE_DATA(dst, 0);
    guint8 *duv = GST_VIDEO_FRAME_PLANE_DATA(dst, 1);
    gint sys = (gint)sp->planeParams.pitch[0];
    gint suvs = (gint)sp->planeParams.pitch[1];
    gint dys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, 0);
    gint duvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, 1);
    gint sw = (gint)sp->width;
    gint sh = (gint)sp->height;
    if (!sy || !suv || !dy || !duv || sw <= 0 || sh <= 0)
        return FALSE;
    for (gint y = 0; y < th; y++) {
        gint srcy = clampi(y * sh / th, 0, sh - 1);
        for (gint x = 0; x < tw; x++) {
            gint srcx = clampi(x * sw / tw, 0, sw - 1);
            dy[(oy + y) * dys + (ox + x)] = sy[srcy * sys + srcx];
        }
    }
    for (gint y = 0; y < th / 2; y++) {
        gint srcy = clampi((y * 2) * sh / th, 0, sh - 1) / 2;
        for (gint x = 0; x < tw / 2; x++) {
            gint srcx = clampi((x * 2) * sw / tw, 0, sw - 1) & ~1;
            gint dx = ((ox & ~1) + x * 2);
            memcpy(duv + (oy / 2 + y) * duvs + dx, suv + srcy * suvs + srcx, 2);
        }
    }
    return TRUE;
}

static gboolean blit_mapped_rgba(const NvBufSurfaceParams *sp, GstVideoFrame *dst, gint ox, gint oy,
                                 gint tw, gint th)
{
    guint8 *s = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(dst, 0);
    gint ss = (gint)sp->planeParams.pitch[0];
    gint ds = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, 0);
    gint sw = (gint)sp->width;
    gint sh = (gint)sp->height;
    if (!s || !d || sw <= 0 || sh <= 0)
        return FALSE;
    for (gint y = 0; y < th; y++) {
        gint sy = clampi(y * sh / th, 0, sh - 1);
        for (gint x = 0; x < tw; x++) {
            gint sx = clampi(x * sw / tw, 0, sw - 1);
            memcpy(d + (oy + y) * ds + (ox + x) * 4, s + sy * ss + sx * 4, 4);
        }
    }
    return TRUE;
}

gboolean gst_nv_tiler_blit_surface_tile(NvBufSurface *src, guint src_idx, GstVideoFrame *dst,
                                        gint ox, gint oy, gint tw, gint th)
{
    NvBufSurfaceParams *sp;
    GstVideoFormat dfmt;
    gint dw, dh;
    gboolean ok;
    if (!src || !dst || src_idx >= src->batchSize || tw <= 0 || th <= 0)
        return FALSE;
    sp = &src->surfaceList[src_idx];
    dw = (gint)GST_VIDEO_FRAME_WIDTH(dst);
    dh = (gint)GST_VIDEO_FRAME_HEIGHT(dst);
    dfmt = GST_VIDEO_FRAME_FORMAT(dst);
    if (gst_nv_tiler_nvbuf_to_format(sp->colorFormat) != dfmt)
        return FALSE;
    if (ox < 0)
        ox = 0;
    if (oy < 0)
        oy = 0;
    if (ox + tw > dw)
        tw = dw - ox;
    if (oy + th > dh)
        th = dh - oy;
    if (tw <= 0 || th <= 0)
        return FALSE;
    if (src->memType == NVBUF_MEM_CUDA_DEVICE)
        (void)NvBufSurfaceSyncForCpu(src, (int)src_idx, -1);
    if (NvBufSurfaceMap(src, (int)src_idx, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    if (dfmt == GST_VIDEO_FORMAT_NV12)
        ok = blit_mapped_nv12(sp, dst, ox, oy, tw, th);
    else if (dfmt == GST_VIDEO_FORMAT_RGBA)
        ok = blit_mapped_rgba(sp, dst, ox, oy, tw, th);
    else
        ok = FALSE;
    NvBufSurfaceUnMap(src, (int)src_idx, -1);
    return ok;
}

gboolean gst_nv_tiler_copy_surface_to_frame(NvBufSurface *src, guint src_idx, GstVideoFrame *dst)
{
    NvBufSurfaceParams *sp;
    guint n;
    if (!src || !dst || src_idx >= src->batchSize)
        return FALSE;
    if (src->memType == NVBUF_MEM_CUDA_DEVICE)
        (void)NvBufSurfaceSyncForCpu(src, (int)src_idx, -1);
    if (NvBufSurfaceMap(src, (int)src_idx, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    sp = &src->surfaceList[src_idx];
    n = sp->planeParams.num_planes;
    if (n > GST_VIDEO_FRAME_N_PLANES(dst))
        n = GST_VIDEO_FRAME_N_PLANES(dst);
    for (guint i = 0; i < n; i++) {
        guint8 *s = (guint8 *)sp->mappedAddr.addr[i];
        guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(dst, i);
        gint ss = (gint)sp->planeParams.pitch[i];
        gint ds = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(dst, i);
        guint rows = sp->planeParams.height[i];
        guint bytes = sp->planeParams.width[i] * sp->planeParams.bytesPerPix[i];
        if (!s || !d) {
            NvBufSurfaceUnMap(src, (int)src_idx, -1);
            return FALSE;
        }
        if (bytes > (guint)ss)
            bytes = (guint)ss;
        if (bytes > (guint)ds)
            bytes = (guint)ds;
        for (guint y = 0; y < rows; y++)
            memcpy(d + y * (guint)ds, s + y * (guint)ss, bytes);
    }
    NvBufSurfaceUnMap(src, (int)src_idx, -1);
    return TRUE;
}
