/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP nvvideoconvert. SKIP when no HIP device.
 * Contract: RGBA↔RGBA, NV12→RGBA, RGBA→NV12, NV12↔NV12, I420→RGBA,
 * BGRx/RGB/BGR/GRAY8 packed, RGBA→I420, I420↔NV12, I420→I420
 * vs host gst_nv_convert_frame (not a kernel mirror).
 * GRAY8→RGBA replicates Y to R=G=B (convert.c sample_rgb), not BT.601 YUV.
 * RGBA→I420 uses host rgb_to_yuv BT.601 limited integers.
 * I420↔NV12 is planar Y copy + UV pack/unpack (host match on UV=128 gray).
 * UYVY (8-bit 4:2:2, bytes U Y0 V Y1) ↔ NV12 and ↔ RGBA matches host
 * gst_nv_convert_frame. Pre-change UYVY samples as RGB 0.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>

#include "convert.h"
#include "nvbufsurface.h"

#ifdef MAINSTREAM_TEST_VA_LIFECYCLE
#include <va/va.h>
#define GST_USE_UNSTABLE_API
#include <gst/va/gstva.h>

static guint va_configs_created, va_configs_destroyed;
static guint va_contexts_created, va_contexts_destroyed;
static guint va_buffers_created, va_buffers_destroyed;
static gboolean fail_va_context, fail_va_buffer, fail_va_render;
static gboolean fail_va_sync;
VAStatus __real_vaSyncSurface(VADisplay, VASurfaceID);
VAStatus __wrap_vaSyncSurface(VADisplay display, VASurfaceID surface)
{
    if (fail_va_sync) {
        fail_va_sync = FALSE;
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    return __real_vaSyncSurface(display, surface);
}

VAStatus __real_vaCreateConfig(VADisplay, VAProfile, VAEntrypoint, VAConfigAttrib *, int,
                               VAConfigID *);
VAStatus __real_vaDestroyConfig(VADisplay, VAConfigID);
VAStatus __real_vaCreateContext(VADisplay, VAConfigID, int, int, int, VASurfaceID *, int,
                                VAContextID *);
VAStatus __real_vaDestroyContext(VADisplay, VAContextID);
VAStatus __real_vaCreateBuffer(VADisplay, VAContextID, VABufferType, unsigned int, unsigned int,
                               void *, VABufferID *);
VAStatus __real_vaDestroyBuffer(VADisplay, VABufferID);
VAStatus __real_vaRenderPicture(VADisplay, VAContextID, VABufferID *, int);

VAStatus __wrap_vaCreateConfig(VADisplay dpy, VAProfile profile, VAEntrypoint entrypoint,
                               VAConfigAttrib *attribs, int n, VAConfigID *config)
{
    VAStatus status = __real_vaCreateConfig(dpy, profile, entrypoint, attribs, n, config);
    if (status == VA_STATUS_SUCCESS)
        __atomic_fetch_add(&va_configs_created, 1, __ATOMIC_RELAXED);
    return status;
}

VAStatus __wrap_vaDestroyConfig(VADisplay dpy, VAConfigID config)
{
    VAStatus status = __real_vaDestroyConfig(dpy, config);
    if (status == VA_STATUS_SUCCESS)
        __atomic_fetch_add(&va_configs_destroyed, 1, __ATOMIC_RELAXED);
    return status;
}

VAStatus __wrap_vaCreateContext(VADisplay dpy, VAConfigID config, int width, int height, int flags,
                                VASurfaceID *targets, int n, VAContextID *context)
{
    if (fail_va_context) {
        fail_va_context = FALSE;
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    VAStatus status =
        __real_vaCreateContext(dpy, config, width, height, flags, targets, n, context);
    if (status == VA_STATUS_SUCCESS)
        __atomic_fetch_add(&va_contexts_created, 1, __ATOMIC_RELAXED);
    return status;
}

VAStatus __wrap_vaDestroyContext(VADisplay dpy, VAContextID context)
{
    VAStatus status = __real_vaDestroyContext(dpy, context);
    if (status == VA_STATUS_SUCCESS)
        __atomic_fetch_add(&va_contexts_destroyed, 1, __ATOMIC_RELAXED);
    return status;
}

VAStatus __wrap_vaCreateBuffer(VADisplay dpy, VAContextID context, VABufferType type,
                               unsigned int size, unsigned int n, void *data, VABufferID *buffer)
{
    if (fail_va_buffer && type == VAProcPipelineParameterBufferType) {
        fail_va_buffer = FALSE;
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    VAStatus status = __real_vaCreateBuffer(dpy, context, type, size, n, data, buffer);
    if (status == VA_STATUS_SUCCESS)
        __atomic_fetch_add(&va_buffers_created, 1, __ATOMIC_RELAXED);
    return status;
}

VAStatus __wrap_vaDestroyBuffer(VADisplay dpy, VABufferID buffer)
{
    VAStatus status = __real_vaDestroyBuffer(dpy, buffer);
    if (status == VA_STATUS_SUCCESS)
        __atomic_fetch_add(&va_buffers_destroyed, 1, __ATOMIC_RELAXED);
    return status;
}

VAStatus __wrap_vaRenderPicture(VADisplay dpy, VAContextID context, VABufferID *buffers, int n)
{
    if (fail_va_render) {
        fail_va_render = FALSE;
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    return __real_vaRenderPicture(dpy, context, buffers, n);
}
#endif

#ifdef __HIP_PLATFORM_AMD__
#include <hip/hip_runtime_api.h>
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int hip_n(void)
{
#ifdef __HIP_PLATFORM_AMD__
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n;
#else
    return gst_nv_hip_available() ? 1 : 0;
#endif
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static GstBuffer *make_rgba(int w, int h, guint8 r, guint8 g, guint8 b)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                guint8 *px = p + y * stride + x * 4;
                px[0] = r;
                px[1] = g;
                px[2] = b;
                px[3] = 255;
            }
        gst_video_frame_unmap(&f);
    }
    return buf;
}

/* Spatial RGBA so flip/rotate is observable (not a kernel-coordinate mirror). */
static GstBuffer *make_rgba_xy(int w, int h)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                guint8 *px = p + y * stride + x * 4;
                px[0] = (guint8)(x * 16 + 8);
                px[1] = (guint8)(y * 8 + 4);
                px[2] = 40;
                px[3] = 255;
            }
        gst_video_frame_unmap(&f);
    }
    return buf;
}

static GstBuffer *make_nv12_xy(int w, int h)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *Y = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        guint8 *UV = GST_VIDEO_FRAME_PLANE_DATA(&f, 1);
        gint yp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        gint uvp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 1);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                Y[y * yp + x] = (guint8)(16 + x + y);
        for (int y = 0; y < h / 2; y++)
            for (int x = 0; x < w; x += 2) {
                UV[y * uvp + x] = 128;
                UV[y * uvp + x + 1] = 128;
            }
        gst_video_frame_unmap(&f);
    }
    return buf;
}

static GstBuffer *make_i420_solid(int w, int h, guint8 Yv, guint8 Uv, guint8 Vv)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_I420, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        guint8 *up = GST_VIDEO_FRAME_PLANE_DATA(&f, 1);
        guint8 *vp = GST_VIDEO_FRAME_PLANE_DATA(&f, 2);
        gint ypitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        gint upitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 1);
        gint vpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 2);
        for (int y = 0; y < h; y++)
            memset(yp + y * ypitch, Yv, (size_t)w);
        for (int y = 0; y < h / 2; y++) {
            memset(up + y * upitch, Uv, (size_t)(w / 2));
            memset(vp + y * vpitch, Vv, (size_t)(w / 2));
        }
        gst_video_frame_unmap(&f);
    }
    return buf;
}

static GstBuffer *make_i420_xy(int w, int h)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_I420, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        guint8 *up = GST_VIDEO_FRAME_PLANE_DATA(&f, 1);
        guint8 *vp = GST_VIDEO_FRAME_PLANE_DATA(&f, 2);
        gint ypitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        gint upitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 1);
        gint vpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 2);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                yp[y * ypitch + x] = (guint8)(16 + x + y);
        for (int y = 0; y < h / 2; y++) {
            memset(up + y * upitch, 128, (size_t)(w / 2));
            memset(vp + y * vpitch, 128, (size_t)(w / 2));
        }
        gst_video_frame_unmap(&f);
    }
    return buf;
}

static int dest_swaps(int flip)
{
    return flip == 1 || flip == 3 || flip == 5 || flip == 7;
}

static int rgba_planes_eq(const GstVideoFrame *a, const GstVideoFrame *b, const char *tag)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(a);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(a);
    if (w != (int)GST_VIDEO_FRAME_WIDTH(b) || h != (int)GST_VIDEO_FRAME_HEIGHT(b)) {
        fprintf(stderr, "FAIL %s: size %dx%d vs %dx%d\n", tag, w, h, (int)GST_VIDEO_FRAME_WIDTH(b),
                (int)GST_VIDEO_FRAME_HEIGHT(b));
        return 0;
    }
    const guint8 *pa = GST_VIDEO_FRAME_PLANE_DATA(a, 0);
    const guint8 *pb = GST_VIDEO_FRAME_PLANE_DATA(b, 0);
    gint sa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 0);
    gint sb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const guint8 *ca = pa + y * sa + x * 4;
            const guint8 *cb = pb + y * sb + x * 4;
            if (ca[0] != cb[0] || ca[1] != cb[1] || ca[2] != cb[2] || ca[3] != cb[3]) {
                fprintf(stderr, "FAIL %s: (%d,%d) HIP %u %u %u %u host %u %u %u %u\n", tag, x, y,
                        ca[0], ca[1], ca[2], ca[3], cb[0], cb[1], cb[2], cb[3]);
                return 0;
            }
        }
    }
    return 1;
}

static int nv12_planes_eq(const GstVideoFrame *a, const GstVideoFrame *b, const char *tag)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(a);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(a);
    if (w != (int)GST_VIDEO_FRAME_WIDTH(b) || h != (int)GST_VIDEO_FRAME_HEIGHT(b)) {
        fprintf(stderr, "FAIL %s: size mismatch\n", tag);
        return 0;
    }
    const guint8 *ya = GST_VIDEO_FRAME_PLANE_DATA(a, 0);
    const guint8 *yb = GST_VIDEO_FRAME_PLANE_DATA(b, 0);
    const guint8 *ua = GST_VIDEO_FRAME_PLANE_DATA(a, 1);
    const guint8 *ub = GST_VIDEO_FRAME_PLANE_DATA(b, 1);
    gint ypa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 0);
    gint ypb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 0);
    gint uva = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 1);
    gint uvb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (ya[y * ypa + x] != yb[y * ypb + x]) {
                fprintf(stderr, "FAIL %s: Y(%d,%d) HIP %u host %u\n", tag, x, y, ya[y * ypa + x],
                        yb[y * ypb + x]);
                return 0;
            }
    for (int y = 0; y < h / 2; y++)
        for (int x = 0; x < w; x++)
            if (ua[y * uva + x] != ub[y * uvb + x]) {
                fprintf(stderr, "FAIL %s: UV(%d,%d) HIP %u host %u\n", tag, x, y, ua[y * uva + x],
                        ub[y * uvb + x]);
                return 0;
            }
    return 1;
}

static int i420_planes_eq(const GstVideoFrame *a, const GstVideoFrame *b, const char *tag)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(a);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(a);
    if (w != (int)GST_VIDEO_FRAME_WIDTH(b) || h != (int)GST_VIDEO_FRAME_HEIGHT(b)) {
        fprintf(stderr, "FAIL %s: size mismatch\n", tag);
        return 0;
    }
    const guint8 *ya = GST_VIDEO_FRAME_PLANE_DATA(a, 0);
    const guint8 *yb = GST_VIDEO_FRAME_PLANE_DATA(b, 0);
    const guint8 *ua = GST_VIDEO_FRAME_PLANE_DATA(a, 1);
    const guint8 *ub = GST_VIDEO_FRAME_PLANE_DATA(b, 1);
    const guint8 *va = GST_VIDEO_FRAME_PLANE_DATA(a, 2);
    const guint8 *vb = GST_VIDEO_FRAME_PLANE_DATA(b, 2);
    gint ypa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 0);
    gint ypb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 0);
    gint upa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 1);
    gint upb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 1);
    gint vpa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 2);
    gint vpb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 2);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (ya[y * ypa + x] != yb[y * ypb + x]) {
                fprintf(stderr, "FAIL %s: Y(%d,%d) HIP %u host %u\n", tag, x, y, ya[y * ypa + x],
                        yb[y * ypb + x]);
                return 0;
            }
    for (int y = 0; y < h / 2; y++)
        for (int x = 0; x < w / 2; x++) {
            if (ua[y * upa + x] != ub[y * upb + x]) {
                fprintf(stderr, "FAIL %s: U(%d,%d) HIP %u host %u\n", tag, x, y, ua[y * upa + x],
                        ub[y * upb + x]);
                return 0;
            }
            if (va[y * vpa + x] != vb[y * vpb + x]) {
                fprintf(stderr, "FAIL %s: V(%d,%d) HIP %u host %u\n", tag, x, y, va[y * vpa + x],
                        vb[y * vpb + x]);
                return 0;
            }
        }
    return 1;
}

static GstBuffer *alloc_fmt(GstVideoFormat fmt, int w, int h, GstVideoInfo *info)
{
    gst_video_info_set_format(info, fmt, w, h);
    return gst_buffer_new_allocate(NULL, info->size, NULL);
}

/* Host convert.c store_rgb layouts (contract), not HIP channel order. */
static void store_contract_rgb(GstVideoFrame *f, int x, int y, guint8 r, guint8 g, guint8 b,
                               guint8 a)
{
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    if (fmt == GST_VIDEO_FORMAT_GRAY8) {
        p[y * stride + x] = r;
        return;
    }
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

static GstBuffer *make_packed_solid(GstVideoFormat fmt, int w, int h, guint8 r, guint8 g, guint8 b)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                store_contract_rgb(&f, x, y, r, g, b, 255);
        gst_video_frame_unmap(&f);
    }
    return buf;
}

static GstBuffer *make_packed_xy(GstVideoFormat fmt, int w, int h)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                store_contract_rgb(&f, x, y, (guint8)(x * 7 + 3), (guint8)(y * 5 + 2), 40, 255);
        gst_video_frame_unmap(&f);
    }
    return buf;
}

static int packed_planes_eq(const GstVideoFrame *a, const GstVideoFrame *b, const char *tag)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(a);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(a);
    if (w != (int)GST_VIDEO_FRAME_WIDTH(b) || h != (int)GST_VIDEO_FRAME_HEIGHT(b) ||
        GST_VIDEO_FRAME_FORMAT(a) != GST_VIDEO_FRAME_FORMAT(b)) {
        fprintf(stderr, "FAIL %s: size/format mismatch\n", tag);
        return 0;
    }
    const guint8 *pa = GST_VIDEO_FRAME_PLANE_DATA(a, 0);
    const guint8 *pb = GST_VIDEO_FRAME_PLANE_DATA(b, 0);
    gint sa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 0);
    gint sb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 0);
    gint bpp = (gint)GST_VIDEO_FRAME_COMP_PSTRIDE(a, 0);
    if (bpp < 1)
        bpp = 1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const guint8 *ca = pa + y * sa + x * bpp;
            const guint8 *cb = pb + y * sb + x * bpp;
            for (int c = 0; c < bpp; c++) {
                if (ca[c] != cb[c]) {
                    fprintf(stderr, "FAIL %s: (%d,%d) c=%d HIP %u host %u\n", tag, x, y, c, ca[c],
                            cb[c]);
                    return 0;
                }
            }
        }
    }
    return 1;
}

static void check_hip_matches_host(const GstVideoFrame *in, GstVideoFormat out_fmt, int dw, int dh,
                                   const GstNvCrop *sc, const GstNvCrop *dc, int interp, int flip,
                                   const char *tag)
{
    GstVideoInfo oinfo, hinfo;
    GstBuffer *ob = alloc_fmt(out_fmt, dw, dh, &oinfo);
    GstBuffer *hb = alloc_fmt(out_fmt, dw, dh, &hinfo);
    GstVideoFrame of, hf;
    char hip_tag[96], match_tag[96];
    CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map hip packed out");
    CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map host packed out");
    snprintf(hip_tag, sizeof(hip_tag), "%s hip", tag);
    CHECK(gst_nv_convert_frame_hip(in, &of, sc, dc, interp, flip, TRUE) == TRUE, hip_tag);
    CHECK(gst_nv_convert_frame(in, &hf, sc, dc, interp, flip, TRUE) == TRUE, "packed host");
    snprintf(match_tag, sizeof(match_tag), "%s match", tag);
    CHECK(packed_planes_eq(&of, &hf, match_tag), match_tag);
    gst_video_frame_unmap(&of);
    gst_video_frame_unmap(&hf);
    gst_buffer_unref(ob);
    gst_buffer_unref(hb);
}

static void check_hip_matches_host_yuv(const GstVideoFrame *in, GstVideoFormat out_fmt, int dw,
                                       int dh, const GstNvCrop *sc, const GstNvCrop *dc, int interp,
                                       int flip, const char *tag)
{
    GstVideoInfo oinfo, hinfo;
    GstBuffer *ob = alloc_fmt(out_fmt, dw, dh, &oinfo);
    GstBuffer *hb = alloc_fmt(out_fmt, dw, dh, &hinfo);
    GstVideoFrame of, hf;
    char hip_tag[96], match_tag[96];
    CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map hip yuv out");
    CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map host yuv out");
    snprintf(hip_tag, sizeof(hip_tag), "%s hip", tag);
    CHECK(gst_nv_convert_frame_hip(in, &of, sc, dc, interp, flip, TRUE) == TRUE, hip_tag);
    CHECK(gst_nv_convert_frame(in, &hf, sc, dc, interp, flip, TRUE) == TRUE, "yuv host");
    snprintf(match_tag, sizeof(match_tag), "%s match", tag);
    if (out_fmt == GST_VIDEO_FORMAT_NV12)
        CHECK(nv12_planes_eq(&of, &hf, match_tag), match_tag);
    else
        CHECK(i420_planes_eq(&of, &hf, match_tag), match_tag);
    gst_video_frame_unmap(&of);
    gst_video_frame_unmap(&hf);
    gst_buffer_unref(ob);
    gst_buffer_unref(hb);
}

/* Same-size NV12 with no crop or flip maps every pixel to itself under both
 * nearest and bilinear sampling (nvvideoconvert copies the frame), including
 * an odd width whose last chroma pair covers a single luma column. The host
 * reference converts through RGB, so compare with the input. */
static void test_hip_nv12_identity(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    static const int sizes[][2] = {{8, 16}, {33, 18}, {1920, 1080}};
    for (guint i = 0; i < G_N_ELEMENTS(sizes); i++) {
        int w = sizes[i][0], h = sizes[i][1];
        GstVideoInfo info;
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
        GstBuffer *b = gst_buffer_new_allocate(NULL, info.size, NULL);
        GstVideoFrame f;
        CHECK(gst_video_frame_map(&f, &info, b, GST_MAP_READWRITE), "map nv12 identity input");
        for (int plane = 0; plane < 2; plane++) {
            int rows = plane ? (h + 1) / 2 : h, bytes = plane ? (w + 1) / 2 * 2 : w;
            guint8 *row = GST_VIDEO_FRAME_PLANE_DATA(&f, plane);
            for (int y = 0; y < rows; y++, row += GST_VIDEO_FRAME_PLANE_STRIDE(&f, plane))
                for (int x = 0; x < bytes; x++)
                    row[x] = (guint8)(plane * 101 + x * 7 + y * 13);
        }
        for (int interp = 0; interp <= 1; interp++) {
            GstVideoInfo oinfo;
            GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_NV12, w, h, &oinfo);
            GstVideoFrame of;
            CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map nv12 identity output");
            CHECK(gst_nv_convert_frame_hip(&f, &of, &unset, &unset, interp, 0, TRUE),
                  "nv12 identity conversion");
            gboolean same = TRUE;
            for (int plane = 0; plane < 2; plane++) {
                int rows = plane ? (h + 1) / 2 : h, bytes = plane ? (w + 1) / 2 * 2 : w;
                const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA(&f, plane);
                const guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA(&of, plane);
                int sp = GST_VIDEO_FRAME_PLANE_STRIDE(&f, plane);
                int dp = GST_VIDEO_FRAME_PLANE_STRIDE(&of, plane);
                for (int y = 0; y < rows; y++)
                    same &= memcmp(src + (size_t)y * sp, dst + (size_t)y * dp, bytes) == 0;
            }
            char tag[64];
            snprintf(tag, sizeof tag, "nv12 identity %dx%d interp=%d copies every byte", w, h,
                     interp);
            CHECK(same, tag);
            gst_video_frame_unmap(&of);
            gst_buffer_unref(ob);
        }
        gst_video_frame_unmap(&f);
        gst_buffer_unref(b);
    }
}

