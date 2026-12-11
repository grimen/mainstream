/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * IS-04 registration and the deprecated IS-04 target, against the frozen
 * includes/nvdsnmos.h (no registry address on NvDsNmosNodeConfig). Derived from:
 *
 *   AMWA IS-04 v1.3 "Discovery: Registered Operation": the Registration API is
 *     found by DNS-SD, unicast as well as mDNS, as _nmos-register._tcp (and the
 *     v1.0-v1.2 _nmos-registration._tcp); the System API as _nmos-system._tcp.
 *   AMWA IS-04 v1.3 "Behaviour: Registration": resources are POSTed to
 *     /resource as {"type","data"} in order (node, device, source, flow,
 *     sender, receiver: parents first); heartbeats are POSTed to
 *     /health/nodes/{nodeId}; a 404 heartbeat means the registry has
 *     forgotten the node, which must re-register each resource in order;
 *     a changed resource is POSTed again; a failed registration is retried.
 *   AMWA IS-09 v1.0 System API: GET /x-nmos/system/v1.0/global,
 *     is04.heartbeat_interval.
 *   AMWA IS-05 v1.1 "Interoperability - IS-04": activations update the IS-04
 *     receiver subscription (so the registered resource changes).
 *   AMWA IS-04 v1.3 "Behaviour: Registration", "Registration Updates": a
 *     removed resource is DELETEd from /resource/{type}/{id};
 *     "Controlled Unregistration": on shutdown every registered resource is
 *     DELETEd, children before their parents, the Node last;
 *     "Node Encounters HTTP 409 On Registration Or Heartbeat": the Node MUST
 *     fully unregister using its registered API version (the 409 Location
 *     header, Registration API RAML) before it re-registers;
 *     "Node Encounters HTTP 500 (or other 5xx) ...": when every discoverable
 *     Registration API answers 5xx, retries follow an exponential backoff.
 *   AMWA IS-04 v1.3 Node API RAML + nodeapi-receiver-target.json: PUT
 *     /receivers/{id}/target takes a sender (subscribe) or {} (unsubscribe),
 *     202 on success, 400 for a malformed body, 404 for an unknown receiver.
 *     The RAML lists 202, 400, 404, 409 and 501 only: a manifest_href that
 *     cannot be fetched, or is not SDP, makes the request unusable (400).
 *   includes/nvdsnmos.h: nmos_connection_rtp_activation_callback.
 *
 * The unicast DNS server is in-process: this executable provides res_search
 * and res_query, which answer PTR and SRV questions in DNS wire format
 * (RFC 1035, RFC 2782, RFC 6763), as a resolver pointed at a test server
 * would. Registry, System API and manifest host are one loopback HTTP server.
 */
#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <ctype.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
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

#define REG "/x-nmos/registration/v1.3"
#define NODE "/x-nmos/node/v1.3"
#define CONN "/x-nmos/connection/v1.1"

static const char *k_loop = "127.0.0.1";

static const char *k_rx = "v=0\r\n"
                          "o=- 1 1 IN IP4 127.0.0.1\r\n"
                          "s=receiver\r\n"
                          "t=0 0\r\n"
                          "a=x-nvds-id:source-0\r\n"
                          "m=video 50008 RTP/AVP 96\r\n"
                          "c=IN IP4 239.1.1.1/64\r\n"
                          "a=x-nvds-iface-ip:127.0.0.1\r\n"
                          "a=rtpmap:96 raw/90000\r\n"
                          "a=fmtp:96 sampling=YCbCr-4:2:2; width=1920; height=1080; "
                          "exactframerate=25; depth=10; colorimetry=BT709; PM=2110GPM; "
                          "SSN=ST2110-20:2017; TP=2110TPN;\r\n";

static const char *k_rx_extra = "v=0\r\n"
                                "o=- 1 1 IN IP4 127.0.0.1\r\n"
                                "s=late receiver\r\n"
                                "t=0 0\r\n"
                                "a=x-nvds-id:source-7\r\n"
                                "m=audio 50070 RTP/AVP 97\r\n"
                                "c=IN IP4 239.7.7.7/64\r\n"
                                "a=rtpmap:97 L24/48000/2\r\n";

static const char *k_tx_video = "v=0\n"
                                "o=- 1 1 IN IP4 127.0.0.1\n"
                                "s=video sender\n"
                                "t=0 0\n"
                                "a=x-nvds-id:sink-0\n"
                                "m=video 50004 RTP/AVP 96\n"
                                "c=IN IP4 239.1.1.2/64\n"
                                "a=x-nvds-iface-ip:127.0.0.1\n"
                                "a=rtpmap:96 raw/90000\n"
                                "a=fmtp:96 sampling=YCbCr-4:2:2; width=1280; height=720; "
                                "exactframerate=50; depth=8; colorimetry=BT709;\n"
                                "a=ts-refclk:ptp=IEEE1588-2008:08-00-11-FF-FE-21-E1-B0:0\n";

static const char *k_tx_audio = "v=0\n"
                                "o=- 1 1 IN IP4 127.0.0.1\n"
                                "s=audio sender\n"
                                "t=0 0\n"
                                "a=x-nvds-id:sink-1\n"
                                "m=audio 50006 RTP/AVP 97\n"
                                "c=IN IP4 239.1.1.3/64\n"
                                "a=rtpmap:97 L16/48000/2\n";

/* The sender a controller points the receiver at via the deprecated /target. */
static const char *k_manifest = "v=0\r\n"
                                "o=- 7 7 IN IP4 127.0.0.1\r\n"
                                "s=fetched-sender\r\n"
                                "t=0 0\r\n"
                                "m=video 50100 RTP/AVP 96\r\n"
                                "c=IN IP4 239.100.0.1/64\r\n"
                                "a=rtpmap:96 raw/90000\r\n";

static const char *k_sender_uuid = "2683ad14-642f-459d-a169-ef91c76cec6b";

/* ----------------------------------------------------------- JSON helpers --- */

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
            else if (!*p || !strchr("\"\\/bfnrt", *p))
                return NULL;
        }
        p++;
    }
    return *p == '"' ? p + 1 : NULL;
}

static const char *jv_number(const char *p)
{
    const char *s = p;

    if (*p == '-')
        p++;
    while (isdigit((unsigned char)*p))
        p++;
    if (*p == '.')
        for (p++; isdigit((unsigned char)*p); p++)
            ;
    return p > s ? p : NULL;
}

static const char *jv_value(const char *p, int depth)
{
    if (!p || depth > 64)
        return NULL;
    p = jv_ws(p);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        int obj = *p == '{';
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
    return jv_number(p);
}

static int json_valid(const char *s)
{
    const char *e = jv_value(s, 0);
    return e && *jv_ws(e) == 0;
}

