/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd CPU drawing contracts beyond the basics in test_nvdsosd.c.
 * Derived from the frozen display-meta structures (nvll_osd_struct.h,
 * nvdsmeta.h): NvOSD_RectParams border/bg colour/has_bg_color, NvOSD_TextParams
 * with set_bg_clr/text_bg_clr, NvOSD_MaskParams threshold/size, the
 * MAX_ELEMENTS_IN_DISPLAY_META array bound, and the Gst-nvdsosd property table.
 * Colours are 0..1 per channel; drawing blends with the colour's alpha.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/video/gstvideofilter.h>
#include <gst/check/gstharness.h>
#include "gstnvdsosd.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta_schema.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define W 64
#define H 64

static GstElement *make_osd(void)
{
    GstElement *e = gst_element_factory_make("nvdsosd", NULL);
    CHECK(e != NULL, "factory nvdsosd");
    return e;
}

static GstBuffer *rgba_frame(guint8 r, guint8 g, guint8 b)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, W, H);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstMapInfo map;
    gst_buffer_map(buf, &map, GST_MAP_WRITE);
    for (gsize i = 0; i < map.size; i += 4) {
        map.data[i] = r;
        map.data[i + 1] = g;
        map.data[i + 2] = b;
        map.data[i + 3] = 255;
    }
    gst_buffer_unmap(buf, &map);
    return buf;
}

static NvDsFrameMeta *attach_frame(GstBuffer *buf)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach batch meta");
    return frame;
}

static NvDsObjectMeta *add_obj(NvDsFrameMeta *frame, float left, float top, float width,
                               float height)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(frame->base_meta.batch_meta);
    obj->rect_params.left = left;
    obj->rect_params.top = top;
    obj->rect_params.width = width;
    obj->rect_params.height = height;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    return obj;
}

static NvDsDisplayMeta *add_display(NvDsFrameMeta *frame)
{
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(frame->base_meta.batch_meta);
    nvds_add_display_meta_to_frame(frame, d);
    return d;
}

static GstHarness *harness_for(GstElement *osd)
{
    char caps[160];
    g_snprintf(caps, sizeof(caps), "video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1", W,
               H);
    GstHarness *h = gst_harness_new_with_element(osd, "sink", "src");
    gst_harness_set_caps_str(h, caps, caps);
    return h;
}

static GstBuffer *run(GstElement *osd, GstBuffer *in)
{
    GstHarness *h = harness_for(osd);
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push");
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "pull");
    gst_harness_teardown(h);
    return out;
}

typedef struct {
    guint8 r, g, b, a;
} Px;

static Px px_at(GstBuffer *buf, int x, int y)
{
    Px p = {0, 0, 0, 0};
    GstMapInfo map;
    if (!buf || !gst_buffer_map(buf, &map, GST_MAP_READ))
        return p;
    const guint8 *s = map.data + (y * W + x) * 4;
    p.r = s[0];
    p.g = s[1];
    p.b = s[2];
    p.a = s[3];
    gst_buffer_unmap(buf, &map);
    return p;
}

static gboolean px_is(GstBuffer *buf, int x, int y, guint8 r, guint8 g, guint8 b)
{
    Px p = px_at(buf, x, y);
    return p.r == r && p.g == g && p.b == b;
}

static int count_px(GstBuffer *buf, int x0, int y0, int x1, int y1, guint8 r, guint8 g, guint8 b)
{
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            n += px_is(buf, x, y, r, g, b);
    return n;
}

static gboolean near(int v, int want)
{
    return v >= want - 1 && v <= want + 1;
}

static NvOSD_ColorParams rgba_c(double r, double g, double b, double a)
{
    NvOSD_ColorParams c = {r, g, b, a};
    return c;
}

/* has_bg_color fills the box with bg_color blended by its alpha; the border
 * is drawn over the fill; outside the box nothing changes. */
