/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * mDNS DNS-SD of libnvdsnmos through the Avahi client API, against a stand-in
 * Avahi daemon: this executable defines the avahi-client entry points the
 * library calls (simple poll, client, entry group, service browser and
 * resolver), so the test decides what the "network" advertises and sees what
 * the node publishes. String lists, addresses, alternative names and error
 * strings are the real libavahi-common. Derived from:
 *
 *   AMWA IS-04 v1.3 "Discovery": a Node advertises _nmos-node._tcp with TXT
 *     api_proto, api_ver and api_auth; it browses _nmos-register._tcp (and the
 *     pre-v1.3 _nmos-registration._tcp); it uses only a Registration API whose
 *     api_proto matches its own ("http"), whose api_ver lists the version it
 *     speaks ("v1.3"), and that does not require authorization (api_auth);
 *     among usable registries it prefers the highest priority, i.e. the
 *     lowest "pri" value.
 *   AMWA IS-04 v1.3 "Discovery: Registered Operation": if the chosen
 *     Registration API does not respond correctly, another one SHOULD be
 *     selected from the discovered list (by priority); "Behaviour:
 *     Registration", 5xx: the first interaction with the new Registration
 *     API SHOULD be a heartbeat, and a 200 means no re-registration.
 *   AMWA IS-05 v1.1: the Connection API is advertised as _nmos-connection._tcp
 *     with api_ver v1.1.
 *   AMWA IS-09 v1.0: the System API is _nmos-system._tcp, api_ver v1.0.
 *   RFC 6763 4.1.1: an instance name is at most 63 octets; RFC 6762 9: on a
 *     name conflict the service is renamed and published again.
 *   Avahi client API: callbacks run inside avahi_simple_poll_iterate; a
 *     resolver is freed by its owner; avahi_client_free releases the client.
 *   includes/nvdsnmos.h: log levels (WARNING: "minor problems that could be
 *     recovered automatically by the library").
 *
 * Registries are loopback HTTP servers; unicast DNS-SD finds nothing.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-client/publish.h>
#include <avahi-common/address.h>
#include <avahi-common/alternative.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/strlst.h>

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

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------ loopback registries --- */

struct Registry {
    int fd;
    unsigned port;
    pthread_t th;
    int posts, node_posts, hbs, sys_gets;
    int fail;      /* answer Registration API requests with 500 */
    char seq[256]; /* 'P' resource POST, 'H' heartbeat, 'D' DELETE, in arrival order */
};

static void seq_add(struct Registry *r, char c)
{
    size_t n = strlen(r->seq);
    if (n + 1 < sizeof r->seq) {
        r->seq[n] = c;
        r->seq[n + 1] = 0;
    }
}

static struct Registry g_a, g_b, g_trap;

static void reply(int fd, int code, const char *body)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d X\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     code, strlen(body));
    send(fd, hdr, (size_t)n, MSG_NOSIGNAL);
    send(fd, body, strlen(body), MSG_NOSIGNAL);
}

static void serve_one(struct Registry *r, int fd)
{
    char req[65536], method[16] = "", path[512] = "";
    size_t have = 0;
    long clen = 0;
    char *hdr_end = NULL, *cl;

    while (have + 1 < sizeof req) {
        ssize_t n = recv(fd, req + have, sizeof req - 1 - have, 0);
        if (n <= 0)
            break;
        have += (size_t)n;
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
        reply(fd, 400, "{}");
        return;
    }
    pthread_mutex_lock(&g_mu);
    if (r->fail && !strncmp(path, REG, strlen(REG))) {
        seq_add(r, method[0] == 'D' ? 'D' : strstr(path, "/health/") ? 'H' : 'P');
        pthread_mutex_unlock(&g_mu);
        reply(fd, 500, "{\"code\":500}");
        return;
    }
    if (!strcmp(method, "DELETE") && !strncmp(path, REG "/resource/", strlen(REG) + 10)) {
        seq_add(r, 'D');
        pthread_mutex_unlock(&g_mu);
        reply(fd, 204, "");
        return;
    }
    if (!strcmp(method, "POST") && !strcmp(path, REG "/resource")) {
        seq_add(r, 'P');
        r->posts++;
        if (strstr(hdr_end + 4, "\"type\":\"node\""))
            r->node_posts++;
        pthread_mutex_unlock(&g_mu);
        reply(fd, 201, "{}");
        return;
    }
    if (!strcmp(method, "POST") && !strncmp(path, REG "/health/nodes/", strlen(REG) + 14)) {
        seq_add(r, 'H');
        r->hbs++;
        pthread_mutex_unlock(&g_mu);
        reply(fd, 200, "{\"health\":\"1\"}");
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/x-nmos/system/v1.0/global")) {
        r->sys_gets++;
        pthread_mutex_unlock(&g_mu);
        reply(fd, 200, "{\"is04\":{\"heartbeat_interval\":1},\"ptp\":{\"domain_number\":0}}");
        return;
    }
    pthread_mutex_unlock(&g_mu);
    reply(fd, 404, "{}");
}

