/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MQTT adapter config / connection-string / connection-signature contract.
 * Derived from the DS 9.1 MQTT protocol adaptor (Apache):
 * src/utils/nvds_msgapi/mqtt_protocol_adaptor/{README,cfg_mqtt.txt,nvds_mqtt_proto.cpp}
 * and includes/nvds_msgapi.h (nvds_msgapi_connection_signature). No broker needed.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_mqtt.h"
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
    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");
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

static int parse(const char *conn, const char *cfg, MsgapiMqttConfig *c)
{
    memset(c, 0x5a, sizeof *c);
    return msgapi_mqtt_parse_config(conn, cfg, c);
}

static gchar *repeat_char(char ch, size_t n)
{
    gchar *s = g_malloc(n + 1);
    memset(s, ch, n);
    s[n] = '\0';
    return s;
}

static void test_ds_connection_string(void)
{
    MsgapiMqttConfig c;
    clear_env();

    CHECK(parse("localhost;1883", NULL, &c) == 0, "host;port parses");
    CHECK(strcmp(c.host, "localhost") == 0, "host;port host");
    CHECK(c.port == 1883, "host;port port");
    CHECK(c.topic[0] == '\0', "host;port has no topic");
    CHECK(c.username[0] == '\0' && c.password[0] == '\0', "no credentials by default");
    CHECK(c.client_id[0] == '\0', "client-id defaults to empty (random id)");
    CHECK(c.loop_timeout == MSGAPI_MQTT_DEFAULT_LOOP_TIMEOUT && c.loop_timeout == 2000,
          "loop-timeout default 2000 ms");
    CHECK(c.loop_timeout_set == 0, "loop-timeout not set without cfg");
    CHECK(c.keep_alive == MSGAPI_MQTT_DEFAULT_KEEP_ALIVE && c.keep_alive == 60,
          "keep-alive default 60 s");
    CHECK(c.enable_tls == 0, "TLS off by default");
    CHECK(c.share_connection == 0, "share-connection off by default");
    CHECK(c.set_threaded == 1, "set-threaded on by default");

    CHECK(parse("mqtt:localhost;1883", NULL, &c) == 0 && strcmp(c.host, "localhost") == 0 &&
              c.port == 1883,
          "mqtt: prefix accepted on the DS form");
    CHECK(parse("mqtt://localhost;1884", NULL, &c) == 0 && strcmp(c.host, "localhost") == 0 &&
              c.port == 1884,
          "mqtt:// prefix accepted on the DS form");

    /* The third field is the legacy topic, never a username. */
    CHECK(parse("broker.local;1883;legacy-topic", NULL, &c) == 0, "host;port;topic parses");
    CHECK(strcmp(c.topic, "legacy-topic") == 0, "third field is the legacy topic");
    CHECK(c.username[0] == '\0' && c.password[0] == '\0',
          "third field is not taken as a credential");

    /* DS: more than two ';' is invalid, as are empty host/port and port <= 0. */
    CHECK(parse("h;1883;user;pass", NULL, &c) == -1, "four fields rejected (>2 ';')");
    CHECK(parse("h;1883;t;", NULL, &c) == -1, "three ';' rejected");
    CHECK(parse(";1883", NULL, &c) == -1, "empty host rejected");
    CHECK(parse("h;", NULL, &c) == -1, "empty port rejected");
    CHECK(parse("h;0", NULL, &c) == -1, "port 0 rejected");
    CHECK(parse("h;-5", NULL, &c) == -1, "negative port rejected");
    CHECK(parse("h;abc", NULL, &c) == -1, "non-numeric port rejected");
    CHECK(parse("h;70000", NULL, &c) == -1, "port > 65535 rejected");
    CHECK(parse(NULL, NULL, &c) == -1, "NULL connection string rejected");
    CHECK(parse("", NULL, &c) == -1, "empty connection string rejected");
    CHECK(parse("mqtt://", NULL, &c) == -1, "scheme without a host rejected");
    CHECK(msgapi_mqtt_parse_config("h;1883", NULL, NULL) == -1, "NULL out rejected");
}

