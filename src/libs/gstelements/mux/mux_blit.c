/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host blit/scale into NvBufSurface. CUDA compose kernel is deferred.
 */
#include "mux_blit.h"

#include <string.h>

gboolean gst_nv_mux_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out)
{
    if (!out)
        return FALSE;
    switch (fmt) {
        case GST_VIDEO_FORMAT_NV12:
            *out = NVBUF_COLOR_FORMAT_NV12;
            return TRUE;
        case GST_VIDEO_FORMAT_I420:
            *out = NVBUF_COLOR_FORMAT_YUV420;
            return TRUE;
        case GST_VIDEO_FORMAT_RGBA:
            *out = NVBUF_COLOR_FORMAT_RGBA;
            return TRUE;
        default:
            return FALSE;
    }
}

static gint clampi(gint v, gint lo, gint hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static guint8 clampu8(gint v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (guint8)v;
}

static void yuv_to_rgb(gint y, gint u, gint v, guint8 *r, guint8 *g, guint8 *b)
{
    gint c = y - 16;
    gint d = u - 128;
    gint e = v - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

static void rgb_to_yuv(guint8 r, guint8 g, guint8 b, guint8 *y, guint8 *u, guint8 *v)
{
    *y = clampu8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
    *u = clampu8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
    *v = clampu8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
}

static void sample_rgba(const GstVideoFrame *f, gint x, gint y, guint8 *r, guint8 *g, guint8 *b,
                        guint8 *a)
{
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    *a = 255;
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        gint ypitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint uvpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        gint Y = yp[y * ypitch + x];
        gint uvx = x & ~1;
        gint U = uv[(y / 2) * uvpitch + uvx];
        gint V = uv[(y / 2) * uvpitch + uvx + 1];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_I420) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *up = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        guint8 *vp = GST_VIDEO_FRAME_PLANE_DATA(f, 2);
        gint Y = yp[y * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0) + x];
        gint U = up[(y / 2) * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1) + (x / 2)];
        gint V = vp[(y / 2) * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 2) + (x / 2)];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    guint8 *px = p + y * stride + x * 4;
    *r = px[0];
    *g = px[1];
    *b = px[2];
    *a = px[3];
}

static gboolean copy_planes_same_size(const GstVideoFrame *src, NvBufSurfaceParams *sp)
{
    guint n = GST_VIDEO_FRAME_N_PLANES(src);
    if (n != sp->planeParams.num_planes)
        return FALSE;
    for (guint p = 0; p < n; p++) {
        guint8 *s = GST_VIDEO_FRAME_PLANE_DATA(src, p);
        guint8 *d = (guint8 *)sp->mappedAddr.addr[p];
        gint ss = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(src, p);
        gint ds = (gint)sp->planeParams.pitch[p];
        guint rows = sp->planeParams.height[p];
        guint bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
        if (!s || !d)
            return FALSE;
        if ((guint)ss == bytes && (guint)ds == bytes)
            memcpy(d, s, (size_t)bytes * rows);
        else {
            for (guint y = 0; y < rows; y++)
                memcpy(d + y * (guint)ds, s + y * (guint)ss, bytes);
        }
    }
    return TRUE;
}

