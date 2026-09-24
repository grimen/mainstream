/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MQTT adapter behaviour through the public nvds_msgapi_* entry points (#374).
 * Contract: DS 9.1 MQTT protocol adaptor (Apache README, cfg_mqtt.txt,
 * nvds_mqtt_proto.cpp under src/utils/nvds_msgapi/mqtt_protocol_adaptor/) and
 * includes/nvds_msgapi.h. Uses only the public API, so it builds on any base.
 *
 *   offline  no broker: config errors fail connect without a connect_cb event;
 *            an unreachable broker reports SERVICE_DOWN once with a NULL handle.
 *   live     starts user-space mosquitto brokers on 127.0.0.1 / ephemeral ports:
 *            connect_cb SUCCESS, one subscription per handle, send_async callbacks
 *            and argument checks, legacy host;port;topic default topic, cfg
 *            client-id, cfg / env / URI credentials against a password_file broker,
 *            TLS (enable-tls + tls-cafile), loop-timeout in do_work, SERVICE_DOWN
 *            on broker loss, callbacks for sends pending at disconnect.
 *            SKIP (exit 0) without libmosquitto or a mosquitto binary; the auth /
 *            TLS parts note and skip without mosquitto_passwd / openssl.
 *
 * CTest SKIP_REGULAR_EXPRESSION is ^SKIP.
 */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvds_msgapi.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

/* ---- connect_cb recorder (the callback has no user pointer) ---- */
#define MAX_EVENTS 64
typedef struct Event {
    NvDsMsgApiHandle h;
    NvDsMsgApiEventType evt;
} Event;
static Event g_events[MAX_EVENTS];
static int g_nevents;

static void on_connect(NvDsMsgApiHandle h, NvDsMsgApiEventType evt)
{
    if (g_nevents < MAX_EVENTS) {
        g_events[g_nevents].h = h;
        g_events[g_nevents].evt = evt;
    }
    g_nevents++;
}

static void reset_events(void)
{
    g_nevents = 0;
}

static int count_events(NvDsMsgApiHandle h, NvDsMsgApiEventType evt)
{
    int n = 0;
    for (int i = 0; i < g_nevents && i < MAX_EVENTS; i++)
        if (g_events[i].h == h && g_events[i].evt == evt)
            n++;
    return n;
}

static gchar *write_cfg(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    if (!g_file_set_contents(path, body, -1, NULL)) {
        fprintf(stderr, "FAIL cannot write %s\n", path);
        g_fail++;
    }
    return path;
}

static int ephemeral_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return -1;
    }
    socklen_t n = sizeof addr;
    if (getsockname(fd, (struct sockaddr *)&addr, &n) != 0) {
        close(fd);
        return -1;
    }
    close(fd);
    return ntohs(addr.sin_port);
}

static void rm_dir(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    if (d) {
        const gchar *n;
        while ((n = g_dir_read_name(d))) {
            gchar *p = g_build_filename(dir, n, NULL);
            if (g_file_test(p, G_FILE_TEST_IS_DIR))
                rm_dir(p);
            else
                g_unlink(p);
            g_free(p);
        }
        g_dir_close(d);
    }
    g_rmdir(dir);
}

/* ---- offline: no broker ---- */
static void run_offline(void)
{
    int closed = ephemeral_port();
    CHECK(closed > 0, "ephemeral port");
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", closed);

#ifdef MAINSTREAM_HAVE_MOSQUITTO
    /* Config errors: NULL handle, and no connect attempt / connect_cb event (DS). */
    reset_events();
    CHECK(nvds_msgapi_connect((char *)"mqtt:127.0.0.1;1883;user;pass", on_connect, NULL) == NULL,
          "host;port;user;pass is not a DS MQTT connection string");
    CHECK(g_nevents == 0, "invalid connection string: no connect_cb event");

    gchar *noca = write_cfg("noca.txt", "[message-broker]\nenable-tls = 1\n");
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, noca) == NULL, "enable-tls without CA fails");
    CHECK(g_nevents == 0, "enable-tls without CA: config error, no connect attempt");

    gchar *badca = write_cfg("badca.txt", "[message-broker]\nenable-tls = 1\n"
                                          "tls-cafile = /nonexistent/mainstream-ca.crt\n");
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, badca) == NULL, "missing tls-cafile fails");
    CHECK(g_nevents == 0, "missing tls-cafile: TLS setup error, no connect attempt");

    gchar *missing = g_build_filename(g_dir, "no-such-cfg.txt", NULL);
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, missing) == NULL, "unreadable cfg fails");
    CHECK(g_nevents == 0, "unreadable cfg: no connect attempt");

    /* Transport failure: SERVICE_DOWN exactly once, never with a handle that is freed. */
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "closed port fails");
    CHECK(g_nevents == 1 && count_events(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "closed port: one SERVICE_DOWN with a NULL handle");

    g_free(noca);
    g_free(badca);
    g_free(missing);
    printf("mqtt offline: ok (libmosquitto)\n");
#else
    gchar *cfg = write_cfg("plain.txt", "[message-broker]\n");
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, cfg) == NULL,
          "mqtt: without libmosquitto does not fake a connection");
    CHECK(g_nevents == 1 && count_events(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "mqtt: without libmosquitto reports SERVICE_DOWN");
    g_free(cfg);
    printf("mqtt offline: libmosquitto not in this build; transport checks not run\n");
#endif
    g_free(conn);
}

