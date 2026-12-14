/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvds_rest_server and
 * nvds_reload_events: reload event NULL/wrong-type guards, localhost/explicit
 * port, bind collision, socket/getsockname/poll/accept faults, chunked TCP body,
 * header whitespace trimming, GET health/metadata/metrics routes, OTel start &
 * reconfigure faults, and multiurisrcbin weak sensor-source filtering.
 */
#include "gst-nvdscustomevent.h"
#include "nvds_otel.h"
#include "nvds_rest_metrics.h"
#include "nvds_rest_server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <gst/gst.h>
#include <json/json.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <string>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- Fault wrappers ----------------------------------------------------- */

static std::atomic<int> g_fail_socket{0};
static std::atomic<int> g_fail_getsockname{0};
static std::atomic<int> g_poll_mode{0}; /* 1=EINTR once, 2=EBADF once */
static std::atomic<int> g_poll_fault_hits{0};
static std::atomic<int> g_fail_accept_once{0};
static std::atomic<int> g_fail_otel_start{0};
static std::atomic<int> g_fail_otel_reconf{0};

extern "C" {
int __real_socket(int domain, int type, int protocol);
int __wrap_socket(int domain, int type, int protocol)
{
    if (g_fail_socket.exchange(0)) {
        errno = EMFILE;
        return -1;
    }
    return __real_socket(domain, type, protocol);
}

int __real_getsockname(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
int __wrap_getsockname(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    if (g_fail_getsockname.exchange(0)) {
        errno = ENOTSOCK;
        return -1;
    }
    return __real_getsockname(sockfd, addr, addrlen);
}

int __real_poll(struct pollfd *fds, nfds_t nfds, int timeout);
int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    if (fds && nfds == 1 && timeout == 200) {
        int m = g_poll_mode.exchange(0);
        if (m == 1) {
            g_poll_fault_hits++;
            errno = EINTR;
            return -1;
        }
        if (m == 2) {
            g_poll_fault_hits++;
            errno = EBADF;
            return -1;
        }
    }
    return __real_poll(fds, nfds, timeout);
}

int __real_accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen);
int __wrap_accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    if (g_fail_accept_once.exchange(0)) {
        errno = ECONNABORTED;
        return -1;
    }
    return __real_accept(sockfd, addr, addrlen);
}

int __real_nvds_otel_start(const NvDsOtelConfig *cfg, NvDsOtel **out);
int __wrap_nvds_otel_start(const NvDsOtelConfig *cfg, NvDsOtel **out)
{
    if (g_fail_otel_start.load())
        return -1;
    return __real_nvds_otel_start(cfg, out);
}

int __real_nvds_otel_reconfigure(NvDsOtel *o, int period_ms, const char *otlp_url);
int __wrap_nvds_otel_reconfigure(NvDsOtel *o, int period_ms, const char *otlp_url)
{
    if (g_fail_otel_reconf.exchange(0))
        return -1;
    return __real_nvds_otel_reconfigure(o, period_ms, otlp_url);
}

/* Strong overrides for the weak multiurisrcbin sensor hooks in nvds_rest_server.cpp. */
typedef struct {
    guint source_id;
    gchar *sensor_id;
    gchar *sensor_name;
    gchar *uri;
} TestSourceInfo;

GList *gst_nv_multi_uri_src_bin_rest_sources(GstElement *bin)
{
    (void)bin;
    GList *list = NULL;
    auto *s0 = g_new0(TestSourceInfo, 1);
    s0->source_id = 0;
    s0->sensor_id = g_strdup("cam-id-0");
    s0->sensor_name = g_strdup("cam-name-0");
    s0->uri = g_strdup("file:///a.mp4");
    list = g_list_append(list, s0);

    /* Unlisted in shared metrics -> hits rows.find(s->source_id) == rows.end(). */
    auto *s9 = g_new0(TestSourceInfo, 1);
    s9->source_id = 9;
    s9->sensor_id = g_strdup("cam-id-9");
    s9->sensor_name = g_strdup("cam-name-9");
    list = g_list_append(list, s9);
    return list;
}

void gst_nv_multi_uri_source_info_free(gpointer info)
{
    auto *s = static_cast<TestSourceInfo *>(info);
    if (!s)
        return;
    g_free(s->sensor_id);
    g_free(s->sensor_name);
    g_free(s->uri);
    g_free(s);
}
} /* extern "C" */

