/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Redis adapter transport against an in-process RESP test peer on 127.0.0.1.
 * Contract: includes/nvds_msgapi.h (connect / send / send_async / subscribe / do_work /
 * disconnect, connect_cb events, NVDS_MSGAPI_ERR on failure, connection signature) and
 * the DS 9.1 Redis protocol adaptor README and cfg_redis.txt (Apache,
 * src/utils/nvds_msgapi/redis_protocol_adaptor): Redis Streams are used; connection
 * string "host;port", else [message-broker] hostname / port; password (PASSWORD_REDIS
 * overrides it); payloadkey default "metadata"; consumergroup default
 * "redis-consumer-group"; consumername default "redis-consumer"; streamsize caps the
 * stream; flush-timeout (ms, default 10000) bounds the disconnect flush of async sends;
 * share-connection = 1 gives a connection signature. Redis command docs: XADD (MAXLEN ~),
 * XGROUP CREATE ... $ MKSTREAM / DESTROY, XREADGROUP GROUP ... BLOCK ... STREAMS ... >,
 * XACK, AUTH, PING; RESP2 replies.
 *
 * The peer is a test double, not a server: it implements just enough of Redis Streams
 * and consumer groups, records every command, and can refuse or drop. No redis-server
 * is needed.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"
#include "nvds_msgapi.h"

#include <glib.h>
#include <glib/gstdio.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_fail;
static gchar *g_dir;

#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gchar *write_cfg(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    if (!g_file_set_contents(path, body, -1, NULL)) {
        fprintf(stderr, "FAIL cannot write %s\n", path);
        g_fail++;
    }
    return path;
}

/* share-connection = 1: SHA-256 hex of "host;port" (DS README: a unique string from the
 * connection params); off: empty; no usable config file: error. */
