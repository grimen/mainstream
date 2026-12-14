/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for portable CV-CUDA from public docs, not the impl:
 *   https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_Libraries.html
 *   https://cvcuda.github.io/CV-CUDA/modules/python/operators.html
 *
 *   import cvcuda
 *   t = cvcuda.as_tensor(image, "HWC")
 *   cvcuda.resize(t, (16, 12, 3), cvcuda.Interp.LINEAR)
 *   cvcuda.cvtcolor(t, cvcuda.ColorConversion.RGB2GRAY)
 *   cvcuda.normalize(t, base, scale)
 *   cvcuda.customcrop(t, cvcuda.RectI(x, y, w, h))
 *
 * Packet gate: resize 32×24 RGB → 16×12; RGB→GRAY; normalize; crop.
 * CPU always (forced). HIP is test_cvcuda_gpu (SKIP without device).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvcuda.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static uint8_t *u8ptr(const CvcudaTensor *t, int y, int x)
{
    return (uint8_t *)t->data + (size_t)y * (size_t)t->row_stride + (size_t)x * (size_t)t->channels;
}

static float *f32ptr(const CvcudaTensor *t, int y, int x)
{
    return (float *)((uint8_t *)t->data + (size_t)y * (size_t)t->row_stride) +
           (size_t)x * (size_t)t->channels;
}

static void fill_rgb_u8(CvcudaTensor *t, uint8_t r, uint8_t g, uint8_t b)
{
    int x, y;
    for (y = 0; y < t->height; y++) {
        for (x = 0; x < t->width; x++) {
            uint8_t *p = u8ptr(t, y, x);
            p[0] = r;
            p[1] = g;
            p[2] = b;
        }
    }
}

