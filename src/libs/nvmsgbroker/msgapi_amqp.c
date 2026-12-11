/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * AMQP protocol adapter (nvds_msgapi, librabbitmq). Contract: DS 9.1 AMQP adaptor
 * README / cfg_amqp.txt (Apache) and includes/nvds_msgapi.h; see msgapi_amqp.h.
 * Config / connection-string / signature code is always compiled (GLib only);
 * the transport below needs MAINSTREAM_HAVE_RABBITMQ.
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_amqp.h"
#include "msgapi_internal.h"

#include <glib.h>

#define AMQP_CFG_GROUP "message-broker"
#define AMQP_ENV_USER "USER_AMQP"
#define AMQP_ENV_PASSWORD "PASSWORD_AMQP"

/* Copy src into a MSGAPI_AMQP_MAX_LEN field; -1 if it does not fit (DS rejects, never truncates).
 */
static int set_field(char *dst, const char *src)
{
    return g_strlcpy(dst, src ? src : "", MSGAPI_AMQP_MAX_LEN) < MSGAPI_AMQP_MAX_LEN ? 0 : -1;
}

/* Strict decimal integer in [lo, hi], surrounding whitespace allowed. */
static int parse_int(const char *s, gint64 lo, gint64 hi, int *out)
{
    gchar *t = g_strstrip(g_strdup(s));
    gint64 v = 0;
    gboolean ok = t[0] && g_ascii_string_to_signed(t, 10, lo, hi, &v, NULL);
    g_free(t);
    if (!ok)
        return -1;
    *out = (int)v;
    return 0;
}

/* Credentials seen in the config file (the DS host;port[;user] rules need them apart). */
typedef struct CfgCreds {
    char user[MSGAPI_AMQP_MAX_LEN];
    char pass[MSGAPI_AMQP_MAX_LEN];
} CfgCreds;

static int load_cfg(const char *path, MsgapiAmqpConfig *out, CfgCreds *cr)
{
    GKeyFile *kf = g_key_file_new();
    gchar **keys = NULL;
    int rc = -1;

    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
        goto done;
    keys = g_key_file_get_keys(kf, AMQP_CFG_GROUP, NULL, NULL);
    if (!keys)
        goto done;
    for (gchar **k = keys; *k; k++) {
        gchar *raw = g_key_file_get_string(kf, AMQP_CFG_GROUP, *k, NULL);
        const char *v = raw ? g_strstrip(raw) : "";
        int bad = 0;
        if (!strcmp(*k, "hostname"))
            bad = set_field(out->host, v);
        else if (!strcmp(*k, "port"))
            bad = parse_int(v, 1, 65535, &out->port);
        else if (!strcmp(*k, "username"))
            bad = set_field(cr->user, v);
        else if (!strcmp(*k, "password"))
            bad = set_field(cr->pass, v);
        else if (!strcmp(*k, "exchange"))
            bad = set_field(out->exchange, v);
        else if (!strcmp(*k, "topic"))
            bad = set_field(out->topic, v);
        else if (!strcmp(*k, "amqp-framesize"))
            bad = parse_int(v, 0, G_MAXINT32, &out->frame_size);
        else if (!strcmp(*k, "amqp-heartbeat"))
            bad = parse_int(v, 0, 65535, &out->heartbeat);
        else if (!strcmp(*k, "share-connection"))
            out->share_connection = strcmp(v, "1") == 0;
        g_free(raw);
        if (bad)
            goto done;
    }
    rc = 0;
done:
    g_strfreev(keys);
    g_key_file_free(kf);
    return rc;
}

/* Percent-decode a URI component into a MSGAPI_AMQP_MAX_LEN field (RabbitMQ AMQP URI spec). */
static int set_decoded(char *dst, const char *src)
{
    gchar *d = g_uri_unescape_string(src, NULL);
    int bad = !d || set_field(dst, d);
    g_free(d);
    return bad ? -1 : 0;
}

