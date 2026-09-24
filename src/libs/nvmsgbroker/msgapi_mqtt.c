/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MQTT protocol adapter (nvds_msgapi, libmosquitto). Contract: DS 9.1 MQTT adaptor
 * README / cfg_mqtt.txt / nvds_mqtt_proto.cpp (Apache) and includes/nvds_msgapi.h;
 * see msgapi_mqtt.h. Config / connection-string / signature code is always compiled
 * (GLib only); the transport below needs MAINSTREAM_HAVE_MOSQUITTO.
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"
#include "msgapi_mqtt.h"

#include <glib.h>

#define MQTT_CFG_GROUP "message-broker"
#define MQTT_ENV_USER "USER_MQTT"
#define MQTT_ENV_PASSWORD "PASSWORD_MQTT"

/* Copy src into a MSGAPI_MQTT_MAX_LEN field; -1 if it does not fit (rejected, never truncated). */
static int set_field(char *dst, const char *src)
{
    return g_strlcpy(dst, src ? src : "", MSGAPI_MQTT_MAX_LEN) < MSGAPI_MQTT_MAX_LEN ? 0 : -1;
}

/* Strict decimal integer in [lo, hi], surrounding whitespace allowed. 0 on success. */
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

/* DS reads enable-tls / share-connection / set-threaded as on when the value starts with "1". */
static int flag_on(const char *v)
{
    return v && v[0] == '1';
}

/* loop-timeout: >= 0; not an integer -> DS default. -1 on a negative value. */
static int cfg_loop_timeout(const char *v, MsgapiMqttConfig *out)
{
    int n = 0;
    out->loop_timeout_set = 1;
    if (parse_int(v, G_MININT32, G_MAXINT32, &n)) {
        out->loop_timeout = MSGAPI_MQTT_DEFAULT_LOOP_TIMEOUT;
        return 0;
    }
    if (n < 0)
        return -1;
    out->loop_timeout = n;
    return 0;
}

/* keep-alive: 0 or 5..65535 (libmosquitto); not an integer -> DS default. */
static int cfg_keep_alive(const char *v, MsgapiMqttConfig *out)
{
    int n = 0;
    if (parse_int(v, G_MININT32, G_MAXINT32, &n)) {
        out->keep_alive = MSGAPI_MQTT_DEFAULT_KEEP_ALIVE;
        return 0;
    }
    if (n != 0 && (n < 5 || n > 65535))
        return -1;
    out->keep_alive = n;
    return 0;
}

static int load_cfg(const char *path, MsgapiMqttConfig *out)
{
    GKeyFile *kf = g_key_file_new();
    gchar **keys = NULL;
    int rc = -1;

    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
        goto done;
    keys = g_key_file_get_keys(kf, MQTT_CFG_GROUP, NULL, NULL);
    for (gchar **k = keys; k && *k; k++) {
        gchar *raw = g_key_file_get_string(kf, MQTT_CFG_GROUP, *k, NULL);
        const char *v = raw ? g_strstrip(raw) : "";
        int bad = 0;
        if (!strcmp(*k, "username"))
            bad = set_field(out->username, v);
        else if (!strcmp(*k, "password"))
            bad = set_field(out->password, v);
        else if (!strcmp(*k, "client-id"))
            bad = set_field(out->client_id, v);
        else if (!strcmp(*k, "enable-tls"))
            out->enable_tls = flag_on(v);
        else if (!strcmp(*k, "tls-cafile"))
            bad = set_field(out->cafile, v);
        else if (!strcmp(*k, "tls-capath"))
            bad = set_field(out->capath, v);
        else if (!strcmp(*k, "tls-certfile"))
            bad = set_field(out->certfile, v);
        else if (!strcmp(*k, "tls-keyfile"))
            bad = set_field(out->keyfile, v);
        else if (!strcmp(*k, "share-connection"))
            out->share_connection = flag_on(v);
        else if (!strcmp(*k, "set-threaded"))
            out->set_threaded = v[0] ? flag_on(v) : 1;
        else if (!strcmp(*k, "loop-timeout") && v[0])
            bad = cfg_loop_timeout(v, out);
        else if (!strcmp(*k, "keep-alive") && v[0])
            bad = cfg_keep_alive(v, out);
        g_free(raw);
        if (bad)
            goto done;
    }
    /* DS: TLS needs a CA file or a CA directory. */
    if (out->enable_tls && !out->cafile[0] && !out->capath[0])
        goto done;
    rc = 0;
done:
    g_strfreev(keys);
    g_key_file_free(kf);
    return rc;
}

