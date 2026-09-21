/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_APP_H
#define MAINSTREAM_APP_H

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
    guint buffers;
    guint batch_meta;
    gboolean eos;
} MainstreamAppStats;

/* YAML-driven test5-shaped graph. 0 = PLAYING→EOS with ≥1 buffer and
 * NvDsBatchMeta; non-zero on error. stats may be NULL. */
int mainstream_app_run(const char *cfg_file_path, MainstreamAppStats *stats);

G_END_DECLS

#endif
