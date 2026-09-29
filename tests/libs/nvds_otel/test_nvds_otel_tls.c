/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #382 G10–G11. Expectations from the OTLP exporter spec and DS's
 * X-Refresh-Period follow-up, not from the implementation:
 *   - https:// performs a TLS handshake. Trust is
 *     OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE, else
 *     OTEL_EXPORTER_OTLP_CERTIFICATE. A missing file or a peer that does
 *     not chain to that trust anchor fails the export. HTTP bytes are not
 *     written unless the handshake succeeds (a TLS-only peer that completes
 *     an HTTP POST is the proof; a raw TCP peer must not see "POST").
 *   - OTEL_METRICS_EXPORTER=console writes the metrics document to stdout.
 *   - OTEL_METRICS_EXPORTER=none still disables export.
 *   - An http:// endpoint remains the default when no exporter is selected.
 */
#define _GNU_SOURCE
#include "nvds_otel.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void clear_env(void)
{
    unsetenv("RTVI_ENABLE_OTEL");
    unsetenv("OTEL_SDK_DISABLED");
    unsetenv("OTEL_METRICS_EXPORTER");
    unsetenv("OTEL_METRIC_EXPORT_INTERVAL");
    unsetenv("OTEL_SERVICE_NAME");
    unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT");
    unsetenv("OTEL_EXPORTER_OTLP_HEADERS");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_HEADERS");
    unsetenv("OTEL_EXPORTER_OTLP_CERTIFICATE");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE");
}

static int gen_cert(const char *dir, const char *name)
{
    char cmd[1024];
    snprintf(cmd, sizeof cmd,
             "openssl req -x509 -newkey rsa:2048 -keyout '%s/%s.key' -out '%s/%s.pem' "
             "-days 1 -nodes -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 "
             ">/dev/null 2>&1",
             dir, name, dir, name);
    return system(cmd) == 0 ? 0 : -1;
}

struct TlsSink {
    int listen_fd;
    int port;
    int http_ok;
    char body[16384];
    SSL_CTX *ctx;
    pthread_t th;
};

static void *tls_sink_thread(void *arg)
{
    struct TlsSink *s = arg;
    struct sockaddr_in peer;
    socklen_t plen = sizeof peer;
    int fd = accept(s->listen_fd, (struct sockaddr *)&peer, &plen);
    SSL *ssl;
    char buf[16384];
    size_t have = 0;
    struct timeval tv;

    if (fd < 0)
        return NULL;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ssl = SSL_new(s->ctx);
    if (!ssl) {
        close(fd);
        return NULL;
    }
    SSL_set_fd(ssl, fd);
    if (SSL_accept(ssl) != 1) {
        SSL_free(ssl);
        close(fd);
        return NULL;
    }
    while (have + 1 < sizeof buf) {
        int r = SSL_read(ssl, buf + have, (int)(sizeof buf - 1 - have));
        const char *cl;
        long need;
        if (r <= 0)
            break;
        have += (size_t)r;
        buf[have] = 0;
        if (!strstr(buf, "\r\n\r\n"))
            continue;
        cl = strcasestr(buf, "Content-Length:");
        need = cl ? strtol(cl + 15, NULL, 10) : 0;
        if ((char *)strstr(buf, "\r\n\r\n") + 4 + (need > 0 ? need : 0) <= buf + have)
            break;
    }
    buf[have] = 0;
    if (strncmp(buf, "POST ", 5) == 0) {
        const char *b = strstr(buf, "\r\n\r\n");
        s->http_ok = 1;
        if (b)
            snprintf(s->body, sizeof s->body, "%s", b + 4);
    }
    SSL_write(ssl, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", 56);
    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(fd);
    return NULL;
}

static int tls_sink_start(struct TlsSink *s, const char *cert, const char *key)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;

    memset(s, 0, sizeof *s);
    s->ctx = SSL_CTX_new(TLS_server_method());
    if (!s->ctx)
        return -1;
    SSL_CTX_set_min_proto_version(s->ctx, TLS1_2_VERSION);
    if (SSL_CTX_use_certificate_file(s->ctx, cert, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(s->ctx, key, SSL_FILETYPE_PEM) != 1)
        return -1;
    s->listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s->listen_fd < 0)
        return -1;
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(s->listen_fd, 1) < 0 ||
        getsockname(s->listen_fd, (struct sockaddr *)&addr, &alen) < 0)
        return -1;
    s->port = ntohs(addr.sin_port);
    if (pthread_create(&s->th, NULL, tls_sink_thread, s) != 0)
        return -1;
    return 0;
}

static void tls_sink_stop(struct TlsSink *s)
{
    shutdown(s->listen_fd, SHUT_RDWR);
    pthread_join(s->th, NULL);
    close(s->listen_fd);
    SSL_CTX_free(s->ctx);
}

