/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * OTLP/HTTP JSON contract tests for libnvds_otel.
 *
 * Expectations come from:
 *  - DS 9.1 Apache-2.0 OpenTelemetryClient (src/utils/nvds_rest_server/
 *    opentelemetry_client.{h,cpp}): instrument names, types, units,
 *    attributes, -1 for one cycle on inactive streams, OTEL_SERVICE_NAME as
 *    scope name ("app-meter" default), periodic reader + final export.
 *  - nvds_rest_server.cpp: RTVI_ENABLE_OTEL / OTEL_SDK_DISABLED enable,
 *    OTEL_METRIC_EXPORT_INTERVAL.
 *  - tools/deepstream-otelcol/otel-collector-config.yaml: value_double == -1.0
 *    and value_int == -1 filters for stream_fps / stream_latency /
 *    stream_frame_number.
 *  - OTLP spec: OTLP/HTTP (POST, Content-Type application/json, 2xx success),
 *    JSON encoding (proto3 JSON mapping, lowerCamelCase, unix-nano
 *    timestamps), exporter env vars (OTEL_EXPORTER_OTLP_[METRICS_]ENDPOINT,
 *    _HEADERS; default http://localhost:4318/v1/metrics).
 * Every collector here is an in-process loopback listener.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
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

/* ------------------------------------------------------------------ JSON */

enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

typedef struct JNode {
    int type;
    char *key; /* member name when inside an object */
    char *str; /* J_STR value */
    double num;
    struct JNode *child;
    struct JNode *next;
} JNode;

static const char *jp;

static void jfree(JNode *n)
{
    while (n) {
        JNode *next = n->next;
        jfree(n->child);
        free(n->key);
        free(n->str);
        free(n);
        n = next;
    }
}

static void jws(void)
{
    while (*jp == ' ' || *jp == '\t' || *jp == '\n' || *jp == '\r')
        jp++;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Strict JSON string (RFC 8259): raw control characters are invalid. */
static char *jstring(void)
{
    size_t cap = 64, len = 0;
    char *s;

    if (*jp != '"')
        return NULL;
    jp++;
    s = malloc(cap);
    if (!s)
        return NULL;
    for (;;) {
        unsigned char c = (unsigned char)*jp;
        unsigned cp = 0;
        if (len + 8 >= cap) {
            char *t = realloc(s, cap *= 2);
            if (!t) {
                free(s);
                return NULL;
            }
            s = t;
        }
        if (c == 0 || c < 0x20) {
            free(s);
            return NULL;
        }
        if (c == '"') {
            jp++;
            break;
        }
        if (c != '\\') {
            s[len++] = (char)c;
            jp++;
            continue;
        }
        jp++;
        switch (*jp) {
            case '"':
            case '\\':
            case '/':
                s[len++] = *jp;
                break;
            case 'b':
                s[len++] = '\b';
                break;
            case 'f':
                s[len++] = '\f';
                break;
            case 'n':
                s[len++] = '\n';
                break;
            case 'r':
                s[len++] = '\r';
                break;
            case 't':
                s[len++] = '\t';
                break;
            case 'u': {
                int i;
                for (i = 1; i <= 4; i++) {
                    int h = hexval(jp[i]);
                    if (h < 0) {
                        free(s);
                        return NULL;
                    }
                    cp = cp * 16 + (unsigned)h;
                }
                jp += 4;
                if (cp < 0x80) {
                    s[len++] = (char)cp;
                }
                else if (cp < 0x800) {
                    s[len++] = (char)(0xC0 | (cp >> 6));
                    s[len++] = (char)(0x80 | (cp & 0x3F));
                }
                else {
                    s[len++] = (char)(0xE0 | (cp >> 12));
                    s[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    s[len++] = (char)(0x80 | (cp & 0x3F));
                }
                break;
            }
            default:
                free(s);
                return NULL;
        }
        jp++;
    }
    s[len] = 0;
    return s;
}

/* Strict JSON number grammar: no NaN / Infinity / leading '+' / hex. */
static int jnumber(double *out)
{
    const char *start = jp;
    char *end;

    if (*jp == '-')
        jp++;
    if (*jp == '0')
        jp++;
    else if (*jp >= '1' && *jp <= '9')
        while (isdigit((unsigned char)*jp))
            jp++;
    else
        return -1;
    if (*jp == '.') {
        jp++;
        if (!isdigit((unsigned char)*jp))
            return -1;
        while (isdigit((unsigned char)*jp))
            jp++;
    }
    if (*jp == 'e' || *jp == 'E') {
        jp++;
        if (*jp == '+' || *jp == '-')
            jp++;
        if (!isdigit((unsigned char)*jp))
            return -1;
        while (isdigit((unsigned char)*jp))
            jp++;
    }
    *out = strtod(start, &end);
    return end == jp ? 0 : -1;
}

static JNode *jvalue(int depth);

static JNode *jcontainer(int depth, int is_obj)
{
    JNode *n = calloc(1, sizeof *n), **tail;

    if (!n)
        return NULL;
    n->type = is_obj ? J_OBJ : J_ARR;
    tail = &n->child;
    jp++;
    jws();
    if (*jp == (is_obj ? '}' : ']')) {
        jp++;
        return n;
    }
    for (;;) {
        char *key = NULL;
        JNode *v;
        jws();
        if (is_obj) {
            key = jstring();
            if (!key)
                goto bad;
            jws();
            if (*jp != ':') {
                free(key);
                goto bad;
            }
            jp++;
        }
        v = jvalue(depth + 1);
        if (!v) {
            free(key);
            goto bad;
        }
        v->key = key;
        *tail = v;
        tail = &v->next;
        jws();
        if (*jp == ',') {
            jp++;
            continue;
        }
        if (*jp == (is_obj ? '}' : ']')) {
            jp++;
            return n;
        }
        goto bad;
    }
bad:
    jfree(n);
    return NULL;
}

static JNode *jvalue(int depth)
{
    JNode *n;

    if (depth > 64)
        return NULL;
    jws();
    if (*jp == '{' || *jp == '[')
        return jcontainer(depth, *jp == '{');
    n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    if (*jp == '"') {
        n->type = J_STR;
        n->str = jstring();
        if (!n->str) {
            free(n);
            return NULL;
        }
    }
    else if (strncmp(jp, "true", 4) == 0 || strncmp(jp, "false", 5) == 0) {
        n->type = J_BOOL;
        n->num = *jp == 't';
        jp += *jp == 't' ? 4 : 5;
    }
    else if (strncmp(jp, "null", 4) == 0) {
        n->type = J_NULL;
        jp += 4;
    }
    else {
        n->type = J_NUM;
        if (jnumber(&n->num) != 0) {
            free(n);
            return NULL;
        }
    }
    return n;
}

/* Whole-document parse; NULL if not exactly one valid JSON value. */
static JNode *jparse(const char *text)
{
    JNode *root;

    if (!text)
        return NULL;
    jp = text;
    root = jvalue(0);
    if (!root)
        return NULL;
    jws();
    if (*jp) {
        jfree(root);
        return NULL;
    }
    return root;
}

static JNode *jget(const JNode *obj, const char *key)
{
    JNode *c;
    if (!obj || obj->type != J_OBJ)
        return NULL;
    for (c = obj->child; c; c = c->next)
        if (c->key && strcmp(c->key, key) == 0)
            return c;
    return NULL;
}

static JNode *jidx(const JNode *arr, int i)
{
    JNode *c;
    if (!arr || arr->type != J_ARR)
        return NULL;
    for (c = arr->child; c && i > 0; c = c->next)
        i--;
    return c;
}

static int jlen(const JNode *arr)
{
    int n = 0;
    JNode *c;
    if (!arr || arr->type != J_ARR)
        return -1;
    for (c = arr->child; c; c = c->next)
        n++;
    return n;
}

static const char *jstr(const JNode *n)
{
    return n && n->type == J_STR ? n->str : NULL;
}

/* ------------------------------------------------------------------ OTLP */

static JNode *scope_metrics(const JNode *root)
{
    return jidx(jget(jidx(jget(root, "resourceMetrics"), 0), "scopeMetrics"), 0);
}

static JNode *find_metric(const JNode *root, const char *name)
{
    JNode *m;
    JNode *metrics = jget(scope_metrics(root), "metrics");
    if (!metrics)
        return NULL;
    for (m = metrics->child; m; m = m->next) {
        const char *nm = jstr(jget(m, "name"));
        if (nm && strcmp(nm, name) == 0)
            return m;
    }
    return NULL;
}

/* KeyValue list lookup → AnyValue.stringValue */
static const char *kv_string(const JNode *attrs, const char *key)
{
    JNode *a;
    if (!attrs || attrs->type != J_ARR)
        return NULL;
    for (a = attrs->child; a; a = a->next) {
        const char *k = jstr(jget(a, "key"));
        if (k && strcmp(k, key) == 0)
            return jstr(jget(jget(a, "value"), "stringValue"));
    }
    return NULL;
}

static JNode *find_point(const JNode *metric, const char *key, const char *val)
{
    JNode *dp;
    JNode *pts = jget(jget(metric, "gauge"), "dataPoints");
    if (!pts)
        return NULL;
    for (dp = pts->child; dp; dp = dp->next) {
        const char *v = kv_string(jget(dp, "attributes"), key);
        if (v && strcmp(v, val) == 0)
            return dp;
    }
    return NULL;
}

/* proto3 JSON: int64 as decimal string (canonical) or number. */
static int as_int64(const JNode *n, long long *out)
{
    char *end;
    if (!n)
        return -1;
    if (n->type == J_NUM) {
        *out = (long long)n->num;
        return (double)*out == n->num ? 0 : -1;
    }
    if (n->type != J_STR || !n->str[0])
        return -1;
    errno = 0;
    *out = strtoll(n->str, &end, 10);
    return (*end || errno) ? -1 : 0;
}

static int as_uint64(const JNode *n, unsigned long long *out)
{
    char *end;
    if (!n)
        return -1;
    if (n->type == J_NUM) {
        *out = (unsigned long long)n->num;
        return 0;
    }
    if (n->type != J_STR || !isdigit((unsigned char)n->str[0]))
        return -1;
    errno = 0;
    *out = strtoull(n->str, &end, 10);
    return (*end || errno) ? -1 : 0;
}

static int point_double(const JNode *dp, double *out)
{
    const JNode *v = jget(dp, "asDouble");
    if (!v || v->type != J_NUM)
        return -1;
    *out = v->num;
    return 0;
}

static int point_int(const JNode *dp, long long *out)
{
    if (jget(dp, "asDouble"))
        return -1;
    return as_int64(jget(dp, "asInt"), out);
}

static int near(double a, double b)
{
    return fabs(a - b) < 1e-9;
}

static unsigned long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}

static long long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------ collector */

#define SINK_MAX_REQ 64

struct SinkReq {
    char line[256];
    char headers[4096];
    char *body;
};

struct Sink {
    int listen_fd;
    int port;
    int stop;
    int status; /* HTTP status to answer with */
    pthread_t th;
    pthread_mutex_t mu;
    int nreq;
    struct SinkReq req[SINK_MAX_REQ];
};

static void sink_serve_one(struct Sink *s, int cfd)
{
    size_t cap = 1 << 16, have = 0, need = 0;
    char *buf = calloc(1, cap + 1);
    char *hdr_end = NULL;
    char resp[128];
    struct timeval tv = {2, 0};

    if (!buf)
        return;
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (;;) {
        ssize_t n;
        if (have == cap) {
            char *t = realloc(buf, cap * 2 + 1);
            if (!t)
                break;
            buf = t;
            cap *= 2;
        }
        n = recv(cfd, buf + have, cap - have, 0);
        if (n <= 0)
            break;
        have += (size_t)n;
        buf[have] = 0;
        if (!hdr_end) {
            hdr_end = strstr(buf, "\r\n\r\n");
            if (hdr_end) {
                const char *cl = strcasestr(buf, "\r\ncontent-length:");
                need = (size_t)(hdr_end + 4 - buf);
                if (cl && cl < hdr_end)
                    need += (size_t)atol(cl + 17);
            }
        }
        if (hdr_end && have >= need)
            break;
    }
    buf[have] = 0;
    hdr_end = strstr(buf, "\r\n\r\n");
    pthread_mutex_lock(&s->mu);
    if (hdr_end && s->nreq < SINK_MAX_REQ) {
        struct SinkReq *r = &s->req[s->nreq];
        char *eol = strstr(buf, "\r\n");
        size_t ll = (size_t)(eol - buf);
        size_t hl = (size_t)(hdr_end + 2 - (eol + 2));
        if (ll >= sizeof r->line)
            ll = sizeof r->line - 1;
        memcpy(r->line, buf, ll);
        r->line[ll] = 0;
        if (hl >= sizeof r->headers)
            hl = sizeof r->headers - 1;
        memcpy(r->headers, eol + 2, hl);
        r->headers[hl] = 0;
        r->body = strdup(hdr_end + 4);
        s->nreq++;
    }
    pthread_mutex_unlock(&s->mu);
    snprintf(resp, sizeof resp,
             "HTTP/1.1 %d X\r\nContent-Type: application/json\r\nContent-Length: 2\r\n"
             "Connection: close\r\n\r\n{}",
             s->status);
    (void)send(cfd, resp, strlen(resp), MSG_NOSIGNAL);
    free(buf);
}

static void *sink_thread(void *arg)
{
    struct Sink *s = arg;
    while (!__atomic_load_n(&s->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd pfd = {.fd = s->listen_fd, .events = POLLIN, .revents = 0};
        int cfd;
        if (poll(&pfd, 1, 50) <= 0)
            continue;
        cfd = accept(s->listen_fd, NULL, NULL);
        if (cfd < 0)
            continue;
        sink_serve_one(s, cfd);
        close(cfd);
    }
    return NULL;
}

static int sink_start(struct Sink *s, int status)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;

    memset(s, 0, sizeof *s);
    s->status = status;
    pthread_mutex_init(&s->mu, NULL);
    s->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s->listen_fd < 0)
        return -1;
    setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(s->listen_fd, 16) < 0 ||
        getsockname(s->listen_fd, (struct sockaddr *)&addr, &alen) < 0) {
        close(s->listen_fd);
        return -1;
    }
    s->port = ntohs(addr.sin_port);
    if (pthread_create(&s->th, NULL, sink_thread, s) != 0) {
        close(s->listen_fd);
        return -1;
    }
    return 0;
}

