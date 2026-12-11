/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Kafka adapter contract: bidirectional produce/consume, SASL/TLS proto-cfg,
 * partition key, connection signature. Derived from the DS 9.1 Kafka protocol
 * adaptor docs and call sites (Apache): src/utils/nvds_msgapi/kafka_protocol_adaptor/
 * {README,cfg_kafka.txt,Security_Setup.md}, the gst-nvmsgbroker / nvmsgbroker
 * send_async + do_work call sites, and includes/nvds_msgapi.h.
 *
 * The config part needs no librdkafka. The transport part runs against the
 * in-process librdkafka mock cluster (rdkafka_mock.h), so no Kafka broker is needed.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"
#include "msgapi_kafka.h"
#include "nvds_msgapi.h"

#include <glib.h>
#include <glib/gstdio.h>

#ifdef MAINSTREAM_HAVE_RDKAFKA
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <librdkafka/rdkafka.h>
#if defined(__has_include)
#if __has_include(<librdkafka/rdkafka_mock.h>)
#include <librdkafka/rdkafka_mock.h>
#define KAFKA_TEST_HAVE_MOCK 1
#endif
#endif
#endif

static int g_fail;
static gchar *g_dir;

#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* Write a config file under the temp dir; returns a path to g_free. */
static gchar *write_cfg(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    if (!g_file_set_contents(path, body, -1, NULL)) {
        fprintf(stderr, "FAIL cannot write %s\n", path);
        g_fail++;
    }
    return path;
}

static int parse(const char *conn, const char *cfg, MsgapiKafkaConfig *c)
{
    memset(c, 0x5a, sizeof *c);
    return msgapi_kafka_parse_config(conn, cfg, c);
}

/* ---- connection string -------------------------------------------------------- */

static void test_conn_str(void)
{
    MsgapiKafkaConfig c;
    CHECK(parse("h1;9093", NULL, &c) == 0, "host;port parses");
    CHECK(strcmp(c.brokers, "h1:9093") == 0, "host;port -> bootstrap host:port");
    CHECK(parse("h1;9093;legacy-topic", NULL, &c) == 0 && strcmp(c.brokers, "h1:9093") == 0,
          "host;port;topic (backward compatible) parses, topic ignored");
    CHECK(parse("kafka:h1;9093", NULL, &c) == 0 && strcmp(c.brokers, "h1:9093") == 0,
          "kafka: prefix accepted");
    CHECK(parse("kafka://h1;9093", NULL, &c) == 0 && strcmp(c.brokers, "h1:9093") == 0,
          "kafka:// prefix accepted");
    CHECK(parse("kafka://127.0.0.1:9092", NULL, &c) == 0 &&
              strcmp(c.brokers, "127.0.0.1:9092") == 0,
          "uri form host:port is the bootstrap list");
    CHECK(parse("kafka://h1:9092,h2:9093", NULL, &c) == 0 &&
              strcmp(c.brokers, "h1:9092,h2:9093") == 0,
          "uri form bootstrap list passes through");

    CHECK(parse("h1;9093;t;x", NULL, &c) != 0, "more than two ';' is an error");
    CHECK(parse(";9093", NULL, &c) != 0, "empty host is an error");
    CHECK(parse("h1;", NULL, &c) != 0, "empty port is an error");
    CHECK(parse("h1;notaport", NULL, &c) != 0, "non-numeric port is an error");
    CHECK(parse("h1;0", NULL, &c) != 0, "port 0 is an error");
    CHECK(parse("h1;65536", NULL, &c) != 0, "port > 65535 is an error");
    CHECK(parse("kafka://", NULL, &c) != 0, "empty kafka:// is an error");
    CHECK(parse("", NULL, &c) != 0, "empty string is an error");
    CHECK(parse(NULL, NULL, &c) != 0, "NULL connection string is an error");

    char big[MSGAPI_KAFKA_MAX_FIELD_LEN + 16];
    memset(big, 'h', sizeof big);
    big[sizeof big - 1] = '\0';
    CHECK(parse(big, NULL, &c) != 0, "over-long bootstrap list is rejected, not truncated");
}

/* ---- [message-broker] keys ----------------------------------------------------- */

static void test_defaults(void)
{
    MsgapiKafkaConfig c;
    CHECK(parse("h;9092", NULL, &c) == 0, "no config parses");
    CHECK(strcmp(c.consumer_group, "test-consumer-group") == 0,
          "default consumer group test-consumer-group");
    CHECK(strcmp(c.partition_key, "sensor.id") == 0, "default partition key sensor.id");
    CHECK(c.proto_cfg[0] == '\0' && c.producer_cfg[0] == '\0' && c.consumer_cfg[0] == '\0',
          "no proto-cfg by default");
    CHECK(c.share_connection == 0, "share-connection off by default");
    CHECK(parse("h;9092", "", &c) == 0, "empty config_path = no config");

    gchar *empty = write_cfg("empty.cfg", "[message-broker]\n");
    CHECK(parse("h;9092", empty, &c) == 0, "empty [message-broker] parses");
    CHECK(strcmp(c.consumer_group, "test-consumer-group") == 0 &&
              strcmp(c.partition_key, "sensor.id") == 0,
          "empty [message-broker] keeps defaults");
    g_free(empty);
}

static void test_cfg_keys(void)
{
    MsgapiKafkaConfig c;
    /* cfg_kafka.txt / README example, plus the Security_Setup.md SASL_SSL line. */
    gchar *p = write_cfg(
        "full.cfg",
        "[message-broker]\n"
        "consumer-group-id = mygrp\n"
        "proto-cfg = \"security.protocol=sasl_ssl;sasl.mechanism=PLAIN;sasl.username=alice;"
        "sasl.password=secret;ssl.ca.location=/etc/ca.pem;debug=broker,security\"\n"
        "producer-proto-cfg = \"queue.buffering.max.messages=200000;message.send.max.retries=3\"\n"
        "consumer-proto-cfg = \"max.poll.interval.ms=20000\"\n"
        "partition-key = mykey\n"
        "share-connection = 1\n");
    CHECK(parse("h;9092", p, &c) == 0, "full config parses");
    CHECK(strcmp(c.consumer_group, "mygrp") == 0, "consumer-group-id read");
    CHECK(strcmp(c.partition_key, "mykey") == 0, "partition-key read");
    CHECK(c.share_connection == 1, "share-connection = 1 read");
    CHECK(strcmp(c.proto_cfg, "security.protocol=sasl_ssl;sasl.mechanism=PLAIN;"
                              "sasl.username=alice;sasl.password=secret;"
                              "ssl.ca.location=/etc/ca.pem;debug=broker,security") == 0,
          "proto-cfg stored without quotes");
    CHECK(strcmp(c.producer_cfg,
                 "queue.buffering.max.messages=200000;message.send.max.retries=3") == 0,
          "producer-proto-cfg stored without quotes");
    CHECK(strcmp(c.consumer_cfg, "max.poll.interval.ms=20000") == 0,
          "consumer-proto-cfg stored without quotes");
    g_free(p);

    p = write_cfg("share0.cfg", "[message-broker]\nshare-connection = 0\n");
    CHECK(parse("h;9092", p, &c) == 0 && c.share_connection == 0, "share-connection = 0 is off");
    g_free(p);
    p = write_cfg("share2.cfg", "[message-broker]\nshare-connection = yes\n");
    CHECK(parse("h;9092", p, &c) == 0 && c.share_connection == 0,
          "share-connection other than 1 is off");
    g_free(p);

    p = write_cfg("emptyq.cfg", "[message-broker]\nproto-cfg = \"\"\n");
    CHECK(parse("h;9092", p, &c) == 0 && c.proto_cfg[0] == '\0', "proto-cfg \"\" means none");
    g_free(p);

    p = write_cfg("blank.cfg",
                  "[message-broker]\nconsumer-group-id =\npartition-key =\nproto-cfg =\n");
    CHECK(parse("h;9092", p, &c) == 0, "blank values parse");
    CHECK(strcmp(c.consumer_group, "test-consumer-group") == 0 &&
              strcmp(c.partition_key, "sensor.id") == 0 && c.proto_cfg[0] == '\0',
          "blank values fall back to defaults");
    g_free(p);
}