static void *registry_thread(void *arg)
{
    struct Registry *r = arg;
    for (;;) {
        int fd = accept(r->fd, NULL, NULL);
        struct timeval tv = {3, 0};
        if (fd < 0)
            break;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        serve_one(r, fd);
        close(fd);
    }
    return NULL;
}

static int registry_start(struct Registry *r)
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;

    memset(r, 0, sizeof *r);
    r->fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (r->fd < 0 || bind(r->fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(r->fd, 16) < 0 ||
        getsockname(r->fd, (struct sockaddr *)&a, &alen) < 0)
        return 0;
    r->port = ntohs(a.sin_port);
    return pthread_create(&r->th, NULL, registry_thread, r) == 0;
}

static void registry_stop(struct Registry *r)
{
    shutdown(r->fd, SHUT_RDWR);
    pthread_join(r->th, NULL);
    close(r->fd);
}

static int count_of(const int *field)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = *field;
    pthread_mutex_unlock(&g_mu);
    return n;
}

static int wait_count(const int *field, int at_least, int ms)
{
    long end = now_ms() + ms;
    while (count_of(field) < at_least && now_ms() < end)
        usleep(20 * 1000);
    return count_of(field) >= at_least;
}

/* No unicast DNS-SD answers: discovery is mDNS only here. */
int res_search(const char *dname, int klass, int type, unsigned char *answer, int anslen)
{
    (void)dname;
    (void)klass;
    (void)type;
    (void)answer;
    (void)anslen;
    return -1;
}

int res_query(const char *dname, int klass, int type, unsigned char *answer, int anslen)
{
    return res_search(dname, klass, type, answer, anslen);
}

/* ------------------------------------------------- stand-in Avahi daemon --- */

/* What a resolution of a browsed instance returns. */
struct Answer {
    const char *name;
    AvahiResolverEvent event;
    AvahiProtocol aproto;
    const struct Registry *reg; /* port source; NULL with port 0 */
    const char *txt[4];         /* "key=value" or a bare "key" */
};

struct Pending {
    AvahiServiceResolver *r;
    char name[64];
    char type[64];
};

struct AvahiSimplePoll {
    int dummy;
};
struct AvahiClient {
    AvahiClientCallback cb;
    void *userdata;
};
struct AvahiEntryGroup {
    AvahiEntryGroupCallback cb;
    void *userdata;
    int entries;
    int committed;
};
struct AvahiServiceBrowser {
    AvahiServiceBrowserCallback cb;
    void *userdata;
    char type[64];
};
struct AvahiServiceResolver {
    AvahiServiceResolverCallback cb;
    void *userdata;
};

enum { A_CLIENT_STATE = 1, A_GROUP_STATE, A_BROWSE };
struct Action {
    int kind;
    int state;
    const char *type;
    const char *name;
};

#define MAX_ACTIONS 64
#define MAX_PUBLISHED 32
static struct Action g_actions[MAX_ACTIONS];
static int g_action_head, g_action_tail;
static struct Pending g_pending[32];
static int g_pending_n;
static const struct Answer *g_answers;
static size_t g_num_answers;

