/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * AMQP adapter config / connection-string / connection-signature contract.
 * Derived from the DS 9.1 AMQP protocol adaptor docs (Apache):
 * src/utils/nvds_msgapi/amqp_protocol_adaptor/{README,cfg_amqp.txt} and
 * includes/nvds_msgapi.h (nvds_msgapi_connection_signature). No broker needed.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_amqp.h"
#include "nvds_msgapi.h"

#include <glib.h>
#include <glib/gstdio.h>

static int g_fail;
static gchar *g_dir;

#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void clear_env(void)
{
    g_unsetenv("USER_AMQP");
    g_unsetenv("PASSWORD_AMQP");
}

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

static int parse(const char *conn, const char *cfg, MsgapiAmqpConfig *c)
{
    memset(c, 0x5a, sizeof *c);
    return msgapi_amqp_parse_config(conn, cfg, c);
}

static void test_defaults(void)
{
    MsgapiAmqpConfig c;
    clear_env();
    CHECK(parse("amqp://127.0.0.1:5672", NULL, &c) == 0, "uri form parses");
    CHECK(strcmp(c.host, "127.0.0.1") == 0, "uri host");
    CHECK(c.port == 5672, "uri port");
    CHECK(strcmp(c.exchange, "amq.topic") == 0, "default exchange amq.topic");
    CHECK(strcmp(c.topic, "deepstream_topic") == 0, "default topic deepstream_topic");
    CHECK(c.frame_size == 131072, "default amqp-framesize 131072");
    CHECK(c.heartbeat == 0, "default amqp-heartbeat 0 (disabled)");
    CHECK(c.share_connection == 0, "share-connection off by default");
    CHECK(strcmp(c.username, "guest") == 0 && strcmp(c.password, "guest") == 0,
          "uri form without userinfo uses guest/guest");
}

static void test_conn_str_forms(void)
{
    MsgapiAmqpConfig c;
    clear_env();

    /* host;port;username;password */
    CHECK(parse("h1;5673;alice;secret", NULL, &c) == 0, "4-field string parses");
    CHECK(strcmp(c.host, "h1") == 0 && c.port == 5673, "4-field host/port");
    CHECK(strcmp(c.username, "alice") == 0 && strcmp(c.password, "secret") == 0,
          "4-field user/password");
    CHECK(parse("amqp:h1;5673;alice;secret", NULL, &c) == 0 && strcmp(c.host, "h1") == 0 &&
              c.port == 5673 && strcmp(c.password, "secret") == 0,
          "amqp: prefix accepted");

    /* host;port;username: password from cfg or PASSWORD_AMQP, else error */
    CHECK(parse("h1;5672;alice", NULL, &c) != 0, "3-field without any password is an error");
    gchar *pw = write_cfg("pw.txt", "[message-broker]\npassword = cfgpw\n");
    CHECK(parse("h1;5672;alice", pw, &c) == 0, "3-field + cfg password parses");
    CHECK(strcmp(c.username, "alice") == 0 && strcmp(c.password, "cfgpw") == 0,
          "3-field: user from string, password from cfg");
    g_setenv("PASSWORD_AMQP", "envpw", TRUE);
    CHECK(parse("h1;5672;alice", NULL, &c) == 0 && strcmp(c.password, "envpw") == 0,
          "3-field + PASSWORD_AMQP parses");
    clear_env();

    /* host;port: user and password from cfg or env, else error */
    CHECK(parse("h1;5672", NULL, &c) != 0, "2-field without credentials is an error");
    CHECK(parse("h1;5672", pw, &c) != 0, "2-field with cfg password but no user is an error");
    gchar *up = write_cfg("up.txt", "[message-broker]\nusername = bob\npassword = bobpw\n");
    CHECK(parse("h1;5672", up, &c) == 0, "2-field + cfg user/password parses");
    CHECK(strcmp(c.host, "h1") == 0 && c.port == 5672, "2-field host/port from string");
    CHECK(strcmp(c.username, "bob") == 0 && strcmp(c.password, "bobpw") == 0,
          "2-field credentials from cfg");
    g_setenv("USER_AMQP", "envu", TRUE);
    CHECK(parse("h1;5672", NULL, &c) != 0, "2-field with only USER_AMQP is an error");
    g_setenv("PASSWORD_AMQP", "envp", TRUE);
    CHECK(parse("h1;5672", NULL, &c) == 0 && strcmp(c.username, "envu") == 0 &&
              strcmp(c.password, "envp") == 0,
          "2-field + USER_AMQP/PASSWORD_AMQP parses");
    clear_env();

    /* invalid forms */
    CHECK(parse("a;1;c;d;e", NULL, &c) != 0, "more than 4 fields is an error");
    CHECK(parse(";5672;u;p", NULL, &c) != 0, "empty host is an error");
    CHECK(parse("h;notaport;u;p", NULL, &c) != 0, "non-numeric port is an error");
    CHECK(parse("h;70000;u;p", NULL, &c) != 0, "out-of-range port is an error");

    g_free(pw);
    g_free(up);
}

