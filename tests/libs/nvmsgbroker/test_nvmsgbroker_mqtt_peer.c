/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MQTT adapter transport against an in-process MQTT 3.1.1 test peer on 127.0.0.1.
 * Contract: includes/nvds_msgapi.h (connect / send / send_async / subscribe /
 * do_work / disconnect, connect_cb events, one callback per accepted send_async),
 * the DS 9.1 MQTT protocol adaptor docs (Apache README + cfg_mqtt.txt: client-id,
 * username / password, USER_MQTT / PASSWORD_MQTT, loop-timeout, keep-alive,
 * set-threaded, enable-tls, one subscription per connection, QoS 0 send_async) and
 * the MQTT 3.1.1 spec (CONNECT / CONNACK return codes, SUBACK 0x80 failure, PUBACK
 * for QoS 1, PINGREQ, DISCONNECT, UTF-8 string rules of section 1.5.3).
 *
 * The peer is a test double, not a broker: it records what the client puts on the
 * wire and can refuse, delay, drop or stay silent where a real broker could. No
 * broker binary is needed; the live mosquitto run is test_nvmsgbroker_mqtt_api.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_internal.h"
#include "msgapi_mqtt.h"
#include "nvds_msgapi.h"

#include <glib.h>
#include <glib/gstdio.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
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

static gchar *write_cfg(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    if (!g_file_set_contents(path, body, -1, NULL)) {
        fprintf(stderr, "FAIL cannot write %s\n", path);
        g_fail++;
    }
    return path;
}

#ifdef MAINSTREAM_HAVE_MOSQUITTO
#include <mosquitto.h>

/* --------------------------------------------- libmosquitto boundary (linked with --wrap) */
/* A non-zero knob makes the call return that libmosquitto error; 0 passes it through. */
static int g_fake_publish_rc;
static int g_fake_subscribe_rc;

int __real_mosquitto_publish(struct mosquitto *mosq, int *mid, const char *topic, int payloadlen,
                             const void *payload, int qos, bool retain);
int __wrap_mosquitto_publish(struct mosquitto *mosq, int *mid, const char *topic, int payloadlen,
                             const void *payload, int qos, bool retain);
int __wrap_mosquitto_publish(struct mosquitto *mosq, int *mid, const char *topic, int payloadlen,
                             const void *payload, int qos, bool retain)
{
    if (g_fake_publish_rc)
        return g_fake_publish_rc;
    return __real_mosquitto_publish(mosq, mid, topic, payloadlen, payload, qos, retain);
}

int __real_mosquitto_subscribe(struct mosquitto *mosq, int *mid, const char *sub, int qos);
int __wrap_mosquitto_subscribe(struct mosquitto *mosq, int *mid, const char *sub, int qos);
int __wrap_mosquitto_subscribe(struct mosquitto *mosq, int *mid, const char *sub, int qos)
{
    if (g_fake_subscribe_rc)
        return g_fake_subscribe_rc;
    return __real_mosquitto_subscribe(mosq, mid, sub, qos);
}
/* ---------------------------------------------------------------- MQTT 3.1.1 test peer */

typedef struct Pub {
    char *topic;
    int qos;
    GBytes *payload;
} Pub;

typedef struct Peer {
    int lfd;
    int port;
    GThread *thr;
    GMutex mu;
    volatile int stop;
    /* behaviour */
    int connack_rc;        /* CONNACK return code */
    int connack_delay_ms;  /* wait before CONNACK */
    int no_connack;        /* close instead of CONNACK */
    int suback_rc;         /* granted QoS / 0x80 */
    int drop_on_subscribe; /* close on SUBSCRIBE */
    int puback;            /* PUBACK QoS 1 publishes */
    int puback_delay_ms;   /* wait before PUBACK */
    int drop_on_pub;       /* close on PUBLISH */
    volatile int kick;     /* close the current connection now */
    /* observed */
    int connects;
    int proto_level;
    int connect_flags;
    int keepalive;
    char *client_id;
    char *username;
    char *password;
    GPtrArray *subs;
    GPtrArray *pubs;
    int pings;
    int disconnects;
    int closed; /* connections that ended */
} Peer;

static int read_full(int fd, uint8_t *b, size_t n, int timeout_ms)
{
    size_t got = 0;
    while (got < n) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, timeout_ms) <= 0)
            return -1;
        ssize_t r = recv(fd, b + got, n - got, 0);
        if (r <= 0)
            return -2;
        got += (size_t)r;
    }
    return 0;
}

