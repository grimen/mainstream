/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvurisrcbin.
 *
 * Derived from docs/research/ELEMENTS.md (factory nvurisrcbin, GST_RANK_PRIMARY)
 * and the NVIDIA DS 9.1 gst-nvurisrcbin GObject table in
 * src/gst-plugins/gst-nvurisrcbin/gstdsnvurisrcbin.cpp (pad vsrc_%u / asrc_%u,
 * g_param_spec_* names + defaults) BEFORE implementation.
 *
 * CPU CI: property / caps / rank only — no VA, no media file, no PLAYING.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvurisrcbin.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* Full DS 9.1 property name list from g_param_spec_* in gstdsnvurisrcbin.cpp. */
static const char *k_ds_props[] = {
    "uri",
    "num-extra-surfaces",
    "gpu-id",
    "cudadec-memtype",
    "drop-frame-interval",
    "type",
    "dec-skip-frames",
    "buffer-mode",
    "rtsp-reconnect-attempts",
    "select-rtp-protocol",
    "leaky",
    "max-size-buffers",
    "file-loop",
    "disable-passthrough",
    "disable-audio",
    "smart-record",
    "smart-rec-dir-path",
    "smart-rec-file-prefix",
    "smart-rec-video-cache",
    "smart-rec-cache",
    "smart-rec-container",
    "smart-rec-mode",
    "smart-rec-default-duration",
    "smart-rec-status",
    "rtsp-reconnect-interval",
    "init-rtsp-reconnect-interval",
    "latency",
    "source-id",
    "udp-buffer-size",
    "extract-sei-type5-data",
    "low-latency-mode",
    "sei-uuid",
    "drop-on-latency",
    "ipc-buffer-timestamp-copy",
    "ipc-socket-path",
    "ipc-connection-attempts",
    "ipc-connection-interval",
    "simulate-fps-interval-ms",
};

static GstElement *make_bin(void)
{
    GstElement *e = gst_element_factory_make("nvurisrcbin", NULL);
    CHECK(e != NULL, "nvurisrcbin factory");
    return e;
}

