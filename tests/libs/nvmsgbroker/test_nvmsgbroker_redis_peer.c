/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Redis adapter transport against an in-process RESP test peer on 127.0.0.1.
 * Contract: includes/nvds_msgapi.h (connect / send / subscribe / do_work / disconnect,
 * connect_cb events, NVDS_MSGAPI_ERR on failure) and the Redis protocol docs (RESP2
 * request arrays, PUBLISH / SUBSCRIBE replies, "message" pushes, -ERR replies).
 * The peer implements just enough Redis pub/sub to route PUBLISH to SUBSCRIBE
 * connections, and can answer with errors or drop. No redis-server is needed.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"
#include "nvds_msgapi.h"

#include <glib.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_fail;

#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#ifdef MAINSTREAM_HAVE_HIREDIS
#include <hiredis/hiredis.h>

/* ------------------------------------------------ hiredis boundary (linked with --wrap) */
/* g_fail_connect_at = n makes the n-th redisConnectWithTimeout from now return NULL (hiredis:
 * the context could not be allocated). 0 passes every call through. */
static int g_fail_connect_at;
redisContext *__real_redisConnectWithTimeout(const char *ip, int port, const struct timeval tv);
redisContext *__wrap_redisConnectWithTimeout(const char *ip, int port, const struct timeval tv);
redisContext *__wrap_redisConnectWithTimeout(const char *ip, int port, const struct timeval tv)
{
    if (g_fail_connect_at > 0 && --g_fail_connect_at == 0)
        return NULL;
    return __real_redisConnectWithTimeout(ip, port, tv);
}

/* ---------------------------------------------------------------- RESP test peer */

#define MAX_CLIENTS 8

typedef struct Client {
    int fd;
    GByteArray *in;
    GPtrArray *channels; /* SUBSCRIBEd */
} Client;

typedef struct Peer {
    int lfd;
    int port;
    GThread *thr;
    GMutex mu;
    volatile int stop;
    /* behaviour */
    int err_publish;
    int err_subscribe;
    volatile int kick; /* close every client connection */
    /* observed */
    int accepted;
    GPtrArray *published; /* "channel\npayload" as GBytes */
    int subscribes;
    Client c[MAX_CLIENTS];
} Peer;

static void reply(int fd, const char *s, size_t n)
{
    send(fd, s, n, MSG_NOSIGNAL);
}

static void reply_bulk(GString *o, const char *s, size_t n)
{
    g_string_append_printf(o, "$%zu\r\n", n);
    g_string_append_len(o, s, (gssize)n);
    g_string_append(o, "\r\n");
}

/* Parse one RESP array of bulk strings from c->in; returns argv (GBytes*) or NULL. */
static GPtrArray *parse_cmd(Client *c)
{
    const char *b = (const char *)c->in->data;
    size_t n = c->in->len, off = 0;
    if (n < 4 || b[0] != '*')
        return NULL;
    const char *nl = memchr(b, '\n', n);
    if (!nl)
        return NULL;
    long argc = strtol(b + 1, NULL, 10);
    off = (size_t)(nl - b) + 1;
    GPtrArray *argv = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    for (long i = 0; i < argc; i++) {
        if (off >= n || b[off] != '$')
            goto partial;
        const char *l = memchr(b + off, '\n', n - off);
        if (!l)
            goto partial;
        long len = strtol(b + off + 1, NULL, 10);
        off = (size_t)(l - b) + 1;
        if (off + (size_t)len + 2 > n)
            goto partial;
        g_ptr_array_add(argv, g_bytes_new(b + off, (gsize)len));
        off += (size_t)len + 2;
    }
    g_byte_array_remove_range(c->in, 0, (guint)off);
    return argv;
partial:
    g_ptr_array_free(argv, TRUE);
    return NULL;
}

static int arg_is(GPtrArray *argv, guint i, const char *s)
{
    if (i >= argv->len)
        return 0;
    gsize n;
    const char *d = g_bytes_get_data(g_ptr_array_index(argv, i), &n);
    return n == strlen(s) && g_ascii_strncasecmp(d, s, n) == 0;
}

static void client_close(Client *c)
{
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
    if (c->in)
        g_byte_array_free(c->in, TRUE);
    c->in = NULL;
    if (c->channels)
        g_ptr_array_free(c->channels, TRUE);
    c->channels = NULL;
}

