/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * AMQP adapter transport against an in-process AMQP 0-9-1 test peer on 127.0.0.1.
 * Contract: includes/nvds_msgapi.h (connect / send / subscribe / do_work / disconnect,
 * connect_cb events, connection signature), the DS 9.1 AMQP protocol adaptor docs
 * (Apache README + cfg_amqp.txt: hostname, port, username, password, exchange, topic,
 * amqp-framesize, amqp-heartbeat, share-connection; one subscription per connection;
 * messages published to the exchange with the topic as routing key), the AMQP 0-9-1
 * specification (connection / channel handshake, SASL PLAIN, Tune-Ok negotiation,
 * Basic.Publish + content header + body, Queue.Declare / Bind, Basic.Consume /
 * Deliver, Channel.Close / Connection.Close) and the RabbitMQ AMQP URI spec for the
 * amqp:// form (vhost = path without the leading '/', percent-decoded).
 *
 * The peer is a test double, not a broker: it records the frames the client sends and
 * can refuse or drop where a real broker could. No broker binary is needed.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "msgapi_amqp.h"
#include "msgapi_internal.h"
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

static void clear_env(void)
{
    g_unsetenv("USER_AMQP");
    g_unsetenv("PASSWORD_AMQP");
}

/* The public API dispatches amqp: strings to the AMQP adapter's signature rules. */
static void test_public_signature(void)
{
    char a[128], b[128];
    clear_env();
    gchar *share = write_cfg("sig-share.txt", "[message-broker]\nshare-connection = 1\n");
    gchar *noshare = write_cfg("sig-noshare.txt", "[message-broker]\n");
    CHECK(nvds_msgapi_connection_signature((char *)"amqp:h;5672;u;p", share, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              strlen(a) == 64,
          "public signature: amqp share-connection = 1 gives a SHA-256 signature");
    CHECK(msgapi_amqp_connection_signature((char *)"amqp:h;5672;u;p", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) == 0,
          "public signature: same value as the AMQP adapter");
    CHECK(nvds_msgapi_connection_signature((char *)"amqp:h;5672;u;q", share, b, sizeof b) ==
                  NVDS_MSGAPI_OK &&
              strcmp(a, b) != 0,
          "public signature: different credentials, different signature");
    strcpy(a, "garbage");
    CHECK(nvds_msgapi_connection_signature((char *)"amqp:h;5672;u;p", noshare, a, sizeof a) ==
                  NVDS_MSGAPI_OK &&
              a[0] == '\0',
          "public signature: share-connection off gives an empty signature");
    g_free(share);
    g_free(noshare);
}

/* RabbitMQ AMQP URI spec: userinfo and vhost are percent-decoded; vhost drops the '/'. */
static void test_uri_vhost(void)
{
    MsgapiAmqpConfig c;
    clear_env();
    CHECK(msgapi_amqp_parse_config("amqp://u:p@h:5673/prod", NULL, &c) == 0, "uri: parses");
    CHECK(strcmp(c.host, "h") == 0 && c.port == 5673, "uri: host and port");
    CHECK(strcmp(c.username, "u") == 0 && strcmp(c.password, "p") == 0, "uri: userinfo");
    CHECK(strcmp(c.vhost, "prod") == 0, "uri: /prod is vhost \"prod\"");
    CHECK(msgapi_amqp_parse_config("amqp://h/%2f", NULL, &c) == 0 && strcmp(c.vhost, "/") == 0,
          "uri: /%2f is vhost \"/\"");
    CHECK(msgapi_amqp_parse_config("amqp://h/a%2fb", NULL, &c) == 0 && strcmp(c.vhost, "a/b") == 0,
          "uri: percent-decoded vhost");
    CHECK(msgapi_amqp_parse_config("amqp://h", NULL, &c) == 0 && strcmp(c.vhost, "/") == 0,
          "uri: no path keeps the default vhost \"/\"");
    CHECK(msgapi_amqp_parse_config("amqp://us%40r:p%3Ass@h", NULL, &c) == 0 &&
              strcmp(c.username, "us@r") == 0 && strcmp(c.password, "p:ss") == 0,
          "uri: percent-decoded userinfo");
    CHECK(msgapi_amqp_parse_config("amqp://onlyuser@h", NULL, &c) == 0 &&
              strcmp(c.username, "onlyuser") == 0,
          "uri: user without a password");
    CHECK(msgapi_amqp_parse_config("amqp://h:notaport", NULL, &c) != 0, "uri: bad port");

    char big[600];
    memset(big, 'v', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    gchar *s = g_strdup_printf("amqp://h/%s", big);
    CHECK(msgapi_amqp_parse_config(s, NULL, &c) != 0, "uri: over-long vhost is an error");
    g_free(s);
    s = g_strdup_printf("amqp://%s@h", big);
    CHECK(msgapi_amqp_parse_config(s, NULL, &c) != 0, "uri: over-long user is an error");
    g_free(s);
    s = g_strdup_printf("amqp://u:%s@h", big);
    CHECK(msgapi_amqp_parse_config(s, NULL, &c) != 0, "uri: over-long password is an error");
    g_free(s);
    s = g_strdup_printf("amqp://%s", big);
    CHECK(msgapi_amqp_parse_config(s, NULL, &c) != 0, "uri: over-long host is an error");
    g_free(s);

    g_setenv("USER_AMQP", big, TRUE);
    CHECK(msgapi_amqp_parse_config("amqp://h", NULL, &c) != 0, "env: over-long USER_AMQP");
    clear_env();
    g_setenv("PASSWORD_AMQP", big, TRUE);
    CHECK(msgapi_amqp_parse_config("amqp://h", NULL, &c) != 0, "env: over-long PASSWORD_AMQP");
    clear_env();
    CHECK(msgapi_amqp_parse_config("h;5672;u;p", NULL, NULL) != 0, "NULL output is an error");
    gchar *nogroup = write_cfg("sig-nogroup.txt", "[other]\nx = 1\n");
    char out[80];
    CHECK(msgapi_amqp_connection_signature((char *)"h;5672;u;p", nogroup, out, sizeof out) ==
              NVDS_MSGAPI_ERR,
          "signature: cfg without [message-broker] is an error");
    g_free(nogroup);
}

#ifdef MAINSTREAM_HAVE_RABBITMQ
#if defined(__has_include)
#if __has_include(<rabbitmq-c/amqp.h>)
#include <rabbitmq-c/amqp.h>
#define TEST_AMQP_HEADER 1
#endif
#endif
#ifndef TEST_AMQP_HEADER
#include <amqp.h>
#endif

/* ------------------------------------------- librabbitmq boundary (linked with --wrap) */
/* Each knob makes the named librabbitmq call fail the way the library documents;
 * 0 passes the call through to the real library. */
static int g_fake_publish_status;
static int g_fake_dup_fails;
static int g_fake_no_sockfd;

int __real_amqp_basic_publish(amqp_connection_state_t state, amqp_channel_t channel,
                              amqp_bytes_t exchange, amqp_bytes_t routing_key,
                              amqp_boolean_t mandatory, amqp_boolean_t immediate,
                              struct amqp_basic_properties_t_ const *properties, amqp_bytes_t body);
int __wrap_amqp_basic_publish(amqp_connection_state_t state, amqp_channel_t channel,
                              amqp_bytes_t exchange, amqp_bytes_t routing_key,
                              amqp_boolean_t mandatory, amqp_boolean_t immediate,
                              struct amqp_basic_properties_t_ const *properties, amqp_bytes_t body);
int __wrap_amqp_basic_publish(amqp_connection_state_t state, amqp_channel_t channel,
                              amqp_bytes_t exchange, amqp_bytes_t routing_key,
                              amqp_boolean_t mandatory, amqp_boolean_t immediate,
                              struct amqp_basic_properties_t_ const *properties, amqp_bytes_t body)
{
    if (g_fake_publish_status)
        return g_fake_publish_status;
    return __real_amqp_basic_publish(state, channel, exchange, routing_key, mandatory, immediate,
                                     properties, body);
}

amqp_bytes_t __real_amqp_bytes_malloc_dup(amqp_bytes_t src);
amqp_bytes_t __wrap_amqp_bytes_malloc_dup(amqp_bytes_t src);
amqp_bytes_t __wrap_amqp_bytes_malloc_dup(amqp_bytes_t src)
{
    if (g_fake_dup_fails) { /* out of memory: {0, NULL} */
        amqp_bytes_t none = {0, NULL};
        return none;
    }
    return __real_amqp_bytes_malloc_dup(src);
}

int __real_amqp_get_sockfd(amqp_connection_state_t state);
int __wrap_amqp_get_sockfd(amqp_connection_state_t state);
int __wrap_amqp_get_sockfd(amqp_connection_state_t state)
{
    return g_fake_no_sockfd ? -1 : __real_amqp_get_sockfd(state);
}

/* ---------------------------------------------------------------- AMQP 0-9-1 test peer */

typedef struct Msg {
    char *exchange;
    char *rk;
    char *content_type;
    int delivery_mode;
    GBytes *body;
} Msg;

typedef struct Peer {
    int lfd;
    int port;
    GThread *thr;
    GMutex mu;
    volatile int stop;
    /* behaviour */
    int refuse_login;
    int refuse_channel;
    int refuse_declare;
    int refuse_bind;
    int refuse_consume;
    int preload; /* deliveries pushed right after Consume-Ok */
    int stall;   /* after Channel.Open-Ok: neither read nor write (a hung broker) */
    int beat;    /* send a heartbeat frame every 300 ms */
    volatile int close_now; /* send Connection.Close once */
    volatile int stray;     /* send one Basic.Deliver nobody asked for */
    volatile int kick;
    /* observed */
    int handshakes;
    char *mechanism;
    char *user;
    char *pass;
    char *vhost;
    int frame_max;
    int heartbeat;
    GPtrArray *msgs;
    GPtrArray *binds; /* "exchange|key" */
    int declares;
    int consumes;
    int conn_closes;
    int closed;
    int hb_seen; /* heartbeat frames received from the client */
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

typedef struct Frame {
    int type;
    int channel;
    uint8_t *p;
    size_t len;
} Frame;

/* 0 ok, -1 timeout, -2 EOF / malformed. */
static int read_frame(int fd, Frame *f, int timeout_ms)
{
    uint8_t h[7];
    int r = read_full(fd, h, 1, timeout_ms);
    if (r)
        return r;
    if (read_full(fd, h + 1, 6, 1000))
        return -2;
    f->type = h[0];
    f->channel = (h[1] << 8) | h[2];
    f->len = ((size_t)h[3] << 24) | ((size_t)h[4] << 16) | ((size_t)h[5] << 8) | h[6];
    f->p = g_malloc(f->len + 1);
    uint8_t end;
    if (read_full(fd, f->p, f->len, 1000) || read_full(fd, &end, 1, 1000) || end != 0xce) {
        g_free(f->p);
        return -2;
    }
    return 0;
}

typedef struct Rd {
    const uint8_t *p;
    size_t len, off;
} Rd;

static unsigned rd_u8(Rd *r)
{
    return r->off < r->len ? r->p[r->off++] : 0;
}
static unsigned rd_u16(Rd *r)
{
    unsigned v = rd_u8(r) << 8;
    return v | rd_u8(r);
}
static uint32_t rd_u32(Rd *r)
{
    uint32_t v = (uint32_t)rd_u16(r) << 16;
    return v | rd_u16(r);
}
static uint64_t rd_u64(Rd *r)
{
    uint64_t v = (uint64_t)rd_u32(r) << 32;
    return v | rd_u32(r);
}
static char *rd_str(Rd *r, size_t n)
{
    if (r->off + n > r->len)
        n = r->len - r->off;
    char *s = g_malloc(n + 1); /* binary-safe: SASL PLAIN responses contain NULs */
    memcpy(s, r->p + r->off, n);
    s[n] = '\0';
    r->off += n;
    return s;
}
static char *rd_short(Rd *r)
{
    return rd_str(r, rd_u8(r));
}
static void rd_skip_table(Rd *r)
{
    uint32_t n = rd_u32(r);
    r->off = MIN(r->len, r->off + n);
}

static void put_u8(GByteArray *a, unsigned v)
{
    uint8_t b = (uint8_t)v;
    g_byte_array_append(a, &b, 1);
}
static void put_u16(GByteArray *a, unsigned v)
{
    put_u8(a, v >> 8);
    put_u8(a, v);
}
static void put_u32(GByteArray *a, uint32_t v)
{
    put_u16(a, v >> 16);
    put_u16(a, v & 0xffff);
}
static void put_u64(GByteArray *a, uint64_t v)
{
    put_u32(a, (uint32_t)(v >> 32));
    put_u32(a, (uint32_t)v);
}
static void put_short(GByteArray *a, const char *s)
{
    put_u8(a, (unsigned)strlen(s));
    g_byte_array_append(a, (const uint8_t *)s, (guint)strlen(s));
}
static void put_long(GByteArray *a, const char *s)
{
    put_u32(a, (uint32_t)strlen(s));
    g_byte_array_append(a, (const uint8_t *)s, (guint)strlen(s));
}

static void send_frame(int fd, int type, int ch, const uint8_t *p, size_t n)
{
    GByteArray *a = g_byte_array_new();
    put_u8(a, (unsigned)type);
    put_u16(a, (unsigned)ch);
    put_u32(a, (uint32_t)n);
    g_byte_array_append(a, p, (guint)n);
    put_u8(a, 0xce);
    send(fd, a->data, a->len, MSG_NOSIGNAL);
    g_byte_array_free(a, TRUE);
}

/* Method frame; args already encoded. Frees args. */
static void send_method(int fd, int ch, unsigned cls, unsigned meth, GByteArray *args)
{
    GByteArray *a = g_byte_array_new();
    put_u16(a, cls);
    put_u16(a, meth);
    if (args) {
        g_byte_array_append(a, args->data, args->len);
        g_byte_array_free(args, TRUE);
    }
    send_frame(fd, 1, ch, a->data, a->len);
    g_byte_array_free(a, TRUE);
}

static void send_close(int fd, int ch, unsigned cls, unsigned code, const char *text)
{
    GByteArray *a = g_byte_array_new();
    put_u16(a, code);
    put_short(a, text);
    put_u16(a, 0);
    put_u16(a, 0);
    send_method(fd, ch, cls, 40 + (cls == 10 ? 10 : 0), a);
}

static void deliver(int fd, const char *exchange, const char *rk, const void *body, size_t n,
                    uint64_t tag)
{
    GByteArray *a = g_byte_array_new();
    put_short(a, "ctag-peer");
    put_u64(a, tag);
    put_u8(a, 0);
    put_short(a, exchange);
    put_short(a, rk);
    send_method(fd, 1, 60, 60, a);
    GByteArray *h = g_byte_array_new();
    put_u16(h, 60);
    put_u16(h, 0);
    put_u64(h, n);
    put_u16(h, 0);
    send_frame(fd, 2, 1, h->data, h->len);
    g_byte_array_free(h, TRUE);
    send_frame(fd, 3, 1, body, n);
}

static int bound(Peer *p, const char *exchange, const char *rk)
{
    gchar *k = g_strdup_printf("%s|%s", exchange, rk);
    int hit = 0;
    g_mutex_lock(&p->mu);
    for (guint i = 0; i < p->binds->len && !hit; i++)
        hit = strcmp(g_ptr_array_index(p->binds, i), k) == 0;
    hit = hit && p->consumes > 0;
    g_mutex_unlock(&p->mu);
    g_free(k);
    return hit;
}

/* Read one expected method; returns 0 and the reader on success. */
static int expect_method(int fd, Frame *f, Rd *r, unsigned cls, unsigned meth)
{
    for (;;) {
        if (read_frame(fd, f, 3000))
            return -1;
        if (f->type == 8) { /* heartbeat */
            g_free(f->p);
            continue;
        }
        r->p = f->p;
        r->len = f->len;
        r->off = 0;
        if (f->type == 1 && rd_u16(r) == cls && rd_u16(r) == meth)
            return 0;
        g_free(f->p);
        return -1;
    }
}

static void peer_serve(Peer *p, int fd)
{
    uint8_t hdr[8];
    if (read_full(fd, hdr, 8, 3000) || memcmp(hdr, "AMQP\0\0\x09\x01", 8) != 0)
        return;
    GByteArray *a = g_byte_array_new();
    put_u8(a, 0);
    put_u8(a, 9);
    put_u32(a, 0); /* server-properties: empty table */
    put_long(a, "PLAIN");
    put_long(a, "en_US");
    send_method(fd, 0, 10, 10, a);

    Frame f;
    Rd r;
    if (expect_method(fd, &f, &r, 10, 11))
        return;
    rd_skip_table(&r);
    char *mech = rd_short(&r);
    uint32_t rl = rd_u32(&r);
    char *resp = rd_str(&r, rl);
    g_free(f.p);
    /* SASL PLAIN response: authzid NUL authcid NUL passwd */
    const char *u = memchr(resp, '\0', rl) ? resp + strlen(resp) + 1 : "";
    const char *pw = (size_t)(u - resp) < rl ? u + strlen(u) + 1 : "";
    g_mutex_lock(&p->mu);
    p->handshakes++;
    g_free(p->mechanism);
    p->mechanism = mech;
    g_free(p->user);
    p->user = g_strdup((size_t)(u - resp) <= rl ? u : "");
    g_free(p->pass);
    p->pass = g_strdup((size_t)(pw - resp) <= rl ? pw : "");
    int refuse_login = p->refuse_login;
    g_mutex_unlock(&p->mu);
    g_free(resp);
    if (refuse_login) {
        send_close(fd, 0, 10, 403, "ACCESS_REFUSED");
        g_usleep(100 * 1000); /* let the client read the close before the socket goes */
        return;
    }

    a = g_byte_array_new();
    put_u16(a, 0);       /* channel-max: no limit */
    put_u32(a, 1 << 20); /* frame-max */
    put_u16(a, 0);       /* heartbeat: client decides */
    send_method(fd, 0, 10, 30, a);
    if (expect_method(fd, &f, &r, 10, 31))
        return;
    rd_u16(&r);
    int fmax = (int)rd_u32(&r);
    int hb = (int)rd_u16(&r);
    g_free(f.p);
    if (expect_method(fd, &f, &r, 10, 40))
        return;
    char *vh = rd_short(&r);
    g_free(f.p);
    g_mutex_lock(&p->mu);
    p->frame_max = fmax;
    p->heartbeat = hb;
    g_free(p->vhost);
    p->vhost = vh;
    g_mutex_unlock(&p->mu);
    a = g_byte_array_new();
    put_short(a, "");
    send_method(fd, 0, 10, 41, a);

    if (expect_method(fd, &f, &r, 20, 10))
        return;
    g_free(f.p);
    if (p->refuse_channel) {
        send_close(fd, 1, 20, 504, "CHANNEL_ERROR");
    }
    else {
        a = g_byte_array_new();
        put_u32(a, 0);
        send_method(fd, 1, 20, 11, a);
    }

    if (p->stall) {
        while (!p->stop && !p->kick)
            g_usleep(5000);
        return;
    }
    uint64_t tag = 1;
    gint64 last_beat = g_get_monotonic_time();
    while (!p->stop && !p->kick) {
        if (p->beat && g_get_monotonic_time() - last_beat >= 300 * 1000) {
            send_frame(fd, 8, 0, (const uint8_t *)"", 0);
            last_beat = g_get_monotonic_time();
        }
        if (p->stray) {
            p->stray = 0;
            deliver(fd, "amq.topic", "peer.stray", "s", 1, tag++);
        }
        if (p->close_now) {
            p->close_now = 0;
            send_close(fd, 0, 10, 320, "CONNECTION_FORCED");
        }
        int rc = read_frame(fd, &f, 20);
        if (rc == -1)
            continue;
        if (rc == -2)
            return;
        if (f.type != 1) { /* heartbeat or stray content */
            if (f.type == 8) {
                g_mutex_lock(&p->mu);
                p->hb_seen++;
                g_mutex_unlock(&p->mu);
            }
            g_free(f.p);
            continue;
        }
        r.p = f.p;
        r.len = f.len;
        r.off = 0;
        unsigned cls = rd_u16(&r), meth = rd_u16(&r);
        if (cls == 60 && meth == 40) { /* Basic.Publish */
            rd_u16(&r);
            Msg *m = g_new0(Msg, 1);
            m->exchange = rd_short(&r);
            m->rk = rd_short(&r);
            g_free(f.p);
            Frame h;
            if (read_frame(fd, &h, 1000) || h.type != 2) {
                g_free(m->exchange);
                g_free(m->rk);
                g_free(m);
                return;
            }
            Rd hr = {h.p, h.len, 0};
            rd_u16(&hr);
            rd_u16(&hr);
            uint64_t size = rd_u64(&hr);
            unsigned flags = rd_u16(&hr);
            if (flags & 0x8000)
                m->content_type = rd_short(&hr);
            if (flags & 0x4000)
                g_free(rd_short(&hr));
            if (flags & 0x2000)
                rd_skip_table(&hr);
            if (flags & 0x1000)
                m->delivery_mode = (int)rd_u8(&hr);
            g_free(h.p);
            GByteArray *body = g_byte_array_new();
            while (body->len < size) {
                Frame bf;
                if (read_frame(fd, &bf, 1000) || bf.type != 3) {
                    g_byte_array_free(body, TRUE);
                    g_free(m->exchange);
                    g_free(m->rk);
                    g_free(m->content_type);
                    g_free(m);
                    return;
                }
                g_byte_array_append(body, bf.p, (guint)bf.len);
                g_free(bf.p);
            }
            m->body = g_byte_array_free_to_bytes(body);
            g_mutex_lock(&p->mu);
            g_ptr_array_add(p->msgs, m);
            g_mutex_unlock(&p->mu);
            if (bound(p, m->exchange, m->rk)) {
                gsize n;
                const void *d = g_bytes_get_data(m->body, &n);
                deliver(fd, m->exchange, m->rk, d, n, tag++);
            }
            continue;
        }
        if (cls == 50 && meth == 10) { /* Queue.Declare */
            g_free(f.p);
            g_mutex_lock(&p->mu);
            p->declares++;
            g_mutex_unlock(&p->mu);
            if (p->refuse_declare) {
                send_close(fd, 1, 20, 403, "ACCESS_REFUSED");
                continue;
            }
            a = g_byte_array_new();
            put_short(a, "amq.gen-peer");
            put_u32(a, 0);
            put_u32(a, 0);
            send_method(fd, 1, 50, 11, a);
            continue;
        }
        if (cls == 50 && meth == 20) { /* Queue.Bind */
            rd_u16(&r);
            g_free(rd_short(&r));
            char *ex = rd_short(&r);
            char *rk = rd_short(&r);
            g_free(f.p);
            g_mutex_lock(&p->mu);
            g_ptr_array_add(p->binds, g_strdup_printf("%s|%s", ex, rk));
            g_mutex_unlock(&p->mu);
            g_free(ex);
            g_free(rk);
            if (p->refuse_bind) {
                send_close(fd, 1, 20, 404, "NOT_FOUND");
                continue;
            }
            send_method(fd, 1, 50, 21, NULL);
            continue;
        }
        if (cls == 60 && meth == 20) { /* Basic.Consume */
            g_free(f.p);
            if (p->refuse_consume) {
                send_close(fd, 1, 20, 403, "ACCESS_REFUSED");
                continue;
            }
            g_mutex_lock(&p->mu);
            p->consumes++;
            int n = p->preload;
            g_mutex_unlock(&p->mu);
            a = g_byte_array_new();
            put_short(a, "ctag-peer");
            send_method(fd, 1, 60, 21, a);
            for (int i = 0; i < n; i++) {
                char body[16];
                int bl = snprintf(body, sizeof body, "m%d", i);
                deliver(fd, "amq.topic", "peer.preload", body, (size_t)bl, tag++);
            }
            continue;
        }
        g_free(f.p);
        if (cls == 20 && meth == 40) { /* Channel.Close */
            send_method(fd, f.channel, 20, 41, NULL);
        }
        else if (cls == 10 && meth == 50) { /* Connection.Close */
            g_mutex_lock(&p->mu);
            p->conn_closes++;
            g_mutex_unlock(&p->mu);
            send_method(fd, 0, 10, 51, NULL);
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
        shutdown(fd, SHUT_RDWR);
        close(fd);
        g_mutex_lock(&p->mu);
        p->closed++;
        g_mutex_unlock(&p->mu);
    }
    return NULL;
}

static void msg_free(gpointer d)
{
    Msg *m = d;
    g_free(m->exchange);
    g_free(m->rk);
    g_free(m->content_type);
    if (m->body)
        g_bytes_unref(m->body);
    g_free(m);
}

static Peer *peer_start(void)
{
    Peer *p = g_new0(Peer, 1);
    g_mutex_init(&p->mu);
    p->msgs = g_ptr_array_new_with_free_func(msg_free);
    p->binds = g_ptr_array_new_with_free_func(g_free);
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
    p->thr = g_thread_new("amqppeer", peer_main, p);
    return p;
}

static void peer_stop(Peer *p)
{
    p->stop = 1;
    if (p->thr)
        g_thread_join(p->thr);
    close(p->lfd);
    g_ptr_array_free(p->msgs, TRUE);
    g_ptr_array_free(p->binds, TRUE);
    g_free(p->mechanism);
    g_free(p->user);
    g_free(p->pass);
    g_free(p->vhost);
    g_mutex_clear(&p->mu);
    g_free(p);
}

static int get_int(Peer *p, int *field)
{
    g_mutex_lock(&p->mu);
    int v = *field;
    g_mutex_unlock(&p->mu);
    return v;
}

static int peer_nmsgs(Peer *p, int want, int ms)
{
    int n = 0;
    for (int i = 0; i <= ms / 5; i++) {
        g_mutex_lock(&p->mu);
        n = (int)p->msgs->len;
        g_mutex_unlock(&p->mu);
        if (n >= want)
            break;
        g_usleep(5000);
    }
    return n;
}

static Msg *peer_msg(Peer *p, int i)
{
    g_mutex_lock(&p->mu);
    Msg *m = i < (int)p->msgs->len ? g_ptr_array_index(p->msgs, i) : NULL;
    g_mutex_unlock(&p->mu);
    return m;
}

static int peer_wait(Peer *p, int *field, int want, int ms)
{
    for (int i = 0; i <= ms / 5; i++) {
        if (get_int(p, field) >= want)
            return 1;
        g_usleep(5000);
    }
    return 0;
}

/* ---------------------------------------------------------------- client-side recorders */

static NvDsMsgApiHandle g_ev_h[16];
static NvDsMsgApiEventType g_ev[16];
static int g_nev;

static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    if (g_nev < 16) {
        g_ev_h[g_nev] = h;
        g_ev[g_nev] = e;
    }
    g_nev++;
}

static int count_ev(NvDsMsgApiHandle h, NvDsMsgApiEventType e)
{
    int n = 0;
    for (int i = 0; i < g_nev && i < 16; i++)
        n += g_ev_h[i] == h && g_ev[i] == e;
    return n;
}

typedef struct Got {
    int n;
    char topic[128];
    char body[64];
} Got;

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int len, char *topic, void *user)
{
    Got *g = user;
    if (flag != NVDS_MSGAPI_OK)
        return;
    g->n++;
    g_strlcpy(g->topic, topic ? topic : "", sizeof g->topic);
    int n = MIN(len, (int)sizeof g->body - 1);
    if (msg && n > 0)
        memcpy(g->body, msg, (size_t)n);
    g->body[n > 0 ? n : 0] = '\0';
}

static void pump_until(NvDsMsgApiHandle h, const int *flag, int want, int ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end && (!flag || *flag < want)) {
        nvds_msgapi_do_work(h);
        g_usleep(2000);
    }
}

static const uint8_t k_body[] = {'a', 'm', 'q', 'p', 0x00, 0xfe, '9'};

/* ---------------------------------------------------------------- transport tests */

static void test_session(void)
{
    Peer *p = peer_start();
    clear_env();
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;alice;s3cret", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "session: connect");
    if (!h)
        goto out;
    CHECK(g_nev == 1 && count_ev(h, NVDS_MSGAPI_EVT_SUCCESS) == 1,
          "session: connect_cb(handle, SUCCESS) once");
    g_mutex_lock(&p->mu);
    CHECK(p->mechanism && strcmp(p->mechanism, "PLAIN") == 0, "session: SASL PLAIN");
    CHECK(p->user && strcmp(p->user, "alice") == 0 && p->pass && strcmp(p->pass, "s3cret") == 0,
          "session: connection-string credentials in the PLAIN response");
    CHECK(p->vhost && strcmp(p->vhost, "/") == 0, "session: default vhost \"/\"");
    CHECK(p->frame_max == 131072, "session: default amqp-framesize 131072 in Tune-Ok");
    CHECK(p->heartbeat == 0, "session: default amqp-heartbeat 0 in Tune-Ok");
    g_mutex_unlock(&p->mu);

    /* do_work before any subscription does nothing and does not block. */
    nvds_msgapi_do_work(h);

    CHECK(nvds_msgapi_send(h, (char *)"peer.one", k_body, sizeof k_body) == NVDS_MSGAPI_OK,
          "session: send");
    CHECK(nvds_msgapi_send(h, NULL, k_body, sizeof k_body) == NVDS_MSGAPI_OK,
          "session: send without a topic");
    CHECK(peer_nmsgs(p, 2, 2000) == 2, "session: two Basic.Publish received");
    Msg *m = peer_msg(p, 0);
    CHECK(m && strcmp(m->exchange, "amq.topic") == 0 && strcmp(m->rk, "peer.one") == 0,
          "session: default exchange amq.topic, topic as routing key");
    CHECK(m && g_bytes_get_size(m->body) == sizeof k_body &&
              memcmp(g_bytes_get_data(m->body, NULL), k_body, sizeof k_body) == 0,
          "session: body byte-exact");
    m = peer_msg(p, 1);
    CHECK(m && strcmp(m->rk, "deepstream_topic") == 0,
          "session: no topic routes with the default topic deepstream_topic");

    Got g;
    memset(&g, 0, sizeof g);
    char *topics[] = {(char *)"peer.sub", (char *)"peer.sub2"};
    CHECK(nvds_msgapi_subscribe(h, topics, 2, on_msg, &g) == NVDS_MSGAPI_OK, "session: subscribe");
    g_mutex_lock(&p->mu);
    CHECK(p->declares == 1 && p->binds->len == 2 && p->consumes == 1,
          "session: one queue, bound to both topics, one consumer");
    CHECK(p->binds->len == 2 && strcmp(g_ptr_array_index(p->binds, 0), "amq.topic|peer.sub") == 0,
          "session: queue bound on the exchange with the topic as key");
    g_mutex_unlock(&p->mu);
    CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
          "session: second subscribe is an error (one subscription per connection)");

    CHECK(nvds_msgapi_send(h, (char *)"peer.sub2", k_body, sizeof k_body) == NVDS_MSGAPI_OK,
          "session: send to a subscribed topic");
    pump_until(h, &g.n, 1, 2000);
    CHECK(g.n == 1 && strcmp(g.topic, "peer.sub2") == 0 && memcmp(g.body, k_body, 4) == 0,
          "session: delivery reaches the callback with the routing key as topic");

    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "session: disconnect");
    CHECK(peer_wait(p, &p->conn_closes, 1, 2000), "session: Connection.Close on disconnect");
    CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0, "session: no SERVICE_DOWN");
