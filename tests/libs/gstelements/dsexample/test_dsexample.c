/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for dsexample.
 *
 * Derived BEFORE implementation from:
 *   - / PARITY §5: factory dsexample loads a custom-lib process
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
#include <glib/gstdio.h>

#include "dsexample_blur.h"
#include "gstdsexample.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#ifndef IDENTITY_LIB
#define IDENTITY_LIB ""
#endif
#ifndef CONTRACT_LIB
#define CONTRACT_LIB ""
#endif
#ifndef TEST_LIB
#define TEST_LIB ""
#endif
#ifndef SCRATCH_DIR
#define SCRATCH_DIR "."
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
    {
        gchar *lib = NULL;
        g_object_get(e, "customlib-name", &lib, NULL);
        CHECK(lib == NULL, "customlib-name default unset (identity)");
        g_object_set(e, "customlib-name", "libx.so", NULL);
        g_object_get(e, "customlib-name", &lib, NULL);
        CHECK(g_strcmp0(lib, "libx.so") == 0, "customlib-name roundtrip");
        g_free(lib);
    }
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

/* ---- shared helpers for the customlib, blur and evidence contracts ---- */

typedef struct {
    int n_out;
    gboolean error;
    gboolean eos;
} RunResult;

typedef struct {
    gint class_id;
    gfloat confidence, left, top, width, height;
} Box;

/* An NvDsBatchMeta with one frame (frame_num, source_id) carrying n boxes, as
 * nvstreammux + nvinfer leave it on the buffer dsexample receives. */
static void attach_batch(GstBuffer *buf, gint frame_num, guint source_id, const Box *boxes, int n)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsMeta *meta;
    int i;

    frame->batch_id = 0;
    frame->frame_num = frame_num;
    frame->source_id = source_id;
    nvds_add_frame_meta_to_batch(batch, frame);
    for (i = 0; i < n; i++) {
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->class_id = boxes[i].class_id;
        obj->confidence = boxes[i].confidence;
        obj->rect_params.left = boxes[i].left;
        obj->rect_params.top = boxes[i].top;
        obj->rect_params.width = boxes[i].width;
        obj->rect_params.height = boxes[i].height;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                    nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
}

/* RGBA frame whose pixel (x, y) is (x*7, y*11, x+y, 255): no two neighbours
 * are equal, so any box filter changes interior pixels. */
static GstBuffer *make_pattern(GstClockTime pts)
{
    GstBuffer *buf = make_rgba(0, pts);
    GstMapInfo map;
    int x, y;

    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        for (y = 0; y < FRAME_H; y++)
            for (x = 0; x < FRAME_W; x++) {
                guint8 *p = map.data + ((gsize)y * FRAME_W + x) * 4;
                p[0] = (guint8)(x * 7);
                p[1] = (guint8)(y * 11);
                p[2] = (guint8)(x + y);
                p[3] = 255;
            }
        gst_buffer_unmap(buf, &map);
    }
    return buf;
}

/* Pushes bufs (ownership taken) through appsrc caps=<caps> ! dsexample <extra>
 * ! appsink. Output buffers are kept in *out (if given). With eos FALSE the
 * pipeline is torn down after the frames arrive, without an EOS. */
/* When set, run_frames turns blur-objects on after the element started. */
static gboolean g_blur_after_start;

