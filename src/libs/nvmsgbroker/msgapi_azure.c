/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Azure IoT Hub protocol adapter (nvds_msgapi). Contract: DS 9.1 Azure device/module
 * client (Apache sources, README, cfg_azure.txt) and includes/nvds_msgapi.h; wire format
 * from the public Azure IoT Hub MQTT-support and SAS-token docs. See msgapi_azure.h.
 *
 * Config / connection-string / signature / SAS code needs GLib only. The transport is
 * a small MQTT 3.1.1 client (QoS 1 publish, PUBACK = send confirmation) over GIO
 * sockets with TLS (glib-networking at run time), behind MAINSTREAM_HAVE_GIO. There is
 * no dependency on the Azure IoT SDK.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_azure.h"
#include "msgapi_internal.h"

#include <glib.h>

#define AZ_GROUP "message-broker"
#define AZ_SCHEME "azure:"

static int set_field(char *dst, const char *src)
{
    return g_strlcpy(dst, src ? src : "", MSGAPI_AZURE_MAX_CONN_LEN) < MSGAPI_AZURE_MAX_CONN_LEN
               ? 0
               : -1;
}

/* Strict decimal integer in [lo, hi], surrounding whitespace allowed. */
static int parse_int(const char *s, gint64 lo, gint64 hi, int *out)
{
    if (!s)
        return -1;
    gchar *t = g_strstrip(g_strdup(s));
    gint64 v = 0;
    gboolean ok = t[0] && g_ascii_string_to_signed(t, 10, lo, hi, &v, NULL);
    g_free(t);
    if (!ok)
        return -1;
    *out = (int)v;
    return 0;
}

static const char *strip_scheme(const char *s)
{
    if (!s)
        return "";
    if (g_str_has_prefix(s, "azure://"))
        return s + 8;
    if (g_str_has_prefix(s, AZ_SCHEME))
        return s + strlen(AZ_SCHEME);
    return s;
}

void msgapi_azure_config_clear(MsgapiAzureConfig *cfg)
{
    if (!cfg)
        return;
    for (int i = 0; i < cfg->nprops; i++) {
        g_free(cfg->prop_keys[i]);
        g_free(cfg->prop_values[i]);
    }
    g_free(cfg->prop_keys);
    g_free(cfg->prop_values);
    cfg->prop_keys = NULL;
    cfg->prop_values = NULL;
    cfg->nprops = 0;
}

static void add_prop(MsgapiAzureConfig *c, const char *k, const char *v)
{
    for (int i = 0; i < c->nprops; i++) {
        if (strcmp(c->prop_keys[i], k) == 0) { /* DS unordered_map: later value wins */
            g_free(c->prop_values[i]);
            c->prop_values[i] = g_strdup(v);
            return;
        }
    }
    c->prop_keys = g_renew(char *, c->prop_keys, c->nprops + 1);
    c->prop_values = g_renew(char *, c->prop_values, c->nprops + 1);
    c->prop_keys[c->nprops] = g_strdup(k);
    c->prop_values[c->nprops] = g_strdup(v);
    c->nprops++;
}

/* DS fetch_connect_str property rules; malformed input is ignored, never fatal. */
static void parse_props(const char *s, MsgapiAzureConfig *c)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 4 || n >= MSGAPI_AZURE_MAX_PROPS_LEN)
        return;
    gchar **tok = g_strsplit(s, ";", -1);
    for (gchar **t = tok; *t; t++) {
        if (!t[1] && !(*t)[0])
            break; /* trailing ';' (std::getline yields no empty last token) */
        char *eq = strchr(*t, '=');
        if (!eq)
            break; /* DS: stop, keep earlier pairs */
        *eq = '\0';
        if ((*t)[0])
            add_prop(c, *t, eq + 1);
    }
    g_strfreev(tok);
}