gboolean gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index,
                               gboolean enable_padding)
{
    if (!src || !dst || index >= dst->batchSize)
        return FALSE;
    if (NvBufSurfaceMap(dst, (int)index, -1, NVBUF_MAP_WRITE) != 0)
        return FALSE;
    NvBufSurfaceParams *sp = &dst->surfaceList[index];
    GstVideoFormat sfmt = GST_VIDEO_FRAME_FORMAT(src);
    NvBufSurfaceColorFormat want;
    gboolean ok = FALSE;
    if (gst_nv_mux_format_to_nvbuf(sfmt, &want) && want == sp->colorFormat &&
        (guint)GST_VIDEO_FRAME_WIDTH(src) == sp->width &&
        (guint)GST_VIDEO_FRAME_HEIGHT(src) == sp->height) {
        ok = copy_planes_same_size(src, sp);
    }
    if (!ok) {
        guint dw = sp->width;
        guint dh = sp->height;
        guint sw = GST_VIDEO_FRAME_WIDTH(src);
        guint sh = GST_VIDEO_FRAME_HEIGHT(src);
        if (dw == 0 || dh == 0 || sw == 0 || sh == 0) {
            NvBufSurfaceUnMap(dst, (int)index, -1);
            return FALSE;
        }
        guint fit_w = dw, fit_h = dh, left = 0, top = 0;
        if (enable_padding) {
            if ((guint64)dw * sh <= (guint64)dh * sw)
                fit_h = MAX(1u, (guint)((guint64)dw * sh / sw));
            else
                fit_w = MAX(1u, (guint)((guint64)dh * sw / sh));
            left = (dw - fit_w) / 2;
            top = (dh - fit_h) / 2;
        }
        for (guint y = 0; y < dh; y++) {
            for (guint x = 0; x < dw; x++) {
                guint8 r = 0, g = 0, b = 0, a = 255;
                if (x >= left && x < left + fit_w && y >= top && y < top + fit_h) {
                    gint sx = (gint)((guint64)(x - left) * sw / fit_w);
                    gint sy = (gint)((guint64)(y - top) * sh / fit_h);
                    sample_rgba(src, sx, sy, &r, &g, &b, &a);
                }
                if (sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA) {
                    guint8 *px =
                        (guint8 *)sp->mappedAddr.addr[0] + y * sp->planeParams.pitch[0] + x * 4;
                    px[0] = r;
                    px[1] = g;
                    px[2] = b;
                    px[3] = a;
                }
                else {
                    guint8 Y, U, V;
                    rgb_to_yuv(r, g, b, &Y, &U, &V);
                    guint8 *yp = (guint8 *)sp->mappedAddr.addr[0];
                    yp[y * sp->planeParams.pitch[0] + x] = Y;
                    if (sp->colorFormat == NVBUF_COLOR_FORMAT_NV12) {
                        guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
                        guint uvx = (x & ~1u);
                        uv[(y / 2) * sp->planeParams.pitch[1] + uvx] = U;
                        uv[(y / 2) * sp->planeParams.pitch[1] + uvx + 1] = V;
                    }
                    else {
                        guint8 *up = (guint8 *)sp->mappedAddr.addr[1];
                        guint8 *vp = (guint8 *)sp->mappedAddr.addr[2];
                        up[(y / 2) * sp->planeParams.pitch[1] + x / 2] = U;
                        vp[(y / 2) * sp->planeParams.pitch[2] + x / 2] = V;
                    }
                }
            }
        }
        ok = TRUE;
    }
    NvBufSurfaceUnMap(dst, (int)index, -1);
    return ok;
}

typedef struct {
    GstMeta meta;
    NvBufSurface *surf;
} GstNvMuxSurfaceMeta;

static GType gst_nv_mux_surface_meta_api_get_type(void)
{
    static gsize id = 0;
    if (g_once_init_enter(&id)) {
        static const gchar *tags[] = {NULL};
        GType t = g_type_from_name("GstNvMuxSurfaceMetaAPI");
        if (!t)
            t = gst_meta_api_type_register("GstNvMuxSurfaceMetaAPI", tags);
        if (!t)
            t = 1; /* g_once_init_leave treats 0 as unset */
        g_once_init_leave(&id, t);
    }
    GType t = (GType)id;
    return t == 1 ? 0 : t;
}

static gboolean surface_meta_init(GstMeta *meta, gpointer params, GstBuffer *buffer)
{
    GstNvMuxSurfaceMeta *m = (GstNvMuxSurfaceMeta *)meta;
    (void)params;
    (void)buffer;
    m->surf = NULL;
    return TRUE;
}

static void surface_meta_free(GstMeta *meta, GstBuffer *buffer)
{
    (void)meta;
    (void)buffer;
}

static const GstMetaInfo *gst_nv_mux_surface_meta_get_info(void);

static gboolean surface_meta_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *src, GQuark type,
                                       gpointer data)
{
    GstNvMuxSurfaceMeta *m = (GstNvMuxSurfaceMeta *)meta;
    (void)src;
    (void)data;
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return TRUE;
    GstNvMuxSurfaceMeta *nm =
        (GstNvMuxSurfaceMeta *)gst_buffer_add_meta(dest, gst_nv_mux_surface_meta_get_info(), NULL);
    if (!nm)
        return FALSE;
    nm->surf = m->surf;
    return TRUE;
}

static const GstMetaInfo *gst_nv_mux_surface_meta_get_info(void)
{
    static const GstMetaInfo *info = NULL;
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        const GstMetaInfo *i = gst_meta_get_info("GstNvMuxSurfaceMeta");
        if (!i)
            i = gst_meta_register(gst_nv_mux_surface_meta_api_get_type(), "GstNvMuxSurfaceMeta",
                                  sizeof(GstNvMuxSurfaceMeta), surface_meta_init, surface_meta_free,
                                  surface_meta_transform);
        info = i;
        g_once_init_leave(&once, 1);
    }
    return info;
}

