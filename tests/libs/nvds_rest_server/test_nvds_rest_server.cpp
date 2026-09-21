/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvds_rest_server (issue #203), written from
 * includes/nvds_rest_server.h, DS_RestServer /api/v1 paths, and the
 * stream JSON used by nvmultiurisrcbin (#183) BEFORE implementation:
 *
 *   nvds_rest_server_start(NvDsServerConfig*, NvDsServerCallbacks*, void*)
 *   binds ip:port and dispatches JSON into the callback structs.
 *   POST /api/v1/stream/add|remove with camera_id / camera_url / change.
 *   GET /live or /ready → HTTP 200. get-stream-info uses get_request_cb.
 *   nvds_rest_server_stop tears the listener down. No sudo.
 *
 * Do not require OTel/Prometheus (#204) or nvmultiurisrcbin (#183).
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include "nvds_rest_server.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

struct StreamHit {
    int calls;
    void *ctx;
    std::string camera_id;
    std::string camera_url;
    std::string camera_name;
    std::string change;
    std::string uri;
};

struct GetHit {
    int calls;
    void *ctx;
    NvDsServerGetRequestPropFlag flag;
    std::string uri;
};

static bool http_exchange(const char *method, const char *host, unsigned port, const char *path,
                          const char *body, std::string *resp)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv;
    std::string req;
    char buf[8192];
    ssize_t n;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return false;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return false;
    }
    req = std::string(method) + " " + path + " HTTP/1.1\r\nHost: " + host + "\r\n";
    if (body && body[0]) {
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(strlen(body)) +
               "\r\n";
    }
    req += "Connection: close\r\n\r\n";
    if (body && body[0])
        req += body;
    if (send(fd, req.data(), req.size(), 0) < 0) {
        close(fd);
        return false;
    }
    resp->clear();
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
        resp->append(buf, (size_t)n);
    close(fd);
    return !resp->empty();
}

static bool wait_http(const char *method, const char *host, unsigned port, const char *path,
                      const char *body, std::string *resp)
{
    for (int i = 0; i < 50; i++) {
        if (http_exchange(method, host, port, path, body, resp))
            return true;
        usleep(20 * 1000);
    }
    return false;
}

static unsigned parse_bound_port(const std::string &port)
{
    try {
        int p = std::stoi(port);
        return p > 0 ? (unsigned)p : 0;
    }
    catch (...) {
        return 0;
    }
}

static void test_header_enums(void)
{
    CHECK(STREAM_ADD_SUCCESS == 0, "STREAM_ADD_SUCCESS = 0");
    CHECK(STREAM_ADD_FAIL == 1, "STREAM_ADD_FAIL");
    CHECK(STREAM_REMOVE_SUCCESS == 2, "STREAM_REMOVE_SUCCESS");
    CHECK(STREAM_REMOVE_FAIL == 3, "STREAM_REMOVE_FAIL");
    CHECK(StatusOk == 0, "StatusOk = HTTP 200");
    CHECK(StatusAccepted == 1, "StatusAccepted = HTTP 202");
    CHECK(StatusBadRequest == 2, "StatusBadRequest = HTTP 400");
    CHECK(StatusNotImplemented == 14, "StatusNotImplemented = HTTP 501");
    CHECK(GET_LIVE_STREAM_INFO == (1 << 0), "GET_LIVE_STREAM_INFO");
    CHECK(GET_READY_INFO == (1 << 1), "GET_READY_INFO");
    CHECK(GET_LIVE_INFO == (1 << 2), "GET_LIVE_INFO");
    CHECK(GET_STARTUP_INFO == (1 << 3), "GET_STARTUP_INFO");
}

static void test_iequals(void)
{
    CHECK(iequals("POST", "post"), "iequals POST/post");
    CHECK(iequals("GET", "Get"), "iequals GET/Get");
    CHECK(!iequals("GET", "POST"), "iequals GET != POST");
    CHECK(iequals("", ""), "iequals empty");
    CHECK(!iequals("ab", "abc"), "iequals length");
}

static NvDsRestServer *start_loopback(NvDsServerCallbacks *cb, void *ctx, unsigned *port)
{
    NvDsServerConfig cfg;
    NvDsRestServer *srv;

    cfg.ip = "127.0.0.1";
    cfg.port = "0";
    srv = nvds_rest_server_start(&cfg, cb, ctx);
    if (!srv)
        return NULL;
    *port = parse_bound_port(cfg.port);
    if (*port == 0) {
        nvds_rest_server_stop(srv);
        return NULL;
    }
    return srv;
}

static void test_start_stop_null(void)
{
    NvDsServerConfig cfg;
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;

    CHECK(nvds_rest_server_start(NULL, &cb, NULL) == NULL, "start null config");
    CHECK(nvds_rest_server_start(&cfg, NULL, NULL) == NULL, "start null callbacks");
    nvds_rest_server_stop(NULL);

    cfg.ip = "127.0.0.1";
    cfg.port = "0";
    srv = nvds_rest_server_start(&cfg, &cb, NULL);
    CHECK(srv != NULL, "start 127.0.0.1:ephemeral");
    CHECK(parse_bound_port(cfg.port) != 0, "ephemeral port written back");
    nvds_rest_server_stop(srv);
}

static const char *k_add_json = "{\"key\":\"sensor\",\"value\":{"
                                "\"camera_id\":\"cam0\","
                                "\"camera_name\":\"front\","
                                "\"camera_url\":\"file:///tmp/clip.mp4\","
                                "\"change\":\"camera_add\"}}";

static const char *k_remove_json = "{\"key\":\"sensor\",\"value\":{"
                                   "\"camera_id\":\"cam0\","
                                   "\"camera_url\":\"file:///tmp/clip.mp4\","
                                   "\"change\":\"camera_remove\"}}";

static void test_stream_add_remove_and_health(void)
{
    StreamHit sh = {};
    GetHit gh = {};
    int ctx_token = 0x51;
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;

    cb.stream_cb = [&](NvDsServerStreamInfo *info, void *ctx) {
        sh.calls++;
        sh.ctx = ctx;
        sh.camera_id = info->value_camera_id;
        sh.camera_url = info->value_camera_url;
        sh.camera_name = info->value_camera_name;
        sh.change = info->value_change;
        sh.uri = info->uri;
        if (info->value_change.find("add") != std::string::npos) {
            info->status = STREAM_ADD_SUCCESS;
            info->stream_log = "STREAM_ADD_SUCCESS";
            info->err_info.code = StatusOk;
        }
        else {
            info->status = STREAM_REMOVE_SUCCESS;
            info->stream_log = "STREAM_REMOVE_SUCCESS";
            info->err_info.code = StatusOk;
        }
    };
    cb.get_request_cb = [&](NvDsServerGetRequestInfo *info, void *ctx) {
        gh.calls++;
        gh.ctx = ctx;
        gh.flag = info->get_request_flag;
        gh.uri = info->uri;
        info->err_info.code = StatusOk;
        if (info->get_request_flag == GET_LIVE_INFO) {
            info->status = GET_LIVE_INFO_SUCCESS;
            info->get_request_log = "GET_LIVE_INFO_SUCCESS";
            info->stream_info["ds-liveness"] = "YES";
        }
        else if (info->get_request_flag == GET_READY_INFO) {
            info->status = GET_READY_INFO_SUCCESS;
            info->get_request_log = "GET_READY_INFO_SUCCESS";
            info->stream_info["ds-ready"] = "YES";
        }
        else if (info->get_request_flag == GET_LIVE_STREAM_INFO) {
            info->status = GET_LIVE_STREAM_INFO_SUCCESS;
            info->get_request_log = "GET_LIVE_STREAM_INFO_SUCCESS";
            info->stream_info["stream-count"] = 1;
        }
    };

    srv = start_loopback(&cb, &ctx_token, &port);
    CHECK(srv != NULL, "start with stream_cb + get_request_cb");
    if (!srv)
        return;

    CHECK(wait_http("POST", "127.0.0.1", port, "/api/v1/stream/add", k_add_json, &resp),
          "POST /api/v1/stream/add connects");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "POST add HTTP 200");
    CHECK(resp.find("STREAM_ADD_SUCCESS") != std::string::npos, "POST add STREAM_ADD_SUCCESS");
    CHECK(sh.calls == 1, "stream_cb invoked once on add");
    CHECK(sh.ctx == &ctx_token, "stream_cb receives custom_ctx");
    CHECK(sh.camera_id == "cam0", "parsed camera_id");
    CHECK(sh.camera_url == "file:///tmp/clip.mp4", "parsed camera_url");
    CHECK(sh.camera_name == "front", "parsed camera_name");
    CHECK(sh.change.find("add") != std::string::npos, "parsed change contains add");
    CHECK(sh.uri.find("/api/v1/stream/add") != std::string::npos,
          "stream uri is /api/v1/stream/add");

    sh = {};
    CHECK(wait_http("POST", "127.0.0.1", port, "/api/v1/stream/remove", k_remove_json, &resp),
          "POST /api/v1/stream/remove connects");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "POST remove HTTP 200");
    CHECK(resp.find("STREAM_REMOVE_SUCCESS") != std::string::npos,
          "POST remove STREAM_REMOVE_SUCCESS");
    CHECK(sh.calls == 1, "stream_cb invoked on remove");
    CHECK(sh.camera_id == "cam0", "remove camera_id");
    CHECK(sh.change.find("remove") != std::string::npos, "change contains remove");

    CHECK(wait_http("GET", "127.0.0.1", port, "/live", NULL, &resp), "GET /live connects");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "GET /live HTTP 200");
    CHECK(gh.calls >= 1, "get_request_cb invoked for /live");
    CHECK(gh.flag == GET_LIVE_INFO, "/live sets GET_LIVE_INFO");
    CHECK(gh.ctx == &ctx_token, "get_request_cb receives custom_ctx");

    CHECK(wait_http("GET", "127.0.0.1", port, "/ready", NULL, &resp), "GET /ready connects");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "GET /ready HTTP 200");

    CHECK(wait_http("GET", "127.0.0.1", port, "/api/v1/stream/get-stream-info", NULL, &resp),
          "GET get-stream-info connects");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "GET get-stream-info HTTP 200");
    CHECK(gh.flag == GET_LIVE_STREAM_INFO, "get-stream-info sets GET_LIVE_STREAM_INFO");
    CHECK(resp.find("stream-info") != std::string::npos, "get-stream-info JSON has stream-info");

    nvds_rest_server_stop(srv);
    CHECK(!http_exchange("GET", "127.0.0.1", port, "/live", NULL, &resp),
          "stop closes the listener");
}