static AvahiSimplePoll g_poll;
static AvahiClient g_client;
static AvahiEntryGroup g_group;
static AvahiServiceBrowser g_browsers[8];
static int g_browsers_n;
static int g_poll_new_fail, g_client_new_fail, g_resolver_new_fail_for_noresolve;
static int g_client_news, g_client_frees, g_poll_frees, g_resolver_news, g_resolver_frees;
static int g_commits, g_add_errs[4], g_add_errs_n;
static char g_published[MAX_PUBLISHED][160]; /* "<name>|<type>|<port>|<txt...>" */
static int g_published_n;

AvahiSimplePoll *avahi_simple_poll_new(void)
{
    return g_poll_new_fail ? NULL : &g_poll;
}

const AvahiPoll *avahi_simple_poll_get(AvahiSimplePoll *s)
{
    (void)s;
    return (const AvahiPoll *)&g_poll;
}

void avahi_simple_poll_free(AvahiSimplePoll *s)
{
    (void)s;
    pthread_mutex_lock(&g_mu);
    g_poll_frees++;
    pthread_mutex_unlock(&g_mu);
}

AvahiClient *avahi_client_new(const AvahiPoll *poll_api, AvahiClientFlags flags,
                              AvahiClientCallback callback, void *userdata, int *error)
{
    (void)poll_api;
    (void)flags;
    pthread_mutex_lock(&g_mu);
    g_client_news++;
    pthread_mutex_unlock(&g_mu);
    if (g_client_new_fail) {
        if (error)
            *error = AVAHI_ERR_NO_DAEMON;
        return NULL;
    }
    g_client.cb = callback;
    g_client.userdata = userdata;
    return &g_client;
}

void avahi_client_free(AvahiClient *client)
{
    (void)client;
    pthread_mutex_lock(&g_mu);
    g_client_frees++;
    pthread_mutex_unlock(&g_mu);
}

AvahiEntryGroup *avahi_entry_group_new(AvahiClient *c, AvahiEntryGroupCallback callback,
                                       void *userdata)
{
    (void)c;
    g_group.cb = callback;
    g_group.userdata = userdata;
    g_group.entries = 0;
    return &g_group;
}

int avahi_entry_group_is_empty(AvahiEntryGroup *g)
{
    return g->entries == 0;
}

int avahi_entry_group_add_service_strlst(AvahiEntryGroup *group, AvahiIfIndex interface,
                                         AvahiProtocol protocol, AvahiPublishFlags flags,
                                         const char *name, const char *type, const char *domain,
                                         const char *host, uint16_t port, AvahiStringList *txt)
{
    char *t;
    int err = 0;

    (void)interface;
    (void)protocol;
    (void)flags;
    (void)domain;
    (void)host;
    pthread_mutex_lock(&g_mu);
    if (g_add_errs_n > 0) {
        err = g_add_errs[0];
        memmove(g_add_errs, g_add_errs + 1, sizeof g_add_errs - sizeof g_add_errs[0]);
        g_add_errs_n--;
    }
    if (!err && g_published_n < MAX_PUBLISHED) {
        t = avahi_string_list_to_string(txt);
        snprintf(g_published[g_published_n++], sizeof g_published[0], "%s|%s|%u|%s", name, type,
                 (unsigned)port, t ? t : "");
        avahi_free(t);
        group->entries++;
    }
    pthread_mutex_unlock(&g_mu);
    return err;
}

