/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Object blur for dsexample. full-frame=0 and blur-objects=1 apply an OpenCV
 * box blur to each detector rectangle. Device-only NvBufSurface allocations
 * cannot be NvBufSurfaceMap'd (map_plane rejects device_only), so those
 * frames are staged with hipMemcpy. Alpha is left unchanged. Pixels outside
 * the clipped rectangles are not read or written.
 */
#include "dsexample_blur.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <gst/video/video.h>

#include <dlfcn.h>
#include <math.h>
#include <string.h>

#if defined(DSEXAMPLE_HAVE_OPENCV)
#include <opencv2/imgproc.hpp>
#endif

enum { HIP_H2D = 1, HIP_D2H = 2 };

typedef struct {
    guint8 *base;
    int width;
    int height;
    int stride;
    guint8 *owned;
    NvBufSurface *surf;
    int surf_index;
    gboolean mapped_surf;
    gboolean mapped_frame;
    GstVideoFrame frame;
} RgbaView;

static int (*hip_memcpy)(void *, const void *, size_t, int);
static int (*hip_set_device)(int);

static void hip_resolve(void)
{
    static int once;
    if (once)
        return;
    once = 1;
    const char *env = getenv("HIP_LIB");
    void *lib = NULL;
    if (env && env[0])
        lib = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
    if (!lib)
        lib = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
    if (!lib)
        lib = dlopen("/opt/rocm/lib/libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
    if (!lib)
        return;
    hip_memcpy = (int (*)(void *, const void *, size_t, int))dlsym(lib, "hipMemcpy");
    hip_set_device = (int (*)(int))dlsym(lib, "hipSetDevice");
}

static void view_clear(RgbaView *v)
{
    memset(v, 0, sizeof *v);
    v->surf_index = -1;
}

static gboolean view_close(RgbaView *v, gboolean dirty)
{
    gboolean ok = TRUE;
    if (v->owned && dirty && v->surf && v->base) {
        NvBufSurfaceParams *sp = &v->surf->surfaceList[v->surf_index];
        size_t bytes = (size_t)v->stride * (size_t)v->height;
        hip_resolve();
        if (!hip_memcpy || !sp->dataPtr || hip_memcpy(sp->dataPtr, v->owned, bytes, HIP_H2D) != 0)
            ok = FALSE;
    }
    if (v->mapped_surf && NvBufSurfaceUnMap(v->surf, v->surf_index, -1) != 0)
        ok = FALSE;
    if (v->mapped_frame)
        gst_video_frame_unmap(&v->frame);
    g_free(v->owned);
    v->owned = NULL;
    v->base = NULL;
    return ok;
}

static gboolean view_open_device(NvBufSurface *s, int index, RgbaView *v)
{
    NvBufSurfaceParams *sp = &s->surfaceList[index];
    uint32_t pitch = sp->planeParams.num_planes ? sp->planeParams.pitch[0] : sp->pitch;
    if (sp->colorFormat != NVBUF_COLOR_FORMAT_RGBA || sp->planeParams.num_planes > 1 ||
        sp->width == 0 || sp->height == 0 || sp->width > 8192 || sp->height > 8192 ||
        pitch < sp->width * 4 || !sp->dataPtr)
        return FALSE;
    size_t bytes = (size_t)pitch * (size_t)sp->height;
    if (sp->dataSize && bytes > sp->dataSize)
        return FALSE;
    hip_resolve();
    if (!hip_memcpy)
        return FALSE;
    if (hip_set_device && hip_set_device((int)s->gpuId) != 0)
        return FALSE;
    guint8 *host = (guint8 *)g_malloc(bytes);
    if (!host)
        return FALSE;
    if (hip_memcpy(host, sp->dataPtr, bytes, HIP_D2H) != 0) {
        g_free(host);
        return FALSE;
    }
    v->base = host;
    v->owned = host;
    v->width = (int)sp->width;
    v->height = (int)sp->height;
    v->stride = (int)pitch;
    v->surf = s;
    v->surf_index = index;
    return TRUE;
}

static gboolean view_open_mapped(NvBufSurface *s, int index, RgbaView *v)
{
    NvBufSurfaceParams *sp = &s->surfaceList[index];
    uint32_t pitch;
    if (sp->colorFormat != NVBUF_COLOR_FORMAT_RGBA || sp->width == 0 || sp->height == 0)
        return FALSE;
    if (NvBufSurfaceMap(s, index, 0, NVBUF_MAP_READ_WRITE) != 0)
        return FALSE;
    if (NvBufSurfaceSyncForCpu(s, index, 0) != 0) {
        NvBufSurfaceUnMap(s, index, 0);
        return FALSE;
    }
    pitch = sp->planeParams.num_planes ? sp->planeParams.pitch[0] : sp->pitch;
    if (!sp->mappedAddr.addr[0] || pitch < sp->width * 4) {
        NvBufSurfaceUnMap(s, index, 0);
        return FALSE;
    }
    v->base = (guint8 *)sp->mappedAddr.addr[0];
    v->width = (int)sp->width;
    v->height = (int)sp->height;
    v->stride = (int)pitch;
    v->surf = s;
    v->surf_index = index;
    v->mapped_surf = TRUE;
    return TRUE;
}

static gboolean view_open_raw(GstBuffer *buf, GstCaps *caps, gboolean writable, RgbaView *v)
{
    GstVideoInfo info;
    GstMapFlags flags = writable ? (GstMapFlags)GST_MAP_READWRITE : (GstMapFlags)GST_MAP_READ;
    if (!caps || !gst_video_info_from_caps(&info, caps))
        return FALSE;
    if (GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_RGBA)
        return FALSE;
    if (!gst_video_frame_map(&v->frame, &info, buf, flags))
        return FALSE;
    v->base = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&v->frame, 0);
    v->stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&v->frame, 0);
    v->width = (int)GST_VIDEO_FRAME_WIDTH(&v->frame);
    v->height = (int)GST_VIDEO_FRAME_HEIGHT(&v->frame);
    v->mapped_frame = TRUE;
    if (!v->base || v->width <= 0 || v->height <= 0 || v->stride < v->width * 4) {
        view_close(v, FALSE);
        view_clear(v);
        return FALSE;
    }
    return TRUE;
}