static void run_frames(const char *caps, const char *extra, GstBuffer **bufs, int n, gboolean eos,
                       RunResult *r, GPtrArray *out)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstBus *bus;
    gchar *desc;
    int i;

    memset(r, 0, sizeof(*r));
    desc = g_strdup_printf("appsrc name=s format=time is-live=false block=true ! "
                           "dsexample name=ex %s ! appsink name=out sync=false drop=false",
                           extra ? extra : "");
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse run_frames pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        for (i = 0; i < n; i++)
            gst_buffer_unref(bufs[i]);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    bus = gst_element_get_bus(pipe);
    {
        GstCaps *c = caps ? gst_caps_from_string(caps) : NULL;
        CHECK(!caps || c != NULL, "appsrc caps parse");
        g_object_set(src, "caps", c, NULL);
        if (c)
            gst_caps_unref(c);
    }
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        r->error = TRUE;
        for (i = 0; i < n; i++)
            gst_buffer_unref(bufs[i]);
    }
    else {
        if (g_blur_after_start) {
            GstElement *ex = gst_bin_get_by_name(GST_BIN(pipe), "ex");
            g_object_set(ex, "blur-objects", TRUE, NULL);
            gst_object_unref(ex);
        }
        for (i = 0; i < n; i++)
            gst_app_src_push_buffer(GST_APP_SRC(src), bufs[i]);
        if (eos)
            gst_app_src_end_of_stream(GST_APP_SRC(src));
        while (r->n_out < (eos ? G_MAXINT : n)) {
            GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND);
            if (!sample)
                break;
            if (out)
                g_ptr_array_add(out, gst_buffer_ref(gst_sample_get_buffer(sample)));
            r->n_out++;
            gst_sample_unref(sample);
        }
        r->eos = gst_app_sink_is_eos(GST_APP_SINK(sink));
    }
    for (;;) {
        GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        if (!m)
            break;
        r->error = TRUE;
        gst_message_unref(m);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

#define RGBA_CAPS "video/x-raw,format=RGBA,width=32,height=24,framerate=30/1"

static gchar *testlib_extra(const char *more)
{
    return g_strdup_printf("customlib-name=\"%s\" %s", TEST_LIB, more ? more : "");
}

/* ---- GObject property contract ---- */

static guint g_warnings;
static void count_warning(const gchar *domain, GLogLevelFlags level, const gchar *msg,
                          gpointer user)
{
    (void)domain;
    (void)level;
    (void)user;
    if (msg && strstr(msg, "invalid") && strstr(msg, "property id"))
        g_warnings++;
}

static void test_invalid_property_id_warns(void)
{
    GstElement *e = make_ex();
    GObjectClass *klass;
    GParamSpec *ps;
    GValue v = G_VALUE_INIT;
    guint h;

    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    ps = g_object_class_find_property(klass, "unique-id");
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 3);
    g_warnings = 0;
    h = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_warning, NULL);
    klass->set_property(G_OBJECT(e), 999, &v, ps);
    klass->get_property(G_OBJECT(e), 999, &v, ps);
    g_log_remove_handler(NULL, h);
    CHECK(g_warnings == 2, "unknown property id warns on set and get");
    {
        guint unique = 0;
        g_object_get(e, "unique-id", &unique, NULL);
        CHECK(unique == 15, "unknown property id leaves unique-id unchanged");
    }
    g_value_unset(&v);
    gst_object_unref(e);
}

/* ---- custom library callback contract (customlib.h) ---- */

static void test_customlib_open_failure(void)
{
    GstElement *e = make_ex();
    GstStateChangeReturn r;

    if (!e)
        return;
    g_object_set(e, "customlib-name", SCRATCH_DIR "/no-such-customlib.so", NULL);
    r = gst_element_set_state(e, GST_STATE_PAUSED);
    CHECK(r == GST_STATE_CHANGE_FAILURE, "missing customlib-name fails READY->PAUSED");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_customlib_rejects_caps(void)
{
    gchar *extra = testlib_extra(NULL);
    GstBuffer *b[1];
    RunResult r;

    b[0] = make_rgba(PX, 0);
    g_setenv("DSX_INIT_FAIL", "1", TRUE);
    run_frames(RGBA_CAPS, extra, b, 1, TRUE, &r, NULL);
    g_unsetenv("DSX_INIT_FAIL");
    CHECK(r.error && r.n_out == 0, "SetInitParams 0 fails negotiation, no frame passes");
    g_free(extra);
}

static void test_customlib_compatible_caps_null(void)
{
    GstElement *e = make_ex();
    GstPad *src;
    GstCaps *caps;

    if (!e)
        return;
    g_setenv("DSX_COMPAT_NULL", "1", TRUE);
    g_object_set(e, "customlib-name", TEST_LIB, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "test customlib starts");
    src = gst_element_get_static_pad(e, "src");
    caps = gst_pad_query_caps(src, NULL);
    CHECK(caps && gst_caps_is_empty(caps), "GetCompatibleCaps NULL: nothing is compatible");
    if (caps)
        gst_caps_unref(caps);
    gst_object_unref(src);
    gst_element_set_state(e, GST_STATE_NULL);
    g_unsetenv("DSX_COMPAT_NULL");
    gst_object_unref(e);
}

static void check_filtered_query(const char *lib)
{
    GstElement *e = make_ex();
    GstPad *src;
    GstCaps *filter, *caps;

    if (!e)
        return;
    if (lib)
        g_object_set(e, "customlib-name", lib, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "dsexample starts for caps query");
    src = gst_element_get_static_pad(e, "src");
    filter = gst_caps_from_string("video/x-raw,format=NV12");
    caps = gst_pad_query_caps(src, filter);
    CHECK(caps && !gst_caps_is_empty(caps), "filtered caps query is not empty");
    CHECK(caps && gst_caps_is_subset(caps, filter), "caps query result is within the filter");
    CHECK(!caps_has(caps, "RGBA"), "filter removes RGBA from the answer");
    if (caps)
        gst_caps_unref(caps);
    gst_caps_unref(filter);
    gst_object_unref(src);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_caps_query_filter(void)
{
    check_filtered_query(NULL);
    check_filtered_query(TEST_LIB);
}

static void test_customlib_rejects_event(void)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch("dsexample name=ex ! fakesink async=false", &err);
    GstElement *e;
    GstPad *sink;
    gboolean accepted, rejected;

    CHECK(pipe != NULL, "event pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    e = gst_bin_get_by_name(GST_BIN(pipe), "ex");
    g_object_set(e, "customlib-name", TEST_LIB, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "event pipeline PLAYING");
    sink = gst_element_get_static_pad(e, "sink");
    accepted = gst_pad_send_event(sink, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB,
                                                             gst_structure_new_empty("dsx-test")));
    g_setenv("DSX_EVENT_REJECT", "custom-downstream-oob", TRUE);
    rejected = gst_pad_send_event(sink, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM_OOB,
                                                             gst_structure_new_empty("dsx-test")));
    g_unsetenv("DSX_EVENT_REJECT");
    CHECK(accepted, "HandleEvent 1: event continues downstream");
    CHECK(!rejected, "HandleEvent 0: event is not forwarded");
    gst_object_unref(sink);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(e);
    gst_object_unref(pipe);
}

