/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_logger — syslog-backed nvds_log (frozen includes/nvds_logger.h).
 */
#include "nvds_logger.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

static pthread_once_t g_connected = PTHREAD_ONCE_INIT;
static atomic_int log_options = -1;

void nvds_log_open(void)
{
    if (atomic_load_explicit(&log_options, memory_order_acquire) < 0) {
        int expected = -1;
        int options = getenv("NVDS_LOG_PERROR") ? LOG_PERROR : 0;
        atomic_compare_exchange_strong_explicit(&log_options, &expected, options,
                                                memory_order_release, memory_order_relaxed);
    }
}

void nvds_log_close(void)
{
    /* Performance: the syslog transport is process-global and shared with
     * other users. Keep its one cached connection across close/open cycles
     * instead of reconnecting; options set before the first message apply. */
}

/* %n counts message bytes, not a prepended category. It also must retain
 * the caller's original format storage for fortified printf implementations. */
static int has_count_conversion(const char *format)
{
    if (!strchr(format, 'n'))
        return 0;
    for (const char *c = format; *c; ++c) {
        if (*c != '%')
            continue;
        do {
            ++c;
        } while (*c && !strchr("diouxXfFeEgGaAcspn%mbBCS", *c));
        if (*c == 'n')
            return 1;
        if (!*c)
            break;
    }
    return 0;
}

/* Opens the shared connection once, lazily, at the first message. */
static void connect_syslog(void)
{
    openlog(DSLOG_SYSLOG_IDENT, atomic_load_explicit(&log_options, memory_order_relaxed), LOG_USER);
}

void nvds_log(const char *category, int priority, const char *data, ...)
{
    if (!data)
        return;
    if (atomic_load_explicit(&log_options, memory_order_acquire) < 0)
        nvds_log_open();
    pthread_once(&g_connected, connect_syslog);
    const char *cat = category ? category : DSLOG_SYSLOG_IDENT;
    if (has_count_conversion(data)) {
        char message[2048];
        va_list ap;
        va_start(ap, data);
        vsnprintf(message, sizeof(message), data, ap);
        va_end(ap);
        syslog(priority, "%s %s", cat, message);
        return;
    }
    /* Forward the arguments once. Escape category percent signs because the
     * category is data, while the message is a printf format. */
    size_t cat_len = strlen(cat), data_len = strlen(data);
    if (cat_len > (SIZE_MAX - data_len - 2) / 2)
        return;
    size_t capacity = cat_len * 2 + data_len + 2;
    char local[2048];
    char *format = capacity <= sizeof(local) ? local : malloc(capacity);
    if (!format)
        return;
    char *out = format;
    for (const char *c = cat; *c; ++c) {
        if (*c == '%')
            *out++ = '%';
        *out++ = *c;
    }
    *out++ = ' ';
    memcpy(out, data, data_len + 1);
    va_list ap;
    va_start(ap, data);
    vsyslog(priority, format, ap);
    va_end(ap);
    if (format != local)
        free(format);
}
