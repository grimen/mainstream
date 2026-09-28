/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_ENGINE_H
#define NVINFER_ENGINE_H

#include "nvinfer_cfg.h"

#include <gst/video/video.h>
#include <stdint.h>
#include <stdio.h>
#include "nvbufsurface.h"
#include "nvdsmeta.h"

G_BEGIN_DECLS

typedef struct NvInferEngine NvInferEngine;

/* Open MIGraphX via A4 provider. NULL = dummy (no libmigraphx_c / no model)
 * unless custom-lib-path + parse-bbox-func-name loaded. ORT-MIGraphX EP is
 * attempted only after native compile fails. */
NvInferEngine *nvinfer_engine_open(const NvInferCfg *cfg);
void nvinfer_engine_close(NvInferEngine *e);
gboolean nvinfer_engine_ready(const NvInferEngine *e);
const char *nvinfer_engine_backend(const NvInferEngine *e);

/* Preprocess + run + attach objects on one mapped frame. Returns TRUE if
 * inference ran (dummy callers skip) or a custom bbox parser ran.
 * Never mutates pixels. */
gboolean nvinfer_engine_infer_frame(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                    NvDsBatchMeta *batch);

/* Secondary: crop obj->rect_params and resize to infer-dims. Classifiers
 * attach NvDsClassifierMeta/LabelInfo; detectors attach child objects in
 * frame coordinates with parent set to the source object. */
gboolean nvinfer_engine_infer_object(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                     NvDsBatchMeta *batch, NvDsObjectMeta *obj);
gboolean nvinfer_engine_infer_objects(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                      NvDsBatchMeta *batch);

/* How many secondary crops used nvds_roi_gather (HIP when a device exists). */
int nvinfer_engine_roi_hip_hits(void);

/* How many NV12 preproc_roi calls used HIP (not CPU sample_rgb). */
int nvinfer_engine_preproc_hip_hits(void);

/* 1 if HIP preprocess was compiled in and a device is present. */
int nvinfer_engine_hip_available(void);

/* Last provider_run input: 1 = HIP device pointer (zero-copy), 0 = host. */
int nvinfer_engine_last_input_device(void);
uint64_t nvinfer_engine_preprocess_provider_runs(void);

/* D2H copies of the input CxHxW float tensor. Device path must stay 0. */
uint64_t nvinfer_engine_input_tensor_d2h_count(void);

/* CUDA_DEVICE NvBufSurface HIP/Map reads (dummy nvinfer still counts). */
int nvinfer_engine_device_surface_reads(void);
int nvinfer_engine_note_device_surface(NvBufSurface *surf, guint idx);
void nvinfer_engine_bind_surface(NvInferEngine *e, NvBufSurface *surf, guint idx);
/* Borrow a producer-owned tensor for the next synchronous inference call. */
void nvinfer_engine_bind_tensor(NvInferEngine *e, const float *tensor, int device, int channels,
                                int height, int width, int x, int y, int roi_width, int roi_height);
void nvinfer_engine_bind_tensor_transform(NvInferEngine *e, float scale_x, float scale_y,
                                          float pad_x, float pad_y);
/* Binary float tensor IO shared by the input/output debug paths. */
gboolean nvinfer_engine_tensor_file_io(const void *tensor, size_t bytes, gboolean device,
                                       FILE *file, gboolean read_file);

G_END_DECLS
#endif
