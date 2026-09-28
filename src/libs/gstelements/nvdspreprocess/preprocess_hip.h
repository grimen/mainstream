/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPREPROCESS_HIP_H
#define NVDSPREPROCESS_HIP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NVDSPREPROCESS_FMT_NV12 = 0, NVDSPREPROCESS_FMT_RGBA = 1 };

typedef struct NvDsPreprocessHipJob {
    const uint8_t *src0;
    int pitch0;
    const uint8_t *src1;
    int pitch1;
    int src_w;
    int src_h;
    int roi_x;
    int roi_y;
    int roi_w;
    int roi_h;
    float *dst; /* device or host; dst_device selects */
    int C;
    int H;
    int W;
    int nchw;
    int bgr;
    int gray;
    int maintain_aspect;
    int symmetric_padding;
    float scale;
    float off[3];
    int src_device;
    int dst_device;
    int fmt;
} NvDsPreprocessHipJob;

int nvdspreprocess_hip_available(void);
int nvdspreprocess_hip_select_device(uint32_t gpu_id);
uint64_t nvdspreprocess_hip_hits(void);
void nvdspreprocess_hip_reset_hits(void);
int nvdspreprocess_hip_alloc(void **ptr, uint64_t bytes);
void nvdspreprocess_hip_free(void *ptr);
int nvdspreprocess_hip_copy_to_host(void *dst, const void *src, uint64_t bytes);
int nvdspreprocess_hip_copy_to_device(void *dst, const void *src, uint64_t bytes);
int nvdspreprocess_hip_copy_device(void *dst, const void *src, uint64_t bytes);
int nvdspreprocess_hip_roi_to_tensor(const NvDsPreprocessHipJob *job);

#ifdef __cplusplus
}
#endif
#endif
