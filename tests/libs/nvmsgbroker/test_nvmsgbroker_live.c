/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract (#158): kafka:// and redis:// live roundtrip via nvds_msgapi.
 *
 * One handle: connect, subscribe, nvds_msgapi_send, then subscribe/poll
 * (nvds_msgapi_do_work) must deliver the same payload bytes.
 * Send-only is not a roundtrip.
 *
 * Redis: if redis-server can be started as this user, start it on 127.0.0.1
 * and an ephemeral port, roundtrip must PASS. SKIP only when the binary is
 * absent or the daemon cannot be started. Prove PATH / REDIS_SERVER / common
 * paths were searched.
 *
 * Kafka: the local test uses librdkafka's protocol mock cluster and must
 * roundtrip when mock support is built. The external test uses 127.0.0.1:9092
 * and must pass if it accepts TCP; otherwise it skips.
 *
 * AMQP (#200): amqp://127.0.0.1:5672 roundtrip if a broker is listening.
 * Do not start RabbitMQ. SKIP without listener or librabbitmq.
 *
 * MQTT (#200): start user-space mosquitto on 127.0.0.1/ephemeral when the
 * binary is found; else use 1883 if up; else SKIP. Must PASS when started.
 *
 * Azure (#375): a real IoT hub is only used when MAINSTREAM_AZURE_CONN_STR holds a
 * device connection string (optional MAINSTREAM_AZURE_CFG = cfg_azure.txt path):
 * connect, sync send, async send completed through do_work, disconnect must PASS.
 * Otherwise SKIP (the fake-hub contract lives in test_nvmsgbroker_azure).
 *
 * CTest SKIP_REGULAR_EXPRESSION is ^SKIP; print SKIP ... and exit 0.
 */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvds_msgapi.h"

#include <glib.h>

#ifdef MAINSTREAM_HAVE_RDKAFKA
#include <librdkafka/rdkafka.h>
#if defined(__has_include)
#if __has_include(<librdkafka/rdkafka_mock.h>)
#include <librdkafka/rdkafka_mock.h>
#define KAFKA_LIVE_HAVE_MOCK 1
#endif
#endif
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static char g_looked[4096];

static void note(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    size_t used = strlen(g_looked);
    if (used + 1 >= sizeof g_looked)
        return;
    snprintf(g_looked + used, sizeof g_looked - used, "%s", line);
}

static void flush_looked(void)
{
    if (g_looked[0])
        fputs(g_looked, stdout);
}

#if defined(MAINSTREAM_HAVE_RDKAFKA) || defined(MAINSTREAM_HAVE_HIREDIS) ||                        \
    defined(MAINSTREAM_HAVE_RABBITMQ) || defined(MAINSTREAM_HAVE_MOSQUITTO)
#define NVMSG_HAVE_LIVE_PROTO 1
#endif

#ifdef NVMSG_HAVE_LIVE_PROTO
static const uint8_t k_payload[] = {'n', 'v', 'm', 's', 'g', 0x00, 'r', 't', 0xff, 'x'};
static const size_t k_payload_n = sizeof k_payload;

typedef struct Got {
    GMutex lock;
    int n;
    uint8_t buf[64];
    int len;
    char topic[128];
    NvDsMsgApiErrorType flag;
} Got;

static void on_msg(NvDsMsgApiErrorType flag, void *msg, int msg_len, char *topic, void *user)
{
    Got *g = (Got *)user;
    g_mutex_lock(&g->lock);
    g->flag = flag;
    g->n++;
    if (msg_len < 0)
        msg_len = 0;
    g->len = msg_len < (int)sizeof g->buf ? msg_len : (int)sizeof g->buf;
    if (msg && g->len)
        memcpy(g->buf, msg, (size_t)g->len);
    if (topic)
        snprintf(g->topic, sizeof g->topic, "%s", topic);
    else
        g->topic[0] = '\0';
    g_mutex_unlock(&g->lock);
}

static int got_count(Got *g)
{
    g_mutex_lock(&g->lock);
    int n = g->n;
    g_mutex_unlock(&g->lock);
    return n;
}
#endif

static int tcp_reachable(const char *host, int port, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return 0;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return 0;
    }
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (rc == 0) {
        close(fd);
        return 1;
    }
    if (errno != EINPROGRESS) {
        close(fd);
        return 0;
    }
    struct pollfd pfd = {.fd = fd, .events = POLLOUT};
    rc = poll(&pfd, 1, timeout_ms);
    int ok = 0;
    if (rc > 0) {
        int err = 0;
        socklen_t n = sizeof err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n) == 0 && err == 0)
            ok = 1;
    }
    close(fd);
    return ok;
}

#ifdef NVMSG_HAVE_LIVE_PROTO
/* Single-handle send + subscribe/poll. Returns 0 on byte match. */
static int live_roundtrip(const char *conn, const char *topic, const char *cfg)
{
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)conn, NULL, (char *)cfg);
    if (!h)
        return -1;
    Got g;
    memset(&g, 0, sizeof g);
    g_mutex_init(&g.lock);
    char *topics[] = {(char *)topic};
    if (nvds_msgapi_subscribe(h, topics, 1, on_msg, &g) != NVDS_MSGAPI_OK) {
        nvds_msgapi_disconnect(h);
        g_mutex_clear(&g.lock);
        return 2;
    }
    for (int i = 0; i < 25; i++) {
        nvds_msgapi_do_work(h);
        usleep(20 * 1000);
    }
    if (nvds_msgapi_send(h, (char *)topic, k_payload, k_payload_n) != NVDS_MSGAPI_OK) {
        nvds_msgapi_disconnect(h);
        g_mutex_clear(&g.lock);
        return 3;
    }
    for (int i = 0; i < 250 && got_count(&g) == 0; i++) {
        nvds_msgapi_do_work(h);
        usleep(20 * 1000);
    }
    int rc = 0;
    g_mutex_lock(&g.lock);
    if (g.n < 1)
        rc = 4;
    else if (g.flag != NVDS_MSGAPI_OK)
        rc = 5;
    else if (g.len != (int)k_payload_n || memcmp(g.buf, k_payload, k_payload_n) != 0)
        rc = 6;
    else if (strcmp(g.topic, topic) != 0)
        rc = 7;
    g_mutex_unlock(&g.lock);
    nvds_msgapi_disconnect(h);
    g_mutex_clear(&g.lock);
    return rc;
}
#endif /* NVMSG_HAVE_LIVE_PROTO */

