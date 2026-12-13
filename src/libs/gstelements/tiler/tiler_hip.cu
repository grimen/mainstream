/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP tile compositor: clears the output surface and nearest-neighbour
 * scales every placed slot of a CUDA_DEVICE batch into it with one kernel
 * launch per 32 placements, on the calling thread's per-thread stream.
 * The sampling is the host blit's (tiler_blit.c), so both paths produce the
 * same pixels. An optional download copies the frame to host memory with
 * one 2D copy per plane.
 */
#include "tiler_hip.h"

#include <hip/hip_runtime.h>
#include <stdint.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_VA
#ifdef __cplusplus
extern "C" {
#endif
#include "nvbufsurface_priv.h"
#ifdef __cplusplus
}
#endif
#endif

#define TILER_TILES_PER_LAUNCH 32

static guint64 g_h2d;
static guint64 g_d2d;
static guint64 g_launches;
static guint64 g_d2h;

extern "C" guint64 gst_nv_tiler_hip_h2d_count(void)
{
    return __atomic_load_n(&g_h2d, __ATOMIC_RELAXED);
}

extern "C" guint64 gst_nv_tiler_hip_d2d_count(void)
{
    return __atomic_load_n(&g_d2d, __ATOMIC_RELAXED);
}

extern "C" guint64 gst_nv_tiler_hip_launch_count(void)
{
    return __atomic_load_n(&g_launches, __ATOMIC_RELAXED);
}

extern "C" guint64 gst_nv_tiler_hip_d2h_count(void)
{
    return __atomic_load_n(&g_d2h, __ATOMIC_RELAXED);
}

extern "C" gboolean gst_nv_tiler_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

typedef struct {
    const uint8_t *s0; /* Y or RGBA */
    const uint8_t *s1; /* interleaved UV (NV12) */
    int spitch0;
    int spitch1;
    int sw;
    int sh;
    int ox;
    int oy;
    int tw;
    int th;
} TilerTile;

/* Passed by value: 32 tiles stay well inside the kernel argument limit. */
typedef struct {
    TilerTile tile[TILER_TILES_PER_LAUNCH];
    uint8_t *d0;
    uint8_t *d1;
    int dpitch0;
    int dpitch1;
    int nv12;
    int words; /* every RGBA pointer and pitch is 4-byte aligned */
} TilerLaunch;

__device__ static inline int tiler_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* One thread per output pixel of tile blockIdx.z. For NV12 the thread also
 * writes chroma sample (x, y) of the tile's half-resolution UV rectangle. */
__global__ void tiler_compose_kernel(TilerLaunch L)
{
    const TilerTile &t = L.tile[blockIdx.z];
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= t.tw || y >= t.th)
        return;
    int sx = tiler_clampi(x * t.sw / t.tw, 0, t.sw - 1);
    int sy = tiler_clampi(y * t.sh / t.th, 0, t.sh - 1);
    if (!L.nv12) {
        const uint8_t *s = t.s0 + (size_t)sy * t.spitch0 + (size_t)sx * 4;
        uint8_t *d = L.d0 + (size_t)(t.oy + y) * L.dpitch0 + (size_t)(t.ox + x) * 4;
        if (L.words) {
            *(uint32_t *)d = *(const uint32_t *)s;
        }
        else {
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = s[3];
        }
        return;
    }
    L.d0[(size_t)(t.oy + y) * L.dpitch0 + (t.ox + x)] = t.s0[(size_t)sy * t.spitch0 + sx];
    if (x < t.tw / 2 && y < t.th / 2) {
        int cx = tiler_clampi((x * 2) * t.sw / t.tw, 0, t.sw - 1) & ~1;
        int cy = tiler_clampi((y * 2) * t.sh / t.th, 0, t.sh - 1) / 2;
        const uint8_t *s = t.s1 + (size_t)cy * t.spitch1 + cx;
        uint8_t *d = L.d1 + (size_t)(t.oy / 2 + y) * L.dpitch1 + ((t.ox & ~1) + x * 2);
        d[0] = s[0];
        d[1] = s[1];
    }
}

static int nv12_family(NvBufSurfaceColorFormat f)
{
    return f == NVBUF_COLOR_FORMAT_NV12 || f == NVBUF_COLOR_FORMAT_NV12_ER ||
           f == NVBUF_COLOR_FORMAT_NV12_709 || f == NVBUF_COLOR_FORMAT_NV12_709_ER;
}

/* Device addresses of slot idx. The CUDA mapping of a linear slot is kept,
 * as before: the batch surface belongs upstream and may be shared by tee
 * branches, so this element does not change its mapping state. */
static gboolean hip_acquire_planes(NvBufSurface *surf, guint idx, void **p0, void **p1)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    *p0 = NULL;
    *p1 = NULL;
    sp = &surf->surfaceList[idx];
