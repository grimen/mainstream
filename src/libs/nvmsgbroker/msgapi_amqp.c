/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifdef MAINSTREAM_HAVE_RABBITMQ
#include <stddef.h>
#include "msgapi_internal.h"

#if defined(__has_include)
#if __has_include(<rabbitmq-c/amqp.h>)
#define MSGAPI_AMQP_RABBITMQ_C_DIR 1
#endif
#endif
#ifdef MSGAPI_AMQP_RABBITMQ_C_DIR
#include <rabbitmq-c/amqp.h>
#include <rabbitmq-c/tcp_socket.h>
#else
#include <amqp.h>
#include <amqp_tcp_socket.h>
#endif
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <glib.h>

typedef struct AmqpConn {
    int kind;
    amqp_connection_state_t conn;
    char exchange[64];
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
    int subscribed;
} AmqpConn;

static int rpc_ok(amqp_connection_state_t conn)
{
    amqp_rpc_reply_t r = amqp_get_rpc_reply(conn);
    return r.reply_type == AMQP_RESPONSE_NORMAL;
}

static void parse_amqp(const char *s, char *host, size_t hn, int *port, char *user, size_t un,
                       char *pass, size_t pn, char *vhost, size_t vn)
{
    g_strlcpy(host, "127.0.0.1", hn);
    *port = 5672;
    g_strlcpy(user, "guest", un);
    g_strlcpy(pass, "guest", pn);
    g_strlcpy(vhost, "/", vn);

    const char *p = s ? s : "";
    if (g_str_has_prefix(p, "amqp://"))
        p += 7;
    else if (g_str_has_prefix(p, "amqp:"))
        p += 5;

    if (strchr(p, ';')) {
        gchar **parts = g_strsplit(p, ";", 4);
        if (parts[0] && parts[0][0])
            g_strlcpy(host, parts[0], hn);
        if (parts[1] && parts[1][0])
            *port = atoi(parts[1]);
        if (parts[2] && parts[2][0])
            g_strlcpy(user, parts[2], un);
        if (parts[3] && parts[3][0])
            g_strlcpy(pass, parts[3], pn);
        g_strfreev(parts);
    }
    else {
        char buf[512];
        g_strlcpy(buf, p, sizeof buf);
        char *at = strrchr(buf, '@');
        char *rest = buf;
        if (at) {
            *at = '\0';
            rest = at + 1;
            char *colon = strchr(buf, ':');
            if (colon) {
                *colon = '\0';
                g_strlcpy(user, buf, un);
                g_strlcpy(pass, colon + 1, pn);
            }
            else {
                g_strlcpy(user, buf, un);
            }
        }
        char *slash = strchr(rest, '/');
        if (slash) {
            if (slash[1]) {
                vhost[0] = '/';
                g_strlcpy(vhost + 1, slash + 1, vn > 1 ? vn - 1 : 0);
            }
            *slash = '\0';
        }
        char *colon = strrchr(rest, ':');
        if (colon) {
            *colon = '\0';
            *port = atoi(colon + 1);
        }
        if (rest[0])
            g_strlcpy(host, rest, hn);
    }

    const char *eu = getenv("USER_AMQP");
    const char *ep = getenv("PASSWORD_AMQP");
    if (eu && eu[0])
        g_strlcpy(user, eu, un);
    if (ep && ep[0])
        g_strlcpy(pass, ep, pn);
}

static void amqp_drop(amqp_connection_state_t conn)
{
    if (!conn)
        return;
    amqp_channel_close(conn, 1, AMQP_REPLY_SUCCESS);
    amqp_connection_close(conn, AMQP_REPLY_SUCCESS);
    amqp_destroy_connection(conn);
}