out:
    g_free(conn);
    peer_stop(p);
}

/* nvds_msgapi_connect honours the DS config file (hostname, port, credentials, ...). */
static void test_cfg_via_public_api(void)
{
    Peer *p = peer_start();
    clear_env();
    gchar *body = g_strdup_printf("[message-broker]\nhostname = 127.0.0.1\nport = %d\n"
                                  "username = cfguser\npassword = cfgpass\n"
                                  "exchange = ms.exchange\ntopic = ms.topic\n"
                                  "amqp-framesize = 65536\namqp-heartbeat = 30\n",
                                  p->port);
    gchar *cfg = write_cfg("public.txt", body);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)"amqp:", on_connect, cfg);
    CHECK(h != NULL, "cfg: connect with everything from the config file");
    if (h) {
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SUCCESS) == 1, "cfg: SUCCESS");
        g_mutex_lock(&p->mu);
        CHECK(p->user && strcmp(p->user, "cfguser") == 0 && p->pass &&
                  strcmp(p->pass, "cfgpass") == 0,
              "cfg: config-file credentials");
        CHECK(p->frame_max == 65536, "cfg: amqp-framesize in Tune-Ok");
        CHECK(p->heartbeat == 30, "cfg: amqp-heartbeat in Tune-Ok");
        g_mutex_unlock(&p->mu);
        CHECK(nvds_msgapi_send(h, NULL, k_body, sizeof k_body) == NVDS_MSGAPI_OK, "cfg: send");
        CHECK(peer_nmsgs(p, 1, 2000) == 1, "cfg: publish received");
        Msg *m = peer_msg(p, 0);
        CHECK(m && strcmp(m->exchange, "ms.exchange") == 0 && strcmp(m->rk, "ms.topic") == 0,
              "cfg: config-file exchange and topic");
        nvds_msgapi_disconnect(h);
    }

    /* DS host;port form with the credentials from the config file. */
    g_free(body);
    gchar *cred = write_cfg("cred.txt", "[message-broker]\nusername = bob\npassword = bobpw\n");
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d", p->port);
    h = nvds_msgapi_connect(conn, NULL, cred);
    CHECK(h != NULL, "cfg: host;port + config-file credentials connects");
    g_mutex_lock(&p->mu);
    CHECK(h && p->user && strcmp(p->user, "bob") == 0, "cfg: host;port user from the cfg");
    g_mutex_unlock(&p->mu);
    if (h)
        nvds_msgapi_disconnect(h);

    /* amqp:// URI: userinfo and vhost reach the broker. */
    gchar *uri = g_strdup_printf("amqp://uri%%40user:uripw@127.0.0.1:%d/prod", p->port);
    h = nvds_msgapi_connect(uri, NULL, NULL);
    CHECK(h != NULL, "uri: connect");
    g_mutex_lock(&p->mu);
    CHECK(h && p->user && strcmp(p->user, "uri@user") == 0 && p->pass &&
              strcmp(p->pass, "uripw") == 0,
          "uri: decoded userinfo in the PLAIN response");
    CHECK(h && p->vhost && strcmp(p->vhost, "prod") == 0, "uri: vhost in Connection.Open");
    g_mutex_unlock(&p->mu);
    if (h)
        nvds_msgapi_disconnect(h);

    g_free(uri);
    g_free(conn);
    g_free(cred);
    g_free(cfg);
    peer_stop(p);
}

