/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Redis protocol adapter (nvds_msgapi, hiredis). Contract: the DS 9.1 Redis protocol
 * adaptor README and cfg_redis.txt (Apache, src/utils/nvds_msgapi/redis_protocol_adaptor)
 * and includes/nvds_msgapi.h:
 *  - Redis Streams: send is XADD <topic> [MAXLEN ~ <streamsize>] * <payloadkey> <payload>;
 *    subscribe creates consumer group <consumergroup> on each topic (XGROUP CREATE ... $
 *    MKSTREAM) and a consumer thread reads with XREADGROUP ... > and XACKs every entry;
 *    disconnect destroys the groups (XGROUP DESTROY).
 *  - connection string "host;port"; when it is empty the [message-broker] hostname and
 *    port keys are used. Other keys: password (PASSWORD_REDIS overrides it), payloadkey
 *    (default "metadata"), consumergroup ("redis-consumer-group"), consumername
 *    ("redis-consumer"), streamsize, flush-timeout (ms, default 10000), share-connection.
 *  - send_async queues; do_work sends the queue and completes each callback; disconnect
 *    flushes the queue for at most flush-timeout, then fails what is left.
 * mainstream extension: the redis:// and redis: prefixes, and redis://host:port[/db].
 * Config and signature code is always compiled (GLib only); the transport needs
 * MAINSTREAM_HAVE_HIREDIS.
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"

#include <glib.h>

#define REDIS_CFG_GROUP "message-broker"
#define REDIS_ENV_PASSWORD "PASSWORD_REDIS"
#define REDIS_DEFAULT_PORT 6379
#define REDIS_DEFAULT_PAYLOAD_KEY "metadata"
#define REDIS_DEFAULT_GROUP "redis-consumer-group"
#define REDIS_DEFAULT_CONSUMER "redis-consumer"
#define REDIS_DEFAULT_FLUSH_MS 10000

typedef struct RedisCfg {
    char *host;
    int port;
    char *password;
    char *payload_key;
    char *group;
    char *consumer;
    char *stream_size; /* NULL: uncapped */
    int flush_timeout_ms;
} RedisCfg;

static void cfg_clear(RedisCfg *c)
{
    g_free(c->host);
    g_free(c->password);
    g_free(c->payload_key);
    g_free(c->group);
    g_free(c->consumer);
    g_free(c->stream_size);
    memset(c, 0, sizeof *c);
}

static void set_str(char **dst, const char *v)
{
    g_free(*dst);
    *dst = g_strdup(v);
}

/* Reads [message-broker]; a missing or unreadable file leaves the defaults (DS logs and
 * goes on). cfg_host / cfg_port are kept apart: they only apply without a connection
 * string. */