/* DS forms: host;port | host;port;topic (the topic field is kept for backward compatibility). */
static int parse_ds_conn(const char *s, MsgapiMqttConfig *out)
{
    gchar **f = g_strsplit(s, ";", -1);
    guint n = g_strv_length(f);
    int rc = -1;
    if (n < 2 || n > 3 || !f[0][0] || !f[1][0])
        goto done;
    if (set_field(out->host, f[0]) || parse_int(f[1], 1, 65535, &out->port))
        goto done;
    if (n == 3 && set_field(out->topic, f[2]))
        goto done;
    rc = 0;
done:
    g_strfreev(f);
    return rc;
}

/* mainstream extension: [user[:pass]@]host[:port][/...] (after the mqtt:// prefix). */
static int parse_uri(const char *s, MsgapiMqttConfig *out)
{
    gchar *buf = g_strdup(s);
    char *rest = buf;
    int rc = -1;
    char *slash = strchr(buf, '/');
    if (slash)
        *slash = '\0';
    char *at = strrchr(buf, '@');
    if (at) {
        *at = '\0';
        rest = at + 1;
        char *colon = strchr(buf, ':');
        const char *pass = "";
        if (colon) {
            *colon = '\0';
            pass = colon + 1;
        }
        if (set_field(out->username, buf) || set_field(out->password, pass))
            goto done;
    }
    char *colon = strrchr(rest, ':');
    if (colon) {
        *colon = '\0';
        if (parse_int(colon + 1, 1, 65535, &out->port))
            goto done;
    }
    if (!rest[0] || set_field(out->host, rest))
        goto done;
    rc = 0;
done:
    g_free(buf);
    return rc;
}

static int parse_conn(const char *connection_str, MsgapiMqttConfig *out)
{
    if (!connection_str)
        return -1;
    const char *p = connection_str;
    if (g_str_has_prefix(p, "mqtt://"))
        p += 7;
    else if (g_str_has_prefix(p, "mqtt:"))
        p += 5;
    if (!p[0])
        return -1;
    return strchr(p, ';') ? parse_ds_conn(p, out) : parse_uri(p, out);
}

static void set_defaults(MsgapiMqttConfig *out)
{
    memset(out, 0, sizeof *out);
    out->port = MSGAPI_MQTT_DEFAULT_PORT;
    out->loop_timeout = MSGAPI_MQTT_DEFAULT_LOOP_TIMEOUT;
    out->keep_alive = MSGAPI_MQTT_DEFAULT_KEEP_ALIVE;
    out->set_threaded = 1;
}

int msgapi_mqtt_parse_config(const char *connection_str, const char *config_path,
                             MsgapiMqttConfig *out)
{
    if (!out)
        return -1;
    set_defaults(out);
    if (config_path && config_path[0] && load_cfg(config_path, out))
        return -1;
    if (parse_conn(connection_str, out))
        return -1;
    /* DS: the environment overrides credentials from every other source when set. */
    const char *env_user = g_getenv(MQTT_ENV_USER);
    const char *env_pass = g_getenv(MQTT_ENV_PASSWORD);
    if (env_user && set_field(out->username, env_user))
        return -1;
    if (env_pass && set_field(out->password, env_pass))
        return -1;
    return 0;
}

