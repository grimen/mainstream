/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvvideoconvert (packet B2).
 * Derived from DESIGN.md §5 / DS 9.1 gst-nvvideoconvert property table
 * BEFORE implementation.
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvvideoconvert.h"
#include "convert.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_conv(void)
{
    GstElement *e = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(e != NULL, "factory nvvideoconvert");
    return e;
}

static void test_element_name_and_klass(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    const gchar *name = G_OBJECT_TYPE_NAME(e);
    CHECK(g_strcmp0(name, "GstNvVideoConvert") == 0, "GType name");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    gint mem = -1, interp = -1, compute = -1, flip = -1, copy = -1;
    guint gpu = 99, outbufs = 0;
    gboolean bl = TRUE, odd = FALSE, contig = TRUE, nopass = TRUE;
    gchar *src = NULL, *dst = NULL;
    g_object_get(e, "nvbuf-memory-type", &mem, "interpolation-method", &interp, "compute-hw",
                 &compute, "gpu-id", &gpu, "output-buffers", &outbufs, "bl-output", &bl,
                 "flip-method", &flip, "allow-odd-crop", &odd, "contiguous-buffers", &contig,
                 "disable-passthrough", &nopass, "copy-hw", &copy, "src-crop", &src, "dest-crop",
                 &dst, NULL);
    CHECK(mem == 0, "nvbuf-memory-type default 0");
    CHECK(interp == 6, "interpolation-method default 6");
    CHECK(compute == 0, "compute-hw default 0");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(outbufs == 4, "output-buffers default 4");
    CHECK(bl == FALSE, "bl-output default false");
    CHECK(flip == 0, "flip-method default 0");
    CHECK(odd == TRUE, "allow-odd-crop default true");
    CHECK(contig == FALSE, "contiguous-buffers default false");
    CHECK(nopass == FALSE, "disable-passthrough default false");
    CHECK(copy == 1, "copy-hw default 1 (GPU)");
    CHECK(src && src[0] == '\0', "src-crop default empty");
    CHECK(dst && dst[0] == '\0', "dest-crop default empty");
    g_free(src);
    g_free(dst);
    gst_object_unref(e);
}

static void test_all_thirteen_properties_exist(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    static const char *names[] = {"nvbuf-memory-type",
                                  "src-crop",
                                  "dest-crop",
                                  "interpolation-method",
                                  "compute-hw",
                                  "gpu-id",
                                  "output-buffers",
                                  "bl-output",
                                  "flip-method",
                                  "allow-odd-crop",
                                  "contiguous-buffers",
                                  "disable-passthrough",
                                  "copy-hw"};
    for (int i = 0; i < 13; i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    gst_object_unref(e);
}

static void test_crop_parse(void)
{
    GstNvCrop c;
    CHECK(gst_nv_parse_crop("", &c) && !c.set, "empty unset");
    CHECK(gst_nv_parse_crop("0:0:0:0", &c) && !c.set, "zeros unset");
    CHECK(gst_nv_parse_crop("20:40:150:100", &c) && c.set && c.left == 20 && c.top == 40 &&
              c.width == 150 && c.height == 100,
          "src-crop example");
    CHECK(!gst_nv_parse_crop("nope", &c), "reject garbage");
    CHECK(!gst_nv_parse_crop("1:2:3", &c), "reject short");
    CHECK(!gst_nv_parse_crop("1:2:3:4junk", &c), "reject crop trailing text");
    CHECK(!gst_nv_parse_crop("1:2:3:4:5", &c), "reject extra crop field");
    CHECK(!gst_nv_parse_crop("-1:2:3:4", &c), "reject negative crop origin");
    CHECK(!gst_nv_parse_crop("1:2:0:4", &c), "reject zero crop width");
    CHECK(!gst_nv_parse_crop("2147483648:2:3:4", &c), "reject crop origin above gint");
    CHECK(!gst_nv_parse_crop("1:2:999999999999999999999:4", &c), "reject crop width above gint");
    CHECK(!gst_nv_parse_crop(" 1:2:3:4", &c), "reject crop leading whitespace");
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "src-crop", "20:40:150:100", "dest-crop", "1:2:3:4", NULL);
    gchar *s = NULL, *d = NULL;
    g_object_get(e, "src-crop", &s, "dest-crop", &d, NULL);
    CHECK(g_strcmp0(s, "20:40:150:100") == 0, "src-crop roundtrip");
    CHECK(g_strcmp0(d, "1:2:3:4") == 0, "dest-crop roundtrip");
    g_free(s);
    g_free(d);
    gst_object_unref(e);
}

