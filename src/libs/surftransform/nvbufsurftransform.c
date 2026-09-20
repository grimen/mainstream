/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvbufsurftransform — clean-room NvBufSurfTransform (frozen header).
 * Host path always. HIP when compute_mode is GPU/Default and a device exists.
 * VIC, NORMALIZE, and blend/Jetson APIs return Unsupported.
 */
#include "nvbufsurftransform.h"

#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "transform_hip.h"

#ifdef MAINSTREAM_HAVE_VA
#include "../surface/nvbufsurface_priv.h"
#endif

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
#endif

struct NvBufSurfTransformSyncObj {
    int done;
};

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static NvBufSurfTransformConfigParams g_session = {
    .compute_mode = NvBufSurfTransformCompute_Default,
    .gpu_id = 0,
    .cuda_stream = NULL,
};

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

static int fmt_supported(NvBufSurfaceColorFormat f)
{
    return fmt_code(f) != NVBST_FMT_UNKNOWN;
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

static int rect_ok(const NvBufSurfTransformRect *r, uint32_t w, uint32_t h, int allow_odd)
{
    if (!r || r->width == 0 || r->height == 0)
        return 0;
    if (r->left + r->width > w || r->top + r->height > h)
        return 0;
    (void)allow_odd;
    return 1;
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

static NvBufSurfTransform_Error fill_rects(NvBufSurface *src, NvBufSurface *dst, uint32_t i,
                                           const NvBufSurfTransformParams *tp, int allow_odd,
                                           NvBufSurfTransformRect *sr, NvBufSurfTransformRect *dr)
{
    *sr = full_rect(src->surfaceList[i].width, src->surfaceList[i].height);
    *dr = full_rect(dst->surfaceList[i].width, dst->surfaceList[i].height);
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_CROP_SRC) {
        if (!tp->src_rect || !rect_ok(&tp->src_rect[i], src->surfaceList[i].width,
                                      src->surfaceList[i].height, allow_odd))
            return NvBufSurfTransformError_ROI_Error;
        *sr = tp->src_rect[i];
    }
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_CROP_DST) {
        if (!tp->dst_rect || !rect_ok(&tp->dst_rect[i], dst->surfaceList[i].width,
                                      dst->surfaceList[i].height, allow_odd))
            return NvBufSurfTransformError_ROI_Error;
        *dr = tp->dst_rect[i];
    }
    if (!allow_odd) {
        int yuv = fmt_code(src->surfaceList[i].colorFormat) == NVBST_FMT_NV12 ||
                  fmt_code(dst->surfaceList[i].colorFormat) == NVBST_FMT_NV12;
        if (yuv) {
            sr->left &= ~1u;
            sr->top &= ~1u;
            sr->width &= ~1u;
            sr->height &= ~1u;
            dr->left &= ~1u;
            dr->top &= ~1u;
            dr->width &= ~1u;
            dr->height &= ~1u;
            if (sr->width < 2)
                sr->width = 2;
            if (sr->height < 2)
                sr->height = 2;
            if (dr->width < 2)
                dr->width = 2;
            if (dr->height < 2)
                dr->height = 2;
        }
    }
    return NvBufSurfTransformError_Success;
}

static NvBufSurfTransform_Error transform_impl(NvBufSurface *src, NvBufSurface *dst,
                                               NvBufSurfTransformParams *tp)
{
    if (!src || !dst || !tp || !src->surfaceList || !dst->surfaceList)
        return NvBufSurfTransformError_Invalid_Params;
    if (src->batchSize == 0 || dst->batchSize == 0)
        return NvBufSurfTransformError_Invalid_Params;

    NvBufSurfTransformConfigParams ses;
    pthread_mutex_lock(&g_mu);
    ses = g_session;
    pthread_mutex_unlock(&g_mu);
    if (ses.compute_mode == NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Unsupported;
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_NORMALIZE)
        return NvBufSurfTransformError_Unsupported;

    uint32_t n = src->numFilled ? src->numFilled : src->batchSize;
    if (n > dst->batchSize)
        return NvBufSurfTransformError_Invalid_Params;

    int filter = NvBufSurfTransformInter_Default;
    int flip = NvBufSurfTransform_None;
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_FILTER)
        filter = (int)tp->transform_filter;
    if (tp->transform_flag & NVBUFSURF_TRANSFORM_FLIP)
        flip = (int)tp->transform_flip;
    int allow_odd = (tp->transform_flag & NVBUFSURF_TRANSFORM_ALLOW_ODD_CROP) != 0;