static NvBufSurface *buffer_surface(GstBuffer *buf)
{
    return (NvBufSurface *)gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                     g_quark_from_static_string("nvbufsurface"));
}

static gboolean view_open(GstBuffer *buf, GstCaps *caps, int index, gboolean writable, RgbaView *v)
{
    NvBufSurface *s;
    view_clear(v);
    s = buffer_surface(buf);
    if (s && s->surfaceList && index >= 0 && (uint32_t)index < s->batchSize) {
        if (s->memType == NVBUF_MEM_CUDA_DEVICE)
            return view_open_device(s, index, v);
        if (view_open_mapped(s, index, v))
            return TRUE;
        view_clear(v);
    }
    return view_open_raw(buf, caps, writable, v);
}

static gboolean copy_packed(const RgbaView *v, guint8 **data, int *width, int *height)
{
    int y;
    guint8 *dst;
    gsize n;
    if (v->width <= 0 || v->height <= 0)
        return FALSE;
    n = (gsize)v->width * (gsize)v->height * 4;
    dst = (guint8 *)g_malloc(n);
    if (!dst)
        return FALSE;
    for (y = 0; y < v->height; y++)
        memcpy(dst + (gsize)y * (gsize)v->width * 4, v->base + (gsize)y * (gsize)v->stride,
               (size_t)v->width * 4);
    *data = dst;
    *width = v->width;
    *height = v->height;
    return TRUE;
}

