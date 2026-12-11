/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Configuration, logging, IS-04 resource shapes, IS-05 request validation and
 * HTTP robustness of libnvdsnmos. Derived from:
 *
 *   includes/nvdsnmos.h: NvDsNmosNodeConfig ("array's size must be equal to
 *     num_*", "Must not be null", host_name/seed "may be null" → system host
 *     name / random seed), NvDsNmosAssetConfig, x-nvds-id as the unique
 *     identifier (re-adding updates), x-nvds-iface-ip / x-nvds-src-port /
 *     'inactive' / x-nvds-group-hint, nmos_logging_callback with log_level
 *     (minimum severity) and log_categories (topics), "Whether the server has
 *     been created and successfully started".
 *   AMWA IS-04 v1.3 schemas: node (api.endpoints per host address, clocks:
 *     clock_internal / clock_ptp), device, flow_video_raw (components names
 *     Y/Cb/Cr, I/Ct/Cp, R/G/B, A; 4:2:2 / 4:2:0 subsampling), flow_video
 *     interlace_mode, receiver caps (BCP-004-01 constraint_sets),
 *     BCP-002-01 urn:x-nmos:tag:grouphint/v1.0, BCP-002-02 asset tags.
 *   AMWA IS-05 v1.1 schemas: sender_id / receiver_id UUID pattern or null,
 *     requested_time "^[0-9]+:[0-9]+$", transport_file {data,type} (both
 *     strings or both null), transport_params array of objects, RTP
 *     parameter types (IPv4/IPv6 addresses, integer ports, boolean
 *     rtp_enabled), "Interpretation of SDP Files" (unicast c= → interface_ip,
 *     multicast_ip null).
 *   RFC 4566 (session-level c= applies to every media section), RFC 8259
 *     (JSON strings, escapes, numbers), RFC 7230/7231 (request line,
 *     Content-Length, 400/404/405/413).
 *
 * Loopback only.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "nvdsnmos.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define RESP_SZ 262144
#define CONN "/x-nmos/connection/v1.1"
#define NODE "/x-nmos/node/v1.3"

/* Receiver: session-level c= and x-nvds-iface-ip (RFC 4566 inheritance), leg disabled. */
static const char *k_rx_session = "v=0\r\n"
                                  "o=- 1 1 IN IP4 127.0.0.1\r\n"
                                  "s=session-level connection\r\n"
                                  "c=IN IP4 239.3.3.3/32\r\n"
                                  "t=0 0\r\n"
                                  "a=x-nvds-id:source-a\r\n"
                                  "a=x-nvds-iface-ip:127.0.0.1\r\n"
                                  "m=video 51000 RTP/AVP 96\r\n"
                                  "a=rtpmap:96 raw/90000\r\n"
                                  "a=fmtp:96 sampling=YCbCr-4:2:2; width=1920; height=1080; "
                                  "exactframerate=25; depth=10; interlace; colorimetry=BT709; "
                                  "TCS=SDR\r\n"
                                  "a=inactive\r\n";

/* Receiver without x-nvds-iface-ip anywhere. */
static const char *k_rx_noiface = "v=0\n"
                                  "o=- 1 1 IN IP4 127.0.0.1\n"
                                  "s=no interface\n"
                                  "t=0 0\n"
                                  "a=x-nvds-id:source-b\n"
                                  "a=x-nvds-group-hint:rx-group:primary\n"
                                  "m=video 51002 RTP/AVP 96\n"
                                  "c=IN IP4 239.3.3.4/32\n"
                                  "a=rtpmap:96 raw/90000\n";

/* Audio receiver, 8 channels of L24. */
static const char *k_rx_audio = "v=0\n"
                                "o=- 1 1 IN IP4 127.0.0.1\n"
                                "s=audio receiver\n"
                                "t=0 0\n"
                                "a=x-nvds-id:source-c\n"
                                "m=audio 51004 RTP/AVP 97\n"
                                "c=IN IP4 239.3.3.5/32\n"
                                "a=rtpmap:97 L24/48000/8\n";

/* Senders whose flows differ only in their ST 2110-20 fmtp. */
#define TX(id, port, fmtp)                                                                         \
    "v=0\n"                                                                                        \
    "o=- 1 1 IN IP4 127.0.0.1\n"                                                                   \
    "s=sender\n"                                                                                   \
    "t=0 0\n"                                                                                      \
    "a=x-nvds-id:" id "\n"                                                                         \
    "m=video " port " RTP/AVP 96\n"                                                                \
    "c=IN IP4 239.4.4.4/32\n"                                                                      \
    "a=x-nvds-iface-ip:127.0.0.1\n"                                                                \
    "a=rtpmap:96 raw/90000\n"                                                                      \
    "a=fmtp:96 " fmtp "\n"

static const char *k_tx_rgb = TX("sink-rgb", "52000",
                                 "sampling=RGB; width=640; height=480; depth=12; "
                                 "exactframerate=60000/1001; colorimetry=BT2020");
static const char *k_tx_420 =
    TX("sink-420", "52002", "sampling=YCbCr-4:2:0; width=1280; height=720; depth=8; interlace");
static const char *k_tx_ictcp = TX("sink-ictcp", "52004",
                                   "sampling=ICtCp-4:2:2; width=3840; height=2160; depth=10; "
                                   "TCS=PQ; colorimetry=BT2100 ;");
static const char *k_tx_key =
    TX("sink-key", "52006", "sampling=KEY; width=1920; height=1080; depth=8; interlace; segmented");
static const char *k_tx_cl =
    TX("sink-cl", "52008", "sampling=CLYCbCr-4:2:2; width=1920; height=1080; depth=10");

/* Sender with neither c= nor x-nvds-src-port: destination and source port are "auto". */
static const char *k_tx_auto = "v=0\n"
                               "o=- 1 1 IN IP4 127.0.0.1\n"
                               "s=auto sender\n"
                               "t=0 0\n"
                               "a=x-nvds-id:sink-auto\n"
                               "a=x-nvds-group-hint:tx-group:primary\n"
                               "m=video 52010 RTP/AVP 96\n"
                               "a=rtpmap:96 raw/90000\n";

static const char *k_uuid_a = "a1b2c3d4-0000-4000-8000-000000000001";

/* ------------------------------------------------------------------ HTTP --- */

static unsigned g_port;
static char g_resp[RESP_SZ];

static unsigned pick_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    unsigned port = 0;

    if (fd < 0)
        return 0;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &alen) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static int connect_node(void)
{
    struct sockaddr_in addr;
    struct timeval tv = {5, 0};
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Sends raw bytes (optionally half-closing), returns the HTTP status. */
static int raw(const char *req, size_t n, int half_close)
{
    int fd = connect_node();
    ssize_t r, off = 0;
    const char *p;

    if (fd < 0)
        return -1;
    while (n) {
        ssize_t w = send(fd, req, n, MSG_NOSIGNAL);
        if (w <= 0)
            break;
        req += w;
        n -= (size_t)w;
    }
    if (half_close)
        shutdown(fd, SHUT_WR);
    memset(g_resp, 0, sizeof g_resp);
    while ((size_t)off + 1 < sizeof g_resp &&
           (r = recv(fd, g_resp + off, sizeof g_resp - 1 - (size_t)off, 0)) > 0)
        off += r;
    close(fd);
    if (strncmp(g_resp, "HTTP/1.", 7) != 0)
        return -1;
    p = strchr(g_resp, ' ');
    return p ? atoi(p + 1) : -1;
}

static int http(const char *method, const char *path, const char *body)
{
    static char req[RESP_SZ];
    int n;

    if (body)
        n = snprintf(req, sizeof req,
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s",
                     method, path, strlen(body), body);
    else
        n = snprintf(req, sizeof req,
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", method,
                     path);
    if (n <= 0 || (size_t)n >= sizeof req)
        return -1;
    return raw(req, (size_t)n, 0);
}

static const char *body_of(void)
{
    const char *p = strstr(g_resp, "\r\n\r\n");
    return p ? p + 4 : "";
}

/* ------------------------------------------------------------------ JSON --- */

static const char *jv_value(const char *p, int depth);

static const char *jv_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return p;
}

static const char *jv_string(const char *p)
{
    if (*p != '"')
        return NULL;
    for (p++; *p && *p != '"'; p++) {
        if ((unsigned char)*p < 0x20)
            return NULL;
        if (*p == '\\') {
            p++;
            if (*p == 'u') {
                int i;
                for (i = 1; i <= 4; i++)
                    if (!isxdigit((unsigned char)p[i]))
                        return NULL;
                p += 4;
            }
            else if (!*p || !strchr("\"\\/bfnrt", *p))
                return NULL;
        }
    }
    return *p == '"' ? p + 1 : NULL;
}

static const char *jv_value(const char *p, int depth)
{
    if (!p || depth > 64)
        return NULL;
    p = jv_ws(p);
    if (*p == '{' || *p == '[') {
        int obj = *p == '{';
        char close = obj ? '}' : ']';
        p = jv_ws(p + 1);
        if (*p == close)
            return p + 1;
        for (;;) {
            if (obj) {
                p = jv_string(jv_ws(p));
                if (!p)
                    return NULL;
                p = jv_ws(p);
                if (*p++ != ':')
                    return NULL;
            }
            p = jv_value(p, depth + 1);
            if (!p)
                return NULL;
            p = jv_ws(p);
            if (*p == close)
                return p + 1;
            if (*p++ != ',')
                return NULL;
        }
    }
    if (*p == '"')
        return jv_string(p);
    if (!strncmp(p, "true", 4) || !strncmp(p, "null", 4))
        return p + 4;
    if (!strncmp(p, "false", 5))
        return p + 5;
    if (*p == '-' || isdigit((unsigned char)*p)) {
        for (p++; isdigit((unsigned char)*p) || *p == '.'; p++)
            ;
        return p;
    }
    return NULL;
}