static void handle_cmd(Peer *p, Client *c, GPtrArray *argv)
{
    if (arg_is(argv, 0, "PUBLISH") && argv->len == 3) {
        gsize cl, pl;
        const char *ch = g_bytes_get_data(g_ptr_array_index(argv, 1), &cl);
        const char *pay = g_bytes_get_data(g_ptr_array_index(argv, 2), &pl);
        GByteArray *rec = g_byte_array_new();
        g_byte_array_append(rec, (const uint8_t *)ch, (guint)cl);
        g_byte_array_append(rec, (const uint8_t *)"\n", 1);
        g_byte_array_append(rec, (const uint8_t *)pay, (guint)pl);
        g_mutex_lock(&p->mu);
        g_ptr_array_add(p->published, g_byte_array_free_to_bytes(rec));
        g_mutex_unlock(&p->mu);
        if (p->err_publish) {
            reply(c->fd, "-NOPERM no permission\r\n", 23);
            return;
        }
        int receivers = 0;
        gchar *chs = g_strndup(ch, cl);
        for (int i = 0; i < MAX_CLIENTS; i++) {
            Client *s = &p->c[i];
            if (s->fd < 0 || !s->channels)
                continue;
            for (guint k = 0; k < s->channels->len; k++) {
                if (strcmp(g_ptr_array_index(s->channels, k), chs) == 0) {
                    GString *o = g_string_new("*3\r\n");
                    reply_bulk(o, "message", 7);
                    reply_bulk(o, ch, cl);
                    reply_bulk(o, pay, pl);
                    reply(s->fd, o->str, o->len);
                    g_string_free(o, TRUE);
                    receivers++;
                }
            }
        }
        g_free(chs);
        gchar *r = g_strdup_printf(":%d\r\n", receivers);
        reply(c->fd, r, strlen(r));
        g_free(r);
        return;
    }
    if (arg_is(argv, 0, "SUBSCRIBE")) {
        g_mutex_lock(&p->mu);
        p->subscribes++;
        g_mutex_unlock(&p->mu);
        if (p->err_subscribe) {
            reply(c->fd, "-NOPERM no permission\r\n", 23);
            return;
        }
        if (!c->channels)
            c->channels = g_ptr_array_new_with_free_func(g_free);
        for (guint i = 1; i < argv->len; i++) {
            gsize n;
            const char *ch = g_bytes_get_data(g_ptr_array_index(argv, i), &n);
            g_ptr_array_add(c->channels, g_strndup(ch, n));
            GString *o = g_string_new("*3\r\n");
            reply_bulk(o, "subscribe", 9);
            reply_bulk(o, ch, n);
            g_string_append_printf(o, ":%u\r\n", c->channels->len);
            reply(c->fd, o->str, o->len);
            g_string_free(o, TRUE);
        }
        return;
    }
    reply(c->fd, "-ERR unknown command\r\n", 22);
}

static gpointer peer_main(gpointer data)
{
    Peer *p = data;
    while (!p->stop) {
        struct pollfd pf[MAX_CLIENTS + 1];
        pf[0].fd = p->lfd;
        pf[0].events = POLLIN;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            pf[i + 1].fd = p->c[i].fd;
            pf[i + 1].events = POLLIN;
        }
        if (p->kick) {
            for (int i = 0; i < MAX_CLIENTS; i++)
                client_close(&p->c[i]);
            p->kick = 0;
            continue;
        }
        if (poll(pf, MAX_CLIENTS + 1, 20) <= 0)
            continue;
        if (pf[0].revents & POLLIN) {
            int fd = accept(p->lfd, NULL, NULL);
            for (int i = 0; fd >= 0 && i < MAX_CLIENTS; i++) {
                if (p->c[i].fd < 0) {
                    p->c[i].fd = fd;
                    p->c[i].in = g_byte_array_new();
                    fd = -1;
                    g_mutex_lock(&p->mu);
                    p->accepted++;
                    g_mutex_unlock(&p->mu);
                }
            }
            if (fd >= 0)
                close(fd);
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            Client *c = &p->c[i];
            if (c->fd < 0 || !(pf[i + 1].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            uint8_t buf[4096];
            ssize_t r = recv(c->fd, buf, sizeof buf, 0);
            if (r <= 0) {
                client_close(c);
                continue;
            }
            g_byte_array_append(c->in, buf, (guint)r);
            GPtrArray *argv;
            while (c->in && (argv = parse_cmd(c))) {
                handle_cmd(p, c, argv);
                g_ptr_array_free(argv, TRUE);
            }
        }
    }
    for (int i = 0; i < MAX_CLIENTS; i++)
        client_close(&p->c[i]);
    return NULL;
}

static Peer *peer_start(void)
{
    Peer *p = g_new0(Peer, 1);
    g_mutex_init(&p->mu);
    for (int i = 0; i < MAX_CLIENTS; i++)
        p->c[i].fd = -1;
    p->published = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    p->lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t al = sizeof a;
    if (p->lfd < 0 || bind(p->lfd, (struct sockaddr *)&a, sizeof a) || listen(p->lfd, 8) ||
        getsockname(p->lfd, (struct sockaddr *)&a, &al)) {
        fprintf(stderr, "FAIL peer listen\n");
        g_fail++;
        return p;
    }
    p->port = ntohs(a.sin_port);
    p->thr = g_thread_new("redispeer", peer_main, p);
    return p;
}

static void peer_stop(Peer *p)
{
    p->stop = 1;
    if (p->thr)
        g_thread_join(p->thr);
    close(p->lfd);
    g_ptr_array_free(p->published, TRUE);
    g_mutex_clear(&p->mu);
    g_free(p);
}

/* "channel\npayload" of the i-th PUBLISH, or NULL. */
static GBytes *peer_published(Peer *p, int i)
{
    GBytes *b = NULL;
    g_mutex_lock(&p->mu);
    if (i < (int)p->published->len)
        b = g_bytes_ref(g_ptr_array_index(p->published, i));
    g_mutex_unlock(&p->mu);
    return b;
}

/* ---------------------------------------------------------------- client side */

static NvDsMsgApiHandle g_ev_h[8];
static NvDsMsgApiEventType g_ev[8];
static int g_nev;

static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    if (g_nev < 8) {
        g_ev_h[g_nev] = h;
        g_ev[g_nev] = e;
    }
    g_nev++;
}

