/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Azure IoT Hub adapter contract. Derived from the DS 9.1 Azure adaptors
 * (Apache): src/utils/nvds_msgapi/azure_protocol_adaptor/{device_client,module_client}
 * (README, cfg_azure.txt, connection-string / custom_msg_properties / signature rules),
 * common_src/nvds_utils.cpp (share-connection lookup, SHA-256 signature),
 * includes/nvds_msgapi.h, and the public Azure IoT Hub docs (MQTT support: client id,
 * username, devices/<id>/messages/events/<property_bag>, QoS 1 PUBACK; SAS tokens).
 *
 * No IoT hub needed: the transport is exercised against an in-process fake IoT Hub
 * MQTT 3.1.1 endpoint on 127.0.0.1 (plain TCP via the azure-tls=0 cfg extension).
 * SAS vectors were computed independently with the Python sample from the Azure docs.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_azure.h"
#include "nvds_msgapi.h"

#include <glib.h>
#include <glib/gstdio.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_fail;
static gchar *g_dir;

#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* base64("0123456789abcdef0123456789abcdef") */
#define KEY "MDEyMzQ1Njc4OWFiY2RlZjAxMjM0NTY3ODlhYmNkZWY="
#define HUB "myhub.azure-devices.net"
#define DEV_CONN "HostName=" HUB ";DeviceId=dev1;SharedAccessKey=" KEY
#define MOD_CONN "HostName=" HUB ";DeviceId=dev1;ModuleId=mod1;SharedAccessKey=" KEY
/* the fake hub: identity names the hub, the gateway is the local endpoint */
#define LOCAL_CONN "azure://" DEV_CONN ";GatewayHostName=127.0.0.1"

static gchar *write_cfg(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    if (!g_file_set_contents(path, body, -1, NULL)) {
        fprintf(stderr, "FAIL cannot write %s\n", path);
        g_fail++;
    }
    return path;
}

static int parse(const char *conn, const char *cfg, MsgapiAzureConfig *c)
{
    memset(c, 0, sizeof *c);
    return msgapi_azure_parse_config(conn, cfg, c);
}

static const char *prop(const MsgapiAzureConfig *c, const char *k)
{
    for (int i = 0; i < c->nprops; i++)
        if (strcmp(c->prop_keys[i], k) == 0)
            return c->prop_values[i];
    return NULL;
}

/* ---------------------------------------------------------------- config */

static void test_conn_str_forms(void)
{
    MsgapiAzureConfig c;
    g_unsetenv(MSGAPI_AZURE_ENV_EDGE_CONN);

    CHECK(parse(DEV_CONN, NULL, &c) == 0, "device connection string parses");
    CHECK(strcmp(c.host_name, HUB) == 0, "HostName");
    CHECK(strcmp(c.device_id, "dev1") == 0, "DeviceId");
    CHECK(strcmp(c.shared_access_key, KEY) == 0, "SharedAccessKey kept verbatim (base64)");
    CHECK(c.module_id[0] == '\0' && c.gateway_host[0] == '\0', "no ModuleId / GatewayHostName");
    CHECK(strcmp(c.connection_str, DEV_CONN) == 0, "resolved connection string");
    CHECK(c.port == MSGAPI_AZURE_DEFAULT_PORT && c.port == 8883, "default port 8883 (MQTT/TLS)");
    CHECK(c.tls == 1, "TLS on by default");
    CHECK(c.cleanup_timeout == 10, "DS default cleanup-timeout 10 s");
    CHECK(c.share_connection == 0, "share-connection off by default");
    CHECK(c.nprops == 0, "no custom properties by default");
    msgapi_azure_config_clear(&c);

    CHECK(parse("azure://" DEV_CONN, NULL, &c) == 0 && strcmp(c.device_id, "dev1") == 0,
          "azure:// prefix accepted");
    CHECK(strcmp(c.connection_str, DEV_CONN) == 0, "azure:// prefix stripped");
    msgapi_azure_config_clear(&c);
    CHECK(parse("azure:" DEV_CONN, NULL, &c) == 0 && strcmp(c.connection_str, DEV_CONN) == 0,
          "azure: prefix accepted and stripped");
    msgapi_azure_config_clear(&c);

    CHECK(parse("SharedAccessKey=" KEY ";DeviceId=d2;HostName=h2.azure-devices.net", NULL, &c) ==
                  0 &&
              strcmp(c.device_id, "d2") == 0 && strcmp(c.host_name, "h2.azure-devices.net") == 0,
          "field order does not matter");
    msgapi_azure_config_clear(&c);

    CHECK(parse(MOD_CONN ";GatewayHostName=edge.local;SharedAccessKeyName=pol", NULL, &c) == 0,
          "module string with gateway parses");
    CHECK(strcmp(c.module_id, "mod1") == 0, "ModuleId");
    CHECK(strcmp(c.gateway_host, "edge.local") == 0, "GatewayHostName");
    CHECK(strcmp(c.shared_access_key_name, "pol") == 0, "SharedAccessKeyName");
    msgapi_azure_config_clear(&c);

    /* the key may itself end in '=' padding: split on the first '=' only */
    CHECK(parse("HostName=h;DeviceId=d;SharedAccessKey=YWJjZA==", NULL, &c) == 0 &&
              strcmp(c.shared_access_key, "YWJjZA==") == 0,
          "base64 padding preserved in SharedAccessKey");
    msgapi_azure_config_clear(&c);

    /* DS validate_connection_str: HostName=, DeviceId=, SharedAccessKey= all required */
    CHECK(parse("HostName=h;DeviceId=d", NULL, &c) != 0, "missing SharedAccessKey rejected");
    msgapi_azure_config_clear(&c);
    CHECK(parse("HostName=h;SharedAccessKey=" KEY, NULL, &c) != 0, "missing DeviceId rejected");
    msgapi_azure_config_clear(&c);
    CHECK(parse("DeviceId=d;SharedAccessKey=" KEY, NULL, &c) != 0, "missing HostName rejected");
    msgapi_azure_config_clear(&c);
    CHECK(parse("HostName=;DeviceId=d;SharedAccessKey=" KEY, NULL, &c) != 0,
          "empty HostName rejected");
    msgapi_azure_config_clear(&c);
    CHECK(parse("azure://127.0.0.1", NULL, &c) != 0, "bare host is not a connection string");
    msgapi_azure_config_clear(&c);
    CHECK(parse(NULL, NULL, &c) != 0, "no connection string anywhere is an error");
    msgapi_azure_config_clear(&c);
    CHECK(parse("", NULL, &c) != 0, "empty connection string and no cfg is an error");
    msgapi_azure_config_clear(&c);

    /* DS: connection string buffer is 1024 bytes */
    GString *big = g_string_new("HostName=h;DeviceId=d;SharedAccessKey=" KEY ";x=");
    while (big->len < MSGAPI_AZURE_MAX_CONN_LEN)
        g_string_append_c(big, 'a');
    CHECK(parse(big->str, NULL, &c) != 0, "connection string >= 1024 bytes rejected");
    msgapi_azure_config_clear(&c);
    g_string_free(big, TRUE);
}

