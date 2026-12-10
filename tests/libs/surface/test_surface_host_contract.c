/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host-memory NvBufSurface contract, derived from includes/nvbufsurface.h and
 * tests/libs/surface/README.md. Everything here runs without a GPU:
 * per-format plane layouts, rejected parameters, contiguous batches, extended
 * allocation, MemSet scope, Copy and raw-plane transfers, DMABUF/file import
 * validation, FromFd lookup, and the internal reference count that elements
 * use to share one surface.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "nvbufsurface.h"

/* Internal sharing interface (src/libs/surface/nvbufsurface_priv.h), used by
 * the muxer and converter: each ref needs one more NvBufSurfaceDestroy. */
extern int nvbuf_surface_ref_internal(NvBufSurface *s);
extern int nvbuf_surface_unique_internal(NvBufSurface *s);
extern uint32_t nvbuf_surface_live_count(void);
/* The header's NvBufSurfaceImport documentation tells callers to release
 * imports with NvBufferDestroy, which it does not declare. */
extern int NvBufferDestroy(NvBufSurface *surf);

static int failures;
#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static NvBufSurface *const SENTINEL = (NvBufSurface *)(uintptr_t)0x1;

static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd");
    int n = 0;
    if (!d)
        return -1;
    while (readdir(d))
        n++;
    closedir(d);
    return n;
}

static NvBufSurfaceCreateParams sys_params(NvBufSurfaceColorFormat fmt, uint32_t w, uint32_t h)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    return p;
}

static NvBufSurface *create_sys(NvBufSurfaceColorFormat fmt, uint32_t w, uint32_t h, uint32_t batch)
{
    NvBufSurfaceCreateParams p = sys_params(fmt, w, h);
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, batch, &p) == 0);
    return s;
}

/* ---- colour formats and their plane layouts ---------------------------- */

typedef struct {
    NvBufSurfaceColorFormat fmt;
    uint32_t planes;
    uint32_t bpp[3];
    uint32_t chroma_div; /* 1: full-size planes, 2: 4:2:0 chroma */
} FormatRow;

/* Plane count and bytes per pixel follow the format names in the header:
 * semi-planar 4:2:0 (NV12 family; 10-bit NV12 stores 16-bit samples), planar
 * 4:2:0 (YUV420), packed 4:2:2 (UYVY), packed 24/32-bit RGB and 8-bit gray. */
static const FormatRow k_formats[] = {
    {NVBUF_COLOR_FORMAT_GRAY8, 1, {1}, 1},
    {NVBUF_COLOR_FORMAT_UYVY, 1, {2}, 1},
    {NVBUF_COLOR_FORMAT_NV12, 2, {1, 2}, 2},
    {NVBUF_COLOR_FORMAT_NV12_ER, 2, {1, 2}, 2},
    {NVBUF_COLOR_FORMAT_NV12_709, 2, {1, 2}, 2},
    {NVBUF_COLOR_FORMAT_NV12_709_ER, 2, {1, 2}, 2},
    {NVBUF_COLOR_FORMAT_NV12_10LE, 2, {2, 4}, 2},
    {NVBUF_COLOR_FORMAT_YUV420, 3, {1, 1, 1}, 2},
    {NVBUF_COLOR_FORMAT_YUV420_ER, 3, {1, 1, 1}, 2},
    {NVBUF_COLOR_FORMAT_RGBA, 1, {4}, 1},
    {NVBUF_COLOR_FORMAT_BGRA, 1, {4}, 1},
    {NVBUF_COLOR_FORMAT_ARGB, 1, {4}, 1},
    {NVBUF_COLOR_FORMAT_ABGR, 1, {4}, 1},
    {NVBUF_COLOR_FORMAT_RGBx, 1, {4}, 1},
    {NVBUF_COLOR_FORMAT_BGRx, 1, {4}, 1},
    {NVBUF_COLOR_FORMAT_RGB, 1, {3}, 1},
    {NVBUF_COLOR_FORMAT_BGR, 1, {3}, 1},
};