static void load_cfg(const char *path, RedisCfg *c, char **cfg_host, char **cfg_port)
{
    GKeyFile *kf = g_key_file_new();
    gchar **keys = NULL;
    if (path && path[0] && g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
        keys = g_key_file_get_keys(kf, REDIS_CFG_GROUP, NULL, NULL);
    for (gchar **k = keys; k && *k; k++) {
        gchar *raw = g_key_file_get_string(kf, REDIS_CFG_GROUP, *k, NULL);
        const char *v = raw ? g_strstrip(raw) : "";
        if (!strcmp(*k, "hostname"))
            set_str(cfg_host, v);
        else if (!strcmp(*k, "port"))
            set_str(cfg_port, v);
        else if (!strcmp(*k, "password"))
            set_str(&c->password, v);
        else if (!strcmp(*k, "payloadkey"))
            set_str(&c->payload_key, v);
        else if (!strcmp(*k, "consumergroup"))
            set_str(&c->group, v);
        else if (!strcmp(*k, "consumername"))
            set_str(&c->consumer, v);
        else if (!strcmp(*k, "streamsize"))
            set_str(&c->stream_size, v);
        else if (!strcmp(*k, "flush-timeout")) {
            int ms = atoi(v);
            if (ms > 0) /* DS: an invalid value keeps the default */
                c->flush_timeout_ms = ms;
        }
        g_free(raw);
    }
    g_strfreev(keys);
    g_key_file_free(kf);
}

/* Strips the mainstream redis:// or redis: prefix. */
static const char *strip_scheme(const char *s)
{
    if (g_str_has_prefix(s, "redis://"))
        return s + 8;
    if (g_str_has_prefix(s, "redis:"))
        return s + 6;
    return s;
}

/* Host and port from the connection string: DS "host;port", or host[:port][/db]. */
static void parse_conn(const char *s, char **host, char **port)
{
    gchar *buf = g_strdup(s);
    char *sep = strchr(buf, ';');
    if (sep) {
        *sep = '\0';
        char *end = strchr(sep + 1, ';');
        if (end)
            *end = '\0';
        set_str(port, sep + 1);
    }
    else {
        char *slash = strchr(buf, '/');
        if (slash)
            *slash = '\0';
        char *colon = strrchr(buf, ':');
        if (colon) {
            *colon = '\0';
            set_str(port, colon + 1);
        }
    }
    set_str(host, buf);
    g_free(buf);
}

static void parse_config(const char *connection_str, const char *config_path, RedisCfg *c)
{
    char *cfg_host = NULL, *cfg_port = NULL, *host = NULL, *port = NULL;
    memset(c, 0, sizeof *c);
    c->payload_key = g_strdup(REDIS_DEFAULT_PAYLOAD_KEY);
    c->group = g_strdup(REDIS_DEFAULT_GROUP);
    c->consumer = g_strdup(REDIS_DEFAULT_CONSUMER);
    c->flush_timeout_ms = REDIS_DEFAULT_FLUSH_MS;
    load_cfg(config_path, c, &cfg_host, &cfg_port);

    const char *p = strip_scheme(connection_str ? connection_str : "");
    if (p[0])
        parse_conn(p, &host, &port);
    else {
        host = cfg_host;
        port = cfg_port;
        cfg_host = cfg_port = NULL;
    }
    c->host = host && host[0] ? host : g_strdup("localhost");
    if (host && !host[0])
        g_free(host);
    c->port = port && port[0] ? atoi(port) : REDIS_DEFAULT_PORT;
    g_free(port);
    g_free(cfg_host);
    g_free(cfg_port);
    if (c->stream_size && !c->stream_size[0])
        set_str(&c->stream_size, NULL);

    const char *env_pw = g_getenv(REDIS_ENV_PASSWORD);
    if (env_pw) /* DS: the environment overrides the config file */
        set_str(&c->password, env_pw);
}

/* share-connection lookup: -1 cfg unusable, else 0/1. */
static int cfg_share_connection(const char *path)
{
    GKeyFile *kf = g_key_file_new();
    int rc = -1;
    if (path && g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL) &&
        g_key_file_has_group(kf, REDIS_CFG_GROUP)) {
        gchar *v = g_key_file_get_string(kf, REDIS_CFG_GROUP, "share-connection", NULL);
        rc = v && strcmp(g_strstrip(v), "1") == 0;
        g_free(v);
    }
    g_key_file_free(kf);
    return rc;
}

/* DS: with share-connection = 1 the signature is the SHA-256 (hex) of "host;port". */
NvDsMsgApiErrorType msgapi_redis_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                      int max_len)
{
    if (!output_str || max_len <= 0)
        return NVDS_MSGAPI_ERR;
    output_str[0] = '\0';
    int share = cfg_share_connection(cfg);
    if (share < 0)
        return NVDS_MSGAPI_ERR;
    if (!share)
        return NVDS_MSGAPI_OK;
    if (max_len < 65)
        return NVDS_MSGAPI_ERR;
    RedisCfg c;
    parse_config(broker_str, cfg, &c);
    gchar *id = g_strdup_printf("%s;%d", c.host, c.port);
    gchar *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
    g_strlcpy(output_str, hex, (gsize)max_len);
    g_free(hex);
    g_free(id);
    cfg_clear(&c);
    return NVDS_MSGAPI_OK;
}

#ifdef MAINSTREAM_HAVE_HIREDIS
#include <hiredis/hiredis.h>
#include <sys/time.h>

