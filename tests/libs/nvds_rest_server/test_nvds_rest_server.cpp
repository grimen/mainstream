/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvds_rest_server, written from
 * includes/nvds_rest_server.h, DS_RestServer /api/v1 paths, and the
 * stream JSON used by nvmultiurisrcbin BEFORE implementation:
 *
 *   nvds_rest_server_start(NvDsServerConfig*, NvDsServerCallbacks*, void*)
 *   binds ip:port and dispatches JSON into the callback structs.
 *   POST /api/v1/stream/add|remove with camera_id / camera_url / change.
 *   GET /live or /ready → HTTP 200. get-stream-info uses get_request_cb.
 *   nvds_rest_server_stop tears the listener down. No sudo.
 *
 * Do not require OTel/Prometheus or nvmultiurisrcbin.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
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

/*
 * Property routes. Contract: includes/nvds_rest_server.h callback
 * structs + the DS 9.1 /api/v1 request shapes documented for DS_RestServer:
 *   {"stream": {"stream_id": "0", "<property>": <value>}}
 * Each route fills its Info struct (uri, <x>_flag, stream_id, value) and
 * calls the matching callback with custom_ctx; the callback's err_info.code
 * and <x>_log become the response status/reason. Bad values → 400
 * "<FLAG>_UPDATE_FAIL, ..." without calling the callback.
 */
static int http_code(const std::string &resp)
{
    if (resp.compare(0, 9, "HTTP/1.1 ") != 0 || resp.size() < 12)
        return -1;
    return atoi(resp.c_str() + 9);
}

static Json::Value http_json(const std::string &resp)
{
    Json::Value v;
    Json::CharReaderBuilder b;
    std::string err;
    size_t pos = resp.find("\r\n\r\n");
    if (pos == std::string::npos)
        return v;
    std::unique_ptr<Json::CharReader> r(b.newCharReader());
    std::string body = resp.substr(pos + 4);
    if (!r->parse(body.data(), body.data() + body.size(), &v, &err))
        return Json::Value();
    return v;
}

static bool http_raw(unsigned port, const std::string &req, std::string *resp)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv;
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
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        send(fd, req.data(), req.size(), 0) < 0) {
        close(fd);
        return false;
    }
    resp->clear();
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
        resp->append(buf, (size_t)n);
    close(fd);
    return !resp->empty();
}

struct PropHits {
    int roi, dec, enc, conv, mux, osd, inferserver, app;
    void *ctx;
    NvDsServerRoiInfo roi_info;
    NvDsServerDecInfo dec_info;
    NvDsServerEncInfo enc_info;
    NvDsServerConvInfo conv_info;
    NvDsServerMuxInfo mux_info;
    NvDsServerOsdInfo osd_info;
    NvDsServerInferServerInfo inferserver_info;
    NvDsServerAppInstanceInfo app_info;
    /* When set, every callback reports this failure instead of success. */
    bool fail;
};

static int prop_total(const PropHits &h)
{
    return h.roi + h.dec + h.enc + h.conv + h.mux + h.osd + h.inferserver + h.app;
}

static void prop_callbacks(NvDsServerCallbacks *cb, PropHits *h)
{
    cb->roi_cb = [h](NvDsServerRoiInfo *info, void *ctx) {
        h->roi++;
        h->ctx = ctx;
        h->roi_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->roi_log = h->fail ? "ROI_UPDATE_FAIL, cb" : "ROI_UPDATE_SUCCESS";
    };
    cb->dec_cb = [h](NvDsServerDecInfo *info, void *ctx) {
        h->dec++;
        h->ctx = ctx;
        h->dec_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->dec_log = h->fail ? "DEC_FAIL, cb" : "DEC_OK_FROM_CB";
    };
    cb->enc_cb = [h](NvDsServerEncInfo *info, void *ctx) {
        h->enc++;
        h->ctx = ctx;
        h->enc_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->enc_log = h->fail ? "ENC_FAIL, cb" : "ENC_OK_FROM_CB";
    };
    cb->conv_cb = [h](NvDsServerConvInfo *info, void *ctx) {
        h->conv++;
        h->ctx = ctx;
        h->conv_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->conv_log = h->fail ? "CONV_FAIL, cb" : "CONV_OK_FROM_CB";
    };
    cb->mux_cb = [h](NvDsServerMuxInfo *info, void *ctx) {
        h->mux++;
        h->ctx = ctx;
        h->mux_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->mux_log = h->fail ? "MUX_FAIL, cb" : "MUX_OK_FROM_CB";
    };
    cb->osd_cb = [h](NvDsServerOsdInfo *info, void *ctx) {
        h->osd++;
        h->ctx = ctx;
        h->osd_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->osd_log = h->fail ? "OSD_FAIL, cb" : "OSD_OK_FROM_CB";
    };
    cb->inferserver_cb = [h](NvDsServerInferServerInfo *info, void *ctx) {
        h->inferserver++;
        h->ctx = ctx;
        h->inferserver_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->inferserver_log = h->fail ? "INFERSERVER_FAIL, cb" : "INFERSERVER_OK_FROM_CB";
    };
    cb->appinstance_cb = [h](NvDsServerAppInstanceInfo *info, void *ctx) {
        h->app++;
        h->ctx = ctx;
        h->app_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        info->app_log = h->fail ? "QUIT_FAIL, cb" : "QUIT_SUCCESS";
    };
}

/* POST path+body; expect HTTP `code`, body.status "HTTP/1.1 <code> ..." and
 * exactly `calls` new callback invocations. Returns the parsed body. */
static Json::Value post_expect(unsigned port, PropHits *h, const char *path, const char *body,
                               int code, int calls)
{
    std::string resp;
    char msg[512];
    int before = prop_total(*h);

    snprintf(msg, sizeof(msg), "POST %s connects", path);
    CHECK(http_exchange("POST", "127.0.0.1", port, path, body, &resp), msg);
    snprintf(msg, sizeof(msg), "POST %s %s → HTTP %d (got %d)", path, body, code, http_code(resp));
    CHECK(http_code(resp) == code, msg);
    Json::Value j = http_json(resp);
    snprintf(msg, sizeof(msg), "POST %s → body.status HTTP/1.1 %d", path, code);
    CHECK(j.isObject() &&
              j.get("status", "").asString().find("HTTP/1.1 " + std::to_string(code)) == 0,
          msg);
    snprintf(msg, sizeof(msg), "POST %s → %d callback call(s) (got %d)", path, calls,
             prop_total(*h) - before);
    CHECK(prop_total(*h) - before == calls, msg);
    return j;
}

