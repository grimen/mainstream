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

gboolean gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index)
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
        for (guint y = 0; y < dh; y++) {
            for (guint x = 0; x < dw; x++) {
                guint8 r, g, b, a;
                gint sx = (gint)(x * sw / dw);
                gint sy = (gint)(y * sh / dh);
                sample_rgba(src, sx, sy, &r, &g, &b, &a);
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
