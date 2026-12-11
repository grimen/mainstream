/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * In-process / file nvds_msgapi adapter (frozen includes/nvds_msgapi.h).
 * connection_str "file:/path" appends to files; otherwise in-memory loopback.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_amqp.h"
#include "msgapi_azure.h"
#include "msgapi_internal.h"
#include "msgapi_kafka.h"
#include "msgapi_mqtt.h"
#include "nvds_msgapi.h"

#include <glib.h>

typedef struct Pending {
    char *topic;
    uint8_t *payload;
    size_t nbuf;
} Pending;

typedef struct Conn {
    int kind;
    char *conn_str;
    char *file_dir;
    nvds_msgapi_connect_cb_t connect_cb;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
    char **topics;
    int ntopics;
    GQueue *q;
} Conn;

/* Only called with a subscription, which has at least one topic. */
static int topic_wanted(Conn *c, const char *topic)
{
    for (int i = 0; i < c->ntopics; i++)
        if (c->topics[i] && topic && strcmp(c->topics[i], topic) == 0)
            return 1;
    return 0;
}

static int has_scheme(const char *s, const char *name)
{
    size_t n;
    if (!s || !name)
        return 0;
    n = strlen(name);
    return g_str_has_prefix(s, name) && s[n] == ':';
}

#if !defined(MAINSTREAM_HAVE_RDKAFKA) || !defined(MAINSTREAM_HAVE_HIREDIS) ||                      \
    !defined(MAINSTREAM_HAVE_RABBITMQ) || !defined(MAINSTREAM_HAVE_MOSQUITTO) ||                   \
    !defined(MAINSTREAM_HAVE_GIO)
static NvDsMsgApiHandle down(nvds_msgapi_connect_cb_t connect_cb)
{
    if (connect_cb)
        connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
    return NULL;
}
#endif

NvDsMsgApiHandle nvds_msgapi_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                     char *config_path)
{
    (void)config_path;
    if (has_scheme(connection_str, "kafka")) {
#ifdef MAINSTREAM_HAVE_RDKAFKA
        return msgapi_kafka_connect(connection_str, connect_cb, config_path);
#else
        return down(connect_cb);
#endif
    }
    if (has_scheme(connection_str, "redis")) {
#ifdef MAINSTREAM_HAVE_HIREDIS
        return msgapi_redis_connect(connection_str, connect_cb, config_path);
#else
        return down(connect_cb);
#endif
    }
    if (has_scheme(connection_str, "amqp")) {
#ifdef MAINSTREAM_HAVE_RABBITMQ
        return msgapi_amqp_connect_config(connection_str, connect_cb, config_path);
#else
        return down(connect_cb);
#endif
    }
    if (has_scheme(connection_str, "mqtt")) {
#ifdef MAINSTREAM_HAVE_MOSQUITTO
        return msgapi_mqtt_connect_config(connection_str, connect_cb, config_path);
#else
        return down(connect_cb);
#endif
    }
    if (msgapi_azure_claims(connection_str, config_path)) {
#ifdef MAINSTREAM_HAVE_GIO
        return msgapi_azure_connect(connection_str, connect_cb, config_path);
#else
        return down(connect_cb); /* no transport in this build; never fake success */
#endif
    }
    Conn *c = g_new0(Conn, 1);
    c->kind = MSGAPI_KIND_MEM;
    c->conn_str = g_strdup(connection_str ? connection_str : "mem:");
    c->q = g_queue_new();
    c->connect_cb = connect_cb;
    if (connection_str && g_str_has_prefix(connection_str, "file:")) {
        const char *p = connection_str + 5;
        if (p[0] == '/' && p[1] == '/')
            p += 2;
        c->file_dir = g_strdup(p);
        g_mkdir_with_parents(c->file_dir, 0755);
    }
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)c, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)c;
}

static NvDsMsgApiErrorType enqueue(Conn *c, char *topic, const uint8_t *payload, size_t nbuf)
{
    if (!c || !payload)
        return NVDS_MSGAPI_ERR;
    Pending *p = g_new0(Pending, 1);
    p->topic = g_strdup(topic ? topic : "");
    p->payload = g_malloc(nbuf ? nbuf : 1);
    if (nbuf)
        memcpy(p->payload, payload, nbuf);
    p->nbuf = nbuf;
    g_queue_push_tail(c->q, p);
    if (c->file_dir) {
        gchar *path = g_build_filename(c->file_dir, p->topic[0] ? p->topic : "default", NULL);
        FILE *f = fopen(path, "ab");
        if (f) {
            fwrite(payload, 1, nbuf, f);
            fputc('\n', f);
            fclose(f);
        }
        g_free(path);
    }
    return NVDS_MSGAPI_OK;
}

static int handle_kind(NvDsMsgApiHandle h)
{
    return h ? *(int *)h : 0;
}