/* Whitespace-free copy (outside strings). */
static void compact_into(const char *s, char *out, size_t n)
{
    size_t o = 0;
    int in_str = 0;

    for (; *s && o + 1 < n; s++) {
        if (in_str) {
            out[o++] = *s;
            if (*s == '\\' && s[1] && o + 1 < n) {
                out[o++] = *++s;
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
        out[o++] = *s;
    }
    out[o] = 0;
}

/* String value of the first "key":"..." after start in compact JSON. */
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

/* ------------------------------------------------- in-process unicast DNS --- */

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static const char *g_reg_service = "_nmos-register._tcp"; /* the one the "zone" has */
static unsigned g_reg_port;
static int g_q_register, g_q_registration, g_q_system, g_q_dead_srv;
static int g_dns_malformed; /* answers carry records a resolver must skip */

static int put_name(unsigned char *p, size_t cap, const char *name)
{
    size_t o = 0;

    while (*name) {
        const char *dot = strchr(name, '.');
        size_t l = dot ? (size_t)(dot - name) : strlen(name);
        if (l == 0 || l > 63 || o + l + 2 > cap)
            return -1;
        p[o++] = (unsigned char)l;
        memcpy(p + o, name, l);
        o += l;
        name += l;
        if (*name == '.')
            name++;
    }
    if (o + 1 > cap)
        return -1;
    p[o++] = 0;
    return (int)o;
}

static void put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
}

struct Rr {
    int type;
    const char *target;       /* PTR / SRV target name */
    unsigned port;            /* SRV only */
    const unsigned char *raw; /* when set, the RDATA verbatim */
    size_t raw_len;
};

/* A DNS response message: one question, the given answers. */
static int dns_message(const char *qname, int qtype, const struct Rr *rr, int n, unsigned char *buf,
                       int cap)
{
    size_t o = 12;
    int i, l;

    if (cap < 12)
        return -1;
    memset(buf, 0, 12);
    put16(buf + 2, 0x8180); /* response, RD, RA, NOERROR */
    put16(buf + 4, 1);
    put16(buf + 6, (unsigned)n);
    l = put_name(buf + o, (size_t)cap - o, qname);
    if (l < 0 || o + (size_t)l + 4 > (size_t)cap)
        return -1;
    o += (size_t)l;
    put16(buf + o, (unsigned)qtype);
    put16(buf + o + 2, ns_c_in);
    o += 4;
    for (i = 0; i < n; i++) {
        size_t rdlen_at;
        l = put_name(buf + o, (size_t)cap - o, qname);
        if (l < 0 || o + (size_t)l + 10 > (size_t)cap)
            return -1;
        o += (size_t)l;
        put16(buf + o, (unsigned)rr[i].type);
        put16(buf + o + 2, ns_c_in);
        buf[o + 4] = buf[o + 5] = 0;
        put16(buf + o + 6, 120);
        rdlen_at = o + 8;
        o += 10;
        if (rr[i].raw) {
            if (o + rr[i].raw_len > (size_t)cap)
                return -1;
            memcpy(buf + o, rr[i].raw, rr[i].raw_len);
            o += rr[i].raw_len;
            put16(buf + rdlen_at, (unsigned)rr[i].raw_len);
            continue;
        }
        if (rr[i].type == ns_t_srv) {
            if (o + 6 > (size_t)cap)
                return -1;
            put16(buf + o, 0);
            put16(buf + o + 2, 0);
            put16(buf + o + 4, rr[i].port);
            o += 6;
        }
        l = put_name(buf + o, (size_t)cap - o, rr[i].target);
        if (l < 0)
            return -1;
        o += (size_t)l;
        put16(buf + rdlen_at, (unsigned)(o - rdlen_at - 2));
    }
    return (int)o;
}

static int fake_dns(const char *name, int type, unsigned char *answer, int anslen)
{
    /* RDATA a resolver cannot use: a name whose compression pointer leaves the
     * message (RFC 1035 4.1.4), and an SRV shorter than priority, weight, port
     * and a target (RFC 2782). */
    static const unsigned char bad_name[] = {0xc0, 0xff};
    static const unsigned char short_srv[] = {0, 0, 0, 0};
    static const unsigned char srv_bad_target[] = {0, 0, 0, 0, 0x1f, 0x90, 0xc0, 0xff};
    static const unsigned char a_rdata[] = {127, 0, 0, 1};
    char inst[128];
    struct Rr rr[4];
    const char *svc = NULL;

    memset(rr, 0, sizeof rr);

    pthread_mutex_lock(&g_mu);
    if (strcmp(name, "_nmos-register._tcp") == 0)
        g_q_register++;
    else if (strcmp(name, "_nmos-registration._tcp") == 0)
        g_q_registration++;
    else if (strcmp(name, "_nmos-system._tcp") == 0)
        g_q_system++;
    pthread_mutex_unlock(&g_mu);

    if (type == ns_t_ptr) {
        if (strcmp(name, "_nmos-register._tcp") == 0 && strcmp(g_reg_service, name) != 0) {
            /* Only an instance that does not resolve is advertised under this name. */
            rr[0].type = ns_t_ptr;
            rr[0].target = "dead._nmos-register._tcp.example";
            rr[0].port = 0;
            return dns_message(name, type, rr, 1, answer, anslen);
        }
        if (strcmp(name, g_reg_service) == 0)
            svc = g_reg_service;
        else if (strcmp(name, "_nmos-system._tcp") == 0)
            svc = "_nmos-system._tcp";
        if (!svc)
            return -1;
        if (g_dns_malformed) {
            /* A PTR whose instance name cannot be read, then the good one. */
            rr[0].type = ns_t_ptr;
            rr[0].raw = bad_name;
            rr[0].raw_len = sizeof bad_name;
            rr[1].type = ns_t_ptr;
            rr[1].target = strcmp(svc, "_nmos-system._tcp") == 0 ? "sys._nmos-system._tcp.example"
                                                                 : "reg.registry.example";
            return dns_message(name, type, rr, 2, answer, anslen);
        }
        /* An advertised instance whose SRV does not resolve, then a good one. */
        snprintf(inst, sizeof inst, "dead.%s.example", svc);
        rr[0].type = ns_t_ptr;
        rr[0].target = inst;
        rr[0].port = 0;
        rr[1].type = ns_t_ptr;
        rr[1].target = strcmp(svc, "_nmos-system._tcp") == 0 ? "sys._nmos-system._tcp.example"
                                                             : "reg.registry.example";
        rr[1].port = 0;
        return dns_message(name, type, rr, 2, answer, anslen);
    }
    if (type == ns_t_srv) {
        if (strncmp(name, "dead.", 5) == 0) {
            pthread_mutex_lock(&g_mu);
            g_q_dead_srv++;
            pthread_mutex_unlock(&g_mu);
            return -1;
        }
        if (strcmp(name, "reg.registry.example") != 0 &&
            strcmp(name, "sys._nmos-system._tcp.example") != 0)
            return -1;
        if (g_dns_malformed) {
            /* An A record, a truncated SRV and an SRV whose target cannot be
             * read precede the usable SRV. */
            rr[0].type = ns_t_a;
            rr[0].raw = a_rdata;
            rr[0].raw_len = sizeof a_rdata;
            rr[1].type = ns_t_srv;
            rr[1].raw = short_srv;
            rr[1].raw_len = sizeof short_srv;
            rr[2].type = ns_t_srv;
            rr[2].raw = srv_bad_target;
            rr[2].raw_len = sizeof srv_bad_target;
            rr[3].type = ns_t_srv;
            rr[3].target = "localhost";
            rr[3].port = g_reg_port;
            return dns_message(name, type, rr, 4, answer, anslen);
        }
        rr[0].type = ns_t_srv;
        rr[0].target = "localhost";
        rr[0].port = g_reg_port;
        return dns_message(name, type, rr, 1, answer, anslen);
    }
    return -1;
}

/* The resolver the library sees. */
int res_search(const char *dname, int klass, int type, unsigned char *answer, int anslen)
{
    (void)klass;
    return fake_dns(dname, type, answer, anslen);
}

int res_query(const char *dname, int klass, int type, unsigned char *answer, int anslen)
{
    (void)klass;
    return fake_dns(dname, type, answer, anslen);
}

/* ---------------------------------------- registry / System API / manifest --- */

#define LOG_MAX 1024
struct Entry {
    char kind[16]; /* "post" (resource), "hb", "sys", "manifest" */
    char type[16];
    char id[40];
    char label[80];
    char body[4096]; /* compact data */
    int code;
};

static struct Entry g_log[LOG_MAX];
static int g_log_n;
static int g_fail_device_posts; /* answer this many device POSTs with 500 */
static int g_hb_404;            /* answer this many heartbeats with 404 */
static int g_sys_down;          /* System API answers 503 */
static int g_all_5xx;           /* every Registration API request answers 503 */
static int g_hb_409;            /* answer this many heartbeats with 409 (registered at v1.2) */
static int g_hb_409_noloc;      /* ... with 409 and no Location header */
static int g_node_post_409;     /* answer this many node POSTs with 409 (registered at v1.2) */
static int g_rx_post_400;       /* answer this many receiver POSTs with 400 */
static int g_del_503;           /* answer this many DELETEs with 503 */
static int g_del_409;           /* answer this many DELETEs with 409 (registered at v1.2) */
static const char *g_sys_body;  /* System API /global body, NULL: the default */
static int g_listen = -1;
static pthread_t g_srv_th;

static void reply_loc(int fd, int code, const char *ctype, const char *body, const char *loc)
{
    char hdr[512];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d X\r\nContent-Type: %s\r\nContent-Length: %zu\r\n%s%s%s"
                     "Connection: close\r\n\r\n",
                     code, ctype, strlen(body), loc ? "Location: " : "", loc ? loc : "",
                     loc ? "\r\n" : "");
    send(fd, hdr, (size_t)n, MSG_NOSIGNAL);
    send(fd, body, strlen(body), MSG_NOSIGNAL);
}

