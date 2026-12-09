/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvbufsurftransform — clean-room NvBufSurfTransform (frozen header).
 * Scale/convert uses the contract path: system memory stays on the host for
 * Compute_Default, and Compute_GPU dispatches HIP with no host fallback.
 * VIC and NORMALIZE remain unsupported.
 *
 * Sync objects: the host and HIP paths finish before *Async returns, so their
 * sync objects come back already complete. SyncObjFromFile wraps a pollable
 * fence FD (Linux sync_file / dma-fence, as exported by DMABUF/VA drivers,
 * where "signalled" means poll() reports POLLIN) in place of a Jetson
 * sync-point FD.
 */
#include "nvbufsurftransform.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NVBST_CONTRACT_IMPL
#include "transform_hip.h"
#include "composite_pixel.h"
#include "../surface/nvbufsurface_priv.h"

#ifndef MAINSTREAM_HAVE_HIP
int nvbst_hip_available(void)
{
    return 0;
}
int nvbst_hip_run(const NvbstHipJob *job)
{
    (void)job;
    return -1;
}
int nvbst_hip_run_from_host(const NvbstHipJob *job, size_t src0_bytes, size_t src1_bytes,
                            size_t dst0_bytes, size_t dst1_bytes)
{
    (void)job;
    (void)src0_bytes;
    (void)src1_bytes;
    (void)dst0_bytes;
    (void)dst1_bytes;
    return -1;
}
int nvbst_hip_run_blend(const NvbstHipBlendJob *job)
{
    (void)job;
    return -1;
}
int nvbst_hip_run_blend_from_host(const NvbstHipBlendJob *job, size_t s00, size_t s01, size_t s10,
                                  size_t s11, size_t a0, size_t a1, size_t d0, size_t d1)
{
    (void)job;
    (void)s00;
    (void)s01;
    (void)s10;
    (void)s11;
    (void)a0;
    (void)a1;
    (void)d0;
    (void)d1;
    return -1;
}
#endif

struct NvBufSurfTransformSyncObj {
    /* -1: work already complete (host/HIP async). >= 0: private dup of a fence FD. */
    int fence_fd;
};

static NvBufSurfTransform_Error syncobj_new_complete(NvBufSurfTransformSyncObj_t *out)
{
    struct NvBufSurfTransformSyncObj *o = calloc(1, sizeof(*o));
    if (!o)
        return NvBufSurfTransformError_Execution_Error;
    o->fence_fd = -1;
    *out = o;
    return NvBufSurfTransformError_Success;
}

/* Apache nvinfer configures conversions executed in the calling thread.
 * Selecting a configuration pointer makes reset constant-time and keeps
 * independent threads' transform parameters separate. A session set on one
 * thread does not apply to another: set it on the thread that transforms, as
 * every in-tree caller does. */
static const NvBufSurfTransformConfigParams default_session = {
    .compute_mode = NvBufSurfTransformCompute_Default, .gpu_id = 0, .cuda_stream = NULL};
static _Thread_local NvBufSurfTransformConfigParams thread_session;
/* Only this one-pointer cache requires a static TLS slot (not the whole
 * configuration). It avoids a resolver call on every hot getter/reset. */
#if defined(__GNUC__) && defined(__ELF__)
#define SESSION_POINTER_TLS __attribute__((tls_model("initial-exec")))
#else
#define SESSION_POINTER_TLS
#endif
static _Thread_local const NvBufSurfTransformConfigParams *current_session SESSION_POINTER_TLS =
    &default_session;

static NvBufSurfTransformConfigParams session_get(void)
{
    return *current_session;
}

static void session_set(const NvBufSurfTransformConfigParams *params)
{
    thread_session = *params;
    current_session = &thread_session;
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static int fmt_code(NvBufSurfaceColorFormat f)
{
    switch (f) {
        case NVBUF_COLOR_FORMAT_RGBA:
            return NVBST_FMT_RGBA;
        case NVBUF_COLOR_FORMAT_BGRA:
            return NVBST_FMT_BGRA;
        case NVBUF_COLOR_FORMAT_RGBx:
            return NVBST_FMT_RGBX;
        case NVBUF_COLOR_FORMAT_BGRx:
            return NVBST_FMT_BGRX;
        case NVBUF_COLOR_FORMAT_RGB:
            return NVBST_FMT_RGB;
        case NVBUF_COLOR_FORMAT_BGR:
            return NVBST_FMT_BGR;
        case NVBUF_COLOR_FORMAT_GRAY8:
            return NVBST_FMT_GRAY8;
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return NVBST_FMT_NV12;
        default:
            return NVBST_FMT_UNKNOWN;
    }
}

static void map_flip(int ox, int oy, int dw, int dh, int flip, int *mx, int *my)
{
    switch (flip) {
        case NvBufSurfTransform_Rotate90:
            *mx = oy;
            *my = dw - 1 - ox;
            return;
        case NvBufSurfTransform_Rotate180:
            *mx = dw - 1 - ox;
            *my = dh - 1 - oy;
            return;
        case NvBufSurfTransform_Rotate270:
            *mx = dh - 1 - oy;
            *my = ox;
            return;
        case NvBufSurfTransform_FlipX:
            *mx = ox;
            *my = dh - 1 - oy;
            return;
        case NvBufSurfTransform_FlipY:
            *mx = dw - 1 - ox;
            *my = oy;
            return;
        case NvBufSurfTransform_Transpose:
            *mx = oy;
            *my = ox;
            return;
        case NvBufSurfTransform_InvTranspose:
            *mx = dh - 1 - oy;
            *my = dw - 1 - ox;
            return;
        default:
            *mx = ox;
            *my = oy;
            return;
    }
}

static void sample_rgba(const NvBufSurfaceParams *sp, int x, int y, uint8_t *r, uint8_t *g,
                        uint8_t *b, uint8_t *a)
{
    int w = (int)sp->width;
    int h = (int)sp->height;
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    int fmt = fmt_code(sp->colorFormat);
    const uint8_t *s0 = (const uint8_t *)sp->mappedAddr.addr[0];
    const uint8_t *s1 = (const uint8_t *)sp->mappedAddr.addr[1];
    int pitch0 = (int)sp->planeParams.pitch[0];
    int pitch1 = (int)sp->planeParams.pitch[1];
    *a = 255;
    if (fmt == NVBST_FMT_NV12) {
        int Y = s0[y * pitch0 + x];
        int uvx = x & ~1;
        int uvy = y / 2;
        int U = s1[uvy * pitch1 + uvx];
        int V = s1[uvy * pitch1 + uvx + 1];
        int c = Y - 16;
        int d = U - 128;
        int e = V - 128;
        *r = clampu8((298 * c + 409 * e + 128) >> 8);
        *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
        *b = clampu8((298 * c + 516 * d + 128) >> 8);
        return;
    }
    if (fmt == NVBST_FMT_GRAY8) {
        uint8_t Y = s0[y * pitch0 + x];
        *r = *g = *b = Y;
        return;
    }
    int bpp = (fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR) ? 3 : 4;
    const uint8_t *px = s0 + y * pitch0 + x * bpp;
    if (fmt == NVBST_FMT_RGBA || fmt == NVBST_FMT_RGBX) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        if (fmt == NVBST_FMT_RGBA)
            *a = px[3];
    }
    else if (fmt == NVBST_FMT_BGRA || fmt == NVBST_FMT_BGRX) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
        if (fmt == NVBST_FMT_BGRA)
            *a = px[3];
    }
    else if (fmt == NVBST_FMT_RGB) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
    }
    else if (fmt == NVBST_FMT_BGR) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
    }
    else {
        *r = *g = *b = 0;
    }
}