static void test_uri_extension(void)
{
    MsgapiMqttConfig c;
    clear_env();
    CHECK(parse("mqtt://127.0.0.1:1884", NULL, &c) == 0, "uri parses");
    CHECK(strcmp(c.host, "127.0.0.1") == 0 && c.port == 1884, "uri host and port");
    CHECK(parse("mqtt://broker", NULL, &c) == 0 && c.port == 1883, "uri default port 1883");
    CHECK(parse("mqtt://u:p@broker:2000", NULL, &c) == 0, "uri with userinfo parses");
    CHECK(strcmp(c.username, "u") == 0 && strcmp(c.password, "p") == 0, "uri userinfo");
    CHECK(strcmp(c.host, "broker") == 0 && c.port == 2000, "uri host after userinfo");
    CHECK(parse("mqtt://only@broker", NULL, &c) == 0 && strcmp(c.username, "only") == 0 &&
              c.password[0] == '\0',
          "uri user without password");
    CHECK(parse("mqtt://broker:bad", NULL, &c) == -1, "uri bad port rejected");
    CHECK(parse("mqtt://broker:0", NULL, &c) == -1, "uri port 0 rejected");
    CHECK(parse("mqtt://broker:1884/any/path", NULL, &c) == 0 && strcmp(c.host, "broker") == 0 &&
              c.port == 1884,
          "uri [/...] suffix is ignored");
    CHECK(parse("mqtt://:1884", NULL, &c) == -1, "uri empty host rejected");
    CHECK(parse("mqtt://u:p@", NULL, &c) == -1, "uri userinfo without host rejected");
    gchar *big = repeat_char('u', MSGAPI_MQTT_MAX_LEN);
    gchar *s = g_strdup_printf("mqtt://%s@broker", big);
    CHECK(parse(s, NULL, &c) == -1, "uri over-long user rejected (never truncated)");
    g_free(s);
    s = g_strdup_printf("mqtt://u:%s@broker", big);
    CHECK(parse(s, NULL, &c) == -1, "uri over-long password rejected");
    g_free(s);
    s = g_strdup_printf("mqtt://%s", big);
    CHECK(parse(s, NULL, &c) == -1, "uri over-long host rejected");
    g_free(s);
    g_free(big);
}

