/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd CPU drawing of the remaining NvOSD shapes and of the display clock.
 *
 * Contract sources:
 *  - includes/nvll_osd_struct.h: NvOSD_LineParams (x1,y1,x2,y2,line_width,
 *    line_color), NvOSD_ArrowParams (arrow_width, arrow_head START_HEAD /
 *    END_HEAD / BOTH_HEAD, arrow_color), NvOSD_CircleParams (xc,yc,radius,
 *    circle_width, circle_color, has_bg_color, bg_color), and
 *    NvOSD_RectParams.rotation_angle ("rotation angle in degrees in case of
 *    OBB").
 *  - Gst-nvdsosd docs (DS_plugin_gst-nvdsosd.html): display-clock,
 *    clock-font, clock-font-size, x/y-clock-offset, clock-color "in the order
 *    0xRGBA"; blur-bbox and blur-on-gie-class-ids "GPU mode only",
 *    format "gie_id,class_id;gie_id,class_id".
 *  - The Apache nvll_osd reference in src/utils/nvll_osd_hip/nvll_osd_int.cpp:
 *    arrow head length is 10% of the arrow length at +/-15 degrees, a CPU
 *    arrow is drawn opaque, circle_width 0 means 2 pixels, the circle
 *    background fills radius-1 over the ring; the cuOSD box blur
 *    (cuosd.h) averages the box scaled to 32x32 with a 7-wide window and
 *    skips mask cells that are 0.
 * Pixel centres are the integer coordinates for lines, arrows and circles.
 */
#include <stdio.h>
#include <string.h>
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

#define W 128
#define H 128

typedef struct {
    guint8 r, g, b;
} Rgb;

static GstElement *make_osd(void)
{
    GstElement *e = gst_element_factory_make("nvdsosd", NULL);
    CHECK(e != NULL, "factory nvdsosd");
    if (e)
        g_object_set(e, "display-text", FALSE, NULL);
    return e;
}

static GstBuffer *frame_fill(GstVideoFormat fmt, guint8 r, guint8 g, guint8 b)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    gst_video_info_set_format(&info, fmt, W, H);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_video_frame_map(&vf, &info, buf, GST_MAP_WRITE);
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
    gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            guint8 *px = p + y * stride + x * 4;
            if (fmt == GST_VIDEO_FORMAT_BGRx) {
                px[0] = b;
                px[1] = g;
                px[2] = r;
            }
            else {
                px[0] = r;
                px[1] = g;
                px[2] = b;
            }
            px[3] = 255;
        }
    gst_video_frame_unmap(&vf);
    return buf;
}

static GstBuffer *rgba_frame(guint8 r, guint8 g, guint8 b)
{
    return frame_fill(GST_VIDEO_FORMAT_RGBA, r, g, b);
}

/* Left half black, right half white. */
static GstBuffer *split_frame(void)
{
    GstBuffer *buf = rgba_frame(0, 0, 0);
    GstMapInfo map;
    gst_buffer_map(buf, &map, GST_MAP_WRITE);
    for (int y = 0; y < H; y++)
        for (int x = W / 2; x < W; x++)
            memset(map.data + (y * W + x) * 4, 255, 3);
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

static NvDsDisplayMeta *add_display(NvDsFrameMeta *frame)
{
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(frame->base_meta.batch_meta);
    nvds_add_display_meta_to_frame(frame, d);
    return d;
}

static NvDsObjectMeta *add_obj(NvDsFrameMeta *frame, float l, float t, float w, float h, gint gie,
                               gint cls)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(frame->base_meta.batch_meta);
    obj->rect_params.left = l;
    obj->rect_params.top = t;
    obj->rect_params.width = w;
    obj->rect_params.height = h;
    obj->unique_component_id = gie;
    obj->class_id = cls;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    return obj;
}

