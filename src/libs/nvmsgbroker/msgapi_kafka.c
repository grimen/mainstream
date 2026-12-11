/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Kafka protocol adapter (nvds_msgapi, includes/nvds_msgapi.h).
 *
 * Config resolution, the partition key and the connection signature (msgapi_kafka.h)
 * are always compiled. The librdkafka transport below is built with
 * MAINSTREAM_HAVE_RDKAFKA. Behaviour follows the DS 9.1 Kafka protocol adaptor
 * (Apache README, cfg_kafka.txt, Security_Setup.md) and the gst-nvmsgbroker /
 * nvmsgbroker call sites:
 *   - connect validates the connection string and config, then checks that a
 *     bootstrap endpoint accepts TCP. A down endpoint fails connect.
 *   - subscribe creates the consumer once and starts a consumer thread that calls
 *     the subscribe callback (messages as NVDS_MSGAPI_OK, consumer errors as
 *     NVDS_MSGAPI_ERR; see consumer_error_reported). The DS nvmsgbroker and gst-nvmsgbroker
 *     only call do_work while sends are pending, so consumption cannot depend on it.
 *     A later subscribe replaces the topics and callback on the same consumer.
 *   - send waits for the delivery report and returns its result. send_async returns
 *     once the message is queued. Its callback runs from the delivery report, served
 *     by do_work (or by disconnect), and never inside the call: gst-nvmsgbroker holds
 *     its flow lock around send_async. A send_async that returns an error does not
 *     call back.
 *   - UNKNOWN_TOPIC_OR_PART maps to NVDS_MSGAPI_UNKNOWN_TOPIC, from the delivery
 *     report or, for a topic librdkafka already knows is missing, at enqueue.
 *   - The message key is the partition-key JSON path of the payload, if present.
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"
#include "msgapi_kafka.h"

#include <glib.h>

#define KAFKA_GROUP "message-broker"
/* Deeper JSON documents are rejected rather than risk the caller's stack. */
#define KAFKA_JSON_MAX_DEPTH 512

/* ---- connection string ------------------------------------------------------------ */

static int parse_conn_str(const char *conn, char *brokers, size_t n)
{
    if (!conn)
        return -1;
    const char *p = conn;
    if (g_str_has_prefix(p, "kafka://"))
        p += 8;
    else if (g_str_has_prefix(p, "kafka:"))
        p += 6;
    if (!p[0])
        return -1;
    if (!strchr(p, ';')) {
        /* mainstream extension: bootstrap.servers list as is */
        return g_strlcpy(brokers, p, n) < n ? 0 : -1;
    }
    gchar **f = g_strsplit(p, ";", -1);
    int rc = -1;
    guint64 port = 0;
    if (g_strv_length(f) <= 3 && f[0][0] && f[1][0] &&
        g_ascii_string_to_unsigned(f[1], 10, 1, 65535, &port, NULL)) {
        int need;
        if (strchr(f[0], ':') && f[0][0] != '[')
            need = g_snprintf(brokers, n, "[%s]:%u", f[0], (unsigned)port);
        else
            need = g_snprintf(brokers, n, "%s:%u", f[0], (unsigned)port);
        if (need > 0 && (size_t)need < n)
            rc = 0;
    }
    g_strfreev(f);
    return rc;
}

/* ---- [message-broker] --------------------------------------------------------------- */

static GKeyFile *open_cfg(const char *path)
{
    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL) ||
        !g_key_file_has_group(kf, KAFKA_GROUP)) {
        g_key_file_free(kf);
        return NULL;
    }
    return kf;
}

/* quoted: the value must be "..." (DS strip_quote); otherwise quotes are optional. */
static int cfg_value(GKeyFile *kf, const char *key, char *out, size_t n, int quoted)
{
    out[0] = '\0';
    if (!g_key_file_has_key(kf, KAFKA_GROUP, key, NULL))
        return 0;
    gchar *v = g_key_file_get_string(kf, KAFKA_GROUP, key, NULL);
    if (!v)
        return -1;
    g_strstrip(v);
    size_t len = strlen(v);
    int rc = 0;
    const char *s = v;
    if (len >= MSGAPI_KAFKA_MAX_FIELD_LEN) {
        rc = -1;
    }
    else if (len >= 2 && v[0] == '"' && v[len - 1] == '"') {
        v[len - 1] = '\0';
        s = v + 1;
    }
    else if (quoted && len > 0) {
        rc = -1;
    }
    if (rc == 0) {
        g_strlcpy(out, s, n);
        if (!quoted)
            g_strstrip(out);
    }
    g_free(v);
    return rc;
}