/* "k=v;k=v" connection string into identity fields. */
static int parse_conn(const char *s, MsgapiAzureConfig *c)
{
    if (strlen(s) >= MSGAPI_AZURE_MAX_CONN_LEN)
        return -1;
    gchar **tok = g_strsplit(s, ";", -1);
    int rc = 0;
    for (gchar **t = tok; *t && !rc; t++) {
        char *eq = strchr(*t, '=');
        if (!eq)
            continue;
        *eq = '\0';
        const char *k = g_strstrip(*t), *v = eq + 1;
        if (!strcmp(k, "HostName"))
            rc = set_field(c->host_name, v);
        else if (!strcmp(k, "DeviceId"))
            rc = set_field(c->device_id, v);
        else if (!strcmp(k, "SharedAccessKey"))
            rc = set_field(c->shared_access_key, v);
        else if (!strcmp(k, "ModuleId"))
            rc = set_field(c->module_id, v);
        else if (!strcmp(k, "GatewayHostName"))
            rc = set_field(c->gateway_host, v);
        else if (!strcmp(k, "SharedAccessKeyName"))
            rc = set_field(c->shared_access_key_name, v);
    }
    g_strfreev(tok);
    if (rc || !c->host_name[0] || !c->device_id[0] || !c->shared_access_key[0])
        return -1;
    return set_field(c->connection_str, s);
}