static void test_cfg_sources(void)
{
    MsgapiAzureConfig c;
    g_unsetenv(MSGAPI_AZURE_ENV_EDGE_CONN);

    gchar *cfg = write_cfg("conn.txt", "[message-broker]\n"
                                       "connection_str = HostName=cfghub.azure-devices.net;"
                                       "DeviceId=cfgdev;SharedAccessKey=" KEY "\n");
    CHECK(parse(NULL, cfg, &c) == 0 && strcmp(c.device_id, "cfgdev") == 0,
          "NULL connect string -> cfg connection_str");
    msgapi_azure_config_clear(&c);
    CHECK(parse("", cfg, &c) == 0 && strcmp(c.device_id, "cfgdev") == 0,
          "empty connect string -> cfg connection_str");
    msgapi_azure_config_clear(&c);
    CHECK(parse("azure://", cfg, &c) == 0 && strcmp(c.device_id, "cfgdev") == 0,
          "bare azure:// -> cfg connection_str");
    msgapi_azure_config_clear(&c);
    CHECK(parse(DEV_CONN, cfg, &c) == 0 && strcmp(c.device_id, "dev1") == 0,
          "connect string wins over cfg connection_str (DS README)");
    msgapi_azure_config_clear(&c);
    CHECK(parse("HostName=h;DeviceId=d", cfg, &c) != 0,
          "malformed connect string is an error, no fallback to cfg (DS)");
    msgapi_azure_config_clear(&c);

    gchar *bad = write_cfg("badconn.txt", "[message-broker]\nconnection_str = HostName=h\n");
    CHECK(parse(NULL, bad, &c) != 0, "malformed cfg connection_str is an error");
    msgapi_azure_config_clear(&c);

    GString *body = g_string_new("[message-broker]\nconnection_str = HostName=h;DeviceId=d;"
                                 "SharedAccessKey=" KEY ";x=");
    while (body->len < 40 + MSGAPI_AZURE_MAX_CONN_LEN)
        g_string_append_c(body, 'a');
    g_string_append_c(body, '\n');
    gchar *longcfg = write_cfg("long.txt", body->str);
    CHECK(parse(NULL, longcfg, &c) != 0, "cfg connection_str >= 1024 bytes rejected (DS)");
    msgapi_azure_config_clear(&c);
    g_string_free(body, TRUE);

    gchar *nogroup = write_cfg("nogroup.txt", "[other]\nconnection_str = " DEV_CONN "\n");
    CHECK(parse(DEV_CONN, nogroup, &c) != 0, "cfg without [message-broker] rejected (DS)");
    msgapi_azure_config_clear(&c);
    gchar *missing = g_build_filename(g_dir, "does-not-exist.txt", NULL);
    CHECK(parse(DEV_CONN, missing, &c) != 0, "unreadable cfg rejected (DS)");
    msgapi_azure_config_clear(&c);
    CHECK(parse(DEV_CONN, "", &c) == 0, "empty cfg path means no cfg");
    msgapi_azure_config_clear(&c);

    /* module client: IoT Edge runtime hands the module its string in the environment */
    gchar *empty = write_cfg("empty.txt", "[message-broker]\n");
    g_setenv(MSGAPI_AZURE_ENV_EDGE_CONN, MOD_CONN ";GatewayHostName=edgehub", TRUE);
    CHECK(parse(NULL, empty, &c) == 0 && strcmp(c.module_id, "mod1") == 0 &&
              strcmp(c.gateway_host, "edgehub") == 0,
          "EdgeHubConnectionString used when neither arg nor cfg has a string");
    msgapi_azure_config_clear(&c);
    CHECK(parse(NULL, cfg, &c) == 0 && strcmp(c.device_id, "cfgdev") == 0,
          "cfg connection_str wins over EdgeHubConnectionString");
    msgapi_azure_config_clear(&c);
    g_unsetenv(MSGAPI_AZURE_ENV_EDGE_CONN);

    gchar *opts = write_cfg("opts.txt", "[message-broker]\n"
                                        "share-connection = 1\n"
                                        "cleanup-timeout = 20\n"
                                        "azure-port = 18883\n"
                                        "azure-tls = 0\n");
    CHECK(parse(DEV_CONN, opts, &c) == 0, "options cfg parses");
    CHECK(c.share_connection == 1, "share-connection = 1");
    CHECK(c.cleanup_timeout == 20, "cleanup-timeout = 20");
    CHECK(c.port == 18883 && c.tls == 0, "azure-port / azure-tls extension");
    msgapi_azure_config_clear(&c);

    gchar *badport = write_cfg("badport.txt", "[message-broker]\nazure-port = 0\n");
    CHECK(parse(DEV_CONN, badport, &c) != 0, "azure-port out of range rejected");
    msgapi_azure_config_clear(&c);
    gchar *badto = write_cfg("badto.txt", "[message-broker]\ncleanup-timeout = soon\n");
    CHECK(parse(DEV_CONN, badto, &c) == 0 && c.cleanup_timeout == 10,
          "unparsable cleanup-timeout falls back to 10 s (DS)");
    msgapi_azure_config_clear(&c);

    g_free(cfg);
    g_free(bad);
    g_free(longcfg);
    g_free(nogroup);
    g_free(missing);
    g_free(empty);
    g_free(opts);
    g_free(badport);
    g_free(badto);
}

static void test_custom_props(void)
{
    MsgapiAzureConfig c;
    gchar *p;

    p = write_cfg("p1.txt", "[message-broker]\ncustom_msg_properties = k1=v1;k2=v2;\n");
    CHECK(parse(DEV_CONN, p, &c) == 0 && c.nprops == 2, "two properties");
    CHECK(c.nprops == 2 && strcmp(c.prop_keys[0], "k1") == 0 && strcmp(c.prop_keys[1], "k2") == 0,
          "config order kept");
    CHECK(prop(&c, "k1") && strcmp(prop(&c, "k1"), "v1") == 0, "k1=v1");
    CHECK(prop(&c, "k2") && strcmp(prop(&c, "k2"), "v2") == 0, "k2=v2");
    msgapi_azure_config_clear(&c);
    g_free(p);

    p = write_cfg("p2.txt", "[message-broker]\ncustom_msg_properties = key=value\n");
    CHECK(parse(DEV_CONN, p, &c) == 0 && c.nprops == 1 && strcmp(prop(&c, "key"), "value") == 0,
          "trailing ';' optional");
    msgapi_azure_config_clear(&c);
    g_free(p);

    p = write_cfg("p3.txt", "[message-broker]\ncustom_msg_properties = k=v\n");
    CHECK(parse(DEV_CONN, p, &c) == 0 && c.nprops == 0,
          "shorter than 4 chars: properties ignored, connect still OK (DS)");
    msgapi_azure_config_clear(&c);
    g_free(p);

    GString *big = g_string_new("[message-broker]\ncustom_msg_properties = ");
    for (int i = 0; i < MSGAPI_AZURE_MAX_PROPS_LEN / 8 + 1; i++)
        g_string_append_printf(big, "k%03d=vv;", i);
    g_string_append_c(big, '\n');
    p = write_cfg("p4.txt", big->str);
    CHECK(parse(DEV_CONN, p, &c) == 0 && c.nprops == 0,
          ">= 512 bytes: properties ignored, connect still OK (DS)");
    msgapi_azure_config_clear(&c);
    g_free(p);
    g_string_free(big, TRUE);

    p = write_cfg("p5.txt", "[message-broker]\ncustom_msg_properties = a=1;broken;b=2;\n");
    CHECK(parse(DEV_CONN, p, &c) == 0 && c.nprops == 1 && strcmp(prop(&c, "a"), "1") == 0 &&
              prop(&c, "b") == NULL,
          "parsing stops at a token without '=', earlier pairs kept (DS)");
    msgapi_azure_config_clear(&c);
    g_free(p);

    p = write_cfg("p6.txt", "[message-broker]\ncustom_msg_properties = k=1;k=2;e=x=y;\n");
    CHECK(parse(DEV_CONN, p, &c) == 0 && c.nprops == 2, "duplicate key collapses");
    CHECK(prop(&c, "k") && strcmp(prop(&c, "k"), "2") == 0, "later duplicate wins (DS map)");
    CHECK(prop(&c, "e") && strcmp(prop(&c, "e"), "x=y") == 0, "value split at first '='");
    msgapi_azure_config_clear(&c);
    g_free(p);
}

/* ---------------------------------------------------------------- wire helpers */

static void test_sas_token(void)
{
    char *t = msgapi_azure_sas_token(HUB "/devices/dev1", KEY, NULL, 1700000000);
    CHECK(t && strcmp(t, "SharedAccessSignature sr=myhub.azure-devices.net%2Fdevices%2Fdev1"
                         "&sig=wosmA3uJK9T0mdB5CIYn%2BsAVA2ODflnucuvNO5S6mbM%3D"
                         "&se=1700000000") == 0,
          "device SAS token matches the Azure-docs reference computation");
    g_free(t);
    t = msgapi_azure_sas_token(HUB "/devices/dev1/modules/mod1", KEY, NULL, 1700000000);
    CHECK(t && strcmp(t, "SharedAccessSignature "
                         "sr=myhub.azure-devices.net%2Fdevices%2Fdev1%2Fmodules%2Fmod1"
                         "&sig=ZId0CjYzILqd7GGIpC99uIpjPK4fJTkYbrDAh8qYiy8%3D"
                         "&se=1700000000") == 0,
          "module SAS token matches reference");
    g_free(t);
    t = msgapi_azure_sas_token(HUB "/devices/dev1", KEY, "device", 1700000000);
    CHECK(t && g_str_has_suffix(t, "&se=1700000000&skn=device"), "policy name appended as skn");
    g_free(t);
    CHECK(msgapi_azure_sas_token(HUB "/devices/dev1", "k", NULL, 1) == NULL,
          "non-base64 key rejected");
    CHECK(msgapi_azure_sas_token(HUB "/devices/dev1", "", NULL, 1) == NULL, "empty key rejected");
    CHECK(msgapi_azure_sas_token(HUB "/devices/dev1", "not base64!", NULL, 1) == NULL,
          "invalid base64 alphabet rejected");
    CHECK(msgapi_azure_sas_token(HUB "/devices/dev1", "ab!d", NULL, 1) == NULL,
          "invalid base64 character in a whole quantum rejected");
    CHECK(msgapi_azure_sas_token(HUB "/devices/dev1", "A=BC", NULL, 1) == NULL,
          "'=' before the end is not padding");
}

