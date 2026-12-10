/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvmultiurisrcbin.
 *
 * Derived from NVIDIA DS 9.1 gstdsnvmultiurisrcbin.cpp g_param_spec_* names,
 * pad template "src" (ALWAYS, mux src ghost), ELEMENTS.md rank PRIMARY,
 * and the packet REST note (http-port default 0 = REST off) BEFORE
 * implementation. CPU CI: factory / properties / caps only — no PLAYING.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvmultiurisrcbin.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* NVIDIA g_param_spec names from gstdsnvmultiurisrcbin.cpp, plus packet
 * aliases http-ip / http-port (NVIDIA GObject names are ip-address / port). */
static const char *k_ds_props[] = {
    "uri-list",
    "sensor-id-list",
    "sensor-name-list",
    "mode",
    "disable-audio",
    "ip-address",
    "http-ip",
    "disable-passthrough",
    "port",
    "http-port",
    "sei-uuid",
    "max-batch-size",
    "num-extra-surfaces",
    "gpu-id",
    "cudadec-memtype",
    "drop-frame-interval",
    "drop-on-latency",
    "extract-sei-type5-data-dec",
    "low-latency-mode",
    "dec-skip-frames",
    "buffer-mode",
    "select-rtp-protocol",
    "leaky",
    "max-size-buffers",
    "file-loop",
    "rtsp-reconnect-interval",
    "init-rtsp-reconnect-interval",
    "rtsp-reconnect-attempts",
    "latency",
    "udp-buffer-size",
    "smart-record",
    "smart-rec-dir-path",
    "smart-rec-file-prefix",
    "smart-rec-video-cache",
    "smart-rec-cache",
    "smart-rec-container",
    "smart-rec-mode",
    "smart-rec-default-duration",
    "ipc-buffer-timestamp-copy",
    "ipc-socket-path",
    "ipc-connection-attempts",
    "ipc-connection-interval",
    "sensorID-padID-mapping",
    "enable-error-propagation",
    "proto-lib",
    "conn-str",
    "topic",
    "simulate-fps-interval-ms",
    "batched-push-timeout",
    "width",
    "height",
    "enable-padding",
    "num-surfaces-per-frame",
    "live-source",
    "sync-inputs",
    "buffer-pool-size",
    "max-latency",
    "attach-sys-ts",
    "config-file-path",
    "nvbuf-memory-type",
    "compute-hw",
    "interpolation-method",
    "frame-num-reset-on-eos",
    "frame-num-reset-on-stream-reset",
    "frame-duration",
    "async-process",
    "drop-pipeline-eos",
    "extract-sei-type5-data",
    "sort-batch",
    "cache-buffer",
    "cache-buffer-timeout",
    "extract-sei-sim-time",
    "align-first-buffer",
    "sync-inputs-ntp",
    "drop-backward-sei",
};

static GstElement *make_bin(void)
{
    GstElement *e = gst_element_factory_make("nvmultiurisrcbin", NULL);
    CHECK(e != NULL, "nvmultiurisrcbin factory");
    return e;
}