static void test_rect_background_fill(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(100, 100, 100);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *obj = add_obj(frame, 10, 10, 20, 20);
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color = rgba_c(1, 0, 0, 1);
    obj->rect_params.has_bg_color = 1;
    obj->rect_params.bg_color = rgba_c(0, 0, 1, 0.5);
    GstBuffer *out = run(e, in);
    Px inner = px_at(out, 20, 20);
    CHECK(near(inner.r, 50) && near(inner.g, 50) && near(inner.b, 177), "bg blended 50%");
    CHECK(px_is(out, 10, 10, 255, 0, 0) && px_is(out, 11, 11, 255, 0, 0), "border over the fill");
    CHECK(px_is(out, 29, 29, 255, 0, 0), "border on the far corner");
    CHECK(px_is(out, 9, 20, 100, 100, 100) && px_is(out, 30, 20, 100, 100, 100),
          "outside the box unchanged");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* border_width 0 with a background: fill only. */
static void test_rect_fill_without_border(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_rects = 1;
    d->rect_params[0].left = 4;
    d->rect_params[0].top = 4;
    d->rect_params[0].width = 8;
    d->rect_params[0].height = 8;
    d->rect_params[0].border_width = 0;
    d->rect_params[0].border_color = rgba_c(1, 0, 0, 1);
    d->rect_params[0].has_bg_color = 1;
    d->rect_params[0].bg_color = rgba_c(0, 1, 0, 1);
    GstBuffer *out = run(e, in);
    CHECK(count_px(out, 4, 4, 12, 12, 0, 255, 0) == 64, "whole box filled green, no border");
    CHECK(count_px(out, 0, 0, W, H, 0, 0, 0) == W * H - 64, "nothing outside the box");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* A border wider than half the box covers the box without leaking outside;
 * a transparent border and an empty box draw nothing. */
static void test_rect_border_extremes(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *wide = add_obj(frame, 4, 4, 6, 6);
    wide->rect_params.border_width = 50;
    wide->rect_params.border_color = rgba_c(1, 1, 1, 1);
    NvDsObjectMeta *clear = add_obj(frame, 20, 20, 10, 10);
    clear->rect_params.border_width = 3;
    clear->rect_params.border_color = rgba_c(1, 0, 0, 0);
    NvDsObjectMeta *empty = add_obj(frame, 40, 40, 0, 10);
    empty->rect_params.border_width = 2;
    empty->rect_params.border_color = rgba_c(0, 1, 0, 1);
    NvDsObjectMeta *thin = add_obj(frame, 40, 50, 6, 2);
    thin->rect_params.border_width = 1;
    thin->rect_params.border_color = rgba_c(0, 0, 1, 1);
    GstBuffer *out = run(e, in);
    CHECK(count_px(out, 4, 4, 10, 10, 255, 255, 255) == 36, "wide border fills the box");
    CHECK(count_px(out, 0, 0, W, H, 255, 255, 255) == 36, "wide border stays in the box");
    CHECK(count_px(out, 20, 20, 30, 30, 0, 0, 0) == 100, "alpha 0 border invisible");
    CHECK(count_px(out, 38, 38, 44, 50, 0, 0, 0) == 6 * 12, "zero-width box draws nothing");
    CHECK(count_px(out, 40, 50, 46, 52, 0, 0, 255) == 12, "2px-high box is two border rows");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* Colour components outside 0..1 saturate. */
static void test_color_saturates(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(77, 77, 77);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *obj = add_obj(frame, 2, 2, 4, 4);
    obj->rect_params.border_width = 1;
    obj->rect_params.border_color = rgba_c(3.0, -2.0, 0.0, 1.5);
    GstBuffer *out = run(e, in);
    Px p = px_at(out, 2, 2);
    CHECK(p.r == 255 && p.g == 0 && p.b == 0 && p.a == 255, "colour saturates to 0..255");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* Boxes partly outside the frame draw their visible part only. */
static void test_rect_clipped_to_frame(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *tl = add_obj(frame, -6, -6, 14, 14);
    tl->rect_params.border_width = 1;
    tl->rect_params.border_color = rgba_c(1, 0, 0, 1);
    NvDsObjectMeta *br = add_obj(frame, W - 4, H - 4, 30, 30);
    br->rect_params.border_width = 1;
    br->rect_params.border_color = rgba_c(0, 1, 0, 1);
    NvDsObjectMeta *off = add_obj(frame, W + 10, 5, 10, 10);
    off->rect_params.border_width = 2;
    off->rect_params.border_color = rgba_c(0, 0, 1, 1);
    GstBuffer *out = run(e, in);
    CHECK(px_is(out, 7, 3, 255, 0, 0) && px_is(out, 3, 7, 255, 0, 0),
          "top-left box: right and bottom edges visible");
    CHECK(px_is(out, 4, 4, 0, 0, 0), "top-left box interior untouched");
    CHECK(px_is(out, W - 4, H - 2, 0, 255, 0) && px_is(out, W - 2, H - 4, 0, 255, 0),
          "bottom-right box: left and top edges visible");
    CHECK(count_px(out, 0, 0, W, H, 0, 0, 255) == 0, "box fully off-frame draws nothing");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* rect_params/text_params are MAX_ELEMENTS_IN_DISPLAY_META arrays: a larger
 * count draws the 16 entries that exist and nothing else. */
static void test_display_meta_counts_bounded(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_rects = MAX_ELEMENTS_IN_DISPLAY_META + 40;
    d->num_labels = MAX_ELEMENTS_IN_DISPLAY_META + 40;
    for (int i = 0; i < MAX_ELEMENTS_IN_DISPLAY_META; i++) {
        d->rect_params[i].left = (float)(i * 4);
        d->rect_params[i].top = 0;
        d->rect_params[i].width = 2;
        d->rect_params[i].height = 2;
        d->rect_params[i].border_width = 1;
        d->rect_params[i].border_color = rgba_c(1, 0, 0, 1);
        d->text_params[i].display_text = g_strdup("#");
        d->text_params[i].x_offset = (unsigned)(i * 4);
        d->text_params[i].y_offset = 32;
        d->text_params[i].font_params.font_name = (char *)"builtin";
        d->text_params[i].font_params.font_size = 4;
        d->text_params[i].font_params.font_color = rgba_c(0, 1, 0, 1);
    }
    GstBuffer *out = run(e, in);
    int rects = 0, labels = 0;
    for (int i = 0; i < MAX_ELEMENTS_IN_DISPLAY_META; i++) {
        rects += count_px(out, i * 4, 0, i * 4 + 2, 2, 255, 0, 0) == 4;
        labels += count_px(out, i * 4, 32, i * 4 + 4, 36, 0, 255, 0) > 0;
    }
    CHECK(rects == MAX_ELEMENTS_IN_DISPLAY_META, "all 16 rects drawn");
    CHECK(labels == MAX_ELEMENTS_IN_DISPLAY_META, "all 16 labels drawn");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* NvOSD_TextParams set_bg_clr paints text_bg_clr behind the label box. */
static void test_text_background(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, NULL);
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *obj = add_obj(frame, 0, 0, 1, 1);
    obj->text_params.display_text = g_strdup("  ");
    obj->text_params.x_offset = 8;
    obj->text_params.y_offset = 6;
    obj->text_params.font_params.font_name = (char *)"builtin";
    obj->text_params.font_params.font_size = 8;
    obj->text_params.font_params.font_color = rgba_c(1, 1, 1, 1);
    obj->text_params.set_bg_clr = 1;
    obj->text_params.text_bg_clr = rgba_c(0, 0, 1, 1);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_labels = 1;
    d->text_params[0].display_text = g_strdup("##");
    d->text_params[0].x_offset = 8;
    d->text_params[0].y_offset = 30;
    d->text_params[0].font_params.font_name = (char *)"builtin";
    d->text_params[0].font_params.font_size = 8;
    d->text_params[0].font_params.font_color = rgba_c(1, 1, 1, 1);
    d->text_params[0].set_bg_clr = 1;
    d->text_params[0].text_bg_clr = rgba_c(1, 0, 0, 1);
    GstBuffer *out = run(e, in);
    CHECK(count_px(out, 8, 6, 24, 14, 0, 0, 255) == 16 * 8, "object label background box");
    CHECK(count_px(out, 0, 0, W, 29, 0, 0, 255) == 16 * 8, "background only on the label box");
    int bg = count_px(out, 8, 30, 24, 38, 255, 0, 0);
    int fg = count_px(out, 8, 30, 24, 38, 255, 255, 255);
    CHECK(bg > 0 && fg > 0 && bg + fg == 16 * 8, "glyphs drawn over the label background");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* Labels the built-in glyph set cannot render, and empty labels, are skipped;
 * other labels still draw. */
static void test_unrenderable_labels_skipped(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_labels = 3;
    const char *texts[] = {"\xC3\xA9t\xC3\xA9", "", "#"};
    for (int i = 0; i < 3; i++) {
        d->text_params[i].display_text = g_strdup(texts[i]);
        d->text_params[i].x_offset = (unsigned)(i * 20);
        d->text_params[i].y_offset = 4;
        d->text_params[i].font_params.font_name = (char *)"builtin";
        d->text_params[i].font_params.font_size = 8;
        d->text_params[i].font_params.font_color = rgba_c(1, 1, 1, 1);
        d->text_params[i].set_bg_clr = 1;
        d->text_params[i].text_bg_clr = rgba_c(0, 0, 1, 1);
    }
    GstBuffer *out = run(e, in);
    CHECK(count_px(out, 0, 0, 40, H, 0, 0, 0) == 40 * H, "unrenderable and empty labels skipped");
    CHECK(count_px(out, 40, 4, 48, 12, 255, 255, 255) > 0, "valid label still drawn");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

static void set_mask(NvDsObjectMeta *obj, const float *values, guint mw, guint mh, guint bytes,
                     float threshold)
{
    obj->mask_params.data = g_memdup2(values, (gsize)mw * mh * sizeof(float));
    obj->mask_params.size = bytes;
    obj->mask_params.width = mw;
    obj->mask_params.height = mh;
    obj->mask_params.threshold = threshold;
}

/* NvOSD_MaskParams: values above threshold are mask, scaled to the bbox; the
 * overlay is translucent. A buffer smaller than width*height floats is not read. */
static void test_mask_threshold_and_size(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, "display-text", FALSE, "display-mask", TRUE, NULL);
    GstBuffer *in = rgba_frame(100, 100, 100);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *obj = add_obj(frame, 8, 8, 16, 8);
    obj->rect_params.border_color = rgba_c(1, 0, 0, 1);
    const float halves[2] = {0.9f, 0.2f};
    set_mask(obj, halves, 2, 1, sizeof(halves), 0.3f);
    NvDsObjectMeta *small = add_obj(frame, 40, 40, 8, 8);
    small->rect_params.border_color = rgba_c(0, 1, 0, 1);
    const float ones[4] = {1, 1, 1, 1};
    set_mask(small, ones, 2, 2, sizeof(float) * 3, 0.5f);
    NvDsObjectMeta *nomask = add_obj(frame, 40, 20, 8, 8);
    nomask->rect_params.border_color = rgba_c(0, 0, 1, 1);
    GstBuffer *out = run(e, in);
    Px on = px_at(out, 10, 10);
    CHECK(on.r > 100 && on.r < 255 && on.g < 100, "above threshold: translucent mask colour");
    CHECK(count_px(out, 16, 8, 24, 16, 100, 100, 100) == 64, "below threshold: untouched");
    CHECK(count_px(out, 8, 8, 16, 16, 100, 100, 100) == 0, "mask half fully covered");
    CHECK(count_px(out, 40, 40, 48, 48, 100, 100, 100) == 64, "short mask buffer not drawn");
    CHECK(count_px(out, 40, 20, 48, 28, 100, 100, 100) == 64, "object without mask untouched");
    CHECK(count_px(out, 0, 0, W, H, 100, 100, 100) == W * H - 64, "nothing outside the mask");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* process-mode=1 still renders instance masks (GPU path or CPU fallback). */
static void test_mask_in_gpu_mode(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "process-mode", 1, "display-bbox", FALSE, "display-text", FALSE, "display-mask",
                 TRUE, NULL);
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *obj = add_obj(frame, 4, 4, 8, 8);
    obj->rect_params.border_color = rgba_c(0, 1, 0, 1);
    const float ones[4] = {1, 1, 1, 1};
    set_mask(obj, ones, 2, 2, sizeof(ones), 0.5f);
    GstBuffer *out = run(e, in);
    CHECK(count_px(out, 4, 4, 12, 12, 0, 0, 0) == 0, "mask drawn in process-mode=1");
    CHECK(count_px(out, 0, 0, W, H, 0, 0, 0) == W * H - 64, "mask stays in its box");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* Every Gst-nvdsosd property set is read back. */
static void test_property_round_trip(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-clock", TRUE, "clock-font", "Monospace", "clock-font-size", 20,
                 "x-clock-offset", 11, "y-clock-offset", 13, "clock-color", 0xff0000ffu, "gpu-id",
                 3, "blur-on-gie-class-ids", "1:2;3:4", "blur-bbox", 2, "display-mask", TRUE, NULL);
    gboolean clock = FALSE, mask = FALSE;
    gchar *font = NULL, *blur_ids = NULL;
    guint size = 0, x = 0, y = 0, color = 0, gpu = 0, blur = 0;
    g_object_get(e, "display-clock", &clock, "clock-font", &font, "clock-font-size", &size,
                 "x-clock-offset", &x, "y-clock-offset", &y, "clock-color", &color, "gpu-id", &gpu,
                 "blur-on-gie-class-ids", &blur_ids, "blur-bbox", &blur, "display-mask", &mask,
                 NULL);
    CHECK(clock == TRUE && mask == TRUE, "booleans read back");
    CHECK(g_strcmp0(font, "Monospace") == 0, "clock-font read back");
    CHECK(size == 20 && x == 11 && y == 13, "clock size and offsets read back");
    CHECK(color == 0xff0000ffu, "clock-color read back");
    CHECK(gpu == 3, "gpu-id read back");
    CHECK(g_strcmp0(blur_ids, "1:2;3:4") == 0 && blur == 2, "blur settings read back");
    g_free(font);
    g_free(blur_ids);
    g_object_set(e, "clock-font", NULL, "blur-on-gie-class-ids", NULL, NULL);
    g_object_get(e, "clock-font", &font, "blur-on-gie-class-ids", &blur_ids, NULL);
    CHECK(g_strcmp0(font, "Serif") == 0, "unset clock-font is the default font");
    CHECK(blur_ids == NULL, "blur ids can be cleared");
    g_free(font);
    gst_object_unref(e);
}

/* The filter neither scales nor converts: input and output share one
 * supported format and size. */
static void test_set_info_contract(void)
{
    GstElement *e = make_osd();
    GstVideoFilterClass *k = GST_VIDEO_FILTER_GET_CLASS(e);
    GstVideoInfo a, b;
    gst_video_info_set_format(&a, GST_VIDEO_FORMAT_RGBA, 32, 32);
    gst_video_info_set_format(&b, GST_VIDEO_FORMAT_NV12, 32, 32);
    CHECK(!k->set_info(GST_VIDEO_FILTER(e), NULL, &a, NULL, &b), "format change refused");
    gst_video_info_set_format(&b, GST_VIDEO_FORMAT_RGBA, 32, 16);
    CHECK(!k->set_info(GST_VIDEO_FILTER(e), NULL, &a, NULL, &b), "height change refused");
    gst_video_info_set_format(&b, GST_VIDEO_FORMAT_RGBA, 16, 32);
    CHECK(!k->set_info(GST_VIDEO_FILTER(e), NULL, &a, NULL, &b), "width change refused");
    gst_video_info_set_format(&a, GST_VIDEO_FORMAT_I420, 32, 32);
    gst_video_info_set_format(&b, GST_VIDEO_FORMAT_I420, 32, 32);
    CHECK(!k->set_info(GST_VIDEO_FILTER(e), NULL, &a, NULL, &b), "I420 refused");
    static const GstVideoFormat ok[] = {GST_VIDEO_FORMAT_RGBA, GST_VIDEO_FORMAT_NV12,
                                        GST_VIDEO_FORMAT_BGRx};
    for (int i = 0; i < 3; i++) {
        gst_video_info_set_format(&a, ok[i], 32, 32);
        gst_video_info_set_format(&b, ok[i], 32, 32);
        CHECK(k->set_info(GST_VIDEO_FILTER(e), NULL, &a, NULL, &b), "supported format accepted");
    }
    gst_object_unref(e);
}

static gboolean caps_has_feature(GstCaps *caps, const char *feature, gboolean want)
{
    for (guint i = 0; i < gst_caps_get_size(caps); i++) {
        GstCapsFeatures *f = gst_caps_get_features(caps, i);
        gboolean has = f && gst_caps_features_contains(f, feature);
        if (has == want)
            return TRUE;
    }
    return FALSE;
}

/* Caps negotiation: unconstrained peers get the full template (NVMM and
 * system memory); a system-memory display peer must not strip memory:NVMM
 * from the sink side, so a tee'd infer branch can stay on NVMM. */
static void test_transform_caps_contract(void)
{
    GstElement *e = make_osd();
    GstBaseTransformClass *k = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstBaseTransform *bt = GST_BASE_TRANSFORM(e);
    GstCaps *any = gst_caps_new_any();
    GstCaps *out = k->transform_caps(bt, GST_PAD_SINK, any, NULL);
    CHECK(caps_has_feature(out, "memory:NVMM", TRUE), "ANY maps to template with NVMM");
    CHECK(caps_has_feature(out, "memory:NVMM", FALSE), "ANY maps to template with system memory");
    gst_caps_unref(out);
    gst_caps_unref(any);

    GstCaps *sys =
        gst_caps_from_string("video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    GstCaps *filter = gst_caps_from_string("video/x-raw,format=RGBA");
    out = k->transform_caps(bt, GST_PAD_SRC, sys, filter);
    CHECK(caps_has_feature(out, "memory:NVMM", TRUE), "system-memory filter keeps sink NVMM");
    CHECK(caps_has_feature(out, "memory:NVMM", FALSE), "system memory also offered");
    GstStructure *s0 = gst_caps_get_structure(out, 0);
    gint width = 0;
    CHECK(s0 && gst_structure_get_int(s0, "width", &width) && width == 64, "size follows src");
    gst_caps_unref(out);
    gst_caps_unref(filter);

    GstCaps *nv12 = gst_caps_from_string("video/x-raw,format=NV12");
    out = k->transform_caps(bt, GST_PAD_SRC, sys, nv12);
    CHECK(gst_caps_is_empty(out), "filter with another format leaves nothing");
    gst_caps_unref(out);
    gst_caps_unref(nv12);
    gst_caps_unref(sys);
    gst_object_unref(e);
}

static gchar *temp_path(const char *stem)
{
    gchar *path = g_strdup_printf("/tmp/%s-XXXXXX", stem);
    int fd = g_mkstemp(path);
    CHECK(fd >= 0, "temporary file");
    if (fd >= 0)
        close(fd);
    unlink(path);
    return path;
}

/* Native trace: runtime header once per element, one OBJECT line per object
 * per buffer; an unwritable trace path does not disturb drawing. */
static void test_trace_header_once_and_unwritable(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "name", "osdtrace", NULL);
    gchar *path = temp_path("nvdsosd-trace2");
    g_setenv("PARALLEL_INFERENCE_TRACE_PATH", path, TRUE);
    GstHarness *h = harness_for(e);
    for (int i = 0; i < 2; i++) {
        GstBuffer *in = rgba_frame(0, 0, 0);
        NvDsFrameMeta *frame = attach_frame(in);
        frame->frame_num = i;
        add_obj(frame, 1, 1, 2, 2)->unique_component_id = 5;
        CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push traced");
        GstBuffer *out = gst_harness_try_pull(h);
        if (out)
            gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
    gchar *trace = NULL;
    CHECK(g_file_get_contents(path, &trace, NULL, NULL), "read trace");
    if (trace) {
        const char *first = strstr(trace, "OUTPUT\tosdtrace\n");
        CHECK(first != NULL, "header written");
        CHECK(first && strstr(first + 1, "OUTPUT\t") == NULL, "header written once");
        CHECK(strstr(trace, "OBJECT\t0\t0\t5\n") && strstr(trace, "OBJECT\t1\t0\t5\n"),
              "one object line per buffer");
        g_free(trace);
    }
    unlink(path);
    g_free(path);

    g_setenv("PARALLEL_INFERENCE_TRACE_PATH", "/nonexistent-dir-osd/trace.log", TRUE);
    GstElement *e2 = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsObjectMeta *obj = add_obj(attach_frame(in), 2, 2, 4, 4);
    obj->rect_params.border_width = 1;
    obj->rect_params.border_color = rgba_c(1, 0, 0, 1);
    GstBuffer *out = run(e2, in);
    CHECK(px_is(out, 2, 2, 255, 0, 0), "unwritable trace path still draws");
    gst_buffer_unref(out);
    g_unsetenv("PARALLEL_INFERENCE_TRACE_PATH");
    gst_object_unref(e2);
    gst_object_unref(e);
}

static void free_event_msg(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = data;
    NvDsEventMsgMeta *msg = um ? um->user_meta_data : NULL;
    if (msg) {
        g_free(msg->pose.joints);
        g_free(msg);
        um->user_meta_data = NULL;
    }
}

static void add_event_msg(NvDsFrameMeta *frame, NvDsMetaType type, gint frame_id, guint64 track,
                          int joints)
{
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(frame->base_meta.batch_meta);
    NvDsEventMsgMeta *msg = g_new0(NvDsEventMsgMeta, 1);
    msg->frameId = frame_id;
    msg->trackingId = track;
    msg->pose.num_joints = joints;
    msg->pose.joints = joints > 0 ? g_new0(NvDsJoint, joints) : NULL;
    for (int j = 0; j < joints; j++) {
        msg->pose.joints[j].x = 1.5f + (float)j;
        msg->pose.joints[j].y = 2.0f;
        msg->pose.joints[j].z = -3.25f;
        msg->pose.joints[j].confidence = 0.5f;
    }
    um->user_meta_data = msg;
    um->base_meta.meta_type = type;
    um->base_meta.release_func = free_event_msg;
    nvds_add_user_meta_to_frame(frame, um);
}

/* Body-pose trace (consumed by tests/apps/bodypose_3d/run_acceptance.py):
 * one SKELETON line per frame with the display-meta line count, one BROKER
 * line per event message carrying 3D joints. */
static void test_pose_trace(void)
{
    gchar *path = temp_path("nvdsosd-pose");
    g_setenv("BODYPOSE_3D_TRACE_PATH", path, TRUE);
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    frame->frame_num = 9;
    add_display(frame)->num_lines = 2;
    add_display(frame)->num_lines = 3;
    add_event_msg(frame, NVDS_EVENT_MSG_META, 9, 77, 2);
    add_event_msg(frame, NVDS_EVENT_MSG_META, 9, 78, 0);
    add_event_msg(frame, NVDS_USER_META, 9, 79, 1);
    GstBuffer *out = run(e, in);
    gst_buffer_unref(out);
    g_unsetenv("BODYPOSE_3D_TRACE_PATH");
    gchar *trace = NULL;
    CHECK(g_file_get_contents(path, &trace, NULL, NULL), "read pose trace");
    if (trace) {
        CHECK(strstr(trace, "BODYPOSE_3D_SKELETON frame=9 lines=5\n") != NULL, "skeleton line");
        CHECK(strstr(trace, "BODYPOSE_3D_BROKER frame=9 object_id=77 n=2 pose3d="
                            "1.500000,2.000000,-3.250000,0.500000,"
                            "2.500000,2.000000,-3.250000,0.500000\n") != NULL,
              "broker line with joints");
        CHECK(strstr(trace, "object_id=78") == NULL, "message without joints skipped");
        CHECK(strstr(trace, "object_id=79") == NULL, "other user meta skipped");
        g_free(trace);
    }
    unlink(path);
    g_free(path);

    g_setenv("BODYPOSE_3D_TRACE_PATH", "/nonexistent-dir-osd/pose.log", TRUE);
    in = rgba_frame(0, 0, 0);
    attach_frame(in);
    out = run(e, in);
    CHECK(out != NULL, "unwritable pose trace path is harmless");
    if (out)
        gst_buffer_unref(out);
    g_unsetenv("BODYPOSE_3D_TRACE_PATH");
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");
    test_rect_background_fill();
    test_rect_fill_without_border();
    test_rect_border_extremes();
    test_color_saturates();
    test_rect_clipped_to_frame();
    test_display_meta_counts_bounded();
    test_text_background();
    test_unrenderable_labels_skipped();
    test_mask_threshold_and_size();
    test_mask_in_gpu_mode();
    test_property_round_trip();
    test_set_info_contract();
    test_transform_caps_contract();
    test_trace_header_once_and_unwritable();
    test_pose_trace();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_cpu_draw: all checks passed\n");
    return 0;
}