static GstBuffer *run_fmt(GstElement *osd, GstBuffer *in, const char *fmt)
{
    char caps[160];
    g_snprintf(caps, sizeof(caps), "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1", fmt,
               W, H);
    GstHarness *h = gst_harness_new_with_element(osd, "sink", "src");
    gst_harness_set_caps_str(h, caps, caps);
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push");
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "pull");
    gst_harness_teardown(h);
    return out;
}

static GstBuffer *run(GstElement *osd, GstBuffer *in)
{
    return run_fmt(osd, in, "RGBA");
}

static Rgb px(GstBuffer *buf, int x, int y)
{
    Rgb p = {0, 0, 0};
    GstMapInfo map;
    if (!buf || !gst_buffer_map(buf, &map, GST_MAP_READ))
        return p;
    const guint8 *s = map.data + (y * W + x) * 4;
    p.r = s[0];
    p.g = s[1];
    p.b = s[2];
    gst_buffer_unmap(buf, &map);
    return p;
}

static gboolean is(GstBuffer *buf, int x, int y, guint8 r, guint8 g, guint8 b)
{
    Rgb p = px(buf, x, y);
    return p.r == r && p.g == g && p.b == b;
}

static int count(GstBuffer *buf, int x0, int y0, int x1, int y1, guint8 r, guint8 g, guint8 b)
{
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            n += is(buf, x, y, r, g, b);
    return n;
}

static NvOSD_ColorParams col(double r, double g, double b, double a)
{
    NvOSD_ColorParams c = {r, g, b, a};
    return c;
}

/* A line covers the pixels within line_width/2 of the segment; nothing past
 * its end points; line_width 0 draws nothing; colour alpha blends. */
