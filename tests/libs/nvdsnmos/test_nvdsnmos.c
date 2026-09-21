/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for libnvdsnmos from frozen includes/nvdsnmos.h (issue #205):
 *
 *   create_nmos_node_server / destroy_nmos_node_server
 *   bind HTTP on 127.0.0.1:<ephemeral http_port>
 *   GET IS-04 Node API and /x-nmos/node/v1.3/self JSON → 200
 *   destroy tears the listener down
 *
 * No ST 2110 NIC. No mDNS / registry discovery (SKIP without a registry).
 * Not nvds_rest_server /api/v1 and not nvds_otel /metrics.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static const char *k_loop = "127.0.0.1";

static const char *k_recv_sdp = "v=0\n"
                                "o=- 0 0 IN IP4 127.0.0.1\n"
                                "s=ST2110-20 receiver\n"
                                "t=0 0\n"
                                "a=x-nvds-id:source-0\n"
                                "m=video 50008 RTP/AVP 96\n"
                                "c=IN IP4 127.0.0.1\n"
                                "a=rtpmap:96 raw/90000\n";

static const char *k_send_sdp = "v=0\n"
                                "o=- 0 0 IN IP4 127.0.0.1\n"
                                "s=ST2110-20 sender\n"
                                "t=0 0\n"
                                "a=x-nvds-id:sink-0\n"
                                "m=video 50004 RTP/AVP 96\n"
                                "c=IN IP4 127.0.0.1\n"
                                "a=x-nvds-src-port:50004\n"
                                "a=rtpmap:96 raw/90000\n";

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
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &alen) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static int http_exchange(const char *host, unsigned port, const char *req, char *resp,
                         size_t resp_sz)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv;
    ssize_t n, off = 0;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    if (send(fd, req, strlen(req), 0) <= 0) {
        close(fd);
        return -1;
    }
    memset(resp, 0, resp_sz);
    while ((size_t)off + 1 < resp_sz) {
        n = recv(fd, resp + off, resp_sz - 1 - (size_t)off, 0);
        if (n <= 0)
            break;
        off += n;
    }
    close(fd);
    return off > 0 ? 0 : -1;
}

static int http_get(const char *host, unsigned port, const char *path, char *resp, size_t resp_sz)
{
    char req[512];

    snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n\r\n", path,
             host, port);
    return http_exchange(host, port, req, resp, resp_sz);
}

static int wait_get(const char *host, unsigned port, const char *path, char *resp, size_t resp_sz)
{
    int i;

    for (i = 0; i < 50; i++) {
        if (http_get(host, port, path, resp, resp_sz) == 0)
            return 0;
        usleep(20 * 1000);
    }
    return -1;
}

static int http_status(const char *resp)
{
    const char *p;

    if (!resp || strncmp(resp, "HTTP/1.", 7) != 0)
        return -1;
    p = strchr(resp, ' ');
    return p ? atoi(p + 1) : -1;
}

static const char *http_body(const char *resp)
{
    const char *p = strstr(resp, "\r\n\r\n");
    return p ? p + 4 : NULL;
}

static int start_ephemeral(NvDsNmosNodeConfig *cfg, NvDsNmosNodeServer *server, unsigned *port)
{
    int i;

    cfg->host_addresses = &k_loop;
    cfg->num_host_addresses = 1;
    if (!cfg->host_name)
        cfg->host_name = "nmos-node.local";
    {
        void *ud = server->user_data;
        memset(server, 0, sizeof *server);
        server->user_data = ud;
    }
    for (i = 0; i < 8; i++) {
        unsigned p = pick_port();
        if (!p)
            continue;
        cfg->http_port = p;
        if (create_nmos_node_server(cfg, server)) {
            *port = p;
            return 1;
        }
    }
    return 0;
}

static void test_log_levels(void)
{
    CHECK(NVDSNMOS_LOG_DEVEL == -40, "LOG_DEVEL");
    CHECK(NVDSNMOS_LOG_VERBOSE == -10, "LOG_VERBOSE");
    CHECK(NVDSNMOS_LOG_INFO == 0, "LOG_INFO");
    CHECK(NVDSNMOS_LOG_WARNING == 10, "LOG_WARNING");
    CHECK(NVDSNMOS_LOG_ERROR == 20, "LOG_ERROR");
    CHECK(NVDSNMOS_LOG_SEVERE == 30, "LOG_SEVERE");
    CHECK(NVDSNMOS_LOG_FATAL == 40, "LOG_FATAL");
}