#ifdef MAINSTREAM_HAVE_MOSQUITTO
static int exists_exe(const char *p)
{
    return p && p[0] && access(p, X_OK) == 0;
}

static char *find_exe(const char *env_name, const char *name, const char *const *common)
{
    const char *env = env_name ? getenv(env_name) : NULL;
    if (env && env[0] && exists_exe(env))
        return g_strdup(env);
    gchar *p = g_find_program_in_path(name);
    if (p)
        return p;
    for (int i = 0; common && common[i]; i++)
        if (exists_exe(common[i]))
            return g_strdup(common[i]);
    return NULL;
}

/* Run argv quietly; returns the exit status, -1 on spawn failure. */
static int run_quiet(char **argv)
{
    gint status = -1;
    GError *err = NULL;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL, &status, &err)) {
        g_clear_error(&err);
        return -1;
    }
    return g_spawn_check_wait_status(status, NULL) ? 0 : 1;
}

static int tcp_up(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int ok = connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0;
    close(fd);
    return ok;
}

typedef struct Broker {
    pid_t pid;
    int port;
    gchar *dir;
    gchar *log;
} Broker;

static char *g_mosquitto;

/* Start mosquitto with `extra` config lines for its listener. 0 on success. */
static int broker_start(Broker *b, const char *name, const char *extra)
{
    memset(b, 0, sizeof *b);
    b->dir = g_build_filename(g_dir, name, NULL);
    g_mkdir_with_parents(b->dir, 0700);
    b->log = g_build_filename(b->dir, "mosquitto.log", NULL);
    b->port = ephemeral_port();
    if (b->port <= 0)
        return -1;
    gchar *conf = g_build_filename(b->dir, "mosquitto.conf", NULL);
    /* As root, mosquitto drops to user "mosquitto", which cannot read our 0700 temp dir. */
    gchar *body = g_strdup_printf("%slistener %d 127.0.0.1\n%s"
                                  "persistence false\n"
                                  "log_dest file %s\n"
                                  "log_type all\n",
                                  geteuid() == 0 ? "user root\n" : "", b->port, extra, b->log);
    g_file_set_contents(conf, body, -1, NULL);
    g_free(body);

    pid_t pid = fork();
    if (pid < 0) {
        g_free(conf);
        return -1;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) {
            dup2(nul, STDOUT_FILENO);
            dup2(nul, STDERR_FILENO);
        }
        execl(g_mosquitto, g_mosquitto, "-c", conf, (char *)NULL);
        _exit(127);
    }
    g_free(conf);
    b->pid = pid;
    for (int i = 0; i < 100; i++) {
        if (tcp_up(b->port))
            return 0;
        if (waitpid(pid, NULL, WNOHANG) == pid) {
            b->pid = 0;
            return -1;
        }
        usleep(50 * 1000);
    }
    return -1;
}

static void broker_stop(Broker *b)
{
    if (b->pid > 0) {
        kill(b->pid, SIGTERM);
        int done = 0;
        for (int i = 0; i < 40 && !done; i++) {
            if (waitpid(b->pid, NULL, WNOHANG) == b->pid)
                done = 1;
            else
                usleep(50 * 1000);
        }
        if (!done) {
            kill(b->pid, SIGKILL);
            waitpid(b->pid, NULL, 0);
        }
    }
    b->pid = 0;
    g_free(b->dir);
    g_free(b->log);
    b->dir = NULL;
    b->log = NULL;
}

