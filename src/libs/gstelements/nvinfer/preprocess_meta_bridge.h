/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_PREPROCESS_META_BRIDGE_H
#define NVINFER_PREPROCESS_META_BRIDGE_H

#include "nvdsmeta.h"
#include "nvds_roi_meta.h"

G_BEGIN_DECLS

typedef struct NvInferPreprocessUnit {
    const float *tensor;
    int channels, height, width;
    int sequence; /* 0 for a 4D tensor; temporal length for NCDHW */
    int device;
    guint gpu_id;
    NvDsFrameMeta *frame;
    NvDsObjectMeta *object;
    NvDsRoiMeta roi;
    NvDsRoiMeta *roi_live; /* preprocess batch vector element; null for 4D */
    const char *tensor_name;
    int batch_n;
    int shape_len;
    int shape[8];
} NvInferPreprocessUnit;

typedef gboolean (*NvInferPreprocessConsume)(const NvInferPreprocessUnit *unit, gpointer user);

/* 0: no matching target; positive: consumed units; -1: invalid metadata or callback failure. */
int nvinfer_preprocess_meta_foreach(NvDsBatchMeta *batch, guint unique_id, guint order,
                                    NvInferPreprocessConsume consume, gpointer user, gchar **error);

G_END_DECLS
#endif