static void store_rgba(NvBufSurfaceParams *sp, int x, int y, uint8_t r, uint8_t g, uint8_t b,
                       uint8_t a)
{
    int w = (int)sp->width;
    int h = (int)sp->height;
    if (x < 0 || y < 0 || x >= w || y >= h)
        return;
    int fmt = fmt_code(sp->colorFormat);
    uint8_t *d0 = (uint8_t *)sp->mappedAddr.addr[0];
    uint8_t *d1 = (uint8_t *)sp->mappedAddr.addr[1];
    int pitch0 = (int)sp->planeParams.pitch[0];
    int pitch1 = (int)sp->planeParams.pitch[1];
    if (fmt == NVBST_FMT_NV12) {
        int Yv = clampu8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        int Uv = clampu8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
        int Vv = clampu8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        d0[y * pitch0 + x] = (uint8_t)Yv;
        if (((x | y) & 1) == 0) {
            d1[(y / 2) * pitch1 + x] = (uint8_t)Uv;
            d1[(y / 2) * pitch1 + x + 1] = (uint8_t)Vv;
        }
        return;
    }
    if (fmt == NVBST_FMT_GRAY8) {
        d0[y * pitch0 + x] = r;
        return;
    }
    int bpp = (fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR) ? 3 : 4;
    uint8_t *px = d0 + y * pitch0 + x * bpp;
    if (fmt == NVBST_FMT_RGBA || fmt == NVBST_FMT_RGBX) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        if (bpp == 4)
            px[3] = (fmt == NVBST_FMT_RGBA) ? a : 255;
    }
    else if (fmt == NVBST_FMT_BGRA || fmt == NVBST_FMT_BGRX) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
        if (bpp == 4)
            px[3] = (fmt == NVBST_FMT_BGRA) ? a : 255;
    }
    else if (fmt == NVBST_FMT_RGB) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
    }
    else if (fmt == NVBST_FMT_BGR) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
    }
}

static NvBufSurfTransformRect full_rect(uint32_t w, uint32_t h)
{
    NvBufSurfTransformRect r;
    memset(&r, 0, sizeof(r));
    r.width = w;
    r.height = h;
    return r;
}

static int is_nearest(NvBufSurfTransform_Inter f)
{
    return f == NvBufSurfTransformInter_Nearest || f == NvBufSurfTransformInter_Default;
}

static void transform_one_host(const NvBufSurfaceParams *src, NvBufSurfaceParams *dst,
                               NvBufSurfTransformRect sr, NvBufSurfTransformRect dr, int filter,
                               int flip)
{
    int nearest = is_nearest((NvBufSurfTransform_Inter)filter);
    int same = src->colorFormat == dst->colorFormat && sr.left == 0 && sr.top == 0 &&
               dr.left == 0 && dr.top == 0 && sr.width == src->width && sr.height == src->height &&
               dr.width == dst->width && dr.height == dst->height && sr.width == dr.width &&
               sr.height == dr.height && flip == NvBufSurfTransform_None;
    if (same) {
        uint32_t n = src->planeParams.num_planes;
        for (uint32_t p = 0; p < n; p++) {
            const uint8_t *s = (const uint8_t *)src->mappedAddr.addr[p];
            uint8_t *d = (uint8_t *)dst->mappedAddr.addr[p];
            uint32_t rows = src->planeParams.height[p];
            uint32_t bytes = src->planeParams.width[p] * src->planeParams.bytesPerPix[p];
            if (src->planeParams.pitch[p] == dst->planeParams.pitch[p] &&
                bytes == src->planeParams.pitch[p]) {
                memcpy(d, s, (size_t)src->planeParams.psize[p]);
            }
            else {
                for (uint32_t y = 0; y < rows; y++)
                    memcpy(d + y * dst->planeParams.pitch[p], s + y * src->planeParams.pitch[p],
                           bytes);
            }
        }
        return;
    }
    for (int oy = 0; oy < (int)dr.height; oy++) {
        for (int ox = 0; ox < (int)dr.width; ox++) {
            int mx, my;
            map_flip(ox, oy, (int)dr.width, (int)dr.height, flip, &mx, &my);
            uint8_t r, g, b, a;
            if (nearest) {
                int sx = (int)sr.left + (mx * (int)sr.width) / (dr.width ? (int)dr.width : 1);
                int sy = (int)sr.top + (my * (int)sr.height) / (dr.height ? (int)dr.height : 1);
                sample_rgba(src, sx, sy, &r, &g, &b, &a);
            }
            else {
                float fx = (float)sr.left +
                           ((float)mx + 0.5f) * (float)sr.width / (float)(dr.width ? dr.width : 1) -
                           0.5f;
                float fy =
                    (float)sr.top +
                    ((float)my + 0.5f) * (float)sr.height / (float)(dr.height ? dr.height : 1) -
                    0.5f;
                int x0 = (int)fx;
                int y0 = (int)fy;
                float tx = fx - (float)x0;
                float ty = fy - (float)y0;
                uint8_t r00, g00, b00, a00, r10, g10, b10, a10, r01, g01, b01, a01, r11, g11, b11,
                    a11;
                sample_rgba(src, x0, y0, &r00, &g00, &b00, &a00);
                sample_rgba(src, x0 + 1, y0, &r10, &g10, &b10, &a10);
                sample_rgba(src, x0, y0 + 1, &r01, &g01, &b01, &a01);
                sample_rgba(src, x0 + 1, y0 + 1, &r11, &g11, &b11, &a11);
                r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 +
                                  (1 - tx) * ty * r01 + tx * ty * r11));
                g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 +
                                  (1 - tx) * ty * g01 + tx * ty * g11));
                b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 +
                                  (1 - tx) * ty * b01 + tx * ty * b11));
                a = 255;
            }
            store_rgba(dst, (int)dr.left + ox, (int)dr.top + oy, r, g, b, a);
        }
    }
}

#ifdef MAINSTREAM_HAVE_HIP
#ifdef MAINSTREAM_HAVE_VA
static int hip_ptrs_from_va(NvBufSurface *surf, uint32_t idx, void **p0, void **p1)
{
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b || idx >= b->nitem || !b->items[idx].va)
        return -1;
    if (nv_va_surface_hip_acquire(b->items[idx].va, p0, 0) != NV_VA_OK)
        return -1;
    *p1 = NULL;
    if (surf->surfaceList[idx].planeParams.num_planes > 1)
        (void)nv_va_surface_hip_acquire(b->items[idx].va, p1, 1);
    return 0;
}
#endif