static void expect_cfg_error(const char *name, const char *body, const char *why)
{
    MsgapiKafkaConfig c;
    gchar *p = write_cfg(name, body);
    CHECK(parse("h;9092", p, &c) != 0, why);
    g_free(p);
}

static void test_cfg_errors(void)
{
    MsgapiKafkaConfig c;
    CHECK(parse("h;9092", "/no/such/nvmsg-kafka.cfg", &c) != 0, "missing config file");
    expect_cfg_error("nogroup.cfg", "[other]\nproto-cfg = \"a=1\"\n", "no [message-broker] group");
    expect_cfg_error("unq.cfg", "[message-broker]\nproto-cfg = security.protocol=ssl\n",
                     "unquoted proto-cfg is an error (strip_quote contract)");
    expect_cfg_error("unqp.cfg", "[message-broker]\nproducer-proto-cfg = acks=all\n",
                     "unquoted producer-proto-cfg is an error");
    expect_cfg_error("unqc.cfg", "[message-broker]\nconsumer-proto-cfg = \"fetch.wait.max.ms=5\n",
                     "half-quoted consumer-proto-cfg is an error");
    expect_cfg_error("nokey.cfg", "[message-broker]\nproto-cfg = \"=value\"\n",
                     "proto-cfg entry with empty key is an error");
    expect_cfg_error("noeq.cfg", "[message-broker]\nproto-cfg = \"acks\"\n",
                     "proto-cfg entry without '=' is an error");

    GString *s = g_string_new("[message-broker]\nproto-cfg = \"debug=");
    for (int i = 0; i < MSGAPI_KAFKA_MAX_FIELD_LEN; i++)
        g_string_append_c(s, 'x');
    g_string_append(s, "\"\n");
    expect_cfg_error("long.cfg", s->str, "proto-cfg >= 1024 bytes is rejected, not truncated");
    g_string_free(s, TRUE);

    s = g_string_new("[message-broker]\nconsumer-group-id = ");
    for (int i = 0; i < MSGAPI_KAFKA_MAX_FIELD_LEN; i++)
        g_string_append_c(s, 'g');
    g_string_append(s, "\n");
    expect_cfg_error("longgrp.cfg", s->str, "consumer-group-id >= 1024 bytes is rejected");
    g_string_free(s, TRUE);
}

/* ---- librdkafka properties applied to producer / consumer ----------------------- */

/* Value of the LAST occurrence of key in a pairs vector (later settings win). */
static const char *last_value(gchar **kv, const char *key)
{
    const char *v = NULL;
    for (gchar **p = kv; p && p[0] && p[1]; p += 2)
        if (strcmp(p[0], key) == 0)
            v = p[1];
    return v;
}

static int index_of(gchar **kv, const char *key)
{
    int i = 0;
    for (gchar **p = kv; p && p[0] && p[1]; p += 2, i++)
        if (strcmp(p[0], key) == 0)
            return i;
    return -1;
}

static void test_conf_pairs(void)
{
    MsgapiKafkaConfig c;
    gchar *p =
        write_cfg("pairs.cfg", "[message-broker]\n"
                               "consumer-group-id = grp-a\n"
                               "proto-cfg = \" security.protocol = sasl_ssl ; sasl.mechanism="
                               "SCRAM-SHA-512;sasl.username=bob;sasl.password=p=w;"
                               "ssl.ca.location=/etc/kafka/ca.pem;;\"\n"
                               "producer-proto-cfg = \"acks=all;linger.ms=5\"\n"
                               "consumer-proto-cfg = \"auto.offset.reset=latest;"
                               "sasl.username=carol\"\n");
    CHECK(parse("kafka:broker1;9094", p, &c) == 0, "pairs cfg parses");

    gchar **prod = msgapi_kafka_conf_pairs(&c, 0);
    CHECK(prod != NULL, "producer pairs");
    if (prod) {
        CHECK(index_of(prod, "bootstrap.servers") == 0, "bootstrap.servers first");
        CHECK(g_strcmp0(last_value(prod, "bootstrap.servers"), "broker1:9094") == 0,
              "producer bootstrap");
        CHECK(g_strcmp0(last_value(prod, "security.protocol"), "sasl_ssl") == 0,
              "proto-cfg security.protocol on producer (whitespace trimmed)");
        CHECK(g_strcmp0(last_value(prod, "sasl.mechanism"), "SCRAM-SHA-512") == 0,
              "sasl.mechanism on producer");
        CHECK(g_strcmp0(last_value(prod, "sasl.password"), "p=w") == 0,
              "value may contain '=' (split at the first '=')");
        CHECK(g_strcmp0(last_value(prod, "ssl.ca.location"), "/etc/kafka/ca.pem") == 0,
              "ssl.ca.location on producer");
        CHECK(g_strcmp0(last_value(prod, "acks"), "all") == 0 &&
                  g_strcmp0(last_value(prod, "linger.ms"), "5") == 0,
              "producer-proto-cfg on producer");
        CHECK(index_of(prod, "security.protocol") < index_of(prod, "acks"),
              "producer-proto-cfg applied after proto-cfg");
        CHECK(last_value(prod, "auto.offset.reset") == NULL && last_value(prod, "group.id") == NULL,
              "consumer settings stay off the producer");
        CHECK(g_strcmp0(last_value(prod, "sasl.username"), "bob") == 0,
              "consumer-proto-cfg stays off the producer");
        g_strfreev(prod);
    }

    gchar **cons = msgapi_kafka_conf_pairs(&c, 1);
    CHECK(cons != NULL, "consumer pairs");
    if (cons) {
        CHECK(g_strcmp0(last_value(cons, "bootstrap.servers"), "broker1:9094") == 0,
              "consumer bootstrap");
        CHECK(g_strcmp0(last_value(cons, "group.id"), "grp-a") == 0, "consumer-group-id applied");
        CHECK(g_strcmp0(last_value(cons, "security.protocol"), "sasl_ssl") == 0 &&
                  g_strcmp0(last_value(cons, "ssl.ca.location"), "/etc/kafka/ca.pem") == 0,
              "proto-cfg SASL/TLS also applied to the consumer");
        CHECK(g_strcmp0(last_value(cons, "auto.offset.reset"), "latest") == 0,
              "consumer-proto-cfg overrides the earliest default");
        CHECK(g_strcmp0(last_value(cons, "sasl.username"), "carol") == 0,
              "consumer-proto-cfg overrides proto-cfg on the consumer");
        CHECK(last_value(cons, "acks") == NULL, "producer-proto-cfg stays off the consumer");
        g_strfreev(cons);
    }
    g_free(p);

    CHECK(parse("h;9092", NULL, &c) == 0, "defaults parse");
    cons = msgapi_kafka_conf_pairs(&c, 1);
    CHECK(cons && g_strcmp0(last_value(cons, "group.id"), "test-consumer-group") == 0,
          "default consumer group applied");
    CHECK(cons && g_strcmp0(last_value(cons, "auto.offset.reset"), "earliest") == 0,
          "auto.offset.reset=earliest by default");
    g_strfreev(cons);

    /* A config struct filled by hand with a malformed entry is refused. */
    g_strlcpy(c.proto_cfg, "novalue", sizeof c.proto_cfg);
    CHECK(msgapi_kafka_conf_pairs(&c, 0) == NULL, "malformed proto-cfg -> NULL");
}

/* ---- partition key -------------------------------------------------------------- */

static int key_is(const char *json, const char *path, const char *want)
{
    gchar *k = msgapi_kafka_partition_key(json, strlen(json), path);
    int ok = (want == NULL) ? (k == NULL) : (k != NULL && strcmp(k, want) == 0);
    if (!ok)
        fprintf(stderr, "  key(%s, %s) = %s, want %s\n", json, path, k ? k : "(null)",
                want ? want : "(null)");
    g_free(k);
    return ok;
}