static void test_signature(void)
{
    char a[80], b[80];
    gchar *share = write_cfg("sig-share.txt", "[message-broker]\nshare-connection = 1\n");
    gchar *noshare = write_cfg("sig-noshare.txt", "[message-broker]\n");
    gchar *want = g_compute_checksum_for_string(G_CHECKSUM_SHA256, "rhost;6380", -1);
    CHECK(nvds_msgapi_connection_signature((char *)"redis:rhost;6380", share, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, want) == 0,
          "signature: SHA-256 of host;port");
    CHECK(nvds_msgapi_connection_signature((char *)"redis:rhost;6381", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "signature: another port, another signature");
    strcpy(a, "garbage");
    CHECK(nvds_msgapi_connection_signature((char *)"redis:rhost;6380", noshare, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              a[0] == '\0',
          "signature: share-connection off gives an empty signature");
    CHECK(nvds_msgapi_connection_signature((char *)"redis:rhost;6380", NULL, a, sizeof a) ==
              NVDS_MSGAPI_ERR,
          "signature: no config file is an error");
    CHECK(nvds_msgapi_connection_signature((char *)"redis:rhost;6380", share, a, 20) ==
              NVDS_MSGAPI_ERR,
          "signature: output too small is an error");
    g_free(want);
    want = g_compute_checksum_for_string(G_CHECKSUM_SHA256, "localhost;6379", -1);
    CHECK(nvds_msgapi_connection_signature((char *)"redis:", share, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, want) == 0,
          "signature: no host or port anywhere: localhost;6379");
    CHECK(nvds_msgapi_connection_signature((char *)"redis:h;1", share, a, 0) == NVDS_MSGAPI_ERR,
          "signature: no output space is an error");
    g_free(want);
    g_free(share);
    g_free(noshare);
}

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

typedef struct Entry {
    char *id;
    GPtrArray *fields; /* GBytes: field, value, ... */
} Entry;

typedef struct Client {
    int fd;
    GByteArray *in;
    int authed;
    GPtrArray *blocked; /* XREADGROUP argv waiting for data */
    gint64 block_until;
} Client;

typedef struct Peer {
    int lfd;
    int port;
    GThread *thr;
    GMutex mu;
    volatile int stop;
    /* behaviour */
    char *password; /* AUTH required */
    int err_xadd;
    volatile int stall;   /* read nothing, answer nothing */
    volatile int garbage; /* answer the next XREADGROUP with malformed entries */
    volatile int kick;    /* close every client connection */
    /* state */
    GHashTable *streams; /* name -> GPtrArray of Entry */
    GHashTable *groups;  /* "stream|group" -> delivered count (GINT_TO_POINTER + 1) */
    guint64 seq;
    /* observed */
    int accepted;
    GPtrArray *log; /* GBytes: argv joined with ' ' */
    Client c[MAX_CLIENTS];
} Peer;

static void reply(int fd, const char *s, size_t n)
{
    send(fd, s, n, MSG_NOSIGNAL);
}

static void reply_str(int fd, const char *s)
{
    reply(fd, s, strlen(s));
}

static void put_bulk(GString *o, const char *s, size_t n)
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

static gchar *arg(GPtrArray *argv, guint i)
{
    if (i >= argv->len)
        return g_strdup("");
    gsize n;
    const char *d = g_bytes_get_data(g_ptr_array_index(argv, i), &n);
    return g_strndup(d, n);
}

static int arg_is(GPtrArray *argv, guint i, const char *s)
{
    gchar *a = arg(argv, i);
    int r = g_ascii_strcasecmp(a, s) == 0;
    g_free(a);
    return r;
}

static void client_close(Client *c)
{
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
    if (c->in)
        g_byte_array_free(c->in, TRUE);
    c->in = NULL;
    if (c->blocked)
        g_ptr_array_free(c->blocked, TRUE);
    c->blocked = NULL;
    c->authed = 0;
}

static void entry_free(gpointer d)
{
    Entry *e = d;
    g_free(e->id);
    g_ptr_array_free(e->fields, TRUE);
    g_free(e);
}

static GPtrArray *stream_get(Peer *p, const char *name)
{
    GPtrArray *s = g_hash_table_lookup(p->streams, name);
    if (!s) {
        s = g_ptr_array_new_with_free_func(entry_free);
        g_hash_table_insert(p->streams, g_strdup(name), s);
    }
    return s;
}

/* XREADGROUP GROUP g c [BLOCK ms] [COUNT n] STREAMS s.. id..: answers when an entry is
 * pending for the group (1) or not (0). final: answer nil instead of waiting. */
static int try_read(Peer *p, Client *c, GPtrArray *argv, int final)
{
    guint si = 0;
    for (guint i = 1; i < argv->len && !si; i++)
        if (arg_is(argv, i, "STREAMS"))
            si = i;
    gchar *group = arg(argv, 2);
    guint k = si ? (argv->len - si - 1) / 2 : 0;
    GString *o = g_string_new(NULL);
    int nstreams = 0;
    for (guint i = 0; i < k; i++) {
        gchar *name = arg(argv, si + 1 + i);
        gchar *key = g_strdup_printf("%s|%s", name, group);
        gpointer v = NULL;
        if (!g_hash_table_lookup_extended(p->groups, key, NULL, &v)) {
            reply_str(c->fd, "-NOGROUP No such key or consumer group\r\n");
            g_free(key);
            g_free(name);
            g_free(group);
            g_string_free(o, TRUE);
            return 1;
        }
        guint done = GPOINTER_TO_UINT(v);
        GPtrArray *s = stream_get(p, name);
        if (done < s->len) {
            Entry *e = g_ptr_array_index(s, done);
            g_string_append(o, "*2\r\n");
            put_bulk(o, name, strlen(name));
            g_string_append(o, "*1\r\n*2\r\n");
            put_bulk(o, e->id, strlen(e->id));
            g_string_append_printf(o, "*%u\r\n", e->fields->len);
            for (guint f = 0; f < e->fields->len; f++) {
                gsize n;
                const char *d = g_bytes_get_data(g_ptr_array_index(e->fields, f), &n);
                put_bulk(o, d, n);
            }
            g_hash_table_replace(p->groups, g_strdup(key), GUINT_TO_POINTER(done + 1));
            nstreams++;
        }
        g_free(key);
        g_free(name);
    }
    g_free(group);
    if (nstreams) {
        gchar *head = g_strdup_printf("*%d\r\n", nstreams);
        reply_str(c->fd, head);
        g_free(head);
        reply(c->fd, o->str, o->len);
    }
    else if (final)
        reply_str(c->fd, "*-1\r\n");
    g_string_free(o, TRUE);
    return nstreams || final;
}

static void log_cmd(Peer *p, GPtrArray *argv)
{
    GByteArray *b = g_byte_array_new();
    for (guint i = 0; i < argv->len; i++) {
        gsize n;
        const uint8_t *d = g_bytes_get_data(g_ptr_array_index(argv, i), &n);
        if (i)
            g_byte_array_append(b, (const uint8_t *)" ", 1);
        g_byte_array_append(b, d, (guint)n);
    }
    g_ptr_array_add(p->log, g_byte_array_free_to_bytes(b)); /* caller holds p->mu */
}

static void handle_cmd(Peer *p, Client *c, GPtrArray *argv)
{
    log_cmd(p, argv);
    if (arg_is(argv, 0, "AUTH")) {
        gchar *pw = arg(argv, argv->len - 1);
        c->authed = p->password && strcmp(pw, p->password) == 0;
        reply_str(c->fd, c->authed ? "+OK\r\n" : "-WRONGPASS invalid password\r\n");
        g_free(pw);
        return;
    }
    if (p->password && !c->authed) {
        reply_str(c->fd, "-NOAUTH Authentication required.\r\n");
        return;
    }
    if (arg_is(argv, 0, "PING")) {
        reply_str(c->fd, "+PONG\r\n");
        return;
    }
    if (arg_is(argv, 0, "XADD") && argv->len >= 5) {
        if (p->err_xadd) {
            reply_str(c->fd, "-ERR XADD refused\r\n");
            return;
        }
        guint f = 2;
        if (arg_is(argv, 2, "MAXLEN"))
            f = arg_is(argv, 3, "~") ? 5 : 4;
        f++; /* the "*" id */
        gchar *name = arg(argv, 1);
        Entry *e = g_new0(Entry, 1);
        e->id = g_strdup_printf("%" G_GUINT64_FORMAT "-0", ++p->seq);
        e->fields = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
        for (; f < argv->len; f++)
            g_ptr_array_add(e->fields, g_bytes_ref(g_ptr_array_index(argv, f)));
        g_ptr_array_add(stream_get(p, name), e);
        GString *o = g_string_new(NULL);
        put_bulk(o, e->id, strlen(e->id));
        reply(c->fd, o->str, o->len);
        g_string_free(o, TRUE);
        g_free(name);
        return;
    }
    if (arg_is(argv, 0, "XGROUP") && arg_is(argv, 1, "CREATE") && argv->len >= 5) {
        gchar *name = arg(argv, 2), *group = arg(argv, 3);
        gchar *key = g_strdup_printf("%s|%s", name, group);
        if (g_hash_table_contains(p->groups, key))
            reply_str(c->fd, "-BUSYGROUP Consumer Group name already exists\r\n");
        else {
            /* "$": only entries added from now on */
            g_hash_table_insert(p->groups, g_strdup(key),
                                GUINT_TO_POINTER(stream_get(p, name)->len));
            reply_str(c->fd, "+OK\r\n");
        }
        g_free(key);
        g_free(name);
        g_free(group);
        return;
    }
    if (arg_is(argv, 0, "XGROUP") && arg_is(argv, 1, "DESTROY") && argv->len >= 4) {
        gchar *name = arg(argv, 2), *group = arg(argv, 3);
        gchar *key = g_strdup_printf("%s|%s", name, group);
        reply_str(c->fd, g_hash_table_remove(p->groups, key) ? ":1\r\n" : ":0\r\n");
        g_free(key);
        g_free(name);
        g_free(group);
        return;
    }
    if (arg_is(argv, 0, "XREADGROUP")) {
        int block = 0;
        long ms = 0;
        for (guint i = 1; i + 1 < argv->len; i++)
            if (arg_is(argv, i, "BLOCK")) {
                gchar *v = arg(argv, i + 1);
                ms = strtol(v, NULL, 10);
                g_free(v);
                block = 1;
            }
        if (p->garbage) {
            /* stream element not an array; entry not an array; fields not an array */
            p->garbage = 0;
            reply_str(c->fd, "*2\r\n:1\r\n*2\r\n$1\r\ns\r\n*2\r\n:5\r\n*2\r\n$3\r\n1-0\r\n:7\r\n");
            return;
        }
        if (try_read(p, c, argv, !block))
            return;
        c->blocked = g_ptr_array_ref(argv);
        c->block_until = g_get_monotonic_time() + ms * 1000;
        return;
    }
    if (arg_is(argv, 0, "XACK")) {
        reply_str(c->fd, ":1\r\n");
        return;
    }
    reply_str(c->fd, "-ERR unknown command\r\n");
}

static gpointer peer_main(gpointer data)
{
    Peer *p = data;
    while (!p->stop) {
        struct pollfd pf[MAX_CLIENTS + 1];
        pf[0].fd = p->lfd;
        pf[0].events = POLLIN;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            pf[i + 1].fd = p->stall ? -1 : p->c[i].fd;
            pf[i + 1].events = POLLIN;
        }
        if (p->kick) {
            for (int i = 0; i < MAX_CLIENTS; i++)
                client_close(&p->c[i]);
            p->kick = 0;
            continue;
        }
        g_mutex_lock(&p->mu);
        for (int i = 0; i < MAX_CLIENTS && !p->stall; i++) {
            Client *c = &p->c[i];
            if (c->fd < 0 || !c->blocked)
                continue;
            if (try_read(p, c, c->blocked, g_get_monotonic_time() >= c->block_until)) {
                g_ptr_array_unref(c->blocked);
                c->blocked = NULL;
            }
        }
        g_mutex_unlock(&p->mu);
        if (poll(pf, MAX_CLIENTS + 1, 5) <= 0)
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
            while (c->in && !c->blocked && (argv = parse_cmd(c))) {
                g_mutex_lock(&p->mu);
                handle_cmd(p, c, argv);
                g_mutex_unlock(&p->mu);
                g_ptr_array_unref(argv);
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
    p->log = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    p->streams =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
    p->groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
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
    g_ptr_array_free(p->log, TRUE);
    g_hash_table_destroy(p->streams);
    g_hash_table_destroy(p->groups);
    g_free(p->password);
    g_mutex_clear(&p->mu);
    g_free(p);
}

/* Number of logged commands that start with prefix (binary-safe compare of the prefix). */
static int peer_count(Peer *p, const char *prefix)
{
    int n = 0;
    size_t pl = strlen(prefix);
    g_mutex_lock(&p->mu);
    for (guint i = 0; i < p->log->len; i++) {
        gsize len;
        const char *d = g_bytes_get_data(g_ptr_array_index(p->log, i), &len);
        n += len >= pl && memcmp(d, prefix, pl) == 0;
    }
    g_mutex_unlock(&p->mu);
    return n;
}

/* The logged command equal to want (binary-safe), as 1/0. */
static int peer_has(Peer *p, const void *want, size_t wl)
{
    int hit = 0;
    g_mutex_lock(&p->mu);
    for (guint i = 0; i < p->log->len && !hit; i++) {
        gsize len;
        const char *d = g_bytes_get_data(g_ptr_array_index(p->log, i), &len);
        hit = len == wl && memcmp(d, want, wl) == 0;
    }
    g_mutex_unlock(&p->mu);
    return hit;
}

static int peer_has_str(Peer *p, const char *s)
{
    return peer_has(p, s, strlen(s));
}

static int get_accepted(Peer *p)
{
    g_mutex_lock(&p->mu);
    int n = p->accepted;
    g_mutex_unlock(&p->mu);
    return n;
}

static int wait_count(Peer *p, const char *prefix, int want, int ms)
{
    int n = 0;
    for (int i = 0; i <= ms / 5; i++) {
        n = peer_count(p, prefix);
        if (n >= want)
            break;
        g_usleep(5000);
    }
    return n;
}

/* ---------------------------------------------------------------- client side */

static NvDsMsgApiHandle g_ev_h[16];
static NvDsMsgApiEventType g_ev[16];
static int g_nev;

static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    if (g_nev < 16) {
        g_ev_h[g_nev] = h;
        g_ev[g_nev] = e;
    }
    g_nev++;
}

static int count_ev(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    int n = 0;
    for (int i = 0; i < g_nev && i < 16; i++)
        n += g_ev_h[i] == h && g_ev[i] == e;
    return n;
}

typedef struct Got {
    volatile int n;
    char topic[64];
    uint8_t buf[64];
    int len;
} Got;

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int len, char *topic, void *user)
{
    Got *g = user;
    if (flag != NVDS_MSGAPI_OK)
        return;
    g_strlcpy(g->topic, topic ? topic : "", sizeof g->topic);
    g->len = MIN(len, (int)sizeof g->buf);
    if (msg && g->len > 0)
        memcpy(g->buf, msg, (size_t)g->len);
    g->n++;
}

/* Waits without calling do_work: DS consumes on its own thread. */
static void wait_msgs(Got *g, int want, int ms)
{
    for (int i = 0; i <= ms / 5 && g->n < want; i++)
        g_usleep(5000);
}

static const uint8_t k_payload[] = {'r', 'e', 'd', 0x00, '\r', '\n', 0xff};

typedef struct Done {
    int ok, err;
    NvDsMsgApiHandle requeue; /* send_async again from the callback */
    NvDsMsgApiErrorType requeue_rc;
} Done;

static void on_sent(void *user, NvDsMsgApiErrorType st)
{
    Done *d = user;
    if (st == NVDS_MSGAPI_OK)
        d->ok++;
    else
        d->err++;
    if (d->requeue) {
        d->requeue_rc =
            nvds_msgapi_send_async(d->requeue, (char *)"as.t", k_payload, 3, NULL, NULL);
        d->requeue = NULL;
    }
}

/* "XADD <topic> * metadata <payload>" as the peer logs it. */
static GByteArray *xadd_line(const char *head)
{
    GByteArray *b = g_byte_array_new();
    g_byte_array_append(b, (const uint8_t *)head, (guint)strlen(head));
    g_byte_array_append(b, k_payload, sizeof k_payload);
    return b;
}

static void test_streams(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "streams: connect with the DS host;port string");
    if (!h)
        goto out;
    CHECK(g_nev == 1 && count_ev(h, NVDS_MSGAPI_EVT_SUCCESS) == 1,
          "streams: connect_cb(handle, SUCCESS) once");
    CHECK(peer_count(p, "PING") == 1, "streams: connect checks the server with PING");

    CHECK(nvds_msgapi_send(h, (char *)"red.a", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
          "streams: send");
    GByteArray *want = xadd_line("XADD red.a * metadata ");
    CHECK(peer_has(p, want->data, want->len),
          "streams: send is XADD <topic> * metadata <payload>, byte-exact");
    g_byte_array_free(want, TRUE);
    CHECK(peer_count(p, "PUBLISH") == 0, "streams: no pub/sub PUBLISH");

    Got g;
    memset(&g, 0, sizeof g);
    char *topics[] = {(char *)"red.a", (char *)"red.b"};
    CHECK(nvds_msgapi_subscribe(h, topics, 2, on_msg, &g) == NVDS_MSGAPI_OK,
          "streams: subscribe two topics");
    CHECK(peer_has_str(p, "XGROUP CREATE red.a redis-consumer-group $ MKSTREAM") &&
              peer_has_str(p, "XGROUP CREATE red.b redis-consumer-group $ MKSTREAM"),
          "streams: default consumer group created on each topic for new entries");
    CHECK(wait_count(p, "XREADGROUP GROUP redis-consumer-group redis-consumer ", 1, 2000) >= 1,
          "streams: consumer reads with XREADGROUP as redis-consumer");
    CHECK(peer_count(p, "XREADGROUP GROUP redis-consumer-group redis-consumer BLOCK 100 COUNT 1 "
                        "STREAMS red.a red.b > >") >= 1,
          "streams: XREADGROUP on both streams, new entries only");
    CHECK(g.n == 0, "streams: the entry added before subscribing is not delivered");

    CHECK(nvds_msgapi_send(h, (char *)"red.b", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
          "streams: send to a subscribed topic");
    wait_msgs(&g, 1, 2000);
    CHECK(g.n == 1 && strcmp(g.topic, "red.b") == 0 && g.len == (int)sizeof k_payload &&
              memcmp(g.buf, k_payload, sizeof k_payload) == 0,
          "streams: entry delivered without do_work, stream name as topic, payload byte-exact");
    CHECK(wait_count(p, "XACK red.b redis-consumer-group ", 1, 2000) == 1,
          "streams: the delivered entry is acknowledged in the group");

    char *more[] = {(char *)"red.a", (char *)"red.c"};
    CHECK(nvds_msgapi_subscribe(h, more, 2, on_msg, &g) == NVDS_MSGAPI_OK,
          "streams: a second subscribe adds topics");
    CHECK(peer_count(p, "XGROUP CREATE red.a ") == 1,
          "streams: a topic already subscribed is not created again");
    CHECK(nvds_msgapi_send(h, (char *)"red.c", k_payload, 3) == NVDS_MSGAPI_OK,
          "streams: send to the added topic");
    wait_msgs(&g, 2, 2000);
    CHECK(g.n == 2 && strcmp(g.topic, "red.c") == 0, "streams: the added topic is consumed");

    p->garbage = 1;
    for (int i = 0; i < 400 && p->garbage; i++)
        g_usleep(5000);
    CHECK(wait_count(p, "XACK s ", 1, 2000) == 1, "streams: malformed reply read");
    CHECK(g.n == 2, "streams: malformed entries are not delivered");

    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "streams: disconnect");
    CHECK(peer_has_str(p, "XGROUP DESTROY red.a redis-consumer-group") &&
              peer_has_str(p, "XGROUP DESTROY red.c redis-consumer-group"),
          "streams: disconnect destroys the consumer groups");
    CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0, "streams: no SERVICE_DOWN");
out:
    g_free(conn);
    peer_stop(p);
}