static int sink_count(struct Sink *s)
{
    int n;
    pthread_mutex_lock(&s->mu);
    n = s->nreq;
    pthread_mutex_unlock(&s->mu);
    return n;
}

static int sink_wait(struct Sink *s, int n, int timeout_ms)
{
    long long deadline = mono_ms() + timeout_ms;
    while (sink_count(s) < n && mono_ms() < deadline) {
        struct timespec ts = {0, 10 * 1000000};
        nanosleep(&ts, NULL);
    }
    return sink_count(s) >= n;
}

static void sink_stop(struct Sink *s)
{
    int i;
    __atomic_store_n(&s->stop, 1, __ATOMIC_RELEASE);
    pthread_join(s->th, NULL);
    close(s->listen_fd);
    for (i = 0; i < s->nreq; i++)
        free(s->req[i].body);
    pthread_mutex_destroy(&s->mu);
}

/* Header value lookup (case-insensitive name), copied into out. */
static int req_header(const struct SinkReq *r, const char *name, char *out, size_t n)
{
    const char *p = r->headers;
    size_t nl = strlen(name);
    while (p && *p) {
        const char *eol = strstr(p, "\r\n");
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > nl && strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            const char *v = p + nl + 1;
            size_t vl;
            while (*v == ' ' || *v == '\t')
                v++;
            vl = (size_t)(p + len - v);
            while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t'))
                vl--;
            if (vl >= n)
                vl = n - 1;
            memcpy(out, v, vl);
            out[vl] = 0;
            return 0;
        }
        p = eol ? eol + 2 : NULL;
    }
    return -1;
}