static void test_partition_key(void)
{
    /* DS full schema: sensor.id lives in the "sensor" object. */
    CHECK(key_is("{\"messageid\":\"m\",\"sensor\":{\"id\":\"cam-7\",\"type\":\"Camera\"}}",
                 "sensor.id", "cam-7"),
          "default sensor.id dotted path");
    CHECK(key_is(" { \"a\" : { \"b\" : { \"c\" : \"deep\" } } } ", "a.b.c", "deep"),
          "three-level path, whitespace");
    CHECK(key_is("{\"mykey\":\"flat\"}", "mykey", "flat"), "top-level key");
    CHECK(key_is("{\"x\":[1,2,{\"y\":\"z\"}],\"n\":null,\"t\":true,\"f\":-1.5e3,\"k\":\"v\"}", "k",
                 "v"),
          "skips arrays, null, bool, numbers");
    CHECK(key_is("{\"k\":\"a\\\"b\\\\c\\/d\\n\\u00e9\\ud83d\\ude00\"}", "k",
                 "a\"b\\c/d\n\xc3\xa9\xf0\x9f\x98\x80"),
          "string escapes decoded (incl. \\u and surrogate pair) to UTF-8");
    CHECK(key_is("{\"k\":\"first\",\"k\":\"last\"}", "k", "last"), "duplicate member: last wins");

    CHECK(key_is("{\"sensor\":{\"id\":42}}", "sensor.id", NULL), "non-string leaf: no key");
    CHECK(key_is("{\"sensor\":{\"id\":\"\"}}", "sensor.id", NULL), "empty string: no key");
    CHECK(key_is("{\"sensor\":\"cam\"}", "sensor.id", NULL), "path through a string: no key");
    CHECK(key_is("{\"sensor\":{\"idx\":\"a\"}}", "sensor.id", NULL), "missing member: no key");
    CHECK(key_is("{\"sensor\":{\"id\":\"a\"}}", "sensor.", NULL), "trailing dot: no key");
    CHECK(key_is("[\"sensor\"]", "sensor", NULL), "top-level array: no key");
    CHECK(key_is("not json", "sensor.id", NULL), "not JSON: no key");
    CHECK(key_is("{\"sensor\":{\"id\":\"a\"}", "sensor.id", NULL), "truncated JSON: no key");
    CHECK(key_is("{\"sensor\":{\"id\":\"a\"}} trailing", "sensor.id", NULL),
          "trailing garbage: no key");
    CHECK(key_is("{\"k\":\"bad\\q\"}", "k", NULL), "bad escape: no key");

    /* nbuf bounds the document: the payload need not be NUL-terminated. */
    const char buf[] = "{\"k\":\"v\"}XXXX";
    gchar *k = msgapi_kafka_partition_key(buf, 9, "k");
    CHECK(k && strcmp(k, "v") == 0, "only payload[0..nbuf) is parsed");
    g_free(k);
    const unsigned char bin[] = {'{', 0x00, 0xff, '}'};
    CHECK(msgapi_kafka_partition_key(bin, sizeof bin, "sensor.id") == NULL, "binary payload");
    CHECK(msgapi_kafka_partition_key(NULL, 0, "k") == NULL, "NULL payload");
    CHECK(msgapi_kafka_partition_key("{\"k\":\"v\"}", 9, NULL) == NULL, "NULL path");
    CHECK(msgapi_kafka_partition_key("{\"k\":\"v\"}", 9, "") == NULL, "empty path");

    /* Deep nesting must not blow the stack. */
    GString *deep = g_string_new("");
    for (int i = 0; i < 100000; i++)
        g_string_append_c(deep, '[');
    CHECK(msgapi_kafka_partition_key(deep->str, deep->len, "k") == NULL,
          "deeply nested input is rejected, not a crash");
    g_string_free(deep, TRUE);
}

/* RFC 8259 grammar for the partition-key document: what is JSON yields the key,
 * anything that is not JSON yields none. */
static void test_partition_key_rfc8259(void)
{
    CHECK(key_is("{\"k\":\"\\b\\f\\r\\t\"}", "k", "\b\f\r\t"), "escapes \\b \\f \\r \\t");
    CHECK(key_is("{\"e\":{},\"a\":[],\"f\":false,\"n\":[0,-0.5,1e+5,2E-2,3e7],\"k\":\"v\"}", "k",
                 "v"),
          "empty object / array, false, number forms");
    CHECK(key_is("{\"o\":{\"k\":\"inner\"},\"k\":\"outer\"}", "k", "outer"),
          "a nested member of the same name is not the top-level member");

    /* Not JSON -> no key. */
    CHECK(key_is("{\"k\":\"a\x01z\"}", "k", NULL), "raw control character in a string");
    CHECK(key_is("{\"k\":\"a\\", "k", NULL), "input ends inside an escape");
    CHECK(key_is("{\"k\":\"abc", "k", NULL), "unterminated string");
    CHECK(key_is("{\"k\":\"\\u12", "k", NULL), "\\u escape cut short by the end of input");
    CHECK(key_is("{\"k\":\"\\u12zz\"}", "k", NULL), "non-hex \\u escape");
    CHECK(key_is("{\"k\":\"\\udc00\"}", "k", NULL), "lone low surrogate");
    CHECK(key_is("{\"k\":\"\\ud83dx\"}", "k", NULL), "high surrogate without a low one");
    CHECK(key_is("{\"k\":\"\\ud83d\\u0041\"}", "k", NULL), "high surrogate + non-surrogate");
    CHECK(key_is("{\"n\":-,\"k\":\"v\"}", "k", NULL), "minus without digits");
    CHECK(key_is("{\"n\":1.,\"k\":\"v\"}", "k", NULL), "fraction without digits");
    CHECK(key_is("{\"n\":1e,\"k\":\"v\"}", "k", NULL), "exponent without digits");
    CHECK(key_is("{\"n\":1e+,\"k\":\"v\"}", "k", NULL), "signed exponent without digits");
    CHECK(key_is("{\"n\":01,\"k\":\"v\"}", "k", NULL), "leading zero");
    CHECK(key_is("{\"b\":tru,\"k\":\"v\"}", "k", NULL), "truncated literal");
    CHECK(key_is("{\"a\":[1 2],\"k\":\"v\"}", "k", NULL), "array without a comma");
    CHECK(key_is("{\"a\":[x],\"k\":\"v\"}", "k", NULL), "array with a bad element");
    CHECK(key_is("{\"k\":", "k", NULL), "missing value");
    CHECK(key_is("{\"k\" \"v\"}", "k", NULL), "missing colon");

    /* A document nested deeper than the reader allows is rejected, not a crash. */
    GString *deep = g_string_new("{\"a\":");
    for (int i = 0; i < 1000; i++)
        g_string_append_c(deep, '[');
    for (int i = 0; i < 1000; i++)
        g_string_append_c(deep, ']');
    g_string_append(deep, ",\"k\":\"v\"}");
    CHECK(msgapi_kafka_partition_key(deep->str, deep->len, "k") == NULL,
          "1000-deep array inside an object is rejected");
    g_string_free(deep, TRUE);
}

/* Entry points with NULL arguments and config-file values that cannot be used. */
static void test_null_and_bad_values(void)
{
    MsgapiKafkaConfig c;
    CHECK(msgapi_kafka_parse_config("h;9092", NULL, NULL) != 0, "NULL output is an error");
    CHECK(msgapi_kafka_conf_pairs(NULL, 0) == NULL, "conf pairs of NULL config");
    CHECK(parse("::1;9092", NULL, &c) == 0 && strcmp(c.brokers, "[::1]:9092") == 0,
          "DS host;port with an IPv6 host gives a bracketed bootstrap address");
    expect_cfg_error("utf8.cfg", "[message-broker]\nconsumer-group-id = bad\xff\xfe\n",
                     "a value that is not UTF-8 is an error");

    GString *s = g_string_new("[message-broker]\nshare-connection = ");
    for (int i = 0; i < MSGAPI_KAFKA_MAX_FIELD_LEN; i++)
        g_string_append_c(s, '1');
    g_string_append_c(s, '\n');
    gchar *p = write_cfg("longshare.cfg", s->str);
    char out[80];
    CHECK(msgapi_kafka_connection_signature((char *)"h;9092", p, out, sizeof out) ==
              NVDS_MSGAPI_ERR,
          "signature: over-long share-connection is an error");
    g_free(p);
    g_string_free(s, TRUE);
}