/* [message-broker] of the Azure cfg. *conn and *props are g_malloc'd (or NULL). */
static int load_cfg(const char *path, MsgapiAzureConfig *out, gchar **conn, gchar **props)
{
    GKeyFile *kf = g_key_file_new();
    gchar **keys = NULL;
    int rc = -1;

    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
        goto done;
    keys = g_key_file_get_keys(kf, AZ_GROUP, NULL, NULL);
    if (!keys)
        goto done;
    for (gchar **k = keys; *k; k++) {
        gchar *raw = g_key_file_get_string(kf, AZ_GROUP, *k, NULL);
        const char *v = raw ? g_strstrip(raw) : "";
        int bad = 0;
        if (!strcmp(*k, "connection_str")) {
            bad = strlen(v) >= MSGAPI_AZURE_MAX_CONN_LEN;
            g_free(*conn);
            *conn = g_strdup(v);
        }
        else if (!strcmp(*k, "custom_msg_properties")) {
            g_free(*props);
            *props = g_strdup(v);
        }
        else if (!strcmp(*k, "share-connection"))
            out->share_connection = strcmp(v, "1") == 0;
        else if (!strcmp(*k, "cleanup-timeout")) {
            if (parse_int(v, 0, 86400, &out->cleanup_timeout))
                out->cleanup_timeout = MSGAPI_AZURE_DEFAULT_CLEANUP_TIMEOUT;
        }
        else if (!strcmp(*k, "azure-port"))
            bad = parse_int(v, 1, 65535, &out->port);
        else if (!strcmp(*k, "azure-tls")) {
            if (!strcmp(v, "0") || !strcmp(v, "1"))
                out->tls = v[0] == '1';
            else
                bad = 1;
        }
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

int msgapi_azure_parse_config(const char *connection_str, const char *config_path,
                              MsgapiAzureConfig *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof *out);
    out->port = MSGAPI_AZURE_DEFAULT_PORT;
    out->tls = 1;
    out->cleanup_timeout = MSGAPI_AZURE_DEFAULT_CLEANUP_TIMEOUT;

    gchar *cfg_conn = NULL, *cfg_props = NULL;
    int rc = -1;
    if (config_path && config_path[0] && load_cfg(config_path, out, &cfg_conn, &cfg_props))
        goto done;
    parse_props(cfg_props, out);

    /* DS: a given string is used as-is; only an absent one falls back to the cfg.
     * The module client's IoT Edge environment is the last resort. */
    const char *s = strip_scheme(connection_str);
    if (!s[0])
        s = cfg_conn && cfg_conn[0] ? cfg_conn : g_getenv(MSGAPI_AZURE_ENV_EDGE_CONN);
    if (!s || !s[0] || parse_conn(s, out))
        goto done;
    rc = 0;
done:
    g_free(cfg_conn);
    g_free(cfg_props);
    return rc;
}

static int looks_azure(const char *s)
{
    return strstr(s, "HostName=") && strstr(s, "DeviceId=");
}

int msgapi_azure_claims(const char *connection_str, const char *config_path)
{
    if (connection_str && g_str_has_prefix(connection_str, AZ_SCHEME))
        return 1;
    if (connection_str && connection_str[0])
        return looks_azure(connection_str) != 0;
    if (!config_path || !config_path[0])
        return 0;
    GKeyFile *kf = g_key_file_new();
    int yes = 0;
    if (g_key_file_load_from_file(kf, config_path, G_KEY_FILE_NONE, NULL)) {
        gchar *v = g_key_file_get_string(kf, AZ_GROUP, "connection_str", NULL);
        yes = v && looks_azure(v);
        g_free(v);
    }
    g_key_file_free(kf);
    return yes;
}

/* Strict base64: non-empty, length % 4 == 0, alphabet, '=' only as 1-2 char padding. */
static guchar *b64_decode_strict(const char *s, gsize *n)
{
    size_t len = s ? strlen(s) : 0;
    if (len == 0 || len % 4)
        return NULL;
    for (size_t i = 0; i < len; i++) {
        char ch = s[i];
        if (g_ascii_isalnum(ch) || ch == '+' || ch == '/')
            continue;
        if (ch == '=' && i >= len - 2 && (i == len - 1 || s[len - 1] == '='))
            continue;
        return NULL;
    }
    guchar *out = g_base64_decode(s, n);
    if (!out || *n == 0) {
        g_free(out);
        return NULL;
    }
    return out;
}

char *msgapi_azure_sas_token(const char *resource_uri, const char *key_b64, const char *key_name,
                             int64_t expiry)
{
    gsize klen = 0;
    guchar *key = b64_decode_strict(key_b64, &klen);
    if (!key || !resource_uri) {
        g_free(key);
        return NULL;
    }
    gchar *sr = g_uri_escape_string(resource_uri, NULL, FALSE);
    gchar *to_sign = g_strdup_printf("%s\n%" G_GINT64_FORMAT, sr, (gint64)expiry);
    GHmac *hm = g_hmac_new(G_CHECKSUM_SHA256, key, klen);
    g_hmac_update(hm, (const guchar *)to_sign, (gssize)strlen(to_sign));
    guint8 dig[32];
    gsize dlen = sizeof dig;
    g_hmac_get_digest(hm, dig, &dlen);
    g_hmac_unref(hm);
    gchar *sig64 = g_base64_encode(dig, dlen);
    gchar *sig = g_uri_escape_string(sig64, NULL, FALSE);
    GString *t = g_string_new("SharedAccessSignature ");
    g_string_append_printf(t, "sr=%s&sig=%s&se=%" G_GINT64_FORMAT, sr, sig, (gint64)expiry);
    if (key_name && key_name[0]) {
        gchar *skn = g_uri_escape_string(key_name, NULL, FALSE);
        g_string_append_printf(t, "&skn=%s", skn);
        g_free(skn);
    }
    g_free(sig);
    g_free(sig64);
    g_free(to_sign);
    g_free(sr);
    g_free(key);
    return g_string_free(t, FALSE);
}

char *msgapi_azure_mqtt_username(const MsgapiAzureConfig *c)
{
    if (c->module_id[0])
        return g_strdup_printf("%s/%s/%s/?api-version=%s", c->host_name, c->device_id, c->module_id,
                               MSGAPI_AZURE_API_VERSION);
    return g_strdup_printf("%s/%s/?api-version=%s", c->host_name, c->device_id,
                           MSGAPI_AZURE_API_VERSION);
}

char *msgapi_azure_resource_uri(const MsgapiAzureConfig *c)
{
    if (c->module_id[0])
        return g_strdup_printf("%s/devices/%s/modules/%s", c->host_name, c->device_id,
                               c->module_id);
    return g_strdup_printf("%s/devices/%s", c->host_name, c->device_id);
}

static void bag_add(GString *t, int *first, const char *k, const char *v, int escape_key)
{
    gchar *ek = escape_key ? g_uri_escape_string(k, NULL, FALSE) : g_strdup(k);
    gchar *ev = g_uri_escape_string(v, NULL, FALSE);
    g_string_append_printf(t, "%s%s=%s", *first ? "" : "&", ek, ev);
    *first = 0;
    g_free(ek);
    g_free(ev);
}

char *msgapi_azure_publish_topic(const MsgapiAzureConfig *c, const char *send_topic)
{
    GString *t = g_string_new(NULL);
    if (c->module_id[0])
        g_string_printf(t, "devices/%s/modules/%s/messages/events/", c->device_id, c->module_id);
    else
        g_string_printf(t, "devices/%s/messages/events/", c->device_id);
    int first = 1;
    for (int i = 0; i < c->nprops; i++)
        bag_add(t, &first, c->prop_keys[i], c->prop_values[i], 1);
    /* DS module client: SendEventToOutputAsync(topic) -> system property $.on */
    if (c->module_id[0] && send_topic && send_topic[0])
        bag_add(t, &first, "$.on", send_topic, 0);
    return g_string_free(t, FALSE);
}

/* common_src fetch_config_value("share-connection"): -1 cfg unusable, else 0/1. */
static int cfg_share_connection(const char *path)
{
    GKeyFile *kf = g_key_file_new();
    int rc = -1;
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL) &&
        g_key_file_has_group(kf, AZ_GROUP)) {
        gchar *v = g_key_file_get_string(kf, AZ_GROUP, "share-connection", NULL);
        rc = v && strcmp(g_strstrip(v), "1") == 0;
        g_free(v);
    }
    g_key_file_free(kf);
    return rc;
}