static int read_cfg(GKeyFile *kf, MsgapiKafkaConfig *c)
{
    char share[MSGAPI_KAFKA_MAX_FIELD_LEN];
    if (cfg_value(kf, "proto-cfg", c->proto_cfg, sizeof c->proto_cfg, 1) != 0 ||
        cfg_value(kf, "producer-proto-cfg", c->producer_cfg, sizeof c->producer_cfg, 1) != 0 ||
        cfg_value(kf, "consumer-proto-cfg", c->consumer_cfg, sizeof c->consumer_cfg, 1) != 0 ||
        cfg_value(kf, "partition-key", c->partition_key, sizeof c->partition_key, 0) != 0 ||
        cfg_value(kf, "consumer-group-id", c->consumer_group, sizeof c->consumer_group, 0) != 0 ||
        cfg_value(kf, "share-connection", share, sizeof share, 0) != 0)
        return -1;
    c->share_connection = strcmp(share, "1") == 0;
    return 0;
}

/* Append the k=v entries of cfg to a (key, value, key, value, ...). */
static int add_pairs(GPtrArray *a, const char *cfg)
{
    if (!cfg || !cfg[0])
        return 0;
    gchar **ent = g_strsplit(cfg, ";", -1);
    int rc = 0;
    for (gchar **e = ent; *e; e++) {
        gchar *s = g_strstrip(*e);
        if (!s[0])
            continue;
        char *eq = strchr(s, '=');
        if (!eq) {
            rc = -1;
            break;
        }
        *eq = '\0';
        gchar *k = g_strstrip(s);
        if (!k[0]) {
            rc = -1;
            break;
        }
        g_ptr_array_add(a, g_strdup(k));
        g_ptr_array_add(a, g_strdup(g_strstrip(eq + 1)));
    }
    g_strfreev(ent);
    return rc;
}

gchar **msgapi_kafka_conf_pairs(const MsgapiKafkaConfig *c, int consumer)
{
    if (!c)
        return NULL;
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(a, g_strdup("bootstrap.servers"));
    g_ptr_array_add(a, g_strdup(c->brokers));
    if (consumer) {
        g_ptr_array_add(a, g_strdup("group.id"));
        g_ptr_array_add(a, g_strdup(c->consumer_group[0] ? c->consumer_group
                                                         : MSGAPI_KAFKA_DEFAULT_CONSUMER_GROUP));
        g_ptr_array_add(a, g_strdup("auto.offset.reset"));
        g_ptr_array_add(a, g_strdup("earliest"));
        /* Subscribing ahead of the first producer must not stall on a missing topic. */
        g_ptr_array_add(a, g_strdup("allow.auto.create.topics"));
        g_ptr_array_add(a, g_strdup("true"));
    }
    if (add_pairs(a, c->proto_cfg) != 0 ||
        add_pairs(a, consumer ? c->consumer_cfg : c->producer_cfg) != 0) {
        g_ptr_array_free(a, TRUE);
        return NULL;
    }
    g_ptr_array_set_free_func(a, NULL);
    g_ptr_array_add(a, NULL);
    return (gchar **)g_ptr_array_free(a, FALSE);
}

int msgapi_kafka_parse_config(const char *connection_str, const char *config_path,
                              MsgapiKafkaConfig *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof *out);
    if (parse_conn_str(connection_str, out->brokers, sizeof out->brokers) != 0)
        return -1;
    if (config_path && config_path[0]) {
        GKeyFile *kf = open_cfg(config_path);
        if (!kf)
            return -1;
        int rc = read_cfg(kf, out);
        g_key_file_free(kf);
        if (rc != 0)
            return -1;
    }
    if (!out->consumer_group[0])
        g_strlcpy(out->consumer_group, MSGAPI_KAFKA_DEFAULT_CONSUMER_GROUP,
                  sizeof out->consumer_group);
    if (!out->partition_key[0])
        g_strlcpy(out->partition_key, MSGAPI_KAFKA_DEFAULT_PARTITION_KEY,
                  sizeof out->partition_key);
    for (int consumer = 0; consumer < 2; consumer++) {
        gchar **kv = msgapi_kafka_conf_pairs(out, consumer);
        if (!kv)
            return -1;
        g_strfreev(kv);
    }
    return 0;
}

