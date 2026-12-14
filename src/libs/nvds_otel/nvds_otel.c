/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Tiny Prometheus text exporter (GET /metrics) plus OTLP/HTTP JSON metrics
 * export (manual or periodic). No OpenTelemetry C++ SDK, no prometheus-cpp,
 * no civetweb. OTLP instruments, attributes and env behaviour follow the
 * Apache-2.0 DS 9.1 OpenTelemetryClient; see nvds_otel.h.
 */
#define _GNU_SOURCE
#include "nvds_otel.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define NVDS_OTEL_MAX_STREAMS 32
#define NVDS_OTEL_HTTP_BUFSZ 8192
#define NVDS_OTEL_TEXT_BUFSZ 16384
#define NVDS_OTEL_NAME_LEN 128
#define NVDS_OTEL_MAX_HEADERS 32
/* OTEL_EXPORTER_OTLP_TIMEOUT default (OTLP exporter spec). */
#define NVDS_OTEL_EXPORT_TIMEOUT_MS 10000
/* DS nvds_rest_server.cpp: env-enabled default and fallback interval. */
#define NVDS_OTEL_DEFAULT_INTERVAL_MS 60000
#define NVDS_OTEL_DEFAULT_URL "http://localhost:4318/v1/metrics"

struct StreamRow {
    int used;
    int removed; /* ended: export -1 once, then free */
    int source_id;
    int fps_set;
    int frames_set;
    int latency_set;
    double fps;
    int64_t frames;
    double latency_ms;
    char sensor_name[NVDS_OTEL_NAME_LEN];
    char sensor_id[NVDS_OTEL_NAME_LEN];
};

struct NvDsOtel {
    int listen_fd;
    int port;
    int stop;
    pthread_t thread;
    pthread_mutex_t mu;
    char bind_host[64];
    char service_name[NVDS_OTEL_NAME_LEN];
    char scope_name[NVDS_OTEL_NAME_LEN];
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

    /* OTLP target, resolved at start; otlp_url "" = disabled. */
    char otlp_url[640]; /* scheme:// + [host] + :port + path */
    char otlp_host[256];
    char otlp_port[8];
    char otlp_path[256];
    char otlp_ca_file[512]; /* PEM trust anchor; empty → default CA store */
    char *otlp_headers;     /* "Name: value\r\n"..., may be NULL */
    int otlp_tls;           /* 1 → TLS handshake before any HTTP bytes */
    int otlp_disabled;      /* REST X-Refresh-Period < 0 */
    int console_mode;       /* OTEL_METRICS_EXPORTER=console → stdout JSON */
    int timeout_ms;

    /* Periodic exporter. */
    int interval_ms;
    int exp_running;
    int exp_stop;
    pthread_t exp_thread;
    pthread_mutex_t exp_mu;
    pthread_cond_t exp_cv;
};

/* Finds the row for source_id, or claims a free one. A removed row that is
 * written again comes back as a fresh stream. */
static struct StreamRow *row_for(NvDsOtel *ctx, int source_id)
{
    int i;
    struct StreamRow *free_row = NULL;

    if (!ctx || source_id < 0)
        return NULL;
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        struct StreamRow *r = &ctx->streams[i];
        if (r->used && r->source_id == source_id) {
            if (r->removed) {
                memset(r, 0, sizeof *r);
                r->used = 1;
                r->source_id = source_id;
            }
            return r;
        }
        if (!r->used && !free_row)
            free_row = r;
    }
    if (!free_row)
        return NULL;
    memset(free_row, 0, sizeof *free_row);
    free_row->used = 1;
    free_row->source_id = source_id;
    return free_row;
}