/* Parse "k=v&k2=v2" (URL-encoded) into a hash table. */
static GHashTable *decode_bag(const char *bag)
{
    GHashTable *h = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    if (!bag || !bag[0])
        return h;
    gchar **pairs = g_strsplit(bag, "&", -1);
    for (gchar **p = pairs; *p; p++) {
        char *eq = strchr(*p, '=');
        if (!eq)
            continue;
        *eq = '\0';
        g_hash_table_replace(h, g_uri_unescape_string(*p, NULL),
                             g_uri_unescape_string(eq + 1, NULL));
    }
    g_strfreev(pairs);
    return h;
}

static int bag_is(GHashTable *h, const char *k, const char *v)
{
    const char *got = g_hash_table_lookup(h, k);
    return got && strcmp(got, v) == 0;
}

static void test_identity_strings(void)
{
    MsgapiAzureConfig c;
    char *s;

    CHECK(parse(DEV_CONN ";GatewayHostName=127.0.0.1", NULL, &c) == 0, "device parses");
    s = msgapi_azure_mqtt_username(&c);
    CHECK(s && strcmp(s, HUB "/dev1/?api-version=" MSGAPI_AZURE_API_VERSION) == 0,
          "device username names the hub, not the gateway");
    g_free(s);
    s = msgapi_azure_resource_uri(&c);
    CHECK(s && strcmp(s, HUB "/devices/dev1") == 0, "device resource uri");
    g_free(s);
    s = msgapi_azure_publish_topic(&c, "ignored");
    CHECK(s && strcmp(s, "devices/dev1/messages/events/") == 0,
          "device topic, no props, send topic ignored (DS device client)");
    g_free(s);
    msgapi_azure_config_clear(&c);

    gchar *p =
        write_cfg("bag.txt", "[message-broker]\ncustom_msg_properties = a b=c/d;amp=x&y=z;k=v;\n");
    CHECK(parse(MOD_CONN, p, &c) == 0 && c.nprops == 3, "module + props parse");
    s = msgapi_azure_mqtt_username(&c);
    CHECK(s && strcmp(s, HUB "/dev1/mod1/?api-version=" MSGAPI_AZURE_API_VERSION) == 0,
          "module username");
    g_free(s);
    s = msgapi_azure_resource_uri(&c);
    CHECK(s && strcmp(s, HUB "/devices/dev1/modules/mod1") == 0, "module resource uri");
    g_free(s);

    s = msgapi_azure_publish_topic(&c, "out1");
    const char *pre = "devices/dev1/modules/mod1/messages/events/";
    CHECK(s && g_str_has_prefix(s, pre), "module topic prefix");
    if (s && g_str_has_prefix(s, pre)) {
        const char *bag = s + strlen(pre);
        CHECK(!strchr(bag, ' ') && !strchr(bag, '/'), "property bag is URL-encoded");
        GHashTable *h = decode_bag(bag);
        CHECK(g_hash_table_size(h) == 4, "3 app props + $.on");
        CHECK(bag_is(h, "a b", "c/d"), "space/slash round-trip");
        CHECK(bag_is(h, "amp", "x&y=z"), "'&' and '=' in values round-trip");
        CHECK(bag_is(h, "k", "v"), "plain prop");
        CHECK(bag_is(h, "$.on", "out1"), "module send topic is the output name ($.on)");
        g_hash_table_destroy(h);
    }
    g_free(s);
    s = msgapi_azure_publish_topic(&c, "");
    CHECK(s && !strstr(s, "%24.on") && !strstr(s, "$.on"), "empty output name: no $.on");
    g_free(s);
    s = msgapi_azure_publish_topic(&c, NULL);
    CHECK(s && !strstr(s, "%24.on") && !strstr(s, "$.on"), "NULL output name: no $.on");
    g_free(s);
    msgapi_azure_config_clear(&c);
    g_free(p);
}

/* ---------------------------------------------------------------- signature */

static void test_signature(void)
{
    char out[128];
    gchar *share = write_cfg("share.txt", "[message-broker]\nshare-connection = 1\n");
    gchar *noshare = write_cfg("noshare.txt", "[message-broker]\n");
    gchar *share0 = write_cfg("share0.txt", "[message-broker]\nshare-connection = 0\n");
    gchar *nogroup = write_cfg("sig-nogroup.txt", "[other]\nshare-connection = 1\n");
    gchar *full = write_cfg("sig-full.txt", "[message-broker]\nshare-connection = 1\n"
                                            "connection_str = " DEV_CONN "\n");
    const char *expect_dev = "129d757e16e97b5d5d2228a6f095ed523606935bb04d9798ca924457117537e0";

    strcpy(out, "junk");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, NULL, out, sizeof out) ==
                  NVDS_MSGAPI_ERR &&
              out[0] == '\0',
          "NULL cfg: ERR, output cleared (DS fetch_config_value)");
    strcpy(out, "junk");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, nogroup, out, sizeof out) ==
                  NVDS_MSGAPI_ERR &&
              out[0] == '\0',
          "cfg without [message-broker]: ERR");
    strcpy(out, "junk");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, noshare, out, sizeof out) ==
                  NVDS_MSGAPI_OK &&
              out[0] == '\0',
          "share-connection absent: OK + empty signature");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, share0, out, sizeof out) ==
                  NVDS_MSGAPI_OK &&
              out[0] == '\0',
          "share-connection = 0: OK + empty signature");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, share, out, sizeof out) ==
                  NVDS_MSGAPI_OK &&
              strcmp(out, expect_dev) == 0,
          "signature = SHA-256 hex of the connection string (DS generate_sha256_hash)");
    CHECK(msgapi_azure_connection_signature((char *)"azure://" DEV_CONN, share, out, sizeof out) ==
                  NVDS_MSGAPI_OK &&
              strcmp(out, expect_dev) == 0,
          "azure:// prefix does not change the signature");
    CHECK(msgapi_azure_connection_signature(NULL, full, out, sizeof out) == NVDS_MSGAPI_OK &&
              strcmp(out, expect_dev) == 0,
          "cfg connection_str resolves to the same signature");
    CHECK(msgapi_azure_connection_signature((char *)MOD_CONN, share, out, sizeof out) ==
                  NVDS_MSGAPI_OK &&
              strlen(out) == 64 && strcmp(out, expect_dev) != 0,
          "different identity, different signature");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, share, out, 64) == NVDS_MSGAPI_ERR,
          "max_len 64 < 65: ERR");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, share, out, 65) == NVDS_MSGAPI_OK &&
              strcmp(out, expect_dev) == 0,
          "max_len 65 is enough");
    CHECK(msgapi_azure_connection_signature((char *)"HostName=h", share, out, sizeof out) ==
              NVDS_MSGAPI_ERR,
          "malformed connection string: ERR");
    CHECK(msgapi_azure_connection_signature(NULL, share, out, sizeof out) == NVDS_MSGAPI_ERR,
          "no connection string anywhere: ERR");
    CHECK(msgapi_azure_connection_signature((char *)DEV_CONN, share, NULL, 65) == NVDS_MSGAPI_ERR,
          "NULL output: ERR");

    /* the public dispatcher routes Azure strings to this adapter */
    CHECK(nvds_msgapi_connection_signature((char *)DEV_CONN, share, out, sizeof out) ==
                  NVDS_MSGAPI_OK &&
              strcmp(out, expect_dev) == 0,
          "nvds_msgapi_connection_signature dispatches Azure strings");
    CHECK(nvds_msgapi_connection_signature(NULL, full, out, sizeof out) == NVDS_MSGAPI_OK &&
              strcmp(out, expect_dev) == 0,
          "nvds_msgapi_connection_signature dispatches cfg-only Azure");

    g_free(share);
    g_free(noshare);
    g_free(share0);
    g_free(nogroup);
    g_free(full);
}