static void test_prop_routes_invoke_callbacks(void)
{
    static PropHits h;
    int ctx_token = 0x380;
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    Json::Value j;

    h = PropHits();
    prop_callbacks(&cb, &h);
    srv = start_loopback(&cb, &ctx_token, &port);
    CHECK(srv != NULL, "start with property callbacks");
    if (!srv)
        return;

    j = post_expect(port, &h, "/api/v1/dec/drop-frame-interval",
                    "{\"stream\":{\"stream_id\":\"0\",\"drop_frame_interval\":2}}", 200, 1);
    CHECK(h.dec == 1, "dec_cb called for drop-frame-interval");
    CHECK(h.ctx == &ctx_token, "dec_cb receives custom_ctx");
    CHECK(h.dec_info.dec_flag == DROP_FRAME_INTERVAL, "dec_flag DROP_FRAME_INTERVAL");
    CHECK(h.dec_info.stream_id == "0", "dec stream_id");
    CHECK(h.dec_info.root_key == "stream", "dec root_key");
    CHECK(h.dec_info.drop_frame_interval == 2, "drop_frame_interval parsed");
    CHECK(h.dec_info.uri.find("/api/v1/dec/drop-frame-interval") != std::string::npos, "dec uri");
    CHECK(j.get("reason", "").asString() == "DEC_OK_FROM_CB", "reason is dec_log");

    post_expect(port, &h, "/api/v1/dec/skip-frames",
                "{\"stream\":{\"stream_id\":\"1\",\"skip_frames\":2}}", 200, 1);
    CHECK(h.dec_info.dec_flag == SKIP_FRAMES, "dec_flag SKIP_FRAMES");
    CHECK(h.dec_info.stream_id == "1", "skip-frames stream_id");
    CHECK(h.dec_info.skip_frames == 2, "skip_frames parsed");

    post_expect(port, &h, "/api/v1/dec/low-latency-mode",
                "{\"stream\":{\"stream_id\":\"0\",\"low_latency_mode\":true}}", 200, 1);
    CHECK(h.dec_info.dec_flag == LOW_LATENCY_MODE, "dec_flag LOW_LATENCY_MODE");
    CHECK(h.dec_info.low_latency_mode, "low_latency_mode parsed");

    post_expect(port, &h, "/api/v1/enc/bitrate",
                "{\"stream\":{\"stream_id\":\"0\",\"bitrate\":2000000}}", 200, 1);
    CHECK(h.enc == 1, "enc_cb called for bitrate");
    CHECK(h.enc_info.enc_flag == BITRATE, "enc_flag BITRATE");
    CHECK(h.enc_info.bitrate == 2000000, "bitrate parsed");
    CHECK(h.enc_info.stream_id == "0", "enc stream_id");

    post_expect(port, &h, "/api/v1/enc/force-idr",
                "{\"stream\":{\"stream_id\":\"0\",\"force_idr\":1}}", 200, 1);
    CHECK(h.enc_info.enc_flag == FORCE_IDR, "enc_flag FORCE_IDR");
    CHECK(h.enc_info.force_idr, "force_idr parsed");

    post_expect(port, &h, "/api/v1/enc/force-intra",
                "{\"stream\":{\"stream_id\":\"0\",\"force_intra\":1}}", 200, 1);
    CHECK(h.enc_info.enc_flag == FORCE_INTRA, "enc_flag FORCE_INTRA");
    CHECK(h.enc_info.force_intra, "force_intra parsed");

    post_expect(port, &h, "/api/v1/enc/iframe-interval",
                "{\"stream\":{\"stream_id\":\"0\",\"iframeinterval\":50}}", 200, 1);
    CHECK(h.enc_info.enc_flag == IFRAME_INTERVAL, "enc_flag IFRAME_INTERVAL");
    CHECK(h.enc_info.iframeinterval == 50, "iframeinterval parsed");

    j = post_expect(port, &h, "/api/v1/roi/update",
                    "{\"stream\":{\"stream_id\":\"0\",\"roi_count\":2,\"roi\":["
                    "{\"roi_id\":\"0\",\"left\":100,\"top\":300,\"width\":400,\"height\":400},"
                    "{\"roi_id\":\"1\",\"left\":550,\"top\":300,\"width\":500,\"height\":500}]}}",
                    200, 1);
    CHECK(h.roi == 1, "roi_cb called");
    CHECK(h.roi_info.roi_flag == ROI_UPDATE, "roi_flag ROI_UPDATE");
    CHECK(h.roi_info.stream_id == "0", "roi stream_id");
    CHECK(h.roi_info.roi_count == 2, "roi_count parsed");
    CHECK(h.roi_info.vect.size() == 2, "two RoiDimension entries");
    if (h.roi_info.vect.size() == 2) {
        CHECK(strcmp(h.roi_info.vect[1].roi_id, "1") == 0, "roi[1].roi_id");
        CHECK(h.roi_info.vect[1].left == 550 && h.roi_info.vect[1].top == 300 &&
                  h.roi_info.vect[1].width == 500 && h.roi_info.vect[1].height == 500,
              "roi[1] dimensions");
        CHECK(h.roi_info.vect[0].left == 100 && h.roi_info.vect[0].width == 400,
              "roi[0] dimensions");
    }
    CHECK(j.get("reason", "").asString() == "ROI_UPDATE_SUCCESS", "roi reason");

    post_expect(port, &h, "/api/v1/conv/srccrop",
                "{\"stream\":{\"stream_id\":\"0\",\"src_crop\":\"200:200:400:500\"}}", 200, 1);
    CHECK(h.conv == 1, "conv_cb called for srccrop");
    CHECK(h.conv_info.conv_flag == SRC_CROP, "conv_flag SRC_CROP");
    CHECK(h.conv_info.src_crop == "200:200:400:500", "src_crop parsed");

    post_expect(port, &h, "/api/v1/conv/destcrop",
                "{\"stream\":{\"stream_id\":\"0\",\"dest_crop\":\"0:0:640:480\"}}", 200, 1);
    CHECK(h.conv_info.conv_flag == DEST_CROP, "conv_flag DEST_CROP");
    CHECK(h.conv_info.dest_crop == "0:0:640:480", "dest_crop parsed");

    post_expect(port, &h, "/api/v1/conv/flip-method",
                "{\"stream\":{\"stream_id\":\"0\",\"flip_method\":2}}", 200, 1);
    CHECK(h.conv_info.conv_flag == FLIP_METHOD, "conv_flag FLIP_METHOD");
    CHECK(h.conv_info.flip_method == 2, "flip_method parsed");

    post_expect(port, &h, "/api/v1/conv/interpolation-method",
                "{\"stream\":{\"stream_id\":\"0\",\"interpolation_method\":1}}", 200, 1);
    CHECK(h.conv_info.conv_flag == INTERPOLATION_METHOD, "conv_flag INTERPOLATION_METHOD");
    CHECK(h.conv_info.interpolation_method == 1, "interpolation_method parsed");

    post_expect(port, &h, "/api/v1/mux/batched-push-timeout",
                "{\"stream\":{\"batched_push_timeout\":100000}}", 200, 1);
    CHECK(h.mux == 1, "mux_cb called for batched-push-timeout (no stream_id needed)");
    CHECK(h.mux_info.mux_flag == BATCHED_PUSH_TIMEOUT, "mux_flag BATCHED_PUSH_TIMEOUT");
    CHECK(h.mux_info.batched_push_timeout == 100000, "batched_push_timeout parsed");

    post_expect(port, &h, "/api/v1/mux/batched-push-timeout",
                "{\"stream\":{\"batched_push_timeout\":-1}}", 200, 1);
    CHECK(h.mux_info.batched_push_timeout == -1, "batched_push_timeout -1 accepted");

    post_expect(port, &h, "/api/v1/mux/max-latency", "{\"stream\":{\"max_latency\":100000}}", 200,
                1);
    CHECK(h.mux_info.mux_flag == MAX_LATENCY, "mux_flag MAX_LATENCY");
    CHECK(h.mux_info.max_latency == 100000, "max_latency parsed");

    post_expect(port, &h, "/api/v1/osd/process-mode",
                "{\"stream\":{\"stream_id\":\"0\",\"process_mode\":1}}", 200, 1);
    CHECK(h.osd == 1, "osd_cb called");
    CHECK(h.osd_info.osd_flag == PROCESS_MODE, "osd_flag PROCESS_MODE");
    CHECK(h.osd_info.process_mode == 1, "process_mode parsed");
    CHECK(h.osd_info.stream_id == "0", "osd stream_id");

    post_expect(port, &h, "/api/v1/inferserver/set-interval",
                "{\"stream\":{\"stream_id\":\"0\",\"interval\":2}}", 200, 1);
    CHECK(h.inferserver == 1, "inferserver_cb called");
    CHECK(h.inferserver_info.inferserver_flag == INFERSERVER_INTERVAL,
          "inferserver_flag INFERSERVER_INTERVAL");
    CHECK(h.inferserver_info.interval == 2, "inferserver interval parsed");

    j = post_expect(port, &h, "/api/v1/app/quit", "{\"stream\":{\"app_quit\":1}}", 200, 1);
    CHECK(h.app == 1, "appinstance_cb called");
    CHECK(h.app_info.appinstance_flag == QUIT_APP, "appinstance_flag QUIT_APP");
    CHECK(h.app_info.app_quit, "app_quit parsed");
    CHECK(j.get("reason", "").asString() == "QUIT_SUCCESS", "app quit reason");

    /* Callback-reported failure propagates as status + reason. */
    h.fail = true;
    j = post_expect(port, &h, "/api/v1/dec/skip-frames",
                    "{\"stream\":{\"stream_id\":\"0\",\"skip_frames\":1}}", 500, 1);
    CHECK(j.get("reason", "").asString() == "DEC_FAIL, cb", "callback failure reason");
    j = post_expect(port, &h, "/api/v1/enc/bitrate",
                    "{\"stream\":{\"stream_id\":\"0\",\"bitrate\":1}}", 500, 1);
    CHECK(j.get("reason", "").asString() == "ENC_FAIL, cb", "enc failure reason");
    h.fail = false;

    nvds_rest_server_stop(srv);
}