/* mainstream extension: [user[:pass]@]host[:port][/vhost] (after the amqp:// prefix).
 * RabbitMQ AMQP URI spec: userinfo and vhost are percent-decoded; the vhost is the path
 * without its leading '/', so "/%2f" is the default vhost "/". */
static int parse_uri(const char *s, MsgapiAmqpConfig *out)
{
    gchar *buf = g_strdup(s);
    char *rest = buf;
    int rc = -1;
    char *at = strrchr(buf, '@');
    if (at) {
        *at = '\0';
        rest = at + 1;
        char *colon = strchr(buf, ':');
        if (colon) {
            *colon = '\0';
            if (set_decoded(out->password, colon + 1))
                goto done;
        }
        if (set_decoded(out->username, buf))
            goto done;
    }
    char *slash = strchr(rest, '/');
    if (slash) {
        if (slash[1] && set_decoded(out->vhost, slash + 1))
            goto done;
        *slash = '\0';
    }
    char *colon = strrchr(rest, ':');
    if (colon) {
        *colon = '\0';
        if (parse_int(colon + 1, 1, 65535, &out->port))
            goto done;
    }
    if (rest[0] && set_field(out->host, rest))
        goto done;
    rc = 0;
done:
    g_free(buf);
    return rc;
}

/* DS forms: host;port;username;password | host;port;username | host;port */
static int parse_ds_conn(const char *s, const CfgCreds *cr, MsgapiAmqpConfig *out)
{
    const char *env_user = g_getenv(AMQP_ENV_USER);
    const char *env_pass = g_getenv(AMQP_ENV_PASSWORD);
    gchar **f = g_strsplit(s, ";", -1);
    guint n = g_strv_length(f);
    int rc = -1;

    if (n < 2 || n > 4 || !f[0][0])
        goto done;
    if (set_field(out->host, f[0]) || parse_int(f[1], 1, 65535, &out->port))
        goto done;
    if (n == 4) {
        if (set_field(out->username, f[2]) || set_field(out->password, f[3]))
            goto done;
    }
    else if (n == 3) {
        if (!cr->pass[0] && !env_pass)
            goto done;
        if (set_field(out->username, f[2]) || set_field(out->password, cr->pass))
            goto done;
    }
    else {
        if ((!cr->pass[0] || !cr->user[0]) && (!env_pass || !env_user))
            goto done;
        /* load_cfg stored both through set_field, so they fit. */
        g_strlcpy(out->username, cr->user, sizeof out->username);
        g_strlcpy(out->password, cr->pass, sizeof out->password);
    }
    rc = 0;
done:
    g_strfreev(f);
    return rc;
}

int msgapi_amqp_parse_config(const char *connection_str, const char *config_path,
                             MsgapiAmqpConfig *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof *out);
    g_strlcpy(out->host, "localhost", sizeof out->host);
    out->port = MSGAPI_AMQP_DEFAULT_PORT;
    g_strlcpy(out->vhost, "/", sizeof out->vhost);
    g_strlcpy(out->exchange, MSGAPI_AMQP_DEFAULT_EXCHANGE, sizeof out->exchange);
    g_strlcpy(out->topic, MSGAPI_AMQP_DEFAULT_TOPIC, sizeof out->topic);
    out->frame_size = MSGAPI_AMQP_DEFAULT_FRAMESIZE;
    out->heartbeat = MSGAPI_AMQP_DEFAULT_HEARTBEAT;

    CfgCreds cr = {{0}, {0}};
    if (config_path && config_path[0] && load_cfg(config_path, out, &cr))
        return -1;

    const char *p = connection_str ? connection_str : "";
    if (g_str_has_prefix(p, "amqp://"))
        p += 7;
    else if (g_str_has_prefix(p, "amqp:"))
        p += 5;

    if (strchr(p, ';')) {
        if (parse_ds_conn(p, &cr, out))
            return -1;
    }
    else {
        /* cfg-only (empty string) or URI form: cfg credentials, else guest/guest. */
        g_strlcpy(out->username, cr.user[0] ? cr.user : "guest", sizeof out->username);
        g_strlcpy(out->password, cr.pass[0] ? cr.pass : "guest", sizeof out->password);
        if (p[0] && parse_uri(p, out))
            return -1;
    }

    /* DS: the environment overrides credentials from every other source. */
    const char *env_user = g_getenv(AMQP_ENV_USER);
    const char *env_pass = g_getenv(AMQP_ENV_PASSWORD);
    if (env_user && set_field(out->username, env_user))
        return -1;
    if (env_pass && set_field(out->password, env_pass))
        return -1;
    return 0;
}

