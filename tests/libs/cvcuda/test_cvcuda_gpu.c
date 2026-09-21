/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP extra for CV-CUDA (#209). Same contract as test_cvcuda.c on device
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
