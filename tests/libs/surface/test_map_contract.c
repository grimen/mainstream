/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #302: public NvBufSurface map/unmap and map descriptor contract.
 * The header promises plane-selective mapping, a matching unmap, and a
 * descriptor query that can be used independently of CPU mapping state.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nvbufsurface.h"

static int failures;
#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static NvBufSurface *make_surface(NvBufSurfaceMemType type, uint32_t gpu, uint32_t batch)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    p.gpuId = gpu;
    p.width = 128;
    p.height = 64;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = type;
    CHECK(NvBufSurfaceCreate(&s, batch, &p) == 0);
    return s;
}

static void test_host(void)
{
    NvBufSurface *s = make_surface(NVBUF_MEM_SYSTEM, 0, 2);
    if (!s)
        return;
    NvBufSurfaceMapParams before = {0}, after = {0};
    CHECK(NvBufSurfaceGetMapParams(s, 0, &before) == 0);
    CHECK(before.num_planes == 2);
    CHECK(before.totalSize == s->surfaceList[0].dataSize);
    CHECK(before.planes[0].pitch == s->surfaceList[0].planeParams.pitch[0]);
    CHECK(before.planes[1].offset == s->surfaceList[0].planeParams.offset[1]);
    CHECK(before.planes[1].psize == s->surfaceList[0].planeParams.psize[1]);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);

    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0);
    void *y = s->surfaceList[0].mappedAddr.addr[0];
    CHECK(y != NULL && s->surfaceList[0].mappedAddr.addr[1] == NULL);
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(NvBufSurfaceMap(s, 0, 1, NVBUF_MAP_WRITE) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] != NULL);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(NvBufSurfaceUnMap(s, 0, 1) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] == NULL);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == -1);

    CHECK(NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ_WRITE) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] && s->surfaceList[0].mappedAddr.addr[1]);
    CHECK(s->surfaceList[1].mappedAddr.addr[0] && s->surfaceList[1].mappedAddr.addr[1]);
    CHECK(NvBufSurfaceUnMap(s, -1, -1) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] == NULL);
    CHECK(s->surfaceList[1].mappedAddr.addr[0] == NULL);
    CHECK(s->surfaceList[1].mappedAddr.addr[1] == NULL);

    /* A late invalid plane descriptor must release earlier batch mappings. */
    uint32_t saved_offset = s->surfaceList[1].planeParams.offset[1];
    s->surfaceList[1].planeParams.offset[1] = s->surfaceList[1].dataSize + 1;
    CHECK(NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ) == -1);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] == NULL);
    CHECK(s->surfaceList[1].mappedAddr.addr[0] == NULL);
    CHECK(s->surfaceList[1].mappedAddr.addr[1] == NULL);
    s->surfaceList[1].planeParams.offset[1] = saved_offset;

    CHECK(NvBufSurfaceMap(s, 0, -2, NVBUF_MAP_READ) == -1);
    CHECK(NvBufSurfaceMap(s, 0, 2, NVBUF_MAP_READ) == -1);
    CHECK(NvBufSurfaceMap(s, -2, 0, NVBUF_MAP_READ) == -1);
    CHECK(NvBufSurfaceMap(s, 0, 0, (NvBufSurfaceMemMapFlags)99) == -1);
    CHECK(NvBufSurfaceUnMap(s, 0, -2) == -1);
    CHECK(NvBufSurfaceUnMap(s, 0, 2) == -1);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);
    CHECK(NvBufSurfaceGetMapParams(s, 0, &after) == 0);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);
    NvBufSurfaceParamsEx ex = {0};
    ex.chromaSubsampling.chromaLocHoriz = 1;
    ex.chromaSubsampling.chromaLocVert = 2;
    ex.planeParamsex.scanformat[0] = NVBUF_DISPLAYSCANFORMAT_INTERLACED;
    ex.planeParamsex.scanformat[1] = NVBUF_DISPLAYSCANFORMAT_INTERLACED;
    ex.planeParamsex.secondfieldoffset[0] = 256;
    ex.planeParamsex.blockheightlog2[1] = 3;
    ex.planeParamsex.flags[1] = 0x1234;
    s->surfaceList[0].paramex = &ex;
    CHECK(NvBufSurfaceGetMapParams(s, 0, &after) == 0);
    CHECK(after.scanformat == NVBUF_DISPLAYSCANFORMAT_INTERLACED);
    CHECK(after.chromaSubsampling.chromaLocHoriz == 1);
    CHECK(after.chromaSubsampling.chromaLocVert == 2);
    CHECK(after.planes[0].secondfieldoffset == 256);
    CHECK(after.planes[1].blockheightlog2 == 3);
    CHECK(after.planes[1].flags == 0x1234);
    s->surfaceList[0].paramex = NULL;
    CHECK(NvBufSurfaceGetMapParams(s, -1, &after) == -1);
    CHECK(NvBufSurfaceGetMapParams(s, 2, &after) == -1);
    CHECK(NvBufSurfaceGetMapParams(s, 0, NULL) == -1);
    uint32_t saved_count = s->surfaceList[0].planeParams.num_planes;
    s->surfaceList[0].planeParams.num_planes = NVBUF_MAX_PLANES + 1;
    CHECK(NvBufSurfaceGetMapParams(s, 0, &after) == -1);
    s->surfaceList[0].planeParams.num_planes = saved_count;
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

