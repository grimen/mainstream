/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsosd (packet B6).
 * Derived from docs/taskpackets/B6-osd-bringup.md + fork gstnvdsosd.c
 * property table BEFORE implementation.
 *
 * v1: in-place GstVideoFilter, video/x-raw RGBA/NV12/BGRx, CPU rectangles
 * from NvDsBatchMeta object/display meta. process-mode default 0 (CPU).
 * GPU (process-mode=1) uses HIP when A3 kernels are linked, else CPU.
 * Batch meta is not mutated.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/check/gstharness.h>
#include "gstnvdsosd.h"
#include "gstnvdsmeta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_osd(void)
{
    GstElement *e = gst_element_factory_make("nvdsosd", NULL);
    CHECK(e != NULL, "factory nvdsosd");
    return e;
}

static GstBuffer *alloc_frame(GstVideoFormat fmt, gint w, gint h, guint8 fill)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf != NULL, "alloc frame");
    gst_buffer_memset(buf, 0, fill, info.size);
    return buf;
}

static GstBuffer *push_frame(GstElement *osd, GstBuffer *in, const char *fmt, int w, int h)
{
    char caps[192];
    g_snprintf(caps, sizeof(caps), "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1", fmt,
               w, h);
    GstHarness *harness = gst_harness_new_with_element(osd, "sink", "src");
    CHECK(harness != NULL, "harness");
    gst_harness_set_caps_str(harness, caps, caps);
    GstFlowReturn fr = gst_harness_push(harness, in);
    CHECK(fr == GST_FLOW_OK, "harness push");
    GstBuffer *out = gst_harness_try_pull(harness);
    CHECK(out != NULL, "harness pull");
    gst_harness_teardown(harness);
    return out;
}

static guint8 plane0_at(GstBuffer *buf, GstVideoFormat fmt, int w, int h, int x, int y, int c)
{
    GstVideoInfo info;
    GstVideoFrame f;
    gst_video_info_set_format(&info, fmt, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ)) {
        CHECK(0, "map plane0");
        return 0;
    }
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    gint cpp = (fmt == GST_VIDEO_FORMAT_NV12) ? 1 : 4;
    guint8 v = p[y * stride + x * cpp + c];
    gst_video_frame_unmap(&f);
    return v;
}

static NvOSD_ColorParams red_opaque(void)
{
    NvOSD_ColorParams c = {1.0, 0.0, 0.0, 1.0};
    return c;
}

static NvOSD_ColorParams white_opaque(void)
{
    NvOSD_ColorParams c = {1.0, 1.0, 1.0, 1.0};
    return c;
}

/* Contract: NvOSD_TextParams origin is top-left of the frame; glyph box is
 * [x_offset, y_offset] .. [x + nchars * font_size, y + font_size]. */
static int count_nonzero_rgb(GstBuffer *buf, GstVideoFormat fmt, int w, int h, int x0, int y0,
                             int x1, int y1)
{
    GstVideoInfo info;
    GstVideoFrame f;
    gst_video_info_set_format(&info, fmt, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ)) {
        CHECK(0, "map nonzero");
        return -1;
    }
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    int n = 0;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > w)
        x1 = w;
    if (y1 > h)
        y1 = h;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            guint8 *px = p + y * stride + x * 4;
            if (px[0] || px[1] || px[2])
                n++;
        }
    }
    gst_video_frame_unmap(&f);
    return n;
}

static NvDsObjectMeta *attach_obj_text(GstBuffer *buf, const char *text, unsigned x, unsigned y,
                                       unsigned font_size, NvOSD_ColorParams color)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->text_params.display_text = g_strdup(text);
    obj->text_params.x_offset = x;
    obj->text_params.y_offset = y;
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = font_size;
    obj->text_params.font_params.font_color = color;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach object text meta");
    return obj;
}