/* [message-broker] keys from cfg_redis.txt. */
static void test_config(void)
{
    Peer *p = peer_start();
    gchar *body = g_strdup_printf("[message-broker]\nhostname = 127.0.0.1\nport = %d\n"
                                  "payloadkey = sensor.data\nconsumergroup = grp1\n"
                                  "consumername = me1\nstreamsize = 500\n",
                                  p->port);
    gchar *cfg = write_cfg("cfg.txt", body);
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)"redis:", NULL, cfg);
    CHECK(h != NULL, "cfg: hostname and port from the config file");
    if (h) {
        CHECK(nvds_msgapi_send(h, (char *)"cfg.t", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
              "cfg: send");
        GByteArray *want = xadd_line("XADD cfg.t MAXLEN ~ 500 * sensor.data ");
        CHECK(peer_has(p, want->data, want->len),
              "cfg: streamsize caps the stream (MAXLEN ~) and payloadkey names the field");
        g_byte_array_free(want, TRUE);
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"cfg.t"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK, "cfg: subscribe");
        CHECK(peer_has_str(p, "XGROUP CREATE cfg.t grp1 $ MKSTREAM"), "cfg: consumergroup");
        CHECK(wait_count(p, "XREADGROUP GROUP grp1 me1 ", 1, 2000) >= 1, "cfg: consumername");
        CHECK(nvds_msgapi_send(h, (char *)"cfg.t", k_payload, 4) == NVDS_MSGAPI_OK, "cfg: send 2");
        wait_msgs(&g, 1, 2000);
        CHECK(g.n == 1 && g.len == 4, "cfg: the payloadkey field is delivered");
        nvds_msgapi_disconnect(h);
        CHECK(peer_has_str(p, "XGROUP DESTROY cfg.t grp1"), "cfg: group destroyed");
    }
    /* The connection string wins over the config file's hostname and port. */
    gchar *wrong = write_cfg("wrong.txt", "[message-broker]\nhostname = 127.0.0.1\nport = 1\n");
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    h = nvds_msgapi_connect(conn, NULL, wrong);
    CHECK(h != NULL, "cfg: host;port overrides the config file");
    if (h)
        nvds_msgapi_disconnect(h);
    g_free(conn);
    /* The adapter entry point takes the DS string without the mainstream scheme. */
    conn = g_strdup_printf("127.0.0.1;%d", p->port);
    h = msgapi_redis_connect(conn, NULL, NULL);
    CHECK(h != NULL, "cfg: adapter entry point takes host;port without a scheme");
    if (h)
        msgapi_redis_disconnect(h);
    g_free(conn);
    /* DS reads host and port and ignores further fields; an empty host is localhost. */
    conn = g_strdup_printf("redis:127.0.0.1;%d;extra", p->port);
    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "cfg: host;port;extra");
    if (h)
        nvds_msgapi_disconnect(h);
    g_free(conn);
    conn = g_strdup_printf("redis:;%d", p->port);
    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "cfg: empty host is localhost");
    if (h)
        nvds_msgapi_disconnect(h);
    /* An empty streamsize leaves the stream uncapped. */
    gchar *nocap = write_cfg("nocap.txt", "[message-broker]\nstreamsize =\n");
    h = nvds_msgapi_connect(conn, NULL, nocap);
    if (h) {
        CHECK(nvds_msgapi_send(h, (char *)"cap.t", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
              "cfg: send uncapped");
        GByteArray *want = xadd_line("XADD cap.t * metadata ");
        CHECK(peer_has(p, want->data, want->len), "cfg: empty streamsize: no MAXLEN");
        g_byte_array_free(want, TRUE);
        nvds_msgapi_disconnect(h);
    }
    g_free(nocap);
    g_free(conn);
    /* mainstream URI form */
    conn = g_strdup_printf("redis://127.0.0.1:%d/0", p->port);
    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "cfg: redis://host:port/db");
    if (h)
        nvds_msgapi_disconnect(h);
    g_free(conn);
    g_free(wrong);
    g_free(cfg);
    g_free(body);
    peer_stop(p);
}

