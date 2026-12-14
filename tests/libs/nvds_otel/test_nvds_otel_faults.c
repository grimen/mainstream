/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for libnvds_otel:
 * NULL/bounds guards, Prometheus scrape of system metrics and malformed HTTP,
 * bind/socket/getsockname/poll/accept/pthread_create/OOM faults, OTLP endpoint
 * (IPv6, invalid port, overlong path/CA), header parsing limits, console write
 * failure, TCP connect/send/read faults, and OpenSSL TLS handshake/write faults.
 */
#define _GNU_SOURCE
#include "nvds_otel.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- Fault wrappers ----------------------------------------------------- */

static _Atomic int g_fail_calloc = 0;
static _Atomic int g_fail_malloc = 0;
static _Atomic int g_fail_realloc = 0;
static _Atomic int g_fail_strdup = 0;
static _Atomic int g_fail_socket = 0;
static _Atomic int g_fail_connect = 0;
static _Atomic int g_fail_getsockname = 0;
static _Atomic int g_poll_mode = 0; /* 1=EINTR, 2=EBADF */
static _Atomic int g_poll_hits = 0;
static _Atomic int g_fail_accept = 0;
static _Atomic int g_send_mode = 0; /* 1=EINTR once then real, 2=EPIPE */
static _Atomic int g_fail_getaddrinfo = 0;
static _Atomic int g_fail_pthread_at = 0;
static _Atomic int g_fail_fwrite_stdout = 0;

static _Atomic int g_fail_ssl_ctx_new = 0;
static _Atomic int g_fail_ssl_load_ca = 0;
static _Atomic int g_fail_ssl_def_ca = 0;
static _Atomic int g_fail_ssl_new = 0;
static _Atomic int g_fail_ssl_sni = 0;
static _Atomic int g_fail_ssl_ip = 0;
static _Atomic int g_fail_ssl_host = 0;
static _Atomic int g_fake_ssl_connect = 0;
static _Atomic int g_fail_ssl_write = 0;

void *__real_calloc(size_t nm, size_t sz);
void *__wrap_calloc(size_t nm, size_t sz)
{
    if (atomic_exchange(&g_fail_calloc, 0))
        return NULL;
    return __real_calloc(nm, sz);
}

void *__real_malloc(size_t sz);
void *__wrap_malloc(size_t sz)
{
    if (atomic_exchange(&g_fail_malloc, 0))
        return NULL;
    return __real_malloc(sz);
}

void *__real_realloc(void *p, size_t sz);
void *__wrap_realloc(void *p, size_t sz)
{
    if (atomic_exchange(&g_fail_realloc, 0))
        return NULL;
    return __real_realloc(p, sz);
}

char *__real_strdup(const char *s);
char *__wrap_strdup(const char *s)
{
    if (atomic_exchange(&g_fail_strdup, 0))
        return NULL;
    return __real_strdup(s);
}

int __real_socket(int d, int t, int p);
int __wrap_socket(int d, int t, int p)
{
    if (atomic_exchange(&g_fail_socket, 0)) {
        errno = EMFILE;
        return -1;
    }
    return __real_socket(d, t, p);
}

int __real_connect(int fd, const struct sockaddr *a, socklen_t len);
int __wrap_connect(int fd, const struct sockaddr *a, socklen_t len)
{
    if (atomic_exchange(&g_fail_connect, 0)) {
        errno = ECONNREFUSED;
        return -1;
    }
    return __real_connect(fd, a, len);
}

int __real_getsockname(int fd, struct sockaddr *a, socklen_t *len);
int __wrap_getsockname(int fd, struct sockaddr *a, socklen_t *len)
{
    if (atomic_exchange(&g_fail_getsockname, 0)) {
        errno = ENOTSOCK;
        return -1;
    }
    return __real_getsockname(fd, a, len);
}

