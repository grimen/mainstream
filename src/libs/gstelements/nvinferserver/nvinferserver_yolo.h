/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_YOLO_H
#define NVINFERSERVER_YOLO_H

#include "nvinferserver_cfg.h"

#include <gst/gst.h>
#include "nvdsmeta.h"

G_BEGIN_DECLS

/* yolov3-10_onnx. Other models stay on the ensemble or single-output path. */
gboolean nvinferserver_yolo_handles(const NvInferServerCfg *cfg);

/* mainstream change (#460): run the unmodified YOLO custom processor.
 * extraInputProcess fills image_shape, MIGraphX runs input_1 plus that
 * tensor, and inferenceDone attaches the boxes. Returns FALSE on failure. */
gboolean nvinferserver_yolo_transform(const NvInferServerCfg *cfg, const gchar *config_path,
                                      GstBuffer *buf, NvDsBatchMeta *batch, gint frame_w,
                                      gint frame_h);

G_END_DECLS
#endif
