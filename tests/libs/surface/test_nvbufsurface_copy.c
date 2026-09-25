/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* NvBufSurfaceCopy contract: includes/nvbufsurface.h and PORTING-MATRIX.md. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvBufSurfaceCreateParams sys_nv12(uint32_t w, uint32_t h)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    return p;
}

/* Header contract: equal buffer and batch sizes, with every plane copied. */
static void test_copy_contract(void)
{
    const NvBufSurfaceColorFormat formats[] = {NVBUF_COLOR_FORMAT_NV12, NVBUF_COLOR_FORMAT_YUV420,
                                               NVBUF_COLOR_FORMAT_RGBA};
    for (size_t f = 0; f < sizeof(formats) / sizeof(formats[0]); f++) {
        NvBufSurfaceCreateParams p = sys_nv12(66, 34);
        p.colorFormat = formats[f];
        NvBufSurface *src = NULL, *dst = NULL;
        CHECK(NvBufSurfaceCreate(&src, 2, &p) == 0, "copy source batch");
        CHECK(NvBufSurfaceCreate(&dst, 2, &p) == 0, "copy destination batch");
        if (!src || !dst) {
            NvBufSurfaceDestroy(src);
            NvBufSurfaceDestroy(dst);
            continue;
        }
        int src_map = NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_WRITE);
        int dst_map = NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ_WRITE);
        CHECK(src_map == 0, "map copy source");
        CHECK(dst_map == 0, "map copy destination");
        if (src_map != 0 || dst_map != 0) {
            NvBufSurfaceDestroy(src);
            NvBufSurfaceDestroy(dst);
            continue;
        }
        for (uint32_t i = 0; i < 2; i++) {
            NvBufSurfaceParams *a = &src->surfaceList[i];
            NvBufSurfaceParams *b = &dst->surfaceList[i];
            for (uint32_t plane = 0; plane < a->planeParams.num_planes; plane++) {
                uint8_t value = (uint8_t)(0x21 + i * 23 + plane * 37 + f);
                memset(a->mappedAddr.addr[plane], value, a->planeParams.psize[plane]);
                memset(b->mappedAddr.addr[plane], 0, b->planeParams.psize[plane]);
            }
        }
        CHECK(NvBufSurfaceCopy(src, dst) == 0, "copy all batch planes");
        for (uint32_t i = 0; i < 2; i++) {
            NvBufSurfaceParams *b = &dst->surfaceList[i];
            for (uint32_t plane = 0; plane < b->planeParams.num_planes; plane++) {
                uint8_t value = (uint8_t)(0x21 + i * 23 + plane * 37 + f);
                uint32_t row_bytes =
                    b->planeParams.width[plane] * b->planeParams.bytesPerPix[plane];
                for (uint32_t y = 0; y < b->planeParams.height[plane]; y++) {
                    uint8_t *row = (uint8_t *)b->mappedAddr.addr[plane] +
                                   (size_t)y * b->planeParams.pitch[plane];
                    for (uint32_t x = 0; x < row_bytes; x++)
                        CHECK(row[x] == value, "copy every pixel of every plane");
                }
            }
        }
        CHECK(NvBufSurfaceUnMap(src, -1, -1) == 0, "unmap copy source");
        CHECK(NvBufSurfaceUnMap(dst, -1, -1) == 0, "unmap copy destination");
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
    }

    NvBufSurfaceCreateParams p = sys_nv12(64, 32);
    NvBufSurface *src = NULL, *dst = NULL;
    CHECK(NvBufSurfaceCreate(&src, 1, &p) == 0, "mismatch source");
    p.width = 32;
    CHECK(NvBufSurfaceCreate(&dst, 1, &p) == 0, "mismatch destination");
    if (src && dst)
        CHECK(NvBufSurfaceCopy(src, dst) == -1, "different buffer size rejected");
    NvBufSurfaceDestroy(dst);
    dst = NULL;
    p.width = 64;
    CHECK(NvBufSurfaceCreate(&dst, 2, &p) == 0, "mismatch batch destination");
    if (src && dst)
        CHECK(NvBufSurfaceCopy(src, dst) == -1, "different batch size rejected");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

