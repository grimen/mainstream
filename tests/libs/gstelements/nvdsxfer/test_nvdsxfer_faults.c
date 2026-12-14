/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for src/libs/gstelements/nvdsxfer:
 * plugin.c, gstnvdsxfer.c, and xfer_copy.c.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsxfer.h"
#include "nvbufsurface.h"

#ifdef MAINSTREAM_TEST_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

/* ---- Linker --wrap hooks ---- */

static int g_fail_surf_create_at = 0;
static int g_fail_vframe_map_at = 0;
static int g_fail_buf_map_at = 0;
static int g_fail_surf_map_at = 0;
static int g_fake_surf_map_null = 0;

#ifdef MAINSTREAM_TEST_HAVE_HIP
static int g_hip_sim = 0; /* 1=simulate HIP APIs without touching GPU */
static int g_fail_get_dev_cnt = 0;
static int g_fail_set_dev_at = 0;
static int g_fail_can_peer = 0;
static int g_fail_enable_peer = 0;
static int g_fail_hip_malloc_at = 0;
static int g_fail_hip_host_malloc_at = 0;
static int g_fail_hip_memcpy_at = 0;
static int g_fail_hip_peer_at = 0;
static int g_fail_map_cuda_at = 0;
static int g_fake_map_cuda_mode = 0; /* 1=valid fake ptr, 2=NULL ptr on call N */
static int g_fake_map_cuda_null_at = 0;
static uint8_t g_fake_cuda_buf[2][4096];
#endif

static void reset_hooks(void)
{
    g_fail_surf_create_at = 0;
    g_fail_vframe_map_at = 0;
    g_fail_buf_map_at = 0;
    g_fail_surf_map_at = 0;
    g_fake_surf_map_null = 0;
#ifdef MAINSTREAM_TEST_HAVE_HIP
    g_hip_sim = 0;
    g_fail_get_dev_cnt = 0;
    g_fail_set_dev_at = 0;
    g_fail_can_peer = 0;
    g_fail_enable_peer = 0;
    g_fail_hip_malloc_at = 0;
    g_fail_hip_host_malloc_at = 0;
    g_fail_hip_memcpy_at = 0;
    g_fail_hip_peer_at = 0;
    g_fail_map_cuda_at = 0;
    g_fake_map_cuda_mode = 0;
    g_fake_map_cuda_null_at = 0;
#endif
}

extern int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                                     NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_fail_surf_create_at > 0 && --g_fail_surf_create_at == 0)
        return -1;
    return __real_NvBufSurfaceCreate(surf, batchSize, params);
}

extern gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                           GstBuffer *buffer, GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                    GstBuffer *buffer, GstMapFlags flags)
{
    if (g_fail_vframe_map_at > 0 && --g_fail_vframe_map_at == 0)
        return FALSE;
    return __real_gst_video_frame_map(frame, info, buffer, flags);
}

extern gboolean __real_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buf_map_at > 0 && --g_fail_buf_map_at == 0)
        return FALSE;
    return __real_gst_buffer_map(buffer, info, flags);
}

extern int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane,
                                  NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map_at > 0 && --g_fail_surf_map_at == 0)
        return -1;
    if (g_fake_surf_map_null)
        return 0;
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

extern int __real_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane)
{
#ifdef MAINSTREAM_TEST_HAVE_HIP
    if (g_hip_sim)
        return 0;
#endif
    return __real_NvBufSurfaceSyncForDevice(surf, index, plane);
}

#ifdef MAINSTREAM_TEST_HAVE_HIP
extern hipError_t __real_hipGetDeviceCount(int *count);
hipError_t __wrap_hipGetDeviceCount(int *count)
{
    if (g_fail_get_dev_cnt > 0 && --g_fail_get_dev_cnt == 0)
        return hipErrorNoDevice;
    if (g_hip_sim) {
        *count = 2;
        return hipSuccess;
    }
    return __real_hipGetDeviceCount(count);
}

extern hipError_t __real_hipSetDevice(int deviceId);
hipError_t __wrap_hipSetDevice(int deviceId)
{
    if (g_fail_set_dev_at > 0 && --g_fail_set_dev_at == 0)
        return hipErrorInvalidDevice;
    if (g_hip_sim)
        return hipSuccess;
    return __real_hipSetDevice(deviceId);
}

