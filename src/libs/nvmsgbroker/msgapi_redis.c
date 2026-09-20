/* SPDX-License-Identifier: Apache-2.0 */
#ifdef MAINSTREAM_HAVE_HIREDIS
#include <stddef.h>
#include "msgapi_internal.h"

#include <hiredis/hiredis.h>
#include <string.h>

#include <glib.h>

typedef struct RedisConn {
    int kind;
    redisContext *c;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
    int subscribed;
} RedisConn;

static void parse_redis(const char *s, char *host, size_t hn, int *port)
{
    const char *p = s ? s : "127.0.0.1:6379";
    if (g_str_has_prefix(p, "redis://"))
        p += 8;
    else if (g_str_has_prefix(p, "redis:"))
        p += 6;
    g_strlcpy(host, p, hn);
    char *colon = strchr(host, ':');
    *port = 6379;
    if (colon) {
        *colon = '\0';
        *port = atoi(colon + 1);
    }
}

NvDsMsgApiHandle msgapi_redis_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    char host[256];
    int port = 6379;
    parse_redis(connection_str, host, sizeof host, &port);
    RedisConn *r = g_new0(RedisConn, 1);
    r->kind = MSGAPI_KIND_REDIS;
    r->c = redisConnect(host, port);
    if (!r->c || r->c->err) {
        if (r->c)
            redisFree(r->c);
        g_free(r);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)r, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)r;
}

NvDsMsgApiErrorType msgapi_redis_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !r->c || !payload)
        return NVDS_MSGAPI_ERR;
    redisReply *rep =
        redisCommand(r->c, "PUBLISH %s %b", topic ? topic : "test", payload, (size_t)nbuf);
    if (!rep)
        return NVDS_MSGAPI_ERR;
    freeReplyObject(rep);
    return NVDS_MSGAPI_OK;
}

NvDsMsgApiErrorType msgapi_redis_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !r->c || !cb || num_topics <= 0)
        return NVDS_MSGAPI_ERR;
    r->sub_cb = cb;
    r->sub_user = user;
    for (int i = 0; i < num_topics; i++) {
        redisReply *rep = redisCommand(r->c, "SUBSCRIBE %s", topics[i]);
        if (rep)
            freeReplyObject(rep);
    }
    r->subscribed = 1;
    return NVDS_MSGAPI_OK;
}

void msgapi_redis_do_work(NvDsMsgApiHandle h)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !r->c || !r->subscribed)
        return;
    redisReply *rep = NULL;
    if (redisGetReply(r->c, (void **)&rep) != REDIS_OK || !rep)
        return;
    if (rep->type == REDIS_REPLY_ARRAY && rep->elements >= 3 && r->sub_cb) {
        const char *kind = rep->element[0]->str;
        if (kind && strcmp(kind, "message") == 0) {
            r->sub_cb(NVDS_MSGAPI_OK, rep->element[2]->str, (int)rep->element[2]->len,
                      rep->element[1]->str, r->sub_user);
        }
    }
    freeReplyObject(rep);
}

NvDsMsgApiErrorType msgapi_redis_disconnect(NvDsMsgApiHandle h)
{
    RedisConn *r = (RedisConn *)h;
    if (!r)
        return NVDS_MSGAPI_ERR;
    if (r->c)
        redisFree(r->c);
    g_free(r);
    return NVDS_MSGAPI_OK;
}
#endif