static int log_contains(const Broker *b, const char *needle)
{
    for (int i = 0; i < 40; i++) {
        gchar *text = NULL;
        if (g_file_get_contents(b->log, &text, NULL, NULL) && strstr(text, needle)) {
            g_free(text);
            return 1;
        }
        g_free(text);
        usleep(50 * 1000);
    }
    return 0;
}

/* ---- subscription / send recorders ---- */
typedef struct Got {
    int n;
    uint8_t buf[64];
    int len;
    char topic[128];
    NvDsMsgApiErrorType flag;
} Got;

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    Got *g = (Got *)user;
    g->flag = flag;
    g->n++;
    g->len = msg_len < (int)sizeof g->buf ? msg_len : (int)sizeof g->buf;
    if (msg && g->len > 0)
        memcpy(g->buf, msg, (size_t)g->len);
    g_strlcpy(g->topic, topic ? topic : "", sizeof g->topic);
}

typedef struct Sent {
    int n;
    int n_ok;
    int n_err;
} Sent;

static void on_sent(void *user, NvDsMsgApiErrorType flag)
{
    Sent *s = (Sent *)user;
    s->n++;
    if (flag == NVDS_MSGAPI_OK)
        s->n_ok++;
    else
        s->n_err++;
}

static const uint8_t k_payload[] = {'m', 'q', 't', 't', 0x00, 0x7f, 0xff, '3', '7', '4'};

static int got_payload(const Got *g, const char *topic)
{
    return g->n >= 1 && g->flag == NVDS_MSGAPI_OK && g->len == (int)sizeof k_payload &&
           memcmp(g->buf, k_payload, sizeof k_payload) == 0 && strcmp(g->topic, topic) == 0;
}

static gint64 now_ms(void)
{
    return g_get_monotonic_time() / 1000;
}

/* do_work until *flag >= want or ms elapse. */
static void pump_until(NvDsMsgApiHandle h, const int *flag, int want, int ms)
{
    gint64 end = now_ms() + ms;
    while (now_ms() < end && (!flag || *flag < want)) {
        nvds_msgapi_do_work(h);
        usleep(5 * 1000);
    }
}