int __real_poll(struct pollfd *fds, nfds_t nfds, int timeout);
int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    if (fds && nfds == 1 && timeout == 200) {
        int m = atomic_exchange(&g_poll_mode, 0);
        if (m == 1) {
            atomic_fetch_add(&g_poll_hits, 1);
            errno = EINTR;
            return -1;
        }
        if (m == 2) {
            atomic_fetch_add(&g_poll_hits, 1);
            errno = EBADF;
            return -1;
        }
    }
    return __real_poll(fds, nfds, timeout);
}

int __real_accept(int fd, struct sockaddr *a, socklen_t *len);
int __wrap_accept(int fd, struct sockaddr *a, socklen_t *len)
{
    if (atomic_exchange(&g_fail_accept, 0)) {
        errno = ECONNABORTED;
        return -1;
    }
    return __real_accept(fd, a, len);
}

ssize_t __real_send(int fd, const void *buf, size_t len, int flags);
ssize_t __wrap_send(int fd, const void *buf, size_t len, int flags)
{
    int m = atomic_load(&g_send_mode);
    if (m == 1) {
        atomic_store(&g_send_mode, 2);
        errno = EINTR;
        return -1;
    }
    if (m == 2) {
        atomic_store(&g_send_mode, 0);
        errno = EPIPE;
        return -1;
    }
    return __real_send(fd, buf, len, flags);
}

int __real_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                       struct addrinfo **res);
int __wrap_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                       struct addrinfo **res)
{
    if (atomic_exchange(&g_fail_getaddrinfo, 0))
        return EAI_FAIL;
    return __real_getaddrinfo(node, service, hints, res);
}

int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    int n = atomic_load(&g_fail_pthread_at);
    if (n > 0) {
        if (atomic_fetch_sub(&g_fail_pthread_at, 1) == 1)
            return EAGAIN;
    }
    return __real_pthread_create(t, a, fn, arg);
}

size_t __real_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
size_t __wrap_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    if (stream == stdout && atomic_exchange(&g_fail_fwrite_stdout, 0))
        return 0;
    return __real_fwrite(ptr, size, nmemb, stream);
}

SSL_CTX *__real_SSL_CTX_new(const SSL_METHOD *m);
SSL_CTX *__wrap_SSL_CTX_new(const SSL_METHOD *m)
{
    if (atomic_exchange(&g_fail_ssl_ctx_new, 0))
        return NULL;
    return __real_SSL_CTX_new(m);
}

int __real_SSL_CTX_load_verify_locations(SSL_CTX *ctx, const char *CAfile, const char *CApath);
int __wrap_SSL_CTX_load_verify_locations(SSL_CTX *ctx, const char *CAfile, const char *CApath)
{
    int m = atomic_load(&g_fail_ssl_load_ca);
    if (m == 1) {
        atomic_store(&g_fail_ssl_load_ca, 0);
        return 0;
    }
    if (m == 2) {
        /* Pass ca_file_usable() on call 1, fail tls_handshake() on call 2. */
        atomic_store(&g_fail_ssl_load_ca, 1);
        return 1;
    }
    return __real_SSL_CTX_load_verify_locations(ctx, CAfile, CApath);
}

int __real_SSL_CTX_set_default_verify_paths(SSL_CTX *ctx);
int __wrap_SSL_CTX_set_default_verify_paths(SSL_CTX *ctx)
{
    if (atomic_exchange(&g_fail_ssl_def_ca, 0))
        return 0;
    return __real_SSL_CTX_set_default_verify_paths(ctx);
}

SSL *__real_SSL_new(SSL_CTX *ctx);
SSL *__wrap_SSL_new(SSL_CTX *ctx)
{
    if (atomic_exchange(&g_fail_ssl_new, 0))
        return NULL;
    return __real_SSL_new(ctx);
}