struct RawSink {
    int listen_fd;
    int port;
    int n;
    unsigned char first[8];
    pthread_t th;
};

static void *raw_thread(void *arg)
{
    struct RawSink *s = arg;
    struct pollfd pfd = {.fd = s->listen_fd, .events = POLLIN, .revents = 0};
    int fd;

    if (poll(&pfd, 1, 1500) != 1)
        return NULL;
    fd = accept(s->listen_fd, NULL, NULL);
    if (fd < 0)
        return NULL;
    s->n = (int)recv(fd, s->first, sizeof s->first, 0);
    if (s->n < 0)
        s->n = 0;
    close(fd);
    return NULL;
}

static int raw_start(struct RawSink *s)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;

    memset(s, 0, sizeof *s);
    s->listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s->listen_fd < 0)
        return -1;
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(s->listen_fd, 1) < 0 ||
        getsockname(s->listen_fd, (struct sockaddr *)&addr, &alen) < 0)
        return -1;
    s->port = ntohs(addr.sin_port);
    return pthread_create(&s->th, NULL, raw_thread, s);
}

static NvDsOtel *start_ep(const char *url)
{
    NvDsOtelConfig cfg = {0};
    NvDsOtel *ctx = NULL;
    cfg.bind_host = "127.0.0.1";
    cfg.bind_port = 0;
    cfg.otlp_endpoint = url;
    cfg.service_name = "otel-tls";
    if (nvds_otel_start(&cfg, &ctx) != 0)
        return NULL;
    nvds_otel_set_stream_fps(ctx, 2, 19.25);
    return ctx;
}

static void test_https_roundtrip(const char *dir)
{
    struct TlsSink sink;
    NvDsOtel *ctx;
    char cert[512], key[512], url[128];
    const char *ep;

    snprintf(cert, sizeof cert, "%s/good.pem", dir);
    snprintf(key, sizeof key, "%s/good.key", dir);
    CHECK(tls_sink_start(&sink, cert, key) == 0, "tls listener");
    snprintf(url, sizeof url, "https://127.0.0.1:%d/v1/metrics", sink.port);
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", cert, 1);
    ctx = start_ep(url);
    CHECK(ctx != NULL, "https start");
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && strncmp(ep, "https://", 8) == 0, "endpoint keeps https");
    CHECK(nvds_otel_export_otlp(ctx) == 0, "https export");
    tls_sink_stop(&sink);
    CHECK(sink.http_ok == 1, "TLS peer received HTTP POST");
    CHECK(strstr(sink.body, "stream_fps") != NULL, "posted stream_fps");
    CHECK(strstr(sink.body, "19.25") != NULL, "posted fps value");
    nvds_otel_stop(ctx);
    clear_env();
}

static void test_wrong_and_missing_cert(const char *dir)
{
    struct TlsSink sink;
    struct RawSink raw;
    NvDsOtel *ctx;
    char good[512], bad[512], key[512], url[160];
    const char *ep;

    snprintf(good, sizeof good, "%s/good.pem", dir);
    snprintf(bad, sizeof bad, "%s/bad.pem", dir);
    snprintf(key, sizeof key, "%s/good.key", dir);

    CHECK(tls_sink_start(&sink, good, key) == 0, "tls listener for wrong cert");
    snprintf(url, sizeof url, "https://127.0.0.1:%d/v1/metrics", sink.port);
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", bad, 1);
    ctx = start_ep(url);
    CHECK(ctx != NULL, "wrong-cert start");
    CHECK(nvds_otel_export_otlp(ctx) != 0, "wrong cert fails closed");
    tls_sink_stop(&sink);
    CHECK(sink.http_ok == 0, "wrong cert delivered no HTTP POST");
    nvds_otel_stop(ctx);
    clear_env();

    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", "/no/such/otel-ca.pem", 1);
    snprintf(url, sizeof url, "https://127.0.0.1:9/v1/metrics");
    ctx = start_ep(url);
    CHECK(ctx != NULL, "missing-cert start");
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && ep[0] == 0, "missing certificate file disables export");
    CHECK(nvds_otel_export_otlp(ctx) != 0, "missing cert export fails");
    nvds_otel_stop(ctx);
    clear_env();

    CHECK(raw_start(&raw) == 0, "raw listener");
    snprintf(url, sizeof url, "https://127.0.0.1:%d/v1/metrics", raw.port);
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", good, 1);
    ctx = start_ep(url);
    CHECK(ctx != NULL, "plaintext-probe start");
    CHECK(nvds_otel_export_otlp(ctx) != 0, "non-TLS peer fails the handshake");
    pthread_join(raw.th, NULL);
    close(raw.listen_fd);
    CHECK(raw.n < 4 || memcmp(raw.first, "POST", 4) != 0, "https did not send plaintext HTTP");
    nvds_otel_stop(ctx);
    clear_env();
}

