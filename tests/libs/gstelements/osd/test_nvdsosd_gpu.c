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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!osd_gpu_available()) {
        printf("SKIP: no HIP device (cpu-ci / no AMD GPU)\n");
        return 0;
    }
    CHECK(gst_nvds_osd_register(NULL), "register");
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
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_gpu: HIP bbox draw ok\n");
    return 0;
}