static void test_refusals(void)
{
    Peer *p = peer_start();
    clear_env();
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;wrong", p->port);

    p->refuse_login = 1;
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "login refused: NULL");
    CHECK(g_nev == 1 && count_ev(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "login refused: one SERVICE_DOWN with a NULL handle");
    p->refuse_login = 0;

    p->refuse_channel = 1;
    g_nev = 0;
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "channel refused: NULL");
    CHECK(g_nev == 1 && count_ev(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "channel refused: one SERVICE_DOWN with a NULL handle");
    p->refuse_channel = 0;

    char *topics[] = {(char *)"peer.x"};
    struct {
        int *knob;
        const char *what;
    } cases[] = {{&p->refuse_declare, "queue declare refused: subscribe fails"},
                 {&p->refuse_bind, "queue bind refused: subscribe fails"},
                 {&p->refuse_consume, "consume refused: subscribe fails"}};
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        *cases[i].knob = 1;
        NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
        CHECK(h != NULL, "refusal case: connect");
        if (h) {
            Got g;
            CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
                  cases[i].what);
            nvds_msgapi_disconnect(h);
        }
        *cases[i].knob = 0;
    }
    g_free(conn);
    peer_stop(p);
}

/* The broker goes away: send fails and connect_cb reports SERVICE_DOWN. */
static void test_broker_loss(void)
{
    Peer *p = peer_start();
    clear_env();
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "loss: connect");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer.loss"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK, "loss: subscribe");
        p->kick = 1;
        peer_wait(p, &p->closed, 1, 2000);
        pump_until(h, NULL, 0, 100); /* do_work on a closed socket must not hang or call back */
        CHECK(g.n == 0, "loss: no message callbacks after the broker left");
        NvDsMsgApiErrorType e = NVDS_MSGAPI_OK;
        for (int i = 0; i < 20 && e == NVDS_MSGAPI_OK; i++) {
            e = nvds_msgapi_send(h, (char *)"peer.loss", k_body, sizeof k_body);
            g_usleep(10000);
        }
        CHECK(e == NVDS_MSGAPI_ERR, "loss: send fails once the connection is gone");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) >= 1, "loss: SERVICE_DOWN reported");
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "loss: disconnect");
    }
    g_free(conn);
    peer_stop(p);
}

