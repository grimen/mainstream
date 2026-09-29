/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU (process-mode=1) nvdsosd. SKIP when no HIP device (cpu-ci).
 */
#include <stdio.h>
#include <string.h>

#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"
#include "gstnvdsosd.h"
#include "osd_gpu.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* NvOSD_RectParams uses a half-open box and pixel-wide borders. Exercise the
 * device wrapper directly so a CPU fallback cannot satisfy these assertions. */
static void test_bbox_styles_on_hip(void)
{
    enum { W = 16, H = 16, STRIDE = W * 4 + 8 };
    unsigned char pixels[H * STRIDE];
    OsdGpuRect rect = {0};
    memset(pixels, 0, sizeof(pixels));
    for (int y = 0; y < H; y++)
        memset(pixels + y * STRIDE + W * 4, 0x7b, STRIDE - W * 4);

    rect.x0 = 4;
    rect.y0 = 4;
    rect.x1 = 8;
    rect.y1 = 8;
    rect.border_width = 1;
    rect.r = 255;
    rect.a = 1.0f;
    CHECK(osd_gpu_draw_rgba(pixels, W, H, STRIDE, 0, &rect, 1, NULL, 0) == 0,
          "HIP one-pixel border draw");
    CHECK(pixels[4 * STRIDE + 4 * 4] == 255, "border begins at left/top");
    CHECK(pixels[4 * STRIDE + 5 * 4] == 255, "top edge is present");
    CHECK(pixels[5 * STRIDE + 5 * 4] == 0, "one-pixel border leaves interior clear");
    CHECK(pixels[4 * STRIDE + 8 * 4] == 0, "right edge is exclusive");
    CHECK(pixels[8 * STRIDE + 4 * 4] == 0, "bottom edge is exclusive");
    for (int y = 0; y < H; y++)
        for (int x = W * 4; x < STRIDE; x++)
            CHECK(pixels[y * STRIDE + x] == 0x7b, "row padding preserved");

    memset(pixels, 0, sizeof(pixels));
    rect.border_width = 8; /* Wider than the box: the whole box is border. */
    CHECK(osd_gpu_draw_rgba(pixels, W, H, STRIDE, 0, &rect, 1, NULL, 0) == 0,
          "HIP thick border draw");
    CHECK(pixels[5 * STRIDE + 5 * 4] == 255, "thick border fills the box");
    CHECK(pixels[4 * STRIDE + 8 * 4] == 0, "thick border stays inside box");

    memset(pixels, 0, sizeof(pixels));
    rect.x0 = -2;
    rect.x1 = 8;
    rect.border_width = 1;
    CHECK(osd_gpu_draw_rgba(pixels, W, H, STRIDE, 0, &rect, 1, NULL, 0) == 0,
          "HIP left-clipped border draw");
    CHECK(pixels[5 * STRIDE] == 255, "left-clipped border follows visible edge");
    memset(pixels, 0, sizeof(pixels));
    rect.x0 = 12;
    rect.x1 = 18;
    CHECK(osd_gpu_draw_rgba(pixels, W, H, STRIDE, 0, &rect, 1, NULL, 0) == 0,
          "HIP right-clipped border draw");
    CHECK(pixels[5 * STRIDE + 15 * 4] == 255, "right-clipped border follows visible edge");

    memset(pixels, 0, sizeof(pixels));
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            unsigned char *p = pixels + y * STRIDE + x * 4;
            p[0] = 20;
            p[1] = 40;
            p[2] = 60;
            p[3] = 80;
        }
    rect.border_width = 1;
    rect.x0 = 4;
    rect.x1 = 8;
    rect.a = 0.5f;
    rect.has_fill = 1;
    rect.fr = 0;
    rect.fg = 200;
    rect.fb = 0;
    rect.fa = 0.5f;
    unsigned char *border = pixels + 4 * STRIDE + 4 * 4;
    unsigned char *inside = pixels + 5 * STRIDE + 5 * 4;
    CHECK(osd_gpu_draw_rgba(pixels, W, H, STRIDE, 0, &rect, 1, NULL, 0) == 0,
          "HIP translucent fill and border draw");
    CHECK(inside[0] == 9 && inside[1] == 120 && inside[2] == 29,
          "fill blends once with the original RGB");
    CHECK(inside[3] == 167, "fill updates RGBA alpha like CPU OSD");
    CHECK(border[0] == 132 && border[1] == 59 && border[2] == 14, "border blends once over fill");
    CHECK(border[3] == 211, "border updates RGBA alpha like CPU OSD");

    memset(pixels, 0, sizeof(pixels));
    rect.x0 = 4;
    rect.y0 = 4;
    rect.x1 = 12;
    rect.y1 = 12;
    rect.has_fill = 1;
    rect.fa = 1.0f;
    rect.border_width = 0;
    rect.rotation_angle = 45.0f;
    CHECK(osd_gpu_draw_rgba(pixels, W, H, STRIDE, 0, &rect, 1, NULL, 0) == 0,
          "HIP rotated fill draw");
    CHECK(pixels[3 * STRIDE + 8 * 4 + 1] == 200, "rotated box reaches outside axis box");
    CHECK(pixels[4 * STRIDE + 4 * 4 + 1] == 0, "rotated box excludes axis corner");
}

