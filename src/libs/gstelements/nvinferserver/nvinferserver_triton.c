/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Optional Triton HTTP client (port 8000 /v2/health/ready). Never starts a
 * server. gRPC 8001 in config is rewritten to HTTP 8000 as a fallback.
 */
#include "nvinferserver_triton.h"

#include <stdio.h>
#include <string.h>

#ifndef MAINSTREAM_HAVE_CURL

gboolean nvinferserver_triton_http_ready(const char *url_or_hostport)
{
    (void)url_or_hostport;
    return FALSE;
}

#else

#include <curl/curl.h>

static size_t discard_cb(char *p, size_t s, size_t n, void *ud)
{
    (void)p;
    (void)ud;
    return s * n;
}

static gboolean probe(const char *url)
{
    CURL *c;
    long code = 0;
    CURLcode rc; /* url is the "http://..." fill_ready_url built */
    c = curl_easy_init();
    if (!c)
        return FALSE;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 2L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 1L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, discard_cb);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    rc = curl_easy_perform(c);
    if (rc == CURLE_OK)
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    return rc == CURLE_OK && code == 200;
}

static void fill_ready_url(char *dst, size_t n, const char *in)
{
    const char *p = in;
    char host[256];
    if (g_str_has_prefix(p, "http://") || g_str_has_prefix(p, "https://")) {
        if (strstr(p, "/v2/health/ready"))
            g_strlcpy(dst, p, n);
        else
            g_snprintf(dst, n, "%s/v2/health/ready", p);
        return;
    }
    g_strlcpy(host, p, sizeof host);
    g_snprintf(dst, n, "http://%s/v2/health/ready", host);
}

gboolean nvinferserver_triton_http_ready(const char *url_or_hostport)
{
    char u[512];
    char alt[512];
    if (!url_or_hostport || !url_or_hostport[0])
        return FALSE;
    fill_ready_url(u, sizeof u, url_or_hostport);
    if (probe(u))
        return TRUE;
    /* Config grpc.url is often host:8001; HTTP is 8000. */
    g_strlcpy(alt, u, sizeof alt);
    {
        char *p = strstr(alt, ":8001");
        if (p) {
            p[4] = '0';
            if (probe(alt))
                return TRUE;
        }
    }
    return FALSE;
}

#endif