const char *msgapi_mqtt_resolve_topic(const MsgapiMqttConfig *cfg, const char *topic)
{
    if (topic && topic[0])
        return topic;
    if (cfg && cfg->topic[0])
        return cfg->topic;
    return NULL;
}

int msgapi_mqtt_do_work_timeout(const MsgapiMqttConfig *cfg)
{
    return cfg && cfg->loop_timeout_set ? cfg->loop_timeout : 0;
}

NvDsMsgApiErrorType msgapi_mqtt_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                     int max_len)
{
    if (!output_str || max_len <= 0)
        return NVDS_MSGAPI_ERR;
    output_str[0] = '\0';
    if (!cfg || !cfg[0])
        return NVDS_MSGAPI_ERR;

    GKeyFile *kf = g_key_file_new();
    NvDsMsgApiErrorType rc = NVDS_MSGAPI_ERR;
    gchar *share = NULL, *user = NULL, *pass = NULL;
    MsgapiMqttConfig *c = NULL;
    if (!g_key_file_load_from_file(kf, cfg, G_KEY_FILE_NONE, NULL) ||
        !g_key_file_has_group(kf, MQTT_CFG_GROUP))
        goto done;
    share = g_key_file_get_string(kf, MQTT_CFG_GROUP, "share-connection", NULL);
    if (!flag_on(share ? g_strstrip(share) : NULL)) {
        rc = NVDS_MSGAPI_OK;
        goto done;
    }
    if (max_len < MSGAPI_MQTT_SIGNATURE_LEN)
        goto done;

    /* DS inputs: host and port from the connection string, credentials from the cfg only. */
    c = g_new(MsgapiMqttConfig, 1);
    set_defaults(c);
    user = g_key_file_get_string(kf, MQTT_CFG_GROUP, "username", NULL);
    pass = g_key_file_get_string(kf, MQTT_CFG_GROUP, "password", NULL);
    if (set_field(c->username, user ? g_strstrip(user) : "") ||
        set_field(c->password, pass ? g_strstrip(pass) : "") || parse_conn(broker_str, c))
        goto done;
    gchar *id = g_strdup_printf("%s;%d;%s;%s", c->host, c->port, c->username, c->password);
    gchar *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
    g_free(id);
    if (hex) {
        g_strlcpy(output_str, hex, (gsize)max_len);
        g_free(hex);
        rc = NVDS_MSGAPI_OK;
    }
done:
    g_free(c);
    g_free(share);
    g_free(user);
    g_free(pass);
    g_key_file_free(kf);
    return rc;
}

const char *msgapi_mqtt_get_protocol_name(void)
{
    return MSGAPI_MQTT_PROTOCOL;
}

const char *msgapi_mqtt_getversion(void)
{
    return MSGAPI_MQTT_VERSION;
}

#ifdef MAINSTREAM_HAVE_MOSQUITTO
#include <limits.h>

#include <mosquitto.h>

/* Loop slice while waiting for a handshake / ack, so deadlines are honoured. */
#define MQTT_PUMP_SLICE_MS 50

typedef struct PendingSend {
    nvds_msgapi_send_cb_t cb;
    void *user;
} PendingSend;

typedef struct MqttConn {
    int kind;
    struct mosquitto *mosq;
    MsgapiMqttConfig cfg;
    nvds_msgapi_connect_cb_t connect_cb;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
    int subscribed;
    int connecting; /* inside connect: the outcome is reported there, not from callbacks */
    int closing;    /* inside disconnect: no SERVICE_DOWN */
    int connack;    /* 0 none yet, 1 accepted, -1 refused */
    gint down;      /* SERVICE_DOWN already reported */
    gint pending_subacks;
    gint sub_refused;
    GMutex lock;         /* pending / early */
    GRecMutex loop_lock; /* one mosquitto_loop at a time (do_work thread vs. sync calls) */
    GHashTable *pending; /* mid -> PendingSend* (send callbacks waiting for on_publish) */
    GHashTable *early;   /* mid -> flag + 1 (on_publish ran before the send registered) */
} MqttConn;

