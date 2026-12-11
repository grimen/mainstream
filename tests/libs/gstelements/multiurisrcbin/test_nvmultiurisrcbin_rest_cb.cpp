/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultiurisrcbin's nvds_rest_server callbacks, called with request info
 * built here instead of an HTTP request. nvds_rest_server_start/stop are
 * replaced (-Wl,--wrap) so the callback set the bin registers can be
 * captured; the request structs are the public ones of
 * includes/nvds_rest_server.h.
 *
 * Expected behaviour is the DS 9.1 Apache call site
 * (gst-plugins/gst-nvmultiurisrcbin/gstdsnvmultiurisrcbin.cpp):
 *  - each s_*_api_impl acts only when info->uri contains "/api/v1/";
 *  - the reload handlers answer "<FAIL>, <event> event creation failed" when
 *    the custom event cannot be built and "<FAIL>, <event> event not pushed"
 *    when the bin cannot push it downstream.
 * plus the rest.h seam: no server without a port, bound port of a server.
 */
#include <cstdio>
#include <cstring>
#include <string>

#include <gst/gst.h>

#include "gst-nvdscustomevent.h"
#include "gstnvmultiurisrcbin.h"
#include "nvds_rest_server.h"
#include "rest.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvDsServerCallbacks g_cbs;
static std::string g_port;
static int g_started, g_stopped;
static bool g_no_event;

extern "C" {
NvDsRestServer *__wrap__Z22nvds_rest_server_startP16NvDsServerConfigP19NvDsServerCallbacksPv(
    NvDsServerConfig *conf, NvDsServerCallbacks *cbs, void *ctx);
void __wrap__Z21nvds_rest_server_stopP14NvDsRestServer(NvDsRestServer *srv);
GstEvent *__real_gst_nvevent_analytics_reload_config_update(gchar *path);
GstEvent *__wrap_gst_nvevent_analytics_reload_config_update(gchar *path);
}

static char g_server_token;

NvDsRestServer *__wrap__Z22nvds_rest_server_startP16NvDsServerConfigP19NvDsServerCallbacksPv(
    NvDsServerConfig *conf, NvDsServerCallbacks *cbs, void *ctx)
{
    (void)ctx;
    g_cbs = *cbs;
    g_port = conf->port;
    g_started++;
    return reinterpret_cast<NvDsRestServer *>(&g_server_token);
}

void __wrap__Z21nvds_rest_server_stopP14NvDsRestServer(NvDsRestServer *srv)
{
    CHECK(srv == reinterpret_cast<NvDsRestServer *>(&g_server_token),
          "stop gets the started server");
    g_stopped++;
}

GstEvent *__wrap_gst_nvevent_analytics_reload_config_update(gchar *path)
{
    if (g_no_event)
        return NULL;
    return __real_gst_nvevent_analytics_reload_config_update(path);
}

static GstNvMultiUriRest *start(GstElement *bin)
{
    return gst_nv_multi_uri_rest_start("127.0.0.1", "8123", bin);
}

/* A request whose uri is not under /api/v1/ is ignored by every handler. */
static void test_non_v1_uri_ignored(void)
{
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstNvMultiUriRest *rest = start(bin);
    const char *uri = "/api/v2/stream/add";

    NvDsServerStreamInfo s{};
    s.uri = uri;
    s.value_change = "camera_add";
    s.value_camera_id = "cam0";
    s.value_camera_url = "file:///a.mp4";
    g_cbs.stream_cb(&s, bin);
    CHECK(s.stream_log.empty(), "stream: not handled");
    GList *l = gst_nv_multi_uri_src_bin_rest_sources(bin);
    CHECK(l == NULL, "stream: no source added");
    g_list_free_full(l, gst_nv_multi_uri_source_info_free);

    NvDsServerAppInstanceInfo a{};
    a.uri = uri;
    a.appinstance_flag = QUIT_APP;
    g_cbs.appinstance_cb(&a, bin);
    CHECK(a.app_log.empty(), "app instance: not handled");

    NvDsServerMuxInfo m{};
    m.uri = uri;
    m.mux_flag = BATCHED_PUSH_TIMEOUT;
    m.batched_push_timeout = 1234;
    g_cbs.mux_cb(&m, bin);
    CHECK(m.mux_log.empty(), "mux: not handled");

    NvDsServerDecInfo d{};
    d.uri = uri;
    d.dec_flag = DROP_FRAME_INTERVAL;
    d.stream_id = "0";
    g_cbs.dec_cb(&d, bin);
    CHECK(d.dec_log.empty(), "decoder: not handled");

    NvDsServerConvInfo c{};
    c.uri = uri;
    c.conv_flag = SRC_CROP;
    c.stream_id = "0";
    g_cbs.conv_cb(&c, bin);
    CHECK(c.conv_log.empty(), "converter: not handled");

    NvDsServerInferInfo i{};
    i.uri = uri;
    i.stream_id = "0";
    g_cbs.infer_cb(&i, bin);
    CHECK(i.infer_log.empty(), "infer: not handled");

    NvDsServerNvTrackerInfo t{};
    t.uri = uri;
    t.stream_id = "0";
    g_cbs.nvTracker_cb(&t, bin);
    CHECK(t.nvTracker_log.empty(), "tracker: not handled");

    NvDsServerAnalyticsInfo an{};
    an.uri = uri;
    an.config_file_path = "/tmp/a.txt";
    g_cbs.analytics_cb(&an, bin);
    CHECK(an.analytics_log.empty(), "analytics: not handled");

    gst_nv_multi_uri_rest_stop(rest);
    gst_object_unref(bin);
}

