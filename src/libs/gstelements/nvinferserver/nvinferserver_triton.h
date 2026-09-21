/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_TRITON_H
#define NVINFERSERVER_TRITON_H

#include <glib.h>

G_BEGIN_DECLS

/* Optional Triton HTTP client. Never starts a server. FALSE if curl/url missing
 * or /v2/health/ready is not 200. */
gboolean nvinferserver_triton_http_ready(const char *url_or_hostport);

G_END_DECLS
#endif
