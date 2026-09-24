/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MQTT adapter: connection-string / [message-broker] config resolution and
 * connection signature (#374). Always compiled (GLib only), so it is testable
 * without libmosquitto; the transport in msgapi_mqtt.c needs libmosquitto.
 *
 * Contract (DS 9.1 MQTT protocol adaptor, Apache README + cfg_mqtt.txt +
 * nvds_mqtt_proto.cpp in src/utils/nvds_msgapi/mqtt_protocol_adaptor/):
 *   connection string  host;port | host;port;topic   (an "mqtt:" / "mqtt://" prefix is
 *                      accepted). The third field is the legacy topic: it is never a
 *                      credential; mainstream uses it as the default publish topic.
 *                      More than two ';', an empty host or port, or a port outside
 *                      1..65535 is an error. NULL / empty is an error.
 *                      mainstream extension: mqtt://[user[:pass]@]host[:port][/...]
 *                      (port defaults to 1883).
 *   [message-broker]   username password client-id enable-tls tls-cafile tls-capath
 *                      tls-certfile tls-keyfile share-connection loop-timeout
 *                      keep-alive set-threaded
 *   credentials        cfg username/password, then URI userinfo, then USER_MQTT /
 *                      PASSWORD_MQTT, which override every other source when set
 *                      (even to "").
 *   defaults           loop-timeout 2000 ms, keep-alive 60 s, set-threaded 1,
 *                      enable-tls 0, share-connection 0, client-id "" (random id).
 *                      loop-timeout / keep-alive that are not integers fall back to
 *                      the default (DS). loop-timeout < 0 or a keep-alive that
 *                      libmosquitto rejects (not 0 and not 5..65535) is an error.
 *   flags              enable-tls / share-connection / set-threaded are on when the
 *                      value starts with "1" (DS); set-threaded defaults to on.
 *   TLS                enable-tls=1 needs tls-cafile or tls-capath, else error.
 *   field length       every string field < MSGAPI_MQTT_MAX_LEN, else error (never
 *                      truncated).
 *   config file        a path that cannot be loaded is an error (fail closed, so an
 *                      unreadable cfg never silently drops enable-tls); a file without
 *                      [message-broker] contributes nothing.
 */
#ifndef MSGAPI_MQTT_H
#define MSGAPI_MQTT_H
#include <stddef.h>
#include "nvds_msgapi.h"

#define MSGAPI_MQTT_MAX_LEN 1024
#define MSGAPI_MQTT_DEFAULT_PORT 1883
#define MSGAPI_MQTT_DEFAULT_LOOP_TIMEOUT 2000
#define MSGAPI_MQTT_DEFAULT_KEEP_ALIVE 60
/* hex SHA-256 + NUL */
#define MSGAPI_MQTT_SIGNATURE_LEN 65
#define MSGAPI_MQTT_PROTOCOL "MQTT"
#define MSGAPI_MQTT_VERSION "4.0"

typedef struct MsgapiMqttConfig {
    char host[MSGAPI_MQTT_MAX_LEN];
    int port;
    /* legacy third connection-string field; "" when absent */
    char topic[MSGAPI_MQTT_MAX_LEN];
    char username[MSGAPI_MQTT_MAX_LEN];
    char password[MSGAPI_MQTT_MAX_LEN];
    char client_id[MSGAPI_MQTT_MAX_LEN];
    int loop_timeout;
    /* 1 when loop-timeout was given in the cfg (see msgapi_mqtt_do_work_timeout) */
    int loop_timeout_set;
    int keep_alive;
    int enable_tls;
    char cafile[MSGAPI_MQTT_MAX_LEN];
    char capath[MSGAPI_MQTT_MAX_LEN];
    char certfile[MSGAPI_MQTT_MAX_LEN];
    char keyfile[MSGAPI_MQTT_MAX_LEN];
    int share_connection;
    int set_threaded;
} MsgapiMqttConfig;

/* Resolve connection_str + optional config_path (NULL or "" = none) into *out.
 * Returns 0 on success, -1 on any parse / validation error. */
int msgapi_mqtt_parse_config(const char *connection_str, const char *config_path,
                             MsgapiMqttConfig *out);

/* Topic for a send: topic when non-empty, else the connection-string topic when
 * non-empty, else NULL (the send is an error). */
const char *msgapi_mqtt_resolve_topic(const MsgapiMqttConfig *cfg, const char *topic);

/* Milliseconds nvds_msgapi_do_work may block waiting for network activity: the cfg
 * loop-timeout when it is given, else 0. DS blocks for 2000 ms by default because its
 * nvmsgbroker plugin runs do_work on a dedicated thread; mainstream callers (the
 * nvmsgbroker element, nvds_msgapi_send) pump do_work inline, so the default is 0. */
int msgapi_mqtt_do_work_timeout(const MsgapiMqttConfig *cfg);

/* nvds_msgapi_connection_signature semantics for MQTT (see includes/nvds_msgapi.h):
 * output cleared first; cfg NULL/unreadable/no [message-broker] -> ERR;
 * share-connection off -> OK + ""; max_len < MSGAPI_MQTT_SIGNATURE_LEN -> ERR;
 * invalid broker_str -> ERR; else lowercase hex SHA-256 of
 * "<host>;<port>;<cfg username>;<cfg password>" (DS inputs: the connection string and
 * the cfg credentials; USER_MQTT / PASSWORD_MQTT and the legacy topic do not count).
 * URI userinfo, when given, stands in for the cfg credentials. */
NvDsMsgApiErrorType msgapi_mqtt_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                     int max_len);

/* DS adaptor identity: "MQTT" and "4.0". */
const char *msgapi_mqtt_get_protocol_name(void);
const char *msgapi_mqtt_getversion(void);

#ifdef MAINSTREAM_HAVE_MOSQUITTO
/* nvds_msgapi_connect for MQTT with the DS config file honoured. */
NvDsMsgApiHandle msgapi_mqtt_connect_config(char *connection_str,
                                            nvds_msgapi_connect_cb_t connect_cb, char *config_path);
/* nvds_msgapi_send_async for MQTT: QoS 0 publish; send_callback runs once the
 * publish completes (from do_work), with NVDS_MSGAPI_ERR for a failed publish or a
 * send still pending at disconnect. Returns ERR (and never calls back) when the
 * publish cannot be queued. */
NvDsMsgApiErrorType msgapi_mqtt_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                           size_t nbuf, nvds_msgapi_send_cb_t send_callback,
                                           void *user_ptr);
#endif
#endif
