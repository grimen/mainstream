/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for libnvdsnmos, remainder story #384. Derived from:
 *
 *   includes/nvdsnmos.h: nmos_connection_rtp_activation_callback (IS-05
 *     activation → (id = x-nvds-id, sdp | NULL); "new data only updates the
 *     transport parameters ... not the media format"; 'inactive' marks a
 *     disabled leg; x-nvds-iface-ip (receiver), x-nvds-src-port (sender);
 *     ts-refclk specifies the node clock), nmos_connection_rtp_activate.
 *   AMWA IS-05 v1.1 Connection API: /single + /bulk, constraints / staged /
 *     active / transportfile / transporttype, PATCH staged with immediate and
 *     scheduled activation, 423 while a scheduled activation is pending,
 *     receiver transport_file with transport_params taking precedence, CORS.
 *   AMWA IS-04 v1.3 Node API: flow_video_raw / flow_audio_raw / source_audio
 *     required attributes, clock_ptp, subscription + version on activation
 *     ("Interoperability - IS-04" in IS-05).
 *
 * Loopback only. No registry, no mDNS, no ST 2110 NIC.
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

#define RESP_SZ 65536
#define CONN "/x-nmos/connection/v1.1"
#define NODE "/x-nmos/node/v1.3"

static const char *k_loop = "127.0.0.1";

/* ST 2110-20 receiver, single leg, as in deepstream-nmos/configs but on loopback. */
static const char *k_rx_video =
    "v=0\r\n"
    "o=- 1443716955 1443716955 IN IP4 127.0.0.1\r\n"
    "s=SMPTE ST2110-20 1080p Receiver\r\n"
    "t=0 0\r\n"
    "a=x-nvds-id:source-0\r\n"
    "m=video 50008 RTP/AVP 96\r\n"
    "c=IN IP4 239.1.1.1/64\r\n"
    "a=x-nvds-iface-ip:127.0.0.1\r\n"
    "a=rtpmap:96 raw/90000\r\n"
    "a=fmtp:96 sampling=YCbCr-4:2:2; width=1920; height=1080; exactframerate=30000/1001; "
    "depth=10; TCS=SDR; colorimetry=BT709; PM=2110GPM; SSN=ST2110-20:2017; TP=2110TPN;\r\n";

/* ST 2022-7 two-leg receiver. */
static const char *k_rx_dual =
    "v=0\r\n"
    "o=- 1 1 IN IP4 127.0.0.1\r\n"
    "s=ST2022-7 receiver\r\n"
    "t=0 0\r\n"
    "a=x-nvds-id:source-2\r\n"
    "a=group:DUP primary secondary\r\n"
    "m=video 50020 RTP/AVP 96\r\n"
    "c=IN IP4 239.2.2.1/64\r\n"
    "a=x-nvds-iface-ip:127.0.0.1\r\n"
    "a=rtpmap:96 raw/90000\r\n"
    "a=fmtp:96 sampling=YCbCr-4:2:2; width=1920; height=1080; exactframerate=25; depth=10; "
    "colorimetry=BT709; PM=2110GPM; SSN=ST2110-20:2017; TP=2110TPN;\r\n"
    "a=mid:primary\r\n"
    "m=video 50022 RTP/AVP 96\r\n"
    "c=IN IP4 239.2.2.2/64\r\n"
    "a=x-nvds-iface-ip:127.0.0.1\r\n"
    "a=rtpmap:96 raw/90000\r\n"
    "a=fmtp:96 sampling=YCbCr-4:2:2; width=1920; height=1080; exactframerate=25; depth=10; "
    "colorimetry=BT709; PM=2110GPM; SSN=ST2110-20:2017; TP=2110TPN;\r\n"
    "a=mid:secondary\r\n";

/* ST 2110-20 sender, 720p50 4:2:2 8-bit BT.2020 HLG, PTP reference clock. */
static const char *k_tx_video = "v=0\n"
                                "o=- 1443716955 1443716955 IN IP4 127.0.0.1\n"
                                "s=SMPTE ST2110-20 720p50 sender\n"
                                "t=0 0\n"
                                "a=x-nvds-id:sink-0\n"
                                "m=video 50004 RTP/AVP 96\n"
                                "c=IN IP4 239.1.1.2/64\n"
                                "a=source-filter: incl IN IP4 239.1.1.2 127.0.0.1\n"
                                "a=x-nvds-iface-ip:127.0.0.1\n"
                                "a=x-nvds-src-port:50004\n"
                                "a=rtpmap:96 raw/90000\n"
                                "a=fmtp:96 sampling=YCbCr-4:2:2; width=1280; height=720; "
                                "exactframerate=50; depth=8; TCS=HLG; colorimetry=BT2020; "
                                "PM=2110GPM; SSN=ST2110-20:2017; TP=2110TPN;\n"
                                "a=ts-refclk:ptp=IEEE1588-2008:08-00-11-FF-FE-21-E1-B0:127\n"
                                "a=mediaclk:direct=0\n";

/* ST 2110-30 sender, 4 ch L16 48 kHz, last line without newline (as in the sample). */
static const char *k_tx_audio = "v=0\n"
                                "o=- 955731720 0 IN IP4 127.0.0.1\n"
                                "s=SMPTE ST2110-30 sender\n"
                                "t=0 0\n"
                                "a=x-nvds-id:sink-1\n"
                                "m=audio 50006 RTP/AVP 97\n"
                                "c=IN IP4 239.1.1.3/64\n"
                                "a=x-nvds-iface-ip:127.0.0.1\n"
                                "a=rtpmap:97 L16/48000/4\n"
                                "a=ptime:1.000";

static const char *k_uuid_a = "a1b2c3d4-0000-4000-8000-000000000001";
static const char *k_uuid_missing = "0badc0de-0000-4000-8000-000000000000";

/* ---------------------------------------------------------------- HTTP --- */

static unsigned pick_port(void)
{
    int fd;
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;
    unsigned port = 0;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &alen) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static unsigned g_port;