#ifdef MAINSTREAM_HAVE_HIP
    int want_hip = (ses.compute_mode == NvBufSurfTransformCompute_GPU ||
                    ses.compute_mode == NvBufSurfTransformCompute_Default) &&
                   nvbst_hip_available();
#else
    int want_hip = 0;
    (void)want_hip;
#endif

    if (NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ) != 0)
        return NvBufSurfTransformError_Execution_Error;
    if (NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ_WRITE) != 0) {
        NvBufSurfaceUnMap(src, -1, -1);
        return NvBufSurfTransformError_Execution_Error;
    }

    NvBufSurfTransform_Error err = NvBufSurfTransformError_Success;
    for (uint32_t i = 0; i < n; i++) {
        if (!fmt_supported(src->surfaceList[i].colorFormat) ||
            !fmt_supported(dst->surfaceList[i].colorFormat)) {
            err = NvBufSurfTransformError_Unsupported;
            break;
        }
        NvBufSurfTransformRect sr, dr;
        err = fill_rects(src, dst, i, tp, allow_odd, &sr, &dr);
        if (err != NvBufSurfTransformError_Success)
            break;
        int did = 0;
#ifdef MAINSTREAM_HAVE_HIP
        if (want_hip) {
            if (transform_one_hip(src, dst, i, sr, dr, filter, flip, &ses) == 0)
                did = 1;
            else if (ses.compute_mode == NvBufSurfTransformCompute_GPU) {
                /* GPU requested: still fall back to host so cpu-ci and
                 * missing-import cases stay correct. */
            }
        }
#endif
        if (!did)
            transform_one_host(&src->surfaceList[i], &dst->surfaceList[i], sr, dr, filter, flip);
    }
    NvBufSurfaceUnMap(src, -1, -1);
    NvBufSurfaceUnMap(dst, -1, -1);
    return err;
}