static int row_active(const struct StreamRow *r)
{
    return r->used && !r->removed;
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
        (void)send(fd, hdr, (size_t)n, MSG_NOSIGNAL);
    if (body && blen)
        (void)send(fd, body, blen, MSG_NOSIGNAL);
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
        if (row_active(&ctx->streams[i]) && ctx->streams[i].fps_set)
            APP("stream_fps{source_id=\"%d\"} %.6g\n", ctx->streams[i].source_id,
                ctx->streams[i].fps);
    }
    APP("# HELP stream_frame_number Current frame number being processed for each stream\n");
    APP("# TYPE stream_frame_number counter\n");
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        if (row_active(&ctx->streams[i]) && ctx->streams[i].frames_set)
            APP("stream_frame_number{source_id=\"%d\"} %lld\n", ctx->streams[i].source_id,
                (long long)ctx->streams[i].frames);
    }
    APP("# HELP stream_latency_milliseconds End-to-end pipeline latency in milliseconds\n");
    APP("# TYPE stream_latency_milliseconds gauge\n");
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        if (row_active(&ctx->streams[i]) && ctx->streams[i].latency_set)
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
    /* Caller only passes non-null path parsed from HTTP request line. */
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

    while (!__atomic_load_n(&ctx->stop, __ATOMIC_ACQUIRE)) {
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

static void configure_otlp(NvDsOtel *ctx, const NvDsOtelConfig *cfg);
static int start_exporter(NvDsOtel *ctx);
static void stop_exporter(NvDsOtel *ctx);
static int export_once(NvDsOtel *ctx);

/* ------------------------------------------------------------- lifecycle */

int nvds_otel_start(const NvDsOtelConfig *cfg, NvDsOtel **out)
{
    NvDsOtel *ctx;
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;
    const char *host = cfg && cfg->bind_host ? cfg->bind_host : "127.0.0.1";
    int port = cfg ? cfg->bind_port : 0;

    if (!out)
        return -1;
    *out = NULL;
    ctx = calloc(1, sizeof *ctx);
    if (!ctx)
        return -1;
    ctx->listen_fd = -1;
    pthread_mutex_init(&ctx->mu, NULL);
    snprintf(ctx->bind_host, sizeof ctx->bind_host, "%s", host);
    configure_otlp(ctx, cfg);

    ctx->listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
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
    if ((ctx->otlp_url[0] || ctx->console_mode) && ctx->interval_ms > 0 &&
        start_exporter(ctx) != 0) {
        __atomic_store_n(&ctx->stop, 1, __ATOMIC_RELEASE);
        pthread_join(ctx->thread, NULL);
        goto fail;
    }
    *out = ctx;
    return 0;
fail:
    if (ctx->listen_fd >= 0)
        close(ctx->listen_fd);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx->otlp_headers);
    free(ctx);
    return -1;
}

void nvds_otel_stop(NvDsOtel *ctx)
{
    if (!ctx)
        return;
    stop_exporter(ctx);
    __atomic_store_n(&ctx->stop, 1, __ATOMIC_RELEASE);
    if (ctx->listen_fd >= 0)
        shutdown(ctx->listen_fd, SHUT_RD);
    pthread_join(ctx->thread, NULL);
    if (ctx->listen_fd >= 0)
        close(ctx->listen_fd);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx->otlp_headers);
    free(ctx);
}

int nvds_otel_port(const NvDsOtel *ctx)
{
    return ctx ? ctx->port : 0;
}

/* ---------------------------------------------------------------- setters */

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

/* Bounded copy that never cuts a UTF-8 sequence (keeps the JSON valid UTF-8). */
static void copy_utf8(char *dst, size_t n, const char *src)
{
    size_t len = src ? strlen(src) : 0;

    if (len >= n) {
        len = n - 1;
        while (len && ((unsigned char)src[len] & 0xC0) == 0x80)
            len--;
    }
    if (len)
        memcpy(dst, src, len);
    dst[len] = 0;
}

void nvds_otel_set_stream_sensor(NvDsOtel *ctx, int source_id, const char *sensor_name,
                                 const char *sensor_id)
{
    struct StreamRow *r;
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    r = row_for(ctx, source_id);
    if (r) {
        copy_utf8(r->sensor_name, sizeof r->sensor_name, sensor_name);
        copy_utf8(r->sensor_id, sizeof r->sensor_id, sensor_id);
    }
    pthread_mutex_unlock(&ctx->mu);
}

void nvds_otel_remove_stream(NvDsOtel *ctx, int source_id)
{
    int i;
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++)
        if (ctx->streams[i].used && ctx->streams[i].source_id == source_id)
            ctx->streams[i].removed = 1;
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

/* ------------------------------------------------------------ OTLP config */

static const char *env_nonempty(const char *name)
{
    const char *v = getenv(name);
    return v && v[0] ? v : NULL;
}

static int env_is(const char *name, const char *a, const char *b)
{
    const char *v = getenv(name);
    return v && (strcasecmp(v, a) == 0 || strcasecmp(v, b) == 0);
}

/* PEM path the handshake will trust. Metrics-specific wins, same order as
 * OTEL_EXPORTER_OTLP_METRICS_HEADERS over the generic headers. */
static const char *metrics_ca_path(void)
{
    const char *m = env_nonempty("OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE");
    if (m)
        return m;
    return env_nonempty("OTEL_EXPORTER_OTLP_CERTIFICATE");
}

/* 0 when OpenSSL can load path as a CA file. A missing or unreadable file
 * fails closed: the caller leaves otlp_url empty and does not connect. */
static int ca_file_usable(const char *path)
{
    SSL_CTX *c;
    int ok;

    /* Caller only invokes ca_file_usable with a non-empty metrics_ca_path(). */
    c = SSL_CTX_new(TLS_client_method());
    if (!c)
        return -1;
    ok = SSL_CTX_load_verify_locations(c, path, NULL) == 1;
    SSL_CTX_free(c);
    return ok ? 0 : -1;
}

