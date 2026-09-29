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

/* dst = (src0 * alpha + src1 * (255 - alpha)) / 255 per frozen header. */
typedef struct NvbstHipBlendJob {
    const uint8_t *src0_0;
    const uint8_t *src0_1;
    const uint8_t *src1_0;
    const uint8_t *src1_1;
    const uint8_t *alpha0;
    const uint8_t *alpha1;
    uint8_t *dst0;
    uint8_t *dst1;
    int src0_pitch0;
    int src0_pitch1;
    int src1_pitch0;
    int src1_pitch1;
    int alpha_pitch0;
    int alpha_pitch1;
    int dst_pitch0;
    int dst_pitch1;
    int w;
    int h;
    int src0_w;
    int src0_h;
    int src1_w;
    int src1_h;
    int alpha_w;
    int alpha_h;
    int dst_w;
    int dst_h;
    int src0_fmt;
    int src1_fmt;
    int alpha_fmt;
    int dst_fmt;
    int has_bg;
    int nearest;
    uint8_t bg_r;
    uint8_t bg_g;
    uint8_t bg_b;
    uint8_t bg_a;
    int gpu_id;
    void *stream;
} NvbstHipBlendJob;

int nvbst_hip_available(void);
int nvbst_hip_run(const NvbstHipJob *job);
/* Host-pointer variant: stages through device malloc. src/dst in job are host. */
int nvbst_hip_run_from_host(const NvbstHipJob *job, size_t src0_bytes, size_t src1_bytes,
                            size_t dst0_bytes, size_t dst1_bytes);
int nvbst_hip_run_blend(const NvbstHipBlendJob *job);
int nvbst_hip_run_blend_from_host(const NvbstHipBlendJob *job, size_t s00, size_t s01, size_t s10,
                                  size_t s11, size_t a0, size_t a1, size_t d0, size_t d1);

#ifdef __cplusplus
}
#endif
#endif