/* ---- connection signature -------------------------------------------------------- */

static int is_hex64(const char *s)
{
    if (strlen(s) != 64)
        return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')))
            return 0;
    return 1;
}

static NvDsMsgApiErrorType sig(const char *broker, const char *cfg, char *out, int max_len)
{
    memset(out, 'x', (size_t)max_len);
    return msgapi_kafka_connection_signature((char *)broker, (char *)cfg, out, max_len);
}

static void test_signature(void)
{
    char a[80], b[80];
    gchar *on = write_cfg("sig-on.cfg", "[message-broker]\nshare-connection = 1\n"
                                        "proto-cfg = \"sasl.username=alice;"
                                        "security.protocol=sasl_plaintext\"\n");
    gchar *reordered =
        write_cfg("sig-reordered.cfg", "[message-broker]\nshare-connection = 1\n"
                                       "proto-cfg = \" security.protocol = sasl_plaintext ;"
                                       "sasl.username=alice;\"\n");
    gchar *other = write_cfg("sig-other.cfg", "[message-broker]\nshare-connection = 1\n"
                                              "proto-cfg = \"sasl.username=bob;"
                                              "security.protocol=sasl_plaintext\"\n");
    gchar *grp = write_cfg("sig-grp.cfg", "[message-broker]\nshare-connection = 1\n"
                                          "consumer-group-id = g2\n"
                                          "proto-cfg = \"sasl.username=alice;"
                                          "security.protocol=sasl_plaintext\"\n");
    gchar *off = write_cfg("sig-off.cfg", "[message-broker]\nproto-cfg = \"a=1\"\n");
    gchar *offbad = write_cfg("sig-offbad.cfg", "[message-broker]\nproto-cfg = unquoted\n");
    gchar *bad = write_cfg("sig-bad.cfg", "[message-broker]\nshare-connection = 1\n"
                                          "proto-cfg = unquoted\n");
    gchar *nogrp = write_cfg("sig-nogrp.cfg", "[x]\nshare-connection = 1\n");

    CHECK(sig("h;9092", on, a, sizeof a) == NVDS_MSGAPI_OK && is_hex64(a),
          "share-connection = 1: 64 hex chars");
    CHECK(sig("h;9092", on, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) == 0, "deterministic");
    CHECK(sig("kafka://h:9092", on, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) == 0,
          "kafka://h:9092 and h;9092 are the same connection");
    CHECK(sig("h;9092", reordered, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) == 0,
          "pair order and whitespace do not change the signature");
    CHECK(sig("h;9093", on, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) != 0,
          "different port -> different signature");
    CHECK(sig("h2;9092", on, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) != 0,
          "different host -> different signature");
    CHECK(sig("h;9092", other, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) != 0,
          "different SASL user -> different signature");
    CHECK(sig("h;9092", grp, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) != 0,
          "different consumer group -> different signature");

    CHECK(sig("h;9092", off, a, sizeof a) == NVDS_MSGAPI_OK && a[0] == '\0',
          "share-connection unset: OK + empty");
    CHECK(sig("h;9092", offbad, a, sizeof a) == NVDS_MSGAPI_OK && a[0] == '\0',
          "share-connection unset: rest of the cfg is not parsed");
    CHECK(sig("bad;;;", off, a, sizeof a) == NVDS_MSGAPI_OK && a[0] == '\0',
          "share-connection unset: broker string is not validated");

    CHECK(sig("h;9092", on, a, 64) == NVDS_MSGAPI_ERR && a[0] == '\0',
          "max_len < 65 is an error, output cleared");
    CHECK(sig("h;9092", on, a, 65) == NVDS_MSGAPI_OK && is_hex64(a), "max_len 65 is enough");
    CHECK(sig("h;9092;t;x", on, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0',
          "invalid broker string is an error");
    CHECK(sig("h;9092", bad, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0',
          "invalid proto-cfg is an error");
    CHECK(sig("h;9092", nogrp, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0',
          "no [message-broker] is an error");
    CHECK(sig("h;9092", "/no/such/file.cfg", a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0',
          "unreadable cfg is an error");
    CHECK(sig(NULL, on, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0', "NULL broker_str");
    CHECK(sig("h;9092", NULL, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0', "NULL cfg");
    CHECK(msgapi_kafka_connection_signature((char *)"h;9092", on, NULL, 80) == NVDS_MSGAPI_ERR,
          "NULL output");

    /* The public entry point routes kafka: broker strings to the Kafka signature, as
     * the dispatcher does for mqtt:. */
    CHECK(sig("kafka:h;9092", on, a, sizeof a) == NVDS_MSGAPI_OK && is_hex64(a), "direct");
    memset(b, 'x', sizeof b);
    CHECK(nvds_msgapi_connection_signature((char *)"kafka:h;9092", on, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "nvds_msgapi_connection_signature(kafka:...) is the Kafka signature");
    memset(b, 'x', sizeof b);
    CHECK(nvds_msgapi_connection_signature((char *)"kafka://h:9092", off, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              b[0] == '\0',
          "nvds_msgapi_connection_signature(kafka:...) honours share-connection");
    memset(b, 'x', sizeof b);
    CHECK(nvds_msgapi_connection_signature((char *)"kafka:h;9092", on, b, 64) == NVDS_MSGAPI_ERR &&
              b[0] == '\0',
          "nvds_msgapi_connection_signature(kafka:...) max_len contract");

    g_free(on);
    g_free(reordered);
    g_free(other);
    g_free(grp);
    g_free(off);
    g_free(offbad);
    g_free(bad);
    g_free(nogrp);
}

#ifdef MAINSTREAM_HAVE_RDKAFKA
/* ---- system / GLib boundary (linked with --wrap) ------------------------------------ */
/* Knobs make the adapter's own calls fail the way POSIX / GLib document; 0 passes them
 * through. librdkafka's sockets live in the shared library and are not affected. */
#include <errno.h>
#include <poll.h>

static int g_fake_socket_errno;
static int g_fake_connect_errno; /* -1: report an immediate success */
static int g_fake_poll_errno;
static int g_fake_thread_fails;

int __real_socket(int domain, int type, int protocol);
int __wrap_socket(int domain, int type, int protocol);
int __wrap_socket(int domain, int type, int protocol)
{
    if (g_fake_socket_errno) {
        errno = g_fake_socket_errno;
        return -1;
    }
    return __real_socket(domain, type, protocol);
}

int __real_connect(int fd, const struct sockaddr *addr, socklen_t len);
int __wrap_connect(int fd, const struct sockaddr *addr, socklen_t len);
int __wrap_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    if (g_fake_connect_errno == -1)
        return 0;
    if (g_fake_connect_errno) {
        errno = g_fake_connect_errno;
        return -1;
    }
    return __real_connect(fd, addr, len);
}

int __real_poll(struct pollfd *fds, nfds_t n, int timeout);
int __wrap_poll(struct pollfd *fds, nfds_t n, int timeout);
int __wrap_poll(struct pollfd *fds, nfds_t n, int timeout)
{
    if (g_fake_poll_errno) {
        errno = g_fake_poll_errno;
        return -1;
    }
    return __real_poll(fds, n, timeout);
}

GThread *__real_g_thread_try_new(const gchar *name, GThreadFunc func, gpointer data,
                                 GError **error);
GThread *__wrap_g_thread_try_new(const gchar *name, GThreadFunc func, gpointer data,
                                 GError **error);
GThread *__wrap_g_thread_try_new(const gchar *name, GThreadFunc func, gpointer data, GError **error)
{
    if (g_fake_thread_fails) {
        g_set_error_literal(error, G_THREAD_ERROR, G_THREAD_ERROR_AGAIN, "no threads");
        return NULL;
    }
    return __real_g_thread_try_new(name, func, data, error);
}

/* ---- transport ---------------------------------------------------------------------- */

static int g_evt = -1;
static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType ev)
{
    (void)h;
    g_evt = (int)ev;
}

/* A loopback TCP port with nothing listening. */
static int closed_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t sl = sizeof sa;
    if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 ||
        getsockname(fd, (struct sockaddr *)&sa, &sl) != 0) {
        if (fd >= 0)
            close(fd);
        return 1;
    }
    close(fd);
    return ntohs(sa.sin_port);
}

static void test_connect_errors(void)
{
    char conn[64];
    g_snprintf(conn, sizeof conn, "kafka:127.0.0.1;%d", closed_port());
    g_evt = -1;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h == NULL, "endpoint down: connect fails (DS endpoint check)");
    CHECK(g_evt == NVDS_MSGAPI_EVT_SERVICE_DOWN, "endpoint down: SERVICE_DOWN");
    if (h)
        nvds_msgapi_disconnect(h);

    static const char *bad[] = {"kafka:h;9092;t;x", "kafka:;9092", "kafka:h;", "kafka://", NULL};
    for (const char **b = bad; *b; b++) {
        g_evt = -1;
        h = nvds_msgapi_connect((char *)*b, on_connect, NULL);
        CHECK(h == NULL, "invalid connection string: connect fails");
        CHECK(g_evt == NVDS_MSGAPI_EVT_SERVICE_DOWN, "invalid connection string: SERVICE_DOWN");
        if (h)
            nvds_msgapi_disconnect(h);
    }
}

#ifdef KAFKA_TEST_HAVE_MOCK
typedef struct Rx {
    GMutex lock;
    int ok, err;
    char last_topic[128];
    char last_payload[256];
    int last_len;
    char err_topic[128];
    int err_unknown; /* errors for the non-existent subscribed topic */
    int bad_len;
} Rx;

static void on_rx(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    Rx *rx = (Rx *)user;
    g_mutex_lock(&rx->lock);
    if (msg_len < 0 || (msg_len > 0 && !msg))
        rx->bad_len++;
    if (flag == NVDS_MSGAPI_OK) {
        rx->ok++;
        g_strlcpy(rx->last_topic, topic ? topic : "", sizeof rx->last_topic);
        rx->last_len = msg_len;
        int n =
            msg_len < (int)sizeof rx->last_payload - 1 ? msg_len : (int)sizeof rx->last_payload - 1;
        if (n > 0)
            memcpy(rx->last_payload, msg, (size_t)n);
        rx->last_payload[n > 0 ? n : 0] = '\0';
    }
    else {
        if (topic && strcmp(topic, "ms-unknown") == 0)
            rx->err_unknown++;
        else
            rx->err++;
        g_strlcpy(rx->err_topic, topic ? topic : "", sizeof rx->err_topic);
    }
    g_mutex_unlock(&rx->lock);
}

static int rx_get(Rx *rx, int want_ok, int want_err)
{
    g_mutex_lock(&rx->lock);
    int r = (rx->ok >= want_ok) && (rx->err >= want_err);
    g_mutex_unlock(&rx->lock);
    return r;
}

/* Wait WITHOUT calling nvds_msgapi_do_work: DS consumers deliver from their own
 * thread (the DS nvmsgbroker / gst-nvmsgbroker only call do_work while sends are
 * pending). */
static int rx_wait(Rx *rx, int want_ok, int want_err, int ms)
{
    for (int t = 0; t < ms; t += 20) {
        if (rx_get(rx, want_ok, want_err))
            return 1;
        g_usleep(20 * 1000);
    }
    return rx_get(rx, want_ok, want_err);
}

typedef struct Tx {
    int calls;
    NvDsMsgApiErrorType flag;
    void *user;
} Tx;

static void on_tx(void *user, NvDsMsgApiErrorType flag)
{
    Tx *tx = (Tx *)user;
    tx->calls++;
    tx->flag = flag;
    tx->user = user;
}

static int tx_pump(NvDsMsgApiHandle h, Tx *tx, int ms)
{
    for (int t = 0; t < ms && tx->calls == 0; t += 10) {
        nvds_msgapi_do_work(h);
        g_usleep(10 * 1000);
    }
    return tx->calls;
}

/* Read back every message of topic partition 0 (no consumer group) and return the
 * keys, "-" for a message without key. */
static gchar *read_keys(const char *bootstrap, const char *topic, int want)
{
    char errstr[512];
    rd_kafka_conf_t *conf = rd_kafka_conf_new();
    rd_kafka_conf_set(conf, "bootstrap.servers", bootstrap, errstr, sizeof errstr);
    rd_kafka_conf_set(conf, "enable.auto.commit", "false", errstr, sizeof errstr);
    rd_kafka_conf_set(conf, "group.id", "mainstream-keys-reader", errstr, sizeof errstr);
    rd_kafka_t *rk = rd_kafka_new(RD_KAFKA_CONSUMER, conf, errstr, sizeof errstr);
    if (!rk)
        return g_strdup("(no consumer)");
    rd_kafka_poll_set_consumer(rk);
    rd_kafka_topic_partition_list_t *l = rd_kafka_topic_partition_list_new(1);
    rd_kafka_topic_partition_list_add(l, topic, 0)->offset = RD_KAFKA_OFFSET_BEGINNING;
    rd_kafka_assign(rk, l);
    rd_kafka_topic_partition_list_destroy(l);
    GString *s = g_string_new("");
    int got = 0;
    for (int t = 0; t < 10000 && got < want; t += 100) {
        rd_kafka_message_t *m = rd_kafka_consumer_poll(rk, 100);
        if (!m)
            continue;
        if (!m->err) {
            if (got)
                g_string_append_c(s, ',');
            if (m->key)
                g_string_append_len(s, (const char *)m->key, (gssize)m->key_len);
            else
                g_string_append_c(s, '-');
            got++;
        }
        rd_kafka_message_destroy(m);
    }
    rd_kafka_assign(rk, NULL);
    rd_kafka_destroy(rk);
    return g_string_free(s, FALSE);
}

static void test_transport_mock(void)
{
    char errstr[512];
    rd_kafka_t *mh = rd_kafka_new(RD_KAFKA_PRODUCER, rd_kafka_conf_new(), errstr, sizeof errstr);
    CHECK(mh != NULL, "mock cluster host handle");
    if (!mh)
        return;
    rd_kafka_mock_cluster_t *mc = rd_kafka_mock_cluster_new(mh, 1);
    CHECK(mc != NULL, "mock cluster");
    if (!mc) {
        rd_kafka_destroy(mh);
        return;
    }
    const char *bootstrap = rd_kafka_mock_cluster_bootstraps(mc);
    /* One partition each, so read_keys sees every message in order. */
    rd_kafka_mock_topic_create(mc, "ms-a", 1, 1);
    rd_kafka_mock_topic_create(mc, "ms-b", 1, 1);
    rd_kafka_mock_topic_create(mc, "ms-keys", 1, 1);
    /* Topics the cluster reports as unknown (UNKNOWN_TOPIC_OR_PART) or denied (ACL). */
    rd_kafka_mock_topic_set_error(mc, "ms-unknown", RD_KAFKA_RESP_ERR_UNKNOWN_TOPIC_OR_PART);
    rd_kafka_mock_topic_set_error(mc, "ms-unknown2", RD_KAFKA_RESP_ERR_UNKNOWN_TOPIC_OR_PART);
    rd_kafka_mock_topic_set_error(mc, "ms-denied", RD_KAFKA_RESP_ERR_TOPIC_AUTHORIZATION_FAILED);

    /* DS form host;port. Unknown topics fail after 500 ms, not the 30 s default. The
     * mock group coordinator only completes a resubscribe rebalance after the session
     * timeout, so keep that short (a real broker rebalances at once). */
    const char *colon = strrchr(bootstrap, ':');
    gchar *conn = g_strdup_printf("kafka:%.*s;%s", (int)(colon - bootstrap), bootstrap, colon + 1);
    gchar *cfg = write_cfg("mock.cfg", "[message-broker]\n"
                                       "producer-proto-cfg = \"topic.metadata.propagation.max.ms="
                                       "500;message.timeout.ms=5000\"\n"
                                       "consumer-proto-cfg = \"session.timeout.ms=6000;"
                                       "heartbeat.interval.ms=500\"\n");
    g_evt = -1;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "connect to a reachable broker (host;port form)");
    CHECK(g_evt == NVDS_MSGAPI_EVT_SUCCESS, "connect_cb SUCCESS");
    if (!h)
        goto out;

    /* -- send argument contract -- */
    const uint8_t *hi = (const uint8_t *)"hi";
    CHECK(nvds_msgapi_send(h, NULL, hi, 2) == NVDS_MSGAPI_ERR, "send: NULL topic");
    CHECK(nvds_msgapi_send(h, (char *)"", hi, 2) == NVDS_MSGAPI_ERR, "send: empty topic");
    CHECK(nvds_msgapi_send(h, (char *)"ms-a", NULL, 2) == NVDS_MSGAPI_ERR, "send: NULL payload");
    CHECK(nvds_msgapi_send(h, (char *)"ms-a", hi, 0) == NVDS_MSGAPI_ERR, "send: nbuf 0");
    Tx tx = {0};
    CHECK(nvds_msgapi_send_async(h, (char *)"", hi, 2, on_tx, &tx) == NVDS_MSGAPI_ERR,
          "send_async: empty topic");
    CHECK(nvds_msgapi_send_async(h, (char *)"ms-a", NULL, 2, on_tx, &tx) == NVDS_MSGAPI_ERR,
          "send_async: NULL payload");
    nvds_msgapi_do_work(h);
    CHECK(tx.calls == 0, "send_async error: no completion callback (caller already knows)");

    /* -- subscribe argument contract -- */
    Rx rx;
    memset(&rx, 0, sizeof rx);
    g_mutex_init(&rx.lock);
    char *topics[] = {(char *)"ms-a", (char *)"ms-unknown", (char *)"ms-denied"};
    char *null_topic[] = {NULL};
    CHECK(nvds_msgapi_subscribe(h, NULL, 1, on_rx, &rx) == NVDS_MSGAPI_ERR, "subscribe: NULL");
    CHECK(nvds_msgapi_subscribe(h, topics, 0, on_rx, &rx) == NVDS_MSGAPI_ERR,
          "subscribe: 0 topics");
    CHECK(nvds_msgapi_subscribe(h, topics, 2, NULL, &rx) == NVDS_MSGAPI_ERR,
          "subscribe: NULL callback");
    CHECK(nvds_msgapi_subscribe(h, null_topic, 1, on_rx, &rx) == NVDS_MSGAPI_ERR,
          "subscribe: NULL topic entry");

    /* -- bidirectional: consume from the consumer thread, no do_work -- */
    CHECK(nvds_msgapi_subscribe(h, topics, 3, on_rx, &rx) == NVDS_MSGAPI_OK, "subscribe");
    const char *json = "{\"sensor\":{\"id\":\"cam-7\"},\"v\":1}";
    CHECK(nvds_msgapi_send(h, (char *)"ms-a", (const uint8_t *)json, strlen(json)) ==
              NVDS_MSGAPI_OK,
          "sync send delivered");
    CHECK(rx_wait(&rx, 1, 1, 20000), "message and consumer error delivered without do_work");
    g_mutex_lock(&rx.lock);
    CHECK(rx.ok == 1, "exactly one message");
    CHECK(strcmp(rx.last_topic, "ms-a") == 0, "message topic");
    CHECK(rx.last_len == (int)strlen(json) && strcmp(rx.last_payload, json) == 0,
          "message payload / length");
    CHECK(rx.err == 1 && strcmp(rx.err_topic, "ms-denied") == 0,
          "consumer error (topic authorization failed) reported as NVDS_MSGAPI_ERR with its topic");
    CHECK(rx.err_unknown == 0,
          "non-existent subscribed topic is silent (DS README note 4), not an error callback");
    CHECK(rx.bad_len == 0, "callback length / pointer consistent");
    g_mutex_unlock(&rx.lock);

    /* -- sync send reports the delivery result -- */
    CHECK(nvds_msgapi_send(h, (char *)"ms-unknown", hi, 2) == NVDS_MSGAPI_UNKNOWN_TOPIC,
          "sync send to an unknown topic -> NVDS_MSGAPI_UNKNOWN_TOPIC");
    /* librdkafka message.max.bytes (default 1000000) bounds a message. */
    gsize big_n = 1100000;
    uint8_t *big = g_malloc0(big_n);
    memset(&tx, 0, sizeof tx);
    CHECK(nvds_msgapi_send(h, (char *)"ms-a", big, big_n) == NVDS_MSGAPI_ERR,
          "sync send above message.max.bytes -> NVDS_MSGAPI_ERR");
    CHECK(nvds_msgapi_send_async(h, (char *)"ms-a", big, big_n, on_tx, &tx) == NVDS_MSGAPI_ERR,
          "send_async above message.max.bytes -> NVDS_MSGAPI_ERR");
    nvds_msgapi_do_work(h);
    CHECK(tx.calls == 0, "refused send_async does not call back");
    g_free(big);

    /* -- async send: completion from the delivery report, via do_work -- */
    memset(&tx, 0, sizeof tx);
    CHECK(nvds_msgapi_send_async(h, (char *)"ms-a", (const uint8_t *)"not json", 8, on_tx, &tx) ==
              NVDS_MSGAPI_OK,
          "send_async accepted");
    CHECK(tx.calls == 0, "send_async does not call back inside the call (plugin holds its lock)");
    CHECK(tx_pump(h, &tx, 10000) == 1, "send_async completion delivered by do_work");
    CHECK(tx.flag == NVDS_MSGAPI_OK && tx.user == &tx, "send_async OK with user_ptr");
    nvds_msgapi_do_work(h);
    CHECK(tx.calls == 1, "send_async completion exactly once");

    memset(&tx, 0, sizeof tx);
    CHECK(nvds_msgapi_send_async(h, (char *)"ms-unknown2", hi, 2, on_tx, &tx) == NVDS_MSGAPI_OK,
          "send_async to a topic not yet known missing is accepted");
    CHECK(tx_pump(h, &tx, 10000) == 1 && tx.flag == NVDS_MSGAPI_UNKNOWN_TOPIC,
          "send_async to unknown topic completes with NVDS_MSGAPI_UNKNOWN_TOPIC");
    /* librdkafka now knows the topic is missing: either it is refused at once (return
     * value, no callback) or it completes once with UNKNOWN_TOPIC. Never both. */
    memset(&tx, 0, sizeof tx);
    NvDsMsgApiErrorType q = nvds_msgapi_send_async(h, (char *)"ms-unknown2", hi, 2, on_tx, &tx);
    tx_pump(h, &tx, 3000);
    CHECK((q == NVDS_MSGAPI_UNKNOWN_TOPIC && tx.calls == 0) ||
              (q == NVDS_MSGAPI_OK && tx.calls == 1 && tx.flag == NVDS_MSGAPI_UNKNOWN_TOPIC),
          "known-missing topic: UNKNOWN_TOPIC exactly once (return or callback)");

    CHECK(rx_wait(&rx, 2, 1, 20000), "async message consumed");

    /* -- resubscribe replaces topics and callback on the same connection -- */
    Rx rx2;
    memset(&rx2, 0, sizeof rx2);
    g_mutex_init(&rx2.lock);
    char *topics_b[] = {(char *)"ms-b"};
    CHECK(nvds_msgapi_subscribe(h, topics_b, 1, on_rx, &rx2) == NVDS_MSGAPI_OK, "resubscribe");
    CHECK(nvds_msgapi_send(h, (char *)"ms-b", hi, 2) == NVDS_MSGAPI_OK, "send to new topic");
    CHECK(rx_wait(&rx2, 1, 0, 20000), "resubscribed topic delivered to the new callback");
    CHECK(nvds_msgapi_send(h, (char *)"ms-a", hi, 2) == NVDS_MSGAPI_OK, "send to old topic");
    g_usleep(1500 * 1000);
    g_mutex_lock(&rx.lock);
    CHECK(rx.ok == 2, "old callback receives nothing after resubscribe");
    g_mutex_unlock(&rx.lock);

    /* -- every accepted async send gets one completion, even at disconnect -- */
    memset(&tx, 0, sizeof tx);
    CHECK(nvds_msgapi_send_async(h, (char *)"ms-a", hi, 2, on_tx, &tx) == NVDS_MSGAPI_OK,
          "send_async before disconnect");
    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect");
    CHECK(tx.calls == 1, "pending send_async completed by disconnect");
    g_mutex_clear(&rx.lock);
    g_mutex_clear(&rx2.lock);

    /* -- partition-key: JSON dotted path -> message key -- */
    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "connect (default partition-key)");
    if (h) {
        const char *j1 = "{\"sensor\":{\"id\":\"cam-7\"}}";
        const char *j2 = "{\"meta\":{\"cam\":\"c9\"}}";
        CHECK(nvds_msgapi_send(h, (char *)"ms-keys", (const uint8_t *)j1, strlen(j1)) ==
                  NVDS_MSGAPI_OK,
              "keyed send");
        CHECK(nvds_msgapi_send(h, (char *)"ms-keys", (const uint8_t *)j2, strlen(j2)) ==
                  NVDS_MSGAPI_OK,
              "send without sensor.id");
        nvds_msgapi_disconnect(h);
    }
    gchar *kcfg = write_cfg("keys.cfg", "[message-broker]\npartition-key = meta.cam\n");
    h = nvds_msgapi_connect(conn, NULL, kcfg);
    CHECK(h != NULL, "connect (partition-key = meta.cam)");
    if (h) {
        const char *j2 = "{\"meta\":{\"cam\":\"c9\"}}";
        CHECK(nvds_msgapi_send(h, (char *)"ms-keys", (const uint8_t *)j2, strlen(j2)) ==
                  NVDS_MSGAPI_OK,
              "send keyed by cfg partition-key");
        nvds_msgapi_disconnect(h);
    }
    gchar *keys = read_keys(bootstrap, "ms-keys", 3);
    CHECK(strcmp(keys, "cam-7,-,c9") == 0,
          "message keys: sensor.id default, none without the field, cfg partition-key");
    if (strcmp(keys, "cam-7,-,c9") != 0)
        fprintf(stderr, "  keys = %s\n", keys);
    g_free(keys);
    g_free(kcfg);

out:
    g_free(conn);
    g_free(cfg);
    rd_kafka_mock_cluster_destroy(mc);
    rd_kafka_destroy(mh);
}
#endif /* KAFKA_TEST_HAVE_MOCK */

/* A real CA certificate so security.protocol=ssl / sasl_ssl clients can be built
 * (librdkafka loads ssl.ca.location when the client is created). Public test CA,
 * certificate only; its key was discarded. */
static const char k_test_ca[] = "-----BEGIN CERTIFICATE-----\n"
                                "MIIBnDCCAUGgAwIBAgIUV6BiAeiX3pZXCP5L7Mhv/cI51OMwCgYIKoZIzj0EAwIw\n"
                                "IzEhMB8GA1UEAwwYbWFpbnN0cmVhbS1rYWZrYS10ZXN0LWNhMB4XDTI2MDkyNDAx\n"
                                "NTgwNFoXDTM2MDkyMTAxNTgwNFowIzEhMB8GA1UEAwwYbWFpbnN0cmVhbS1rYWZr\n"
                                "YS10ZXN0LWNhMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEdM2GSwXLaHHL3cMM\n"
                                "4DORv5NlkWR2mJRhQhOd5SU7c8qVDKf9qYHXRAqQRiXZHWGKgisvhWBSwwH4aTTo\n"
                                "j4HcNKNTMFEwHQYDVR0OBBYEFNv5EcZileq2FQO5E2PUJC+eSEfMMB8GA1UdIwQY\n"
                                "MBaAFNv5EcZileq2FQO5E2PUJC+eSEfMMA8GA1UdEwEB/wQFMAMBAf8wCgYIKoZI\n"
                                "zj0EAwIDSQAwRgIhAPxXSa/PpL1LUvC4398AE+0jT4OcH+vZDzxj9Pzl8bV4AiEA\n"
                                "pNlOa9cdVKsxs0u5taVjK+OeJKwzuxbW+NOTl7lG3Sc=\n"
                                "-----END CERTIFICATE-----\n";

/* A loopback TCP listener (not Kafka) so connect's endpoint check passes; *port_out
 * gets its port. Close the fd when done. */
static int open_listener(int *port_out)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t sl = sizeof sa;
    if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0 ||
        getsockname(fd, (struct sockaddr *)&sa, &sl) != 0) {
        if (fd >= 0)
            close(fd);
        return -1;
    }
    *port_out = ntohs(sa.sin_port);
    return fd;
}

static char g_sub_topic[] = "events";

static void on_ignore(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    (void)flag;
    (void)msg;
    (void)msg_len;
    (void)topic;
    (void)user;
}

/* 1: connect accepted the proto-cfg (and subscribe, when sub != 0, accepted it for the
 * consumer). 0: connect refused it. -1: connect OK but subscribe refused. */
static int try_security(const char *conn, const char *body, int sub)
{
    gchar *p = write_cfg("sec.cfg", body);
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)conn, NULL, p);
    g_free(p);
    if (!h)
        return 0;
    int r = 1;
    if (sub) {
        char *t[] = {g_sub_topic};
        if (nvds_msgapi_subscribe(h, t, 1, on_ignore, NULL) != NVDS_MSGAPI_OK)
            r = -1;
    }
    nvds_msgapi_disconnect(h);
    return r;
}

