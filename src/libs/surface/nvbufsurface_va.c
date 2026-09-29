/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvBufSurface-over-VA seam. Policy from packet S / DESIGN.md §6.2:
 * LINEAR modifier, PCI BDF match at backend create, import-once HIP cache.
 */
#include "nvbufsurface_priv.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <xf86drm.h>
#include <drm_fourcc.h>

#include <hip/hip_runtime_api.h>

#ifdef __linux__
#include <linux/dma-buf.h>
#endif

struct NvVaBackend {
    int drm_fd;
    VADisplay dpy;
    int hip_dev;
    NvVaBackendStats stats;
};

struct NvVaSurface {
    NvVaBackend *b;
    int ref;
    VASurfaceID id;
    NvVaSurfaceDesc desc;
    hipExternalMemory_t ext[4];
    int n_ext;
    void *cpu_map[4];
    size_t cpu_map_len[4];
};

int nvbuf_va_available(void)
{
    return 1;
}

static int pci_parse(const char *s, unsigned *dom, unsigned *bus, unsigned *dev, unsigned *fn)
{
    return sscanf(s, "%x:%x:%x.%x", dom, bus, dev, fn) == 4 ? 0 : -1;
}

static int drm_pci(int fd, unsigned *dom, unsigned *bus, unsigned *dev, unsigned *fn)
{
    drmDevicePtr dr = NULL;
    if (drmGetDevice(fd, &dr) != 0 || !dr)
        return -1;
    int rc = -1;
    if (dr->bustype == DRM_BUS_PCI && dr->businfo.pci) {
        *dom = (unsigned)dr->businfo.pci->domain;
        *bus = (unsigned)dr->businfo.pci->bus;
        *dev = (unsigned)dr->businfo.pci->dev;
        *fn = (unsigned)dr->businfo.pci->func;
        rc = 0;
    }
    drmFreeDevice(&dr);
    return rc;
}

static int hip_match_fd(int gpu_id, int drm_fd)
{
    char busid[32];
    if (hipDeviceGetPCIBusId(busid, (int)sizeof(busid), (int)gpu_id) != hipSuccess)
        return 0;
    unsigned hd, hb, hdv, hf, dd, db, ddv, df;
    if (pci_parse(busid, &hd, &hb, &hdv, &hf) != 0)
        return 0;
    if (drm_pci(drm_fd, &dd, &db, &ddv, &df) != 0)
        return 0;
    return hd == dd && hb == db && hdv == ddv && hf == df;
}

static int open_render_for_gpu(uint32_t gpu_id, char *path, size_t n)
{
    DIR *d = opendir("/dev/dri");
    if (!d)
        return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "renderD", 7) != 0)
            continue;
        char p[280];
        snprintf(p, sizeof(p), "/dev/dri/%s", e->d_name);
        int fd = open(p, O_RDWR);
        if (fd < 0)
            continue;
        int m = hip_match_fd((int)gpu_id, fd);
        close(fd);
        if (m) {
            snprintf(path, n, "%s", p);
            found = 0;
            break;
        }
    }
    closedir(d);
    return found;
}

NvVaStatus nv_va_backend_create(uint32_t gpu_id, const char *drm_device, NvVaBackend **out)
{
    if (!out)
        return NV_VA_ERR_BAD_ARG;
    char path[280];
    if (drm_device)
        snprintf(path, sizeof(path), "%s", drm_device);
    else if (open_render_for_gpu(gpu_id, path, sizeof(path)) != 0)
        return NV_VA_ERR_DEVICE_MISMATCH;

    NvVaBackend *b = calloc(1, sizeof(*b));
    if (!b)
        return NV_VA_ERR_NO_MEMORY;
    b->drm_fd = open(path, O_RDWR);
    if (b->drm_fd < 0) {
        free(b);
        return NV_VA_ERR_IO;
    }
    if (!hip_match_fd((int)gpu_id, b->drm_fd)) {
        close(b->drm_fd);
        free(b);
        return NV_VA_ERR_DEVICE_MISMATCH;
    }
    if (hipSetDevice((int)gpu_id) != hipSuccess) {
        close(b->drm_fd);
        free(b);
        return NV_VA_ERR_DEVICE_MISMATCH;
    }
    b->hip_dev = (int)gpu_id;
    b->dpy = vaGetDisplayDRM(b->drm_fd);
    if (!b->dpy) {
        close(b->drm_fd);
        free(b);
        return NV_VA_ERR_IO;
    }
    int maj = 0, min = 0;
    if (vaInitialize(b->dpy, &maj, &min) != VA_STATUS_SUCCESS) {
        close(b->drm_fd);
        free(b);
        return NV_VA_ERR_IO;
    }
    *out = b;
    return NV_VA_OK;
}