static void check_layout(const FormatRow *row, uint32_t w, uint32_t h)
{
    NvBufSurface *s = create_sys(row->fmt, w, h, 1);
    if (!s)
        return;
    const NvBufSurfaceParams *sp = &s->surfaceList[0];
    const NvBufSurfacePlaneParams *pp = &sp->planeParams;
    CHECK(sp->colorFormat == row->fmt);
    CHECK(sp->layout == NVBUF_LAYOUT_PITCH);
    CHECK(pp->num_planes == row->planes);
    CHECK(sp->pitch == pp->pitch[0]);
    uint64_t end = 0;
    for (uint32_t p = 0; p < row->planes && p < pp->num_planes; p++) {
        uint32_t div = p == 0 ? 1 : row->chroma_div;
        /* Odd luma sizes round the chroma plane up (README: rounded chroma). */
        CHECK(pp->width[p] == (w + div - 1) / div);
        CHECK(pp->height[p] == (h + div - 1) / div);
        CHECK(pp->bytesPerPix[p] == row->bpp[p]);
        CHECK(pp->pitch[p] >= pp->width[p] * pp->bytesPerPix[p]);
        CHECK(pp->psize[p] >= (uint64_t)pp->pitch[p] * pp->height[p]);
        CHECK(pp->offset[p] >= end); /* planes never overlap */
        end = (uint64_t)pp->offset[p] + pp->psize[p];
    }
    CHECK(pp->offset[0] == 0);
    CHECK(sp->dataSize >= end);
    /* Every plane must be backed: write its last row's last pixel. */
    CHECK(NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ_WRITE) == 0);
    for (uint32_t p = 0; p < pp->num_planes; p++) {
        uint8_t *base = (uint8_t *)sp->mappedAddr.addr[p];
        CHECK(base != NULL);
        if (base)
            base[(size_t)(pp->height[p] - 1) * pp->pitch[p] + pp->width[p] * pp->bytesPerPix[p] -
                 1] = 0xee;
    }
    CHECK(NvBufSurfaceUnMap(s, 0, -1) == 0);
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

static void test_format_layouts(void)
{
    for (size_t i = 0; i < sizeof(k_formats) / sizeof(k_formats[0]); i++) {
        check_layout(&k_formats[i], 1920, 1080);
        check_layout(&k_formats[i], 33, 17);
    }
}

static void expect_create_fails(NvBufSurfaceCreateParams p, uint32_t batch)
{
    NvBufSurface *s = SENTINEL;
    uint32_t live = nvbuf_surface_live_count();
    CHECK(NvBufSurfaceCreate(&s, batch, &p) == -1);
    CHECK(s == SENTINEL); /* the output is untouched on failure */
    CHECK(nvbuf_surface_live_count() == live);
}

static void test_rejected_geometry(void)
{
    expect_create_fails(sys_params(NVBUF_COLOR_FORMAT_NV12, 0, 64), 1);
    expect_create_fails(sys_params(NVBUF_COLOR_FORMAT_NV12, 64, 0), 1);
    expect_create_fails(sys_params(NVBUF_COLOR_FORMAT_INVALID, 64, 64), 1);
    expect_create_fails(sys_params(NVBUF_COLOR_FORMAT_LAST, 64, 64), 1);
    /* One row of 0x7fffffff RGBA pixels does not fit a 32-bit pitch. */
    expect_create_fails(sys_params(NVBUF_COLOR_FORMAT_RGBA, 0x7fffffffu, 1), 1);
    /* A 65536 x 65536 RGBA image does not fit the 32-bit dataSize. */
    expect_create_fails(sys_params(NVBUF_COLOR_FORMAT_RGBA, 65536, 65536), 1);
    /* Linear (pitch) storage only: DESIGN.md section 6.2. */
    NvBufSurfaceCreateParams block = sys_params(NVBUF_COLOR_FORMAT_NV12, 64, 64);
    block.layout = NVBUF_LAYOUT_BLOCK_LINEAR;
    expect_create_fails(block, 1);
    /* An allocation the host cannot satisfy fails cleanly. */
    NvBufSurfaceCreateParams huge = sys_params(NVBUF_COLOR_FORMAT_GRAY8, 0, 0);
    huge.size = UINT32_MAX;
    huge.isContiguous = true;
    expect_create_fails(huge, 1u << 16); /* 256 TiB */
}

/* Device memory types need a GPU. Either they work and report the requested
 * type, or they fail without touching the output. */
static void test_device_types_without_gpu_contract(void)
{
    const NvBufSurfaceMemType types[] = {NVBUF_MEM_CUDA_PINNED, NVBUF_MEM_CUDA_UNIFIED,
                                         NVBUF_MEM_CUDA_DEVICE};
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 64, 32);
        p.memType = types[i];
        NvBufSurface *s = SENTINEL;
        if (NvBufSurfaceCreate(&s, 1, &p) == 0) {
            CHECK(s != SENTINEL && s->memType == types[i]);
            CHECK(NvBufSurfaceDestroy(s) == 0);
        }
        else
            CHECK(s == SENTINEL);
    }
}

/* ---- isContiguous: one allocation, buffers back to back ---------------- */

