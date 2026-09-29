/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #382 G12. GET /api/v1/metrics:
 *   - X-Refresh-Period (milliseconds; -1 disables) and X-OTLP-URL reconfigure
 *     the OTLP exporter, matching nvds_rest_server.cpp's metrics branch.
 *   - The JSON body and the export that follows are filled from
 *     nvds_get_shared_fps_data and nvds_get_shared_frame_latency_data.
 *     sensor_name comes from the fps row's source_name when no
 *     nvmultiurisrcbin source list is attached to the server.
 * The test writes the shared tables, then only speaks HTTP. It does not call
 * nvds_otel_set_* itself.
 */
#include "nvds_rest_metrics.h"
#include "nvds_rest_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

struct Sink {
    int listen_fd = -1;
    int port = 0;
    std::atomic<int> posts{0};
    std::string body;
    std::thread th;
};

static void sink_serve(Sink *s)
{
    int fd = accept(s->listen_fd, nullptr, nullptr);
    std::string buf;
    char tmp[2048];
    if (fd < 0)
        return;
    for (;;) {
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0)
            break;
        buf.append(tmp, tmp + n);
        auto hdr = buf.find("\r\n\r\n");
        if (hdr == std::string::npos)
            continue;
        auto cl = buf.find("Content-Length:");
        long need = 0;
        if (cl != std::string::npos)
            need = strtol(buf.c_str() + cl + 15, nullptr, 10);
        if ((long)buf.size() >= (long)hdr + 4 + need)
            break;
    }
    if (buf.compare(0, 5, "POST ") == 0) {
        auto hdr = buf.find("\r\n\r\n");
        s->posts++;
        if (hdr != std::string::npos)
            s->body = buf.substr(hdr + 4);
    }
    const char *ok = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    (void)send(fd, ok, strlen(ok), MSG_NOSIGNAL);
    close(fd);
}

static int sink_start(Sink *s)
{
    sockaddr_in addr{};
    socklen_t alen = sizeof addr;
    int on = 1;
    s->listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s->listen_fd < 0)
        return -1;
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s->listen_fd, (sockaddr *)&addr, sizeof addr) < 0 || listen(s->listen_fd, 1) < 0 ||
        getsockname(s->listen_fd, (sockaddr *)&addr, &alen) < 0)
        return -1;
    s->port = ntohs(addr.sin_port);
    s->th = std::thread(sink_serve, s);
    return 0;
}

static std::string http_get(unsigned port, const std::string &extra)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    std::string req, out;
    char tmp[2048];
    if (fd < 0)
        return {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return {};
    }
    req = "GET /api/v1/metrics HTTP/1.1\r\nHost: 127.0.0.1\r\n" + extra + "Connection: close\r\n\r\n";
    (void)send(fd, req.data(), req.size(), MSG_NOSIGNAL);
    for (;;) {
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0)
            break;
        out.append(tmp, tmp + n);
    }
    close(fd);
    return out;
}

int main(void)
{
    NvDsMetricsFpsData fps{};
    NvDsMetricsFrameLatency lat{};
    NvDsServerConfig cfg;
    NvDsServerCallbacks cbs{};
    NvDsRestServer *srv;
    Sink sink;
    unsigned rest_port = 0;
    std::string hdr, resp, off;

    unsetenv("RTVI_ENABLE_OTEL");
    unsetenv("OTEL_SDK_DISABLED");
    unsetenv("OTEL_METRICS_EXPORTER");
    unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT");
    unsetenv("OTEL_EXPORTER_OTLP_CERTIFICATE");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE");

    fps.source_id = 7;
    fps.fps_val = 30;
    snprintf(fps.source_name, sizeof fps.source_name, "front-door");
    nvds_update_shared_fps_data(&fps, 1);
    lat.source_id = 7;
    lat.frame_num = 41;
    lat.latency = 12.5;
    nvds_update_shared_frame_latency_data(&lat, 1);

    CHECK(sink_start(&sink) == 0, "otlp sink");
    cfg.ip = "127.0.0.1";
    cfg.port = "0";
    srv = nvds_rest_server_start(&cfg, &cbs, nullptr);
    CHECK(srv != nullptr, "rest start");
    rest_port = (unsigned)atoi(cfg.port.c_str());
    CHECK(rest_port != 0, "rest port");

    hdr = "X-Refresh-Period: 60000\r\nX-OTLP-URL: http://127.0.0.1:" + std::to_string(sink.port) +
          "/v1/metrics\r\n";
    resp = http_get(rest_port, hdr);
    CHECK(resp.find(" 200 ") != std::string::npos, "metrics GET is 200");
    CHECK(resp.find("GET_METRICS_INFO_SUCCESS") != std::string::npos, "metrics reason");
    CHECK(resp.find("front-door") != std::string::npos, "sensor_name from shared fps source_name");
    CHECK(resp.find("\"fps\":30") != std::string::npos, "fps from shared fps table");
    CHECK(resp.find("12.5") != std::string::npos, "latency from shared frame latency");
    CHECK(resp.find("41") != std::string::npos, "frame number from shared frame latency");

    if (sink.th.joinable())
        sink.th.join();
    close(sink.listen_fd);
    sink.listen_fd = -1;
    CHECK(sink.posts.load() == 1, "X-OTLP-URL received one OTLP POST");
    CHECK(sink.body.find("stream_fps") != std::string::npos, "export names stream_fps");
    CHECK(sink.body.find("front-door") != std::string::npos, "export carries the sensor name");
    CHECK(sink.body.find("12.5") != std::string::npos, "export carries the shared latency");

    /* -1 stops the reader. Its shutdown flush must not block on the sink we
     * already closed; a refused connect fails the flush and the GET returns. */
    off = http_get(rest_port, "X-Refresh-Period: -1\r\n");
    CHECK(off.find(" 200 ") != std::string::npos, "disable header still returns metrics");
    nvds_rest_server_stop(srv);

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_rest_metrics_otel: ok\n");
    return 0;
}