static void test_bad_inputs(void)
{
    CvcudaTensor t;
    memset(&t, 0, sizeof t);
    CHECK(cvcuda_resize(NULL, &t, 16, 12, CVCUDA_INTERP_LINEAR) == CVCUDA_ERR_INVALID,
          "resize null");
    CHECK(cvcuda_cvtcolor(NULL, &t, CVCUDA_RGB2GRAY) == CVCUDA_ERR_INVALID, "cvt null");
    CHECK(cvcuda_customcrop(NULL, &t, 0, 0, 1, 1) == CVCUDA_ERR_INVALID, "crop null");
    CHECK(cvcuda_normalize(NULL, &t, NULL, 0, NULL, 0, 0, 1.f, 0.f, 0.f) == CVCUDA_ERR_INVALID,
          "norm null");
    CHECK(cvcuda_convertto(NULL, &t, CVCUDA_DTYPE_F32, 1.f, 0.f) == CVCUDA_ERR_INVALID,
          "convertto null");
    CHECK(cvcuda_gaussian(NULL, &t, 3, 1.f) == CVCUDA_ERR_INVALID, "gaussian null");
    CHECK(cvcuda_composite(NULL, NULL, NULL, &t) == CVCUDA_ERR_INVALID, "composite null");
    CHECK(cvcuda_warp_affine(NULL, &t, NULL, 0) == CVCUDA_ERR_INVALID, "warp null");

    CHECK(cvcuda_elem_size(CVCUDA_DTYPE_U8) == 1, "elem size u8");
    CHECK(cvcuda_elem_size(CVCUDA_DTYPE_F32) == 4, "elem size f32");
    CHECK(cvcuda_elem_size(99) == 0, "elem size invalid");
    CHECK(cvcuda_set_backend(99) == CVCUDA_ERR_INVALID, "invalid backend");
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_AUTO) == CVCUDA_OK, "auto backend");
    CHECK(cvcuda_backend_id() == (cvcuda_hip_available() ? CVCUDA_BACKEND_HIP : CVCUDA_BACKEND_CPU),
          "auto backend id");
    if (!cvcuda_hip_available()) {
        CvcudaTensor tmp_a, tmp_b;
        CHECK(cvcuda_tensor_alloc(&tmp_a, 2, 2, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) ==
                  CVCUDA_OK,
              "auto resize alloc");
        memset(&tmp_b, 0, sizeof tmp_b);
        CHECK(cvcuda_resize(&tmp_a, &tmp_b, 2, 2, CVCUDA_INTERP_NEAREST) == CVCUDA_OK,
              "auto backend falls back to cpu");
        cvcuda_tensor_free(&tmp_b);
        cvcuda_tensor_free(&tmp_a);
    }
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_CPU) == CVCUDA_OK, "restore cpu backend");
    if (!cvcuda_hip_available())
        CHECK(cvcuda_set_backend(CVCUDA_BACKEND_HIP) == CVCUDA_ERR_DEVICE, "hip unavailable");
    cvcuda_tensor_reset(NULL);

    CHECK(cvcuda_tensor_alloc(NULL, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) ==
              CVCUDA_ERR_INVALID,
          "alloc null");
    CHECK(cvcuda_tensor_alloc(&t, 0, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) ==
              CVCUDA_ERR_INVALID,
          "alloc zero h");
    CHECK(cvcuda_tensor_alloc(&t, 4, 4, 3, 99, CVCUDA_DEVICE_HOST) == CVCUDA_ERR_INVALID,
          "alloc bad dtype");
    if (!cvcuda_hip_available())
        CHECK(cvcuda_tensor_alloc(&t, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HIP) ==
                  CVCUDA_ERR_DEVICE,
              "alloc hip without device");

    CHECK(cvcuda_tensor_copy(NULL, &t) == CVCUDA_ERR_INVALID, "copy null");
    CHECK(cvcuda_tensor_to_device(NULL, &t) == CVCUDA_ERR_INVALID, "to_device null");
    CHECK(cvcuda_tensor_to_host(NULL, &t) == CVCUDA_ERR_INVALID, "to_host null");

    CvcudaTensor a, b;
    CHECK(cvcuda_tensor_alloc(&a, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "alloc a");
    CHECK(cvcuda_tensor_alloc(&b, 4, 5, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "alloc b mismatch");
    CHECK(cvcuda_tensor_copy(&a, &b) == CVCUDA_ERR_INVALID, "copy shape mismatch");
    CHECK(cvcuda_resize(&a, &b, 4, 4, CVCUDA_INTERP_LINEAR) == CVCUDA_ERR_INVALID,
          "resize prealloc dst mismatch");
    CHECK(cvcuda_resize(&a, &b, 4, 4, 99) == CVCUDA_ERR_INVALID, "resize invalid interp");
    CHECK(cvcuda_cvtcolor(&a, &b, 999) == CVCUDA_ERR_UNSUPPORTED, "cvtcolor unsupported code");
    CHECK(cvcuda_cvtcolor(&a, &b, CVCUDA_RGB2GRAY) == CVCUDA_ERR_INVALID,
          "cvtcolor prealloc dst mismatch");
    CHECK(cvcuda_customcrop(&a, &b, 0, 0, 4, 4) == CVCUDA_ERR_INVALID,
          "crop prealloc dst mismatch");
    CHECK(cvcuda_normalize(&a, &b, NULL, 0, NULL, 0, 0, 1.f, 0.f, 0.f) == CVCUDA_ERR_INVALID,
          "norm prealloc dst mismatch");
    CHECK(cvcuda_convertto(&a, &b, CVCUDA_DTYPE_U8, 1.f, 0.f) == CVCUDA_ERR_INVALID,
          "convertto prealloc dst mismatch");
    CHECK(cvcuda_gaussian(&a, &b, 3, 1.f) == CVCUDA_ERR_INVALID, "gaussian prealloc dst mismatch");
    CHECK(cvcuda_composite(&a, &b, &a, &t) == CVCUDA_ERR_INVALID, "composite bg shape mismatch");
    {
        CvcudaTensor mask;
        CHECK(cvcuda_tensor_alloc(&mask, 4, 4, 1, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
              "alloc mask");
        CHECK(cvcuda_composite(&a, &a, &mask, &b) == CVCUDA_ERR_INVALID,
              "composite prealloc dst mismatch");
        cvcuda_tensor_free(&mask);
    }
    {
        float ident[6] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        float singular[6] = {1.f, 2.f, 0.f, 2.f, 4.f, 0.f};
        CHECK(cvcuda_warp_affine(&a, &b, ident, CVCUDA_INTERP_LINEAR | CVCUDA_WARP_INVERSE_MAP) ==
                  CVCUDA_ERR_INVALID,
              "warp prealloc dst mismatch");
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_warp_affine(&a, &t, singular, CVCUDA_INTERP_LINEAR) == CVCUDA_ERR_INVALID,
              "warp singular matrix rejected");
    }

    /* Host-to-host copy and to_host on already-host tensor (alias and distinct). */
    fill_rgb_u8(&a, 11, 22, 33);
    CHECK(cvcuda_tensor_to_host(&a, &a) == CVCUDA_OK, "to_host self alias");
    memset(&t, 0, sizeof t);
    CHECK(cvcuda_tensor_to_host(&a, &t) == CVCUDA_OK, "to_host host copy");
    CHECK(u8ptr(&t, 0, 0)[0] == 11 && u8ptr(&t, 3, 3)[2] == 33, "to_host data copied");
    cvcuda_tensor_free(&t);
    if (!cvcuda_hip_available()) {
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_tensor_to_device(&a, &t) == CVCUDA_ERR_DEVICE, "to_device without HIP");
    }

    /* F32 unsupported on U8-only CPU ops. */
    {
        CvcudaTensor f, fmask;
        float ident[6] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        CHECK(cvcuda_tensor_alloc(&f, 4, 4, 3, CVCUDA_DTYPE_F32, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
              "alloc f32");
        CHECK(cvcuda_tensor_alloc(&fmask, 4, 4, 1, CVCUDA_DTYPE_F32, CVCUDA_DEVICE_HOST) ==
                  CVCUDA_OK,
              "alloc f32 mask");
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_resize(&f, &t, 2, 2, CVCUDA_INTERP_LINEAR) == CVCUDA_ERR_UNSUPPORTED,
              "resize f32 unsupported");
        cvcuda_tensor_free(&t);
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_cvtcolor(&f, &t, CVCUDA_RGB2GRAY) == CVCUDA_ERR_UNSUPPORTED,
              "cvtcolor f32 unsupported");
        cvcuda_tensor_free(&t);
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_gaussian(&f, &t, 3, 1.f) == CVCUDA_ERR_UNSUPPORTED,
              "gaussian f32 unsupported");
        cvcuda_tensor_free(&t);
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_composite(&f, &f, &fmask, &t) == CVCUDA_ERR_UNSUPPORTED,
              "composite f32 unsupported");
        cvcuda_tensor_free(&t);
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_warp_affine(&f, &t, ident, CVCUDA_INTERP_LINEAR | CVCUDA_WARP_INVERSE_MAP) ==
                  CVCUDA_ERR_UNSUPPORTED,
              "warp f32 unsupported");
        cvcuda_tensor_free(&t);
        cvcuda_tensor_free(&fmask);
        cvcuda_tensor_free(&f);
    }

    /* Malformed span/overflow guards for U8 ops. */
    {
        CvcudaTensor bad = a;
        bad.own = 0;
        bad.row_stride = 0;
        memset(&t, 0, sizeof t);
        CHECK(cvcuda_flip(&bad, &t, 0) == CVCUDA_ERR_INVALID, "span zero stride");
        bad = a;
        bad.own = 0;
        bad.width = INT32_MAX;
        CHECK(cvcuda_flip(&bad, &t, 0) == CVCUDA_ERR_INVALID, "span width overflow");
        bad = a;
        bad.own = 0;
        CHECK(cvcuda_pad(&bad, &t, INT32_MAX, 1, 0, 0, 0) == CVCUDA_ERR_INVALID,
              "pad height overflow");
        CHECK(cvcuda_rotate90(&a, &b, 1) == CVCUDA_ERR_INVALID, "rotate90 prealloc dst mismatch");
        CHECK(cvcuda_threshold(&a, &b, 10, 255) == CVCUDA_ERR_INVALID,
              "threshold prealloc dst mismatch");
        CHECK(cvcuda_erode(&a, &b) == CVCUDA_ERR_INVALID, "erode prealloc dst mismatch");
        CHECK(cvcuda_pad(&a, &b, 1, 1, 1, 1, 0) == CVCUDA_ERR_INVALID, "pad prealloc dst mismatch");
    }

    cvcuda_tensor_free(&a);
    cvcuda_tensor_free(&b);
}

