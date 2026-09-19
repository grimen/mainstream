/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * VA VPP path for nvvideoconvert (DESIGN.md §4: VPP first, host fallback).
 * cpu-ci has no libva: this file is only compiled when MAINSTREAM_HAVE_VA.
 */
#include "convert.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_vpp.h>

typedef struct {
    pthread_mutex_t lock;
    int drm_fd;
    VADisplay dpy;
    int ready; /* 0 unknown, 1 yes, -1 no */
    VAConfigID config;
    int have_config;
} VppState;

static VppState g_vpp = {.lock = PTHREAD_MUTEX_INITIALIZER, .drm_fd = -1};

static int fourcc_of(GstVideoFormat fmt)
{
    switch (fmt) {
        case GST_VIDEO_FORMAT_NV12:
            return VA_FOURCC_NV12;
        case GST_VIDEO_FORMAT_I420:
            return VA_FOURCC_I420;
        case GST_VIDEO_FORMAT_RGBA:
            return VA_FOURCC_RGBA;
        case GST_VIDEO_FORMAT_BGRx:
            return VA_FOURCC_BGRX;
        case GST_VIDEO_FORMAT_BGRA:
            return VA_FOURCC_BGRA;
        case GST_VIDEO_FORMAT_RGBx:
            return VA_FOURCC_RGBX;
        default:
            return 0;
    }
}

static int open_display(void)
{
    static const char *nodes[] = {"/dev/dri/renderD128", "/dev/dri/renderD129",
                                  "/dev/dri/renderD130", NULL};
    const char *env = getenv("MAINSTREAM_VA_RENDER");
    const char *try_nodes[5];
    int n = 0;
    if (env && env[0])
        try_nodes[n++] = env;
    for (int i = 0; nodes[i]; i++)
        try_nodes[n++] = nodes[i];
    try_nodes[n] = NULL;
    for (int i = 0; try_nodes[i]; i++) {
        int fd = open(try_nodes[i], O_RDWR);
        if (fd < 0)
            continue;
        VADisplay dpy = vaGetDisplayDRM(fd);
        if (!dpy) {
            close(fd);
            continue;
        }
        int maj = 0, min = 0;
        if (vaInitialize(dpy, &maj, &min) != VA_STATUS_SUCCESS) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        int nent = vaMaxNumEntrypoints(dpy);
        if (nent <= 0 || nent > 64) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        VAEntrypoint eps[64];
        int got = 0;
        if (vaQueryConfigEntrypoints(dpy, VAProfileNone, eps, &got) != VA_STATUS_SUCCESS) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        int vpp = 0;
        for (int e = 0; e < got; e++)
            if (eps[e] == VAEntrypointVideoProc)
                vpp = 1;
        if (!vpp) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        VAConfigID cfg = 0;
        if (vaCreateConfig(dpy, VAProfileNone, VAEntrypointVideoProc, NULL, 0, &cfg) !=
            VA_STATUS_SUCCESS) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        g_vpp.drm_fd = fd;
        g_vpp.dpy = dpy;
        g_vpp.config = cfg;
        g_vpp.have_config = 1;
        return 1;
    }
    return 0;
}

gboolean gst_nv_vpp_available(void)
{
    pthread_mutex_lock(&g_vpp.lock);
    if (g_vpp.ready == 0)
        g_vpp.ready = open_display() ? 1 : -1;
    int ok = g_vpp.ready == 1;
    pthread_mutex_unlock(&g_vpp.lock);
    return ok;
}

static VASurfaceID make_surface(VADisplay dpy, int fourcc, gint w, gint h)
{
    VASurfaceAttrib attr;
    memset(&attr, 0, sizeof attr);
    attr.type = VASurfaceAttribPixelFormat;
    attr.flags = VA_SURFACE_ATTRIB_SETTABLE;
    attr.value.type = VAGenericValueTypeInteger;
    attr.value.value.i = fourcc;
    VASurfaceID id = VA_INVALID_ID;
    if (vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420, (unsigned)w, (unsigned)h, &id, 1, &attr, 1) !=
            VA_STATUS_SUCCESS &&
        vaCreateSurfaces(dpy, VA_RT_FORMAT_RGB32, (unsigned)w, (unsigned)h, &id, 1, &attr, 1) !=
            VA_STATUS_SUCCESS)
        return VA_INVALID_ID;
    return id;
}