/* A burst larger than one do_work slice is delivered completely over later calls. */
static void test_burst(void)
{
    Peer *p = peer_start();
    p->preload = 25;
    clear_env();
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "burst: connect");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer.preload"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK,
              "burst: subscribe");
        pump_until(h, &g.n, 25, 3000);
        CHECK(g.n == 25, "burst: all 25 deliveries reach the callback");
        CHECK(strcmp(g.body, "m24") == 0 && strcmp(g.topic, "peer.preload") == 0,
              "burst: in order, routing key as topic");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}

static void test_args(void)
{
    char *topics[] = {(char *)"t", NULL};
    CHECK(msgapi_amqp_send(NULL, (char *)"t", k_body, 1) == NVDS_MSGAPI_ERR, "args: send NULL h");
    CHECK(msgapi_amqp_subscribe(NULL, topics, 1, on_msg, NULL) == NVDS_MSGAPI_ERR,
          "args: subscribe NULL h");
    msgapi_amqp_do_work(NULL);
    CHECK(msgapi_amqp_disconnect(NULL) == NVDS_MSGAPI_ERR, "args: disconnect NULL h");

    Peer *p = peer_start();
    clear_env();
    gchar *conn = g_strdup_printf("127.0.0.1;%d;u;p", p->port);
    NvDsMsgApiHandle h = msgapi_amqp_connect(conn, NULL);
    CHECK(h != NULL, "args: adapter entry point takes the DS string without a scheme");
    if (h) {
        Got g;
        CHECK(nvds_msgapi_send(h, (char *)"t", NULL, 4) == NVDS_MSGAPI_ERR, "args: NULL payload");
        CHECK(nvds_msgapi_subscribe(h, NULL, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "args: NULL topic list");
        CHECK(nvds_msgapi_subscribe(h, topics, 0, on_msg, &g) == NVDS_MSGAPI_ERR,
              "args: zero topics");
        CHECK(nvds_msgapi_subscribe(h, topics, 1, NULL, &g) == NVDS_MSGAPI_ERR,
              "args: NULL callback");
        CHECK(nvds_msgapi_subscribe(h, topics, 2, on_msg, &g) == NVDS_MSGAPI_ERR,
              "args: NULL topic entry");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}

/* librabbitmq failures. nvds_msgapi.h: a lost broker connection is reported through
 * connect_cb as NVDS_MSGAPI_EVT_SERVICE_DOWN; any failed call returns NVDS_MSGAPI_ERR. */
static void test_library_faults(void)
{
    static const int lost[] = {AMQP_STATUS_SOCKET_CLOSED, AMQP_STATUS_HEARTBEAT_TIMEOUT,
                               AMQP_STATUS_CONNECTION_CLOSED, AMQP_STATUS_SOCKET_ERROR};
    Peer *p = peer_start();
    p->preload = 1;
    clear_env();
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "faults: connect");
    if (h) {
        for (size_t i = 0; i < G_N_ELEMENTS(lost); i++) {
            g_fake_publish_status = lost[i];
            CHECK(nvds_msgapi_send(h, (char *)"peer.f", k_body, sizeof k_body) == NVDS_MSGAPI_ERR,
                  "faults: send on a lost connection fails");
            CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == (int)i + 1,
                  "faults: each lost-connection status reports SERVICE_DOWN");
        }
        g_fake_publish_status = AMQP_STATUS_TABLE_TOO_BIG;
        CHECK(nvds_msgapi_send(h, (char *)"peer.f", k_body, sizeof k_body) == NVDS_MSGAPI_ERR,
              "faults: a publish refused for another reason fails");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == (int)G_N_ELEMENTS(lost),
              "faults: ... without reporting the service down");
        g_fake_publish_status = 0;
        CHECK(nvds_msgapi_send(h, (char *)"peer.f", k_body, sizeof k_body) == NVDS_MSGAPI_OK,
              "faults: the connection is usable again");

        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer.preload"};
        g_fake_dup_fails = 1;
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "faults: subscribe fails when the queue name cannot be copied");
        g_fake_dup_fails = 0;
        nvds_msgapi_disconnect(h);
    }

    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "faults: second connect");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer.preload"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK,
              "faults: subscribe");
        g_fake_no_sockfd = 1;
        pump_until(h, NULL, 0, 100);
        CHECK(g.n == 0, "faults: do_work without a socket returns without callbacks");
        g_fake_no_sockfd = 0;
        pump_until(h, &g.n, 1, 2000);
        CHECK(g.n == 1, "faults: the buffered delivery arrives once the socket is back");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    peer_stop(p);
}