static void mqtt_lib_once(void)
{
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        mosquitto_lib_init();
        g_once_init_leave(&once, 1);
    }
}

/* Bound for handshakes / acks: loop-timeout, or the DS default when it is 0. */
static int wait_ms(const MqttConn *m)
{
    return m->cfg.loop_timeout > 0 ? m->cfg.loop_timeout : MSGAPI_MQTT_DEFAULT_LOOP_TIMEOUT;
}

static int is_conn_error(int rc)
{
    return rc == MOSQ_ERR_NO_CONN || rc == MOSQ_ERR_CONN_LOST;
}

/* SERVICE_DOWN once per handle, never from inside connect / disconnect. */
static void report_down(MqttConn *m)
{
    if (m->connecting || m->closing)
        return;
    if (!g_atomic_int_compare_and_exchange(&m->down, 0, 1))
        return;
    if (m->connect_cb)
        m->connect_cb((NvDsMsgApiHandle)m, NVDS_MSGAPI_EVT_SERVICE_DOWN);
}

/* A publish finished: run its callback, or park the result until the send registers. */
static void complete_send(MqttConn *m, int mid, NvDsMsgApiErrorType flag)
{
    gpointer key = GINT_TO_POINTER(mid);
    gpointer p = NULL;
    g_mutex_lock(&m->lock);
    if (!g_hash_table_steal_extended(m->pending, key, NULL, &p))
        g_hash_table_insert(m->early, key, GINT_TO_POINTER((int)flag + 1));
    g_mutex_unlock(&m->lock);
    PendingSend *ps = (PendingSend *)p;
    if (ps && ps->cb)
        ps->cb(ps->user, flag);
    g_free(ps);
}

static void register_send(MqttConn *m, int mid, nvds_msgapi_send_cb_t cb, void *user)
{
    gpointer key = GINT_TO_POINTER(mid);
    gpointer early = NULL;
    g_mutex_lock(&m->lock);
    if (g_hash_table_steal_extended(m->early, key, NULL, &early)) {
        g_mutex_unlock(&m->lock);
        if (cb)
            cb(user, (NvDsMsgApiErrorType)(GPOINTER_TO_INT(early) - 1));
        return;
    }
    PendingSend *p = g_new0(PendingSend, 1);
    p->cb = cb;
    p->user = user;
    g_hash_table_insert(m->pending, key, p);
    g_mutex_unlock(&m->lock);
}

/* Drop a send's callback (sync send gave up waiting); a late on_publish is then a no-op. */
static void forget_send(MqttConn *m, int mid)
{
    g_mutex_lock(&m->lock);
    PendingSend *p = g_hash_table_lookup(m->pending, GINT_TO_POINTER(mid));
    if (p) {
        p->cb = NULL;
        p->user = NULL;
    }
    g_mutex_unlock(&m->lock);
}

static void on_connect(struct mosquitto *mosq, void *obj, int rc, int flags,
                       const mosquitto_property *props)
{
    (void)mosq;
    (void)flags;
    (void)props;
    MqttConn *m = (MqttConn *)obj;
    m->connack = rc == 0 ? 1 : -1;
    if (m->connecting)
        return;
    /* CONNACK after connect returned (loop-timeout shorter than the handshake). */
    if (rc != 0)
        report_down(m);
    else if (m->connect_cb)
        m->connect_cb((NvDsMsgApiHandle)m, NVDS_MSGAPI_EVT_SUCCESS);
}

static void on_disconnect(struct mosquitto *mosq, void *obj, int rc,
                          const mosquitto_property *props)
{
    (void)mosq;
    (void)props;
    if (rc != 0)
        report_down((MqttConn *)obj);
}

static void on_publish(struct mosquitto *mosq, void *obj, int mid, int reason_code,
                       const mosquitto_property *props)
{
    (void)mosq;
    (void)props;
    /* MQTT v5 reason codes >= 0x80 are failures (DS). */
    complete_send((MqttConn *)obj, mid, reason_code > 127 ? NVDS_MSGAPI_ERR : NVDS_MSGAPI_OK);
}