int nvbuf_va_backend_drm_fd(const NvVaBackend *b)
{
    return b ? b->drm_fd : -1;
}

NvVaStatus nv_va_backend_destroy(NvVaBackend *b)
{
    if (!b)
        return NV_VA_ERR_BAD_ARG;
    if (b->dpy)
        vaTerminate(b->dpy);
    if (b->drm_fd >= 0)
        close(b->drm_fd);
    free(b);
    return NV_VA_OK;
}

static uint32_t va_rt_format(NvVaFormat fmt)
{
    switch (fmt) {
        case NV_VA_FORMAT_NV12:
        case NV_VA_FORMAT_I420:
            return VA_RT_FORMAT_YUV420;
        case NV_VA_FORMAT_P010:
            return VA_RT_FORMAT_YUV420_10;
        case NV_VA_FORMAT_GRAY8:
            return VA_RT_FORMAT_YUV400;
        default:
            return VA_RT_FORMAT_RGB32;
    }
}

static uint32_t va_fourcc(NvVaFormat fmt)
{
    switch (fmt) {
        case NV_VA_FORMAT_NV12:
            return VA_FOURCC_NV12;
        case NV_VA_FORMAT_I420:
            return VA_FOURCC_I420;
        case NV_VA_FORMAT_RGBA:
            return VA_FOURCC_RGBA;
        case NV_VA_FORMAT_BGRA:
            return VA_FOURCC_BGRA;
        case NV_VA_FORMAT_RGB:
            return VA_FOURCC_RGBX;
        case NV_VA_FORMAT_BGR:
            return VA_FOURCC_BGRX;
        case NV_VA_FORMAT_GRAY8:
            return VA_FOURCC_Y800;
        case NV_VA_FORMAT_P010:
            return VA_FOURCC_P010;
        default:
            return VA_FOURCC_NV12;
    }
}