static void test_claims(void)
{
    gchar *az = write_cfg("claim-az.txt", "[message-broker]\nconnection_str = " DEV_CONN "\n");
    gchar *other = write_cfg("claim-other.txt", "[message-broker]\npartition-key = x\n");
    CHECK(msgapi_azure_claims("azure://whatever", NULL), "azure:// scheme claimed");
    CHECK(msgapi_azure_claims("azure:", NULL), "azure: scheme claimed");
    CHECK(msgapi_azure_claims(DEV_CONN, NULL), "Azure connection string claimed");
    CHECK(
        msgapi_azure_claims("HostName=hub.azure-devices.cn;DeviceId=d;SharedAccessKey=" KEY, NULL),
        "sovereign-cloud hub claimed (not only azure-devices.net)");
    CHECK(msgapi_azure_claims(NULL, az), "cfg-only Azure claimed");
    CHECK(msgapi_azure_claims("", az), "empty string + Azure cfg claimed");
    CHECK(!msgapi_azure_claims(NULL, NULL), "NULL: not Azure (mem loopback)");
    CHECK(!msgapi_azure_claims(NULL, other), "non-Azure cfg not claimed");
    CHECK(!msgapi_azure_claims("kafka://localhost:9092", NULL), "kafka not claimed");
    CHECK(!msgapi_azure_claims("file:/tmp/x", NULL), "file not claimed");
    CHECK(!msgapi_azure_claims("localhost;5672", az), "explicit non-Azure string not claimed");
    g_free(az);
    g_free(other);
}

/* ---------------------------------------------------------------- fake IoT Hub */

typedef struct Pub {
    char *topic;
    GBytes *payload;
    int qos;
    int pid;
} Pub;

#ifdef MAINSTREAM_HAVE_GIO
#include <gio/gio.h>

/* ----------------------------------------------- GLib boundary (linked with --wrap) */
/* g_fail_write_at = n fails the adapter's n-th stream write from now (a broken
 * connection); the clock offsets move the adapter's notion of time forward. */
static int g_fail_write_at;
static gint64 g_mono_offset_us;
static gint64 g_real_offset_us;

gboolean __real_g_output_stream_write_all(GOutputStream *stream, const void *buffer, gsize count,
                                          gsize *bytes_written, GCancellable *cancellable,
                                          GError **error);
gboolean __wrap_g_output_stream_write_all(GOutputStream *stream, const void *buffer, gsize count,
                                          gsize *bytes_written, GCancellable *cancellable,
                                          GError **error);
gboolean __wrap_g_output_stream_write_all(GOutputStream *stream, const void *buffer, gsize count,
                                          gsize *bytes_written, GCancellable *cancellable,
                                          GError **error)
{
    if (g_fail_write_at > 0 && --g_fail_write_at == 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BROKEN_PIPE, "broken pipe");
        return FALSE;
    }
    return __real_g_output_stream_write_all(stream, buffer, count, bytes_written, cancellable,
                                            error);
}

gint64 __real_g_get_monotonic_time(void);
gint64 __wrap_g_get_monotonic_time(void);
gint64 __wrap_g_get_monotonic_time(void)
{
    return __real_g_get_monotonic_time() + g_mono_offset_us;
}

gint64 __real_g_get_real_time(void);
gint64 __wrap_g_get_real_time(void);
gint64 __wrap_g_get_real_time(void)
{
    return __real_g_get_real_time() + g_real_offset_us;
}
#endif

typedef struct FakeHub {
    int lfd;
    int port;
    GThread *thr;
    GMutex mu;
    volatile int stop;
    /* behaviour */
    int connack_rc;
    int puback;             /* 0: never PUBACK */
    int drop_on_pub;        /* close the connection on the next PUBLISH (once) */
    int drop_after_connack; /* close right after the next CONNACK (once) */
    int c2d_after_connack;  /* send a QoS 1 cloud-to-device PUBLISH after CONNACK (once) */
    int bad_after_connack;  /* send a packet with a 5-byte remaining length (once) */
    int bad_on_pub;         /* answer the next PUBLISH with a malformed packet (once) */
    int client_puback_pid;  /* packet id of the last PUBACK the client sent */
    int rst_after_connack;  /* reset (RST) the connection after CONNACK (once) */
    /* observed */
    int connects;
    int proto_level;
    int connect_flags;
    int keepalive;
    char *proto;
    char *client_id;
    char *username;
    char *password;
    GPtrArray *pubs;
    int disconnects;
} FakeHub;

static int read_full(int fd, uint8_t *b, size_t n, int timeout_ms)
{
    size_t got = 0;
    while (got < n) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, timeout_ms) <= 0)
            return -1;
        ssize_t r = recv(fd, b + got, n - got, 0);
        if (r <= 0)
            return -1;
        got += (size_t)r;
    }
    return 0;
}

/* One MQTT control packet: type byte + body (g_free). -1 on EOF/timeout. */
static int read_packet(int fd, uint8_t *type, uint8_t **body, size_t *len, int timeout_ms)
{
    uint8_t h;
    if (read_full(fd, &h, 1, timeout_ms))
        return -1;
    size_t rem = 0, mul = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t d;
        if (read_full(fd, &d, 1, timeout_ms))
            return -1;
        rem += (d & 0x7f) * mul;
        mul *= 128;
        if (!(d & 0x80))
            break;
    }
    *body = g_malloc(rem ? rem : 1);
    if (rem && read_full(fd, *body, rem, timeout_ms)) {
        g_free(*body);
        return -1;
    }
    *type = h;
    *len = rem;
    return 0;
}

static char *mqtt_str(const uint8_t *b, size_t len, size_t *off)
{
    if (*off + 2 > len)
        return NULL;
    size_t n = ((size_t)b[*off] << 8) | b[*off + 1];
    if (*off + 2 + n > len)
        return NULL;
    char *s = g_strndup((const char *)b + *off + 2, n);
    *off += 2 + n;
    return s;
}

static void hub_serve(FakeHub *f, int fd)
{
    uint8_t type;
    uint8_t *b = NULL;
    size_t len;
    if (read_packet(fd, &type, &b, &len, 3000))
        return;
    if (type != 0x10) { /* CONNECT (fixed-header flags 0), not e.g. a TLS ClientHello */
        g_free(b);
        return;
    }
    size_t off = 0;
    g_mutex_lock(&f->mu);
    f->connects++;
    g_free(f->proto);
    f->proto = mqtt_str(b, len, &off);
    if (off + 4 <= len) {
        f->proto_level = b[off];
        f->connect_flags = b[off + 1];
        f->keepalive = (b[off + 2] << 8) | b[off + 3];
        off += 4;
        g_free(f->client_id);
        f->client_id = mqtt_str(b, len, &off);
        g_free(f->username);
        f->username = (f->connect_flags & 0x80) ? mqtt_str(b, len, &off) : NULL;
        g_free(f->password);
        f->password = (f->connect_flags & 0x40) ? mqtt_str(b, len, &off) : NULL;
    }
    int rc = f->connack_rc;
    g_mutex_unlock(&f->mu);
    g_free(b);

    uint8_t ack[4] = {0x20, 0x02, 0x00, (uint8_t)rc};
    if (send(fd, ack, 4, MSG_NOSIGNAL) != 4 || rc != 0)
        return;
    g_mutex_lock(&f->mu);
    int drop_now = f->drop_after_connack;
    f->drop_after_connack = 0;
    g_mutex_unlock(&f->mu);
    if (drop_now)
        return;
    g_mutex_lock(&f->mu);
    int c2d = f->c2d_after_connack, bad = f->bad_after_connack, rst = f->rst_after_connack;
    f->c2d_after_connack = f->bad_after_connack = f->rst_after_connack = 0;
    g_mutex_unlock(&f->mu);
    if (rst) {
        struct linger lg = {1, 0};
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        return; /* close() now sends RST */
    }
    if (c2d) {
        /* QoS 1 PUBLISH, 300-byte payload (2-byte remaining length), in two writes. */
        const char *t = "devices/dev1/messages/devicebound/%24.mid=1";
        size_t tl = strlen(t), rem = 2 + tl + 2 + 300;
        GByteArray *pk = g_byte_array_new();
        uint8_t h0[3] = {0x32, (uint8_t)(0x80 | (rem & 0x7f)), (uint8_t)(rem >> 7)};
        g_byte_array_append(pk, h0, 3);
        uint8_t l[2] = {(uint8_t)(tl >> 8), (uint8_t)tl};
        g_byte_array_append(pk, l, 2);
        g_byte_array_append(pk, (const uint8_t *)t, (guint)tl);
        uint8_t pid[2] = {0x12, 0x34};
        g_byte_array_append(pk, pid, 2);
        for (int i = 0; i < 300; i++)
            g_byte_array_append(pk, (const uint8_t *)"c", 1);
        send(fd, pk->data, 2, MSG_NOSIGNAL); /* inside the remaining length */
        g_usleep(50000);
        send(fd, pk->data + 2, 6, MSG_NOSIGNAL); /* inside the body */
        g_usleep(50000);
        send(fd, pk->data + 8, pk->len - 8, MSG_NOSIGNAL);
        g_byte_array_free(pk, TRUE);
    }
    if (bad) {
        uint8_t junk[6] = {0x30, 0xff, 0xff, 0xff, 0xff, 0x7f};
        send(fd, junk, sizeof junk, MSG_NOSIGNAL);
    }

    while (!f->stop) {
        if (read_packet(fd, &type, &b, &len, 100)) {
            struct pollfd p = {.fd = fd, .events = POLLIN};
            if (poll(&p, 1, 0) > 0) {
                char c;
                if (recv(fd, &c, 1, MSG_PEEK) <= 0)
                    return; /* peer closed */
            }
            continue;
        }
        int kind = type >> 4;
        if (kind == 3) { /* PUBLISH */
            int qos = (type >> 1) & 3;
            off = 0;
            char *topic = mqtt_str(b, len, &off);
            int pid = 0;
            if (qos > 0 && off + 2 <= len) {
                pid = (b[off] << 8) | b[off + 1];
                off += 2;
            }
            Pub *pb = g_new0(Pub, 1);
            pb->topic = topic;
            pb->qos = qos;
            pb->pid = pid;
            pb->payload = g_bytes_new(b + off, len - off);
            g_mutex_lock(&f->mu);
            g_ptr_array_add(f->pubs, pb);
            int drop = f->drop_on_pub;
            f->drop_on_pub = 0;
            int junk_now = f->bad_on_pub;
            f->bad_on_pub = 0;
            int ack_it = f->puback;
            g_mutex_unlock(&f->mu);
            g_free(b);
            if (drop)
                return;
            if (junk_now) {
                uint8_t junk[6] = {0x40, 0x80, 0x80, 0x80, 0x80, 0x01};
                send(fd, junk, sizeof junk, MSG_NOSIGNAL);
                continue;
            }
            if (qos == 1 && ack_it) {
                uint8_t pa[4] = {0x40, 0x02, (uint8_t)(pid >> 8), (uint8_t)pid};
                send(fd, pa, 4, MSG_NOSIGNAL);
            }
            continue;
        }
        if (kind == 4 && len >= 2) { /* PUBACK from the client */
            g_mutex_lock(&f->mu);
            f->client_puback_pid = (b[0] << 8) | b[1];
            g_mutex_unlock(&f->mu);
        }
        g_free(b);
        if (kind == 12) { /* PINGREQ */
            uint8_t pr[2] = {0xd0, 0x00};
            send(fd, pr, 2, MSG_NOSIGNAL);
        }
        else if (kind == 14) { /* DISCONNECT */
            g_mutex_lock(&f->mu);
            f->disconnects++;
            g_mutex_unlock(&f->mu);
            return;
        }
    }
}