static void test_resize_32x24_to_16x12(void)
{
    CvcudaTensor src, dst;
    int x, y, left = 0, right = 0;

    CHECK(cvcuda_tensor_alloc(&src, 24, 32, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "alloc 32x24");
    /* Left half red, right half blue — nearest 2× downsample keeps the split. */
    for (y = 0; y < 24; y++) {
        for (x = 0; x < 32; x++) {
            uint8_t *p = u8ptr(&src, y, x);
            if (x < 16) {
                p[0] = 255;
                p[1] = 0;
                p[2] = 0;
            }
            else {
                p[0] = 0;
                p[1] = 0;
                p[2] = 255;
            }
        }
    }
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_resize(&src, &dst, 12, 16, CVCUDA_INTERP_NEAREST) == CVCUDA_OK, "resize nearest");
    CHECK(dst.width == 16 && dst.height == 12 && dst.channels == 3, "resize 16x12x3");
    CHECK(dst.dtype == CVCUDA_DTYPE_U8, "resize dtype u8");
    for (y = 0; y < 12; y++) {
        for (x = 0; x < 16; x++) {
            uint8_t *p = u8ptr(&dst, y, x);
            if (x < 8) {
                CHECK(p[0] == 255 && p[1] == 0 && p[2] == 0, "left red");
                left++;
            }
            else {
                CHECK(p[0] == 0 && p[1] == 0 && p[2] == 255, "right blue");
                right++;
            }
        }
    }
    CHECK(left == 8 * 12 && right == 8 * 12, "half/half after 2x nearest");

    cvcuda_tensor_free(&dst);
    fill_rgb_u8(&src, 200, 10, 30);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_resize(&src, &dst, 12, 16, CVCUDA_INTERP_LINEAR) == CVCUDA_OK, "resize linear");
    CHECK(dst.width == 16 && dst.height == 12, "linear size");
    CHECK(u8ptr(&dst, 0, 0)[0] == 200 && u8ptr(&dst, 6, 8)[0] == 200, "solid linear");
    CHECK(u8ptr(&dst, 11, 15)[2] == 30, "solid linear B");
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&src);
}

