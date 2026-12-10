#define _GNU_SOURCE
/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * G8–G11, against the frozen includes/nvdsnmos.h (no registry
 * address on NvDsNmosNodeConfig):
 *
 *   G8  DNS-SD browse finds this process's _nmos-register._tcp advertisement,
 *       then the node POSTs Registration API resources and heartbeats.
 *   G9  The node advertises _nmos-node._tcp and _nmos-connection._tcp.
 *   G10 PUT /receivers/{id}/target fetches manifest_href and activates.
 *   G11 GET /x-nmos/system/v1.0/global is consumed (heartbeat_interval) and
 *       receiver caps carry BCP-004-01 constraint_sets from the SDP.
 *
 * The fake registry and System API are one loopback HTTP server. Avahi
 * publishes them; the node is not told the port.
 */
#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-client/publish.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/strlst.h>

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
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

static const char *k_recv_sdp = "v=0\n"
                                "o=- 0 0 IN IP4 127.0.0.1\n"
                                "s=ST2110-20 receiver\n"
                                "t=0 0\n"
                                "a=x-nvds-id:source-0\n"
                                "m=video 50008 RTP/AVP 96\n"
                                "c=IN IP4 127.0.0.1\n"
                                "a=rtpmap:96 raw/90000\n"
                                "a=fmtp:96 sampling=YCbCr-4:2:2; width=1920; height=1080; "
                                "exactframerate=25; depth=10; colorimetry=BT709; TCS=SDR; "
                                "PM=2110GPM; TP=2110TPN\n";

static const char *k_manifest = "v=0\r\n"
                                "o=- 1 1 IN IP4 198.51.100.7\r\n"
                                "s=fetched-sender\r\n"
                                "t=0 0\r\n"
                                "m=video 5004 RTP/AVP 96\r\n"
                                "c=IN IP4 239.1.2.3\r\n"
                                "a=rtpmap:96 raw/90000\r\n"
                                "a=source-filter: incl IN IP4 239.1.2.3 198.51.100.7\r\n";

static char g_act_id[80];
static char g_act_sdp[8192];
static int g_act_n;
static int g_act_null;

static bool on_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    (void)server;
    g_act_n++;
    snprintf(g_act_id, sizeof g_act_id, "%s", id ? id : "");
    if (sdp) {
        snprintf(g_act_sdp, sizeof g_act_sdp, "%s", sdp);
        g_act_null = 0;
    }
    else {
        g_act_sdp[0] = 0;
        g_act_null = 1;
    }
    return true;
}

/* ------------------------------------------------------- fake registry HTTP --- */

static int g_listen = -1;
static unsigned g_reg_port;
static pthread_t g_http_th;
static int g_http_stop;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_post_node, g_post_device, g_post_receiver, g_post_other;
static int g_heartbeats, g_system_gets, g_manifest_gets;
static char g_reg_body[65536];

static void note_post(const char *body)
{
    const char *t = strstr(body, "\"type\"");
    pthread_mutex_lock(&g_mu);
    if (g_reg_body[0] == 0)
        snprintf(g_reg_body, sizeof g_reg_body, "%s", body);
    if (t && strstr(t, "\"node\""))
        g_post_node++;
    else if (t && strstr(t, "\"device\""))
        g_post_device++;
    else if (t && strstr(t, "\"receiver\""))
        g_post_receiver++;
    else
        g_post_other++;
    pthread_mutex_unlock(&g_mu);
}

static void http_send(int fd, int code, const char *ctype, const char *body)
{
    char hdr[256];
    size_t n = body ? strlen(body) : 0;
    int h = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     code, ctype, n);
    if (h > 0)
        send(fd, hdr, (size_t)h, MSG_NOSIGNAL);
    if (n)
        send(fd, body, n, MSG_NOSIGNAL);
}