/* ------------------------------------------------------------- amqp-heartbeat contract */
/* DS 9.1 AMQP README: amqp-heartbeat > 0 is the number of seconds between heartbeat
 * frames; after 2 missed frames the peer is considered unreachable. AMQP 0-9-1 section
 * 4.2.7: either peer that sees no traffic for two heartbeat intervals closes the
 * connection without a handshake. nvds_msgapi.h: a lost connection is reported through
 * connect_cb as NVDS_MSGAPI_EVT_SERVICE_DOWN and failed calls return NVDS_MSGAPI_ERR. */

typedef struct Flood {
    NvDsMsgApiHandle h;
    volatile int done;
    NvDsMsgApiErrorType last;
    int sent;
} Flood;

static gpointer flood_main(gpointer data)
{
    Flood *fl = data;
    size_t n = 256 * 1024;
    uint8_t *big = g_malloc0(n);
    fl->last = NVDS_MSGAPI_OK;
    for (int i = 0; i < 400 && fl->last == NVDS_MSGAPI_OK; i++) {
        fl->last = nvds_msgapi_send(fl->h, (char *)"peer.hb", big, n);
        fl->sent++;
    }
    g_free(big);
    fl->done = 1;
    return NULL;
}

/* The broker stays connected but neither reads nor sends: a send must fail within about
 * two heartbeat intervals instead of blocking for ever, and the connection is reported down. */
