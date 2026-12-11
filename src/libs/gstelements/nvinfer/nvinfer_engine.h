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
#include "nvinfer_gst_infer.h"

G_BEGIN_DECLS

typedef struct NvInferEngine NvInferEngine;

/* Open MIGraphX via A4 provider. NULL = dummy (no libmigraphx_c / no model)
 * unless custom-lib-path + parse-bbox-func-name loaded. ORT-MIGraphX EP is
 * attempted only after native compile fails. */
NvInferEngine *nvinfer_engine_open(const NvInferCfg *cfg);
void nvinfer_engine_close(NvInferEngine *e);
gboolean nvinfer_engine_ready(const NvInferEngine *e);
const char *nvinfer_engine_backend(const NvInferEngine *e);
/* "gpu" or "ref" when MIGraphX compiled; empty on the dummy backend. */
const char *nvinfer_engine_migraphx_target(const NvInferEngine *e);
gboolean nvinfer_engine_warmup_done(const NvInferEngine *e);

/* Raw float32 NCHW mean file (C*H*W). Subtracted from dst. 0 = ok. */
gboolean nvinfer_preproc_subtract_mean_file(float *dst, int device, int C, int H, int W, int nhwc,
                                            const char *path);

typedef struct NvInferTensorPool NvInferTensorPool;
NvInferTensorPool *nvinfer_tensor_pool_new(guint size, gboolean auto_inc);
/* NULL when the pool is empty and auto_inc is false. */
NvDsInferTensorMeta *nvinfer_tensor_pool_acquire(NvInferTensorPool *pool);
void nvinfer_tensor_pool_release(NvInferTensorPool *pool, NvDsInferTensorMeta *meta);
void nvinfer_tensor_pool_free(NvInferTensorPool *pool);

/* Build NvDsInferTensorMeta from provider outputs. Caller frees with
 * tensor meta release, or lets the pool own the shell when pool is set.
 * Accepts a leading batch equal to cfg->batch_size and squeezed outputs. */
gboolean nvinfer_tensor_meta_fill(const NvInferCfg *cfg, NvInferTensorPool *pool,
                                  const ProviderTensor *outputs, int32_t count,
                                  NvDsInferTensorMeta **out);

/* Preprocess + run + attach objects on one mapped frame. Returns TRUE if
 * inference ran (dummy callers skip) or a custom bbox parser ran.
 * Never mutates pixels. */
gboolean nvinfer_engine_infer_frame(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                    NvDsBatchMeta *batch);

/* Device-resident primary batches: one provider execution per eligible chunk. */
typedef enum {
    NVINFER_PRIMARY_UNSUPPORTED,
    NVINFER_PRIMARY_SUCCEEDED,
    NVINFER_PRIMARY_FAILED
} NvInferPrimaryResult;

gboolean nvinfer_engine_primary_batch_supported(NvInferEngine *e, NvBufSurface *surf);
/* TRUE when one batched execution can take this buffer: supported config and
 * surface, a non-empty frame list no longer than the configured batch size,
 * and every frame naming a filled surface entry. Only an eligible buffer may be
 * overlapped. FALSE sends the buffer to the synchronous path,
 * nvinfer_engine_process_primary_batch, which runs larger batches as ordered
 * chunks of the program capacity and refuses an invalid selection. */
gboolean nvinfer_engine_primary_batch_eligible(NvInferEngine *e, NvDsBatchMeta *batch,
                                               NvBufSurface *surf);
guint nvinfer_engine_primary_capacity(const NvInferEngine *e);
/* Capture startup requires quiescence of all other HIP work. Dynamic reload
 * and preparation after worker admission must pass FALSE. */
gboolean nvinfer_engine_prepare_primary(NvInferEngine *e, gboolean capture_startup);
/* Only UNSUPPORTED permits a caller to retry through the legacy path: it is
 * returned when the path does not apply, and for any chunk failure that occurs
 * before metadata could have been attached to a frame of this batch. FAILED
 * means an invalid frame selection, a failure after metadata may have been
 * attached, or a context stopped because its output readback could not be
 * confirmed; the caller must stop the buffer instead of retrying. */
