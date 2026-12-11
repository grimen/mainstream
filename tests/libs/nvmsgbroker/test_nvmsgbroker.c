/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef MAINSTREAM_HAVE_RDKAFKA
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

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

#ifdef MAINSTREAM_HAVE_RDKAFKA
/* Count-only consume cb: kafka must not fake mem: loopback without a broker. */
static int g_kafka_got;

static void on_kafka_msg(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    (void)msg;
    (void)msg_len;
    (void)topic;
    (void)user;
    if (flag == NVDS_MSGAPI_OK)
        g_kafka_got++;
}

/* connect checks the endpoint (DS nvds_kafka_proto), so config tests need a
 * reachable one: a loopback listener that is not a Kafka broker. */
static int g_kafka_lfd = -1;
static char g_kafka_conn[64];

static void kafka_listener_open(void)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t sl = sizeof sa;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0 ||
        getsockname(fd, (struct sockaddr *)&sa, &sl) != 0) {
        if (fd >= 0)
            close(fd);
        snprintf(g_kafka_conn, sizeof g_kafka_conn, "kafka://127.0.0.1:1");
        return;
    }
    g_kafka_lfd = fd;
    snprintf(g_kafka_conn, sizeof g_kafka_conn, "kafka://127.0.0.1:%d", ntohs(sa.sin_port));
}

static char *write_tmp_cfg(const char *body)
{
    char tmpl[] = "/tmp/nvmsg-kafka-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return NULL;
    size_t n = strlen(body);
    if (write(fd, body, n) != (ssize_t)n) {
        close(fd);
        unlink(tmpl);
        return NULL;
    }
    close(fd);
    return strdup(tmpl);
}

static void expect_kafka_connect_fail(const char *body, const char *why)
{
    char *path = write_tmp_cfg(body);
    CHECK(path != NULL, "tmp cfg");
    if (!path)
        return;
    NvDsMsgApiHandle kh = nvds_msgapi_connect(g_kafka_conn, NULL, path);
    CHECK(kh == NULL, why);
    if (kh)
        nvds_msgapi_disconnect(kh);
    unlink(path);
    free(path);
}

/*
 * Contract (Security_Setup.md / cfg_kafka.txt):
 * nvds_msgapi_connect(..., config_path) reads [message-broker] proto-cfg and
 * applies security.protocol, sasl.*, ssl.ca.location via rd_kafka_conf_set.
 * Invalid values must fail connect (config_path is not ignored).
 * Consume/subscribe is bidirectional with produce; without a broker it must
 * not fake mem: delivery. Live consume SKIP is test_nvmsgbroker_live kafka.
 */