static void test_customlib_drop_and_error(void)
{
    gchar *extra = testlib_extra(NULL);
    GstBuffer *b[2];
    RunResult r;

    b[0] = make_rgba(PX, 0);
    b[1] = make_rgba(PX, FRAME_DUR);
    g_setenv("DSX_PROCESS", "drop", TRUE);
    run_frames(RGBA_CAPS, extra, b, 2, TRUE, &r, NULL);
    CHECK(r.n_out == 0 && !r.error && r.eos, "ProcessBuffer DROP: no frame, no error, EOS");

    b[0] = make_rgba(PX, 0);
    g_setenv("DSX_PROCESS", "error", TRUE);
    run_frames(RGBA_CAPS, extra, b, 1, TRUE, &r, NULL);
    CHECK(r.n_out == 0 && r.error, "ProcessBuffer ERROR: flow error, no frame");
    g_unsetenv("DSX_PROCESS");
    g_free(extra);
}

/* start/stop/finalize own the custom library: a second start replaces the
 * context, and an element finalized while started still destroys it. */
static void test_customlib_context_lifetime(void)
{
    void *module = dlopen(CONTRACT_LIB, RTLD_NOW | RTLD_LOCAL);
    const ContractStats *(*get_stats)(void);
    void (*reset_stats)(void);
    GstElement *e;
    GstBaseTransformClass *bt;

    CHECK(module != NULL, "contract library loads");
    if (!module)
        return;
    get_stats = dlsym(module, "ContractGetStats");
    reset_stats = dlsym(module, "ContractResetStats");
    if (!get_stats || !reset_stats) {
        CHECK(FALSE, "contract probes exported");
        dlclose(module);
        return;
    }
    reset_stats();
    e = make_ex();
    g_object_set(e, "customlib-name", CONTRACT_LIB, NULL);
    bt = GST_BASE_TRANSFORM_GET_CLASS(e);
    CHECK(bt->start(GST_BASE_TRANSFORM(e)), "first start");
    CHECK(bt->start(GST_BASE_TRANSFORM(e)), "second start");
    CHECK(get_stats()->created == 2 && get_stats()->destroyed == 1,
          "second start destroys the first context");
    gst_object_unref(e);
    CHECK(get_stats()->destroyed == 2, "finalize destroys a started context");
    dlclose(module);
}

/* ---- blur-objects (DS 9.1 gst-dsexample: object mode, RGBA, OpenCV) ---- */

/* Takes a lone dsexample to PAUSED (GstBaseTransform runs start() on the way).
 * Returns TRUE when the state change succeeded. *stream_failed is set when the
 * element posted a GST_STREAM_ERROR_FAILED error on its bus. */