static int json_valid(const char *s)
{
    const char *e = jv_value(s, 0);
    return e && *jv_ws(e) == 0;
}

static char g_compact[RESP_SZ];
static const char *compact(const char *s)
{
    size_t o = 0;
    int in_str = 0;

    for (; *s && o + 2 < sizeof g_compact; s++) {
        if (in_str) {
            g_compact[o++] = *s;
            if (*s == '\\' && s[1]) {
                g_compact[o++] = *++s;
                continue;
            }
            if (*s == '"')
                in_str = 0;
            continue;
        }
        if (*s == '"')
            in_str = 1;
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
            continue;
        g_compact[o++] = *s;
    }
    g_compact[o] = 0;
    return g_compact;
}

static int has(const char *c, const char *needle)
{
    return strstr(c, needle) != NULL;
}

static int json_str(const char *c, const char *key, char *out, size_t n)
{
    char pat[96];
    const char *p;
    size_t i = 0;

    snprintf(pat, sizeof pat, "\"%s\":\"", key);
    p = strstr(c, pat);
    if (!p)
        return 0;
    p += strlen(pat);
    while (*p && *p != '"' && i + 1 < n)
        out[i++] = *p++;
    out[i] = 0;
    return 1;
}

/* ---------------------------------------------------------------- fixture --- */

static int g_act_n, g_act_null, g_remove_in_cb, g_refuse;
static char g_act_id[96], g_act_sdp[8192];
static int g_log_n, g_log_min, g_log_error_n;
static char g_log_cat[64];

static bool on_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    g_act_n++;
    snprintf(g_act_id, sizeof g_act_id, "%s", id ? id : "");
    g_act_null = sdp == NULL;
    snprintf(g_act_sdp, sizeof g_act_sdp, "%s", sdp ? sdp : "");
    if (g_remove_in_cb)
        remove_nmos_receiver_from_node_server(server, id);
    return g_refuse ? false : true;
}

static void on_log(NvDsNmosNodeServer *server, const char *categories, int level, const char *msg)
{
    (void)server;
    (void)msg;
    if (g_log_n == 0 || level < g_log_min)
        g_log_min = level;
    g_log_n++;
    if (level >= NVDSNMOS_LOG_ERROR)
        g_log_error_n++;
    snprintf(g_log_cat, sizeof g_log_cat, "%s", categories ? categories : "");
}

static void reset_cb(void)
{
    g_act_n = g_act_null = g_remove_in_cb = 0;
    g_act_id[0] = g_act_sdp[0] = 0;
}

static int start(NvDsNmosNodeConfig *cfg, NvDsNmosNodeServer *server)
{
    int i;

    for (i = 0; i < 8; i++) {
        memset(server, 0, sizeof *server);
        g_port = pick_port();
        cfg->http_port = g_port;
        if (g_port && create_nmos_node_server(cfg, server))
            return 1;
    }
    return 0;
}

/* IS-04 UUID of the sender/receiver whose label is the x-nvds-id. */
static int id_for(const char *kind, const char *nvds_id, char out[64])
{
    char path[160];
    const char *c, *p;

    snprintf(path, sizeof path, NODE "/%s", kind);
    if (http("GET", path, NULL) != 200)
        return 0;
    c = compact(body_of());
    for (p = c; (p = strstr(p, "{\"id\":\"")) != NULL; p++) {
        char label[128];
        if (json_str(p, "label", label, sizeof label) && !strcmp(label, nvds_id)) {
            snprintf(out, 64, "%.36s", p + 7);
            return 1;
        }
    }
    return 0;
}

/* JSON body of the flow of the sender labelled nvds_id (compact, copied). */
static int flow_of(const char *nvds_id, char *out, size_t n)
{
    char tx[64], flow[64], path[160];

    if (!id_for("senders", nvds_id, tx))
        return 0;
    snprintf(path, sizeof path, NODE "/senders/%s", tx);
    if (http("GET", path, NULL) != 200 ||
        !json_str(compact(body_of()), "flow_id", flow, sizeof flow))
        return 0;
    snprintf(path, sizeof path, NODE "/flows/%s", flow);
    if (http("GET", path, NULL) != 200 || !json_valid(body_of()))
        return 0;
    snprintf(out, n, "%s", compact(body_of()));
    return 1;
}

/* ------------------------------------------------------- config validation --- */

static void test_config_validation(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosNodeServer s = {0};
    NvDsNmosReceiverConfig rx = {0};
    NvDsNmosAssetConfig asset = {0};
    const char *bad_host = "not-an-ip";
    const char *null_host[1] = {NULL};
    const char *null_cat[1] = {NULL};
    const char *fns[2] = {"Decoder", NULL};
    const char *no_id_sdp = "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=x\r\nt=0 0\r\n"
                            "m=video 5000 RTP/AVP 96\r\na=rtpmap:96 raw/90000\r\n";

    memset(&cfg, 0, sizeof cfg);
    cfg.num_receivers = 1;
    CHECK(!create_nmos_node_server(&cfg, &s), "num_receivers without receivers → false");
    memset(&cfg, 0, sizeof cfg);
    cfg.num_senders = 1;
    CHECK(!create_nmos_node_server(&cfg, &s), "num_senders without senders → false");
    memset(&cfg, 0, sizeof cfg);
    cfg.http_port = 70000;
    CHECK(!create_nmos_node_server(&cfg, &s), "http_port beyond 65535 → false");
    memset(&cfg, 0, sizeof cfg);
    cfg.num_host_addresses = 1;
    CHECK(!create_nmos_node_server(&cfg, &s), "num_host_addresses without host_addresses → false");
    cfg.host_addresses = &bad_host;
    CHECK(!create_nmos_node_server(&cfg, &s), "host address that is not an IP → false");
    cfg.host_addresses = null_host;
    CHECK(!create_nmos_node_server(&cfg, &s), "null host address → false");
    memset(&cfg, 0, sizeof cfg);
    cfg.num_log_categories = 1;
    CHECK(!create_nmos_node_server(&cfg, &s), "num_log_categories without log_categories → false");
    cfg.log_categories = null_cat;
    CHECK(!create_nmos_node_server(&cfg, &s), "null log category → false");
    memset(&cfg, 0, sizeof cfg);
    asset.manufacturer = "Acme";
    asset.product = "Widget";
    asset.instance_id = "1";
    asset.functions = fns;
    asset.num_functions = 2;
    cfg.asset_tags = &asset;
    CHECK(!create_nmos_node_server(&cfg, &s), "null asset function → false");
    memset(&cfg, 0, sizeof cfg);
    cfg.receivers = &rx;
    cfg.num_receivers = 1;
    CHECK(!create_nmos_node_server(&cfg, &s), "receiver without SDP → false");
    rx.sdp = no_id_sdp;
    CHECK(!create_nmos_node_server(&cfg, &s), "receiver SDP without x-nvds-id → false");
    memset(&cfg, 0, sizeof cfg);
    {
        NvDsNmosSenderConfig tx = {0};
        tx.sdp = no_id_sdp;
        cfg.senders = &tx;
        cfg.num_senders = 1;
        CHECK(!create_nmos_node_server(&cfg, &s), "sender SDP without x-nvds-id → false");
    }
    CHECK(s.impl == NULL, "failed create leaves the server uninitialised");
}

static void test_port_in_use_and_reinit(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer a, b = {0};
    const char *loop = "127.0.0.1";

    cfg.host_name = "nmos-node.local";
    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "port-in-use";
    CHECK(start(&cfg, &a), "create A");
    CHECK(!create_nmos_node_server(&cfg, &b), "second server on the same port → false");
    CHECK(b.impl == NULL, "failed create leaves impl null");
    CHECK(!create_nmos_node_server(&cfg, &a), "create on an already running server → false");
    CHECK(destroy_nmos_node_server(&a), "destroy A");
}

static void test_defaults_host_name_and_seed(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer a, b;
    char host[256], id_a[64], id_b[64], hn[300];
    const char *c;

    CHECK(gethostname(host, sizeof host) == 0, "gethostname");
    host[sizeof host - 1] = 0;
    CHECK(start(&cfg, &a), "create with null host_name, addresses and seed");
    CHECK(http("GET", NODE "/self", NULL) == 200, "self");
    c = compact(body_of());
    CHECK(json_str(c, "hostname", hn, sizeof hn) && !strcmp(hn, host),
          "null host_name → the system host name");
    CHECK(json_str(c, "id", id_a, sizeof id_a), "self id A");
    CHECK(start(&cfg, &b), "second node, null seed");
    CHECK(http("GET", NODE "/self", NULL) == 200, "self B");
    CHECK(json_str(compact(body_of()), "id", id_b, sizeof id_b), "self id B");
    CHECK(strcmp(id_a, id_b) != 0, "null seed → random UUIDs (two nodes differ)");
    CHECK(destroy_nmos_node_server(&a), "destroy A");
    CHECK(destroy_nmos_node_server(&b), "destroy B");
}

/* ---------------------------------------------------------------- logging --- */