static char g_resp[RESP_SZ];

/* Returns the HTTP status, fills g_resp with the raw response. */
static int http(const char *method, const char *path, const char *body)
{
    char req[16384];
    int fd, n, attempt;
    struct sockaddr_in addr;
    struct timeval tv;
    ssize_t r, off = 0;
    const char *p;

    if (body)
        n = snprintf(req, sizeof req,
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s",
                     method, path, g_port, strlen(body), body);
    else
        n = snprintf(req, sizeof req,
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n\r\n", method,
                     path, g_port);
    if (n <= 0 || (size_t)n >= sizeof req)
        return -1;
    for (attempt = 0; attempt < 50; attempt++) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        memset(&addr, 0, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)g_port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0)
            break;
        close(fd);
        fd = -1;
        usleep(20 * 1000);
    }
    if (fd < 0)
        return -1;
    if (send(fd, req, (size_t)n, 0) != n) {
        close(fd);
        return -1;
    }
    memset(g_resp, 0, sizeof g_resp);
    while ((size_t)off + 1 < sizeof g_resp) {
        r = recv(fd, g_resp + off, sizeof g_resp - 1 - (size_t)off, 0);
        if (r <= 0)
            break;
        off += r;
    }
    close(fd);
    if (strncmp(g_resp, "HTTP/1.", 7) != 0)
        return -1;
    p = strchr(g_resp, ' ');
    return p ? atoi(p + 1) : -1;
}

static const char *body_of(void)
{
    const char *p = strstr(g_resp, "\r\n\r\n");
    return p ? p + 4 : "";
}

static int header_has(const char *name, const char *value_part)
{
    const char *end = strstr(g_resp, "\r\n\r\n");
    const char *p = g_resp;
    size_t nl = strlen(name);

    while (p && end && p < end) {
        const char *eol = strstr(p, "\r\n");
        if (!eol)
            break;
        if ((size_t)(eol - p) > nl && strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            char line[512];
            size_t len = (size_t)(eol - p) < sizeof line - 1 ? (size_t)(eol - p) : sizeof line - 1;
            memcpy(line, p, len);
            line[len] = 0;
            if (!value_part || strstr(line + nl + 1, value_part))
                return 1;
        }
        p = eol + 2;
    }
    return 0;
}

/* ---------------------------------------------------------------- JSON --- */

/* Strict RFC 8259 syntax check (independent of the library's writer). */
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
    p++;
    while (*p && *p != '"') {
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
            else if (!strchr("\"\\/bfnrt", *p) || !*p)
                return NULL;
        }
        p++;
    }
    return *p == '"' ? p + 1 : NULL;
}

static const char *jv_number(const char *p)
{
    if (*p == '-')
        p++;
    if (*p == '0')
        p++;
    else if (isdigit((unsigned char)*p))
        while (isdigit((unsigned char)*p))
            p++;
    else
        return NULL;
    if (*p == '.') {
        p++;
        if (!isdigit((unsigned char)*p))
            return NULL;
        while (isdigit((unsigned char)*p))
            p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-')
            p++;
        if (!isdigit((unsigned char)*p))
            return NULL;
        while (isdigit((unsigned char)*p))
            p++;
    }
    return p;
}

static const char *jv_value(const char *p, int depth)
{
    if (!p || depth > 64)
        return NULL;
    p = jv_ws(p);
    if (*p == '{') {
        p = jv_ws(p + 1);
        if (*p == '}')
            return p + 1;
        for (;;) {
            p = jv_string(jv_ws(p));
            if (!p)
                return NULL;
            p = jv_ws(p);
            if (*p != ':')
                return NULL;
            p = jv_value(p + 1, depth + 1);
            if (!p)
                return NULL;
            p = jv_ws(p);
            if (*p == '}')
                return p + 1;
            if (*p != ',')
                return NULL;
            p++;
        }
    }
    if (*p == '[') {
        p = jv_ws(p + 1);
        if (*p == ']')
            return p + 1;
        for (;;) {
            p = jv_value(p, depth + 1);
            if (!p)
                return NULL;
            p = jv_ws(p);
            if (*p == ']')
                return p + 1;
            if (*p != ',')
                return NULL;
            p++;
        }
    }
    if (*p == '"')
        return jv_string(p);
    if (strncmp(p, "true", 4) == 0)
        return p + 4;
    if (strncmp(p, "false", 5) == 0)
        return p + 5;
    if (strncmp(p, "null", 4) == 0)
        return p + 4;
    return jv_number(p);
}

static int json_valid(const char *s)
{
    const char *e = jv_value(s, 0);
    return e && *jv_ws(e) == 0;
}