/* An element without a src pad cannot push the reload event downstream. */
static void test_reload_not_pushed(void)
{
    GstElement *plain = gst_bin_new(NULL);
    gst_object_ref_sink(plain);
    GstNvMultiUriRest *rest = start(plain);
    NvDsServerAnalyticsInfo an{};
    an.uri = "/api/v1/analytics/reload-config";
    an.config_file_path = "/tmp/a.txt";
    g_cbs.analytics_cb(&an, plain);
    CHECK(an.status == RELOAD_CONFIG_UPDATE_FAIL, "not pushed: FAIL status");
    CHECK(an.err_info.code == StatusInternalServerError, "not pushed: internal error");
    CHECK(an.analytics_log == "RELOAD_CONFIG_UPDATE_FAIL, analytics-config-update event not pushed",
          "not pushed: DS log");
    gst_nv_multi_uri_rest_stop(rest);
    gst_object_unref(plain);
}

/* The reload event cannot be built: creation failure, nothing pushed. */
static void test_reload_event_creation_failed(void)
{
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstNvMultiUriRest *rest = start(bin);
    NvDsServerAnalyticsInfo an{};
    an.uri = "/api/v1/analytics/reload-config";
    an.config_file_path = "/tmp/a.txt";
    g_no_event = true;
    g_cbs.analytics_cb(&an, bin);
    g_no_event = false;
    CHECK(an.status == RELOAD_CONFIG_UPDATE_FAIL, "no event: FAIL status");
    CHECK(an.err_info.code == StatusInternalServerError, "no event: internal error");
    CHECK(an.analytics_log ==
              "RELOAD_CONFIG_UPDATE_FAIL, analytics-config-update event creation failed",
          "no event: DS log");
    gst_nv_multi_uri_rest_stop(rest);
    gst_object_unref(bin);
}

static void test_seam(void)
{
    int started = g_started;
    CHECK(gst_nv_multi_uri_rest_start("127.0.0.1", NULL, NULL) == NULL, "no port: no server");
    CHECK(gst_nv_multi_uri_rest_start("127.0.0.1", "", NULL) == NULL, "empty port: no server");
    CHECK(g_started == started, "no server started without a port");

    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstNvMultiUriRest *rest = gst_nv_multi_uri_rest_start(NULL, "9001", bin);
    CHECK(rest != NULL && g_port == "9001", "server on the given port");
    CHECK(gst_nv_multi_uri_rest_bound_port(rest) == 9001, "bound port reported");
    CHECK(gst_nv_multi_uri_rest_bound_port(NULL) == 0, "no server: port 0");
    int stopped = g_stopped;
    gst_nv_multi_uri_rest_stop(rest);
    gst_nv_multi_uri_rest_stop(NULL);
    CHECK(g_stopped == stopped + 1, "stop stops the server once; NULL is a no-op");
    gst_object_unref(bin);

    gst_nv_multi_uri_source_info_free(NULL);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_multi_uri_src_bin_register(NULL), "register nvmultiurisrcbin");
    test_non_v1_uri_ignored();
    test_reload_not_pushed();
    test_reload_event_creation_failed();
    test_seam();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultiurisrcbin_rest_cb: all checks passed\n");
    return 0;
}