/* ---- partition key: a small JSON reader --------------------------------------------- */

typedef struct Js {
    const char *p;
    const char *end;
} Js;

static void js_ws(Js *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
        j->p++;
}

static int js_hex4(Js *j, gunichar *out)
{
    if (j->end - j->p < 4)
        return -1;
    gunichar v = 0;
    for (int i = 0; i < 4; i++) {
        int d = g_ascii_xdigit_value(j->p[i]);
        if (d < 0)
            return -1;
        v = (v << 4) | (gunichar)d;
    }
    j->p += 4;
    *out = v;
    return 0;
}

/* At '"': decode the string into out (NULL = skip). */
static int js_string(Js *j, GString *out)
{
    if (j->p >= j->end || *j->p != '"')
        return -1;
    j->p++;
    while (j->p < j->end) {
        unsigned char ch = (unsigned char)*j->p++;
        if (ch == '"')
            return 0;
        if (ch < 0x20)
            return -1;
        if (ch != '\\') {
            if (out)
                g_string_append_c(out, (gchar)ch);
            continue;
        }
        if (j->p >= j->end)
            return -1;
        ch = (unsigned char)*j->p++;
        gunichar u;
        switch (ch) {
            case '"':
            case '\\':
            case '/':
                break;
            case 'b':
                ch = '\b';
                break;
            case 'f':
                ch = '\f';
                break;
            case 'n':
                ch = '\n';
                break;
            case 'r':
                ch = '\r';
                break;
            case 't':
                ch = '\t';
                break;
            case 'u':
                if (js_hex4(j, &u) != 0)
                    return -1;
                if (u >= 0xDC00 && u <= 0xDFFF)
                    return -1;
                if (u >= 0xD800 && u <= 0xDBFF) {
                    gunichar lo;
                    if (j->end - j->p < 2 || j->p[0] != '\\' || j->p[1] != 'u')
                        return -1;
                    j->p += 2;
                    if (js_hex4(j, &lo) != 0 || lo < 0xDC00 || lo > 0xDFFF)
                        return -1;
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                }
                if (out)
                    g_string_append_unichar(out, u);
                continue;
            default:
                return -1;
        }
        if (out)
            g_string_append_c(out, (gchar)ch);
    }
    return -1;
}

static int js_digits(Js *j)
{
    const char *s = j->p;
    while (j->p < j->end && g_ascii_isdigit(*j->p))
        j->p++;
    return j->p > s ? 0 : -1;
}

static int js_number(Js *j)
{
    if (j->p < j->end && *j->p == '-')
        j->p++;
    if (j->p < j->end && *j->p == '0')
        j->p++;
    else if (js_digits(j) != 0)
        return -1;
    if (j->p < j->end && *j->p == '.') {
        j->p++;
        if (js_digits(j) != 0)
            return -1;
    }
    if (j->p < j->end && (*j->p == 'e' || *j->p == 'E')) {
        j->p++;
        if (j->p < j->end && (*j->p == '+' || *j->p == '-'))
            j->p++;
        if (js_digits(j) != 0)
            return -1;
    }
    return 0;
}

static int js_value(Js *j, int depth);

/* At '{': parse the object. When want != NULL, *found gets the start of the value of
 * the last member named want (unchanged if none). */
static int js_object(Js *j, int depth, const char *want, const char **found)
{
    j->p++;
    js_ws(j);
    if (j->p < j->end && *j->p == '}') {
        j->p++;
        return 0;
    }
    GString *key = want ? g_string_new(NULL) : NULL;
    int rc = -1;
    for (;;) {
        js_ws(j);
        if (key)
            g_string_truncate(key, 0);
        if (js_string(j, key) != 0)
            break;
        js_ws(j);
        if (j->p >= j->end || *j->p != ':')
            break;
        j->p++;
        js_ws(j);
        if (key && key->len == strlen(want) && memcmp(key->str, want, key->len) == 0)
            *found = j->p;
        if (js_value(j, depth + 1) != 0)
            break;
        js_ws(j);
        if (j->p < j->end && *j->p == ',') {
            j->p++;
            continue;
        }
        if (j->p < j->end && *j->p == '}') {
            j->p++;
            rc = 0;
        }
        break;
    }
    if (key)
        g_string_free(key, TRUE);
    return rc;
}

