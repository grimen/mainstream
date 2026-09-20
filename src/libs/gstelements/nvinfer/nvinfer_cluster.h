/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_CLUSTER_H
#define NVINFER_CLUSTER_H

#include "nvinfer_cfg.h"

#include "nvdsinfer.h"

G_BEGIN_DECLS

/* DS cluster-mode: 0 groupRect (NMS here), 1 DBSCAN, 2 NMS, 3 hybrid, 4 none.
 * Clusters in place; returns the surviving count. topk truncates after sort. */
int nvinfer_cluster_objects(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n);

G_END_DECLS
#endif