const char *msgapi_amqp_resolve_topic(const MsgapiAmqpConfig *cfg, const char *topic)
{
    if (topic && topic[0] && strlen(topic) < MSGAPI_AMQP_MAX_LEN)
        return topic;
    return cfg ? cfg->topic : MSGAPI_AMQP_DEFAULT_TOPIC;
}

/* share-connection lookup: -1 cfg unusable, else 0/1. */
static int cfg_share_connection(const char *path)
{
    GKeyFile *kf = g_key_file_new();
    int rc = -1;
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL) &&
        g_key_file_has_group(kf, AMQP_CFG_GROUP)) {
        gchar *v = g_key_file_get_string(kf, AMQP_CFG_GROUP, "share-connection", NULL);
        rc = v && strcmp(g_strstrip(v), "1") == 0;
        g_free(v);
    }
    g_key_file_free(kf);
    return rc;
}

NvDsMsgApiErrorType msgapi_amqp_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                     int max_len)
{
    if (!output_str || max_len <= 0)
        return NVDS_MSGAPI_ERR;
    output_str[0] = '\0';
    if (!cfg || !cfg[0])
        return NVDS_MSGAPI_ERR;
    int share = cfg_share_connection(cfg);
    if (share < 0)
        return NVDS_MSGAPI_ERR;
    if (!share)
        return NVDS_MSGAPI_OK;
    if (max_len < MSGAPI_AMQP_SIGNATURE_LEN)
        return NVDS_MSGAPI_ERR;

    MsgapiAmqpConfig c;
    if (msgapi_amqp_parse_config(broker_str, cfg, &c))
        return NVDS_MSGAPI_ERR;
    /* Everything that identifies the broker session; exchange/topic are per-message. */
    gchar *id = g_strdup_printf("%s;%d;%s;%s;%s", c.host, c.port, c.username, c.password, c.vhost);
    gchar *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
    g_free(id);
    g_strlcpy(output_str, hex, (gsize)max_len);
    g_free(hex);
    return NVDS_MSGAPI_OK;
}

#ifdef MAINSTREAM_HAVE_RABBITMQ
#if defined(__has_include)
#if __has_include(<rabbitmq-c/amqp.h>)
#define MSGAPI_AMQP_RABBITMQ_C_DIR 1
#endif
#endif
#ifdef MSGAPI_AMQP_RABBITMQ_C_DIR
#include <rabbitmq-c/amqp.h>
#include <rabbitmq-c/framing.h>
#include <rabbitmq-c/tcp_socket.h>
#else
#include <amqp.h>
#include <amqp_framing.h>
#include <amqp_tcp_socket.h>
#endif
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>

typedef struct AmqpConn {
    int kind; /* first: nvds_msgapi.c dispatches on *(int *)handle */
    amqp_connection_state_t conn;
    MsgapiAmqpConfig cfg;
    nvds_msgapi_connect_cb_t connect_cb;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
    int subscribed;
    int down; /* do_work has reported SERVICE_DOWN */
    /* A librabbitmq connection is not thread-safe; send (streaming thread) and do_work
     * (broker thread) share this one. */
    GMutex io;
    /* amqp-heartbeat > 0: librabbitmq writes with no deadline, so a broker that stops
     * reading blocks a publish for ever. The watchdog shuts the socket down once a call
     * has been blocked for two heartbeat intervals; the call then fails. */
    GThread *wd;
    GMutex wd_mu;
    GCond wd_cv;
    gint64 wd_deadline; /* 0: no call in progress */
    int wd_fd;
    int wd_quit;
} AmqpConn;

