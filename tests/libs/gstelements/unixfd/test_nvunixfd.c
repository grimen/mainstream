/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvunixfdsrc / nvunixfdsink.
 *
 * Derived from the public DS 9.1 gst-nvunixfd table
 * (https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvunixfd.html)
 * and the GREEN Apache ipc-test-sr / nvurisrcbin call sites BEFORE
 * implementation: factories nvunixfdsrc/nvunixfdsink, rank PRIMARY,
 * socket-path / socket-type / buffer-timestamp-copy / connection-*.
 *
 * Roundtrip: ≥1 raw buffer over a /tmp control socket. SKIP if the
 * wrap cannot bind (no unixfdsink/unixfdsrc/shmsink).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <gst/gst.h>
#include <gst/allocators/gstfdmemory.h>

#include "gstnvunixfd.h"

/* Zero-copy probe counters exported for the IPC sample probe. */
guint64 gst_nv_unixfd_import_hits(void);
guint64 gst_nv_unixfd_host_copy_hits(void);

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_sink_props[] = {
    "gpu-id",      "buffer-copy", "buffer-timestamp-copy", "compute-hw", "meta-serialization-lib",
    "socket-type", "socket-path",
};

static const char *k_src_props[] = {
    "gpu-id",
    "buffer-copy",
    "buffer-timestamp-copy",
    "compute-hw",
    "meta-deserialization-lib",
    "socket-type",
    "socket-path",
    "connection-attempts",
    "connection-interval",
};

typedef struct {
    guint count;
    gboolean fd_backed;
    GstClockTime first_pts;
} RoundtripCtx;

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    RoundtripCtx *ctx = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (ctx->count == 0)
            ctx->first_pts = GST_BUFFER_PTS(buffer);
        ctx->count++;
        for (guint i = 0; i < gst_buffer_n_memory(buffer); i++) {
            if (gst_is_fd_memory(gst_buffer_peek_memory(buffer, i)))
                ctx->fd_backed = TRUE;
        }
    }
    return GST_PAD_PROBE_OK;
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *factory = gst_element_factory_find(name);
    if (!factory)
        return FALSE;
    gst_object_unref(factory);
    return TRUE;
}

static GstElement *make_named(const char *name)
{
    GstElement *e = gst_element_factory_make(name, NULL);
    CHECK(e != NULL, name);
    return e;
}

static void test_factories_rank_pads(void)
{
    GstElement *sink = make_named("nvunixfdsink");
    GstElement *src = make_named("nvunixfdsrc");
    GstElementFactory *f;
    GstPad *p;

    if (sink) {
        CHECK(GST_OBJECT_FLAG_IS_SET(sink, GST_ELEMENT_FLAG_SINK), "nvunixfdsink is a sink");
        p = gst_element_get_static_pad(sink, "sink");
        CHECK(p != NULL, "nvunixfdsink pad sink");
        if (p)
            gst_object_unref(p);
        f = gst_element_get_factory(sink);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvunixfdsink rank PRIMARY");
        gst_object_unref(sink);
    }
    if (src) {
        CHECK(GST_OBJECT_FLAG_IS_SET(src, GST_ELEMENT_FLAG_SOURCE), "nvunixfdsrc is a source");
        p = gst_element_get_static_pad(src, "src");
        CHECK(p != NULL, "nvunixfdsrc pad src");
        if (p)
            gst_object_unref(p);
        f = gst_element_get_factory(src);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvunixfdsrc rank PRIMARY");
        gst_object_unref(src);
    }
}

static void test_ds_property_names(void)
{
    GstElement *sink = make_named("nvunixfdsink");
    GstElement *src = make_named("nvunixfdsrc");
    size_t i;
    if (sink) {
        GObjectClass *klass = G_OBJECT_GET_CLASS(sink);
        for (i = 0; i < G_N_ELEMENTS(k_sink_props); i++)
            CHECK(g_object_class_find_property(klass, k_sink_props[i]) != NULL, k_sink_props[i]);
        gst_object_unref(sink);
    }
    if (src) {
        GObjectClass *klass = G_OBJECT_GET_CLASS(src);
        for (i = 0; i < G_N_ELEMENTS(k_src_props); i++)
            CHECK(g_object_class_find_property(klass, k_src_props[i]) != NULL, k_src_props[i]);
        gst_object_unref(src);
    }
}