static int js_literal(Js *j, const char *lit)
{
    size_t n = strlen(lit);
    if ((size_t)(j->end - j->p) < n || memcmp(j->p, lit, n) != 0)
        return -1;
    j->p += n;
    return 0;
}

static int js_value(Js *j, int depth)
{
    if (depth > KAFKA_JSON_MAX_DEPTH)
        return -1;
    js_ws(j);
    if (j->p >= j->end)
        return -1;
    switch (*j->p) {
        case '"':
            return js_string(j, NULL);
        case '{':
            return js_object(j, depth, NULL, NULL);
        case '[':
            j->p++;
            js_ws(j);
            if (j->p < j->end && *j->p == ']') {
                j->p++;
                return 0;
            }
            for (;;) {
                if (js_value(j, depth + 1) != 0)
                    return -1;
                js_ws(j);
                if (j->p < j->end && *j->p == ',') {
                    j->p++;
                    continue;
                }
                if (j->p < j->end && *j->p == ']') {
                    j->p++;
                    return 0;
                }
                return -1;
            }
        case 't':
            return js_literal(j, "true");
        case 'f':
            return js_literal(j, "false");
        case 'n':
            return js_literal(j, "null");
        default:
            return js_number(j);
    }
}

gchar *msgapi_kafka_partition_key(const void *payload, size_t len, const char *path)
{
    if (!payload || !len || !path || !path[0])
        return NULL;
    const char *start = (const char *)payload;
    const char *end = start + len;
    Js j = {start, end};
    /* The whole payload must be one JSON document whose root is an object. */
    js_ws(&j);
    const char *root = j.p;
    if (root >= end || *root != '{' || js_value(&j, 0) != 0)
        return NULL;
    js_ws(&j);
    if (j.p != end)
        return NULL;

    gchar **seg = g_strsplit(path, ".", -1);
    gchar *result = NULL;
    const char *cur = root;
    for (int i = 0; seg[i]; i++) {
        const char *found = NULL;
        Js o = {cur, end};
        if (!seg[i][0] || *cur != '{' || js_object(&o, 0, seg[i], &found) != 0 || !found)
            break;
        if (seg[i + 1]) {
            cur = found;
            continue;
        }
        if (*found == '"') {
            GString *s = g_string_new(NULL);
            Js v = {found, end};
            if (js_string(&v, s) == 0 && s->len > 0 &&
                g_utf8_validate(s->str, (gssize)s->len, NULL))
                result = g_string_free(s, FALSE);
            else
                g_string_free(s, TRUE);
        }
        break;
    }
    g_strfreev(seg);
    return result;
}

/* ---- connection signature ------------------------------------------------------------ */

/* DS sort_key_value_pairs: key -> value (last wins), in key order. */
static gboolean append_pair(gpointer key, gpointer value, gpointer data)
{
    g_string_append_printf((GString *)data, "%s=%s;", (const char *)key, (const char *)value);
    return FALSE;
}

static void append_sorted(GString *out, const char *cfg)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    if (add_pairs(a, cfg) == 0) {
        GTree *t = g_tree_new((GCompareFunc)strcmp);
        for (guint i = 0; i + 1 < a->len; i += 2)
            g_tree_insert(t, a->pdata[i], a->pdata[i + 1]);
        g_tree_foreach(t, append_pair, out);
        g_tree_destroy(t);
    }
    g_ptr_array_free(a, TRUE);
    g_string_append_c(out, '\n');
}

