/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Thin C wrapper around the forked Apache-2.0 MuxConfigParser. Does not
 * reimplement keys; regression-tests the parser (MUX-CONTRACT.md).
 */
#include "mux_config.h"

#include "MuxConfigParser.h"

#include <string.h>

extern "C" gboolean gst_nv_mux_config_parse(const gchar *path, guint preset_batch_size,
                                            GstNvMuxParsedConfig *out)
{
    if (!path || !path[0] || !out)
        return FALSE;
    memset(out, 0, sizeof(*out));
    try {
        MuxConfigParser parser;
        if (!parser.SetConfigFile(path))
            return FALSE;
        BatchPolicyConfig cfg;
        cfg.batch_size = preset_batch_size;
        if (!parser.ParseConfigs(&cfg, false, 1))
            return FALSE;
        out->batch_size = cfg.batch_size;
        out->max_same_source_frames = cfg.max_same_source_frames;
        out->adaptive_batching = cfg.adaptive_batching ? TRUE : FALSE;
        out->algorithm_type = (guint)cfg.type;
        out->enable_source_rate_control = cfg.enable_source_rate_control ? TRUE : FALSE;
        out->overall_max_fps_n = cfg.overall_max_fps_n;
        out->overall_max_fps_d = cfg.overall_max_fps_d;
        out->overall_min_fps_n = cfg.overall_min_fps_n;
        out->overall_min_fps_d = cfg.overall_min_fps_d;
        auto it = cfg.source_props.find(0);
        if (it != cfg.source_props.end()) {
            out->src0_priority = it->second.priority;
            out->src0_max_fps_n = it->second.source_max_fps_n;
            out->src0_max_fps_d = it->second.source_max_fps_d;
            out->src0_min_fps_n = it->second.source_min_fps_n;
            out->src0_min_fps_d = it->second.source_min_fps_d;
            out->src0_max_num_frames_per_batch = it->second.max_num_frames_per_batch;
        }
        return TRUE;
    }
    catch (...) {
        return FALSE;
    }
}