static void handle_client(int fd)
{
    char buf[70000];
    size_t have = 0;
    char *end, *cl, *body;
    long len = 0;

    while (have + 1 < sizeof buf) {
        ssize_t n = recv(fd, buf + have, sizeof buf - 1 - have, 0);
        if (n <= 0)
            break;
        have += (size_t)n;
        buf[have] = 0;
        if (strstr(buf, "\r\n\r\n"))
            break;
    }
    buf[have] = 0;
    end = strstr(buf, "\r\n\r\n");
    if (!end) {
        close(fd);
        return;
    }
    body = end + 4;
    cl = strcasestr(buf, "\r\nContent-Length:");
    if (cl)
        len = strtol(cl + 17, NULL, 10);
    if (len < 0)
        len = 0;
    if (len > 60000)
        len = 60000;
    while ((long)(have - (size_t)(body - buf)) < len && have + 1 < sizeof buf) {
        ssize_t n = recv(fd, buf + have, sizeof buf - 1 - have, 0);
        if (n <= 0)
            break;
        have += (size_t)n;
        buf[have] = 0;
    }
    body[len] = 0;

    if (!strncmp(buf, "POST /x-nmos/registration/", 26) && strstr(buf, "/resource ")) {
        note_post(body);
        http_send(fd, 201, "application/json", body);
    }
    else if (!strncmp(buf, "POST /x-nmos/registration/", 26) && strstr(buf, "/health/nodes/")) {
        pthread_mutex_lock(&g_mu);
        g_heartbeats++;
        pthread_mutex_unlock(&g_mu);
        http_send(fd, 200, "application/json", "{}");
    }
    else if (!strncmp(buf, "GET /x-nmos/system/v1.0/global", 30)) {
        pthread_mutex_lock(&g_mu);
        g_system_gets++;
        pthread_mutex_unlock(&g_mu);
        http_send(fd, 200, "application/json",
                  "{\"id\":\"11111111-1111-4111-8111-111111111111\","
                  "\"version\":\"1:0\",\"label\":\"lab\",\"description\":\"lab\",\"tags\":{},"
                  "\"is04\":{\"heartbeat_interval\":1},"
                  "\"ptp\":{\"announce_receipt_timeout\":2,\"domain_number\":57},"
                  "\"syslogv2\":{\"hostname\":null,\"port\":null}}");
    }
    else if (!strncmp(buf, "GET /manifest.sdp", 17)) {
        pthread_mutex_lock(&g_mu);
        g_manifest_gets++;
        pthread_mutex_unlock(&g_mu);
        http_send(fd, 200, "application/sdp", k_manifest);
    }
    else
        http_send(fd, 404, "text/plain", "no");
    close(fd);
}

static void *http_thread(void *arg)
{
    (void)arg;
    while (!g_http_stop) {
        struct pollfd pfd = {.fd = g_listen, .events = POLLIN, .revents = 0};
        int cfd;
        if (poll(&pfd, 1, 100) <= 0)
            continue;
        cfd = accept(g_listen, NULL, NULL);
        if (cfd >= 0)
            handle_client(cfd);
    }
    return NULL;
}

