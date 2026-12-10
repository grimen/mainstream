/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * AMQP adapter: connection-string / [message-broker] config resolution and
 * connection signature. Always compiled (GLib only), so it is testable
 * without librabbitmq; the transport in msgapi_amqp.c needs librabbitmq.
 *
 * Contract (DS 9.1 AMQP protocol adaptor, Apache README + cfg_amqp.txt):
 *   connection string  host;port;username;password | host;port;username | host;port
 *                      (an "amqp:" / "amqp://" prefix is accepted; any other ';' count
 *                      is an error). With 2 fields the password comes from cfg or
 *                      PASSWORD_AMQP; with 1 field user and password come from cfg or
 *                      USER_AMQP/PASSWORD_AMQP; missing credentials are an error.
 *                      NULL/empty: everything from cfg (credentials default to
 *                      guest/guest when cfg has none).
 *                      mainstream extension: amqp://[user[:pass]@]host[:port][/vhost]
 *                      (credentials default to guest/guest; RabbitMQ AMQP URI spec:
 *                      userinfo and vhost are percent-decoded, "/%2f" is vhost "/").
 *   env                USER_AMQP / PASSWORD_AMQP override every other source.
 *   [message-broker]   hostname port username password exchange topic
 *                      amqp-framesize amqp-heartbeat share-connection
 *   defaults           exchange amq.topic, topic deepstream_topic, port 5672,
 *                      framesize 131072, heartbeat 0 (disabled)
 *   field length       every string field < MSGAPI_AMQP_MAX_LEN, else error
 */
#ifndef MSGAPI_AMQP_H
#define MSGAPI_AMQP_H
#include <stddef.h>
#include "nvds_msgapi.h"

#define MSGAPI_AMQP_MAX_LEN 512
#define MSGAPI_AMQP_DEFAULT_EXCHANGE "amq.topic"
#define MSGAPI_AMQP_DEFAULT_TOPIC "deepstream_topic"
#define MSGAPI_AMQP_DEFAULT_PORT 5672
#define MSGAPI_AMQP_DEFAULT_FRAMESIZE 131072
#define MSGAPI_AMQP_DEFAULT_HEARTBEAT 0
/* hex SHA-256 + NUL */
#define MSGAPI_AMQP_SIGNATURE_LEN 65

typedef struct MsgapiAmqpConfig {
    char host[MSGAPI_AMQP_MAX_LEN];
    int port;
    char username[MSGAPI_AMQP_MAX_LEN];
    char password[MSGAPI_AMQP_MAX_LEN];
    char vhost[MSGAPI_AMQP_MAX_LEN];
    char exchange[MSGAPI_AMQP_MAX_LEN];
    char topic[MSGAPI_AMQP_MAX_LEN];
    int frame_size;
    int heartbeat;
    int share_connection;
} MsgapiAmqpConfig;

/* Resolve connection_str + optional config_path (NULL or "" = none) into *out.
 * Returns 0 on success, -1 on any parse / validation error. */
int msgapi_amqp_parse_config(const char *connection_str, const char *config_path,
                             MsgapiAmqpConfig *out);

/* Routing key for a send: topic when non-empty and shorter than MSGAPI_AMQP_MAX_LEN,
 * otherwise the configured default topic. */
const char *msgapi_amqp_resolve_topic(const MsgapiAmqpConfig *cfg, const char *topic);

/* nvds_msgapi_connection_signature semantics for AMQP (see includes/nvds_msgapi.h):
 * output cleared first; cfg NULL/unreadable/no [message-broker] -> ERR;
 * share-connection != 1 -> OK + ""; max_len < MSGAPI_AMQP_SIGNATURE_LEN -> ERR;
 * else lowercase hex SHA-256 of the resolved host, port, user, password, vhost. */
NvDsMsgApiErrorType msgapi_amqp_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                     int max_len);

#ifdef MAINSTREAM_HAVE_RABBITMQ
/* nvds_msgapi_connect for AMQP with the DS config file honoured. */
NvDsMsgApiHandle msgapi_amqp_connect_config(char *connection_str,
                                            nvds_msgapi_connect_cb_t connect_cb, char *config_path);
#endif
#endif
