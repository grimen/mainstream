/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP nvvideoconvert. SKIP when no HIP device.
 * Contract: gst_nv_convert_frame_hip RGBA↔RGBA, NV12→RGBA, RGBA→NV12 (encoder).
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "convert.h"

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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (hip_n() <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nv_hip_available() == TRUE, "hip available");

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
    CHECK(gst_nv_convert_frame(&r64f, &n64hf, &unset, &unset, 0, 0, TRUE) == TRUE, "rgba→nv12 host");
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
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert gpu: ok\n");
    return 0;
}
