/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host convert path for nvvideoconvert (v1 formats).
 * Colorspace: BT.601 limited. Interpolation 0/6=nearest, else bilinear.
 * Flip-method numbering from DS 9.1 gst-nvvideoconvert docs.
 */
#include "convert.h"
#include "../../surface/nvbufsurface_priv.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void nvbuf_qdata_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static NvBufSurface *peek_direct_surface(GstBuffer *buf)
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

/* A shallow copy of a pooled buffer shares its memory and keeps the original
 * alive through GstParentBufferMeta, but qdata is not copied. In DeepStream the
 * NVMM memory is the NvBufSurface, so a copy still maps to the same surface;
 * the stock apps read it through gst_buffer_map (for example
 * src/apps/sample_apps/deepstream-test4/deepstream_test4_app.c:631). Follow
 * the parent only while the child holds exactly the parent's memories, so a
 * lifetime-only parent cannot label unrelated pixels. The parent meta owns the
 * reference that keeps this borrowed lookup valid. The depth bound stops a
 * cyclic or pathological parent chain. */
#define PARENT_SURFACE_DEPTH 64

NvBufSurface *gst_nv_convert_peek_surface(GstBuffer *buf)
{
    for (guint depth = 0; buf && depth < PARENT_SURFACE_DEPTH; ++depth) {
        NvBufSurface *surface = peek_direct_surface(buf);
        if (surface)
            return surface;
        GstParentBufferMeta *parent = gst_buffer_get_parent_buffer_meta(buf);
        if (!parent)
            return NULL;
        guint count = gst_buffer_n_memory(buf);
        if (!count || gst_buffer_n_memory(parent->buffer) != count)
            return NULL;
        for (guint i = 0; i < count; ++i)
            if (gst_buffer_peek_memory(buf, i) != gst_buffer_peek_memory(parent->buffer, i))
                return NULL;
        buf = parent->buffer;
    }
    return NULL;
}

void gst_nv_convert_attach_surface(GstBuffer *buf, NvBufSurface *surf)
{
    if (!buf || gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark()) == surf)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), surf,
                              surf ? nvbuf_qdata_free : NULL);
}

void gst_nv_convert_attach_surface_memory(GstMemory *memory, NvBufSurface *surf)
{
    if (!memory || !surf || nvbuf_surface_ref_internal(surf) != 0)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(memory), nvbuf_quark(), surf, nvbuf_qdata_free);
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

/* GRAY8 is luma: full-range BT.601, Y = 0.299 R + 0.587 G + 0.114 B, the
 * colorimetry GStreamer negotiates for GRAY8 (1:4:0:0). 16-bit fixed point; the
 * weights sum to 65536, so white stays 255. convert_hip.cu stores the same. */
static guint8 gray8_luma(guint8 r, guint8 g, guint8 b)
{
    return (guint8)((19595u * r + 38470u * g + 7471u * b + 32768u) >> 16);
}

static void sample_rgb(const GstVideoFrame *f, gint x, gint y, guint8 *r, guint8 *g, guint8 *b,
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
        gint uvx = (x & ~1);
        gint uvy = y / 2;
        gint U = uv[uvy * uvpitch + uvx];
        gint V = uv[uvy * uvpitch + uvx + 1];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_I420) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *up = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        guint8 *vp = GST_VIDEO_FRAME_PLANE_DATA(f, 2);
        gint ypitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint uvpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        gint Y = yp[y * ypitch + x];
        gint U = up[(y / 2) * uvpitch + (x / 2)];
        gint V = vp[(y / 2) * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 2) + (x / 2)];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_UYVY) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint pair = x & ~1;
        guint8 *px = p + y * stride + pair * 2;
        gint U = px[0];
        gint Y = (x & 1) ? px[3] : px[1];
        gint V = px[2];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_GRAY8) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 Y = p[y * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0) + x];
        *r = *g = *b = Y;
        return;
    }
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    gint bpp = (gint)GST_VIDEO_FRAME_COMP_PSTRIDE(f, 0);
    guint8 *px = p + y * stride + x * bpp;
    if (fmt == GST_VIDEO_FORMAT_RGBA) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        *a = px[3];
    }
    else if (fmt == GST_VIDEO_FORMAT_BGRx) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
    }
    else if (fmt == GST_VIDEO_FORMAT_RGB) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
    }
    else if (fmt == GST_VIDEO_FORMAT_BGR) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
    }
    else {
        *r = *g = *b = 0;
    }
}

