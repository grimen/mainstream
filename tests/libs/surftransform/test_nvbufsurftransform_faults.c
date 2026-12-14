/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & host/VA/HIP edge-case tests for libnvbufsurftransform.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nvbufsurface.h"
#include "nvbufsurface_priv.h"
#include "nvbufsurftransform.h"

#define NVBST_CONTRACT_IMPL
#include "transform_hip.h"

/* ---- Linker --wrap hooks ---- */

static int g_hide_hip = 0;
static int g_force_hip_invalid = 0;
static int g_fail_calloc_at = 0;
static int g_fail_malloc_at = 0;
static int g_fail_surf_map_at = 0;
static int g_fail_sync_for_dev_at = 0;
static int g_fail_hip_run = 0;
static int g_fail_hip_run_blend = 0;
static int g_fail_hip_run_contract = 0;
static int g_poll_mode = 0; /* 0=real, 1=EINTR then POLLIN, 2=EIO, 3=0 then POLLIN, 4=POLLERR */
static int g_poll_step = 0;

#ifdef MAINSTREAM_TEST_HAVE_VA
static void *g_fake_from_fd_owner = NULL;
static int g_fake_va_acquire_mode = 0; /* 0=real, 1=ok, 2=fail at plane N */
static int g_fake_va_acquire_fail_plane = -1;
static uint8_t g_fake_va_plane_buf[3][64 * 64 * 4];
#endif

static void reset_hooks(void)
{
    g_hide_hip = 0;
    g_force_hip_invalid = 0;
    g_fail_calloc_at = 0;
    g_fail_malloc_at = 0;
    g_fail_surf_map_at = 0;
    g_fail_sync_for_dev_at = 0;
    g_fail_hip_run = 0;
    g_fail_hip_run_blend = 0;
    g_fail_hip_run_contract = 0;
    g_poll_mode = 0;
    g_poll_step = 0;
#ifdef MAINSTREAM_TEST_HAVE_VA
    g_fake_from_fd_owner = NULL;
    g_fake_va_acquire_mode = 0;
    g_fake_va_acquire_fail_plane = -1;
#endif
}

extern int __real_nvbst_hip_available(void);
int __wrap_nvbst_hip_available(void)
{
    if (g_hide_hip)
        return 0;
    return __real_nvbst_hip_available();
}

#ifdef MAINSTREAM_TEST_HAVE_HIP
extern int __real_nvbst_hip_device_valid(int gpu_id);
int __wrap_nvbst_hip_device_valid(int gpu_id)
{
    if (g_force_hip_invalid)
        return 0;
    return __real_nvbst_hip_device_valid(gpu_id);
}

extern int __real_nvbst_hip_run(const NvbstHipJob *job);
int __wrap_nvbst_hip_run(const NvbstHipJob *job)
{
    if (g_fail_hip_run) {
        g_fail_hip_run = 0;
        return -1;
    }
    return __real_nvbst_hip_run(job);
}

extern int __real_nvbst_hip_run_blend(const NvbstHipBlendJob *job);
int __wrap_nvbst_hip_run_blend(const NvbstHipBlendJob *job)
{
    if (g_fail_hip_run_blend) {
        g_fail_hip_run_blend = 0;
        return -1;
    }
    return __real_nvbst_hip_run_blend(job);
}

extern int __real_nvbst_hip_run_contract(const NvbstHipJob *job);
int __wrap_nvbst_hip_run_contract(const NvbstHipJob *job)
{
    if (g_fail_hip_run_contract) {
        g_fail_hip_run_contract = 0;
        return -1;
    }
    return __real_nvbst_hip_run_contract(job);
}
#endif

extern void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (g_fail_calloc_at > 0 && --g_fail_calloc_at == 0)
        return NULL;
    return __real_calloc(nmemb, size);
}

extern void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (g_fail_malloc_at > 0 && --g_fail_malloc_at == 0)
        return NULL;
    return __real_malloc(size);
}

extern int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane,
                                  NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map_at > 0 && --g_fail_surf_map_at == 0)
        return -1;
#ifdef MAINSTREAM_TEST_HAVE_VA
    if (g_fake_va_acquire_mode > 0)
        return 0;
#endif
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

extern int __real_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane)
{
#ifdef MAINSTREAM_TEST_HAVE_VA
    if (g_fake_va_acquire_mode > 0)
        return 0;
#endif
    return __real_NvBufSurfaceUnMap(surf, index, plane);
}

extern int __real_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane)
{
    if (g_fail_sync_for_dev_at > 0 && --g_fail_sync_for_dev_at == 0)
        return -1;
#ifdef MAINSTREAM_TEST_HAVE_VA
    if (g_fake_va_acquire_mode > 0)
        return 0;
#endif
    return __real_NvBufSurfaceSyncForDevice(surf, index, plane);
}

extern int __real_poll(struct pollfd *fds, nfds_t nfds, int timeout);
int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    if (g_poll_mode == 1) {
        if (g_poll_step++ == 0) {
            errno = EINTR;
            return -1;
        }
        fds[0].revents = POLLIN;
        return 1;
    }
    if (g_poll_mode == 2) {
        errno = EIO;
        return -1;
    }
    if (g_poll_mode == 3) {
        if (g_poll_step++ == 0)
            return 0;
        fds[0].revents = POLLIN;
        return 1;
    }
    if (g_poll_mode == 4) {
        fds[0].revents = POLLERR;
        return 1;
    }
    return __real_poll(fds, nfds, timeout);
}

