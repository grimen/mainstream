/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvdsnmos under failing system and library calls. The library is linked
 * statically and its calls to malloc, calloc, realloc, fopen, fread,
 * clock_gettime, gethostname, socket, getsockname, pthread_create, poll,
 * accept, recv, send and getaddrinfo go through -Wl,--wrap stand-ins that
 * fail on request: for one thread (the creating thread, the HTTP server thread
 * or the registration thread), after a number of successful calls. Derived from:
 *
 *   includes/nvdsnmos.h: create_nmos_node_server returns "whether the server
 *     has been created and successfully started"; host_name and seed may be
 *     null (system host name, random seed); destroy_nmos_node_server.
 *   RFC 9110 15.6: a server that cannot complete a request it understood
 *     answers 5xx (500), not 4xx; the answer is a complete message.
 *   POSIX: EINTR from poll/recv/send and a failed accept are transient.
 *   AMWA IS-04 v1.3 "Behaviour: Registration": a failed registration is
 *     retried until every resource is registered, parents first; NMOS
 *     versions are TAI "<seconds>:<nanoseconds>".
 *   AMWA IS-04 Node API RAML: PUT /receivers/{id}/target; a manifest_href
 *     that cannot be fetched is an error.
 *
 * The registry is a loopback HTTP server; unicast DNS-SD (res_search and
 * res_query) is answered in process, as in the registration test.
 */
#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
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

#define NODE "/x-nmos/node/v1.3"
#define CONN "/x-nmos/connection/v1.1"
#define REG "/x-nmos/registration/v1.3"

/* ------------------------------------------------------------ fault plan --- */

enum { TH_MAIN, TH_SRV, TH_REG, TH_COUNT };
enum {
    F_MALLOC,
    F_CALLOC,
    F_REALLOC,
    F_FOPEN,
    F_FREAD,
    F_CLOCK_TAI,
    F_GETHOSTNAME,
    F_SOCKET,
    F_GETSOCKNAME,
    F_PTHREAD_CREATE,
    F_POLL,
    F_ACCEPT,
    F_RECV,
    F_SEND,
    F_GETADDRINFO,
    F_COUNT
};

struct Fault {
    int armed;  /* calls still to fail */
    int thread; /* TH_* the fault applies to */
    int skip;   /* successful calls on that thread before the first failure */
    int err;    /* errno of a failed call */
    int fired;  /* failures delivered */
};

static pthread_mutex_t g_fmu = PTHREAD_MUTEX_INITIALIZER;
static struct Fault g_faults[F_COUNT];
static pthread_t g_tid[TH_COUNT];
static int g_tid_known[TH_COUNT];

static void arm(int f, int thread, int skip, int count, int err)
{
    pthread_mutex_lock(&g_fmu);
    g_faults[f].armed = count;
    g_faults[f].thread = thread;
    g_faults[f].skip = skip;
    g_faults[f].err = err;
    g_faults[f].fired = 0;
    pthread_mutex_unlock(&g_fmu);
}

static int fired(int f)
{
    int n;
    pthread_mutex_lock(&g_fmu);
    n = g_faults[f].fired;
    pthread_mutex_unlock(&g_fmu);
    return n;
}

static void disarm(int f)
{
    pthread_mutex_lock(&g_fmu);
    g_faults[f].armed = 0;
    pthread_mutex_unlock(&g_fmu);
}

static void note_thread(int t)
{
    pthread_mutex_lock(&g_fmu);
    g_tid[t] = pthread_self();
    g_tid_known[t] = 1;
    pthread_mutex_unlock(&g_fmu);
}

/* Whether this call of f is to fail; sets errno when it is. */
static int should_fail(int f)
{
    struct Fault *x = &g_faults[f];
    int t, hit = 0;

    pthread_mutex_lock(&g_fmu);
    t = x->thread;
    if (x->armed > 0 && g_tid_known[t] && pthread_equal(pthread_self(), g_tid[t])) {
        if (x->skip > 0)
            x->skip--;
        else {
            x->armed--;
            x->fired++;
            hit = 1;
        }
    }
    pthread_mutex_unlock(&g_fmu);
    if (hit)
        errno = x->err;
    return hit;
}