NvDsMsgApiErrorType msgapi_kafka_connection_signature(char *broker_str, char *cfg, char *output_str,
                                                      int max_len)
{
    if (output_str && max_len > 0)
        output_str[0] = '\0';
    if (!broker_str || !cfg || !output_str || max_len <= 0)
        return NVDS_MSGAPI_ERR;
    GKeyFile *kf = open_cfg(cfg);
    if (!kf)
        return NVDS_MSGAPI_ERR;
    char share[MSGAPI_KAFKA_MAX_FIELD_LEN];
    int rc = cfg_value(kf, "share-connection", share, sizeof share, 0);
    g_key_file_free(kf);
    if (rc != 0)
        return NVDS_MSGAPI_ERR;
    if (strcmp(share, "1") != 0)
        return NVDS_MSGAPI_OK; /* sharing disabled: no signature */
    if (max_len < MSGAPI_KAFKA_SIGNATURE_LEN)
        return NVDS_MSGAPI_ERR;

    MsgapiKafkaConfig *c = g_new0(MsgapiKafkaConfig, 1);
    if (msgapi_kafka_parse_config(broker_str, cfg, c) != 0) {
        g_free(c);
        return NVDS_MSGAPI_ERR;
    }
    GString *s = g_string_new(c->brokers);
    g_string_append_c(s, '\n');
    append_sorted(s, c->proto_cfg);
    append_sorted(s, c->producer_cfg);
    append_sorted(s, c->consumer_cfg);
    g_string_append_printf(s, "%s\n%s", c->consumer_group, c->partition_key);
    gchar *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, s->str, (gssize)s->len);
    g_strlcpy(output_str, hex, (gsize)max_len);
    g_free(hex);
    g_string_free(s, TRUE);
    g_free(c);
    return NVDS_MSGAPI_OK;
}

/* ---- transport (librdkafka) ------------------------------------------------------------ */

#ifdef MAINSTREAM_HAVE_RDKAFKA
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <librdkafka/rdkafka.h>

#define KAFKA_PROBE_TIMEOUT_MS 5000
#define KAFKA_DISCONNECT_FLUSH_MS 10000

typedef struct KafkaConn {
    int kind; /* first: MSGAPI_KIND_KAFKA (nvds_msgapi.c dispatch) */
    MsgapiKafkaConfig cfg;
    rd_kafka_t *prod;
    rd_kafka_t *cons;
    GThread *cons_thread;
    gint stop;
    /* Held while the subscribe callback runs, so once subscribe() returns the
     * previous callback is neither running nor called again. Recursive so the
     * callback may itself call subscribe(). */
    GRecMutex sub_lock;
    nvds_msgapi_subscribe_request_cb_t sub_cb;
    void *sub_user;
} KafkaConn;

/* Per-message delivery report context (librdkafka msg opaque). */
typedef struct SendCompl {
    int sync;
    gint done;
    NvDsMsgApiErrorType err;
    nvds_msgapi_send_cb_t cb;
    void *user;
} SendCompl;

static NvDsMsgApiErrorType map_err(rd_kafka_resp_err_t e)
{
    switch (e) {
        case RD_KAFKA_RESP_ERR_NO_ERROR:
            return NVDS_MSGAPI_OK;
        case RD_KAFKA_RESP_ERR_UNKNOWN_TOPIC_OR_PART:
        case RD_KAFKA_RESP_ERR__UNKNOWN_TOPIC:
            return NVDS_MSGAPI_UNKNOWN_TOPIC;
        default:
            return NVDS_MSGAPI_ERR;
    }
}

static void dr_msg_cb(rd_kafka_t *rk, const rd_kafka_message_t *m, void *opaque)
{
    (void)rk;
    (void)opaque;
    SendCompl *sc = (SendCompl *)m->_private; /* every produce() passes one */
    NvDsMsgApiErrorType err = map_err(m->err);
    if (sc->sync) {
        /* The waiter owns sc (its stack); do not touch it after done is set. */
        sc->err = err;
        g_atomic_int_set(&sc->done, 1);
        return;
    }
    if (sc->cb)
        sc->cb(sc->user, err);
    g_free(sc);
}

/* 0: endpoint accepts TCP, or it cannot be ruled out. -1: permanently unresolvable,
 * refused, unreachable or no answer within KAFKA_PROBE_TIMEOUT_MS. */