static gboolean start_alone(gboolean full_frame, gboolean blur, gboolean *stream_failed)
{
    GstElement *ex = gst_element_factory_make("dsexample", NULL);
    GstBus *bus = gst_bus_new();
    GstStateChangeReturn ret;
    GstMessage *msg;

    *stream_failed = FALSE;
    CHECK(ex != NULL, "make dsexample");
    if (!ex) {
        gst_object_unref(bus);
        return FALSE;
    }
    gst_element_set_bus(ex, bus);
    g_object_set(ex, "full-frame", full_frame, "blur-objects", blur, NULL);
    ret = gst_element_set_state(ex, GST_STATE_PAUSED);
    while ((msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR))) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        if (err && err->domain == GST_STREAM_ERROR && err->code == GST_STREAM_ERROR_FAILED)
            *stream_failed = TRUE;
        g_clear_error(&err);
        gst_message_unref(msg);
    }
    gst_element_set_state(ex, GST_STATE_NULL);
    gst_element_set_bus(ex, NULL);
    gst_object_unref(bus);
    gst_object_unref(ex);
    return ret != GST_STATE_CHANGE_FAILURE;
}

static int g_override_opencv = -1;
static int g_override_blur = -1;

gboolean __real_dsexample_opencv_enabled(void);
gboolean __wrap_dsexample_opencv_enabled(void);
gboolean __wrap_dsexample_opencv_enabled(void)
{
    if (g_override_opencv >= 0)
        return g_override_opencv != 0;
    return __real_dsexample_opencv_enabled();
}

gboolean __real_dsexample_blur_buffer(GstBuffer *buf, GstCaps *caps);
gboolean __wrap_dsexample_blur_buffer(GstBuffer *buf, GstCaps *caps);
gboolean __wrap_dsexample_blur_buffer(GstBuffer *buf, GstCaps *caps)
{
    if (g_override_blur >= 0)
        return g_override_blur != 0;
    return __real_dsexample_blur_buffer(buf, caps);
}

/* gst-dsexample start(): "does not support blurring while processing full frame",
 * and without OpenCV a STREAM/FAILED element error. Both refuse to start. */
static void test_blur_objects_start_checks(void)
{
    gboolean failed = FALSE;

    CHECK(!start_alone(TRUE, TRUE, &failed), "full-frame=1 with blur-objects=1 fails at start");
    CHECK(start_alone(TRUE, FALSE, &failed), "full-frame=1 alone starts");
    CHECK(start_alone(FALSE, FALSE, &failed), "full-frame=0 alone starts");
    if (!dsexample_opencv_enabled()) {
        GstBuffer *b[1];
        RunResult r;
        CHECK(!start_alone(FALSE, TRUE, &failed), "blur-objects without OpenCV fails at start");
        CHECK(failed, "blur-objects without OpenCV posts a STREAM/FAILED error");
        /* Turned on after start, it fails the first frame instead. */
        b[0] = make_rgba(0, 0);
        g_blur_after_start = TRUE;
        run_frames(RGBA_CAPS, "full-frame=false", b, 1, TRUE, &r, NULL);
        g_blur_after_start = FALSE;
        CHECK(r.error && r.n_out == 0, "blur-objects enabled while running fails the frame");

        /* When blur succeeds on a frame, transform_ip returns GST_FLOW_OK. */
        b[0] = make_rgba(0, 0);
        g_override_blur = 1;
        g_blur_after_start = TRUE;
        run_frames(RGBA_CAPS, "full-frame=false", b, 1, TRUE, &r, NULL);
        g_blur_after_start = FALSE;
        g_override_blur = -1;
        CHECK(!r.error && r.n_out == 1, "blur success passes frame through");
    }
    else {
        /* gst-dsexample set_caps(): "input format should be RGBA when using
         * blur-objects property". */
        GstBuffer *b[1];
        RunResult r;
        CHECK(start_alone(FALSE, TRUE, &failed), "blur-objects with OpenCV starts");
        b[0] = make_rgba(0, 0);
        run_frames("video/x-raw,format=NV12,width=32,height=24,framerate=30/1",
                   "full-frame=false blur-objects=true", b, 1, TRUE, &r, NULL);
        CHECK(r.error && r.n_out == 0, "blur-objects refuses non-RGBA caps");

        /* Simulated no-OpenCV start and transform_ip blur failure paths. */
        g_override_opencv = 0;
        CHECK(!start_alone(FALSE, TRUE, &failed), "blur-objects without OpenCV fails at start");
        CHECK(failed, "blur-objects without OpenCV posts a STREAM/FAILED error");
        g_override_opencv = -1;

        b[0] = make_rgba(0, 0);
        g_override_blur = 0;
        run_frames(RGBA_CAPS, "full-frame=false blur-objects=true", b, 1, TRUE, &r, NULL);
        g_override_blur = -1;
        CHECK(r.error && r.n_out == 0, "blur failure fails the frame");
    }
}