static void reply(int fd, int code, const char *ctype, const char *body)
{
    reply_loc(fd, code, ctype, body, NULL);
}

static struct Entry *log_add(const char *kind)
{
    struct Entry *e;

    if (g_log_n >= LOG_MAX)
        return NULL;
    e = &g_log[g_log_n];
    memset(e, 0, sizeof *e);
    snprintf(e->kind, sizeof e->kind, "%s", kind);
    return e;
}

static void handle(int fd)
{
    static char req[262144], c[131072];
    char method[16] = "", path[512] = "", loc[512 + 64] = ""; /* a Location: prefix plus any path */
    size_t have = 0;
    long clen = 0;
    char *hdr_end = NULL, *cl;
    struct Entry *e;

    while (have + 1 < sizeof req) {
        ssize_t r = recv(fd, req + have, sizeof req - 1 - have, 0);
        if (r <= 0)
            break;
        have += (size_t)r;
        req[have] = 0;
        if (!hdr_end && (hdr_end = strstr(req, "\r\n\r\n")) != NULL) {
            cl = strcasestr(req, "\r\nContent-Length:");
            clen = cl && cl < hdr_end ? atol(cl + 17) : 0;
        }
        if (hdr_end && have >= (size_t)(hdr_end + 4 - req) + (size_t)clen)
            break;
    }
    req[have] = 0;
    if (!hdr_end || sscanf(req, "%15s %511s", method, path) != 2) {
        reply(fd, 400, "application/json", "{}");
        return;
    }
    pthread_mutex_lock(&g_mu);
    if (!strcmp(method, "POST") && !strcmp(path, REG "/resource")) {
        int code = 201;
        compact_into(hdr_end + 4, c, sizeof c);
        e = log_add("post");
        if (e) {
            const char *data = strstr(c, "\"data\":");
            json_str(c, "type", e->type, sizeof e->type);
            if (data) {
                json_str(data, "id", e->id, sizeof e->id);
                json_str(data, "label", e->label, sizeof e->label);
                snprintf(e->body, sizeof e->body, "%s", data + 7);
            }
            if (!json_valid(hdr_end + 4) || !data)
                code = 400;
            else if (g_all_5xx)
                code = 503;
            else if (!strcmp(e->type, "device") && g_fail_device_posts > 0) {
                g_fail_device_posts--;
                code = 500;
            }
            else if (!strcmp(e->type, "receiver") && g_rx_post_400 > 0) {
                g_rx_post_400--;
                code = 400;
            }
            else if (!strcmp(e->type, "node") && g_node_post_409 > 0) {
                g_node_post_409--;
                code = 409;
                snprintf(loc, sizeof loc, "/x-nmos/registration/v1.2/resource/nodes/%s", e->id);
            }
            e->code = code;
            g_log_n++;
        }
        pthread_mutex_unlock(&g_mu);
        reply_loc(fd, code, "application/json", code < 300 ? "{}" : "{\"code\":500}",
                  loc[0] ? loc : NULL);
        return;
    }
    if (!strcmp(method, "DELETE") && !strncmp(path, "/x-nmos/registration/", 21)) {
        /* /x-nmos/registration/{version}/resource/{type}/{id} */
        int code = 204;
        const char *res = strstr(path, "/resource/");
        if (g_all_5xx)
            code = 503;
        else if (g_del_503 > 0) {
            g_del_503--;
            code = 503;
        }
        else if (g_del_409 > 0) {
            g_del_409--;
            code = 409;
            snprintf(loc, sizeof loc, "/x-nmos/registration/v1.2%s", res ? res : "");
        }
        e = log_add("del");
        if (e) {
            snprintf(e->body, sizeof e->body, "%s", path);
            if (res) {
                const char *slash = strchr(res + 10, '/');
                snprintf(e->type, sizeof e->type, "%.*s", slash ? (int)(slash - res - 10) : 0,
                         res + 10);
                snprintf(e->id, sizeof e->id, "%s", slash ? slash + 1 : "");
            }
            e->code = code;
            g_log_n++;
        }
        pthread_mutex_unlock(&g_mu);
        reply_loc(fd, code, "application/json", code == 204 ? "" : "{\"code\":503}",
                  loc[0] ? loc : NULL);
        return;
    }
    if (!strcmp(method, "POST") && !strncmp(path, REG "/health/nodes/", strlen(REG) + 14)) {
        int code = 200;
        e = log_add("hb");
        if (g_all_5xx)
            code = 503;
        else if (g_hb_404 > 0) {
            g_hb_404--;
            code = 404;
        }
        else if (g_hb_409 > 0) {
            g_hb_409--;
            code = 409;
            snprintf(loc, sizeof loc, "/x-nmos/registration/v1.2/health/nodes/%s",
                     path + strlen(REG) + 14);
        }
        else if (g_hb_409_noloc > 0) {
            g_hb_409_noloc--;
            code = 409;
        }
        if (e) {
            snprintf(e->id, sizeof e->id, "%.39s", path + strlen(REG) + 14);
            e->code = code;
            g_log_n++;
        }
        pthread_mutex_unlock(&g_mu);
        reply_loc(fd, code, "application/json",
                  code == 200 ? "{\"health\":\"1\"}" : "{\"code\":404,\"error\":\"x\"}",
                  loc[0] ? loc : NULL);
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/x-nmos/system/v1.0/global")) {
        int down = g_sys_down;
        if ((e = log_add("sys")) != NULL)
            g_log_n++;
        pthread_mutex_unlock(&g_mu);
        if (down) {
            reply(fd, 503, "application/json", "{}");
            return;
        }
        if (g_sys_body) {
            reply(fd, 200, "application/json", g_sys_body);
            return;
        }
        reply(fd, 200, "application/json",
              "{\"id\":\"9e4c2a1d-0000-4000-8000-000000000009\",\"version\":\"1:0\","
              "\"label\":\"sys\",\"description\":\"\",\"tags\":{},"
              "\"is04\":{\"heartbeat_interval\":1},"
              "\"ptp\":{\"announce_receipt_timeout\":3,\"domain_number\":0}}");
        return;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/manifest/", 10)) {
        if ((e = log_add("manifest")) != NULL) {
            /* The whole request-target's length (path[] holds at most 511). */
            const char *t = strchr(req, ' ');
            e->code = t ? (int)strcspn(t + 1, " \r\n") : 0;
            g_log_n++;
        }
        pthread_mutex_unlock(&g_mu);
        if (!strcmp(path, "/manifest/good.sdp") || !strncmp(path, "/manifest/long-", 15))
            reply(fd, 200, "application/sdp", k_manifest);
        else if (!strcmp(path, "/manifest/huge.sdp")) {
            static char huge[12000];
            size_t o = (size_t)snprintf(huge, sizeof huge, "%s", k_manifest);
            while (o + 40 < sizeof huge)
                o += (size_t)snprintf(huge + o, sizeof huge - o, "a=x-padding:%030d\r\n", 0);
            reply(fd, 200, "application/sdp", huge);
        }
        else if (!strcmp(path, "/manifest/not-sdp"))
            reply(fd, 200, "text/plain", "hello");
        else if (!strcmp(path, "/manifest/not-http")) {
            static const char junk[] = "hello there\r\n\r\nv=0\r\n";
            send(fd, junk, sizeof junk - 1, MSG_NOSIGNAL);
        }
        else if (!strcmp(path, "/manifest/no-body")) {
            static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: application/sdp\r\n";
            send(fd, head, sizeof head - 1, MSG_NOSIGNAL);
        }
        else
            reply(fd, 404, "application/json", "{}");
        return;
    }
    pthread_mutex_unlock(&g_mu);
    reply(fd, 404, "application/json", "{}");
}