static void test_cfg_keys(void)
{
    MsgapiMqttConfig c;
    clear_env();
    gchar *full = write_cfg("full.txt", "[message-broker]\n"
                                        "username = cfg-user\n"
                                        "password = cfg-pass\n"
                                        "client-id = uniqueID\n"
                                        "enable-tls = 1\n"
                                        "tls-cafile = /etc/ca.crt\n"
                                        "tls-capath = /etc/certs\n"
                                        "tls-certfile = /etc/client.crt\n"
                                        "tls-keyfile = /etc/client.key\n"
                                        "share-connection = 1\n"
                                        "loop-timeout = 150\n"
                                        "keep-alive = 30\n"
                                        "set-threaded = 0\n");
    CHECK(parse("localhost;1883", full, &c) == 0, "full cfg parses");
    CHECK(strcmp(c.username, "cfg-user") == 0, "cfg username");
    CHECK(strcmp(c.password, "cfg-pass") == 0, "cfg password");
    CHECK(strcmp(c.client_id, "uniqueID") == 0, "cfg client-id");
    CHECK(c.enable_tls == 1, "cfg enable-tls");
    CHECK(strcmp(c.cafile, "/etc/ca.crt") == 0, "cfg tls-cafile");
    CHECK(strcmp(c.capath, "/etc/certs") == 0, "cfg tls-capath");
    CHECK(strcmp(c.certfile, "/etc/client.crt") == 0, "cfg tls-certfile");
    CHECK(strcmp(c.keyfile, "/etc/client.key") == 0, "cfg tls-keyfile");
    CHECK(c.share_connection == 1, "cfg share-connection");
    CHECK(c.loop_timeout == 150 && c.loop_timeout_set == 1, "cfg loop-timeout");
    CHECK(c.keep_alive == 30, "cfg keep-alive");
    CHECK(c.set_threaded == 0, "cfg set-threaded = 0");
    CHECK(msgapi_mqtt_do_work_timeout(&c) == 150, "do_work blocks up to the cfg loop-timeout");

    /* The shipped DS sample (cfg_mqtt.txt): TLS keys commented out. */
    gchar *sample = write_cfg("sample.txt", "[message-broker]\n"
                                            "username = user\n"
                                            "password = password\n"
                                            "client-id = uniqueID\n"
                                            "#enable-tls = 1\n"
                                            "#share-connection = 1\n"
                                            "#loop-timeout = 2000\n"
                                            "#keep-alive = 60\n"
                                            "#set-threaded = 1\n");
    CHECK(parse("localhost;1883", sample, &c) == 0, "DS sample cfg parses");
    CHECK(strcmp(c.username, "user") == 0 && strcmp(c.password, "password") == 0,
          "DS sample credentials");
    CHECK(c.enable_tls == 0 && c.share_connection == 0 && c.set_threaded == 1,
          "DS sample defaults for commented keys");
    CHECK(c.loop_timeout == 2000 && c.loop_timeout_set == 0 && c.keep_alive == 60,
          "DS sample timing defaults");
    CHECK(msgapi_mqtt_do_work_timeout(&c) == 0, "do_work does not block without loop-timeout");

    /* DS: a loop-timeout / keep-alive that is not a number falls back to the default. */
    gchar *junk = write_cfg("junk.txt", "[message-broker]\nloop-timeout = abc\nkeep-alive = xyz\n");
    CHECK(parse("h;1883", junk, &c) == 0, "non-numeric timing keys are not an error");
    CHECK(c.loop_timeout == 2000 && c.keep_alive == 60, "non-numeric timing keys -> defaults");

    gchar *neg = write_cfg("neg.txt", "[message-broker]\nloop-timeout = -1\n");
    CHECK(parse("h;1883", neg, &c) == -1, "negative loop-timeout rejected");
    gchar *ka = write_cfg("ka.txt", "[message-broker]\nkeep-alive = 3\n");
    CHECK(parse("h;1883", ka, &c) == -1, "keep-alive 1..4 rejected (libmosquitto minimum 5)");
    gchar *ka0 = write_cfg("ka0.txt", "[message-broker]\nkeep-alive = 0\nloop-timeout = 0\n");
    CHECK(parse("h;1883", ka0, &c) == 0 && c.keep_alive == 0 && c.loop_timeout == 0 &&
              c.loop_timeout_set == 1,
          "keep-alive 0 and loop-timeout 0 accepted");

    /* DS flag parsing: on when the value starts with "1". */
    gchar *flags = write_cfg("flags.txt", "[message-broker]\n"
                                          "enable-tls = 0\n"
                                          "tls-cafile = /etc/ca.crt\n"
                                          "share-connection = 0\n"
                                          "set-threaded = 1\n");
    CHECK(parse("h;1883", flags, &c) == 0, "flags cfg parses");
    CHECK(c.enable_tls == 0 && c.share_connection == 0 && c.set_threaded == 1, "flags off/on");

    gchar *nogroup = write_cfg("nogroup.txt", "[other]\nusername = x\n");
    CHECK(parse("h;1883", nogroup, &c) == 0, "cfg without [message-broker] is not an error");
    CHECK(c.username[0] == '\0' && c.set_threaded == 1, "cfg without group contributes nothing");

    gchar *missing = g_build_filename(g_dir, "does-not-exist.txt", NULL);
    CHECK(parse("h;1883", missing, &c) == -1, "unreadable cfg path rejected (fail closed)");
    CHECK(parse("h;1883", "", &c) == 0, "empty cfg path means no cfg");

    g_free(full);
    g_free(sample);
    g_free(junk);
    g_free(neg);
    g_free(ka);
    g_free(ka0);
    g_free(flags);
    g_free(nogroup);
    g_free(missing);
}

static void test_tls_rules(void)
{
    MsgapiMqttConfig c;
    clear_env();
    gchar *noca = write_cfg("noca.txt", "[message-broker]\nenable-tls = 1\n");
    CHECK(parse("h;8883", noca, &c) == -1, "enable-tls without cafile/capath rejected");
    gchar *capath = write_cfg("capath.txt", "[message-broker]\nenable-tls = 1\ntls-capath = /d\n");
    CHECK(parse("h;8883", capath, &c) == 0 && c.enable_tls == 1 && strcmp(c.capath, "/d") == 0 &&
              c.cafile[0] == '\0',
          "enable-tls with capath only");
    gchar *cafile = write_cfg("cafile.txt", "[message-broker]\nenable-tls = 1\ntls-cafile = /c\n");
    CHECK(parse("h;8883", cafile, &c) == 0 && strcmp(c.cafile, "/c") == 0,
          "enable-tls with cafile only");
    g_free(noca);
    g_free(capath);
    g_free(cafile);
}

