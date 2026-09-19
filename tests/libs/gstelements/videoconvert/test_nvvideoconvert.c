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
    static const char *fmts[] = {"NV12", "I420", "RGBA", "BGRx", "RGB", "BGR", "GRAY8"};
    for (int i = 0; i < 7; i++) {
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
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    gst_buffer_unref(inb);
    gst_buffer_unref(outb);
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
    test_nv12_to_rgba_black();
    test_identity_rgba();
    test_vpp_nv12_to_rgba();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert: all checks passed\n");
    return 0;
}
