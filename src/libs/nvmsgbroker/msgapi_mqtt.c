/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifdef MAINSTREAM_HAVE_MOSQUITTO
#include <stddef.h>
#include "msgapi_internal.h"

#include <mosquitto.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <glib.h>

typedef struct MqttConn {
    int kind;
    struct mosquitto *mosq;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
    int connected;
} MqttConn;

static void parse_mqtt(const char *s, char *host, size_t hn, int *port, char *user, size_t un,
                       char *pass, size_t pn)
{
    g_strlcpy(host, "127.0.0.1", hn);
    *port = 1883;
    user[0] = '\0';
    pass[0] = '\0';

    const char *p = s ? s : "";
    if (g_str_has_prefix(p, "mqtt://"))
        p += 7;
    else if (g_str_has_prefix(p, "mqtt:"))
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
        if (slash)
            *slash = '\0';
        char *colon = strrchr(rest, ':');
        if (colon) {
            *colon = '\0';
            *port = atoi(colon + 1);
        }
        if (rest[0])
            g_strlcpy(host, rest, hn);
    }

    const char *eu = getenv("USER_MQTT");
    const char *ep = getenv("PASSWORD_MQTT");
    if (eu && eu[0])
        g_strlcpy(user, eu, un);
    if (ep && ep[0])
        g_strlcpy(pass, ep, pn);
}

static void on_mqtt_message(struct mosquitto *mosq, void *obj, const struct mosquitto_message *msg)
{
    (void)mosq;
    MqttConn *m = (MqttConn *)obj;
    if (!m || !m->sub_cb || !msg)
        return;
    m->sub_cb(NVDS_MSGAPI_OK, msg->payload, msg->payloadlen, (char *)msg->topic, m->sub_user);
}

static void on_mqtt_connect(struct mosquitto *mosq, void *obj, int rc)
{
    (void)mosq;
    MqttConn *m = (MqttConn *)obj;
    if (m)
        m->connected = (rc == 0);
}

static void mqtt_lib_once(void)
{
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        mosquitto_lib_init();
        g_once_init_leave(&once, 1);
    }
}

NvDsMsgApiHandle msgapi_mqtt_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    mqtt_lib_once();
    char host[256], user[64], pass[64];
    int port = 1883;
    parse_mqtt(connection_str, host, sizeof host, &port, user, sizeof user, pass, sizeof pass);

    MqttConn *m = g_new0(MqttConn, 1);
    m->kind = MSGAPI_KIND_MQTT;
    char cid[96];
    g_snprintf(cid, sizeof cid, "mainstream-nvmsg-%ld-%p", (long)getpid(), (void *)m);
    m->mosq = mosquitto_new(cid, 1, m);
    if (!m->mosq) {
        g_free(m);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    mosquitto_message_callback_set(m->mosq, on_mqtt_message);
    mosquitto_connect_callback_set(m->mosq, on_mqtt_connect);
    if (user[0])
        mosquitto_username_pw_set(m->mosq, user, pass[0] ? pass : NULL);
    int st = mosquitto_connect(m->mosq, host, port, 60);
    if (st != MOSQ_ERR_SUCCESS) {
        mosquitto_destroy(m->mosq);
        g_free(m);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    /* Drain CONNACK so subscribe/publish are not racing the handshake. */
    for (int i = 0; i < 50 && !m->connected; i++)
        mosquitto_loop(m->mosq, 20, 1);
    if (!m->connected) {
        mosquitto_destroy(m->mosq);
        g_free(m);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)m, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)m;
}

NvDsMsgApiErrorType msgapi_mqtt_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                     size_t nbuf)
{
    MqttConn *m = (MqttConn *)h;
    if (!m || !m->mosq || !payload || !m->connected)
        return NVDS_MSGAPI_ERR;
    const char *t = topic && topic[0] ? topic : "test";
    int st = mosquitto_publish(m->mosq, NULL, t, (int)nbuf, payload, 1, 0);
    if (st != MOSQ_ERR_SUCCESS)
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < 25; i++)
        mosquitto_loop(m->mosq, 20, 1);
    return NVDS_MSGAPI_OK;
}

NvDsMsgApiErrorType msgapi_mqtt_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                          nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    MqttConn *m = (MqttConn *)h;
    if (!m || !m->mosq || !cb || num_topics <= 0 || !topics || !m->connected)
        return NVDS_MSGAPI_ERR;
    m->sub_cb = cb;
    m->sub_user = user;
    for (int i = 0; i < num_topics; i++) {
        if (!topics[i])
            return NVDS_MSGAPI_ERR;
        if (mosquitto_subscribe(m->mosq, NULL, topics[i], 1) != MOSQ_ERR_SUCCESS)
            return NVDS_MSGAPI_ERR;
    }
    for (int i = 0; i < 25; i++)
        mosquitto_loop(m->mosq, 20, 1);
    return NVDS_MSGAPI_OK;
}

void msgapi_mqtt_do_work(NvDsMsgApiHandle h)
{
    MqttConn *m = (MqttConn *)h;
    if (!m || !m->mosq)
        return;
    mosquitto_loop(m->mosq, 0, 1);
}

NvDsMsgApiErrorType msgapi_mqtt_disconnect(NvDsMsgApiHandle h)
{
    MqttConn *m = (MqttConn *)h;
    if (!m)
        return NVDS_MSGAPI_ERR;
    if (m->mosq) {
        mosquitto_disconnect(m->mosq);
        mosquitto_loop(m->mosq, 50, 1);
        mosquitto_destroy(m->mosq);
    }
    g_free(m);
    return NVDS_MSGAPI_OK;
}
#endif