static void test_device(uint32_t gpu)
{
    NvBufSurface *s = make_surface(NVBUF_MEM_CUDA_DEVICE, gpu, 1);
    if (!s)
        return; /* CHECK above makes an unavailable device a failed gate. */
    NvBufSurfaceMapParams mp = {0};
    CHECK(NvBufSurfaceGetMapParams(s, 0, &mp) == 0);
    CHECK(mp.gpuId == gpu && mp.num_planes == 2);
    CHECK(mp.memType == NVBUF_MEM_CUDA_DEVICE);
    CHECK(mp.fd <= INT32_MAX && fcntl((int)mp.fd, F_GETFD) >= 0);
    CHECK(mp.planes[0].pitch == s->surfaceList[0].planeParams.pitch[0]);
    CHECK(mp.planes[1].offset == s->surfaceList[0].planeParams.offset[1]);
    CHECK(NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ_WRITE) == 0);
    void *y = s->surfaceList[0].mappedAddr.addr[0];
    void *uv = s->surfaceList[0].mappedAddr.addr[1];
    CHECK(y && uv);
    if (y && uv) {
        ((uint8_t *)y)[0] = 0x37;
        ((uint8_t *)uv)[0] = 0x91;
    }
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] == uv);
    CHECK(NvBufSurfaceUnMap(s, 0, 1) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] == NULL);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);
    CHECK(NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) == 0);
    CHECK(((uint8_t *)s->surfaceList[0].mappedAddr.addr[0])[0] == 0x37);
    CHECK(((uint8_t *)s->surfaceList[0].mappedAddr.addr[1])[0] == 0x91);
    CHECK(NvBufSurfaceUnMap(s, 0, -1) == 0);
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

static void test_imported_fd(void)
{
    char path[] = "/tmp/nvbuf-map-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0)
        return;
    unlink(path);
    CHECK(ftruncate(fd, 128 * 64 + 128 * 32) == 0);
    NvBufSurfaceMapParams input = {0};
    input.num_planes = 2;
    input.fd = (uint64_t)fd;
    input.totalSize = 128 * 64 + 128 * 32;
    input.memType = NVBUF_MEM_SYSTEM;
    input.layout = NVBUF_LAYOUT_PITCH;
    input.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    input.planes[0].width = 128;
    input.planes[0].height = 64;
    input.planes[0].pitch = 128;
    input.planes[0].psize = 128 * 64;
    input.planes[1].width = 64;
    input.planes[1].height = 32;
    input.planes[1].pitch = 128;
    input.planes[1].offset = 128 * 64;
    input.planes[1].psize = 128 * 32;
    input.scanformat = NVBUF_DISPLAYSCANFORMAT_INTERLACED;
    input.chromaSubsampling.chromaLocHoriz = 1;
    input.chromaSubsampling.chromaLocVert = 2;
    input.planes[0].secondfieldoffset = 256;
    input.planes[1].secondfieldoffset = 128;
    input.planes[0].flags = 0x12;
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceImport(&s, &input) == 0);
    close(fd); /* The imported surface must own its duplicate. */
    if (!s)
        return;
    NvBufSurfaceMapParams output = {0};
    CHECK(NvBufSurfaceGetMapParams(s, 0, &output) == 0);
    CHECK(output.fd != input.fd);
    CHECK(output.scanformat == input.scanformat);
    CHECK(output.chromaSubsampling.chromaLocHoriz == input.chromaSubsampling.chromaLocHoriz);
    CHECK(output.chromaSubsampling.chromaLocVert == input.chromaSubsampling.chromaLocVert);
    CHECK(output.planes[0].secondfieldoffset == input.planes[0].secondfieldoffset);
    CHECK(output.planes[1].secondfieldoffset == input.planes[1].secondfieldoffset);
    CHECK(output.planes[0].flags == input.planes[0].flags);
    CHECK(fcntl((int)output.fd, F_GETFD) >= 0);
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_WRITE) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[1] == NULL);
    ((uint8_t *)s->surfaceList[0].mappedAddr.addr[0])[0] = 0x5a;
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    uint8_t byte = 0;
    CHECK(pread((int)output.fd, &byte, 1, 0) == 1 && byte == 0x5a);
    CHECK(NvBufSurfaceDestroy(s) == 0);
    CHECK(fcntl((int)output.fd, F_GETFD) == -1);
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--device") == 0) {
        char *end = NULL;
        unsigned long gpu = strtoul(argv[2], &end, 10);
        if (!end || *end || gpu > UINT32_MAX)
            return 2;
        test_device((uint32_t)gpu);
    }
    else if (argc == 1) {
        test_host();
        test_imported_fd();
    }
    else {
        return 2;
    }
    return failures ? 1 : 0;
}