static int req_path_is(const struct SinkReq *r, const char *path)
{
    char want[300];
    snprintf(want, sizeof want, "POST %s HTTP/1.", path);
    return strncmp(r->line, want, strlen(want)) == 0;
}

static void clear_env(void)
{
    static const char *vars[] = {"RTVI_ENABLE_OTEL",
                                 "OTEL_SDK_DISABLED",
                                 "OTEL_METRICS_EXPORTER",
                                 "OTEL_METRIC_EXPORT_INTERVAL",
                                 "OTEL_SERVICE_NAME",
                                 "OTEL_EXPORTER_OTLP_ENDPOINT",
                                 "OTEL_EXPORTER_OTLP_METRICS_ENDPOINT",
                                 "OTEL_EXPORTER_OTLP_HEADERS",
                                 "OTEL_EXPORTER_OTLP_METRICS_HEADERS",
                                 NULL};
    int i;
    for (i = 0; vars[i]; i++)
        unsetenv(vars[i]);
}

static NvDsOtel *start_with(const char *endpoint, const char *service, int interval_ms)
{
    NvDsOtelConfig cfg = {0};
    NvDsOtel *ctx = NULL;
    cfg.bind_host = "127.0.0.1";
    cfg.otlp_endpoint = endpoint;
    cfg.service_name = service;
    cfg.export_interval_ms = interval_ms;
    if (nvds_otel_start(&cfg, &ctx) != 0)
        return NULL;
    return ctx;
}

