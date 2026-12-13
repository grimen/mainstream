/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsvideotemplate.
 *
 * Derived BEFORE implementation from:
 *   - / PARITY §5: factories nvdsvideotemplate + dsexample load a
 *     custom-lib process callback (GREEN in-tree). HIP optional; CPU identity
 *     required. In: customlib-name / customlib-props DS names. Test: identity
 *     custom-lib passes frames. GREEN CUDA not compiled. Out: includes/.
 *     Do not rewrite nvvideoconvert.
 *   - ELEMENTS.md: factory nvdsvideotemplate, GST_RANK_PRIMARY, properties
 *     dummy-meta-insert, fill-dummy-batch-meta, config-file, customlib-name,
 *     customlib-props, props-values, gpu-id.
 *   - Public DS 9.1 plugin doc (DS_plugin_gst-nvdsvideotemplate.html):
 *     GstBaseTransform template; NVMM or RAW NV12/RGBA; customlib-name default
 *     null; customlib-props key:value (settable multiple times); gpu-id=0;
 *     dummy-meta-insert / fill-dummy-batch-meta default false; config-file
 *     takes precedence over individual properties. ProcessBuffer hook.
 *
 * CPU: factory / props / identity pixel pass-through. GPU extra is
 * test_nvdsvideotemplate_gpu.c (SKIP without HIP).
 */
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsvideotemplate.h"

#ifndef IDENTITY_LIB
#define IDENTITY_LIB ""
#endif
#ifndef FIXTURE_DIR
#define FIXTURE_DIR "."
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
#define PX 0x42

static const char *k_ds_props[] = {"customlib-name",    "customlib-props",       "gpu-id",
                                   "dummy-meta-insert", "fill-dummy-batch-meta", "config-file",
                                   "props-values"};

static GstElement *make_vt(void)
{
    GstElement *e = gst_element_factory_make("nvdsvideotemplate", NULL);
    CHECK(e != NULL, "nvdsvideotemplate factory");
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
    GstElement *e = make_vt();
    GstElementFactory *f;
    GstElementClass *klass;
    const gchar *klass_str;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BASE_TRANSFORM(e), "nvdsvideotemplate is GstBaseTransform");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvdsvideotemplate") == 0, "factory name nvdsvideotemplate");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY (ELEMENTS.md)");
    }
    klass = GST_ELEMENT_GET_CLASS(e);
    klass_str = gst_element_class_get_metadata(klass, GST_ELEMENT_METADATA_KLASS);
    CHECK(klass_str && strstr(klass_str, "Filter") != NULL, "klass Filter");
    CHECK(gst_element_class_get_pad_template(klass, "sink") != NULL, "sink pad template");
    CHECK(gst_element_class_get_pad_template(klass, "src") != NULL, "src pad template");
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_vt();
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
    GstElement *e = make_vt();
    gchar *lib = (gchar *)"x";
    gchar *props = (gchar *)"x";
    gchar *cfg = (gchar *)"x";
    guint gpu = 99;
    gboolean dummy = TRUE;
    gboolean fill = TRUE;

    if (!e)
        return;
    g_object_get(e, "customlib-name", &lib, "customlib-props", &props, "config-file", &cfg,
                 "gpu-id", &gpu, "dummy-meta-insert", &dummy, "fill-dummy-batch-meta", &fill, NULL);
    CHECK(lib == NULL, "customlib-name default NULL");
    CHECK(props == NULL, "customlib-props default NULL");
    CHECK(cfg == NULL, "config-file default NULL");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(dummy == FALSE, "dummy-meta-insert default FALSE");
    CHECK(fill == FALSE, "fill-dummy-batch-meta default FALSE");
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_vt();
    gchar *lib = NULL;
    gchar *props = NULL;
    guint gpu = 0;
    gboolean dummy = FALSE;
    gboolean fill = FALSE;

    if (!e)
        return;
    g_object_set(e, "customlib-name", "/tmp/libcustom_impl.so", "customlib-props", "key1:value1",
                 "gpu-id", 2u, "dummy-meta-insert", TRUE, "fill-dummy-batch-meta", TRUE, NULL);
    g_object_get(e, "customlib-name", &lib, "customlib-props", &props, "gpu-id", &gpu,
                 "dummy-meta-insert", &dummy, "fill-dummy-batch-meta", &fill, NULL);
    CHECK(lib && strcmp(lib, "/tmp/libcustom_impl.so") == 0, "customlib-name roundtrip");
    CHECK(props && strcmp(props, "key1:value1") == 0, "customlib-props last string");
    CHECK(gpu == 2, "gpu-id roundtrip");
    CHECK(dummy == TRUE, "dummy-meta-insert TRUE");
    CHECK(fill == TRUE, "fill-dummy-batch-meta TRUE");
    g_free(lib);
    g_free(props);
    g_object_set(e, "customlib-props", "key2:value2", NULL);
    g_object_get(e, "customlib-props", &props, NULL);
    CHECK(props && strcmp(props, "key2:value2") == 0, "customlib-props second set is last string");
    g_free(props);
    gst_object_unref(e);
}