static void test_env_override(void)
{
    MsgapiAmqpConfig c;
    clear_env();
    gchar *up = write_cfg("env.txt", "[message-broker]\nusername = cfgu\npassword = cfgp\n");
    g_setenv("USER_AMQP", "envu", TRUE);
    g_setenv("PASSWORD_AMQP", "envp", TRUE);
    CHECK(parse("h;5672;stru;strp", up, &c) == 0, "parse with env set");
    CHECK(strcmp(c.username, "envu") == 0 && strcmp(c.password, "envp") == 0,
          "USER_AMQP/PASSWORD_AMQP override string credentials");
    CHECK(parse(NULL, up, &c) == 0 && strcmp(c.username, "envu") == 0 &&
              strcmp(c.password, "envp") == 0,
          "USER_AMQP/PASSWORD_AMQP override cfg credentials");
    clear_env();
    g_free(up);
}

static void test_cfg_keys(void)
{
    MsgapiAmqpConfig c;
    clear_env();
    gchar *full = write_cfg("full.txt", "[message-broker]\n"
                                        "hostname = broker.example\n"
                                        "port = 5999\n"
                                        "username = cu\n"
                                        "password = cp\n"
                                        "exchange = myexchange\n"
                                        "topic = mytopic\n"
                                        "amqp-framesize = 65536\n"
                                        "amqp-heartbeat = 30\n"
                                        "share-connection = 1\n");
    CHECK(parse(NULL, full, &c) == 0, "cfg-only parses");
    CHECK(strcmp(c.host, "broker.example") == 0, "cfg hostname");
    CHECK(c.port == 5999, "cfg port");
    CHECK(strcmp(c.username, "cu") == 0 && strcmp(c.password, "cp") == 0, "cfg credentials");
    CHECK(strcmp(c.exchange, "myexchange") == 0, "cfg exchange");
    CHECK(strcmp(c.topic, "mytopic") == 0, "cfg topic");
    CHECK(c.frame_size == 65536, "cfg amqp-framesize");
    CHECK(c.heartbeat == 30, "cfg amqp-heartbeat");
    CHECK(c.share_connection == 1, "cfg share-connection");
    CHECK(parse("", full, &c) == 0 && strcmp(c.host, "broker.example") == 0,
          "empty connection string uses cfg");

    /* connection string wins over cfg for host/port/credentials; cfg still sets the rest */
    CHECK(parse("h2;5700;su;sp", full, &c) == 0, "string + cfg parses");
    CHECK(strcmp(c.host, "h2") == 0 && c.port == 5700, "string host/port win over cfg");
    CHECK(strcmp(c.username, "su") == 0 && strcmp(c.password, "sp") == 0,
          "string credentials win over cfg");
    CHECK(strcmp(c.exchange, "myexchange") == 0 && strcmp(c.topic, "mytopic") == 0 &&
              c.frame_size == 65536 && c.heartbeat == 30,
          "cfg exchange/topic/framesize/heartbeat still apply");

    /* the shipped DS sample config */
    gchar *ds = write_cfg("cfg_amqp.txt", "[message-broker]\n"
                                          "hostname = localhost\n"
                                          "port = 5672\n"
                                          "username = guest\n"
                                          "password = guest\n"
                                          "exchange = amq.topic\n"
                                          "topic = topicname\n"
                                          "amqp-framesize = 131072\n"
                                          "#amqp-heartbeat = 0\n"
                                          "#share-connection = 1\n");
    CHECK(parse(NULL, ds, &c) == 0, "DS cfg_amqp.txt parses");
    CHECK(strcmp(c.host, "localhost") == 0 && c.port == 5672 && strcmp(c.topic, "topicname") == 0,
          "DS cfg_amqp.txt values");
    CHECK(c.heartbeat == 0 && c.share_connection == 0, "commented keys keep defaults");

    g_free(full);
    g_free(ds);
}