static int transform_one_hip(NvBufSurface *srcs, NvBufSurface *dsts, uint32_t idx,
                             NvBufSurfTransformRect sr, NvBufSurfTransformRect dr, int filter,
                             int flip, const NvBufSurfTransformConfigParams *ses)
{
    NvBufSurfaceParams *src = &srcs->surfaceList[idx];
    NvBufSurfaceParams *dst = &dsts->surfaceList[idx];
    NvbstHipJob job;
    memset(&job, 0, sizeof(job));
    job.src_w = (int)src->width;
    job.src_h = (int)src->height;
    job.dst_w = (int)dst->width;
    job.dst_h = (int)dst->height;
    job.src_fmt = fmt_code(src->colorFormat);
    job.dst_fmt = fmt_code(dst->colorFormat);
    job.src_pitch0 = (int)src->planeParams.pitch[0];
    job.src_pitch1 = (int)src->planeParams.pitch[1];
    job.dst_pitch0 = (int)dst->planeParams.pitch[0];
    job.dst_pitch1 = (int)dst->planeParams.pitch[1];
    job.src_left = (int)sr.left;
    job.src_top = (int)sr.top;
    job.src_crop_w = (int)sr.width;
    job.src_crop_h = (int)sr.height;
    job.dst_left = (int)dr.left;
    job.dst_top = (int)dr.top;
    job.dst_crop_w = (int)dr.width;
    job.dst_crop_h = (int)dr.height;
    job.nearest = is_nearest((NvBufSurfTransform_Inter)filter);
    job.flip = flip;
    job.gpu_id = ses->gpu_id;
    job.stream = ses->cuda_stream;

    job.src0 = (const uint8_t *)src->mappedAddr.addr[0];
    job.src1 = (const uint8_t *)src->mappedAddr.addr[1];
    job.dst0 = (uint8_t *)dst->mappedAddr.addr[0];
    job.dst1 = (uint8_t *)dst->mappedAddr.addr[1];

#ifdef MAINSTREAM_HAVE_VA
    void *vs0 = NULL, *vs1 = NULL, *vd0 = NULL, *vd1 = NULL;
    int src_va = hip_ptrs_from_va(srcs, idx, &vs0, &vs1) == 0 && vs0;
    int dst_va = hip_ptrs_from_va(dsts, idx, &vd0, &vd1) == 0 && vd0;
    if (src_va && dst_va) {
        job.src0 = (const uint8_t *)vs0;
        job.src1 = (const uint8_t *)vs1;
        job.dst0 = (uint8_t *)vd0;
        job.dst1 = (uint8_t *)vd1;
        NvBufSurfaceSyncForDevice(srcs, (int)idx, -1);
        if (nvbst_hip_run(&job) != 0)
            return -1;
        NvBufSurfaceSyncForCpu(dsts, (int)idx, -1);
        return 0;
    }
#endif
    size_t ss0 = src->planeParams.psize[0];
    size_t ss1 = src->planeParams.num_planes > 1 ? src->planeParams.psize[1] : 0;
    size_t ds0z = dst->planeParams.psize[0];
    size_t ds1z = dst->planeParams.num_planes > 1 ? dst->planeParams.psize[1] : 0;
    return nvbst_hip_run_from_host(&job, ss0, ss1, ds0z, ds1z);
}
#endif /* MAINSTREAM_HAVE_HIP */

static int contract_fmt(NvBufSurfaceColorFormat f)
{
    switch (f) {
        case NVBUF_COLOR_FORMAT_RGBA:
            return NVBST_FMT_RGBA;
        case NVBUF_COLOR_FORMAT_BGRA:
            return NVBST_FMT_BGRA;
        case NVBUF_COLOR_FORMAT_ARGB:
            return NVBST_FMT_ARGB;
        case NVBUF_COLOR_FORMAT_ABGR:
            return NVBST_FMT_ABGR;
        case NVBUF_COLOR_FORMAT_RGBx:
            return NVBST_FMT_RGBX;
        case NVBUF_COLOR_FORMAT_BGRx:
            return NVBST_FMT_BGRX;
        case NVBUF_COLOR_FORMAT_RGB:
            return NVBST_FMT_RGB;
        case NVBUF_COLOR_FORMAT_BGR:
            return NVBST_FMT_BGR;
        case NVBUF_COLOR_FORMAT_GRAY8:
            return NVBST_FMT_GRAY8;
        case NVBUF_COLOR_FORMAT_NV12:
            return NVBST_FMT_NV12;
        case NVBUF_COLOR_FORMAT_NV12_ER:
            return NVBST_FMT_NV12_ER;
        case NVBUF_COLOR_FORMAT_NV12_709:
            return NVBST_FMT_NV12_709;
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return NVBST_FMT_NV12_709_ER;
        case NVBUF_COLOR_FORMAT_YUV420:
            return NVBST_FMT_YUV420;
        case NVBUF_COLOR_FORMAT_YUV420_ER:
            return NVBST_FMT_YUV420_ER;
        default:
            return NVBST_FMT_UNKNOWN;
    }
}

static int rect_in_bounds(const NvBufSurfTransformRect *r, uint32_t w, uint32_t h)
{
    if (!r || r->width == 0 || r->height == 0)
        return 0;
    if ((uint64_t)r->left + r->width > w || (uint64_t)r->top + r->height > h)
        return 0;
    return 1;
}

static int rect_is_odd(const NvBufSurfTransformRect *r)
{
    return ((r->left | r->top | r->width | r->height) & 1u) != 0;
}

static int pitch_ok(uint32_t pitch)
{
    return pitch > 0 && pitch <= (uint32_t)INT_MAX;
}

static int planes_ok(const NvBufSurfaceParams *sp, int fmt)
{
    uint32_t n, i, bpp0;
    uint64_t prior_end = 0;
    if (!sp || !sp->dataPtr || sp->width == 0 || sp->height == 0 || sp->width > (uint32_t)INT_MAX ||
        sp->height > (uint32_t)INT_MAX || sp->layout != NVBUF_LAYOUT_PITCH || sp->dataSize == 0)
        return 0;
    if (nvbst_is_nv12(fmt))
        n = 2;
    else if (nvbst_is_yuv420(fmt))
        n = 3;
    else
        n = 1;
    bpp0 = (fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR)  ? 3u
           : (fmt == NVBST_FMT_GRAY8 || nvbst_is_yuv(fmt)) ? 1u
                                                           : 4u;
    if (sp->planeParams.num_planes != n || sp->pitch != sp->planeParams.pitch[0])
        return 0;
    for (i = 0; i < n; i++) {
        uint32_t width = i == 0 ? sp->width : sp->width / 2 + sp->width % 2;
        uint32_t height = i == 0 ? sp->height : sp->height / 2 + sp->height % 2;
        uint32_t bpp = i == 0 ? bpp0 : nvbst_is_nv12(fmt) ? 2u : 1u;
        uint64_t needed = (uint64_t)sp->planeParams.pitch[i] * height;
        uint64_t end = (uint64_t)sp->planeParams.offset[i] + sp->planeParams.psize[i];
        if (sp->planeParams.width[i] != width || sp->planeParams.height[i] != height ||
            sp->planeParams.bytesPerPix[i] != bpp || !pitch_ok(sp->planeParams.pitch[i]) ||
            (uint64_t)sp->planeParams.pitch[i] < (uint64_t)width * bpp ||
            sp->planeParams.psize[i] < needed || sp->planeParams.offset[i] < prior_end ||
            end > sp->dataSize)
            return 0;
        prior_end = end;
    }
    return 1;
}

static int mem_class(const NvBufSurface *s)
{
    if (!s)
        return -1;
    if (s->memType == NVBUF_MEM_SYSTEM)
        return 0;
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return 1;
    return -1;
}

static int same_gpu(const NvBufSurface *s, int32_t gpu)
{
    return s->gpuId <= (uint32_t)INT_MAX && (int32_t)s->gpuId == gpu;
}

