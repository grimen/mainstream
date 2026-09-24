/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Thin C wrapper around the forked Apache-2.0 MuxConfigParser. Does not
 * reimplement keys; regression-tests the parser (MUX-CONTRACT.md).
 */
#include "mux_config.h"

#include "MuxConfigParser.h"

#include <algorithm>
#include <string.h>

extern "C" void gst_nv_mux_config_clear(GstNvMuxParsedConfig *cfg)
{
    if (!cfg)
        return;
    g_free(cfg->sources);
    cfg->sources = NULL;
    cfg->num_sources = 0;
}

extern "C" const GstNvMuxSourceConfig *gst_nv_mux_config_get_source(const GstNvMuxParsedConfig *cfg,
                                                                    guint source_id)
{
    if (!cfg || !cfg->sources)
        return NULL;
    for (guint i = 0; i < cfg->num_sources; i++)
        if (cfg->sources[i].source_id == source_id)
            return &cfg->sources[i];
    return NULL;
}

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
        /* BatchPolicyConfig() only initializes batch_size and the parser
         * writes the other common fields only when a [property] group
         * exists. Start from the MuxConfigParser.h defaults so a file
         * without [property] does not hand back indeterminate values. */
        BatchPolicyConfig cfg;
        cfg.type = NVSTREAMMUX_DEFAULT_PROP_GROUP_BATCH_METHOD_ALGO_TYPE;
        cfg.adaptive_batching = NVSTREAMMUX_DEFAULT_PROP_GROUP_ADAPTIVE_BATCHING;
        cfg.enable_source_rate_control = NVSTREAMMUX_DEFAULT_PROP_GROUP_ENABLE_SOURCE_CONTROL;
        cfg.enable_max_fps_control = NVSTREAMMUX_DEFAULT_PROP_GROUP_MAX_FPS_CONTROL;
        cfg.overall_max_fps_n = NVSTREAMMUX_DEFAULT_PROP_GROUP_OVERALL_MAX_FPS_N;
        cfg.overall_max_fps_d = NVSTREAMMUX_DEFAULT_PROP_GROUP_OVERALL_MAX_FPS_D;
        cfg.overall_min_fps_n = NVSTREAMMUX_DEFAULT_PROP_GROUP_OVERALL_MIN_FPS_N;
        cfg.overall_min_fps_d = NVSTREAMMUX_DEFAULT_PROP_GROUP_OVERALL_MIN_FPS_D;
        cfg.max_same_source_frames = NVSTREAMMUX_DEFAULT_PROP_GROUP_OVERALL_MAX_SAME_SOURCE_FRAMES;
        cfg.batch_size = preset_batch_size;
        if (!parser.ParseConfigs(&cfg, false, 1))
            return FALSE;
        out->batch_size = cfg.batch_size;
        out->max_same_source_frames = cfg.max_same_source_frames;
        out->adaptive_batching = cfg.adaptive_batching ? TRUE : FALSE;
        out->algorithm_type = (guint)cfg.type;
        out->enable_source_rate_control = cfg.enable_source_rate_control ? TRUE : FALSE;
        out->max_fps_control = cfg.enable_max_fps_control ? TRUE : FALSE;
        out->overall_max_fps_n = cfg.overall_max_fps_n;
        out->overall_max_fps_d = cfg.overall_max_fps_d;
        out->overall_min_fps_n = cfg.overall_min_fps_n;
        out->overall_min_fps_d = cfg.overall_min_fps_d;
        if (!cfg.source_props.empty()) {
            out->sources = g_new0(GstNvMuxSourceConfig, cfg.source_props.size());
            for (const auto &kv : cfg.source_props) {
                GstNvMuxSourceConfig *s = &out->sources[out->num_sources++];
                s->source_id = kv.first;
                s->priority = kv.second.priority;
                s->max_fps_n = kv.second.source_max_fps_n;
                s->max_fps_d = kv.second.source_max_fps_d;
                s->min_fps_n = kv.second.source_min_fps_n;
                s->min_fps_d = kv.second.source_min_fps_d;
                s->max_num_frames_per_batch = kv.second.max_num_frames_per_batch;
            }
            std::sort(out->sources, out->sources + out->num_sources,
                      [](const GstNvMuxSourceConfig &a, const GstNvMuxSourceConfig &b) {
                          return a.source_id < b.source_id;
                      });
        }
        return TRUE;
    }
    catch (...) {
        gst_nv_mux_config_clear(out);
        return FALSE;
    }
}