static void test_contiguous_batch(void)
{
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_NV12, 64, 32);
    p.isContiguous = true;
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 3, &p) == 0);
    if (!s)
        return;
    CHECK(s->isContiguous);
    const NvBufSurfaceParams *first = &s->surfaceList[0];
    for (uint32_t i = 1; i < 3; i++) {
        const NvBufSurfaceParams *sp = &s->surfaceList[i];
        CHECK((uint8_t *)sp->dataPtr == (uint8_t *)first->dataPtr + (size_t)i * first->dataSize);
        CHECK(sp->dataSize == first->dataSize);
        CHECK(memcmp(&sp->planeParams, &first->planeParams, sizeof(sp->planeParams)) == 0);
    }
    /* Buffers are distinct: filling buffer 1 leaves 0 and 2 alone. */
    CHECK(NvBufSurfaceMemSet(s, -1, -1, 0x00) == 0);
    CHECK(NvBufSurfaceMemSet(s, 1, -1, 0x77) == 0);
    CHECK(NvBufSurfaceMap(s, -1, 0, NVBUF_MAP_READ) == 0);
    CHECK(((uint8_t *)s->surfaceList[0].mappedAddr.addr[0])[0] == 0x00);
    CHECK(((uint8_t *)s->surfaceList[1].mappedAddr.addr[0])[0] == 0x77);
    CHECK(((uint8_t *)s->surfaceList[2].mappedAddr.addr[0])[0] == 0x00);
    CHECK(NvBufSurfaceUnMap(s, -1, 0) == 0);
    CHECK(NvBufSurfaceDestroy(s) == 0);

    /* params.size overrides image fields for every buffer of the batch. */
    NvBufSurfaceCreateParams raw = sys_params(NVBUF_COLOR_FORMAT_INVALID, 0, 0);
    raw.size = 1000;
    raw.isContiguous = true;
    CHECK(NvBufSurfaceCreate(&s, 2, &raw) == 0);
    if (!s)
        return;
    CHECK(s->surfaceList[0].dataSize >= 1000);
    CHECK((uint8_t *)s->surfaceList[1].dataPtr ==
          (uint8_t *)s->surfaceList[0].dataPtr + s->surfaceList[0].dataSize);
    CHECK(NvBufferDestroy(s) == 0); /* the legacy destroy name frees it too */
}

/* ---- NvBufSurfaceAllocate ---------------------------------------------- */

static void test_allocate_extended(void)
{
    NvBufSurfaceAllocateParams ap;
    memset(&ap, 0, sizeof(ap));
    ap.params = sys_params(NVBUF_COLOR_FORMAT_RGBA, 30, 8);
    NvBufSurface *s = SENTINEL;

    CHECK(NvBufSurfaceAllocate(NULL, 1, &ap) == -1);
    CHECK(NvBufSurfaceAllocate(&s, 1, NULL) == -1);
    CHECK(NvBufSurfaceAllocate(&s, 0, &ap) == -1);
    ap.displayscanformat = (NvBufSurfaceDisplayScanFormat)7;
    CHECK(NvBufSurfaceAllocate(&s, 1, &ap) == -1);
    CHECK(s == SENTINEL);
    ap.displayscanformat = NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE;

    /* disablePitchPadding: row pitch is exactly width * bytes per pixel. */
    ap.disablePitchPadding = true;
    CHECK(NvBufSurfaceAllocate(&s, 1, &ap) == 0);
    if (s == SENTINEL)
        return;
    CHECK(s->surfaceList[0].planeParams.pitch[0] == 30 * 4);
    CHECK(s->surfaceList[0].pitch == 30 * 4);
    CHECK(NvBufSurfaceDestroy(s) == 0);

    /* Interlaced: every plane records the scan format. */
    ap.disablePitchPadding = false;
    ap.params = sys_params(NVBUF_COLOR_FORMAT_YUV420, 64, 32);
    ap.displayscanformat = NVBUF_DISPLAYSCANFORMAT_INTERLACED;
    s = NULL;
    CHECK(NvBufSurfaceAllocate(&s, 2, &ap) == 0);
    if (!s)
        return;
    for (uint32_t i = 0; i < 2; i++) {
        const NvBufSurfaceParams *sp = &s->surfaceList[i];
        CHECK(sp->paramex != NULL);
        if (!sp->paramex)
            continue;
        for (uint32_t p = 0; p < sp->planeParams.num_planes; p++)
            CHECK(sp->paramex->planeParamsex.scanformat[p] == NVBUF_DISPLAYSCANFORMAT_INTERLACED);
    }
    NvBufSurfaceMapParams mp;
    CHECK(NvBufSurfaceGetMapParams(s, 1, &mp) == 0);
    CHECK(mp.scanformat == NVBUF_DISPLAYSCANFORMAT_INTERLACED);
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

/* ---- MemSet: -1 selects all, otherwise exactly one buffer/plane -------- */

static int plane_is(const NvBufSurface *s, uint32_t i, uint32_t p, uint8_t v)
{
    const NvBufSurfaceParams *sp = &s->surfaceList[i];
    const uint8_t *base = (const uint8_t *)sp->mappedAddr.addr[p];
    if (!base)
        return 0;
    for (uint32_t y = 0; y < sp->planeParams.height[p]; y++)
        for (uint32_t x = 0; x < sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p]; x++)
            if (base[(size_t)y * sp->planeParams.pitch[p] + x] != v)
                return 0;
    return 1;
}