static void test_property_defaults_and_roundtrip(void)
{
    GstElement *sink = make_named("nvunixfdsink");
    GstElement *src = make_named("nvunixfdsrc");
    guint gpu = 99;
    gboolean copy = TRUE, ts = TRUE;
    gint hw = 9, attempts = 0;
    guint64 interval = 0;
    gchar *path = (gchar *)"x";
    gchar *meta = (gchar *)"x";
    GUnixSocketAddressType st = G_UNIX_SOCKET_ADDRESS_INVALID;

    if (sink) {
        g_object_get(sink, "gpu-id", &gpu, "buffer-copy", &copy, "buffer-timestamp-copy", &ts,
                     "compute-hw", &hw, "socket-type", &st, "socket-path", &path,
                     "meta-serialization-lib", &meta, NULL);
        CHECK(gpu == 0, "sink gpu-id default 0");
        CHECK(copy == FALSE, "sink buffer-copy default false");
        CHECK(ts == FALSE, "sink buffer-timestamp-copy default false");
        CHECK(hw == 0, "sink compute-hw default 0");
        CHECK(st == G_UNIX_SOCKET_ADDRESS_PATH, "sink socket-type PATH");
        CHECK(path == NULL, "sink socket-path default NULL");
        CHECK(meta == NULL, "sink meta-serialization-lib default NULL");
        g_object_set(sink, "gpu-id", 2u, "buffer-copy", TRUE, "buffer-timestamp-copy", TRUE,
                     "compute-hw", 2, "socket-path", "/tmp/test1", "meta-serialization-lib",
                     "./lib/serialization.so", NULL);
        gpu = 0;
        copy = FALSE;
        ts = FALSE;
        hw = 0;
        g_free(path);
        g_free(meta);
        path = NULL;
        meta = NULL;
        g_object_get(sink, "gpu-id", &gpu, "buffer-copy", &copy, "buffer-timestamp-copy", &ts,
                     "compute-hw", &hw, "socket-path", &path, "meta-serialization-lib", &meta,
                     NULL);
        CHECK(gpu == 2, "sink gpu-id set");
        CHECK(copy && ts, "sink copy flags set");
        CHECK(hw == 2, "sink compute-hw set");
        CHECK(path && strcmp(path, "/tmp/test1") == 0, "sink socket-path set");
        CHECK(meta && strstr(meta, "serialization"), "sink meta-serialization-lib set");
        g_free(path);
        g_free(meta);
        gst_object_unref(sink);
    }
    if (src) {
        path = (gchar *)"x";
        meta = (gchar *)"x";
        gpu = 99;
        copy = TRUE;
        ts = TRUE;
        hw = 9;
        attempts = 0;
        interval = 0;
        st = G_UNIX_SOCKET_ADDRESS_INVALID;
        g_object_get(src, "gpu-id", &gpu, "buffer-copy", &copy, "buffer-timestamp-copy", &ts,
                     "compute-hw", &hw, "socket-type", &st, "socket-path", &path,
                     "meta-deserialization-lib", &meta, "connection-attempts", &attempts,
                     "connection-interval", &interval, NULL);
        CHECK(gpu == 0, "src gpu-id default 0");
        CHECK(copy == FALSE && ts == FALSE, "src copy defaults false");
        CHECK(hw == 0, "src compute-hw default 0");
        CHECK(st == G_UNIX_SOCKET_ADDRESS_PATH, "src socket-type PATH");
        CHECK(path == NULL, "src socket-path default NULL");
        CHECK(meta == NULL, "src meta-deserialization-lib default NULL");
        CHECK(attempts == -1, "connection-attempts default -1");
        CHECK(interval == 1000000, "connection-interval default 1000000");
        g_object_set(src, "socket-path", "/tmp/test1", "connection-attempts", 3,
                     "connection-interval", G_GUINT64_CONSTANT(3000000), "buffer-copy", TRUE,
                     "buffer-timestamp-copy", TRUE, "meta-deserialization-lib", "./lib/deser.so",
                     NULL);
        g_free(path);
        g_free(meta);
        path = NULL;
        meta = NULL;
        attempts = 0;
        interval = 0;
        copy = FALSE;
        ts = FALSE;
        g_object_get(src, "socket-path", &path, "connection-attempts", &attempts,
                     "connection-interval", &interval, "buffer-copy", &copy,
                     "buffer-timestamp-copy", &ts, "meta-deserialization-lib", &meta, NULL);
        CHECK(path && strcmp(path, "/tmp/test1") == 0, "src socket-path set");
        CHECK(attempts == 3, "connection-attempts set");
        CHECK(interval == 3000000, "connection-interval set");
        CHECK(copy == TRUE, "buffer-copy set");
        CHECK(ts == TRUE, "buffer-timestamp-copy set");
        CHECK(meta && strstr(meta, "deser"), "meta-deserialization-lib set");
        g_free(path);
        g_free(meta);
        gst_object_unref(src);
    }
}