static void test_cvtcolor_rgb_gray(void)
{
    CvcudaTensor src, dst;
    /* OpenCV / cvcuda RGB2GRAY: Y = 0.299 R + 0.587 G + 0.114 B */
    CHECK(cvcuda_tensor_alloc(&src, 24, 32, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "gray src");
    fill_rgb_u8(&src, 255, 0, 0);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_cvtcolor(&src, &dst, CVCUDA_RGB2GRAY) == CVCUDA_OK, "rgb2gray");
    CHECK(dst.width == 32 && dst.height == 24 && dst.channels == 1, "gray 32x24x1");
    {
        int y = u8ptr(&dst, 0, 0)[0];
        CHECK(y >= 75 && y <= 77, "red luma ~76");
        CHECK(u8ptr(&dst, 23, 31)[0] == (uint8_t)y, "uniform gray");
    }
    cvcuda_tensor_free(&dst);
    fill_rgb_u8(&src, 0, 255, 0);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_cvtcolor(&src, &dst, CVCUDA_RGB2GRAY) == CVCUDA_OK, "green gray");
    {
        int y = u8ptr(&dst, 12, 16)[0];
        CHECK(y >= 149 && y <= 151, "green luma ~150");
    }
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&src);

    /* Cover all documented ColorConversion codes. */
    CHECK(cvcuda_tensor_alloc(&src, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "cvt3 src");
    fill_rgb_u8(&src, 10, 20, 200);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_cvtcolor(&src, &dst, CVCUDA_BGR2GRAY) == CVCUDA_OK, "bgr2gray");
    CHECK(dst.channels == 1 && u8ptr(&dst, 0, 0)[0] >= 71 && u8ptr(&dst, 0, 0)[0] <= 74,
          "bgr2gray blue-as-red luma ~73");
    cvcuda_tensor_free(&dst);

    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_cvtcolor(&src, &dst, CVCUDA_RGB2BGR) == CVCUDA_OK, "rgb2bgr");
    CHECK(dst.channels == 3 && u8ptr(&dst, 0, 0)[0] == 200 && u8ptr(&dst, 0, 0)[1] == 20 &&
              u8ptr(&dst, 0, 0)[2] == 10,
          "rgb2bgr swaps R and B");
    cvcuda_tensor_free(&dst);

    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_cvtcolor(&src, &dst, CVCUDA_RGB2RGBA) == CVCUDA_OK, "rgb2rgba");
    CHECK(dst.channels == 4 && u8ptr(&dst, 0, 0)[0] == 10 && u8ptr(&dst, 0, 0)[2] == 200 &&
              u8ptr(&dst, 0, 0)[3] == 255,
          "rgb2rgba sets alpha 255");

    {
        CvcudaTensor g4, rgb3, back3;
        memset(&g4, 0, sizeof g4);
        CHECK(cvcuda_cvtcolor(&dst, &g4, CVCUDA_RGBA2GRAY) == CVCUDA_OK, "rgba2gray");
        CHECK(g4.channels == 1 && u8ptr(&g4, 0, 0)[0] >= 37 && u8ptr(&g4, 0, 0)[0] <= 39,
              "rgba2gray luma ~38");
        cvcuda_tensor_free(&g4);

        memset(&g4, 0, sizeof g4);
        CHECK(cvcuda_cvtcolor(&dst, &g4, CVCUDA_BGRA2GRAY) == CVCUDA_OK, "bgra2gray");
        CHECK(g4.channels == 1 && u8ptr(&g4, 0, 0)[0] >= 71 && u8ptr(&g4, 0, 0)[0] <= 74,
              "bgra2gray luma ~73");

        memset(&back3, 0, sizeof back3);
        CHECK(cvcuda_cvtcolor(&g4, &back3, CVCUDA_GRAY2RGB) == CVCUDA_OK, "gray2rgb");
        CHECK(back3.channels == 3 && u8ptr(&back3, 0, 0)[0] == u8ptr(&g4, 0, 0)[0] &&
                  u8ptr(&back3, 0, 0)[1] == u8ptr(&g4, 0, 0)[0] &&
                  u8ptr(&back3, 0, 0)[2] == u8ptr(&g4, 0, 0)[0],
              "gray2rgb replicates luma");
        memset(&rgb3, 0, sizeof rgb3);
        CHECK(cvcuda_cvtcolor(&g4, &rgb3, CVCUDA_RGB2BGR) == CVCUDA_ERR_UNSUPPORTED,
              "rgb2bgr rejects 1-channel input");
        cvcuda_tensor_free(&back3);
        cvcuda_tensor_free(&g4);

        memset(&rgb3, 0, sizeof rgb3);
        CHECK(cvcuda_cvtcolor(&dst, &rgb3, CVCUDA_RGBA2RGB) == CVCUDA_OK, "rgba2rgb");
        CHECK(rgb3.channels == 3 && u8ptr(&rgb3, 0, 0)[0] == 10 && u8ptr(&rgb3, 0, 0)[1] == 20 &&
                  u8ptr(&rgb3, 0, 0)[2] == 200,
              "rgba2rgb strips alpha");
        cvcuda_tensor_free(&rgb3);
    }
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&src);
}