/* password key; PASSWORD_REDIS overrides it. */
static void test_auth(void)
{
    Peer *p = peer_start();
    p->password = g_strdup("s3cret");
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    gchar *good = write_cfg("pw.txt", "[message-broker]\npassword = s3cret\n");
    gchar *bad = write_cfg("badpw.txt", "[message-broker]\npassword = nope\n");

    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, good);
    CHECK(h != NULL && peer_has_str(p, "AUTH s3cret"), "auth: config-file password");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"auth.t"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK, "auth: subscribe");
        CHECK(nvds_msgapi_send(h, (char *)"auth.t", k_payload, 3) == NVDS_MSGAPI_OK, "auth: send");
        wait_msgs(&g, 1, 2000);
        CHECK(g.n == 1, "auth: the consumer connection is authenticated too");
        nvds_msgapi_disconnect(h);
    }
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, bad) == NULL, "auth: wrong password fails");
    CHECK(g_nev == 1 && count_ev(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "auth: SERVICE_DOWN with a NULL handle");
    CHECK(nvds_msgapi_connect(conn, NULL, NULL) == NULL, "auth: no password: PING refused");
    g_setenv("PASSWORD_REDIS", "s3cret", TRUE);
    h = nvds_msgapi_connect(conn, NULL, bad);
    CHECK(h != NULL, "auth: PASSWORD_REDIS overrides the config file");
    if (h)
        nvds_msgapi_disconnect(h);
    g_unsetenv("PASSWORD_REDIS");
    g_free(good);
    g_free(bad);
    g_free(conn);
    peer_stop(p);
}