static void test_blur_objects(void)
{
    static const Box box = {0, 0.9f, 8.f, 6.f, 16.f, 12.f};
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gst_buffer_unref);
    GstBuffer *b[1];
    RunResult r;

    b[0] = make_pattern(0);
    attach_batch(b[0], 0, 0, &box, 1);
    run_frames(RGBA_CAPS, "full-frame=false blur-objects=true", b, 1, TRUE, &r, out);
    if (!dsexample_opencv_enabled()) {
        /* gst-dsexample without OpenCV refuses blur-objects with an error. */
        CHECK(r.error && r.n_out == 0, "blur-objects without OpenCV is a stream error");
    }
    else {
        CHECK(!r.error && r.n_out == 1, "blur-objects passes the frame");
        if (out->len == 1) {
            GstBuffer *o = g_ptr_array_index(out, 0);
            CHECK(px_at(o, 2, 2, 0) == 14 && px_at(o, 2, 2, 1) == 22,
                  "pixel outside the box unchanged");
            CHECK(px_at(o, 16, 12, 0) != 112 || px_at(o, 16, 12, 1) != 132,
                  "pixel inside the box blurred");
            CHECK(px_at(o, 16, 12, 3) == 255, "alpha unchanged");
        }
    }
    g_ptr_array_unref(out);
}

/* ---- NVMM batches (the NvBufSurface descriptor is the buffer memory) ---- */

static void surface_free(gpointer s)
{
    NvBufSurfaceDestroy((NvBufSurface *)s);
}

static GstBuffer *make_nvmm(guint8 fill, GstClockTime pts)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstBuffer *buf;

    memset(&p, 0, sizeof(p));
    p.width = FRAME_W;
    p.height = FRAME_H;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1;
    if (NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_WRITE) == 0) {
        memset(s->surfaceList[0].mappedAddr.addr[0], fill,
               (size_t)s->surfaceList[0].planeParams.pitch[0] * FRAME_H);
        NvBufSurfaceSyncForDevice(s, 0, 0);
        NvBufSurfaceUnMap(s, 0, 0);
    }
    buf = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, s, sizeof(*s), 0, sizeof(*s), NULL,
                                      NULL);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              s, surface_free);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = FRAME_DUR;
    return buf;
}

#define NVMM_CAPS "video/x-raw(memory:NVMM),format=RGBA,width=32,height=24,framerate=30/1"

static void test_nvmm_batches_pass(void)
{
    GstBuffer *b[2];
    RunResult r;

    b[0] = make_nvmm(PX, 0);
    b[1] = make_nvmm(PX, FRAME_DUR);
    CHECK(b[0] && b[1], "NVMM surfaces");
    if (!b[0] || !b[1])
        return;
    run_frames(NVMM_CAPS, NULL, b, 2, TRUE, &r, NULL);
    CHECK(!r.error && r.n_out == 2 && r.eos, "dsexample passes NVMM batches in place");
}

/* ---- same-frame evidence (MAINSTREAM_644_EVIDENCE) ---- */

static gchar *ev_path(const char *name)
{
    gchar *p = g_build_filename(SCRATCH_DIR, name, NULL);
    gchar *pre = g_strdup_printf("%s.pre", p);
    gchar *post = g_strdup_printf("%s.post", p);
    g_unlink(p);
    g_unlink(pre);
    g_unlink(post);
    g_free(pre);
    g_free(post);
    return p;
}

static gchar *read_text(const char *path)
{
    gchar *s = NULL;
    if (!g_file_get_contents(path, &s, NULL, NULL))
        return NULL;
    return s;
}

static gboolean has(const char *json, const char *needle)
{
    gboolean ok = json && strstr(json, needle) != NULL;
    if (!ok)
        fprintf(stderr, "  missing %s\n", needle);
    return ok;
}

static gchar *pattern_sha(void)
{
    GstBuffer *b = make_pattern(0);
    GstMapInfo m;
    gchar *sum = NULL;
    if (gst_buffer_map(b, &m, GST_MAP_READ)) {
        sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, m.data, m.size);
        gst_buffer_unmap(b, &m);
    }
    gst_buffer_unref(b);
    return sum;
}