static void live_basic(void)
{
    Broker b;
    if (broker_start(&b, "basic", "allow_anonymous true\n") != 0) {
        CHECK(0, "basic broker start");
        broker_stop(&b);
        return;
    }
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", b.port);

    reset_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "connect to a live broker");
    if (!h) {
        g_free(conn);
        broker_stop(&b);
        return;
    }
    pump_until(h, &g_nevents, 1, 2000);
    CHECK(count_events(h, NVDS_MSGAPI_EVT_SUCCESS) == 1 && g_nevents == 1,
          "connect_cb(handle, SUCCESS) exactly once");

    Got g;
    memset(&g, 0, sizeof g);
    char *topics[] = {(char *)"ms374/basic"};
    char *topics2[] = {(char *)"ms374/other"};
    CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK, "subscribe");
    CHECK(nvds_msgapi_subscribe(h, topics2, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
          "second subscribe on a handle is an error (DS: one subscription)");

    Sent s;
    memset(&s, 0, sizeof s);
    CHECK(nvds_msgapi_send_async(h, (char *)"ms374/basic", k_payload, sizeof k_payload, on_sent,
                                 &s) == NVDS_MSGAPI_OK,
          "send_async queued");
    pump_until(h, &g.n, 1, 3000);
    pump_until(h, &s.n, 1, 1000);
    CHECK(s.n == 1 && s.n_ok == 1, "send_async callback exactly once with OK");
    CHECK(got_payload(&g, "ms374/basic"), "send_async payload delivered byte-exact");

    /* DS argument checks: ERR and no callback. */
    int before = s.n;
    CHECK(nvds_msgapi_send_async(h, NULL, k_payload, sizeof k_payload, on_sent, &s) ==
              NVDS_MSGAPI_ERR,
          "send_async without a topic (none configured) is an error");
    CHECK(nvds_msgapi_send_async(h, (char *)"ms374/basic", k_payload, 0, on_sent, &s) ==
              NVDS_MSGAPI_ERR,
          "send_async with nbuf 0 is an error");
    CHECK(nvds_msgapi_send_async(h, (char *)"ms374/basic", NULL, 4, on_sent, &s) == NVDS_MSGAPI_ERR,
          "send_async with a NULL payload is an error");
    CHECK(nvds_msgapi_send_async(h, (char *)"ms374/#", k_payload, sizeof k_payload, on_sent, &s) ==
              NVDS_MSGAPI_ERR,
          "send_async to a wildcard topic is an error");
    CHECK(nvds_msgapi_send(h, NULL, k_payload, sizeof k_payload) == NVDS_MSGAPI_ERR,
          "send without a topic (none configured) is an error");
    pump_until(h, NULL, 0, 200);
    CHECK(s.n == before, "rejected sends never call back");

    /* mainstream extension: synchronous send still works (DS returns ERR). */
    memset(&g, 0, sizeof g);
    CHECK(nvds_msgapi_send(h, (char *)"ms374/basic", k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
          "sync send");
    pump_until(h, &g.n, 1, 3000);
    CHECK(got_payload(&g, "ms374/basic"), "sync send payload delivered");

    CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect");

    /* An invalid subscription filter is refused. */
    NvDsMsgApiHandle h2 = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h2 != NULL, "second connect");
    if (h2) {
        char *bad[] = {(char *)"ms374/#/x"};
        CHECK(nvds_msgapi_subscribe(h2, bad, 1, on_msg, &g) == NVDS_MSGAPI_ERR,
              "invalid topic filter is an error");
        nvds_msgapi_disconnect(h2);
    }

    /* Every accepted send_async gets exactly one callback by the time disconnect returns. */
    NvDsMsgApiHandle h3 = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h3 != NULL, "third connect");
    if (h3) {
        memset(&s, 0, sizeof s);
        int queued = 0;
        for (int i = 0; i < 5; i++)
            queued += nvds_msgapi_send_async(h3, (char *)"ms374/pending", k_payload,
                                             sizeof k_payload, on_sent, &s) == NVDS_MSGAPI_OK;
        CHECK(queued == 5, "five send_async queued");
        CHECK(nvds_msgapi_disconnect(h3) == NVDS_MSGAPI_OK, "disconnect with sends pending");
        CHECK(s.n == queued, "each queued send_async called back once by disconnect");
    }

    g_free(conn);
    broker_stop(&b);
}

static void live_legacy_topic(void)
{
    Broker b;
    if (broker_start(&b, "legacy", "allow_anonymous true\n") != 0) {
        CHECK(0, "legacy broker start");
        broker_stop(&b);
        return;
    }
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d;ms374/legacy", b.port);
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "connect with host;port;topic");
    if (h) {
        Got g;
        memset(&g, 0, sizeof g);
        char *topics[] = {(char *)"ms374/legacy"};
        CHECK(nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) == NVDS_MSGAPI_OK, "subscribe");
        CHECK(nvds_msgapi_send(h, NULL, k_payload, sizeof k_payload) == NVDS_MSGAPI_OK,
              "send without a topic uses the connection-string topic");
        pump_until(h, &g.n, 1, 3000);
        CHECK(got_payload(&g, "ms374/legacy"), "delivered on the connection-string topic");

        Sent s;
        memset(&s, 0, sizeof s);
        memset(&g, 0, sizeof g);
        CHECK(nvds_msgapi_send_async(h, (char *)"", k_payload, sizeof k_payload, on_sent, &s) ==
                  NVDS_MSGAPI_OK,
              "send_async with an empty topic uses the connection-string topic");
        pump_until(h, &g.n, 1, 3000);
        pump_until(h, &s.n, 1, 1000);
        CHECK(s.n_ok == 1 && got_payload(&g, "ms374/legacy"), "send_async on the legacy topic");
        nvds_msgapi_disconnect(h);
    }
    g_free(conn);
    broker_stop(&b);
}