static void test_env_credentials(void)
{
    MsgapiMqttConfig c;
    gchar *cfg = write_cfg("creds.txt", "[message-broker]\nusername = cu\npassword = cp\n");

    clear_env();
    g_setenv("USER_MQTT", "env-user", TRUE);
    g_setenv("PASSWORD_MQTT", "env-pass", TRUE);
    CHECK(parse("h;1883", cfg, &c) == 0, "env creds parse");
    CHECK(strcmp(c.username, "env-user") == 0 && strcmp(c.password, "env-pass") == 0,
          "USER_MQTT / PASSWORD_MQTT override cfg");
    CHECK(parse("mqtt://uu:pp@h:1883", NULL, &c) == 0 && strcmp(c.username, "env-user") == 0 &&
              strcmp(c.password, "env-pass") == 0,
          "env overrides URI userinfo");

    clear_env();
    g_setenv("PASSWORD_MQTT", "only-pass", TRUE);
    CHECK(parse("h;1883", cfg, &c) == 0 && strcmp(c.username, "cu") == 0 &&
              strcmp(c.password, "only-pass") == 0,
          "env password alone overrides only the password");

    clear_env();
    g_setenv("USER_MQTT", "", TRUE);
    CHECK(parse("h;1883", cfg, &c) == 0 && c.username[0] == '\0' && strcmp(c.password, "cp") == 0,
          "USER_MQTT set to empty overrides the cfg username (DS: set, not non-empty)");

    clear_env();
    CHECK(parse("mqtt://uu:pp@h:1883", cfg, &c) == 0 && strcmp(c.username, "uu") == 0 &&
              strcmp(c.password, "pp") == 0,
          "URI userinfo overrides cfg credentials");
    clear_env();
    g_free(cfg);
}

static void test_field_limits(void)
{
    MsgapiMqttConfig c;
    clear_env();
    gchar *ok = repeat_char('u', MSGAPI_MQTT_MAX_LEN - 1);
    gchar *big = repeat_char('u', MSGAPI_MQTT_MAX_LEN);

    gchar *body = g_strdup_printf("[message-broker]\nusername = %s\n", ok);
    gchar *cfg = write_cfg("len-ok.txt", body);
    CHECK(parse("h;1883", cfg, &c) == 0 && strlen(c.username) == MSGAPI_MQTT_MAX_LEN - 1,
          "1023-byte cfg username accepted whole");
    g_free(body);
    g_free(cfg);

    body = g_strdup_printf("[message-broker]\nusername = %s\n", big);
    cfg = write_cfg("len-user.txt", body);
    CHECK(parse("h;1883", cfg, &c) == -1, "1024-byte cfg username rejected, not truncated");
    g_free(body);
    g_free(cfg);

    body = g_strdup_printf("[message-broker]\nclient-id = %s\n", big);
    cfg = write_cfg("len-cid.txt", body);
    CHECK(parse("h;1883", cfg, &c) == -1, "1024-byte client-id rejected");
    g_free(body);
    g_free(cfg);

    body = g_strdup_printf("[message-broker]\nenable-tls = 1\ntls-cafile = %s\n", big);
    cfg = write_cfg("len-ca.txt", body);
    CHECK(parse("h;1883", cfg, &c) == -1, "1024-byte tls-cafile rejected");
    g_free(body);
    g_free(cfg);

    g_setenv("PASSWORD_MQTT", big, TRUE);
    CHECK(parse("h;1883", NULL, &c) == -1, "1024-byte PASSWORD_MQTT rejected (DS)");
    clear_env();
    g_setenv("USER_MQTT", big, TRUE);
    CHECK(parse("h;1883", NULL, &c) == -1, "1024-byte USER_MQTT rejected (DS)");
    clear_env();

    gchar *host = g_strdup_printf("%s;1883", big);
    CHECK(parse(host, NULL, &c) == -1, "1024-byte host rejected");
    g_free(host);
    gchar *topic = g_strdup_printf("h;1883;%s", big);
    CHECK(parse(topic, NULL, &c) == -1, "1024-byte legacy topic rejected");
    g_free(topic);

    g_free(ok);
    g_free(big);
}