static gpointer watchdog_main(gpointer data)
{
    AmqpConn *a = data;
    g_mutex_lock(&a->wd_mu);
    while (!a->wd_quit) {
        if (!a->wd_deadline) {
            g_cond_wait(&a->wd_cv, &a->wd_mu);
            continue;
        }
        if (g_get_monotonic_time() < a->wd_deadline) {
            g_cond_wait_until(&a->wd_cv, &a->wd_mu, a->wd_deadline);
            continue;
        }
        /* AMQP 0-9-1 4.2.7: no traffic for two heartbeat intervals means the peer is
         * gone. The blocked poll()/send() inside librabbitmq now returns an error. */
        shutdown(a->wd_fd, SHUT_RDWR);
        a->wd_deadline = 0;
    }
    g_mutex_unlock(&a->wd_mu);
    return NULL;
}

/* Serialize a librabbitmq call and, with heartbeats, bound how long it may block. */
static void io_begin(AmqpConn *a)
{
    g_mutex_lock(&a->io);
    if (!a->wd)
        return;
    g_mutex_lock(&a->wd_mu);
    a->wd_fd = amqp_get_sockfd(a->conn);
    a->wd_deadline = g_get_monotonic_time() + (gint64)a->cfg.heartbeat * 2 * G_USEC_PER_SEC;
    g_cond_signal(&a->wd_cv);
    g_mutex_unlock(&a->wd_mu);
}

static void io_end(AmqpConn *a)
{
    if (a->wd) {
        g_mutex_lock(&a->wd_mu);
        a->wd_deadline = 0;
        g_mutex_unlock(&a->wd_mu);
    }
    g_mutex_unlock(&a->io);
}

/* librabbitmq statuses that mean the broker connection is gone. */
static int status_lost(int st)
{
    return st == AMQP_STATUS_CONNECTION_CLOSED || st == AMQP_STATUS_SOCKET_ERROR ||
           st == AMQP_STATUS_SOCKET_CLOSED || st == AMQP_STATUS_HEARTBEAT_TIMEOUT;
}

/* do_work found the connection gone: report it; do_work does nothing after this. */
static void report_down(AmqpConn *a)
{
    a->down = 1;
    if (a->connect_cb)
        a->connect_cb((NvDsMsgApiHandle)a, NVDS_MSGAPI_EVT_SERVICE_DOWN);
}

static int rpc_ok(amqp_connection_state_t conn)
{
    amqp_rpc_reply_t r = amqp_get_rpc_reply(conn);
    return r.reply_type == AMQP_RESPONSE_NORMAL;
}

static void amqp_drop(amqp_connection_state_t conn)
{
    amqp_channel_close(conn, 1, AMQP_REPLY_SUCCESS);
    amqp_connection_close(conn, AMQP_REPLY_SUCCESS);
    amqp_destroy_connection(conn);
}

static NvDsMsgApiHandle connect_fail(AmqpConn *a, nvds_msgapi_connect_cb_t connect_cb)
{
    g_free(a);
    if (connect_cb)
        connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
    return NULL;
}

NvDsMsgApiHandle msgapi_amqp_connect_config(char *connection_str,
                                            nvds_msgapi_connect_cb_t connect_cb, char *config_path)
{
    AmqpConn *a = g_new0(AmqpConn, 1);
    if (msgapi_amqp_parse_config(connection_str, config_path, &a->cfg))
        return connect_fail(a, connect_cb);

    amqp_connection_state_t conn = amqp_new_connection();
    amqp_socket_t *sock = conn ? amqp_tcp_socket_new(conn) : NULL;
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    if (!sock || amqp_socket_open_noblock(sock, a->cfg.host, a->cfg.port, &tv) != AMQP_STATUS_OK) {
        if (conn)
            amqp_destroy_connection(conn);
        return connect_fail(a, connect_cb);
    }
    amqp_rpc_reply_t login = amqp_login(conn, a->cfg.vhost, 0, a->cfg.frame_size, a->cfg.heartbeat,
                                        AMQP_SASL_METHOD_PLAIN, a->cfg.username, a->cfg.password);
    if (login.reply_type != AMQP_RESPONSE_NORMAL) {
        amqp_destroy_connection(conn);
        return connect_fail(a, connect_cb);
    }
    amqp_channel_open(conn, 1);
    if (!rpc_ok(conn)) {
        amqp_drop(conn);
        return connect_fail(a, connect_cb);
    }

    a->kind = MSGAPI_KIND_AMQP;
    a->conn = conn;
    a->connect_cb = connect_cb;
    g_mutex_init(&a->io);
    if (a->cfg.heartbeat > 0) {
        g_mutex_init(&a->wd_mu);
        g_cond_init(&a->wd_cv);
        a->wd = g_thread_new("amqp-watchdog", watchdog_main, a);
    }
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)a, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)a;
}