static void bind_span(const NvBufSurfaceParams *sp, const uint8_t **p0, const uint8_t **p1,
                      const uint8_t **p2)
{
    const uint8_t *base = (const uint8_t *)sp->dataPtr;
    *p0 = base + sp->planeParams.offset[0];
    *p1 = sp->planeParams.num_planes > 1 ? base + sp->planeParams.offset[1] : NULL;
    *p2 = sp->planeParams.num_planes > 2 ? base + sp->planeParams.offset[2] : NULL;
}

static int bind_one(NvBufSurface *surf, uint32_t i, int device, const uint8_t **p0,
                    const uint8_t **p1, const uint8_t **p2)
{
#ifdef MAINSTREAM_HAVE_VA
    if (device && surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        NvBufBatch *b = nvbuf_batch_from_pub(surf);
        NvBufSurfaceParams *sp = &surf->surfaceList[i];
        void *v0 = NULL, *v1 = NULL, *v2 = NULL;
        if (b && i < b->nitem && b->items[i].va) {
            if (nv_va_surface_hip_acquire(b->items[i].va, &v0, 0) != NV_VA_OK || !v0)
                return -1;
            if (sp->planeParams.num_planes > 1 &&
                (nv_va_surface_hip_acquire(b->items[i].va, &v1, 1) != NV_VA_OK || !v1))
                return -1;
            if (sp->planeParams.num_planes > 2 &&
                (nv_va_surface_hip_acquire(b->items[i].va, &v2, 2) != NV_VA_OK || !v2))
                return -1;
            *p0 = (const uint8_t *)v0;
            *p1 = (const uint8_t *)v1;
            *p2 = (const uint8_t *)v2;
            return 0;
        }
    }
#else
    (void)device;
#endif
    bind_span(&surf->surfaceList[i], p0, p1, p2);
    return *p0 ? 0 : -1;
}

static void fill_job_geom(NvbstHipJob *job, const NvBufSurfaceParams *src,
                          const NvBufSurfaceParams *dst, NvBufSurfTransformRect sr,
                          NvBufSurfTransformRect dr, int filter, int flip, int gpu, void *stream)
{
    memset(job, 0, sizeof(*job));
    job->src_w = (int)src->width;
    job->src_h = (int)src->height;
    job->dst_w = (int)dst->width;
    job->dst_h = (int)dst->height;
    job->src_fmt = contract_fmt(src->colorFormat);
    job->dst_fmt = contract_fmt(dst->colorFormat);
    job->src_pitch0 = (int)src->planeParams.pitch[0];
    job->src_pitch1 = (int)src->planeParams.pitch[1];
    job->src_pitch2 = (int)src->planeParams.pitch[2];
    job->dst_pitch0 = (int)dst->planeParams.pitch[0];
    job->dst_pitch1 = (int)dst->planeParams.pitch[1];
    job->dst_pitch2 = (int)dst->planeParams.pitch[2];
    job->src_left = (int)sr.left;
    job->src_top = (int)sr.top;
    job->src_crop_w = (int)sr.width;
    job->src_crop_h = (int)sr.height;
    job->dst_left = (int)dr.left;
    job->dst_top = (int)dr.top;
    job->dst_crop_w = (int)dr.width;
    job->dst_crop_h = (int)dr.height;
    job->filter = filter;
    job->flip = flip;
    job->gpu_id = gpu;
    job->stream = stream;
}

static int run_contract(NvbstHipJob *job, NvBufSurface *src, NvBufSurface *dst, uint32_t i,
                        int device)
{
    if (!device) {
        nvbst_contract_host(job);
        return 0;
    }
#ifdef MAINSTREAM_HAVE_HIP
    if (src->memType == NVBUF_MEM_SYSTEM) {
        size_t sb[3] = {0, 0, 0};
        size_t db[3] = {0, 0, 0};
        uint32_t p;
        for (p = 0; p < 3; p++) {
            if (p < src->surfaceList[i].planeParams.num_planes)
                sb[p] = src->surfaceList[i].planeParams.psize[p];
            if (p < dst->surfaceList[i].planeParams.num_planes)
                db[p] = dst->surfaceList[i].planeParams.psize[p];
        }
        return nvbst_hip_run_contract_from_host(job, sb, db);
    }
    if (NvBufSurfaceSyncForDevice(src, (int)i, -1) != 0 ||
        NvBufSurfaceSyncForDevice(dst, (int)i, -1) != 0)
        return -1;
    if (nvbst_hip_run_contract(job) != 0)
        return -1;
    return NvBufSurfaceSyncForCpu(dst, (int)i, -1) == 0 ? 0 : -1;
#else
    (void)job;
    (void)src;
    (void)dst;
    (void)i;
    return -1;
#endif
}

static NvBufSurfTransform_Error fill_rects(NvBufSurface *src, NvBufSurface *dst, uint32_t i,
                                           const NvBufSurfTransformParams *tp,
                                           NvBufSurfTransformRect *sr, NvBufSurfTransformRect *dr)
{
    int allow_odd = (tp->transform_flag & NVBUFSURF_TRANSFORM_ALLOW_ODD_CROP) != 0;
    *sr = full_rect(src->surfaceList[i].width, src->surfaceList[i].height);
    *dr = full_rect(dst->surfaceList[i].width, dst->surfaceList[i].height);
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_CROP_SRC) {
        const NvBufSurfTransformRect *r = tp->src_rect ? &tp->src_rect[i] : NULL;
        if (!rect_in_bounds(r, src->surfaceList[i].width, src->surfaceList[i].height))
            return NvBufSurfTransformError_ROI_Error;
        if (!allow_odd && nvbst_is_yuv(contract_fmt(src->surfaceList[i].colorFormat)) &&
            rect_is_odd(r))
            return NvBufSurfTransformError_ROI_Error;
        *sr = *r;
    }
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_CROP_DST) {
        const NvBufSurfTransformRect *r = tp->dst_rect ? &tp->dst_rect[i] : NULL;
        if (!rect_in_bounds(r, dst->surfaceList[i].width, dst->surfaceList[i].height))
            return NvBufSurfTransformError_ROI_Error;
        if (!allow_odd && nvbst_is_yuv(contract_fmt(dst->surfaceList[i].colorFormat)) &&
            rect_is_odd(r))
            return NvBufSurfTransformError_ROI_Error;
        *dr = *r;
    }
    return NvBufSurfTransformError_Success;
}