/* Export once, return parsed body of the newest request (NULL on failure). */
static JNode *export_and_parse(NvDsOtel *ctx, struct Sink *s, int *rc)
{
    int before = sink_count(s);
    int r = nvds_otel_export_otlp(ctx);
    JNode *root;
    if (rc)
        *rc = r;
    if (!sink_wait(s, before + 1, 2000))
        return NULL;
    pthread_mutex_lock(&s->mu);
    root = jparse(s->req[s->nreq - 1].body);
    pthread_mutex_unlock(&s->mu);
    return root;
}

/* ----------------------------------------------------------------- tests */

static void test_payload_shape_and_metric_set(void)
{
    struct Sink s;
    char url[128], ctype[128];
    NvDsOtel *ctx;
    JNode *root, *m, *dp, *metrics;
    unsigned long long t0, t1;
    double d;
    long long i64;
    int rc = -1;

    clear_env();
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, "svc-a", 0);
    CHECK(ctx != NULL, "start");
    if (!ctx) {
        sink_stop(&s);
        return;
    }
    nvds_otel_set_stream_fps(ctx, 0, 29.97);
    nvds_otel_set_stream_latency_ms(ctx, 0, 12.5);
    nvds_otel_set_stream_frame_number(ctx, 0, 42);
    nvds_otel_set_stream_count(ctx, 1);
    nvds_otel_set_cpu_utilization(ctx, 12.5);
    nvds_otel_set_gpu_utilization(ctx, 50.0);
    nvds_otel_set_ram_memory_gb(ctx, 3.25);
    nvds_otel_set_gpu_memory_gb(ctx, 1.5);

    t0 = now_ns();
    root = export_and_parse(ctx, &s, &rc);
    t1 = now_ns();
    CHECK(rc == 0, "export returns 0 on 200");
    CHECK(s.nreq >= 1 && req_path_is(&s.req[0], "/v1/metrics"), "POST /v1/metrics");
    CHECK(s.nreq >= 1 && req_header(&s.req[0], "Content-Type", ctype, sizeof ctype) == 0 &&
              strncasecmp(ctype, "application/json", 16) == 0,
          "Content-Type: application/json");
    CHECK(root != NULL, "body is valid JSON");
    if (!root)
        goto out;

    CHECK(jlen(jget(root, "resourceMetrics")) == 1, "one ResourceMetrics");
    CHECK(kv_string(jget(jget(jidx(jget(root, "resourceMetrics"), 0), "resource"), "attributes"),
                    "service.name") != NULL &&
              strcmp(kv_string(jget(jget(jidx(jget(root, "resourceMetrics"), 0), "resource"),
                                    "attributes"),
                               "service.name"),
                     "svc-a") == 0,
          "resource service.name");
    CHECK(jstr(jget(jget(scope_metrics(root), "scope"), "name")) &&
              strcmp(jstr(jget(jget(scope_metrics(root), "scope"), "name")), "app-meter") == 0,
          "scope.name defaults to app-meter (DS GetMeter)");
    CHECK(jstr(jget(jget(scope_metrics(root), "scope"), "version")) &&
              strcmp(jstr(jget(jget(scope_metrics(root), "scope"), "version")), "1.0.0") == 0,
          "scope.version 1.0.0");

    /* Every metric: gauge only, non-empty dataPoints, unix-nano timestamps. */
    metrics = jget(scope_metrics(root), "metrics");
    CHECK(jlen(metrics) == 5, "five DS instruments");
    for (m = metrics ? metrics->child : NULL; m; m = m->next) {
        JNode *pts = jget(jget(m, "gauge"), "dataPoints");
        CHECK(jget(m, "sum") == NULL && jget(m, "histogram") == NULL, "gauge only");
        CHECK(jlen(pts) > 0, "no empty metric");
        for (dp = pts ? pts->child : NULL; dp; dp = dp->next) {
            unsigned long long ts = 0;
            CHECK(as_uint64(jget(dp, "timeUnixNano"), &ts) == 0 && ts >= t0 && ts <= t1,
                  "timeUnixNano is now, in unix nanoseconds");
        }
    }

    m = find_metric(root, "stream_fps");
    CHECK(m && jstr(jget(m, "unit")) && strcmp(jstr(jget(m, "unit")), "fps") == 0, "fps unit");
    dp = find_point(m, "source_id", "source_0");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 29.97), "stream_fps source_0 = 29.97");
    CHECK(dp && kv_string(jget(dp, "attributes"), "sensor_name") &&
              kv_string(jget(dp, "attributes"), "sensor_id"),
          "sensor_name/sensor_id attributes always present");

    m = find_metric(root, "stream_latency");
    CHECK(m != NULL, "stream_latency exported");
    CHECK(m && jstr(jget(m, "unit")) && strcmp(jstr(jget(m, "unit")), "ms") == 0, "latency ms");
    dp = find_point(m, "source_id", "source_0");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 12.5), "stream_latency = 12.5");

    m = find_metric(root, "stream_frame_number");
    dp = find_point(m, "source_id", "source_0");
    CHECK(dp && point_int(dp, &i64) == 0 && i64 == 42, "stream_frame_number asInt 42");

    m = find_metric(root, "stream_count");
    CHECK(m != NULL, "stream_count exported");
    CHECK(m && jstr(jget(m, "unit")) && strcmp(jstr(jget(m, "unit")), "count") == 0, "count unit");
    dp = find_point(m, "metric_type", "stream_count");
    CHECK(dp && point_int(dp, &i64) == 0 && i64 == 1, "stream_count asInt 1");

    m = find_metric(root, "system_metrics");
    CHECK(m != NULL, "system_metrics exported");
    dp = find_point(m, "metric_type", "cpu_utilization");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 12.5), "cpu_utilization");
    dp = find_point(m, "metric_type", "gpu_utilization");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 50.0), "gpu_utilization");
    dp = find_point(m, "metric_type", "ram_memory_gb");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 3.25), "ram_memory_gb");
    dp = find_point(m, "metric_type", "gpu_memory_gb");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 1.5), "gpu_memory_gb");
    jfree(root);