NvDsMsgApiErrorType msgapi_azure_connection_signature(char *broker_str, char *cfg, char *output_str,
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
    if (max_len < MSGAPI_AZURE_SIGNATURE_LEN)
        return NVDS_MSGAPI_ERR;
    MsgapiAzureConfig c;
    int bad = msgapi_azure_parse_config(broker_str, cfg, &c);
    gchar *hex =
        bad ? NULL : g_compute_checksum_for_string(G_CHECKSUM_SHA256, c.connection_str, -1);
    msgapi_azure_config_clear(&c);
    if (!hex)
        return NVDS_MSGAPI_ERR;
    g_strlcpy(output_str, hex, (gsize)max_len);
    g_free(hex);
    return NVDS_MSGAPI_OK;
}

#ifdef MAINSTREAM_HAVE_GIO
#include <gio/gio.h>

#define AZ_KEEPALIVE_S 240     /* Azure IoT SDK default */
#define AZ_TOKEN_REFRESH_S 300 /* reconnect with a fresh SAS this long before expiry */
#define AZ_IO_TIMEOUT_S 5

#define MQTT_CONNECT 0x10
#define MQTT_CONNACK 0x20
#define MQTT_PUBLISH 0x30
#define MQTT_PUBACK 0x40
#define MQTT_PINGREQ 0xc0
#define MQTT_DISCONNECT 0xe0

typedef struct AzPending {
    guint16 pid;
    nvds_msgapi_send_cb_t cb;
    void *user;
} AzPending;

typedef struct AzDone {
    nvds_msgapi_send_cb_t cb;
    void *user;
    NvDsMsgApiErrorType st;
} AzDone;

typedef struct AzureConn {
    int kind; /* first: nvds_msgapi.c dispatches on *(int *)handle */
    GMutex mu;
    MsgapiAzureConfig cfg;
    nvds_msgapi_connect_cb_t connect_cb;
    GSocketConnection *conn;
    GByteArray *rx;
    guint16 next_pid;
    GList *pending; /* AzPending*, oldest first */
    GQueue done;    /* AzDone*, delivered outside the lock */
    GQueue events;  /* NvDsMsgApiEventType, fired outside the lock */
    int connack_rc;
    gint64 token_expiry; /* s, wall clock */
    gint64 last_tx;      /* us, monotonic */
} AzureConn;

/* ---- MQTT encoding */

static void put_u16(GByteArray *b, guint v)
{
    guint8 x[2] = {(guint8)(v >> 8), (guint8)v};
    g_byte_array_append(b, x, 2);
}

static void put_str(GByteArray *b, const char *s)
{
    size_t n = strlen(s);
    put_u16(b, (guint)n);
    g_byte_array_append(b, (const guint8 *)s, (guint)n);
}

/* Fixed header + body into one packet. */
static GByteArray *frame(guint8 type, GByteArray *body)
{
    GByteArray *p = g_byte_array_new();
    g_byte_array_append(p, &type, 1);
    size_t n = body ? body->len : 0;
    do {
        guint8 d = n % 128;
        n /= 128;
        if (n)
            d |= 0x80;
        g_byte_array_append(p, &d, 1);
    } while (n);
    if (body) {
        g_byte_array_append(p, body->data, body->len);
        g_byte_array_unref(body);
    }
    return p;
}

