/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "va_hip_common.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#ifdef __linux__
#include <linux/dma-buf.h>
#endif

void mod_name(uint64_t modifier, char *buf, size_t n)
{
    if (modifier == DRM_FORMAT_MOD_LINEAR) {
        snprintf(buf, n, "LINEAR");
        return;
    }
    if (modifier == DRM_FORMAT_MOD_INVALID) {
        snprintf(buf, n, "INVALID");
        return;
    }
    if (IS_AMD_FMT_MOD(modifier)) {
        unsigned tile_ver = (unsigned)((modifier >> AMD_FMT_MOD_TILE_VERSION_SHIFT) &
                                       AMD_FMT_MOD_TILE_VERSION_MASK);
        unsigned tile = (unsigned)((modifier >> AMD_FMT_MOD_TILE_SHIFT) & AMD_FMT_MOD_TILE_MASK);
        unsigned dcc = (unsigned)((modifier >> AMD_FMT_MOD_DCC_SHIFT) & 1u);
        snprintf(buf, n, "AMD_FMT tile_ver=%u tile=%u dcc=%u", tile_ver, tile, dcc);
        return;
    }
    snprintf(buf, n, "OTHER");
}

void pci_bdf_fmt(const PciBdf *p, char *buf, size_t n)
{
    snprintf(buf, n, "%04x:%02x:%02x.%x", p->domain, p->bus, p->dev, p->func);
}

int pci_bdf_parse(const char *s, PciBdf *out)
{
    unsigned domain = 0, bus = 0, dev = 0, func = 0;
    if (sscanf(s, "%x:%x:%x.%x", &domain, &bus, &dev, &func) != 4)
        return -1;
    out->domain = (uint16_t)domain;
    out->bus = (uint16_t)bus;
    out->dev = (uint16_t)dev;
    out->func = (uint16_t)func;
    return 0;
}

int pci_bdf_equal(const PciBdf *a, const PciBdf *b)
{
    return a->domain == b->domain && a->bus == b->bus && a->dev == b->dev && a->func == b->func;
}

int drm_pci_bdf(int drm_fd, PciBdf *out)
{
    drmDevicePtr dr = NULL;
    if (drmGetDevice(drm_fd, &dr) != 0 || !dr)
        return -1;
    int rc = -1;
    if (dr->bustype == DRM_BUS_PCI && dr->businfo.pci) {
        out->domain = (uint16_t)dr->businfo.pci->domain;
        out->bus = (uint16_t)dr->businfo.pci->bus;
        out->dev = (uint16_t)dr->businfo.pci->dev;
        out->func = (uint16_t)dr->businfo.pci->func;
        rc = 0;
    }
    drmFreeDevice(&dr);
    return rc;
}

int hip_pci_bdf(int hip_dev, PciBdf *out)
{
    char busid[32];
    if (hipDeviceGetPCIBusId(busid, (int)sizeof(busid), hip_dev) != hipSuccess)
        return -1;
    return pci_bdf_parse(busid, out);
}

int nv_va_pci_devices_match(int gpu_id, int drm_fd)
{
    PciBdf a, b;
    if (hip_pci_bdf(gpu_id, &a) != 0)
        return 0;
    if (drm_pci_bdf(drm_fd, &b) != 0)
        return 0;
    return pci_bdf_equal(&a, &b);
}

int nv_va_hip_device_for_drm_fd(int drm_fd)
{
    int ndev = 0;
    if (hipGetDeviceCount(&ndev) != hipSuccess)
        return -1;
    for (int i = 0; i < ndev; i++) {
        if (nv_va_pci_devices_match(i, drm_fd))
            return i;
    }
    return -1;
}