static void test_log_filtering(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosReceiverConfig rx = {0};
    const char *loop = "127.0.0.1";
    const char *other[1] = {"some-other-topic"};
    const char *mine[1];
    char cat[64], path[200], rx_id[64];

    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "log-filter";
    cfg.log_callback = on_log;
    cfg.log_level = NVDSNMOS_LOG_DEVEL;
    g_log_n = 0;
    CHECK(start(&cfg, &s), "create, all levels");
    CHECK(destroy_nmos_node_server(&s), "destroy");
    CHECK(g_log_n > 0 && g_log_min < NVDSNMOS_LOG_WARNING, "informational messages delivered");
    snprintf(cat, sizeof cat, "%s", g_log_cat);
    CHECK(cat[0] != 0, "messages carry categories");

    g_log_n = 0;
    cfg.log_level = NVDSNMOS_LOG_WARNING;
    CHECK(start(&cfg, &s), "create, warnings and above");
    CHECK(destroy_nmos_node_server(&s), "destroy");
    CHECK(g_log_n == 0 || g_log_min >= NVDSNMOS_LOG_WARNING,
          "nothing below log_level is delivered");

    g_log_n = 0;
    cfg.log_level = NVDSNMOS_LOG_DEVEL;
    cfg.log_categories = other;
    cfg.num_log_categories = 1;
    CHECK(start(&cfg, &s), "create, unrelated category");
    CHECK(destroy_nmos_node_server(&s), "destroy");
    CHECK(g_log_n == 0, "messages outside log_categories are not delivered");

    g_log_n = 0;
    mine[0] = cat;
    cfg.log_categories = mine;
    CHECK(start(&cfg, &s), "create, the library's category");
    CHECK(destroy_nmos_node_server(&s), "destroy");
    CHECK(g_log_n > 0, "messages in log_categories are delivered");

    /* Nine topics, the library's last: either all are honoured or the create fails. */
    {
        const char *nine[9] = {"t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8", cat};
        g_log_n = 0;
        cfg.log_categories = nine;
        cfg.num_log_categories = 9;
        if (start(&cfg, &s)) {
            CHECK(destroy_nmos_node_server(&s), "destroy");
            CHECK(g_log_n > 0, "ninth log category honoured");
        }
        else
            CHECK(s.impl == NULL, "nine log categories refused → server left uninitialised");
    }

    /* A refused activation is an error-level message. */
    cfg.log_categories = NULL;
    cfg.num_log_categories = 0;
    cfg.log_level = NVDSNMOS_LOG_ERROR;
    rx.sdp = k_rx_noiface;
    cfg.receivers = &rx;
    cfg.num_receivers = 1;
    CHECK(start(&cfg, &s), "create, errors only");
    g_log_error_n = 0;
    CHECK(id_for("receivers", "source-b", rx_id), "receiver id");
    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", rx_id);
    /* No rtp_connection_activated: activation is accepted, logged below ERROR. */
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"}}") == 200,
          "activation without an application callback is accepted");
    CHECK(g_log_error_n == 0, "a successful activation is not an error");
    CHECK(destroy_nmos_node_server(&s), "destroy");

    /* An activation the application rejects is a rejected request: ERROR. */
    cfg.rtp_connection_activated = on_activate;
    CHECK(start(&cfg, &s), "create with a refusing callback");
    reset_cb();
    g_refuse = 1;
    g_log_error_n = 0;
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"}}") /
                  100 ==
              5,
          "refused activation → 5xx");
    CHECK(g_log_error_n > 0, "refused activation is logged at ERROR");
    g_refuse = 0;
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

/* ----------------------------------------------------------- main fixture --- */

static NvDsNmosNodeServer g_server;
static char g_rx_a[64], g_rx_b[64], g_rx_c[64], g_tx_auto[64], g_tx_rgb[64];

static int start_main(void)
{
    static NvDsNmosReceiverConfig rx[3];
    static NvDsNmosSenderConfig tx[6];
    static NvDsNmosAssetConfig asset;
    static const char *fns[2] = {"Analyzer", "Decoder"};
    static const char *hosts[2] = {"127.0.0.1", "127.0.0.2"};
    NvDsNmosNodeConfig cfg = {0};

    rx[0].sdp = k_rx_session;
    rx[1].sdp = k_rx_noiface;
    rx[2].sdp = k_rx_audio;
    tx[0].sdp = k_tx_rgb;
    tx[1].sdp = k_tx_420;
    tx[2].sdp = k_tx_ictcp;
    tx[3].sdp = k_tx_key;
    tx[4].sdp = k_tx_cl;
    tx[5].sdp = k_tx_auto;
    asset.manufacturer = "Acme \"Labs\"";
    asset.product = "Widget\\Pro";
    asset.instance_id = "XYZ\t123";
    asset.functions = fns;
    asset.num_functions = 2;
    cfg.host_name = "nmos-api.local";
    cfg.host_addresses = hosts;
    cfg.num_host_addresses = 2;
    cfg.asset_tags = &asset;
    cfg.seed = "api-contract";
    cfg.receivers = rx;
    cfg.num_receivers = 3;
    cfg.senders = tx;
    cfg.num_senders = 6;
    cfg.rtp_connection_activated = on_activate;
    return start(&cfg, &g_server);
}

static void test_is04_node_and_tags(void)
{
    char path[200], dev[64];
    const char *c;

    CHECK(http("GET", NODE "/self", NULL) == 200, "self");
    CHECK(json_valid(body_of()), "self JSON (tags with quotes, backslash and tab escaped)");
    c = compact(body_of());
    CHECK(has(c, "{\"host\":\"127.0.0.1\"") && has(c, "{\"host\":\"127.0.0.2\""),
          "api.endpoints has one entry per host address");
    CHECK(has(c, "\"urn:x-nmos:tag:asset:function/v1.0\":[\"Analyzer\",\"Decoder\"]"),
          "every asset function is tagged");
    CHECK(has(c, "\"urn:x-nmos:tag:asset:manufacturer/v1.0\":[\"Acme \\\"Labs\\\"\"]"),
          "manufacturer tag escaped");
    CHECK(has(c, "\"ref_type\":\"internal\""), "no PTP ts-refclk → internal clock");

    CHECK(http("GET", NODE "/devices", NULL) == 200, "devices");
    CHECK(json_str(compact(body_of()), "id", dev, sizeof dev), "device id");
    snprintf(path, sizeof path, NODE "/devices/%s", dev);
    CHECK(http("GET", path, NULL) == 200, "GET device by id");
    CHECK(json_valid(body_of()) &&
              has(compact(body_of()), "\"type\":\"urn:x-nmos:device:generic\""),
          "device resource");
    CHECK(http("GET", NODE "/devices/0badc0de-0000-4000-8000-000000000000", NULL) == 404,
          "unknown device → 404");
    CHECK(http("GET", NODE "/senders/0badc0de-0000-4000-8000-000000000000", NULL) == 404,
          "unknown sender → 404");
    CHECK(http("GET", NODE "/sources/0badc0de-0000-4000-8000-000000000000", NULL) == 404,
          "unknown source → 404");
    CHECK(http("GET", NODE "/flows/0badc0de-0000-4000-8000-000000000000", NULL) == 404,
          "unknown flow → 404");
    snprintf(path, sizeof path, NODE "/devices/%s/x", dev);
    CHECK(http("GET", path, NULL) == 404, "path below a device → 404");

    CHECK(http("GET", NODE "/sources", NULL) == 200, "sources");
    CHECK(json_valid(body_of()), "sources JSON array of every sender's source");
    CHECK(http("GET", NODE "/flows", NULL) == 200, "flows");
    CHECK(json_valid(body_of()), "flows JSON");

    snprintf(path, sizeof path, NODE "/senders/%s", g_tx_auto);
    CHECK(http("GET", path, NULL) == 200, "sender with group hint");
    CHECK(has(compact(body_of()), "\"urn:x-nmos:tag:grouphint/v1.0\":[\"tx-group:primary\"]"),
          "x-nvds-group-hint → BCP-002-01 grouphint tag");
    CHECK(has(compact(body_of()), "\"urn:x-nmos:tag:asset:product/v1.0\""),
          "grouphint alongside the asset tags");
    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx_b);
    CHECK(http("GET", path, NULL) == 200, "receiver with group hint");
    CHECK(json_valid(body_of()), "receiver JSON");
    CHECK(has(compact(body_of()), "\"urn:x-nmos:tag:grouphint/v1.0\":[\"rx-group:primary\"]"),
          "receiver grouphint tag");
}

static void test_is04_flow_shapes(void)
{
    static char f[RESP_SZ];

    CHECK(flow_of("sink-rgb", f, sizeof f), "RGB flow");
    CHECK(has(f, "{\"name\":\"R\",\"width\":640,\"height\":480,\"bit_depth\":12}") &&
              has(f, "{\"name\":\"G\",\"width\":640,\"height\":480,\"bit_depth\":12}") &&
              has(f, "{\"name\":\"B\",\"width\":640,\"height\":480,\"bit_depth\":12}"),
          "RGB → full size R, G, B components");
    CHECK(has(f, "\"grain_rate\":{\"numerator\":60000,\"denominator\":1001}"), "60000/1001");
    CHECK(has(f, "\"colorspace\":\"BT2020\""), "colorspace");
    CHECK(has(f, "\"interlace_mode\":\"progressive\""), "progressive");

    CHECK(flow_of("sink-420", f, sizeof f), "4:2:0 flow");
    CHECK(has(f, "{\"name\":\"Cb\",\"width\":640,\"height\":360,\"bit_depth\":8}"),
          "4:2:0 chroma is half width and half height");
    CHECK(has(f, "\"interlace_mode\":\"interlaced_tff\""), "fmtp interlace → interlaced");

    CHECK(flow_of("sink-ictcp", f, sizeof f), "ICtCp flow");
    CHECK(has(f, "\"name\":\"I\"") && has(f, "\"name\":\"Ct\"") && has(f, "\"name\":\"Cp\""),
          "ICtCp → I, Ct, Cp");
    CHECK(has(f, "{\"name\":\"Ct\",\"width\":1920,\"height\":2160,"), "ICtCp 4:2:2 chroma");
    CHECK(has(f, "\"transfer_characteristic\":\"PQ\""), "TCS → transfer_characteristic");
    CHECK(has(f, "\"colorspace\":\"BT2100\""), "trailing ' ;' in fmtp tolerated");

    CHECK(flow_of("sink-key", f, sizeof f), "KEY flow");
    CHECK(
        has(f, "\"components\":[{\"name\":\"A\",\"width\":1920,\"height\":1080,\"bit_depth\":8}]"),
        "KEY → one A component");
    CHECK(has(f, "\"interlace_mode\":\"interlaced_psf\""), "segmented → interlaced_psf");

    CHECK(flow_of("sink-cl", f, sizeof f), "constant-luminance flow");
    CHECK(has(f, "{\"name\":\"Y\",\"width\":1920") && has(f, "{\"name\":\"Cb\",\"width\":960"),
          "CLYCbCr-4:2:2 → Y, Cb, Cr with 4:2:2 chroma");
}