/* ---- I/O (lock held) */

static void queue_done(AzureConn *a, nvds_msgapi_send_cb_t cb, void *user, NvDsMsgApiErrorType st)
{
    if (!cb)
        return;
    AzDone *d = g_new0(AzDone, 1);
    d->cb = cb;
    d->user = user;
    d->st = st;
    g_queue_push_tail(&a->done, d);
}

static void fail_pending(AzureConn *a)
{
    for (GList *l = a->pending; l; l = l->next) {
        AzPending *p = l->data;
        queue_done(a, p->cb, p->user, NVDS_MSGAPI_ERR);
        g_free(p);
    }
    g_list_free(a->pending);
    a->pending = NULL;
}

static void az_close(AzureConn *a)
{
    if (!a->conn)
        return;
    g_io_stream_close(G_IO_STREAM(a->conn), NULL, NULL);
    g_object_unref(a->conn);
    a->conn = NULL;
    g_byte_array_set_size(a->rx, 0);
}

/* Connection lost: fail outstanding sends, report DISCONNECT (DS status callback). */
static void az_lost(AzureConn *a)
{
    az_close(a);
    fail_pending(a);
    g_queue_push_tail(&a->events, GINT_TO_POINTER(NVDS_MSGAPI_EVT_DISCONNECT));
}

static int az_write(AzureConn *a, GByteArray *pkt)
{
    int rc = -1;
    if (a->conn) {
        GOutputStream *os = g_io_stream_get_output_stream(G_IO_STREAM(a->conn));
        rc = g_output_stream_write_all(os, pkt->data, pkt->len, NULL, NULL, NULL) &&
                     g_output_stream_flush(os, NULL, NULL)
                 ? 0
                 : -1;
        if (!rc)
            a->last_tx = g_get_monotonic_time();
    }
    g_byte_array_unref(pkt);
    return rc;
}

/* Read what is available, waiting up to wait_ms for the socket. 1 data, 0 none, -1 lost. */
static int az_fill(AzureConn *a, int wait_ms)
{
    if (!a->conn)
        return -1;
    GInputStream *is = g_io_stream_get_input_stream(G_IO_STREAM(a->conn));
    GSocket *sock = g_socket_connection_get_socket(a->conn);
    for (int attempt = 0; attempt < 2; attempt++) {
        guint8 buf[4096];
        GError *err = NULL;
        gssize n = g_pollable_input_stream_read_nonblocking(G_POLLABLE_INPUT_STREAM(is), buf,
                                                            sizeof buf, NULL, &err);
        if (n > 0) {
            g_byte_array_append(a->rx, buf, (guint)n);
            return 1;
        }
        if (n == 0)
            return -1; /* EOF */
        int would_block = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
        g_error_free(err);
        if (!would_block)
            return -1;
        if (attempt || wait_ms <= 0)
            return 0;
        if (!g_socket_condition_timed_wait(sock, G_IO_IN, (gint64)wait_ms * 1000, NULL, NULL))
            return 0;
    }
    return 0;
}

/* Handle every complete packet in rx. *acked set when want_pid is PUBACKed. */
static int az_process(AzureConn *a, guint16 want_pid, int *acked)
{
    for (;;) {
        guint8 *d = a->rx->data;
        size_t have = a->rx->len, rem = 0, mul = 1, hl = 1;
        if (have < 2)
            return 0;
        for (;;) {
            if (hl >= have)
                return 0;
            guint8 x = d[hl++];
            rem += (x & 0x7f) * mul;
            mul *= 128;
            if (!(x & 0x80))
                break;
            if (hl > 4)
                return -1;
        }
        if (have < hl + rem)
            return 0;
        guint8 type = d[0] & 0xf0;
        const guint8 *b = d + hl;
        if (type == MQTT_CONNACK && rem >= 2)
            a->connack_rc = b[1];
        else if (type == MQTT_PUBACK && rem >= 2) {
            guint16 pid = (guint16)((b[0] << 8) | b[1]);
            if (acked && pid == want_pid)
                *acked = 1;
            for (GList *l = a->pending; l; l = l->next) {
                AzPending *p = l->data;
                if (p->pid == pid) {
                    queue_done(a, p->cb, p->user, NVDS_MSGAPI_OK);
                    a->pending = g_list_delete_link(a->pending, l);
                    g_free(p);
                    break;
                }
            }
        }
        else if (type == MQTT_PUBLISH && ((d[0] >> 1) & 3) == 1 && rem >= 2) {
            /* not subscribed, but never leave a QoS 1 delivery unacknowledged */
            size_t tl = ((size_t)b[0] << 8) | b[1];
            if (rem >= 4 + tl) {
                GByteArray *pa = g_byte_array_new();
                g_byte_array_append(pa, b + 2 + tl, 2);
                GByteArray *pkt = frame(MQTT_PUBACK, pa);
                g_byte_array_remove_range(a->rx, 0, (guint)(hl + rem));
                if (az_write(a, pkt))
                    return -1;
                continue;
            }
        }
        g_byte_array_remove_range(a->rx, 0, (guint)(hl + rem));
    }
}