static int start_registry(void)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1;
    struct timeval tv;

    g_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen < 0)
        return 0;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;
    if (bind(g_listen, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(g_listen, 16) < 0)
        return 0;
    if (getsockname(g_listen, (struct sockaddr *)&addr, &alen) != 0)
        return 0;
    g_reg_port = ntohs(addr.sin_port);
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(g_listen, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (pthread_create(&g_http_th, NULL, http_thread, NULL) != 0)
        return 0;
    return 1;
}

/* ----------------------------------------------------------------- Avahi --- */

static AvahiSimplePoll *g_poll;
static AvahiClient *g_client;
static AvahiEntryGroup *g_group;
static int g_established;
static int g_saw_node;
static int g_saw_conn;
static unsigned g_node_port;
static pthread_t g_avahi_th;
static int g_avahi_stop;
static int g_avahi_started;

static void group_cb(AvahiEntryGroup *g, AvahiEntryGroupState state, void *userdata)
{
    (void)g;
    (void)userdata;
    if (state == AVAHI_ENTRY_GROUP_ESTABLISHED)
        g_established = 1;
    else if (state == AVAHI_ENTRY_GROUP_FAILURE)
        g_established = -1;
}

static void resolve_cb(AvahiServiceResolver *r, AvahiIfIndex interface, AvahiProtocol protocol,
                       AvahiResolverEvent event, const char *name, const char *type,
                       const char *domain, const char *host_name, const AvahiAddress *address,
                       uint16_t port, AvahiStringList *txt, AvahiLookupResultFlags flags,
                       void *userdata)
{
    (void)interface;
    (void)protocol;
    (void)name;
    (void)domain;
    (void)host_name;
    (void)address;
    (void)txt;
    (void)flags;
    (void)userdata;
    if (event == AVAHI_RESOLVER_FOUND && port == g_node_port && type) {
        if (strcmp(type, "_nmos-node._tcp") == 0)
            g_saw_node = 1;
        else if (strcmp(type, "_nmos-connection._tcp") == 0)
            g_saw_conn = 1;
    }
    avahi_service_resolver_free(r);
}

static void browse_cb(AvahiServiceBrowser *b, AvahiIfIndex interface, AvahiProtocol protocol,
                      AvahiBrowserEvent event, const char *name, const char *type,
                      const char *domain, AvahiLookupResultFlags flags, void *userdata)
{
    AvahiClient *c = userdata;
    (void)b;
    (void)flags;
    if (event != AVAHI_BROWSER_NEW)
        return;
    if (!avahi_service_resolver_new(c, interface, protocol, name, type, domain, AVAHI_PROTO_INET,
                                    0, resolve_cb, NULL))
        fprintf(stderr, "resolver: %s\n", avahi_strerror(avahi_client_errno(c)));
}

static void client_cb(AvahiClient *c, AvahiClientState state, void *userdata)
{
    char svc[64];
    AvahiStringList *reg = NULL, *sys = NULL;
    int err;
    (void)userdata;
    if (state != AVAHI_CLIENT_S_RUNNING)
        return;
    if (!g_group)
        g_group = avahi_entry_group_new(c, group_cb, NULL);
    if (!g_group || !avahi_entry_group_is_empty(g_group))
        return;
    snprintf(svc, sizeof svc, "ms384-%d", (int)getpid());
    reg = avahi_string_list_add_pair(reg, "pri", "0");
    reg = avahi_string_list_add_pair(reg, "api_auth", "false");
    reg = avahi_string_list_add_pair(reg, "api_ver", "v1.3");
    reg = avahi_string_list_add_pair(reg, "api_proto", "http");
    sys = avahi_string_list_add_pair(sys, "pri", "0");
    sys = avahi_string_list_add_pair(sys, "api_auth", "false");
    sys = avahi_string_list_add_pair(sys, "api_ver", "v1.0");
    sys = avahi_string_list_add_pair(sys, "api_proto", "http");
    err = avahi_entry_group_add_service_strlst(g_group, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, 0, svc,
                                              "_nmos-register._tcp", NULL, NULL,
                                              (uint16_t)g_reg_port, reg);
    if (!err)
        err = avahi_entry_group_add_service_strlst(g_group, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, 0,
                                                  svc, "_nmos-system._tcp", NULL, NULL,
                                                  (uint16_t)g_reg_port, sys);
    avahi_string_list_free(reg);
    avahi_string_list_free(sys);
    if (err || avahi_entry_group_commit(g_group) < 0) {
        fprintf(stderr, "publish: %s\n", avahi_strerror(err ? err : avahi_client_errno(c)));
        g_established = -1;
    }
}

static void *avahi_thread(void *arg)
{
    (void)arg;
    while (!g_avahi_stop && g_poll)
        avahi_simple_poll_iterate(g_poll, 200);
    return NULL;
}

static int start_avahi(void)
{
    int err = 0;
    g_poll = avahi_simple_poll_new();
    if (!g_poll)
        return 0;
    g_client = avahi_client_new(avahi_simple_poll_get(g_poll), AVAHI_CLIENT_NO_FAIL, client_cb,
                                NULL, &err);
    if (!g_client) {
        fprintf(stderr, "avahi client: %s\n", avahi_strerror(err));
        return 0;
    }
    if (!avahi_service_browser_new(g_client, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, "_nmos-node._tcp",
                                   NULL, 0, browse_cb, g_client))
        return 0;
    if (!avahi_service_browser_new(g_client, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET,
                                   "_nmos-connection._tcp", NULL, 0, browse_cb, g_client))
        return 0;
    if (pthread_create(&g_avahi_th, NULL, avahi_thread, NULL) != 0)
        return 0;
    g_avahi_started = 1;
    return 1;
}

static void stop_avahi(void)
{
    g_avahi_stop = 1;
    if (g_poll)
        avahi_simple_poll_quit(g_poll);
    if (g_avahi_started)
        pthread_join(g_avahi_th, NULL);
    if (g_client)
        avahi_client_free(g_client);
    if (g_poll)
        avahi_simple_poll_free(g_poll);
    g_client = NULL;
    g_poll = NULL;
    g_group = NULL;
}

/* ----------------------------------------------------------------- node --- */

static int wait_ms(int ms, int (*pred)(void))
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    for (;;) {
        struct timespec now;
        long elapsed;
        if (pred())
            return 1;
        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed = (long)(now.tv_sec - ts.tv_sec) * 1000 + (now.tv_nsec - ts.tv_nsec) / 1000000;
        if (elapsed >= ms)
            return 0;
        usleep(20000);
    }
}