static void test_memset_scope(void)
{
    NvBufSurface *s = create_sys(NVBUF_COLOR_FORMAT_NV12, 48, 20, 2);
    if (!s)
        return;
    CHECK(NvBufSurfaceMemSet(s, -1, -1, 0xa5) == 0);
    CHECK(NvBufSurfaceMemSet(s, 1, 1, 0x3c) == 0);
    /* MemSet does not leave the caller with mappings it did not make. */
    CHECK(s->surfaceList[1].mappedAddr.addr[1] == NULL);
    CHECK(NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ) == 0);
    CHECK(plane_is(s, 0, 0, 0xa5));
    CHECK(plane_is(s, 0, 1, 0xa5));
    CHECK(plane_is(s, 1, 0, 0xa5));
    CHECK(plane_is(s, 1, 1, 0x3c));
    CHECK(NvBufSurfaceUnMap(s, -1, -1) == 0);

    CHECK(NvBufSurfaceMemSet(NULL, 0, 0, 1) == -1);
    CHECK(NvBufSurfaceMemSet(s, 2, 0, 1) == -1);
    CHECK(NvBufSurfaceMemSet(s, -2, 0, 1) == -1);
    CHECK(NvBufSurfaceMemSet(s, 0, 2, 1) == -1);
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

/* ---- Copy: same batch and buffer shape; pitch may differ --------------- */

static void test_copy_contract(void)
{
    NvBufSurface *a = create_sys(NVBUF_COLOR_FORMAT_GRAY8, 30, 6, 1);
    NvBufSurface *two = create_sys(NVBUF_COLOR_FORMAT_GRAY8, 30, 6, 2);
    NvBufSurface *fmt = create_sys(NVBUF_COLOR_FORMAT_RGBA, 30, 6, 1);
    NvBufSurface *dim = create_sys(NVBUF_COLOR_FORMAT_GRAY8, 30, 7, 1);
    NvBufSurfaceAllocateParams ap;
    memset(&ap, 0, sizeof(ap));
    ap.params = sys_params(NVBUF_COLOR_FORMAT_GRAY8, 30, 6);
    ap.disablePitchPadding = true;
    NvBufSurface *tight = NULL;
    CHECK(NvBufSurfaceAllocate(&tight, 1, &ap) == 0);
    if (!a || !two || !fmt || !dim || !tight)
        return;

    CHECK(NvBufSurfaceCopy(NULL, a) == -1);
    CHECK(NvBufSurfaceCopy(a, NULL) == -1);
    CHECK(NvBufSurfaceCopy(a, two) == -1);
    CHECK(NvBufSurfaceCopy(a, fmt) == -1);
    CHECK(NvBufSurfaceCopy(a, dim) == -1);

    /* Different row pitches: pixels are copied row by row. */
    CHECK(a->surfaceList[0].planeParams.pitch[0] != tight->surfaceList[0].planeParams.pitch[0]);
    CHECK(NvBufSurfaceMap(a, 0, 0, NVBUF_MAP_READ_WRITE) == 0);
    uint8_t *src = (uint8_t *)a->surfaceList[0].mappedAddr.addr[0];
    for (uint32_t y = 0; y < 6; y++)
        for (uint32_t x = 0; x < 30; x++)
            src[y * a->surfaceList[0].planeParams.pitch[0] + x] = (uint8_t)(y * 30 + x);
    CHECK(NvBufSurfaceSyncForDevice(a, 0, 0) == 0);
    CHECK(NvBufSurfaceCopy(a, tight) == 0);
    /* The caller's own mapping survives the copy. */
    CHECK(a->surfaceList[0].mappedAddr.addr[0] == src);
    CHECK(NvBufSurfaceUnMap(a, 0, 0) == 0);
    CHECK(NvBufSurfaceMap(tight, 0, 0, NVBUF_MAP_READ) == 0);
    const uint8_t *dst = (const uint8_t *)tight->surfaceList[0].mappedAddr.addr[0];
    int same = 1;
    for (uint32_t y = 0; y < 6; y++)
        for (uint32_t x = 0; x < 30; x++)
            same &= dst[y * 30 + x] == (uint8_t)(y * 30 + x);
    CHECK(same);
    CHECK(NvBufSurfaceUnMap(tight, 0, 0) == 0);

    /* A destination whose plane lies outside its storage cannot be written;
     * the copy fails and leaves the source unmapped. */
    uint32_t saved = tight->surfaceList[0].planeParams.offset[0];
    tight->surfaceList[0].planeParams.offset[0] = tight->surfaceList[0].dataSize + 1;
    CHECK(NvBufSurfaceCopy(a, tight) == -1);
    CHECK(a->surfaceList[0].mappedAddr.addr[0] == NULL);
    tight->surfaceList[0].planeParams.offset[0] = saved;
    /* The same holds for a source that cannot be mapped for reading. */
    saved = a->surfaceList[0].planeParams.offset[0];
    a->surfaceList[0].planeParams.offset[0] = a->surfaceList[0].dataSize + 1;
    CHECK(NvBufSurfaceCopy(a, tight) == -1);
    CHECK(tight->surfaceList[0].mappedAddr.addr[0] == NULL);
    a->surfaceList[0].planeParams.offset[0] = saved;

    NvBufSurfaceDestroy(a);
    NvBufSurfaceDestroy(two);
    NvBufSurfaceDestroy(fmt);
    NvBufSurfaceDestroy(dim);
    NvBufSurfaceDestroy(tight);
}