static void store_rgb(GstVideoFrame *f, gint x, gint y, guint8 r, guint8 g, guint8 b, guint8 a)
{
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    if (x < 0 || y < 0 || x >= w || y >= h)
        return;
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 Y, U, V;
        rgb_to_yuv(r, g, b, &Y, &U, &V);
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        gint ypitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint uvpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        yp[y * ypitch + x] = Y;
        if (((x | y) & 1) == 0) {
            uv[(y / 2) * uvpitch + x] = U;
            uv[(y / 2) * uvpitch + x + 1] = V;
        }
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_I420) {
        guint8 Y, U, V;
        rgb_to_yuv(r, g, b, &Y, &U, &V);
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *up = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        guint8 *vp = GST_VIDEO_FRAME_PLANE_DATA(f, 2);
        yp[y * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0) + x] = Y;
        if (((x | y) & 1) == 0) {
            up[(y / 2) * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1) + (x / 2)] = U;
            vp[(y / 2) * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 2) + (x / 2)] = V;
        }
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_UYVY) {
        guint8 Y, U, V;
        rgb_to_yuv(r, g, b, &Y, &U, &V);
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint pair = x & ~1;
        guint8 *px = p + y * stride + pair * 2;
        if (x & 1)
            px[3] = Y;
        else
            px[1] = Y;
        /* Chroma is shared by the pair. Write U,V on even x, same as NV12. */
        if ((x & 1) == 0) {
            px[0] = U;
            px[2] = V;
        }
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_GRAY8) {
        ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(
            f, 0))[y * (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0) + x] = gray8_luma(r, g, b);
        return;
    }
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    gint bpp = (gint)GST_VIDEO_FRAME_COMP_PSTRIDE(f, 0);
    guint8 *px = p + y * stride + x * bpp;
    if (fmt == GST_VIDEO_FORMAT_RGBA) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = a;
    }
    else if (fmt == GST_VIDEO_FORMAT_BGRx) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
        px[3] = 255;
    }
    else if (fmt == GST_VIDEO_FORMAT_RGB) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
    }
    else if (fmt == GST_VIDEO_FORMAT_BGR) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
    }
}

/* Map dest (dx,dy) to source coordinates given flip-method (DS 9.1 table).
 * The result lies in the source region before scaling: dw x dh, or dh x dw
 * for the quarter turns and diagonals (see flip_swaps_axes). Orientation names
 * follow the Gst-nvvideoconvert flip-method documentation. */
static void map_flip(gint dx, gint dy, gint dw, gint dh, gint flip, gint *sx, gint *sy)
{
    switch (flip) {
        case 1: /* counterclockwise 90: the right column becomes the top row */
            *sx = dh - 1 - dy;
            *sy = dx;
            return;
        case 2: /* 180 */
            *sx = dw - 1 - dx;
            *sy = dh - 1 - dy;
            return;
        case 3: /* clockwise 90: the left column becomes the top row */
            *sx = dy;
            *sy = dw - 1 - dx;
            return;
        case 4: /* horizontal */
            *sx = dw - 1 - dx;
            *sy = dy;
            return;
        case 5: /* upper-right / lower-left diagonal */
            *sx = dh - 1 - dy;
            *sy = dw - 1 - dx;
            return;
        case 6: /* vertical */
            *sx = dx;
            *sy = dh - 1 - dy;
            return;
        case 7: /* upper-left / lower-right diagonal (transpose) */
            *sx = dy;
            *sy = dx;
            return;
        default:
            *sx = dx;
            *sy = dy;
            return;
    }
}

/* Quarter turns and diagonal flips exchange the output width and height. */
static gboolean flip_swaps_axes(gint flip)
{
    return flip == 1 || flip == 3 || flip == 5 || flip == 7;
}

/* The first component a plane holds carries that plane's subsampled size and
 * pixel stride (NV12 plane 1 starts with U, I420 plane 2 is V). -1 when the
 * format has no such plane. */
static gint plane_component(const GstVideoFrame *frame, guint plane)
{
    if (plane >= GST_VIDEO_FRAME_N_PLANES(frame))
        return -1;
    gint comp[GST_VIDEO_MAX_COMPONENTS];
    gst_video_format_info_component(frame->info.finfo, plane, comp);
    return comp[0];
}

gint gst_nv_frame_plane_rows(const GstVideoFrame *frame, guint plane)
{
    gint c = plane_component(frame, plane);
    return c < 0 ? 0 : (gint)GST_VIDEO_FRAME_COMP_HEIGHT(frame, c);
}

gint gst_nv_frame_plane_row_bytes(const GstVideoFrame *frame, guint plane)
{
    gint c = plane_component(frame, plane);
    return c < 0 ? 0
                 : (gint)GST_VIDEO_FRAME_COMP_WIDTH(frame, c) *
                       (gint)GST_VIDEO_FRAME_COMP_PSTRIDE(frame, c);
}

gsize gst_nv_frame_plane_bytes(const GstVideoFrame *frame, guint plane)
{
    gint rows = gst_nv_frame_plane_rows(frame, plane);
    return rows ? (gsize)GST_VIDEO_FRAME_PLANE_STRIDE(frame, plane) * (gsize)rows : 0;
}