static void on_subscribe(struct mosquitto *mosq, void *obj, int mid, int qos_count,
                         const int *granted_qos, const mosquitto_property *props)
{
    (void)mosq;
    (void)mid;
    (void)props;
    MqttConn *m = (MqttConn *)obj;
    for (int i = 0; i < qos_count; i++)
        if (granted_qos[i] > 2)
            g_atomic_int_set(&m->sub_refused, 1);
    g_atomic_int_add(&m->pending_subacks, -1);
}

static void on_message(struct mosquitto *mosq, void *obj, const struct mosquitto_message *msg,
                       const mosquitto_property *props)
{
    (void)mosq;
    (void)props;
    MqttConn *m = (MqttConn *)obj;
    if (m->sub_cb && msg)
        m->sub_cb(NVDS_MSGAPI_OK, msg->payload, msg->payloadlen, msg->topic, m->sub_user);
}

typedef int (*pump_done_fn)(MqttConn *m, void *arg);

/* mosquitto_loop until done() or ms elapse (at least one pass). Returns the last loop rc. */
static int pump(MqttConn *m, int ms, pump_done_fn done, void *arg)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    int rc = MOSQ_ERR_SUCCESS;
    for (int first = 1;; first = 0) {
        if (done && done(m, arg))
            break;
        gint64 left = (end - g_get_monotonic_time()) / 1000;
        if (left <= 0 && !first)
            break;
        g_rec_mutex_lock(&m->loop_lock);
        rc = mosquitto_loop(m->mosq, (int)CLAMP(left, 0, MQTT_PUMP_SLICE_MS), 1);
        g_rec_mutex_unlock(&m->loop_lock);
        if (rc != MOSQ_ERR_SUCCESS)
            break;
    }
    return rc;
}

static int connack_seen(MqttConn *m, void *arg)
{
    (void)arg;
    return m->connack != 0;
}

static int subacks_done(MqttConn *m, void *arg)
{
    (void)arg;
    return g_atomic_int_get(&m->pending_subacks) <= 0;
}

static void conn_free(MqttConn *m)
{
    if (m->mosq)
        mosquitto_destroy(m->mosq);
    m->mosq = NULL;
    /* Every accepted send_async gets exactly one callback: fail those still pending. */
    GList *left = NULL;
    GHashTableIter it;
    gpointer v;
    g_mutex_lock(&m->lock);
    g_hash_table_iter_init(&it, m->pending);
    while (g_hash_table_iter_next(&it, NULL, &v)) {
        left = g_list_prepend(left, v);
        g_hash_table_iter_steal(&it);
    }
    g_mutex_unlock(&m->lock);
    for (GList *l = left; l; l = l->next) {
        PendingSend *p = (PendingSend *)l->data;
        if (p->cb)
            p->cb(p->user, NVDS_MSGAPI_ERR);
        g_free(p);
    }
    g_list_free(left);
    g_hash_table_destroy(m->pending);
    g_hash_table_destroy(m->early);
    g_mutex_clear(&m->lock);
    g_rec_mutex_clear(&m->loop_lock);
    g_free(m);
}

/* Transport failure during connect: SERVICE_DOWN with a NULL handle (the handle is freed). */
static NvDsMsgApiHandle connect_fail(MqttConn *m, nvds_msgapi_connect_cb_t connect_cb)
{
    conn_free(m);
    if (connect_cb)
        connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
    return NULL;
}

