/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP extra for CV-CUDA. Same contract as test_cvcuda.c on device
 * tensors: resize 32×24 RGB → 16×12, RGB→GRAY, normalize, crop.
 * SKIP without HIP. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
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

static int to_host(const CvcudaTensor *dev, CvcudaTensor *host)
{
    memset(host, 0, sizeof *host);
    return cvcuda_tensor_to_host(dev, host);
}

int main(void)
{
    CvcudaTensor src_h, src_d, dst_d, dst_h;
    int x, y, c;

    if (!cvcuda_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_HIP) == CVCUDA_OK, "hip backend");
    CHECK(strcmp(cvcuda_backend(), "hip") == 0, "backend name hip");

    CHECK(cvcuda_tensor_alloc(&src_h, 24, 32, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "host src");
    for (y = 0; y < 24; y++) {
        for (x = 0; x < 32; x++) {
            uint8_t *p = u8ptr(&src_h, y, x);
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
    memset(&src_d, 0, sizeof src_d);
    CHECK(cvcuda_tensor_to_device(&src_h, &src_d) == CVCUDA_OK, "H2D");
    CHECK(src_d.device == CVCUDA_DEVICE_HIP, "device flag");

    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_resize(&src_d, &dst_d, 12, 16, CVCUDA_INTERP_NEAREST) == CVCUDA_OK, "hip resize");
    CHECK(dst_d.device == CVCUDA_DEVICE_HIP, "resize stays device");
    CHECK(to_host(&dst_d, &dst_h) == CVCUDA_OK, "D2H resize");
    CHECK(dst_h.width == 16 && dst_h.height == 12 && dst_h.channels == 3, "hip 16x12x3");
    CHECK(u8ptr(&dst_h, 0, 0)[0] == 255 && u8ptr(&dst_h, 0, 8)[2] == 255, "hip nearest split");
    cvcuda_tensor_free(&dst_h);
    cvcuda_tensor_free(&dst_d);

    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_cvtcolor(&src_d, &dst_d, CVCUDA_RGB2GRAY) == CVCUDA_OK, "hip gray");
    CHECK(to_host(&dst_d, &dst_h) == CVCUDA_OK, "D2H gray");
    CHECK(dst_h.channels == 1 && dst_h.width == 32 && dst_h.height == 24, "hip gray shape");
    {
        int gy = u8ptr(&dst_h, 0, 0)[0];
        CHECK(gy >= 75 && gy <= 77, "hip red luma");
    }
    cvcuda_tensor_free(&dst_h);
    cvcuda_tensor_free(&dst_d);

    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_customcrop(&src_d, &dst_d, 4, 3, 10, 8) == CVCUDA_OK, "hip crop");
    CHECK(to_host(&dst_d, &dst_h) == CVCUDA_OK, "D2H crop");
    CHECK(dst_h.width == 10 && dst_h.height == 8, "hip crop size");
    CHECK(u8ptr(&dst_h, 0, 0)[0] == u8ptr(&src_h, 3, 4)[0], "hip crop pixel");
    cvcuda_tensor_free(&dst_h);
    cvcuda_tensor_free(&dst_d);

    /* D2D copy and to_device on an already-device tensor (alias and distinct). */
    CHECK(cvcuda_tensor_to_device(&src_d, &src_d) == CVCUDA_OK, "to_device self alias");
    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_tensor_to_device(&src_d, &dst_d) == CVCUDA_OK, "to_device D2D clone");
    CHECK(dst_d.device == CVCUDA_DEVICE_HIP, "D2D clone stays device");
    CHECK(to_host(&dst_d, &dst_h) == CVCUDA_OK, "D2H clone");
    CHECK(u8ptr(&dst_h, 0, 0)[0] == 255 && u8ptr(&dst_h, 0, 16)[2] == 255, "D2D clone matches");
    cvcuda_tensor_free(&dst_h);
    cvcuda_tensor_free(&dst_d);

    /* HIP convertto, gaussian, composite, warp_affine. */
    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_convertto(&src_d, &dst_d, CVCUDA_DTYPE_F32, 1.f / 255.f, 0.f) == CVCUDA_OK,
          "hip convertto");
    CHECK(to_host(&dst_d, &dst_h) == CVCUDA_OK, "D2H convertto");
    CHECK(fabsf(f32ptr(&dst_h, 0, 0)[0] - 1.f) < 1e-4f, "hip convertto 255 -> 1.0");
    cvcuda_tensor_free(&dst_h);
    cvcuda_tensor_free(&dst_d);

    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_gaussian(&src_d, &dst_d, 3, 0.8f) == CVCUDA_OK, "hip gaussian");
    cvcuda_tensor_free(&dst_d);

    {
        float ident[6] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        memset(&dst_d, 0, sizeof dst_d);
        CHECK(cvcuda_warp_affine(&src_d, &dst_d, ident,
                                 CVCUDA_INTERP_NEAREST | CVCUDA_WARP_INVERSE_MAP) == CVCUDA_OK,
              "hip warp");
        cvcuda_tensor_free(&dst_d);
    }

    /* CPU backend fallback on HIP device tensors (stages through host_view/run_cpu). */
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_CPU) == CVCUDA_OK, "force cpu on device tensors");
    memset(&dst_d, 0, sizeof dst_d);
    CHECK(cvcuda_resize(&src_d, &dst_d, 12, 16, CVCUDA_INTERP_NEAREST) == CVCUDA_OK,
          "cpu-fallback resize on device tensor");
    CHECK(dst_d.device == CVCUDA_DEVICE_HIP, "cpu-fallback resize keeps device");
    CHECK(to_host(&dst_d, &dst_h) == CVCUDA_OK, "D2H cpu-fallback resize");
    CHECK(u8ptr(&dst_h, 0, 0)[0] == 255 && u8ptr(&dst_h, 0, 8)[2] == 255,
          "cpu-fallback resize pixels");
    cvcuda_tensor_free(&dst_h);
    cvcuda_tensor_free(&dst_d);

    {
        CvcudaTensor mask_h, mask_d;
        CHECK(cvcuda_tensor_alloc(&mask_h, 24, 32, 1, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) ==
                  CVCUDA_OK,
              "mask host");
        memset(mask_h.data, 255, mask_h.nbytes);
        memset(&mask_d, 0, sizeof mask_d);
        CHECK(cvcuda_tensor_to_device(&mask_h, &mask_d) == CVCUDA_OK, "mask H2D");
        memset(&dst_d, 0, sizeof dst_d);
        CHECK(cvcuda_composite(&src_d, &src_d, &mask_d, &dst_d) == CVCUDA_OK,
              "cpu-fallback composite on device tensors");
        CHECK(dst_d.device == CVCUDA_DEVICE_HIP, "cpu-fallback composite keeps device");
        cvcuda_tensor_free(&dst_d);
        CHECK(cvcuda_set_backend(CVCUDA_BACKEND_HIP) == CVCUDA_OK, "restore hip backend");
        memset(&dst_d, 0, sizeof dst_d);
        CHECK(cvcuda_composite(&src_d, &src_d, &mask_d, &dst_d) == CVCUDA_OK, "hip composite");
        cvcuda_tensor_free(&dst_d);
        cvcuda_tensor_free(&mask_d);
        cvcuda_tensor_free(&mask_h);
    }

    cvcuda_tensor_free(&src_d);
    cvcuda_tensor_free(&src_h);

    {
        CvcudaTensor fs, fd, fh;
        float base[3] = {2.f, 2.f, 2.f};
        float scale[3] = {0.5f, 0.5f, 0.5f};
        CHECK(cvcuda_tensor_alloc(&fs, 4, 4, 3, CVCUDA_DTYPE_F32, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
              "f32 host");
        for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++)
                for (c = 0; c < 3; c++)
                    f32ptr(&fs, y, x)[c] = 10.f;
        memset(&fd, 0, sizeof fd);
        CHECK(cvcuda_tensor_to_device(&fs, &fd) == CVCUDA_OK, "f32 H2D");
        memset(&dst_d, 0, sizeof dst_d);
        CHECK(cvcuda_normalize(&fd, &dst_d, base, 3, scale, 3, 0, 1.f, 0.f, 0.f) == CVCUDA_OK,
              "hip norm");
        CHECK(to_host(&dst_d, &fh) == CVCUDA_OK, "D2H norm");
        CHECK(fabsf(f32ptr(&fh, 0, 0)[0] - 4.f) < 1e-4f, "hip (10-2)*0.5");
        cvcuda_tensor_free(&fh);
        cvcuda_tensor_free(&dst_d);
        cvcuda_tensor_free(&fd);
        cvcuda_tensor_free(&fs);
    }

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("cvcuda hip census passed\n");
    return 0;
}
