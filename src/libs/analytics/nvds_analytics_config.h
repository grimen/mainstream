/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsanalytics key-file config -> per-stream StreamInfo.
 *
 * Same key/group names and defaults as the Apache DS 9.1 parser
 * (src/gst-plugins/gst-nvdsanalytics/nvdsanalytics_property_parser.cpp) and
 * the sample config_nvdsanalytics.txt. Only [property], [line-crossing-stream-N]
 * and [direction-detection-stream-N] are parsed here. [roi-filtering-stream-N]
 * and [overcrowding-stream-N] are skipped for now (#351) and other groups are
 * ignored.
 */
#ifndef MAINSTREAM_NVDS_ANALYTICS_CONFIG_H
#define MAINSTREAM_NVDS_ANALYTICS_CONFIG_H

#include <cstdint>
#include <string>
#include <unordered_map>

#include "nvds_analytics.h"

struct NvDsAnalyticsConfig {
    /** [property] enable */
    bool enable = true;
    /** [property] config-width / config-height: the frame size the coordinates refer to */
    uint32_t config_width = 0;
    uint32_t config_height = 0;
    /** [property] obj-cnt-win-in-ms; 0 when not set */
    uint32_t obj_cnt_win_in_ms = 0;
    /** Per-stream analytics, keyed by the N in "<group>-stream-N" (pad index) */
    std::unordered_map<int, StreamInfo> stream_info;
};

/**
 * Parse an nvdsanalytics config file. Returns false on error and, if @err is
 * set, stores a readable message there. @cfg is overwritten on success only.
 */
bool nvds_analytics_parse_config_file(const char *path, NvDsAnalyticsConfig &cfg,
                                      std::string *err = nullptr);

/** Same as nvds_analytics_parse_config_file() but reads the config from memory. */
bool nvds_analytics_parse_config_data(const char *data, NvDsAnalyticsConfig &cfg,
                                      std::string *err = nullptr);

#endif