/* Set MAINSTREAM_REQUIRE_AMD_COPY=1 for the on-box gate: a SKIP is a failure. */
static void test_copy_amd(void)
{
    const struct {
        NvBufSurfaceColorFormat format;
        NvBufSurfaceMemType host_type;
    } cases[] = {{NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_PINNED},
                 {NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_CUDA_UNIFIED},
                 {NVBUF_COLOR_FORMAT_YUV420, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_NV12_10LE, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_BGRA, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_GRAY8, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_BGRx, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_RGB, NVBUF_MEM_SYSTEM},
                 {NVBUF_COLOR_FORMAT_BGR, NVBUF_MEM_SYSTEM}};
    const char *id = getenv("MAINSTREAM_COPY_GPU_ID");
    uint32_t gpu_id = id ? (uint32_t)strtoul(id, NULL, 10) : 0;
    int require = getenv("MAINSTREAM_REQUIRE_AMD_COPY") != NULL;
    for (size_t f = 0; f < sizeof(cases) / sizeof(cases[0]); f++) {
        NvBufSurfaceCreateParams p = sys_nv12(64, 32);
        p.colorFormat = cases[f].format;
        p.memType = cases[f].host_type;
        p.gpuId = gpu_id;
        NvBufSurface *host_src = NULL, *host_dst = NULL;
        NvBufSurface *dev_src = NULL, *dev_dst = NULL;
        p.memType = NVBUF_MEM_CUDA_DEVICE;
        (void)NvBufSurfaceCreate(&dev_src, 2, &p);
        if (!dev_src) {
            if (require)
                CHECK(0, "AMD copy device allocation required");
            else
                printf("SKIP AMD copy gpu=%u format=%zu (device allocation failed)\n", gpu_id, f);
            goto done;
        }
        p.memType = cases[f].host_type;
        CHECK(NvBufSurfaceCreate(&host_src, 2, &p) == 0, "AMD copy host source");
        CHECK(NvBufSurfaceCreate(&host_dst, 2, &p) == 0, "AMD copy host destination");
        p.memType = NVBUF_MEM_CUDA_DEVICE;
        CHECK(NvBufSurfaceCreate(&dev_dst, 2, &p) == 0, "AMD copy second device batch");
        if (!host_src || !host_dst || !dev_dst)
            goto done;
        if (NvBufSurfaceMap(host_src, -1, -1, NVBUF_MAP_WRITE) != 0) {
            CHECK(0, "map AMD copy host");
            goto done;
        }
        for (uint32_t i = 0; i < 2; i++) {
            NvBufSurfaceParams *a = &host_src->surfaceList[i];
            for (uint32_t plane = 0; plane < a->planeParams.num_planes; plane++)
                memset(a->mappedAddr.addr[plane], (int)(0x31 + f + i * 19 + plane * 41),
                       a->planeParams.psize[plane]);
        }
        if (NvBufSurfaceCopy(host_src, dev_src) != 0) {
            CHECK(0, "HIP H2D copy");
            goto done;
        }
        if (NvBufSurfaceCopy(dev_src, dev_dst) != 0) {
            CHECK(0, "HIP D2D copy");
            goto done;
        }
        if (NvBufSurfaceCopy(dev_dst, host_dst) != 0) {
            CHECK(0, "HIP D2H copy");
            goto done;
        }
        if (NvBufSurfaceMap(host_dst, -1, -1, NVBUF_MAP_READ) != 0) {
            CHECK(0, "map AMD copy result");
            goto done;
        }
        for (uint32_t i = 0; i < 2; i++) {
            NvBufSurfaceParams *a = &host_src->surfaceList[i];
            NvBufSurfaceParams *b = &host_dst->surfaceList[i];
            for (uint32_t plane = 0; plane < a->planeParams.num_planes; plane++) {
                uint32_t row_bytes =
                    a->planeParams.width[plane] * a->planeParams.bytesPerPix[plane];
                for (uint32_t y = 0; y < a->planeParams.height[plane]; y++) {
                    const uint8_t *ar = (const uint8_t *)a->mappedAddr.addr[plane] +
                                        (size_t)y * a->planeParams.pitch[plane];
                    const uint8_t *br = (const uint8_t *)b->mappedAddr.addr[plane] +
                                        (size_t)y * b->planeParams.pitch[plane];
                    CHECK(memcmp(ar, br, row_bytes) == 0, "AMD copy roundtrip pixels");
                }
            }
        }
    done:
        NvBufSurfaceDestroy(host_src);
        NvBufSurfaceDestroy(host_dst);
        NvBufSurfaceDestroy(dev_src);
        NvBufSurfaceDestroy(dev_dst);
    }
}

int main(void)
{
    test_copy_contract();
    test_copy_amd();
    if (g_fail)
        fprintf(stderr, "%d copy checks failed\n", g_fail);
    else
        puts("nvbufsurface copy: all checks passed");
    return g_fail ? 1 : 0;
}