/* One control packet: header byte + body (g_free). 0 ok, -1 timeout, -2 EOF / error. */
static int read_packet(int fd, uint8_t *type, uint8_t **body, size_t *len, int timeout_ms)
{
    uint8_t h;
    int r = read_full(fd, &h, 1, timeout_ms);
    if (r)
        return r;
    size_t rem = 0, mul = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t d;
        if (read_full(fd, &d, 1, 1000))
            return -2;
        rem += (d & 0x7f) * mul;
        mul *= 128;
        if (!(d & 0x80))
            break;
    }
    *body = g_malloc(rem ? rem : 1);
    if (rem && read_full(fd, *body, rem, 1000)) {
        g_free(*body);
        return -2;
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

static int get_int(Peer *p, int *field)
{
    g_mutex_lock(&p->mu);
    int v = *field;
    g_mutex_unlock(&p->mu);
    return v;
}

/* PUBLISH QoS 0 to the client. */
static void send_publish(int fd, const char *topic, const void *payload, size_t n)
{
    size_t tl = strlen(topic);
    size_t rem = 2 + tl + n;
    GByteArray *a = g_byte_array_new();
    uint8_t h = 0x30;
    g_byte_array_append(a, &h, 1);
    do {
        uint8_t d = rem % 128;
        rem /= 128;
        if (rem)
            d |= 0x80;
        g_byte_array_append(a, &d, 1);
    } while (rem);
    uint8_t l[2] = {(uint8_t)(tl >> 8), (uint8_t)tl};
    g_byte_array_append(a, l, 2);
    g_byte_array_append(a, (const uint8_t *)topic, (guint)tl);
    g_byte_array_append(a, payload, (guint)n);
    send(fd, a->data, a->len, MSG_NOSIGNAL);
    g_byte_array_free(a, TRUE);
}

static int subscribed_to(Peer *p, const char *topic)
{
    int hit = 0;
    g_mutex_lock(&p->mu);
    for (guint i = 0; i < p->subs->len && !hit; i++)
        hit = strcmp(g_ptr_array_index(p->subs, i), topic) == 0;
    g_mutex_unlock(&p->mu);
    return hit;
}

static void peer_serve(Peer *p, int fd)
{
    uint8_t type;
    uint8_t *b = NULL;
    size_t len;
    if (read_packet(fd, &type, &b, &len, 3000))
        return;
    if (type != 0x10) { /* not an MQTT CONNECT (e.g. a TLS ClientHello) */
        g_free(b);
        return;
    }
    size_t off = 0;
    g_mutex_lock(&p->mu);
    p->connects++;
    char *proto = mqtt_str(b, len, &off);
    g_free(proto);
    if (off + 4 <= len) {
        p->proto_level = b[off];
        p->connect_flags = b[off + 1];
        p->keepalive = (b[off + 2] << 8) | b[off + 3];
        off += 4;
        g_free(p->client_id);
        p->client_id = mqtt_str(b, len, &off);
        g_free(p->username);
        p->username = (p->connect_flags & 0x80) ? mqtt_str(b, len, &off) : NULL;
        g_free(p->password);
        p->password = (p->connect_flags & 0x40) ? mqtt_str(b, len, &off) : NULL;
    }
    int rc = p->connack_rc, delay = p->connack_delay_ms, none = p->no_connack;
    g_mutex_unlock(&p->mu);
    g_free(b);
    if (none)
        return;
    if (delay)
        g_usleep((gulong)delay * 1000);
    uint8_t ack[4] = {0x20, 0x02, 0x00, (uint8_t)rc};
    if (send(fd, ack, 4, MSG_NOSIGNAL) != 4 || rc != 0) {
        g_usleep(100 * 1000); /* let the client read the refusal before the close */
        return;
    }

    while (!p->stop && !p->kick) {
        int r = read_packet(fd, &type, &b, &len, 20);
        if (r == -1)
            continue;
        if (r == -2)
            return;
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
            pb->payload = g_bytes_new(b + off, len - off);
            g_mutex_lock(&p->mu);
            g_ptr_array_add(p->pubs, pb);
            int drop = p->drop_on_pub, ack_it = p->puback, ack_delay = p->puback_delay_ms;
            g_mutex_unlock(&p->mu);
            if (drop) {
                g_free(b);
                return;
            }
            if (qos == 1 && ack_it) {
                if (ack_delay)
                    g_usleep((gulong)ack_delay * 1000);
                uint8_t pa[4] = {0x40, 0x02, (uint8_t)(pid >> 8), (uint8_t)pid};
                send(fd, pa, 4, MSG_NOSIGNAL);
            }
            if (topic && subscribed_to(p, topic))
                send_publish(fd, topic, b + off, len - off);
            g_free(b);
            continue;
        }
        if (kind == 8) { /* SUBSCRIBE: packet id, then (filter, qos)* */
            int pid = len >= 2 ? (b[0] << 8) | b[1] : 0;
            off = 2;
            int n = 0;
            g_mutex_lock(&p->mu);
            char *t;
            while ((t = mqtt_str(b, len, &off))) {
                off++; /* requested QoS */
                g_ptr_array_add(p->subs, t);
                n++;
            }
            int drop = p->drop_on_subscribe, grant = p->suback_rc;
            g_mutex_unlock(&p->mu);
            g_free(b);
            if (drop)
                return;
            uint8_t sa[4 + 16];
            sa[0] = 0x90;
            sa[1] = (uint8_t)(2 + n);
            sa[2] = (uint8_t)(pid >> 8);
            sa[3] = (uint8_t)pid;
            for (int i = 0; i < n && i < 16; i++)
                sa[4 + i] = (uint8_t)grant;
            send(fd, sa, 4 + (size_t)MIN(n, 16), MSG_NOSIGNAL);
            continue;
        }
        g_free(b);
        if (kind == 12) { /* PINGREQ */
            uint8_t pr[2] = {0xd0, 0x00};
            g_mutex_lock(&p->mu);
            p->pings++;
            g_mutex_unlock(&p->mu);
            send(fd, pr, 2, MSG_NOSIGNAL);
        }
        else if (kind == 14) { /* DISCONNECT */
            g_mutex_lock(&p->mu);
            p->disconnects++;
            g_mutex_unlock(&p->mu);
            return;
        }
    }
}