static void test_is04_receiver_caps(void)
{
    char path[200];
    const char *c;

    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx_a);
    CHECK(http("GET", path, NULL) == 200, "video receiver");
    c = compact(body_of());
    CHECK(has(c, "\"urn:x-nmos:cap:format:interlace_mode\":{\"enum\":[\"interlaced_tff\"]}"),
          "interlaced SDP → interlace_mode constraint");
    CHECK(has(c, "\"urn:x-nmos:cap:format:transfer_characteristic\":{\"enum\":[\"SDR\"]}"),
          "TCS → transfer_characteristic constraint");
    CHECK(has(c, "\"urn:x-nmos:cap:format:grain_rate\":{\"enum\":[{\"numerator\":25,"),
          "grain_rate constraint");

    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx_c);
    CHECK(http("GET", path, NULL) == 200, "audio receiver");
    CHECK(json_valid(body_of()), "audio receiver JSON");
    c = compact(body_of());
    CHECK(has(c, "\"format\":\"urn:x-nmos:format:audio\""), "audio format");
    CHECK(has(c, "\"media_types\":[\"audio/L24\"]"), "audio/L24 media type");
    CHECK(has(c, "\"urn:x-nmos:cap:format:channel_count\":{\"enum\":[8]}"), "channel_count");
    CHECK(has(c, "\"urn:x-nmos:cap:format:sample_rate\":{\"enum\":[{\"numerator\":48000,"),
          "sample_rate");
}

static void test_is05_sdp_inheritance(void)
{
    char path[200];
    const char *c, *m;

    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx_a);
    CHECK(http("GET", path, NULL) == 200, "active of session-level receiver");
    c = compact(body_of());
    CHECK(has(c, "\"multicast_ip\":\"239.3.3.3\""), "session-level c= applies to the media");
    CHECK(has(c, "\"interface_ip\":\"127.0.0.1\""), "session-level x-nvds-iface-ip applies");
    CHECK(has(c, "\"rtp_enabled\":false"), "a=inactive → rtp_enabled false");

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_a);
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{\"multicast_ip\":\"239.3.3.9\",\"rtp_enabled\":true}]}") ==
              200,
          "enable the disabled leg");
    CHECK(g_act_n == 1 && !g_act_null, "callback with SDP");
    m = strstr(g_act_sdp, "m=video");
    CHECK(m && strstr(m, "c=IN IP4 239.3.3.9"), "media-level c= carries the new group");
    CHECK(!strstr(g_act_sdp, "a=inactive"), "enabled leg is not a=inactive");
    CHECK(strstr(g_act_sdp, "interlace") != NULL, "media format kept");

    /* Receiver SDP without x-nvds-iface-ip: the activated SDP names the interface. */
    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_b);
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{\"interface_ip\":\"127.0.0.2\","
               "\"source_ip\":\"198.51.100.1\"}]}") == 200,
          "interface_ip may be any host address (constraints enum)");
    CHECK(strstr(g_act_sdp, "a=x-nvds-iface-ip:127.0.0.2") != NULL,
          "activated receiver SDP has x-nvds-iface-ip");
    CHECK(strstr(g_act_sdp, "a=source-filter: incl IN IP4 239.3.3.4 198.51.100.1") != NULL,
          "source_ip → source-filter (SSM)");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/constraints", g_rx_b);
    CHECK(http("GET", path, NULL) == 200, "constraints");
    CHECK(has(compact(body_of()), "\"enum\":[\"127.0.0.1\",\"127.0.0.2\"]"),
          "interface_ip constraint lists every host address once");

    /* IPv6 multicast. */
    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_b);
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{\"multicast_ip\":\"ff3e::1234\",\"source_ip\":null}]}") ==
              200,
          "IPv6 multicast_ip accepted");
    CHECK(strstr(g_act_sdp, "c=IN IP6 ff3e::1234") != NULL, "IPv6 group → c=IN IP6");
    /* RFC 4566 5.7: an IP4 multicast c= carries /<ttl>, an IP6 one has no TTL (its only
     * suffix is a number of addresses), so the IPv4 line's /64 must not follow the group. */
    CHECK(strstr(g_act_sdp, "c=IN IP6 ff3e::1234\r\n") != NULL ||
              strstr(g_act_sdp, "c=IN IP6 ff3e::1234\n") != NULL,
          "IPv6 group c= line has no IPv4 TTL suffix");
    CHECK(!strstr(g_act_sdp, "source-filter"), "source_ip null → no source-filter");

    /* Unicast transport file: interface_ip from c=, multicast_ip null. */
    reset_cb();
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_immediate\"},\"transport_file\":{"
               "\"type\":\"application/sdp\",\"data\":\"v=0\\r\\no=- 1 1 IN IP4 127.0.0.2\\r\\n"
               "s=u\\r\\nt=0 0\\r\\nm=video 51100 RTP/AVP 96\\r\\nc=IN IP4 127.0.0.2\\r\\n"
               "a=rtpmap:96 raw/90000\\r\\n\"}}") == 200,
          "unicast transport_file");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx_b);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(has(c, "\"multicast_ip\":null") && has(c, "\"interface_ip\":\"127.0.0.2\"") &&
              has(c, "\"destination_port\":51100"),
          "unicast c= → interface_ip, multicast_ip null");

    /* {data:null,type:null} clears the staged transport file. */
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_b);
    CHECK(http("PATCH", path, "{\"transport_file\":{\"data\":null,\"type\":null}}") == 200,
          "null transport_file");
    CHECK(has(compact(body_of()), "\"transport_file\":{\"data\":null,\"type\":null}"),
          "staged transport_file cleared");
}

static void test_is05_sender_auto(void)
{
    char path[200];
    const char *c;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/senders/%s/active", g_tx_auto);
    CHECK(http("GET", path, NULL) == 200, "auto sender active");
    CHECK(has(compact(body_of()), "\"destination_ip\":\"auto\""),
          "sender SDP without c= → destination_ip auto");
    snprintf(path, sizeof path, CONN "/single/senders/%s/staged", g_tx_auto);
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"receiver_id\":null,"
               "\"transport_params\":[{\"source_port\":\"auto\",\"destination_ip\":\"239.6.6.6\","
               "\"source_ip\":\"127.0.0.2\"}]}") == 200,
          "sender activation with source_port auto");
    snprintf(path, sizeof path, CONN "/single/senders/%s/active", g_tx_auto);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(!has(c, "\"source_port\":\"auto\""), "active resolves source_port auto");
    CHECK(strstr(g_act_sdp, "a=x-nvds-src-port:") != NULL,
          "activated sender SDP carries x-nvds-src-port");
    CHECK(strstr(g_act_sdp, "c=IN IP4 239.6.6.6") != NULL, "c= added for the destination");
    CHECK(strstr(g_act_sdp, "a=x-nvds-group-hint:tx-group:primary") != NULL, "other lines kept");

    /* destination_ip auto on a sender whose SDP names a group: that group. */
    reset_cb();
    snprintf(path, sizeof path, CONN "/single/senders/%s/staged", g_tx_rgb);
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{\"destination_ip\":\"auto\"}]}") == 200,
          "sender destination_ip auto");
    snprintf(path, sizeof path, CONN "/single/senders/%s/active", g_tx_rgb);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"destination_ip\":\"239.4.4.4\""),
          "auto destination_ip resolves to the configured group");
}