static void test_pad_caps(void)
{
    GstElement *e = make_vt();
    GstElementClass *klass;
    GstPadTemplate *sink, *src;
    GstCaps *caps;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    sink = gst_element_class_get_pad_template(klass, "sink");
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(sink && GST_PAD_TEMPLATE_DIRECTION(sink) == GST_PAD_SINK, "sink SINK");
    CHECK(src && GST_PAD_TEMPLATE_DIRECTION(src) == GST_PAD_SRC, "src SRC");
    CHECK(sink && GST_PAD_TEMPLATE_PRESENCE(sink) == GST_PAD_ALWAYS, "sink ALWAYS");
    CHECK(src && GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS");
    if (sink) {
        caps = gst_pad_template_get_caps(sink);
        CHECK(caps_has(caps, "video/x-raw"), "sink video/x-raw");
        CHECK(caps_has(caps, "RGBA") && caps_has(caps, "NV12"), "sink RGBA+NV12");
        if (caps)
            gst_caps_unref(caps);
    }
    if (src) {
        caps = gst_pad_template_get_caps(src);
        CHECK(caps_has(caps, "video/x-raw"), "src video/x-raw");
        CHECK(caps_has(caps, "NVMM") || caps_has(caps, "RGBA"), "src NVMM or RGBA");
        if (caps)
            gst_caps_unref(caps);
    }
    gst_object_unref(e);
}

static void test_config_file_precedence(void)
{
    GstElement *e = make_vt();
    gchar *path;
    guint gpu = 0;
    gboolean dummy = FALSE;
    gboolean fill = FALSE;
    gchar *props = NULL;

    if (!e)
        return;
    path = g_build_filename(FIXTURE_DIR, "config_videotemplate.txt", NULL);
    g_object_set(e, "config-file", path, NULL);
    g_object_set(e, "gpu-id", 0u, "dummy-meta-insert", FALSE, "fill-dummy-batch-meta", FALSE, NULL);
    g_object_get(e, "gpu-id", &gpu, "dummy-meta-insert", &dummy, "fill-dummy-batch-meta", &fill,
                 "customlib-props", &props, NULL);
    CHECK(gpu == 3, "config-file gpu-id=3 wins over later gpu-id=0");
    CHECK(dummy == TRUE, "config-file dummy-meta-insert=1");
    CHECK(fill == TRUE, "config-file fill-dummy-batch-meta=true");
    CHECK(props && strstr(props, "hip-fill") != NULL, "config-file customlib-props");
    g_free(props);
    g_free(path);
    gst_object_unref(e);
}

static GstBuffer *make_rgba(guint8 fill, GstClockTime pts)
{
    gsize sz = (gsize)FRAME_W * FRAME_H * 4;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, sz, NULL);
    GstMapInfo map;

    CHECK(buf != NULL, "alloc rgba");
    if (!buf)
        return NULL;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        memset(map.data, fill, map.size);
        gst_buffer_unmap(buf, &map);
    }
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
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
        if (p && x >= 0 && y >= 0 && x < FRAME_W && y < FRAME_H)
            v = p[y * stride + x * 4 + c];
    }
    gst_video_frame_unmap(&f);
    return v;
}