static int probe_endpoint(const char *host, const char *port)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int e = getaddrinfo(host, port, &hints, &res);
    if (e != 0)
        return (e == EAI_NONAME || e == EAI_FAIL) ? -1 : 0;
    int rc = -1;
    for (struct addrinfo *rp = res; rp && rc != 0; rp = rp->ai_next) {
        int fd = socket(rp->ai_family, SOCK_STREAM, 0);
        int fl = fd >= 0 ? fcntl(fd, F_GETFL, 0) : -1;
        if (fd < 0 || fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) {
            rc = 0; /* cannot check this address: do not invalidate it */
        }
        else if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) {
            rc = 0;
        }
        else if (errno == EINPROGRESS) {
            struct pollfd pfd = {.fd = fd, .events = POLLOUT};
            int soerr = 0;
            socklen_t sl = sizeof soerr;
            int pr = poll(&pfd, 1, KAFKA_PROBE_TIMEOUT_MS);
            if (pr < 0 || (pr > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0))
                rc = 0;
            else if (pr > 0 && soerr == 0)
                rc = 0;
        }
        else if (errno != ECONNREFUSED && errno != ENETUNREACH && errno != EHOSTUNREACH &&
                 errno != ETIMEDOUT) {
            rc = 0;
        }
        if (fd >= 0)
            close(fd);
    }
    freeaddrinfo(res);
    return rc;
}

/* DS nvds_kafka_proto: a down endpoint fails connect. Any bootstrap entry that
 * accepts TCP will do. */
static int brokers_reachable(const char *brokers)
{
    gchar **list = g_strsplit(brokers, ",", -1);
    int ok = 0;
    for (gchar **e = list; *e && !ok; e++) {
        gchar *s = g_strstrip(*e);
        const char *sep = strstr(s, "://");
        if (sep)
            s = (gchar *)sep + 3;
        if (!s[0])
            continue;
        gchar *host, *port;
        const char *colon = strrchr(s, ':');
        if (s[0] == '[') {
            const char *rb = strchr(s, ']');
            if (!rb)
                continue;
            host = g_strndup(s + 1, (gsize)(rb - s - 1));
            port = g_strdup(rb[1] == ':' ? rb + 2 : "9092");
        }
        else if (colon && strchr(s, ':') == colon) {
            host = g_strndup(s, (gsize)(colon - s));
            port = g_strdup(colon + 1);
        }
        else {
            host = g_strdup(s); /* no port, or a bare IPv6 address */
            port = g_strdup("9092");
        }
        ok = probe_endpoint(host, port) == 0;
        g_free(host);
        g_free(port);
    }
    g_strfreev(list);
    return ok;
}

static rd_kafka_conf_t *new_conf(const MsgapiKafkaConfig *c, int consumer)
{
    char errstr[512];
    /* msgapi_kafka_parse_config built both pair lists from this config already. */
    gchar **kv = msgapi_kafka_conf_pairs(c, consumer);
    rd_kafka_conf_t *conf = rd_kafka_conf_new();
    for (gchar **p = kv; p[0] && p[1]; p += 2) {
        if (rd_kafka_conf_set(conf, p[0], p[1], errstr, sizeof errstr) != RD_KAFKA_CONF_OK) {
            rd_kafka_conf_destroy(conf);
            conf = NULL;
            break;
        }
    }
    g_strfreev(kv);
    return conf;
}

static void kafka_free(KafkaConn *k)
{
    g_rec_mutex_clear(&k->sub_lock);
    g_free(k);
}

static NvDsMsgApiHandle kafka_down(KafkaConn *k, nvds_msgapi_connect_cb_t connect_cb)
{
    kafka_free(k);
    if (connect_cb)
        connect_cb(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN);
    return NULL;
}

NvDsMsgApiHandle msgapi_kafka_connect(char *connection_str, nvds_msgapi_connect_cb_t connect_cb,
                                      char *config_path)
{
    char errstr[512];
    KafkaConn *k = g_new0(KafkaConn, 1);
    k->kind = MSGAPI_KIND_KAFKA;
    g_rec_mutex_init(&k->sub_lock);
    if (msgapi_kafka_parse_config(connection_str, config_path, &k->cfg) != 0)
        return kafka_down(k, connect_cb);
    if (!brokers_reachable(k->cfg.brokers))
        return kafka_down(k, connect_cb);
    rd_kafka_conf_t *conf = new_conf(&k->cfg, 0);
    if (!conf)
        return kafka_down(k, connect_cb);
    rd_kafka_conf_set_dr_msg_cb(conf, dr_msg_cb);
    k->prod = rd_kafka_new(RD_KAFKA_PRODUCER, conf, errstr, sizeof errstr);
    if (!k->prod) {
        rd_kafka_conf_destroy(conf);
        return kafka_down(k, connect_cb);
    }
    if (connect_cb)
        connect_cb((NvDsMsgApiHandle)k, NVDS_MSGAPI_EVT_SUCCESS);
    return (NvDsMsgApiHandle)k;
}