static void test_prop_validation(void)
{
    static PropHits h;
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;
    Json::Value j;

    h = PropHits();
    prop_callbacks(&cb, &h);
    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start for property validation");
    if (!srv)
        return;

    /* DS ranges: drop-frame-interval 0-30, skip-frames 0-2, flip 0-7,
     * interpolation 0-6, batched-push-timeout >= -1. */
    j = post_expect(port, &h, "/api/v1/dec/drop-frame-interval",
                    "{\"stream\":{\"stream_id\":\"0\",\"drop_frame_interval\":31}}", 400, 0);
    CHECK(j.get("reason", "").asString().find("DROP_FRAME_INTERVAL_UPDATE_FAIL") == 0,
          "drop 31 → DROP_FRAME_INTERVAL_UPDATE_FAIL");
    post_expect(port, &h, "/api/v1/dec/drop-frame-interval",
                "{\"stream\":{\"stream_id\":\"0\",\"drop_frame_interval\":30}}", 200, 1);
    j = post_expect(port, &h, "/api/v1/dec/skip-frames",
                    "{\"stream\":{\"stream_id\":\"0\",\"skip_frames\":3}}", 400, 0);
    CHECK(j.get("reason", "").asString().find("SKIP_FRAMES_UPDATE_FAIL") == 0,
          "skip 3 → SKIP_FRAMES_UPDATE_FAIL");
    j = post_expect(port, &h, "/api/v1/conv/flip-method",
                    "{\"stream\":{\"stream_id\":\"0\",\"flip_method\":8}}", 400, 0);
    CHECK(j.get("reason", "").asString().find("FLIP_METHOD_UPDATE_FAIL") != std::string::npos ||
              j.get("reason", "").asString().find("flip_method") != std::string::npos,
          "flip 8 reason names flip_method");
    post_expect(port, &h, "/api/v1/conv/interpolation-method",
                "{\"stream\":{\"stream_id\":\"0\",\"interpolation_method\":7}}", 400, 0);
    j = post_expect(port, &h, "/api/v1/mux/batched-push-timeout",
                    "{\"stream\":{\"batched_push_timeout\":-2}}", 400, 0);
    CHECK(j.get("reason", "").asString().find("BATCHED_PUSH_TIMEOUT_UPDATE_FAIL") == 0,
          "bpt -2 → BATCHED_PUSH_TIMEOUT_UPDATE_FAIL");

    /* Wrong JSON types → 400, never a crash or a callback. */
    j = post_expect(port, &h, "/api/v1/dec/drop-frame-interval",
                    "{\"stream\":{\"stream_id\":\"0\",\"drop_frame_interval\":\"abc\"}}", 400, 0);
    CHECK(j.get("reason", "").asString().find("DROP_FRAME_INTERVAL_UPDATE_FAIL") == 0,
          "string drop → DROP_FRAME_INTERVAL_UPDATE_FAIL");
    post_expect(port, &h, "/api/v1/dec/drop-frame-interval",
                "{\"stream\":{\"stream_id\":\"0\",\"drop_frame_interval\":-1}}", 400, 0);
    post_expect(port, &h, "/api/v1/enc/bitrate",
                "{\"stream\":{\"stream_id\":\"0\",\"bitrate\":-5}}", 400, 0);
    post_expect(port, &h, "/api/v1/mux/max-latency", "{\"stream\":{\"max_latency\":-1}}", 400, 0);
    post_expect(port, &h, "/api/v1/enc/force-idr",
                "{\"stream\":{\"stream_id\":\"0\",\"force_idr\":\"yes\"}}", 400, 0);
    post_expect(port, &h, "/api/v1/app/quit", "{\"stream\":{\"app_quit\":[1]}}", 400, 0);

    /* conv/roi require stream_id (DS); so do the other per-stream routes. */
    j = post_expect(port, &h, "/api/v1/conv/srccrop", "{\"stream\":{\"src_crop\":\"1:1:2:2\"}}",
                    400, 0);
    CHECK(j.get("reason", "").asString().find("SRC_CROP_UPDATE_FAIL") == 0,
          "srccrop without stream_id → SRC_CROP_UPDATE_FAIL");
    post_expect(port, &h, "/api/v1/conv/srccrop",
                "{\"stream\":{\"stream_id\":\"0\",\"src_crop\":\"\"}}", 400, 0);
    post_expect(port, &h, "/api/v1/dec/skip-frames", "{\"stream\":{\"skip_frames\":1}}", 400, 0);
    post_expect(port, &h, "/api/v1/enc/bitrate", "{\"stream\":{\"bitrate\":1000}}", 400, 0);
    post_expect(port, &h, "/api/v1/osd/process-mode", "{\"stream\":{\"process_mode\":1}}", 400, 0);
    post_expect(port, &h, "/api/v1/inferserver/set-interval", "{\"stream\":{\"interval\":1}}", 400,
                0);

    j = post_expect(port, &h, "/api/v1/roi/update",
                    "{\"stream\":{\"stream_id\":\"0\",\"roi_count\":0,\"roi\":[]}}", 400, 0);
    CHECK(j.get("reason", "").asString().find("ROI_UPDATE_FAIL") == 0, "roi_count 0 → FAIL");
    post_expect(port, &h, "/api/v1/roi/update",
                "{\"stream\":{\"stream_id\":\"0\",\"roi_count\":1}}", 400, 0);
    post_expect(port, &h, "/api/v1/roi/update",
                "{\"stream\":{\"roi_count\":1,\"roi\":[{\"roi_id\":\"0\",\"left\":1,\"top\":1,"
                "\"width\":1,\"height\":1}]}}",
                400, 0);

    /* Malformed / wrongly shaped bodies. */
    post_expect(port, &h, "/api/v1/dec/skip-frames", "{not json", 400, 0);
    post_expect(port, &h, "/api/v1/dec/skip-frames", "[1,2]", 400, 0);
    post_expect(port, &h, "/api/v1/dec/skip-frames", "{\"stream\":5}", 400, 0);
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/osd/process-mode", NULL, &resp),
          "POST without body connects");
    CHECK(http_code(resp) == 400, "POST property route without body → 400");

    /* Method check: property routes are POST-only. */
    CHECK(http_exchange("GET", "127.0.0.1", port, "/api/v1/dec/skip-frames", NULL, &resp),
          "GET on dec route connects");
    CHECK(http_code(resp) == 405, "GET dec/skip-frames → 405");
    CHECK(prop_total(h) == 1, "only the in-range drop-frame-interval reached a callback");

    nvds_rest_server_stop(srv);
}