NvInferPrimaryResult nvinfer_engine_process_primary_batch(NvInferEngine *e, NvDsBatchMeta *batch,
                                                          NvBufSurface *surf);
gboolean nvinfer_engine_infer_primary_batch(NvInferEngine *e, NvDsBatchMeta *batch,
                                            NvBufSurface *surf);
uint64_t nvinfer_engine_provider_call_count(void);
int nvinfer_engine_last_provider_batch(void);

/* Secondary: crop obj->rect_params and resize to infer-dims. Classifiers
 * attach NvDsClassifierMeta/LabelInfo; detectors attach child objects in
 * frame coordinates with parent set to the source object. */
gboolean nvinfer_engine_infer_object(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                     NvDsBatchMeta *batch, NvDsObjectMeta *obj);
gboolean nvinfer_engine_infer_objects(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                      NvDsBatchMeta *batch);
guint nvinfer_resnet_channel_offset(const ProviderTensor *tensor);
const float *nvinfer_host_output_floats(const ProviderTensor *tensor, size_t *nelem, void **hold);

/* How many secondary crops used nvds_roi_gather (HIP when a device exists). */
int nvinfer_engine_roi_hip_hits(void);

/* How many NV12 preproc_roi calls used HIP (not CPU sample_rgb). */
int nvinfer_engine_preproc_hip_hits(void);

/* 1 if HIP preprocess was compiled in and a device is present. */
int nvinfer_engine_hip_available(void);

/* Last provider_run input: 1 = HIP device pointer (zero-copy), 0 = host. */
int nvinfer_engine_last_input_device(void);

/* Cleared at the start of infer_frame. Set when that call returns FALSE. */
void nvinfer_engine_set_fail_reason(NvInferEngine *e, const char *msg);
const char *nvinfer_engine_fail_reason(const NvInferEngine *e);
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
/* sequence 0 keeps the 4D bind. A positive value is the NCDHW temporal length. */
void nvinfer_engine_bind_sequence(NvInferEngine *e, int sequence);
/* Live preprocess ROI that should receive classifier metadata. Null keeps the
 * frame/object attachment used by 4D classifiers. */
void nvinfer_engine_bind_classifier_roi(NvInferEngine *e, void *roi);
/* raw-output-generated-callback (gst_nvinfer_raw_output_generated_callback)
 * and its userdata; NULL callback turns it off. Set before streaming starts:
 * a primary engine already admitted to batched inference keeps that path. */
void nvinfer_engine_set_raw_output_callback(NvInferEngine *e, gpointer callback,
                                            gpointer user_data);
void nvinfer_engine_bind_tensor_transform(NvInferEngine *e, float scale_x, float scale_y,
                                          float pad_x, float pad_y);
/* Collect boxes attached while the next infer_frame/infer_object runs. */
void nvinfer_evidence_arm_boxes(gboolean on);
/* Record that this call consumed the preprocess tensor slice (hash of the
 * bytes passed to the provider), plus the boxes attached from that run.
 * No-op unless MAINSTREAM_643_EVIDENCE names a file.
 */
void nvinfer_engine_note_preprocess_consumption(const float *tensor, int device, int channels,
                                                int height, int width, const char *tensor_name,
                                                const int *shape, int shape_len, guint source_id,
                                                guint frame_num, guint64 pts, float roi_left,
                                                float roi_top, float roi_width, float roi_height,
                                                guint gie_id, gboolean input_tensor_meta);
/* Binary float tensor IO shared by the input/output debug paths. */
gboolean nvinfer_engine_tensor_file_io(const void *tensor, size_t bytes, gboolean device,
                                       FILE *file, gboolean read_file);

G_END_DECLS
#endif
