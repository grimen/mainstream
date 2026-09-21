/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsmetainsert / nvdsmetaextract (issue #212).
 *
 * Derived from GREEN gstnvdsmetainsert.h / gstnvdsmetaextract.h property
 * names (serialize-lib, deserialize-lib) and the public DS metautils
 * purpose: insert serializes NvDs object meta onto the buffer (SEI /
 * serialized payload); extract reverses it. The roundtrip asserts a
 * known object label after the original NvDsBatchMeta is stripped, so
 * extract cannot pass as a no-op. Written before the CPU implementation.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvdsmetautils.h"
#include "gstnvdsseimeta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    int saw_sei;
    int stripped;
} MidProbe;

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

static GstBuffer *make_rgba_buf(guint w, guint h, GstClockTime pts)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)w * h * 4, NULL);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void attach_obj(GstBuffer *buf, const char *label, GstClockTime pts)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
    f->source_id = 0;
    f->frame_num = 7;
    f->buf_pts = pts;
    nvds_add_frame_meta_to_batch(b, f);
    o->unique_component_id = 1;
    o->class_id = 0;
    o->confidence = 0.91f;
    o->rect_params.left = 10.f;
    o->rect_params.top = 20.f;
    o->rect_params.width = 30.f;
    o->rect_params.height = 40.f;
    g_strlcpy(o->obj_label, label, MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(f, o, NULL);
    gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func, nvds_batch_meta_release_func);
}

static GstElement *make_named(const char *name)
{
    GstElement *e = gst_element_factory_make(name, NULL);
    CHECK(e != NULL, name);
    return e;
}

static void test_factories_and_props(void)
{
    GstElement *ins = make_named("nvdsmetainsert");
    GstElement *ext = make_named("nvdsmetaextract");
    GstElementFactory *f;
    gchar *slib = (gchar *)"unset";
    gchar *dlib = (gchar *)"unset";
    if (ins) {
        f = gst_element_get_factory(ins);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_NONE,
              "nvdsmetainsert rank NONE");
        CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(ins), "serialize-lib") != NULL,
              "serialize-lib");
        g_object_get(ins, "serialize-lib", &slib, NULL);
        CHECK(slib == NULL, "serialize-lib default NULL");
        g_free(slib);
        g_object_set(ins, "serialize-lib", "libfoo.so", NULL);
        g_object_get(ins, "serialize-lib", &slib, NULL);
        CHECK(g_strcmp0(slib, "libfoo.so") == 0, "set serialize-lib");
        g_free(slib);
        gst_object_unref(ins);
    }
    if (ext) {
        f = gst_element_get_factory(ext);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_NONE,
              "nvdsmetaextract rank NONE");
        CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(ext), "deserialize-lib") != NULL,
              "deserialize-lib");
        g_object_get(ext, "deserialize-lib", &dlib, NULL);
        CHECK(dlib == NULL, "deserialize-lib default NULL");
        g_free(dlib);
        g_object_set(ext, "deserialize-lib", "libbar.so", NULL);
        g_object_get(ext, "deserialize-lib", &dlib, NULL);
        CHECK(g_strcmp0(dlib, "libbar.so") == 0, "set deserialize-lib");
        g_free(dlib);
        gst_object_unref(ext);
    }
}

static GstPadProbeReturn strip_batch_keep_sei(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MidProbe *ctx = user;
    GstBuffer *buf;
    NvDsMeta *m;
    GstVideoSEIMeta *sei;
    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    sei = gst_buffer_get_video_sei_meta(buf);
    if (sei && sei->sei_metadata_ptr && sei->sei_metadata_size > 0)
        ctx->saw_sei++;
    /* Remove every NvDsMeta so extract cannot pass through the original graph. */
    while ((m = gst_buffer_get_nvds_meta(buf)) != NULL) {
        gst_buffer_remove_meta(buf, (GstMeta *)m);
        ctx->stripped++;
    }
    return GST_PAD_PROBE_OK;
}

static void test_insert_extract_roundtrip(void)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink, *mid;
    GstPad *midpad;
    MidProbe probe = {0, 0};
    GstBuffer *in, *out = NULL;
    GstSample *sample = NULL;
    NvDsBatchMeta *bm;
    GstStateChangeReturn sr;

    pipe = gst_parse_launch("appsrc name=src format=time is-live=false block=true "
                            "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
                            "nvdsmetainsert ! identity name=mid ! nvdsmetaextract ! "
                            "appsink name=sink sync=false drop=false",
                            &err);
    CHECK(pipe != NULL, "parse insert/extract pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    mid = gst_bin_get_by_name(GST_BIN(pipe), "mid");
    CHECK(src && sink && mid, "pipeline elements");
    midpad = gst_element_get_static_pad(mid, "src");
    CHECK(midpad != NULL, "mid src pad");
    if (midpad)
        gst_pad_add_probe(midpad, GST_PAD_PROBE_TYPE_BUFFER, strip_batch_keep_sei, &probe, NULL);
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    in = make_rgba_buf(64, 64, 0);
    attach_obj(in, "person", 0);
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(src), in) == GST_FLOW_OK, "push labeled buffer");
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK, "EOS");
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 8 * GST_SECOND);
    CHECK(sample != NULL, "extract emitted a buffer");
    out = sample ? gst_sample_get_buffer(sample) : NULL;
    CHECK(probe.saw_sei >= 1, "insert attached SEI payload");
    CHECK(probe.stripped >= 1, "batch meta stripped between insert and extract");
    bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(bm != NULL, "extract restored NvDsBatchMeta");
    CHECK(count_label(bm, "person") == 1, "roundtrip object label person");
    if (sample)
        gst_sample_unref(sample);
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (midpad)
        gst_object_unref(midpad);
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    if (mid)
        gst_object_unref(mid);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsmetautils_register(NULL), "register nvdsmetainsert+nvdsmetaextract");
    test_factories_and_props();
    test_insert_extract_roundtrip();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsmetautils: all checks passed\n");
    return 0;
}
