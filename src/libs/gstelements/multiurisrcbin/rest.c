/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Loopback REST subset for nvmultiurisrcbin: POST /api/v1/stream/add|remove.
 * POSIX HTTP/1.1 + a tiny JSON string extractor (no jsoncpp / civetweb).
 */
#include "rest.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define REST_BUFSZ 65536

struct GstNvMultiUriRest {
    int listen_fd;
    GThread *thread;
    gint stop;
    guint port;
    gchar *ip;
    gpointer user;
    GstNvMultiUriRestAddFunc add_cb;
    GstNvMultiUriRestRemoveFunc remove_cb;
};

static gchar *json_get_string(const char *json, const char *key)
{
    gchar *pat;
    const char *p, *end;
    GString *out;

    if (!json || !key)
        return NULL;
    pat = g_strdup_printf("\"%s\"", key);
    p = strstr(json, pat);
    g_free(pat);
    if (!p)
        return NULL;
    p += strlen(key) + 2;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p != ':')
        return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p != '"')
        return NULL;
    p++;
    end = json + strlen(json);
    out = g_string_new(NULL);
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
            p++;
            g_string_append_c(out, *p++);
        }
        else {
            g_string_append_c(out, *p++);
        }
    }
    return g_string_free(out, FALSE);
}

static void http_reply(int fd, int code, const char *phrase, const char *reason)
{
    gchar *status, *body, *resp;

    status = g_strdup_printf("HTTP/1.1 %d %s", code, phrase);
    body = g_strdup_printf("{\"status\":\"%s\",\"reason\":\"%s\"}", status, reason ? reason : "");
    resp = g_strdup_printf("%s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                           "Connection: close\r\n\r\n%s",
                           status, strlen(body), body);
    (void)send(fd, resp, strlen(resp), 0);
    g_free(status);
    g_free(body);
    g_free(resp);
}

static int parse_content_length(const char *hdr)
{
    const char *p = hdr;

    while (p && *p) {
        if (g_ascii_strncasecmp(p, "Content-Length:", 15) == 0) {
            p += 15;
            while (*p == ' ' || *p == '\t')
                p++;
            return atoi(p);
        }
        p = strstr(p, "\n");
        if (!p)
            break;
        p++;
    }
    return -1;
}

static void handle_conn(GstNvMultiUriRest *rest, int fd)
{
    char *buf;
    ssize_t n, have = 0;
    char *hdr_end, *body, *method, *path, *sp, *line_end;
    int clen, need;
    gchar *camera_id = NULL, *camera_url = NULL, *camera_name = NULL, *change = NULL;
    gboolean is_add, is_remove, ok;

    buf = g_malloc0(REST_BUFSZ);
    while (have < REST_BUFSZ - 1) {
        n = recv(fd, buf + have, (size_t)(REST_BUFSZ - 1 - have), 0);
        if (n <= 0)
            break;
        have += n;
        if (g_strstr_len(buf, have, "\r\n\r\n"))
            break;
    }
    hdr_end = g_strstr_len(buf, have, "\r\n\r\n");
    if (!hdr_end) {
        http_reply(fd, 400, "Bad Request", "STREAM_ADD_FAIL, malformed HTTP");
        g_free(buf);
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
        http_reply(fd, 400, "Bad Request", "STREAM_ADD_FAIL, malformed HTTP");
        g_free(buf);
        return;
    }
    *line_end = '\0';
    method = buf;
    sp = strchr(method, ' ');
    if (!sp) {
        http_reply(fd, 400, "Bad Request", "STREAM_ADD_FAIL, malformed HTTP");
        g_free(buf);
        return;
    }
    *sp = '\0';
    path = sp + 1;
    sp = strchr(path, ' ');
    if (sp)
        *sp = '\0';

    is_add = strstr(path, "/stream/add") != NULL;
    is_remove = strstr(path, "/stream/remove") != NULL;
    if (!is_add && !is_remove) {
        http_reply(fd, 404, "Not Found", "unsupported REST path");
        g_free(buf);
        return;
    }
    if (g_ascii_strcasecmp(method, "POST") != 0) {
        http_reply(fd, 405, "Method Not Allowed", "POST required");
        g_free(buf);
        return;
    }
    if (!strstr(path, "/api/v1/")) {
        http_reply(fd, 400, "Bad Request", "Unsupported REST API version");
        g_free(buf);
        return;
    }

    camera_id = json_get_string(body, "camera_id");
    camera_url = json_get_string(body, "camera_url");
    camera_name = json_get_string(body, "camera_name");
    change = json_get_string(body, "change");
    if (is_add && (!change || !strstr(change, "add"))) {
        g_free(change);
        change = g_strdup("camera_add");
    }
    if (is_remove && (!change || !strstr(change, "remove"))) {
        g_free(change);
        change = g_strdup("camera_remove");
    }

    if (!camera_url || !camera_url[0]) {
        http_reply(fd, 400, "Bad Request",
                   is_add ? "STREAM_ADD_FAIL, Source url empty"
                          : "STREAM_REMOVE_FAIL, Source url empty");
        goto out;
    }
    if (!camera_id || !camera_id[0]) {
        http_reply(fd, 400, "Bad Request",
                   is_add ? "STREAM_ADD_FAIL, Source id empty"
                          : "STREAM_REMOVE_FAIL, Source id empty");
        goto out;
    }

    if (change && strstr(change, "add")) {
        ok = rest->add_cb ? rest->add_cb(rest->user, camera_url, camera_id, camera_name) : FALSE;
        if (ok)
            http_reply(fd, 200, "OK", "STREAM_ADD_SUCCESS");
        else
            http_reply(fd, 500, "Internal Server Error",
                       "STREAM_ADD_FAIL, Failed to add source stream");
    }
    else if (change && strstr(change, "remove")) {
        ok = rest->remove_cb ? rest->remove_cb(rest->user, camera_url, camera_id) : FALSE;
        if (ok)
            http_reply(fd, 200, "OK", "STREAM_REMOVE_SUCCESS");
        else
            http_reply(fd, 500, "Internal Server Error",
                       "STREAM_REMOVE_FAIL, No record found. Failed to remove source stream");
    }
    else {
        http_reply(fd, 400, "Bad Request", "Sensor API change string not supported");
    }

out:
    g_free(camera_id);
    g_free(camera_url);
    g_free(camera_name);
    g_free(change);
    g_free(buf);
}