static NvBufSurfTransform_Error transform_impl(NvBufSurface *src, NvBufSurface *dst,
                                               NvBufSurfTransformParams *tp)
{
    const uint32_t allowed = NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_CROP_DST |
                             NVBUFSURF_TRANSFORM_FILTER | NVBUFSURF_TRANSFORM_FLIP |
                             NVBUFSURF_TRANSFORM_NORMALIZE | NVBUFSURF_TRANSFORM_ALLOW_ODD_CROP;
    NvBufSurfTransformConfigParams ses;
    uint32_t n, i;
    int filter = NvBufSurfTransformInter_Default;
    int flip = NvBufSurfTransform_None;
    int device = 0;
    int klass;

    if (!src || !dst || !tp || !src->surfaceList || !dst->surfaceList)
        return NvBufSurfTransformError_Invalid_Params;
    if (src->batchSize == 0 || dst->batchSize == 0)
        return NvBufSurfTransformError_Invalid_Params;

    ses = session_get();
    if (ses.compute_mode == NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Unsupported;
    if (tp->transform_flag & ~allowed)
        return NvBufSurfTransformError_Invalid_Params;
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_NORMALIZE)
        return NvBufSurfTransformError_Unsupported;
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_FILTER) {
        filter = (int)tp->transform_filter;
        if (filter < (int)NvBufSurfTransformInter_Nearest ||
            filter > (int)NvBufSurfTransformInter_Default)
            return NvBufSurfTransformError_Invalid_Params;
    }
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_FLIP) {
        flip = (int)tp->transform_flip;
        if (flip < (int)NvBufSurfTransform_None || flip > (int)NvBufSurfTransform_InvTranspose)
            return NvBufSurfTransformError_Invalid_Params;
    }
    if (src->numFilled > src->batchSize || src->numFilled > dst->batchSize)
        return NvBufSurfTransformError_Invalid_Params;
    n = src->numFilled;
    if (n == 0) {
        dst->numFilled = 0;
        return NvBufSurfTransformError_Success;
    }

    if (ses.compute_mode == NvBufSurfTransformCompute_GPU) {
#ifdef MAINSTREAM_HAVE_HIP
        if (!nvbst_hip_device_valid(ses.gpu_id))
            return NvBufSurfTransformError_Execution_Error;
        device = 1;
#else
        return NvBufSurfTransformError_Execution_Error;
#endif
    }

    klass = mem_class(src);
    if (klass < 0 || klass != mem_class(dst))
        return NvBufSurfTransformError_Invalid_Params;
    if (klass == 1) {
        if (!same_gpu(src, ses.gpu_id) || !same_gpu(dst, ses.gpu_id))
            return NvBufSurfTransformError_Invalid_Params;
#ifdef MAINSTREAM_HAVE_HIP
        if (!nvbst_hip_device_valid(ses.gpu_id))
            return NvBufSurfTransformError_Execution_Error;
        device = 1;
#else
        return NvBufSurfTransformError_Execution_Error;
#endif
    }

    for (i = 0; i < n; i++) {
        int sf = contract_fmt(src->surfaceList[i].colorFormat);
        int df = contract_fmt(dst->surfaceList[i].colorFormat);
        NvBufSurfTransformRect sr, dr;
        NvBufSurfTransform_Error rect_err;
        if (sf == NVBST_FMT_UNKNOWN || df == NVBST_FMT_UNKNOWN)
            return NvBufSurfTransformError_Unsupported;
        if (!planes_ok(&src->surfaceList[i], sf) || !planes_ok(&dst->surfaceList[i], df))
            return NvBufSurfTransformError_Invalid_Params;
        rect_err = fill_rects(src, dst, i, tp, &sr, &dr);
        if (rect_err != NvBufSurfTransformError_Success)
            return rect_err;
    }

    for (i = 0; i < n; i++) {
        NvBufSurfTransformRect sr, dr;
        NvbstHipJob job;
        const uint8_t *s0, *s1, *s2, *d0, *d1, *d2;
        fill_rects(src, dst, i, tp, &sr, &dr);
        fill_job_geom(&job, &src->surfaceList[i], &dst->surfaceList[i], sr, dr, filter, flip,
                      ses.gpu_id, ses.cuda_stream);
        if (bind_one(src, i, device, &s0, &s1, &s2) != 0 ||
            bind_one(dst, i, device, &d0, &d1, &d2) != 0)
            return NvBufSurfTransformError_Execution_Error;
        job.src0 = s0;
        job.src1 = s1;
        job.src2 = s2;
        job.dst0 = (uint8_t *)d0;
        job.dst1 = (uint8_t *)d1;
        job.dst2 = (uint8_t *)d2;
        if (run_contract(&job, src, dst, i, device) != 0)
            return NvBufSurfTransformError_Execution_Error;
    }
    dst->numFilled = n;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error