static void test_prop_without_callback(void)
{
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;

    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start without property callbacks");
    if (!srv)
        return;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/enc/bitrate",
                        "{\"stream\":{\"stream_id\":\"0\",\"bitrate\":1000}}", &resp),
          "POST enc/bitrate no cb");
    CHECK(http_code(resp) == 501, "valid request, no enc_cb → 501");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/enc/bitrate",
                        "{\"stream\":{\"stream_id\":\"0\",\"bitrate\":-1}}", &resp),
          "POST invalid enc/bitrate no cb");
    CHECK(http_code(resp) == 400, "invalid request is 400 even without enc_cb");
    nvds_rest_server_stop(srv);
}

static void test_version_404_query_413(void)
{
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;
    Json::Value seen_req;
    Json::Value j;

    cb.custom_cb_endpt["/api/v1/custom"] = [&](const Json::Value &req, const Json::Value &in,
                                               Json::Value &out, struct mg_connection *conn,
                                               void *ctx) {
        (void)in;
        (void)conn;
        (void)ctx;
        seen_req = req;
        out["echo"] = "ok";
        return StatusOk;
    };
    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start for version/404/query/413");
    if (!srv)
        return;

    /* GET /version → {"version": "... REST API Version v1"} (DS VersionInfo). */
    CHECK(wait_http("GET", "127.0.0.1", port, "/version", NULL, &resp), "GET /version");
    CHECK(http_code(resp) == 200, "GET /version → 200");
    j = http_json(resp);
    CHECK(j.get("version", "").asString().find("REST API Version v1") != std::string::npos,
          "/version names REST API Version v1");

    /* Unregistered path → 404 Not Found (not 400). */
    CHECK(http_exchange("GET", "127.0.0.1", port, "/api/v1/no-such-route", NULL, &resp),
          "GET unknown path");
    CHECK(http_code(resp) == 404, "unknown path → 404");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v2/stream/add", "{}", &resp),
          "POST unknown version");
    CHECK(http_code(resp) == 404, "unknown API version path → 404");

    /* Custom endpoints see url (no query), method and query string. */
    CHECK(http_exchange("GET", "127.0.0.1", port, "/api/v1/custom?a=1&b=2", NULL, &resp),
          "GET custom with query");
    CHECK(http_code(resp) == 200, "custom → 200");
    CHECK(seen_req.get("url", "").asString() == "/api/v1/custom", "custom req url");
    CHECK(seen_req.get("method", "").asString() == "GET", "custom req method");
    CHECK(seen_req.get("query", "<absent>").asString() == "a=1&b=2", "custom req query");
    CHECK(seen_req.get("remote_addr", "").asString() == "127.0.0.1", "custom req remote_addr");
    CHECK(http_json(resp).get("echo", "").asString() == "ok", "custom out body");

    /* Declared body beyond what the server accepts → 413, not a truncated parse. */
    CHECK(http_raw(port,
                   "POST /api/v1/stream/add HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                   "Content-Type: application/json\r\nContent-Length: 1048576\r\n"
                   "Connection: close\r\n\r\n",
                   &resp),
          "oversized POST connects");
    CHECK(http_code(resp) == 413, "Content-Length 1 MiB → 413");

    CHECK(http_exchange("GET", "127.0.0.1", port, "/live", NULL, &resp), "server alive after 413");
    CHECK(http_code(resp) == 200, "/live 200 after 413");
    nvds_rest_server_stop(srv);
}