static void test_heartbeat_stalled_broker(void)
{
    Peer *p = peer_start();
    p->stall = 1;
    clear_env();
    gchar *cfg = write_cfg("hb-stall.txt", "[message-broker]\namqp-heartbeat = 1\n");
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "hb stall: connect");
    if (h) {
        Flood fl = {.h = h};
        gint64 t0 = g_get_monotonic_time();
        GThread *t = g_thread_new("flood", flood_main, &fl);
        while (!fl.done && g_get_monotonic_time() - t0 < 10 * G_USEC_PER_SEC)
            g_usleep(10000);
        int bounded = fl.done;
        CHECK(bounded, "hb stall: send to a hung broker returns within the heartbeat timeout");
        if (!bounded)
            p->kick = 1; /* unblock the sender so the test can finish */
        g_thread_join(t);
        CHECK(fl.last == NVDS_MSGAPI_ERR, "hb stall: the blocked send fails");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) >= 1, "hb stall: SERVICE_DOWN reported");
        CHECK(nvds_msgapi_send(h, (char *)"peer.hb", k_body, sizeof k_body) == NVDS_MSGAPI_ERR,
              "hb stall: later sends fail fast");
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "hb stall: disconnect");
    }
    g_free(conn);
    g_free(cfg);
    peer_stop(p);
}