/* send_async queues; do_work sends and completes; disconnect flushes. */
static void test_async(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "async: connect");
    if (h) {
        Done d;
        memset(&d, 0, sizeof d);
        CHECK(nvds_msgapi_send_async(h, (char *)"as.t", k_payload, 3, on_sent, &d) ==
                      NVDS_MSGAPI_OK &&
                  nvds_msgapi_send_async(h, (char *)"as.t", k_payload, 3, on_sent, &d) ==
                      NVDS_MSGAPI_OK,
              "async: two sends queued");
        CHECK(d.ok + d.err == 0 && peer_count(p, "XADD") == 0,
              "async: nothing sent or completed before do_work");
        nvds_msgapi_do_work(h);
        CHECK(d.ok == 2 && peer_count(p, "XADD as.t") == 2, "async: do_work sends and completes");
        CHECK(nvds_msgapi_send_async(h, NULL, k_payload, 3, on_sent, &d) == NVDS_MSGAPI_ERR,
              "async: no topic is an error");
        CHECK(nvds_msgapi_send_async(h, (char *)"as.t", k_payload, 0, on_sent, &d) ==
                  NVDS_MSGAPI_ERR,
              "async: empty payload is an error");
        CHECK(nvds_msgapi_send_async(h, (char *)"as.t", k_payload, 3, on_sent, &d) ==
                  NVDS_MSGAPI_OK,
              "async: a third send queued");
        d.requeue = h;
        d.requeue_rc = NVDS_MSGAPI_OK;
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "async: disconnect");
        CHECK(d.ok == 3 && peer_count(p, "XADD as.t") == 3, "async: disconnect flushes the queue");
        CHECK(d.requeue_rc == NVDS_MSGAPI_ERR, "async: send_async during disconnect fails");
    }
    g_free(conn);
    peer_stop(p);
}