NvDsMsgApiErrorType nvds_msgapi_send(NvDsMsgApiHandle h_ptr, char *topic, const uint8_t *payload,
                                     size_t nbuf)
{
    int kind = handle_kind(h_ptr);
#ifdef MAINSTREAM_HAVE_RDKAFKA
    if (kind == MSGAPI_KIND_KAFKA)
        return msgapi_kafka_send(h_ptr, topic, payload, nbuf);
#endif
#ifdef MAINSTREAM_HAVE_HIREDIS
    if (kind == MSGAPI_KIND_REDIS)
        return msgapi_redis_send(h_ptr, topic, payload, nbuf);
#endif
#ifdef MAINSTREAM_HAVE_RABBITMQ
    if (kind == MSGAPI_KIND_AMQP)
        return msgapi_amqp_send(h_ptr, topic, payload, nbuf);
#endif
#ifdef MAINSTREAM_HAVE_MOSQUITTO
    if (kind == MSGAPI_KIND_MQTT)
        return msgapi_mqtt_send(h_ptr, topic, payload, nbuf);
#endif
#ifdef MAINSTREAM_HAVE_GIO
    if (kind == MSGAPI_KIND_AZURE)
        return msgapi_azure_send(h_ptr, topic, payload, nbuf);
#endif
    (void)kind;
    return enqueue((Conn *)h_ptr, topic, payload, nbuf);
}

NvDsMsgApiErrorType nvds_msgapi_send_async(NvDsMsgApiHandle h_ptr, char *topic,
                                           const uint8_t *payload, size_t nbuf,
                                           nvds_msgapi_send_cb_t send_callback, void *user_ptr)
{
#ifdef MAINSTREAM_HAVE_RDKAFKA
    /* Kafka completes from the delivery report in do_work, not inside this call. */
    if (handle_kind(h_ptr) == MSGAPI_KIND_KAFKA)
        return msgapi_kafka_send_async(h_ptr, topic, payload, nbuf, send_callback, user_ptr);
#endif
#ifdef MAINSTREAM_HAVE_HIREDIS
    /* Redis queues; do_work sends and completes (DS). */
    if (handle_kind(h_ptr) == MSGAPI_KIND_REDIS)
        return msgapi_redis_send_async(h_ptr, topic, payload, nbuf, send_callback, user_ptr);
#endif
#ifdef MAINSTREAM_HAVE_MOSQUITTO
    if (handle_kind(h_ptr) == MSGAPI_KIND_MQTT)
        return msgapi_mqtt_send_async(h_ptr, topic, payload, nbuf, send_callback, user_ptr);
#endif
#ifdef MAINSTREAM_HAVE_GIO
    if (handle_kind(h_ptr) == MSGAPI_KIND_AZURE)
        return msgapi_azure_send_async(h_ptr, topic, payload, nbuf, send_callback, user_ptr);
#endif
    NvDsMsgApiErrorType e = nvds_msgapi_send(h_ptr, topic, payload, nbuf);
    if (send_callback)
        send_callback(user_ptr, e);
    return e;
}

NvDsMsgApiErrorType nvds_msgapi_subscribe(NvDsMsgApiHandle h_ptr, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user_ctx)
{
#ifdef MAINSTREAM_HAVE_RDKAFKA
    if (handle_kind(h_ptr) == MSGAPI_KIND_KAFKA)
        return msgapi_kafka_subscribe(h_ptr, topics, num_topics, cb, user_ctx);
#endif
#ifdef MAINSTREAM_HAVE_HIREDIS
    if (handle_kind(h_ptr) == MSGAPI_KIND_REDIS)
        return msgapi_redis_subscribe(h_ptr, topics, num_topics, cb, user_ctx);
#endif
#ifdef MAINSTREAM_HAVE_RABBITMQ
    if (handle_kind(h_ptr) == MSGAPI_KIND_AMQP)
        return msgapi_amqp_subscribe(h_ptr, topics, num_topics, cb, user_ctx);
#endif
#ifdef MAINSTREAM_HAVE_MOSQUITTO
    if (handle_kind(h_ptr) == MSGAPI_KIND_MQTT)
        return msgapi_mqtt_subscribe(h_ptr, topics, num_topics, cb, user_ctx);
#endif
#ifdef MAINSTREAM_HAVE_GIO
    if (handle_kind(h_ptr) == MSGAPI_KIND_AZURE)
        return msgapi_azure_subscribe(h_ptr, topics, num_topics, cb, user_ctx);
#endif
    Conn *c = (Conn *)h_ptr;
    if (!c || !cb || !topics || num_topics <= 0)
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < c->ntopics; i++)
        g_free(c->topics[i]);
    g_free(c->topics);
    c->ntopics = num_topics;
    c->topics = g_new0(char *, (size_t)c->ntopics + 1);
    for (int i = 0; i < c->ntopics; i++)
        c->topics[i] = g_strdup(topics[i]);
    c->sub_cb = cb;
    c->sub_user = user_ctx;
    return NVDS_MSGAPI_OK;
}