NvDsMsgApiHandle msgapi_mqtt_connect_config(char *connection_str,
                                            nvds_msgapi_connect_cb_t connect_cb, char *config_path)
{
    MqttConn *m = g_new0(MqttConn, 1);
    m->kind = MSGAPI_KIND_MQTT;
    m->connect_cb = connect_cb;
    g_mutex_init(&m->lock);
    g_rec_mutex_init(&m->loop_lock);
    m->pending = g_hash_table_new(g_direct_hash, g_direct_equal);
    m->early = g_hash_table_new(g_direct_hash, g_direct_equal);

    /* Config and client setup errors fail without a connect attempt or event (DS). */
    if (msgapi_mqtt_parse_config(connection_str, config_path, &m->cfg)) {
        conn_free(m);
        return NULL;
    }
    mqtt_lib_once();
    const MsgapiMqttConfig *c = &m->cfg;
    m->mosq = mosquitto_new(c->client_id[0] ? c->client_id : NULL, true, m);
    if (!m->mosq) {
        conn_free(m);
        return NULL;
    }
    if (c->enable_tls) {
        /* certfile / keyfile are used only as a pair (DS). */
        int pair = c->certfile[0] && c->keyfile[0];
        if (mosquitto_tls_set(m->mosq, c->cafile[0] ? c->cafile : NULL,
                              c->capath[0] ? c->capath : NULL, pair ? c->certfile : NULL,
                              pair ? c->keyfile : NULL, NULL) != MOSQ_ERR_SUCCESS) {
            conn_free(m);
            return NULL;
        }
    }
    if (c->set_threaded)
        mosquitto_threaded_set(m->mosq, true);
    mosquitto_connect_v5_callback_set(m->mosq, on_connect);
    mosquitto_disconnect_v5_callback_set(m->mosq, on_disconnect);
    mosquitto_publish_v5_callback_set(m->mosq, on_publish);
    mosquitto_subscribe_v5_callback_set(m->mosq, on_subscribe);
    mosquitto_message_v5_callback_set(m->mosq, on_message);
    if ((c->username[0] || c->password[0]) &&
        mosquitto_username_pw_set(m->mosq, c->username, c->password) != MOSQ_ERR_SUCCESS) {
        conn_free(m);
        return NULL;
    }

    m->connecting = 1;
    if (mosquitto_connect(m->mosq, c->host, c->port, c->keep_alive) != MOSQ_ERR_SUCCESS)
        return connect_fail(m, connect_cb);
    /* Wait (bounded by loop-timeout) for CONNACK so the caller gets a usable handle. */
    int rc = pump(m, wait_ms(m), connack_seen, NULL);
    m->connecting = 0;
    if (rc != MOSQ_ERR_SUCCESS || m->connack < 0)
        return connect_fail(m, connect_cb);
    /* connack == 0: CONNACK still in flight; on_connect reports it from do_work (DS). */
    if (m->connack > 0 && connect_cb)
        connect_cb((NvDsMsgApiHandle)m, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)m;
}

NvDsMsgApiHandle msgapi_mqtt_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    return msgapi_mqtt_connect_config(connection_str, connect_cb, NULL);
}

/* Shared argument checks + publish; *mid is set on success. */
static NvDsMsgApiErrorType publish(MqttConn *m, char *topic, const uint8_t *payload, size_t nbuf,
                                   int qos, int *mid)
{
    if (!m || !m->mosq || !payload || nbuf == 0 || nbuf > INT_MAX)
        return NVDS_MSGAPI_ERR;
    const char *t = msgapi_mqtt_resolve_topic(&m->cfg, topic);
    if (!t || g_atomic_int_get(&m->down))
        return NVDS_MSGAPI_ERR;
    int rc = mosquitto_publish(m->mosq, mid, t, (int)nbuf, payload, qos, false);
    if (rc != MOSQ_ERR_SUCCESS) {
        if (is_conn_error(rc))
            report_down(m);
        return NVDS_MSGAPI_ERR;
    }
    return NVDS_MSGAPI_OK;
}

NvDsMsgApiErrorType msgapi_mqtt_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                           size_t nbuf, nvds_msgapi_send_cb_t send_callback,
                                           void *user_ptr)
{
    MqttConn *m = (MqttConn *)h;
    int mid = 0;
    /* DS: QoS 0; the callback runs from the publish callback during do_work. */
    if (publish(m, topic, payload, nbuf, 0, &mid) != NVDS_MSGAPI_OK)
        return NVDS_MSGAPI_ERR;
    register_send(m, mid, send_callback, user_ptr);
    return NVDS_MSGAPI_OK;
}

