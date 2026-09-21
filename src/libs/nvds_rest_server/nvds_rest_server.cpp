/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * POSIX HTTP/1.1 + jsoncpp implementation of frozen includes/nvds_rest_server.h.
 * No civetweb, CUDA, or OTel/Prometheus (#204).
 */
#include "nvds_rest_server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

#define REST_BUFSZ 65536

class NvDsRestServer {
  public:
    int listen_fd = -1;
    uint16_t port = 0;
    std::atomic<int> stop{0};
    std::thread thread;
    NvDsServerCallbacks cbs;
    void *ctx = nullptr;
};

struct RestReply {
    int code;
    const char *phrase;
    Json::Value body;
};

static std::pair<int, const char *> http_from_code(NvDsServerStatusCode code)
{
    switch ((int)code) {
        case StatusOk:
            return {200, "OK"};
        case StatusAccepted:
            return {202, "Accepted"};
        case StatusBadRequest:
            return {400, "Bad Request"};
        case StatusUnauthorized:
            return {401, "Unauthorized"};
        case StatusForbidden:
            return {403, "Forbidden"};
        case StatusMethodNotAllowed:
            return {405, "Method Not Allowed"};
        case StatusNotAcceptable:
            return {406, "Not Acceptable"};
        case StatusProxyAuthenticationRequired:
            return {407, "Proxy Authentication Required"};
        case StatusRequestTimeout:
            return {408, "Request Timeout"};
        case StatusPreconditionFailed:
            return {412, "Precondition Failed"};
        case StatusPayloadTooLarge:
            return {413, "Payload Too Large"};
        case StatusUriTooLong:
            return {414, "URI Too Long"};
        case StatusUnsupportedMediaType:
            return {415, "Unsupported Media Type"};
        case StatusInternalServerError:
            return {500, "Internal Server Error"};
        case StatusNotImplemented:
        default:
            return {501, "Not Implemented"};
    }
}

static RestReply reply_code(NvDsServerStatusCode code, const std::string &reason)
{
    auto hp = http_from_code(code);
    RestReply r;
    r.code = hp.first;
    r.phrase = hp.second;
    r.body["status"] = std::string("HTTP/1.1 ") + std::to_string(hp.first) + " " + hp.second;
    r.body["reason"] = reason;
    return r;
}

static std::string json_dump(const Json::Value &v)
{
    Json::StreamWriterBuilder b;
    b["indentation"] = "";
    return Json::writeString(b, v);
}

static bool json_parse(const std::string &in, Json::Value *out, std::string *err)
{
    Json::CharReaderBuilder b;
    std::unique_ptr<Json::CharReader> reader(b.newCharReader());
    return reader->parse(in.data(), in.data() + in.size(), out, err);
}

bool iequals(const std::string &a, const std::string &b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char c1, char c2) {
        return std::tolower(static_cast<unsigned char>(c1)) ==
               std::tolower(static_cast<unsigned char>(c2));
    });
}

static in_addr_t parse_ip(const std::string &ip, bool *ok)
{
    struct in_addr addr;

    *ok = true;
    if (ip.empty() || ip == "localhost")
        return htonl(INADDR_LOOPBACK);
    if (ip == "0.0.0.0")
        return htonl(INADDR_ANY);
    if (inet_pton(AF_INET, ip.c_str(), &addr) == 1)
        return addr.s_addr;
    *ok = false;
    return htonl(INADDR_LOOPBACK);
}

static int parse_port(const std::string &port, bool *ok)
{
    *ok = true;
    if (port.empty() || port == "0")
        return 0;
    try {
        int p = std::stoi(port);
        if (p < 0 || p > 65535) {
            *ok = false;
            return -1;
        }
        return p;
    }
    catch (...) {
        *ok = false;
        return -1;
    }
}

static char *find_hdr_end(char *buf, size_t n)
{
    size_t i;

    for (i = 0; i + 3 < n; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n')
            return buf + i;
    }
    return NULL;
}