/* ------------------------------------------------------------- stand-ins --- */

void *__real_malloc(size_t n);
void *__real_calloc(size_t a, size_t b);
void *__real_realloc(void *p, size_t n);
FILE *__real_fopen(const char *path, const char *mode);
size_t __real_fread(void *p, size_t sz, size_t n, FILE *f);
int __real_clock_gettime(clockid_t clk, struct timespec *ts);
int __real_gethostname(char *name, size_t len);
int __real_socket(int domain, int type, int proto);
int __real_getsockname(int fd, struct sockaddr *a, socklen_t *len);
int __real_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);
int __real_poll(struct pollfd *fds, nfds_t n, int ms);
int __real_accept(int fd, struct sockaddr *a, socklen_t *len);
ssize_t __real_recv(int fd, void *buf, size_t n, int flags);
ssize_t __real_send(int fd, const void *buf, size_t n, int flags);
int __real_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                       struct addrinfo **res);

void *__wrap_malloc(size_t n)
{
    return should_fail(F_MALLOC) ? NULL : __real_malloc(n);
}

void *__wrap_calloc(size_t a, size_t b)
{
    return should_fail(F_CALLOC) ? NULL : __real_calloc(a, b);
}

void *__wrap_realloc(void *p, size_t n)
{
    return should_fail(F_REALLOC) ? NULL : __real_realloc(p, n);
}

FILE *__wrap_fopen(const char *path, const char *mode)
{
    return should_fail(F_FOPEN) ? NULL : __real_fopen(path, mode);
}

size_t __wrap_fread(void *p, size_t sz, size_t n, FILE *f)
{
    return should_fail(F_FREAD) ? 0 : __real_fread(p, sz, n, f);
}

int __wrap_clock_gettime(clockid_t clk, struct timespec *ts)
{
#ifdef CLOCK_TAI
    if (clk == CLOCK_TAI && should_fail(F_CLOCK_TAI))
        return -1;
#endif
    return __real_clock_gettime(clk, ts);
}

int __wrap_gethostname(char *name, size_t len)
{
    return should_fail(F_GETHOSTNAME) ? -1 : __real_gethostname(name, len);
}

int __wrap_socket(int domain, int type, int proto)
{
    return should_fail(F_SOCKET) ? -1 : __real_socket(domain, type, proto);
}

int __wrap_getsockname(int fd, struct sockaddr *a, socklen_t *len)
{
    return should_fail(F_GETSOCKNAME) ? -1 : __real_getsockname(fd, a, len);
}

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    if (should_fail(F_PTHREAD_CREATE))
        return EAGAIN;
    return __real_pthread_create(t, attr, fn, arg);
}

/* The HTTP server thread is the one that polls its listening socket. */
int __wrap_poll(struct pollfd *fds, nfds_t n, int ms)
{
    if (n == 1 && fds)
        note_thread(TH_SRV);
    return should_fail(F_POLL) ? -1 : __real_poll(fds, n, ms);
}

int __wrap_accept(int fd, struct sockaddr *a, socklen_t *len)
{
    return should_fail(F_ACCEPT) ? -1 : __real_accept(fd, a, len);
}

ssize_t __wrap_recv(int fd, void *buf, size_t n, int flags)
{
    return should_fail(F_RECV) ? -1 : __real_recv(fd, buf, n, flags);
}

ssize_t __wrap_send(int fd, const void *buf, size_t n, int flags)
{
    return should_fail(F_SEND) ? -1 : __real_send(fd, buf, n, flags);
}

int __wrap_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                       struct addrinfo **res)
{
    if (should_fail(F_GETADDRINFO))
        return EAI_FAIL;
    return __real_getaddrinfo(node, service, hints, res);
}

/* ------------------------------------------------- in-process unicast DNS --- */

static int g_dns_on;
static unsigned g_reg_port;