static void *srv_thread(void *arg)
{
    (void)arg;
    for (;;) {
        int fd = accept(g_listen, NULL, NULL);
        struct timeval tv = {3, 0};
        if (fd < 0)
            break;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        handle(fd);
        close(fd);
    }
    return NULL;
}

static int start_registry(void)
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    int on = 1;

    g_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen < 0)
        return 0;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_listen, (struct sockaddr *)&a, sizeof a) < 0 || listen(g_listen, 16) < 0 ||
        getsockname(g_listen, (struct sockaddr *)&a, &alen) < 0)
        return 0;
    g_reg_port = ntohs(a.sin_port);
    return pthread_create(&g_srv_th, NULL, srv_thread, NULL) == 0;
}

static void stop_registry(void)
{
    shutdown(g_listen, SHUT_RDWR);
    pthread_join(g_srv_th, NULL);
    close(g_listen);
}

/* -------------------------------------------------------- node HTTP client --- */

static unsigned g_port;
static char g_resp[65536];

static unsigned pick_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    unsigned port = 0;

    if (fd < 0)
        return 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 &&
        getsockname(fd, (struct sockaddr *)&a, &alen) == 0)
        port = ntohs(a.sin_port);
    close(fd);
    return port;
}

static int http(const char *method, const char *path, const char *body)
{
    char req[8192];
    struct sockaddr_in a;
    struct timeval tv = {8, 0};
    ssize_t r, off = 0;
    int fd, n;
    const char *sp;

    n = snprintf(req, sizeof req,
                 "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n"
                 "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s",
                 method, path, body ? strlen(body) : 0, body ? body : "");
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)g_port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 || send(fd, req, (size_t)n, 0) != n) {
        close(fd);
        return -1;
    }
    memset(g_resp, 0, sizeof g_resp);
    while ((size_t)off + 1 < sizeof g_resp &&
           (r = recv(fd, g_resp + off, sizeof g_resp - 1 - (size_t)off, 0)) > 0)
        off += r;
    close(fd);
    sp = strchr(g_resp, ' ');
    return strncmp(g_resp, "HTTP/1.", 7) == 0 && sp ? atoi(sp + 1) : -1;
}

static const char *body_of(void)
{
    const char *p = strstr(g_resp, "\r\n\r\n");
    return p ? p + 4 : "";
}

/* ---------------------------------------------------------------- fixture --- */

static int g_act_n, g_act_null, g_cb_ok = 1;
static char g_act_id[80], g_act_sdp[4096];

static bool on_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    (void)server;
    pthread_mutex_lock(&g_mu);
    g_act_n++;
    snprintf(g_act_id, sizeof g_act_id, "%s", id ? id : "");
    g_act_null = sdp == NULL;
    snprintf(g_act_sdp, sizeof g_act_sdp, "%s", sdp ? sdp : "");
    pthread_mutex_unlock(&g_mu);
    return g_cb_ok ? true : false;
}

static void reset_act(void)
{
    pthread_mutex_lock(&g_mu);
    g_act_n = 0;
    g_act_null = 0;
    g_act_id[0] = g_act_sdp[0] = 0;
    g_cb_ok = 1;
    pthread_mutex_unlock(&g_mu);
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int log_count(void)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = g_log_n;
    pthread_mutex_unlock(&g_mu);
    return n;
}

/* Index of the first entry at or after `from` matching kind (+ type, + node id, + body needle). */
static int find_entry(int from, const char *kind, const char *type, const char *id,
                      const char *needle)
{
    int i, n = log_count();

    for (i = from < 0 ? 0 : from; i < n; i++) {
        const struct Entry *e = &g_log[i];
        if (strcmp(e->kind, kind) != 0)
            continue;
        if (type && strcmp(e->type, type) != 0)
            continue;
        if (id && strcmp(e->id, id) != 0)
            continue;
        if (needle && !strstr(e->body, needle))
            continue;
        return i;
    }
    return -1;
}

static int wait_entry(int ms, int from, const char *kind, const char *type, const char *id,
                      const char *needle)
{
    long end = now_ms() + ms;
    int i;

    while ((i = find_entry(from, kind, type, id, needle)) < 0 && now_ms() < end)
        usleep(20 * 1000);
    return i;
}

static int start_node(NvDsNmosNodeServer *server, const char *seed, NvDsNmosReceiverConfig *rx,
                      unsigned nrx, NvDsNmosSenderConfig *tx, unsigned ntx)
{
    NvDsNmosNodeConfig cfg = {0};
    int i;

    cfg.host_name = "nmos-node.example";
    cfg.host_addresses = &k_loop;
    cfg.num_host_addresses = 1;
    cfg.seed = seed;
    cfg.receivers = rx;
    cfg.num_receivers = nrx;
    cfg.senders = tx;
    cfg.num_senders = ntx;
    cfg.rtp_connection_activated = on_activate;
    for (i = 0; i < 8; i++) {
        memset(server, 0, sizeof *server);
        g_port = pick_port();
        cfg.http_port = g_port;
        if (g_port && create_nmos_node_server(&cfg, server))
            return 1;
    }
    return 0;
}

/* Every node_id/device_id/source_id/flow_id a POSTed resource names was POSTed
 * (and accepted) earlier in the same registration round. */
static int parents_first(int from, int to)
{
    static const char *const refs[] = {"node_id", "device_id", "source_id", "flow_id"};
    int i, j, k;

    for (i = from; i < to; i++) {
        if (strcmp(g_log[i].kind, "post") != 0)
            continue;
        for (k = 0; k < 4; k++) {
            char ref[40];
            int found = 0;
            if (!json_str(g_log[i].body, refs[k], ref, sizeof ref))
                continue;
            for (j = from; j < i && !found; j++)
                found = !strcmp(g_log[j].kind, "post") && g_log[j].code < 300 &&
                        !strcmp(g_log[j].id, ref);
            if (!found) {
                fprintf(stderr, "  %s %s names %s %s not registered before it\n", g_log[i].type,
                        g_log[i].id, refs[k], ref);
                return 0;
            }
        }
    }
    return 1;
}

static int count_type(int from, int to, const char *type)
{
    int i, n = 0;

    for (i = from; i < to; i++)
        n += !strcmp(g_log[i].kind, "post") && !strcmp(g_log[i].type, type) && g_log[i].code < 300;
    return n;
}

/* ------------------------------------------------------------------ tests --- */

static NvDsNmosNodeServer g_server;
static char g_node_id[40], g_rx_uuid[40];

