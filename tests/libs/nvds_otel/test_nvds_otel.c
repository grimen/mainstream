/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for libnvds_otel from DS_OpenTelemetry.html + packet #204:
 * Prometheus GET /metrics on 127.0.0.1:ephemeral must show an incremented
 * DeepStream-named counter without a remote collector. /api/v1 is rest_server.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "nvds_otel.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int http_exchange(const char *host, int port, const char *req, char *resp, size_t resp_sz)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv;
    ssize_t n, off = 0;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    if (send(fd, req, strlen(req), 0) <= 0) {
        close(fd);
        return -1;
    }
    memset(resp, 0, resp_sz);
    while ((size_t)off + 1 < resp_sz) {
        n = recv(fd, resp + off, resp_sz - 1 - (size_t)off, 0);
        if (n <= 0)
            break;
        off += n;
    }
    close(fd);
    return off > 0 ? 0 : -1;
}

static int http_get(const char *host, int port, const char *path, char *resp, size_t resp_sz)
{
    char req[512];
    snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n", path,
             host, port);
    return http_exchange(host, port, req, resp, resp_sz);
}

static int http_status(const char *resp)
{
    if (!resp || strncmp(resp, "HTTP/1.", 7) != 0)
        return -1;
    const char *p = strchr(resp, ' ');
    return p ? atoi(p + 1) : -1;
}

static const char *http_body(const char *resp)
{
    const char *p = strstr(resp, "\r\n\r\n");
    return p ? p + 4 : NULL;
}

static int prom_has(const char *body, const char *metric, int source_id, double want)
{
    char key[128];
    const char *line;
    char *end;
    double v, d;

    if (source_id >= 0)
        snprintf(key, sizeof key, "%s{source_id=\"%d\"}", metric, source_id);
    else
        snprintf(key, sizeof key, "%s", metric);
    for (line = body; line && *line;) {
        if (strncmp(line, key, strlen(key)) == 0) {
            const char *p = line + strlen(key);
            if (source_id < 0 && *p != ' ' && *p != '\t') {
                line = strchr(line, '\n');
                line = line ? line + 1 : NULL;
                continue;
            }
            while (*p == ' ' || *p == '\t')
                p++;
            v = strtod(p, &end);
            if (end != p) {
                d = v - want;
                if (d < 0)
                    d = -d;
                if (d < 1e-6)
                    return 1;
            }
        }
        line = strchr(line, '\n');
        line = line ? line + 1 : NULL;
    }
    return 0;
}

struct OtlpSink {
    int listen_fd;
    int port;
    int stop;
    char body[8192];
    pthread_t th;
};

static void *otlp_sink_thread(void *arg)
{
    struct OtlpSink *s = arg;
    while (!s->stop) {
        int cfd = accept(s->listen_fd, NULL, NULL);
        char buf[8192];
        ssize_t n, have = 0;
        char *hdr;
        if (cfd < 0)
            break;
        memset(buf, 0, sizeof buf);
        while (have < (ssize_t)sizeof buf - 1) {
            n = recv(cfd, buf + have, sizeof buf - 1 - (size_t)have, 0);
            if (n <= 0)
                break;
            have += n;
            hdr = strstr(buf, "\r\n\r\n");
            if (hdr) {
                const char *cl = buf;
                int need = (int)(hdr + 4 - buf);
                while (cl && *cl) {
                    if (strncmp(cl, "Content-Length:", 15) == 0 ||
                        strncmp(cl, "content-length:", 15) == 0) {
                        need += atoi(cl + 15);
                        break;
                    }
                    cl = strstr(cl, "\n");
                    cl = cl ? cl + 1 : NULL;
                    if (cl && cl[0] == '\r' && cl[1] == '\n')
                        break;
                }
                if (have >= need)
                    break;
            }
        }
        hdr = strstr(buf, "\r\n\r\n");
        if (hdr)
            snprintf(s->body, sizeof s->body, "%s", hdr + 4);
        const char *ok = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)send(cfd, ok, strlen(ok), 0);
        close(cfd);
        s->stop = 1;
    }
    return NULL;
}