static int put_name(unsigned char *p, const char *name)
{
    size_t o = 0;

    while (*name) {
        const char *dot = strchr(name, '.');
        size_t l = dot ? (size_t)(dot - name) : strlen(name);
        p[o++] = (unsigned char)l;
        memcpy(p + o, name, l);
        o += l;
        name += l;
        if (*name == '.')
            name++;
    }
    p[o++] = 0;
    return (int)o;
}

/* One question, one PTR or SRV answer (RFC 1035, RFC 2782). */
static int dns_answer(const char *qname, int qtype, const char *target, unsigned port,
                      unsigned char *buf)
{
    size_t o = 12, rd;

    memset(buf, 0, 12);
    buf[2] = 0x81;
    buf[3] = 0x80;
    buf[5] = 1;
    buf[7] = 1;
    o += (size_t)put_name(buf + o, qname);
    buf[o++] = (unsigned char)(qtype >> 8);
    buf[o++] = (unsigned char)qtype;
    buf[o++] = 0;
    buf[o++] = ns_c_in;
    o += (size_t)put_name(buf + o, qname);
    buf[o++] = (unsigned char)(qtype >> 8);
    buf[o++] = (unsigned char)qtype;
    buf[o++] = 0;
    buf[o++] = ns_c_in;
    memset(buf + o, 0, 4);
    buf[o + 3] = 120;
    o += 4;
    rd = o;
    o += 2;
    if (qtype == ns_t_srv) {
        memset(buf + o, 0, 4);
        buf[o + 4] = (unsigned char)(port >> 8);
        buf[o + 5] = (unsigned char)port;
        o += 6;
    }
    o += (size_t)put_name(buf + o, target);
    buf[rd] = (unsigned char)((o - rd - 2) >> 8);
    buf[rd + 1] = (unsigned char)(o - rd - 2);
    return (int)o;
}

/* The registration thread is the one that does DNS-SD. */
static int fake_dns(const char *name, int type, unsigned char *answer, int anslen)
{
    note_thread(TH_REG);
    if (!g_dns_on || anslen < 512)
        return -1;
    if (type == ns_t_ptr && strcmp(name, "_nmos-register._tcp") == 0)
        return dns_answer(name, type, "reg.registry.example", 0, answer);
    if (type == ns_t_srv && strcmp(name, "reg.registry.example") == 0)
        return dns_answer(name, type, "localhost", g_reg_port, answer);
    return -1;
}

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

/* ------------------------------------------------------ loopback registry --- */

#define LOG_MAX 4096
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_log[LOG_MAX][16]; /* resource type, or "hb" */
static int g_log_n;
static int g_listen = -1;
static pthread_t g_srv_th;

static void reply(int fd, int code, const char *ctype, const char *body)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d X\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     code, ctype, strlen(body));
    __real_send(fd, hdr, (size_t)n, MSG_NOSIGNAL);
    __real_send(fd, body, strlen(body), MSG_NOSIGNAL);
}

static void handle(int fd)
{
    static char req[262144];
    char method[16] = "", path[512] = "";
    size_t have = 0;
    long clen = 0;
    char *hdr_end = NULL, *cl;

    while (have + 1 < sizeof req) {
        ssize_t r = __real_recv(fd, req + have, sizeof req - 1 - have, 0);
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
    if (!strcmp(method, "POST") && !strcmp(path, REG "/resource")) {
        char type[16] = "";
        const char *t = strstr(hdr_end + 4, "\"type\":\"");
        if (t)
            sscanf(t + 8, "%15[a-z]", type);
        pthread_mutex_lock(&g_mu);
        if (g_log_n < LOG_MAX)
            snprintf(g_log[g_log_n++], sizeof g_log[0], "%s", type);
        pthread_mutex_unlock(&g_mu);
        reply(fd, 201, "application/json", "{}");
        return;
    }
    if (!strcmp(method, "POST") && !strncmp(path, REG "/health/nodes/", strlen(REG) + 14)) {
        pthread_mutex_lock(&g_mu);
        if (g_log_n < LOG_MAX)
            snprintf(g_log[g_log_n++], sizeof g_log[0], "hb");
        pthread_mutex_unlock(&g_mu);
        reply(fd, 200, "application/json", "{\"health\":\"1\"}");
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/manifest.sdp")) {
        reply(fd, 200, "application/sdp",
              "v=0\r\no=- 7 7 IN IP4 127.0.0.1\r\ns=m\r\nt=0 0\r\nm=video 50100 RTP/AVP 96\r\n"
              "c=IN IP4 239.100.0.1/64\r\n");
        return;
    }
    reply(fd, 404, "application/json", "{}");
}

static void *srv_thread(void *arg)
{
    (void)arg;
    for (;;) {
        int fd = __real_accept(g_listen, NULL, NULL);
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

    g_listen = __real_socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen < 0)
        return 0;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_listen, (struct sockaddr *)&a, sizeof a) < 0 || listen(g_listen, 16) < 0 ||
        __real_getsockname(g_listen, (struct sockaddr *)&a, &alen) < 0)
        return 0;
    g_reg_port = ntohs(a.sin_port);
    return __real_pthread_create(&g_srv_th, NULL, srv_thread, NULL) == 0;
}

