/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "nvds_msgapi.h"
#include "nvmsgbroker.h"

static int g_fail;
static int g_got;
static char g_last[64];

#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    (void)user;
    CHECK(flag == NVDS_MSGAPI_OK, "cb ok");
    CHECK(topic && strcmp(topic, "events") == 0, "topic");
    CHECK(msg_len == 5 && memcmp(msg, "hello", 5) == 0, "payload");
    g_got++;
    memcpy(g_last, msg, 5);
    g_last[5] = 0;
}

static void on_broker(NvMsgBrokerErrorType st, void *msg, int msglen, char *topic, void *user)
{
    (void)st;
    (void)topic;
    (void)user;
    CHECK(msglen == 3 && memcmp(msg, "xyz", 3) == 0, "broker payload");
    g_got++;
}

int main(void)
{
    CHECK(strcmp(nvds_msgapi_getversion(), "1.0") == 0, "version");
    CHECK(strcmp(nvds_msgapi_get_protocol_name(), "file") == 0, "proto");

    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)"mem:", NULL, NULL);
    CHECK(h != NULL, "connect");
    char *topics[] = {(char *)"events"};
    CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, NULL) == NVDS_MSGAPI_OK, "sub");
    CHECK(nvds_msgapi_send(h, (char *)"events", (const uint8_t *)"hello", 5) == NVDS_MSGAPI_OK,
          "send");
    nvds_msgapi_do_work(h);
    CHECK(g_got == 1, "loopback");
    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect");

    g_got = 0;
    NvMsgBrokerClientHandle bh = nv_msgbroker_connect((char *)"mem:", NULL, NULL, NULL);
    CHECK(bh != NULL, "broker connect");
    CHECK(nv_msgbroker_subscribe(bh, topics, 1, on_broker, NULL) == NV_MSGBROKER_API_OK, "bsub");
    NvMsgBrokerClientMsg m = {
        .topic = (char *)"events", .payload = (void *)"xyz", .payload_len = 3};
    CHECK(nv_msgbroker_send_async(bh, m, NULL, NULL) == NV_MSGBROKER_API_OK, "bsend");
    CHECK(nv_msgbroker_disconnect(bh) == NV_MSGBROKER_API_OK, "bdisc");
    CHECK(g_got == 1, "broker loopback on disconnect drain");
    CHECK(strcmp(nv_msgbroker_version(), "2.0") == 0, "broker version");

#ifdef MAINSTREAM_HAVE_RDKAFKA
    {
        NvDsMsgApiHandle kh = nvds_msgapi_connect((char *)"kafka://127.0.0.1:1", NULL, NULL);
        CHECK(kh != NULL, "kafka adapter constructs a producer");
        if (kh)
            nvds_msgapi_disconnect(kh);
        printf("kafka adapter: linked (rdkafka)\n");
    }
#else
    printf("SKIP kafka adapter (librdkafka not in this build; flake/install-cpu-deps)\n");
#endif
#ifdef MAINSTREAM_HAVE_HIREDIS
    {
        NvDsMsgApiHandle rh = nvds_msgapi_connect((char *)"redis://127.0.0.1:1", NULL, NULL);
        /* no redis server: connect may fail; adapter must not crash */
        if (rh)
            nvds_msgapi_disconnect(rh);
        printf("redis adapter: linked (hiredis)\n");
    }
#else
    printf("SKIP redis adapter (hiredis not in this build; flake/install-cpu-deps)\n");
#endif

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker: ok\n");
    return 0;
}