static void run_identity_pipeline(const char *lib, const char *props, int expect_n)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstStateChangeReturn sr;
    int n_out = 0;
    int i;
    gchar *desc;

    if (lib && lib[0])
        desc = g_strdup_printf("appsrc name=s format=time is-live=false block=true "
                               "caps=video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1 ! "
                               "nvdsvideotemplate customlib-name=\"%s\" %s ! "
                               "appsink name=out sync=false drop=false",
                               FRAME_W, FRAME_H, lib, props);
    else
        desc = g_strdup_printf("appsrc name=s format=time is-live=false block=true "
                               "caps=video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1 ! "
                               "nvdsvideotemplate ! appsink name=out sync=false drop=false",
                               FRAME_W, FRAME_H);

    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse nvdsvideotemplate pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(src && sink, "pipeline elements");
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr != GST_STATE_CHANGE_FAILURE && src) {
        for (i = 0; i < expect_n; i++) {
            GstFlowReturn fr =
                gst_app_src_push_buffer(GST_APP_SRC(src), make_rgba(PX, i * FRAME_DUR));
            CHECK(fr == GST_FLOW_OK, "push identity frame");
        }
        CHECK(gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK, "EOS");
        for (;;) {
            GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 2 * GST_SECOND);
            GstBuffer *buf;
            if (!sample)
                break;
            buf = gst_sample_get_buffer(sample);
            CHECK(buf != NULL, "identity output buffer");
            if (buf) {
                CHECK(px_at(buf, 1, 1, 0) == PX, "identity R unchanged");
                CHECK(px_at(buf, 1, 1, 1) == PX, "identity G unchanged");
                CHECK(px_at(buf, 1, 1, 2) == PX, "identity B unchanged");
                CHECK(GST_BUFFER_PTS(buf) == (GstClockTime)n_out * FRAME_DUR,
                      "identity PTS preserved");
            }
            n_out++;
            gst_sample_unref(sample);
        }
        CHECK(n_out == expect_n, "identity custom-lib passes all frames");
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void test_identity_customlib_passes_frames(void)
{
    CHECK(IDENTITY_LIB[0] != '\0', "IDENTITY_LIB path compiled in");
    run_identity_pipeline(IDENTITY_LIB, "", 4);
}

static void test_identity_without_customlib(void)
{
    run_identity_pipeline(NULL, "", 3);
}

static void test_async_library_owns_output(void)
{
    g_setenv("CONTRACT_ASYNC", "1", TRUE);
    run_identity_pipeline(CONTRACT_LIB, "", 1);
    g_unsetenv("CONTRACT_ASYNC");
}

static void test_async_cxx_library_owns_input_until_eos(void)
{
    run_identity_pipeline(CXX_LIB, "customlib-props=mode:async-eos", 1);
}