static NvDsDisplayMeta *attach_display_text(GstBuffer *buf, const char *text, unsigned x,
                                            unsigned y, unsigned font_size, NvOSD_ColorParams color)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(batch);
    d->num_labels = 1;
    d->text_params[0].display_text = g_strdup(text);
    d->text_params[0].x_offset = x;
    d->text_params[0].y_offset = y;
    d->text_params[0].font_params.font_name = (char *)"Serif";
    d->text_params[0].font_params.font_size = font_size;
    d->text_params[0].font_params.font_color = color;
    nvds_add_display_meta_to_frame(frame, d);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach display text meta");
    return d;
}

/* Attach one object bbox. Caller keeps batch alive via buffer meta release. */
static NvDsObjectMeta *attach_obj_bbox(GstBuffer *buf, float left, float top, float width,
                                       float height, unsigned border_width, NvOSD_ColorParams color)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->class_id = 7;
    obj->object_id = 42;
    obj->rect_params.left = left;
    obj->rect_params.top = top;
    obj->rect_params.width = width;
    obj->rect_params.height = height;
    obj->rect_params.border_width = border_width;
    obj->rect_params.border_color = color;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach batch meta");
    return obj;
}

static NvDsDisplayMeta *attach_display_bbox(GstBuffer *buf, float left, float top, float width,
                                            float height, unsigned border_width,
                                            NvOSD_ColorParams color)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(batch);
    d->num_rects = 1;
    d->rect_params[0].left = left;
    d->rect_params[0].top = top;
    d->rect_params[0].width = width;
    d->rect_params[0].height = height;
    d->rect_params[0].border_width = border_width;
    d->rect_params[0].border_color = color;
    nvds_add_display_meta_to_frame(frame, d);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach display batch meta");
    return d;
}

static void test_factory(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvDsOsd") == 0, "GType name GstNvDsOsd");
    gst_object_unref(e);
}

static void test_property_names_and_defaults(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    static const char *names[] = {"display-clock",  "display-text",   "display-bbox",
                                  "display-mask",   "clock-font",     "clock-font-size",
                                  "x-clock-offset", "y-clock-offset", "clock-color",
                                  "process-mode",   "gpu-id",         "blur-on-gie-class-ids",
                                  "blur-bbox"};
    for (int i = 0; i < 13; i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }

    gboolean clock = TRUE, text = FALSE, bbox = FALSE, mask = TRUE;
    gchar *font = NULL, *blur_ids = (gchar *)(gpointer)1;
    guint font_size = 0, xoff = 99, yoff = 99, color = 1, gpu = 99, blur = 99;
    gint mode = -1;
    g_object_get(e, "display-clock", &clock, "display-text", &text, "display-bbox", &bbox,
                 "display-mask", &mask, "clock-font", &font, "clock-font-size", &font_size,
                 "x-clock-offset", &xoff, "y-clock-offset", &yoff, "clock-color", &color,
                 "process-mode", &mode, "gpu-id", &gpu, "blur-on-gie-class-ids", &blur_ids,
                 "blur-bbox", &blur, NULL);
    CHECK(clock == FALSE, "display-clock default false");
    CHECK(text == TRUE, "display-text default true");
    CHECK(bbox == TRUE, "display-bbox default true");
    CHECK(mask == FALSE, "display-mask default false (fork init)");
    CHECK(font && g_strcmp0(font, "Serif") == 0, "clock-font default Serif");
    CHECK(font_size == 12, "clock-font-size default 12");
    CHECK(xoff == 0 && yoff == 0, "clock offsets default 0");
    CHECK(mode == 0, "process-mode default 0 (CPU)");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(blur == 0, "blur-bbox default 0");
    CHECK(blur_ids == NULL, "blur-on-gie-class-ids default NULL");
    g_free(font);
    g_free(blur_ids);
    gst_object_unref(e);
}

static void test_process_mode_default_and_set(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    gint mode = -1;
    g_object_get(e, "process-mode", &mode, NULL);
    CHECK(mode == 0, "process-mode default 0");
    g_object_set(e, "process-mode", 1, NULL);
    g_object_get(e, "process-mode", &mode, NULL);
    CHECK(mode == 1, "process-mode accepts 1 (GPU; CPU fallback)");
    gst_object_unref(e);
}

