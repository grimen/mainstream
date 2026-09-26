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
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "convert.h"
#include "nvbufsurface.h"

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
    CHECK(gst_nv_convert_frame_hip_scratch(scratch, &in_f, &out_f, &unset, &unset, 1, 0, TRUE) ==
              TRUE,
          "first 1080p scratch convert");
    guint64 c1 = gst_nv_hip_malloc_count();
    CHECK(c1 > c0, "first 1080p hipMalloc");
    guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(d[0] > 150 && d[1] < 50, "scratch convert red-ish");

    CHECK(gst_nv_convert_frame_hip_scratch(scratch, &in_f, &out_f, &unset, &unset, 1, 0, TRUE) ==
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

    GstCaps *caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT, 64,
                            "height", G_TYPE_INT, 64, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (hip_n() <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nv_hip_available() == TRUE, "hip available");
    test_hip_scratch_reuse();
    test_hip_host_fallback_memcpy_and_match();
    test_hip_device_resident_1080p();
    test_hip_device_nv12_to_rgb();
    test_hip_device_matches_host();
    test_hip_frame_device_qdata_no_host_map();
    test_element_device_no_host_upload();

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

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert gpu: ok\n");
    return 0;
}