/* Whitespace-free copy (outside strings) so assertions are formatting-agnostic. */
static char g_compact[RESP_SZ];
static const char *compact(const char *s)
{
    size_t o = 0;
    int in_str = 0;

    for (; *s && o + 1 < sizeof g_compact; s++) {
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

/* Copy the string value of the first "key":"..." in compact JSON. */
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

static int has(const char *c, const char *needle)
{
    return strstr(c, needle) != NULL;
}

static int count_of(const char *s, const char *needle)
{
    int n = 0;
    size_t l = strlen(needle);

    while ((s = strstr(s, needle)) != NULL) {
        n++;
        s += l;
    }
    return n;
}

/* ------------------------------------------------------------- fixture --- */

static int g_act_n;
static char g_act_id[80];
static char g_act_sdp[8192];
static int g_act_sdp_null;
static int g_cb_result = 1;
static int g_cb_reenter;
static int g_cb_reenter_ok;

static bool on_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    g_act_n++;
    snprintf(g_act_id, sizeof g_act_id, "%s", id ? id : "");
    g_act_sdp_null = sdp == NULL;
    snprintf(g_act_sdp, sizeof g_act_sdp, "%s", sdp ? sdp : "");
    if (g_cb_reenter) {
        /* A callback that updates the node (e.g. adds a receiver) must not deadlock. */
        NvDsNmosReceiverConfig extra = {0};
        extra.sdp = "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=x\r\nt=0 0\r\na=x-nvds-id:source-9\r\n"
                    "m=video 50090 RTP/AVP 96\r\nc=IN IP4 239.9.9.9/64\r\n"
                    "a=rtpmap:96 raw/90000\r\n";
        g_cb_reenter_ok = add_nmos_receiver_to_node_server(server, &extra) ? 1 : 0;
    }
    return g_cb_result ? true : false;
}

static void reset_cb(void)
{
    g_act_n = 0;
    g_act_id[0] = 0;
    g_act_sdp[0] = 0;
    g_act_sdp_null = 0;
    g_cb_result = 1;
    g_cb_reenter = 0;
    g_cb_reenter_ok = 0;
}

static NvDsNmosNodeServer g_server;

static int start_node(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosReceiverConfig rx[2];
    NvDsNmosSenderConfig tx[2];
    int i;

    rx[0].sdp = k_rx_video;
    rx[1].sdp = k_rx_dual;
    tx[0].sdp = k_tx_video;
    tx[1].sdp = k_tx_audio;
    cfg.host_name = "nmos-node.local";
    cfg.host_addresses = &k_loop;
    cfg.num_host_addresses = 1;
    cfg.seed = "is05-contract";
    cfg.receivers = rx;
    cfg.num_receivers = 2;
    cfg.senders = tx;
    cfg.num_senders = 2;
    cfg.rtp_connection_activated = on_activate;
    memset(&g_server, 0, sizeof g_server);
    for (i = 0; i < 8; i++) {
        g_port = pick_port();
        cfg.http_port = g_port;
        if (g_port && create_nmos_node_server(&cfg, &g_server))
            return 1;
        memset(&g_server, 0, sizeof g_server);
    }
    return 0;
}

/* Resolve the IS-04 UUID of the sender/receiver whose label is the x-nvds-id. */
static int id_for(const char *kind, const char *nvds_id, char out[64])
{
    char path[256], label[128];
    char ids[16][64];
    int n = 0, i;
    const char *c, *p;

    snprintf(path, sizeof path, NODE "/%s/", kind);
    if (http("GET", path, NULL) != 200)
        return 0;
    c = compact(body_of());
    p = c;
    while (n < 16 && (p = strstr(p, "\"id\":\"")) != NULL) {
        p += 6;
        snprintf(ids[n], sizeof ids[n], "%.36s", p);
        n++;
    }
    for (i = 0; i < n; i++) {
        snprintf(path, sizeof path, NODE "/%s/%.36s", kind, ids[i]);
        if (http("GET", path, NULL) != 200)
            continue;
        c = compact(body_of());
        if (json_str(c, "label", label, sizeof label) && strcmp(label, nvds_id) == 0) {
            snprintf(out, 64, "%.36s", ids[i]);
            return 1;
        }
    }
    return 0;
}

static int is_tai(const char *s)
{
    const char *p = s;

    if (!isdigit((unsigned char)*p))
        return 0;
    while (isdigit((unsigned char)*p))
        p++;
    if (*p++ != ':' || !isdigit((unsigned char)*p))
        return 0;
    while (isdigit((unsigned char)*p))
        p++;
    return *p == 0;
}

static void wait_callbacks(int n, int ms)
{
    int i;

    for (i = 0; i < ms / 10 && g_act_n < n; i++)
        usleep(10 * 1000);
}

/* --------------------------------------------------------------- tests --- */

static char g_rx0[64], g_rx2[64], g_tx0[64], g_tx1[64];

static void test_is05_discovery(void)
{
    char path[256];
    const char *c;

    CHECK(http("GET", CONN "/", NULL) == 200, "connection base 200");
    c = compact(body_of());
    CHECK(json_valid(body_of()), "connection base JSON");
    CHECK(has(c, "\"bulk/\"") && has(c, "\"single/\""), "connection base lists bulk/ and single/");

    CHECK(http("GET", CONN "/single/", NULL) == 200, "single 200");
    c = compact(body_of());
    CHECK(has(c, "\"senders/\"") && has(c, "\"receivers/\""), "single lists senders/ receivers/");
    CHECK(http("GET", CONN "/bulk/", NULL) == 200, "bulk 200");
    c = compact(body_of());
    CHECK(has(c, "\"senders/\"") && has(c, "\"receivers/\""), "bulk lists senders/ receivers/");

    CHECK(http("GET", CONN "/single/senders/", NULL) == 200, "single/senders 200");
    CHECK(json_valid(body_of()), "single/senders JSON");
    c = compact(body_of());
    snprintf(path, sizeof path, "\"%s/\"", g_tx0);
    CHECK(has(c, path), "single/senders lists sink-0 uuid/");
    snprintf(path, sizeof path, "\"%s/\"", g_tx1);
    CHECK(has(c, path), "single/senders lists sink-1 uuid/");

    CHECK(http("GET", CONN "/single/receivers/", NULL) == 200, "single/receivers 200");
    c = compact(body_of());
    snprintf(path, sizeof path, "\"%s/\"", g_rx0);
    CHECK(has(c, path), "single/receivers lists source-0 uuid/");

    snprintf(path, sizeof path, CONN "/single/senders/%s/", g_tx0);
    CHECK(http("GET", path, NULL) == 200, "sender resource listing 200");
    c = compact(body_of());
    CHECK(has(c, "\"constraints/\"") && has(c, "\"staged/\"") && has(c, "\"active/\"") &&
              has(c, "\"transportfile/\"") && has(c, "\"transporttype/\""),
          "sender listing has the five IS-05 sub-resources");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "receiver resource listing 200");
    c = compact(body_of());
    CHECK(has(c, "\"constraints/\"") && has(c, "\"staged/\"") && has(c, "\"active/\"") &&
              has(c, "\"transporttype/\""),
          "receiver listing has constraints/staged/active/transporttype");
    CHECK(!has(c, "transportfile"), "receiver has no transportfile");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/transporttype", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "transporttype 200");
    CHECK(strcmp(compact(body_of()), "\"urn:x-nmos:transport:rtp\"") == 0,
          "transporttype is the RTP URN as a JSON string");

    snprintf(path, sizeof path, CONN "/single/senders/%s/staged", k_uuid_missing);
    CHECK(http("GET", path, NULL) == 404, "unknown sender uuid → 404");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_tx0);
    CHECK(http("GET", path, NULL) == 404, "sender uuid under receivers → 404");
}