static void test_lines(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_lines = 4;
    d->line_params[0] = (NvOSD_LineParams){10, 20, 100, 20, 3, col(1, 0, 0, 1)};
    d->line_params[1] = (NvOSD_LineParams){0, 40, 127, 127, 1, col(0, 1, 0, 1)};
    d->line_params[2] = (NvOSD_LineParams){10, 110, 100, 110, 0, col(0, 0, 1, 1)};
    d->line_params[3] = (NvOSD_LineParams){60, 70, 100, 70, 1, col(0, 0, 1, 0.5)};
    GstBuffer *out = run(e, in);
    CHECK(is(out, 50, 19, 255, 0, 0) && is(out, 50, 20, 255, 0, 0) && is(out, 50, 21, 255, 0, 0),
          "3-wide horizontal line covers rows 19..21");
    CHECK(is(out, 50, 18, 0, 0, 0) && is(out, 50, 22, 0, 0, 0), "nothing outside the line width");
    CHECK(is(out, 10, 20, 255, 0, 0) && is(out, 100, 20, 255, 0, 0), "end points drawn");
    CHECK(is(out, 8, 20, 0, 0, 0) && is(out, 102, 20, 0, 0, 0), "nothing past the end points");
    /* (0,40)->(127,127): at x=64 the line is at y=40+64*87/127=83.8. */
    CHECK(count(out, 64, 80, 65, 88, 0, 255, 0) >= 1, "diagonal line crosses x=64 near y=84");
    CHECK(count(out, 64, 60, 65, 78, 0, 255, 0) == 0, "diagonal line only near its path");
    CHECK(count(out, 0, 105, W, 116, 0, 0, 255) == 0, "line_width 0 draws nothing");
    Rgb half = px(out, 80, 70);
    CHECK(half.r == 0 && half.g == 0 && half.b >= 126 && half.b <= 128, "line alpha 0.5 blends");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* Lines are display meta: they draw with display-bbox off too, and lines
 * reaching past the frame are clipped. */
static void test_line_clipped(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, NULL);
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_lines = 1;
    d->line_params[0] = (NvOSD_LineParams){100, 64, 5000, 64, 2, col(1, 1, 1, 1)};
    GstBuffer *out = run(e, in);
    CHECK(is(out, 127, 64, 255, 255, 255) && is(out, 110, 64, 255, 255, 255),
          "line clipped at the frame edge");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

static void arrow(NvOSD_ArrowParams *a, NvOSD_Arrow_Head_Direction head)
{
    memset(a, 0, sizeof(*a));
    a->x1 = 10;
    a->y1 = 64;
    a->x2 = 110;
    a->y2 = 64;
    a->arrow_width = 2;
    a->arrow_head = head;
    a->arrow_color = col(1, 1, 0, 0.25);
}

/* Arrow (10,64)->(110,64): shaft plus a head of 10 px barbs at +/-15
 * degrees. (102,66) and (102,62) lie on the end barbs, (18,66) and (18,62)
 * on the start barbs. A CPU arrow ignores colour alpha. */
static void test_arrows(void)
{
    const NvOSD_Arrow_Head_Direction heads[] = {END_HEAD, START_HEAD, BOTH_HEAD};
    for (int i = 0; i < 3; i++) {
        GstElement *e = make_osd();
        GstBuffer *in = rgba_frame(0, 0, 0);
        NvDsFrameMeta *frame = attach_frame(in);
        NvDsDisplayMeta *d = add_display(frame);
        d->num_arrows = 1;
        arrow(&d->arrow_params[0], heads[i]);
        GstBuffer *out = run(e, in);
        gboolean end = heads[i] != START_HEAD;
        gboolean start = heads[i] != END_HEAD;
        CHECK(is(out, 60, 64, 255, 255, 0), "opaque shaft");
        CHECK(is(out, 60, 66, 0, 0, 0), "shaft is 2 wide");
        CHECK(is(out, 102, 66, 255, 255, 0) == end && is(out, 102, 62, 255, 255, 0) == end,
              "end head barbs");
        CHECK(is(out, 18, 66, 255, 255, 0) == start && is(out, 18, 62, 255, 255, 0) == start,
              "start head barbs");
        CHECK(is(out, 112, 64, 0, 0, 0) && is(out, 8, 64, 0, 0, 0), "nothing past the tips");
        gst_buffer_unref(out);
        gst_object_unref(e);
    }
}

/* Ring of circle_width centred on the radius; circle_width 0 means 2; the
 * background fills radius-1 over the ring. */
static void test_circles(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = rgba_frame(0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_circles = 2;
    memset(d->circle_params, 0, 2 * sizeof(NvOSD_CircleParams));
    d->circle_params[0].xc = 40;
    d->circle_params[0].yc = 40;
    d->circle_params[0].radius = 20;
    d->circle_params[0].circle_width = 0;
    d->circle_params[0].circle_color = col(0, 1, 0, 1);
    d->circle_params[1].xc = 90;
    d->circle_params[1].yc = 90;
    d->circle_params[1].radius = 20;
    d->circle_params[1].circle_width = 4;
    d->circle_params[1].circle_color = col(1, 0, 0, 1);
    d->circle_params[1].has_bg_color = 1;
    d->circle_params[1].bg_color = col(0, 0, 1, 1);
    GstBuffer *out = run(e, in);
    CHECK(is(out, 60, 40, 0, 255, 0) && is(out, 40, 20, 0, 255, 0) && is(out, 21, 40, 0, 255, 0),
          "default 2 px ring at the radius");
    CHECK(is(out, 62, 40, 0, 0, 0) && is(out, 40, 40, 0, 0, 0), "no fill, nothing past the ring");
    CHECK(is(out, 90, 90, 0, 0, 255) && is(out, 105, 90, 0, 0, 255), "background inside");
    CHECK(is(out, 111, 90, 255, 0, 0) && is(out, 90, 112, 255, 0, 0), "ring outside radius-1");
    CHECK(is(out, 113, 90, 0, 0, 0), "nothing past the ring width");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* rotation_angle turns the box about its centre. A 60x20 box centred on
 * (64,64) turned 90 degrees covers x 54..74 and y 34..94. */
static void test_rotated_rect(void)
{
    for (int rotated = 0; rotated < 2; rotated++) {
        GstElement *e = make_osd();
        GstBuffer *in = rgba_frame(0, 0, 0);
        NvDsFrameMeta *frame = attach_frame(in);
        NvDsDisplayMeta *d = add_display(frame);
        d->num_rects = 1;
        memset(&d->rect_params[0], 0, sizeof(NvOSD_RectParams));
        d->rect_params[0].left = 34;
        d->rect_params[0].top = 54;
        d->rect_params[0].width = 60;
        d->rect_params[0].height = 20;
        d->rect_params[0].border_width = 2;
        d->rect_params[0].border_color = col(1, 0, 0, 1);
        d->rect_params[0].has_bg_color = 1;
        d->rect_params[0].bg_color = col(0, 0, 1, 1);
        d->rect_params[0].rotation_angle = rotated ? 90.f : 0.f;
        GstBuffer *out = run(e, in);
        CHECK(is(out, 64, 35, 255, 0, 0) == (gboolean)rotated, "border at the turned short edge");
        CHECK(is(out, 55, 64, 255, 0, 0) == (gboolean)rotated, "border at the turned long edge");
        CHECK(is(out, 35, 64, 255, 0, 0) == !rotated, "unturned short edge");
        CHECK(is(out, 64, 40, 0, 0, 255) == (gboolean)rotated, "fill follows the rotation");
        CHECK(is(out, 40, 64, 0, 0, 255) == !rotated, "unturned fill");
        CHECK(is(out, 64, 64, 0, 0, 255), "centre filled either way");
        CHECK(is(out, 30, 30, 0, 0, 0), "outside untouched");
        gst_buffer_unref(out);
        gst_object_unref(e);
    }
}

static int count_colour(GstBuffer *buf, guint8 r, guint8 g, guint8 b)
{
    return count(buf, 0, 0, W, H, r, g, b);
}

/* display-clock draws the local time at the clock offsets in clock-color
 * (0xRRGGBBAA), whatever display-text says. Off by default. */
static void test_clock(void)
{
    for (int on = 0; on < 2; on++) {
        GstElement *e = make_osd();
        g_object_set(e, "clock-font", "builtin", "clock-font-size", 8, "x-clock-offset", 4,
                     "y-clock-offset", 100, "clock-color", 0xff0000ffu, NULL);
        if (on)
            g_object_set(e, "display-clock", TRUE, NULL);
        GstBuffer *in = rgba_frame(0, 0, 0);
        attach_frame(in);
        GstBuffer *out = run(e, in);
        int inside = count(out, 4, 100, W, 108, 255, 0, 0);
        CHECK((inside > 20) == (gboolean)on, "clock glyphs in clock-color at the offsets");
        CHECK(count_colour(out, 255, 0, 0) == inside, "clock only inside its text box");
        CHECK(count(out, 0, 0, 4, H, 255, 0, 0) == 0, "nothing left of x-clock-offset");
        gst_buffer_unref(out);
        gst_object_unref(e);
    }
    /* The clock alpha byte blends; alpha 0 hides it. */
    GstElement *e = make_osd();
    g_object_set(e, "display-clock", TRUE, "clock-font", "builtin", "clock-font-size", 8,
                 "clock-color", 0x00ff0000u, NULL);
    GstBuffer *in = rgba_frame(0, 0, 0);
    attach_frame(in);
    GstBuffer *out = run(e, in);
    CHECK(count_colour(out, 0, 0, 0) == W * H, "clock with alpha 0 is invisible");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* A blurred object's box is smoothed: next to the black/white edge the
 * pixels become grey; outside the box nothing changes. */
static GstBuffer *blur_run(const char *ids, guint mode, int process_mode)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, "process-mode", process_mode, "blur-bbox", mode, NULL);
    if (ids)
        g_object_set(e, "blur-on-gie-class-ids", ids, NULL);
    GstBuffer *in = split_frame();
    NvDsFrameMeta *frame = attach_frame(in);
    add_obj(frame, 54, 20, 20, 20, 1, 2); /* gie 1, class 2 */
    add_obj(frame, 54, 80, 20, 20, 1, 3); /* gie 1, class 3 */
    GstBuffer *out = run(e, in);
    gst_object_unref(e);
    return out;
}

static gboolean blurred_at(GstBuffer *out, int top)
{
    Rgb a = px(out, 63, top + 10);
    Rgb b = px(out, 64, top + 10);
    return a.r > 0 && b.r < 255;
}

static void test_blur(void)
{
    GstBuffer *out = blur_run(NULL, 1, 1);
    CHECK(blurred_at(out, 20) && blurred_at(out, 80), "blur-bbox=1 blurs every object");
    CHECK(is(out, 53, 30, 0, 0, 0) && is(out, 74, 30, 255, 255, 255), "outside the box kept");
    CHECK(is(out, 63, 10, 0, 0, 0) && is(out, 64, 10, 255, 255, 255), "above the box kept");
    gst_buffer_unref(out);

    out = blur_run("1,2", 1, 1);
    CHECK(blurred_at(out, 20), "listed gie,class pair blurred");
    CHECK(!blurred_at(out, 80), "unlisted class kept sharp");
    gst_buffer_unref(out);

    out = blur_run("0,3;1,3", 1, 1);
    CHECK(!blurred_at(out, 20) && blurred_at(out, 80), "second pair of the list matches");
    gst_buffer_unref(out);

    out = blur_run(NULL, 0, 1);
    CHECK(!blurred_at(out, 20) && !blurred_at(out, 80), "blur-bbox=0 does not blur");
    gst_buffer_unref(out);

    /* The docs mark blurring GPU mode only. */
    out = blur_run(NULL, 1, 0);
    CHECK(!blurred_at(out, 20) && !blurred_at(out, 80), "process-mode=0 does not blur");
    gst_buffer_unref(out);
}

/* blur-bbox=2 blurs only the mask cells that are set; without a mask it
 * blurs the whole box. */
static void test_blur_mask(void)
{
    const float mask[4] = {0, 0, 1, 1}; /* 2x2: top row clear, bottom row set */
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, "process-mode", 1, "blur-bbox", 2, NULL);
    GstBuffer *in = split_frame();
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *obj = add_obj(frame, 54, 20, 20, 20, 1, 2);
    obj->mask_params.data = g_memdup2(mask, sizeof(mask));
    obj->mask_params.size = sizeof(mask);
    obj->mask_params.width = 2;
    obj->mask_params.height = 2;
    obj->mask_params.threshold = 0.5f;
    add_obj(frame, 54, 80, 20, 20, 1, 3);
    GstBuffer *out = run(e, in);
    CHECK(!blurred_at(out, 20 - 7), "mask top half (clear) kept sharp");
    CHECK(blurred_at(out, 20 + 5), "mask bottom half (set) blurred");
    CHECK(blurred_at(out, 80), "no mask: whole box blurred");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* The same shapes draw on BGRx (channel order) and NV12 (luma). */
static void test_other_formats(void)
{
    GstElement *e = make_osd();
    GstBuffer *in = frame_fill(GST_VIDEO_FORMAT_BGRx, 0, 0, 0);
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_lines = 1;
    d->line_params[0] = (NvOSD_LineParams){10, 20, 100, 20, 1, col(1, 0, 0, 1)};
    GstBuffer *out = run_fmt(e, in, "BGRx");
    GstMapInfo map;
    gst_buffer_map(out, &map, GST_MAP_READ);
    const guint8 *p = map.data + (20 * W + 50) * 4;
    CHECK(p[0] == 0 && p[1] == 0 && p[2] == 255, "BGRx line pixel is red");
    gst_buffer_unmap(out, &map);
    gst_buffer_unref(out);
    gst_object_unref(e);

    e = make_osd();
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, W, H);
    in = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(in, 0, 0, info.size);
    frame = attach_frame(in);
    d = add_display(frame);
    d->num_circles = 1;
    memset(&d->circle_params[0], 0, sizeof(NvOSD_CircleParams));
    d->circle_params[0].xc = 64;
    d->circle_params[0].yc = 64;
    d->circle_params[0].radius = 10;
    d->circle_params[0].circle_color = col(1, 1, 1, 1);
    out = run_fmt(e, in, "NV12");
    gst_buffer_map(out, &map, GST_MAP_READ);
    CHECK(map.data[64 * W + 74] == 255, "NV12 ring luma");
    CHECK(map.data[64 * W + 64] == 0, "NV12 centre untouched");
    gst_buffer_unmap(out, &map);
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* blur-on-gie-class-ids reads back as set. */
static void test_blur_property(void)
{
    GstElement *e = make_osd();
    gchar *s = NULL;
    g_object_set(e, "blur-on-gie-class-ids", "0,1;2,3", NULL);
    g_object_get(e, "blur-on-gie-class-ids", &s, NULL);
    CHECK(s && strcmp(s, "0,1;2,3") == 0, "blur ids round trip");
    g_free(s);
    /* Malformed pairs are ignored; the element keeps running. */
    g_object_set(e, "blur-on-gie-class-ids", "x;1;,", NULL);
    g_object_set(e, "blur-on-gie-class-ids", NULL, NULL);
    gst_object_unref(e);
}

/* Edge cases: an empty rotated box, an arrow wider than MAX_BORDER_WIDTH
 * (32, nvll_osd_api.h) and a box under 3 px (cuosd_draw_boxblur) draw or
 * blur nothing. The clock also draws in GPU process mode. */
static void test_degenerate_and_gpu_clock(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "process-mode", 1, "blur-bbox", 1, NULL);
    GstBuffer *in = split_frame();
    NvDsFrameMeta *frame = attach_frame(in);
    NvDsObjectMeta *tiny = add_obj(frame, 62, 20, 2, 2, 1, 1);
    tiny->rect_params.border_width = 0;
    NvDsDisplayMeta *d = add_display(frame);
    d->num_rects = 1;
    memset(&d->rect_params[0], 0, sizeof(NvOSD_RectParams));
    d->rect_params[0].left = 10;
    d->rect_params[0].top = 60;
    d->rect_params[0].width = 0;
    d->rect_params[0].height = 20;
    d->rect_params[0].border_width = 2;
    d->rect_params[0].border_color = col(1, 0, 0, 1);
    d->rect_params[0].rotation_angle = 45.f;
    d->num_arrows = 1;
    arrow(&d->arrow_params[0], END_HEAD);
    d->arrow_params[0].arrow_width = 33;
    GstBuffer *out = run(e, in);
    CHECK(is(out, 63, 21, 0, 0, 0) && is(out, 64, 21, 255, 255, 255), "tiny box not blurred");
    CHECK(count_colour(out, 255, 0, 0) == 0, "empty rotated box draws nothing");
    CHECK(count_colour(out, 255, 255, 0) == 0, "arrow wider than 32 skipped");
    gst_buffer_unref(out);
    gst_object_unref(e);

    e = make_osd();
    g_object_set(e, "process-mode", 1, "display-clock", TRUE, "clock-font", "builtin",
                 "clock-font-size", 8, "clock-color", 0x00ff00ffu, NULL);
    in = rgba_frame(0, 0, 0);
    attach_frame(in);
    out = run(e, in);
    CHECK(count(out, 0, 0, W, 8, 0, 255, 0) > 20, "GPU-mode clock drawn");
    CHECK(count(out, 0, 8, W, H, 0, 255, 0) == 0, "clock one cell high");
    gst_buffer_unref(out);
    gst_object_unref(e);
}

/* Blur reads and writes BGRx and NV12 frames too. */
static void test_blur_formats(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, "process-mode", 1, "blur-bbox", 1, NULL);
    GstBuffer *in = frame_fill(GST_VIDEO_FORMAT_BGRx, 0, 0, 0);
    GstMapInfo map;
    gst_buffer_map(in, &map, GST_MAP_WRITE);
    for (int y = 0; y < H; y++)
        for (int x = W / 2; x < W; x++)
            memset(map.data + (y * W + x) * 4, 255, 3);
    gst_buffer_unmap(in, &map);
    NvDsFrameMeta *frame = attach_frame(in);
    add_obj(frame, 54, 20, 20, 20, 1, 2);
    GstBuffer *out = run_fmt(e, in, "BGRx");
    gst_buffer_map(out, &map, GST_MAP_READ);
    const guint8 *p = map.data + (30 * W + 63) * 4;
    CHECK(p[0] > 0 && p[0] == p[1] && p[1] == p[2], "BGRx blurred to grey");
    gst_buffer_unmap(out, &map);
    gst_buffer_unref(out);
    gst_object_unref(e);

    e = make_osd();
    g_object_set(e, "display-bbox", FALSE, "process-mode", 1, "blur-bbox", 1, NULL);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, W, H);
    in = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_map(in, &map, GST_MAP_WRITE);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            map.data[y * W + x] = x < W / 2 ? 16 : 235;
    memset(map.data + W * H, 128, W * H / 2);
    gst_buffer_unmap(in, &map);
    frame = attach_frame(in);
    add_obj(frame, 54, 20, 20, 20, 1, 2);
    out = run_fmt(e, in, "NV12");
    gst_buffer_map(out, &map, GST_MAP_READ);
    CHECK(map.data[30 * W + 63] > 30 && map.data[30 * W + 64] < 220, "NV12 luma blurred");
    CHECK(map.data[30 * W + 40] == 16, "NV12 outside the box kept");
    gst_buffer_unmap(out, &map);
    gst_buffer_unref(out);
    gst_object_unref(e);
}