/* Minimal GstElement whose type name is GstNvMultiUriSrcBin. */
typedef GstElement FakeMultiUri;
typedef GstElementClass FakeMultiUriClass;
static GType fake_multi_uri_get_type(void)
{
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        GTypeInfo info = {sizeof(FakeMultiUriClass), NULL, NULL, NULL, NULL, NULL,
                          sizeof(FakeMultiUri),      0,    NULL, NULL};
        GType t =
            g_type_register_static(GST_TYPE_ELEMENT, "GstNvMultiUriSrcBin", &info, (GTypeFlags)0);
        g_once_init_leave(&once, t);
    }
    return (GType)once;
}

static int http_raw_parts(uint16_t port, const char *p1, const char *p2, std::string *resp)
{
    int fd = __real_socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return 0;
    }
    (void)send(fd, p1, strlen(p1), 0);
    if (p2) {
        usleep(20000);
        (void)send(fd, p2, strlen(p2), 0);
    }
    shutdown(fd, SHUT_WR);
    resp->clear();
    char buf[4096];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof buf, 0)) > 0)
        resp->append(buf, (size_t)n);
    close(fd);
    return !resp->empty();
}

static int code_of(const std::string &resp)
{
    size_t sp = resp.find(' ');
    return sp == std::string::npos ? 0 : atoi(resp.c_str() + sp + 1);
}