static void test_add_validation(void)
{
    StreamHit sh = {};
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;
    const char *empty_url = "{\"key\":\"sensor\",\"value\":{\"camera_id\":\"cam0\","
                            "\"camera_url\":\"\",\"change\":\"camera_add\"}}";
    const char *empty_id = "{\"key\":\"sensor\",\"value\":{\"camera_id\":\"\","
                           "\"camera_url\":\"file:///tmp/x.mp4\",\"change\":\"camera_add\"}}";

    cb.stream_cb = [&](NvDsServerStreamInfo *info, void *ctx) {
        (void)info;
        (void)ctx;
        sh.calls++;
    };
    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start for validation");
    if (!srv)
        return;

    CHECK(wait_http("POST", "127.0.0.1", port, "/api/v1/stream/add", empty_url, &resp),
          "POST empty url");
    CHECK(resp.find("400") != std::string::npos, "empty camera_url → 400");
    CHECK(resp.find("STREAM_ADD_FAIL") != std::string::npos, "empty url STREAM_ADD_FAIL");
    CHECK(sh.calls == 0, "stream_cb not invoked on empty url");

    CHECK(wait_http("POST", "127.0.0.1", port, "/api/v1/stream/add", empty_id, &resp),
          "POST empty id");
    CHECK(resp.find("400") != std::string::npos, "empty camera_id → 400");
    CHECK(resp.find("STREAM_ADD_FAIL") != std::string::npos, "empty id STREAM_ADD_FAIL");
    CHECK(sh.calls == 0, "stream_cb not invoked on empty id");

    CHECK(wait_http("GET", "127.0.0.1", port, "/api/v1/stream/add", NULL, &resp),
          "GET on stream/add");
    CHECK(resp.find("405") != std::string::npos, "GET stream/add → 405");

    nvds_rest_server_stop(srv);
}

static void test_live_ready_without_get_cb(void)
{
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;

    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start with empty callbacks");
    if (!srv)
        return;
    CHECK(wait_http("GET", "127.0.0.1", port, "/live", NULL, &resp), "GET /live no cb");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "GET /live 200 without get_request_cb");
    CHECK(wait_http("GET", "127.0.0.1", port, "/ready", NULL, &resp), "GET /ready no cb");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "GET /ready 200 without get_request_cb");
    CHECK(wait_http("GET", "127.0.0.1", port, "/api/v1/live", NULL, &resp), "GET /api/v1/live");
    CHECK(resp.find("HTTP/1.1 200") != std::string::npos, "GET /api/v1/live 200");
    nvds_rest_server_stop(srv);
}

int main(void)
{
    test_header_enums();
    test_iequals();
    test_start_stop_null();
    test_stream_add_remove_and_health();
    test_add_validation();
    test_live_ready_without_get_cb();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvds_rest_server contract tests ok\n");
    return 0;
}