int avahi_entry_group_commit(AvahiEntryGroup *g)
{
    pthread_mutex_lock(&g_mu);
    g->committed = 1;
    g_commits++;
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int avahi_entry_group_reset(AvahiEntryGroup *g)
{
    g->entries = 0;
    g->committed = 0;
    return 0;
}

AvahiServiceBrowser *avahi_service_browser_new(AvahiClient *client, AvahiIfIndex interface,
                                               AvahiProtocol protocol, const char *type,
                                               const char *domain, AvahiLookupFlags flags,
                                               AvahiServiceBrowserCallback callback, void *userdata)
{
    AvahiServiceBrowser *b;

    (void)client;
    (void)interface;
    (void)protocol;
    (void)domain;
    (void)flags;
    if (g_browsers_n >= 8)
        return NULL;
    b = &g_browsers[g_browsers_n++];
    b->cb = callback;
    b->userdata = userdata;
    snprintf(b->type, sizeof b->type, "%s", type);
    return b;
}

AvahiServiceResolver *avahi_service_resolver_new(AvahiClient *client, AvahiIfIndex interface,
                                                 AvahiProtocol protocol, const char *name,
                                                 const char *type, const char *domain,
                                                 AvahiProtocol aprotocol, AvahiLookupFlags flags,
                                                 AvahiServiceResolverCallback callback,
                                                 void *userdata)
{
    AvahiServiceResolver *r;

    (void)client;
    (void)interface;
    (void)protocol;
    (void)domain;
    (void)aprotocol;
    (void)flags;
    if (g_resolver_new_fail_for_noresolve && !strcmp(name, "reg-noresolve"))
        return NULL;
    r = calloc(1, sizeof *r);
    r->cb = callback;
    r->userdata = userdata;
    pthread_mutex_lock(&g_mu);
    g_resolver_news++;
    g_pending[g_pending_n].r = r;
    snprintf(g_pending[g_pending_n].name, sizeof g_pending[0].name, "%s", name);
    snprintf(g_pending[g_pending_n].type, sizeof g_pending[0].type, "%s", type);
    g_pending_n++;
    pthread_mutex_unlock(&g_mu);
    return r;
}

int avahi_service_resolver_free(AvahiServiceResolver *r)
{
    pthread_mutex_lock(&g_mu);
    g_resolver_frees++;
    pthread_mutex_unlock(&g_mu);
    free(r);
    return 0;
}

/* Delivers one resolution as the daemon would. */
static void resolve(const struct Pending *p)
{
    const struct Answer *ans = NULL;
    AvahiStringList *txt = NULL;
    AvahiAddress addr;
    size_t i;

    for (i = 0; i < g_num_answers; i++)
        if (!strcmp(g_answers[i].name, p->name))
            ans = &g_answers[i];
    memset(&addr, 0, sizeof addr);
    if (!ans) {
        p->r->cb(p->r, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, AVAHI_RESOLVER_FAILURE, p->name, p->type,
                 "local", NULL, NULL, 0, NULL, 0, p->r->userdata);
        return;
    }
    addr.proto = ans->aproto;
    if (ans->aproto == AVAHI_PROTO_INET)
        addr.data.ipv4.address = htonl(INADDR_LOOPBACK);
    else
        addr.data.ipv6.address[15] = 1;
    for (i = 0; i < 4 && ans->txt[i]; i++)
        txt = avahi_string_list_add(txt, ans->txt[i]);
    p->r->cb(p->r, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, ans->event, p->name, p->type, "local",
             "registry.local", &addr, (uint16_t)(ans->reg ? ans->reg->port : 0), txt, 0,
             p->r->userdata);
    avahi_string_list_free(txt);
}

/* One main-loop turn: pending resolutions, then one scripted event. */
int avahi_simple_poll_iterate(AvahiSimplePoll *s, int sleep_time)
{
    struct Pending todo[32];
    struct Action act;
    int n, i, have = 0;

    (void)s;
    usleep((useconds_t)(sleep_time > 20 ? 20 : sleep_time) * 1000);
    pthread_mutex_lock(&g_mu);
    n = g_pending_n;
    memcpy(todo, g_pending, sizeof todo[0] * (size_t)n);
    g_pending_n = 0;
    if (g_action_head < g_action_tail) {
        act = g_actions[g_action_head++];
        have = 1;
    }
    pthread_mutex_unlock(&g_mu);
    for (i = 0; i < n; i++)
        resolve(&todo[i]);
    if (!have)
        return 0;
    if (act.kind == A_CLIENT_STATE && g_client.cb)
        g_client.cb(&g_client, (AvahiClientState)act.state, g_client.userdata);
    else if (act.kind == A_GROUP_STATE && g_group.cb)
        g_group.cb(&g_group, (AvahiEntryGroupState)act.state, g_group.userdata);
    else if (act.kind == A_BROWSE) {
        for (i = 0; i < g_browsers_n; i++)
            if (!strcmp(g_browsers[i].type, act.type))
                g_browsers[i].cb(&g_browsers[i], AVAHI_IF_UNSPEC, AVAHI_PROTO_INET,
                                 (AvahiBrowserEvent)act.state, act.name, act.type, "local", 0,
                                 g_browsers[i].userdata);
    }
    return 0;
}

static void push(int kind, int state, const char *type, const char *name)
{
    pthread_mutex_lock(&g_mu);
    if (g_action_tail < MAX_ACTIONS) {
        g_actions[g_action_tail].kind = kind;
        g_actions[g_action_tail].state = state;
        g_actions[g_action_tail].type = type;
        g_actions[g_action_tail].name = name;
        g_action_tail++;
    }
    pthread_mutex_unlock(&g_mu);
}

static int wait_actions_done(int ms)
{
    long end = now_ms() + ms;
    int done = 0;
    while (now_ms() < end) {
        pthread_mutex_lock(&g_mu);
        done = g_action_head == g_action_tail && g_pending_n == 0;
        pthread_mutex_unlock(&g_mu);
        if (done)
            break;
        usleep(20 * 1000);
    }
    usleep(100 * 1000); /* the last turn's callbacks have returned */
    return done;
}

/* Published entries [from, to) whose type is `type`; the first name is copied out. */
static int published(int from, const char *type, char *name, size_t n, char *txt, size_t tn)
{
    int i, count = 0;

    pthread_mutex_lock(&g_mu);
    for (i = from; i < g_published_n; i++) {
        char copy[160], *t1, *t2, *t3;
        snprintf(copy, sizeof copy, "%s", g_published[i]);
        t1 = strchr(copy, '|');
        t2 = t1 ? strchr(t1 + 1, '|') : NULL;
        t3 = t2 ? strchr(t2 + 1, '|') : NULL;
        if (!t3)
            continue;
        *t1 = *t2 = *t3 = 0;
        if (strcmp(t1 + 1, type) != 0)
            continue;
        if (!count++) {
            if (name)
                snprintf(name, n, "%s", copy);
            if (txt)
                snprintf(txt, tn, "%s", t3 + 1);
        }
    }
    pthread_mutex_unlock(&g_mu);
    return count;
}

static int published_count(void)
{
    return count_of(&g_published_n);
}

/* ----------------------------------------------------------------- logging --- */

static int g_warnings;
static char g_last_warning[256];

static void on_log(NvDsNmosNodeServer *server, const char *categories, int level, const char *msg)
{
    (void)server;
    (void)categories;
    if (level < NVDSNMOS_LOG_WARNING)
        return;
    pthread_mutex_lock(&g_mu);
    g_warnings++;
    snprintf(g_last_warning, sizeof g_last_warning, "%s", msg ? msg : "");
    pthread_mutex_unlock(&g_mu);
}

/* ------------------------------------------------------------------- node --- */

static const char *k_loop = "127.0.0.1";
static const char *k_rx = "v=0\r\na=x-nvds-id:rx-0\r\nm=video 50000 RTP/AVP 96\r\n"
                          "c=IN IP4 239.1.1.1/64\r\n";
/* 80 characters: longer than an RFC 6763 instance name may be. */
static const char *k_long_host =
    "a-node-whose-host-name-is-much-longer-than-sixty-three-octets.studio.example.com";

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

static int start_node(NvDsNmosNodeServer *s, const char *seed)
{
    NvDsNmosNodeConfig cfg = {0};
    NvDsNmosReceiverConfig rx = {0};
    int i;

    rx.sdp = k_rx;
    cfg.host_name = k_long_host;
    cfg.host_addresses = &k_loop;
    cfg.num_host_addresses = 1;
    cfg.seed = seed;
    cfg.receivers = &rx;
    cfg.num_receivers = 1;
    cfg.log_callback = on_log;
    cfg.log_level = NVDSNMOS_LOG_WARNING;
    for (i = 0; i < 8; i++) {
        memset(s, 0, sizeof *s);
        cfg.http_port = pick_port();
        if (create_nmos_node_server(&cfg, s))
            return 1;
    }
    return 0;
}

static int wait_client_new(int at_least)
{
    return wait_count(&g_client_news, at_least, 5000);
}

/* ------------------------------------------------------------------ tests --- */

static NvDsNmosNodeServer g_node;

static void test_publish(void)
{
    char name1[160], name2[160], name3[160], txt[160]; /* as large as a published entry */
    int from, warnings;

    CHECK(start_node(&g_node, "avahi-main"), "create node");
    CHECK(wait_client_new(1), "the node creates an Avahi client");

    /* Not running yet: nothing is published, nothing browsed. */
    push(A_CLIENT_STATE, AVAHI_CLIENT_S_REGISTERING, NULL, NULL);
    CHECK(wait_actions_done(3000), "registering state delivered");
    CHECK(published_count() == 0 && g_browsers_n == 0, "client not running → no publishing");

    /* The first name collides while it is added: renamed and published again. */
    pthread_mutex_lock(&g_mu);
    g_add_errs[0] = AVAHI_ERR_COLLISION;
    g_add_errs_n = 1;
    pthread_mutex_unlock(&g_mu);
    push(A_CLIENT_STATE, AVAHI_CLIENT_S_RUNNING, NULL, NULL);
    CHECK(wait_actions_done(3000), "running state delivered");
    CHECK(published(0, "_nmos-node._tcp", name1, sizeof name1, txt, sizeof txt) == 1,
          "_nmos-node._tcp published once");
    CHECK(strlen(name1) > 0 && strlen(name1) <= 63, "instance name is 1..63 octets (RFC 6763)");
    CHECK(strstr(txt, "\"api_proto=http\"") && strstr(txt, "\"api_ver=v1.3\"") &&
              strstr(txt, "\"api_auth=false\""),
          "node TXT: api_proto=http, api_ver=v1.3, api_auth=false");
    CHECK(published(0, "_nmos-connection._tcp", NULL, 0, txt, sizeof txt) == 1 &&
              strstr(txt, "\"api_ver=v1.1\""),
          "_nmos-connection._tcp published with api_ver=v1.1");
    CHECK(count_of(&g_commits) == 1, "entry group committed");
    CHECK(g_browsers_n == 3, "registration (both names) and system services browsed");

    /* A conflict reported for the committed group: renamed and published again. */
    from = published_count();
    push(A_GROUP_STATE, AVAHI_ENTRY_GROUP_COLLISION, NULL, NULL);
    CHECK(wait_actions_done(3000), "collision delivered");
    CHECK(published(from, "_nmos-node._tcp", name2, sizeof name2, NULL, 0) == 1,
          "after a collision the node service is published again");
    CHECK(strcmp(name1, name2) != 0 && strlen(name2) <= 63, "under another name");

    /* The daemon restarts: the group is still published, the browsers still exist. */
    from = published_count();
    push(A_CLIENT_STATE, AVAHI_CLIENT_S_RUNNING, NULL, NULL);
    CHECK(wait_actions_done(3000), "running again");
    CHECK(published_count() == from && g_browsers_n == 3,
          "running again with a published group → nothing duplicated");

    /* Publishing that fails for another reason is a warning; the next attempt succeeds. */
    avahi_entry_group_reset(&g_group);
    pthread_mutex_lock(&g_mu);
    g_add_errs[0] = AVAHI_ERR_INVALID_SERVICE_NAME;
    g_add_errs_n = 1;
    warnings = g_warnings;
    pthread_mutex_unlock(&g_mu);
    from = published_count();
    push(A_CLIENT_STATE, AVAHI_CLIENT_S_RUNNING, NULL, NULL);
    CHECK(wait_actions_done(3000), "running with a failing publish");
    CHECK(count_of(&g_warnings) > warnings, "failed publish → a warning");
    push(A_CLIENT_STATE, AVAHI_CLIENT_S_RUNNING, NULL, NULL);
    CHECK(wait_actions_done(3000), "running again");
    CHECK(published(from, "_nmos-node._tcp", name3, sizeof name3, NULL, 0) >= 1,
          "published on the next attempt");
}

static void test_registry_selection(void)
{
    static struct Answer answers[32];
    static struct Registry spare[9]; /* never listening: only their ports are advertised */
    static char spare_names[9][16];
    int warnings, n = 0, i;

    /* Unusable advertisements point at the trap registry. */
    answers[n++] = (struct Answer){"reg-https",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"api_proto=https", "api_ver=v1.3", "pri=0", NULL}};
    answers[n++] = (struct Answer){"reg-auth",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"api_auth=true", "api_ver=v1.3", "pri=0", NULL}};
    answers[n++] = (struct Answer){"reg-old",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"api_proto=http", "api_ver=v1.0,v1.1,v1.2", "pri=0", NULL}};
    answers[n++] = (struct Answer){"reg-v6",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET6,
                                   &g_trap,
                                   {"api_ver=v1.3", "pri=0", NULL, NULL}};
    answers[n++] = (struct Answer){"reg-failed",
                                   AVAHI_RESOLVER_FAILURE,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"pri=0", NULL, NULL, NULL}};
    answers[n++] = (struct Answer){"reg-port0",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   NULL,
                                   {"api_ver=v1.3", "pri=0", NULL, NULL}};
    /* Usable: B (pri 20) is seen first, A (pri 10) wins; C (pri 30) and the
     * priority-less one (100) lose to both. */
    answers[n++] =
        (struct Answer){"reg-b",
                        AVAHI_RESOLVER_FOUND,
                        AVAHI_PROTO_INET,
                        &g_b,
                        {"api_proto=http", "api_ver=v1.2,v1.3", "api_auth=false", "pri=20"}};
    answers[n++] = (struct Answer){"reg-a",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_a,
                                   {"api_proto=http", "api_ver=v1.3", "api_auth=false", "pri=10"}};
    answers[n++] = (struct Answer){"reg-c",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"api_ver=v1.3", "pri=30", NULL, NULL}};
    answers[n++] = (struct Answer){
        "reg-bare", AVAHI_RESOLVER_FOUND, AVAHI_PROTO_INET, &g_trap, {"pri", NULL, NULL, NULL}};
    /* More usable registries than a node keeps as candidates, all of low priority. */
    for (i = 0; i < 9; i++) {
        spare[i].port = (unsigned)(9 + i);
        snprintf(spare_names[i], sizeof spare_names[i], "reg-spare%d", i);
        answers[n++] = (struct Answer){spare_names[i],
                                       AVAHI_RESOLVER_FOUND,
                                       AVAHI_PROTO_INET,
                                       &spare[i],
                                       {"api_ver=v1.3", "pri=90", NULL, NULL}};
    }
    /* System APIs: v2.0 only is unusable; pri 5 beats pri 50. */
    answers[n++] = (struct Answer){"sys-v2",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"api_ver=v2.0", "pri=0", NULL, NULL}};
    answers[n++] = (struct Answer){"sys-good",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_a,
                                   {"api_proto=http", "api_ver=v1.0", "pri=5", NULL}};
    answers[n++] = (struct Answer){"sys-worse",
                                   AVAHI_RESOLVER_FOUND,
                                   AVAHI_PROTO_INET,
                                   &g_trap,
                                   {"api_ver=v1.0", "pri=50", NULL, NULL}};
    g_answers = answers;
    g_num_answers = (size_t)n;
    g_resolver_new_fail_for_noresolve = 1;

    push(A_BROWSE, AVAHI_BROWSER_REMOVE, "_nmos-register._tcp", "reg-a");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-system._tcp", "sys-v2");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-system._tcp", "sys-good");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-system._tcp", "sys-worse");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-https");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-auth");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-registration._tcp", "reg-old");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-v6");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-failed");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-port0");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-unknown");
    pthread_mutex_lock(&g_mu);
    warnings = g_warnings;
    pthread_mutex_unlock(&g_mu);
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-noresolve");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-b");
    CHECK(wait_actions_done(5000), "advertisements delivered");
    CHECK(count_of(&g_warnings) > warnings, "a resolver that cannot be created → a warning");
    CHECK(wait_count(&g_b.node_posts, 1, 8000), "the only usable registry (pri 20) is used");
    CHECK(count_of(&g_a.sys_gets) >= 1, "IS-09 System API with pri 5 is used");

    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-a");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", "reg-c");
    push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-registration._tcp", "reg-bare");
    for (i = 0; i < 9; i++)
        push(A_BROWSE, AVAHI_BROWSER_NEW, "_nmos-register._tcp", spare_names[i]);
    CHECK(wait_actions_done(5000), "more advertisements delivered");
    CHECK(wait_count(&g_a.node_posts, 1, 8000), "a higher-priority registry (pri 10) → node moves");
    CHECK(wait_count(&g_a.hbs, 2, 8000), "heartbeats go to the pri 10 registry");
    CHECK(count_of(&g_trap.posts) == 0 && count_of(&g_trap.hbs) == 0 &&
              count_of(&g_trap.sys_gets) == 0,
          "unusable, lower-priority and failed advertisements are never contacted");
    CHECK(count_of(&g_resolver_frees) == count_of(&g_resolver_news), "every resolver is freed");
}