static void test_cfg_errors(void)
{
    MsgapiAmqpConfig c;
    clear_env();
    gchar *missing = g_build_filename(g_dir, "does-not-exist.txt", NULL);
    CHECK(parse("h;5672;u;p", missing, &c) != 0, "unreadable cfg is an error");
    gchar *nogrp = write_cfg("nogrp.txt", "[other]\nhostname = x\n");
    CHECK(parse("h;5672;u;p", nogrp, &c) != 0, "cfg without [message-broker] is an error");
    gchar *badport = write_cfg("badport.txt", "[message-broker]\nport = abc\n");
    CHECK(parse(NULL, badport, &c) != 0, "non-integer cfg port is an error");

    char big[600];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    gchar *body = g_strdup_printf("[message-broker]\nusername = %s\npassword = p\n", big);
    gchar *biguser = write_cfg("biguser.txt", body);
    CHECK(parse("h;5672", biguser, &c) != 0, "cfg username >= 512 bytes is an error");
    gchar *conn = g_strdup_printf("h;5672;u;%s", big);
    CHECK(parse(conn, NULL, &c) != 0, "string password >= 512 bytes is an error");
    gchar *conn3 = g_strdup_printf("h;5672;%s", big);
    g_setenv("PASSWORD_AMQP", "p", TRUE);
    CHECK(parse(conn3, NULL, &c) != 0, "3-field string username >= 512 bytes is an error");
    clear_env();
    g_free(conn3);

    /* 200-byte credentials are within the DS limit and must survive intact */
    char mid[201];
    memset(mid, 'k', sizeof mid - 1);
    mid[sizeof mid - 1] = '\0';
    gchar *conn2 = g_strdup_printf("h;5672;%s;%s", mid, mid);
    CHECK(parse(conn2, NULL, &c) == 0, "200-byte credentials parse");
    CHECK(strcmp(c.username, mid) == 0 && strcmp(c.password, mid) == 0,
          "200-byte credentials are not truncated");

    g_free(missing);
    g_free(nogrp);
    g_free(badport);
    g_free(body);
    g_free(biguser);
    g_free(conn);
    g_free(conn2);
}