long __real_SSL_ctrl(SSL *s, int cmd, long larg, void *parg);
long __wrap_SSL_ctrl(SSL *s, int cmd, long larg, void *parg)
{
    if (cmd == SSL_CTRL_SET_TLSEXT_HOSTNAME && atomic_exchange(&g_fail_ssl_sni, 0))
        return 0;
    return __real_SSL_ctrl(s, cmd, larg, parg);
}

int __real_X509_VERIFY_PARAM_set1_ip_asc(X509_VERIFY_PARAM *param, const char *ipasc);
int __wrap_X509_VERIFY_PARAM_set1_ip_asc(X509_VERIFY_PARAM *param, const char *ipasc)
{
    if (atomic_exchange(&g_fail_ssl_ip, 0))
        return 0;
    return __real_X509_VERIFY_PARAM_set1_ip_asc(param, ipasc);
}

#if OPENSSL_VERSION_MAJOR >= 4
int __real_SSL_set1_dnsname(SSL *s, const char *hostname);
int __wrap_SSL_set1_dnsname(SSL *s, const char *hostname)
{
    if (atomic_exchange(&g_fail_ssl_host, 0))
        return 0;
    return __real_SSL_set1_dnsname(s, hostname);
}
#else
int __real_SSL_set1_host(SSL *s, const char *hostname);
int __wrap_SSL_set1_host(SSL *s, const char *hostname)
{
    if (atomic_exchange(&g_fail_ssl_host, 0))
        return 0;
    return __real_SSL_set1_host(s, hostname);
}
#endif

int __real_SSL_connect(SSL *s);
int __wrap_SSL_connect(SSL *s)
{
    if (atomic_exchange(&g_fake_ssl_connect, 0))
        return 1;
    return __real_SSL_connect(s);
}

int __real_SSL_write(SSL *s, const void *buf, int num);
int __wrap_SSL_write(SSL *s, const void *buf, int num)
{
    if (atomic_exchange(&g_fail_ssl_write, 0))
        return -1;
    return __real_SSL_write(s, buf, num);
}

/* ---- Helpers ------------------------------------------------------------ */

static int raw_http(int port, const char *req, char *resp, size_t rsz)
{
    int fd = __real_socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    size_t off = 0;
    ssize_t n;

    if (fd < 0)
        return -1;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (__real_connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return -1;
    }
    if (req && req[0])
        (void)__real_send(fd, req, strlen(req), 0);
    shutdown(fd, SHUT_WR);
    if (resp && rsz) {
        resp[0] = 0;
        while (off + 1 < rsz && (n = recv(fd, resp + off, rsz - 1 - off, 0)) > 0)
            off += (size_t)n;
        resp[off] = 0;
    }
    close(fd);
    return (int)off;
}

static int make_sink_server(int *out_port)
{
    int fd = __real_socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    struct sockaddr_in a;
    socklen_t alen = sizeof a;

    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 8) != 0 ||
        __real_getsockname(fd, (struct sockaddr *)&a, &alen) != 0) {
        close(fd);
        return -1;
    }
    *out_port = ntohs(a.sin_port);
    return fd;
}

struct SinkArg {
    int lfd;
    int close_immediately;
};

static void *sink_thread(void *arg)
{
    struct SinkArg *sa = (struct SinkArg *)arg;
    for (;;) {
        int cfd = __real_accept(sa->lfd, NULL, NULL);
        if (cfd < 0)
            break;
        if (!sa->close_immediately) {
            char buf[256];
            (void)recv(cfd, buf, sizeof buf, 0);
        }
        close(cfd);
    }
    return NULL;
}

static void clear_otel_env(void)
{
    unsetenv("RTVI_ENABLE_OTEL");
    unsetenv("OTEL_SDK_DISABLED");
    unsetenv("OTEL_METRICS_EXPORTER");
    unsetenv("OTEL_EXPORTER_OTLP_ENDPOINT");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT");
    unsetenv("OTEL_EXPORTER_OTLP_HEADERS");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_HEADERS");
    unsetenv("OTEL_EXPORTER_OTLP_CERTIFICATE");
    unsetenv("OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE");
    unsetenv("OTEL_METRIC_EXPORT_INTERVAL");
    unsetenv("OTEL_SERVICE_NAME");
}