#if defined(DSEXAMPLE_HAVE_OPENCV)
static void blur_roi(guint8 *base, int width, int height, int stride, int x0, int y0, int x1,
                     int y1)
{
    int rw = x1 - x0;
    int rh = y1 - y0;
    if (rw < 2 || rh < 2)
        return;
    cv::Mat full(height, width, CV_8UC4, base, (size_t)stride);
    cv::Rect roi(x0, y0, rw, rh);
    cv::Mat view = full(roi);
    cv::Mat rgb, blurred;
    cv::cvtColor(view, rgb, cv::COLOR_RGBA2RGB);
    cv::blur(rgb, blurred, cv::Size(15, 15));
    for (int row = 0; row < rh; row++) {
        guint8 *dst = view.ptr<guint8>(row);
        const guint8 *src = blurred.ptr<guint8>(row);
        for (int col = 0; col < rw; col++) {
            dst[col * 4 + 0] = src[col * 3 + 0];
            dst[col * 4 + 1] = src[col * 3 + 1];
            dst[col * 4 + 2] = src[col * 3 + 2];
        }
    }
}
#endif

#if defined(DSEXAMPLE_HAVE_OPENCV)
static gboolean clip_rect(float left, float top, float width, float height, int lim_w, int lim_h,
                          int *x0, int *y0, int *x1, int *y1)
{
    float r, b;
    if (!isfinite(left) || !isfinite(top) || !isfinite(width) || !isfinite(height) ||
        width <= 0.f || height <= 0.f)
        return FALSE;
    r = left + width;
    b = top + height;
    *x0 = (int)floorf(left);
    *y0 = (int)floorf(top);
    *x1 = (int)ceilf(r);
    *y1 = (int)ceilf(b);
    if (*x0 < 0)
        *x0 = 0;
    if (*y0 < 0)
        *y0 = 0;
    if (*x1 > lim_w)
        *x1 = lim_w;
    if (*y1 > lim_h)
        *y1 = lim_h;
    return *x1 > *x0 && *y1 > *y0;
}
#endif

extern "C" gboolean dsexample_opencv_enabled(void)
{
#if defined(DSEXAMPLE_HAVE_OPENCV)
    return TRUE;
#else
    return FALSE;
#endif
}

extern "C" gboolean dsexample_copy_rgba(GstBuffer *buf, GstCaps *caps, int batch_index,
                                        guint8 **data, int *width, int *height)
{
    RgbaView v;
    gboolean ok;
    if (!buf || !data || !width || !height)
        return FALSE;
    *data = NULL;
    if (!view_open(buf, caps, batch_index, FALSE, &v))
        return FALSE;
    ok = copy_packed(&v, data, width, height);
    if (!view_close(&v, FALSE)) {
        g_free(*data);
        *data = NULL;
        return FALSE;
    }
    return ok;
}

extern "C" gboolean dsexample_blur_buffer(GstBuffer *buf, GstCaps *caps)
{
#if !defined(DSEXAMPLE_HAVE_OPENCV)
    (void)buf;
    (void)caps;
    return FALSE;
#else
    NvDsBatchMeta *batch;
    NvDsMetaList *fl;
    gboolean any = FALSE;
    gboolean opened = FALSE;
    int current = -1;
    RgbaView v;
    if (!buf)
        return FALSE;
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return TRUE;
    view_clear(&v);
    for (fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        NvDsMetaList *ol;
        int index;
        if (!frame)
            continue;
        index = frame->batch_id > 0 ? (int)frame->batch_id : 0;
        if (!opened || index != current) {
            if (opened && !view_close(&v, TRUE))
                return FALSE;
            view_clear(&v);
            opened = FALSE;
            if (!view_open(buf, caps, index, TRUE, &v))
                return FALSE;
            opened = TRUE;
            current = index;
        }
        for (ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            int x0, y0, x1, y1;
            if (!obj)
                continue;
            any = TRUE;
            if (!clip_rect(obj->rect_params.left, obj->rect_params.top, obj->rect_params.width,
                           obj->rect_params.height, v.width, v.height, &x0, &y0, &x1, &y1))
                continue;
            try {
                blur_roi(v.base, v.width, v.height, v.stride, x0, y0, x1, y1);
            }
            catch (const cv::Exception &) {
                view_close(&v, FALSE);
                return FALSE;
            }
        }
    }
    if (!any) {
        if (opened)
            view_close(&v, FALSE);
        return TRUE;
    }
    return opened && view_close(&v, TRUE);
#endif
}