typedef struct Pending {
    char *topic;
    uint8_t *payload;
    size_t nbuf;
    nvds_msgapi_send_cb_t cb;
    void *user;
} Pending;

typedef struct RedisConn {
    int kind; /* first: nvds_msgapi.c dispatches on *(int *)handle */
    RedisCfg cfg;
    nvds_msgapi_connect_cb_t connect_cb;
    GMutex pub_mu; /* the command context is shared by send, do_work and subscribe */
    redisContext *pub;
    GMutex q_mu;
    GQueue *queue; /* Pending, from send_async */
    int closing;
    /* subscription: a consumer thread on its own context (DS) */
    GMutex sub_mu;
    GPtrArray *topics; /* stream names */
    redisContext *sub;
    GThread *consumer;
    volatile int stop;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
} RedisConn;

static redisContext *redis_open(const RedisCfg *c)
{
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    redisContext *ctx = redisConnectWithTimeout(c->host, c->port, tv);
    if (!ctx || ctx->err)
        goto fail;
    /* A broker that stops answering fails the call instead of blocking for ever. */
    redisSetTimeout(ctx, tv);
    redisReply *r;
    if (c->password && c->password[0]) {
        r = redisCommand(ctx, "AUTH %s", c->password);
        int ok = r && r->type != REDIS_REPLY_ERROR;
        if (r)
            freeReplyObject(r);
        if (!ok)
            goto fail;
    }
    r = redisCommand(ctx, "PING");
    int ok = r && r->type != REDIS_REPLY_ERROR;
    if (r)
        freeReplyObject(r);
    if (ok)
        return ctx;
fail:
    if (ctx)
        redisFree(ctx);
    return NULL;
}

static void conn_free(RedisConn *r)
{
    if (r->pub)
        redisFree(r->pub);
    g_queue_free(r->queue);
    g_ptr_array_free(r->topics, TRUE);
    g_mutex_clear(&r->pub_mu);
    g_mutex_clear(&r->q_mu);
    g_mutex_clear(&r->sub_mu);
    cfg_clear(&r->cfg);
    g_free(r);
}

NvDsMsgApiHandle msgapi_redis_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path)
{
    RedisConn *r = g_new0(RedisConn, 1);
    r->kind = MSGAPI_KIND_REDIS;
    g_mutex_init(&r->pub_mu);
    g_mutex_init(&r->q_mu);
    g_mutex_init(&r->sub_mu);
    r->queue = g_queue_new();
    r->topics = g_ptr_array_new_with_free_func(g_free);
    parse_config(connection_str, config_path, &r->cfg);
    r->pub = redis_open(&r->cfg);
    if (!r->pub) {
        conn_free(r);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    r->connect_cb = connect_cb;
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)r, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)r;
}

/* XADD on the command context; caller holds pub_mu. */
static NvDsMsgApiErrorType xadd_locked(RedisConn *r, const char *topic, const uint8_t *payload,
                                       size_t nbuf)
{
    redisReply *rep;
    if (r->cfg.stream_size)
        rep = redisCommand(r->pub, "XADD %s MAXLEN ~ %s * %s %b", topic, r->cfg.stream_size,
                           r->cfg.payload_key, payload, nbuf);
    else
        rep = redisCommand(r->pub, "XADD %s * %s %b", topic, r->cfg.payload_key, payload, nbuf);
    if (!rep) {
        /* DS: any send failure is a connection failure. */
        if (r->connect_cb)
            r->connect_cb((NvDsMsgApiHandle)r, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NVDS_MSGAPI_ERR;
    }
    int ok = rep->type != REDIS_REPLY_ERROR;
    freeReplyObject(rep);
    return ok ? NVDS_MSGAPI_OK : NVDS_MSGAPI_ERR;
}

/* DS: a topic and a non-empty payload are required. */
static int send_args_ok(RedisConn *r, const char *topic, const uint8_t *payload, size_t nbuf)
{
    return r && topic && topic[0] && payload && nbuf > 0;
}

NvDsMsgApiErrorType msgapi_redis_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf)
{
    RedisConn *r = (RedisConn *)h;
    if (!send_args_ok(r, topic, payload, nbuf))
        return NVDS_MSGAPI_ERR;
    g_mutex_lock(&r->pub_mu);
    NvDsMsgApiErrorType e = xadd_locked(r, topic, payload, nbuf);
    g_mutex_unlock(&r->pub_mu);
    return e;
}