static void test_normalize(void)
{
    CvcudaTensor src, dst;
    float base[3] = {2.f, 2.f, 2.f};
    float scale[3] = {0.5f, 0.5f, 0.5f};
    int x, y, c;

    CHECK(cvcuda_tensor_alloc(&src, 8, 8, 3, CVCUDA_DTYPE_F32, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "norm src");
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++)
            for (c = 0; c < 3; c++)
                f32ptr(&src, y, x)[c] = 10.f;
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_normalize(&src, &dst, base, 3, scale, 3, 0, 1.f, 0.f, 0.f) == CVCUDA_OK, "norm");
    CHECK(dst.width == 8 && dst.height == 8 && dst.channels == 3, "norm shape");
    CHECK(dst.dtype == CVCUDA_DTYPE_F32, "norm f32");
    /* (10 - 2) * 0.5 = 4 */
    CHECK(fabsf(f32ptr(&dst, 0, 0)[0] - 4.f) < 1e-5f, "norm (10-2)*0.5");
    CHECK(fabsf(f32ptr(&dst, 7, 7)[2] - 4.f) < 1e-5f, "norm last");
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&src);

    /* U8 normalize with SCALE_IS_STDDEV + clamping (<0 and >255) and NULL base/scale. */
    {
        CvcudaTensor u, uout;
        float b3[3] = {100.f, 0.f, 0.f};
        float std3[3] = {0.5f, 0.5f, 0.5f};
        CHECK(cvcuda_tensor_alloc(&u, 2, 2, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
              "u8 norm src");
        fill_rgb_u8(&u, 50, 200, 10);
        memset(&uout, 0, sizeof uout);
        CHECK(cvcuda_normalize(&u, &uout, b3, 3, std3, 3, CVCUDA_NORMALIZE_SCALE_IS_STDDEV, 1.f,
                               0.f, 0.5f) == CVCUDA_OK,
              "u8 stddev norm");
        CHECK(u8ptr(&uout, 0, 0)[0] == 0 && u8ptr(&uout, 0, 0)[1] == 200 &&
                  u8ptr(&uout, 0, 0)[2] == 10,
              "u8 stddev norm values and negative clamp");
        cvcuda_tensor_free(&uout);

        memset(&uout, 0, sizeof uout);
        CHECK(cvcuda_normalize(&u, &uout, NULL, 0, NULL, 0, 0, 1.f, 300.f, 0.f) == CVCUDA_OK,
              "u8 norm null base/scale high clamp");
        CHECK(u8ptr(&uout, 0, 0)[0] == 255 && u8ptr(&uout, 0, 0)[1] == 255,
              "u8 norm >255 clamped to 255");
        cvcuda_tensor_free(&uout);
        cvcuda_tensor_free(&u);
    }
}