static void test_resolve_topic(void)
{
    MsgapiMqttConfig c;
    clear_env();
    CHECK(parse("h;1883;legacy", NULL, &c) == 0, "legacy topic conn parses");
    const char *t = msgapi_mqtt_resolve_topic(&c, "explicit");
    CHECK(t && strcmp(t, "explicit") == 0, "explicit topic wins");
    t = msgapi_mqtt_resolve_topic(&c, NULL);
    CHECK(t && strcmp(t, "legacy") == 0, "NULL topic -> connection-string topic");
    t = msgapi_mqtt_resolve_topic(&c, "");
    CHECK(t && strcmp(t, "legacy") == 0, "empty topic -> connection-string topic");
    CHECK(parse("h;1883", NULL, &c) == 0, "no legacy topic conn parses");
    CHECK(msgapi_mqtt_resolve_topic(&c, NULL) == NULL, "no topic anywhere -> NULL (send error)");
    CHECK(msgapi_mqtt_resolve_topic(&c, "") == NULL, "empty topic, none configured -> NULL");
}

static int is_hex64(const char *s)
{
    if (strlen(s) != 64)
        return 0;
    for (int i = 0; i < 64; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return 1;
}

typedef NvDsMsgApiErrorType (*sig_fn)(char *, char *, char *, int);

static void check_signature(sig_fn fn, const char *prefix, const char *label)
{
    char a[128], b[128];
    gchar *msg;
    clear_env();
    gchar *share = write_cfg("sig-share.txt", "[message-broker]\n"
                                              "username = user\n"
                                              "password = password\n"
                                              "share-connection = 1\n");
    gchar *noshare = write_cfg("sig-noshare.txt", "[message-broker]\nusername = user\n");
    gchar *share0 = write_cfg("sig-share0.txt", "[message-broker]\nshare-connection = 0\n");
    gchar *nogroup = write_cfg("sig-nogroup.txt", "[other]\nshare-connection = 1\n");
    gchar *missing = g_build_filename(g_dir, "sig-nope.txt", NULL);
    gchar *conn = g_strdup_printf("%slocalhost;1883", prefix);

#define SIG_CHECK(cond, what)                                                                      \
    do {                                                                                           \
        msg = g_strdup_printf("%s: %s", label, what);                                              \
        CHECK(cond, msg);                                                                          \
        g_free(msg);                                                                               \
    } while (0)

    strcpy(a, "junk");
    SIG_CHECK(fn(conn, NULL, a, sizeof a) == NVDS_MSGAPI_ERR, "NULL cfg -> ERR");
    SIG_CHECK(a[0] == '\0', "output cleared on error");
    strcpy(a, "junk");
    SIG_CHECK(fn(conn, missing, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0',
              "unreadable cfg -> ERR + empty");
    SIG_CHECK(fn(conn, nogroup, a, sizeof a) == NVDS_MSGAPI_ERR && a[0] == '\0',
              "cfg without [message-broker] -> ERR");
    strcpy(a, "junk");
    SIG_CHECK(fn(conn, noshare, a, sizeof a) == NVDS_MSGAPI_OK && a[0] == '\0',
              "share-connection unset -> OK + empty");
    SIG_CHECK(fn(conn, share0, a, sizeof a) == NVDS_MSGAPI_OK && a[0] == '\0',
              "share-connection = 0 -> OK + empty");

    SIG_CHECK(fn(conn, share, a, sizeof a) == NVDS_MSGAPI_OK, "share-connection = 1 -> OK");
    SIG_CHECK(is_hex64(a), "signature is 64 lowercase hex chars (SHA-256)");
    gchar *expect =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, "localhost;1883;user;password", -1);
    SIG_CHECK(expect && strcmp(a, expect) == 0, "SHA-256 of host;port;cfg user;cfg password");
    g_free(expect);

    SIG_CHECK(fn(conn, share, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) == 0,
              "signature is stable");
    gchar *legacy = g_strdup_printf("%slocalhost;1883;some-topic", prefix);
    SIG_CHECK(fn(legacy, share, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) == 0,
              "legacy topic field does not change the signature");
    g_free(legacy);
    g_setenv("USER_MQTT", "env-user", TRUE);
    g_setenv("PASSWORD_MQTT", "env-pass", TRUE);
    SIG_CHECK(fn(conn, share, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) == 0,
              "env credentials do not change the signature (DS: cfg only)");
    clear_env();
    gchar *other_port = g_strdup_printf("%slocalhost;1884", prefix);
    SIG_CHECK(fn(other_port, share, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) != 0,
              "different port -> different signature");
    g_free(other_port);
    gchar *other_host = g_strdup_printf("%sotherhost;1883", prefix);
    SIG_CHECK(fn(other_host, share, b, sizeof b) == NVDS_MSGAPI_OK && strcmp(a, b) != 0,
              "different host -> different signature");
    g_free(other_host);

    SIG_CHECK(fn(conn, share, b, 64) == NVDS_MSGAPI_ERR && b[0] == '\0',
              "max_len 64 is too small -> ERR");
    SIG_CHECK(fn(conn, share, b, MSGAPI_MQTT_SIGNATURE_LEN) == NVDS_MSGAPI_OK && strcmp(a, b) == 0,
              "max_len 65 is enough");
    gchar *bad = g_strdup_printf("%sh;1;t;x", prefix);
    SIG_CHECK(fn(bad, share, b, sizeof b) == NVDS_MSGAPI_ERR && b[0] == '\0',
              "invalid connection string -> ERR");
    g_free(bad);
    SIG_CHECK(fn(conn, share, NULL, 65) == NVDS_MSGAPI_ERR, "NULL output -> ERR");
    SIG_CHECK(fn(conn, share, b, 0) == NVDS_MSGAPI_ERR, "max_len 0 -> ERR");
#undef SIG_CHECK

    g_free(conn);
    g_free(share);
    g_free(noshare);
    g_free(share0);
    g_free(nogroup);
    g_free(missing);
}

static void test_signature(void)
{
    check_signature(msgapi_mqtt_connection_signature, "", "msgapi_mqtt_connection_signature");
    check_signature(msgapi_mqtt_connection_signature,
                    "mqtt:", "msgapi_mqtt_connection_signature mqtt:");
    /* The public entry point routes mqtt: connection strings to the MQTT adapter. */
    check_signature(nvds_msgapi_connection_signature,
                    "mqtt:", "nvds_msgapi_connection_signature mqtt:");
    check_signature(nvds_msgapi_connection_signature, "mqtt://",
                    "nvds_msgapi_connection_signature mqtt://");

    /* URI form: same resolved identity as the DS form. */
    char a[80], b[80];
    gchar *share = write_cfg("sig-uri.txt", "[message-broker]\nusername = user\n"
                                            "password = password\nshare-connection = 1\n");
    CHECK(msgapi_mqtt_connection_signature((char *)"localhost;1883", share, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              msgapi_mqtt_connection_signature((char *)"mqtt://localhost:1883", share, b,
                                               sizeof b) == NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "mqtt://host:port and host;port give the same signature");
    CHECK(msgapi_mqtt_connection_signature((char *)"mqtt://u2:p2@localhost:1883", share, b,
                                           sizeof b) == NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "URI userinfo stands in for cfg credentials");
    g_free(share);
}

static void test_identity(void)
{
    CHECK(strcmp(msgapi_mqtt_get_protocol_name(), "MQTT") == 0, "protocol name MQTT");
    CHECK(strcmp(msgapi_mqtt_getversion(), "4.0") == 0, "adaptor version 4.0");
}

static void rm_dir(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d))) {
            gchar *p = g_build_filename(dir, n, NULL);
            g_unlink(p);
            g_free(p);
        }
        g_dir_close(d);
    }
    g_rmdir(dir);
}

int main(void)
{
    g_dir = g_dir_make_tmp("nvmsg-mqtt-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
    test_ds_connection_string();
    test_uri_extension();
    test_cfg_keys();
    test_tls_rules();
    test_env_credentials();
    test_field_limits();
    test_resolve_topic();
    test_signature();
    test_identity();
    clear_env();
    rm_dir(g_dir);
    g_free(g_dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker mqtt contract: ok\n");
    return 0;
}