static int seq_len(struct Registry *r)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = (int)strlen(r->seq);
    pthread_mutex_unlock(&g_mu);
    return n;
}

static char seq_at(struct Registry *r, int i)
{
    char c;
    pthread_mutex_lock(&g_mu);
    c = i < (int)strlen(r->seq) ? r->seq[i] : 0;
    pthread_mutex_unlock(&g_mu);
    return c;
}

/* The registry in use (A, pri 10) fails: the node moves to the next by priority (B, pri
 * 20), heartbeating first; B answers 200, so nothing is registered again there. */
static void test_failover(void)
{
    int b_from = seq_len(&g_b), b_posts = count_of(&g_b.posts), trap_before;
    long end;

    pthread_mutex_lock(&g_mu);
    g_a.fail = 1;
    trap_before = g_trap.hbs + g_trap.posts;
    pthread_mutex_unlock(&g_mu);
    end = now_ms() + 8000;
    while (seq_len(&g_b) == b_from && now_ms() < end)
        usleep(20 * 1000);
    CHECK(seq_at(&g_b, b_from) == 'H',
          "after a 5xx the next registry by priority (pri 20) is contacted, heartbeat first");
    CHECK(wait_count(&g_b.hbs, count_of(&g_b.hbs) + 2, 6000), "heartbeats continue on it");
    CHECK(count_of(&g_b.posts) == b_posts, "heartbeat 200 → no re-registration");
    CHECK(count_of(&g_trap.hbs) + count_of(&g_trap.posts) == trap_before,
          "the lower-priority registries are not contacted");
    pthread_mutex_lock(&g_mu);
    g_a.fail = 0;
    pthread_mutex_unlock(&g_mu);
}