/*
 * Reload routes. Contract: includes/nvds_rest_server.h
 * (NvDsServerInferInfo / NvDsServerNvTrackerInfo / NvDsServerAnalyticsInfo,
 * infer_cb / nvTracker_cb / analytics_cb) and the DS 9.1 Apache parsers in
 * src/utils/nvds_rest_server/nvds_{infer,nvtracker,analytics}_parse.cpp:
 *   POST /api/v1/infer/set-interval
 *        {"stream": {"stream_id": "0", "interval": <0-32>}}
 *   POST /api/v1/nvtracker/config-path
 *        {"stream": {"stream_id": "0", "config_path": "<file>"}}
 *   POST /api/v1/analytics/reload-config
 *        {"stream": {"config_file_path": "<file>"}}
 * Same flow as the property routes: 400 "<NAME>_FAIL, ..." without a
 * callback call on a bad body, 501 when no callback is registered, else the
 * callback's err_info.code and log.
 */
struct ReloadHits {
    int infer, tracker, analytics;
    void *ctx;
    NvDsServerInferInfo infer_info;
    NvDsServerNvTrackerInfo tracker_info;
    NvDsServerAnalyticsInfo analytics_info;
    bool fail;
    bool quiet; /* leave the log empty: the server fills in the DS name */
};

static int reload_total(const ReloadHits &h)
{
    return h.infer + h.tracker + h.analytics;
}

static void reload_callbacks(NvDsServerCallbacks *cb, ReloadHits *h)
{
    cb->infer_cb = [h](NvDsServerInferInfo *info, void *ctx) {
        h->infer++;
        h->ctx = ctx;
        h->infer_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        if (!h->quiet)
            info->infer_log = h->fail ? "INFER_INTERVAL_UPDATE_FAIL, cb" : "INFER_OK_FROM_CB";
    };
    cb->nvTracker_cb = [h](NvDsServerNvTrackerInfo *info, void *ctx) {
        h->tracker++;
        h->ctx = ctx;
        h->tracker_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        if (!h->quiet)
            info->nvTracker_log =
                h->fail ? "NVTRACKER_CONFIG_UPDATE_FAIL, cb" : "TRACKER_OK_FROM_CB";
    };
    cb->analytics_cb = [h](NvDsServerAnalyticsInfo *info, void *ctx) {
        h->analytics++;
        h->ctx = ctx;
        h->analytics_info = *info;
        info->err_info.code = h->fail ? StatusInternalServerError : StatusOk;
        if (!h->quiet)
            info->analytics_log =
                h->fail ? "RELOAD_CONFIG_UPDATE_FAIL, cb" : "ANALYTICS_OK_FROM_CB";
    };
}

static Json::Value reload_expect(unsigned port, ReloadHits *h, const char *path, const char *body,
                                 int code, int calls)
{
    std::string resp;
    char msg[512];
    int before = reload_total(*h);

    snprintf(msg, sizeof(msg), "POST %s connects", path);
    CHECK(http_exchange("POST", "127.0.0.1", port, path, body, &resp), msg);
    snprintf(msg, sizeof(msg), "POST %s %s → HTTP %d (got %d)", path, body ? body : "(none)", code,
             http_code(resp));
    CHECK(http_code(resp) == code, msg);
    Json::Value j = http_json(resp);
    snprintf(msg, sizeof(msg), "POST %s → body.status HTTP/1.1 %d", path, code);
    CHECK(j.isObject() &&
              j.get("status", "").asString().find("HTTP/1.1 " + std::to_string(code)) == 0,
          msg);
    snprintf(msg, sizeof(msg), "POST %s → %d callback call(s) (got %d)", path, calls,
             reload_total(*h) - before);
    CHECK(reload_total(*h) - before == calls, msg);
    return j;
}

static bool reason_starts(const Json::Value &j, const char *prefix)
{
    return j.get("reason", "").asString().rfind(prefix, 0) == 0;
}

static void test_reload_routes_invoke_callbacks(void)
{
    static ReloadHits h;
    int ctx_token = 0x381;
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    Json::Value j;

    h = ReloadHits();
    reload_callbacks(&cb, &h);
    srv = start_loopback(&cb, &ctx_token, &port);
    CHECK(srv != NULL, "start with reload callbacks");
    if (!srv)
        return;

    j = reload_expect(port, &h, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"0\",\"interval\":2}}", 200, 1);
    CHECK(h.infer == 1, "infer_cb called for set-interval");
    CHECK(h.ctx == &ctx_token, "infer_cb receives custom_ctx");
    CHECK(h.infer_info.infer_flag == INFER_INTERVAL, "infer_flag INFER_INTERVAL");
    CHECK(h.infer_info.root_key == "stream", "infer root_key");
    CHECK(h.infer_info.stream_id == "0", "infer stream_id");
    CHECK(h.infer_info.interval == 2, "infer interval parsed");
    CHECK(h.infer_info.uri.find("/api/v1/infer/set-interval") != std::string::npos, "infer uri");
    CHECK(j.get("reason", "").asString() == "INFER_OK_FROM_CB", "infer reason is infer_log");

    /* DS range: Unsigned Integer 0 - 32 (both ends valid). */
    reload_expect(port, &h, "/api/v1/infer/set-interval",
                  "{\"stream\":{\"stream_id\":\"3\",\"interval\":32}}", 200, 1);
    CHECK(h.infer_info.interval == 32 && h.infer_info.stream_id == "3", "infer interval 32");
    reload_expect(port, &h, "/api/v1/infer/set-interval",
                  "{\"stream\":{\"stream_id\":\"0\",\"interval\":0}}", 200, 1);
    CHECK(h.infer_info.interval == 0, "infer interval 0");

    j = reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                      "{\"stream\":{\"stream_id\":\"1\","
                      "\"config_path\":\"/opt/cfg/config_tracker_IOU.yml\"}}",
                      200, 1);
    CHECK(h.tracker == 1, "nvTracker_cb called for config-path");
    CHECK(h.ctx == &ctx_token, "nvTracker_cb receives custom_ctx");
    CHECK(h.tracker_info.nvTracker_flag == NVTRACKER_CONFIG, "nvTracker_flag NVTRACKER_CONFIG");
    CHECK(h.tracker_info.root_key == "stream", "tracker root_key");
    CHECK(h.tracker_info.stream_id == "1", "tracker stream_id");
    CHECK(h.tracker_info.config_path == "/opt/cfg/config_tracker_IOU.yml",
          "tracker config_path parsed");
    CHECK(h.tracker_info.uri.find("/api/v1/nvtracker/config-path") != std::string::npos,
          "tracker uri");
    CHECK(j.get("reason", "").asString() == "TRACKER_OK_FROM_CB", "tracker reason");

    j = reload_expect(port, &h, "/api/v1/analytics/reload-config",
                      "{\"stream\":{\"config_file_path\":\"/opt/cfg/config_nvdsanalytics.txt\"}}",
                      200, 1);
    CHECK(h.analytics == 1, "analytics_cb called for reload-config");
    CHECK(h.ctx == &ctx_token, "analytics_cb receives custom_ctx");
    CHECK(h.analytics_info.analytics_flag == RELOAD_CONFIG, "analytics_flag RELOAD_CONFIG");
    CHECK(h.analytics_info.root_key == "stream", "analytics root_key");
    CHECK(h.analytics_info.config_file_path == "/opt/cfg/config_nvdsanalytics.txt",
          "analytics config_file_path parsed");
    CHECK(h.analytics_info.uri.find("/api/v1/analytics/reload-config") != std::string::npos,
          "analytics uri");
    CHECK(j.get("reason", "").asString() == "ANALYTICS_OK_FROM_CB", "analytics reason");
    /* The analytics parser does not need a stream_id (reload applies to the
     * element); one that is sent is passed through. */
    reload_expect(port, &h, "/api/v1/analytics/reload-config",
                  "{\"stream\":{\"stream_id\":\"2\",\"config_file_path\":\"/b.txt\"}}", 200, 1);
    CHECK(h.analytics_info.stream_id == "2", "analytics stream_id passed through");

    /* A callback that leaves the log empty gets the DS success name. */
    h.quiet = true;
    j = reload_expect(port, &h, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"0\",\"interval\":1}}", 200, 1);
    CHECK(j.get("reason", "").asString() == "INFER_INTERVAL_UPDATE_SUCCESS",
          "default infer reason");
    j = reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                      "{\"stream\":{\"stream_id\":\"0\",\"config_path\":\"/t.yml\"}}", 200, 1);
    CHECK(j.get("reason", "").asString() == "NVTRACKER_CONFIG_UPDATE_SUCCESS",
          "default tracker reason");
    j = reload_expect(port, &h, "/api/v1/analytics/reload-config",
                      "{\"stream\":{\"config_file_path\":\"/a.txt\"}}", 200, 1);
    CHECK(j.get("reason", "").asString() == "RELOAD_CONFIG_UPDATE_SUCCESS",
          "default analytics reason");
    h.quiet = false;

    /* Callback-reported failure propagates as status + reason. */
    h.fail = true;
    j = reload_expect(port, &h, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"9\",\"interval\":1}}", 500, 1);
    CHECK(j.get("reason", "").asString() == "INFER_INTERVAL_UPDATE_FAIL, cb", "infer cb failure");
    j = reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                      "{\"stream\":{\"stream_id\":\"9\",\"config_path\":\"/t.yml\"}}", 500, 1);
    CHECK(j.get("reason", "").asString() == "NVTRACKER_CONFIG_UPDATE_FAIL, cb",
          "tracker cb failure");
    j = reload_expect(port, &h, "/api/v1/analytics/reload-config",
                      "{\"stream\":{\"config_file_path\":\"/a.txt\"}}", 500, 1);
    CHECK(j.get("reason", "").asString() == "RELOAD_CONFIG_UPDATE_FAIL, cb",
          "analytics cb failure");
    h.fail = false;

    nvds_rest_server_stop(srv);
}

