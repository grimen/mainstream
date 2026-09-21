/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Tiny Prometheus text exporter (GET /metrics) plus optional OTLP/HTTP JSON.
 * No OpenTelemetry C++ SDK, no prometheus-cpp, no civetweb.
 */
#include "nvds_otel.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define NVDS_OTEL_MAX_STREAMS 32
#define NVDS_OTEL_HTTP_BUFSZ 8192
#define NVDS_OTEL_TEXT_BUFSZ 16384

struct StreamRow {
    int used;
    int source_id;
    int fps_set;
    int frames_set;
    int latency_set;
    double fps;
    int64_t frames;
    double latency_ms;
};

struct NvDsOtel {
    int listen_fd;
    int port;
    int stop;
    pthread_t thread;
    pthread_mutex_t mu;
    char bind_host[64];
    char otlp_endpoint[256];
    char service_name[64];
    struct StreamRow streams[NVDS_OTEL_MAX_STREAMS];
    int stream_count_set;
    int stream_count;
    int cpu_set;
    int gpu_set;
    int ram_set;
    int gpu_mem_set;
    double cpu_utilization;
    double gpu_utilization;
    double ram_memory_gb;
    double gpu_memory_gb;
};

static struct StreamRow *row_for(NvDsOtel *ctx, int source_id)
{
    int i;
    struct StreamRow *free_row = NULL;

    if (!ctx || source_id < 0)
        return NULL;
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        if (ctx->streams[i].used && ctx->streams[i].source_id == source_id)
            return &ctx->streams[i];
        if (!ctx->streams[i].used && !free_row)
            free_row = &ctx->streams[i];
    }
    if (!free_row)
        return NULL;
    free_row->used = 1;
    free_row->source_id = source_id;
    return free_row;
}

static void http_reply(int fd, int code, const char *phrase, const char *ctype, const char *body)
{
    char hdr[256];
    size_t blen = body ? strlen(body) : 0;
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     code, phrase, ctype ? ctype : "text/plain", blen);
    if (n > 0)
        (void)send(fd, hdr, (size_t)n, 0);
    if (body && blen)
        (void)send(fd, body, blen, 0);
}

static void render_prom(NvDsOtel *ctx, char *out, size_t n)
{
    size_t off = 0;
    int i;

#define APP(fmt, ...)                                                                              \
    do {                                                                                           \
        if (off < n)                                                                               \
            off += (size_t)snprintf(out + off, n - off, fmt, ##__VA_ARGS__);                       \
    } while (0)

    pthread_mutex_lock(&ctx->mu);
    APP("# HELP stream_fps Frames per second processed for each stream\n");
    APP("# TYPE stream_fps gauge\n");
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        if (ctx->streams[i].used && ctx->streams[i].fps_set)
            APP("stream_fps{source_id=\"%d\"} %.6g\n", ctx->streams[i].source_id,
                ctx->streams[i].fps);
    }
    APP("# HELP stream_frame_number Current frame number being processed for each stream\n");
    APP("# TYPE stream_frame_number counter\n");
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        if (ctx->streams[i].used && ctx->streams[i].frames_set)
            APP("stream_frame_number{source_id=\"%d\"} %lld\n", ctx->streams[i].source_id,
                (long long)ctx->streams[i].frames);
    }
    APP("# HELP stream_latency_milliseconds End-to-end pipeline latency in milliseconds\n");
    APP("# TYPE stream_latency_milliseconds gauge\n");
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        if (ctx->streams[i].used && ctx->streams[i].latency_set)
            APP("stream_latency_milliseconds{source_id=\"%d\"} %.6g\n", ctx->streams[i].source_id,
                ctx->streams[i].latency_ms);
    }
    APP("# HELP stream_count Total number of active streams being processed\n");
    APP("# TYPE stream_count gauge\n");
    if (ctx->stream_count_set)
        APP("stream_count %d\n", ctx->stream_count);
    APP("# HELP cpu_utilization CPU utilization percentage across all cores\n");
    APP("# TYPE cpu_utilization gauge\n");
    if (ctx->cpu_set)
        APP("cpu_utilization %.6g\n", ctx->cpu_utilization);
    APP("# HELP gpu_utilization GPU compute utilization percentage\n");
    APP("# TYPE gpu_utilization gauge\n");
    if (ctx->gpu_set)
        APP("gpu_utilization %.6g\n", ctx->gpu_utilization);
    APP("# HELP ram_memory_gb System RAM memory usage in gigabytes\n");
    APP("# TYPE ram_memory_gb gauge\n");
    if (ctx->ram_set)
        APP("ram_memory_gb %.6g\n", ctx->ram_memory_gb);
    APP("# HELP gpu_memory_gb GPU memory usage in gigabytes\n");
    APP("# TYPE gpu_memory_gb gauge\n");
    if (ctx->gpu_mem_set)
        APP("gpu_memory_gb %.6g\n", ctx->gpu_memory_gb);
    pthread_mutex_unlock(&ctx->mu);
    if (n)
        out[n - 1] = 0;