static gpointer hub_main(gpointer data)
{
    FakeHub *f = data;
    while (!f->stop) {
        struct pollfd p = {.fd = f->lfd, .events = POLLIN};
        if (poll(&p, 1, 50) <= 0)
            continue;
        int fd = accept(f->lfd, NULL, NULL);
        if (fd < 0)
            continue;
        hub_serve(f, fd);
        close(fd);
    }
    return NULL;
}

static FakeHub *hub_start(int connack_rc)
{
    FakeHub *f = g_new0(FakeHub, 1);
    g_mutex_init(&f->mu);
    f->connack_rc = connack_rc;
    f->puback = 1;
    f->pubs = g_ptr_array_new();
    f->lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t al = sizeof a;
    if (f->lfd < 0 || bind(f->lfd, (struct sockaddr *)&a, sizeof a) || listen(f->lfd, 4) ||
        getsockname(f->lfd, (struct sockaddr *)&a, &al)) {
        fprintf(stderr, "FAIL fake hub listen\n");
        g_fail++;
        return f;
    }
    f->port = ntohs(a.sin_port);
    f->thr = g_thread_new("fakehub", hub_main, f);
    return f;
}

static void hub_stop(FakeHub *f)
{
    f->stop = 1;
    if (f->thr)
        g_thread_join(f->thr);
    close(f->lfd);
    for (guint i = 0; i < f->pubs->len; i++) {
        Pub *p = g_ptr_array_index(f->pubs, i);
        g_free(p->topic);
        g_bytes_unref(p->payload);
        g_free(p);
    }
    g_ptr_array_free(f->pubs, TRUE);
    g_free(f->proto);
    g_free(f->client_id);
    g_free(f->username);
    g_free(f->password);
    g_mutex_clear(&f->mu);
    g_free(f);
}

static int hub_npubs(FakeHub *f)
{
    g_mutex_lock(&f->mu);
    int n = (int)f->pubs->len;
    g_mutex_unlock(&f->mu);
    return n;
}

static int hub_wait(FakeHub *f, int *field, int want, int ms)
{
    for (int i = 0; i < ms / 5; i++) {
        g_mutex_lock(&f->mu);
        int v = *field;
        g_mutex_unlock(&f->mu);
        if (v >= want)
            return 1;
        g_usleep(5000);
    }
    return 0;
}

static gchar *hub_cfg(FakeHub *f, const char *name, const char *extra)
{
    gchar *body = g_strdup_printf("[message-broker]\nazure-tls = 0\nazure-port = %d\n%s", f->port,
                                  extra ? extra : "");
    gchar *path = write_cfg(name, body);
    g_free(body);
    return path;
}

/* ---------------------------------------------------------------- transport tests */

static int g_conn_events[8];
static NvDsMsgApiHandle g_conn_last_handle;
static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    if ((int)e >= 0 && (int)e < 8)
        g_conn_events[e]++;
    g_conn_last_handle = h;
}
static void reset_conn_events(void)
{
    memset(g_conn_events, 0, sizeof g_conn_events);
    g_conn_last_handle = NULL;
}

typedef struct SendCb {
    int calls;
    NvDsMsgApiErrorType status;
} SendCb;
static void on_sent(void *user, NvDsMsgApiErrorType st)
{
    SendCb *s = user;
    s->calls++;
    s->status = st;
}

static void pump(NvDsMsgApiHandle h, SendCb *s, int want_calls, int ms)
{
    for (int i = 0; i < ms / 10 && s->calls < want_calls; i++) {
        nvds_msgapi_do_work(h);
        g_usleep(10000);
    }
}