static void test_factory_gtype_rank(void)
{
    GstElement *e = make_bin();
    GstElementFactory *f;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BIN(e), "nvurisrcbin is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvurisrcbin") == 0, "factory name nvurisrcbin");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY (ELEMENTS.md)");
    }
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_bin();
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
    GstElement *e = make_bin();
    gchar *uri = (gchar *)"x";
    gchar *prefix = NULL;
    gchar *sei = (gchar *)"x";
    gchar *sr_dir = (gchar *)"x";
    gchar *ipc_path = (gchar *)"x";
    guint extra = 0, gpu = 99, drop = 99, max_buf = 0, cache = 0, vcache = 0, dur = 0;
    guint rtsp_iv = 99, init_rtsp = 99, latency = 0, udp = 0, sim = 99;
    gint memtype = -1, type = -1, skip = -1, bufmode = -1, attempts = 0, proto = -1;
    gint leaky = -1, sr = -1, sr_cont = -1, sr_mode = -1, source_id = 0, ipc_att = 0;
    guint64 ipc_iv = 0;
    gboolean loop = TRUE, no_audio = FALSE, sr_stat = TRUE, sei5 = TRUE;
    gboolean low = TRUE, drop_lat = FALSE, ipc_copy = TRUE, disable_pt = TRUE;

    if (!e)
        return;
    g_object_get(
        e, "uri", &uri, "num-extra-surfaces", &extra, "gpu-id", &gpu, "cudadec-memtype", &memtype,
        "drop-frame-interval", &drop, "type", &type, "dec-skip-frames", &skip, "buffer-mode",
        &bufmode, "rtsp-reconnect-attempts", &attempts, "select-rtp-protocol", &proto, "leaky",
        &leaky, "max-size-buffers", &max_buf, "file-loop", &loop, "disable-passthrough",
        &disable_pt, "disable-audio", &no_audio, "smart-record", &sr, "smart-rec-dir-path", &sr_dir,
        "smart-rec-file-prefix", &prefix, "smart-rec-video-cache", &vcache, "smart-rec-cache",
        &cache, "smart-rec-container", &sr_cont, "smart-rec-mode", &sr_mode,
        "smart-rec-default-duration", &dur, "smart-rec-status", &sr_stat, "rtsp-reconnect-interval",
        &rtsp_iv, "init-rtsp-reconnect-interval", &init_rtsp, "latency", &latency, "source-id",
        &source_id, "udp-buffer-size", &udp, "extract-sei-type5-data", &sei5, "low-latency-mode",
        &low, "sei-uuid", &sei, "drop-on-latency", &drop_lat, "ipc-buffer-timestamp-copy",
        &ipc_copy, "ipc-socket-path", &ipc_path, "ipc-connection-attempts", &ipc_att,
        "ipc-connection-interval", &ipc_iv, "simulate-fps-interval-ms", &sim, NULL);

    CHECK(uri == NULL, "uri default NULL");
    CHECK(extra == 1, "num-extra-surfaces default 1");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(memtype == 0, "cudadec-memtype default 0 (device)");
    CHECK(drop == 0, "drop-frame-interval default 0");
    CHECK(type == 0, "type default 0 (auto)");
    CHECK(skip == 0, "dec-skip-frames default 0 (decode_all)");
    CHECK(bufmode == 3, "buffer-mode default 3 (auto)");
    CHECK(attempts == -1, "rtsp-reconnect-attempts default -1");
    CHECK(proto == 7, "select-rtp-protocol default 7 (udp-udpmcast-tcp)");
    CHECK(leaky == 0, "leaky default 0");
    CHECK(max_buf == 200, "max-size-buffers default 200");
    CHECK(loop == FALSE, "file-loop default FALSE");
    CHECK(disable_pt == FALSE, "disable-passthrough default FALSE");
    CHECK(no_audio == TRUE, "disable-audio default TRUE");
    CHECK(sr == 0, "smart-record default 0 (disabled, no-op ok)");
    CHECK(sr_dir == NULL, "smart-rec-dir-path default NULL");
    CHECK(prefix && strcmp(prefix, "Smart_Record") == 0, "smart-rec-file-prefix default");
    CHECK(vcache == 20, "smart-rec-video-cache default 20");
    CHECK(cache == 20, "smart-rec-cache default 20");
    CHECK(sr_cont == 0, "smart-rec-container default 0");
    CHECK(sr_mode == 0, "smart-rec-mode default 0");
    CHECK(dur == 20, "smart-rec-default-duration default 20");
    CHECK(sr_stat == FALSE, "smart-rec-status default FALSE");
    CHECK(rtsp_iv == 0, "rtsp-reconnect-interval default 0");
    CHECK(init_rtsp == 0, "init-rtsp-reconnect-interval default 0");
    CHECK(latency == 100, "latency default 100");
    CHECK(source_id == -1, "source-id default -1");
    CHECK(udp == 524288, "udp-buffer-size default 524288");
    CHECK(sei5 == FALSE, "extract-sei-type5-data default FALSE");
    CHECK(low == FALSE, "low-latency-mode default FALSE");
    CHECK(sei == NULL, "sei-uuid default NULL");
    CHECK(drop_lat == TRUE, "drop-on-latency default TRUE");
    CHECK(ipc_copy == FALSE, "ipc-buffer-timestamp-copy default FALSE");
    CHECK(ipc_path == NULL, "ipc-socket-path default NULL");
    CHECK(ipc_att == -1, "ipc-connection-attempts default -1");
    CHECK(ipc_iv == 1000000, "ipc-connection-interval default 1000000");
    CHECK(sim == 0, "simulate-fps-interval-ms default 0");

    g_free(prefix);
    g_free(sei);
    g_free(sr_dir);
    g_free(ipc_path);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_bin();
    gchar *uri = NULL, *prefix = NULL, *sei = NULL;
    guint extra = 0, gpu = 0, drop = 0, sim = 0;
    gint memtype = -1, skip = -1, type = -1;
    gboolean loop = FALSE, no_audio = TRUE, low = FALSE, sei5 = FALSE;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/a.mp4", "num-extra-surfaces", 4u, "gpu-id", 1u,
                 "cudadec-memtype", 2, "drop-frame-interval", 5u, "type", 1, "dec-skip-frames", 2,
                 "file-loop", TRUE, "disable-audio", FALSE, "low-latency-mode", TRUE,
                 "extract-sei-type5-data", TRUE, "sei-uuid", "0123456789abcdef",
                 "smart-rec-file-prefix", "clip", "simulate-fps-interval-ms", 33u, NULL);
    g_object_get(e, "uri", &uri, "num-extra-surfaces", &extra, "gpu-id", &gpu, "cudadec-memtype",
                 &memtype, "drop-frame-interval", &drop, "type", &type, "dec-skip-frames", &skip,
                 "file-loop", &loop, "disable-audio", &no_audio, "low-latency-mode", &low,
                 "extract-sei-type5-data", &sei5, "sei-uuid", &sei, "smart-rec-file-prefix",
                 &prefix, "simulate-fps-interval-ms", &sim, NULL);
    CHECK(uri && strcmp(uri, "file:///tmp/a.mp4") == 0, "uri file:// roundtrip");
    g_free(uri);
    g_object_set(e, "uri", "rtsp://127.0.0.1:8554/s", NULL);
    g_object_get(e, "uri", &uri, NULL);
    CHECK(uri && strcmp(uri, "rtsp://127.0.0.1:8554/s") == 0, "uri rtsp:// roundtrip");
    CHECK(extra == 4, "num-extra-surfaces set 4");
    CHECK(gpu == 1, "gpu-id set 1");
    CHECK(memtype == 2, "cudadec-memtype set 2 (unified)");
    CHECK(drop == 5, "drop-frame-interval set 5");
    CHECK(type == 1, "type set 1 (uri)");
    CHECK(skip == 2, "dec-skip-frames set 2 (decode_key)");
    CHECK(loop == TRUE, "file-loop set TRUE");
    CHECK(no_audio == FALSE, "disable-audio set FALSE");
    CHECK(low == TRUE, "low-latency-mode set TRUE");
    CHECK(sei5 == TRUE, "extract-sei-type5-data set TRUE");
    CHECK(sei && strcmp(sei, "0123456789abcdef") == 0, "sei-uuid roundtrip");
    CHECK(prefix && strcmp(prefix, "clip") == 0, "smart-rec-file-prefix roundtrip");
    CHECK(sim == 33, "simulate-fps-interval-ms set 33");
    g_free(uri);
    g_free(sei);
    g_free(prefix);
    gst_object_unref(e);
}

