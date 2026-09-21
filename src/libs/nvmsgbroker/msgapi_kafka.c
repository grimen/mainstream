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
    char *proto_cfg;
    char *producer_cfg;
    char *consumer_cfg;
    char *group_id;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
} KafkaConn;

static void kafka_free(KafkaConn *k)
{
    if (!k)
        return;
    g_free(k->proto_cfg);
    g_free(k->producer_cfg);
    g_free(k->consumer_cfg);
    g_free(k->group_id);
    g_free(k);
}

static NvDsMsgApiHandle kafka_down(KafkaConn *k, nvds_msgapi_connect_cb_t connect_cb)
{
    kafka_free(k);
    if (connect_cb)
        connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
    return NULL;
}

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

/* proto-cfg = "k=v;k2=v2" as in Security_Setup.md / cfg_kafka.txt. */
static int apply_proto_cfg(rd_kafka_conf_t *conf, const char *cfg, char *errstr, size_t errlen)
{
    if (!cfg || !cfg[0])
        return 0;
    gchar **pairs = g_strsplit(cfg, ";", 0);
    for (gchar **p = pairs; *p; p++) {
        g_strstrip(*p);
        if (!(*p)[0])
            continue;
        char *eq = strchr(*p, '=');
        if (!eq || eq == *p) {
            g_snprintf(errstr, errlen, "proto-cfg entry missing key=");
            g_strfreev(pairs);
            return -1;
        }
        *eq = '\0';
        g_strstrip(*p);
        g_strstrip(eq + 1);
        if (rd_kafka_conf_set(conf, *p, eq + 1, errstr, errlen) != RD_KAFKA_CONF_OK) {
            g_strfreev(pairs);
            return -1;
        }
    }
    g_strfreev(pairs);
    return 0;
}

static char *dup_cfg_value(GKeyFile *kf, const char *key)
{
    if (!g_key_file_has_key(kf, "message-broker", key, NULL))
        return NULL;
    gchar *raw = g_key_file_get_string(kf, "message-broker", key, NULL);
    if (!raw)
        return NULL;
    g_strstrip(raw);
    char *out;
    size_t n = strlen(raw);
    if (n >= 2 && raw[0] == '"' && raw[n - 1] == '"') {
        raw[n - 1] = '\0';
        out = g_strdup(raw + 1);
        g_strstrip(out);
    }
    else {
        out = g_strdup(raw);
    }
    g_free(raw);
    if (out && !out[0]) {
        g_free(out);
        return NULL;
    }
    return out;
}

static int load_message_broker_cfg(KafkaConn *k, const char *path, char *errstr, size_t errlen)
{
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        g_snprintf(errstr, errlen, "%s", err ? err->message : "config load failed");
        g_clear_error(&err);
        g_key_file_free(kf);
        return -1;
    }
    if (!g_key_file_has_group(kf, "message-broker")) {
        g_key_file_free(kf);
        g_snprintf(errstr, errlen, "missing [message-broker]");
        return -1;
    }
    k->proto_cfg = dup_cfg_value(kf, "proto-cfg");
    k->producer_cfg = dup_cfg_value(kf, "producer-proto-cfg");
    k->consumer_cfg = dup_cfg_value(kf, "consumer-proto-cfg");
    k->group_id = dup_cfg_value(kf, "consumer-group-id");
    g_key_file_free(kf);
    return 0;
}

static rd_kafka_conf_t *kafka_new_conf(KafkaConn *k, int consumer, char *errstr, size_t errlen)
{
    rd_kafka_conf_t *conf = rd_kafka_conf_new();
    if (rd_kafka_conf_set(conf, "bootstrap.servers", k->bootstrap, errstr, errlen) !=
        RD_KAFKA_CONF_OK) {
        rd_kafka_conf_destroy(conf);
        return NULL;
    }
    rd_kafka_conf_set(conf, "socket.timeout.ms", "2000", errstr, errlen);
    if (apply_proto_cfg(conf, k->proto_cfg, errstr, errlen) != 0) {
        rd_kafka_conf_destroy(conf);
        return NULL;
    }
    if (consumer) {
        if (apply_proto_cfg(conf, k->consumer_cfg, errstr, errlen) != 0) {
            rd_kafka_conf_destroy(conf);
            return NULL;
        }
        char gid[96];
        const char *group = k->group_id;
        /* Unique group so a leftover consumer does not steal this roundtrip. */
        if (!group || !group[0]) {
            g_snprintf(gid, sizeof gid, "mainstream-nvmsgbroker-%ld-%p", (long)getpid(), (void *)k);
            group = gid;
        }
        rd_kafka_conf_set(conf, "group.id", group, errstr, errlen);
        rd_kafka_conf_set(conf, "enable.auto.commit", "true", errstr, errlen);
        rd_kafka_conf_set(conf, "auto.offset.reset", "earliest", errstr, errlen);
        rd_kafka_conf_set(conf, "allow.auto.create.topics", "true", errstr, errlen);
    }
    else if (apply_proto_cfg(conf, k->producer_cfg, errstr, errlen) != 0) {
        rd_kafka_conf_destroy(conf);
        return NULL;
    }
    return conf;
}

NvDsMsgApiHandle msgapi_kafka_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path)
{
    char errstr[512];
    KafkaConn *k = g_new0(KafkaConn, 1);
    k->kind = MSGAPI_KIND_KAFKA;
    parse_kafka_bootstrap(connection_str ? connection_str : "localhost:9092", k->bootstrap,
                          sizeof k->bootstrap);
    if (config_path && config_path[0] &&
        load_message_broker_cfg(k, config_path, errstr, sizeof errstr) != 0)
        return kafka_down(k, connect_cb);
    rd_kafka_conf_t *conf = kafka_new_conf(k, 0, errstr, sizeof errstr);
    if (!conf)
        return kafka_down(k, connect_cb);
    k->prod = rd_kafka_new(RD_KAFKA_PRODUCER, conf, errstr, sizeof errstr);
    if (!k->prod) {
        rd_kafka_conf_destroy(conf);
        return kafka_down(k, connect_cb);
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
    rd_kafka_conf_t *conf = kafka_new_conf(k, 1, errstr, sizeof errstr);
    if (!conf)
        return NVDS_MSGAPI_ERR;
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
    kafka_free(k);
    return NVDS_MSGAPI_OK;
}
#endif