/* A frame may carry more than 256 object boxes. The last one must still be
 * drawn through process-mode=1, and rotation must survive metadata collection. */
static void test_bbox_batch_on_hip(void)
{
    GstElement *e = gst_element_factory_make("nvdsosd", NULL);
    CHECK(e != NULL, "nvdsosd batch element");
    if (!e)
        return;
    g_object_set(e, "process-mode", 1, "display-text", FALSE, NULL);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 32, 32);
    GstBuffer *in = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(in, 0, 0, info.size);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    for (int i = 0; i < 257; i++) {
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->rect_params.left = i == 256 ? 20 : 0;
        obj->rect_params.top = i == 256 ? 20 : 0;
        obj->rect_params.width = i == 256 ? 4 : 0;
        obj->rect_params.height = i == 256 ? 4 : 0;
        obj->rect_params.border_width = 1;
        obj->rect_params.border_color.red = 1;
        obj->rect_params.border_color.alpha = 1;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    NvDsDisplayMeta *dm = nvds_acquire_display_meta_from_pool(batch);
    dm->num_rects = 1;
    dm->rect_params[0].left = 4;
    dm->rect_params[0].top = 4;
    dm->rect_params[0].width = 8;
    dm->rect_params[0].height = 8;
    dm->rect_params[0].rotation_angle = 45;
    dm->rect_params[0].has_bg_color = 1;
    dm->rect_params[0].bg_color.green = 1;
    dm->rect_params[0].bg_color.alpha = 1;
    nvds_add_display_meta_to_frame(frame, dm);
    gst_buffer_add_nvds_meta(in, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1",
                             "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1");
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "batch push");
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "batch pull");
    if (out) {
        GstVideoFrame f;
        if (gst_video_frame_map(&f, &info, out, GST_MAP_READ)) {
            guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
            int stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
            CHECK(p[20 * stride + 20 * 4] == 255, "257th object bbox rendered");
            CHECK(p[3 * stride + 8 * 4 + 1] == 255,
                  "display-meta rotation reaches outside axis box");
            CHECK(p[4 * stride + 4 * 4 + 1] == 0, "display-meta rotation leaves axis corner clear");
            gst_video_frame_unmap(&f);
        }
        else {
            CHECK(0, "batch map");
        }
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!osd_gpu_available()) {
        printf("SKIP: no HIP device (cpu-ci / no AMD GPU)\n");
        return 0;
    }
    test_bbox_styles_on_hip();
    CHECK(gst_nvds_osd_register(NULL), "register");
    test_bbox_batch_on_hip();
    GstElement *e = gst_element_factory_make("nvdsosd", NULL);
    CHECK(e != NULL, "nvdsosd");
    if (!e)
        return 1;
    g_object_set(e, "process-mode", 1, "display-bbox", TRUE, NULL);

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 64, 64);
    GstBuffer *in = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(in, 0, 0, info.size);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = 8;
    obj->rect_params.top = 8;
    obj->rect_params.width = 16;
    obj->rect_params.height = 16;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color.red = 0;
    obj->rect_params.border_color.green = 1;
    obj->rect_params.border_color.blue = 0;
    obj->rect_params.border_color.alpha = 1;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    gst_buffer_add_nvds_meta(in, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);

    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1",
                             "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push");
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "pull");
    if (out) {
        GstVideoFrame f;
        CHECK(gst_video_frame_map(&f, &info, out, GST_MAP_READ), "map");
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        int stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        CHECK(p[8 * stride + 8 * 4 + 1] == 255, "GPU green border G");
        CHECK(p[0] == 0 && p[1] == 0 && p[2] == 0, "outside untouched");
        gst_video_frame_unmap(&f);
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
    gst_object_unref(e);

    /* process-mode=1 + display-text: NvOSD_TextParams at a known origin. */
    {
        GstElement *t = gst_element_factory_make("nvdsosd", NULL);
        CHECK(t != NULL, "nvdsosd text");
        if (t) {
            g_object_set(t, "process-mode", 1, "display-bbox", FALSE, "display-text", TRUE, NULL);
            GstVideoInfo tinfo;
            gst_video_info_set_format(&tinfo, GST_VIDEO_FORMAT_RGBA, 64, 64);
            GstBuffer *tin = gst_buffer_new_allocate(NULL, tinfo.size, NULL);
            gst_buffer_memset(tin, 0, 0, tinfo.size);
            NvDsBatchMeta *tbatch = nvds_create_batch_meta(1);
            NvDsFrameMeta *tframe = nvds_acquire_frame_meta_from_pool(tbatch);
            nvds_add_frame_meta_to_batch(tbatch, tframe);
            NvDsObjectMeta *tobj = nvds_acquire_obj_meta_from_pool(tbatch);
            const char *label = "TEST";
            const unsigned ox = 8, oy = 8, fs = 8;
            tobj->text_params.display_text = g_strdup(label);
            tobj->text_params.x_offset = ox;
            tobj->text_params.y_offset = oy;
            tobj->text_params.font_params.font_name = (char *)"Serif";
            tobj->text_params.font_params.font_size = fs;
            tobj->text_params.font_params.font_color.red = 1;
            tobj->text_params.font_params.font_color.green = 1;
            tobj->text_params.font_params.font_color.blue = 1;
            tobj->text_params.font_params.font_color.alpha = 1;
            nvds_add_obj_meta_to_frame(tframe, tobj, NULL);
            gst_buffer_add_nvds_meta(tin, tbatch, NULL, nvds_batch_meta_copy_func,
                                     nvds_batch_meta_release_func);
            GstHarness *th = gst_harness_new_with_element(t, "sink", "src");
            gst_harness_set_caps_str(th,
                                     "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1",
                                     "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
            CHECK(gst_harness_push(th, tin) == GST_FLOW_OK, "text push");
            GstBuffer *tout = gst_harness_try_pull(th);
            CHECK(tout != NULL, "text pull");
            if (tout) {
                GstVideoFrame f;
                CHECK(gst_video_frame_map(&f, &tinfo, tout, GST_MAP_READ), "text map");
                guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
                int stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
                int inside = 0, corner = 0;
                int x1 = (int)(ox + (unsigned)strlen(label) * fs);
                int y1 = (int)(oy + fs);
                for (int y = (int)oy; y < y1 && y < 64; y++) {
                    for (int x = (int)ox; x < x1 && x < 64; x++) {
                        guint8 *px = p + y * stride + x * 4;
                        if (px[0] || px[1] || px[2])
                            inside++;
                    }
                }
                for (int y = 0; y < 6; y++) {
                    for (int x = 0; x < 6; x++) {
                        guint8 *px = p + y * stride + x * 4;
                        if (px[0] || px[1] || px[2])
                            corner++;
                    }
                }
                CHECK(inside > 0, "GPU text: glyph box has pixels");
                CHECK(corner == 0, "GPU text: corner blank");
                gst_video_frame_unmap(&f);
                gst_buffer_unref(tout);
            }
            gst_harness_teardown(th);
            gst_object_unref(t);
        }
    }

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_gpu: HIP bbox+text draw ok\n");
    return 0;
}