/* A host-memory NV12 or I420 frame with an odd width or height goes to the
 * device and back whole: its chroma planes hold ceil(w/2) x ceil(h/2) samples
 * (GStreamer's 4:2:0 layout), and a same-size conversion with no crop or flip
 * maps every sample to itself. The output starts as a sentinel that no input
 * byte takes, so a chroma row or column that never makes the trip shows. */
static void test_hip_odd_chroma_roundtrip(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    static const int sizes[][2] = {{33, 17}, {17, 33}, {33, 33}};
    static const GstVideoFormat fmts[] = {GST_VIDEO_FORMAT_NV12, GST_VIDEO_FORMAT_I420};
    for (guint fi = 0; fi < G_N_ELEMENTS(fmts); fi++) {
        for (guint i = 0; i < G_N_ELEMENTS(sizes); i++) {
            int w = sizes[i][0], h = sizes[i][1];
            int cw = (w + 1) / 2, ch = (h + 1) / 2;
            int nplanes = fmts[fi] == GST_VIDEO_FORMAT_NV12 ? 2 : 3;
            GstVideoInfo info, oinfo;
            gst_video_info_set_format(&info, fmts[fi], w, h);
            GstBuffer *b = gst_buffer_new_allocate(NULL, info.size, NULL);
            GstBuffer *ob = alloc_fmt(fmts[fi], w, h, &oinfo);
            gst_buffer_memset(ob, 0, 0xA5, oinfo.size);
            GstVideoFrame f, of;
            CHECK(gst_video_frame_map(&f, &info, b, GST_MAP_READWRITE), "map odd chroma input");
            for (int plane = 0; plane < nplanes; plane++) {
                int rows = plane ? ch : h;
                int bytes = plane ? (nplanes == 2 ? cw * 2 : cw) : w;
                guint8 *row = GST_VIDEO_FRAME_PLANE_DATA(&f, plane);
                for (int y = 0; y < rows; y++, row += GST_VIDEO_FRAME_PLANE_STRIDE(&f, plane))
                    for (int x = 0; x < bytes; x++)
                        row[x] = (guint8)(16 + (plane * 61 + x * 5 + y * 3) % 200);
            }
            CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_READWRITE), "map odd chroma output");
            char tag[96];
            snprintf(tag, sizeof tag, "%s %dx%d odd chroma conversion",
                     gst_video_format_to_string(fmts[fi]), w, h);
            CHECK(gst_nv_convert_frame_hip(&f, &of, &unset, &unset, 0, 0, TRUE), tag);
            for (int plane = 0; plane < nplanes; plane++) {
                int rows = plane ? ch : h;
                int bytes = plane ? (nplanes == 2 ? cw * 2 : cw) : w;
                const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA(&f, plane);
                const guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA(&of, plane);
                int sp = GST_VIDEO_FRAME_PLANE_STRIDE(&f, plane);
                int dp = GST_VIDEO_FRAME_PLANE_STRIDE(&of, plane);
                int bad_y = -1, bad_x = -1;
                for (int y = 0; y < rows && bad_y < 0; y++)
                    for (int x = 0; x < bytes; x++)
                        if (src[(size_t)y * sp + x] != dst[(size_t)y * dp + x]) {
                            bad_y = y;
                            bad_x = x;
                            break;
                        }
                if (bad_y >= 0)
                    fprintf(stderr, "  %s %dx%d plane %d (%d,%d): in %u out %u\n",
                            gst_video_format_to_string(fmts[fi]), w, h, plane, bad_x, bad_y,
                            src[(size_t)bad_y * sp + bad_x], dst[(size_t)bad_y * dp + bad_x]);
                snprintf(tag, sizeof tag, "%s %dx%d plane %d (%d rows x %d bytes) byte-exact",
                         gst_video_format_to_string(fmts[fi]), w, h, plane, rows, bytes);
                CHECK(bad_y < 0, tag);
            }
            gst_video_frame_unmap(&of);
            gst_video_frame_unmap(&f);
            gst_buffer_unref(ob);
            gst_buffer_unref(b);
        }
    }
}

/* Flip 1–7 vs host map_flip. 90°/diagonal dest size swaps. Nearest (interp 0). */
static void test_hip_flip_pairs(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    const int sw = 8, sh = 16;
    GstVideoInfo rgba_in, nv_in;
    gst_video_info_set_format(&rgba_in, GST_VIDEO_FORMAT_RGBA, sw, sh);
    gst_video_info_set_format(&nv_in, GST_VIDEO_FORMAT_NV12, sw, sh);
    GstBuffer *rgba_b = make_rgba_xy(sw, sh);
    GstBuffer *nv_b = make_nv12_xy(sw, sh);
    GstVideoFrame rgba_f, nv_f;
    CHECK(gst_video_frame_map(&rgba_f, &rgba_in, rgba_b, GST_MAP_READ), "map rgba xy");
    CHECK(gst_video_frame_map(&nv_f, &nv_in, nv_b, GST_MAP_READ), "map nv12 xy");

    for (int flip = 1; flip <= 7; flip++) {
        int dw = dest_swaps(flip) ? sh : sw;
        int dh = dest_swaps(flip) ? sw : sh;
        char tag[64];

        /* RGBA → RGBA */
        GstVideoInfo oinfo, hinfo;
        GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_RGBA, dw, dh, &oinfo);
        GstBuffer *hb = alloc_fmt(GST_VIDEO_FORMAT_RGBA, dw, dh, &hinfo);
        GstVideoFrame of, hf;
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map rgba hip out");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map rgba host out");
        snprintf(tag, sizeof(tag), "rgba→rgba hip flip=%d", flip);
        CHECK(gst_nv_convert_frame_hip(&rgba_f, &of, &unset, &unset, 0, flip, TRUE) == TRUE, tag);
        CHECK(gst_nv_convert_frame(&rgba_f, &hf, &unset, &unset, 0, flip, TRUE) == TRUE,
              "rgba host flip");
        snprintf(tag, sizeof(tag), "rgba→rgba match flip=%d", flip);
        CHECK(rgba_planes_eq(&of, &hf, tag), tag);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);

        /* NV12 → RGBA (at least flip 1,2,3; run 1–7) */
        ob = alloc_fmt(GST_VIDEO_FORMAT_RGBA, dw, dh, &oinfo);
        hb = alloc_fmt(GST_VIDEO_FORMAT_RGBA, dw, dh, &hinfo);
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map nv12rgba hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map nv12rgba host");
        snprintf(tag, sizeof(tag), "nv12→rgba hip flip=%d", flip);
        CHECK(gst_nv_convert_frame_hip(&nv_f, &of, &unset, &unset, 0, flip, TRUE) == TRUE, tag);
        CHECK(gst_nv_convert_frame(&nv_f, &hf, &unset, &unset, 0, flip, TRUE) == TRUE,
              "nv12rgba host");
        snprintf(tag, sizeof(tag), "nv12→rgba match flip=%d", flip);
        CHECK(rgba_planes_eq(&of, &hf, tag), tag);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);

        /* RGBA → NV12 */
        ob = alloc_fmt(GST_VIDEO_FORMAT_NV12, dw, dh, &oinfo);
        hb = alloc_fmt(GST_VIDEO_FORMAT_NV12, dw, dh, &hinfo);
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map rgbanv hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map rgbanv host");
        snprintf(tag, sizeof(tag), "rgba→nv12 hip flip=%d", flip);
        CHECK(gst_nv_convert_frame_hip(&rgba_f, &of, &unset, &unset, 0, flip, TRUE) == TRUE, tag);
        CHECK(gst_nv_convert_frame(&rgba_f, &hf, &unset, &unset, 0, flip, TRUE) == TRUE,
              "rgbanv host");
        snprintf(tag, sizeof(tag), "rgba→nv12 match flip=%d", flip);
        CHECK(nv12_planes_eq(&of, &hf, tag), tag);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);

        /* NV12 → NV12 */
        ob = alloc_fmt(GST_VIDEO_FORMAT_NV12, dw, dh, &oinfo);
        hb = alloc_fmt(GST_VIDEO_FORMAT_NV12, dw, dh, &hinfo);
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map nvnv hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map nvnv host");
        snprintf(tag, sizeof(tag), "nv12→nv12 hip flip=%d", flip);
        CHECK(gst_nv_convert_frame_hip(&nv_f, &of, &unset, &unset, 0, flip, TRUE) == TRUE, tag);
        CHECK(gst_nv_convert_frame(&nv_f, &hf, &unset, &unset, 0, flip, TRUE) == TRUE, "nvnv host");
        snprintf(tag, sizeof(tag), "nv12→nv12 match flip=%d", flip);
        CHECK(nv12_planes_eq(&of, &hf, tag), tag);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);
    }

    /* Bilinear RGBA 180° (no size swap) still matches host, not a kernel copy. */
    {
        GstVideoInfo oinfo, hinfo;
        GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_RGBA, sw, sh, &oinfo);
        GstBuffer *hb = alloc_fmt(GST_VIDEO_FORMAT_RGBA, sw, sh, &hinfo);
        GstVideoFrame of, hf;
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map bilinear hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map bilinear host");
        CHECK(gst_nv_convert_frame_hip(&rgba_f, &of, &unset, &unset, 1, 2, TRUE) == TRUE,
              "rgba bilinear flip=2 hip");
        CHECK(gst_nv_convert_frame(&rgba_f, &hf, &unset, &unset, 1, 2, TRUE) == TRUE,
              "rgba bilinear flip=2 host");
        CHECK(rgba_planes_eq(&of, &hf, "rgba bilinear flip=2 match"), "bilinear match");
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);
    }

    gst_video_frame_unmap(&rgba_f);
    gst_video_frame_unmap(&nv_f);
    gst_buffer_unref(rgba_b);
    gst_buffer_unref(nv_b);
}

/* Decoder path: I420 Y=81 U=90 V=240 → red-ish RGBA; HIP matches host. */
static void test_hip_i420_to_rgba(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    GstVideoInfo in_i, out_i, host_i;
    gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_I420, 16, 16);
    gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_RGBA, 16, 16);
    gst_video_info_set_format(&host_i, GST_VIDEO_FORMAT_RGBA, 16, 16);
    GstBuffer *inb = make_i420_solid(16, 16, 81, 90, 240);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
    GstBuffer *hostb = gst_buffer_new_allocate(NULL, host_i.size, NULL);
    GstVideoFrame inf, outf, hostf;
    CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map i420");
    CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map i420 rgba hip");
    CHECK(gst_video_frame_map(&hostf, &host_i, hostb, GST_MAP_WRITE), "map i420 rgba host");
    CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
          "i420→rgba hip");
    CHECK(gst_nv_convert_frame(&inf, &hostf, &unset, &unset, 0, 0, TRUE) == TRUE, "i420→rgba host");
    guint8 *rd = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
    CHECK(rd[0] > rd[1] && rd[0] > rd[2], "I420 red-ish (R max)");
    CHECK(rgba_planes_eq(&outf, &hostf, "i420→rgba solid match"), "i420 match host");
    gst_video_frame_unmap(&outf);
    gst_video_frame_unmap(&hostf);
    gst_buffer_unref(outb);
    gst_buffer_unref(hostb);

    /* Crop/scale I420→RGBA nearest vs host. */
    GstVideoInfo s32, d16, d16h;
    gst_video_info_set_format(&s32, GST_VIDEO_FORMAT_I420, 32, 32);
    gst_video_info_set_format(&d16, GST_VIDEO_FORMAT_RGBA, 16, 16);
    gst_video_info_set_format(&d16h, GST_VIDEO_FORMAT_RGBA, 16, 16);
    GstBuffer *s32b = make_i420_xy(32, 32);
    GstBuffer *d16b = gst_buffer_new_allocate(NULL, d16.size, NULL);
    GstBuffer *d16hb = gst_buffer_new_allocate(NULL, d16h.size, NULL);
    GstVideoFrame s32f, d16f, d16hf;
    CHECK(gst_video_frame_map(&s32f, &s32, s32b, GST_MAP_READ), "map i420 xy");
    CHECK(gst_video_frame_map(&d16f, &d16, d16b, GST_MAP_WRITE), "map i420 scale hip");
    CHECK(gst_video_frame_map(&d16hf, &d16h, d16hb, GST_MAP_WRITE), "map i420 scale host");
    GstNvCrop crop = {8, 8, 16, 16, TRUE};
    CHECK(gst_nv_convert_frame_hip(&s32f, &d16f, &crop, &unset, 0, 0, TRUE) == TRUE,
          "i420 crop/scale hip");
    CHECK(gst_nv_convert_frame(&s32f, &d16hf, &crop, &unset, 0, 0, TRUE) == TRUE,
          "i420 crop/scale host");
    CHECK(rgba_planes_eq(&d16f, &d16hf, "i420 crop/scale match"), "i420 crop match");
    gst_video_frame_unmap(&s32f);
    gst_video_frame_unmap(&d16f);
    gst_video_frame_unmap(&d16hf);
    gst_buffer_unref(s32b);
    gst_buffer_unref(d16b);
    gst_buffer_unref(d16hb);

    gst_video_frame_unmap(&inf);
    gst_buffer_unref(inb);
}