static void stop_registry(void)
{
    shutdown(g_listen, SHUT_RDWR);
    pthread_join(g_srv_th, NULL);
    close(g_listen);
}

static int log_count(void)
{
    int n;
    pthread_mutex_lock(&g_mu);
    n = g_log_n;
    pthread_mutex_unlock(&g_mu);
    return n;
}

static int find_from(int from, const char *what)
{
    int i, n = log_count();
    for (i = from; i < n; i++)
        if (!strcmp(g_log[i], what))
            return i;
    return -1;
}

static long now_ms(void)
{
    struct timespec ts;
    __real_clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int wait_for(int ms, int from, const char *what)
{
    long end = now_ms() + ms;
    int i;
    while ((i = find_from(from, what)) < 0 && now_ms() < end)
        usleep(20 * 1000);
    return i;
}

/* ------------------------------------------------------------ node client --- */

static unsigned g_port;
static char g_resp[65536];

static unsigned pick_port(void)
{
    int fd = __real_socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    unsigned port = 0;

    if (fd < 0)
        return 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 &&
        __real_getsockname(fd, (struct sockaddr *)&a, &alen) == 0)
        port = ntohs(a.sin_port);
    close(fd);
    return port;
}

static int connect_node(void)
{
    struct sockaddr_in a;
    struct timeval tv = {8, 0};
    int fd = __real_socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)g_port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Sends the request in two parts (headers, then body after pause_ms) and returns the status. */
static int exchange(const char *method, const char *path, const char *body, int pause_ms)
{
    char hdr[1024];
    int fd, n;
    ssize_t r, off = 0;
    const char *sp;
    size_t blen = body ? strlen(body) : 0;

    n = snprintf(hdr, sizeof hdr,
                 "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n"
                 "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n",
                 method, path, blen);
    fd = connect_node();
    if (fd < 0)
        return -1;
    if (pause_ms) {
        __real_send(fd, hdr, (size_t)n, MSG_NOSIGNAL);
        usleep((useconds_t)pause_ms * 1000);
        if (blen)
            __real_send(fd, body, blen, MSG_NOSIGNAL);
    }
    else {
        static char all[16384];
        int m = snprintf(all, sizeof all, "%s%s", hdr, body ? body : "");
        __real_send(fd, all, (size_t)m, MSG_NOSIGNAL);
    }
    memset(g_resp, 0, sizeof g_resp);
    while ((size_t)off + 1 < sizeof g_resp &&
           (r = __real_recv(fd, g_resp + off, sizeof g_resp - 1 - (size_t)off, 0)) > 0)
        off += r;
    close(fd);
    sp = strchr(g_resp, ' ');
    return strncmp(g_resp, "HTTP/1.", 7) == 0 && sp ? atoi(sp + 1) : -1;
}

static int http(const char *method, const char *path, const char *body)
{
    return exchange(method, path, body, 0);
}

static const char *body_of(void)
{
    const char *p = strstr(g_resp, "\r\n\r\n");
    return p ? p + 4 : "";
}

