/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Self-contained NvDsNmos (frozen includes/nvdsnmos.h). Sony nmos-cpp is not
 * packagable without sudo, so this is POSIX HTTP/1.1 + IS-04 Node API v1.3.
 * No mDNS / registry discovery (SKIP without a registry). No ST 2110 NIC.
 */
#include "nvdsnmos.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define NMOS_MAX_SENDERS 32
#define NMOS_MAX_RECEIVERS 32
#define NMOS_MAX_HOSTS 8
#define NMOS_MAX_FUNCS 8
#define NMOS_MAX_LOGCATS 8
#define NMOS_HTTP_BUFSZ 8192
#define NMOS_JSON_BUFSZ 65536
#define NMOS_DEFAULT_PORT 3212

enum { RES_SENDER = 1, RES_RECEIVER = 2 };

struct Buf {
    char *p;
    size_t n;
    size_t i;
    int overflow;
};

struct NmosResource {
    int used;
    int is_video;
    int active;
    char uuid[40];
    char nvds_id[80];
    char source_uuid[40];
    char flow_uuid[40];
    char group_hint[128];
    char sdp[4096];
    char version[48];
};

struct NmosImpl {
    NvDsNmosNodeServer *owner;
    int listen_fd;
    unsigned port;
    int stop;
    int thread_started;
    pthread_t thread;
    pthread_mutex_t mu;
    char host_name[256];
    char seed[256];
    char host_addrs[NMOS_MAX_HOSTS][64];
    unsigned num_host_addrs;
    char node_id[40];
    char device_id[40];
    char version[48];
    char iface_name[16];
    char port_id[24];
    nmos_connection_rtp_activation_callback rtp_cb;
    nmos_logging_callback log_cb;
    int log_level;
    char log_categories[NMOS_MAX_LOGCATS][64];
    unsigned num_log_categories;
    int have_asset;
    char manufacturer[128];
    char product[128];
    char instance_id[128];
    char functions[NMOS_MAX_FUNCS][64];
    unsigned num_functions;
    struct NmosResource senders[NMOS_MAX_SENDERS];
    struct NmosResource receivers[NMOS_MAX_RECEIVERS];
};

static void copy_str(char *dst, size_t n, const char *src)
{
    size_t len;

    if (!dst || n == 0)
        return;
    if (!src) {
        dst[0] = 0;
        return;
    }
    len = strlen(src);
    if (len >= n)
        len = n - 1;
    memcpy(dst, src, len);
    dst[len] = 0;
}

static void hash128(const char *s, unsigned char out[16])
{
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 1099511628211ULL;
    const unsigned char *p = (const unsigned char *)(s ? s : "");

    for (; *p; p++) {
        h1 ^= *p;
        h1 *= 1099511628211ULL;
        h2 ^= (uint64_t)(*p) + 0x9e;
        h2 *= 14695981039346656037ULL;
        h1 ^= h2 >> 17;
        h2 ^= h1 << 13;
    }
    memcpy(out, &h1, 8);
    memcpy(out + 8, &h2, 8);
}

static void uuid_fmt(char out[40], unsigned char b[16], int version)
{
    b[6] = (unsigned char)((b[6] & 0x0f) | (version << 4));
    b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);
    snprintf(out, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0],
             b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13],
             b[14], b[15]);
}

static void uuid_name(char out[40], const char *seed, const char *kind, const char *name)
{
    char buf[640];
    unsigned char h[16];

    snprintf(buf, sizeof buf, "%s|%s|%s", seed ? seed : "", kind ? kind : "", name ? name : "");
    hash128(buf, h);
    uuid_fmt(out, h, 5);
}

static void random_seed(char *out, size_t n)
{
    unsigned char b[16];
    FILE *f = fopen("/dev/urandom", "rb");
    struct timespec ts;
    int i;

    memset(b, 0, sizeof b);
    if (f) {
        if (fread(b, 1, sizeof b, f) != sizeof b)
            memset(b, 0, sizeof b);
        fclose(f);
    }
    if (b[0] == 0 && b[1] == 0) {
        clock_gettime(CLOCK_REALTIME, &ts);
        memcpy(b, &ts, sizeof ts < sizeof b ? sizeof ts : sizeof b);
        b[8] ^= (unsigned char)(getpid() & 0xff);
        b[9] ^= (unsigned char)((getpid() >> 8) & 0xff);
    }
    if (n < 33)
        return;
    for (i = 0; i < 16; i++)
        snprintf(out + i * 2, 3, "%02x", b[i]);
}