static void test_discover_and_register(void)
{
    NvDsNmosReceiverConfig rx[1];
    NvDsNmosSenderConfig tx[2];
    int first_node, dev_fail, round, hb1, hb3, i;
    long t1, t3;

    rx[0].sdp = k_rx;
    tx[0].sdp = k_tx_video;
    tx[1].sdp = k_tx_audio;
    g_fail_device_posts = 1;
    CHECK(start_node(&g_server, "registration-contract", rx, 1, tx, 2), "create node");

    hb1 = wait_entry(12000, 0, "hb", NULL, NULL, NULL);
    CHECK(hb1 >= 0, "node registers and heartbeats with the DNS-SD discovered registry");
    pthread_mutex_lock(&g_mu);
    CHECK(g_q_register > 0, "unicast DNS-SD browse of _nmos-register._tcp");
    CHECK(g_q_system > 0, "unicast DNS-SD browse of _nmos-system._tcp");
    CHECK(g_q_dead_srv > 0, "every advertised instance is tried");
    pthread_mutex_unlock(&g_mu);
    CHECK(find_entry(0, "sys", NULL, NULL, NULL) >= 0, "IS-09 GET /global from the System API");
    if (hb1 < 0)
        return;

    first_node = find_entry(0, "post", NULL, NULL, NULL);
    CHECK(first_node >= 0 && !strcmp(g_log[first_node].type, "node"),
          "the first resource registered is the node");
    if (first_node >= 0)
        snprintf(g_node_id, sizeof g_node_id, "%s", g_log[first_node].id);
    CHECK(!strcmp(g_log[hb1].id, g_node_id), "heartbeat path is /health/nodes/{node id}");

    dev_fail = find_entry(0, "post", "device", NULL, NULL);
    CHECK(dev_fail >= 0 && g_log[dev_fail].code == 500, "first device POST was refused (500)");
    /* The round that succeeded: the last node POST before the first heartbeat. */
    for (round = -1, i = 0; i < hb1; i++)
        if (!strcmp(g_log[i].kind, "post") && !strcmp(g_log[i].type, "node"))
            round = i;
    CHECK(round > dev_fail, "a refused registration is retried from the node");
    if (round < 0)
        return;
    CHECK(count_type(round, hb1, "device") == 1, "retry registers the device");
    CHECK(count_type(round, hb1, "source") == 2 && count_type(round, hb1, "flow") == 2 &&
              count_type(round, hb1, "sender") == 2 && count_type(round, hb1, "receiver") == 1,
          "every source, flow, sender and receiver is registered");
    CHECK(parents_first(round, hb1), "resources are registered parents first");
    {
        int s = find_entry(round, "post", "sender", NULL, NULL);
        int f = find_entry(round, "post", "flow", NULL, NULL);
        int src = find_entry(round, "post", "source", NULL, NULL);
        int d = find_entry(round, "post", "device", NULL, NULL);
        CHECK(round < d && d < src && src < f && f < s, "node, device, source, flow, sender order");
    }
    i = find_entry(round, "post", "receiver", NULL, NULL);
    if (i >= 0)
        snprintf(g_rx_uuid, sizeof g_rx_uuid, "%s", g_log[i].id);
    CHECK(i >= 0 && strstr(g_log[i].body, "\"label\":\"source-0\""),
          "receiver registered with its x-nvds-id label");

    /* IS-09 is04.heartbeat_interval = 1 s (the default is 5 s). */
    t1 = now_ms();
    hb3 = wait_entry(4500, hb1 + 1, "hb", NULL, NULL, NULL);
    hb3 = hb3 >= 0 ? wait_entry(4500, hb3 + 1, "hb", NULL, NULL, NULL) : -1;
    t3 = now_ms();
    CHECK(hb3 >= 0 && t3 - t1 < 4500, "heartbeats follow the IS-09 heartbeat_interval");
}

static void test_update_on_change(void)
{
    NvDsNmosReceiverConfig extra = {0};
    char path[256], body[512];
    int from;

    from = log_count();
    extra.sdp = k_rx_extra;
    CHECK(add_nmos_receiver_to_node_server(&g_server, &extra), "add receiver at runtime");
    CHECK(wait_entry(4000, from, "post", "receiver", NULL, "\"label\":\"source-7\"") >= 0,
          "a receiver added later is registered");

    /* IS-05 activation changes the IS-04 receiver subscription: POST it again. */
    reset_act();
    from = log_count();
    snprintf(body, sizeof body,
             "{\"sender_id\":\"%s\",\"master_enable\":true,"
             "\"activation\":{\"mode\":\"activate_immediate\"}}",
             k_sender_uuid);
    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_uuid);
    CHECK(http("PATCH", path, body) == 200, "IS-05 immediate activation");
    CHECK(wait_entry(4000, from, "post", "receiver", g_rx_uuid, "\"active\":true") >= 0,
          "registry receives the receiver with subscription.active true after IS-05 activation");

    /* Application-side activation changes it too. */
    from = log_count();
    CHECK(nmos_connection_rtp_activate(&g_server, "source-0", NULL), "app deactivation");
    CHECK(wait_entry(4000, from, "post", "receiver", g_rx_uuid, "\"active\":false") >= 0,
          "registry receives the receiver with subscription.active false after app deactivation");
}

static void test_heartbeat_404_reregisters(void)
{
    int from, hb, node, dev, rx;

    pthread_mutex_lock(&g_mu);
    g_hb_404 = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    hb = wait_entry(4000, from, "hb", NULL, NULL, NULL);
    CHECK(hb >= 0 && g_log[hb].code == 404, "registry answers a heartbeat with 404");
    if (hb < 0)
        return;
    node = wait_entry(4000, hb, "post", "node", g_node_id, NULL);
    CHECK(node > hb, "404 heartbeat → node registered again");
    dev = wait_entry(4000, hb, "post", "device", NULL, NULL);
    rx = wait_entry(4000, hb, "post", "receiver", g_rx_uuid, NULL);
    CHECK(node > hb && dev > node && rx > dev, "re-registration is in order");
    CHECK(wait_entry(4000, rx, "hb", NULL, g_node_id, NULL) > rx, "heartbeats resume");
}

/* Index of the last accepted POST of `type` whose body has `needle`. */
static int last_post(const char *type, const char *needle)
{
    int i, n = log_count(), hit = -1;

    for (i = 0; i < n; i++)
        if (!strcmp(g_log[i].kind, "post") && !strcmp(g_log[i].type, type) && g_log[i].code < 300 &&
            (!needle || strstr(g_log[i].body, needle)))
            hit = i;
    return hit;
}

