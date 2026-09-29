/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for dsexample (issue #269).
 *
 * Derived BEFORE implementation from:
 *   - GitHub #269 / PARITY §5: factory dsexample loads a custom-lib process
 *     callback. CPU identity required; HIP optional. GREEN CUDA
 *     (gst-dsexample-cuda) not compiled.
 *   - ELEMENTS.md: factory dsexample, GST_RANK_PRIMARY, properties
 *     blur-objects, full-frame, processing-height, processing-width,
 *     batch-size, gpu-id, unique-id.
 *   - DS 9.1 gst-dsexample README / Apache plugin: unique-id default 15,
 *     processing-width 640, processing-height 480, full-frame=1,
 *     blur-objects=0, batch-size=1, gpu-id=0. In-place transform; identity
 *     when blur-objects is off (OpenCV/CUDA not required).
 */
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstdsexample.h"

#ifndef IDENTITY_LIB
#define IDENTITY_LIB ""
#endif
#ifndef CONTRACT_LIB
#define CONTRACT_LIB ""
#endif

typedef struct {
    guint created, initialized, events, processed, destroyed, properties, compatible_caps;
    guint property_sequence;
    guint gpu_id;
    gboolean caps_rgba, flags_received;
} ContractStats;

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define FRAME_DUR (GST_SECOND / 30)
#define FRAME_W 32
#define FRAME_H 24
#define PX 0x37

static const char *k_ds_props[] = {"blur-objects",     "full-frame", "processing-height",
                                   "processing-width", "batch-size", "gpu-id",
                                   "unique-id"};

static GstElement *make_ex(void)
{
    GstElement *e = gst_element_factory_make("dsexample", NULL);
    CHECK(e != NULL, "dsexample factory");
    return e;
}

static gboolean caps_has(const GstCaps *caps, const char *needle)
{
    gchar *s;
    gboolean ok;

    if (!caps)
        return FALSE;
    s = gst_caps_to_string(caps);
    ok = s && strstr(s, needle) != NULL;
    g_free(s);
    return ok;
}

static void test_factory_gtype_rank(void)
{
    GstElement *e = make_ex();
    GstElementFactory *f;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BASE_TRANSFORM(e), "dsexample is GstBaseTransform");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "dsexample") == 0, "factory name dsexample");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY (ELEMENTS.md)");
    }
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_ex();
    GObjectClass *klass;
    size_t i;

    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    for (i = 0; i < G_N_ELEMENTS(k_ds_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_ds_props[i]);
        CHECK(ps != NULL, k_ds_props[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_ex();
    guint unique = 0, gpu = 99, batch = 0;
    gint pw = 0, ph = 0;
    gboolean full = FALSE, blur = TRUE;

    if (!e)
        return;
    g_object_get(e, "unique-id", &unique, "processing-width", &pw, "processing-height", &ph,
                 "full-frame", &full, "blur-objects", &blur, "gpu-id", &gpu, "batch-size", &batch,
                 NULL);
    CHECK(unique == 15, "unique-id default 15");
    CHECK(pw == 640, "processing-width default 640");
    CHECK(ph == 480, "processing-height default 480");
    CHECK(full == TRUE, "full-frame default TRUE");
    CHECK(blur == FALSE, "blur-objects default FALSE");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(batch == 1, "batch-size default 1");
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_ex();
    guint unique = 0, gpu = 0, batch = 0;
    gint pw = 0, ph = 0;
    gboolean full = TRUE, blur = FALSE;

    if (!e)
        return;
    g_object_set(e, "unique-id", 7u, "processing-width", 320, "processing-height", 240,
                 "full-frame", FALSE, "blur-objects", TRUE, "gpu-id", 1u, "batch-size", 4u, NULL);
    g_object_get(e, "unique-id", &unique, "processing-width", &pw, "processing-height", &ph,
                 "full-frame", &full, "blur-objects", &blur, "gpu-id", &gpu, "batch-size", &batch,
                 NULL);
    CHECK(unique == 7, "unique-id roundtrip");
    CHECK(pw == 320 && ph == 240, "processing size roundtrip");
    CHECK(full == FALSE, "full-frame FALSE");
    CHECK(blur == TRUE, "blur-objects TRUE");
    CHECK(gpu == 1 && batch == 4, "gpu-id/batch-size roundtrip");
    gst_object_unref(e);
}

static void test_pad_caps(void)
{
    GstElement *e = make_ex();
    GstElementClass *klass;
    GstPadTemplate *sink, *src;
    GstCaps *caps;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    sink = gst_element_class_get_pad_template(klass, "sink");
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(sink && GST_PAD_TEMPLATE_PRESENCE(sink) == GST_PAD_ALWAYS, "sink ALWAYS");
    CHECK(src && GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS");
    if (sink) {
        caps = gst_pad_template_get_caps(sink);
        CHECK(caps_has(caps, "video/x-raw"), "sink video/x-raw");
        CHECK(caps_has(caps, "RGBA") || caps_has(caps, "NV12"), "sink RGBA or NV12");
        if (caps)
            gst_caps_unref(caps);
    }
    gst_object_unref(e);
}

static GstBuffer *make_rgba(guint8 fill, GstClockTime pts)
{
    gsize sz = (gsize)FRAME_W * FRAME_H * 4;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, sz, NULL);
    GstMapInfo map;

    if (!buf)
        return NULL;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        memset(map.data, fill, map.size);
        gst_buffer_unmap(buf, &map);
    }
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = FRAME_DUR;
    return buf;
}

static guint8 px_at(GstBuffer *buf, gint x, gint y, gint c)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, FRAME_W, FRAME_H);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        if (p)
            v = p[y * stride + x * 4 + c];
    }
    gst_video_frame_unmap(&f);
    return v;
}