void va_ctx_open(VaCtx *c, const char *render_node)
{
    memset(c, 0, sizeof(*c));
    c->hip_dev = -1;
    snprintf(c->render_node, sizeof(c->render_node), "%s", render_node);
    c->drm_fd = open(render_node, O_RDWR);
    CHECK(c->drm_fd >= 0, "open render node");
    CHECK(drm_pci_bdf(c->drm_fd, &c->pci) == 0, "drm pci bdf");
    c->va_dpy = vaGetDisplayDRM(c->drm_fd);
    CHECK(c->va_dpy, "vaGetDisplayDRM");
    int maj = 0, min = 0;
    CHECK_VA(vaInitialize(c->va_dpy, &maj, &min), "vaInitialize");
    c->hip_dev = nv_va_hip_device_for_drm_fd(c->drm_fd);
    CHECK(c->hip_dev >= 0, "no HIP device matches this render node (device-match guard)");
    CHECK_HIP(hipSetDevice(c->hip_dev));
    hipDeviceProp_t prop;
    CHECK_HIP(hipGetDeviceProperties(&prop, c->hip_dev));
    char bdf[32];
    pci_bdf_fmt(&c->pci, bdf, sizeof(bdf));
    printf("VA %d.%d on %s pci=%s  HIP[%d] %s (%s)\n", maj, min, render_node, bdf, c->hip_dev,
           prop.name, prop.gcnArchName);
}

void va_ctx_close(VaCtx *c)
{
    if (c->va_dpy)
        vaTerminate(c->va_dpy);
    if (c->drm_fd >= 0)
        close(c->drm_fd);
    c->va_dpy = NULL;
    c->drm_fd = -1;
}

int surf_create(VaCtx *c, uint32_t w, uint32_t h, int force_linear, SurfDesc *s)
{
    memset(s, 0, sizeof(*s));
    s->width = w;
    s->height = h;
    for (int i = 0; i < 4; i++) {
        s->fds[i] = -1;
        s->obj_fds[i] = -1;
    }

    VASurfaceAttrib attrs[4];
    int nattr = 0;
    uint64_t mod = DRM_FORMAT_MOD_LINEAR;
    VADRMFormatModifierList mlist = {.num_modifiers = 1, .modifiers = &mod};

    attrs[nattr].type = VASurfaceAttribPixelFormat;
    attrs[nattr].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[nattr].value.type = VAGenericValueTypeInteger;
    attrs[nattr].value.value.i = VA_FOURCC_NV12;
    nattr++;

    if (force_linear) {
        /* rocDecode: MemoryType = PRIME_2 + DRMFormatModifiers = {LINEAR}.
         * Do not pass ExternalBuffers — that is the import path, not alloc. */
        attrs[nattr].type = VASurfaceAttribMemoryType;
        attrs[nattr].flags = VA_SURFACE_ATTRIB_SETTABLE;
        attrs[nattr].value.type = VAGenericValueTypeInteger;
        attrs[nattr].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
        nattr++;

        attrs[nattr].type = VASurfaceAttribDRMFormatModifiers;
        attrs[nattr].flags = VA_SURFACE_ATTRIB_SETTABLE;
        attrs[nattr].value.type = VAGenericValueTypePointer;
        attrs[nattr].value.value.p = &mlist;
        nattr++;
    }

    VAStatus st =
        vaCreateSurfaces(c->va_dpy, VA_RT_FORMAT_YUV420, w, h, &s->surface, 1, attrs, nattr);
    return (int)st;
}

static int surf_export_flags(VaCtx *c, SurfDesc *s, uint32_t flags)
{
    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof(desc));
    VAStatus st = vaExportSurfaceHandle(c->va_dpy, s->surface,
                                        VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, flags, &desc);
    if (st != VA_STATUS_SUCCESS)
        return (int)st;

    s->drm_format = desc.fourcc ? desc.fourcc : desc.layers[0].drm_format;
    s->n_objects = (int)desc.num_objects;
    CHECK(s->n_objects >= 1 && s->n_objects <= 4, "object count");
    for (int i = 0; i < s->n_objects; i++) {
        s->obj_fds[i] = desc.objects[i].fd;
        s->obj_sizes[i] = desc.objects[i].size;
        s->obj_mods[i] = desc.objects[i].drm_format_modifier;
    }

    s->n_planes = 0;
    CHECK(desc.num_layers >= 1 && desc.num_layers <= 4, "layer count");
    for (uint32_t layer = 0; layer < desc.num_layers; layer++) {
        for (uint32_t p = 0; p < desc.layers[layer].num_planes && s->n_planes < 4; p++) {
            uint32_t obj = desc.layers[layer].object_index[p];
            CHECK(obj < desc.num_objects, "object_index");
            int pi = s->n_planes++;
            s->fds[pi] = desc.objects[obj].fd;
            s->offsets[pi] = desc.layers[layer].offset[p];
            s->pitches[pi] = desc.layers[layer].pitch[p];
            s->modifiers[pi] = desc.objects[obj].drm_format_modifier;
            s->plane_object[pi] = (int)obj;
            uint32_t ph = (pi == 0) ? s->height : (s->height + 1) / 2;
            s->sizes[pi] = (uint64_t)desc.layers[layer].pitch[p] * ph;
        }
    }
    CHECK(s->n_planes >= 1, "need at least Y plane");
    return 0;
}