/* "Registration Updates": removed resources are DELETEd from the registry. */
static void test_remove_deletes(void)
{
    char rx7[40] = "", sid[40] = "", fid[40] = "", srcid[40] = "";
    int i, from, ds, df, dsrc;

    i = last_post("receiver", "\"label\":\"source-7\"");
    if (i >= 0)
        snprintf(rx7, sizeof rx7, "%s", g_log[i].id);
    i = last_post("sender", "\"label\":\"sink-1\"");
    if (i >= 0) {
        snprintf(sid, sizeof sid, "%s", g_log[i].id);
        json_str(g_log[i].body, "flow_id", fid, sizeof fid);
    }
    i = fid[0] ? last_post("flow", fid) : -1;
    if (i >= 0)
        json_str(g_log[i].body, "source_id", srcid, sizeof srcid);
    CHECK(rx7[0] && sid[0] && fid[0] && srcid[0], "ids of the receiver and sender to remove");

    /* The registry holds the node at another version: 409 to the DELETE. */
    pthread_mutex_lock(&g_mu);
    g_del_409 = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    CHECK(remove_nmos_receiver_from_node_server(&g_server, "source-7"), "remove receiver");
    i = wait_entry(4000, from, "del", "receivers", rx7, "/x-nmos/registration/v1.3/");
    CHECK(i >= 0, "removed receiver → DELETE /resource/receivers/{id}");
    CHECK(i >= 0 && g_log[i].code == 409, "registry answers that DELETE with 409");
    ds = i >= 0 ? wait_entry(4000, i, "del", "nodes", g_node_id, "/registration/v1.2/") : -1;
    CHECK(ds > i, "409 DELETE → the node is unregistered at the registered version");
    df = ds >= 0 ? wait_entry(4000, ds, "post", "node", g_node_id, NULL) : -1;
    CHECK(df > ds, "... and registered again");
    CHECK(df >= 0 && wait_entry(4000, df, "hb", NULL, g_node_id, NULL) > df &&
              find_entry(df, "post", "receiver", rx7, NULL) < 0,
          "the removed receiver is not registered again");

    from = log_count();
    CHECK(remove_nmos_sender_from_node_server(&g_server, "sink-1"), "remove sender");
    ds = wait_entry(4000, from, "del", "senders", sid, NULL);
    df = wait_entry(4000, from, "del", "flows", fid, NULL);
    dsrc = wait_entry(4000, from, "del", "sources", srcid, NULL);
    CHECK(ds >= 0 && df >= 0 && dsrc >= 0, "removed sender → its sender, flow and source DELETEd");
    CHECK(ds < df && df < dsrc, "children are DELETEd before their parents");
    CHECK(find_entry(from, "del", "devices", NULL, NULL) < 0 &&
              find_entry(from, "del", "nodes", NULL, NULL) < 0 &&
              find_entry(from, "del", "receivers", NULL, NULL) < 0,
          "resources still on the node are not DELETEd");
}

/* "Node Encounters HTTP 409 On Registration Or Heartbeat": unregister at the registered
 * version (Location), then register again at v1.3, parents first. */
static void test_conflict_409(void)
{
    char want[160];
    int from, hb, del, node, dev, rx;

    snprintf(want, sizeof want, "/x-nmos/registration/v1.2/resource/nodes/%s", g_node_id);
    pthread_mutex_lock(&g_mu);
    g_hb_409 = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    hb = wait_entry(4000, from, "hb", NULL, NULL, NULL);
    CHECK(hb >= 0 && g_log[hb].code == 409, "registry answers a heartbeat with 409");
    if (hb < 0)
        return;
    del = wait_entry(4000, hb, "del", "nodes", g_node_id, NULL);
    CHECK(del > hb && !strcmp(g_log[del].body, want),
          "409 heartbeat → DELETE of the node at the registered version (v1.2)");
    node = wait_entry(4000, hb, "post", "node", g_node_id, NULL);
    dev = wait_entry(4000, hb, "post", "device", NULL, NULL);
    rx = wait_entry(4000, hb, "post", "receiver", g_rx_uuid, NULL);
    CHECK(del >= 0 && node > del && dev > node && rx > dev,
          "... then the node re-registers each resource in order");
    CHECK(wait_entry(4000, rx, "hb", NULL, g_node_id, NULL) > rx, "heartbeats resume after 409");

    /* A 409 to a registration POST is handled the same way. */
    pthread_mutex_lock(&g_mu);
    g_node_post_409 = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    nmos_connection_rtp_activate(&g_server, "source-0", NULL); /* a change: register again */
    node = wait_entry(4000, from, "post", "node", NULL, NULL);
    CHECK(node >= 0 && g_log[node].code == 409, "registry answers a node POST with 409");
    del = node >= 0 ? wait_entry(4000, node, "del", "nodes", g_node_id, NULL) : -1;
    CHECK(del > node && !strcmp(g_log[del].body, want),
          "409 POST → DELETE of the node at the registered version");
    CHECK(del >= 0 && wait_entry(4000, del, "post", "node", g_node_id, NULL) > del &&
              wait_entry(4000, del, "hb", NULL, g_node_id, NULL) > del,
          "... then it registers again and heartbeats");

    /* Without a Location the registered version is unknown: no DELETE at a guessed
     * version, and the node keeps going (here the only registry, after a back-off). */
    pthread_mutex_lock(&g_mu);
    g_hb_409_noloc = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    hb = wait_entry(4000, from, "hb", NULL, NULL, NULL);
    CHECK(hb >= 0 && g_log[hb].code == 409, "409 without Location");
    CHECK(hb >= 0 && wait_entry(6000, hb + 1, "hb", NULL, g_node_id, NULL) > hb,
          "heartbeats resume after a 409 without Location");
    CHECK(find_entry(from, "del", NULL, NULL, NULL) < 0, "no DELETE at a guessed version");

    /* The unregistration itself fails (503): the registry is unavailable, so the node
     * backs off before it contacts it again. */
    pthread_mutex_lock(&g_mu);
    g_hb_409 = 1;
    g_del_503 = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    del = wait_entry(4000, from, "del", "nodes", g_node_id, NULL);
    CHECK(del >= 0 && g_log[del].code == 503, "DELETE at the registered version answered 503");
    {
        long t = now_ms();
        hb = del >= 0 ? wait_entry(6000, del + 1, "hb", NULL, g_node_id, NULL) : -1;
        CHECK(hb > del && now_ms() - t >= 300, "unavailable registry → contacted again later");
    }
}

/* IS-04 "Node Encounters HTTP 400": the refused request is not repeated unchanged. */
static void test_refused_400(void)
{
    int from, rx, hb;

    pthread_mutex_lock(&g_mu);
    g_rx_post_400 = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    nmos_connection_rtp_activate(&g_server, "source-0", NULL); /* a change: register again */
    rx = wait_entry(4000, from, "post", "receiver", g_rx_uuid, NULL);
    CHECK(rx >= 0 && g_log[rx].code == 400, "registry refuses the receiver with 400");
    hb = rx >= 0 ? wait_entry(4000, rx, "hb", NULL, g_node_id, NULL) : -1;
    CHECK(hb > rx, "heartbeats go on");
    usleep(1500 * 1000);
    CHECK(rx >= 0 && find_entry(rx + 1, "post", "receiver", g_rx_uuid, NULL) < 0,
          "the refused receiver is not sent again until it changes");
}

/* "Node Encounters HTTP 500 (or other 5xx)": with every registry answering 5xx the
 * retries back off exponentially instead of repeating every poll. */
static void test_5xx_backoff(void)
{
    NvDsNmosReceiverConfig extra = {0};
    char rx7[40] = "";
    long t0, at[8];
    int from, i, n = 0;

    /* A receiver removed while the registry is down is DELETEd once it is back. */
    from = log_count();
    extra.sdp = k_rx_extra;
    CHECK(add_nmos_receiver_to_node_server(&g_server, &extra), "add receiver again");
    i = wait_entry(4000, from, "post", "receiver", NULL, "\"label\":\"source-7\"");
    if (i >= 0)
        snprintf(rx7, sizeof rx7, "%s", g_log[i].id);
    CHECK(i >= 0 && wait_entry(4000, i, "hb", NULL, g_node_id, NULL) > i, "registered");

    pthread_mutex_lock(&g_mu);
    g_all_5xx = 1;
    pthread_mutex_unlock(&g_mu);
    CHECK(remove_nmos_receiver_from_node_server(&g_server, "source-7"), "remove while down");
    from = log_count();
    t0 = now_ms();
    while (now_ms() - t0 < 5000) {
        int c = log_count();
        for (i = from; i < c && n < 8; i++)
            if (strcmp(g_log[i].kind, "sys") != 0 && strcmp(g_log[i].kind, "manifest") != 0)
                at[n++] = now_ms() - t0;
        from = c;
        usleep(10 * 1000);
    }
    pthread_mutex_lock(&g_mu);
    g_all_5xx = 0;
    pthread_mutex_unlock(&g_mu);
    CHECK(n >= 2 && n <= 5, "5xx from every registry → a handful of attempts in 5 s, not 25");
    if (n >= 3)
        CHECK(at[2] - at[1] >= at[1] - at[0] - 100, "the wait between attempts grows");
    CHECK(wait_entry(12000, log_count(), "hb", NULL, g_node_id, NULL) >= 0,
          "heartbeats resume once the registry recovers");
    for (t0 = now_ms(), i = -1; i < 0 && now_ms() - t0 < 4000; usleep(20 * 1000)) {
        i = find_entry(0, "del", "receivers", rx7, NULL);
        while (i >= 0 && g_log[i].code != 204)
            i = find_entry(i + 1, "del", "receivers", rx7, NULL);
    }
    CHECK(rx7[0] && i >= 0, "the receiver removed during the outage is DELETEd afterwards");
}