/* ---- NvBufSurface2Raw / Raw2NvBufSurface ------------------------------- */

static void test_raw_planes(void)
{
    NvBufSurface *s = create_sys(NVBUF_COLOR_FORMAT_NV12, 8, 4, 2);
    if (!s)
        return;
    unsigned char raw[16 * 4];
    unsigned char in[8 * 4];
    for (unsigned i = 0; i < sizeof(in); i++)
        in[i] = (unsigned char)(i + 1);

    /* Raw2 writes in_width columns per row from a tightly packed raw plane. */
    CHECK(Raw2NvBufSurface(in, 1, 0, 8, 4, s) == 0);
    CHECK(s->surfaceList[1].mappedAddr.addr[0] == NULL);

    /* 2Raw on an unmapped plane: it maps, copies, and unmaps again. */
    memset(raw, 0, sizeof(raw));
    CHECK(NvBufSurface2Raw(s, 1, 0, 8, 4, raw) == 0);
    CHECK(memcmp(raw, in, sizeof(in)) == 0);
    CHECK(s->surfaceList[1].mappedAddr.addr[0] == NULL);

    /* A wider raw stride: rows land at out_width, the tail stays untouched. */
    memset(raw, 0xff, sizeof(raw));
    CHECK(NvBufSurface2Raw(s, 1, 0, 16, 4, raw) == 0);
    CHECK(memcmp(raw + 16, in + 8, 8) == 0);
    CHECK(raw[8] == 0xff && raw[16 + 15] == 0xff);

    /* A narrower raw width copies only the first columns. */
    memset(raw, 0, sizeof(raw));
    CHECK(NvBufSurface2Raw(s, 1, 0, 3, 2, raw) == 0);
    CHECK(raw[0] == 1 && raw[2] == 3 && raw[3] == 9 && raw[5] == 11 && raw[6] == 0);

    /* Raw2 with a narrower width only updates those columns. */
    unsigned char ones[2] = {0xaa, 0xbb};
    CHECK(Raw2NvBufSurface(ones, 1, 0, 2, 1, s) == 0);
    CHECK(NvBufSurface2Raw(s, 1, 0, 8, 1, raw) == 0);
    CHECK(raw[0] == 0xaa && raw[1] == 0xbb && raw[2] == 3);

    /* Plane 1 of NV12 has 2 bytes per pixel: width counts pixels. */
    unsigned char uv_in[4 * 2 * 2];
    for (unsigned i = 0; i < sizeof(uv_in); i++)
        uv_in[i] = (unsigned char)(0x40 + i);
    CHECK(Raw2NvBufSurface(uv_in, 0, 1, 4, 2, s) == 0);
    memset(raw, 0, sizeof(raw));
    CHECK(NvBufSurface2Raw(s, 0, 1, 4, 2, raw) == 0);
    CHECK(memcmp(raw, uv_in, sizeof(uv_in)) == 0);

    CHECK(NvBufSurface2Raw(NULL, 0, 0, 8, 4, raw) == -1);
    CHECK(NvBufSurface2Raw(s, 0, 0, 8, 4, NULL) == -1);
    CHECK(NvBufSurface2Raw(s, 2, 0, 8, 4, raw) == -1);
    CHECK(NvBufSurface2Raw(s, 0, 2, 8, 4, raw) == -1);
    CHECK(Raw2NvBufSurface(in, 0, 0, 8, 4, NULL) == -1);
    CHECK(Raw2NvBufSurface(NULL, 0, 0, 8, 4, s) == -1);
    CHECK(Raw2NvBufSurface(in, 2, 0, 8, 4, s) == -1);
    CHECK(Raw2NvBufSurface(in, 0, 2, 8, 4, s) == -1);
    /* A plane descriptor outside the buffer cannot be mapped for writing. */
    uint32_t saved = s->surfaceList[0].planeParams.offset[1];
    s->surfaceList[0].planeParams.offset[1] = s->surfaceList[0].dataSize + 1;
    CHECK(Raw2NvBufSurface(uv_in, 0, 1, 4, 2, s) == -1);
    CHECK(NvBufSurface2Raw(s, 0, 1, 4, 2, raw) == -1);
    s->surfaceList[0].planeParams.offset[1] = saved;
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

/* ---- NvBufSurfaceImport / GetMapParams / FromFd ------------------------ */

static int make_file(size_t size)
{
    char path[] = "/tmp/nvbuf-host-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return -1;
    unlink(path);
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* NV12 64x32, pitch 64, UV plane directly after Y. */
static NvBufSurfaceMapParams nv12_import(int fd)
{
    NvBufSurfaceMapParams m;
    memset(&m, 0, sizeof(m));
    m.num_planes = 2;
    m.fd = (uint64_t)fd;
    m.memType = NVBUF_MEM_SYSTEM;
    m.layout = NVBUF_LAYOUT_PITCH;
    m.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    m.scanformat = NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE;
    m.planes[0].width = 64;
    m.planes[0].height = 32;
    m.planes[0].pitch = 64;
    m.planes[1].width = 32;
    m.planes[1].height = 16;
    m.planes[1].pitch = 64;
    m.planes[1].offset = 64 * 32;
    return m;
}

static void expect_import_fails(const NvBufSurfaceMapParams *m)
{
    int before = fd_count();
    NvBufSurface *s = SENTINEL;
    CHECK(NvBufSurfaceImport(&s, m) == -1);
    CHECK(s == NULL || s == SENTINEL);
    CHECK(fd_count() == before); /* no descriptor kept on failure */
}

static void test_import_validation(void)
{
    const size_t size = 64 * 32 + 64 * 16;
    int fd = make_file(size);
    CHECK(fd >= 0);
    if (fd < 0)
        return;
    NvBufSurfaceMapParams m = nv12_import(fd);
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceImport(NULL, &m) == -1);
    CHECK(NvBufSurfaceImport(&s, NULL) == -1);

    NvBufSurfaceMapParams bad = m;
    bad.memType = NVBUF_MEM_CUDA_PINNED;
    expect_import_fails(&bad);
    bad = m;
    bad.num_planes = 0;
    expect_import_fails(&bad);
    bad = m;
    bad.num_planes = NVBUF_MAX_PLANES + 1;
    expect_import_fails(&bad);
    bad = m;
    bad.num_planes = 1; /* NV12 has two planes */
    expect_import_fails(&bad);
    bad = m;
    bad.layout = NVBUF_LAYOUT_BLOCK_LINEAR;
    expect_import_fails(&bad);
    bad = m;
    bad.planes[0].width = 0;
    expect_import_fails(&bad);
    bad = m;
    bad.colorFormat = NVBUF_COLOR_FORMAT_INVALID;
    expect_import_fails(&bad);
    bad = m;
    bad.fd = (uint64_t)INT32_MAX + 1;
    expect_import_fails(&bad);
    bad = m;
    bad.planes[1].width = 64; /* chroma must be half width */
    expect_import_fails(&bad);
    bad = m;
    bad.planes[0].pitch = 63; /* pitch below one row */
    expect_import_fails(&bad);
    bad = m;
    bad.planes[0].psize = 64 * 31; /* psize below pitch * height */
    expect_import_fails(&bad);
    bad = m;
    bad.totalSize = (uint32_t)size - 1; /* planes extend past totalSize */
    expect_import_fails(&bad);
    bad = m;
    bad.scanformat = (NvBufSurfaceDisplayScanFormat)9;
    expect_import_fails(&bad);
    bad = m;
    bad.planes[1].offset = UINT32_MAX - 16; /* extent beyond 32 bits */
    expect_import_fails(&bad);

    /* The descriptor must cover the described planes. */
    int small = make_file(size - 1);
    bad = nv12_import(small);
    expect_import_fails(&bad);
    close(small);

    /* A descriptor that is not open cannot be imported. */
    int closed = make_file(size);
    close(closed);
    bad = nv12_import(closed);
    expect_import_fails(&bad);

    /* Imported memory is mapped read-write; a read-only descriptor fails. */
    char path[] = "/tmp/nvbuf-ro-XXXXXX";
    int rw = mkstemp(path);
    CHECK(rw >= 0 && ftruncate(rw, (off_t)size) == 0);
    int ro = open(path, O_RDONLY | O_CLOEXEC);
    unlink(path);
    close(rw);
    bad = nv12_import(ro);
    expect_import_fails(&bad);
    close(ro);

    /* A plain file is not device memory: device imports need a DMABUF. */
    bad = m;
    bad.memType = NVBUF_MEM_CUDA_DEVICE;
    expect_import_fails(&bad);
    bad.memType = NVBUF_MEM_DEFAULT;
    expect_import_fails(&bad);

    /* The surface owns a duplicate descriptor; with none left, import fails. */
    struct rlimit lim;
    CHECK(getrlimit(RLIMIT_NOFILE, &lim) == 0);
    struct rlimit tight = lim;
    tight.rlim_cur = (rlim_t)fd + 1;
    int fillers[64];
    int nfill = 0;
    if (setrlimit(RLIMIT_NOFILE, &tight) == 0) {
        /* Occupy every free slot below the limit. */
        while (nfill < 64) {
            int f = dup(fd);
            if (f < 0)
                break;
            fillers[nfill++] = f;
        }
        s = SENTINEL;
        CHECK(NvBufSurfaceImport(&s, &m) == -1);
        for (int i = 0; i < nfill; i++)
            close(fillers[i]);
        CHECK(setrlimit(RLIMIT_NOFILE, &lim) == 0);
    }

    /* psize 0 means pitch * height; totalSize 0 means the planes' extent. */
    CHECK(NvBufSurfaceImport(&s, &m) == 0);
    if (s) {
        NvBufSurfaceMapParams out;
        CHECK(NvBufSurfaceGetMapParams(s, 0, &out) == 0);
        CHECK(out.totalSize == size);
        CHECK(out.planes[0].psize == 64 * 32);
        CHECK(out.planes[1].psize == 64 * 16);
        CHECK(out.memType == NVBUF_MEM_SYSTEM);
        CHECK(s->isImportedBuf);
        CHECK(NvBufSurfaceDestroy(s) == 0);
    }
    close(fd);
}

static void test_import_sync_fromfd(void)
{
    const size_t size = 64 * 32 + 64 * 16;
    int fd = make_file(size);
    int other = make_file(size);
    CHECK(fd >= 0 && other >= 0);
    if (fd < 0 || other < 0)
        return;
    /* A created host surface has no descriptor and never matches. */
    NvBufSurface *host = create_sys(NVBUF_COLOR_FORMAT_NV12, 64, 32, 1);
    NvBufSurfaceMapParams m = nv12_import(fd);
    NvBufSurface *a = NULL, *b = NULL;
    CHECK(NvBufSurfaceImport(&a, &m) == 0);
    CHECK(NvBufSurfaceImport(&b, &m) == 0);
    if (!a || !b)
        return;
    int afd = (int)a->surfaceList[0].bufferDesc;
    int bfd = (int)b->surfaceList[0].bufferDesc;
    CHECK(afd != bfd);

    /* An owned descriptor resolves to its own surface even when another
     * imported surface wraps the same object. */
    void *found = NULL;
    CHECK(NvBufSurfaceFromFd(afd, &found) == 0 && found == a);
    CHECK(NvBufSurfaceFromFd(bfd, &found) == 0 && found == b);
    /* Any descriptor of the same object resolves to a wrapping surface. */
    int dup_fd = dup(afd);
    CHECK(NvBufSurfaceFromFd(dup_fd, &found) == 0 && (found == a || found == b));
    close(dup_fd);
    found = (void *)1;
    CHECK(NvBufSurfaceFromFd(other, &found) == -1);
    CHECK(found == NULL);
    CHECK(NvBufSurfaceFromFd(-1, &found) == -1);
    CHECK(NvBufSurfaceFromFd(fd, NULL) == -1);
    int closed = dup(other);
    close(closed);
    CHECK(NvBufSurfaceFromFd(closed, &found) == -1);

    /* Imported host memory follows the map/sync protocol and writes through
     * to the shared object. */
    CHECK(NvBufSurfaceMap(a, 0, -1, NVBUF_MAP_READ_WRITE) == 0);
    CHECK(NvBufSurfaceSyncForCpu(a, 0, -1) == 0);
    ((uint8_t *)a->surfaceList[0].mappedAddr.addr[1])[0] = 0x6b;
    CHECK(NvBufSurfaceSyncForDevice(a, -1, -1) == 0);
    uint8_t byte = 0;
    CHECK(pread(fd, &byte, 1, 64 * 32) == 1 && byte == 0x6b);
    CHECK(NvBufSurfaceMap(b, 0, 1, NVBUF_MAP_READ) == 0);
    CHECK(((uint8_t *)b->surfaceList[0].mappedAddr.addr[1])[0] == 0x6b);

    /* Destroy releases mappings still held and the owned descriptor. */
    CHECK(NvBufSurfaceDestroy(a) == 0);
    CHECK(fcntl(afd, F_GETFD) == -1);
    CHECK(NvBufSurfaceDestroy(b) == 0);
    CHECK(fcntl(bfd, F_GETFD) == -1);
    CHECK(NvBufSurfaceFromFd(fd, &found) == -1);
    NvBufSurfaceDestroy(host);
    close(fd);
    close(other);
}

/* ---- internal sharing reference --------------------------------------- */

static void test_internal_reference(void)
{
    uint32_t live = nvbuf_surface_live_count();
    NvBufSurface *s = create_sys(NVBUF_COLOR_FORMAT_RGBA, 16, 16, 1);
    if (!s)
        return;
    CHECK(nvbuf_surface_live_count() == live + 1);
    CHECK(nvbuf_surface_unique_internal(s));
    CHECK(nvbuf_surface_ref_internal(NULL) == -1);
    NvBufSurface copy = *s; /* a copied prefix is not a surface */
    CHECK(nvbuf_surface_ref_internal(&copy) == -1);
    CHECK(!nvbuf_surface_unique_internal(&copy));
    CHECK(NvBufSurfaceDestroy(&copy) == -1);

    CHECK(nvbuf_surface_ref_internal(s) == 0);
    CHECK(!nvbuf_surface_unique_internal(s));
    /* The first Destroy drops one reference; the storage stays usable. */
    CHECK(NvBufSurfaceDestroy(s) == 0);
    CHECK(nvbuf_surface_live_count() == live + 1);
    CHECK(nvbuf_surface_unique_internal(s));
    CHECK(NvBufSurfaceMemSet(s, 0, 0, 0x42) == 0);
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0);
    CHECK(((uint8_t *)s->surfaceList[0].mappedAddr.addr[0])[0] == 0x42);
    CHECK(NvBufSurfaceDestroy(s) == 0);
    CHECK(nvbuf_surface_live_count() == live);
}