/* A complete JSON error object: {"code":N,"error":"...","debug":null}. */
static int error_json(int code)
{
    char pfx[32];
    const char *b = body_of();
    size_t n = strlen(b);

    snprintf(pfx, sizeof pfx, "{\"code\":%d,", code);
    return !strncmp(b, pfx, strlen(pfx)) && n > 2 && b[n - 1] == '}';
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

static const char *k_loop = "127.0.0.1";
static const char *k_rx = "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=rx\r\nt=0 0\r\n"
                          "a=x-nvds-id:rx-0\r\nm=video 50000 RTP/AVP 96\r\n"
                          "c=IN IP4 239.1.1.1/64\r\na=rtpmap:96 raw/90000\r\n";
static const char *k_tx = "v=0\no=- 1 1 IN IP4 127.0.0.1\ns=tx\nt=0 0\n"
                          "a=x-nvds-id:tx-0\nm=video 50002 RTP/AVP 96\n"
                          "c=IN IP4 239.1.1.2/64\na=rtpmap:96 raw/90000\n";
static int g_act_n;

static bool on_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    (void)server;
    (void)id;
    (void)sdp;
    __atomic_add_fetch(&g_act_n, 1, __ATOMIC_SEQ_CST);
    return true;
}

static void base_config(NvDsNmosNodeConfig *cfg, const char *seed, NvDsNmosReceiverConfig *rx,
                        NvDsNmosSenderConfig *tx)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->host_name = "nmos-faults.example";
    cfg->host_addresses = &k_loop;
    cfg->num_host_addresses = 1;
    cfg->seed = seed;
    rx->sdp = k_rx;
    tx->sdp = k_tx;
    cfg->receivers = rx;
    cfg->num_receivers = 1;
    cfg->senders = tx;
    cfg->num_senders = 1;
    cfg->rtp_connection_activated = on_activate;
}

/* Creates on a free port; a fault armed for the main thread applies to the first attempt. */
static int create_on_free_port(NvDsNmosNodeConfig *cfg, NvDsNmosNodeServer *s)
{
    memset(s, 0, sizeof *s);
    g_port = pick_port();
    cfg->http_port = g_port;
    return g_port && create_nmos_node_server(cfg, s);
}

static int self_field(const char *key, char *out, size_t n)
{
    return http("GET", NODE "/self", NULL) == 200 && json_str(body_of(), key, out, n);
}

/* --------------------------------------------------------- create faults --- */

static void test_create_failures(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosReceiverConfig rx;
    NvDsNmosSenderConfig tx;
    NvDsNmosNodeServer s;
    static const int faults[] = {F_CALLOC, F_SOCKET, F_PTHREAD_CREATE};
    static const char *what[] = {"allocation", "socket", "thread start"};
    size_t i;

    base_config(&cfg, "create-faults", &rx, &tx);
    for (i = 0; i < sizeof faults / sizeof faults[0]; i++) {
        char msg[128];
        arm(faults[i], TH_MAIN, 0, 1, faults[i] == F_SOCKET ? EMFILE : ENOMEM);
        snprintf(msg, sizeof msg, "create with a failing %s → false", what[i]);
        CHECK(!create_on_free_port(&cfg, &s), msg);
        CHECK(fired(faults[i]) == 1, "fault delivered");
        CHECK(s.impl == NULL, "failed create leaves the server uninitialised");
        disarm(faults[i]);
        snprintf(msg, sizeof msg, "create after the %s recovers → true", what[i]);
        CHECK(create_on_free_port(&cfg, &s), msg);
        CHECK(http("GET", NODE "/self", NULL) == 200, "served");
        CHECK(destroy_nmos_node_server(&s), "destroy");
    }

    /* The port actually bound cannot be read back: the configured one is used. */
    arm(F_GETSOCKNAME, TH_MAIN, 0, 1, EBADF);
    CHECK(create_on_free_port(&cfg, &s), "create with getsockname failing");
    CHECK(http("GET", NODE "/self", NULL) == 200, "served on the configured http_port");
    {
        char href[160], want[64];
        snprintf(want, sizeof want, "http://127.0.0.1:%u/", g_port);
        CHECK(json_str(body_of(), "href", href, sizeof href) && !strcmp(href, want),
              "self href names the configured port");
    }
    CHECK(destroy_nmos_node_server(&s), "destroy");
    disarm(F_GETSOCKNAME);
}