static void test_caps_v1_formats(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstCaps *caps = gst_pad_get_pad_template_caps(sink);
    CHECK(caps != NULL, "sink template caps");
    static const char *fmts[] = {"RGBA", "NV12", "BGRx"};
    for (int i = 0; i < 3; i++) {
        GstCaps *one = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmts[i], "width",
                                           G_TYPE_INT, 64, "height", G_TYPE_INT, 64, "framerate",
                                           GST_TYPE_FRACTION, 30, 1, NULL);
        CHECK(gst_caps_can_intersect(caps, one), fmts[i]);
        gst_caps_unref(one);
    }
    GstCaps *i420 =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420", "width", G_TYPE_INT, 64,
                            "height", G_TYPE_INT, 64, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    CHECK(!gst_caps_can_intersect(caps, i420), "I420 not in v1 caps");
    gst_caps_unref(i420);
    GstCaps *nvmm = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=64,height=64,framerate=30/1");
    CHECK(gst_caps_can_intersect(caps, nvmm), "NVMM RGBA accepted");
    gst_caps_unref(nvmm);
    gst_caps_unref(caps);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static void test_passthrough_without_meta(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    const int w = 32, h = 32;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0x5a);
    gsize n = gst_buffer_get_size(in);
    guint8 *before = g_malloc(n);
    gst_buffer_extract(in, 0, before, n);
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        guint8 *after = g_malloc(n);
        gst_buffer_extract(out, 0, after, n);
        CHECK(memcmp(before, after, n) == 0, "no meta: pixels unchanged");
        g_free(after);
        gst_buffer_unref(out);
    }
    g_free(before);
    gst_object_unref(e);
}

static void test_bbox_draw_changes_pixels_and_meta_unchanged(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    const int w = 64, h = 64;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    NvDsObjectMeta *obj = attach_obj_bbox(in, 8.f, 8.f, 16.f, 16.f, 2, red_opaque());
    float left = obj->rect_params.left, top = obj->rect_params.top;
    float width = obj->rect_params.width, height = obj->rect_params.height;
    unsigned bw = obj->rect_params.border_width;
    gint class_id = obj->class_id;
    guint64 object_id = obj->object_id;

    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        /* outside the box stays black */
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 0, 0, 0) == 0, "outside R");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 0, 0, 1) == 0, "outside G");
        /* border is opaque red */
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 8, 8, 0) == 255, "border R");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 8, 8, 1) == 0, "border G");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 8, 8, 2) == 0, "border B");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 9, 8, 0) == 255, "border width 2");

        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        CHECK(batch != NULL, "batch meta still attached");
        CHECK(batch->num_frames_in_batch == 1, "num_frames unchanged");
        NvDsFrameMeta *frame = batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        CHECK(frame != NULL, "frame meta present");
        CHECK(frame->num_obj_meta == 1, "num_obj_meta unchanged");
        NvDsObjectMeta *o2 = frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(o2 != NULL, "object meta present");
        CHECK(o2->rect_params.left == left && o2->rect_params.top == top, "rect origin unchanged");
        CHECK(o2->rect_params.width == width && o2->rect_params.height == height,
              "rect size unchanged");
        CHECK(o2->rect_params.border_width == bw, "border_width unchanged");
        CHECK(o2->class_id == class_id && o2->object_id == object_id, "ids unchanged");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_display_meta_rect(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    const int w = 32, h = 32;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    NvDsDisplayMeta *d = attach_display_bbox(in, 4.f, 4.f, 8.f, 8.f, 1, red_opaque());
    guint nrect = d->num_rects;
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 4, 4, 0) == 255, "display-meta border R");
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsDisplayMeta *d2 =
            frame && frame->display_meta_list ? frame->display_meta_list->data : NULL;
        CHECK(d2 && d2->num_rects == nrect, "display-meta num_rects unchanged");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_display_bbox_false_is_identity(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "display-bbox", FALSE, NULL);
    const int w = 32, h = 32;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0x11);
    attach_obj_bbox(in, 8.f, 8.f, 8.f, 8.f, 2, red_opaque());
    gsize n = gst_buffer_get_size(in);
    guint8 *before = g_malloc(n);
    gst_buffer_extract(in, 0, before, n);
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        guint8 *after = g_malloc(n);
        gst_buffer_extract(out, 0, after, n);
        CHECK(memcmp(before, after, n) == 0, "display-bbox=false: no draw");
        g_free(after);
        gst_buffer_unref(out);
    }
    g_free(before);
    gst_object_unref(e);
}