NvBufSurfTransform_Error
NvBufSurfTransformSetSessionParams(NvBufSurfTransformConfigParams *config_params)
{
    if (!config_params)
        return NvBufSurfTransformError_Invalid_Params;
    pthread_mutex_lock(&g_mu);
    g_session = *config_params;
    pthread_mutex_unlock(&g_mu);
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error
NvBufSurfTransformGetSessionParams(NvBufSurfTransformConfigParams *config_params)
{
    if (!config_params)
        return NvBufSurfTransformError_Invalid_Params;
    pthread_mutex_lock(&g_mu);
    *config_params = g_session;
    pthread_mutex_unlock(&g_mu);
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error NvBufSurfTransformSetDefaultSession(void)
{
    pthread_mutex_lock(&g_mu);
    memset(&g_session, 0, sizeof(g_session));
    g_session.compute_mode = NvBufSurfTransformCompute_Default;
    pthread_mutex_unlock(&g_mu);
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
    struct NvBufSurfTransformSyncObj *o = calloc(1, sizeof(*o));
    if (!o)
        return NvBufSurfTransformError_Execution_Error;
    o->done = 1;
    *sync_obj = o;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error
NvBufSurfTransformComposite(NvBufSurface *src, NvBufSurface *dst,
                            NvBufSurfTransformCompositeParams *composite_params)
{
    if (!src || !dst || !composite_params || !src->surfaceList || !dst->surfaceList)
        return NvBufSurfTransformError_Invalid_Params;
    if (!(composite_params->composite_flag & NVBUFSURF_TRANSFORM_COMPOSITE))
        return NvBufSurfTransformError_Invalid_Params;
    if (!composite_params->src_comp_rect || !composite_params->dst_comp_rect)
        return NvBufSurfTransformError_Invalid_Params;
    uint32_t n = composite_params->input_buf_count;
    if (n == 0 || n > src->batchSize)
        return NvBufSurfTransformError_Invalid_Params;
    if (dst->batchSize < 1)
        return NvBufSurfTransformError_Invalid_Params;

    NvBufSurfTransformConfigParams ses;
    pthread_mutex_lock(&g_mu);
    ses = g_session;
    pthread_mutex_unlock(&g_mu);
    if (ses.compute_mode == NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Unsupported;

    int filter = NvBufSurfTransformInter_Default;
    if (composite_params->composite_flag & NVBUFSURF_TRANSFORM_COMPOSITE_FILTER)
        filter = (int)composite_params->composite_filter;

    if (NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ) != 0)
        return NvBufSurfTransformError_Execution_Error;
    if (NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_READ_WRITE) != 0) {
        NvBufSurfaceUnMap(src, -1, -1);
        return NvBufSurfTransformError_Execution_Error;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!rect_ok(&composite_params->src_comp_rect[i], src->surfaceList[i].width,
                     src->surfaceList[i].height, 1)) {
            NvBufSurfaceUnMap(src, -1, -1);
            NvBufSurfaceUnMap(dst, 0, -1);
            return NvBufSurfTransformError_ROI_Error;
        }
        if (!rect_ok(&composite_params->dst_comp_rect[i], dst->surfaceList[0].width,
                     dst->surfaceList[0].height, 1)) {
            NvBufSurfaceUnMap(src, -1, -1);
            NvBufSurfaceUnMap(dst, 0, -1);
            return NvBufSurfTransformError_ROI_Error;
        }
        transform_one_host(&src->surfaceList[i], &dst->surfaceList[0],
                           composite_params->src_comp_rect[i], composite_params->dst_comp_rect[i],
                           filter, NvBufSurfTransform_None);
    }
    NvBufSurfaceUnMap(src, -1, -1);
    NvBufSurfaceUnMap(dst, 0, -1);
    return NvBufSurfTransformError_Success;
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
    struct NvBufSurfTransformSyncObj *o = calloc(1, sizeof(*o));
    if (!o)
        return NvBufSurfTransformError_Execution_Error;
    o->done = 1;
    *sync_obj = o;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error
NvBufSurfTransformCompositeBlend(NvBufSurface *src0, NvBufSurface *src1, NvBufSurface *alpha,
                                 NvBufSurface *dst,
                                 NvBufSurfTransformCompositeBlendParams *blend_params)
{
    (void)src0;
    (void)src1;
    (void)alpha;
    (void)dst;
    (void)blend_params;
    return NvBufSurfTransformError_Unsupported;
}

NvBufSurfTransform_Error NvBufSurfTransformMultiInputBufCompositeBlend(
    NvBufSurface **src, NvBufSurface *dst,
    NvBufSurfTransformCompositeBlendParamsEx *composite_blend_params)
{
    (void)src;
    (void)dst;
    (void)composite_blend_params;
    return NvBufSurfTransformError_Unsupported;
}

NvBufSurfTransform_Error NvBufSurfTransformMultiInputBufCompositeBlendAsync(
    NvBufSurface **src, NvBufSurface *dst,
    NvBufSurfTransformCompositeBlendParamsEx *composite_blend_params,
    NvBufSurfTransformSyncObj_t *sync_obj)
{
    (void)src;
    (void)dst;
    (void)composite_blend_params;
    (void)sync_obj;
    return NvBufSurfTransformError_Unsupported;
}

NvBufSurfTransform_Error NvBufSurfTransformSyncObjWait(NvBufSurfTransformSyncObj_t sync_obj,
                                                       uint32_t time_out)
{
    (void)time_out;
    if (!sync_obj)
        return NvBufSurfTransformError_Invalid_Params;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error NvBufSurfTransformSyncObjDestroy(NvBufSurfTransformSyncObj_t *sync_obj)
{
    if (!sync_obj)
        return NvBufSurfTransformError_Invalid_Params;
    free(*sync_obj);
    *sync_obj = NULL;
    return NvBufSurfTransformError_Success;
}

NvBufSurfTransform_Error NvBufSurfTransformSyncObjFromFile(int file,
                                                           NvBufSurfTransformSyncObj_t *sync_obj,
                                                           unsigned int *num_sync_objs)
{
    (void)file;
    (void)sync_obj;
    (void)num_sync_objs;
    return NvBufSurfTransformError_Unsupported;
}
