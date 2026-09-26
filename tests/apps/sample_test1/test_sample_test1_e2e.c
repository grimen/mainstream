/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-test1-shaped e2e (packet sample-app e2e / #65).
 *
 * Contract (STATUS + B2/B3/B5/B6 done-means), written BEFORE glue fixes:
 *   filesrc/h264parse/nvv4l2decoder/nvinfer/nveglglessink are out of scope
 *   (closed helpers / CUDA / models). Shape that MUST run on CPU CI:
 *
 *     appsrc NV12 → nvstreammux → nvvideoconvert → nvdsosd → nvv4l2h264enc
 *       → appsink
 *
 *   Mux attaches NvDsBatchMeta. A pad probe (stand-in for PGIE) adds one
 *   object bbox. OSD draws it. Encoder emits at least one coded buffer.
 *   Pipeline reaches EOS.
 *
 * Elements are factory-made from MODULE plugins (GST_PLUGIN_PATH), not
 * statically registered — that is the sample-app glue.
 */
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

#define FRAME_W 160
#define FRAME_H 120
#define N_FRAMES 8
#define BOX_LEFT 20
#define BOX_TOP 20
#define BOX_W 40
#define BOX_H 30

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint frames_with_batch;
    guint frames_with_obj;
    guint osd_src_red;
    guint encoded;
} E2eCtx;

static void try_load(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.so", GST_PLUGIN_DIR, name);
    GError *err = NULL;
    GstPlugin *p = gst_plugin_load_file(path, &err);
    if (!p) {
        fprintf(stderr, "load %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        return;
    }
    gst_object_unref(p);
}

static GstBuffer *make_nv12_buffer(guint8 yval, GstClockTime pts)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, FRAME_W, FRAME_H);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint ys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        for (gint row = 0; row < FRAME_H; row++)
            memset(y + row * ys, yval, (size_t)FRAME_W);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&f, 1);
        gint uvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 1);
        for (gint row = 0; row < FRAME_H / 2; row++)
            memset(uv + row * uvs, 128, (size_t)FRAME_W);
        gst_video_frame_unmap(&f);
    }
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

/* Stand-in for nvinfer: attach one Vehicle bbox on the mux batch. */
static GstPadProbeReturn osd_sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    E2eCtx *ctx = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    ctx->frames_with_batch++;
    NvDsFrameMeta *frame = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!frame)
        return GST_PAD_PROBE_OK;
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj)
        return GST_PAD_PROBE_OK;
    obj->class_id = 0; /* Vehicle, matching test1 PGIE_CLASS_ID_VEHICLE */
    obj->object_id = 1;
    obj->rect_params.left = BOX_LEFT;
    obj->rect_params.top = BOX_TOP;
    obj->rect_params.width = BOX_W;
    obj->rect_params.height = BOX_H;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color.red = 1.0;
    obj->rect_params.border_color.green = 0.0;
    obj->rect_params.border_color.blue = 0.0;
    obj->rect_params.border_color.alpha = 1.0;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    ctx->frames_with_obj++;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn osd_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    E2eCtx *ctx = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    GstVideoInfo vi;
    gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_RGBA, FRAME_W, FRAME_H);
    GstVideoFrame f;
    if (!gst_video_frame_map(&f, &vi, buf, GST_MAP_READ))
        return GST_PAD_PROBE_OK;
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    guint8 *px = p + BOX_TOP * stride + BOX_LEFT * 4;
    if (px[0] > 200 && px[1] < 50 && px[2] < 50)
        ctx->osd_src_red++;
    gst_video_frame_unmap(&f);
    return GST_PAD_PROBE_OK;
}

static void test_factories(void)
{
    static const char *names[] = {"nvvideoconvert", "nvstreammux",   "nvstreamdemux", "nvdsosd",
                                  "nvv4l2h264enc",  "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (int i = 0; i < 7; i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        CHECK(e != NULL, names[i]);
        if (e)
            gst_object_unref(e);
    }
}