/* Packed v1 formats: HIP TRUE and pixel-match host gst_nv_convert_frame. */
static void test_hip_packed_rgb(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    const int sw = 16, sh = 16, dw = 8, dh = 8;

    /* GRAY8 Y replicated to RGB, not BT.601 (Y=81 U=128 V=128 → ~76). */
    {
        GstVideoInfo in_i, out_i, host_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_GRAY8, 8, 8);
        gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_RGBA, 8, 8);
        gst_video_info_set_format(&host_i, GST_VIDEO_FORMAT_RGBA, 8, 8);
        GstBuffer *inb = make_packed_solid(GST_VIDEO_FORMAT_GRAY8, 8, 8, 81, 0, 0);
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
        GstBuffer *hostb = gst_buffer_new_allocate(NULL, host_i.size, NULL);
        GstVideoFrame inf, outf, hostf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map gray8");
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map gray8 rgba hip");
        CHECK(gst_video_frame_map(&hostf, &host_i, hostb, GST_MAP_WRITE), "map gray8 rgba host");
        CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "GRAY8→RGBA hip");
        CHECK(gst_nv_convert_frame(&inf, &hostf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "GRAY8→RGBA host");
        guint8 *rd = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
        CHECK(rd[0] == 81 && rd[1] == 81 && rd[2] == 81 && rd[3] == 255,
              "GRAY8 Y replicated (not BT.601)");
        CHECK(packed_planes_eq(&outf, &hostf, "GRAY8→RGBA solid match"), "gray8 match");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&outf);
        gst_video_frame_unmap(&hostf);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
        gst_buffer_unref(hostb);
    }

    /* BGRx red (B,G,R,x = 0,0,255,255) → RGBA R=255. */
    {
        GstVideoInfo in_i, out_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_BGRx, 8, 8);
        gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_RGBA, 8, 8);
        GstBuffer *inb = make_packed_solid(GST_VIDEO_FORMAT_BGRx, 8, 8, 255, 0, 0);
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
        GstVideoFrame inf, outf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map bgrx red");
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map bgrx rgba");
        CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "BGRx→RGBA hip");
        guint8 *rd = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
        CHECK(rd[0] == 255 && rd[1] == 0 && rd[2] == 0 && rd[3] == 255, "BGRx red → RGBA");
        check_hip_matches_host(&inf, GST_VIDEO_FORMAT_RGBA, 8, 8, &unset, &unset, 0, 0,
                               "BGRx→RGBA solid");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&outf);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
    }

    /* RGBA red → BGRx (B,G,R,x). */
    {
        GstVideoInfo in_i, out_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_RGBA, 8, 8);
        gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_BGRx, 8, 8);
        GstBuffer *inb = make_packed_solid(GST_VIDEO_FORMAT_RGBA, 8, 8, 255, 0, 0);
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
        GstVideoFrame inf, outf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map rgba red");
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map rgba bgrx");
        CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "RGBA→BGRx hip");
        guint8 *rd = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
        CHECK(rd[0] == 0 && rd[1] == 0 && rd[2] == 255 && rd[3] == 255, "RGBA red → BGRx");
        check_hip_matches_host(&inf, GST_VIDEO_FORMAT_BGRx, 8, 8, &unset, &unset, 0, 0,
                               "RGBA→BGRx solid");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&outf);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
    }

    /* RGB / BGR packed 24-bit red → RGBA. */
    {
        GstVideoInfo rgb_i, bgr_i;
        gst_video_info_set_format(&rgb_i, GST_VIDEO_FORMAT_RGB, 8, 8);
        gst_video_info_set_format(&bgr_i, GST_VIDEO_FORMAT_BGR, 8, 8);
        GstBuffer *rgbb = make_packed_solid(GST_VIDEO_FORMAT_RGB, 8, 8, 255, 0, 0);
        GstBuffer *bgrb = make_packed_solid(GST_VIDEO_FORMAT_BGR, 8, 8, 255, 0, 0);
        GstVideoFrame rgbf, bgrf;
        CHECK(gst_video_frame_map(&rgbf, &rgb_i, rgbb, GST_MAP_READ), "map rgb red");
        CHECK(gst_video_frame_map(&bgrf, &bgr_i, bgrb, GST_MAP_READ), "map bgr red");
        GstVideoInfo out_i;
        GstBuffer *outb = alloc_fmt(GST_VIDEO_FORMAT_RGBA, 8, 8, &out_i);
        GstVideoFrame outf;
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map rgb rgba");
        CHECK(gst_nv_convert_frame_hip(&rgbf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "RGB→RGBA hip");
        guint8 *rd = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
        CHECK(rd[0] == 255 && rd[1] == 0 && rd[2] == 0, "RGB red → RGBA");
        gst_video_frame_unmap(&outf);
        gst_buffer_unref(outb);
        outb = alloc_fmt(GST_VIDEO_FORMAT_RGBA, 8, 8, &out_i);
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map bgr rgba");
        CHECK(gst_nv_convert_frame_hip(&bgrf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "BGR→RGBA hip");
        rd = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
        CHECK(rd[0] == 255 && rd[1] == 0 && rd[2] == 0, "BGR red → RGBA");
        gst_video_frame_unmap(&outf);
        gst_buffer_unref(outb);
        check_hip_matches_host(&rgbf, GST_VIDEO_FORMAT_RGBA, 8, 8, &unset, &unset, 0, 0,
                               "RGB→RGBA solid");
        check_hip_matches_host(&bgrf, GST_VIDEO_FORMAT_RGBA, 8, 8, &unset, &unset, 0, 0,
                               "BGR→RGBA solid");
        gst_video_frame_unmap(&rgbf);
        gst_video_frame_unmap(&bgrf);
        gst_buffer_unref(rgbb);
        gst_buffer_unref(bgrb);
    }

    /* Spatial nearest scale vs host (not a kernel coordinate mirror). */
    {
        GstVideoInfo bgrx_i, rgb_i, bgr_i, gray_i;
        gst_video_info_set_format(&bgrx_i, GST_VIDEO_FORMAT_BGRx, sw, sh);
        gst_video_info_set_format(&rgb_i, GST_VIDEO_FORMAT_RGB, sw, sh);
        gst_video_info_set_format(&bgr_i, GST_VIDEO_FORMAT_BGR, sw, sh);
        gst_video_info_set_format(&gray_i, GST_VIDEO_FORMAT_GRAY8, sw, sh);
        GstBuffer *bgrxb = make_packed_xy(GST_VIDEO_FORMAT_BGRx, sw, sh);
        GstBuffer *rgbb = make_packed_xy(GST_VIDEO_FORMAT_RGB, sw, sh);
        GstBuffer *bgrb = make_packed_xy(GST_VIDEO_FORMAT_BGR, sw, sh);
        GstBuffer *grayb = make_packed_xy(GST_VIDEO_FORMAT_GRAY8, sw, sh);
        GstVideoFrame bgrxf, rgbf, bgrf, grayf;
        CHECK(gst_video_frame_map(&bgrxf, &bgrx_i, bgrxb, GST_MAP_READ), "map bgrx xy");
        CHECK(gst_video_frame_map(&rgbf, &rgb_i, rgbb, GST_MAP_READ), "map rgb xy");
        CHECK(gst_video_frame_map(&bgrf, &bgr_i, bgrb, GST_MAP_READ), "map bgr xy");
        CHECK(gst_video_frame_map(&grayf, &gray_i, grayb, GST_MAP_READ), "map gray xy");
        check_hip_matches_host(&bgrxf, GST_VIDEO_FORMAT_RGBA, dw, dh, &unset, &unset, 0, 0,
                               "BGRx→RGBA scale");
        check_hip_matches_host(&bgrxf, GST_VIDEO_FORMAT_BGRx, dw, dh, &unset, &unset, 0, 0,
                               "BGRx→BGRx scale");
        check_hip_matches_host(&rgbf, GST_VIDEO_FORMAT_RGBA, dw, dh, &unset, &unset, 0, 0,
                               "RGB→RGBA scale");
        check_hip_matches_host(&rgbf, GST_VIDEO_FORMAT_RGB, dw, dh, &unset, &unset, 0, 0,
                               "RGB→RGB scale");
        check_hip_matches_host(&bgrf, GST_VIDEO_FORMAT_RGBA, dw, dh, &unset, &unset, 0, 0,
                               "BGR→RGBA scale");
        check_hip_matches_host(&grayf, GST_VIDEO_FORMAT_RGBA, dw, dh, &unset, &unset, 0, 0,
                               "GRAY8→RGBA scale");
        check_hip_matches_host(&grayf, GST_VIDEO_FORMAT_GRAY8, dw, dh, &unset, &unset, 0, 0,
                               "GRAY8→GRAY8 scale");
        /* Bilinear packed → RGBA still matches host lerp, not a kernel copy. */
        check_hip_matches_host(&rgbf, GST_VIDEO_FORMAT_RGBA, dw, dh, &unset, &unset, 1, 0,
                               "RGB→RGBA bilinear");
        check_hip_matches_host(&bgrxf, GST_VIDEO_FORMAT_RGBA, dw, dh, &unset, &unset, 1, 0,
                               "BGRx→RGBA bilinear");
        /* Flip 180 uses existing dest-coord map_flip. */
        check_hip_matches_host(&bgrxf, GST_VIDEO_FORMAT_RGBA, sw, sh, &unset, &unset, 0, 2,
                               "BGRx→RGBA flip=2");
        gst_video_frame_unmap(&bgrxf);
        gst_video_frame_unmap(&rgbf);
        gst_video_frame_unmap(&bgrf);
        gst_video_frame_unmap(&grayf);
        gst_buffer_unref(bgrxb);
        gst_buffer_unref(rgbb);
        gst_buffer_unref(bgrb);
        gst_buffer_unref(grayb);
    }

    /* GRAY8 crop/scale nearest vs host. */
    {
        GstVideoInfo s32;
        gst_video_info_set_format(&s32, GST_VIDEO_FORMAT_GRAY8, 32, 32);
        GstBuffer *s32b = make_packed_xy(GST_VIDEO_FORMAT_GRAY8, 32, 32);
        GstVideoFrame s32f;
        CHECK(gst_video_frame_map(&s32f, &s32, s32b, GST_MAP_READ), "map gray crop");
        GstNvCrop crop = {8, 8, 16, 16, TRUE};
        check_hip_matches_host(&s32f, GST_VIDEO_FORMAT_RGBA, 16, 16, &crop, &unset, 0, 0,
                               "GRAY8 crop/scale");
        gst_video_frame_unmap(&s32f);
        gst_buffer_unref(s32b);
    }
}

/* RGBA→I420 (host rgb_to_yuv), I420↔NV12 planar pack, I420→I420 NV12-analog scale. */
static void test_hip_yuv_inverses(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};

    /* Encoder path: RGBA red → I420 BT.601 limited (same integers as RGBA→NV12). */
    {
        GstVideoInfo rgba64, i420i;
        gst_video_info_set_format(&rgba64, GST_VIDEO_FORMAT_RGBA, 64, 64);
        gst_video_info_set_format(&i420i, GST_VIDEO_FORMAT_I420, 64, 64);
        GstBuffer *r64 = make_rgba(64, 64, 255, 0, 0);
        GstBuffer *i64 = gst_buffer_new_allocate(NULL, i420i.size, NULL);
        GstBuffer *i64h = gst_buffer_new_allocate(NULL, i420i.size, NULL);
        GstVideoFrame r64f, i64f, i64hf;
        CHECK(gst_video_frame_map(&r64f, &rgba64, r64, GST_MAP_READ), "map rgba64 i420");
        CHECK(gst_video_frame_map(&i64f, &i420i, i64, GST_MAP_WRITE), "map i420 hip");
        CHECK(gst_nv_convert_frame_hip(&r64f, &i64f, &unset, &unset, 0, 0, TRUE) == TRUE,
              "rgba→i420 hip");
        guint8 y0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&i64f, 0))[0];
        guint8 u0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&i64f, 1))[0];
        guint8 v0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&i64f, 2))[0];
        CHECK(y0 == 82, "I420 Y BT.601 limited red");
        CHECK(u0 == 90, "I420 U BT.601 limited red");
        CHECK(v0 == 240, "I420 V BT.601 limited red");
        CHECK(gst_video_frame_map(&i64hf, &i420i, i64h, GST_MAP_WRITE), "map i420 host");
        CHECK(gst_nv_convert_frame(&r64f, &i64hf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "rgba→i420 host");
        CHECK(i420_planes_eq(&i64f, &i64hf, "rgba→i420 solid match"), "rgba i420 match");
        gst_video_frame_unmap(&r64f);
        gst_video_frame_unmap(&i64f);
        gst_video_frame_unmap(&i64hf);
        gst_buffer_unref(r64);
        gst_buffer_unref(i64);
        gst_buffer_unref(i64h);
    }

    /* Spatial RGBA crop/scale/flip vs host (not a kernel coordinate mirror). */
    {
        const int sw = 16, sh = 16;
        GstVideoInfo rgba_in;
        gst_video_info_set_format(&rgba_in, GST_VIDEO_FORMAT_RGBA, sw, sh);
        GstBuffer *rgba_b = make_rgba_xy(sw, sh);
        GstVideoFrame rgba_f;
        CHECK(gst_video_frame_map(&rgba_f, &rgba_in, rgba_b, GST_MAP_READ), "map rgba xy i420");
        check_hip_matches_host_yuv(&rgba_f, GST_VIDEO_FORMAT_I420, sw, sh, &unset, &unset, 0, 0,
                                   "RGBA→I420 identity");
        check_hip_matches_host_yuv(&rgba_f, GST_VIDEO_FORMAT_I420, 8, 8, &unset, &unset, 0, 0,
                                   "RGBA→I420 scale");
        GstNvCrop crop = {4, 4, 8, 8, TRUE};
        check_hip_matches_host_yuv(&rgba_f, GST_VIDEO_FORMAT_I420, 8, 8, &crop, &unset, 0, 0,
                                   "RGBA→I420 crop/scale");
        check_hip_matches_host_yuv(&rgba_f, GST_VIDEO_FORMAT_I420, 8, 8, &unset, &unset, 1, 0,
                                   "RGBA→I420 bilinear");
        check_hip_matches_host_yuv(&rgba_f, GST_VIDEO_FORMAT_I420, sw, sh, &unset, &unset, 0, 2,
                                   "RGBA→I420 flip=2");
        gst_video_frame_unmap(&rgba_f);
        gst_buffer_unref(rgba_b);
    }

    /* I420↔NV12 planar Y + UV pack/unpack; UV=128 so host RGB roundtrip matches copy. */
    {
        const int sw = 16, sh = 16;
        GstVideoInfo i420_in, nv_in;
        gst_video_info_set_format(&i420_in, GST_VIDEO_FORMAT_I420, sw, sh);
        gst_video_info_set_format(&nv_in, GST_VIDEO_FORMAT_NV12, sw, sh);
        GstBuffer *i420_b = make_i420_xy(sw, sh);
        GstBuffer *nv_b = make_nv12_xy(sw, sh);
        GstVideoFrame i420_f, nv_f;
        CHECK(gst_video_frame_map(&i420_f, &i420_in, i420_b, GST_MAP_READ), "map i420 xy pack");
        CHECK(gst_video_frame_map(&nv_f, &nv_in, nv_b, GST_MAP_READ), "map nv12 xy unpack");
        check_hip_matches_host_yuv(&i420_f, GST_VIDEO_FORMAT_NV12, sw, sh, &unset, &unset, 0, 0,
                                   "I420→NV12 identity");
        check_hip_matches_host_yuv(&nv_f, GST_VIDEO_FORMAT_I420, sw, sh, &unset, &unset, 0, 0,
                                   "NV12→I420 identity");
        check_hip_matches_host_yuv(&i420_f, GST_VIDEO_FORMAT_NV12, 8, 8, &unset, &unset, 0, 0,
                                   "I420→NV12 scale");
        check_hip_matches_host_yuv(&nv_f, GST_VIDEO_FORMAT_I420, 8, 8, &unset, &unset, 0, 0,
                                   "NV12→I420 scale");
        GstNvCrop crop = {4, 4, 8, 8, TRUE};
        check_hip_matches_host_yuv(&i420_f, GST_VIDEO_FORMAT_NV12, 8, 8, &crop, &unset, 0, 0,
                                   "I420→NV12 crop/scale");
        check_hip_matches_host_yuv(&nv_f, GST_VIDEO_FORMAT_I420, 8, 8, &crop, &unset, 0, 0,
                                   "NV12→I420 crop/scale");
        check_hip_matches_host_yuv(&i420_f, GST_VIDEO_FORMAT_NV12, sw, sh, &unset, &unset, 0, 2,
                                   "I420→NV12 flip=2");
        check_hip_matches_host_yuv(&nv_f, GST_VIDEO_FORMAT_I420, sw, sh, &unset, &unset, 0, 2,
                                   "NV12→I420 flip=2");
        gst_video_frame_unmap(&i420_f);
        gst_video_frame_unmap(&nv_f);
        gst_buffer_unref(i420_b);
        gst_buffer_unref(nv_b);
    }

    /* I420 UV pack layout: planar U/V → NV12 interleaved U,V (format contract). */
    {
        GstVideoInfo in_i, out_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_I420, 16, 16);
        gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_NV12, 16, 16);
        GstBuffer *inb = make_i420_solid(16, 16, 81, 90, 240);
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
        GstVideoFrame inf, outf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map i420 pack solid");
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map nv12 pack out");
        CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "i420→nv12 pack hip");
        guint8 *Y = GST_VIDEO_FRAME_PLANE_DATA(&outf, 0);
        guint8 *UV = GST_VIDEO_FRAME_PLANE_DATA(&outf, 1);
        CHECK(Y[0] == 81, "I420→NV12 planar Y copy");
        CHECK(UV[0] == 90 && UV[1] == 240, "I420→NV12 UV pack U,V");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&outf);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
    }

    /* NV12 UV unpack layout: interleaved U,V → I420 planar U and V. */
    {
        GstVideoInfo in_i, out_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_NV12, 16, 16);
        gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_I420, 16, 16);
        GstBuffer *inb = gst_buffer_new_allocate(NULL, in_i.size, NULL);
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
        GstVideoFrame inf, outf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_WRITE), "map nv12 unpack solid");
        {
            guint8 *Y = GST_VIDEO_FRAME_PLANE_DATA(&inf, 0);
            guint8 *UV = GST_VIDEO_FRAME_PLANE_DATA(&inf, 1);
            gint yp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&inf, 0);
            gint uvp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&inf, 1);
            for (int y = 0; y < 16; y++)
                memset(Y + y * yp, 81, 16);
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 16; x += 2) {
                    UV[y * uvp + x] = 90;
                    UV[y * uvp + x + 1] = 240;
                }
        }
        gst_video_frame_unmap(&inf);
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map nv12 unpack r");
        CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map i420 unpack out");
        CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "nv12→i420 unpack hip");
        guint8 y0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&outf, 0))[0];
        guint8 u0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&outf, 1))[0];
        guint8 v0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&outf, 2))[0];
        CHECK(y0 == 81, "NV12→I420 planar Y copy");
        CHECK(u0 == 90 && v0 == 240, "NV12→I420 UV unpack");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&outf);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
    }

    /* I420→I420 scale analog of HIP NV12→NV12; UV=128 vs host. */
    {
        GstVideoInfo s32, s16;
        gst_video_info_set_format(&s32, GST_VIDEO_FORMAT_I420, 32, 32);
        gst_video_info_set_format(&s16, GST_VIDEO_FORMAT_I420, 16, 16);
        GstBuffer *s32b = make_i420_xy(32, 32);
        GstBuffer *s16b = make_i420_xy(16, 16);
        GstVideoFrame s32f, s16f;
        CHECK(gst_video_frame_map(&s32f, &s32, s32b, GST_MAP_READ), "map i420 xy scale");
        CHECK(gst_video_frame_map(&s16f, &s16, s16b, GST_MAP_READ), "map i420 xy ident");
        check_hip_matches_host_yuv(&s16f, GST_VIDEO_FORMAT_I420, 16, 16, &unset, &unset, 0, 0,
                                   "I420→I420 identity");
        check_hip_matches_host_yuv(&s32f, GST_VIDEO_FORMAT_I420, 16, 16, &unset, &unset, 0, 0,
                                   "I420→I420 scale");
        GstNvCrop crop = {8, 8, 16, 16, TRUE};
        check_hip_matches_host_yuv(&s32f, GST_VIDEO_FORMAT_I420, 16, 16, &crop, &unset, 0, 0,
                                   "I420→I420 crop/scale");
        check_hip_matches_host_yuv(&s16f, GST_VIDEO_FORMAT_I420, 16, 16, &unset, &unset, 0, 2,
                                   "I420→I420 flip=2");
        gst_video_frame_unmap(&s32f);
        gst_video_frame_unmap(&s16f);
        gst_buffer_unref(s32b);
        gst_buffer_unref(s16b);
    }
}

/* A device surface of w x h RGBA with every byte set to `value`. */
static NvBufSurface *device_rgba(int w, int h, guint8 value)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof p);
    p.width = (uint32_t)w;
    p.height = (uint32_t)h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0 && s, "device RGBA surface");
    if (!s)
        return NULL;
    s->numFilled = 1;
    CHECK(NvBufSurfaceMemSet(s, 0, 0, value) == 0, "fill device RGBA surface");
    return s;
}

static guint8 device_first_byte(NvBufSurface *s)
{
    guint8 v = 0;
#ifdef __HIP_PLATFORM_AMD__
    CHECK(hipMemcpy(&v, s->surfaceList[0].dataPtr, 1, hipMemcpyDeviceToHost) == hipSuccess,
          "read device surface");
#endif
    return v;
}

/* Only memory:NVMM caps make a buffer's memory an NvBufSurface descriptor
 * (gstnvvideoconvert.c output_surface). Under raw caps a frame whose single
 * memory happens to be descriptor-sized holds pixels, and the HIP frame path
 * converts those pixels; under NVMM caps the descriptor's device surfaces are
 * converted. A surface attached as qdata counts under any caps. */
static void test_hip_frame_descriptor_only_under_nvmm(void)
{
    const int w = (int)(sizeof(NvBufSurface) / 12), h = 3;
    CHECK(sizeof(NvBufSurface) % 12 == 0, "descriptor size is a 3-row RGBA frame");
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    NvBufSurface *src = device_rgba(w, h, 0x40), *dst = device_rgba(w, h, 0x11);
    if (!src || !dst)
        goto out;
    for (int nvmm = 0; nvmm < 2; nvmm++) {
        CHECK(NvBufSurfaceMemSet(dst, 0, 0, 0x11) == 0, "reset device destination");
        GstVideoInfo info;
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
        CHECK(info.size == sizeof(NvBufSurface), "frame size equals the descriptor size");
        /* NVMM: the memory is the descriptor itself, as NVMM pools hand it out.
         * Raw: the same bytes copied into an ordinary pixel buffer. */
        GstBuffer *inb, *outb;
        if (nvmm) {
            inb = gst_buffer_new_wrapped_full(0, src, sizeof(NvBufSurface), 0, sizeof(NvBufSurface),
                                              NULL, NULL);
            outb = gst_buffer_new_wrapped_full(0, dst, sizeof(NvBufSurface), 0,
                                               sizeof(NvBufSurface), NULL, NULL);
        }
        else {
            inb = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
            outb = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
            gst_buffer_fill(inb, 0, src, sizeof(NvBufSurface));
            gst_buffer_fill(outb, 0, dst, sizeof(NvBufSurface));
        }
        NvBufSurface dst_before = *dst;
        GstVideoFrame in_f, out_f;
        CHECK(gst_video_frame_map(&in_f, &info, inb, GST_MAP_READ), "map descriptor-sized in");
        CHECK(gst_video_frame_map(&out_f, &info, outb, GST_MAP_READWRITE),
              "map descriptor-sized out");
        GstNvHipScratch *scratch = gst_nv_hip_scratch_new();
        CHECK(gst_nv_convert_frame_hip_scratch(scratch, &in_f, &out_f, &unset, &unset, 0, 0, TRUE,
                                               nvmm, nvmm) == TRUE,
              "descriptor-sized frame converts");
        if (nvmm) {
            CHECK(device_first_byte(dst) == 0x40, "NVMM: the descriptor's device surface is written");
            CHECK(memcmp(&dst_before, dst, sizeof(NvBufSurface)) == 0,
                  "NVMM: the output descriptor is left as it is");
        }
        else {
            CHECK(memcmp(GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0),
                         GST_VIDEO_FRAME_PLANE_DATA(&in_f, 0), sizeof(NvBufSurface)) == 0,
                  "raw caps: output pixels are the converted input pixels");
            CHECK(device_first_byte(dst) == 0x11,
                  "raw caps: bytes that look like a descriptor are not followed");
        }
        gst_nv_hip_scratch_free(scratch);
        gst_video_frame_unmap(&in_f);
        gst_video_frame_unmap(&out_f);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
    }
out:
    if (src)
        NvBufSurfaceDestroy(src);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

/* Consecutive same-size frames must not hipMalloc every call (packet contract).
 * Counter is actual hipMalloc, not a scratch-slot layout mirror. */
static void test_hip_scratch_reuse(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    GstVideoInfo in_info, out_info;
    gst_video_info_set_format(&in_info, GST_VIDEO_FORMAT_RGBA, 1920, 1080);
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_RGBA, 1920, 1080);
    GstBuffer *inb = make_rgba(1920, 1080, 200, 16, 32);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    GstVideoFrame in_f, out_f;
    CHECK(gst_video_frame_map(&in_f, &in_info, inb, GST_MAP_READ), "scratch map in");
    CHECK(gst_video_frame_map(&out_f, &out_info, outb, GST_MAP_WRITE), "scratch map out");

    GstNvHipScratch *scratch = gst_nv_hip_scratch_new();
    CHECK(scratch != NULL, "hip scratch new");

    guint64 c0 = gst_nv_hip_malloc_count();
    CHECK(gst_nv_convert_frame_hip_scratch(scratch, &in_f, &out_f, &unset, &unset, 1, 0, TRUE, FALSE,
                                           FALSE) ==
              TRUE,
          "first 1080p scratch convert");
    guint64 c1 = gst_nv_hip_malloc_count();
    CHECK(c1 > c0, "first 1080p hipMalloc");
    guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(d[0] > 150 && d[1] < 50, "scratch convert red-ish");

    CHECK(gst_nv_convert_frame_hip_scratch(scratch, &in_f, &out_f, &unset, &unset, 1, 0, TRUE, FALSE,
                                           FALSE) ==
              TRUE,
          "second 1080p scratch convert");
    guint64 c2 = gst_nv_hip_malloc_count();
    CHECK(c2 == c1, "second same-size 1080p reuses (no hipMalloc)");
    d = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(d[0] > 150 && d[1] < 50, "second 1080p still red-ish");
    printf("hip scratch reuse: first 1080p mallocs=%llu second delta=0\n",
           (unsigned long long)(c1 - c0));

    /* Public convert uses a reusable scratch context too. */
    guint64 p0 = gst_nv_hip_malloc_count();
    CHECK(gst_nv_convert_frame_hip(&in_f, &out_f, &unset, &unset, 1, 0, TRUE) == TRUE,
          "public first 1080p");
    guint64 p1 = gst_nv_hip_malloc_count();
    CHECK(p1 > p0, "public first 1080p hipMalloc");
    CHECK(gst_nv_convert_frame_hip(&in_f, &out_f, &unset, &unset, 1, 0, TRUE) == TRUE,
          "public second 1080p");
    guint64 p2 = gst_nv_hip_malloc_count();
    CHECK(p2 == p1, "public convert second 1080p reuses");
    printf("hip public convert reuse: first mallocs=%llu second delta=0\n",
           (unsigned long long)(p1 - p0));

    gst_nv_hip_scratch_free(scratch);
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
}