static void test_destroy_releases_client(void)
{
    int frees = count_of(&g_client_frees), pfrees = count_of(&g_poll_frees);

    CHECK(destroy_nmos_node_server(&g_node), "destroy");
    CHECK(count_of(&g_client_frees) == frees + 1, "the Avahi client is freed");
    CHECK(count_of(&g_poll_frees) == pfrees + 1, "the poll object is freed");
}

/* No mDNS at all (no poll object, or no daemon): the node still serves HTTP. */
static void test_without_mdns(void)
{
    NvDsNmosNodeServer s;
    int frees, news, warnings;

    g_poll_new_fail = 1;
    news = count_of(&g_client_news);
    CHECK(start_node(&s, "no-poll"), "create without an Avahi poll object");
    usleep(400 * 1000);
    CHECK(count_of(&g_client_news) == news, "no client without a poll object");
    CHECK(destroy_nmos_node_server(&s), "destroy");
    g_poll_new_fail = 0;

    g_client_new_fail = 1;
    frees = count_of(&g_client_frees);
    warnings = count_of(&g_warnings);
    CHECK(start_node(&s, "no-daemon"), "create without an Avahi daemon");
    CHECK(wait_client_new(news + 1), "client creation attempted");
    usleep(200 * 1000);
    CHECK(count_of(&g_warnings) > warnings, "no Avahi daemon → a warning");
    CHECK(destroy_nmos_node_server(&s), "destroy");
    CHECK(count_of(&g_client_frees) == frees, "no client to free");
    g_client_new_fail = 0;
}

int main(void)
{
    if (!registry_start(&g_a) || !registry_start(&g_b) || !registry_start(&g_trap)) {
        fprintf(stderr, "FAIL: registry sockets\n");
        return 1;
    }
    test_publish();
    test_registry_selection();
    test_failover();
    test_destroy_releases_client();
    test_without_mdns();
    registry_stop(&g_a);
    registry_stop(&g_b);
    registry_stop(&g_trap);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsnmos_avahi: ok\n");
    return 0;
}
