/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <syslog.h>
#include <assert.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
static int receiver = -1;
static void close_receiver(void)
{
    if (receiver >= 0) {
        close(receiver);
        unlink("/dev/log");
    }
}
#include "nvds_logger.h"
static const char *perf_names[] = {"nvds_log_open", "nvds_log_close", "nvds_log"};
static const int perf_serial = 1;
struct perf_fixture {
    int unused;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argv;
    if (argc == 2)
        return;
    /* Canonical runs use a fresh container's private /dev, never host syslog. */
    assert(getenv("INTERFACE_PERF_SYSLOG_RECEIVER") &&
           !strcmp(getenv("INTERFACE_PERF_SYSLOG_RECEIVER"), "1"));
    assert(access("/dev/log", F_OK) != 0);
    receiver = socket(AF_UNIX, SOCK_DGRAM, 0);
    assert(receiver >= 0);
    struct sockaddr_un address = {0};
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, "/dev/log");
    assert(bind(receiver, (struct sockaddr *)&address, sizeof(address)) == 0);
    assert(!atexit(close_receiver));
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    (void)f;
    nvds_log_close();
    if (which)
        nvds_log_open();
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    (void)f;
    if (which == 0)
        nvds_log_open();
    else if (which == 1)
        nvds_log_close();
    else
        nvds_log(DSLOG_CAT_CR, LOG_ERR, "frame=%u source=%u objects=%u", 42u, 7u, 8u);
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    (void)f;
    if (which == 2) {
        struct pollfd ready = {.fd = receiver, .events = POLLIN};
        assert(poll(&ready, 1, 1000) == 1);
        char message[4096];
        ssize_t length = recv(receiver, message, sizeof(message) - 1, 0);
        assert(length > 0);
        message[length] = 0;
        assert(strstr(message, "frame=42 source=7 objects=8"));
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)f;
    (void)which;
    nvds_log_close();
}
#include "bench_driver.h"