static void on_client_event(GSocketClient *client, GSocketClientEvent ev, GSocketConnectable *conn,
                            GIOStream *io, gpointer user)
{
    (void)client;
    (void)conn;
    GTlsDatabase *db = user;
    if (ev == G_SOCKET_CLIENT_TLS_HANDSHAKING && db && G_IS_TLS_CONNECTION(io))
        g_tls_connection_set_database(G_TLS_CONNECTION(io), db);
}

/* TCP/TLS connect, MQTT CONNECT with a fresh SAS token, wait for CONNACK. 0 = accepted. */
static int az_open(AzureConn *a)
{
    const MsgapiAzureConfig *c = &a->cfg;
    gint64 deadline = g_get_monotonic_time() + MSGAPI_AZURE_CONNECT_TIMEOUT_MS * 1000;
    GSocketClient *cl = g_socket_client_new();
    GTlsDatabase *db = NULL;
    g_socket_client_set_timeout(cl, (MSGAPI_AZURE_CONNECT_TIMEOUT_MS + 999) / 1000);
    if (c->tls) {
        g_socket_client_set_tls(cl, TRUE);
        const char *ca = g_getenv(MSGAPI_AZURE_ENV_EDGE_CA); /* IoT Edge gateway root CA */
        if (ca && ca[0] && c->gateway_host[0])
            db = g_tls_file_database_new(ca, NULL);
        if (db)
            g_signal_connect(cl, "event", G_CALLBACK(on_client_event), db);
    }
    const char *host = c->gateway_host[0] ? c->gateway_host : c->host_name;
    a->conn = g_socket_client_connect_to_host(cl, host, (guint16)c->port, NULL, NULL);
    g_object_unref(cl);
    if (db)
        g_object_unref(db);
    if (!a->conn)
        return -1;
    g_socket_set_timeout(g_socket_connection_get_socket(a->conn), AZ_IO_TIMEOUT_S);

    gint64 expiry = g_get_real_time() / G_USEC_PER_SEC + MSGAPI_AZURE_SAS_TTL;
    gchar *user = msgapi_azure_mqtt_username(c);
    gchar *res = msgapi_azure_resource_uri(c);
    gchar *pass =
        msgapi_azure_sas_token(res, c->shared_access_key, c->shared_access_key_name, expiry);
    gchar *cid = c->module_id[0] ? g_strdup_printf("%s/%s", c->device_id, c->module_id)
                                 : g_strdup(c->device_id);
    GByteArray *body = g_byte_array_new();
    put_str(body, "MQTT");
    guint8 lvl_flags[2] = {4, 0xc2}; /* 3.1.1; username, password, clean session */
    g_byte_array_append(body, lvl_flags, 2);
    put_u16(body, AZ_KEEPALIVE_S);
    put_str(body, cid);
    put_str(body, user);
    put_str(body, pass ? pass : "");
    g_free(user);
    g_free(res);
    g_free(pass);
    g_free(cid);

    a->connack_rc = -1;
    if (az_write(a, frame(MQTT_CONNECT, body))) {
        az_close(a);
        return -1;
    }
    while (a->connack_rc < 0) {
        gint64 left = (deadline - g_get_monotonic_time()) / 1000;
        if (left <= 0 || az_fill(a, (int)MIN(left, 50)) < 0 || az_process(a, 0, NULL) < 0)
            break;
    }
    if (a->connack_rc != 0) {
        az_close(a);
        return -1;
    }
    a->token_expiry = expiry;
    return 0;
}