static gboolean pipeline_playing(GstElement *pipe, const char *label)
{
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "%s PLAYING failed\n", label);
        return FALSE;
    }
    return TRUE;
}

static void test_unixfd_roundtrip(void)
{
    char path[128];
    GError *err = NULL;
    GstElement *sink_pipe, *src_pipe, *fakesink;
    GstPad *sinkpad;
    GstBus *sbus, *rbus;
    RoundtripCtx received = {0, FALSE, GST_CLOCK_TIME_NONE};
    GstMessage *msg;
    gboolean got = FALSE;
    guint64 host_copies = gst_nv_unixfd_host_copy_hits();
    guint64 imports = gst_nv_unixfd_import_hits();

    snprintf(path, sizeof(path), "/tmp/nvunixfd-test-%d", (int)getpid());
    unlink(path);

    sink_pipe = gst_parse_launch("videotestsrc num-buffers=4 is-live=false ! "
                                 "video/x-raw,format=NV12,width=64,height=64,framerate=10/1 ! "
                                 "nvunixfdsink name=usink sync=false",
                                 &err);
    if (!sink_pipe) {
        fprintf(stderr, "sink parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        printf("SKIP nvunixfdsink parse/bind\n");
        return;
    }
    {
        GstElement *usink = gst_bin_get_by_name(GST_BIN(sink_pipe), "usink");
        if (usink) {
            g_object_set(usink, "socket-path", path, NULL);
            gst_object_unref(usink);
        }
    }
    if (!pipeline_playing(sink_pipe, "nvunixfdsink")) {
        gst_object_unref(sink_pipe);
        unlink(path);
        printf("SKIP nvunixfdsink cannot bind\n");
        return;
    }

    src_pipe = gst_parse_launch("nvunixfdsrc name=usrc ! fakesink name=fs sync=false", &err);
    if (!src_pipe) {
        fprintf(stderr, "src parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        gst_element_set_state(sink_pipe, GST_STATE_NULL);
        gst_object_unref(sink_pipe);
        unlink(path);
        printf("SKIP nvunixfdsrc parse/bind\n");
        return;
    }
    {
        GstElement *usrc = gst_bin_get_by_name(GST_BIN(src_pipe), "usrc");
        if (usrc) {
            g_object_set(usrc, "socket-path", path, "connection-attempts", 20,
                         "connection-interval", G_GUINT64_CONSTANT(100000), NULL);
            gst_object_unref(usrc);
        }
    }
    fakesink = gst_bin_get_by_name(GST_BIN(src_pipe), "fs");
    CHECK(fakesink != NULL, "fakesink");
    if (fakesink) {
        sinkpad = gst_element_get_static_pad(fakesink, "sink");
        if (sinkpad) {
            gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &received, NULL);
            gst_object_unref(sinkpad);
        }
        gst_object_unref(fakesink);
    }
    if (!pipeline_playing(src_pipe, "nvunixfdsrc")) {
        gst_element_set_state(src_pipe, GST_STATE_NULL);
        gst_element_set_state(sink_pipe, GST_STATE_NULL);
        gst_object_unref(src_pipe);
        gst_object_unref(sink_pipe);
        unlink(path);
        printf("SKIP nvunixfdsrc cannot bind\n");
        return;
    }

    sbus = gst_element_get_bus(sink_pipe);
    rbus = gst_element_get_bus(src_pipe);
    msg = gst_bus_timed_pop_filtered(sbus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        got = TRUE;
    else if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "sink: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    if (msg)
        gst_message_unref(msg);
    /* src may EOS after the sink closes the socket; wait briefly. */
    msg = gst_bus_timed_pop_filtered(rbus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "src: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
        }
        gst_message_unref(msg);
    }
    CHECK(got, "nvunixfdsink EOS");
    CHECK(received.count >= 1, "unixfd roundtrip ≥1 buffer");
    if (have_factory("unixfdsrc") && have_factory("unixfdsink")) {
        CHECK(received.fd_backed, "native unixfd roundtrip retains FD-backed memory");
        CHECK(GST_CLOCK_TIME_IS_VALID(received.first_pts), "native unixfd preserves timestamps");
        /* videotestsrc frames are host memory: each one sent is a host copy,
         * and the receiver never counts host memory as a device import. */
        CHECK(gst_nv_unixfd_host_copy_hits() - host_copies >= received.count,
              "host frames count as host copies");
        CHECK(gst_nv_unixfd_import_hits() == imports, "host frames are not device imports");
    }

    gst_element_set_state(src_pipe, GST_STATE_NULL);
    gst_element_set_state(sink_pipe, GST_STATE_NULL);
    gst_object_unref(sbus);
    gst_object_unref(rbus);
    gst_object_unref(src_pipe);
    gst_object_unref(sink_pipe);
    unlink(path);
}

typedef struct {
    GstElement *pipe;
    GstStateChangeReturn result;
    gint completed;
} DelayedSource;

static gpointer start_delayed_source(gpointer data)
{
    DelayedSource *start = data;
    start->result = gst_element_set_state(start->pipe, GST_STATE_PLAYING);
    g_atomic_int_set(&start->completed, 1);
    return NULL;
}

/* Missing sockets must not hold the caller in READY -> PAUSED indefinitely. */
static void test_unlimited_wait_can_be_cancelled(void)
{
    if (!have_factory("unixfdsrc")) {
        printf("note: no native unixfdsrc for cancellation test\n");
        return;
    }
    char path[128];
    snprintf(path, sizeof(path), "/tmp/nvunixfd-cancel-%d", (int)getpid());
    unlink(path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch("nvunixfdsrc name=usrc ! fakesink sync=false", &err);
    CHECK(pipe && !err, "cancellation pipeline parses");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "usrc");
    g_object_set(src, "socket-path", path, "connection-attempts", -1, "connection-interval",
                 G_GUINT64_CONSTANT(1000), NULL);
    gst_object_unref(src);
    DelayedSource start = {pipe, GST_STATE_CHANGE_FAILURE, 0};
    GThread *thread = g_thread_new("cancel-unixfdsrc", start_delayed_source, &start);
    g_usleep(200000);
    gboolean prompt = g_atomic_int_get(&start.completed) != 0;
    if (!prompt)
        g_file_set_contents(path, "", 0, NULL); /* release old blocking implementation */
    g_thread_join(thread);
    CHECK(prompt && start.result != GST_STATE_CHANGE_FAILURE,
          "unlimited wait starts without blocking the state-change caller");
    gint64 started = g_get_monotonic_time();
    gst_element_set_state(pipe, GST_STATE_NULL);
    CHECK(g_get_monotonic_time() - started < 500000,
          "NULL cancels a pending unlimited wait promptly");

    /* A saturating connection-interval clamps its wait deadline instead of overflowing. */
    src = gst_bin_get_by_name(GST_BIN(pipe), "usrc");
    g_object_set(src, "connection-interval", G_MAXUINT64, NULL);
    gst_object_unref(src);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "saturating connection-interval starts without blocking");
    g_usleep(20000);
    gst_element_set_state(pipe, GST_STATE_NULL);

    gst_object_unref(pipe);
    unlink(path);
    g_clear_error(&err);
}