static void test_evidence_same_frame(void)
{
    static const Box two[2] = {{2, 0.5f, 1.f, 2.f, 3.f, 4.f}, {5, 0.25f, 10.f, 4.f, 8.f, 6.f}};
    static const Box one = {1, 0.75f, 0.f, 0.f, 4.f, 4.f};
    gchar *path = ev_path("dsx-ev-same.json");
    gchar *json, *sha, *want, *pre_path, *pre = NULL;
    gsize pre_len = 0;
    GstBuffer *b[4];
    RunResult r;

    b[0] = make_pattern(0);
    b[1] = make_pattern(FRAME_DUR);
    attach_batch(b[1], 1, 0, NULL, 0);
    b[2] = make_pattern(2 * FRAME_DUR);
    attach_batch(b[2], 7, 2, two, 2);
    b[3] = make_pattern(3 * FRAME_DUR);
    attach_batch(b[3], 8, 2, &one, 1);
    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    g_setenv("MAINSTREAM_644_MODEL_SHA256", "abc123", TRUE);
    run_frames(RGBA_CAPS ",note=(string)\"a\\\"b\"", NULL, b, 4, TRUE, &r, NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    g_unsetenv("MAINSTREAM_644_MODEL_SHA256");
    CHECK(!r.error && r.n_out == 4, "evidence run passes frames");
    json = read_text(path);
    CHECK(json != NULL, "evidence JSON written at EOS");
    sha = pattern_sha();
    CHECK(has(json, "\"pixel_probe\":\"pre-and-post-dsexample-rgba\""), "probe kind");
    CHECK(has(json, "\"same_buffer\":true"), "pre and post are the same buffer");
    want = g_strdup_printf("\"pts\":%" G_GUINT64_FORMAT, (guint64)(2 * FRAME_DUR));
    CHECK(has(json, want), "first frame with boxes is captured");
    g_free(want);
    CHECK(has(json, "\"frame_num\":7,\"source_id\":2"), "frame number and source");
    CHECK(has(json, "\"width\":32,\"height\":24"), "frame size");
    CHECK(has(json, "\"memory_type\":\"system\""), "system memory");
    CHECK(has(json, "note=(string)\\\"a\\\\\\\"b\\\""), "caps string is JSON-escaped");
    CHECK(has(json, "\"blur_objects\":false,\"full_frame\":true"), "element properties");
    CHECK(has(json, "\"plugin\":\"\",\"plugin_sha256\":\"\""), "no plugin file");
    CHECK(has(json, "\"frames\":4,\"detected_boxes\":3"), "frame and box totals");
    CHECK(has(json, "\"eos\":true"), "EOS seen");
    CHECK(has(json, "\"boxes\":[{\"class_id\":2,\"confidence\":0.500000,\"left\":1.0000,"
                    "\"top\":2.0000,\"width\":3.0000,\"height\":4.0000},{\"class_id\":5,"
                    "\"confidence\":0.250000,\"left\":10.0000,\"top\":4.0000,\"width\":8.0000,"
                    "\"height\":6.0000}]"),
          "captured frame boxes");
    want = g_strdup_printf("\"pre_sha256\":\"%s\",\"post_sha256\":\"%s\"", sha, sha);
    CHECK(has(json, want), "identity: pre and post pixels equal the input");
    g_free(want);
    CHECK(has(json, "\"model_sha256\":\"abc123\",\"media_sha256\":\"\""), "env hashes");
    pre_path = g_strdup_printf("%s.pre", path);
    CHECK(g_file_get_contents(pre_path, &pre, &pre_len, NULL) &&
              pre_len == (gsize)FRAME_W * FRAME_H * 4 && (guint8)pre[4 * 3] == 21,
          "packed pre pixels written");
    g_free(pre);
    g_free(pre_path);
    g_free(sha);
    g_free(json);
    g_free(path);
}

static void test_evidence_without_rgba(void)
{
    static const Box one = {1, 0.75f, 0.f, 0.f, 4.f, 4.f};
    gchar *path = ev_path("dsx-ev-nv12.json");
    gchar *json, *pre_path;
    GstBuffer *b[1];
    RunResult r;

    b[0] = gst_buffer_new_allocate(NULL, FRAME_W * FRAME_H * 3 / 2, NULL);
    gst_buffer_memset(b[0], 0, 0x10, FRAME_W * FRAME_H * 3 / 2);
    GST_BUFFER_PTS(b[0]) = 0;
    attach_batch(b[0], 0, 0, &one, 1);
    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    run_frames("video/x-raw,format=NV12,width=32,height=24,framerate=30/1", NULL, b, 1, TRUE, &r,
               NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    json = read_text(path);
    CHECK(json != NULL, "NV12 evidence JSON written");
    CHECK(has(json, "\"pre_sha256\":\"\",\"post_sha256\":\"\""), "no RGBA pixels captured");
    CHECK(has(json, "\"width\":0,\"height\":0"), "no frame size");
    CHECK(has(json, "\"frames\":1,\"detected_boxes\":1"), "frames still counted");
    pre_path = g_strdup_printf("%s.pre", path);
    CHECK(!g_file_test(pre_path, G_FILE_TEST_EXISTS), "no .pre file without pixels");
    g_free(pre_path);
    g_free(json);
    g_free(path);
}

static void evidence_not_same(const char *mode, const char *what)
{
    static const Box one = {1, 0.75f, 0.f, 0.f, 4.f, 4.f};
    gchar *path = ev_path("dsx-ev-notsame.json");
    gchar *extra = testlib_extra(NULL);
    gchar *json;
    GstBuffer *b[1];
    RunResult r;

    b[0] = make_pattern(0);
    attach_batch(b[0], 0, 0, &one, 1);
    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    g_setenv("DSX_PROCESS", mode, TRUE);
    run_frames(RGBA_CAPS, extra, b, 1, TRUE, &r, NULL);
    g_unsetenv("DSX_PROCESS");
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    json = read_text(path);
    CHECK(json != NULL, what);
    CHECK(has(json, "\"same_buffer\":false"), what);
    CHECK(has(json, "\"post_sha256\":\"\""), what);
    g_free(json);
    g_free(extra);
    g_free(path);
}

static void test_evidence_other_buffer(void)
{
    evidence_not_same("copy", "a different output buffer is not the same frame");
    evidence_not_same("shrink", "an output that is not an RGBA frame is not the same frame");
}

static void test_evidence_written_on_teardown(void)
{
    static const Box one = {1, 0.75f, 0.f, 0.f, 4.f, 4.f};
    gchar *path = ev_path("dsx-ev-teardown.json");
    gchar *json;
    GstBuffer *b[1];
    RunResult r;

    b[0] = make_pattern(0);
    attach_batch(b[0], 0, 0, &one, 1);
    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    run_frames(RGBA_CAPS, NULL, b, 1, FALSE, &r, NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    json = read_text(path);
    CHECK(r.n_out == 1, "teardown run passes the frame");
    CHECK(json != NULL, "captured evidence written when stopped without EOS");
    CHECK(has(json, "\"eos\":false") && has(json, "\"same_buffer\":true"), "teardown evidence");
    g_free(json);
    g_free(path);
}

static void test_evidence_nvmm(void)
{
    static const Box one = {1, 0.75f, 0.f, 0.f, 4.f, 4.f};
    gchar *path = ev_path("dsx-ev-nvmm.json");
    gchar *json;
    GstBuffer *b[1];
    RunResult r;

    b[0] = make_nvmm(PX, 0);
    if (!b[0]) {
        CHECK(FALSE, "NVMM surface");
        g_free(path);
        return;
    }
    attach_batch(b[0], 0, 0, &one, 1);
    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    run_frames(NVMM_CAPS, NULL, b, 1, TRUE, &r, NULL);
    json = read_text(path);
    CHECK(json != NULL, "NVMM evidence written");
    CHECK(has(json, "\"memory_type\":\"NVMM\"") && has(json, "\"same_buffer\":true") &&
              has(json, "\"width\":32,\"height\":24"),
          "NVMM frame captured from the NvBufSurface");
    g_free(json);

    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    g_free(path);
}

/* An element made without its factory (g_object_new) and stopped by an EOS
 * that arrives before any caps: nothing negotiated, no plugin file. */
static void test_evidence_eos_before_caps(void)
{
    gchar *path = ev_path("dsx-ev-nocaps.json");
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *src = gst_element_factory_make("appsrc", NULL);
    GstElement *ex = g_object_new(g_type_from_name("GstDsExample"), NULL);
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg;
    gchar *json;

    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    gst_bin_add_many(GST_BIN(pipe), src, ex, sink, NULL);
    CHECK(gst_element_link_many(src, ex, sink, NULL), "link factory-less dsexample");
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "factory-less dsexample PLAYING");
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS-only stream ends");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    json = read_text(path);
    CHECK(json != NULL, "EOS-only evidence written");
    CHECK(has(json, "\"caps\":\"\",\"memory_type\":\"unknown\""), "no caps negotiated");
    CHECK(has(json, "\"plugin\":\"\""), "no factory, no plugin file");
    CHECK(has(json, "\"frames\":0") && has(json, "\"boxes\":[]") && has(json, "\"eos\":true"),
          "EOS-only evidence is empty");
    g_free(json);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    g_free(path);
}

/* Only a frame that carries detector boxes is captured. A frame whose boxes
 * could not be read as RGBA does not make the next, box-less frame count. */
static void test_evidence_needs_boxes_on_the_frame(void)
{
    static const Box one = {1, 0.75f, 0.f, 0.f, 4.f, 4.f};
    gchar *path = ev_path("dsx-ev-stale.json");
    gchar *json;
    GstBuffer *b[2];
    RunResult r;

    b[0] = gst_buffer_new_allocate(NULL, 16, NULL);
    gst_buffer_memset(b[0], 0, 0, 16);
    GST_BUFFER_PTS(b[0]) = 0;
    attach_batch(b[0], 0, 0, &one, 1);
    b[1] = make_pattern(FRAME_DUR);
    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    run_frames(RGBA_CAPS, NULL, b, 2, TRUE, &r, NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    json = read_text(path);
    CHECK(json != NULL, "stale-box evidence written");
    CHECK(has(json, "\"pre_sha256\":\"\""), "box-less frame is not captured");
    CHECK(has(json, "\"boxes\":[]"), "no boxes reported for an uncaptured frame");
    g_free(json);
    g_free(path);
}

static void test_evidence_unset(void)
{
    gchar *path = ev_path("dsx-ev-unset.json");
    GstBuffer *b[1];
    RunResult r;

    b[0] = make_pattern(0);
    g_setenv("MAINSTREAM_644_EVIDENCE", "", TRUE);
    run_frames(RGBA_CAPS, NULL, b, 1, TRUE, &r, NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    CHECK(r.n_out == 1 && !g_file_test(path, G_FILE_TEST_EXISTS),
          "empty MAINSTREAM_644_EVIDENCE writes nothing");
    g_free(path);
}

/* The record is written once: a second EOS after a flush does not rewrite it. */
static void test_evidence_written_once(void)
{
    gchar *path = ev_path("dsx-ev-once.json");
    GError *err = NULL;
    GstElement *pipe, *e;
    GstPad *sink;
    GstSegment seg;
    GstCaps *caps;

    g_setenv("MAINSTREAM_644_EVIDENCE", path, TRUE);
    pipe = gst_parse_launch("dsexample name=ex ! fakesink async=false", &err);
    CHECK(pipe != NULL, "once pipeline");
    if (!pipe) {
        g_clear_error(&err);
        g_free(path);
        return;
    }
    e = gst_bin_get_by_name(GST_BIN(pipe), "ex");
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "once pipeline PLAYING");
    sink = gst_element_get_static_pad(e, "sink");
    gst_segment_init(&seg, GST_FORMAT_TIME);
    caps = gst_caps_from_string(RGBA_CAPS);
    gst_pad_send_event(sink, gst_event_new_stream_start("dsx-once"));
    gst_pad_send_event(sink, gst_event_new_caps(caps));
    gst_pad_send_event(sink, gst_event_new_segment(&seg));
    gst_pad_send_event(sink, gst_event_new_eos());
    CHECK(g_file_test(path, G_FILE_TEST_EXISTS), "first EOS writes the record");
    g_unlink(path);
    gst_pad_send_event(sink, gst_event_new_flush_start());
    gst_pad_send_event(sink, gst_event_new_flush_stop(TRUE));
    gst_pad_send_event(sink, gst_event_new_segment(&seg));
    gst_pad_send_event(sink, gst_event_new_eos());
    CHECK(!g_file_test(path, G_FILE_TEST_EXISTS), "second EOS does not rewrite the record");
    g_unsetenv("MAINSTREAM_644_EVIDENCE");
    gst_caps_unref(caps);
    gst_object_unref(sink);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(e);
    gst_object_unref(pipe);
    g_free(path);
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
    test_invalid_property_id_warns();
    test_customlib_open_failure();
    test_customlib_rejects_caps();
    test_customlib_compatible_caps_null();
    test_caps_query_filter();
    test_customlib_rejects_event();
    test_customlib_drop_and_error();
    test_customlib_context_lifetime();
    test_blur_objects_start_checks();
    test_blur_objects();
    test_nvmm_batches_pass();
    test_evidence_same_frame();
    test_evidence_without_rgba();
    test_evidence_other_buffer();
    test_evidence_written_on_teardown();
    test_evidence_nvmm();
    test_evidence_eos_before_caps();
    test_evidence_needs_boxes_on_the_frame();
    test_evidence_unset();
    test_evidence_written_once();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("dsexample: all checks passed\n");
    return 0;
}