static void test_kafka_sasl(void)
{
    CHECK(nvds_msgapi_connect(g_kafka_conn, NULL, (char *)"/no/such/nvmsg-kafka.cfg") == NULL,
          "missing config_path fails (cfg is not ignored)");

    expect_kafka_connect_fail("[message-broker]\n"
                              "proto-cfg = \"security.protocol=not-a-protocol\"\n",
                              "invalid security.protocol is applied");
    expect_kafka_connect_fail("[message-broker]\n"
                              "proto-cfg = \"security.protocol=sasl_plaintext;"
                              "sasl.mechanism=NOT_A_MECH\"\n",
                              "invalid sasl.mechanism is applied");
    expect_kafka_connect_fail("[message-broker]\n"
                              "proto-cfg = \"ssl.ca.location=/no/such/ca.pem;"
                              "sasl.username=alice;sasl.password=secret;"
                              "security.protocol=not-a-protocol\"\n",
                              "ssl.ca.location + sasl.* + security.protocol multi-key");
    expect_kafka_connect_fail("[message-broker]\n"
                              "producer-proto-cfg = \"this.kafka.key.does.not.exist=1\"\n",
                              "invalid producer-proto-cfg is applied");

    char *cons_bad = write_tmp_cfg("[message-broker]\n"
                                   "consumer-proto-cfg = \"this.kafka.key.does.not.exist=1\"\n");
    CHECK(cons_bad != NULL, "consumer-proto-cfg tmp");
    if (cons_bad) {
        NvDsMsgApiHandle kh = nvds_msgapi_connect(g_kafka_conn, NULL, cons_bad);
        CHECK(kh != NULL, "producer still constructs with consumer-only proto-cfg");
        if (kh) {
            char *t[] = {(char *)"events"};
            CHECK(nvds_msgapi_subscribe(kh, t, 1, on_kafka_msg, NULL) == NVDS_MSGAPI_ERR,
                  "invalid consumer-proto-cfg is applied at subscribe");
            nvds_msgapi_disconnect(kh);
        }
        unlink(cons_bad);
        free(cons_bad);
    }

    char *ok = write_tmp_cfg(
        "[message-broker]\n"
        "consumer-group-id = mainstream-sasl-test\n"
        "proto-cfg = \"security.protocol=sasl_plaintext;sasl.mechanism=PLAIN;"
        "sasl.username=alice;sasl.password=secret;ssl.ca.location=/tmp/nvmsg-kafka-ca\"\n");
    CHECK(ok != NULL, "sasl cfg tmp");
    if (ok) {
        g_kafka_got = 0;
        NvDsMsgApiHandle kh = nvds_msgapi_connect(g_kafka_conn, NULL, ok);
        CHECK(kh != NULL, "SASL/TLS proto-cfg keys are accepted by rdkafka");
        if (kh) {
            char *t[] = {(char *)"events"};
            CHECK(nvds_msgapi_subscribe(kh, t, 1, on_kafka_msg, NULL) == NVDS_MSGAPI_OK,
                  "kafka consume/subscribe with SASL proto-cfg");
            nvds_msgapi_do_work(kh);
            CHECK(g_kafka_got == 0, "SASL consume without broker is not mem loopback");
            nvds_msgapi_disconnect(kh);
        }
        unlink(ok);
        free(ok);
    }
}
#endif

static int g_any;
static void on_any(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    (void)flag;
    (void)msg;
    (void)msg_len;
    (void)topic;
    (void)user;
    g_any++;
}

static int g_conn_ok;
static void on_broker_connect(NvMsgBrokerClientHandle h, NvMsgBrokerErrorType st)
{
    if (h && st == NV_MSGBROKER_API_OK)
        g_conn_ok++;
}

static int g_sent_ok;
static void on_broker_sent(void *user, NvMsgBrokerErrorType st)
{
    CHECK(user == (void *)&g_sent_ok, "send_async callback gets its user_ctx");
    if (st == NV_MSGBROKER_API_OK)
        g_sent_ok++;
}

