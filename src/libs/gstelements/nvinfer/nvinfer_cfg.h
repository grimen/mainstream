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
#define NVINFER_CFG_MAX_OUTPUT_NAMES 32
#define NVINFER_CFG_OUTPUT_NAME_MAX 64

enum {
    NVINFER_CLASS_PRECLUSTER = 1u << 0,
    NVINFER_CLASS_POSTCLUSTER = 1u << 1,
    NVINFER_CLASS_MIN_W = 1u << 2,
    NVINFER_CLASS_MIN_H = 1u << 3,
    NVINFER_CLASS_MAX_W = 1u << 4,
    NVINFER_CLASS_MAX_H = 1u << 5,
    NVINFER_CLASS_BORDER = 1u << 6,
    NVINFER_CLASS_BG = 1u << 7,
    NVINFER_CLASS_NMS_IOU = 1u << 8,
    NVINFER_CLASS_TOPK = 1u << 9,
    NVINFER_CLASS_EPS = 1u << 10,
    NVINFER_CLASS_DBSCAN_SCORE = 1u << 11,
    NVINFER_CLASS_GROUP_THRESHOLD = 1u << 12,
    NVINFER_CLASS_ROI_TOP = 1u << 13,
    NVINFER_CLASS_ROI_BOTTOM = 1u << 14,
    NVINFER_CLASS_MIN_BOXES = 1u << 15,
};

typedef struct NvInferClassAttrs {
    guint mask;
    gfloat precluster;
    gfloat postcluster;
    guint min_width, min_height, max_width, max_height;
    gfloat border_rgba[4];
    gfloat bg_rgba[4];
    gfloat nms_iou, eps, dbscan_min_score;
    gint topk, group_threshold, min_boxes;
    guint roi_top_offset, roi_bottom_offset;
} NvInferClassAttrs;

typedef struct NvInferCfg {
    gchar onnx_file[NVINFER_CFG_PATH_MAX];
    gchar engine_file[NVINFER_CFG_PATH_MAX];
    gchar label_path[NVINFER_CFG_PATH_MAX];
    guint batch_size;
    guint unique_id;
    guint gpu_id;
    guint interval;
    guint stabilize_buffer_count;
    guint network_mode; /* 0 FP32, 1 INT8, 2 FP16 */
    guint network_type; /* 0 Detector … 100 Other */
    guint num_classes;
    guint cluster_mode;   /* 0 groupRect, 1 DBSCAN, 2 NMS, 3 hybrid, 4 none */
    gint group_threshold; /* OpenCV groupRect; 0 disables (DS) */
    gfloat eps;           /* DBSCAN neighborhood (1-IoU) / groupRect SimilarRects */
    gfloat dbscan_min_score;
    guint process_mode; /* 1 primary, 2 secondary */
    gboolean classifier_async_mode;
    guint secondary_reinfer_interval;
    guint roi_top_offset;
    guint roi_bottom_offset;
    gboolean clip_object_outside_roi;
    gboolean crop_objects_to_roi_boundary;
    gint operate_on_gie_id; /* -1 = all GIEs */
    gint operate_on_class_ids[NVINFER_CFG_MAX_CLASS_IDS];
    guint n_operate_on_class_ids; /* 0 = all classes */
    gint filter_out_class_ids[NVINFER_CFG_MAX_CLASS_IDS];
    guint n_filter_out_class_ids;
    gfloat classifier_threshold;
    gchar classifier_type[256];
    gchar output_blob_names[NVINFER_CFG_MAX_OUTPUT_NAMES][NVINFER_CFG_OUTPUT_NAME_MAX];
    guint n_output_blob_names;
    gboolean dump_input_tensor;
    gboolean dump_output_tensor;
    gboolean overwrite_input_tensor;
    gboolean overwrite_output_tensor;
    gboolean raw_output_file_write;
    gchar ip_tensor_file[NVINFER_CFG_PATH_MAX];
    gchar **op_tensor_files;
    guint n_op_tensor_files;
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
    gboolean input_tensor_meta;
    gboolean output_instance_mask;
    gchar custom_lib_path[NVINFER_CFG_PATH_MAX];
    gchar parse_bbox_func_name[NVINFER_CFG_FUNC_MAX];
    gchar parse_classifier_func_name[NVINFER_CFG_FUNC_MAX];
    gchar parse_bbox_instance_mask_func_name[NVINFER_CFG_FUNC_MAX];
    gchar parse_segmentation_func_name[NVINFER_CFG_FUNC_MAX];
    gboolean auto_inc_mem;
    gboolean disable_output_host_copy;
    gboolean warmup_engine;
    gfloat max_gpu_mem_per; /* 0 = no cap; else percent of hipMemGetInfo total */
    guint tensor_meta_pool_size; /* 0 = unbounded g_new */
    gchar mean_file[NVINFER_CFG_PATH_MAX]; /* raw float32 NCHW, C*H*W */
    guint scaling_compute_hw; /* 0 default HIP, 1 HIP, 2 VA/CPU (no VIC) */
    guint scaling_filter; /* 0 nearest, 1 bilinear */
    guint segmentation_output_order; /* 0 NCHW, 1 NHWC */
    gfloat segmentation_threshold;
    gint min_boxes; /* -1 unset (DBSCAN uses 1); 0 is an explicit value */
    /* Portable FP32 corpus (mainstream-int8-calib 1). Applied when network-mode=1.
     * Not a TensorRT calibration cache. */
    gchar int8_calib_file[NVINFER_CFG_PATH_MAX];
    gfloat precluster;
    gfloat postcluster;
    gfloat nms_iou;
    gint topk;
    guint min_detected_width;
    guint min_detected_height;
    guint max_detected_width;
    guint max_detected_height;
    gfloat border_rgba[4];
    gfloat bg_rgba[4];
    gboolean has_border_color;
    gboolean has_bg_color;
    NvInferClassAttrs class_attrs[NVINFER_CFG_MAX_CLASS_IDS];
    gchar **labels;
    guint n_labels;
    /* labels[label_rows[i]] starts line i of the labels file; a classifier's
     * output layer i takes its class labels from line i (DS parseLabelsFile). */
    guint *label_rows;
    guint n_label_rows;
    /* raw-output-generated-callback / -userdata (gstnvdsinfer.h). Not config
     * keys: a config reload keeps them. */
    gpointer raw_output_cb;
    gpointer raw_output_cb_ud;
    /* Set by nvinferaudio, whose [class-attrs-*] threshold is its classifier
     * threshold rather than the deprecated pre-cluster-threshold alias. */
    gboolean class_threshold_is_classifier;
} NvInferCfg;

