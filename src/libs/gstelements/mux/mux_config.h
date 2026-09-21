/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_MUX_CONFIG_H
#define GST_NV_MUX_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/* C view of MuxConfigParser BatchPolicyConfig (MUX-CONTRACT.md keys). */
typedef struct {
    guint batch_size;
    guint max_same_source_frames;
    gboolean adaptive_batching;
    guint algorithm_type;
    gboolean enable_source_rate_control;
    guint overall_max_fps_n;
    guint overall_max_fps_d;
    guint overall_min_fps_n;
    guint overall_min_fps_d;
    guint src0_priority;
    guint src0_max_fps_n;
    guint src0_max_fps_d;
    guint src0_min_fps_n;
    guint src0_min_fps_d;
    guint src0_max_num_frames_per_batch;
} GstNvMuxParsedConfig;

/* Thin wrapper around the forked MuxConfigParser (YAML .yml/.yaml or INI).
 * preset_batch_size is the GObject batch-size: kept if the file omits
 * batch-size and the preset is non-zero (parser contract). */
gboolean gst_nv_mux_config_parse(const gchar *path, guint preset_batch_size,
                                 GstNvMuxParsedConfig *out);

G_END_DECLS

#endif