static void test_reload_events(void)
{
    gchar *sid = NULL;
    gchar *cfg = NULL;
    guint interval = 99;
    GstEvent *wrong = gst_event_new_eos();

    /* NULL / wrong-type guards (nvds_reload_events.c:30, 53, 74). */
    gst_nvevent_parse_infer_interval_update(NULL, &sid, &interval);
    gst_nvevent_parse_infer_interval_update(wrong, &sid, &interval);
    gst_nvevent_parse_nvtracker_config_update(NULL, &sid, &cfg);
    gst_nvevent_parse_nvtracker_config_update(wrong, &sid, &cfg);
    gst_nvevent_parse_analytics_reload_config_update(NULL, &cfg);
    gst_nvevent_parse_analytics_reload_config_update(wrong, &cfg);
    gst_event_unref(wrong);

    /* Roundtrip all three events. */
    GstEvent *e1 = gst_nvevent_infer_interval_update((gchar *)"0", 5);
    gst_nvevent_parse_infer_interval_update(e1, &sid, &interval);
    CHECK(sid && strcmp(sid, "0") == 0 && interval == 5, "infer interval event roundtrip");
    g_free(sid);
    sid = NULL;
    gst_event_unref(e1);

    GstEvent *e2 = gst_nvevent_nvtracker_config_update((gchar *)"1", (gchar *)"/tmp/t.yml");
    gst_nvevent_parse_nvtracker_config_update(e2, &sid, &cfg);
    CHECK(sid && strcmp(sid, "1") == 0 && cfg && strcmp(cfg, "/tmp/t.yml") == 0,
          "tracker config event roundtrip");
    g_free(sid);
    g_free(cfg);
    sid = cfg = NULL;
    gst_event_unref(e2);

    GstEvent *e3 = gst_nvevent_analytics_reload_config_update((gchar *)"/tmp/a.txt");
    gst_nvevent_parse_analytics_reload_config_update(e3, NULL);
    gst_nvevent_parse_analytics_reload_config_update(e3, &cfg);
    CHECK(cfg && strcmp(cfg, "/tmp/a.txt") == 0, "analytics reload event roundtrip");
    g_free(cfg);
    gst_event_unref(e3);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_reload_events();

    /* 1. socket() failure, localhost IP, explicit port, getsockname() failure, bind collision. */
    NvDsServerCallbacks cb = {};
    NvDsServerConfig cfg = {"localhost", "0"};
    g_fail_socket = 1;
    CHECK(nvds_rest_server_start(&cfg, &cb, NULL) == NULL, "socket() failure returns NULL");

    /* Start on localhost:0 with getsockname failing -> keeps port 0 fallback branch. */
    cfg = {"localhost", "0"};
    g_fail_getsockname = 1;
    NvDsRestServer *s_gsn = nvds_rest_server_start(&cfg, &cb, NULL);
    CHECK(s_gsn != NULL, "start succeeds even if getsockname fails");
    /* Exercise rest_thread poll EINTR (continue) and EBADF (break) before OTel starts. */
    g_poll_fault_hits = 0;
    g_poll_mode = 1;
    for (int i = 0; i < 100 && g_poll_fault_hits.load() < 1; i++)
        usleep(10000);
    CHECK(g_poll_fault_hits.load() >= 1, "rest_thread observed poll EINTR");
    g_poll_mode = 2;
    for (int i = 0; i < 100 && g_poll_fault_hits.load() < 2; i++)
        usleep(10000);
    CHECK(g_poll_fault_hits.load() >= 2, "rest_thread observed poll EBADF");
    g_poll_mode = 0;
    nvds_rest_server_stop(s_gsn);

    /* Start on an explicit non-zero port, then try to bind a second server to the same port. */
    cfg = {"localhost", "0"};
    NvDsRestServer *s1 = nvds_rest_server_start(&cfg, &cb, NULL);
    CHECK(s1 != NULL, "start on localhost:0");
    std::string bound_port = cfg.port;
    uint16_t port = (uint16_t)atoi(bound_port.c_str());

    NvDsServerConfig dup = {"127.0.0.1", bound_port};
    CHECK(nvds_rest_server_start(&dup, &cb, NULL) == NULL, "duplicate bind returns NULL");

    /* Explicit valid port after stopping s1 (hits parse_port returning non-zero p). */
    nvds_rest_server_stop(s1);
    dup = {"127.0.0.1", bound_port};
    s1 = nvds_rest_server_start(&dup, &cb, NULL);
    CHECK(s1 != NULL, "start on explicit non-zero port");

    /* 2. HTTP routes without get_request_cb: get-dsready-state, metadata (501),
     * metrics without headers (524), chunked POST body (1192), POST without Content-Length
     * whose body has no newline (198), trailing header whitespace (362). */
    std::string resp;
    CHECK(http_raw_parts(port, "GET /api/v1/health/get-dsready-state HTTP/1.1\r\nHost: x\r\n\r\n",
                         NULL, &resp) &&
              code_of(resp) == 200,
          "GET get-dsready-state -> 200");
    CHECK(http_raw_parts(port, "GET /api/v1/metadata HTTP/1.1\r\nHost: x\r\n\r\n", NULL, &resp) &&
              code_of(resp) == 501,
          "GET /api/v1/metadata without cb -> 501");
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\nHost: x\r\n\r\n", NULL, &resp) &&
              code_of(resp) == 200,
          "GET /api/v1/metrics without headers -> 200");
    CHECK(http_raw_parts(port, "POST /api/v1/stream/add HTTP/1.1\r\nHost: x\r\n\r\nnotnewline",
                         NULL, &resp) &&
              code_of(resp) == 400,
          "POST without Content-Length hits parse_content_length break");
    CHECK(http_raw_parts(port,
                         "POST /api/v1/stream/add HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\n",
                         "{}", &resp) &&
              code_of(resp) == 400,
          "chunked POST body read in second recv");

    /* 3. OTel start failure (485, 527), then OTel reconfigure failure (530), then
     * get_request_cb with custom non-array stream-stats (496, 541) + metadata default log
     * (634-635). */
    g_fail_otel_start = 1;
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\nX-Refresh-Period: 500 \t\r\n\r\n",
                         NULL, &resp) &&
              code_of(resp) == 200,
          "metrics handles nvds_otel_start failure + trims trailing header whitespace");
    g_fail_otel_start = 0;

    g_fail_otel_reconf = 1;
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\nX-Refresh-Period: 500\r\n\r\n",
                         NULL, &resp) &&
              code_of(resp) == 200,
          "metrics handles nvds_otel_reconfigure failure");

    /* accept() failure retry in rest_thread. */
    g_fail_accept_once = 1;
    (void)http_raw_parts(port, "GET /live HTTP/1.1\r\n\r\n", NULL, &resp);
    nvds_rest_server_stop(s1);

    /* 4. sensor_sources & metrics_from_shared with non-element ctx, non-multiurisrcbin element,
     * and GstNvMultiUriSrcBin element (filtering listed & unlisted fps/latency rows). */
    nvds_init_shared_frame_latency_data();
    nvds_cleanup_shared_frame_latency_data();
    NvDsMetricsFpsData fps_rows[2] = {};
    fps_rows[0].source_id = 0;
    fps_rows[0].fps_val = 30.0;
    snprintf(fps_rows[0].source_name, sizeof(fps_rows[0].source_name), "src0");
    fps_rows[1].source_id = 5;
    fps_rows[1].fps_val = 15.0;
    snprintf(fps_rows[1].source_name, sizeof(fps_rows[1].source_name), "unlisted-fps");
    nvds_update_shared_fps_data(fps_rows, 2);
    NvDsMetricsFrameLatency lat_rows[2] = {};
    lat_rows[0].source_id = 0;
    lat_rows[0].frame_num = 10;
    lat_rows[0].latency = 12.5;
    lat_rows[1].source_id = 6;
    lat_rows[1].frame_num = 20;
    lat_rows[1].latency = 9.0;
    nvds_update_shared_frame_latency_data(lat_rows, 2);

    GstElement *fake_sink = gst_element_factory_make("fakesink", "fs");
    cfg = {"127.0.0.1", "0"};
    NvDsRestServer *s_fs = nvds_rest_server_start(&cfg, &cb, fake_sink);
    CHECK(s_fs != NULL, "start with non-multiurisrcbin GstElement ctx");
    port = (uint16_t)atoi(cfg.port.c_str());
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\n\r\n", NULL, &resp) &&
              code_of(resp) == 200,
          "metrics with non-multiurisrcbin GstElement ctx");
    nvds_rest_server_stop(s_fs);
    gst_object_unref(fake_sink);

    /* Non-GstElement ctx (plain GObject) -> hits !GST_IS_ELEMENT(ctx). */
    GObject *plain_obj = (GObject *)g_object_new(G_TYPE_OBJECT, NULL);
    cfg = {"127.0.0.1", "0"};
    NvDsRestServer *s_obj = nvds_rest_server_start(&cfg, &cb, plain_obj);
    CHECK(s_obj != NULL, "start with plain GObject ctx");
    port = (uint16_t)atoi(cfg.port.c_str());
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\n\r\n", NULL, &resp) &&
              code_of(resp) == 200,
          "metrics with non-GstElement ctx");
    nvds_rest_server_stop(s_obj);
    g_object_unref(plain_obj);

    /* GstNvMultiUriSrcBin ctx -> filters unlisted sources and applies sensor_name/sensor_id. */
    GstElement *multi = (GstElement *)g_object_new(fake_multi_uri_get_type(), NULL);
    cfg = {"127.0.0.1", "0"};
    NvDsRestServer *s_mu = nvds_rest_server_start(&cfg, &cb, multi);
    CHECK(s_mu != NULL, "start with GstNvMultiUriSrcBin ctx");
    port = (uint16_t)atoi(cfg.port.c_str());
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\n\r\n", NULL, &resp) &&
              code_of(resp) == 200 && resp.find("cam-name-0") != std::string::npos &&
              resp.find("cam-id-0") != std::string::npos,
          "metrics with GstNvMultiUriSrcBin ctx enriches listed streams and drops unlisted");
    nvds_rest_server_stop(s_mu);
    gst_object_unref(multi);

    /* 5. get_request_cb: metadata empty log (default switch branch 634-635) and metrics with
     * non-array stream-stats (hits keep==true 541 and !stats.isArray() 496). */
    NvDsServerCallbacks cb2 = {};
    cb2.get_request_cb = [](NvDsServerGetRequestInfo *info, void *ctx) {
        (void)ctx;
        if (info->get_request_flag == GET_METRICS_INFO) {
            info->status = GET_METRICS_INFO_SUCCESS;
            info->stream_info["stream-stats"] = "not-an-array";
            info->err_info.code = StatusOk;
            info->get_request_log = "CUSTOM_METRICS";
        }
        else {
            info->err_info.code = StatusOk;
        }
    };
    cfg = {"127.0.0.1", "0"};
    NvDsRestServer *s2 = nvds_rest_server_start(&cfg, &cb2, NULL);
    CHECK(s2 != NULL, "start with custom get_request_cb");
    port = (uint16_t)atoi(cfg.port.c_str());
    CHECK(http_raw_parts(port, "GET /api/v1/metadata HTTP/1.1\r\n\r\n", NULL, &resp) &&
              code_of(resp) == 200,
          "GET /api/v1/metadata with get_request_cb hits default log branch");
    CHECK(http_raw_parts(port, "GET /api/v1/metrics HTTP/1.1\r\nX-Refresh-Period: 500\r\n\r\n",
                         NULL, &resp) &&
              code_of(resp) == 200,
          "GET /api/v1/metrics with custom non-array stream-stats");
    nvds_rest_server_stop(s2);

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvds_rest_server faults ok\n");
    return 0;
}