out:
    nvds_otel_stop(ctx);
    sink_stop(&s);
}

static void test_sensor_attributes_and_escaping(void)
{
    static const char tricky[] = "lobby \"cam\" \\ 1\n\t\x01 end";
    struct Sink s;
    char url[128];
    NvDsOtel *ctx;
    JNode *root, *dp;

    clear_env();
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d", s.port);
    ctx = start_with(url, NULL, 0);
    CHECK(ctx != NULL, "start");
    if (!ctx) {
        sink_stop(&s);
        return;
    }
    nvds_otel_set_stream_sensor(ctx, 3, "cam-lobby", "UniqueSensorId3");
    nvds_otel_set_stream_fps(ctx, 3, 10.0);
    nvds_otel_set_stream_sensor(ctx, 4, tricky, "id-4");
    nvds_otel_set_stream_fps(ctx, 4, 11.0);
    root = export_and_parse(ctx, &s, NULL);
    CHECK(root != NULL, "valid JSON with control chars / quotes in attributes");
    dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_3");
    CHECK(dp != NULL, "source_id is source_<N>");
    CHECK(dp && kv_string(jget(dp, "attributes"), "sensor_name") &&
              strcmp(kv_string(jget(dp, "attributes"), "sensor_name"), "cam-lobby") == 0,
          "sensor_name attribute");
    CHECK(dp && kv_string(jget(dp, "attributes"), "sensor_id") &&
              strcmp(kv_string(jget(dp, "attributes"), "sensor_id"), "UniqueSensorId3") == 0,
          "sensor_id attribute");
    dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_4");
    CHECK(dp && kv_string(jget(dp, "attributes"), "sensor_name") &&
              strcmp(kv_string(jget(dp, "attributes"), "sensor_name"), tricky) == 0,
          "escaped sensor_name round-trips");
    jfree(root);
    nvds_otel_stop(ctx);
    sink_stop(&s);
}