static NvBufSurface *make_dev_surf(NvBufSurfaceColorFormat fmt, int w, int h)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = (uint32_t)w;
    p.height = (uint32_t)h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}

static int fill_dev_rgba(NvBufSurface *s, guint8 r, guint8 g, guint8 b)
{
    if (!s || NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    guint8 *p = (guint8 *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    int w = (int)sp->width, h = (int)sp->height;
    if (!p) {
        NvBufSurfaceUnMap(s, 0, -1);
        return 0;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            guint8 *px = p + (size_t)y * pitch + (size_t)x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = 255;
        }
    }
    NvBufSurfaceUnMap(s, 0, -1);
    return NvBufSurfaceSyncForDevice(s, 0, -1) == 0;
}

/* Decoder NV12 must convert directly to the RGB caps used by Pipeline appsink. */
static void test_hip_device_nv12_to_rgb(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_NV12, 64, 64);
    NvBufSurface *dst = make_dev_surf(NVBUF_COLOR_FORMAT_RGB, 64, 64);
    CHECK(src != NULL && dst != NULL, "NV12/RGB device surfaces allocated");
    if (!src || !dst) {
        if (src)
            NvBufSurfaceDestroy(src);
        if (dst)
            NvBufSurfaceDestroy(dst);
        return;
    }
    CHECK(NvBufSurfaceMap(src, 0, -1, NVBUF_MAP_WRITE) == 0, "map device NV12");
    NvBufSurfaceParams *sp = &src->surfaceList[0];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    CHECK(y != NULL && uv != NULL, "mapped NV12 planes");
    if (y && uv) {
        for (int row = 0; row < 64; row++)
            memset(y + (size_t)row * sp->planeParams.pitch[0], 81, 64);
        for (int row = 0; row < 32; row++)
            for (int col = 0; col < 64; col += 2) {
                uv[(size_t)row * sp->planeParams.pitch[1] + col] = 90;
                uv[(size_t)row * sp->planeParams.pitch[1] + col + 1] = 240;
            }
    }
    NvBufSurfaceUnMap(src, 0, -1);
    CHECK(NvBufSurfaceSyncForDevice(src, 0, -1) == 0, "sync NV12 source to device");
    guint64 h0 = gst_nv_hip_h2d_count(), d0 = gst_nv_hip_d2h_count();
    CHECK(gst_nv_convert_surface_hip(src, 0, dst, 0, &unset, &unset, 0, 0, TRUE),
          "device NV12 to RGB conversion");
    CHECK(gst_nv_hip_h2d_count() == h0 && gst_nv_hip_d2h_count() == d0,
          "NV12 to RGB conversion stays on device");
    NvBufSurfaceParams *dp = &dst->surfaceList[0];
    size_t rgb_bytes = (size_t)dp->planeParams.pitch[0] * 64;
    guint8 *rgb = g_malloc(rgb_bytes);
    CHECK(hipMemcpy(rgb, (const guint8 *)dp->dataPtr + dp->planeParams.offset[0], rgb_bytes,
                    hipMemcpyDeviceToHost) == hipSuccess,
          "read device-only RGB destination");
    CHECK(rgb[0] > 200 && rgb[1] < 100 && rgb[2] < 100, "NV12 red fixture produces packed RGB red");
    g_free(rgb);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static int fill_dev_rgba_xy(NvBufSurface *s)
{
    if (!s || NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    guint8 *p = (guint8 *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    int w = (int)sp->width, h = (int)sp->height;
    if (!p) {
        NvBufSurfaceUnMap(s, 0, -1);
        return 0;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            guint8 *px = p + (size_t)y * pitch + (size_t)x * 4;
            px[0] = (guint8)(x * 16 + 8);
            px[1] = (guint8)(y * 8 + 4);
            px[2] = 40;
            px[3] = 255;
        }
    }
    NvBufSurfaceUnMap(s, 0, -1);
    return NvBufSurfaceSyncForDevice(s, 0, -1) == 0;
}

static int read_dev_rgba_px(NvBufSurface *s, int x, int y, guint8 *r, guint8 *g, guint8 *b,
                            guint8 *a)
{
    if (!s || NvBufSurfaceSyncForCpu(s, 0, -1) != 0)
        return 0;
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    guint8 *p = (guint8 *)sp->mappedAddr.addr[0];
    uint32_t pitch = sp->planeParams.pitch[0];
    if (!p || x < 0 || y < 0 || x >= (int)sp->width || y >= (int)sp->height) {
        NvBufSurfaceUnMap(s, 0, -1);
        return 0;
    }
    guint8 *px = p + (size_t)y * pitch + (size_t)x * 4;
    *r = px[0];
    *g = px[1];
    *b = px[2];
    *a = px[3];
    NvBufSurfaceUnMap(s, 0, -1);
    return 1;
}

/* Host-mapped GstVideoFrame still H2D/D2H and still matches host convert. */
static void test_hip_host_fallback_memcpy_and_match(void)
{
    printf("test host-mapped fallback\n");
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    GstVideoInfo in_info, out_info, host_info;
    gst_video_info_set_format(&in_info, GST_VIDEO_FORMAT_RGBA, 64, 64);
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_RGBA, 64, 64);
    gst_video_info_set_format(&host_info, GST_VIDEO_FORMAT_RGBA, 64, 64);
    GstBuffer *inb = make_rgba(64, 64, 200, 16, 32);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    GstBuffer *hostb = gst_buffer_new_allocate(NULL, host_info.size, NULL);
    GstVideoFrame in_f, out_f, host_f;
    CHECK(gst_video_frame_map(&in_f, &in_info, inb, GST_MAP_READ), "host-fallback map in");
    CHECK(gst_video_frame_map(&out_f, &out_info, outb, GST_MAP_WRITE), "host-fallback map hip");
    CHECK(gst_video_frame_map(&host_f, &host_info, hostb, GST_MAP_WRITE), "host-fallback map host");

    guint64 h0 = gst_nv_hip_h2d_count();
    guint64 d0 = gst_nv_hip_d2h_count();
    CHECK(gst_nv_convert_frame_hip(&in_f, &out_f, &unset, &unset, 0, 0, TRUE) == TRUE,
          "host-mapped hip convert");
    CHECK(gst_nv_convert_frame(&in_f, &host_f, &unset, &unset, 0, 0, TRUE) == TRUE,
          "host-mapped host convert");
    guint64 h1 = gst_nv_hip_h2d_count();
    guint64 d1 = gst_nv_hip_d2h_count();
    CHECK(h1 > h0, "host-mapped GstVideoFrame still H2D");
    CHECK(d1 > d0, "host-mapped GstVideoFrame still D2H");
    CHECK(rgba_planes_eq(&out_f, &host_f, "host-mapped hip vs host"), "host fallback match");
    printf("host-mapped fallback: H2D delta=%llu D2H delta=%llu (still copies)\n",
           (unsigned long long)(h1 - h0), (unsigned long long)(d1 - d0));

    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    gst_video_frame_unmap(&host_f);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
    gst_buffer_unref(hostb);
}

/* Consecutive 1080p converts on CUDA_DEVICE surfaces: no H2D/D2H after setup. */
static void test_hip_device_resident_1080p(void)
{
    printf("test device-resident 1080p\n");
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 1920, 1080);
    NvBufSurface *dst = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 1920, 1080);
    CHECK(src != NULL && dst != NULL, "CUDA_DEVICE 1080p RGBA alloc");
    if (!src || !dst) {
        if (src)
            NvBufSurfaceDestroy(src);
        if (dst)
            NvBufSurfaceDestroy(dst);
        return;
    }
    CHECK(src->memType == NVBUF_MEM_CUDA_DEVICE, "src CUDA_DEVICE");
    CHECK(dst->memType == NVBUF_MEM_CUDA_DEVICE, "dst CUDA_DEVICE");
    CHECK(fill_dev_rgba(src, 200, 16, 32), "fill device 1080p");

    GstNvHipScratch *scratch = gst_nv_hip_scratch_new();
    CHECK(scratch != NULL, "scratch for device convert");

    guint64 h0 = gst_nv_hip_h2d_count();
    guint64 d0 = gst_nv_hip_d2h_count();
    CHECK(gst_nv_convert_surface_hip_scratch(scratch, src, 0, dst, 0, &unset, &unset, 0, 0, TRUE) ==
              TRUE,
          "first 1080p device convert");
    guint64 h1 = gst_nv_hip_h2d_count();
    guint64 d1 = gst_nv_hip_d2h_count();
    CHECK(h1 == h0 && d1 == d0, "first device convert: no H2D/D2H");

    CHECK(gst_nv_convert_surface_hip_scratch(scratch, src, 0, dst, 0, &unset, &unset, 0, 0, TRUE) ==
              TRUE,
          "second 1080p device convert");
    CHECK(gst_nv_convert_surface_hip(src, 0, dst, 0, &unset, &unset, 0, 0, TRUE) == TRUE,
          "third 1080p device convert (public)");
    guint64 h2 = gst_nv_hip_h2d_count();
    guint64 d2 = gst_nv_hip_d2h_count();
    CHECK(h2 == h0 && d2 == d0, "consecutive 1080p device: H2D+D2H delta 0");

    guint8 r = 0, g = 0, b = 0, a = 0;
    CHECK(read_dev_rgba_px(dst, 0, 0, &r, &g, &b, &a), "read device dst");
    CHECK(r > 150 && g < 50 && b < 50 && a == 255, "device 1080p still red-ish");
    printf("device-resident 1080p: H2D delta=%llu D2H delta=%llu R=%u G=%u B=%u\n",
           (unsigned long long)(h2 - h0), (unsigned long long)(d2 - d0), r, g, b);

    gst_nv_hip_scratch_free(scratch);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

/* The packet's 1080p NV12→RGBA path, measured after setup on device surfaces. */
static void test_hip_device_nv12_to_rgba_throughput(void)
{
    const int w = 1920, h = 1080, frames = 100;
    GstNvCrop unset = {0};
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_NV12, w, h);
    NvBufSurface *dst = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, w, h);
    CHECK(src != NULL && dst != NULL, "1080p NV12/RGBA device surfaces allocated");
    if (!src || !dst) {
        if (src)
            NvBufSurfaceDestroy(src);
        if (dst)
            NvBufSurfaceDestroy(dst);
        return;
    }
    if (NvBufSurfaceMap(src, 0, -1, NVBUF_MAP_WRITE) != 0) {
        CHECK(FALSE, "map 1080p NV12 source");
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
        return;
    }
    NvBufSurfaceParams *sp = &src->surfaceList[0];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    CHECK(y != NULL && uv != NULL, "1080p NV12 planes mapped");
    if (y && uv) {
        for (int row = 0; row < h; row++)
            memset(y + (size_t)row * sp->planeParams.pitch[0], 81, w);
        for (int row = 0; row < h / 2; row++) {
            guint8 *line = uv + (size_t)row * sp->planeParams.pitch[1];
            for (int col = 0; col < w; col += 2) {
                line[col] = 90;
                line[col + 1] = 240;
            }
        }
    }
    NvBufSurfaceUnMap(src, 0, -1);
    CHECK(NvBufSurfaceSyncForDevice(src, 0, -1) == 0, "sync 1080p NV12 source");
    GstNvHipScratch *scratch = gst_nv_hip_scratch_new();
    CHECK(scratch != NULL, "1080p NV12/RGBA scratch allocated");
    if (scratch && y && uv) {
        for (int i = 0; i < 3; i++)
            CHECK(gst_nv_convert_surface_hip_scratch(scratch, src, 0, dst, 0, &unset, &unset, 0, 0,
                                                     TRUE),
                  "warm 1080p NV12/RGBA device convert");
        guint64 h0 = gst_nv_hip_h2d_count(), d0 = gst_nv_hip_d2h_count();
        double start = now_ms();
        for (int i = 0; i < frames; i++)
            CHECK(gst_nv_convert_surface_hip_scratch(scratch, src, 0, dst, 0, &unset, &unset, 0, 0,
                                                     TRUE),
                  "sustained 1080p NV12/RGBA device convert");
        double ms = (now_ms() - start) / frames;
        CHECK(gst_nv_hip_h2d_count() == h0 && gst_nv_hip_d2h_count() == d0,
              "sustained 1080p NV12/RGBA has no host transfers");
        guint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(read_dev_rgba_px(dst, 0, 0, &r, &g, &b, &a), "read 1080p RGBA destination");
        CHECK(r > 200 && g < 100 && b < 100 && a == 255, "1080p NV12 red fixture converts");
        printf("device 1080p NV12→RGBA: %.3f ms/frame, %.1f fps, H2D=0 D2H=0\n", ms, 1000.0 / ms);
    }
    gst_nv_hip_scratch_free(scratch);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

typedef struct {
    guint seen;
    gboolean all_dmabuf;
} DmaSinkCheck;

static void check_dma_sink_handoff(GstElement *sink, GstBuffer *buffer, GstPad *pad,
                                   gpointer user_data)
{
    (void)sink;
    (void)pad;
    DmaSinkCheck *check = user_data;
    check->seen++;
    check->all_dmabuf &=
        gst_buffer_n_memory(buffer) == 1 && gst_is_dmabuf_memory(gst_buffer_peek_memory(buffer, 0));
}

typedef struct {
    guint seen;
    guint64 checksum;
    gboolean varies;
} RawSinkCheck;

static void check_raw_sink_handoff(GstElement *sink, GstBuffer *buffer, GstPad *pad,
                                   gpointer user_data)
{
    (void)sink;
    (void)pad;
    RawSinkCheck *check = user_data;
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
        return;
    guint64 checksum = 0;
    for (gsize i = 0; i < map.size; i += 97)
        checksum = checksum * 131 + map.data[i];
    gst_buffer_unmap(buffer, &map);
    if (check->seen && checksum != check->checksum)
        check->varies = TRUE;
    check->checksum = checksum;
    check->seen++;
}

#ifdef MAINSTREAM_TEST_VA_LIFECYCLE
typedef struct {
    GstElement *pipeline;
    GstElement *sink;
    GAsyncQueue *samples;
} VaTestInput;

static void va_test_handoff(GstElement *sink, GstBuffer *buffer, GstPad *pad, gpointer data)
{
    (void)sink;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    GstSample *sample = gst_sample_new(buffer, caps, NULL, NULL);
    if (caps)
        gst_caps_unref(caps);
    g_async_queue_push(data, sample);
}

/* With `shared`, the fixture's encoder and decoder run on that VA display
 * instead of opening their own. With `paced`, the sink runs at the stream's
 * frame rate so the decoder recycles its surfaces while frames are held. */