static int otlp_sink_start(struct OtlpSink *s)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;

    memset(s, 0, sizeof *s);
    s->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s->listen_fd < 0)
        return -1;
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(s->listen_fd, 2) < 0) {
        close(s->listen_fd);
        return -1;
    }
    if (getsockname(s->listen_fd, (struct sockaddr *)&addr, &alen) == 0)
        s->port = ntohs(addr.sin_port);
    if (pthread_create(&s->th, NULL, otlp_sink_thread, s) != 0) {
        close(s->listen_fd);
        return -1;
    }
    return 0;
}

static void otlp_sink_stop(struct OtlpSink *s)
{
    s->stop = 1;
    shutdown(s->listen_fd, SHUT_RDWR);
    pthread_join(s->th, NULL);
    close(s->listen_fd);
}

static void test_null_stop(void)
{
    nvds_otel_stop(NULL);
    CHECK(nvds_otel_port(NULL) == 0, "port of NULL");
    CHECK(nvds_otel_start(NULL, NULL) != 0, "start without out");
}

static void test_prometheus_scrape(void)
{
    NvDsOtelConfig cfg = {0};
    NvDsOtel *ctx = NULL;
    char resp[8192];
    const char *body;
    int port;

    cfg.bind_host = "127.0.0.1";
    cfg.bind_port = 0;
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "start");
    CHECK(ctx != NULL, "ctx");
    port = nvds_otel_port(ctx);
    CHECK(port > 0, "ephemeral port");

    nvds_otel_inc_stream_frames(ctx, 0, 3);
    nvds_otel_inc_stream_frames(ctx, 0, 4);
    nvds_otel_set_stream_fps(ctx, 0, 29.5);
    nvds_otel_set_stream_count(ctx, 1);
    nvds_otel_set_stream_latency_ms(ctx, 0, 12.5);

    CHECK(http_get("127.0.0.1", port, "/metrics", resp, sizeof resp) == 0, "GET /metrics");
    CHECK(http_status(resp) == 200, "200");
    CHECK(strstr(resp, "text/plain") != NULL, "prometheus content-type");
    body = http_body(resp);
    CHECK(body != NULL, "body");
    CHECK(prom_has(body, "stream_frame_number", 0, 7.0), "frames counter 3+4");
    CHECK(prom_has(body, "stream_fps", 0, 29.5), "stream_fps");
    CHECK(prom_has(body, "stream_count", -1, 1.0), "stream_count");
    CHECK(prom_has(body, "stream_latency_milliseconds", 0, 12.5), "latency");

    CHECK(http_get("127.0.0.1", port, "/api/v1/metrics", resp, sizeof resp) == 0, "GET api");
    CHECK(http_status(resp) == 404, "/api/v1 is not this library");

    nvds_otel_stop(ctx);
}

static void test_otlp_loopback(void)
{
    struct OtlpSink sink;
    NvDsOtelConfig cfg = {0};
    NvDsOtel *ctx = NULL;
    char url[128];

    if (otlp_sink_start(&sink) != 0) {
        fprintf(stderr, "FAIL otlp sink listen: %s\n", strerror(errno));
        g_fail++;
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", sink.port);
    cfg.bind_host = "127.0.0.1";
    cfg.bind_port = 0;
    cfg.otlp_endpoint = url;
    cfg.service_name = "deepstream-test";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "otlp start");
    nvds_otel_set_stream_fps(ctx, 1, 15.0);
    nvds_otel_inc_stream_frames(ctx, 1, 9);
    CHECK(nvds_otel_export_otlp(ctx) == 0, "otlp export");
    otlp_sink_stop(&sink);
    CHECK(strstr(sink.body, "stream_fps") != NULL, "otlp has stream_fps");
    CHECK(strstr(sink.body, "15") != NULL, "otlp fps value");
    CHECK(strstr(sink.body, "stream_frame_number") != NULL, "otlp has frames");
    CHECK(strstr(sink.body, "deepstream-test") != NULL, "service.name");
    nvds_otel_stop(ctx);
}

static void test_otlp_no_collector(void)
{
    NvDsOtelConfig cfg = {0};
    NvDsOtel *ctx = NULL;

    cfg.bind_host = "127.0.0.1";
    cfg.otlp_endpoint = "http://127.0.0.1:1/v1/metrics";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "start with dead otlp");
    CHECK(nvds_otel_export_otlp(ctx) != 0, "export fails without collector");
    nvds_otel_stop(ctx);
}

int main(void)
{
    test_null_stop();
    test_prometheus_scrape();
    test_otlp_loopback();
    test_otlp_no_collector();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_otel: ok\n");
    return 0;
}
