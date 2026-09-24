/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Kafka adapter: connection-string / [message-broker] config resolution, the
 * librdkafka properties applied to the producer and consumer, the partition key
 * taken from a JSON payload, and the connection signature (#383). Always compiled
 * (GLib only), so it is testable without librdkafka. The transport in msgapi_kafka.c
 * needs librdkafka.
 *
 * Contract (DS 9.1 Kafka protocol adaptor, Apache README / cfg_kafka.txt /
 * Security_Setup.md, includes/nvds_msgapi.h):
 *   connection string  host;port | host;port;topic (the topic field is ignored).
 *                      A "kafka:" / "kafka://" prefix is accepted. More than two ';',
 *                      an empty host or a port outside 1..65535 is an error.
 *                      mainstream extension: a string with no ';' is passed through
 *                      as the librdkafka bootstrap.servers list (kafka://h1:9092,h2:9092).
 *   [message-broker]   proto-cfg producer-proto-cfg consumer-proto-cfg partition-key
 *                      consumer-group-id share-connection
 *   *proto-cfg         "k=v;k2=v2" and must be double-quoted. An empty value
 *                      (key absent, or the value "") means none. Each non-empty entry
 *                      needs a non-empty key before the first '='. The value runs up
 *                      to the next ';', so it may contain '='. proto-cfg applies to
 *                      producer and consumer (security.protocol, sasl.*, ssl.*, ...).
 *                      producer-proto-cfg applies to the producer only and
 *                      consumer-proto-cfg to the consumer only. Later settings win.
 *   defaults           consumer group test-consumer-group, partition key sensor.id
 *   field length       every config value < MSGAPI_KAFKA_MAX_FIELD_LEN, else error
 *   config_path        NULL or "" = no file. Otherwise it must load and contain
 *                      [message-broker].
 */
#ifndef MSGAPI_KAFKA_H
#define MSGAPI_KAFKA_H
#include <stddef.h>
#include "nvds_msgapi.h"

#include <glib.h>

#define MSGAPI_KAFKA_MAX_FIELD_LEN 1024
#define MSGAPI_KAFKA_DEFAULT_CONSUMER_GROUP "test-consumer-group"
#define MSGAPI_KAFKA_DEFAULT_PARTITION_KEY "sensor.id"
/* hex SHA-256 + NUL */
#define MSGAPI_KAFKA_SIGNATURE_LEN 65

typedef struct MsgapiKafkaConfig {
    char brokers[MSGAPI_KAFKA_MAX_FIELD_LEN]; /* librdkafka bootstrap.servers */
    char proto_cfg[MSGAPI_KAFKA_MAX_FIELD_LEN];
    char producer_cfg[MSGAPI_KAFKA_MAX_FIELD_LEN];
    char consumer_cfg[MSGAPI_KAFKA_MAX_FIELD_LEN];
    char partition_key[MSGAPI_KAFKA_MAX_FIELD_LEN];
    char consumer_group[MSGAPI_KAFKA_MAX_FIELD_LEN];
    int share_connection;
} MsgapiKafkaConfig;

/* Resolve connection_str + optional config_path into *out. The three *proto-cfg
 * strings are stored without their quotes. Returns 0 on success, -1 on any parse
 * or validation error (including a malformed *proto-cfg entry). */
int msgapi_kafka_parse_config(const char *connection_str, const char *config_path,
                              MsgapiKafkaConfig *out);

/* The librdkafka properties the adapter sets, in order, as a NULL-terminated
 * {key0, value0, key1, value1, ...} vector (g_strfreev it). consumer = 0 gives the
 * producer, consumer != 0 the consumer. Producer: bootstrap.servers, then proto-cfg,
 * then producer-proto-cfg. Consumer: bootstrap.servers, group.id,
 * auto.offset.reset=earliest, allow.auto.create.topics=true, then proto-cfg, then
 * consumer-proto-cfg. NULL on a malformed entry. */
gchar **msgapi_kafka_conf_pairs(const MsgapiKafkaConfig *cfg, int consumer);

/* The message key for a send: the string value at the dotted path (e.g.
 * "sensor.id" -> {"sensor":{"id":"..."}}) of the JSON document in payload[0..len).
 * NULL (no key, so the default partitioner is used) when the payload is not a single
 * JSON value, the path does not resolve through objects, or the leaf is not a
 * non-empty string. Duplicate member names: the last one wins. g_free the result. */
gchar *msgapi_kafka_partition_key(const void *payload, size_t len, const char *path);

/* nvds_msgapi_connection_signature semantics for Kafka (see includes/nvds_msgapi.h):
 * output cleared first. broker_str / cfg NULL, cfg unreadable or with no
 * [message-broker] -> ERR. share-connection != 1 -> OK + "". max_len <
 * MSGAPI_KAFKA_SIGNATURE_LEN -> ERR. Invalid connection string or config -> ERR.
 * Otherwise the lowercase hex SHA-256 of the brokers, the key-sorted pairs of each
 * *proto-cfg (so order and whitespace do not matter), the consumer group and the
 * partition key. */
NvDsMsgApiErrorType msgapi_kafka_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                      int max_len);
#endif