static void test_device_roundtrip(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "rt.txt", "custom_msg_properties = a b=c/d;amp=x&y=z;\n");
    reset_conn_events();
    gint64 t0 = g_get_real_time() / G_USEC_PER_SEC;
    NvDsMsgApiHandle h = nvds_msgapi_connect(
        (char *)"HostName=" HUB ";DeviceId=dev1;SharedAccessKey=" KEY ";GatewayHostName=127.0.0.1",
        on_connect, cfg);
    CHECK(h != NULL, "connect to fake hub");
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_SUCCESS] == 1 && g_conn_last_handle == h,
          "connect_cb SUCCESS with the handle before connect returns (DS AUTHENTICATED)");
    if (!h) {
        hub_stop(f);
        g_free(cfg);
        return;
    }

    g_mutex_lock(&f->mu);
    CHECK(f->connects == 1, "one MQTT CONNECT");
    CHECK(f->proto && strcmp(f->proto, "MQTT") == 0 && f->proto_level == 4, "MQTT 3.1.1");
    CHECK((f->connect_flags & 0xc0) == 0xc0, "username + password flags");
    CHECK(f->keepalive > 0, "keep-alive set");
    CHECK(f->client_id && strcmp(f->client_id, "dev1") == 0, "client id = DeviceId");
    CHECK(f->username && strcmp(f->username, HUB "/dev1/?api-version=2021-04-12") == 0,
          "username = <hub>/<device>/?api-version (hub, not gateway)");
    CHECK(f->password && g_str_has_prefix(f->password, "SharedAccessSignature "
                                                       "sr=myhub.azure-devices.net%2Fdevices%2Fdev1"
                                                       "&sig="),
          "password is a SAS token for the device resource");
    const char *se = f->password ? strstr(f->password, "&se=") : NULL;
    gint64 exp = se ? g_ascii_strtoll(se + 4, NULL, 10) : 0;
    CHECK(exp >= t0 + MSGAPI_AZURE_SAS_TTL - 5 && exp <= t0 + MSGAPI_AZURE_SAS_TTL + 5,
          "SAS expiry = now + TTL");
    char *want = msgapi_azure_sas_token(HUB "/devices/dev1", KEY, NULL, exp);
    CHECK(want && f->password && strcmp(want, f->password) == 0, "SAS signature valid");
    g_free(want);
    g_mutex_unlock(&f->mu);

    /* sync send: binary payload, blocks until PUBACK */
    const uint8_t payload[] = {'{', '"', 'a', '"', ':', '1', '}', 0, 0xff};
    CHECK(nvds_msgapi_send(h, (char *)"any-topic", payload, sizeof payload) == NVDS_MSGAPI_OK,
          "sync send OK after PUBACK");
    CHECK(hub_npubs(f) == 1, "hub received exactly one PUBLISH");
    if (hub_npubs(f) >= 1) {
        Pub *p = g_ptr_array_index(f->pubs, 0);
        CHECK(p->qos == 1, "QoS 1 (at-least-once, PUBACK = send confirmation)");
        const char *pre = "devices/dev1/messages/events/";
        CHECK(g_str_has_prefix(p->topic, pre), "D2C events topic for the device");
        GHashTable *bag = decode_bag(p->topic + strlen(pre));
        CHECK(g_hash_table_size(bag) == 2 && bag_is(bag, "a b", "c/d") &&
                  bag_is(bag, "amp", "x&y=z"),
              "custom_msg_properties on the wire (URL-encoded property bag)");
        CHECK(!g_hash_table_lookup(bag, "$.on"), "device client: send topic not used");
        g_hash_table_destroy(bag);
        gsize n;
        const void *d = g_bytes_get_data(p->payload, &n);
        CHECK(n == sizeof payload && memcmp(d, payload, n) == 0, "payload bytes exact");
    }

    /* async send: completion only via do_work, exactly once */
    SendCb s = {0, NVDS_MSGAPI_ERR};
    CHECK(nvds_msgapi_send_async(h, (char *)"t", (const uint8_t *)"hello", 5, on_sent, &s) ==
              NVDS_MSGAPI_OK,
          "send_async accepted");
    CHECK(s.calls == 0, "send_async does not complete inline (plugin holds its lock)");
    pump(h, &s, 1, 3000);
    CHECK(s.calls == 1 && s.status == NVDS_MSGAPI_OK, "async completion OK via do_work");
    pump(h, &s, 2, 100);
    CHECK(s.calls == 1, "completion delivered exactly once");
    CHECK(hub_npubs(f) == 2, "async message reached the hub");

    char *topics[] = {(char *)"devicebound"};
    CHECK(nvds_msgapi_subscribe(h, topics, 1, NULL, NULL) == NVDS_MSGAPI_ERR,
          "subscribe unsupported (DS Azure adaptors have none)");

    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect OK");
    CHECK(hub_wait(f, &f->disconnects, 1, 2000), "MQTT DISCONNECT sent");
    hub_stop(f);
    g_free(cfg);
}

static void test_module_output(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "mod.txt", "custom_msg_properties = k=v;\n");
    NvDsMsgApiHandle h =
        nvds_msgapi_connect((char *)"azure://" MOD_CONN ";GatewayHostName=127.0.0.1", NULL, cfg);
    CHECK(h != NULL, "module connect (NULL connect_cb tolerated)");
    if (h) {
        g_mutex_lock(&f->mu);
        CHECK(f->client_id && strcmp(f->client_id, "dev1/mod1") == 0,
              "module client id <device>/<module>");
        CHECK(f->username && strcmp(f->username, HUB "/dev1/mod1/?api-version=2021-04-12") == 0,
              "module username");
        CHECK(f->password && strstr(f->password, "sr=myhub.azure-devices.net%2Fdevices%2Fdev1%2F"
                                                 "modules%2Fmod1&"),
              "module SAS resource");
        g_mutex_unlock(&f->mu);
        CHECK(nvds_msgapi_send(h, (char *)"out1", (const uint8_t *)"m", 1) == NVDS_MSGAPI_OK,
              "module send OK");
        if (hub_npubs(f) >= 1) {
            Pub *p = g_ptr_array_index(f->pubs, 0);
            const char *pre = "devices/dev1/modules/mod1/messages/events/";
            CHECK(g_str_has_prefix(p->topic, pre), "module events topic");
            GHashTable *bag = decode_bag(p->topic + strlen(pre));
            CHECK(bag_is(bag, "$.on", "out1") && bag_is(bag, "k", "v"),
                  "send topic = output name ($.on), custom props kept (DS module client)");
            g_hash_table_destroy(bag);
        }
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

static void test_cfg_only_connect(void)
{
    FakeHub *f = hub_start(0);
    gchar *extra = g_strdup_printf("connection_str = HostName=127.0.0.1;DeviceId=cfgdev;"
                                   "SharedAccessKey=" KEY "\n");
    gchar *cfg = hub_cfg(f, "cfgonly.txt", extra);
    NvDsMsgApiHandle h = nvds_msgapi_connect(NULL, NULL, cfg);
    CHECK(h != NULL, "NULL connect string + Azure cfg connects through the dispatcher");
    if (h) {
        g_mutex_lock(&f->mu);
        CHECK(f->client_id && strcmp(f->client_id, "cfgdev") == 0, "cfg identity used");
        g_mutex_unlock(&f->mu);
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
    g_free(extra);
}

static void test_auth_refused(void)
{
    FakeHub *f = hub_start(5); /* CONNACK 5: not authorized */
    gchar *cfg = hub_cfg(f, "refused.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h == NULL, "refused CONNECT -> NULL handle (never fake success)");
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1 &&
              g_conn_events[NVDS_MSGAPI_EVT_SUCCESS] == 0,
          "connect_cb DISCONNECT on auth failure (DS connection_status_callback)");
    if (h)
        nvds_msgapi_disconnect(h);
    hub_stop(f);
    g_free(cfg);

    /* nothing listening */
    FakeHub *g = hub_start(0);
    gchar *cfg2 = hub_cfg(g, "closed.txt", NULL);
    hub_stop(g); /* port now closed */
    reset_conn_events();
    gint64 t0 = g_get_monotonic_time();
    h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg2);
    CHECK(h == NULL, "no endpoint -> NULL");
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1, "connect_cb DISCONNECT on no endpoint");
    CHECK(g_get_monotonic_time() - t0 < (MSGAPI_AZURE_CONNECT_TIMEOUT_MS + 2000) * 1000,
          "connect gives up within the DS connect window");
    g_free(cfg2);

    /* config errors: NULL, no callback (DS returns before creating the client) */
    reset_conn_events();
    CHECK(nvds_msgapi_connect((char *)"azure://HostName=h;DeviceId=d", on_connect, NULL) == NULL,
          "malformed string -> NULL");
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 0 &&
              g_conn_events[NVDS_MSGAPI_EVT_SERVICE_DOWN] == 0 &&
              g_conn_events[NVDS_MSGAPI_EVT_SUCCESS] == 0,
          "config error: connect_cb not called");
    CHECK(nvds_msgapi_connect((char *)"HostName=" HUB ";DeviceId=d;SharedAccessKey=not-base64!",
                              NULL, NULL) == NULL,
          "bad SharedAccessKey -> NULL");
}

static void test_drop_and_reconnect(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "drop.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "connect before drop");
    if (!h) {
        hub_stop(f);
        g_free(cfg);
        return;
    }
    g_mutex_lock(&f->mu);
    f->drop_on_pub = 1;
    g_mutex_unlock(&f->mu);
    gint64 t0 = g_get_monotonic_time();
    CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"x", 1) == NVDS_MSGAPI_ERR,
          "hub closes before PUBACK -> sync send ERR");
    CHECK(g_get_monotonic_time() - t0 < 3 * G_USEC_PER_SEC,
          "connection loss detected without waiting out the send timeout");
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1 && g_conn_last_handle == h,
          "connect_cb DISCONNECT(handle) on connection loss");
    CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"y", 1) == NVDS_MSGAPI_OK,
          "next send reconnects and succeeds");
    g_mutex_lock(&f->mu);
    CHECK(f->connects == 2, "second MQTT CONNECT");
    g_mutex_unlock(&f->mu);
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_SUCCESS] == 2, "connect_cb SUCCESS again on reconnect");
    nvds_msgapi_disconnect(h);
    hub_stop(f);
    g_free(cfg);
}

static void test_idle_close(void)
{
    FakeHub *f = hub_start(0);
    f->drop_after_connack = 1; /* hub closes the idle session (keep-alive / SAS expiry) */
    gchar *cfg = hub_cfg(f, "idle.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "connect before idle close");
    if (h) {
        g_usleep(100000);
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"after-idle", 10) == NVDS_MSGAPI_OK,
              "send after a hub-side close reconnects first, message not lost");
        CHECK(hub_npubs(f) == 1, "message delivered on the new session");
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1 &&
                  g_conn_events[NVDS_MSGAPI_EVT_SUCCESS] == 2,
              "DISCONNECT then SUCCESS reported through connect_cb");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

