/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_APP_H
#define MAINSTREAM_APP_H

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
    guint buffers;          /* buffers that reached the sink tee */
    guint batch_meta;       /* ... of which carried NvDsBatchMeta */
    guint gpu0_mux_batches; /* HIP GPU 0 surface delivered by the mux */
    guint host_mux_batches;
    guint gpu0_infer_input_batches;
    guint host_infer_input_batches;
    guint64 gpu0_hip_compositions;
    guint64 va_direct_imports;
    guint64 va_host_bridges;
    gboolean eos;
    guint sources; /* source bins built (after num-sources expansion) */
    guint sinks;   /* enabled sinks built */
} MainstreamAppStats;

typedef struct {
    const char *cfg_file;  /* -c: deepstream-app INI (.txt) or YAML (.yml/.yaml) */
    const char *input_uri; /* -i: uri for source0 when the config gives none */
    gboolean tiled_text;   /* -t */
    gboolean interactive;  /* runtime keys h/p/r/q on stdin + SIGINT quit */
} MainstreamAppOptions;

/* deepstream-app compatible run: parse the config, build the graph, run
 * PLAYING until EOS, error or quit. 0 = success (EOS with >=1 buffer and
 * NvDsBatchMeta, or user quit); non-zero on config/build/runtime error.
 * stats may be NULL. */
int mainstream_app_run_opts(const MainstreamAppOptions *opts, MainstreamAppStats *stats);

/* Non-interactive shorthand (packet #208 callers). */
int mainstream_app_run(const char *cfg_file_path, MainstreamAppStats *stats);

G_END_DECLS

#endif