NvDsMsgApiHandle msgapi_amqp_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    return msgapi_amqp_connect_config(connection_str, connect_cb, NULL);
}

NvDsMsgApiErrorType msgapi_amqp_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                     size_t nbuf)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a || !a->conn || !payload)
        return NVDS_MSGAPI_ERR;
    const char *rk = msgapi_amqp_resolve_topic(&a->cfg, topic);
    amqp_basic_properties_t props;
    memset(&props, 0, sizeof props);
    props._flags = AMQP_BASIC_CONTENT_TYPE_FLAG | AMQP_BASIC_DELIVERY_MODE_FLAG;
    props.content_type = amqp_cstring_bytes("text/plain");
    props.delivery_mode = 2; /* persistent */
    amqp_bytes_t body = {.len = nbuf, .bytes = (void *)payload};
    io_begin(a);
    int st = amqp_basic_publish(a->conn, 1, amqp_cstring_bytes(a->cfg.exchange),
                                amqp_cstring_bytes(rk), 0, 0, &props, body);
    io_end(a);
    if (st == AMQP_STATUS_OK)
        return NVDS_MSGAPI_OK;
    if (a->connect_cb && status_lost(st))
        a->connect_cb(h, NVDS_MSGAPI_EVT_SERVICE_DOWN);
    return NVDS_MSGAPI_ERR;
}

static NvDsMsgApiErrorType subscribe_locked(AmqpConn *a, char **topics, int num_topics);

NvDsMsgApiErrorType msgapi_amqp_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a || !a->conn || !cb || num_topics <= 0 || !topics)
        return NVDS_MSGAPI_ERR;
    if (a->subscribed) /* DS: one subscription per connection */
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < num_topics; i++)
        if (!topics[i])
            return NVDS_MSGAPI_ERR;
    io_begin(a);
    NvDsMsgApiErrorType rc = subscribe_locked(a, topics, num_topics);
    io_end(a);
    if (rc != NVDS_MSGAPI_OK)
        return rc;
    a->sub_cb = cb;
    a->sub_user = user;
    a->subscribed = 1;
    return NVDS_MSGAPI_OK;
}

static NvDsMsgApiErrorType subscribe_locked(AmqpConn *a, char **topics, int num_topics)
{
    amqp_queue_declare_ok_t *q =
        amqp_queue_declare(a->conn, 1, amqp_empty_bytes, 0, 0, 1, 1, amqp_empty_table);
    if (!q || !rpc_ok(a->conn))
        return NVDS_MSGAPI_ERR;
    amqp_bytes_t qname = amqp_bytes_malloc_dup(q->queue);
    if (!qname.bytes)
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < num_topics; i++) {
        amqp_queue_bind(a->conn, 1, qname, amqp_cstring_bytes(a->cfg.exchange),
                        amqp_cstring_bytes(topics[i]), amqp_empty_table);
        if (!rpc_ok(a->conn)) {
            amqp_bytes_free(qname);
            return NVDS_MSGAPI_ERR;
        }
    }
    amqp_basic_consume(a->conn, 1, qname, amqp_empty_bytes, 0, 1, 0, amqp_empty_table);
    amqp_bytes_free(qname);
    return rpc_ok(a->conn) ? NVDS_MSGAPI_OK : NVDS_MSGAPI_ERR;
}