static gpointer peer_main(gpointer data)
{
    Peer *p = data;
    while (!p->stop) {
        struct pollfd pf = {.fd = p->lfd, .events = POLLIN};
        if (poll(&pf, 1, 20) <= 0)
            continue;
        int fd = accept(p->lfd, NULL, NULL);
        if (fd < 0)
            continue;
        p->kick = 0;
        peer_serve(p, fd);
        close(fd);
        g_mutex_lock(&p->mu);
        p->closed++;
        g_mutex_unlock(&p->mu);
    }
    return NULL;
}

static Peer *peer_start(void)
{
    Peer *p = g_new0(Peer, 1);
    g_mutex_init(&p->mu);
    p->puback = 1;
    p->subs = g_ptr_array_new_with_free_func(g_free);
    p->pubs = g_ptr_array_new();
    p->lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t al = sizeof a;
    if (p->lfd < 0 || bind(p->lfd, (struct sockaddr *)&a, sizeof a) || listen(p->lfd, 4) ||
        getsockname(p->lfd, (struct sockaddr *)&a, &al)) {
        fprintf(stderr, "FAIL peer listen\n");
        g_fail++;
        return p;
    }
    p->port = ntohs(a.sin_port);
    p->thr = g_thread_new("mqttpeer", peer_main, p);
    return p;
}

static void peer_stop(Peer *p)
{
    p->stop = 1;
    if (p->thr)
        g_thread_join(p->thr);
    close(p->lfd);
    for (guint i = 0; i < p->pubs->len; i++) {
        Pub *pb = g_ptr_array_index(p->pubs, i);
        g_free(pb->topic);
        g_bytes_unref(pb->payload);
        g_free(pb);
    }
    g_ptr_array_free(p->pubs, TRUE);
    g_ptr_array_free(p->subs, TRUE);
    g_free(p->client_id);
    g_free(p->username);
    g_free(p->password);
    g_mutex_clear(&p->mu);
    g_free(p);
}

static int peer_npubs(Peer *p)
{
    g_mutex_lock(&p->mu);
    int n = (int)p->pubs->len;
    g_mutex_unlock(&p->mu);
    return n;
}

static Pub *peer_pub(Peer *p, int i)
{
    g_mutex_lock(&p->mu);
    Pub *pb = i < (int)p->pubs->len ? g_ptr_array_index(p->pubs, i) : NULL;
    g_mutex_unlock(&p->mu);
    return pb;
}

static int peer_wait(Peer *p, int *field, int want, int ms)
{
    for (int i = 0; i < ms / 5; i++) {
        if (get_int(p, field) >= want)
            return 1;
        g_usleep(5000);
    }
    return get_int(p, field) >= want;
}