static int parse_content_length(const char *hdr)
{
    const char *p = hdr;

    while (p && *p) {
        if (strncasecmp(p, "Content-Length:", 15) == 0) {
            p += 15;
            while (*p == ' ' || *p == '\t')
                p++;
            return atoi(p);
        }
        p = strchr(p, '\n');
        if (!p)
            break;
        p++;
    }
    return -1;
}

static void http_write(int fd, const RestReply &r)
{
    std::string body = json_dump(r.body);
    std::ostringstream os;
    os << "HTTP/1.1 " << r.code << " " << r.phrase << "\r\n"
       << "Content-Type: application/json\r\n"
       << "Content-Length: " << body.size() << "\r\n"
       << "Access-Control-Allow-Origin: *\r\n"
       << "Connection: close\r\n\r\n"
       << body;
    std::string out = os.str();
    (void)send(fd, out.data(), out.size(), 0);
}

static bool parse_stream(const Json::Value &in, const std::string &uri, bool is_add,
                         NvDsServerStreamInfo *info)
{
    Json::Value val;

    info->uri = uri;
    if (uri.find("/api/v1/") == std::string::npos) {
        info->status = is_add ? STREAM_ADD_FAIL : STREAM_REMOVE_FAIL;
        info->stream_log = "Unsupported REST API version";
        info->err_info.code = StatusBadRequest;
        return false;
    }
    try {
        info->key = in.get("key", EMPTY_STRING).asString();
        if (in.isMember("value") && in["value"].isObject())
            val = in["value"];
        else if (in.isMember("event") && in["event"].isObject())
            val = in["event"];
        else
            val = Json::objectValue;
        info->value_camera_id = val.get("camera_id", EMPTY_STRING).asString();
        info->value_camera_name = val.get("camera_name", EMPTY_STRING).asString();
        info->value_camera_url = val.get("camera_url", EMPTY_STRING).asString();
        info->value_change = val.get("change", EMPTY_STRING).asString();
        info->value_creation_time = val.get("creation_time", EMPTY_STRING).asString();
        if (val.isMember("metadata") && val["metadata"].isObject()) {
            const Json::Value &md = val["metadata"];
            info->metadata_resolution = md.get("resolution", EMPTY_STRING).asString();
            info->metadata_codec = md.get("codec", EMPTY_STRING).asString();
            info->metadata_framerate = md.get("framerate", EMPTY_STRING).asString();
        }
        if (in.isMember("headers") && in["headers"].isObject()) {
            info->headers_source = in["headers"].get("source", EMPTY_STRING).asString();
            info->headers_created_at = in["headers"].get("created_at", EMPTY_STRING).asString();
        }
    }
    catch (const std::exception &e) {
        info->status = is_add ? STREAM_ADD_FAIL : STREAM_REMOVE_FAIL;
        info->stream_log = std::string("STREAM ADD/REMOVE_FAIL, error: ") + e.what();
        info->err_info.code = StatusBadRequest;
        return false;
    }
    if (info->value_change.empty())
        info->value_change = is_add ? "camera_add" : "camera_remove";
    if (info->value_camera_url.empty()) {
        info->status = is_add ? STREAM_ADD_FAIL : STREAM_REMOVE_FAIL;
        info->stream_log =
            is_add ? "STREAM_ADD_FAIL, Source url empty" : "STREAM_REMOVE_FAIL, Source url empty";
        info->err_info.code = StatusBadRequest;
        return false;
    }
    if (info->value_camera_id.empty()) {
        info->status = is_add ? STREAM_ADD_FAIL : STREAM_REMOVE_FAIL;
        info->stream_log =
            is_add ? "STREAM_ADD_FAIL, Source id empty" : "STREAM_REMOVE_FAIL, Source id empty";
        info->err_info.code = StatusBadRequest;
        return false;
    }
    return true;
}