static void deliver_envelope(AmqpConn *a, amqp_envelope_t *env)
{
    if (a->sub_cb) {
        char topic[MSGAPI_AMQP_MAX_LEN];
        size_t n =
            env->routing_key.len < sizeof topic - 1 ? env->routing_key.len : sizeof topic - 1;
        if (env->routing_key.bytes && n)
            memcpy(topic, env->routing_key.bytes, n);
        topic[n] = '\0';
        a->sub_cb(NVDS_MSGAPI_OK, env->message.body.bytes, (int)env->message.body.len, topic,
                  a->sub_user);
    }
    amqp_destroy_envelope(env);
}

/* One step of reading; 0 when there is nothing more to do now. */
static int work_step(AmqpConn *a)
{
    struct timeval tv = {.tv_sec = 0, .tv_usec = 0};
    amqp_maybe_release_buffers(a->conn);
    if (a->subscribed) {
        amqp_envelope_t env;
        amqp_rpc_reply_t r = amqp_consume_message(a->conn, &env, &tv, 0);
        if (r.reply_type == AMQP_RESPONSE_NORMAL) {
            deliver_envelope(a, &env);
            return 1;
        }
        if (r.reply_type != AMQP_RESPONSE_LIBRARY_EXCEPTION ||
            r.library_error != AMQP_STATUS_UNEXPECTED_STATE) {
            if (r.reply_type == AMQP_RESPONSE_LIBRARY_EXCEPTION && status_lost(r.library_error))
                report_down(a);
            return 0;
        }
        /* Not a delivery: librabbitmq put the frame back; take it below. */
    }
    /* Also services heartbeats: sends ours when due, fails once the broker's are missed. */
    amqp_frame_t f;
    int st = amqp_simple_wait_frame_noblock(a->conn, &f, &tv);
    if (st != AMQP_STATUS_OK) {
        if (status_lost(st))
            report_down(a);
        return 0;
    }
    if (f.frame_type == AMQP_FRAME_METHOD && (f.payload.method.id == AMQP_CONNECTION_CLOSE_METHOD ||
                                              f.payload.method.id == AMQP_CHANNEL_CLOSE_METHOD)) {
        report_down(a);
        return 0;
    }
    return 1; /* any other frame has no meaning for this client: dropped */
}

void msgapi_amqp_do_work(NvDsMsgApiHandle h)
{
    AmqpConn *a = (AmqpConn *)h;
    /* Without heartbeats an unsubscribed connection has nothing to read. */
    if (!a || !a->conn || a->down || (!a->subscribed && !a->wd))
        return;
    int fd = amqp_get_sockfd(a->conn);
    if (fd < 0)
        return;
    io_begin(a);
    for (int i = 0; i < 8; i++) {
        /* Without heartbeats, skip the library when nothing is readable. Frames
         * librabbitmq has already buffered are invisible to poll(). */
        if (!a->wd && !amqp_frames_enqueued(a->conn) && !amqp_data_in_buffer(a->conn)) {
            struct pollfd pfd = {.fd = fd, .events = POLLIN};
            if (poll(&pfd, 1, 0) <= 0)
                break;
        }
        if (!work_step(a))
            break;
    }
    io_end(a);
}

NvDsMsgApiErrorType msgapi_amqp_disconnect(NvDsMsgApiHandle h)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a)
        return NVDS_MSGAPI_ERR;
    io_begin(a); /* the close handshake is bounded too */
    amqp_drop(a->conn);
    io_end(a);
    if (a->wd) {
        g_mutex_lock(&a->wd_mu);
        a->wd_quit = 1;
        g_cond_signal(&a->wd_cv);
        g_mutex_unlock(&a->wd_mu);
        g_thread_join(a->wd);
        g_cond_clear(&a->wd_cv);
        g_mutex_clear(&a->wd_mu);
    }
    g_mutex_clear(&a->io);
    g_free(a);
    return NVDS_MSGAPI_OK;
}
#endif