static void test_manifest_href(void)
{
    char path[256], href[512];
    const char *c, *p;

    snprintf(path, sizeof path, NODE "/senders/%s", g_tx0);
    CHECK(http("GET", path, NULL) == 200, "GET sender");
    c = compact(body_of());
    CHECK(json_str(c, "manifest_href", href, sizeof href), "sender has manifest_href");
    p = strstr(href, "/x-nmos/");
    CHECK(p != NULL, "manifest_href is an x-nmos URL");
    if (!p)
        return;
    CHECK(http("GET", p, NULL) == 200, "manifest_href is served (200)");
    CHECK(header_has("Content-Type", "application/sdp"), "transportfile is application/sdp");
    CHECK(has(body_of(), "a=x-nvds-id:sink-0"), "transportfile is the sender SDP");
    CHECK(has(body_of(), "raw/90000"), "transportfile keeps the media format");
}

static void test_is05_initial_state(void)
{
    char path[256];
    const char *c;

    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "receiver active 200");
    CHECK(json_valid(body_of()), "receiver active JSON");
    c = compact(body_of());
    CHECK(has(c, "\"master_enable\":false"), "receiver starts disabled");
    CHECK(has(c, "\"sender_id\":null"), "receiver sender_id null");
    CHECK(has(c, "\"transport_file\":{"), "receiver has transport_file");
    CHECK(has(c, "\"activation\":{"), "receiver has activation");
    CHECK(has(c, "\"destination_port\":50008"), "receiver destination_port from SDP m=");
    CHECK(has(c, "\"multicast_ip\":\"239.1.1.1\""), "receiver multicast_ip from SDP c=");
    CHECK(has(c, "\"interface_ip\":\"127.0.0.1\""), "receiver interface_ip from x-nvds-iface-ip");
    CHECK(has(c, "\"source_ip\":null"), "receiver ASM source_ip null");
    CHECK(has(c, "\"rtp_enabled\":true"), "receiver leg rtp_enabled");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "receiver staged 200");
    c = compact(body_of());
    CHECK(has(c, "\"mode\":null"), "staged activation mode null");
    CHECK(has(c, "\"requested_time\":null"), "staged requested_time null");
    CHECK(has(c, "\"activation_time\":null"), "staged activation_time null");

    snprintf(path, sizeof path, CONN "/single/senders/%s/active", g_tx0);
    CHECK(http("GET", path, NULL) == 200, "sender active 200");
    CHECK(json_valid(body_of()), "sender active JSON");
    c = compact(body_of());
    CHECK(has(c, "\"receiver_id\":null"), "sender receiver_id null");
    CHECK(has(c, "\"destination_ip\":\"239.1.1.2\""), "sender destination_ip from c=");
    CHECK(has(c, "\"destination_port\":50004"), "sender destination_port from m=");
    CHECK(has(c, "\"source_port\":50004"), "sender source_port from x-nvds-src-port");
    CHECK(has(c, "\"source_ip\":\"127.0.0.1\""), "sender source_ip from x-nvds-iface-ip");
    CHECK(!has(c, "transport_file"), "sender has no transport_file");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/constraints", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "receiver constraints 200");
    CHECK(json_valid(body_of()), "constraints JSON");
    c = compact(body_of());
    CHECK(c[0] == '[', "constraints is an array");
    CHECK(has(c, "\"interface_ip\":{") && has(c, "\"multicast_ip\":{") &&
              has(c, "\"destination_port\":{") && has(c, "\"source_ip\":{") &&
              has(c, "\"rtp_enabled\":{"),
          "receiver constraints cover every transport param");
    CHECK(has(c, "\"enum\":[\"127.0.0.1\"]"), "interface_ip constrained to the interface");
    CHECK(!has(c, "\"auto\""), "constraints do not advertise auto");

    snprintf(path, sizeof path, CONN "/single/senders/%s/constraints", g_tx0);
    CHECK(http("GET", path, NULL) == 200, "sender constraints 200");
    c = compact(body_of());
    CHECK(has(c, "\"source_port\":{") && has(c, "\"destination_ip\":{"),
          "sender constraints cover sender params");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/constraints", g_rx2);
    CHECK(http("GET", path, NULL) == 200, "2022-7 constraints 200");
    CHECK(count_of(compact(body_of()), "\"destination_port\"") == 2, "one constraint set per leg");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx2);
    CHECK(http("GET", path, NULL) == 200, "2022-7 active 200");
    c = compact(body_of());
    CHECK(has(c, "\"destination_port\":50020") && has(c, "\"destination_port\":50022"),
          "both legs from the two m= sections");
}