NvDsMsgApiHandle msgapi_amqp_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    char host[256], user[64], pass[64], vhost[128];
    int port = 5672;
    parse_amqp(connection_str, host, sizeof host, &port, user, sizeof user, pass, sizeof pass,
               vhost, sizeof vhost);

    amqp_connection_state_t conn = amqp_new_connection();
    amqp_socket_t *sock = amqp_tcp_socket_new(conn);
    if (!sock) {
        amqp_destroy_connection(conn);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    int st = amqp_socket_open_noblock(sock, host, port, &tv);
    if (st != AMQP_STATUS_OK) {
        amqp_destroy_connection(conn);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    amqp_rpc_reply_t login =
        amqp_login(conn, vhost, 0, 131072, 0, AMQP_SASL_METHOD_PLAIN, user, pass);
    if (login.reply_type != AMQP_RESPONSE_NORMAL) {
        amqp_destroy_connection(conn);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    amqp_channel_open(conn, 1);
    if (!rpc_ok(conn)) {
        amqp_drop(conn);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }

    AmqpConn *a = g_new0(AmqpConn, 1);
    a->kind = MSGAPI_KIND_AMQP;
    a->conn = conn;
    g_strlcpy(a->exchange, "amq.topic", sizeof a->exchange);
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)a, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)a;
}

NvDsMsgApiErrorType msgapi_amqp_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                     size_t nbuf)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a || !a->conn || !payload)
        return NVDS_MSGAPI_ERR;
    const char *rk = topic && topic[0] ? topic : "test";
    amqp_bytes_t body = {.len = nbuf, .bytes = (void *)payload};
    int st = amqp_basic_publish(a->conn, 1, amqp_cstring_bytes(a->exchange), amqp_cstring_bytes(rk),
                                0, 0, NULL, body);
    return st == AMQP_STATUS_OK ? NVDS_MSGAPI_OK : NVDS_MSGAPI_ERR;
}

NvDsMsgApiErrorType msgapi_amqp_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a || !a->conn || !cb || num_topics <= 0 || !topics)
        return NVDS_MSGAPI_ERR;
    amqp_queue_declare_ok_t *q =
        amqp_queue_declare(a->conn, 1, amqp_empty_bytes, 0, 0, 1, 1, amqp_empty_table);
    if (!q || !rpc_ok(a->conn))
        return NVDS_MSGAPI_ERR;
    amqp_bytes_t qname = amqp_bytes_malloc_dup(q->queue);
    if (!qname.bytes)
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < num_topics; i++) {
        if (!topics[i]) {
            amqp_bytes_free(qname);
            return NVDS_MSGAPI_ERR;
        }
        amqp_queue_bind(a->conn, 1, qname, amqp_cstring_bytes(a->exchange),
                        amqp_cstring_bytes(topics[i]), amqp_empty_table);
        if (!rpc_ok(a->conn)) {
            amqp_bytes_free(qname);
            return NVDS_MSGAPI_ERR;
        }
    }
    amqp_basic_consume(a->conn, 1, qname, amqp_empty_bytes, 0, 1, 0, amqp_empty_table);
    amqp_bytes_free(qname);
    if (!rpc_ok(a->conn))
        return NVDS_MSGAPI_ERR;
    a->sub_cb = cb;
    a->sub_user = user;
    a->subscribed = 1;
    return NVDS_MSGAPI_OK;
}

void msgapi_amqp_do_work(NvDsMsgApiHandle h)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a || !a->conn || !a->subscribed)
        return;
    int fd = amqp_get_sockfd(a->conn);
    if (fd < 0)
        return;
    for (int i = 0; i < 8; i++) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        if (poll(&pfd, 1, 0) <= 0)
            break;
        amqp_envelope_t env;
        struct timeval tv = {.tv_sec = 0, .tv_usec = 0};
        amqp_maybe_release_buffers(a->conn);
        amqp_rpc_reply_t r = amqp_consume_message(a->conn, &env, &tv, 0);
        if (r.reply_type != AMQP_RESPONSE_NORMAL)
            break;
        if (a->sub_cb) {
            char topic[256];
            size_t n =
                env.routing_key.len < sizeof topic - 1 ? env.routing_key.len : sizeof topic - 1;
            if (env.routing_key.bytes && n)
                memcpy(topic, env.routing_key.bytes, n);
            topic[n] = '\0';
            a->sub_cb(NVDS_MSGAPI_OK, env.message.body.bytes, (int)env.message.body.len, topic,
                      a->sub_user);
        }
        amqp_destroy_envelope(&env);
    }
}

NvDsMsgApiErrorType msgapi_amqp_disconnect(NvDsMsgApiHandle h)
{
    AmqpConn *a = (AmqpConn *)h;
    if (!a)
        return NVDS_MSGAPI_ERR;
    amqp_drop(a->conn);
    g_free(a);
    return NVDS_MSGAPI_OK;
}
#endif
