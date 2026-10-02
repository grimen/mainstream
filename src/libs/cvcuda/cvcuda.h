/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable CV-CUDA job API (packet #209).
 *
 * Public Python surface (DeepStream Libraries / CV-CUDA v0.16 docs):
 *   import cvcuda
 *   t = cvcuda.as_tensor(image, "HWC")
 *   cvcuda.resize(t, (H, W, C), cvcuda.Interp.LINEAR|CUBIC)
 *   cvcuda.cvtcolor(t, cvcuda.ColorConversion.RGB2GRAY)
 *   cvcuda.normalize(t, base, scale)
 *   cvcuda.customcrop(t, cvcuda.RectI(x, y, w, h))
 *
 * HIP kernels when a device exists; CPU fallback otherwise. Does not compile
 * or load NVIDIA CUDA CV-CUDA. Not the frozen includes/ tree.
 */
#ifndef CVCUDA_H
#define CVCUDA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CVCUDA_OK 0
#define CVCUDA_ERR_INVALID -1
#define CVCUDA_ERR_UNSUPPORTED -2
#define CVCUDA_ERR_NOMEM -3
#define CVCUDA_ERR_DEVICE -4

#define CVCUDA_DTYPE_U8 0
#define CVCUDA_DTYPE_F32 1

#define CVCUDA_LAYOUT_HWC 0
#define CVCUDA_LAYOUT_NHWC 1

#define CVCUDA_DEVICE_HOST 0
#define CVCUDA_DEVICE_HIP 1

#define CVCUDA_BACKEND_AUTO 0
#define CVCUDA_BACKEND_CPU 1
#define CVCUDA_BACKEND_HIP 2

/* cvcuda.Interp — public docs (LINEAR=1 default). */
#define CVCUDA_INTERP_NEAREST 0
#define CVCUDA_INTERP_LINEAR 1
#define CVCUDA_INTERP_CUBIC 2
#define CVCUDA_INTERP_AREA 3
#define CVCUDA_INTERP_LANCZOS 4
#define CVCUDA_WARP_INVERSE_MAP 16

/* OpenCV-compatible ColorConversion subset used by cvcuda.cvtcolor. */
#define CVCUDA_RGB2RGBA 0
#define CVCUDA_RGBA2RGB 1
#define CVCUDA_RGB2BGR 4
#define CVCUDA_BGR2RGB CVCUDA_RGB2BGR
#define CVCUDA_BGR2GRAY 6
#define CVCUDA_RGB2GRAY 7
#define CVCUDA_GRAY2BGR 8
#define CVCUDA_GRAY2RGB CVCUDA_GRAY2BGR
#define CVCUDA_BGRA2GRAY 10
#define CVCUDA_RGBA2GRAY 11

#define CVCUDA_NORMALIZE_SCALE_IS_STDDEV 1

typedef struct CvcudaTensor {
    int32_t ndim;
    int32_t shape[4];
    int32_t dtype;
    int32_t layout;
    int32_t height;
    int32_t width;
    int32_t channels;
    int32_t batch;
    int32_t row_stride;
    int32_t device;
    int32_t own;
    void *data;
    size_t nbytes;
} CvcudaTensor;

int cvcuda_hip_available(void);
int cvcuda_set_backend(int backend);
int cvcuda_backend_id(void);
/* "hip" or "cpu". Never "cuda". */
const char *cvcuda_backend(void);

int cvcuda_elem_size(int dtype);
void cvcuda_tensor_reset(CvcudaTensor *t);
int cvcuda_tensor_alloc(CvcudaTensor *t, int height, int width, int channels, int dtype,
                        int device);
void cvcuda_tensor_free(CvcudaTensor *t);
int cvcuda_tensor_copy(const CvcudaTensor *src, CvcudaTensor *dst);
int cvcuda_tensor_to_device(const CvcudaTensor *src, CvcudaTensor *dst);
int cvcuda_tensor_to_host(const CvcudaTensor *src, CvcudaTensor *dst);

/* dst->data NULL → allocated to (dh, dw, src->channels) on src device. */
int cvcuda_resize(const CvcudaTensor *src, CvcudaTensor *dst, int dh, int dw, int interp);
int cvcuda_cvtcolor(const CvcudaTensor *src, CvcudaTensor *dst, int code);
int cvcuda_customcrop(const CvcudaTensor *src, CvcudaTensor *dst, int x, int y, int w, int h);
int cvcuda_normalize(const CvcudaTensor *src, CvcudaTensor *dst, const float *base, int nbase,
                     const float *scale, int nscale, int flags, float globalscale,
                     float globalshift, float epsilon);
int cvcuda_convertto(const CvcudaTensor *src, CvcudaTensor *dst, int dtype, float scale,
                     float offset);
int cvcuda_gaussian(const CvcudaTensor *src, CvcudaTensor *dst, int ksize, float sigma);
int cvcuda_composite(const CvcudaTensor *fg, const CvcudaTensor *bg, const CvcudaTensor *mask,
                     CvcudaTensor *dst);
/* m23 row-major [a b tx c d ty]. flags: interp | CVCUDA_WARP_INVERSE_MAP. */
int cvcuda_warp_affine(const CvcudaTensor *src, CvcudaTensor *dst, const float *m23, int flags);

/* U8 HWC, channels 1..4. flip_code: 0 vertical (x-axis), >0 horizontal (y-axis), <0 both.
 * dst(y, x) = src(H-1-y, x) | src(y, W-1-x) | src(H-1-y, W-1-x). Shape unchanged.
 */
int cvcuda_flip(const CvcudaTensor *src, CvcudaTensor *dst, int flip_code);

/* Quarter turns counterclockwise, k in {1, 2, 3} only (not cvcuda.rotate).
 * k=1: dst(y, x) = src(x, W-1-y), shape (W, H).
 * k=2: dst(y, x) = src(H-1-y, W-1-x), shape (H, W).
 * k=3: dst(y, x) = src(H-1-x, y), shape (W, H).
 * U8 HWC, channels 1..4.
 */
int cvcuda_rotate90(const CvcudaTensor *src, CvcudaTensor *dst, int k);

/* Binary only: per channel, dst = src > thresh ? maxval : 0. maxval is 0..255.
 * U8 HWC, channels 1..4. Not per-batch thresh tensors or BINARY_INV.
 */
int cvcuda_threshold(const CvcudaTensor *src, CvcudaTensor *dst, int thresh, int maxval);

/* 3x3 full rectangle, one iteration, replicate (clamp) border, per channel.
 * Erode = min, dilate = max. U8, channels 1 or 3 only. Not cvcuda.morphology.
 */
int cvcuda_erode(const CvcudaTensor *src, CvcudaTensor *dst);
int cvcuda_dilate(const CvcudaTensor *src, CvcudaTensor *dst);

/* Constant border on every channel. Pads >= 0, value in 0..255.
 * Out shape (H+top+bottom, W+left+right). U8 HWC, channels 1..4.
 * Not cvcuda.copymakeborder (no replicate/reflect/varshape).
 */
int cvcuda_pad(const CvcudaTensor *src, CvcudaTensor *dst, int top, int bottom, int left, int right,
               int value);

#ifdef __cplusplus
}
#endif

#endif