static void nmos_version_now(char *out, size_t n)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    snprintf(out, n, "%ld:%ld", (long)ts.tv_sec, (long)ts.tv_nsec);
}

static int sdp_get(const char *sdp, const char *key, char *out, size_t n)
{
    char prefix[96];
    const char *p;
    size_t i, plen;

    if (!sdp || !key || !out || n == 0)
        return 0;
    snprintf(prefix, sizeof prefix, "a=%s:", key);
    plen = strlen(prefix);
    p = sdp;
    while (p && *p) {
        if (strncmp(p, prefix, plen) == 0) {
            p += plen;
            i = 0;
            while (*p && *p != '\r' && *p != '\n' && i + 1 < n)
                out[i++] = *p++;
            out[i] = 0;
            return 1;
        }
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    out[0] = 0;
    return 0;
}

static int sdp_media_is(const char *sdp, const char *media)
{
    const char *p = sdp;
    size_t n;

    if (!sdp || !media)
        return 0;
    n = strlen(media);
    while (p && *p) {
        if (p[0] == 'm' && p[1] == '=' && strncmp(p + 2, media, n) == 0)
            return 1;
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return 0;
}

static in_addr_t parse_ip(const char *ip, int *ok)
{
    struct in_addr addr;

    *ok = 1;
    if (!ip || !ip[0] || strcmp(ip, "localhost") == 0)
        return htonl(INADDR_LOOPBACK);
    if (strcmp(ip, "0.0.0.0") == 0)
        return htonl(INADDR_ANY);
    if (inet_pton(AF_INET, ip, &addr) == 1)
        return addr.s_addr;
    *ok = 0;
    return htonl(INADDR_LOOPBACK);
}

static void bputc(struct Buf *b, char c)
{
    if (b->i + 1 < b->n) {
        b->p[b->i++] = c;
        b->p[b->i] = 0;
    }
    else {
        b->overflow = 1;
    }
}

static void bputs(struct Buf *b, const char *s)
{
    if (!s)
        return;
    while (*s)
        bputc(b, *s++);
}

static void bprintf(struct Buf *b, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (b->i >= b->n) {
        b->overflow = 1;
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(b->p + b->i, b->n - b->i, fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->overflow = 1;
        return;
    }
    if ((size_t)n >= b->n - b->i) {
        b->overflow = 1;
        b->i = b->n ? b->n - 1 : 0;
        if (b->n)
            b->p[b->i] = 0;
        return;
    }
    b->i += (size_t)n;
}

static void bjson_str(struct Buf *b, const char *s)
{
    const unsigned char *p;

    bputc(b, '"');
    p = (const unsigned char *)(s ? s : "");
    for (; *p; p++) {
        if (*p == '"' || *p == '\\') {
            bputc(b, '\\');
            bputc(b, (char)*p);
        }
        else if (*p == '\n')
            bputs(b, "\\n");
        else if (*p == '\r')
            bputs(b, "\\r");
        else if (*p == '\t')
            bputs(b, "\\t");
        else if (*p < 0x20)
            bprintf(b, "\\u%04x", *p);
        else
            bputc(b, (char)*p);
    }
    bputc(b, '"');
}

static void json_asset_tags(struct Buf *b, const struct NmosImpl *im, const char *group_hint)
{
    unsigned i;

    bputs(b, "\"tags\":{");
    if (im->have_asset) {
        bputs(b, "\"urn:x-nmos:tag:asset:manufacturer/v1.0\":[");
        bjson_str(b, im->manufacturer);
        bputs(b, "],\"urn:x-nmos:tag:asset:product/v1.0\":[");
        bjson_str(b, im->product);
        bputs(b, "],\"urn:x-nmos:tag:asset:instance-id/v1.0\":[");
        bjson_str(b, im->instance_id);
        bputs(b, "],\"urn:x-nmos:tag:asset:function/v1.0\":[");
        for (i = 0; i < im->num_functions; i++) {
            if (i)
                bputc(b, ',');
            bjson_str(b, im->functions[i]);
        }
        bputc(b, ']');
        if (group_hint && group_hint[0])
            bputc(b, ',');
    }
    if (group_hint && group_hint[0]) {
        bputs(b, "\"urn:x-nmos:tag:grouphint/v1.0\":[");
        bjson_str(b, group_hint);
        bputc(b, ']');
    }
    bputc(b, '}');
}

static const char *fmt_urn(const struct NmosResource *r)
{
    return r->is_video ? "urn:x-nmos:format:video" : "urn:x-nmos:format:audio";
}

static const char *media_type(const struct NmosResource *r)
{
    return r->is_video ? "video/raw" : "audio/L24";
}

static const char *primary_host(const struct NmosImpl *im)
{
    return im->num_host_addrs ? im->host_addrs[0] : "127.0.0.1";
}

static void json_self(struct Buf *b, const struct NmosImpl *im)
{
    unsigned i;

    bputs(b, "{\"id\":");
    bjson_str(b, im->node_id);
    bputs(b, ",\"version\":");
    bjson_str(b, im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, im->host_name);
    bputs(b, ",\"description\":");
    bjson_str(b, im->host_name);
    bputc(b, ',');
    json_asset_tags(b, im, NULL);
    bputs(b, ",\"href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/\"", im->port);
    bputs(b, ",\"hostname\":");
    bjson_str(b, im->host_name);
    bputs(b, ",\"caps\":{},\"api\":{\"versions\":[\"v1.3\"],\"endpoints\":[");
    if (im->num_host_addrs == 0) {
        bputs(b, "{\"host\":\"127.0.0.1\",\"port\":");
        bprintf(b, "%u,\"protocol\":\"http\"}", im->port);
    }
    else {
        for (i = 0; i < im->num_host_addrs; i++) {
            if (i)
                bputc(b, ',');
            bputs(b, "{\"host\":");
            bjson_str(b, im->host_addrs[i]);
            bprintf(b, ",\"port\":%u,\"protocol\":\"http\"}", im->port);
        }
    }
    bputs(b, "]},\"services\":[{\"href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/x-nmos/connection/v1.1/\",", im->port);
    bputs(b, "\"type\":\"urn:x-nmos:service:connection/v1.1\"}],");
    bputs(b, "\"clocks\":[{\"name\":\"clk0\",\"ref_type\":\"internal\"}],");
    bputs(b, "\"interfaces\":[{\"name\":");
    bjson_str(b, im->iface_name);
    bputs(b, ",\"chassis_id\":null,\"port_id\":");
    bjson_str(b, im->port_id);
    bputs(b, "}]}");
}

static void json_uuids(struct Buf *b, const struct NmosResource *arr, int maxn)
{
    int i, first = 1;

    bputc(b, '[');
    for (i = 0; i < maxn; i++) {
        if (!arr[i].used)
            continue;
        if (!first)
            bputc(b, ',');
        first = 0;
        bjson_str(b, arr[i].uuid);
    }
    bputc(b, ']');
}

static void json_device(struct Buf *b, const struct NmosImpl *im)
{
    bputs(b, "{\"id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"version\":");
    bjson_str(b, im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, im->host_name);
    bputs(b, ",\"description\":");
    bjson_str(b, im->host_name);
    bputc(b, ',');
    json_asset_tags(b, im, NULL);
    bputs(b, ",\"type\":\"urn:x-nmos:device:generic\",\"node_id\":");
    bjson_str(b, im->node_id);
    bputs(b, ",\"senders\":");
    json_uuids(b, im->senders, NMOS_MAX_SENDERS);
    bputs(b, ",\"receivers\":");
    json_uuids(b, im->receivers, NMOS_MAX_RECEIVERS);
    bputs(b, ",\"controls\":[{\"href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/x-nmos/connection/v1.1/\",", im->port);
    bputs(b, "\"type\":\"urn:x-nmos:control:sr-ctrl/v1.1\"}]}");
}

static void json_sender(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    bputs(b, "{\"id\":");
    bjson_str(b, r->uuid);
    bputs(b, ",\"version\":");
    bjson_str(b, r->version[0] ? r->version : im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, r->nvds_id);
    bputs(b, ",\"description\":");
    bjson_str(b, r->nvds_id);
    bputc(b, ',');
    json_asset_tags(b, im, r->group_hint);
    bputs(b, ",\"caps\":{},\"flow_id\":");
    bjson_str(b, r->flow_uuid);
    bputs(b, ",\"transport\":\"urn:x-nmos:transport:rtp\",\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"manifest_href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/x-nmos/connection/v1.1/single/senders/", im->port);
    bputs(b, r->uuid);
    bputs(b, "/transportfile\",\"interface_bindings\":[");
    bjson_str(b, im->iface_name);
    bputs(b, "],\"subscription\":{\"receiver_id\":null,\"active\":");
    bputs(b, r->active ? "true" : "false");
    bputs(b, "}}");
}

static void json_receiver(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    bputs(b, "{\"id\":");
    bjson_str(b, r->uuid);
    bputs(b, ",\"version\":");
    bjson_str(b, r->version[0] ? r->version : im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, r->nvds_id);
    bputs(b, ",\"description\":");
    bjson_str(b, r->nvds_id);
    bputc(b, ',');
    json_asset_tags(b, im, r->group_hint);
    bputs(b, ",\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"transport\":\"urn:x-nmos:transport:rtp\",\"interface_bindings\":[");
    bjson_str(b, im->iface_name);
    bputs(b, "],\"subscription\":{\"sender_id\":null,\"active\":");
    bputs(b, r->active ? "true" : "false");
    bputs(b, "},\"format\":");
    bjson_str(b, fmt_urn(r));
    bputs(b, ",\"caps\":{\"media_types\":[");
    bjson_str(b, media_type(r));
    bputs(b, "]}}");
}

static void json_source(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    bputs(b, "{\"id\":");
    bjson_str(b, r->source_uuid);
    bputs(b, ",\"version\":");
    bjson_str(b, r->version[0] ? r->version : im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, r->nvds_id);
    bputs(b, ",\"description\":");
    bjson_str(b, r->nvds_id);
    bputc(b, ',');
    json_asset_tags(b, im, r->group_hint);
    bputs(b, ",\"format\":");
    bjson_str(b, fmt_urn(r));
    bputs(b, ",\"caps\":{},\"parents\":[],\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"clock_name\":\"clk0\"}");
}

static void json_flow(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    bputs(b, "{\"id\":");
    bjson_str(b, r->flow_uuid);
    bputs(b, ",\"version\":");
    bjson_str(b, r->version[0] ? r->version : im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, r->nvds_id);
    bputs(b, ",\"description\":");
    bjson_str(b, r->nvds_id);
    bputc(b, ',');
    json_asset_tags(b, im, r->group_hint);
    bputs(b, ",\"format\":");
    bjson_str(b, fmt_urn(r));
    bputs(b, ",\"parents\":[],\"source_id\":");
    bjson_str(b, r->source_uuid);
    bputs(b, ",\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"media_type\":");
    bjson_str(b, media_type(r));
    bputc(b, '}');
}

static struct NmosResource *slot_for(struct NmosResource *arr, int maxn, const char *nvds_id)
{
    int i, free_i = -1;

    for (i = 0; i < maxn; i++) {
        if (arr[i].used && strcmp(arr[i].nvds_id, nvds_id) == 0)
            return &arr[i];
        if (!arr[i].used && free_i < 0)
            free_i = i;
    }
    return free_i >= 0 ? &arr[free_i] : NULL;
}

static struct NmosResource *find_res(struct NmosResource *arr, int maxn, const char *id)
{
    int i;

    if (!id)
        return NULL;
    for (i = 0; i < maxn; i++) {
        if (arr[i].used && (strcmp(arr[i].nvds_id, id) == 0 || strcasecmp(arr[i].uuid, id) == 0))
            return &arr[i];
    }
    return NULL;
}

static int add_resource(struct NmosImpl *im, int kind, const char *sdp)
{
    char nvds_id[80];
    struct NmosResource *arr = kind == RES_SENDER ? im->senders : im->receivers;
    int maxn = kind == RES_SENDER ? NMOS_MAX_SENDERS : NMOS_MAX_RECEIVERS;
    struct NmosResource *r;

    if (!sdp_get(sdp, "x-nvds-id", nvds_id, sizeof nvds_id) || !nvds_id[0])
        return 0;
    r = slot_for(arr, maxn, nvds_id);
    if (!r)
        return 0;
    if (!r->used) {
        uuid_name(r->uuid, im->seed, kind == RES_SENDER ? "sender" : "receiver", nvds_id);
        uuid_name(r->source_uuid, im->seed, "source", nvds_id);
        uuid_name(r->flow_uuid, im->seed, "flow", nvds_id);
        r->used = 1;
        r->active = 0;
    }
    copy_str(r->nvds_id, sizeof r->nvds_id, nvds_id);
    copy_str(r->sdp, sizeof r->sdp, sdp);
    r->is_video = !sdp_media_is(sdp, "audio");
    sdp_get(sdp, "x-nvds-group-hint", r->group_hint, sizeof r->group_hint);
    nmos_version_now(r->version, sizeof r->version);
    nmos_version_now(im->version, sizeof im->version);
    return 1;
}

static int remove_resource(struct NmosImpl *im, int kind, const char *id)
{
    struct NmosResource *arr = kind == RES_SENDER ? im->senders : im->receivers;
    int maxn = kind == RES_SENDER ? NMOS_MAX_SENDERS : NMOS_MAX_RECEIVERS;
    struct NmosResource *r = find_res(arr, maxn, id);

    if (!r)
        return 0;
    memset(r, 0, sizeof *r);
    nmos_version_now(im->version, sizeof im->version);
    return 1;
}

static void nmos_log(struct NmosImpl *im, int level, const char *msg)
{
    unsigned i;
    int ok;

    if (!im || !im->log_cb || !msg)
        return;
    if (level < im->log_level)
        return;
    if (im->num_log_categories) {
        ok = 0;
        for (i = 0; i < im->num_log_categories; i++) {
            if (strcmp(im->log_categories[i], "nmos") == 0)
                ok = 1;
        }
        if (!ok)
            return;
    }
    im->log_cb(im->owner, "nmos", level, msg);
}

static void http_reply(int fd, int code, const char *phrase, const char *ctype, const char *body)
{
    char hdr[320];
    size_t blen = body ? strlen(body) : 0;
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
                     code, phrase, ctype ? ctype : "application/json", blen);
    if (n > 0)
        (void)send(fd, hdr, (size_t)n, MSG_NOSIGNAL);
    if (body && blen)
        (void)send(fd, body, blen, MSG_NOSIGNAL);
}

static void http_error(int fd, int code, const char *phrase)
{
    char body[160];

    snprintf(body, sizeof body, "{\"code\":%d,\"error\":%s,\"debug\":null}", code,
             code == 404   ? "\"Not Found\""
             : code == 405 ? "\"Method Not Allowed\""
                           : "\"Error\"");
    http_reply(fd, code, phrase, "application/json", body);
}

static void normalize_path(char *path)
{
    char *q;
    size_t n;

    if (!path)
        return;
    q = strchr(path, '?');
    if (q)
        *q = 0;
    n = strlen(path);
    while (n > 1 && path[n - 1] == '/')
        path[--n] = 0;
}

static const char *after_prefix(const char *path, const char *pfx)
{
    size_t n = strlen(pfx);

    if (strncmp(path, pfx, n) != 0)
        return NULL;
    return path[n] ? path + n : NULL;
}

static void json_array_of(struct Buf *b, const struct NmosImpl *im, int kind)
{
    const struct NmosResource *arr = kind == RES_SENDER ? im->senders : im->receivers;
    int maxn = kind == RES_SENDER ? NMOS_MAX_SENDERS : NMOS_MAX_RECEIVERS;
    int i, first = 1;

    bputc(b, '[');
    for (i = 0; i < maxn; i++) {
        if (!arr[i].used)
            continue;
        if (!first)
            bputc(b, ',');
        first = 0;
        if (kind == RES_SENDER)
            json_sender(b, im, &arr[i]);
        else
            json_receiver(b, im, &arr[i]);
    }
    bputc(b, ']');
}

static void json_sources_flows(struct Buf *b, const struct NmosImpl *im, int flows)
{
    int i, first = 1;

    bputc(b, '[');
    for (i = 0; i < NMOS_MAX_SENDERS; i++) {
        if (!im->senders[i].used)
            continue;
        if (!first)
            bputc(b, ',');
        first = 0;
        if (flows)
            json_flow(b, im, &im->senders[i]);
        else
            json_source(b, im, &im->senders[i]);
    }
    bputc(b, ']');
}

static int handle_one_uuid(struct Buf *b, const struct NmosImpl *im, const char *id, int what)
{
    const struct NmosResource *r;
    int i;

    if (!id || !id[0])
        return 0;
    if (what == 0) {
        if (strcasecmp(id, im->device_id) != 0)
            return 0;
        json_device(b, im);
        return 1;
    }
    if (what == 1 || what == 2) {
        r = find_res((struct NmosResource *)im->senders, NMOS_MAX_SENDERS, id);
        if (!r)
            return 0;
        if (what == 1)
            json_sender(b, im, r);
        else
            json_flow(b, im, r);
        return 1;
    }
    if (what == 3) {
        r = find_res((struct NmosResource *)im->receivers, NMOS_MAX_RECEIVERS, id);
        if (!r)
            return 0;
        json_receiver(b, im, r);
        return 1;
    }
    if (what == 4) {
        for (i = 0; i < NMOS_MAX_SENDERS; i++) {
            if (im->senders[i].used && strcasecmp(im->senders[i].source_uuid, id) == 0) {
                json_source(b, im, &im->senders[i]);
                return 1;
            }
        }
        return 0;
    }
    if (what == 5) {
        for (i = 0; i < NMOS_MAX_SENDERS; i++) {
            if (im->senders[i].used && strcasecmp(im->senders[i].flow_uuid, id) == 0) {
                json_flow(b, im, &im->senders[i]);
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

static void handle_conn(struct NmosImpl *im, int fd)
{
    char req[NMOS_HTTP_BUFSZ];
    char json[NMOS_JSON_BUFSZ];
    char *line_end, *method, *path, *sp;
    const char *rest;
    ssize_t n, have = 0;
    struct Buf b;
    int found = 0;
    struct timeval tv;

    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(req, 0, sizeof req);
    while (have < (ssize_t)sizeof req - 1) {
        n = recv(fd, req + have, sizeof req - 1 - (size_t)have, 0);
        if (n <= 0)
            break;
        have += n;
        if (strstr(req, "\r\n"))
            break;
    }
    line_end = strstr(req, "\r\n");
    if (!line_end) {
        http_error(fd, 400, "Bad Request");
        return;
    }
    *line_end = 0;
    method = req;
    sp = strchr(method, ' ');
    if (!sp) {
        http_error(fd, 400, "Bad Request");
        return;
    }
    *sp = 0;
    path = sp + 1;
    sp = strchr(path, ' ');
    if (sp)
        *sp = 0;
    normalize_path(path);
    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        http_error(fd, 405, "Method Not Allowed");
        return;
    }
    memset(&b, 0, sizeof b);
    b.p = json;
    b.n = sizeof json;
    pthread_mutex_lock(&im->mu);
    if (strcmp(path, "/x-nmos") == 0)
        bputs(&b, "[\"node/\",\"connection/\"]");
    else if (strcmp(path, "/x-nmos/node") == 0)
        bputs(&b, "[\"v1.3/\"]");
    else if (strcmp(path, "/x-nmos/node/v1.3") == 0)
        bputs(&b, "[\"self/\",\"sources/\",\"flows/\",\"devices/\",\"senders/\",\"receivers/\"]");
    else if (strcmp(path, "/x-nmos/node/v1.3/self") == 0)
        json_self(&b, im);
    else if (strcmp(path, "/x-nmos/node/v1.3/devices") == 0) {
        bputc(&b, '[');
        json_device(&b, im);
        bputc(&b, ']');
    }
    else if (strcmp(path, "/x-nmos/node/v1.3/senders") == 0)
        json_array_of(&b, im, RES_SENDER);
    else if (strcmp(path, "/x-nmos/node/v1.3/receivers") == 0)
        json_array_of(&b, im, RES_RECEIVER);
    else if (strcmp(path, "/x-nmos/node/v1.3/sources") == 0)
        json_sources_flows(&b, im, 0);
    else if (strcmp(path, "/x-nmos/node/v1.3/flows") == 0)
        json_sources_flows(&b, im, 1);
    else if (strcmp(path, "/x-nmos/connection") == 0)
        bputs(&b, "[\"v1.1/\"]");
    else if (strcmp(path, "/x-nmos/connection/v1.1") == 0)
        bputs(&b, "[\"single/\"]");
    else if (strcmp(path, "/x-nmos/connection/v1.1/single") == 0)
        bputs(&b, "[\"senders/\",\"receivers/\"]");
    else if ((rest = after_prefix(path, "/x-nmos/node/v1.3/devices/")))
        found = handle_one_uuid(&b, im, rest, 0);
    else if ((rest = after_prefix(path, "/x-nmos/node/v1.3/senders/")))
        found = handle_one_uuid(&b, im, rest, 1);
    else if ((rest = after_prefix(path, "/x-nmos/node/v1.3/receivers/")))
        found = handle_one_uuid(&b, im, rest, 3);
    else if ((rest = after_prefix(path, "/x-nmos/node/v1.3/sources/")))
        found = handle_one_uuid(&b, im, rest, 4);
    else if ((rest = after_prefix(path, "/x-nmos/node/v1.3/flows/")))
        found = handle_one_uuid(&b, im, rest, 5);
    else {
        pthread_mutex_unlock(&im->mu);
        http_error(fd, 404, "Not Found");
        return;
    }
    if (after_prefix(path, "/x-nmos/node/v1.3/devices/") ||
        after_prefix(path, "/x-nmos/node/v1.3/senders/") ||
        after_prefix(path, "/x-nmos/node/v1.3/receivers/") ||
        after_prefix(path, "/x-nmos/node/v1.3/sources/") ||
        after_prefix(path, "/x-nmos/node/v1.3/flows/")) {
        if (!found) {
            pthread_mutex_unlock(&im->mu);
            http_error(fd, 404, "Not Found");
            return;
        }
    }
    pthread_mutex_unlock(&im->mu);
    if (b.overflow || !b.p[0]) {
        http_error(fd, 500, "Internal Server Error");
        return;
    }
    http_reply(fd, 200, "OK", "application/json", strcmp(method, "HEAD") == 0 ? "" : b.p);
}

static void *serve_thread(void *arg)
{
    struct NmosImpl *im = arg;

    while (!im->stop) {
        struct pollfd pfd = {.fd = im->listen_fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, 200);
        int cfd;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN))
            continue;
        cfd = accept(im->listen_fd, NULL, NULL);
        if (cfd < 0)
            continue;
        handle_conn(im, cfd);
        close(cfd);
    }
    return NULL;
}

static void impl_free(struct NmosImpl *im, int join_thread)
{
    if (!im)
        return;
    im->stop = 1;
    if (im->listen_fd >= 0)
        shutdown(im->listen_fd, SHUT_RDWR);
    if (join_thread && im->thread_started)
        pthread_join(im->thread, NULL);
    if (im->listen_fd >= 0)
        close(im->listen_fd);
    pthread_mutex_destroy(&im->mu);
    free(im);
}

static int copy_config(struct NmosImpl *im, const NvDsNmosNodeConfig *cfg)
{
    unsigned i;
    int ok;

    if (cfg->host_name && cfg->host_name[0])
        copy_str(im->host_name, sizeof im->host_name, cfg->host_name);
    else {
        if (gethostname(im->host_name, sizeof im->host_name) != 0)
            copy_str(im->host_name, sizeof im->host_name, "nmos-node.local");
        im->host_name[sizeof im->host_name - 1] = 0;
    }
    if (cfg->seed && cfg->seed[0])
        copy_str(im->seed, sizeof im->seed, cfg->seed);
    else
        random_seed(im->seed, sizeof im->seed);

    if (cfg->num_host_addresses && !cfg->host_addresses)
        return 0;
    if (cfg->num_host_addresses > NMOS_MAX_HOSTS)
        return 0;
    for (i = 0; i < cfg->num_host_addresses; i++) {
        if (!cfg->host_addresses[i] || !cfg->host_addresses[i][0])
            return 0;
        parse_ip(cfg->host_addresses[i], &ok);
        if (!ok)
            return 0;
        copy_str(im->host_addrs[i], sizeof im->host_addrs[i], cfg->host_addresses[i]);
    }
    im->num_host_addrs = cfg->num_host_addresses;
    if (im->num_host_addrs == 0)
        copy_str(im->host_addrs[im->num_host_addrs++], sizeof im->host_addrs[0], "127.0.0.1");

    im->rtp_cb = cfg->rtp_connection_activated;
    im->log_cb = cfg->log_callback;
    im->log_level = cfg->log_level;
    if (cfg->num_log_categories && !cfg->log_categories)
        return 0;
    if (cfg->num_log_categories > NMOS_MAX_LOGCATS)
        return 0;
    for (i = 0; i < cfg->num_log_categories; i++) {
        if (!cfg->log_categories[i])
            return 0;
        copy_str(im->log_categories[i], sizeof im->log_categories[i], cfg->log_categories[i]);
    }
    im->num_log_categories = cfg->num_log_categories;

    if (cfg->asset_tags && cfg->asset_tags->manufacturer && cfg->asset_tags->product &&
        cfg->asset_tags->instance_id && cfg->asset_tags->functions &&
        cfg->asset_tags->num_functions) {
        if (cfg->asset_tags->num_functions > NMOS_MAX_FUNCS)
            return 0;
        copy_str(im->manufacturer, sizeof im->manufacturer, cfg->asset_tags->manufacturer);
        copy_str(im->product, sizeof im->product, cfg->asset_tags->product);
        copy_str(im->instance_id, sizeof im->instance_id, cfg->asset_tags->instance_id);
        im->num_functions = cfg->asset_tags->num_functions;
        for (i = 0; i < im->num_functions; i++) {
            if (!cfg->asset_tags->functions[i])
                return 0;
            copy_str(im->functions[i], sizeof im->functions[i], cfg->asset_tags->functions[i]);
        }
        im->have_asset = 1;
    }

    uuid_name(im->node_id, im->seed, "node", im->host_name);
    uuid_name(im->device_id, im->seed, "device", "0");
    nmos_version_now(im->version, sizeof im->version);
    copy_str(im->iface_name, sizeof im->iface_name,
             strcmp(primary_host(im), "127.0.0.1") == 0 ? "lo" : "eth0");
    {
        unsigned char h[16];
        hash128(im->node_id, h);
        snprintf(im->port_id, sizeof im->port_id, "%02x-%02x-%02x-%02x-%02x-%02x", h[0], h[1], h[2],
                 h[3], h[4], h[5]);
    }
    return 1;
}

bool create_nmos_node_server(const NvDsNmosNodeConfig *config, NvDsNmosNodeServer *server)
{
    struct NmosImpl *im;
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1, ok, fl;
    unsigned i;
    unsigned port;
    in_addr_t bind_ip;

    if (!config || !server)
        return false;
    if (server->impl)
        return false;
    if (config->num_receivers && !config->receivers)
        return false;
    if (config->num_senders && !config->senders)
        return false;
    if (config->http_port > 65535)
        return false;

    im = calloc(1, sizeof *im);
    if (!im)
        return false;
    im->owner = server;
    im->listen_fd = -1;
    pthread_mutex_init(&im->mu, NULL);
    if (!copy_config(im, config)) {
        impl_free(im, 0);
        return false;
    }
    for (i = 0; i < config->num_receivers; i++) {
        if (!config->receivers[i].sdp ||
            !add_resource(im, RES_RECEIVER, config->receivers[i].sdp)) {
            impl_free(im, 0);
            return false;
        }
    }
    for (i = 0; i < config->num_senders; i++) {
        if (!config->senders[i].sdp || !add_resource(im, RES_SENDER, config->senders[i].sdp)) {
            impl_free(im, 0);
            return false;
        }
    }

    port = config->http_port ? config->http_port : NMOS_DEFAULT_PORT;
    bind_ip = parse_ip(primary_host(im), &ok);
    if (!ok) {
        impl_free(im, 0);
        return false;
    }
    im->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (im->listen_fd < 0) {
        impl_free(im, 0);
        return false;
    }
    setsockopt(im->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    fl = fcntl(im->listen_fd, F_GETFD, 0);
    if (fl >= 0)
        fcntl(im->listen_fd, F_SETFD, fl | FD_CLOEXEC);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = bind_ip;
    if (bind(im->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(im->listen_fd, 16) < 0) {
        impl_free(im, 0);
        return false;
    }
    if (getsockname(im->listen_fd, (struct sockaddr *)&addr, &alen) == 0)
        im->port = ntohs(addr.sin_port);
    else
        im->port = port;
    if (pthread_create(&im->thread, NULL, serve_thread, im) != 0) {
        impl_free(im, 0);
        return false;
    }
    im->thread_started = 1;
    server->impl = im;
    nmos_log(im, NVDSNMOS_LOG_INFO, "NMOS Node started");
    return true;
}

bool destroy_nmos_node_server(NvDsNmosNodeServer *server)
{
    struct NmosImpl *im;

    if (!server || !server->impl)
        return false;
    im = server->impl;
    nmos_log(im, NVDSNMOS_LOG_INFO, "NMOS Node stopped");
    server->impl = NULL;
    impl_free(im, 1);
    return true;
}

bool add_nmos_receiver_to_node_server(NvDsNmosNodeServer *server,
                                      const NvDsNmosReceiverConfig *config)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !config || !config->sdp)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = add_resource(im, RES_RECEIVER, config->sdp);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool remove_nmos_receiver_from_node_server(NvDsNmosNodeServer *server, const char *id)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !id)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = remove_resource(im, RES_RECEIVER, id);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool add_nmos_sender_to_node_server(NvDsNmosNodeServer *server, const NvDsNmosSenderConfig *config)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !config || !config->sdp)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = add_resource(im, RES_SENDER, config->sdp);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool remove_nmos_sender_from_node_server(NvDsNmosNodeServer *server, const char *id)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !id)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = remove_resource(im, RES_SENDER, id);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool nmos_connection_rtp_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    struct NmosImpl *im;
    struct NmosResource *r;
    nmos_connection_rtp_activation_callback cb;

    if (!server || !server->impl || !id)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    r = find_res(im->receivers, NMOS_MAX_RECEIVERS, id);
    if (!r)
        r = find_res(im->senders, NMOS_MAX_SENDERS, id);
    if (!r) {
        pthread_mutex_unlock(&im->mu);
        return false;
    }
    if (sdp)
        copy_str(r->sdp, sizeof r->sdp, sdp);
    r->active = sdp != NULL;
    nmos_version_now(r->version, sizeof r->version);
    nmos_version_now(im->version, sizeof im->version);
    cb = im->rtp_cb;
    pthread_mutex_unlock(&im->mu);
    if (cb)
        return cb(server, id, sdp);
    return true;
}