static void test_is05_patch_immediate_receiver(void)
{
    char path[256], body[1024], ver0[64], ver1[64], id[64];
    const char *c;
    int st;

    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "IS-04 receiver before");
    CHECK(json_str(compact(body_of()), "version", ver0, sizeof ver0), "version before");

    reset_cb();
    g_cb_reenter = 1;
    snprintf(body, sizeof body,
             "{\"sender_id\": \"%s\", \"master_enable\": true,"
             " \"activation\": {\"mode\": \"activate_immediate\"},"
             " \"transport_params\": [{\"multicast_ip\": \"239.10.10.10\","
             " \"destination_port\": 5010}]}",
             k_uuid_a);
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    st = http("PATCH", path, body);
    CHECK(st == 200, "PATCH immediate → 200");
    CHECK(json_valid(body_of()), "PATCH response JSON");
    c = compact(body_of());
    CHECK(has(c, "\"mode\":\"activate_immediate\""), "response shows activate_immediate");
    CHECK(has(c, "\"requested_time\":null"), "immediate requested_time null");
    CHECK(json_str(c, "activation_time", ver1, sizeof ver1) && is_tai(ver1),
          "response activation_time is a TAI timestamp");

    CHECK(g_act_n == 1, "rtp_connection_activated called once");
    CHECK(strcmp(g_act_id, "source-0") == 0, "callback id is the x-nvds-id");
    CHECK(!g_act_sdp_null, "enable passes SDP");
    CHECK(has(g_act_sdp, "a=x-nvds-id:source-0"), "callback SDP carries x-nvds-id");
    CHECK(has(g_act_sdp, "m=video 5010 RTP/AVP 96"), "callback SDP has new destination port");
    CHECK(has(g_act_sdp, "c=IN IP4 239.10.10.10"), "callback SDP has new multicast group");
    CHECK(has(g_act_sdp, "a=x-nvds-iface-ip:127.0.0.1"), "callback SDP keeps x-nvds-iface-ip");
    CHECK(has(g_act_sdp, "a=rtpmap:96 raw/90000") && has(g_act_sdp, "width=1920"),
          "callback SDP keeps the media format");
    CHECK(!has(g_act_sdp, "239.1.1.1"), "old group replaced");
    CHECK(g_cb_reenter_ok, "callback may call back into the library (no deadlock)");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "active after");
    c = compact(body_of());
    CHECK(has(c, "\"master_enable\":true"), "active master_enable true");
    snprintf(body, sizeof body, "\"sender_id\":\"%s\"", k_uuid_a);
    CHECK(has(c, body), "active sender_id");
    CHECK(has(c, "\"destination_port\":5010"), "active destination_port");
    CHECK(has(c, "\"multicast_ip\":\"239.10.10.10\""), "active multicast_ip");
    CHECK(has(c, "\"mode\":\"activate_immediate\""), "active records the activation mode");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "staged after");
    c = compact(body_of());
    CHECK(has(c, "\"mode\":null") && has(c, "\"activation_time\":null"),
          "staged activation returns to null after immediate activation");
    CHECK(has(c, "\"destination_port\":5010"), "staged keeps the staged params");

    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx0);
    CHECK(http("GET", path, NULL) == 200, "IS-04 receiver after");
    c = compact(body_of());
    CHECK(json_str(c, "version", ver1, sizeof ver1) && strcmp(ver0, ver1) != 0,
          "IS-04 version bumped on activation");
    CHECK(has(c, "\"active\":true"), "IS-04 subscription.active true");
    CHECK(json_str(c, "sender_id", id, sizeof id) && strcmp(id, k_uuid_a) == 0,
          "IS-04 subscription.sender_id");
    CHECK(remove_nmos_receiver_from_node_server(&g_server, "source-9"), "re-entrant add landed");
}

static void test_is05_stage_only_and_deactivate(void)
{
    char path[256];
    const char *c;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("PATCH", path, "{\"transport_params\":[{\"destination_port\":6000}]}") == 200,
          "stage without activation → 200");
    CHECK(g_act_n == 0, "staging alone does not call back");
    c = compact(body_of());
    CHECK(has(c, "\"destination_port\":6000"), "staged shows new port");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"destination_port\":5010"), "active unchanged by staging");

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("PATCH", path,
               "{\"master_enable\":false,\"activation\":{\"mode\":\"activate_immediate\"}}") == 200,
          "deactivate → 200");
    CHECK(g_act_n == 1, "deactivate calls back");
    CHECK(g_act_sdp_null, "deactivate passes a null SDP");
    CHECK(strcmp(g_act_id, "source-0") == 0, "deactivate id");
    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx0);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"active\":false"), "IS-04 subscription.active false");
}

static void test_is05_callback_rejects(void)
{
    char path[256];
    int st;

    reset_cb();
    g_cb_result = 0;
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    st = http("PATCH", path,
              "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"}}");
    CHECK(st >= 400 && st < 600, "activation refused by the callback is an error response");
    CHECK(json_valid(body_of()), "error body JSON");
    CHECK(has(compact(body_of()), "\"code\":"), "error body has code");
    CHECK(g_act_n == 1, "callback consulted");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"master_enable\":false"), "refused activation not applied");
    g_cb_result = 1;
}

static void test_is05_bad_requests(void)
{
    char path[256], rpath[256], spath[256];

    reset_cb();
    snprintf(rpath, sizeof rpath, CONN "/single/receivers/%s/staged", g_rx0);
    snprintf(spath, sizeof spath, CONN "/single/senders/%s/staged", g_tx0);
    CHECK(http("PATCH", rpath, "{\"master_enable\":") == 400, "malformed JSON → 400");
    CHECK(http("PATCH", rpath, "[1,2]") == 400, "non-object body → 400");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"foo\":1}]}") == 400,
          "unknown transport param → 400");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"destination_port\":\"x\"}]}") == 400,
          "bad port type → 400");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"destination_port\":70000}]}") == 400,
          "port out of range → 400");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{},{}]}") == 400,
          "more legs than the receiver has → 400");
    CHECK(http("PATCH", rpath, "{\"activation\":{\"mode\":\"now\"}}") == 400,
          "bad activation mode → 400");
    CHECK(http("PATCH", rpath, "{\"master_enable\":1}") == 400, "master_enable not bool → 400");
    CHECK(http("PATCH", rpath, "{\"sender_id\":\"not-a-uuid\"}") == 400, "sender_id not uuid");
    CHECK(http("PATCH", rpath, "{\"receiver_id\":null}") == 400,
          "receiver_id is not a receiver property");
    CHECK(http("PATCH", spath, "{\"transport_file\":{\"data\":null,\"type\":null}}") == 400,
          "senders have no transport_file");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"interface_ip\":\"192.0.2.99\"}]}") == 400,
          "interface_ip outside the constraints enum → 400");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"multicast_ip\":\"not-an-ip\"}]}") == 400,
          "multicast_ip not an IP → 400");
    CHECK(http("PATCH", rpath,
               "{\"transport_file\":{\"data\":\"v=0\",\"type\":\"application/json\"}}") == 400,
          "unsupported transport_file type → 400");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", k_uuid_missing);
    CHECK(http("PATCH", path, "{}") == 404, "PATCH unknown receiver → 404");
    CHECK(http("PUT", rpath, "{}") == 405, "PUT staged → 405");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    CHECK(http("PATCH", path, "{}") == 405, "PATCH active → 405");
    CHECK(http("POST", NODE "/self", "{}") == 405, "POST node self → 405");
    CHECK(g_act_n == 0, "rejected requests never call back");

    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"interface_ip\":\"auto\"}]}") == 200,
          "interface_ip auto accepted");
    CHECK(has(compact(body_of()), "\"interface_ip\":\"auto\""), "staged keeps auto");
    CHECK(http("PATCH", rpath, "{\"transport_params\":[{\"interface_ip\":\"127.0.0.1\"}]}") == 200,
          "interface_ip restored");
}

