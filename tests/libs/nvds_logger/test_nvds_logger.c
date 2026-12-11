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

typedef void (*log_fn)(const void *arg);

/* Runs fn in a child with NVDS_LOG_PERROR=1 and captures the stderr copy of
 * what it logs. Returns the child's exit status. */
static int capture_opt(log_fn fn, const void *arg, char *out, size_t n, int open_first)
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
        if (open_first)
            nvds_log_open();
        fn(arg);
        nvds_log_close();
        exit(0); /* not _exit: run atexit handlers such as coverage dumps */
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

static int capture(log_fn fn, const void *arg, char *out, size_t n)
{
    return capture_opt(fn, arg, out, n, 1);
}

struct tok_log {
    const char *category;
    int prio;
    const char *tok;
};

static void log_tok(const void *arg)
{
    const struct tok_log *t = arg;
    nvds_log(t->category, t->prio, "tok=%s n=%d", t->tok, 7);
}

static int capture_log(const char *category, int prio, const char *fmt_arg, char *out, size_t n)
{
    struct tok_log t = {category, prio, fmt_arg};
    return capture(log_tok, &t, out, n);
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

/* The category is a plain string (header: "a pointer to a string"), so a
 * percent sign in it is printed as-is and never consumes an argument. */
static void test_category_is_not_a_format(void)
{
    char buf[1024];
    CHECK(capture_log("CAT%s%d%n", LOG_INFO, "abc", buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "CAT%s%d%n tok=abc n=7") != NULL, "category printed verbatim");
}

/* Categories are user-defined; no length limit is documented. */
static void test_long_category(void)
{
    char cat[3001];
    memset(cat, 'C', sizeof cat - 1);
    cat[sizeof cat - 1] = 0;
    cat[0] = '%';
    char *buf = malloc(8192);
    CHECK(buf != NULL, "alloc");
    if (!buf)
        return;
    CHECK(capture_log(cat, LOG_WARNING, "long", buf, 8192) == 0, "child");
    char *at = strstr(buf, cat);
    CHECK(at != NULL, "full category present");
    CHECK(at && strstr(at, " tok=long n=7") == at + strlen(cat), "message follows category");
    free(buf);
}

/* A NULL category still logs the message. */
static void test_null_category(void)
{
    char buf[1024];
    CHECK(capture_log(NULL, LOG_NOTICE, "nocat", buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "tok=nocat n=7") != NULL, "message without category");
}

/* data is a printf format: %% prints one percent sign, and %n stores the
 * number of message characters written so far (C printf semantics). */
static void log_count(const void *arg)
{
    (void)arg;
    int before = -1, after = -1;
    nvds_log(DSLOG_CAT_SG, LOG_INFO, "50%% n%n-%s%n|", &before, "xy", &after);
    fprintf(stderr, "\ncounts=%d,%d\n", before, after);
}

static void test_printf_conversions(void)
{
    char buf[1024];
    CHECK(capture(log_count, NULL, buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "DSLOG:SG 50% n-xy|") != NULL, "%% and %s rendered");
    CHECK(strstr(buf, "counts=5,8") != NULL, "%n counts message characters");
}

/* A format that contains the letter n but no %n conversion. */
static void log_letter_n(const void *arg)
{
    (void)arg;
    nvds_log(DSLOG_CAT_CR, LOG_INFO, "name=%s len=%5.2f %c", "nn", 1.5, 'n');
}

static void test_letter_n_is_not_count(void)
{
    char buf[1024];
    CHECK(capture(log_letter_n, NULL, buf, sizeof buf) == 0, "child");
    CHECK(strstr(buf, "DSLOG:CR name=nn len= 1.50 n") != NULL, "plain conversions");
}

/* nvds_log_open is documented as opening the logging connection; like
 * syslog(3) the first nvds_log in a process that never called it still logs. */
static void test_log_without_open(void)
{
    char buf[1024];
    struct tok_log t = {DSLOG_CAT_CR, LOG_INFO, "noopen"};
    CHECK(capture_opt(log_tok, &t, buf, sizeof buf, 0) == 0, "child");
    CHECK(strstr(buf, "DSLOG:CR tok=noopen n=7") != NULL, "logged without nvds_log_open");
}

/* A format whose last conversion is cut off by the end of the string
 * (the letter n, then a lone trailing '%'). What printf prints for it is
 * undefined, but nvds_log must stop at the terminator and return: the
 * process goes on and its next message is logged. */
static void log_trailing_percent(const void *arg)
{
    (void)arg;
    nvds_log(DSLOG_CAT_SG, LOG_INFO, "done %%n %");
    nvds_log(DSLOG_CAT_CR, LOG_INFO, "next=%d", 1);
}

static void test_trailing_percent(void)
{
    char buf[1024];
    CHECK(capture(log_trailing_percent, NULL, buf, sizeof buf) == 0, "child returns");
    CHECK(strstr(buf, "DSLOG:CR next=1") != NULL, "the next message is logged");
}

int main(void)
{
    test_macros();
    test_format_and_category();
    test_category_is_not_a_format();
    test_long_category();
    test_null_category();
    test_printf_conversions();
    test_letter_n_is_not_count();
    test_log_without_open();
    test_trailing_percent();
    /* Last: it connects this process to syslog without NVDS_LOG_PERROR, and
     * the forked captures above must start unconnected. */
    test_null_and_double_open();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_logger: ok\n");
    return 0;
}