static void test_reload_validation(void)
{
    static ReloadHits h;
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;
    Json::Value j;

    h = ReloadHits();
    reload_callbacks(&cb, &h);
    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start for reload validation");
    if (!srv)
        return;

    /* infer: interval > 32, negative, wrong type; stream_id required. */
    j = reload_expect(port, &h, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"0\",\"interval\":33}}", 400, 0);
    CHECK(reason_starts(j, "INFER_INTERVAL_UPDATE_FAIL"),
          "interval 33 → INFER_INTERVAL_UPDATE_FAIL");
    CHECK(j.get("reason", "").asString().find("0 - 32") != std::string::npos,
          "interval 33 reason names the DS range 0 - 32");
    j = reload_expect(port, &h, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"0\",\"interval\":-1}}", 400, 0);
    CHECK(reason_starts(j, "INFER_INTERVAL_UPDATE_FAIL"), "interval -1 → FAIL");
    j = reload_expect(port, &h, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"0\",\"interval\":\"two\"}}", 400, 0);
    CHECK(reason_starts(j, "INFER_INTERVAL_UPDATE_FAIL"), "string interval → FAIL");
    j = reload_expect(port, &h, "/api/v1/infer/set-interval", "{\"stream\":{\"interval\":1}}", 400,
                      0);
    CHECK(reason_starts(j, "INFER_INTERVAL_UPDATE_FAIL"), "infer without stream_id → FAIL");

    /* nvtracker: config_path must be a non-empty string; stream_id required. */
    j = reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                      "{\"stream\":{\"stream_id\":\"0\"}}", 400, 0);
    CHECK(reason_starts(j, "NVTRACKER_CONFIG_UPDATE_FAIL"), "no config_path → FAIL");
    reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                  "{\"stream\":{\"stream_id\":\"0\",\"config_path\":\"\"}}", 400, 0);
    j = reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                      "{\"stream\":{\"stream_id\":\"0\",\"config_path\":[\"/a.yml\"]}}", 400, 0);
    CHECK(reason_starts(j, "NVTRACKER_CONFIG_UPDATE_FAIL"), "array config_path → FAIL");
    j = reload_expect(port, &h, "/api/v1/nvtracker/config-path",
                      "{\"stream\":{\"config_path\":\"/a.yml\"}}", 400, 0);
    CHECK(reason_starts(j, "NVTRACKER_CONFIG_UPDATE_FAIL"), "tracker without stream_id → FAIL");

    /* analytics: config_file_path must be a non-empty string. */
    j = reload_expect(port, &h, "/api/v1/analytics/reload-config", "{\"stream\":{}}", 400, 0);
    CHECK(reason_starts(j, "RELOAD_CONFIG_UPDATE_FAIL"), "no config_file_path → FAIL");
    reload_expect(port, &h, "/api/v1/analytics/reload-config",
                  "{\"stream\":{\"config_file_path\":\"\"}}", 400, 0);
    j = reload_expect(port, &h, "/api/v1/analytics/reload-config",
                      "{\"stream\":{\"config_file_path\":{\"a\":1}}}", 400, 0);
    CHECK(reason_starts(j, "RELOAD_CONFIG_UPDATE_FAIL"), "object config_file_path → FAIL");

    /* Malformed / wrongly shaped bodies. */
    reload_expect(port, &h, "/api/v1/infer/set-interval", "{nope", 400, 0);
    reload_expect(port, &h, "/api/v1/nvtracker/config-path", "[1]", 400, 0);
    reload_expect(port, &h, "/api/v1/analytics/reload-config", "{\"stream\":\"x\"}", 400, 0);
    reload_expect(port, &h, "/api/v1/analytics/reload-config", NULL, 400, 0);

    /* POST only. */
    const char *paths[] = {"/api/v1/infer/set-interval", "/api/v1/nvtracker/config-path",
                           "/api/v1/analytics/reload-config"};
    for (const char *p : paths) {
        CHECK(http_exchange("GET", "127.0.0.1", port, p, NULL, &resp), "GET reload route");
        CHECK(http_code(resp) == 405, "GET reload route → 405");
    }
    CHECK(reload_total(h) == 0, "no invalid reload request reached a callback");
    nvds_rest_server_stop(srv);
}