/* ---- Tests -------------------------------------------------------------- */

static void test_null_guards_and_streams(void)
{
    NvDsOtel *ctx = NULL;
    NvDsOtelConfig cfg = {0};
    char resp[8192];

    /* NULL ctx on every public setter/control API. */
    nvds_otel_set_stream_fps(NULL, 0, 1.0);
    nvds_otel_inc_stream_frames(NULL, 0, 1);
    nvds_otel_set_stream_frame_number(NULL, 0, 1);
    nvds_otel_set_stream_count(NULL, 1);
    nvds_otel_set_stream_latency_ms(NULL, 0, 1.0);
    nvds_otel_set_stream_sensor(NULL, 0, "a", "b");
    nvds_otel_remove_stream(NULL, 0);
    nvds_otel_set_cpu_utilization(NULL, 10.0);
    nvds_otel_set_gpu_utilization(NULL, 20.0);
    nvds_otel_set_ram_memory_gb(NULL, 4.0);
    nvds_otel_set_gpu_memory_gb(NULL, 8.0);
    nvds_otel_mark_streams_stale(NULL);
    CHECK(nvds_otel_export_otlp(NULL) == -1, "export_otlp(NULL) -> -1");
    CHECK(nvds_otel_reconfigure(NULL, 100, NULL) == -1, "reconfigure(NULL) -> -1");

    /* parse_ip("localhost") + parse_ip("not-an-ip"). */
    cfg.bind_host = "localhost";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start on localhost");
    nvds_otel_stop(ctx);

    cfg.bind_host = "not-an-ip";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start on non-IP falls back");
    int port = nvds_otel_port(ctx);

    /* Negative source_id, remove + re-add, overflow > 64 streams, mark_streams_stale. */
    nvds_otel_set_stream_fps(ctx, -1, 10.0);
    nvds_otel_set_stream_fps(ctx, 0, 30.0);
    nvds_otel_remove_stream(ctx, 0);
    nvds_otel_set_stream_fps(ctx, 0, 25.0); /* revives removed row */
    for (int i = 0; i <= 70; i++)
        nvds_otel_set_stream_fps(ctx, i, (double)i);
    nvds_otel_mark_streams_stale(ctx);

    /* UTF-8 boundary truncation in copy_utf8 + \r escaping in bstr. */
    char long_utf8[160];
    memset(long_utf8, 'a', 125);
    /* 4-byte UTF-8 sequence starting at offset 125 straddles 127-byte buffer limit. */
    long_utf8[125] = (char)0xF0;
    long_utf8[126] = (char)0x9F;
    long_utf8[127] = (char)0x98;
    long_utf8[128] = (char)0x80;
    long_utf8[129] = '\0';
    nvds_otel_set_stream_sensor(ctx, 0, long_utf8, "id\rline");

    /* System metrics rendered by /metrics Prometheus endpoint. */
    nvds_otel_set_cpu_utilization(ctx, 12.5);
    nvds_otel_set_gpu_utilization(ctx, 55.0);
    nvds_otel_set_ram_memory_gb(ctx, 6.25);
    nvds_otel_set_gpu_memory_gb(ctx, 3.5);
    CHECK(raw_http(port, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof resp) > 0 &&
              strstr(resp, "cpu_utilization 12.5") && strstr(resp, "gpu_utilization 55") &&
              strstr(resp, "ram_memory_gb 6.25") && strstr(resp, "gpu_memory_gb 3.5"),
          "Prometheus /metrics renders all four system gauges");

    /* Malformed HTTP requests: empty close (recv==0), no CRLF, no space, POST 405. */
    CHECK(raw_http(port, "", resp, sizeof resp) > 0 && strstr(resp, "400 Bad Request"),
          "empty connection -> 400");
    CHECK(raw_http(port, "NOCR", resp, sizeof resp) > 0 && strstr(resp, "400 Bad Request"),
          "no CRLF -> 400");
    CHECK(raw_http(port, "NOSPACE\r\n", resp, sizeof resp) > 0 && strstr(resp, "400 Bad Request"),
          "no space -> 400");
    CHECK(raw_http(port, "POST /metrics HTTP/1.1\r\n\r\n", resp, sizeof resp) > 0 &&
              strstr(resp, "405 Method Not Allowed"),
          "POST /metrics -> 405");

    /* serve_thread faults: poll EINTR, accept failure, poll EBADF exit. */
    atomic_store(&g_poll_hits, 0);
    atomic_store(&g_poll_mode, 1);
    for (int i = 0; i < 100 && atomic_load(&g_poll_hits) < 1; i++)
        usleep(10000);
    CHECK(atomic_load(&g_poll_hits) >= 1, "serve_thread observed poll EINTR");
    atomic_store(&g_fail_accept, 1);
    (void)raw_http(port, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof resp);
    atomic_store(&g_poll_mode, 2);
    for (int i = 0; i < 100 && atomic_load(&g_poll_hits) < 2; i++)
        usleep(10000);
    CHECK(atomic_load(&g_poll_hits) >= 2, "serve_thread observed poll EBADF");
    atomic_store(&g_poll_mode, 0);

    nvds_otel_stop(ctx);
}