static gchar *peer_conn(Peer *p)
{
    return g_strdup_printf("mqtt:127.0.0.1;%d", p->port);
}

/* ---------------------------------------------------------------- client-side recorders */

#define MAX_EVENTS 32
static NvDsMsgApiHandle g_ev_h[MAX_EVENTS];
static NvDsMsgApiEventType g_ev[MAX_EVENTS];
static int g_nev;

static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    if (g_nev < MAX_EVENTS) {
        g_ev_h[g_nev] = h;
        g_ev[g_nev] = e;
    }
    g_nev++;
}

static int count_ev(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    int n = 0;
    for (int i = 0; i < g_nev && i < MAX_EVENTS; i++)
        n += g_ev_h[i] == h && g_ev[i] == e;
    return n;
}

typedef struct Got {
    int n;
    char topic[128];
    uint8_t buf[64];
    int len;
} Got;

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int len, char *topic, void *user)
{
    Got *g = user;
    if (flag != NVDS_MSGAPI_OK)
        return;
    g->n++;
    g_strlcpy(g->topic, topic ? topic : "", sizeof g->topic);
    g->len = MIN(len, (int)sizeof g->buf);
    if (msg && g->len > 0)
        memcpy(g->buf, msg, (size_t)g->len);
}

typedef struct Sent {
    int n, ok, err;
} Sent;

static void on_sent(void *user, NvDsMsgApiErrorType flag)
{
    Sent *s = user;
    s->n++;
    if (flag == NVDS_MSGAPI_OK)
        s->ok++;
    else
        s->err++;
}

static const uint8_t k_payload[] = {'p', 'e', 'e', 'r', 0x00, 0xff, '!'};

static void pump_until(NvDsMsgApiHandle h, const int *flag, int want, int ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end && (!flag || *flag < want)) {
        nvds_msgapi_do_work(h);
        g_usleep(2000);
    }
}

/* ---------------------------------------------------------------- tests */

/* CONNECT carries the cfg identity; subscribe / send / send_async / do_work / disconnect. */
static void test_session(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    gchar *cfg = write_cfg("session.txt", "[message-broker]\n"
                                          "client-id = ms-peer-client\n"
                                          "username = peeruser\n"
                                          "password = peerpass\n"
                                          "keep-alive = 30\n");
    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "session: connect");
    if (!h)
        goto out;
    CHECK(count_ev(h, NVDS_MSGAPI_EVT_SUCCESS) == 1 && g_nev == 1,
          "session: connect_cb(handle, SUCCESS) once");
    g_mutex_lock(&p->mu);
    CHECK(p->proto_level == 4, "session: CONNECT protocol level 4 (MQTT 3.1.1)");
    CHECK(p->connect_flags & 0x02, "session: clean session");
    CHECK(p->keepalive == 30, "session: cfg keep-alive in CONNECT");
    CHECK(p->client_id && strcmp(p->client_id, "ms-peer-client") == 0,
          "session: cfg client-id in CONNECT");
    CHECK(p->username && strcmp(p->username, "peeruser") == 0, "session: cfg username");
    CHECK(p->password && strcmp(p->password, "peerpass") == 0, "session: cfg password");
    g_mutex_unlock(&p->mu);

    Got g;
    memset(&g, 0, sizeof g);
    char *topics[] = {(char *)"peer/a", (char *)"peer/b"};
    CHECK(nvds_msgapi_subscribe(h, topics, 2, on_msg, &g) == NVDS_MSGAPI_OK,
          "session: subscribe to two topics");
    g_mutex_lock(&p->mu);
    CHECK(p->subs->len == 2, "session: both filters reached the broker");
    g_mutex_unlock(&p->mu);
    CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
          "session: second subscribe is an error (one subscription per connection)");

    Sent s;
    memset(&s, 0, sizeof s);
    CHECK(nvds_msgapi_send_async(h, (char *)"peer/a", k_payload, sizeof k_payload, on_sent, &s) ==
              NVDS_MSGAPI_OK,
          "session: send_async accepted");
    pump_until(h, &s.n, 1, 2000);
    pump_until(h, &g.n, 1, 2000);
    CHECK(s.n == 1 && s.ok == 1, "session: send_async callback once with OK");
    Pub *pb = peer_pub(p, 0);
    CHECK(pb && pb->qos == 0 && strcmp(pb->topic, "peer/a") == 0,
          "session: send_async is a QoS 0 PUBLISH on the topic");
    CHECK(pb && g_bytes_get_size(pb->payload) == sizeof k_payload &&
              memcmp(g_bytes_get_data(pb->payload, NULL), k_payload, sizeof k_payload) == 0,
          "session: payload byte-exact on the wire");
    CHECK(g.n == 1 && strcmp(g.topic, "peer/a") == 0 && g.len == (int)sizeof k_payload &&
              memcmp(g.buf, k_payload, sizeof k_payload) == 0,
          "session: subscription delivers topic + payload from do_work");

    memset(&g, 0, sizeof g);
    CHECK(nvds_msgapi_send(h, (char *)"peer/b", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
          "session: sync send acknowledged");
    pb = peer_pub(p, 1);
    CHECK(pb && pb->qos == 1 && strcmp(pb->topic, "peer/b") == 0,
          "session: sync send is a QoS 1 PUBLISH");
    pump_until(h, &g.n, 1, 2000);
    CHECK(g.n == 1 && strcmp(g.topic, "peer/b") == 0, "session: second filter delivers");

    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "session: disconnect");
    CHECK(peer_wait(p, &p->disconnects, 1, 2000), "session: DISCONNECT on the wire");
    CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0,
          "session: an orderly disconnect is not SERVICE_DOWN");
