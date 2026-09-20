/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_logger — syslog-backed nvds_log (frozen includes/nvds_logger.h).
 */
#include "nvds_logger.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

static int g_open;

void nvds_log_open(void)
{
    int opt = LOG_PID | LOG_NDELAY;
    if (getenv("NVDS_LOG_PERROR"))
        opt |= LOG_PERROR;
    openlog(DSLOG_SYSLOG_IDENT, opt, LOG_USER);
    g_open = 1;
}

void nvds_log_close(void)
{
    if (g_open)
        closelog();
    g_open = 0;
}

void nvds_log(const char *category, int priority, const char *data, ...)
{
    if (!data)
        return;
    if (!g_open)
        nvds_log_open();
    char msg[2048];
    va_list ap;
    va_start(ap, data);
    vsnprintf(msg, sizeof msg, data, ap);
    va_end(ap);
    const char *cat = category ? category : DSLOG_SYSLOG_IDENT;
    syslog(priority, "%s %s", cat, msg);
}