static void test_is05_validation(void)
{
    char rpath[200], spath[200], body[512];
    size_t i;
    static const char *bad_uuid[] = {
        "a1b2c3d4-0000-6000-8000-000000000001",  /* version 6 */
        "a1b2c3d4-0000-4000-c000-000000000001",  /* variant */
        "A1B2C3D4-0000-4000-8000-000000000001",  /* upper case */
        "a1b2c3d4+0000-4000-8000-000000000001",  /* separator */
        "a1b2c3d4-0000-4000-8000-00000000000g",  /* not hex */
        "a1b2c3d4-0000-4000-8000-0000000000012", /* length */
    };
    static const char *bad_time[] = {
        "\"abc\"", "\"1\"", "\"1:\"", "\"1:2x\"", "\"1:1234567890\"", "\"99999999999999999999:0\"",
        "5"};
    static const char *bad_body[] = {
        "{\"activation\":[]}",
        "{\"activation\":{\"mode\":\"activate_immediate\",\"when\":1}}",
        "{\"transport_file\":\"v=0\"}",
        "{\"transport_file\":{\"data\":\"v=0\"}}",
        "{\"transport_file\":{\"data\":\"v=0\",\"type\":null}}",
        "{\"transport_params\":{}}",
        "{\"transport_params\":[1]}",
        "{\"transport_params\":[{\"rtp_enabled\":\"yes\"}]}",
        "{\"transport_params\":[{\"source_ip\":\"nope\"}]}",
        "{\"transport_params\":[{\"destination_port\":0}]}",
        "{\"transport_params\":[{\"destination_port\":-1}]}",
        "{\"transport_params\":[{\"destination_port\":50.5}]}",
        "{\"transport_params\":[{\"destination_port\":1.25e1}]}",
        "{\"transport_params\":[{\"destination_port\":-0.5E+0}]}",
        "{\"transport_params\":[{\"destination_port\":123456789012345678901234}]}",
    };
    static const char *bad_sender[] = {
        "{\"transport_params\":[{\"destination_ip\":5}]}",
        "{\"transport_params\":[{\"source_ip\":\"192.0.2.1\"}]}",
        "{\"transport_params\":[{\"multicast_ip\":\"239.1.1.1\"}]}",
        "{\"receiver_id\":\"x\"}",
        "{\"sender_id\":null}",
    };

    reset_cb();
    snprintf(rpath, sizeof rpath, CONN "/single/receivers/%s/staged", g_rx_b);
    snprintf(spath, sizeof spath, CONN "/single/senders/%s/staged", g_tx_rgb);
    for (i = 0; i < sizeof bad_uuid / sizeof bad_uuid[0]; i++) {
        char msg[160];
        snprintf(body, sizeof body, "{\"sender_id\":\"%s\"}", bad_uuid[i]);
        snprintf(msg, sizeof msg, "sender_id %s violates the IS-05 UUID pattern → 400",
                 bad_uuid[i]);
        CHECK(http("PATCH", rpath, body) == 400, msg);
    }
    snprintf(body, sizeof body, "{\"sender_id\":\"%s\"}", k_uuid_a);
    CHECK(http("PATCH", rpath, body) == 200, "valid sender_id → 200");
    CHECK(http("PATCH", rpath, "{\"sender_id\":null}") == 200, "sender_id null → 200");
    CHECK(has(compact(body_of()), "\"sender_id\":null"), "staged sender_id null");
    for (i = 0; i < sizeof bad_time / sizeof bad_time[0]; i++) {
        char msg[160];
        snprintf(
            body, sizeof body,
            "{\"activation\":{\"mode\":\"activate_scheduled_absolute\",\"requested_time\":%s}}",
            bad_time[i]);
        snprintf(msg, sizeof msg, "requested_time %s → 400", bad_time[i]);
        CHECK(http("PATCH", rpath, body) == 400, msg);
    }
    for (i = 0; i < sizeof bad_body / sizeof bad_body[0]; i++) {
        char msg[200];
        snprintf(msg, sizeof msg, "receiver PATCH %s → 400", bad_body[i]);
        CHECK(http("PATCH", rpath, bad_body[i]) == 400, msg);
    }
    for (i = 0; i < sizeof bad_sender / sizeof bad_sender[0]; i++) {
        char msg[200];
        snprintf(msg, sizeof msg, "sender PATCH %s → 400", bad_sender[i]);
        CHECK(http("PATCH", spath, bad_sender[i]) == 400, msg);
    }
    CHECK(http("POST", CONN "/bulk/receivers", "[{\"id\":\"x\",\"params\":{}}]") == 400,
          "bulk item id not a UUID → 400");
    CHECK(http("POST", CONN "/bulk/receivers", "[{\"params\":{}}]") == 400, "bulk item without id");
    CHECK(http("POST", CONN "/bulk/receivers", "[1]") == 400,
          "bulk item that is not an object → 400");
    snprintf(body, sizeof body, "[{\"id\":\"%s\",\"params\":{},\"extra\":1}]", g_rx_b);
    CHECK(http("POST", CONN "/bulk/receivers", body) == 400, "bulk item with extra key → 400");
    snprintf(body, sizeof body, "[{\"id\":\"%s\",\"params\":{\"sender_id\":\"x\"}}]", g_rx_b);
    CHECK(http("POST", CONN "/bulk/receivers", body) == 200, "bulk with an invalid item → 200");
    CHECK(has(compact(body_of()), "\"code\":400") && json_valid(body_of()),
          "the item reports 400 with an error");
    CHECK(g_act_n == 0, "rejected requests never call back");
}

static void test_json_syntax(void)
{
    char rpath[200];
    size_t i;
    static char deep[256];
    static const char *bad[] = {
        "{\"master_enable\" true}",
        "{1:2}",
        "{\"transport_params\":[{} {}]}",
        "{\"master_enable\":true,}",
        "{} x",
        "{\"sender_id\":\"\\x\"}",
        "{\"sender_id\":\"\\u12\"}",
        "{\"sender_id\":\"a\tb\"}",
        "{\"sender_id\":\"unterminated",
        "nul",
        "-",
        "{\"transport_params\":[{\"destination_port\":1.}]}",
        "{\"transport_params\":[{\"destination_port\":1e}]}",
        "",
    };

    snprintf(rpath, sizeof rpath, CONN "/single/receivers/%s/staged", g_rx_b);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char msg[200];
        snprintf(msg, sizeof msg, "malformed JSON %s → 400", bad[i]);
        CHECK(http("PATCH", rpath, bad[i]) == 400, msg);
    }
    memset(deep, '[', 64);
    memset(deep + 64, ']', 64);
    CHECK(http("PATCH", rpath, deep) == 400, "64 nested arrays → 400, no crash");

    /* RFC 8259 escapes are decoded; output escapes control characters. */
    CHECK(http("PATCH", rpath,
               "{\"transport_file\":{\"type\":\"application/sdp\",\"data\":"
               "\"v=0\\r\\no=- 1 1 IN IP4 127.0.0.1\\r\\ns=caf\\u00e9 \\ud83d\\ude00 \\u20ac "
               "\\\"q\\\" \\/ \\u00C9 \\b\\f\\t\\r\\nt=0 0\\r\\nm=video 51200 RTP/AVP 96\\r\\n"
               "c=IN IP4 239.8.8.8/32\\r\\n\"}}") == 200,
          "transport_file with escapes → 200");
    CHECK(json_valid(body_of()), "staged with control characters is valid JSON");
    CHECK(has(body_of(), "caf\xc3\xa9 \xf0\x9f\x98\x80 \xe2\x82\xac"),
          "\\u escapes and a surrogate pair decode to UTF-8");
    CHECK(has(body_of(), "\\\"q\\\" / \xc3\x89 "), "quote, solidus and upper-case \\u round-trip");
    CHECK(has(body_of(), "\\u0008\\u000c\\t"), "backspace/formfeed/tab escaped on output");
    CHECK(http("PATCH", rpath, "{\"transport_file\":{\"data\":null,\"type\":null}}") == 200,
          "clear transport_file");
}

static void test_transport_file_too_large(void)
{
    static char body[12000];
    char rpath[200];
    size_t o;

    snprintf(rpath, sizeof rpath, CONN "/single/receivers/%s/staged", g_rx_b);
    o = (size_t)snprintf(body, sizeof body,
                         "{\"transport_file\":{\"type\":\"application/sdp\",\"data\":\"v=0\\r\\n");
    while (o + 64 < sizeof body)
        o += (size_t)snprintf(body + o, sizeof body - o, "a=x-padding:%040d\\r\\n", 0);
    snprintf(body + o, sizeof body - o, "\"}}");
    CHECK(http("PATCH", rpath, body) == 400 ||
              (json_valid(body_of()) && has(body_of(), "x-padding")),
          "a large transport_file is either refused (400) or kept whole");
}

/* Header and body in separate TCP segments, as many clients send them. */
static void test_split_body(void)
{
    char req[512], path[200];
    const char *b = "{\"transport_params\":[{\"destination_port\":51234}]}";
    int fd, n;
    ssize_t r, off = 0;

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_b);
    n = snprintf(req, sizeof req,
                 "PATCH %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                 "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                 path, strlen(b));
    fd = connect_node();
    CHECK(fd >= 0, "connect");
    if (fd < 0)
        return;
    send(fd, req, (size_t)n, MSG_NOSIGNAL);
    usleep(100 * 1000);
    send(fd, b, strlen(b), MSG_NOSIGNAL);
    memset(g_resp, 0, sizeof g_resp);
    while ((size_t)off + 1 < sizeof g_resp &&
           (r = recv(fd, g_resp + off, sizeof g_resp - 1 - (size_t)off, 0)) > 0)
        off += r;
    close(fd);
    CHECK(!strncmp(g_resp, "HTTP/1.1 200", 12), "body after the headers is read");
    CHECK(has(compact(body_of()), "\"destination_port\":51234"), "split body applied");
}

/* add_* and activate report whether they took effect: whatever they accept is served. */
static void test_capacity_reported(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosSenderConfig tx = {0};
    const char *loop = "127.0.0.1";
    static char sdp[9000], path[256];
    char tx_id[64];
    int i, added = 0, listed = 0;
    size_t o;
    const char *p;

    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "capacity";
    CHECK(start(&cfg, &s), "create");
    for (i = 0; i < 40; i++) {
        NvDsNmosReceiverConfig rx = {0};
        static char r[256];
        snprintf(r, sizeof r, "v=0\na=x-nvds-id:cap-%d\nm=video %d RTP/AVP 96\n", i, 40000 + 2 * i);
        rx.sdp = r;
        added += add_nmos_receiver_to_node_server(&s, &rx) ? 1 : 0;
    }
    CHECK(added > 0, "receivers can be added");
    CHECK(http("GET", NODE "/receivers", NULL) == 200 && json_valid(body_of()), "receivers");
    for (p = compact(body_of()); (p = strstr(p, "\"label\":\"cap-")) != NULL; p++)
        listed++;
    CHECK(listed == added, "exactly the receivers whose add returned true are served");

    o = (size_t)snprintf(sdp, sizeof sdp,
                         "v=0\na=x-nvds-id:big\nm=video 5000 RTP/AVP 96\nc=IN IP4 239.9.9.9/32\n");
    while (o + 48 < sizeof sdp)
        o += (size_t)snprintf(sdp + o, sizeof sdp - o, "a=x-padding:%030d\n", 0);
    tx.sdp = sdp;
    if (add_nmos_sender_to_node_server(&s, &tx)) {
        CHECK(id_for("senders", "big", tx_id), "big sender listed");
        snprintf(path, sizeof path, CONN "/single/senders/%s/transportfile", tx_id);
        CHECK(http("GET", path, NULL) == 200 && !strcmp(body_of(), sdp),
              "an accepted SDP is served whole");
    }
    else {
        CHECK(!id_for("senders", "big", tx_id), "refused sender is not served");
    }
    tx.sdp = "v=0\na=x-nvds-id:small\nm=video 5000 RTP/AVP 96\nc=IN IP4 239.9.9.9/32\n";
    CHECK(add_nmos_sender_to_node_server(&s, &tx), "small sender");
    CHECK(id_for("senders", "small", tx_id), "small sender id");
    {
        static char act[sizeof sdp + 64];
        snprintf(act, sizeof act, "v=0\na=x-nvds-id:small\n%s", sdp + 20);
        if (nmos_connection_rtp_activate(&s, "small", act)) {
            snprintf(path, sizeof path, CONN "/single/senders/%s/transportfile", tx_id);
            CHECK(http("GET", path, NULL) == 200 && !strcmp(body_of(), act),
                  "an accepted activation SDP is served whole");
        }
    }
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

static void test_scheduled_nanoseconds_carry(void)
{
    char path[200];
    int i;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_b);
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_scheduled_relative\","
               "\"requested_time\":\"0:999999999\"}}") == 202,
          "relative activation just under a second → 202");
    for (i = 0; i < 300 && g_act_n == 0; i++)
        usleep(10 * 1000);
    CHECK(g_act_n == 1, "relative activation fires about a second later");
}