out:
    g_free(cfg);
    g_free(conn);
    peer_stop(p);
}

/* A CONNACK refusal (MQTT 3.1.1 return code 5, not authorized) fails connect. */
static void test_connack_refused(void)
{
    Peer *p = peer_start();
    p->connack_rc = 5;
    gchar *conn = peer_conn(p);
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "refused: NULL handle");
    CHECK(g_nev == 1 && count_ev(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "refused: one SERVICE_DOWN with a NULL handle");

    /* The broker closes instead of answering CONNECT. */
    p->connack_rc = 0;
    p->no_connack = 1;
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "no CONNACK: NULL handle");
    CHECK(g_nev == 1 && count_ev(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "no CONNACK: one SERVICE_DOWN with a NULL handle");
    g_free(conn);
    peer_stop(p);
}

/* CONNACK later than loop-timeout: the handle is usable and do_work reports the outcome. */
static void test_late_connack(void)
{
    Peer *p = peer_start();
    p->connack_delay_ms = 400;
    gchar *conn = peer_conn(p);
    gchar *cfg = write_cfg("late.txt", "[message-broker]\nloop-timeout = 100\n");
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "late CONNACK: connect returns a handle");
    if (h) {
        CHECK(g_nev == 0, "late CONNACK: no event before the CONNACK");
        pump_until(h, &g_nev, 1, 3000);
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SUCCESS) == 1,
              "late CONNACK: connect_cb(handle, SUCCESS) from do_work");
        nvds_msgapi_disconnect(h);
    }

    p->connack_rc = 4; /* bad user name or password */
    g_nev = 0;
    h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "late refusal: connect returns a handle");
    if (h) {
        pump_until(h, &g_nev, 1, 3000);
        CHECK(g_nev == 1 && count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "late refusal: SERVICE_DOWN on the handle from do_work");
        nvds_msgapi_disconnect(h);
    }
    g_free(cfg);
    g_free(conn);
    peer_stop(p);
}

/* SUBACK 0x80 (MQTT 3.1.1 failure return code) fails subscribe. */
static void test_suback_failure(void)
{
    Peer *p = peer_start();
    p->suback_rc = 0x80;
    gchar *conn = peer_conn(p);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "suback: connect");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer/denied"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "suback: refused subscription is an error");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}

/* Broker loss: SERVICE_DOWN once from do_work; later sends and subscribe fail. */
static void test_broker_loss(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "loss: connect");
    if (h) {
        p->kick = 1;
        peer_wait(p, &p->closed, 1, 2000);
        gint64 end = g_get_monotonic_time() + 3000 * 1000;
        while (g_get_monotonic_time() < end && count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0) {
            nvds_msgapi_do_work(h);
            g_usleep(2000);
        }
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1, "loss: SERVICE_DOWN from do_work");
        nvds_msgapi_do_work(h);
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1, "loss: SERVICE_DOWN reported once");
        Sent s;
        memset(&s, 0, sizeof s);
        CHECK(nvds_msgapi_send_async(h, (char *)"peer/x", k_payload, sizeof k_payload, on_sent,
                                     &s) == NVDS_MSGAPI_ERR &&
                  s.n == 0,
              "loss: send_async is an error without a callback");
        CHECK(nvds_msgapi_send(h, (char *)"peer/x", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "loss: send is an error");
        Got g;
        char *topics[] = {(char *)"peer/x"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "loss: subscribe is an error");
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "loss: disconnect");
    }
    g_free(conn);
    peer_stop(p);
}

