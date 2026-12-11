/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvds_log under resource limits (includes/nvds_logger.h). nvds_log returns
 * void and has no error channel, so a message it cannot build is dropped:
 * the call returns, nothing is written, and the next message still logs.
 * malloc and strlen are wrapped at link time to stand in for an exhausted
 * heap and for a category plus message too long to size in a size_t.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

#include "nvds_logger.h"

void *__real_malloc(size_t n);
size_t __real_strlen(const char *s);

static int g_fail_malloc;
static int g_malloc_calls;
static const char *g_huge;

void *__wrap_malloc(size_t n)
{
    g_malloc_calls++;
    if (g_fail_malloc)
        return NULL;
    return __real_malloc(n);
}

size_t __wrap_strlen(const char *s)
{
    if (g_huge && s == g_huge)
        return SIZE_MAX / 2;
    return __real_strlen(s);
}

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef void (*log_fn)(void);

/* Runs fn in a child with NVDS_LOG_PERROR=1 and captures its stderr copy. */
static int capture(log_fn fn, char *out, size_t n)
{
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        setenv("NVDS_LOG_PERROR", "1", 1);
        nvds_log_open();
        fn();
        exit(0);
    }
    close(fds[1]);
    size_t got = 0;
    while (got + 1 < n) {
        ssize_t r = read(fds[0], out + got, n - 1 - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    out[got] = 0;
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static char g_long_category[4097];

/* A category longer than any fixed message buffer needs heap memory. */
static void log_long_category_no_heap(void)
{
    g_fail_malloc = 1;
    g_malloc_calls = 0;
    nvds_log(g_long_category, LOG_INFO, "dropped=%d", 1);
    int calls = g_malloc_calls;
    g_fail_malloc = 0;
    nvds_log(DSLOG_CAT_CR, LOG_INFO, "after=%d malloc_calls=%d", 2, calls);
}

static void test_no_heap(void)
{
    char buf[16384];
    CHECK(capture(log_long_category_no_heap, buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "dropped=1") == NULL, "message without memory is dropped");
    CHECK(strstr(buf, "CCCC") == NULL, "no partial category written");
    CHECK(strstr(buf, "DSLOG:CR after=2") != NULL, "the next message still logs");
    CHECK(strstr(buf, "malloc_calls=0") == NULL, "the long category asked for heap memory");
}

/* Category and message whose combined size does not fit in a size_t. */
static void log_unsizable(void)
{
    static const char category[] = "HUGE";
    g_huge = category;
    nvds_log(category, LOG_INFO, "dropped=%d", 3);
    g_huge = NULL;
    nvds_log(DSLOG_CAT_SG, LOG_INFO, "after=%d", 4);
}

static void test_unsizable(void)
{
    char buf[4096];
    CHECK(capture(log_unsizable, buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "dropped=3") == NULL, "unsizable message is dropped");
    CHECK(strstr(buf, "DSLOG:SG after=4") != NULL, "the next message still logs");
}

int main(void)
{
    memset(g_long_category, 'C', sizeof g_long_category - 1);
    test_no_heap();
    test_unsizable();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_logger_alloc: ok\n");
    return 0;
}