NvDsMsgApiErrorType msgapi_redis_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf, nvds_msgapi_send_cb_t cb, void *user)
{
    RedisConn *r = (RedisConn *)h;
    if (!send_args_ok(r, topic, payload, nbuf))
        return NVDS_MSGAPI_ERR;
    g_mutex_lock(&r->q_mu);
    if (r->closing) {
        g_mutex_unlock(&r->q_mu);
        return NVDS_MSGAPI_ERR;
    }
    Pending *p = g_new0(Pending, 1);
    p->topic = g_strdup(topic);
    p->payload = g_memdup2(payload, nbuf);
    p->nbuf = nbuf;
    p->cb = cb;
    p->user = user;
    g_queue_push_tail(r->queue, p);
    g_mutex_unlock(&r->q_mu);
    return NVDS_MSGAPI_OK;
}

static void pending_done(Pending *p, NvDsMsgApiErrorType status)
{
    if (p->cb)
        p->cb(p->user, status);
    g_free(p->topic);
    g_free(p->payload);
    g_free(p);
}

/* Sends queued messages until the queue is empty (1) or the deadline passes (0). */
static int flush_queue(RedisConn *r, gint64 deadline)
{
    for (;;) {
        if (deadline && g_get_monotonic_time() > deadline)
            return 0;
        g_mutex_lock(&r->q_mu);
        Pending *p = g_queue_pop_head(r->queue);
        g_mutex_unlock(&r->q_mu);
        if (!p)
            return 1;
        g_mutex_lock(&r->pub_mu);
        NvDsMsgApiErrorType e = xadd_locked(r, p->topic, p->payload, p->nbuf);
        g_mutex_unlock(&r->pub_mu);
        pending_done(p, e);
    }
}

void msgapi_redis_do_work(NvDsMsgApiHandle h)
{
    RedisConn *r = (RedisConn *)h;
    if (r)
        flush_queue(r, 0);
}

/*
 * One XREADGROUP reply (RESP2):
 *   1) 1) "<stream>"
 *      2) 1) 1) "<id>"
 *            2) 1) "<payloadkey>"
 *               2) "<payload>"
 * Delivers and XACKs each entry.
 */
static void consume_reply(RedisConn *r, const redisReply *rep,
                          nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    for (size_t i = 0; i < rep->elements; i++) {
        const redisReply *s = rep->element[i];
        if (s->type != REDIS_REPLY_ARRAY || s->elements < 2 ||
            s->element[0]->type != REDIS_REPLY_STRING || s->element[1]->type != REDIS_REPLY_ARRAY)
            continue;
        const char *stream = s->element[0]->str;
        const redisReply *entries = s->element[1];
        for (size_t k = 0; k < entries->elements; k++) {
            const redisReply *e = entries->element[k];
            if (e->type != REDIS_REPLY_ARRAY || e->elements < 2 ||
                e->element[0]->type != REDIS_REPLY_STRING)
                continue;
            const redisReply *fields = e->element[1];
            if (fields->type == REDIS_REPLY_ARRAY && fields->elements >= 2 &&
                fields->element[1]->type == REDIS_REPLY_STRING)
                cb(NVDS_MSGAPI_OK, fields->element[1]->str, (int)fields->element[1]->len,
                   (char *)stream, user);
            redisReply *ack =
                redisCommand(r->sub, "XACK %s %s %s", stream, r->cfg.group, e->element[0]->str);
            if (ack)
                freeReplyObject(ack);
        }
    }
}

