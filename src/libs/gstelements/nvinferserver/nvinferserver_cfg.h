/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_CFG_H
#define NVINFERSERVER_CFG_H

#include <glib.h>

G_BEGIN_DECLS

#define NVINFERSERVER_CFG_PATH_MAX 4096
#define NVINFERSERVER_CFG_MAX_CLASS_IDS 256
#define NVINFERSERVER_MAX_BATCH_SIZE 1024

#define NVINFERSERVER_NET_DETECTOR 0
#define NVINFERSERVER_NET_CLASSIFIER 1
#define NVINFERSERVER_NET_SEGMENTATION 2
#define NVINFERSERVER_NET_OTHER 100

#define NVINFERSERVER_PROCESS_NONE 0
#define NVINFERSERVER_PROCESS_FULL_FRAME 1
#define NVINFERSERVER_PROCESS_OBJECTS 2

typedef struct NvInferServerCfg {
    gchar onnx_file[NVINFERSERVER_CFG_PATH_MAX];
    gchar model_repo[NVINFERSERVER_CFG_PATH_MAX];
    gchar triton_url[NVINFERSERVER_CFG_PATH_MAX];
    gchar triton_model[256];
    gchar in_name[64];
    guint unique_id;
    guint gpu_id;
    guint batch_size;
    guint interval;
    /* bbox_filter min_width / min_height. 0 means the caller supplies a default. */
    gint min_object_width;
    gint min_object_height;
    /* per-class pre_threshold. 0 means the caller supplies a default. */
    gfloat pre_threshold;
    guint process_mode;
    guint network_type;
    gint operate_on_gie_id;
    gint operate_on_class_ids[NVINFERSERVER_CFG_MAX_CLASS_IDS];
    guint n_operate_on_class_ids;
    gboolean output_tensor_meta;
    gchar labelfile_path[NVINFERSERVER_CFG_PATH_MAX];
    guint num_detected_classes;
    gint infer_c;
    gint infer_h;
    gint infer_w;
    gfloat net_scale;
    /* Not read from config files. 0=auto, 1=ORT+MIGraphX, 2=native MIGraphX. */
    gint infer_provider;
    /* Not read from config files. When set, a failed ORT EP may use native MIGraphX. */
    gint ort_fallback_native;
} NvInferServerCfg;

void nvinferserver_cfg_init(NvInferServerCfg *cfg);
void nvinferserver_cfg_clear(NvInferServerCfg *cfg);
/* YAML / pbtxt subset: infer_config, onnx, batch (+ unique_id, gpu_ids,
 * max_batch_size, input_control, output_control, labelfile_path,
 * num_detected_classes). Unknown keys warn. */
gboolean nvinferserver_cfg_parse(NvInferServerCfg *cfg, const gchar *path, GError **err);
void nvinferserver_cfg_parse_class_ids(NvInferServerCfg *cfg, const gchar *val);

G_END_DECLS
#endif
