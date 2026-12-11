/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvBufSurface copy: HIP D2D / hipMemcpyPeer when both sides are
 * CUDA_DEVICE; host Map memcpy otherwise. Host↔device uses hipMemcpy
 * H2D/D2H. InfiniBand is not involved.
 */
#include "gstnvdsxfer.h"

#include <string.h>

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

static guint64 g_d2d;
static guint64 g_peer;
static guint64 g_h2d;
static guint64 g_d2h;

gboolean gst_nv_xfer_hip_available(void)
{
#ifdef MAINSTREAM_HAVE_HIP
    int n = 0;
    return hipGetDeviceCount(&n) == hipSuccess && n > 0;
#else
    return FALSE;
#endif
}

int gst_nv_xfer_hip_device_count(void)
{
#ifdef MAINSTREAM_HAVE_HIP
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n;
#else
    return 0;
#endif
}

guint64 gst_nv_xfer_d2d_count(void)
{
    return g_d2d;
}

guint64 gst_nv_xfer_peer_count(void)
{
    return g_peer;
}

guint64 gst_nv_xfer_h2d_count(void)
{
    return g_h2d;
}

guint64 gst_nv_xfer_d2h_count(void)
{
    return g_d2h;
}

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void nvbuf_qdata_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

NvBufSurface *gst_nv_xfer_peek_surface(GstBuffer *buf)
{
    NvBufSurface *s;
    if (!buf)
        return NULL;
    s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (s)
        return s;
    if (gst_buffer_n_memory(buf) != 1)
        return NULL;
    {
        GstMemory *mem = gst_buffer_peek_memory(buf, 0);
        gsize sz = mem ? gst_memory_get_sizes(mem, NULL, NULL) : 0;
        GstMapInfo map = GST_MAP_INFO_INIT;
        if (sz != sizeof(NvBufSurface))
            return NULL;
        if (!gst_buffer_map(buf, &map, GST_MAP_READ))
            return NULL;
        s = (map.size == sizeof(NvBufSurface)) ? (NvBufSurface *)map.data : NULL;
        gst_buffer_unmap(buf, &map);
    }
    return s;
}

void gst_nv_xfer_attach_surface(GstBuffer *buf, NvBufSurface *surf)
{
    if (!buf)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), surf,
                              surf ? nvbuf_qdata_free : NULL);
}