static void test_missing_customlib_fails_ready(void)
{
    GError *err = NULL;
    GstElement *pipe;
    GstStateChangeReturn sr;

    pipe = gst_parse_launch("fakesrc num-buffers=1 ! nvdsvideotemplate "
                            "customlib-name=/no/such/libnvdscustom_missing.so ! fakesink",
                            &err);
    CHECK(pipe != NULL, "parse missing customlib pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr == GST_STATE_CHANGE_FAILURE, "missing customlib-name fails PLAYING");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

static void test_props_values_query(void)
{
    GstElement *e = make_vt();
    gchar *vals = (gchar *)"x";

    if (!e)
        return;
    g_setenv("NVDS_CUSTOMLIB", IDENTITY_LIB, TRUE);
    g_object_get(e, "props-values", &vals, NULL);
    CHECK(vals != NULL && strstr(vals, "hip-fill") != NULL,
          "props-values lists identity QueryProperties");
    g_free(vals);
    g_unsetenv("NVDS_CUSTOMLIB");
    gst_object_unref(e);
}

static void test_customlib_restricts_caps_query(void)
{
    GstElement *e = make_vt();
    GstPad *src;
    GstCaps *caps;

    if (!e)
        return;
    g_setenv("CONTRACT_RESTRICT_RGBA", "1", TRUE);
    g_object_set(e, "customlib-name", CONTRACT_LIB, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "restricted customlib starts");
    src = gst_element_get_static_pad(e, "src");
    caps = gst_pad_query_caps(src, NULL);
    CHECK(caps_has(caps, "RGBA") && !caps_has(caps, "NV12"),
          "customlib restriction narrows advertised src caps");
    if (caps)
        gst_caps_unref(caps);
    gst_object_unref(src);
    gst_element_set_state(e, GST_STATE_NULL);
    g_unsetenv("CONTRACT_RESTRICT_RGBA");
    gst_object_unref(e);
}

static guint caps_criticals;

static void count_criticals(const gchar *domain, GLogLevelFlags level, const gchar *message,
                            gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    caps_criticals++;
    g_printerr("CRITICAL during caps query: %s\n", message);
}

/* DeepStream calls GetCompatibleCaps from fixate_caps, which owns othercaps,
 * so the library owns the othercaps it is given (its sample libraries
 * truncate and return it). The element must hand over a reference of its
 * own: repeated caps queries stay valid and raise no GStreamer criticals. */
static void test_ds_library_owns_othercaps(void)
{
    GstElement *e = make_vt();
    GstPad *src;
    guint handler;

    if (!e)
        return;
    g_setenv("CONTRACT_DS_TRUNCATE", "1", TRUE);
    g_object_set(e, "customlib-name", CONTRACT_LIB, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "DS-style customlib starts");
    caps_criticals = 0;
    handler = g_log_set_handler("GStreamer", G_LOG_LEVEL_CRITICAL, count_criticals, NULL);
    src = gst_element_get_static_pad(e, "src");
    for (int i = 0; i < 3; i++) {
        GstCaps *caps = gst_pad_query_caps(src, NULL);
        CHECK(caps && GST_IS_CAPS(caps) && caps_has(caps, "NV12"),
              "caps query through a DS-style customlib");
        if (caps)
            gst_caps_unref(caps);
    }
    g_log_remove_handler("GStreamer", handler);
    CHECK(caps_criticals == 0, "no GStreamer criticals from othercaps ownership");
    gst_object_unref(src);
    gst_element_set_state(e, GST_STATE_NULL);
    g_unsetenv("CONTRACT_DS_TRUNCATE");
    gst_object_unref(e);
}

static void test_rejected_customlib_property_fails_start(void)
{
    GError *err = NULL;
    GstElement *pipe;
    gchar *desc = g_strdup_printf("fakesrc num-buffers=1 ! nvdsvideotemplate "
                                  "customlib-name=\"%s\" customlib-props=reject:1 ! fakesink",
                                  CONTRACT_LIB);

    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "reject-property pipeline parses");
    g_clear_error(&err);
    if (!pipe)
        return;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE,
          "rejected customlib property fails startup");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

/* DS template contract: init receives negotiated caps, events reach the library,
 * repeated customlib-props reach SetProperty, and identity preserves pixels. */
static void test_customlib_callbacks(void)
{
    void *module = dlopen(CONTRACT_LIB, RTLD_NOW | RTLD_LOCAL);
    const ContractStats *(*get_stats)(void);
    void (*reset_stats)(void);
    const ContractStats *stats;
    GstElement *pipe, *src, *sink;
    GstSample *sample;
    GstStateChangeReturn sr;
    GError *err = NULL;
    gchar *desc;

    CHECK(module != NULL, "contract custom library loads");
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
    desc = g_strdup_printf("appsrc name=s format=time caps=video/x-raw,format=RGBA,width=%d,"
                           "height=%d,framerate=30/1 ! nvdsvideotemplate "
                           "customlib-name=\"%s\" gpu-id=2 dummy-meta-insert=true "
                           "fill-dummy-batch-meta=true customlib-props=mode:first "
                           "customlib-props=mode:second ! appsink name=out sync=false",
                           FRAME_W, FRAME_H, CONTRACT_LIB);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "contract pipeline parses");
    g_clear_error(&err);
    if (!pipe) {
        dlclose(module);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "contract pipeline starts");
    if (sr != GST_STATE_CHANGE_FAILURE && src && sink) {
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(src), make_rgba(PX, 0)) == GST_FLOW_OK,
              "contract frame pushed");
        sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 2 * GST_SECOND);
        CHECK(sample != NULL, "contract frame received");
        if (sample) {
            CHECK(px_at(gst_sample_get_buffer(sample), 1, 1, 0) == PX,
                  "contract library leaves pixels unchanged");
            gst_sample_unref(sample);
        }
        CHECK(gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK, "contract EOS");
        {
            GstBus *bus = gst_element_get_bus(pipe);
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 2 * GST_SECOND, GST_MESSAGE_EOS);
            CHECK(msg != NULL, "contract EOS received");
            if (msg)
                gst_message_unref(msg);
            gst_object_unref(bus);
        }
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    stats = get_stats();
    CHECK(stats->created == 1 && stats->destroyed == 1, "library lifecycle once");
    CHECK(stats->initialized >= 1 && stats->caps_rgba, "negotiated caps initialized");
    CHECK(stats->compatible_caps >= 1, "compatible caps queried from custom library");
    CHECK(stats->events >= 3, "stream events delivered");
    CHECK(stats->processed == 1, "ProcessBuffer called once");
    CHECK(stats->properties == 2 && stats->property_sequence == 12,
          "repeated customlib-props delivered in order");
    CHECK(stats->gpu_id == 2 && stats->flags_received, "create options delivered");
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    dlclose(module);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsvideotemplate_register(NULL), "register nvdsvideotemplate");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pad_caps();
    test_config_file_precedence();
    test_identity_customlib_passes_frames();
    test_identity_without_customlib();
    test_async_library_owns_output();
    test_async_cxx_library_owns_input_until_eos();
    test_missing_customlib_fails_ready();
    test_props_values_query();
    test_customlib_restricts_caps_query();
    test_ds_library_owns_othercaps();
    test_rejected_customlib_property_fails_start();
    test_customlib_callbacks();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsvideotemplate: all checks passed\n");
    return 0;
}