/* seed null: "a random seed is used" even without /dev/urandom. */
static void test_random_seed_without_urandom(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosReceiverConfig rx;
    NvDsNmosSenderConfig tx;
    NvDsNmosNodeServer s;
    char ids[3][64];
    int k;

    base_config(&cfg, NULL, &rx, &tx);
    for (k = 0; k < 3; k++) {
        if (k == 0)
            arm(F_FOPEN, TH_MAIN, 0, 1, ENOENT);
        else if (k == 1)
            arm(F_FREAD, TH_MAIN, 0, 1, EIO);
        CHECK(create_on_free_port(&cfg, &s), "create with a null seed");
        CHECK(self_field("id", ids[k], sizeof ids[k]) && strlen(ids[k]) == 36, "self id is a UUID");
        CHECK(destroy_nmos_node_server(&s), "destroy");
        disarm(F_FOPEN);
        disarm(F_FREAD);
        usleep(2000);
    }
    CHECK(strcmp(ids[0], ids[1]) && strcmp(ids[0], ids[2]) && strcmp(ids[1], ids[2]),
          "null seed → different UUIDs per node with or without /dev/urandom");
}

/* host_name null and no system host name: the node still has a host name. */
static void test_host_name_unavailable(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosReceiverConfig rx;
    NvDsNmosSenderConfig tx;
    NvDsNmosNodeServer s;
    char hn[300];

    base_config(&cfg, "no-hostname", &rx, &tx);
    cfg.host_name = NULL;
    arm(F_GETHOSTNAME, TH_MAIN, 0, 1, EFAULT);
    CHECK(create_on_free_port(&cfg, &s), "create without a system host name");
    disarm(F_GETHOSTNAME);
    CHECK(self_field("hostname", hn, sizeof hn) && hn[0], "self hostname is not empty");
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

/* Without CLOCK_TAI the versions are still TAI-format "<seconds>:<nanoseconds>". */
static void test_versions_without_tai_clock(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosReceiverConfig rx;
    NvDsNmosSenderConfig tx;
    NvDsNmosNodeServer s;
    char v[64];
    const char *p;

    base_config(&cfg, "no-tai", &rx, &tx);
    arm(F_CLOCK_TAI, TH_MAIN, 0, 1000, EINVAL);
    CHECK(create_on_free_port(&cfg, &s), "create without CLOCK_TAI");
    disarm(F_CLOCK_TAI);
    CHECK(self_field("version", v, sizeof v), "self version");
    for (p = v; isdigit((unsigned char)*p); p++)
        ;
    CHECK(p > v && *p == ':' && isdigit((unsigned char)p[1]), "version is <seconds>:<nanoseconds>");
    CHECK(destroy_nmos_node_server(&s), "destroy");
}

/* ---------------------------------------------------- server-thread faults --- */

static NvDsNmosNodeServer g_node;
static char g_rx_id[64], g_tx_id[64];

static int first_id(const char *path, char *out)
{
    const char *p;
    if (http("GET", path, NULL) != 200 || !(p = strchr(body_of(), '"')))
        return 0;
    snprintf(out, 64, "%.36s", p + 1);
    return 1;
}

/*
 * Runs one request with the k-th server-thread allocation failing, for every k
 * until the request needs no more allocations. Each answer is the request's
 * normal status or a complete 500 error; the next request succeeds.
 */
static void alloc_sweep(const char *name, const char *method, const char *path, const char *body,
                        int ok_status)
{
    int k;

    for (k = 0; k < 32; k++) {
        char msg[200];
        int st;

        arm(F_MALLOC, TH_SRV, k, 1, ENOMEM);
        st = http(method, path, body);
        if (!fired(F_MALLOC)) {
            disarm(F_MALLOC);
            snprintf(msg, sizeof msg, "%s without allocation failure → %d (got %d)", name,
                     ok_status, st);
            CHECK(st == ok_status, msg);
            break;
        }
        snprintf(msg, sizeof msg, "%s with allocation %d failing → %d or 500 (got %d)", name, k,
                 ok_status, st);
        CHECK(st == ok_status || (st == 500 && error_json(500)), msg);
        snprintf(msg, sizeof msg, "%s after allocation %d failed: served again", name, k);
        CHECK(http(method, path, body) == ok_status, msg);
    }
    CHECK(k > 0 && k < 32, "allocation sweep ends");
}

static void test_server_allocation_failures(void)
{
    char path[256], body[512];

    alloc_sweep("GET self", "GET", NODE "/self", NULL, 200);

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_id);
    alloc_sweep("PATCH staged with immediate activation", "PATCH", path,
                "{\"master_enable\":true,\"activation\":{\"mode\":\"activate_immediate\"}}", 200);

    snprintf(body, sizeof body,
             "[{\"id\":\"%s\",\"params\":{\"master_enable\":false}},"
             "{\"id\":\"%s\",\"params\":{\"master_enable\":true}}]",
             g_tx_id, g_tx_id);
    alloc_sweep("POST bulk senders", "POST", CONN "/bulk/senders", body, 200);

    snprintf(path, sizeof path, NODE "/receivers/%s/target", g_rx_id);
    alloc_sweep("PUT target {}", "PUT", path, "{}", 202);
}