/* An idle connection driven only by do_work keeps sending heartbeats, so a live broker
 * does not drop it; the broker's own heartbeats keep it up on our side. */
static void test_heartbeat_idle_keepalive(void)
{
    Peer *p = peer_start();
    p->beat = 1;
    clear_env();
    gchar *cfg = write_cfg("hb-idle.txt", "[message-broker]\namqp-heartbeat = 1\n");
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "hb idle: connect");
    if (h) {
        pump_until(h, NULL, 0, 2600);
        CHECK(get_int(p, &p->hb_seen) >= 1, "hb idle: do_work sends heartbeats while idle");
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0,
              "hb idle: a broker that sends heartbeats is not reported down");
        CHECK(nvds_msgapi_send(h, (char *)"peer.idle", k_body, sizeof k_body) == NVDS_MSGAPI_OK,
              "hb idle: send still works");
        CHECK(peer_nmsgs(p, 1, 2000) == 1, "hb idle: publish received");
        nvds_msgapi_disconnect(h);
    }

    /* Subscribed: deliveries still arrive while heartbeats are serviced. */
    h = nvds_msgapi_connect(conn, NULL, cfg);
    CHECK(h != NULL, "hb idle sub: connect");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer.hbsub"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK,
              "hb idle sub: subscribe");
        CHECK(nvds_msgapi_send(h, (char *)"peer.hbsub", k_body, sizeof k_body) == NVDS_MSGAPI_OK,
              "hb idle sub: send");
        pump_until(h, &g.n, 1, 2000);
        CHECK(g.n == 1 && strcmp(g.topic, "peer.hbsub") == 0, "hb idle sub: delivery arrives");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    g_free(cfg);
    peer_stop(p);
}