static void test_is05_sender_activation(void)
{
    char path[256];
    const char *c;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/senders/%s/staged", g_tx0);
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{\"destination_ip\":\"239.20.20.20\","
               "\"destination_port\":5030,\"source_port\":5031}]}") == 200,
          "sender PATCH immediate → 200");
    CHECK(g_act_n == 1 && strcmp(g_act_id, "sink-0") == 0, "sender callback with x-nvds-id");
    CHECK(has(g_act_sdp, "c=IN IP4 239.20.20.20"), "sender SDP destination_ip");
    CHECK(has(g_act_sdp, "m=video 5030 RTP/AVP 96"), "sender SDP destination_port");
    CHECK(has(g_act_sdp, "a=x-nvds-src-port:5031"), "sender SDP x-nvds-src-port = source_port");
    CHECK(has(g_act_sdp, "a=source-filter: incl IN IP4 239.20.20.20 127.0.0.1"),
          "sender SDP source-filter follows destination/source");
    CHECK(has(g_act_sdp, "width=1280") && has(g_act_sdp, "a=ts-refclk:ptp="),
          "sender SDP keeps media format and clock");

    snprintf(path, sizeof path, CONN "/single/senders/%s/transportfile", g_tx0);
    CHECK(http("GET", path, NULL) == 200, "transportfile after activation");
    CHECK(has(body_of(), "239.20.20.20") && has(body_of(), "m=video 5030 "),
          "transportfile reflects active transport params");

    snprintf(path, sizeof path, NODE "/senders/%s", g_tx0);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(has(c, "\"subscription\":{") && has(c, "\"active\":true"),
          "IS-04 sender subscription.active true");

    snprintf(path, sizeof path, CONN "/single/senders/%s/staged", g_tx0);
    CHECK(http("PATCH", path,
               "{\"transport_params\":[{\"destination_port\":\"auto\",\"source_ip\":\"auto\"}],"
               "\"activation\":{\"mode\":\"activate_immediate\"}}") == 200,
          "sender auto params → 200");
    snprintf(path, sizeof path, CONN "/single/senders/%s/active", g_tx0);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(!has(c, "\"auto\""), "active resolves auto to concrete values");
    CHECK(has(c, "\"source_ip\":\"127.0.0.1\""), "auto source_ip → the interface");
}

static void test_is05_transport_file(void)
{
    char path[256];
    const char *c;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_file\":{\"type\":\"application/sdp\",\"data\":"
               "\"v=0\\r\\no=- 1 1 IN IP4 198.51.100.7\\r\\ns=peer\\r\\nt=0 0\\r\\n"
               "m=video 7000 RTP/AVP 96\\r\\nc=IN IP4 232.1.2.3/32\\r\\n"
               "a=source-filter: incl IN IP4 232.1.2.3 198.51.100.7\\r\\n"
               "a=rtpmap:96 raw/90000\\r\\n\"}}") == 200,
          "PATCH transport_file → 200");
    CHECK(g_act_n == 1 && !g_act_sdp_null, "transport_file activation calls back");
    CHECK(has(g_act_sdp, "c=IN IP4 232.1.2.3"), "SSM group from transport file");
    CHECK(has(g_act_sdp, "m=video 7000 RTP/AVP 96"), "port from transport file");
    CHECK(has(g_act_sdp, "198.51.100.7"), "source filter from transport file");
    CHECK(has(g_act_sdp, "a=x-nvds-id:source-0") && has(g_act_sdp, "width=1920"),
          "receiver's own id and media format kept");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(has(c, "\"multicast_ip\":\"232.1.2.3\""), "active multicast_ip parsed from file");
    CHECK(has(c, "\"source_ip\":\"198.51.100.7\""), "active source_ip parsed from file");
    CHECK(has(c, "\"type\":\"application/sdp\""), "active transport_file type");

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{\"multicast_ip\":\"232.9.9.9\"}],"
               "\"transport_file\":{\"type\":\"application/sdp\",\"data\":"
               "\"v=0\\r\\no=- 1 1 IN IP4 198.51.100.7\\r\\ns=peer\\r\\nt=0 0\\r\\n"
               "m=video 7002 RTP/AVP 96\\r\\nc=IN IP4 232.1.2.4/32\\r\\n"
               "a=rtpmap:96 raw/90000\\r\\n\"}}") == 200,
          "PATCH transport_file + transport_params → 200");
    CHECK(has(g_act_sdp, "c=IN IP4 232.9.9.9"), "transport_params take precedence over file");
    CHECK(has(g_act_sdp, "m=video 7002 "), "non-conflicting file params still applied");
}