static void test_gpu_mode_still_draws_cpu(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "process-mode", 1, NULL);
    const int w = 32, h = 32;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    attach_obj_bbox(in, 2.f, 2.f, 8.f, 8.f, 1, red_opaque());
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 2, 2, 0) == 255,
              "process-mode=1 CPU fallback still draws");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_nv12_bbox_changes_y(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    const int w = 32, h = 32;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_NV12, w, h, 16);
    attach_obj_bbox(in, 8.f, 8.f, 8.f, 8.f, 2, red_opaque());
    GstBuffer *out = push_frame(e, in, "NV12", w, h);
    if (out) {
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_NV12, w, h, 0, 0, 0) == 16, "NV12 outside Y");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_NV12, w, h, 8, 8, 0) != 16, "NV12 border Y changed");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_bgrx_bbox(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    const int w = 32, h = 32;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_BGRx, w, h, 0);
    attach_obj_bbox(in, 6.f, 6.f, 8.f, 8.f, 1, red_opaque());
    GstBuffer *out = push_frame(e, in, "BGRx", w, h);
    if (out) {
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_BGRx, w, h, 6, 6, 0) == 0, "BGRx border B");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_BGRx, w, h, 6, 6, 1) == 0, "BGRx border G");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_BGRx, w, h, 6, 6, 2) == 255, "BGRx border R");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_cpu_object_text_draws(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "process-mode", 0, "display-bbox", FALSE, "display-text", TRUE, NULL);
    const int w = 64, h = 64;
    const unsigned x = 8, y = 8, fs = 8;
    const char *label = "TEST";
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    attach_obj_text(in, label, x, y, fs, white_opaque());
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        int box_x1 = (int)(x + (unsigned)strlen(label) * fs);
        int box_y1 = (int)(y + fs);
        int inside =
            count_nonzero_rgb(out, GST_VIDEO_FORMAT_RGBA, w, h, (int)x, (int)y, box_x1, box_y1);
        int outside = count_nonzero_rgb(out, GST_VIDEO_FORMAT_RGBA, w, h, 0, 0, 6, 6);
        CHECK(inside > 0, "CPU object text: glyph box has pixels");
        CHECK(outside == 0, "CPU object text: origin corner blank");
        CHECK(plane0_at(out, GST_VIDEO_FORMAT_RGBA, w, h, 0, 0, 0) == 0, "CPU text (0,0) R");
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *o2 = frame && frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(o2 && o2->text_params.display_text &&
                  strcmp(o2->text_params.display_text, label) == 0,
              "CPU text_params.display_text unchanged");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_cpu_display_text_false_is_identity(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "process-mode", 0, "display-bbox", FALSE, "display-text", FALSE, NULL);
    const int w = 64, h = 64;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    attach_obj_text(in, "TEST", 8, 8, 8, white_opaque());
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        int n = count_nonzero_rgb(out, GST_VIDEO_FORMAT_RGBA, w, h, 0, 0, w, h);
        CHECK(n == 0, "display-text=false: no glyphs");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_cpu_display_meta_label(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "process-mode", 0, "display-bbox", FALSE, "display-text", TRUE, NULL);
    const int w = 64, h = 64;
    const unsigned x = 4, y = 4, fs = 8;
    const char *label = "HI";
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    NvDsDisplayMeta *d = attach_display_text(in, label, x, y, fs, white_opaque());
    guint nlab = d->num_labels;
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        int inside = count_nonzero_rgb(out, GST_VIDEO_FORMAT_RGBA, w, h, (int)x, (int)y,
                                       (int)(x + (unsigned)strlen(label) * fs), (int)(y + fs));
        CHECK(inside > 0, "CPU display-meta label: glyph box has pixels");
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsDisplayMeta *d2 =
            frame && frame->display_meta_list ? frame->display_meta_list->data : NULL;
        CHECK(d2 && d2->num_labels == nlab, "display-meta num_labels unchanged");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_cpu_instance_mask(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "process-mode", 0, "display-bbox", FALSE, "display-text", FALSE, "display-mask",
                 TRUE, NULL);
    const int w = 64, h = 64;
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, w, h, 0);
    NvDsObjectMeta *obj = attach_obj_bbox(in, 8, 8, 16, 16, 1, red_opaque());
    float values[16];
    for (int i = 0; i < 16; i++)
        values[i] = 1.0f;
    obj->mask_params.data = g_memdup2(values, sizeof(values));
    obj->mask_params.size = sizeof(values);
    obj->mask_params.width = 4;
    obj->mask_params.height = 4;
    obj->mask_params.threshold = 0.5f;
    GstBuffer *out = push_frame(e, in, "RGBA", w, h);
    if (out) {
        CHECK(count_nonzero_rgb(out, GST_VIDEO_FORMAT_RGBA, w, h, 8, 8, 24, 24) > 0,
              "instance mask pixels inside bbox");
        CHECK(count_nonzero_rgb(out, GST_VIDEO_FORMAT_RGBA, w, h, 0, 0, 8, 8) == 0,
              "instance mask stays inside bbox");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_native_metadata_trace(void)
{
    GstElement *e = make_osd();
    if (!e)
        return;
    g_object_set(e, "name", "nvosd0", "process-mode", 0, NULL);
    char path[] = "/tmp/nvdsosd-trace-XXXXXX";
    int fd = g_mkstemp(path);
    CHECK(fd >= 0, "temporary trace");
    if (fd >= 0)
        close(fd);
    unlink(path);
    g_setenv("PARALLEL_INFERENCE_TRACE_PATH", path, TRUE);
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    NvDsObjectMeta *obj = attach_obj_text(in, "TEST", 8, 8, 8, white_opaque());
    obj->unique_component_id = 7;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(in);
    NvDsFrameMeta *frame = batch->frame_meta_list->data;
    frame->frame_num = 3;
    frame->source_id = 2;
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    if (out)
        gst_buffer_unref(out);
    g_unsetenv("PARALLEL_INFERENCE_TRACE_PATH");
    gchar *trace = NULL;
    CHECK(g_file_get_contents(path, &trace, NULL, NULL), "read native trace");
    if (trace) {
        CHECK(strstr(trace, "OUTPUT\tnvosd0\n") != NULL, "native output marker");
        CHECK(strstr(trace, "RUNTIME\tCAPS\tvideo/x-raw") != NULL, "native caps");
        CHECK(strstr(trace, "RUNTIME\tMEMORY\tblocks=1") != NULL, "native memory");
        CHECK(strstr(trace, "RUNTIME\tPLUGIN\tnvdsosd;plugin=") != NULL, "native plugin");
        CHECK(strstr(trace, "RUNTIME\tDEVICE_PROPERTY\t0") != NULL, "native gpu id");
        CHECK(strstr(trace, "OBJECT\t3\t2\t7\n") != NULL, "native object component");
        g_free(trace);
    }
    unlink(path);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");
    test_factory();
    test_property_names_and_defaults();
    test_process_mode_default_and_set();
    test_caps_v1_formats();
    test_passthrough_without_meta();
    test_bbox_draw_changes_pixels_and_meta_unchanged();
    test_display_meta_rect();
    test_display_bbox_false_is_identity();
    test_gpu_mode_still_draws_cpu();
    test_nv12_bbox_changes_y();
    test_bgrx_bbox();
    test_cpu_object_text_draws();
    test_cpu_display_text_false_is_identity();
    test_cpu_display_meta_label();
    test_cpu_instance_mask();
    test_native_metadata_trace();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd: all checks passed\n");
    return 0;
}