/* Security_Setup.md: TLS (security.protocol=ssl + ssl.*) and SASL (PLAIN / SCRAM, over
 * plaintext or TLS) are proto-cfg entries applied to producer AND consumer. */
static void test_security_cfg(void)
{
    int port = 0;
    int lfd = open_listener(&port);
    CHECK(lfd >= 0, "loopback listener");
    if (lfd < 0)
        return;
    gchar *ca = write_cfg("ca.pem", k_test_ca);
    gchar *conn = g_strdup_printf("kafka:127.0.0.1;%d", port);
    gchar *b;

    b = g_strdup_printf("[message-broker]\nproto-cfg = \"security.protocol=ssl;"
                        "ssl.ca.location=%s;ssl.endpoint.identification.algorithm=https;"
                        "debug=broker,security\"\n",
                        ca);
    CHECK(try_security(conn, b, 1) == 1, "TLS: security.protocol=ssl + ssl.ca.location");
    g_free(b);

    b = g_strdup_printf("[message-broker]\nproto-cfg = \"security.protocol=sasl_ssl;"
                        "sasl.mechanism=PLAIN;sasl.username=alice;sasl.password=secret;"
                        "ssl.ca.location=%s\"\n",
                        ca);
    CHECK(try_security(conn, b, 1) == 1, "SASL_SSL PLAIN (Security_Setup.md)");
    g_free(b);

    static const char *mechs[] = {"SCRAM-SHA-256", "SCRAM-SHA-512", NULL};
    for (const char **m = mechs; *m; m++) {
        b = g_strdup_printf("[message-broker]\nproto-cfg = \"security.protocol=sasl_plaintext;"
                            "sasl.mechanism=%s;sasl.username=bob;sasl.password=bob-secret\"\n",
                            *m);
        CHECK(try_security(conn, b, 1) == 1, "SASL SCRAM over plaintext");
        g_free(b);
    }

    CHECK(try_security(conn,
                       "[message-broker]\nproto-cfg = \"security.protocol=sasl_plaintext;"
                       "sasl.mechanism=OAUTHBEARER;sasl.oauthbearer.config=principal=alice\"\n",
                       1) == 1,
          "OAUTHBEARER unsecured JWT: value containing '='");

    CHECK(try_security(conn,
                       "[message-broker]\nproto-cfg = \"security.protocol=ssl;"
                       "ssl.ca.location=/no/such/ca.pem\"\n",
                       0) == 0,
          "TLS CA is really loaded: missing ssl.ca.location fails connect");

    b = g_strdup_printf("[message-broker]\nproto-cfg = \"security.protocol=ssl;"
                        "ssl.ca.location=%s\"\n"
                        "consumer-proto-cfg = \"ssl.ca.location=/no/such/ca.pem\"\n",
                        ca);
    CHECK(try_security(conn, b, 1) == -1,
          "consumer-proto-cfg TLS settings reach the consumer (bad CA fails subscribe only)");
    g_free(b);

    g_unlink(ca);
    g_free(ca);
    g_free(conn);
    close(lfd);
}
/* bootstrap.servers list forms (librdkafka CONFIGURATION.md): [proto://]host[:port],
 * IPv6 as [addr]:port, port 9092 by default. Connect succeeds when any entry accepts
 * TCP and fails when none does. */