/* The broker reads but stops sending heartbeats: do_work reports the connection down
 * after two missed intervals, without waiting for the application to send. */
static void test_heartbeat_silent_broker(void)
{
    Peer *p = peer_start();
    clear_env();
    gchar *cfg = write_cfg("hb-silent.txt", "[message-broker]\namqp-heartbeat = 1\n");
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    g_nev = 0;
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h != NULL, "hb silent: connect");
    if (h) {
        int down = 0;
        gint64 end = g_get_monotonic_time() + 4 * G_USEC_PER_SEC;
        while (g_get_monotonic_time() < end && !down) {
            nvds_msgapi_do_work(h);
            down = count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN);
            g_usleep(5000);
        }
        CHECK(down == 1, "hb silent: do_work reports SERVICE_DOWN once");
        pump_until(h, NULL, 0, 50);
        CHECK(count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "hb silent: ... and not again on later do_work calls");
        CHECK(nvds_msgapi_send(h, (char *)"peer.silent", k_body, sizeof k_body) == NVDS_MSGAPI_ERR,
              "hb silent: send fails after the heartbeat timeout");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    g_free(cfg);
    peer_stop(p);
}

/* The broker closes the connection (Connection.Close) while the client is idle or
 * consuming: do_work reports SERVICE_DOWN instead of stalling on the unexpected frame. */
static void test_broker_close_frame(void)
{
    Peer *p = peer_start();
    p->beat = 1;
    clear_env();
    gchar *cfg = write_cfg("hb-close.txt", "[message-broker]\namqp-heartbeat = 1\n");
    gchar *conn = g_strdup_printf("amqp:127.0.0.1;%d;u;p", p->port);
    for (int sub = 0; sub < 2; sub++) {
        g_nev = 0;
        NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, cfg);
        CHECK(h != NULL, "close frame: connect");
        if (!h)
            continue;
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"peer.close"};
        if (sub)
            CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK,
                  "close frame: subscribe");
        if (!sub) {
            /* A frame an unsubscribed client has no use for is dropped. */
            p->stray = 1;
            pump_until(h, NULL, 0, 300);
            CHECK(p->stray == 0 && count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0,
                  "stray frame: dropped without reporting the connection down");
        }
        p->close_now = 1;
        int down = 0;
        gint64 end = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
        while (g_get_monotonic_time() < end && !down) {
            nvds_msgapi_do_work(h);
            down = count_ev(h, NVDS_MSGAPI_EVT_SERVICE_DOWN);
            g_usleep(5000);
        }
        CHECK(down == 1, sub ? "close frame: SERVICE_DOWN while consuming"
                             : "close frame: SERVICE_DOWN while idle");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    g_free(cfg);
    peer_stop(p);
}
#endif /* MAINSTREAM_HAVE_RABBITMQ */

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    g_dir = g_dir_make_tmp("nvmsg-amqp-peer-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
    test_public_signature();
    test_uri_vhost();
#ifdef MAINSTREAM_HAVE_RABBITMQ
    test_session();
    test_cfg_via_public_api();
    test_refusals();
    test_broker_loss();
    test_burst();
    test_args();
    test_library_faults();
    test_heartbeat_stalled_broker();
    test_heartbeat_idle_keepalive();
    test_heartbeat_silent_broker();
    test_broker_close_frame();
#else
    printf("SKIP amqp peer transport (librabbitmq not in this build)\n");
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
    printf("nvmsgbroker amqp peer: ok\n");
    return 0;
}