static void test_precision_nonfinite_and_scale(void)
{
    struct Sink s;
    char url[128], name[80];
    NvDsOtel *ctx;
    JNode *root, *dp;
    double d;
    int i, rc = -1;

    clear_env();
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, NULL, 0);
    CHECK(ctx != NULL, "start");
    if (!ctx) {
        sink_stop(&s);
        return;
    }
    nvds_otel_set_stream_latency_ms(ctx, 0, 1234567.891);
    nvds_otel_set_stream_fps(ctx, 0, 30.000000000000004);
    nvds_otel_set_stream_fps(ctx, 1, NAN);
    nvds_otel_set_stream_latency_ms(ctx, 1, INFINITY);
    root = export_and_parse(ctx, &s, &rc);
    CHECK(rc == 0, "export ok with NaN/Inf values");
    CHECK(root != NULL, "NaN/Inf never produce invalid JSON");
    dp = find_point(find_metric(root, "stream_latency"), "source_id", "source_0");
    CHECK(dp && point_double(dp, &d) == 0 && d == 1234567.891, "double round-trips exactly");
    dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_0");
    CHECK(dp && point_double(dp, &d) == 0 && d == 30.000000000000004, "full double precision");
    jfree(root);

    /* 32 streams, every per-stream value + long sensor names. */
    for (i = 0; i < 32; i++) {
        snprintf(name, sizeof name, "sensor-%02d-%s", i,
                 "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
        nvds_otel_set_stream_sensor(ctx, i, name, name);
        nvds_otel_set_stream_fps(ctx, i, 25.0 + i);
        nvds_otel_set_stream_latency_ms(ctx, i, 100.0 + i);
        nvds_otel_set_stream_frame_number(ctx, i, 1000 + i);
    }
    nvds_otel_set_stream_count(ctx, 32);
    rc = -1;
    root = export_and_parse(ctx, &s, &rc);
    CHECK(rc == 0, "32-stream export succeeds");
    CHECK(root != NULL, "32-stream payload valid JSON");
    CHECK(jlen(jget(jget(find_metric(root, "stream_fps"), "gauge"), "dataPoints")) == 32,
          "32 stream_fps points");
    CHECK(jlen(jget(jget(find_metric(root, "stream_frame_number"), "gauge"), "dataPoints")) == 32,
          "32 stream_frame_number points");
    dp = find_point(find_metric(root, "stream_latency"), "source_id", "source_31");
    CHECK(dp && point_double(dp, &d) == 0 && near(d, 131.0), "last stream present");
    jfree(root);
    nvds_otel_stop(ctx);
    sink_stop(&s);
}

static int prom_mentions(int port, const char *needle)
{
    char req[256], resp[16384];
    struct sockaddr_in addr;
    ssize_t n, off = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval tv = {2, 0};

    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    snprintf(req, sizeof req, "GET /metrics HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    (void)send(fd, req, strlen(req), 0);
    memset(resp, 0, sizeof resp);
    while ((size_t)off + 1 < sizeof resp) {
        n = recv(fd, resp + off, sizeof resp - 1 - (size_t)off, 0);
        if (n <= 0)
            break;
        off += n;
    }
    close(fd);
    return strstr(resp, needle) != NULL;
}

static void test_remove_stream(void)
{
    struct Sink s;
    char url[128];
    NvDsOtel *ctx;
    JNode *root, *dp;
    double d;
    long long i64;

    clear_env();
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, NULL, 0);
    CHECK(ctx != NULL, "start");
    if (!ctx) {
        sink_stop(&s);
        return;
    }
    nvds_otel_set_stream_fps(ctx, 0, 30.0);
    nvds_otel_set_stream_fps(ctx, 1, 25.0);
    nvds_otel_set_stream_latency_ms(ctx, 1, 40.0);
    nvds_otel_set_stream_frame_number(ctx, 1, 500);
    CHECK(prom_mentions(nvds_otel_port(ctx), "stream_fps{source_id=\"1\"}") == 1,
          "prometheus lists stream 1");

    nvds_otel_remove_stream(ctx, 1);
    CHECK(prom_mentions(nvds_otel_port(ctx), "source_id=\"1\"") == 0,
          "removed stream gone from /metrics");
    CHECK(prom_mentions(nvds_otel_port(ctx), "stream_fps{source_id=\"0\"}") == 1,
          "other stream stays in /metrics");

    root = export_and_parse(ctx, &s, NULL);
    CHECK(root != NULL, "valid JSON");
    dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_1");
    CHECK(dp && point_double(dp, &d) == 0 && d == -1.0, "removed: stream_fps -1.0");
    dp = find_point(find_metric(root, "stream_latency"), "source_id", "source_1");
    CHECK(dp && point_double(dp, &d) == 0 && d == -1.0, "removed: stream_latency -1.0");
    dp = find_point(find_metric(root, "stream_frame_number"), "source_id", "source_1");
    CHECK(dp && point_int(dp, &i64) == 0 && i64 == -1, "removed: stream_frame_number asInt -1");
    dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_0");
    CHECK(dp && point_double(dp, &d) == 0 && d == 30.0, "active stream unaffected");
    jfree(root);

    root = export_and_parse(ctx, &s, NULL);
    CHECK(root != NULL, "valid JSON");
    CHECK(find_point(find_metric(root, "stream_fps"), "source_id", "source_1") == NULL &&
              find_point(find_metric(root, "stream_latency"), "source_id", "source_1") == NULL &&
              find_point(find_metric(root, "stream_frame_number"), "source_id", "source_1") == NULL,
          "removed stream dropped after one -1 cycle");
    jfree(root);

    nvds_otel_set_stream_fps(ctx, 1, 5.0);
    root = export_and_parse(ctx, &s, NULL);
    dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_1");
    CHECK(dp && point_double(dp, &d) == 0 && d == 5.0, "re-added stream exported again");
    jfree(root);
    nvds_otel_stop(ctx);
    sink_stop(&s);
}