/* "Controlled Unregistration": on shutdown every resource is DELETEd, children first,
 * the Node last. */
static void check_unregistered(int from)
{
    int i, n = log_count(), node = -1, dev = -1, last_child = -1;

    for (i = from; i < n; i++) {
        if (strcmp(g_log[i].kind, "del") != 0)
            continue;
        if (!strcmp(g_log[i].type, "nodes"))
            node = i;
        else if (!strcmp(g_log[i].type, "devices"))
            dev = i;
        else
            last_child = i;
    }
    CHECK(node >= 0 && dev >= 0 && last_child >= 0, "shutdown DELETEs node, device and children");
    CHECK(last_child < dev && dev < node, "children before the device, the node last");
    CHECK(find_entry(from, "del", "receivers", g_rx_uuid, NULL) >= 0 &&
              find_entry(from, "del", "senders", NULL, NULL) >= 0 &&
              find_entry(from, "del", "flows", NULL, NULL) >= 0 &&
              find_entry(from, "del", "sources", NULL, NULL) >= 0,
          "every resource type is DELETEd");
    CHECK(node < 0 || !strcmp(g_log[node].id, g_node_id), "the node DELETE names the node");
}

static void put_target(const char *body)
{
    char path[256];
    snprintf(path, sizeof path, NODE "/receivers/%s/target", g_rx_uuid);
    (void)http("PUT", path, body);
}

static int status_of(void)
{
    const char *sp = strchr(g_resp, ' ');
    return sp ? atoi(sp + 1) : -1;
}

static void test_put_target(void)
{
    char body[512], path[256], c[8192];
    int from;

    reset_act();
    from = log_count();
    snprintf(body, sizeof body,
             "{\"id\":\"%s\",\"version\":\"1:1\",\"label\":\"peer\",\"description\":\"\","
             "\"tags\":{},\"flow_id\":null,\"transport\":\"urn:x-nmos:transport:rtp\","
             "\"device_id\":\"5e5e5e5e-0000-4000-8000-000000000001\","
             "\"manifest_href\":\"http://127.0.0.1:%u/manifest/good.sdp\"}",
             k_sender_uuid, g_reg_port);
    put_target(body);
    CHECK(status_of() == 202, "PUT target with a sender → 202 Accepted");
    compact_into(body_of(), c, sizeof c);
    CHECK(json_valid(body_of()) && strstr(c, k_sender_uuid), "202 body is the target sender");
    CHECK(find_entry(from, "manifest", NULL, NULL, NULL) >= 0, "manifest_href fetched");
    CHECK(g_act_n == 1 && !strcmp(g_act_id, "source-0") && !g_act_null,
          "target subscribe calls the activation callback with the receiver's x-nvds-id");
    CHECK(strstr(g_act_sdp, "239.100.0.1") != NULL, "callback SDP is the fetched manifest");
    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx_uuid);
    CHECK(http("GET", path, NULL) == 200, "GET receiver");
    compact_into(body_of(), c, sizeof c);
    snprintf(body, sizeof body, "\"subscription\":{\"sender_id\":\"%s\",\"active\":true}",
             k_sender_uuid);
    CHECK(strstr(c, body) != NULL, "IS-04 subscription names the target sender");
    CHECK(wait_entry(4000, from, "post", "receiver", g_rx_uuid, body) >= 0,
          "registry receives the subscribed receiver");

    reset_act();
    put_target("{}");
    CHECK(status_of() == 202, "PUT target {} (unsubscribe) → 202");
    CHECK(g_act_n == 1 && g_act_null, "unsubscribe calls back with a null SDP");
    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx_uuid);
    http("GET", path, NULL);
    compact_into(body_of(), c, sizeof c);
    CHECK(strstr(c, "\"subscription\":{\"sender_id\":null,\"active\":false}") != NULL,
          "unsubscribe clears the IS-04 subscription");

    reset_act();
    put_target("{\"id\":");
    CHECK(status_of() == 400, "malformed target body → 400");
    put_target("{\"label\":\"no id\"}");
    CHECK(status_of() == 400, "target without id → 400");
    put_target("[]");
    CHECK(status_of() == 400, "target that is not an object → 400");
    snprintf(body, sizeof body,
             "{\"id\":\"not-a-uuid\",\"manifest_href\":\"http://127.0.0.1:%u/manifest/good.sdp\"}",
             g_reg_port);
    put_target(body);
    CHECK(status_of() == 400, "target id that is not a UUID → 400");
    snprintf(body, sizeof body,
             "{\"id\":\"%s\",\"manifest_href\":\"http://127.0.0.1:%u/manifest/good.sdp\"}",
             k_sender_uuid, g_reg_port);
    snprintf(path, sizeof path, NODE "/receivers/%s/target",
             "0badc0de-0000-4000-8000-000000000000");
    CHECK(http("PUT", path, body) == 404, "PUT target of an unknown receiver → 404");
    CHECK(g_act_n == 0, "rejected target requests never call back");

    /* A manifest that cannot be fetched or is not SDP is an error, nothing activates. */
    {
        static const char *with_port[] = {
            "http://127.0.0.1:%u/manifest/missing.sdp", "http://127.0.0.1:%u/manifest/not-sdp",
            "https://127.0.0.1:%u/manifest/good.sdp",   "http://:%u/manifest/good.sdp",
            "http://[::1]:%u/manifest/good.sdp",        "http://127.0.0.1:%u/manifest/huge.sdp",
            "http://127.0.0.1:%u/manifest/not-http",    "http://127.0.0.1:%u/manifest/no-body"};
        static const char *literal[] = {
            "http://127.0.0.1:0/manifest/good.sdp", "http://127.0.0.1:70000/manifest/good.sdp",
            "http://127.0.0.1", "http://127.0.0.1/manifest/default-port.sdp"};
        size_t k;
        for (k = 0; k < sizeof with_port / sizeof with_port[0] + sizeof literal / sizeof literal[0];
             k++) {
            char href[160], msg[200];
            size_t np = sizeof with_port / sizeof with_port[0];
            if (k < np)
                snprintf(href, sizeof href, with_port[k], g_reg_port);
            else
                snprintf(href, sizeof href, "%s", literal[k - np]);
            snprintf(body, sizeof body, "{\"id\":\"%s\",\"manifest_href\":\"%s\"}", k_sender_uuid,
                     href);
            put_target(body);
            snprintf(msg, sizeof msg, "unusable manifest_href %s → 400", href);
            CHECK(status_of() == 400, msg);
        }
        /* A port nothing listens on. */
        {
            unsigned dead = pick_port();
            char href[160];
            snprintf(href, sizeof href, "http://127.0.0.1:%u/manifest/good.sdp", dead);
            snprintf(body, sizeof body, "{\"id\":\"%s\",\"manifest_href\":\"%s\"}", k_sender_uuid,
                     href);
            put_target(body);
            CHECK(status_of() == 400, "manifest_href that refuses the connection → 400");
        }
        /* A 1 KiB manifest_href: the node fetches exactly that URL or reports an
         * error; it never fetches a shortened URL (here one that also serves SDP). */
        {
            static char href[1200], big[1400];
            int m, from_m = log_count(), got;
            size_t o = (size_t)snprintf(href, sizeof href, "http://127.0.0.1:%u/manifest/long-",
                                        g_reg_port);
            size_t path_len;
            while (o + 2 < sizeof href)
                href[o++] = 'a';
            href[o] = 0;
            path_len = strlen(strchr(href + 7, '/'));
            snprintf(big, sizeof big, "{\"id\":\"%s\",\"manifest_href\":\"%s\"}", k_sender_uuid,
                     href);
            put_target(big);
            got = status_of();
            m = find_entry(from_m, "manifest", NULL, NULL, NULL);
            if (got == 202)
                CHECK(m >= 0 && (size_t)g_log[m].code == path_len,
                      "1 KiB manifest_href accepted → that exact URL was fetched");
            else
                CHECK(got == 400 && (m < 0 || (size_t)g_log[m].code == path_len),
                      "1 KiB manifest_href refused → no other URL fetched");
            reset_act();
        }
        snprintf(body, sizeof body, "{\"id\":\"%s\"}", k_sender_uuid);
        put_target(body);
        CHECK(status_of() == 400, "subscribe without manifest_href → 400");
        CHECK(g_act_n == 0, "no activation without a usable manifest");
    }

    /* The application refuses: error, subscription unchanged. */
    reset_act();
    g_cb_ok = 0;
    snprintf(body, sizeof body,
             "{\"id\":\"%s\",\"manifest_href\":\"http://127.0.0.1:%u/manifest/good.sdp\"}",
             k_sender_uuid, g_reg_port);
    put_target(body);
    CHECK(status_of() >= 400 && status_of() != 404, "refused target activation → error");
    CHECK(g_act_n == 1, "callback consulted");
    snprintf(path, sizeof path, NODE "/receivers/%s", g_rx_uuid);
    http("GET", path, NULL);
    compact_into(body_of(), c, sizeof c);
    CHECK(strstr(c, "\"active\":false") != NULL, "refused target leaves the receiver inactive");
    g_cb_ok = 1;
}