static VaTestInput va_test_input_mode(guint width, guint height, guint frames, const char *pattern,
                                      GstVaDisplay *shared, gboolean paced)
{
    VaTestInput input = {0};
    gchar *graph = g_strdup_printf(
        "videotestsrc num-buffers=%u pattern=%s ! "
        "video/x-raw,format=NV12,width=%u,height=%u,framerate=30/1 ! "
        "vah264enc ! h264parse ! vah264dec ! "
        "video/x-raw(memory:VAMemory),format=NV12 ! "
        "fakesink name=va_input signal-handoffs=true sync=%s enable-last-sample=false",
        frames, pattern, width, height, paced ? "true" : "false");
    GError *error = NULL;
    input.pipeline = gst_parse_launch(graph, &error);
    g_free(graph);
    CHECK(input.pipeline && !error, "create VA input fixture");
    if (error) {
        g_printerr("VA fixture: %s\n", error->message);
        g_clear_error(&error);
    }
    if (input.pipeline) {
        input.sink = gst_bin_get_by_name(GST_BIN(input.pipeline), "va_input");
        input.samples = g_async_queue_new();
        CHECK(input.sink, "VA fixture exposes decoded samples");
        if (input.sink)
            g_signal_connect(input.sink, "handoff", G_CALLBACK(va_test_handoff), input.samples);
        if (shared) {
            GstContext *context = gst_context_new(GST_VA_DISPLAY_HANDLE_CONTEXT_TYPE_STR, TRUE);
            gst_context_set_va_display(context, shared);
            gst_element_set_context(input.pipeline, context);
            gst_context_unref(context);
        }
        CHECK(gst_element_set_state(input.pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "start VA input fixture");
    }
    return input;
}

static VaTestInput va_test_input(guint width, guint height, guint frames, const char *pattern,
                                 GstVaDisplay *shared)
{
    return va_test_input_mode(width, height, frames, pattern, shared, FALSE);
}

static void va_test_input_close(VaTestInput *input)
{
    if (input->pipeline)
        gst_element_set_state(input->pipeline, GST_STATE_NULL);
    gst_clear_object(&input->sink);
    gst_clear_object(&input->pipeline);
    if (input->samples) {
        GstSample *sample;
        while ((sample = g_async_queue_try_pop(input->samples)))
            gst_sample_unref(sample);
        g_async_queue_unref(input->samples);
        input->samples = NULL;
    }
}

static GstSample *va_test_pull(VaTestInput *input)
{
    GstSample *sample = NULL;
    if (input->samples)
        sample = g_async_queue_timeout_pop(input->samples, 5 * G_USEC_PER_SEC);
    CHECK(sample, "receive a decoded VA frame");
    return sample;
}

static NvBufSurface *va_test_import(GstNvConvertVaCache *cache, GstSample *sample)
{
    GstVideoInfo info;
    if (!sample || !gst_video_info_from_caps(&info, gst_sample_get_caps(sample)))
        return NULL;
    return gst_nv_convert_import_va_buffer(cache, gst_sample_get_buffer(sample), &info, 0);
}

static guint8 va_test_luma(NvBufSurface *surface)
{
    guint8 value = 0;
    CHECK(surface && NvBufSurfaceMapCudaBuffer(surface, 0) == 0, "map imported VA pixels");
    if (!surface)
        return value;
    NvBufSurfaceParams *sp = &surface->surfaceList[0];
    if (sp->mappedAddr.cudaPtr) {
        CHECK(hipMemcpy(&value, (const guint8 *)sp->mappedAddr.cudaPtr + sp->planeParams.offset[0],
                        sizeof value, hipMemcpyDeviceToHost) == hipSuccess,
              "read completed VA linearization through HIP");
        CHECK(NvBufSurfaceUnMapCudaBuffer(surface, 0) == 0, "unmap imported VA pixels");
    }
    return value;
}

static VADisplay va_test_sample_dpy(GstSample *sample)
{
    GstVaDisplay *display = gst_va_buffer_peek_display(gst_sample_get_buffer(sample));
    return display ? (VADisplay)gst_va_display_get_va_dpy(display) : NULL;
}

static guint va_live_configs(void)
{
    return __atomic_load_n(&va_configs_created, __ATOMIC_RELAXED) -
           __atomic_load_n(&va_configs_destroyed, __ATOMIC_RELAXED);
}

static guint va_live_contexts(void)
{
    return __atomic_load_n(&va_contexts_created, __ATOMIC_RELAXED) -
           __atomic_load_n(&va_contexts_destroyed, __ATOMIC_RELAXED);
}

static guint va_live_buffers(void)
{
    return __atomic_load_n(&va_buffers_created, __ATOMIC_RELAXED) -
           __atomic_load_n(&va_buffers_destroyed, __ATOMIC_RELAXED);
}

/* Imports one 640x360 frame that differs from the retained processing state
 * in exactly one key field: decoded on `shared` it changes only the geometry;
 * decoded on its own display (`shared` NULL) it changes only the display. */
static void va_test_single_key_change(GstNvConvertVaCache *cache, GstVaDisplay *shared,
                                      VADisplay original, gboolean bright, guint configs_live,
                                      guint contexts_live, guint buffers_live)
{
    VaTestInput input = va_test_input(640, 360, 2, bright ? "white" : "black", shared);
    GstSample *sample = va_test_pull(&input);
    if (sample) {
        VADisplay dpy = va_test_sample_dpy(sample);
        CHECK(dpy && (dpy == original) == (shared != NULL),
              shared ? "geometry-only fixture decodes on the original VA display"
                     : "display-only fixture decodes on a separate VA display");
        NvBufSurface *surface = va_test_import(cache, sample);
        CHECK(surface && surface->surfaceList[0].width == 640 &&
                  surface->surfaceList[0].height == 360,
              shared ? "VA state handles a geometry-only change"
                     : "VA state handles a display-only change");
        if (surface) {
            CHECK((va_test_luma(surface) > 128) == bright,
                  "single-field change reads the new source pixels");
            NvBufSurfaceDestroy(surface);
            CHECK(va_live_configs() == configs_live + 1 &&
                      va_live_contexts() == contexts_live + 1 &&
                      va_live_buffers() == buffers_live + 1,
                  "single-field change replaces the retained processing state");
        }
        gst_sample_unref(sample);
    }
    va_test_input_close(&input);
}
#endif

/* Returns FALSE, after printing a SKIP line, when the fixture cannot run. A
 * host that cannot exercise the lifecycle must not report it as covered. */
static gboolean test_va_import_state_lifetime(void)
{
#ifndef MAINSTREAM_TEST_VA_LIFECYCLE
    printf("SKIP VA state lifetime: built without libva, libva-drm and gstreamer-va-1.0 "
           "development packages\n");
    return FALSE;
#else
    const gchar *required[] = {"vah264enc", "h264parse", "vah264dec", NULL};
    for (guint i = 0; required[i]; i++) {
        GstElementFactory *factory = gst_element_factory_find(required[i]);
        if (!factory) {
            printf("SKIP VA state lifetime: GStreamer element %s is unavailable\n", required[i]);
            return FALSE;
        }
        gst_object_unref(factory);
    }
    guint configs_live = va_live_configs(), contexts_live = va_live_contexts();
    guint buffers_live = va_live_buffers();
    GstNvConvertVaCache *cache = gst_nv_convert_va_cache_new();
    CHECK(cache, "allocate bounded VA import cache");
    VaTestInput input = va_test_input(320, 240, 80, "blink", NULL);
    GstSample *last = NULL;
    guint8 last_y = 0;
    guint changes = 0, warm_configs = 0, warm_contexts = 0, warm_buffers = 0;
    for (guint i = 0; i < 80; i++) {
        GstSample *sample = va_test_pull(&input);
        if (!sample)
            break;
        NvBufSurface *surface = va_test_import(cache, sample);
        CHECK(surface, "linearize changing decoded VA frame");
        if (surface) {
            guint8 y = va_test_luma(surface);
            CHECK(y < 24 || y > 224, "black/white fixture retains NV12 luma range");
            if (i && y != last_y)
                changes++;
            last_y = y;
            NvBufSurfaceDestroy(surface);
        }
        if (i == 15) {
            warm_configs = __atomic_load_n(&va_configs_created, __ATOMIC_RELAXED);
            warm_contexts = __atomic_load_n(&va_contexts_created, __ATOMIC_RELAXED);
            warm_buffers = __atomic_load_n(&va_buffers_created, __ATOMIC_RELAXED);
        }
        gst_clear_sample(&last);
        last = sample;
    }
    CHECK(changes >= 64, "recycled decoder surfaces refresh changing pixels");
    CHECK(__atomic_load_n(&va_configs_created, __ATOMIC_RELAXED) == warm_configs,
          "warm fixed-geometry linearization creates no VA configs");
    CHECK(__atomic_load_n(&va_contexts_created, __ATOMIC_RELAXED) == warm_contexts,
          "warm fixed-geometry linearization creates no VA contexts");
    CHECK(__atomic_load_n(&va_buffers_created, __ATOMIC_RELAXED) == warm_buffers,
          "warm fixed-geometry linearization creates no VA parameter buffers");
    va_test_input_close(&input);

    /* A separate decoder/display and geometry must not reuse stale VPP state. */
    VaTestInput other = va_test_input(640, 360, 2, last_y < 128 ? "white" : "black", NULL);
    GstSample *changed = va_test_pull(&other);
    if (changed) {
        NvBufSurface *surface = va_test_import(cache, changed);
        CHECK(surface && surface->surfaceList[0].width == 640 &&
                  surface->surfaceList[0].height == 360,
              "VA state handles changed display/geometry");
        if (surface) {
            guint8 y = va_test_luma(surface);
            CHECK((y > 128) != (last_y > 128), "changed state reads the new source pixels");
            NvBufSurfaceDestroy(surface);
        }
        gst_sample_unref(changed);
    }
    va_test_input_close(&other);
    if (last) {
        NvBufSurface *surface = va_test_import(cache, last);
        CHECK(surface, "return to original display/geometry");
        if (surface) {
            CHECK(va_test_luma(surface) == last_y, "returning state retains original pixels");
            NvBufSurfaceDestroy(surface);
        }
        /* The case above changes display and geometry together. Change each
         * alone: 640x360 on the original display, then 640x360 on a new one. */
        GstVaDisplay *original = gst_va_buffer_peek_display(gst_sample_get_buffer(last));
        CHECK(original, "decoded VA frame exposes its display");
        if (original) {
            VADisplay original_dpy = (VADisplay)gst_va_display_get_va_dpy(original);
            gboolean bright = last_y < 128;
            va_test_single_key_change(cache, original, original_dpy, bright, configs_live,
                                      contexts_live, buffers_live);
            va_test_single_key_change(cache, NULL, original_dpy, !bright, configs_live,
                                      contexts_live, buffers_live);
            surface = va_test_import(cache, last);
            CHECK(surface, "return to original display/geometry after single-field changes");
            if (surface) {
                CHECK(va_test_luma(surface) == last_y,
                      "returning after single-field changes retains original pixels");
                NvBufSurfaceDestroy(surface);
            }
        }
    }
    gst_nv_convert_va_cache_free(cache);
    CHECK(va_live_configs() == configs_live && va_live_contexts() == contexts_live &&
              va_live_buffers() == buffers_live,
          "cache teardown releases all VA processing state");

    gboolean *faults[] = {&fail_va_context, &fail_va_buffer, &fail_va_render};
    for (guint i = 0; last && i < G_N_ELEMENTS(faults); i++) {
        cache = gst_nv_convert_va_cache_new();
        if (faults[i] == &fail_va_render) {
            NvBufSurface *warm = va_test_import(cache, last);
            CHECK(warm, "prepare cached destination before a processing failure");
            if (warm)
                NvBufSurfaceDestroy(warm);
        }
        *faults[i] = TRUE;
        NvBufSurface *surface = va_test_import(cache, last);
        CHECK(!*faults[i] && !surface, "VA failure is reached and propagated");
        if (surface)
            NvBufSurfaceDestroy(surface);
        surface = va_test_import(cache, last);
        CHECK(surface, "VA processing recovers after failure");
        if (surface) {
            CHECK(va_test_luma(surface) == last_y, "recovery delivers complete correct pixels");
            NvBufSurfaceDestroy(surface);
        }
        gst_nv_convert_va_cache_free(cache);
        CHECK(va_live_configs() == configs_live && va_live_contexts() == contexts_live &&
                  va_live_buffers() == buffers_live,
              "failure/retry teardown releases all VA processing state");
    }
    if (last) {
        NvBufSurface *surface = va_test_import(NULL, last);
        CHECK(surface, "uncached VA linearization remains supported");
        if (surface) {
            CHECK(va_test_luma(surface) == last_y,
                  "uncached linearization completes correct pixels");
            NvBufSurfaceDestroy(surface);
        }
        CHECK(va_live_configs() == configs_live && va_live_contexts() == contexts_live &&
                  va_live_buffers() == buffers_live,
              "uncached linearization releases transient processing state");
    }
    gst_clear_sample(&last);
    return TRUE;
#endif
}

/* Returns FALSE when the handoff could not be exercised at all, so the caller
 * can report a skip instead of a pass. A missing decoded frame is a failure. */
static gboolean test_va_import_completion_handoff(void)
{
#ifdef MAINSTREAM_TEST_VA_LIFECYCLE
    const char *names[] = {"vah264enc", "h264parse", "vah264dec", NULL};
    for (unsigned i = 0; names[i]; ++i) {
        GstElementFactory *factory = gst_element_factory_find(names[i]);
        if (!factory) {
            printf("VA handoff not exercised: element %s is not available\n", names[i]);
            return FALSE;
        }
        gst_object_unref(factory);
    }
    VaTestInput input = va_test_input(320, 240, 2, "white", NULL);
    GstSample *sample = va_test_pull(&input);
    if (!sample) {
        va_test_input_close(&input);
        return TRUE;
    }
    GstVideoInfo info;
    CHECK(gst_video_info_from_caps(&info, gst_sample_get_caps(sample)), "VA handoff caps");
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    GstNvConvertVaCache *cache = gst_nv_convert_va_cache_new();
    gboolean ready = TRUE;
    NvBufSurface *surface = gst_nv_convert_import_va_buffer_ready(cache, buffer, &info, 0, &ready);
    CHECK(surface && ready, "producer and private linearization completed for this borrow");
    if (surface && ready) {
        guint8 expected = va_test_luma(surface);
        NvBufSurface *out = make_dev_surf(NVBUF_COLOR_FORMAT_NV12, 320, 240);
        GstNvCrop unset = {0};
        CHECK(out && gst_nv_convert_va_ready_hip_scratch(NULL, surface, 0, out, 0, &unset, &unset,
                                                         0, 0, TRUE),
              "completed private import converts synchronously");
        if (out) {
            CHECK(va_test_luma(out) == expected && expected > 200,
                  "private handoff preserves current decoded pixels");
            NvBufSurfaceDestroy(out);
        }
        NvBufSurfaceDestroy(surface);
    }
    /* A prior successful completion cannot label a failed or unsupported import. */
    fail_va_sync = TRUE;
    ready = TRUE;
    surface = gst_nv_convert_import_va_buffer_ready(cache, buffer, &info, 0, &ready);
    CHECK(!surface && !ready && !fail_va_sync, "failed current producer clears completion");
    fail_va_render = TRUE;
    ready = TRUE;
    surface = gst_nv_convert_import_va_buffer_ready(cache, buffer, &info, 0, &ready);
    CHECK(!surface && !ready && !fail_va_render, "failed private copy clears completion");
    ready = TRUE;
    CHECK(!gst_nv_convert_import_va_buffer_ready(cache, NULL, &info, 0, &ready) && !ready,
          "missing producer clears completion");
    ready = TRUE;
    surface = gst_nv_convert_import_va_buffer_ready(NULL, buffer, &info, 0, &ready);
    CHECK(surface && !ready, "uncached imports retain generic input coherence");
    if (surface)
        NvBufSurfaceDestroy(surface);
    ready = FALSE;
    surface = gst_nv_convert_import_va_buffer_ready(cache, buffer, &info, 0, &ready);
    CHECK(surface && ready, "retry refreshes and completes this cached frame");
    if (surface)
        NvBufSurfaceDestroy(surface);
    gst_nv_convert_va_cache_free(cache);
    gst_sample_unref(sample);
    va_test_input_close(&input);
    return TRUE;
#else
    printf("VA handoff not exercised: built without the VA test libraries\n");
    return FALSE;
#endif
}

/* VA decoder output should reach VPP without a host→HIP→host round trip. */
static void test_va_ready_recycled_pixels(void)
{
#ifdef MAINSTREAM_TEST_VA_LIFECYCLE
    const char *names[] = {"vah264enc", "h264parse", "vah264dec", NULL};
    for (unsigned i = 0; names[i]; ++i) {
        GstElementFactory *factory = gst_element_factory_find(names[i]);
        if (!factory) {
            printf("VA pixel handoff unavailable: %s\n", names[i]);
            return;
        }
        gst_object_unref(factory);
    }
    enum { W = 320, H = 240, FRAMES = 24 };
    VaTestInput input = va_test_input_mode(W, H, FRAMES, "ball", NULL, TRUE);
    GstNvConvertVaCache *cache = gst_nv_convert_va_cache_new();
    GstNvHipScratch *scratch = gst_nv_hip_scratch_new();
    NvBufSurface *out = make_dev_surf(NVBUF_COLOR_FORMAT_NV12, W, H);
    guint8 *expected = g_malloc(W * H * 3 / 2), *actual = g_malloc(W * H * 3 / 2);
    NvBufSurface *seen[FRAMES] = {0};
    guint unique = 0, recycled = 0, completed = 0;
    guint64 previous = 0;
    gboolean changes = FALSE;
    GstNvCrop unset = {0};
    CHECK(cache && scratch && out, "pixel handoff setup");
    for (unsigned frame = 0; cache && scratch && out && frame < FRAMES; ++frame) {
        GstSample *sample = va_test_pull(&input);
        if (!sample)
            break;
        GstVideoInfo info;
        CHECK(gst_video_info_from_caps(&info, gst_sample_get_caps(sample)), "pixel handoff caps");
        gboolean ready = FALSE;
        NvBufSurface *surface = gst_nv_convert_import_va_buffer_ready(
            cache, gst_sample_get_buffer(sample), &info, 0, &ready);
        CHECK(surface && ready, "each current VA copy completes before its HIP reader");
        if (!surface || !ready) {
            if (surface)
                NvBufSurfaceDestroy(surface);
            gst_sample_unref(sample);
            break;
        }
        unsigned index;
        for (index = 0; index < unique && seen[index] != surface; ++index) {
        }
        if (index < unique)
            recycled++;
        else
            seen[unique++] = surface;
        CHECK(gst_nv_convert_va_ready_hip_scratch(scratch, surface, 0, out, 0, &unset, &unset, 0, 0,
                                                  TRUE),
              "private reader completes current identity conversion");
        NvBufSurfaceParams *src = &surface->surfaceList[0], *dst = &out->surfaceList[0];
        const guint8 *src_ptr = src->mappedAddr.cudaPtr ? src->mappedAddr.cudaPtr : src->dataPtr;
        const guint8 *dst_ptr = dst->mappedAddr.cudaPtr ? dst->mappedAddr.cudaPtr : dst->dataPtr;
        CHECK(src_ptr && dst_ptr, "pixel handoff device pointers");
        if (src_ptr && dst_ptr) {
            for (unsigned plane = 0; plane < 2; ++plane) {
                unsigned rows = plane ? H / 2 : H, offset = plane ? W * H : 0;
                CHECK(hipMemcpy2D(expected + offset, W, src_ptr + src->planeParams.offset[plane],
                                  src->planeParams.pitch[plane], W, rows,
                                  hipMemcpyDeviceToHost) == hipSuccess,
                      "independent completed-producer readback");
                CHECK(hipMemcpy2D(actual + offset, W, dst_ptr + dst->planeParams.offset[plane],
                                  dst->planeParams.pitch[plane], W, rows,
                                  hipMemcpyDeviceToHost) == hipSuccess,
                      "published consumer readback");
            }
            CHECK(memcmp(expected, actual, W * H * 3 / 2) == 0,
                  "all current NV12 pixels match after private-stream publication");
            guint64 hash = 1469598103934665603ULL;
            for (unsigned i = 0; i < W * H; ++i)
                hash = (hash ^ expected[i]) * 1099511628211ULL;
            if (completed && hash != previous)
                changes = TRUE;
            previous = hash;
            completed++;
        }
        NvBufSurfaceDestroy(surface);
        gst_sample_unref(sample);
    }
    CHECK(completed == FRAMES && recycled > 0 && changes,
          "changing frames and recycled cache entries have positive coverage");
    if (out)
        NvBufSurfaceDestroy(out);
    gst_nv_hip_scratch_free(scratch);
    gst_nv_convert_va_cache_free(cache);
    va_test_input_close(&input);
    g_free(expected);
    g_free(actual);
#endif
}

static void test_va_decoder_to_converter(void)
{
    const gchar *required[] = {"vah264enc", "h264parse", "vah264dec", NULL};
    for (int i = 0; required[i]; i++) {
        GstElementFactory *factory = gst_element_factory_find(required[i]);
        if (!factory) {
            printf("VA pipeline unavailable: %s\n", required[i]);
            return;
        }
        gst_object_unref(factory);
    }
    CHECK(gst_nvvideoconvert_register(NULL), "register converter for VA pipeline");
    static const gchar *memory_caps[] = {"video/x-raw(memory:VAMemory),format=NV12"};
    for (guint i = 0; i < G_N_ELEMENTS(memory_caps); i++) {
        GError *error = NULL;
        gchar *pipeline =
            g_strdup_printf("videotestsrc num-buffers=10 pattern=ball ! "
                            "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
                            "vah264enc ! h264parse ! vah264dec ! %s ! nvvideoconvert ! "
                            "video/x-raw,format=RGBA,width=160,height=120 ! "
                            "fakesink name=raw_sink signal-handoffs=true sync=false",
                            memory_caps[i]);
        GstElement *pipe = gst_parse_launch(pipeline, &error);
        g_free(pipeline);
        CHECK(pipe != NULL && error == NULL, "parse VA decoder converter pipeline");
        if (!pipe || error) {
            if (pipe)
                gst_object_unref(pipe);
            g_clear_error(&error);
            continue;
        }
        RawSinkCheck raw_check = {0};
        GstElement *raw_sink = gst_bin_get_by_name(GST_BIN(pipe), "raw_sink");
        CHECK(raw_sink != NULL, "find changing-pixel VA sink");
        if (raw_sink) {
            g_signal_connect(raw_sink, "handoff", G_CALLBACK(check_raw_sink_handoff), &raw_check);
            gst_object_unref(raw_sink);
        }
        guint64 h0 = gst_nv_hip_h2d_count(), d0 = gst_nv_hip_d2h_count();
        GstBus *bus = gst_element_get_bus(pipe);
        CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "VA decoder converter starts");
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *pipeline_error = NULL;
            gchar *debug = NULL;
            gst_message_parse_error(msg, &pipeline_error, &debug);
            fprintf(stderr, "VA pipeline: %s (%s)\n",
                    pipeline_error ? pipeline_error->message : "?", debug ? debug : "");
            g_clear_error(&pipeline_error);
            g_free(debug);
        }
        CHECK(msg != NULL && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
              "VA decoder converter reaches EOS");
        CHECK(raw_check.seen == 10 && raw_check.varies,
              "recycled VA surfaces deliver refreshed changing pixels");
        CHECK(gst_nv_hip_h2d_count() == h0 && gst_nv_hip_d2h_count() == d0,
              "VA decoder path avoids host HIP transfers");
        printf("VA decoder %s: H2D delta=%llu D2H delta=%llu\n", memory_caps[i],
               (unsigned long long)(gst_nv_hip_h2d_count() - h0),
               (unsigned long long)(gst_nv_hip_d2h_count() - d0));
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
        g_clear_error(&error);
    }
    GError *error = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=10 pattern=black ! "
                         "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
                         "vah264enc ! h264parse ! vah264dec ! "
                         "video/x-raw(memory:VAMemory),format=NV12 ! nvvideoconvert ! "
                         "video/x-raw(memory:DMABuf),format=RGBA,width=160,height=120 ! "
                         "fakesink name=dma_sink signal-handoffs=true sync=false",
                         &error);
    CHECK(pipe != NULL && error == NULL, "parse VA decoder to DMABuf pipeline");
    if (pipe && !error) {
        DmaSinkCheck check = {0, TRUE};
        GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "dma_sink");
        CHECK(sink != NULL, "find VA decoder DMA sink");
        if (sink) {
            g_signal_connect(sink, "handoff", G_CALLBACK(check_dma_sink_handoff), &check);
            gst_object_unref(sink);
        }
        GstBus *bus = gst_element_get_bus(pipe);
        CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "VA decoder to DMABuf starts");
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *pipeline_error = NULL;
            gchar *debug = NULL;
            gst_message_parse_error(msg, &pipeline_error, &debug);
            fprintf(stderr, "VA to DMABuf pipeline: %s (%s)\n",
                    pipeline_error ? pipeline_error->message : "?", debug ? debug : "");
            g_clear_error(&pipeline_error);
            g_free(debug);
        }
        CHECK(msg != NULL && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
              "VA decoder to DMABuf reaches EOS");
        CHECK(check.seen == 10 && check.all_dmabuf,
              "VA decoder delivers ten fd-backed DMABuf outputs");
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
    }
    if (pipe)
        gst_object_unref(pipe);
    g_clear_error(&error);
}

