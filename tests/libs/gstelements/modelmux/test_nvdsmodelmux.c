/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsmodelmux (issue #262).
 *
 * Derived from PARITY §4 ("metadata join"), CLOSED-SET factory name
 * nvdsmodelmux, and the packet In: two sink pads carrying NvDsBatchMeta
 * produce one buffer whose object list is the union of both models
 * (inference-oriented; not a rewrite of nvdsmetamux #212). Written before
 * the CPU implementation.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvdsmodelmux.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int count_label(NvDsBatchMeta *b, const char *label)
{
    int n = 0;
    NvDsMetaList *lf, *lo;
    if (!b)
        return 0;
    for (lf = b->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)lf->data;
        for (lo = f->obj_meta_list; lo; lo = lo->next) {
            NvDsObjectMeta *o = (NvDsObjectMeta *)lo->data;
            if (g_strcmp0(o->obj_label, label) == 0)
                n++;
        }
    }
    return n;
}

static int count_objects(NvDsBatchMeta *b)
{
    int n = 0;
    NvDsMetaList *lf, *lo;
    if (!b)
        return 0;
    for (lf = b->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)lf->data;
        for (lo = f->obj_meta_list; lo; lo = lo->next)
            n++;
    }
    return n;
}

static GstBuffer *make_rgba_buf(guint w, guint h, GstClockTime pts)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)w * h * 4, NULL);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void attach_obj(GstBuffer *buf, guint source_id, gint unique_id, const char *label,
                       GstClockTime pts)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
    NvDsMeta *m;
    f->source_id = source_id;
    f->frame_num = 1;
    f->buf_pts = pts;
    nvds_add_frame_meta_to_batch(b, f);
    o->unique_component_id = unique_id;
    o->class_id = unique_id;
    g_strlcpy(o->obj_label, label, MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(f, o, NULL);
    m = gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach NvDsBatchMeta");
}

static GstElement *make_mux(void)
{
    GstElement *e = gst_element_factory_make("nvdsmodelmux", NULL);
    CHECK(e != NULL, "factory nvdsmodelmux");
    return e;
}

static void test_factory_and_pads(void)
{
    GstElement *e = make_mux();
    GstPad *src, *s0, *s1;
    GstElementFactory *f;
    if (!e)
        return;
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory handle");
    if (f)
        CHECK(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvdsmodelmux rank PRIMARY");
    src = gst_element_get_static_pad(e, "src");
    CHECK(src != NULL, "src pad");
    s0 = gst_element_request_pad_simple(e, "sink_0");
    s1 = gst_element_request_pad_simple(e, "sink_1");
    CHECK(s0 != NULL && g_strcmp0(GST_PAD_NAME(s0), "sink_0") == 0, "sink_0");
    CHECK(s1 != NULL && g_strcmp0(GST_PAD_NAME(s1), "sink_1") == 0, "sink_1");
    if (src)
        gst_object_unref(src);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    gst_object_unref(e);
}

static GstFlowReturn push_meta_buf(GstElement *src, const char *label, gint unique_id,
                                   GstClockTime pts)
{
    GstBuffer *buf = make_rgba_buf(64, 64, pts);
    attach_obj(buf, 0, unique_id, label, pts);
    return gst_app_src_push_buffer(GST_APP_SRC(src), buf);
}

static void test_two_sink_combined_objects(void)
{
    GError *err = NULL;
    GstElement *pipe, *s0, *s1, *sink;
    GstBuffer *out = NULL;
    GstSample *sample = NULL;
    NvDsBatchMeta *bm;
    GstStateChangeReturn sr;
    GstFlowReturn fr;

    pipe = gst_parse_launch(
        "appsrc name=s0 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
        "nvdsmodelmux name=mux ! appsink name=out sync=false drop=false "
        "appsrc name=s1 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! mux.sink_1",
        &err);
    CHECK(pipe != NULL, "parse two-sink modelmux pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    s0 = gst_bin_get_by_name(GST_BIN(pipe), "s0");
    s1 = gst_bin_get_by_name(GST_BIN(pipe), "s1");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(s0 && s1 && sink, "pipeline elements");
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    fr = push_meta_buf(s0, "person", 1, 0);
    CHECK(fr == GST_FLOW_OK, "push sink_0 person");
    fr = push_meta_buf(s1, "car", 2, 0);
    CHECK(fr == GST_FLOW_OK, "push sink_1 car");
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(s0)) == GST_FLOW_OK, "EOS s0");
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(s1)) == GST_FLOW_OK, "EOS s1");
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 8 * GST_SECOND);
    CHECK(sample != NULL, "mux emitted a buffer");
    out = sample ? gst_sample_get_buffer(sample) : NULL;
    bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(bm != NULL, "output has NvDsBatchMeta");
    CHECK(count_label(bm, "person") == 1, "combined person from sink_0");
    CHECK(count_label(bm, "car") == 1, "combined car from sink_1");
    CHECK(count_objects(bm) == 2, "union of both model object lists");
    if (sample)
        gst_sample_unref(sample);
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsmodelmux_register(NULL), "register nvdsmodelmux");
    test_factory_and_pads();
    test_two_sink_combined_objects();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsmodelmux: all checks passed\n");
    return 0;
}