static void test_callback_removes_resource(void)
{
    char path[200];
    int st;

    reset_cb();
    g_remove_in_cb = 1;
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_c);
    st = http("PATCH", path,
              "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"}}");
    CHECK(g_act_n == 1 && !strcmp(g_act_id, "source-c"), "callback ran");
    CHECK(st >= 400 && json_valid(body_of()), "receiver removed by its callback → error response");
    CHECK(http("GET", path, NULL) == 404, "receiver is gone");
    g_remove_in_cb = 0;
}

static void test_readd_updates(void)
{
    NvDsNmosReceiverConfig rx = {0};
    char path[200], id2[64];
    static const char *k_rx_b2 = "v=0\n"
                                 "o=- 2 2 IN IP4 127.0.0.1\n"
                                 "s=no interface, reconfigured\n"
                                 "t=0 0\n"
                                 "a=x-nvds-id:source-b\n"
                                 "m=video 51500 RTP/AVP 96\n"
                                 "c=IN IP4 239.3.3.44/32\n"
                                 "a=rtpmap:96 raw/90000\n";
#define LONG_ID                                                                                    \
    "an-identifier-that-is-long-indeed-longer-than-most-labels-would-ever-be-for-a-receiver"
    static const char *k_long = "v=0\na=x-nvds-id:" LONG_ID "\nm=video 5 RTP/AVP 96\n";
    static const char *k_long_id = LONG_ID;

    rx.sdp = k_rx_b2;
    CHECK(add_nmos_receiver_to_node_server(&g_server, &rx), "re-add with the same x-nvds-id");
    CHECK(id_for("receivers", "source-b", id2) && !strcmp(id2, g_rx_b),
          "same x-nvds-id keeps the same receiver");
    CHECK(http("GET", NODE "/receivers", NULL) == 200, "receivers");
    {
        const char *c = compact(body_of());
        const char *p = strstr(c, "\"label\":\"source-b\"");
        CHECK(p && !strstr(p + 1, "\"label\":\"source-b\""), "listed once");
    }
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx_b);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"destination_port\":51500"), "new SDP's transport applies");

    /* Whatever the identifier's length, it either is refused or identifies the receiver. */
    rx.sdp = k_long;
    if (add_nmos_receiver_to_node_server(&g_server, &rx)) {
        char got[64];
        CHECK(id_for("receivers", k_long_id, got), "long x-nvds-id is the label");
        CHECK(remove_nmos_receiver_from_node_server(&g_server, k_long_id),
              "receiver added with a long x-nvds-id is removed by that id");
    }
    CHECK(http("GET", NODE "/receivers", NULL) == 200 && json_valid(body_of()),
          "receivers stay valid JSON");
}

