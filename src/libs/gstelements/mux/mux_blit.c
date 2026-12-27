/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host blit/scale into NvBufSurface. CUDA compose kernel is deferred.
 */
#include "mux_blit.h"
#include "mux_surface_meta.h"
#include "../../surface/nvbufsurface_priv.h"
#include "../../surftransform/composite_pixel.h"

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

static void sample_rgba_method(const GstVideoFrame *f, float fx, float fy, float scale_x,
                               float scale_y, guint method, guint8 *r, guint8 *g, guint8 *b,
                               guint8 *a)
{
    float accum[4] = {0}, total = 0;
    if (method == NvBufSurfTransformInter_Algo2) {
        float left = fx + 0.5f - scale_x / 2, top = fy + 0.5f - scale_y / 2;
        float right = left + scale_x, bottom = top + scale_y;
        for (gint y = (gint)floorf(top); y < (gint)ceilf(bottom); ++y)
            for (gint x = (gint)floorf(left); x < (gint)ceilf(right); ++x) {
                float weight = (fminf(right, x + 1.0f) - fmaxf(left, (float)x)) *
                               (fminf(bottom, y + 1.0f) - fmaxf(top, (float)y));
                guint8 sample[4];
                sample_rgba(f, x, y, &sample[0], &sample[1], &sample[2], &sample[3]);
                for (guint c = 0; c < 4; c++)
                    accum[c] += weight * sample[c];
                total += weight;
            }
    }
    else {
        float cx = fx + 0.5f, cy = fy + 0.5f;
        gint radius = method == NvBufSurfTransformInter_Algo1   ? 2
                      : method == NvBufSurfTransformInter_Algo3 ? 3
                                                                : 1;
        gint ix = (gint)floorf(fx), iy = (gint)floorf(fy);
        for (gint y = iy - radius + 1; y <= iy + radius; ++y)
            for (gint x = ix - radius + 1; x <= ix + radius; ++x) {
                float weight =
                    cp_weight(cx - (x + 0.5f), method) * cp_weight(cy - (y + 0.5f), method);
                guint8 sample[4];
                sample_rgba(f, x, y, &sample[0], &sample[1], &sample[2], &sample[3]);
                for (guint c = 0; c < 4; c++)
                    accum[c] += weight * sample[c];
                total += weight;
            }
    }
    *r = clampu8((gint)floorf(accum[0] / total + 0.5f));
    *g = clampu8((gint)floorf(accum[1] / total + 0.5f));
    *b = clampu8((gint)floorf(accum[2] / total + 0.5f));
    *a = clampu8((gint)floorf(accum[3] / total + 0.5f));
}

static void write_dst_pixel(NvBufSurfaceParams *sp, guint x, guint y, const guint8 rgba[4],
                            const guint8 yuv[3])
{
    if (sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA) {
        guint8 *px = (guint8 *)sp->mappedAddr.addr[0] + y * sp->planeParams.pitch[0] + x * 4;
        memcpy(px, rgba, 4);
        return;
    }
    guint8 *yp = (guint8 *)sp->mappedAddr.addr[0];
    yp[y * sp->planeParams.pitch[0] + x] = yuv[0];
    if (sp->colorFormat == NVBUF_COLOR_FORMAT_NV12) {
        guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
        guint uvx = (x & ~1u);
        uv[(y / 2) * sp->planeParams.pitch[1] + uvx] = yuv[1];
        uv[(y / 2) * sp->planeParams.pitch[1] + uvx + 1] = yuv[2];
    }
    else {
        guint8 *up = (guint8 *)sp->mappedAddr.addr[1];
        guint8 *vp = (guint8 *)sp->mappedAddr.addr[2];
        up[(y / 2) * sp->planeParams.pitch[1] + x / 2] = yuv[1];
        vp[(y / 2) * sp->planeParams.pitch[2] + x / 2] = yuv[2];
    }
}

/* One converted source pixel: the RGBA sample and its BT.601 YUV. */
typedef struct {
    guint8 rgba[4];
    guint8 yuv[3];
} BlitPixel;

static void blit_pixel_from(BlitPixel *px, guint8 r, guint8 g, guint8 b, guint8 a, gboolean yuv)
{
    px->rgba[0] = r;
    px->rgba[1] = g;
    px->rgba[2] = b;
    px->rgba[3] = a;
    if (yuv)
        rgb_to_yuv(r, g, b, &px->yuv[0], &px->yuv[1], &px->yuv[2]);
}

/* Nearest-type scale. The per-pixel loop below sampled and converted every
 * destination pixel, so a 160x120 decode scaled into a 1080p batch paid two
 * colour conversions per output pixel. The nearest source column and row are
 * fixed per destination column and row, so each distinct source pixel is
 * converted once into a table and the output is written from it. Output bytes
 * are unchanged: same coordinate arithmetic, same conversion, same write order. */