static int exists_exe(const char *p)
{
    return p && p[0] && access(p, X_OK) == 0;
}

static char *dup_if_exe(const char *p)
{
    return exists_exe(p) ? strdup(p) : NULL;
}

static char *which_on_path(const char *name)
{
    const char *path = getenv("PATH");
    if (!path || !name)
        return NULL;
    char *copy = strdup(path);
    if (!copy)
        return NULL;
    char *save = NULL;
    char *found = NULL;
    for (char *tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        char buf[512];
        snprintf(buf, sizeof buf, "%s/%s", tok, name);
        if (exists_exe(buf)) {
            found = strdup(buf);
            break;
        }
    }
    free(copy);
    return found;
}

static char *find_redis_server(void)
{
    const char *env = getenv("REDIS_SERVER");
    note("looked: REDIS_SERVER=%s\n", env && env[0] ? env : "(unset)");
    if (env && env[0]) {
        if (exists_exe(env))
            return strdup(env);
        note("looked: REDIS_SERVER not executable\n");
    }

    char *from_path = which_on_path("redis-server");
    note("looked: command -v redis-server -> %s\n", from_path ? from_path : "(none)");
    if (from_path)
        return from_path;

    static const char *k_common[] = {"/usr/bin/redis-server", "/usr/sbin/redis-server",
                                     "/usr/local/bin/redis-server", "/opt/redis/bin/redis-server",
                                     NULL};
    for (int i = 0; k_common[i]; i++) {
        note("looked: %s -> %s\n", k_common[i], exists_exe(k_common[i]) ? "ok" : "no");
        if (exists_exe(k_common[i]))
            return strdup(k_common[i]);
    }
    note("looked: nix develop PATH would supply redis-server when pkgs.redis is in the flake\n");
    return NULL;
}