static RestReply handle_stream(NvDsRestServer *srv, const std::string &path, const Json::Value &in,
                               bool is_add)
{
    NvDsServerStreamInfo info{};

    if (!parse_stream(in, path, is_add, &info))
        return reply_code(info.err_info.code, info.stream_log);
    if (srv->cbs.stream_cb)
        srv->cbs.stream_cb(&info, srv->ctx);
    if (info.stream_log.empty()) {
        if (info.status == STREAM_ADD_FAIL)
            info.stream_log = "STREAM_ADD_FAIL";
        else if (info.status == STREAM_REMOVE_FAIL)
            info.stream_log = "STREAM_REMOVE_FAIL";
        else if (is_add) {
            info.status = STREAM_ADD_SUCCESS;
            info.stream_log = "STREAM_ADD_SUCCESS";
        }
        else {
            info.status = STREAM_REMOVE_SUCCESS;
            info.stream_log = "STREAM_REMOVE_SUCCESS";
        }
    }
    if (info.err_info.code == StatusOk &&
        (info.status == STREAM_ADD_FAIL || info.status == STREAM_REMOVE_FAIL))
        info.err_info.code = StatusInternalServerError;
    return reply_code(info.err_info.code, info.stream_log);
}

static RestReply handle_get(NvDsRestServer *srv, const std::string &path)
{
    NvDsServerGetRequestInfo info{};
    const char *payload_key = NULL;

    info.uri = path;
    info.err_info.code = StatusOk;
    if (path.find("get-stream-info") != std::string::npos) {
        info.get_request_flag = GET_LIVE_STREAM_INFO;
        payload_key = "stream-info";
        info.status = GET_LIVE_STREAM_INFO_SUCCESS;
        info.get_request_log = "GET_LIVE_STREAM_INFO_SUCCESS";
    }
    else if (path.find("get-dsready-state") != std::string::npos) {
        info.get_request_flag = GET_READY_INFO;
        payload_key = "health-info";
        info.status = GET_READY_INFO_SUCCESS;
        info.get_request_log = "GET_READY_INFO_SUCCESS";
        info.stream_info["ds-ready"] = "YES";
    }
    else if (path.find("live") != std::string::npos) {
        info.get_request_flag = GET_LIVE_INFO;
        payload_key = "live-info";
        info.status = GET_LIVE_INFO_SUCCESS;
        info.get_request_log = "GET_LIVE_INFO_SUCCESS";
        info.stream_info["ds-liveness"] = "YES";
    }
    else if (path.find("ready") != std::string::npos) {
        info.get_request_flag = GET_READY_INFO;
        payload_key = "ready-info";
        info.status = GET_READY_INFO_SUCCESS;
        info.get_request_log = "GET_READY_INFO_SUCCESS";
        info.stream_info["ds-ready"] = "YES";
    }
    else if (path.find("startup") != std::string::npos) {
        info.get_request_flag = GET_STARTUP_INFO;
        payload_key = "startup-info";
        info.status = GET_STARTUP_INFO_SUCCESS;
        info.get_request_log = "GET_STARTUP_INFO_SUCCESS";
        info.stream_info["ds-startup"] = "YES";
    }
    else if (path.find("metrics") != std::string::npos) {
        info.get_request_flag = GET_METRICS_INFO;
        payload_key = "metrics-info";
        info.status = GET_METRICS_INFO_FAIL;
        info.get_request_log = "not implemented";
        info.err_info.code = StatusNotImplemented;
    }
    else if (path.find("metadata") != std::string::npos) {
        info.get_request_flag = GET_METADATA_INFO;
        payload_key = "metadata-info";
        info.status = GET_METADATA_INFO_FAIL;
        info.get_request_log = "not implemented";
        info.err_info.code = StatusNotImplemented;
    }
    else {
        return reply_code(StatusNotImplemented, "not implemented");
    }

    if (srv->cbs.get_request_cb) {
        info.stream_info = Json::Value(Json::objectValue);
        info.get_request_log.clear();
        info.err_info.code = StatusOk;
        srv->cbs.get_request_cb(&info, srv->ctx);
        if (info.get_request_log.empty()) {
            switch (info.get_request_flag) {
                case GET_LIVE_STREAM_INFO:
                    info.get_request_log = "GET_LIVE_STREAM_INFO_SUCCESS";
                    break;
                case GET_LIVE_INFO:
                    info.get_request_log = "GET_LIVE_INFO_SUCCESS";
                    break;
                case GET_READY_INFO:
                    info.get_request_log = "GET_READY_INFO_SUCCESS";
                    break;
                case GET_STARTUP_INFO:
                    info.get_request_log = "GET_STARTUP_INFO_SUCCESS";
                    break;
                default:
                    break;
            }
        }
    }
    else if (info.err_info.code == StatusNotImplemented) {
        return reply_code(StatusNotImplemented, info.get_request_log);
    }

    RestReply r = reply_code(info.err_info.code, info.get_request_log);
    if (payload_key)
        r.body[payload_key] = info.stream_info;
    return r;
}