static void test_enum_ranges(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "nvbuf-memory-type", 2, "interpolation-method", 1, "compute-hw", 2,
                 "flip-method", 7, "copy-hw", 2, "gpu-id", 1, "output-buffers", 8, NULL);
    gint mem = 0, interp = 0, compute = 0, flip = 0, copy = 0;
    guint gpu = 0, ob = 0;
    g_object_get(e, "nvbuf-memory-type", &mem, "interpolation-method", &interp, "compute-hw",
                 &compute, "flip-method", &flip, "copy-hw", &copy, "gpu-id", &gpu, "output-buffers",
                 &ob, NULL);
    CHECK(mem == 2 && interp == 1 && compute == 2 && flip == 7 && copy == 2, "enum set");
    CHECK(gpu == 1 && ob == 8, "uint set");
    gst_object_unref(e);
}

static void test_caps_v1_formats(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstCaps *caps = gst_pad_get_pad_template_caps(sink);
    CHECK(caps != NULL, "sink caps");
    static const char *fmts[] = {"NV12", "I420", "RGBA", "BGRx", "RGB", "BGR", "GRAY8", "UYVY"};
    for (int i = 0; i < 8; i++) {
        GstCaps *one = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmts[i], "width",
                                           G_TYPE_INT, 64, "height", G_TYPE_INT, 64, "framerate",
                                           GST_TYPE_FRACTION, 30, 1, NULL);
        CHECK(gst_caps_can_intersect(caps, one), fmts[i]);
        gst_caps_unref(one);
    }
    gst_caps_unref(caps);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static void test_memory_feature_scaling_caps(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstCaps *va_in = gst_caps_from_string(
        "video/x-raw(memory:VAMemory),format=NV12,width=64,height=48,framerate=30/1");
    GstCaps *raw_scaled =
        gst_caps_from_string("video/x-raw,format=RGBA,width=32,height=24,framerate=30/1");
    GstCaps *dma_scaled = gst_caps_from_string(
        "video/x-raw(memory:DMABuf),format=RGBA,width=32,height=24,framerate=30/1");
    GstCaps *nvmm_scaled = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=32,height=24,framerate=30/1");
    GstCaps *offered = klass->transform_caps(GST_BASE_TRANSFORM(e), GST_PAD_SINK, va_in, NULL);
    CHECK(offered && gst_caps_can_intersect(offered, raw_scaled), "VA input offers scaled raw");
    CHECK(offered && gst_caps_can_intersect(offered, dma_scaled), "VA input offers scaled DMABuf");
    CHECK(offered && gst_caps_can_intersect(offered, nvmm_scaled), "VA input offers scaled NVMM");
    GstCaps *reverse = klass->transform_caps(GST_BASE_TRANSFORM(e), GST_PAD_SRC, raw_scaled, NULL);
    CHECK(reverse && gst_caps_can_intersect(reverse, va_in),
          "scaled raw output queries upstream VAMemory");
    GstCaps *dma_drm =
        gst_caps_from_string("video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=NV12,"
                             "width=64,height=48,framerate=30/1");
    GstCaps *dma_offer =
        klass->transform_caps(GST_BASE_TRANSFORM(e), GST_PAD_SINK, dma_drm, raw_scaled);
    CHECK(dma_offer && gst_caps_can_intersect(dma_offer, raw_scaled),
          "DMA_DRM input offers scaled raw output");
    g_object_set(e, "flip-method", 5, NULL);
    GstCaps *rotated = klass->transform_caps(GST_BASE_TRANSFORM(e), GST_PAD_SINK, va_in, NULL);
    gint rotated_w = 0, rotated_h = 0;
    if (rotated && gst_caps_get_size(rotated) > 0) {
        const GstStructure *first = gst_caps_get_structure(rotated, 0);
        gst_structure_get_int(first, "width", &rotated_w);
        gst_structure_get_int(first, "height", &rotated_h);
    }
    CHECK(rotated_w == 48 && rotated_h == 64, "diagonal flip prefers transposed dimensions");
    gst_caps_unref(va_in);
    gst_caps_unref(raw_scaled);
    gst_caps_unref(dma_scaled);
    gst_caps_unref(nvmm_scaled);
    gst_caps_unref(dma_drm);
    if (offered)
        gst_caps_unref(offered);
    if (reverse)
        gst_caps_unref(reverse);
    if (dma_offer)
        gst_caps_unref(dma_offer);
    if (rotated)
        gst_caps_unref(rotated);
    gst_object_unref(e);
}