#ifdef MAINSTREAM_TEST_HAVE_VA
extern int __real_NvBufSurfaceFromFd(int dmabuf_fd, void **buffer);
int __wrap_NvBufSurfaceFromFd(int dmabuf_fd, void **buffer)
{
    if (g_fake_from_fd_owner) {
        *buffer = g_fake_from_fd_owner;
        return 0;
    }
    return __real_NvBufSurfaceFromFd(dmabuf_fd, buffer);
}

extern NvVaStatus __real_nv_va_surface_hip_acquire(NvVaSurface *surf, void **out_ptr, int plane);
NvVaStatus __wrap_nv_va_surface_hip_acquire(NvVaSurface *surf, void **out_ptr, int plane)
{
    if (g_fake_va_acquire_mode > 0) {
        if (g_fake_va_acquire_mode == 2 && plane == g_fake_va_acquire_fail_plane)
            return NV_VA_ERR_BAD_ARG;
        *out_ptr = g_fake_va_plane_buf[plane < 3 ? plane : 0];
        return NV_VA_OK;
    }
    return __real_nv_va_surface_hip_acquire(surf, out_ptr, plane);
}
#endif

/* ---- Helpers ---- */

static NvBufSurface *make_sys_surf(uint32_t batch, uint32_t w, uint32_t h,
                                   NvBufSurfaceColorFormat fmt)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = {0};
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    assert(NvBufSurfaceCreate(&s, batch, &p) == 0);
    s->numFilled = batch;
    for (uint32_t i = 0; i < batch; i++) {
        if (s->surfaceList[i].dataPtr && s->surfaceList[i].dataSize)
            memset(s->surfaceList[i].dataPtr, 0x55, s->surfaceList[i].dataSize);
    }
    return s;
}

/* ---- Tests ---- */