/* Make sure there is a live, authenticated session (reconnect / token refresh). */
static int az_ensure(AzureConn *a)
{
    if (a->conn) { /* notice a hub-side close (idle keep-alive, token expiry) before writing */
        int r;
        while ((r = az_fill(a, 0)) > 0)
            ;
        if (r < 0 || az_process(a, 0, NULL) < 0)
            az_lost(a);
    }
    gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    if (a->conn && !a->pending && now >= a->token_expiry - AZ_TOKEN_REFRESH_S) {
        az_write(a, frame(MQTT_DISCONNECT, NULL));
        az_close(a);
    }
    if (!a->conn) {
        if (az_open(a))
            return -1;
        g_queue_push_tail(&a->events, GINT_TO_POINTER(NVDS_MSGAPI_EVT_SUCCESS));
    }
    return 0;
}

static void az_keepalive(AzureConn *a)
{
    if (a->conn &&
        g_get_monotonic_time() - a->last_tx >= (gint64)AZ_KEEPALIVE_S / 2 * G_USEC_PER_SEC &&
        az_write(a, frame(MQTT_PINGREQ, NULL)))
        az_lost(a);
}

/* Unlock, then fire connection events and (when allowed) send completions. */
static void az_unlock_and_fire(AzureConn *a, int deliver_sends)
{
    GQueue ev = G_QUEUE_INIT, done = G_QUEUE_INIT;
    while (!g_queue_is_empty(&a->events))
        g_queue_push_tail(&ev, g_queue_pop_head(&a->events));
    if (deliver_sends)
        while (!g_queue_is_empty(&a->done))
            g_queue_push_tail(&done, g_queue_pop_head(&a->done));
    nvds_msgapi_connect_cb_t ccb = a->connect_cb;
    g_mutex_unlock(&a->mu);
    while (!g_queue_is_empty(&ev)) {
        NvDsMsgApiEventType e = (NvDsMsgApiEventType)GPOINTER_TO_INT(g_queue_pop_head(&ev));
        if (ccb)
            ccb((NvDsMsgApiHandle)a, e);
    }
    while (!g_queue_is_empty(&done)) {
        AzDone *d = g_queue_pop_head(&done);
        d->cb(d->user, d->st);
        g_free(d);
    }
}

static guint16 next_pid(AzureConn *a)
{
    if (++a->next_pid == 0)
        a->next_pid = 1;
    return a->next_pid;
}

/* ensure + PUBLISH QoS 1. Returns the packet id, 0 on failure. */
static guint16 az_publish(AzureConn *a, const char *topic, const uint8_t *payload, size_t nbuf)
{
    if (az_ensure(a))
        return 0;
    az_keepalive(a);
    if (!a->conn)
        return 0;
    guint16 pid = next_pid(a);
    gchar *t = msgapi_azure_publish_topic(&a->cfg, topic);
    GByteArray *body = g_byte_array_sized_new((guint)(strlen(t) + 4 + nbuf));
    put_str(body, t);
    put_u16(body, pid);
    g_byte_array_append(body, payload, (guint)nbuf);
    g_free(t);
    if (az_write(a, frame(MQTT_PUBLISH | 0x02, body))) {
        az_lost(a);
        return 0;
    }
    return pid;
}

NvDsMsgApiHandle msgapi_azure_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path)
{
    AzureConn *a = g_new0(AzureConn, 1);
    if (msgapi_azure_parse_config(connection_str, config_path, &a->cfg)) {
        msgapi_azure_config_clear(&a->cfg);
        g_free(a);
        return NULL; /* DS: config errors return before any callback */
    }
    gchar *probe = msgapi_azure_sas_token("probe", a->cfg.shared_access_key, NULL, 0);
    if (!probe) {
        msgapi_azure_config_clear(&a->cfg);
        g_free(a);
        return NULL; /* key is not base64: the SDK refuses to create the client */
    }
    g_free(probe);
    a->kind = MSGAPI_KIND_AZURE;
    a->rx = g_byte_array_new();
    g_mutex_init(&a->mu);
    g_queue_init(&a->done);
    g_queue_init(&a->events);
    if (az_open(a)) {
        g_byte_array_unref(a->rx);
        g_mutex_clear(&a->mu);
        msgapi_azure_config_clear(&a->cfg);
        g_free(a);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_DISCONNECT);
        return NULL;
    }
    a->connect_cb = connect_cb;
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)a, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)a;
}