static NvDsMsgApiErrorType produce(KafkaConn *k, char *topic, const uint8_t *payload, size_t nbuf,
                                   SendCompl *sc)
{
    if (!k || !k->prod || !topic || !topic[0] || !payload || nbuf == 0)
        return NVDS_MSGAPI_ERR;
    gchar *key = msgapi_kafka_partition_key(payload, nbuf, k->cfg.partition_key);
    rd_kafka_resp_err_t e = rd_kafka_producev(
        k->prod, RD_KAFKA_V_TOPIC(topic), RD_KAFKA_V_MSGFLAGS(RD_KAFKA_MSG_F_COPY),
        RD_KAFKA_V_VALUE((void *)payload, nbuf), RD_KAFKA_V_KEY(key, key ? strlen(key) : 0),
        RD_KAFKA_V_OPAQUE(sc), RD_KAFKA_V_END);
    g_free(key); /* librdkafka copies the key */
    /* librdkafka fails a topic it already knows is missing at enqueue time. */
    return e == RD_KAFKA_RESP_ERR_NO_ERROR           ? NVDS_MSGAPI_OK
           : map_err(e) == NVDS_MSGAPI_UNKNOWN_TOPIC ? NVDS_MSGAPI_UNKNOWN_TOPIC
                                                     : NVDS_MSGAPI_ERR;
}

NvDsMsgApiErrorType msgapi_kafka_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                      size_t nbuf)
{
    KafkaConn *k = (KafkaConn *)h;
    SendCompl sc;
    memset(&sc, 0, sizeof sc);
    sc.sync = 1;
    NvDsMsgApiErrorType q = produce(k, topic, payload, nbuf, &sc);
    if (q != NVDS_MSGAPI_OK)
        return q;
    /* Synchronous: the delivery report decides (bounded by message.timeout.ms). */
    while (!g_atomic_int_get(&sc.done))
        rd_kafka_poll(k->prod, 10);
    return sc.err;
}

NvDsMsgApiErrorType msgapi_kafka_send_async(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf, nvds_msgapi_send_cb_t cb, void *user)
{
    KafkaConn *k = (KafkaConn *)h;
    SendCompl *sc = g_new0(SendCompl, 1);
    sc->cb = cb;
    sc->user = user;
    NvDsMsgApiErrorType q = produce(k, topic, payload, nbuf, sc);
    if (q != NVDS_MSGAPI_OK) {
        g_free(sc); /* not queued: no delivery report, no callback */
        return q;
    }
    return NVDS_MSGAPI_OK;
}

/* Consumer errors go to the subscribe callback as NVDS_MSGAPI_ERR, except partition EOF
 * (DS) and a subscribed topic that does not exist (yet): DS README note 4, "consumer
 * silently fails if subscribe topic is non-existent". With allow.auto.create.topics
 * that is transient while the first producer creates the topic. */
static int consumer_error_reported(rd_kafka_resp_err_t e)
{
    return e != RD_KAFKA_RESP_ERR__PARTITION_EOF && e != RD_KAFKA_RESP_ERR_UNKNOWN_TOPIC_OR_PART &&
           e != RD_KAFKA_RESP_ERR__UNKNOWN_TOPIC;
}

static gpointer consume_thread(gpointer data)
{
    KafkaConn *k = (KafkaConn *)data;
    while (!g_atomic_int_get(&k->stop)) {
        rd_kafka_message_t *m = rd_kafka_consumer_poll(k->cons, 100);
        if (!m)
            continue;
        if (consumer_error_reported(m->err)) {
            char *topic = m->rkt ? (char *)rd_kafka_topic_name(m->rkt) : NULL;
            g_rec_mutex_lock(&k->sub_lock);
            if (k->sub_cb)
                k->sub_cb(m->err ? NVDS_MSGAPI_ERR : NVDS_MSGAPI_OK, m->payload, (int)m->len, topic,
                          k->sub_user);
            g_rec_mutex_unlock(&k->sub_lock);
        }
        rd_kafka_message_destroy(m);
    }
    return NULL;
}