static void test_create_destroy_null(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer server = {0};

    CHECK(!create_nmos_node_server(NULL, &server), "create null config");
    CHECK(!create_nmos_node_server(&cfg, NULL), "create null server");
    CHECK(!destroy_nmos_node_server(NULL), "destroy null");
    CHECK(!destroy_nmos_node_server(&server), "destroy zeroed server");
    CHECK(!add_nmos_receiver_to_node_server(NULL, NULL), "add receiver null");
    CHECK(!add_nmos_sender_to_node_server(NULL, NULL), "add sender null");
    CHECK(!remove_nmos_receiver_from_node_server(NULL, "x"), "remove receiver null");
    CHECK(!remove_nmos_sender_from_node_server(NULL, "x"), "remove sender null");
    CHECK(!nmos_connection_rtp_activate(NULL, "x", NULL), "activate null server");
}

static int g_log_n;
static void on_log(NvDsNmosNodeServer *server, const char *categories, int level,
                   const char *message)
{
    (void)server;
    (void)categories;
    (void)level;
    (void)message;
    g_log_n++;
}

static void test_create_get_self_destroy(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer server = {0};
    unsigned port = 0;
    char resp[8192];
    const char *body;
    int token = 0x6e6d6f73;

    g_log_n = 0;
    cfg.log_callback = on_log;
    cfg.log_level = NVDSNMOS_LOG_INFO;
    cfg.seed = "contract-seed";
    memset(&server, 0, sizeof server);
    server.user_data = &token;
    CHECK(start_ephemeral(&cfg, &server, &port), "create 127.0.0.1:ephemeral");
    CHECK(server.impl != NULL, "impl set");
    CHECK(port > 0 && port <= 65535, "ephemeral port");
    CHECK(g_log_n > 0, "log_callback on start");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/self", resp, sizeof resp) == 0,
          "GET self connects");
    CHECK(http_status(resp) == 200, "GET self 200");
    CHECK(strstr(resp, "application/json") != NULL, "self content-type json");
    body = http_body(resp);
    CHECK(body != NULL && body[0] == '{', "self JSON object");
    CHECK(strstr(body, "\"id\"") != NULL, "self id");
    CHECK(strstr(body, "\"href\"") != NULL, "self href");
    CHECK(strstr(body, "\"api\"") != NULL, "self api");
    CHECK(strstr(body, "v1.3") != NULL, "self api version v1.3");
    CHECK(strstr(body, "nmos-node.local") != NULL, "self hostname");
    CHECK(strstr(body, "127.0.0.1") != NULL, "self host address");
    CHECK(strstr(body, "clocks") != NULL, "self clocks");
    CHECK(strstr(body, "interfaces") != NULL, "self interfaces");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/", resp, sizeof resp) == 0, "GET node API");
    CHECK(http_status(resp) == 200, "GET node API 200");
    body = http_body(resp);
    CHECK(body != NULL && body[0] == '[', "node versions array");
    CHECK(strstr(body, "v1.3") != NULL, "node API lists v1.3");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/", resp, sizeof resp) == 0,
          "GET node v1.3");
    CHECK(http_status(resp) == 200, "GET node v1.3 200");
    body = http_body(resp);
    CHECK(body && strstr(body, "self/") != NULL, "lists self/");
    CHECK(body && strstr(body, "devices/") != NULL, "lists devices/");
    CHECK(body && strstr(body, "senders/") != NULL, "lists senders/");
    CHECK(body && strstr(body, "receivers/") != NULL, "lists receivers/");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/", resp, sizeof resp) == 0, "GET /x-nmos/");
    CHECK(http_status(resp) == 200, "GET /x-nmos/ 200");
    body = http_body(resp);
    CHECK(body && strstr(body, "node/") != NULL, "root lists node/");

    CHECK(wait_get("127.0.0.1", port, "/api/v1/stream/add", resp, sizeof resp) == 0,
          "GET rest_server path");
    CHECK(http_status(resp) == 404, "/api/v1 is not this library");
    CHECK(wait_get("127.0.0.1", port, "/metrics", resp, sizeof resp) == 0, "GET otel path");
    CHECK(http_status(resp) == 404, "/metrics is not this library");

    CHECK(server.user_data == &token, "user_data preserved");
    CHECK(destroy_nmos_node_server(&server), "destroy");
    CHECK(server.impl == NULL, "impl cleared");
    CHECK(http_get("127.0.0.1", port, "/x-nmos/node/v1.3/self", resp, sizeof resp) != 0,
          "destroy closes listener");
    CHECK(!destroy_nmos_node_server(&server), "double destroy is false");
}

