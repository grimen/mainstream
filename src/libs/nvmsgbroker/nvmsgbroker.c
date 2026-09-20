/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* nv_msgbroker_* over the built-in nvds_msgapi file/mem adapter. */
#include <stddef.h>
#include <string.h>

#include "nvds_msgapi.h"
#include "nvmsgbroker.h"

#include <glib.h>

typedef struct Broker {
    NvDsMsgApiHandle api;
    nv_msgbroker_connect_cb_t connect_cb;
    nv_msgbroker_subscribe_cb_t sub_cb;
    void *sub_user;
} Broker;

static void api_connect_cb(NvDsMsgApiHandle h, NvDsMsgApiEventType ev)
{
    (void)h;
    (void)ev;
}

static void api_sub_cb(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    Broker *b = (Broker *)user;
    if (b && b->sub_cb)
        b->sub_cb(flag == NVDS_MSGAPI_OK ? NV_MSGBROKER_API_OK : NV_MSGBROKER_API_ERR, msg, msg_len,
                  topic, b->sub_user);
}

NvMsgBrokerClientHandle nv_msgbroker_connect(char *broker_conn_str, char *broker_proto_lib,
                                             nv_msgbroker_connect_cb_t connect_cb, char *cfg)
{
    (void)broker_proto_lib;
    Broker *b = g_new0(Broker, 1);
    b->connect_cb = connect_cb;
    b->api = nvds_msgapi_connect(broker_conn_str, api_connect_cb, cfg);
    if (!b->api) {
        g_free(b);
        return NULL;
    }
    if (connect_cb)
        connect_cb((NvMsgBrokerClientHandle)b, NV_MSGBROKER_API_OK);
    return (NvMsgBrokerClientHandle)b;
}

NvMsgBrokerErrorType nv_msgbroker_send_async(NvMsgBrokerClientHandle h_ptr,
                                             NvMsgBrokerClientMsg message,
                                             nv_msgbroker_send_cb_t cb, void *user_ctx)
{
    Broker *b = (Broker *)h_ptr;
    if (!b || !b->api)
        return NV_MSGBROKER_API_ERR;
    NvDsMsgApiErrorType e = nvds_msgapi_send_async(
        b->api, message.topic, (const uint8_t *)message.payload, message.payload_len, NULL, NULL);
    if (cb)
        cb(user_ctx, e == NVDS_MSGAPI_OK ? NV_MSGBROKER_API_OK : NV_MSGBROKER_API_ERR);
    return e == NVDS_MSGAPI_OK ? NV_MSGBROKER_API_OK : NV_MSGBROKER_API_ERR;
}

NvMsgBrokerErrorType nv_msgbroker_subscribe(NvMsgBrokerClientHandle h_ptr, char **topics,
                                            int num_topics, nv_msgbroker_subscribe_cb_t cb,
                                            void *user_ctx)
{
    Broker *b = (Broker *)h_ptr;
    if (!b || !b->api || !topics || num_topics <= 0 || !cb)
        return NV_MSGBROKER_API_ERR;
    b->sub_cb = cb;
    b->sub_user = user_ctx;
    NvDsMsgApiErrorType e = nvds_msgapi_subscribe(b->api, topics, num_topics, api_sub_cb, b);
    return e == NVDS_MSGAPI_OK ? NV_MSGBROKER_API_OK : NV_MSGBROKER_API_ERR;
}

NvMsgBrokerErrorType nv_msgbroker_disconnect(NvMsgBrokerClientHandle h_ptr)
{
    Broker *b = (Broker *)h_ptr;
    if (!b)
        return NV_MSGBROKER_API_ERR;
    nvds_msgapi_do_work(b->api);
    nvds_msgapi_disconnect(b->api);
    g_free(b);
    return NV_MSGBROKER_API_OK;
}

char *nv_msgbroker_version(void)
{
    return (char *)NV_MSGBROKER_VERSION;
}