static void consumer_destroy(KafkaConn *k)
{
    if (k->cons_thread) {
        g_atomic_int_set(&k->stop, 1);
        g_thread_join(k->cons_thread);
        k->cons_thread = NULL;
    }
    if (k->cons) {
        rd_kafka_consumer_close(k->cons);
        rd_kafka_destroy(k->cons);
        k->cons = NULL;
    }
}

NvDsMsgApiErrorType msgapi_kafka_subscribe(NvDsMsgApiHandle h, char **topics, int num_topics,
                                           nvds_msgapi_subscribe_request_cb_t cb, void *user)
{
    KafkaConn *k = (KafkaConn *)h;
    if (!k || !k->prod || !topics || num_topics <= 0 || !cb)
        return NVDS_MSGAPI_ERR;
    for (int i = 0; i < num_topics; i++)
        if (!topics[i] || !topics[i][0])
            return NVDS_MSGAPI_ERR;

    int created = 0;
    if (!k->cons) {
        char errstr[512];
        rd_kafka_conf_t *conf = new_conf(&k->cfg, 1);
        if (!conf)
            return NVDS_MSGAPI_ERR;
        k->cons = rd_kafka_new(RD_KAFKA_CONSUMER, conf, errstr, sizeof errstr);
        if (!k->cons) {
            rd_kafka_conf_destroy(conf);
            return NVDS_MSGAPI_ERR;
        }
        rd_kafka_poll_set_consumer(k->cons);
        created = 1;
    }

    rd_kafka_topic_partition_list_t *list = rd_kafka_topic_partition_list_new(num_topics);
    for (int i = 0; i < num_topics; i++)
        rd_kafka_topic_partition_list_add(list, topics[i], RD_KAFKA_PARTITION_UA);
    g_rec_mutex_lock(&k->sub_lock);
    rd_kafka_resp_err_t e = rd_kafka_subscribe(k->cons, list);
    if (e == RD_KAFKA_RESP_ERR_NO_ERROR) {
        k->sub_cb = cb;
        k->sub_user = user;
    }
    g_rec_mutex_unlock(&k->sub_lock);
    rd_kafka_topic_partition_list_destroy(list);
    if (e != RD_KAFKA_RESP_ERR_NO_ERROR) {
        if (created)
            consumer_destroy(k);
        return NVDS_MSGAPI_ERR;
    }

    if (!k->cons_thread) {
        g_atomic_int_set(&k->stop, 0);
        k->cons_thread = g_thread_try_new("nvmsg-kafka-consume", consume_thread, k, NULL);
        if (!k->cons_thread) {
            consumer_destroy(k);
            return NVDS_MSGAPI_ERR;
        }
    }
    return NVDS_MSGAPI_OK;
}

void msgapi_kafka_do_work(NvDsMsgApiHandle h)
{
    KafkaConn *k = (KafkaConn *)h;
    if (k && k->prod)
        rd_kafka_poll(k->prod, 0); /* serves delivery reports -> send_async callbacks */
}

NvDsMsgApiErrorType msgapi_kafka_disconnect(NvDsMsgApiHandle h)
{
    KafkaConn *k = (KafkaConn *)h;
    if (!k)
        return NVDS_MSGAPI_ERR;
    consumer_destroy(k);
    if (k->prod) {
        rd_kafka_flush(k->prod, KAFKA_DISCONNECT_FLUSH_MS);
        /* Whatever is still queued fails now, so every accepted send_async gets its
         * one completion callback. */
        rd_kafka_purge(k->prod, RD_KAFKA_PURGE_F_QUEUE | RD_KAFKA_PURGE_F_INFLIGHT);
        for (int i = 0; i < 100 && rd_kafka_outq_len(k->prod) > 0; i++)
            rd_kafka_poll(k->prod, 10);
        rd_kafka_destroy(k->prod);
    }
    kafka_free(k);
    return NVDS_MSGAPI_OK;
}
#endif /* MAINSTREAM_HAVE_RDKAFKA */
