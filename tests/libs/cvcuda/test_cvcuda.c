/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for portable CV-CUDA (#209) from public docs, not the impl:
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

    memset(&dst, 0, sizeof dst);
    CHECK(cvcuda_gaussian(&src, &dst, 3, 0.8f) == CVCUDA_OK, "gauss");
    CHECK(u8ptr(&dst, 4, 4)[0] == 40, "gauss solid");
    cvcuda_tensor_free(&dst);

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