static void test_factory_gtype_rank(void)
{
    GstElement *e = make_bin();
    GstElementFactory *f;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BIN(e), "nvmultiurisrcbin is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvmultiurisrcbin") == 0, "factory name nvmultiurisrcbin");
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
    gchar *uri_list = (gchar *)"x";
    gchar *sensor = (gchar *)"x";
    gchar *ip = NULL;
    gchar *http_ip = NULL;
    gchar *port = NULL;
    guint http_port = 99, max_batch = 0, gpu = 99, width = 99, height = 99;
    gboolean loop = TRUE, no_audio = FALSE;
    gint batched = 0;

    if (!e)
        return;
    g_object_get(e, "uri-list", &uri_list, "sensor-id-list", &sensor, "ip-address", &ip, "http-ip",
                 &http_ip, "port", &port, "http-port", &http_port, "max-batch-size", &max_batch,
                 "width", &width, "height", &height, "gpu-id", &gpu, "file-loop", &loop,
                 "disable-audio", &no_audio, "batched-push-timeout", &batched, NULL);

    CHECK(uri_list == NULL, "uri-list default NULL");
    CHECK(sensor == NULL, "sensor-id-list default NULL");
    CHECK(ip && strcmp(ip, "localhost") == 0, "ip-address default localhost");
    CHECK(http_ip && strcmp(http_ip, "localhost") == 0, "http-ip default localhost");
    /* Packet: http-port default 0 = REST off (NVIDIA ships string port \"9000\"). */
    CHECK(port && strcmp(port, "0") == 0, "port default \"0\" (REST off)");
    CHECK(http_port == 0, "http-port default 0 (REST off)");
    CHECK(max_batch == 30, "max-batch-size default 30");
    CHECK(width == 0, "width default 0 (MUST be set for mux)");
    CHECK(height == 0, "height default 0");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(loop == FALSE, "file-loop default FALSE");
    CHECK(no_audio == TRUE, "disable-audio default TRUE");
    CHECK(batched == -1, "batched-push-timeout default -1");

    g_free(ip);
    g_free(http_ip);
    g_free(port);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_bin();
    gchar *uri_list = NULL, *sensor = NULL, *ip = NULL, *port = NULL, *http_ip = NULL;
    guint http_port = 0, max_batch = 0, width = 0, height = 0, gpu = 0;
    gboolean loop = FALSE, no_audio = TRUE;

    if (!e)
        return;
    g_object_set(e, "uri-list", "file:///tmp/a.mp4,file:///tmp/b.mp4", "sensor-id-list",
                 "cam0,cam1", "ip-address", "127.0.0.1", "port", "19001", "max-batch-size", 4u,
                 "width", 256u, "height", 256u, "gpu-id", 1u, "file-loop", TRUE, "disable-audio",
                 FALSE, NULL);
    g_object_get(e, "uri-list", &uri_list, "sensor-id-list", &sensor, "ip-address", &ip, "http-ip",
                 &http_ip, "port", &port, "http-port", &http_port, "max-batch-size", &max_batch,
                 "width", &width, "height", &height, "gpu-id", &gpu, "file-loop", &loop,
                 "disable-audio", &no_audio, NULL);
    CHECK(uri_list && strcmp(uri_list, "file:///tmp/a.mp4,file:///tmp/b.mp4") == 0,
          "uri-list comma-separated roundtrip");
    CHECK(sensor && strcmp(sensor, "cam0,cam1") == 0, "sensor-id-list roundtrip");
    CHECK(ip && strcmp(ip, "127.0.0.1") == 0, "ip-address roundtrip");
    CHECK(http_ip && strcmp(http_ip, "127.0.0.1") == 0, "http-ip aliases ip-address");
    CHECK(port && strcmp(port, "19001") == 0, "port string roundtrip");
    CHECK(http_port == 19001, "http-port aliases port");
    CHECK(max_batch == 4, "max-batch-size set 4");
    CHECK(width == 256 && height == 256, "width/height set");
    CHECK(gpu == 1, "gpu-id set 1");
    CHECK(loop == TRUE, "file-loop set TRUE");
    CHECK(no_audio == FALSE, "disable-audio set FALSE");
    g_free(uri_list);
    g_free(sensor);
    g_free(ip);
    g_free(http_ip);
    g_free(port);

    g_object_set(e, "http-ip", "0.0.0.0", "http-port", 9000u, NULL);
    g_object_get(e, "ip-address", &ip, "port", &port, "http-port", &http_port, NULL);
    CHECK(ip && strcmp(ip, "0.0.0.0") == 0, "http-ip writes ip-address");
    CHECK(port && strcmp(port, "9000") == 0, "http-port writes port string");
    CHECK(http_port == 9000, "http-port set 9000");
    g_free(ip);
    g_free(port);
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
    GstPadTemplate *src;
    GstPad *pad;
    GstCaps *caps;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(src != NULL, "pad template src");
    if (src) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(src) == GST_PAD_SRC, "src is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS (mux ghost)");
        caps = gst_pad_template_get_caps(src);
        CHECK(caps_has(caps, "NV12"), "src caps NV12");
        CHECK(caps_has(caps, "I420") || caps_has(caps, "RGBA"), "src caps I420 or RGBA");
        if (caps)
            gst_caps_unref(caps);
    }
    pad = gst_element_get_static_pad(e, "src");
    CHECK(pad != NULL, "static src pad present at NULL");
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

