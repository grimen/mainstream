/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsmetainsert / nvdsmetaextract.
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

/* ---- Remainder vs DS 9.1 gst-nvdsmetautils (Apache sources) ----
 *
 * Caps: DS pad templates are GST_VIDEO_CAPS_MAKE_WITH_FEATURES("memory:NVMM",
 * GST_VIDEO_FORMATS_ALL) plus audio/x-raw(memory:NVMM) GST_AUDIO_FORMATS_ALL
 * (interleaved / non-interleaved) so the audio serialization lib can run on
 * audio buffers. Custom libs: start() dlopen()s the named library and
 * resolves serialize_data / deserialize_data; both are called once per
 * buffer, and a library that does not load fails start().
 */

static gboolean template_accepts(GstElement *e, const char *templ, const char *caps_str)
{
    GstPadTemplate *t = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), templ);
    GstCaps *want = gst_caps_from_string(caps_str);
    GstCaps *have = t ? gst_pad_template_get_caps(t) : NULL;
    gboolean ok = have && gst_caps_can_intersect(have, want);
    if (have)
        gst_caps_unref(have);
    gst_caps_unref(want);
    return ok;
}

static void run_to_eos(const char *desc, const char *what)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    CHECK(pipe != NULL && err == NULL, what);
    if (err) {
        fprintf(stderr, "parse: %s\n", err->message);
        g_clear_error(&err);
    }
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *m;
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        m = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS, what);
        if (m)
            gst_message_unref(m);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
}

static void test_caps_audio_and_all_video_formats(void)
{
    static const char *const names[] = {"nvdsmetainsert", "nvdsmetaextract"};
    static const char *const caps[] = {
        "audio/x-raw(memory:NVMM), format=S16LE, layout=interleaved, channels=1, rate=16000",
        "audio/x-raw(memory:NVMM), format=F32LE, layout=non-interleaved, channels=2, rate=48000",
        "audio/x-raw, format=S16LE, layout=interleaved, channels=1, rate=16000",
        "video/x-raw(memory:NVMM), format=BGRx, width=64, height=64",
        "video/x-raw(memory:NVMM), format=GRAY8, width=64, height=64",
        "video/x-raw, format=GRAY8, width=64, height=64",
        "video/x-raw, format=BGRA, width=64, height=64",
    };
    guint i, j;
    for (i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElement *e = make_named(names[i]);
        if (!e)
            continue;
        for (j = 0; j < G_N_ELEMENTS(caps); j++) {
            gchar *what = g_strdup_printf("%s sink+src accept %s", names[i], caps[j]);
            CHECK(template_accepts(e, "sink", caps[j]) && template_accepts(e, "src", caps[j]),
                  what);
            g_free(what);
        }
        gst_object_unref(e);
    }
    run_to_eos("audiotestsrc num-buffers=3 ! nvdsmetainsert ! nvdsmetaextract ! fakesink",
               "audio through nvdsmetainsert ! nvdsmetaextract reaches EOS");
    run_to_eos("videotestsrc num-buffers=3 ! video/x-raw,format=GRAY8,width=64,height=64 ! "
               "nvdsmetainsert ! nvdsmetaextract ! fakesink",
               "GRAY8 video through nvdsmetainsert ! nvdsmetaextract reaches EOS");
}

static void test_custom_serialization_lib(void)
{
    GError *err = NULL;
    gchar *desc = g_strdup_printf("appsrc name=src format=time is-live=false "
                                  "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 "
                                  "! nvdsmetainsert serialize-lib=%s ! nvdsmetaextract "
                                  "deserialize-lib=%s ! appsink name=out sync=false",
                                  CUSTOM_SERLIB, CUSTOM_SERLIB);
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstElement *src, *sink;
    guint i;
    gint seen[3] = {-1, -1, -1};
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "parse custom-lib pipeline");
    g_clear_error(&err);
    if (!pipe)
        return;
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "custom-lib pipeline PLAYING");
    for (i = 0; i < 3; i++)
        gst_app_src_push_buffer(GST_APP_SRC(src), make_rgba_buf(64, 64, i * GST_SECOND / 30));
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    for (i = 0; i < 3; i++) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND);
        GstBuffer *out = sample ? gst_sample_get_buffer(sample) : NULL;
        GstCustomMeta *ser = out ? gst_buffer_get_custom_meta(out, "MsTestSerMeta") : NULL;
        GstCustomMeta *de = out ? gst_buffer_get_custom_meta(out, "MsTestDeserMeta") : NULL;
        gint a = -2, b = -3;
        CHECK(ser != NULL, "serialize_data ran on buffer");
        CHECK(de != NULL, "deserialize_data ran on buffer");
        if (ser && de) {
            gst_structure_get_int(gst_custom_meta_get_structure(ser), "seq", &a);
            gst_structure_get_int(gst_custom_meta_get_structure(de), "seq", &b);
            CHECK(a == b, "deserialize_data saw serialize_data payload");
            seen[i] = a;
        }
        if (sample)
            gst_sample_unref(sample);
    }
    CHECK(seen[1] == seen[0] + 1 && seen[2] == seen[1] + 1,
          "serialize_data called once per buffer");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(pipe);

    pipe = gst_parse_launch("videotestsrc num-buffers=1 ! video/x-raw,format=RGBA ! "
                            "nvdsmetainsert serialize-lib=/nonexistent/libnope.so ! fakesink",
                            &err);
    g_clear_error(&err);
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *m;
        GstStateChangeReturn r = gst_element_set_state(pipe, GST_STATE_PLAYING);
        m = gst_bus_timed_pop_filtered(bus, r == GST_STATE_CHANGE_FAILURE ? 0 : 5 * GST_SECOND,
                                       GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        CHECK(r == GST_STATE_CHANGE_FAILURE || (m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR),
              "unloadable serialize-lib fails start");
        if (m)
            gst_message_unref(m);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsmetautils_register(NULL), "register nvdsmetainsert+nvdsmetaextract");
    test_factories_and_props();
    test_insert_extract_roundtrip();
    test_caps_audio_and_all_video_formats();
    test_custom_serialization_lib();
    /* Negative library-loading contracts for nvdsmetainsert and nvdsmetaextract. */
    {
        const char *bad_libs[] = {"/tmp/no-such-nvds-serlib.so", EMPTY_SERLIB};
        for (size_t i = 0; i < G_N_ELEMENTS(bad_libs); i++) {
            GstElement *ins = gst_element_factory_make("nvdsmetainsert", NULL);
            GstElement *ext = gst_element_factory_make("nvdsmetaextract", NULL);
            CHECK(ins != NULL && ext != NULL, "make elements for bad lib check");
            if (ins) {
                g_object_set(ins, "serialize-lib", bad_libs[i], NULL);
                CHECK(gst_element_set_state(ins, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
                      "nvdsmetainsert rejects bad/incomplete serialize-lib");
                gst_element_set_state(ins, GST_STATE_NULL);
                gst_object_unref(ins);
            }
            if (ext) {
                g_object_set(ext, "deserialize-lib", bad_libs[i], NULL);
                CHECK(gst_element_set_state(ext, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
                      "nvdsmetaextract rejects bad/incomplete deserialize-lib");
                gst_element_set_state(ext, GST_STATE_NULL);
                gst_object_unref(ext);
            }
        }
    }
    CHECK(gst_buffer_add_video_sei_meta(NULL) == NULL, "add_video_sei_meta(NULL) returns NULL");
    CHECK(gst_buffer_get_video_sei_meta(NULL) == NULL, "get_video_sei_meta(NULL) returns NULL");
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsmetautils: all checks passed\n");
    return 0;
}