static void test_disconnect_pending(void)
{
    FakeHub *f = hub_start(0);
    f->puback = 0;
    gchar *cfg = hub_cfg(f, "pending.txt", "cleanup-timeout = 1\n");
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, NULL, cfg);
    CHECK(h != NULL, "connect (no-ack hub)");
    if (h) {
        SendCb s = {0, NVDS_MSGAPI_OK};
        CHECK(nvds_msgapi_send_async(h, NULL, (const uint8_t *)"z", 1, on_sent, &s) ==
                  NVDS_MSGAPI_OK,
              "send_async accepted without ack");
        pump(h, &s, 1, 200);
        CHECK(s.calls == 0, "no completion without PUBACK");
        gint64 t0 = g_get_monotonic_time();
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect OK with pending send");
        gint64 dt = g_get_monotonic_time() - t0;
        CHECK(dt >= 900000 && dt < 4 * G_USEC_PER_SEC, "disconnect waits cleanup-timeout (1 s)");
        CHECK(s.calls == 1 && s.status == NVDS_MSGAPI_ERR,
              "unconfirmed send completes once with ERR (never fake success)");
    }
    hub_stop(f);
    g_free(cfg);

    SendCb nul = {0, NVDS_MSGAPI_OK};
    CHECK(nvds_msgapi_send_async(NULL, NULL, (const uint8_t *)"z", 1, on_sent, &nul) ==
              NVDS_MSGAPI_ERR,
          "NULL handle: ERR");
}

static void test_null_payload(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "nullp.txt", NULL);
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, NULL, cfg);
    CHECK(h != NULL, "connect");
    if (h) {
        CHECK(nvds_msgapi_send(h, NULL, NULL, 3) == NVDS_MSGAPI_ERR, "NULL payload: ERR");
        CHECK(hub_npubs(f) == 0, "nothing published for NULL payload");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* MQTT 3.1.1 section 4.3.2: a QoS 1 PUBLISH from the hub (cloud-to-device) is
 * acknowledged with a PUBACK carrying its packet id, even without a subscription. */
static void test_c2d_puback(void)
{
    FakeHub *f = hub_start(0);
    f->c2d_after_connack = 1;
    gchar *cfg = hub_cfg(f, "c2d.txt", NULL);
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, NULL, cfg);
    CHECK(h != NULL, "c2d: connect");
    if (h) {
        for (int i = 0; i < 200; i++) {
            nvds_msgapi_do_work(h);
            g_mutex_lock(&f->mu);
            int pid = f->client_puback_pid;
            g_mutex_unlock(&f->mu);
            if (pid)
                break;
            g_usleep(10000);
        }
        g_mutex_lock(&f->mu);
        CHECK(f->client_puback_pid == 0x1234, "c2d: PUBACK with the PUBLISH packet id");
        g_mutex_unlock(&f->mu);
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"after", 5) == NVDS_MSGAPI_OK,
              "c2d: the session stays usable");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* MQTT 3.1.1 section 2.2.3: a remaining length longer than 4 bytes is malformed; the
 * client treats it as a lost connection (DS: DISCONNECT) and reconnects on the next send. */
static void test_malformed_from_hub(void)
{
    FakeHub *f = hub_start(0);
    f->bad_after_connack = 1;
    gchar *cfg = hub_cfg(f, "bad.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "malformed: connect");
    if (h) {
        for (int i = 0; i < 200 && g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 0; i++) {
            nvds_msgapi_do_work(h);
            g_usleep(10000);
        }
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1,
              "malformed: DISCONNECT reported from do_work");
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "malformed: disconnect after the loss");
    }

    /* Malformed answer while a sync send waits for its PUBACK. */
    reset_conn_events();
    h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "malformed ack: connect");
    if (h) {
        g_mutex_lock(&f->mu);
        f->bad_on_pub = 1;
        g_mutex_unlock(&f->mu);
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"x", 1) == NVDS_MSGAPI_ERR,
              "malformed ack: sync send ERR");
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1, "malformed ack: DISCONNECT");

        /* The hub now refuses the reconnect: sends fail, nothing is faked. */
        g_mutex_lock(&f->mu);
        f->connack_rc = 5;
        g_mutex_unlock(&f->mu);
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"y", 1) == NVDS_MSGAPI_ERR,
              "refused reconnect: sync send ERR");
        SendCb s = {0, NVDS_MSGAPI_OK};
        CHECK(nvds_msgapi_send_async(h, NULL, (const uint8_t *)"z", 1, on_sent, &s) ==
                      NVDS_MSGAPI_ERR &&
                  s.calls == 0,
              "refused reconnect: send_async ERR without a callback");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* DS: a send without confirmation within the send timeout is discarded with ERR. */
static void test_send_timeout(void)
{
    FakeHub *f = hub_start(0);
    f->puback = 0;
    gchar *cfg = hub_cfg(f, "timeout.txt", "cleanup-timeout = 0\n");
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, NULL, cfg);
    CHECK(h != NULL, "timeout: connect");
    if (h) {
        gint64 t0 = g_get_monotonic_time();
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"x", 1) == NVDS_MSGAPI_ERR,
              "timeout: unacknowledged sync send ERR");
        gint64 ms = (g_get_monotonic_time() - t0) / 1000;
        CHECK(ms >= MSGAPI_AZURE_SEND_TIMEOUT_MS - 100 && ms < MSGAPI_AZURE_SEND_TIMEOUT_MS + 2000,
              "timeout: after the send timeout");
        /* A NULL send_async callback is allowed. */
        CHECK(nvds_msgapi_send_async(h, NULL, (const uint8_t *)"n", 1, NULL, NULL) ==
                  NVDS_MSGAPI_OK,
              "send_async with a NULL callback");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* A connection reset by the hub is a lost connection (DS: DISCONNECT). */
static void test_reset_by_hub(void)
{
    FakeHub *f = hub_start(0);
    f->rst_after_connack = 1;
    gchar *cfg = hub_cfg(f, "rst.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "reset: connect");
    if (h) {
        for (int i = 0; i < 200 && g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 0; i++) {
            nvds_msgapi_do_work(h);
            g_usleep(10000);
        }
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1, "reset: DISCONNECT reported");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* A self-signed CA (certificate only; key discarded), valid PEM for a TLS trust store. */
static const char k_edge_ca[] = "-----BEGIN CERTIFICATE-----\n"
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

/* IoT Edge (DS module client): with azure-tls on, EdgeModuleCACertificateFile is the
 * trust root for the gateway. The client only ever speaks TLS: a plain-MQTT endpoint
 * never sees a CONNECT and connect fails with DISCONNECT. */
static void test_edge_ca_tls(void)
{
    FakeHub *f = hub_start(0);
    gchar *ca = write_cfg("edge-ca.pem", k_edge_ca);
    gchar *extra = g_strdup_printf("azure-tls = 1\n");
    gchar *cfg = hub_cfg(f, "edge.txt", extra);
    g_setenv(MSGAPI_AZURE_ENV_EDGE_CA, ca, TRUE);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h == NULL, "edge CA: TLS to a plain endpoint fails");
    CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1, "edge CA: DISCONNECT reported");
    g_mutex_lock(&f->mu);
    CHECK(f->connects == 0, "edge CA: no plain-text MQTT CONNECT reached the endpoint");
    g_mutex_unlock(&f->mu);
    if (h)
        nvds_msgapi_disconnect(h);
    g_unsetenv(MSGAPI_AZURE_ENV_EDGE_CA);
    hub_stop(f);
    g_free(cfg);
    g_free(extra);
    g_free(ca);
}

static void test_transport_args(void)
{
    CHECK(msgapi_azure_send_async(NULL, NULL, (const uint8_t *)"x", 1, NULL, NULL) ==
              NVDS_MSGAPI_ERR,
          "send_async NULL handle: ERR");
    msgapi_azure_do_work(NULL);
    CHECK(msgapi_azure_disconnect(NULL) == NVDS_MSGAPI_ERR, "disconnect(NULL): ERR");
}