typedef struct Got {
    int n;
    char topic[64];
    uint8_t buf[64];
    int len;
} Got;

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int len, char *topic, void *user)
{
    Got *g = user;
    if (flag != NVDS_MSGAPI_OK)
        return;
    g->n++;
    g_strlcpy(g->topic, topic ? topic : "", sizeof g->topic);
    g->len = MIN(len, (int)sizeof g->buf);
    if (msg && g->len > 0)
        memcpy(g->buf, msg, (size_t)g->len);
}

static void pump_until(NvDsMsgApiHandle h, const int *flag, int want, int ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end && (!flag || *flag < want)) {
        nvds_msgapi_do_work(h);
        g_usleep(2000);
    }
}

static const uint8_t k_payload[] = {'r', 'e', 'd', 0x00, '\r', '\n', 0xff};

static void test_roundtrip(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis://127.0.0.1:%d", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "roundtrip: connect");
    if (!h)
        goto out;
    CHECK(g_nev == 1 && g_ev_h[0] == h && g_ev[0] == NVDS_MSGAPI_EVT_SUCCESS,
          "roundtrip: connect_cb(handle, SUCCESS) once");

    nvds_msgapi_do_work(h); /* nothing subscribed: no-op */

    CHECK(nvds_msgapi_send(h, (char *)"red/a", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
          "roundtrip: send");
    GBytes *b = peer_published(p, 0);
    gsize n = 0;
    const char *d = b ? g_bytes_get_data(b, &n) : NULL;
    CHECK(d && n == 6 + sizeof k_payload && memcmp(d, "red/a\n", 6) == 0 &&
              memcmp(d + 6, k_payload, sizeof k_payload) == 0,
          "roundtrip: PUBLISH channel + binary payload byte-exact");
    if (b)
        g_bytes_unref(b);

    Got g;
    memset(&g, 0, sizeof g);
    char *topics[] = {(char *)"red/a", (char *)"red/b"};
    CHECK(nvds_msgapi_subscribe(h, topics, 2, on_msg, &g) == NVDS_MSGAPI_OK,
          "roundtrip: subscribe two channels");
    CHECK(nvds_msgapi_send(h, (char *)"red/b", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
          "roundtrip: send to a subscribed channel on the same handle");
    pump_until(h, &g.n, 1, 2000);
    CHECK(g.n == 1 && strcmp(g.topic, "red/b") == 0 && g.len == (int)sizeof k_payload &&
              memcmp(g.buf, k_payload, sizeof k_payload) == 0,
          "roundtrip: message delivered from do_work with its channel");
    CHECK(nvds_msgapi_send(h, (char *)"red/a", k_payload, 3) == NVDS_MSGAPI_OK &&
              nvds_msgapi_send(h, (char *)"red/a", k_payload, 3) == NVDS_MSGAPI_OK,
          "roundtrip: two more sends");
    pump_until(h, &g.n, 3, 2000);
    CHECK(g.n == 3 && strcmp(g.topic, "red/a") == 0, "roundtrip: back-to-back messages drained");
    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "roundtrip: disconnect");
out:
    g_free(conn);
    peer_stop(p);
}

static void test_errors(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis:127.0.0.1:%d/0", p->port);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "errors: redis:host:port/db connects");
    if (h) {
        p->err_publish = 1;
        CHECK(nvds_msgapi_send(h, (char *)"red/x", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "errors: -ERR reply to PUBLISH is an error");
        p->err_publish = 0;
        p->err_subscribe = 1;
        Got g;
        char *topics[] = {(char *)"red/x"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "errors: -ERR reply to SUBSCRIBE is an error");
        p->err_subscribe = 0;

        char *with_null[] = {(char *)"red/x", NULL};
        CHECK(nvds_msgapi_subscribe(h, with_null, 2, on_msg, &g) == NVDS_MSGAPI_ERR,
              "errors: NULL topic entry");
        CHECK(nvds_msgapi_subscribe(h, topics, 0, on_msg, &g) == NVDS_MSGAPI_ERR,
              "errors: zero topics");
        CHECK(nvds_msgapi_subscribe(h, topics, 1, NULL, &g) == NVDS_MSGAPI_ERR,
              "errors: NULL callback");
        CHECK(nvds_msgapi_send(h, (char *)"red/x", NULL, 3) == NVDS_MSGAPI_ERR,
              "errors: NULL payload");

        /* The server goes away. */
        p->kick = 1;
        for (int i = 0; i < 100 && p->kick; i++)
            g_usleep(5000);
        g_usleep(20000);
        CHECK(nvds_msgapi_send(h, (char *)"red/x", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "errors: send after the server closed is an error");
        nvds_msgapi_do_work(h); /* must not hang */
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "errors: disconnect");
    }
    g_free(conn);
    peer_stop(p);

    /* The adapter needs a second (subscribe) connection: a server that takes only one
     * (listen backlog 0, never accepting) fails connect after the connect timeout. */
    int one = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t sl = sizeof sa;
    if (one >= 0 && bind(one, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(one, 0) == 0 &&
        getsockname(one, (struct sockaddr *)&sa, &sl) == 0) {
        conn = g_strdup_printf("redis://127.0.0.1:%d", ntohs(sa.sin_port));
        g_nev = 0;
        CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL,
              "errors: second connection refused -> connect fails");
        CHECK(g_nev == 1 && g_ev_h[0] == NULL && g_ev[0] == NVDS_MSGAPI_EVT_SERVICE_DOWN,
              "errors: half-made connection reports SERVICE_DOWN with a NULL handle");
        g_free(conn);
    }
    if (one >= 0)
        close(one);

    /* Nothing listening: SERVICE_DOWN with a NULL handle. */
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn = g_strdup("redis://127.0.0.1:1"), on_connect, NULL) == NULL,
          "errors: closed port");
    CHECK(g_nev == 1 && g_ev_h[0] == NULL && g_ev[0] == NVDS_MSGAPI_EVT_SERVICE_DOWN,
          "errors: closed port reports SERVICE_DOWN with a NULL handle");
    g_free(conn);

    CHECK(msgapi_redis_send(NULL, (char *)"t", k_payload, 1) == NVDS_MSGAPI_ERR, "args: send NULL");
    char *topics[] = {(char *)"t"};
    CHECK(msgapi_redis_subscribe(NULL, topics, 1, on_msg, NULL) == NVDS_MSGAPI_ERR,
          "args: subscribe NULL");
    msgapi_redis_do_work(NULL);
    CHECK(msgapi_redis_disconnect(NULL) == NVDS_MSGAPI_ERR, "args: disconnect NULL");
}

/* The adapter needs a publish and a subscribe connection. Either one failing fails connect
 * with SERVICE_DOWN and a NULL handle (nvds_msgapi.h connect_cb). */
static void test_second_connection_fails(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis://127.0.0.1:%d", p->port);
    for (int which = 1; which <= 2; which++) {
        g_nev = 0;
        g_fail_connect_at = which;
        NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
        CHECK(h == NULL, "connections: connect fails when one connection cannot be made");
        CHECK(g_nev == 1 && g_ev_h[0] == NULL && g_ev[0] == NVDS_MSGAPI_EVT_SERVICE_DOWN,
              "connections: SERVICE_DOWN with a NULL handle");
        g_fail_connect_at = 0;
    }
    g_free(conn);
    peer_stop(p);
}
#endif /* MAINSTREAM_HAVE_HIREDIS */

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
#ifdef MAINSTREAM_HAVE_HIREDIS
    test_roundtrip();
    test_errors();
    test_second_connection_fails();
#else
    printf("SKIP redis peer transport (hiredis not in this build)\n");
#endif
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker redis peer: ok\n");
    return 0;
}