static gpointer rest_thread(gpointer data)
{
    GstNvMultiUriRest *rest = data;

    while (!g_atomic_int_get(&rest->stop)) {
        struct pollfd pfd = {.fd = rest->listen_fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, 200);
        int cfd;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN))
            continue;
        cfd = accept(rest->listen_fd, NULL, NULL);
        if (cfd < 0)
            continue;
        handle_conn(rest, cfd);
        close(cfd);
    }
    return NULL;
}

static in_addr_t parse_ip(const gchar *ip)
{
    struct in_addr addr;

    if (!ip || !ip[0] || strcmp(ip, "localhost") == 0)
        return htonl(INADDR_LOOPBACK);
    if (strcmp(ip, "0.0.0.0") == 0)
        return htonl(INADDR_ANY);
    if (inet_pton(AF_INET, ip, &addr) == 1)
        return addr.s_addr;
    return htonl(INADDR_LOOPBACK);
}

GstNvMultiUriRest *gst_nv_multi_uri_rest_start(const gchar *ip, guint port, gpointer user,
                                               GstNvMultiUriRestAddFunc add_cb,
                                               GstNvMultiUriRestRemoveFunc remove_cb)
{
    GstNvMultiUriRest *rest;
    struct sockaddr_in addr;
    int on = 1;
    socklen_t alen;

    if (port == 0)
        return NULL;
    rest = g_new0(GstNvMultiUriRest, 1);
    rest->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (rest->listen_fd < 0) {
        g_free(rest);
        return NULL;
    }
    setsockopt(rest->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((guint16)port);
    addr.sin_addr.s_addr = parse_ip(ip);
    if (bind(rest->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(rest->listen_fd, 8) < 0) {
        close(rest->listen_fd);
        g_free(rest);
        return NULL;
    }
    alen = sizeof(addr);
    if (getsockname(rest->listen_fd, (struct sockaddr *)&addr, &alen) == 0)
        rest->port = ntohs(addr.sin_port);
    else
        rest->port = port;
    rest->ip = g_strdup(ip ? ip : "localhost");
    rest->user = user;
    rest->add_cb = add_cb;
    rest->remove_cb = remove_cb;
    rest->thread = g_thread_new("nvmultiurisrcbin-rest", rest_thread, rest);
    return rest;
}

void gst_nv_multi_uri_rest_stop(GstNvMultiUriRest *rest)
{
    if (!rest)
        return;
    g_atomic_int_set(&rest->stop, TRUE);
    if (rest->listen_fd >= 0) {
        shutdown(rest->listen_fd, SHUT_RDWR);
        close(rest->listen_fd);
        rest->listen_fd = -1;
    }
    if (rest->thread)
        g_thread_join(rest->thread);
    g_free(rest->ip);
    g_free(rest);
}

guint gst_nv_multi_uri_rest_bound_port(const GstNvMultiUriRest *rest)
{
    return rest ? rest->port : 0;
}