static void test_endpoint_forms(void)
{
    struct Sink s;
    char url[128];
    NvDsOtel *ctx;
    int n;

    clear_env();
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    nvds_otel_set_stream_fps(NULL, 0, 1.0); /* NULL-safe */

    /* DS header: "ip:port" form. */
    snprintf(url, sizeof url, "127.0.0.1:%d", s.port);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    CHECK(nvds_otel_export_otlp(ctx) == 0, "ip:port export");
    CHECK(sink_wait(&s, 1, 2000) && req_path_is(&s.req[0], "/v1/metrics"), "ip:port path");
    nvds_otel_stop(ctx);

    /* DS default endpoint host is a name: http://localhost:4318. */
    snprintf(url, sizeof url, "http://localhost:%d", s.port);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    CHECK(nvds_otel_export_otlp(ctx) == 0, "hostname (localhost) endpoint");
    CHECK(sink_wait(&s, 2, 2000) && req_path_is(&s.req[1], "/v1/metrics"), "localhost path");
    nvds_otel_stop(ctx);

    /* DS REST path: base URL + /v1/metrics, trailing slash dropped. */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/otlp/", s.port);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    CHECK(nvds_otel_export_otlp(ctx) == 0, "base path export");
    CHECK(sink_wait(&s, 3, 2000) && req_path_is(&s.req[2], "/otlp/v1/metrics"), "base path");
    nvds_otel_stop(ctx);

    /* https is not supported: must fail, never send plaintext. */
    n = sink_count(&s);
    snprintf(url, sizeof url, "https://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    CHECK(nvds_otel_export_otlp(ctx) != 0, "https refused");
    sink_wait(&s, n + 1, 300);
    CHECK(sink_count(&s) == n, "no plaintext request to an https endpoint");
    nvds_otel_stop(ctx);
    sink_stop(&s);

    /* OTLP/HTTP: non-2xx is a failed export. */
    if (sink_start(&s, 503) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    CHECK(nvds_otel_export_otlp(ctx) != 0, "503 is failure");
    nvds_otel_stop(ctx);
    sink_stop(&s);
}

static void test_env_config(void)
{
    struct Sink s;
    char url[128], val[256];
    NvDsOtel *ctx;
    JNode *root;
    const char *ep;

    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }

    /* Nothing configured: Prometheus only. */
    clear_env();
    ctx = start_with(NULL, NULL, 0);
    CHECK(ctx != NULL, "start");
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && ep[0] == 0, "no endpoint without opt-in");
    CHECK(nvds_otel_export_otlp(ctx) != 0, "export disabled");
    nvds_otel_stop(ctx);

    /* RTVI_ENABLE_OTEL alone → SDK default endpoint. */
    clear_env();
    setenv("RTVI_ENABLE_OTEL", "1", 1);
    ctx = start_with(NULL, NULL, 0);
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && strcmp(ep, "http://localhost:4318/v1/metrics") == 0,
          "RTVI_ENABLE_OTEL=1 → http://localhost:4318/v1/metrics");
    nvds_otel_stop(ctx);

    /* OTEL_SDK_DISABLED=true keeps it off; OTEL_METRICS_EXPORTER=none too. */
    clear_env();
    setenv("OTEL_SDK_DISABLED", "true", 1);
    ctx = start_with(NULL, NULL, 0);
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && ep[0] == 0, "OTEL_SDK_DISABLED=true → off");
    nvds_otel_stop(ctx);
    clear_env();
    setenv("RTVI_ENABLE_OTEL", "true", 1);
    setenv("OTEL_METRICS_EXPORTER", "none", 1);
    ctx = start_with(NULL, NULL, 0);
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && ep[0] == 0, "OTEL_METRICS_EXPORTER=none → off");
    nvds_otel_stop(ctx);

    /* OTEL_SDK_DISABLED=false + base endpoint → <base>/v1/metrics. */
    clear_env();
    setenv("OTEL_SDK_DISABLED", "false", 1);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/", s.port);
    setenv("OTEL_EXPORTER_OTLP_ENDPOINT", url, 1);
    ctx = start_with(NULL, NULL, 0);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && strcmp(ep, url) == 0, "OTEL_EXPORTER_OTLP_ENDPOINT + /v1/metrics");
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    CHECK(nvds_otel_export_otlp(ctx) == 0, "env endpoint export");
    CHECK(sink_wait(&s, 1, 2000) && req_path_is(&s.req[0], "/v1/metrics"), "env base path");
    nvds_otel_stop(ctx);

    /* Signal-specific endpoint is used as-is and wins over the base one. */
    clear_env();
    setenv("RTVI_ENABLE_OTEL", "true", 1);
    setenv("OTEL_EXPORTER_OTLP_ENDPOINT", "http://127.0.0.1:1", 1);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/custom/ingest", s.port);
    setenv("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT", url, 1);
    ctx = start_with(NULL, NULL, 0);
    ep = nvds_otel_otlp_endpoint(ctx);
    CHECK(ep && strcmp(ep, url) == 0, "METRICS_ENDPOINT verbatim");
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    {
        /* Env-enabled export is periodic, so the previous ctx flushed on stop. */
        int before = sink_count(&s);
        CHECK(nvds_otel_export_otlp(ctx) == 0, "metrics endpoint export");
        CHECK(sink_wait(&s, before + 1, 2000) && req_path_is(&s.req[before], "/custom/ingest"),
              "METRICS_ENDPOINT path not rewritten");
    }
    nvds_otel_stop(ctx);

    /* OTEL_SERVICE_NAME → resource service.name and scope name. */
    clear_env();
    setenv("OTEL_SERVICE_NAME", "my-ds", 1);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    root = export_and_parse(ctx, &s, NULL);
    CHECK(
        root &&
            kv_string(jget(jget(jidx(jget(root, "resourceMetrics"), 0), "resource"), "attributes"),
                      "service.name") &&
            strcmp(kv_string(
                       jget(jget(jidx(jget(root, "resourceMetrics"), 0), "resource"), "attributes"),
                       "service.name"),
                   "my-ds") == 0,
        "OTEL_SERVICE_NAME → service.name");
    CHECK(root && jstr(jget(jget(scope_metrics(root), "scope"), "name")) &&
              strcmp(jstr(jget(jget(scope_metrics(root), "scope"), "name")), "my-ds") == 0,
          "OTEL_SERVICE_NAME → scope name");
    jfree(root);
    nvds_otel_stop(ctx);

    /* Headers: generic + signal-specific (wins per key), percent-decoded,
     * trimmed; a decoded CR/LF must never reach the wire. */
    clear_env();
    setenv("OTEL_EXPORTER_OTLP_HEADERS", "api-key=secret%20value, x-tenant = acme ,x-dup=generic",
           1);
    setenv("OTEL_EXPORTER_OTLP_METRICS_HEADERS", "x-dup=metrics,x-evil=a%0D%0AInjected: 1", 1);
    ctx = start_with(url, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    {
        int before = sink_count(&s);
        CHECK(nvds_otel_export_otlp(ctx) == 0, "export with headers");
        if (sink_wait(&s, before + 1, 2000)) {
            struct SinkReq *r = &s.req[before];
            CHECK(req_header(r, "api-key", val, sizeof val) == 0 &&
                      strcmp(val, "secret value") == 0,
                  "api-key header percent-decoded");
            CHECK(req_header(r, "x-tenant", val, sizeof val) == 0 && strcmp(val, "acme") == 0,
                  "x-tenant header trimmed");
            CHECK(req_header(r, "x-dup", val, sizeof val) == 0 && strcmp(val, "metrics") == 0,
                  "METRICS_HEADERS wins per key");
            CHECK(req_header(r, "Injected", val, sizeof val) != 0, "no header injection");
        }
        else {
            CHECK(0, "request with headers received");
        }
    }
    nvds_otel_stop(ctx);

    /* Env-enabled periodic export uses OTEL_METRIC_EXPORT_INTERVAL. */
    clear_env();
    setenv("RTVI_ENABLE_OTEL", "1", 1);
    snprintf(url, sizeof url, "http://127.0.0.1:%d", s.port);
    setenv("OTEL_EXPORTER_OTLP_ENDPOINT", url, 1);
    setenv("OTEL_METRIC_EXPORT_INTERVAL", "100", 1);
    ctx = start_with(NULL, NULL, 0);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    {
        int before = sink_count(&s);
        CHECK(sink_wait(&s, before + 2, 3000), "OTEL_METRIC_EXPORT_INTERVAL drives exports");
    }
    nvds_otel_stop(ctx);
    clear_env();
    sink_stop(&s);
}