#ifdef MAINSTREAM_HAVE_VA
    {
        NvBufBatch *b = nvbuf_batch_from_pub(surf);
        if (b && idx < b->nitem && b->items[idx].va) {
            NvVaSurface *va = b->items[idx].va;
            if (nv_va_surface_hip_acquire(va, p0, 0) != NV_VA_OK || !*p0)
                return FALSE;
            if (sp->planeParams.num_planes > 1 &&
                (nv_va_surface_hip_acquire(va, p1, 1) != NV_VA_OK || !*p1))
                return FALSE;
            return TRUE;
        }
    }
#endif
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(surf, (int)idx) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return FALSE;
    *p0 = base + sp->planeParams.offset[0];
    if (sp->planeParams.num_planes > 1)
        *p1 = base + sp->planeParams.offset[1];
    return TRUE;
}

static int spans_overlap(int a0, int alen, int b0, int blen)
{
    return a0 < b0 + blen && b0 < a0 + alen;
}

/* Whether tile a and tile b write any of the same output bytes: the luma (or
 * RGBA) rectangle, and for NV12 the chroma rectangle the kernel writes. */
static int tiles_overlap(const TilerTile *a, const TilerTile *b, int nv12)
{
    if (spans_overlap(a->ox, a->tw, b->ox, b->tw) && spans_overlap(a->oy, a->th, b->oy, b->th))
        return 1;
    return nv12 && spans_overlap(a->ox & ~1, (a->tw / 2) * 2, b->ox & ~1, (b->tw / 2) * 2) &&
           spans_overlap(a->oy / 2, a->th / 2, b->oy / 2, b->th / 2);
}

/* Whether a tile at (ox, oy, tw, th) writes bytes a tile already in L does. */
static int overlaps_launch(const TilerLaunch *L, guint count, int ox, int oy, int tw, int th)
{
    TilerTile t;
    t.ox = ox;
    t.oy = oy;
    t.tw = tw;
    t.th = th;
    for (guint k = 0; k < count; k++)
        if (tiles_overlap(&L->tile[k], &t, L->nv12))
            return 1;
    return 0;
}

static gboolean launch(TilerLaunch *L, guint count, int max_w, int max_h, hipStream_t st)
{
    if (!count)
        return TRUE;
    dim3 block(32, 8);
    dim3 grid((unsigned)((max_w + 31) / 32), (unsigned)((max_h + 7) / 8), count);
    hipLaunchKernelGGL(tiler_compose_kernel, grid, block, 0, st, *L);
    if (hipGetLastError() != hipSuccess)
        return FALSE;
    __atomic_add_fetch(&g_launches, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_d2d, count, __ATOMIC_RELAXED);
    return TRUE;
}

static gboolean download_frame(const NvBufSurfaceParams *ds, const uint8_t *d0, const uint8_t *d1,
                               GstVideoFrame *frame, hipStream_t st)
{
    guint n = ds->planeParams.num_planes;
    const uint8_t *planes[2] = {d0, d1};
    if (n > 2 || n > GST_VIDEO_FRAME_N_PLANES(frame))
        return FALSE;
    if (GST_VIDEO_FRAME_WIDTH(frame) != (gint)ds->width ||
        GST_VIDEO_FRAME_HEIGHT(frame) != (gint)ds->height)
        return FALSE;
    for (guint p = 0; p < n; p++) {
        guint8 *dst = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(frame, p);
        gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(frame, p);
        size_t bytes = (size_t)ds->planeParams.width[p] * ds->planeParams.bytesPerPix[p];
        size_t rows = ds->planeParams.height[p];
        size_t frame_rows = (size_t)GST_VIDEO_FRAME_COMP_HEIGHT(frame, p == 0 ? 0 : 1);
        if (!dst || stride <= 0 || !planes[p])
            return FALSE;
        if (bytes > (size_t)stride)
            bytes = (size_t)stride;
        if (rows > frame_rows)
            rows = frame_rows;
        if (hipMemcpy2DAsync(dst, (size_t)stride, planes[p], ds->planeParams.pitch[p], bytes, rows,
                             hipMemcpyDeviceToHost, st) != hipSuccess)
            return FALSE;
    }
    return TRUE;
}