#undef APP
}

static int path_is_metrics(const char *path)
{
    if (!path)
        return 0;
    if (strncmp(path, "/metrics", 8) != 0)
        return 0;
    char c = path[8];
    return c == 0 || c == '?' || c == '#' || c == ' ';
}

static void handle_conn(NvDsOtel *ctx, int fd)
{
    char buf[NVDS_OTEL_HTTP_BUFSZ];
    char text[NVDS_OTEL_TEXT_BUFSZ];
    ssize_t n, have = 0;
    char *line_end, *method, *path, *sp;

    memset(buf, 0, sizeof buf);
    while (have < (ssize_t)sizeof buf - 1) {
        n = recv(fd, buf + have, sizeof buf - 1 - (size_t)have, 0);
        if (n <= 0)
            break;
        have += n;
        if (strstr(buf, "\r\n"))
            break;
    }
    line_end = strstr(buf, "\r\n");
    if (!line_end) {
        http_reply(fd, 400, "Bad Request", "text/plain", "malformed\n");
        return;
    }
    *line_end = 0;
    method = buf;
    sp = strchr(method, ' ');
    if (!sp) {
        http_reply(fd, 400, "Bad Request", "text/plain", "malformed\n");
        return;
    }
    *sp = 0;
    path = sp + 1;
    sp = strchr(path, ' ');
    if (sp)
        *sp = 0;
    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        http_reply(fd, 405, "Method Not Allowed", "text/plain", "GET required\n");
        return;
    }
    if (!path_is_metrics(path)) {
        http_reply(fd, 404, "Not Found", "text/plain", "not found\n");
        return;
    }
    render_prom(ctx, text, sizeof text);
    http_reply(fd, 200, "OK", "text/plain; version=0.0.4; charset=utf-8",
               strcmp(method, "HEAD") == 0 ? "" : text);
}

static void *serve_thread(void *arg)
{
    NvDsOtel *ctx = arg;

    while (!ctx->stop) {
        struct pollfd pfd = {.fd = ctx->listen_fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, 200);
        int cfd;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN))
            continue;
        cfd = accept(ctx->listen_fd, NULL, NULL);
        if (cfd < 0)
            continue;
        handle_conn(ctx, cfd);
        close(cfd);
    }
    return NULL;
}

static in_addr_t parse_ip(const char *ip)
{
    struct in_addr addr;

    if (!ip || !ip[0] || strcmp(ip, "localhost") == 0)
        return htonl(INADDR_LOOPBACK);
    if (inet_pton(AF_INET, ip, &addr) == 1)
        return addr.s_addr;
    return htonl(INADDR_LOOPBACK);
}

int nvds_otel_start(const NvDsOtelConfig *cfg, NvDsOtel **out)
{
    NvDsOtel *ctx;
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;
    const char *host = cfg && cfg->bind_host ? cfg->bind_host : "127.0.0.1";
    int port = cfg ? cfg->bind_port : 0;
    const char *svc =
        cfg && cfg->service_name && cfg->service_name[0] ? cfg->service_name : "deepstream";
    const char *otlp = cfg && cfg->otlp_endpoint ? cfg->otlp_endpoint : "";

    if (!out)
        return -1;
    *out = NULL;
    ctx = calloc(1, sizeof *ctx);
    if (!ctx)
        return -1;
    ctx->listen_fd = -1;
    pthread_mutex_init(&ctx->mu, NULL);
    snprintf(ctx->bind_host, sizeof ctx->bind_host, "%s", host);
    snprintf(ctx->service_name, sizeof ctx->service_name, "%s", svc);
    snprintf(ctx->otlp_endpoint, sizeof ctx->otlp_endpoint, "%s", otlp);

    ctx->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (ctx->listen_fd < 0)
        goto fail;
    setsockopt(ctx->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)(port < 0 ? 0 : port));
    addr.sin_addr.s_addr = parse_ip(host);
    if (bind(ctx->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(ctx->listen_fd, 8) < 0)
        goto fail;
    if (getsockname(ctx->listen_fd, (struct sockaddr *)&addr, &alen) == 0)
        ctx->port = ntohs(addr.sin_port);
    else
        ctx->port = port;
    if (pthread_create(&ctx->thread, NULL, serve_thread, ctx) != 0)
        goto fail;
    *out = ctx;
    return 0;
fail:
    if (ctx->listen_fd >= 0)
        close(ctx->listen_fd);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);
    return -1;
}