static void test_periodic_and_flush(void)
{
    struct Sink s;
    char url[128];
    NvDsOtel *ctx;
    JNode *root;
    long long t;
    int i, ok = 1;

    clear_env();
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);

    ctx = start_with(url, NULL, 100);
    nvds_otel_set_stream_fps(ctx, 0, 20.0);
    CHECK(sink_wait(&s, 2, 3000), "export_interval_ms=100 exports without manual call");
    nvds_otel_stop(ctx);
    for (i = 0; i < sink_count(&s); i++) {
        root = jparse(s.req[i].body);
        ok &= root != NULL;
        jfree(root);
    }
    CHECK(ok, "every periodic payload is valid JSON");
    sink_stop(&s);

    /* 999 ms ends in the next clock second for all but 1 ms of every second, so
     * the deadline has to carry into the seconds: the export still waits for
     * the whole interval and then arrives. */
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    t = mono_ms();
    ctx = start_with(url, NULL, 999);
    nvds_otel_set_stream_fps(ctx, 0, 20.0);
    CHECK(sink_wait(&s, 1, 5000), "export_interval_ms=999 exports without manual call");
    CHECK(mono_ms() - t >= 990, "export_interval_ms=999 waits for the interval");
    nvds_otel_stop(ctx);
    sink_stop(&s);

    /* Long interval: nothing before stop; stop flushes the latest values. */
    if (sink_start(&s, 200) != 0) {
        CHECK(0, "sink");
        return;
    }
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/metrics", s.port);
    ctx = start_with(url, NULL, 60000);
    nvds_otel_set_stream_fps(ctx, 0, 7.5);
    sink_wait(&s, 1, 300);
    CHECK(sink_count(&s) == 0, "no export before the first interval");
    nvds_otel_stop(ctx);
    CHECK(sink_count(&s) == 1, "stop performs one final export");
    if (sink_count(&s) == 1) {
        JNode *dp;
        double d;
        root = jparse(s.req[0].body);
        dp = find_point(find_metric(root, "stream_fps"), "source_id", "source_0");
        CHECK(dp && point_double(dp, &d) == 0 && d == 7.5, "final export has latest value");
        jfree(root);
    }
    sink_stop(&s);

    /* Unreachable collector must not wedge stop. */
    ctx = start_with("http://127.0.0.1:1/v1/metrics", NULL, 100);
    nvds_otel_set_stream_fps(ctx, 0, 1.0);
    t = mono_ms();
    nvds_otel_stop(ctx);
    CHECK(mono_ms() - t < 3000, "stop is prompt with a dead collector");
}

int main(void)
{
    test_payload_shape_and_metric_set();
    test_sensor_attributes_and_escaping();
    test_precision_nonfinite_and_scale();
    test_remove_stream();
    test_endpoint_forms();
    test_env_config();
    test_periodic_and_flush();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_otel_otlp: ok\n");
    return 0;
}