extern "C" gboolean gst_nv_tiler_hip_compose(NvBufSurface *src, const GstNvTilerPlacement *tiles,
                                             guint n, NvBufSurface *dst, GstVideoFrame *download)
{
    NvBufSurfaceParams *ds;
    TilerLaunch L;
    guint count = 0;
    int max_w = 0, max_h = 0;
    gboolean ok = FALSE;
    uint8_t *base;
    hipStream_t st = hipStreamPerThread;
    if (!src || !dst || (n && !tiles) || src->memType != NVBUF_MEM_CUDA_DEVICE ||
        dst->memType != NVBUF_MEM_CUDA_DEVICE || !src->surfaceList || !dst->surfaceList ||
        dst->batchSize < 1)
        return FALSE;
    ds = &dst->surfaceList[0];
    base = (uint8_t *)ds->dataPtr;
    if (!base)
        return FALSE;
    memset(&L, 0, sizeof(L));
    L.nv12 = nv12_family(ds->colorFormat);
    if (!L.nv12 && ds->colorFormat != NVBUF_COLOR_FORMAT_RGBA)
        return FALSE;
    if ((L.nv12 && ds->planeParams.num_planes < 2) || ds->planeParams.pitch[0] > INT32_MAX ||
        ds->planeParams.pitch[1] > INT32_MAX)
        return FALSE;
    L.d0 = base + ds->planeParams.offset[0];
    L.d1 = L.nv12 ? base + ds->planeParams.offset[1] : NULL;
    L.dpitch0 = (int)ds->planeParams.pitch[0];
    L.dpitch1 = (int)ds->planeParams.pitch[1];
    L.words = ((uintptr_t)L.d0 % 4) == 0 && L.dpitch0 % 4 == 0;

    /* Clear any earlier error so a failure below is attributed to this call. */
    (void)hipGetLastError();
    if (hipMemsetAsync(L.d0, 0, (size_t)ds->planeParams.pitch[0] * ds->planeParams.height[0], st) !=
        hipSuccess)
        goto done;
    if (L.nv12 &&
        hipMemsetAsync(L.d1, 128, (size_t)ds->planeParams.pitch[1] * ds->planeParams.height[1],
                       st) != hipSuccess)
        goto done;

    for (guint i = 0; i < n; i++) {
        const GstNvTilerPlacement *pl = &tiles[i];
        NvBufSurfaceParams *ss;
        TilerTile *t;
        void *s0 = NULL, *s1 = NULL;
        gint ox = pl->ox, oy = pl->oy, tw = pl->tw, th = pl->th;
        if (pl->slot >= src->batchSize)
            goto done;
        ss = &src->surfaceList[pl->slot];
        if (nv12_family(ss->colorFormat) != L.nv12 ||
            (!L.nv12 && ss->colorFormat != NVBUF_COLOR_FORMAT_RGBA) || !ss->width || !ss->height ||
            ss->planeParams.pitch[0] > INT32_MAX || ss->planeParams.pitch[1] > INT32_MAX)
            goto done;
        if (ox < 0)
            ox = 0;
        if (oy < 0)
            oy = 0;
        if (ox + tw > (gint)ds->width)
            tw = (gint)ds->width - ox;
        if (oy + th > (gint)ds->height)
            th = (gint)ds->height - oy;
        if (tw <= 0 || th <= 0)
            goto done;
        if (!hip_acquire_planes(src, pl->slot, &s0, &s1) || (L.nv12 && !s1))
            goto done;
        /* A full launch goes out before the next tile. So does a launch
         * holding a tile that covers some of the same pixels: blocks of one
         * launch run in no set order, and separate launches on the stream
         * let the later tile win, as in the host blit. Grid layouts never
         * overlap and keep one launch per 32 tiles. */
        if (count == TILER_TILES_PER_LAUNCH || overlaps_launch(&L, count, ox, oy, tw, th)) {
            /* The launch takes the descriptors by value: the next chunk can
             * be filled in at once, on the same stream. */
            if (!launch(&L, count, max_w, max_h, st))
                goto done;
            count = 0;
            max_w = 0;
            max_h = 0;
            L.words = ((uintptr_t)L.d0 % 4) == 0 && L.dpitch0 % 4 == 0;
        }
        if (!L.nv12 && (((uintptr_t)s0 % 4) != 0 || ss->planeParams.pitch[0] % 4 != 0))
            L.words = 0;
        t = &L.tile[count++];
        t->s0 = (const uint8_t *)s0;
        t->s1 = (const uint8_t *)s1;
        t->spitch0 = (int)ss->planeParams.pitch[0];
        t->spitch1 = (int)ss->planeParams.pitch[1];
        t->sw = (int)ss->width;
        t->sh = (int)ss->height;
        t->ox = ox;
        t->oy = oy;
        t->tw = tw;
        t->th = th;
        if (tw > max_w)
            max_w = tw;
        if (th > max_h)
            max_h = th;
    }
    if (!launch(&L, count, max_w, max_h, st))
        goto done;
    if (download) {
        if (!download_frame(ds, L.d0, L.d1, download, st))
            goto done;
        __atomic_add_fetch(&g_d2h, 1, __ATOMIC_RELAXED);
    }
    ok = TRUE;
done:
    /* Even a failed enqueue can leave earlier work in flight on the stream. */
    if (hipStreamSynchronize(st) != hipSuccess)
        ok = FALSE;
    return ok;
}
