/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPOSTPROCESS_CFG_H
#define NVDSPOSTPROCESS_CFG_H

#include <glib.h>
#include <string>
#include <vector>

struct NvDsPostprocessCfg {
    guint gpu_id = 0;
    guint unique_id = 1;
    int network_type = 0; /* 0 detector */
    int num_classes = 0;
    int cluster_mode = 4; /* 4 = none (DS) */
    float pre_cluster_threshold = 0.2f;
    std::string output_blob;
    std::vector<std::string> labels;
    gboolean preprocessor_support = FALSE;
};

void nvdspostprocess_cfg_init(NvDsPostprocessCfg *cfg);
gboolean nvdspostprocess_cfg_parse(NvDsPostprocessCfg *cfg, const char *path);

#endif
