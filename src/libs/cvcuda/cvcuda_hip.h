/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef CVCUDA_HIP_H
#define CVCUDA_HIP_H

#include "cvcuda.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CVCUDA_MEMCPY_H2H 0
#define CVCUDA_MEMCPY_H2D 1
#define CVCUDA_MEMCPY_D2H 2
#define CVCUDA_MEMCPY_D2D 3

int cvcuda_hip_alloc(void **p, size_t n);
void cvcuda_hip_free(void *p);
int cvcuda_hip_memcpy(void *dst, const void *src, size_t n, int kind);

int cvcuda_hip_resize(const CvcudaTensor *src, CvcudaTensor *dst, int interp);
int cvcuda_hip_cvtcolor(const CvcudaTensor *src, CvcudaTensor *dst, int code);
int cvcuda_hip_customcrop(const CvcudaTensor *src, CvcudaTensor *dst, int x, int y, int w, int h);
int cvcuda_hip_normalize(const CvcudaTensor *src, CvcudaTensor *dst, const float *base, int nbase,
                         const float *scale, int nscale, int flags, float globalscale,
                         float globalshift, float epsilon);
int cvcuda_hip_convertto(const CvcudaTensor *src, CvcudaTensor *dst, float scale, float offset);
int cvcuda_hip_gaussian(const CvcudaTensor *src, CvcudaTensor *dst, int ksize, float sigma);
int cvcuda_hip_composite(const CvcudaTensor *fg, const CvcudaTensor *bg, const CvcudaTensor *mask,
                         CvcudaTensor *dst);
int cvcuda_hip_warp_affine(const CvcudaTensor *src, CvcudaTensor *dst, const float *inv23,
                           int interp);
int cvcuda_hip_flip(const CvcudaTensor *src, CvcudaTensor *dst, int flip_code);
int cvcuda_hip_rotate90(const CvcudaTensor *src, CvcudaTensor *dst, int k);
int cvcuda_hip_threshold(const CvcudaTensor *src, CvcudaTensor *dst, int thresh, int maxval);
int cvcuda_hip_erode(const CvcudaTensor *src, CvcudaTensor *dst);
int cvcuda_hip_dilate(const CvcudaTensor *src, CvcudaTensor *dst);
int cvcuda_hip_pad(const CvcudaTensor *src, CvcudaTensor *dst, int top, int left, int value);

#ifdef __cplusplus
}
#endif

#endif
