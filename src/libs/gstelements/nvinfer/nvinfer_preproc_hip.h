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
} NvInferPreprocHipJob;

/* 1 if HIP was compiled in and hipGetDeviceCount > 0. */
int nvinfer_preproc_hip_available(void);

/* NV12 ROI → CxHxW float on GPU. Letterbox uses maintain-aspect-ratio /
 * symmetric-padding (pad = 0.f). BT.601 limited YUV→RGB. 0 = ok, -1 = fail. */
int nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job);

#ifdef __cplusplus
}
#endif
#endif