void nvinfer_cfg_init(NvInferCfg *cfg);
void nvinfer_cfg_clear(NvInferCfg *cfg);
/* Parse a DS nvinfer INI or YAML (.yml/.yaml). Unknown keys warn and continue.
 * Only keys from nvinfer-config-keys.txt are accepted; none are invented. */
gboolean nvinfer_cfg_parse_ini(NvInferCfg *cfg, const gchar *path, GError **err);
void nvinfer_cfg_parse_class_ids(NvInferCfg *cfg, const gchar *val);
void nvinfer_cfg_parse_filter_ids(NvInferCfg *cfg, const gchar *val);
/* DS network-mode 0/1/2 → NV_PROV_FP32/INT8/FP16. Not a no-op store. */
ProviderPrecision nvinfer_cfg_provider_precision(const NvInferCfg *cfg);
/* model_path aliases cfg->onnx_file. cache_dir / fallback left unset. */
void nvinfer_cfg_to_provider(const NvInferCfg *cfg, ProviderConfig *pc);
/* Secondary ROI gates: operate-on-gie-id / operate-on-class-ids / min-max size. */
gboolean nvinfer_cfg_select_object(const NvInferCfg *cfg, gint unique_component_id, gint class_id,
                                   gfloat width, gfloat height);
/* Post-cluster metadata gate from the open class-attrs and filter-out keys. */
gboolean nvinfer_cfg_keep_detection(const NvInferCfg *cfg, gint class_id, gfloat confidence,
                                    gfloat width, gfloat height);
gfloat nvinfer_cfg_precluster_for_class(const NvInferCfg *cfg, gint class_id);
/* 1-based buffer sequence; the first N buffers bypass inference. */
gboolean nvinfer_cfg_buffer_stabilized(const NvInferCfg *cfg, guint64 buffer_index);
/* Reorder a provider's outputs according to output-blob-names. Caller frees *selected. */
gboolean nvinfer_cfg_select_outputs(const NvInferCfg *cfg, const ProviderTensor *outputs,
                                    int32_t n_outputs, ProviderTensor **selected,
                                    int32_t *n_selected);

G_END_DECLS
#endif