static void test_start_and_config_faults(void)
{
    NvDsOtel *ctx = NULL;
    NvDsOtelConfig cfg = {0};

    clear_otel_env();

    /* calloc failure. */
    atomic_store(&g_fail_calloc, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == -1 && ctx == NULL, "calloc OOM fails start");

    /* socket failure. */
    atomic_store(&g_fail_socket, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == -1 && ctx == NULL, "socket failure fails start");

    /* bind collision + getsockname failure fallback. */
    NvDsOtel *first = NULL;
    CHECK(nvds_otel_start(&cfg, &first) == 0 && first != NULL, "start first server");
    cfg.bind_port = nvds_otel_port(first);
    CHECK(nvds_otel_start(&cfg, &ctx) == -1 && ctx == NULL, "duplicate port bind fails start");
    nvds_otel_stop(first);

    cfg.bind_port = 0;
    atomic_store(&g_fail_getsockname, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "getsockname failure keeps cfg port");
    nvds_otel_stop(ctx);

    /* pthread_create failure on serve_thread (call 1) and export_thread (call 2). */
    atomic_store(&g_fail_pthread_at, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == -1, "serve_thread pthread_create failure fails start");
    atomic_store(&g_fail_pthread_at, 0);

    cfg.otlp_endpoint = "http://127.0.0.1:4318";
    cfg.export_interval_ms = 500;
    atomic_store(&g_fail_pthread_at, 2);
    CHECK(nvds_otel_start(&cfg, &ctx) == -1, "export_thread pthread_create failure fails start");
    atomic_store(&g_fail_pthread_at, 0);

    /* Endpoint parsing edges: bracketed IPv6, bad bracket, empty host, invalid port,
     * overlong path with append_v1, overlong CA path, SSL_CTX_new failure in ca_file_usable. */
    cfg.export_interval_ms = 0;
    cfg.otlp_endpoint = "http://[::1]:4318/custom";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 &&
              strcmp(nvds_otel_otlp_endpoint(ctx), "http://[::1]:4318/custom/v1/metrics") == 0,
          "IPv6 bracketed endpoint parses cleanly");
    CHECK(nvds_otel_reconfigure(ctx, 100, "http://[::1") == -1, "unclosed IPv6 bracket rejected");
    CHECK(nvds_otel_reconfigure(ctx, 100, "http:///onlypath") == -1, "empty host rejected");
    CHECK(nvds_otel_reconfigure(ctx, 100, "http://127.0.0.1:99999") == -1,
          "out-of-range port rejected");
    char long_path[300];
    memcpy(long_path, "http://127.0.0.1:4318/", 22);
    memset(long_path + 22, 'x', 260);
    long_path[282] = '\0';
    CHECK(nvds_otel_reconfigure(ctx, 100, long_path) == -1, "overlong path rejected");

    /* reconfigure with empty url when otlp_url empty (after disable) -> default URL,
     * refresh_ms = 50 (clamps timeout) and refresh_ms = 0 (no exporter thread). */
    CHECK(nvds_otel_reconfigure(ctx, -1, NULL) == 0, "disable via refresh_ms < 0");
    CHECK(nvds_otel_reconfigure(ctx, 50, NULL) == 0 &&
              strstr(nvds_otel_otlp_endpoint(ctx), "4318/v1/metrics") != NULL,
          "reconfigure empty url falls back to default and clamps timeout");
    CHECK(nvds_otel_reconfigure(ctx, 0, NULL) == 0, "reconfigure refresh_ms=0 stops thread");
    nvds_otel_stop(ctx);

    /* Overlong CA path + SSL_CTX_new failure during ca_file_usable. */
    char long_ca[600];
    memset(long_ca, 'a', sizeof(long_ca) - 1);
    long_ca[sizeof(long_ca) - 1] = '\0';
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", long_ca, 1);
    atomic_store(&g_fail_ssl_load_ca, 2); /* force ca_file_usable to return 0 */
    cfg.otlp_endpoint = "https://127.0.0.1:4318";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && nvds_otel_otlp_endpoint(ctx)[0] == '\0',
          "overlong CA path rejected cleanly");
    nvds_otel_stop(ctx);
    atomic_store(&g_fail_ssl_load_ca, 0);

    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", "/tmp/ca.pem", 1);
    atomic_store(&g_fail_ssl_ctx_new, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && nvds_otel_otlp_endpoint(ctx)[0] == '\0',
          "SSL_CTX_new failure in ca_file_usable disables export");
    nvds_otel_stop(ctx);
    clear_otel_env();

    /* Header parsing edges: lowercase hex, invalid hex, empty name, bad char, >16 headers,
     * strdup OOM, format_headers malloc OOM. */
    char many_hdrs[1024] = "x-hex=a%2ab%ZZ, =empty, bad key=v";
    for (int i = 0; i < 40; i++) {
        char item[32];
        snprintf(item, sizeof item, ",k%d=v%d", i, i);
        strcat(many_hdrs, item);
    }
    setenv("OTEL_EXPORTER_OTLP_HEADERS", many_hdrs, 1);
    cfg.otlp_endpoint = "http://127.0.0.1:4318";
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "parse_headers handles edges and max cap");
    nvds_otel_stop(ctx);

    atomic_store(&g_fail_strdup, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "parse_headers strdup OOM degrades cleanly");
    nvds_otel_stop(ctx);

    atomic_store(&g_fail_malloc, 1);
    CHECK(nvds_otel_start(&cfg, &ctx) == 0, "format_headers malloc OOM degrades cleanly");
    nvds_otel_stop(ctx);
    clear_otel_env();
}