NvDsMsgApiErrorType msgapi_azure_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf)
{
    AzureConn *a = (AzureConn *)h;
    if (!a || !payload)
        return NVDS_MSGAPI_ERR;
    g_mutex_lock(&a->mu);
    NvDsMsgApiErrorType rv = NVDS_MSGAPI_ERR;
    guint16 pid = az_publish(a, topic, payload, nbuf);
    if (pid) {
        gint64 deadline = g_get_monotonic_time() + MSGAPI_AZURE_SEND_TIMEOUT_MS * 1000;
        int acked = 0;
        while (!acked) {
            if (az_process(a, pid, &acked) < 0) {
                az_lost(a);
                break;
            }
            if (acked)
                break;
            gint64 left = (deadline - g_get_monotonic_time()) / 1000;
            if (left <= 0)
                break; /* DS: no confirmation in time -> discard, ERR */
            if (az_fill(a, (int)MIN(left, 50)) < 0) {
                az_lost(a);
                break;
            }
        }
        rv = acked ? NVDS_MSGAPI_OK : NVDS_MSGAPI_ERR;
    }
    az_unlock_and_fire(a, 0);
    return rv;
}

NvDsMsgApiErrorType msgapi_azure_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf, nvds_msgapi_send_cb_t send_callback,
                                            void *user_ptr)
{
    AzureConn *a = (AzureConn *)h;
    if (!a || !payload)
        return NVDS_MSGAPI_ERR;
    g_mutex_lock(&a->mu);
    guint16 pid = az_publish(a, topic, payload, nbuf);
    if (pid) {
        AzPending *p = g_new0(AzPending, 1);
        p->pid = pid;
        p->cb = send_callback;
        p->user = user_ptr;
        a->pending = g_list_append(a->pending, p);
    }
    az_unlock_and_fire(a, 0); /* the caller may hold the lock its callback takes */
    return pid ? NVDS_MSGAPI_OK : NVDS_MSGAPI_ERR;
}

NvDsMsgApiErrorType msgapi_azure_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    (void)h;
    (void)topics;
    (void)num_topics;
    (void)cb;
    (void)user;
    return NVDS_MSGAPI_ERR; /* DS Azure adaptors are device-to-cloud only */
}

void msgapi_azure_do_work(NvDsMsgApiHandle h)
{
    AzureConn *a = (AzureConn *)h;
    if (!a)
        return;
    g_mutex_lock(&a->mu);
    if (a->conn) {
        int r;
        while ((r = az_fill(a, 0)) > 0)
            ;
        if (az_process(a, 0, NULL) < 0 || r < 0)
            az_lost(a);
        else
            az_keepalive(a);
    }
    az_unlock_and_fire(a, 1);
}

NvDsMsgApiErrorType msgapi_azure_disconnect(NvDsMsgApiHandle h)
{
    AzureConn *a = (AzureConn *)h;
    if (!a)
        return NVDS_MSGAPI_ERR;
    g_mutex_lock(&a->mu);
    gint64 deadline = g_get_monotonic_time() + (gint64)a->cfg.cleanup_timeout * G_USEC_PER_SEC;
    while (a->conn && a->pending) {
        if (az_process(a, 0, NULL) < 0)
            break;
        gint64 left = (deadline - g_get_monotonic_time()) / 1000;
        if (!a->pending || left <= 0 || az_fill(a, (int)MIN(left, 50)) < 0)
            break;
    }
    if (a->conn)
        az_write(a, frame(MQTT_DISCONNECT, NULL));
    az_close(a);
    fail_pending(a); /* unconfirmed after cleanup-timeout: ERR, never faked OK */
    a->connect_cb = NULL;
    g_queue_clear(&a->events);
    az_unlock_and_fire(a, 1);

    g_byte_array_unref(a->rx);
    g_mutex_clear(&a->mu);
    msgapi_azure_config_clear(&a->cfg);
    g_free(a);
    return NVDS_MSGAPI_OK;
}
#endif