/* Built-in mem / file adapter and nv_msgbroker_* through the public headers. */
static void test_api_contract(void)
{
    /* subscribe filters by topic; bad arguments and handles are errors. */
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)"mem:", NULL, NULL);
    CHECK(h != NULL, "mem connect");
    char *topics[] = {(char *)"wanted"};
    CHECK(nvds_msgapi_subscribe(h, topics, 1, NULL, NULL) == NVDS_MSGAPI_ERR,
          "subscribe without a callback is an error");
    g_any = 0;
    CHECK(nvds_msgapi_subscribe(h, topics, 1, on_any, NULL) == NVDS_MSGAPI_OK, "mem subscribe");
    CHECK(nvds_msgapi_send(h, (char *)"other", (const uint8_t *)"x", 1) == NVDS_MSGAPI_OK,
          "mem send to an unsubscribed topic");
    nvds_msgapi_do_work(h);
    CHECK(g_any == 0, "a topic outside the subscription is not delivered");
    /* Like every broker adapter: no topic list, or an empty one, is an error. */
    CHECK(nvds_msgapi_subscribe(h, NULL, 1, on_any, NULL) == NVDS_MSGAPI_ERR,
          "subscribe without a topic list is an error");
    CHECK(nvds_msgapi_subscribe(h, topics, 0, on_any, NULL) == NVDS_MSGAPI_ERR,
          "subscribe to zero topics is an error");
    /* A later subscribe replaces the topic list. */
    char *other[] = {(char *)"other"};
    CHECK(nvds_msgapi_subscribe(h, other, 1, on_any, NULL) == NVDS_MSGAPI_OK, "mem resubscribe");
    CHECK(nvds_msgapi_send(h, (char *)"other", (const uint8_t *)"x", 1) == NVDS_MSGAPI_OK &&
              nvds_msgapi_send(h, (char *)"wanted", (const uint8_t *)"x", 1) == NVDS_MSGAPI_OK,
          "mem send to the new and the old topic");
    nvds_msgapi_do_work(h);
    CHECK(g_any == 1, "after resubscribing only the new topic is delivered");
    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "mem disconnect");
    nvds_msgapi_do_work(NULL);
    CHECK(nvds_msgapi_disconnect(NULL) == NVDS_MSGAPI_ERR, "disconnect(NULL) is an error");

    /* file://dir appends each payload + newline to <dir>/<topic>. */
    char dir[] = "/tmp/nvmsg-file-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char conn[64], path[96];
    snprintf(conn, sizeof conn, "file://%s", dir);
    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "file:// connect");
    if (h) {
        CHECK(nvds_msgapi_send(h, (char *)"ftopic", (const uint8_t *)"abc", 3) == NVDS_MSGAPI_OK,
              "file send");
        nvds_msgapi_disconnect(h);
    }
    snprintf(path, sizeof path, "%s/ftopic", dir);
    FILE *fp = fopen(path, "rb");
    char got[16] = {0};
    size_t n = fp ? fread(got, 1, sizeof got - 1, fp) : 0;
    if (fp)
        fclose(fp);
    CHECK(n == 4 && memcmp(got, "abc\n", 4) == 0, "file:// writes payload + newline per topic");
    unlink(path);
    rmdir(dir);

    /* Signature: a broker without share-connection gives OK + empty output. */
    char sig[80] = "garbage";
    CHECK(nvds_msgapi_connection_signature((char *)"mem:", NULL, sig, sizeof sig) ==
                  NVDS_MSGAPI_OK &&
              sig[0] == '\0',
          "signature without sharing is OK + empty");
    CHECK(nvds_msgapi_connection_signature((char *)"mem:", NULL, NULL, 65) == NVDS_MSGAPI_ERR,
          "signature into a NULL buffer is an error");

    /* nv_msgbroker_*: connect_cb, send_async callback, failures. */
    g_conn_ok = 0;
    NvMsgBrokerClientHandle bh =
        nv_msgbroker_connect((char *)"mem:", NULL, on_broker_connect, NULL);
    CHECK(bh != NULL && g_conn_ok == 1, "nv_msgbroker connect_cb reports OK with the handle");
    NvMsgBrokerClientMsg m = {.topic = (char *)"t", .payload = (void *)"p", .payload_len = 1};
    g_sent_ok = 0;
    CHECK(nv_msgbroker_send_async(bh, m, on_broker_sent, &g_sent_ok) == NV_MSGBROKER_API_OK &&
              g_sent_ok == 1,
          "nv_msgbroker send_async callback once with OK");
    CHECK(nv_msgbroker_subscribe(bh, topics, 1, NULL, NULL) == NV_MSGBROKER_API_ERR,
          "nv_msgbroker subscribe without a callback is an error");
    CHECK(nv_msgbroker_disconnect(bh) == NV_MSGBROKER_API_OK, "nv_msgbroker disconnect");
    CHECK(nv_msgbroker_send_async(NULL, m, NULL, NULL) == NV_MSGBROKER_API_ERR,
          "nv_msgbroker send_async on a NULL handle is an error");
    CHECK(nv_msgbroker_disconnect(NULL) == NV_MSGBROKER_API_ERR,
          "nv_msgbroker disconnect(NULL) is an error");
    g_conn_ok = 0;
    CHECK(nv_msgbroker_connect((char *)"mqtt://127.0.0.1:1", NULL, on_broker_connect, NULL) ==
                  NULL &&
              g_conn_ok == 0,
          "nv_msgbroker connect to an unreachable broker fails without an OK event");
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
    test_api_contract();