static void test_ptp_clock_variants(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosSenderConfig tx[2];
    const char *loop = "127.0.0.1";

    tx[0].sdp = "v=0\na=x-nvds-id:s0\nm=video 5000 RTP/AVP 96\n"
                "a=ts-refclk:ptp=IEEE1588-2008:traceable\n";
    tx[1].sdp = "v=0\na=x-nvds-id:s1\nm=video 5002 RTP/AVP 96\n"
                "a=ts-refclk:ptp=IEEE1588-2008:08-00-11-FF-FE-21-E1-ZZ:0\n";
    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "clock";
    cfg.senders = tx;
    cfg.num_senders = 2;
    CHECK(start(&cfg, &s), "create with unusable ts-refclk");
    CHECK(http("GET", NODE "/self", NULL) == 200, "self");
    CHECK(has(compact(body_of()), "\"ref_type\":\"internal\"") &&
              !has(compact(body_of()), "\"ref_type\":\"ptp\""),
          "ts-refclk without a valid grandmaster id → internal clock");
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

/* ------------------------------------------------------------ HTTP layer --- */

static void test_http_layer(void)
{
    static char big[16384];
    char req[512];
    int n, fd;

    CHECK(http("GET", "/", NULL) == 200 && has(body_of(), "x-nmos/"), "GET / lists x-nmos/");
    CHECK(http("GET", "/x-nmos/connection", NULL) == 200 && has(body_of(), "v1.1/"),
          "GET /x-nmos/connection lists v1.1/");
    CHECK(http("GET", NODE "/self?format=json", NULL) == 200, "query string ignored");
    CHECK(http("GET", NODE "/self///", NULL) == 200, "trailing slashes ignored");
    CHECK(http("DELETE", NODE "/self", NULL) == 405, "DELETE on a read-only resource → 405");
    CHECK(http("DELETE", NODE "/nothing", NULL) == 404, "DELETE on nothing → 404");
    CHECK(http("GET", CONN "/single/other", NULL) == 404, "single/other → 404");
    CHECK(http("GET", CONN "/single/sendersX", NULL) == 404, "single/sendersX → 404");
    CHECK(http("GET", CONN "/single/senders/0123456789012345678901234567890123456789abc", NULL) ==
              404,
          "over-long id → 404");
    {
        char path[200];
        snprintf(path, sizeof path, CONN "/single/senders/%s/staged/x", g_tx_rgb);
        CHECK(http("GET", path, NULL) == 404, "path below staged → 404");
        snprintf(path, sizeof path, CONN "/single/senders/%s/nothing", g_tx_rgb);
        CHECK(http("GET", path, NULL) == 404, "unknown IS-05 sub-resource → 404");
        snprintf(path, sizeof path, CONN "/single/receivers/%s/transportfile", g_rx_b);
        CHECK(http("GET", path, NULL) == 404, "receivers have no transportfile");
    }

    /* Malformed requests. */
    n = snprintf(req, sizeof req, "GARBAGE\r\n\r\n");
    CHECK(raw(req, (size_t)n, 0) == 400, "request line without a target → 400");
    n = snprintf(req, sizeof req, "GET x-nmos HTTP/1.1\r\n\r\n");
    CHECK(raw(req, (size_t)n, 0) == 400, "target not starting with / → 400");
    n = snprintf(req, sizeof req, "PATCH / HTTP/1.1\r\nContent-Length: -5\r\n\r\n");
    CHECK(raw(req, (size_t)n, 0) == 400, "negative Content-Length → 400");
    n = snprintf(req, sizeof req, "PATCH / HTTP/1.1\r\nContent-Length: 10000000\r\n\r\n");
    CHECK(raw(req, (size_t)n, 0) == 413, "body over the limit → 413");
    n = snprintf(req, sizeof req, "PATCH / HTTP/1.1\r\nContent-Length: 100\r\n\r\n{\"a\":");
    CHECK(raw(req, (size_t)n, 1) == 400, "body shorter than Content-Length → 400");
    n = snprintf(req, sizeof req, "GET / HTTP/1.1\r\nHost: x");
    CHECK(raw(req, (size_t)n, 1) == 400, "headers never terminated → 400");
    memcpy(big, "GET / HTTP/1.1\r\nX-Pad: ", 23);
    memset(big + 23, 'a', sizeof big - 23);
    CHECK(raw(big, sizeof big, 0) / 100 == 4, "header block over 16 KiB → 4xx");
    fd = connect_node();
    if (fd >= 0)
        close(fd); /* connect and leave without a request */
    CHECK(http("GET", NODE "/self", NULL) == 200, "server keeps serving");
}

/* -------------------------------------------------- host address spellings --- */

/* "localhost" and the IPv4 wildcard are host addresses the node is reachable on. */
static void test_host_address_spellings(void)
{
    static const char *spellings[] = {"localhost", "0.0.0.0"};
    size_t i;

    for (i = 0; i < sizeof spellings / sizeof spellings[0]; i++) {
        NvDsNmosNodeConfig cfg = {0};
        NvDsNmosNodeServer s;
        char msg[96];

        cfg.host_addresses = &spellings[i];
        cfg.num_host_addresses = 1;
        cfg.seed = "spelling";
        snprintf(msg, sizeof msg, "create with host address %s", spellings[i]);
        CHECK(start(&cfg, &s), msg);
        snprintf(msg, sizeof msg, "host address %s → served on loopback", spellings[i]);
        CHECK(http("GET", NODE "/self", NULL) == 200 && json_valid(body_of()), msg);
        CHECK(destroy_nmos_node_server(&s), "destroy");
    }
}

/* Configuration arrays are taken whole or the create fails; nothing is dropped. */
static void test_config_arrays_whole(void)
{
    static const char *hosts[9] = {"127.0.0.1", "127.0.0.2", "127.0.0.3", "127.0.0.4", "127.0.0.5",
                                   "127.0.0.6", "127.0.0.7", "127.0.0.8", "127.0.0.9"};
    static const char *fns[9] = {"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9"};
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosAssetConfig asset = {0};
    size_t i;

    cfg.host_addresses = hosts;
    cfg.num_host_addresses = 9;
    cfg.seed = "arrays";
    if (start(&cfg, &s)) {
        int all = http("GET", NODE "/self", NULL) == 200;
        for (i = 0; i < 9 && all; i++) {
            char needle[64];
            snprintf(needle, sizeof needle, "{\"host\":\"%s\"", hosts[i]);
            all = has(compact(body_of()), needle);
        }
        CHECK(all, "nine host addresses accepted → nine api.endpoints");
        CHECK(destroy_nmos_node_server(&s), "destroy");
    }
    else
        CHECK(s.impl == NULL, "nine host addresses refused → server left uninitialised");

    memset(&cfg, 0, sizeof cfg);
    cfg.host_addresses = hosts;
    cfg.num_host_addresses = 1;
    cfg.seed = "arrays";
    asset.manufacturer = "Acme";
    asset.product = "Widget";
    asset.instance_id = "1";
    asset.functions = fns;
    asset.num_functions = 9;
    cfg.asset_tags = &asset;
    if (start(&cfg, &s)) {
        CHECK(http("GET", NODE "/self", NULL) == 200 && has(compact(body_of()), "\"F9\""),
              "nine asset functions accepted → all nine tagged");
        CHECK(destroy_nmos_node_server(&s), "destroy");
    }
    else
        CHECK(s.impl == NULL, "nine asset functions refused → server left uninitialised");
}

/* --------------------------------------------------------- SDP edge cases --- */

static void test_sdp_edge_cases(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosReceiverConfig rx[3];
    NvDsNmosSenderConfig tx[3];
    const char *loop = "127.0.0.1";
    static char f[RESP_SZ];
    char id[64], path[200];
    const char *c;
    int i;

    /* RFC 4570 source-filter that names no source address (trailing blank). */
    rx[0].sdp = "v=0\na=x-nvds-id:edge-nosrc\nm=video 5000 RTP/AVP 96\n"
                "c=IN IP4 239.5.5.5/32\na=source-filter: incl IN IP4 239.5.5.5 \n";
    /* No media section at all. */
    rx[1].sdp = "v=0\na=x-nvds-id:edge-nomedia\n";
    /* RFC 4566: blank lines are not SDP lines; an activation must not produce one. */
    rx[2].sdp = "v=0\na=x-nvds-id:edge-blank\n\nm=video 5002 RTP/AVP 96\nc=IN IP4 239.6.6.6/32\n";
    /* ST 2110-20 exactframerate with a zero denominator; an fmtp without parameters. */
    tx[0].sdp = TX("edge-rate", "52100", "width=1280; height=720; exactframerate=25/0");
    tx[1].sdp = "v=0\na=x-nvds-id:edge-fmtp\nm=video 52102 RTP/AVP 96\n"
                "c=IN IP4 239.7.7.7/32\na=rtpmap:96 raw/90000\na=fmtp:96\n";
    tx[2].sdp = TX("edge-ok", "52104", "width=640; height=480");
    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "sdp-edges";
    cfg.receivers = rx;
    cfg.num_receivers = 3;
    cfg.senders = tx;
    cfg.num_senders = 3;
    cfg.rtp_connection_activated = on_activate;
    CHECK(start(&cfg, &s), "create with SDP edge cases");

    CHECK(id_for("receivers", "edge-nosrc", id), "edge-nosrc id");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", id);
    CHECK(http("GET", path, NULL) == 200 && json_valid(body_of()), "edge-nosrc active");
    c = compact(body_of());
    CHECK(has(c, "\"source_ip\":null") && has(c, "\"multicast_ip\":\"239.5.5.5\""),
          "source-filter without a source address → IS-05 source_ip null");

    CHECK(id_for("receivers", "edge-nomedia", id), "edge-nomedia id");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", id);
    CHECK(http("GET", path, NULL) == 200 && json_valid(body_of()), "edge-nomedia active");
    c = compact(body_of());
    {
        const char *tp = strstr(c, "\"transport_params\":[{");
        CHECK(tp && strstr(tp, "\"destination_port\":") && !strstr(tp, "},{"),
              "SDP without m= → one IS-05 leg");
    }

    CHECK(id_for("receivers", "edge-blank", id), "edge-blank id");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", id);
    reset_cb();
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"}}") == 200,
          "activate edge-blank");
    CHECK(g_act_n == 1 && g_act_sdp[0] && !strstr(g_act_sdp, "\n\n") &&
              !strstr(g_act_sdp, "\r\n\r\n"),
          "activated SDP has no blank line");

    CHECK(flow_of("edge-rate", f, sizeof f), "edge-rate flow");
    CHECK(has(f, "\"frame_width\":1280") && !has(f, "\"denominator\":0"),
          "exactframerate x/0 never yields an IS-04 rational with denominator 0");
    CHECK(flow_of("edge-fmtp", f, sizeof f), "edge-fmtp flow");
    CHECK(has(f, "\"frame_width\":") && has(f, "\"components\":["),
          "fmtp without parameters → a complete flow_video_raw");

    /* IS-05 scheduled relative activation shorter than any polling interval. */
    CHECK(id_for("receivers", "edge-nosrc", id), "edge-nosrc id");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", id);
    reset_cb();
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_scheduled_relative\","
               "\"requested_time\":\"0:50000000\"}}") == 202,
          "relative activation in 50 ms → 202");
    for (i = 0; i < 100 && g_act_n == 0; i++)
        usleep(10 * 1000);
    CHECK(g_act_n == 1, "relative activation in 50 ms fires");

    /* RFC 8259 allows \u0000, but no IS-05 UUID or address contains NUL. */
    reset_cb();
    CHECK(http("PATCH", path, "{\"sender_id\":\"\\u0000\"}") == 400, "sender_id \"\\u0000\" → 400");
    CHECK(g_act_n == 0, "rejected PATCH does not activate");
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

