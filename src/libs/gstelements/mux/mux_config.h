/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_MUX_CONFIG_H
#define GST_NV_MUX_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/* One [source-config-N] group (MuxConfigParser NvStreammuxSourceProps). */
typedef struct {
    guint source_id;
    guint priority;
    guint max_fps_n;
    guint max_fps_d;
    guint min_fps_n;
    guint min_fps_d;
    guint max_num_frames_per_batch;
} GstNvMuxSourceConfig;

/* C view of MuxConfigParser BatchPolicyConfig (MUX-CONTRACT.md keys). Common
 * keys the file does not set carry the MuxConfigParser.h defaults. */
typedef struct {
    guint batch_size;
    guint max_same_source_frames;
    gboolean adaptive_batching;
    guint algorithm_type; /* 0 none, 1 round-robin, 2 priority */
    gboolean enable_source_rate_control;
    gboolean max_fps_control;
    guint overall_max_fps_n;
    guint overall_max_fps_d;
    guint overall_min_fps_n;
    guint overall_min_fps_d;
    GstNvMuxSourceConfig *sources; /* sorted by source_id; owned */
    guint num_sources;
} GstNvMuxParsedConfig;

/* Thin wrapper around the forked MuxConfigParser (YAML .yml/.yaml or INI).
 * preset_batch_size is the GObject batch-size: kept if the file omits
 * batch-size and the preset is non-zero (parser contract). On success the
 * caller releases out with gst_nv_mux_config_clear(). */
gboolean gst_nv_mux_config_parse(const gchar *path, guint preset_batch_size,
                                 GstNvMuxParsedConfig *out);

/* Frees the source list; safe on a cleared or zeroed config. */
void gst_nv_mux_config_clear(GstNvMuxParsedConfig *cfg);

/* The [source-config-<source_id>] group, or NULL if the file has none. */
const GstNvMuxSourceConfig *gst_nv_mux_config_get_source(const GstNvMuxParsedConfig *cfg,
                                                         guint source_id);

G_END_DECLS

#endif