static int copy_plane(guint8 *dst, gint dpitch, const guint8 *src, gint spitch, gint wbytes,
                      gint rows)
{
    if (!dst || !src || wbytes <= 0 || rows <= 0)
        return -1;
    for (gint y = 0; y < rows; y++)
        memcpy(dst + (size_t)y * (size_t)dpitch, src + (size_t)y * (size_t)spitch, (size_t)wbytes);
    return 0;
}

static int upload_frame(VADisplay dpy, VASurfaceID id, const GstVideoFrame *f)
{
    VAImage img;
    if (vaDeriveImage(dpy, id, &img) != VA_STATUS_SUCCESS)
        return -1;
    void *p = NULL;
    if (vaMapBuffer(dpy, img.buf, &p) != VA_STATUS_SUCCESS) {
        vaDestroyImage(dpy, img.image_id);
        return -1;
    }
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    int rc = 0;
    if (fmt == GST_VIDEO_FORMAT_NV12 && img.num_planes >= 2) {
        rc |= copy_plane((guint8 *)p + img.offsets[0], (gint)img.pitches[0],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         w, h);
        rc |= copy_plane((guint8 *)p + img.offsets[1], (gint)img.pitches[1],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 1), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1),
                         w, h / 2);
    }
    else if (fmt == GST_VIDEO_FORMAT_I420 && img.num_planes >= 3) {
        rc |= copy_plane((guint8 *)p + img.offsets[0], (gint)img.pitches[0],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         w, h);
        rc |= copy_plane((guint8 *)p + img.offsets[1], (gint)img.pitches[1],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 1), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1),
                         w / 2, h / 2);
        rc |= copy_plane((guint8 *)p + img.offsets[2], (gint)img.pitches[2],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 2), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 2),
                         w / 2, h / 2);
    }
    else if ((fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_BGRx ||
              fmt == GST_VIDEO_FORMAT_BGRA || fmt == GST_VIDEO_FORMAT_RGBx) &&
             img.num_planes >= 1) {
        rc |= copy_plane((guint8 *)p + img.offsets[0], (gint)img.pitches[0],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         w * 4, h);
    }
    else {
        rc = -1;
    }
    vaUnmapBuffer(dpy, img.buf);
    vaDestroyImage(dpy, img.image_id);
    return rc;
}

static int download_frame(VADisplay dpy, VASurfaceID id, GstVideoFrame *f)
{
    if (vaSyncSurface(dpy, id) != VA_STATUS_SUCCESS)
        return -1;
    VAImage img;
    if (vaDeriveImage(dpy, id, &img) != VA_STATUS_SUCCESS)
        return -1;
    void *p = NULL;
    if (vaMapBuffer(dpy, img.buf, &p) != VA_STATUS_SUCCESS) {
        vaDestroyImage(dpy, img.image_id);
        return -1;
    }
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    int rc = 0;
    if (fmt == GST_VIDEO_FORMAT_NV12 && img.num_planes >= 2) {
        rc |= copy_plane(GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         (guint8 *)p + img.offsets[0], (gint)img.pitches[0], w, h);
        rc |= copy_plane(GST_VIDEO_FRAME_PLANE_DATA(f, 1), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1),
                         (guint8 *)p + img.offsets[1], (gint)img.pitches[1], w, h / 2);
    }
    else if ((fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_BGRx ||
              fmt == GST_VIDEO_FORMAT_BGRA || fmt == GST_VIDEO_FORMAT_RGBx) &&
             img.num_planes >= 1) {
        rc |= copy_plane(GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         (guint8 *)p + img.offsets[0], (gint)img.pitches[0], w * 4, h);
    }
    else {
        rc = -1;
    }
    vaUnmapBuffer(dpy, img.buf);
    vaDestroyImage(dpy, img.image_id);
    return rc;
}