void gst_nv_clamp_crop(GstNvCrop *c, gint img_w, gint img_h, gboolean allow_odd)
{
    if (!c->set) {
        c->left = 0;
        c->top = 0;
        c->width = img_w;
        c->height = img_h;
        return;
    }
    if (c->left < 0)
        c->left = 0;
    if (c->top < 0)
        c->top = 0;
    if (c->left >= img_w)
        c->left = img_w - 1;
    if (c->top >= img_h)
        c->top = img_h - 1;
    if (c->width < 1)
        c->width = 1;
    if (c->height < 1)
        c->height = 1;
    if (c->width > img_w - c->left)
        c->width = img_w - c->left;
    if (c->height > img_h - c->top)
        c->height = img_h - c->top;
    if (!allow_odd) {
        c->left &= ~1;
        c->top &= ~1;
        c->width &= ~1;
        c->height &= ~1;
        if (c->width < 2)
            c->width = MIN(2, img_w - c->left);
        if (c->height < 2)
            c->height = MIN(2, img_h - c->top);
    }
}

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_hip_available(void)
{
    return FALSE;
}
GstNvHipScratch *gst_nv_hip_scratch_new(void)
{
    return NULL;
}
void gst_nv_hip_scratch_free(GstNvHipScratch *scratch)
{
    (void)scratch;
}
guint64 gst_nv_hip_malloc_count(void)
{
    return 0;
}
guint64 gst_nv_hip_h2d_count(void)
{
    return 0;
}
guint64 gst_nv_hip_d2h_count(void)
{
    return 0;
}
gboolean gst_nv_convert_frame_hip(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd)
{
    (void)in;
    (void)out;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
}
gboolean gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, const GstVideoFrame *in,
                                          GstVideoFrame *out, const GstNvCrop *src_crop,
                                          const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                          gboolean allow_odd, gboolean in_nvmm,
                                          gboolean out_nvmm)
{
    (void)scratch;
    (void)in;
    (void)out;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    (void)in_nvmm;
    (void)out_nvmm;
    return FALSE;
}
gboolean gst_nv_convert_surface_hip(NvBufSurface *in, guint in_idx, NvBufSurface *out,
                                    guint out_idx, const GstNvCrop *src_crop,
                                    const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                    gboolean allow_odd)
{
    (void)in;
    (void)in_idx;
    (void)out;
    (void)out_idx;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
}
gboolean gst_nv_convert_surface_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                            guint in_idx, NvBufSurface *out, guint out_idx,
                                            const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                            gint interpolation, gint flip, gboolean allow_odd)
{
    (void)scratch;
    (void)in;
    (void)in_idx;
    (void)out;
    (void)out_idx;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
}
gboolean gst_nv_convert_va_ready_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                             guint in_idx, NvBufSurface *out, guint out_idx,
                                             const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                             gint interpolation, gint flip, gboolean allow_odd)
{
    return gst_nv_convert_surface_hip_scratch(scratch, in, in_idx, out, out_idx, src_crop, dst_crop,
                                              interpolation, flip, allow_odd);
}
#endif

#ifndef MAINSTREAM_HAVE_VA
gboolean gst_nv_vpp_available(void)
{
    return FALSE;
}
gboolean gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd)
{
    (void)in;
    (void)out;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
}
gboolean gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                      GstBuffer *outbuf, const GstVideoInfo *out_info,
                                      const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                      gint interpolation, gint flip, gboolean allow_odd)
{
    (void)inbuf;
    (void)in_info;
    (void)outbuf;
    (void)out_info;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
}
GstNvConvertVaCache *gst_nv_convert_va_cache_new(void)
{
    return NULL;
}
void gst_nv_convert_va_cache_free(GstNvConvertVaCache *cache)
{
    (void)cache;
}
NvBufSurface *gst_nv_convert_import_va_buffer(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                              const GstVideoInfo *in_info, guint gpu_id)
{
    (void)cache;
    (void)inbuf;
    (void)in_info;
    (void)gpu_id;
    return NULL;
}

NvBufSurface *gst_nv_convert_import_va_buffer_ready(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                                    const GstVideoInfo *info, guint gpu_id,
                                                    gboolean *ready)
{
    if (ready)
        *ready = FALSE;
    return gst_nv_convert_import_va_buffer(cache, inbuf, info, gpu_id);
}
gboolean gst_nv_convert_va_buffer_to_surface(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                             const GstVideoInfo *in_info, NvBufSurface *out,
                                             guint out_idx)
{
    (void)cache;
    (void)inbuf;
    (void)in_info;
    (void)out;
    (void)out_idx;
    return FALSE;
}
#endif