static RestReply dispatch(NvDsRestServer *srv, const std::string &method, const std::string &path,
                          const std::string &body)
{
    auto custom = srv->cbs.custom_cb_endpt.find(path);
    if (custom != srv->cbs.custom_cb_endpt.end() && custom->second) {
        Json::Value req;
        Json::Value in;
        Json::Value out;
        std::string err;
        req["url"] = path;
        req["method"] = method;
        if (!body.empty() && !json_parse(body, &in, &err))
            return reply_code(StatusBadRequest, "invalid JSON");
        NvDsServerStatusCode sc = custom->second(req, in, out, nullptr, srv->ctx);
        RestReply r = reply_code(sc, out.get("reason", "").asString());
        if (out.isObject()) {
            for (const auto &k : out.getMemberNames())
                r.body[k] = out[k];
        }
        return r;
    }

    if (path == "/api/v1/stream/add" || path == "/api/v1/stream/remove") {
        if (!iequals(method, "POST"))
            return reply_code(StatusMethodNotAllowed, "POST required");
        Json::Value in;
        std::string err;
        if (body.empty() || !json_parse(body, &in, &err) || !in.isObject())
            return reply_code(StatusBadRequest, "invalid JSON");
        return handle_stream(srv, path, in, path.find("/add") != std::string::npos);
    }

    if (path == "/live" || path == "/ready" || path == "/startup" || path == "/api/v1/live" ||
        path == "/api/v1/ready" || path == "/api/v1/startup" ||
        path == "/api/v1/stream/get-stream-info" || path == "/api/v1/health/get-dsready-state" ||
        path == "/api/v1/metrics" || path == "/api/v1/metadata") {
        if (!iequals(method, "GET"))
            return reply_code(StatusMethodNotAllowed, "GET required");
        return handle_get(srv, path);
    }

    static const char *k_other_post[] = {
        "/api/v1/roi/update",
        "/api/v1/dec/drop-frame-interval",
        "/api/v1/dec/skip-frames",
        "/api/v1/dec/low-latency-mode",
        "/api/v1/enc/bitrate",
        "/api/v1/enc/force-idr",
        "/api/v1/enc/force-intra",
        "/api/v1/enc/iframe-interval",
        "/api/v1/infer/set-interval",
        "/api/v1/inferserver/set-interval",
        "/api/v1/nvtracker/config-path",
        "/api/v1/conv/srccrop",
        "/api/v1/conv/destcrop",
        "/api/v1/conv/interpolation-method",
        "/api/v1/conv/flip-method",
        "/api/v1/mux/batched-push-timeout",
        "/api/v1/mux/max-latency",
        "/api/v1/osd/process-mode",
        "/api/v1/app/quit",
        "/api/v1/analytics/reload-config",
        "/api/v1/generate_text_embeddings",
        "/api/v1/generate_image_embeddings",
    };
    for (const char *p : k_other_post) {
        if (path == p) {
            if (!iequals(method, "POST"))
                return reply_code(StatusMethodNotAllowed, "POST required");
            return reply_code(StatusNotImplemented, "not implemented");
        }
    }
    return reply_code(StatusBadRequest, "unsupported REST path");
}

