/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPOSTPROCESS_CFG_H
#define NVDSPOSTPROCESS_CFG_H

#include <glib.h>
#include <map>
#include <string>
#include <vector>

struct NvDsPostprocessClassCfg {
    bool has_threshold = false;
    float threshold = 0.f;
    bool has_nms_iou = false;
    float nms_iou = 0.f;
    bool has_topk = false;
    int topk = -1;
    bool has_eps = false;
    float eps = 0.f;
    bool has_min_boxes = false;
    int min_boxes = 0;
    bool has_dbscan_score = false;
    float dbscan_score = 0.f;
};

struct NvDsPostprocessCfg {
    guint gpu_id = 0;
    guint unique_id = 1;
    int network_type = 0; /* 0 detector */
    int num_classes = 0;
    int cluster_mode = 4; /* 4 = none (DS) */
    float pre_cluster_threshold = 0.2f;
    float nms_iou_threshold = 0.5f;
    int topk = -1;
    float eps = 0.7f;
    int min_boxes = 0;
    float dbscan_min_score = 0.f;
    float classifier_threshold = 0.f;
    float segmentation_threshold = 0.f;
    int segmentation_output_order = 0; /* 0 NCHW, 1 NHWC */
    std::string classifier_type;
    int process_mode = 1;
    std::vector<int> operate_on_class_ids;
    std::map<int, NvDsPostprocessClassCfg> class_attrs;
    std::string output_blob;
    std::vector<std::string> output_blobs;
    std::vector<std::string> labels;
    std::vector<std::vector<std::string>> label_rows;
    gboolean preprocessor_support = FALSE;
};

void nvdspostprocess_cfg_init(NvDsPostprocessCfg *cfg);
gboolean nvdspostprocess_cfg_parse(NvDsPostprocessCfg *cfg, const char *path);

#endif