/* The connection drops while a sync send waits for PUBACK / subscribe waits for SUBACK. */
static void test_drop_mid_call(void)
{
    Peer *p = peer_start();
    p->drop_on_pub = 1;
    gchar *conn = peer_conn(p);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "drop on publish: connect");
    if (h) {
        CHECK(nvds_msgapi_send(h, (char *)"peer/x", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "drop on publish: sync send fails");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "drop on publish: SERVICE_DOWN reported");
        nvds_msgapi_disconnect(h);
    }
    peer_wait(p, &p->closed, 1, 2000);

    p->drop_on_pub = 0;
    p->drop_on_subscribe = 1;
    g_nev = 0;
    h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "drop on subscribe: connect");
    if (h) {
        Got g;
        char *topics[] = {(char *)"peer/x"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "drop on subscribe: subscribe fails");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "drop on subscribe: SERVICE_DOWN reported");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}

/* No PUBACK within loop-timeout: sync send fails; a late PUBACK changes nothing. */
static void test_no_puback(void)
{
    Peer *p = peer_start();
    p->puback = 0;
    gchar *conn = peer_conn(p);
    gchar *cfg = write_cfg("noack.txt", "[message-broker]\nloop-timeout = 150\n");
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "no PUBACK: connect");
    if (h) {
        gint64 t0 = g_get_monotonic_time();
        CHECK(nvds_msgapi_send(h, (char *)"peer/q1", k_payload, sizeof k_payload) ==
                  NVDS_MSGAPI_ERR,
              "no PUBACK: sync send fails");
        gint64 ms = (g_get_monotonic_time() - t0) / 1000;
        CHECK(ms >= 100 && ms < 2000, "no PUBACK: send waits about loop-timeout");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0,
              "no PUBACK: a missing ack is not SERVICE_DOWN");
        nvds_msgapi_disconnect(h);
    }

    /* PUBACK arrives after the sync send gave up: later traffic is unaffected. */
    p->puback = 1;
    p->puback_delay_ms = 400;
    h = nvds_msgapi_connect(conn, NULL, cfg);
    CHECK(h != NULL, "late PUBACK: connect");
    if (h) {
        CHECK(nvds_msgapi_send(h, (char *)"peer/q1", k_payload, sizeof k_payload) ==
                  NVDS_MSGAPI_ERR,
              "late PUBACK: sync send fails at loop-timeout");
        pump_until(h, NULL, 0, 600);
        p->puback_delay_ms = 0;
        CHECK(nvds_msgapi_send(h, (char *)"peer/q1", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
              "late PUBACK: the next sync send succeeds");
        nvds_msgapi_disconnect(h);
    }
    g_free(cfg);
    g_free(conn);
    peer_stop(p);
}

/* set-threaded = 0 and loop-timeout = 0 still give one callback per send_async. */
static void test_unthreaded(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    gchar *cfg = write_cfg(
        "unthreaded.txt", "[message-broker]\nset-threaded = 0\nloop-timeout = 0\nkeep-alive = 0\n");
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, cfg);
    CHECK(h != NULL, "unthreaded: connect");
    if (h) {
        g_mutex_lock(&p->mu);
        CHECK(p->keepalive == 0, "unthreaded: keep-alive 0 in CONNECT");
        g_mutex_unlock(&p->mu);
        Sent s;
        memset(&s, 0, sizeof s);
        for (int i = 0; i < 3; i++)
            CHECK(nvds_msgapi_send_async(h, (char *)"peer/u", k_payload, sizeof k_payload, on_sent,
                                         &s) == NVDS_MSGAPI_OK,
                  "unthreaded: send_async accepted");
        pump_until(h, &s.n, 3, 2000);
        CHECK(s.n == 3 && s.ok == 3, "unthreaded: one OK callback per send_async");
        for (int i = 0; i < 400 && peer_npubs(p) < 3; i++)
            g_usleep(5000);
        CHECK(peer_npubs(p) == 3, "unthreaded: three PUBLISH on the wire");
        CHECK(nvds_msgapi_send(h, (char *)"peer/u", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
              "unthreaded: sync send with loop-timeout 0 uses the default wait");
        nvds_msgapi_disconnect(h);
    }
    g_free(cfg);
    g_free(conn);
    peer_stop(p);
}

