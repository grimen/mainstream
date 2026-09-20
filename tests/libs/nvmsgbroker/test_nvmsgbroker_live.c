/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: kafka://127.0.0.1:9092 and redis://127.0.0.1:6379 live send.
 * Connect fail / missing daemon / adapter not compiled → print SKIP, exit 0.
 * If the server is up, a small payload must send successfully.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "nvds_msgapi.h"

#if defined(MAINSTREAM_HAVE_RDKAFKA) || defined(MAINSTREAM_HAVE_HIREDIS)
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

static const uint8_t k_payload[] = "{\"t\":\"nvmsg-brokers-live\"}";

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

static int live_send(const char *conn, const char *topic)
{
    NvDsMsgApiHandle h = nvds_msgapi_connect((char *)conn, NULL, NULL);
    if (!h)
        return -1;
    NvDsMsgApiErrorType err = nvds_msgapi_send(h, (char *)topic, k_payload, sizeof k_payload - 1);
    nvds_msgapi_do_work(h);
    nvds_msgapi_disconnect(h);
    return err == NVDS_MSGAPI_OK ? 0 : 1;
}
#endif

static int run_kafka(void)
{
#ifdef MAINSTREAM_HAVE_RDKAFKA
    /* rdkafka constructs a producer without a broker; probe 9092 first. */
    if (!tcp_reachable("127.0.0.1", 9092, 400)) {
        printf("SKIP kafka://127.0.0.1:9092 (no broker)\n");
        return 0;
    }
    int rc = live_send("kafka://127.0.0.1:9092", "mainstream-live");
    if (rc < 0) {
        printf("SKIP kafka://127.0.0.1:9092 (connect fail)\n");
        return 0;
    }
    if (rc != 0) {
        fprintf(stderr, "FAIL kafka://127.0.0.1:9092 send\n");
        return 1;
    }
    printf("kafka://127.0.0.1:9092 live: ok\n");
    return 0;
#else
    printf("SKIP kafka://127.0.0.1:9092 (rdkafka not in this build)\n");
    return 0;
#endif
}

static int run_redis(void)
{
#ifdef MAINSTREAM_HAVE_HIREDIS
    if (!tcp_reachable("127.0.0.1", 6379, 400)) {
        printf("SKIP redis://127.0.0.1:6379 (no redis)\n");
        return 0;
    }
    int rc = live_send("redis://127.0.0.1:6379", "mainstream-live");
    if (rc < 0) {
        printf("SKIP redis://127.0.0.1:6379 (connect fail)\n");
        return 0;
    }
    if (rc != 0) {
        fprintf(stderr, "FAIL redis://127.0.0.1:6379 send\n");
        return 1;
    }
    printf("redis://127.0.0.1:6379 live: ok\n");
    return 0;
#else
    printf("SKIP redis://127.0.0.1:6379 (hiredis not in this build)\n");
    return 0;
#endif
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "";
    if (strcmp(what, "kafka") == 0)
        return run_kafka();
    if (strcmp(what, "redis") == 0)
        return run_redis();
    fprintf(stderr, "usage: %s kafka|redis\n", argv[0]);
    return 2;
}