static void test_metrics_cert_wins(const char *dir)
{
    struct TlsSink sink;
    NvDsOtel *ctx;
    char good[512], bad[512], key[512], url[128];

    snprintf(good, sizeof good, "%s/good.pem", dir);
    snprintf(bad, sizeof bad, "%s/bad.pem", dir);
    snprintf(key, sizeof key, "%s/good.key", dir);
    CHECK(tls_sink_start(&sink, good, key) == 0, "tls listener for metrics cert");
    snprintf(url, sizeof url, "https://127.0.0.1:%d/v1/metrics", sink.port);
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", bad, 1);
    setenv("OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE", good, 1);
    ctx = start_ep(url);
    CHECK(ctx != NULL, "metrics-cert start");
    CHECK(nvds_otel_export_otlp(ctx) == 0, "metrics certificate overrides generic");
    tls_sink_stop(&sink);
    CHECK(sink.http_ok == 1, "metrics certificate completed HTTP");
    nvds_otel_stop(ctx);
    clear_env();
}

static void test_https_default_port(const char *dir)
{
    NvDsOtel *ctx;
    char cert[512], url[] = "https://127.0.0.1/v1/metrics";
    const char *ep;

    snprintf(cert, sizeof cert, "%s/good.pem", dir);
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", cert, 1);
    ctx = start_ep(url);
    CHECK(ctx != NULL, "default-port start");
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && strcmp(ep, "https://127.0.0.1:443/v1/metrics") == 0, "https default port 443");
    nvds_otel_stop(ctx);
    clear_env();
}

static void test_console_and_none(void)
{
    NvDsOtelConfig cfg = {0};
    NvDsOtel *ctx = NULL;
    int sp[2], saved, n;
    char buf[8192];
    const char *ep;

    clear_env();
    setenv("RTVI_ENABLE_OTEL", "1", 1);
    setenv("OTEL_METRICS_EXPORTER", "none", 1);
    cfg.bind_host = "127.0.0.1";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "none start");
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && ep[0] == 0, "none stays disabled");
    CHECK(nvds_otel_export_otlp(ctx) != 0, "none export fails");
    nvds_otel_stop(ctx);
    clear_env();

    setenv("RTVI_ENABLE_OTEL", "true", 1);
    setenv("OTEL_METRICS_EXPORTER", "console", 1);
    setenv("OTEL_METRIC_EXPORT_INTERVAL", "60000", 1);
    cfg.service_name = "console-svc";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "console start");
    nvds_otel_set_stream_fps(ctx, 4, 19.25);
    CHECK(pipe(sp) == 0, "pipe");
    saved = dup(STDOUT_FILENO);
    CHECK(saved >= 0, "dup stdout");
    CHECK(dup2(sp[1], STDOUT_FILENO) == STDOUT_FILENO, "redirect stdout");
    close(sp[1]);
    CHECK(nvds_otel_export_otlp(ctx) == 0, "console export");
    fflush(stdout);
    CHECK(dup2(saved, STDOUT_FILENO) == STDOUT_FILENO, "restore stdout");
    close(saved);
    memset(buf, 0, sizeof buf);
    n = (int)read(sp[0], buf, sizeof buf - 1);
    close(sp[0]);
    CHECK(n > 0, "console wrote bytes");
    CHECK(strstr(buf, "stream_fps") != NULL, "console document names stream_fps");
    CHECK(strstr(buf, "19.25") != NULL, "console document has the fps value");
    CHECK(strstr(buf, "POST ") == NULL, "console output is not an HTTP request");
    nvds_otel_stop(ctx);
    clear_env();

    setenv("RTVI_ENABLE_OTEL", "1", 1);
    cfg.service_name = NULL;
    cfg.otlp_endpoint = NULL;
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "default http start");
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && strcmp(ep, "http://localhost:4318/v1/metrics") == 0, "http remains the default");
    nvds_otel_stop(ctx);
    clear_env();
}

int main(void)
{
    char dir[] = "/tmp/nvds-otel-tls-XXXXXX";

    if (!mkdtemp(dir)) {
        fprintf(stderr, "FAIL mkdtemp: %s\n", strerror(errno));
        return 1;
    }
    if (gen_cert(dir, "good") != 0 || gen_cert(dir, "bad") != 0) {
        fprintf(stderr, "FAIL openssl req\n");
        return 1;
    }
    test_https_default_port(dir);
    test_https_roundtrip(dir);
    test_wrong_and_missing_cert(dir);
    test_metrics_cert_wins(dir);
    test_console_and_none();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_otel_tls: ok\n");
    return 0;
}