/* DS 9.1 gstdsnvmultiurisrcbin.cpp installs these as g_param_spec_enum with
 * the GEnumValue tables of gst_nvdsurisrc_* / gst_video_cudadec_mem_type /
 * gst_nvmultiurisrcbin_mode. gst-launch nick strings must work. */
typedef struct {
    const char *prop;
    const char *type_name;
    const char *nick;
    gint value;
    gint dflt;
} EnumProp;

static const EnumProp k_enum_props[] = {
    {"mode", "GstNvMultiUriSrcBinModeType2",
     "Audio streams are muxed together; video streams are ignored", 1, 0},
    {"cudadec-memtype", "GstNvUriSrcBinCudaDecMemType2", "memtype_unified", 2, 0},
    {"dec-skip-frames", "SkipFrames2", "decode_key", 2, 0},
    {"select-rtp-protocol", "RtpProtocol2", "rtp-tcp", 4, 7},
    {"leaky", "Leaky2", "downstream-leak", 2, 0},
    {"buffer-mode", "BufferMode2", "synced", 4, 3},
    {"smart-record", "SmartRecordType2", "smart-rec-multi", 2, 0},
    {"smart-rec-mode", "SmartRecordMode2", "smart-rec-mode-video", 1, 0},
    {"smart-rec-container", "SmartRecordContainerType2", "smart-rec-mkv", 1, 0},
};

static void test_enum_properties(void)
{
    GstElement *e = make_bin();
    size_t i;

    if (!e)
        return;
    for (i = 0; i < G_N_ELEMENTS(k_enum_props); i++) {
        const EnumProp *ep = &k_enum_props[i];
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), ep->prop);
        gint v = -1;

        CHECK(ps != NULL, ep->prop);
        if (!ps)
            continue;
        CHECK(G_IS_PARAM_SPEC_ENUM(ps), ep->prop);
        if (!G_IS_PARAM_SPEC_ENUM(ps))
            continue;
        CHECK(g_strcmp0(g_type_name(ps->value_type), ep->type_name) == 0, ep->type_name);
        CHECK(G_PARAM_SPEC_ENUM(ps)->default_value == ep->dflt, ep->prop);
        gst_util_set_object_arg(G_OBJECT(e), ep->prop, ep->nick);
        g_object_get(e, ep->prop, &v, NULL);
        CHECK(v == ep->value, ep->nick);
    }
    gst_object_unref(e);
}

/* The bin batches through nvstreammux; where that element is not installed
 * the bin cannot start, and says so by failing NULL -> READY. */
static void test_ready_needs_nvstreammux(void)
{
    GstElementFactory *f = gst_element_factory_find("nvstreammux");
    GstElement *e;

    if (f) {
        gst_object_unref(f);
        printf("note: nvstreammux registered; missing-mux case not exercised\n");
        return;
    }
    e = make_bin();
    if (!e)
        return;
    CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "READY fails without nvstreammux");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_multi_uri_src_bin_register(NULL), "register nvmultiurisrcbin");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pad_templates();
    test_enum_properties();
    test_ready_needs_nvstreammux();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultiurisrcbin contract ok\n");
    return 0;
}