/* A B1 surface exported as DMABuf retains its device backing through the
 * converter's NVMM/DMABuf interop wrapper. */
#ifdef MAINSTREAM_TEST_VA_LIFECYCLE
enum { VA_TARGET_FRAMES = 24 };

typedef struct {
    guint seen;
    guint64 checksums[VA_TARGET_FRAMES];
} FullChecksums;

/* Every byte of each NV12 frame, so any pixel difference shows. */
static void full_checksum_handoff(GstElement *sink, GstBuffer *buffer, GstPad *pad,
                                  gpointer user_data)
{
    (void)sink;
    (void)pad;
    FullChecksums *sums = user_data;
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (sums->seen >= VA_TARGET_FRAMES || !gst_buffer_map(buffer, &map, GST_MAP_READ))
        return;
    guint64 checksum = 1469598103934665603ull;
    for (gsize i = 0; i < map.size; i++)
        checksum = (checksum ^ map.data[i]) * 1099511628211ull;
    gst_buffer_unmap(buffer, &map);
    sums->checksums[sums->seen++] = checksum;
}

typedef struct {
    guint seen;
    guint fd_backed;
} NvmmOutputCheck;

static GstPadProbeReturn nvmm_output_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    (void)pad;
    NvmmOutputCheck *check = user_data;
    NvBufSurface *surface = gst_nv_convert_peek_surface(GST_PAD_PROBE_INFO_BUFFER(info));
    check->seen++;
    if (surface && surface->memType == NVBUF_MEM_CUDA_DEVICE && surface->numFilled == 1 &&
        surface->surfaceList[0].bufferDesc != 0 && surface->surfaceList[0].dataPtr)
        check->fd_backed++;
    return GST_PAD_PROBE_OK;
}

/* Decodes a moving pattern, converts VA NV12 to same-size NVMM NV12 and
 * downloads every frame. Returns FALSE when the pipeline did not complete. */
static gboolean va_target_run(const char *target, FullChecksums *sums, NvmmOutputCheck *nvmm)
{
    g_setenv("MAINSTREAM_CONVERT_VA_TARGET", target, TRUE);
    GError *error = NULL;
    gchar *graph = g_strdup_printf(
        "videotestsrc num-buffers=%d pattern=ball ! "
        "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
        "vah264enc ! h264parse ! vah264dec ! video/x-raw(memory:VAMemory),format=NV12 ! "
        "nvvideoconvert name=va_conv ! video/x-raw(memory:NVMM),format=NV12,width=320,height=240 ! "
        "nvvideoconvert ! video/x-raw,format=NV12,width=320,height=240 ! "
        "fakesink name=sum_sink signal-handoffs=true sync=false",
        VA_TARGET_FRAMES);
    GstElement *pipe = gst_parse_launch(graph, &error);
    g_free(graph);
    g_unsetenv("MAINSTREAM_CONVERT_VA_TARGET");
    CHECK(pipe && !error, "parse VA to same-size NVMM pipeline");
    g_clear_error(&error);
    if (!pipe)
        return FALSE;
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sum_sink");
    GstElement *conv = gst_bin_get_by_name(GST_BIN(pipe), "va_conv");
    GstPad *src = conv ? gst_element_get_static_pad(conv, "src") : NULL;
    CHECK(sink && src, "find VA target sink and converter");
    if (sink)
        g_signal_connect(sink, "handoff", G_CALLBACK(full_checksum_handoff), sums);
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, nvmm_output_probe, nvmm, NULL);
    GstBus *bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    gboolean eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    CHECK(eos, "VA to same-size NVMM pipeline reaches EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (src)
        gst_object_unref(src);
    gst_clear_object(&conv);
    gst_clear_object(&sink);
    gst_object_unref(pipe);
    return eos;
}
#endif

/* Same-size VA NV12 to NVMM NV12: the converter's NVMM output carries the VA
 * video processor's result directly (a VA-allocated, fd-backed device
 * surface), and every downloaded frame is byte-identical to the private
 * linear copy plus HIP copy path that MAINSTREAM_CONVERT_VA_TARGET=0 keeps. */
static void test_va_target_same_size_output(void)
{
#ifdef MAINSTREAM_TEST_VA_LIFECYCLE
    const char *names[] = {"vah264enc", "h264parse", "vah264dec", NULL};
    for (unsigned i = 0; names[i]; ++i) {
        GstElementFactory *factory = gst_element_factory_find(names[i]);
        if (!factory) {
            printf("VA target conversion unavailable: %s\n", names[i]);
            return;
        }
        gst_object_unref(factory);
    }
    CHECK(gst_nvvideoconvert_register(NULL), "register converter for VA target test");
    FullChecksums reference = {0}, direct = {0};
    NvmmOutputCheck reference_out = {0}, direct_out = {0};
    gboolean ran =
        va_target_run("0", &reference, &reference_out) && va_target_run("1", &direct, &direct_out);
    CHECK(ran && reference.seen == VA_TARGET_FRAMES && direct.seen == VA_TARGET_FRAMES,
          "both conversion paths deliver every frame");
    CHECK(direct_out.seen == VA_TARGET_FRAMES && direct_out.fd_backed == VA_TARGET_FRAMES,
          "VA input writes fd-backed NVMM device outputs directly");
    CHECK(reference_out.fd_backed == 0, "the diagnostic control keeps HIP-allocated outputs");
    gboolean same = ran, varies = FALSE;
    for (guint i = 0; i < MIN(reference.seen, direct.seen); i++) {
        same &= reference.checksums[i] == direct.checksums[i];
        varies |= i > 0 && direct.checksums[i] != direct.checksums[i - 1];
    }
    CHECK(same && varies, "direct VA target pixels match the copy path on changing frames");
#endif
}

static void test_va_dmabuf_converter(void)
{
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_NV12, 64, 64);
    CHECK(src != NULL, "allocate B1 NV12 device surface for DMABuf");
    if (!src)
        return;
    CHECK(NvBufSurfaceMap(src, 0, -1, NVBUF_MAP_WRITE) == 0, "map B1 DMABuf source");
    NvBufSurfaceParams *sp = &src->surfaceList[0];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    CHECK(y != NULL && uv != NULL, "map B1 NV12 planes");
    if (y && uv) {
        for (int row = 0; row < 64; row++)
            memset(y + (size_t)row * sp->planeParams.pitch[0], 81, 64);
        for (int row = 0; row < 32; row++) {
            guint8 *line = uv + (size_t)row * sp->planeParams.pitch[1];
            for (int col = 0; col < 64; col += 2) {
                line[col] = 90;
                line[col + 1] = 240;
            }
        }
    }
    NvBufSurfaceUnMap(src, 0, -1);
    CHECK(NvBufSurfaceSyncForDevice(src, 0, -1) == 0, "sync B1 DMABuf source");
    NvBufSurfaceMapParams params;
    if (NvBufSurfaceGetMapParams(src, 0, &params) != 0) {
        CHECK(FALSE, "export B1 surface map params");
        NvBufSurfaceDestroy(src);
        return;
    }
    CHECK(params.fd > 2 && params.fd <= G_MAXINT && params.totalSize > 0,
          "B1 surface has a DMABuf fd");
    if (params.fd <= 2 || params.fd > G_MAXINT || !params.totalSize) {
        NvBufSurfaceDestroy(src);
        return;
    }
    int fd = dup((int)params.fd);
    CHECK(fd >= 0, "duplicate B1 DMABuf fd");
    if (fd < 0) {
        NvBufSurfaceDestroy(src);
        return;
    }
    GstAllocator *allocator = gst_dmabuf_allocator_new();
    GstMemory *memory = gst_dmabuf_allocator_alloc(allocator, fd, params.totalSize);
    CHECK(memory != NULL && gst_is_dmabuf_memory(memory), "wrap real DMABuf GstMemory");
    if (!memory) {
        close(fd);
        gst_object_unref(allocator);
        NvBufSurfaceDestroy(src);
        return;
    }
    GstBuffer *inbuf = gst_buffer_new();
    gst_buffer_append_memory(inbuf, memory);
    gst_nv_convert_attach_surface(inbuf, src);
    GstVideoInfo out_info;
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_RGBA, 32, 32);
    GstCaps *incaps =
        gst_caps_from_string("video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=NV12,"
                             "width=64,height=64,framerate=30/1");
    GstCaps *outcaps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=32,height=32,framerate=30/1");
    GstBuffer *outbuf = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    GstElement *conv = g_object_new(GST_TYPE_NVVIDEOCONVERT, NULL);
    GstBaseTransform *base = GST_BASE_TRANSFORM(conv);
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(conv);
    CHECK(klass->set_caps(base, incaps, outcaps), "set DMA_DRM to RGBA converter caps");
    guint64 h0 = gst_nv_hip_h2d_count(), d0 = gst_nv_hip_d2h_count();
    CHECK(klass->transform(base, inbuf, outbuf) == GST_FLOW_OK,
          "convert B1 DMABuf surface to scaled RGBA");
    CHECK(gst_nv_hip_h2d_count() == h0 && gst_nv_hip_d2h_count() == d0,
          "B1 DMABuf conversion stays on device");
    printf("B1 DMABuf device converter: H2D delta=%llu D2H delta=%llu\n",
           (unsigned long long)(gst_nv_hip_h2d_count() - h0),
           (unsigned long long)(gst_nv_hip_d2h_count() - d0));
    NvBufSurface *dst = gst_nv_convert_peek_surface(outbuf);
    CHECK(dst != NULL && dst->memType == NVBUF_MEM_CUDA_DEVICE,
          "DMABuf input produces a device surface");
    if (dst) {
        guint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(read_dev_rgba_px(dst, 0, 0, &r, &g, &b, &a), "read DMABuf device result");
        CHECK(r > 200 && g < 100 && b < 100 && a == 255,
              "DMABuf NV12 red fixture converts on device");
    }
    GstCaps *dma_outcaps = gst_caps_from_string(
        "video/x-raw(memory:DMABuf),format=RGBA,width=32,height=32,framerate=30/1");
    GstBuffer *dma_outbuf = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    CHECK(klass->set_caps(base, incaps, dma_outcaps), "set DMA_DRM to DMABuf RGBA caps");
    CHECK(klass->transform(base, inbuf, dma_outbuf) == GST_FLOW_OK,
          "convert B1 DMABuf to DMABuf RGBA");
    CHECK(gst_buffer_n_memory(dma_outbuf) == 1 &&
              gst_is_dmabuf_memory(gst_buffer_peek_memory(dma_outbuf, 0)),
          "DMABuf output contains real fd-backed GstMemory");
    CHECK(gst_buffer_get_video_meta(dma_outbuf) != NULL, "DMABuf output carries its plane layout");
    GstVideoFrame dma_frame;
    if (gst_video_frame_map(&dma_frame, &out_info, dma_outbuf, GST_MAP_READ)) {
        const guint8 *pixel = GST_VIDEO_FRAME_PLANE_DATA(&dma_frame, 0) +
                              31 * GST_VIDEO_FRAME_PLANE_STRIDE(&dma_frame, 0) + 31 * 4;
        CHECK(pixel[0] > 200 && pixel[1] < 100 && pixel[2] < 100 && pixel[3] == 255,
              "DMABuf output last pixel is readable");
        gst_video_frame_unmap(&dma_frame);
    }
    else {
        CHECK(FALSE, "map fd-backed DMABuf output");
    }
    GstCaps *rawcaps = gst_video_info_to_caps(&out_info);
    GstBuffer *rawbuf = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    CHECK(klass->set_caps(base, incaps, rawcaps), "set DMA_DRM to raw RGBA caps");
    CHECK(klass->transform(base, inbuf, rawbuf) == GST_FLOW_OK,
          "convert B1 DMABuf to system-memory RGBA");
    GstVideoFrame rawframe;
    if (gst_video_frame_map(&rawframe, &out_info, rawbuf, GST_MAP_READ)) {
        const guint8 *pixel = GST_VIDEO_FRAME_PLANE_DATA(&rawframe, 0);
        CHECK(pixel[0] > 200 && pixel[1] < 100 && pixel[2] < 100 && pixel[3] == 255,
              "raw output contains converted pixels");
        gst_video_frame_unmap(&rawframe);
    }
    else {
        CHECK(FALSE, "map converted raw output");
    }
    GstBuffer *plain_dmabuf = gst_buffer_new();
    int plain_fd = dup((int)params.fd);
    CHECK(plain_fd >= 0, "duplicate plain DMABuf fd");
    if (plain_fd >= 0) {
        GstMemory *plain_memory = gst_dmabuf_allocator_alloc(allocator, plain_fd, params.totalSize);
        CHECK(plain_memory != NULL, "wrap plain DMABuf memory");
        if (!plain_memory) {
            close(plain_fd);
            gst_buffer_unref(plain_dmabuf);
            plain_dmabuf = NULL;
        }
        else {
            gst_buffer_append_memory(plain_dmabuf, plain_memory);
            gsize offsets[GST_VIDEO_MAX_PLANES] = {0};
            gint strides[GST_VIDEO_MAX_PLANES] = {0};
            for (guint p = 0; p < params.num_planes; p++) {
                offsets[p] = params.planes[p].offset;
                strides[p] = (gint)params.planes[p].pitch;
            }
            CHECK(gst_buffer_add_video_meta_full(plain_dmabuf, GST_VIDEO_FRAME_FLAG_NONE,
                                                 GST_VIDEO_FORMAT_NV12, 64, 64, params.num_planes,
                                                 offsets, strides) != NULL,
                  "attach plain DMABuf plane layout");
            GstBuffer *plain_out = gst_buffer_new_allocate(NULL, out_info.size, NULL);
            guint64 plain_h0 = gst_nv_hip_h2d_count(), plain_d0 = gst_nv_hip_d2h_count();
            CHECK(klass->transform(base, plain_dmabuf, plain_out) == GST_FLOW_OK,
                  "convert plain fd-backed DMABuf without qdata");
            printf("plain DMABuf mapped fallback: H2D delta=%llu D2H delta=%llu\n",
                   (unsigned long long)(gst_nv_hip_h2d_count() - plain_h0),
                   (unsigned long long)(gst_nv_hip_d2h_count() - plain_d0));
            if (gst_video_frame_map(&rawframe, &out_info, plain_out, GST_MAP_READ)) {
                const guint8 *pixel = GST_VIDEO_FRAME_PLANE_DATA(&rawframe, 0);
                CHECK(pixel[0] > 200 && pixel[1] < 100 && pixel[2] < 100 && pixel[3] == 255,
                      "plain DMABuf converts correct pixels");
                gst_video_frame_unmap(&rawframe);
            }
            else {
                CHECK(FALSE, "map plain DMABuf output");
            }
            gst_buffer_unref(plain_out);
            GstBuffer *plain_dma_out = gst_buffer_new_allocate(NULL, out_info.size, NULL);
            CHECK(klass->set_caps(base, incaps, dma_outcaps), "set plain DMABuf to DMABuf caps");
            guint64 resident_h0 = gst_nv_hip_h2d_count();
            guint64 resident_d0 = gst_nv_hip_d2h_count();
            CHECK(klass->transform(base, plain_dmabuf, plain_dma_out) == GST_FLOW_OK,
                  "convert plain DMABuf to DMABuf");
            CHECK(gst_nv_hip_h2d_count() == resident_h0 && gst_nv_hip_d2h_count() == resident_d0,
                  "plain DMABuf convert has no per-frame HIP host transfers");
            CHECK(gst_buffer_n_memory(plain_dma_out) == 1 &&
                      gst_is_dmabuf_memory(gst_buffer_peek_memory(plain_dma_out, 0)),
                  "plain DMABuf input produces fd-backed output");
            NvBufSurface *plain_device = gst_nv_convert_peek_surface(plain_dma_out);
            CHECK(plain_device != NULL && plain_device->memType == NVBUF_MEM_CUDA_DEVICE,
                  "plain DMABuf output remains device-backed");
            if (plain_device) {
                guint8 r = 0, g = 0, b = 0, a = 0;
                CHECK(read_dev_rgba_px(plain_device, 31, 31, &r, &g, &b, &a),
                      "read plain DMABuf device result");
                CHECK(r > 200 && g < 100 && b < 100 && a == 255,
                      "plain DMABuf device conversion preserves pixels");
            }
            printf("plain DMABuf device converter: H2D delta=%llu D2H delta=%llu\n",
                   (unsigned long long)(gst_nv_hip_h2d_count() - resident_h0),
                   (unsigned long long)(gst_nv_hip_d2h_count() - resident_d0));
            GstMemory *retained_memory = gst_buffer_get_memory(plain_dma_out, 0);
            CHECK(retained_memory != NULL, "retain exported DMABuf memory");
            gst_buffer_unref(plain_dma_out);
            CHECK(klass->set_caps(base, incaps, outcaps), "set plain DMABuf to NVMM caps");
            GstBuffer *retained_probe = gst_buffer_new_allocate(NULL, out_info.size, NULL);
            CHECK(klass->transform(base, plain_dmabuf, retained_probe) == GST_FLOW_OK,
                  "convert while exported DMABuf memory is retained");
            CHECK(gst_nv_convert_peek_surface(retained_probe) != plain_device,
                  "retained DMABuf memory prevents output surface reuse");
            gst_buffer_unref(retained_probe);
            if (retained_memory)
                gst_memory_unref(retained_memory);
            resident_h0 = gst_nv_hip_h2d_count();
            resident_d0 = gst_nv_hip_d2h_count();
            for (int frame = 0; frame < 3; frame++) {
                GstBuffer *resident_out = gst_buffer_new_allocate(NULL, out_info.size, NULL);
                CHECK(klass->transform(base, plain_dmabuf, resident_out) == GST_FLOW_OK,
                      "consecutive plain DMABuf to NVMM conversions");
                NvBufSurface *resident_surface = gst_nv_convert_peek_surface(resident_out);
                CHECK(resident_surface != NULL &&
                          resident_surface->memType == NVBUF_MEM_CUDA_DEVICE,
                      "consecutive NVMM output remains device-backed");
                gst_buffer_unref(resident_out);
            }
            CHECK(gst_nv_hip_h2d_count() == resident_h0 && gst_nv_hip_d2h_count() == resident_d0,
                  "consecutive plain DMABuf frames have no HIP host transfers");
            printf("consecutive plain DMABuf to NVMM x3: H2D=%llu D2H=%llu\n",
                   (unsigned long long)(gst_nv_hip_h2d_count() - resident_h0),
                   (unsigned long long)(gst_nv_hip_d2h_count() - resident_d0));
        }
    }
    if (plain_dmabuf)
        gst_buffer_unref(plain_dmabuf);
    gst_object_unref(conv);
    gst_buffer_unref(inbuf);
    gst_buffer_unref(outbuf);
    gst_buffer_unref(dma_outbuf);
    gst_buffer_unref(rawbuf);
    gst_caps_unref(incaps);
    gst_caps_unref(outcaps);
    gst_caps_unref(dma_outcaps);
    gst_caps_unref(rawcaps);
    gst_object_unref(allocator);
}