static void run_identity(const char *extra, int n_in)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstStateChangeReturn sr;
    int n_out = 0;
    int i;
    gchar *desc;

    desc = g_strdup_printf("appsrc name=s format=time is-live=false block=true "
                           "caps=video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1 ! "
                           "dsexample %s ! appsink name=out sync=false drop=false",
                           FRAME_W, FRAME_H, extra ? extra : "");
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse dsexample pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr != GST_STATE_CHANGE_FAILURE && src) {
        for (i = 0; i < n_in; i++)
            CHECK(gst_app_src_push_buffer(GST_APP_SRC(src), make_rgba(PX, i * FRAME_DUR)) ==
                      GST_FLOW_OK,
                  "push");
        CHECK(gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK, "EOS");
        for (;;) {
            GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 2 * GST_SECOND);
            GstBuffer *buf;
            if (!sample)
                break;
            buf = gst_sample_get_buffer(sample);
            CHECK(buf && px_at(buf, 2, 2, 0) == PX && px_at(buf, 2, 2, 1) == PX, "identity pixels");
            n_out++;
            gst_sample_unref(sample);
        }
        CHECK(n_out == n_in, "dsexample passes frames");
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void test_identity_builtin(void)
{
    run_identity("blur-objects=false", 4);
}

static void test_identity_customlib(void)
{
    gchar *extra;

    CHECK(IDENTITY_LIB[0] != '\0', "IDENTITY_LIB");
    extra = g_strdup_printf("customlib-name=\"%s\"", IDENTITY_LIB);
    run_identity(extra, 3);
    g_free(extra);
}

static void test_async_library_owns_output(void)
{
    gchar *extra = g_strdup_printf("customlib-name=\"%s\"", CONTRACT_LIB);
    g_setenv("CONTRACT_ASYNC", "1", TRUE);
    run_identity(extra, 1);
    g_unsetenv("CONTRACT_ASYNC");
    g_free(extra);
}

static void test_customlib_caps_and_events(void)
{
    void *module = dlopen(CONTRACT_LIB, RTLD_NOW | RTLD_LOCAL);
    const ContractStats *(*get_stats)(void);
    void (*reset_stats)(void);
    const ContractStats *stats;
    gchar *extra;

    CHECK(module != NULL, "contract library loads");
    if (!module)
        return;
    get_stats = dlsym(module, "ContractGetStats");
    reset_stats = dlsym(module, "ContractResetStats");
    CHECK(get_stats && reset_stats, "contract probes exported");
    if (!get_stats || !reset_stats) {
        dlclose(module);
        return;
    }
    reset_stats();
    extra = g_strdup_printf("customlib-name=\"%s\"", CONTRACT_LIB);
    run_identity(extra, 2);
    g_free(extra);
    stats = get_stats();
    CHECK(stats->created == 1 && stats->destroyed == 1, "dsexample custom library lifecycle");
    CHECK(stats->initialized >= 1 && stats->caps_rgba, "dsexample negotiated caps callback");
    CHECK(stats->compatible_caps >= 1, "dsexample compatible caps callback");
    CHECK(stats->events >= 3, "dsexample stream events callback");
    CHECK(stats->processed == 2, "dsexample ProcessBuffer per frame");
    dlclose(module);
}

static void test_customlib_restricts_caps_query(void)
{
    GstElement *e = make_ex();
    GstPad *src;
    GstCaps *caps;

    if (!e)
        return;
    g_setenv("CONTRACT_RESTRICT_RGBA", "1", TRUE);
    g_object_set(e, "customlib-name", CONTRACT_LIB, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "restricted dsexample customlib starts");
    src = gst_element_get_static_pad(e, "src");
    caps = gst_pad_query_caps(src, NULL);
    CHECK(caps_has(caps, "RGBA") && !caps_has(caps, "NV12"),
          "dsexample customlib restriction narrows advertised src caps");
    if (caps)
        gst_caps_unref(caps);
    gst_object_unref(src);
    gst_element_set_state(e, GST_STATE_NULL);
    g_unsetenv("CONTRACT_RESTRICT_RGBA");
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_dsexample_register(NULL), "register dsexample");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pad_caps();
    test_identity_builtin();
    test_identity_customlib();
    test_async_library_owns_output();
    test_customlib_caps_and_events();
    test_customlib_restricts_caps_query();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("dsexample: all checks passed\n");
    return 0;
}