static void live_client_id(void)
{
    Broker b;
    if (broker_start(&b, "cid", "allow_anonymous true\n") != 0) {
        CHECK(0, "client-id broker start");
        broker_stop(&b);
        return;
    }
    gchar *cid = g_strdup_printf("ms374-cid-%ld", (long)getpid());
    gchar *body = g_strdup_printf("[message-broker]\nclient-id = %s\n", cid);
    gchar *cfg = write_cfg("cid.txt", body);
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", b.port);
    gchar *needle = g_strdup_printf(" as %s ", cid);

    reset_events();
    NvDsMsgApiHandle h1 = nvds_msgapi_connect(conn, on_connect, cfg);
    CHECK(h1 != NULL, "connect with cfg client-id");
    CHECK(log_contains(&b, needle), "broker saw the cfg client-id");
    if (h1) {
        /* A second client with the same id takes the session over: h1 loses it. */
        NvDsMsgApiHandle h2 = nvds_msgapi_connect(conn, on_connect, cfg);
        CHECK(h2 != NULL, "second connect with the same client-id");
        gint64 end = now_ms() + 3000;
        while (now_ms() < end && count_events(h1, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0) {
            nvds_msgapi_do_work(h1);
            usleep(5 * 1000);
        }
        CHECK(count_events(h1, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "session takeover reported as SERVICE_DOWN on the first handle");
        if (h2)
            nvds_msgapi_disconnect(h2);
        nvds_msgapi_disconnect(h1);
    }
    g_free(needle);
    g_free(conn);
    g_free(cfg);
    g_free(body);
    g_free(cid);
    broker_stop(&b);
}

static void live_loop_timeout(void)
{
    Broker b;
    if (broker_start(&b, "loop", "allow_anonymous true\n") != 0) {
        CHECK(0, "loop broker start");
        broker_stop(&b);
        return;
    }
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", b.port);
    gchar *cfg = write_cfg("loop.txt", "[message-broker]\nloop-timeout = 300\n");

    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, NULL, cfg);
    CHECK(h != NULL, "connect with loop-timeout");
    if (h) {
        pump_until(h, NULL, 0, 100);
        gint64 t0 = now_ms();
        for (int i = 0; i < 3; i++)
            nvds_msgapi_do_work(h);
        gint64 dt = now_ms() - t0;
        CHECK(dt >= 750, "idle do_work waits up to the cfg loop-timeout (3 x 300 ms)");
        nvds_msgapi_disconnect(h);
    }
    h = nvds_msgapi_connect(conn, NULL, NULL);
    CHECK(h != NULL, "connect without cfg");
    if (h) {
        pump_until(h, NULL, 0, 100);
        gint64 t0 = now_ms();
        for (int i = 0; i < 3; i++)
            nvds_msgapi_do_work(h);
        CHECK(now_ms() - t0 < 300, "idle do_work does not block without loop-timeout");
        nvds_msgapi_disconnect(h);
    }
    g_free(cfg);
    g_free(conn);
    broker_stop(&b);
}

static void live_service_down(void)
{
    Broker b;
    if (broker_start(&b, "down", "allow_anonymous true\n") != 0) {
        CHECK(0, "down broker start");
        broker_stop(&b);
        return;
    }
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", b.port);
    reset_events();
    NvDsMsgApiHandle h = nvds_msgapi_connect(conn, on_connect, NULL);
    CHECK(h != NULL, "connect before broker loss");
    broker_stop(&b);
    if (h) {
        gint64 end = now_ms() + 3000;
        while (now_ms() < end && count_events(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 0) {
            nvds_msgapi_do_work(h);
            usleep(5 * 1000);
        }
        CHECK(count_events(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
              "broker loss reported as SERVICE_DOWN from do_work");
        pump_until(h, NULL, 0, 100);
        CHECK(count_events(h, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1, "SERVICE_DOWN reported once");
        Sent s;
        memset(&s, 0, sizeof s);
        CHECK(nvds_msgapi_send(h, (char *)"ms374/x", k_payload, sizeof k_payload) ==
                  NVDS_MSGAPI_ERR,
              "send after broker loss is an error");
        CHECK(nvds_msgapi_send_async(h, (char *)"ms374/x", k_payload, sizeof k_payload, on_sent,
                                     &s) == NVDS_MSGAPI_ERR &&
                  s.n == 0,
              "send_async after broker loss is an error without a callback");
        CHECK(nvds_msgapi_disconnect(h) == NVDS_MSGAPI_OK, "disconnect after broker loss");
    }
    g_free(conn);
}

/* Connect, publish with send_async on its own subscription, disconnect. 0 on success. */
static int roundtrip(const char *conn, const char *cfg, const char *topic)
{
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)conn, NULL, (char *)cfg);
    if (!h)
        return 1;
    Got g;
    Sent s;
    memset(&g, 0, sizeof g);
    memset(&s, 0, sizeof s);
    char *topics[] = {(char *)topic};
    int rc = 0;
    if (nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) != NVDS_MSGAPI_OK)
        rc = 2;
    else if (nvds_msgapi_send_async(h, (char *)topic, k_payload, sizeof k_payload, on_sent, &s) !=
             NVDS_MSGAPI_OK)
        rc = 3;
    if (!rc) {
        pump_until(h, &g.n, 1, 3000);
        pump_until(h, &s.n, 1, 1000);
        if (!got_payload(&g, topic) || s.n_ok != 1)
            rc = 4;
    }
    nvds_msgapi_disconnect(h);
    return rc;
}

static void live_auth(void)
{
    static const char *const common[] = {"/usr/bin/mosquitto_passwd", "/usr/sbin/mosquitto_passwd",
                                         "/usr/local/bin/mosquitto_passwd", NULL};
    char *passwd = find_exe("MOSQUITTO_PASSWD", "mosquitto_passwd", common);
    if (!passwd) {
        gchar *dir = g_path_get_dirname(g_mosquitto);
        gchar *sib = g_build_filename(dir, "mosquitto_passwd", NULL);
        if (exists_exe(sib))
            passwd = g_strdup(sib);
        g_free(sib);
        g_free(dir);
    }
    if (!passwd) {
        printf("note: mosquitto_passwd not found; credential checks not run\n");
        return;
    }
    gchar *pwfile = g_build_filename(g_dir, "passwd", NULL);
    char *argv[] = {
        passwd, (char *)"-c", (char *)"-b", pwfile, (char *)"ms374user", (char *)"ms374pass", NULL};
    if (run_quiet(argv) != 0) {
        CHECK(0, "mosquitto_passwd creates the password file");
        g_free(pwfile);
        g_free(passwd);
        return;
    }
    gchar *extra = g_strdup_printf("allow_anonymous false\npassword_file %s\n", pwfile);
    Broker b;
    if (broker_start(&b, "auth", extra) != 0) {
        CHECK(0, "auth broker start");
        broker_stop(&b);
        g_free(extra);
        g_free(pwfile);
        g_free(passwd);
        return;
    }
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", b.port);
    gchar *good = write_cfg("auth-good.txt",
                            "[message-broker]\nusername = ms374user\npassword = ms374pass\n");
    gchar *bad =
        write_cfg("auth-bad.txt", "[message-broker]\nusername = ms374user\npassword = wrong\n");

    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");
    CHECK(roundtrip(conn, good, "ms374/auth") == 0, "cfg username/password authenticate");

    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, bad) == NULL, "wrong cfg password is refused");
    CHECK(g_nevents == 1 && count_events(NULL, NVDS_MSGAPI_EVT_SERVICE_DOWN) == 1,
          "refused CONNACK: one SERVICE_DOWN with a NULL handle");
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, NULL) == NULL, "anonymous connect is refused");

    g_setenv("USER_MQTT", "ms374user", TRUE);
    g_setenv("PASSWORD_MQTT", "ms374pass", TRUE);
    CHECK(roundtrip(conn, bad, "ms374/auth-env") == 0,
          "USER_MQTT / PASSWORD_MQTT override the cfg credentials");
    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");

    gchar *uri = g_strdup_printf("mqtt://ms374user:ms374pass@127.0.0.1:%d", b.port);
    CHECK(roundtrip(uri, NULL, "ms374/auth-uri") == 0, "URI userinfo authenticates");
    g_free(uri);

    g_free(good);
    g_free(bad);
    g_free(conn);
    broker_stop(&b);
    g_free(extra);
    g_free(pwfile);
    g_free(passwd);
}