/* Device-backed spatial convert matches host gst_nv_convert_frame (not a kernel mirror). */
static void test_hip_device_matches_host(void)
{
    printf("test device vs host\n");
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    const int w = 16, h = 16;
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, w, h);
    NvBufSurface *dst = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 8, 8);
    CHECK(src != NULL && dst != NULL, "device match alloc");
    if (!src || !dst) {
        if (src)
            NvBufSurfaceDestroy(src);
        if (dst)
            NvBufSurfaceDestroy(dst);
        return;
    }
    CHECK(fill_dev_rgba_xy(src), "fill device xy");

    GstVideoInfo in_i, host_i;
    gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_RGBA, w, h);
    gst_video_info_set_format(&host_i, GST_VIDEO_FORMAT_RGBA, 8, 8);
    GstBuffer *inb = make_rgba_xy(w, h);
    GstBuffer *hostb = gst_buffer_new_allocate(NULL, host_i.size, NULL);
    GstVideoFrame inf, hostf;
    CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map host xy in");
    CHECK(gst_video_frame_map(&hostf, &host_i, hostb, GST_MAP_WRITE), "map host xy out");
    CHECK(gst_nv_convert_frame(&inf, &hostf, &unset, &unset, 0, 0, TRUE) == TRUE, "host scale");

    CHECK(gst_nv_convert_surface_hip(src, 0, dst, 0, &unset, &unset, 0, 0, TRUE) == TRUE,
          "device scale");
    CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync dst cpu");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map dst");
    NvBufSurfaceParams *sp = &dst->surfaceList[0];
    const guint8 *dev = (const guint8 *)sp->mappedAddr.addr[0];
    const guint8 *host = GST_VIDEO_FRAME_PLANE_DATA(&hostf, 0);
    gint hs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&hostf, 0);
    uint32_t dpitch = sp->planeParams.pitch[0];
    int mismatch = 0;
    for (int y = 0; y < 8 && !mismatch; y++) {
        for (int x = 0; x < 8; x++) {
            const guint8 *a = dev + (size_t)y * dpitch + (size_t)x * 4;
            const guint8 *c = host + y * hs + x * 4;
            if (a[0] != c[0] || a[1] != c[1] || a[2] != c[2] || a[3] != c[3]) {
                fprintf(stderr, "FAIL device vs host (%d,%d) HIP %u %u %u %u host %u %u %u %u\n", x,
                        y, a[0], a[1], a[2], a[3], c[0], c[1], c[2], c[3]);
                mismatch = 1;
                break;
            }
        }
    }
    CHECK(!mismatch, "device scale matches host convert");
    NvBufSurfaceUnMap(dst, 0, -1);

    GstNvCrop oversized = {4, 0, G_MAXINT, h, TRUE};
    CHECK(gst_nv_convert_frame(&inf, &hostf, &oversized, &unset, 0, 0, TRUE),
          "host clamps oversized source crop");
    CHECK(gst_nv_convert_surface_hip(src, 0, dst, 0, &oversized, &unset, 0, 0, TRUE),
          "device clamps oversized source crop");
    CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync cropped dst cpu");
    CHECK(NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ) == 0, "map cropped dst");
    dev = (const guint8 *)sp->mappedAddr.addr[0];
    mismatch = 0;
    for (int y = 0; y < 8 && !mismatch; y++) {
        for (int x = 0; x < 8; x++) {
            const guint8 *a = dev + (size_t)y * dpitch + (size_t)x * 4;
            const guint8 *c = host + y * hs + x * 4;
            if (memcmp(a, c, 4) != 0) {
                mismatch = 1;
                break;
            }
        }
    }
    CHECK(!mismatch, "oversized device crop matches clamped host pixels");
    NvBufSurfaceUnMap(dst, 0, -1);

    gst_video_frame_unmap(&inf);
    gst_video_frame_unmap(&hostf);
    gst_buffer_unref(inb);
    gst_buffer_unref(hostb);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

/* gst_nv_convert_frame_hip with NvBufSurface on the GstBuffer: no host map upload. */
static void test_hip_frame_device_qdata_no_host_map(void)
{
    printf("test frame qdata device\n");
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 32, 32);
    NvBufSurface *dst = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 32, 32);
    CHECK(src != NULL && dst != NULL, "qdata surface alloc");
    if (!src || !dst) {
        if (src)
            NvBufSurfaceDestroy(src);
        if (dst)
            NvBufSurfaceDestroy(dst);
        return;
    }
    CHECK(fill_dev_rgba(src, 255, 0, 0), "fill qdata src");

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 32, 32);
    /* Dummy host memory — must not be used for upload (left unset). */
    GstBuffer *inb = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_nv_convert_attach_surface(inb, src);
    gst_nv_convert_attach_surface(outb, dst);
    CHECK(gst_nv_convert_peek_surface(inb) == src, "peek src surface");
    CHECK(gst_nv_convert_peek_surface(outb) == dst, "peek dst surface");

    GstVideoFrame inf, outf;
    memset(&inf, 0, sizeof(inf));
    memset(&outf, 0, sizeof(outf));
    inf.info = info;
    outf.info = info;
    inf.buffer = inb;
    outf.buffer = outb;

    guint64 h0 = gst_nv_hip_h2d_count();
    guint64 d0 = gst_nv_hip_d2h_count();
    CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
          "frame hip via device qdata");
    guint64 h1 = gst_nv_hip_h2d_count();
    guint64 d1 = gst_nv_hip_d2h_count();
    CHECK(h1 == h0 && d1 == d0, "qdata device frame: no H2D/D2H");

    guint8 r = 0, g = 0, b = 0, a = 0;
    CHECK(read_dev_rgba_px(dst, 0, 0, &r, &g, &b, &a), "read qdata dst");
    CHECK(r == 255 && g == 0 && b == 0 && a == 255, "qdata device red");

    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
}

/* Element transform must not gst_buffer_map host just to upload device surfaces. */
static void test_element_device_no_host_upload(void)
{
    printf("test element device path\n");
    CHECK(gst_nvvideoconvert_register(NULL) == TRUE, "register nvvideoconvert");
    GstElement *conv = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(conv != NULL, "factory nvvideoconvert");
    if (!conv)
        return;
    g_object_set(conv, "disable-passthrough", TRUE, "interpolation-method", 0, NULL);

    GstCaps *caps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=64,height=64,framerate=30/1");
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(conv);
    CHECK(klass && klass->set_caps && klass->transform, "basetransform vfuncs");
    CHECK(klass->set_caps(GST_BASE_TRANSFORM(conv), caps, caps) == TRUE, "set_caps");

    NvBufSurface *ss = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 64, 64);
    CHECK(ss != NULL, "element src surface");
    if (!ss) {
        gst_caps_unref(caps);
        gst_object_unref(conv);
        return;
    }
    CHECK(fill_dev_rgba(ss, 200, 16, 32), "element fill src");

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 64, 64);
    GstBuffer *inb = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_nv_convert_attach_surface(inb, ss);

    guint64 h0 = gst_nv_hip_h2d_count();
    guint64 d0 = gst_nv_hip_d2h_count();
    GstFlowReturn fr = klass->transform(GST_BASE_TRANSFORM(conv), inb, outb);
    CHECK(fr == GST_FLOW_OK, "element transform device");
    guint64 h1 = gst_nv_hip_h2d_count();
    guint64 d1 = gst_nv_hip_d2h_count();
    CHECK(h1 == h0 && d1 == d0, "element device path: no H2D/D2H");

    NvBufSurface *ds = gst_nv_convert_peek_surface(outb);
    CHECK(ds != NULL, "output carries NvBufSurface");
    CHECK(ds != ss, "output is a distinct device surface");
    if (ds) {
        guint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(ds->memType == NVBUF_MEM_CUDA_DEVICE, "element dst CUDA_DEVICE");
        CHECK(read_dev_rgba_px(ds, 0, 0, &r, &g, &b, &a), "read element dst");
        printf("element device px R=%u G=%u B=%u A=%u\n", r, g, b, a);
        CHECK(r > 150 && g < 50 && a == 255, "element device red-ish");
    }

    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
    gst_object_unref(conv);
    gst_caps_unref(caps);
}

/* Fill (write == TRUE) or read pixel (0,0) of one RGBA batch slot through the
 * CPU mapping, which every memory type in nvbufsurface.h provides. */
static int slot_rgba_px(NvBufSurface *s, guint slot, gboolean write, guint8 px[4])
{
    if (!s || NvBufSurfaceMap(s, (int)slot, 0, write ? NVBUF_MAP_WRITE : NVBUF_MAP_READ) != 0)
        return 0;
    if (!write)
        NvBufSurfaceSyncForCpu(s, (int)slot, 0);
    NvBufSurfaceParams *sp = &s->surfaceList[slot];
    guint8 *base = sp->mappedAddr.addr[0];
    for (guint y = 0; write && y < sp->height; y++)
        for (guint x = 0; x < sp->width; x++)
            memcpy(base + (gsize)y * sp->planeParams.pitch[0] + x * 4, px, 4);
    if (!write)
        memcpy(px, base, 4);
    if (write)
        NvBufSurfaceSyncForDevice(s, (int)slot, 0);
    NvBufSurfaceUnMap(s, (int)slot, 0);
    return 1;
}

/* DeepStream's nvvideoconvert converts every frame of a batched NVMM buffer
 * (nvstreammux output) whatever nvbuf-memory-type the batch was allocated
 * with; the imagedata sample runs the mux with NVBUF_MEM_CUDA_UNIFIED and
 * reads each batch_id from the converter's output. */
static void test_element_unified_batch_converts_every_frame(void)
{
    printf("test element unified-memory batch\n");
    CHECK(gst_nvvideoconvert_register(NULL) == TRUE, "register nvvideoconvert");
    GstElement *conv = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(conv != NULL, "factory nvvideoconvert");
    if (!conv)
        return;
    g_object_set(conv, "disable-passthrough", TRUE, "interpolation-method", 0, NULL);
    GstCaps *caps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=32,height=16,framerate=30/1");
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(conv);
    CHECK(klass->set_caps(GST_BASE_TRANSFORM(conv), caps, caps) == TRUE, "set_caps");

    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 32;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_UNIFIED;
    NvBufSurface *in = NULL;
    CHECK(NvBufSurfaceCreate(&in, 2, &p) == 0 && in, "unified batch of two");
    if (!in) {
        gst_caps_unref(caps);
        gst_object_unref(conv);
        return;
    }
    in->numFilled = 2;
    guint8 red[4] = {220, 10, 10, 255}, green[4] = {10, 220, 10, 255};
    CHECK(slot_rgba_px(in, 0, TRUE, red), "fill slot 0");
    CHECK(slot_rgba_px(in, 1, TRUE, green), "fill slot 1");

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 32, 16);
    GstBuffer *inb = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_nv_convert_attach_surface(inb, in);
    CHECK(klass->transform(GST_BASE_TRANSFORM(conv), inb, outb) == GST_FLOW_OK,
          "transform unified batch");
    NvBufSurface *out = gst_nv_convert_peek_surface(outb);
    CHECK(out != NULL && out != in, "output carries its own NvBufSurface");
    if (out) {
        CHECK(out->numFilled == 2, "output holds both batch frames");
        guint8 px0[4] = {0}, px1[4] = {0};
        CHECK(out->numFilled < 1 || slot_rgba_px(out, 0, FALSE, px0), "read slot 0");
        CHECK(out->numFilled < 2 || slot_rgba_px(out, 1, FALSE, px1), "read slot 1");
        printf("unified batch out slot0 %u,%u,%u slot1 %u,%u,%u\n", px0[0], px0[1], px0[2], px1[0],
               px1[1], px1[2]);
        CHECK(px0[0] > 150 && px0[1] < 60, "slot 0 keeps frame 0");
        CHECK(px1[1] > 150 && px1[0] < 60, "slot 1 keeps frame 1");
    }
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
    gst_caps_unref(caps);
    gst_object_unref(conv);
}

/* Shipped nvvideoconvert: three frames, CUDA device memory in and out, after setup. */
static void test_element_device_resident_three_frames(void)
{
    printf("test element device memory in/out x3\n");
    GstElementFactory *factory = gst_element_factory_find("nvvideoconvert");
    if (factory)
        gst_object_unref(factory);
    else
        CHECK(gst_nvvideoconvert_register(NULL) == TRUE, "register nvvideoconvert for residency");
    GstElement *conv = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(conv != NULL, "factory nvvideoconvert for residency");
    if (!conv)
        return;
    g_object_set(conv, "disable-passthrough", TRUE, "gpu-id", 0, NULL);

    GstCaps *incaps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=64,height=64,framerate=30/1");
    GstCaps *outcaps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=32,height=32,framerate=30/1");
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(conv);
    CHECK(klass && klass->set_caps && klass->transform, "residency basetransform vfuncs");
    CHECK(klass->set_caps(GST_BASE_TRANSFORM(conv), incaps, outcaps) == TRUE,
          "set device in/out caps");

    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 64, 64);
    CHECK(src != NULL && src->memType == NVBUF_MEM_CUDA_DEVICE, "device input surface");
    if (!src) {
        gst_caps_unref(incaps);
        gst_caps_unref(outcaps);
        gst_object_unref(conv);
        return;
    }
    CHECK(fill_dev_rgba(src, 200, 16, 32), "fill device input");
    GstVideoInfo in_info, out_info;
    gst_video_info_set_format(&in_info, GST_VIDEO_FORMAT_RGBA, 64, 64);
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_RGBA, 32, 32);
    GstBuffer *inb = gst_buffer_new_allocate(NULL, in_info.size, NULL);
    gst_nv_convert_attach_surface(inb, src);

    GstBuffer *setup = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    CHECK(klass->transform(GST_BASE_TRANSFORM(conv), inb, setup) == GST_FLOW_OK,
          "setup device convert");
    NvBufSurface *setup_surface = gst_nv_convert_peek_surface(setup);
    CHECK(setup_surface != NULL && setup_surface->memType == NVBUF_MEM_CUDA_DEVICE,
          "setup output is CUDA_DEVICE");
    gst_buffer_unref(setup);

    GstBuffer *recycled = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    CHECK(klass->transform(GST_BASE_TRANSFORM(conv), inb, recycled) == GST_FLOW_OK,
          "first recyclable device output");
    NvBufSurface *recycled_surface = gst_nv_convert_peek_surface(recycled);
    CHECK(recycled_surface != NULL, "recyclable output surface");
    CHECK(fill_dev_rgba(src, 10, 200, 30), "update recycled input pixels");
    CHECK(klass->transform(GST_BASE_TRANSFORM(conv), inb, recycled) == GST_FLOW_OK,
          "reuse output buffer with changed pixels");
    NvBufSurface *current_recycled = gst_nv_convert_peek_surface(recycled);
    CHECK(current_recycled == recycled_surface, "compatible unique output surface is reused");
    if (current_recycled) {
        guint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(read_dev_rgba_px(current_recycled, 0, 0, &r, &g, &b, &a),
              "read refreshed recycled output");
        CHECK(g > 150 && r < 50 && a == 255, "reused output contains new pixels");
    }
    gst_buffer_unref(recycled);
    CHECK(fill_dev_rgba(src, 200, 16, 32), "restore device input fixture");

    guint64 h0 = gst_nv_hip_h2d_count();
    guint64 d0 = gst_nv_hip_d2h_count();
    GstBuffer *last = NULL;
    for (int frame = 0; frame < 3; frame++) {
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_info.size, NULL);
        CHECK(klass->transform(GST_BASE_TRANSFORM(conv), inb, outb) == GST_FLOW_OK,
              "consecutive device in/out convert");
        NvBufSurface *ds = gst_nv_convert_peek_surface(outb);
        CHECK(ds != NULL && ds->memType == NVBUF_MEM_CUDA_DEVICE,
              "consecutive output stays CUDA_DEVICE");
        if (last)
            gst_buffer_unref(last);
        last = outb;
    }
    guint64 h1 = gst_nv_hip_h2d_count();
    guint64 d1 = gst_nv_hip_d2h_count();
    CHECK(h1 == h0 && d1 == d0, "three device frames after setup: no H2D/D2H");
    printf("device memory in/out x3 after setup: H2D=%llu D2H=%llu\n",
           (unsigned long long)(h1 - h0), (unsigned long long)(d1 - d0));
    if (last) {
        NvBufSurface *ds = gst_nv_convert_peek_surface(last);
        guint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(ds != NULL && read_dev_rgba_px(ds, 0, 0, &r, &g, &b, &a), "read third device frame");
        CHECK(r > 150 && g < 50 && a == 255, "third device frame stays red-ish");
        gst_buffer_unref(last);
    }

    gst_buffer_unref(inb);
    gst_object_unref(conv);
    gst_caps_unref(incaps);
    gst_caps_unref(outcaps);
}

static void fill_uyvy_pattern(GstVideoFrame *f)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x += 2) {
            guint8 *px = p + y * stride + x * 2;
            px[0] = (guint8)(70 + (x % 40));
            px[1] = (guint8)(48 + y * 5 + x);
            px[2] = (guint8)(180 + (y % 20));
            px[3] = (guint8)(60 + y * 5 + x);
        }
    }
}

static int rgba_rgb_is_zero(const GstVideoFrame *f)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    const guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const guint8 *px = p + y * stride + x * 4;
            if (px[0] | px[1] | px[2])
                return 0;
        }
    return 1;
}

static int nv12_planes_same(const GstVideoFrame *a, const GstVideoFrame *b)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(a);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(a);
    const guint8 *ya = GST_VIDEO_FRAME_PLANE_DATA(a, 0);
    const guint8 *yb = GST_VIDEO_FRAME_PLANE_DATA(b, 0);
    const guint8 *ua = GST_VIDEO_FRAME_PLANE_DATA(a, 1);
    const guint8 *ub = GST_VIDEO_FRAME_PLANE_DATA(b, 1);
    gint ypa = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 0);
    gint ypb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 0);
    gint uva = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(a, 1);
    gint uvb = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(b, 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (ya[y * ypa + x] != yb[y * ypb + x])
                return 0;
    for (int y = 0; y < h / 2; y++)
        for (int x = 0; x < w; x++)
            if (ua[y * uva + x] != ub[y * uvb + x])
                return 0;
    return 1;
}

static int uyvy_plane_is_zero(const GstVideoFrame *f)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    const guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w * 2; x++)
            if (p[y * stride + x])
                return 0;
    return 1;
}