static gboolean blit_nearest(const GstVideoFrame *src, NvBufSurfaceParams *sp, guint left,
                             guint top, guint fit_w, guint fit_h)
{
    guint dw = sp->width, dh = sp->height;
    guint sw = GST_VIDEO_FRAME_WIDTH(src), sh = GST_VIDEO_FRAME_HEIGHT(src);
    gint *xcol = g_new(gint, dw); /* compact source column, -1 = padding */
    gint *yrow = g_new(gint, dh);
    gint *ux = g_new(gint, MIN(dw, sw) + 1);
    gint *uy = g_new(gint, MIN(dh, sh) + 1);
    guint nx = 0, ny = 0;
    gboolean yuv = sp->colorFormat != NVBUF_COLOR_FORMAT_RGBA;
    for (guint x = 0; x < dw; x++) {
        xcol[x] = -1;
        if (x < left || x >= left + fit_w)
            continue;
        float sx = ((float)(x - left) + 0.5f) * sw / fit_w - 0.5f;
        gint ix = clampi((gint)floorf(sx + 0.5f), 0, (gint)sw - 1);
        if (nx == 0 || ux[nx - 1] != ix)
            ux[nx++] = ix;
        xcol[x] = (gint)nx - 1;
    }
    for (guint y = 0; y < dh; y++) {
        yrow[y] = -1;
        if (y < top || y >= top + fit_h)
            continue;
        float sy = ((float)(y - top) + 0.5f) * sh / fit_h - 0.5f;
        gint iy = clampi((gint)floorf(sy + 0.5f), 0, (gint)sh - 1);
        if (ny == 0 || uy[ny - 1] != iy)
            uy[ny++] = iy;
        yrow[y] = (gint)ny - 1;
    }
    BlitPixel *table = g_new(BlitPixel, (gsize)nx * ny + 1);
    for (guint j = 0; j < ny; j++)
        for (guint i = 0; i < nx; i++) {
            guint8 r, g, b, a;
            sample_rgba(src, ux[i], uy[j], &r, &g, &b, &a);
            blit_pixel_from(&table[(gsize)j * nx + i], r, g, b, a, yuv);
        }
    BlitPixel pad = {{0}, {0}};
    blit_pixel_from(&pad, 0, 0, 0, 255, yuv);
    for (guint y = 0; y < dh; y++) {
        const BlitPixel *row = yrow[y] < 0 ? NULL : &table[(gsize)yrow[y] * nx];
        for (guint x = 0; x < dw; x++) {
            const BlitPixel *px = row && xcol[x] >= 0 ? &row[xcol[x]] : &pad;
            write_dst_pixel(sp, x, y, px->rgba, px->yuv);
        }
    }
    g_free(table);
    g_free(uy);
    g_free(ux);
    g_free(yrow);
    g_free(xcol);
    return TRUE;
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
                               gboolean enable_padding, guint interpolation_method)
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
        if (interpolation_method == NvBufSurfTransformInter_Nearest ||
            interpolation_method == NvBufSurfTransformInter_Algo4 ||
            interpolation_method == NvBufSurfTransformInter_Default) {
            ok = blit_nearest(src, sp, left, top, fit_w, fit_h);
            NvBufSurfaceUnMap(dst, (int)index, -1);
            return ok;
        }
        for (guint y = 0; y < dh; y++) {
            for (guint x = 0; x < dw; x++) {
                guint8 r = 0, g = 0, b = 0, a = 255;
                if (x >= left && x < left + fit_w && y >= top && y < top + fit_h) {
                    float sx = ((float)(x - left) + 0.5f) * sw / fit_w - 0.5f;
                    float sy = ((float)(y - top) + 0.5f) * sh / fit_h - 0.5f;
                    sample_rgba_method(src, sx, sy, (float)sw / fit_w, (float)sh / fit_h,
                                       interpolation_method, &r, &g, &b, &a);
                }
                BlitPixel px = {{0}, {0}};
                blit_pixel_from(&px, r, g, b, a, sp->colorFormat != NVBUF_COLOR_FORMAT_RGBA);
                write_dst_pixel(sp, x, y, px.rgba, px.yuv);
            }
        }
        ok = TRUE;
    }
    NvBufSurfaceUnMap(dst, (int)index, -1);
    return ok;
}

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
    m->owns_ref = FALSE;
    return TRUE;
}

static void surface_meta_free(GstMeta *meta, GstBuffer *buffer)
{
    GstNvMuxSurfaceMeta *m = (GstNvMuxSurfaceMeta *)meta;
    (void)buffer;
    if (m->owns_ref && m->surf)
        NvBufSurfaceDestroy(m->surf);
}

