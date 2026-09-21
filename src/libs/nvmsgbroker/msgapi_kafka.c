/* SPDX-License-Identifier: Apache-2.0 */
#ifdef MAINSTREAM_HAVE_RDKAFKA
#include <stddef.h>
#include "msgapi_internal.h"

#include <librdkafka/rdkafka.h>
#include <string.h>
#include <unistd.h>

#include <glib.h>

typedef struct KafkaConn {
    int kind;
    rd_kafka_t *prod;
    rd_kafka_t *cons;
    char bootstrap[256];
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
} KafkaConn;

static void parse_kafka_bootstrap(const char *s, char *out, size_t n)
{
    /* kafka://host:port  kafka:host:port  host;port;topic */
    const char *p = s;
    if (g_str_has_prefix(s, "kafka://"))
        p = s + 8;
    else if (g_str_has_prefix(s, "kafka:"))
        p = s + 6;
    gchar **parts = g_strsplit(p, ";", 3);
    if (parts[0] && parts[1] && !strchr(parts[0], ':'))
        g_snprintf(out, n, "%s:%s", parts[0], parts[1]);
    else
        g_strlcpy(out, parts[0] ? parts[0] : "localhost:9092", n);
    g_strfreev(parts);
}

NvDsMsgApiHandle msgapi_kafka_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    char bootstrap[256];
    parse_kafka_bootstrap(connection_str ? connection_str : "localhost:9092", bootstrap,
                          sizeof bootstrap);
    char errstr[512];
    rd_kafka_conf_t *conf = rd_kafka_conf_new();
    if (rd_kafka_conf_set(conf, "bootstrap.servers", bootstrap, errstr, sizeof errstr) !=
        RD_KAFKA_CONF_OK) {
        rd_kafka_conf_destroy(conf);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    rd_kafka_conf_set(conf, "socket.timeout.ms", "2000", errstr, sizeof errstr);
    KafkaConn *k = g_new0(KafkaConn, 1);
    k->kind = MSGAPI_KIND_KAFKA;
    g_strlcpy(k->bootstrap, bootstrap, sizeof k->bootstrap);
    k->prod = rd_kafka_new(RD_KAFKA_PRODUCER, conf, errstr, sizeof errstr);
    if (!k->prod) {
        g_free(k);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)k, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)k;
}

NvDsMsgApiErrorType msgapi_kafka_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf)
{
    KafkaConn *k = (KafkaConn *)h;
    if (!k || !k->prod || !payload)
        return NVDS_MSGAPI_ERR;
    rd_kafka_resp_err_t e = rd_kafka_producev(
        k->prod, RD_KAFKA_V_TOPIC(topic ? topic : "test"), RD_KAFKA_V_VALUE((void *)payload, nbuf),
        RD_KAFKA_V_MSGFLAGS(RD_KAFKA_MSG_F_COPY), RD_KAFKA_V_END);
    if (e != RD_KAFKA_RESP_ERR_NO_ERROR)
        return NVDS_MSGAPI_ERR;
    rd_kafka_poll(k->prod, 0);
    /* nvds_msgapi_send is synchronous: wait until the broker has the bytes. */
    if (rd_kafka_flush(k->prod, 2000) != RD_KAFKA_RESP_ERR_NO_ERROR)
        return NVDS_MSGAPI_ERR;
    return NVDS_MSGAPI_OK;
}

NvDsMsgApiErrorType msgapi_kafka_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    KafkaConn *k = (KafkaConn *)h;
    if (!k || !k->prod || !cb || num_topics <= 0)
        return NVDS_MSGAPI_ERR;
    char errstr[512];
    if (k->cons) {
        rd_kafka_consumer_close(k->cons);
        rd_kafka_destroy(k->cons);
        k->cons = NULL;
    }
    rd_kafka_conf_t *conf = rd_kafka_conf_new();
    rd_kafka_conf_set(conf, "bootstrap.servers", k->bootstrap, errstr, sizeof errstr);
    /* Unique group so a leftover consumer does not steal this roundtrip. */
    char gid[96];
    g_snprintf(gid, sizeof gid, "mainstream-nvmsgbroker-%ld-%p", (long)getpid(), (void *)k);
    rd_kafka_conf_set(conf, "group.id", gid, errstr, sizeof errstr);
    rd_kafka_conf_set(conf, "enable.auto.commit", "true", errstr, sizeof errstr);
    rd_kafka_conf_set(conf, "auto.offset.reset", "earliest", errstr, sizeof errstr);
    rd_kafka_conf_set(conf, "allow.auto.create.topics", "true", errstr, sizeof errstr);
    k->cons = rd_kafka_new(RD_KAFKA_CONSUMER, conf, errstr, sizeof errstr);
    if (!k->cons) {
        rd_kafka_conf_destroy(conf);
        return NVDS_MSGAPI_ERR;
    }
    rd_kafka_topic_partition_list_t *list = rd_kafka_topic_partition_list_new(num_topics);
    for (int i = 0; i < num_topics; i++)
        rd_kafka_topic_partition_list_add(list, topics[i], RD_KAFKA_PARTITION_UA);
    if (rd_kafka_subscribe(k->cons, list) != RD_KAFKA_RESP_ERR_NO_ERROR) {
        rd_kafka_topic_partition_list_destroy(list);
        rd_kafka_consumer_close(k->cons);
        rd_kafka_destroy(k->cons);
        k->cons = NULL;
        return NVDS_MSGAPI_ERR;
    }
    rd_kafka_topic_partition_list_destroy(list);
    k->sub_cb = cb;
    k->sub_user = user;
    return NVDS_MSGAPI_OK;
}

void msgapi_kafka_do_work(NvDsMsgApiHandle h)
{
    KafkaConn *k = (KafkaConn *)h;
    if (!k)
        return;
    if (k->prod)
        rd_kafka_poll(k->prod, 0);
    if (k->cons) {
        for (int i = 0; i < 8; i++) {
            rd_kafka_message_t *m = rd_kafka_consumer_poll(k->cons, 0);
            if (!m)
                break;
            if (!m->err && k->sub_cb) {
                const char *tn = m->rkt ? rd_kafka_topic_name(m->rkt) : "";
                k->sub_cb(NVDS_MSGAPI_OK, (void *)m->payload, (int)m->len, (char *)tn, k->sub_user);
            }
            rd_kafka_message_destroy(m);
        }
    }
}

NvDsMsgApiErrorType msgapi_kafka_disconnect(NvDsMsgApiHandle h)
{
    KafkaConn *k = (KafkaConn *)h;
    if (!k)
        return NVDS_MSGAPI_ERR;
    if (k->cons) {
        rd_kafka_consumer_close(k->cons);
        rd_kafka_destroy(k->cons);
    }
    if (k->prod) {
        rd_kafka_flush(k->prod, 1000);
        rd_kafka_destroy(k->prod);
    }
    g_free(k);
    return NVDS_MSGAPI_OK;
}
#endif