/* flush-timeout bounds the disconnect flush; what is left completes with an error. */
static void test_flush_timeout(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    gchar *cfg = write_cfg("flush.txt", "[message-broker]\nflush-timeout = 1\n");
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, cfg);
    CHECK(h != NULL, "flush: connect");
    if (h) {
        Done d;
        memset(&d, 0, sizeof d);
        enum { N = 3000 };
        for (int i = 0; i < N; i++)
            nvds_msgapi_send_async(h, (char *)"fl.t", k_payload, 3, on_sent, &d);
        gint64 t0 = g_get_monotonic_time();
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "flush: disconnect");
        CHECK(d.ok + d.err == N, "flush: every queued send completes");
        CHECK(d.err > 0, "flush: sends left after flush-timeout fail");
        CHECK(g_get_monotonic_time() - t0 < 2 * G_USEC_PER_SEC, "flush: disconnect is bounded");
    }
    g_free(cfg);
    /* An invalid flush-timeout keeps the default (10 s): a short queue flushes fully. */
    cfg = write_cfg("flush-bad.txt", "[message-broker]\nflush-timeout = -5\n");
    h = nvds_msgapi_connect(conn, NULL, cfg);
    if (h) {
        Done d;
        memset(&d, 0, sizeof d);
        nvds_msgapi_send_async(h, (char *)"fl.u", k_payload, 3, on_sent, &d);
        nvds_msgapi_disconnect(h);
        CHECK(d.ok == 1, "flush: invalid flush-timeout keeps the default");
    }
    g_free(cfg);
    g_free(conn);
    peer_stop(p);
}