gboolean gst_nv_convert_frame(const GstVideoFrame *in, GstVideoFrame *out,
                              const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                              gint interpolation, gint flip, gboolean allow_odd)
{
    gint iw = (gint)GST_VIDEO_FRAME_WIDTH(in);
    gint ih = (gint)GST_VIDEO_FRAME_HEIGHT(in);
    gint ow = (gint)GST_VIDEO_FRAME_WIDTH(out);
    gint oh = (gint)GST_VIDEO_FRAME_HEIGHT(out);
    GstNvCrop sc = src_crop ? *src_crop : (GstNvCrop){0};
    GstNvCrop dc = dst_crop ? *dst_crop : (GstNvCrop){0};
    gst_nv_clamp_crop(&sc, iw, ih, allow_odd);
    gst_nv_clamp_crop(&dc, ow, oh, allow_odd);

    /* clear dest outside dest-crop */
    if (dc.set) {
        guint8 zr = 0, zg = 0, zb = 0, za = 255;
        for (gint y = 0; y < oh; y++)
            for (gint x = 0; x < ow; x++)
                store_rgb(out, x, y, zr, zg, zb, za);
    }

    gint nearest = (interpolation == 0 || interpolation == 6);
    /* Size of the dest-crop seen in source orientation: scale factors. */
    gint vw = flip_swaps_axes(flip) ? dc.height : dc.width;
    gint vh = flip_swaps_axes(flip) ? dc.width : dc.height;
    for (gint oy = 0; oy < dc.height; oy++) {
        for (gint ox = 0; ox < dc.width; ox++) {
            gint dx = dc.left + ox;
            gint dy = dc.top + oy;
            gint mx, my;
            map_flip(ox, oy, dc.width, dc.height, flip, &mx, &my);
            /* map flipped dest-crop pixel into src-crop */
            if (nearest) {
                gint sx = sc.left + (mx * sc.width) / (vw > 0 ? vw : 1);
                gint sy = sc.top + (my * sc.height) / (vh > 0 ? vh : 1);
                guint8 r, g, b, a;
                sample_rgb(in, sx, sy, &r, &g, &b, &a);
                store_rgb(out, dx, dy, r, g, b, a);
            }
            else {
                float fx = sc.left + ((float)mx + 0.5f) * sc.width / (float)vw - 0.5f;
                float fy = sc.top + ((float)my + 0.5f) * sc.height / (float)vh - 0.5f;
                /* floor, not truncation: at the top/left edge fx is in
                 * (-0.5, 0) and must weight the clamped edge sample. */
                gint x0 = (gint)floorf(fx);
                gint y0 = (gint)floorf(fy);
                float tx = fx - (float)x0;
                float ty = fy - (float)y0;
                guint8 r00, g00, b00, a00, r10, g10, b10, a10, r01, g01, b01, a01, r11, g11, b11,
                    a11;
                sample_rgb(in, x0, y0, &r00, &g00, &b00, &a00);
                sample_rgb(in, x0 + 1, y0, &r10, &g10, &b10, &a10);
                sample_rgb(in, x0, y0 + 1, &r01, &g01, &b01, &a01);
                sample_rgb(in, x0 + 1, y0 + 1, &r11, &g11, &b11, &a11);
                guint8 r = clampu8((gint)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 +
                                          (1 - tx) * ty * r01 + tx * ty * r11));
                guint8 g = clampu8((gint)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 +
                                          (1 - tx) * ty * g01 + tx * ty * g11));
                guint8 b = clampu8((gint)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 +
                                          (1 - tx) * ty * b01 + tx * ty * b11));
                store_rgb(out, dx, dy, r, g, b, 255);
            }
        }
    }
    return TRUE;
}

gboolean gst_nv_parse_crop(const gchar *s, GstNvCrop *out)
{
    memset(out, 0, sizeof(*out));
    if (!s || s[0] == '\0')
        return TRUE;
    gint values[4] = {0};
    const gchar *p = s;
    for (guint i = 0; i < 4; i++) {
        if (!g_ascii_isdigit(*p))
            return FALSE;
        while (g_ascii_isdigit(*p)) {
            gint digit = *p - '0';
            if (values[i] > (G_MAXINT - digit) / 10)
                return FALSE;
            values[i] = values[i] * 10 + digit;
            p++;
        }
        if (i < 3) {
            if (*p++ != ':')
                return FALSE;
        }
    }
    if (*p != '\0')
        return FALSE;
    if (values[0] == 0 && values[1] == 0 && values[2] == 0 && values[3] == 0)
        return TRUE;
    if (values[2] == 0 || values[3] == 0)
        return FALSE;
    out->left = values[0];
    out->top = values[1];
    out->width = values[2];
    out->height = values[3];
    out->set = TRUE;
    return TRUE;
}