/* Credentials and client ids that MQTT 3.1.1 (section 1.5.3) forbids are config errors. */
static void test_invalid_strings(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");

    /* GKeyFile "\t" escape: a control character in the client id. */
    gchar *cid = write_cfg("cid-ctl.txt", "[message-broker]\nclient-id = bad\\tid\n");
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, cid) == NULL, "control char client-id: NULL");
    CHECK(g_nev == 0, "control char client-id: no connect attempt / event");

    g_setenv("USER_MQTT", "bad\xff\xfeuser", TRUE);
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "non-UTF-8 USER_MQTT: NULL");
    CHECK(g_nev == 0, "non-UTF-8 USER_MQTT: no connect attempt / event");
    g_unsetenv("USER_MQTT");
    CHECK(get_int(p, &p->connects) == 0, "invalid strings: nothing reached the broker");

    /* USER_MQTT / PASSWORD_MQTT win over the cfg (DS). */
    gchar *cred = write_cfg("cred.txt", "[message-broker]\nusername = cfgu\npassword = cfgp\n");
    g_setenv("USER_MQTT", "envu", TRUE);
    g_setenv("PASSWORD_MQTT", "envp", TRUE);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, cred);
    CHECK(h != NULL, "env credentials: connect");
    g_mutex_lock(&p->mu);
    CHECK(p->username && strcmp(p->username, "envu") == 0 && p->password &&
              strcmp(p->password, "envp") == 0,
          "env credentials: USER_MQTT / PASSWORD_MQTT in CONNECT");
    g_mutex_unlock(&p->mu);
    if (h)
        nvds_msgapi_disconnect(h);
    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");

    g_free(cred);
    g_free(cid);
    g_free(conn);
    peer_stop(p);
}

/* enable-tls never falls back to plain MQTT: a CA that cannot verify the peer fails. */
static void test_tls_no_plaintext(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    gchar *junk = write_cfg("junk.pem", "not a certificate\n");
    gchar *body = g_strdup_printf("[message-broker]\nenable-tls = 1\ntls-cafile = %s\n"
                                  "tls-certfile = %s\ntls-keyfile = %s\n",
                                  junk, junk, junk);
    gchar *cfg = write_cfg("tls.txt", body);
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, cfg) == NULL, "tls: connect fails");
    CHECK(get_int(p, &p->connects) == 0, "tls: no plain-text CONNECT reached the peer");

    g_free(body);
    body = g_strdup_printf("[message-broker]\nenable-tls = 1\ntls-capath = %s\n", g_dir);
    gchar *cfg2 = write_cfg("tls-capath.txt", body);
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, cfg2) == NULL,
          "tls-capath: a plain-text peer fails the handshake");
    CHECK(count_ev(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "tls-capath: handshake failure is SERVICE_DOWN");
    CHECK(get_int(p, &p->connects) == 0, "tls-capath: no plain-text CONNECT reached the peer");
    g_free(cfg2);
    g_free(body);
    g_free(cfg);
    g_free(junk);
    g_free(conn);
    peer_stop(p);
}

/* send_async still pending at disconnect gets its one callback (ERR or OK) by return. */
static void test_pending_at_disconnect(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "pending: connect");
    if (h) {
        p->kick = 1; /* the broker goes away before the publishes can be written */
        peer_wait(p, &p->closed, 1, 2000);
        Sent s;
        memset(&s, 0, sizeof s);
        int queued = 0;
        for (int i = 0; i < 4; i++)
            queued += nvds_msgapi_send_async(h, (char *)"peer/p", k_payload, sizeof k_payload,
                                             on_sent, &s) == NVDS_MSGAPI_OK;
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "pending: disconnect");
        CHECK(s.n == queued, "pending: every accepted send_async called back once");
    }
    g_free(conn);
    peer_stop(p);
}