static char *find_kafka_broker(void)
{
    static const char *k_names[] = {"kafka-server-start", "kafka-server-start.sh", NULL};
    for (int i = 0; k_names[i]; i++) {
        char *p = which_on_path(k_names[i]);
        note("looked: command -v %s -> %s\n", k_names[i], p ? p : "(none)");
        if (p)
            return p;
    }
    static const char *k_common[] = {"/opt/kafka/bin/kafka-server-start.sh",
                                     "/usr/local/kafka/bin/kafka-server-start.sh",
                                     "/usr/bin/kafka-server-start", NULL};
    for (int i = 0; k_common[i]; i++) {
        note("looked: %s -> %s\n", k_common[i], exists_exe(k_common[i]) ? "ok" : "no");
        char *p = dup_if_exe(k_common[i]);
        if (p)
            return p;
    }
    return NULL;
}

static char *find_mosquitto(void)
{
    const char *env = getenv("MOSQUITTO");
    note("looked: MOSQUITTO=%s\n", env && env[0] ? env : "(unset)");
    if (env && env[0]) {
        if (exists_exe(env))
            return strdup(env);
        note("looked: MOSQUITTO not executable\n");
    }
    char *from_path = which_on_path("mosquitto");
    note("looked: command -v mosquitto -> %s\n", from_path ? from_path : "(none)");
    if (from_path)
        return from_path;
    static const char *k_common[] = {"/usr/sbin/mosquitto", "/usr/bin/mosquitto",
                                     "/usr/local/sbin/mosquitto", "/usr/local/bin/mosquitto", NULL};
    for (int i = 0; k_common[i]; i++) {
        note("looked: %s -> %s\n", k_common[i], exists_exe(k_common[i]) ? "ok" : "no");
        if (exists_exe(k_common[i]))
            return strdup(k_common[i]);
    }
    return NULL;
}

static char *find_rabbitmq_server(void)
{
    static const char *k_names[] = {"rabbitmq-server", "rabbitmq-server.bat", NULL};
    for (int i = 0; k_names[i]; i++) {
        char *p = which_on_path(k_names[i]);
        note("looked: command -v %s -> %s\n", k_names[i], p ? p : "(none)");
        if (p)
            return p;
    }
    static const char *k_common[] = {"/usr/sbin/rabbitmq-server",
                                     "/usr/lib/rabbitmq/bin/rabbitmq-server", NULL};
    for (int i = 0; k_common[i]; i++) {
        note("looked: %s -> %s\n", k_common[i], exists_exe(k_common[i]) ? "ok" : "no");
        char *p = dup_if_exe(k_common[i]);
        if (p)
            return p;
    }
    return NULL;
}