static void handle_conn(NvDsRestServer *srv, int fd)
{
    char buf[REST_BUFSZ];
    ssize_t n, have = 0;
    char *hdr_end, *body, *method, *path, *sp, *line_end;
    int clen, need;
    RestReply reply;

    memset(buf, 0, sizeof(buf));
    while (have < REST_BUFSZ - 1) {
        n = recv(fd, buf + have, (size_t)(REST_BUFSZ - 1 - have), 0);
        if (n <= 0)
            break;
        have += n;
        if (find_hdr_end(buf, (size_t)have))
            break;
    }
    hdr_end = find_hdr_end(buf, (size_t)have);
    if (!hdr_end) {
        http_write(fd, reply_code(StatusBadRequest, "malformed HTTP"));
        return;
    }
    body = hdr_end + 4;
    clen = parse_content_length(buf);
    need = (int)(body - buf) + (clen > 0 ? clen : 0);
    while (clen > 0 && have < need && have < REST_BUFSZ - 1) {
        n = recv(fd, buf + have, (size_t)(REST_BUFSZ - 1 - have), 0);
        if (n <= 0)
            break;
        have += n;
    }
    buf[have] = '\0';
    line_end = strstr(buf, "\r\n");
    if (!line_end) {
        http_write(fd, reply_code(StatusBadRequest, "malformed HTTP"));
        return;
    }
    *line_end = '\0';
    method = buf;
    sp = strchr(method, ' ');
    if (!sp) {
        http_write(fd, reply_code(StatusBadRequest, "malformed HTTP"));
        return;
    }
    *sp = '\0';
    path = sp + 1;
    sp = strchr(path, ' ');
    if (sp)
        *sp = '\0';
    sp = strchr(path, '?');
    if (sp)
        *sp = '\0';

    std::string body_str;
    if (clen > 0) {
        size_t blen = (size_t)clen;
        size_t have_body = (size_t)have - (size_t)(body - buf);
        if (have_body < blen)
            blen = have_body;
        body_str.assign(body, blen);
    }
    reply = dispatch(srv, method, path, body_str);
    http_write(fd, reply);
}

static void rest_thread(NvDsRestServer *srv)
{
    while (!srv->stop.load()) {
        struct pollfd pfd;
        int pr;
        int cfd;

        if (srv->listen_fd < 0)
            break;
        memset(&pfd, 0, sizeof(pfd));
        pfd.fd = srv->listen_fd;
        pfd.events = POLLIN;
        pr = poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN))
            continue;
        cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0)
            continue;
        handle_conn(srv, cfd);
        close(cfd);
    }
}

NvDsRestServer *nvds_rest_server_start(NvDsServerConfig *server_config,
                                       NvDsServerCallbacks *server_cb, void *custom_ctx)
{
    NvDsRestServer *srv;
    struct sockaddr_in addr;
    socklen_t alen;
    int on = 1;
    bool ip_ok = false, port_ok = false;
    in_addr_t ip;
    int port;

    if (!server_config || !server_cb)
        return NULL;
    ip = parse_ip(server_config->ip, &ip_ok);
    port = parse_port(server_config->port, &port_ok);
    if (!ip_ok || !port_ok)
        return NULL;

    srv = new NvDsRestServer();
    srv->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (srv->listen_fd < 0) {
        delete srv;
        return NULL;
    }
    setsockopt(srv->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = ip;
    if (bind(srv->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(srv->listen_fd, 16) < 0) {
        close(srv->listen_fd);
        delete srv;
        return NULL;
    }
    alen = sizeof(addr);
    if (getsockname(srv->listen_fd, (struct sockaddr *)&addr, &alen) == 0)
        srv->port = ntohs(addr.sin_port);
    else
        srv->port = (uint16_t)port;
    server_config->port = std::to_string(srv->port);
    srv->cbs = *server_cb;
    srv->ctx = custom_ctx;
    srv->thread = std::thread(rest_thread, srv);
    return srv;
}

void nvds_rest_server_stop(NvDsRestServer *ctx)
{
    if (!ctx)
        return;
    ctx->stop.store(1);
    if (ctx->listen_fd >= 0) {
        shutdown(ctx->listen_fd, SHUT_RDWR);
        close(ctx->listen_fd);
        ctx->listen_fd = -1;
    }
    if (ctx->thread.joinable())
        ctx->thread.join();
    delete ctx;
}