static void test_bootstrap_forms(void)
{
    int port = 0, down = closed_port();
    int lfd = open_listener(&port);
    CHECK(lfd >= 0, "bootstrap: listener");
    if (lfd < 0)
        return;
    struct {
        gchar *conn;
        int up;
        const char *what;
    } cases[] = {
        {g_strdup_printf("kafka:PLAINTEXT://127.0.0.1:%d", port), 1, "proto:// prefix"},
        {g_strdup_printf("kafka:, ,127.0.0.1:%d", port), 1, "empty entries are skipped"},
        {g_strdup_printf("kafka:[::1:%d,127.0.0.1:%d", down, port), 1,
         "unterminated [ entry skipped"},
        {g_strdup_printf("kafka:[::1]:%d,127.0.0.1:%d", down, port), 1,
         "bracketed IPv6 entry, then a reachable one"},
        {g_strdup_printf("kafka:[127.0.0.1],127.0.0.1:%d", port), 1, "[host] without a port"},
        {g_strdup_printf("kafka:127.0.0.1,127.0.0.1:%d", port), 1, "host without a port"},
        {g_strdup_printf("kafka:127.0.0.1:%d,127.0.0.1:%d", down, down), 0,
         "no entry reachable: connect fails"},
        {g_strdup("kafka:no-such-host.invalid:9092"), -1, "unresolvable host"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_evt = -1;
        NvDsMsgApiHandle h = nvds_msgapi_connect(cases[i].conn, on_connect, NULL);
        if (cases[i].up == 1)
            CHECK(h != NULL && g_evt == NVDS_MSGAPI_EVT_SUCCESS, cases[i].what);
        else if (cases[i].up == 0)
            CHECK(h == NULL && g_evt == NVDS_MSGAPI_EVT_SERVICE_DOWN, cases[i].what);
        else /* resolver-dependent (no DNS in a sandbox): only one outcome event */
            CHECK((h == NULL && g_evt == NVDS_MSGAPI_EVT_SERVICE_DOWN) ||
                      (h != NULL && g_evt == NVDS_MSGAPI_EVT_SUCCESS),
                  cases[i].what);
        if (h)
            nvds_msgapi_disconnect(h);
        g_free(cases[i].conn);
    }
    CHECK(msgapi_kafka_disconnect(NULL) == NVDS_MSGAPI_ERR, "disconnect(NULL) is an error");

    /* librdkafka: a topic starting with '^' is a regex; an invalid one is refused. */
    gchar *conn = g_strdup_printf("kafka:127.0.0.1;%d", port);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "regex: connect");
    if (h) {
        char *bad[] = {(char *)"^(unclosed"};
        CHECK(nvds_msgapi_subscribe(h, bad, 1, on_ignore, NULL) == NVDS_MSGAPI_ERR,
              "invalid topic regex: subscribe fails");
        char *good[] = {g_sub_topic};
        CHECK(nvds_msgapi_subscribe(h, good, 1, on_ignore, NULL) == NVDS_MSGAPI_OK,
              "a valid subscribe still works afterwards");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    close(lfd);
}

/* DS nvds_kafka_proto fails connect only for an endpoint that is down. When the adapter
 * cannot tell (no socket, an unexpected connect error, poll failing), or the endpoint
 * accepts at once, connect goes ahead and librdkafka owns the connection. */
static void test_endpoint_probe_undecided(void)
{
    int port = 0, down = closed_port();
    int lfd = open_listener(&port);
    CHECK(lfd >= 0, "probe: listener");
    if (lfd < 0)
        return;
    gchar *up = g_strdup_printf("kafka:127.0.0.1;%d", port);
    gchar *gone = g_strdup_printf("kafka:127.0.0.1;%d", down);
    struct {
        int *knob;
        int value;
        const char *conn;
        const char *what;
    } cases[] = {
        {&g_fake_socket_errno, EMFILE, gone, "probe: no socket for the check"},
        {&g_fake_connect_errno, -1, gone, "probe: connect completes at once"},
        {&g_fake_connect_errno, EACCES, gone, "probe: connect refused by local policy"},
        {&g_fake_poll_errno, EINTR, up, "probe: poll fails while connecting"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_evt = -1;
        *cases[i].knob = cases[i].value;
        NvDsMsgApiHandle h = nvds_msgapi_connect((char *)cases[i].conn, on_connect, NULL);
        *cases[i].knob = 0;
        CHECK(h != NULL && g_evt == NVDS_MSGAPI_EVT_SUCCESS, cases[i].what);
        if (h)
            nvds_msgapi_disconnect(h);
    }

    /* The consumer needs its delivery thread; without it subscribe fails cleanly. */
    NvDsMsgApiHandle h = nvds_msgapi_connect(up, NULL, NULL);
    CHECK(h != NULL, "consumer thread: connect");
    if (h) {
        char *t[] = {g_sub_topic};
        g_fake_thread_fails = 1;
        CHECK(nvds_msgapi_subscribe(h, t, 1, on_ignore, NULL) == NVDS_MSGAPI_ERR,
              "consumer thread: subscribe fails when the thread cannot start");
        g_fake_thread_fails = 0;
        CHECK(nvds_msgapi_subscribe(h, t, 1, on_ignore, NULL) == NVDS_MSGAPI_OK,
              "consumer thread: a later subscribe works");
        nvds_msgapi_disconnect(h);
    }
    g_free(up);
    g_free(gone);
    close(lfd);
}
#endif /* MAINSTREAM_HAVE_RDKAFKA */

int main(void)
{
    g_dir = g_dir_make_tmp("nvmsg-kafka-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
    test_conn_str();
    test_defaults();
    test_cfg_keys();
    test_cfg_errors();
    test_conf_pairs();
    test_partition_key();
    test_partition_key_rfc8259();
    test_null_and_bad_values();
    test_signature();
#ifdef MAINSTREAM_HAVE_RDKAFKA
    test_connect_errors();
    test_security_cfg();
    test_bootstrap_forms();
    test_endpoint_probe_undecided();
#ifdef KAFKA_TEST_HAVE_MOCK
    test_transport_mock();
    printf("kafka transport: mock cluster roundtrip checked\n");
#else
    printf("SKIP kafka transport roundtrip (rdkafka_mock.h not installed)\n");
#endif
#else
    printf("SKIP kafka transport (librdkafka not in this build)\n");
#endif

    GDir *d = g_dir_open(g_dir, 0, NULL);
    if (d) {
        const char *n;
        while ((n = g_dir_read_name(d))) {
            gchar *p = g_build_filename(g_dir, n, NULL);
            g_unlink(p);
            g_free(p);
        }
        g_dir_close(d);
    }
    g_rmdir(g_dir);
    g_free(g_dir);

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("kafka adapter contract: ok\n");
    return 0;
}