static void test_reload_without_callback(void)
{
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;
    Json::Value j;

    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start without reload callbacks");
    if (!srv)
        return;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/infer/set-interval",
                        "{\"stream\":{\"stream_id\":\"0\",\"interval\":1}}", &resp),
          "POST infer no cb");
    CHECK(http_code(resp) == 501, "valid infer request, no infer_cb → 501");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/nvtracker/config-path",
                        "{\"stream\":{\"stream_id\":\"0\",\"config_path\":\"/t.yml\"}}", &resp),
          "POST tracker no cb");
    CHECK(http_code(resp) == 501, "valid tracker request, no nvTracker_cb → 501");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/analytics/reload-config",
                        "{\"stream\":{\"config_file_path\":\"/a.txt\"}}", &resp),
          "POST analytics no cb");
    CHECK(http_code(resp) == 501, "valid analytics request, no analytics_cb → 501");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/infer/set-interval",
                        "{\"stream\":{\"stream_id\":\"0\",\"interval\":99}}", &resp),
          "POST invalid infer no cb");
    CHECK(http_code(resp) == 400, "invalid infer request is 400 even without infer_cb");
    j = http_json(resp);
    CHECK(reason_starts(j, "INFER_INTERVAL_UPDATE_FAIL"), "invalid infer reason without cb");
    nvds_rest_server_stop(srv);
}

/* Last: on the base implementation a throwing callback terminates the process. */
static void test_callback_exception(void)
{
    NvDsServerCallbacks cb = {};
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;

    /* nvmultiurisrcbin's s_dec_api_impl does std::stoi(stream_id). */
    cb.dec_cb = [](NvDsServerDecInfo *info, void *ctx) {
        (void)ctx;
        (void)std::stoi(info->stream_id);
    };
    cb.stream_cb = [](NvDsServerStreamInfo *info, void *ctx) {
        (void)info;
        (void)ctx;
        throw std::runtime_error("stream boom");
    };
    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start for callback exception");
    if (!srv)
        return;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/dec/skip-frames",
                        "{\"stream\":{\"stream_id\":\"cam-a\",\"skip_frames\":1}}", &resp),
          "POST dec with throwing callback");
    CHECK(http_code(resp) == 500, "throwing dec_cb → 500");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/add", k_add_json, &resp),
          "POST add with throwing callback");
    CHECK(http_code(resp) == 500, "throwing stream_cb → 500");
    CHECK(http_exchange("GET", "127.0.0.1", port, "/live", NULL, &resp),
          "server alive after callback exceptions");
    CHECK(http_code(resp) == 200, "/live 200 after callback exceptions");
    nvds_rest_server_stop(srv);
}

static bool raw_http_exchange(const char *host, unsigned port, const std::string &raw,
                              std::string *resp)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    struct timeval tv = {3, 0};
    char buf[8192];
    ssize_t n;

    if (fd < 0)
        return false;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return false;
    }
    if (!raw.empty())
        (void)send(fd, raw.data(), raw.size(), 0);
    shutdown(fd, SHUT_WR);
    resp->clear();
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
        resp->append(buf, (size_t)n);
    close(fd);
    return !resp->empty();
}