static void test_smart_record_noop_readable(void)
{
    GstElement *e = make_bin();
    gboolean st = TRUE;

    if (!e)
        return;
    g_object_set(e, "smart-record", 1, "smart-rec-dir-path", "/tmp", NULL);
    g_object_get(e, "smart-rec-status", &st, NULL);
    CHECK(st == FALSE, "smart-rec-status stays FALSE (no-op, no nvdssr)");
    gst_object_unref(e);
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

static void test_pad_templates(void)
{
    GstElement *e = make_bin();
    GstElementClass *klass;
    GstPadTemplate *vsrc, *asrc;
    GstCaps *vcaps;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    vsrc = gst_element_class_get_pad_template(klass, "vsrc_%u");
    asrc = gst_element_class_get_pad_template(klass, "asrc_%u");
    CHECK(vsrc != NULL, "pad template vsrc_%u");
    CHECK(asrc != NULL, "pad template asrc_%u");
    if (vsrc) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(vsrc) == GST_PAD_SRC, "vsrc_%u is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(vsrc) == GST_PAD_SOMETIMES, "vsrc_%u SOMETIMES");
        vcaps = gst_pad_template_get_caps(vsrc);
        CHECK(caps_has(vcaps, "NV12"), "vsrc caps NV12");
        CHECK(caps_has(vcaps, "I420"), "vsrc caps I420");
        CHECK(caps_has(vcaps, "RGBA"), "vsrc caps RGBA");
        CHECK(caps_has(vcaps, "BGRx"), "vsrc caps BGRx");
        CHECK(caps_has(vcaps, "GRAY8"), "vsrc caps GRAY8");
        /* NVIDIA also advertises memory:NVMM; system/VAMemory/DMABuf is ok at runtime. */
        if (vcaps)
            gst_caps_unref(vcaps);
    }
    if (asrc) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(asrc) == GST_PAD_SRC, "asrc_%u is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(asrc) == GST_PAD_SOMETIMES, "asrc_%u SOMETIMES");
    }
    CHECK(gst_element_get_static_pad(e, "vsrc_0") == NULL,
          "vsrc_0 is sometimes (absent until pad-added)");
    gst_object_unref(e);
}