/* ---- remaining argument contracts ------------------------------------- */

static void test_argument_contracts(void)
{
    NvBufSurface *s = create_sys(NVBUF_COLOR_FORMAT_NV12, 32, 32, 1);
    if (!s)
        return;
    CHECK(NvBufSurfaceGetDeviceInfo(NULL) == -1);
    NvBufSurfaceGPUL2SyncParams l2;
    memset(&l2, 0, sizeof(l2));
    CHECK(NvBufSurfaceSyncGpuL2CacheForDevice(s, 0, NULL) == -1);
    CHECK(NvBufSurfaceSyncGpuL2CacheForDevice(s, 1, &l2) == -1);
    CHECK(NvBufSurfaceSyncGpuL2CacheForDevice(NULL, 0, &l2) == -1);
    CHECK(NvBufSurfaceSyncGpuL2CacheForDevice(s, -1, &l2) == 0);
    CHECK(NvBufSurfaceUnMapEglImage(s, 1) == -1);
    CHECK(NvBufSurfaceUnMapEglImage(s, -1) == -1); /* nothing was mapped */
    /* CUDA buffers exist only for device memory types. */
    CHECK(NvBufSurfaceMapCudaBuffer(s, 0) == -1);
    CHECK(s->surfaceList[0].mappedAddr.cudaPtr == NULL);
    CHECK(NvBufSurfaceMapCudaBuffer(s, 1) == -1);
    CHECK(NvBufSurfaceUnMapCudaBuffer(s, 1) == -1);
    /* A second WRITE map of a READ-mapped plane shares the mapping. */
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0);
    void *y = s->surfaceList[0].mappedAddr.addr[0];
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_WRITE) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == y);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL);
    CHECK(NvBufSurfaceUnMap(s, -1, -1) == -1); /* nothing left to unmap */
    CHECK(NvBufSurfaceDestroy(s) == 0);
}

int main(void)
{
    test_format_layouts();
    test_rejected_geometry();
    test_device_types_without_gpu_contract();
    test_contiguous_batch();
    test_allocate_extended();
    test_memset_scope();
    test_copy_contract();
    test_raw_planes();
    test_import_validation();
    test_import_sync_fromfd();
    test_internal_reference();
    test_argument_contracts();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("surface host contract: OK\n");
    return 0;
}