static void test_config_and_http_edge_cases(void)
{
    NvDsServerCallbacks cb = {};
    NvDsServerConfig cfg;
    NvDsRestServer *srv;
    unsigned port = 0;
    std::string resp;

    /* Invalid IP and invalid/out-of-range ports fail start cleanly. */
    cfg.ip = "not.an.ip.address";
    cfg.port = "0";
    CHECK(nvds_rest_server_start(&cfg, &cb, NULL) == NULL, "invalid IP rejected");
    cfg.ip = "127.0.0.1";
    cfg.port = "70000";
    CHECK(nvds_rest_server_start(&cfg, &cb, NULL) == NULL, "port > 65535 rejected");
    cfg.port = "notaport";
    CHECK(nvds_rest_server_start(&cfg, &cb, NULL) == NULL, "non-numeric port rejected");

    /* 0.0.0.0 binds cleanly on an ephemeral port. */
    cfg.ip = "0.0.0.0";
    cfg.port = "0";
    srv = nvds_rest_server_start(&cfg, &cb, NULL);
    CHECK(srv != NULL, "0.0.0.0 ephemeral bind succeeds");
    if (srv)
        nvds_rest_server_stop(srv);

    /* Custom endpoint exercises all documented NvDsServerStatusCode mappings + exceptions. */
    NvDsServerStatusCode wanted_code = StatusAccepted;
    int throw_mode = 0;
    cb.custom_cb_endpt["/api/v1/test/status"] = [&](const Json::Value &req, const Json::Value &in,
                                                    Json::Value &out, void *conn,
                                                    void *ctx) -> NvDsServerStatusCode {
        (void)req;
        (void)in;
        (void)conn;
        (void)ctx;
        if (throw_mode == 1)
            throw std::runtime_error("custom std boom");
        if (throw_mode == 2)
            throw 42;
        out["reason"] = "status-check";
        return wanted_code;
    };

    /* Stream callback leaving stream_log empty tests default success/fail log filling. */
    int stream_mode = 0;
    NvDsServerStreamInfo last_stream{};
    cb.stream_cb = [&](NvDsServerStreamInfo *info, void *ctx) {
        (void)ctx;
        last_stream = *info;
        info->stream_log.clear();
        if (stream_mode == 1)
            info->status = STREAM_ADD_FAIL;
        else if (stream_mode == 2)
            info->status = STREAM_REMOVE_FAIL;
    };

    /* GET callback leaving get_request_log empty tests default log filling + throwing. */
    bool get_throw = false;
    cb.get_request_cb = [&](NvDsServerGetRequestInfo *info, void *ctx) {
        (void)ctx;
        if (get_throw)
            throw std::runtime_error("get boom");
        info->get_request_log.clear();
    };

    cb.roi_cb = [](NvDsServerRoiInfo *info, void *ctx) {
        (void)info;
        (void)ctx;
    };
    cb.enc_cb = [](NvDsServerEncInfo *info, void *ctx) {
        (void)info;
        (void)ctx;
    };
    cb.conv_cb = [](NvDsServerConvInfo *info, void *ctx) {
        (void)info;
        (void)ctx;
    };
    cb.inferserver_cb = [](NvDsServerInferServerInfo *info, void *ctx) {
        (void)info;
        (void)ctx;
    };

    srv = start_loopback(&cb, NULL, &port);
    CHECK(srv != NULL, "start for edge cases");
    if (!srv)
        return;

    /* Status code table coverage via custom endpoint. */
    static const struct {
        NvDsServerStatusCode sc;
        int http;
    } k_codes[] = {
        {StatusAccepted, 202},
        {StatusUnauthorized, 401},
        {StatusForbidden, 403},
        {StatusNotAcceptable, 406},
        {StatusProxyAuthenticationRequired, 407},
        {StatusRequestTimeout, 408},
        {StatusPreconditionFailed, 412},
        {StatusUriTooLong, 414},
        {StatusUnsupportedMediaType, 415},
    };
    for (size_t i = 0; i < sizeof(k_codes) / sizeof(k_codes[0]); i++) {
        wanted_code = k_codes[i].sc;
        CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/test/status", "{}", &resp),
              "custom status exchange");
        CHECK(http_code(resp) == k_codes[i].http, "custom status HTTP code matches");
    }
    /* Custom endpoint invalid JSON and both std::exception + non-std throw. */
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/test/status", "{bad", &resp) &&
              http_code(resp) == 400,
          "custom invalid JSON -> 400");
    throw_mode = 1;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/test/status", "{}", &resp) &&
              http_code(resp) == 500,
          "custom std::exception -> 500");
    throw_mode = 2;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/test/status", "{}", &resp) &&
              http_code(resp) == 500,
          "custom unknown exception -> 500");
    throw_mode = 0;

    /* Stream add/remove with event key, metadata, headers, missing change, type error, and logs. */
    const char *event_json =
        "{\"key\":\"sensor\",\"event\":{\"camera_id\":\"c1\",\"camera_url\":\"file:///a.mp4\","
        "\"metadata\":{\"resolution\":\"1920x1080\",\"codec\":\"h264\",\"framerate\":\"30\"}},"
        "\"headers\":{\"source\":\"test\",\"created_at\":\"now\"}}";
    stream_mode = 0;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/add", event_json, &resp) &&
              http_code(resp) == 200,
          "stream add via event/metadata/headers");
    CHECK(last_stream.value_change == "camera_add" && last_stream.metadata_codec == "h264" &&
              last_stream.headers_source == "test",
          "event metadata + headers + default change parsed");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/remove", event_json, &resp) &&
              http_code(resp) == 200,
          "stream remove default log");
    stream_mode = 1;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/add", event_json, &resp) &&
              http_code(resp) == 500,
          "STREAM_ADD_FAIL with StatusOk upgraded to 500");
    stream_mode = 2;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/remove", event_json, &resp) &&
              http_code(resp) == 500,
          "STREAM_REMOVE_FAIL with StatusOk upgraded to 500");
    stream_mode = 0;
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/add", "{}", &resp) &&
              http_code(resp) == 400,
          "stream add missing value/event -> 400");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/add", "{\"key\":[\"bad\"]}",
                        &resp) &&
              http_code(resp) == 400,
          "stream add JSON type error -> 400");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/stream/add", "{bad", &resp) &&
              http_code(resp) == 400,
          "stream add invalid JSON -> 400");

    /* Wrong HTTP methods and unimplemented embedding routes. */
    CHECK(http_exchange("POST", "127.0.0.1", port, "/version", "{}", &resp) &&
              http_code(resp) == 405,
          "POST /version -> 405");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/live", "{}", &resp) && http_code(resp) == 405,
          "POST /live -> 405");
    CHECK(
        http_exchange("POST", "127.0.0.1", port, "/api/v1/generate_text_embeddings", "{}", &resp) &&
            http_code(resp) == 501,
        "POST generate_text_embeddings -> 501");

    /* GET callback default log filling for stream-info, live, ready, startup + throw. */
    CHECK(http_exchange("GET", "127.0.0.1", port, "/api/v1/stream/get-stream-info", NULL, &resp) &&
              http_code(resp) == 200,
          "GET stream-info default log");
    CHECK(http_exchange("GET", "127.0.0.1", port, "/live", NULL, &resp) && http_code(resp) == 200,
          "GET /live default log");
    CHECK(http_exchange("GET", "127.0.0.1", port, "/ready", NULL, &resp) && http_code(resp) == 200,
          "GET /ready default log");
    CHECK(http_exchange("GET", "127.0.0.1", port, "/startup", NULL, &resp) &&
              http_code(resp) == 200,
          "GET /startup default log");
    get_throw = true;
    CHECK(http_exchange("GET", "127.0.0.1", port, "/live", NULL, &resp) && http_code(resp) == 500,
          "throwing get_request_cb -> 500");
    get_throw = false;

    /* Property validation edge cases: ROI non-object entry, iframeinterval > 256, empty dest_crop,
     * inferserver interval > INT_MAX. */
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/roi/update",
                        "{\"stream\":{\"stream_id\":\"0\",\"roi_count\":1,\"roi\":[123]}}",
                        &resp) &&
              http_code(resp) == 400,
          "ROI non-object entry -> 400");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/enc/iframe-interval",
                        "{\"stream\":{\"stream_id\":\"0\",\"iframeinterval\":300}}", &resp) &&
              http_code(resp) == 400,
          "enc iframeinterval > 256 -> 400");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/conv/destcrop",
                        "{\"stream\":{\"stream_id\":\"0\",\"dest_crop\":\"\"}}", &resp) &&
              http_code(resp) == 400,
          "conv empty dest_crop -> 400");
    CHECK(http_exchange("POST", "127.0.0.1", port, "/api/v1/inferserver/set-interval",
                        "{\"stream\":{\"stream_id\":\"0\",\"interval\":3000000000}}", &resp) &&
              http_code(resp) == 400,
          "inferserver interval > INT_MAX -> 400");

    /* Malformed raw HTTP framing -> 400; truncated body clamped safely. */
    CHECK(raw_http_exchange("127.0.0.1", port, "GARBAGE", &resp) && http_code(resp) == 400,
          "missing CRLFCRLF -> 400");
    CHECK(raw_http_exchange("127.0.0.1", port, "NOSPACE\r\n\r\n", &resp) && http_code(resp) == 400,
          "request line without space -> 400");
    CHECK(raw_http_exchange("127.0.0.1", port,
                            "POST /api/v1/stream/add HTTP/1.1\r\nContent-Length: 50\r\n\r\n{",
                            &resp) &&
              http_code(resp) == 400,
          "truncated Content-Length body -> 400");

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
    test_prop_routes_invoke_callbacks();
    test_prop_validation();
    test_prop_without_callback();
    test_version_404_query_413();
    test_reload_routes_invoke_callbacks();
    test_reload_validation();
    test_reload_without_callback();
    test_callback_exception();
    test_config_and_http_edge_cases();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvds_rest_server contract tests ok\n");
    return 0;
}