static void test_crop(void)
{
    CvcudaTensor src, dst;
    int x, y;
    uint8_t *p;

    CHECK(cvcuda_tensor_alloc(&src, 24, 32, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "crop src");
    for (y = 0; y < 24; y++) {
        for (x = 0; x < 32; x++) {
            p = u8ptr(&src, y, x);
            p[0] = (uint8_t)((y * 32 + x) & 255);
            p[1] = (uint8_t)y;
            p[2] = (uint8_t)x;
        }
    }
    memset(&dst, 0, sizeof dst);
    /* RectI(x=4, y=3, w=10, h=8) → 10×8 RGB */
    CHECK(cvcuda_customcrop(&src, &dst, 4, 3, 10, 8) == CVCUDA_OK, "crop");
    CHECK(dst.width == 10 && dst.height == 8 && dst.channels == 3, "crop 10x8x3");
    p = u8ptr(&dst, 0, 0);
    CHECK(p[0] == (uint8_t)((3 * 32 + 4) & 255) && p[1] == 3 && p[2] == 4, "crop origin");
    p = u8ptr(&dst, 7, 9);
    CHECK(p[1] == 10 && p[2] == 13, "crop far corner");
    cvcuda_tensor_free(&dst);

    /* Out-of-bounds crop zero-fills outside source bounds. */
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_customcrop(&src, &dst, -2, -1, 4, 3) == CVCUDA_OK, "oob crop");
    CHECK(u8ptr(&dst, 0, 0)[0] == 0 && u8ptr(&dst, 0, 0)[1] == 0 && u8ptr(&dst, 0, 0)[2] == 0,
          "oob crop top-left zero");
    CHECK(u8ptr(&dst, 1, 2)[1] == 0 && u8ptr(&dst, 1, 2)[2] == 0, "oob crop in-bounds origin");
    CHECK(u8ptr(&dst, 2, 3)[1] == 1 && u8ptr(&dst, 2, 3)[2] == 1, "oob crop in-bounds (1,1)");
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&src);
}

