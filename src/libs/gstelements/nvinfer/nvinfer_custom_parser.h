/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_CUSTOM_PARSER_H
#define NVINFER_CUSTOM_PARSER_H

#include "nvinfer_cfg.h"

#include "nvdsinfer.h"
#include "nvdsmeta.h"

#include <stdint.h>

G_BEGIN_DECLS

/* Host view of one output tensor for NvDsInferParseCustomFunc (CPU parse).
 * shape is the full tensor shape, batch first; the parser gets the
 * per-sample inferDims (batch dim dropped, DS SplitFullDims). */
typedef struct NvInferHostLayer {
    const char *name;
    const void *data;
    ProviderDataType data_type;
    const int64_t *shape;
    int32_t shape_len;
} NvInferHostLayer;

typedef struct NvInferClassifierAttr {
    guint index;
    guint value;
    gfloat confidence;
    gchar label[MAX_LABEL_SIZE];
} NvInferClassifierAttr;

/* dlopen custom-lib-path and dlsym parse-bbox-func-name.
 * Missing lib/symbol: GST_ERROR, return FALSE, do not crash. */
gboolean nvinfer_custom_parser_open(const char *lib_path, const char *func_name, void **handle,
                                    void **func);
void nvinfer_custom_parser_close(void *handle);
/* Private opt-in, queried once. Identical callback names without this capability
 * remain on the external CPU callback path. */
__attribute__((visibility("hidden"))) gboolean nvinfer_custom_parser_yolo_gpu(void *handle,
                                                                              void *func);

/* Call NvDsInferParseCustomFunc. TRUE if the parser returned true.
 * *out_objs is g_new0 (caller g_free); may be NULL when n==0. */
gboolean nvinfer_custom_parse_bbox(void *func, const NvInferHostLayer *layers, int n_layers,
                                   const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                   unsigned net_c, NvDsInferObjectDetectionInfo **out_objs,
                                   int *out_n);

gboolean nvinfer_custom_parse_classifier(void *func, const NvInferHostLayer *layers, int n_layers,
                                         const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                         unsigned net_c, NvInferClassifierAttr **out_attrs,
                                         int *out_n);

/* segmentation-output-order 1 transposes NHWC→NCHW before the .so runs.
 * class_map and prob_map are g_malloc'd (caller g_free). */
gboolean nvinfer_custom_parse_segmentation(void *func, const NvInferHostLayer *layers, int n_layers,
                                           const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                           unsigned net_c, int **class_map, float **prob_map,
                                           unsigned *out_classes, unsigned *out_width,
                                           unsigned *out_height);

/* Mask pointers inside *out_objs are malloc'd by the parser (caller free). */
gboolean nvinfer_custom_parse_instance_mask(void *func, const NvInferHostLayer *layers,
                                            int n_layers, const NvInferCfg *cfg, unsigned net_w,
                                            unsigned net_h, unsigned net_c,
                                            NvDsInferInstanceMaskInfo **out_objs, int *out_n);

G_END_DECLS

#endif