/* Even frames. HIP must match host. Host must not be the pre-change RGB-0 result. */
static void test_hip_uyvy(void)
{
    GstNvCrop unset = {0, 0, 0, 0, FALSE};

    /* UYVY → RGBA, 16x8. */
    {
        GstVideoInfo in_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_UYVY, 16, 8);
        GstBuffer *inb = gst_buffer_new_allocate(NULL, in_i.size, NULL);
        GstVideoFrame inf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_WRITE), "map uyvy 16x8");
        fill_uyvy_pattern(&inf);
        gst_video_frame_unmap(&inf);
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map uyvy 16x8 r");
        GstVideoInfo oinfo, hinfo;
        GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_RGBA, 16, 8, &oinfo);
        GstBuffer *hb = alloc_fmt(GST_VIDEO_FORMAT_RGBA, 16, 8, &hinfo);
        GstVideoFrame of, hf;
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map uyvy rgba hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map uyvy rgba host");
        CHECK(gst_nv_convert_frame(&inf, &hf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "UYVY→RGBA host");
        CHECK(!rgba_rgb_is_zero(&hf), "UYVY→RGBA host is not the pre-change zero RGB frame");
        CHECK(gst_nv_convert_frame_hip(&inf, &of, &unset, &unset, 0, 0, TRUE) == TRUE,
              "UYVY→RGBA hip");
        CHECK(rgba_planes_eq(&of, &hf, "UYVY→RGBA match"), "UYVY→RGBA match");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(inb);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);
    }

    /* UYVY → NV12, 8x4. Differs from RGB 0 → NV12 (pre-change sample). */
    {
        GstVideoInfo in_i, rgba_i, zero_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_UYVY, 8, 4);
        gst_video_info_set_format(&rgba_i, GST_VIDEO_FORMAT_RGBA, 8, 4);
        GstBuffer *inb = gst_buffer_new_allocate(NULL, in_i.size, NULL);
        GstBuffer *blackb = gst_buffer_new_allocate(NULL, rgba_i.size, NULL);
        GstVideoFrame inf, blackf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_WRITE), "map uyvy 8x4");
        fill_uyvy_pattern(&inf);
        gst_video_frame_unmap(&inf);
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map uyvy 8x4 r");
        CHECK(gst_video_frame_map(&blackf, &rgba_i, blackb, GST_MAP_WRITE), "map rgb0");
        memset(GST_VIDEO_FRAME_PLANE_DATA(&blackf, 0), 0,
               (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&blackf, 0) * 4);
        gst_video_frame_unmap(&blackf);
        CHECK(gst_video_frame_map(&blackf, &rgba_i, blackb, GST_MAP_READ), "map rgb0 r");
        GstVideoInfo oinfo, hinfo;
        gst_video_info_set_format(&zero_i, GST_VIDEO_FORMAT_NV12, 8, 4);
        GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_NV12, 8, 4, &oinfo);
        GstBuffer *hb = alloc_fmt(GST_VIDEO_FORMAT_NV12, 8, 4, &hinfo);
        GstBuffer *zb = gst_buffer_new_allocate(NULL, zero_i.size, NULL);
        GstVideoFrame of, hf, zf;
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map uyvy nv hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map uyvy nv host");
        CHECK(gst_video_frame_map(&zf, &zero_i, zb, GST_MAP_WRITE), "map rgb0 nv");
        CHECK(gst_nv_convert_frame(&inf, &hf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "UYVY→NV12 host");
        CHECK(gst_nv_convert_frame(&blackf, &zf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "RGB0→NV12 host");
        CHECK(!nv12_planes_same(&hf, &zf), "UYVY→NV12 host is not the RGB-0 frame");
        CHECK(gst_nv_convert_frame_hip(&inf, &of, &unset, &unset, 0, 0, TRUE) == TRUE,
              "UYVY→NV12 hip");
        CHECK(nv12_planes_eq(&of, &hf, "UYVY→NV12 match"), "UYVY→NV12 match");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&blackf);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_video_frame_unmap(&zf);
        gst_buffer_unref(inb);
        gst_buffer_unref(blackb);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);
        gst_buffer_unref(zb);
    }

    /* NV12 → UYVY, 8x4. */
    {
        GstVideoInfo in_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_NV12, 8, 4);
        GstBuffer *inb = make_nv12_xy(8, 4);
        GstVideoFrame inf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map nv12 uyvy");
        GstVideoInfo oinfo, hinfo;
        GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_UYVY, 8, 4, &oinfo);
        GstBuffer *hb = alloc_fmt(GST_VIDEO_FORMAT_UYVY, 8, 4, &hinfo);
        GstVideoFrame of, hf;
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map nv uy hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map nv uy host");
        memset(GST_VIDEO_FRAME_PLANE_DATA(&hf, 0), 0,
               (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&hf, 0) * 4);
        CHECK(gst_nv_convert_frame(&inf, &hf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "NV12→UYVY host");
        CHECK(!uyvy_plane_is_zero(&hf), "NV12→UYVY host is not the untouched zero plane");
        CHECK(gst_nv_convert_frame_hip(&inf, &of, &unset, &unset, 0, 0, TRUE) == TRUE,
              "NV12→UYVY hip");
        CHECK(packed_planes_eq(&of, &hf, "NV12→UYVY match"), "NV12→UYVY match");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(inb);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);
    }

    /* RGBA → UYVY, 16x8. */
    {
        GstVideoInfo in_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_RGBA, 16, 8);
        GstBuffer *inb = make_rgba_xy(16, 8);
        GstVideoFrame inf;
        CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map rgba uyvy");
        GstVideoInfo oinfo, hinfo;
        GstBuffer *ob = alloc_fmt(GST_VIDEO_FORMAT_UYVY, 16, 8, &oinfo);
        GstBuffer *hb = alloc_fmt(GST_VIDEO_FORMAT_UYVY, 16, 8, &hinfo);
        GstVideoFrame of, hf;
        CHECK(gst_video_frame_map(&of, &oinfo, ob, GST_MAP_WRITE), "map rgba uy hip");
        CHECK(gst_video_frame_map(&hf, &hinfo, hb, GST_MAP_WRITE), "map rgba uy host");
        memset(GST_VIDEO_FRAME_PLANE_DATA(&hf, 0), 0,
               (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&hf, 0) * 8);
        CHECK(gst_nv_convert_frame(&inf, &hf, &unset, &unset, 0, 0, TRUE) == TRUE,
              "RGBA→UYVY host");
        CHECK(!uyvy_plane_is_zero(&hf), "RGBA→UYVY host is not the untouched zero plane");
        CHECK(gst_nv_convert_frame_hip(&inf, &of, &unset, &unset, 0, 0, TRUE) == TRUE,
              "RGBA→UYVY hip");
        CHECK(packed_planes_eq(&of, &hf, "RGBA→UYVY match"), "RGBA→UYVY match");
        gst_video_frame_unmap(&inf);
        gst_video_frame_unmap(&of);
        gst_video_frame_unmap(&hf);
        gst_buffer_unref(inb);
        gst_buffer_unref(ob);
        gst_buffer_unref(hb);
    }
}

/* GRAY8 output is luma: GStreamer negotiates GRAY8 as full range with the BT.601
 * matrix (colorimetry 1:4:0:0), Y = 0.299 R + 0.587 G + 0.114 B. The HIP packed
 * kernel and the host converter both store it. */
static void test_hip_colour_to_gray8_luma(void)
{
    static const guint8 colours[][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {40, 200, 90}};
    static const GstVideoFormat ins[] = {GST_VIDEO_FORMAT_RGBA, GST_VIDEO_FORMAT_BGRx,
                                         GST_VIDEO_FORMAT_RGB, GST_VIDEO_FORMAT_BGR};
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    printf("test HIP colour -> GRAY8 luma\n");
    for (guint i = 0; i < G_N_ELEMENTS(ins); i++)
        for (guint c = 0; c < G_N_ELEMENTS(colours); c++) {
            int r = colours[c][0], g = colours[c][1], b = colours[c][2];
            double luma = 0.299 * r + 0.587 * g + 0.114 * b;
            GstVideoInfo in_i, out_i;
            gst_video_info_set_format(&in_i, ins[i], 8, 8);
            gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_GRAY8, 8, 8);
            GstBuffer *inb = make_packed_solid(ins[i], 8, 8, (guint8)r, (guint8)g, (guint8)b);
            GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
            GstBuffer *hostb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
            GstVideoFrame inf, outf, hostf;
            CHECK(gst_video_frame_map(&inf, &in_i, inb, GST_MAP_READ), "map colour in");
            CHECK(gst_video_frame_map(&outf, &out_i, outb, GST_MAP_WRITE), "map gray hip");
            CHECK(gst_video_frame_map(&hostf, &out_i, hostb, GST_MAP_WRITE), "map gray host");
            CHECK(gst_nv_convert_frame_hip(&inf, &outf, &unset, &unset, 0, 0, TRUE) == TRUE,
                  "colour -> GRAY8 hip");
            CHECK(gst_nv_convert_frame(&inf, &hostf, &unset, &unset, 0, 0, TRUE) == TRUE,
                  "colour -> GRAY8 host");
            guint8 got = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&outf, 0))[9];
            char msg[96];
            snprintf(msg, sizeof msg, "HIP %s %d,%d,%d -> GRAY8 luma (got %u)",
                     gst_video_format_to_string(ins[i]), r, g, b, got);
            CHECK(got >= luma - 1.0 && got <= luma + 1.0, msg);
            CHECK(packed_planes_eq(&outf, &hostf, "GRAY8 luma host match"),
                  "HIP GRAY8 luma matches host");
            gst_video_frame_unmap(&inf);
            gst_video_frame_unmap(&outf);
            gst_video_frame_unmap(&hostf);
            gst_buffer_unref(inb);
            gst_buffer_unref(outb);
            gst_buffer_unref(hostb);
        }
}

/* Under memory:NVMM output caps a downstream pool may hand out buffers whose
 * memory is the NvBufSurface descriptor, as DeepStream NVMM buffers are
 * (gst-nvimage/gstnvimagedec.cpp maps the output buffer as an NvBufSurface).
 * The converter writes into that device surface instead of allocating one. */
static void test_element_nvmm_descriptor_output_reused(void)
{
    printf("test element NVMM descriptor output memory\n");
    GstElementFactory *factory = gst_element_factory_find("nvvideoconvert");
    if (factory)
        gst_object_unref(factory);
    else
        CHECK(gst_nvvideoconvert_register(NULL) == TRUE, "register nvvideoconvert");
    GstElement *conv = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(conv != NULL, "factory nvvideoconvert for descriptor output");
    if (!conv)
        return;
    g_object_set(conv, "disable-passthrough", TRUE, "gpu-id", 0, NULL);
    GstCaps *incaps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=64,height=64,framerate=30/1");
    GstCaps *outcaps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=32,height=32,framerate=30/1");
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(conv);
    CHECK(klass->set_caps(GST_BASE_TRANSFORM(conv), incaps, outcaps) == TRUE,
          "set NVMM in/out caps");
    NvBufSurface *src = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 64, 64);
    NvBufSurface *dst = make_dev_surf(NVBUF_COLOR_FORMAT_RGBA, 32, 32);
    CHECK(src && dst, "descriptor test surfaces");
    if (src && dst) {
        CHECK(fill_dev_rgba(src, 10, 200, 30), "fill descriptor input");
        CHECK(fill_dev_rgba(dst, 0, 0, 0), "clear descriptor output");
        GstVideoInfo in_info;
        gst_video_info_set_format(&in_info, GST_VIDEO_FORMAT_RGBA, 64, 64);
        GstBuffer *inb = gst_buffer_new_allocate(NULL, in_info.size, NULL);
        gst_nv_convert_attach_surface(inb, src);
        src = NULL; /* owned by inb */
        GstBuffer *outb =
            gst_buffer_new_wrapped_full(0, dst, sizeof(*dst), 0, sizeof(*dst), NULL, NULL);
        CHECK(klass->transform(GST_BASE_TRANSFORM(conv), inb, outb) == GST_FLOW_OK,
              "convert into descriptor output");
        CHECK(gst_nv_convert_peek_surface(outb) == dst, "output still describes the pool surface");
        guint8 r = 0, g = 0, b = 0, a = 0;
        CHECK(read_dev_rgba_px(dst, 5, 5, &r, &g, &b, &a), "read descriptor output");
        CHECK(g > 150 && r < 50 && a == 255, "converted pixels land in the descriptor surface");
        gst_buffer_unref(outb);
        gst_buffer_unref(inb);
    }
    if (src)
        NvBufSurfaceDestroy(src);
    if (dst)
        NvBufSurfaceDestroy(dst);
    gst_caps_unref(incaps);
    gst_caps_unref(outcaps);
    gst_object_unref(conv);
}

int main(int argc, char **argv)
{
    /* Device 0 on this box is the RX 7900 XT. Hide the 780M (device 1). */
    setenv("HIP_VISIBLE_DEVICES", "0", 1);
    /* The VA state lifetime checks run as their own CTest case so that an
     * unavailable fixture is reported as skipped, not as a pass. */
    gboolean va_state_lifetime_only = argc > 1 && strcmp(argv[1], "va-state-lifetime") == 0;
    gst_init(&argc, &argv);
    /* Run alone, the VA handoff reports through the exit status whether it was
     * exercised: 77 is registered with CTest as this test's skip code. */
    gboolean handoff_only = argc == 2 && strcmp(argv[1], "--va-handoff") == 0;
    gboolean odd_chroma_only = argc == 2 && strcmp(argv[1], "--odd-chroma") == 0;
    if (hip_n() <= 0) {
        printf("SKIP no HIP device\n");
        return va_state_lifetime_only || handoff_only ? 77 : 0;
    }
    if (odd_chroma_only) {
        test_hip_odd_chroma_roundtrip();
        if (g_fail) {
            fprintf(stderr, "%d FAIL\n", g_fail);
            return 1;
        }
        printf("nvvideoconvert gpu odd chroma round trip: ok\n");
        return 0;
    }
    if (va_state_lifetime_only || handoff_only) {
        gboolean ran = va_state_lifetime_only ? test_va_import_state_lifetime()
                                              : test_va_import_completion_handoff();
        if (!ran)
            return 77;
        if (g_fail) {
            fprintf(stderr, "%d FAIL\n", g_fail);
            return 1;
        }
        printf(va_state_lifetime_only ? "nvvideoconvert gpu VA state lifetime: ok\n"
                                      : "nvvideoconvert va handoff: ok\n");
        return 0;
    }
#ifdef __HIP_PLATFORM_AMD__
    {
        hipDeviceProp_t prop;
        if (hipGetDeviceProperties(&prop, 0) == hipSuccess)
            printf("HIP device 0: %s\n", prop.name);
    }
#endif
    CHECK(gst_nv_hip_available() == TRUE, "hip available");
    test_hip_scratch_reuse();
    test_hip_nv12_identity();
    test_hip_odd_chroma_roundtrip();
    test_hip_frame_descriptor_only_under_nvmm();
    test_hip_host_fallback_memcpy_and_match();
    test_hip_device_resident_1080p();
    test_hip_device_nv12_to_rgba_throughput();
    test_va_decoder_to_converter();
    (void)test_va_import_completion_handoff();
    test_va_ready_recycled_pixels();
    test_va_dmabuf_converter();
    test_va_target_same_size_output();
    test_hip_device_nv12_to_rgb();
    test_hip_device_matches_host();
    test_hip_frame_device_qdata_no_host_map();
    test_element_device_no_host_upload();
    test_element_device_resident_three_frames();
    test_element_unified_batch_converts_every_frame();
    test_element_nvmm_descriptor_output_reused();
    test_hip_colour_to_gray8_luma();

    GstVideoInfo in_info, out_info;
    gst_video_info_set_format(&in_info, GST_VIDEO_FORMAT_RGBA, 1920, 1080);
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_RGBA, 1280, 720);
    GstBuffer *inb = make_rgba(1920, 1080, 200, 16, 32);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    GstVideoFrame in_f, out_f;
    CHECK(gst_video_frame_map(&in_f, &in_info, inb, GST_MAP_READ), "map in");
    CHECK(gst_video_frame_map(&out_f, &out_info, outb, GST_MAP_WRITE), "map out");
    GstNvCrop unset = {0, 0, 0, 0, FALSE};
    double t0 = now_ms();
    CHECK(gst_nv_convert_frame_hip(&in_f, &out_f, &unset, &unset, 1, 0, TRUE) == TRUE, "hip scale");
    double ms = now_ms() - t0;
    guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(d[0] > 150 && d[1] < 50, "scaled red-ish");
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    printf("gpu nvvideoconvert HIP 1920x1080→1280x720 RGBA bilinear: %.3f ms\n", ms);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);

    /* NV12 → RGBA (mux/nvinfer path). Y=81 U=90 V=240 ≈ red in BT.601 limited. */
    GstVideoInfo nv_in, rgba_out;
    gst_video_info_set_format(&nv_in, GST_VIDEO_FORMAT_NV12, 1920, 1080);
    gst_video_info_set_format(&rgba_out, GST_VIDEO_FORMAT_RGBA, 1280, 720);
    GstBuffer *nvb = gst_buffer_new_allocate(NULL, nv_in.size, NULL);
    GstBuffer *rgbob = gst_buffer_new_allocate(NULL, rgba_out.size, NULL);
    GstVideoFrame nvf, rgbf;
    CHECK(gst_video_frame_map(&nvf, &nv_in, nvb, GST_MAP_WRITE), "map nv12");
    guint8 *Y = GST_VIDEO_FRAME_PLANE_DATA(&nvf, 0);
    guint8 *UV = GST_VIDEO_FRAME_PLANE_DATA(&nvf, 1);
    gint yp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&nvf, 0);
    gint uvp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&nvf, 1);
    for (int y = 0; y < 1080; y++)
        memset(Y + y * yp, 81, 1920);
    for (int y = 0; y < 540; y++) {
        for (int x = 0; x < 1920; x += 2) {
            UV[y * uvp + x] = 90;
            UV[y * uvp + x + 1] = 240;
        }
    }
    gst_video_frame_unmap(&nvf);
    CHECK(gst_video_frame_map(&nvf, &nv_in, nvb, GST_MAP_READ), "map nv12 r");
    CHECK(gst_video_frame_map(&rgbf, &rgba_out, rgbob, GST_MAP_WRITE), "map rgba out");
    t0 = now_ms();
    CHECK(gst_nv_convert_frame_hip(&nvf, &rgbf, &unset, &unset, 0, 0, TRUE) == TRUE, "nv12→rgba");
    ms = now_ms() - t0;
    guint8 *rd = GST_VIDEO_FRAME_PLANE_DATA(&rgbf, 0);
    CHECK(rd[0] > rd[1] && rd[0] > rd[2], "NV12 red-ish (R max)");
    printf("gpu nvvideoconvert HIP 1920x1080 NV12→1280x720 RGBA: %.3f ms R=%u G=%u B=%u\n", ms,
           rd[0], rd[1], rd[2]);
    gst_video_frame_unmap(&nvf);
    gst_video_frame_unmap(&rgbf);
    gst_buffer_unref(nvb);
    gst_buffer_unref(rgbob);

    /* RGBA → NV12 (encoder path). Host BT.601 limited: R=255 → Y=82 U=90 V=240. */
    GstVideoInfo rgba64, nv64i;
    gst_video_info_set_format(&rgba64, GST_VIDEO_FORMAT_RGBA, 64, 64);
    gst_video_info_set_format(&nv64i, GST_VIDEO_FORMAT_NV12, 64, 64);
    GstBuffer *r64 = make_rgba(64, 64, 255, 0, 0);
    GstBuffer *n64 = gst_buffer_new_allocate(NULL, nv64i.size, NULL);
    GstBuffer *n64h = gst_buffer_new_allocate(NULL, nv64i.size, NULL);
    GstVideoFrame r64f, n64f, n64hf;
    CHECK(gst_video_frame_map(&r64f, &rgba64, r64, GST_MAP_READ), "map rgba64");
    CHECK(gst_video_frame_map(&n64f, &nv64i, n64, GST_MAP_WRITE), "map nv64 hip");
    CHECK(gst_nv_convert_frame_hip(&r64f, &n64f, &unset, &unset, 0, 0, TRUE) == TRUE,
          "rgba→nv12 hip");
    guint8 y0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&n64f, 0))[0];
    guint8 u0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&n64f, 1))[0];
    guint8 v0 = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&n64f, 1))[1];
    CHECK(y0 == 82, "Y BT.601 limited red");
    CHECK(u0 == 90, "U BT.601 limited red");
    CHECK(v0 == 240, "V BT.601 limited red");
    gst_video_frame_unmap(&n64f);
    CHECK(gst_video_frame_map(&n64hf, &nv64i, n64h, GST_MAP_WRITE), "map nv64 host");
    CHECK(gst_nv_convert_frame(&r64f, &n64hf, &unset, &unset, 0, 0, TRUE) == TRUE,
          "rgba→nv12 host");
    CHECK(((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&n64hf, 0))[0] == y0, "HIP Y matches host");
    CHECK(((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&n64hf, 1))[0] == u0, "HIP U matches host");
    CHECK(((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&n64hf, 1))[1] == v0, "HIP V matches host");
    gst_video_frame_unmap(&r64f);
    gst_video_frame_unmap(&n64hf);
    gst_buffer_unref(r64);
    gst_buffer_unref(n64);
    gst_buffer_unref(n64h);

    GstVideoInfo enc_in, enc_out;
    gst_video_info_set_format(&enc_in, GST_VIDEO_FORMAT_RGBA, 1920, 1080);
    gst_video_info_set_format(&enc_out, GST_VIDEO_FORMAT_NV12, 1280, 720);
    GstBuffer *enc_inb = make_rgba(1920, 1080, 255, 0, 0);
    GstBuffer *enc_outb = gst_buffer_new_allocate(NULL, enc_out.size, NULL);
    GstVideoFrame enc_inf, enc_outf;
    CHECK(gst_video_frame_map(&enc_inf, &enc_in, enc_inb, GST_MAP_READ), "map enc rgba");
    CHECK(gst_video_frame_map(&enc_outf, &enc_out, enc_outb, GST_MAP_WRITE), "map enc nv12");
    t0 = now_ms();
    CHECK(gst_nv_convert_frame_hip(&enc_inf, &enc_outf, &unset, &unset, 1, 0, TRUE) == TRUE,
          "rgba→nv12 1080p hip");
    ms = now_ms() - t0;
    guint8 ey = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&enc_outf, 0))[0];
    guint8 eu = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&enc_outf, 1))[0];
    guint8 ev = ((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&enc_outf, 1))[1];
    CHECK(ey > 16 && eu < 128 && ev > 200, "scaled red-ish NV12");
    printf("gpu nvvideoconvert HIP 1920x1080 RGBA→1280x720 NV12: %.3f ms Y=%u U=%u V=%u\n", ms, ey,
           eu, ev);
    gst_video_frame_unmap(&enc_inf);
    gst_video_frame_unmap(&enc_outf);
    gst_buffer_unref(enc_inb);
    gst_buffer_unref(enc_outb);

    test_hip_flip_pairs();
    test_hip_i420_to_rgba();
    test_hip_packed_rgb();
    test_hip_yuv_inverses();
    test_hip_uyvy();

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert gpu: ok\n");
    return 0;
}