/* IS-05: an activation that cannot be applied is a 500, and /active stays as it was. */
static void test_activation_sdp_too_large(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosReceiverConfig rx = {0};
    const char *loop = "127.0.0.1";
    static char sdp[4096];
    char id[64], path[200];
    size_t o;
    int st;

    o = (size_t)snprintf(sdp, sizeof sdp,
                         "v=0\na=x-nvds-id:edge-full\nm=video 5004 RTP/AVP 96\nc=IN IP4 "
                         "127.0.0.1\n");
    while (o + 21 < sizeof sdp - 8)
        o += (size_t)snprintf(sdp + o, sizeof sdp - o, "a=x-padding:%07d\n", 0);
    rx.sdp = sdp;
    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "sdp-full";
    cfg.receivers = &rx;
    cfg.num_receivers = 1;
    cfg.rtp_connection_activated = on_activate;
    CHECK(start(&cfg, &s), "create with an SDP just under 4 KiB");
    CHECK(id_for("receivers", "edge-full", id), "edge-full id");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", id);
    reset_cb();
    st = http(
        "PATCH", path,
        "{\"master_enable\":true,\"transport_params\":[{\"multicast_ip\":\"239.200.200.200\","
        "\"source_ip\":\"192.168.100.100\"}],\"activation\":{\"mode\":\"activate_immediate\"}}");
    if (st == 200)
        CHECK(g_act_n == 1 && strstr(g_act_sdp, "239.200.200.200"),
              "activation accepted → the application gets the whole SDP");
    else {
        CHECK(st == 500 && json_valid(body_of()), "activation that does not fit → 500 error JSON");
        CHECK(g_act_n == 0, "application not called with a truncated SDP");
        snprintf(path, sizeof path, CONN "/single/receivers/%s/active", id);
        CHECK(http("GET", path, NULL) == 200 && !has(compact(body_of()), "239.200.200.200"),
              "failed activation leaves /active unchanged");
    }
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

/* The value of response header `name` (case-insensitive), or "" if absent. */
static const char *header_value(const char *name)
{
    static char val[256];
    const char *end = strstr(g_resp, "\r\n\r\n");
    const char *p = strstr(g_resp, "\r\n");
    size_t n = strlen(name);

    val[0] = 0;
    while (p && end && p < end) {
        const char *line = p + 2;
        const char *eol = strstr(line, "\r\n");
        if (!eol)
            break;
        if ((size_t)(eol - line) > n && strncasecmp(line, name, n) == 0 && line[n] == ':') {
            const char *v = line + n + 1;
            size_t len;
            while (*v == ' ')
                v++;
            len = (size_t)(eol - v);
            if (len >= sizeof val)
                len = sizeof val - 1;
            memcpy(val, v, len);
            val[len] = 0;
            return val;
        }
        p = eol;
    }
    return val;
}

/*
 * IS-04 v1.3 Node API RAML: /receivers/{receiverId}/target only has PUT.
 * nmos-cpp registers only PUT on /receivers/{resourceId}/target (node_api.cpp);
 * its api_router answers any other method on a UUID-shaped id with 405 and
 * "Allow: PUT, OPTIONS" plus the standard NMOS error body, whether or not the
 * receiver exists (api_router.cpp handle_method_not_allowed, api_utils.cpp
 * make_api_finally_handler). An id that is not UUID-shaped matches no route:
 * 404. HEAD is handled as GET without a body.
 */
static void test_target_methods(void)
{
    static const char *k_405 = "{\"code\":405,\"error\":\"Method Not Allowed\",\"debug\":null}";
    char path[256];

    snprintf(path, sizeof path, NODE "/receivers/%s/target", g_rx_a);
    CHECK(http("GET", path, NULL) == 405, "GET target of a known receiver → 405");
    CHECK(strcmp(header_value("Allow"), "PUT, OPTIONS") == 0, "GET target: Allow: PUT, OPTIONS");
    CHECK(strcmp(compact(body_of()), k_405) == 0, "GET target: NMOS error body");
    CHECK(http("HEAD", path, NULL) == 405, "HEAD target → 405");
    CHECK(strcmp(header_value("Allow"), "PUT, OPTIONS") == 0, "HEAD target: Allow header");
    CHECK(body_of()[0] == 0, "HEAD target: no body");
    CHECK(http("DELETE", path, NULL) == 405, "DELETE target → 405");
    CHECK(strcmp(header_value("Allow"), "PUT, OPTIONS") == 0, "DELETE target: Allow header");
    CHECK(strcmp(compact(body_of()), k_405) == 0, "DELETE target: NMOS error body");
    CHECK(http("GET", NODE "/receivers/0badc0de-0000-4000-8000-000000000000/target", NULL) == 405,
          "GET target of an unknown UUID receiver → 405 (method checked before the id)");
    CHECK(strcmp(header_value("Allow"), "PUT, OPTIONS") == 0, "unknown receiver: Allow header");
    CHECK(http("GET", NODE "/receivers/not-a-uuid/target", NULL) == 404,
          "GET target of a non-UUID id → 404");
    CHECK(header_value("Allow")[0] == 0, "404 has no Allow header");
    CHECK(http("PUT", NODE "/receivers/0badc0de-0000-4000-8000-000000000000-and-more/target",
               "{}") == 404,
          "PUT target with an over-long receiver id → 404");
    CHECK(http("PUT", NODE "/receivers/not-a-uuid/target", "not json") == 404,
          "PUT target of a non-UUID id → 404 before the body is read");
}

/*
 * Every 405 carries the nmos-cpp Allow header: the methods of the routes that
 * match the path, in registration order, then OPTIONS, then HEAD when GET is
 * among them (api_router.cpp handle_method_not_allowed, api_utils.cpp
 * make_api_finally_handler). IS-04 resources are GET only (node_api.cpp);
 * IS-05 /bulk/{type} is POST only, /single/.../staged registers PATCH before
 * the GET of {staged,active} (connection_api.cpp).
 */
static void test_allow_header(void)
{
    static const char *k_405 = "{\"code\":405,\"error\":\"Method Not Allowed\",\"debug\":null}";
    static const struct {
        const char *method, *fmt, *allow;
    } cases[] = {
        {"DELETE", NODE "/self", "GET, OPTIONS, HEAD"},
        {"POST", NODE "/receivers/%s", "GET, OPTIONS, HEAD"},
        {"PUT", NODE "/devices", "GET, OPTIONS, HEAD"},
        {"DELETE", "/x-nmos", "GET, OPTIONS, HEAD"},
        {"GET", CONN "/bulk/senders", "POST, OPTIONS"},
        {"HEAD", CONN "/bulk/receivers", "POST, OPTIONS"},
        {"PUT", CONN "/single/receivers/%s/staged", "PATCH, GET, OPTIONS, HEAD"},
        {"PATCH", CONN "/single/receivers/%s/active", "GET, OPTIONS, HEAD"},
        {"POST", CONN "/single/receivers/%s/constraints", "GET, OPTIONS, HEAD"},
    };
    char path[256], msg[320];
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int head = strcmp(cases[i].method, "HEAD") == 0;
        int bodyless =
            head || strcmp(cases[i].method, "GET") == 0 || strcmp(cases[i].method, "DELETE") == 0;
        snprintf(path, sizeof path, cases[i].fmt, g_rx_a);
        snprintf(msg, sizeof msg, "%s %s → 405", cases[i].method, cases[i].fmt);
        CHECK(http(cases[i].method, path, bodyless ? NULL : "{}") == 405, msg);
        snprintf(msg, sizeof msg, "%s %s: Allow: %s", cases[i].method, cases[i].fmt,
                 cases[i].allow);
        CHECK(strcmp(header_value("Allow"), cases[i].allow) == 0, msg);
        if (!head) {
            snprintf(msg, sizeof msg, "%s %s: NMOS error body", cases[i].method, cases[i].fmt);
            CHECK(strcmp(compact(body_of()), k_405) == 0, msg);
        }
    }
    CHECK(http("GET", NODE "/self", NULL) == 200 && header_value("Allow")[0] == 0,
          "a 200 has no Allow header");
}

/* A response that does not fit is a 5xx error, never a truncated 200. */
static void test_oversized_responses(void)
{
    static NvDsNmosReceiverConfig rx[32];
    static char sdps[32][512], ctl[128], body[RESP_SZ - 1024];
    static const char *fns[8];
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer s;
    NvDsNmosAssetConfig asset = {0};
    const char *loop = "127.0.0.1";
    char id[64];
    size_t o;
    int i, st;

    memset(ctl, 0x01, sizeof ctl - 1);
    for (i = 0; i < 8; i++)
        fns[i] = ctl + 64;
    for (i = 0; i < 32; i++) {
        snprintf(sdps[i], sizeof sdps[i],
                 "v=0\na=x-nvds-id:big-%d\na=x-nvds-group-hint:%s\nm=video %d RTP/AVP 96\n", i, ctl,
                 30000 + 2 * i);
        rx[i].sdp = sdps[i];
    }
    asset.manufacturer = ctl;
    asset.product = ctl;
    asset.instance_id = ctl;
    asset.functions = fns;
    asset.num_functions = 8;
    cfg.host_addresses = &loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "oversized";
    cfg.asset_tags = &asset;
    cfg.receivers = rx;
    cfg.num_receivers = 32;
    CHECK(start(&cfg, &s), "create 32 receivers with control-character tags");
    st = http("GET", NODE "/receivers", NULL);
    CHECK(json_valid(body_of()) && (st == 200 || st == 500),
          "receivers list → valid JSON: whole (200) or an error (500)");

    if (st == 200)
        CHECK(id_for("receivers", "big-31", id), "a whole list names every receiver");
    /* Bulk: every item is answered with an error naming the type it refused. */
    {
        char rid[64] = "";
        char path[200];
        snprintf(path, sizeof path, CONN "/single/receivers");
        if (http("GET", path, NULL) == 200) {
            const char *p = strchr(body_of(), '"');
            if (p)
                snprintf(rid, sizeof rid, "%.36s", p + 1);
        }
        CHECK(rid[0], "a receiver id from the Connection API");
        /* An error that quotes the client's control characters is still JSON. */
        {
            char one[256];
            int k;
            snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", rid);
            o = (size_t)snprintf(body, sizeof body,
                                 "{\"transport_file\":{\"data\":\"v=0\",\"type\":\"");
            for (k = 0; k < 159; k++)
                o += (size_t)snprintf(body + o, sizeof body - o, "\\u0001");
            snprintf(body + o, sizeof body - o, "\"}}");
            st = http("PATCH", path, body);
            snprintf(one, sizeof one, "unsupported transport_file type → 400 (got %d) with JSON",
                     st);
            CHECK(st == 400 && json_valid(body_of()), one);
        }
        o = (size_t)snprintf(body, sizeof body, "[");
        for (i = 0; i < 130 && o + 1200 < sizeof body; i++) {
            int k;
            o += (size_t)snprintf(
                body + o, sizeof body - o,
                "%s{\"id\":\"%s\",\"params\":{\"transport_file\":{\"data\":\"v=0\","
                "\"type\":\"",
                i ? "," : "", rid);
            for (k = 0; k < 159; k++)
                o += (size_t)snprintf(body + o, sizeof body - o, "\\u0001");
            o += (size_t)snprintf(body + o, sizeof body - o, "\"}}}");
        }
        snprintf(body + o, sizeof body - o, "]");
        st = http("POST", CONN "/bulk/receivers", body);
        CHECK(json_valid(body_of()) && (st == 200 || st == 500),
              "bulk response → valid JSON: whole (200) or an error (500)");
    }
    CHECK(http("GET", NODE "/self", NULL) == 200, "server keeps serving");
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

int main(void)
{
    test_config_validation();
    test_host_address_spellings();
    test_config_arrays_whole();
    test_sdp_edge_cases();
    test_activation_sdp_too_large();
    test_oversized_responses();
    test_port_in_use_and_reinit();
    test_defaults_host_name_and_seed();
    test_log_filtering();
    test_ptp_clock_variants();
    test_capacity_reported();

    if (!start_main()) {
        fprintf(stderr, "FAIL: could not start node\n");
        return 1;
    }
    CHECK(id_for("receivers", "source-a", g_rx_a), "resolve source-a");
    CHECK(id_for("receivers", "source-b", g_rx_b), "resolve source-b");
    CHECK(id_for("receivers", "source-c", g_rx_c), "resolve source-c");
    CHECK(id_for("senders", "sink-auto", g_tx_auto), "resolve sink-auto");
    CHECK(id_for("senders", "sink-rgb", g_tx_rgb), "resolve sink-rgb");

    test_is04_node_and_tags();
    test_is04_flow_shapes();
    test_is04_receiver_caps();
    test_is05_sdp_inheritance();
    test_is05_sender_auto();
    test_is05_validation();
    test_json_syntax();
    test_scheduled_nanoseconds_carry();
    test_transport_file_too_large();
    test_split_body();
    test_http_layer();
    test_readd_updates();
    test_callback_removes_resource();
    test_target_methods();
    test_allow_header();

    CHECK(destroy_nmos_node_server(&g_server), "destroy");
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsnmos_api: ok\n");
    return 0;
}