/* Entry points reject a NULL handle and bad arguments without touching the network. */
static void test_args(void)
{
    Sent s;
    memset(&s, 0, sizeof s);
    char *topics[] = {(char *)"t"};
    CHECK(msgapi_mqtt_send_async(NULL, (char *)"t", k_payload, 1, on_sent, &s) == NVDS_MSGAPI_ERR,
          "args: send_async NULL handle");
    CHECK(msgapi_mqtt_send(NULL, (char *)"t", k_payload, 1) == NVDS_MSGAPI_ERR,
          "args: send NULL handle");
    CHECK(msgapi_mqtt_subscribe(NULL, topics, 1, on_msg, NULL) == NVDS_MSGAPI_ERR,
          "args: subscribe NULL handle");
    msgapi_mqtt_do_work(NULL);
    CHECK(msgapi_mqtt_disconnect(NULL) == NVDS_MSGAPI_ERR, "args: disconnect NULL handle");
    CHECK(s.n == 0, "args: no callbacks");
    CHECK(msgapi_mqtt_connect(NULL, NULL) == NULL, "args: NULL connection string");

    Peer *p = peer_start();
    gchar *conn = g_strdup_printf("127.0.0.1;%d", p->port);
    NvDsMsgApiHandle h = msgapi_mqtt_connect(conn, NULL);
    CHECK(h != NULL, "args: DS host;port without a scheme connects (adapter entry point)");
    if (h) {
        Got g;
        CHECK(nvds_msgapi_subscribe(h, NULL, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "args: NULL topic list");
        CHECK(nvds_msgapi_subscribe(h, topics, 0, on_msg, &g) == NVDS_MSGAPI_ERR,
              "args: zero topics");
        CHECK(nvds_msgapi_subscribe(h, topics, 1, NULL, &g) == NVDS_MSGAPI_ERR,
              "args: NULL callback");
        /* MQTT 3.1.1 section 4.7: '#' only as the last level; wildcards never in a publish. */
        char *bad[] = {(char *)"peer/#/x"};
        CHECK(nvds_msgapi_subscribe(h, bad, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "args: invalid topic filter");
        CHECK(nvds_msgapi_send_async(h, (char *)"peer/+", k_payload, sizeof k_payload, on_sent,
                                     &s) == NVDS_MSGAPI_ERR &&
                  s.n == 0,
              "args: wildcard publish topic is an error without a callback");
        CHECK(nvds_msgapi_send(h, (char *)"peer/#", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "args: wildcard sync send topic is an error");
        CHECK(get_int(p, &p->connects) == 1 && peer_npubs(p) == 0,
              "args: nothing invalid reached the broker");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}

/* libmosquitto reports the connection gone (MOSQ_ERR_NO_CONN / MOSQ_ERR_CONN_LOST) before
 * the network loop noticed: the call fails and connect_cb gets SERVICE_DOWN once
 * (nvds_msgapi.h). Any other library error only fails the call. */
static void test_library_faults(void)
{
    Peer *p = peer_start();
    gchar *conn = peer_conn(p);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "faults: connect");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer/f"};
        g_fake_publish_rc = MOSQ_ERR_NOMEM;
        CHECK(nvds_msgapi_send(h, (char *)"peer/f", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "faults: publish refused by the library");
        g_fake_publish_rc = 0;
        g_fake_subscribe_rc = MOSQ_ERR_NOMEM;
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "faults: subscribe refused by the library");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0,
              "faults: a refused call is not SERVICE_DOWN");
        g_fake_subscribe_rc = MOSQ_ERR_NO_CONN;
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "faults: subscribe without a connection");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1, "faults: SERVICE_DOWN on subscribe");
        g_fake_subscribe_rc = 0;
        nvds_msgapi_disconnect(h);
    }
    g_nev = 0;
    h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "faults: second connect");
    if (h) {
        g_fake_publish_rc = MOSQ_ERR_CONN_LOST;
        CHECK(nvds_msgapi_send(h, (char *)"peer/f", k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
              "faults: publish on a lost connection");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1, "faults: SERVICE_DOWN on publish");
        g_fake_publish_rc = 0;
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}
#endif /* MAINSTREAM_HAVE_MOSQUITTO */

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    g_dir = g_dir_make_tmp("nvmsg-mqtt-peer-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
#ifdef MAINSTREAM_HAVE_MOSQUITTO
    test_session();
    test_connack_refused();
    test_late_connack();
    test_suback_failure();
    test_broker_loss();
    test_drop_mid_call();
    test_no_puback();
    test_unthreaded();
    test_invalid_strings();
    test_tls_no_plaintext();
    test_pending_at_disconnect();
    test_args();
    test_library_faults();
#else
    (void)write_cfg;
    printf("SKIP mqtt peer transport (libmosquitto not in this build)\n");
#endif
    GDir *d = g_dir_open(g_dir, 0, NULL);
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d))) {
            gchar *path = g_build_filename(g_dir, n, NULL);
            g_remove(path);
            g_free(path);
        }
        g_dir_close(d);
    }
    g_rmdir(g_dir);
    g_free(g_dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgbroker mqtt peer: ok\n");
    return 0;
}