int surf_export(VaCtx *c, SurfDesc *s)
{
    CHECK_VA(vaSyncSurface(c->va_dpy, s->surface), "vaSyncSurface before export");
    int st =
        surf_export_flags(c, s, VA_EXPORT_SURFACE_READ_WRITE | VA_EXPORT_SURFACE_SEPARATE_LAYERS);
    if (st == 0)
        return 0;
    return surf_export_flags(c, s,
                             VA_EXPORT_SURFACE_READ_WRITE | VA_EXPORT_SURFACE_COMPOSED_LAYERS);
}

void surf_destroy(VaCtx *c, SurfDesc *s)
{
    /* unique objects own the fds; plane fds alias them */
    for (int i = 0; i < s->n_objects; i++) {
        if (s->obj_fds[i] >= 0)
            close(s->obj_fds[i]);
        s->obj_fds[i] = -1;
    }
    if (s->surface) {
        vaDestroySurfaces(c->va_dpy, &s->surface, 1);
        s->surface = 0;
    }
    s->n_planes = 0;
    s->n_objects = 0;
}

int hip_import_surface(const SurfDesc *s, HipImport *out)
{
    memset(out, 0, sizeof(*out));
    out->n_ext = s->n_objects;
    out->n_planes = s->n_planes;
    for (int i = 0; i < s->n_objects; i++) {
        int dupfd = dup(s->obj_fds[i]);
        if (dupfd < 0)
            return -1;
        hipExternalMemoryHandleDesc hd;
        memset(&hd, 0, sizeof(hd));
        hd.type = hipExternalMemoryHandleTypeOpaqueFd;
        hd.handle.fd = dupfd;
        hd.size = s->obj_sizes[i];
        hipError_t err = hipImportExternalMemory(&out->ext[i], &hd);
        if (err != hipSuccess) {
            fprintf(stderr, "hipImportExternalMemory obj[%d] fd=%d size=%u: %s\n", i, dupfd,
                    s->obj_sizes[i], hipGetErrorString(err));
            close(dupfd);
            hip_import_destroy(out);
            return (int)err;
        }
    }
    for (int p = 0; p < s->n_planes; p++) {
        int obj = s->plane_object[p];
        hipExternalMemoryBufferDesc bd;
        memset(&bd, 0, sizeof(bd));
        bd.offset = s->offsets[p];
        bd.size = s->sizes[p];
        hipError_t err = hipExternalMemoryGetMappedBuffer(&out->plane_ptr[p], out->ext[obj], &bd);
        if (err != hipSuccess) {
            fprintf(stderr, "hipExternalMemoryGetMappedBuffer plane[%d] off=%u size=%lu: %s\n", p,
                    s->offsets[p], (unsigned long)s->sizes[p], hipGetErrorString(err));
            hip_import_destroy(out);
            return (int)err;
        }
    }
    return 0;
}

void hip_import_destroy(HipImport *im)
{
    for (int i = 0; i < im->n_ext; i++) {
        if (im->ext[i])
            (void)hipDestroyExternalMemory(im->ext[i]);
        im->ext[i] = NULL;
    }
    im->n_ext = 0;
    im->n_planes = 0;
}

int dmabuf_sync(int fd, int start, int write)
{
#ifdef DMA_BUF_IOCTL_SYNC
    struct dma_buf_sync sync;
    memset(&sync, 0, sizeof(sync));
    sync.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) |
                 (write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ);
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) != 0)
        return -errno;
    return 0;
#else
    (void)fd;
    (void)start;
    (void)write;
    return 0;
#endif
}

int dmabuf_cpu_read(int fd, uint32_t object_size, uint32_t offset, void *dst, size_t n)
{
    if (offset + n > object_size)
        return -1;
    void *map = mmap(NULL, object_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
        return -errno;
    (void)dmabuf_sync(fd, 1, 0);
    memcpy(dst, (const uint8_t *)map + offset, n);
    (void)dmabuf_sync(fd, 0, 0);
    munmap(map, object_size);
    return 0;
}
