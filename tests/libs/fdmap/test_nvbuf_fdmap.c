/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: includes/nvbufsurface.h NvBufSurfaceFromFd / GetMapParams
 * plus fdmap import of a VA-exported DMABUF. SKIP if CUDA_DEVICE alloc fails.
 */
#include <stdio.h>
#include <string.h>

#include "nvbuf_fdmap.h"
#include "nvbufsurface.h"

#ifdef MAINSTREAM_HAVE_VA
#include "../surface/nvbufsurface_priv.h"
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvBufSurface *make_dev(uint32_t w, uint32_t h)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    return s;
}

int main(void)
{
    NvBufSurface *orig = make_dev(64, 64);
    if (!orig) {
        printf("SKIP CUDA_DEVICE alloc (no VA/HIP surface)\n");
        return 0;
    }
    NvBufSurfaceMapParams mp;
    memset(&mp, 0, sizeof(mp));
    CHECK(NvBufSurfaceGetMapParams(orig, 0, &mp) == 0, "GetMapParams");
    CHECK(mp.fd != 0, "dmabuf fd");

    NvBufSurface *found = NULL;
    CHECK(NvBufSurfaceFromFd((int)mp.fd, (void **)&found) == 0, "FromFd live");
    CHECK(found == orig, "FromFd is creator");

    NvBufSurface *imp = NULL;
    CHECK(nvbuf_fdmap_import((int)mp.fd, &mp, &imp) == 0, "import");
    CHECK(imp != NULL && imp != orig, "wrap is new");
    NvBufSurface *found2 = NULL;
    CHECK(nvbuf_fdmap_from_fd((int)mp.fd, &found2) == 0, "fdmap from_fd");
    CHECK(found2 == imp, "registry prefers wrap");

    CHECK(NvBufSurfaceMap(orig, 0, 0, NVBUF_MAP_READ_WRITE) == 0, "map orig");
    uint8_t *p = (uint8_t *)orig->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = orig->surfaceList[0].planeParams.pitch[0];
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = 0x3C;
            px[1] = 0x11;
            px[2] = 0x22;
            px[3] = 0xFF;
        }
    NvBufSurfaceUnMap(orig, 0, 0);
    CHECK(NvBufSurfaceSyncForDevice(orig, 0, -1) == 0, "sync dev");
    CHECK(NvBufSurfaceSyncForCpu(imp, 0, -1) == 0, "sync cpu wrap");
    CHECK(NvBufSurfaceMap(imp, 0, 0, NVBUF_MAP_READ) == 0, "map wrap");
    uint8_t *q = (uint8_t *)imp->surfaceList[0].mappedAddr.addr[0];
    CHECK(q[0] == 0x3C && q[1] == 0x11, "same dmabuf pixels");
    NvBufSurfaceUnMap(imp, 0, 0);

#ifdef MAINSTREAM_HAVE_VA
    NvBufBatch *bi = nvbuf_batch_from_pub(imp);
    void *hip = NULL;
    if (bi && bi->items[0].va && nv_va_surface_hip_acquire(bi->items[0].va, &hip, 0) == NV_VA_OK &&
        hip) {
        printf("gpu fdmap HIP import ptr=%p\n", hip);
        CHECK(hip != NULL, "hip acquire imported");
    }
    else {
        printf("gpu fdmap: CPU dmabuf roundtrip only (no HIP import)\n");
    }
#endif

    nvbuf_fdmap_destroy(imp);
    NvBufSurfaceDestroy(orig);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbuf_fdmap: ok\n");
    return 0;
}