static int make_cert(const char *openssl, const char *key, const char *crt)
{
    char *argv[] = {(char *)openssl,
                    (char *)"req",
                    (char *)"-x509",
                    (char *)"-newkey",
                    (char *)"rsa:2048",
                    (char *)"-nodes",
                    (char *)"-keyout",
                    (char *)key,
                    (char *)"-out",
                    (char *)crt,
                    (char *)"-days",
                    (char *)"2",
                    (char *)"-subj",
                    (char *)"/CN=127.0.0.1",
                    (char *)"-addext",
                    (char *)"subjectAltName=IP:127.0.0.1",
                    NULL};
    return run_quiet(argv);
}

static void live_tls(void)
{
    static const char *const common[] = {"/usr/bin/openssl", "/usr/local/bin/openssl", NULL};
    char *openssl = find_exe("OPENSSL", "openssl", common);
    if (!openssl) {
        printf("note: openssl not found; TLS checks not run\n");
        return;
    }
    gchar *key = g_build_filename(g_dir, "server.key", NULL);
    gchar *crt = g_build_filename(g_dir, "server.crt", NULL);
    gchar *okey = g_build_filename(g_dir, "other.key", NULL);
    gchar *ocrt = g_build_filename(g_dir, "other.crt", NULL);
    if (make_cert(openssl, key, crt) != 0 || make_cert(openssl, okey, ocrt) != 0) {
        printf("note: openssl could not create a test certificate; TLS checks not run\n");
        goto out;
    }
    gchar *extra = g_strdup_printf("allow_anonymous true\ncertfile %s\nkeyfile %s\n", crt, key);
    Broker b;
    if (broker_start(&b, "tls", extra) != 0) {
        CHECK(0, "TLS broker start");
        broker_stop(&b);
        g_free(extra);
        goto out;
    }
    gchar *conn = g_strdup_printf("mqtt:127.0.0.1;%d", b.port);
    gchar *body = g_strdup_printf("[message-broker]\nenable-tls = 1\ntls-cafile = %s\n", crt);
    gchar *cfg = write_cfg("tls.txt", body);
    g_free(body);
    body = g_strdup_printf("[message-broker]\nenable-tls = 1\ntls-cafile = %s\n", ocrt);
    gchar *wrong = write_cfg("tls-wrong.txt", body);
    g_free(body);
    gchar *off =
        write_cfg("tls-off.txt", "[message-broker]\nenable-tls = 0\ntls-cafile = /nonexistent\n");

    CHECK(roundtrip(conn, cfg, "ms374/tls") == 0, "enable-tls + tls-cafile: TLS roundtrip");
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, wrong) == NULL,
          "TLS with a CA that did not sign the broker certificate fails");
    reset_events();
    CHECK(nvds_msgapi_connect(conn, on_connect, off) == NULL,
          "enable-tls = 0 speaks plain MQTT to a TLS listener and fails");

    g_free(off);
    g_free(wrong);
    g_free(cfg);
    g_free(conn);
    broker_stop(&b);
    g_free(extra);