static void test_cfg_edge_values(void)
{
    MsgapiAzureConfig c;
    gchar *p = write_cfg("tls2.txt", "[message-broker]\nazure-tls = 2\n");
    CHECK(msgapi_azure_parse_config((char *)LOCAL_CONN, p, &c) != 0,
          "azure-tls other than 0 / 1 is an error");
    msgapi_azure_config_clear(&c);
    g_free(p);
    CHECK(msgapi_azure_parse_config((char *)LOCAL_CONN, NULL, NULL) != 0, "NULL output: error");
    msgapi_azure_config_clear(NULL);
}

#ifdef MAINSTREAM_HAVE_GIO
/* A broken connection while writing: the CONNECT (connect fails with DISCONNECT, as for any
 * connect failure), a PUBLISH (the send fails, DISCONNECT, the next send reconnects) and the
 * PUBACK for a cloud-to-device message (DISCONNECT from do_work). nvds_msgapi.h: a failed
 * send is NVDS_MSGAPI_ERR; connect_cb reports the connection state. */
static void test_write_failures(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "wfail.txt", NULL);
    reset_conn_events();
    g_fail_write_at = 1;
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    g_fail_write_at = 0;
    CHECK(h == NULL && g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1,
          "CONNECT cannot be written: connect fails with DISCONNECT");
    if (h)
        nvds_msgapi_disconnect(h);

    reset_conn_events();
    h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "connect");
    if (h) {
        g_fail_write_at = 1;
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"w", 1) == NVDS_MSGAPI_ERR,
              "PUBLISH cannot be written: send fails");
        g_fail_write_at = 0;
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1, "... and DISCONNECT is reported");
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"w", 1) == NVDS_MSGAPI_OK,
              "the next send reconnects");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);

    f = hub_start(0);
    g_free(cfg);
    cfg = hub_cfg(f, "wfail2.txt", NULL);
    f->c2d_after_connack = 1;
    reset_conn_events();
    h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "c2d connect");
    if (h) {
        g_fail_write_at = 1;
        for (int i = 0; i < 200 && !g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT]; i++) {
            nvds_msgapi_do_work(h);
            g_usleep(10000);
        }
        g_fail_write_at = 0;
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1,
              "PUBACK cannot be written: DISCONNECT from do_work");
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* MQTT 3.1.1 section 3.1.2.10: the client sends PINGREQ when it was idle for the keep-alive
 * period. A PINGREQ that cannot be written is a lost connection, from do_work and before a
 * send (which then fails; the one after reconnects). */
static void test_keepalive_failure(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "ka.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "keep-alive: connect");
    if (h) {
        g_mono_offset_us += 241 * G_USEC_PER_SEC;
        g_fail_write_at = 1;
        nvds_msgapi_do_work(h);
        g_fail_write_at = 0;
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 1,
              "keep-alive: PINGREQ cannot be written -> DISCONNECT");
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"k", 1) == NVDS_MSGAPI_OK,
              "keep-alive: send reconnects");
        g_mono_offset_us += 241 * G_USEC_PER_SEC;
        g_fail_write_at = 1;
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"k", 1) == NVDS_MSGAPI_ERR,
              "keep-alive: a send whose PINGREQ cannot be written fails");
        g_fail_write_at = 0;
        CHECK(g_conn_events[NVDS_MSGAPI_EVT_DISCONNECT] == 2, "keep-alive: DISCONNECT again");
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"k", 1) == NVDS_MSGAPI_OK,
              "keep-alive: and the next send reconnects");
        nvds_msgapi_disconnect(h);
    }
    g_mono_offset_us = 0;
    hub_stop(f);
    g_free(cfg);
}

/* The SAS token lives MSGAPI_AZURE_SAS_TTL seconds. A send close to its expiry first
 * replaces the session (DISCONNECT, then CONNECT with a fresh token) and is delivered. */
static void test_token_refresh(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "sas.txt", NULL);
    reset_conn_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, on_connect, cfg);
    CHECK(h != NULL, "token: connect");
    if (h) {
        g_mutex_lock(&f->mu);
        gchar *first = g_strdup(f->password);
        g_mutex_unlock(&f->mu);
        g_real_offset_us = (gint64)MSGAPI_AZURE_SAS_TTL * G_USEC_PER_SEC;
        CHECK(nvds_msgapi_send(h, NULL, (const uint8_t *)"t", 1) == NVDS_MSGAPI_OK,
              "token: send near expiry delivered");
        g_real_offset_us = 0;
        CHECK(hub_wait(f, &f->disconnects, 1, 2000), "token: old session ended with DISCONNECT");
        g_mutex_lock(&f->mu);
        CHECK(f->connects == 2, "token: second CONNECT");
        CHECK(first && f->password && strcmp(first, f->password) != 0,
              "token: the new CONNECT carries a new SAS token");
        g_mutex_unlock(&f->mu);
        g_free(first);
        nvds_msgapi_disconnect(h);
    }
    hub_stop(f);
    g_free(cfg);
}

/* MQTT 3.1.1 section 2.3.1: a QoS 1 PUBLISH carries a non-zero 16-bit packet identifier. */
static void test_packet_id_wraps(void)
{
    FakeHub *f = hub_start(0);
    gchar *cfg = hub_cfg(f, "pid.txt", NULL);
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, NULL, cfg);
    CHECK(h != NULL, "pid: connect");
    int ok = 1;
    for (int i = 0; h && i < 65536 && ok; i++)
        ok = nvds_msgapi_send(h, NULL, (const uint8_t *)"p", 1) == NVDS_MSGAPI_OK;
    CHECK(ok, "pid: 65536 acknowledged sends");
    g_mutex_lock(&f->mu);
    int zero = 0, n = (int)f->pubs->len;
    for (int i = 0; i < n; i++)
        zero += ((Pub *)g_ptr_array_index(f->pubs, i))->pid == 0;
    CHECK(n == 65536 && zero == 0, "pid: packet identifier never 0");
    CHECK(n == 65536 && ((Pub *)g_ptr_array_index(f->pubs, n - 1))->pid == 1 &&
              ((Pub *)g_ptr_array_index(f->pubs, n - 2))->pid == 65535,
          "pid: 65535 is followed by 1");
    g_mutex_unlock(&f->mu);
    if (h)
        nvds_msgapi_disconnect(h);
    hub_stop(f);
    g_free(cfg);
}

/* A malformed packet while disconnect waits for outstanding acknowledgements ends the wait;
 * the unconfirmed send completes with ERR. */
static void test_disconnect_malformed(void)
{
    FakeHub *f = hub_start(0);
    f->puback = 0;
    f->bad_on_pub = 1;
    gchar *cfg = hub_cfg(f, "dbad.txt", "cleanup-timeout = 5\n");
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)LOCAL_CONN, NULL, cfg);
    CHECK(h != NULL, "disconnect-malformed: connect");
    if (h) {
        SendCb s = {0, NVDS_MSGAPI_OK};
        CHECK(nvds_msgapi_send_async(h, NULL, (const uint8_t *)"m", 1, on_sent, &s) ==
                  NVDS_MSGAPI_OK,
              "disconnect-malformed: send_async");
        gint64 t0 = g_get_monotonic_time();
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect-malformed: disconnect");
        CHECK(g_get_monotonic_time() - t0 < 4 * G_USEC_PER_SEC,
              "disconnect-malformed: no wait for the cleanup-timeout");
        CHECK(s.calls == 1 && s.status == NVDS_MSGAPI_ERR,
              "disconnect-malformed: the send completes with ERR");
    }
    hub_stop(f);
    g_free(cfg);
}
#endif

int main(void)
{
    g_dir = g_dir_make_tmp("azure-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL tmpdir\n");
        return 1;
    }
    test_conn_str_forms();
    test_cfg_sources();
    test_custom_props();
    test_sas_token();
    test_identity_strings();
    test_signature();
    test_claims();
    test_cfg_edge_values();
#ifdef MAINSTREAM_HAVE_GIO
    test_device_roundtrip();
    test_module_output();
    test_cfg_only_connect();
    test_auth_refused();
    test_drop_and_reconnect();
    test_idle_close();
    test_disconnect_pending();
    test_null_payload();
    test_c2d_puback();
    test_malformed_from_hub();
    test_send_timeout();
    test_transport_args();
    test_reset_by_hub();
    test_edge_ca_tls();
    test_write_failures();
    test_keepalive_failure();
    test_token_refresh();
    test_disconnect_malformed();
    test_packet_id_wraps();
#else
    printf("note: Azure transport not built (no gio-2.0); fake-hub tests not run\n");
#endif

    gchar *cmd = g_strdup_printf("rm -rf '%s'", g_dir);
    if (system(cmd) != 0)
        fprintf(stderr, "warn: could not remove %s\n", g_dir);
    g_free(cmd);
    g_free(g_dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker_azure: ok\n");
    return 0;
}
