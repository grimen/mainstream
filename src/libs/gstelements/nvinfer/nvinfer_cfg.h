/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_CFG_H
#define NVINFER_CFG_H

#include "provider.h"

#include <glib.h>

G_BEGIN_DECLS

#define NVINFER_CFG_PATH_MAX 4096
#define NVINFER_CFG_FUNC_MAX 1024
#define NVINFER_CFG_MAX_LABELS 1024
#define NVINFER_CFG_MAX_OFFSETS 4
#define NVINFER_CFG_MAX_CLASS_IDS 256

typedef struct NvInferCfg {
    gchar onnx_file[NVINFER_CFG_PATH_MAX];
    gchar engine_file[NVINFER_CFG_PATH_MAX];
    gchar label_path[NVINFER_CFG_PATH_MAX];
    guint batch_size;
    guint unique_id;
    guint gpu_id;
    guint interval;
    guint network_mode; /* 0 FP32, 1 INT8, 2 FP16 */
    guint network_type; /* 0 Detector … 100 Other */
    guint num_classes;
    guint cluster_mode;   /* 0 groupRect, 1 DBSCAN, 2 NMS, 3 hybrid, 4 none */
    gint group_threshold; /* OpenCV groupRect; 0 disables (DS) */
    gfloat eps;           /* DBSCAN neighborhood (1-IoU) / groupRect SimilarRects */
    gfloat dbscan_min_score;
    guint process_mode;     /* 1 primary, 2 secondary */
    gint operate_on_gie_id; /* -1 = all GIEs */
    gint operate_on_class_ids[NVINFER_CFG_MAX_CLASS_IDS];
    guint n_operate_on_class_ids; /* 0 = all classes */
    gfloat classifier_threshold;
    guint min_input_object_width;
    guint min_input_object_height;
    guint max_input_object_width; /* 0 = no max */
    guint max_input_object_height;
    gfloat net_scale;
    gfloat offsets[NVINFER_CFG_MAX_OFFSETS];
    guint n_offsets;
    guint color_format; /* 0 RGB, 1 BGR, 2 GRAY */
    gint infer_c;
    gint infer_h;
    gint infer_w;
    guint network_input_order; /* 0 NCHW, 1 NHWC */
    gboolean maintain_aspect;
    gboolean symmetric_padding;
    gboolean output_tensor_meta;
    gboolean output_instance_mask;
    gchar custom_lib_path[NVINFER_CFG_PATH_MAX];
    gchar parse_bbox_func_name[NVINFER_CFG_FUNC_MAX];
    gchar parse_bbox_instance_mask_func_name[NVINFER_CFG_FUNC_MAX];
    /* TRT calibrator path. Parsed, unused in v1 (manual MIGraphX quantize). */
    gchar int8_calib_file[NVINFER_CFG_PATH_MAX];
    gfloat precluster;
    gfloat nms_iou;
    gint topk;
    gchar **labels;
    guint n_labels;
} NvInferCfg;

void nvinfer_cfg_init(NvInferCfg *cfg);
void nvinfer_cfg_clear(NvInferCfg *cfg);
/* Parse a DS nvinfer INI. Unknown keys warn and continue (fork behavior).
 * Only keys from nvinfer-config-keys.txt are accepted; none are invented. */
gboolean nvinfer_cfg_parse_ini(NvInferCfg *cfg, const gchar *path, GError **err);
void nvinfer_cfg_parse_class_ids(NvInferCfg *cfg, const gchar *val);
/* DS network-mode 0/1/2 → NV_PROV_FP32/INT8/FP16. Not a no-op store. */
ProviderPrecision nvinfer_cfg_provider_precision(const NvInferCfg *cfg);
/* model_path aliases cfg->onnx_file. cache_dir / fallback left unset. */
void nvinfer_cfg_to_provider(const NvInferCfg *cfg, ProviderConfig *pc);
/* Secondary ROI gates: operate-on-gie-id / operate-on-class-ids / min-max size. */
gboolean nvinfer_cfg_select_object(const NvInferCfg *cfg, gint unique_component_id, gint class_id,
                                   gfloat width, gfloat height);

G_END_DECLS
#endif
