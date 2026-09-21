/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsudpsrc / nvdsudpsink (issue #202).
 *
 * Derived from the public DS 9.1 tables
 *   https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsudpsrc.html
 *   https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsudpsink.html
 * and GREEN Apache g_param_spec names in src/gst-plugins/gst-nvdsudp/ BEFORE
 * implementation. Rank PRIMARY. Core names: address / port / host.
 * Rivermax-related properties must accept + round-trip (no-op).
 *
 * Loopback: ≥1 buffer 127.0.0.1 ephemeral port. SKIP if a factory cannot bind.
 * Do not clear GST_PLUGIN_SYSTEM_PATH (OSS udpsrc is the preferred inner).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdsudp.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_src_props[] = {
    "port",
    "address",
    "uri",
    "payload-size",
    "header-size",
    "num-packets",
    "local-iface-ip",
    "buffer-size",
    "reuse",
    "multicast-iface",
    "auto-multicast",
    "loop",
    "source-address",
    "gpu-id",
    "payload-multiple",
    "adjust-leap-seconds",
    "ptp-src",
    "st2022-7-streams",
    "use-rtp-timestamp",
    "caps",
    "used-socket",
};

static const char *k_sink_props[] = {
    "port",
    "host",
    "chunk-size",
    "packets-per-chunk",
    "payload-size",
    "packets-per-line",
    "sdp-file",
    "local-iface-ip",
    "internal-thread-core",
    "ptp-src",
    "render-thread-core",
    "gpu-id",
    "pass-rtp-timestamp",
};

static GstElement *make_named(const char *name)
{
    GstElement *e = gst_element_factory_make(name, NULL);
    CHECK(e != NULL, name);
    return e;
}

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

static void test_factories_rank_pads(void)
{
    GstElement *src = make_named("nvdsudpsrc");
    GstElement *sink = make_named("nvdsudpsink");
    GstElementFactory *f;
    GstPad *p;

    if (src) {
        CHECK(GST_OBJECT_FLAG_IS_SET(src, GST_ELEMENT_FLAG_SOURCE), "nvdsudpsrc is a source");
        p = gst_element_get_static_pad(src, "src");
        CHECK(p != NULL, "nvdsudpsrc pad src");
        if (p)
            gst_object_unref(p);
        f = gst_element_get_factory(src);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvdsudpsrc rank PRIMARY");
        gst_object_unref(src);
    }
    if (sink) {
        CHECK(GST_OBJECT_FLAG_IS_SET(sink, GST_ELEMENT_FLAG_SINK), "nvdsudpsink is a sink");
        p = gst_element_get_static_pad(sink, "sink");
        CHECK(p != NULL, "nvdsudpsink pad sink");
        if (p)
            gst_object_unref(p);
        f = gst_element_get_factory(sink);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvdsudpsink rank PRIMARY");
        gst_object_unref(sink);
    }
}

static void test_ds_property_names(void)
{
    GstElement *src = make_named("nvdsudpsrc");
    GstElement *sink = make_named("nvdsudpsink");
    size_t i;
    if (src) {
        GObjectClass *klass = G_OBJECT_GET_CLASS(src);
        for (i = 0; i < G_N_ELEMENTS(k_src_props); i++)
            CHECK(g_object_class_find_property(klass, k_src_props[i]) != NULL, k_src_props[i]);
        gst_object_unref(src);
    }
    if (sink) {
        GObjectClass *klass = G_OBJECT_GET_CLASS(sink);
        for (i = 0; i < G_N_ELEMENTS(k_sink_props); i++)
            CHECK(g_object_class_find_property(klass, k_sink_props[i]) != NULL, k_sink_props[i]);
        gst_object_unref(sink);
    }
}

static void test_src_defaults_and_core_props(void)
{
    GstElement *src = make_named("nvdsudpsrc");
    gint port = -1, bufsz = -1, gpu = 0;
    guint payload = 0, header = 99, npack = 0, pmult = 0;
    gboolean reuse = FALSE, auto_mc = FALSE, loop = FALSE, leap = TRUE, rtp = TRUE;
    gchar *address = NULL, *uri = NULL, *ptp = (gchar *)"x", *st = (gchar *)"x";
    gchar *srcaddr = (gchar *)"x", *miface = (gchar *)"x", *local = (gchar *)"x";
    guint64 lat = 1;

    if (!src)
        return;
    g_object_get(src, "port", &port, "address", &address, "uri", &uri, "payload-size", &payload,
                 "header-size", &header, "num-packets", &npack, "reuse", &reuse, "buffer-size",
                 &bufsz, "auto-multicast", &auto_mc, "loop", &loop, "gpu-id", &gpu,
                 "payload-multiple", &pmult, "adjust-leap-seconds", &leap, "use-rtp-timestamp",
                 &rtp, "ptp-src", &ptp, "st2022-7-streams", &st, "source-address", &srcaddr,
                 "multicast-iface", &miface, "local-iface-ip", &local, "latency-offset", &lat,
                 NULL);
    CHECK(port == 5004, "src port default 5004");
    CHECK(address && strcmp(address, "0.0.0.0") == 0, "src address default 0.0.0.0");
    CHECK(uri && strcmp(uri, "udp://0.0.0.0:5004") == 0, "src uri default");
    CHECK(payload == 1500, "src payload-size default 1500");
    CHECK(header == 0, "src header-size default 0");
    CHECK(npack == 10000, "src num-packets default 10000");
    CHECK(reuse == TRUE, "src reuse default TRUE");
    CHECK(bufsz == 0, "src buffer-size default 0");
    CHECK(auto_mc == TRUE, "src auto-multicast default TRUE");
    CHECK(loop == TRUE, "src loop default TRUE");
    CHECK(gpu == -1, "src gpu-id default -1");
    CHECK(pmult == 1000, "src payload-multiple default 1000");
    CHECK(leap == FALSE && rtp == FALSE, "src rtp flags default false");
    CHECK(ptp == NULL && st == NULL, "src ptp/st2022 default NULL");
    CHECK(srcaddr == NULL && miface == NULL, "src source-address/multicast-iface default NULL");
    CHECK(lat == 0, "src latency-offset default 0");
    g_free(address);
    g_free(uri);
    g_free(ptp);
    g_free(st);
    g_free(srcaddr);
    g_free(miface);
    g_free(local);

    g_object_set(src, "port", 5004, "address", "127.0.0.1", "gpu-id", 0, "ptp-src", "192.168.2.20",
                 "st2022-7-streams", "192.168.1.10:5004,192.168.101.10:5004", "payload-size", 1400u,
                 "use-rtp-timestamp", TRUE, "adjust-leap-seconds", TRUE, NULL);
    port = 0;
    gpu = -2;
    payload = 0;
    leap = FALSE;
    rtp = FALSE;
    address = NULL;
    ptp = NULL;
    st = NULL;
    g_object_get(src, "port", &port, "address", &address, "uri", &uri, "gpu-id", &gpu, "ptp-src",
                 &ptp, "st2022-7-streams", &st, "payload-size", &payload, "use-rtp-timestamp", &rtp,
                 "adjust-leap-seconds", &leap, NULL);
    CHECK(port == 5004, "src port set");
    CHECK(address && strcmp(address, "127.0.0.1") == 0, "src address set");
    CHECK(uri && strstr(uri, "127.0.0.1:5004"), "src uri follows address/port");
    CHECK(gpu == 0, "src gpu-id no-op stores");
    CHECK(ptp && strcmp(ptp, "192.168.2.20") == 0, "src ptp-src no-op stores");
    CHECK(st && strstr(st, "192.168.101.10"), "src st2022-7-streams no-op stores");
    CHECK(payload == 1400, "src payload-size stores");
    CHECK(rtp && leap, "src rtp flags store");
    g_free(address);
    g_free(uri);
    g_free(ptp);
    g_free(st);
    gst_object_unref(src);
}

static void test_sink_defaults_and_rivermax_noop(void)
{
    GstElement *sink = make_named("nvdsudpsink");
    gint port = -1, gpu = 0, core = 0;
    guint chunk = 0, ppc = 0, ppl = 0, payload = 0;
    gboolean loop = FALSE, auto_mc = TRUE, pass = TRUE;
    gchar *host = NULL, *sdp = (gchar *)"x", *ptp = (gchar *)"x", *render = (gchar *)"x";
    gchar *local = (gchar *)"x";

    if (!sink)
        return;
    g_object_get(sink, "port", &port, "host", &host, "chunk-size", &chunk, "packets-per-chunk",
                 &ppc, "payload-size", &payload, "packets-per-line", &ppl, "sdp-file", &sdp,
                 "internal-thread-core", &core, "gpu-id", &gpu, "pass-rtp-timestamp", &pass, "loop",
                 &loop, "auto-multicast", &auto_mc, "ptp-src", &ptp, "render-thread-core", &render,
                 "local-iface-ip", &local, NULL);
    CHECK(port == 5004, "sink port default 5004");
    CHECK(host && strcmp(host, "0.0.0.0") == 0, "sink host default 0.0.0.0");
    CHECK(chunk == 100, "sink chunk-size default 100");
    CHECK(ppc == 10, "sink packets-per-chunk default 10");
    CHECK(payload == 1400, "sink payload-size default 1400");
    CHECK(ppl == 4, "sink packets-per-line default 4");
    CHECK(sdp == NULL, "sink sdp-file default NULL");
    CHECK(core == -1, "sink internal-thread-core default -1");
    CHECK(gpu == -1, "sink gpu-id default -1");
    CHECK(pass == FALSE, "sink pass-rtp-timestamp default false");
    CHECK(loop == TRUE, "sink loop default TRUE");
    CHECK(auto_mc == FALSE, "sink auto-multicast default FALSE");
    CHECK(ptp == NULL && render == NULL, "sink ptp/render default NULL");
    g_free(host);
    g_free(sdp);
    g_free(ptp);
    g_free(render);
    g_free(local);

    g_object_set(sink, "host", "127.0.0.1", "port", 5004, "sdp-file", "sdp_video.txt", "gpu-id", 0,
                 "pass-rtp-timestamp", TRUE, "packets-per-line", 4u, "payload-size", 1220u,
                 "internal-thread-core", 2, NULL);
    port = 0;
    gpu = -2;
    pass = FALSE;
    ppl = 0;
    payload = 0;
    core = 0;
    host = NULL;
    sdp = NULL;
    g_object_get(sink, "host", &host, "port", &port, "sdp-file", &sdp, "gpu-id", &gpu,
                 "pass-rtp-timestamp", &pass, "packets-per-line", &ppl, "payload-size", &payload,
                 "internal-thread-core", &core, NULL);
    CHECK(host && strcmp(host, "127.0.0.1") == 0, "sink host set");
    CHECK(port == 5004, "sink port set");
    CHECK(sdp && strcmp(sdp, "sdp_video.txt") == 0, "sink sdp-file no-op stores");
    CHECK(gpu == 0, "sink gpu-id no-op stores");
    CHECK(pass == TRUE, "sink pass-rtp-timestamp stores");
    CHECK(ppl == 4 && payload == 1220, "sink rivermax packet fields store");
    CHECK(core == 2, "sink internal-thread-core stores");
    g_free(host);
    g_free(sdp);
    gst_object_unref(sink);
}

static void test_udp_loopback(void)
{
    GError *err = NULL;
    GstElement *recv, *send, *src_el, *fs;
    GstPad *sinkpad;
    GstBus *sbus;
    guint nbuf = 0;
    gint port = 0;
    GstMessage *msg;
    char desc[512];

    recv = gst_parse_launch("nvdsudpsrc name=usrc address=127.0.0.1 port=0 ! "
                            "fakesink name=fs sync=false",
                            &err);
    if (!recv) {
        fprintf(stderr, "recv parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        printf("SKIP nvdsudpsrc parse/bind\n");
        return;
    }
    if (gst_element_set_state(recv, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        gst_object_unref(recv);
        printf("SKIP nvdsudpsrc cannot bind\n");
        return;
    }
    src_el = gst_bin_get_by_name(GST_BIN(recv), "usrc");
    CHECK(src_el != NULL, "nvdsudpsrc in recv");
    if (src_el) {
        g_object_get(src_el, "port", &port, NULL);
        gst_object_unref(src_el);
    }
    if (port <= 0) {
        gst_element_set_state(recv, GST_STATE_NULL);
        gst_object_unref(recv);
        printf("SKIP nvdsudpsrc ephemeral port\n");
        return;
    }
    fs = gst_bin_get_by_name(GST_BIN(recv), "fs");
    if (fs) {
        sinkpad = gst_element_get_static_pad(fs, "sink");
        if (sinkpad) {
            gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &nbuf, NULL);
            gst_object_unref(sinkpad);
        }
        gst_object_unref(fs);
    }

    snprintf(desc, sizeof(desc),
             "videotestsrc num-buffers=4 is-live=false ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=10/1 ! "
             "nvdsudpsink host=127.0.0.1 port=%d sync=false",
             port);
    send = gst_parse_launch(desc, &err);
    if (!send) {
        fprintf(stderr, "send parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        gst_element_set_state(recv, GST_STATE_NULL);
        gst_object_unref(recv);
        printf("SKIP nvdsudpsink parse/bind\n");
        return;
    }
    if (gst_element_set_state(send, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        gst_element_set_state(recv, GST_STATE_NULL);
        gst_object_unref(send);
        gst_object_unref(recv);
        printf("SKIP nvdsudpsink cannot bind\n");
        return;
    }
    sbus = gst_element_get_bus(send);
    msg = gst_bus_timed_pop_filtered(sbus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "send: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "nvdsudpsink EOS");
    }
    if (msg)
        gst_message_unref(msg);
    /* datagrams are async; wait a bit for the receiver probe. */
    {
        int spins;
        for (spins = 0; spins < 50 && nbuf < 1; spins++)
            g_usleep(20000);
    }
    CHECK(nbuf >= 1, "UDP loopback ≥1 buffer");

    gst_element_set_state(send, GST_STATE_NULL);
    gst_element_set_state(recv, GST_STATE_NULL);
    gst_object_unref(sbus);
    gst_object_unref(send);
    gst_object_unref(recv);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_unsetenv("LOCAL_IFACE_IP");
    CHECK(gst_nv_dsudp_register(NULL), "register nvdsudp");
    test_factories_rank_pads();
    test_ds_property_names();
    test_src_defaults_and_core_props();
    test_sink_defaults_and_rivermax_noop();
    test_udp_loopback();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsudp contract ok\n");
    return 0;
}