extern hipError_t __real_hipDeviceCanAccessPeer(int *canAccessPeer, int deviceId, int peerDeviceId);
hipError_t __wrap_hipDeviceCanAccessPeer(int *canAccessPeer, int deviceId, int peerDeviceId)
{
    if (g_fail_can_peer) {
        *canAccessPeer = 0;
        return hipSuccess;
    }
    if (g_hip_sim) {
        *canAccessPeer = 1;
        return hipSuccess;
    }
    return __real_hipDeviceCanAccessPeer(canAccessPeer, deviceId, peerDeviceId);
}

extern hipError_t __real_hipDeviceEnablePeerAccess(int peerDeviceId, unsigned int flags);
hipError_t __wrap_hipDeviceEnablePeerAccess(int peerDeviceId, unsigned int flags)
{
    if (g_fail_enable_peer)
        return hipErrorInvalidDevice;
    if (g_hip_sim)
        return hipSuccess;
    return __real_hipDeviceEnablePeerAccess(peerDeviceId, flags);
}

extern hipError_t __real_hipMalloc(void **ptr, size_t size);
hipError_t __wrap_hipMalloc(void **ptr, size_t size)
{
    if (g_fail_hip_malloc_at > 0 && --g_fail_hip_malloc_at == 0)
        return hipErrorOutOfMemory;
    if (g_hip_sim) {
        *ptr = calloc(1, size ? size : 1);
        return *ptr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipMalloc(ptr, size);
}

extern hipError_t __real_hipFree(void *ptr);
hipError_t __wrap_hipFree(void *ptr)
{
    if (g_hip_sim) {
        free(ptr);
        return hipSuccess;
    }
    return __real_hipFree(ptr);
}

extern hipError_t __real_hipHostMalloc(void **ptr, size_t size, unsigned int flags);
hipError_t __wrap_hipHostMalloc(void **ptr, size_t size, unsigned int flags)
{
    if (g_fail_hip_host_malloc_at > 0 && --g_fail_hip_host_malloc_at == 0)
        return hipErrorOutOfMemory;
    if (g_hip_sim) {
        *ptr = calloc(1, size ? size : 1);
        return *ptr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipHostMalloc(ptr, size, flags);
}

extern hipError_t __real_hipHostFree(void *ptr);
hipError_t __wrap_hipHostFree(void *ptr)
{
    if (g_hip_sim) {
        free(ptr);
        return hipSuccess;
    }
    return __real_hipHostFree(ptr);
}

extern hipError_t __real_hipMemcpy(void *dst, const void *src, size_t sizeBytes,
                                   hipMemcpyKind kind);
hipError_t __wrap_hipMemcpy(void *dst, const void *src, size_t sizeBytes, hipMemcpyKind kind)
{
    if (g_fail_hip_memcpy_at > 0 && --g_fail_hip_memcpy_at == 0)
        return hipErrorInvalidValue;
    if (g_hip_sim) {
        if (dst && src && sizeBytes)
            memcpy(dst, src, sizeBytes);
        return hipSuccess;
    }
    return __real_hipMemcpy(dst, src, sizeBytes, kind);
}

extern hipError_t __real_hipMemcpyPeer(void *dst, int dstDeviceId, const void *src, int srcDeviceId,
                                       size_t sizeBytes);
hipError_t __wrap_hipMemcpyPeer(void *dst, int dstDeviceId, const void *src, int srcDeviceId,
                                size_t sizeBytes)
{
    if (g_fail_hip_peer_at > 0 && --g_fail_hip_peer_at == 0)
        return hipErrorInvalidValue;
    if (g_hip_sim) {
        if (dst && src && sizeBytes)
            memcpy(dst, src, sizeBytes);
        return hipSuccess;
    }
    return __real_hipMemcpyPeer(dst, dstDeviceId, src, srcDeviceId, sizeBytes);
}

extern hipError_t __real_hipDeviceSynchronize(void);
hipError_t __wrap_hipDeviceSynchronize(void)
{
    if (g_hip_sim)
        return hipSuccess;
    return __real_hipDeviceSynchronize();
}

extern int __real_NvBufSurfaceMapCudaBuffer(NvBufSurface *surf, int index);
int __wrap_NvBufSurfaceMapCudaBuffer(NvBufSurface *surf, int index)
{
    if (g_fail_map_cuda_at > 0 && --g_fail_map_cuda_at == 0)
        return -1;
    if (g_fake_map_cuda_mode > 0) {
        if (g_fake_map_cuda_mode == 2 && g_fake_map_cuda_null_at > 0 &&
            --g_fake_map_cuda_null_at == 0) {
            surf->surfaceList[index].mappedAddr.cudaPtr = NULL;
        }
        else {
            static int slot = 0;
            surf->surfaceList[index].mappedAddr.cudaPtr = g_fake_cuda_buf[slot++ & 1];
        }
        return 0;
    }
    return __real_NvBufSurfaceMapCudaBuffer(surf, index);
}

extern int __real_NvBufSurfaceUnMapCudaBuffer(NvBufSurface *surf, int index);
int __wrap_NvBufSurfaceUnMapCudaBuffer(NvBufSurface *surf, int index)
{
    if (g_fake_map_cuda_mode > 0) {
        surf->surfaceList[index].mappedAddr.cudaPtr = NULL;
        return 0;
    }
    return __real_NvBufSurfaceUnMapCudaBuffer(surf, index);
}
#endif

/* ---- 1. plugin.c ---- */

static void test_plugin_so_load(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(XFER_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen(%s) failed: %s\n", XFER_PLUGIN_SO, dlerror());
            exit(2);
        }
        typedef const GstPluginDesc *(*GetDescFn)(void);
        typedef void (*RegFn)(void);
        GetDescFn get_desc = (GetDescFn)dlsym(h, "gst_plugin_nvdsxfer_get_desc");
        RegFn reg_fn = (RegFn)dlsym(h, "gst_plugin_nvdsxfer_register");
        assert(get_desc && get_desc()->name);
        assert(reg_fn);
        reg_fn();
        dlclose(h);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static NvBufSurface *make_sys_surf(guint w, guint h, NvBufSurfaceColorFormat fmt)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = {0};
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    assert(NvBufSurfaceCreate(&s, 1, &p) == 0);
    s->numFilled = 1;
    return s;
}

/* ---- 2. gstnvdsxfer.c faults ---- */

static void test_gstnvdsxfer_faults(void)
{
    reset_hooks();
    GstElement *el = gst_element_factory_make("nvdsxfer", "xf_f");
    assert(el != NULL);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);

    /* Property clamping (162, 164) + invalid prop IDs (171-172, 195-196) */
    GParamSpec *pool_ps = g_object_class_find_property(oc, "buffer-pool-size");
    assert(pool_ps != NULL);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 1);
    oc->set_property(G_OBJECT(el), 4, &v, pool_ps); /* PROP_BUFFER_POOL_SIZE: v<2 -> 162 */
    g_value_set_uint(&v, 32);
    oc->set_property(G_OBJECT(el), 4, &v, pool_ps);    /* v>16 -> 164 */
    oc->set_property(G_OBJECT(el), 9999, &v, pool_ps); /* 171-172 */
    oc->get_property(G_OBJECT(el), 9999, &v, pool_ps); /* 195-196 */
    g_value_unset(&v);

    /* set_caps invalid incaps (204) & invalid outcaps (206), transform_size NULL (225) */
    GstCaps *bad = gst_caps_new_empty_simple("audio/x-raw");
    GstCaps *rgba16 = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width",
                                          G_TYPE_INT, 16, "height", G_TYPE_INT, 16, NULL);
    GstCaps *rgba32 = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width",
                                          G_TYPE_INT, 32, "height", G_TYPE_INT, 16, NULL);
    GstCaps *gray = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "GRAY8", "width",
                                        G_TYPE_INT, 16, "height", G_TYPE_INT, 16, NULL);
    assert(!btc->set_caps(GST_BASE_TRANSFORM(el), bad, rgba16)); /* 204 */
    assert(!btc->set_caps(GST_BASE_TRANSFORM(el), rgba16, bad)); /* 206 */
    gsize osz = 0;
    assert(!btc->transform_size(GST_BASE_TRANSFORM(el), GST_PAD_SINK, rgba16, 64, NULL, &osz));

    /* nv_fmt_from_gst default (87-88): set_caps GRAY8 -> transform returns ERROR */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), gray, gray));
    GstBuffer *gb1 = gst_buffer_new_allocate(NULL, 16 * 16, NULL);
    GstBuffer *gb2 = gst_buffer_new_allocate(NULL, 16 * 16, NULL);
    assert(btc->transform(GST_BASE_TRANSFORM(el), gb1, gb2) == GST_FLOW_ERROR);
    gst_buffer_unref(gb1);
    gst_buffer_unref(gb2);

    /* create_dest fallback to SYSTEM (138), outbuf map fail (280-282), w > ds clamp (296) */
    assert(btc->set_caps(GST_BASE_TRANSFORM(el), rgba32, rgba16));
    GstBuffer *in32 = gst_buffer_new_allocate(NULL, 32 * 16 * 4, NULL);
    GstBuffer *out16 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    /* outbuf map fail (280-282) + create_dest fallback to SYSTEM (138) */
    g_fail_surf_create_at = 1;
    g_fail_vframe_map_at = 2; /* 1st=inbuf ok, 2nd=outbuf fails */
    assert(btc->transform(GST_BASE_TRANSFORM(el), in32, out16) == GST_FLOW_ERROR);
    reset_hooks();
    /* w > ds clamp (296) -> succeeds */
    assert(btc->transform(GST_BASE_TRANSFORM(el), in32, out16) == GST_FLOW_OK);
    gst_buffer_unref(in32);
    gst_buffer_unref(out16);

    gst_caps_unref(bad);
    gst_caps_unref(rgba16);
    gst_caps_unref(rgba32);
    gst_caps_unref(gray);
    gst_object_unref(el);
    reset_hooks();
}