NvVaStatus nv_va_surface_alloc(NvVaBackend *b, uint32_t w, uint32_t h, NvVaFormat fmt,
                               NvVaSurface **out)
{
    if (!b || !out || w == 0 || h == 0)
        return NV_VA_ERR_BAD_ARG;
    NvVaSurface *s = calloc(1, sizeof(*s));
    if (!s)
        return NV_VA_ERR_NO_MEMORY;
    s->b = b;
    s->ref = 1;

    uint64_t mod = DRM_FORMAT_MOD_LINEAR;
    VADRMFormatModifierList mlist = {.num_modifiers = 1, .modifiers = &mod};
    VASurfaceAttrib attrs[3];
    int n = 0;
    attrs[n].type = VASurfaceAttribPixelFormat;
    attrs[n].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[n].value.type = VAGenericValueTypeInteger;
    attrs[n].value.value.i = (int)va_fourcc(fmt);
    n++;
    attrs[n].type = VASurfaceAttribMemoryType;
    attrs[n].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[n].value.type = VAGenericValueTypeInteger;
    attrs[n].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    n++;
    attrs[n].type = VASurfaceAttribDRMFormatModifiers;
    attrs[n].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[n].value.type = VAGenericValueTypePointer;
    attrs[n].value.value.p = &mlist;
    n++;

    if (vaCreateSurfaces(b->dpy, va_rt_format(fmt), w, h, &s->id, 1, attrs, n) !=
        VA_STATUS_SUCCESS) {
        free(s);
        return NV_VA_ERR_UNSUPPORTED;
    }
    if (vaSyncSurface(b->dpy, s->id) != VA_STATUS_SUCCESS) {
        vaDestroySurfaces(b->dpy, &s->id, 1);
        free(s);
        return NV_VA_ERR_IO;
    }

    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof(desc));
    uint32_t flags = VA_EXPORT_SURFACE_READ_WRITE | VA_EXPORT_SURFACE_SEPARATE_LAYERS;
    if (vaExportSurfaceHandle(b->dpy, s->id, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, flags,
                              &desc) != VA_STATUS_SUCCESS) {
        flags = VA_EXPORT_SURFACE_READ_WRITE | VA_EXPORT_SURFACE_COMPOSED_LAYERS;
        if (vaExportSurfaceHandle(b->dpy, s->id, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, flags,
                                  &desc) != VA_STATUS_SUCCESS) {
            vaDestroySurfaces(b->dpy, &s->id, 1);
            free(s);
            return NV_VA_ERR_IMPORT;
        }
    }

    s->desc.width = w;
    s->desc.height = h;
    s->desc.format = fmt;
    s->desc.vasurface_id = s->id;
    s->desc.external = false;
    s->desc.plane_count = 0;
    for (uint32_t layer = 0; layer < desc.num_layers; layer++) {
        for (uint32_t p = 0; p < desc.layers[layer].num_planes && s->desc.plane_count < 4; p++) {
            uint32_t obj = desc.layers[layer].object_index[p];
            uint32_t pi = s->desc.plane_count++;
            s->desc.planes[pi].dmabuf_fd = desc.objects[obj].fd;
            s->desc.planes[pi].offset = desc.layers[layer].offset[p];
            s->desc.planes[pi].pitch = desc.layers[layer].pitch[p];
            s->desc.planes[pi].size = desc.objects[obj].size;
            s->desc.planes[pi].modifier = desc.objects[obj].drm_format_modifier;
            s->desc.planes[pi].hip_ptr = NULL;
        }
    }
    b->stats.exports++;
    *out = s;
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_from_dmabuf(NvVaBackend *b, int fd, const NvVaSurfaceDesc *desc,
                                     NvVaSurface **out)
{
    if (!b || fd < 0 || !desc || !out)
        return NV_VA_ERR_BAD_ARG;
    NvVaSurface *s = calloc(1, sizeof(*s));
    if (!s)
        return NV_VA_ERR_NO_MEMORY;
    s->b = b;
    s->ref = 1;
    s->id = 0;
    s->desc = *desc;
    if (desc->plane_count == 0 || desc->plane_count > 4) {
        free(s);
        return NV_VA_ERR_BAD_ARG;
    }
    int owned_fd = dup(fd);
    if (owned_fd < 0) {
        free(s);
        return NV_VA_ERR_IO;
    }
    /* Every plane of this single-object import uses the same owned DMABUF. */
    for (uint32_t i = 0; i < desc->plane_count; i++)
        s->desc.planes[i].dmabuf_fd = owned_fd;
    s->desc.external = true;
    *out = s;
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_ref(NvVaSurface *s)
{
    if (!s)
        return NV_VA_ERR_BAD_ARG;
    s->ref++;
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_unref(NvVaSurface *s)
{
    if (!s)
        return NV_VA_ERR_BAD_ARG;
    if (--s->ref > 0)
        return NV_VA_OK;
    nv_va_surface_hip_release(s);
    for (uint32_t i = 0; i < s->desc.plane_count; i++) {
        if (s->cpu_map[i]) {
            munmap(s->cpu_map[i], s->cpu_map_len[i]);
            s->cpu_map[i] = NULL;
        }
        int fd = s->desc.planes[i].dmabuf_fd;
        if (fd < 0)
            continue;
        int shared = 0;
        for (uint32_t j = i + 1; j < s->desc.plane_count; j++) {
            if (s->desc.planes[j].dmabuf_fd == fd)
                shared = 1;
        }
        if (!shared)
            close(fd);
        s->desc.planes[i].dmabuf_fd = -1;
    }
    if (!s->desc.external && s->id != VA_INVALID_SURFACE && s->b)
        vaDestroySurfaces(s->b->dpy, &s->id, 1);
    free(s);
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_desc(const NvVaSurface *s, NvVaSurfaceDesc *out)
{
    if (!s || !out)
        return NV_VA_ERR_BAD_ARG;
    *out = s->desc;
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_map_cpu(NvVaSurface *s, void **addr, uint32_t plane)
{
    if (!s || !addr || plane >= s->desc.plane_count)
        return NV_VA_ERR_BAD_ARG;
    int fd = s->desc.planes[plane].dmabuf_fd;
    uint32_t sz = (uint32_t)s->desc.planes[plane].size;
    if (fd < 0 || sz == 0)
        return NV_VA_ERR_IO;
    int new_map = !s->cpu_map[plane];
    if (new_map) {
        void *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED)
            return NV_VA_ERR_IO;
        s->cpu_map[plane] = m;
        s->cpu_map_len[plane] = sz;
    }
#ifdef DMA_BUF_IOCTL_SYNC
    struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW};
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) != 0 && errno != ENOTTY) {
        if (new_map) {
            munmap(s->cpu_map[plane], s->cpu_map_len[plane]);
            s->cpu_map[plane] = NULL;
            s->cpu_map_len[plane] = 0;
        }
        return NV_VA_ERR_IO;
    }
#endif
    if (new_map)
        s->b->stats.maps++;
    *addr = (uint8_t *)s->cpu_map[plane] + s->desc.planes[plane].offset;
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_unmap_cpu(NvVaSurface *s, void *addr)
{
    if (!s || !addr)
        return NV_VA_ERR_BAD_ARG;
    for (uint32_t i = 0; i < s->desc.plane_count; i++) {
        if (!s->cpu_map[i] || addr != (uint8_t *)s->cpu_map[i] + s->desc.planes[i].offset)
            continue;
#ifdef DMA_BUF_IOCTL_SYNC
        struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW};
        if (ioctl(s->desc.planes[i].dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync) != 0 && errno != ENOTTY)
            return NV_VA_ERR_IO;
#endif
        if (munmap(s->cpu_map[i], s->cpu_map_len[i]) != 0)
            return NV_VA_ERR_IO;
        s->cpu_map[i] = NULL;
        return NV_VA_OK;
    }
    return NV_VA_ERR_BAD_ARG;
}