static void test_is05_disabled_leg(void)
{
    char path[256];
    const char *m1, *m2;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx2);
    CHECK(http("PATCH", path,
               "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"},"
               "\"transport_params\":[{},{\"rtp_enabled\":false}]}") == 200,
          "2022-7 PATCH → 200");
    CHECK(g_act_n == 1 && strcmp(g_act_id, "source-2") == 0, "2022-7 callback");
    m1 = strstr(g_act_sdp, "m=video 50020");
    m2 = strstr(g_act_sdp, "m=video 50022");
    CHECK(m1 && m2 && m1 < m2, "both legs present in order");
    if (m1 && m2) {
        const char *ia = strstr(m1, "a=inactive");
        CHECK(ia != NULL && ia > m2, "only the disabled second leg is marked a=inactive");
    }
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx2);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"rtp_enabled\":false"), "active shows the disabled leg");
}

static void test_is05_scheduled(void)
{
    char path[256];
    const char *c;
    int st;

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    st = http("PATCH", path,
              "{\"master_enable\":true,\"transport_params\":[{\"destination_port\":5100}],"
              "\"activation\":{\"mode\":\"activate_scheduled_relative\","
              "\"requested_time\":\"1:0\"}}");
    CHECK(st == 202, "scheduled activation → 202 Accepted");
    c = compact(body_of());
    CHECK(has(c, "\"mode\":\"activate_scheduled_relative\""), "202 shows the scheduled mode");
    CHECK(has(c, "\"requested_time\":\"1:0\""), "202 echoes requested_time");
    CHECK(!has(c, "\"activation_time\":null"), "202 carries the absolute activation_time");
    CHECK(g_act_n == 0, "not yet activated");
    CHECK(http("PATCH", path, "{\"transport_params\":[{\"destination_port\":5101}]}") == 423,
          "staged is locked (423) while an activation is pending");
    wait_callbacks(1, 6000);
    CHECK(g_act_n == 1, "scheduled activation fires");
    CHECK(has(g_act_sdp, "m=video 5100 "), "scheduled activation uses the staged params");
    usleep(50 * 1000);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"mode\":null"), "staged unlocks after activation");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(has(c, "\"destination_port\":5100") && has(c, "\"master_enable\":true"),
          "active updated by the scheduled activation");

    reset_cb();
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_scheduled_absolute\","
               "\"requested_time\":\"0:0\"}}") == 202,
          "absolute activation in the past → 202");
    wait_callbacks(1, 6000);
    CHECK(g_act_n == 1, "past absolute activation fires promptly");

    reset_cb();
    CHECK(http("PATCH", path,
               "{\"activation\":{\"mode\":\"activate_scheduled_relative\","
               "\"requested_time\":\"30:0\"}}") == 202,
          "long relative schedule → 202");
    CHECK(http("PATCH", path, "{\"activation\":{\"mode\":null}}") == 200,
          "mode null cancels a pending activation");
    c = compact(body_of());
    CHECK(has(c, "\"mode\":null") && has(c, "\"requested_time\":null"), "cancel clears staged");
    CHECK(http("PATCH", path, "{\"activation\":{\"mode\":\"activate_scheduled_relative\"}}") == 400,
          "scheduled without requested_time → 400");
    usleep(300 * 1000);
    CHECK(g_act_n == 0, "cancelled activation never fires");
}

static void test_is05_bulk(void)
{
    char body[1024];
    const char *c;

    reset_cb();
    snprintf(body, sizeof body,
             "[{\"id\":\"%s\",\"params\":{\"master_enable\":false,"
             "\"activation\":{\"mode\":\"activate_immediate\"}}},"
             "{\"id\":\"%s\",\"params\":{}}]",
             g_rx0, k_uuid_missing);
    CHECK(http("POST", CONN "/bulk/receivers", body) == 200, "bulk receivers → 200");
    CHECK(json_valid(body_of()), "bulk response JSON");
    c = compact(body_of());
    CHECK(c[0] == '[', "bulk response array");
    snprintf(body, sizeof body, "{\"id\":\"%s\",\"code\":200}", g_rx0);
    CHECK(has(c, body), "bulk item 1 code 200");
    snprintf(body, sizeof body, "\"id\":\"%s\",\"code\":404", k_uuid_missing);
    CHECK(has(c, body), "bulk item 2 code 404");
    CHECK(g_act_n == 1 && g_act_sdp_null, "bulk activation calls back");
    CHECK(http("POST", CONN "/bulk/senders", "{\"id\":1}") == 400, "bulk non-array → 400");
    CHECK(http("GET", CONN "/bulk/senders", NULL) == 405, "GET bulk/senders → 405");
}

static void test_app_activate_reflects_active(void)
{
    char path[256];
    const char *c;
    static const char *sdp =
        "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=r\r\nt=0 0\r\na=x-nvds-id:source-0\r\n"
        "m=video 5020 RTP/AVP 96\r\nc=IN IP4 239.5.5.5/64\r\na=x-nvds-iface-ip:127.0.0.1\r\n"
        "a=rtpmap:96 raw/90000\r\n";

    reset_cb();
    CHECK(nmos_connection_rtp_activate(&g_server, "source-0", sdp), "app activate");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    http("GET", path, NULL);
    c = compact(body_of());
    CHECK(has(c, "\"master_enable\":true"), "app activation visible on /active");
    CHECK(has(c, "\"destination_port\":5020"), "app activation port on /active");
    CHECK(has(c, "\"multicast_ip\":\"239.5.5.5\""), "app activation group on /active");
    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx0);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"active\":true"), "app activation on IS-04 subscription");

    CHECK(nmos_connection_rtp_activate(&g_server, "source-0", NULL), "app deactivate");
    snprintf(path, sizeof path, CONN "/single/receivers/%s/active", g_rx0);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"master_enable\":false"), "app deactivation on /active");
}