static void nvbuf_gst_free(gpointer p)
{
    NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void add_surface_meta(GstBuffer *buf, NvBufSurface *surf)
{
    GstNvMuxSurfaceMeta *m =
        (GstNvMuxSurfaceMeta *)gst_buffer_add_meta(buf, gst_nv_mux_surface_meta_get_info(), NULL);
    if (m)
        m->surf = surf;
}

GstBuffer *gst_nv_wrap_surface_as_video(NvBufSurface *surf, GstVideoFormat fmt)
{
    return gst_nv_wrap_surface_as_video_copy(surf, fmt, TRUE);
}

GstBuffer *gst_nv_wrap_surface_as_video_copy(NvBufSurface *surf, GstVideoFormat fmt,
                                             gboolean copy_host)
{
    if (!surf)
        return NULL;
    NvBufSurfaceParams *sp =
        (surf->surfaceList && surf->numFilled > 0) ? &surf->surfaceList[0] : NULL;
    if (!sp || fmt == GST_VIDEO_FORMAT_UNKNOWN || sp->width == 0 || sp->height == 0) {
        GstBuffer *out = gst_buffer_new_wrapped_full(0, surf, sizeof(NvBufSurface), 0,
                                                     sizeof(NvBufSurface), surf, nvbuf_gst_free);
        if (out) {
            add_surface_meta(out, surf);
            /* wrapped_full owns Destroy; qdata is a non-owning peek alias. */
            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(out), nvbuf_quark(), surf, NULL);
        }
        return out;
    }

    /* Tight-pack to GstVideoInfo.size so GstBaseTransform unit-size (convert,
     * videoconvert, x264enc) accepts the buffer. NvBufSurface SYSTEM pitch is
     * 64-byte aligned and is larger than the caps-derived size. */
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, (gint)sp->width, (gint)sp->height);
    GstBuffer *out = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!out) {
        NvBufSurfaceDestroy(surf);
        return NULL;
    }
    if (!copy_host) {
        gst_buffer_add_video_meta(out, GST_VIDEO_FRAME_FLAG_NONE, fmt, sp->width, sp->height);
        add_surface_meta(out, surf);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(out), nvbuf_quark(), surf, nvbuf_gst_free);
        return out;
    }
    if (NvBufSurfaceMap(surf, 0, -1, NVBUF_MAP_READ) != 0) {
        gst_buffer_unref(out);
        NvBufSurfaceDestroy(surf);
        return NULL;
    }
    GstVideoFrame dst;
    if (!gst_video_frame_map(&dst, &info, out, GST_MAP_WRITE)) {
        NvBufSurfaceUnMap(surf, 0, -1);
        gst_buffer_unref(out);
        NvBufSurfaceDestroy(surf);
        return NULL;
    }
    guint n = sp->planeParams.num_planes;
    if (n > GST_VIDEO_FRAME_N_PLANES(&dst))
        n = GST_VIDEO_FRAME_N_PLANES(&dst);
    for (guint i = 0; i < n; i++) {
        guint8 *s = (guint8 *)sp->mappedAddr.addr[i];
        if (!s && sp->dataPtr)
            s = (guint8 *)sp->dataPtr + sp->planeParams.offset[i];
        guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&dst, i);
        if (!s || !d) {
            gst_video_frame_unmap(&dst);
            NvBufSurfaceUnMap(surf, 0, -1);
            gst_buffer_unref(out);
            NvBufSurfaceDestroy(surf);
            return NULL;
        }
        gint ss = (gint)sp->planeParams.pitch[i];
        gint ds = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&dst, i);
        guint rows = sp->planeParams.height[i];
        guint bytes = sp->planeParams.width[i] * sp->planeParams.bytesPerPix[i];
        if (bytes > (guint)ss)
            bytes = (guint)ss;
        if (bytes > (guint)ds)
            bytes = (guint)ds;
        for (guint y = 0; y < rows; y++)
            memcpy(d + y * (guint)ds, s + y * (guint)ss, bytes);
    }
    gst_video_frame_unmap(&dst);
    NvBufSurfaceUnMap(surf, 0, -1);

    gst_buffer_add_video_meta(out, GST_VIDEO_FRAME_FLAG_NONE, fmt, sp->width, sp->height);
    add_surface_meta(out, surf);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(out), nvbuf_quark(), surf, nvbuf_gst_free);
    return out;
}

NvBufSurface *gst_nv_buffer_peek_surface(GstBuffer *buf)
{
    NvBufSurface *s;
    GstNvMuxSurfaceMeta *m;
    if (!buf)
        return NULL;
    s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (s)
        return s;
    m = (GstNvMuxSurfaceMeta *)gst_buffer_get_meta(buf, gst_nv_mux_surface_meta_api_get_type());
    if (m && m->surf)
        return m->surf;
    if (gst_buffer_n_memory(buf) != 1)
        return NULL;
    {
        GstMapInfo map = GST_MAP_INFO_INIT;
        s = NULL;
        if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
            if (map.size == sizeof(NvBufSurface))
                s = (NvBufSurface *)map.data;
            gst_buffer_unmap(buf, &map);
        }
    }
    return s;
}
