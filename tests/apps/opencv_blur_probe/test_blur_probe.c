/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Drive the real dsexample pads with one textured RGBA frame and object meta. */
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"

#include <stdio.h>
#include <string.h>

#define WIDTH 96
#define HEIGHT 64

static GstBuffer *make_buffer(void)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, WIDTH * HEIGHT * 4, NULL);
    GstMapInfo map;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsObjectMeta *obj;
    NvDsMeta *meta;
    guint8 *p;
    int x, y;

    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE))
        return NULL;
    p = map.data;
    for (y = 0; y < HEIGHT; y++) {
        for (x = 0; x < WIDTH; x++) {
            int inside = x >= 16 && x < 64 && y >= 12 && y < 44;
            guint8 value = inside ? ((((x / 2) + (y / 2)) & 1) ? 255 : 0) : 40;
            guint8 *px = p + ((y * WIDTH + x) * 4);
            px[0] = px[1] = px[2] = value;
            px[3] = 255;
        }
    }
    gst_buffer_unmap(buf, &map);
    GST_BUFFER_PTS(buf) = GST_SECOND;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;

    batch = nvds_create_batch_meta(1);
    frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->pad_index = 0;
    frame->source_id = 3;
    frame->frame_num = 4;
    frame->batch_id = 0;
    frame->source_frame_width = WIDTH;
    frame->source_frame_height = HEIGHT;
    nvds_add_frame_meta_to_batch(batch, frame);
    obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->class_id = 0;
    obj->confidence = 0.95f;
    obj->rect_params.left = 16;
    obj->rect_params.top = 12;
    obj->rect_params.width = 48;
    obj->rect_params.height = 32;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                    nvds_batch_meta_release_func);
    if (!meta)
        return NULL;
    meta->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

static int run(const char *plugin_dir, const char *evidence, const char *mode)
{
    GstElement *pipeline, *src, *ex, *sink;
    GstCaps *caps;
    GstBus *bus;
    GstMessage *msg;
    GstBuffer *buf;
    gboolean full = g_strcmp0(mode, "full") == 0;
    int rc = 1;

    g_setenv("MAINSTREAM_644_EVIDENCE", evidence, TRUE);
    gst_registry_scan_path(gst_registry_get(), plugin_dir);
    pipeline = gst_pipeline_new("opencv_blur_probe");
    src = gst_element_factory_make("appsrc", "src");
    ex = gst_element_factory_make("dsexample", "example");
    sink = gst_element_factory_make("appsink", "sink");
    if (!pipeline || !src || !ex || !sink) {
        fprintf(stderr, "FAIL: dsexample factory missing from %s\n", plugin_dir);
        return 1;
    }
    caps = gst_caps_from_string("video/x-raw, format=(string)RGBA, width=(int)96, height=(int)64, "
                                "framerate=(fraction)30/1");
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, NULL);
    gst_caps_unref(caps);
    g_object_set(ex, "full-frame", full, "blur-objects", TRUE, NULL);
    /* The bus is the completion signal. wait-on-eos would hold that message
     * until an app pulled every sample, which this probe does not do. */
    g_object_set(sink, "sync", FALSE, "max-buffers", 4, "wait-on-eos", FALSE, NULL);
    gst_bin_add_many(GST_BIN(pipeline), src, ex, sink, NULL);
    if (!gst_element_link_many(src, ex, sink, NULL)) {
        fprintf(stderr, "FAIL: dsexample did not link RGBA\n");
        return 1;
    }
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        /* Reported apart from a failed run: DS refuses some property
         * combinations at start (gstdsexample.cpp start()). */
        printf("start_refused %s\n", mode);
        rc = 3;
        goto done;
    }
    buf = make_buffer();
    if (!buf || gst_app_src_push_buffer(GST_APP_SRC(src), buf) != GST_FLOW_OK) {
        fprintf(stderr, "FAIL: push\n");
        goto done;
    }
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    bus = gst_element_get_bus(pipeline);
    msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (!msg) {
        fprintf(stderr, "FAIL: pipeline timeout\n");
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        if (err && strstr(err->message, "requires OpenCV")) {
            printf("SKIP: OpenCV is not linked into dsexample\n");
            rc = 0;
        }
        else
            fprintf(stderr, "FAIL: %s\n", err ? err->message : "error");
        g_clear_error(&err);
    }
    else if (!g_file_test(evidence, G_FILE_TEST_EXISTS)) {
        fprintf(stderr, "FAIL: no evidence file\n");
    }
    else {
        printf("probe_ok %s\n", mode);
        rc = 0;
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
done:
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <plugin-dir> <evidence> <blur|full>\n", argv[0]);
        return 2;
    }
    gst_init(&argc, &argv);
    return run(argv[1], argv[2], argv[3]);
}