static void test_is04_flow_source_shapes(void)
{
    char path[256], flow[64], src[64];
    const char *c;

    snprintf(path, sizeof path, NODE "/senders/%s", g_tx0);
    http("GET", path, NULL);
    CHECK(json_str(compact(body_of()), "flow_id", flow, sizeof flow), "video sender flow_id");
    snprintf(path, sizeof path, NODE "/flows/%s", flow);
    CHECK(http("GET", path, NULL) == 200, "video flow 200");
    CHECK(json_valid(body_of()), "video flow JSON");
    c = compact(body_of());
    CHECK(has(c, "\"media_type\":\"video/raw\""), "video/raw");
    CHECK(has(c, "\"frame_width\":1280") && has(c, "\"frame_height\":720"),
          "frame_width/height from fmtp");
    CHECK(has(c, "\"colorspace\":\"BT2020\""), "colorspace from colorimetry");
    CHECK(has(c, "\"transfer_characteristic\":\"HLG\""), "transfer_characteristic from TCS");
    CHECK(has(c, "\"interlace_mode\":\"progressive\""), "progressive without 'interlace'");
    CHECK(has(c, "\"grain_rate\":{\"numerator\":50"), "grain_rate from exactframerate");
    CHECK(has(c, "\"components\":[") && has(c, "\"name\":\"Y\"") && has(c, "\"name\":\"Cb\"") &&
              has(c, "\"name\":\"Cr\""),
          "Y/Cb/Cr components");
    CHECK(has(c, "{\"name\":\"Y\",\"width\":1280,\"height\":720,\"bit_depth\":8}"),
          "luma component full size, depth 8");
    CHECK(has(c, "{\"name\":\"Cb\",\"width\":640,\"height\":720,\"bit_depth\":8}"),
          "4:2:2 chroma is half width");

    snprintf(path, sizeof path, NODE "/senders/%s", g_tx1);
    http("GET", path, NULL);
    CHECK(json_str(compact(body_of()), "flow_id", flow, sizeof flow), "audio sender flow_id");
    snprintf(path, sizeof path, NODE "/flows/%s", flow);
    CHECK(http("GET", path, NULL) == 200, "audio flow 200");
    c = compact(body_of());
    CHECK(has(c, "\"format\":\"urn:x-nmos:format:audio\""), "audio format");
    CHECK(has(c, "\"media_type\":\"audio/L16\""), "media_type from rtpmap encoding");
    CHECK(has(c, "\"bit_depth\":16"), "bit_depth from L16");
    CHECK(has(c, "\"sample_rate\":{\"numerator\":48000"), "sample_rate from rtpmap");
    CHECK(json_str(c, "source_id", src, sizeof src), "audio flow source_id");
    snprintf(path, sizeof path, NODE "/sources/%s", src);
    CHECK(http("GET", path, NULL) == 200, "audio source 200");
    c = compact(body_of());
    CHECK(has(c, "\"channels\":["), "audio source has channels");
    CHECK(count_of(c, "\"label\":") == 5, "four channel labels plus the source label");

    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx0);
    http("GET", path, NULL);
    CHECK(has(compact(body_of()), "\"media_types\":[\"video/raw\"]"), "receiver caps media_types");
}

static void test_is04_ptp_clock(void)
{
    const char *c;

    CHECK(http("GET", NODE "/self", NULL) == 200, "self 200");
    c = compact(body_of());
    CHECK(has(c, "\"ref_type\":\"ptp\""), "ts-refclk ptp → ptp clock");
    CHECK(has(c, "\"gmid\":\"08-00-11-ff-fe-21-e1-b0\""), "gmid lower-case from ts-refclk");
    CHECK(has(c, "\"version\":\"IEEE1588-2008\""), "ptp version");
    CHECK(has(c, "\"traceable\":false") && has(c, "\"locked\":"), "traceable/locked present");
}

static void test_cors_and_head(void)
{
    char path[256];
    const char *cl;
    long get_len, head_len;

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx0);
    CHECK(http("OPTIONS", path, NULL) / 100 == 2, "OPTIONS preflight → 2xx");
    CHECK(header_has("Access-Control-Allow-Origin", NULL), "CORS allow-origin");
    CHECK(header_has("Access-Control-Allow-Methods", "PATCH"), "CORS allow-methods has PATCH");
    CHECK(header_has("Access-Control-Allow-Headers", "Content-Type"), "CORS allow-headers");

    CHECK(http("GET", NODE "/self", NULL) == 200, "GET self");
    get_len = (long)strlen(body_of());
    CHECK(http("HEAD", NODE "/self", NULL) == 200, "HEAD self");
    cl = strstr(g_resp, "\r\nContent-Length:");
    if (!cl)
        cl = strstr(g_resp, "\r\ncontent-length:");
    head_len = cl ? atol(cl + 17) : -1;
    CHECK(head_len == get_len, "HEAD Content-Length equals the GET body length");
    CHECK(body_of()[0] == 0, "HEAD has no body");
}

int main(void)
{
    if (!start_node()) {
        fprintf(stderr, "FAIL: could not start node\n");
        return 1;
    }
    CHECK(id_for("receivers", "source-0", g_rx0), "resolve source-0");
    CHECK(id_for("receivers", "source-2", g_rx2), "resolve source-2");
    CHECK(id_for("senders", "sink-0", g_tx0), "resolve sink-0");
    CHECK(id_for("senders", "sink-1", g_tx1), "resolve sink-1");

    test_is05_discovery();
    test_manifest_href();
    test_is05_initial_state();
    test_is05_patch_immediate_receiver();
    test_is05_stage_only_and_deactivate();
    test_is05_callback_rejects();
    test_is05_bad_requests();
    test_is05_sender_activation();
    test_is05_transport_file();
    test_is05_disabled_leg();
    test_is05_scheduled();
    test_is05_bulk();
    test_app_activate_reflects_active();
    test_is04_flow_source_shapes();
    test_is04_ptp_clock();
    test_cors_and_head();

    CHECK(destroy_nmos_node_server(&g_server), "destroy");
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsnmos_is05: ok\n");
    return 0;
}