/* ---- 3. xfer_copy.c faults ---- */

static void test_xfer_copy_faults(void)
{
    reset_hooks();

    /* peek_surface gst_buffer_map fail (91) */
    GstBuffer *mb = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
    g_fail_buf_map_at = 1;
    assert(gst_nv_xfer_peek_surface(mb) == NULL);
    gst_buffer_unref(mb);

    /* copy_planes_host NULL mappedAddr (126-128) */
    NvBufSurface *s = make_sys_surf(8, 8, NVBUF_COLOR_FORMAT_NV12);
    NvBufSurface *d = make_sys_surf(8, 8, NVBUF_COLOR_FORMAT_NV12);
#ifdef MAINSTREAM_TEST_HAVE_HIP
    g_fail_get_dev_cnt = 1;
    assert(gst_nv_xfer_hip_device_count() == 0); /* 36 */
    g_fail_get_dev_cnt = 1;                      /* skip HIP path so copy_planes_host runs */
#endif
    g_fake_surf_map_null = 1;
    assert(!gst_nv_xfer_copy_surface(s, d, -1)); /* 126-128 */
    reset_hooks();

#ifdef MAINSTREAM_TEST_HAVE_HIP
    /* Simulated HIP paths covering ALL of xfer_copy.c: 170-237, 245-298, 300-392, 428-430 */
    g_hip_sim = 1;
    g_fake_map_cuda_mode = 1;

    /* 1. D2D same device: set_device fail (187), memcpy fail (189), pitch mismatch ok & fail
     *    (247-253, 345-347) */
    s->memType = NVBUF_MEM_CUDA_DEVICE;
    d->memType = NVBUF_MEM_CUDA_DEVICE;
    s->gpuId = 0;
    d->gpuId = 0;

    /* copy_planes_host chroma fail (314) */
    g_fail_surf_map_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    g_fail_surf_map_at = 0;

    /* copy_one_hip: src hipSetDevice fail (318), MapCuda src fail (320), dst hipSetDevice fail
     * (325-327), MapCuda dst fail (330-332) */
    g_fail_set_dev_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 318 */
    g_fail_map_cuda_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 320 */
    g_fail_set_dev_at = 2;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 325-327 */
    g_fail_map_cuda_at = 2;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 330-332 */

    /* copy_one_hip: cudaPtr == NULL for src (388, 390) */
    g_fake_map_cuda_mode = 2;
    g_fake_map_cuda_null_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 388, 390 */
    g_fake_map_cuda_mode = 1;

    /* hip_copy_bytes same-device: hipSetDevice fail (187) & hipMemcpy fail (189) -> 345-347 */
    g_fail_set_dev_at = 3; /* 1=src, 2=dst, 3=hip_copy_bytes */
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    g_fail_hip_memcpy_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);

    /* hip_copy_plane row-by-row (spitch != dpitch): ok (247-253) & fail (251) */
    uint32_t orig_sp = s->surfaceList[0].planeParams.pitch[0];
    s->surfaceList[0].planeParams.pitch[0] = orig_sp + 16;
    assert(gst_nv_xfer_copy_surface(s, d, -1)); /* 247-253 ok */
    g_fail_hip_memcpy_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 251 fail */
    s->surfaceList[0].planeParams.pitch[0] = orig_sp;

    /* 2. Cross-device P2P (src_dev=0, dst_dev=1): */
    s->gpuId = 0;
    d->gpuId = 1;
    /* p2p_gpu_id mismatch (200) + returns FALSE at 429-430 */
    assert(!gst_nv_xfer_copy_surface(s, d, 1));
    /* hipSetDevice(src_dev) fail in hip_copy_bytes (197) */
    g_fail_set_dev_at = 3;
    assert(!gst_nv_xfer_copy_surface(s, d, 0));
    /* hip_enable_peer: can_peer==0 (171), set_dev fail (173), enable_peer fail (175) */
    g_fail_can_peer = 1;
    assert(!gst_nv_xfer_copy_surface(s, d, 0));
    g_fail_can_peer = 0;
    g_fail_set_dev_at = 4; /* 1=src, 2=dst, 3=hip_copy_bytes, 4=hip_enable_peer */
    assert(!gst_nv_xfer_copy_surface(s, d, 0));
    g_fail_enable_peer = 1;
    assert(!gst_nv_xfer_copy_surface(s, d, 0));
    g_fail_enable_peer = 0;
    /* P2P hipMalloc sdev fail (204), hipMemcpyPeer fail (210), full P2P success (201-212) */
    g_fail_hip_malloc_at = 1;
    assert(!gst_nv_xfer_copy_surface(s, d, 0));
    g_fail_hip_peer_at = 1;
    assert(!gst_nv_xfer_copy_surface(s, d, 0));
    assert(gst_nv_xfer_copy_surface(s, d, 0));

    /* 3. Cross-device host-staging (p2p_gpu_id = -1): 214-222, 235 */
    g_fail_hip_host_malloc_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1); /* 216 fail */
    g_fail_hip_memcpy_at = 2;                 /* 1=D2H ok, 2=H2D fail -> 221, 235 */
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    assert(gst_nv_xfer_copy_surface(s, d, -1)); /* 214-222, 235 ok */

    /* 4. D2H (src_devmem=1, dst_devmem=0): 278-298, 355-369 */
    s->memType = NVBUF_MEM_CUDA_DEVICE;
    d->memType = NVBUF_MEM_SYSTEM;
    s->gpuId = 0;
    /* NvBufSurfaceMap(dst) fail (356-358) */
    g_fail_surf_map_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    /* hip_copy_to_host: hipSetDevice fail (282-283, 362-364) */
    g_fail_set_dev_at = 2; /* 1=copy_one_hip, 2=hip_copy_to_host */
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    /* hip_copy_to_host spitch==dpitch: fail (285-286) & ok (287-288, 366-368) */
    g_fail_hip_memcpy_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    assert(gst_nv_xfer_copy_surface(s, d, -1));
    /* hip_copy_to_host spitch!=dpitch: fail (293-294) & ok (290-297) */
    s->surfaceList[0].planeParams.pitch[0] = orig_sp + 16;
    g_fail_hip_memcpy_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    assert(gst_nv_xfer_copy_surface(s, d, -1));
    s->surfaceList[0].planeParams.pitch[0] = orig_sp;

    /* 5. H2D (src_devmem=0, dst_devmem=1): 256-276, 370-386 */
    s->memType = NVBUF_MEM_SYSTEM;
    d->memType = NVBUF_MEM_CUDA_DEVICE;
    d->gpuId = 0;
    /* NvBufSurfaceMap(src) fail (372-373) */
    g_fail_surf_map_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    /* hip_copy_from_host: hipSetDevice fail (261, 377-379) */
    g_fail_set_dev_at = 2;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    /* hip_copy_from_host spitch==dpitch: fail (263-264) & ok (265-266) */
    g_fail_hip_memcpy_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    assert(gst_nv_xfer_copy_surface(s, d, -1));
    /* hip_copy_from_host spitch!=dpitch: fail (272) & ok (268-275) */
    s->surfaceList[0].planeParams.pitch[0] = orig_sp + 16;
    g_fail_hip_memcpy_at = 1;
    (void)gst_nv_xfer_copy_surface(s, d, -1);
    assert(gst_nv_xfer_copy_surface(s, d, -1));
    s->surfaceList[0].planeParams.pitch[0] = orig_sp;

    s->memType = NVBUF_MEM_SYSTEM;
    d->memType = NVBUF_MEM_SYSTEM;
#endif

    NvBufSurfaceDestroy(s);
    NvBufSurfaceDestroy(d);
    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_so_load();

    gst_init(&argc, &argv);
    assert(gst_nvdsxfer_register(NULL));
    test_gstnvdsxfer_faults();
    test_xfer_copy_faults();

    printf("test_nvdsxfer_faults: ALL PASS\n");
    return 0;
}