static void test_errors(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "errors: connect");
    if (h) {
        p->err_xadd = 1;
        CHECK(nvds_msgapi_send(h, (char *)"er.x", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "errors: -ERR reply to XADD is an error");
        p->err_xadd = 0;
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"er.x"};
        char *with_null[] = {(char *)"er.x", NULL};
        CHECK(nvds_msgapi_send(h, NULL, k_payload, 3) == NVDS_MSGAPI_ERR, "errors: NULL topic");
        CHECK(nvds_msgapi_send(h, (char *)"", k_payload, 3) == NVDS_MSGAPI_ERR,
              "errors: empty topic");
        CHECK(nvds_msgapi_send(h, (char *)"er.x", k_payload, 0) == NVDS_MSGAPI_ERR,
              "errors: empty payload");
        CHECK(nvds_msgapi_send(h, (char *)"er.x", NULL, 3) == NVDS_MSGAPI_ERR,
              "errors: NULL payload");
        CHECK(nvds_msgapi_subscribe(h, with_null, 2, on_msg, &g) == NVDS_MSGAPI_ERR,
              "errors: NULL topic entry");
        char *empty[] = {(char *)""};
        CHECK(nvds_msgapi_subscribe(h, empty, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "errors: empty topic");
        CHECK(nvds_msgapi_subscribe(h, topics, 0, on_msg, &g) == NVDS_MSGAPI_ERR,
              "errors: zero topics");
        CHECK(nvds_msgapi_subscribe(h, topics, 1, NULL, &g) == NVDS_MSGAPI_ERR,
              "errors: NULL callback");
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK,
              "errors: subscribe");

        /* The server goes away: the consumer and the next send report it. */
        p->kick = 1;
        for (int i = 0; i < 100 && p->kick; i++)
            g_usleep(5000);
        for (int i = 0; i < 200 && count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0; i++)
            g_usleep(5000);
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "errors: the consumer reports SERVICE_DOWN once");
        CHECK(nvds_msgapi_send(h, (char *)"er.x", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "errors: send after the server closed is an error");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 2, "errors: ... and SERVICE_DOWN");
        nvds_msgapi_do_work(h); /* must not hang */
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "errors: disconnect");
    }
    g_free(conn);
    peer_stop(p);

    /* Nothing listening: SERVICE_DOWN with a NULL handle. */
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn = g_strdup("redis:127.0.0.1;1"), on_connect, NULL) == NULL,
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