static void test_dma_drm_frame_size(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstCaps *dmabuf =
        gst_caps_from_string("video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=NV12,"
                             "width=64,height=48,framerate=30/1");
    GstCaps *rgba =
        gst_caps_from_string("video/x-raw,format=RGBA,width=32,height=24,framerate=30/1");
    gsize size = 0;
    CHECK(klass->get_unit_size(GST_BASE_TRANSFORM(e), dmabuf, &size) && size == 64 * 48 * 3 / 2,
          "DMA_DRM NV12 frame resolves to plane size");
    CHECK(klass->set_caps(GST_BASE_TRANSFORM(e), dmabuf, rgba), "DMA_DRM NV12 sets converter caps");
    gst_caps_unref(dmabuf);
    gst_caps_unref(rgba);
    gst_object_unref(e);
}

static void test_runtime_passthrough_properties(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GstBaseTransform *base = GST_BASE_TRANSFORM(e);
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstCaps *large =
        gst_caps_from_string("video/x-raw,format=RGBA,width=64,height=48,framerate=30/1");
    GstCaps *small =
        gst_caps_from_string("video/x-raw,format=RGBA,width=32,height=24,framerate=30/1");
    CHECK(klass->set_caps(base, large, small), "set scaled caps");
    g_object_set(e, "disable-passthrough", TRUE, NULL);
    g_object_set(e, "disable-passthrough", FALSE, NULL);
    CHECK(!gst_base_transform_is_passthrough(base), "property does not bypass scaling");
    CHECK(klass->set_caps(base, large, large), "set matching caps");
    CHECK(gst_base_transform_is_passthrough(base), "matching caps pass through");
    g_object_set(e, "src-crop", "2:2:16:16", NULL);
    CHECK(!gst_base_transform_is_passthrough(base), "runtime crop disables passthrough");
    g_object_set(e, "src-crop", "", NULL);
    CHECK(gst_base_transform_is_passthrough(base), "clearing crop restores passthrough");
    g_object_set(e, "flip-method", 4, NULL);
    CHECK(!gst_base_transform_is_passthrough(base), "runtime flip disables passthrough");
    gst_caps_unref(large);
    gst_caps_unref(small);
    gst_object_unref(e);
}

static void fill_nv12_y(GstVideoFrame *f, guint8 y)
{
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    for (gint row = 0; row < h; row++)
        memset(p + row * stride, y, (size_t)w);
    guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
    gint uvstride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
    for (gint row = 0; row < h / 2; row++)
        memset(uv + row * uvstride, 128, (size_t)w);
}