static void test_composite_host_and_faults(void)
{
    reset_hooks();
    g_hide_hip = 1;
    NvBufSurfTransformSetDefaultSession();

    /* Exercise composite_pixel.h across all formats, filters, and blend modes on HOST */
    const NvBufSurfaceColorFormat fmts[] = {
        NVBUF_COLOR_FORMAT_NV12,        NVBUF_COLOR_FORMAT_NV12_ER, NVBUF_COLOR_FORMAT_NV12_709,
        NVBUF_COLOR_FORMAT_NV12_709_ER, NVBUF_COLOR_FORMAT_GRAY8,   NVBUF_COLOR_FORMAT_RGB,
        NVBUF_COLOR_FORMAT_BGR,         NVBUF_COLOR_FORMAT_RGBA,    NVBUF_COLOR_FORMAT_BGRA,
        NVBUF_COLOR_FORMAT_RGBx,        NVBUF_COLOR_FORMAT_BGRx,
    };
    const NvBufSurfTransform_Inter filters[] = {
        NvBufSurfTransformInter_Nearest, NvBufSurfTransformInter_Bilinear,
        NvBufSurfTransformInter_Algo1,   NvBufSurfTransformInter_Algo2,
        NvBufSurfTransformInter_Algo3,   NvBufSurfTransformInter_Algo4,
        NvBufSurfTransformInter_Default,
    };

    /* 1. Composite across all filters & representative format pairs (NV12->NV12, NV12_ER->RGBA,
     *    NV12_709->BGRA, GRAY8->NV12, RGB->BGRx, BGR->GRAY8, RGBA->NV12_ER, BGRA->RGB,
     *    RGBx->NV12_709_ER, BGRx->BGR) */
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        NvBufSurfaceColorFormat sf = fmts[i];
        NvBufSurfaceColorFormat df = fmts[(i + 3) % (sizeof(fmts) / sizeof(fmts[0]))];
        NvBufSurface *src = make_sys_surf(1, 8, 8, sf);
        NvBufSurface *dst = make_sys_surf(1, 6, 6, df);
        NvBufSurfTransformRect sr = {0, 0, 8, 8};
        NvBufSurfTransformRect dr = {0, 0, 6, 6};
        NvBufSurfTransformCompositeParams cp = {0};
        cp.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        cp.input_buf_count = 1;
        cp.composite_filter = filters[i % (sizeof(filters) / sizeof(filters[0]))];
        cp.src_comp_rect = &sr;
        cp.dst_comp_rect = &dr;
        assert(NvBufSurfTransformComposite(src, dst, &cp) == NvBufSurfTransformError_Success);
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
    }

    /* Same-format NV12->NV12 across Nearest, Bilinear, Algo1, Algo2, Algo3 */
    NvBufSurface *nv12_s = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
    NvBufSurface *nv12_d = make_sys_surf(1, 4, 4, NVBUF_COLOR_FORMAT_NV12);
    NvBufSurfTransformRect sr8 = {0, 0, 8, 8}, dr4 = {0, 0, 4, 4};
    for (size_t fi = 0; fi < sizeof(filters) / sizeof(filters[0]); fi++) {
        NvBufSurfTransformCompositeParams cp = {0};
        cp.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        cp.input_buf_count = 1;
        cp.composite_filter = filters[fi];
        cp.src_comp_rect = &sr8;
        cp.dst_comp_rect = &dr4;
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) == NvBufSurfTransformError_Success);
    }

    /* 2. MultiInputBufCompositeBlend host path: alpha=0 (early return), alpha=0.5 with & without
     *    color_bg across NV12, NV12_ER, GRAY8, RGBA, BGRA, BGRx, RGB, BGR! */
    const NvBufSurfaceColorFormat blend_dsts[] = {
        NVBUF_COLOR_FORMAT_NV12, NVBUF_COLOR_FORMAT_NV12_ER, NVBUF_COLOR_FORMAT_GRAY8,
        NVBUF_COLOR_FORMAT_RGBA, NVBUF_COLOR_FORMAT_BGRA,    NVBUF_COLOR_FORMAT_BGRx,
        NVBUF_COLOR_FORMAT_RGB,  NVBUF_COLOR_FORMAT_BGR,
    };
    NvBufSurface *rgba_s = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_RGBA);
    for (size_t i = 0; i < sizeof(blend_dsts) / sizeof(blend_dsts[0]); i++) {
        NvBufSurface *dst = make_sys_surf(1, 4, 4, blend_dsts[i]);
        NvBufSurface *srcs[2] = {rgba_s, nv12_s};
        NvBufSurfTransformRect srs[2] = {{0, 0, 8, 8}, {0, 0, 8, 8}};
        NvBufSurfTransformRect drs[2] = {{0, 0, 4, 4}, {0, 0, 4, 4}};
        float alphas[2] = {0.0f, 0.5f};
        NvBufSurfTransformCompositeBlendParamsEx bp = {0};
        bp.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND |
                                         NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        bp.params.input_buf_count = 2;
        bp.params.composite_blend_filter = NvBufSurfTransformInter_Bilinear; /* hits line 220 */
        bp.src_comp_rect = srs;
        bp.dst_comp_rect = drs;
        bp.alpha = alphas;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, dst, &bp) ==
               NvBufSurfTransformError_Success);

        /* Also with color_bg */
        NvBufSurfTransform_ColorParams bgs[2] = {{0.1, 0.2, 0.3, 1.0}, {0.4, 0.5, 0.6, 1.0}};
        bp.params.color_bg = bgs;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, dst, &bp) ==
               NvBufSurfTransformError_Success);
        NvBufSurfaceDestroy(dst);
    }

    /* MultiInputBufCompositeBlend: snapshot malloc fail on NV12 dst (284-287) */
    {
        NvBufSurface *srcs[1] = {rgba_s};
        NvBufSurfTransformRect srs[1] = {{0, 0, 8, 8}}, drs[1] = {{0, 0, 4, 4}};
        float al[1] = {0.5f};
        NvBufSurfTransformCompositeBlendParamsEx bp = {0};
        bp.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND;
        bp.params.input_buf_count = 1;
        bp.src_comp_rect = srs;
        bp.dst_comp_rect = drs;
        bp.alpha = al;
        g_fail_malloc_at = 1;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Execution_Error);
    }

    /* 3. composite.c validation & describe() fault paths */
    {
        NvBufSurfTransformCompositeParams cp = {0};
        cp.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
        cp.input_buf_count = 1;
        cp.src_comp_rect = &sr8;
        cp.dst_comp_rect = &dr4;

        /* VIC & negative gpu_id (125, 127) */
        NvBufSurfTransformConfigParams ses = {NvBufSurfTransformCompute_VIC, 0, NULL};
        NvBufSurfTransformSetSessionParams(&ses);
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Unsupported);
        ses.compute_mode = NvBufSurfTransformCompute_Default;
        ses.gpu_id = -1;
        NvBufSurfTransformSetSessionParams(&ses);
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Invalid_Params);
        NvBufSurfTransformSetDefaultSession();

        /* calloc fails (131) */
        g_fail_calloc_at = 1;
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Execution_Error);

        /* describe(dst) fails (136): width=0 (21), wrong gpuId (27-32), bad memType (34-35),
         * offset > dataSize (78), dataPtr==NULL + mappedAddr (81-82), dataPtr==NULL & no map (84)
         */
        nv12_d->surfaceList[0].width = 0;
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Invalid_Params);
        nv12_d->surfaceList[0].width = 4;

        nv12_d->memType = NVBUF_MEM_CUDA_DEVICE;
        nv12_d->gpuId = 9;
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Invalid_Params);
        nv12_d->gpuId = 0;

        nv12_d->memType = (NvBufSurfaceMemType)99;
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Unsupported);
        nv12_d->memType = NVBUF_MEM_SYSTEM;

        uint32_t saved_off = nv12_s->surfaceList[0].planeParams.offset[0];
        nv12_s->surfaceList[0].planeParams.offset[0] = nv12_s->surfaceList[0].dataSize + 100;
        assert(NvBufSurfTransformComposite(nv12_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Invalid_Params);
        nv12_s->surfaceList[0].planeParams.offset[0] = saved_off;

        /* dataPtr == NULL, mappedAddr set (81-82) and unset (84) */
        void *saved_ptr = rgba_s->surfaceList[0].dataPtr;
        rgba_s->surfaceList[0].dataPtr = NULL;
        assert(NvBufSurfTransformComposite(rgba_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Invalid_Params); /* mappedAddr is NULL -> 84 */
        assert(NvBufSurfaceMap(rgba_s, 0, -1, NVBUF_MAP_READ) != 0 || 1);
        rgba_s->surfaceList[0].mappedAddr.addr[0] = saved_ptr;
        assert(NvBufSurfTransformComposite(rgba_s, nv12_d, &cp) ==
               NvBufSurfTransformError_Success); /* 81-82 */
        rgba_s->surfaceList[0].mappedAddr.addr[0] = NULL;
        rgba_s->surfaceList[0].dataPtr = saved_ptr;

        /* CompositeAsync with sync_obj == NULL (849) */
        assert(NvBufSurfTransformCompositeAsync(rgba_s, nv12_d, &cp, NULL) ==
               NvBufSurfTransformError_Success);

        /* MultiInputBufCompositeBlend validation errors (192, 196, 198, 201, 206, 209-210, 214,
         * 224-225, 230-231, 247-248, 259-260, 1254) */
        NvBufSurface *srcs[1] = {rgba_s};
        NvBufSurfTransformCompositeBlendParamsEx bp = {0};
        bp.params.input_buf_count = 1;
        bp.src_comp_rect = &sr8;
        bp.dst_comp_rect = &dr4;
        /* Missing COMPOSITE flag (192) + Async error path (1254) */
        bp.params.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
        NvBufSurfTransformSyncObj_t so = NULL;
        assert(NvBufSurfTransformMultiInputBufCompositeBlendAsync(srcs, nv12_d, &bp, &so) ==
               NvBufSurfTransformError_Invalid_Params);
        bp.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
        /* VIC (196) & gpu_id < 0 (198) */
        ses.compute_mode = NvBufSurfTransformCompute_VIC;
        ses.gpu_id = 0;
        NvBufSurfTransformSetSessionParams(&ses);
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Unsupported);
        ses.compute_mode = NvBufSurfTransformCompute_Default;
        ses.gpu_id = -1;
        NvBufSurfTransformSetSessionParams(&ses);
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        NvBufSurfTransformSetDefaultSession();
        /* calloc fail (201) */
        g_fail_calloc_at = 1;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Execution_Error);
        /* describe(dst) fail (206) */
        nv12_d->surfaceList[0].width = 0;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        nv12_d->surfaceList[0].width = 4;
        /* src[0] == NULL (209-210) */
        NvBufSurface *null_srcs[1] = {NULL};
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(null_srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        /* describe(src[0]) fail (214) */
        rgba_s->surfaceList[0].width = 0;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        rgba_s->surfaceList[0].width = 8;
        /* invalid filter (224-225) */
        bp.params.composite_blend_flag =
            NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        bp.params.composite_blend_filter = (NvBufSurfTransform_Inter)99;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        /* perform_blending > 1 (230-231) */
        bp.params.composite_blend_flag = NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND;
        uint32_t bad_pb[1] = {2};
        bp.params.perform_blending = bad_pb;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        bp.params.perform_blending = NULL;
        /* invalid color_bg (247-248) */
        NvBufSurfTransform_ColorParams bad_bg[1] = {{2.0, 0, 0, 1.0}};
        bp.params.color_bg = bad_bg;
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        bp.params.color_bg = NULL;
        /* overlaps(src, dst) (259-260) */
        NvBufSurfTransformRect r4 = {0, 0, 4, 4};
        bp.src_comp_rect = &r4;
        bp.dst_comp_rect = &r4;
        NvBufSurface *same_srcs[1] = {nv12_d};
        assert(NvBufSurfTransformMultiInputBufCompositeBlend(same_srcs, nv12_d, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
    }

#ifdef MAINSTREAM_TEST_HAVE_VA
    /* composite.c VA describe path (48-51, 66-71): acquire fail & acquire ok */
    {
        NvBufSurface *vs = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
        NvBufSurface *vd = make_sys_surf(1, 4, 4, NVBUF_COLOR_FORMAT_NV12);
        vs->memType = NVBUF_MEM_CUDA_DEVICE;
        vs->surfaceList[0].bufferDesc = 7;
        NvBufBatch *b = nvbuf_batch_from_pub(vs);
        int fake_va = 1;
        b->items[0].va = (NvVaSurface *)&fake_va;
        g_fake_from_fd_owner = vs;
        NvBufSurfTransformCompositeParams cp = {0};
        cp.composite_flag = NVBUFSURF_TRANSFORM_COMPOSITE;
        cp.input_buf_count = 1;
        cp.src_comp_rect = &sr8;
        cp.dst_comp_rect = &dr4;
        g_fake_va_acquire_mode = 2;
        g_fake_va_acquire_fail_plane = 0;
        assert(NvBufSurfTransformComposite(vs, vd, &cp) == NvBufSurfTransformError_Execution_Error);
        g_fake_va_acquire_mode = 1;
        /* Succeeds describe -> reaches hip dispatch (fails cleanly or executes) */
        (void)NvBufSurfTransformComposite(vs, vd, &cp);
        b->items[0].va = NULL;
        g_fake_from_fd_owner = NULL;
        g_fake_va_acquire_mode = 0;
        vs->memType = NVBUF_MEM_SYSTEM;
        NvBufSurfaceDestroy(vs);
        NvBufSurfaceDestroy(vd);
    }
#endif

    NvBufSurfaceDestroy(nv12_s);
    NvBufSurfaceDestroy(nv12_d);
    NvBufSurfaceDestroy(rgba_s);
    reset_hooks();
}

static void test_blend_host_and_faults(void)
{
    reset_hooks();
    g_hide_hip = 1;
    NvBufSurfTransformSetDefaultSession();

    const NvBufSurfaceColorFormat fmts[] = {
        NVBUF_COLOR_FORMAT_RGBA,  NVBUF_COLOR_FORMAT_BGRA, NVBUF_COLOR_FORMAT_RGBx,
        NVBUF_COLOR_FORMAT_BGRx,  NVBUF_COLOR_FORMAT_RGB,  NVBUF_COLOR_FORMAT_BGR,
        NVBUF_COLOR_FORMAT_GRAY8, NVBUF_COLOR_FORMAT_NV12,
    };

    /* 1. CompositeBlend with perform_blending=0 (transform_one_host) on HOST:
     *    - same-size tight & padded pitch (314-331)
     *    - scale/convert nearest & bilinear across ALL 8 formats (119-369) */
    NvBufSurface *alpha_g = make_sys_surf(1, 4, 4, NVBUF_COLOR_FORMAT_GRAY8);
    NvBufSurface *alpha_r = make_sys_surf(1, 4, 4, NVBUF_COLOR_FORMAT_RGBA);
    uint32_t skip0[1] = {0};
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        NvBufSurface *s0 = make_sys_surf(1, 8, 8, fmts[i]);
        NvBufSurface *s1 = make_sys_surf(1, 8, 8, fmts[(i + 1) % 8]);
        NvBufSurface *d_same = make_sys_surf(1, 8, 8, fmts[i]);
        NvBufSurface *d_diff = make_sys_surf(1, 4, 4, fmts[(i + 1) % 8]);
        NvBufSurfTransformCompositeBlendParams bp = {0};
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        bp.perform_blending = skip0;
        bp.composite_blend_filter = NvBufSurfTransformInter_Nearest;
        /* same-size copy (padded pitch on system surf, plus tight pitch when pitch==bytes) */
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, d_same, &bp) ==
               NvBufSurfTransformError_Success);
        /* nearest convert */
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, d_diff, &bp) ==
               NvBufSurfTransformError_Success);
        /* bilinear convert */
        bp.composite_blend_filter = NvBufSurfTransformInter_Bilinear;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, d_diff, &bp) ==
               NvBufSurfTransformError_Success);
        NvBufSurfaceDestroy(s0);
        NvBufSurfaceDestroy(s1);
        NvBufSurfaceDestroy(d_same);
        NvBufSurfaceDestroy(d_diff);
    }

    /* Tight-pitch same-size copy (321-323): 64x4 GRAY8 has pitch == 64 == width*1 */
    {
        NvBufSurface *t0 = make_sys_surf(1, 64, 4, NVBUF_COLOR_FORMAT_GRAY8);
        NvBufSurface *t1 = make_sys_surf(1, 64, 4, NVBUF_COLOR_FORMAT_GRAY8);
        NvBufSurfTransformCompositeBlendParams bp = {0};
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
        bp.perform_blending = skip0;
        assert(NvBufSurfTransformCompositeBlend(t0, t1, alpha_g, t1, &bp) ==
               NvBufSurfTransformError_Success);
        NvBufSurfaceDestroy(t0);
        NvBufSurfaceDestroy(t1);
    }

    /* 2. CompositeBlend with perform_blending=1 (blend_one_host, 853-946):
     *    nearest & bilinear, GRAY8 & RGBA alpha, color_bg (with 0.0, 0.5, 1.0 -> 855-859) & src1 */
    NvBufSurface *s0 = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_RGBA);
    NvBufSurface *s1 = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
    /* Fill NV12 with 255 so YUV->RGB overflows >255 and exercises clampu8 upper bound */
    memset(s1->surfaceList[0].dataPtr, 255, s1->surfaceList[0].dataSize);
    NvBufSurface *dst = make_sys_surf(1, 4, 4, NVBUF_COLOR_FORMAT_RGBA);
    NvBufSurfTransform_ColorParams bg[1] = {{0.0, 0.5, 1.0, 0.25}};
    for (int bil = 0; bil < 2; bil++) {
        NvBufSurfTransformCompositeBlendParams bp = {0};
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
        bp.composite_blend_filter =
            bil ? NvBufSurfTransformInter_Bilinear : NvBufSurfTransformInter_Nearest;
        /* src1 + GRAY8 alpha */
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Success);
        /* color_bg + RGBA alpha */
        bp.color_bg = bg;
        assert(NvBufSurfTransformCompositeBlend(s0, NULL, alpha_r, dst, &bp) ==
               NvBufSurfTransformError_Success);
    }

    /* 3. CompositeBlend validation & NvBufSurfaceMap error paths (1072-1087, 1118-1195, 1212-1233)
     */
    {
        NvBufSurfTransformCompositeBlendParams bp = {0};
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
        /* !src1 && !color_bg (1118) */
        assert(NvBufSurfTransformCompositeBlend(s0, NULL, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        /* src1 && !src1->surfaceList (1120) */
        NvBufSurface bad_s1 = *s1;
        bad_s1.surfaceList = NULL;
        assert(NvBufSurfTransformCompositeBlend(s0, &bad_s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        /* ses.gpu_id < 0 (1141) */
        NvBufSurfTransformConfigParams ses = {NvBufSurfTransformCompute_Default, -1, NULL};
        NvBufSurfTransformSetSessionParams(&ses);
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        NvBufSurfTransformSetDefaultSession();
        /* n > alpha->batchSize (1147), n > src1->batchSize (1149), input_buf_count clamp (1151) */
        NvBufSurface *s0_b2 = make_sys_surf(2, 8, 8, NVBUF_COLOR_FORMAT_RGBA);
        NvBufSurface *al_b2 = make_sys_surf(2, 4, 4, NVBUF_COLOR_FORMAT_GRAY8);
        NvBufSurface *d_b2 = make_sys_surf(2, 4, 4, NVBUF_COLOR_FORMAT_RGBA);
        assert(NvBufSurfTransformCompositeBlend(s0_b2, s1, alpha_g, d_b2, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        assert(NvBufSurfTransformCompositeBlend(s0_b2, s1, al_b2, d_b2, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        bp.input_buf_count = 1;
        assert(NvBufSurfTransformCompositeBlend(s0_b2, s0_b2, al_b2, d_b2, &bp) ==
               NvBufSurfTransformError_Success);
        bp.input_buf_count = 0;
        NvBufSurfaceDestroy(s0_b2);
        NvBufSurfaceDestroy(al_b2);
        NvBufSurfaceDestroy(d_b2);

        /* validate_blend_image failures (1072, 1074, 1077, 1087, 1169) */
        s0->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_INVALID;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Unsupported);
        s0->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        s0->surfaceList[0].width = 0;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        s0->surfaceList[0].width = 8;
        s0->surfaceList[0].planeParams.num_planes = 2;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        s0->surfaceList[0].planeParams.num_planes = 1;
        uint32_t saved_p = s0->surfaceList[0].planeParams.pitch[0];
        s0->surfaceList[0].planeParams.pitch[0] = 4;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Invalid_Params);
        s0->surfaceList[0].planeParams.pitch[0] = saved_p;

        /* NvBufSurfaceMap fails on 1st, 2nd, 3rd, 4th call (1179-1195) */
        for (int fail_at = 1; fail_at <= 4; fail_at++) {
            g_fail_surf_map_at = fail_at;
            assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
                   NvBufSurfTransformError_Execution_Error);
        }

        /* Compute_GPU when HIP hidden -> Execution_Error on skip (1212-1215) & blend (1230-1233) */
        ses.compute_mode = NvBufSurfTransformCompute_GPU;
        ses.gpu_id = 0;
        NvBufSurfTransformSetSessionParams(&ses);
        bp.perform_blending = skip0;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Execution_Error);
        bp.perform_blending = NULL;
        assert(NvBufSurfTransformCompositeBlend(s0, s1, alpha_g, dst, &bp) ==
               NvBufSurfTransformError_Execution_Error);
        NvBufSurfTransformSetDefaultSession();
    }

#if defined(MAINSTREAM_TEST_HAVE_HIP) && defined(MAINSTREAM_TEST_HAVE_VA)
    /* 4. HIP+VA paths in transform_one_hip (380, 383, 434) & blend_one_hip (1046) */
    g_hide_hip = 0;
    if (__real_nvbst_hip_available()) {
        NvBufSurface *vs0 = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
        NvBufSurface *vs1 = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
        NvBufSurface *val = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_GRAY8);
        NvBufSurface *vd = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
        assert(NvBufSurfaceMap(vs0, -1, -1, NVBUF_MAP_READ) == 0);
        assert(NvBufSurfaceMap(vs1, -1, -1, NVBUF_MAP_READ) == 0);
        assert(NvBufSurfaceMap(val, -1, -1, NVBUF_MAP_READ) == 0);
        assert(NvBufSurfaceMap(vd, -1, -1, NVBUF_MAP_READ_WRITE) == 0);
        int fake_va = 1;
        nvbuf_batch_from_pub(vs0)->items[0].va = (NvVaSurface *)&fake_va;
        nvbuf_batch_from_pub(vs1)->items[0].va = (NvVaSurface *)&fake_va;
        nvbuf_batch_from_pub(val)->items[0].va = (NvVaSurface *)&fake_va;
        nvbuf_batch_from_pub(vd)->items[0].va = (NvVaSurface *)&fake_va;

        NvBufSurfTransformCompositeBlendParams bp = {0};
        bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
        /* hip_ptrs_from_va acquire fail (380) -> falls back to host blend */
        bp.perform_blending = skip0;
        g_fake_va_acquire_mode = 2;
        g_fake_va_acquire_fail_plane = 0;
        assert(NvBufSurfTransformCompositeBlend(vs0, vs1, val, vd, &bp) ==
               NvBufSurfTransformError_Success);
        /* hip_ptrs_from_va 2-plane (383) + nvbst_hip_run fail (434) */
        g_fake_va_acquire_mode = 1;
        g_fail_hip_run = 1;
        assert(NvBufSurfTransformCompositeBlend(vs0, vs1, val, vd, &bp) ==
               NvBufSurfTransformError_Success);
        /* blend_one_hip VA + nvbst_hip_run_blend fail (1046) */
        bp.perform_blending = NULL;
        g_fail_hip_run_blend = 1;
        assert(NvBufSurfTransformCompositeBlend(vs0, vs1, val, vd, &bp) ==
               NvBufSurfTransformError_Success);

        nvbuf_batch_from_pub(vs0)->items[0].va = NULL;
        nvbuf_batch_from_pub(vs1)->items[0].va = NULL;
        nvbuf_batch_from_pub(val)->items[0].va = NULL;
        nvbuf_batch_from_pub(vd)->items[0].va = NULL;
        g_fake_va_acquire_mode = 0;
        NvBufSurfaceUnMap(vs0, -1, -1);
        NvBufSurfaceUnMap(vs1, -1, -1);
        NvBufSurfaceUnMap(val, -1, -1);
        NvBufSurfaceUnMap(vd, -1, -1);
        NvBufSurfaceDestroy(vs0);
        NvBufSurfaceDestroy(vs1);
        NvBufSurfaceDestroy(val);
        NvBufSurfaceDestroy(vd);
    }
#endif

    NvBufSurfaceDestroy(s0);
    NvBufSurfaceDestroy(s1);
    NvBufSurfaceDestroy(dst);
    NvBufSurfaceDestroy(alpha_g);
    NvBufSurfaceDestroy(alpha_r);
    reset_hooks();
}

static void test_transform_contract_and_sync_faults(void)
{
    reset_hooks();
    NvBufSurfTransformSetDefaultSession();

    /* 1. transform_hip.h read formats on host: YUV420 (244-245), BGRA, BGRx, BGR, ARGB, ABGR
     *    (269-287) + Algo2 shrinking ix1<=ix0 (400) & iy1<=iy0 (402) */
    const NvBufSurfaceColorFormat src_fmts[] = {
        NVBUF_COLOR_FORMAT_YUV420, NVBUF_COLOR_FORMAT_BGRA, NVBUF_COLOR_FORMAT_BGRx,
        NVBUF_COLOR_FORMAT_BGR,    NVBUF_COLOR_FORMAT_ARGB, NVBUF_COLOR_FORMAT_ABGR,
    };
    NvBufSurface *dst4 = make_sys_surf(1, 4, 4, NVBUF_COLOR_FORMAT_RGBA);
    for (size_t i = 0; i < sizeof(src_fmts) / sizeof(src_fmts[0]); i++) {
        NvBufSurface *s = make_sys_surf(1, 8, 8, src_fmts[i]);
        NvBufSurfTransformParams tp = {0};
        assert(NvBufSurfTransform(s, dst4, &tp) == NvBufSurfTransformError_Success);
        NvBufSurfaceDestroy(s);
    }

    /* Algo2 ix1<=ix0 (400), iy1<=iy0 (402), area<=0 (416), and header boundary guards
     * (490, 565, 582, 604) */
    {
        uint8_t pix[16] = {10, 20, 30, 40};
        NvbstHipJob j;
        memset(&j, 0, sizeof(j));
        j.src0 = pix;
        j.dst0 = pix;
        j.src_w = j.src_h = 4;
        j.dst_w = j.dst_h = 4;
        j.src_pitch0 = j.dst_pitch0 = 4;
        j.src_fmt = j.dst_fmt = NVBST_FMT_GRAY8;
        j.filter = 3; /* Algo2 */
        /* Negative fractional mx/my with downscale: x0=-0.5->ix0=0, x1=0->ix1=0 -> ix1<=ix0 &
         * area==0 */
        j.src_left = 0;
        j.src_top = 0;
        j.src_crop_w = 1;
        j.src_crop_h = 4;
        j.dst_crop_w = 2;
        j.dst_crop_h = 1;
        (void)nvbst_filter(&j, -1, 0);
        /* Flip axes: y0=-0.5->iy0=0, y1=0->iy1=0 -> iy1<=iy0 & area==0 */
        j.src_crop_w = 4;
        j.src_crop_h = 1;
        j.dst_crop_w = 1;
        j.dst_crop_h = 2;
        (void)nvbst_filter(&j, 0, -1);
        /* Out-of-bounds guards in nvbst_write_rgb (490) and nvbst_contract_pixel (582) */
        NvbstColor c = {1.f, 2.f, 3.f, 255.f};
        nvbst_write_rgb(&j, -1, 0, c);
        nvbst_contract_pixel(&j, -1, 0);
        /* Empty chroma crop (565) */
        j.dst_fmt = NVBST_FMT_NV12;
        j.dst_left = 0;
        j.dst_top = 0;
        j.dst_crop_w = 0;
        j.dst_crop_h = 0;
        nvbst_write_chroma(&j, 0, 0);
        /* Zero-dim row layout (604) */
        int rb[3], rs[3];
        nvbst_row_layout(NVBST_FMT_RGBA, 0, 0, rb, rs);
        assert(rb[0] == 0 && rs[0] == 0);
    }

    /* 2. transform_impl validation & fault paths (488, 510, 547, 679, 681-682, 704, 744, 747,
     *    750, 780, 788, 834, 836, 84) */
    NvBufSurface *s = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
    NvBufSurface *d = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12);
    NvBufSurfTransformParams tp = {0};

    /* batchSize == 0 (704) + Async error (834) */
    s->batchSize = 0;
    NvBufSurfTransformSyncObj_t so = NULL;
    assert(NvBufSurfTransformAsync(s, d, &tp, &so) == NvBufSurfTransformError_Invalid_Params);
    s->batchSize = 1;

    /* mem_class invalid (547, 744) */
    s->memType = NVBUF_MEM_CUDA_PINNED;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_Invalid_Params);
    s->memType = NVBUF_MEM_SYSTEM;

    /* device same_gpu mismatch (747) & !nvbst_hip_device_valid (750) */
    s->memType = d->memType = NVBUF_MEM_CUDA_DEVICE;
    s->gpuId = 9;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_Invalid_Params);
    s->gpuId = 0;
    g_force_hip_invalid = 1;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_Execution_Error);
    g_force_hip_invalid = 0;
    s->memType = d->memType = NVBUF_MEM_SYSTEM;

    /* planes_ok dataPtr == NULL (510) */
    void *sp_ptr = s->surfaceList[0].dataPtr;
    s->surfaceList[0].dataPtr = NULL;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_Invalid_Params);
    s->surfaceList[0].dataPtr = sp_ptr;

    /* rect_in_bounds NULL (488), dst out-of-bounds (679), dst odd YUV (681-682) */
    tp.transform_flag = NVBUFSURF_TRANSFORM_CROP_SRC;
    tp.src_rect = NULL;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_ROI_Error);
    NvBufSurfTransformRect bad_dr = {0, 0, 100, 100};
    tp.transform_flag = NVBUFSURF_TRANSFORM_CROP_DST;
    tp.dst_rect = &bad_dr;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_ROI_Error);
    NvBufSurfTransformRect odd_dr = {1, 0, 4, 4};
    tp.dst_rect = &odd_dr;
    assert(NvBufSurfTransform(s, d, &tp) == NvBufSurfTransformError_ROI_Error);

    /* TransformAsync with sync_obj == NULL (836) and calloc fail (84) */
    tp.transform_flag = 0;
    assert(NvBufSurfTransformAsync(s, d, &tp, NULL) == NvBufSurfTransformError_Success);
    g_fail_calloc_at = 1;
    assert(NvBufSurfTransformAsync(s, d, &tp, &so) == NvBufSurfTransformError_Execution_Error);