/* A node whose System API answers `sys_body`: it registers, and its first
 * heartbeat index is returned (-1 if none). The node is left running. */
static int start_with_system(NvDsNmosNodeServer *node, const char *seed, const char *sys_body)
{
    NvDsNmosReceiverConfig rx = {0};
    int from = log_count();

    pthread_mutex_lock(&g_mu);
    g_sys_body = sys_body;
    pthread_mutex_unlock(&g_mu);
    rx.sdp = k_rx;
    if (!start_node(node, seed, &rx, 1, NULL, 0))
        return -1;
    return wait_entry(12000, from, "hb", NULL, NULL, NULL);
}

/* IS-09 is04.heartbeat_interval below the minimum of 1 s, read with JSON
 * whitespace around the colon, and a domain_number that is not a number; the
 * registry is found through DNS answers that carry records to skip. */
static void test_system_heartbeat_floor_and_dns_skips(void)
{
    NvDsNmosNodeServer node;
    int hb, hb2;
    long t;

    g_reg_service = "_nmos-register._tcp";
    g_dns_malformed = 1;
    hb = start_with_system(
        &node, "system-floor",
        "{\"is04\":{\"heartbeat_interval\" :  0},\"ptp\":{\"domain_number\":\"x\"}}");
    CHECK(hb >= 0, "registry found past unusable PTR, A and SRV records (RFC 2782, RFC 6763)");
    if (hb >= 0) {
        t = now_ms();
        hb2 = wait_entry(3500, hb + 1, "hb", NULL, g_log[hb].id, NULL);
        CHECK(hb2 > hb && now_ms() - t < 3500,
              "heartbeat_interval 0 → heartbeats at the 1 s minimum, not the 5 s default");
    }
    CHECK(destroy_nmos_node_server(&node), "destroy");
    g_dns_malformed = 0;
}

/* A heartbeat_interval far above the default is not shortened to it; an
 * IS-09 document with neither field, or with a key and no value, leaves the
 * defaults and registration goes ahead. */
static void test_system_heartbeat_ceiling_and_missing_fields(void)
{
    NvDsNmosNodeServer node;
    int hb;

    hb =
        start_with_system(&node, "system-ceiling",
                          "{\"is04\":{\"heartbeat_interval\":1000},\"comment\":\"domain_number\"}");
    CHECK(hb >= 0, "registers with a long heartbeat_interval");
    if (hb >= 0)
        CHECK(wait_entry(6000, hb + 1, "hb", NULL, g_log[hb].id, NULL) < 0,
              "heartbeat_interval 1000 → no heartbeat at the 5 s default");
    CHECK(destroy_nmos_node_server(&node), "destroy");

    hb = start_with_system(&node, "system-empty", "{}");
    CHECK(hb >= 0, "registers with an IS-09 document without is04/ptp");
    CHECK(destroy_nmos_node_server(&node), "destroy");
    g_sys_body = NULL;
}

int main(void)
{
    NvDsNmosNodeServer legacy;
    NvDsNmosReceiverConfig rx = {0};
    int from, hb;

    if (!start_registry()) {
        fprintf(stderr, "FAIL: registry socket\n");
        return 1;
    }
    test_discover_and_register();
    if (g_node_id[0] && g_rx_uuid[0]) {
        test_update_on_change();
        test_heartbeat_404_reregisters();
        test_put_target();
        test_remove_deletes();
        test_conflict_409();
        test_refused_400();
        test_5xx_backoff();
    }
    from = log_count();
    CHECK(destroy_nmos_node_server(&g_server), "destroy");
    if (g_node_id[0] && g_rx_uuid[0])
        check_unregistered(from);

    /* Pre-v1.3 registries advertise _nmos-registration._tcp; the v1.3 name only
     * has an instance that does not resolve. The System API is down (IS-09 is
     * optional), so registration goes ahead with the defaults. */
    g_reg_service = "_nmos-registration._tcp";
    g_sys_down = 1;
    from = log_count();
    rx.sdp = k_rx;
    CHECK(start_node(&legacy, "registration-legacy", &rx, 1, NULL, 0), "create second node");
    hb = wait_entry(12000, from, "hb", NULL, NULL, NULL);
    CHECK(hb >= 0, "registry advertised as _nmos-registration._tcp is used");
    CHECK(g_q_registration > 0, "legacy service name browsed");
    /* A registry that is down at shutdown gets one attempt, not one per resource. */
    pthread_mutex_lock(&g_mu);
    g_all_5xx = 1;
    pthread_mutex_unlock(&g_mu);
    from = log_count();
    CHECK(destroy_nmos_node_server(&legacy), "destroy second node");
    pthread_mutex_lock(&g_mu);
    g_all_5xx = 0;
    pthread_mutex_unlock(&g_mu);
    {
        int i, dels = 0, n = log_count();
        for (i = from; i < n; i++)
            dels += !strcmp(g_log[i].kind, "del");
        CHECK(dels == 1, "registry down at shutdown → unregistration stops after one DELETE");
    }
    g_sys_down = 0;
    test_system_heartbeat_floor_and_dns_skips();
    test_system_heartbeat_ceiling_and_missing_fields();

    stop_registry();
    if (g_fail) {
        int i;
        for (i = 0; i < g_log_n; i++)
            fprintf(stderr, "  [%d] %s %s %s %d\n", i, g_log[i].kind, g_log[i].type, g_log[i].id,
                    g_log[i].code);
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsnmos_registration: ok\n");
    return 0;
}