static void test_nv12_to_rgba_black(void)
{
    GstVideoInfo in_i, out_i;
    gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_NV12, 16, 16);
    gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_RGBA, 16, 16);
    GstBuffer *inb = gst_buffer_new_allocate(NULL, in_i.size, NULL);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
    GstVideoFrame in_f, out_f;
    CHECK(gst_video_frame_map(&in_f, &in_i, inb, GST_MAP_WRITE), "map in");
    fill_nv12_y(&in_f, 16); /* limited-range black */
    gst_video_frame_unmap(&in_f);
    CHECK(gst_video_frame_map(&in_f, &in_i, inb, GST_MAP_READ), "map in r");
    CHECK(gst_video_frame_map(&out_f, &out_i, outb, GST_MAP_WRITE), "map out");
    GstNvCrop z = {0};
    CHECK(gst_nv_convert_frame(&in_f, &out_f, &z, &z, 6, 0, TRUE), "convert");
    guint8 *px = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(px[0] < 16 && px[1] < 16 && px[2] < 16, "black -> RGB near 0");
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
}

static void test_identity_rgba(void)
{
    GstVideoInfo inf;
    gst_video_info_set_format(&inf, GST_VIDEO_FORMAT_RGBA, 8, 8);
    GstBuffer *inb = gst_buffer_new_allocate(NULL, inf.size, NULL);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, inf.size, NULL);
    GstVideoFrame in_f, out_f;
    gst_video_frame_map(&in_f, &inf, inb, GST_MAP_WRITE);
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&in_f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&in_f, 0);
    for (gint y = 0; y < 8; y++)
        for (gint x = 0; x < 8; x++) {
            guint8 *px = p + y * stride + x * 4;
            px[0] = (guint8)(x * 30);
            px[1] = 10;
            px[2] = 20;
            px[3] = 255;
        }
    gst_video_frame_unmap(&in_f);
    gst_video_frame_map(&in_f, &inf, inb, GST_MAP_READ);
    gst_video_frame_map(&out_f, &inf, outb, GST_MAP_WRITE);
    GstNvCrop z = {0};
    CHECK(gst_nv_convert_frame(&in_f, &out_f, &z, &z, 0, 0, TRUE), "rgba identity");
    guint8 *o = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(o[0] == 0 && o[4] == 30, "rgba copied");
    GstNvCrop huge = {.left = 4, .top = 0, .width = G_MAXINT, .height = 8, .set = TRUE};
    CHECK(gst_nv_convert_frame(&in_f, &out_f, &huge, &z, 0, 0, TRUE),
          "oversized src-crop clamps to frame");
    CHECK(o[0] == 120, "oversized crop starts at requested in-frame pixel");
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
}

static void test_vpp_nv12_to_rgba(void)
{
    if (!gst_nv_vpp_available()) {
        printf("SKIP: VA VPP not available (cpu-ci / no render node)\n");
        return;
    }
    GstVideoInfo in_i, out_i;
    gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_NV12, 64, 64);
    gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_RGBA, 64, 64);
    GstBuffer *inb = gst_buffer_new_allocate(NULL, in_i.size, NULL);
    GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
    GstVideoFrame in_f, out_f;
    CHECK(gst_video_frame_map(&in_f, &in_i, inb, GST_MAP_WRITE), "vpp map in");
    fill_nv12_y(&in_f, 16);
    gst_video_frame_unmap(&in_f);
    CHECK(gst_video_frame_map(&in_f, &in_i, inb, GST_MAP_READ), "vpp map in r");
    CHECK(gst_video_frame_map(&out_f, &out_i, outb, GST_MAP_WRITE), "vpp map out");
    GstNvCrop z = {0};
    CHECK(gst_nv_convert_frame_vpp(&in_f, &out_f, &z, &z, 6, 0, TRUE), "vpp convert");
    guint8 *px = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
    CHECK(px[0] < 32 && px[1] < 32 && px[2] < 32, "vpp black -> RGB near 0");
    GstNvCrop oversized = {.left = 4, .top = 0, .width = G_MAXINT, .height = 64, .set = TRUE};
    CHECK(gst_nv_convert_frame_vpp(&in_f, &out_f, &oversized, &z, 6, 0, TRUE),
          "vpp clamps oversized crop before VA region");
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
}