NvVaStatus nv_va_surface_hip_acquire(NvVaSurface *s, void **dev_ptr, uint32_t plane)
{
    if (!s || !dev_ptr || plane >= s->desc.plane_count)
        return NV_VA_ERR_BAD_ARG;
    if (s->desc.planes[plane].hip_ptr) {
        s->b->stats.import_cache_hits++;
        *dev_ptr = s->desc.planes[plane].hip_ptr;
        return NV_VA_OK;
    }
    /* vaInitialize can change the current HIP device. Import onto the backend
     * device that was PCI-matched, not whatever is current afterwards. */
    if (hipSetDevice(s->b->hip_dev) != hipSuccess) {
        return NV_VA_ERR_DEVICE_MISMATCH;
    }
    /* One import per unique dmabuf fd (NV12 is typically one object). */
    int fd_ext[4] = {-1, -1, -1, -1};
    for (uint32_t i = 0; i < s->desc.plane_count; i++) {
        int fd = s->desc.planes[i].dmabuf_fd;
        int slot = -1;
        for (int k = 0; k < s->n_ext; k++) {
            if (fd_ext[k] == fd) {
                slot = k;
                break;
            }
        }
        if (slot < 0) {
            /* ROCm ExternalMemory borrows the fd; the surface keeps it
             * alive until mapped views and the external object are released. */
            hipExternalMemoryHandleDesc hd;
            memset(&hd, 0, sizeof(hd));
            hd.type = hipExternalMemoryHandleTypeOpaqueFd;
            hd.handle.fd = fd;
            hd.size = s->desc.planes[i].size;
            if (hipImportExternalMemory(&s->ext[s->n_ext], &hd) != hipSuccess) {
                nv_va_surface_hip_release(s);
                return NV_VA_ERR_IMPORT;
            }
            fd_ext[s->n_ext] = fd;
            slot = s->n_ext;
            s->n_ext++;
            s->b->stats.imports++;
        }
        uint32_t ph = (i == 0) ? s->desc.height : (s->desc.height + 1) / 2;
        if (s->desc.format == NV_VA_FORMAT_RGBA || s->desc.format == NV_VA_FORMAT_BGRA ||
            s->desc.format == NV_VA_FORMAT_RGB || s->desc.format == NV_VA_FORMAT_BGR ||
            s->desc.format == NV_VA_FORMAT_GRAY8)
            ph = s->desc.height;
        uint64_t psz = (uint64_t)s->desc.planes[i].pitch * ph;
        if (psz == 0 || s->desc.planes[i].offset + psz > s->desc.planes[i].size)
            psz = s->desc.planes[i].size - s->desc.planes[i].offset;
        hipExternalMemoryBufferDesc bd;
        memset(&bd, 0, sizeof(bd));
        bd.offset = s->desc.planes[i].offset;
        bd.size = psz;
        void *ptr = NULL;
        if (hipExternalMemoryGetMappedBuffer(&ptr, s->ext[slot], &bd) != hipSuccess) {
            nv_va_surface_hip_release(s);
            return NV_VA_ERR_IMPORT;
        }
        s->desc.planes[i].hip_ptr = ptr;
    }
    *dev_ptr = s->desc.planes[plane].hip_ptr;
    return s->desc.planes[plane].hip_ptr ? NV_VA_OK : NV_VA_ERR_IMPORT;
}