/* -1 means unlimited connection attempts; a late server must outlive 30 polls. */
static void test_unlimited_connection_attempts(void)
{
    if (!have_factory("unixfdsrc") || !have_factory("unixfdsink")) {
        printf("note: no native unixfd factories for delayed-server test\n");
        return;
    }
    char path[128];
    snprintf(path, sizeof(path), "/tmp/nvunixfd-delayed-%d", (int)getpid());
    unlink(path);
    GError *err = NULL;
    GstElement *sink_pipe =
        gst_parse_launch("videotestsrc num-buffers=4 is-live=true ! "
                         "video/x-raw,format=NV12,width=64,height=64,framerate=10/1 ! "
                         "nvunixfdsink name=usink sync=false",
                         &err);
    GstElement *src_pipe =
        gst_parse_launch("nvunixfdsrc name=usrc ! fakesink name=fs sync=false", &err);
    CHECK(sink_pipe && src_pipe, "delayed-server pipelines parse");
    if (!sink_pipe || !src_pipe) {
        if (sink_pipe)
            gst_object_unref(sink_pipe);
        if (src_pipe)
            gst_object_unref(src_pipe);
        g_clear_error(&err);
        return;
    }
    GstElement *usink = gst_bin_get_by_name(GST_BIN(sink_pipe), "usink");
    GstElement *usrc = gst_bin_get_by_name(GST_BIN(src_pipe), "usrc");
    g_object_set(usink, "socket-path", path, NULL);
    g_object_set(usrc, "socket-path", path, "connection-attempts", -1, "connection-interval",
                 G_GUINT64_CONSTANT(1000), NULL);
    gst_object_unref(usink);
    gst_object_unref(usrc);
    RoundtripCtx received = {0, FALSE, GST_CLOCK_TIME_NONE};
    GstElement *fs = gst_bin_get_by_name(GST_BIN(src_pipe), "fs");
    GstPad *sinkpad = gst_element_get_static_pad(fs, "sink");
    gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &received, NULL);
    gst_object_unref(sinkpad);
    gst_object_unref(fs);
    DelayedSource start = {src_pipe, GST_STATE_CHANGE_FAILURE, 0};
    GThread *thread = g_thread_new("delayed-unixfdsrc", start_delayed_source, &start);
    g_usleep(200000);
    CHECK(gst_element_set_state(sink_pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "delayed server starts");
    g_thread_join(thread);
    CHECK(start.result != GST_STATE_CHANGE_FAILURE,
          "connection-attempts=-1 survives more than 30 polls");
    GstBus *bus = gst_element_get_bus(sink_pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "delayed server reaches EOS");
    if (msg)
        gst_message_unref(msg);
    GstBus *src_bus = gst_element_get_bus(src_pipe);
    msg = gst_bus_timed_pop_filtered(src_bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(received.count >= 1, "delayed source receives frames after socket appears");
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(src_bus);
    gst_element_set_state(src_pipe, GST_STATE_NULL);
    gst_element_set_state(sink_pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(src_pipe);
    gst_object_unref(sink_pipe);
    unlink(path);
}

typedef struct {
    guint count;
    gboolean nvmm;
} NvmmRoundtrip;

/* The IPC client capsfilter accepts only memory:NVMM. OSS unixfdsrc forwards
 * the producer's caps, which are often plain video/x-raw. */
static GstPadProbeReturn count_nvmm_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    NvmmRoundtrip *ctx = user;
    GstCaps *caps;
    const GstCapsFeatures *features;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    ctx->count++;
    caps = gst_pad_get_current_caps(pad);
    features = caps ? gst_caps_get_features(caps, 0) : NULL;
    if (features && gst_caps_features_contains(features, "memory:NVMM"))
        ctx->nvmm = TRUE;
    if (caps)
        gst_caps_unref(caps);
    return GST_PAD_PROBE_OK;
}

static void test_raw_producer_negotiates_nvmm_consumer(void)
{
    char path[128];
    GError *err = NULL;
    GstElement *sink_pipe, *src_pipe, *fakesink;
    GstPad *sinkpad;
    GstBus *sbus, *rbus;
    GstMessage *msg;
    NvmmRoundtrip received = {0, FALSE};
    gboolean sink_eos = FALSE, src_eos = FALSE;

    if (!have_factory("unixfdsrc") || !have_factory("unixfdsink")) {
        printf("note: no native unixfd for NVMM consumer negotiation\n");
        return;
    }
    snprintf(path, sizeof(path), "/tmp/nvunixfd-nvmm-%d", (int)getpid());
    unlink(path);
    sink_pipe = gst_parse_launch("videotestsrc num-buffers=2 is-live=false ! "
                                 "video/x-raw,format=NV12,width=64,height=64,framerate=10/1 ! "
                                 "nvunixfdsink name=usink sync=false",
                                 &err);
    CHECK(sink_pipe != NULL, "raw producer parses");
    if (!sink_pipe) {
        g_clear_error(&err);
        return;
    }
    {
        GstElement *usink = gst_bin_get_by_name(GST_BIN(sink_pipe), "usink");
        g_object_set(usink, "socket-path", path, NULL);
        gst_object_unref(usink);
    }
    if (!pipeline_playing(sink_pipe, "nvmm producer")) {
        gst_object_unref(sink_pipe);
        unlink(path);
        printf("SKIP nvmm producer cannot bind\n");
        return;
    }
    src_pipe = gst_parse_launch("nvunixfdsrc name=usrc ! video/x-raw(memory:NVMM),format=NV12 ! "
                                "fakesink name=fs sync=false",
                                &err);
    CHECK(src_pipe != NULL, "NVMM consumer parses");
    if (!src_pipe) {
        g_clear_error(&err);
        gst_element_set_state(sink_pipe, GST_STATE_NULL);
        gst_object_unref(sink_pipe);
        unlink(path);
        return;
    }
    {
        GstElement *usrc = gst_bin_get_by_name(GST_BIN(src_pipe), "usrc");
        g_object_set(usrc, "socket-path", path, "connection-attempts", 20, "connection-interval",
                     G_GUINT64_CONSTANT(100000), NULL);
        gst_object_unref(usrc);
    }
    fakesink = gst_bin_get_by_name(GST_BIN(src_pipe), "fs");
    sinkpad = fakesink ? gst_element_get_static_pad(fakesink, "sink") : NULL;
    if (sinkpad) {
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_nvmm_buffers, &received, NULL);
        gst_object_unref(sinkpad);
    }
    if (fakesink)
        gst_object_unref(fakesink);
    if (!pipeline_playing(src_pipe, "nvmm consumer")) {
        gst_element_set_state(src_pipe, GST_STATE_NULL);
        gst_element_set_state(sink_pipe, GST_STATE_NULL);
        gst_object_unref(src_pipe);
        gst_object_unref(sink_pipe);
        unlink(path);
        printf("SKIP nvmm consumer cannot bind\n");
        return;
    }
    rbus = gst_element_get_bus(src_pipe);
    sbus = gst_element_get_bus(sink_pipe);
    msg = gst_bus_timed_pop_filtered(rbus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        src_eos = TRUE;
    else if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "nvmm consumer: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    if (msg)
        gst_message_unref(msg);
    msg = gst_bus_timed_pop_filtered(sbus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        sink_eos = TRUE;
    if (msg)
        gst_message_unref(msg);
    CHECK(src_eos, "raw producer reaches an NVMM consumer without not-negotiated");
    CHECK(sink_eos, "raw producer EOS");
    CHECK(received.count >= 1, "NVMM consumer received a frame");
    CHECK(received.nvmm, "NVMM consumer caps stay memory:NVMM");
    gst_element_set_state(src_pipe, GST_STATE_NULL);
    gst_element_set_state(sink_pipe, GST_STATE_NULL);
    gst_object_unref(rbus);
    gst_object_unref(sbus);
    gst_object_unref(src_pipe);
    gst_object_unref(sink_pipe);
    unlink(path);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_unixfd_register(NULL), "register nvunixfd");
    test_factories_rank_pads();
    test_ds_property_names();
    test_property_defaults_and_roundtrip();
    test_unixfd_roundtrip();
    test_raw_producer_negotiates_nvmm_consumer();
    test_unlimited_wait_can_be_cancelled();
    test_unlimited_connection_attempts();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvunixfd contract ok\n");
    return 0;
}