/* The converter advertises scale support, so downstream fixed-size caps
 * must negotiate a different size from the upstream frame. */
/* UYVY is one plane, macropixel U Y0 V Y1. Pre-change sample_rgb returns RGB 0
 * and store_rgb writes nothing, so these checks fail on the unchanged converter. */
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
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const guint8 *px = p + y * stride + x * 4;
            if (px[0] | px[1] | px[2])
                return 0;
        }
    }
    return 1;
}

static int uyvy_plane_is_zero(const GstVideoFrame *f)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    const guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w * 2; x++) {
            if (p[y * stride + x])
                return 0;
        }
    }
    return 1;
}

static int nv12_planes_differ(const GstVideoFrame *a, const GstVideoFrame *b)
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
                return 1;
    for (int y = 0; y < h / 2; y++)
        for (int x = 0; x < w; x++)
            if (ua[y * uva + x] != ub[y * uvb + x])
                return 1;
    return 0;
}

static void test_uyvy_host(void)
{
    GstNvCrop z = {0};

    /* Bright UYVY must not sample as RGB 0. */
    {
        GstVideoInfo in_i, out_i;
        gst_video_info_set_format(&in_i, GST_VIDEO_FORMAT_UYVY, 8, 4);
        gst_video_info_set_format(&out_i, GST_VIDEO_FORMAT_RGBA, 8, 4);
        GstBuffer *inb = gst_buffer_new_allocate(NULL, in_i.size, NULL);
        GstBuffer *outb = gst_buffer_new_allocate(NULL, out_i.size, NULL);
        GstVideoFrame in_f, out_f;
        CHECK(gst_video_frame_map(&in_f, &in_i, inb, GST_MAP_WRITE), "map uyvy rgba in");
        fill_uyvy_pattern(&in_f);
        gst_video_frame_unmap(&in_f);
        CHECK(gst_video_frame_map(&in_f, &in_i, inb, GST_MAP_READ), "map uyvy rgba r");
        CHECK(gst_video_frame_map(&out_f, &out_i, outb, GST_MAP_WRITE), "map uyvy rgba out");
        CHECK(gst_nv_convert_frame(&in_f, &out_f, &z, &z, 0, 0, TRUE), "UYVY→RGBA host");
        CHECK(!rgba_rgb_is_zero(&out_f), "UYVY→RGBA is not the pre-change zero RGB frame");
        gst_video_frame_unmap(&in_f);
        gst_video_frame_unmap(&out_f);
        gst_buffer_unref(inb);
        gst_buffer_unref(outb);
    }

    /* UYVY→NV12 must differ from converting RGB 0 (the pre-change sample). */
    {
        GstVideoInfo uy_i, nv_i, rgba_i;
        gst_video_info_set_format(&uy_i, GST_VIDEO_FORMAT_UYVY, 8, 4);
        gst_video_info_set_format(&nv_i, GST_VIDEO_FORMAT_NV12, 8, 4);
        gst_video_info_set_format(&rgba_i, GST_VIDEO_FORMAT_RGBA, 8, 4);
        GstBuffer *uyb = gst_buffer_new_allocate(NULL, uy_i.size, NULL);
        GstBuffer *nvb = gst_buffer_new_allocate(NULL, nv_i.size, NULL);
        GstBuffer *blackb = gst_buffer_new_allocate(NULL, rgba_i.size, NULL);
        GstBuffer *zeronv = gst_buffer_new_allocate(NULL, nv_i.size, NULL);
        GstVideoFrame uyf, nvf, blackf, zeronvf;
        CHECK(gst_video_frame_map(&uyf, &uy_i, uyb, GST_MAP_WRITE), "map uyvy nv in");
        fill_uyvy_pattern(&uyf);
        gst_video_frame_unmap(&uyf);
        CHECK(gst_video_frame_map(&uyf, &uy_i, uyb, GST_MAP_READ), "map uyvy nv r");
        CHECK(gst_video_frame_map(&nvf, &nv_i, nvb, GST_MAP_WRITE), "map uyvy nv out");
        CHECK(gst_video_frame_map(&blackf, &rgba_i, blackb, GST_MAP_WRITE), "map zero rgba");
        memset(GST_VIDEO_FRAME_PLANE_DATA(&blackf, 0), 0,
               (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&blackf, 0) * 4);
        gst_video_frame_unmap(&blackf);
        CHECK(gst_video_frame_map(&blackf, &rgba_i, blackb, GST_MAP_READ), "map zero rgba r");
        CHECK(gst_video_frame_map(&zeronvf, &nv_i, zeronv, GST_MAP_WRITE), "map zero nv");
        CHECK(gst_nv_convert_frame(&uyf, &nvf, &z, &z, 0, 0, TRUE), "UYVY→NV12 host");
        CHECK(gst_nv_convert_frame(&blackf, &zeronvf, &z, &z, 0, 0, TRUE), "RGB0→NV12 host");
        CHECK(nv12_planes_differ(&nvf, &zeronvf), "UYVY→NV12 is not the RGB-0 frame");
        gst_video_frame_unmap(&uyf);
        gst_video_frame_unmap(&nvf);
        gst_video_frame_unmap(&blackf);
        gst_video_frame_unmap(&zeronvf);
        gst_buffer_unref(uyb);
        gst_buffer_unref(nvb);
        gst_buffer_unref(blackb);
        gst_buffer_unref(zeronv);
    }

    /* NV12→UYVY must write the plane (pre-change store_rgb is a no-op). */
    {
        GstVideoInfo nv_i, uy_i;
        gst_video_info_set_format(&nv_i, GST_VIDEO_FORMAT_NV12, 16, 8);
        gst_video_info_set_format(&uy_i, GST_VIDEO_FORMAT_UYVY, 16, 8);
        GstBuffer *nvb = gst_buffer_new_allocate(NULL, nv_i.size, NULL);
        GstBuffer *uyb = gst_buffer_new_allocate(NULL, uy_i.size, NULL);
        GstVideoFrame nvf, uyf;
        CHECK(gst_video_frame_map(&nvf, &nv_i, nvb, GST_MAP_WRITE), "map nv uy in");
        fill_nv12_y(&nvf, 81);
        {
            guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&nvf, 1);
            gint uvp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&nvf, 1);
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 16; x += 2) {
                    uv[y * uvp + x] = 90;
                    uv[y * uvp + x + 1] = 240;
                }
        }
        gst_video_frame_unmap(&nvf);
        CHECK(gst_video_frame_map(&nvf, &nv_i, nvb, GST_MAP_READ), "map nv uy r");
        CHECK(gst_video_frame_map(&uyf, &uy_i, uyb, GST_MAP_WRITE), "map nv uy out");
        memset(GST_VIDEO_FRAME_PLANE_DATA(&uyf, 0), 0,
               (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&uyf, 0) * 8);
        CHECK(gst_nv_convert_frame(&nvf, &uyf, &z, &z, 0, 0, TRUE), "NV12→UYVY host");
        CHECK(!uyvy_plane_is_zero(&uyf), "NV12→UYVY is not the untouched zero plane");
        gst_video_frame_unmap(&nvf);
        gst_video_frame_unmap(&uyf);
        gst_buffer_unref(nvb);
        gst_buffer_unref(uyb);
    }

    /* RGBA→UYVY must write the plane. */
    {
        GstVideoInfo rgba_i, uy_i;
        gst_video_info_set_format(&rgba_i, GST_VIDEO_FORMAT_RGBA, 16, 8);
        gst_video_info_set_format(&uy_i, GST_VIDEO_FORMAT_UYVY, 16, 8);
        GstBuffer *rgbb = gst_buffer_new_allocate(NULL, rgba_i.size, NULL);
        GstBuffer *uyb = gst_buffer_new_allocate(NULL, uy_i.size, NULL);
        GstVideoFrame rgbf, uyf;
        CHECK(gst_video_frame_map(&rgbf, &rgba_i, rgbb, GST_MAP_WRITE), "map rgba uy in");
        {
            guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&rgbf, 0);
            gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&rgbf, 0);
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 16; x++) {
                    guint8 *px = p + y * stride + x * 4;
                    px[0] = (guint8)(x * 15 + 8);
                    px[1] = (guint8)(y * 20 + 4);
                    px[2] = 40;
                    px[3] = 255;
                }
        }
        gst_video_frame_unmap(&rgbf);
        CHECK(gst_video_frame_map(&rgbf, &rgba_i, rgbb, GST_MAP_READ), "map rgba uy r");
        CHECK(gst_video_frame_map(&uyf, &uy_i, uyb, GST_MAP_WRITE), "map rgba uy out");
        memset(GST_VIDEO_FRAME_PLANE_DATA(&uyf, 0), 0,
               (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&uyf, 0) * 8);
        CHECK(gst_nv_convert_frame(&rgbf, &uyf, &z, &z, 0, 0, TRUE), "RGBA→UYVY host");
        CHECK(!uyvy_plane_is_zero(&uyf), "RGBA→UYVY is not the untouched zero plane");
        gst_video_frame_unmap(&rgbf);
        gst_video_frame_unmap(&uyf);
        gst_buffer_unref(rgbb);
        gst_buffer_unref(uyb);
    }
}