static void test_export_network_and_tls_faults(void)
{
    int sink_port = 0;
    int lfd = make_sink_server(&sink_port);
    CHECK(lfd >= 0, "create sink TCP listener");
    struct SinkArg sa = {.lfd = lfd, .close_immediately = 1};
    pthread_t sthr;
    pthread_create(&sthr, NULL, sink_thread, &sa);

    char http_url[128], https_ip[128], https_host[128];
    snprintf(http_url, sizeof http_url, "http://127.0.0.1:%d/v1/metrics", sink_port);
    snprintf(https_ip, sizeof https_ip, "https://127.0.0.1:%d/v1/metrics", sink_port);
    snprintf(https_host, sizeof https_host, "https://localhost:%d/v1/metrics", sink_port);

    clear_otel_env();
    NvDsOtelConfig cfg = {0};
    cfg.otlp_endpoint = http_url;
    NvDsOtel *ctx = NULL;
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start HTTP OTLP ctx");
    nvds_otel_set_stream_fps(ctx, 0, 10.0);
    nvds_otel_set_stream_sensor(ctx, 0, "cam", "id\r1");

    /* realloc OOM in bput -> build_otlp_json fails -> export_once returns -1. */
    atomic_store(&g_fail_realloc, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "bput realloc OOM fails export");

    /* getaddrinfo failure. */
    atomic_store(&g_fail_getaddrinfo, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "getaddrinfo failure fails export");

    /* connect_timeout: socket failure and immediate ECONNREFUSED. */
    atomic_store(&g_fail_socket, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "connect_timeout socket failure fails export");
    atomic_store(&g_fail_connect, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "connect_timeout immediate error fails export");

    /* send_all: EINTR retry then EPIPE failure. */
    atomic_store(&g_send_mode, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "send_all EINTR then EPIPE fails export");
    atomic_store(&g_send_mode, 0);

    /* Server closes without sending HTTP response -> io_read EOF. */
    CHECK(nvds_otel_export_otlp(ctx) == -1, "server EOF without response fails export");
    nvds_otel_stop(ctx);

    /* Console exporter fwrite failure. */
    clear_otel_env();
    setenv("RTVI_ENABLE_OTEL", "1", 1);
    setenv("OTEL_METRICS_EXPORTER", "console", 1);
    cfg.otlp_endpoint = NULL;
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start console exporter");
    atomic_store(&g_fail_fwrite_stdout, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "console fwrite failure returns -1");
    nvds_otel_stop(ctx);
    clear_otel_env();

    /* TLS handshake faults (IP host + DNS host + CA file + default paths). */
    cfg.otlp_endpoint = https_ip;
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start HTTPS IP ctx");
    atomic_store(&g_fail_ssl_ctx_new, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake SSL_CTX_new fail");
    atomic_store(&g_fail_ssl_def_ca, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake default verify paths fail");
    atomic_store(&g_fail_ssl_new, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake SSL_new fail");
    atomic_store(&g_fail_ssl_sni, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake SNI fail");
    atomic_store(&g_fail_ssl_ip, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake IP verify param fail");
    nvds_otel_stop(ctx);

    /* TLS with CA file that passes ca_file_usable() then fails inside tls_handshake(). */
    setenv("OTEL_EXPORTER_OTLP_CERTIFICATE", "/tmp/fake-ca.pem", 1);
    atomic_store(&g_fail_ssl_load_ca, 2);
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start HTTPS with CA");
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake load_verify_locations fail");
    nvds_otel_stop(ctx);
    atomic_store(&g_fail_ssl_load_ca, 0);
    clear_otel_env();

    /* TLS with DNS hostname ("localhost") failing SSL_set1_host / SSL_set1_dnsname,
     * then succeeding handshake and failing SSL_write -> SSL_free cleanup in post_json. */
    cfg.otlp_endpoint = https_host;
    CHECK(nvds_otel_start(&cfg, &ctx) == 0 && ctx != NULL, "start HTTPS hostname ctx");
    atomic_store(&g_fail_ssl_host, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "tls_handshake hostname verify fail");
    atomic_store(&g_fake_ssl_connect, 1);
    atomic_store(&g_fail_ssl_write, 1);
    CHECK(nvds_otel_export_otlp(ctx) == -1, "TLS SSL_write failure frees SSL and returns -1");
    nvds_otel_stop(ctx);

    shutdown(lfd, SHUT_RDWR);
    close(lfd);
    pthread_join(sthr, NULL);
}

int main(void)
{
    test_null_guards_and_streams();
    test_start_and_config_faults();
    test_export_network_and_tls_faults();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvds_otel faults ok\n");
    return 0;
}
