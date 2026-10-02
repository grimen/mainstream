/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPREPROCESS_CFG_H
#define NVDSPREPROCESS_CFG_H

#include <glib.h>
#include <string>
#include <vector>

struct NvDsPreprocessRoi {
    float left = 0.f;
    float top = 0.f;
    float width = 0.f;
    float height = 0.f;
};

struct NvDsPreprocessGroup {
    std::string name;
    std::vector<int> src_ids;
    gboolean process_on_roi = FALSE;
    gboolean process_on_all_objects = TRUE;
    std::vector<int> operate_on_class_ids;
    int input_object_min_width = 0;
    int input_object_min_height = 0;
    int input_object_max_width = 0;
    int input_object_max_height = 0;
    /* rois[src_id] from roi-params-src-N (left,top,width,height) × N */
    std::vector<std::pair<int, std::vector<NvDsPreprocessRoi>>> rois;
};

struct NvDsPreprocessCfg {
    gboolean enable = TRUE;
    guint unique_id = 15;
    guint gpu_id = 0;
    gboolean process_on_frame = TRUE;
    gint operate_on_gie_id = -1;
    std::vector<guint64> target_unique_ids;
    std::string target_unique_ids_str;
    gint processing_width = 640;
    gint processing_height = 480;
    gboolean maintain_aspect_ratio = FALSE;
    gboolean symmetric_padding = FALSE;
    int network_input_order = 0; /* 0=NCHW 1=NHWC */
    std::vector<int> network_input_shape;
    int network_color_format = 0; /* 0=RGB 1=BGR 2=GRAY */
    int tensor_data_type = 0;     /* NvDsDataType_FP32 */
    std::string tensor_name;
    std::string config_path;
    std::string custom_lib_path;
    std::string custom_tensor_function;
    std::string custom_transform_function;
    gboolean unsupported_custom_callback = FALSE;
    /* CustomSequenceTensorPreparation is a real 5D sequence path. Any other
     * custom callback keeps the historical CUDA ABI rejection. */
    gboolean sequence_custom = FALSE;
    std::string custom_lib_path;
    std::string custom_tensor_function;
    std::string custom_transform_function;
    std::vector<std::pair<std::string, std::string>> user_configs;
    std::string error_reason;
    int test_fail_after_chunks = -1; /* internal failure injection; not a config key */
    float pixel_norm = 1.f;
    float offsets[3] = {0.f, 0.f, 0.f};
    std::vector<NvDsPreprocessGroup> groups;
};

void nvdspreprocess_cfg_init(NvDsPreprocessCfg *cfg);
gboolean nvdspreprocess_cfg_parse(NvDsPreprocessCfg *cfg, const char *path);

#endif