static void test_seed_repeatable_uuid(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer a = {0}, b = {0};
    unsigned pa = 0, pb = 0;
    char ra[4096], rb[4096];
    const char *ba, *bb;
    const char *ida, *idb;

    cfg.seed = "repeatable-uuid-seed";
    CHECK(start_ephemeral(&cfg, &a, &pa), "create A");
    cfg.host_name = "nmos-node.local";
    CHECK(start_ephemeral(&cfg, &b, &pb), "create B");
    CHECK(wait_get("127.0.0.1", pa, "/x-nmos/node/v1.3/self", ra, sizeof ra) == 0, "GET A");
    CHECK(wait_get("127.0.0.1", pb, "/x-nmos/node/v1.3/self", rb, sizeof rb) == 0, "GET B");
    ba = http_body(ra);
    bb = http_body(rb);
    CHECK(ba && bb, "both bodies");
    ida = ba ? strstr(ba, "\"id\"") : NULL;
    idb = bb ? strstr(bb, "\"id\"") : NULL;
    CHECK(ida && idb, "both ids");
    if (ida && idb)
        CHECK(strncmp(ida, idb, 45) == 0, "same seed → same node id");
    CHECK(destroy_nmos_node_server(&a), "destroy A");
    CHECK(destroy_nmos_node_server(&b), "destroy B");
}

static void test_asset_tags(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer server = {0};
    NvDsNmosAssetConfig asset = {0};
    const char *fns[] = {"Decoder"};
    unsigned port = 0;
    char resp[8192];
    const char *body;

    asset.manufacturer = "Acme";
    asset.product = "Widget Pro";
    asset.instance_id = "XYZ123-456789";
    asset.functions = fns;
    asset.num_functions = 1;
    cfg.asset_tags = &asset;
    CHECK(start_ephemeral(&cfg, &server, &port), "create with BCP-002-02");
    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/self", resp, sizeof resp) == 0,
          "GET self");
    CHECK(http_status(resp) == 200, "200");
    body = http_body(resp);
    CHECK(body && strstr(body, "Acme") != NULL, "manufacturer tag");
    CHECK(body && strstr(body, "Widget Pro") != NULL, "product tag");
    CHECK(body && strstr(body, "XYZ123-456789") != NULL, "instance-id tag");
    CHECK(body && strstr(body, "Decoder") != NULL, "function tag");
    CHECK(destroy_nmos_node_server(&server), "destroy");
}

static void test_receivers_senders_is04(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer server = {0};
    NvDsNmosReceiverConfig rx = {0};
    NvDsNmosSenderConfig tx = {0};
    unsigned port = 0;
    char resp[16384];
    const char *body;

    rx.sdp = k_recv_sdp;
    tx.sdp = k_send_sdp;
    cfg.receivers = &rx;
    cfg.num_receivers = 1;
    cfg.senders = &tx;
    cfg.num_senders = 1;
    CHECK(start_ephemeral(&cfg, &server, &port), "create with sender+receiver");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/receivers", resp, sizeof resp) == 0,
          "GET receivers");
    CHECK(http_status(resp) == 200, "receivers 200");
    body = http_body(resp);
    CHECK(body && body[0] == '[', "receivers array");
    CHECK(body && strstr(body, "source-0") != NULL, "receiver x-nvds-id");
    CHECK(body && strstr(body, "urn:x-nmos:format:video") != NULL, "receiver video format");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/senders", resp, sizeof resp) == 0,
          "GET senders");
    CHECK(http_status(resp) == 200, "senders 200");
    body = http_body(resp);
    CHECK(body && strstr(body, "sink-0") != NULL, "sender x-nvds-id");
    CHECK(body && strstr(body, "urn:x-nmos:transport:rtp") != NULL, "sender rtp transport");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/devices", resp, sizeof resp) == 0,
          "GET devices");
    CHECK(http_status(resp) == 200, "devices 200");
    body = http_body(resp);
    CHECK(body && strstr(body, "urn:x-nmos:device:") != NULL, "device type");

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/sources", resp, sizeof resp) == 0,
          "GET sources");
    CHECK(http_status(resp) == 200, "sources 200");
    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/flows", resp, sizeof resp) == 0,
          "GET flows");
    CHECK(http_status(resp) == 200, "flows 200");

    CHECK(destroy_nmos_node_server(&server), "destroy");
}