/*
 * Resolve an endpoint into ctx->otlp_{url,host,port,path}.
 * Accepts "host:port", "http://host[:port][/path]", "https://host[:port][/path]",
 * and bracketed IPv6. append_v1: add /v1/metrics unless present (DS REST /
 * base-endpoint rule); otherwise the path is used as-is (signal-specific
 * endpoint rule). https:// sets otlp_tls and records the certificate path.
 * Returns 0, or -1 for an unusable URL or a certificate file that does not
 * load (export stays off; nothing is sent in plaintext).
 */
static int set_endpoint(NvDsOtel *ctx, const char *url, int append_v1)
{
    const char *p = url, *host_end, *port_str = NULL, *path;
    size_t hlen;
    int bracket = 0, tls = 0;
    char path_buf[sizeof ctx->otlp_path];
    const char *ca = NULL;

    ctx->otlp_url[0] = 0;
    ctx->otlp_tls = 0;
    ctx->otlp_ca_file[0] = 0;
    /* Callers only pass a non-empty endpoint URL. */
    if (strncasecmp(p, "https://", 8) == 0) {
        tls = 1;
        p += 8;
        ca = metrics_ca_path();
        if (ca && ca_file_usable(ca) != 0) {
            fprintf(stderr, "[nvds_otel] OTLP certificate unusable (%s); export off\n", ca);
            return -1;
        }
    }
    else if (strncasecmp(p, "http://", 7) == 0)
        p += 7;
    if (*p == '[') {
        bracket = 1;
        p++;
        host_end = strchr(p, ']');
        if (!host_end)
            return -1;
        if (host_end[1] == ':')
            port_str = host_end + 2;
        path = strchr(host_end, '/');
    }
    else {
        host_end = p + strcspn(p, ":/");
        if (*host_end == ':')
            port_str = host_end + 1;
        path = strchr(p, '/');
    }
    hlen = (size_t)(host_end - p);
    if (hlen == 0 || hlen >= sizeof ctx->otlp_host)
        return -1;
    memcpy(ctx->otlp_host, p, hlen);
    ctx->otlp_host[hlen] = 0;
    if (port_str && isdigit((unsigned char)*port_str)) {
        long port = strtol(port_str, NULL, 10);
        if (port <= 0 || port > 65535)
            return -1;
        snprintf(ctx->otlp_port, sizeof ctx->otlp_port, "%ld", port);
    }
    else {
        snprintf(ctx->otlp_port, sizeof ctx->otlp_port, "%s", tls ? "443" : "80");
    }
    snprintf(path_buf, sizeof path_buf, "%s", path && path[0] ? path : "/");
    if (append_v1 && !strstr(path_buf, "/v1/metrics")) {
        size_t len = strlen(path_buf);
        if (len && path_buf[len - 1] == '/')
            path_buf[--len] = 0;
        if (len + sizeof "/v1/metrics" > sizeof path_buf)
            return -1;
        memcpy(path_buf + len, "/v1/metrics", sizeof "/v1/metrics");
    }
    snprintf(ctx->otlp_path, sizeof ctx->otlp_path, "%s", path_buf);
    if (tls && ca &&
        snprintf(ctx->otlp_ca_file, sizeof ctx->otlp_ca_file, "%s", ca) >=
            (int)sizeof ctx->otlp_ca_file) {
        ctx->otlp_ca_file[0] = 0;
        return -1;
    }
    ctx->otlp_tls = tls;
    snprintf(ctx->otlp_url, sizeof ctx->otlp_url, "%s://%s%s%s:%s%s", tls ? "https" : "http",
             bracket ? "[" : "", ctx->otlp_host, bracket ? "]" : "", ctx->otlp_port,
             ctx->otlp_path);
    return 0;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void trim(char *s)
{
    size_t len = strlen(s), lead = 0;
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t'))
        s[--len] = 0;
    while (s[lead] == ' ' || s[lead] == '\t')
        lead++;
    memmove(s, s + lead, len - lead + 1);
}

static int header_name_ok(const char *k)
{
    if (!k[0])
        return 0;
    for (; *k; k++)
        if (!isalnum((unsigned char)*k) && !strchr("!#$%&'*+-.^_`|~", *k))
            return 0;
    return 1;
}

struct HeaderSet {
    int n;
    char key[NVDS_OTEL_MAX_HEADERS][64];
    char val[NVDS_OTEL_MAX_HEADERS][512];
};

/* OTEL_EXPORTER_OTLP_*HEADERS: "k=v,k2=v2" (W3C baggage style), values
 * percent-decoded. Later sets win per key (case-insensitive). Entries that
 * would decode to control characters (CR/LF injection) or have a bad field
 * name are dropped. */
static void parse_headers(struct HeaderSet *hs, const char *spec)
{
    char *copy, *save = NULL, *item;

    if (!spec)
        return;
    copy = strdup(spec);
    if (!copy)
        return;
    for (item = strtok_r(copy, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(item, '='), *k = item, *v, dec[512];
        size_t o = 0;
        int ok = 1, i;

        if (!eq)
            continue;
        *eq = 0;
        v = eq + 1;
        trim(k);
        trim(v);
        for (; *v; v++) {
            int c = (unsigned char)*v;
            if (c == '%' && hexv(v[1]) >= 0 && hexv(v[2]) >= 0) {
                c = hexv(v[1]) * 16 + hexv(v[2]);
                v += 2;
            }
            if ((c < 0x20 && c != '\t') || c == 0x7f || o + 1 >= sizeof dec) {
                ok = 0;
                break;
            }
            dec[o++] = (char)c;
        }
        dec[o] = 0;
        if (!ok || !header_name_ok(k) || strlen(k) >= sizeof hs->key[0])
            continue;
        for (i = 0; i < hs->n; i++)
            if (strcasecmp(hs->key[i], k) == 0)
                break;
        if (i == hs->n) {
            if (hs->n == NVDS_OTEL_MAX_HEADERS)
                continue;
            hs->n++;
        }
        snprintf(hs->key[i], sizeof hs->key[i], "%s", k);
        snprintf(hs->val[i], sizeof hs->val[i], "%s", dec);
    }
    free(copy);
}

static char *format_headers(const struct HeaderSet *hs)
{
    size_t cap = 1, off = 0;
    char *out;
    int i;

    if (!hs->n)
        return NULL;
    for (i = 0; i < hs->n; i++)
        cap += strlen(hs->key[i]) + strlen(hs->val[i]) + 4;
    out = malloc(cap);
    if (!out)
        return NULL;
    out[0] = 0;
    for (i = 0; i < hs->n; i++)
        off += (size_t)snprintf(out + off, cap - off, "%s: %s\r\n", hs->key[i], hs->val[i]);
    return out;
}

/* Resolve endpoint, interval, names and headers from cfg + environment. */
static void configure_otlp(NvDsOtel *ctx, const NvDsOtelConfig *cfg)
{
    const char *env_svc = env_nonempty("OTEL_SERVICE_NAME");
    const char *svc = "deepstream";
    struct HeaderSet *hs;
    int interval = cfg && cfg->export_interval_ms > 0 ? cfg->export_interval_ms : 0;

    if (cfg && cfg->service_name && cfg->service_name[0])
        svc = cfg->service_name;
    else if (env_svc)
        svc = env_svc;
    snprintf(ctx->service_name, sizeof ctx->service_name, "%s", svc);
    /* DS: m_provider->GetMeter(OTEL_SERVICE_NAME ?: "app-meter", "1.0.0") */
    snprintf(ctx->scope_name, sizeof ctx->scope_name, "%s", env_svc ? env_svc : "app-meter");

    hs = calloc(1, sizeof *hs);
    if (hs) {
        parse_headers(hs, getenv("OTEL_EXPORTER_OTLP_HEADERS"));
        parse_headers(hs, getenv("OTEL_EXPORTER_OTLP_METRICS_HEADERS"));
        ctx->otlp_headers = format_headers(hs);
        free(hs);
    }

    if (cfg && cfg->otlp_endpoint && cfg->otlp_endpoint[0]) {
        (void)set_endpoint(ctx, cfg->otlp_endpoint, 1);
    }
    else if (env_is("RTVI_ENABLE_OTEL", "true", "1") || env_is("OTEL_SDK_DISABLED", "false", "0")) {
        const char *exporter = getenv("OTEL_METRICS_EXPORTER");
        const char *ep;
        if (exporter && strcmp(exporter, "none") == 0)
            return;
        if (exporter && strcmp(exporter, "console") == 0)
            ctx->console_mode = 1;
        else if ((ep = env_nonempty("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT")) != NULL)
            (void)set_endpoint(ctx, ep, 0);
        else if ((ep = env_nonempty("OTEL_EXPORTER_OTLP_ENDPOINT")) != NULL)
            (void)set_endpoint(ctx, ep, 1);
        else if (!ctx->console_mode)
            (void)set_endpoint(ctx, NVDS_OTEL_DEFAULT_URL, 0);
        if (!interval) {
            const char *iv = getenv("OTEL_METRIC_EXPORT_INTERVAL");
            interval = iv ? atoi(iv) : 0;
            if (interval <= 0)
                interval = NVDS_OTEL_DEFAULT_INTERVAL_MS;
        }
    }
    if (!ctx->otlp_url[0] && !ctx->console_mode)
        return;
    ctx->interval_ms = interval;
    /* DS reader: export_timeout = interval / 2, within the exporter timeout. */
    ctx->timeout_ms = NVDS_OTEL_EXPORT_TIMEOUT_MS;
    if (interval > 0 && interval / 2 < ctx->timeout_ms)
        ctx->timeout_ms = interval / 2 > 10 ? interval / 2 : 10;
}

/* -------------------------------------------------------------- OTLP JSON */

struct Buf {
    char *p;
    size_t len;
    size_t cap;
    int oom;
};

static void bput(struct Buf *b, const char *s, size_t n)
{
    if (b->oom)
        return;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        char *t;
        while (b->len + n + 1 > cap)
            cap *= 2;
        t = realloc(b->p, cap);
        if (!t) {
            b->oom = 1;
            return;
        }
        b->p = t;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void bs(struct Buf *b, const char *s)
{
    bput(b, s, strlen(s));
}

static void bf(struct Buf *b, const char *fmt, ...)
{
    char tmp[128];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    /* Static callers only format scalars (int64, double, \uXXXX) well under 128 bytes. */
    bput(b, tmp, (size_t)n);
}

/* JSON string literal (RFC 8259 escaping). */
static void bstr(struct Buf *b, const char *s)
{
    bs(b, "\"");
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"')
            bs(b, "\\\"");
        else if (c == '\\')
            bs(b, "\\\\");
        else if (c == '\n')
            bs(b, "\\n");
        else if (c == '\r')
            bs(b, "\\r");
        else if (c == '\t')
            bs(b, "\\t");
        else if (c < 0x20)
            bf(b, "\\u%04x", c);
        else
            bput(b, (const char *)&c, 1);
    }
    bs(b, "\"");
}

/* proto3 JSON double: shortest round-trip form; NaN/Infinity as strings. */
static void bdouble(struct Buf *b, double v)
{
    char tmp[40];
    int prec;

    if (isnan(v)) {
        bs(b, "\"NaN\"");
        return;
    }
    if (isinf(v)) {
        bs(b, v > 0 ? "\"Infinity\"" : "\"-Infinity\"");
        return;
    }
    for (prec = 15; prec <= 17; prec++) {
        snprintf(tmp, sizeof tmp, "%.*g", prec, v);
        if (strtod(tmp, NULL) == v)
            break;
    }
    bs(b, tmp);
}

static void battr(struct Buf *b, int first, const char *key, const char *val)
{
    if (!first)
        bs(b, ",");
    bs(b, "{\"key\":");
    bstr(b, key);
    bs(b, ",\"value\":{\"stringValue\":");
    bstr(b, val);
    bs(b, "}}");
}

struct Point {
    int is_int;
    double d;
    int64_t i;
};

/* One NumberDataPoint; attrs is a NULL-terminated key/value list. */
static void bpoint(struct Buf *b, int *npts, uint64_t ts, struct Point v, const char *const *attrs)
{
    int first = 1;

    if ((*npts)++)
        bs(b, ",");
    bs(b, "{\"attributes\":[");
    for (; attrs[0]; attrs += 2, first = 0)
        battr(b, first, attrs[0], attrs[1]);
    bf(b, "],\"timeUnixNano\":\"%llu\",", (unsigned long long)ts);
    if (v.is_int) {
        bf(b, "\"asInt\":\"%lld\"}", (long long)v.i);
    }
    else {
        bs(b, "\"asDouble\":");
        bdouble(b, v.d);
        bs(b, "}");
    }
}

static void metric_open(struct Buf *b, int *nmetrics, const char *name, const char *desc,
                        const char *unit)
{
    if ((*nmetrics)++)
        bs(b, ",");
    bs(b, "{\"name\":");
    bstr(b, name);
    bs(b, ",\"description\":");
    bstr(b, desc);
    bs(b, ",\"unit\":");
    bstr(b, unit);
    bs(b, ",\"gauge\":{\"dataPoints\":[");
}

static void metric_close(struct Buf *b)
{
    bs(b, "]}}");
}

enum { PS_FPS, PS_LATENCY, PS_FRAME };

/* One per-stream instrument; removed streams report -1 (DS inactive rule).
 * A metric with no points is left out. */
static void metric_per_stream(NvDsOtel *ctx, struct Buf *b, int *nmetrics, uint64_t ts, int which,
                              const char *name, const char *desc, const char *unit)
{
    size_t mark = b->len;
    int saved = *nmetrics, npts = 0, i;

    metric_open(b, nmetrics, name, desc, unit);
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++) {
        const struct StreamRow *r = &ctx->streams[i];
        struct Point v = {which == PS_FRAME, -1.0, -1};
        char sid[32];
        const char *attrs[7];

        if (!r->used)
            continue;
        if (!r->removed) {
            if (which == PS_FPS && r->fps_set)
                v.d = r->fps;
            else if (which == PS_LATENCY && r->latency_set)
                v.d = r->latency_ms;
            else if (which == PS_FRAME && r->frames_set)
                v.i = r->frames;
            else
                continue;
        }
        snprintf(sid, sizeof sid, "source_%d", r->source_id);
        attrs[0] = "source_id";
        attrs[1] = sid;
        attrs[2] = "sensor_name";
        attrs[3] = r->sensor_name;
        attrs[4] = "sensor_id";
        attrs[5] = r->sensor_id;
        attrs[6] = NULL;
        bpoint(b, &npts, ts, v, attrs);
    }
    if (!npts) {
        b->len = mark;
        if (b->p)
            b->p[mark] = 0;
        *nmetrics = saved;
        return;
    }
    metric_close(b);
}

static uint64_t now_unix_nano(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Collect one ExportMetricsServiceRequest into b (caller frees b->p).
 * Removed streams are reported once (-1) and then released. */
static int build_otlp_json(NvDsOtel *ctx, struct Buf *b)
{
    static const char *const sys_type[4] = {"ram_memory_gb", "cpu_utilization", "gpu_memory_gb",
                                            "gpu_utilization"};
    uint64_t ts = now_unix_nano();
    int nmetrics = 0, npts = 0, i, active = 0;

    pthread_mutex_lock(&ctx->mu);
    bs(b, "{\"resourceMetrics\":[{\"resource\":{\"attributes\":[");
    battr(b, 1, "service.name", ctx->service_name);
    bs(b, "]},\"scopeMetrics\":[{\"scope\":{\"name\":");
    bstr(b, ctx->scope_name);
    bs(b, ",\"version\":\"1.0.0\"},\"metrics\":[");

    metric_per_stream(ctx, b, &nmetrics, ts, PS_FPS, "stream_fps", "Frames per second per source",
                      "fps");
    metric_per_stream(ctx, b, &nmetrics, ts, PS_LATENCY, "stream_latency",
                      "Stream latency per source", "ms");
    metric_per_stream(ctx, b, &nmetrics, ts, PS_FRAME, "stream_frame_number",
                      "Stream frame number per source", "");

    {
        const int set[4] = {ctx->ram_set, ctx->cpu_set, ctx->gpu_mem_set, ctx->gpu_set};
        const double val[4] = {ctx->ram_memory_gb, ctx->cpu_utilization, ctx->gpu_memory_gb,
                               ctx->gpu_utilization};
        if (set[0] || set[1] || set[2] || set[3]) {
            metric_open(b, &nmetrics, "system_metrics", "System metrics", "metrics");
            for (i = 0; i < 4; i++) {
                struct Point v = {0, val[i], 0};
                const char *attrs[3] = {"metric_type", sys_type[i], NULL};
                if (set[i])
                    bpoint(b, &npts, ts, v, attrs);
            }
            metric_close(b);
        }
    }

    /* DS observes stream_count every cycle: explicit value, else active rows. */
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++)
        active += row_active(&ctx->streams[i]);
    {
        struct Point v = {1, 0, ctx->stream_count_set ? ctx->stream_count : active};
        const char *attrs[3] = {"metric_type", "stream_count", NULL};
        npts = 0;
        metric_open(b, &nmetrics, "stream_count", "Stream count", "count");
        bpoint(b, &npts, ts, v, attrs);
        metric_close(b);
    }
    bs(b, "]}]}]}");

    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++)
        if (ctx->streams[i].used && ctx->streams[i].removed)
            memset(&ctx->streams[i], 0, sizeof ctx->streams[i]);
    pthread_mutex_unlock(&ctx->mu);
    return b->oom ? -1 : 0;
}