NvVaStatus nv_va_surface_hip_release(NvVaSurface *s)
{
    if (!s)
        return NV_VA_ERR_BAD_ARG;
    /* Mapped HIP buffer views own references to the external allocation.
     * Free the views before releasing the external object (ROCm CLR's
     * hipExternalMemoryGetMappedBuffer / hipDestroyExternalMemory contract). */
    for (uint32_t p = 0; p < s->desc.plane_count; p++) {
        if (s->desc.planes[p].hip_ptr)
            (void)hipFree(s->desc.planes[p].hip_ptr);
        s->desc.planes[p].hip_ptr = NULL;
    }
    for (int i = 0; i < s->n_ext; i++) {
        if (s->ext[i])
            (void)hipDestroyExternalMemory(s->ext[i]);
        s->ext[i] = NULL;
    }
    s->n_ext = 0;
    for (uint32_t p = 0; p < s->desc.plane_count; p++)
        s->desc.planes[p].hip_ptr = NULL;
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_export(NvVaSurface *s, int *fd, NvVaSurfaceDesc *desc)
{
    if (!s || !fd || !desc)
        return NV_VA_ERR_BAD_ARG;
    *desc = s->desc;
    *fd = s->desc.planes[0].dmabuf_fd;
    return NV_VA_OK;
}

static NvVaStatus sync_hip_device(NvVaSurface *s)
{
    int previous;
    if (hipGetDevice(&previous) != hipSuccess)
        return NV_VA_ERR_IO;
    if (previous != s->b->hip_dev && hipSetDevice(s->b->hip_dev) != hipSuccess)
        return NV_VA_ERR_IO;
    hipError_t status = hipDeviceSynchronize();
    if (previous != s->b->hip_dev && hipSetDevice(previous) != hipSuccess)
        return NV_VA_ERR_IO;
    return status == hipSuccess ? NV_VA_OK : NV_VA_ERR_IO;
}

NvVaStatus nv_va_surface_sync_for_device(NvVaSurface *s)
{
    if (!s)
        return NV_VA_ERR_BAD_ARG;
    if (sync_hip_device(s) != NV_VA_OK)
        return NV_VA_ERR_IO;
#ifdef DMA_BUF_IOCTL_SYNC
    for (uint32_t i = 0; i < s->desc.plane_count; i++) {
        struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW};
        if (ioctl(s->desc.planes[i].dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync) != 0 && errno != ENOTTY)
            return NV_VA_ERR_IO;
    }
#endif
    return NV_VA_OK;
}

NvVaStatus nv_va_surface_sync_for_cpu(NvVaSurface *s)
{
    if (!s)
        return NV_VA_ERR_BAD_ARG;
    if (sync_hip_device(s) != NV_VA_OK)
        return NV_VA_ERR_IO;
#ifdef DMA_BUF_IOCTL_SYNC
    for (uint32_t i = 0; i < s->desc.plane_count; i++) {
        struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW};
        if (ioctl(s->desc.planes[i].dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync) != 0 && errno != ENOTTY)
            return NV_VA_ERR_IO;
    }
#endif
    return NV_VA_OK;
}

NvVaStatus nv_va_backend_stats(NvVaBackend *b, NvVaBackendStats *out)
{
    if (!b || !out)
        return NV_VA_ERR_BAD_ARG;
    *out = b->stats;
    return NV_VA_OK;
}