#if defined(MAINSTREAM_HAVE_HIREDIS) || defined(MAINSTREAM_HAVE_MOSQUITTO)
static void stop_child(pid_t pid)
{
    if (pid <= 0)
        return;
    kill(pid, SIGTERM);
    for (int i = 0; i < 20; i++) {
        if (waitpid(pid, NULL, WNOHANG) == pid)
            return;
        usleep(50 * 1000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

static int ephemeral_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return -1;
    }
    socklen_t n = sizeof addr;
    if (getsockname(fd, (struct sockaddr *)&addr, &n) != 0) {
        close(fd);
        return -1;
    }
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static int wait_tcp(const char *host, int port, int tries)
{
    for (int i = 0; i < tries; i++) {
        if (tcp_reachable(host, port, 100))
            return 1;
        usleep(50 * 1000);
    }
    return 0;
}
#endif /* HIREDIS || MOSQUITTO */

#ifdef MAINSTREAM_HAVE_HIREDIS
static pid_t start_redis(const char *bin, int port, const char *dir)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() == 1)
            _exit(127);
        char logpath[512];
        snprintf(logpath, sizeof logpath, "%s/redis.log", dir);
        int logfd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            if (logfd > STDERR_FILENO)
                close(logfd);
        }
        char portstr[16];
        snprintf(portstr, sizeof portstr, "%d", port);
        execl(bin, bin, "--port", portstr, "--bind", "127.0.0.1", "--save", "", "--appendonly",
              "no", "--daemonize", "no", "--protected-mode", "yes", "--dir", dir, "--dbfilename",
              "dump.rdb", "--loglevel", "notice", (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void stop_redis(pid_t pid)
{
    stop_child(pid);
}

static void rm_tree(const char *dir)
{
    if (!dir || !dir[0])
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/dump.rdb", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/redis.log", dir);
    unlink(path);
    rmdir(dir);
}

#endif /* MAINSTREAM_HAVE_HIREDIS */

#ifdef NVMSG_HAVE_LIVE_PROTO
static void print_roundtrip_fail(const char *label, int rc)
{
    const char *why = "unknown";
    if (rc < 0)
        why = "connect fail";
    else if (rc == 2)
        why = "subscribe fail";
    else if (rc == 3)
        why = "send fail";
    else if (rc == 4)
        why = "no message on subscribe/poll";
    else if (rc == 5)
        why = "callback error flag";
    else if (rc == 6)
        why = "payload bytes mismatch";
    else if (rc == 7)
        why = "topic mismatch";
    fprintf(stderr, "FAIL %s roundtrip (%s, rc=%d)\n", label, why, rc);
}
#endif

static int run_kafka(void)
{
    int listening = tcp_reachable("127.0.0.1", 9092, 400);
    note("looked: tcp 127.0.0.1:9092 -> %s\n", listening ? "up" : "down");
    char *kbin = find_kafka_broker();
#ifndef MAINSTREAM_HAVE_RDKAFKA
    printf("SKIP kafka://127.0.0.1:9092 (rdkafka not in this build; broker=%s listener=%s)\n",
           kbin ? kbin : "not found", listening ? "up" : "down");
    flush_looked();
    free(kbin);
    return 0;
#else
    if (!listening) {
        printf("SKIP kafka://127.0.0.1:9092 (no listener; broker binary %s; not starting Kafka)\n",
               kbin ? kbin : "not found");
        flush_looked();
        free(kbin);
        return 0;
    }
    free(kbin);
    char topic[64];
    snprintf(topic, sizeof topic, "mainstream-rt-%ld", (long)getpid());
    int rc = live_roundtrip("kafka://127.0.0.1:9092", topic, NULL);
    if (rc != 0) {
        flush_looked();
        print_roundtrip_fail("kafka://127.0.0.1:9092", rc);
        return 1;
    }
    flush_looked();
    printf("kafka://127.0.0.1:9092 roundtrip: ok\n");
    return 0;
#endif
}

static int run_kafka_local(void)
{
#ifndef KAFKA_LIVE_HAVE_MOCK
    printf("SKIP kafka local roundtrip (librdkafka mock cluster unavailable)\n");
    return 0;
#else
    char err[512];
    rd_kafka_t *host = rd_kafka_new(RD_KAFKA_PRODUCER, rd_kafka_conf_new(), err, sizeof err);
    if (!host) {
        fprintf(stderr, "FAIL kafka mock host: %s\n", err);
        return 1;
    }
    rd_kafka_mock_cluster_t *cluster = rd_kafka_mock_cluster_new(host, 1);
    if (!cluster) {
        fprintf(stderr, "FAIL kafka mock cluster\n");
        rd_kafka_destroy(host);
        return 1;
    }
    char topic[64];
    snprintf(topic, sizeof topic, "mainstream-rt-%ld", (long)getpid());
    if (rd_kafka_mock_topic_create(cluster, topic, 1, 1) != RD_KAFKA_RESP_ERR_NO_ERROR) {
        fprintf(stderr, "FAIL kafka mock topic\n");
        rd_kafka_mock_cluster_destroy(cluster);
        rd_kafka_destroy(host);
        return 1;
    }
    const char *bootstrap = rd_kafka_mock_cluster_bootstraps(cluster);
    char conn[256];
    snprintf(conn, sizeof conn, "kafka://%s", bootstrap);

    /* The consumer may receive its first assignment after the synchronous send.
     * Earliest guarantees that this fresh topic is still read in that case. */
    char cfg[] = "/tmp/nvmsg-kafka-live-XXXXXX";
    int fd = mkstemp(cfg);
    if (fd < 0) {
        fprintf(stderr, "FAIL kafka config temp file: %s\n", strerror(errno));
        rd_kafka_mock_cluster_destroy(cluster);
        rd_kafka_destroy(host);
        return 1;
    }
    static const char contents[] = "[message-broker]\n"
                                   "consumer-proto-cfg = \"auto.offset.reset=earliest\"\n";
    ssize_t written = write(fd, contents, sizeof contents - 1);
    close(fd);
    if (written != (ssize_t)(sizeof contents - 1)) {
        fprintf(stderr, "FAIL kafka config write\n");
        unlink(cfg);
        rd_kafka_mock_cluster_destroy(cluster);
        rd_kafka_destroy(host);
        return 1;
    }
    int rc = live_roundtrip(conn, topic, cfg);
    unlink(cfg);
    rd_kafka_mock_cluster_destroy(cluster);
    rd_kafka_destroy(host);
    if (rc != 0) {
        print_roundtrip_fail("kafka local mock", rc);
        return 1;
    }
    printf("kafka local protocol roundtrip: ok\n");
    return 0;
#endif
}

static int run_redis(void)
{
    char *bin = find_redis_server();
#ifndef MAINSTREAM_HAVE_HIREDIS
    printf("SKIP redis:// (hiredis not in this build; redis-server=%s)\n", bin ? bin : "not found");
    flush_looked();
    free(bin);
    return 0;
#else
    if (!bin) {
        printf("SKIP redis:// (redis-server not found on PATH, REDIS_SERVER, "
               "/usr/bin, /usr/sbin, /usr/local/bin, /opt/redis/bin; "
               "nix develop flake.nix cpuPkgs)\n");
        flush_looked();
        return 0;
    }

    char dir[] = "/tmp/nvmsg-redis-XXXXXX";
    if (!mkdtemp(dir)) {
        fprintf(stderr, "FAIL redis mkdtemp: %s\n", strerror(errno));
        free(bin);
        return 1;
    }

    int port = ephemeral_port();
    if (port <= 0) {
        fprintf(stderr, "FAIL redis ephemeral port\n");
        rm_tree(dir);
        free(bin);
        return 1;
    }

    pid_t pid = start_redis(bin, port, dir);
    free(bin);
    if (pid <= 0) {
        printf("SKIP redis:// (redis-server fork/exec failed)\n");
        flush_looked();
        rm_tree(dir);
        return 0;
    }

    if (!wait_tcp("127.0.0.1", port, 80)) {
        int st = 0;
        pid_t w = waitpid(pid, &st, WNOHANG);
        printf("SKIP redis:// (redis-server did not listen on 127.0.0.1:%d; waitpid=%d "
               "status=%d; see %s/redis.log)\n",
               port, (int)w, st, dir);
        flush_looked();
        stop_redis(pid);
        rm_tree(dir);
        return 0;
    }

    char conn[64];
    snprintf(conn, sizeof conn, "redis://127.0.0.1:%d", port);
    char topic[64];
    snprintf(topic, sizeof topic, "mainstream-rt-%ld", (long)getpid());
    int rc = live_roundtrip(conn, topic, NULL);
    stop_redis(pid);
    rm_tree(dir);
    if (rc != 0) {
        flush_looked();
        print_roundtrip_fail(conn, rc);
        return 1;
    }
    flush_looked();
    printf("%s roundtrip: ok\n", conn);
    return 0;
#endif
}

static int run_amqp(void)
{
    int listening = tcp_reachable("127.0.0.1", 5672, 400);
    note("looked: tcp 127.0.0.1:5672 -> %s\n", listening ? "up" : "down");
    char *rbin = find_rabbitmq_server();
#ifndef MAINSTREAM_HAVE_RABBITMQ
    printf("SKIP amqp://127.0.0.1:5672 (librabbitmq not in this build; broker=%s listener=%s)\n",
           rbin ? rbin : "not found", listening ? "up" : "down");
    flush_looked();
    free(rbin);
    return 0;
#else
    if (!listening) {
        printf(
            "SKIP amqp://127.0.0.1:5672 (no listener; broker binary %s; not starting RabbitMQ)\n",
            rbin ? rbin : "not found");
        flush_looked();
        free(rbin);
        return 0;
    }
    free(rbin);
    char topic[64];
    snprintf(topic, sizeof topic, "mainstream-rt-%ld", (long)getpid());
    int rc = live_roundtrip("amqp://127.0.0.1:5672", topic, NULL);
    if (rc != 0) {
        flush_looked();
        print_roundtrip_fail("amqp://127.0.0.1:5672", rc);
        return 1;
    }
    flush_looked();
    printf("amqp://127.0.0.1:5672 roundtrip: ok\n");
    return 0;
#endif
}

#ifdef MAINSTREAM_HAVE_MOSQUITTO
static pid_t start_mosquitto(const char *bin, int port, const char *dir)
{
    char cfg[512];
    snprintf(cfg, sizeof cfg, "%s/mosquitto.conf", dir);
    FILE *f = fopen(cfg, "w");
    if (!f)
        return -1;
    fprintf(f,
            "listener %d 127.0.0.1\n"
            "allow_anonymous true\n"
            "persistence false\n"
            "log_dest file %s/mosquitto.log\n",
            port, dir);
    fclose(f);

    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() == 1)
            _exit(127);
        char logpath[512];
        snprintf(logpath, sizeof logpath, "%s/mosquitto.out", dir);
        int logfd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            if (logfd > STDERR_FILENO)
                close(logfd);
        }
        execl(bin, bin, "-c", cfg, "-v", (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void rm_mosq_tree(const char *dir)
{
    if (!dir || !dir[0])
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/mosquitto.conf", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/mosquitto.log", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/mosquitto.out", dir);
    unlink(path);
    rmdir(dir);
}
#endif

static int run_mqtt(void)
{
    int listening = tcp_reachable("127.0.0.1", 1883, 400);
    note("looked: tcp 127.0.0.1:1883 -> %s\n", listening ? "up" : "down");
    char *bin = find_mosquitto();
#ifndef MAINSTREAM_HAVE_MOSQUITTO
    printf("SKIP mqtt:// (libmosquitto not in this build; mosquitto=%s listener=%s)\n",
           bin ? bin : "not found", listening ? "up" : "down");
    flush_looked();
    free(bin);
    return 0;
#else
    char topic[64];
    snprintf(topic, sizeof topic, "mainstream-rt-%ld", (long)getpid());

    if (bin) {
        char dir[] = "/tmp/nvmsg-mqtt-XXXXXX";
        if (!mkdtemp(dir)) {
            fprintf(stderr, "FAIL mqtt mkdtemp: %s\n", strerror(errno));
            free(bin);
            return 1;
        }
        int port = ephemeral_port();
        if (port <= 0) {
            fprintf(stderr, "FAIL mqtt ephemeral port\n");
            rm_mosq_tree(dir);
            free(bin);
            return 1;
        }
        pid_t pid = start_mosquitto(bin, port, dir);
        free(bin);
        if (pid <= 0) {
            printf("SKIP mqtt:// (mosquitto fork/exec failed)\n");
            flush_looked();
            rm_mosq_tree(dir);
            return 0;
        }
        if (!wait_tcp("127.0.0.1", port, 80)) {
            int st = 0;
            pid_t w = waitpid(pid, &st, WNOHANG);
            printf("SKIP mqtt:// (mosquitto did not listen on 127.0.0.1:%d; waitpid=%d "
                   "status=%d; see %s/mosquitto.out)\n",
                   port, (int)w, st, dir);
            flush_looked();
            stop_child(pid);
            rm_mosq_tree(dir);
            return 0;
        }
        char conn[64];
        snprintf(conn, sizeof conn, "mqtt://127.0.0.1:%d", port);
        int rc = live_roundtrip(conn, topic, NULL);
        stop_child(pid);
        rm_mosq_tree(dir);
        if (rc != 0) {
            flush_looked();
            print_roundtrip_fail(conn, rc);
            return 1;
        }
        flush_looked();
        printf("%s roundtrip: ok\n", conn);
        return 0;
    }

    if (!listening) {
        printf("SKIP mqtt://127.0.0.1:1883 (no listener; mosquitto binary not found; "
               "not downloading a broker)\n");
        flush_looked();
        return 0;
    }
    int rc = live_roundtrip("mqtt://127.0.0.1:1883", topic, NULL);
    if (rc != 0) {
        flush_looked();
        print_roundtrip_fail("mqtt://127.0.0.1:1883", rc);
        return 1;
    }
    flush_looked();
    printf("mqtt://127.0.0.1:1883 roundtrip: ok\n");
    return 0;
#endif
}

#ifdef MAINSTREAM_HAVE_AZURE
static void azure_sent(void *user, NvDsMsgApiErrorType st)
{
    *(int *)user = st == NVDS_MSGAPI_OK ? 1 : -1;
}
#endif

static int run_azure(void)
{
#ifndef MAINSTREAM_HAVE_AZURE
    printf("SKIP azure (Azure transport not in this build: gio-2.0 not found)\n");
    flush_looked();
    return 0;
#else
    const char *conn = getenv("MAINSTREAM_AZURE_CONN_STR");
    const char *cfg = getenv("MAINSTREAM_AZURE_CFG");
    if (!conn || !conn[0]) {
        printf("SKIP azure (no IoT hub: set MAINSTREAM_AZURE_CONN_STR to a device connection "
               "string; not faking success)\n");
        flush_looked();
        return 0;
    }
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)conn, NULL, (char *)cfg);
    if (!h) {
        fprintf(stderr, "FAIL azure: connect to IoT hub refused or unreachable\n");
        return 1;
    }
    int rc = 0;
    static const char msg[] = "{\"mainstream\":\"azure-live\"}";
    if (nvds_msgapi_send(h, (char *)"events", (const uint8_t *)msg, sizeof msg - 1) !=
        NVDS_MSGAPI_OK) {
        fprintf(stderr, "FAIL azure: sync send not confirmed\n");
        rc = 1;
    }
    int done = 0;
    if (nvds_msgapi_send_async(h, (char *)"events", (const uint8_t *)msg, sizeof msg - 1,
                               azure_sent, &done) != NVDS_MSGAPI_OK) {
        fprintf(stderr, "FAIL azure: send_async refused\n");
        rc = 1;
    }
    for (int i = 0; i < 1000 && !done; i++) {
        nvds_msgapi_do_work(h);
        usleep(10000);
    }
    if (done != 1) {
        fprintf(stderr, "FAIL azure: async send not confirmed (%d)\n", done);
        rc = 1;
    }
    nvds_msgapi_disconnect(h);
    if (!rc)
        printf("azure live: connect + sync/async D2C confirmed by IoT hub\n");
    return rc;
#endif
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "";
    if (strcmp(what, "kafka") == 0)
        return run_kafka();
    if (strcmp(what, "kafka-local") == 0)
        return run_kafka_local();
    if (strcmp(what, "redis") == 0)
        return run_redis();
    if (strcmp(what, "amqp") == 0)
        return run_amqp();
    if (strcmp(what, "mqtt") == 0)
        return run_mqtt();
    if (strcmp(what, "azure") == 0)
        return run_azure();
    fprintf(stderr, "usage: %s kafka|kafka-local|redis|amqp|mqtt|azure\n", argv[0]);
    return 2;
}
