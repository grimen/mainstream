/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Azure IoT Hub adapter (#375): connection-string / [message-broker] config
 * resolution, message properties, connection signature and SAS token. This part
 * needs only GLib, so it is always compiled and testable without a hub. The
 * transport (MQTT 3.1.1 over TLS to IoT Hub, GIO sockets) needs MAINSTREAM_HAVE_GIO.
 *
 * Contract (DS 9.1 Azure device/module client, Apache sources + README + cfg_azure.txt;
 * wire format from the public Azure IoT Hub MQTT and SAS-token docs):
 *   connection string  HostName=<hub>;DeviceId=<id>;SharedAccessKey=<base64>
 *                      [;ModuleId=<id>][;GatewayHostName=<host>][;SharedAccessKeyName=<n>]
 *                      An "azure:" / "azure://" prefix is accepted and stripped.
 *                      A non-empty connect string is used as-is and is never
 *                      replaced by the cfg one; if it is malformed that is an error.
 *                      Empty/NULL: [message-broker] connection_str, else (module
 *                      client) the EdgeHubConnectionString environment variable.
 *                      HostName, DeviceId and SharedAccessKey are required and non-empty.
 *                      Length must be < MSGAPI_AZURE_MAX_CONN_LEN.
 *   [message-broker]   connection_str custom_msg_properties share-connection
 *                      cleanup-timeout (seconds, default 10)
 *                      mainstream extension: azure-port (default 8883),
 *                      azure-tls (default 1; 0 = plain TCP, for local endpoints)
 *                      A cfg that cannot be loaded or has no [message-broker] is an error.
 *   custom_msg_properties  "k1=v1;k2=v2;" -> application properties on every message.
 *                      Ignored as a whole when 0 < len < 4 or len >= MSGAPI_AZURE_MAX_PROPS_LEN.
 *                      Parsing stops at the first ';'-token without '='; pairs before
 *                      it are kept. A later duplicate key replaces the earlier value.
 *   identity           device: MQTT client id <DeviceId>, publish to
 *                      devices/<DeviceId>/messages/events/<property-bag>; the send
 *                      topic is ignored (DS device client).
 *                      module (ModuleId set): client id <DeviceId>/<ModuleId>, publish to
 *                      devices/<DeviceId>/modules/<ModuleId>/messages/events/<bag>, and a
 *                      non-empty send topic is the output name ($.on) (DS module client).
 *                      GatewayHostName, if set, is the host dialled; auth still names HostName.
 *   signature          DS: output cleared; share-connection read from cfg (NULL/unreadable/no
 *                      group -> ERR); != 1 -> OK + ""; max_len < 65 -> ERR; connection string
 *                      unresolvable -> ERR; else lowercase hex SHA-256 of the resolved string.
 *   subscribe          not supported by the DS Azure adaptors -> NVDS_MSGAPI_ERR.
 */
#ifndef MSGAPI_AZURE_H
#define MSGAPI_AZURE_H
#include <stddef.h>
#include <stdint.h>
#include "nvds_msgapi.h"

#define MSGAPI_AZURE_MAX_CONN_LEN 1024
#define MSGAPI_AZURE_MAX_PROPS_LEN 512
#define MSGAPI_AZURE_DEFAULT_PORT 8883
#define MSGAPI_AZURE_DEFAULT_CLEANUP_TIMEOUT 10
#define MSGAPI_AZURE_API_VERSION "2021-04-12"
/* hex SHA-256 + NUL */
#define MSGAPI_AZURE_SIGNATURE_LEN 65
/* DS: CONNECT_COUNTER 300 x 10 ms, MAX_WAIT_TIME_FOR_SEND 500 x 10 ms */
#define MSGAPI_AZURE_CONNECT_TIMEOUT_MS 3000
#define MSGAPI_AZURE_SEND_TIMEOUT_MS 5000
/* SAS token lifetime (s); the adapter reconnects with a fresh token before expiry. */
#define MSGAPI_AZURE_SAS_TTL 3600
#define MSGAPI_AZURE_ENV_EDGE_CONN "EdgeHubConnectionString"
#define MSGAPI_AZURE_ENV_EDGE_CA "EdgeModuleCACertificateFile"

typedef struct MsgapiAzureConfig {
    char connection_str[MSGAPI_AZURE_MAX_CONN_LEN]; /* resolved, prefix stripped */
    char host_name[MSGAPI_AZURE_MAX_CONN_LEN];
    char device_id[MSGAPI_AZURE_MAX_CONN_LEN];
    char module_id[MSGAPI_AZURE_MAX_CONN_LEN];    /* "" = device identity */
    char gateway_host[MSGAPI_AZURE_MAX_CONN_LEN]; /* "" = dial host_name */
    char shared_access_key[MSGAPI_AZURE_MAX_CONN_LEN];
    char shared_access_key_name[MSGAPI_AZURE_MAX_CONN_LEN];
    int nprops;
    char **prop_keys; /* nprops entries, config order, keys unique */
    char **prop_values;
    int share_connection;
    int cleanup_timeout;
    int port;
    int tls;
} MsgapiAzureConfig;

/* Resolve connection_str + optional config_path (NULL or "" = none) into *out.
 * Returns 0 on success, -1 on any error. *out is always left clearable. */
int msgapi_azure_parse_config(const char *connection_str, const char *config_path,
                              MsgapiAzureConfig *out);
void msgapi_azure_config_clear(MsgapiAzureConfig *cfg);

/* Dispatcher claim: "azure:" scheme, a HostName=...;DeviceId=... connection string, or
 * an empty connection string with a cfg whose [message-broker] connection_str is one. */
int msgapi_azure_claims(const char *connection_str, const char *config_path);

/* "SharedAccessSignature sr=<enc uri>&sig=<enc b64 HMAC-SHA256>&se=<expiry>[&skn=<name>]"
 * where the HMAC key is base64-decoded key_b64 and the signed string is
 * "<enc uri>\n<expiry>". NULL if key_b64 is not valid, non-empty base64. g_free() it. */
char *msgapi_azure_sas_token(const char *resource_uri, const char *key_b64, const char *key_name,
                             int64_t expiry);

/* MQTT username "<HostName>/<DeviceId>[/<ModuleId>]/?api-version=<ver>". g_free() it. */
char *msgapi_azure_mqtt_username(const MsgapiAzureConfig *cfg);

/* SAS resource "<HostName>/devices/<DeviceId>[/modules/<ModuleId>]". g_free() it. */
char *msgapi_azure_resource_uri(const MsgapiAzureConfig *cfg);

/* Publish topic incl. URL-encoded property bag (see identity above). g_free() it. */
char *msgapi_azure_publish_topic(const MsgapiAzureConfig *cfg, const char *send_topic);

NvDsMsgApiErrorType msgapi_azure_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                      int max_len);

#ifdef MAINSTREAM_HAVE_GIO
/* nvds_msgapi semantics for Azure. connect blocks until IoT Hub accepts or refuses
 * the CONNECT (MSGAPI_AZURE_CONNECT_TIMEOUT_MS): SUCCESS(handle) through connect_cb,
 * or DISCONNECT(NULL) and NULL on refusal / network failure (config errors: NULL, no
 * callback). send blocks until PUBACK (MSGAPI_AZURE_SEND_TIMEOUT_MS). send_async
 * never calls send_callback itself; completions are delivered from do_work (or
 * disconnect), outside any adapter lock. disconnect waits up to cleanup-timeout
 * seconds for outstanding async sends; unconfirmed ones complete with ERR. */
NvDsMsgApiHandle msgapi_azure_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path);
NvDsMsgApiErrorType msgapi_azure_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf);
NvDsMsgApiErrorType msgapi_azure_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf, nvds_msgapi_send_cb_t send_callback,
                                            void *user_ptr);
NvDsMsgApiErrorType msgapi_azure_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user);
void msgapi_azure_do_work(NvDsMsgApiHandle h);
NvDsMsgApiErrorType msgapi_azure_disconnect(NvDsMsgApiHandle h);
#endif
#endif