static void test_topic(void)
{
    MsgapiAmqpConfig c;
    clear_env();
    CHECK(parse("h;5672;u;p", NULL, &c) == 0, "parse");
    CHECK(strcmp(msgapi_amqp_resolve_topic(&c, NULL), "deepstream_topic") == 0,
          "NULL topic -> deepstream_topic");
    CHECK(strcmp(msgapi_amqp_resolve_topic(&c, ""), "deepstream_topic") == 0,
          "empty topic -> deepstream_topic");
    CHECK(strcmp(msgapi_amqp_resolve_topic(&c, "events"), "events") == 0,
          "send topic takes precedence");
    char big[600];
    memset(big, 't', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    CHECK(strcmp(msgapi_amqp_resolve_topic(&c, big), "deepstream_topic") == 0,
          "over-long topic -> configured topic");
    gchar *t = write_cfg("topic.txt", "[message-broker]\ntopic = cfgtopic\n");
    CHECK(parse("h;5672;u;p", t, &c) == 0, "parse with cfg topic");
    CHECK(strcmp(msgapi_amqp_resolve_topic(&c, NULL), "cfgtopic") == 0, "NULL topic -> cfg topic");
    g_free(t);
}

static int is_hex64(const char *s)
{
    if (strlen(s) != 64)
        return 0;
    for (const char *p = s; *p; p++)
        if (!g_ascii_isxdigit(*p))
            return 0;
    return 1;
}

static void test_signature(void)
{
    char a[128], b[128];
    clear_env();
    gchar *share = write_cfg("share.txt", "[message-broker]\nshare-connection = 1\n");
    gchar *noshare = write_cfg("noshare.txt", "[message-broker]\nexchange = amq.topic\n");
    gchar *share0 = write_cfg("share0.txt", "[message-broker]\nshare-connection = 0\n");
    gchar *full = write_cfg("sigfull.txt", "[message-broker]\n"
                                           "hostname = h\nport = 5672\n"
                                           "username = u\npassword = p\n"
                                           "share-connection = 1\n");

    strcpy(a, "garbage");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", NULL, a, sizeof a) ==
              NVDS_MSGAPI_ERR,
          "NULL cfg -> ERR");
    CHECK(a[0] == '\0', "NULL cfg -> empty signature");

    strcpy(a, "garbage");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", noshare, a, sizeof a) ==
              NVDS_MSGAPI_OK,
          "share-connection unset -> OK");
    CHECK(a[0] == '\0', "share-connection unset -> empty signature");
    strcpy(a, "garbage");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share0, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              a[0] == '\0',
          "share-connection = 0 -> OK + empty");

    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share, a, sizeof a) ==
              NVDS_MSGAPI_OK,
          "share-connection = 1 -> OK");
    CHECK(is_hex64(a), "signature is 64 hex chars (SHA-256)");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "signature is stable");
    CHECK(msgapi_amqp_connection_signature((char *)"amqp:h;5672;u;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "amqp: prefix does not change the signature");
    CHECK(msgapi_amqp_connection_signature(NULL, full, b, sizeof b) == NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "same params via cfg -> same signature");

    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;q", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              is_hex64(b) && strcmp(a, b) != 0,
          "different password -> different signature");
    CHECK(msgapi_amqp_connection_signature((char *)"h2;5672;u;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "different host -> different signature");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5673;u;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "different port -> different signature");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;v;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "different user -> different signature");

    g_setenv("USER_AMQP", "envu", TRUE);
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "USER_AMQP is part of the resolved params");
    clear_env();

    strcpy(b, "garbage");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share, b, 64) == NVDS_MSGAPI_ERR,
          "max_len < 65 -> ERR");
    CHECK(b[0] == '\0', "max_len < 65 -> empty");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share, b, 65) == NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "max_len 65 is enough");

    CHECK(msgapi_amqp_connection_signature((char *)"a;1;c;d;e", share, b, sizeof b) ==
              NVDS_MSGAPI_ERR,
          "invalid broker string -> ERR");
    CHECK(b[0] == '\0', "invalid broker string -> empty");
    gchar *missing = g_build_filename(g_dir, "nope.txt", NULL);
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", missing, b, sizeof b) ==
              NVDS_MSGAPI_ERR,
          "unreadable cfg -> ERR");
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", share, NULL, 65) ==
              NVDS_MSGAPI_ERR,
          "NULL output -> ERR");

    g_free(share);
    g_free(noshare);
    g_free(share0);
    g_free(full);
    g_free(missing);
}

#ifdef MAINSTREAM_HAVE_RABBITMQ
static int g_evt = -1;
static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType ev)
{
    (void)h;
    g_evt = (int)ev;
}

static void test_connect_errors(void)
{
    clear_env();
    CHECK(msgapi_amqp_connect_config((char *)"amqp:a;1;c;d;e", NULL, NULL) == NULL,
          "invalid connection string -> NULL handle");
    CHECK(msgapi_amqp_connect_config((char *)"amqp:h;5672", NULL, NULL) == NULL,
          "missing credentials -> NULL handle");
    g_evt = -1;
    NvDsMsgApiHandle h =
        msgapi_amqp_connect_config((char *)"amqp:127.0.0.1;1;guest;guest", on_connect, NULL);
    CHECK(h == NULL, "closed port -> NULL handle");
    CHECK(g_evt == NVDS_MSGAPI_EVT_SERVICE_DOWN, "closed port -> SERVICE_DOWN");
}
#endif

int main(void)
{
    g_dir = g_dir_make_tmp("msgapi-amqp-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
    test_defaults();
    test_conn_str_forms();
    test_env_override();
    test_cfg_keys();
    test_cfg_errors();
    test_topic();
    test_signature();
#ifdef MAINSTREAM_HAVE_RABBITMQ
    test_connect_errors();
#else
    printf("SKIP amqp connect error paths (librabbitmq not in this build)\n");
#endif
    GDir *d = g_dir_open(g_dir, 0, NULL);
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d))) {
            gchar *p = g_build_filename(g_dir, n, NULL);
            g_remove(p);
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
    printf("nvmsgbroker amqp: ok\n");
    return 0;
}