out:
    g_free(key);
    g_free(crt);
    g_free(okey);
    g_free(ocrt);
    g_free(openssl);
}
#endif /* MAINSTREAM_HAVE_MOSQUITTO */

static int run_live(void)
{
#ifndef MAINSTREAM_HAVE_MOSQUITTO
    printf("SKIP mqtt live contract (libmosquitto not in this build)\n");
    return 0;
#else
    static const char *const common[] = {"/usr/sbin/mosquitto", "/usr/bin/mosquitto",
                                         "/usr/local/sbin/mosquitto", "/usr/local/bin/mosquitto",
                                         NULL};
    g_mosquitto = find_exe("MOSQUITTO", "mosquitto", common);
    if (!g_mosquitto) {
        printf("SKIP mqtt live contract (mosquitto broker binary not found on PATH, MOSQUITTO "
               "or /usr/sbin; not downloading a broker)\n");
        return 0;
    }
    g_unsetenv("USER_MQTT");
    g_unsetenv("PASSWORD_MQTT");
    live_basic();
    live_legacy_topic();
    live_client_id();
    live_loop_timeout();
    live_service_down();
    live_auth();
    live_tls();
    printf("mqtt live contract: ran against %s\n", g_mosquitto);
    g_free(g_mosquitto);
    return 0;
#endif
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "offline";
    signal(SIGPIPE, SIG_IGN);
    g_dir = g_dir_make_tmp("nvmsg-mqtt-api-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL cannot create temp dir\n");
        return 1;
    }
    int rc = 0;
    if (strcmp(mode, "live") == 0)
        rc = run_live();
    else
        run_offline();
    rm_dir(g_dir);
    g_free(g_dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    if (!rc)
        printf("nvmsgbroker mqtt api (%s): ok\n", mode);
    return rc;
}