static const GstMetaInfo *gst_nv_mux_surface_meta_get_info(void);
static GQuark nvbuf_quark(void);

static gboolean surface_meta_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *src, GQuark type,
                                       gpointer data)
{
    GstNvMuxSurfaceMeta *m = (GstNvMuxSurfaceMeta *)meta;
    (void)data;
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return TRUE;
    if (m->surf && nvbuf_surface_ref_internal(m->surf) != 0)
        return FALSE;
    GstNvMuxSurfaceMeta *nm =
        (GstNvMuxSurfaceMeta *)gst_buffer_add_meta(dest, gst_nv_mux_surface_meta_get_info(), NULL);
    if (!nm) {
        if (m->surf)
            NvBufSurfaceDestroy(m->surf);
        return FALSE;
    }
    (void)src;
    nm->surf = m->surf;
    nm->owns_ref = m->surf != NULL;
    /* Buffer copies keep GstMeta but drop mini-object qdata. nvdsvideotemplate
     * and custom libraries look up "nvbufsurface" on the buffer they receive.
     * The copied meta owns the extra ref, so this quark must not free it. */
    if (nm->surf &&
        gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(dest), nvbuf_quark()) != nm->surf)
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(dest), nvbuf_quark(), nm->surf, NULL);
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

gboolean gst_nv_buffer_surface_matches(GstBuffer *buf, guint batch, guint width, guint height,
                                       NvBufSurfaceColorFormat color, NvBufSurfaceMemType mem,
                                       guint gpu_id)
{
    NvBufSurface *surf = gst_nv_buffer_peek_surface(buf);
    return surf && nvbuf_surface_unique_internal(surf) && surf->surfaceList &&
           surf->batchSize >= batch && surf->gpuId == gpu_id && surf->memType == mem &&
           surf->surfaceList[0].width == width && surf->surfaceList[0].height == height &&
           surf->surfaceList[0].colorFormat == color;
}

static gboolean wrap_surface_memory(GstBuffer *buf, NvBufSurface *surf)
{
    GstMemory *memory =
        gst_memory_new_wrapped(0, surf, sizeof(*surf), 0, sizeof(*surf), NULL, NULL);
    if (!memory)
        return FALSE;
    gst_buffer_remove_all_memory(buf);
    gst_buffer_append_memory(buf, memory);
    return TRUE;
}

static gboolean attach_surface_metadata(GstBuffer *buf, NvBufSurface *surf, GstVideoFormat fmt)
{
    if (!buf || !surf || !surf->surfaceList || !surf->numFilled || fmt == GST_VIDEO_FORMAT_UNKNOWN)
        return FALSE;
    NvBufSurfaceParams *sp = &surf->surfaceList[0];
    gpointer attached = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (attached != surf)
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), surf, nvbuf_gst_free);
    GstNvMuxSurfaceMeta *meta =
        (GstNvMuxSurfaceMeta *)gst_buffer_get_meta(buf, gst_nv_mux_surface_meta_api_get_type());
    if (!meta)
        meta = (GstNvMuxSurfaceMeta *)gst_buffer_add_meta(buf, gst_nv_mux_surface_meta_get_info(),
                                                          NULL);
    if (!meta)
        return FALSE;
    meta->surf = surf;
    GstVideoMeta *video_meta = gst_buffer_get_video_meta(buf);
    if (!video_meta)
        video_meta =
            gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, fmt, sp->width, sp->height);
    else {
        video_meta->format = fmt;
        video_meta->width = sp->width;
        video_meta->height = sp->height;
    }
    return video_meta != NULL;
}

gboolean gst_nv_buffer_attach_surface_metadata(GstBuffer *buf, NvBufSurface *surf,
                                               GstVideoFormat fmt)
{
    return attach_surface_metadata(buf, surf, fmt);
}

