/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * POSIX HTTP/1.1 + jsoncpp implementation of frozen includes/nvds_rest_server.h.
 * No civetweb or CUDA. GET /api/v1/metrics reconfigures libnvds_otel
 * from X-Refresh-Period / X-OTLP-URL and fills metrics-info from the shared
 * fps and frame-latency tables, plus nvmultiurisrcbin sensor rows when the
 * server ctx is that element. Other routes stay as they were; /api/v1/metadata
 * is still 501.
 *
 * Property routes and the reload routes follow the DS 9.1 /api/v1 request shape
 * {"<key>": {"stream_id": "<id>", "<property>": <value>}} and value ranges;
 * the HTTP status line always equals the JSON "status" field.
 */
#include "nvds_rest_server.h"

#include "nvds_otel.h"
#include "nvds_rest_metrics.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/gst.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#define REST_BUFSZ 65536
#define REST_VERSION "DeepStream-SDK 9.1 - REST API Version v1"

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

static RestReply reply_http(int code, const char *phrase, const std::string &reason)
{
    RestReply r;
    r.code = code;
    r.phrase = phrase;
    r.body["status"] = std::string("HTTP/1.1 ") + std::to_string(code) + " " + phrase;
    r.body["reason"] = reason;
    return r;
}

static RestReply reply_code(NvDsServerStatusCode code, const std::string &reason)
{
    auto hp = http_from_code(code);
    return reply_http(hp.first, hp.second, reason);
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

static long long parse_content_length(const char *hdr)
{
    const char *p = hdr;

    while (p && *p) {
        if (strncasecmp(p, "Content-Length:", 15) == 0) {
            p += 15;
            while (*p == ' ' || *p == '\t')
                p++;
            return strtoll(p, NULL, 10);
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

/* Run an application callback on the server thread. A throwing callback
 * (e.g. std::stoi on a non-numeric stream_id) must not terminate the process. */
static bool call_guarded(const std::function<void()> &fn, std::string *what)
{
    try {
        fn();
        return true;
    }
    catch (const std::exception &e) {
        *what = e.what();
    }
    catch (...) {
        *what = "unknown exception";
    }
    return false;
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
    if (srv->cbs.stream_cb) {
        std::string what;
        if (!call_guarded([&] { srv->cbs.stream_cb(&info, srv->ctx); }, &what))
            return reply_code(StatusInternalServerError,
                              std::string(is_add ? "STREAM_ADD_FAIL" : "STREAM_REMOVE_FAIL") +
                                  ", error: " + what);
    }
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

/* Matches GstNvMultiUriSourceInfo in multiurisrcbin/rest.h. Declared weak so
 * this library does not link the element; the symbol is present when the
 * element and the server share a process. */
typedef struct {
    guint source_id;
    gchar *sensor_id;
    gchar *sensor_name;
    gchar *uri;
} MsRestSourceInfo;

extern "C" {
GList *gst_nv_multi_uri_src_bin_rest_sources(GstElement *bin) __attribute__((weak));
void gst_nv_multi_uri_source_info_free(gpointer info) __attribute__((weak));
}

static std::string header_get(const char *hdrs, const char *name)
{
    size_t nlen;

    if (!hdrs || !name)
        return {};
    nlen = strlen(name);
    while (*hdrs && *hdrs != '\r') {
        if (strncasecmp(hdrs, name, nlen) == 0 && hdrs[nlen] == ':') {
            const char *v = hdrs + nlen + 1;
            const char *end;
            while (*v == ' ' || *v == '\t')
                v++;
            end = v;
            while (*end && *end != '\r' && *end != '\n')
                end++;
            while (end > v && (end[-1] == ' ' || end[-1] == '\t'))
                end--;
            return std::string(v, end);
        }
        const char *nl = strchr(hdrs, '\n');
        if (!nl)
            break;
        hdrs = nl + 1;
    }
    return {};
}

static bool sensor_listed(GList *sensors, guint sid)
{
    for (GList *l = sensors; l; l = l->next) {
        auto *s = static_cast<MsRestSourceInfo *>(l->data);
        if (s && s->source_id == sid)
            return true;
    }
    return false;
}

static GList *sensor_sources(void *ctx)
{
    const char *tn;

    if (!ctx || !gst_nv_multi_uri_src_bin_rest_sources || !gst_nv_multi_uri_source_info_free)
        return nullptr;
    if (!GST_IS_ELEMENT(ctx))
        return nullptr;
    tn = G_OBJECT_TYPE_NAME(ctx);
    if (!tn || strcmp(tn, "GstNvMultiUriSrcBin") != 0)
        return nullptr;
    return gst_nv_multi_uri_src_bin_rest_sources(GST_ELEMENT(ctx));
}

/* Shared fps + frame latency, with sensor id/name from the multiurisrcbin
 * source list when ctx is that element. Without the list, sensor_name is the
 * fps row's source_name. Streams absent from a present sensor list are dropped
 * (DS skips sources the creator no longer reports). */
static Json::Value metrics_from_shared(void *ctx)
{
    guint fps_count = 0, lat_count = 0;
    NvDsMetricsFpsData *fps = nvds_get_shared_fps_data(&fps_count);
    NvDsMetricsFrameLatency *lat = nvds_get_shared_frame_latency_data(&lat_count);
    GList *sensors = sensor_sources(ctx);
    struct Row {
        double fps = 0;
        double latency = 0;
        guint frame = 0;
        std::string sensor_name;
        std::string sensor_id;
    };
    std::map<guint, Row> rows;

    if (fps) {
        for (guint i = 0; i < fps_count; i++) {
            if (sensors && !sensor_listed(sensors, fps[i].source_id))
                continue;
            Row &r = rows[fps[i].source_id];
            r.fps = fps[i].fps_val;
            r.sensor_name = fps[i].source_name;
        }
    }
    if (lat) {
        for (guint i = 0; i < lat_count; i++) {
            if (sensors && !sensor_listed(sensors, lat[i].source_id))
                continue;
            Row &r = rows[lat[i].source_id];
            r.latency = lat[i].latency;
            r.frame = lat[i].frame_num;
        }
    }
    if (sensors) {
        for (GList *l = sensors; l; l = l->next) {
            auto *s = static_cast<MsRestSourceInfo *>(l->data);
            auto it = rows.find(s->source_id);
            if (it == rows.end())
                continue;
            if (s->sensor_name && s->sensor_name[0])
                it->second.sensor_name = s->sensor_name;
            if (s->sensor_id && s->sensor_id[0])
                it->second.sensor_id = s->sensor_id;
        }
        g_list_free_full(sensors, gst_nv_multi_uri_source_info_free);
    }
    g_free(fps);
    g_free(lat);

    Json::Value info(Json::objectValue);
    Json::Value stats(Json::arrayValue);
    for (const auto &kv : rows) {
        Json::Value m(Json::objectValue);
        m["source_id"] = static_cast<Json::UInt>(kv.first);
        m["sensor_name"] = kv.second.sensor_name;
        m["sensor_id"] = kv.second.sensor_id;
        m["fps"] = kv.second.fps;
        m["latency_ms"] = kv.second.latency;
        m["frame_number"] = static_cast<Json::UInt>(kv.second.frame);
        stats.append(m);
    }
    Json::Value sys(Json::objectValue);
    /* includes/nvds_stats.h pulls nvml.h; this server does not link NVML. */
    sys["gpu_util"] = 0.0;
    sys["GPU_gb"] = 0.0;
    sys["cpu_util"] = 0.0;
    sys["RAM_gb"] = 0.0;
    info["stream-count"] = static_cast<Json::UInt>(rows.size());
    info["stream-stats"] = stats;
    info["system-stats"] = sys;
    return info;
}

static NvDsOtel *metrics_otel()
{
    static std::mutex mu;
    static NvDsOtel *otel = nullptr;
    std::lock_guard<std::mutex> lock(mu);
    if (!otel) {
        NvDsOtelConfig cfg = {};
        cfg.bind_host = "127.0.0.1";
        cfg.bind_port = 0;
        cfg.export_interval_ms = 0;
        if (nvds_otel_start(&cfg, &otel) != 0)
            otel = nullptr;
    }
    return otel;
}

static void metrics_push_otel(NvDsOtel *otel, const Json::Value &info)
{
    const Json::Value &stats = info["stream-stats"];
    int n = 0;

    if (!otel || !stats.isArray())
        return;
    nvds_otel_mark_streams_stale(otel);
    for (Json::ArrayIndex i = 0; i < stats.size(); i++) {
        const Json::Value &m = stats[i];
        int sid = m.get("source_id", 0).asInt();
        std::string name = m.get("sensor_name", "").asString();
        std::string id = m.get("sensor_id", "").asString();
        nvds_otel_set_stream_fps(otel, sid, m.get("fps", 0.0).asDouble());
        nvds_otel_set_stream_latency_ms(otel, sid, m.get("latency_ms", 0.0).asDouble());
        nvds_otel_set_stream_frame_number(otel, sid, (int64_t)m.get("frame_number", 0).asInt64());
        nvds_otel_set_stream_sensor(otel, sid, name.c_str(), id.c_str());
        n++;
    }
    nvds_otel_set_stream_count(otel, n);
}

/* DS nvds_rest_server.cpp metrics branch: either header reconfigures the
 * exporter. X-Refresh-Period is milliseconds; -1 disables. An empty
 * X-OTLP-URL keeps the current target (default http://localhost:4318/v1/metrics
 * on first use). One export runs immediately so the new target is observable
 * without waiting out the interval. */
static void metrics_reconfigure(const std::string &refresh, const std::string &otlp,
                                const Json::Value &info)
{
    NvDsOtel *otel;
    int period;

    if (refresh.empty() && otlp.empty())
        return;
    otel = metrics_otel();
    if (!otel)
        return;
    period = refresh.empty() ? 5000 : atoi(refresh.c_str());
    if (nvds_otel_reconfigure(otel, period, otlp.empty() ? nullptr : otlp.c_str()) != 0)
        return;
    if (period < 0)
        return;
    metrics_push_otel(otel, info);
    (void)nvds_otel_export_otlp(otel);
}

static void metrics_apply(NvDsRestServer *srv, NvDsServerGetRequestInfo *info,
                          const std::string &refresh, const std::string &otlp)
{
    bool keep = info->status == GET_METRICS_INFO_SUCCESS && info->stream_info.isObject() &&
                info->stream_info.isMember("stream-stats");
    if (!keep) {
        info->stream_info = metrics_from_shared(srv ? srv->ctx : nullptr);
        info->status = GET_METRICS_INFO_SUCCESS;
        info->err_info.code = StatusOk;
        info->get_request_log = info->stream_info["stream-count"].asUInt()
                                    ? "GET_METRICS_INFO_SUCCESS"
                                    : "GET_METRICS_INFO_SUCCESS - No data available";
    }
    metrics_reconfigure(refresh, otlp, info->stream_info);
}

static RestReply handle_get(NvDsRestServer *srv, const std::string &path,
                            const std::string &refresh, const std::string &otlp_url)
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
        std::string what;
        if (!call_guarded([&] { srv->cbs.get_request_cb(&info, srv->ctx); }, &what))
            return reply_code(StatusInternalServerError, "GET request failed, error: " + what);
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
    else if (info.err_info.code == StatusNotImplemented &&
             info.get_request_flag != GET_METRICS_INFO) {
        return reply_code(StatusNotImplemented, info.get_request_log);
    }

    if (info.get_request_flag == GET_METRICS_INFO)
        metrics_apply(srv, &info, refresh, otlp_url);

    RestReply r = reply_code(info.err_info.code, info.get_request_log);
    if (payload_key)
        r.body[payload_key] = info.stream_info;
    return r;
}

/* ---- /api/v1 property routes (roi, dec, enc, conv, mux, osd, inferserver, app,
 *      infer / nvtracker / analytics reload) ---- */

/* DS iterates the top-level members and the last one wins; its value must be
 * an object holding stream_id and the property. */
static bool prop_root(const Json::Value &in, std::string *root_key, Json::Value *sub)
{
    if (!in.isObject() || in.empty())
        return false;
    *root_key = in.getMemberNames().back();
    *sub = in[*root_key];
    return sub->isObject();
}

/* Empty string when stream_id is present; DS callers std::stoi() it. */
static std::string need_stream_id(const Json::Value &sub, std::string *stream_id)
{
    *stream_id = sub.get("stream_id", EMPTY_STRING).asString();
    return stream_id->empty() ? "stream_id value not parsed correctly" : "";
}

/*
 * Shared flow: parse the body with `parse` (returns "" or a reason; jsoncpp
 * type errors throw and are reported), answer 400 on failure without calling
 * back, 501 without a callback, otherwise call `invoke` and answer with
 * err_info->code and *log.
 */
static RestReply run_prop_impl(bool has_cb, const std::function<void()> &invoke,
                               std::string *root_key, NvDsServerErrorInfo *err_info,
                               std::string *log, const std::string &body, const std::string &fail,
                               const std::string &success,
                               const std::function<std::string(const Json::Value &)> &parse)
{
    Json::Value in;
    Json::Value sub;
    std::string err;
    std::string why;

    if (body.empty() || !json_parse(body, &in, &err))
        why = "invalid JSON";
    else if (!prop_root(in, root_key, &sub))
        why = "expected {\"<key>\": {\"stream_id\": ..., <property>}}";
    else {
        try {
            why = parse(sub);
        }
        catch (const std::exception &e) {
            why = std::string("error: ") + e.what();
        }
    }
    if (!why.empty()) {
        err_info->code = StatusBadRequest;
        *log = fail + ", " + why;
        return reply_code(StatusBadRequest, *log);
    }
    if (!has_cb)
        return reply_code(StatusNotImplemented, fail + ", no handler registered");
    err_info->code = StatusOk;
    if (!call_guarded(invoke, &err))
        return reply_code(StatusInternalServerError, fail + ", error: " + err);
    if (log->empty())
        *log = err_info->code == StatusOk ? success : fail;
    return reply_code(err_info->code, *log);
}

template <typename Info, typename Cb, typename Parse>
static RestReply run_prop(NvDsRestServer *srv, const Cb &cb, Info *info, std::string *log,
                          const std::string &body, const std::string &fail,
                          const std::string &success, Parse parse)
{
    return run_prop_impl(
        static_cast<bool>(cb), [&] { cb(info, srv->ctx); }, &info->root_key, &info->err_info, log,
        body, fail, success, parse);
}

static bool ends_with(const std::string &s, const char *suffix)
{
    size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

static RestReply handle_roi(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerRoiInfo info{};

    info.uri = path;
    info.roi_flag = ROI_UPDATE;
    return run_prop(srv, srv->cbs.roi_cb, &info, &info.roi_log, body, "ROI_UPDATE_FAIL",
                    "ROI_UPDATE_SUCCESS", [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        info.roi_count = s.get("roi_count", 0).asUInt();
                        if (info.roi_count == 0)
                            return "roi id is 0";
                        const Json::Value &arr = s["roi"];
                        if (!arr.isArray() || arr.empty())
                            return "roi is empty";
                        for (const Json::Value &r : arr) {
                            RoiDimension d{};
                            if (!r.isObject())
                                return "roi entry is not an object";
                            g_strlcpy(d.roi_id, r.get("roi_id", EMPTY_STRING).asString().c_str(),
                                      sizeof(d.roi_id));
                            d.left = r.get("left", 0).asUInt();
                            d.top = r.get("top", 0).asUInt();
                            d.width = r.get("width", 0).asUInt();
                            d.height = r.get("height", 0).asUInt();
                            info.vect.push_back(d);
                        }
                        return "";
                    });
}

static RestReply handle_dec(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerDecInfo info{};
    const char *name;

    info.uri = path;
    if (ends_with(path, "/drop-frame-interval")) {
        info.dec_flag = DROP_FRAME_INTERVAL;
        name = "DROP_FRAME_INTERVAL_UPDATE";
    }
    else if (ends_with(path, "/skip-frames")) {
        info.dec_flag = SKIP_FRAMES;
        name = "SKIP_FRAMES_UPDATE";
    }
    else {
        info.dec_flag = LOW_LATENCY_MODE;
        name = "LOW_LATENCY_MODE_UPDATE";
    }
    return run_prop(srv, srv->cbs.dec_cb, &info, &info.dec_log, body, std::string(name) + "_FAIL",
                    std::string(name) + "_SUCCESS", [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        switch (info.dec_flag) {
                            case DROP_FRAME_INTERVAL:
                                info.drop_frame_interval = s.get("drop_frame_interval", 0).asUInt();
                                if (info.drop_frame_interval > 30)
                                    return "drop_frame_interval value not parsed correctly, "
                                           "Range: 0 - 30";
                                break;
                            case SKIP_FRAMES:
                                info.skip_frames = s.get("skip_frames", 0).asUInt();
                                if (info.skip_frames > 2)
                                    return "skip_frames value not parsed correctly, Range: 0-2";
                                break;
                            default:
                                info.low_latency_mode = s.get("low_latency_mode", false).asBool();
                                break;
                        }
                        return "";
                    });
}

static RestReply handle_enc(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerEncInfo info{};
    const char *name;

    info.uri = path;
    if (ends_with(path, "/bitrate")) {
        info.enc_flag = BITRATE;
        name = "BITRATE_UPDATE";
    }
    else if (ends_with(path, "/force-idr")) {
        info.enc_flag = FORCE_IDR;
        name = "FORCE_IDR_UPDATE";
    }
    else if (ends_with(path, "/force-intra")) {
        info.enc_flag = FORCE_INTRA;
        name = "FORCE_INTRA_UPDATE";
    }
    else {
        info.enc_flag = IFRAME_INTERVAL;
        name = "IFRAME_INTERVAL_UPDATE";
    }
    return run_prop(srv, srv->cbs.enc_cb, &info, &info.enc_log, body, std::string(name) + "_FAIL",
                    std::string(name) + "_SUCCESS", [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        switch (info.enc_flag) {
                            case BITRATE:
                                info.bitrate = s.get("bitrate", 0).asUInt();
                                break;
                            case FORCE_IDR:
                                info.force_idr = s.get("force_idr", false).asBool();
                                break;
                            case FORCE_INTRA:
                                info.force_intra = s.get("force_intra", false).asBool();
                                break;
                            default:
                                info.iframeinterval = s.get("iframeinterval", 0).asUInt();
                                if (info.iframeinterval > 256)
                                    return "iframeinterval value not parsed correctly, "
                                           "Range: 0 - 256";
                                break;
                        }
                        return "";
                    });
}

static RestReply handle_conv(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerConvInfo info{};
    const char *name;

    info.uri = path;
    if (ends_with(path, "/srccrop")) {
        info.conv_flag = SRC_CROP;
        name = "SRC_CROP_UPDATE";
    }
    else if (ends_with(path, "/destcrop")) {
        info.conv_flag = DEST_CROP;
        name = "DEST_CROP_UPDATE";
    }
    else if (ends_with(path, "/flip-method")) {
        info.conv_flag = FLIP_METHOD;
        name = "FLIP_METHOD_UPDATE";
    }
    else {
        info.conv_flag = INTERPOLATION_METHOD;
        name = "INTERPOLATION_METHOD_UPDATE";
    }
    return run_prop(
        srv, srv->cbs.conv_cb, &info, &info.conv_log, body, std::string(name) + "_FAIL",
        std::string(name) + "_SUCCESS", [&](const Json::Value &s) -> std::string {
            std::string why = need_stream_id(s, &info.stream_id);
            if (!why.empty())
                return why;
            switch (info.conv_flag) {
                case SRC_CROP:
                    info.src_crop = s.get("src_crop", EMPTY_STRING).asString();
                    if (info.src_crop.empty())
                        return "src_crop value not parsed correctly, e.g. 20:20:40:50";
                    break;
                case DEST_CROP:
                    info.dest_crop = s.get("dest_crop", EMPTY_STRING).asString();
                    if (info.dest_crop.empty())
                        return "dest_crop value not parsed correctly, e.g. 20:20:40:50";
                    break;
                case FLIP_METHOD:
                    info.flip_method = s.get("flip_method", 0).asUInt();
                    if (info.flip_method > 7)
                        return "flip_method value not parsed correctly, Enum value range 0-7";
                    break;
                default:
                    info.interpolation_method = s.get("interpolation_method", 0).asUInt();
                    if (info.interpolation_method > 6)
                        return "interpolation_method value not parsed correctly, "
                               "Enum value range 0-6";
                    break;
            }
            return "";
        });
}

static RestReply handle_mux(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerMuxInfo info{};
    const char *name;

    info.uri = path;
    if (ends_with(path, "/batched-push-timeout")) {
        info.mux_flag = BATCHED_PUSH_TIMEOUT;
        name = "BATCHED_PUSH_TIMEOUT_UPDATE";
    }
    else {
        info.mux_flag = MAX_LATENCY;
        name = "MAX_LATENCY_UPDATE";
    }
    return run_prop(srv, srv->cbs.mux_cb, &info, &info.mux_log, body, std::string(name) + "_FAIL",
                    std::string(name) + "_SUCCESS", [&](const Json::Value &s) -> std::string {
                        if (info.mux_flag == BATCHED_PUSH_TIMEOUT) {
                            info.batched_push_timeout = s.get("batched_push_timeout", -1).asInt();
                            if (info.batched_push_timeout < -1)
                                return "batched_push_timeout value not parsed correctly, "
                                       "Range: -1 - 2147483647";
                        }
                        else {
                            info.max_latency = s.get("max_latency", 0).asUInt();
                        }
                        return "";
                    });
}

static RestReply handle_osd(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerOsdInfo info{};

    info.uri = path;
    info.osd_flag = PROCESS_MODE;
    return run_prop(srv, srv->cbs.osd_cb, &info, &info.osd_log, body, "PROCESS_MODE_UPDATE_FAIL",
                    "PROCESS_MODE_UPDATE_SUCCESS", [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        info.process_mode = s.get("process_mode", 0).asUInt();
                        return "";
                    });
}

static RestReply handle_inferserver(NvDsRestServer *srv, const std::string &path,
                                    const std::string &body)
{
    NvDsServerInferServerInfo info{};

    info.uri = path;
    info.inferserver_flag = INFERSERVER_INTERVAL;
    return run_prop(srv, srv->cbs.inferserver_cb, &info, &info.inferserver_log, body,
                    "INFERSERVER_INTERVAL_UPDATE_FAIL", "INFERSERVER_INTERVAL_UPDATE_SUCCESS",
                    [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        info.interval = s.get("interval", 0).asUInt();
                        if (info.interval > INT_MAX)
                            return "interval value not parsed correctly, Range: 0 - 2147483647";
                        return "";
                    });
}

/* ---- reload routes: nvds_{infer,nvtracker,analytics}_parse.cpp ---- */

/* A non-empty JSON string member; anything else is a parse failure. */
static std::string need_path(const Json::Value &sub, const char *key, std::string *out)
{
    const Json::Value &v = sub[key];

    if (!v.isString() || v.asString().empty())
        return std::string(key) + " value not parsed correctly, expected a file path";
    *out = v.asString();
    return "";
}

static RestReply handle_infer(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerInferInfo info{};

    info.uri = path;
    info.infer_flag = INFER_INTERVAL;
    return run_prop(srv, srv->cbs.infer_cb, &info, &info.infer_log, body,
                    "INFER_INTERVAL_UPDATE_FAIL", "INFER_INTERVAL_UPDATE_SUCCESS",
                    [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        info.interval = s.get("interval", 0).asUInt();
                        if (info.interval > 32)
                            return "interval value not parsed correctly, Unsigned Integer. "
                                   "Range: 0 - 32";
                        return "";
                    });
}

static RestReply handle_nvtracker(NvDsRestServer *srv, const std::string &path,
                                  const std::string &body)
{
    NvDsServerNvTrackerInfo info{};

    info.uri = path;
    info.nvTracker_flag = NVTRACKER_CONFIG;
    return run_prop(srv, srv->cbs.nvTracker_cb, &info, &info.nvTracker_log, body,
                    "NVTRACKER_CONFIG_UPDATE_FAIL", "NVTRACKER_CONFIG_UPDATE_SUCCESS",
                    [&](const Json::Value &s) -> std::string {
                        std::string why = need_stream_id(s, &info.stream_id);
                        if (!why.empty())
                            return why;
                        return need_path(s, "config_path", &info.config_path);
                    });
}

/* Reload applies to the element, so no stream_id is needed (DS parser). */
static RestReply handle_analytics(NvDsRestServer *srv, const std::string &path,
                                  const std::string &body)
{
    NvDsServerAnalyticsInfo info{};

    info.uri = path;
    info.analytics_flag = RELOAD_CONFIG;
    return run_prop(srv, srv->cbs.analytics_cb, &info, &info.analytics_log, body,
                    "RELOAD_CONFIG_UPDATE_FAIL", "RELOAD_CONFIG_UPDATE_SUCCESS",
                    [&](const Json::Value &s) -> std::string {
                        info.stream_id = s.get("stream_id", EMPTY_STRING).asString();
                        return need_path(s, "config_file_path", &info.config_file_path);
                    });
}

static RestReply handle_app(NvDsRestServer *srv, const std::string &path, const std::string &body)
{
    NvDsServerAppInstanceInfo info{};

    info.uri = path;
    info.appinstance_flag = QUIT_APP;
    /* DS answers "NA" when the callback leaves app_log empty. */
    return run_prop(srv, srv->cbs.appinstance_cb, &info, &info.app_log, body, "QUIT_FAIL", "NA",
                    [&](const Json::Value &s) -> std::string {
                        info.app_quit = s.get("app_quit", false).asBool();
                        return "";
                    });
}

typedef RestReply (*PropHandler)(NvDsRestServer *, const std::string &, const std::string &);

static const struct {
    const char *path;
    PropHandler handler; /* NULL: route known, not implemented here yet (501) */
} k_post_routes[] = {
    {"/api/v1/roi/update", handle_roi},
    {"/api/v1/dec/drop-frame-interval", handle_dec},
    {"/api/v1/dec/skip-frames", handle_dec},
    {"/api/v1/dec/low-latency-mode", handle_dec},
    {"/api/v1/enc/bitrate", handle_enc},
    {"/api/v1/enc/force-idr", handle_enc},
    {"/api/v1/enc/force-intra", handle_enc},
    {"/api/v1/enc/iframe-interval", handle_enc},
    {"/api/v1/conv/srccrop", handle_conv},
    {"/api/v1/conv/destcrop", handle_conv},
    {"/api/v1/conv/interpolation-method", handle_conv},
    {"/api/v1/conv/flip-method", handle_conv},
    {"/api/v1/mux/batched-push-timeout", handle_mux},
    {"/api/v1/mux/max-latency", handle_mux},
    {"/api/v1/osd/process-mode", handle_osd},
    {"/api/v1/inferserver/set-interval", handle_inferserver},
    {"/api/v1/app/quit", handle_app},
    {"/api/v1/infer/set-interval", handle_infer},
    {"/api/v1/nvtracker/config-path", handle_nvtracker},
    {"/api/v1/analytics/reload-config", handle_analytics},
    {"/api/v1/generate_text_embeddings", NULL},  /* no embedding element */
    {"/api/v1/generate_image_embeddings", NULL}, /* no embedding element */
};

static RestReply dispatch(NvDsRestServer *srv, const std::string &method, const std::string &path,
                          const std::string &query, const std::string &remote_addr,
                          const std::string &body, const std::string &refresh,
                          const std::string &otlp_url)
{
    auto custom = srv->cbs.custom_cb_endpt.find(path);
    if (custom != srv->cbs.custom_cb_endpt.end() && custom->second) {
        Json::Value req;
        Json::Value in;
        Json::Value out;
        std::string err;
        req["url"] = path;
        req["method"] = method;
        req["query"] = query;
        req["remote_addr"] = remote_addr;
        req["remote_user"] = EMPTY_STRING;
        if (!body.empty() && !json_parse(body, &in, &err))
            return reply_code(StatusBadRequest, "invalid JSON");
        NvDsServerStatusCode sc = StatusOk;
        if (!call_guarded([&] { sc = custom->second(req, in, out, nullptr, srv->ctx); }, &err))
            return reply_code(StatusInternalServerError, "custom endpoint failed, error: " + err);
        RestReply r = reply_code(sc, out.get("reason", "").asString());
        if (out.isObject()) {
            for (const auto &k : out.getMemberNames())
                r.body[k] = out[k];
        }
        return r;
    }

    if (path == "/version") {
        if (!iequals(method, "GET"))
            return reply_code(StatusMethodNotAllowed, "GET required");
        RestReply r = reply_code(StatusOk, EMPTY_STRING);
        r.body = Json::Value(Json::objectValue);
        r.body["version"] = REST_VERSION;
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
        return handle_get(srv, path, refresh, otlp_url);
    }

    for (const auto &route : k_post_routes) {
        if (path == route.path) {
            if (!iequals(method, "POST"))
                return reply_code(StatusMethodNotAllowed, "POST required");
            if (!route.handler)
                return reply_code(StatusNotImplemented, "not implemented");
            return route.handler(srv, path, body);
        }
    }
    return reply_http(404, "Not Found", "unsupported REST path");
}

static void handle_conn(NvDsRestServer *srv, int fd, const std::string &remote_addr)
{
    char buf[REST_BUFSZ];
    ssize_t n, have = 0;
    char *hdr_end, *body, *method, *path, *sp, *line_end;
    long long clen, need;
    std::string query;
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
    need = (long long)(body - buf) + (clen > 0 ? clen : 0);
    if (need > REST_BUFSZ - 1) {
        /* Never parse a silently truncated body. */
        http_write(fd, reply_code(StatusPayloadTooLarge, "request body too large"));
        return;
    }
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
    if (sp) {
        *sp = '\0';
        query = sp + 1;
    }

    std::string body_str;
    if (clen > 0) {
        size_t blen = (size_t)clen;
        size_t have_body = (size_t)have - (size_t)(body - buf);
        if (have_body < blen)
            blen = have_body;
        body_str.assign(body, blen);
    }
    reply = dispatch(srv, method, path, query, remote_addr, body_str,
                     header_get(line_end + 2, "X-Refresh-Period"),
                     header_get(line_end + 2, "X-OTLP-URL"));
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
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        char peer_ip[INET_ADDRSTRLEN] = "";
        cfd = accept(srv->listen_fd, (struct sockaddr *)&peer, &plen);
        if (cfd < 0)
            continue;
        if (peer.sin_family == AF_INET)
            inet_ntop(AF_INET, &peer.sin_addr, peer_ip, sizeof(peer_ip));
        handle_conn(srv, cfd, peer_ip);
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
