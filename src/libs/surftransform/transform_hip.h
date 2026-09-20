/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVBUFSURFTRANSFORM_HIP_H
#define NVBUFSURFTRANSFORM_HIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NVBST_FMT_RGBA = 0,
    NVBST_FMT_BGRA,
    NVBST_FMT_RGBX,
    NVBST_FMT_BGRX,
    NVBST_FMT_RGB,
    NVBST_FMT_BGR,
    NVBST_FMT_GRAY8,
    NVBST_FMT_NV12,
    NVBST_FMT_UNKNOWN = 255
};

typedef struct NvbstHipJob {
    const uint8_t *src0;
    const uint8_t *src1;
    uint8_t *dst0;
    uint8_t *dst1;
    int src_pitch0;
    int src_pitch1;
    int dst_pitch0;
    int dst_pitch1;
    int src_w;
    int src_h;
    int dst_w;
    int dst_h;
    int src_fmt;
    int dst_fmt;
    int src_left;
    int src_top;
    int src_crop_w;
    int src_crop_h;
    int dst_left;
    int dst_top;
    int dst_crop_w;
    int dst_crop_h;
    int nearest;
    int flip;
    int gpu_id;
    void *stream; /* hipStream_t or NULL */
} NvbstHipJob;

int nvbst_hip_available(void);
int nvbst_hip_run(const NvbstHipJob *job);
/* Host-pointer variant: stages through device malloc. src/dst in job are host. */
int nvbst_hip_run_from_host(const NvbstHipJob *job, size_t src0_bytes, size_t src1_bytes,
                            size_t dst0_bytes, size_t dst1_bytes);

#ifdef __cplusplus
}
#endif
#endif