static void test_server_transient_errors(void)
{
    char path[256];
    const char *b = "{\"master_enable\":false}";

    snprintf(path, sizeof path, CONN "/single/receivers/%s/staged", g_rx_id);

    arm(F_POLL, TH_SRV, 0, 1, EINTR);
    usleep(500 * 1000);
    CHECK(fired(F_POLL) == 1, "server poll interrupted");
    CHECK(http("GET", NODE "/self", NULL) == 200, "EINTR from poll → still serving");

    arm(F_ACCEPT, TH_SRV, 0, 1, ECONNABORTED);
    CHECK(http("GET", NODE "/self", NULL) == 200,
          "a failed accept → the connection is served next");
    CHECK(fired(F_ACCEPT) == 1, "accept failed once");

    arm(F_RECV, TH_SRV, 0, 1, EINTR);
    CHECK(http("PATCH", path, b) == 200, "EINTR reading the headers → request served");
    CHECK(fired(F_RECV) == 1, "header recv interrupted");

    arm(F_RECV, TH_SRV, 1, 1, EINTR);
    CHECK(exchange("PATCH", path, b, 150) == 200, "EINTR reading a late body → request served");
    CHECK(fired(F_RECV) == 1, "body recv interrupted");

    arm(F_SEND, TH_SRV, 0, 1, EINTR);
    CHECK(http("GET", NODE "/self", NULL) == 200 && body_of()[0] == '{',
          "EINTR writing the answer → whole answer sent");
    CHECK(fired(F_SEND) == 1, "send interrupted");
}

/* PUT target whose manifest_href cannot be fetched: error, nothing activates. Node API
 * RAML: a name that does not resolve makes the request unusable (400); a node that
 * cannot open a socket has failed itself (500, APIs "Error Codes": generic 5xx). */
static void test_manifest_fetch_failures(void)
{
    char path[256], body[512];
    static const int faults[] = {F_GETADDRINFO, F_SOCKET};
    size_t i;

    snprintf(path, sizeof path, NODE "/receivers/%s/target", g_rx_id);
    snprintf(body, sizeof body,
             "{\"id\":\"2683ad14-642f-459d-a169-ef91c76cec6b\","
             "\"manifest_href\":\"http://127.0.0.1:%u/manifest.sdp\"}",
             g_reg_port);
    CHECK(http("PUT", path, body) == 202, "manifest fetch works");
    for (i = 0; i < sizeof faults / sizeof faults[0]; i++) {
        int before = g_act_n, st;
        arm(faults[i], TH_SRV, 0, 1, EMFILE);
        st = http("PUT", path, body);
        CHECK(fired(faults[i]) == 1, "fault delivered to the fetch");
        CHECK(st == (faults[i] == F_GETADDRINFO ? 400 : 500) && error_json(st),
              "unresolvable manifest_href host → 400, no socket → 500");
        CHECK(g_act_n == before, "no activation without the manifest");
        disarm(faults[i]);
    }
}