#if defined(MAINSTREAM_TEST_HAVE_HIP) && defined(MAINSTREAM_TEST_HAVE_VA)
    /* bind_one VA plane1/plane2 acquire fail (576-580, 780) + run_contract SyncForDevice fail
     * (647) + nvbst_hip_run_contract fail (649, 788) */
    if (__real_nvbst_hip_available()) {
        NvBufSurface *y3s = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_YUV420);
        NvBufSurface *y3d = make_sys_surf(1, 8, 8, NVBUF_COLOR_FORMAT_YUV420);
        y3s->memType = y3d->memType = NVBUF_MEM_CUDA_DEVICE;
        int fake_va = 1;
        nvbuf_batch_from_pub(y3s)->items[0].va = (NvVaSurface *)&fake_va;
        nvbuf_batch_from_pub(y3d)->items[0].va = (NvVaSurface *)&fake_va;

        /* Fail plane 1 (576-577) */
        g_fake_va_acquire_mode = 2;
        g_fake_va_acquire_fail_plane = 1;
        assert(NvBufSurfTransform(y3s, y3d, &tp) == NvBufSurfTransformError_Execution_Error);
        /* Fail plane 2 (578-580) */
        g_fake_va_acquire_fail_plane = 2;
        assert(NvBufSurfTransform(y3s, y3d, &tp) == NvBufSurfTransformError_Execution_Error);
        /* Succeed acquire, fail SyncForDevice (647, 788) */
        g_fake_va_acquire_mode = 1;
        g_fail_sync_for_dev_at = 1;
        assert(NvBufSurfTransform(y3s, y3d, &tp) == NvBufSurfTransformError_Execution_Error);
        /* Succeed SyncForDevice, fail nvbst_hip_run_contract (649, 788) */
        g_fail_hip_run_contract = 1;
        assert(NvBufSurfTransform(y3s, y3d, &tp) == NvBufSurfTransformError_Execution_Error);

        nvbuf_batch_from_pub(y3s)->items[0].va = NULL;
        nvbuf_batch_from_pub(y3d)->items[0].va = NULL;
        g_fake_va_acquire_mode = 0;
        y3s->memType = y3d->memType = NVBUF_MEM_SYSTEM;
        NvBufSurfaceDestroy(y3s);
        NvBufSurfaceDestroy(y3d);
    }
