/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_PREPROC_HIP_H
#define NVINFER_PREPROC_HIP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NvInferPreprocHipJob {
    const uint8_t *y;
    int y_pitch;
    const uint8_t *uv;
    int uv_pitch;
    int uv_h;
    int src_w;
    int src_h;
    int roi_x;
    int roi_y;
    int roi_w;
    int roi_h;
    float *dst;
    int C;
    int H;
    int W;
    int maintain_aspect;
    int symmetric_padding;
    float scale;
    float off[3];
    int bgr;
    int gray;
    int nhwc;
    /* 1: dst is HIP device memory — kernel writes in place, no D2H of the
     * CxHxW float tensor. 0: dst is host (legacy unit path; counts a D2H). */
    int dst_device;
    /* 1: y/uv are HIP device pointers (skip H2D of the frame). */
    int src_device;
    /* Device source layout: 0 NV12 (also the legacy host path), 1 RGBA. */
    int src_format;
    /* 0 nearest (default), 1 bilinear. */
    int filter;
} NvInferPreprocHipJob;

/* 1 if HIP was compiled in and hipGetDeviceCount > 0. */
int nvinfer_preproc_hip_available(void);
/* 1 device, 0 host, -1 invalid. gpu_id receives HIP device for device pointers. */
int nvinfer_preproc_hip_pointer_device(const void *ptr, int *gpu_id);

/* NV12 (or device RGBA) ROI → CxHxW float on GPU. Letterbox uses maintain-aspect-ratio /
 * symmetric-padding (pad = 0.f). BT.601 limited YUV→RGB. 0 = ok, -1 = fail. */
int nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job);
/* Device-source/device-destination variant: queue on the HIP legacy default
 * stream without a per-frame wait. The completion helper finishes these writes
 * without waiting on unrelated nonblocking inference streams. */
int nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *job);
int nvinfer_preproc_hip_synchronize(void);

/* D2H copies of the input float tensor (host-dst path only). Engine device
 * path must not increment this. */
uint64_t nvinfer_preproc_hip_tensor_d2h_count(void);

/* Subtract a host NCHW mean (C*H*W floats) from a device tensor. 0 = ok. */
int nvinfer_preproc_hip_subtract_mean(float *dst_device, const float *mean_nchw, int C, int H,
                                      int W, int nhwc);

#ifdef __cplusplus
}
#endif
#endif