gboolean gst_nv_buffer_attach_surface(GstBuffer *buf, NvBufSurface *surf, GstVideoFormat fmt,
                                      gboolean copy_host)
{
    if (!attach_surface_metadata(buf, surf, fmt))
        return FALSE;
    NvBufSurfaceParams *sp = &surf->surfaceList[0];
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, (gint)sp->width, (gint)sp->height);
    if (!copy_host)
        return TRUE;
    if (NvBufSurfaceMap(surf, 0, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    GstVideoFrame dst;
    if (!gst_video_frame_map(&dst, &info, buf, GST_MAP_WRITE)) {
        NvBufSurfaceUnMap(surf, 0, -1);
        return FALSE;
    }
    guint planes = MIN((guint)sp->planeParams.num_planes, GST_VIDEO_FRAME_N_PLANES(&dst));
    gboolean ok = TRUE;
    for (guint i = 0; i < planes; i++) {
        const guint8 *src = (const guint8 *)sp->mappedAddr.addr[i];
        guint8 *out = GST_VIDEO_FRAME_PLANE_DATA(&dst, i);
        guint src_pitch = sp->planeParams.pitch[i];
        guint dst_pitch = GST_VIDEO_FRAME_PLANE_STRIDE(&dst, i);
        guint rows = sp->planeParams.height[i];
        guint bytes = sp->planeParams.width[i] * sp->planeParams.bytesPerPix[i];
        if (!src || !out || bytes > src_pitch || bytes > dst_pitch) {
            ok = FALSE;
            break;
        }
        for (guint y = 0; y < rows; y++)
            memcpy(out + y * dst_pitch, src + y * src_pitch, bytes);
    }
    gst_video_frame_unmap(&dst);
    NvBufSurfaceUnMap(surf, 0, -1);
    return ok;
}

gboolean gst_nv_mux_surface_is_host_alias(NvBufSurface *surf)
{
    return nvbuf_surface_host_alias_internal(surf) != 0;
}

gboolean gst_nv_mux_blit_surface(NvBufSurface *src, const GstVideoInfo *info, NvBufSurface *dst,
                                 guint index, gboolean enable_padding, guint interpolation_method)
{
    if (!src || !info || NvBufSurfaceMap(src, 0, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    const NvBufSurfaceParams *sp = &src->surfaceList[0];
    NvBufSurfaceColorFormat want;
    GstVideoFrame frame;
    memset(&frame, 0, sizeof(frame));
    gboolean ok = gst_nv_mux_format_to_nvbuf(GST_VIDEO_INFO_FORMAT(info), &want) &&
                  want == sp->colorFormat &&
                  gst_video_info_set_format(&frame.info, GST_VIDEO_INFO_FORMAT(info), sp->width,
                                            sp->height) &&
                  GST_VIDEO_INFO_N_PLANES(&frame.info) == sp->planeParams.num_planes;
    if (ok) {
        frame.info.colorimetry = info->colorimetry;
        for (guint p = 0; p < sp->planeParams.num_planes; p++) {
            frame.data[p] = sp->mappedAddr.addr[p];
            GST_VIDEO_INFO_PLANE_STRIDE(&frame.info, p) = (gint)sp->planeParams.pitch[p];
        }
        ok = gst_nv_mux_blit_frame(&frame, dst, index, enable_padding, interpolation_method);
    }
    NvBufSurfaceUnMap(src, 0, -1);
    return ok;
}

GstBuffer *gst_nv_buffer_surface_view(GstBuffer *buf)
{
    NvBufSurface *surf = gst_nv_buffer_peek_surface(buf);
    if (!surf || nvbuf_surface_ref_internal(surf) != 0)
        return NULL;
    GstBuffer *view =
        gst_buffer_new_wrapped_full(0, surf, sizeof(*surf), 0, sizeof(*surf), surf, nvbuf_gst_free);
    if (!view) {
        NvBufSurfaceDestroy(surf);
        return NULL;
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(view), nvbuf_quark(), surf, NULL);
    if (!gst_buffer_copy_into(view, buf, GST_BUFFER_COPY_METADATA, 0, -1)) {
        gst_buffer_unref(view);
        return NULL;
    }
    GstVideoMeta *video = gst_buffer_get_video_meta(buf);
    if (video)
        gst_buffer_add_video_meta_full(view, video->flags, video->format, video->width,
                                       video->height, video->n_planes, video->offset,
                                       video->stride);
    /* A surface reference alone lets the pool hand this parent out again while
     * the view still uses its storage; the next batch then finds the surface
     * shared and allocates another. GstParentBufferMeta keeps the parent leased
     * until the view (or a shallow copy of it) is released. Added last, so the
     * lease ends after the copied surface metadata has dropped its references. */
    if (!gst_buffer_add_parent_buffer_meta(view, buf)) {
        gst_buffer_unref(view);
        return NULL;
    }
    return view;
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
        if (!wrap_surface_memory(out, surf)) {
            gst_buffer_unref(out);
            NvBufSurfaceDestroy(surf);
            return NULL;
        }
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
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(out),
                              g_quark_from_static_string("nvbufsurface-host-copy"),
                              GINT_TO_POINTER(1), NULL);
    return out;
}

NvBufSurface *gst_nv_buffer_peek_surface(GstBuffer *buf)
{
    NvBufSurface *s;
    if (!buf)
        return NULL;
    s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (s)
        return s;
    s = gst_nv_mux_surface_meta_peek(buf);
    if (s)
        return s;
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