static gpointer share_batch(gpointer data, gpointer user_data)
{
    (void)user_data;
    return data;
}

static void keep_batch(gpointer data, gpointer user_data)
{
    (void)data;
    (void)user_data;
}

/* Meta lists come from upstream elements: a NULL entry in the frame,
 * object or display meta list is skipped and the other entries still draw
 * and blur. The batch is shared with the output buffer (the deep copy does
 * not take NULL entries) and freed here. */
static void test_null_list_entries(void)
{
    GstElement *e = make_osd();
    g_object_set(e, "display-bbox", FALSE, "process-mode", 1, "blur-bbox", 1, NULL);
    GstBuffer *in = split_frame();
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    CHECK(gst_buffer_add_nvds_meta(in, batch, NULL, share_batch, keep_batch) != NULL,
          "attach shared batch meta");
    add_obj(frame, 54, 20, 20, 20, 1, 2);
    NvDsDisplayMeta *d = add_display(frame);
    d->num_lines = 1;
    d->line_params[0] = (NvOSD_LineParams){10, 100, 100, 100, 1, col(1, 0, 0, 1)};
    batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
    frame->obj_meta_list = g_list_prepend(frame->obj_meta_list, NULL);
    frame->display_meta_list = g_list_prepend(frame->display_meta_list, NULL);
    GstBuffer *out = run(e, in);
    CHECK(is(out, 50, 100, 255, 0, 0), "line drawn past the NULL entries");
    CHECK(blurred_at(out, 20), "object blurred past the NULL entries");
    gst_buffer_unref(out);
    gst_object_unref(e);
    batch->frame_meta_list = g_list_delete_link(batch->frame_meta_list, batch->frame_meta_list);
    frame->obj_meta_list = g_list_delete_link(frame->obj_meta_list, frame->obj_meta_list);
    frame->display_meta_list =
        g_list_delete_link(frame->display_meta_list, frame->display_meta_list);
    nvds_destroy_batch_meta(batch);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");
    test_lines();
    test_line_clipped();
    test_arrows();
    test_circles();
    test_rotated_rect();
    test_clock();
    test_blur();
    test_blur_mask();
    test_other_formats();
    test_blur_property();
    test_degenerate_and_gpu_clock();
    test_blur_formats();
    test_null_list_entries();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_shapes: all checks passed\n");
    return 0;
}