gboolean gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd)
{
    (void)interpolation;
    (void)allow_odd;
    if (!in || !out)
        return FALSE;
    if (flip != 0 && flip != 4 && flip != 6)
        return FALSE; /* odd flips stay on host */
    int in_cc = fourcc_of(GST_VIDEO_FRAME_FORMAT(in));
    int out_cc = fourcc_of(GST_VIDEO_FRAME_FORMAT(out));
    if (!in_cc || !out_cc)
        return FALSE;
    if (!gst_nv_vpp_available())
        return FALSE;

    pthread_mutex_lock(&g_vpp.lock);
    VADisplay dpy = g_vpp.dpy;
    VAConfigID cfg = g_vpp.config;
    gint iw = (gint)GST_VIDEO_FRAME_WIDTH(in);
    gint ih = (gint)GST_VIDEO_FRAME_HEIGHT(in);
    gint ow = (gint)GST_VIDEO_FRAME_WIDTH(out);
    gint oh = (gint)GST_VIDEO_FRAME_HEIGHT(out);
    VASurfaceID src = make_surface(dpy, in_cc, iw, ih);
    VASurfaceID dst = make_surface(dpy, out_cc, ow, oh);
    if (src == VA_INVALID_ID || dst == VA_INVALID_ID) {
        if (src != VA_INVALID_ID)
            vaDestroySurfaces(dpy, &src, 1);
        if (dst != VA_INVALID_ID)
            vaDestroySurfaces(dpy, &dst, 1);
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }
    if (upload_frame(dpy, src, in) != 0) {
        vaDestroySurfaces(dpy, &src, 1);
        vaDestroySurfaces(dpy, &dst, 1);
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }

    VAContextID ctx = 0;
    if (vaCreateContext(dpy, cfg, ow, oh, VA_PROGRESSIVE, &dst, 1, &ctx) != VA_STATUS_SUCCESS) {
        vaDestroySurfaces(dpy, &src, 1);
        vaDestroySurfaces(dpy, &dst, 1);
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }

    VARectangle sreg = {0, 0, (unsigned short)iw, (unsigned short)ih};
    VARectangle dreg = {0, 0, (unsigned short)ow, (unsigned short)oh};
    if (src_crop && src_crop->set) {
        sreg.x = (short)src_crop->left;
        sreg.y = (short)src_crop->top;
        sreg.width = (unsigned short)src_crop->width;
        sreg.height = (unsigned short)src_crop->height;
    }
    if (dst_crop && dst_crop->set) {
        dreg.x = (short)dst_crop->left;
        dreg.y = (short)dst_crop->top;
        dreg.width = (unsigned short)dst_crop->width;
        dreg.height = (unsigned short)dst_crop->height;
    }

    VAProcPipelineParameterBuffer param;
    memset(&param, 0, sizeof param);
    param.surface = src;
    param.surface_region = &sreg;
    param.output_region = &dreg;
    param.output_background_color = 0xff000000;
    if (flip == 4)
        param.mirror_state = VA_MIRROR_HORIZONTAL;
    else if (flip == 6)
        param.mirror_state = VA_MIRROR_VERTICAL;

    VABufferID pbuf = VA_INVALID_ID;
    int ok = 0;
    if (vaCreateBuffer(dpy, ctx, VAProcPipelineParameterBufferType, sizeof param, 1, &param,
                       &pbuf) == VA_STATUS_SUCCESS &&
        vaBeginPicture(dpy, ctx, dst) == VA_STATUS_SUCCESS) {
        if (vaRenderPicture(dpy, ctx, &pbuf, 1) == VA_STATUS_SUCCESS &&
            vaEndPicture(dpy, ctx) == VA_STATUS_SUCCESS)
            ok = download_frame(dpy, dst, out) == 0;
        else
            vaEndPicture(dpy, ctx);
    }
    if (pbuf != VA_INVALID_ID)
        vaDestroyBuffer(dpy, pbuf);
    vaDestroyContext(dpy, ctx);
    vaDestroySurfaces(dpy, &src, 1);
    vaDestroySurfaces(dpy, &dst, 1);
    pthread_mutex_unlock(&g_vpp.lock);
    return ok ? TRUE : FALSE;
}