typedef struct SyncWait {
    int done;
    NvDsMsgApiErrorType flag;
} SyncWait;

static void sync_done_cb(void *user, NvDsMsgApiErrorType flag)
{
    SyncWait *w = (SyncWait *)user;
    w->flag = flag;
    w->done = 1;
}

static int sync_done(MqttConn *m, void *arg)
{
    (void)m;
    return ((SyncWait *)arg)->done;
}

/* mainstream extension (DS returns ERR): QoS 1 publish, wait for PUBACK within loop-timeout. */
NvDsMsgApiErrorType msgapi_mqtt_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                     size_t nbuf)
{
    MqttConn *m = (MqttConn *)h;
    int mid = 0;
    if (publish(m, topic, payload, nbuf, 1, &mid) != NVDS_MSGAPI_OK)
        return NVDS_MSGAPI_ERR;
    SyncWait w = {0, NVDS_MSGAPI_ERR};
    register_send(m, mid, sync_done_cb, &w);
    int rc = pump(m, wait_ms(m), sync_done, &w);
    if (!w.done)
        forget_send(m, mid);
    if (is_conn_error(rc))
        report_down(m);
    return w.done ? w.flag : NVDS_MSGAPI_ERR;
}

NvDsMsgApiErrorType msgapi_mqtt_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    MqttConn *m = (MqttConn *)h;
    if (!m || !m->mosq || !topics || num_topics <= 0 || !cb)
        return NVDS_MSGAPI_ERR;
    /* DS: one subscription per connection. */
    if (m->subscribed || g_atomic_int_get(&m->down))
        return NVDS_MSGAPI_ERR;
    m->sub_cb = cb;
    m->sub_user = user;
    g_atomic_int_set(&m->sub_refused, 0);
    g_atomic_int_set(&m->pending_subacks, 0);
    for (int i = 0; i < num_topics; i++) {
        int rc = mosquitto_subscribe(m->mosq, NULL, topics[i], 0);
        if (rc != MOSQ_ERR_SUCCESS) {
            if (is_conn_error(rc))
                report_down(m);
            return NVDS_MSGAPI_ERR;
        }
        g_atomic_int_inc(&m->pending_subacks);
    }
    /* Wait for the SUBACKs so a publish right after subscribe is not missed. */
    int rc = pump(m, wait_ms(m), subacks_done, NULL);
    if (is_conn_error(rc)) {
        report_down(m);
        return NVDS_MSGAPI_ERR;
    }
    if (g_atomic_int_get(&m->sub_refused))
        return NVDS_MSGAPI_ERR;
    m->subscribed = 1;
    return NVDS_MSGAPI_OK;
}

void msgapi_mqtt_do_work(NvDsMsgApiHandle h)
{
    MqttConn *m = (MqttConn *)h;
    if (!m || !m->mosq)
        return;
    g_rec_mutex_lock(&m->loop_lock);
    int rc = mosquitto_loop(m->mosq, msgapi_mqtt_do_work_timeout(&m->cfg), 1);
    g_rec_mutex_unlock(&m->loop_lock);
    if (is_conn_error(rc))
        report_down(m);
}

NvDsMsgApiErrorType msgapi_mqtt_disconnect(NvDsMsgApiHandle h)
{
    MqttConn *m = (MqttConn *)h;
    if (!m)
        return NVDS_MSGAPI_ERR;
    m->closing = 1;
    /* Flush queued publishes and DISCONNECT; the loop ends once the socket closes. */
    if (m->mosq && mosquitto_disconnect(m->mosq) == MOSQ_ERR_SUCCESS)
        pump(m, wait_ms(m), NULL, NULL);
    conn_free(m);
    return NVDS_MSGAPI_OK;
}
#endif
