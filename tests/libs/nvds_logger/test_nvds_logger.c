/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvds_logger (frozen includes/nvds_logger.h) — before impl.
 * Observability: NVDS_LOG_PERROR=1 duplicates to stderr (not in the header;
 * production syslog path is unchanged).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

#include "nvds_logger.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int capture_log(const char *category, int prio, const char *fmt_arg, char *out, size_t n)
{
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        setenv("NVDS_LOG_PERROR", "1", 1);
        nvds_log_open();
        nvds_log(category, prio, "tok=%s n=%d", fmt_arg, 7);
        nvds_log_close();
        _exit(0);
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

static void test_macros(void)
{
    CHECK(strcmp(DSLOG_SYSLOG_IDENT, "DSLOG") == 0, "ident");
    CHECK(strcmp(DSLOG_CAT_CR, "DSLOG:CR") == 0, "CR");
    CHECK(strcmp(DSLOG_CAT_SG, "DSLOG:SG") == 0, "SG");
}

static void test_format_and_category(void)
{
    char buf[1024];
    CHECK(capture_log(DSLOG_CAT_CR, LOG_INFO, "xyz", buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "tok=xyz") != NULL, "format string");
    CHECK(strstr(buf, "n=7") != NULL, "format int");
    CHECK(strstr(buf, "DSLOG:CR") != NULL, "category");
}

static void test_null_and_double_open(void)
{
    nvds_log_open();
    nvds_log_open();
    nvds_log(NULL, LOG_ERR, NULL);
    nvds_log(DSLOG_CAT_SG, LOG_DEBUG, "ok");
    nvds_log_close();
    nvds_log_close();
}

int main(void)
{
    test_macros();
    test_format_and_category();
    test_null_and_double_open();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_logger: ok\n");
    return 0;
}