static void test_test1_shape_pipeline(void)
{
    E2eCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    GError *err = NULL;
    /* parse-launch auto-requests mux sink_0 when linking appsrc → nvstreammux. */
    GstElement *pipe =
        gst_parse_launch("appsrc name=src format=time is-live=false block=true ! "
                         "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                         "nvstreammux name=mux batch-size=1 width=160 height=120 "
                         "batched-push-timeout=40000 ! "
                         "nvvideoconvert ! video/x-raw,format=RGBA ! "
                         "nvdsosd name=osd process-mode=0 ! "
                         "nvv4l2h264enc name=enc hw-encode=false ! "
                         "appsink name=sink sync=false max-buffers=16 drop=false",
                         &err);
    CHECK(pipe != NULL, "parse test1-shape pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }

    GstElement *osd = gst_bin_get_by_name(GST_BIN(pipe), "osd");
    CHECK(osd != NULL, "osd in bin");
    if (osd) {
        GstPad *sinkpad = gst_element_get_static_pad(osd, "sink");
        GstPad *srcpad = gst_element_get_static_pad(osd, "src");
        CHECK(sinkpad && srcpad, "osd pads");
        if (sinkpad)
            gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, osd_sink_probe, &ctx, NULL);
        if (srcpad)
            gst_pad_add_probe(srcpad, GST_PAD_PROBE_TYPE_BUFFER, osd_src_probe, &ctx, NULL);
        if (sinkpad)
            gst_object_unref(sinkpad);
        if (srcpad)
            gst_object_unref(srcpad);
        gst_object_unref(osd);
    }

    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr == GST_STATE_CHANGE_FAILURE) {
        gst_object_unref(pipe);
        return;
    }

    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    CHECK(src && sink, "appsrc/appsink");
    GstCaps *caps =
        gst_caps_from_string("video/x-raw,format=NV12,width=160,height=120,framerate=30/1");
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    gst_caps_unref(caps);

    for (int i = 0; i < N_FRAMES; i++) {
        GstBuffer *buf = make_nv12_buffer(16, (GstClockTime)i * GST_SECOND / 30);
        GstFlowReturn fr = gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        CHECK(fr == GST_FLOW_OK, "appsrc push");
    }
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK, "appsrc EOS");

    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = NULL;
    GstClockTime start = gst_util_get_timestamp();
    while (gst_util_get_timestamp() - start < 15 * GST_SECOND) {
        if (sink) {
            GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 50 * GST_MSECOND);
            if (sample) {
                GstBuffer *obuf = gst_sample_get_buffer(sample);
                if (obuf && gst_buffer_get_size(obuf) > 0)
                    ctx.encoded++;
                gst_sample_unref(sample);
                continue;
            }
        }
        msg =
            gst_bus_timed_pop_filtered(bus, 50 * GST_MSECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        if (msg)
            break;
    }
    CHECK(msg != NULL, "got EOS or error");
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "pipeline error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "pipeline EOS");
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "pipeline EOS");
        }
        gst_message_unref(msg);
    }

    while (sink) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 0);
        if (!sample)
            break;
        GstBuffer *obuf = gst_sample_get_buffer(sample);
        if (obuf && gst_buffer_get_size(obuf) > 0)
            ctx.encoded++;
        gst_sample_unref(sample);
    }

    CHECK(ctx.frames_with_batch >= 1, "NvDsBatchMeta at OSD sink (mux glue)");
    CHECK(ctx.frames_with_obj >= 1, "PGIE-stand-in bbox attached");
    CHECK(ctx.osd_src_red >= 1, "OSD drew red bbox on RGBA");
    CHECK(ctx.encoded >= 1, "nvv4l2h264enc emitted coded bytes");

    gst_element_set_state(pipe, GST_STATE_NULL);
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvdsosd");
    try_load("gstnvv4l2enc");
    test_factories();
    test_test1_shape_pipeline();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("sample_test1_e2e: all checks passed\n");
    return 0;
}