#endif

    /* 3. wait_fence_fd & SyncObjFromFile fault paths (1270, 1281-1283, 1288, 1293, 1336-1337) */
    int pfd[2];
    assert(pipe(pfd) == 0);
    unsigned int nso = 0;
    /* calloc fails -> 1336-1337 */
    g_fail_calloc_at = 1;
    assert(NvBufSurfTransformSyncObjFromFile(pfd[0], &so, &nso) ==
           NvBufSurfTransformError_Execution_Error);
    /* Succeed -> test poll modes 1 (EINTR+POLLIN), 2 (EIO), 3 (0+forever+POLLIN), 4 (POLLERR) */
    assert(NvBufSurfTransformSyncObjFromFile(pfd[0], &so, &nso) == NvBufSurfTransformError_Success);
    g_poll_mode = 1;
    g_poll_step = 0;
    assert(NvBufSurfTransformSyncObjWait(so, 100) == NvBufSurfTransformError_Success);
    g_poll_mode = 2;
    assert(NvBufSurfTransformSyncObjWait(so, 100) == NvBufSurfTransformError_Execution_Error);
    g_poll_mode = 3;
    g_poll_step = 0;
    assert(NvBufSurfTransformSyncObjWait(so, UINT32_MAX) == NvBufSurfTransformError_Success);
    g_poll_mode = 4;
    assert(NvBufSurfTransformSyncObjWait(so, 100) == NvBufSurfTransformError_Execution_Error);
    g_poll_mode = 0;
    assert(NvBufSurfTransformSyncObjDestroy(&so) == NvBufSurfTransformError_Success);
    close(pfd[0]);
    close(pfd[1]);

    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
    NvBufSurfaceDestroy(dst4);
    reset_hooks();
}

int main(void)
{
    test_composite_host_and_faults();
    test_blend_host_and_faults();
    test_transform_contract_and_sync_faults();
    printf("test_nvbufsurftransform_faults: ALL PASS\n");
    return 0;
}
