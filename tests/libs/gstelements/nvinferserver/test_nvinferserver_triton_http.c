/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Optional Triton HTTP readiness client (nvinferserver_triton.h).
 *
 * Contract: Triton's KServe v2 HTTP endpoint GET /v2/health/ready answers
 * 200 when the server is ready. nvinferserver_triton_http_ready() accepts a
 * host:port or an http(s) URL, never starts a server, and returns FALSE when
 * the url is missing, curl is absent, or the endpoint is not 200. A gRPC
 * url on port 8001 is retried on the HTTP port 8000.
 *
 * A loopback stub answers the health endpoint. No Triton server.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "nvinferserver_triton.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    int fd;
    int port;
    volatile int ready_code;
    volatile int requests;
    const char *volatile body;
} Stub;

#ifdef MAINSTREAM_HAVE_CURL
/* libcurl boundary (linked with --wrap): a handle libcurl cannot create. */
#include <curl/curl.h>
static int g_no_curl_handle;
CURL *__real_curl_easy_init(void);
CURL *__wrap_curl_easy_init(void);
CURL *__wrap_curl_easy_init(void)
{
    return g_no_curl_handle ? NULL : __real_curl_easy_init();
}
#endif

static void *serve(void *arg)
{
    Stub *stub = (Stub *)arg;
    for (;;) {
        char req[1024];
        char resp[512];
        const char *body = stub->body ? stub->body : "";
        ssize_t n;
        int code;
        int c = accept(stub->fd, NULL, NULL);
        if (c < 0)
            return NULL;
        n = recv(c, req, sizeof req - 1, 0);
        req[n > 0 ? n : 0] = 0;
        stub->requests++;
        code = strncmp(req, "GET /v2/health/ready ", 21) == 0 ? stub->ready_code : 404;
        snprintf(resp, sizeof resp,
                 "HTTP/1.1 %d X\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", code,
                 strlen(body), body);
        if (send(c, resp, strlen(resp), 0) < 0)
            perror("send");
        close(c);
    }
}

static int stub_start(Stub *stub, int port)
{
    struct sockaddr_in addr;
    socklen_t len = sizeof addr;
    int one = 1;
    pthread_t th;
    memset(stub, 0, sizeof *stub);
    stub->ready_code = 200;
    stub->fd = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(stub->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(stub->fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(stub->fd, 8) != 0) {
        close(stub->fd);
        return -1;
    }
    getsockname(stub->fd, (struct sockaddr *)&addr, &len);
    stub->port = ntohs(addr.sin_port);
    pthread_create(&th, NULL, serve, stub);
    pthread_detach(th);
    return 0;
}

/* A loopback port with nothing listening. */
static int closed_port(void)
{
    Stub tmp;
    int port;
    if (stub_start(&tmp, 0) != 0)
        return 1;
    port = tmp.port;
    shutdown(tmp.fd, SHUT_RDWR);
    close(tmp.fd);
    return port;
}

int main(void)
{
    Stub stub;
    char url[256];
    CHECK(!nvinferserver_triton_http_ready(NULL), "NULL url");
    CHECK(!nvinferserver_triton_http_ready(""), "empty url");
    if (stub_start(&stub, 0) != 0) {
        fprintf(stderr, "FAIL: cannot listen on loopback\n");
        return 1;
    }
#ifndef MAINSTREAM_HAVE_CURL
    snprintf(url, sizeof url, "127.0.0.1:%d", stub.port);
    CHECK(!nvinferserver_triton_http_ready(url), "without curl nothing is ready");
    CHECK(stub.requests == 0, "without curl no request is made");
#else
    snprintf(url, sizeof url, "127.0.0.1:%d", stub.port);
    CHECK(nvinferserver_triton_http_ready(url), "host:port ready");
    snprintf(url, sizeof url, "http://127.0.0.1:%d", stub.port);
    CHECK(nvinferserver_triton_http_ready(url), "http base url ready");
    snprintf(url, sizeof url, "http://127.0.0.1:%d/v2/health/ready", stub.port);
    CHECK(nvinferserver_triton_http_ready(url), "full health url ready");
    /* A ready answer may carry a body; only the status counts. */
    stub.body = "{\"ready\":true}";
    snprintf(url, sizeof url, "127.0.0.1:%d", stub.port);
    CHECK(nvinferserver_triton_http_ready(url), "ready with a response body");
    stub.body = NULL;
    g_no_curl_handle = 1;
    CHECK(!nvinferserver_triton_http_ready(url), "no curl handle is not ready");
    g_no_curl_handle = 0;
    stub.ready_code = 503;
    snprintf(url, sizeof url, "127.0.0.1:%d", stub.port);
    CHECK(!nvinferserver_triton_http_ready(url), "503 is not ready");
    stub.ready_code = 200;
    snprintf(url, sizeof url, "127.0.0.1:%d", closed_port());
    CHECK(!nvinferserver_triton_http_ready(url), "nothing listening is not ready");
    {
        /* gRPC 8001 falls back to HTTP 8000 when 8000 is ours to bind. */
        Stub http;
        if (stub_start(&http, 8000) == 0) {
            CHECK(nvinferserver_triton_http_ready("127.0.0.1:8001"), "grpc 8001 retried on 8000");
            CHECK(http.requests == 1, "one request reached the HTTP port");
            http.ready_code = 503;
            CHECK(!nvinferserver_triton_http_ready("127.0.0.1:8001"), "8000 not ready");
        }
        else {
            printf("note: port 8000 busy; gRPC fallback not checked\n");
        }
    }
#endif
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_triton_http: all checks passed\n");
    return 0;
}