/* DS connects one command connection; subscribe opens the consumer connection. */
static void test_second_connection_fails(void)
{
    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("redis:127.0.0.1;%d", p->port);
    g_nev = 0;
    g_fail_connect_at = 1;
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL,
          "connections: connect fails when its connection cannot be made");
    CHECK(g_nev == 1 && g_ev_h[0] == NULL && g_ev[0] == NVDS_MSGAPI_EVT_SERVICE_DOWN,
          "connections: SERVICE_DOWN with a NULL handle");
    g_fail_connect_at = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL && peer_count(p, "PING") >= 1, "connections: connect");
    if (h) {
        int before = get_accepted(p);
        CHECK(before >= 1, "connections: one connection made");
        Got g;
        char *topics[] = {(char *)"cn.t"};
        g_fail_connect_at = 1;
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "connections: subscribe fails when the consumer connection cannot be made");
        g_fail_connect_at = 0;
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}
#endif /* MAINSTREAM_HAVE_HIREDIS */

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    g_dir = g_dir_make_tmp("nvmsg-redis-peer-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
    g_unsetenv("PASSWORD_REDIS");
    test_signature();
#ifdef MAINSTREAM_HAVE_HIREDIS
    test_streams();
    test_config();
    test_auth();
    test_async();
    test_flush_timeout();
    test_errors();
    test_second_connection_fails();
#else
    printf("SKIP redis peer transport (hiredis not in this build)\n");
#endif
    GDir *d = g_dir_open(g_dir, 0, NULL);
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d))) {
            gchar *path = g_build_filename(g_dir, n, NULL);
            g_remove(path);
            g_free(path);
        }
        g_dir_close(d);
    }
    g_rmdir(g_dir);
    g_free(g_dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker redis peer: ok\n");
    return 0;
}