/* ----------------------------------------------- registration-thread faults --- */

/* Waits for a full registration round that starts after `from`. */
static int registered_after(int from)
{
    int node = wait_for(8000, from, "node");
    return node >= 0 && wait_for(4000, node, "device") > node &&
           wait_for(4000, node, "source") > node && wait_for(4000, node, "flow") > node &&
           wait_for(4000, node, "sender") > node && wait_for(4000, node, "receiver") > node;
}

static void test_registration_faults(void)
{
    int k, from;

    CHECK(wait_for(15000, 0, "hb") >= 0, "node registers and heartbeats");

    /* One allocation of a registration round fails, for each allocation in turn. */
    for (k = 0; k < 24; k++) {
        char msg[160];
        from = log_count();
        arm(F_MALLOC, TH_REG, k, 1, ENOMEM);
        /* An application activation changes the receiver: the node registers again. */
        CHECK(nmos_connection_rtp_activate(&g_node, "rx-0", (k & 1) ? k_rx : NULL),
              "app activation");
        snprintf(msg, sizeof msg, "allocation %d failing → every resource still registered", k);
        CHECK(registered_after(from), msg);
        if (!fired(F_MALLOC)) {
            disarm(F_MALLOC);
            break;
        }
    }
    CHECK(k > 0 && k < 24, "registration allocation sweep ends");

    from = log_count();
    arm(F_REALLOC, TH_REG, 0, 1, ENOMEM);
    CHECK(nmos_connection_rtp_activate(&g_node, "rx-0", NULL), "app deactivation");
    CHECK(registered_after(from), "failed growth of the post list → registered on retry");
    CHECK(fired(F_REALLOC) == 1, "realloc failed once");

    from = log_count();
    arm(F_RECV, TH_REG, 0, 1, EINTR);
    CHECK(nmos_connection_rtp_activate(&g_node, "rx-0", k_rx), "app activation");
    CHECK(registered_after(from), "EINTR reading the registry's answer → registered");
    CHECK(fired(F_RECV) == 1, "registry recv interrupted");
    CHECK(wait_for(8000, from, "hb") >= 0, "heartbeats continue");
}

/* -------------------------------------------------------- server loop dies --- */

static void test_destroy_after_server_loop_error(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosReceiverConfig rx;
    NvDsNmosSenderConfig tx;
    NvDsNmosNodeServer s;

    base_config(&cfg, "poll-error", &rx, &tx);
    CHECK(create_on_free_port(&cfg, &s), "create");
    CHECK(http("GET", NODE "/self", NULL) == 200, "served");
    arm(F_POLL, TH_SRV, 0, 1, EBADF);
    usleep(500 * 1000);
    CHECK(fired(F_POLL) == 1, "server poll failed");
    CHECK(destroy_nmos_node_server(&s), "destroy after the server loop stopped → true");
}

int main(void)
{
    NvDsNmosNodeConfig cfg;
    NvDsNmosReceiverConfig rx;
    NvDsNmosSenderConfig tx;

    note_thread(TH_MAIN);
    if (!start_registry()) {
        fprintf(stderr, "FAIL: registry socket\n");
        return 1;
    }
    test_create_failures();
    test_random_seed_without_urandom();
    test_host_name_unavailable();
    test_versions_without_tai_clock();

    base_config(&cfg, "faults", &rx, &tx);
    g_dns_on = 1;
    CHECK(create_on_free_port(&cfg, &g_node), "create the main node");
    CHECK(first_id(CONN "/single/receivers", g_rx_id), "receiver id");
    CHECK(first_id(CONN "/single/senders", g_tx_id), "sender id");
    test_registration_faults();
    g_dns_on = 0;
    test_server_allocation_failures();
    test_server_transient_errors();
    test_manifest_fetch_failures();
    CHECK(destroy_nmos_node_server(&g_node), "destroy the main node");

    test_destroy_after_server_loop_error();
    stop_registry();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsnmos_faults: ok\n");
    return 0;
}