static void test_cheap_ops(void)
{
    CvcudaTensor src, dst, bg, mask;
    float ident[6] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f};

    CHECK(cvcuda_tensor_alloc(&src, 8, 8, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "warp src");
    fill_rgb_u8(&src, 40, 50, 60);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_warp_affine(&src, &dst, ident, CVCUDA_INTERP_NEAREST | CVCUDA_WARP_INVERSE_MAP) ==
              CVCUDA_OK,
          "warp ident");
    CHECK(dst.width == 8 && u8ptr(&dst, 3, 3)[0] == 40, "warp copy");
    cvcuda_tensor_free(&dst);

    /* Forward affine (no INVERSE_MAP) exercises matrix inversion. */
    {
        float shift[6] = {1.f, 0.f, 2.f, 0.f, 1.f, 1.f};
        u8ptr(&src, 2, 1)[0] = 200;
        memset(&dst, 0, sizeof dst);
        CHECK(cvcuda_warp_affine(&src, &dst, shift, CVCUDA_INTERP_LINEAR) == CVCUDA_OK,
              "warp forward shift");
        CHECK(u8ptr(&dst, 3, 3)[0] == 200, "forward shift maps (1,2) -> (3,3)");
        cvcuda_tensor_free(&dst);
        fill_rgb_u8(&src, 40, 50, 60);
    }

    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_gaussian(&src, &dst, 3, 0.8f) == CVCUDA_OK, "gauss");
    CHECK(u8ptr(&dst, 4, 4)[0] == 40, "gauss solid");
    cvcuda_tensor_free(&dst);

    /* Gaussian with ksize<=0, even ksize, and auto sigma<=0. */
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_gaussian(&src, &dst, 0, 0.f) == CVCUDA_OK, "gauss default ksize/sigma");
    CHECK(u8ptr(&dst, 4, 4)[0] == 40, "gauss default solid");
    cvcuda_tensor_free(&dst);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_gaussian(&src, &dst, 4, 0.f) == CVCUDA_OK, "gauss even ksize rounded to odd");
    CHECK(u8ptr(&dst, 4, 4)[0] == 40, "gauss even solid");
    cvcuda_tensor_free(&dst);

    /* ConvertTo: U8 -> F32 -> U8 with scale, offset, and clamping. */
    {
        CvcudaTensor f, u2;
        memset(&f, 0, sizeof f);
        CHECK(cvcuda_convertto(&src, &f, CVCUDA_DTYPE_F32, 0.5f, -30.f) == CVCUDA_OK,
              "convertto u8->f32");
        CHECK(fabsf(f32ptr(&f, 0, 0)[0] - (-10.f)) < 1e-5f, "40*0.5 - 30 = -10");
        CHECK(fabsf(f32ptr(&f, 0, 0)[2] - 0.f) < 1e-5f, "60*0.5 - 30 = 0");
        memset(&u2, 0, sizeof u2);
        CHECK(cvcuda_convertto(&f, &u2, CVCUDA_DTYPE_U8, 10.f, 260.f) == CVCUDA_OK,
              "convertto f32->u8");
        CHECK(u8ptr(&u2, 0, 0)[0] == 160 && u8ptr(&u2, 0, 0)[2] == 255, "f32->u8 scale and clamp");
        cvcuda_tensor_free(&u2);
        memset(&u2, 0, sizeof u2);
        CHECK(cvcuda_convertto(&f, &u2, CVCUDA_DTYPE_U8, 1.f, 0.f) == CVCUDA_OK,
              "convertto f32->u8 neg clamp");
        CHECK(u8ptr(&u2, 0, 0)[0] == 0, "f32->u8 negative clamped to 0");
        cvcuda_tensor_free(&u2);
        cvcuda_tensor_free(&f);
    }

    CHECK(cvcuda_tensor_alloc(&bg, 8, 8, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "bg");
    CHECK(cvcuda_tensor_alloc(&mask, 8, 8, 1, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "mask");
    fill_rgb_u8(&bg, 0, 0, 255);
    memset(mask.data, 255, mask.nbytes);
    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_composite(&src, &bg, &mask, &dst) == CVCUDA_OK, "comp");
    CHECK(u8ptr(&dst, 0, 0)[0] == 40 && u8ptr(&dst, 0, 0)[2] == 60, "comp fg");
    cvcuda_tensor_free(&dst);
    cvcuda_tensor_free(&bg);
    cvcuda_tensor_free(&mask);
    cvcuda_tensor_free(&src);
}

int main(void)
{
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_CPU) == CVCUDA_OK, "force cpu");
    CHECK(strcmp(cvcuda_backend(), "cpu") == 0, "backend cpu");
    test_bad_inputs();
    test_resize_32x24_to_16x12();
    test_cvtcolor_rgb_gray();
    test_normalize();
    test_crop();
    test_cheap_ops();
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("cvcuda cpu census passed (backend=%s hip=%d)\n", cvcuda_backend(),
           cvcuda_hip_available());
    return 0;
}