G_GNUC_UNUSED static int copy_planes_host(NvBufSurface *src, NvBufSurface *dst, uint32_t idx,
                                          uint32_t plane0)
{
    NvBufSurfaceParams *a, *b;
    uint32_t p, y, n, rows, bytes;
    a = &src->surfaceList[idx];
    b = &dst->surfaceList[idx];
    n = a->planeParams.num_planes < b->planeParams.num_planes ? a->planeParams.num_planes
                                                              : b->planeParams.num_planes;
    /* Map only the planes we copy. Mapping dest plane 0 after a HIP Y
     * write would let SyncForDevice clobber device Y with a stale CPU
     * view (zeros on a fresh dest). */
    for (p = plane0; p < n; p++) {
        if (NvBufSurfaceMap(src, (int)idx, (int)p, NVBUF_MAP_READ) != 0)
            return 0;
        if (NvBufSurfaceMap(dst, (int)idx, (int)p, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceUnMap(src, (int)idx, (int)p);
            return 0;
        }
        if (!a->mappedAddr.addr[p] || !b->mappedAddr.addr[p]) {
            NvBufSurfaceUnMap(src, (int)idx, (int)p);
            NvBufSurfaceUnMap(dst, (int)idx, (int)p);
            return 0;
        }
        rows = a->planeParams.height[p] < b->planeParams.height[p] ? a->planeParams.height[p]
                                                                   : b->planeParams.height[p];
        bytes = a->planeParams.width[p] * a->planeParams.bytesPerPix[p];
        if (bytes > b->planeParams.pitch[p])
            bytes = b->planeParams.pitch[p];
        for (y = 0; y < rows; y++)
            memcpy((uint8_t *)b->mappedAddr.addr[p] + y * b->planeParams.pitch[p],
                   (uint8_t *)a->mappedAddr.addr[p] + y * a->planeParams.pitch[p], bytes);
        NvBufSurfaceUnMap(src, (int)idx, (int)p);
        NvBufSurfaceUnMap(dst, (int)idx, (int)p);
    }
    return NvBufSurfaceSyncForDevice(dst, (int)idx, -1) == 0;
}

static int same_surface_shape(const NvBufSurfaceParams *a, const NvBufSurfaceParams *b)
{
    const NvBufSurfacePlaneParams *ap = &a->planeParams;
    const NvBufSurfacePlaneParams *bp = &b->planeParams;
    uint32_t p;
    if (a->width != b->width || a->height != b->height || a->colorFormat != b->colorFormat ||
        a->layout != NVBUF_LAYOUT_PITCH || b->layout != NVBUF_LAYOUT_PITCH || ap->num_planes == 0 ||
        ap->num_planes > NVBUF_MAX_PLANES || ap->num_planes != bp->num_planes)
        return 0;
    for (p = 0; p < ap->num_planes; p++) {
        uint64_t bytes = (uint64_t)ap->width[p] * ap->bytesPerPix[p];
        if (ap->width[p] != bp->width[p] || ap->height[p] != bp->height[p] ||
            ap->bytesPerPix[p] != bp->bytesPerPix[p] || bytes == 0 || bytes > ap->pitch[p] ||
            bytes > bp->pitch[p])
            return 0;
    }
    return 1;
}

#ifdef MAINSTREAM_HAVE_HIP
static int hip_enable_peer(int dst_dev, int src_dev)
{
    int can = 0;
    hipError_t e;
    if (dst_dev == src_dev)
        return 1;
    if (hipDeviceCanAccessPeer(&can, dst_dev, src_dev) != hipSuccess || !can)
        return 0;
    if (hipSetDevice(dst_dev) != hipSuccess)
        return 0;
    e = hipDeviceEnablePeerAccess(src_dev, 0);
    return e == hipSuccess || e == hipErrorPeerAccessAlreadyEnabled;
}

static int hip_copy_bytes(void *dst, int dst_dev, const void *src, int src_dev, size_t n,
                          gint p2p_gpu_id)
{
    void *host = NULL, *sdev = NULL, *ddev = NULL;
    int ok = 0;
    if (n == 0)
        return 1;
    if (src_dev == dst_dev) {
        if (hipSetDevice(dst_dev) != hipSuccess)
            return 0;
        if (hipMemcpy(dst, src, n, hipMemcpyDeviceToDevice) != hipSuccess)
            return 0;
        g_d2d++;
        return 1;
    }
    /* Imported dmabuf HIP pointers page-fault under hipMemcpyPeer. Stage
     * through hipMalloc on each GPU, then copy the peer result into the
     * destination allocation. With P2P disabled, use host staging. */
    if (hipSetDevice(src_dev) != hipSuccess)
        return 0;
    if (p2p_gpu_id >= 0) {
        if (p2p_gpu_id != src_dev || !hip_enable_peer(dst_dev, src_dev))
            goto out;
        if (hipSetDevice(src_dev) != hipSuccess || hipMalloc(&sdev, n) != hipSuccess ||
            hipMemcpy(sdev, src, n, hipMemcpyDeviceToDevice) != hipSuccess ||
            hipDeviceSynchronize() != hipSuccess)
            goto out;
        if (hipSetDevice(dst_dev) != hipSuccess || hipMalloc(&ddev, n) != hipSuccess ||
            hipMemcpyPeer(ddev, dst_dev, sdev, src_dev, n) != hipSuccess ||
            hipDeviceSynchronize() != hipSuccess ||
            hipMemcpy(dst, ddev, n, hipMemcpyDeviceToDevice) != hipSuccess ||
            hipDeviceSynchronize() != hipSuccess)
            goto out;
        g_peer++;
    }
    else {
        if (hipHostMalloc(&host, n, hipHostMallocDefault) != hipSuccess ||
            hipMemcpy(host, src, n, hipMemcpyDeviceToHost) != hipSuccess)
            goto out;
        g_d2h++;
        if (hipSetDevice(dst_dev) != hipSuccess ||
            hipMemcpy(dst, host, n, hipMemcpyHostToDevice) != hipSuccess ||
            hipDeviceSynchronize() != hipSuccess)
            goto out;
        g_h2d++;
    }
    ok = 1;
out:
    if (ddev) {
        hipSetDevice(dst_dev);
        hipFree(ddev);
    }
    if (sdev) {
        hipSetDevice(src_dev);
        hipFree(sdev);
    }
    if (host)
        hipHostFree(host);
    return ok;
}

static int hip_copy_plane(void *dst, int dst_dev, uint32_t dpitch, const void *src, int src_dev,
                          uint32_t spitch, uint32_t width_bytes, uint32_t height, gint p2p_gpu_id)
{
    uint32_t y;
    if (!dst || !src || width_bytes == 0 || height == 0)
        return 0;
    if (spitch == dpitch && spitch >= width_bytes)
        return hip_copy_bytes(dst, dst_dev, src, src_dev, (size_t)dpitch * height, p2p_gpu_id);
    for (y = 0; y < height; y++) {
        if (!hip_copy_bytes((uint8_t *)dst + (size_t)y * dpitch, dst_dev,
                            (const uint8_t *)src + (size_t)y * spitch, src_dev, width_bytes,
                            p2p_gpu_id))
            return 0;
    }
    return 1;
}

static int hip_copy_from_host(void *dst, int dst_dev, const void *src, uint32_t dpitch,
                              uint32_t spitch, uint32_t width_bytes, uint32_t height)
{
    uint32_t y;
    if (hipSetDevice(dst_dev) != hipSuccess)
        return 0;
    if (spitch == dpitch && spitch >= width_bytes) {
        if (hipMemcpy(dst, src, (size_t)dpitch * height, hipMemcpyHostToDevice) != hipSuccess)
            return 0;
        g_h2d++;
        return 1;
    }
    for (y = 0; y < height; y++) {
        if (hipMemcpy((uint8_t *)dst + (size_t)y * dpitch,
                      (const uint8_t *)src + (size_t)y * spitch, width_bytes,
                      hipMemcpyHostToDevice) != hipSuccess)
            return 0;
        g_h2d++;
    }
    return 1;
}

static int hip_copy_to_host(void *dst, uint32_t dpitch, const void *src, int src_dev,
                            uint32_t spitch, uint32_t width_bytes, uint32_t height)
{
    uint32_t y;
    if (hipSetDevice(src_dev) != hipSuccess)
        return 0;
    if (spitch == dpitch && spitch >= width_bytes) {
        if (hipMemcpy(dst, src, (size_t)spitch * height, hipMemcpyDeviceToHost) != hipSuccess)
            return 0;
        g_d2h++;
        return 1;
    }
    for (y = 0; y < height; y++) {
        if (hipMemcpy((uint8_t *)dst + (size_t)y * dpitch,
                      (const uint8_t *)src + (size_t)y * spitch, width_bytes,
                      hipMemcpyDeviceToHost) != hipSuccess)
            return 0;
        g_d2h++;
    }
    return 1;
}

static int copy_one_hip(NvBufSurface *src, NvBufSurface *dst, uint32_t idx, gint p2p_gpu_id)
{
    NvBufSurfaceParams *a = &src->surfaceList[idx];
    NvBufSurfaceParams *b = &dst->surfaceList[idx];
    int src_dev = (int)src->gpuId;
    int dst_dev = (int)dst->gpuId;
    uint32_t wbytes, h;
    int src_devmem = src->memType == NVBUF_MEM_CUDA_DEVICE;
    int dst_devmem = dst->memType == NVBUF_MEM_CUDA_DEVICE;
    void *sp = NULL, *dp = NULL;

    /* VA mapping a chroma plane can refresh the whole underlying image from
     * its CPU view. Copy chroma first so the HIP luma write remains final. */
    if (src_devmem && dst_devmem && !copy_planes_host(src, dst, idx, 1))
        return 0;

    if (src_devmem) {
        if (hipSetDevice(src_dev) != hipSuccess)
            return 0;
        if (NvBufSurfaceMapCudaBuffer(src, (int)idx) != 0)
            return 0;
        sp = a->mappedAddr.cudaPtr;
    }
    if (dst_devmem) {
        if (hipSetDevice(dst_dev) != hipSuccess) {
            if (src_devmem)
                NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
            return 0;
        }
        if (NvBufSurfaceMapCudaBuffer(dst, (int)idx) != 0) {
            if (src_devmem)
                NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
            return 0;
        }
        dp = b->mappedAddr.cudaPtr;
    }
    wbytes = a->planeParams.width[0] * a->planeParams.bytesPerPix[0];
    h = a->planeParams.height[0] < b->planeParams.height[0] ? a->planeParams.height[0]
                                                            : b->planeParams.height[0];
    if (wbytes > b->planeParams.pitch[0])
        wbytes = b->planeParams.pitch[0];

    if (src_devmem && dst_devmem && sp && dp) {
        if (!hip_copy_plane(dp, dst_dev, b->planeParams.pitch[0], sp, src_dev,
                            a->planeParams.pitch[0], wbytes, h, p2p_gpu_id)) {
            NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
            NvBufSurfaceUnMapCudaBuffer(dst, (int)idx);
            return 0;
        }
        hipSetDevice(dst_dev);
        hipDeviceSynchronize();
        NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
        NvBufSurfaceUnMapCudaBuffer(dst, (int)idx);
        return 1;
    }
    if (src_devmem && !dst_devmem && sp) {
        if (NvBufSurfaceMap(dst, (int)idx, 0, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
            return 0;
        }
        if (!hip_copy_to_host(b->mappedAddr.addr[0], b->planeParams.pitch[0], sp, src_dev,
                              a->planeParams.pitch[0], wbytes, h)) {
            NvBufSurfaceUnMap(dst, (int)idx, 0);
            NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
            return 0;
        }
        NvBufSurfaceUnMap(dst, (int)idx, 0);
        NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
        return copy_planes_host(src, dst, idx, 1);
    }
    if (!src_devmem && dst_devmem && dp) {
        if (NvBufSurfaceMap(src, (int)idx, 0, NVBUF_MAP_READ) != 0) {
            NvBufSurfaceUnMapCudaBuffer(dst, (int)idx);
            return 0;
        }
        if (!hip_copy_from_host(dp, dst_dev, a->mappedAddr.addr[0], b->planeParams.pitch[0],
                                a->planeParams.pitch[0], wbytes, h)) {
            NvBufSurfaceUnMap(src, (int)idx, 0);
            NvBufSurfaceUnMapCudaBuffer(dst, (int)idx);
            return 0;
        }
        hipSetDevice(dst_dev);
        hipDeviceSynchronize();
        NvBufSurfaceUnMap(src, (int)idx, 0);
        NvBufSurfaceUnMapCudaBuffer(dst, (int)idx);
        return copy_planes_host(src, dst, idx, 1);
    }
    if (src_devmem)
        NvBufSurfaceUnMapCudaBuffer(src, (int)idx);
    if (dst_devmem)
        NvBufSurfaceUnMapCudaBuffer(dst, (int)idx);
    return 0;
}
#endif

gboolean gst_nv_xfer_copy_surface(NvBufSurface *src, NvBufSurface *dst, gint p2p_gpu_id)
{
    uint32_t n, i;
    (void)i;
    if (!src || !dst || src->batchSize == 0 || !src->surfaceList || !dst->surfaceList)
        return FALSE;
    /* numFilled is the number of valid buffers (nvbufsurface.h): an empty
     * batch copies nothing and leaves the destination empty. */
    n = src->numFilled;
    if (n > src->batchSize)
        n = src->batchSize;
    if (n > dst->batchSize)
        return FALSE;
    if (n == 0) {
        dst->numFilled = 0;
        return TRUE;
    }
    for (i = 0; i < n; i++)
        if (!same_surface_shape(&src->surfaceList[i], &dst->surfaceList[i]))
            return FALSE;
#ifdef MAINSTREAM_HAVE_HIP
    if (gst_nv_xfer_hip_available()) {
        int ok = 1;
        for (i = 0; i < n; i++) {
            if (!copy_one_hip(src, dst, i, p2p_gpu_id)) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            dst->numFilled = n;
            return TRUE;
        }
        if (p2p_gpu_id >= 0 && src->memType == NVBUF_MEM_CUDA_DEVICE &&
            dst->memType == NVBUF_MEM_CUDA_DEVICE && src->gpuId != dst->gpuId)
            return FALSE;
    }
#else
    (void)p2p_gpu_id;
#endif
    for (i = 0; i < n; i++)
        if (!copy_planes_host(src, dst, i, 0))
            return FALSE;
    dst->numFilled = n;
    return TRUE;
}