static void test_pipeline_scaling_negotiation(void)
{
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;

    pipe = gst_parse_launch("videotestsrc num-buffers=2 pattern=black ! "
                            "video/x-raw,format=RGBA,width=64,height=48,framerate=30/1 ! "
                            "nvvideoconvert ! "
                            "video/x-raw,format=RGBA,width=32,height=24,framerate=30/1 ! "
                            "fakesink sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "parse scaling pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "scaling pipeline enters PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "scaling pipeline terminates");
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *pipeline_error = NULL;
            gchar *debug = NULL;
            gst_message_parse_error(msg, &pipeline_error, &debug);
            fprintf(stderr, "scaling pipeline: %s (%s)\n",
                    pipeline_error ? pipeline_error->message : "unknown", debug ? debug : "");
            g_clear_error(&pipeline_error);
            g_free(debug);
        }
        CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "scaling pipeline reaches EOS");
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

static void test_pipeline_unconstrained_size(void)
{
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *sinkpad;
    GstBus *bus;
    GstMessage *msg;
    GstCaps *caps;
    gint width = 0, height = 0;

    pipe = gst_parse_launch("videotestsrc num-buffers=2 pattern=black ! "
                            "video/x-raw,format=RGBA,width=64,height=48,framerate=30/1 ! "
                            "nvvideoconvert ! fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "parse unconstrained converter pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
          "unconstrained converter pipeline reaches EOS");
    caps = sinkpad ? gst_pad_get_current_caps(sinkpad) : NULL;
    if (caps && gst_caps_get_size(caps)) {
        const GstStructure *st = gst_caps_get_structure(caps, 0);
        gst_structure_get_int(st, "width", &width);
        gst_structure_get_int(st, "height", &height);
    }
    CHECK(width == 64 && height == 48, "unconstrained converter keeps input dimensions");
    if (caps)
        gst_caps_unref(caps);
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

/* A 4:2:0 chroma plane of an odd-sized frame holds ceil(n/2) samples per
 * axis (GStreamer's NV12/I420 layout: the last chroma row and column cover a
 * single luma row and column). The helpers that size every host<->device and
 * host<->VA plane copy must report the whole plane. */
static void check_plane(GstVideoFormat fmt, gint w, gint h, guint plane, gint rows, gint row_bytes)
{
    GstVideoInfo info;
    char tag[96];
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *b = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    CHECK(gst_video_frame_map(&f, &info, b, GST_MAP_READ), "map plane extent frame");
    snprintf(tag, sizeof tag, "%s %dx%d plane %u rows", gst_video_format_to_string(fmt), w, h,
             plane);
    CHECK(gst_nv_frame_plane_rows(&f, plane) == rows, tag);
    snprintf(tag, sizeof tag, "%s %dx%d plane %u row bytes", gst_video_format_to_string(fmt), w, h,
             plane);
    CHECK(gst_nv_frame_plane_row_bytes(&f, plane) == row_bytes, tag);
    snprintf(tag, sizeof tag, "%s %dx%d plane %u bytes", gst_video_format_to_string(fmt), w, h,
             plane);
    gsize bytes = (gsize)GST_VIDEO_FRAME_PLANE_STRIDE(&f, plane) * (gsize)rows;
    CHECK(gst_nv_frame_plane_bytes(&f, plane) == bytes, tag);
    snprintf(tag, sizeof tag, "%s %dx%d plane %u lies inside the buffer",
             gst_video_format_to_string(fmt), w, h, plane);
    CHECK(GST_VIDEO_INFO_PLANE_OFFSET(&info, plane) + bytes <= info.size, tag);
    gst_video_frame_unmap(&f);
    gst_buffer_unref(b);
}

static void test_odd_chroma_plane_extent(void)
{
    /* NV12: interleaved UV, two bytes per chroma sample. */
    check_plane(GST_VIDEO_FORMAT_NV12, 33, 17, 0, 17, 33);
    check_plane(GST_VIDEO_FORMAT_NV12, 33, 17, 1, 9, 34);
    check_plane(GST_VIDEO_FORMAT_NV12, 17, 33, 1, 17, 18);
    check_plane(GST_VIDEO_FORMAT_NV12, 1, 1, 1, 1, 2);
    check_plane(GST_VIDEO_FORMAT_NV12, 32, 16, 1, 8, 32);
    /* I420: separate U and V planes, one byte per chroma sample. */
    check_plane(GST_VIDEO_FORMAT_I420, 33, 17, 0, 17, 33);
    check_plane(GST_VIDEO_FORMAT_I420, 33, 17, 1, 9, 17);
    check_plane(GST_VIDEO_FORMAT_I420, 33, 17, 2, 9, 17);
    check_plane(GST_VIDEO_FORMAT_I420, 17, 33, 1, 17, 9);
    check_plane(GST_VIDEO_FORMAT_I420, 17, 33, 2, 17, 9);
    check_plane(GST_VIDEO_FORMAT_I420, 32, 16, 2, 8, 16);
    /* Packed RGBA: one plane, four bytes per pixel. */
    check_plane(GST_VIDEO_FORMAT_RGBA, 17, 33, 0, 33, 68);

    /* A plane the format does not have spans nothing. */
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 33, 17);
    GstBuffer *b = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    CHECK(gst_video_frame_map(&f, &info, b, GST_MAP_READ), "map NV12 for a missing plane");
    CHECK(gst_nv_frame_plane_rows(&f, 2) == 0, "NV12 has no plane 2 rows");
    CHECK(gst_nv_frame_plane_row_bytes(&f, 2) == 0, "NV12 has no plane 2 row bytes");
    CHECK(gst_nv_frame_plane_bytes(&f, 2) == 0, "NV12 has no plane 2 bytes");
    gst_video_frame_unmap(&f);
    gst_buffer_unref(b);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvvideoconvert_register(NULL), "register");
    test_element_name_and_klass();
    test_all_thirteen_properties_exist();
    test_property_defaults();
    test_crop_parse();
    test_enum_ranges();
    test_caps_v1_formats();
    test_memory_feature_scaling_caps();
    test_dma_drm_frame_size();
    test_runtime_passthrough_properties();
    test_nv12_to_rgba_black();
    test_odd_chroma_plane_extent();
    test_uyvy_host();
    test_identity_rgba();
    test_vpp_nv12_to_rgba();
    test_pipeline_scaling_negotiation();
    test_pipeline_unconstrained_size();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert: all checks passed\n");
    return 0;
}