NvBufSurfTransformSetSessionParams(NvBufSurfTransformConfigParams *config_params)
{
    if (!config_params)
        return NvBufSurfTransformError_Invalid_Params;
    if (config_params->compute_mode != NvBufSurfTransformCompute_Default &&
        config_params->compute_mode != NvBufSurfTransformCompute_GPU &&
        config_params->compute_mode != NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Invalid_Params;
    session_set(config_params);
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error
NvBufSurfTransformGetSessionParams(NvBufSurfTransformConfigParams *config_params)
{
    if (!config_params)
        return NvBufSurfTransformError_Invalid_Params;
    *config_params = *current_session;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error NvBufSurfTransformSetDefaultSession(void)
{
    current_session = &default_session;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error NvBufSurfTransform(NvBufSurface *src, NvBufSurface *dst,
                                            NvBufSurfTransformParams *transform_params)
{
    return transform_impl(src, dst, transform_params);
}

NvBufSurfTransform_Error NvBufSurfTransformAsync(NvBufSurface *src, NvBufSurface *dst,
                                                 NvBufSurfTransformParams *transform_params,
                                                 NvBufSurfTransformSyncObj_t *sync_obj)
{
    NvBufSurfTransform_Error e = transform_impl(src, dst, transform_params);
    if (e != NvBufSurfTransformError_Success)
        return e;
    if (!sync_obj)
        return e;
    return syncobj_new_complete(sync_obj);
}

NvBufSurfTransform_Error
NvBufSurfTransformCompositeAsync(NvBufSurface *src, NvBufSurface *dst,
                                 NvBufSurfTransformCompositeParams *composite_params,
                                 NvBufSurfTransformSyncObj_t *sync_obj)
{
    NvBufSurfTransform_Error e = NvBufSurfTransformComposite(src, dst, composite_params);
    if (e != NvBufSurfTransformError_Success)
        return e;
    if (!sync_obj)
        return e;
    return syncobj_new_complete(sync_obj);
}

static uint8_t color_u8(double v)
{
    if (v <= 0.0)
        return 0;
    if (v >= 1.0)
        return 255;
    return (uint8_t)(v * 255.0 + 0.5);
}

static uint8_t sample_alpha_host(const NvBufSurfaceParams *sp, int x, int y)
{
    uint8_t r, g, b, a;
    if (fmt_code(sp->colorFormat) == NVBST_FMT_GRAY8) {
        int w = (int)sp->width;
        int h = (int)sp->height;
        const uint8_t *s0 = (const uint8_t *)sp->mappedAddr.addr[0];
        x = clampi(x, 0, w - 1);
        y = clampi(y, 0, h - 1);
        return s0[y * (int)sp->planeParams.pitch[0] + x];
    }
    sample_rgba(sp, x, y, &r, &g, &b, &a);
    return a;
}

static void sample_blend_host(const NvBufSurfaceParams *sp, int x, int y, int dw, int dh,
                              int nearest, int alpha_only, uint8_t out[4])
{
    if (nearest) {
        int sx = (int)((int64_t)x * sp->width / dw);
        int sy = (int)((int64_t)y * sp->height / dh);
        if (alpha_only) {
            out[0] = sample_alpha_host(sp, sx, sy);
        }
        else {
            sample_rgba(sp, sx, sy, &out[0], &out[1], &out[2], &out[3]);
        }
        return;
    }
    float fx = ((float)x + 0.5f) * (float)sp->width / (float)dw - 0.5f;
    float fy = ((float)y + 0.5f) * (float)sp->height / (float)dh - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - x0, ty = fy - y0;
    uint8_t p[4][4] = {{0}};
    for (int k = 0; k < 4; ++k) {
        int sx = x0 + (k & 1), sy = y0 + (k >> 1);
        if (alpha_only)
            p[k][0] = sample_alpha_host(sp, sx, sy);
        else
            sample_rgba(sp, sx, sy, &p[k][0], &p[k][1], &p[k][2], &p[k][3]);
    }
    for (int c = 0; c < (alpha_only ? 1 : 4); ++c)
        out[c] = clampu8((int)((1 - tx) * (1 - ty) * p[0][c] + tx * (1 - ty) * p[1][c] +
                               (1 - tx) * ty * p[2][c] + tx * ty * p[3][c]));
}

static void blend_one_host(const NvBufSurfaceParams *s0, const NvBufSurfaceParams *s1,
                           const NvBufSurfaceParams *al, NvBufSurfaceParams *d, int has_bg,
                           uint8_t br, uint8_t bgc, uint8_t bb, uint8_t ba, int nearest)
{
    int w = (int)d->width;
    int h = (int)d->height;
    int y, x;
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint8_t r0, g0, b0, a0, r1, g1, b1, a1, a, ia;
            uint8_t p[4] = {0};
            sample_blend_host(s0, x, y, w, h, nearest, 0, p);
            r0 = p[0];
            g0 = p[1];
            b0 = p[2];
            a0 = p[3];
            if (has_bg) {
                r1 = br;
                g1 = bgc;
                b1 = bb;
                a1 = ba;
            }
            else {
                sample_blend_host(s1, x, y, w, h, nearest, 0, p);
                r1 = p[0];
                g1 = p[1];
                b1 = p[2];
                a1 = p[3];
            }
            sample_blend_host(al, x, y, w, h, nearest, 1, p);
            a = p[0];
            ia = (uint8_t)(255 - a);
            store_rgba(d, x, y, (uint8_t)(((unsigned)r0 * a + (unsigned)r1 * ia) / 255u),
                       (uint8_t)(((unsigned)g0 * a + (unsigned)g1 * ia) / 255u),
                       (uint8_t)(((unsigned)b0 * a + (unsigned)b1 * ia) / 255u),
                       (uint8_t)(((unsigned)a0 * a + (unsigned)a1 * ia) / 255u));
        }
    }
}

#ifdef MAINSTREAM_HAVE_HIP
static size_t plane_bytes(const NvBufSurfaceParams *sp, int plane)
{
    if (plane == 0)
        return sp->planeParams.psize[0];
    if (sp->planeParams.num_planes > 1)
        return sp->planeParams.psize[1];
    return 0;
}

static void fill_blend_job(NvbstHipBlendJob *job, const NvBufSurfaceParams *s0,
                           const NvBufSurfaceParams *s1, const NvBufSurfaceParams *al,
                           NvBufSurfaceParams *d, int has_bg, uint8_t br, uint8_t bgc, uint8_t bb,
                           uint8_t ba, int nearest, const NvBufSurfTransformConfigParams *ses)
{
    memset(job, 0, sizeof(*job));
    job->src0_0 = (const uint8_t *)s0->mappedAddr.addr[0];
    job->src0_1 = (const uint8_t *)s0->mappedAddr.addr[1];
    job->src0_pitch0 = (int)s0->planeParams.pitch[0];
    job->src0_pitch1 = (int)s0->planeParams.pitch[1];
    job->src0_w = (int)s0->width;
    job->src0_h = (int)s0->height;
    job->src0_fmt = fmt_code(s0->colorFormat);
    if (s1) {
        job->src1_0 = (const uint8_t *)s1->mappedAddr.addr[0];
        job->src1_1 = (const uint8_t *)s1->mappedAddr.addr[1];
        job->src1_pitch0 = (int)s1->planeParams.pitch[0];
        job->src1_pitch1 = (int)s1->planeParams.pitch[1];
        job->src1_w = (int)s1->width;
        job->src1_h = (int)s1->height;
        job->src1_fmt = fmt_code(s1->colorFormat);
    }
    job->alpha0 = (const uint8_t *)al->mappedAddr.addr[0];
    job->alpha1 = (const uint8_t *)al->mappedAddr.addr[1];
    job->alpha_pitch0 = (int)al->planeParams.pitch[0];
    job->alpha_pitch1 = (int)al->planeParams.pitch[1];
    job->alpha_w = (int)al->width;
    job->alpha_h = (int)al->height;
    job->alpha_fmt = fmt_code(al->colorFormat);
    job->dst0 = (uint8_t *)d->mappedAddr.addr[0];
    job->dst1 = (uint8_t *)d->mappedAddr.addr[1];
    job->dst_pitch0 = (int)d->planeParams.pitch[0];
    job->dst_pitch1 = (int)d->planeParams.pitch[1];
    job->dst_w = (int)d->width;
    job->dst_h = (int)d->height;
    job->dst_fmt = fmt_code(d->colorFormat);
    job->w = (int)d->width;
    job->h = (int)d->height;
    job->has_bg = has_bg;
    job->nearest = nearest;
    job->bg_r = br;
    job->bg_g = bgc;
    job->bg_b = bb;
    job->bg_a = ba;
    job->gpu_id = ses->gpu_id;
    job->stream = ses->cuda_stream;
}

static int blend_one_hip(NvBufSurface *src0, NvBufSurface *src1, NvBufSurface *alpha,
                         NvBufSurface *dst, uint32_t idx, int has_bg, uint8_t br, uint8_t bgc,
                         uint8_t bb, uint8_t ba, int nearest,
                         const NvBufSurfTransformConfigParams *ses)
{
    NvBufSurfaceParams *s0 = &src0->surfaceList[idx];
    NvBufSurfaceParams *s1 = src1 ? &src1->surfaceList[idx] : NULL;
    NvBufSurfaceParams *al = &alpha->surfaceList[idx];
    NvBufSurfaceParams *d = &dst->surfaceList[idx];
    NvbstHipBlendJob job;
    fill_blend_job(&job, s0, s1, al, d, has_bg, br, bgc, bb, ba, nearest, ses);
#ifdef MAINSTREAM_HAVE_VA
    {
        void *v00 = NULL, *v01 = NULL, *v10 = NULL, *v11 = NULL, *va0 = NULL, *va1 = NULL,
             *vd0 = NULL, *vd1 = NULL;
        int s0d = hip_ptrs_from_va(src0, idx, &v00, &v01) == 0 && v00 &&
                  (s0->planeParams.num_planes == 1 || v01);
        int ald = hip_ptrs_from_va(alpha, idx, &va0, &va1) == 0 && va0 &&
                  (al->planeParams.num_planes == 1 || va1);
        int dstd = hip_ptrs_from_va(dst, idx, &vd0, &vd1) == 0 && vd0 &&
                   (d->planeParams.num_planes == 1 || vd1);
        int s1d = has_bg ? 1
                         : (hip_ptrs_from_va(src1, idx, &v10, &v11) == 0 && v10 &&
                            (s1->planeParams.num_planes == 1 || v11));
        if (s0d && s1d && ald && dstd) {
            job.src0_0 = (const uint8_t *)v00;
            job.src0_1 = (const uint8_t *)v01;
            if (!has_bg) {
                job.src1_0 = (const uint8_t *)v10;
                job.src1_1 = (const uint8_t *)v11;
            }
            job.alpha0 = (const uint8_t *)va0;
            job.alpha1 = (const uint8_t *)va1;
            job.dst0 = (uint8_t *)vd0;
            job.dst1 = (uint8_t *)vd1;
            if (NvBufSurfaceSyncForDevice(src0, (int)idx, -1) != 0 ||
                (!has_bg && NvBufSurfaceSyncForDevice(src1, (int)idx, -1) != 0) ||
                NvBufSurfaceSyncForDevice(alpha, (int)idx, -1) != 0)
                return -1;
            if (nvbst_hip_run_blend(&job) != 0)
                return -1;
            return NvBufSurfaceSyncForCpu(dst, (int)idx, -1) == 0 ? 0 : -1;
        }
    }
#endif
    return nvbst_hip_run_blend_from_host(&job, plane_bytes(s0, 0), plane_bytes(s0, 1),
                                         s1 ? plane_bytes(s1, 0) : 0, s1 ? plane_bytes(s1, 1) : 0,
                                         plane_bytes(al, 0), plane_bytes(al, 1), plane_bytes(d, 0),
                                         plane_bytes(d, 1));
}
#endif /* MAINSTREAM_HAVE_HIP */

static void unmap_blend(NvBufSurface *src0, NvBufSurface *src1, NvBufSurface *alpha,
                        NvBufSurface *dst)
{
    NvBufSurfaceUnMap(src0, -1, -1);
    if (src1)
        NvBufSurfaceUnMap(src1, -1, -1);
    NvBufSurfaceUnMap(alpha, -1, -1);
    NvBufSurfaceUnMap(dst, -1, -1);
}

static NvBufSurfTransform_Error validate_blend_image(const NvBufSurfaceParams *sp)
{
    int fmt = fmt_code(sp->colorFormat);
    if (fmt == NVBST_FMT_UNKNOWN || sp->layout != NVBUF_LAYOUT_PITCH)
        return NvBufSurfTransformError_Unsupported;
    if (!sp->width || !sp->height || sp->width > INT_MAX / 4 || sp->height > INT_MAX / 4)
        return NvBufSurfTransformError_Invalid_Params;
    int planes = fmt == NVBST_FMT_NV12 ? 2 : 1;
    if (sp->planeParams.num_planes != (uint32_t)planes)
        return NvBufSurfTransformError_Invalid_Params;
    int bpp = fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR      ? 3
              : fmt == NVBST_FMT_GRAY8 || fmt == NVBST_FMT_NV12 ? 1
                                                                : 4;
    for (int p = 0; p < planes; ++p) {
        uint32_t rows = p ? (sp->height + 1) / 2 : sp->height;
        uint32_t cols = p ? ((sp->width + 1) / 2) * 2 : sp->width * bpp;
        uint32_t pitch = sp->planeParams.pitch[p];
        if (pitch < cols || pitch > INT_MAX || pitch > SIZE_MAX / rows ||
            sp->planeParams.psize[p] < (size_t)pitch * rows)
            return NvBufSurfTransformError_Invalid_Params;
    }
    return NvBufSurfTransformError_Success;
}

static int blend_is_device(const NvBufSurface *s)
{
    return s && s->memType != NVBUF_MEM_SYSTEM && s->memType != NVBUF_MEM_CUDA_PINNED;
}

static int blend_device_mismatch(const NvBufSurface *s, int gpu_id)
{
    return blend_is_device(s) && s->gpuId != (uint32_t)gpu_id;
}

NvBufSurfTransform_Error
NvBufSurfTransformCompositeBlend(NvBufSurface *src0, NvBufSurface *src1, NvBufSurface *alpha,
                                 NvBufSurface *dst,
                                 NvBufSurfTransformCompositeBlendParams *blend_params)
{
    NvBufSurfTransformConfigParams ses;
    uint32_t n, i;
    int has_bg, nearest, device;
#ifdef MAINSTREAM_HAVE_HIP
    int want_hip;
#endif
    if (!src0 || !alpha || !dst || !blend_params || !src0->surfaceList || !alpha->surfaceList ||
        !dst->surfaceList)
        return NvBufSurfTransformError_Invalid_Params;
    has_bg = (src1 == NULL && blend_params->color_bg != NULL);
    if (!src1 && !has_bg)
        return NvBufSurfTransformError_Invalid_Params;
    if (src1 && !src1->surfaceList)
        return NvBufSurfTransformError_Invalid_Params;
    if (blend_params->composite_blend_flag &
        ~(NVBUFSURF_TRANSFORM_BLEND | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER))
        return NvBufSurfTransformError_Unsupported;
    int filter = (blend_params->composite_blend_flag & NVBUFSURF_TRANSFORM_COMPOSITE_FILTER)
                     ? blend_params->composite_blend_filter
                     : NvBufSurfTransformInter_Default;
    if (filter < NvBufSurfTransformInter_Nearest || filter > NvBufSurfTransformInter_Default)
        return NvBufSurfTransformError_Invalid_Params;
    if (filter == NvBufSurfTransformInter_Algo1 || filter == NvBufSurfTransformInter_Algo2 ||
        filter == NvBufSurfTransformInter_Algo3)
        return NvBufSurfTransformError_Unsupported;
    /* Algo4 is documented as ignored by GPU compute; use the default filter. */
    if (filter == NvBufSurfTransformInter_Algo4)
        filter = NvBufSurfTransformInter_Default;
    nearest = is_nearest((NvBufSurfTransform_Inter)filter);

    ses = session_get();
    if (ses.compute_mode == NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Unsupported;
    if (ses.gpu_id < 0)
        return NvBufSurfTransformError_Invalid_Params;

    if (src0->numFilled > src0->batchSize)
        return NvBufSurfTransformError_Invalid_Params;
    n = src0->numFilled ? src0->numFilled : src0->batchSize;
    if (n == 0 || n > dst->batchSize || n > alpha->batchSize)
        return NvBufSurfTransformError_Invalid_Params;
    if (src1 && n > src1->batchSize)
        return NvBufSurfTransformError_Invalid_Params;
    if (blend_params->input_buf_count > 0 && blend_params->input_buf_count < n)
        n = blend_params->input_buf_count;
    if (n == 0)
        return NvBufSurfTransformError_Invalid_Params;

    device = blend_is_device(src0) || blend_is_device(src1) || blend_is_device(alpha) ||
             blend_is_device(dst);
    if (blend_device_mismatch(src0, ses.gpu_id) || blend_device_mismatch(src1, ses.gpu_id) ||
        blend_device_mismatch(alpha, ses.gpu_id) || blend_device_mismatch(dst, ses.gpu_id))
        return NvBufSurfTransformError_Invalid_Params;
    for (i = 0; i < n; ++i) {
        NvBufSurfTransform_Error e = validate_blend_image(&src0->surfaceList[i]);
        if (e == NvBufSurfTransformError_Success)
            e = validate_blend_image(&alpha->surfaceList[i]);
        if (e == NvBufSurfTransformError_Success)
            e = validate_blend_image(&dst->surfaceList[i]);
        if (e == NvBufSurfTransformError_Success && src1)
            e = validate_blend_image(&src1->surfaceList[i]);
        if (e != NvBufSurfTransformError_Success)
            return e;
    }

#ifdef MAINSTREAM_HAVE_HIP
    want_hip = (ses.compute_mode == NvBufSurfTransformCompute_GPU ||
                ses.compute_mode == NvBufSurfTransformCompute_Default) &&
               nvbst_hip_available();
#endif

    if (NvBufSurfaceMap(src0, -1, -1, NVBUF_MAP_READ) != 0)
        return NvBufSurfTransformError_Execution_Error;
    if (src1 && NvBufSurfaceMap(src1, -1, -1, NVBUF_MAP_READ) != 0) {
        NvBufSurfaceUnMap(src0, -1, -1);
        return NvBufSurfTransformError_Execution_Error;
    }
    if (NvBufSurfaceMap(alpha, -1, -1, NVBUF_MAP_READ) != 0) {
        NvBufSurfaceUnMap(src0, -1, -1);
        if (src1)
            NvBufSurfaceUnMap(src1, -1, -1);
        return NvBufSurfTransformError_Execution_Error;
    }
    if (NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ_WRITE) != 0) {
        NvBufSurfaceUnMap(src0, -1, -1);
        if (src1)
            NvBufSurfaceUnMap(src1, -1, -1);
        NvBufSurfaceUnMap(alpha, -1, -1);
        return NvBufSurfTransformError_Execution_Error;
    }

    for (i = 0; i < n; i++) {
        NvBufSurfaceParams *s0 = &src0->surfaceList[i];
        NvBufSurfaceParams *s1 = src1 ? &src1->surfaceList[i] : NULL;
        NvBufSurfaceParams *al = &alpha->surfaceList[i];
        NvBufSurfaceParams *d = &dst->surfaceList[i];
        uint8_t br = 0, bgc = 0, bb = 0, ba = 255;
        int skip = blend_params->perform_blending && blend_params->perform_blending[i] == 0;
        if (skip) {
            NvBufSurfTransformRect sr = full_rect(s0->width, s0->height);
            NvBufSurfTransformRect dr = full_rect(d->width, d->height);
#ifdef MAINSTREAM_HAVE_HIP
            if (want_hip &&
                transform_one_hip(src0, dst, i, sr, dr, filter, NvBufSurfTransform_None, &ses) == 0)
                continue;
#endif
            if (device || ses.compute_mode == NvBufSurfTransformCompute_GPU) {
                unmap_blend(src0, src1, alpha, dst);
                return NvBufSurfTransformError_Execution_Error;
            }
            transform_one_host(s0, d, sr, dr, filter, NvBufSurfTransform_None);
            continue;
        }
        if (has_bg) {
            br = color_u8(blend_params->color_bg[i].red);
            bgc = color_u8(blend_params->color_bg[i].green);
            bb = color_u8(blend_params->color_bg[i].blue);
            ba = color_u8(blend_params->color_bg[i].alpha);
        }
#ifdef MAINSTREAM_HAVE_HIP
        if (want_hip &&
            blend_one_hip(src0, src1, alpha, dst, i, has_bg, br, bgc, bb, ba, nearest, &ses) == 0)
            continue;
#endif
        if (device || ses.compute_mode == NvBufSurfTransformCompute_GPU) {
            unmap_blend(src0, src1, alpha, dst);
            return NvBufSurfTransformError_Execution_Error;
        }
        blend_one_host(s0, s1, al, d, has_bg, br, bgc, bb, ba, nearest);
    }
    unmap_blend(src0, src1, alpha, dst);
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error NvBufSurfTransformMultiInputBufCompositeBlend(
    NvBufSurface **src, NvBufSurface *dst,
    NvBufSurfTransformCompositeBlendParamsEx *composite_blend_params)
{
    return nvbst_multi_composite(src, dst, composite_blend_params);
}

NvBufSurfTransform_Error NvBufSurfTransformMultiInputBufCompositeBlendAsync(
    NvBufSurface **src, NvBufSurface *dst,
    NvBufSurfTransformCompositeBlendParamsEx *composite_blend_params,
    NvBufSurfTransformSyncObj_t *sync_obj)
{
    NvBufSurfTransform_Error e = nvbst_multi_composite(src, dst, composite_blend_params);
    if (e != NvBufSurfTransformError_Success || !sync_obj)
        return e;
    return syncobj_new_complete(sync_obj);
}

static double mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* time_out is in ms; (uint32_t)-1, the value DS call sites pass, waits forever. */
static NvBufSurfTransform_Error wait_fence_fd(int fd, uint32_t time_out)
{
    const int forever = time_out == UINT32_MAX;
    const double deadline = mono_ms() + (double)time_out;
    for (;;) {
        int ms = -1;
        if (!forever) {
            double left = deadline - mono_ms();
            if (left < 0.0)
                left = 0.0;
            ms = left > (double)INT_MAX ? INT_MAX : (int)(left + 0.999);
        }
        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        int r = poll(&pfd, 1, ms);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return NvBufSurfTransformError_Execution_Error;
        }
        if (r == 0) {
            if (!forever && mono_ms() >= deadline)
                return NvBufSurfTransformError_Execution_Error; /* timed out */
            continue;
        }
        if (pfd.revents & POLLIN)
            return NvBufSurfTransformError_Success;
        /* POLLERR / POLLHUP / POLLNVAL: the fence can never signal. */
        return NvBufSurfTransformError_Execution_Error;
    }
}

NvBufSurfTransform_Error NvBufSurfTransformSyncObjWait(NvBufSurfTransformSyncObj_t sync_obj,
                                                       uint32_t time_out)
{
    if (!sync_obj)
        return NvBufSurfTransformError_Invalid_Params;
    if (sync_obj->fence_fd < 0)
        return NvBufSurfTransformError_Success;
    return wait_fence_fd(sync_obj->fence_fd, time_out);
}

NvBufSurfTransform_Error NvBufSurfTransformSyncObjDestroy(NvBufSurfTransformSyncObj_t *sync_obj)
{
    if (!sync_obj)
        return NvBufSurfTransformError_Invalid_Params;
    if (*sync_obj && (*sync_obj)->fence_fd >= 0)
        close((*sync_obj)->fence_fd);
    free(*sync_obj);
    *sync_obj = NULL;
    return NvBufSurfTransformError_Success;
}

/*
 * One sync object per FD, as the header says. The FD is borrowed, not taken
 * over: the object holds its own close-on-exec dup, which SyncObjDestroy
 * closes. The caller still owns `file` and may close it at any time.
 * Any pollable FD is accepted; it counts as signalled when readable.
 */
NvBufSurfTransform_Error NvBufSurfTransformSyncObjFromFile(int file,
                                                           NvBufSurfTransformSyncObj_t *sync_obj,
                                                           unsigned int *num_sync_objs)
{
    if (file < 0 || !sync_obj || !num_sync_objs)
        return NvBufSurfTransformError_Invalid_Params;
    int fd = fcntl(file, F_DUPFD_CLOEXEC, 0);
    if (fd < 0)
        return errno == EBADF ? NvBufSurfTransformError_Invalid_Params
                              : NvBufSurfTransformError_Execution_Error;
    struct NvBufSurfTransformSyncObj *o = calloc(1, sizeof(*o));
    if (!o) {
        close(fd);
        return NvBufSurfTransformError_Execution_Error;
    }
    o->fence_fd = fd;
    *sync_obj = o;
    *num_sync_objs = 1;
    return NvBufSurfTransformError_Success;
}