static int posts_ready(void)
{
    int ok;
    pthread_mutex_lock(&g_mu);
    ok = g_post_node > 0 && g_post_device > 0 && g_post_receiver > 0 && g_system_gets > 0;
    pthread_mutex_unlock(&g_mu);
    return ok;
}

static int hb_at_least_1(void)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = g_heartbeats;
    pthread_mutex_unlock(&g_mu);
    return n >= 1;
}

static int hb_at_least_2(void)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = g_heartbeats;
    pthread_mutex_unlock(&g_mu);
    return n >= 2;
}

static int ads_ready(void)
{
    return g_saw_node && g_saw_conn;
}

static int http_exchange(unsigned port, const char *req, char *resp, size_t resp_sz)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv;
    ssize_t n, off = 0;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    if (send(fd, req, strlen(req), MSG_NOSIGNAL) <= 0) {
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

static const char *json_body(const char *resp)
{
    const char *p = strstr(resp, "\r\n\r\n");
    return p ? p + 4 : NULL;
}

static int pick_receiver_id(const char *body, char *out, size_t n)
{
    const char *id, *q1, *q2;
    size_t len;
    if (!body)
        return 0;
    id = strstr(body, "\"id\"");
    if (!id)
        return 0;
    q1 = strchr(id, ':');
    if (!q1)
        return 0;
    q1 = strchr(q1, '"');
    if (!q1)
        return 0;
    q1++;
    q2 = strchr(q1, '"');
    if (!q2)
        return 0;
    len = (size_t)(q2 - q1);
    if (len == 0 || len + 1 > n)
        return 0;
    memcpy(out, q1, len);
    out[len] = 0;
    return 1;
}

int main(void)
{
    NvDsNmosNodeServer server;
    NvDsNmosReceiverConfig recv;
    NvDsNmosNodeConfig cfg;
    const char *hosts[] = {"127.0.0.1"};
    char resp[16384], id[40], req[1024];
    const char *body;
    int i;

    memset(&server, 0, sizeof server);
    memset(&cfg, 0, sizeof cfg);
    memset(&recv, 0, sizeof recv);
    CHECK(start_registry(), "registry socket");
    CHECK(g_reg_port != 0, "registry port");
    CHECK(start_avahi(), "avahi client");
    for (i = 0; i < 50 && g_established == 0; i++)
        usleep(20000);
    CHECK(g_established == 1, "DNS-SD registry and system advertisements established");

    recv.sdp = k_recv_sdp;
    cfg.host_name = "nmos-node.local";
    cfg.host_addresses = hosts;
    cfg.num_host_addresses = 1;
    cfg.http_port = 0;
    cfg.seed = "384-discovery";
    cfg.receivers = &recv;
    cfg.num_receivers = 1;
    cfg.rtp_connection_activated = on_activate;
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in addr;
        socklen_t alen = sizeof addr;
        int on = 1;
        memset(&addr, 0, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        addr.sin_port = 0;
        CHECK(bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0, "pick node port");
        CHECK(getsockname(fd, (struct sockaddr *)&addr, &alen) == 0, "node port name");
        g_node_port = ntohs(addr.sin_port);
        close(fd);
    }
    cfg.http_port = g_node_port;
    CHECK(create_nmos_node_server(&cfg, &server), "create node");

    CHECK(wait_ms(8000, posts_ready), "registry saw node, device, receiver and the System API GET");
    CHECK(wait_ms(8000, hb_at_least_1), "immediate registration heartbeat");
    CHECK(wait_ms(3500, hb_at_least_2), "IS-09 heartbeat_interval 1s produces a second heartbeat");
    CHECK(wait_ms(5000, ads_ready), "node and connection DNS-SD advertisements");

    CHECK(http_exchange(g_node_port, "GET /x-nmos/node/v1.3/receivers HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                    "Connection: close\r\n\r\n",
                        resp, sizeof resp) == 0,
          "GET receivers");
    body = json_body(resp);
    CHECK(body && strstr(body, "\"constraint_sets\""), "receiver caps include constraint_sets");
    CHECK(body && strstr(body, "urn:x-nmos:cap:format:frame_width"), "constraint names frame_width");
    CHECK(body && strstr(body, "1920"), "constraint_sets carry the SDP width");
    CHECK(body && strstr(body, "YCbCr-4:2:2"), "constraint_sets carry color_sampling");
    CHECK(pick_receiver_id(body, id, sizeof id), "receiver id");

    {
        char put_body[512];
        int blen = snprintf(put_body, sizeof put_body,
                            "{\"id\":\"2683ad14-642f-459d-a169-ef91c76cec6b\",\"type\":\"sender\","
                            "\"manifest_href\":\"http://127.0.0.1:%u/manifest.sdp\"}",
                            g_reg_port);
        snprintf(req, sizeof req,
                 "PUT /x-nmos/node/v1.3/receivers/%s/target HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                 "Content-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n"
                 "%s",
                 id, blen, put_body);
    }
    CHECK(http_exchange(g_node_port, req, resp, sizeof resp) == 0, "PUT target connects");
    CHECK(strstr(resp, " 202 ") != NULL, "PUT target 202 Accepted (IS-04 Node API RAML)");
    CHECK(g_manifest_gets >= 1, "PUT target fetched manifest_href");
    CHECK(g_act_n >= 1 && strcmp(g_act_id, "source-0") == 0, "activation id is x-nvds-id");
    CHECK(strstr(g_act_sdp, "fetched-sender") != NULL, "activation SDP is the fetched manifest");
    CHECK(strstr(g_act_sdp, "239.1.2.3") != NULL, "activation SDP keeps the sender destination");

    CHECK(destroy_nmos_node_server(&server), "destroy");
    g_http_stop = 1;
    shutdown(g_listen, SHUT_RDWR);
    pthread_join(g_http_th, NULL);
    close(g_listen);
    stop_avahi();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        fprintf(stderr, "posts node=%d device=%d receiver=%d other=%d hb=%d sys=%d manifest=%d\n",
                g_post_node, g_post_device, g_post_receiver, g_post_other, g_heartbeats,
                g_system_gets, g_manifest_gets);
        return 1;
    }
    printf("ok\n");
    return 0;
}
