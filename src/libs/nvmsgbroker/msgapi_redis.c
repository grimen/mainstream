/* SPDX-License-Identifier: Apache-2.0 */
#ifdef MAINSTREAM_HAVE_HIREDIS
#include <stddef.h>
#include "msgapi_internal.h"

#include <hiredis/hiredis.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <glib.h>

/*
 * SUBSCRIBE puts a hiredis context into pub/sub mode: later PUBLISH on the
 * same fd is invalid. Keep a command/publish context and a subscribe context.
 */
typedef struct RedisConn {
    int kind;
    redisContext *pub;
    redisContext *sub;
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
    char *slash = strchr(host, '/');
    if (slash)
        *slash = '\0';
    char *colon = strchr(host, ':');
    *port = 6379;
    if (colon) {
        *colon = '\0';
        *port = atoi(colon + 1);
    }
}

static redisContext *redis_dial(const char *host, int port)
{
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    redisContext *c = redisConnectWithTimeout(host, port, tv);
    if (!c || c->err) {
        if (c)
            redisFree(c);
        return NULL;
    }
    return c;
}

NvDsMsgApiHandle msgapi_redis_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb)
{
    char host[256];
    int port = 6379;
    parse_redis(connection_str, host, sizeof host, &port);
    RedisConn *r = g_new0(RedisConn, 1);
    r->kind = MSGAPI_KIND_REDIS;
    r->pub = redis_dial(host, port);
    r->sub = redis_dial(host, port);
    if (!r->pub || !r->sub) {
        if (r->pub)
            redisFree(r->pub);
        if (r->sub)
            redisFree(r->sub);
        g_free(r);
        if (connect_cb)
            connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
        return NULL;
    }
    struct timeval sub_tv = {.tv_sec = 0, .tv_usec = 100 * 1000};
    redisSetTimeout(r->sub, sub_tv);
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)r, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)r;
}

NvDsMsgApiErrorType msgapi_redis_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !r->pub || !payload)
        return NVDS_MSGAPI_ERR;
    redisReply *rep =
        redisCommand(r->pub, "PUBLISH %s %b", topic ? topic : "test", payload, (size_t)nbuf);
    if (!rep || rep->type == REDIS_REPLY_ERROR) {
        if (rep)
            freeReplyObject(rep);
        return NVDS_MSGAPI_ERR;
    }
    freeReplyObject(rep);
    return NVDS_MSGAPI_OK;
}

NvDsMsgApiErrorType msgapi_redis_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !r->sub || !cb || num_topics <= 0 || !topics)
        return NVDS_MSGAPI_ERR;
    r->sub_cb = cb;
    r->sub_user = user;
    for (int i = 0; i < num_topics; i++) {
        if (!topics[i])
            return NVDS_MSGAPI_ERR;
        redisReply *rep = redisCommand(r->sub, "SUBSCRIBE %s", topics[i]);
        if (!rep || rep->type == REDIS_REPLY_ERROR) {
            if (rep)
                freeReplyObject(rep);
            return NVDS_MSGAPI_ERR;
        }
        freeReplyObject(rep);
    }
    r->subscribed = 1;
    return NVDS_MSGAPI_OK;
}

void msgapi_redis_do_work(NvDsMsgApiHandle h)
{
    RedisConn *r = (RedisConn *)h;
    if (!r || !r->sub || !r->subscribed)
        return;
    for (;;) {
        redisReply *rep = NULL;
        /* replies hiredis has already buffered are invisible to poll() */
        if (redisReaderGetReply(r->sub->reader, (void **)&rep) != REDIS_OK)
            break;
        if (!rep) {
            struct pollfd pfd = {.fd = r->sub->fd, .events = POLLIN};
            if (r->sub->fd < 0 || poll(&pfd, 1, 0) <= 0)
                break;
            if (redisGetReply(r->sub, (void **)&rep) != REDIS_OK || !rep)
                break;
        }
        if (rep->type == REDIS_REPLY_ARRAY && rep->elements >= 3 && r->sub_cb && rep->element[0] &&
            rep->element[0]->str && strcmp(rep->element[0]->str, "message") == 0 &&
            rep->element[2]) {
            const char *topic =
                (rep->element[1] && rep->element[1]->str) ? rep->element[1]->str : "";
            r->sub_cb(NVDS_MSGAPI_OK, rep->element[2]->str, (int)rep->element[2]->len,
                      (char *)topic, r->sub_user);
        }
        freeReplyObject(rep);
    }
}

NvDsMsgApiErrorType msgapi_redis_disconnect(NvDsMsgApiHandle h)
{
    RedisConn *r = (RedisConn *)h;
    if (!r)
        return NVDS_MSGAPI_ERR;
    if (r->pub)
        redisFree(r->pub);
    if (r->sub)
        redisFree(r->sub);
    g_free(r);
    return NVDS_MSGAPI_OK;
}
#endif