/* ------------------------------------------------------------- OTLP/HTTP */

static int connect_timeout(const struct addrinfo *ai, int timeout_ms)
{
    int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
    int flags, err = 0;
    socklen_t elen = sizeof err;
    struct pollfd pfd;

    if (fd < 0)
        return -1;
    flags = fcntl(fd, F_GETFL, 0);
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
        if (errno != EINPROGRESS) {
            close(fd);
            return -1;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, timeout_ms) != 1 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0 || err) {
            close(fd);
            return -1;
        }
    }
    (void)fcntl(fd, F_SETFL, flags);
    return fd;
}

static int send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Handshake only. HTTP is written later, and only after this returns non-NULL.
 * A failed verify or a missing trust anchor returns NULL with the fd still
 * open; the caller closes it and does not fall back to plaintext. */
static SSL *tls_handshake(int fd, const NvDsOtel *ctx)
{
    SSL_CTX *c;
    SSL *ssl;
    X509_VERIFY_PARAM *param;
    struct in_addr a4;
    struct in6_addr a6;
    int ip;

    c = SSL_CTX_new(TLS_client_method());
    if (!c)
        return NULL;
    SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
    SSL_CTX_set_verify(c, SSL_VERIFY_PEER, NULL);
    if (ctx->otlp_ca_file[0]) {
        if (SSL_CTX_load_verify_locations(c, ctx->otlp_ca_file, NULL) != 1) {
            SSL_CTX_free(c);
            return NULL;
        }
    }
    else if (SSL_CTX_set_default_verify_paths(c) != 1) {
        SSL_CTX_free(c);
        return NULL;
    }
    ssl = SSL_new(c);
    SSL_CTX_free(c);
    if (!ssl)
        return NULL;
    SSL_set_fd(ssl, fd);
    if (SSL_set_tlsext_host_name(ssl, ctx->otlp_host) != 1) {
        SSL_free(ssl);
        return NULL;
    }
    param = SSL_get0_param(ssl);
    ip = inet_pton(AF_INET, ctx->otlp_host, &a4) == 1 ||
         inet_pton(AF_INET6, ctx->otlp_host, &a6) == 1;
    if (ip) {
        if (X509_VERIFY_PARAM_set1_ip_asc(param, ctx->otlp_host) != 1) {
            SSL_free(ssl);
            return NULL;
        }
    }
#if OPENSSL_VERSION_MAJOR >= 4
    /* OpenSSL 4.0 deprecates SSL_set1_host; SSL_set1_dnsname is its replacement. */
    else if (SSL_set1_dnsname(ssl, ctx->otlp_host) != 1) {
#else
    else if (SSL_set1_host(ssl, ctx->otlp_host) != 1) {
#endif
        SSL_free(ssl);
        return NULL;
    }
    ERR_clear_error();
    if (SSL_connect(ssl) != 1) {
        SSL_free(ssl);
        return NULL;
    }
    return ssl;
}

static int io_write(int fd, SSL *ssl, const char *p, size_t n)
{
    if (!ssl)
        return send_all(fd, p, n);
    while (n) {
        int chunk = n > 1 << 20 ? 1 << 20 : (int)n;
        int w = SSL_write(ssl, p, chunk);
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int io_read(int fd, SSL *ssl, char *p, size_t n)
{
    if (!ssl) {
        ssize_t r = recv(fd, p, n, 0);
        return r < 0 ? -1 : (int)r;
    }
    {
        int r = SSL_read(ssl, p, n > 1 << 20 ? 1 << 20 : (int)n);
        return r < 0 ? -1 : r;
    }
}

static int post_json(NvDsOtel *ctx, const char *body, size_t body_len)
{
    struct addrinfo hints, *res = NULL, *ai;
    struct timeval tv;
    char hdr[1024], resp[256];
    size_t off = 0;
    int fd = -1, n, status = 0, v6 = strchr(ctx->otlp_host, ':') != NULL;
    SSL *ssl = NULL;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(ctx->otlp_host, ctx->otlp_port, &hints, &res) != 0)
        return -1;
    for (ai = res; ai && fd < 0; ai = ai->ai_next)
        fd = connect_timeout(ai, ctx->timeout_ms);
    freeaddrinfo(res);
    if (fd < 0)
        return -1;
    tv.tv_sec = ctx->timeout_ms / 1000;
    tv.tv_usec = (ctx->timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (ctx->otlp_tls) {
        ssl = tls_handshake(fd, ctx);
        if (!ssl) {
            close(fd);
            return -1;
        }
    }
    n = snprintf(hdr, sizeof hdr,
                 "POST %s HTTP/1.1\r\nHost: %s%s%s:%s\r\nContent-Type: application/json\r\n"
                 "Content-Length: %zu\r\n",
                 ctx->otlp_path, v6 ? "[" : "", ctx->otlp_host, v6 ? "]" : "", ctx->otlp_port,
                 body_len);
    if (n <= 0 || (size_t)n >= sizeof hdr || io_write(fd, ssl, hdr, (size_t)n) != 0 ||
        (ctx->otlp_headers &&
         io_write(fd, ssl, ctx->otlp_headers, strlen(ctx->otlp_headers)) != 0) ||
        io_write(fd, ssl, "Connection: close\r\n\r\n", 21) != 0 ||
        io_write(fd, ssl, body, body_len) != 0) {
        if (ssl)
            SSL_free(ssl);
        close(fd);
        return -1;
    }
    memset(resp, 0, sizeof resp);
    while (off + 1 < sizeof resp && !strstr(resp, "\r\n")) {
        int r = io_read(fd, ssl, resp + off, sizeof resp - 1 - off);
        if (r <= 0)
            break;
        off += (size_t)r;
    }
    if (ssl)
        SSL_free(ssl);
    close(fd);
    if (strncmp(resp, "HTTP/1.", 7) == 0) {
        const char *sp = strchr(resp, ' ');
        status = sp ? atoi(sp + 1) : 0;
    }
    return (status >= 200 && status < 300) ? 0 : -1;
}

/* One collect + export. No retry: DS's opentelemetry-cpp build leaves
 * WITH_OTLP_RETRY_PREVIEW off, so a failed batch is dropped. */
static int export_once(NvDsOtel *ctx)
{
    struct Buf b = {0};
    int rc = -1;
    int did = 0;

    if (build_otlp_json(ctx, &b) != 0) {
        free(b.p);
        return -1;
    }
    if (ctx->console_mode) {
        if (!b.p || !b.len || fwrite(b.p, 1, b.len, stdout) != b.len ||
            fputc('\n', stdout) == EOF) {
            free(b.p);
            return -1;
        }
        fflush(stdout);
        rc = 0;
        did = 1;
    }
    if (ctx->otlp_url[0]) {
        rc = post_json(ctx, b.p, b.len);
        did = 1;
    }
    free(b.p);
    return did ? rc : -1;
}

static void *export_thread(void *arg)
{
    NvDsOtel *ctx = arg;

    pthread_mutex_lock(&ctx->exp_mu);
    while (!ctx->exp_stop) {
        struct timespec dl;
        int rc = 0;
        clock_gettime(CLOCK_MONOTONIC, &dl);
        dl.tv_sec += ctx->interval_ms / 1000;
        dl.tv_nsec += (long)(ctx->interval_ms % 1000) * 1000000L;
        if (dl.tv_nsec >= 1000000000L) {
            dl.tv_sec++;
            dl.tv_nsec -= 1000000000L;
        }
        while (!ctx->exp_stop && rc != ETIMEDOUT)
            rc = pthread_cond_timedwait(&ctx->exp_cv, &ctx->exp_mu, &dl);
        if (ctx->exp_stop)
            break;
        pthread_mutex_unlock(&ctx->exp_mu);
        (void)export_once(ctx);
        pthread_mutex_lock(&ctx->exp_mu);
    }
    pthread_mutex_unlock(&ctx->exp_mu);
    /* PeriodicExportingMetricReader: one last collect + export on shutdown. */
    (void)export_once(ctx);
    return NULL;
}

static int start_exporter(NvDsOtel *ctx)
{
    pthread_condattr_t ca;

    pthread_mutex_init(&ctx->exp_mu, NULL);
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&ctx->exp_cv, &ca);
    pthread_condattr_destroy(&ca);
    if (pthread_create(&ctx->exp_thread, NULL, export_thread, ctx) != 0) {
        pthread_cond_destroy(&ctx->exp_cv);
        pthread_mutex_destroy(&ctx->exp_mu);
        return -1;
    }
    ctx->exp_running = 1;
    return 0;
}

static void stop_exporter(NvDsOtel *ctx)
{
    if (!ctx->exp_running)
        return;
    pthread_mutex_lock(&ctx->exp_mu);
    ctx->exp_stop = 1;
    pthread_cond_signal(&ctx->exp_cv);
    pthread_mutex_unlock(&ctx->exp_mu);
    pthread_join(ctx->exp_thread, NULL);
    pthread_cond_destroy(&ctx->exp_cv);
    pthread_mutex_destroy(&ctx->exp_mu);
    ctx->exp_running = 0;
}

const char *nvds_otel_otlp_endpoint(const NvDsOtel *ctx)
{
    return ctx ? ctx->otlp_url : "";
}

int nvds_otel_export_otlp(NvDsOtel *ctx)
{
    if (!ctx || ctx->otlp_disabled)
        return -1;
    if (!ctx->otlp_url[0] && !ctx->console_mode)
        return -1;
    return export_once(ctx);
}

void nvds_otel_mark_streams_stale(NvDsOtel *ctx)
{
    int i;

    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mu);
    for (i = 0; i < NVDS_OTEL_MAX_STREAMS; i++)
        if (ctx->streams[i].used)
            ctx->streams[i].removed = 1;
    pthread_mutex_unlock(&ctx->mu);
}

int nvds_otel_reconfigure(NvDsOtel *ctx, int refresh_ms, const char *url)
{
    if (!ctx)
        return -1;
    stop_exporter(ctx);
    if (refresh_ms < 0) {
        ctx->otlp_url[0] = 0;
        ctx->otlp_tls = 0;
        ctx->otlp_ca_file[0] = 0;
        ctx->console_mode = 0;
        ctx->interval_ms = 0;
        ctx->otlp_disabled = 1;
        return 0;
    }
    ctx->otlp_disabled = 0;
    if (url && url[0]) {
        if (set_endpoint(ctx, url, 1) != 0)
            return -1;
    }
    else if (!ctx->otlp_url[0] && !ctx->console_mode) {
        (void)set_endpoint(ctx, NVDS_OTEL_DEFAULT_URL, 0);
    }
    ctx->interval_ms = refresh_ms;
    ctx->timeout_ms = NVDS_OTEL_EXPORT_TIMEOUT_MS;
    if (refresh_ms > 0 && refresh_ms / 2 < ctx->timeout_ms)
        ctx->timeout_ms = refresh_ms / 2 > 10 ? refresh_ms / 2 : 10;
    if ((ctx->otlp_url[0] || ctx->console_mode) && ctx->interval_ms > 0)
        return start_exporter(ctx);
    return 0;
}