/* Ipc:// is a raw-frame Unix socket source, not a media URI decoder. */
static void test_ipc_uri_routes_to_unixfd(void)
{
    GstElement *e = make_bin();
    GstElement *child;
    GstElementFactory *factory;
    gchar *path = NULL;

    if (!e)
        return;
    g_object_set(e, "uri", "ipc:///tmp/urisrcbin-ipc.sock", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "ipc source enters READY");
    child = gst_bin_get_by_name(GST_BIN(e), "nvurisrc_bin_src_elem");
    CHECK(child != NULL, "ipc source child exists");
    if (child) {
        factory = gst_element_get_factory(child);
        CHECK(factory && strcmp(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)),
                                "nvunixfdsrc") == 0,
              "ipc:// uses nvunixfdsrc");
        g_object_get(child, "socket-path", &path, NULL);
        CHECK(path && strcmp(path, "/tmp/urisrcbin-ipc.sock") == 0,
              "ipc socket path passed to source");
        g_free(path);
        gst_object_unref(child);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_file_uri_still_uses_decodebin(void)
{
    GstElement *e = make_bin();
    GstElement *child;
    GstElementFactory *factory;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/urisrcbin-ipc.mp4", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "file source enters READY");
    child = gst_bin_get_by_name(GST_BIN(e), "nvurisrc_bin_src_elem");
    CHECK(child != NULL, "file source child exists");
    if (child) {
        factory = gst_element_get_factory(child);
        CHECK(factory && strcmp(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)),
                                "uridecodebin") == 0,
              "file:// still uses uridecodebin");
        gst_object_unref(child);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_ipc_uri_options_and_validation(void)
{
    GstElement *e = make_bin();
    GstElement *child;
    gchar *path = NULL;
    gboolean copy = FALSE;
    gint attempts = 0;
    guint64 interval = 0;

    if (!e)
        return;
    g_object_set(e, "uri", "IPC:///tmp/uri.sock", "ipc-socket-path", "/tmp/override.sock",
                 "ipc-buffer-timestamp-copy", TRUE, "ipc-connection-attempts", 3,
                 "ipc-connection-interval", (guint64)25000, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "uppercase IPC scheme enters READY");
    child = gst_bin_get_by_name(GST_BIN(e), "nvurisrc_bin_src_elem");
    CHECK(child != NULL, "uppercase IPC source child exists");
    if (child) {
        g_object_get(child, "socket-path", &path, "buffer-timestamp-copy", &copy,
                     "connection-attempts", &attempts, "connection-interval", &interval, NULL);
        CHECK(path && strcmp(path, "/tmp/override.sock") == 0,
              "explicit IPC socket path takes precedence");
        CHECK(copy, "IPC timestamp property forwarded");
        CHECK(attempts == 3 && interval == 25000, "IPC connection properties forwarded");
        g_free(path);
        gst_object_unref(child);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);

    const char *bad[] = {"ipc://host/tmp/a.sock", "ipc:///tmp/a.sock?mode=bad",
                         "ipc:///tmp/a.sock#frag"};
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        e = make_bin();
        if (!e)
            return;
        g_object_set(e, "uri", bad[i], NULL);
        CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
              "ambiguous IPC URI rejected");
        gst_element_set_state(e, GST_STATE_NULL);
        gst_object_unref(e);
    }
}

static void test_uri_scheme_change_in_ready(void)
{
    GstElement *e = make_bin();
    GstElement *child;
    gchar *uri = NULL;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/input.mp4", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "file source enters READY");
    g_object_set(e, "uri", "ipc:///tmp/input.sock", NULL);
    g_object_get(e, "uri", &uri, NULL);
    CHECK(uri && strcmp(uri, "file:///tmp/input.mp4") == 0,
          "file to IPC scheme change is rejected in READY");
    g_free(uri);
    child = gst_bin_get_by_name(GST_BIN(e), "nvurisrc_bin_src_elem");
    CHECK(child && g_strcmp0(gst_plugin_feature_get_name(
                                 GST_PLUGIN_FEATURE(gst_element_get_factory(child))),
                             "uridecodebin") == 0,
          "file child remains uridecodebin");
    if (child)
        gst_object_unref(child);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);

    e = make_bin();
    if (!e)
        return;
    g_object_set(e, "uri", "ipc:///tmp/input.sock", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "IPC source enters READY");
    g_object_set(e, "uri", "file:///tmp/input.mp4", NULL);
    g_object_get(e, "uri", &uri, NULL);
    CHECK(uri && strcmp(uri, "ipc:///tmp/input.sock") == 0,
          "IPC to file scheme change is rejected in READY");
    g_free(uri);
    child = gst_bin_get_by_name(GST_BIN(e), "nvurisrc_bin_src_elem");
    CHECK(child && g_strcmp0(gst_plugin_feature_get_name(
                                 GST_PLUGIN_FEATURE(gst_element_get_factory(child))),
                             "nvunixfdsrc") == 0,
          "IPC child remains nvunixfdsrc");
    /* Updating IPC properties while src_elem is live propagates to nvunixfdsrc. */
    g_object_set(e, "uri", "ipc:///tmp/input2.sock", "ipc-buffer-timestamp-copy", TRUE,
                 "ipc-socket-path", "/tmp/override.sock", "ipc-connection-attempts", 3,
                 "ipc-connection-interval", (guint64)500000, "rtsp-reconnect-attempts", 0, NULL);
    gint reconnect = 0;
    g_object_get(e, "rtsp-reconnect-attempts", &reconnect, NULL);
    CHECK(reconnect == -1, "rtsp-reconnect-attempts=0 resets to default -1");
    if (child) {
        gchar *sock = NULL;
        g_object_get(child, "socket-path", &sock, NULL);
        CHECK(g_strcmp0(sock, "/tmp/override.sock") == 0, "ipc-socket-path propagated live");
        g_free(sock);
        gst_object_unref(child);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_uri_src_bin_register(NULL), "register nvurisrcbin");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_smart_record_noop_readable();
    test_pad_templates();
    test_ipc_uri_routes_to_unixfd();
    test_file_uri_still_uses_decodebin();
    test_ipc_uri_options_and_validation();
    test_uri_scheme_change_in_ready();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvurisrcbin contract ok\n");
    return 0;
}