void nvds_msgapi_do_work(NvDsMsgApiHandle h_ptr)
{
#ifdef MAINSTREAM_HAVE_RDKAFKA
    if (handle_kind(h_ptr) == MSGAPI_KIND_KAFKA) {
        msgapi_kafka_do_work(h_ptr);
        return;
    }
#endif
#ifdef MAINSTREAM_HAVE_HIREDIS
    if (handle_kind(h_ptr) == MSGAPI_KIND_REDIS) {
        msgapi_redis_do_work(h_ptr);
        return;
    }
#endif
#ifdef MAINSTREAM_HAVE_RABBITMQ
    if (handle_kind(h_ptr) == MSGAPI_KIND_AMQP) {
        msgapi_amqp_do_work(h_ptr);
        return;
    }
#endif
#ifdef MAINSTREAM_HAVE_MOSQUITTO
    if (handle_kind(h_ptr) == MSGAPI_KIND_MQTT) {
        msgapi_mqtt_do_work(h_ptr);
        return;
    }
#endif
#ifdef MAINSTREAM_HAVE_GIO
    if (handle_kind(h_ptr) == MSGAPI_KIND_AZURE) {
        msgapi_azure_do_work(h_ptr);
        return;
    }
#endif
    Conn *c = (Conn *)h_ptr;
    if (!c)
        return;
    while (!g_queue_is_empty(c->q)) {
        Pending *p = g_queue_pop_head(c->q);
        if (c->sub_cb && topic_wanted(c, p->topic))
            c->sub_cb(NVDS_MSGAPI_OK, p->payload, (int)p->nbuf, p->topic, c->sub_user);
        g_free(p->topic);
        g_free(p->payload);
        g_free(p);
    }
}

NvDsMsgApiErrorType nvds_msgapi_disconnect(NvDsMsgApiHandle h_ptr)
{
#ifdef MAINSTREAM_HAVE_RDKAFKA
    if (handle_kind(h_ptr) == MSGAPI_KIND_KAFKA)
        return msgapi_kafka_disconnect(h_ptr);
#endif
#ifdef MAINSTREAM_HAVE_HIREDIS
    if (handle_kind(h_ptr) == MSGAPI_KIND_REDIS)
        return msgapi_redis_disconnect(h_ptr);
#endif
#ifdef MAINSTREAM_HAVE_RABBITMQ
    if (handle_kind(h_ptr) == MSGAPI_KIND_AMQP)
        return msgapi_amqp_disconnect(h_ptr);
#endif
#ifdef MAINSTREAM_HAVE_MOSQUITTO
    if (handle_kind(h_ptr) == MSGAPI_KIND_MQTT)
        return msgapi_mqtt_disconnect(h_ptr);
#endif
#ifdef MAINSTREAM_HAVE_GIO
    if (handle_kind(h_ptr) == MSGAPI_KIND_AZURE)
        return msgapi_azure_disconnect(h_ptr);
#endif
    Conn *c = (Conn *)h_ptr;
    if (!c)
        return NVDS_MSGAPI_ERR;
    nvds_msgapi_do_work(h_ptr);
    for (int i = 0; i < c->ntopics; i++)
        g_free(c->topics[i]);
    g_free(c->topics);
    g_free(c->conn_str);
    g_free(c->file_dir);
    g_queue_free(c->q);
    g_free(c);
    return NVDS_MSGAPI_OK;
}

char *nvds_msgapi_getversion(void)
{
    return (char *)"1.0";
}

char *nvds_msgapi_get_protocol_name(void)
{
    return (char *)"file";
}

NvDsMsgApiErrorType nvds_msgapi_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                     int max_len)
{
    if (has_scheme(broker_str, "kafka"))
        return msgapi_kafka_connection_signature(broker_str, cfg, output_str, max_len);
    if (has_scheme(broker_str, "mqtt"))
        return msgapi_mqtt_connection_signature(broker_str, cfg, output_str, max_len);
    if (has_scheme(broker_str, "redis"))
        return msgapi_redis_connection_signature(broker_str, cfg, output_str, max_len);
    if (has_scheme(broker_str, "amqp"))
        return msgapi_amqp_connection_signature(broker_str, cfg, output_str, max_len);
    if (msgapi_azure_claims(broker_str, cfg))
        return msgapi_azure_connection_signature(broker_str, cfg, output_str, max_len);
    if (!output_str || max_len <= 0)
        return NVDS_MSGAPI_ERR;
    output_str[0] = '\0';
    return NVDS_MSGAPI_OK;
}