#ifdef MAINSTREAM_HAVE_RDKAFKA
    {
        CHECK(nvds_msgapi_connect((char *)"kafka://127.0.0.1:1", NULL, NULL) == NULL,
              "kafka connect to a down endpoint fails");
        kafka_listener_open();
        g_kafka_got = 0;
        NvDsMsgApiHandle kh = nvds_msgapi_connect(g_kafka_conn, NULL, NULL);
        CHECK(kh != NULL, "kafka adapter constructs a producer");
        if (kh) {
            char *t[] = {(char *)"events"};
            CHECK(nvds_msgapi_subscribe(kh, t, 1, on_kafka_msg, NULL) == NVDS_MSGAPI_OK,
                  "kafka subscribe without broker");
            nvds_msgapi_do_work(kh);
            CHECK(g_kafka_got == 0, "kafka consume without broker is not mem loopback");
            nvds_msgapi_disconnect(kh);
        }
        test_kafka_sasl();
        if (g_kafka_lfd >= 0)
            close(g_kafka_lfd);
        printf("kafka adapter: linked (rdkafka); SASL/TLS proto-cfg + consume\n");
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

#ifdef MAINSTREAM_HAVE_RABBITMQ
    {
        int before = g_got;
        NvDsMsgApiHandle ah = nvds_msgapi_connect((char *)"amqp://127.0.0.1:1", NULL, NULL);
        /* no broker: dial may fail; must not crash or mem-loopback */
        if (ah) {
            char *t[] = {(char *)"events"};
            nvds_msgapi_subscribe(ah, t, 1, on_msg, NULL);
            nvds_msgapi_send(ah, (char *)"events", (const uint8_t *)"hello", 5);
            nvds_msgapi_do_work(ah);
            CHECK(g_got == before, "amqp:// is not mem loopback");
            nvds_msgapi_disconnect(ah);
        }
        printf("amqp adapter: linked (librabbitmq)\n");
    }
#else
    {
        NvDsMsgApiHandle ah = nvds_msgapi_connect((char *)"amqp://127.0.0.1:5672", NULL, NULL);
        CHECK(ah == NULL, "amqp:// without librabbitmq does not fake mem loopback");
        printf("SKIP amqp adapter (librabbitmq not in this build; flake pkgs.rabbitmq-c)\n");
    }
#endif

#ifdef MAINSTREAM_HAVE_MOSQUITTO
    {
        int before = g_got;
        NvDsMsgApiHandle mh = nvds_msgapi_connect((char *)"mqtt://127.0.0.1:1", NULL, NULL);
        if (mh) {
            char *t[] = {(char *)"events"};
            nvds_msgapi_subscribe(mh, t, 1, on_msg, NULL);
            nvds_msgapi_send(mh, (char *)"events", (const uint8_t *)"hello", 5);
            nvds_msgapi_do_work(mh);
            CHECK(g_got == before, "mqtt:// is not mem loopback");
            nvds_msgapi_disconnect(mh);
        }
        printf("mqtt adapter: linked (libmosquitto)\n");
    }
#else
    {
        NvDsMsgApiHandle mh = nvds_msgapi_connect((char *)"mqtt://127.0.0.1:1883", NULL, NULL);
        CHECK(mh == NULL, "mqtt:// without libmosquitto does not fake mem loopback");
        printf("SKIP mqtt adapter (libmosquitto not in this build; flake pkgs.mosquitto)\n");
    }
#endif

#ifdef MAINSTREAM_HAVE_AZURE
    {
        NvDsMsgApiHandle zh =
            nvds_msgapi_connect((char *)"azure://HostName=example.azure-devices.net", NULL, NULL);
        if (zh)
            nvds_msgapi_disconnect(zh);
        printf("azure adapter: linked (iothub_client)\n");
    }
#else
    {
        NvDsMsgApiHandle zh = nvds_msgapi_connect((char *)"azure://127.0.0.1", NULL, NULL);
        CHECK(zh == NULL, "azure:// without SDK does not fake mem loopback");
        zh = nvds_msgapi_connect(
            (char *)"HostName=example.azure-devices.net;DeviceId=d;SharedAccessKey=k", NULL, NULL);
        CHECK(zh == NULL, "Azure IoT conn str without SDK does not fake success");
        printf("SKIP azure adapter (azure-iot-sdk-c not in this build; not downloading)\n");
    }
#endif

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker: ok\n");
    return 0;
}