void nvds_otel_stop(NvDsOtel *ctx)
{
    if (!ctx)
        return;
    ctx->stop = 1;
    if (ctx->listen_fd >= 0)
        shutdown(ctx->listen_fd, SHUT_RD);
    pthread_join(ctx->thread, NULL);
    if (ctx->listen_fd >= 0)
        close(ctx->listen_fd);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);
}

int nvds_otel_port(const NvDsOtel *ctx)
{
    return ctx ? ctx->port : 0;
}

void nvds_otel_set_stream_fps(NvDsOtel *ctx, int source_id, double fps)
{
    struct StreamRow *r;
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    r = row_for(ctx, source_id);
    if (r) {
        r->fps = fps;
        r->fps_set = 1;
    }
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_inc_stream_frames(NvDsOtel *ctx, int source_id, uint64_t n)
{
    struct StreamRow *r;
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    r = row_for(ctx, source_id);
    if (r) {
        r->frames += (int64_t)n;
        r->frames_set = 1;
    }
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_stream_frame_number(NvDsOtel *ctx, int source_id, int64_t n)
{
    struct StreamRow *r;
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    r = row_for(ctx, source_id);
    if (r) {
        r->frames = n;
        r->frames_set = 1;
    }
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_stream_count(NvDsOtel *ctx, int count)
{
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    ctx->stream_count = count;
    ctx->stream_count_set = 1;
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_stream_latency_ms(NvDsOtel *ctx, int source_id, double ms)
{
    struct StreamRow *r;
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    r = row_for(ctx, source_id);
    if (r) {
        r->latency_ms = ms;
        r->latency_set = 1;
    }
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_cpu_utilization(NvDsOtel *ctx, double pct)
{
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    ctx->cpu_utilization = pct;
    ctx->cpu_set = 1;
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_gpu_utilization(NvDsOtel *ctx, double pct)
{
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    ctx->gpu_utilization = pct;
    ctx->gpu_set = 1;
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_ram_memory_gb(NvDsOtel *ctx, double gb)
{
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    ctx->ram_memory_gb = gb;
    ctx->ram_set = 1;
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_set_gpu_memory_gb(NvDsOtel *ctx, double gb)
{
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    ctx->gpu_memory_gb = gb;
    ctx->gpu_mem_set = 1;
    pthread_mutex_unlock(&ctx->mu);
}

static int parse_http_url(const char *url, char *host, size_t host_n, int *port, char *path,
                          size_t path_n)
{
    const char *p = url;
    const char *colon, *slash;
    int def_port = 80;

    if (!url || !url[0])
        return -1;
    if (strncmp(p, "https://", 8) == 0) {
        p += 8;
        def_port = 443;
    }
    else if (strncmp(p, "http://", 7) == 0) {
        p += 7;
        def_port = 80;
    }
    colon = strchr(p, ':');
    slash = strchr(p, '/');
    if (colon && (!slash || colon < slash)) {
        size_t hlen = (size_t)(colon - p);
        if (hlen >= host_n)
            hlen = host_n - 1;
        memcpy(host, p, hlen);
        host[hlen] = 0;
        *port = atoi(colon + 1);
        if (*port <= 0)
            *port = def_port;
        p = slash ? slash : p + strlen(p);
    }
    else {
        size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
        if (hlen >= host_n)
            hlen = host_n - 1;
        memcpy(host, p, hlen);
        host[hlen] = 0;
        *port = def_port;
        p = slash ? slash : p + strlen(p);
    }
    if (!p || !p[0])
        snprintf(path, path_n, "/v1/metrics");
    else
        snprintf(path, path_n, "%s", p);
    if (strstr(path, "/v1/metrics") == NULL) {
        size_t len = strlen(path);
        if (len && path[len - 1] == '/')
            path[len - 1] = 0;
        strncat(path, "/v1/metrics", path_n - strlen(path) - 1);
    }
    return host[0] ? 0 : -1;
}

static uint64_t now_unix_nano(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void json_escape(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    if (!src)
        src = "";
    while (*src && o + 2 < n) {
        if (*src == '"' || *src == '\\') {
            if (o + 3 >= n)
                break;
            dst[o++] = '\\';
            dst[o++] = *src++;
        }
        else {
            dst[o++] = *src++;
        }
    }
    dst[o] = 0;
}

static int build_otlp_json(NvDsOtel *ctx, char *out, size_t n)
{
    char svc[128];
    uint64_t ts = now_unix_nano();
    size_t off = 0;
    int i;

    json_escape(svc, sizeof svc, ctx->service_name);

#define APP(fmt, ...)                                                                              \
    do {                                                                                           \
        if (off < n)                                                                               \
            off += (size_t)snprintf(out + off, n - off, fmt, ##__VA_ARGS__);                       \
    } while (0)

    pthread_mutex_lock(&ctx->mu);
    APP("{\"resourceMetrics\":[{\"resource\":{\"attributes\":[{\"key\":\"service.name\","
        "\"value\":{\"stringValue\":\"%s\"}}]},\"scopeMetrics\":[{\"scope\":{\"name\":"
        "\"nvds_otel\",\"version\":\"1.0.0\"},\"metrics\":[",
        svc);
    APP("{\"name\":\"stream_fps\",\"description\":\"Frames per second processed for each "
        "stream\",\"unit\":\"fps\",\"gauge\":{\"dataPoints\":[");
    {
        int dp = 0;
        for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
            if (!(ctx->streams[i].used && ctx->streams[i].fps_set))
                continue;
            APP("%s{\"asDouble\":%.6g,\"timeUnixNano\":\"%llu\",\"attributes\":[{\"key\":"
                "\"source_id\",\"value\":{\"stringValue\":\"%d\"}}]}",
                dp ? "," : "", ctx->streams[i].fps, (unsigned long long)ts,
                ctx->streams[i].source_id);
            dp++;
        }
    }
    APP("]}}");
    APP(",{\"name\":\"stream_frame_number\",\"description\":\"Current frame number being "
        "processed for each stream\",\"gauge\":{\"dataPoints\":[");
    {
        int dp = 0;
        for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
            if (!(ctx->streams[i].used && ctx->streams[i].frames_set))
                continue;
            APP("%s{\"asInt\":\"%lld\",\"timeUnixNano\":\"%llu\",\"attributes\":[{\"key\":"
                "\"source_id\",\"value\":{\"stringValue\":\"%d\"}}]}",
                dp ? "," : "", (long long)ctx->streams[i].frames, (unsigned long long)ts,
                ctx->streams[i].source_id);
            dp++;
        }
    }
    APP("]}}");
    APP("]}]}}]}");
    pthread_mutex_unlock(&ctx->mu);
    if (n)
        out[n - 1] = 0;
    return off > 0 && off < n - 1 ? 0 : -1;
#undef APP
}

int nvds_otel_export_otlp(NvDsOtel *ctx)
{
    char host[128], path[128], json[NVDS_OTEL_TEXT_BUFSZ], req[NVDS_OTEL_TEXT_BUFSZ + 512];
    char resp[1024];
    int port = 0, fd, status;
    struct sockaddr_in addr;
    struct timeval tv;
    ssize_t n, off = 0;

    if (!ctx || !ctx->otlp_endpoint[0])
        return -1;
    if (parse_http_url(ctx->otlp_endpoint, host, sizeof host, &port, path, sizeof path) != 0)
        return -1;
    if (build_otlp_json(ctx, json, sizeof json) != 0)
        return -1;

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
    n = snprintf(req, sizeof req,
                 "POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: application/json\r\n"
                 "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                 path, host, port, strlen(json), json);
    if (n <= 0 || send(fd, req, (size_t)n, 0) <= 0) {
        close(fd);
        return -1;
    }
    memset(resp, 0, sizeof resp);
    while ((size_t)off + 1 < sizeof resp) {
        n = recv(fd, resp + off, sizeof resp - 1 - (size_t)off, 0);
        if (n <= 0)
            break;
        off += n;
    }
    close(fd);
    if (strncmp(resp, "HTTP/1.", 7) != 0)
        return -1;
    {
        const char *sp = strchr(resp, ' ');
        status = sp ? atoi(sp + 1) : 0;
    }
    return (status >= 200 && status < 300) ? 0 : -1;
}