static gpointer consumer_main(gpointer data)
{
    RedisConn *r = data;
    while (!r->stop) {
        /* Copy the stream list: subscribe may add to it while this call blocks. */
        g_mutex_lock(&r->sub_mu);
        guint n = r->topics->len;
        char **argv = g_new0(char *, 9 + 2 * n);
        int argc = 0;
        argv[argc++] = g_strdup("XREADGROUP");
        argv[argc++] = g_strdup("GROUP");
        argv[argc++] = g_strdup(r->cfg.group);
        argv[argc++] = g_strdup(r->cfg.consumer);
        argv[argc++] = g_strdup("BLOCK");
        argv[argc++] = g_strdup("100");
        argv[argc++] = g_strdup("COUNT");
        argv[argc++] = g_strdup("1");
        argv[argc++] = g_strdup("STREAMS");
        for (guint i = 0; i < n; i++)
            argv[argc++] = g_strdup(g_ptr_array_index(r->topics, i));
        for (guint i = 0; i < n; i++)
            argv[argc++] = g_strdup(">"); /* only entries never delivered to this group */
        nvds_msgapi_subscribe_request_cb_t cb = r->sub_cb;
        void *user = r->sub_user;
        g_mutex_unlock(&r->sub_mu);
        redisReply *rep = redisCommandArgv(r->sub, argc, (const char **)argv, NULL);
        for (int i = 0; i < argc; i++)
            g_free(argv[i]);
        g_free(argv);
        if (!rep) {
            /* DS: a consume failure is a connection failure; the context is unusable now. */
            if (!r->stop && r->connect_cb)
                r->connect_cb((NvDsMsgApiHandle)r, NVDS_MSGAPI_EVT_SERVICE_DOWN);
            break;
        }
        if (rep->type == REDIS_REPLY_ARRAY)
            consume_reply(r, rep, cb, user);
        freeReplyObject(rep);
    }
    return NULL;
}

NvDsMsgApiErrorType msgapi_redis_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !cb || num_topics <= 0 || !topics)
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < num_topics; i++)
        if (!topics[i] || !topics[i][0])
            return NVDS_MSGAPI_ERR;
    if (!r->consumer) {
        r->sub = redis_open(&r->cfg);
        if (!r->sub)
            return NVDS_MSGAPI_ERR;
    }
    g_mutex_lock(&r->sub_mu);
    for (int i = 0; i < num_topics; i++) {
        int known = 0;
        for (guint k = 0; k < r->topics->len && !known; k++)
            known = strcmp(g_ptr_array_index(r->topics, k), topics[i]) == 0;
        if (known)
            continue;
        g_mutex_lock(&r->pub_mu);
        /* "$": the group sees only entries added from now on. An existing group
         * (BUSYGROUP) is fine: this consumer joins it. */
        redisReply *rep =
            redisCommand(r->pub, "XGROUP CREATE %s %s $ MKSTREAM", topics[i], r->cfg.group);
        g_mutex_unlock(&r->pub_mu);
        if (rep)
            freeReplyObject(rep);
        g_ptr_array_add(r->topics, g_strdup(topics[i]));
    }
    r->sub_cb = cb;
    r->sub_user = user;
    g_mutex_unlock(&r->sub_mu);
    if (!r->consumer)
        r->consumer = g_thread_new("redis-consumer", consumer_main, r);
    return NVDS_MSGAPI_OK;
}

NvDsMsgApiErrorType msgapi_redis_disconnect(NvDsMsgApiHandle h)
{
    RedisConn *r = (RedisConn *)h;
    if (!r)
        return NVDS_MSGAPI_ERR;
    g_mutex_lock(&r->q_mu);
    r->closing = 1;
    g_mutex_unlock(&r->q_mu);
    if (r->consumer) {
        r->stop = 1;
        g_thread_join(r->consumer);
        redisFree(r->sub);
        for (guint i = 0; i < r->topics->len; i++) {
            redisReply *rep = redisCommand(r->pub, "XGROUP DESTROY %s %s",
                                           (char *)g_ptr_array_index(r->topics, i), r->cfg.group);
            if (rep)
                freeReplyObject(rep);
        }
    }
    gint64 deadline = g_get_monotonic_time() + (gint64)r->cfg.flush_timeout_ms * 1000;
    if (!flush_queue(r, deadline)) {
        Pending *p;
        while ((p = g_queue_pop_head(r->queue)))
            pending_done(p, NVDS_MSGAPI_ERR);
    }
    conn_free(r);
    return NVDS_MSGAPI_OK;
}
#endif