static void test_add_remove(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer server = {0};
    NvDsNmosReceiverConfig rx = {0};
    NvDsNmosSenderConfig tx = {0};
    unsigned port = 0;
    char resp[8192];
    const char *body;

    CHECK(start_ephemeral(&cfg, &server, &port), "create empty node");
    rx.sdp = k_recv_sdp;
    tx.sdp = k_send_sdp;
    CHECK(add_nmos_receiver_to_node_server(&server, &rx), "add receiver");
    CHECK(add_nmos_sender_to_node_server(&server, &tx), "add sender");
    CHECK(!add_nmos_receiver_to_node_server(&server, NULL), "add null receiver config");
    {
        NvDsNmosReceiverConfig bad = {0};
        CHECK(!add_nmos_receiver_to_node_server(&server, &bad), "add receiver without sdp");
    }

    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/receivers", resp, sizeof resp) == 0,
          "GET after add");
    body = http_body(resp);
    CHECK(body && strstr(body, "source-0") != NULL, "added receiver listed");
    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/senders", resp, sizeof resp) == 0,
          "GET senders after add");
    body = http_body(resp);
    CHECK(body && strstr(body, "sink-0") != NULL, "added sender listed");

    CHECK(remove_nmos_receiver_from_node_server(&server, "source-0"), "remove receiver");
    CHECK(remove_nmos_sender_from_node_server(&server, "sink-0"), "remove sender");
    CHECK(!remove_nmos_receiver_from_node_server(&server, "source-0"), "remove missing is false");
    CHECK(wait_get("127.0.0.1", port, "/x-nmos/node/v1.3/receivers", resp, sizeof resp) == 0,
          "GET after remove");
    body = http_body(resp);
    CHECK(body && strstr(body, "source-0") == NULL, "receiver gone");

    CHECK(destroy_nmos_node_server(&server), "destroy");
}

static int g_act_n;
static char g_act_id[64];
static int g_act_sdp_null;
static bool on_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    (void)server;
    g_act_n++;
    snprintf(g_act_id, sizeof g_act_id, "%s", id ? id : "");
    g_act_sdp_null = sdp == NULL;
    return true;
}

static void test_rtp_activate(void)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosNodeServer server = {0};
    NvDsNmosReceiverConfig rx = {0};
    unsigned port = 0;

    g_act_n = 0;
    g_act_id[0] = 0;
    cfg.rtp_connection_activated = on_activate;
    rx.sdp = k_recv_sdp;
    cfg.receivers = &rx;
    cfg.num_receivers = 1;
    CHECK(start_ephemeral(&cfg, &server, &port), "create with callback");
    CHECK(g_act_n == 0, "create does not activate");
    CHECK(nmos_connection_rtp_activate(&server, "source-0", k_recv_sdp), "activate");
    CHECK(g_act_n == 1, "callback once");
    CHECK(strcmp(g_act_id, "source-0") == 0, "callback id is x-nvds-id");
    CHECK(!g_act_sdp_null, "activate passes sdp");
    CHECK(nmos_connection_rtp_activate(&server, "source-0", NULL), "deactivate");
    CHECK(g_act_n == 2, "callback on deactivate");
    CHECK(g_act_sdp_null, "deactivate passes null sdp");
    CHECK(!nmos_connection_rtp_activate(&server, "no-such-id", k_recv_sdp), "unknown id");
    CHECK(destroy_nmos_node_server(&server), "destroy");
}

int main(void)
{
    test_log_levels();
    test_create_destroy_null();
    test_create_get_self_destroy();
    test_seed_repeatable_uuid();
    test_asset_tags();
    test_receivers_senders_is04();
    test_add_remove();
    test_rtp_activate();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsnmos: ok\n");
    return 0;
}
